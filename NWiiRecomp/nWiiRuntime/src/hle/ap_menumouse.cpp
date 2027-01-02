// Mouse in the game's menus (local addition for Harvest Moon: Animal Parade, RBIEE9).
//
// The game never uses player 1's Wii Remote pointer: its only readers (0x8004BCE8/0x8004BE08,
// 0x8004C760) are a developer controller-test screen and the 2P-4P hearts. Every menu is driven by
// the stick and buttons. So the mouse steers a menu's own highlight instead: when it moves, the
// Nunchuk stick is nudged (as the player would) toward it until the highlight is under it; a click
// made meanwhile waits until it has arrived, so A always takes what is under the mouse. Using the
// stick yourself stops it.
//
// The menus draw their highlight with one layout, CMN_000_select; it is drawn only while such a
// menu is open. Its layer tells the kind of menu:
//   layer 0x8024CAF0  grids - the rucksack (10 x 3 slots), the storages (toolbox + rucksack side by
//                     side, 5 + 5 columns, scrolling) ...: steered both ways
//   layer 0x8024CB40  choice lists (Yes/No, Sleep/Stay awake): up and down only, with the mouse over
//                     the list; in front of a grid when both are drawn (the load screen's Yes/No
//                     over its file list: following the file list's highlight made it flicker)
// Where it is comes from the renderer, which notes the screen rectangle the first one in each
// picture covers (ap_widescreen.cpp tags it): the layouts' own places are not the screen's (the
// load screen's Yes/No is drawn well left of its place, the storages' grids smaller), and steering
// by them sent the highlight back and forth. The highlight has arrived when the mouse is within
// half a slot of its middle (the rectangle itself is bigger than a slot: a list's covers two rows
// and more); the slot spacing is each nudge's move. Otherwise nothing about a menu's slots is
// assumed: the steering stops along an axis when a
// nudge goes past the mouse (it is between slots), wraps round (moved away: nudged back once) or
// does nothing (the end of a list, or a list that scrolls).
//
// The mouse wheel: in such a menu each notch moves the highlight a row (up or down: lists scroll) -
// or, in a menu with page arrows whose rows all show (the rucksack), turns the page (down = the next);
// in the field it is the quick tool switch (shown with the D-pad's down, tools stepped with its
// left and right): the first notch shows it, each one after turns it a tool (down = the next), and a
// switch the wheel showed is put away after 1.5 s without one. The game keeps the field's open
// screen in 0x8050C2D0 (set by 0x801241DC: -1 none, 16 the tool switch, others the rucksack, map...).
//
// The layouts are seen by AP_LytCamera (ap_widescreen.cpp), the input by AP_KPADRead (ap_kpad.cpp),
// both on the game thread; the wheel comes from the window's events (core/main.cpp).
#include "runtime/cpu_context.h"
#include <SDL.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <array>
#include <set>
#include <string>
#include <vector>

uint64_t nwii_game_frames();  // ap_gameinterp.cpp
bool nwii_widescreen();       // hle/gx/renderer_gl.cpp
extern std::atomic<bool> nwii_slot_waiting;  // hle/ap_holditem.cpp: a slot pressed waits for the button's let-go or a drag
extern std::atomic<bool> nwii_item_menu;     // hle/ap_holditem.cpp: the rucksack's menu for an item is up
bool nwii_select_box(int kind, float *box);  // hle/gx/renderer_gl.cpp: the highlight on the screen
int nwii_choice_windows(float (*boxes)[4]);  // hle/gx/renderer_gl.cpp: the choice windows drawn
int nwii_scroll_arrows(float (*boxes)[4]);   // ...the lists' scroll arrows drawn
bool nwii_cam_mouse(float *dx, float *dy);   // hle/ap_kpad.cpp: the captured mouse's moves (camera aim)
void nwii_camera_out();                      // hle/gx/renderer_gl.cpp: the camera is out (its view kept for photos)
int32_t nwii_world_var(int n);  // core/script.cpp: a world variable (54 the map's category, 55 the map)
void nwii_native_hook(uint32_t addr, bool (*fn)(nwii::runtime::CPUContext &));  // core/script.cpp
unsigned nwii_picture_lines();               // the picture's lines (448: stretched to the window)
void nwii_select_scale(int kind, float *sx, float *sy);  // screen units per layout unit

bool nwii_playcam_moved();  // hle/ap_orbit.cpp
namespace {
constexpr uint32_t kGridLayer = 0x8024CAF0, kListLayer = 0x8024CB40;
constexpr uint32_t kShopLayer = 0x8024CAE0;  // (the shops' - the phone's too - and home menus': as a grid)

struct Highlight {
  uint64_t frame = ~0ull;  // the frame it was last drawn in
  float x = 0, y = 0;
  uint32_t layer = 0;      // the layer it was drawn in (the menus' grids, or the shops')
};
Highlight s_grid, s_list;

// steering
bool s_engaged = false;       // the mouse moved: steer until the highlight is under it
float s_last_px = 2, s_last_py = 2;
bool s_blocked[2] = {false, false};
// the slot spacing along x, y (screen units; learnt from each nudge's move: the highlight's
// rectangle is bigger than a slot - a list's covers two rows and more)
float s_step[2] = {0.11f, 0.2f};
bool s_step_seen[2] = {false, false};
// Ends found (a nudge from there wrapped round): never nudged past again. Kept for the session, by
// the menu kind and where on the screen the highlight is (and its width: menus' lists differ): the
// game's lists come back in the same places (the Yes/No boxes), so the probe that found an end - a
// visible jump to the other end and back - is made once, not every time a box opens. An end the
// highlight is later seen beyond (a longer list in the same place) is dropped.
struct End { int kind, axis, dir; float at, other, width; };
std::vector<End> s_ends;
bool Same(float a, float b) { return std::fabs(a - b) < 0.01f; }
bool AtEnd(int kind, int axis, int dir, float at, float other, float width) {
  for (const End &e : s_ends)
    if (e.kind == kind && e.axis == axis && e.dir == dir && Same(e.at, at) && Same(e.other, other) && Same(e.width, width)) return true;
  return false;
}
void SeenAt(int kind, float x, float y, float width) {  // (drops ends the highlight is beyond)
  for (size_t i = 0; i < s_ends.size();) {
    const End &e = s_ends[i];
    const float at = e.axis ? y : x, other = e.axis ? x : y;
    if (e.kind == kind && Same(e.other, other) && Same(e.width, width) && (at - e.at) * e.dir > 0.02f) s_ends.erase(s_ends.begin() + i);
    else ++i;
  }
}
int s_axis = -1, s_dir = 0;   // the nudge being made (axis 0 x / 1 y, direction +1/-1; layout y and
                              // the stick's y both point up)
int s_phase = 0;              // reads into it
float s_from = 0;             // the highlight's place along the axis when it was made
int s_back_axis = -1, s_back_dir = 0;  // a nudge back to make (one wrapped round)
bool s_backing = false;       // the nudge under way is that one (it moves "the wrong way" too)
bool s_jump_moving = false;  // (Direct: this read started a jump to another choice / row)
bool s_click = false;         // a click waiting for the highlight
int s_click_reads = 0;        // reads the deferred A is held for
int s_kind = 0;               // 1 grid, 2 list (when it changes, everything starts over)
// (one read pushed, one let go: ~15 slots a second, none missed - the game reads once a tick;
// NWII_MENUPUSH=<reads> for longer pushes)
const int kPush = std::getenv("NWII_MENUPUSH") ? std::max(1, std::atoi(std::getenv("NWII_MENUPUSH"))) : 1;
constexpr int kWait = 20;     // reads to wait for a nudge to show before trying it again (a carried
                              // item moves more slowly)
constexpr int kRest = 2;      // reads the stick rests between nudges (pushed again at once, every
                              // other one was ignored)
int s_rest = 0;
// the highlight slides to its new place over a few pictures (more slowly while an item is carried):
// a nudge is judged once it has stood still for kSettle reads - judged mid-slide, a part of the
// move was taken for the slot spacing, the mouse then seemed past the slot, and that direction was
// shut (the storage's rows) or the Yes/No went back and forth
constexpr int kSettle = 3;
float s_prev_c[2] = {0, 0};
int s_still = 0;
int s_tries = 0;              // the nudge was made again (one that did nothing)

// the wheel
std::atomic<int> s_wheel{0};  // notches not yet used (+ up)
int s_wheel_press = 0;        // reads left in a press made for it (then as many resting)
uint32_t s_wheel_buttons = 0; // its buttons
float s_wheel_stick = 0;      // or its stick (menus)
bool s_switch_ours = false;   // the wheel showed the tool switch
int s_switch_idle = 0;        // reads since its last notch
int s_switch_wait = 0;        // reads waiting for the switch to show
int s_switch_closing = 0;     // reads left in which notches wait for a switch the wheel put away
int s_switch_tries = 0;       // reads its direction has been pressed for without a turn
bool s_switch_held = false;   // the wheel holds a direction (last read)
constexpr int kToolSwitch = 16;
// The tool switch's ring, the object 0x805A7B28 (updated by 0x8017EF2C, moved by 0x8017F6A8)
constexpr uint32_t kRing = 0x805A7B28;
constexpr uint32_t kRingOffset = kRing + 0x50;  // how far it has turned towards the next slot
constexpr uint32_t kRingSpeed = kRing + 0x60;   // (a second)
constexpr uint32_t kRingSlot = kRing + 0x64;    // how far that slot is (12, more past empty ones)
constexpr uint32_t kRingState = kRing + 0x70;   // -1 none, 0 opening, 1 closing, 2 still, 3 turning on (right), 4 back
constexpr int kRingStill = 2, kRingOn = 3, kRingBack = 4;
constexpr uint32_t kDown = 0x0004, kRight = 0x0002, kLeft = 0x0001;

// ---- Direct selection: the game's menu cursor
// The menus keep their highlight in one cursor class (0x30 bytes; set up by 0x8016C2BC, moved by
// 0x8016C384/3F0/468/4AC (by n) and 0x8016C4F4/5A8/668/6D4 (a step, for item grids), read by
// 0x8016C7D4 (x) / 0x8016C7E4 (y)):
//   +0x00 first column shown, +0x04 how far that scrolls, +0x08 first row shown, +0x0C how far,
//   +0x10 column within the view, +0x14 row within the view, +0x18 columns shown, +0x1C rows shown,
//   +0x20/+0x24 scrolled down/up this frame, +0x28/+0x2C wraps at the sides / at the top and bottom
// The readers' pre-hook (AP_CursorGet) notes which cursors the game reads; the one whose position
// changes as the highlight moves is the menu's. Once its slot spacing (layout units per column and
// row) is known - from one move of the highlight - the mouse sets the column and row within the view
// directly, every read: the highlight is under the mouse on the next picture, and a list can't be
// run past its end (the view's size bounds it). Beyond the view (a list that scrolls, the
// storages' other grid) the stick nudges as before.
constexpr uint32_t kCurCol = 0x10, kCurRow = 0x14, kCurCols = 0x18, kCurRows = 0x1C;
struct Cursor { uint32_t addr; uint64_t seen; int x, y; uint64_t born = 0; };  // (born: first read, or again after a pause)
Cursor s_cursors[16];
int s_ncursors = 0;
uint32_t s_active = 0;            // the menu's cursor, when known
uint64_t s_active_frame = 0;
// learnt spacing (layout units per column / row, signed: the direction the highlight moves as the
// index grows), by the kind of menu and its view's size (rucksack 10 x 3, a Yes/No 1 x 2...)
// (and the layer: the phone's shop list and a shop's item list are both 1 x 4, 48 and 32 apart)
// (and the highlight's width, in 1/20ths of the screen: the bookshelf's lists are 1 x 4 in the shops'
// layer too, 44 apart, and wider)
struct Spacing { int kind, cols, rows; uint32_t layer; int width; float dx, dy; };
std::vector<Spacing> s_spacing;
int BoxWidth(int kind) {
  float b[4];
  return nwii_select_box(kind, b) ? (int)std::lround((b[2] - b[0]) * 20.f) : 0;
}
Spacing *FindSpacing(int kind, int cols, int rows, uint32_t layer) {
  const int w = BoxWidth(kind);
  for (Spacing &sp : s_spacing)
    if (sp.kind == kind && sp.cols == cols && sp.rows == rows && sp.layer == layer && sp.width == w) return &sp;
  return nullptr;
}
float s_hl_x = 0, s_hl_y = 0;     // the highlight's layout place at the last read
bool s_direct_wait = false;       // a column/row was set: wait for the highlight to get there
float s_want_lx = 0, s_want_ly = 0;
int s_direct_reads = 0;
// The game refreshes what goes with the highlight (the item's name and description, the sound) only
// in its own move code, so a jump is set one slot short and finished by one push of the stick: the
// menu's own move takes the last step, in the same read
int s_push_axis = -1, s_push_reads = 0;
float s_push_stick = 0;

bool Log() { static const bool on = std::getenv("NWII_MENUMOUSELOG") != nullptr; return on; }
bool Recent(const Highlight &h) {
  const uint64_t f = nwii_game_frames();
  return h.frame != ~0ull && f - h.frame <= 2;
}
// a menu highlight (a grid's or a list's) drawn in the last 10 frames
bool s_camera_out = false;  // (CameraEveryRead: the camera is out, not a list on the same screen)
bool MenuLately() {
  static uint64_t seen = ~0ull;
  if (Recent(s_list) || Recent(s_grid)) seen = nwii_game_frames();
  return seen != ~0ull && nwii_game_frames() - seen <= 10;
}
void Reset() {
  s_engaged = false, s_click = false, s_click_reads = 0, s_axis = -1, s_phase = 0, s_back_axis = -1, s_backing = false;
  s_blocked[0] = s_blocked[1] = false;
}
}  // namespace

// A cursor the game reads this frame (its readers' pre-hook, or a menu's update that reads it its own way)
namespace {
void NoteCursor(nwii::runtime::CPUContext &ctx, uint32_t a) {
  if (a < 0x80000000u || a >= 0x94000000u) return;
  const uint64_t f = nwii_game_frames();
  for (int i = 0; i < s_ncursors; ++i)
    if (s_cursors[i].addr == a) {
      if (f - s_cursors[i].seen > 2) s_cursors[i].born = f;
      s_cursors[i].seen = f;
      return;
    }
  int slot = s_ncursors < 16 ? s_ncursors++ : 0;
  for (int i = 0; i < 16 && s_ncursors == 16; ++i)
    if (s_cursors[i].seen < s_cursors[slot].seen) slot = i;  // (the longest unseen)
  s_cursors[slot] = {a, f, (int)ctx.mmu.read32(a) + (int)ctx.mmu.read32(a + kCurCol),
                     (int)ctx.mmu.read32(a + 8) + (int)ctx.mmu.read32(a + kCurRow), f};
  static const bool log = std::getenv("NWII_CURSORLOG") != nullptr;  // (each cursor when first read)
  if (log)
    std::printf("[CURSOR] %.1f s: %08x from %08x view %dx%d scrolls %d/%d\n", SDL_GetTicks() / 1000.0, a, (uint32_t)ctx.lr,
                (int)ctx.mmu.read32(a + kCurCols), (int)ctx.mmu.read32(a + kCurRows), (int)ctx.mmu.read32(a + 4), (int)ctx.mmu.read32(a + 0xC));
}
}  // namespace

// 0x8016C7D4 / 0x8016C7E4 (a cursor's x / y), pre-hook: the game reads this cursor
extern "C" void AP_CursorGet(nwii::runtime::CPUContext &ctx) { NoteCursor(ctx, ctx.gpr[3]); }
// 0x8017E5A4, pre-hook: the mailbox list's input, every frame it is open (r3 its object). Its cursor
// (object + 36, set up by 0x8016C2BC) is read through 0x8016C75C (row in the view) and 0x8016C94C
// (first row shown) instead of the x / y readers, so it is noted here: the list then jumps to the
// letter under the pointer like the others (rows are object +88 + row * +92 on the screen)
extern "C" void AP_MailListUpdate(nwii::runtime::CPUContext &ctx) { NoteCursor(ctx, ctx.gpr[3] + 36); }

// The save files' list (the load and save screens): its own object, updated by 0x80190C30 (r3 the
// object): +0x20 the file chosen (0-2, wrapping round), the highlight placed at +0x24 (x) and
// +0x28 + chosen * +0x2C (y, layout units)
uint32_t s_files = 0;
uint64_t s_files_frame = ~0ull;
extern "C" void AP_FileListUpdate(nwii::runtime::CPUContext &ctx) { s_files = ctx.gpr[3], s_files_frame = nwii_game_frames(); }

// The map (0x8017BA10 updates and draws it; r3 the map object): +0x268/+0x26C the cursor in map
// units, drawn at layout place scale * (cursor + zoom * k - offset), scale x = [0x806B6EA8] / +0x28,
// y = [0x806B6EAC] / +0x2C (the zoom); the bracket's layout item is +0x1C8 (+8 x, +0xC y). The
// bracket's place is from the map's top-left corner, y down: on the screen (640 x 480 layout units
// from the middle, y up) it is at (x - 318.5, 257.3 - y) - measured from screenshots of the
// bracket at known places (to ~2 units). The mouse sets the cursor so the bracket is under it; the
// wheel zooms (up = C, in; down = Z, out).
uint32_t s_map = 0;
uint64_t s_map_frame = ~0ull;
extern "C" void AP_MapUpdate(nwii::runtime::CPUContext &ctx) {
  s_map = ctx.gpr[3], s_map_frame = nwii_game_frames();
  static const bool mlog = std::getenv("NWII_MAPLOG") != nullptr;
  if (mlog && s_map_frame % 5 == 0) {
    auto f = [&](uint32_t a) { const uint32_t w = ctx.mmu.read32(a); float v; std::memcpy(&v, &w, 4); return v; };
    std::printf("[MAP] t=%.2f obj %08x cursor (%.1f %.1f) zoom (%.3f %.3f) off (%.1f %.1f) bracket (%.1f %.1f) k %.3f s (%.3f %.3f)\n", SDL_GetTicks() / 1000.0, s_map,
                f(s_map + 0x268), f(s_map + 0x26C), f(s_map + 0x28), f(s_map + 0x2C), f(s_map + 0x30), f(s_map + 0x34), f(s_map + 0x1C8 + 8),
                f(s_map + 0x1C8 + 0xC), f(0x806B6E58), f(0x806B6EA8) / f(s_map + 0x28), f(0x806B6EAC) / f(s_map + 0x2C));
  }
}

namespace {
float F(nwii::runtime::CPUContext &ctx, uint32_t a) {
  const uint32_t w = ctx.mmu.read32(a);
  float v;
  std::memcpy(&v, &w, 4);
  return v;
}
void SetF(nwii::runtime::CPUContext &ctx, uint32_t a, float v) {
  uint32_t w;
  std::memcpy(&w, &v, 4);
  ctx.mmu.write32(a, w);
}
int s_map_wheel_reads = 0;
uint32_t s_map_wheel_button = 0;
// The map's part of a read; true while the map is open
bool Map(nwii::runtime::CPUContext &ctx, bool valid, float px, float py, uint32_t &hold) {
  if (!s_map || nwii_game_frames() - s_map_frame > 2) return false;
  // the wheel: a press of C (zoom in) or Z (zoom out) per notch
  if (s_map_wheel_reads > 0) {
    if (s_map_wheel_reads > kRest + 1) hold |= s_map_wheel_button;
    --s_map_wheel_reads;
  } else if (const int w = s_wheel.load()) {
    s_wheel -= w > 0 ? 1 : -1;
    // (held 6 reads: a one-read press didn't zoom)
    s_map_wheel_button = w > 0 ? 0x4000u : 0x2000u, s_map_wheel_reads = 6 + kRest + 1;
    hold |= s_map_wheel_button, --s_map_wheel_reads;
  }
  static float last_px = 2, last_py = 2;
  if (!valid || (std::fabs(px - last_px) < 1e-4f && std::fabs(py - last_py) < 1e-4f)) return true;
  last_px = px, last_py = py;
  const float sx = F(ctx, 0x806B6EA8) / F(ctx, s_map + 0x28), sy = F(ctx, 0x806B6EAC) / F(ctx, s_map + 0x2C);
  if (!(std::fabs(sx) > 1e-4f) || !(std::fabs(sy) > 1e-4f) || !std::isfinite(sx + sy)) return true;
  const float lx = px * 320.f / (nwii_widescreen() ? 0.75f : 1.f), ly = -py * 240.f;  // (the pointer, layout units)
  const float bx = lx + 318.5f, by = 257.3f - ly;                                      // (where the bracket goes)
  const float k = F(ctx, 0x806B6E58);
  // bracket = s * (cursor + zoom * k - offset)
  const float cx = bx / sx - (F(ctx, s_map + 0x28) * k - F(ctx, s_map + 0x30));
  const float cy = by / sy - (F(ctx, s_map + 0x2C) * k - F(ctx, s_map + 0x34));
  if (std::isfinite(cx + cy)) SetF(ctx, s_map + 0x268, cx), SetF(ctx, s_map + 0x26C, cy);  // (the game keeps it in bounds)
  return true;
}
}  // namespace

