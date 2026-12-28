// Game-side frame interpolation (local addition; NWII_GAMEINTERP=1).
//
// The game runs its logic 30 times a second and counts time in frames, so it cannot simply run
// at 60. Instead each logic tick is drawn twice: once halfway back to the previous tick, then as
// it is. The game's frame (main.dol 0x8024C5E0) is
//
//   logic; FrameShow (0x80055464: show the picture drawn last tick); Draw (0x8024C71C, main)
//
// and the pre-hook on FrameShow ([hle_prehooks] "80055464" = "AP_FrameShow") turns it into
//
//   logic; FrameShow; Draw with the in-between state; FrameShow; Draw
//
// by pointing return addresses back at FrameShow's entry (a hook cannot call game code and wait:
// a thread switch inside unwinds the native stack), so the pre-hook runs again after each step.
// The frame swap (0x802FF83C, "AP_FrameSwap", with "80269570" = "AP_VIWait") then waits only
// until a retrace has passed since the last show, instead of for two.
//
// On a 120 Hz display ([graphics] smooth_120, MaxPictures) each tick is drawn four times: at a
// quarter, a half and three quarters of the way from the last tick (s_alpha: every blend below
// goes that far), then as it is - "Draw; FrameShow" three times over - and two of the four shows
// don't wait for a retrace, so a tick still spans two retraces and the presenter (core/main.cpp)
// shows each picture for one refresh. A tick's own history (last tick's values) is kept once,
// after its last in-between draw (CommitTick).
//
// On a display that isn't a multiple of 60 Hz (144, 165, 75, 100 ...) the ticks can't keep one
// place among the refreshes, so the in-between pictures are timed instead: each tick draws one for
// each refresh that falls before the next tick (4 or 5 at 144 Hz), at the point the motion has
// reached at that refresh (s_tl_alphas), and each picture carries its time for the presenter
// (core/main.cpp: the timeline). Auto steps between every refresh, every other one, and so on.
//
// The draw draws render lists the logic built: each scene (main + 4 * 0..16) has a list being
// built (scene + 0) and the one to draw (scene + 4, cleared once drawn); the frame function
// swaps them before FrameShow, and the next tick clears the old one before building into it.
// So at the in-between draw a scene holds this tick's list and, intact, last tick's. The draw
// slots are put back after the in-between draw, and so is each listed model's display-list
// parity (model + 0x30: the draw flips it), and the text queue's counts (0x806B419C/0x806B4198,
// cleared at the end of the draw by 0x802231A0).
//
// The camera: models are display lists built in the logic with positions already in the
// camera's view space, so the in-between camera is applied after them: a scene's list loads
// its view matrix into the engine (a node of type 0, slot 4, a copy of camera + 0x2C0: 0x802F4030
// puts it there, 0x80302688 loads it); for the in-between draw that load also sends the renderer
// the correction from this tick's view to the halfway one (renderer_gl.cpp kCamCorrReg), which it
// applies to every 3D vertex until the next.
#include "runtime/cpu_context.h"
#include <algorithm>
#include <atomic>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <set>
#include <string>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <functional>
#include <tuple>
#include "runtime/config.h"
#include "runtime/host.h"
#include "runtime/ui.h"
#include <SDL.h>
bool nwii_hitch_on();                            // core/prof.cpp: the hitch capture is on
void nwii_hitch_event(const std::string &what);  // ...an event for it

using namespace nwii::runtime;

bool AP_WideTextEntry(CPUContext &ctx);  // ap_widescreen.cpp: false = not drawn (a hidden button prompt)
bool AP_WideNameShift(float *shift);
void AP_GameInterpPlatesRestore(CPUContext &ctx);
namespace nwii::runtime {
void GX_FlushSnapshot(uint32_t addr, uint32_t len, bool drop);  // hle/gx.cpp
}
uint64_t nwii_input_reads();  // ap_kpad.cpp
int nwii_vi_refreshes();      // core/main.cpp: display refreshes per game retrace (0: not locked)
int nwii_display_hz();        // ...the display's refresh rate (0: unknown)
bool nwii_timed_display();    // ...timed pictures (a display that isn't a multiple of 60 Hz)
bool nwii_timeline(int64_t *base, int64_t *phase, int64_t *period);  // ...their timeline and the refreshes
void nwii_timeline_start(int64_t base);
int64_t nwii_now_ns();
double nwii_tick_ns();
uint64_t nwii_pictures_published();  // hle/gx/renderer_gl.cpp: pictures the renderer finished

// On whenever frame interpolation is ([graphics] frame_interpolation in the config); it used to
// need NWII_GAMEINTERP=1, and a launch without it silently fell back to the renderer's older
// interpolation (guessed from the GPU commands: shimmering particles, jittery letters).
// NWII_GAMEINTERP=0 picks that older one, NWII_GAMEINTERP=1 forces this one on.
// The smoothing mode, changeable while playing (the in-game menu): 0 off, 1 auto, 2 always
// (from [graphics] frame_interpolation, NWII_SMOOTH=always)
static std::atomic<int> s_smooth_mode{-1};
int nwii_smooth_mode() {
  int m = s_smooth_mode;
  if (m < 0) {
    const char *e = std::getenv("NWII_SMOOTH");
    const auto &c = nwii::runtime::Config::get();
    m = (e ? std::strcmp(e, "always") == 0 : c.frame_interpolation_always) ? 2 : 1;
    s_smooth_mode = m;
  }
  return m;
}
void nwii_set_smooth_mode(int mode) { s_smooth_mode = mode; }

bool nwii_game_interp() {
  static const bool on = [] {
    const char *e = std::getenv("NWII_GAMEINTERP");
    return e ? std::atoi(e) != 0 : nwii::runtime::Config::get().frame_interpolation;
  }();
  return on;
}

// Renderer-built in-between pictures (NWII_SMOOTH=renderer; see "Guided" below): the game draws
// each tick once, and the renderer makes the in-between picture from that draw with what the game
// tells it moved - for CPUs too slow to draw the scene twice (a Steam Deck's).
// Blended in-between pictures ([graphics] smoothing_method = "blend", or NWII_SMOOTH=blend; also from
// the menu while playing): with two or more in-between pictures a tick, the game draws the first of
// them and the real one, and the others are made from their commands (hle/gx.cpp GX_Blend*,
// hle/gx/stream_blend.cpp). NWII_BLENDCHECK=1 (a test): the game draws them all, and the made ones are
// compared with its own (=2: and shown as well, right after them); NWII_BLENDLOG=1: what it costs.
static int BlendCheck() {
  static const int on = std::getenv("NWII_BLENDCHECK") ? std::atoi(std::getenv("NWII_BLENDCHECK")) : 0;
  return on;
}
static bool BlendOn() {
  static const char *const e = std::getenv("NWII_SMOOTH");
  static const bool env = e && std::strcmp(e, "blend") == 0;
  // NWII_BLENDFLIP=<s> (a test): on and off in turn, that long each, as if switched in the menu
  static const double flip = std::getenv("NWII_BLENDFLIP") ? std::atof(std::getenv("NWII_BLENDFLIP")) : 0;
  if (flip > 0) {
    static const auto t0 = std::chrono::steady_clock::now();
    return (long)(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() / flip) & 1;
  }
  return env || BlendCheck() || nwii::runtime::Config::get().smoothing_blend;
}
// NWII_GUIDECHECK=1 (a test): the game draws its own in-between pictures as usual and the renderer
// also makes one from each real draw, for comparing the two (NWII_SHOTPAIRS: a real draw's
// pair_<k>_mid.ppm against the game's own in-between, pair_<k-1>.ppm).
static bool GuideCheck() {
  static const bool on = std::getenv("NWII_GUIDECHECK") != nullptr;
  return on;
}
static bool GuidedGame() {  // the game draws once a tick ([graphics] smoothing_method = "renderer")
  static const bool on = [] {
    const char *e = std::getenv("NWII_SMOOTH");
    return nwii_game_interp() && (e ? std::strcmp(e, "renderer") == 0 : nwii::runtime::Config::get().smoothing_renderer);
  }();
  return on;
}
bool nwii_guided_interp() {  // the renderer makes in-between pictures from the game's guidance
  static const bool on = GuidedGame() || (nwii_game_interp() && GuideCheck());
  return on;
}

namespace nwii::runtime {
void GX_MidSnapshot(uint32_t addr, uint32_t len, const uint8_t *data = nullptr);  // hle/gx.cpp
void GX_BlendTap(int k);  // (blended pictures)
void GX_BlendHold();
void GX_BlendNone();
void GX_BlendShow(bool on);
int GX_BlendFinish(float at, const float *alpha, const uint32_t *stamp, int n);
bool g_guide_on = false;  // the real draw carries in-between matrices (ap_psmtx.cpp asks)
void GuideConcat(const float *a, const float *b, const float *ab);
}

