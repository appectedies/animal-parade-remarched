// Quicker map changes (local addition for Harvest Moon: Animal Parade, RBIEE9), both optional
// (the player's settings: [game] quick_fade, area_name_card; the menu's "Map changes").
//
// A map change is a state machine (state at 0x8050C5C0), run by 0x801259F4 (with the screen's
// fade) and 0x80126B84 (without it, after events and sleep): 0-1 fade out, 2 the music told to
// stop, 3 waits until it has, then unloads the old map (and 5 ticks more), 4-9 load the new one,
// 10 makes the place's name card (only when 0x8050C5F8 is set: some changes have none), 11 waits
// for it to open, 12 shows it until 0x8050C5F4 (seconds, counted up) reaches the constant at
// 0x806B5DDC (1.5), 13 waits for it to close, 14-15 fade in. Measured on a door (house to farm):
// ~6.5 s, of which 0.5 s the fade, 1 s waiting for the music, ~1 s loading and ~3.3 s the card.
//
// - quick_fade: state 2 stops the music with a 30-frame fade (0x8021D6D4 -> nw4r SoundHandle
//   Stop; the sound engine steps once a game tick, so 1 s) and state 3 waits for it: 6 frames.
// - area_name_card "short": the card's 1.5 s count starts 0.4 s before its end (the open and
//   close animations unchanged); "off": state 10 goes straight to 14, the game's own path for a
//   change without a card.
#include "runtime/cpu_context.h"
#include "runtime/user_settings.h"
#include <cstdint>

using namespace nwii::runtime;

namespace {
constexpr uint32_t kState = 0x8050C5C0;     // the map change's state
constexpr uint32_t kCardTime = 0x8050C5F4;  // seconds the name card has been up (state 12)
constexpr uint32_t kCardShow = 0x806B5DDC;  // ...until this (1.5)
constexpr float kShortCard = 0.4f;          // "short": seconds the card stays up
// the music-stop calls in state 2 of the two state machines (return addresses)
constexpr uint32_t kStopFromFade = 0x80125B2C, kStopFromPlain = 0x80126C4C;
constexpr uint32_t kGameFade = 30, kQuickFade = 6;  // the music's fade, sound frames (= game ticks)
}  // namespace

// 0x801259F4 and 0x80126B84 (a map change's step, once a tick), pre-hook
extern "C" void AP_MapChange(CPUContext &ctx) {
  const int card = settings::AreaCard();
  if (!card) return;
  const uint32_t state = ctx.mmu.read32(kState);
  if (card == 2 && state == 10) {
    ctx.mmu.write32(kState, 14);
  } else if (card == 1 && state == 12) {
    const float from = ctx.mmu.read_f32(kCardShow) - kShortCard;
    if (ctx.mmu.read_f32(kCardTime) < from) ctx.mmu.write_f32(kCardTime, from);
  }
}

// 0x8021D6D4 (the music stopped, r3 = its fade in frames), pre-hook: shorter from a map change
extern "C" void AP_MusicStop(CPUContext &ctx) {
  if (settings::QuickFade() && (ctx.lr == kStopFromFade || ctx.lr == kStopFromPlain) && ctx.gpr[3] == kGameFade)
    ctx.gpr[3] = kQuickFade;
}