// The title screen's New Game / Load Game: its own object, updated by 0x801AE524 (r3 the object):
// +0x94 the option (0 New Game, 1 Load Game; up/down wrap round). The options' text is at layout y
// -60 and -89 (x within about 70 of the middle), measured from screenshots
uint32_t s_title = 0;
uint64_t s_title_frame = ~0ull;
extern "C" void AP_TitleUpdate(nwii::runtime::CPUContext &ctx) { s_title = ctx.gpr[3], s_title_frame = nwii_game_frames(); }

// The name entry (a new game's "Your Name", and wherever the game asks for a name): its own object,
// updated by 0x801ABB84 (r3 the object; 0x801AB0CC its letters' input, 0x801AAD40 its buttons'):
// +0x30 0 the letters / 1 the buttons, +0x34/+0x38 the letter's column (0-14: three blocks of five)
// and row (0-5; both wrap round), +0x3C the button (0 Default, 1 Clear, 2 Select; -1 on the
// letters). The letter highlight's place: (block x + column % 5 * step x, block y + row * step y),
// blocks at +0x98 + 8 * block (x, y), steps +0xB0/+0xB4 (pixels from the top left, y down). Moving
// into a cell of the table at 0x803F5828 ({button, column, row}: the cells below columns 9-14, and
// columns 13-14 of the last row) goes to that button; from a button the stick's up/down goes back to
// the letters. The buttons' places in the same terms, measured from screenshots: Default (395, 403),
// Clear (473, 403), Select (560, 389).
uint32_t s_name = 0;
uint64_t s_name_frame = ~0ull;
extern "C" void AP_NameEntryUpdate(nwii::runtime::CPUContext &ctx) { s_name = ctx.gpr[3], s_name_frame = nwii_game_frames(); }

// A menu's page arrows (layout units from the middle, y up), from AP_LytCamera: a click on one
// presses the D-pad's left or right (the rucksack's pages)
float s_arrows[4];
uint64_t s_arrows_frame = ~0ull;
uint32_t s_arrow_button = 0;  // the D-pad button a click held on an arrow is pressing
// A shop's quantity arrows (CMN_000_shopC, one small layout each, the < and > beside every row's
// count; layout units): a click on one presses the D-pad's left (the < - the one with another to its
// right on its row) or right (>) - the count goes down or up: one push of the stick, the way the shop
// changes a count (its D-pad does nothing; the stick's left/right on the tabs switches the tab). Only the highlighted row's (its arrows
// are placed at the highlight's own y; the arrows' places are not where they show - they sit ~12
// units under their row - so the pointer's height is taken from the highlight's box on the screen)
float s_qty[32][2], s_qty_last[32][2];
int s_qty_n = 0, s_qty_last_n = 0;
uint64_t s_qty_frame = ~0ull;
int s_qty_dir = 0, s_qty_reads = 0;  // a click on one: the stick's push (-1 / +1), reads of it left
// (character: a new game's Choose Your Character - its arrows are big, and a click just beside one would be
// the A that takes the character shown and starts the game: they reach further there)
// (and that screen takes the stick only, not the D-pad)
float s_arrow_reach[2] = {24.f, 24.f};
bool s_arrow_stick = false;
int s_arrow_reads = 0;  // (reads of the stick's push given to this click)
void MenuMouseArrows(float lx, float ly, float rx, float ry, bool character) {
  s_arrow_stick = character;
  s_arrow_reach[0] = character ? 44.f : 24.f, s_arrow_reach[1] = character ? 90.f : 24.f;
  s_arrows[0] = lx, s_arrows[1] = ly, s_arrows[2] = rx, s_arrows[3] = ry, s_arrows_frame = nwii_game_frames();
}

// A page's sub-tabs (layout units), from AP_LytCamera: a click on one moves to it with the stick's
// left/right (the way the pages switch them), a step at a time. Which is current is the pages' tab
// bar's (a class of its own: set up by 0x8016EEF8, set to a tab by 0x8016F3B0 - its pre-hook
// AP_TabBarSet notes the object when a page opens - next/previous 0x8016F4A8...): +0x04 how many,
// +0x1C4 the current one (the panes don't show it: the tabs are animations)
uint32_t s_tabbar = 0;
// the generated code's dispatch table (main_output.cpp: every function start and resume point)
struct NwiiDispatchEntry { uint32_t addr; void (*f)(nwii::runtime::CPUContext &); uint8_t hle; };
extern const NwiiDispatchEntry g_dispatch_entries[];
extern const size_t g_dispatch_count;
extern "C" void AP_TabBarSet(nwii::runtime::CPUContext &ctx) { s_tabbar = ctx.gpr[3]; }
// Calls a game function (r3, r4 its arguments) from the input's pre-hook and back: the registers
// kept, its stack frames below the game's, no callbacks taken meanwhile (the generated code's polls
// could switch to one mid-call). True when it came back.
static bool CallGame(nwii::runtime::CPUContext &ctx, uint32_t fn, uint32_t r3, uint32_t r4, int steps = 10000, uint32_t *result = nullptr) {
  const auto gpr = ctx.gpr;
  const auto fpr = ctx.fpr, ps1 = ctx.ps1;
  const auto cr = ctx.cr;
  const uint32_t pc = ctx.pc, lr = ctx.lr, ctr = ctx.ctr, xer = ctx.xer;
  const int32_t poll = ctx.poll_countdown;
  constexpr uint32_t kBack = 0x80000010u;  // (a return address no game code is at)
  ctx.gpr[1] = (gpr[1] - 0x400) & ~15u, ctx.gpr[3] = r3, ctx.gpr[4] = r4;
  ctx.lr = kBack, ctx.pc = fn, ctx.poll_countdown = 1 << 30;
  // (a jump to another function, or a call's return into a function's middle, comes back here with
  // pc there - the dispatcher's job: carried on by its table, as run_game does)
  using DispFn = void (*)(nwii::runtime::CPUContext &);
  static DispFn *tbl = nullptr;
  static uint8_t *hle = nullptr;
  if (!tbl) {
    tbl = new DispFn[0x100000](), hle = new uint8_t[0x100000]();
    for (size_t i = 0; i < g_dispatch_count; ++i)
      if (g_dispatch_entries[i].addr >= 0x80000000u && g_dispatch_entries[i].addr < 0x80400000u)
        tbl[(g_dispatch_entries[i].addr - 0x80000000u) >> 2] = g_dispatch_entries[i].f,
        hle[(g_dispatch_entries[i].addr - 0x80000000u) >> 2] = g_dispatch_entries[i].hle;
  }
  for (int n = 0; ctx.pc != kBack && n < steps; ++n) {
    if (ctx.pc < 0x80000000u || ctx.pc >= 0x80400000u) break;
    const uint32_t ix = (ctx.pc - 0x80000000u) >> 2;
    if (!tbl[ix]) break;
    tbl[ix](ctx);
    if (hle[ix]) ctx.pc = ctx.lr;
  }
  const bool back = ctx.pc == kBack;
  if (result) *result = ctx.gpr[3];
  if (Log() && !back) std::printf("[MENUMOUSE] call %08x: stopped at %08x\n", fn, ctx.pc);
  ctx.gpr = gpr, ctx.fpr = fpr, ctx.ps1 = ps1, ctx.cr = cr;
  ctx.pc = pc, ctx.lr = lr, ctx.ctr = ctr, ctx.xer = xer, ctx.poll_countdown = poll;
  return back;
}
// (for ap_gameinterp.cpp: the effects drawn twice in guided mode - many more steps than a menu call)
bool nwii_call_game(nwii::runtime::CPUContext &ctx, uint32_t fn, uint32_t r3, uint32_t r4) { return CallGame(ctx, fn, r3, r4, 1 << 24); }
bool nwii_call_game_r3(nwii::runtime::CPUContext &ctx, uint32_t fn, uint32_t r3, uint32_t *result) { return CallGame(ctx, fn, r3, 0, 1 << 20, result); }
// (for ap_orbit.cpp: whether something solid is between two points of the map - 0x80040DF4)
bool nwii_line_test(nwii::runtime::CPUContext &ctx, uint32_t from, uint32_t to, uint32_t mask) {
  const uint32_t r5 = ctx.gpr[5];
  uint32_t hit = 0;
  ctx.gpr[5] = mask;
  const bool back = CallGame(ctx, 0x80040DF4, from, to, 1 << 20, &hit);
  ctx.gpr[5] = r5;
  return back && hit;
}
float s_tabs_x[8], s_tabs_y = 0;
int s_tabs_n = 0, s_tabs_cur = -1;
uint64_t s_tabs_frame = ~0ull;
int s_tab_target = -1, s_tab_wait = 0;
bool s_tab_backed = false;  // (B pressed to leave a list for this click: once only - again would close the page)
int s_enter = 0, s_enter_a = 0;  // a click into a tab's list: reads left to reach the row; A reads to give
bool s_enter_armed = false;
int s_enter_tries = 0;
void MenuMouseTabs(int n, const float *x, float y, int current) {
  s_tabs_n = std::min(n, 8), s_tabs_y = y, s_tabs_frame = nwii_game_frames();
  (void)current;
  for (int k = 0; k < s_tabs_n; ++k) s_tabs_x[k] = x[k];
}

// From the window's events (main thread): wheel notches (+ = up, away from the player)
void MenuMouseWheel(int notches) { s_wheel += notches; }
// A book open from the bookshelf: its pages turn with the stick's left / right (its A does
// nothing). The mouse: a click on the right-hand page turns to the next, on the left-hand one back;
// the wheel too (down = the next). The list's highlight is still drawn under the book: left alone.
// (a letter from the mailbox the same)
uint64_t s_book_frame = ~0ull;
void MenuMouseBook() { s_book_frame = nwii_game_frames(); }
// An animal race (minigame MINI_003: its display has the panes MINI_003_goal...): drawn lately
uint64_t s_race_frame = ~0ull;
void MenuMouseRace() { s_race_frame = nwii_game_frames(); }
bool nwii_race_active() { return s_race_frame != ~0ull && nwii_game_frames() - s_race_frame <= 10; }

// From AP_LytCamera: a layout about to be drawn (its layer, its first pane's name, its item's place)
void MenuMouseLayout(uint32_t layer, const std::string &first, float item_x, float item_y) {
  if (first == "CMN_000_shopC") {  // (a shop's quantity arrow: one layout each, in the menus' layer)
    const uint64_t f = nwii_game_frames();
    if (s_qty_frame != f) s_qty_n = 0, s_qty_frame = f;
    if (s_qty_n < 32) s_qty[s_qty_n][0] = item_x, s_qty[s_qty_n][1] = item_y, ++s_qty_n;
    std::memcpy(s_qty_last, s_qty, sizeof s_qty), s_qty_last_n = s_qty_n;
    return;
  }
  if (first != "CMN_000_select" || (layer != kGridLayer && layer != kListLayer && layer != kShopLayer)) return;
  Highlight &h = layer == kListLayer ? s_list : s_grid;
  const uint64_t f = nwii_game_frames();
  if (h.frame != f) h.frame = f, h.x = item_x, h.y = item_y, h.layer = layer;  // (the first one drawn in the frame)
}

// From AP_KPADRead, player 1 with Remote + Nunchuk: the mouse's pointer (screen -1..1, y down;
// valid = over the picture), the buttons and stick as read; changed in place
namespace {
// The wheel's part of a read: a press under way, or the next notch's; true while it presses
// pages: the menu shows page arrows and its rows don't scroll (the rucksack: its 3 rows all shown)
// - there the wheel turns the pages (down = the next, as the right arrow) instead of stepping rows
bool Wheel(int kind, int field_mode, int ring, bool pages, uint32_t &hold, float &stick_y) {
  if (s_wheel_press > 0) {  // (pressed kPush reads, then resting as long)
    if (s_wheel_press > kRest + 1) hold |= s_wheel_buttons, stick_y = s_wheel_stick != 0 ? s_wheel_stick : stick_y;
    --s_wheel_press;
    return true;
  }
  auto press = [&](uint32_t buttons, float stick) {
    s_wheel_buttons = buttons, s_wheel_stick = stick, s_wheel_press = kPush + kRest + 1;
    hold |= buttons;
    if (stick != 0) stick_y = stick;
    --s_wheel_press;
  };
  const int pending = s_wheel.load();
  if (pages) {  // a page a notch
    s_switch_ours = false;
    if (!pending) return false;
    s_wheel -= pending > 0 ? 1 : -1;
    press(pending > 0 ? kLeft : kRight, 0);
    if (Log()) std::printf("[MENUMOUSE] wheel: page %s\n", pending > 0 ? "back" : "on");
    return true;
  }
  if (kind) {  // a menu: a row a notch
    s_switch_ours = false;
    if (!pending) return false;
    s_wheel -= pending > 0 ? 1 : -1;
    press(0, pending > 0 ? 1.f : -1.f);
    return true;
  }
  if (field_mode == kToolSwitch) {
    // A slot a notch (counted off as each turn starts: RingTurn). The ring takes a press only while
    // it stands still, and one held until a turn's end goes straight on to the next slot: so the
    // direction is held while there are notches for it. (Pressed every fourth read instead, as in
    // menus, every other notch came in mid-turn and was lost, and the ring stopped at each slot; so
    // did the ones made while it opened.)
    s_switch_wait = 0;
    const int turn = pending > 0 ? kRingBack : kRingOn;
    const bool held = s_switch_held;
    s_switch_held = false;
    // (put away - which chooses the tool: the ring flashes it, goes, and it is taken out, for most of
    // a second; the notches wait until then, and show the ring again)
    if (s_switch_closing > 0 && --s_switch_closing > 0) return false;
    if (pending) {
      s_switch_idle = 0;
      if (ring == kRingStill) {
        if (++s_switch_tries > 12) {  // (it doesn't turn: nothing to turn to)
          s_wheel = 0, s_switch_tries = 0;
          return false;
        }
        s_switch_held = !held;  // (a new press: let go first)
      } else {
        s_switch_tries = 0;
        s_switch_held = ring == turn;
      }
      if (s_switch_held) hold |= pending > 0 ? kLeft : kRight;
      return true;
    }
    s_switch_tries = 0;
    if (s_switch_ours && ring == kRingStill && ++s_switch_idle > 45) {  // (1.5 s without a notch: put it away)
      s_switch_ours = false, s_switch_closing = 60;
      press(kDown, 0);
      return true;
    }
    return false;
  }
  s_switch_ours = false, s_switch_held = false, s_switch_tries = 0;
  if (s_switch_closing > 0) --s_switch_closing;
  if (!pending) return false;
  if (field_mode != -1) {  // (another screen of the field's: not for the wheel)
    // (but the switch on its way out, which passes through one: the notches show it again)
    if (s_switch_closing == 0) s_wheel = 0;
    return false;
  }
  if (s_switch_wait > 0) {  // (shown? the notches wait for it a moment)
    if (--s_switch_wait == 0) s_wheel = 0;
    return false;
  }
  s_wheel -= pending > 0 ? 1 : -1;  // (the first notch shows it)
  press(kDown, 0);
  s_switch_ours = true, s_switch_idle = 0, s_switch_wait = 30, s_switch_closing = 0;
  if (Log()) std::printf("[MENUMOUSE] wheel: tool switch shown\n");
  return true;
}
}  // namespace

