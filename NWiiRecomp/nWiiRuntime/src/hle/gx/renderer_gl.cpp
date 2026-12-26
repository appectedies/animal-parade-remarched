#include <SDL.h>
#include "runtime/host.h"
#include "runtime/user_settings.h"
#include "runtime/cpu_context.h"
#include "runtime/gx/fifo_parser.h"
#include "runtime/gx/vertex_emit.h"
#include "runtime/gx/mesh_cache.h"
#include "runtime/gx/renderer.h"
#include "runtime/gx/tev_shader_gen.h"
#include "runtime/gx_state.h"
#include "runtime/config.h"
#include "runtime/texture_cache_gl.h"
#include "runtime/hires_textures.h"
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <spng.h>
#include <ctime>
#include <filesystem>
#include <thread>
#include <array>
#include <chrono>
#include <atomic>
#include <cmath>
#include <cstring>
#include <glad/glad.h>
#include <memory>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <vector>
#include <set>
#include <string>

namespace nwii::runtime {
extern MMU *g_mmu;
extern CPUContext *g_ctx_ptr;
} // namespace nwii::runtime

void GX_GetClearColor(unsigned char rgba[4]);

GLuint g_efb_depth_tex = 0;  // EFB depth texture (core/main.cpp)
namespace nwii::runtime::hle { extern uint64_t nwii_tex_objects_gen; }  // texture_cache_gl.cpp
bool nwii_widescreen();  // (below)
void nwii_camera_out();  // (below: the camera is out - ap_menumouse.cpp)
void nwii_forget_tex_mode(GLuint tex);  // below: a texture's parameters were set elsewhere

// performance capture (core/prof.cpp, F9)
void nwii_perf_frame(double t, unsigned draws, uint64_t parse_us, uint64_t render_us);
bool nwii_hitch_on();                              // core/prof.cpp: the hitch capture is on
void nwii_hitch_event(const std::string &what);    // ...an event for it
std::string nwii_perf_take_shot();
extern std::atomic<uint64_t> g_stat_parse_us;
extern uint64_t g_stat_draws, g_stat_render_us;  // hle/gx.cpp

// Anti-aliasing (settings: [graphics] msaa, NWII_MSAA): the EFB's samples - 0 when off, or when the
// graphics card can't (multisampled textures that many, GL_ARB_sample_shading for the alpha test's
// coverage). Read once, on the GL thread.
uint64_t nwii_input_reads();  // ap_kpad.cpp
int nwii_msaa_samples() {
  static const int n = [] {
    const int want = nwii::runtime::settings::Msaa();
    if (want < 2 || !glad_glGetStringi) return 0;
    GLint mc = 0, md = 0, ext = 0;
    glGetIntegerv(GL_MAX_COLOR_TEXTURE_SAMPLES, &mc);
    glGetIntegerv(GL_MAX_DEPTH_TEXTURE_SAMPLES, &md);
    glGetIntegerv(GL_NUM_EXTENSIONS, &ext);
    bool shading = false;
    for (GLint i = 0; i < ext && !shading; ++i)
      shading = !std::strcmp((const char *)glGetStringi(GL_EXTENSIONS, i), "GL_ARB_sample_shading");
    int v = want;
    while (v > 1 && (v > mc || v > md)) v /= 2;
    if (!shading || v < 2) {
      std::printf("[GL] anti-aliasing %dx asked for, not possible here (%s); off\n", want, shading ? "too many samples" : "no GL_ARB_sample_shading");
      return 0;
    }
    std::printf("[GL] anti-aliasing %dx (alpha to coverage)\n", v);
    return v;
  }();
  return n;
}

// Internal resolution: the EFB (and the render-to-texture copies and the captured frame) are
// drawn at N x the Wii's 640x480, N from the config's [graphics] internal_resolution (1-8,
// default 1) or NWII_SCALE. The game still works in 640x480 EFB coordinates; every rectangle
// that meets real pixels is multiplied by this.
// The display scale (the setting) is what the window is shown at; the EFB's (nwii_efb_scale) can
// be raised for a while - twice it while the camera is out, for sharper photos (UpdateCameraBoost) -
// and is then scaled down into the display pictures.
int nwii_display_scale() {
  static const int s = [] {
    const char *e = std::getenv("NWII_SCALE");
    const int v = e ? std::atoi(e) : nwii::runtime::Config::get().internal_resolution;
    return v < 1 ? 1 : v > 8 ? 8 : v;
  }();
  return s;
}
static std::atomic<int> s_efb_scale_now{0};
int nwii_efb_scale() {
  const int v = s_efb_scale_now.load(std::memory_order_relaxed);
  return v ? v : nwii_display_scale();
}

// Frame interpolation ([graphics] frame_interpolation, NWII_INTERP=0/1): each game frame is
// also drawn halfway back towards the previous one, and the window shows that in-between frame
// first (see Interp* below). Needs a vertex shader that picks the layer it draws to; first
// called on the GL thread when the EFB is created (core/main.cpp).
bool nwii_present_thread_on();  // core/main.cpp: the window is shown from its own thread
bool nwii_guided_interp();      // hle/ap_gameinterp.cpp: renderer-built in-between pictures
int nwii_smooth_mode();         // hle/ap_gameinterp.cpp: 0 off (the in-game menu)

bool nwii_interp_on() {
  static const bool on = [] {
    const char *e = std::getenv("NWII_INTERP");
    if (!(e ? std::atoi(e) != 0 : nwii::runtime::Config::get().frame_interpolation)) return false;
    extern bool nwii_game_interp();  // hle/ap_gameinterp.cpp: the game draws its own in-between frames
    if (nwii_game_interp() && !nwii_guided_interp()) return false;
    if (!glad_glGetStringi) return false;  // no GL context (headless)
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; ++i)
      if (!std::strcmp((const char *)glGetStringi(GL_EXTENSIONS, i), "GL_ARB_shader_viewport_layer_array")) {
        std::printf("[GL] frame interpolation on\n");
        return true;
      }
    std::printf("[GL] frame interpolation needs GL_ARB_shader_viewport_layer_array; off\n");
    return false;
  }();
  return on;
}
GLuint g_efb_color_tex = 0;  // the EFB colour texture (a 2-layer array with interpolation)

// Widescreen ([graphics] widescreen, NWII_WIDESCREEN): the game's camera is patched to 16:9
// (config widescreen_patches) and draws its wider view into the usual 640-wide frame, which the
// window stretches to 16:9, as a Wii in 16:9 mode does. Its 2D (laid out for 4:3) would come out
// a third too wide, so each 2D element is narrowed to 3/4 about its own anchor - the position its
// matrix gives it - which keeps the HUD at the screen edges and nameplates over their owners;
// full-screen 2D (fades, the depth-of-field pass) stays full width.
// F10 (main.cpp): what the next two frames' 2D did, into widescreen-dump.txt in the current
// folder - for menus a script cannot reach. Counted down by the renderer's frames.
std::atomic<int> g_wide_dump{0};
std::atomic<bool> g_dump_key{false};  // F8 (core/main.cpp): dump the next frame
FILE *WideDumpFile() {
  static FILE *f = [] {
    FILE *o = std::fopen("widescreen-dump.txt", "a");
    if (o) std::fprintf(o, "=== widescreen dump\n");
    return o;
  }();
  return f;
}

namespace nwii::runtime::gx {
static double Elapsed();
// Only the frame's last pass - the 2D drawn into the picture itself - is narrowed: earlier passes
// end in copies to textures (shadows, lighting, layered menu pieces) and keep their shape.
// Each piece narrows about the anchor the game's hooks gave it (ap_widescreen.cpp, a tag in the
// command stream, CP 0xF0, in force from where it is written until the next): normalised screen
// x (-1..1). Kinds (tag bits 24-30):
//   0, untagged  the screen centre (the whole 640x480 layout keeps its shape, centred)
//   1            the anchor in the tag's low 16 bits (/8192): a layout's own place, a nameplate's
//                plate, the HUD's side pieces
//   2            toward the side the piece is on when it is at least low16/8192 off the centre
//                (the HUD's icons, one sprite at a time), else the centre
//   3            the piece's own origin (its matrix's x, or its centre): the world's sprites
// Earlier versions guessed anchors in the renderer (grouping touching pieces, last frame's
// rectangles, "is a menu showing"): nameplate letters came apart and the HUD's text left its
// panels whenever a pop-up showed.
int s_wide_pass = 0;              // texture copies so far this frame
// The kind's top bit (kWideStill, set with or without widescreen) marks the screen's own 2D
// (menus, HUD, text, models drawn flat): drawn with no in-between frame.
constexpr uint8_t kWideTagReg = 0xF0;
constexpr uint32_t kWideStill = 0x80000000u;
// Game-side interpolation (hle/ap_gameinterp.cpp): while the game draws an in-between frame, the
// camera correction (CP 0xF1 = 1 starts it, 0xF2 x 12 its 3x4 floats, 0xF1 = 0 clears it) moves
// every 3D vertex from this tick's camera to the halfway one (the game's display lists hold
// positions already in this tick's view space).
constexpr uint8_t kCamCorrReg = 0xF1, kCamCorrDataReg = 0xF2;
float s_cam_corr[12];
int s_cam_corr_n = 0;
bool s_cam_corr_on = false;
bool s_cam_corr_mid = false;  // (0xF1 = 2) for the in-between picture only: guided in-between pictures
uint32_t s_wide_tag = 0;
// The menus' highlight (CP 0xF7 = 1 (menus' layer) or 2 (pop-ups') from ap_widescreen.cpp before
// the layout CMN_000_select, 0 before other 2D): the screen rectangle of the first one of each kind
// drawn in each picture (normalised, y up, after widescreen's narrowing and the layout's
// viewport), for the mouse (hle/ap_menumouse.cpp: nwii_select_box)
// Guided in-between pictures: draws for one of the two pictures alone (CP 0xF9 = 1 the in-between
// one, 2 the real one, 0 both again). The game draws its effects twice in guided mode - once as
// they are halfway (particles moved, resized, faded halfway: nothing a matrix carries), once as
// they are (ap_gameinterp.cpp AP_EffectDraw). The other picture gets the draw's vertices all at
// one point behind the camera: nothing drawn.
constexpr uint8_t kLayerOnlyReg = 0xF9;
static int s_layer_only = 0;
// A picture's time (CP 0xFA, hle/ap_gameinterp.cpp, on a display that isn't a multiple of 60 Hz):
// written just before the copy that finishes it, kept with the picture for the presenting thread
// (core/main.cpp), which shows each at the refresh it was drawn for. Bit 31 set; below, the game
// tick it belongs to x 1024 (an in-between picture: the last tick plus how far it lies to this one).
constexpr uint8_t kStampReg = 0xFA;
static uint32_t s_stamp_next = 0;  // (for the next copy; 0: none)
constexpr uint8_t kSelectReg = 0xF7;  // (0xF8: the game-side in-between draw, used by the parser alone: fifo_parser.cpp TexSlide)
int s_sel_on = 0;               // the kind being drawn (1, 2; 3 the pop-ups' window; 4 a list's scroll arrow; 5 a number
                                // selector, updown_w), 0 none
bool s_sel_any[6], s_sel_done[6];
float s_sel_box[6][4];
std::mutex s_sel_mtx;
float g_sel_box[6][4];
bool g_sel_valid[6];
float s_win[4][4], g_win[4][4];  // the choice windows drawn (kind 3), each
// screen units per layout unit along x and y for each kind's highlight (its projection, widescreen's
// narrowing and the layout's viewport): turns the mouse's distance from it into layout units
float s_sel_scale[6][2], g_sel_scale[6][2];
// the lists' scroll arrows drawn (kind 4: CMN_000_scrollC), each
float s_arr[8][4], g_arr[8][4];
int s_arr_n = 0, g_arr_n = 0;
int s_win_n = 0, g_win_n = 0;
// this frame covers the screen with a narrowed full-screen picture (the map): the sides are
// blacked out at the XFB copy, as on a 4:3 screen
bool s_wide_cover = false;
// the run of touching pieces being drawn (the map's tiles, for s_wide_cover)
struct WideGroup { bool live; float x0, y0, x1, y1; } s_wide_group{false, 0, 0, 0, 0};
// The camera's photo (Harvest Moon: Animal Parade): the game draws the shot into the EFB's top-left
// 320 x 224, copies it to RAM as an RGBA8 texture and keeps that (its photo album, the save). EFB
// copies here stay on the GPU (render-to-texture), so the RAM the game kept was empty: black photos.
// For this copy (320 x 224 RGBA8) the picture is read back: written to RAM in the game's RGBA8
// tiles (4 x 4 texels, 32 bytes of A,R then 32 of G,B; scaled down from the internal resolution),
// and saved as a PNG at the internal resolution in the player's photo folder (settings: by default
// ~/Pictures/Animal Parade; or none) - a thread of its own.
// NWII_PHOTO=0: neither; NWII_PHOTO=ram: only the RAM.
void SavePhotoPng(std::vector<uint8_t> px, GLsizei dw, GLsizei dh, GLsizei out_w);
bool PhotoFromView();
void PhotoCopy(uint32_t dest, uint32_t w, uint32_t h, GLsizei dw, GLsizei dh, GLuint fbo) {
  static const char *mode = std::getenv("NWII_PHOTO");
  if (mode && !std::strcmp(mode, "0")) return;
  std::vector<uint8_t> px((size_t)dw * dh * 4);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
  glReadPixels(0, 0, dw, dh, GL_RGBA, GL_UNSIGNED_BYTE, px.data());  // (the texture's first row is the top)
  const uint32_t sx = (uint32_t)dw / w, sy = (uint32_t)dh / h;
  // RAM: averaged down to w x h, then tiled
  uint8_t *ram = g_mmu ? g_mmu->get_ptr(0x80000000u | dest) : nullptr;
  uint8_t *ram_end = g_mmu ? g_mmu->get_ptr((0x80000000u | dest) + w * h * 4 - 1) : nullptr;
  if (ram && ram_end == ram + w * h * 4 - 1 && sx >= 1 && sy >= 1) {
    auto texel = [&](uint32_t x, uint32_t y, int c) {
      uint32_t sum = 0;
      for (uint32_t j = 0; j < sy; ++j)
        for (uint32_t i = 0; i < sx; ++i) sum += px[(((size_t)(y * sy + j) * dw) + x * sx + i) * 4 + c];
      return (uint8_t)(sum / (sx * sy));
    };
    uint8_t *o = ram;
    for (uint32_t ty = 0; ty < h; ty += 4)
      for (uint32_t tx = 0; tx < w; tx += 4) {
        for (uint32_t k = 0; k < 16; ++k) o[2 * k] = 0xFF, o[2 * k + 1] = texel(tx + k % 4, ty + k / 4, 0);
        for (uint32_t k = 0; k < 16; ++k) o[32 + 2 * k] = texel(tx + k % 4, ty + k / 4, 1), o[33 + 2 * k] = texel(tx + k % 4, ty + k / 4, 2);
        o += 64;
      }
    std::printf("[PHOTO] %ux%u written to %08X\n", w, h, 0x80000000u | dest);
  }
  if (mode && !std::strcmp(mode, "ram")) return;
  // the PNG: the whole view the camera showed (kept each picture while the camera is out, its 3D
  // before the viewfinder's 2D: PhotoKeepView) - twice the photo's size each way at the same framing
  // (wider with widescreen); the view of the picture before the shot (the shot's own goes black)
  if (!PhotoFromView()) SavePhotoPng(std::move(px), dw, dh, 0);  // (no view kept: the photo itself)
}

// Saves a picture (RGBA, first row the top) as a PNG in the player's photo folder, on a thread;
// out_w: the width to stretch it to (widescreen: the 640-wide EFB shown 16:9), 0 = as it is
void SavePhotoPng(std::vector<uint8_t> px, GLsizei dw, GLsizei dh, GLsizei out_w) {
  std::string dir = nwii::runtime::settings::PhotoFolder();  // (the player's choice: "" = not saved)
  if (dir.empty()) return;
  std::thread([px = std::move(px), dw, dh, dir, out_w]() mutable {
    if (out_w > 0 && out_w != dw) {  // (each row stretched, linearly)
      std::vector<uint8_t> o((size_t)out_w * dh * 4);
      for (GLsizei y = 0; y < dh; ++y)
        for (GLsizei x = 0; x < out_w; ++x) {
          const float fx = std::max(0.f, (x + 0.5f) * dw / out_w - 0.5f);
          const GLsizei x0 = std::min<GLsizei>((GLsizei)fx, dw - 1), x1 = std::min<GLsizei>(x0 + 1, dw - 1);
          const float t = fx - x0;
          for (int c = 0; c < 4; ++c)
            o[((size_t)y * out_w + x) * 4 + c] =
                (uint8_t)std::lround(px[((size_t)y * dw + x0) * 4 + c] * (1 - t) + px[((size_t)y * dw + x1) * 4 + c] * t);
        }
      px.swap(o), dw = out_w;
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::time_t t = std::time(nullptr);
    char name[64];
    std::strftime(name, sizeof name, "/photo_%Y-%m-%d_%H-%M-%S", std::localtime(&t));
    // (a name of its own: two saved at once both found the same one free, and one wrote over the other)
    static std::mutex naming;
    std::unique_lock<std::mutex> own(naming);
    std::string path = dir + name;
    for (int n = 2; std::filesystem::exists(path + ".png"); ++n) path = dir + name + "_" + std::to_string(n);
    path += ".png";
    FILE *f = std::fopen(path.c_str(), "wb");
    own.unlock();
    for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
    spng_ctx *ctx = spng_ctx_new(SPNG_CTX_ENCODER);
    bool ok = false;
    if (ctx && f) {
      spng_set_png_file(ctx, f);
      spng_ihdr ihdr{};
      ihdr.width = (uint32_t)dw, ihdr.height = (uint32_t)dh, ihdr.bit_depth = 8, ihdr.color_type = SPNG_COLOR_TYPE_TRUECOLOR_ALPHA;
      spng_set_ihdr(ctx, &ihdr);
      ok = spng_encode_image(ctx, px.data(), px.size(), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE) == 0;
    }
    if (ctx) spng_ctx_free(ctx);
    if (f) std::fclose(f);
    std::printf("[PHOTO] %s %s (%dx%d)\n", ok ? "saved" : "could not save", path.c_str(), (int)dw, (int)dh);
  }).detach();
}

// The camera's whole view: while the camera is out (the game thread says so: nwii_camera_out), each
// picture's EFB 640 x 448 is copied (on the GPU) into s_view at the first draw of the screen's own
// 2D - the 3D and the game's lighting over it done, the viewfinder not yet drawn. A shot's PNG is
// made from it (the shot's own picture goes black: the view of the one before).
std::atomic<uint32_t> g_camera_out{0};  // (SDL ticks of the last camera read)
float s_persp_min_now = 1e30f, s_persp_min_prev = 1e30f;
// the camera's widened lens (hle/ap_menumouse.cpp ViewHook): the projection value made from it and
// its factor, the last few (the renderer draws a picture or two behind the game)
struct LensWide { float p2 = 0, k = 1; };
LensWide s_lens_wide[8];
std::mutex s_lens_mtx;  // (the widest perspective this / last picture: |p2|)
std::atomic<bool> g_viewfinder_hidden{std::getenv("NWII_VIEWFINDER") && !std::strcmp(std::getenv("NWII_VIEWFINDER"), "hidden")};  // (NWII_VIEWFINDER=hidden: from the start - tests)  // (the player's toggle: the screen's 2D not drawn while the camera is out)
GLuint s_view_tex = 0, s_view_fbo = 0;
GLsizei s_view_w = 0, s_view_h = 0;
bool s_view_ok = false;
// (signed: the time kept is made odd, so it can be a millisecond ahead - unsigned, that read as long
// ago, and the camera's resolution was switched back and forth, the picture cleared each time)
bool CameraOut() { const uint32_t t = g_camera_out.load(); return t && (int32_t)(SDL_GetTicks() - t) < 500; }
static GLuint EfbRead(GLint efb);  // (below: the anti-aliased EFB's resolved framebuffer)
void PhotoKeepView() {
  const GLint S = nwii_efb_scale();
  const GLsizei w = 640 * S, h = 448 * S;
  GLint efb = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &efb);
  if (!s_view_fbo) glGenFramebuffers(1, &s_view_fbo), glGenTextures(1, &s_view_tex);
  if (w != s_view_w || h != s_view_h) {
    glBindTexture(GL_TEXTURE_2D, s_view_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    nwii_forget_tex_mode(s_view_tex);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_view_fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s_view_tex, 0);
    s_view_w = w, s_view_h = h;
  }
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_view_fbo);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, EfbRead(efb));
  GLboolean sc = glIsEnabled(GL_SCISSOR_TEST);
  glDisable(GL_SCISSOR_TEST);
  glBlitFramebuffer(0, (480 - 448) * S, w, 480 * S, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  if (sc) glEnable(GL_SCISSOR_TEST);
  static const bool dbg = std::getenv("NWII_PHOTODBG") != nullptr;
  if (dbg) {
    uint8_t a[4] = {}, b[4] = {};
    glBindFramebuffer(GL_READ_FRAMEBUFFER, EfbRead(efb));
    glReadPixels(320 * S, 240 * S, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, a);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, s_view_fbo);
    glReadPixels(320 * S, 224 * S, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, b);
    GLint rb = 0, samples = 0;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, EfbRead(efb));
    glGetIntegerv(GL_SAMPLES, &samples);
    std::printf("[PHOTODBG] %.2f s efb fbo %d samples %d centre %u,%u,%u view %u,%u,%u err %x\n", SDL_GetTicks() / 1000.0, efb, samples,
                a[0], a[1], a[2], b[0], b[1], b[2], glGetError());
    (void)rb;
  }
  glBindFramebuffer(GL_FRAMEBUFFER, efb);
  s_view_ok = true;
}
bool PhotoFromView() {
  if (!s_view_ok || !CameraOut()) return false;
  const GLsizei w = s_view_w, h = s_view_h;
  std::vector<uint8_t> px((size_t)w * h * 4), flip((size_t)w * h * 4);
  GLint efb = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &efb);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, s_view_fbo);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
  glBindFramebuffer(GL_FRAMEBUFFER, efb);
  for (GLsizei y = 0; y < h; ++y) std::memcpy(&flip[(size_t)y * w * 4], &px[(size_t)(h - 1 - y) * w * 4], (size_t)w * 4);
  const GLsizei out_w = nwii_widescreen() ? (GLsizei)std::lround(h * 16.0 / 9.0) : 0;
  std::printf("[PHOTO] the camera's view %dx%d%s\n", (int)w, (int)h, out_w ? " (widescreen: stretched to 16:9)" : "");
  SavePhotoPng(std::move(flip), w, h, out_w);
  return true;
}

void WideEndFrame() {
  s_wide_group.live = false;
  {
    std::lock_guard<std::mutex> l(s_sel_mtx);
    std::memcpy(g_sel_valid, s_sel_any, sizeof g_sel_valid);
    std::memcpy(g_sel_box, s_sel_box, sizeof g_sel_box);
    std::memcpy(g_sel_scale, s_sel_scale, sizeof g_sel_scale);
    if (s_sel_on == 3 && s_sel_any[3] && s_win_n < 4) std::memcpy(s_win[s_win_n++], s_sel_box[3], sizeof s_win[0]);
    std::memcpy(g_win, s_win, sizeof g_win);
    g_win_n = s_win_n;
    if (s_sel_on == 4 && s_sel_any[4] && s_arr_n < 8) std::memcpy(s_arr[s_arr_n++], s_sel_box[4], sizeof s_arr[0]);
    std::memcpy(g_arr, s_arr, sizeof g_arr);
    g_arr_n = s_arr_n;
  }
  s_win_n = 0, s_arr_n = 0;
  s_sel_on = 0;
  for (int k = 0; k < 6; ++k) s_sel_any[k] = s_sel_done[k] = false;
  {
    // NWII_WIDEDUMP=<s>: as F10, at s seconds (for scripted runs); r<n>: once the controller has
    // been read n times (a replayed route's moment, as NWII_SHOTREADS)
    static const char *wd = std::getenv("NWII_WIDEDUMP");
    static const bool by_reads = wd && wd[0] == 'r';
    static const double at = wd ? std::atof(wd + (by_reads ? 1 : 0)) : -1.0;
    static bool done = false;
    if (at >= 0 && !done && (by_reads ? (double)nwii_input_reads() >= at : Elapsed() >= at)) done = true, g_wide_dump = 2;
  }
  if (g_wide_dump.load() > 0 && --g_wide_dump == 0 && WideDumpFile()) std::fflush(WideDumpFile());
  else if (g_wide_dump.load() > 0 && WideDumpFile()) std::fprintf(WideDumpFile(), "--- frame end\n");
  s_wide_pass = 0;
}
}
bool nwii_widescreen() {
  static const bool on = [] {
    const char *e = std::getenv("NWII_WIDESCREEN");
    return e ? std::atoi(e) != 0 : nwii::runtime::Config::get().widescreen;
  }();
  return on;
}

// Reads a rectangle of the bound read framebuffer given in EFB pixels (bottom-left origin) as
// w x h pixels: at a higher internal resolution it is first scaled down, so screenshots and the
// debug tools see 640x480 images whatever the scale.
void nwii_read_efb_pixels(int x, int y, int w, int h, GLenum fmt, void *out) {
  // (the EFB at its own scale; the display pictures at the display's)
  GLint att = 0;
  glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &att);
  const int S = (GLuint)att == ::g_efb_color_tex ? nwii_efb_scale() : nwii_display_scale();
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  if (S == 1) {
    glReadPixels(x, y, w, h, fmt, GL_UNSIGNED_BYTE, out);
    return;
  }
  static GLuint fbo = 0, tex = 0;
  static int tw = 0, th = 0;
  if (!fbo) { glGenFramebuffers(1, &fbo); glGenTextures(1, &tex); }
  GLint src = 0, draw = 0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &src);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  if (w > tw || h > th) {
    tw = std::max(tw, w); th = std::max(th, h);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
  }
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
  glBlitFramebuffer(x * S, y * S, (x + w) * S, (y + h) * S, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
  glReadPixels(0, 0, w, h, fmt, GL_UNSIGNED_BYTE, out);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, src);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
}

namespace nwii::runtime::gx {

static bool gx_trace() {
  static bool t = std::getenv("NWII_GXTRACE") != nullptr;
  return t;
}

struct GLShader {
  GLuint id;
  GLint uTex[8];
  GLint uTexM[8];  // frame interpolation: the in-between twins (units 8-15)
  GLint uTexMtx[8];
  GLint uTcMidOff;  // (guided: the in-between layer's texture coordinate offsets)
  GLint uTevKColor;
  GLint uTevColor;
  GLint uProjMtx;
  GLint uMatColor, uAmbColor, uChanCtrl;
  GLint uLightCol, uLightPos, uLightDir, uLightCosAtt, uLightDistAtt;
  GLint uFog = -1, uFogColor = -1;
};
static std::unordered_map<uint64_t, GLShader> s_shader_cache;

uint64_t g_stat_hash0 = 0;
uint64_t g_stat_shaders = 0;

using BatchVertex = GPUVertex;  // layout: runtime/gx_command.h

// Merged draws waiting to be drawn, in a compact layout: each vertex is the first
// 10 + 3 * s_batch_nt floats of a GPUVertex (position, colour, normal, then only the texture
// coordinates the draw's shader reads). The full 136-byte vertex was mostly unused texcoord
// slots, copied into this buffer and again into the upload. NWII_FULLVERTEX=1 keeps all 8.
// (grow() leaves new room uninitialised: a std::vector zeroed it or checked capacity per vertex)
// NWII_RINGDIRECT=1: a batch is built straight in the persistent vertex ring (RingBegin: the rest
// of the ring's current quarter) instead of here and copied over at the flush (~9% of the
// renderer's thread at 165 Hz offscreen, where building in place was ~12% faster a picture). Off
// by default: on a real screen (NVIDIA, 2026-12-21) writing into the ring made the vertex
// conversion slower than the copy it saved - that memory is likely uncached there. Only a batch
// outgrowing the room moves to the heap.
static float *RingBegin(size_t &room);
struct BatchBuf {
  std::unique_ptr<float[]> mem;
  size_t n = 0, cap = 0;
  float *ring = nullptr;  // the batch's place in the vertex ring, or null: in mem
  size_t ring_room = 0;   // floats there
  float *grow(size_t k) {
    if (n == 0 && !ring) ring = RingBegin(ring_room);
    if (ring) {
      if (n + k <= ring_room) {
        float *d = ring + n;
        n += k;
        return d;
      }
      if (cap < n) cap = n, mem.reset(new float[cap]);
      std::memcpy(mem.get(), ring, n * sizeof(float));  // (a read from the GPU's memory: rare)
      ring = nullptr;
    }
    if (n + k > cap) {
      cap = std::max(cap * 2, n + k + 65536);
      std::unique_ptr<float[]> m(new float[cap]);
      if (n) std::memcpy(m.get(), mem.get(), n * sizeof(float));
      mem = std::move(m);
    }
    float *d = mem.get() + n;
    n += k;
    return d;
  }
  size_t size() const { return n; }
  bool empty() const { return n == 0; }
  const float *data() const { return ring ? ring : mem.get(); }
  void clear() { n = 0, ring = nullptr; }
};
static BatchBuf s_batch;
static int s_batch_nt = 8;
// With frame interpolation each vertex also carries its in-between position (3 floats, last).
static bool Interp() { static const bool on = nwii_interp_on(); return on; }

// ---- Anti-aliasing (nwii_msaa_samples). With it the game draws into a multisampled EFB (s_ms_fbo:
// colour and depth, two layers with interpolation); the EFB textures core/main.cpp made
// (g_efb_color_tex, g_efb_depth_tex, its framebuffer s_res_main) hold the resolved picture, and
// everything that reads the EFB - texture and XFB copies, depth copies, the in-between layer, the
// photos - reads them (EfbRead / MsaaResolve: resolved when anything was drawn or cleared since).
static int MsaaN() { static const int n = nwii_msaa_samples(); return n; }
static bool MsaaOn() { return MsaaN() > 1; }
static GLuint s_ms_fbo = 0, s_ms_color = 0, s_ms_depth = 0, s_ms_read[2] = {}, s_res_draw[2] = {}, s_res_main = 0;
static GLsizei s_ms_w = 0, s_ms_h = 0;
static bool s_ms_dirty = true;
// (a read of part of the EFB - the game's texture copies, many a picture: ~20, together ~8 whole
// EFBs in town - resolves just that part, of just the layer and the buffer (colour or depth) it
// reads: whole resolves of both layers, colour and depth, cost a weak GPU ~20 ms a picture at 4x.
// MsaaWant gives the part for the next resolve, in EFB pixels at the internal scale, GL's bottom-up
// rows; s_ms_done is the part of each layer and buffer resolved since the last draw, so a second
// read of the same copy doesn't resolve it again)
static GLint s_ms_want[4], s_ms_done[2][2][4];  // ([layer][0 colour / 1 depth])
static int s_ms_want_layer = 0, s_ms_want_buf = 0;
static bool s_ms_want_on = false, s_ms_done_on[2][2] = {};
static void MsaaWant(GLint x0, GLint y0, GLint x1, GLint y1, int layer, bool depth) {
  s_ms_want[0] = std::min(x0, x1), s_ms_want[1] = std::min(y0, y1), s_ms_want[2] = std::max(x0, x1), s_ms_want[3] = std::max(y0, y1);
  s_ms_want_layer = layer & 1, s_ms_want_buf = depth ? 1 : 0, s_ms_want_on = true;
}
static void EfbDirty() { s_ms_dirty = true, std::memset(s_ms_done_on, 0, sizeof s_ms_done_on); }
static void MsaaEnsure() {
  const GLsizei w = 640 * nwii_efb_scale(), h = 480 * nwii_efb_scale();
  if (!MsaaOn() || (s_ms_fbo && w == s_ms_w && h == s_ms_h)) return;
  GLint pd = 0, pr = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &pd), glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &pr);
  const bool arr = Interp();
  const int layers = arr ? 2 : 1, n = MsaaN();
  if (!s_ms_fbo) {
    glGenFramebuffers(1, &s_ms_fbo), glGenTextures(1, &s_ms_color), glGenTextures(1, &s_ms_depth);
    glGenFramebuffers(2, s_ms_read), glGenFramebuffers(2, s_res_draw);
  }
  const GLenum t = arr ? GL_TEXTURE_2D_MULTISAMPLE_ARRAY : GL_TEXTURE_2D_MULTISAMPLE;
  glBindTexture(t, s_ms_color);
  if (arr) glTexImage3DMultisample(t, n, GL_RGBA8, w, h, 2, GL_TRUE);
  else glTexImage2DMultisample(t, n, GL_RGBA8, w, h, GL_TRUE);
  glBindTexture(t, s_ms_depth);
  if (arr) glTexImage3DMultisample(t, n, GL_DEPTH_COMPONENT24, w, h, 2, GL_TRUE);
  else glTexImage2DMultisample(t, n, GL_DEPTH_COMPONENT24, w, h, GL_TRUE);
  glBindTexture(t, 0);
  glBindFramebuffer(GL_FRAMEBUFFER, s_ms_fbo);
  if (arr) glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, s_ms_color, 0), glFramebufferTexture(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, s_ms_depth, 0);
  else glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, t, s_ms_color, 0), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, t, s_ms_depth, 0);
  const GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  glClearColor(0, 0, 0, 1), glClearDepth(1.0), glDepthMask(GL_TRUE), glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glDisable(GL_SCISSOR_TEST);
  EfbDirty(), glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  for (int L = 0; L < layers; ++L) {
    glBindFramebuffer(GL_FRAMEBUFFER, s_ms_read[L]);
    if (arr) glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, s_ms_color, 0, L), glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, s_ms_depth, 0, L);
    else glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, t, s_ms_color, 0), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, t, s_ms_depth, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, s_res_draw[L]);
    if (arr) glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, ::g_efb_color_tex, 0, L), glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, ::g_efb_depth_tex, 0, L);
    else glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ::g_efb_color_tex, 0), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, ::g_efb_depth_tex, 0);
  }
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, pd), glBindFramebuffer(GL_READ_FRAMEBUFFER, pr);
  s_ms_w = w, s_ms_h = h, s_ms_dirty = true;
  std::printf("[GL] anti-aliasing EFB %dx%d, %d samples%s (status %x)\n", (int)w, (int)h, n, arr ? ", 2 layers" : "", st);
}
static uint64_t s_ms_resolves = 0;  // (NWII_RTIME: resolves per picture)
static double s_ms_area = 0;        // (...and how many whole EFBs they come to)
static void MsaaResolve() {
  const bool want = s_ms_want_on;
  s_ms_want_on = false;
  if (!MsaaOn() || !s_ms_fbo || !s_ms_dirty) return;
  const int layers = Interp() ? 2 : 1;
  GLint r[4] = {0, 0, s_ms_w, s_ms_h};
  int l0 = 0, l1 = layers;
  GLbitfield bits = GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT;
  if (want) {
    r[0] = std::clamp(s_ms_want[0], 0, s_ms_w), r[1] = std::clamp(s_ms_want[1], 0, s_ms_h);
    r[2] = std::clamp(s_ms_want[2], 0, s_ms_w), r[3] = std::clamp(s_ms_want[3], 0, s_ms_h);
    if (r[2] <= r[0] || r[3] <= r[1]) return;
    l0 = std::min(s_ms_want_layer, layers - 1), l1 = l0 + 1;
    const int bf = s_ms_want_buf;
    bits = bf ? GL_DEPTH_BUFFER_BIT : GL_COLOR_BUFFER_BIT;
    const GLint *d = s_ms_done[l0][bf];
    if (s_ms_done_on[l0][bf] && r[0] >= d[0] && r[1] >= d[1] && r[2] <= d[2] && r[3] <= d[3]) return;
  }
  ++s_ms_resolves;
  s_ms_area += (double)(r[2] - r[0]) * (r[3] - r[1]) / ((double)s_ms_w * s_ms_h) * (l1 - l0) / layers *
               (bits == (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT) ? 1.0 : 0.5);  // (in whole resolves)
  GLint pd = 0, pr = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &pd), glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &pr);
  const GLboolean sc = glIsEnabled(GL_SCISSOR_TEST);
  glDisable(GL_SCISSOR_TEST);
  for (int L = l0; L < l1; ++L) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, s_ms_read[L]), glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_res_draw[L]);
    glBlitFramebuffer(r[0], r[1], r[2], r[3], r[0], r[1], r[2], r[3], bits, GL_NEAREST);
  }
  if (sc) glEnable(GL_SCISSOR_TEST);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, pd), glBindFramebuffer(GL_READ_FRAMEBUFFER, pr);
  if (want) std::copy(r, r + 4, s_ms_done[l0][s_ms_want_buf]), s_ms_done_on[l0][s_ms_want_buf] = true;  // (the rest still to resolve)
  else s_ms_dirty = false;
}
// The framebuffer to read the EFB from: the resolved one when the multisampled one is given
static GLuint EfbRead(GLint efb) {
  if (MsaaOn() && s_ms_fbo && (GLuint)efb == s_ms_fbo) {
    MsaaResolve();
    return s_res_main;
  }
  return (GLuint)efb;
}
// At the start of each batch (core/main.cpp has bound its EFB framebuffer): drawing goes to the
// multisampled one
static void MsaaBegin() {
  if (!MsaaOn()) return;
  GLint cur = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &cur);
  if ((GLuint)cur != s_ms_fbo) s_res_main = (GLuint)cur;
  MsaaEnsure();
  glBindFramebuffer(GL_FRAMEBUFFER, s_ms_fbo);
}
// NWII_IPTEST=noinst|nomatch|notwin: switch one part off (cost experiments)
static bool IpTest(const char *what) {
  static const char *t = std::getenv("NWII_IPTEST");
  return t && std::strstr(t, what);
}
// ...and the in-between values of its first MidTexCoords() texture coordinates (texgen'd ones move
// with their texture matrices: the player's shadow is projected onto the ground this way)
// (only batches of draws with such texcoords carry them: the rest would just copy their texcoords)
static bool s_batch_midtc = false;
// ...and how far back each texture coordinate lies in the in-between layer (guided: a sliding
// texture, GXCommand::tc_mid_off; zero otherwise): a uniform, so a change starts a new batch
static float s_batch_tcoff[8][3] = {};
static size_t MidTexCoords() { return Interp() && s_batch_midtc ? (size_t)std::min(s_batch_nt, 4) : 0; }
static size_t BatchStride() { return 10 + 3 * (size_t)s_batch_nt + (Interp() ? 3 + 3 * MidTexCoords() : 0); }  // floats per vertex
static size_t BatchVerts() { return s_batch.size() / BatchStride(); }

