// Harvest Moon: Animal Parade (RBIEE9), local addition: an item taken in hand from the rucksack menu.
//
// The game only lets the tool ring do that; its rucksack page (C) moves, throws away and lifts items. With
// the setting on, the D-pad's down - which that page doesn't use, and by which nothing else changes - chooses
// the highlighted item, and the character holds it once the menu is closed. Pressed again on the same item
// the choice is taken back; on the item already in hand, it's put away.
//
// The page while nothing is lifted or asked: 0x801A025C, each tick (r3 the page: +320 its cursor - first
// column / row shown +0 / +8, the highlight's +16 / +20 - +368 its list: +40 which, +44 columns; +256 and +288
// the name and the description shown, as pointers). Taking in hand is the ring's own last step (0x8017EFB0):
// the slot noted (0x8011203C), then the player's +84 function with the item (-1: nothing), 1, 1, 1.
//
// The item's menu, with the same setting: A on an item (on its own the game's lift, to move it) opens a list -
// Hold, Eat or Drink, Move, Throw Away. It's the game's own choice box, in the page's step 8 (its "throw this
// away?": begun by 0x801A0C9C, looked at each tick by 0x801A0D40), and Throw Away goes on to that question. A
// mouse's press waits: let go, it's the menu; dragged, or with Shift, the lift as before. Eating is the field's:
// the menu closed (B, pressed for the player), the item taken in hand, then the character's own action for it
// (13368: 14 eats, 15 drinks - as the action list's 133 and 134, 0x800D9938), and what was held before is
// taken in hand again. While riding there is no eating (the character has no moves for it), and a choice to hold
// something waits until the ride is over.
//
// The quick items (quick_items.h) are done here too, whatever the item menu's setting: on the page their buttons
// are given out, in the field they choose the slot to hold as the page's Hold does.
// NWII_HOLDITEM=1 / 0: on / off whatever the setting. NWII_HOLDITEMLOG=1: what it does.
#include "runtime/cpu_context.h"
#include "runtime/quick_items.h"
#include "runtime/user_settings.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

using nwii::runtime::CPUContext;
void nwii_native_hook(uint32_t addr, bool (*fn)(CPUContext &));                       // core/script.cpp
extern uint32_t nwii_hook_jump;                                                        // core/script.cpp
uint64_t nwii_game_frames();
bool nwii_call_game_r3(CPUContext &ctx, uint32_t fn, uint32_t r3, uint32_t *result);   // ap_menumouse.cpp
int nwii_rucksack_press();              // ap_menumouse.cpp: the press on a slot - 0 not the mouse's, 1 still down,
                                        // 2 dragged (or a shift-click), 3 let go
std::atomic<int> nwii_press_back{0};    // reads of B to give (ap_kpad.cpp)
std::atomic<bool> nwii_slot_waiting{false};  // a slot pressed waits for the button (ap_menumouse.cpp: a drag hides it)
std::atomic<bool> nwii_item_menu{false};  // the item's menu is up (ap_menumouse.cpp: a click beside it is B)
std::atomic<bool> nwii_dpad_down{false};  // the D-pad's down, as the game last read it (ap_kpad.cpp)