namespace {
// The direct selection's part of a read (see "Direct selection" above): which cursor is the menu's
// and its spacing, from what moved; then, while the mouse moves, the column and row under it set
// directly. True when it handled the read (the nudging is not needed). d: the pointer's distance
// from the highlight's middle (screen units, y up).
bool Direct(nwii::runtime::CPUContext &ctx, int kind, bool grid, const float *d, float &stick_x, float &stick_y) {
  auto rd = [&](uint32_t a) { return (int)ctx.mmu.read32(a); };
  const uint64_t f = nwii_game_frames();
  const Highlight &h = grid ? s_grid : s_list;
  // the cursors read lately: which moved since the last read
  uint32_t moved = 0;
  int mdx = 0, mdy = 0, nmoved = 0, fresh = 0;
  for (int i = 0; i < s_ncursors; ++i) {
    Cursor &c = s_cursors[i];
    if (f - c.seen > 2) continue;
    ++fresh;
    const int x = rd(c.addr) + rd(c.addr + kCurCol), y = rd(c.addr + 8) + rd(c.addr + kCurRow);
    if (x != c.x || y != c.y) moved = c.addr, mdx = x - c.x, mdy = y - c.y, ++nmoved, c.x = x, c.y = y;
  }
  const float hdx = h.x - s_hl_x, hdy = h.y - s_hl_y;
  s_hl_x = h.x, s_hl_y = h.y;
  if (nmoved == 1 && (hdx != 0 || hdy != 0)) {
    if (moved != s_active && Log())
      std::printf("[MENUMOUSE] the menu's cursor: %08x (view %dx%d, scrolls %d/%d, wraps %d/%d)\n", moved, rd(moved + kCurCols),
                  rd(moved + kCurRows), rd(moved + 4), rd(moved + 0xC), rd(moved + 0x28), rd(moved + 0x2C));
    s_active = moved, s_active_frame = f;
    const int cols = rd(moved + kCurCols), rows = rd(moved + kCurRows);
    Spacing *sp = FindSpacing(kind, cols, rows, h.layer);
    if (!sp && s_spacing.size() < 64) s_spacing.push_back({kind, cols, rows, h.layer, BoxWidth(kind), 0, 0}), sp = &s_spacing.back();
    if (sp && mdx && !mdy && hdx && std::fabs(hdx / mdx) < 150.f) sp->dx = hdx / mdx;
    if (sp && mdy && !mdx && hdy && std::fabs(hdy / mdy) < 150.f) sp->dy = hdy / mdy;
    if (sp && Log()) std::printf("[MENUMOUSE] spacing (%d, %dx%d): %.1f, %.1f layout units\n", kind, cols, rows, sp->dx, sp->dy);
  }
  if (s_push_reads > 0) {  // (a jump's last step: pushed, then let go)
    if (s_push_reads > kRest) (s_push_axis == 0 ? stick_x : stick_y) = s_push_stick;
    --s_push_reads;
    return true;
  }
  // The choice lists (Yes/No, Sleep/Stay awake...) are one object of their own (0x805B8E4C, set up by
  // 0x801BD580, its input 0x801BCD68): +0x10CB4 how many choices, +0x10CB8 the one chosen (the
  // stick wraps round at the ends); choice n is drawn 24 layout units below choice 0.
  if (!grid && s_engaged) {
    constexpr uint32_t kChoices = 0x805B8E4C;
    const int count = rd(kChoices + 0x10CB4), sel = rd(kChoices + 0x10CB8);
    if (Log()) { static int ls = -9; const int st = rd(kChoices + 0x10CBC); if (st != ls) std::printf("[MENUMOUSE] choice object: count %d, sel %d, state %d\n", count, sel, st), ls = st; }
    float sx = 0, sy = 0;
    nwii_select_scale(kind, &sx, &sy);
    // (+0x10CBC: 1 opening, 2 open, 4 closing, 0 closed - an old count and choice stay after it
    // closes: only an open one is set)
    if (rd(kChoices + 0x10CBC) == 2 && count >= 2 && count <= 16 && sel >= 0 && sel < count && std::fabs(sy) > 1e-6f) {
      const float ly = d[1] / sy;
      const int target = std::fabs(ly) > 0.6f * 24.f ? std::clamp(sel + (int)std::lround(-ly / 24.f), 0, count - 1) : sel;
      if (target != sel) {
        const int dir = target > sel ? 1 : -1;
        ctx.mmu.write32(kChoices + 0x10CB8, (uint32_t)(target - dir));
        s_push_axis = 1, s_push_stick = dir > 0 ? -1.f : 1.f, s_push_reads = kPush + kRest;  // (down = the next)
        stick_y = s_push_stick, --s_push_reads;
        if (Log()) std::printf("[MENUMOUSE] choice %d -> %d of %d (the pointer %.1f layout units off the chosen one)\n", sel, target, count, ly);
        s_jump_moving = true;
      }
      s_engaged = false, s_axis = -1, s_click = false;
      return true;
    }
  }
  bool active_fresh = false;
  uint32_t only = 0;
  for (int i = 0; i < s_ncursors; ++i) {
    if (f - s_cursors[i].seen > 2) continue;
    active_fresh |= s_cursors[i].addr == s_active;
    only = fresh == 1 ? s_cursors[i].addr : 0;
  }
  // (one cursor read: it is the menu's - no move needed to tell)
  if (!active_fresh && grid && only) s_active = only, active_fresh = true;
  // the save files' list (a grid-layer highlight of its own: 3 files)
  if (grid && s_files && f - s_files_frame <= 2) {
    const int sel = rd(s_files + 0x20);
    float step, sx = 0, sy = 0;
    const uint32_t sb = ctx.mmu.read32(s_files + 0x2C);
    std::memcpy(&step, &sb, 4);
    nwii_select_scale(kind, &sx, &sy);
    if (sel >= 0 && sel <= 2 && std::fabs(step) > 1.f && std::fabs(sy) > 1e-6f) {
      if (!s_engaged) return true;
      const float ly = d[1] / sy;
      // (its y counts down the screen: the next file is lower)
      const int target = std::fabs(ly) > 0.6f * std::fabs(step) ? std::clamp(sel + (int)std::lround(-ly / step), 0, 2) : sel;
      if (target != sel) {
        const int dir = target > sel ? 1 : -1;
        ctx.mmu.write32(s_files + 0x20, (uint32_t)(target - dir));
        s_push_axis = 1, s_push_stick = dir > 0 ? -1.f : 1.f, s_push_reads = kPush + kRest;  // (down = the next)
        stick_y = s_push_stick, --s_push_reads;
        if (Log()) std::printf("[MENUMOUSE] save file %d -> %d\n", sel, target);
        s_jump_moving = true;
      }
      s_engaged = false, s_axis = -1, s_click = false;
      return true;
    }
  }
  // The animal race's Pick Animal list (no cursor of the class): an object of its own at 0x80592F84
  // (+0x00 how many, +0x04.. the entries, +0x24 the one chosen; the stick's down = the next). Its
  // values stay after the list closes, so it is trusted only once the chosen one and the highlight
  // have moved together (that move gives the rows' spacing on the screen too).
  if (grid && !active_fresh) {
    constexpr uint32_t kPick = 0x80592F84;
    static int last_sel = -1;
    static float last_cy = 0, step = 0;
    static bool live = false;
    static uint64_t seen = 0;
    float b[4];
    const int count = rd(kPick), sel = rd(kPick + 0x24);
    if (f - seen > 5) live = false, last_sel = -1;
    seen = f;
    if (nwii_select_box(kind, b) && count >= 1 && count <= 8 && sel >= 0 && sel < count) {
      const float cy = 0.5f * (b[1] + b[3]);
      if (last_sel >= 0 && sel != last_sel && std::fabs(cy - last_cy) > 0.01f) {
        const float st = (cy - last_cy) / (float)(sel - last_sel);
        if (!live && Log()) std::printf("[MENUMOUSE] pick list: %d entries, %.3f apart\n", count, st);
        live = std::fabs(st) > 0.02f, step = st;
      }
      if (s_still >= kSettle) last_sel = sel, last_cy = cy;  // (where each one stands, once the highlight has stopped)
      if (live && s_still >= kSettle) {
        if (!s_engaged) return true;
        const int target = std::fabs(d[1]) > 0.6f * std::fabs(step) ? std::clamp(sel + (int)std::lround(d[1] / step), 0, count - 1) : sel;
        if (target != sel) {
          const int dir = target > sel ? 1 : -1;
          ctx.mmu.write32(kPick + 0x24, (uint32_t)(target - dir));
          s_push_axis = 1, s_push_stick = dir > 0 ? -1.f : 1.f, s_push_reads = kPush + kRest;  // (down = the next)
          stick_y = s_push_stick, --s_push_reads;
          if (Log()) std::printf("[MENUMOUSE] pick list %d -> %d\n", sel, target);
          s_jump_moving = true;
        }
        s_engaged = false, s_axis = -1, s_click = false;
        return true;
      }
    } else {
      live = false, last_sel = -1;
    }
  }
  if (!s_active || !s_engaged || !active_fresh) return false;
  const int cols = rd(s_active + kCurCols), rows = rd(s_active + kCurRows);
  Spacing *sp = FindSpacing(kind, cols, rows, h.layer);
  // (a grid not seen yet: the item grids' 48 layout units - a shop's rows 32 - until its first move
  // shows otherwise)
  if (!sp && grid && s_spacing.size() < 64)
    s_spacing.push_back({kind, cols, rows, h.layer, BoxWidth(kind), 48.f, h.layer == kShopLayer ? -32.f : -48.f}), sp = &s_spacing.back();
  // (a grid's slots are square, rows going down: an axis not seen move yet borrows the other's)
  if (sp && grid && sp->dx == 0.f && sp->dy != 0.f) sp->dx = std::fabs(sp->dy);
  if (sp && grid && sp->dy == 0.f && sp->dx != 0.f) sp->dy = -std::fabs(sp->dx);
  float sx = 0, sy = 0;
  nwii_select_scale(kind, &sx, &sy);
  if (!sp || std::fabs(sx) < 1e-6f || std::fabs(sy) < 1e-6f || cols <= 0 || rows <= 0 || cols > 64 || rows > 64) return false;
  const float lx = d[0] / sx, ly = d[1] / sy;  // (the pointer's distance in layout units)
  const int col = rd(s_active + kCurCol), row = rd(s_active + kCurRow);
  int nc = col, nr = row;
  static const bool dbg = std::getenv("NWII_DIRECTDBG") != nullptr;  // (each set's figures)
  if (dbg) std::printf("[DIRECTDBG] %.2f s col %d row %d of %dx%d lx %.1f ly %.1f sp %.1f %.1f\n", SDL_GetTicks() / 1000.0, col, row, cols, rows, lx, ly, sp->dx, sp->dy);
  bool beyond_x = false, beyond_y = false;
  // (a single column or row that doesn't scroll has nothing that way: the pointer's distance that
  // way is nothing to go after - the phone's shop list is one column, and a pointer off its middle
  // sent the stick sideways for nothing and then dropped the click as "not over it")
  const bool one_col = cols == 1 && rd(s_active + 4) <= 1, one_row = rows == 1 && rd(s_active + 0xC) <= 1;
  if (one_col) {
  } else if (sp->dx != 0.f && std::fabs(lx) > 0.6f * std::fabs(sp->dx)) nc = col + (int)std::lround(lx / sp->dx);
  else if (sp->dx == 0.f && grid && std::fabs(lx) > 30.f) beyond_x = true;  // (not learnt yet: the stick)
  if (one_row) {
  } else if (sp->dy != 0.f && std::fabs(ly) > 0.6f * std::fabs(sp->dy)) nr = row + (int)std::lround(ly / sp->dy);
  else if (sp->dy == 0.f && std::fabs(ly) > 30.f && rows > 1) beyond_y = true;
  // beyond the view: a view that scrolls, or an edge that doesn't wrap round (the menu may go on to
  // a grid beside it there: the storages' two), is for the stick; past an edge that wraps, the
  // nearest slot (no jumping round to the other side)
  if (!one_col && (nc < 0 || nc >= cols)) beyond_x |= rd(s_active + 4) > 1 || rd(s_active + 0x28) == 0, nc = std::clamp(nc, 0, cols - 1);
  if (!one_row && (nr < 0 || nr >= rows)) beyond_y |= rd(s_active + 0xC) > 1 || rd(s_active + 0x2C) == 0, nr = std::clamp(nr, 0, rows - 1);
  if (nc != col || nr != row) {
    // one short along an axis that moves (rows first: lists), then the stick's push toward it
    const int ax = nr != row ? 1 : 0, dir = ax ? (nr > row ? 1 : -1) : (nc > col ? 1 : -1);
    const float step = ax ? sp->dy : sp->dx;
    ctx.mmu.write32(s_active + kCurCol, (uint32_t)(ax ? nc : nc - dir)), ctx.mmu.write32(s_active + kCurRow, (uint32_t)(ax ? nr - dir : nr));
    s_push_axis = ax, s_push_stick = step * dir > 0 ? 1.f : -1.f, s_push_reads = kPush + kRest;
    (ax == 0 ? stick_x : stick_y) = s_push_stick;
    --s_push_reads;
    if (Log()) std::printf("[MENUMOUSE] set %d,%d -> %d,%d%s%s\n", col, row, nc, nr, beyond_x ? " (x beyond)" : "", beyond_y ? " (y beyond)" : "");
    s_jump_moving = true;
  }
  if (beyond_x || beyond_y) {  // (the rest by the stick, once the jump has landed: only along those axes)
    if (s_push_reads > 0 || s_still < kSettle) return true;
    s_blocked[0] = s_blocked[0] || !beyond_x, s_blocked[1] = s_blocked[1] || !beyond_y;
    return false;
  }
  s_engaged = false, s_axis = -1, s_click = false;  // (there: a click takes it at once - the cursor is
  return true;                                       //  set before the menu reads this read's buttons)
}
// The cooking menu (a kitchen appliance: the rucksack's row, the pot's - the mixer's... - row, and
// Start / Quit / Recipe under the pot): one object, its parts' states at +0x10 (6 the rucksack, 7 the
// pot, 8 the buttons; the state's handler at +0x24: 0x80189634 the pot's, 0x80189948 the buttons'),
// the rucksack's cursor at +0x4CD0, the pot's at +0x4D00, the button chosen at +0x30 (0 Start,
// 1 Quit, 2 Recipe; the stick's left/right wraps round). The pot's row goes down to the buttons
// (the one under its slot), the buttons up to the pot. The slots are the cursors' (Direct); the
// buttons are steered here: the mouse over one moves there (from the rucksack by its right end,
// then down), a click waits until it is chosen; the mouse back over the slots goes up.
// The buttons' places on the screen (layout units, measured from screenshots: the panes
// button_start/yameru/recipe say y -161, but the menu is drawn ~26 units lower - its slots too)
constexpr uint32_t kCookPot = 0x80189634, kCookButtons = 0x80189948, kCookVtable = 0x804A5780;
constexpr float kCookBtnX[3] = {56.f, 152.f, 248.f}, kCookBtnY = -135.f;
uint32_t s_cook = 0;
uint64_t s_cook_frame = ~0ull;
int s_cook_push = 0, s_cook_target = -1;
float s_cook_sx = 0, s_cook_sy = 0;
bool s_cook_click = false;
int s_cook_areads = 0;  // (reads left of a click made for the mouse, once the button is chosen)
float s_cook_px = 2, s_cook_py = 2;
bool CookObj(nwii::runtime::CPUContext &ctx, uint32_t o) {
  if (o < 0x80000000u || o >= 0x94000000u - 0x5000) return false;
  const uint32_t st = ctx.mmu.read32(o + 0x10), fn = ctx.mmu.read32(o + 0x24);
  return ctx.mmu.read32(o + 0x20) == kCookVtable && ctx.mmu.read32(o + 0x4CD0 + kCurCols) == 5 &&
         ctx.mmu.read32(o + 0x4D00 + kCurCols) == 5 && (fn == kCookPot || fn == kCookButtons || st == 6);
}
bool Cooking(nwii::runtime::CPUContext &ctx, bool valid, float px, float py, uint32_t &hold, float &stick_x, float &stick_y) {
  constexpr uint32_t kA = 0x0800;
  const uint64_t f = nwii_game_frames();
  for (int i = 0; i < s_ncursors; ++i)
    if (f - s_cursors[i].seen <= 2)
      for (uint32_t off : {0x4CD0u, 0x4D00u})
        if (CookObj(ctx, s_cursors[i].addr - off)) s_cook = s_cursors[i].addr - off, s_cook_frame = f;
  // (the buttons' state reads no cursor: the object is kept while it is still the menu)
  if (!s_cook || f - s_cook_frame > 2 && !(ctx.mmu.read32(s_cook + 0x24) == kCookButtons && CookObj(ctx, s_cook))) {
    s_cook = 0, s_cook_push = 0, s_cook_target = -1, s_cook_click = false;
    return false;
  }
  s_cook_frame = f;
  if (stick_x != 0.f || stick_y != 0.f) {  // (the player's own stick)
    s_cook_target = -1, s_cook_click = false;
    return false;
  }
  if (s_cook_areads > 0 && s_cook_target < 0) hold |= kA, --s_cook_areads;
  const int state = (int)ctx.mmu.read32(s_cook + 0x10), btn = (int)ctx.mmu.read32(s_cook + 0x30);
  if (s_cook_push > 0) {  // (a push, then the stick let go)
    if (s_cook_push > kRest) stick_x = s_cook_sx, stick_y = s_cook_sy;
    --s_cook_push;
    if (s_cook_click) hold &= ~kA;
    return true;
  }
  const float lx = px * 320.f / (nwii_widescreen() ? 0.75f : 1.f), ly = -py * 240.f;
  const bool moved = valid && (std::fabs(px - s_cook_px) > 1e-4f || std::fabs(py - s_cook_py) > 1e-4f);
  if (valid) s_cook_px = px, s_cook_py = py;
  int over = -1;
  for (int k = 0; k < 3 && valid; ++k)
    if (std::fabs(lx - kCookBtnX[k]) < 46.f && std::fabs(ly - kCookBtnY) < 14.f) over = k;
  if (over >= 0 && (moved || ((hold & kA) && !s_cook_click))) s_cook_target = over;
  if (over < 0 && moved) s_cook_target = -1;
  if ((hold & kA) && s_cook_target >= 0 && !(state == 8 && btn == s_cook_target)) s_cook_click = true;
  auto push = [&](float sx, float sy) { s_cook_sx = sx, s_cook_sy = sy, s_cook_push = kPush + kRest, stick_x = sx, stick_y = sy, --s_cook_push; };
  if (s_cook_target >= 0) {
    if (state == 8 && btn == s_cook_target) {  // (there: a click waiting is made now)
      if (s_cook_click) {
        s_cook_click = false;
        if (Log()) std::printf("[MENUMOUSE] cooking: button %d clicked\n", btn);
        s_cook_areads = 3, s_cook_target = -1;  // (done: what the button opens is left alone)
      }
      if (s_cook_areads > 0) hold |= kA, --s_cook_areads;
      return over >= 0;
    }
    if (s_cook_click) hold &= ~kA;
    if (state == 8 && btn >= 0 && btn < 3) push((s_cook_target - btn + 3) % 3 == 1 ? 1.f : -1.f, 0);  // (the near way round)
    else if (state == 7) push(0, -1.f);                                                                  // (down to the buttons)
    else if (state == 6) push(1.f, 0);                                                                   // (right, onto the pot)
    else return false;
    if (Log()) std::printf("[MENUMOUSE] cooking: state %d button %d -> button %d\n", state, btn, s_cook_target);
    return true;
  }
  // the mouse moved up off the buttons, onto the slots: up to the pot (the slots then follow it)
  if (state == 8 && moved && ly > kCookBtnY + 16.f) {
    push(0, 1.f);
    if (Log()) std::printf("[MENUMOUSE] cooking: buttons -> pot\n");
    return true;
  }
  return state == 8;
}
}  // namespace

// (the free camera's state: see "The free camera" at the end)
namespace {
constexpr uint32_t kView = 0x80501FCC;
std::atomic<bool> g_freecam{std::getenv("NWII_FREECAM") != nullptr};  // (NWII_FREECAM=on: from the start - tests)
float s_free_d[3] = {0, 0, 0};    // the offset, world units
bool s_view_moved = false;        // (a shift is with the renderer)
uint64_t s_free_frame = 0;        // (the last game frame the camera was out)
// The camera itself: a node of the game's scene (its object at [0x80501E40 + 56]: +0x08 its place,
// x y z; +0x14 its turn - the aiming's pitch and yaw; +0x20 its scale; its world matrix made from
// them each picture). The free camera moves its place by the offset each read (from the game's own
// place - or the one before ours, when the game didn't set it again), so the game itself sees, culls
// and draws from there - the photo too. off: the game's own place put back.
float s_node_base[5], s_node_set[5];  // (x y z, pitch yaw)
bool s_node_have = false;
float s_aim_d[2] = {0, 0};        // the camera timer's aim, moved by the mouse (pitch, yaw radians)
float F(nwii::runtime::CPUContext &ctx, uint32_t a);
void SetF(nwii::runtime::CPUContext &ctx, uint32_t a, float v);
// The scenery's cone culling (0x8023AB14, called for each of a map's pieces - the ground's slabs,
// buildings such as the water wheel - with one of two fixed tables, r4: 0x804AEECC
// {-250, 250, -10000, 70, 1.5} and 0x804AEEB8 {-25, 25, -190, 15, 0.4}: the sides' margin, the depth
// range, the cone's width). Made for the Wii's 4:3 picture, it left out what widescreen - and a
// zoomed-out camera - show at the sides. While the camera is out (in widescreen, always) the sides (+0, +4) and the width
// (+16) are scaled (NWII_CONEMARGIN, default 2; 1 = off), and put back after.
void ConeMargin(nwii::runtime::CPUContext &ctx, bool on) {
  static const float k = std::getenv("NWII_CONEMARGIN") ? (float)std::atof(std::getenv("NWII_CONEMARGIN")) : 2.f;
  static const uint32_t tables[2] = {0x804AEECC, 0x804AEEB8};
  static float orig[2][5];
  static bool have = false, scaled = false;
  if (!have) {
    for (int t = 0; t < 2; ++t)
      for (int i = 0; i < 5; ++i) orig[t][i] = F(ctx, tables[t] + 4 * i);
    have = std::fabs(orig[0][4] - 1.5f) < 1e-4f && std::fabs(orig[1][4] - 0.4f) < 1e-4f;  // (the tables as known)
    if (!have) return;
  }
  // (the free camera in play, ap_orbit.cpp, looks across a whole map: the nearer table's depth, 190,
  // enough for the game's own view, to three times that)
  static bool deep = false;
  if (const bool far = nwii_playcam_moved(); far != deep) SetF(ctx, tables[1] + 8, far ? orig[1][2] * 3 : orig[1][2]), deep = far;
  const bool want = on && k != 1.f;
  if (want == scaled) return;
  for (int t = 0; t < 2; ++t)
    for (int i : {0, 1, 4}) SetF(ctx, tables[t] + 4 * i, want ? orig[t][i] * k : orig[t][i]);
  scaled = want;
}

void CamNodeMove(nwii::runtime::CPUContext &ctx, bool on) {
  const uint32_t node = ctx.mmu.read32(0x80501E40 + 56);
  if (node < 0x90000000u || node >= 0x94000000u) {
    s_view_moved = false, s_node_have = false;
    return;
  }
  float now[5];
  for (int i = 0; i < 5; ++i) now[i] = F(ctx, node + 8 + 4 * i);
  // (each value on its own: one the game set again - the turn, as it aims - is its new base; the
  // others keep theirs. Taken all together, a turn made the moved place the base and the offset was
  // added again each picture: the camera ran away)
  for (int i = 0; i < 5; ++i)
    if (!s_node_have || now[i] != s_node_set[i]) s_node_base[i] = now[i];
  s_node_have = true;
  {
    static const bool dbg = std::getenv("NWII_FREECAMDBG") != nullptr;
    static uint32_t t0 = 0;
    if (dbg && SDL_GetTicks() - t0 > 300)
      {
        float v[12], e[3];
        for (int i = 0; i < 12; ++i) v[i] = F(ctx, kView + 4 * i);
        for (int c = 0; c < 3; ++c) e[c] = -(v[c] * v[3] + v[4 + c] * v[7] + v[8 + c] * v[11]);
        t0 = SDL_GetTicks(), std::printf("[FREECAM] yaw %.3f pitch %.3f node %.2f %.2f %.2f eye %.2f %.2f %.2f d %.2f %.2f %.2f\n", F(ctx, 0x80605ED8), F(ctx, 0x80605ED4), now[0], now[1], now[2], e[0], e[1], e[2], s_free_d[0], s_free_d[1], s_free_d[2]);
      }
  }
  if (!on) {
    for (int i = 0; i < 5; ++i)
      if (now[i] == s_node_set[i]) SetF(ctx, node + 8 + 4 * i, s_node_base[i]);  // (ours: the game's own back)
    s_node_have = false, s_view_moved = false;
    return;
  }
  const float add[5] = {s_free_d[0], s_free_d[1], s_free_d[2], s_aim_d[0], s_aim_d[1]};
  for (int i = 0; i < 5; ++i) s_node_set[i] = s_node_base[i] + add[i], SetF(ctx, node + 8 + 4 * i, s_node_set[i]);
  s_view_moved = true;
}
// The free camera's step: the offset moved (fwd / side along the view, level; rise up), then put on the
// camera (CamNodeMove)
void FreeCamStep(nwii::runtime::CPUContext &ctx, float fwd, float side, float rise) {
  constexpr float kSpeed = 0.12f, kMax = 15.f;  // (units a read; how far from the player's camera)
  {
    static const bool dbg = std::getenv("NWII_FREECAMDBG") != nullptr;
    if (dbg && (fwd || side || rise)) std::printf("[FREECAM] move %.2f %.2f %.2f d %.2f %.2f %.2f\n", fwd, side, rise, s_free_d[0], s_free_d[1], s_free_d[2]);
  }
  float v[12];
  for (int i = 0; i < 12; ++i) v[i] = F(ctx, kView + 4 * i);  // (the game's own view)
  if (fwd || side || rise) {
    // the view's rows: 0 the camera's right, 1 its up, 2 its back (it looks along -row 2)
    float right[3] = {v[0], 0, v[2]}, back[3] = {v[8], 0, v[10]};  // (level: up and down are the D-pad's)
    auto norm = [](float *x) { const float l = std::sqrt(x[0] * x[0] + x[2] * x[2]); if (l > 1e-4f) x[0] /= l, x[2] /= l; };
    norm(right), norm(back);
    for (int i = 0; i < 3; ++i) s_free_d[i] += kSpeed * (side * right[i] - fwd * back[i]);
    s_free_d[1] += kSpeed * rise;
    const float len = std::sqrt(s_free_d[0] * s_free_d[0] + s_free_d[1] * s_free_d[1] + s_free_d[2] * s_free_d[2]);
    if (len > kMax) for (float &x : s_free_d) x *= kMax / len;
  }
  CamNodeMove(ctx, true);
}
}  // namespace