// Effects' pre-run. An effect can ask to be run some frames the moment it appears, so smoke is already
// rising (its data's +30, a frame count). The game's fields and town ask for 1000 to 1500, all inside
// one game tick: 130-220 ms of work on a fast PC, a stutter whenever one appears (walking near it, or
// just after a map's load). What is seen depends only on the particles still alive: for an effect that
// goes on for ever (flag 4), running it a particle's life (+18) and the gap between two emissions (+32)
// looks the same. The count is lowered to that in the effect's data, where an emitter is made from it
// (0x8034D480: r4 the data). NWII_EFFPRERUN=0: the game's own counts.
#include <cstdlib>
#include <string>
void nwii_native_hook(uint32_t addr, bool (*fn)(nwii::runtime::CPUContext &));  // core/script.cpp
bool nwii_hitch_on();                             // core/prof.cpp
void nwii_hitch_event(const std::string &what);   // core/prof.cpp
namespace {
bool EffectPreRun(nwii::runtime::CPUContext &ctx) {
  const uint32_t data = ctx.gpr[4];
  const uint32_t frames = ctx.mmu.read16(data + 30);
  if (frames < 100) return false;
  const uint32_t enough = ctx.mmu.read16(data + 18) + ctx.mmu.read16(data + 32) + 10u;
  const bool endless = (ctx.mmu.read32(data + 8) & 4) != 0 && ctx.mmu.read16(data + 18) != 0;
  if (endless && enough < frames) ctx.mmu.write16(data + 30, (uint16_t)enough);
  if (nwii_hitch_on())
    nwii_hitch_event("effect pre-run " + std::to_string(endless && enough < frames ? enough : frames) + " frames (asked " + std::to_string(frames) + ")");
  return false;  // (the game makes the emitter itself)
}
const bool s_effects_hooked = [] {
  const char *e = std::getenv("NWII_EFFPRERUN");
  if (!e || std::atoi(e) != 0) nwii_native_hook(0x8034D480, EffectPreRun);
  return true;
}();
}  // namespace

// The item card after a floor change. Clearing a mine's or the forest's floor (0x801186AC, state 3 of
// the map change) removes the items left on it with the function that picks one up (0x80154260), which
// also puts up the item's card: the yellow window with its name (0x802432B0), for 1.0 s. On the console
// that second is over while the disc is still loading, behind the black screen. Loading is quicker
// here, so the end of it showed over the new floor's fade-in: the last item of the floor left behind.
// No card for items cleared away. NWII_CLEARCARD=1: as the game does it.
namespace {
constexpr uint32_t kCardFromRemove = 0x801543E0;  // the card's call in 0x80154260 (return address)
constexpr uint32_t kRemoveFromClear = 0x8011879C; // 0x80154260's call in 0x801186AC (return address)
bool ItemCard(nwii::runtime::CPUContext &ctx) {
  if (ctx.lr != kCardFromRemove) return false;
  // who called 0x80154260: saved in its caller's frame
  const uint32_t frame = ctx.mmu.read32(ctx.gpr[1]);
  return ctx.mmu.read32(frame + 4) == kRemoveFromClear;  // (true: the function is skipped)
}
const bool s_card_hooked = [] {
  const char *e = std::getenv("NWII_CLEARCARD");
  if (!e || std::atoi(e) == 0) nwii_native_hook(0x802432B0, ItemCard);
  return true;
}();
}  // namespace

// The opening screens left out (the player's setting [game] skip_opening; NWII_SKIPOPENING=0/1). The
// game's scenes are a table at 0x803FB6D8 (start, update, draw, end; the running one's number at
// 0x8060D090): 0 the wrist strap warning (0x80250384, up to ~22 s if nobody presses A), 1-2 setting up
// and loading, 3 the two logos (0x8024F614, ~9 s), 4 the save's check, 5 the title. Each keeps its step
// at 0x8060D034; at step 0, before it has made anything, both go on to their own last steps: the strap
// to 4 (frees what it made: nothing), the logos to 2 (waits until the fade to black their start asked for
// is over - the save's check fades in, which does nothing while another fade runs). What still shows for
// a moment is the game's loading picture (scene 2), as it does between the strap and the logos.
namespace {
constexpr uint32_t kSceneStep = 0x8060D034, kLogo = 0x8060D0B8;  // (kLogo: the logo shown, 0 none)
bool SkipStrap(nwii::runtime::CPUContext &ctx) {
  if (settings::SkipOpening() && ctx.mmu.read32(kSceneStep) == 0) ctx.mmu.write32(kSceneStep, 4);
  return false;  // (the game's own step runs)
}
bool SkipLogos(nwii::runtime::CPUContext &ctx) {
  if (settings::SkipOpening() && ctx.mmu.read32(kSceneStep) == 0) ctx.mmu.write32(kSceneStep, 2);
  return false;
}
// the logos' end frees the last one without looking whether there is one
bool LogosEnd(nwii::runtime::CPUContext &ctx) { return ctx.mmu.read32(kLogo) == 0; }
const bool s_opening_hooked = [] {
  nwii_native_hook(0x80250384, SkipStrap);
  nwii_native_hook(0x8024F614, SkipLogos);
  nwii_native_hook(0x8024F7B4, LogosEnd);
  return true;
}();
}  // namespace

