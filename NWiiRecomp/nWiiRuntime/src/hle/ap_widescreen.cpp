// Widescreen placement for the game's 2D layouts (local addition).
//
// Every NW4R layout the game draws goes through one loop (main.dol 0x8006CB04)
// that, per layout object, sets up the 2D camera (0x80068954, bound with
// [hle_prehooks] "80068954" = "AP_LytCamera"), updates the layout and draws it.
// The pre-hook sees which layout is about to be drawn, and tags its draws for the renderer.
// The loop is called once per layer of the frame's 2D (main.dol 0x8024C6E8 draws them in order),
// so the loop's caller tells which layer this is.
//
//   void SetupCamera(Camera* cam /* r3 */, nw4r::lyt::Layout* layout /* r4 */)
//
// The game's other 2D (its text, 0x80051F04, and sprites, 0x80302688: [hle_prehooks] "..." =
// "AP_Wide2D") is tagged the same way by the layer it is drawn in, and anything else in the
// screen's layers by AP_WideProj.
//
// nw4r::lyt::Pane::CalculateMtx (0x80371930, [hle_prehooks] "80371930" = "AP_LytPaneMtx") is
// where the HUD's widgets are moved out to the picture's sides (MoveOut).
#include "runtime/user_settings.h"
#include "runtime/cpu_context.h"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>
#include <functional>
#include <SDL.h>
#include <cmath>

using namespace nwii::runtime;
uint64_t nwii_game_frames();  // ap_gameinterp.cpp
void nwii_native_hook(uint32_t addr, bool (*fn)(CPUContext &));  // core/script.cpp

