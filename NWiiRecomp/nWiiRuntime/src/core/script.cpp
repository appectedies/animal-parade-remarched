// Mods' scripts (see script.h). Local addition for Harvest Moon: Animal Parade.
#include "runtime/script.h"
#include "runtime/cpu_context.h"
#include "runtime/virtual_disc.h"
#include <lua.hpp>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <strings.h>
#include <utility>
#include <vector>

namespace nwii::runtime { extern MMU *g_mmu; }

// One byte per instruction slot of 0x80000000-0x807FFFFF: set when a script hooks the function
// starting there. The translated code checks its own byte on entry (the recompiler emits it).
extern "C" uint8_t nwii_hook_flags[0x200000];
uint8_t nwii_hook_flags[0x200000] = {};
// NWII_TRACE_CALLS=1: every function's flag is set, so each call reaches nwii_run_hook, which
// traces it (the translated code checks only this table on entry)
static const bool s_trace_all = [] {
  const char *e = std::getenv("NWII_TRACE_CALLS");
  if (e && e[0] == '1') std::memset(nwii_hook_flags, 1, sizeof nwii_hook_flags);
  return e && e[0] == '1';
}();

namespace nwii::runtime::script {

extern const char *const kTalkRulesLua;   // talk_rules.cpp
extern const char *const kSeedMixesLua;   // seed_mixes.cpp

namespace {

struct Mod {
  lua_State *L = nullptr;
  std::string name, dir;
};
struct Hook {
  Mod *mod;
  int ref;          // the function, in the mod's registry
  bool failed = false;
  std::vector<uint32_t> from;  // only when called from these return addresses (empty: always)
};

std::vector<std::unique_ptr<Mod>> g_mods;
std::map<uint32_t, std::vector<Hook>> g_hooks;
CPUContext *g_ctx = nullptr;  // the context a running hook sees
CPUContext *g_event_ctx = nullptr;  // the game's context while event handlers run (for game.call)
uint32_t g_addr = 0;

Mod *ModOf(lua_State *L) {
  lua_getfield(L, LUA_REGISTRYINDEX, "nwii_mod");
  Mod *m = (Mod *)lua_touserdata(L, -1);
  lua_pop(L, 1);
  return m;
}

uint32_t Addr(lua_State *L, int i) { return (uint32_t)luaL_checkinteger(L, i); }

// ---- registers: ctx.r[n], ctx.f[n] (proxies), ctx.lr / ctx.ctr / ctx.addr

int RegIndex(lua_State *L) {
  const bool fp = *(char *)luaL_checkudata(L, 1, "nwii_regs") == 'f';
  const lua_Integer n = luaL_checkinteger(L, 2);
  if (!g_ctx || n < 0 || n > 31) return luaL_error(L, "register %d out of range (or not inside a hook)", (int)n);
  if (fp) lua_pushnumber(L, g_ctx->fpr[n]);
  else lua_pushinteger(L, g_ctx->gpr[n]);
  return 1;
}
int RegNewIndex(lua_State *L) {
  const bool fp = *(char *)luaL_checkudata(L, 1, "nwii_regs") == 'f';
  const lua_Integer n = luaL_checkinteger(L, 2);
  if (!g_ctx || n < 0 || n > 31) return luaL_error(L, "register %d out of range (or not inside a hook)", (int)n);
  if (fp) g_ctx->fpr[n] = luaL_checknumber(L, 3);
  else g_ctx->gpr[n] = (uint32_t)luaL_checkinteger(L, 3);
  return 0;
}
int CtxIndex(lua_State *L) {
  const char *k = luaL_checkstring(L, 2);
  if (!g_ctx) return luaL_error(L, "ctx is only valid inside a hook");
  if (!std::strcmp(k, "r") || !std::strcmp(k, "f")) {
    lua_getfield(L, LUA_REGISTRYINDEX, k[0] == 'r' ? "nwii_r" : "nwii_f");
    return 1;
  }
  if (!std::strcmp(k, "lr")) lua_pushinteger(L, g_ctx->lr);
  else if (!std::strcmp(k, "ctr")) lua_pushinteger(L, g_ctx->ctr);
  else if (!std::strcmp(k, "addr")) lua_pushinteger(L, g_addr);
  else lua_pushnil(L);
  return 1;
}
int CtxNewIndex(lua_State *L) {
  const char *k = luaL_checkstring(L, 2);
  if (!g_ctx) return luaL_error(L, "ctx is only valid inside a hook");
  if (!std::strcmp(k, "lr")) g_ctx->lr = (uint32_t)luaL_checkinteger(L, 3);
  else if (!std::strcmp(k, "ctr")) g_ctx->ctr = (uint32_t)luaL_checkinteger(L, 3);
  else return luaL_error(L, "ctx.%s can't be set", k);
  return 0;
}

// ---- game.*

// (Lua's error formatter knows no %08x)
struct HexText { char t[12]; const char *c_str() const { return t; } };
HexText Hex(uint32_t v) {
  HexText h;
  std::snprintf(h.t, sizeof h.t, "0x%08X", (unsigned)v);
  return h;
}

int Hook_(lua_State *L) {
  const uint32_t addr = Addr(L, 1);
  luaL_checktype(L, 2, LUA_TFUNCTION);
  if (addr < 0x80000000u || addr >= 0x80800000u || (addr & 3))
    return luaL_error(L, "game.hook: %s is not a function address in the game's code", Hex(addr).c_str());
  std::vector<uint32_t> from;
  if (!lua_isnoneornil(L, 3)) {  // game.hook(addr, fn, {return addresses}): only those callers
    luaL_checktype(L, 3, LUA_TTABLE);
    for (lua_Integer i = 1; lua_rawgeti(L, 3, i) != LUA_TNIL; ++i) {
      from.push_back((uint32_t)luaL_checkinteger(L, -1));
      lua_pop(L, 1);
    }
    lua_pop(L, 1);
  }
  lua_pushvalue(L, 2);
  g_hooks[addr].push_back({ModOf(L), luaL_ref(L, LUA_REGISTRYINDEX), false, std::move(from)});
  nwii_hook_flags[(addr - 0x80000000u) >> 2] = 1;
  return 0;
}
int Read8(lua_State *L) { lua_pushinteger(L, g_mmu->read8(Addr(L, 1))); return 1; }
int Read16(lua_State *L) { lua_pushinteger(L, g_mmu->read16(Addr(L, 1))); return 1; }
int Read32(lua_State *L) { lua_pushinteger(L, g_mmu->read32(Addr(L, 1))); return 1; }

// game.read_disc_file(file[, addr]) -> size: the size of a disc file (its path, e.g.
// "/param/chara/ptnrCallName_W.stb", or its number in the disc's file table), and with addr, its
// contents copied there at once (the game's own disc reads wait for the drive, which a game.call
// between frames can't). Mods' replacements included.
int ReadDiscFile(lua_State *L) {
  auto &disc = VirtualDisc::get();
  const auto &fst = disc.fst_data();
  auto be32 = [&](size_t o) { return (uint32_t)fst[o] << 24 | fst[o + 1] << 16 | fst[o + 2] << 8 | fst[o + 3]; };
  if (fst.size() < 12) return luaL_error(L, "game.read_disc_file: no disc");
  const uint32_t count = be32(8);
  const size_t strings = (size_t)count * 12;
  long n = -1;
  if (lua_type(L, 1) == LUA_TSTRING) {
    // walk the file table, keeping the folders entered
    std::string want = lua_tostring(L, 1);
    if (want.empty() || want[0] != '/') want = "/" + want;
    std::vector<std::pair<uint32_t, std::string>> dirs = {{count, ""}};
    for (uint32_t i = 1; i < count && n < 0; ++i) {
      while (dirs.size() > 1 && i >= dirs.back().first) dirs.pop_back();
      const size_t so = strings + (be32(i * 12) & 0xFFFFFF);
      std::string path = dirs.back().second + "/";
      for (size_t k = so; k < fst.size() && fst[k]; ++k) path += (char)fst[k];
      if (fst[i * 12] == 1) dirs.push_back({be32(i * 12 + 8), path});
      else if (strcasecmp(path.c_str(), want.c_str()) == 0) n = i;
    }
    if (n < 0) return luaL_error(L, "game.read_disc_file: no file %s on the disc", want.c_str());
  } else {
    n = (long)luaL_checkinteger(L, 1);
    if (n <= 0 || (uint32_t)n >= count || fst[n * 12] != 0)
      return luaL_error(L, "game.read_disc_file: no file %d on the disc", (int)n);
  }
  const uint64_t off = (uint64_t)be32(n * 12 + 4) << (disc.is_wii() ? 2 : 0);
  const uint32_t size = be32(n * 12 + 8);
  if (!lua_isnoneornil(L, 2)) {
    const uint32_t addr = Addr(L, 2);
    std::vector<uint8_t> buf(size);
    if (disc.read(off, size, buf.data()) != size) return luaL_error(L, "game.read_disc_file: couldn't read it");
    for (uint32_t i = 0; i < size; ++i) g_mmu->write8(addr + i, buf[i]);
  }
  lua_pushinteger(L, size);
  return 1;
}

// game.call(addr, r3, r4, ...) -> r3: runs one of the game's functions, from an event handler (between
// the game's frames, where it is safe to). Up to 8 arguments; every register is put back afterwards,
// and the call gets its own stack space below the game's; interrupts wait until it's done.
int Call(lua_State *L) {
  const uint32_t addr = Addr(L, 1);
  if (!g_event_ctx || g_ctx) return luaL_error(L, "game.call works in event handlers (game.on) only");
  if (addr < 0x80000000u || addr >= 0x80800000u || (addr & 3))
    return luaL_error(L, "game.call: %s is not a function address in the game's code", Hex(addr).c_str());
  CPUContext &c = *g_event_ctx;
  const auto gpr = c.gpr;
  const auto fpr = c.fpr;
  const auto ps1 = c.ps1;
  const auto cr = c.cr;
  const uint32_t lr = c.lr, ctr = c.ctr, xer = c.xer, pc = c.pc, fpscr = c.fpscr, msr = c.msr;
  const int n = std::min(lua_gettop(L) - 1, 8);
  for (int i = 0; i < n; ++i) c.gpr[3 + i] = (uint32_t)luaL_checkinteger(L, 2 + i);
  c.gpr[1] = (c.gpr[1] - 256) & ~15u;   // (room for the frame the callee writes its return address in)
  c.mmu.write32(c.gpr[1], gpr[1]);      // back chain
  constexpr uint32_t kBack = 0x80000004u;   // a return address no game code uses
  // With interrupts off (MSR EE) for the call: one taken in the middle switches threads, leaving this
  // call behind - the game later resumed the half-done function, which returned to kBack below and
  // crashed (an engagement's spouse-names swap, as the music stream's disc reads came in)
  c.msr &= ~0x8000u;
  c.lr = kBack;
  c.pc = addr;
  const bool ran = nwii_call_indirect(c);
  const uint32_t r3 = c.gpr[3];
  const bool returned = c.pc == kBack;
  c.gpr = gpr, c.fpr = fpr, c.ps1 = ps1, c.cr = cr;
  c.lr = lr, c.ctr = ctr, c.xer = xer, c.pc = pc, c.fpscr = fpscr, c.msr = msr;
  if (!ran) return luaL_error(L, "game.call: no game function starts at %s", Hex(addr).c_str());
  if (!returned) return luaL_error(L, "game.call: %s didn't return normally", Hex(addr).c_str());
  lua_pushinteger(L, r3);
  return 1;
}
int ReadF32(lua_State *L) { lua_pushnumber(L, g_mmu->read_f32(Addr(L, 1))); return 1; }
int Write8(lua_State *L) { g_mmu->write8(Addr(L, 1), (uint8_t)luaL_checkinteger(L, 2)); return 0; }
int Write16(lua_State *L) { g_mmu->write16(Addr(L, 1), (uint16_t)luaL_checkinteger(L, 2)); return 0; }
int Write32(lua_State *L) { g_mmu->write32(Addr(L, 1), (uint32_t)luaL_checkinteger(L, 2)); return 0; }
int WriteF32(lua_State *L) { g_mmu->write_f32(Addr(L, 1), (float)luaL_checknumber(L, 2)); return 0; }
int ReadString(lua_State *L) {
  uint32_t a = Addr(L, 1);
  const lua_Integer max = luaL_optinteger(L, 2, 256);
  std::string s;
  for (lua_Integer i = 0; i < max; ++i) {
    const uint8_t c = g_mmu->read8(a + (uint32_t)i);
    if (!c) break;
    s += (char)c;
  }
  lua_pushlstring(L, s.data(), s.size());
  return 1;
}
int S8(lua_State *L) { lua_pushinteger(L, (int8_t)(uint8_t)luaL_checkinteger(L, 1)); return 1; }
int S16(lua_State *L) { lua_pushinteger(L, (int16_t)(uint16_t)luaL_checkinteger(L, 1)); return 1; }
int S32(lua_State *L) { lua_pushinteger(L, (int32_t)(uint32_t)luaL_checkinteger(L, 1)); return 1; }
int Log(lua_State *L) {
  std::string line = "[" + ModOf(L)->name + "]";
  for (int i = 1; i <= lua_gettop(L); ++i) {
    line += ' ';
    line += luaL_tolstring(L, i, nullptr);
    lua_pop(L, 1);
  }
  std::cout << line << std::endl;
  return 0;
}

// ---- the game's variables (Animal Parade, USA). Read and written where the game keeps them: the
// save block (pointer at 0x806B3B80); a variable's place comes from the tables the game builds at boot
// from param/init/val*DataBase.dat (0x8050AA10 world, 0x8050AA24 characters; per variable 12 bytes:
// type 1 s32 / 2 f32 / 3 s16, min, max - 0x80150110 / 0x801500FC / 0x80150124), as the game's own
// accessors do (0x80110148 world, 0x801118E8 character).
constexpr uint32_t kSavePtr = 0x806B3B80, kWorldTable = 0x8050AA10, kCharaTable = 0x8050AA24;
constexpr uint32_t kFlagBase = 280, kFlagCount = 4736;

bool InRam(uint32_t a) { return (a >= 0x80000000u && a < 0x81800000u) || (a >= 0x90000000u && a < 0x94000000u); }

struct Var { uint32_t addr; int type; int32_t min, max; };

// where variable n of a table lives (addr 0 if the game hasn't set it up yet)
Var VarAt(uint32_t table, uint32_t n, uint32_t block_off) {
  Var v{0, 1, 0, 0};
  const uint32_t save = g_mmu->read32(kSavePtr), base = g_mmu->read32(table), ents = g_mmu->read32(table + 8),
                 sel = g_mmu->read32(table + 12);
  if (!InRam(save) || !InRam(base) || !InRam(ents) || !InRam(sel) || n > 4096) return v;
  const uint32_t ea = base + g_mmu->read32(sel + 4);
  if (!InRam(ea)) return v;
  const uint32_t off = g_mmu->read32(ea + 4 * n) - g_mmu->read32(ea);
  v.type = (int)g_mmu->read32(ents + 12 * n);
  v.min = (int32_t)g_mmu->read32(ents + 12 * n + 4), v.max = (int32_t)g_mmu->read32(ents + 12 * n + 8);
  v.addr = save + block_off + off;
  return InRam(v.addr) ? v : Var{0, 1, 0, 0};
}
double VarGet(const Var &v) {
  if (!v.addr) return 0;
  if (v.type == 2) return g_mmu->read_f32(v.addr);
  if (v.type == 3) return (int16_t)g_mmu->read16(v.addr);
  return (int32_t)g_mmu->read32(v.addr);
}
void VarSet(const Var &v, double x) {
  if (!v.addr) return;
  if (v.min < v.max) x = std::clamp(x, (double)v.min, (double)v.max);  // (as the game's setters do)
  if (v.type == 2) g_mmu->write_f32(v.addr, (float)x);
  else if (v.type == 3) g_mmu->write16(v.addr, (uint16_t)(int16_t)x);
  else g_mmu->write32(v.addr, (uint32_t)(int32_t)x);
}
Var WorldVar(uint32_t n) { return VarAt(kWorldTable, n, 5016); }
Var CharaVar(uint32_t c, uint32_t n) { return c >= 1 && c <= 64 ? VarAt(kCharaTable, n, (c - 1) * 1024 + 7064) : Var{0, 1, 0, 0}; }
bool SaveReady() { return InRam(g_mmu->read32(kSavePtr)) && InRam(g_mmu->read32(kWorldTable)); }
bool InGame() { return SaveReady() && (int32_t)VarGet(WorldVar(54)) >= 0; }

void PushNum(lua_State *L, double x) {
  if (x == (double)(lua_Integer)x) lua_pushinteger(L, (lua_Integer)x);
  else lua_pushnumber(L, x);
}
// a world variable by number or name ("money")
uint32_t WorldIndex(lua_State *L, int i) {
  if (lua_type(L, i) == LUA_TSTRING) {
    lua_getglobal(L, "game");
    lua_getfield(L, -1, "WORLD");
    lua_pushvalue(L, i);
    lua_gettable(L, -2);
    if (!lua_isinteger(L, -1)) return (uint32_t)luaL_error(L, "no world variable named %s", lua_tostring(L, i));
    const uint32_t n = (uint32_t)lua_tointeger(L, -1);
    lua_pop(L, 3);
    return n;
  }
  return (uint32_t)luaL_checkinteger(L, i);
}
int World(lua_State *L) { PushNum(L, VarGet(WorldVar(WorldIndex(L, 1)))); return 1; }
int SetWorld(lua_State *L) { VarSet(WorldVar(WorldIndex(L, 1)), luaL_checknumber(L, 2)); return 0; }
int Chara(lua_State *L) { PushNum(L, VarGet(CharaVar((uint32_t)luaL_checkinteger(L, 1), (uint32_t)luaL_checkinteger(L, 2)))); return 1; }
int SetChara(lua_State *L) {
  VarSet(CharaVar((uint32_t)luaL_checkinteger(L, 1), (uint32_t)luaL_checkinteger(L, 2)), luaL_checknumber(L, 3));
  return 0;
}
int Affection(lua_State *L) { PushNum(L, VarGet(CharaVar((uint32_t)luaL_checkinteger(L, 1), 1))); return 1; }
int AddAffection(lua_State *L) {
  const Var v = CharaVar((uint32_t)luaL_checkinteger(L, 1), 1);
  VarSet(v, VarGet(v) + luaL_checknumber(L, 2));
  return 0;
}
int Flag(lua_State *L) {
  const lua_Integer n = luaL_checkinteger(L, 1);
  const uint32_t save = g_mmu->read32(kSavePtr);
  if (n < 0 || n >= kFlagCount) return luaL_error(L, "story flags are 0-%d", (int)kFlagCount - 1);
  lua_pushinteger(L, InRam(save) ? g_mmu->read8(save + kFlagBase + (uint32_t)n) : 0);
  return 1;
}
int SetFlag(lua_State *L) {
  const lua_Integer n = luaL_checkinteger(L, 1);
  const uint32_t save = g_mmu->read32(kSavePtr);
  if (n < 0 || n >= kFlagCount) return luaL_error(L, "story flags are 0-%d", (int)kFlagCount - 1);
  if (InRam(save)) g_mmu->write8(save + kFlagBase + (uint32_t)n, (uint8_t)luaL_checkinteger(L, 2));
  return 0;
}
int InGame_(lua_State *L) { lua_pushboolean(L, InGame()); return 1; }

// ---- events: game.on(name, fn)
const char *const kEvents[] = {"load", "tick", "day", "map", "hour", "talk"};
struct Listener { Mod *mod; int ref; bool failed = false; };
std::map<std::string, std::vector<Listener>> g_listeners;

int On(lua_State *L) {
  const char *name = luaL_checkstring(L, 1);
  luaL_checktype(L, 2, LUA_TFUNCTION);
  bool known = false;
  for (const char *e : kEvents) known |= !std::strcmp(e, name);
  if (!known) return luaL_error(L, "game.on: no event %s (load, tick, day, map, hour, talk)", name);
  lua_pushvalue(L, 2);
  g_listeners[name].push_back({ModOf(L), luaL_ref(L, LUA_REGISTRYINDEX)});
  return 0;
}

void Fire(const char *name, std::initializer_list<double> args) {
  auto it = g_listeners.find(name);
  if (it == g_listeners.end()) return;
  for (Listener &l : it->second) {
    if (l.failed) continue;
    lua_State *L = l.mod->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, l.ref);
    for (double a : args) PushNum(L, a);
    if (lua_pcall(L, (int)args.size(), 0, 0) != LUA_OK) {
      std::cout << "[" << l.mod->name << "] '" << name << "' handler failed (now off): " << lua_tostring(L, -1) << std::endl;
      l.failed = true;
      lua_pop(L, 1);
    }
  }
}

void Register(lua_State *L, Mod *m) {
  luaL_openlibs(L);
  lua_pushlightuserdata(L, m);
  lua_setfield(L, LUA_REGISTRYINDEX, "nwii_mod");
  // register proxies
  luaL_newmetatable(L, "nwii_regs");
  lua_pushcfunction(L, RegIndex), lua_setfield(L, -2, "__index");
  lua_pushcfunction(L, RegNewIndex), lua_setfield(L, -2, "__newindex");
  lua_pop(L, 1);
  for (const char *k : {"r", "f"}) {
    *(char *)lua_newuserdatauv(L, 1, 0) = k[0];
    luaL_setmetatable(L, "nwii_regs");
    lua_setfield(L, LUA_REGISTRYINDEX, k[0] == 'r' ? "nwii_r" : "nwii_f");
  }
  lua_newuserdatauv(L, 1, 0);
  luaL_newmetatable(L, "nwii_ctx");
  lua_pushcfunction(L, CtxIndex), lua_setfield(L, -2, "__index");
  lua_pushcfunction(L, CtxNewIndex), lua_setfield(L, -2, "__newindex");
  lua_setmetatable(L, -2);
  lua_setfield(L, LUA_REGISTRYINDEX, "nwii_ctx");
  static const luaL_Reg fns[] = {
      {"hook", Hook_},          {"read8", Read8},     {"read16", Read16},   {"read32", Read32},
      {"readf32", ReadF32},     {"write8", Write8},   {"write16", Write16}, {"write32", Write32},
      {"writef32", WriteF32},   {"read_string", ReadString}, {"s8", S8},  {"s16", S16},
      {"s32", S32},             {"log", Log},         {"world", World},     {"set_world", SetWorld},
      {"chara", Chara},         {"set_chara", SetChara}, {"affection", Affection}, {"add_affection", AddAffection},
      {"flag", Flag},           {"set_flag", SetFlag}, {"in_game", InGame_}, {"on", On},
      {"call", Call},           {"read_disc_file", ReadDiscFile},
      {nullptr, nullptr}};
  luaL_newlib(L, fns);
  lua_pushstring(L, m->name.c_str()), lua_setfield(L, -2, "mod_name");
  lua_pushstring(L, m->dir.c_str()), lua_setfield(L, -2, "mod_dir");
  // world variable names (apmod/evtp.py WORLD and the README's notes)
  lua_newtable(L);
  static const std::pair<const char *, int> world[] = {
      {"year", 0}, {"season", 1}, {"day", 2}, {"hour", 3}, {"minute", 4}, {"weather", 6}, {"wind", 7},
      {"weather_type", 9}, {"weekday", 13}, {"look", 32}, {"outfit", 34}, {"gender", 35}, {"money", 40},
      {"map_category", 54}, {"map", 55}, {"engaged", 78}, {"partner", 190}};
  for (const auto &[k, v] : world) lua_pushinteger(L, v), lua_setfield(L, -2, k);
  lua_setfield(L, -2, "WORLD");
  lua_setglobal(L, "game");
  // require() finds a mod's other files in its own folder
  lua_getglobal(L, "package");
  lua_pushstring(L, (m->dir + "/?.lua").c_str());
  lua_setfield(L, -2, "path");
  lua_pop(L, 1);
}

}  // namespace

