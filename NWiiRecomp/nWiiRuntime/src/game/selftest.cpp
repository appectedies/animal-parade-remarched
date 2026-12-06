// Self-test of the rewritten game code (game.h), NWII_DECOMP_SELFTEST=<seconds>: that long after
// the start, at a frame swap, every rewrite is run against its original on made-up data covering
// the odd cases (weights of 0, negative weights, an empty mine list, rows with more results than the
// four slots, repeated item numbers, every random seed region) and on the game's own appraisal table,
// thousands of times each. The made-up data goes in the game thread's free stack space (below its
// stack pointer, unused by definition while we're in the hook) and the game's pointers to the mine
// and the appraisal table are pointed at it; all of it is put back afterwards and the game goes on.
// Prints "[DECOMP] self-test: ..." lines; NWII_DECOMP_SELFTEST_EXIT=1 then quits (for scripts).
// NWII_DECOMP_SELFTEST_FILES=<item_judgment.dat>[:...]: real appraisal tables to test as well (the
// game loads its own only at the jeweller's)
#include "game.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <random>
#include <sstream>
#include <string>
#include <vector>

void nwii_native_hook(uint32_t addr, bool (*fn)(nwii::runtime::CPUContext &));  // core/script.cpp

namespace nwii::game {
namespace {

constexpr uint32_t kMine = 0x8050AE18;  // (mine.cpp: +4 floor count, +8 floors, +20 info list, +24 index)
constexpr uint32_t kFloorSize = 212, kInfoSize = 24;
constexpr int32_t kJudgmentFile = -26392, kJudgmentRows = -26388;  // (appraisal.cpp)
constexpr uint32_t kCurrentThread = 0x800000E4;
constexpr uint32_t kThreadStackBase = 0x304, kThreadStackEnd = 0x308;  // (OSThread: top, bottom)
constexpr uint32_t kScratchSize = 0x4000;
constexpr uint32_t kFrameSwap = 0x802FF83C;

struct Tally {
  int same = 0, different = 0, left = 0;
  void Add(int r) { r > 0 ? ++same : r == 0 ? ++different : ++left; }
};

// The rewrites of one system on many seeds: each call from a seed of its own
void Seeds(CPUContext &ctx, std::mt19937 &rng, uint32_t addr, uint32_t r3, int n, Tally &t) {
  const uint32_t seed_at = ctx.gpr[13] - 29456;
  for (int k = 0; k < n; ++k) {
    ctx.mmu.write32(seed_at, (uint32_t)rng());
    t.Add(CheckOnce(ctx, addr, r3));
  }
}

void TestMines(CPUContext &ctx, std::mt19937 &rng, uint32_t scratch, Tally &t) {
  const uint32_t info = scratch, floors = scratch + 4 * kInfoSize;
  const int max_floors = (int)((kScratchSize - 4 * kInfoSize) / kFloorSize);
  std::uniform_int_distribution<int> byte(-128, 127), small(0, 40), pct(0, 101);
  for (int mine = 0; mine < 300; ++mine) {
    const int count = 1 + (int)(rng() % (uint32_t)max_floors);
    // made-up floor records: a third with weights summing to 100 the way the game's are, a third
    // small, a third anything (negative weights included); the chances 0-101, or anything
    const int style = mine % 3;
    for (int f = 0; f < count; ++f)
      for (uint32_t b = 0; b < kFloorSize; ++b) {
        int v = style == 2 ? byte(rng) : small(rng);
        if (style != 2 && (b == 0x2C || b == 0x2D || b == 0x5E || b == 0x5F)) v = pct(rng);
        ctx.mmu.write8(floors + f * kFloorSize + b, (uint8_t)v);
      }
    if (style == 0)  // (the travel weights and trap weights as real floors have them: summing to 100)
      for (int f = 0; f < count; ++f) {
        const uint32_t rec = floors + f * kFloorSize;
        const int a = (int)(rng() % 101);
        ctx.mmu.write8(rec + 0xC0, (uint8_t)a), ctx.mmu.write8(rec + 0xC1, (uint8_t)(100 - a));
      }
    // the mine list: sometimes none; fixed floors anywhere, often inside this mine
    for (int e = 0; e < 4; ++e)
      for (int k = 0; k < 4; ++k)
        ctx.mmu.write32(info + e * kInfoSize + 8 + 4 * k, (uint32_t)(int32_t)((int)(rng() % (uint32_t)(count + 4)) - 2));
    ctx.mmu.write32(kMine + 4, (uint32_t)count);
    ctx.mmu.write32(kMine + 8, floors);
    ctx.mmu.write32(kMine + 20, mine % 7 == 0 ? 0 : info);
    ctx.mmu.write32(kMine + 24, rng() % 4);
    for (int f = 0; f < count; ++f)
      for (uint32_t fn : {0x80116E6Cu, 0x80117004u, 0x801170D4u, 0x801171A4u, 0x8011733Cu, 0x801174D0u})
        Seeds(ctx, rng, fn, (uint32_t)f, 2, t);
  }
}

void TestAppraisal(CPUContext &ctx, std::mt19937 &rng, uint32_t scratch, Tally &real, Tally &made) {
  const uint32_t file_at = ctx.gpr[13] + (uint32_t)kJudgmentFile, rows_at = ctx.gpr[13] + (uint32_t)kJudgmentRows;
  // the game's own table, if it's loaded: every item number, every row on many seeds
  const uint32_t file = ctx.mmu.read32(file_at), rows = ctx.mmu.read32(rows_at);
  if (file >= 0x80000000u && file < 0x94000000u && rows >= 0x80000000u && rows < 0x94000000u) {
    for (int32_t item = -2; item < 2100; ++item)
      for (uint32_t fn : {0x801B11ECu, 0x801B124Cu, 0x801B12ACu}) real.Add(CheckOnce(ctx, fn, (uint32_t)item));
    const int32_t n = (int32_t)ctx.mmu.read32(file + 4);
    for (int32_t k = 0; k < n && k < 400; ++k) Seeds(ctx, rng, 0x801B108C, rows + 20 * k, 200, real);
  } else {
    std::printf("[DECOMP] self-test: the game's appraisal table isn't loaded yet - made-up tables only\n");
  }
  // real tables from files, put where the made-up ones go
  if (const char *list = std::getenv("NWII_DECOMP_SELFTEST_FILES")) {
    std::stringstream ss(list);
    for (std::string path; std::getline(ss, path, ':');) {
      std::ifstream in(path, std::ios::binary);
      std::vector<uint8_t> buf((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      if (buf.size() < 8 || buf.size() > kScratchSize) {
        std::printf("[DECOMP] self-test: can't use %s\n", path.c_str());
        continue;
      }
      for (size_t i = 0; i < buf.size(); ++i) ctx.mmu.write8(scratch + (uint32_t)i, buf[i]);
      ctx.mmu.write32(file_at, scratch), ctx.mmu.write32(rows_at, scratch + 8);
      for (int32_t item = -2; item < 2100; ++item)
        for (uint32_t fn : {0x801B11ECu, 0x801B124Cu, 0x801B12ACu}) real.Add(CheckOnce(ctx, fn, (uint32_t)item));
      const int32_t n = (int32_t)ctx.mmu.read32(scratch + 4);
      for (int32_t k = 0; k < n && 8 + 20 * (k + 1) <= (int32_t)buf.size(); ++k)
        Seeds(ctx, rng, 0x801B108C, scratch + 8 + 20 * k, 500, real);
      std::printf("[DECOMP] self-test: tested %s (%d rows)\n", path.c_str(), n);
    }
  }
  // made-up tables: repeated items, 0-6 results (past 4 reads the next row, as the game would),
  // chances of 0, negative, large
  std::uniform_int_distribution<int> chance(-50, 400);
  for (int table = 0; table < 200; ++table) {
    const int32_t n = (int32_t)(rng() % 40);
    const uint32_t f = scratch, r = scratch + 8;
    ctx.mmu.write32(f, 0x4A444732), ctx.mmu.write32(f + 4, (uint32_t)n);  // ("JDG2", count)
    for (int32_t k = 0; k <= n; ++k) {
      const uint32_t row = r + 20 * k;
      ctx.mmu.write16(row, (uint16_t)(rng() % 30));
      ctx.mmu.write16(row + 2, (uint16_t)(rng() % 7));
      for (int i = 0; i < 8; ++i)
        ctx.mmu.write16(row + 4 + 2 * i, (uint16_t)(i >= 4 && rng() % 4 == 0 ? 0 : chance(rng)));
    }
    ctx.mmu.write32(file_at, f), ctx.mmu.write32(rows_at, r);
    for (int32_t item = -1; item < 32; ++item)
      for (uint32_t fn : {0x801B11ECu, 0x801B124Cu, 0x801B12ACu}) made.Add(CheckOnce(ctx, fn, (uint32_t)item));
    for (int32_t k = 0; k < n; ++k) Seeds(ctx, rng, 0x801B108C, r + 20 * k, 20, made);
  }
}

void Run(CPUContext &ctx) {
  const uint32_t thread = ctx.mmu.read32(kCurrentThread), sp = ctx.gpr[1];
  const uint32_t top = thread ? ctx.mmu.read32(thread + kThreadStackBase) : 0;
  const uint32_t bottom = thread ? ctx.mmu.read32(thread + kThreadStackEnd) : 0;
  // (the checks' own calls use the 0x400 below the stack pointer and a little more)
  const uint32_t scratch = (sp - 0x2000 - kScratchSize) & ~31u;
  if (!(bottom < sp && sp <= top && scratch > bottom + 0x100)) {
    std::printf("[DECOMP] self-test: not enough free stack here (sp %08X, stack %08X-%08X) - skipped\n", sp, bottom, top);
    return;
  }
  // everything the test changes, to put back
  std::vector<uint8_t> keep(kScratchSize);
  for (uint32_t i = 0; i < kScratchSize; ++i) keep[i] = ctx.mmu.read8(scratch + i);
  uint32_t mine[7];
  for (int i = 0; i < 7; ++i) mine[i] = ctx.mmu.read32(kMine + 4 * i);
  const uint32_t seed_at = ctx.gpr[13] - 29456, seed = ctx.mmu.read32(seed_at);
  const uint32_t file_at = ctx.gpr[13] + (uint32_t)kJudgmentFile, rows_at = ctx.gpr[13] + (uint32_t)kJudgmentRows;
  const uint32_t file = ctx.mmu.read32(file_at), rows = ctx.mmu.read32(rows_at);

  const auto t0 = std::chrono::steady_clock::now();
  std::mt19937 rng(20261124);
  Tally mines, real, made;
  TestAppraisal(ctx, rng, scratch, real, made);
  TestMines(ctx, rng, scratch, mines);

  for (uint32_t i = 0; i < kScratchSize; ++i) ctx.mmu.write8(scratch + i, keep[i]);
  for (int i = 0; i < 7; ++i) ctx.mmu.write32(kMine + 4 * i, mine[i]);
  ctx.mmu.write32(seed_at, seed), ctx.mmu.write32(file_at, file), ctx.mmu.write32(rows_at, rows);

  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  auto line = [](const char *what, const Tally &t) {
    std::printf("[DECOMP] self-test: %s: %d the same as the original, %d different, %d left to the original\n", what,
                t.same, t.different, t.left);
  };
  line("mines (made-up floors)", mines);
  line("appraisal (real tables)", real);
  line("appraisal (made-up tables)", made);
  std::printf("[DECOMP] self-test: %s (%.2f s)\n",
              mines.different + real.different + made.different ? "DIFFERENCES FOUND" : "all the same", secs);
  std::fflush(stdout);
  if (const char *e = std::getenv("NWII_DECOMP_SELFTEST_EXIT"); e && std::atoi(e)) std::_Exit(0);
}

double s_at = -1;
bool AtFrameSwap(CPUContext &ctx) {
  static const auto start = std::chrono::steady_clock::now();
  static bool done = false;
  if (done || std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < s_at) return false;
  done = true;
  Run(ctx);
  return false;  // (the swap goes on as usual)
}

}  // namespace

void InstallSelfTest() {
  const char *e = std::getenv("NWII_DECOMP_SELFTEST");
  if (!e) return;
  s_at = std::atof(e);
  nwii_native_hook(kFrameSwap, AtFrameSwap);
}

}  // namespace nwii::game