namespace {
constexpr uint32_t kMain = 0x8060C790;        // the game's main object (scenes, cameras)
constexpr uint32_t kFrameShow = 0x80055464;   // copies the picture out and swaps
constexpr uint32_t kFrameShowRet = 0x8024C6D4;  // FrameShow's call in the frame function
constexpr uint32_t kSwapFromShow = 0x80055500;  // the swap's call in FrameShow
constexpr uint32_t kDraw = 0x8024C71C;        // draws the frame (3D layers, then 2D)
constexpr uint32_t kSwapLastWaitRet = 0x803005D8;  // after the swap's last VIWaitForRetrace
constexpr int kScenes = 0x11;
constexpr int kShadowScene = 6;  // main + 4 * 6: the shadow casters, from the light camera
// render list (0x34 bytes) and its nodes
constexpr uint32_t kViewSlot = 4, kModelParity = 0x30;
// model instance (type-10 node data[0]): +0x08 its nodes (0xD0 each, world matrix at +0x38),
// +0x28 the model resource (+0x04 mesh list: u16 node, material, shape, -; +0x60 materials, 0xB4
// each; +0xA8 mesh count)
constexpr uint32_t kInstNodes = 0x08, kInstRes = 0x28, kNodeStride = 0xD0, kNodeWorld = 0x38,
                   kResMeshes = 0x04, kResMeshCount = 0xA8, kResMaterials = 0x60, kMatStride = 0xB4;
// a node's shapes (node + 0xC8, 0x88 each): +0x20 its two vertex buffers ({size, descriptors}),
// +0x24 attribute list bytes, +0x28 attribute list (u16: 0x100 positions, 0x200 normals...),
// +0x2E double-buffered (CPU-skinned), +0x30 parity (the buffer drawn); descriptors 0x24 bytes
// per attribute, +0 the array (floats, 12 bytes a vertex), +0x10 its length in bytes
constexpr uint32_t kNodeShapes = 0xC8, kShapeStride = 0x88, kShapeBuffers = 0x20, kShapeAttrBytes = 0x24,
                   kShapeAttrs = 0x28, kShapeDouble = 0x2E, kShapeParity = 0x30, kDescStride = 0x24, kDescBytes = 0x10;
constexpr uint32_t kTextCount = 0x806B419C, kTextCount2 = 0x806B4198;
constexpr uint32_t kEffectSystem = 0x8068B334;  // nw4r::ef::EffectSystem (0x8034C970 returns it)
constexpr int kEffectGroups = 2;
constexpr uint32_t kEffectList = 0x804EE000;  // effect objects (head of a linked list: next +4, object +0xC)
constexpr uint32_t kOverlayCount = 0x80502108;  // full-screen overlays queued (drawn by 0x8010387C, cleared by 0x80103914)
// text queue entries (0x28 bytes): +0x0C layer, +0x14/+0x18 x/y (int), +0x24 the string's index
// in 0x805EB688 (u16 characters)
constexpr uint32_t kTextQueue = 0x805EC688, kTextStride = 0x28, kTextStrings = 0x805EB688;
constexpr uint32_t kListRoot = 0x04, kListFirst = 0x08, kNodeNext = 0x0C, kNodeType = 0x10,
                   kNodeSlot = 0x14, kNodeSize = 0x18, kNodeData = 0x1C;

int s_stage = 0;
uint32_t s_show_lr = 0;
uint64_t s_tick = 0;
uint64_t s_late_shows = 0;  // guided: late ticks shown without the extra retrace wait (AP_FrameSwap)
bool s_skip_wait = false;  // the current swap is a show's: skip its last retrace wait
bool s_free_show = false;  // the next show is one of a tick's in-between ones that doesn't wait (four a tick)
int s_pics = 2, s_pic = 1;  // pictures this tick (in-between ones + the real one); the in-between one being drawn
// Timed pictures (core/main.cpp nwii_timed_display: a 144 or 165 Hz display ...): this tick's
// in-between pictures are drawn for the refreshes before the next tick (s_tl_alphas: how far each
// lies from last tick to this one), and every picture carries its time (CP 0xFA, SendStamp). Two of
// a tick's shows wait for a retrace, as ever (the real one's and the in-between one nearest
// halfway, s_tl_wait), so the game keeps its pace; the others don't.
bool s_timed = false, s_tl_pics = false;  // this tick: timed; its in-between pictures are
uint64_t s_tl_tick = 0;                   // the game's ticks, for the pictures' times
std::vector<float> s_tl_alphas;
int s_tl_wait = 1;
// blended pictures: this tick has them; where all its in-between pictures lie (the game draws the
// first); the real picture is being drawn, its commands held back
bool s_blend = false, s_blend_real = false;
std::vector<float> s_blend_at;

struct Slot { uint32_t scene, list; };
std::vector<Slot> s_slots;  // each scene's list to draw, as before the in-between draw
struct Parity { uint32_t model; uint16_t bits; };
std::vector<Parity> s_parity;  // the listed models' display-list parity, as before it
struct Mat { uint32_t addr; float m[12]; };
std::vector<Mat> s_worlds;  // node world matrices changed for the in-between draw, as they were
struct WorldPrev { float m[12]; uint64_t tick; };
std::unordered_map<uint32_t, WorldPrev> s_world_prev, s_world_next;  // by matrix address
std::unordered_set<uint32_t> s_world_seen;
struct Skin { uint32_t addr; std::vector<float> v; };
std::vector<Skin> s_skins;  // skinned vertex arrays changed for the in-between draw, as they were
std::unordered_set<uint32_t> s_skin_seen;
struct Tint { uint32_t addr; std::vector<uint32_t> c; };
std::vector<Tint> s_tints;  // sprites' corner colours changed for the in-between draw, as they were
struct TintTicks { std::vector<uint32_t> now, was; uint64_t tick = 0, was_tick = 0; };
std::unordered_map<uint32_t, TintTicks> s_tint_ticks;  // by corner array
struct Word { uint32_t addr, v; };
std::pair<size_t, size_t> s_fx_words{0, 0};  // PrepareInBetween: the particles' words in s_words
std::vector<Word> s_fx_mid;  // guided: the particles' halfway values (their words as they are halfway)
std::pair<size_t, size_t> s_fx_worlds{0, 0};  // PrepareInBetween: the emitters' matrices in s_worlds
struct FxMtx { uint32_t addr; float m[12]; };
std::vector<FxMtx> s_fx_mtx_mid;  // guided: the emitters' halfway matrices (an orb drawn with one: its
                                  // draw's own matrices are made from it, and their halfway values
                                  // didn't reach the renderer - the orb sat at its real place)
std::vector<Word> s_words;  // other words changed for the in-between draw (text, panes), as they were
struct Pos { float x, y; uint64_t tick; };
// queued text by layer and string: each copy's place in queue order (the menus' outlined text is
// a string five times - four a pixel off round the middle one)
// (size: each copy's font size - two halfwords at +0x00 - and its growth at +0x1C, +0x20: a sub-tab's
// label grows as its tab comes up)
struct TextSize { uint32_t font; int32_t gx, gy; };
struct TextGroup { std::vector<std::pair<int32_t, int32_t>> at; std::vector<TextSize> size; uint64_t tick; uint32_t layer; };
std::unordered_map<uint64_t, TextGroup> s_text_prev, s_text_next;
struct SizeMid { int32_t gx, gy; uint64_t tick; };
std::unordered_map<uint32_t, SizeMid> s_text_size_mid;  // guided: a resized string's halfway growth (+0x1C, +0x20), by its string's address
// moved queued text's in-between offset, by its string's address; and what rounding it to the queue's
// whole units left out (AP_TextEntry adds it: a unit is several of the window's pixels)
struct TextMid { float x, y; uint64_t tick; float rx, ry; };
std::unordered_map<uint32_t, TextMid> s_text_mid;
std::unordered_map<uint32_t, Pos> s_size_prev, s_size_next;  // particles' sizes, by address
struct Colors { uint32_t c[4]; uint64_t tick; };
std::unordered_map<uint32_t, Colors> s_color_prev, s_color_next;  // particles' colours, by address
// a particle's +0xDC: age (high half, +2 a tick) and a value fixed for its life (low half). The
// game reuses particle slots, so a slot's last tick may belong to another particle: blending a
// new glow with the one that died there shrank Finn's orb for a frame now and then.
struct PtId { uint32_t v; uint64_t tick; };
std::unordered_map<uint32_t, PtId> s_ptid_prev, s_ptid_next;
std::unordered_map<uint32_t, Pos> s_pane_prev, s_pane_next;  // nameplate items' positions, by item
std::unordered_set<uint32_t> s_pane_draw;  // nameplate items placed in this in-between draw
struct Corr { float m[12]; };
std::unordered_map<uint32_t, Corr> s_corr;  // view matrix copy -> correction to the halfway view
bool s_between = false;  // the in-between draw is running
// where the in-between picture being drawn lies between last tick (0) and this one (1): 0.5 with
// one in-between picture a tick (60 a second), 0.25, 0.5, 0.75 with three (120: ExtraPictures)
float s_alpha = 0.5f;
float Lerp(float a, float b) { return a + s_alpha * (b - a); }
uint32_t s_text[2];      // the text queue's counts before it
uint32_t s_overlays = 0; // the overlay queue's count before it

bool Log() { static const bool on = std::getenv("NWII_GAMEINTERP_LOG") != nullptr; return on; }

void ReadM(CPUContext &ctx, uint32_t a, float *m, int n = 16) {
  for (int i = 0; i < n; ++i) m[i] = ctx.mmu.read_f32(a + 4 * i);
}
void WriteM(CPUContext &ctx, uint32_t a, const float *m, int n = 16) {
  for (int i = 0; i < n; ++i) ctx.mmu.write_f32(a + 4 * i, m[i]);
}

// 3x4 row-major [R | t]
bool Rigid(const float *m) {
  for (int r = 0; r < 3; ++r)
    for (int s = r; s < 3; ++s) {
      const float d = m[4 * r] * m[4 * s] + m[4 * r + 1] * m[4 * s + 1] + m[4 * r + 2] * m[4 * s + 2];
      if (std::fabs(d - (r == s ? 1.f : 0.f)) > 0.02f) return false;
    }
  return true;
}
void ToQuat(const float *m, double *q) {  // q = w, x, y, z
  const double m00 = m[0], m11 = m[5], m22 = m[10], tr = m00 + m11 + m22;
  if (tr > 0) {
    const double s = std::sqrt(tr + 1.0) * 2;
    q[0] = 0.25 * s, q[1] = (m[9] - m[6]) / s, q[2] = (m[2] - m[8]) / s, q[3] = (m[4] - m[1]) / s;
  } else if (m00 > m11 && m00 > m22) {
    const double s = std::sqrt(1.0 + m00 - m11 - m22) * 2;
    q[0] = (m[9] - m[6]) / s, q[1] = 0.25 * s, q[2] = (m[1] + m[4]) / s, q[3] = (m[2] + m[8]) / s;
  } else if (m11 > m22) {
    const double s = std::sqrt(1.0 + m11 - m00 - m22) * 2;
    q[0] = (m[2] - m[8]) / s, q[1] = (m[1] + m[4]) / s, q[2] = 0.25 * s, q[3] = (m[6] + m[9]) / s;
  } else {
    const double s = std::sqrt(1.0 + m22 - m00 - m11) * 2;
    q[0] = (m[4] - m[1]) / s, q[1] = (m[2] + m[8]) / s, q[2] = (m[6] + m[9]) / s, q[3] = 0.25 * s;
  }
}
void FromQuat(const double *q, float *m) {
  const double w = q[0], x = q[1], y = q[2], z = q[3];
  m[0] = 1 - 2 * (y * y + z * z), m[1] = 2 * (x * y - w * z), m[2] = 2 * (x * z + w * y);
  m[4] = 2 * (x * y + w * z), m[5] = 1 - 2 * (x * x + z * z), m[6] = 2 * (y * z - w * x);
  m[8] = 2 * (x * z - w * y), m[9] = 2 * (y * z + w * x), m[10] = 1 - 2 * (x * x + y * y);
}
// The camera halfway between a and b (view matrices: rotation slerped, the camera's position -
// -R^T t - moved in a straight line). False when they are too far apart to blend (a cut).
bool Blend(const float *a, const float *b, float *out) {
  if (!Rigid(a) || !Rigid(b)) {
    for (int i = 0; i < 12; ++i) out[i] = Lerp(a[i], b[i]);
    return true;
  }
  double qa[4], qb[4];
  ToQuat(a, qa), ToQuat(b, qb);
  double dot = qa[0] * qb[0] + qa[1] * qb[1] + qa[2] * qb[2] + qa[3] * qb[3];
  if (dot < 0) dot = -dot, qb[0] = -qb[0], qb[1] = -qb[1], qb[2] = -qb[2], qb[3] = -qb[3];
  if (dot < 0.9) return false;  // turned more than ~50 degrees in a tick
  double q[4], n = 0;
  for (int i = 0; i < 4; ++i) q[i] = qa[i] + s_alpha * (qb[i] - qa[i]), n += q[i] * q[i];  // (nlerp: slerp to well under a degree at these angles)
  for (int i = 0; i < 4; ++i) q[i] /= std::sqrt(n);
  float pa[3], pb[3], p[3];
  for (int c = 0; c < 3; ++c) {
    pa[c] = -(a[c] * a[3] + a[4 + c] * a[7] + a[8 + c] * a[11]);
    pb[c] = -(b[c] * b[3] + b[4 + c] * b[7] + b[8 + c] * b[11]);
    p[c] = Lerp(pa[c], pb[c]);
  }
  const float dx = pa[0] - pb[0], dy = pa[1] - pb[1], dz = pa[2] - pb[2];
  static const float cut = [] { const char *v = std::getenv("NWII_GAMEINTERP_CUT"); return v ? (float)std::atof(v) : 500.f; }();
  if (dx * dx + dy * dy + dz * dz > cut * cut) return false;
  FromQuat(q, out);
  for (int r = 0; r < 3; ++r) out[4 * r + 3] = -(out[4 * r] * p[0] + out[4 * r + 1] * p[1] + out[4 * r + 2] * p[2]);
  return true;
}

// A scaled matrix as rotation x per-axis scale (columns of the 3x3 part scaled): false when it
// is sheared, mirrored or flat, which have no such split.
bool SplitScale(const float *m, float *rot, float *sc) {
  for (int c = 0; c < 3; ++c) {
    sc[c] = std::sqrt(m[c] * m[c] + m[4 + c] * m[4 + c] + m[8 + c] * m[8 + c]);
    if (!(sc[c] > 1e-6f)) return false;
    for (int r = 0; r < 3; ++r) rot[4 * r + c] = m[4 * r + c] / sc[c];
  }
  for (int r = 0; r < 3; ++r) rot[4 * r + 3] = m[4 * r + 3];
  const float det = rot[0] * (rot[5] * rot[10] - rot[6] * rot[9]) - rot[1] * (rot[4] * rot[10] - rot[6] * rot[8]) +
                    rot[2] * (rot[4] * rot[9] - rot[5] * rot[8]);
  return det > 0 && Rigid(rot);
}

// An object's world matrix halfway between a and b: rotation slerped, translation lerped and (for
// scaled ones: effects, scaled nodes) the scale of each axis lerped. Lerping every element of
// two turned matrices shrank them - Finn's orb, whose emitter is scaled, came out smaller in
// the in-between picture when he turned sharply. Every element is lerped only for matrices that
// have no rotation/scale split (sheared). False for a jump (a cut).
bool BlendWorld(const float *a, const float *b, float *out, float limit = 0) {
  static const float cut_env = [] { const char *v = std::getenv("NWII_GAMEINTERP_CUT"); return v ? (float)std::atof(v) : 500.f; }();
  const float cut = limit > 0 ? limit : cut_env;
  const float dx = a[3] - b[3], dy = a[7] - b[7], dz = a[11] - b[11];
  if (dx * dx + dy * dy + dz * dz > cut * cut) return false;
  if (!Rigid(a) || !Rigid(b)) {
    float ra[12], rb[12], sa[3], sb[3];
    if (!SplitScale(a, ra, sa) || !SplitScale(b, rb, sb)) {
      for (int i = 0; i < 12; ++i) out[i] = Lerp(a[i], b[i]);
      return true;
    }
    if (!BlendWorld(ra, rb, out, limit)) return false;  // (turned too far: a jump, as unscaled)
    for (int c = 0; c < 3; ++c)
      for (int r = 0; r < 3; ++r) out[4 * r + c] *= Lerp(sa[c], sb[c]);
    return true;
  }
  double qa[4], qb[4];
  ToQuat(a, qa), ToQuat(b, qb);
  double dot = qa[0] * qb[0] + qa[1] * qb[1] + qa[2] * qb[2] + qa[3] * qb[3];
  if (dot < 0) dot = -dot, qb[0] = -qb[0], qb[1] = -qb[1], qb[2] = -qb[2], qb[3] = -qb[3];
  if (dot < 0.7) return false;  // turned more than ~90 degrees in a tick
  double q[4], n = 0;
  for (int i = 0; i < 4; ++i) q[i] = qa[i] + s_alpha * (qb[i] - qa[i]), n += q[i] * q[i];
  for (int i = 0; i < 4; ++i) q[i] /= std::sqrt(n);
  FromQuat(q, out);
  for (int r = 0; r < 3; ++r) out[4 * r + 3] = Lerp(a[4 * r + 3], b[4 * r + 3]);
  return true;
}

// calls fn(node) for each node of a render list and of the lists inside it (type 9)
template <class F> void ForNodes(CPUContext &ctx, uint32_t list, F &&fn, int depth = 0) {
  if (!list || depth > 8) return;
  const uint32_t root = ctx.mmu.read32(list + kListRoot);
  uint32_t n = ctx.mmu.read32((root ? root : list) + kListFirst);
  for (int guard = 0; n && guard < 100000; ++guard, n = ctx.mmu.read32(n + kNodeNext)) {
    fn(n);
    if (ctx.mmu.read32(n + kNodeType) == 9 && ctx.mmu.read32(n + kNodeData))
      ForNodes(ctx, ctx.mmu.read32(ctx.mmu.read32(n + kNodeData)), fn, depth + 1);
  }
}
// a render list's matrices for one engine slot (type 0, a 0x40-byte copy; slot 4 the view,
// slot 0 an object's world matrix: 0x80302688), in order
std::vector<uint32_t> ViewNodes(CPUContext &ctx, uint32_t list, uint32_t slot = kViewSlot) {
  std::vector<uint32_t> out;
  ForNodes(ctx, list, [&](uint32_t n) {
    if (ctx.mmu.read32(n + kNodeType) == 0 && ctx.mmu.read32(n + kNodeSlot) == slot &&
        ctx.mmu.read32(n + kNodeSize) == 0x40 && ctx.mmu.read32(n + kNodeData))
      out.push_back(n);
  });
  return out;
}

// a render list's placements for one engine slot (0 or 3), each with the model it places: the
// first model node after it (type 10: the instance; 2/3/7/8: the display-list model) before the
// next placement - 0 if none. The model's address is the same from tick to tick.
std::vector<std::pair<uint32_t, uint32_t>> Placements(CPUContext &ctx, uint32_t list, uint32_t slot) {
  std::vector<std::pair<uint32_t, uint32_t>> out;
  bool open = false;
  ForNodes(ctx, list, [&](uint32_t n) {
    const uint32_t t = ctx.mmu.read32(n + kNodeType), d = ctx.mmu.read32(n + kNodeData);
    if (t == 0 && ctx.mmu.read32(n + kNodeSize) == 0x40 && d) {
      const uint32_t sl = ctx.mmu.read32(n + kNodeSlot);
      if (sl == slot) out.push_back({n, 0}), open = true;
      else if (sl == 0 || sl == 3) open = false;
    } else if (open && d && (t == 10 || t == 2 || t == 3 || t == 7 || t == 8)) {
      out.back().second = ctx.mmu.read32(d);
      open = false;
    }
  });
  return out;
}

// A CPU-skinned shape (+0x2E set): two vertex buffers, the one drawn (+0x30 parity) holds this
// tick's pose and the other last tick's; for the in-between draw its positions and normals go
// halfway (restored after). Shapes of instances (type 10) and display-list models (types 2/3/7/8:
// the shadow scenes draw characters' silhouettes this way).
void BlendShape(CPUContext &ctx, uint32_t mo) {
  if (!ctx.mmu.read16(mo + kShapeDouble)) return;
  const uint32_t par = ctx.mmu.read16(mo + kShapeParity) & 1, tab = ctx.mmu.read32(mo + kShapeBuffers);
  const uint32_t attrs = ctx.mmu.read32(mo + kShapeAttrs), na = std::min<uint32_t>(ctx.mmu.read32(mo + kShapeAttrBytes) >> 1, 16);
  const uint32_t cur_d = ctx.mmu.read32(tab + 8 * par + 4), old_d = ctx.mmu.read32(tab + 8 * (par ^ 1) + 4);
  if (!tab || !attrs || !cur_d || !old_d) return;
  for (uint32_t k = 0; k < na; ++k) {
    const uint16_t at = ctx.mmu.read16(attrs + 2 * k);
    if (at != 0x100 && at != 0x200) continue;  // positions, normals
    const uint32_t now = ctx.mmu.read32(cur_d + k * kDescStride), was = ctx.mmu.read32(old_d + k * kDescStride);
    if (!now || !was || !s_skin_seen.insert(now).second) continue;
    // the array's length in bytes: descriptor + 0x10, the same in both buffers (arrays may be kept
    // back to back - [pos][nrm], or [pos][nrm][tex] when the texture coordinates are posed too, as on
    // the player's flowery shirt - or apart: an older reading of the length from that layout missed
    // the shirt and characters whose arrays are apart)
    const uint32_t size = ctx.mmu.read32(cur_d + k * kDescStride + kDescBytes), dist = now > was ? now - was : was - now;
    if (!size || size != ctx.mmu.read32(old_d + k * kDescStride + kDescBytes) || size > dist || size > 0x40000 || size % 12) {
      static const bool rlog = std::getenv("NWII_GI_SKINREJECT") != nullptr;  // (skinned shapes not blended)
      if (rlog && s_tick % 30 == 0)
        std::printf("[SKINREJECT] t%llu shape %08x attr %x (%u of %u) now %08x was %08x bytes %u\n", (unsigned long long)s_tick, mo,
                    at, k, na, now, was, size);
      continue;
    }
    Skin sk{now, std::vector<float>(size / 4)};
    static const bool slog = std::getenv("NWII_GI_SKINLOG") != nullptr;  // (reverse-engineering aid)
    if (slog && s_tick % 15 == 0) {
      double d = 0;
      for (uint32_t w = 0; w < size / 4; ++w) d += std::fabs(ctx.mmu.read_f32(was + 4 * w) - ctx.mmu.read_f32(now + 4 * w));
      std::printf("[SKIN] t%llu shape %08x attr %x par %u now %08x was %08x size %u mean|diff| %.4f\n", (unsigned long long)s_tick, mo, at, par,
                  now, was, size, d / (size / 4));
    }
    for (uint32_t w = 0; w < size / 4; ++w) {
      const float a0 = ctx.mmu.read_f32(was + 4 * w), b0 = ctx.mmu.read_f32(now + 4 * w);
      sk.v[w] = b0;
      static const float test = std::getenv("NWII_GI_SKINTEST") ? (float)std::atof(std::getenv("NWII_GI_SKINTEST")) : 0.f;
      const float mid = std::isfinite(a0) && std::isfinite(b0) ? Lerp(a0, b0) : b0;
      ctx.mmu.write_f32(now + 4 * w, test != 0.f && at == 0x100 ? mid * test : mid);  // (test: scaled, to see the path)
    }
    // (guided: the halfway vertices go to the renderer as their own copy, for the in-between
    // picture only; the array itself is put back right after)
    if (GuidedGame()) nwii::runtime::GX_MidSnapshot(now, size);
    else nwii::runtime::GX_FlushSnapshot(now, size, false);
    s_skins.push_back(std::move(sk));
  }
}

// A sprite (a type 7 model with one interleaved corner array: x, y, z, RGBA, u, v): the menus' dimming
// behind a pop-up is one, its opacity in its corners' colours, stepped once a tick. In the in-between
// draw the colours go between last tick's and this one's (restored after).
bool SmoothPanes() {
  static const bool on = [] { const char *e = std::getenv("NWII_SMOOTHPANES"); return !e || std::atoi(e) != 0; }();
  return on;
}
void BlendTint(CPUContext &ctx, uint32_t mo) {
  constexpr uint32_t kStride = 0x18, kColour = 0x0C;
  auto ram = [](uint32_t a) { return (a >= 0x80000000u && a < 0x817F0000u) || (a >= 0x90000000u && a < 0x93FF0000u); };
  if (ctx.mmu.read16(mo + 0x2C) != 0x0D03 || ctx.mmu.read32(mo + kShapeAttrs)) return;
  const uint32_t tab = ctx.mmu.read32(mo + kShapeBuffers), d = ram(tab) ? ctx.mmu.read32(tab + 4) : 0;
  if (!ram(d) || ctx.mmu.read32(d + kDescBytes) != kStride) return;
  const uint32_t at = ctx.mmu.read32(d), n = ctx.mmu.read16(d + 0x0C);
  if (!ram(at) || !n || n > 64) return;
  if (s_tint_ticks.size() > 4096) s_tint_ticks.clear();
  TintTicks &t = s_tint_ticks[at];
  if (t.tick != s_tick) {  // (the tick's first in-between draw; the colours are put back after each)
    t.was.swap(t.now), t.was_tick = t.tick, t.tick = s_tick;
    t.now.resize(n);
    for (uint32_t k = 0; k < n; ++k) t.now[k] = ctx.mmu.read32(at + k * kStride + kColour);
  } else if (!s_skin_seen.insert(at).second) return;  // (drawn twice)
  s_skin_seen.insert(at);
  if (t.was_tick + 1 != s_tick || t.was.size() != n || t.now.size() != n || t.was == t.now) return;
  for (uint32_t k = 0; k < n; ++k) {
    uint32_t a = t.was[k], b = t.now[k], v = 0;
    // (nothing to see at one end: its colour doesn't count - unseen white to faint black isn't grey)
    if (!(a & 0xFF)) a = b & ~0xFFu;
    else if (!(b & 0xFF)) b = a & ~0xFFu;
    for (int sh = 0; sh < 32; sh += 8) v |= (uint32_t)std::lround(Lerp((float)(a >> sh & 0xFF), (float)(b >> sh & 0xFF))) << sh;
    ctx.mmu.write32(at + k * kStride + kColour, v);
  }
  nwii::runtime::GX_FlushSnapshot(at, n * kStride, false);
  s_tints.push_back({at, t.now});
}

// NWII_GI_HIDESCENES=a,b,...: those scenes are not drawn at all (a diagnosis aid: what a scene draws)
void HideScenes(CPUContext &ctx) {
  static const std::vector<int> hide = [] {
    std::vector<int> v;
    if (const char *e = std::getenv("NWII_GI_HIDESCENES"))
      for (const char *p = e; *p;) {
        char *end;
        v.push_back((int)std::strtol(p, &end, 10));
        p = *end ? end + 1 : end;
      }
    return v;
  }();
  for (const int i : hide)
    if (const uint32_t scene = ctx.mmu.read32(kMain + 4 * i)) ctx.mmu.write32(scene + 4, 0);
}

// For the in-between draw: keep each scene's draw slot and its models' parity, and work out
// each view's correction to the halfway camera
void PrepareInBetween(CPUContext &ctx) {
  int views = 0, cuts = 0, worlds = 0, placed = 0, effects = 0, particles = 0, emitters = 0;
  s_world_seen.clear();
  s_skin_seen.clear();
  s_world_next.clear();
  for (int i = 0; i < kScenes; ++i) {
    const uint32_t scene = ctx.mmu.read32(kMain + 4 * i);
    if (!scene) continue;
    const uint32_t cur = ctx.mmu.read32(scene + 4), prev = ctx.mmu.read32(scene);
    s_slots.push_back({scene, cur});
    ForNodes(ctx, cur, [&](uint32_t n) {
      const uint32_t t = ctx.mmu.read32(n + kNodeType), d = ctx.mmu.read32(n + kNodeData);
      if ((t == 2 || t == 3 || t == 7 || t == 8) && d && ctx.mmu.read32(d)) {
        const uint32_t model = ctx.mmu.read32(d);
        s_parity.push_back({model, ctx.mmu.read16(model + kModelParity)});
        BlendShape(ctx, model);
        if (t == 7 && !GuidedGame() && SmoothPanes()) BlendTint(ctx, model);
      }
    });
    // models (type 10: an instance, drawn mesh by mesh with its node's world matrix x the view):
    // each node's world matrix halfway from last tick's
    ForNodes(ctx, cur, [&](uint32_t n) {
      const uint32_t d = ctx.mmu.read32(n + kNodeData);
      if (ctx.mmu.read32(n + kNodeType) != 10 || !d) return;
      const uint32_t inst = ctx.mmu.read32(d);
      const uint32_t nodes = inst ? ctx.mmu.read32(inst + kInstNodes) : 0, res = inst ? ctx.mmu.read32(inst + kInstRes) : 0;
      if (!nodes || !res) return;
      const uint32_t meshes = std::min<uint32_t>(ctx.mmu.read32(res + kResMeshCount), 4096), list = ctx.mmu.read32(res + kResMeshes);
      // the nodes a mesh is drawn with: its own, or for a material with +0x44 and +0x78 set the
      // node the material names at +0x74 (skinned characters: the node that places them in the
      // world - missed, the character stood at this tick's place under the halfway camera)
      static std::vector<uint32_t> used;  // (kept: one allocation, not one a model a tick)
      used.clear();
      const uint32_t mats = ctx.mmu.read32(res + kResMaterials);
      for (uint32_t m = 0; m < meshes; ++m) {
        const uint32_t node = ctx.mmu.read16(list + 8 * m), mat = mats + ctx.mmu.read16(list + 8 * m + 2) * kMatStride;
        used.push_back(node);
        if (mats && ctx.mmu.read32(mat + 0x44) && ctx.mmu.read32(mat + 0x78)) used.push_back(ctx.mmu.read32(mat + 0x74));
      }
      std::sort(used.begin(), used.end());
      used.erase(std::unique(used.begin(), used.end()), used.end());
      for (const uint32_t node : used) {
        if (node > 4096) continue;
        const uint32_t at = nodes + node * kNodeStride + kNodeWorld;
        if (!s_world_seen.insert(at).second) continue;
        float now[12], mid[12];
        ReadM(ctx, at, now, 12);
        auto p = s_world_prev.find(at);
        const bool blend = p != s_world_prev.end() && p->second.tick + 1 == s_tick && BlendWorld(p->second.m, now, mid);
        WorldPrev &np = s_world_next[at];
        std::copy(now, now + 12, np.m), np.tick = s_tick;
        if (!blend || std::equal(mid, mid + 12, now)) continue;
        Mat was{at, {}};
        std::copy(now, now + 12, was.m);
        s_worlds.push_back(was);
        WriteM(ctx, at, mid, 12);
        ++worlds;
      }
      // CPU-skinned shapes (BlendShape)
      for (uint32_t m = 0; m < meshes; ++m) {
        const uint32_t node = ctx.mmu.read16(list + 8 * m), shp = ctx.mmu.read16(list + 8 * m + 4);
        const uint32_t shapes = ctx.mmu.read32(nodes + node * kNodeStride + kNodeShapes);
        if (shapes) BlendShape(ctx, shapes + shp * kShapeStride);
      }
    });
    if (!cur || !prev) continue;
    // objects placed with a world matrix (slot 3 sets the engine's current matrix, which the model
    // renderer multiplies each node by: characters, animals - their nodes are local): each is
    // paired with last tick's placement of the same model (its address follows the placement in
    // the list), else with the nearest unkeyed one within 50 units, and set halfway in this tick's
    // copy. Pairing by list order failed whenever an object came into or left view (the whole
    // scene hopped for a tick); by nearest position alone, small models side by side (her hat and
    // her hair ornament) could swap.
    // NWII_GI_SHADOWLOG=<tick>, or r<n>: the first tick once the controller has been read n times
    // (a replayed route's moment, as NWII_SHOTREADS)
    static const char *shlog_e = std::getenv("NWII_GI_SHADOWLOG");
    static const bool shlog_reads = shlog_e && shlog_e[0] == 'r';
    static const long shlog = shlog_e ? std::atol(shlog_e + (shlog_reads ? 1 : 0)) : -1;
    static uint64_t shlog_tick = ~0ull;
    if (shlog_reads && shlog_tick == ~0ull && i == 0 && nwii_input_reads() >= (uint64_t)shlog) shlog_tick = s_tick;
    if (shlog_reads ? s_tick == shlog_tick : (long)s_tick == shlog) {  // (diagnosis: what each scene places and draws)
      static const bool nodes_too = std::getenv("NWII_GI_SHADOWLOG_NODES") != nullptr;  // every node, in order
      if (nodes_too)
        ForNodes(ctx, cur, [&](uint32_t n) {
          const uint32_t t = ctx.mmu.read32(n + kNodeType), d = ctx.mmu.read32(n + kNodeData);
          std::printf("[SHNODE] scene %d node %08x type %u slot %u size %x data %08x first %08x\n", i, n, t, ctx.mmu.read32(n + kNodeSlot),
                      ctx.mmu.read32(n + kNodeSize), d, d ? ctx.mmu.read32(d) : 0);
          if ((t == 2 || t == 3 || t == 7 || t == 8) && d && ctx.mmu.read32(d)) {
            const uint32_t mo = ctx.mmu.read32(d);
            std::printf("[SHMODEL] %08x:", mo);
            for (int w = 0; w < 48; ++w) std::printf(" %08x", ctx.mmu.read32(mo + 4 * w));
            std::printf("\n");
          }
        });
      for (const uint32_t slot : {0u, 3u}) {
        const auto a0 = Placements(ctx, prev, slot), b0 = Placements(ctx, cur, slot);
        for (const auto &pl : b0) {
          float m[12];
          ReadM(ctx, ctx.mmu.read32(pl.first + kNodeData), m, 12);
          bool had = false;
          float pm[12] = {};
          for (const auto &q : a0) if (q.second == pl.second && pl.second) { had = true; ReadM(ctx, ctx.mmu.read32(q.first + kNodeData), pm, 12); }
          std::printf("[SHLOG] scene %d slot %u model %08x double=%u t(%.2f %.2f %.2f) last tick %s t(%.2f %.2f %.2f)\n", i, slot, pl.second,
                      pl.second ? ctx.mmu.read16(pl.second + kShapeDouble) : 0, m[3], m[7], m[11], had ? "found" : "MISSING", pm[3], pm[7], pm[11]);
        }
      }
    }
    for (const uint32_t slot : {0u, 3u}) {
      const auto a0 = Placements(ctx, prev, slot), b0 = Placements(ctx, cur, slot);
      std::vector<std::array<float, 12>> was_m(a0.size());
      // (a model placed several times - the quick tool ring's slot frames are one sprite drawn at
      // each slot - pairs with the nearest of last tick's placements of it: keeping only one of them
      // paired the first frame with another slot's and left the rest unsmoothed. The closest pairs
      // are made first: in list order, a slot coming in at the ring's end took its neighbour's
      // place, that one the next's..., and for a tick every frame slid back a slot under its icon)
      std::unordered_map<uint32_t, std::vector<size_t>> by_model;
      for (size_t j = 0; j < a0.size(); ++j) {
        ReadM(ctx, ctx.mmu.read32(a0[j].first + kNodeData), was_m[j].data(), 12);
        if (a0[j].second) by_model[a0[j].second].push_back(j);
      }
      std::vector<bool> taken(a0.size(), false);
      struct Near { float d; uint32_t k, j; };
      static std::vector<Near> near;
      static std::vector<size_t> pair;  // (each of b0's: its place in a0, or a0.size())
      near.clear(), pair.assign(b0.size(), a0.size());
      for (size_t k = 0; k < b0.size(); ++k) {
        if (!b0[k].second) continue;
        auto it = by_model.find(b0[k].second);
        if (it == by_model.end() || it->second.size() < 2) continue;
        float now[12];
        ReadM(ctx, ctx.mmu.read32(b0[k].first + kNodeData), now, 12);
        for (const size_t j : it->second) {
          const float dx = was_m[j][3] - now[3], dy = was_m[j][7] - now[7], dz = was_m[j][11] - now[11];
          const float d = dx * dx + dy * dy + dz * dz;
          if (d < 50.f * 50.f) near.push_back({d, (uint32_t)k, (uint32_t)j});
        }
      }
      std::sort(near.begin(), near.end(), [](const Near &x, const Near &y) { return x.d != y.d ? x.d < y.d : x.k != y.k ? x.k < y.k : x.j < y.j; });
      for (const Near &c : near)
        if (pair[c.k] == a0.size() && !taken[c.j]) pair[c.k] = c.j, taken[c.j] = true;
      for (size_t k = 0; k < b0.size(); ++k) {
        const uint32_t at = ctx.mmu.read32(b0[k].first + kNodeData);
        float now[12], mid[12];
        ReadM(ctx, at, now, 12);
        size_t best = pair[k];
        if (best != a0.size()) {
        } else if (b0[k].second) {
          auto it = by_model.find(b0[k].second);
          if (it != by_model.end() && it->second.size() == 1 && !taken[it->second[0]]) best = it->second[0];
        } else {
          float bd = 50.f * 50.f;
          for (size_t j = 0; j < a0.size(); ++j) {
            if (taken[j] || a0[j].second) continue;
            const float dx = was_m[j][3] - now[3], dy = was_m[j][7] - now[7], dz = was_m[j][11] - now[11];
            const float d = dx * dx + dy * dy + dz * dz;
            if (d < bd) bd = d, best = j;
          }
        }
        if (best == a0.size()) continue;  // (new this tick: as it is)
        taken[best] = true;
        const float *from = was_m[best].data();
        if (std::equal(from, from + 12, now) || !BlendWorld(from, now, mid, 50.f)) continue;
        Mat was{at, {}};
        std::copy(now, now + 12, was.m);
        s_worlds.push_back(was);
        WriteM(ctx, at, mid, 12);
        ++placed;
      }
    }
    // The shadow pass keeps this tick's view: scene 6 (drawn first, then copied into a texture -
    // 0x8024C71C) renders the shadow casters from a light camera that follows the player, and the
    // floor projects that texture with this tick's light matrix, so a halfway light camera put the
    // silhouette half a step off (most at her head). Its casters are still placed and posed
    // halfway. Likewise scenes drawn with an orthographic projection (slot 2: into textures).
    // (Measured: the shadow's position against her body went from ~5 px back and forth each
    // picture to ~1 px.) NWII_GI_NOCORRSCENES=a,b,... leaves other scenes out too (experiments).
    if (i == kShadowScene || !ViewNodes(ctx, cur, 2).empty()) continue;
    static const std::string skip = std::getenv("NWII_GI_NOCORRSCENES") ? std::string(",") + std::getenv("NWII_GI_NOCORRSCENES") + "," : "";
    if (!skip.empty() && skip.find("," + std::to_string(i) + ",") != std::string::npos) continue;  // (experiment)
    const auto a = ViewNodes(ctx, prev), b = ViewNodes(ctx, cur);
    if (Log() && s_tick % 30 == 0)
      std::printf("[GAMEINTERP] scene %d: views %zu last tick, %zu now%s\n", i, a.size(), b.size(),
                  b.empty() ? "" : "");
    if (a.size() != b.size()) continue;
    for (size_t k = 0; k < b.size(); ++k) {
      float from[16], to[16], mid[12], c[12];
      ReadM(ctx, ctx.mmu.read32(a[k] + kNodeData), from), ReadM(ctx, ctx.mmu.read32(b[k] + kNodeData), to);
      if (!Blend(from, to, mid) || !Rigid(to)) { ++cuts; continue; }
      // c = mid * to^-1 (to rigid: inverse [R^T | -R^T t])
      for (int r = 0; r < 3; ++r) {
        for (int col = 0; col < 3; ++col)
          c[4 * r + col] = mid[4 * r] * to[4 * col] + mid[4 * r + 1] * to[4 * col + 1] + mid[4 * r + 2] * to[4 * col + 2];
        c[4 * r + 3] = mid[4 * r + 3] - (c[4 * r] * to[3] + c[4 * r + 1] * to[7] + c[4 * r + 2] * to[11]);
      }
      if (Log() && s_tick % 60 == 0 && i == 0 && k == 0) {
        std::printf("[GAMEINTERP] view:");
        for (int q = 0; q < 16; ++q) std::printf(" %.3f", to[q]);
        std::printf("\n[GAMEINTERP] corr:");
        for (int q = 0; q < 12; ++q) std::printf(" %.3f", c[q]);
        std::printf("\n");
      }
      Corr &cc = s_corr[ctx.mmu.read32(b[k] + kNodeData)];
      std::copy(c, c + 12, cc.m);
      ++views;
    }
  }
  // Effect objects (the list at 0x804EE000, drawn by 0x8007896C after scene 4: each object with
  // +0x290 set places its effect with its node's world matrix, object + 4 + 0x58): halfway too
  {
    const uint32_t head = kEffectList;
    uint32_t n = ctx.mmu.read32(head + 4);
    for (int guard = 0; n && n != head && guard < 4096; ++guard, n = ctx.mmu.read32(n + 4)) {
      const uint32_t obj = ctx.mmu.read32(n + 0xC);
      if (!obj || ctx.mmu.read32(obj + 0x290) != 1) continue;
      const uint32_t at = obj + 4 + 0x58;
      if (!s_world_seen.insert(at).second) continue;
      float now[12], mid[12];
      ReadM(ctx, at, now, 12);
      auto p = s_world_prev.find(at);
      const bool blend = p != s_world_prev.end() && p->second.tick + 1 == s_tick && BlendWorld(p->second.m, now, mid, 50.f);
      WorldPrev &np = s_world_next[at];
      std::copy(now, now + 12, np.m), np.tick = s_tick;
      if (!blend || std::equal(mid, mid + 12, now)) continue;
      Mat was{at, {}};
      std::copy(now, now + 12, was.m);
      s_worlds.push_back(was);
      WriteM(ctx, at, mid, 12);
      ++effects;
    }
  }
  const size_t fx_words_from = s_words.size();  // (guided: the particles' halfway values are kept - below)
  const size_t fx_worlds_from = s_worlds.size();  // (...and the emitters' halfway matrices)
  // nw4r::ef effects (Finn's orb and sparkles...): the effect system (0x8068B334: per group
  // +0xC018 + g*0x1C, its live effects) -> effect: emitters (list at +0x24) -> emitter: particle
  // managers (+0xC0) -> manager: particles (+0x38). A particle keeps its position (+0xAC) and last
  // tick's (+0xB8): halfway for the in-between draw (lists are nw4r::ut::List: head, tail, count,
  // link offset; next object at object + offset + 4)
  {
    auto each = [&](uint32_t list, auto &&fn) {
      uint32_t o = ctx.mmu.read32(list);
      const uint32_t off = ctx.mmu.read16(list + 0xA);
      if (off > 0x400) return;
      for (int g = 0; o && g < 4096; ++g, o = ctx.mmu.read32(o + off + 4)) fn(o);
    };
    // a matrix with no previous copy of its own: last tick's kept by address (as for model nodes)
    auto blend_mtx = [&](uint32_t at) {
      if (!s_world_seen.insert(at).second) return;
      float now[12], mid[12];
      ReadM(ctx, at, now, 12);
      auto p = s_world_prev.find(at);
      const bool blend = p != s_world_prev.end() && p->second.tick + 1 == s_tick && BlendWorld(p->second.m, now, mid, 50.f);
      WorldPrev &np = s_world_next[at];
      std::copy(now, now + 12, np.m), np.tick = s_tick;
      if (!blend || std::equal(mid, mid + 12, now)) return;
      Mat was{at, {}};
      std::copy(now, now + 12, was.m);
      s_worlds.push_back(was);
      WriteM(ctx, at, mid, 12);
      ++emitters;
    };
    static const bool noeffects = std::getenv("NWII_GI_NOEFFECTS") != nullptr;  // (A/B)
    const uint32_t groups = noeffects ? 0 : ctx.mmu.read32(kEffectSystem + 0xC018);
    for (int gi = 0; gi < kEffectGroups && groups; ++gi)
      each(groups + gi * 0x1C, [&](uint32_t eff) {
        each(eff + 0x24, [&](uint32_t em) {
          // the emitter's global matrix (+0x124) and each particle manager's copy (+0x8C: the
          // particles that follow the emitter - Finn's orb - are drawn with it), halfway
          // the emitter's shift for the in-between picture (halfway position - this tick's)
          float em_now[3], em_shift[3];
          for (int c = 0; c < 3; ++c) em_now[c] = ctx.mmu.read_f32(em + 0x124 + 16 * c + 12);
          blend_mtx(em + 0x124);
          for (int c = 0; c < 3; ++c) em_shift[c] = ctx.mmu.read_f32(em + 0x124 + 16 * c + 12) - em_now[c];
          each(em + 0xC0, [&](uint32_t pm) {
            blend_mtx(pm + 0x8C);
            each(pm + 0x38, [&](uint32_t pt) {
              // the same particle as last tick's in this slot? (else nothing of it is blended)
              const uint32_t id = ctx.mmu.read32(pt + 0xDC);
              const auto pi = s_ptid_prev.find(pt);
              const bool same = pi != s_ptid_prev.end() && pi->second.tick + 1 == s_tick &&
                                (pi->second.v & 0xFFFF) == (id & 0xFFFF) && (id >> 16) > (pi->second.v >> 16);
              s_ptid_next[pt] = {id, s_tick};
              // its size (+0x38, +0x3C: sparkles pulse) halfway from last tick's, kept by address
              {
                const float sx = ctx.mmu.read_f32(pt + 0x38), sy = ctx.mmu.read_f32(pt + 0x3C);
                auto ps = s_size_prev.find(pt);
                if (same && ps != s_size_prev.end() && ps->second.tick + 1 == s_tick && std::isfinite(sx + sy) &&
                    (ps->second.x != sx || ps->second.y != sy)) {
                  s_words.push_back({pt + 0x38, ctx.mmu.read32(pt + 0x38)}), s_words.push_back({pt + 0x3C, ctx.mmu.read32(pt + 0x3C)});
                  ctx.mmu.write_f32(pt + 0x38, Lerp(ps->second.x, sx)), ctx.mmu.write_f32(pt + 0x3C, Lerp(ps->second.y, sy));
                }
                s_size_next[pt] = {sx, sy, s_tick};
              }
              // its colours (+0x20..+0x2C, RGBA: sparkles fade) halfway per channel from last tick's
              {
                Colors now{{}, s_tick};
                for (int k = 0; k < 4; ++k) now.c[k] = ctx.mmu.read32(pt + 0x20 + 4 * k);
                auto pc = s_color_prev.find(pt);
                if (same && pc != s_color_prev.end() && pc->second.tick + 1 == s_tick)
                  for (int k = 0; k < 4; ++k) {
                    const uint32_t a0 = pc->second.c[k], b0 = now.c[k];
                    if (a0 == b0) continue;
                    uint32_t mid = 0;
                    for (int sh = 0; sh < 32; sh += 8)
                      mid |= (uint32_t)std::clamp((int)std::lround(Lerp((float)((a0 >> sh) & 0xFF), (float)((b0 >> sh) & 0xFF))), 0, 255) << sh;
                    s_words.push_back({pt + 0x20 + 4 * k, b0});
                    ctx.mmu.write32(pt + 0x20 + 4 * k, mid);
                  }
                s_color_next[pt] = now;
              }
              if (!same) {
                // A particle born this tick has no last position of its own (the slot's may be
                // another particle's). One born in the world near the emitter (glows around
                // Finn's orb) moves with the emitter's in-between shift: drawn where it is, it
                // sat half a tick away from the orb's core (drawn with the emitter, halfway), so
                // the glows parted and the orb looked smaller for a picture when he flew fast.
                // Ones kept relative to the emitter (near the origin: the core) need nothing.
                float now[3], d2e = 0, d2o = 0;
                for (int c = 0; c < 3; ++c) {
                  now[c] = ctx.mmu.read_f32(pt + 0xAC + 4 * c);
                  d2e += (now[c] - em_now[c]) * (now[c] - em_now[c]), d2o += now[c] * now[c];
                }
                if (!std::isfinite(d2e + d2o) || d2e >= d2o || em_shift[0] == 0 && em_shift[1] == 0 && em_shift[2] == 0) return;
                for (int c = 0; c < 3; ++c) {
                  s_words.push_back({pt + 0xAC + 4 * c, ctx.mmu.read32(pt + 0xAC + 4 * c)});
                  ctx.mmu.write_f32(pt + 0xAC + 4 * c, now[c] + em_shift[c]);
                }
                return;
              }
              float now[3], was[3];
              for (int c = 0; c < 3; ++c) now[c] = ctx.mmu.read_f32(pt + 0xAC + 4 * c), was[c] = ctx.mmu.read_f32(pt + 0xB8 + 4 * c);
              if (now[0] == was[0] && now[1] == was[1] && now[2] == was[2]) return;
              const float dx = now[0] - was[0], dy = now[1] - was[1], dz = now[2] - was[2];
              if (!std::isfinite(dx + dy + dz) || dx * dx + dy * dy + dz * dz > 50.f * 50.f) return;
              for (int c = 0; c < 3; ++c) {
                s_words.push_back({pt + 0xAC + 4 * c, ctx.mmu.read32(pt + 0xAC + 4 * c)});
                ctx.mmu.write_f32(pt + 0xAC + 4 * c, Lerp(was[c], now[c]));
              }
              ++particles;
            });
          });
        });
      });
  }
  s_fx_words = {fx_words_from, s_words.size()};
  s_fx_worlds = {fx_worlds_from, s_worlds.size()};
  if (Log() && s_tick % 30 == 0)
    std::printf("[GAMEINTERP] tick %llu: %d views corrected, %d cut, %zu models, %d node matrices blended\n",
                (unsigned long long)s_tick, views, cuts, s_parity.size(), worlds);
  if (Log() && s_tick % 30 == 0)
    std::printf("[GAMEINTERP]   %zu skinned arrays blended, %d object placements, %d effects, %d particles, %d emitter matrices\n",
                s_skins.size(), placed, effects, particles, emitters);
}

// Queued text (nameplate names follow their owners): each entry halfway from where the same
// string in the same layer was last tick, unless it jumped. A string queued more than once (the
// menus' outlines: five copies) moves only when it was queued as many times last tick and every
// copy moved by the same amount - the copies are paired in queue order. The clock and the date
// are a string per character: the clock's new "1" (7:00 -> 7:10) was taken for the "1" of "Day 11"
// below it and drawn half way between them for a picture; their counts or moves differ, so they stay.
void BlendText(CPUContext &ctx) {
  s_text_next.clear();
  s_text_mid.clear();
  s_text_size_mid.clear();
  const uint32_t n = std::min<uint32_t>(ctx.mmu.read32(kTextCount), 400);
  static std::vector<uint64_t> keys;
  keys.resize(n);
  for (uint32_t k = 0; k < n; ++k) {
    const uint32_t e = kTextQueue + k * kTextStride;
    uint64_t key = 1469598103934665603ull ^ ctx.mmu.read32(e + 0x0C);
    const uint32_t str = kTextStrings + ctx.mmu.read32(e + 0x24) * 2;
    for (int c = 0; c < 48; ++c) {
      const uint16_t ch = ctx.mmu.read16(str + 2 * c);
      if (!ch) break;
      key = (key ^ ch) * 1099511628211ull;
    }
    keys[k] = key;
    TextGroup &g = s_text_next[key];
    g.tick = s_tick, g.layer = ctx.mmu.read32(e + 0x0C);
    g.at.push_back({(int32_t)ctx.mmu.read32(e + 0x14), (int32_t)ctx.mmu.read32(e + 0x18)});
    g.size.push_back({ctx.mmu.read32(e), (int32_t)ctx.mmu.read32(e + 0x1C), (int32_t)ctx.mmu.read32(e + 0x20)});
  }
  // each group's move (or none): the same for all its copies
  // (a string now where another was last tick, in the same layer: a list's rows refilled as it
  // scrolls - the rows stay, their strings move up or down one - not a slide: drawn half way, the
  // names came loose from their rows for a picture)
  auto spot = [](uint32_t layer, int32_t x, int32_t y) {
    return ((uint64_t)layer * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)(uint32_t)x << 32) ^ (uint32_t)y;
  };
  static std::unordered_map<uint64_t, uint64_t> was_at;  // last tick's places: which string
  was_at.clear();
  for (const auto &[key, g] : s_text_prev)
    if (g.tick + 1 == s_tick)
      for (const auto &a : g.at) was_at[spot(g.layer, a.first, a.second)] = key;
  // (a size change: the same for every copy, as a move)
  struct Move { bool ok; int32_t dx, dy; bool sized = false; int32_t dw = 0, dh = 0, dgx = 0, dgy = 0; };
  static std::unordered_map<uint64_t, Move> moves;
  moves.clear();
  for (const auto &[key, g] : s_text_next) {
    Move m{false, 0, 0};
    auto p = s_text_prev.find(key);
    if (p != s_text_prev.end() && p->second.tick + 1 == s_tick && p->second.at.size() == g.at.size()) {
      m.dx = g.at[0].first - p->second.at[0].first, m.dy = g.at[0].second - p->second.at[0].second;
      m.ok = (m.dx != 0 || m.dy != 0) && std::abs(m.dx) <= 64 && std::abs(m.dy) <= 64;
      for (size_t i = 1; i < g.at.size() && m.ok; ++i)
        m.ok = g.at[i].first - p->second.at[i].first == m.dx && g.at[i].second - p->second.at[i].second == m.dy;
      for (size_t i = 0; i < g.at.size() && m.ok; ++i) {
        auto w = was_at.find(spot(g.layer, g.at[i].first, g.at[i].second));
        m.ok = w == was_at.end() || w->second == key;
      }
    }
    if (p != s_text_prev.end() && p->second.tick + 1 == s_tick && p->second.size.size() == g.size.size() && !g.size.empty()) {
      auto d = [](const TextSize &a, const TextSize &b, int32_t *o) {
        o[0] = (int32_t)(a.font >> 16) - (int32_t)(b.font >> 16), o[1] = (int32_t)(a.font & 0xFFFF) - (int32_t)(b.font & 0xFFFF);
        o[2] = a.gx - b.gx, o[3] = a.gy - b.gy;
      };
      int32_t d0[4], di[4];
      d(g.size[0], p->second.size[0], d0);
      m.sized = (d0[0] || d0[1] || d0[2] || d0[3]) && std::abs(d0[0]) <= 64 && std::abs(d0[1]) <= 64 && std::abs(d0[2]) <= 64 && std::abs(d0[3]) <= 64;
      for (size_t i = 1; i < g.size.size() && m.sized; ++i) d(g.size[i], p->second.size[i], di), m.sized = !std::memcmp(d0, di, sizeof d0);
      if (m.sized) m.dw = d0[0], m.dh = d0[1], m.dgx = d0[2], m.dgy = d0[3];
    }
    moves[key] = m;
  }
  static const bool dump = std::getenv("NWII_TEXTDUMP") != nullptr;  // (each string: moved or not)
  for (uint32_t k = 0; k < n; ++k) {
    const uint32_t e = kTextQueue + k * kTextStride;
    const uint32_t str = kTextStrings + ctx.mmu.read32(e + 0x24) * 2;
    const int32_t x = (int32_t)ctx.mmu.read32(e + 0x14), y = (int32_t)ctx.mmu.read32(e + 0x18);
    const Move &m = moves[keys[k]];
    if (dump) {
      char t[13] = {};
      for (int c = 0; c < 12; ++c) {
        const uint16_t ch = ctx.mmu.read16(str + 2 * c);
        if (!ch) break;
        t[c] = ch >= 32 && ch < 127 ? (char)ch : '?';
      }
      std::printf("[TEXT] tick %llu a%.2f %08x '%s' x%zu at %d,%d: %s | %08x %08x %08x %08x %08x %08x %08x\n", (unsigned long long)s_tick, s_alpha,
                  ctx.mmu.read32(e + 0x0C), t, s_text_next[keys[k]].at.size(), x, y, m.ok ? "moved" : "not moved", ctx.mmu.read32(e),
                  ctx.mmu.read32(e + 4), ctx.mmu.read32(e + 8), ctx.mmu.read32(e + 0x10), ctx.mmu.read32(e + 0x1C), ctx.mmu.read32(e + 0x20),
                  ctx.mmu.read32(e + 0x24));
    }
    if (m.sized) {  // (half way between last tick's size and this one's)
      const uint32_t font = ctx.mmu.read32(e);
      const int32_t gx = (int32_t)ctx.mmu.read32(e + 0x1C), gy = (int32_t)ctx.mmu.read32(e + 0x20);
      s_words.push_back({e, font}), s_words.push_back({e + 0x1C, (uint32_t)gx}), s_words.push_back({e + 0x20, (uint32_t)gy});
      auto mid = [&](int32_t v, int32_t dv) { return (int32_t)std::lround(v - dv + s_alpha * dv); };
      const int32_t w = mid((int32_t)(font >> 16), m.dw), h = mid((int32_t)(font & 0xFFFF), m.dh);
      ctx.mmu.write32(e, (uint32_t)std::clamp(w, 1, 0xFFFF) << 16 | (uint32_t)std::clamp(h, 1, 0xFFFF));
      ctx.mmu.write32(e + 0x1C, (uint32_t)mid(gx, m.dgx));
      ctx.mmu.write32(e + 0x20, (uint32_t)mid(gy, m.dgy));
      s_text_size_mid[str] = {mid(gx, m.dgx), mid(gy, m.dgy), s_tick};
    }
    if (!m.ok) continue;
    s_words.push_back({e + 0x14, (uint32_t)x}), s_words.push_back({e + 0x18, (uint32_t)y});
    const float ex = (s_alpha - 1) * m.dx, ey = (s_alpha - 1) * m.dy;
    const int32_t mx = x + (int32_t)std::lround(ex), my = y + (int32_t)std::lround(ey);
    ctx.mmu.write32(e + 0x14, (uint32_t)mx);
    ctx.mmu.write32(e + 0x18, (uint32_t)my);
    s_text_mid[str] = {(float)(mx - x), (float)(my - y), s_tick, ex - (float)(mx - x), ey - (float)(my - y)};
  }
}