void Init(const std::vector<ModScript> &scripts, std::vector<std::string> &errors) {
  for (const ModScript &s : scripts) {
    auto m = std::make_unique<Mod>();
    m->name = s.mod_name, m->dir = s.mod_dir;
    m->L = luaL_newstate();
    Register(m->L, m.get());
    {
      // the mod's settings (Mods tab, settings.json): game.settings.id, or game.setting("id")
      const std::string set = "game.settings = " + s.settings +
                              "\nfunction game.setting(id) return game.settings[id] end";
      if (luaL_dostring(m->L, set.c_str()) != LUA_OK) {
        errors.push_back(s.mod_name + ": settings: " + lua_tostring(m->L, -1));
        lua_pop(m->L, 1);
      }
    }
    Mod *mp = m.get();
    g_mods.push_back(std::move(m));
    // a built-in engine: its data in a global (RULES / MIXES), then the engine itself
    const bool rules = s.builtin == "talk_rules";
    const std::string data = std::string(rules ? "RULES = " : "MIXES = ") + s.data;
    const char *engine = rules ? kTalkRulesLua : kSeedMixesLua;
    if (!s.builtin.empty() ? (luaL_loadbuffer(mp->L, data.c_str(), data.size(), ("=" + s.builtin).c_str()) ||
                              lua_pcall(mp->L, 0, 0, 0) ||
                              luaL_loadbuffer(mp->L, engine, std::strlen(engine),
                                              rules ? "=talk rules engine" : "=seed mixes engine") ||
                              lua_pcall(mp->L, 0, 0, 0)) != LUA_OK
              : luaL_dofile(mp->L, s.file.c_str()) != LUA_OK) {
      errors.push_back(s.mod_name + ": " + lua_tostring(mp->L, -1));
      lua_pop(mp->L, 1);
    }
  }
  size_t n = 0;
  for (const auto &[a, v] : g_hooks) n += v.size();
  if (!scripts.empty())
    std::cout << "[Scripts] " << scripts.size() << " mod scripts, " << n << " hooks" << std::endl;
}

}  // namespace nwii::runtime::script