namespace {
// nw4r::lyt::Pane (this NW4R build)
constexpr uint32_t kChildList = 0x10;  // ut::LinkList: count, then the sentinel node {next, prev}
constexpr uint32_t kLink = 0x04;       // a pane's node in its parent's child list
constexpr uint32_t kTranslate = 0x2C;  // math::VEC3
constexpr uint32_t kParent = 0x0C;
constexpr uint32_t kGlbMtx = 0x84;     // math::MTX34, the matrix the pane is drawn with
constexpr uint32_t kName = 0xBC;       // char[17]
constexpr uint32_t kLayoutRoot = 0x10; // nw4r::lyt::Layout::mpRootPane

std::string PaneName(CPUContext &ctx, uint32_t pane) {
  std::string s;
  for (int i = 0; i < 16; ++i) {
    const char c = (char)ctx.mmu.read8(pane + kName + i);
    if (!c) break;
    s += c;
  }
  return s;
}

template <class F> void ForChildren(CPUContext &ctx, uint32_t pane, F f) {
  const uint32_t end = pane + kChildList + 4;
  uint32_t node = ctx.mmu.read32(end);
  for (int guard = 0; node != end && node && guard < 256; ++guard) {
    f(node - kLink);
    node = ctx.mmu.read32(node);
  }
}

// Tag for the renderer (renderer_gl.cpp, s_wide_tag): CP register 0xF0, which the hardware does
// not have, in force for the 2D drawn after it until the next tag. Kind 0: about the screen
// centre. Kind 1: about anchor (normalised screen x). Kind 2: each piece toward the side it is on
// if it is at least anchor off the centre (else about the centre). Kind 3: each piece about its
// own origin (the world's sprites).
// Bits 16-23: the layer, for NWII_WIDELOG ((return address - 0x8024CA00) / 4, 0 if earlier).
bool s_tag_pending = false;  // a tag written since the last GXSetProjection
// still: the screen's own 2D, drawn with no in-between frame (with or without widescreen)
bool HudPiece(uint32_t layer);  // (below)
void WideTag(CPUContext &ctx, uint32_t kind, float anchor, uint32_t layer, bool still = false, bool hud = true) {
  s_tag_pending = true;
  if (hud && HudPiece(layer)) kind |= 0x40;
  const uint32_t l = layer >= 0x8024CA00 && layer < 0x8024CDFC ? (layer - 0x8024CA00) / 4 : 0;
  ctx.mmu.write8(0xCC008000, 0x08);
  ctx.mmu.write8(0xCC008000, 0xF0);
  ctx.mmu.write32(0xCC008000, (kind | (still ? 0x80u : 0u)) << 24 | l << 16 | (uint16_t)(int16_t)(anchor * 8192.f));
}

// The field HUD (menu_FLD_000) is one layout with every widget a child of its root at a fixed
// place on the 640x480 screen. Narrowed to 3/4 about the centre the widgets would sit inward of
// the picture's corners, so those off the centre line move out by the width the picture gained
// on each side: (854 - 640) / 2 = 107 in the layout's units, which are narrowed to 3/4 when drawn. The
// game positions the clock and money digits at panes of this layout, so they follow.
// Animations rewrite a pane's translation (the stamina bar's left end, every frame), so this runs
// just before the matrix is made from it; the value written is remembered, and a translation that
// no longer matches it is the game's new one.
struct Moved { float game, ours; };
std::unordered_map<uint32_t, Moved> s_moved;
uint32_t s_hud_root = 0;

void MoveOut(CPUContext &ctx, uint32_t pane, float by) {
  const float x = ctx.mmu.read_f32(pane + kTranslate);
  auto it = s_moved.find(pane);
  float game = x;
  if (it != s_moved.end() && it->second.ours == x) game = it->second.game;
  // every widget is on one side or the other (the stamina bar's left cap comes within 36 of the
  // middle at full length); only the dungeon floor banner sits on the centre line
  const float side = game < -1.f ? -1.f : game > 1.f ? 1.f : 0.f;
  const float ours = game + side * by;
  s_moved[pane] = {game, ours};
  if (ours != x) ctx.mmu.write_f32(pane + kTranslate, ours);
}
// The frame's 2D layers are drawn in a fixed order by one function (0x8024C71C-0x8024CBB8).
// Those up to 0x8024CAE8 belong to the world (nameplates and their names, icons over people and
// things), placed by the game with the widened 3D camera; from 0x8024CAF0 on they are the screen's
// (the HUD and its text, pop-ups, menus), laid out on the 640x480 screen.
constexpr uint32_t kLayersBegin = 0x8024C71C, kLayersEnd = 0x8024CBB8, kScreenLayers = 0x8024CAF0;
// The HUD's text (clock, date, money, the Help and Check labels) is its own layer, placed where
// the HUD's panes were when it was made, before they moved out: each piece moves to its side as
// the panes did. The dungeon floor banner's text is the only HUD text near the middle.
// The button icons by the labels share a layer with the button guides of menus, which are
// nearer the middle.
// The NPC tracker's face (a sprite, layer 0x8024CB18) is placed the same way as the HUD's text.
constexpr uint32_t kHudLayouts = 0x8024CB10, kHudSprites = 0x8024CB18, kHudText = 0x8024CB20,
                   kButtonIcons = 0x8024CAF8;

// the layer being drawn: the first return address on the stack inside the layer function
uint32_t Layer(CPUContext &ctx) {
  auto in = [](uint32_t a) { return a >= kLayersBegin && a < kLayersEnd; };
  if (in(ctx.lr)) return ctx.lr;
  uint32_t sp = ctx.gpr[1];
  for (int i = 0; i < 16; ++i) {
    sp = ctx.mmu.read32(sp);
    if (sp < 0x80000000u || sp >= 0x81800000u) break;
    const uint32_t lr = ctx.mmu.read32(sp + 4);
    if (in(lr)) return lr;
  }
  return 0;
}
// Whether the field HUD is on screen: its layout was drawn. Menus (the rucksack, the TV listings,
// the map) draw their text and button icons in the same layers as the HUD's, with the HUD hidden.
// Layers come in order each frame, so a layer number lower than the last starts a new frame;
// layers drawn before the HUD's layouts go by the last frame.
uint32_t s_layer_last = 0;
bool s_hud_now = false, s_hud_prev = false;
// the layout being drawn is the field HUD's (menu_FLD_000's widgets, FLD_000c_PC): other layouts
// drawn in its layer while it is up - the card of an item picked up - are not HUD (its size)
bool s_lyt_hud = false;
// The quick tool switch's ring is drawn as sprites in the HUD's sprite layer, where a piece 0.3 off
// the centre goes to its side: an icon turning round the ring crossed that and jumped to the edge.
// While it shows (the field's open screen, 0x8050C2D0, is 16: ap_menumouse.cpp - also for text
// boxes), only pieces near the edges (0.7) go to the sides; in the lower half the renderer keeps
// 0.3 (renderer_gl.cpp: the NPC tracker's face, at -0.63, stayed behind when a text box opened).
bool ToolRingShown(CPUContext &ctx) { return (int32_t)ctx.mmu.read32(0x8050C2D0) == 16; }
// the nameplates drawn this frame (layout units: x right, y up from the screen centre), for their
// names (AP_WideTextEntry)
struct Plate { float x, y; float shift[4]; bool shifted; };  // (shift: AP_GameInterpNameplate's, for its name)
std::vector<Plate> s_plates;
const Plate *s_name_plate = nullptr;  // the plate of the name being drawn (AP_WideTextEntry)
size_t s_names = 0;  // names drawn this frame
// The nameplates' layers (layouts 0x8024CAE0, names 0x8024CAE8) also draw the home menus and
// shops; their text there goes with the menu, not by itself as a name does.
constexpr uint32_t kPlateLayouts = 0x8024CAE0, kPlateText = 0x8024CAE8;
bool s_world_menu_now = false;

// The menus' highlight (the layout CMN_000_select) for the renderer, which notes where on the
// screen it is drawn for the mouse (hle/ap_menumouse.cpp): CP 0xF7 = 1 or 2 before it, 0 before any
// other 2D of the game's
// (1 = in the menus' layer 0x8024CAF0, 2 = in the pop-ups' 0x8024CB40)
uint32_t s_select_tagged = 0;
// Which of the highlights is the menu's own: while an item is carried a second one marks the slot it
// came from (another layout instance; drawn before or after the moving one depending on the menu).
// The menu's own is the one drawn when only one is (the last frame with a single one).
// (when more than one is drawn and none of them is the remembered one - it belonged to an earlier
// menu: the Friends page's "Track this person?" Yes/No draws two from its first frame - the first
// drawn is taken)
struct SelectSeen { uint32_t main = 0, first_now = 0; int count_now = 0; bool main_now = false; };
SelectSeen s_select_seen[3];  // (the menus', the pop-ups', the home menus' and shops' layer)
void SelectTag(CPUContext &ctx, uint32_t which) {
  if (!which && !s_select_tagged) return;
  s_select_tagged = which;
  ctx.mmu.write8(0xCC008000, 0x08), ctx.mmu.write8(0xCC008000, 0xF7), ctx.mmu.write32(0xCC008000, which);
}

void NoteLayer(uint32_t layer) {
  if (!layer) return;
  if (layer < s_layer_last) {
    for (SelectSeen &ss : s_select_seen) {
      if (ss.count_now == 1 || (ss.count_now > 1 && !ss.main_now)) ss.main = ss.first_now;
      else if (ss.count_now == 0) ss.main = 0;
      ss.count_now = 0, ss.main_now = false;
    }
    s_hud_prev = s_hud_now;
    s_hud_now = s_world_menu_now = false;
    s_plates.clear();
    s_names = 0;
  }
  s_layer_last = layer;
}

// (The full-screen menus hide the field HUD, so it being drawn is enough. Also counting any layout
// in the menu layer as "a menu is showing" took the HUD's text back to the middle while a small
// pop-up - an item picked up - was up, off its moved-out panels.)
bool HudShowing(uint32_t layer) { return layer > kHudLayouts ? s_hud_now : s_hud_prev; }
// a layer of the field HUD's while it is up (menus draw in the same layers with it hidden): its
// pieces are marked (0x40 in the kind) for the HUD size (settings::HudScale, renderer_gl.cpp)
bool HudPiece(uint32_t layer) {
  return ((layer == kHudLayouts && s_lyt_hud) || layer == kHudSprites || layer == kHudText || layer == kButtonIcons) && HudShowing(layer);
}

// The hearts of players 2-4 (the pointers that rub villagers and animals) and their "2P" labels: sprites
// in the HUD's sprite layer, but they belong where the pointer is, not to a side of the screen (taken for
// the HUD's, a heart jumped sideways a third of the way across, and was off its pointer elsewhere).
// 0x801DA954 queues them, two sprites each: the matrix (0x80064C44, r4), then the texture (0x80064D00),
// into the layer's list (r3 + 0). The matrix's copy there, which the frame's draws load - and the
// in-between ones move (ap_gameinterp.cpp) - tells the sprite. NWII_HEARTFIX=0: as before.
std::atomic<uint32_t> s_heart_shown{0};
struct HeartMtx { uint32_t addr = 0; uint64_t frame = 0; };
HeartMtx s_heart_mtx[16];
size_t s_heart_next = 0;
bool HeartQueued(CPUContext &ctx) {  // (0x80064C44)
  if (ctx.lr != 0x801DAA3C) return false;
  // What the heart rubs is found with its y as one of the picture's 448 lines (0x801DAE4C), but the
  // sprites' 480 are drawn over the same picture: drawn there, it was above what it rubs, 27 lines at
  // the bottom. (r29: its player's place, x, y)
  if (ctx.gpr[29] == 0x805D5F6C) s_heart_shown = SDL_GetTicks() | 1u;  // (player 2's)
  const uint32_t y = ctx.gpr[4] + 28;
  ctx.mmu.write_f32(y, ctx.mmu.read_f32(y) + ctx.mmu.read_f32(ctx.gpr[29] + 4) * (480.f / 448.f - 1.f));
  return false;
}
bool HeartTexture(CPUContext &ctx) {  // (0x80064D00: the matrix is the list's last node now)
  if (ctx.lr != 0x801DAA4C) return false;
  const uint32_t root = ctx.mmu.read32(ctx.mmu.read32(ctx.gpr[3]) + 4);
  const uint32_t last = root ? ctx.mmu.read32(root + 12) : 0;
  if (last) s_heart_mtx[s_heart_next++ % std::size(s_heart_mtx)] = {ctx.mmu.read32(last + 28), nwii_game_frames()};
  return false;
}
const bool s_heart_fix = [] {
  const char *e = std::getenv("NWII_HEARTFIX");
  if (e && std::atoi(e) == 0) return false;
  nwii_native_hook(0x80064C44, HeartQueued), nwii_native_hook(0x80064D00, HeartTexture);
  return true;
}();
// x: where this draw has it
bool HeartSprite(CPUContext &ctx, float *x) {
  if (!s_heart_fix || ctx.pc != 0x80302688 || ctx.gpr[4] != 0) return false;
  const uint64_t now = nwii_game_frames();
  for (const HeartMtx &h : s_heart_mtx)  // (a list lives two ticks at most; its memory is used again after)
    if (h.addr && h.addr == ctx.gpr[5] && now - h.frame <= 2) {
      *x = ctx.mmu.read_f32(ctx.gpr[5] + 12);
      return true;
    }
  return false;
}
} // namespace
// Whether player 2's heart is on the screen (drawn in the last moments), for the mouse's cursor (ap_kpad.cpp)
bool nwii_heart_shown() {
  const uint32_t t = s_heart_shown.load(std::memory_order_relaxed);
  return t && SDL_GetTicks() - t < 150;
}