namespace {
bool Log() {
  static const bool on = std::getenv("NWII_HOLDITEMLOG") != nullptr;
  return on;
}
constexpr int kNone = -2;    // nothing chosen (-1: to put away what's held)
constexpr int kSlots = 30;
constexpr uint32_t kText = 0x80002E00u;  // (low memory the game leaves alone; its texts are two bytes a letter)
int s_slot = kNone;          // the slot chosen
uint32_t s_item = 0;         // the item in it
uint64_t s_seen = ~0ull;     // the last frame the page ran
int s_wait = 0;              // ticks since the menu closed
int s_patience = 150;        // and how many a choice is good for
constexpr uint32_t kList = kText + 0x90;         // the item's menu, its lines
constexpr uint32_t kChoices = 0x805B8E4Cu;       // the game's choice box
enum Entry { kHold, kEat, kMove, kThrow };
Entry s_entries[4];
int s_nentries = 0;
bool s_menu = false;         // the page's step 8 is the item's menu
int s_at = -1;               // the slot pressed, waiting for the mouse's button or with its menu up (-1 none)
uint32_t s_x = 0, s_y = 0;   // and where it is
int s_eat = 0;               // the action once the chosen item is in hand (14 eats, 15 drinks)
bool s_left = false;         // (walking: that state's end has been run)
int s_back = kNone;          // the slot held before eating, to be held again (-1: nothing was)
uint32_t s_back_item = 0;

bool InRam(uint32_t a) { return a >= 0x90000000u && a < 0x94000000u; }
uint32_t Player(CPUContext &ctx) {
  const uint32_t p = ctx.mmu.read32(0x80501DA8u);
  return InRam(p) ? p : 0;
}
// the rucksack's 30 items (number << 16 | how many, FFFF none) and the slot held, before them
uint32_t Base(CPUContext &ctx) {
  const uint32_t r = ctx.mmu.read32(ctx.gpr[13] - 27296);
  return InRam(r) ? r + 0x50000u + 23896 : 0;
}
uint32_t ItemAt(CPUContext &ctx, int slot) { return ctx.mmu.read32(Base(ctx) + 4 + 4 * slot) >> 16; }
// a game function in the hooked one's place, this once (never called from here: a sound or a model may wait for
// another thread, and the game stopped itself)
bool Instead(uint32_t fn) {
  nwii_hook_jump = fn;
  return true;
}

void Write(CPUContext &ctx, uint32_t to, const char *text) {
  for (uint32_t i = 0; i <= std::strlen(text); ++i) ctx.mmu.write16(to + 2 * i, (uint8_t)text[i]);
}
// an item's flags (the item table's: 4 can be thrown away, 8 eaten, 16 drunk)
uint32_t Flags(CPUContext &ctx, uint32_t item) {
  const uint32_t table = ctx.mmu.read32(0x8058CC50u);
  return table >= 0x80000000u && table < 0x94000000u && item < ctx.mmu.read32(0x8058CC74u) ? ctx.mmu.read16(table + 80 * item + 70) : 0;
}
// what the character is doing as a whole: 1 on foot, 3 with an animal (riding it: its state 9)
bool OnFoot(CPUContext &ctx, uint32_t player) { return ctx.mmu.read32(player + 1504) == 1; }
bool Riding(CPUContext &ctx, uint32_t player) {
  return ctx.mmu.read32(player + 1504) == 3 && ctx.mmu.read32(player + 13368) == 9;
}
// a tool's kind (0 sickles, 1 hoes, 2 axes, 3 hammers, 4 watering cans, 5 fishing rods), whatever it's made of; else -1
int ToolKind(CPUContext &ctx, uint32_t item) {
  const uint32_t table = ctx.mmu.read32(0x8058CC50u);
  if (table < 0x80000000u || table >= 0x94000000u || item >= ctx.mmu.read32(0x8058CC74u)) return -1;
  const int kind = ctx.mmu.read16(table + 80 * item + 64);
  return kind <= 5 ? kind : -1;
}
// the slot of a quick item: the item itself (the one in hand first), or for a tool another of its kind - upgraded
int SlotOf(CPUContext &ctx, uint32_t item, int held) {
  if (item == nwii::runtime::quick::kNoItem) return -1;
  if (held >= 0 && held < kSlots && ItemAt(ctx, held) == item) return held;
  for (int i = 0; i < kSlots; ++i)
    if (ItemAt(ctx, i) == item) return i;
  const int kind = ToolKind(ctx, item);
  for (int i = 0; i < kSlots && kind >= 0; ++i)
    if (const uint32_t other = ItemAt(ctx, i); other != 0xFFFFu && ToolKind(ctx, other) == kind) return i;
  return -1;
}
int Held(CPUContext &ctx, uint32_t player) {
  return (int)ctx.mmu.read32(player + 1616) == -1 ? -1 : (int)ctx.mmu.read32(Base(ctx));
}
void Choose(int at, int held, uint32_t item) {
  if (s_slot == at || (s_slot == -1 && held == at)) s_slot = kNone;
  else if (held == at) s_slot = s_slot == kNone ? -1 : kNone;  // (after another choice: to keep what's held)
  else s_slot = at;
  s_item = item, s_eat = 0, s_patience = 150;
  if (Log()) std::printf("[HOLDITEM] slot %d (item %u): chosen %d, held %d\n", at, item, s_slot, held);
}
void Step(CPUContext &ctx, uint32_t page, uint32_t step) { ctx.mmu.write32(page + 12, step); }
// the game's own lift, from the slot pressed
void Lift(CPUContext &ctx, uint32_t page) {
  ctx.mmu.write32(page + 56, s_x), ctx.mmu.write32(page + 60, s_y);
  Step(ctx, page, 5), s_at = -1;
}

// the quick items on the page: a button pressed is given to the highlighted item, and each item's is shown
bool QuickPage(CPUContext &ctx) {
  using namespace nwii::runtime;
  const uint32_t page = ctx.gpr[3];
  auto rd = [&](uint32_t off) { return (int)ctx.mmu.read32(page + off); };
  if (!Base(ctx) || rd(368 + 40) != 0) return false;
  quick::SetReady();
  const int n = quick::TakePress(), at = (rd(320 + 8) + rd(320 + 20)) * rd(368 + 44) + rd(320) + rd(320 + 16);
  int sound = -1;
  if (n >= 0 && at >= 0 && at < kSlots) {
    const uint32_t item = ItemAt(ctx, at);
    sound = item == 0xFFFFu ? 7 : quick::Toggle(n, item) ? 13 : 1;
    if (Log()) std::printf("[QUICK] %d: item %u in slot %d, sound %d\n", n + 1, item, at, sound);
  }
  int tags[kSlots];
  std::fill(tags, tags + kSlots, -1);
  for (int i = 0; i < quick::kCount; ++i)
    if (const int slot = SlotOf(ctx, quick::Get(i), -1); slot >= 0) tags[slot] = i;
  quick::ShowTags(tags);
  if (sound < 0) return false;
  ctx.gpr[3] = (uint32_t)sound;
  return Instead(0x8016D7D0u);
}

bool Page(CPUContext &ctx) {
  const uint64_t frame = nwii_game_frames();
  const bool down = nwii_dpad_down.load(), fresh = s_seen == ~0ull || frame - s_seen > 2;
  static bool was = true;
  const bool press = down && !was && !fresh;  // (held since before the page: not a press)
  was = down, s_seen = frame, s_wait = 0;
  if (nwii::runtime::settings::QuickItems() && QuickPage(ctx)) return true;
  if (!nwii::runtime::settings::HoldFromRucksack()) {
    s_slot = s_back = kNone, s_at = -1, s_eat = 0, nwii_slot_waiting = false;
    return false;
  }
  const uint32_t page = ctx.gpr[3], player = Player(ctx);
  auto rd = [&](uint32_t off) { return (int)ctx.mmu.read32(page + off); };
  if (!player || !Base(ctx) || rd(368 + 40) != 0) return false;  // (another list than the rucksack)
  const int at = (rd(320 + 8) + rd(320 + 20)) * rd(368 + 44) + rd(320) + rd(320 + 16);
  if (at < 0 || at >= kSlots) return false;
  const uint32_t item = ItemAt(ctx, at);
  // the choice goes with its item when that is moved
  if (s_slot >= 0 && ItemAt(ctx, s_slot) != s_item) {
    int now = kNone;
    for (int i = 0; i < kSlots && now == kNone; ++i)
      if (ItemAt(ctx, i) == s_item) now = i;
    s_slot = now;
  }
  const int held = Held(ctx, player);
  s_menu = false, nwii_item_menu = false;
  if (s_eat && s_slot >= 0) {  // (on its way out to eat: B, once the page is back to taking it - and again if it wasn't taken)
    static int ticks = 0;
    if (fresh) ticks = 0;
    if (ticks++ % 20 == 3) nwii_press_back = 3;
    return false;
  }
  s_back = kNone, s_eat = 0;
  // A: the item's menu (a mouse's once it is let go - the page waits, its cursor where it was)
  if (fresh) s_at = -1;
  bool pressed = false;
  if (s_at < 0 && item != 0xFFFFu) {
    uint32_t a = 0;
    if (nwii_call_game_r3(ctx, 0x800F55D0u, 0, &a) && a) {
      s_at = at, s_x = rd(320) + rd(320 + 16), s_y = rd(320 + 8) + rd(320 + 20), pressed = true;
    }
  }
  if (s_at >= 0) {
    const int mouse = nwii_rucksack_press();
    nwii_slot_waiting = mouse == 1;
    if (mouse == 1) return true;
    if (mouse == 2) {
      Lift(ctx, page);
      return true;
    }
    if (Log()) std::printf("[HOLDITEM] menu for slot %d (%s)\n", s_at, pressed ? "at once" : "let go");
    s_menu = true;
    Step(ctx, page, 8);
    ctx.gpr[3] = 135, ctx.gpr[4] = 0;  // (the sound 0x800F55D0 makes for an A taken)
    return Instead(0x8021D0D8u);
  }
  int sound = -1;
  static uint32_t described = 0;  // the description in whose place ours is
  if (press) {
    if (item == 0xFFFFu) sound = 7;
    else Choose(at, held, item), sound = s_slot == kNone ? 1 : 13;
  }
  // what's chosen, said in the description's place
  const bool mine = ctx.mmu.read32(page + 288) == kText;
  const bool here = item != 0xFFFFu && (s_slot == at || (s_slot == -1 && held == at));
  if (here) {
    const bool riding = Riding(ctx, player);
    const char *text = s_slot == -1 ? (riding ? "You'll put this away when you\nget off." : "You'll put this away when you\nclose the menu.")
                       : riding     ? "You'll be holding this when you\nget off."
                                    : "You'll be holding this when you\nclose the menu.";
    Write(ctx, kText, text);
    if (!mine) described = ctx.mmu.read32(page + 288), ctx.mmu.write32(page + 288, kText);
  } else if (mine) {
    ctx.mmu.write32(page + 288, described);
  }
  if (sound < 0) return false;
  ctx.gpr[3] = (uint32_t)sound;
  return Instead(0x8016D7D0u);  // (the page's own step again the next tick)
}

// the page's step 8 begun: the item's menu instead of the question
bool Ask(CPUContext &ctx) {
  const uint32_t player = Player(ctx);
  if (!s_menu || s_at < 0 || !player || !Base(ctx)) return false;
  const uint32_t item = ItemAt(ctx, s_at), flags = Flags(ctx, item);
  const int held = Held(ctx, player);
  std::string list = s_slot == s_at ? "Don't hold" : held != s_at ? "Hold" : s_slot == kNone ? "Put away" : "Keep holding";
  s_nentries = 0, s_entries[s_nentries++] = kHold;
  if (flags & 24 && OnFoot(ctx, player)) list += flags & 8 ? "\nEat" : "\nDrink", s_entries[s_nentries++] = kEat;
  list += "\nMove", s_entries[s_nentries++] = kMove;
  if (flags & 4) list += "\nThrow Away", s_entries[s_nentries++] = kThrow;
  list += "\n";
  // (a message of the game's: "MSGB", version, lines, pages, widest line, lines on a page, where the text is, its bytes)
  uint32_t widest = 0, run = 0;
  for (char c : list) run = c == '\n' ? 0 : run + 1, widest = std::max(widest, run);
  const uint32_t head[8] = {0x4D534742u, 0x01000001u, (uint32_t)s_nentries, 1, widest, (uint32_t)s_nentries, 32, 2 * (uint32_t)list.size()};
  for (uint32_t i = 0; i < 8; ++i) ctx.mmu.write32(kList + 4 * i, head[i]);
  Write(ctx, kList + 32, list.c_str());
  nwii_item_menu = true;
  ctx.gpr[3] = 0, ctx.gpr[4] = kList, ctx.gpr[5] = 1, ctx.gpr[6] = 0;  // (no question; B closes it; the first line)
  return Instead(0x801BB8A8u);
}
// and each tick: what was chosen, once the box is gone
bool Answer(CPUContext &ctx) {
  if (!s_menu) return false;
  if (ctx.mmu.read32(kChoices + 0x10CBC) != 0) return true;
  const uint32_t page = ctx.gpr[3], player = Player(ctx), n = ctx.mmu.read32(kChoices + 0x10CB8);
  const bool back = ctx.mmu.read32(kChoices + 0x10CC4) != 0;
  s_menu = false, nwii_item_menu = false;
  const int at = s_at;
  s_at = -1;
  if (Log()) std::printf("[HOLDITEM] menu: %s %u\n", back ? "closed, was on" : "line", n);
  Step(ctx, page, 4);
  if (back || at < 0 || !player || n >= (uint32_t)s_nentries) return true;
  const uint32_t item = ItemAt(ctx, at);
  const int held = Held(ctx, player);
  switch (s_entries[n]) {
    case kHold: Choose(at, held, item); break;
    case kEat:
      // (what was chosen to be held, or is held, is for after)
      s_back = s_slot != kNone ? s_slot : held, s_back_item = s_back >= 0 ? ItemAt(ctx, s_back) : 0;
      s_patience = 150;
      s_slot = at, s_item = item, s_eat = Flags(ctx, item) & 8 ? 14 : 15, s_left = false;
      break;
    case kMove: s_at = at, Lift(ctx, page); break;
    case kThrow: Step(ctx, page, 8); break;  // (the game's question, now)
  }
  return true;
}

// a quick item's button in the field: its slot chosen to be held, or what's held put away. True: a sound instead
bool QuickField(CPUContext &ctx) {
  using namespace nwii::runtime;
  const uint32_t player = Player(ctx);
  if (!player || !Base(ctx) || (int32_t)ctx.mmu.read32(0x8050C2D0u) != -1 || (int32_t)ctx.mmu.read32(0x805A7B98u) != -1 ||
      !OnFoot(ctx, player) || !(ctx.mmu.read32(player + 13364) & 1))
    return false;  // (a menu, the tool ring, a ride, an event)
  quick::SetReady();
  const int n = quick::TakePress();
  if (n < 0 || quick::Get(n) == quick::kNoItem) return false;
  const int held = Held(ctx, player), slot = SlotOf(ctx, quick::Get(n), held);
  if (Log()) std::printf("[QUICK] %d: item %u, slot %d, held %d\n", n + 1, quick::Get(n), slot, held);
  if (slot < 0) {
    ctx.gpr[3] = 7;
    return Instead(0x8016D7D0u);
  }
  // (still eating: held once that's done, as what was held before would have been)
  s_patience = s_back != kNone ? 1800 : 45;
  s_slot = slot == held ? -1 : slot, s_item = ItemAt(ctx, slot), s_eat = 0, s_back = kNone, s_wait = 0;
  return false;
}

// each tick of the field (the ring's): the menu closed and the character free, it's done
bool Field(CPUContext &ctx) {
  if (nwii::runtime::settings::QuickItems() && nwii_game_frames() - s_seen > 2 && QuickField(ctx)) return true;
  if ((s_slot == kNone && s_back == kNone) || (nwii_game_frames() - s_seen) <= 2) return false;
  const int32_t screen = (int32_t)ctx.mmu.read32(0x8050C2D0u);
  const uint32_t player = Player(ctx);
  if (!player || !Base(ctx)) {
    s_slot = s_back = kNone;
    return false;
  }
  if (screen != -1) return false;  // (still closing, or another of its pages)
  // (on foot, standing or walking, nothing being put away or taken out: as where the game itself does it)
  const uint32_t state = ctx.mmu.read32(player + 13368);
  const bool free = ctx.mmu.read32(player + 1504) == 1 && ctx.mmu.read32(player + 15232) == 0 && state <= 1 &&
                    (ctx.mmu.read32(player + 13364) & 1);
  if (!free) {
    if (!Riding(ctx, player) && ++s_wait > (s_slot == kNone ? 1800 : s_patience)) {  // (after eating: as long as that takes)
      if (Log()) std::printf("[HOLDITEM] not taken: the character isn't free (state %u)\n", state);
      s_slot = s_back = kNone;
    }
    return false;
  }
  s_wait = 0;
  if (s_slot >= 0 && ItemAt(ctx, s_slot) != s_item) {
    s_slot = s_back = kNone;
    return false;
  }
  if (s_eat && s_slot >= 0 && Held(ctx, player) == s_slot) {  // in hand: eaten
    const uint32_t steps = 0x80480168u;  // (the states: 36 bytes each - their begin at +8, their end at +32)
    ctx.gpr[3] = player;
    if (state == 1 && !s_left) {
      s_left = true;
      return Instead(ctx.mmu.read32(steps + 36 * state + 32));
    }
    const uint32_t to = (uint32_t)s_eat;
    if (Log()) std::printf("[HOLDITEM] slot %d (item %u): action %u, then slot %d\n", s_slot, s_item, to, s_back);
    s_slot = kNone, s_eat = 0;
    ctx.mmu.write32(player + 13372, state), ctx.mmu.write32(player + 13368, to);
    return Instead(ctx.mmu.read32(steps + 36 * to + 8));
  }
  int slot = s_slot;
  uint32_t item = s_item;
  if (slot == kNone) {  // what was held before eating
    slot = s_back, item = s_back_item, s_back = kNone;
    if (slot >= 0 ? ItemAt(ctx, slot) != item : Held(ctx, player) == -1) return false;
  } else if (!s_eat) {
    s_slot = kNone;
  }
  const uint32_t fn = ctx.mmu.read32(ctx.mmu.read32(player) + 84);
  if (slot >= 0) ctx.mmu.write32(Base(ctx), (uint32_t)slot);  // (all 0x8011203C does)
  ctx.gpr[3] = player, ctx.gpr[4] = slot < 0 ? 0xFFFFFFFFu : (uint32_t)(int32_t)(int16_t)item;
  ctx.gpr[5] = ctx.gpr[6] = ctx.gpr[7] = 1;
  if (Log()) std::printf("[HOLDITEM] slot %d in hand (item %u, state %u)\n", slot, item, state);
  return Instead(fn);  // (the ring isn't up: a tick without its step is nothing)
}
const bool s_hooked = (nwii_native_hook(0x801A025Cu, Page), nwii_native_hook(0x8017EF2Cu, Field), nwii_native_hook(0x801A0C9Cu, Ask),
                       nwii_native_hook(0x801A0D40u, Answer), true);
}  // namespace