// After a tick's last in-between draw: what this tick drew becomes "last tick's" for the next
// (PrepareInBetween and BlendText read last tick's from the *_prev maps and fill *_next, the
// same at each of a tick's in-between draws)
void CommitTick() {
  s_size_prev.swap(s_size_next);
  s_size_next.clear();
  s_color_prev.swap(s_color_next);
  s_color_next.clear();
  s_ptid_prev.swap(s_ptid_next);
  s_ptid_next.clear();
  s_world_prev.swap(s_world_next);
  s_text_prev.swap(s_text_next);
}

// marks the game's draws for the parser's sliding textures (fifo_parser.cpp TexSlide): CP 0xF8 =
// 1 the in-between draw starts, 3 a real one
void MarkDraw(CPUContext &ctx, uint32_t v) {
  ctx.mmu.write8(0xCC008000, 0x08), ctx.mmu.write8(0xCC008000, 0xF8), ctx.mmu.write32(0xCC008000, v);
}

// mid_only: for the renderer's in-between picture alone (guided), not the picture being drawn
void SendCorr(CPUContext &ctx, const float *c, bool mid_only = false) {
  ctx.mmu.write8(0xCC008000, 0x08), ctx.mmu.write8(0xCC008000, 0xF1), ctx.mmu.write32(0xCC008000, c ? (mid_only ? 2 : 1) : 0);
  if (!c) return;
  for (int i = 0; i < 12; ++i) {
    uint32_t bits;
    std::memcpy(&bits, &c[i], 4);
    ctx.mmu.write8(0xCC008000, 0x08), ctx.mmu.write8(0xCC008000, 0xF2), ctx.mmu.write32(0xCC008000, bits);
  }
}