bool nwii_widescreen();
extern std::atomic<int> g_wide_dump;  // renderer_gl.cpp (F10)
FILE *WideDumpFile();

void AP_GameInterpSlot(CPUContext &ctx);  // ap_gameinterp.cpp
void MenuMouseLayout(uint32_t layer, const std::string &first, float item_x, float item_y);  // ap_menumouse.cpp
void MenuMouseArrows(float lx, float ly, float rx, float ry, bool character);  // ap_menumouse.cpp
void MenuMouseTabs(int n, const float *x, float y, int current);  // ap_menumouse.cpp
void MenuMouseRace();  // ap_menumouse.cpp: an animal race's display is up
void MenuMouseBook();  // ap_menumouse.cpp: a book is open (the bookshelf's), or a letter (the mailbox's)
bool AP_GameInterpNameplate(CPUContext &ctx, float *shift);  // ap_gameinterp.cpp
void AP_GameInterpPlatesRestore(CPUContext &ctx);
void AP_GameInterpKeepWord(CPUContext &ctx, uint32_t addr);
void AP_GameInterpGuidePane(CPUContext &ctx, uint32_t addr, float dx, float dy);
bool AP_GameInterpPanes();
bool AP_GameInterpPane(CPUContext &ctx, uint32_t pane, float ox, float oy, bool blend);
extern "C" void AP_Wide2D(CPUContext &ctx) {
  if (ctx.pc == 0x80302688) AP_GameInterpSlot(ctx);  // (shares the pre-hook)
  static const bool log = std::getenv("NWII_WIDELOG") != nullptr;
  (void)log;
  // the screen's layers narrow about the centre; the world's sprites each about their own origin;
  // the HUD's sprites (the tracker's face, the buttons by the labels) toward their side. The text
  // is tagged string by string (AP_WideTextEntry).
  const uint32_t layer = Layer(ctx);
  NoteLayer(layer);
  SelectTag(ctx, 0);
  // (narrowed about its own place, and not the HUD's: its size setting leaves it alone)
  if (float x; layer == kHudSprites && HeartSprite(ctx, &x)) {
    WideTag(ctx, 1, x / 320.f - 1.f, layer, true, false);
    return;
  }
  const bool screen = layer >= kScreenLayers || (layer == kPlateText && s_world_menu_now);
  const bool text = ctx.pc == 0x80051F04;
  // Hide button prompts (the settings): the field's corner prompt icons share their layer with
  // menus' button guides; kind 4 is kind 2's side rule, and the renderer drops what of it lies in
  // the top-right corner
  const bool hide = !text && layer == kButtonIcons && settings::HidePrompts() && HudShowing(layer);
  if (!nwii_widescreen() && hide) {
    WideTag(ctx, 4, 0.7f, layer, true);
    return;
  }
  if (!nwii_widescreen()) {
    if (screen) WideTag(ctx, 0, 0.f, layer, true);
    return;
  }
  const bool ring = ToolRingShown(ctx);
  if (!text && (layer == kHudText || layer == kHudSprites) && HudShowing(layer)) WideTag(ctx, 2, ring ? 0.7f : 0.3f, layer, true);
  else if (!text && layer == kButtonIcons && HudShowing(layer)) WideTag(ctx, hide ? 4 : 2, 0.7f, layer, true);
  else if (screen) WideTag(ctx, 0, 0.f, layer, true);
  else WideTag(ctx, 3, 0.f, layer);
}