// Texture coordinates the current state reads: the texgen count, or more if a TEV stage
// samples a coordinate past it (the renderer passes the raw vertex coordinate through there).
static int TexCoordsUsed() {
  static const bool full = std::getenv("NWII_FULLVERTEX") != nullptr;
  if (full) return 8;
  int n = (int)(g_state.xf[0x3F] & 0xF);
  for (int i = 0; i < g_state.numTevStages && i < 16; ++i)
    if (g_state.tevStages[i].texMap != 0xFF) n = std::max(n, g_state.tevStages[i].texCoord + 1);
  for (int j = 0; j < (int)((g_state.bp[0x00] >> 16) & 7) && j < 4; ++j)  // indirect stages' coordinates
    n = std::max(n, (int)((g_state.bp[0x27] >> (6 * j + 3)) & 7) + 1);
  return std::min(n, 8);
}

// Appends vertex v to the batch; a change in texcoord count starts a new draw call.
static void FlushBatch();
// (s_put_to: where the next vertex goes instead of the batch - EmitPrimitive builds a strip's or
// quad's vertices once each and copies them into its triangles)
static float *s_put_to = nullptr;
static void BatchPut(const GPUVertex &v, const float *mid) {
  const size_t k = 10 + 3 * (size_t)s_batch_nt;
  float *d = s_put_to ? s_put_to : s_batch.grow(BatchStride());
  std::memcpy(d, &v.x, k * sizeof(float));
  if (Interp()) {
    std::memcpy(d + k, mid, 3 * sizeof(float));  // position
    if (MidTexCoords()) std::memcpy(d + k + 3, mid + 3, 3 * MidTexCoords() * sizeof(float));
    // a draw for one picture alone (CP 0xF9): the other's vertices all at one point behind the camera
    // (here, for every way a vertex comes: the effects' particles are drawn untransformed - EmitVertex)
    if (s_layer_only == 1) d[0] = d[1] = 0.f, d[2] = 1e5f;
    else if (s_layer_only == 2) d[k] = d[k + 1] = 0.f, d[k + 2] = 1e5f;
  }
}
// n finished vertices as they are (a triangle list with nothing to adjust: most draws), in one go
// ...or with position and normal moved by c (3x4, the game-side interpolation's camera correction)
// (the vertices were decoded on other threads and come from memory - ~19 MB a picture in Garmon
// Mine: about half the time here. Fetched 16 ahead, every line of the 140-byte vertex: ~13% less
// than 4 ahead, its first line only.) With the camera correction (most draws while the game draws
// its own in-between pictures) the matrix is held in registers - c could have pointed into d for all
// the compiler knew, so it was read again for every vertex - and each float is written once.
template <size_t K>
static void BatchCopyN(float *__restrict d, const GPUVertex *__restrict e, size_t n, const float *__restrict c) {
  constexpr size_t kAhead = 16;
  auto ahead = [&](size_t i) {
    if (i + kAhead < n) {
      const char *p = reinterpret_cast<const char *>(&e[i + kAhead]);
      __builtin_prefetch(p), __builtin_prefetch(p + 64), __builtin_prefetch(p + sizeof(GPUVertex) - 1);
    }
  };
  if (!c) {
    for (size_t i = 0; i < n; ++i) ahead(i), std::memcpy(d + i * K, &e[i].x, K * sizeof(float));
    return;
  }
  const float c0 = c[0], c1 = c[1], c2 = c[2], c3 = c[3], c4 = c[4], c5 = c[5], c6 = c[6], c7 = c[7],
              c8 = c[8], c9 = c[9], c10 = c[10], c11 = c[11];
  for (size_t i = 0; i < n; ++i) {
    ahead(i);
    const GPUVertex &v = e[i];
    float *o = d + i * K;
    const float x = v.x, y = v.y, z = v.z, nx = v.nx, ny = v.ny, nz = v.nz;
    o[0] = c0 * x + c1 * y + c2 * z + c3;
    o[1] = c4 * x + c5 * y + c6 * z + c7;
    o[2] = c8 * x + c9 * y + c10 * z + c11;
    std::memcpy(o + 3, &v.r, 4 * sizeof(float));
    o[7] = c0 * nx + c1 * ny + c2 * nz;
    o[8] = c4 * nx + c5 * ny + c6 * nz;
    o[9] = c8 * nx + c9 * ny + c10 * nz;
    if constexpr (K > 10) std::memcpy(o + 10, &v.tc[0][0], (K - 10) * sizeof(float));
  }
}
static void BatchCopy(const GPUVertex *e, size_t n, const float *c = nullptr) {
  float *d = s_batch.grow(n * BatchStride());
  switch (s_batch_nt) {
  case 0: BatchCopyN<10>(d, e, n, c); break;
  case 1: BatchCopyN<13>(d, e, n, c); break;
  case 2: BatchCopyN<16>(d, e, n, c); break;
  case 3: BatchCopyN<19>(d, e, n, c); break;
  case 4: BatchCopyN<22>(d, e, n, c); break;
  case 5: BatchCopyN<25>(d, e, n, c); break;
  case 6: BatchCopyN<28>(d, e, n, c); break;
  case 7: BatchCopyN<31>(d, e, n, c); break;
  default: BatchCopyN<34>(d, e, n, c); break;
  }
}
// The same from compact vertices (GXCommand::compact_nt), from floats apart
static void BatchCopyCompact(const float *__restrict e, size_t from, size_t n, const float *c) {
  const size_t K = 10 + 3 * (size_t)s_batch_nt;
  float *__restrict d = s_batch.grow(n * K);
  if (!c) {
    if (from == K) { std::memcpy(d, e, n * K * sizeof(float)); return; }
    for (size_t i = 0; i < n; ++i) std::memcpy(d + i * K, e + i * from, K * sizeof(float));
    return;
  }
  const float c0 = c[0], c1 = c[1], c2 = c[2], c3 = c[3], c4 = c[4], c5 = c[5], c6 = c[6], c7 = c[7],
              c8 = c[8], c9 = c[9], c10 = c[10], c11 = c[11];
  for (size_t i = 0; i < n; ++i, e += from, d += K) {
    const float x = e[0], y = e[1], z = e[2], nx = e[7], ny = e[8], nz = e[9];
    d[0] = c0 * x + c1 * y + c2 * z + c3;
    d[1] = c4 * x + c5 * y + c6 * z + c7;
    d[2] = c8 * x + c9 * y + c10 * z + c11;
    std::memcpy(d + 3, e + 3, 4 * sizeof(float));
    d[7] = c0 * nx + c1 * ny + c2 * nz;
    d[8] = c4 * nx + c5 * ny + c6 * nz;
    d[9] = c8 * nx + c9 * ny + c10 * nz;
    for (size_t k = 10; k < K; ++k) d[k] = e[k];
  }
}
// ...and as whole ones again, for what works on those (coordinates they don't have: as the decoder
// makes them, 0, 0, 1)
static const GPUVertex *WholeVertices(const GXCommand &cmd) {
  if (cmd.compact_nt < 0) return cmd.emit_dst;
  static thread_local std::vector<GPUVertex> whole;
  if (whole.size() < cmd.emitted_n) whole.resize(cmd.emitted_n);
  const size_t k = 10 + 3 * (size_t)cmd.compact_nt;
  const float *e = reinterpret_cast<const float *>(cmd.emit_dst);
  for (size_t i = 0; i < cmd.emitted_n; ++i, e += k) {
    GPUVertex &v = whole[i];
    std::memcpy(&v.x, e, k * sizeof(float));
    for (int t = cmd.compact_nt; t < 8; ++t) v.tc[t][0] = v.tc[t][1] = 0.f, v.tc[t][2] = 1.f;
    v.mi = cmd.compact_mi;
  }
  return whole.data();
}
static float s_proj[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
static GLuint s_vao = 0, s_vbo = 0;
static GLShader s_active_shader = {0};

// NWII_RTIME=1: the renderer's time per picture by part (texture lookup and binding, draw state,
// vertex building, upload and draw call), printed every 120 pictures.
struct RTime { double tex, setup, emit, flush, total, up, lay, dc, gpu, bp, copy, xf, loop; uint64_t draws, flushes, setups, uniforms, programs, binds, states, copies; };
static RTime s_rt;
static bool RTimeOn() { static const bool on = std::getenv("NWII_RTIME") != nullptr; return on; }
struct RTimer {
  double *acc; std::chrono::steady_clock::time_point t;
  explicit RTimer(double &a) : acc(RTimeOn() ? &a : nullptr) { if (acc) t = std::chrono::steady_clock::now(); }
  ~RTimer() { if (acc) *acc += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); }
};
static void RTimePicture() {
  if (!RTimeOn()) return;
  static int n = 0;
  if (++n < 120) return;
  const double k = 1.0 / n;
  printf("[RTIME] per picture: total %.2f ms = tex %.2f + setup %.2f + emit %.2f + flush %.2f (+ rest %.2f); "
         "gpu %.2f ms; draws %.0f, flushes %.0f, setups %.0f; flush: upload %.2f layout %.2f draw %.2f; uniform sets %.0f, program switches %.0f, texture binds %.0f, other state calls %.0f\n", s_rt.total * k, s_rt.tex * k, s_rt.setup * k, s_rt.emit * k,
         s_rt.flush * k, (s_rt.total - s_rt.tex - s_rt.setup - s_rt.emit - s_rt.flush) * k, s_rt.gpu * k, s_rt.draws * k,
         s_rt.flushes * k, s_rt.setups * k, s_rt.up * k, s_rt.lay * k, s_rt.dc * k, s_rt.uniforms * k, s_rt.programs * k, s_rt.binds * k, s_rt.states * k);
  printf("[RTIME] rest: BP registers %.2f ms (EFB copies %.2f, %.1f of them), XF loads %.2f ms; the command loop %.2f of the total\n", s_rt.bp * k, s_rt.copy * k, s_rt.copies * k, s_rt.xf * k, s_rt.loop * k);
  if (MsaaOn()) printf("[RTIME] anti-aliasing resolves per picture %.1f (%.2f whole ones)\n", s_ms_resolves * k, s_ms_area * k), s_ms_resolves = 0, s_ms_area = 0;
  s_rt = {};
  n = 0;
}
// Each draw run used to re-send every uniform (~20 calls); most hold the same values as last
// time for that program. UniformSame() remembers each program's last values per location and
// tells the caller to skip the call when nothing changed (driver time was ~14% of the renderer).
// NWII_NOUNIFORMCACHE=1 sends everything as before.
static bool UniformSame(GLint loc, const void *data, size_t n) {
  static const bool off = std::getenv("NWII_NOUNIFORMCACHE") != nullptr;
  if (loc < 0) return true;
  if (off) return false;
  // (each program's values by location, and the current program's at hand: a table looked up by both,
  // for each of ~20 settings a run, was ~5% of the renderer)
  using Values = std::vector<std::string>;
  static std::unordered_map<GLuint, Values> all;
  static GLuint of = 0;
  static Values *last = nullptr;
  if (!last || of != s_active_shader.id) last = &all[of = s_active_shader.id];
  if ((size_t)loc >= last->size()) last->resize((size_t)loc + 1);
  std::string &v = (*last)[(size_t)loc];
  if (v.size() == n && std::memcmp(v.data(), data, n) == 0) return true;
  v.assign(static_cast<const char *>(data), n);
  ++s_rt.uniforms;
  return false;
}
static bool g_dump_frame = false;

static double Elapsed() {
  static const auto t0 = std::chrono::steady_clock::now();
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

static GLuint CompileShader(const char *vs, const char *fs);
static void ApplyZMode();
static void ApplyBlend();
static void ApplyCullMode();

// EFB copy while the pixel format is Z24 (BP 0x43 = 3): the game copies the
// depth buffer, not colours (its depth of field blends sharp and blurred
// images by these). Draw the requested depth bytes into the copy texture:
// fmt 0 Z4, 1 Z8 (bits 23-16), 9 Z8M (15-8), 10 Z8L (7-0), 3/11 Z16 and
// 6 Z24X8 as high/middle/low bytes in R/G/B. Was: the colour image, so the
// blur followed brightness and flickered.
static void DrawDepthCopy(GLuint dst_tex, GLsizei dw, GLsizei dh, GLint sx, GLint sy_top, GLint w,
                          GLint h, uint32_t fmt, int layer = 0) {
  MsaaResolve();  // (anti-aliasing: it samples the resolved depth)
  static GLuint prog = 0, vao = 0, fbo = 0;
  static GLint u_rect = -1, u_fmt = -1, u_layer = -1;
  if (!prog) {
    const char *vs = "#version 330 core\n"
                     "out vec2 uv;\n"
                     "void main() { vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
                     "  uv = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
    const char *fs = "#version 330 core\n"
                     "in vec2 uv; out vec4 o;\n"
                     "uniform DEPTHSAMPLER uDepth; uniform vec4 uRect; uniform int uFmt; uniform float uLayer;\n"
                     "void main() {\n"
                     "  // uv.y = 0 is the bottom of the copy; texture rows are top-first\n"
                     "  vec2 p = uRect.xy + vec2(uv.x, 1.0 - uv.y) * uRect.zw;\n"
                     "  uint z = uint(clamp(texture(uDepth, DEPTHCOORD).r, 0.0, 1.0) * 16777215.0);\n"
                     "  float hi = float((z >> 16) & 255u) / 255.0, mi = float((z >> 8) & 255u) / 255.0,\n"
                     "        lo = float(z & 255u) / 255.0;\n"
                     "  if (uFmt == 0) { float v = float((z >> 20) & 15u) / 15.0; o = vec4(v); }\n"
                     "  else if (uFmt == 9) o = vec4(mi);\n"
                     "  else if (uFmt == 10) o = vec4(lo);\n"
                     "  else if (uFmt == 3 || uFmt == 11) o = vec4(hi, mi, 0.0, 1.0);\n"
                     "  else if (uFmt == 6) o = vec4(hi, mi, lo, 1.0);\n"
                     "  else o = vec4(hi);\n"
                     "}\n";
    // with interpolation the EFB depth is a 2-layer array; the copy reads layer 0 (the real frame)
    std::string fsrc = fs;
    const bool arr = nwii_interp_on();
    auto repl = [&](const std::string &a, const std::string &b) { fsrc.replace(fsrc.find(a), a.size(), b); };
    repl("DEPTHSAMPLER", arr ? "sampler2DArray" : "sampler2D");
    repl("DEPTHCOORD", arr ? "vec3(p, uLayer)" : "p");
    prog = CompileShader(vs, fsrc.c_str());
    u_rect = glGetUniformLocation(prog, "uRect");
    u_fmt = glGetUniformLocation(prog, "uFmt");
    u_layer = glGetUniformLocation(prog, "uLayer");
    glGenVertexArrays(1, &vao);
    glGenFramebuffers(1, &fbo);
  }
  GLint prev_fbo = 0, prev_prog = 0, prev_vao = 0, prev_tex = 0, prev_unit = 0, vp[4];
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prev_fbo);
  glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
  glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_unit);
  glGetIntegerv(GL_VIEWPORT, vp);
  glActiveTexture(GL_TEXTURE7);
  const GLenum depth_target = nwii_interp_on() ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
  glGetIntegerv(depth_target == GL_TEXTURE_2D ? GL_TEXTURE_BINDING_2D : GL_TEXTURE_BINDING_2D_ARRAY, &prev_tex);
  glBindTexture(depth_target, ::g_efb_depth_tex);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst_tex, 0);
  glViewport(0, 0, dw, dh);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_BLEND);
  glDisable(GL_CULL_FACE);
  glDisable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glUseProgram(prog);
  glUniform1i(glGetUniformLocation(prog, "uDepth"), 7);
  // GL texture coordinates of the source rectangle (EFB y is top-down)
  glUniform4f(u_rect, sx / 640.f, (480.f - sy_top) / 480.f, w / 640.f, h / 480.f);
  glUniform1i(u_fmt, (GLint)fmt);
  if (u_layer >= 0) glUniform1f(u_layer, (float)layer);
  glBindVertexArray(vao);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  // restore
  glBindVertexArray(prev_vao);
  glUseProgram(prev_prog);
  glBindTexture(depth_target, prev_tex);
  glActiveTexture(prev_unit);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prev_fbo);
  glViewport(vp[0], vp[1], vp[2], vp[3]);
  ApplyZMode();
  ApplyBlend();
  ApplyCullMode();
}

// The finished frame: a copy of the EFB taken when the game copies it out to
// the XFB (BP 0x52 with bit 14), which is what the video interface shows. The
// window presents this instead of the live EFB, so offscreen passes drawn into
// the EFB between XFB copies (render-to-texture, masks) never reach the screen.
GLuint g_display_fbo = 0;
static uint32_t s_draws_since_xfb = 0, s_batches_since_xfb = 0; // NWII_BLACKLOG detail
static std::string s_blk_events;  // this frame's command summary (NWII_BLACKLOG)
static double EfbMean() {
  static std::vector<unsigned char> px(64 * 48 * 4);
  // sample a coarse grid of the current draw framebuffer
  GLint fb = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fb);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
  double sum = 0;
  unsigned char p[4];
  for (int y = 16; y < 480; y += 48)
    for (int x = 16; x < 640; x += 64) {
      glReadPixels(x * nwii_efb_scale(), y * nwii_efb_scale(), 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
      sum += p[0] + p[1] + p[2];
    }
  return sum / (10 * 10 * 3);
}
unsigned g_display_w = 0, g_display_h = 0;
uint64_t g_xfb_copies = 0;  // XFB copies so far (main loop presents on a new one)
// NWII_FLICKERAUTO: textures bound this frame ("unit:addr size fmt gl"), so a
// detected flicker can list the textures only the odd frame used
static bool g_ftex_on = false;
static std::set<std::string> g_ftex_cur;
// ...and a fingerprint of every draw (by index in the frame), to name the draw
// that differs in the odd frame and what about it differs
struct DrawFP {
  uint32_t n = 0, prim = 0, tex0 = 0;
  uint32_t pos = 0, nrm = 0, col = 0, uv = 0, gen = 0, texs = 0, shader = 0, mtx = 0;
};
static std::vector<DrawFP> g_fp_cur;
// full BP and XF register state at the frame's first draw
static uint32_t g_fp_bp0[256], g_fp_xf0[256];
static bool g_fp_have0 = false;
static inline void FpMix(uint32_t &h, const void *p, size_t len) {
  const uint8_t *b = (const uint8_t *)p;
  for (size_t i = 0; i < len; i++) h = (h ^ b[i]) * 16777619u;
}

// ---- Frame interpolation ----
// The same draw calls are instanced into the two layers of the EFB: layer 0 is the frame as the
// game made it, layer 1 the in-between frame, halfway back towards the previous one. Positions
// reach the GPU already in camera space (p = M * object position), so a vertex's in-between
// position is C * p with C = lerp(M_prev, M) * M^-1 for the position matrix M it used.
// Draws are matched with the last frame's by what they draw (position array, stride, format,
// primitive, vertex count) and, among repeats of one model, by the matrix nearest to where the
// camera's motion predicts it. Unmatched 3D draws get the frame's typical correction (the camera's
// motion, from the last frame); unmatched 2D draws stay put.
static bool CurrentIsPerspective();
// Draws whose vertices the game rewrites each frame alternate between two buffers, so they are
// also matched without the array address ("loose" key: the nearest draw by vertex positions) and
// get their camera-space vertex positions averaged with last frame's instead (which also gives
// CPU-posed models an in-between pose).
struct IpDraw {
  size_t mtx_off;          // 13-float matrix records in the frame's matrix arena
  uint32_t mtx_n;          // floats
  const GPUVertex *v;      // its finished vertices (the decode blocks live one frame longer
  uint32_t n;              // with interpolation, ProcessGXFifo)
  int tcn;                 // texcoords that count when comparing (0: none)
  uint32_t base;           // its position array (draws rewritten each frame alternate between two)
  float mv[2];             // 2D: how far it moved since its match the frame before (pixels)
};
static std::unordered_map<uint64_t, std::vector<uint32_t>> s_ip_prev_keys, s_ip_cur_keys;
static std::unordered_map<uint64_t, std::vector<uint32_t>> s_ip_prev_loose, s_ip_cur_loose;
static std::vector<IpDraw> s_ip_prev, s_ip_cur;
static std::vector<float> s_ip_prev_mtx, s_ip_cur_mtx;
// The key maps keep their entries between frames (lists emptied, not freed: allocating them anew
// each frame was a good part of the renderer's time in town); an empty list is no entry.
static const std::vector<uint32_t> *IpFind(const std::unordered_map<uint64_t, std::vector<uint32_t>> &m, uint64_t k) {
  auto it = m.find(k);
  return it == m.end() || it->second.empty() ? nullptr : &it->second;
}
static void IpReset(std::unordered_map<uint64_t, std::vector<uint32_t>> &m) {
  if (m.size() > 50000) { m.clear(); return; }  // keys pile up across scenes
  for (auto &kv : m) kv.second.clear();
}
static unsigned s_ip_loose = 0;
// Draws the game rewrites every frame alternate between two position arrays; once a vertex match
// has paired them, a draw in one only pairs with the other. The two halves of the player's face
// have the same vertex count a few cm apart: paired with each other (nearest when the head
// turned, or when the real partner was missing) the in-between frame squeezed half the face
// into the middle.
static std::unordered_map<uint32_t, uint32_t> s_ip_buf_pair;
// 2D: the displacement of the last on-screen element that moved and could be matched for sure
// this frame (a nameplate's background), to predict where its text went
static float s_ip_shift2d[2] = {0, 0};
// ...and every 2D element that moved this frame by its matrix (nameplate backgrounds), with its
// screen rectangle: the game draws all the plates, then all the names, so a name takes the move
// of the plate it sits on
struct IpMove2D { float x0, y0, x1, y1, dx, dy; };
static std::vector<IpMove2D> s_ip_moves2d;
// This frame's corrections by matrix value: an unmatched draw that uses the same matrix as a
// matched one (a poster on its wall) takes its correction, so the two cannot drift apart and
// fight over depth in the in-between frame
static std::unordered_map<uint64_t, std::array<float, 12>> s_ip_corr_by_mtx;
static uint64_t MtxHash(const float *m) {
  uint64_t h = 1469598103934665603ull;
  for (int k = 0; k < 12; ++k) { uint32_t u; std::memcpy(&u, &m[k], 4); h = (h ^ u) * 1099511628211ull; }
  return h;
}
static float s_ip_global[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
static std::vector<float> s_ip_samples[12];  // this frame's corrections of matched 3D draws
static std::vector<float> s_ip_resid;        // how far matched draws moved on their own
static unsigned s_ip_3d = 0, s_ip_matched = 0;
static uint64_t s_ip_vplain = 0;
static unsigned s_ip_tc_ok = 0, s_ip_tc_far = 0, s_ip_tc_off = 0;  // NWII_INTERPLOG: shadow texcoords blended / refused (positions, coords)  // NWII_INTERPLOG: vertices drawn by the draw-time path
static double s_ip_t_rec = 0, s_ip_t_search = 0;
static double s_ip_t_match = 0, s_ip_t_put = 0, s_ip_t_flush = 0;  // NWII_INTERPLOG: ms per frame
bool g_interp_mid_ok = false;  // the last XFB copy's in-between frame is fit to show

static void Mul34(const float *a, const float *b, float *o) {  // o = a * b, affine 3x4
  for (int r = 0; r < 3; ++r) {
    const float *ar = a + 4 * r;
    for (int c = 0; c < 4; ++c)
      o[4 * r + c] = ar[0] * b[c] + ar[1] * b[4 + c] + ar[2] * b[8 + c] + (c == 3 ? ar[3] : 0.f);
  }
}
static bool Inv34(const float *m, float *o) {
  const float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
  const float A = e * i - f * h, B = f * g - d * i, Cc = d * h - e * g;
  const float det = a * A + b * B + c * Cc;
  if (!(std::fabs(det) > 1e-12f)) return false;
  const float k = 1.f / det;
  const float r[9] = {A * k, (c * h - b * i) * k, (b * f - c * e) * k,
                      B * k, (a * i - c * g) * k, (c * d - a * f) * k,
                      Cc * k, (b * g - a * h) * k, (a * e - b * d) * k};
  for (int row = 0; row < 3; ++row) {
    o[4 * row + 0] = r[3 * row]; o[4 * row + 1] = r[3 * row + 1]; o[4 * row + 2] = r[3 * row + 2];
    o[4 * row + 3] = -(r[3 * row] * m[3] + r[3 * row + 1] * m[7] + r[3 * row + 2] * m[11]);
  }
  return true;
}
static inline void Apply34(const float *m, const float *p, float *o) {
  o[0] = m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3];
  o[1] = m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7];
  o[2] = m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11];
}

