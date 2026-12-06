// Mods' scripts (local addition for Harvest Moon: Animal Parade, RBIEE9): Lua 5.4 files in a mod's
// folder ("script": "x.lua" in its mod.json, or mod.lua), loaded when the game starts - no build,
// no translation. Each mod gets its own Lua state, with the global table `game`:
//
//   game.hook(addr, fn [, {ret, ...}])
//                         run fn(ctx) whenever the game function at addr is entered (only when
//                         called from one of the given return addresses, if a list is given: that
//                         check costs next to nothing, a Lua call does cost). If fn returns a
//                         number, the function is skipped and returns that (in r3); true skips it
//                         without changing r3; nil (nothing) lets it run as usual. Several hooks on
//                         one function run in mod order until one takes it over.
//   ctx.r[n], ctx.f[n]    registers (r0-r31 as unsigned 32-bit integers, f0-f31 as numbers),
//   ctx.lr, ctx.ctr       readable and writable; ctx.addr = the hooked function
//   game.read8/16/32(a), game.readf32(a), game.read_string(a [, max])
//   game.write8/16/32(a, v), game.writef32(a, v)
//   game.s8/s16/s32(v)    a value read as signed
//   game.log(...)         a line in the game's log, tagged with the mod's name
//   game.mod_name, game.mod_dir
//
// The game's own data, read and written where the game keeps it (values clamped to the game's limits):
//   game.world(n or name), game.set_world(n or name, v)   world variables; names in game.WORLD
//                         (year, season, day, hour, minute, weather, money, map_category, map, ...)
//   game.chara(c, n), game.set_chara(c, n, v)              character c's variable n
//   game.affection(c), game.add_affection(c, v)            character variable 1 (100 per heart)
//   game.flag(n), game.set_flag(n, v)                      story flags 0-4735 (319-1215 unused by the game)
//   game.in_game()        true while a save is in play (not on the title screen or during a map load)
//
// Events, on the game thread once per game tick, only while a save is in play:
//   game.on("load", fn())                   the first tick of a save
//   game.on("tick", fn())                   every tick (30 a second)
//   game.on("day", fn(year, season, day))   the date changed
//   game.on("hour", fn(hour))
//   game.on("map", fn(category, map, old_category, old_map))
//   game.on("talk", fn(who, held_item))     the player started talking to someone
//
// A mod.json's "talk_rules" (villagers say a talk line under the mod's conditions) and "seed_mixes"
// (which crops a seed mix grows) run the same way: the port gives each mod that has them a Lua state
// running a built-in engine (src/core/talk_rules.cpp, src/core/seed_mixes.cpp).
//
// Hooks and events run on the game thread inside the translated code. They can't call game functions (a game
// thread switch inside one would unwind the host stack); they read and change state, or replace a
// function's result.
#pragma once
#include <string>
#include <vector>

namespace nwii::runtime::script {

struct ModScript {
  std::string mod_name, mod_dir, file;
  // or a built-in engine ("talk_rules" or "seed_mixes") run on the mod.json's section of that name,
  // given to it as a Lua table (data)
  std::string builtin, data;
  // the mod's settings (mod_settings.h) as a Lua table literal: game.settings / game.setting(id)
  std::string settings = "{}";
};

// Loads the scripts (once, before the game starts); errors go to the log and to errors
void Init(const std::vector<ModScript>& scripts, std::vector<std::string>& errors);

}  // namespace nwii::runtime::script