// Guided in-between pictures (nwii_guided_interp). The in-between state is worked out as for the
// game's own in-between draw (PrepareInBetween) and put back at once, leaving what moved known by
// value: each blended matrix (model node, placement, effect) maps from its value this tick to its
// halfway one. The real draw builds its position matrices from those with PSMTXConcat (native,
// ap_psmtx.cpp: a product of matrices that have halfway values gets one too) and copies, and loads
// them with GXLoadPosMtxImm, whose pre-hook (AP_LoadPosMtx) sends a matrix's halfway value to the
// renderer just before the load (CP 0xF3 = its XF address, 0xF4 x 12 floats). The camera's
// correction goes as for the in-between draw, marked for the in-between picture only (CP 0xF1 =
// 2), and CPU-skinned shapes' halfway vertices as their own flushed copies (GX_MidSnapshot).
struct Shadow { float real[12], mid[12]; };
// Nameplates (AP_GameInterpNameplate): a plate's panes are drawn with the matrices the logic left
// in them, the plate's place in each: each gets its halfway value (AP_GameInterpGuidePane)
uint32_t s_text_sent = 0;  // a queued string's offset is in force (AP_TextEntry)
unsigned s_n_loads = 0, s_n_texts = 0, s_n_plates = 0;  // (NWII_GAMEINTERP_LOG: guidance sent)
bool s_guide_draw = false;  // from the tick's preparation until its draw is done
// The halfway values, by the matrix's value this tick, in one flat table: looked up for every
// matrix load and twice for every PSMTXConcat, so the lookup is kept cheap - a hash of the
// translation alone (3 words), then the whole matrix compared. (It was a first look in a table of
// translations, then a std::unordered_map keyed by a hash of all 12 words: most matrices drawn
// have a halfway value, so nearly every lookup also paid the 12-step hash and the map's division,
// ~1% of the Steam Deck's game thread.) The table starts small, to stay in the CPU's cache, and
// doubles when half full.
struct ShadowTable {
  struct Slot { uint64_t k; uint32_t i; };
  std::vector<Slot> t = std::vector<Slot>(1024, Slot{0, 0});
  std::vector<Shadow> items;
  static uint64_t Key(const float *m) {
    uint32_t a, b, c;
    std::memcpy(&a, &m[3], 4), std::memcpy(&b, &m[7], 4), std::memcpy(&c, &m[11], 4);
    const uint64_t h = ((((uint64_t)a * 0x9E3779B97F4A7C15ull) ^ b) * 0xC2B2AE3D27D4EB4Full ^ c) | 1;
    return h ^ (h >> 29);
  }
  size_t size() const { return items.size(); }
  bool empty() const { return items.empty(); }
  void clear() {
    if (!items.empty()) std::fill(t.begin(), t.end(), Slot{0, 0}), items.clear();
  }
  const float *find(const float *m) const {
    const uint64_t k = Key(m) | 1;
    const size_t mask = t.size() - 1;
    for (size_t i = k & mask; t[i].k; i = (i + 1) & mask)
      if (t[i].k == k && !std::memcmp(items[t[i].i].real, m, sizeof items[0].real)) return items[t[i].i].mid;
    return nullptr;
  }
  // replace: a matrix already there takes the new halfway value (else the first one stays)
  void put(const Shadow &sh, bool replace) {
    if ((items.size() + 1) * 2 > t.size()) {
      std::vector<Slot> old(t.size() * 2, Slot{0, 0});
      old.swap(t);
      const size_t mask = t.size() - 1;
      for (const Slot &o : old)
        if (o.k) {
          size_t i = o.k & mask;
          while (t[i].k) i = (i + 1) & mask;
          t[i] = o;
        }
    }
    const uint64_t k = Key(sh.real) | 1;
    const size_t mask = t.size() - 1;
    size_t i = k & mask;
    for (; t[i].k; i = (i + 1) & mask)
      if (t[i].k == k && !std::memcmp(items[t[i].i].real, sh.real, sizeof sh.real)) {
        if (replace) items[t[i].i] = sh;
        return;
      }
    t[i] = Slot{k, (uint32_t)items.size()};
    items.push_back(sh);
  }
};
ShadowTable s_shadow;
void ShadowPut(const Shadow &sh) { s_shadow.put(sh, true); }
const float *FindShadow(const float *m) { return s_shadow.find(m); }
void SendMidMtx(CPUContext &ctx, uint32_t xf_addr, const float *m) {
  ctx.mmu.write8(0xCC008000, 0x08), ctx.mmu.write8(0xCC008000, 0xF3), ctx.mmu.write32(0xCC008000, xf_addr);
  for (int i = 0; i < 12; ++i) {
    uint32_t bits;
    std::memcpy(&bits, &m[i], 4);
    ctx.mmu.write8(0xCC008000, 0x08), ctx.mmu.write8(0xCC008000, 0xF4), ctx.mmu.write32(0xCC008000, bits);
  }
}
void EndGuide() {
  s_guide_draw = nwii::runtime::g_guide_on = false;
  s_shadow.clear();
  s_text_sent = 0;
}
void MainCameraTick(CPUContext &ctx);
// Before the tick's draw: blend as for an in-between draw, keep what moved, put everything back
void PrepareGuided(CPUContext &ctx) {
  EndGuide();
  ++s_tick;
  s_slots.clear(), s_parity.clear(), s_worlds.clear(), s_skins.clear(), s_words.clear(), s_corr.clear();
  MainCameraTick(ctx);
  PrepareInBetween(ctx);
  BlendText(ctx);  // (keeps the queued text's history; nothing of it reaches the picture yet)
  CommitTick();
  // a matrix may have been blended twice (listed twice): its value this tick is the first one kept
  std::unordered_map<uint32_t, size_t> first;
  for (size_t i = 0; i < s_worlds.size(); ++i) first.emplace(s_worlds[i].addr, i);
  s_fx_mid.clear();
  for (size_t i = s_fx_words.first; i < s_fx_words.second && i < s_words.size(); ++i)
    s_fx_mid.push_back({s_words[i].addr, ctx.mmu.read32(s_words[i].addr)});
  // (every blended matrix's halfway value - model nodes, effect objects, emitters: an effect drawn
  // with one makes its own matrices from it on the CPU, which the renderer can't follow)
  s_fx_mtx_mid.clear();
  for (const auto &[addr, i] : first) {
    FxMtx fm{addr, {}};
    ReadM(ctx, addr, fm.m, 12);
    s_fx_mtx_mid.push_back(fm);
  }
  for (const auto &[addr, i] : first) {
    Shadow sh;
    std::copy(s_worlds[i].m, s_worlds[i].m + 12, sh.real);
    ReadM(ctx, addr, sh.mid, 12);
    if (std::memcmp(sh.real, sh.mid, sizeof sh.real)) ShadowPut(sh);
    WriteM(ctx, addr, sh.real, 12);
  }
  for (auto it = s_words.rbegin(); it != s_words.rend(); ++it) ctx.mmu.write32(it->addr, it->v);
  s_pane_prev.swap(s_pane_next);  // (nameplates: filled by the last draw's layouts)
  s_pane_next.clear();
  for (const auto &sk : s_skins)  // (their halfway copies went to the renderer: BlendShape)
    for (size_t w = 0; w < sk.v.size(); ++w) ctx.mmu.write_f32(sk.addr + 4 * (uint32_t)w, sk.v[w]);
  SendCorr(ctx, nullptr);
  s_guide_draw = true;
  nwii::runtime::g_guide_on = !s_shadow.empty();
  if (Log() && s_tick % 30 == 0) {
    std::printf("[GUIDE] t%llu: %zu matrices with halfway values, %zu skinned arrays; last draw: %u loads, %u strings, %u nameplates; %llu late ticks shown at once\n",
                (unsigned long long)s_tick, s_shadow.size(), s_skins.size(), s_n_loads, s_n_texts, s_n_plates, (unsigned long long)s_late_shows);
  }
  s_n_loads = s_n_texts = s_n_plates = 0;
}
// Nameplates. A pet's plate is placed during the logic by 0x8008F174(r3 plate index, r4 the
// pet's position): projected with the main camera (0x8060C80C) to the 640x480 screen, made whole
// pixels, moved off other plates, and stored in the plate's item (0x80500F18 + index * 0xEC +
// 0x28: +0x08 x, +0x0C y in layout units - origin at the centre, y up). The layout loop
// (0x8006CB04) draws items {+0x08 x, +0x0C y, +0x28 layout, +0x2C draw info} with the pane matrices
// the logic computed from those. AP_PlatePos
// (pre-hook on 0x8008F174) keeps each plate's position for the tick.
struct PlateWorld {
  float p[3]; uint64_t tick;
  float at[2]; bool at_ok; uint64_t swap;  // where the game's own projection puts it, unrounded; when
  float push[2]; bool pushed;              // the whole pixels the game moved the plate off others
  float push_was[2]; uint64_t push_tick;   // (the tick before push_tick's)
};
uint64_t s_swaps = 0;  // pictures shown
std::vector<Word> s_plate_words;  // plates' places changed for one draw, as they were
std::unordered_map<uint32_t, PlateWorld> s_plate_now, s_plate_was;  // by plate index
struct CamView { float v[12]; uint64_t tick; };
CamView s_main_view_was2{{}, 0}, s_main_view_was{{}, 0}, s_main_view_now{{}, 0};  // two ticks ago, last tick, this tick
constexpr uint32_t kPlates = 0x80500F18, kPlateStride = 0xEC, kPlateItem = 0x28, kMainCamera = 0x8060C80C;