using namespace nwii::runtime;

// Once per game tick (hle/ap_gameinterp.cpp AP_FrameShow, on the game thread): fires the events,
// only while a save is in play (the map, world variable 54/55, is -1 on the title screen and while a
// map loads). load: the first such tick; day: the date (world variables 0-2) changed; map: the map
// changed (from the last map played on); hour: world variable 3 changed; talk: a conversation
// started (the talk system's idle word r13-31292 went from nonzero to 0 - 0x801D43D4 clears it and
// stores the talk partner, r13-26244, and the held item, r13-26240).
extern "C" void nwii_script_tick(CPUContext &ctx) {
  using namespace script;
  if (g_listeners.empty() || !InGame()) return;
  struct Scope {
    explicit Scope(CPUContext *c) { g_event_ctx = c; }
    ~Scope() { g_event_ctx = nullptr; }
  } scope(&ctx);
  constexpr uint32_t r13 = 0x806BA620;
  static const uint32_t vars[6] = {0, 1, 2, 54, 55, 3};  // year, season, day, map category, map, hour
  static int32_t last[6];
  static bool loaded = false;
  static uint32_t last_idle = 1;
  int32_t now[6];
  for (int i = 0; i < 6; ++i) now[i] = (int32_t)VarGet(WorldVar(vars[i]));
  const uint32_t idle = g_mmu->read32(r13 - 31292);
  if (!loaded) {
    Fire("load", {});
  } else {
    if (now[0] != last[0] || now[1] != last[1] || now[2] != last[2]) Fire("day", {(double)now[0], (double)now[1], (double)now[2]});
    if (now[3] != last[3] || now[4] != last[4]) Fire("map", {(double)now[3], (double)now[4], (double)last[3], (double)last[4]});
    if (now[5] != last[5]) Fire("hour", {(double)now[5]});
    if (last_idle && !idle) Fire("talk", {(double)(int32_t)g_mmu->read32(r13 - 26244), (double)(int32_t)g_mmu->read32(r13 - 26240)});
  }
  Fire("tick", {});
  std::copy(now, now + 6, last);
  last_idle = idle;
  loaded = true;
}