// Guided in-between pictures (hle/ap_gameinterp.cpp, NWII_SMOOTH=renderer): the game draws each
// tick once and tells what moved - each position matrix's halfway value (the parser keeps them
// beside the matrices: GXCommand::interp_mid), the halfway camera as a correction (CP 0xF1 = 2) and
// CPU-skinned draws' halfway vertices (GXCommand::mid_pos) - so nothing is guessed: a vertex's
// in-between position is C x Mid x M^-1 x its position (p = M x object position). Both pictures
// are drawn at once into the EFB's two layers, as above.
static bool Guided() {
  static const bool on = Interp() && ::nwii_guided_interp();
  return on;
}
// smoothing switched off in the menu: one layer drawn, one picture a game frame
static bool GuidedOff() {
  return Guided() && ::nwii_smooth_mode() == 0;
}
static void GuidedDraw(const GXCommand &cmd, float (*corr)[12], uint64_t &have, const float *&fallback) {
  static const float ident[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  have = 0;
  const float *c = s_cam_corr_on && s_cam_corr_mid && CurrentIsPerspective() ? s_cam_corr : ident;
  fallback = c;
  const auto &rec = cmd.interp_mtx;
  const auto &mid = cmd.interp_mid;
  if (mid.size() * 13 != rec.size() * 12) return;
  for (size_t r = 0, k = 0; r + 13 <= rec.size(); r += 13, k += 12) {
    const uint32_t mi = (uint32_t)rec[r];
    const float *m = &rec[r + 1], *h = &mid[k];
    if (mi >= 64 || !std::memcmp(m, h, 12 * sizeof(float))) continue;  // (moved only with the camera)
    float inv[12], t[12];
    if (!Inv34(m, inv)) continue;
    Mul34(h, inv, t);
    Mul34(c, t, corr[mi]);
    // (a particle shrunk nearly to nothing - the shining egg's sparkles as they appear - has a
    // matrix that inverts to huge or NaN values: its in-between vertices came out NaN, and such a
    // triangle covered the whole in-between picture in black for a frame now and then)
    bool finite = true;
    for (int q = 0; q < 12; ++q) finite &= std::isfinite(corr[mi][q]) && std::fabs(corr[mi][q]) < 1e6f;
    if (finite) have |= 1ull << mi;
  }
}

// The corrections for one draw (by matrix index; `have` marks the ones set) and the record of
// its matrices for the next frame.
static void InterpDraw(const GXCommand &cmd, const GPUVertex *e, size_t n, int tcn, float (*corr)[12],
                       uint64_t &have, const float *&fallback, const GPUVertex *&prev_v, const GPUVertex *&prev_tc) {
  static const float ident[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  have = 0;
  prev_v = prev_tc = nullptr;
  const bool persp = CurrentIsPerspective();
  fallback = persp ? s_ip_global : ident;
  const auto &rec = cmd.interp_mtx;
  if (rec.size() < 13) return;
  // texcoords are kept only where they are interpolated or tell 2D draws (glyphs) apart
  if (persp && !cmd.interp_tc_spatial) tcn = 0;
  uint64_t key = 1469598103934665603ull;
  for (uint64_t v : {(uint64_t)cmd.dbg_pos_base, (uint64_t)cmd.dbg_pos_stride, (uint64_t)cmd.dbg_pos,
                     (uint64_t)cmd.prim_type, (uint64_t)cmd.emitted_n, (uint64_t)persp})
    key = (key ^ v) * 1099511628211ull;
  uint64_t loose = 1469598103934665603ull;
  for (uint64_t v : {(uint64_t)cmd.dbg_pos_stride, (uint64_t)cmd.dbg_pos, (uint64_t)cmd.prim_type,
                     (uint64_t)cmd.emitted_n, (uint64_t)persp})
    loose = (loose ^ v) * 1099511628211ull;
  size_t occurrence;  // how many draws with this key came before this one this frame
  static const bool iplog = std::getenv("NWII_INTERPLOG") != nullptr;
  const auto tr0 = iplog ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  {
    const uint32_t idx = (uint32_t)s_ip_cur.size();
    auto &kl = s_ip_cur_keys[key];
    occurrence = kl.size();
    kl.push_back(idx);
    s_ip_cur_loose[loose].push_back(idx);
    s_ip_cur.push_back({s_ip_cur_mtx.size(), (uint32_t)rec.size(), e, (uint32_t)n, tcn, cmd.dbg_pos_base, {0, 0}});
    s_ip_cur_mtx.insert(s_ip_cur_mtx.end(), rec.begin(), rec.end());
  }
  const auto tr1 = iplog ? std::chrono::steady_clock::now() : tr0;
  if (iplog) s_ip_t_rec += std::chrono::duration<double, std::milli>(tr1 - tr0).count();
  struct SearchTimer {
    bool on; std::chrono::steady_clock::time_point t;
    ~SearchTimer() { if (on) s_ip_t_search += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); }
  } search_timer{iplog, tr1};
  // the matched draw's texcoords, when it read as many and some are generated from positions
  const size_t step = std::max<size_t>(1, n / 8);
  // How far a last-frame draw's position-generated texcoords are from this one's (mean over
  // sampled vertices). A shadow is projected by drawing the ground under its caster again with
  // the caster's projection; near another caster (the stray cat) the same ground piece is drawn
  // once per shadow with identical positions, so only these coordinates tell the passes apart.
  // One shadow moves them ~0.1 a frame; another caster's are far off.
  auto tcdist = [&](const IpDraw &c) {
    if (!cmd.interp_tc_spatial || c.tcn != tcn) return 0.f;
    float d = 0, k = 0;
    for (size_t i = 0; i < n; i += step, ++k)
      for (int t = 0; t < tcn && t < 8; ++t)
        if (cmd.interp_tc_spatial >> t & 1)
          for (int a = 0; a < 2; ++a) d += std::fabs(c.v[i].tc[t][a] - e[i].tc[t][a]);
    return k ? d / k : 0.f;
  };
  // (limit: how far the coordinates may have moved - a sure pairing only refuses jumps, an
  // uncertain one also another caster's pass)
  auto take_tc = [&](const IpDraw &d, float limit = 2.f) {
    if (!cmd.interp_tc_spatial || d.tcn != tcn || d.n != n) return;
    const float td = tcdist(d);
    static const bool tlog = std::getenv("NWII_TCLOG") != nullptr;
    if (tlog) printf("[TCDIST] %.3f n=%zu\n", td, n);
    if (td <= limit) prev_tc = d.v, ++s_ip_tc_ok;
    else ++s_ip_tc_off;
  };
  // how far a last-frame draw's vertices (and, for 2D, texcoords) are from this one's, by sample
  auto vdist = [&](const IpDraw &c, bool with_tc) {
    const GPUVertex *pv = c.v;
    float d = 0;
    for (size_t i = 0; i < n; i += step) {
      const float dx = pv[i].x - e[i].x, dy = pv[i].y - e[i].y, dz = pv[i].z - e[i].z;
      d += std::sqrt(dx * dx + dy * dy + dz * dz);
      if (with_tc && c.tcn == tcn)
        for (int k = 0; k < 3 * tcn; ++k)
          d += 1000.f * std::fabs((&pv[i].tc[0][0])[k] - (&e[i].tc[0][0])[k]);
    }
    return d;
  };
  // where the camera's motion alone would have put things last frame: the typical correction
  // covers half a frame, so apply it twice
  float g2[12];
  Mul34(fallback, fallback, g2);
  // as vdist, but against where the camera's motion puts this draw's vertices last frame, so
  // that what is left is the object's own motion (3D)
  auto vdistp = [&](const IpDraw &c) {
    if (!persp) return vdist(c, true);
    const GPUVertex *pv = c.v;
    float d = 0, q[3];
    for (size_t i = 0; i < n; i += step) {
      Apply34(g2, &e[i].x, q);
      const float dx = pv[i].x - q[0], dy = pv[i].y - q[1], dz = pv[i].z - q[2];
      d += std::sqrt(dx * dx + dy * dy + dz * dz);
    }
    return d;
  };
  // Repeats of one model (flower pots, fences) sit close together: when one comes into view
  // its nearest match is a neighbour, and a loose limit drew a ghost halfway between them. So
  // where last frame had several draws of the model, a matrix match may move only
  // NWII_INTERP_REPEATMOVE (0.3 units a frame) on its own (moving shared models - animals - stay
  // under that), and a vertex match must also be clearly nearer than the next candidate (a
  // walking character's limbs move further than that limit).
  static const float repeat_move = [] {
    const char *e = std::getenv("NWII_INTERP_REPEATMOVE");
    return e ? (float)std::atof(e) : 0.3f;
  }();
  // Texcoords generated from positions (projected shadows) are blended only when the pairing is
  // sure: a draw whose model is repeated, or a vertex match among several candidates without a
  // known array pair, must line up with its partner to 5 cm a vertex after the camera's motion
  // (the ground pieces a shadow is projected on; a neighbouring piece gave garbage coordinates -
  // black shapes for a frame). Not for unique pairings: the camera estimate lags when walking
  // starts or turns (10-20 cm), which left the shadows of a room full of pets at 30 fps.
  auto take_tc_sure = [&](const IpDraw &d) {
    if (!cmd.interp_tc_spatial || !persp) return;
    const float per = vdistp(d) / (float)((n + step - 1) / step);
    static const bool tlog = std::getenv("NWII_TCLOG") != nullptr;
    if (tlog) printf("[TCSURE] per=%.4f tc=%.3f n=%zu repeated-key=%d\n", per, tcdist(d), n, (int)(IpFind(s_ip_prev_keys, key) && IpFind(s_ip_prev_keys, key)->size() > 1));
    if (per <= 0.05f) take_tc(d, 0.5f);
    else ++s_ip_tc_far;
  };
  // 2D elements whose positions are in their vertex data (text, labels) are matched by the same
  // texcoords (the same glyph or picture) and position. A nameplate follows its owner across the
  // screen, 10-30 pixels a frame while the camera pans, past the 8-pixel limit that keeps one
  // glyph from pairing with another. So an element whose picture appears once nearby (within 64
  // pixels; the nameplate's background) is matched however far it moved, and its displacement
  // predicts where the glyphs drawn after it went (two 'b's in "Tabby" stay apart).
  auto match2d = [&](const std::vector<uint32_t> &list, bool need_same_mtx, size_t order = ~(size_t)0) -> bool {
    const float samples = (float)((n + step - 1) / step);
    // First the element drawn in the same place in last frame's list: the game draws its 2D
    // elements in the same order every frame, so with the same picture, a whole-element move and
    // within 64 pixels it is this one (letters repeated in a name - the p's and o's of "Yupopo" -
    // no longer pair by nearness)
    if (order < list.size()) {
      const IpDraw &c = s_ip_prev[list[order]];
      bool ok = c.n == n && c.tcn == tcn &&
                (!need_same_mtx || (c.mtx_n == rec.size() &&
                                    !std::memcmp(&s_ip_prev_mtx[c.mtx_off], rec.data(), rec.size() * sizeof(float))));
      float sx = 0, sy = 0, k = 0;
      for (size_t i = 0; ok && i < n; i += step) {
        for (int t = 0; t < 3 * tcn; ++t)
          if (std::fabs((&c.v[i].tc[0][0])[t] - (&e[i].tc[0][0])[t]) > 1e-4f) { ok = false; break; }
        sx += e[i].x - c.v[i].x, sy += e[i].y - c.v[i].y, ++k;
      }
      if (ok && k) {
        sx /= k, sy /= k;
        ok = std::fabs(sx) + std::fabs(sy) <= 64.f;
        // (a jump past 8 pixels only for something already moving so: when a menu's message
        // changes, a letter of the new text can sit in the old one's place in the list)
        if (ok && std::fabs(sx) + std::fabs(sy) > 8.f)
          ok = std::fabs(sx - c.mv[0]) + std::fabs(sy - c.mv[1]) <= 6.f;
        for (size_t i = 0; ok && i < n; i += step)
          ok = std::fabs(e[i].x - c.v[i].x - sx) + std::fabs(e[i].y - c.v[i].y - sy) <= 1.5f;
      }
      if (ok) {
        s_ip_cur.back().mv[0] = sx, s_ip_cur.back().mv[1] = sy;
        prev_v = c.v;
        return true;
      }
    }
    bool on_plate = false;  // sits on a plate that moved: matched by the plate's move only (a
                            // name's second 'p' landed where its first had been)
    // the move of the plate this element sits on, if it sits on one that moved
    if (n) {
      float cx = 0, cy = 0;
      for (size_t i = 0; i < n; ++i) cx += e[i].x / (float)n, cy += e[i].y / (float)n;
      const IpMove2D *on = nullptr;
      for (const auto &mv : s_ip_moves2d)
        if (cx >= mv.x0 - 4 && cx <= mv.x1 + 4 && cy >= mv.y0 - 4 && cy <= mv.y1 + 4 &&
            (!on || (mv.x1 - mv.x0) * (mv.y1 - mv.y0) < (on->x1 - on->x0) * (on->y1 - on->y0)))
          on = &mv;
      if (on && std::fabs(on->dx) + std::fabs(on->dy) < 4.f) on = nullptr;  // (a pulsing highlight
                                       // moves a pixel or two: letters on it paired with their neighbours - "Bell")
      if (on) s_ip_shift2d[0] = on->dx, s_ip_shift2d[1] = on->dy;
      else s_ip_shift2d[0] = s_ip_shift2d[1] = 0;  // (a move left over from the last plate drawn
                                                   // paired the HUD date's two 1s)
      on_plate = on != nullptr;
    }
    const IpDraw *best = nullptr, *only = nullptr;
    float best_d = 1e30f;
    int near = 0;
    for (uint32_t idx : list) {
      const IpDraw &c = s_ip_prev[idx];
      if (c.n != n || c.tcn != tcn) continue;
      if (need_same_mtx && (c.mtx_n != rec.size() ||
                            std::memcmp(&s_ip_prev_mtx[c.mtx_off], rec.data(), rec.size() * sizeof(float))))
        continue;
      const GPUVertex *pv = c.v;
      bool same_tc = true;
      float raw = 0, shifted = 0;
      for (size_t i = 0; i < n && same_tc; i += step) {
        for (int k = 0; k < 3 * tcn; ++k)
          if (std::fabs((&pv[i].tc[0][0])[k] - (&e[i].tc[0][0])[k]) > 1e-4f) { same_tc = false; break; }
        const float dx = e[i].x - pv[i].x, dy = e[i].y - pv[i].y;
        raw += std::sqrt(dx * dx + dy * dy);
        const float sx = dx - s_ip_shift2d[0], sy = dy - s_ip_shift2d[1];
        shifted += std::sqrt(sx * sx + sy * sy);
      }
      if (!same_tc) continue;
      if (raw <= 64.f * samples) ++near, only = &c;
      // (a match further than the usual 8 pixels must also have been moving like this the
      // frame before - a moving nameplate does; when text changes, a letter of the new text
      // found the same letter of the old text up to 64 pixels away and was drawn halfway)
      const float d = on_plate ? shifted : std::min(raw, shifted);
      if (d < best_d) best_d = d, best = &c;
    }
    if (near == 1) {
      float dx = 0, dy = 0, k = 0;
      for (size_t i = 0; i < n; i += step) dx += e[i].x - only->v[i].x, dy += e[i].y - only->v[i].y, ++k;
      dx /= k, dy /= k;
      const bool far = std::fabs(dx) + std::fabs(dy) > 8.f;
      if (far && std::fabs(dx - only->mv[0]) + std::fabs(dy - only->mv[1]) > 6.f) near = 0;
    }
    const IpDraw *m = near == 1 ? only : best && best_d <= 8.f * samples ? best : nullptr;
    if (!m) return false;
    // It must have moved as a whole (every vertex by the same amount, to 1.5 px): a pop-up
    // window grows from pieces that share pictures, and pairing those while they stretch drew
    // boxes wider than either frame. Anything else keeps its real-frame place (30 fps).
    float sx = 0, sy = 0, k = 0;
    for (size_t i = 0; i < n; i += step) sx += e[i].x - m->v[i].x, sy += e[i].y - m->v[i].y, ++k;
    sx /= k, sy /= k;
    for (size_t i = 0; i < n; i += step)
      if (std::fabs(e[i].x - m->v[i].x - sx) + std::fabs(e[i].y - m->v[i].y - sy) > 1.5f) return false;
    // its motion predicts the elements drawn right after it (a nameplate's text); one that did
    // not move ends the prediction
    if (near == 1 && std::fabs(sx) + std::fabs(sy) > 0.5f && s_ip_moves2d.size() < 256) {
      // a sure match that moved: elements on it take its move (a fading plate moves this way)
      IpMove2D mv{1e30f, 1e30f, -1e30f, -1e30f, sx, sy};
      for (size_t i = 0; i < n; ++i)
        mv.x0 = std::min(mv.x0, e[i].x), mv.y0 = std::min(mv.y0, e[i].y),
        mv.x1 = std::max(mv.x1, e[i].x), mv.y1 = std::max(mv.y1, e[i].y);
      s_ip_moves2d.push_back(mv);
    }
    s_ip_cur.back().mv[0] = sx, s_ip_cur.back().mv[1] = sy;
    prev_v = m->v;
    return true;
  };
  // 2D draws are matched too: the fixed HUD comes out unchanged, while things the game moves
  // on screen every frame (the icons over objects, the player's shadow pass) are blended. Their
  // limits are in screen units; 3D limits in world units, beyond the camera's own motion.
  if (persp) ++s_ip_3d;
  const std::vector<uint32_t> *cands = IpFind(s_ip_prev_keys, key);
  if (!cands) {
    const std::vector<uint32_t> *lt = IpFind(s_ip_prev_loose, loose);
    if (!lt || n == 0) return;
    if (!persp) {
      const bool ok = match2d(*lt, false);
      static const double d2_at2 = [] { const char *e = std::getenv("NWII_2DLOG"); return e ? std::atof(e) : -1.0; }();
      if (d2_at2 >= 0 && Elapsed() >= d2_at2 && Elapsed() < d2_at2 + 0.1)
        printf("[2D] t=%.3f n=%zu x=%.1f y=%.1f loose cands=%zu -> %s\n", Elapsed(), n, e[0].x, e[0].y, lt->size(), ok ? "match" : "none");
      return;
    }
    // nearest by a sample of vertices; refused if it moved more than 0.25 units + 3% of its
    // distance from the camera per vertex (2D: 8 screen units, and the same texcoords, so one
    // glyph of text never pairs with another), so a newly visible object is not matched with
    // another copy of its model elsewhere (a ghost halfway between them)
    const IpDraw *best = nullptr;
    float best_d = 0, second_d = 1e30f, dist = 0;
    for (size_t i = 0; i < n; i += step)
      dist += std::sqrt(e[i].x * e[i].x + e[i].y * e[i].y + e[i].z * e[i].z);
    auto pit = s_ip_buf_pair.find(cmd.dbg_pos_base);
    const bool paired = pit != s_ip_buf_pair.end();
    for (uint32_t idx : *lt) {
      const IpDraw &c = s_ip_prev[idx];
      if (c.n != n || (!persp && c.tcn != tcn)) continue;
      if (paired && c.base != pit->second) continue;  // only its own other array
      const float d = vdistp(c);
      if (!best || d < best_d) { second_d = best ? best_d : second_d; best = &c; best_d = d; }
      else if (d < second_d) second_d = d;
    }
    const float samples = (float)((n + step - 1) / step);
    if (paired && !best) {
      // its other array was not drawn last frame: no match this time, and the pairing is
      // relearned (the arrays may hold something else after a scene change)
      s_ip_buf_pair.erase(pit->second);
      s_ip_buf_pair.erase(pit);
      return;
    }
    if (!best || best_d > (persp ? 0.25f * samples + 0.03f * dist : 8.f * samples)) return;
    if (!paired && persp && best_d > repeat_move * samples && second_d < 2.f * best_d) return;  // ambiguous
    if (persp && !paired && best->base != cmd.dbg_pos_base && second_d >= 2.f * best_d) {
      s_ip_buf_pair[cmd.dbg_pos_base] = best->base;
      s_ip_buf_pair[best->base] = cmd.dbg_pos_base;
    }
    prev_v = best->v;
    if (paired || lt->size() == 1) take_tc(*best); else take_tc_sure(*best);  // sure when its pair is known
    if (persp) ++s_ip_matched, ++s_ip_loose;
    return;
  }
  static const double miss_at = [] { const char *e = std::getenv("NWII_INTERPMISS"); return e ? std::atof(e) : -1.0; }();
  if (miss_at >= 0 && Elapsed() >= miss_at && Elapsed() < miss_at + 0.07)
    printf("[IPMISS] t=%.3f %s base=%08X stride=%u fmt=%02X prim=%02X n=%u slot0=%d slots=%zu t=(%.2f %.2f %.2f)\n",
           Elapsed(), !cands ? "NEW " : "seen", cmd.dbg_pos_base, cmd.dbg_pos_stride,
           cmd.dbg_pos, cmd.prim_type, cmd.emitted_n, (int)rec[0], rec.size() / 13, rec[4], rec[8], rec[12]);
  if (!cands) return;
  float pred[12];  // the first matrix where the camera's motion puts it last frame
  Mul34(g2, &rec[1], pred);
  const bool repeated = cands->size() > 1;
  // nearest matrix; draws sharing one matrix (text, particles: positions in the vertex data) are
  // told apart by their vertices and texcoords
  const float *best = nullptr;
  size_t best_n = 0;
  const IpDraw *best_draw = nullptr;
  float best_d = 0, best_v = 0;
  auto same_mtx = [&](const IpDraw &c) {
    return c.mtx_n == rec.size() && !std::memcmp(&s_ip_prev_mtx[c.mtx_off], rec.data(), rec.size() * sizeof(float));
  };
  static const double d2_at = [] { const char *e = std::getenv("NWII_2DLOG"); return e ? std::atof(e) : -1.0; }();
  const bool d2log = !persp && d2_at >= 0 && Elapsed() >= d2_at && Elapsed() < d2_at + 0.1;
  if (d2log)
    printf("[2D] t=%.3f n=%zu x=%.1f y=%.1f cands=%zu shift=(%.1f %.1f) tc0=(%.3f %.3f)\n", Elapsed(), n, e[0].x, e[0].y,
           cands->size(), s_ip_shift2d[0], s_ip_shift2d[1], e[0].tc[0][0], e[0].tc[0][1]);
  if (!persp && n && match2d(*cands, true, occurrence)) { if (d2log) printf("[2D]   -> vertex match\n"); return; }
  // fast path: the draw in the same place in last frame's list is unchanged (the usual case for
  // everything that did not move; scanning all repeats of a common model was quadratic)
  if (occurrence < cands->size()) {
    const IpDraw &c = s_ip_prev[(*cands)[occurrence]];
    const float *cand = &s_ip_prev_mtx[c.mtx_off];
    if (same_mtx(c) && vdist(c, true) == 0.f) {
      best = cand, best_n = c.mtx_n, best_draw = &c;
    } else if (c.mtx_n >= 13 && cand[0] == rec[0] && !same_mtx(c)) {
      // or it is where the camera's motion puts it (to 2 cm) and its vertices are near (draws
      // sharing one matrix - pieces of the ground - all pass the matrix test)
      const float dx = cand[4] - pred[3], dy = cand[8] - pred[7], dz = cand[12] - pred[11];
      const float d = dx * dx + dy * dy + dz * dz;
      if (d < 0.02f * 0.02f) {
        float dist = 0;
        for (size_t i = 0; i < n; i += step)
          dist += std::sqrt(e[i].x * e[i].x + e[i].y * e[i].y + e[i].z * e[i].z);
        const float samples = (float)((n + step - 1) / step);
        const float v = vdistp(c) + 10.f * tcdist(c);
        if (v <= (repeated ? repeat_move * samples : 0.25f * samples + 0.03f * dist))
          best = cand, best_n = c.mtx_n, best_draw = &c, best_d = d, best_v = v;
      }
    }
  }
  if (!best_draw)
    for (uint32_t idx : *cands) {
      const IpDraw &c = s_ip_prev[idx];
      const float *cand = &s_ip_prev_mtx[c.mtx_off];
      if (c.mtx_n < 13 || cand[0] != rec[0]) continue;
      const float dx = cand[4] - pred[3], dy = cand[8] - pred[7], dz = cand[12] - pred[11];
      const float d = dx * dx + dy * dy + dz * dz;
      if (best && d > best_d * 1.0001f + 1e-10f) continue;
      const float v = vdistp(c) + 10.f * tcdist(c);  // (which shadow's pass, for projected ones)
      if (!best || d < best_d * 0.9999f - 1e-10f || v < best_v) {
        best = cand; best_n = c.mtx_n; best_draw = &c; best_d = d; best_v = v;
      }
    }
  if (!best) return;
  if (best_d == 0.f && best_v == 0.f && best_draw && same_mtx(*best_draw)) {
    // unchanged since last frame: the in-between frame draws it where it is
    take_tc(*best_draw);
    if (persp) {
      ++s_ip_matched;
      static const float ident12[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
      for (int k = 0; k < 12; ++k) s_ip_samples[k].push_back(ident12[k]);
      for (size_t r = 0; r + 13 <= rec.size(); r += 13) {
        const uint32_t mi = (uint32_t)rec[r];
        if (mi < 64) { std::memcpy(corr[mi], ident12, sizeof ident12); have |= 1ull << mi; }
      }
    }
    return;
  }
  // NWII_INTERP_MAXMOVE: largest own motion per frame in 3D (the player walks ~0.17); beyond it a
  // repeat of the model elsewhere was the nearest match (an object coming into view), so the draw
  // just follows the camera
  static const float max_move = [] {
    const char *e = std::getenv("NWII_INTERP_MAXMOVE");
    return e ? (float)std::atof(e) : 1.0f;
  }();
  // own motion: from where the camera's motion predicts it, or from where it was (a camera
  // estimate thrown off by animation must not push a static object out of its match)
  // (only for a model drawn once: with repeats, the one where it was may be a neighbour)
  {
    const float *b = best;
    const float dx = b[4] - rec[4], dy = b[8] - rec[8], dz = b[12] - rec[12];
    best_d = std::sqrt(repeated ? best_d : std::min(best_d, dx * dx + dy * dy + dz * dz));
  }
  if (persp) s_ip_resid.push_back(best_d);
  if (best_d > (!persp ? 40.f : repeated ? repeat_move : max_move)) return;
  if (same_mtx(*best_draw)) {
    // 2D elements moved in their vertex data only blend through match2d (a whole-element move);
    // averaging here paired the stretching pieces of a closing pop-up box with each other and
    // the box vanished or warped for an in-between frame. It stays where it is instead.
    if (!persp) return;
    // Same matrices as last frame: anything that moved did so in its vertex data (the icons over
    // objects, sparkles: positions the game writes every frame), so average the vertices, within
    // the same limits as a vertex match
    float dist = 0;
    for (size_t i = 0; i < n; i += step)
      dist += std::sqrt(e[i].x * e[i].x + e[i].y * e[i].y + e[i].z * e[i].z);
    const float samples = (float)((n + step - 1) / step);
    if (n && vdistp(*best_draw) <= (persp ? 0.25f * samples + 0.03f * dist : 8.f * samples)) {
      prev_v = best_draw->v;
      if (repeated) take_tc_sure(*best_draw); else take_tc(*best_draw);
      if (persp) {
        ++s_ip_matched;
        // an unchanged matrix: evidence that the camera did not move
        static const float ident12[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        for (int k = 0; k < 12; ++k) s_ip_samples[k].push_back(ident12[k]);
      }
    }
    return;
  }
  if (repeated) take_tc_sure(*best_draw); else take_tc(*best_draw);
  for (size_t r = 0; r + 13 <= rec.size(); r += 13) {
    const uint32_t mi = (uint32_t)rec[r];
    const float *mc = &rec[r + 1];
    const float *mp = nullptr;
    for (size_t q = 0; q + 13 <= best_n; q += 13)
      if (best[q] == rec[r]) { mp = &best[q + 1]; break; }
    float inv[12], mid[12];
    if (!mp || !Inv34(mc, inv)) continue;
    // A piece that turned more than 60 degrees in one frame (a character spinning round) is not
    // blended: averaging matrices that far apart shrinks them towards nothing (a sleeve vanished
    // and a hand floated free for a frame). It keeps its real-frame pose.
    {
      float dot = 0, np = 0, nc = 0;
      for (int a = 0; a < 3; ++a)
        for (int b = 0; b < 3; ++b) {
          const float x = mp[4 * a + b], y = mc[4 * a + b];
          dot += x * y, np += x * x, nc += y * y;
        }
      const float tr = np > 0 && nc > 0 ? 3.f * dot / std::sqrt(np * nc) : 3.f;
      if ((tr - 1.f) * 0.5f < 0.5f) {
        static const float ident12[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        std::memcpy(corr[mi], ident12, sizeof ident12);
        have |= 1ull << mi;
        continue;
      }
    }
    for (int k = 0; k < 12; ++k) mid[k] = 0.5f * (mp[k] + mc[k]);
    Mul34(mid, inv, corr[mi]);
    have |= 1ull << mi;
    // 2D: its move predicts the elements drawn after it (a nameplate's text follows its plate)
    if (!persp && r == 0) {
      const float dx = mc[3] - mp[3], dy = mc[7] - mp[7];
      if (std::fabs(dx) + std::fabs(dy) > 0.5f) {
        s_ip_shift2d[0] = dx, s_ip_shift2d[1] = dy;
        IpMove2D mv{1e30f, 1e30f, -1e30f, -1e30f, dx, dy};
        for (size_t i = 0; i < n; ++i)
          mv.x0 = std::min(mv.x0, e[i].x), mv.y0 = std::min(mv.y0, e[i].y),
          mv.x1 = std::max(mv.x1, e[i].x), mv.y1 = std::max(mv.y1, e[i].y);
        if (n && s_ip_moves2d.size() < 256) s_ip_moves2d.push_back(mv);
      }
    }
    if (persp) std::memcpy(s_ip_corr_by_mtx[MtxHash(mc)].data(), corr[mi], sizeof(float) * 12);
    if (r == 0 && persp)
      for (int k = 0; k < 12; ++k) s_ip_samples[k].push_back(corr[mi][k]);
  }
  if (persp) ++s_ip_matched;
}

// At each XFB copy: the typical correction for the next frame, whether this in-between frame is
// fit to show (most 3D draws matched: not a camera cut or a new scene), and the frame swap.
static void InterpEndFrame() {
  if (Guided()) {  // (nothing matched or estimated)
    g_interp_mid_ok = true;
    return;
  }
  const size_t n = s_ip_samples[0].size();
  g_interp_mid_ok = s_ip_3d == 0 || s_ip_matched * 2 >= s_ip_3d;
  // the camera estimate needs a quarter of the 3D draws behind it (a few animated characters'
  // bones are no estimate of the camera); otherwise unmatched draws stay where they are
  if (n >= 4 && n * 4 >= s_ip_3d && g_interp_mid_ok) {
    for (int k = 0; k < 12; ++k) {
      auto &v = s_ip_samples[k];
      std::nth_element(v.begin(), v.begin() + n / 2, v.end());
      s_ip_global[k] = v[n / 2];
    }
  } else {
    static const float ident[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    std::memcpy(s_ip_global, ident, sizeof s_ip_global);
  }
  static const bool log = std::getenv("NWII_INTERPLOG") != nullptr;
  if (log) {
    float p50 = 0, p90 = 0, mx = 0;
    if (!s_ip_resid.empty()) {
      auto &r = s_ip_resid;
      std::sort(r.begin(), r.end());
      p50 = r[r.size() / 2]; p90 = r[r.size() * 9 / 10]; mx = r.back();
    }
    printf("[INTERP] t=%.3f draws3d=%u matched=%u (by vertices %u) ok=%d own-motion p50=%.3f p90=%.3f max=%.3f "
           "cam-t=(%.3f %.3f %.3f) unmatched-path verts=%llu\n", Elapsed(), s_ip_3d, s_ip_matched, s_ip_loose,
           (int)g_interp_mid_ok, p50, p90, mx, s_ip_global[3], s_ip_global[7], s_ip_global[11],
           (unsigned long long)s_ip_vplain);
    printf("[INTERPTC] blended %u refused: positions %u coords %u\n", s_ip_tc_ok, s_ip_tc_far, s_ip_tc_off);
    s_ip_tc_ok = s_ip_tc_far = s_ip_tc_off = 0;
    printf("[INTERPTIME] match %.2f (record %.2f search %.2f) put %.2f flush %.2f ms\n", s_ip_t_match, s_ip_t_rec,
           s_ip_t_search, s_ip_t_put, s_ip_t_flush);
    s_ip_t_rec = s_ip_t_search = s_ip_t_match = s_ip_t_put = s_ip_t_flush = 0;
    s_ip_vplain = 0;
  }
  for (auto &v : s_ip_samples) v.clear();
  s_ip_resid.clear();
  s_ip_3d = s_ip_matched = 0;
  std::swap(s_ip_prev, s_ip_cur);
  std::swap(s_ip_prev_keys, s_ip_cur_keys);
  std::swap(s_ip_prev_loose, s_ip_cur_loose);
  std::swap(s_ip_prev_mtx, s_ip_cur_mtx);
  s_ip_cur.clear();
  IpReset(s_ip_cur_keys);
  IpReset(s_ip_cur_loose);
  s_ip_cur_mtx.clear();
  s_ip_corr_by_mtx.clear();
  s_ip_loose = 0;
  s_ip_shift2d[0] = s_ip_shift2d[1] = 0;
  s_ip_moves2d.clear();
}

// Render-to-texture copies of the EFB get an in-between twin copied from layer 1, which the
// in-between frame samples instead (the game composites its depth of field and other effects
// from such copies, which would otherwise paint the real frame over the in-between one). Keyed
// by GL texture; a texture the cache re-creates under the same name loses its twin
// (nwii_forget_tex_mode).
static std::unordered_map<GLuint, std::pair<GLuint, bool>> s_twins;  // tex -> (twin, valid)
static GLuint MakeTwin(GLuint tex) {
  auto &t = s_twins[tex];
  if (!t.first) glGenTextures(1, &t.first);
  t.second = true;
  return t.first;
}
static GLuint TwinOf(GLuint tex) {
  auto it = s_twins.find(tex);
  return it != s_twins.end() && it->second.second ? it->second.first : tex;
}
static void ForgetTwin(GLuint tex) {
  auto it = s_twins.find(tex);
  if (it != s_twins.end()) it->second.second = false;
}
static GLuint Layer1Fbo() {  // reads layer 1 of the EFB colour
  MsaaResolve();  // (anti-aliasing: the resolved layers)
  static GLuint fbo = 0;
  if (!fbo) {
    glGenFramebuffers(1, &fbo);
    GLint prev = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    glFramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, ::g_efb_color_tex, 0, 1);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, prev);
  }
  return fbo;
}

// Finished frames are kept in a ring (the one on screen, those waiting, the one being drawn): the
// window shows them on a schedule (core/main.cpp), not as soon as each is copied out. Twenty: on a
// 144 or 165 Hz display a tick has up to seven pictures, drawn at once, ahead of the refreshes they're for.
constexpr unsigned kDisplayRing = 20;  // (13 waiting at most, the one up, and a tick's that come meanwhile)
static GLuint s_ring_real[kDisplayRing], s_ring_mid[kDisplayRing];
static unsigned s_ring_w[kDisplayRing], s_ring_h[kDisplayRing];
static bool s_ring_mid_ok[kDisplayRing];

// With a presenting thread (core/main.cpp, game-side interpolation) each finished picture is
// published with its texture and a fence: the presenting thread's context shares the textures
// (not the framebuffers) and waits on the fence before showing one.
static GLuint s_ring_tex[kDisplayRing];
static GLsync s_ring_fence[kDisplayRing];
static uint32_t s_ring_stamp[kDisplayRing];  // (kStampReg: 0 none)
static std::mutex s_ring_mtx;
static uint64_t s_ring_published = 0;  // pictures published (s_ring_mtx)

static GLuint MakeDisplayFbo(GLuint *tex_out = nullptr) {
  GLuint tex = 0, fbo = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 640 * nwii_display_scale(), 480 * nwii_display_scale(), 0, GL_RGBA,
               GL_UNSIGNED_BYTE, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
  if (tex_out) *tex_out = tex;
  return fbo;
}

// The in-between frame of the last XFB copy (core/main.cpp shows it before the real one)
GLuint g_display_mid_fbo = 0;
static void CaptureMidFrame(GLint sx, GLint sy_top, GLint w, GLint h) {
  const GLuint layer1 = Layer1Fbo();
  const unsigned slot = g_xfb_copies % kDisplayRing;  // (this frame's index: counted after the capture)
  if (!s_ring_mid[slot]) s_ring_mid[slot] = MakeDisplayFbo();
  g_display_mid_fbo = s_ring_mid[slot];
  const GLint S = nwii_efb_scale(), D = nwii_display_scale();
  if (std::getenv("NWII_INTERPDBG")) {
    static GLuint layer0 = 0;
    static int n = 0;
    if (!layer0) {
      glGenFramebuffers(1, &layer0);
      glBindFramebuffer(GL_FRAMEBUFFER, layer0);
      glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, ::g_efb_color_tex, 0, 0);
    }
    if (n++ % 30 == 0) {
      double sum = 0;
      unsigned char a[4], b[4];
      for (int y = 40; y < 440; y += 40)
        for (int x = 40; x < 600; x += 40) {
          glBindFramebuffer(GL_READ_FRAMEBUFFER, layer0);
          glReadPixels(x * S, y * S, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, a);
          glBindFramebuffer(GL_READ_FRAMEBUFFER, layer1);
          glReadPixels(x * S, y * S, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, b);
          sum += std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]);
        }
      GLint prog = 0;
      glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
      printf("[INTERPDBG] t=%.2f layer0 vs layer1 mean diff %.2f (tex %u, err %x)\n", Elapsed(), sum / 140, ::g_efb_color_tex, glGetError());
    }
  }
  glBindFramebuffer(GL_READ_FRAMEBUFFER, layer1);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_display_mid_fbo);
  glBlitFramebuffer(sx * S, (sy_top - h) * S, (sx + w) * S, sy_top * S, 0, (480 - h) * D, w * D, 480 * D,
                    GL_COLOR_BUFFER_BIT, S == D ? GL_NEAREST : GL_LINEAR);
}

// The camera's resolution boost (settings: photos, camera_boost): while the camera is out the EFB
// is drawn at twice the display scale (8 at most), so its view - and the photo's PNG - are sharper;
// the display pictures are scaled down from it. Switched between pictures (after one is copied
// out): the EFB's colour and depth textures get new storage under the same names (its framebuffer,
// and Layer1Fbo's, keep them) and are cleared.
static void GlsForget();
static void UpdateCameraBoost() {
  const int base = nwii_display_scale(), now = nwii_efb_scale();
  const int want = CameraOut() && nwii::runtime::settings::CameraBoost() ? std::min(8, 2 * base) : base;
  if (want == now || !::g_efb_color_tex) return;
  GLint efb = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &efb);
  const GLenum target = Interp() ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
  const GLsizei w = 640 * want, h = 480 * want;
  glBindTexture(target, ::g_efb_color_tex);
  if (Interp()) glTexImage3D(target, 0, GL_RGBA8, w, h, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  else glTexImage2D(target, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  if (::g_efb_depth_tex) {
    glBindTexture(target, ::g_efb_depth_tex);
    if (Interp()) glTexImage3D(target, 0, GL_DEPTH_COMPONENT24, w, h, 2, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
    else glTexImage2D(target, 0, GL_DEPTH_COMPONENT24, w, h, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
  }
  glBindTexture(target, 0);
  s_efb_scale_now = want;
  MsaaEnsure();  // (anti-aliasing: the multisampled EFB at the new size too)
  glBindFramebuffer(GL_FRAMEBUFFER, efb);
  glDisable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glDepthMask(GL_TRUE);
  glViewport(0, 0, w, h);
  glClearColor(0, 0, 0, 1);
  glClearDepth(1.0);
  EfbDirty(), glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  GlsForget();
  std::printf("[CAMERA] drawing at %dx (%dx%d)%s\n", want, (int)w, (int)h, want > base ? " while the camera is out" : "");
}

static void SaveFramePPM(const char *path, GLuint src);
namespace { void ShaderWarmStep(); }  // (shader pre-warming, below: SetupDrawState)
static uint64_t s_xfb_copies = 0;  // (pictures finished)
static void CaptureXfbCopy() {
  ++s_xfb_copies;
  s_persp_min_prev = s_persp_min_now, s_persp_min_now = 1e30f;
  if (const char *fl = std::getenv("NWII_FRAMELOG")) {
    // NWII_FRAMELOG=<from>,<to>: each frame's copies and draw count in that window
    static double from = std::atof(fl), to = std::strchr(fl, ',') ? std::atof(std::strchr(fl, ',') + 1) : 1e9;
    if (Elapsed() >= from && Elapsed() <= to)
      printf("[FRAME] t=%.3f draws=%u %s\n", Elapsed(), s_draws_since_xfb, s_blk_events.c_str());
    if (!std::getenv("NWII_BLACKLOG")) { s_blk_events.clear(); s_draws_since_xfb = 0; }
  }
  {
    // log XFB copies whose rectangle or destination differs from the last one
    static uint32_t last_key = 0, last_dest = 0;
    const uint32_t key = g_state.efbSrcX | g_state.efbSrcY << 10 | (g_state.efbW << 20) ^ g_state.efbH;
    if (key != last_key) {
      printf("[XFBCOPY] t=%.2f src=%u,%u size=%ux%u dest=%08X (prev dest %08X)\n", Elapsed(), g_state.efbSrcX,
             g_state.efbSrcY, g_state.efbW, g_state.efbH, g_state.efbCopyDest, last_dest);
      last_key = key;
    }
    last_dest = g_state.efbCopyDest;
  }
  if (s_wide_cover) {
    // widescreen: a narrowed full-screen picture (the map) gets black sides, as on a 4:3 screen
    const GLint S = nwii_efb_scale();
    GLint vp[4];
    glGetIntegerv(GL_VIEWPORT, vp);
    glEnable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 1);
    glScissor(0, 0, 80 * S, 480 * S);
    EfbDirty(), glClear(GL_COLOR_BUFFER_BIT);
    glScissor(560 * S, 0, 80 * S, 480 * S);
    EfbDirty(), glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    s_wide_cover = false;
  }
  const GLint w = std::min<uint32_t>(g_state.efbW, 640);
  const GLint h = std::min<uint32_t>(g_state.efbH, 480);
  const GLint sx = g_state.efbSrcX, sy_top = 480 - (GLint)g_state.efbSrcY;
  GLint efb = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &efb);
  if (Guided() && !GuidedOff()) {
    // the in-between picture (the EFB's layer 1) is a picture of its own, shown before this one,
    // as the game's own in-between pictures are
    const unsigned mslot = g_xfb_copies % kDisplayRing;
    if (!s_ring_real[mslot]) s_ring_real[mslot] = MakeDisplayFbo(&s_ring_tex[mslot]);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, Layer1Fbo());
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_ring_real[mslot]);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    const GLint S = nwii_efb_scale(), D = nwii_display_scale();
    glBlitFramebuffer(sx * S, (sy_top - h) * S, (sx + w) * S, sy_top * S, 0, (480 - h) * D, w * D, 480 * D,
                      GL_COLOR_BUFFER_BIT, S == D ? GL_NEAREST : GL_LINEAR);
    s_ring_w[mslot] = w, s_ring_h[mslot] = h;
    ++g_xfb_copies;
    if (nwii_present_thread_on()) {
      std::lock_guard<std::mutex> lk(s_ring_mtx);
      if (s_ring_fence[mslot]) glDeleteSync(s_ring_fence[mslot]);
      s_ring_fence[mslot] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
      s_ring_stamp[mslot] = 0;
      s_ring_published = g_xfb_copies;
    }
  }
  const unsigned slot = g_xfb_copies % kDisplayRing;  // ring slot of this frame (see MakeDisplayFbo)
  if (!s_ring_real[slot]) s_ring_real[slot] = MakeDisplayFbo(&s_ring_tex[slot]);
  g_display_fbo = s_ring_real[slot];
  glBindFramebuffer(GL_READ_FRAMEBUFFER, EfbRead(efb));
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_display_fbo);
  glDisable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  // same bottom-left layout as the EFB: source top row lands at the top
  {
    const GLint S = nwii_efb_scale(), D = nwii_display_scale();  // the EFB S x, the display pictures D x 640x480
    glBlitFramebuffer(sx * S, (sy_top - h) * S, (sx + w) * S, sy_top * S, 0, (480 - h) * D, w * D, 480 * D,
                      GL_COLOR_BUFFER_BIT, S == D ? GL_NEAREST : GL_LINEAR);
  }
  {
    // NWII_SHOTXFB=<reads>[,<count>]: once the controller has been read <reads> times (a replayed
    // route's moment), save every picture the game copies out - in-between and real ones in turn -
    // as xfb_<k>.ppm (16 unless given), whatever the display shows
    static unsigned long long xfb_at = ~0ull;
    static int xfb_n = 16, xfb_k = 0;
    static const bool xfb_init = [] {
      if (const char *e = std::getenv("NWII_SHOTXFB")) {
        xfb_at = std::strtoull(e, nullptr, 10);
        if (const char *c = std::strchr(e, ',')) xfb_n = std::atoi(c + 1);
      }
      return true;
    }();
    (void)xfb_init;
    if (xfb_k < xfb_n && nwii_input_reads() >= xfb_at) {
      char name[64];
      std::snprintf(name, sizeof name, "xfb_%03d.ppm", xfb_k++);
      SaveFramePPM(name, g_display_fbo);
    }
  }
  if (Guided()) {
    InterpEndFrame();
    // NWII_SHOTPAIRS=<s>[,<count>[,<every>]] as below (the in-between picture is the ring slot
    // before this one); with <every>, another <count> every <every> seconds, numbered from 100 * batch.
    // r<n> for <s>: once the controller has been read n times (a replayed route's moment)
    static double pairs_at = -1;
    static int pairs_n = 6, batch = 0, pairs = 0;
    static double every = 0;
    static unsigned long long pairs_reads = 0;
    static const bool init = [] {
      if (const char *e = std::getenv("NWII_SHOTPAIRS")) {
        if (e[0] == 'r') pairs_reads = std::strtoull(e + 1, nullptr, 10), pairs_at = 0;
        else pairs_at = std::atof(e);
        if (const char *c = std::strchr(e, ',')) {
          pairs_n = std::atoi(c + 1);
          if (const char *c2 = std::strchr(c + 1, ',')) every = std::atof(c2 + 1);
        }
      }
      return true;
    }();
    (void)init;
    if (pairs_at >= 0 && Elapsed() >= pairs_at && nwii_input_reads() >= pairs_reads && pairs < pairs_n) {
      char name[64];
      std::snprintf(name, sizeof name, "pair_%d_mid.ppm", 100 * batch + pairs);
      SaveFramePPM(name, s_ring_real[(slot + kDisplayRing - 1) % kDisplayRing]);
      std::snprintf(name, sizeof name, "pair_%d.ppm", 100 * batch + pairs);
      SaveFramePPM(name, g_display_fbo);
      if (++pairs == pairs_n && every > 0) pairs = 0, ++batch, pairs_at += every;
    }
  }
  if (Interp() && !Guided()) {
    CaptureMidFrame(sx, sy_top, w, h);
    InterpEndFrame();
    s_ring_mid_ok[slot] = g_interp_mid_ok;
    // NWII_SHOTPAIRS=<s>[,<count>]: from s seconds, save the next frames (6 unless given) and
    // their in-between frames (pair_<n>_mid.ppm comes before pair_<n>.ppm on screen)
    static const double pairs_at = [] { const char *e = std::getenv("NWII_SHOTPAIRS"); return e ? std::atof(e) : -1.0; }();
    static const int pairs_n = [] {
      const char *e = std::getenv("NWII_SHOTPAIRS");
      const char *c = e ? std::strchr(e, ',') : nullptr;
      return c ? std::atoi(c + 1) : 6;
    }();
    static int pairs = 0;
    if (pairs_at >= 0 && Elapsed() >= pairs_at && pairs < pairs_n) {
      char name[64];
      std::snprintf(name, sizeof name, "pair_%d_mid.ppm", pairs);
      SaveFramePPM(name, g_display_mid_fbo);
      std::snprintf(name, sizeof name, "pair_%d.ppm", pairs);
      SaveFramePPM(name, g_display_fbo);
      ++pairs;
    }
  }
  glBindFramebuffer(GL_FRAMEBUFFER, efb);
  g_display_w = w;
  g_display_h = h;
  s_ring_w[slot] = w, s_ring_h[slot] = h;
  WideEndFrame();
  ++g_xfb_copies;
  if (nwii_present_thread_on()) {
    std::lock_guard<std::mutex> lk(s_ring_mtx);
    if (s_ring_fence[slot]) glDeleteSync(s_ring_fence[slot]);
    s_ring_fence[slot] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glFlush();  // (so the fence reaches the GPU for the other context to wait on)
    s_ring_stamp[slot] = s_stamp_next;
    s_ring_published = g_xfb_copies;
  }
  s_stamp_next = 0;
  UpdateCameraBoost();
  ShaderWarmStep();
  {
    // per-frame line for a running F9 capture: draws and renderer time since the last frame
    // (the totals are running counters; the 5-second [STAT] line resets the timers)
    static uint64_t last_draws = 0, last_parse = 0, last_render = 0;
    auto delta = [](uint64_t now, uint64_t &last) { const uint64_t d = now >= last ? now - last : now; last = now; return d; };
    const uint64_t dd = delta(g_stat_draws, last_draws), dp = delta(g_stat_parse_us, last_parse),
                   dr = delta(g_stat_render_us, last_render);
    nwii_perf_frame(Elapsed(), (unsigned)dd, dp, dr);
  }
  // NWII_GREENLOG: save any presented frame with a patch of saturated green
  // (debugging a one-frame flash) as green_<seconds>.ppm.
  // NWII_FLICKERLOG: catch one-frame flicker. Frames are compared on a grid
  // of 16x16 cells; when some cells change in frame B and change back in C
  // (A and C alike there, B different), frames A, B and C are saved as
  // flicker_<s>_a/b/c.ppm with the cells listed in the log.
  static const bool flicker_log = std::getenv("NWII_FLICKERLOG") != nullptr;
  // With NWII_FLICKERLOG, the last 15 presented frames are kept; pressing F12
  // saves them as press<N>_<k>.ppm (k = 00 oldest .. 14 newest) so a flicker
  // seen while playing can be caught by hand.
  if (flicker_log) {
    constexpr int kRing = 15;
    static std::vector<unsigned char> ring[kRing];
    static int ring_pos = 0, ring_count = 0, presses = 0;
    static bool was_down = false;
    std::vector<unsigned char> &slot = ring[ring_pos];
    slot.resize((size_t)640 * h * 3);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, g_display_fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    nwii_read_efb_pixels(0, 480 - h, 640, h, GL_RGB, slot.data());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, EfbRead(efb));
    ring_pos = (ring_pos + 1) % kRing;
    if (ring_count < kRing) ring_count++;
    const Uint8 *keys = SDL_GetKeyboardState(nullptr);
    const bool down = keys && keys[SDL_SCANCODE_F12];
    if (down && !was_down) {
      ++presses;
      for (int k = 0; k < ring_count; k++) {
        const auto &fr = ring[(ring_pos - ring_count + k + kRing) % kRing];
        char name[64];
        std::snprintf(name, sizeof name, "press%d_%02d.ppm", presses, k);
        if (FILE *fp = std::fopen(name, "wb")) {
          std::fprintf(fp, "P6\n640 %d\n255\n", h);
          for (int y = h - 1; y >= 0; --y) std::fwrite(&fr[(size_t)y * 640 * 3], 1, 640 * 3, fp);
          std::fclose(fp);
        }
      }
      printf("[FLICKER] F12 at t=%.2f: saved %d frames as press%d_*.ppm\n", Elapsed(), ring_count, presses);
    }
    was_down = down;
  }
  if (flicker_log && std::getenv("NWII_FLICKERAUTO")) {
    g_ftex_on = true;
    static std::set<std::string> ftex[3];
    ftex[0].swap(ftex[1]);
    ftex[1].swap(ftex[2]);
    ftex[2].swap(g_ftex_cur);
    g_ftex_cur.clear();
    static std::vector<DrawFP> fps[3];
    fps[0].swap(fps[1]);
    fps[1].swap(fps[2]);
    fps[2].swap(g_fp_cur);
    g_fp_cur.clear();
    static uint32_t bp0[3][256], xf0[3][256];
    std::memcpy(bp0[0], bp0[1], sizeof bp0[0]); std::memcpy(bp0[1], bp0[2], sizeof bp0[0]);
    std::memcpy(xf0[0], xf0[1], sizeof xf0[0]); std::memcpy(xf0[1], xf0[2], sizeof xf0[0]);
    std::memcpy(bp0[2], g_fp_bp0, sizeof bp0[0]); std::memcpy(xf0[2], g_fp_xf0, sizeof xf0[0]);
    constexpr int CW = 40, CH = 28;  // 640x448 in 16x16 cells
    static std::vector<unsigned char> f[3];
    static std::vector<float> cells[3];
    static int have = 0;
    std::vector<unsigned char> px((size_t)640 * h * 3);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, g_display_fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    nwii_read_efb_pixels(0, 480 - h, 640, h, GL_RGB, px.data());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, EfbRead(efb));
    std::vector<float> c((size_t)CW * CH * 3, 0.f);
    for (int y = 0; y < h && y < CH * 16; y++)
      for (int x = 0; x < 640; x++) {
        const unsigned char *q = &px[((size_t)(h - 1 - y) * 640 + x) * 3];
        float *cc = &c[((size_t)(y / 16) * CW + x / 16) * 3];
        cc[0] += q[0]; cc[1] += q[1]; cc[2] += q[2];
      }
    for (auto &v : c) v /= 256.f;
    f[0].swap(f[1]); f[1].swap(f[2]); f[2].swap(px);
    cells[0].swap(cells[1]); cells[1].swap(cells[2]); cells[2].swap(c);
    if (++have >= 3) {
      int flick = 0, moving = 0;
      std::string list;
      for (int i = 0; i < CW * CH; i++) {
        float dab = 0, dbc = 0, dac = 0;
        for (int k = 0; k < 3; k++) {
          dab += std::fabs(cells[0][i * 3 + k] - cells[1][i * 3 + k]);
          dbc += std::fabs(cells[1][i * 3 + k] - cells[2][i * 3 + k]);
          dac += std::fabs(cells[0][i * 3 + k] - cells[2][i * 3 + k]);
        }
        if (dac > 30) moving++;
        if (dab > 60 && dbc > 60 && dac < 15) {
          if (flick < 12) list += " " + std::to_string(i % CW * 16) + "," + std::to_string(i / CW * 16);
          flick++;
        }
      }
      // a few cells and a mostly still picture: not motion, not a scene cut
      if (flick >= 2 && moving < CW * CH / 3) {
        static int saved = 0;
        printf("[FLICKER] t=%.2f cells=%d (x,y:%s)\n", Elapsed(), flick, list.c_str());
        // draws whose fingerprint part differs in b while a and c agree; draws
        // are matched by (vertex count, primitive, textures) near the same index
        {
          auto match = [](const std::vector<DrawFP> &f, size_t i, const DrawFP &d) -> const DrawFP * {
            const DrawFP *best = nullptr;
            long bestd = 99;
            for (long j = (long)i - 4; j <= (long)i + 4; j++) {
              if (j < 0 || j >= (long)f.size()) continue;
              const DrawFP &e = f[j];
              if (e.n == d.n && e.prim == d.prim && e.tex0 == d.tex0 && e.texs == d.texs &&
                  std::labs(j - (long)i) < bestd) { best = &e; bestd = std::labs(j - (long)i); }
            }
            return best;
          };
          int shown = 0;
          for (size_t i = 0; i < fps[1].size() && shown < 12; i++) {
            const DrawFP &Bf = fps[1][i];
            const DrawFP *A = match(fps[0], i, Bf), *C = match(fps[2], i, Bf);
            if (!A || !C) {
              printf("[FLICKER]   draw %zu n=%u prim=%02X tex0=%08X has no match in a/c\n", i, Bf.n, Bf.prim, Bf.tex0);
              shown++;
              continue;
            }
            std::string what;
            auto chk = [&](const char *nm, uint32_t a, uint32_t b, uint32_t c) {
              if (a == c && a != b) what += std::string(" ") + nm;
            };
            chk("pos", A->pos, Bf.pos, C->pos); chk("nrm", A->nrm, Bf.nrm, C->nrm); chk("col", A->col, Bf.col, C->col);
            chk("uv", A->uv, Bf.uv, C->uv); chk("gen", A->gen, Bf.gen, C->gen);
            chk("shader", A->shader, Bf.shader, C->shader); chk("mtx", A->mtx, Bf.mtx, C->mtx);
            if (!what.empty()) {
              printf("[FLICKER]   draw %zu n=%u prim=%02X tex0=%08X differs:%s\n", i, Bf.n, Bf.prim, Bf.tex0, what.c_str());
              shown++;
            }
          }
        }
        // registers at the first draw that differ in b while a and c agree
        {
          std::string r;
          for (int k = 0; k < 256; k++)
            if (bp0[0][k] == bp0[2][k] && bp0[1][k] != bp0[0][k]) {
              char e[48]; std::snprintf(e, sizeof e, " bp%02X:%06X->%06X", k, bp0[0][k], bp0[1][k]); r += e;
            }
          for (int k = 0; k < 256; k++)
            if (xf0[0][k] == xf0[2][k] && xf0[1][k] != xf0[0][k]) {
              char e[48]; std::snprintf(e, sizeof e, " xf%03X:%08X->%08X", 0x1000 + k, xf0[0][k], xf0[1][k]); r += e;
            }
          if (!r.empty()) printf("[FLICKER]   first-draw regs:%s\n", r.c_str());
        }
        // textures only the odd frame (b) used, and ones it lacked that a and c both used
        for (const auto &e : ftex[1])
          if (!ftex[0].count(e) && !ftex[2].count(e)) printf("[FLICKER]   only-b %s\n", e.c_str());
        for (const auto &e : ftex[0])
          if (ftex[2].count(e) && !ftex[1].count(e)) printf("[FLICKER]   missing-b %s\n", e.c_str());
        // NWII_FLICKERFROM=<s>: only save flickers from s seconds on
        static const double save_from = std::getenv("NWII_FLICKERFROM") ? std::atof(std::getenv("NWII_FLICKERFROM")) : 0;
        if (Elapsed() >= save_from && saved++ < 40) {
          const char *tag[3] = {"a", "b", "c"};
          for (int k = 0; k < 3; k++) {
            char name[64];
            std::snprintf(name, sizeof name, "flicker_%07.2f_%s.ppm", Elapsed(), tag[k]);
            if (FILE *fp = std::fopen(name, "wb")) {
              std::fprintf(fp, "P6\n640 %d\n255\n", h);
              for (int y = h - 1; y >= 0; --y) std::fwrite(&f[k][(size_t)y * 640 * 3], 1, 640 * 3, fp);
              std::fclose(fp);
            }
          }
        }
      }
    }
  }
  static const bool green_log = std::getenv("NWII_GREENLOG") != nullptr;
  // NWII_BLACKLOG: save any presented frame that is (nearly) black right
  // after a bright one, plus the frame before it (black_<s>.ppm, prev_<s>.ppm)
  static const bool black_log = std::getenv("NWII_BLACKLOG") != nullptr;
  if (black_log) {
    static std::vector<unsigned char> px(640 * 480 * 3), last(640 * 480 * 3);
    static double last_mean = 0;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, g_display_fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    nwii_read_efb_pixels(0, 480 - h, 640, h, GL_RGB, px.data());
    double sum = 0;
    const size_t n = (size_t)640 * h * 3;
    for (size_t i = 0; i < n; i += 3) sum += px[i] + px[i + 1] + px[i + 2];
    const double mean = sum / (n ? n : 1);
    if (mean < 6 && last_mean > 40) {
      static int saved = 0;
      if (saved++ < 20) {
        auto save = [&](const char *pfx, std::vector<unsigned char> &b) {
          char name[64];
          std::snprintf(name, sizeof name, "%s_%07.2f.ppm", pfx, Elapsed());
          if (FILE *f = std::fopen(name, "wb")) {
            std::fprintf(f, "P6\n640 %d\n255\n", h);
            for (int y = h - 1; y >= 0; --y) std::fwrite(&b[(size_t)y * 640 * 3], 1, 640 * 3, f);
            std::fclose(f);
          }
        };
        save("black", px);
        save("prev", last);
      }
      printf("[BLACK] events: %s\n", s_blk_events.c_str());
      printf("[BLACK] t=%.2f mean=%.1f prev=%.1f copy src=%u,%u %ux%u dest=%08X draws=%u batches=%u\n",
             Elapsed(), mean, last_mean, g_state.efbSrcX, g_state.efbSrcY, g_state.efbW, g_state.efbH,
             g_state.efbCopyDest, s_draws_since_xfb, s_batches_since_xfb);
    }
    {
      static int good = 0;
      if (mean > 40 && ++good % 600 == 0)
        printf("[GOODFRAME] t=%.2f mean=%.1f events: %s\n", Elapsed(), mean, s_blk_events.c_str());
    }
    last_mean = mean;
    last.swap(px);
    s_draws_since_xfb = s_batches_since_xfb = 0;
    s_blk_events.clear();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, EfbRead(efb));
  }
  if (green_log) {
    static std::vector<unsigned char> px(640 * 480 * 3);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, g_display_fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    nwii_read_efb_pixels(0, 0, 640, 480, GL_RGB, px.data());
    int n = 0;
    for (size_t i = 0; i < px.size(); i += 3)
      if (px[i + 1] > 150 && px[i] < 100 && px[i + 2] < 100 && px[i + 1] > 2 * px[i]) ++n;
    if (n > 300) {
      char name[64];
      std::snprintf(name, sizeof name, "green_%07.2f.ppm", Elapsed());
      if (FILE *f = std::fopen(name, "wb")) {
        std::fprintf(f, "P6\n640 480\n255\n");
        for (int y = 479; y >= 0; --y) std::fwrite(&px[(size_t)y * 640 * 3], 1, 640 * 3, f);
        std::fclose(f);
      }
      printf("[GREEN] %s n=%d\n", name, n);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, EfbRead(efb));
  }
}
static double g_dump_label = 0;