// The shadow behind an item's picture (bag, item card, recipe pages...). The picture (made by 0x80168C58,
// moved each frame by 0x80169334) draws the item's model twice: the item, and behind it the same model
// dark and half see-through. Items that share a model differ by its texture (the model table's "level",
// 0x8015717C), and the game loads the shadow's model (0x80100164, r6 = the texture) with a fixed 0 where
// the item gets its own. So the shadow is the first item's: the twelve cocktails are one model whose
// textures leave the umbrella or the flower see-through, and those without an umbrella showed one behind
// them. The shadow gets the item's own texture here. NWII_ICONSHADOW=0: as the game does it.
namespace {
constexpr uint32_t kShadowMade = 0x80168D70, kShadowLate = 0x80169474;  // (return addresses of the two calls)
constexpr uint32_t kItemTables = 0x8058CC50;  // +4 item -> model row, +8 the rows (8 bytes, +4 the texture), +36 / +40 their counts
bool ShadowModel(nwii::runtime::CPUContext &ctx) {
  if (ctx.lr != kShadowMade && ctx.lr != kShadowLate) return false;
  const uint32_t picture = ctx.gpr[ctx.lr == kShadowMade ? 29 : 28];
  const uint32_t item = ctx.mmu.read32(picture + 4);
  const uint32_t models = ctx.mmu.read32(kItemTables + 4), rows = ctx.mmu.read32(kItemTables + 8);
  if (!models || !rows || item >= ctx.mmu.read32(kItemTables + 36)) return false;
  const uint32_t row = ctx.mmu.read32(models + item * 4);
  if (row >= ctx.mmu.read32(kItemTables + 40)) return false;
  ctx.gpr[6] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(ctx.mmu.read8(rows + row * 8 + 4))));
  return false;  // (the game's own function runs)
}
const bool s_shadow_hooked = [] {
  const char *e = std::getenv("NWII_ICONSHADOW");
  if (!e || std::atoi(e) != 0) nwii_native_hook(0x80100164, ShadowModel);
  return true;
}();
}  // namespace

// NWII_RUBLOG=1: the line through player 2's pointer that picks what is rubbed (0x801DB04C: r3 the player,
// r4 its start, r5 its end), and each rub's sound (0x8021E984 from there)
namespace {
bool RubRay(nwii::runtime::CPUContext &ctx) {
  float v[6];
  for (int i = 0; i < 6; ++i) v[i] = ctx.mmu.read_f32(ctx.gpr[i < 3 ? 4 : 5] + (i % 3) * 4);
  std::printf("[RUB] player %u pointer %.1f %.1f from %.3f %.3f %.3f to %.3f %.3f %.3f\n", ctx.gpr[3] + 1, ctx.mmu.read_f32(0x805D5F6C),
              ctx.mmu.read_f32(0x805D5F70), v[0], v[1], v[2], v[3], v[4], v[5]);
  return false;
}
bool RubSound(nwii::runtime::CPUContext &ctx) {
  if (ctx.lr >= 0x801DB04C && ctx.lr < 0x801DB1E4) std::printf("[RUB] %s\n", ctx.gpr[3] == 217 ? "rubbed" : "something under the heart");
  return false;
}
const bool s_rub_log = [] {
  if (std::getenv("NWII_RUBLOG")) nwii_native_hook(0x801DB04C, RubRay), nwii_native_hook(0x8021E984, RubSound);
  return true;
}();
}  // namespace