// A world variable (54 the map's category, 55 the map...): for the port's own code; -1 out of play
int32_t nwii_world_var(int n) { return script::InGame() ? (int32_t)script::VarGet(script::WorldVar(n)) : -1; }

static uint64_t *s_taken_counter = nullptr;  // (NWII_HOOKLOG)

// Native hooks (the port's own code before a game function, the way scripts' game.hook works):
// true from one = it took the call over (the function returns at once, r3 as the hook left it)
using NativeHook = bool (*)(CPUContext &);
static std::map<uint32_t, std::vector<NativeHook>> &NativeHooks() {
  static std::map<uint32_t, std::vector<NativeHook>> m;
  return m;
}
// Set by a hook that returns true: the game runs this function in the hooked one's place (its arguments as the
// hook left the registers), and that returns to the hooked one's caller. For functions that may wait for a lock
// or another thread - sounds, models -, which can't be called from inside a hook (CallGame: no thread switches)
uint32_t nwii_hook_jump = 0;
void nwii_native_hook(uint32_t addr, NativeHook fn) {
  if (addr < 0x80000000u || addr >= 0x80800000u || (addr & 3)) return;
  NativeHooks()[addr].push_back(fn);
  nwii_hook_flags[(addr - 0x80000000u) >> 2] = 1;
}