// 0x80051878 (draws one queued string at f1, f2 - pixels from the top-left), from AP_TextEntry
// (ap_gameinterp.cpp): a name on a nameplate narrows about its plate (narrowed letter by letter
// they came apart: "N  ikki"), the HUD's strings (clock, date, money, labels) toward their side
// with their panels, as whole strings
bool AP_WideTextEntry(CPUContext &ctx) {
  const uint32_t layer = Layer(ctx);
  const float x = (float)ctx.fpr[1], y = (float)ctx.fpr[2];
  const bool wide = nwii_widescreen();
  s_name_plate = nullptr;
  // Hide button prompts (the settings): the labels of the field's corner prompts (Help, Check, Use...),
  // starting right of 0.55 in the top half (the money is at the bottom; the floor banner's text
  // ends at 0.35) are not drawn; their icons are dropped by the renderer (AP_Wide2D: kind 4)
  if (layer == kHudText && settings::HidePrompts() && HudShowing(layer) && x / 320.f - 1.f >= 0.55f && y < 240.f) return false;
  if (wide && layer == kHudText && HudShowing(layer)) {
    const float l = x / 320.f - 1.f;  // (its left end)
    // The dungeon floor banner (menu_FLD_000's dungeon_w: 304 wide at the centre, 178 up) stays in
    // the middle, and so does its text: the mine's name and the floor, a piece per character, the
    // last ("F") starting 112 right of the centre (0.35), which the side rule took to the right edge.
    // (The Help/Check labels on the same row start beyond 0.6.)
    const bool on_banner = std::fabs((240.f - y) - 178.f) < 28.f && l > -0.475f && l < 0.475f;
    WideTag(ctx, 1, on_banner ? 0.f : l >= 0.3f ? 1.f : l <= -0.45f ? -1.f : 0.f, layer, true);
  } else if (layer == kPlateText && !s_world_menu_now) {
    // The game draws the plates, then their names in the same order: the k-th name goes with the
    // k-th plate when it sits on it; otherwise the plate whose middle is nearest the name's
    // (choosing by height alone took a neighbour's plate when two stood side by side)
    const float tx = x - 320.f, ty = 240.f - y;
    auto on = [&](const Plate &p) { return tx >= p.x - 120.f && tx <= p.x + 30.f && std::fabs(ty - p.y) < 40.f; };
    const Plate *best = s_names < s_plates.size() && on(s_plates[s_names]) ? &s_plates[s_names] : nullptr;
    if (!best)
      for (const auto &p : s_plates)
        if (on(p) && (!best || std::fabs(tx + 25.f - p.x) + std::fabs(ty - p.y) < std::fabs(tx + 25.f - best->x) + std::fabs(ty - best->y)))
          best = &p;
    static const bool plog = std::getenv("NWII_PLATELOG") != nullptr;
    if (plog) {
      std::printf("[PLATE] name %zu at (%.0f %.0f) ->", s_names, tx, ty);
      for (size_t k = 0; k < s_plates.size(); ++k)
        std::printf(" %s(%.0f %.0f)", &s_plates[k] == best ? "*" : "", s_plates[k].x, s_plates[k].y);
      std::printf("\n");
    }
    ++s_names;
    s_name_plate = best;
    if (!wide) return true;
    if (best) WideTag(ctx, 1, best->x / 320.f, layer);
    else WideTag(ctx, 3, 0.f, layer);
  }
  return true;
}
// the shift of the plate under the name AP_WideTextEntry just saw (see AP_GameInterpNameplate)
bool AP_WideNameShift(float *shift) {
  if (!s_name_plate || !s_name_plate->shifted) return false;
  std::copy(s_name_plate->shift, s_name_plate->shift + 4, shift);
  return true;
}