// the main camera's view and projection (0x800530E8 / 0x80053104: +0x1C8 picks the pair)
void MainCamera(CPUContext &ctx, float *view12, float *proj16) {
  const uint32_t cam = ctx.mmu.read32(kMainCamera);
  const bool alt = ctx.mmu.read32(cam + 0x1C8) == 1;
  ReadM(ctx, cam + (alt ? 0x3C0 : 0x2C0), view12, 12);
  ReadM(ctx, cam + (alt ? 0x480 : 0x380), proj16, 16);
}
// a point in layout units (x right, y up, from the centre of 640x480), as 0x8006E330 + 0x8016A0F0
bool Project(const float *view, const float *proj, const float *p, float *out) {
  float v[4];
  for (int r = 0; r < 3; ++r) v[r] = view[4 * r] * p[0] + view[4 * r + 1] * p[1] + view[4 * r + 2] * p[2] + view[4 * r + 3];
  v[3] = 1.f;
  float c[4];
  for (int r = 0; r < 4; ++r) c[r] = proj[4 * r] * v[0] + proj[4 * r + 1] * v[1] + proj[4 * r + 2] * v[2] + proj[4 * r + 3] * v[3];
  if (!(std::fabs(c[3]) > 1e-6f)) return false;
  out[0] = 320.f * c[0] / c[3], out[1] = 240.f * c[1] / c[3];
  return std::isfinite(out[0] + out[1]);
}
// the main camera's view, this tick and the two before (nameplates, effects)
void MainCameraTick(CPUContext &ctx) {
  float view[12], proj[16];
  MainCamera(ctx, view, proj);
  s_main_view_was2 = s_main_view_was, s_main_view_was = s_main_view_now;
  std::copy(view, view + 12, s_main_view_now.v), s_main_view_now.tick = s_tick;
}
}  // namespace

// A product of matrices that have halfway values (PSMTXConcat, ap_psmtx.cpp: ab = a x b) gets the
// product of those
void nwii::runtime::GuideConcat(const float *a, const float *b, const float *ab) {
  const float *ma = FindShadow(a), *mb = FindShadow(b);
  if (!ma && !mb) return;
  if (!ma) ma = a;
  if (!mb) mb = b;
  Shadow sh;
  for (int r = 0; r < 3; ++r)
    for (int c = 0; c < 4; ++c)
      sh.mid[4 * r + c] = ma[4 * r] * mb[c] + ma[4 * r + 1] * mb[4 + c] + ma[4 * r + 2] * mb[8 + c] + (c == 3 ? ma[4 * r + 3] : 0.f);
  std::copy(ab, ab + 12, sh.real);
  if (std::memcmp(sh.real, sh.mid, sizeof sh.real) && s_shadow.size() < 65536) ShadowPut(sh);
}

// Automatic smoothing ([graphics] frame_interpolation = true or "auto", the default; "always" =
// every tick; NWII_SMOOTH=auto|always). The in-between draw doubles the game thread's drawing: on
// a fast CPU it fits in the tick's two refreshes, on a slow one (a Steam Deck's) it took the time
// the logic needed and the game ran at 16-21 ticks a second instead of 30. So each tick measures
// the game thread's busy time (the tick minus what the OS idle loop slept, hle/ios.cpp), split
// into the in-between draw and the rest, and whether the tick ran late (took a third refresh).
// Smoothing stops after 6 late ticks in 15 or when smoothed ticks need more than 34 ms; when off
// it simply tries again after a pause (3 s, doubling after each quick failure up to 60 s): plain
// ticks can't tell what smoothing would cost (the game's other threads fill the main thread's
// longer sleeps), so a short try is the measurement. Measured: the PC smooths every tick in town;
// a Steam Deck-like CPU (4 E-cores) with the PGO build smooths too (~11 + 4 ms).
// A plain tick runs as the game's own (show, then draw; both retrace waits) at 30 pictures a second.
extern "C" uint64_t nwii_idle_ns();  // hle/ios.cpp
extern "C" bool nwii_idle_known();
extern "C" void nwii_script_tick(CPUContext &ctx);  // core/script.cpp: mods' events
namespace {
using nwii::runtime::host::ThreadCpuMs;
double WallMs() {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool s_active = false;  // this tick draws an in-between picture

// A picture's time (core/main.cpp: the timeline) - ticks, the in-between ones' a fraction on
// The lowest bit: a spare one, not at a refresh of the rate chosen (TimedAlphas)
uint32_t StampWord(double ticks, bool spare = false) {
  return ((uint32_t)(std::llround(ticks * 512) * 2 + spare) & 0x7FFFFFFFu) | 0x80000000u;
}
void SendStamp(CPUContext &ctx, double ticks, bool spare = false) {
  const uint32_t v = StampWord(ticks, spare);
  ctx.mmu.write8(0xCC008000, 0x08), ctx.mmu.write8(0xCC008000, 0xFA), ctx.mmu.write32(0xCC008000, v);
}

// Timed pictures' rates, the most first (pictures a second): the display's own rate (at most seven
// in-between pictures a tick: up to 210 Hz) and its half, third... down to 60 (165 Hz: 165, 83; 144 Hz:
// 144, 72). Only those: 120 and 90 were among them until 2026-12-22, and at 90 on 165 Hz pictures
// stayed for 2, 2, 2, 2, 2, 1 refreshes - a hitch 15 times a second, plain to see in crops close by,
// though each picture was drawn for its moment. Not full ([graphics] smooth_120 = false): 90 at most.
// Last, always, rate 0: one in-between picture a tick (at the refresh nearest halfway), as the 60 a
// second of a 60 or 120 Hz display costs - the others cost rate / 30 a tick (the real pictures mostly
// fall between refreshes). Returns how many (at most 8).
int TimedRates(int hz, bool full, double *rate) {
  int n = 0;
  for (int d = 1; hz / (double)d >= 60 && n < 7; ++d) {
    const double f = hz / (double)d;
    if (f / 30 <= 7.0 && (full || f <= 90.5)) rate[n++] = f;
  }
  rate[n++] = 0;
  return n;
}
}  // namespace
int nwii_smooth_fps(int hz, bool full) {  // (the menu: the most pictures a second timed smoothing gives)
  if (hz <= 0) return 60;
  double r[8];
  TimedRates(hz, full, r);
  return r[0] > 0 ? (int)std::lround(r[0]) : 60;
}
namespace {

// This tick's in-between pictures: one for each refresh between last tick's time and this one's (on
// the timeline), well clear of both (there the real pictures are shown) - at a rate below the
// display's, the refreshes evenly spread among all of them that it takes. False: none (no timeline
// or refreshes yet)
bool s_tl_spare = false;  // last tick's real picture isn't at one of the rate's refreshes: shown only for want of another
bool TimedAlphas(double rate) {
  s_tl_alphas.clear();
  s_tl_spare = false;
  int64_t base, phase, period;
  if (!nwii_timeline(&base, &phase, &period)) return false;
  const double T = nwii_tick_ns(), from = base + (double)(s_tl_tick - 1) * T, to = from + T, eps = 0.1 * period;
  const double r = rate <= 0 ? 1.0 : std::min(1.0, rate * period / 1e9);  // (the share of refreshes that get a picture)
  // (the presenter's phase is always the latest refresh: counted on from the first one here, or
  // "every other refresh" turned from odd to even and back between ticks)
  static int64_t phase_was = 0, phase_n = 0;
  if (phase_was) phase_n += std::llround((phase - phase_was) / (double)period);
  phase_was = phase;
  const auto shown = [&](int64_t j) { const int64_t k = phase_n + j; return r >= 0.999 || std::floor((k + 1) * r + 1e-6) > std::floor(k * r + 1e-6); };
  for (int64_t k = (int64_t)std::ceil((from + eps - phase) / period); phase + k * (double)period < to - eps && s_tl_alphas.size() < 7; ++k)
    if (shown(k)) s_tl_alphas.push_back((float)((phase + k * (double)period - from) / T));
  if (s_tl_alphas.empty()) return false;
  if (rate > 0) {
    const int64_t k = (int64_t)std::llround((from - phase) / period);
    s_tl_spare = std::fabs(phase + k * (double)period - from) > eps || !shown(k);
  }
  if (rate <= 0) {  // (one a tick: the one nearest halfway)
    float best = s_tl_alphas[0];
    for (float a : s_tl_alphas)
      if (std::fabs(a - 0.5f) < std::fabs(best - 0.5f)) best = a;
    s_tl_alphas.assign(1, best);
  }
  // the last one's show waits for the retrace (as with one in-between picture a tick): the others are
  // drawn and shown at once after the real one, so the in-between time Auto measures is all drawing
  // (with the wait among them it counted ~16 ms of waiting, and Auto kept stepping down for no reason)
  s_tl_wait = (int)s_tl_alphas.size();
  return true;
}

// Pictures a tick: 2 (the in-between one and the real one, 60 a second), or on a display at twice
// the game's retrace rate (120 Hz) 4 - three in-between pictures, 120 a second ([graphics]
// smooth_120 = false or NWII_SMOOTHPICS=2: 2). The three in-between draws cost the game thread
// about 3 x 6 ms a tick on a fast desktop CPU, so AutoSmooth drops to 2 while ticks run late.

int MaxPictures() {
  static const int env = std::getenv("NWII_SMOOTHPICS") ? std::atoi(std::getenv("NWII_SMOOTHPICS")) : 0;
  if (GuidedGame() || GuideCheck() || env == 2 || (!env && !nwii::runtime::Config::get().smooth_120)) return 2;
  const int n = nwii_vi_refreshes();
  return n >= 2 && n % 2 == 0 ? 4 : 2;
}
std::atomic<int> g_pictures{2};
uint64_t s_shows = 0;  // the game's shows (AP_FrameSwap)

struct AutoSmooth {
  bool on = true;
  int pictures = 2;                         // this tick's (MaxPictures, or 2 while 4 ran late)
  // the picture rates to choose from (level 0 the most): with retraces locked to the display, four
  // pictures a tick or two; timed, pictures a second (level_rate) - level_in: in-between pictures a tick
  int levels = 1, level = 0, kind = 0;
  double level_rate[8] = {60}, level_in[8] = {1};
  double rate = 60;                         // (timed) this tick's pictures a second
  uint64_t win_shows = 0, win_pub = 0;      // at the start of the renderer check's window
  int win_ticks = 0, behind = 0;            // ticks in it; windows in a row the renderer fell behind in
  double pics_changed = 0, pics_hold = 10000;  // when 4 last stopped/started; how long to stay at 2
  double up_wait = 10000;                   // before the next step up (3 s after a step up that held)
  double last_wall = -1, last_idle = 0;  // at the last tick: time, idle ms so far
  double last_cpu = 0;                   // ...the game thread's CPU time so far
  double between_start = 0, between = 0;  // this tick's in-between draw (wall ms)
  double between_idle0 = 0, between_wait = 0, wait_avg = -1;  // of it: waiting (idle loop, renderer)
  double between_cpu0 = 0, between_cpu = 0, cpu_avg = -1;     // the game thread's CPU time in it
  double prep = 0, prep_avg = -1, restore = 0, restore_avg = -1;  // of it: the port's blending, putting back
  double between_avg = -1, work_avg = -1;   // smoothed: in-between draw, the rest of a tick
  // ticks in those averages since they were last started over: the first few say little
  int measured = 0;
  uint32_t late = 0;                        // one bit per recent tick: it ran late
  double changed = 0, hold = 3000;          // when smoothing last stopped/started; how long to stay off
  double quiet_until = 0;                   // late ticks before this (just after a stall) don't count
  double last_interval = 33.4;              // the tick before this one (ms)
  bool long_pending = false;                // it ran long: late unless this one makes up for it
  double log_at = 0;
  int ticks = 0, smoothed = 0;