// Each of player 1's reads, whatever drives the input (a replay of final input skips MenuMouse):
// the camera's state for the renderer and the scenery's culling margin
void CameraEveryRead(nwii::runtime::CPUContext &ctx) {
  // (the field's screen 3 is the camera - or a pet's Pet / Carry / Walk list, which draws its
  // highlight a few frames after the screen changes: the camera once 3 has held for 8 reads with no
  // menu highlight drawn lately. Taken for the camera, the list's mouse was captured - hidden - and
  // its moves pushed the stick, stepping the list)
  // (3 is open while the player does anything at all - a tool taken out or swung, a pet held: the
  // player's own action tells the camera, [player + 1504] 1 and [player + 13368] 33, its timer and
  // photos too. Each use of a tool passed for the camera, and the renderer went to the camera's double
  // size and back: 50 ms each way with 8x anti-aliasing. NWII_CAMTEST3=1: as before)
  static const bool old = std::getenv("NWII_CAMTEST3") != nullptr;
  static int reads3 = 0;
  const uint32_t player = ctx.mmu.read32(0x80501DA8);
  const bool aiming = old || (player >= 0x80000000u && player < 0x94000000u && ctx.mmu.read32(player + 1504) == 1 &&
                              ctx.mmu.read32(player + 13368) == 33);
  reads3 = (int32_t)ctx.mmu.read32(0x8050C2D0) == 3 && aiming && !MenuLately() ? reads3 + 1 : 0;
  const bool out = reads3 >= 8;
  s_camera_out = out;
  if (out) nwii_camera_out(), s_free_frame = nwii_game_frames();
  // (and in widescreen always: its sides were left out as the player walked - NWII_NOWIDECULL=1: not)
  static const bool wide = nwii_widescreen() && !std::getenv("NWII_NOWIDECULL");
  ConeMargin(ctx, out || wide);
  if (!out && s_free_frame && nwii_game_frames() - s_free_frame > 5 && g_freecam.load() && !std::getenv("NWII_FREECAM"))
    g_freecam = false, s_free_d[0] = s_free_d[1] = s_free_d[2] = 0;  // (the camera put away: the free camera ends)
  if (!out && s_view_moved) {  // (the game's own camera back)
    CamNodeMove(ctx, false);
    s_aim_d[0] = s_aim_d[1] = 0, s_view_moved = false, s_free_d[0] = s_free_d[1] = s_free_d[2] = 0;
  }
}

// A controller (the game sees a Classic Controller: MenuMouse isn't used) with the camera out and the
// free camera on: the right stick moves it, the D-pad's up / down raise / lower it (both unused by
// the camera: its own turning is the left stick, zoom R / L); taken from the game's input. In the
// timer the moved camera is just kept.
void CameraClassic(nwii::runtime::CPUContext &ctx, uint32_t &cl_hold, float &rx, float &ry) {
  if ((int32_t)ctx.mmu.read32(0x8050C2D0) != 3) return;
  if (ctx.mmu.read32(0x80605E1C) == 0) {  // (the timer)
    if (s_free_d[0] || s_free_d[1] || s_free_d[2]) CamNodeMove(ctx, true);
    return;
  }
  if (!g_freecam.load()) {
    s_free_d[0] = s_free_d[1] = s_free_d[2] = 0;
    if (s_view_moved) CamNodeMove(ctx, false);
    return;
  }
  constexpr uint32_t kClUp = 0x0001, kClDown = 0x4000;
  const float rise = (cl_hold & kClUp ? 1.f : 0.f) - (cl_hold & kClDown ? 1.f : 0.f);
  FreeCamStep(ctx, std::fabs(ry) > 0.15f ? ry : 0.f, std::fabs(rx) > 0.15f ? rx : 0.f, rise);
  cl_hold &= ~(kClUp | kClDown), rx = ry = 0;
}

// The name entry (see AP_NameEntryUpdate): the letter or button under the mouse is chosen at once
// (the column and row, or the button, are written; a click passes straight on). Going between the
// letters and the buttons is the game's own move: from the letter above a button the stick's down
// (into the button's table cell), from a button the stick's up, so it switches its highlight and the
// buttons' animation itself; a click waits for that. The pointer's place in the letters' terms comes
// from the letter highlight on the screen, kept while it stands still on a known letter (the
// buttons hide it). False: not on the name entry (or no place known yet: the usual steering).
bool NameEntry(nwii::runtime::CPUContext &ctx, bool valid, float px, float py, uint32_t &hold, float &stick_x, float &stick_y) {
  constexpr uint32_t kA = 0x0800;
  static uint32_t obj = 0;
  static bool have_ref = false;
  static float ref_hx, ref_hy, ref_px, ref_py, ref_sx, ref_sy;  // highlight on the screen <-> letter place
  static int still = 0, last_c = -1, last_r = -1;
  static int push = 0, after = 0;     // a stick push under way (reads left); reads to wait before a held click
  static float push_y = 0;
  static bool click_waiting = false, was_down = false;
  static float last_px = 9, last_py = 9;
  const uint64_t f = nwii_game_frames();
  if (!s_name || f - s_name_frame > 2) {
    obj = 0, have_ref = false, push = 0, click_waiting = false;
    return false;
  }
  auto rd = [&](uint32_t a) { return (int)ctx.mmu.read32(a); };
  auto rf = [&](uint32_t a) { const uint32_t w = ctx.mmu.read32(a); float v; std::memcpy(&v, &w, 4); return v; };
  if (s_name != obj) obj = s_name, have_ref = false, still = 0, push = 0, click_waiting = false, last_c = last_r = -1;
  const int mode = rd(obj + 0x30), col = rd(obj + 0x34), row = rd(obj + 0x38), btn = rd(obj + 0x3C);
  const float stx = rf(obj + 0xB0), sty = rf(obj + 0xB4);
  if (mode < 0 || mode > 1 || col < 0 || col > 14 || row < 0 || row > 5 || std::fabs(stx) < 1.f || std::fabs(sty) < 1.f) return false;
  auto place = [&](int c, int r, float &x, float &y) {
    x = rf(obj + 0x98 + 8 * (c / 5)) + stx * (float)(c % 5), y = rf(obj + 0x9C + 8 * (c / 5)) + sty * (float)r;
  };
  // the highlight on the screen against the letter it is on, once it has stood still there
  if (mode == 0 && Recent(s_grid)) {
    if (col == last_c && row == last_r) ++still;
    else still = 0, last_c = col, last_r = row;
    float sx = 0, sy = 0, box[4];
    nwii_select_scale(1, &sx, &sy);
    if (still >= 4 && std::fabs(sx) > 1e-6f && std::fabs(sy) > 1e-6f && nwii_select_box(1, box)) {
      const float hx = 0.5f * (box[0] + box[2]), hy = 0.5f * (box[1] + box[3]);  // (screen units, y up)
      if (!have_ref && Log()) std::printf("[MENUMOUSE] name entry: letter %d,%d at %.3f, %.3f on the screen (%.5f, %.5f a unit)\n", col, row, hx, hy, sx, sy);
      have_ref = true, ref_hx = hx, ref_hy = hy, ref_sx = sx, ref_sy = sy;
      place(col, row, ref_px, ref_py);
    }
  } else {
    still = 0, last_c = last_r = -1;
  }
  if (!have_ref) return false;
  // a push under way: the stick held (then let go), the click held back
  if (push > 0) {
    if (push > kRest) stick_y = push_y;
    --push;
    if (hold & kA) click_waiting = true;
    hold &= ~kA;
    was_down = false;
    return true;
  }
  const bool down = (hold & kA) != 0, press = down && !was_down;
  was_down = down;
  if (stick_x != 0.f || stick_y != 0.f) return true;  // (the player's own stick: left alone)
  // the pointer in the letters' terms (the highlight's y on the screen is up, the pointer's down, the
  // letters' down)
  const float ux = ref_px + (px - ref_hx) / ref_sx, uy = ref_py - (-py - ref_hy) / ref_sy;
  int tc = -1, tr = -1, tb = -1;
  if (valid) {
    static const float bx[3] = {395.f, 473.f, 560.f}, by[3] = {403.f, 403.f, 389.f}, bw[3] = {38.f, 38.f, 44.f},
                       bh[3] = {14.f, 14.f, 22.f};
    for (int b = 0; b < 3 && tb < 0; ++b)
      if (std::fabs(ux - bx[b]) < bw[b] && std::fabs(uy - by[b]) < bh[b]) tb = b;
    for (int c = 0; c < 15 && tb < 0 && tc < 0; ++c)
      for (int r = 0; r < 6; ++r) {
        if (r == 5 && c >= 13) continue;  // (Select's cells)
        float x, y;
        place(c, r, x, y);
        if (std::fabs(ux - x) < 0.5f * std::fabs(stx) && std::fabs(uy - y) < 0.5f * std::fabs(sty)) { tc = c, tr = r; break; }
      }
  }
  const bool moved = valid && (std::fabs(px - last_px) > 0.002f || std::fabs(py - last_py) > 0.002f);
  last_px = px, last_py = py;
  static uint64_t moved_frame = 0;
  if (moved) moved_frame = f;
  // (the mouse not in use lately - off the window, or resting while the keys or a pad are used: the
  // game's own A, on the letter or button it has chosen)
  if (!click_waiting && (!valid || f - moved_frame > 60)) return true;
  if (!moved && !press && !click_waiting) return true;  // (the keys and the stick steer meanwhile)
  bool there = false;
  if (tb >= 0) {
    if (mode == 1) {
      if (btn != tb) ctx.mmu.write32(obj + 0x3C, (uint32_t)tb);
      there = true;
    } else {
      // to the letter above the button, then the stick's down takes it into the button
      static const int above[3][2] = {{9, 5}, {11, 5}, {13, 4}};
      ctx.mmu.write32(obj + 0x34, (uint32_t)above[tb][0]), ctx.mmu.write32(obj + 0x38, (uint32_t)above[tb][1]);
      push_y = -1.f, push = kPush + kRest, stick_y = push_y, --push;
      if (Log()) std::printf("[MENUMOUSE] name entry: to button %d\n", tb);
    }
  } else if (tc >= 0) {
    if (mode == 0) {
      if (col != tc || row != tr) ctx.mmu.write32(obj + 0x34, (uint32_t)tc), ctx.mmu.write32(obj + 0x38, (uint32_t)tr);
      there = true;
    } else {
      push_y = 1.f, push = kPush + kRest, stick_y = push_y, --push;  // (back to the letters; then the letter)
      if (Log()) std::printf("[MENUMOUSE] name entry: back to the letters\n");
    }
  }
  if (!there) {
    // on its way (or over nothing): a click waits for the move, or is dropped over nothing
    if (press || click_waiting) click_waiting = push > 0;
    hold &= ~kA;
    return true;
  }
  if (click_waiting) {
    // the click held back during the move: pressed now (for a few reads, then let go)
    if (++after <= 3) hold |= kA;
    else click_waiting = false, after = 0;
  }
  return true;
}

namespace {
// After a whole stack's take: from the shipping bin (or a storage box) to the rucksack the game
// doesn't put it anywhere - it holds it over the rucksack's first slot (a new 5x3 cursor) for a slot
// to be chosen. Then it goes to the rucksack's first free slot: that cursor set one short of it, the
// stick's push for the last step (as the mouse's jumps), A. (Into the bin the game puts it in the
// bin's first free slot itself: the lists change, nothing to do.) The rucksack's items: 4 bytes a
// slot (item id, count; id FFFF free) from 0x24BC into the block 0x802941E8 points to (a word
// FFFFFFFF before them), 30 slots, the other side's 30 (the shipping bin's, the storage box's) after
// them; the slots it has: the cursor's columns x (rows shown + its scroll count - 1).
uint64_t take_frame = ~0ull;
uint32_t s_stack_snap[60];
bool s_stack_snap_ok = false;
uint32_t RuckList(nwii::runtime::CPUContext &ctx) {
  const uint32_t base = ctx.mmu.read32(0x802941E8);
  if (base < 0x90000000u || base >= 0x93F00000u) return 0;
  const uint32_t list = base + 0x24BC;
  return ctx.mmu.read32(list - 4) == 0xFFFFFFFFu ? list : 0;
}
void StackSnapshot(nwii::runtime::CPUContext &ctx) {
  const uint32_t list = RuckList(ctx);
  s_stack_snap_ok = list != 0;
  for (int i = 0; i < 60 && list; ++i) s_stack_snap[i] = ctx.mmu.read32(list + 4 * i);
}
bool StackSame(nwii::runtime::CPUContext &ctx) {  // (the lists as at the snapshot)
  const uint32_t list = RuckList(ctx);
  if (!list || !s_stack_snap_ok) return false;
  for (int i = 0; i < 60; ++i)
    if (ctx.mmu.read32(list + 4 * i) != s_stack_snap[i]) return false;
  return true;
}
bool StackPlace(nwii::runtime::CPUContext &ctx, uint32_t &hold, float &stick_x, float &stick_y) {
  constexpr uint32_t kA = 0x0800;
  static int phase = 0, reads = 0, target = -1;
  static uint32_t cur = 0;
  const uint64_t f = nwii_game_frames();
  auto rd = [&](uint32_t a) { return (int)ctx.mmu.read32(a); };
  if (take_frame == ~0ull || !s_stack_snap_ok) return phase = 0, false;
  const int since = (int)(f - take_frame);
  if (since > 60) return take_frame = ~0ull, phase = 0, false;  // (given up)
  const uint32_t list = RuckList(ctx);
  if (!list) return take_frame = ~0ull, phase = 0, false;
  if (phase == 0) {
    if (since < 2) return false;  // (the held stack's own cursor, read anew, says it's held - below)
    for (int i = 0; i < 60; ++i)
      if (ctx.mmu.read32(list + 4 * i) != s_stack_snap[i]) {
        take_frame = ~0ull;  // (put away by the game)
        return false;
      }
    // the held stack's cursor: a 5x3 read anew since the take
    cur = 0;
    for (int i = 0; i < s_ncursors; ++i) {
      const Cursor &c = s_cursors[i];
      if (f - c.seen <= 2 && c.born + 2 >= take_frame && rd(c.addr + kCurCols) == 5 && rd(c.addr + kCurRows) == 3) cur = c.addr;
    }
    if (!cur) return false;
    const int cols = 5, rows = 3, scrolls = rd(cur + 0xC), slots = cols * (rows + std::max(scrolls, 1) - 1);
    target = -1;
    for (int i = 0; i < std::min(slots, 30) && target < 0; ++i)
      if ((ctx.mmu.read32(list + 4 * i) >> 16) == 0xFFFFu) target = i;
    if (Log()) std::printf("[MENUMOUSE] the stack held for the rucksack (cursor %08x, %d slots): to slot %d\n", cur, slots, target);
    if (target < 0) return take_frame = ~0ull, false;  // (full: left to the player)
    const int r = target / cols, c = target % cols, top = std::clamp(r - (rows - 1), 0, std::max(scrolls - 1, 0));
    ctx.mmu.write32(cur + 8, (uint32_t)top);
    ctx.mmu.write32(cur + kCurRow, (uint32_t)(r - top));
    ctx.mmu.write32(cur + kCurCol, (uint32_t)(c > 0 ? c - 1 : 1));
    phase = 1, reads = 0;
  }
  ++reads;
  const int c = target % 5;
  if (phase == 1) {  // the push (one read), then rest
    if (reads == 1) stick_x = c > 0 ? 1.f : -1.f, stick_y = 0;
    hold &= ~kA;
    if (reads >= 1 + kRest) {
      if (rd(cur + kCurCol) != c && Log()) std::printf("[MENUMOUSE] the held stack's cursor at %d, not %d\n", rd(cur + kCurCol), c);
      phase = 2, reads = 0;
    }
    return true;
  }
  if (reads <= 3) hold |= kA;  // the placing A
  else hold &= ~kA;
  if (reads >= 5) {
    if (Log()) std::printf("[MENUMOUSE] the stack placed\n");
    take_frame = ~0ull, phase = 0;
  }
  return true;
}

// Stacks of one item (its quality is part of the item: a different item) in the rucksack, or in the
// shipping bin, made one again: the game won't put a part of a stack back onto the rest straight
// away (it went down elsewhere, was picked up again, then added). Once a change to the lists has
// settled (the same for 3 frames - never while a stack is held: the lists don't change then), the
// later stack goes onto the first, up to 99 (what's over stays where it was).
void MergeStacks(nwii::runtime::CPUContext &ctx) {
  static uint32_t last[60];
  static int same = 0;
  static bool done = true;
  const uint32_t list = RuckList(ctx);
  if (!list) return;
  uint32_t now[60];
  bool changed = false;
  for (int i = 0; i < 60; ++i) now[i] = ctx.mmu.read32(list + 4 * i), changed |= now[i] != last[i];
  std::memcpy(last, now, sizeof now);
  if (changed) {
    same = 0, done = false;
    return;
  }
  if (done || ++same < 3) return;
  done = true;
  constexpr uint32_t kCap = 99;
  int merged = 0;
  for (const auto [lo, hi] : {std::pair{0, 30}, std::pair{30, 60}})
    for (int i = lo; i < hi; ++i) {
      if ((now[i] >> 16) == 0xFFFFu || (now[i] & 0xFFFF) == 0) continue;
      for (int j = i + 1; j < hi && (now[i] & 0xFFFF) < kCap; ++j) {
        if ((now[j] >> 16) != (now[i] >> 16) || (now[j] & 0xFFFF) == 0) continue;
        const uint32_t room = kCap - (now[i] & 0xFFFF), move = std::min(room, now[j] & 0xFFFF);
        now[i] += move, now[j] -= move;
        if ((now[j] & 0xFFFF) == 0) now[j] = 0xFFFF0000u;
        ++merged;
      }
    }
  if (!merged) return;
  for (int i = 0; i < 60; ++i)
    if (now[i] != last[i]) ctx.mmu.write32(list + 4 * i, now[i]);
  std::memcpy(last, now, sizeof now);
  if (Log()) std::printf("[MENUMOUSE] stacks merged: %d\n", merged);
}

// The game's item lists, one after another from RuckList: the rucksack (30), the shipping bin
// (30), the toolbox (30), then two of 90 (the shelf's and the fridge's; a piece of furniture shows
// as many as the ones bought add up to). A storage screen's grid object has, by its cursor, its
// container's number (+0x58: 0 the rucksack, 2 the bin, 3 the toolbox) and its shown slots' icons
// (+0x44, 0xD38 apart, item +4 and count +8; ffffffff / 0 empty).
struct ItemBlock { int lo, n; };
constexpr ItemBlock kBlocks[] = {{0, 30}, {30, 30}, {60, 30}, {90, 90}, {180, 90}};
constexpr uint32_t kGridIcons = 0x44, kGridKind = 0x58, kIconSize = 0xD38;

// The slot under the pointer, as an index into the lists (and its container's range in *blk): the
// freshest grid cursor's (only the side under the pointer has its cursor read) - first column /
// row shown + the highlight's. The container: the one whose items the grid's icons show (its
// number when more than one would do); without icons (the rucksack's own menu, 10 x 3) the
// rucksack, or in a storage screen the side by the pointer. -1: none.
int StorageSlot(nwii::runtime::CPUContext &ctx, float px, ItemBlock *blk = nullptr) {
  auto rd = [&](uint32_t a) { return (int)ctx.mmu.read32(a); };
  const uint64_t f = nwii_game_frames();
  uint32_t cur = 0;
  uint64_t best = 0;
  for (int i = 0; i < s_ncursors; ++i) {
    const Cursor &c = s_cursors[i];
    const int cols = rd(c.addr + kCurCols), rows = rd(c.addr + kCurRows), scr = std::max(rd(c.addr + 0xC), 1);
    const int slots = cols * (rows + scr - 1);
    if (f - c.seen > 2 || cols <= 0 || rows <= 0 || slots <= 0 || slots > 90) continue;
    if (!cur || c.seen > best || (c.seen == best && c.addr == s_active)) cur = c.addr, best = c.seen;
  }
  const uint32_t list = RuckList(ctx);
  if (!cur || !list) return -1;
  const int cols = rd(cur + kCurCols), rows = rd(cur + kCurRows);
  const int slots = cols * (rows + std::max(rd(cur + 0xC), 1) - 1);
  const int first = rd(cur + 8) * cols + rd(cur);
  const int at = first + rd(cur + kCurRow) * cols + rd(cur + kCurCol);
  if (at < 0 || at >= slots) return -1;
  // which list the icons show
  const uint32_t icons = ctx.mmu.read32(cur + kGridIcons);
  const int kind = rd(cur + kGridKind);
  const ItemBlock *pick = nullptr;
  if (icons >= 0x90000000u && icons < 0x93F00000u && cols == 5) {
    int matches = 0;
    for (const ItemBlock &b : kBlocks) {
      if (slots > b.n) continue;
      bool same = true;
      for (int i = 0; i < cols * rows && first + i < slots && same; ++i) {
        const uint32_t e = ctx.mmu.read32(list + 4 * (b.lo + first + i)), ic = icons + kIconSize * i;
        const uint32_t id = ctx.mmu.read32(ic + 4), n = ctx.mmu.read32(ic + 8);
        same = (e >> 16) == 0xFFFFu ? id == 0xFFFFFFFFu : id == (e >> 16) && n == (e & 0xFFFF);
      }
      if (!same) continue;
      ++matches;
      const int lo_by_kind = kind == 0 ? 0 : kind == 2 ? 30 : kind == 3 ? 60 : -1;
      if (!pick || b.lo == lo_by_kind) pick = &b;
    }
    if (matches > 1 && Log()) std::printf("[MENUMOUSE] the grid's icons match %d lists (its number %d): list at %d\n", matches, kind, pick->lo);
  }
  static const ItemBlock ruck = kBlocks[0], other = kBlocks[1];
  if (!pick) pick = cols == 5 && px < 0 ? &other : &ruck;
  if (at >= pick->n) return -1;
  if (blk) *blk = {pick->lo, std::min(slots, pick->n)};
  return pick->lo + at;
}

// A middle click on a stack (the rucksack's, or the other side's): the other stacks of that item in
// the same container go onto it, up to 99 (stacks are kept apart unless asked - 10 put by for a request).
bool GatherStacks(nwii::runtime::CPUContext &ctx, int slot, ItemBlock blk) {
  const uint32_t list = RuckList(ctx);
  if (!list || slot < 0) {
    std::printf("[MENUMOUSE] middle click: no slot found (list %08x, slot %d)\n", list, slot);
    return false;
  }
  const int lo = blk.lo, at = slot - lo, n = blk.n;
  uint32_t e = ctx.mmu.read32(list + 4 * slot);
  if ((e >> 16) == 0xFFFFu || (e & 0xFFFF) == 0) return false;
  constexpr uint32_t kCap = 99;
  int moved = 0;
  for (int j = 0; j < n && (e & 0xFFFF) < kCap; ++j) {
    if (j == at) continue;
    uint32_t o = ctx.mmu.read32(list + 4 * (lo + j));
    if ((o >> 16) != (e >> 16) || (o & 0xFFFF) == 0) continue;
    const uint32_t take = std::min(kCap - (e & 0xFFFF), o & 0xFFFF);
    e += take, o -= take;
    if ((o & 0xFFFF) == 0) o = 0xFFFF0000u;
    ctx.mmu.write32(list + 4 * (lo + j), o);
    ++moved;
  }
  if (moved) ctx.mmu.write32(list + 4 * slot, e);
  static const char *const kNames[] = {"the rucksack's", "the shipping bin's", "the toolbox's", "the list at 90's", "the list at 180's"};
  int k = 0;
  while (k < 4 && kBlocks[k].lo != lo) ++k;
  std::printf("[MENUMOUSE] middle click on %s slot %d of %d (item %04x): %d stacks gathered (now %u)\n", kNames[k], at, n, e >> 16, moved,
              e & 0xFFFF);
  return moved > 0;
}
}  // namespace

