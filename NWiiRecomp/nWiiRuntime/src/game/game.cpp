// The rewritten game code's shared parts (game.h): the game's random numbers, calling its own
// functions, and putting a rewrite in place of one - with the check against the original.
#include "game.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

void nwii_native_hook(uint32_t addr, bool (*fn)(nwii::runtime::CPUContext &));  // core/script.cpp
bool nwii_script_hooked(uint32_t addr);                                        // core/script.cpp

// the generated code's dispatch table (main_output.cpp: every function start and resume point)
struct NwiiDispatchEntry { uint32_t addr; void (*f)(nwii::runtime::CPUContext &); uint8_t hle; };
extern const NwiiDispatchEntry g_dispatch_entries[];
extern const size_t g_dispatch_count;

namespace nwii::game {

namespace {
constexpr int32_t kRandSeed = -29456;  // rand()'s seed, in the small data (r13)
uint32_t SeedAddr(CPUContext &ctx) { return SmallData(ctx, kRandSeed); }
}  // namespace

uint32_t Rand(CPUContext &ctx) {
  const uint32_t seed = U32(ctx, SeedAddr(ctx)) * 1103515245u + 12345u;
  ctx.mmu.write32(SeedAddr(ctx), seed);
  return (seed >> 16) & 0x7FFF;
}

int32_t Random(CPUContext &ctx, int32_t lo, int32_t hi) {
  // 0x8006F0C4 in single precision: rand() scaled to [0, 1) (by 1/32768), times the count of
  // numbers, plus lo, cut toward zero. (Exact for the ranges the game uses: no rounding happens.)
  float x = (float)Rand(ctx);
  if (x != 0.f) x = x / 32768.f;
  return (int32_t)std::fma(x, (float)(hi + 1 - lo), (float)lo);
}

bool CallGame(CPUContext &ctx, uint32_t fn, std::initializer_list<uint32_t> args, uint32_t *r3) {
  const auto gpr = ctx.gpr;
  const auto fpr = ctx.fpr, ps1 = ctx.ps1;
  const auto cr = ctx.cr;
  const uint32_t pc = ctx.pc, lr = ctx.lr, ctr = ctx.ctr, xer = ctx.xer;
  const int32_t poll = ctx.poll_countdown;
  constexpr uint32_t kBack = 0x80000010u;  // (a return address no game code is at)
  ctx.gpr[1] = (gpr[1] - 0x400) & ~15u;    // (its frames below the caller's)
  int i = 3;
  for (uint32_t a : args)
    if (i <= 10) ctx.gpr[i++] = a;
  ctx.lr = kBack, ctx.pc = fn, ctx.poll_countdown = 1 << 30;  // (no switching to a callback meanwhile)
  // (a jump to another function, or a call's return into a function's middle, comes back here with
  // pc there - the dispatcher's job: carried on by its table, as run_game does)
  using DispFn = void (*)(CPUContext &);
  static DispFn *tbl = nullptr;
  static uint8_t *hle = nullptr;
  if (!tbl) {
    tbl = new DispFn[0x100000](), hle = new uint8_t[0x100000]();
    for (size_t k = 0; k < g_dispatch_count; ++k)
      if (g_dispatch_entries[k].addr >= 0x80000000u && g_dispatch_entries[k].addr < 0x80400000u)
        tbl[(g_dispatch_entries[k].addr - 0x80000000u) >> 2] = g_dispatch_entries[k].f,
        hle[(g_dispatch_entries[k].addr - 0x80000000u) >> 2] = g_dispatch_entries[k].hle;
  }
  for (int n = 0; ctx.pc != kBack && n < 10000; ++n) {
    if (ctx.pc < 0x80000000u || ctx.pc >= 0x80400000u) break;
    const uint32_t ix = (ctx.pc - 0x80000000u) >> 2;
    if (!tbl[ix]) break;
    tbl[ix](ctx);
    if (hle[ix]) ctx.pc = ctx.lr;
  }
  const bool back = ctx.pc == kBack;
  if (r3) *r3 = ctx.gpr[3];
  ctx.gpr = gpr, ctx.fpr = fpr, ctx.ps1 = ps1, ctx.cr = cr;
  ctx.pc = pc, ctx.lr = lr, ctx.ctr = ctr, ctx.xer = xer, ctx.poll_countdown = poll;
  return back;
}

namespace {

struct Replaced {
  uint32_t addr;
  const char *name;
  Rewrite fn;
  uint64_t calls = 0, matched = 0, differed = 0, handed_back = 0, reported = 0;
};
std::vector<Replaced> &All() {
  static std::vector<Replaced> v;
  return v;
}
bool s_in_original = false;  // (the check is running the original: its own start must not be taken over)

bool CheckOn() {
  static const bool on = [] { const char *e = std::getenv("NWII_DECOMP_CHECK"); return e && std::atoi(e) != 0; }();
  return on;
}

void Summary(bool force) {
  static auto t0 = std::chrono::steady_clock::now();
  if (!force && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(10)) return;
  t0 = std::chrono::steady_clock::now();
  for (Replaced &r : All()) {
    if (r.calls == r.reported) continue;
    r.reported = r.calls;
    std::printf("[DECOMP] %08X %s: %llu calls, %llu same as the original, %llu different, %llu left to it\n", r.addr,
                r.name, (unsigned long long)r.calls, (unsigned long long)r.matched, (unsigned long long)r.differed,
                (unsigned long long)r.handed_back);
  }
  std::fflush(stdout);
}

// Runs the rewrite at the start of its function (index k in All()). True = it took the call.
bool Run(CPUContext &ctx, size_t k) {
  Replaced &r = All()[k];
  if (s_in_original || nwii_script_hooked(r.addr)) return false;
  ++r.calls;
  if (!CheckOn()) {
    const std::optional<int32_t> v = r.fn(ctx);
    if (!v) return ++r.handed_back, false;
    ctx.gpr[3] = (uint32_t)*v;
    return true;
  }
  // The check: the original from this state, then the rewrite from the same random state. Neither
  // writes anything but the seed (the rewritten functions only read the game's memory).
  const uint32_t seed_at = SeedAddr(ctx), seed0 = U32(ctx, seed_at);
  uint32_t want = 0;
  s_in_original = true;
  const bool back = CallGame(ctx, r.addr, {ctx.gpr[3], ctx.gpr[4], ctx.gpr[5], ctx.gpr[6]}, &want);
  s_in_original = false;
  const uint32_t seed1 = U32(ctx, seed_at);
  if (!back) {
    std::printf("[DECOMP] %08X %s: the original didn't come back - leaving it to run\n", r.addr, r.name);
    ctx.mmu.write32(seed_at, seed0);
    return ++r.handed_back, false;
  }
  ctx.mmu.write32(seed_at, seed0);
  const std::optional<int32_t> v = r.fn(ctx);
  const uint32_t seed2 = U32(ctx, seed_at);
  if (!v) {
    ctx.mmu.write32(seed_at, seed0);  // (the original runs for real when we hand it back)
    ++r.handed_back;
  } else if ((uint32_t)*v == want && seed1 == seed2) {
    ++r.matched;
  } else {
    ++r.differed;
    std::printf("[DECOMP] %08X %s (r3 %08X r4 %08X): original %d, rewrite %d; random seed after %08X vs %08X\n", r.addr,
                r.name, ctx.gpr[3], ctx.gpr[4], (int32_t)want, *v, seed1, seed2);
    ctx.mmu.write32(seed_at, seed1);  // (the game goes on with the original's result)
  }
  Summary(r.differed == 1 && v && (uint32_t)*v != want);
  if (!v) return false;
  ctx.gpr[3] = want;
  return true;
}

// a hook per rewrite (the hook table takes plain functions): Hook<k> runs All()[k]
template <size_t K> bool Hook(CPUContext &ctx) { return Run(ctx, K); }
constexpr size_t kMaxRewrites = 32;
template <size_t... K> constexpr auto MakeHooks(std::index_sequence<K...>) {
  return std::array<bool (*)(CPUContext &), sizeof...(K)>{&Hook<K>...};
}
constexpr auto kHooks = MakeHooks(std::make_index_sequence<kMaxRewrites>{});

}  // namespace

void Replace(uint32_t addr, const char *name, Rewrite fn) {
  static const bool off = [] { const char *e = std::getenv("NWII_DECOMP"); return e && std::atoi(e) == 0; }();
  if (off) return;
  if (All().size() >= kMaxRewrites) {
    std::printf("[DECOMP] %08X %s: too many rewrites (raise kMaxRewrites) - the original stays\n", addr, name);
    return;
  }
  All().push_back({addr, name, fn});
  nwii_native_hook(addr, kHooks[All().size() - 1]);
}

int CheckOnce(CPUContext &ctx, uint32_t addr, uint32_t r3) {
  const Replaced *r = nullptr;
  for (const Replaced &e : All())
    if (e.addr == addr) r = &e;
  if (!r) return -1;
  const uint32_t keep_r3 = ctx.gpr[3], seed_at = SeedAddr(ctx), seed0 = U32(ctx, seed_at);
  uint32_t want = 0;
  s_in_original = true;
  const bool back = CallGame(ctx, addr, {r3}, &want);
  s_in_original = false;
  const uint32_t seed1 = U32(ctx, seed_at);
  ctx.mmu.write32(seed_at, seed0);
  ctx.gpr[3] = r3;
  const std::optional<int32_t> v = r->fn(ctx);
  const uint32_t seed2 = U32(ctx, seed_at);
  ctx.gpr[3] = keep_r3;
  ctx.mmu.write32(seed_at, seed1);
  if (!back) {
    std::printf("[DECOMP] %08X %s (r3 %08X, seed %08X): the original didn't come back\n", addr, r->name, r3, seed0);
    return 0;
  }
  if (!v) return -1;
  if ((uint32_t)*v == want && seed1 == seed2) return 1;
  std::printf("[DECOMP] %08X %s (r3 %08X, seed %08X): original %d, rewrite %d; seed after %08X vs %08X\n", addr, r->name,
              r3, seed0, (int32_t)want, *v, seed1, seed2);
  return 0;
}

void Install() {
  static bool done = false;
  if (done) return;
  done = true;
  InstallMine();
  InstallAppraisal();
  InstallSelfTest();
  if (!All().empty()) std::printf("[DECOMP] %zu game functions rewritten%s\n", All().size(), CheckOn() ? " (checked against the originals)" : "");
}

}  // namespace nwii::game

void nwii_game_install() { nwii::game::Install(); }