  bool Decide() {
    const int mode = nwii_smooth_mode();
    if (mode == 0) return on = false;  // (off from the menu)
    const bool always = mode == 2;
    static const bool log = std::getenv("NWII_SMOOTHLOG") != nullptr;
    static const bool known = nwii_idle_known();  // (else every tick counts as fully busy)
    const double wall = WallMs(), idle = known ? nwii_idle_ns() / 1e6 : 0;
    const double interval = wall - last_wall, used = interval - (idle - last_idle);
    const bool was_on = s_active;
    last_wall = wall, last_idle = idle;
    const double cpu_now = nwii_hitch_on() ? ThreadCpuMs() : 0, cpu = cpu_now - last_cpu;
    last_cpu = cpu_now;
    if (interval <= 0 || interval > 250) {  // (the first tick, or one after loading)
      between = 0;
      quiet_until = wall + 1000;
      return on;
    }
    // (only smoothed ticks measure what smoothing costs: on plain ticks the main thread sleeps
    // longer and the game's other threads fill that time, so their "work" ran ~9 ms higher)
    const double work = used - (was_on ? between : 0);
    // (nor a stall's ticks, nor those of the second after it, as below: arriving in Garmon Mine, the
    // loading passed for the cost of drawing and sent 83 pictures a second down to 60 for 40 s)
    if (was_on && interval < 100.0 && wall >= quiet_until) {
      measured = work_avg < 0 ? 1 : measured + 1;
      work_avg = work_avg < 0 ? work : work_avg + 0.1 * (work - work_avg);
      between_avg = between_avg < 0 ? between : between_avg + 0.1 * (between - between_avg);
      wait_avg = wait_avg < 0 ? between_wait : wait_avg + 0.1 * (between_wait - wait_avg);
      cpu_avg = cpu_avg < 0 ? between_cpu : cpu_avg + 0.1 * (between_cpu - cpu_avg);
      prep_avg = prep_avg < 0 ? prep : prep_avg + 0.1 * (prep - prep_avg);
      restore_avg = restore_avg < 0 ? restore : restore_avg + 0.1 * (restore - restore_avg);
    }
    between = 0;
    // a tick is due every two refreshes (33.4 ms); one that took a third (50 ms) ran late. A stall
    // (100 ms or more: loading, e.g. going through a door) and the second after it don't count:
    // they said nothing about the drawing, yet stepped the rate down, and each step within 15 s of
    // the last doubled the wait before the next try (to 2 minutes at 60 in Garmon Mine at 165 Hz)
    // Nor does a long tick that the next one makes up for: timed smoothing's ticks are uneven (51 ms
    // then 16, the game still at 30 a second, busy ~17 ms of each), so a long tick is judged a tick
    // later, with the one after it: only together over 78 ms (67 on time) is the game behind.
    if (interval >= 100.0) quiet_until = wall + 1000;
    const bool stall = interval >= 100.0 || wall < quiet_until;
    const bool was_late = long_pending && last_interval + interval > 78.0;
    late = late << 1 | (was_late ? 1u : 0u);
    if (log && long_pending)
      std::printf("[SMOOTH] long tick %.1f ms, the next %.1f: %s\n", last_interval, interval,
                  was_late ? "late" : "made up for, not counted");
    if (log && interval > 42.0 && stall) std::printf("[SMOOTH] long tick %.1f ms: a stall, not counted\n", interval);
    long_pending = interval > 42.0 && !stall;
    last_interval = interval;
    {
      if (interval > 42.0 && nwii_hitch_on())  // (hitch capture: the game's own tick ran late)
        nwii_hitch_event("late game tick: " + std::to_string(interval) + " ms (work " + std::to_string(used) + " ms, " +
                         std::to_string(cpu) + " ms of it on the CPU)");
    }
    const int late15 = __builtin_popcount(late & 0x7FFF), late30 = __builtin_popcount(late & 0x3FFFFFFF);
    const double cost = work_avg + between_avg;
    // the rates: back to fewer pictures while ticks run late (before smoothing itself is given up)
    {
      static const int env = std::getenv("NWII_SMOOTHPICS") ? std::atoi(std::getenv("NWII_SMOOTHPICS")) : 0;
      const bool timed = nwii_timed_display();
      const int hz = nwii_display_hz();
      int L = 0;
      double in[8], rt[8];
      if (timed) {
        const bool full = !(GuideCheck() || env == 2 || (!env && !nwii::runtime::Config::get().smooth_120));
        L = TimedRates(hz, full, rt);
        if (env == 1) rt[0] = 0, L = 1;  // (NWII_SMOOTHPICS=1: one in-between picture a tick only)
        for (int l = 0; l < L; ++l) in[l] = rt[l] > 0 ? rt[l] / 30.0 : 1.0;
      } else if (MaxPictures() == 4) {
        L = 2, rt[0] = 120, rt[1] = 60, in[0] = 3, in[1] = 1;
      } else {
        L = 1, rt[0] = 60, in[0] = 1;
      }
      const bool blend = BlendOn() && !BlendCheck();
      if (blend) std::fill(in, in + L, 1.0);  // (the game draws one, however many are shown)
      const int k = (timed ? hz * 16 + L : L) + (blend ? 1 << 20 : 0);
      if (k != kind) {  // (another display, or the menu's choice: start from the least)
        kind = k, levels = L, level = L - 1;
        std::copy(rt, rt + L, level_rate), std::copy(in, in + L, level_in);
        win_ticks = behind = 0;
      }
    }
    auto rate_of = [&](int l) { return level_rate[l] > 0 ? (int)std::lround(level_rate[l]) : 60; };
    static const bool forced4 = std::getenv("NWII_SMOOTHPICS") && std::atoi(std::getenv("NWII_SMOOTHPICS")) == 4;
    // the renderer keeping up: over each 30 ticks above the least, the pictures it finished
    // against the game's shows (a farm view costs it ~10 ms a picture: some 85 of the 120 a
    // second got to the screen, unevenly - a steady 60 looks better)
    bool renderer_behind = false;
    if (level < levels - 1 && ++win_ticks >= 30) {
      const uint64_t shows = s_shows, pub = nwii_pictures_published();
      const double ratio = shows > win_shows ? (double)(pub - win_pub) / (double)(shows - win_shows) : 1.0;
      behind = ratio < 0.97 ? behind + 1 : 0;
      renderer_behind = behind >= 2;
      if (log) std::printf("[SMOOTH] renderer finished %.0f%% of the pictures\n", ratio * 100);
      win_ticks = 0, win_shows = shows, win_pub = pub;
    }
    // Late ticks step the rate down only when the drawing could be why: the tick's work and its
    // in-between pictures (wall time, waits for the renderer included) over 20 of its 33 ms. With
    // less, they are hiccups elsewhere (Garmon Mine at 165 Hz, 4x: 165 -> 120 at 12 ms, 90 -> 83 at
    // 17, each step doubling the wait before trying higher, until 60 for 2 minutes). Far behind
    // (8 of 15) still counts.
    const bool cost_known = was_on && work_avg >= 0 && between_avg >= 0;
    // Blended pictures are made and drawn on the port's own threads, which this cost does not see
    // (Garmon Mine at 165 Hz: ticks of 60-100 ms at a cost of 19, and never a step down): there
    // late ticks always count.
    const bool made = BlendOn() && !BlendCheck();
    const bool late_drawing = late15 >= 8 || (late15 >= 3 && (made || !cost_known || cost > 20.0));
    if (late15 >= 3 && !late_drawing && level < levels - 1) {
      if (log) std::printf("[SMOOTH] %d late ticks in 15 at %d a second, but work %.1f + in-between %.1f ms: not the drawing, not counted\n",
                           late15, level_rate[level] > 0 ? (int)std::lround(level_rate[level]) : 60, work_avg, between_avg);
      late = 0;
    }
    if (levels == 1) {
      // (one rate: nothing to choose)
    } else if (level < levels - 1 && !forced4 &&
               (late_drawing || renderer_behind || (was_on && measured >= 15 && work_avg >= 0 && cpu_avg >= 0 && work_avg + cpu_avg > 31.5))) {  // (by late ticks: the in-between time
                                                              // now includes a show's retrace wait)
      level = late15 >= 8 ? levels - 1 : level + 1;  // (far behind: straight to the least)
      pics_hold = wall - pics_changed < 15000 ? std::min(pics_hold * 2, 120000.0) : 10000;
      pics_changed = wall, up_wait = pics_hold;
      if (log) std::printf("[SMOOTH] %d pictures a second: %d late ticks in 15%s, work %.1f + in-between %.1f ms; more again in %.0f s\n",
                           rate_of(level), late15, renderer_behind ? ", the renderer behind" : "", work_avg, between_avg, pics_hold / 1000);
      behind = win_ticks = 0;
      work_avg = between_avg = cpu_avg = -1, late = 0;
      pictures = levels == 2 && level == 0 && !nwii_timed_display() ? 4 : 2, rate = level_rate[level];
      g_pictures = pictures;
      return on;
    } else if (level > 0 && (forced4 || (wall - pics_changed >= up_wait && late30 <= 1 && work_avg >= 0 && cpu_avg >= 0 &&
                                         work_avg + cpu_avg / level_in[level] * level_in[level - 1] < 30.0))) {  // (a late tick slows the game: try only
                                                                                                                // when the in-between draws should fit)
      level = forced4 ? 0 : level - 1;
      win_ticks = 0, win_shows = s_shows, win_pub = nwii_pictures_published(), behind = 0;
      pics_changed = wall, up_wait = 3000;
      work_avg = between_avg = cpu_avg = -1;
      if (log) std::printf("[SMOOTH] %d pictures a second (trying)\n", rate_of(level));
    }
    pictures = levels == 2 && level == 0 && !nwii_timed_display() ? 4 : 2, rate = level_rate[level];
    g_pictures = pictures;
    if (always) {
      on = true;
    } else if (on && (late15 >= 6 || (was_on && measured >= 15 && work_avg >= 0 && cost > 34.0))) {
      on = false;
      hold = wall - changed < 5000 ? std::min(hold * 2, 60000.0) : 3000;  // (a quick failure: wait longer)
      changed = wall;
      if (log) std::printf("[SMOOTH] off: %d late ticks in 15, work %.1f + in-between %.1f ms; next try in %.0f s\n", late15,
                           work_avg, between_avg, hold / 1000);
    } else if (!on && wall - changed >= hold && late30 <= 3) {
      // try again: smoothed ticks show whether it fits now
      on = true;
      changed = wall;
      work_avg = between_avg = -1;
      if (log) std::printf("[SMOOTH] on (trying)\n");
    }
    ++ticks, smoothed += on;
    if (log && wall - log_at >= 5000) {
      std::printf("[SMOOTH] %d ticks, %d smoothed; work %.1f ms + in-between %.1f ms (%.1f of it waiting, %.1f on the CPU, %.1f blending, %.1f putting back); %d late of last 30\n",
                  ticks, smoothed, work_avg, between_avg, wait_avg, cpu_avg, prep_avg, restore_avg, late30);
      log_at = wall, ticks = smoothed = 0;
    }
    return on;
  }
} s_auto;
}  // namespace

int nwii_game_pictures() { return s_active ? g_pictures.load() : 2; }

// Blended pictures: the real picture's draw is done - make the ones before it
static void FinishBlend() {
  s_blend_real = false;
  float at[8];
  uint32_t stamp[8];
  int n = 0;
  for (size_t i = 1; i < s_blend_at.size() && n < 8; ++i, ++n)
    at[n] = s_blend_at[i], stamp[n] = StampWord((double)(s_tl_tick - 1) + s_blend_at[i]);
  s_shows += (uint64_t)nwii::runtime::GX_BlendFinish(s_blend_at[0], at, stamp, n);
}
// 0x80055464 (FrameShow), pre-hook
// The game's own frames (ticks of its frame function; loading loops do not count), for input
// recordings that must line up however long loading takes (ap_kpad.cpp)
static uint64_t s_game_frames = 0;
uint64_t nwii_game_frames() { return s_game_frames; }

extern "C" void AP_FrameShow(CPUContext &ctx) {
  if (ctx.lr == kFrameShowRet && s_stage == 0) {
    // the in-game menu holds the game here, between ticks; the game's clock (the timebase, from
    // real time) skips the pause, so its timers and the sound don't try to make it up
    if (nwii::runtime::ui::OverlayOpen()) {
      const double held = nwii::runtime::ui::OverlayHold([](void *c) { return (bool)static_cast<CPUContext *>(c)->is_running; }, &ctx);
      ctx.tb_start += std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(held));
    }
    ++s_game_frames;
    nwii_script_tick(ctx);
    // NWII_RAMDUMP=<s>[,<s>...]: main RAM (24 MB from 0x80000000) to ram_<s>.bin and MEM2 (64 MB from
    // 0x90000000) to mem2_<s>.bin at those seconds; r<n> for <s>: once the controller has been read n
    // times (a replayed route's moment; files ram_r<n>.bin)
    // (finding the game's variables by comparing dumps)
    if (static const char *rd = std::getenv("NWII_RAMDUMP"); rd) {
      static std::vector<std::pair<double, bool>> at = [] {
        std::vector<std::pair<double, bool>> v;
        for (const char *p = std::getenv("NWII_RAMDUMP"); p && *p;) {
          const bool reads = *p == 'r';
          v.push_back({std::atof(p + (reads ? 1 : 0)), reads});
          p = std::strchr(p, ',');
          if (p) ++p;
        }
        return v;
      }();
      const double t = SDL_GetTicks() / 1000.0;  // (seconds since the start, as the other logs)
      for (auto &[a, reads] : at)
        if (a > 0 && (reads ? (double)nwii_input_reads() >= a : t >= a)) {
          char name[64];
          for (const auto &[bank, from, to] : {std::tuple<const char *, uint32_t, uint32_t>{"ram", 0x80000000u, 0x81800000u},
                                               {"mem2", 0x90000000u, 0x94000000u}}) {
            std::snprintf(name, sizeof name, reads ? "%s_r%g.bin" : "%s_%g.bin", bank, a);
            if (FILE *f = std::fopen(name, "wb")) {
              std::vector<uint8_t> buf;
              buf.reserve(to - from);
              for (uint32_t addr = from; addr < to; addr += 4) {
                const uint32_t w = ctx.mmu.read32(addr);
                buf.insert(buf.end(), {(uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w});
              }
              std::fwrite(buf.data(), 1, buf.size(), f);
              std::fclose(f);
            }
          }
          a = -1;
        }
    }
    // NWII_POKE=<s>:<addr>=<value>[,<addr>=<value>...][;<s>:...]: write 32-bit words at that second
    // (tests: setting up game state a save doesn't have). Hex; an address *<ptr>+<off> is the word
    // at ptr plus off (the save block: *806B3B80+...).
    if (static const char *pk = std::getenv("NWII_POKE"); pk) {
      struct Poke { double at; std::string spec; };
      static std::vector<Poke> pokes = [] {
        std::vector<Poke> v;
        std::string s = std::getenv("NWII_POKE");
        for (size_t p = 0; p < s.size();) {
          size_t e = s.find(';', p);
          if (e == std::string::npos) e = s.size();
          const std::string part = s.substr(p, e - p);
          if (const size_t c = part.find(':'); c != std::string::npos) v.push_back({std::atof(part.c_str()), part.substr(c + 1)});
          p = e + 1;
        }
        return v;
      }();
      const double t = SDL_GetTicks() / 1000.0;
      for (Poke &pp : pokes)
        if (pp.at > 0 && t >= pp.at) {
          for (size_t p = 0; p < pp.spec.size();) {
            size_t e = pp.spec.find(',', p);
            if (e == std::string::npos) e = pp.spec.size();
            const std::string w = pp.spec.substr(p, e - p);
            const size_t eq = w.find('=');
            if (eq != std::string::npos) {
              uint32_t addr;
              if (w[0] == '*') {
                const size_t plus = w.find('+');
                addr = ctx.mmu.read32((uint32_t)std::strtoul(w.c_str() + 1, nullptr, 16)) +
                       (plus < eq ? (uint32_t)std::strtoul(w.c_str() + plus + 1, nullptr, 16) : 0);
              } else {
                addr = (uint32_t)std::strtoul(w.c_str(), nullptr, 16);
              }
              const uint32_t val = (uint32_t)std::strtoul(w.c_str() + eq + 1, nullptr, 16);
              ctx.mmu.write32(addr, val);
              std::printf("[POKE] %.1f s: %08x = %08x\n", t, addr, val);
            }
            p = e + 1;
          }
          pp.at = -1;
        }
    }
    // NWII_TICKLOG=1: the game's logic rate (ticks per second, 30 = full speed), every 5 s
    static const bool ticklog = std::getenv("NWII_TICKLOG") != nullptr;
    static auto t_last = std::chrono::steady_clock::now();
    static uint64_t f_last = 0;
    if (ticklog) {
      const auto now = std::chrono::steady_clock::now();
      const double dt = std::chrono::duration<double>(now - t_last).count();
      if (dt >= 5) {
        std::printf("[TICKS] %.1f game ticks/s\n", (s_game_frames - f_last) / dt);
        t_last = now, f_last = s_game_frames;
      }
    }
  }
  if (!nwii_game_interp()) return;
  // NWII_GI_TIMELOG=<s>: from s seconds, log each stage's time and the retrace count (1 s)
  static const double tlog = std::getenv("NWII_GI_TIMELOG") ? std::atof(std::getenv("NWII_GI_TIMELOG")) : -1;
  if (tlog >= 0) {
    static const auto t0 = std::chrono::steady_clock::now();
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (t >= tlog && t < tlog + 1)
      std::printf("[GITIME] %.2f ms stage %d lr=%08x retrace=%u\n", t * 1000, s_stage, ctx.lr, ctx.mmu.read32(ctx.gpr[13] - 0x2358));
  }
  if (s_blend_real) FinishBlend();  // (normally done as the real draw returned)
  switch (s_stage) {
  case 0:
    if (ctx.lr != kFrameShowRet) return;  // only the game's frame function
    nwii::runtime::GX_BlendShow(s_blend && !BlendCheck());  // (last tick had them: its real picture's show)
    s_blend = false;
    s_timed = s_tl_pics = false;
    if (!GuidedGame() && nwii_timed_display()) {
      s_timed = true;
      // a new timeline: the next tick's real picture shown a refresh and a little after a tick from now
      int64_t base, phase, period;
      nwii_timeline(&base, &phase, &period);
      if (!base) nwii_timeline_start(nwii_now_ns() + (int64_t)(12e6 + period) - (int64_t)((double)s_tl_tick * nwii_tick_ns()));
    }
    ++s_tl_tick;
    if (GuidedGame()) {  // (one draw a tick, both retrace waits: the renderer makes the in-between)
      s_active = false;
      if (nwii_smooth_mode() != 0) MarkDraw(ctx, 4), PrepareGuided(ctx);  // (4: fifo_parser.cpp TexSlide)
      else EndGuide(), ++s_tick;  // (smoothing off from the menu: the renderer makes no in-between either)
      return;
    }
    s_active = s_auto.Decide();
    s_tl_spare = false;
    if (s_active && s_timed && !GuideCheck()) s_active = s_tl_pics = TimedAlphas(s_auto.rate);  // (no refresh to draw for: a plain tick)
    if (s_timed) SendStamp(ctx, (double)(s_tl_tick - 1), s_tl_spare);  // (FrameShow shows last tick's real picture now)
    if (!s_active) {
      nwii::runtime::GX_BlendNone(), nwii::runtime::GX_BlendShow(false);
      ++s_tick;  // (so the next in-between draw doesn't blend with a tick long gone)
      MarkDraw(ctx, 3);
      return;
    }
    if (BlendOn() && !GuideCheck()) {
      s_blend_at.clear();
      if (s_tl_pics) s_blend_at = s_tl_alphas;
      else for (int p = 1; p < s_auto.pictures; ++p) s_blend_at.push_back((float)p / (float)s_auto.pictures);
      s_blend = s_blend_at.size() >= 2;
    }
    if (!s_blend) nwii::runtime::GX_BlendNone();
    s_show_lr = ctx.lr;
    ctx.lr = kFrameShow;  // show last tick's picture, then come back here
    s_stage = 1;
    return;
  case 1:  // the tick's first in-between draw
    nwii::runtime::GX_BlendShow(false);
    [[fallthrough]];
  case 3: {  // a later one (ExtraPictures), once FrameShow showed the one before
    const bool first = s_stage == 1;
    if (first) {
      if (GuideCheck()) EndGuide();
      s_auto.between_start = WallMs();
      s_auto.between_idle0 = nwii_idle_ns() / 1e6;
      s_auto.between_cpu0 = ThreadCpuMs();
      s_auto.prep = s_auto.restore = 0;
      ++s_tick;
      MainCameraTick(ctx);
      s_pics = GuideCheck() ? 2 : s_blend && !BlendCheck() ? 2 : s_tl_pics ? (int)s_tl_alphas.size() + 1 : s_auto.pictures;
      s_pic = 1;
      s_text[0] = ctx.mmu.read32(kTextCount), s_text[1] = ctx.mmu.read32(kTextCount2);
      s_overlays = ctx.mmu.read32(kOverlayCount);
      s_pane_prev.swap(s_pane_next);  // (filled by the last tick's in-between draws' layouts)
      s_pane_next.clear();
    }
    s_alpha = s_blend ? s_blend_at[s_pic - 1] : s_tl_pics ? s_tl_alphas[s_pic - 1] : (float)s_pic / (float)s_pics;
    if (s_blend) nwii::runtime::GX_BlendTap(s_pic - 1);
    s_slots.clear();
    s_parity.clear();
    s_worlds.clear();
    s_skins.clear();
    s_tints.clear();
    s_words.clear();
    s_corr.clear();
    {
      const double p0 = WallMs();
      PrepareInBetween(ctx);
      s_auto.prep += WallMs() - p0;
    }
    BlendText(ctx);
    s_pane_draw.clear();
    s_between = true;
    HideScenes(ctx);
    MarkDraw(ctx, (first ? 1u : 2u) | (uint32_t)std::lround(s_alpha * 1024) << 4);
    ctx.gpr[3] = kMain;
    ctx.lr = kFrameShow;  // draw the in-between picture, then come back here
    ctx.pc = kDraw;
    s_stage = 2;
    return;
  }
  case 4:  // blended pictures: the in-between one is shown and the real draw comes next
    nwii::runtime::GX_BlendShow(false);
    nwii::runtime::GX_BlendTap(-1);
    nwii::runtime::GX_BlendHold();
    s_blend_real = true;
    s_stage = 0;
    ctx.lr = ctx.pc = s_show_lr;  // (the frame goes on)
    return;
  default:
    if (s_timed) SendStamp(ctx, (double)(s_tl_tick - 1) + s_alpha);  // (FrameShow shows this in-between picture now)
    const double r0 = WallMs();
    s_between = false;
    MarkDraw(ctx, 3);
    if (Log() && !s_words.empty()) std::printf("[GAMEINTERP] t%llu: %zu text/nameplate words blended\n", (unsigned long long)s_tick, s_words.size());
    SendCorr(ctx, nullptr);
    if (GuideCheck()) {  // (the real draw is guided from the same blends: the halfway values are in memory still)
      EndGuide();
      for (const auto &w : s_worlds) {
        Shadow sh;
        std::copy(w.m, w.m + 12, sh.real);
        ReadM(ctx, w.addr, sh.mid, 12);
        if (std::memcmp(sh.real, sh.mid, sizeof sh.real)) s_shadow.put(sh, false);
      }
    }
    for (const auto &w : s_worlds) WriteM(ctx, w.addr, w.m, 12);
    for (auto it = s_words.rbegin(); it != s_words.rend(); ++it) ctx.mmu.write32(it->addr, it->v);
    for (const auto &tn : s_tints) {
      for (size_t k = 0; k < tn.c.size(); ++k) ctx.mmu.write32(tn.addr + 0x18 * (uint32_t)k + 0x0C, tn.c[k]);
      nwii::runtime::GX_FlushSnapshot(tn.addr, 0x18 * (uint32_t)tn.c.size(), false);
    }
    for (const auto &sk : s_skins) {
      std::vector<uint8_t> mid;
      if (GuideCheck())
        for (size_t b = 0; b < sk.v.size() * 4; ++b) mid.push_back(ctx.mmu.read8(sk.addr + (uint32_t)b));
      for (size_t w = 0; w < sk.v.size(); ++w) ctx.mmu.write_f32(sk.addr + 4 * (uint32_t)w, sk.v[w]);
      nwii::runtime::GX_FlushSnapshot(sk.addr, (uint32_t)sk.v.size() * 4, false);
      if (GuideCheck()) nwii::runtime::GX_MidSnapshot(sk.addr, (uint32_t)mid.size(), mid.data());
    }
    if (GuideCheck()) s_guide_draw = true, nwii::runtime::g_guide_on = !s_shadow.empty();
    ctx.mmu.write32(kTextCount, s_text[0]), ctx.mmu.write32(kTextCount2, s_text[1]);
    ctx.mmu.write32(kOverlayCount, s_overlays);
    static const bool keep_parity = std::getenv("NWII_GI_NOPARITY") == nullptr;  // (experiments)
    if (keep_parity)
      for (const auto &p : s_parity) ctx.mmu.write16(p.model + kModelParity, p.bits);
    for (const auto &sl : s_slots) ctx.mmu.write32(sl.scene + 4, sl.list);  // (the draw cleared them)
    HideScenes(ctx);
    s_auto.restore += WallMs() - r0;
    // (with four pictures a tick, two of its four shows - after the 1st and 3rd in-between
    // pictures - don't wait for a retrace: AP_FrameSwap)
    s_free_show = s_tl_pics ? s_pic != s_tl_wait : s_pics == 4 && s_pic % 2 == 1;
    if (s_blend && !BlendCheck()) nwii::runtime::GX_BlendShow(true), s_free_show = true;  // (the real one's show has the tick's waits: AP_FrameSwap)
    if (++s_pic < s_pics) {
      ctx.lr = kFrameShow;  // show it, then come back here for the next one
      s_stage = 3;
      return;
    }
    CommitTick();
    s_alpha = 0.5f;
    s_auto.between = WallMs() - s_auto.between_start;
    s_auto.between_wait = nwii_idle_ns() / 1e6 - s_auto.between_idle0;
    s_auto.between_cpu = std::clamp(ThreadCpuMs() - s_auto.between_cpu0, 0.0, s_auto.between);
    ctx.lr = s_show_lr;  // show it, and the frame goes on as usual (the real draw)
    s_stage = 0;
    if (s_blend) ctx.lr = kFrameShow, s_stage = 4;  // (once back here)
    return;
  }
}

// 0x802FF83C (the frame swap), pre-hook. At the game's rate (30) the swap waits until a retrace
// has passed since the last swap, then always for one more. For the shows of the game's frames
// (twice a tick) the second wait is skipped (AP_VIWait): each show then waits only until a
// refresh has passed since the last one, so a tick's work (in-between draw ~8 ms, real draw +
// logic ~20 ms outdoors) only has to fit in two refreshes together. Waiting for the next retrace
// at every show (rate 60) made the longer half miss one: three refreshes a tick, 40 pictures a
// second. Loading loops swap from elsewhere and keep both waits.
extern "C" void AP_FrameSwap(CPUContext &ctx) {
  ++s_swaps;
  if (ctx.lr == kSwapFromShow) ++s_shows;
  AP_GameInterpPlatesRestore(ctx);
  if (!nwii_game_interp()) return;
  s_skip_wait = s_active && ctx.lr == kSwapFromShow;  // (a plain tick keeps both waits: 30 a second)
  // Blended: the in-between picture's show doesn't wait, so the real draw follows at once and the
  // pictures made from the two come early; the real one's show keeps both waits instead.
  const bool blend_wait = s_blend && !BlendCheck() && s_stage == 1;
  if (blend_wait) s_skip_wait = false;
  // Guided (renderer-built in-between pictures, a Steam Deck's): a tick that is already late - two
  // retraces or more since the last swap - doesn't wait for one more. With both waits a tick of
  // 35 ms took 50 (the third retrace): in busy town views on the Deck the game fell from 30 ticks a
  // second to 20-27, unevenly, idle a third of the time. Now it shows at once (~28 a second at
  // 35 ms). The window's pictures are paced by the renderer either way. NWII_LATEWAIT=1: as before.
  static const bool late_wait = std::getenv("NWII_LATEWAIT") != nullptr;
  // Blended, the count kept at the last swap is the in-between picture's. Measured from it, a tick
  // that began a little late waited for a third retrace (50 ms, the next one 17) with the game idle
  // half the time; so from the last real picture's: two retraces after it, and a tick one retrace
  // late is made up for by the next.
  static uint32_t real_at = 0;
  static bool real_known = false;
  if (blend_wait && !late_wait) {
    const uint32_t now = ctx.mmu.read32(ctx.gpr[13] - 24628), kept = ctx.mmu.read32(ctx.gpr[13] - 23284);
    if (!real_known || now - real_at > 5) real_at = kept;
    const uint32_t passed = now - real_at;
    ctx.mmu.write32(ctx.gpr[13] - 23284, passed ? now - 1 : now);  // (the first wait: until past this one)
    s_skip_wait = passed >= 2;
    s_late_shows += passed > 2;
    real_at = passed > 3 ? now : real_at + 2;
  }
  if (ctx.lr == kSwapFromShow && (blend_wait || !s_blend)) real_known = blend_wait;
  if (!s_skip_wait && !late_wait && nwii_guided_interp() && ctx.lr == kSwapFromShow) {
    const uint32_t now = ctx.mmu.read32(ctx.gpr[13] - 24628), last = ctx.mmu.read32(ctx.gpr[13] - 23284);
    if ((int32_t)(now - last) >= 2) {
      s_skip_wait = true;
      ++s_late_shows;
    }
  }
  if (s_free_show && ctx.lr == kSwapFromShow) {
    // the swap waits until the retrace count (VIGetRetraceCount: r13 - 24628) is past the one
    // kept at the last swap (r13 - 23284): kept as one before now, it doesn't wait at all
    ctx.mmu.write32(ctx.gpr[13] - 23284, ctx.mmu.read32(ctx.gpr[13] - 24628) - 1);
  }
  s_free_show = false;
  if (ctx.lr != kSwapFromShow && s_guide_draw) EndGuide();  // (a loading loop's own frames: nothing to guide)
}

// 0x80051878 (draws one queued string at f1, f2: r4 the string), pre-hook: widescreen's tag for it
// (AP_WideTextEntry), and in a guided draw, a
// string that moved gets its in-between offset; the parser gives it to the current position matrix
// (the text is drawn with the identity, its glyphs placed on the CPU) until that matrix is loaded
// again (CP 0xF5 = dx, 0xF6 = dy)

extern "C" void AP_TextEntry(CPUContext &ctx) {
  if (!AP_WideTextEntry(ctx)) {  // (returning at once: the string isn't drawn)
    ctx.pc = ctx.lr;
    return;
  }
  // A name goes with its plate (AP_GameInterpNameplate): to the plate's place between the game's
  // whole pixels, and in an in-between picture by the plate's move instead of the string's own
  float ps[4];
  const bool plate = AP_WideNameShift(ps);
  auto it = s_text_mid.find(ctx.gpr[4]);
  bool moved = (s_between || s_guide_draw) && it != s_text_mid.end() && it->second.tick == s_tick;
  float d[2] = {moved ? it->second.x : 0.f, moved ? it->second.y : 0.f};
  if (plate) {  // (the text's y runs down, the plate's up)
    const float back[2] = {s_between ? d[0] : 0.f, s_between ? d[1] : 0.f};  // (BlendText's move, already in f1/f2)
    ctx.fpr[1] = (float)ctx.fpr[1] - back[0] + ps[0], ctx.fpr[2] = (float)ctx.fpr[2] - back[1] - ps[1];
    d[0] = ps[2] - ps[0], d[1] = -(ps[3] - ps[1]);
    moved = d[0] != 0.f || d[1] != 0.f;
  } else if (moved) {
    if (s_between) ctx.fpr[1] = (float)ctx.fpr[1] + it->second.rx, ctx.fpr[2] = (float)ctx.fpr[2] + it->second.ry;
    else d[0] += it->second.rx, d[1] += it->second.ry;
  }
  if (!s_guide_draw) return;
  if (!moved && !s_text_sent) return;
  for (int i = 0; i < 2; ++i) {
    uint32_t bits;
    std::memcpy(&bits, &d[i], 4);
    ctx.mmu.write8(0xCC008000, 0x08), ctx.mmu.write8(0xCC008000, 0xF5 + i), ctx.mmu.write32(0xCC008000, bits);
  }
  s_text_sent = moved;
  s_n_texts += moved;
}

// 0x8027D0F0 (GXLoadPosMtxImm: r3 the matrix, r4 its index), pre-hook: in a guided draw, a matrix
// with a halfway value sends it for the load that follows
extern "C" void AP_LoadPosMtx(CPUContext &ctx) {
  if (!nwii::runtime::g_guide_on) return;
  float m[12];
  ReadM(ctx, ctx.gpr[3], m, 12);
  if (const float *mid = FindShadow(m)) SendMidMtx(ctx, (ctx.gpr[4] & 0xFF) * 4, mid), ++s_n_loads;
}

// 0x80269570 (VIWaitForRetrace), pre-hook: the swap's last wait is skipped for the game's
// shows (see AP_FrameSwap); returning at once = continuing at the caller
extern "C" void AP_VIWait(CPUContext &ctx) {
  if (!s_skip_wait || ctx.lr != kSwapLastWaitRet) return;
  s_skip_wait = false;
  ctx.pc = ctx.lr;
}

// 0x8008F174 (places a pet's nameplate: r3 its index, r4 the pet's position), pre-hook
extern "C" void AP_PlatePos(CPUContext &ctx) {
  AP_GameInterpPlatesRestore(ctx);
  auto it = s_plate_now.find(ctx.gpr[3]);
  if (it != s_plate_now.end() && it->second.tick == s_tick) s_plate_was[ctx.gpr[3]] = it->second;  // (last tick's)
  PlateWorld &w = s_plate_now[ctx.gpr[3]];
  for (int c = 0; c < 3; ++c) w.p[c] = ctx.mmu.read_f32(ctx.gpr[4] + 4 * c);
  w.tick = s_tick + 1;  // (the logic of the tick the next in-between draw shows)
  float view[12], proj[16];
  MainCamera(ctx, view, proj);
  w.at_ok = Project(view, proj, w.p, w.at);
  w.swap = s_swaps;
}

// Smooth nameplates ([graphics] smooth_nameplates, on by default; NWII_SMOOTHPLATES=0/1): the game
// puts a plate on whole pixels of its 640x480 screen, so over a slowly moving pet or camera it
// steps a pixel at a time - three or more of the window's. The plate (and its name) is drawn where
// the game's own projection puts it before the rounding, plus the whole pixels the game moved it
// off other plates.
static bool SmoothPlates() {
  static const bool on = [] {
    const char *e = std::getenv("NWII_SMOOTHPLATES");
    return e ? std::atoi(e) != 0 : nwii::runtime::Config::get().smooth_nameplates;
  }();
  return on;
}
// a word about to be changed for this draw only (a nameplate's panes: ap_widescreen.cpp)
void AP_GameInterpKeepWord(CPUContext &ctx, uint32_t addr) {
  (s_between ? s_words : s_plate_words).push_back({addr, ctx.mmu.read32(addr)});
}
// In a guided draw: the pane matrix at addr (as it will be loaded) is dx, dy further in the
// in-between picture
void AP_GameInterpGuidePane(CPUContext &ctx, uint32_t addr, float dx, float dy) {
  if (!s_guide_draw || (dx == 0.f && dy == 0.f) || s_shadow.size() >= 65536) return;
  Shadow sh;
  ReadM(ctx, addr, sh.real, 12);
  std::copy(sh.real, sh.real + 12, sh.mid);
  sh.mid[3] += dx, sh.mid[7] += dy;
  ShadowPut(sh);
  nwii::runtime::g_guide_on = true;
  ++s_n_plates;
}
// Layouts' panes ([graphics] smoothing "by the game", NWII_SMOOTHPANES=0 leaves them as they were): the
// logic animates a layout once a tick - a window opening, a page sliding in, a badge turning - and
// leaves each pane's place in its global matrix, which every draw of the tick then took as it was:
// 30 steps a second whatever the display. In an in-between draw each pane gets the matrix, size and
// opacity between last tick's and this one's. Called for each pane of a layout about to be drawn, a
// parent before its children; ox, oy: the place its layout moves with (a nameplate's, which
// AP_GameInterpNameplate works out itself). False: the pane jumped or is new - it and what it holds
// stay as the logic left them.
namespace {
struct Pane { float m[12], size[2]; uint32_t alpha, id[3]; float ox, oy; uint64_t tick; };
struct PaneTicks { Pane now, was; };
std::unordered_map<uint32_t, PaneTicks> s_panes;  // by pane
uint64_t s_panes_swept = 0;
constexpr uint32_t kPaneSize = 0x4C, kPaneMtx = 0x84, kPaneAlpha = 0xB8, kPaneName = 0xBC;
constexpr float kPaneJump = 200.f;  // (layout units: the screen is 640 x 480)
}  // namespace
bool AP_GameInterpPanes() { return s_between && SmoothPanes(); }
bool AP_GameInterpPane(CPUContext &ctx, uint32_t pane, float ox, float oy, bool blend) {
  if (s_tick > s_panes_swept + 300) {  // (layouts long gone)
    for (auto it = s_panes.begin(); it != s_panes.end();) it = it->second.now.tick + 2 < s_tick ? s_panes.erase(it) : std::next(it);
    s_panes_swept = s_tick;
  }
  PaneTicks &t = s_panes[pane];
  if (t.now.tick != s_tick) {  // (the tick's first in-between draw; the words are put back after each)
    t.was = t.now;
    ReadM(ctx, pane + kPaneMtx, t.now.m, 12);
    for (int c = 0; c < 2; ++c) t.now.size[c] = ctx.mmu.read_f32(pane + kPaneSize + 4 * c);
    t.now.alpha = ctx.mmu.read32(pane + kPaneAlpha);  // (its own, with its parents', where it is held, flags: 1 shown)
    t.now.id[0] = ctx.mmu.read32(pane), t.now.id[1] = ctx.mmu.read32(pane + 0x0C), t.now.id[2] = ctx.mmu.read32(pane + kPaneName) ^ ctx.mmu.read32(pane + kPaneName + 8);
    t.now.ox = ox, t.now.oy = oy, t.now.tick = s_tick;
  }
  const Pane &a = t.was, &b = t.now;
  if (!blend || a.tick + 1 != s_tick || std::memcmp(a.id, b.id, sizeof a.id) || !(a.alpha & 1) || !(b.alpha & 1)) return false;
  float from[12], to[12], mid[12];
  std::copy(a.m, a.m + 12, from), std::copy(b.m, b.m + 12, to);
  from[3] -= a.ox, from[7] -= a.oy, to[3] -= b.ox, to[7] -= b.oy;
  if (!std::equal(from, from + 12, to)) {
    if (!BlendWorld(from, to, mid, kPaneJump)) return false;
    mid[3] += b.ox, mid[7] += b.oy;
    for (int i = 0; i < 12; ++i) {
      if (mid[i] == b.m[i]) continue;
      s_words.push_back({pane + kPaneMtx + 4 * i, ctx.mmu.read32(pane + kPaneMtx + 4 * i)});
      ctx.mmu.write_f32(pane + kPaneMtx + 4 * i, mid[i]);
    }
  }
  for (int c = 0; c < 2; ++c) {
    if (a.size[c] == b.size[c] || std::fabs(a.size[c] - b.size[c]) > 2 * kPaneJump) continue;
    s_words.push_back({pane + kPaneSize + 4 * c, ctx.mmu.read32(pane + kPaneSize + 4 * c)});
    ctx.mmu.write_f32(pane + kPaneSize + 4 * c, Lerp(a.size[c], b.size[c]));
  }
  if ((a.alpha ^ b.alpha) >> 16) {
    uint32_t v = b.alpha & 0xFFFF;
    for (int sh = 16; sh < 32; sh += 8) v |= (uint32_t)std::lround(Lerp((float)(a.alpha >> sh & 0xFF), (float)(b.alpha >> sh & 0xFF))) << sh;
    s_words.push_back({pane + kPaneAlpha, ctx.mmu.read32(pane + kPaneAlpha)});
    ctx.mmu.write32(pane + kPaneAlpha, v);
  }
  return true;
}
void AP_GameInterpPlatesRestore(CPUContext &ctx) {
  for (auto it = s_plate_words.rbegin(); it != s_plate_words.rend(); ++it) ctx.mmu.write32(it->addr, it->v);
  s_plate_words.clear();
}

// From AP_LytCamera (ap_widescreen.cpp; r3 the item's draw info, item + 0x2C), for a nameplate
// about to be drawn: how far to move it from the game's place x, y - in this draw (to the
// unrounded place; in the in-between draw also to the halfway one) and in the in-between picture
// the renderer builds from this draw. A pet's halfway place is where the game would put it for
// the halfway pet under the halfway camera - this tick's place plus the projected move; other
// items go halfway from last tick's x, y. (Averaging the whole-pixel places alone followed a
// moving pet but not a moving camera.) The caller moves the layout's panes: the draw takes the
// plate's place from their matrices, as the logic left them, not from the item - writing the
// item here, as this once did, moved nothing.
bool AP_GameInterpNameplate(CPUContext &ctx, float *shift) {
  // shift: {this draw's move of the plate from the game's place x, y; the in-between picture's}
  std::fill(shift, shift + 4, 0.f);
  static const bool plog = std::getenv("NWII_PLATELOG") != nullptr;
  const uint32_t item = ctx.gpr[3] - 0x2C, ax = item + 0x08, ay = item + 0x0C;
  const float x = ctx.mmu.read_f32(ax), y = ctx.mmu.read_f32(ay);
  const bool blend = s_between || s_guide_draw;
  bool again = false;
  if (blend && (!s_guide_draw || !GuideCheck())) {  // (NWII_GUIDECHECK: the in-between draw kept it already)
    again = s_guide_draw ? s_pane_next.count(item) > 0 : !s_pane_draw.insert(item).second;  // (each of a tick's draws places it)
    if (!again) s_pane_next[item] = {x, y, s_tick};
  }
  const uint32_t base = ctx.mmu.read32(kPlates);
  const bool pet = base && item >= base + kPlateItem && (item - base - kPlateItem) % kPlateStride == 0;
  const uint32_t index = pet ? (item - base - kPlateItem) / kPlateStride : 0;
  auto now = pet ? s_plate_now.find(index) : s_plate_now.end();
  // between the whole pixels: the unrounded place + the pixels the game pushed the plate
  float rx = 0, ry = 0;
  // (the place is this tick's while no more swaps than a tick's pictures have passed since: with four
  // pictures a tick the real draw came 4 swaps after it, and 2 - right for two - left it on the game's
  // whole pixels while the in-between ones weren't: a still pet's plate and name shook by a pixel)
  if (SmoothPlates() && now != s_plate_now.end() && now->second.at_ok && s_swaps - now->second.swap <= (uint64_t)s_pics + 1) {
    PlateWorld &w = now->second;
    const float d[2] = {x - w.at[0], y - w.at[1]};
    if (std::fabs(d[0]) < 100 && std::fabs(d[1]) < 100) {
      // (the game cuts the place to whole pixels from the top-left: x down, y - which runs up
      // here - up; so x - unrounded is in (-1, 0], y's in [0, 1), plus the push. The push is kept
      // while it fits, so that a place right on a pixel doesn't flip it.)
      if (w.push_tick != s_tick) {
        const bool last = w.pushed && w.push_tick + 1 == s_tick;
        for (int c = 0; c < 2; ++c) w.push_was[c] = last ? w.push[c] : NAN;
        w.push_tick = s_tick;
      }
      const float e[2] = {d[0] - w.push[0], d[1] - w.push[1]};
      if (!w.pushed || e[0] < -1.01f || e[0] > 0.01f) w.push[0] = std::ceil(d[0] - 1e-3f);
      if (!w.pushed || e[1] > 1.01f || e[1] < -0.01f) w.push[1] = std::floor(d[1] + 1e-3f);
      w.pushed = true;
      // (a pushed plate keeps the game's pixels on that axis: the game holds it at its distance
      // from the other plate while the pet moves under it)
      rx = w.push[0] == 0 ? -d[0] : 0.f, ry = w.push[1] == 0 ? -d[1] : 0.f;
      if (plog) std::printf("[PLATE] t%llu plate %u: game (%.1f %.1f), unrounded (%.3f %.3f), pushed (%.0f %.0f)\n",
                            (unsigned long long)s_tick, index, x, y, w.at[0], w.at[1], w.push[0], w.push[1]);
    } else w.pushed = false;
  }
  float mx = x + rx, my = y + ry;  // the in-between picture's place
  bool done = false;
  if (blend && !again && pet && s_main_view_now.tick == s_tick && now != s_plate_now.end() && now->second.tick == s_tick) {
    auto was = s_plate_was.find(index);
    // (the game places plates before it moves the camera: with last tick's view - so this tick's
    // place is last tick's view, and the halfway one halfway between the two before)
    float cur[12], proj[16], mid_view[12], mid_p[3], a[2], b[2];
    MainCamera(ctx, cur, proj);
    const bool views = s_main_view_was.tick + 1 == s_tick && s_main_view_was2.tick + 2 == s_tick;
    const float *view = views ? s_main_view_was.v : cur;
    const bool moved = was != s_plate_was.end() && was->second.tick + 1 == s_tick;
    for (int c = 0; c < 3; ++c) mid_p[c] = moved ? Lerp(was->second.p[c], now->second.p[c]) : now->second.p[c];
    if (!views || !Blend(s_main_view_was2.v, s_main_view_was.v, mid_view)) std::copy(view, view + 12, mid_view);
    if (Project(view, proj, now->second.p, a) && Project(mid_view, proj, mid_p, b) && std::fabs(b[0] - a[0]) < 200 &&
        std::fabs(b[1] - a[1]) < 200) {
      mx += b[0] - a[0], my += b[1] - a[1];
      const PlateWorld &w = now->second;  // (a push that is sliding: halfway too)
      if (SmoothPlates() && w.push_tick == s_tick && std::isfinite(w.push_was[0]) && std::fabs(w.push[0] - w.push_was[0]) <= 8 &&
          std::fabs(w.push[1] - w.push_was[1]) <= 8)
        mx -= (1 - s_alpha) * (w.push[0] - w.push_was[0]), my -= (1 - s_alpha) * (w.push[1] - w.push_was[1]);
      done = true;
    }
  }
  if (blend && !again && !done) {
    auto p = s_pane_prev.find(item);
    if (p != s_pane_prev.end() && p->second.tick + 1 == s_tick) {
      const float dx = x - p->second.x, dy = y - p->second.y;
      if (std::isfinite(dx + dy) && std::fabs(dx) <= 200 && std::fabs(dy) <= 200) mx -= (1 - s_alpha) * dx, my -= (1 - s_alpha) * dy;
    }
  }
  const float px = s_between ? mx : x + rx, py = s_between ? my : y + ry;  // this draw's place
  shift[0] = px - x, shift[1] = py - y, shift[2] = mx - x, shift[3] = my - y;
  if (Log() && s_between) std::printf("[GAMEINTERP] t%llu nameplate item %08x: (%.1f %.1f) in-between (%.1f %.1f)%s\n", (unsigned long long)s_tick, item, x,
                         y, mx, my, done ? " projected" : "");
  return true;
}

// 0x8007896C (draws the nw4r::ef effects - Finn's orb, sparkles - with the main camera's view from
// 0x800530E8, not through a render list's view load), pre-hook: in the in-between draw the
// renderer's camera correction was whatever the scene before had left - often none - so effects
// were drawn halfway along their own motion under this tick's camera: while the camera panned the
// orb stepped unevenly (2/3 then 1/3 of a tick) and its overlapping glows parted (it shrank for a
// picture). They now get the main camera's own correction. NWII_GI_NOEFFECTCORR=1: as before.
bool nwii_call_game(CPUContext &ctx, uint32_t fn, uint32_t r3, uint32_t r4);  // ap_menumouse.cpp
// Guided: the effects drawn twice - as they are halfway for the in-between picture alone, then as
// they are for the real one (CP 0xF9, renderer_gl.cpp): a particle's halfway place, size and colour
// are no matrix, so the renderer had nothing to make its in-between picture from (Finn's sparkles
// stood still between ticks on the Steam Deck). A native hook on the effects' draw (0x8007896C),
// before its pre-hook AP_EffectDraw: true = drawn, the game's own call skipped.
// NWII_GUIDE_FXONCE=1: drawn once, as before.
void LayerOnly(CPUContext &ctx, uint32_t v) {
  ctx.mmu.write8(0xCC008000, 0x08), ctx.mmu.write8(0xCC008000, 0xF9), ctx.mmu.write32(0xCC008000, v);
}
bool FxTwice(CPUContext &ctx) {
  // (NWII_GAMEINTERP_LOG: how often and how long, every 30 ticks)
  struct Cost { uint64_t tick = 0; int calls = 0; double ms = 0; size_t mtx = 0, words = 0; };
  static Cost cost;
  const auto t0 = std::chrono::steady_clock::now();
  struct Done { Cost &c; std::chrono::steady_clock::time_point t; bool on; ~Done() { if (on) c.ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); } };
  if (cost.tick != s_tick) {
    if (Log() && cost.tick % 30 == 0 && cost.calls)
      std::printf("[GUIDE] effects drawn twice: %d calls, %.2f ms (tick %llu; %zu matrices, %zu words)\n", cost.calls, cost.ms, (unsigned long long)cost.tick, cost.mtx, cost.words);
    cost = Cost{s_tick};
  }
  static bool inside = false;
  Done done{cost, t0, !inside && s_guide_draw};
  if (!inside && s_guide_draw) ++cost.calls, cost.mtx = s_fx_mtx_mid.size(), cost.words = s_fx_mid.size();
  static const bool nofx = std::getenv("NWII_NOFXDRAW") != nullptr;  // (tests: the effects not drawn at all)
  if (nofx) return true;
  static const bool once = std::getenv("NWII_GUIDE_FXONCE") != nullptr;
  if (Log() && s_tick % 30 == 0 && !inside)
    std::printf("[GUIDE] effects draw: guided %d, %zu particle words, %zu emitter matrices halfway\n", s_guide_draw, s_fx_mid.size(), s_fx_mtx_mid.size());
  if (inside || !s_guide_draw || once || (s_fx_mid.empty() && s_fx_mtx_mid.empty())) return false;
  // (the in-between pass: the particles' and the emitters' halfway values in place, as for the
  // game's own in-between draw; then all put back)
  std::vector<uint32_t> real(s_fx_mid.size());
  for (size_t i = 0; i < s_fx_mid.size(); ++i) real[i] = ctx.mmu.read32(s_fx_mid[i].addr), ctx.mmu.write32(s_fx_mid[i].addr, s_fx_mid[i].v);
  std::vector<FxMtx> real_m(s_fx_mtx_mid.size());
  for (size_t i = 0; i < s_fx_mtx_mid.size(); ++i) {
    real_m[i].addr = s_fx_mtx_mid[i].addr;
    ReadM(ctx, real_m[i].addr, real_m[i].m, 12);
    WriteM(ctx, s_fx_mtx_mid[i].addr, s_fx_mtx_mid[i].m, 12);
  }
  inside = true;
  LayerOnly(ctx, 1);
  const bool back = nwii_call_game(ctx, ctx.pc, ctx.gpr[3], ctx.gpr[4]);
  for (size_t i = real_m.size(); i-- > 0;) WriteM(ctx, real_m[i].addr, real_m[i].m, 12);
  for (size_t i = s_fx_mid.size(); i-- > 0;) ctx.mmu.write32(s_fx_mid[i].addr, real[i]);
  if (!back) {  // (it didn't come back: the game draws them as ever, for both pictures)
    LayerOnly(ctx, 0);
    inside = false;
    return false;
  }
  LayerOnly(ctx, 2);
  const bool back2 = nwii_call_game(ctx, ctx.pc, ctx.gpr[3], ctx.gpr[4]);
  LayerOnly(ctx, 0);
  inside = false;
  return back2;
}
using NativeHook = bool (*)(CPUContext &);
void nwii_native_hook(uint32_t addr, NativeHook fn);  // core/script.cpp
// (also 0x8004E9A0: effects drawn as one of the frame's 2D layers' steps (from 0x8024C9B4) - Finn's
// orb among them: its in-between picture had it at its real place, moved with the camera alone, a
// second orb a little behind the first)
// The scene's own effects (0x8007896C: fountains, smoke, Finn's sparkle trail...) are drawn once: twice
// cost the Steam Deck a draw per particle again (+13% draws outdoors, ~20 us each there) for their
// size and fade; their places still come halfway with their emitters' matrices.
// NWII_GUIDE_FXALL=1: those drawn twice too.
// 0x8021A244, the first call after the frame function's Draw: the real picture's commands are all there
bool AfterDraw(CPUContext &) {
  if (s_blend_real) FinishBlend();
  return false;
}
const bool s_blend_hooked = (nwii_native_hook(0x8021A244, AfterDraw), true);
const bool s_fx_hooked = (nwii_native_hook(0x8004E9A0, FxTwice),
                          std::getenv("NWII_GUIDE_FXALL") ? nwii_native_hook(0x8007896C, FxTwice) : void(), true);
