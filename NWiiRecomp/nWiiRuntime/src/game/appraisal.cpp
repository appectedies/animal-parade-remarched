// The jeweller's appraisal: what a Wonderful or an ore turns into. Rewritten from main.dol (USA)
// 0x801B108C-0x801B12F4 (game.h).
//
// The odds come from param[_la/<lang>/<gender>]/menu/item_judgment.dat (apmod/judge_dat.py):
// "JDG2", a count, then a 20-byte row per item that can be appraised:
//   +0 s16 the item, +2 s16 how many results (1-4), +4 4 x s16 result items, +12 4 x s16 chances
// Any item with a row can be appraised, so new rows add new appraisable items. The result screen
// (0x801B1A88, still the original) rolls each item handed in with RollResult, counts the results,
// shows them and puts them in the bag.
#include "game.h"

namespace nwii::game {
namespace {

// item_judgment.dat as loaded, reached through the small data (r13)
constexpr int32_t kJudgmentFile = -26392;  // the file (its count at +4)
constexpr int32_t kJudgmentRows = -26388;  // its first row
constexpr uint32_t kRowSize = 20;
constexpr uint32_t kRowItem = 0, kRowCount = 2, kRowResults = 4, kRowChances = 12;

// The row for an item, or 0
uint32_t FindRow(CPUContext &ctx, int32_t item) {
  const uint32_t file = U32(ctx, SmallData(ctx, kJudgmentFile));
  const uint32_t rows = U32(ctx, SmallData(ctx, kJudgmentRows));
  const int32_t count = S32(ctx, file + 4);
  for (int32_t k = 0; k < count; ++k)
    if (item == S16(ctx, rows + k * kRowSize + kRowItem)) return rows + k * kRowSize;
  return 0;
}

// 0x801B12AC (r3 the item): its row, 0 if it can't be appraised
std::optional<int32_t> JudgmentRow(CPUContext &ctx) { return (int32_t)FindRow(ctx, (int32_t)ctx.gpr[3]); }

// 0x801B124C (r3 the item): 1 if it can be appraised, else 0
std::optional<int32_t> CanAppraise(CPUContext &ctx) { return FindRow(ctx, (int32_t)ctx.gpr[3]) != 0 ? 1 : 0; }

// 0x801B11EC (r3 the item): how many results it can turn into, 0 if it can't be appraised
std::optional<int32_t> ResultCount(CPUContext &ctx) {
  const uint32_t row = FindRow(ctx, (int32_t)ctx.gpr[3]);
  return row ? S16(ctx, row + kRowCount) : 0;
}

// 0x801B108C (r3 a row): which result (0-3) one appraised item turns into, -1 if none. The chances
// are weights, not percents: a raw rand() modulo their total picks one. (Chances adding up to 0
// would divide by zero, which the PowerPC leaves undefined: that case is left to the original.)
std::optional<int32_t> RollResult(CPUContext &ctx) {
  const uint32_t row = ctx.gpr[3];
  const int32_t results = S16(ctx, row + kRowCount);
  int32_t total = 0;
  for (int32_t i = 0; i < results; ++i) total += S16(ctx, row + kRowChances + 2 * i);
  if (total == 0) return std::nullopt;
  const int32_t roll = (int32_t)Rand(ctx) % total;
  int32_t before = 0;  // (the chances of the results before this one)
  for (int32_t i = 0; i < results; ++i) {
    const int32_t chance = S16(ctx, row + kRowChances + 2 * i);
    if (!(before > roll) && roll < before + chance) return i;
    before += chance;
  }
  return -1;
}

}  // namespace

void InstallAppraisal() {
  Replace(0x801B108C, "appraisal: roll one item", RollResult);
  Replace(0x801B11EC, "appraisal: result count", ResultCount);
  Replace(0x801B124C, "appraisal: can appraise", CanAppraise);
  Replace(0x801B12AC, "appraisal: find row", JudgmentRow);
}

}  // namespace nwii::game