// A program's compile and link, started (a driver with parallel shader compiling - ShaderWarm -
// does it in the background until the program's status is asked for)
static GLuint StartProgram(const char *vs, const char *fs) {
  GLuint v = glCreateShader(GL_VERTEX_SHADER);
  glShaderSource(v, 1, &vs, nullptr);
  glCompileShader(v);
  GLuint f = glCreateShader(GL_FRAGMENT_SHADER);
  glShaderSource(f, 1, &fs, nullptr);
  glCompileShader(f);
  GLuint p = glCreateProgram();
  glAttachShader(p, v);
  glAttachShader(p, f);
  glLinkProgram(p);
  glDeleteShader(v);  // (flagged: they go with the program)
  glDeleteShader(f);
  return p;
}
// ...and finished: waits for it, and reports a failure
static void CheckProgram(GLuint p) {
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) {
    static int reported = 0;
    if (reported++ < 5) {
      char log[1024] = {0};
      glGetProgramInfoLog(p, sizeof log - 1, nullptr, log);
      std::fprintf(stderr, "[GX] shader failed to build: %s\n", log);
    }
  }
}
static GLuint CompileShader(const char *vs, const char *fs) {
  struct HitchTimer {  // (a shader compiled while playing: a likely hitch, on the Deck's driver above all)
    std::chrono::steady_clock::time_point t = std::chrono::steady_clock::now();
    ~HitchTimer() {
      if (nwii_hitch_on())
        nwii_hitch_event("shader compiled (" + std::to_string(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count()) + " ms)");
    }
  } hitch_timer;
  const GLuint p = StartProgram(vs, fs);
  CheckProgram(p);
  return p;
}

// Points the vertex inputs at the batch's layout starting at byte `base` of the bound buffer;
// texcoord inputs the batch doesn't carry are switched off (they read (0,0,0,1)).
static void SetVertexLayout(size_t base) {
  const GLsizei stride = (GLsizei)(BatchStride() * sizeof(float));
  auto at = [&](size_t floats) { return (void *)(base + floats * sizeof(float)); };
  glEnableVertexAttribArray(0);
  glEnableVertexAttribArray(1);
  glEnableVertexAttribArray(3);
  glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, at(0));
  glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, stride, at(3));
  glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, stride, at(7));
  // texcoords 0-7 at locations 4-11
  static int enabled = -1;
  for (int t = 0; t < 8; t++) {
    const bool on = t < s_batch_nt;
    if (on) glVertexAttribPointer(4 + t, 3, GL_FLOAT, GL_FALSE, stride, at(10 + 3 * t));
    if (enabled < 0 || (t < enabled) != on) {
      if (on) glEnableVertexAttribArray(4 + t);
      else glDisableVertexAttribArray(4 + t);
    }
  }
  enabled = s_batch_nt;
  if (Interp()) {
    static bool mid_on = false;
    if (!mid_on) { glEnableVertexAttribArray(12); mid_on = true; }
    glVertexAttribPointer(12, 3, GL_FLOAT, GL_FALSE, stride, at(10 + 3 * (size_t)s_batch_nt));
    // in-between texcoords 0-3 at locations 2, 13, 14, 15 (the only free ones under 16); a batch
    // without them points these at the real texcoords (the shader reads them either way)
    static const GLuint loc[4] = {2, 13, 14, 15};
    static int mid_tc_on = 0;
    const int mt = (int)MidTexCoords(), on = std::min(s_batch_nt, 4);
    for (int t = 0; t < 4; ++t) {
      if (t < on)
        glVertexAttribPointer(loc[t], 3, GL_FLOAT, GL_FALSE, stride,
                              t < mt ? at(13 + 3 * (size_t)s_batch_nt + 3 * t) : at(10 + 3 * (size_t)t));
      if ((t < on) != (t < mid_tc_on)) {
        if (t < on) glEnableVertexAttribArray(loc[t]);
        else glDisableVertexAttribArray(loc[t]);
      }
    }
    mid_tc_on = on;
  }
}

// The draw state set before every draw run (depth, blend, cull, viewport, scissor, program)
// usually matches the last run's, and each redundant call still made the driver re-check state at
// the next draw (~3 us a draw call in Harmonica Town). These remember what was last set and skip
// repeats. Code that sets the same state directly (texture copies, clears) is followed by
// GlsForget(). NWII_NOSTATECACHE=1 sends everything as before.
struct GlsState {
  int caps[4];  // depth test, blend, cull, scissor: -1 unknown
  GLenum depth_func, blend_eq, blend_src, blend_dst, cull_face, front_face;
  int depth_mask, color_mask, program, vao;
  GLint vp[4], sc[4];
  double dr[2];
};
static GlsState s_gls;
// texture binds: unit -> texture (0 unknown) and the active unit (-1 unknown); forgotten with the
// rest, and whenever the texture cache creates or deletes a texture
static GLuint s_gls_tex[16];
static int s_gls_unit = -1;
static uint64_t s_gls_tex_gen = 0;
static void GlsForget() {
  std::memset(&s_gls, 0xFF, sizeof s_gls);
  s_gls.dr[0] = s_gls.dr[1] = -1;
  std::memset(s_gls_tex, 0, sizeof s_gls_tex);
  s_gls_unit = -1;
}
static bool GlsOff() { static const bool off = std::getenv("NWII_NOSTATECACHE") != nullptr; return off; }
static void GlsActiveUnit(int u) {
  if (!GlsOff() && s_gls_unit == u) return;
  s_gls_unit = u;
  glActiveTexture(GL_TEXTURE0 + u);
}
static void GlsBindTex(int u, GLuint tex) {
  if (s_gls_tex_gen != hle::nwii_tex_objects_gen) {
    s_gls_tex_gen = hle::nwii_tex_objects_gen;
    std::memset(s_gls_tex, 0, sizeof s_gls_tex);
    s_gls_unit = -1;
  }
  if (!GlsOff() && s_gls_tex[u] == tex) return;
  GlsActiveUnit(u);
  glBindTexture(GL_TEXTURE_2D, tex);
  s_gls_tex[u] = tex;
  ++s_rt.binds;
}
static void GlsCap(int i, GLenum cap, bool on) {
  if (!GlsOff() && s_gls.caps[i] == (int)on) return;
  s_gls.caps[i] = on;
  ++s_rt.states;
  if (on) glEnable(cap); else glDisable(cap);
}
static void GlsDepthTest(bool on) { GlsCap(0, GL_DEPTH_TEST, on); }
static void GlsBlend(bool on) { GlsCap(1, GL_BLEND, on); }
static void GlsCull(bool on) { GlsCap(2, GL_CULL_FACE, on); }
static void GlsScissorTest(bool on) { GlsCap(3, GL_SCISSOR_TEST, on); }
static void GlsDepthFunc(GLenum f) { if (GlsOff() || s_gls.depth_func != f) glDepthFunc(s_gls.depth_func = f); }
static void GlsDepthMask(GLboolean m) { if (GlsOff() || s_gls.depth_mask != m) glDepthMask((GLboolean)(s_gls.depth_mask = m)); }
static void GlsColorMask(GLboolean c, GLboolean a) {
  const int v = c | a << 1;
  if (!GlsOff() && s_gls.color_mask == v) return;
  s_gls.color_mask = v;
  glColorMask(c, c, c, a);
}
static void GlsBlendEquation(GLenum e) { if (GlsOff() || s_gls.blend_eq != e) glBlendEquation(s_gls.blend_eq = e); }
static void GlsBlendFunc(GLenum src, GLenum dst) {
  if (!GlsOff() && s_gls.blend_src == src && s_gls.blend_dst == dst) return;
  glBlendFunc(s_gls.blend_src = src, s_gls.blend_dst = dst);
}
static void GlsCullFace(GLenum f) { if (GlsOff() || s_gls.cull_face != f) glCullFace(s_gls.cull_face = f); }
static void GlsFrontFace(GLenum f) { if (GlsOff() || s_gls.front_face != f) glFrontFace(s_gls.front_face = f); }
static void GlsViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
  if (!GlsOff() && s_gls.vp[0] == x && s_gls.vp[1] == y && s_gls.vp[2] == w && s_gls.vp[3] == h) return;
  s_gls.vp[0] = x, s_gls.vp[1] = y, s_gls.vp[2] = w, s_gls.vp[3] = h;
  glViewport(x, y, w, h);
}
static void GlsScissor(GLint x, GLint y, GLsizei w, GLsizei h) {
  if (!GlsOff() && s_gls.sc[0] == x && s_gls.sc[1] == y && s_gls.sc[2] == w && s_gls.sc[3] == h) return;
  s_gls.sc[0] = x, s_gls.sc[1] = y, s_gls.sc[2] = w, s_gls.sc[3] = h;
  glScissor(x, y, w, h);
}
static void GlsDepthRange(double n, double f) {
  if (!GlsOff() && s_gls.dr[0] == n && s_gls.dr[1] == f) return;
  s_gls.dr[0] = n, s_gls.dr[1] = f;
  glDepthRange(n, f);
}
static void GlsBindVertexArray(GLuint v) {
  if (GlsOff() || s_gls.vao != (int)v) glBindVertexArray((GLuint)(s_gls.vao = (int)v)), ++s_rt.states;
}
static void GlsUseProgram(GLuint p) {
  if (GlsOff() || s_gls.program != (int)p) glUseProgram((GLuint)(s_gls.program = (int)p)), ++s_rt.programs;
}

// Vertex ring kept mapped for the whole run (ARB_buffer_storage): each batch is copied in at a
// multiple of its vertex size and drawn from there with glDrawArrays' first vertex, so the vertex
// layout is only set again when the vertex size changes. Mapping and unmapping per draw and
// re-pointing the attributes were ~1/4 of the time per draw call in Harmonica Town. The ring is
// split in four; each quarter is fenced when left and waited for before it is written again.
// NWII_NOPERSISTENT=1 uses the mapped-per-draw ring below.
static int s_layout_stride = -1, s_layout_nt = -1;
static GLuint s_persist_vbo = 0;
struct VertexRing {
  static constexpr size_t kRing = 64u << 20, kPart = kRing / 4;
  GLuint vbo = 0;
  char *mem = nullptr;
  bool tried = false;
  size_t off = 0, cur = 0;  // where the next batch may go; the quarter being written
  GLsync fence[4] = {};
  size_t at = 0;            // the batch being built in place (RingBegin)
};
static VertexRing s_ring;
static bool RingOn() {
  VertexRing &r = s_ring;
  if (!r.tried) {
    r.tried = true;
    using BufferStorage = void (*)(GLenum, GLsizeiptr, const void *, GLbitfield);
    bool ext = false;
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n && !ext; ++i)
      ext = std::strcmp((const char *)glGetStringi(GL_EXTENSIONS, i), "GL_ARB_buffer_storage") == 0;
    auto storage = ext ? (BufferStorage)SDL_GL_GetProcAddress("glBufferStorage") : nullptr;
    if (storage && !std::getenv("NWII_NOPERSISTENT")) {
      constexpr GLbitfield kPersistent = 0x0040, kCoherent = 0x0080;  // GL_MAP_PERSISTENT/COHERENT_BIT
      glGenBuffers(1, &r.vbo);
      glBindBuffer(GL_ARRAY_BUFFER, r.vbo);
      storage(GL_ARRAY_BUFFER, VertexRing::kRing, nullptr, GL_MAP_WRITE_BIT | kPersistent | kCoherent);
      r.mem = (char *)glMapBufferRange(GL_ARRAY_BUFFER, 0, VertexRing::kRing, GL_MAP_WRITE_BIT | kPersistent | kCoherent);
      if (!r.mem) { glDeleteBuffers(1, &r.vbo); r.vbo = 0; }
    }
    printf("[GL] vertex ring: %s\n", r.mem ? "persistent mapping" : "mapped per draw");
  }
  return r.mem != nullptr;
}
// The offset (a multiple of stride) where `bytes` fit in the current quarter, or in the next one:
// batches never straddle quarters, each fenced (after its last draw) when left and waited for
// (until the GPU is done reading it) before it is written again
static size_t RingPlace(size_t bytes, size_t stride) {
  VertexRing &r = s_ring;
  auto align = [&](size_t o) { return (o + stride - 1) / stride * stride; };
  size_t at = align(r.off);
  if (at + bytes > (r.cur + 1) * VertexRing::kPart) {
    if (r.fence[r.cur]) glDeleteSync(r.fence[r.cur]);
    r.fence[r.cur] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    r.cur = (r.cur + 1) % 4;
    if (r.fence[r.cur]) {
      glClientWaitSync(r.fence[r.cur], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
      glDeleteSync(r.fence[r.cur]);
      r.fence[r.cur] = nullptr;
    }
    at = align(r.cur * VertexRing::kPart);
  }
  return at;
}
// A new batch's place in the ring: the rest of the quarter (a new quarter if under 256 KB are left)
static float *RingBegin(size_t &room) {
  static const bool direct = std::getenv("NWII_RINGDIRECT") != nullptr;
  if (!direct || !RingOn()) return nullptr;
  const size_t stride = BatchStride() * sizeof(float);
  VertexRing &r = s_ring;
  r.at = RingPlace(256u << 10, stride);
  room = ((r.cur + 1) * VertexRing::kPart - r.at) / sizeof(float);
  return reinterpret_cast<float *>(r.mem + r.at);
}
// The batch to draw from the ring (first: its first vertex there): built in place, or copied in
static bool PersistentPut(size_t bytes, GLint &first) {
  VertexRing &r = s_ring;
  const size_t stride = BatchStride() * sizeof(float);
  if (s_batch.ring) {
    r.off = r.at + bytes;
  } else {
    if (!RingOn() || bytes + stride > VertexRing::kPart) return false;
    r.at = RingPlace(bytes, stride);
    std::memcpy(r.mem + r.at, s_batch.data(), bytes);
    r.off = r.at + bytes;
  }
  s_persist_vbo = r.vbo;
  first = (GLint)(r.at / stride);
  return true;
}

// ---- Models drawn from raw vertices (gx/mesh_cache.h) ----
// A run of them within the open batch: like the batch's own vertices, drawn by FlushBatch with the
// state the batch was set up with. Only one of the two is ever waiting, so the order stays the game's.
struct MeshDraw { GLuint vao; GLint first; GLsizei count; GLuint rec; };
static std::vector<MeshDraw> s_mesh_run;
using DrawBaseInstance = void (*)(GLenum, GLint, GLsizei, GLsizei, GLuint);
static DrawBaseInstance s_draw_base = nullptr;
static void (*s_attrib_divisor)(GLuint, GLuint) = nullptr;
constexpr int kRecUnit = 20;  // the texture unit of the records' buffer (0-15: the game's textures)
// The records: a ring of them, in quarters fenced like the vertex ring's. Record 0 is never used (the
// shader's "already transformed"); each draw's number reaches the shader as an instanced input read
// from s_rec_ids at the draw's base instance.
struct RecRing {
  static constexpr GLuint kPart = 4096, kAll = kPart * 4;
  GLuint buf = 0, tex = 0;
  MeshRec *mem = nullptr;
  GLuint next = 1, cur = 0;
  GLsync fence[4] = {};
};
static RecRing s_rec;
static GLuint s_rec_ids = 0;
// The kept models' vertices: buffers of 8 MB, each for one number of texture coordinates
struct MeshArena {
  GLuint vbo = 0, vao = 0;
  int nt = 0;
  std::map<uint32_t, uint32_t> free;  // first vertex -> vertices
};
static std::vector<MeshArena> &s_arenas = *new std::vector<MeshArena>;
static GLuint s_ring_vao[kMeshMaxTc + 1] = {};  // streamed models: the vertex ring, by coordinates

static GLuint MeshVao(GLuint vbo, int nt) {
  GLuint vao = 0;
  glGenVertexArrays(1, &vao);
  GlsBindVertexArray(vao);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  const GLsizei stride = (GLsizei)(MeshStride(nt) * sizeof(float));
  auto put = [&](GLuint loc, int n, size_t at) {
    glEnableVertexAttribArray(loc);
    glVertexAttribPointer(loc, n, GL_FLOAT, GL_FALSE, stride, (void *)(at * sizeof(float)));
  };
  put(0, 3, 0), put(1, 4, 3), put(3, 3, 7);
  for (int t = 0; t < nt; ++t) put(4 + t, 3, 10 + 3 * (size_t)t);
  glBindBuffer(GL_ARRAY_BUFFER, s_rec_ids);
  glEnableVertexAttribArray(2);
  glVertexAttribIPointer(2, 1, GL_INT, 0, nullptr);
  s_attrib_divisor(2, 1);
  return vao;
}
// Once, before the first shader is made: everything the models need, or the old way for good
// (NWII_NOMESH=1, the renderer's own in-between pictures, a driver without base instances or
// persistent mapping)
static void MeshInit() {
  static bool tried = false;
  if (tried) return;
  tried = true;
  if (std::getenv("NWII_NOMESH") || Interp() || !RingOn()) return;
  bool ext = false;
  GLint n = 0, units = 0, texels = 0;
  glGetIntegerv(GL_NUM_EXTENSIONS, &n);
  for (GLint i = 0; i < n && !ext; ++i)
    ext = std::strcmp((const char *)glGetStringi(GL_EXTENSIONS, i), "GL_ARB_base_instance") == 0;
  glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &units);
  glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &texels);
  auto storage = (void (*)(GLenum, GLsizeiptr, const void *, GLbitfield))SDL_GL_GetProcAddress("glBufferStorage");
  if (ext) s_draw_base = (DrawBaseInstance)SDL_GL_GetProcAddress("glDrawArraysInstancedBaseInstance");
  s_attrib_divisor = (void (*)(GLuint, GLuint))SDL_GL_GetProcAddress("glVertexAttribDivisor");
  if (!s_draw_base || !s_attrib_divisor || !storage || units <= kRecUnit || texels < (GLint)RecRing::kAll * kMeshRecRows || !glad_glTexBuffer) {
    printf("[GL] models on the card: not with this driver\n");
    return;
  }
  constexpr GLbitfield kMap = GL_MAP_WRITE_BIT | 0x0040 | 0x0080;  // persistent, coherent
  glGenBuffers(1, &s_rec.buf);
  glBindBuffer(GL_TEXTURE_BUFFER, s_rec.buf);
  storage(GL_TEXTURE_BUFFER, RecRing::kAll * sizeof(MeshRec), nullptr, kMap);
  s_rec.mem = (MeshRec *)glMapBufferRange(GL_TEXTURE_BUFFER, 0, RecRing::kAll * sizeof(MeshRec), kMap);
  if (!s_rec.mem) return;
  glGenTextures(1, &s_rec.tex);
  glActiveTexture(GL_TEXTURE0 + kRecUnit);
  glBindTexture(GL_TEXTURE_BUFFER, s_rec.tex);
  glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, s_rec.buf);
  glActiveTexture(GL_TEXTURE0);
  s_gls_unit = -1;
  std::vector<GLint> ids(RecRing::kAll);
  for (size_t i = 0; i < ids.size(); ++i) ids[i] = (GLint)i;
  glGenBuffers(1, &s_rec_ids);
  glBindBuffer(GL_ARRAY_BUFFER, s_rec_ids);
  glBufferData(GL_ARRAY_BUFFER, ids.size() * sizeof(GLint), ids.data(), GL_STATIC_DRAW);
  for (int t = 0; t <= kMeshMaxTc; ++t) s_ring_vao[t] = MeshVao(s_ring.vbo, t);
  // inputs a vertex array leaves out: record 0, and coordinates the vertices lack are (0, 0, 1)
  glVertexAttribI1i(2, 0);
  for (GLuint t = 0; t < 8; ++t) glVertexAttrib3f(4 + t, 0.f, 0.f, 1.f);
  g_mesh_on.store(true);
  printf("[GL] models on the card: on\n");
}

static GLuint RecPlace() {
  RecRing &r = s_rec;
  if (r.next >= (r.cur + 1) * RecRing::kPart) {
    FlushBatch();  // (the run may read the quarter being left: before its fence)
    if (r.fence[r.cur]) glDeleteSync(r.fence[r.cur]);
    r.fence[r.cur] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    r.cur = (r.cur + 1) % 4;
    if (r.fence[r.cur]) {
      glClientWaitSync(r.fence[r.cur], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
      glDeleteSync(r.fence[r.cur]);
      r.fence[r.cur] = nullptr;
    }
    r.next = std::max<GLuint>(1, r.cur * RecRing::kPart);
  }
  return r.next++;
}

// A model's place on the card, and its vertices there
static void MeshUpload(GpuMesh &m) {
  for (const MeshPlace &p : MeshTakeFreed()) {
    auto &f = s_arenas[p.arena].free;
    auto it = f.emplace(p.first, p.count).first;
    if (auto nx = std::next(it); nx != f.end() && it->first + it->second == nx->first) it->second += nx->second, f.erase(nx);
    if (it != f.begin())
      if (auto pv = std::prev(it); pv->first + pv->second == it->first) pv->second += it->second, f.erase(it);
  }
  const size_t stride = MeshStride(m.nt) * sizeof(float);
  int a = -1;
  std::map<uint32_t, uint32_t>::iterator at;
  for (size_t i = 0; i < s_arenas.size() && a < 0; ++i) {
    if (s_arenas[i].nt != m.nt) continue;
    for (at = s_arenas[i].free.begin(); at != s_arenas[i].free.end(); ++at)
      if (at->second >= m.count) { a = (int)i; break; }
  }
  if (a < 0) {
    MeshArena n;
    n.nt = m.nt;
    const uint32_t all = std::max<uint32_t>(m.count, (uint32_t)((8u << 20) / stride));
    glGenBuffers(1, &n.vbo);
    glBindBuffer(GL_ARRAY_BUFFER, n.vbo);
    glBufferData(GL_ARRAY_BUFFER, all * stride, nullptr, GL_STATIC_DRAW);
    n.vao = MeshVao(n.vbo, m.nt);
    n.free[0] = all;
    a = (int)s_arenas.size();
    s_arenas.push_back(std::move(n));
    at = s_arenas[a].free.begin();
  }
  m.first = at->first, m.arena = a;
  const uint32_t left = at->second - m.count, next = at->first + m.count;
  s_arenas[a].free.erase(at);
  if (left) s_arenas[a].free[next] = left;
  glBindBuffer(GL_ARRAY_BUFFER, s_arenas[a].vbo);
  glBufferSubData(GL_ARRAY_BUFFER, m.first * stride, m.count * stride, m.data.data());
  static const bool keep = std::getenv("NWII_MESHCHECK") != nullptr;
  if (!keep) std::vector<float>().swap(m.data);
}

static void FlushBatch() {
  EfbDirty();
  if (s_batch.empty() && s_mesh_run.empty())
    return;
  RTimer rt_flush(s_rt.flush);
  ++s_rt.flushes;
  static const bool iplog = Interp() && std::getenv("NWII_INTERPLOG") != nullptr;
  struct FlushTimer {
    bool on; std::chrono::steady_clock::time_point t;
    ~FlushTimer() { if (on) s_ip_t_flush += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); }
  } flush_timer{iplog, iplog ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}};

  if (!s_vao) {
    glGenVertexArrays(1, &s_vao);
    glGenBuffers(1, &s_vbo);
    glBindVertexArray(s_vao);
  }

  const bool models = !s_mesh_run.empty();
  if (!models) GlsBindVertexArray(s_vao);
  const size_t bytes = s_batch.size() * sizeof(float);
  size_t base = 0;
  GLint first = 0;
  std::optional<RTimer> rt_up(std::in_place, s_rt.up);
  if (models) {
    // (their vertices are on the card or in the ring already)
  } else if (!PersistentPut(bytes, first)) {
    glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
    // Vertices go into a ring buffer with unsynchronized mapping: a
    // glBufferData per draw (~1250 a frame on the farm) was most of the
    // driver's time. The ring is orphaned when it wraps, so the GPU never
    // reads a range being overwritten.
    constexpr size_t kRing = 32u << 20;
    static size_t s_ring_off = kRing;  // full: allocates on first use
    if (bytes > kRing) {
      glBufferData(GL_ARRAY_BUFFER, bytes, s_batch.data(), GL_STREAM_DRAW);
      s_ring_off = kRing;  // the buffer is no longer the ring
    } else {
      s_ring_off = (s_ring_off + 15) & ~(size_t)15;
      if (s_ring_off + bytes > kRing) {
        glBufferData(GL_ARRAY_BUFFER, kRing, nullptr, GL_STREAM_DRAW);
        s_ring_off = 0;
      }
      void *dst = glMapBufferRange(GL_ARRAY_BUFFER, s_ring_off, bytes,
                                   GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT |
                                       GL_MAP_INVALIDATE_RANGE_BIT);
      if (dst) {
        std::memcpy(dst, s_batch.data(), bytes);
        glUnmapBuffer(GL_ARRAY_BUFFER);
        base = s_ring_off;
        s_ring_off += bytes;
      } else {
        glBufferData(GL_ARRAY_BUFFER, bytes, s_batch.data(), GL_STREAM_DRAW);
        s_ring_off = kRing;
      }
    }
    s_layout_stride = -1;  // (the persistent ring's layout must be set again)
    rt_up.reset();
    RTimer rt_lay(s_rt.lay);
    SetVertexLayout(base);
  } else if (s_layout_stride != (int)BatchStride() || s_layout_nt != s_batch_nt) {
    rt_up.reset();
    RTimer rt_lay(s_rt.lay);
    glBindBuffer(GL_ARRAY_BUFFER, s_persist_vbo);
    SetVertexLayout(0);
    s_layout_stride = (int)BatchStride();
    s_layout_nt = s_batch_nt;
  }
  rt_up.reset();

  static const bool s_gxtrace1 = std::getenv("NWII_GXTRACE") != nullptr;
  if (s_gxtrace1) {
    static int dn = 0;
    if (dn++ < 5)
      printf("[GXTRACE] flush #%d verts=%zu\n", dn, BatchVerts());
  }
  RTimer rt_dc(s_rt.dc);
  if (Interp() && s_active_shader.uTcMidOff >= 0 && !UniformSame(s_active_shader.uTcMidOff, s_batch_tcoff, sizeof s_batch_tcoff))
    glUniform3fv(s_active_shader.uTcMidOff, 8, &s_batch_tcoff[0][0]);
  static const bool noinst = IpTest("noinst");
  auto draw = [&] {
    if (models)
      for (const MeshDraw &d : s_mesh_run) GlsBindVertexArray(d.vao), s_draw_base(GL_TRIANGLES, d.first, d.count, 1, d.rec);
    else if (Interp() && !noinst && !GuidedOff()) glDrawArraysInstanced(GL_TRIANGLES, first, (GLsizei)BatchVerts(), 2);  // both layers
    else glDrawArrays(GL_TRIANGLES, first, (GLsizei)BatchVerts());
  };
  // The grass fix (settings: grass_fix): fuzzy grass's shells are blended, kept wherever their
  // alpha is above 0 and write depth, so on the Wii even their faint edge hides scenery drawn
  // behind them afterwards - the sky shows through there (Garmon Mine's grass banks). Drawn as
  // depth alone where the draw is at least 3/4 opaque (the shader's uDepthCut discard, only in
  // such shaders; at 1/2 the grass's faint edge hovered there and whole patches switched as it
  // swayed - flicker with the camera out), then its colour tested against that without writing depth: what's behind the
  // faint edge still shows, and solid parts still hide one another (colour first broke rocks).
  static std::unordered_map<GLuint, GLint> s_cut_loc;
  GLint cut = -1;
  if (s_gls.caps[1] == 1 && s_gls.blend_src == GL_SRC_ALPHA && s_gls.blend_dst == GL_ONE_MINUS_SRC_ALPHA &&
      s_gls.caps[0] == 1 && s_gls.depth_mask && s_gls.color_mask > 0 &&
      nwii::runtime::settings::GrassFix()) {
    auto [it, fresh] = s_cut_loc.try_emplace((GLuint)s_gls.program, -1);
    if (fresh) it->second = glGetUniformLocation((GLuint)s_gls.program, "uDepthCut");
    cut = it->second;
  }
  if (cut >= 0 && (s_gls.depth_func == GL_LEQUAL || s_gls.depth_func == GL_LESS)) {
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    // NWII_GRASSCUT=<0-1>: another cut-off (tests)
    static const float cut_at = std::getenv("NWII_GRASSCUT") ? (float)std::atof(std::getenv("NWII_GRASSCUT")) : 0.75f;
    glUniform1f(cut, cut_at);
    draw();
    glUniform1f(cut, 0.0f);
    const GLboolean c = s_gls.color_mask & 1, a = (s_gls.color_mask >> 1) & 1;
    glColorMask(c, c, c, a);
    glDepthMask(GL_FALSE);
    glDepthFunc(GL_LEQUAL);  // (its own depth from the first pass passes)
    draw();
    glDepthFunc(s_gls.depth_func);
    glDepthMask(GL_TRUE);
  } else {
    draw();
  }
  // NWII_PROBE=x,y (EFB pixels, top-left origin): during a dump frame, report
  // every draw that changes that pixel.
  if (g_dump_frame) {
    static const char *probe = std::getenv("NWII_PROBE");
    if (probe) {
      int px = std::atoi(probe), py = 0;
      if (const char *c = std::strchr(probe, ',')) py = std::atoi(c + 1);
      static unsigned char last[4] = {1, 2, 3, 4};
      unsigned char now[4];
      glReadPixels(px * nwii_efb_scale(), (479 - py) * nwii_efb_scale(), 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, now);
      float z = 0.f;
      static float lastz = -1.f;
      glReadPixels(px * nwii_efb_scale(), (479 - py) * nwii_efb_scale(), 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &z);
      if (std::memcmp(now, last, 4) || z != lastz) {
        printf("[DUMP]   PROBE -> %02X%02X%02X%02X z=%.6f after %zu verts, prog %u\n", now[0], now[1],
               now[2], now[3], z, BatchVerts(), s_active_shader.id);
        std::memcpy(last, now, 4);
        lastz = z;
      }
    }
  }
  static const bool s_gxtrace2 = std::getenv("NWII_GXTRACE") != nullptr;
  if (s_gxtrace2) {
    static int en = 0;
    if (en++ < 8) {
      GLint prog = 0, linked = 0;
      glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
      if (prog)
        glGetProgramiv(prog, GL_LINK_STATUS, &linked);
      GLenum err = glGetError();
      printf("[GXTRACE] draw: prog=%d linked=%d glErr=0x%x verts=%zu\n", prog,
             linked, err, BatchVerts());
      if (prog && !linked) {
        char log[512] = {0};
        GLsizei n = 0;
        glGetProgramInfoLog(prog, 511, &n, log);
        printf("[GXTRACE] link log: %s\n", log);
      }
    }
  }
  s_batch.clear();
  s_mesh_run.clear();
}