// Guided: a string growing or shrinking (a sub-tab's label as its tab comes up) drawn twice the same
// way - its halfway growth for the in-between picture, then as it is. The queued-string draw
// (0x80051878) takes the growth in r5, r6 (the entry's +0x1C, +0x20); its pre-hook AP_TextEntry
// runs for both (the in-between offset of a string that also moves).
bool TextTwice(CPUContext &ctx) {
  static bool inside = false;
  static const bool once = std::getenv("NWII_GUIDE_FXONCE") != nullptr;
  if (inside || !s_guide_draw || once) return false;
  auto it = s_text_size_mid.find(ctx.gpr[4]);
  if (it == s_text_size_mid.end() || it->second.tick != s_tick) return false;
  const uint32_t r5 = ctx.gpr[5], r6 = ctx.gpr[6];
  inside = true;
  LayerOnly(ctx, 1);
  ctx.gpr[5] = (uint32_t)it->second.gx, ctx.gpr[6] = (uint32_t)it->second.gy;
  const bool back = nwii_call_game(ctx, ctx.pc, ctx.gpr[3], ctx.gpr[4]);
  ctx.gpr[5] = r5, ctx.gpr[6] = r6;
  if (!back) {
    LayerOnly(ctx, 0);
    inside = false;
    return false;
  }
  LayerOnly(ctx, 2);
  const bool back2 = nwii_call_game(ctx, ctx.pc, ctx.gpr[3], ctx.gpr[4]);
  LayerOnly(ctx, 0);
  inside = false;
  return back2;
}
const bool s_text_hooked = (nwii_native_hook(0x80051878, TextTwice), true);
// NWII_TEXCALLER=<physical address> (a test): who loads that texture (GXLoadTexObj, 0x8027B330: r3
// the texture object, its image at +0x0C as address >> 5) - the return addresses up the stack, each once
bool TexCaller(CPUContext &ctx) {
  static const uint32_t want = std::getenv("NWII_TEXCALLER") ? (uint32_t)std::strtoul(std::getenv("NWII_TEXCALLER"), nullptr, 16) : 0;
  if ((ctx.mmu.read32(ctx.gpr[3] + 0x0C) & 0xFFFFFF) != (want >> 5 & 0xFFFFFF)) return false;
  static std::set<std::string> seen;
  char b[256];
  int o = std::snprintf(b, sizeof b, "lr %08x", ctx.lr);
  uint32_t sp = ctx.gpr[1];
  for (int k = 0; k < 8 && sp > 0x80000000u && sp < 0x81800000u && o < 230; ++k) {
    sp = ctx.mmu.read32(sp);
    if (sp < 0x80000000u || sp >= 0x81800000u) break;
    o += std::snprintf(b + o, sizeof b - o, " < %08x", ctx.mmu.read32(sp + 4));
  }
  if (seen.insert(b).second) std::printf("[TEXCALLER] %s\n", b);
  return false;
}
const bool s_texcaller_hooked = (std::getenv("NWII_TEXCALLER") ? nwii_native_hook(0x8027B330, TexCaller) : void(), true);
extern "C" void AP_EffectDraw(CPUContext &ctx) {
  static const bool off = std::getenv("NWII_GI_NOEFFECTCORR") != nullptr;
  if (!(s_between || s_guide_draw) || off) return;
  const float *was = s_main_view_was.v, *to = s_main_view_now.v;
  float mid[12], c[12];
  if (s_main_view_was.tick + 1 != s_main_view_now.tick || s_main_view_now.tick != s_tick || !Blend(was, to, mid) || !Rigid(to)) {
    SendCorr(ctx, nullptr);
    return;
  }
  // c = mid * to^-1 (to rigid: inverse [R^T | -R^T t]), as for the scenes' views (guided: s_tick
  // is already this tick's)
  for (int r = 0; r < 3; ++r) {
    for (int col = 0; col < 3; ++col)
      c[4 * r + col] = mid[4 * r] * to[4 * col] + mid[4 * r + 1] * to[4 * col + 1] + mid[4 * r + 2] * to[4 * col + 2];
    c[4 * r + 3] = mid[4 * r + 3] - (c[4 * r] * to[3] + c[4 * r + 1] * to[7] + c[4 * r + 2] * to[11]);
  }
  SendCorr(ctx, c, s_guide_draw);
}