static bool s_lyt_plate = false;  // the layout being drawn is a nameplate
// an in-between draw: the layout's panes between last tick's places and this one's (AP_GameInterpPane)
static void BetweenPanes(CPUContext &ctx, uint32_t root, float ox, float oy) {
  int guard = 0;
  auto walk = [&](auto &&self, uint32_t pane, bool blend) -> void {
    if (++guard > 1024) return;
    blend = AP_GameInterpPane(ctx, pane, ox, oy, blend);
    ForChildren(ctx, pane, [&](uint32_t c) { self(self, c, blend); });
  };
  walk(walk, root, true);
}

static void LytCamera(CPUContext &ctx);
extern "C" void AP_LytCamera(CPUContext &ctx) {
  const uint32_t root = ctx.mmu.read32(ctx.gpr[4] + kLayoutRoot);
  LytCamera(ctx);
  // (after it: what it notes for the mouse and the widescreen are the places the logic left)
  if (root && !s_lyt_plate && AP_GameInterpPanes()) BetweenPanes(ctx, root, 0.f, 0.f);
}

static void LytCamera(CPUContext &ctx) {
  static const bool log = std::getenv("NWII_LYTLOG") != nullptr;
  const bool dump = g_wide_dump.load() > 0;
  AP_GameInterpPlatesRestore(ctx);  // (the plate before this layout has been drawn)
  const uint32_t root = ctx.mmu.read32(ctx.gpr[4] + kLayoutRoot);
  if (!root) return;
  uint32_t first = 0;
  bool hud = false, nameplate = false;
  int n = 0;
  bool updown = false;  // (a number selector: the shipping bin's how-many - its updown_w panes)
  ForChildren(ctx, root, [&](uint32_t c) {
    if (!first) first = c, nameplate = PaneName(ctx, c) == "SUB_006_w";
    ++n;
    if (!updown && PaneName(ctx, c) == "updown_w") updown = true;
    if (!hud && PaneName(ctx, c) == "FLD_000_windmill") hud = true;
  });
  const uint32_t layer = ctx.mmu.read32(ctx.gpr[1] + 0x24);  // the draw loop's caller
  s_lyt_plate = nameplate;
  if (nameplate && AP_GameInterpPanes()) {  // (its own animation; its place comes next)
    const uint32_t item = ctx.gpr[3] - 0x2C;
    BetweenPanes(ctx, root, ctx.mmu.read_f32(item + 0x08), ctx.mmu.read_f32(item + 0x0C));
  }
  Plate plate{};
  if (nameplate) plate.shifted = AP_GameInterpNameplate(ctx, plate.shift);
  // (The layout is drawn with its panes' matrices as the logic left them - the plate's place is
  // in each of them, not read from the item again: so the move goes into those, for this draw)
  // (shift: {this draw's move, the in-between picture's} - the second for the renderer when it
  // builds that picture from this draw)
  if (plate.shifted && (plate.shift[0] != 0.f || plate.shift[1] != 0.f || plate.shift[2] != 0.f || plate.shift[3] != 0.f)) {
    int guard = 0;
    auto move = [&](auto &&self, uint32_t pane) -> void {
      if (++guard > 64) return;
      for (int c = 0; c < 2; ++c) {
        if (plate.shift[c] == 0.f) continue;
        const uint32_t a = pane + kGlbMtx + 12 + 16 * c;
        AP_GameInterpKeepWord(ctx, a);
        ctx.mmu.write_f32(a, ctx.mmu.read_f32(a) + plate.shift[c]);
      }
      AP_GameInterpGuidePane(ctx, pane + kGlbMtx, plate.shift[2] - plate.shift[0], plate.shift[3] - plate.shift[1]);
      ForChildren(ctx, pane, [&](uint32_t c) { self(self, c); });
    };
    move(move, root);
  }
  NoteLayer(layer);
  if (hud) s_hud_now = true;
  s_lyt_hud = first && PaneName(ctx, first).rfind("FLD_000", 0) == 0;
  if (layer == kPlateLayouts && !nameplate) s_world_menu_now = true;
  // (a nameplate: where this draw has it)
  const float item_x = ctx.mmu.read_f32(ctx.gpr[3] - 0x2C + 0x08) + plate.shift[0], item_y = ctx.mmu.read_f32(ctx.gpr[3] - 0x2C + 0x0C) + plate.shift[1];
  if (nameplate && s_plates.size() < 256) plate.x = item_x, plate.y = item_y, s_plates.push_back(plate);
  const std::string first_name = first ? PaneName(ctx, first) : std::string();
  bool own_select = false;
  // (the shops - the phone's too - draw theirs in the home menus' layer 0x8024CAE0: a grid as the
  // menus' is)
  if (n == 1 && first_name == "CMN_000_select" && (layer == 0x8024CB40 || layer == 0x8024CAF0 || layer == kPlateLayouts)) {
    SelectSeen &ss = s_select_seen[layer == 0x8024CB40 ? 1 : layer == kPlateLayouts ? 2 : 0];
    if (ss.count_now++ == 0) ss.first_now = root;
    ss.main_now |= ss.main == root;
    own_select = !ss.main || ss.main == root;
  }
  if (n == 1 && (own_select || first_name != "CMN_000_select")) MenuMouseLayout(layer, first_name, item_x, item_y);
  // a menu's page arrows (cursorL / cursorR beside the page's title: the rucksack's Rucksack, Friends,
  // Work pages): for clicking them (ap_menumouse.cpp)
  if ((layer == 0x8024CAF0 || layer == kPlateLayouts) && n > 2) {
    uint32_t l = 0, r = 0;
    // (a new game's Choose Your Character has them too, named cursor_L / cursor_R, beside the character)
    uint32_t cl = 0, cr = 0;
    bool character = false;
    // ...and its sub-tabs (panes tab_*: the Friends page's friends / livestock / pets / wild animals)
    float tx[8], ty = 0;
    int nt = 0;
    ForChildren(ctx, root, [&](uint32_t c) {
      const std::string nm = PaneName(ctx, c);
      if (nm == "cursorL") l = c;
      else if (nm == "cursorR") r = c;
      else if (nm == "cursor_L") cl = c;
      else if (nm == "cursor_R") cr = c;
      else if (nm == "Mdl_00_PC") character = true;
      else if (nm == "MINI_003_goal") MenuMouseRace();  // (the animal race's display: ap_kpad.cpp's race controls)
      else if (nm.compare(0, 4, "tab_") == 0 && (ctx.mmu.read8(c + 0xBB) & 1) && nt < 8)
        tx[nt++] = ctx.mmu.read_f32(c + kGlbMtx + 12), ty = ctx.mmu.read_f32(c + kGlbMtx + 28);
    });
    if (character) l = cl, r = cr;
    if (nt >= 2) MenuMouseTabs(nt, tx, ty, -1);
    if (l && r && (ctx.mmu.read8(l + 0xBB) & 1) && (ctx.mmu.read8(r + 0xBB) & 1))
      MenuMouseArrows(ctx.mmu.read_f32(l + kGlbMtx + 12), ctx.mmu.read_f32(l + kGlbMtx + 28), ctx.mmu.read_f32(r + kGlbMtx + 12),
                      ctx.mmu.read_f32(r + kGlbMtx + 28), character);
  }
  // a book open from the bookshelf (layout HOME_005, layer 0x8024CB10: its pages turn with the
  // stick's left/right), or a letter from the mailbox (HOME_009, the same): the mouse turns them
  // (ap_menumouse.cpp)
  if (layer == 0x8024CB10 && n > 2) {
    bool book = false;
    ForChildren(ctx, root, [&](uint32_t c) {
      const std::string nm = PaneName(ctx, c);
      book = book || nm == "HOME_005_pageR" || nm == "HOME_009_w";  // (a book; a letter from the mailbox)
    });
    if (book) MenuMouseBook();
  }
  // (a list's scroll arrow under a pop-up's list - the Friends list's down arrow sits behind the
  // "Track this person?" Yes/No - isn't for clicking: a click on "No" scrolled the list)
  const bool arrow_behind = layer != 0x8024CB40 && s_select_seen[1].main != 0;
  // (and the choice windows, SUB_003_Mcursor - placed at the middle of their list: where a pop-up's
  // list ends)
  // (and the lists' scroll arrows, CMN_000_scrollC: for clicking them)
  SelectTag(ctx, own_select                                                         ? (layer == 0x8024CB40 ? 2 : 1)
                 : n == 1 && layer == 0x8024CB40 && first_name == "SUB_003_Mcursor" ? 3
                 : n == 1 && first_name == "CMN_000_scrollC" && !arrow_behind      ? 4
                 : updown                                                           ? 5
                                                                                    : 0);
  if (nwii_widescreen()) {
    if (hud) s_hud_root = root;
    static bool addrlog = std::getenv("NWII_HUDADDR") != nullptr;
    if (hud && addrlog) {
      addrlog = false;
      ForChildren(ctx, root, [&](uint32_t c) { std::printf("[HUDADDR] %08x %s\n", c, PaneName(ctx, c).c_str()); });
    }
    // A layout in the world's layers (a nameplate, menu_SUB_006 in layer 0x8024CAE0, or another
    // over someone) sits where the game placed it: it keeps that place and narrows about it. The
    // screen's layouts (the HUD, its pop-ups, the menus - the home menus such as the bookshelf
    // share the nameplates' layer) narrow about the screen centre as one picture, except the
    // HUD's other layouts (the player's portrait), placed where the HUD's panes were before they
    // moved out: each goes toward its side.
    // (A layout's place is its item's x: r3 is the item's draw info, item + 0x2C, and the item
    // holds x, y at +0x08/+0x0C - this tick's, or with the game-side interpolation the in-between
    // one; the panes' global matrices are a draw old, and the draw info's matrix is reset.)
    float anchor = 0.f;
    const float x = first ? ctx.mmu.read_f32(first + kGlbMtx + 12) / 320.f : 0.f;
    const bool world = layer < kScreenLayers && !(layer == kPlateLayouts && !nameplate);
    if (world) anchor = item_x != 0.f ? item_x / 320.f : x;
    else if (layer == kHudLayouts && !hud && HudShowing(layer))
      anchor = x <= -0.3f ? -1.f : x >= 0.3f ? 1.f : 0.f;
    WideTag(ctx, 1, anchor, layer, !world);
  } else if (!nameplate && layer >= kPlateLayouts) {
    WideTag(ctx, 0, 0.f, layer, true);  // (no in-between frame for the screen's layouts)
  }
  // NWII_SELECTLOG=1: where the common selection highlight (CMN_000_select) goes
  static const bool slog = std::getenv("NWII_SELECTLOG") != nullptr;
  if (slog && first && (PaneName(ctx, first) == "CMN_000_select" || PaneName(ctx, first) == "SUB_003_Mcursor")) {
    static std::unordered_map<uint32_t, std::pair<float, float>> last;  // (by layout)
    auto it = last.find(root);
    if (it == last.end() || it->second != std::make_pair(item_x, item_y))
      std::printf("[SELECT] t=%.2f layer %08x root %08x %s (%.1f %.1f)\n", SDL_GetTicks() / 1000.0, layer, root, PaneName(ctx, first).c_str(), item_x, item_y);
    last[root] = {item_x, item_y};
  }
  // NWII_PANEDUMP=1: each layout's pane tree with the panes' global x, y (layout units), every 2 s
  static const bool pdump = std::getenv("NWII_PANEDUMP") != nullptr;
  if (pdump) {
    static std::unordered_map<uint32_t, uint32_t> last;
    const uint32_t now = SDL_GetTicks();
    if (now - last[root] >= 2000) {
      last[root] = now;
      std::printf("[PANES] t=%.1f layer %08x root %08x item (%.0f %.0f)\n", now / 1000.0, layer, root, item_x, item_y);
      std::function<void(uint32_t, int)> walk = [&](uint32_t p, int depth) {
        ForChildren(ctx, p, [&](uint32_t c) {
          std::printf("[PANES] %*s%s %08x (%.1f %.1f) vis %u alpha %u\n", 2 * depth, "", PaneName(ctx, c).c_str(), c,
                      ctx.mmu.read_f32(c + kGlbMtx + 12), ctx.mmu.read_f32(c + kGlbMtx + 28), ctx.mmu.read8(c + 0xBB) & 1,
                      ctx.mmu.read8(c + 0xB8));
          if (depth < 6) walk(c, depth + 1);
        });
      };
      walk(root, 1);
    }
  }
  if (dump && WideDumpFile()) {
    std::string names;
    int k = 0;
    ForChildren(ctx, root, [&](uint32_t c) { if (k++ < 6) names += PaneName(ctx, c) + " "; });
    std::fprintf(WideDumpFile(), "[LYT] layer=%08X hud=%d showing=%d first_glb_x=%.3f %s\n", layer, (int)hud,
                 (int)HudShowing(layer), first ? ctx.mmu.read_f32(first + kGlbMtx + 12) / 320.f : 0.f, names.c_str());
  }
  if (log) {
    const std::string name = first ? PaneName(ctx, first) : "-";
    const float fx = first ? ctx.mmu.read_f32(first + kTranslate) : 0, fy = first ? ctx.mmu.read_f32(first + kTranslate + 4) : 0;
    static std::set<std::string> seen;
    char key[160];
    std::snprintf(key, sizeof key, "%08x %-16s n=%d first=(%.0f,%.0f) glb_x=%.0f item=(%.0f,%.0f)", layer, name.c_str(), n, fx, fy,
                  first ? ctx.mmu.read_f32(first + kGlbMtx + 12) : 0.f, ctx.mmu.read_f32(ctx.gpr[3] - 0x2C + 0x08),
                  ctx.mmu.read_f32(ctx.gpr[3] - 0x2C + 0x0C));
    if (seen.size() < 2000 && seen.insert(key).second) std::printf("[LYT] %s\n", key);
  }
}

extern "C" void AP_LytPaneMtx(CPUContext &ctx) {
  if (s_hud_root && ctx.mmu.read32(ctx.gpr[3] + kParent) == s_hud_root) MoveOut(ctx, ctx.gpr[3], 320.f / 3.f);
}

// GXSetProjection (0x8027CFF0, [hle_prehooks] "8027CFF0" = "AP_WideProj"): 2D the hooks above did
// not tag (3D models drawn flat: Finn on the help screens, shopkeepers) goes by its layer too.
extern "C" void AP_WideProj(CPUContext &ctx) {
  if (s_tag_pending) {
    s_tag_pending = false;
    return;
  }
  const uint32_t layer = Layer(ctx);
  NoteLayer(layer);
  if (layer >= kScreenLayers || (layer == kPlateText && s_world_menu_now)) WideTag(ctx, 0, 0.f, layer, true);
  else if (nwii_widescreen()) WideTag(ctx, 3, 0.f, layer);
  s_tag_pending = false;
}