static void ApplyProjection(GLint uProj) {
  if (uProj < 0)
    return;
  const float *sp = g_state.projection;
  float p[16] = {0};

  if (!g_state.projSet) {
    p[0] = 1;
    p[5] = 1;
    p[10] = 1;
    p[15] = 1;
  } else if (g_state.projType == 0) {
    p[0] = sp[0];
    p[4] = 0;
    p[8] = sp[1];
    p[12] = 0;
    p[1] = 0;
    p[5] = sp[2];
    p[9] = sp[3];
    p[13] = 0;
    p[2] = 0;
    p[6] = 0;
    p[10] = 2.0f * sp[4] - 1.0f;
    p[14] = 2.0f * sp[5];
    p[3] = 0;
    p[7] = 0;
    p[11] = -1.0f;
    p[15] = 0;
  } else {
    p[0] = sp[0];
    p[4] = 0;
    p[8] = 0;
    p[12] = sp[1];
    p[1] = 0;
    p[5] = sp[2];
    p[9] = 0;
    p[13] = sp[3];
    p[2] = 0;
    p[6] = 0;
    // GX clip z runs -1 (near) to 0 (far); GL wants -1 to 1
    p[10] = 2.0f * sp[4];
    p[14] = 2.0f * sp[5] + 1.0f;
    p[3] = 0;
    p[7] = 0;
    p[11] = 0;
    p[15] = 1.0f;
  }
  static const bool s_vtxtrace_p = std::getenv("NWII_VTXTRACE") != nullptr;
  if (s_vtxtrace_p) {
    static int pn = 0;
    if (pn++ < 2)
      printf("[PROJ] type=%u set=%d raw=[%.5f %.2f %.5f %.2f %.2f %.2f]\n",
             g_state.projType, (int)g_state.projSet, sp[0], sp[1], sp[2], sp[3],
             sp[4], sp[5]);
  }
  if (g_state.projSet && g_state.projType == 0) {
    // (the camera's culling margin, hle/ap_menumouse.cpp: a projection made from the widened lens -
    // known by its value - narrowed back by its factor)
    std::lock_guard<std::mutex> l(s_lens_mtx);
    for (const LensWide &lw : s_lens_wide)
      if (lw.k != 1.f && std::fabs(std::fabs(sp[2]) - lw.p2) < lw.p2 * 1e-4f) {
        p[0] *= lw.k, p[5] *= lw.k;
        break;
      }
    // (the widest field of view of each picture: the camera's - shadows are drawn narrower; NWII_PROJLOG)
    const float a = std::fabs(sp[2]);
    s_persp_min_now = std::min(s_persp_min_now, a);
    {
      static const bool dbg = std::getenv("NWII_PROJLOG") != nullptr;
      static uint32_t t0 = 0;
      static std::vector<std::array<float, 6>> seen;
      if (dbg && CameraOut()) {
        std::array<float, 6> k{sp[0], sp[1], sp[2], sp[3], sp[4], sp[5]};
        if (std::find(seen.begin(), seen.end(), k) == seen.end() && seen.size() < 64) seen.push_back(k);
        if (SDL_GetTicks() - t0 > 2000) {
          t0 = SDL_GetTicks();
          std::printf("[PROJLOG] min_prev %.5f:", s_persp_min_prev);
          for (auto &q : seen) std::printf(" (%.4f %.3f %.4f %.3f %.5f %.4f)", q[0], q[1], q[2], q[3], q[4], q[5]);
          std::printf("\n");
          seen.clear();
        }
      }
    }
  }
  std::memcpy(s_proj, p, sizeof(s_proj));
  if (uProj == s_active_shader.uProjMtx ? !UniformSame(uProj, p, 16 * sizeof(float)) : uProj >= 0)
    glUniformMatrix4fv(uProj, 1, GL_FALSE, p);
}

static bool CurrentIsPerspective() {
  static const bool flatz = std::getenv("NWII_FLATZ") != nullptr;
  if (flatz)
    return false;
  return g_state.projSet && g_state.projType == 0;
}

// Z mode from BP 0x40: compare enable, function, update. GX does not write
// depth when compare is off, which matches GL with the depth test disabled.
// NWII_FLATZ=1 keeps the old behaviour (depth only for perspective draws).
static void ApplyZMode() {
  static const bool flatz = std::getenv("NWII_FLATZ") != nullptr;
  if (flatz) {
    if (CurrentIsPerspective()) {
      GlsDepthTest(true);
      GlsDepthFunc(GL_LEQUAL);
      GlsDepthMask(GL_TRUE);
    } else {
      GlsDepthTest(false);
    }
    return;
  }
  static const GLenum func[8] = {GL_NEVER,   GL_LESS,     GL_EQUAL,  GL_LEQUAL,
                                 GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
  const uint32_t zm = g_state.bp[0x40];
  if (!(zm & 1)) {
    GlsDepthTest(false);
    return;
  }
  GlsDepthTest(true);
  GlsDepthFunc(func[(zm >> 1) & 7]);
  GlsDepthMask((zm >> 4) & 1 ? GL_TRUE : GL_FALSE);
}

// Apply the GX blend state (BP 0x41 = PE_CMODE0). Without it every draw is
// opaque, so alpha fades (the WARNING "press" blink), transparent UI and the
// dialogue window never composite. The src/dst factor tables follow the
// documented GX->GL factor order (src uses DST_COLOR at index 2/3, dst uses
// SRC_COLOR).
// EFB pixel format (BP 0x43 bits 0-2): only RGBA6_Z24 (1) stores alpha; in the
// other formats alpha always reads back as 1.
static bool EfbHasAlpha() { return (g_state.bp[0x43] & 7) == 1; }

static void ApplyBlend() {
  uint32_t cm = g_state.bp[0x41];
  {
    // colour update (bit 3) and alpha update (bit 4) gate writes; alpha is kept
    // at 1 when the EFB format has no alpha channel.
    static const bool no_masks = std::getenv("NWII_NOWRITEMASK") != nullptr;
    if (!no_masks) {
      const GLboolean c = (cm >> 3) & 1 ? GL_TRUE : GL_FALSE;
      const GLboolean a = ((cm >> 4) & 1) && EfbHasAlpha() ? GL_TRUE : GL_FALSE;
      GlsColorMask(c, a);
    }
  }
  bool enable = cm & 1;
  bool subtract = (cm >> 11) & 1;
  int dstF = (cm >> 5) & 7;
  int srcF = (cm >> 8) & 7;
  if (!enable) { GlsBlend(false); return; }
  static const GLenum srcMap[8] = {
      GL_ZERO, GL_ONE, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR,
      GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};
  static const GLenum dstMap[8] = {
      GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR,
      GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};
  GlsBlend(true);
  if (subtract) {
    GlsBlendEquation(GL_FUNC_REVERSE_SUBTRACT);
    GlsBlendFunc(GL_ONE, GL_ONE);
  } else {
    GlsBlendEquation(GL_FUNC_ADD);
    GlsBlendFunc(srcMap[srcF], dstMap[dstF]);
  }
}

// Backface culling from BP 0x00 (GEN_MODE), bits 14-15: 0 none, 1 cull back,
// 2 cull front, 3 cull all.
//
// The subtlety is which way round GL is told about it. Our projection negates
// Y, so a triangle that is counter-clockwise on the console arrives clockwise
// here. Rather than fight that per draw, front-facing is declared clockwise and
// the cull target left at GL's default back face; culling the front is then a
// matter of declaring counter-clockwise instead. Switching glCullFace while
// leaving the default GL_CCW winding removes the opposite half of the scene --
// that is what took out foliage and text on the first attempt.
//
// NWII_NOCULL=1 disables culling entirely.
static void ApplyCullMode() {
  static const bool no_cull = std::getenv("NWII_NOCULL") != nullptr;
  const uint8_t m = g_state.cullMode;
  if (no_cull || m == 0) {
    GlsCull(false);
    return;
  }
  // (Verified on Animal Parade's character select: models that looked
  // back-to-front were missing depth testing, not wound the wrong way.)
  GlsCull(true);
  GlsCullFace(m == 3 ? GL_FRONT_AND_BACK : GL_BACK);
  GlsFrontFace(m == 2 ? GL_CCW : GL_CW);
}

// Viewport (XF 0x101A-0x101F) and scissor (BP 0x20/0x21). GX coordinates
// carry a 342 pixel origin offset; GL's origin is bottom-left, the EFB 640x480.
// Without these every draw stretches over the whole frame, which misplaces
// 3D shown in a sub-window. NWII_NOVIEWPORT=1 keeps the old full-frame path.
static void ApplyViewportScissor() {
  static const bool off = std::getenv("NWII_NOVIEWPORT") != nullptr;
  if (off) return;
  auto xf = [](int r) { float f; std::memcpy(&f, &g_state.xf[r], 4); return f; };
  const float wd = xf(0x1A), ht = xf(0x1B), xo = xf(0x1D), yo = xf(0x1E);
  const float w = 2.f * wd, h = -2.f * ht;
  if (w > 0.5f && h > 0.5f && w <= 2048.f && h <= 2048.f) {
    const float left = xo - wd - 342.f, top = yo + ht - 342.f;
    const float S = (float)nwii_efb_scale();
    GlsViewport((GLint)std::lround(left * S), (GLint)std::lround((480.f - top - h) * S),
               (GLsizei)std::lround(w * S), (GLsizei)std::lround(h * S));
    const float zr = xf(0x1C), fz = xf(0x1F);
    if (fz > 0.f && zr >= 0.f)
      GlsDepthRange((fz - zr) / 16777215.0, fz / 16777215.0);
  } else {
    GlsViewport(0, 0, 640 * nwii_efb_scale(), 480 * nwii_efb_scale());
  }
  const uint32_t tl = g_state.bp[0x20], br = g_state.bp[0x21];
  const int top = (int)(tl & 0x7FF) - 342, left = (int)((tl >> 12) & 0x7FF) - 342;
  const int bot = (int)(br & 0x7FF) - 342 + 1, right = (int)((br >> 12) & 0x7FF) - 342 + 1;
  if (br && right > left && bot > top) {
    GlsScissorTest(true);
    const int S = nwii_efb_scale();
    GlsScissor(left * S, (480 - bot) * S, (right - left) * S, (bot - top) * S);
  } else {
    GlsScissorTest(false);
  }
}

// GX texture coordinate generation (XF 0x103F count, 0x1040+ per-texgen
// config, 0x1050+ post-transform, 0x1012 dual-transform enable). Each texgen
// takes a source row (object position, normal, colour, or one of the UV sets),
// multiplies it by its texture matrix (2x4 or 3x4 for projective), and with
// dual transform enabled optionally normalises and applies a post matrix.
// XF state for finishing vertices at draw time (vertex_emit.h; the decode workers use each
// draw's parse-time copy instead)
static EmitState CurrentEmitState() {
  EmitState st{g_state.xf[0x3F] & 0xF, (g_state.xf[0x12] & 1) != 0, {}, {},
               g_state.posMatrices, g_state.normalMatrices, g_state.postMatrices};
  for (int i = 0; i < 8; i++) {
    st.texgen[i] = g_state.xf[0x40 + i];
    st.post[i] = g_state.xf[0x50 + i];
  }
  return st;
}

static void GenerateTexCoords(const VertexData &vtx, BatchVertex &bv) {
  GenerateTexCoordsWith(vtx, CurrentEmitState(), bv);
}

// Texture wrap and filter (BP 0x80-0x83 maps 0-3, 0xA0-0xA3 maps 4-7):
// wrap S bits 0-1 / T bits 2-3 (0 clamp, 1 repeat, 2 mirror), mag filter bit 4,
// min filter bits 5-7. Without these every texture repeats, so borders built
// from one mirrored corner piece show the corner over and over.
// Each GL texture remembers the mode last set on it, so binding it again with the same mode
// skips the four glTexParameteri calls (re-setting them on every draw run was driver time).
// Code that sets a texture's parameters elsewhere forgets its entry (nwii_forget_tex_mode).
static std::unordered_map<GLuint, uint32_t> s_tex_mode;

static void ApplyTexMode(int map, GLuint tex, int unit = -1) {
  const uint32_t m = g_state.bp[(map < 4 ? 0x80 : 0xA0) + (map & 3)] & 0xFF;
  auto it = s_tex_mode.find(tex);
  if (it != s_tex_mode.end() && it->second == m) return;
  s_tex_mode[tex] = m;
  if (unit >= 0) GlsActiveUnit(unit);
  static const GLint wrap[4] = {GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT, GL_REPEAT};
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap[m & 3]);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap[(m >> 2) & 3]);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (m >> 4) & 1 ? GL_LINEAR : GL_NEAREST);
  // no mip levels are uploaded, so the mip part of the min filter is dropped - except for
  // replacement textures (hires_textures.h), which are larger than the game's and have mipmaps
  const bool lin = ((m >> 5) & 7) >= 4;
  if (nwii::runtime::hle::hires::IsHires(tex))
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, lin ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST);
  else
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, lin ? GL_LINEAR : GL_NEAREST);
}

// NWII_TEXWRAP=<file>: note how each texture is wrapped when it is drawn, one line per texture and
// mode ("<readable name>\t<S>\t<T>", clamp/repeat/mirror), appended to the file
// (lines already in it aren't written again), so a texture pack can pad tiled textures by wrapping
// and stretched ones by repeating the edge (apmod's texwrap tool turns it into lists).
static void NoteTexWrap(const GLuint *texs) {
  static const char *path = std::getenv("NWII_TEXWRAP");
  if (!path || !g_ctx_ptr) return;
  static FILE *f = nullptr;
  static std::unordered_set<std::string> lines;
  static std::unordered_set<uint64_t> seen;
  if (!f) {
    if (FILE *in = std::fopen(path, "r")) {
      char buf[512];
      while (std::fgets(buf, sizeof buf, in)) {
        std::string l(buf);
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
        lines.insert(l);
      }
      std::fclose(in);
    }
    f = std::fopen(path, "a");
    if (!f) { path = nullptr; return; }
  }
  bool used[8] = {};
  for (int i = 0; i < g_state.numTevStages && i < 16; ++i)
    if (g_state.tevStages[i].texMap != 0xFF) used[g_state.tevStages[i].texMap & 7] = true;
  for (int j = 0; j < (int)((g_state.bp[0x00] >> 16) & 7) && j < 4; ++j) used[(g_state.bp[0x27] >> (6 * j)) & 7] = true;
  static const char *mode[4] = {"clamp", "repeat", "mirror", "repeat"};
  for (int m = 0; m < 8; ++m) {
    const auto &st = g_state.texStages[m];
    if (!used[m] || !texs[m] || !st.base_addr) continue;
    const uint32_t w = g_state.bp[(m < 4 ? 0x80 : 0xA0) + (m & 3)] & 0xF;
    const uint64_t key = (uint64_t)texs[m] << 36 ^ (uint64_t)st.base_addr << 4 ^ w;
    if (!seen.insert(key).second) continue;
    const std::string dn = nwii::runtime::hle::TextureCache::get().dolphin_name(*g_ctx_ptr, st);
    if (dn.empty()) continue;
    const std::string rn = nwii::runtime::hle::hires::ReadableOf(dn);
    if (rn.empty()) continue;   // made while running (screen copies): not in the game's files
    const std::string l = rn + "\t" + mode[w & 3] + "\t" + mode[(w >> 2) & 3];
    if (lines.insert(l).second) {
      std::fprintf(f, "%s\n", l.c_str());
      std::fflush(f);
    }
  }
}

}  // namespace nwii::runtime::gx
void nwii_forget_tex_mode(GLuint tex) {
  nwii::runtime::gx::s_tex_mode.erase(tex);
  nwii::runtime::gx::ForgetTwin(tex);
}
namespace nwii::runtime::gx {

static void EmitVertex(const VertexData &vtx) {
  BatchVertex bv;
  EmitVertexWith(vtx, CurrentEmitState(), bv);

  static const bool flatz_v = std::getenv("NWII_FLATZ") != nullptr;
  if (flatz_v && !CurrentIsPerspective())
    bv.z = 0.0f;
  static const bool s_vtxtrace_v = std::getenv("NWII_VTXTRACE") != nullptr;
  if (s_vtxtrace_v) {
    static int vn = 0;
    if (vn++ < 14)
      printf("[VTX] raw=(%.1f,%.1f,%.1f) view=(%.1f,%.1f,%.1f) uv=(%.3f,%.3f) "
             "tex0=%ux%u fmt=%u\n",
             vtx.pos[0], vtx.pos[1], vtx.pos[2], bv.x, bv.y, bv.z, bv.tc[0][0], bv.tc[0][1],
             g_state.texStages[0].width, g_state.texStages[0].height,
             g_state.texStages[0].format);
  }
  ++s_ip_vplain;
  float same[15];  // not matched for interpolation: the same position and texcoords in both frames
  same[0] = bv.x, same[1] = bv.y, same[2] = bv.z;
  std::memcpy(same + 3, bv.tc, sizeof(float) * 12);
  BatchPut(bv, same);
}

// Every primitive type is drawn as triangles and the generated shaders do not depend on it, so
// the shader hash takes one type for all (programs were compiled per type and switched between)
constexpr uint8_t kHashPrim = 0x90;
static bool s_batch_open = false;
// A draw run used to end at every command between two draws. Most of those (about 3 in 5 in
// Harmonica Town) change nothing GL sees: matrix loads (vertices are transformed here), vertex
// formats, registers rewritten with the value they hold. Each draw call cost ~2 us in the driver
// plus the run's setup, so a run now continues through such commands: s_batch_cmds marks that
// commands came since the run was set up, and the next draw compares the state the run's setup,
// texture binds and uniforms read with what it was then (BatchKeySave/BatchKeySame). Commands
// with effects of their own (texture copies, TLUT loads and TMEM preloads, cache invalidates)
// still end the run at once. NWII_NOBATCHKEEP=1 ends runs at every command as before.
static bool s_batch_cmds = false;
static bool BatchKeepOff() { static const bool off = std::getenv("NWII_NOBATCHKEEP") != nullptr; return off; }
struct BatchKey {
  uint32_t bp[256], xf[256], tev_reg[8], tev_konst[8], cp50, cp60;
  float lights[8][16];
  bool proj_set;
};
static BatchKey s_batch_key = {};
static void BatchKeyFill(BatchKey &k) {
  std::memcpy(k.bp, g_state.bp, sizeof k.bp);
  // registers that only feed copies, clears, loads and signals (handled where they act)
  for (int r = 0x45; r <= 0x58; ++r) k.bp[r] = 0;
  for (int r = 0x60; r <= 0x6F; ++r) k.bp[r] = 0;
  k.bp[0xFE] = 0;
  std::memcpy(k.xf, g_state.xf, sizeof k.xf);
  // matrix indices, dual-texture enable, texgens and their post-transforms: used where vertices
  // are transformed (the texgen count also sets the vertex size, which EmitPrimitive checks)
  k.xf[0x18] = k.xf[0x19] = k.xf[0x12] = 0;
  for (int r = 0x40; r <= 0x5F; ++r) k.xf[r] = 0;
  std::memcpy(k.tev_reg, g_state.tevRegRaw, sizeof k.tev_reg);
  std::memcpy(k.tev_konst, g_state.tevKonstRaw, sizeof k.tev_konst);
  k.cp50 = g_state.cp[0x50], k.cp60 = g_state.cp[0x60];  // (in the shader hash)
  std::memcpy(k.lights, g_state.lights, sizeof k.lights);
  k.proj_set = g_state.projSet;
}
static void BatchKeySave() { BatchKeyFill(s_batch_key); }

static bool BatchKeySame() {
  // (compared where they are, the registers BatchKeyFill leaves out skipped)
  const BatchKey &k = s_batch_key;
  auto same = [](const uint32_t *a, const uint32_t *b, int from, int to) { return std::memcmp(a + from, b + from, 4 * (size_t)(to - from)) == 0; };
  static_assert(sizeof g_state.bp[0] == 4 && sizeof g_state.xf[0] == 4);
  return same(g_state.bp, k.bp, 0, 0x45) && same(g_state.bp, k.bp, 0x59, 0x60) && same(g_state.bp, k.bp, 0x70, 0xFE) && same(g_state.bp, k.bp, 0xFF, 0x100) &&
         same(g_state.xf, k.xf, 0, 0x12) && same(g_state.xf, k.xf, 0x13, 0x18) && same(g_state.xf, k.xf, 0x1A, 0x40) && same(g_state.xf, k.xf, 0x60, 0x100) &&
         std::memcmp(k.tev_reg, g_state.tevRegRaw, sizeof k.tev_reg) == 0 && std::memcmp(k.tev_konst, g_state.tevKonstRaw, sizeof k.tev_konst) == 0 &&
         k.cp50 == g_state.cp[0x50] && k.cp60 == g_state.cp[0x60] && std::memcmp(k.lights, g_state.lights, sizeof k.lights) == 0 && k.proj_set == g_state.projSet;
}
// commands that act on GL or texture memory themselves: the run before them is drawn first
static bool EndsBatch(const GXCommand &cmd) {
  if (BatchKeepOff() || cmd.type != GXCommandType::BPRegister) return BatchKeepOff();
  const unsigned r = cmd.reg & 0xFF;
  return r == 0x52 || (r >= 0x60 && r <= 0x66);
}


static int s_compiles_this_frame = 0;
static const int kMaxCompilesPerFrame = 12;
// NWII_COMPILEBUDGET=1: cap new shaders per batch and skip the draws past the
// cap (smoother, but whole layers vanish for a frame or two in a new scene).
static const bool s_compile_budget = std::getenv("NWII_COMPILEBUDGET") != nullptr;
// Set by SetupDrawState when the draw's shader isn't ready: DrawPrimitive then
// skips emitting its vertices instead of drawing them with the wrong shader.
static bool s_skip_draw = false;

static void SetupDrawState(const GXCommand &cmd);
static void EmitPrimitive(const GXCommand &cmd);

// A face's right eye (looks.h HasRightEye): a small piece whose texture coordinates run the other way
// round from the left one's, every triangle of it (so do the right brow's, which looks the same in both
// paintings; a mouth has both kinds). Such pieces are too small for the mesh cache (DecodeMesh).
static int s_batch_eyes = -1;       // the open run's textures: one has a right eye's painting, read with this coordinate
static bool s_batch_right = false;  // ...and is bound
static int CoordOfMap(int map) {  // the texture coordinate a texture is read with (toon shading's ramp is map 0), or -1
  for (int i = 0; i < std::max<int>(1, g_state.numTevStages) && i < 16; ++i)
    if (g_state.tevStages[i].texMap == map) return g_state.tevStages[i].texCoord & 7;
  return -1;
}
static bool Mirrored(const GXCommand &cmd, int coord) {
  const size_t n = cmd.emitted_n ? cmd.emitted_n : cmd.vertices.size();
  const size_t per = cmd.prim_type == 0x80 ? 4 : 3;
  if (cmd.mesh_kind || (cmd.prim_type != 0x90 && cmd.prim_type != 0x80) || n < per || n > 36) return false;
  auto tc = [&](size_t i) -> const float * {
    if (!cmd.emitted_n) return cmd.vertices[i].tex[coord];
    if (cmd.compact_nt >= 0) return reinterpret_cast<const float *>(cmd.emit_dst) + i * (10 + 3 * (size_t)cmd.compact_nt) + 10 + 3 * coord;
    return cmd.emit_dst[i].tc[coord];
  };
  if (cmd.emitted_n && cmd.compact_nt >= 0 && coord >= cmd.compact_nt) return false;
  for (size_t i = 0; i + per <= n; i += per) {
    const float *a = tc(i), *b = tc(i + 1), *c = tc(i + 2);
    if ((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]) >= 0) return false;
  }
  return true;
}

static void DrawPrimitive(const GXCommand &cmd) {
  const auto &v = cmd.vertices;
  const size_t n = cmd.emitted_n ? cmd.emitted_n : v.size();
  if (n == 0)
    return;
  if (g_ftex_on) {
    DrawFP fp;
    fp.n = (uint32_t)n;
    fp.prim = cmd.prim_type;
    fp.tex0 = g_state.texStages[0].base_addr;
    fp.pos = fp.nrm = fp.col = fp.uv = fp.gen = fp.texs = fp.shader = fp.mtx = 2166136261u;
    for (const auto &vx : v) {
      FpMix(fp.pos, vx.pos, sizeof vx.pos);
      FpMix(fp.nrm, vx.norm, sizeof vx.norm);
      FpMix(fp.col, vx.color, sizeof vx.color);
      FpMix(fp.uv, vx.tex, sizeof vx.tex);
    }
    BatchVertex bv0{}, bv1{};
    GenerateTexCoords(v[0], bv0);
    GenerateTexCoords(v[n - 1], bv1);
    FpMix(fp.gen, bv0.tc, sizeof bv0.tc);
    FpMix(fp.gen, bv1.tc, sizeof bv1.tc);
    for (int i = 0; i < 8; i++) FpMix(fp.texs, &g_state.texStages[i].base_addr, 4);
    const uint64_t sh = g_state.GetShaderHash(kHashPrim);
    FpMix(fp.shader, &sh, 8);
    FpMix(fp.shader, &g_state.bp[0xC0], 4 * 0x20);  // TEV colour/alpha stages
    FpMix(fp.shader, &g_state.bp[0xE0], 4 * 8);     // TEV registers
    FpMix(fp.mtx, s_proj, sizeof s_proj);
    FpMix(fp.mtx, &g_state.xf[0x1A], 4 * 6);        // viewport
    if (g_fp_cur.empty()) {
      std::memcpy(g_fp_bp0, g_state.bp, sizeof g_fp_bp0);
      std::memcpy(g_fp_xf0, g_state.xf, sizeof g_fp_xf0);
      g_fp_have0 = true;
    }
    g_fp_cur.push_back(fp);
  }

  // NWII_DUMPAT=<seconds>: list every draw of the first frame after that time.
  if (g_dump_frame) {
    // draws emitted straight to the GPU buffer (emitted_n) keep no vertex copy: show zeros
    static const VertexData kNoVert{};
    const auto &v0 = v.empty() ? kNoVert : v.front();
    auto xf = [](int r) { float f; std::memcpy(&f, &g_state.xf[r], 4); return f; };
    printf("[DUMP] prim=%02X n=%zu persp=%d proj=%.3f,%.3f,%.3f,%.3f vp=%.0f,%.0f,%.0f,%.0f "
           "tex0=%08X %ux%u f%u map0=%d chan=%X mat0=%08X v0=(%.2f,%.2f,%.2f) zm=%X cm=%X "
           "gen=%06X at=%06X hash=%llx\n",
           cmd.prim_type, n, (int)CurrentIsPerspective(), g_state.projection[0],
           g_state.projection[2], g_state.projection[4], g_state.projection[5],
           xf(0x1A), xf(0x1B), xf(0x1D), xf(0x1E), g_state.texStages[0].base_addr,
           g_state.texStages[0].width, g_state.texStages[0].height,
           g_state.texStages[0].format,
           g_state.tevStages[0].texMap == 0xFF ? -1 : g_state.tevStages[0].texMap,
           g_state.xf[0x0E], g_state.xf[0x0C], v0.pos[0], v0.pos[1], v0.pos[2],
           g_state.bp[0x40], g_state.bp[0x41], g_state.bp[0x00], g_state.bp[0xF3],
           (unsigned long long)g_state.GetShaderHash(kHashPrim));
    // screen bounding box (EFB pixels) of the draw's vertices
    const float *sp = g_state.projection;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    int behind = 0;
    for (const auto &vv : v) {
      if (!vv.pre_xf) continue;
      const float X = vv.pos[0], Y = vv.pos[1], Z = vv.pos[2];
      float cx, cy, cw;
      if (g_state.projType == 0) { cx = sp[0] * X + sp[1] * Z; cy = sp[2] * Y + sp[3] * Z; cw = -Z; }
      else { cx = sp[0] * X + sp[1]; cy = sp[2] * Y + sp[3]; cw = 1.f; }
      if (cw <= 0.f) { behind++; continue; }
      const float sx = (cx / cw * 0.5f + 0.5f) * 640.f, sy = (0.5f - cy / cw * 0.5f) * 480.f;
      x0 = std::min(x0, sx); x1 = std::max(x1, sx); y0 = std::min(y0, sy); y1 = std::max(y1, sy);
    }
    {
      float cmin[4] = {9, 9, 9, 9}, cmax[4] = {-9, -9, -9, -9}, tmin[2] = {1e9f, 1e9f}, tmax[2] = {-1e9f, -1e9f};
      for (const auto &vv : v) {
        for (int k = 0; k < 4; k++) { cmin[k] = std::min(cmin[k], vv.color[k]); cmax[k] = std::max(cmax[k], vv.color[k]); }
        for (int k = 0; k < 2; k++) { tmin[k] = std::min(tmin[k], vv.tex[0][k]); tmax[k] = std::max(tmax[k], vv.tex[0][k]); }
      }
      printf("[DUMP]   vcol=%d min(%.2f %.2f %.2f %.2f) max(%.2f %.2f %.2f %.2f) uv0 %.2f..%.2f, %.2f..%.2f "
             "texmtx0=%d\n",
             (int)v0.has_color, cmin[0], cmin[1], cmin[2], cmin[3], cmax[0], cmax[1], cmax[2], cmax[3],
             tmin[0], tmax[0], tmin[1], tmax[1], v0.texMtxIdx[0]);
      {
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        for (const auto &vv : v)
          for (int k = 0; k < 3; k++) { lo[k] = std::min(lo[k], vv.opos[k]); hi[k] = std::max(hi[k], vv.opos[k]); }
        printf("[DUMP]   opos x %.3f..%.3f y %.3f..%.3f z %.3f..%.3f\n", lo[0], hi[0], lo[1], hi[1], lo[2], hi[2]);
      }
      printf("[DUMP]   pos mask=%d type=%d elems=%d base=%08X stride=%u\n", cmd.dbg_pos & 3,
             (cmd.dbg_pos >> 4) & 7, cmd.dbg_pos >> 7, cmd.dbg_pos_base, cmd.dbg_pos_stride);
      printf("[DUMP]   clr0 mask=%d type=%d elems=%d base=%08X stride=%u bytes:", cmd.dbg_clr0 & 3,
             (cmd.dbg_clr0 >> 4) & 7, cmd.dbg_clr0 >> 7, cmd.dbg_clr_base, cmd.dbg_clr_stride);
      if (g_ctx_ptr && cmd.dbg_clr_base)
        for (int k = 0; k < 16; k++) printf(" %02X", g_ctx_ptr->mmu.read8(cmd.dbg_clr_base + k));
      printf("\n");
      const int mb = v0.texMtxIdx[0] * 4;
      if (mb + 8 <= 256)
        printf("[DUMP]   texmtx=[%.3f %.3f %.3f %.3f / %.3f %.3f %.3f %.3f] tg0=%X mode0=%06X dual=%X pt0=%X\n",
               g_state.posMatrices[mb], g_state.posMatrices[mb + 1], g_state.posMatrices[mb + 2],
               g_state.posMatrices[mb + 3], g_state.posMatrices[mb + 4], g_state.posMatrices[mb + 5],
               g_state.posMatrices[mb + 6], g_state.posMatrices[mb + 7], g_state.xf[0x40],
               g_state.bp[0x80], g_state.xf[0x12], g_state.xf[0x50]);
    }
    printf("[DUMP]   bbox=%.0f,%.0f-%.0f,%.0f behind=%d tex1=%08X %ux%u f%u\n", x0, y0, x1, y1, behind,
           g_state.texStages[1].base_addr, g_state.texStages[1].width,
           g_state.texStages[1].height, g_state.texStages[1].format);
    // the textures this draw reads, by name (texture-pack names: readable, else Dolphin's)
    if (g_ctx_ptr) {
      bool used[8] = {};
      for (int i = 0; i < g_state.numTevStages && i < 16; ++i)
        if (g_state.tevStages[i].texMap != 0xFF) used[g_state.tevStages[i].texMap & 7] = true;
      for (int j = 0; j < (int)((g_state.bp[0x00] >> 16) & 7) && j < 4; ++j) used[(g_state.bp[0x27] >> (6 * j)) & 7] = true;
      std::string line;
      for (int m = 0; m < 8; ++m) {
        if (!used[m] || !g_state.texStages[m].base_addr) continue;
        const std::string dn = nwii::runtime::hle::TextureCache::get().dolphin_name(*g_ctx_ptr, g_state.texStages[m]);
        const std::string rn = dn.empty() ? "" : nwii::runtime::hle::hires::ReadableOf(dn);
        line += " map" + std::to_string(m) + "=" + (rn.empty() ? (dn.empty() ? "?" : "tex1_" + dn) : rn);
      }
      if (!line.empty()) printf("[DUMP]   textures:%s\n", line.c_str());
    }
  }

  static const bool s_drawlog = std::getenv("NWII_DRAWLOG") != nullptr;
  if (s_drawlog) {
    static int dn = 0;
    if (dn < 40) {

      printf("[DRAW %02d] prim=0x%02X verts=%zu hash=%llx tex0=%dx%d fmt=%d "
             "map=%d "
             "| bp00=%06X F3=%06X C0=%06X C1=%06X C2=%06X C3=%06X 28=%06X "
             "cp50=%08X\n",
             dn, cmd.prim_type, n,
             (unsigned long long)g_state.GetShaderHash(kHashPrim),
             g_state.texStages[0].width, g_state.texStages[0].height,
             g_state.texStages[0].format, (int)g_state.tevStages[0].texMap,
             g_state.bp[0x00], g_state.bp[0xF3], g_state.bp[0xC0],
             g_state.bp[0xC1], g_state.bp[0xC2], g_state.bp[0xC3],
             g_state.bp[0x28], g_state.cp[0x50]);

      uint32_t th = 2166136261u, nz = 0;
      uint32_t off = g_state.texStages[0].tlut_offset;
      for (uint32_t i = 0; i < 512 && off + i < sizeof(g_state.tlutMem); ++i) {
        uint8_t b = g_state.tlutMem[off + i];
        th = (th ^ b) * 16777619u;
        if (b)
          ++nz;
      }

      uint32_t dh = 2166136261u, dnz = 0;
      uint32_t base = g_state.texStages[0].base_addr;
      if (g_ctx_ptr) {
        for (uint32_t i = 0; i < 2048; ++i) {
          uint8_t b = g_ctx_ptr->mmu.read8(base + i);
          dh = (dh ^ b) * 16777619u;
          if (b)
            ++dnz;
        }
      }
      printf("          tlut off=%u hash=%08X nonzero=%u/512 src=%08X | "
             "texdata base=%08X hash=%08X nonzero=%u/2048\n",
             off, th, nz, g_state.tlutSrcAddr, base, dh, dnz);
      ++dn;
    }
  }

  if (!s_batch_open) {
    FlushBatch();
    SetupDrawState(cmd);
    s_batch_open = true;
    s_batch_cmds = false;
    BatchKeySave();
  }
  if (s_skip_draw)
    return; // shader for this state not ready yet
  // NWII_SKIPHASH=h1,h2: drop draws with these shader hashes (isolation tests)
  static const std::string s_skiphash = [] {
    const char *e = std::getenv("NWII_SKIPHASH");
    return std::string(e ? e : "");
  }();
  if (!s_skiphash.empty()) {
    char hb[24];
    std::snprintf(hb, sizeof hb, "%llx",
                  (unsigned long long)g_state.GetShaderHash(kHashPrim));
    if (s_skiphash.find(hb) != std::string::npos)
      return;
  }
  EmitPrimitive(cmd);
}