// 0x80302688 (loads a matrix into an engine slot: r4 slot, r5 the matrix), from AP_Wide2D's
// pre-hook: in the in-between draw, a view load sends its correction (or clears it)
void AP_GameInterpSlot(CPUContext &ctx) {
  static const long s0log = std::getenv("NWII_GI_SLOT0LOG") ? std::atol(std::getenv("NWII_GI_SLOT0LOG")) : -1;
  if (s_between && (long)s_tick == s0log && ctx.gpr[4] == 0)  // (reverse-engineering aid)
    std::printf("[SLOT0] lr %08x mtx %08x t(%.2f %.2f %.2f) caller-of-caller %08x\n", ctx.lr, ctx.gpr[5], ctx.mmu.read_f32(ctx.gpr[5] + 12),
                ctx.mmu.read_f32(ctx.gpr[5] + 28), ctx.mmu.read_f32(ctx.gpr[5] + 44), ctx.mmu.read32(ctx.mmu.read32(ctx.gpr[1]) + 4));
  static const bool nocorr = std::getenv("NWII_GI_NOCORR") != nullptr;  // (experiments)
  if (!(s_between || s_guide_draw) || ctx.gpr[4] != kViewSlot || nocorr) return;
  auto it = s_corr.find(ctx.gpr[5]);
  if (Log() && s_tick % 30 == 0)
    std::printf("[GAMEINTERP] view load %08x lr %08x: %s\n", ctx.gpr[5], ctx.lr, it != s_corr.end() ? "corrected" : "no correction");
  SendCorr(ctx, it != s_corr.end() ? it->second.m : nullptr, s_guide_draw);
}