// a storage's grid is on the screen (the middle button is a merge there, not the viewfinder's)
bool nwii_storage_grid() { return Recent(s_grid) && s_grid.layer == kGridLayer; }

// A stack held in a storage screen (taken, waiting for a slot) is drawn by the game over the slot
// its cursor is on: the screen moves its icon there every frame (0x801696D4, the icon to x, y - of
// its top-left part, 640 x 480 units - from 0x801973C8; the rucksack menu's from 0x801A07C0). While the mouse is what's being used it
// goes under the pointer instead, as a stack dragged; the keys or the stick take it back to the
// slot.
// NWII_HELDSNAP=1: the held stack always over its slot, as the game draws it
namespace {
float s_held_x = 0, s_held_y = 0;  // the pointer, 640 x 480 units from the top left
bool s_held_follow = false;        // the mouse moved since the keys / stick were last used
uint64_t s_held_frame = ~0ull;     // the last frame the held stack's icon was moved
// a drag: the left button pressed on a stack and the pointer moved off it with the button down -
// the stack is taken at once (not at the let-go, as a click's), and the let-go drops it
bool s_phys_a = false;             // the button (A) as given, before this adds any A
bool s_grid_press = false;         // the last A over a menu's grid was the mouse's (nwii_rucksack_press)
bool s_grid_drag = false;          // and moved off, or given with Shift
float s_grid_x = 0, s_grid_y = 0;
uint64_t s_grid_frame = ~0ull;     // (the last read seen here)
bool s_drag_armed = false;         // taken while the button was down: its let-go is a drop
float s_press_x = 9, s_press_y = 9;  // where the button went down on a slot
// Shift + a click on a stack: half of it (rounded up) instead of all - the number selector set to
// that before it's taken. The selector keeps its number by its limits (1, number, lowest 1, highest,
// step 1, as words) in the menus' memory, found by the stack's count when it comes up.
// (NWII_SHIFTCLICK=1: tests - every click is a shift-click)
// The toolbox, the shelf, the fridge and the rucksack menu (C) lift a whole stack on a click; a
// second click on the lifted stack brings up the selector there (starting at 1, up to one less than
// the stack: some stays). A selector that comes up for a click on a lifted stack is the player's -
// not taken at once as the shipping bin's; a shift-click there is the two clicks, half taken.
bool s_shift_click = false;
int s_click_count = 0;            // the clicked stack's count
bool s_click_held = false;        // a stack was lifted when the click came: its selector is the player's
uint64_t s_shift_pending = ~0ull; // a shift-click's frame, until its selector (or its stack lifted: the second click)
bool HalfSelector(nwii::runtime::CPUContext &ctx, int n) {
  if (n < 2) return false;
  auto rd = [&](uint32_t a) { return ctx.mmu.read32(a); };
  for (uint32_t a = 0x92A00000u; a < 0x92E00000u; a += 4) {
    const uint32_t cur = rd(a), hi = rd(a + 8);
    if ((hi != (uint32_t)n && hi + 1 != (uint32_t)n) || hi < 1 || cur < 1 || cur > (uint32_t)n || rd(a + 4) != 1 || rd(a + 12) != 1 ||
        rd(a - 4) != 1 || (cur != hi && cur != 1))
      continue;
    const uint32_t want = std::min((uint32_t)(n + 1) / 2, hi);
    ctx.mmu.write32(a, want);
    if (Log()) std::printf("[MENUMOUSE] shift-click: the selector at %08x set to %u of %d\n", a, want, n);
    return true;
  }
  if (Log()) std::printf("[MENUMOUSE] shift-click: no selector found for %d\n", n);
  return false;
}
}  // namespace
int nwii_rucksack_press() {
  if (!s_grid_press || s_grid_frame == ~0ull || nwii_game_frames() - s_grid_frame > 2) return 0;
  return s_grid_drag ? 2 : s_phys_a ? 1 : 3;
}
bool nwii_stack_held() { return s_held_frame != ~0ull && nwii_game_frames() - s_held_frame <= 2; }
extern "C" void AP_HeldIcon(nwii::runtime::CPUContext &ctx) {
  static const bool lrlog = std::getenv("NWII_HELDLOG") != nullptr;  // (tests: the movers' callers, each once)
  if (lrlog) {
    static std::set<uint32_t> seen;
    if (seen.insert(ctx.lr).second) std::printf("[HELD] icon %08x moved from %08x, frame %llu\n", ctx.gpr[3], ctx.lr, (unsigned long long)nwii_game_frames());
  }
  // (0x801973C8: the storage screens'; 0x801A07C0: the rucksack menu's (C), where A lifts a stack in place)
  if (ctx.lr != 0x801973CCu && ctx.lr != 0x801A07C4u) return;
  s_held_frame = nwii_game_frames();
  static const bool snap = std::getenv("NWII_HELDSNAP") != nullptr;
  if (snap || !s_held_follow) return;
  // (the icon's middle under the pointer. With widescreen the menus are drawn narrowed to 3/4 about
  // the screen's middle: the layout's x for the pointer's is wider out. The icon's x, y are 3 left of /
  // 7 below its middle)
  const float x = nwii_widescreen() ? 320.f + (s_held_x - 320.f) / 0.75f : s_held_x;
  ctx.mmu.write_f32(ctx.gpr[4], x - 3.f);
  ctx.mmu.write_f32(ctx.gpr[4] + 4, s_held_y + 7.f);
}