// What GenerateTEVShader reads: the TEV stages in use (combiners and texture/colour orders), the
// swap tables and konst selects, the fog type and the alpha test. GXState::GetShaderHash also
// took the cull, depth, blend and EFB modes, texture formats, the vertex format and unused
// stages, so the same program was compiled several times over and switched between (blend,
// depth and cull are GL state set per run). NWII_OLDSHADERKEY=1 keys programs by that hash.
static uint64_t ShaderKey() {
  static const bool old = std::getenv("NWII_OLDSHADERKEY") != nullptr;
  if (old) return g_state.GetShaderHash(kHashPrim);
  uint64_t h = 14695981039346656037ull;
  auto add = [&](uint32_t w) { h = (h ^ w) * 1099511628211ull; };
  const int n = std::max<int>(1, g_state.numTevStages);
  add((uint32_t)n);
  for (int i = 0; i < n; ++i) {
    add(g_state.bp[0xC0 + 2 * i] & 0xFFFFFF);
    add(g_state.bp[0xC1 + 2 * i] & 0xFFFFFF);
    const auto &st = g_state.tevStages[i];
    add(st.texMap | st.texCoord << 8 | st.colorChan << 16);
  }
  for (int r = 0xF6; r <= 0xFD; ++r) add(g_state.bp[r] & 0xFFFFFF);
  add((g_state.bp[0xF1] >> 20) & 0xF);
  add(g_state.bp[0xF3] & 0xFFFFFF);
  add(g_state.bp[0x41] & 0x7E1);  // blending and its factors (the cut-out edge and the grass fix differ)
  add(g_state.texStages[0].format == 1);  // (the grass fix: fuzzy grass's I8 shell texture)
  // indirect texturing (tev_shader_gen.cpp): its settings are written into the shader as numbers
  bool ind = false;
  for (int i = 0; i < n; ++i) ind |= (g_state.bp[0x10 + i] & 0x1FFFFF) != 0;
  if (ind) {
    add((g_state.bp[0x00] >> 16) & 7);
    for (int i = 0; i < n; ++i) add(g_state.bp[0x10 + i] & 0x1FFFFF);
    for (int r = 0x06; r <= 0x0E; ++r) add(g_state.bp[r] & 0xFFFFFF);
    for (int r = 0x25; r <= 0x27; ++r) add(g_state.bp[r] & 0xFFFFFF);
    for (int r = 0x30; r <= 0x3F; ++r) add(g_state.bp[r] & 0xFFFF);
    for (int i = 0; i < 8; ++i) add(g_state.texStages[i].width | g_state.texStages[i].height << 16);
  }
  return h;
}

// The settings' slots (uniform locations) of a finished program
static GLShader ShaderFromProgram(GLuint id) {
  GLShader sh = {};
  sh.uProjMtx = -1;
  for (int i = 0; i < 8; i++) {
    sh.uTex[i] = -1;
    sh.uTexM[i] = -1;
    sh.uTexMtx[i] = -1;
  }
  sh.uTevColor = sh.uTevKColor = -1;
  sh.id = id;
  for (int i = 0; i < 8; i++) {
    sh.uTex[i] =
        glGetUniformLocation(sh.id, ("uTex" + std::to_string(i)).c_str());
    sh.uTexM[i] = glGetUniformLocation(sh.id, ("uTexM" + std::to_string(i)).c_str());
    sh.uTexMtx[i] = glGetUniformLocation(
        sh.id, ("uTexMtx[" + std::to_string(i) + "]").c_str());
  }
  sh.uTcMidOff = glGetUniformLocation(sh.id, "uTcMidOff[0]");
  sh.uTevKColor = glGetUniformLocation(sh.id, "uTevKColor[0]");
  if (sh.uTevKColor < 0)
    sh.uTevKColor = glGetUniformLocation(sh.id, "uTevKColor");
  sh.uTevColor = glGetUniformLocation(sh.id, "uTevColor[0]");
  if (sh.uTevColor < 0)
    sh.uTevColor = glGetUniformLocation(sh.id, "uTevColor");
  static const bool s_gxtrace3 = std::getenv("NWII_GXTRACE") != nullptr;
  if (s_gxtrace3) {
    static int un = 0;
    if (un++ < 3)
      printf("[GXTRACE] uniforms: mvp=%d tevColor=%d tevKColor=%d\n",
             sh.uProjMtx, sh.uTevColor, sh.uTevKColor);
  }
  sh.uProjMtx = glGetUniformLocation(sh.id, "mvp");
  sh.uMatColor = glGetUniformLocation(sh.id, "uMatColor[0]");
  sh.uAmbColor = glGetUniformLocation(sh.id, "uAmbColor[0]");
  sh.uChanCtrl = glGetUniformLocation(sh.id, "uChanCtrl[0]");
  sh.uLightCol = glGetUniformLocation(sh.id, "uLightCol[0]");
  sh.uLightPos = glGetUniformLocation(sh.id, "uLightPos[0]");
  sh.uLightDir = glGetUniformLocation(sh.id, "uLightDir[0]");
  sh.uLightCosAtt = glGetUniformLocation(sh.id, "uLightCosAtt[0]");
  sh.uLightDistAtt = glGetUniformLocation(sh.id, "uLightDistAtt[0]");
  sh.uFog = glGetUniformLocation(sh.id, "uFog");
  sh.uFogColor = glGetUniformLocation(sh.id, "uFogColor");
  if (const GLint rec = MeshOn() ? glGetUniformLocation(sh.id, "uRec") : -1; rec >= 0) {
    GlsUseProgram(sh.id);
    glUniform1i(rec, kRecUnit);
  }

  return sh;
}

// ---- Shader pre-warming ----
// The first time the game draws with a new combination of TEV settings, its shader is compiled -
// under 1 ms on a desktop driver, 20-40 ms on a Steam Deck's (a hitch when an item or a place is
// first seen: the hitch captures show them), and again after each port update, which changes the
// generated shaders. So each shader's drawing state (what GenerateTEVShader reads: the BP
// registers, the TEV and texture stages, the alpha test) is kept in a file in the cache folder,
// and at start-up every one of them is made again with this build's generator and compiled in the
// background (ARB/KHR_parallel_shader_compile: the driver's own threads), a batch a frame on the
// title screen; a program the game asks for while its compile is still running is waited for.
// Without parallel compiling nothing is warmed (compiling on this thread would only move the
// hitches to the start). NWII_SHADERWARM=0: off.
namespace {
struct WarmRec {
  uint32_t bp[256];
  uint8_t num_tev, prim, pad[2];
  TEVStage tev[16];
  TexStage tex[16];
  AlphaTest alpha;
};
struct WarmHeader { uint32_t magic, version, rec_size, tev_size, tex_size, alpha_size; };
constexpr uint32_t kWarmMagic = 0x48535041, kWarmVersion = 1;  // ("APSH")
std::unordered_set<uint64_t> s_warm_saved;  // keys in the file
FILE *s_warm_file = nullptr;
std::vector<WarmRec> s_warm_todo;
std::unordered_map<uint64_t, GLuint> s_warm_pending;  // compiling in the background, by key
GLuint s_warm_taken = 0;
bool s_warm_parallel = false;
size_t s_warm_started = 0, s_warm_done = 0;
double s_warm_t0 = 0;
constexpr GLenum kCompletionStatus = 0x91B1;  // GL_COMPLETION_STATUS_ARB/KHR

std::string WarmPath() {
  return nwii::runtime::host::Utf8(nwii::runtime::host::CacheHome() / "nwii-animal-parade" / "shader-states.bin");
}
bool WarmOn() {
  static const bool on = [] { const char *e = std::getenv("NWII_SHADERWARM"); return !(e && std::atoi(e) == 0); }();
  return on;
}
// the drawing state of the shader being made, put back after (all of it the renderer's own)
struct WarmSwap {
  WarmRec was;
  explicit WarmSwap(const WarmRec &r) {
    Save(was);
    std::memcpy(g_state.bp, r.bp, sizeof r.bp);
    g_state.numTevStages = r.num_tev;
    std::memcpy(g_state.tevStages, r.tev, sizeof r.tev);
    for (int i = 0; i < 16; ++i) g_state.texStages[i] = r.tex[i];
    g_state.alphaTest = r.alpha;
  }
  ~WarmSwap() {
    std::memcpy(g_state.bp, was.bp, sizeof was.bp);
    g_state.numTevStages = was.num_tev;
    std::memcpy(g_state.tevStages, was.tev, sizeof was.tev);
    for (int i = 0; i < 16; ++i) g_state.texStages[i] = was.tex[i];
    g_state.alphaTest = was.alpha;
  }
  static void Save(WarmRec &r) {
    std::memset(&r, 0, sizeof r);
    std::memcpy(r.bp, g_state.bp, sizeof r.bp);
    r.num_tev = g_state.numTevStages;
    std::memcpy(r.tev, g_state.tevStages, sizeof r.tev);
    for (int i = 0; i < 16; ++i) r.tex[i] = g_state.texStages[i];
    r.alpha = g_state.alphaTest;
  }
};

void WarmLoad() {
  static bool done = false;
  if (done || !WarmOn()) return;
  done = true;
  const std::string path = WarmPath();
  const WarmHeader want{kWarmMagic, kWarmVersion, (uint32_t)sizeof(WarmRec), (uint32_t)sizeof(TEVStage), (uint32_t)sizeof(TexStage),
                        (uint32_t)sizeof(AlphaTest)};
  bool fresh = true;
  if (FILE *f = std::fopen(path.c_str(), "rb")) {
    WarmHeader h{};
    if (std::fread(&h, sizeof h, 1, f) == 1 && !std::memcmp(&h, &want, sizeof h)) {
      fresh = false;
      WarmRec r;
      std::unordered_set<uint64_t> seen;
      while (std::fread(&r, sizeof r, 1, f) == 1) {
        uint64_t key;
        { WarmSwap sw(r); key = ShaderKey(); }
        if (seen.insert(key).second) s_warm_todo.push_back(r), s_warm_saved.insert(key);
      }
    }
    std::fclose(f);
  }
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
  s_warm_file = std::fopen(path.c_str(), fresh ? "wb" : "ab");
  if (s_warm_file && fresh) std::fwrite(&want, sizeof want, 1, s_warm_file), std::fflush(s_warm_file);
  // parallel compiling: the driver's threads (as many as it likes)
  GLint n = 0;
  glGetIntegerv(GL_NUM_EXTENSIONS, &n);
  const char *fn = nullptr;
  for (GLint i = 0; i < n && !fn; ++i) {
    const char *e = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
    if (e && !std::strcmp(e, "GL_KHR_parallel_shader_compile")) fn = "glMaxShaderCompilerThreadsKHR";
    else if (e && !std::strcmp(e, "GL_ARB_parallel_shader_compile")) fn = "glMaxShaderCompilerThreadsARB";
  }
  if (fn) {
    using MaxThreads = void (*)(GLuint);
    if (auto set = (MaxThreads)SDL_GL_GetProcAddress(fn)) set(0xFFFFFFFFu), s_warm_parallel = true;
  }
  s_warm_t0 = Elapsed();
  std::printf("[GL] shader pre-warm: %zu shaders known%s\n", s_warm_todo.size(),
              s_warm_parallel ? ", compiling in the background" : "; no parallel compiling: not warmed");
  if (!s_warm_parallel) s_warm_todo.clear();
}

// a new shader's drawing state, kept for the next start
void WarmSave(uint64_t key, uint8_t prim) {
  if (!s_warm_file || !s_warm_saved.insert(key).second || s_warm_saved.size() > 20000) return;
  WarmRec r;
  WarmSwap::Save(r);
  r.prim = prim;
  std::fwrite(&r, sizeof r, 1, s_warm_file);
  std::fflush(s_warm_file);
}

// once a frame: start a batch of compiles, and take the finished ones into the cache
void ShaderWarmStep() {
  if (s_warm_todo.empty() && s_warm_pending.empty()) return;
  for (int k = 0; k < 24 && !s_warm_todo.empty(); ++k) {
    const WarmRec r = s_warm_todo.back();
    s_warm_todo.pop_back();
    WarmSwap sw(r);
    const uint64_t key = ShaderKey();
    if (s_shader_cache.count(key) || s_warm_pending.count(key)) continue;
    const auto src = GenerateTEVShader(g_state, r.prim);
    s_warm_pending[key] = StartProgram(src.vertex_source.c_str(), src.fragment_source.c_str());
    ++s_warm_started;
  }
  for (auto it = s_warm_pending.begin(); it != s_warm_pending.end();) {
    GLint done = 0;
    glGetProgramiv(it->second, kCompletionStatus, &done);
    if (!done) { ++it; continue; }
    CheckProgram(it->second);
    s_shader_cache[it->first] = ShaderFromProgram(it->second);
    ++s_warm_done;
    it = s_warm_pending.erase(it);
  }
  if (s_warm_todo.empty() && s_warm_pending.empty())
    std::printf("[GL] shader pre-warm: %zu compiled in %.1f s\n", s_warm_done, Elapsed() - s_warm_t0);
}
// the game wants a shader still compiling in the background: wait for it (s_warm_taken)
bool TakeWarmed(uint64_t key) {
  auto it = s_warm_pending.find(key);
  if (it == s_warm_pending.end()) return false;
  s_warm_taken = it->second;
  s_warm_pending.erase(it);
  CheckProgram(s_warm_taken);
  ++s_warm_done;
  return true;
}
}  // namespace

static void SetupDrawState(const GXCommand &cmd) {
  RTimer rt_setup(s_rt.setup);
  ++s_rt.setups;
  static const bool use_shader = (std::getenv("NWII_NOSHADER") == nullptr);
  if (!use_shader)
    return;

  WarmLoad();
  uint64_t hash = ShaderKey();

  if (!g_stat_hash0)
    g_stat_hash0 = hash;
  g_stat_shaders = (uint64_t)s_shader_cache.size();
  s_skip_draw = false;
  auto it = s_shader_cache.find(hash);
  if (it != s_shader_cache.end()) {
    s_active_shader = it->second;
  } else if (s_compile_budget && s_compiles_this_frame >= kMaxCompilesPerFrame) {
    // Shader not compiled yet and out of budget this frame: skip the draw
    // rather than render this geometry with whatever shader is bound —
    // wrong TEV/texture/uniforms is the "каша". The cache fills over the
    // next few frames, so the geometry appears once its shader is ready.
    s_skip_draw = true;
    return;
  } else {
    ++s_compiles_this_frame;
    // NWII_SHADERLOG: one line per new shader with the state that shaped it.
    static const bool s_shlog = std::getenv("NWII_SHADERLOG") != nullptr;
    if (s_shlog) {
      printf("[SHLOG] hash=%llx tev=%d texgens=%d chans=%d chanctl=%X/%X/%X/%X "
             "mat0=%08X amb0=%08X texgen0=%X texgen1=%X proj=%d tex0=%08X %ux%u f%u "
             "kcol=%06X/%06X\n",
             (unsigned long long)hash, g_state.numTevStages, g_state.numTexGens,
             g_state.numChans, g_state.xf[0x0E], g_state.xf[0x0F],
             g_state.xf[0x10], g_state.xf[0x11], g_state.xf[0x0C],
             g_state.xf[0x0A], g_state.xf[0x40], g_state.xf[0x41],
             (int)CurrentIsPerspective(), g_state.texStages[0].base_addr,
             g_state.texStages[0].width, g_state.texStages[0].height,
             g_state.texStages[0].format, g_state.bp[0xF6], g_state.bp[0xF7]);
      printf("    ksel F6-FD=%06X %06X %06X %06X %06X %06X %06X %06X aenv0=%06X aenv1=%06X\n",
             g_state.bp[0xF6], g_state.bp[0xF7], g_state.bp[0xF8], g_state.bp[0xF9],
             g_state.bp[0xFA], g_state.bp[0xFB], g_state.bp[0xFC], g_state.bp[0xFD],
             g_state.bp[0xC1], g_state.bp[0xC3]);
      for (int i = 0; i < g_state.numTevStages && i < 16; i++) {
        const auto &s = g_state.tevStages[i];
        printf("    st%d map=%d coord=%d chan=%d C(%d,%d,%d,%d op%d b%d s%d ->%d) "
               "A(%d,%d,%d,%d op%d b%d s%d ->%d)\n",
               i, s.texMap == 0xFF ? -1 : s.texMap, s.texCoord, s.colorChan,
               s.colorInA, s.colorInB, s.colorInC, s.colorInD, s.colorOp,
               s.colorBias, s.colorScale, s.colorRegId, s.alphaInA, s.alphaInB,
               s.alphaInC, s.alphaInD, s.alphaOp, s.alphaBias, s.alphaScale,
               s.alphaRegId);
      }
    }
    auto src = GenerateTEVShader(g_state, cmd.prim_type);
    // NWII_SHADERDIR=<dir>: write each generated shader as <hash>.vert/.frag
    if (const char *sd = std::getenv("NWII_SHADERDIR")) {
      char path[512];
      std::snprintf(path, sizeof path, "%s/%llx.frag", sd, (unsigned long long)hash);
      if (FILE *f = std::fopen(path, "w")) { std::fputs(src.fragment_source.c_str(), f); std::fclose(f); }
      std::snprintf(path, sizeof path, "%s/%llx.vert", sd, (unsigned long long)hash);
      if (FILE *f = std::fopen(path, "w")) { std::fputs(src.vertex_source.c_str(), f); std::fclose(f); }
    }
    static const bool s_shdump1 = std::getenv("NWII_SHADERDUMP") != nullptr;
    if (s_shdump1) {
      static int sn = 0;
      if (sn++ < 2)
        printf("[SHADER %d] ==== FS ====\n%s\n============\n", sn,
               src.fragment_source.c_str());
    }
    GLShader sh = ShaderFromProgram(TakeWarmed(hash) ? s_warm_taken : CompileShader(src.vertex_source.c_str(), src.fragment_source.c_str()));
    WarmSave(hash, cmd.prim_type);

    static const bool s_shdump2 = std::getenv("NWII_SHADERDUMP") != nullptr;
    if (s_shdump2) {
      static int vn2 = 0;
      if (vn2++ < 1) {
        printf("==== VS ====\n%s\n", src.vertex_source.c_str());
        GLint ok = 0;
        glGetProgramiv(sh.id, GL_LINK_STATUS, &ok);
        printf("link=%d\n", ok);
        char log[1024] = {0};
        GLsizei n = 0;
        glGetProgramInfoLog(sh.id, 1023, &n, log);
        if (n)
          printf("proglog: %s\n", log);
        GLint na = 0;
        glGetProgramiv(sh.id, GL_ACTIVE_UNIFORMS, &na);
        printf("active uniforms=%d:", na);
        for (GLint i = 0; i < na; i++) {
          char nm[64];
          GLsizei len;
          GLint sz;
          GLenum ty;
          glGetActiveUniform(sh.id, i, 63, &len, &sz, &ty, nm);
          printf(" %s", nm);
        }
        printf("\n");
      }
    }
    s_shader_cache[hash] = sh;
    s_active_shader = sh;
    if (gx_trace())
      printf("[GXTRACE] Compiled new shader! Hash: %llx\n",
             (unsigned long long)hash);
  }

  GlsUseProgram(s_active_shader.id);
  ApplyProjection(s_active_shader.uProjMtx);
  ApplyZMode();
  ApplyBlend();
  ApplyCullMode();
  ApplyViewportScissor();

  for (int i = 0; i < 8; ++i) {
    if (g_state.texStages[i].base_addr != 0 && s_active_shader.uTex[i] >= 0) {
      const GLint unit = i;
      if (!UniformSame(s_active_shader.uTex[i], &unit, sizeof unit))
        glUniform1i(s_active_shader.uTex[i], unit);
    }
    if (g_state.texStages[i].base_addr != 0 && s_active_shader.uTexM[i] >= 0) {
      const GLint unit = 8 + i;
      if (!UniformSame(s_active_shader.uTexM[i], &unit, sizeof unit))
        glUniform1i(s_active_shader.uTexM[i], unit);
    }
  }

  // XF channel state changes every frame (material fades, light motion), so
  // it is uploaded per draw run rather than baked into the shader.
  {
    auto unpack = [](uint32_t c, float *o) {
      o[0] = ((c >> 24) & 0xFF) / 255.f;
      o[1] = ((c >> 16) & 0xFF) / 255.f;
      o[2] = ((c >> 8) & 0xFF) / 255.f;
      o[3] = (c & 0xFF) / 255.f;
    };
    float mat[8], amb[8];
    unpack(g_state.xf[0x00C], mat);
    unpack(g_state.xf[0x00D], mat + 4);
    unpack(g_state.xf[0x00A], amb);
    unpack(g_state.xf[0x00B], amb + 4);
    if (s_active_shader.uMatColor >= 0)
      if (!UniformSame(s_active_shader.uMatColor, mat, sizeof mat)) glUniform4fv(s_active_shader.uMatColor, 2, mat);
    if (s_active_shader.uAmbColor >= 0)
      if (!UniformSame(s_active_shader.uAmbColor, amb, sizeof amb)) glUniform4fv(s_active_shader.uAmbColor, 2, amb);
    if (s_active_shader.uChanCtrl >= 0) {
      GLint cc[4] = {(GLint)g_state.xf[0x00E], (GLint)g_state.xf[0x00F],
                     (GLint)g_state.xf[0x010], (GLint)g_state.xf[0x011]};
      if (!UniformSame(s_active_shader.uChanCtrl, cc, sizeof cc)) glUniform1iv(s_active_shader.uChanCtrl, 4, cc);
    }
    float lcol[32], lpos[32], ldir[32], lcos[32], ldist[32];
    for (int i = 0; i < 8; i++) {
      const float *L = g_state.lights[i];
      uint32_t c;
      std::memcpy(&c, &L[3], 4);
      unpack(c, lcol + i * 4);
      lcos[i * 4 + 0] = L[4]; lcos[i * 4 + 1] = L[5]; lcos[i * 4 + 2] = L[6];
      lcos[i * 4 + 3] = 0.f;
      ldist[i * 4 + 0] = L[7]; ldist[i * 4 + 1] = L[8]; ldist[i * 4 + 2] = L[9];
      ldist[i * 4 + 3] = 0.f;
      lpos[i * 4 + 0] = L[10]; lpos[i * 4 + 1] = L[11]; lpos[i * 4 + 2] = L[12];
      lpos[i * 4 + 3] = 0.f;
      ldir[i * 4 + 0] = L[13]; ldir[i * 4 + 1] = L[14]; ldir[i * 4 + 2] = L[15];
      ldir[i * 4 + 3] = 0.f;
    }
    if (s_active_shader.uLightCol >= 0)
      if (!UniformSame(s_active_shader.uLightCol, lcol, sizeof lcol)) glUniform4fv(s_active_shader.uLightCol, 8, lcol);
    if (s_active_shader.uLightPos >= 0)
      if (!UniformSame(s_active_shader.uLightPos, lpos, sizeof lpos)) glUniform4fv(s_active_shader.uLightPos, 8, lpos);
    if (s_active_shader.uLightDir >= 0)
      if (!UniformSame(s_active_shader.uLightDir, ldir, sizeof ldir)) glUniform4fv(s_active_shader.uLightDir, 8, ldir);
    if (s_active_shader.uLightCosAtt >= 0)
      if (!UniformSame(s_active_shader.uLightCosAtt, lcos, sizeof lcos)) glUniform4fv(s_active_shader.uLightCosAtt, 8, lcos);
    if (s_active_shader.uLightDistAtt >= 0)
      if (!UniformSame(s_active_shader.uLightDistAtt, ldist, sizeof ldist)) glUniform4fv(s_active_shader.uLightDistAtt, 8, ldist);
  }

  float kcolor[16] = {0};
  float color[16] = {0};

  for (int i = 0; i < 8; i++) {
    if (s_active_shader.uTexMtx[i] >= 0) {
      float mat[16] = {0};
      mat[0] = mat[5] = mat[10] = mat[15] = 1.0f;
      if (!UniformSame(s_active_shader.uTexMtx[i], mat, 16 * sizeof(float)))
        glUniformMatrix4fv(s_active_shader.uTexMtx[i], 1, GL_FALSE, mat);
    }
  }

  auto decode11 = [](uint32_t val, int shift) -> float {
    int v = (val >> shift) & 0x7FF;
    if (v & 0x400)
      v |= ~0x7FF;
    return (float)v / 255.0f;
  };

  for (int i = 0; i < 4; i++) {
    const uint32_t ra = g_state.tevRegRaw[i * 2], bg = g_state.tevRegRaw[i * 2 + 1];
    const uint32_t kra = g_state.tevKonstRaw[i * 2], kbg = g_state.tevKonstRaw[i * 2 + 1];
    color[i * 4 + 0] = decode11(ra, 0);
    color[i * 4 + 3] = decode11(ra, 12);
    color[i * 4 + 2] = decode11(bg, 0);
    color[i * 4 + 1] = decode11(bg, 12);
    // konst colours are unsigned 8-bit
    kcolor[i * 4 + 0] = (kra & 0xFF) / 255.f;
    kcolor[i * 4 + 3] = ((kra >> 12) & 0xFF) / 255.f;
    kcolor[i * 4 + 2] = (kbg & 0xFF) / 255.f;
    kcolor[i * 4 + 1] = ((kbg >> 12) & 0xFF) / 255.f;
  }
  if (g_dump_frame)
    printf("[DUMP]   tevregs C0=(%.2f %.2f %.2f %.2f) C1=(%.2f %.2f %.2f %.2f) "
           "C2=(%.2f %.2f %.2f %.2f) PREV=(%.2f %.2f %.2f %.2f) K0=(%.2f %.2f %.2f %.2f)\n",
           color[4], color[5], color[6], color[7], color[8], color[9], color[10],
           color[11], color[12], color[13], color[14], color[15], color[0],
           color[1], color[2], color[3], kcolor[0], kcolor[1], kcolor[2], kcolor[3]);
  if (g_dump_frame)
    printf("[DUMP]   K1=(%.2f %.2f %.2f %.2f) K2=(%.2f %.2f %.2f %.2f) K3=(%.2f %.2f %.2f %.2f)\n",
           kcolor[4], kcolor[5], kcolor[6], kcolor[7], kcolor[8], kcolor[9], kcolor[10],
           kcolor[11], kcolor[12], kcolor[13], kcolor[14], kcolor[15]);
  if (g_dump_frame)
    printf("[DUMP]   fog EE=%06X EF=%06X F0=%06X F1=%06X F2=%06X E8=%06X\n", g_state.bp[0xEE],
           g_state.bp[0xEF], g_state.bp[0xF0], g_state.bp[0xF1], g_state.bp[0xF2], g_state.bp[0xE8]);

  static const bool s_tevtrace = std::getenv("NWII_TEVTRACE") != nullptr;
  if (s_tevtrace) {
    static int tn = 0;
    if (tn++ < 4)
      printf("[TEV] bp E0=%06X E1=%06X E2=%06X E3=%06X | "
             "color0=(%.2f,%.2f,%.2f,%.2f) color1=(%.2f,%.2f,%.2f,%.2f)\n",
             g_state.bp[0xE0], g_state.bp[0xE1], g_state.bp[0xE2],
             g_state.bp[0xE3], color[0], color[1], color[2], color[3], color[4],
             color[5], color[6], color[7]);
  }
  if (s_active_shader.uTevKColor >= 0)
    if (!UniformSame(s_active_shader.uTevKColor, kcolor, sizeof kcolor)) glUniform4fv(s_active_shader.uTevKColor, 4, kcolor);
  if (s_active_shader.uFog >= 0) {
    // A and C: sign(1) exponent(8) mantissa(11) packed in 20 bits = the top of
    // an IEEE single
    auto gxfloat = [](uint32_t v) {
      uint32_t bits = ((v >> 19) & 1) << 31 | ((v >> 11) & 0xFF) << 23 | (v & 0x7FF) << 12;
      float f;
      std::memcpy(&f, &bits, 4);
      return f;
    };
    const float fog[4] = {gxfloat(g_state.bp[0xEE]), gxfloat(g_state.bp[0xF1]),
                          (float)(g_state.bp[0xEF] & 0xFFFFFF), (float)(g_state.bp[0xF0] & 0x1F)};
    if (!UniformSame(s_active_shader.uFog, fog, sizeof fog)) glUniform4fv(s_active_shader.uFog, 1, fog);
    const uint32_t fc = g_state.bp[0xF2];
    const float fogc[3] = {((fc >> 16) & 0xFF) / 255.f, ((fc >> 8) & 0xFF) / 255.f, (fc & 0xFF) / 255.f};
    if (!UniformSame(s_active_shader.uFogColor, fogc, sizeof fogc)) glUniform3fv(s_active_shader.uFogColor, 1, fogc);
  }
  if (s_active_shader.uTevColor >= 0)
    if (!UniformSame(s_active_shader.uTevColor, color, sizeof color)) glUniform4fv(s_active_shader.uTevColor, 4, color);
}

// NWII_EMITCHECK=1: also finish each worker-finished vertex at draw time and report differences
// (checks that the parse-time XF snapshot matches the renderer's state).
static void CheckEmitted(const GXCommand &cmd) {
  static int reported = 0;
  if (reported >= 40) return;
  const EmitState st = CurrentEmitState();
  for (size_t k = 0; k < cmd.vertices.size() && k < cmd.emitted_n && reported < 40; ++k) {
    BatchVertex bv;
    EmitVertexWith(cmd.vertices[k], st, bv);
    if (std::memcmp(&bv, &cmd.emit_dst[k], sizeof bv) != 0) {
      const float *a = &bv.x, *b = &cmd.emit_dst[k].x;
      int first = 0;
      while (first < (int)(sizeof bv / 4) && a[first] == b[first]) ++first;
      printf("[EMITCHECK] t=%.2f prim %02X vertex %zu/%zu: field %d draw-time %g, worker %g\n", Elapsed(),
             cmd.prim_type, k, cmd.vertices.size(), first, a[first], b[first]);
      ++reported;
      break;
    }
  }
}