// Whether a mod script hooks the game function at addr (the port's rewrites of game code leave
// such a function to the original, so the script sees its calls: src/game/game.h)
bool nwii_script_hooked(uint32_t addr) { return script::g_hooks.count(addr) != 0; }

extern "C" bool nwii_run_hook(CPUContext &ctx, uint32_t addr) {
  if (s_trace_all) nwii::runtime::trace_call(addr, ctx);
  if (auto n = NativeHooks().find(addr); n != NativeHooks().end())
    for (NativeHook f : n->second)
      if (f(ctx)) {
        ctx.pc = nwii_hook_jump ? std::exchange(nwii_hook_jump, 0u) : ctx.lr;
        return true;
      }
  auto it = script::g_hooks.find(addr);
  if (it == script::g_hooks.end()) return false;
  // NWII_HOOKLOG=1: how often each hooked function ran and how often a hook took it over (every 10 s)
  static const bool hlog = std::getenv("NWII_HOOKLOG") != nullptr;
  if (hlog) {
    static std::map<uint32_t, std::pair<uint64_t, uint64_t>> counts;
    static auto t0 = std::chrono::steady_clock::now();
    ++counts[addr].first;
    s_taken_counter = &counts[addr].second;
    if (std::chrono::steady_clock::now() - t0 >= std::chrono::seconds(10)) {
      for (const auto &[a, c] : counts)
        std::printf("[Scripts] hook %08X: entered %llu times, taken over %llu\n", a, (unsigned long long)c.first,
                    (unsigned long long)c.second);
      t0 = std::chrono::steady_clock::now();
    }
  }
  CPUContext *const outer_ctx = script::g_ctx;
  const uint32_t outer_addr = script::g_addr;
  script::g_ctx = &ctx, script::g_addr = addr;
  bool taken = false;
  for (script::Hook &h : it->second) {
    if (h.failed) continue;
    if (!h.from.empty() && std::find(h.from.begin(), h.from.end(), ctx.lr) == h.from.end()) continue;
    lua_State *L = h.mod->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, h.ref);
    lua_getfield(L, LUA_REGISTRYINDEX, "nwii_ctx");
    if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
      std::cout << "[" << h.mod->name << "] hook at " << std::hex << addr << std::dec << " failed (now off): "
                << lua_tostring(L, -1) << std::endl;
      h.failed = true;
      lua_pop(L, 1);
      continue;
    }
    if (lua_isinteger(L, -1)) ctx.gpr[3] = (uint32_t)lua_tointeger(L, -1), taken = true;
    else if (lua_isnumber(L, -1)) ctx.gpr[3] = (uint32_t)(int64_t)lua_tonumber(L, -1), taken = true;
    else if (lua_isboolean(L, -1) && lua_toboolean(L, -1)) taken = true;
    lua_pop(L, 1);
    if (taken) break;
  }
  script::g_ctx = outer_ctx, script::g_addr = outer_addr;
  if (taken) ctx.pc = ctx.lr;  // (the function returns at once)
  if (hlog && taken && s_taken_counter) ++*s_taken_counter;
  return taken;
}