void MenuMouse(nwii::runtime::CPUContext &ctx, int field_mode, bool valid, float px, float py, uint32_t &hold, float &stick_x,
               float &stick_y) {
  constexpr uint32_t kA = 0x0800;
  // The window shows the picture's lines (448) stretched to its height, so the pointer's height on
  // the window is not the 480-line layout's: from here on py is in the layout's terms (-1 its top
  // line, +1 its 480th). Taking it as is put everything the mouse pointed at lower than the
  // pointer, more so down the screen (~15 layout units at the load screen's Yes/No).
  py = (py + 1.f) * (float)nwii_picture_lines() / 480.f - 1.f;
  {
    // (the held stack's place: see AP_HeldIcon - the player's own stick and pad, before this steers)
    static float last_x = 9, last_y = 9;
    if (valid && (std::fabs(px - last_x) > 0.004f || std::fabs(py - last_y) > 0.004f)) s_held_follow = last_x < 9;
    if (valid) last_x = px, last_y = py, s_held_x = (px + 1.f) * 320.f, s_held_y = (py + 1.f) * 240.f;
    if (!valid || std::fabs(stick_x) > 0.3f || std::fabs(stick_y) > 0.3f || (hold & 0x000Fu)) s_held_follow = false;
  }
  // (a pop-up's list is in front of a menu's grid: the load screen's Yes/No over its file list)
  const bool list = Recent(s_list), grid = !list && Recent(s_grid);
  const int kind = grid ? 1 : list ? 2 : 0;
  if (kind != s_kind) Reset(), s_step[0] = 0.11f, s_step[1] = grid ? 0.2f : 0.1f, s_step_seen[0] = s_step_seen[1] = false;
  s_kind = kind;
  {
    // NWII_WHEELTEST=<s>:<notches>[,...]: notches at those seconds (tests)
    static const char *test = std::getenv("NWII_WHEELTEST");
    if (test) {
      static size_t next = 0;
      static std::string spec = test;
      const double now = SDL_GetTicks() / 1000.0;
      while (next < spec.size()) {
        const size_t comma = spec.find(',', next), colon = spec.find(':', next);
        if (colon == std::string::npos || std::atof(spec.c_str() + next) > now) break;
        s_wheel += std::atoi(spec.c_str() + colon + 1);
        next = comma == std::string::npos ? spec.size() : comma + 1;
      }
    }
  }
  if (Map(ctx, valid, px, py, hold)) return;
  if (NameEntry(ctx, valid, px, py, hold, stick_x, stick_y)) return;
  // the title screen: the option under the mouse; a click on the other one goes to it first
  if (s_title && nwii_game_frames() - s_title_frame <= 2) {
    static int push = 0;
    static float push_y = 0;
    if (push > 0) {
      if (push > kRest) stick_y = push_y;
      --push;
      hold &= ~0x0800u;  // (the click waits for the move)
      return;
    }
    const float lx = px * 320.f / (nwii_widescreen() ? 0.75f : 1.f), ly = -py * 240.f;
    const int sel = (int)ctx.mmu.read32(s_title + 0x94);
    if (valid && std::fabs(lx) < 80.f && ly > -108.f && ly < -42.f && (sel == 0 || sel == 1)) {
      const int target = ly > -74.5f ? 0 : 1;
      if (target != sel) {
        push_y = target > sel ? -1.f : 1.f, push = kPush + kRest;  // (down = Load Game)
        stick_y = push_y, --push;
        hold &= ~0x0800u;
      }
    }
    return;
  }
  // A stack in the menus' grids (the shipping bin's two sides, the storage boxes): a click of the
  // mouse's left button takes all of it at once - the game's number selector comes up at the whole
  // stack, and is taken as it shows (the game then puts the stack in the other side's first free
  // slot). The keyboard's A over a slot is the game's own way: the selector stays for choosing how
  // many. (The right button stays B everywhere: it's how the storage is left - taking it over a slot
  // for the selector left no way out with the pointer over the grids.) The shops' grids (their own
  // layer) keep the selector: there it's how many to buy.
  static uint64_t stack_click = ~0ull;  // the frame of the click that may bring up a selector
  static int stack_a = 0;               // the take's A: reads to go (-3..-1: one without A, then A)
  // (take_frame: the namespace's, for StackPlace)
  {
    static bool was_a = false;
    static int drop_a = 0;  // (a drag's drop: reads of A to give)
    const bool a = hold & kA;
    bool a_press = a && !was_a;
    const bool let_go = !a && was_a;
    was_a = a;
    s_phys_a = a;
    if (drop_a > 0) {
      --drop_a, hold |= kA;
      return;
    }
    // (the rucksack menu (C) lifts a stack as A goes down, with no selector: a drag there is the
    // pointer moving off with the button still down and a stack lifted)
    if (a && !s_drag_armed && nwii_stack_held() && std::hypot(px - s_press_x, py - s_press_y) > 0.06f && s_press_x < 9) {
      s_drag_armed = true;
      if (Log()) std::printf("[MENUMOUSE] a lifted stack dragged\n");
    }
    if (!a) s_press_x = 9;
    // (while it's dragged the game doesn't see the button: a held stack goes down where A is held
    // over a free slot or its own item - on the way, not where it's let go)
    if (s_drag_armed && a) hold &= ~kA;
    if (s_shift_pending != ~0ull) {
      float sb[4];
      const uint64_t since = nwii_game_frames() - s_shift_pending;
      if (nwii_select_box(5, sb) || since > 30 || s_drag_armed) s_shift_pending = ~0ull;  // (its selector came: the bin's way)
      else if (since >= 3 && !a && nwii_stack_held()) {
        s_shift_pending = ~0ull;
        if (Log()) std::printf("[MENUMOUSE] shift-click: the stack lifted - clicked again for its selector\n");
        stack_click = nwii_game_frames(), stack_a = 0, s_click_held = true, s_shift_click = true;
        drop_a = 2;
        return;
      }
    }
    // a drag let go: as a click there (on its own slot: handed back; on another: put down - A,
    // after this read without it)
    bool drop = false;
    if (let_go && s_drag_armed) {
      s_drag_armed = false;
      if (nwii_stack_held() && valid) a_press = drop = true;
      if (Log()) std::printf("[MENUMOUSE] drag let go%s\n", drop ? ": a click there" : " (nothing held)");
    }
    // (a replay's A is the mouse's: the tests' routes are clicks)
    // (NWII_KEYSBEFORE=<frame>: tests - a replay's A before that game frame is the keyboard's)
    static const bool replay = std::getenv("NWII_INPUT_REPLAY") != nullptr;
    static const uint64_t keys_before = std::getenv("NWII_KEYSBEFORE") ? std::strtoull(std::getenv("NWII_KEYSBEFORE"), nullptr, 0) : 0;
    const bool mouse = (replay && nwii_game_frames() >= keys_before) || (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON(SDL_BUTTON_LEFT));
    s_grid_frame = nwii_game_frames();
    if (a_press)
      s_grid_press = mouse && grid && valid, s_grid_x = px, s_grid_y = py,
      s_grid_drag = s_grid_press && (SDL_GetModState() & KMOD_SHIFT || std::getenv("NWII_SHIFTCLICK"));
    if (a && s_grid_press && std::hypot(px - s_grid_x, py - s_grid_y) > 0.06f) {
      s_grid_drag = true;
      // (the stack is lifted now: the button hidden from before that, or it went down in the first free slot passed)
      if (nwii_slot_waiting.exchange(false)) s_drag_armed = true, hold &= ~kA;
    }
    // (the rucksack's item menu: a click beside its lines closes it)
    if (mouse && a && nwii_item_menu.load() && valid && kind == 2) {
      static bool beside = false;
      float lb[4];
      if (a_press && nwii_select_box(2, lb)) {
        constexpr uint32_t kChoices = 0x805B8E4C;
        const int count = (int)ctx.mmu.read32(kChoices + 0x10CB4), sel = (int)ctx.mmu.read32(kChoices + 0x10CB8);
        const float row = 24.f / 240.f, top = lb[1] - row * (float)sel, low = lb[3] + row * (float)(count - 1 - sel);
        beside = px < lb[0] - 0.05f || px > lb[2] + 0.05f || -py < top - 0.05f || -py > low + 0.05f;
        if (Log()) std::printf("[MENUMOUSE] item menu: a click %s (%.3f,%.3f; lines %.3f..%.3f, %.3f..%.3f)\n", beside ? "beside it" : "in it", px, -py, lb[0], lb[2], top, low);
      }
      if (beside) {
        hold = (hold & ~kA) | 0x0400u;
        return;
      }
    }
    float hb[4];
    const bool over = valid && grid && s_grid.layer == kGridLayer && nwii_select_box(1, hb) && px >= hb[0] && px <= hb[2] &&
                      -py >= hb[1] && -py <= hb[3];
    // A part of a stack just taken (the selector's number) is held for the other side; the game won't
    // put it back on the stack it came from (it had to go down elsewhere first). A click there while
    // it's held: B - the game hands it back, the selector up again - and B again (the selector gone).
    // Held: since the selector went, the lists as they were when the stack was picked.
    {
      static int src = -1, back = 0;
      static float src_box[4];  // (where the stack's slot was: the highlight's box when it was taken -
                                // while a stack is held the game's cursor stays on the side it goes to)
      static uint64_t gone = ~0ull;
      static bool sel_was = false;
      const bool sel = nwii_select_box(5, hb);
      const uint64_t f = nwii_game_frames();
      static int second = 0;  // (the second B: reads of it given, once the selector is back up)
      if (back > 0) {
        ++back;
        hold &= ~kA;
        if (back <= 4) hold |= 0x0400u;
        else if (back > 8 && (second > 0 || sel) && second < 3) hold |= 0x0400u, ++second;
        if (second == 3 || back > 45) {
          if (Log()) std::printf("[MENUMOUSE] the part back%s\n", second == 3 ? ", the selector closed" : " (no selector came)");
          back = 0, second = 0;
        }
        sel_was = sel;
        return;
      }
      if (sel_was && !sel && src >= 0) gone = f;
      sel_was = sel;
      bool held = false;
      if (gone != ~0ull && f - gone >= 4) {
        held = StackSame(ctx);
        if (!held || (hold & 0x0400u)) gone = ~0ull, src = -1, held = false;  // (put down, or let go)
      }
      const bool on_src = valid && px >= src_box[0] && px <= src_box[2] && -py >= src_box[1] && -py <= src_box[3];
      if (held && a_press && on_src) {
        drop = false;
        if (Log()) std::printf("[MENUMOUSE] the part dropped on its own stack (slot %d): handed back\n", src);
        hold &= ~kA, back = 1, gone = ~0ull, src = -1;
        hold |= 0x0400u;
        return;
      }
      if (a_press && over && !sel) src = StorageSlot(ctx, px), nwii_select_box(1, src_box), gone = ~0ull, StackSnapshot(ctx);
    }
    if (drop) {
      drop_a = 3;
      return;
    }
    if (a_press && over && !nwii_select_box(5, hb)) {
      s_press_x = px, s_press_y = py;
      static const bool shift_test = std::getenv("NWII_SHIFTCLICK") != nullptr;
      s_click_held = nwii_stack_held();
      if (!s_click_held) {  // (a second click on a lifted stack keeps the count, and the shift, of the first)
        s_shift_click = mouse && (shift_test || (SDL_GetModState() & KMOD_SHIFT));
        s_click_count = 0;
        if (const uint32_t list = RuckList(ctx); list) {
          const int at = StorageSlot(ctx, px);
          if (at >= 0) s_click_count = (int)(ctx.mmu.read32(list + 4 * at) & 0xFFFF);
        }
        s_shift_pending = s_shift_click && s_click_count >= 2 ? nwii_game_frames() : ~0ull;
      }
      stack_click = mouse ? nwii_game_frames() : ~0ull, stack_a = 0, take_frame = ~0ull;
      if (mouse) StackSnapshot(ctx);
      if (Log()) std::printf("[MENUMOUSE] %s on a grid slot\n", mouse ? "click" : "A (keys)");
    }
    if (stack_a < 0 && !nwii_select_box(5, hb)) stack_a = 0, take_frame = nwii_game_frames();  // (the take's done: the selector went at its first A)
    if (!(s_drag_armed && a) && StackPlace(ctx, hold, stick_x, stick_y)) return;  // (not while it's dragged)
    {
      // the middle button (NWII_MIDDLEAT=<frame>: tests, a press then)
      static bool was_mid = false;
      static const uint64_t mid_at = std::getenv("NWII_MIDDLEAT") ? std::strtoull(std::getenv("NWII_MIDDLEAT"), nullptr, 0) : 0;
      const bool mid = (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON(SDL_BUTTON_MIDDLE)) || (mid_at && nwii_game_frames() == mid_at);
      if (mid && !was_mid) {
        if (over && !nwii_select_box(5, hb) && take_frame == ~0ull && stack_a == 0) {
          ItemBlock blk{0, 30};
          const int slot = StorageSlot(ctx, px, &blk);
          GatherStacks(ctx, slot, blk);
        }
        else
          std::printf("[MENUMOUSE] middle click not taken: over a slot %d (valid %d, grid %d, layer %08x), selector %d, a take %d\n", over, valid,
                      grid, s_grid.layer, nwii_select_box(5, hb), take_frame != ~0ull || stack_a != 0);
      }
      was_mid = mid;
    }
    // (not on its own: two stacks of one item may be kept apart on purpose - 10 put by for a request)
    static const bool automerge = std::getenv("NWII_AUTOMERGE") != nullptr;
    if (automerge && grid && s_grid.layer == kGridLayer && !nwii_select_box(5, hb) && take_frame == ~0ull && stack_a == 0) MergeStacks(ctx);
    if (stack_click != ~0ull && nwii_game_frames() - stack_click > 30) stack_click = ~0ull;
  }
  // A number selector (how many of a stack: the shipping bin's, and wherever layout updown_w shows;
  // the stick's left / right lower / raise it): the menu under it doesn't follow the mouse (its
  // pushes sideways changed the number). A click on the selector's left half lowers it, on its right
  // half raises it (held: again after a pause); the wheel too (up = more); a click elsewhere is A
  // (takes the number).
  {
    float ub[4];
    static int dir = 0, reads = 0, wheel_push = 0;
    static bool was_down = false;
    const bool down = hold & kA, press = down && !was_down;
    was_down = down;
    if (Log() && nwii_select_box(5, ub)) {
      static uint64_t told = ~0ull;
      if (told == ~0ull || nwii_game_frames() - told > 5)
        std::printf("[MENUMOUSE] selector: click %lld frames ago, a %d, down %d\n",
                    stack_click == ~0ull ? -1ll : (long long)(nwii_game_frames() - stack_click), stack_a, down);
      told = nwii_game_frames();
    }
    if (nwii_select_box(5, ub) && stack_click != ~0ull && s_click_held && !s_shift_click && stack_a == 0) {
      stack_click = ~0ull;  // (a lifted stack's selector: the player chooses)
      if (Log()) std::printf("[MENUMOUSE] a lifted stack's selector: left to the player\n");
    }
    if (nwii_select_box(5, ub) && stack_click != ~0ull) {
      // (a left click's selector: taken as it comes up, once the click's own A is let go - a read
      // without A between, then A for 3)
      const bool dragged = s_phys_a && std::hypot(px - s_press_x, py - s_press_y) > 0.06f;
      if (stack_a == 0 && (!down || dragged)) {
        stack_a = -3, s_engaged = false, s_click = false;
        s_drag_armed = dragged;
        if (s_shift_click) s_shift_click = false, HalfSelector(ctx, s_click_count);
        if (Log()) std::printf("[MENUMOUSE] the whole stack: the selector taken\n");
      }
      if (stack_a < 0) {
        if (stack_a <= -3) hold &= ~kA;
        else hold |= kA;
        if (++stack_a == 0) {
          stack_click = ~0ull, take_frame = nwii_game_frames();
          if (s_drag_armed && Log()) std::printf("[MENUMOUSE] the stack taken by a drag\n");
        }
      }
      return;
    }
    if (nwii_select_box(5, ub)) {
      const float cx = 0.5f * (ub[0] + ub[2]);
      static uint64_t last_seen = 0;
      if (Log() && nwii_game_frames() - last_seen > 5)
        std::printf("[MENUMOUSE] number selector at x %.3f..%.3f, pointer y down %.3f..%.3f\n", ub[0], ub[2], -ub[3], -ub[1]);
      last_seen = nwii_game_frames();
      if (!down && !wheel_push) dir = 0;
      if (press && valid && px >= ub[0] - 0.02f && px <= ub[2] + 0.02f && -py >= ub[1] - 0.03f && -py <= ub[3] + 0.03f)
        dir = px >= cx ? 1 : -1, reads = 0;
      if (!dir && wheel_push == 0)
        if (const int w = s_wheel.exchange(0)) dir = w > 0 ? 1 : -1, reads = 0, wheel_push = 1;
      if (dir) {
        hold &= ~kA;
        if (reads == 0 || (reads >= 15 && (reads - 15) % 5 == 0)) {
          stick_x = (float)dir, stick_y = 0;
          if (Log() && reads == 0) std::printf("[MENUMOUSE] number %s\n", dir > 0 ? "up" : "down");
        }
        ++reads;
        if (wheel_push && reads > 2 + kRest) dir = 0, wheel_push = 0;  // (a notch: one push)
      }
      s_engaged = false, s_axis = -1, s_click = false, s_last_px = px, s_last_py = py;
      return;
    }
    dir = 0, wheel_push = 0;
  }
  // a click on a sub-tab: the stick toward it until it is the current one (A not passed on)
  {
    bool fresh = s_tabs_frame != ~0ull && nwii_game_frames() - s_tabs_frame <= 2 && s_tabbar;
    if (fresh) {
      const int count = (int)ctx.mmu.read32(s_tabbar + 4), cur = (int)ctx.mmu.read32(s_tabbar + 0x1C4);
      fresh = count == s_tabs_n && cur >= 0 && cur < count;
      s_tabs_cur = fresh ? cur : -1;
    }
    static bool was_down = false;
    const bool down = hold & 0x0800u;
    if (fresh && down && !was_down && valid) {
      const float lx = px * 320.f / (nwii_widescreen() ? 0.75f : 1.f), ly = -py * 240.f;
      for (int k = 0; k < s_tabs_n; ++k)
        if (std::fabs(lx - s_tabs_x[k]) < 30.f && std::fabs(ly - s_tabs_y) < 22.f) s_tab_target = k, s_tab_wait = 0, s_tab_backed = false;
      if (Log()) std::printf("[MENUMOUSE] click at %.0f,%.0f: tab %d (current %d)\n", lx, ly, s_tab_target, s_tabs_cur);
    } else if (down && !was_down && valid && Log()) {
      std::printf("[MENUMOUSE] click: tabs %s (seen %d frames ago, bar %08x, %d tabs)\n", fresh ? "current" : "not current",
                  s_tabs_frame == ~0ull ? -1 : (int)(nwii_game_frames() - s_tabs_frame), s_tabbar, s_tabs_n);
    }
    was_down = down;
    if (!fresh) s_tab_target = -1;
    if (s_tab_target >= 0) {
      hold &= ~0x0800u;
      if (s_tab_target == s_tabs_cur || ++s_tab_wait > 150) {  // (there; or given up after 5 s)
        if (!down) s_tab_target = -1;
        return;
      }
      // a push, then nothing until the tab marker has moved off the tab it was on (it slides: pushing
      // again before then went one past and round to the first)
      // (in the bookshelf's list - a highlight in the shops' layer - the stick doesn't switch tabs:
      // B goes back up to the tabs first)
      // (nor in the Friends page's list - its highlight in a list: the stick's left/right did nothing
      // there, and a jump set the bar alone, the page left showing the last tab's rows - so B goes up
      // first, once a click: the tabs show no highlight, so the list's going is seen by kind)
      static int back = 0;
      const bool in_list = kind != 0 && !s_tab_backed;
      if (back > 0 || (Recent(s_grid) && s_grid.layer == kShopLayer) || in_list) {
        if (back == 0) {
          back = 12, s_tab_backed |= in_list;
          if (Log() && in_list) std::printf("[MENUMOUSE] tab click from the list: up to the tabs first\n");
        }
        if (back > 9) hold |= 0x0400u;
        --back;
        return;
      }
      static int pushed_from = -1, since = 0;
      if (pushed_from >= 0 && s_tabs_cur == pushed_from && ++since < 30) return;
      pushed_from = s_tabs_cur, since = 0;
      const int dir = s_tab_target > s_tabs_cur ? 1 : -1;
      // (a tab further than the next: the bar set one short of it, the push takes the last step -
      // the page shows the tab the bar's own step lands on, without going through the ones between)
      if (s_tab_target - dir != s_tabs_cur && !std::getenv("NWII_TABSTEPS")) {
        // (by the bar's own set - 0x8016F3B0: that tab shown chosen, the others not - so the tab left
        // is let go too: written alone, it stayed drawn as chosen)
        const bool called = CallGame(ctx, 0x8016F3B0, s_tabbar, (uint32_t)(s_tab_target - dir));
        if (!called) ctx.mmu.write32(s_tabbar + 0x1C4, (uint32_t)(s_tab_target - dir));
        if (Log()) std::printf("[MENUMOUSE] tab bar set to %d: %s (now %d)\n", s_tab_target - dir, called ? "called" : "written",
                               (int)ctx.mmu.read32(s_tabbar + 0x1C4));
        pushed_from = s_tab_target - dir;
        if (Log()) std::printf("[MENUMOUSE] tab %d -> %d (set one short)\n", s_tabs_cur, s_tab_target);
      }
      if (Log()) std::printf("[MENUMOUSE] tab push %+d from %d\n", dir, s_tabs_cur);
      stick_x = (float)dir;
      return;
    }
  }
  // a click on a page arrow: the D-pad's left / right for as long as it is held
  {
    constexpr uint32_t kA = 0x0800, kLeft = 0x0001, kRight = 0x0002;
    if (!(hold & kA)) s_arrow_button = 0, s_arrow_reads = 0, s_qty_dir = 0;
    else if (!s_arrow_button && valid && s_arrows_frame != ~0ull && nwii_game_frames() - s_arrows_frame <= 2 && !(s_click || s_click_reads)) {
      const float lx = px * 320.f / (nwii_widescreen() ? 0.75f : 1.f), ly = -py * 240.f;
      for (int k = 0; k < 2; ++k)
        if (std::fabs(lx - s_arrows[2 * k]) < s_arrow_reach[0] && std::fabs(ly - s_arrows[2 * k + 1]) < s_arrow_reach[1]) s_arrow_button = k ? kRight : kLeft;
    }
    if (!s_arrow_button && !s_qty_dir && (hold & kA) && valid && s_qty_frame != ~0ull && nwii_game_frames() - s_qty_frame <= 2 && !(s_click || s_click_reads)) {
      const float lx = px * 320.f / (nwii_widescreen() ? 0.75f : 1.f);
      float hb[4];
      const bool in_row = Recent(s_grid) && nwii_select_box(1, hb) && -py >= hb[1] && -py <= hb[3];
      for (int k = 0; k < s_qty_last_n && in_row && !s_qty_dir; ++k) {
        if (std::fabs(lx - s_qty_last[k][0]) > 14.f || std::fabs(s_grid.y - s_qty_last[k][1]) > 4.f) continue;
        bool left = false;
        for (int j = 0; j < s_qty_last_n; ++j)
          left |= std::fabs(s_qty_last[j][1] - s_qty_last[k][1]) < 4.f && s_qty_last[j][0] > s_qty_last[k][0] + 8.f;
        s_qty_dir = left ? -1 : 1, s_qty_reads = kPush;
        if (Log()) std::printf("[MENUMOUSE] quantity arrow %s (row at %.0f)\n", left ? "<" : ">", s_qty_last[k][1]);
      }
    }
    if (s_arrow_button && s_arrow_stick) {  // (one push a click)
      hold &= ~kA;
      if (s_arrow_reads < kPush) stick_x = s_arrow_button == kRight ? 1.f : -1.f, stick_y = 0, ++s_arrow_reads;
      return;
    }
    if (s_arrow_button) {
      hold = (hold & ~kA) | s_arrow_button;
      return;
    }
    if (s_qty_dir) {  // (pushed for kPush reads, then nothing until the click lets go)
      hold &= ~kA;
      if (s_qty_reads > 0) stick_x = (float)s_qty_dir, stick_y = 0, --s_qty_reads;
      return;
    }
  }
  // a click on a list's scroll arrow (the small blue ones, CMN_000_scrollC: the renderer notes
  // where each is drawn): the list scrolls a row - the highlight put on the view's edge row on that
  // side and the stick pushed once (the game's own scroll); held, it goes on (after a pause)
  {
    static int dir = 0, reads = 0;
    static bool was_down = false;
    const bool down = hold & kA, press = down && !was_down;
    was_down = down;
    if (!down) dir = 0;
    if (Log()) {  // (the arrows, when they change)
      static float last[8][4];
      static int last_n = -1;
      float ab[8][4];
      const int na = nwii_scroll_arrows(ab);
      if (na != last_n) {  // (they bob: only how many)
        for (int k = 0; k < na; ++k)
          std::printf("[MENUMOUSE] %.1f s: scroll arrow %d at x %.3f..%.3f, pointer y down %.3f..%.3f\n", SDL_GetTicks() / 1000.0, k, ab[k][0], ab[k][2], -ab[k][3], -ab[k][1]);
        std::memcpy(last, ab, sizeof last), last_n = na;
      }
    }
    float hb[4];
    if (press && valid && kind && !(s_click || s_click_reads) && nwii_select_box(kind, hb)) {
      float ab[8][4];
      const int na = nwii_scroll_arrows(ab);
      for (int k = 0; k < na && !dir; ++k)
        if (px >= ab[k][0] - 0.03f && px <= ab[k][2] + 0.03f && -py >= ab[k][1] - 0.03f && -py <= ab[k][3] + 0.03f)
          dir = 0.5f * (ab[k][1] + ab[k][3]) > 0.5f * (hb[1] + hb[3]) ? 1 : -1, reads = 0;  // (above the highlight: up)
      if (dir && Log()) std::printf("[MENUMOUSE] scroll arrow %s\n", dir > 0 ? "up" : "down");
    }
    if (dir) {
      hold &= ~kA;
      if (reads == 0 || (reads >= 15 && (reads - 15) % 5 == 0)) {
        const uint64_t f = nwii_game_frames();
        bool fresh = false;
        for (int i = 0; i < s_ncursors; ++i) fresh |= s_cursors[i].addr == s_active && f - s_cursors[i].seen <= 2;
        if (fresh && (int)ctx.mmu.read32(s_active + 0xC) > 1) {
          const int rows = (int)ctx.mmu.read32(s_active + kCurRows);
          if (rows >= 1 && rows <= 64) ctx.mmu.write32(s_active + kCurRow, dir > 0 ? 0u : (uint32_t)(rows - 1));
        }
        stick_x = 0, stick_y = (float)dir;
      }
      ++reads;
      s_engaged = false, s_axis = -1, s_click = false;
      return;
    }
  }
  if (s_book_frame != ~0ull && nwii_game_frames() - s_book_frame <= 2) {
    static int turns = 0, push = 0;  // (pages still to turn, + the next; reads of the turn under way)
    static float push_x = 0;
    static bool was_down = false;
    const bool down = hold & kA, press = down && !was_down;
    was_down = down;
    if (press && valid) turns += px * 320.f / (nwii_widescreen() ? 0.75f : 1.f) >= 0.f ? 1 : -1;
    if (const int w = s_wheel.exchange(0)) turns -= w;
    hold &= ~kA;
    turns = std::clamp(turns, -8, 8);
    if (push > 0) {
      if (push > 16) stick_x = push_x;  // (pushed, then let go long enough for the page to turn: ~0.5 s)
      --push;
    } else if (turns != 0 && stick_x == 0.f && stick_y == 0.f) {
      push_x = turns > 0 ? 1.f : -1.f, turns -= turns > 0 ? 1 : -1, push = kPush + 16;
      stick_x = push_x;
      if (Log()) std::printf("[MENUMOUSE] book: page %s\n", push_x > 0 ? "on" : "back");
    }
    s_engaged = false, s_click = false, s_axis = -1;
    return;
  }
  if (Cooking(ctx, valid, px, py, hold, stick_x, stick_y)) return;
  // The camera (a tool: the field's open screen 3): its view turns with the stick (Direction), C / Z
  // zoom, A takes the picture. Its angles (radians, 0x80605ED4 up/down to +-1.2217, 0x80605ED8
  // left/right to +-pi/2) move 0.0745 a read at a full push, in proportion to the push, eased in and
  // out. The mouse turns it as it moves: the mouse is captured meanwhile (ap_kpad.cpp: hidden and
  // held, so turning goes as far as the camera does, not to the window's edge) and its moves are
  // summed into stick pushes (one full push a read at most, the rest the next reads) - a move of the
  // window's height turns 1.2 radians (~70 degrees), the same either way. Without the capture (a
  // replay) the pointer's own moves count. The player's stick wins. The wheel zooms (up = in, C;
  // down = out, Z); a click is A as ever. NWII_CAMSENS=<factor> scales the turning.
  if (field_mode == 3 && s_camera_out) {  // (the camera: see CameraEveryRead)
    nwii_camera_out();
    {
      static const bool dbg = std::getenv("NWII_FREECAMDBG") != nullptr;
      static uint32_t t0 = 0;
      if (dbg && SDL_GetTicks() - t0 > 2000) t0 = SDL_GetTicks(), std::printf("[FREECAM] map category %d map %d\n", nwii_world_var(54), nwii_world_var(55));
    }
    if (!g_freecam.load()) s_free_d[0] = s_free_d[1] = s_free_d[2] = 0;
    // The camera's timer (its minus button: 0x80605E1C goes 1 -> 0): the view stays where it was aimed
    // and the player walks into the picture with the stick (the game's). The mouse turns the view
    // meanwhile (added to the camera node's turn, as the free camera to its place; the stick stays the
    // player's); the turn goes again with the timer.
    const bool timer = ctx.mmu.read32(0x80605E1C) == 0;
    if (timer) {
      static const float sens = std::getenv("NWII_CAMSENS") ? (float)std::atof(std::getenv("NWII_CAMSENS")) : 1.f;
      static float lx = 2, ly = 2;
      float mdx = 0, mdy = 0;
      if (!nwii_cam_mouse(&mdx, &mdy) && valid && lx <= 1.5f)
        mdx = (px - lx) * 0.5f * (nwii_widescreen() ? 16.f / 9.f : 4.f / 3.f), mdy = (py - ly) * 0.5f;
      lx = valid ? px : 2.f, ly = valid ? py : 2.f;
      s_aim_d[0] = std::clamp(s_aim_d[0] + mdy * 1.2f * sens, -1.2f, 1.2f);  // (pitch: up is less)
      s_aim_d[1] = std::clamp(s_aim_d[1] + mdx * 1.2f * sens, -1.6f, 1.6f);
      if (s_aim_d[0] || s_aim_d[1] || s_free_d[0] || s_free_d[1] || s_free_d[2]) CamNodeMove(ctx, true);
      // ...and the player, once standing (the stick let go for a moment), turns to face the camera: the
      // player's scene node ([0x80501DA8]: +0x08 place, +0x18 heading - facing atan2(-dx, dz))
      static int still = 0;
      still = (stick_x == 0.f && stick_y == 0.f) ? still + 1 : 0;
      const uint32_t player = ctx.mmu.read32(0x80501DA8), cam = ctx.mmu.read32(0x80501E40 + 56);
      if (still > 8 && player >= 0x90000000u && player < 0x94000000u && cam >= 0x90000000u && cam < 0x94000000u &&
          !std::getenv("NWII_NOLOOK")) {
        const float dx = F(ctx, cam + 8) - F(ctx, player + 8), dz = F(ctx, cam + 16) - F(ctx, player + 16);
        if (dx * dx + dz * dz > 0.01f) SetF(ctx, player + 0x18, std::atan2(-dx, dz));
      }
      s_wheel.exchange(0);
      s_engaged = false, s_axis = -1, s_click = false;
      return;  // (the stick and buttons as they are: the player's)
    }
    if (s_aim_d[0] || s_aim_d[1]) {  // (the timer over: its turn goes)
      s_aim_d[0] = s_aim_d[1] = 0;
      if (!(g_freecam.load() && (s_free_d[0] || s_free_d[1] || s_free_d[2]))) CamNodeMove(ctx, false);
    }
    if (g_freecam.load()) {
      // (the stick moves it - not the game's turning; the D-pad's up / down raise / lower it)
      constexpr uint32_t kUp = 0x0008, kDownB = 0x0004;
      const float fwd = stick_y, side = stick_x, rise = (hold & kUp ? 1.f : 0.f) - (hold & kDownB ? 1.f : 0.f);
      stick_x = stick_y = 0, hold &= ~(kUp | kDownB);
      FreeCamStep(ctx, fwd, side, rise);
    } else if (s_view_moved) {
      CamNodeMove(ctx, false);
    }
    static const float sens = std::getenv("NWII_CAMSENS") ? (float)std::atof(std::getenv("NWII_CAMSENS")) : 1.f;
    constexpr float kRate = 0.0745f, kPerHeight = 1.2f;  // (radians a read at a full push; a window height's turn)
    static float lx = 2, ly = 2, acc_x = 0, acc_y = 0;
    static int zoom_reads = 0;
    static uint32_t zoom_button = 0;
    if (stick_x != 0.f || stick_y != 0.f) {
      acc_x = acc_y = 0;  // (the player's own stick)
    } else {
      float mdx = 0, mdy = 0;
      if (!nwii_cam_mouse(&mdx, &mdy) && valid && lx <= 1.5f) {
        // (not captured: the pointer's own move; its x is in half widths - the picture is
        // 16:9 or 4:3 - and its y in half heights)
        mdx = (px - lx) * 0.5f * (nwii_widescreen() ? 16.f / 9.f : 4.f / 3.f), mdy = (py - ly) * 0.5f;
      }
      acc_x += mdx * kPerHeight / kRate * sens;
      acc_y -= mdy * kPerHeight / kRate * sens;  // (y down; the stick's up looks up)
      acc_x = std::clamp(acc_x, -40.f, 40.f), acc_y = std::clamp(acc_y, -40.f, 40.f);
      stick_x = std::clamp(acc_x, -1.f, 1.f), stick_y = std::clamp(acc_y, -1.f, 1.f);
      acc_x -= stick_x, acc_y -= stick_y;
      if (std::fabs(stick_x) < 0.02f) acc_x += stick_x, stick_x = 0;  // (crumbs: kept for later)
      if (std::fabs(stick_y) < 0.02f) acc_y += stick_y, stick_y = 0;
    }
    lx = valid ? px : 2.f, ly = valid ? py : 2.f;
    if (zoom_reads > 0) {
      hold |= zoom_button, --zoom_reads;
    } else if (s_switch_closing > 0) {
      --s_switch_closing;  // (a tool just chosen being taken out passes for the camera: Wheel's notches)
    } else if (const int w = s_wheel.exchange(0)) {
      zoom_button = w > 0 ? 0x4000u : 0x2000u, zoom_reads = 4;  // (C in, Z out: a notch is a short press)
      hold |= zoom_button;
    }
    s_engaged = false, s_axis = -1, s_click = false;
    return;
  }
  // (page arrows showing, and no list or grid that scrolls: the rucksack's pages - a list's rows
  // stay the wheel's)
  // (a page with sub-tabs or a list's scroll arrows - the Friends page: its page arrows switch the
  // menu's pages, Friends / Rucksack / Work, so the wheel there is the list's, never theirs)
  float scroll_ab[8][4];
  const bool tabs_up = s_tabs_frame != ~0ull && nwii_game_frames() - s_tabs_frame <= 2;
  const bool list_page = tabs_up || nwii_scroll_arrows(scroll_ab) > 0;
  const bool pages = !list_page && kind != 2 && s_arrows_frame != ~0ull && nwii_game_frames() - s_arrows_frame <= 2 &&
                     !(kind == 1 && s_active && (int)ctx.mmu.read32(s_active + 0xC) > 1);
  // ...and while that list has not been gone into (no highlight in it: the page's A goes in), a
  // notch goes in first - A - and the notches wait for the highlight, then step its rows
  {
    static int going_in = 0, in_a = 0;  // (reads left to wait for the list; of the A press)
    if (kind) going_in = in_a = 0;
    else if (list_page && going_in == 0 && s_wheel.load() != 0 && s_enter == 0 && s_enter_a == 0 && !(hold & kA)) {
      going_in = 45, in_a = 3;
      if (Log()) std::printf("[MENUMOUSE] wheel on a list not gone into: in first\n");
    }
    if (going_in > 0 && !kind) {
      if (in_a > 0) hold |= kA, --in_a;
      if (--going_in == 0) {
        s_wheel = 0;
        if (Log()) std::printf("[MENUMOUSE] wheel: no list came\n");
      }
      return;
    }
  }
  if (Wheel(kind, field_mode, (int32_t)ctx.mmu.read32(kRingState), pages, hold, stick_y)) {
    // (Choose Your Character: the stick, not the D-pad)
    if (pages && s_arrow_stick && (hold & 3u)) stick_x = (hold & 2u) ? 1.f : -1.f, hold &= ~3u;
    s_engaged = false, s_axis = -1;  // (the wheel moved the highlight: the mouse steers again when it moves)
    return;
  }
  // A click on a tabbed screen that shows no highlight (the bookshelf's tabs: its A goes into the
  // tab's list) goes in, then the highlight follows the mouse to the row under it, which is taken
  // (A once more): one click opens what it is on. The player's A is kept off meanwhile (the list
  // takes a fresh press only).
  {
    static bool was_down = false;
    const bool down = hold & kA, tabs = s_tabs_frame != ~0ull && nwii_game_frames() - s_tabs_frame <= 2;
    const bool press = down && !was_down;
    was_down = down;
    bool on_arrow = false;  // (a click on a scroll arrow just goes in: the list from its top)
    if (press && valid) {
      float ab[8][4];
      const int na = nwii_scroll_arrows(ab);
      for (int k = 0; k < na; ++k)
        on_arrow |= px >= ab[k][0] - 0.03f && px <= ab[k][2] + 0.03f && -py >= ab[k][1] - 0.03f && -py <= ab[k][3] + 0.03f;
    }
    if (!kind && tabs && valid && press && !on_arrow && -py * 240.f < s_tabs_y - 30.f) {
      s_enter = 45, s_enter_armed = false;
      if (Log()) std::printf("[MENUMOUSE] click on a tab's list: in, then the row under the mouse\n");
    } else if (s_enter > 0) {
      hold &= ~kA;
      if (!kind && --s_enter == 0 && Log()) std::printf("[MENUMOUSE] no list came\n");
    }
  }
  if (s_enter_a > 0) {
    hold |= kA, --s_enter_a;
    return;
  }
  if (!kind) return;
  // where the highlight is on the screen (the renderer notes it: the layouts' own places are not
  // the screen's - the load screen's Yes/No sits left of its layout's place, the storages' grids
  // are drawn smaller)
  float box[4];
  if (!nwii_select_box(kind, box)) return;
  const float cx = 0.5f * (box[0] + box[2]), cy = 0.5f * (box[1] + box[3]);
  if (Log()) {
    static float last[4];
    if (std::memcmp(last, box, sizeof last)) {
      std::printf("[MENUMOUSE] %.1f s: %s highlight at x %.3f..%.3f y %.3f..%.3f (pointer y down: %.3f..%.3f)\n", SDL_GetTicks() / 1000.0, grid ? "grid" : "list", box[0],
                  box[2], box[1], box[3], -box[3], -box[1]);
      std::memcpy(last, box, sizeof last);
    }
    float w[4][4];
    static float lastw[4];
    const int nw = nwii_choice_windows(w);
    for (int k = 0; k < nw; ++k)
      if (w[k][0] <= cx && cx <= w[k][2] && w[k][1] <= cy && cy <= w[k][3] && std::memcmp(lastw, w[k], sizeof lastw)) {
        std::printf("[MENUMOUSE] choice window at x %.3f..%.3f y %.3f..%.3f (pointer y down: %.3f..%.3f)\n", w[k][0], w[k][2], w[k][1],
                    w[k][3], -w[k][3], -w[k][1]);
        std::memcpy(lastw, w[k], sizeof lastw);
      }
  }
  const float d[2] = {px - cx, -py - cy};  // (the pointer's y points down)
  // (off its slot: past 60% of the way to the next one - the halfway line flipped back and forth
  // with the hand's least movement)
  const float width = box[2] - box[0];
  // (a highlight much wider than tall is a list's row - the mailbox's, the race's Pick Animal: one
  // column - so anywhere along it is on it; taken as off it, the stick was pushed sideways for
  // nothing and a click waited for that and was then dropped)
  const bool row = width > 2.f * (box[3] - box[1]) && width > 0.5f;
  auto off = [&](int ax) { return ax == 0 && row ? std::fabs(d[0]) > 0.5f * width : std::fabs(d[ax]) > s_step[ax] * 0.6f; };
  if (s_still == kSettle) SeenAt(kind, cx, cy, width);
  auto at_end = [&](int ax, int dir) { return AtEnd(kind, ax, dir, ax ? cy : cx, ax ? cx : cy, width); };
  if (valid && (std::fabs(px - s_last_px) > 1e-4f || std::fabs(py - s_last_py) > 1e-4f)) {
    // (a list only follows the mouse over it - or a little either side: the words sit off the
    // highlight's middle)
    s_engaged = grid || std::fabs(d[0]) < 0.5f * (box[2] - box[0]) + 0.15f;
    s_blocked[0] = !grid, s_blocked[1] = false;           // (lists: up and down only)
  }
  // (over a list's scroll arrow: not the list's - a click there scrolls it, see above)
  if (valid) {
    float ab[8][4];
    const int na = nwii_scroll_arrows(ab);
    for (int k = 0; k < na; ++k)
      if (px >= ab[k][0] - 0.03f && px <= ab[k][2] + 0.03f && -py >= ab[k][1] - 0.03f && -py <= ab[k][3] + 0.03f) s_engaged = false;
  }
  // (over a tabbed screen's tabs: not the list's - a click there switches the tab)
  if (valid && s_tabs_frame != ~0ull && nwii_game_frames() - s_tabs_frame <= 2 && -py * 240.f > s_tabs_y - 30.f) s_engaged = false;
  if (valid) s_last_px = px, s_last_py = py;
  else s_engaged = false;
  if (stick_x != 0.f || stick_y != 0.f) s_engaged = false, s_click = false, s_axis = -1, s_backing = false;  // (the player's own stick)
  // (standing still: within ~2 pixels of where it last stood - a carried item's highlight pulses)
  if (std::fabs(cx - s_prev_c[0]) > 0.008f || std::fabs(cy - s_prev_c[1]) > 0.008f) s_still = 0, s_prev_c[0] = cx, s_prev_c[1] = cy;
  else ++s_still;
  if (s_enter > 0) {  // (the list a click went into: to the row under the mouse, then taken)
    if (!s_enter_armed) s_enter_tries = 0, s_engaged = valid, s_blocked[0] = s_blocked[1] = false, s_enter_armed = true, s_still = 0;
    else if (!s_engaged && s_push_reads == 0 && s_axis < 0 && s_still >= kSettle) {
      const bool on = std::fabs(d[1]) < 0.1f && std::fabs(d[0]) < 0.5f * width;
      if (on || ++s_enter_tries > 2) {  // (off it: once more - the first jump may have guessed the rows' spacing)
        if (on) s_enter_a = 3;
        if (Log()) std::printf("[MENUMOUSE] in the list: %s\n", on ? "taking the row" : "the mouse is not on a row");
        s_enter = 0;
      } else {
        s_engaged = true, s_blocked[0] = s_blocked[1] = false;
      }
    } else if (--s_enter == 0 && Log()) std::printf("[MENUMOUSE] the row was not reached\n");
  }
  // a click that came with a jump to another choice or row waits for the jump: passed on at once, the
  // game took the one it was leaving or the one short of the target (a click on "No" from "Yes"
  // switched tracking on; the mailbox reads A before the stick: the letter above was opened)
  static int choice_a = 0;
  if (choice_a > 0 && s_push_reads == 0) {
    hold |= kA, --choice_a;
    return;
  }
  s_jump_moving = false;
  const bool directed = Direct(ctx, kind, grid, d, stick_x, stick_y);
  if (s_jump_moving || (s_push_reads > 0 && choice_a > 0)) {
    if (hold & kA) hold &= ~kA, choice_a = 3;
  }
  if (directed) return;
  // the nudge under way: what it did, once the highlight stands still
  if (s_axis >= 0 && s_phase >= kPush && (s_still >= kSettle || std::fabs((s_axis == 0 ? cx : cy) - s_from) < 1e-3f)) {
    const float moved = (s_axis == 0 ? cx : cy) - s_from;
    if (std::fabs(moved) > 1e-3f && s_backing) {
      s_axis = -1, s_backing = false;
    } else if (std::fabs(moved) > 1e-3f) {
      if ((moved > 0) == (s_dir > 0)) {
        // (the smallest move seen: one across the gap between the storages' two grids is wider)
        const float m = std::clamp(std::fabs(moved), 0.02f, 0.6f);
        s_step[s_axis] = s_step_seen[s_axis] ? std::min(s_step[s_axis], m) : m, s_step_seen[s_axis] = true;
        if ((d[s_axis] > 0) != (s_dir > 0) && off(s_axis)) s_blocked[s_axis] = true;  // (past the mouse: between slots)
      } else {
        s_blocked[s_axis] = true, s_back_axis = s_axis, s_back_dir = -s_dir;  // (wrapped round: back once)
        if (s_ends.size() < 256) s_ends.push_back({kind, s_axis, s_dir, s_from, s_axis ? cx : cy, width});
      }
      if (Log()) std::printf("[MENUMOUSE] %c %+d: moved %.3f\n", "xy"[s_axis], s_dir, moved);
      // NWII_MEMDIFF=1 (finding a menu's own selection): the words of MEM1 that changed with every
      // move of the highlight - by 1 a column, a small step a row - with what each move did to them
      if (std::getenv("NWII_MEMDIFF")) {
        // (per axis, a value whose change is the same for every move one way - the opposite the other
        // way - and the same, or none, for every move along the other axis: a column or row index,
        // or a pointer into the menu's entries)
        static std::vector<uint8_t> snap, snap2;  // (MEM1, MEM2: the game's objects are mostly in MEM2)
        constexpr int64_t kUnset = INT64_MIN;
        struct Cand { uint32_t a; int size; int64_t step[2]; std::string hist; };  // (a: the game's address)
        static std::vector<Cand> cands[2];
        static bool seeded[2] = {false, false};
        const std::vector<uint8_t> &m = ctx.mmu.mem1, &m2 = ctx.mmu.mem2;
        auto bank = [&](uint32_t a, bool now) -> const std::vector<uint8_t> & {
          return a >= 0x90000000u ? (now ? m2 : snap2) : (now ? m : snap);
        };
        auto off = [](uint32_t a) { return (size_t)(a >= 0x90000000u ? a - 0x90000000u : a - 0x80000000u); };
        auto rdv = [](const std::vector<uint8_t> &v, size_t a, int size) {  // (a: offset; signed, big-endian)
          if (size == 1) return (int32_t)(int8_t)v[a];
          if (size == 2) return (int32_t)(int16_t)((uint16_t)v[a] << 8 | v[a + 1]);
          return (int32_t)((uint32_t)v[a] << 24 | (uint32_t)v[a + 1] << 16 | (uint32_t)v[a + 2] << 8 | v[a + 3]);
        };
        const char *mv = s_axis == 0 ? (s_dir > 0 ? "R" : "L") : (s_dir > 0 ? "U" : "D");
        const int ax = s_axis;
        const bool wrap = (moved > 0) != (s_dir > 0);  // (a wrap round jumps: only the snapshot taken)
        auto fits = [&](Cand &c, int64_t d) {  // (d per one move the positive way)
          d *= s_dir;
          if (d > 0x10000 || d < -0x10000) return false;
          if (c.step[ax] == kUnset) c.step[ax] = d;
          return c.step[ax] == d;
        };
        if (!wrap && !snap.empty() && !snap2.empty()) {
          for (int list = 0; list < 2; ++list) {
            if (!seeded[list] && list == ax) {
              for (uint32_t base : {0x80000000u, 0x90000000u})
                for (int size : {4, 2, 1})
                  for (size_t a = base == 0x80000000u ? 0x3000 : 0; a + 4 <= (base == 0x80000000u ? 24u << 20 : 64u << 20); a += size) {
                    const int64_t d = (int64_t)rdv(bank(base, true), a, size) - rdv(bank(base, false), a, size);
                    Cand c{(uint32_t)(base + a), size, {kUnset, kUnset}, std::string(mv) + std::to_string(d)};
                    if (d != 0 && fits(c, d) && cands[list].size() < 3000000) cands[list].push_back(c);
                  }
              seeded[list] = true;
            } else if (seeded[list]) {
              std::vector<Cand> keep;
              for (auto &c : cands[list]) {
                const size_t a = off(c.a);
                const int64_t d = (int64_t)rdv(bank(c.a, true), a, c.size) - rdv(bank(c.a, false), a, c.size);
                if (fits(c, d)) c.hist += std::string(" ") + mv + std::to_string(d), keep.push_back(c);
              }
              cands[list].swap(keep);
            }
          }
        }
        snap = m, snap2 = m2;
        // NWII_MEMWATCH=<addr>[,<addr>...]: 16 halfwords from each, at every move
        if (const char *w = std::getenv("NWII_MEMWATCH")) {
          for (const char *p = w; *p;) {
            const uint32_t a = (uint32_t)std::strtoul(p, nullptr, 16);
            std::printf("[MEMWATCH] %s %08x:", mv, a);
            for (int k = 0; k < 16; ++k) std::printf(" %d", (int16_t)ctx.mmu.read16(a + 2 * k));
            std::printf("\n");
            const char *c = std::strchr(p, ',');
            if (!c) break;
            p = c + 1;
          }
        }
        for (int list = 0; list < 2; ++list) {
          std::printf("[MEMDIFF] after %s%s: %s %zu candidates\n", mv, wrap ? " (wrap)" : "", list ? "row" : "column", cands[list].size());
          for (size_t k = 0; k < cands[list].size() && k < 16; ++k)
            std::printf("[MEMDIFF]   %08x (%d): %s\n", cands[list][k].a, cands[list][k].size, cands[list][k].hist.c_str());
        }
      }
      s_axis = -1;
    } else if (s_phase >= kPush + kWait && s_tries == 0 && s_still >= kSettle) {
      s_tries = 1, s_phase = 0;  // (once more)
    } else if (s_phase >= kPush + kWait && s_still >= kSettle) {
      if (Log()) std::printf("[MENUMOUSE] %c %+d: no move\n", "xy"[s_axis], s_dir);
      s_blocked[s_axis] = true, s_axis = -1, s_backing = false;  // (the end of a list)
    }
    if (s_axis < 0) s_rest = kRest;
  }
  const bool over = !off(0) && !off(1);
  auto ended = [&](int ax) { return s_blocked[ax] || at_end(ax, d[ax] > 0 ? 1 : -1); };
  // (an axis that can't go on - a one-column list sideways - doesn't stop the other)
  const bool reachable = (off(0) && !ended(0)) || (off(1) && !ended(1));
  if (s_engaged && (over || !reachable) && s_axis < 0 && s_back_axis < 0) {
    if (Log()) std::printf("[MENUMOUSE] stop: over %d, blocked %d/%d, ends %d/%d, off %d/%d (d %.3f %.3f, step %.3f %.3f)\n", over,
                           s_blocked[0], s_blocked[1], at_end(0, d[0] > 0 ? 1 : -1), at_end(1, d[1] > 0 ? 1 : -1), off(0), off(1), d[0],
                           d[1], s_step[0], s_step[1]);
    s_engaged = false;
  }
  // a click while the highlight is on its way waits for it (and is dropped if the mouse is not over
  // anything it can reach)
  if ((hold & kA) && s_engaged && s_click_reads == 0) s_click = true;
  if (s_click) {
    hold &= ~kA;
    if (!s_engaged && s_axis < 0 && s_back_axis < 0) {
      if (over) s_click_reads = 3;
      s_click = false;
    }
  }
  if (s_click_reads > 0) hold |= kA, --s_click_reads;
  // the next nudge
  if (s_axis < 0 && s_rest > 0) {
    --s_rest;
    return;
  }
  if (s_axis < 0 && s_still < kSettle) return;  // (still sliding from the last move)
  if (s_axis < 0) {
    if (s_back_axis >= 0) s_axis = s_back_axis, s_dir = s_back_dir, s_back_axis = -1, s_backing = true;
    else if (s_engaged && !over) {
      // along the axis the mouse is further off (in slots), and not past an end found before
      auto can = [&](int ax) { return !s_blocked[ax] && off(ax) && !at_end(ax, d[ax] > 0 ? 1 : -1); };
      const float r0 = std::fabs(d[0]) / s_step[0], r1 = std::fabs(d[1]) / s_step[1];
      const int ax = can(0) && (!can(1) || r0 >= r1) ? 0 : can(1) ? 1 : -1;
      if (ax < 0) return;
      s_axis = ax, s_dir = d[ax] > 0 ? 1 : -1;
    } else {
      return;
    }
    s_from = s_axis == 0 ? cx : cy, s_phase = 0, s_tries = 0;
  }
  if (s_phase < kPush) (s_axis == 0 ? stick_x : stick_y) = (float)s_dir;
  ++s_phase;
}