// Texture coordinates projected onto the screen from the vertex's position (a projective texgen
// from the position whose matrix, taken back to view space, divides by depth alone): the game
// projects a copy of the picture onto surfaces this way - behind a tree's leaves the player shows
// through them, the leaves sampling a copy of her drawn alone at the start of the picture. In an
// in-between picture the vertex is drawn somewhere else (the camera correction of game-side
// smoothing, or the renderer's own halfway position) but its texture coordinates were made from
// where it was, so the copy was sampled half a step off: her outline jumped back and forth at 30 a
// second. ScreenTcs finds such coordinates in a draw and makes them again from a new position.
struct ScreenTcs {
  struct C { int k, tm; bool post, norm; int pb; };
  C c[8];
  int n = 0;
  EmitState st{};
  float a[8][12];
  int a_mi[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
  void Find(uint32_t mi0, int nt, const uint8_t *tex_mtx) {  // mi0: the first vertex's position matrix index; the draw's texture ones
    st = CurrentEmitState();
    for (int k = 0; k < (int)st.num_texgens && k < 8 && k < nt; ++k) {
      const uint32_t tg = st.texgen[k];
      const bool proj = (tg >> 1) & 1, abc1 = (tg >> 2) & 1;
      const int type = (tg >> 4) & 7, src = (tg >> 7) & 0x1F, tm = tex_mtx[k];
      if (!proj || !abc1 || type != 0 || src != 0 || tm == 60 || tm * 4 + 12 > 256) continue;
      // its view-space form for the first vertex's position matrix: q's row must be depth alone
      const int mb = (int)mi0 * 4;
      float inv[12], m[12];
      if (mb + 12 > 256 || !Inv34(&st.pos[mb], inv)) continue;
      Mul34(&st.pos[tm * 4], inv, m);
      // In an in-between picture the game has made some of these matrices with the in-between
      // camera already (trees as she runs past: which ones changes from tick to tick). Those
      // coordinates are right as they are - made again they were off by the camera's move the other
      // way, and the crops seen through the tree jumped back and forth. The camera a matrix was made
      // with is the one from whose view the projection is plain: no turn, no offset.
      if (s_cam_corr_on && !s_cam_corr_mid) {
        const auto off = [](const float *q) {
          return std::fabs(q[3]) + std::fabs(q[7]) + std::fabs(q[11]) +
                 10.f * (std::fabs(q[1]) + std::fabs(q[4]) + std::fabs(q[8]) + std::fabs(q[9]));
        };
        float back[12], mid[12];
        if (Inv34(s_cam_corr, back)) {
          Mul34(m, back, mid);
          if (off(mid) < off(m)) continue;
        }
      }
      if (std::fabs(m[10]) < 1e-6f || std::fabs(m[8]) + std::fabs(m[9]) + std::fabs(m[11]) > 0.01f * std::fabs(m[10])) continue;
      const uint32_t pt = st.post[k];
      c[n++] = {k, tm, st.dual, ((pt >> 8) & 1) != 0, (int)(pt & 0x3F) * 4};
      static const bool scrlog = std::getenv("NWII_SCRLOG") != nullptr;  // (which textures these coordinates sample)
      if (scrlog)
        for (int stg = 0; stg < g_state.numTevStages && stg < 16; ++stg)
          if (g_state.tevStages[stg].texCoord == k && g_state.tevStages[stg].texMap < 8)
            std::printf("[SCRLOG] coord %d samples %08X\n", k, g_state.texStages[g_state.tevStages[stg].texMap].base_addr);
    }
  }
  // coordinates k < kmax of a vertex drawn with position matrix mi, made from view-space position pos
  void Make(int mi, const float *pos, float *tc, int kmax) {
    for (int j = 0; j < n; ++j) {
      const C &s = c[j];
      if (s.k >= kmax) continue;
      if (a_mi[j] != mi) {
        float inv[12];
        if (mi * 4 + 12 > 256 || !Inv34(&st.pos[mi * 4], inv)) continue;
        Mul34(&st.pos[s.tm * 4], inv, a[j]);
        a_mi[j] = mi;
      }
      const float *m = a[j];
      float o[3];
      for (int r = 0; r < 3; ++r) o[r] = m[4 * r] * pos[0] + m[4 * r + 1] * pos[1] + m[4 * r + 2] * pos[2] + m[4 * r + 3];
      if (s.post) {
        if (s.norm) {
          const float len = std::sqrt(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
          if (len > 0.f) for (float &x : o) x /= len;
        }
        if (s.pb + 12 <= 256) {
          const float *p = &st.postm[s.pb], p0 = o[0], p1 = o[1], p2 = o[2];
          for (int r = 0; r < 3; ++r) o[r] = p[4 * r] * p0 + p[4 * r + 1] * p1 + p[4 * r + 2] * p2 + p[4 * r + 3];
        }
      }
      std::memcpy(tc + 3 * s.k, o, sizeof o);
    }
  }
};

// A draw from raw vertices: its record into the ring, moved by the camera correction in an
// in-between picture (as EmitPrimitive does to each vertex), and the draw onto the run
static void EmitMesh(const GXCommand &cmd) {
  if (!s_batch.empty()) FlushBatch();
  if (nwii_widescreen()) s_wide_group.live = false;  // (as EmitPrimitive)
  const int nt = cmd.compact_nt;
  const size_t stride = MeshStride(nt) * sizeof(float);
  MeshDraw d{0, 0, (GLsizei)cmd.emitted_n, 0};
  float *streamed = nullptr;
  if (cmd.mesh_kind == kMeshCached) {
    if (cmd.mesh->arena < 0) MeshUpload(*cmd.mesh);
    d.vao = s_arenas[cmd.mesh->arena].vao, d.first = (GLint)cmd.mesh->first;
  } else {
    VertexRing &r = s_ring;
    const size_t bytes = cmd.emitted_n * stride;
    if ((r.off + stride - 1) / stride * stride + bytes > (r.cur + 1) * VertexRing::kPart) FlushBatch();  // (as RecPlace)
    const size_t at = RingPlace(bytes, stride);
    std::memcpy(r.mem + at, reinterpret_cast<const char *>(cmd.emit_dst) + sizeof(MeshRec), bytes);
    r.off = at + bytes;
    streamed = reinterpret_cast<float *>(r.mem + at);
    d.vao = s_ring_vao[nt], d.first = (GLint)(at / stride);
  }
  d.rec = RecPlace();
  const MeshRec &in = *reinterpret_cast<const MeshRec *>(cmd.emit_dst);
  MeshRec &out = s_rec.mem[d.rec];
  if (s_cam_corr_on && !s_cam_corr_mid && CurrentIsPerspective()) {
    const float *c = s_cam_corr;
    MeshRec m;
    Mul34(c, in.pos, m.pos);
    for (int i = 0; i < 3; ++i) {
      for (int j = 0; j < 3; ++j) m.nrm[4 * i + j] = c[4 * i] * in.nrm[j] + c[4 * i + 1] * in.nrm[4 + j] + c[4 * i + 2] * in.nrm[8 + j];
      m.nrm[4 * i + 3] = 0.f;
    }
    std::memcpy(m.tex, in.tex, nt * sizeof in.tex[0]);
    ScreenTcs scr;
    scr.Find(cmd.compact_mi, nt, cmd.tex_mtx);
    for (int j = 0; j < scr.n; ++j) {  // (ScreenTcs::Make for a whole draw: the projection, back from view space, after the move)
      const ScreenTcs::C &s = scr.c[j];
      float inv[12], a[12], b[12];
      if (!Inv34(&scr.st.pos[cmd.compact_mi * 4], inv)) continue;
      if (s.post && s.norm) {  // (made with the draw's vertices, which are streamed then: made again there)
        if (streamed)
          for (uint32_t i = 0; i < cmd.emitted_n; ++i) {
            const float *v = reinterpret_cast<const float *>(cmd.emit_dst) + sizeof(MeshRec) / sizeof(float) + i * MeshStride(nt);
            float p[3], tc[24];
            for (int k = 0; k < 3; ++k) p[k] = m.pos[4 * k] * v[0] + m.pos[4 * k + 1] * v[1] + m.pos[4 * k + 2] * v[2] + m.pos[4 * k + 3];
            scr.Make(cmd.compact_mi, p, tc, nt);
            std::memcpy(streamed + i * MeshStride(nt) + 10 + 3 * s.k, tc + 3 * s.k, 3 * sizeof(float));
          }
        continue;
      }
      Mul34(&scr.st.pos[s.tm * 4], inv, a);
      Mul34(a, m.pos, b);
      if (s.post && s.pb + 12 <= 256) Mul34(&scr.st.postm[s.pb], b, m.tex[s.k]);
      else std::memcpy(m.tex[s.k], b, sizeof b);
    }
    std::memcpy(&out, &m, sizeof(float) * (24 + 12 * (size_t)nt));
    // NWII_MESHCHECK=1: against EmitPrimitive's way, a vertex at a time
    static const bool check = std::getenv("NWII_MESHCHECK") != nullptr;
    if (const float *raw = !check ? nullptr : cmd.mesh_kind == kMeshCached ? cmd.mesh->data.data()
                                            : reinterpret_cast<const float *>(cmd.emit_dst) + sizeof(MeshRec) / sizeof(float)) {
      static uint64_t verts = 0, bad = 0, screen = 0;
      static int said = 0;
      auto through = [](const float *a, const float *p, float *o) {
        for (int k = 0; k < 3; ++k) o[k] = a[4 * k] * p[0] + a[4 * k + 1] * p[1] + a[4 * k + 2] * p[2] + a[4 * k + 3];
      };
      for (uint32_t i = 0; i < cmd.emitted_n; i += 5, ++verts) {
        const float *v = raw + i * MeshStride(nt);
        float view[3], p[3], q[3], tc[24], o[3];
        through(in.pos, v, view), through(c, view, p), through(m.pos, v, q);
        for (int t = 0; t < nt; ++t) through(in.tex[t], v + 10 + 3 * t, tc + 3 * t);
        scr.Make(cmd.compact_mi, p, tc, nt);
        float worst = 0;
        for (int k = 0; k < 3; ++k) worst = std::max(worst, std::fabs(p[k] - q[k]) / std::max(1.f, std::fabs(p[k])));
        for (int t = 0; t < nt; ++t) {
          through(m.tex[t], v + 10 + 3 * t, o);
          for (int k = 0; k < 3; ++k) worst = std::max(worst, std::fabs(o[k] - tc[3 * t + k]) / std::max(1.f, std::fabs(o[k])));
        }
        screen += scr.n > 0;
        if (!(worst < 2e-3f) && ++bad && said++ < 40) std::printf("[MESHCHECK] moved vertex %u of %u off by %g (%d screen coordinates)\n", i, cmd.emitted_n, worst, scr.n);
      }
      static uint64_t next = 5000000;
      if (verts > next) next += 5000000, std::printf("[MESHCHECKED] %llu million moved vertices (%llu with screen coordinates), %llu not the same\n", (unsigned long long)(verts / 1000000), (unsigned long long)screen, (unsigned long long)bad);
    }
  } else {
    std::memcpy(&out, &in, sizeof(float) * (24 + 12 * (size_t)nt));
  }
  s_mesh_run.push_back(d);
}

static void EmitPrimitive(const GXCommand &cmd) {
  RTimer rt_emit(s_rt.emit);
  ++s_rt.draws;
  if (cmd.mesh_kind) { EmitMesh(cmd); return; }
  if (!s_mesh_run.empty()) FlushBatch();
  const auto &v = cmd.vertices;
  const int nt = TexCoordsUsed();
  // screen-projected coordinates to make again: for the camera correction (game-side smoothing)
  // or the renderer's in-between picture (guided)
  ScreenTcs scr;
  if (cmd.emitted_n && CurrentIsPerspective() && ((s_cam_corr_on && !s_cam_corr_mid) || Guided())) scr.Find(cmd.compact_nt >= 0 ? cmd.compact_mi : cmd.emit_dst[0].mi, nt, cmd.tex_mtx);
  const bool midtc = Interp() && cmd.emitted_n && (cmd.interp_tc_spatial || (Guided() && scr.n));
  float tcoff[8][3] = {};
  if (Guided() && cmd.emitted_n)
    for (int t = 0; t < 8; ++t)
      if (cmd.tc_mid_mask >> t & 1) std::copy(cmd.tc_mid_off->v[t], cmd.tc_mid_off->v[t] + 3, tcoff[t]);
  if (nt != s_batch_nt || midtc != s_batch_midtc || (Interp() && std::memcmp(tcoff, s_batch_tcoff, sizeof tcoff))) {
    FlushBatch();
    s_batch_nt = nt;
    s_batch_midtc = midtc;
    std::memcpy(s_batch_tcoff, tcoff, sizeof tcoff);
  }
  // compact vertices in the 3D scene: straight into the batch (most of a picture's)
  if (cmd.emitted_n && cmd.compact_nt >= nt && CurrentIsPerspective() && !scr.n && !Interp()) {
    if (nwii_widescreen()) s_wide_group.live = false;  // (as below)
    BatchCopyCompact(reinterpret_cast<const float *>(cmd.emit_dst), 10 + 3 * (size_t)cmd.compact_nt,
                     cmd.emitted_n - cmd.emitted_n % 3, s_cam_corr_on && !s_cam_corr_mid ? s_cam_corr : nullptr);
    return;
  }
  if (cmd.emitted_n) {
    const GPUVertex *const whole = WholeVertices(cmd);
    // Hide button prompts (ap_widescreen.cpp: kind 4): the field's prompt icons in the top-right
    // corner aren't drawn (by where the game puts them, before any widescreen placing)
    if ((s_wide_tag >> 24 & 0x3F) == 4 && !CurrentIsPerspective()) {
      float cx = 0, cy = 0;
      for (size_t i = 0; i < cmd.emitted_n; ++i) cx += whole[i].x, cy += whole[i].y;
      cx = cx / cmd.emitted_n * g_state.projection[0] + g_state.projection[1];
      cy = cy / cmd.emitted_n * g_state.projection[2] + g_state.projection[3];
      if (cx > 0.55f && cy > 0.f) return;
    }
    static const bool check = std::getenv("NWII_EMITCHECK") != nullptr;
    if (check) CheckEmitted(cmd);
    const GPUVertex *e = whole;
    const size_t n = cmd.emitted_n;
    bool hud_scaled = false;  // (HUD size: below, once widescreen has placed the piece)
    // in-between positions (interpolation), one per finished vertex
    static float corr[64][12];
    uint64_t have = 0;
    const float *fallback = nullptr;
    const GPUVertex *prev_v = nullptr, *prev_tc = nullptr;  // last frame's vertices: positions, texcoords
    const int mt = (int)MidTexCoords();
    if (Interp()) {
      static const bool nomatch = IpTest("nomatch");
      static const bool iplog = std::getenv("NWII_INTERPLOG") != nullptr;
      const auto t0 = iplog ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
      if (Guided()) GuidedDraw(cmd, corr, have, fallback);
      else if (!nomatch) InterpDraw(cmd, e, n, nt, corr, have, fallback, prev_v, prev_tc);
      // NWII_GUIDEPROBE=x0,y0,x1,y1 (a test, 640 x 480 pixels): guided, each 3D draw whose
      // vertices' middle lands in that box - its matrices, which have halfway values, its texture
      static const char *probe = std::getenv("NWII_GUIDEPROBE");
      if (probe && Guided() && CurrentIsPerspective() && n) {
        static float pb[4] = {-1, -1, -1, -1};
        if (pb[0] < 0) std::sscanf(probe, "%f,%f,%f,%f", &pb[0], &pb[1], &pb[2], &pb[3]);
        float cx = 0, cy = 0, cz = 0;
        for (size_t i = 0; i < n; ++i) cx += e[i].x, cy += e[i].y, cz += e[i].z;
        cx /= n, cy /= n, cz /= n;
        const float *P = g_state.projection;
        if (cz < -1e-3f) {
          const float sx = ((P[0] * cx + P[1] * cz) / -cz + 1.f) * 320.f, sy = (1.f - (P[2] * cy + P[3] * cz) / -cz) * 240.f;
          if (sx >= pb[0] && sx <= pb[2] && sy >= pb[1] && sy <= pb[3]) {
            uint64_t used = 0;
            for (size_t i = 0; i < n; ++i) if (e[i].mi < 64) used |= 1ull << e[i].mi;
            std::printf("[PROBE] at %.1f,%.1f: %zu verts, prim %02x, matrices %llx, halfway %llx, midpos %d, pos %08x, tex %08x, mtx records %zu/%zu, cam corr %d\n",
                        sx, sy, n, cmd.prim_type, (unsigned long long)used, (unsigned long long)have, (int)(cmd.mid_pos.size() == 3 * n),
                        cmd.dbg_pos_base, g_state.texStages[0].base_addr, cmd.interp_mtx.size() / 13, cmd.interp_mid.size() / 12,
                        (int)(s_cam_corr_on && s_cam_corr_mid));
          }
        }
      }
      // Vertex blends that collapse (a CPU-posed character turning round: the average of the
      // two poses is much smaller than either) use the real-frame shape instead
      if (prev_v && n >= 3 && CurrentIsPerspective()) {
        const size_t step = std::max<size_t>(1, n / 16);
        auto spread = [&](auto pos) {
          float c[3] = {0, 0, 0}, k = 0, d = 0;
          for (size_t i = 0; i < n; i += step, ++k) { float q[3]; pos(i, q); for (int a = 0; a < 3; ++a) c[a] += q[a]; }
          for (int a = 0; a < 3; ++a) c[a] /= k;
          for (size_t i = 0; i < n; i += step) {
            float q[3]; pos(i, q);
            d += std::sqrt((q[0] - c[0]) * (q[0] - c[0]) + (q[1] - c[1]) * (q[1] - c[1]) + (q[2] - c[2]) * (q[2] - c[2]));
          }
          return d / k;
        };
        const float sp = spread([&](size_t i, float *q) { q[0] = prev_v[i].x, q[1] = prev_v[i].y, q[2] = prev_v[i].z; });
        const float sc = spread([&](size_t i, float *q) { q[0] = e[i].x, q[1] = e[i].y, q[2] = e[i].z; });
        const float sm = spread([&](size_t i, float *q) {
          q[0] = 0.5f * (prev_v[i].x + e[i].x), q[1] = 0.5f * (prev_v[i].y + e[i].y), q[2] = 0.5f * (prev_v[i].z + e[i].z);
        });
        if (sm < 0.85f * std::min(sp, sc)) prev_v = prev_tc = nullptr;  // (~60 degrees or more)
      }
      // The screen's own 2D (tagged kWideStill by ap_widescreen.cpp: menus, text, the HUD, and 3D
      // models drawn flat - shopkeepers, Finn on the help screen) gets no in-between: it barely
      // moves, and matching its pieces to last frame's one by one went wrong - letters paired
      // with their neighbours ("hello"), a shopkeeper's face whose texture changed stayed put
      // while the body moved half way (seams at the texture boundaries). The world's 2D
      // (nameplates over moving pets) and 2D drawn into textures (shadows) keep it.
      if (!CurrentIsPerspective() && (s_wide_tag & kWideStill)) prev_v = prev_tc = nullptr, have = 0, fallback = nullptr;
      if (iplog) s_ip_t_match += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      static const float ident0[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
      if (!fallback) fallback = ident0;
      if (!prev_v && CurrentIsPerspective() && !Guided())
        for (size_t r = 0; r + 13 <= cmd.interp_mtx.size(); r += 13) {
          const uint32_t mi = (uint32_t)cmd.interp_mtx[r];
          if (mi >= 64 || (have >> mi & 1)) continue;
          auto it = s_ip_corr_by_mtx.find(MtxHash(&cmd.interp_mtx[r + 1]));
          if (it == s_ip_corr_by_mtx.end()) continue;
          std::memcpy(corr[mi], it->second.data(), sizeof(float) * 12);
          have |= 1ull << mi;
        }
    }
    static const bool iplog2 = Interp() && std::getenv("NWII_INTERPLOG") != nullptr;
    const auto tp0 = iplog2 ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    struct PutTimer {
      bool on; std::chrono::steady_clock::time_point t;
      ~PutTimer() { if (on) s_ip_t_put += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); }
    } put_timer{iplog2, tp0};
    // With interpolation each put also gets the vertex's in-between position, then texcoords
    // 0..mt-1 (averaged with the matched draw's last frame: linear in the texture matrix, so the
    // same as interpolating it), computed here while the vertex is being read anyway
    // widescreen: 2D elements narrowed to 3/4 about the anchor of their tag (see s_wide_pass)
    float anchor = 0;
    bool narrow = false;
    {
      static const double at = [] { const char *v = std::getenv("NWII_WIDELOG"); return v ? std::atof(v) : -1.0; }();
      static const double secs = std::getenv("NWII_WIDELOGSECS") ? std::atof(std::getenv("NWII_WIDELOGSECS")) : 0.034;
      if (at >= 0 && Elapsed() >= at && Elapsed() < at + secs && !CurrentIsPerspective() && n) {
        float x0 = e[0].x, x1 = e[0].x, y0 = e[0].y, y1 = e[0].y;
        for (size_t i = 1; i < n; ++i)
          x0 = std::min(x0, e[i].x), x1 = std::max(x1, e[i].x), y0 = std::min(y0, e[i].y), y1 = std::max(y1, e[i].y);
        printf("[WIDELOG] layer=%08X tag=%u/%.2f tex=%08X pass=%d proj=(%.5f %.3f %.5f %.3f) rect=(%.0f %.0f %.0f %.0f) n=%zu mtx_t=%.1f\n",
               0x8024CA00 + (s_wide_tag >> 16 & 0xFF) * 4, s_wide_tag >> 24 & 0x3F, (float)(int16_t)(s_wide_tag & 0xFFFF) / 8192.f,
               g_state.texStages[0].base_addr, s_wide_pass,
               g_state.projection[0], g_state.projection[1], g_state.projection[2], g_state.projection[3], x0, y0, x1, y1, n,
               cmd.interp_mtx.size() >= 13 ? cmd.interp_mtx[4] : -999.f);
      }
    }
    const float p0 = g_state.projection[0], p1 = g_state.projection[1];
    const float p2 = g_state.projection[2], p3 = g_state.projection[3];
    // The picture's own 2D is drawn 480 lines tall; 2D drawn into textures (shadows, lighting,
    // pre-drawn nameplate text) 448. Counting texture copies to find the last pass failed when
    // their number changed between frames (a shadow was squeezed whenever a nameplate redrew).
    const bool final_2d = std::fabs(std::fabs(p2) * 240.f - 1.f) < 0.02f;
    if (nwii_widescreen() && (CurrentIsPerspective() || !final_2d)) s_wide_group.live = false;
    if (nwii_widescreen() && !CurrentIsPerspective() && n && final_2d && std::fabs(p0) > 1e-9f) {
      float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f;  // normalised screen units
      for (size_t i = 0; i < n; ++i) {
        const float x = e[i].x * p0 + p1, y = e[i].y * p2 + p3;
        x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
      }
      narrow = x1 - x0 < 1.8f;  // full-screen 2D (fades, backgrounds) stays full width
      // the screen's own 2D that the game put wholly past its 640-pixel screen (the appraisal's shown
      // gems, parked at the right) stays there, off the picture as on the Wii: narrowed, it came into
      // view. (The HUD moved out to the sides is tagged otherwise.) NWII_NOWIDEPARK=1: narrowed too
      static const bool park = !std::getenv("NWII_NOWIDEPARK");
      if (narrow && park && (s_wide_tag >> 24 & 0x3F) == 0 && (x0 >= 1.f || x1 <= -1.f)) narrow = false;
      if (narrow && x1 - x0 >= 1.5f && y1 - y0 >= 1.5f) s_wide_cover = true;
      if (narrow) {
        const uint32_t kind = s_wide_tag >> 24 & 0x3F;
        const float tag = (float)(int16_t)(s_wide_tag & 0xFFFF) / 8192.f, cx = 0.5f * (x0 + x1);
        if (kind == 1) anchor = tag;
        else if (kind == 2 || kind == 4) {
          // (a wider rule, 0.7, keeps the quick tool ring's icons - the top half, within ~0.3 of the
          // centre - from jumping to the edges while they turn; the field's open screen that tells
          // it on is also up for text boxes, so pieces in the lower half keep the usual 0.3 rule:
          // the NPC tracker's face, bottom left, stays in its ring when a sign or person talks)
          const float t = tag > 0.5f && 0.5f * (y0 + y1) < 0.f ? 0.3f : tag;
          anchor = cx <= -t ? -1.f : cx >= t ? 1.f : 0.f;
        }
        else if (kind == 3) anchor = cmd.interp_mtx.size() >= 13 && std::fabs(cmd.interp_mtx[4]) > 0.5f ? cmd.interp_mtx[4] * p0 + p1 : cx;
        else anchor = 0.f;
        // the map: one picture or consecutive tiles that touch, together nearly the whole screen
        auto &g = s_wide_group;
        const bool touch = g.live && x0 <= g.x1 + 0.02f && g.x0 <= x1 + 0.02f && y0 <= g.y1 + 0.02f && g.y0 <= y1 + 0.02f;
        if (touch) g.x0 = std::min(g.x0, x0), g.x1 = std::max(g.x1, x1), g.y0 = std::min(g.y0, y0), g.y1 = std::max(g.y1, y1);
        else g = {true, x0, y0, x1, y1};
        if (g.x1 - g.x0 >= 1.4f && g.y1 - g.y0 >= 1.8f) s_wide_cover = true;
        anchor = (anchor - p1) / p0;  // back to the draw's own x units
      }
    }
    if (s_sel_on && !s_sel_done[s_sel_on] && !CurrentIsPerspective() && n && final_2d && std::fabs(p0) > 1e-9f) {
      float *sb = s_sel_box[s_sel_on];
      if (!s_sel_any[s_sel_on]) sb[0] = sb[1] = 1e30f, sb[2] = sb[3] = -1e30f;
      s_sel_any[s_sel_on] = true;
      // (the layouts are drawn into viewports of their own: the load screen's Yes/No is a small one on
      // the left - from it to the whole picture, as ApplyViewportScissor)
      auto xf = [](int r) { float f; std::memcpy(&f, &g_state.xf[r], 4); return f; };
      const float wd = xf(0x1A), ht = xf(0x1B), xo = xf(0x1D), yo = xf(0x1E);
      const bool vp = 2.f * wd > 0.5f && -2.f * ht > 0.5f && 2.f * wd <= 2048.f && -2.f * ht <= 2048.f;
      const float vl = xo - wd - 342.f, vt = yo + ht - 342.f, vw = 2.f * wd, vh = -2.f * ht;
      s_sel_scale[s_sel_on][0] = (narrow ? 0.75f : 1.f) * p0 * (vp ? vw / 640.f : 1.f);
      s_sel_scale[s_sel_on][1] = p2 * (vp ? vh / 480.f : 1.f);
      static const bool dlog = std::getenv("NWII_SELDRAWLOG") != nullptr;
      float q[4] = {1e30f, 1e30f, -1e30f, -1e30f};
      for (size_t i = 0; i < n; ++i) {
        float x = (narrow ? anchor + (e[i].x - anchor) * 0.75f : e[i].x) * p0 + p1, y = e[i].y * p2 + p3;
        if (vp) x = (vl + 0.5f * (x + 1.f) * vw) / 320.f - 1.f, y = 1.f - (vt + 0.5f * (1.f - y) * vh) / 240.f;
        q[0] = std::min(q[0], x), q[1] = std::min(q[1], y), q[2] = std::max(q[2], x), q[3] = std::max(q[3], y);
        sb[0] = std::min(sb[0], x), sb[1] = std::min(sb[1], y), sb[2] = std::max(sb[2], x), sb[3] = std::max(sb[3], y);
      }
      if (dlog) printf("[SELDRAW] kind %d n %zu tex %08X x %.3f..%.3f y %.3f..%.3f alpha-ish %u\n", s_sel_on, n, g_state.texStages[0].base_addr,
                       q[0], q[2], q[1], q[3], (unsigned)(g_state.bp[0x42] & 0xFF));
    }
    if (g_wide_dump.load() > 0 && !CurrentIsPerspective() && n && WideDumpFile()) {
      float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f, z0 = 1e30f, z1 = -1e30f;
      for (size_t i = 0; i < n; ++i)
        x0 = std::min(x0, e[i].x), x1 = std::max(x1, e[i].x), y0 = std::min(y0, e[i].y), y1 = std::max(y1, e[i].y),
        z0 = std::min(z0, e[i].z), z1 = std::max(z1, e[i].z);
      const float P0 = g_state.projection[0], P1 = g_state.projection[1], P2 = g_state.projection[2], P3 = g_state.projection[3];
      std::fprintf(WideDumpFile(), "layer=%08X tag=%u/%.3f tex=%08X h=%.0f rect=(%.3f %.3f %.3f %.3f) z=%.2f n=%zu narrow=%d anchor=%.3f mtx_x=%.3f\n",
                   0x8024CA00 + (s_wide_tag >> 16 & 0xFF) * 4, s_wide_tag >> 24 & 0x3F, (float)(int16_t)(s_wide_tag & 0xFFFF) / 8192.f,
                   g_state.texStages[0].base_addr, std::fabs(P2) > 1e-9f ? 2.f / std::fabs(P2) : 0.f,
                   x0 * P0 + P1, y0 * P2 + P3, x1 * P0 + P1, y1 * P2 + P3, z1 - z0, n, (int)narrow,
                   narrow ? anchor * P0 + P1 : 0.f, cmd.interp_mtx.size() >= 13 ? cmd.interp_mtx[4] * P0 + P1 : -9.f);
    }
    // HUD size (settings: ap_widescreen.cpp marks the field HUD's pieces, 0x40 in the kind): each
    // piece is drawn smaller toward its corner - left or right (in the top half the middle for pieces
    // within 0.4 of the centre line: the floor banner, the quick tool ring), top or
    // bottom - where it is finally drawn (after widescreen's narrowing, which is about different
    // places for a widget's pieces: the tracker's ring about the centre, its face about the left
    // edge), so a widget's panel, digits and icons keep together. The vertices are given the
    // places that, narrowed as below, come out where the smaller piece goes.
    if ((s_wide_tag >> 30 & 1) && !CurrentIsPerspective() && n && std::fabs(p0) > 1e-9f && std::fabs(p2) > 1e-9f) {
      const float k = nwii::runtime::settings::HudScale();
      if (k < 0.999f) {
        auto fin = [&](float x) { return narrow ? anchor + (x - anchor) * 0.75f : x; };  // (draw units)
        float cx = 0, cy = 0;
        for (size_t i = 0; i < n; ++i) cx += fin(e[i].x), cy += e[i].y;
        cx = cx / n * p0 + p1, cy = cy / n * p2 + p3;
        // (the middle only in the top half - the floor banner, its last letter ending near 0.37, and
        // the tool ring, its icons within 0.25 - with 0.4 to spare; in the bottom half each piece goes
        // to its side: the stamina bar's left cap is at 0.26 without widescreen)
        // (the HUD's text and sprites are at the edges - the money bottom right, the tracker's face
        // bottom left; what of those layers is in the lower middle is a pop-up's: an item picked
        // up shows its quality, name and picture there, which taken each to its side came apart)
        const uint32_t hud_layer = 0x8024CA00 + (s_wide_tag >> 16 & 0xFF) * 4;
        const bool popup = hud_layer != 0x8024CB10 && cy < 0.f && std::fabs(cx) < 0.35f;
        const float ay = cy > 0.f ? 1.f : -1.f;
        const float ax = ay < 0.f ? (cx < 0.f ? -1.f : 1.f) : cx < -0.4f ? -1.f : cx > 0.4f ? 1.f : 0.f;
        const float axd = (ax - p1) / p0, ayd = (ay - p3) / p2;
        static thread_local std::vector<GPUVertex> hud;
        if (!popup) {
          hud.assign(e, e + n);
          for (auto &v : hud) {
            const float xf = axd + (fin(v.x) - axd) * k;  // where it goes, finally
            v.x = narrow ? anchor + (xf - anchor) / 0.75f : xf;
            v.y = ayd + (v.y - ayd) * k;
          }
          e = hud.data();
          hud_scaled = true;
          prev_v = prev_tc = nullptr;  // (the renderer's own interpolation matched last frame's unscaled)
        }
      }
    }
    auto narrowed = [&](const GPUVertex &, float x) { return anchor + (x - anchor) * 0.75f; };
    // An element narrowed about its own place in the world (a nameplate and its name, a sprite
    // over someone) takes that place along in the in-between picture: its move is not narrowed
    // (narrowed about where it is in the real picture, a plate went 3/8 of the way, not half)
    const uint32_t wide_kind = s_wide_tag >> 24 & 0x3F;
    const bool wide_rigid = narrow && (wide_kind == 1 || wide_kind == 3) && !(s_wide_tag & kWideStill);
    const bool cam_corr = s_cam_corr_on && !s_cam_corr_mid && CurrentIsPerspective();
    // guided: a CPU-skinned draw's in-between positions start from its halfway vertices
    const float *midp = Guided() && cmd.mid_pos.size() == 3 * n ? cmd.mid_pos.data() : nullptr;
    auto LayerPut = [&](const GPUVertex &v, float *m) { BatchPut(v, m); };
    auto put = [&](size_t i) {
      if (cam_corr) {
        const float *c = s_cam_corr;
        GPUVertex v = e[i];
        v.x = c[0] * e[i].x + c[1] * e[i].y + c[2] * e[i].z + c[3];
        v.y = c[4] * e[i].x + c[5] * e[i].y + c[6] * e[i].z + c[7];
        v.z = c[8] * e[i].x + c[9] * e[i].y + c[10] * e[i].z + c[11];
        v.nx = c[0] * e[i].nx + c[1] * e[i].ny + c[2] * e[i].nz;
        v.ny = c[4] * e[i].nx + c[5] * e[i].ny + c[6] * e[i].nz;
        v.nz = c[8] * e[i].nx + c[9] * e[i].ny + c[10] * e[i].nz;
        if (scr.n) scr.Make((int)e[i].mi, &v.x, &v.tc[0][0], 8);
        if (!Interp()) { LayerPut(v, nullptr); return; }  // (renderer interpolation is off with the game's own...
        float m[15] = {v.x, v.y, v.z};                     // ...but for NWII_GUIDECHECK)
        std::memcpy(m + 3, &e[i].tc[0][0], sizeof(float) * 3 * mt);
        LayerPut(v, m);
        return;
      }
      if (narrow) {
        GPUVertex v = e[i];
        v.x = narrowed(e[i], e[i].x);
        if (!Interp()) { LayerPut(v, nullptr); return; }
        float m[15];
        const uint32_t mi = e[i].mi;
        if (prev_v) for (int k = 0; k < 3; ++k) m[k] = 0.5f * ((&prev_v[i].x)[k] + (&e[i].x)[k]);
        else Apply34(mi < 64 && (have >> mi & 1) ? corr[mi] : fallback, midp ? midp + 3 * i : &e[i].x, m);
        m[0] = wide_rigid ? v.x + (m[0] - e[i].x) : narrowed(e[i], m[0]);
        std::memcpy(m + 3, &e[i].tc[0][0], sizeof(float) * 3 * mt);
        LayerPut(v, m);
        return;
      }
      if (!Interp()) { LayerPut(e[i], nullptr); return; }
      float m[15];
      const uint32_t mi = e[i].mi;
      if (prev_v)
        for (int k = 0; k < 3; ++k) m[k] = 0.5f * ((&prev_v[i].x)[k] + (&e[i].x)[k]);
      else
        Apply34(mi < 64 && (have >> mi & 1) ? corr[mi] : fallback, midp ? midp + 3 * i : &e[i].x, m);
      const float *tc = &e[i].tc[0][0];
      std::memcpy(m + 3, tc, sizeof(float) * 3 * mt);
      if (prev_tc)
        for (int t = 0; t < mt; ++t)
          if (cmd.interp_tc_spatial >> t & 1)
            for (int k = 3 * t; k < 3 * t + 3; ++k) m[3 + k] = 0.5f * ((&prev_tc[i].tc[0][0])[k] + tc[k]);
      if (scr.n) scr.Make((int)mi, m, m + 3, mt);  // (the in-between picture's own screen projection)
      // (an in-between position that isn't a number - any cause - is drawn where the real one is: a
      // NaN triangle can cover the whole picture)
      if (!std::isfinite(m[0] + m[1] + m[2])) m[0] = e[i].x, m[1] = e[i].y, m[2] = e[i].z;
      LayerPut(e[i], m);
    };
    if (cmd.prim_type == 0x90 && !narrow && !Interp() && !scr.n) {
      BatchCopy(e, n - n % 3, cam_corr ? s_cam_corr : nullptr);
      return;
    }
    // Quads, strips and fans share vertices between their triangles: each vertex is built once
    // (its in-between place worked out once) and copied into every triangle it is in - built again
    // for each, a strip's vertices were built three times (vertex building was the Steam Deck
    // renderer's largest part). NWII_EMITEACH=1: built for each triangle, as before.
    static const bool each = std::getenv("NWII_EMITEACH") != nullptr;
    if (!each && (cmd.prim_type == 0x80 || cmd.prim_type == 0x98 || cmd.prim_type == 0xA0) && n >= 3) {
      const size_t st = BatchStride();
      static thread_local std::vector<float> built;
      if (built.size() < n * st) built.resize(n * st);
      for (size_t i = 0; i < n; ++i) s_put_to = &built[i * st], put(i);
      s_put_to = nullptr;
      auto copy = [&](size_t i) { std::memcpy(s_batch.grow(st), &built[i * st], st * sizeof(float)); };
      switch (cmd.prim_type) {
      case 0x80:
        for (size_t i = 0; i + 3 < n; i += 4) { copy(i); copy(i + 1); copy(i + 2); copy(i + 2); copy(i + 3); copy(i); }
        break;
      case 0x98:
        for (size_t i = 2; i < n; i++) {
          if (i & 1) { copy(i - 1); copy(i - 2); copy(i); }
          else { copy(i - 2); copy(i - 1); copy(i); }
        }
        break;
      case 0xA0:
        for (size_t i = 2; i < n; i++) { copy(0); copy(i - 1); copy(i); }
        break;
      }
      return;
    }
    switch (cmd.prim_type) {
    case 0x80:
      for (size_t i = 0; i + 3 < n; i += 4) { put(i); put(i + 1); put(i + 2); put(i + 2); put(i + 3); put(i); }
      break;
    case 0x90:
      // whole triangles only, as the fast path above (and the hardware): a list whose count isn't
      // a multiple of 3 (a shopkeeper's body piece of 40) left a vertex over that shifted every
      // later triangle of the batch - shards wherever a draw took this path (widescreen's narrowed 2D)
      for (size_t i = 0; i < n - n % 3; i++) put(i);
      break;
    case 0x98:
      for (size_t i = 2; i < n; i++) {
        if (i & 1) { put(i - 1); put(i - 2); put(i); }
        else { put(i - 2); put(i - 1); put(i); }
      }
      break;
    case 0xA0:
      for (size_t i = 2; i < n; i++) { put(0); put(i - 1); put(i); }
      break;
    }
    return;
  }
  const size_t n = v.size();

  switch (cmd.prim_type) {
  case 0x80:
    for (size_t i = 0; i + 3 < n; i += 4) {
      EmitVertex(v[i]);
      EmitVertex(v[i + 1]);
      EmitVertex(v[i + 2]);
      EmitVertex(v[i + 2]);
      EmitVertex(v[i + 3]);
      EmitVertex(v[i]);
    }
    break;
  case 0x90:
    for (size_t i = 0; i < n - n % 3; i++) EmitVertex(v[i]);  // (whole triangles, as above)
    break;
  case 0x98:
    for (size_t i = 2; i < n; i++) {
      if (i & 1) {
        EmitVertex(v[i - 1]);
        EmitVertex(v[i - 2]);
        EmitVertex(v[i]);
      } else {
        EmitVertex(v[i - 2]);
        EmitVertex(v[i - 1]);
        EmitVertex(v[i]);
      }
    }
    break;
  case 0xA0:
    for (size_t i = 2; i < n; i++) {
      EmitVertex(v[0]);
      EmitVertex(v[i - 1]);
      EmitVertex(v[i]);
    }
    break;
  }
}


// Save the current framebuffer (640x480, top row first) as a binary PPM. NWII_SHOTFULL=1
// saves it at the internal resolution instead (NWII_SCALE x 640x480).
static void SaveFramePPM(const char *path, GLuint src) {
  static const bool full = std::getenv("NWII_SHOTFULL") != nullptr;
  const int S = full ? nwii_display_scale() : 1, W = 640 * S, H = 480 * S;
  std::vector<unsigned char> px((size_t)W * H * 3);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  // what the window shows (the last XFB copy); NWII_SHOTEFB=1 reads the EFB
  static const bool efb_shots = std::getenv("NWII_SHOTEFB") != nullptr;
  GLint prev = 0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev);
  if (src) glBindFramebuffer(GL_READ_FRAMEBUFFER, src);
  else if (g_display_fbo && !efb_shots) glBindFramebuffer(GL_READ_FRAMEBUFFER, g_display_fbo);
  if (full) glReadPixels(0, 0, W, H, GL_RGB, GL_UNSIGNED_BYTE, px.data());
  else nwii_read_efb_pixels(0, 0, 640, 480, GL_RGB, px.data());
  glBindFramebuffer(GL_READ_FRAMEBUFFER, prev);
  if (FILE *f = std::fopen(path, "wb")) {
    std::fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int y = H - 1; y >= 0; --y) std::fwrite(&px[(size_t)y * W * 3], 1, (size_t)W * 3, f);
    std::fclose(f);
  }
}

class RendererGL : public IRenderer {
public:
  RendererGL() = default;
  ~RendererGL() override = default;

  void Initialize(void *window) override { m_window = window; }

  void Render(const std::vector<GXCommand> &commands) override {
    RTimer rt_total(s_rt.total);
    // NWII_RTIME: the GPU's time for each Render call (read back one call later)
    struct GpuTimer {
      GLuint q[2] = {};
      int cur = 0;
      bool pending = false;
      GpuTimer() {
        if (!RTimeOn()) return;
        static GLuint qs[2] = {};
        static int idx = 0;
        static bool have[2] = {};
        if (!qs[0]) glGenQueries(2, qs);
        idx ^= 1;
        if (have[idx]) {
          GLuint64 ns = 0;
          using GetU64 = void (*)(GLuint, GLenum, GLuint64 *);  // (GL 3.3: not in the 3.2 loader)
          static const auto get = (GetU64)SDL_GL_GetProcAddress("glGetQueryObjectui64v");
          if (get) get(qs[idx], GL_QUERY_RESULT, &ns);
          s_rt.gpu += ns / 1e6;
        }
        glBeginQuery(GL_TIME_ELAPSED, qs[idx]);
        have[idx] = true;
        pending = true;
      }
      ~GpuTimer() { if (pending) glEndQuery(GL_TIME_ELAPSED); }
    } gpu_timer;
    nwii::runtime::hle::TextureCache::get().begin_batch();

    {
      // NWII_DUMPAT=<s>[,<s>...]: dump the first frame after each time; the
      // frame's image is saved as dump_<s>.ppm in the working directory.
      static std::vector<double> dump_times = [] {
        std::vector<double> v;
        if (const char *e = std::getenv("NWII_DUMPAT"))
          for (const char *q = e; *q;) {
            v.push_back(std::atof(q));
            while (*q && *q != ',') q++;
            if (*q) q++;
          }
        return v;
      }();
      static size_t next_dump = 0;
      // NWII_DUMPFOR=<s>: keep dumping every batch for that long after each time (a whole
      // frame is several batches)
      static const double dump_for = std::getenv("NWII_DUMPFOR") ? std::atof(std::getenv("NWII_DUMPFOR")) : 0.0;
      static double dump_until = -1.0;
      g_dump_frame = Elapsed() < dump_until;
      // F8 (core/main.cpp) does the same at any moment, labelled with the time
      if (g_dump_key.exchange(false)) {
        dump_until = Elapsed() + (dump_for > 0 ? dump_for : 0.07);
        g_dump_frame = true;
        g_dump_label = Elapsed();
        printf("[DUMP] ---- frame at %.0fs (F8) ----\n", g_dump_label);
        std::fflush(stdout);
      } else
      if (next_dump < dump_times.size() && Elapsed() > dump_times[next_dump]) {
        dump_until = Elapsed() + dump_for;
        g_dump_frame = true;
        g_dump_label = dump_times[next_dump++];
        printf("[DUMP] ---- frame at %.0fs ----\n", g_dump_label);
      }
    }
    MeshInit();
    MsaaBegin();  // (anti-aliasing: drawing goes to the multisampled EFB)
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, 640 * nwii_efb_scale(), 480 * nwii_efb_scale());
    glDepthRange(0.0, 1.0);
    glDepthMask(GL_TRUE);
    // Batches no longer line up with frames (depth is cleared by the game's
    // copy-with-clear), so only the old frame-batching mode clears it here.
    static const bool frame_batch = std::getenv("NWII_FRAMEBATCH") != nullptr;
    static bool first = true;
    if (frame_batch || first) EfbDirty(), glClear(GL_DEPTH_BUFFER_BIT);
    first = false;
    s_compiles_this_frame = 0;
    ++s_batches_since_xfb;
    static const bool blk = std::getenv("NWII_BLACKLOG") != nullptr || std::getenv("NWII_FRAMELOG") != nullptr;
    if (blk) s_blk_events += "| "; // reset the per-frame shader compile budget
    // Old frame-batching mode only: there a batch ended at the XFB copy, so a
    // clear still pending belonged to the previous frame. Batches are now
    // parsed whole before drawing, so a pending flag can come from a copy later
    // in this same batch - clearing here erased the first part of frames that
    // span two batches (black flashes). Copies clear at copy time instead.
    if (g_state.pe_clear_pending && frame_batch) {
      g_state.pe_clear_pending = false;
      unsigned char cc[4];
      ::GX_GetClearColor(cc);
      glClearColor(cc[0] / 255.f, cc[1] / 255.f, cc[2] / 255.f,
                   EfbHasAlpha() ? cc[3] / 255.f : 1.f);
      glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
      glDepthMask(GL_TRUE);
              EfbDirty(), glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }

    GlsForget();
    const GXCommand *prev_cmd = nullptr;
    std::optional<RTimer> rt_loop(std::in_place, s_rt.loop);
    for (const auto &cmd : commands) {
      // NWII_ZLOG=<reads>[,<pictures>]: once the controller has been read that many times (a replayed
      // route's moment), each draw and texture copy of the next pictures (2 unless given: an
      // in-between and a real one): 2D/3D, z mode, blend, whether the camera correction applies, and
      // per TEV stage the texture and how its coordinates are made (diagnosis)
      if (cmd.type == GXCommandType::DrawPrimitive || (cmd.type == GXCommandType::BPRegister && cmd.reg == 0x52)) {
        static unsigned long long zat = ~0ull;
        static int zpics = 2;
        static const bool zinit = [] {
          if (const char *e = std::getenv("NWII_ZLOG")) {
            zat = std::strtoull(e, nullptr, 10);
            if (const char *c = std::strchr(e, ',')) zpics = std::atoi(c + 1);
          }
          return true;
        }();
        (void)zinit;
        static int zstate = 0, zpic = 0, zdraw = 0;
        if (zstate == 0 && nwii_input_reads() >= zat) zstate = 1;
        if (zstate == 1) {
          if (cmd.type == GXCommandType::BPRegister) {
            if (!(cmd.val & 0x4000)) std::printf("[ZLOG] p%d copy dest %08X %ux%u\n", zpic, g_state.efbCopyDest, g_state.efbW, g_state.efbH);
            if (cmd.val & 0x4000) {
              std::printf("[ZLOG] picture %d done\n", zpic);
              if (++zpic >= zpics) zstate = 2;
              zdraw = 0;
            }
          } else {
            std::printf("[ZLOG] p%d d%d %s zmode %02X corr %d mid %d tex %08X\n", zpic, zdraw++, CurrentIsPerspective() ? "3D" : "2D",
                        g_state.bp[0x40] & 0xFF, (int)s_cam_corr_on, (int)s_cam_corr_mid, g_state.texStages[0].base_addr);
            std::printf("[ZLOG]    blend %06X dstalpha %06X\n", g_state.bp[0x41], g_state.bp[0x42]);
            for (int st = 0; st < g_state.numTevStages && st < 16; ++st) {
              const int map = g_state.tevStages[st].texMap, tc = g_state.tevStages[st].texCoord;
              if (map == 0xFF || map > 7) continue;
              std::printf("[ZLOG]    stage %d map %d tex %08X coord %d texgen %08X post %08X\n", st, map, g_state.texStages[map].base_addr, tc,
                          tc < 8 ? g_state.xf[0x40 + tc] : 0u, tc < 8 ? g_state.xf[0x50 + tc] : 0u);
            }
          }
        }
      }
      // NWII_DRAWLOG=<s>: each draw's kind for one picture at s seconds (camera out): which
      // projection, texture, z mode, matrices (debugging the free camera)
      if (cmd.type == GXCommandType::DrawPrimitive || (cmd.type == GXCommandType::BPRegister && cmd.reg == 0x52)) {
        static const double at = std::getenv("NWII_DRAWLOG") ? std::atof(std::getenv("NWII_DRAWLOG")) : -1;
        static int state = 0;  // 0 waiting, 1 logging this picture, 2 done
        if (at >= 0 && state == 0 && Elapsed() >= at && CameraOut()) state = 1;
        if (state == 1) {
          if (cmd.type == GXCommandType::BPRegister) {
            std::printf("[DRAWLOG] copy%s dest %08X %ux%u\n", (cmd.val & 0x4000) ? " XFB" : "", g_state.efbCopyDest, g_state.efbW, g_state.efbH);
            if (cmd.val & 0x4000) state = 2;
          } else {
            std::printf("[DRAWLOG] draw %s p2 %.4f tex %08X fmt %u zmode %06X ntex %u texgen0 %08X verts %zu\n",
                        CurrentIsPerspective() ? "3D" : "2D", g_state.projection[2], g_state.texStages[0].base_addr,
                        g_state.texStages[0].format, g_state.bp[0x40], (unsigned)(g_state.xf[0x3F] & 0xF), g_state.xf[0x40], cmd.vertices.size());
          }
        }
      }
      // the camera's view: kept at the first draw of the screen's own 2D in each picture
      // (PhotoKeepView) - after the 3D and the game's full-screen 2D over it (its lighting, drawn
      // 448 lines tall like 2D into textures), before the viewfinder
      if (cmd.type == GXCommandType::DrawPrimitive) {
        static bool last_screen_2d = false;
        const bool screen_2d = !CurrentIsPerspective() && std::fabs(std::fabs(g_state.projection[2]) * 240.f - 1.f) < 0.02f;
        if (screen_2d && !last_screen_2d && CameraOut()) {
          if (s_batch_open) { FlushBatch(); s_batch_open = false; }
          PhotoKeepView();
          GlsForget();  // (framebuffer bindings changed behind the state cache)
        }
        last_screen_2d = screen_2d;
        if (screen_2d && g_viewfinder_hidden.load() && CameraOut()) continue;  // (the viewfinder hidden: not drawn)
      }
      // texture copies and clears (BP 0x52) set GL state directly
      if (prev_cmd && prev_cmd->type == GXCommandType::BPRegister && prev_cmd->reg == 0x52) GlsForget();
      prev_cmd = &cmd;

      if (cmd.type != GXCommandType::DrawPrimitive && s_batch_open) {
        if (EndsBatch(cmd)) {
          FlushBatch();
          s_batch_open = false;
        } else {
          s_batch_cmds = true;
        }
      } else if (cmd.type == GXCommandType::DrawPrimitive && s_batch_open && s_batch_cmds) {
        s_batch_cmds = false;
        if (!BatchKeySame()) {
          FlushBatch();
          s_batch_open = false;
        }
      }
      std::optional<RTimer> rt_xf;
      if (cmd.type == GXCommandType::XFRegister) rt_xf.emplace(s_rt.xf);
      if (cmd.type == GXCommandType::XFRegister) {
        int addr = cmd.reg;
        if (g_dump_frame && addr >= 0x1000) {
          printf("[DUMP] XF %04X n=%zu:", addr, cmd.payload.size());
          for (size_t i = 0; i < cmd.payload.size() && i < 8; i++) {
            uint32_t u; std::memcpy(&u, &cmd.payload[i], 4); printf(" %08X", u);
          }
          printf("\n");
        }
        bool touched_proj = false;
        for (size_t i = 0; i < cmd.payload.size(); ++i) {
          int current_addr = addr + (int)i;
          if (current_addr >= 0x1000 && current_addr < 0x1000 + 256) {
            std::memcpy(&g_state.xf[current_addr - 0x1000], &cmd.payload[i], 4);
          }
          if (current_addr >= 0x0000 && current_addr <= 0x00FF) {
            g_state.posMatrices[current_addr] = cmd.payload[i];
          } else if (current_addr >= 0x0500 && current_addr <= 0x05FF) {
            g_state.postMatrices[current_addr - 0x0500] = cmd.payload[i];
          } else if (current_addr >= 0x0400 && current_addr <= 0x045F) {
            g_state.normalMatrices[current_addr - 0x0400] = cmd.payload[i];
          } else if (current_addr >= 0x0600 && current_addr <= 0x067F) {
            int li = (current_addr - 0x0600) / 16;
            g_state.lights[li][(current_addr - 0x0600) % 16] = cmd.payload[i];
          } else if (current_addr >= 0x1020 && current_addr <= 0x1026) {
            g_state.projection[current_addr - 0x1020] = cmd.payload[i];
            if (current_addr == 0x1026) {
              std::memcpy(&g_state.projType, &cmd.payload[i], 4);
            }
            touched_proj = true;
          }
        }
        if (touched_proj) {
          g_state.projSet = true;
          if (!s_batch_open) ApplyProjection(s_active_shader.uProjMtx);  // (else at the next run's setup)
        }
      } else if (cmd.type == GXCommandType::CPRegister && cmd.reg == kSelectReg) {
        // (an arrow is kept as soon as it is done: another layout's tag usually comes next)
        if (s_sel_on == 4 && s_sel_any[4] && s_arr_n < 8) std::memcpy(s_arr[s_arr_n++], s_sel_box[4], sizeof s_arr[0]);
        if (s_sel_on == 4) s_sel_any[4] = false;
        if (s_sel_on && s_sel_any[s_sel_on]) s_sel_done[s_sel_on] = true;  // (only the first in a picture)
        s_sel_on = cmd.val <= 5 ? (int)cmd.val : 0;
        if (s_sel_on == 3 && s_sel_any[3] && s_win_n < 4) std::memcpy(s_win[s_win_n++], s_sel_box[3], sizeof s_win[0]);
        if (s_sel_on == 3 || cmd.val == 3) s_sel_done[3] = false, s_sel_any[3] = false;  // (windows: each one kept)
        if (s_sel_on == 4) s_sel_done[4] = false, s_sel_any[4] = false;  // (arrows: each one kept)
      } else if (cmd.type == GXCommandType::CPRegister && cmd.reg == kLayerOnlyReg) {
        s_layer_only = cmd.val <= 2 ? (int)cmd.val : 0;
      } else if (cmd.type == GXCommandType::CPRegister && cmd.reg == kWideTagReg) {
        s_wide_tag = cmd.val;
      } else if (cmd.type == GXCommandType::CPRegister && cmd.reg == kStampReg) {
        s_stamp_next = cmd.val;
      } else if (cmd.type == GXCommandType::CPRegister && cmd.reg == kCamCorrReg) {
        s_cam_corr_on = false, s_cam_corr_n = cmd.val ? 0 : -1, s_cam_corr_mid = cmd.val == 2;
      } else if (cmd.type == GXCommandType::CPRegister && cmd.reg == kCamCorrDataReg) {
        if (s_cam_corr_n >= 0 && s_cam_corr_n < 12) {
          std::memcpy(&s_cam_corr[s_cam_corr_n++], &cmd.val, 4);
          s_cam_corr_on = s_cam_corr_n == 12;
        }
      } else if (cmd.type == GXCommandType::BPRegister) {
        RTimer rt_bp(s_rt.bp);
        std::optional<RTimer> rt_copy;
        if (cmd.reg == 0x52) rt_copy.emplace(s_rt.copy), ++s_rt.copies;
        ApplyBPRegister((uint8_t)cmd.reg, cmd.val);
        // NWII_BPWATCH=f4,f5,..: log changes to these BP registers (first 200)
        static const char *s_bpwatch = std::getenv("NWII_BPWATCH");
        if (const char *bw = s_bpwatch) {
          static bool watch[256] = {};
          static uint32_t last[256];
          static int logged = 0;
          static bool init = [&] {
            for (const char *q = bw; *q;) {
              char *e;
              const unsigned long r = std::strtoul(q, &e, 16);
              if (e == q) break;
              if (r < 256) watch[r] = true, last[r] = 0xFFFFFFFF;
              q = *e ? e + 1 : e;
            }
            return true;
          }();
          (void)init;
          if (watch[cmd.reg & 0xFF] && last[cmd.reg & 0xFF] != cmd.val && logged++ < 200) {
            printf("[BPWATCH] t=%.2f bp%02X=%06X\n", Elapsed(), (unsigned)cmd.reg, cmd.val);
            last[cmd.reg & 0xFF] = cmd.val;
          }
        }
        if (cmd.reg == 0x40 && !s_batch_open) {
          ApplyZMode();
        }
        // EFB copy WITHOUT bit14 = copy to a texture in guest RAM. Grab the
        // just-rendered pixels into a GL texture keyed by the destination
        // address; texture lookups on that address sample it directly
        // (render-to-texture: title backgrounds, portraits, effects).
        if (cmd.reg == 0x52 && g_dump_frame)
          printf("[DUMP] EFBCOPY val=%06X dest=%08X src=%u,%u size=%ux%u clear=%d xfb=%d pe43=%06X\n",
                 cmd.val, g_state.efbCopyDest, g_state.efbSrcX, g_state.efbSrcY,
                 g_state.efbW, g_state.efbH, (cmd.val >> 11) & 1, (cmd.val >> 14) & 1,
                 g_state.bp[0x43]);
        if (cmd.reg == 0x52 && (NWII_ENV_FLAG("NWII_BLACKLOG") || NWII_ENV_FLAG("NWII_FRAMELOG"))) {
          char b[96];
          std::snprintf(b, sizeof b, "copy%s%s(%08X %ux%u f%u pe%u d=%u) ", (cmd.val & 0x4000) ? "XFB" : "",
                        (cmd.val & 0x800) ? "+clr" : "", g_state.efbCopyDest, g_state.efbW, g_state.efbH,
                        (cmd.val >> 3) & 0xF, g_state.bp[0x43] & 7, s_draws_since_xfb);
          s_blk_events += b;
        }
        if (cmd.reg == 0x52 && (cmd.val & 0x4000) && g_state.efbW > 0 &&
            g_state.efbH > 0) {
          CaptureXfbCopy();
          RTimePicture();
          if (cmd.val & 0x800) {
            unsigned char cc[4];
            ::GX_GetClearColor(cc);
            glClearColor(cc[0] / 255.f, cc[1] / 255.f, cc[2] / 255.f,
                         EfbHasAlpha() ? cc[3] / 255.f : 1.f);
            glDepthMask(GL_TRUE);
            EfbDirty(), glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            g_state.pe_clear_pending = false;
          }
        }
        if (cmd.reg == 0x52 && !(cmd.val & 0x4000) && std::getenv("NWII_COPYLOG")) {  // (each new kind of texture copy)
          static std::vector<uint64_t> seen;
          const uint64_t key = ((uint64_t)g_state.efbCopyDest << 32) ^ ((uint64_t)g_state.efbW << 20) ^ (g_state.efbH << 8) ^ ((cmd.val >> 3) & 0xF);
          if (std::find(seen.begin(), seen.end(), key) == seen.end() && seen.size() < 4096) {
            seen.push_back(key);
            std::printf("[COPY] %.2f s dest %08X src %u,%u %ux%u fmt %u half %u clear %u\n", SDL_GetTicks() / 1000.0, g_state.efbCopyDest,
                        g_state.efbSrcX, g_state.efbSrcY, g_state.efbW, g_state.efbH, (cmd.val >> 3) & 0xF, (cmd.val >> 9) & 1, (cmd.val >> 11) & 1);
          }
        }
        if (cmd.reg == 0x52 && !(cmd.val & 0x4000)) {
          ++s_wide_pass;  // (widescreen: 2D drawn so far went into a texture)
          uint32_t dest = g_state.efbCopyDest;
          uint32_t w = g_state.efbW, h = g_state.efbH;
          if (dest && w > 0 && h > 0 && w <= 1024 && h <= 1024) {
            GLuint tex =
                nwii::runtime::hle::TextureCache::get().efb_gl_object(dest);
            if (!tex)
              glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            static const bool old_copy = std::getenv("NWII_OLDCOPY") != nullptr;
            GLuint mid_twin = 0;
            if (old_copy) {
              const GLint S = nwii_efb_scale();
              glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, g_state.efbSrcX * S,
                               g_state.efbSrcY * S, w * S, h * S, 0);
            } else {
              // GX copies from a top-left origin into a texture whose first row
              // is the top; GL's framebuffer starts at the bottom. Blit the
              // source rectangle flipped so the texture is top-row-first like
              // every texture decoded from RAM. Half-scale copies (bit 9) halve
              // the destination. At a higher internal resolution the copy keeps
              // it: the texture is S times the size the game asked for.
              const GLint S = nwii_efb_scale();
              const bool half = (cmd.val >> 9) & 1;
              const GLsizei dw = (half ? std::max<uint32_t>(1, w / 2) : w) * S;
              const GLsizei dh = (half ? std::max<uint32_t>(1, h / 2) : h) * S;
              glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, dw, dh, 0, GL_RGBA,
                           GL_UNSIGNED_BYTE, nullptr);
              static GLuint copy_fbo = 0;
              if (!copy_fbo) glGenFramebuffers(1, &copy_fbo);
              GLint efb = 0;
              glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &efb);
              glBindFramebuffer(GL_DRAW_FRAMEBUFFER, copy_fbo);
              glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                     GL_TEXTURE_2D, tex, 0);
              const GLint sx = g_state.efbSrcX, sy_top = 480 - (GLint)g_state.efbSrcY;
              // (anti-aliasing: only the copied part resolved - for each read below)
              auto want = [&](int layer, bool depth) {  // (2 more: half-size copies filter)
                MsaaWant(sx * S - 2, (sy_top - (GLint)h) * S - 2, (sx + (GLint)w) * S + 2, sy_top * S + 2, layer, depth);
              };
              want(0, (g_state.bp[0x43] & 7) == 3);  // (a depth copy reads the depth)
              glBindFramebuffer(GL_READ_FRAMEBUFFER, EfbRead(efb));
              glDisable(GL_SCISSOR_TEST);
              glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
              if ((g_state.bp[0x43] & 7) == 3) {
                const uint32_t f4 = (cmd.val >> 3) & 0xF;
                glBindFramebuffer(GL_FRAMEBUFFER, efb);
                want(0, true);
                DrawDepthCopy(tex, dw, dh, sx, sy_top, (GLint)w, (GLint)h, (f4 >> 1) | ((f4 & 1) << 3));
              } else {
                glBlitFramebuffer(sx * S, sy_top * S, (sx + (GLint)w) * S, (sy_top - (GLint)h) * S, 0, 0, dw, dh,
                                  GL_COLOR_BUFFER_BIT, half ? GL_LINEAR : GL_NEAREST);
                const uint32_t f4 = (cmd.val >> 3) & 0xF;
                if (w == 320 && h == 224 && !half && ((f4 >> 1) | ((f4 & 1) << 3)) == 6) PhotoCopy(dest, w, h, dw, dh, copy_fbo);
              }
              static const bool notwin = IpTest("notwin");
              if (Interp() && !notwin) {
                // the same copy of the in-between layer (made before the twin is marked valid
                // again below, after nwii_forget_tex_mode)
                mid_twin = MakeTwin(tex);
                glBindTexture(GL_TEXTURE_2D, mid_twin);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, dw, dh, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                if ((g_state.bp[0x43] & 7) == 3) {
                  const uint32_t f4 = (cmd.val >> 3) & 0xF;
                  glBindFramebuffer(GL_FRAMEBUFFER, efb);
                  want(1, true);
                  DrawDepthCopy(mid_twin, dw, dh, sx, sy_top, (GLint)w, (GLint)h, (f4 >> 1) | ((f4 & 1) << 3), 1);
                } else {
                  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, copy_fbo);
                  glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, mid_twin, 0);
                  want(1, false);
                  glBindFramebuffer(GL_READ_FRAMEBUFFER, Layer1Fbo());
                  glBlitFramebuffer(sx * S, sy_top * S, (sx + (GLint)w) * S, (sy_top - (GLint)h) * S, 0, 0, dw, dh,
                                    GL_COLOR_BUFFER_BIT, half ? GL_LINEAR : GL_NEAREST);
                }
              }
              glBindFramebuffer(GL_FRAMEBUFFER, efb);
              glBindTexture(GL_TEXTURE_2D, tex);
            }
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            nwii_forget_tex_mode(tex);
            if (mid_twin) {
              MakeTwin(tex);  // valid again (forgotten just above)
              nwii_forget_tex_mode(mid_twin);
            }
            {
              // copy format: bits 3-6 hold it with the low bit moved to the top
              const uint32_t f4 = (cmd.val >> 3) & 0xF;
              const uint32_t fmt = (f4 >> 1) | ((f4 & 1) << 3);
              GLint sw[4] = {GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA};
              auto all = [&](GLint c) { sw[0] = sw[1] = sw[2] = sw[3] = c; };
              switch (fmt) {
              case 0: case 1: case 8: all(GL_RED); break;            // R4, R8: intensity
              case 2: case 3: sw[0] = sw[1] = sw[2] = GL_RED; break; // RA4, RA8
              case 4: sw[3] = GL_ONE; break;                         // RGB565
              case 7: all(GL_ALPHA); break;                          // A8
              case 9: all(GL_GREEN); break;                          // G8
              case 10: all(GL_BLUE); break;                          // B8
              case 11: sw[0] = sw[1] = sw[2] = GL_GREEN; sw[3] = GL_RED; break;  // RG8
              case 12: sw[0] = sw[1] = sw[2] = GL_BLUE; sw[3] = GL_GREEN; break; // GB8
              default: break;                                        // RGB5A3, RGBA8
              }
              if (!EfbHasAlpha())
                for (auto &c : sw) if (c == GL_ALPHA) c = GL_ONE;
              if ((g_state.bp[0x43] & 7) == 3) {  // depth copy: DrawDepthCopy wrote final values
                sw[0] = GL_RED; sw[1] = GL_GREEN; sw[2] = GL_BLUE; sw[3] = GL_ALPHA;
              }
              glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, sw);
              if (mid_twin) {
                glBindTexture(GL_TEXTURE_2D, mid_twin);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, sw);
                glBindTexture(GL_TEXTURE_2D, tex);
              }
            }
            {
              // bytes the copy would occupy in RAM, for the stale-copy check
              const bool half = (cmd.val >> 9) & 1;
              const uint32_t f4 = (cmd.val >> 3) & 0xF;
              const uint32_t fmt = (f4 >> 1) | ((f4 & 1) << 3);
              const uint32_t px = (half ? w / 2 : w) * (half ? h / 2 : h);
              const uint32_t bytes = fmt == 0 ? px / 2 : fmt == 6 ? px * 4
                                   : (fmt >= 3 && fmt <= 5) || fmt == 11 || fmt == 12 ? px * 2 : px;
              nwii::runtime::hle::TextureCache::get().register_efb_texture(dest, tex,
                                                                           std::max(bytes, 32u));
            }
            if (cmd.val & 0x800) {
              glDisable(GL_SCISSOR_TEST);
              unsigned char cc[4];
              ::GX_GetClearColor(cc);
              glClearColor(cc[0] / 255.f, cc[1] / 255.f, cc[2] / 255.f,
                           EfbHasAlpha() ? cc[3] / 255.f : 1.f);
              glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
              glDepthMask(GL_TRUE);
              EfbDirty(), glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
              g_state.pe_clear_pending = false;
            }
          }
        }
        if (cmd.reg == 0x52 && (cmd.val & 0x800) && g_state.pe_clear_pending) {
          // a copy-with-clear neither copy path handled (e.g. zero size)
          glDisable(GL_SCISSOR_TEST);
          unsigned char cc[4];
          ::GX_GetClearColor(cc);
          glClearColor(cc[0] / 255.f, cc[1] / 255.f, cc[2] / 255.f,
                       EfbHasAlpha() ? cc[3] / 255.f : 1.f);
          glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
          glDepthMask(GL_TRUE);
          EfbDirty(), glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
          g_state.pe_clear_pending = false;
        }
      } else if (cmd.type == GXCommandType::DrawPrimitive) {

        if (s_batch_open && s_batch_eyes >= 0 && Mirrored(cmd, s_batch_eyes) != s_batch_right) {
          FlushBatch();
          s_batch_open = false;
        }
        if (!s_batch_open && g_ctx_ptr) {
          RTimer rt_tex(s_rt.tex);
          s_batch_eyes = -1, s_batch_right = false;
          // Look every texture up before binding any: creating a texture on a
          // cache miss binds it to the active unit, which is the previous
          // stage's, so fetching inside the bind loop replaced that stage's
          // texture. New textures then showed up on the wrong stage for their
          // first frame (one-frame flashes), and movie frames - new every
          // frame - always sampled the V plane in place of U (green/magenta).
          GLuint texs[8] = {};
          for (int i = 0; i < 8; ++i) {
            const auto &stage = g_state.texStages[i];
            if (stage.base_addr != 0 && stage.width > 0 && stage.height > 0) {
              bool eye = false;
              texs[i] = nwii::runtime::hle::TextureCache::get().get_texture(*g_ctx_ptr, stage, false, &eye);
              if (const int coord = eye ? CoordOfMap(i) : -1; coord >= 0) {
                s_batch_eyes = coord;
                if ((s_batch_right = Mirrored(cmd, coord)))
                  texs[i] = nwii::runtime::hle::TextureCache::get().get_texture(*g_ctx_ptr, stage, true);
              }
            }
          }
          if (g_ftex_on)
            for (int i = 0; i < 8; ++i) {
              const auto &st = g_state.texStages[i];
              if (!st.base_addr) continue;
              char e[96];
              std::snprintf(e, sizeof e, "u%d:%08X %ux%u f%u gl%u", i, st.base_addr, st.width, st.height,
                            st.format, texs[i]);
              g_ftex_cur.insert(e);
            }
          if (g_ftex_on) {
            // texture matrices (XF matrix rows 30-59) and dual-texture post matrices
            uint32_t tm = 2166136261u, pm = 2166136261u;
            for (int k = 120; k < 240; k++) { uint32_t u; std::memcpy(&u, &g_state.posMatrices[k], 4); tm = (tm ^ u) * 16777619u; }
            for (int k = 0; k < 256; k++) { uint32_t u; std::memcpy(&u, &g_state.postMatrices[k], 4); pm = (pm ^ u) * 16777619u; }
            char e[64];
            std::snprintf(e, sizeof e, "mtx tex%08X post%08X", tm, pm);
            g_ftex_cur.insert(e);
          }
          NoteTexWrap(texs);
          for (int i = 0; i < 8; ++i) {
            if (!texs[i]) continue;
            GlsBindTex(i, texs[i]);
            ApplyTexMode(i, texs[i], i);
            if (Interp()) {  // unit 8 + i: what the in-between frame samples
              const GLuint twin = TwinOf(texs[i]);
              GlsBindTex(8 + i, twin);
              if (twin != texs[i]) ApplyTexMode(i, twin, 8 + i);
            }
          }
        }
        DrawPrimitive(cmd);
        ++s_draws_since_xfb;
        // NWII_SNAPAFTER=<shader hash>: once, after a draw with that shader,
        // save the EFB as snap_<hash>.ppm (to see one pass of a multi-pass frame)
        static const uint64_t snap_hash = [] {
          const char *e = std::getenv("NWII_SNAPAFTER");
          return e ? std::strtoull(e, nullptr, 16) : 0ull;
        }();
        static bool snapped = false;
        if (snap_hash && !snapped && Elapsed() > 45 &&
            g_state.GetShaderHash(kHashPrim) == snap_hash) {
          snapped = true;
          if (s_batch_open) { FlushBatch(); s_batch_open = false; }
          std::vector<unsigned char> px(640 * 480 * 3);
          glPixelStorei(GL_PACK_ALIGNMENT, 1);
          nwii_read_efb_pixels(0, 0, 640, 480, GL_RGB, px.data());
          char name[64];
          std::snprintf(name, sizeof name, "snap_%llx.ppm", (unsigned long long)snap_hash);
          if (FILE *f = std::fopen(name, "wb")) {
            std::fprintf(f, "P6\n640 480\n255\n");
            for (int y = 479; y >= 0; --y) std::fwrite(&px[(size_t)y * 640 * 3], 1, 640 * 3, f);
            std::fclose(f);
          }
        }
      }
    }
    rt_loop.reset();
    if (s_batch_open) {
      FlushBatch();
      s_batch_open = false;
    }
    // the frame is blitted to the window next; scissor would clip the blit
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glViewport(0, 0, 640 * nwii_efb_scale(), 480 * nwii_efb_scale());
    glDepthRange(0.0, 1.0);
    // NWII_SHOTEVERY=<s>: save the frame every s seconds as shot_<seconds>.ppm (to the ms under 0.1)
    static const double shot_every = [] {
      const char *e = std::getenv("NWII_SHOTEVERY");
      return e ? std::atof(e) : 0.0;
    }();
    // NWII_SHOTFROM=<s>: start those shots at s seconds instead of at boot
    static double next_shot = [] {
      const char *e = std::getenv("NWII_SHOTFROM");
      return e ? std::atof(e) : 0.0;
    }();
    {
      const std::string shot = nwii_perf_take_shot();  // an F9 capture just started
      if (!shot.empty()) SaveFramePPM(shot.c_str(), 0);
    }
    if (g_dump_frame) {
      char name[64];
      std::snprintf(name, sizeof name, "dump_%.0f.ppm", g_dump_label);
      SaveFramePPM(name, 0);
    }
    // NWII_SHOTREADS=<n>[,<n>...]: save the first frame shown once the game has read the controller
    // n times, as shot_r<n>.ppm. With a replayed route (which is timed by those reads) the same
    // moment of the route every run, however long loading took: for comparing runs (tests/regress.sh)
    static std::vector<unsigned long long> shot_reads = [] {
      std::vector<unsigned long long> v;
      if (const char *e = std::getenv("NWII_SHOTREADS"))
        for (const char *p = e; *p;) {
          char *end;
          v.push_back(std::strtoull(p, &end, 10));
          p = *end ? end + 1 : end;
        }
      std::sort(v.begin(), v.end());
      return v;
    }();
    static size_t shot_read_i = 0;
    // NWII_SHOTBURST=<k>: also the k - 1 frames shown after each, as shot_r<n>_<i>.ppm (the game's
    // own in-between pictures and its real ones in turn)
    static const int burst = [] { const char *e = std::getenv("NWII_SHOTBURST"); return e ? std::atoi(e) : 0; }();
    static int burst_i = 0;
    static unsigned long long burst_of = 0;
    static uint64_t burst_copy = 0;
    if (burst_i > 0 && burst_i < burst) {
      if (s_xfb_copies == burst_copy) return;  // (a picture can take several calls)
      burst_copy = s_xfb_copies;
      char name[64];
      std::snprintf(name, sizeof name, "shot_r%llu_%d.ppm", burst_of, burst_i++);
      SaveFramePPM(name, 0);
    } else if (shot_read_i < shot_reads.size() && nwii_input_reads() >= shot_reads[shot_read_i]) {
      char name[64];
      std::snprintf(name, sizeof name, "shot_r%llu.ppm", shot_reads[shot_read_i]);
      burst_of = shot_reads[shot_read_i], burst_i = 1, burst_copy = s_xfb_copies;
      SaveFramePPM(name, 0);
      while (shot_read_i < shot_reads.size() && nwii_input_reads() >= shot_reads[shot_read_i]) ++shot_read_i;
    }
    if (shot_every > 0 && Elapsed() >= next_shot) {
      char name[64];
      std::snprintf(name, sizeof name, shot_every < 0.1 ? "shot_%07.3f.ppm" : "shot_%05.1f.ppm", Elapsed());
      SaveFramePPM(name, 0);
      next_shot = Elapsed() + shot_every;
    }
  }

  void Present() override {}

private:
  void *m_window = nullptr;
};

std::unique_ptr<IRenderer> CreateRendererGL() {
  return std::make_unique<RendererGL>();
}

} // namespace nwii::runtime::gx

uint64_t nwii_stat_hash0() { return nwii::runtime::gx::g_stat_hash0; }
uint64_t nwii_stat_shaders() { return nwii::runtime::gx::g_stat_shaders; }

namespace nwii::runtime::gx {}

// For the window presenter: the FBO holding the last XFB copy (0 if none yet).
GLuint nwii_display_fbo(unsigned *w, unsigned *h) {
  *w = nwii::runtime::gx::g_display_w;
  *h = nwii::runtime::gx::g_display_h;
  return nwii::runtime::gx::g_display_fbo;
}

// For the mouse in the game's menus (hle/ap_menumouse.cpp): where a menu highlight (kind 1: the
// menus' layer, 2: the pop-ups') was drawn in the last picture (x0, y0, x1, y1: normalised screen,
// y up); false when it had none
bool nwii_select_box(int kind, float *box) {
  namespace gx = nwii::runtime::gx;
  if (kind < 1 || kind > 5) return false;
  std::lock_guard<std::mutex> l(gx::s_sel_mtx);
  std::memcpy(box, gx::g_sel_box[kind], sizeof gx::g_sel_box[kind]);
  return gx::g_sel_valid[kind];
}

// ...and its scale (screen units per layout unit, x and y)
void nwii_select_scale(int kind, float *sx, float *sy) {
  namespace gx = nwii::runtime::gx;
  std::lock_guard<std::mutex> l(gx::s_sel_mtx);
  *sx = kind >= 1 && kind <= 5 ? gx::g_sel_scale[kind][0] : 0.f, *sy = kind >= 1 && kind <= 5 ? gx::g_sel_scale[kind][1] : 0.f;
}

// ...and the lines of the picture the window shows (the game copies out 640 x 448: the window
// stretches those lines to its height)
unsigned nwii_picture_lines() {
  const unsigned h = nwii::runtime::gx::g_display_h;
  return h >= 200 && h <= 480 ? h : 480;
}

// ...and the choice windows drawn in it (up to 4), x0, y0, x1, y1 each; how many
int nwii_choice_windows(float (*boxes)[4]) {
  namespace gx = nwii::runtime::gx;
  std::lock_guard<std::mutex> l(gx::s_sel_mtx);
  std::memcpy(boxes, gx::g_win, sizeof gx::g_win);
  return gx::g_win_n;
}

// ...and the lists' scroll arrows drawn in it (up to 8), x0, y0, x1, y1 each; how many
int nwii_scroll_arrows(float (*boxes)[4]) {
  namespace gx = nwii::runtime::gx;
  std::lock_guard<std::mutex> l(gx::s_sel_mtx);
  std::memcpy(boxes, gx::g_arr, sizeof gx::g_arr);
  return gx::g_arr_n;
}

// For the main loop: how many frames the game has copied out so far.
uint64_t nwii_xfb_copies() { return nwii::runtime::gx::g_xfb_copies; }

// For the window presenter with frame interpolation: the last XFB copy's in-between frame, and
// whether it is fit to show (0 if none yet).
GLuint nwii_display_mid_fbo() {
  return nwii::runtime::gx::g_interp_mid_ok ? nwii::runtime::gx::g_display_mid_fbo : 0;
}

// For the window presenter: game frame `index` (counted from 0 in XFB copies), real or in-between,
// while it is still in the ring (0 if not, or if its in-between frame is not fit to show).
// For the presenting thread: pictures published so far, and one of them (false: gone)
uint64_t nwii_pictures_published() {
  std::lock_guard<std::mutex> lk(nwii::runtime::gx::s_ring_mtx);
  return nwii::runtime::gx::s_ring_published;
}
bool nwii_picture(uint64_t index, GLuint *tex, GLsync *fence, unsigned *w, unsigned *h) {
  namespace gx = nwii::runtime::gx;
  std::lock_guard<std::mutex> lk(gx::s_ring_mtx);
  if (index >= gx::s_ring_published || index + gx::kDisplayRing <= gx::s_ring_published) return false;
  const unsigned slot = index % gx::kDisplayRing;
  *tex = gx::s_ring_tex[slot], *fence = gx::s_ring_fence[slot], *w = gx::s_ring_w[slot], *h = gx::s_ring_h[slot];
  return *tex != 0;
}
// ...and its time (kStampReg; 0: none, or gone)
uint32_t nwii_picture_stamp(uint64_t index) {
  namespace gx = nwii::runtime::gx;
  std::lock_guard<std::mutex> lk(gx::s_ring_mtx);
  if (index >= gx::s_ring_published || index + gx::kDisplayRing <= gx::s_ring_published) return 0;
  return gx::s_ring_stamp[index % gx::kDisplayRing];
}

GLuint nwii_display_frame(uint64_t index, bool mid, unsigned *w, unsigned *h) {
  namespace gx = nwii::runtime::gx;
  if (index >= gx::g_xfb_copies || index + gx::kDisplayRing <= gx::g_xfb_copies) return 0;
  const unsigned slot = index % gx::kDisplayRing;
  if (mid && !gx::s_ring_mid_ok[slot]) return 0;
  *w = gx::s_ring_w[slot];
  *h = gx::s_ring_h[slot];
  return mid ? gx::s_ring_mid[slot] : gx::s_ring_real[slot];
}

// For the camera (hle/ap_menumouse.cpp, game thread): the camera is out (its view is kept for photos)
void nwii_camera_out() { nwii::runtime::gx::g_camera_out = SDL_GetTicks() | 1u; }
// ...and the player's button for hiding / showing the viewfinder (hle/ap_kpad.cpp, main thread)
void nwii_viewfinder_toggle() {
  using nwii::runtime::gx::g_viewfinder_hidden;
  if (!nwii::runtime::gx::CameraOut()) return;  // (only while the camera is out)
  g_viewfinder_hidden = !g_viewfinder_hidden.load();
  std::printf("[CAMERA] viewfinder %s\n", g_viewfinder_hidden.load() ? "hidden" : "shown");
}
// ...and the camera's lens widened for culling (hle/ap_menumouse.cpp ViewHook, game thread): a
// projection with this p2 is narrowed back by k
void nwii_lens_widened(float p2, float k) {
  namespace gx = nwii::runtime::gx;
  std::lock_guard<std::mutex> l(gx::s_lens_mtx);
  static unsigned next = 0;
  for (const auto &lw : gx::s_lens_wide)
    if (lw.p2 == p2 && lw.k == k) return;
  gx::s_lens_wide[next++ % 8] = {p2, k};
}
