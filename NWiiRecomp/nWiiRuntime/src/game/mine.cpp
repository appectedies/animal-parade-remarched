// Mine floors: what a broken rock gives, whether it was a trap, and where a pitfall or a water jet
// sends you. Rewritten from main.dol (USA) 0x80116E6C-0x80117654 (game.h).
//
// The floors come from param/dungeon/DungeonTable_{A,B,C,D}.dat (apmod/mine_dat.py has the whole
// record and what each byte is): one 212-byte record per floor, numbered from 0 here as in the
// game's code. The hand-made floors of each mine (DungeonInfo.dat: A 1, 10, 20, 50F...) are fixed
// floors: a pitfall or jet never takes you past one.
#include "game.h"

namespace nwii::game {
namespace {

// The mine you're in (set when you enter it)
constexpr uint32_t kMine = 0x8050AE18;
constexpr uint32_t kMineFloorCount = kMine + 4;   // s32
constexpr uint32_t kMineFloors = kMine + 8;       // its DungeonTable records
constexpr uint32_t kMineInfoList = kMine + 20;    // DungeonInfo.dat's entries, one per mine (0 = not loaded)
constexpr uint32_t kMineInfoIndex = kMine + 24;   // s32: which of them is this mine's

// A floor record (DungeonTable)
constexpr uint32_t kFloorSize = 212;
constexpr uint32_t kRockNothing = 0x2C;     // s8 % chance an ordinary rock gives nothing
constexpr uint32_t kRockTrap = 0x2D;        // s8 % chance an ordinary rock is a trap
constexpr uint32_t kRockWeights = 0x2E;     // 16 x s8: which item
constexpr uint32_t kRockItems = 0x3E;       // 16 x s16 item numbers
constexpr uint32_t kCrystalNothing = 0x5E;  // the same four for crystal rocks
constexpr uint32_t kCrystalTrap = 0x5F;
constexpr uint32_t kCrystalWeights = 0x60;
constexpr uint32_t kCrystalItems = 0x80;
constexpr uint32_t kTravelDistance = 0xC0;  // 2 x s8 weights: a short or a long drop / jet
constexpr uint32_t kTrapWeights = 0xC4;     // 16 x s8: which trap (both kinds of rock)
constexpr int kSlots = 16;

// A DungeonInfo entry: its four fixed floors (s32, numbered from 0)
constexpr uint32_t kInfoSize = 24;
constexpr uint32_t kInfoFixedFloors = 8;

// How far a short or long pitfall drops you, and a water jet sends you up: {lo, hi} pairs in the
// game's data (1-2 and 3-5 floors for both)
constexpr uint32_t kPitfallDistances = 0x803DED40;
constexpr uint32_t kJetDistances = 0x803DED50;

uint32_t FloorRecord(CPUContext &ctx, int32_t floor) { return U32(ctx, kMineFloors) + (uint32_t)floor * kFloorSize; }

// Which of this mine's fixed floors a floor is (0-3), or -1
int FixedFloor(CPUContext &ctx, int32_t floor) {
  const uint32_t list = U32(ctx, kMineInfoList);
  if (list == 0) return -1;
  const uint32_t info = list + (uint32_t)S32(ctx, kMineInfoIndex) * kInfoSize;
  for (int k = 0; k < 4; ++k)
    if (floor == S32(ctx, info + kInfoFixedFloors + 4 * k)) return k;
  return -1;
}

// The item a broken rock gives: rolls 0-99 and walks the 16 weights until their running total
// reaches the roll. (A total that merely equals the roll counts, so slot 0 is picked on a roll of
// 0 even if its weight is 0 - the game's own quirk, kept.) -1 if no slot is reached.
int32_t PickItem(CPUContext &ctx, uint32_t rec, uint32_t weights, uint32_t items) {
  const int32_t roll = Random(ctx, 0, 99);
  int32_t total = 0;
  for (int slot = 0; slot < kSlots; ++slot) {
    total += S8(ctx, rec + weights + slot);
    if (total >= roll) return S16(ctx, rec + items + 2 * slot);
  }
  return -1;
}

// Which trap a trapped rock is: as PickItem, but the running total has to pass the roll
int32_t PickTrap(CPUContext &ctx, uint32_t rec) {
  const int32_t roll = Random(ctx, 0, 99);
  int32_t total = 0;
  for (int slot = 0; slot < kSlots; ++slot) {
    total += S8(ctx, rec + kTrapWeights + slot);
    if (total > roll) return slot;
  }
  return -1;
}

// 0x80117004 (r3 the floor): an ordinary rock's item, -1 for nothing. It gives one only if a roll
// of 0-100 is above its "nothing" chance (so 0 still gives nothing 1 time in 101).
std::optional<int32_t> OreRockItem(CPUContext &ctx) {
  const int32_t floor = (int32_t)ctx.gpr[3];
  const int32_t roll = Random(ctx, 0, 100);
  const uint32_t rec = FloorRecord(ctx, floor);
  if (!(roll > S8(ctx, rec + kRockNothing))) return -1;
  return PickItem(ctx, rec, kRockWeights, kRockItems);
}

// 0x801170D4 (r3 the floor): a crystal rock's item, -1 for nothing - nothing when a roll of 0-99 is
// below its "nothing" chance (0 never gives nothing, unlike ordinary rocks)
std::optional<int32_t> CrystalRockItem(CPUContext &ctx) {
  const int32_t floor = (int32_t)ctx.gpr[3];
  const int32_t roll = Random(ctx, 0, 99);
  const uint32_t rec = FloorRecord(ctx, floor);
  if (roll < S8(ctx, rec + kCrystalNothing)) return -1;
  return PickItem(ctx, rec, kCrystalWeights, kCrystalItems);
}

// 0x80116E6C / 0x801171A4 (r3 the floor): whether a broken ordinary / crystal rock was a trap, and
// which (0-15), or -1. A trap when a roll of 0-100 is at most its trap chance (so 0 still traps
// 1 time in 101).
std::optional<int32_t> RockTrap(CPUContext &ctx, uint32_t chance) {
  const int32_t floor = (int32_t)ctx.gpr[3];
  const int32_t roll = Random(ctx, 0, 100);
  const uint32_t rec = FloorRecord(ctx, floor);
  if (roll > S8(ctx, rec + chance)) return -1;
  return PickTrap(ctx, rec);
}
std::optional<int32_t> OreRockTrap(CPUContext &ctx) { return RockTrap(ctx, kRockTrap); }
std::optional<int32_t> CrystalRockTrap(CPUContext &ctx) { return RockTrap(ctx, kCrystalTrap); }

// How many floors a pitfall drops you or a jet sends you: a roll of 0-100 against the floor's two
// travel weights (short, then long; past both = 0 floors), then a distance from that pair's range
int32_t TravelDistance(CPUContext &ctx, uint32_t rec, uint32_t distances) {
  const int32_t roll = Random(ctx, 0, 100);
  int32_t total = 0;
  for (int k = 0; k < 2; ++k) {
    total += S8(ctx, rec + kTravelDistance + k);
    if (roll <= total) return Random(ctx, S32(ctx, distances + 8 * k), S32(ctx, distances + 8 * k + 4));
  }
  return 0;
}

// 0x8011733C (r3 the floor): the floor a pitfall drops you to - stopping just above the first fixed
// floor on the way (this floor included), and never past the bottom
std::optional<int32_t> PitfallLanding(CPUContext &ctx) {
  const int32_t floor = (int32_t)ctx.gpr[3];
  // (the original rolls before it reads the floor's record: the same numbers either way)
  int32_t to = floor + TravelDistance(ctx, FloorRecord(ctx, floor), kPitfallDistances);
  for (int32_t f = floor; f <= to; ++f)
    if (FixedFloor(ctx, f) >= 0) {
      to = f - 1;
      break;
    }
  const int32_t floors = S32(ctx, kMineFloorCount);
  return to < floors ? to : floors - 1;
}

// 0x801174D0 (r3 the floor): the floor a water jet sends you up to - stopping just below the first
// fixed floor on the way (this floor included), and never past the top
std::optional<int32_t> WaterJetLanding(CPUContext &ctx) {
  const int32_t floor = (int32_t)ctx.gpr[3];
  int32_t to = floor - TravelDistance(ctx, FloorRecord(ctx, floor), kJetDistances);
  for (int32_t f = floor; f >= to; --f)
    if (FixedFloor(ctx, f) >= 0) {
      to = f + 1;
      break;
    }
  return to < 0 ? 0 : to;
}

}  // namespace

void InstallMine() {
  Replace(0x80116E6C, "mine: ordinary rock trap", OreRockTrap);
  Replace(0x80117004, "mine: ordinary rock item", OreRockItem);
  Replace(0x801170D4, "mine: crystal rock item", CrystalRockItem);
  Replace(0x801171A4, "mine: crystal rock trap", CrystalRockTrap);
  Replace(0x8011733C, "mine: pitfall landing", PitfallLanding);
  Replace(0x801174D0, "mine: water jet landing", WaterJetLanding);
}

}  // namespace nwii::game