// ---- The free camera (photo mode): C_MTXLookAt (0x8025EC50: r3 the matrix, r4 the eye, r5 up, r6
// the target, each 3 floats) builds the views; while the camera is out the view's eye and target are
// moved by the free camera's offset (NWII_LOOKATLOG=1: the calls made while the camera is out)
namespace {
bool LookAtHook(nwii::runtime::CPUContext &ctx) {
  static const bool log = std::getenv("NWII_LOOKATLOG") != nullptr;
  if (!log || (int32_t)ctx.mmu.read32(0x8050C2D0) != 3) return false;
  static std::map<uint32_t, uint32_t> last;
  const uint32_t now = SDL_GetTicks();
  if (now - last[ctx.lr] < 1000) return false;
  last[ctx.lr] = now;
  auto v = [&](uint32_t a) { return std::array<float, 3>{F(ctx, a), F(ctx, a + 4), F(ctx, a + 8)}; };
  const auto e = v(ctx.gpr[4]), u = v(ctx.gpr[5]), t = v(ctx.gpr[6]);
  std::printf("[LOOKAT] %.1f s from %08X eye %.2f %.2f %.2f up %.2f %.2f %.2f target %.2f %.2f %.2f (mtx %08X)\n", now / 1000.0, ctx.lr, e[0], e[1], e[2],
              u[0], u[1], u[2], t[0], t[1], t[2], ctx.gpr[3]);
  return false;
}
const bool s_lookat_hooked = (std::getenv("NWII_LOOKATLOG") ? nwii_native_hook(0x8025EC50, LookAtHook) : void(), true);
// (NWII_LOOKATLOG: the graphics library's functions that cross vectors - a view's making - too)
bool ProbeHook(nwii::runtime::CPUContext &ctx) {
  static const bool log = std::getenv("NWII_LOOKATLOG") != nullptr;
  if (!log || (int32_t)ctx.mmu.read32(0x8050C2D0) != 3) return false;
  static std::map<uint64_t, uint32_t> last;
  const uint32_t now = SDL_GetTicks();
  const uint64_t key = (uint64_t)ctx.pc << 32 | ctx.lr;
  if (now - last[key] < 2000) return false;
  last[key] = now;
  auto f3 = [&](uint32_t a) {
    char b[64];
    if (a >= 0x80000000u && a < 0x94000000u) std::snprintf(b, sizeof b, "%08X(%.2f %.2f %.2f)", a, F(ctx, a), F(ctx, a + 4), F(ctx, a + 8));
    else std::snprintf(b, sizeof b, "%08X", a);
    return std::string(b);
  };
  std::printf("[PROBE] %.1f s %08X from %08X r3 %s r4 %s r5 %s r6 %s f1 %.3f\n", now / 1000.0, ctx.pc, ctx.lr, f3(ctx.gpr[3]).c_str(),
              f3(ctx.gpr[4]).c_str(), f3(ctx.gpr[5]).c_str(), f3(ctx.gpr[6]).c_str(), ctx.fpr[1]);
  return false;
}
const bool s_probes_hooked = [] {
  if (std::getenv("NWII_LOOKATLOG"))
    for (uint32_t a : {0x803690D0u, 0x80369530u, 0x8036AEE0u, 0x8036C420u, 0x8036C7C0u, 0x8036FD80u, 0x8035B910u, 0x80366FC0u, 0x800F869Cu, 0x800F8718u, 0x800F9864u, 0x80056E90u})
      nwii_native_hook(a, ProbeHook);
  return true;
}();
}  // namespace

// ---- The free camera (photo mode): while the camera is out and the player has it on (their
// button: F), the camera moves away from the player: the stick (keys) moves it along the view's
// forward / sideways, the D-pad's up / down raises / lowers it; the mouse still aims (the game's
// own turning). The game's view matrix (0x80501FCC, 3 x 4: rows the camera's axes in the world,
// translation -R * eye) holds the camera's axes. Moving the eye by d shifts everything in the
// view's own axes by -R * d; the renderer folds that into the projection of the camera's 3D draws
// (renderer_gl.cpp: the widest field of view - the shadows' narrow one is left alone), so all
// drawn - the photo too - is seen from there. (The aiming view's matrices are made on the stack and
// the view's pointer table is set again each picture, so moving the game's own view didn't take.)
// The offset is kept in the world's axes (turning doesn't swing it), goes when the camera is put
// away, and stays within 15 units.
void nwii_freecam_toggle() {
  if (nwii_game_frames() - s_free_frame > 5) return;  // (only while the camera is out)
  g_freecam = !g_freecam.load();
  std::printf("[CAMERA] free camera %s\n", g_freecam.load() ? "on" : "off");
}

// NWII_VIEWWATCH=1 (debugging the free camera): every game function hooked; while the camera is out,
// a change of the view matrix (0x80501FCC) between two function entries is logged with both
namespace {
bool ViewWatch(nwii::runtime::CPUContext &ctx) {
  static uint32_t last_v[12], prev_pc = 0, prev_lr = 0;
  static std::map<uint64_t, int> seen;
  if ((int32_t)ctx.mmu.read32(0x8050C2D0) != 3) { prev_pc = ctx.pc, prev_lr = ctx.lr; return false; }
  // (NWII_VIEWWATCH=<address hex>: that word's 12 words instead of the view matrix)
  static const uint32_t at = [] { const char *e = std::getenv("NWII_VIEWWATCH"); const uint32_t a = e ? (uint32_t)std::strtoul(e, nullptr, 16) : 0; return a >= 0x80000000u ? a : 0x80501FCCu; }();
  uint32_t v[12];
  for (int i = 0; i < 12; ++i) v[i] = ctx.mmu.read32(at + 4 * i);
  if (std::memcmp(v, last_v, sizeof v)) {
    std::memcpy(last_v, v, sizeof v);
    const uint64_t key = (uint64_t)prev_pc << 32 | ctx.pc;
    if (seen[key]++ < 3)
      std::printf("[VIEWWATCH] %.2f s changed between %08X (from %08X) and %08X (from %08X)\n", SDL_GetTicks() / 1000.0, prev_pc, prev_lr, ctx.pc, ctx.lr);
  }
  prev_pc = ctx.pc, prev_lr = ctx.lr;
  return false;
}
}  // namespace
const bool s_viewwatch = [] {
  if (std::getenv("NWII_VIEWWATCH"))
    for (size_t i = 0; i < g_dispatch_count; ++i) {
      const uint32_t a = g_dispatch_entries[i].addr;
      if (a >= 0x80004000u && a < 0x80400000u && !(a >= 0x8025E000u && a < 0x8025F400u)) nwii_native_hook(a, ViewWatch);
    }
  return true;
}();

// Culling margin (photo mode). Each view is made by 0x800642D0 (r3 the view; its lens [r3 + 20] -
// for the camera, the camera's own object: +424 the angle, radians, the view's height; +428 the
// aspect): its projection, its four view planes (0x80064638) and whatever else the game culls by.
// A prop is left out once its middle is past the view's edge, so wide ones - the ground's pieces -
// vanished at the sides while still partly in view, more so zoomed out and from high up. While the
// camera is out this hook makes the camera's view with the angle widened (tangent x
// NWII_CULLMARGIN, default 1.3; 1 = off) and puts the angle straight back (the zoom, made from the
// angle elsewhere, never sees it); the renderer narrows the projection made from the widened angle
// back (nwii_lens_widened: it knows it by its value), so the picture keeps its framing.
void nwii_lens_widened(float p2, float k);  // hle/gx/renderer_gl.cpp
// Widescreen: the same, outside the camera too (NWII_NOWIDECULL=1: only with the camera out).
namespace {
bool ViewHook(nwii::runtime::CPUContext &ctx) {
  static bool inside = false;
  static const float k = std::getenv("NWII_CULLMARGIN") ? (float)std::atof(std::getenv("NWII_CULLMARGIN")) : 1.3f;
  // NWII_CULLLOG=1: each second while the camera is out, how the views went (for a player's log)
  static const bool clog = std::getenv("NWII_CULLLOG") != nullptr;
  static uint32_t n_all = 0, n_lens = 0, n_done = 0, n_back = 0, t0 = 0, last_lens = 0, last_cam = 0;
  static float last_angle = 0;
  const int32_t field = (int32_t)ctx.mmu.read32(0x8050C2D0);
  // (in widescreen, always: the game's culling was made for 4:3, and props at the wider sides came
  // and went as the player walked - the river showed through where the ground was left out)
  static const bool wide_all = nwii_widescreen() && !std::getenv("NWII_NOWIDECULL");
  if (clog && (field == 3 || wide_all)) {
    ++n_all;
    if (SDL_GetTicks() - t0 > 1000) {
      t0 = SDL_GetTicks();
      std::printf("[CULLLOG] %.1f s (screen %d): views made %u, the camera's %u, widened %u (came back %u); margin %.2f; last lens %08X camera %08X angle %.4f\n",
                  t0 / 1000.0, field, n_all, n_lens, n_done, n_back, k, last_lens, last_cam, last_angle);
      n_all = n_lens = n_done = n_back = 0;
    }
  }
  if (inside || k == 1.f || (field != 3 && !wide_all)) return false;
  const uint32_t lens = ctx.mmu.read32(ctx.gpr[3] + 20), cam = ctx.mmu.read32(0x80501E40 + 56);
  last_lens = lens, last_cam = cam;
  if (lens != cam) return false;  // (the camera's view only)
  ++n_lens;
  const float angle = F(ctx, lens + 424);
  last_angle = angle;
  if (!(angle > 0.005f && angle < 3.f)) return false;
  ++n_done;
  const float t = std::tan(angle * 0.5f), wt = std::min(std::tan(1.45f), t * k), wide = 2.f * std::atan(wt);
  nwii_lens_widened(1.f / wt, wt / t);
  SetF(ctx, lens + 424, wide);
  inside = true;
  const bool back = CallGame(ctx, ctx.pc, ctx.gpr[3], ctx.gpr[4]);
  inside = false;
  SetF(ctx, lens + 424, angle);
  n_back += back;
  return back;  // (not back: let the game run it as ever)
}
const bool s_view_hooked = (nwii_native_hook(0x800642D0, ViewHook), true);
}  // namespace

// A field plot's tall trees. Crops are drawn in two steps: each plot's ball (centre [plot + 52], radius
// [plot + 64]) is tested against the view (0x800648D0), then each crop's own. The plot's ball fits low
// crops only - fruit trees reach 3 units out of it - so a plot just past the picture's edge took its
// trees with it while they still filled a corner. The plot's ball is tested NWII_PLOTMARGIN units
// (default 10; 0 = the game's own) larger, where the game makes ready (0x8007FF6C, 0x80080A30) and draws
// (0x800800A0) its plots; the crops' own tests still leave out what can't be seen.
namespace {
bool PlotBall(nwii::runtime::CPUContext &ctx) {
  static const double margin = std::getenv("NWII_PLOTMARGIN") ? std::atof(std::getenv("NWII_PLOTMARGIN")) : 10.0;
  if (ctx.lr == 0x800800A4u || ctx.lr == 0x8007FF70u || ctx.lr == 0x80080A34u) ctx.fpr[1] += margin;
  return false;  // (the game's test itself runs)
}
const bool s_plots_hooked = (nwii_native_hook(0x800648D0, PlotBall), true);
}  // namespace

// A map piece's whole extent, while the camera isn't where the game put it (the free camera in play, the
// camera tool's). The cone culling above (0x8023AB14: r3 the piece, +0 shown, +4 .. +24 its box; r4 the
// table; r5 the model's matrix, r6 the view) goes by the middle of the box: a piece is left out once that
// is 15 units behind the camera (70 for the wide ones) however far it reaches, and from Toucan Island's
// shore, looking out, the sea around it - a sheet some 95 units in radius about the island's middle - went.
// The ball around the box is tested instead, against the picture's own sides; what the game itself would
// show stays shown. NWII_PIECEBALL=0: the middle only.
namespace {
bool PieceBall(nwii::runtime::CPUContext &ctx) {
  static const bool off = [] { const char *e = std::getenv("NWII_PIECEBALL"); return e && std::atoi(e) == 0; }();
  if (off || !(nwii_playcam_moved() || s_camera_out)) return false;
  const uint32_t piece = ctx.gpr[3], table = ctx.gpr[4], model = ctx.gpr[5], view = ctx.gpr[6];
  const uint32_t cam = ctx.mmu.read32(0x80501E40 + 56);
  if (cam < 0x90000000u || cam >= 0x94000000u) return false;
  float lo[3], hi[3], m[12], v[12];
  for (int i = 0; i < 3; ++i) lo[i] = F(ctx, piece + 4 + 4 * i), hi[i] = F(ctx, piece + 16 + 4 * i);
  for (int i = 0; i < 12; ++i) m[i] = F(ctx, model + 4 * i), v[i] = F(ctx, view + 4 * i);
  float mid[3], half2 = 0;  // (in the world: the middle; the box's half sides, turned and scaled)
  for (int r = 0; r < 3; ++r) {
    mid[r] = m[4 * r + 3];
    float reach = 0;
    for (int c = 0; c < 3; ++c) {
      mid[r] += m[4 * r + c] * (lo[c] + hi[c]) * 0.5f;
      reach += std::fabs(m[4 * r + c] * (hi[c] - lo[c]) * 0.5f);
    }
    half2 += reach * reach;
  }
  const float ball = std::sqrt(half2);
  const float x = v[0] * mid[0] + v[1] * mid[1] + v[2] * mid[2] + v[3];
  const float z = v[8] * mid[0] + v[9] * mid[1] + v[10] * mid[2] + v[11];  // (ahead of the camera: below 0)
  if (z - ball > 0 || z + ball < F(ctx, table + 8)) return false;
  // half the picture's width at depth 1, a little over
  const float side = std::tan(std::clamp(F(ctx, cam + 424), 0.01f, 2.8f) * 0.5f) * std::max(F(ctx, cam + 428), 1.78f) * 1.1f;
  if (std::fabs(x) + side * z > ball * std::sqrt(1 + side * side)) return false;
  ctx.mmu.write32(piece, 1);
  return true;
}
const bool s_pieces_hooked = (nwii_native_hook(0x8023AB14, PieceBall), true);
}  // namespace

// The tool switch's ring, each tick: 0x8017F6A8 (r3 the ring, f1 the tick's seconds) moves it, then
// places its slots with 0x80180894. A slot is 4 1/2 ticks away: a turn ends partway through a tick,
// and with the direction held the next one started from the slot itself - the rest of that tick
// was dropped, so a ring kept turning (D-pad or wheel) slowed at every slot, plain to see with
// in-between pictures. What was left over goes into the next turn (NWII_RINGSTEADY=0: as it was).
// The wheel's notches are counted off here, one for each slot it set out for; with several waiting
// the ring turns half as fast again, so it doesn't go on long after the hand has stopped.
namespace {
struct RingWas { int state = -1; float offset = 0, speed = 0, slot = 0, dt = 0; } s_ring_was;
bool RingMove(nwii::runtime::CPUContext &ctx) {
  if (ctx.gpr[3] != kRing) return false;
  s_ring_was = {(int32_t)ctx.mmu.read32(kRingState), F(ctx, kRingOffset), F(ctx, kRingSpeed), F(ctx, kRingSlot), (float)ctx.fpr[1]};
  return false;
}
bool RingTurn(nwii::runtime::CPUContext &ctx) {
  if (ctx.gpr[3] != kRing || ctx.lr != 0x8017FBE4u) return false;
  static const bool steady = [] { const char *e = std::getenv("NWII_RINGSTEADY"); return !e || std::atoi(e) != 0; }();
  const RingWas &was = s_ring_was;
  const int state = (int32_t)ctx.mmu.read32(kRingState);
  if ((state != kRingOn && state != kRingBack) || F(ctx, kRingOffset) != 0.f) return false;
  // (a turn has just started: from rest, or on from the last)
  if (was.state != kRingStill && was.state != state) return false;
  float speed = F(ctx, kRingSpeed);
  const float slot = F(ctx, kRingSlot);
  const int pending = s_wheel.load();
  if (s_switch_held && pending && (pending > 0) == (state == kRingBack)) {
    s_wheel -= pending > 0 ? 1 : -1;
    if (std::abs(pending) > 2 && slot < 13.f) SetF(ctx, kRingSpeed, speed *= 1.5f);
    if (Log()) std::printf("[MENUMOUSE] wheel: tool %s\n", pending > 0 ? "back" : "on");
  }
  if (steady && was.state == state && was.speed > 0.f) {
    const float over = (std::fabs(was.offset) + was.speed * was.dt - was.slot) / was.speed;  // (seconds)
    if (over > 0.f && over <= was.dt) {
      const float on = std::min(over * speed, 0.9f * slot);
      SetF(ctx, kRingOffset, state == kRingBack ? on : -on);
    }
  }
  return false;
}
const bool s_ring_hooked = (nwii_native_hook(0x8017F6A8, RingMove), nwii_native_hook(0x80180894, RingTurn), true);
}  // namespace

// NWII_CONELOG=1: the cone-culling routine 0x8023AB14's parameters (r4: 5 floats), when they change
namespace {
bool ConeLog(nwii::runtime::CPUContext &ctx) {
  static std::map<uint64_t, int> seen;
  if ((int32_t)ctx.mmu.read32(0x8050C2D0) != 3) return false;
  const uint64_t key = (uint64_t)ctx.gpr[4] << 32 | ctx.lr;
  if (seen[key]++ == 0) {
    std::printf("[CONE] %.2f s from %08X params %08X:", SDL_GetTicks() / 1000.0, ctx.lr, ctx.gpr[4]);
    for (int i = 0; i < 5; ++i) std::printf(" %.4f", F(ctx, ctx.gpr[4] + 4 * i));
    std::printf(" r5 %08X r6 %08X\n", ctx.gpr[5], ctx.gpr[6]);
  }
  static uint32_t t0 = 0;
  if (SDL_GetTicks() - t0 > 3000) {
    t0 = SDL_GetTicks();
    for (auto &[k, n] : seen) std::printf("[CONE] params %08X from %08X: %d calls, now %.3f %.3f %.3f\n", (uint32_t)(k >> 32), (uint32_t)k, n, F(ctx, (uint32_t)(k >> 32)), F(ctx, (uint32_t)(k >> 32) + 4), F(ctx, (uint32_t)(k >> 32) + 16));
  }
  return false;
}
const bool s_conelog = (std::getenv("NWII_CONELOG") ? nwii_native_hook(0x8023AB14, ConeLog) : void(), true);
}  // namespace
