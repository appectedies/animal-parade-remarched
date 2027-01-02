#include "runtime/host.h"
#include <algorithm>
#include <deque>
#include "input/input_manager.h"
#include "input/sources/gamepad_source.h"
#include "input/sources/mouse_keyboard_source.h"
#include "input/sources/phone_source.h"
#include "loader/loader.h"
#include "runtime/config.h"
#include "runtime/cpu_context.h"
#include "runtime/virtual_disc.h"
#include "runtime/mods.h"
#include "runtime/ui.h"
#include "runtime/user_settings.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <SDL.h>
#include <glad/glad.h>
#include <thread>
#include <vector>

#include "runtime/gx_state.h"
#include "runtime/hw/hw.h"

namespace nwii::runtime {
    namespace hw { extern uint32_t g_vi_top_field_base; }
}

void nwii_hitch_init();  // core/prof.cpp: [system] hitch_capture (after the config is read)
void nwii_prof_stop();  // core/prof.cpp
namespace nwii::runtime {
uint32_t g_debug_pc = 0;
MMU *g_mmu = nullptr;
CPUContext *g_ctx_ptr = nullptr;

bool init(const char *config_path = "config.toml") {
  Config::get().load(config_path);
  nwii_hitch_init();
  hw::register_all_hw(MMIODispatcher::get());
  return true;
}
void shutdown() {}
} 

extern "C" void run_game(nwii::runtime::CPUContext &ctx);

static std::atomic<bool> g_cpu_done{false};  // the game's thread has finished (see the end of main)

void cpu_thread_func(nwii::runtime::CPUContext *ctx) {
  nwii::runtime::g_ctx_ptr = ctx;
  std::cout << "[Thread] CPU Core started. pc=" << std::hex << ctx->pc << " is_running=" << ctx->is_running << std::endl;
  std::flush(std::cout);
  run_game(*ctx);

  
  
  if (!ctx->is_running) {
    std::cout << "[Thread] CPU Core exited: shutdown requested (window closed "
                 "or quit). NOT a crash." << std::endl;
  } else {
    std::cout << "[Thread] CPU Core CRASHED (jumped to 0). Final PC: 0x"
              << std::hex << ctx->pc << ", LR: 0x" << ctx->lr << std::dec
              << std::endl;
  }
  g_cpu_done = true;
}

namespace nwii::runtime::input {
std::unique_ptr<IInputSource> make_ap_kpad_source();   // src/hle/ap_kpad.cpp (local addition)
}

void nwii_prof_init();

extern GLuint g_efb_depth_tex;  // hle/gx/renderer_gl.cpp
extern GLuint g_efb_color_tex;  // hle/gx/renderer_gl.cpp
bool nwii_interp_on();          // hle/gx/renderer_gl.cpp
bool nwii_game_interp();        // hle/ap_gameinterp.cpp
// display refreshes per game retrace while retraces are locked to the display (0: not locked)
static std::atomic<int> g_vi_refreshes{0};
int nwii_vi_refreshes() { return g_vi_refreshes; }
static std::atomic<int> g_display_hz{0};  // the display's refresh rate (0: unknown)
int nwii_display_hz() { return g_display_hz; }
int nwii_game_pictures();       // hle/ap_gameinterp.cpp: pictures a tick (2, or 4 on a 120 Hz display)
namespace nwii::runtime {
extern std::atomic<bool> g_vi_host_locked;  // hle/ios.cpp
void vi_host_tick();
}

// NWII_FAKEVSYNC=<hz> (testing offscreen, where the swap does not wait): wait for the next
// refresh of an imaginary display after each swap, as vsync would
static void FakeVsync() {
  static const double fake_hz = std::getenv("NWII_FAKEVSYNC") ? std::atof(std::getenv("NWII_FAKEVSYNC")) : 0;
  if (fake_hz <= 0) return;
  static const auto v0 = std::chrono::steady_clock::now();
  const double per = 1.0 / fake_hz;
  const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - v0).count();
  std::this_thread::sleep_until(v0 + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                         std::chrono::duration<double>((std::floor(t / per) + 1) * per)));
}

// Lock the game's video retraces to the display (hle/ios.cpp): with the monitor at a
// multiple of 60 Hz (the display mode's rate; 120 Hz: N = 2), raise a retrace every N
// refreshes, counted from the elapsed time so a pass that misses a refresh does not slow
// the game (60.00 instead of 59.94 fields a second). Estimating the rate from swap times
// was too noisy (late or early swaps released the lock every few seconds). Called after each
// swap of the window (by the window loop, or the presenting thread).
static void ViLockAfterSwap(SDL_Window *window) {
  static const bool vi_lock_off = std::getenv("NWII_NOVSYNCLOCK") != nullptr;
  if (!vi_lock_off) {
    using nwii::runtime::g_vi_host_locked;
    using nwii::runtime::vi_host_tick;
    static auto last_swap = std::chrono::steady_clock::now();
    static double ticks_acc = 0;
    static int hz = -1, n = 0, check = 0;
    if (hz < 0 || ++check >= 600) {  // the display's rate, rechecked every few seconds
      check = 0;
      SDL_DisplayMode mode{};
      const int d = SDL_GetWindowDisplayIndex(window);
      static const char *force = std::getenv("NWII_DISPLAYHZ");  // testing: pretend this rate
      const int r = force ? std::atoi(force)
                  : d >= 0 && SDL_GetCurrentDisplayMode(d, &mode) == 0 ? mode.refresh_rate : 0;
      const int nn = r > 0 && (r + 1) / 60 >= 1 && std::abs(r - 60 * ((r + 1) / 60)) <= 1 ? (r + 1) / 60 : 0;
      if (r != hz || nn != n) {
        std::cout << "[VI] display " << std::to_string(r) << " Hz: retraces "  // (the stream may be left in hex)
                  << (nn ? "locked to the display, every " + std::to_string(nn) + " refreshes"
                         : std::string("on the game clock"))
                  << std::endl;
        hz = r, n = nn, ticks_acc = 0;
        g_vi_refreshes = nn, g_display_hz = r;
        g_vi_host_locked = n > 0;
      }
    }
    const auto tswap = std::chrono::steady_clock::now();
    const double dt = std::chrono::duration<double, std::milli>(tswap - last_swap).count();
    last_swap = tswap;
    if (n > 0) {
      // elapsed refreshes, from the time (a swap that does not wait, offscreen or with
      // vsync off, must not speed the game up); the retrace goes out right after a swap
      ticks_acc += dt * hz / 1000.0;
      if (ticks_acc >= n - 0.5) {  // (half a refresh early: the swap that ends the Nth)
        vi_host_tick();
        ticks_acc -= n;              // the remainder carries over, below zero too
        if (ticks_acc > n) ticks_acc = 0;  // a long stall: the ticks it covered are not owed
      }
    }
  }
}

// Shows what was drawn in the window, at the display's refresh. In fullscreen the swap waits for the
// display itself. In a window on Windows, the desktop compositor takes the window's newest picture once
// a refresh, at a moment of its own, and a vsync'd swap isn't tied to that: swaps 8.3 +- 0.3 ms apart
// landed now before, now after it, so pictures were lost or shown twice though the game made every one
// on time (choppy in a window, smooth in fullscreen). There the swap doesn't wait; the compositor is
// waited for after it instead, so each picture is ready a whole refresh ahead. NWII_DWMFLUSH=0: the
// plain swap in a window too (to compare). The log counts what the compositor lost and repeated.
static void SwapPaced(SDL_Window *window) {
#ifdef _WIN32
  namespace host = nwii::runtime::host;
  static bool flush_ok = !(std::getenv("NWII_DWMFLUSH") && std::atoi(std::getenv("NWII_DWMFLUSH")) == 0);
  static int interval = 1;  // (as set when the context was made)
  const bool windowed = !(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN);
  const bool flush = windowed && flush_ok;
  if (const int want = flush ? 0 : 1; want != interval) SDL_GL_SetSwapInterval(interval = want);
  SDL_GL_SwapWindow(window);
  using clock = std::chrono::steady_clock;
  static auto check_at = clock::now();
  static int check = 0;
  if (flush) {
    if (!host::WaitForCompositor()) flush_ok = false;
    // (a compositor that doesn't wait - Wine's: back to the plain swap)
    if (++check == 1) check_at = clock::now();
    else if (check == 121) {
      if (std::chrono::duration<double>(clock::now() - check_at).count() < 120 / 500.0) flush_ok = false;
      check = 0;
    }
    if (!flush_ok) std::printf("[GL] the desktop compositor can't be waited for: plain swaps\n");
  } else {
    check = 0;
  }
  // refreshes between swaps: 1 each when all is well
  static bool was = false;
  static uint64_t last = 0, swaps = 0, lost = 0, repeated = 0;
  static auto told = clock::now();
  uint64_t now = 0;
  const bool known = windowed && host::CompositorRefresh(now);
  if (known && was) {
    ++swaps;
    if (now == last) ++lost;
    else if (now > last + 1) repeated += now - last - 1;
  }
  was = known, last = now;
  if (clock::now() - told >= std::chrono::seconds(10)) {
    if (swaps && lost == swaps) std::printf("[GL] in a window (%s): the compositor doesn't count its refreshes\n",
                                            flush ? "waiting for the compositor" : "plain swaps");
    else if (swaps) std::printf("[GL] in a window (%s): %llu swaps, %llu lost and %llu repeated by the compositor\n",
                           flush ? "waiting for the compositor" : "plain swaps", (unsigned long long)swaps,
                           (unsigned long long)lost, (unsigned long long)repeated);
    told = clock::now(), swaps = lost = repeated = 0;
  }
  if (static bool said = false, full = false; !said || full == windowed) {
    said = true, full = !windowed;
    std::printf("[GL] %s\n", full ? "fullscreen" : "in a window");
  }
#else
  SDL_GL_SwapWindow(window);
#endif
}

// The presenting thread (with the game-side interpolation, hle/ap_gameinterp.cpp): the window is
// shown from its own thread and GL context (sharing textures with the renderer's), so a picture
// reaches the screen on a steady schedule however long drawing the next one takes. Drawing and
// presenting in one loop made passes of 4 and 12 ms (a pass that drew a picture), and picture
// changes landed a refresh early or late (seen as choppy walking at 120 Hz). The renderer
// publishes each finished picture with a fence (renderer_gl.cpp nwii_picture); each picture is
// shown for the display's refreshes per retrace, in turn. NWII_NOPRESENTTHREAD=1 keeps the window
// in the main loop.
static std::atomic<bool> s_present_on{false}, s_present_stop{false};
bool nwii_present_thread_on() { return s_present_on; }

// Timed pictures, on a display that isn't a multiple of 60 Hz (144, 165, 75, 90, 100 ...): the
// game's ticks can't keep one place among its refreshes, so instead each tick's in-between pictures
// are drawn for the refreshes that fall before the next tick, each where the motion is at that
// refresh (hle/ap_gameinterp.cpp: 4 or 5 a tick at 144 Hz), and carry that time (CP 0xFA, kept by
// the renderer with the picture). The timeline maps the game's ticks to the clock: tick t is shown
// at s_tl_base + t x kTickNs. The game sets it as a run of timed ticks starts; the presenting thread
// moves it later when a picture came too late for its refresh and slowly earlier while every
// picture is well ahead (a picture is drawn a tick or so before it's shown). The presenting
// thread also keeps the refreshes' times (s_vs_phase: one; s_vs_period: the period, 0 when the
// swap doesn't wait for a refresh) for the game to draw for. NWII_NOTIMED=1: as before (60
// pictures a second, each shown as it comes).
constexpr double kTickNs = 2e9 * 1001 / 60000;  // a game tick: two 59.94 Hz retraces (hle/ios.cpp)
static std::atomic<int64_t> s_tl_base{0}, s_vs_phase{0}, s_vs_period{0};
static int64_t NowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
int64_t nwii_now_ns() { return NowNs(); }
bool nwii_timed_display() {
  static const bool off = std::getenv("NWII_NOTIMED") != nullptr;
  return !off && s_present_on && g_vi_refreshes == 0 && g_display_hz >= 61;
}
// (game thread) the timeline and the refreshes; false: no timeline yet, or the refreshes unknown
bool nwii_timeline(int64_t *base, int64_t *phase, int64_t *period) {
  *base = s_tl_base, *phase = s_vs_phase, *period = s_vs_period;
  return *base != 0 && *phase != 0 && *period > 0;
}
void nwii_timeline_start(int64_t base) {
  int64_t none = 0;
  s_tl_base.compare_exchange_strong(none, base);
}
double nwii_tick_ns() { return kTickNs; }

static void PresentLoop(SDL_Window *window, SDL_GLContext pctx) {
  constexpr size_t kRingKeep = 13;  // (pictures waiting at most: the renderer keeps 20, renderer_gl.cpp kDisplayRing)
  SDL_GL_MakeCurrent(window, pctx);
  SDL_GL_SetSwapInterval(1);
  extern uint64_t nwii_pictures_published();
  extern bool nwii_picture(uint64_t, GLuint *, GLsync *, unsigned *, unsigned *);
  extern void nwii_perf_present(double, uint64_t, bool);
  extern int nwii_display_scale();
  extern bool nwii_widescreen();
  GLuint read_fbo = 0;
  glGenFramebuffers(1, &read_fbo);
  extern uint32_t nwii_picture_stamp(uint64_t);
  struct Pic { uint64_t index; int64_t t; };  // t: its time (ticks x 1024; -1 none)
  std::deque<Pic> waiting;
  int64_t last_t = -1;            // (unwrapping the stamps' 31 bits)
  int64_t swap_ns = 0, swap_avg = 0, phase = 0;  // the refreshes, from the swaps' returns
  double late_ns = 0, min_slack = 1e18;
  int64_t window_at = 0;
  uint64_t n_late = 0, n_timed = 0;
  uint64_t n_shown = 0, n_off = 0, n_repeat = 0;  // (NWII_TIMEDLOG: refreshes timed; off by over a third of one; the same picture again)
  double off_max = 0, off_sum = 0;
  int64_t last_shown_t = -1;
  auto log_at = std::chrono::steady_clock::now();
  static const bool tlog = std::getenv("NWII_TIMEDLOG") != nullptr;
  uint64_t seen = 0;
  int64_t cur = -1, gone = -1;  // (the picture up; the last one found gone)
  const auto t0 = std::chrono::steady_clock::now();
  auto shown_at = t0;
  while (!s_present_stop) {
    const auto now = std::chrono::steady_clock::now();
    const int64_t now_ns = NowNs(), period = s_vs_period;
    // the refresh this picture will be shown at (the swap returns as one passes; with swaps that
    // don't wait, now)
    const int64_t next_vs = period > 0 && phase ? phase + period * ((int64_t)std::floor((double)(now_ns - phase) / period + 0.5) + 1)
                                                : now_ns;
    for (const uint64_t pub = nwii_pictures_published(); seen < pub; ++seen) {
      const uint32_t st = nwii_picture_stamp(seen);
      int64_t t = -1;
      if (st & 0x80000000u) {
        const uint32_t v = st & 0x7FFFFFFFu;
        t = last_t < 0 ? v : last_t + ((int32_t)((v - (uint32_t)(last_t & 0x7FFFFFFF)) << 1) >> 1);
        last_t = t;
        if (const int64_t base = s_tl_base; base) {
          // its slack: how long before its refresh it came (one seen now can be shown at next_vs)
          const double slack = base + t * kTickNs / 1024 - next_vs;
          const double tol = 0.25 * (period > 0 ? period : 1e9 / 60), target = 3e6;
          ++n_timed;
          if (slack < -tol || slack > 250e6) {
            // late (or far ahead: the game was held) - the timeline moves so this one is on time
            s_tl_base.fetch_add((int64_t)(target - slack));
            if (tlog && std::fabs(slack) > 50e6)
              std::printf("[TIMED] timeline moved %.1f ms (picture %llu, tick %.3f, %zu waiting)\n", (target - slack) / 1e6,
                          (unsigned long long)seen, t / 1024.0, waiting.size());
            n_late += slack < 0, late_ns += slack < 0 ? -slack : 0;
            min_slack = 1e18, window_at = now_ns;
          } else {
            min_slack = std::min(min_slack, slack);
            if (now_ns - window_at > 500000000) {  // each half second: well ahead the whole time - earlier
              if (min_slack > target + 0.5 * (period > 0 ? period : 0) && min_slack < 1e17)
                s_tl_base.fetch_sub((int64_t)((min_slack - target) / 2));
              min_slack = 1e18, window_at = now_ns;
            }
          }
        }
      } else {
        s_tl_base = 0;  // (a picture with no time - a loading screen's, smoothing off: the game sets a new timeline)
      }
      waiting.push_back({seen, t});
    }
    if (waiting.size() > kRingKeep && waiting.front().t >= 0 && s_tl_base) {
      // more waiting than the renderer keeps: the timeline is behind - the oldest is due now
      const double ahead = s_tl_base + waiting.front().t * kTickNs / 1024 - next_vs;
      if (ahead > 0) s_tl_base.fetch_sub((int64_t)ahead);
      if (tlog) std::printf("[TIMED] %zu pictures waiting: timeline moved %.1f ms earlier\n", waiting.size(), ahead / 1e6);
    }
    while (waiting.size() > kRingKeep) waiting.pop_front();  // (a stall)
    if (!waiting.empty() && waiting.front().t >= 0 && s_tl_base) {
      // timed: the newest picture drawn for this refresh or before
      const double tol = 0.3 * (period > 0 ? period : 0) * 1024 / kTickNs;
      const double want = (next_vs - s_tl_base) * 1024 / kTickNs + tol;
      size_t pick = waiting.size();
      // (a spare one - a real picture between the refreshes its rate uses, its lowest bit set - would
      // cut the one before it short: only when that has been up for longer than any rate's, 20 ms)
      for (size_t i = 0; i < waiting.size() && waiting[i].t >= 0 && waiting[i].t <= want; ++i)
        if (!(waiting[i].t & 1) || cur < 0 || now - shown_at > std::chrono::milliseconds(20)) pick = i;
      int64_t shown_t = last_shown_t;
      if (pick < waiting.size()) {
        cur = (int64_t)waiting[pick].index, shown_at = now, shown_t = waiting[pick].t;
        waiting.erase(waiting.begin(), waiting.begin() + (long)pick + 1);
      }
      if (tlog && period > 0 && shown_t >= 0) {  // (how far from its refresh's moment the picture shown is, in refreshes)
        const double off = std::fabs((shown_t - (want - tol)) * kTickNs / 1024 / period);
        ++n_shown, n_off += off > 0.34, n_repeat += shown_t == last_shown_t, off_max = std::max(off_max, off), off_sum += off;
      }
      last_shown_t = shown_t;
    } else {
      const int pics = nwii_game_interp() ? nwii_game_pictures() : 2;
      while (waiting.size() > (size_t)pics + 1) waiting.pop_front();  // (a stall)
      // each picture for the display's refreshes per retrace (due half a refresh early) - with four
      // pictures a tick (two a retrace: hle/ap_gameinterp.cpp) half of them; with the retraces on
      // the game clock (a display not at a multiple of 60 Hz) as each arrives
      const int n = g_vi_refreshes;
      const double per = n > 0 ? std::max(1.0, n * 2.0 / pics) : 0.0;
      const double due = n > 0 ? (per - 0.5) / (60.0 * n) : 0.0;
      if (!waiting.empty() && (cur < 0 || std::chrono::duration<double>(now - shown_at).count() >= due)) {
        cur = (int64_t)waiting.front().index, shown_at = now;
        waiting.pop_front();
      }
    }
    if (tlog && now - log_at >= std::chrono::seconds(5) && (n_timed || n_shown)) {
      std::printf("[TIMED] %llu timed pictures, %llu late (%.1f ms on average); refresh %.3f ms, swaps %.3f ms apart; "
                  "%llu refreshes: %llu the same picture again, %llu off by over a third of a refresh (on average %.3f, at most %.2f)\n",
                  (unsigned long long)n_timed, (unsigned long long)n_late, n_late ? late_ns / n_late / 1e6 : 0.0,
                  period / 1e6, swap_avg / 1e6, (unsigned long long)n_shown, (unsigned long long)n_repeat, (unsigned long long)n_off,
                  n_shown ? off_sum / n_shown : 0.0, off_max);
      n_timed = n_late = n_shown = n_off = n_repeat = 0, late_ns = off_max = off_sum = 0, log_at = now;
    }
    int dw = 0, dh = 0;
    SDL_GL_GetDrawableSize(window, &dw, &dh);
    GLuint tex = 0;
    GLsync fence = nullptr;
    unsigned w = 0, h = 0;
    const bool have = cur >= 0 && nwii_picture((uint64_t)cur, &tex, &fence, &w, &h);
    if (cur >= 0 && !have) {
      // The picture up is gone: the game was held (an outfit loading), the timeline moved later, and
      // the renderer used its place again before the next one was due. What the window shows stays
      // (a swap here showed a black picture)
      if (tlog && cur != gone) std::printf("[TIMED] picture %lld gone while up, %zu waiting\n", (long long)cur, waiting.size());
      gone = cur;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      continue;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, dw, dh);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (have && dw > 0 && dh > 0) {
      if (fence) glWaitSync(fence, 0, GL_TIMEOUT_IGNORED);
      glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
      glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
      glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
      const GLint S = nwii_display_scale(), src_w = w ? (GLint)w : 640, src_h = h ? (GLint)h : 480;
      // the picture keeps its shape (4:3, or 16:9 with widescreen) with black bars around it
      const double aspect = nwii_widescreen() ? 16.0 / 9.0 : 4.0 / 3.0;
      GLint vw = dw, vh = dh;
      if ((double)dw / dh > aspect) vw = (GLint)std::lround(dh * aspect);
      else vh = (GLint)std::lround(dw / aspect);
      const GLint vx = (dw - vw) / 2, vy = (dh - vh) / 2;
      glBlitFramebuffer(0, (480 - src_h) * S, src_w * S, 480 * S, vx, vy, vx + vw, vy + vh, GL_COLOR_BUFFER_BIT, GL_LINEAR);
      nwii_perf_present(std::chrono::duration<double>(now - t0).count(), (uint64_t)cur, false);
    }
    nwii::runtime::ui::OverlayDraw(window);  // (the in-game menu, when open)
    SwapPaced(window);
    FakeVsync();
    ViLockAfterSwap(window);
    {
      // the refreshes: the swap returns as one passes (when it waits for them: swaps at least
      // 0.6 refreshes apart on average); the phase follows the returns slowly, through their jitter
      const int64_t t = NowNs(), hz = g_display_hz, r = hz > 0 ? (int64_t)(1e9 / hz) : 0;
      if (swap_ns) swap_avg = swap_avg ? swap_avg + (std::min<int64_t>(t - swap_ns, 100000000) - swap_avg) / 16 : t - swap_ns;
      swap_ns = t;
      const bool waits = r > 0 && swap_avg > r * 6 / 10;
      if (!waits) {
        phase = 0;
      } else if (!phase) {
        phase = t;
      } else {
        const int64_t pred = phase + r * (int64_t)std::llround((double)(t - phase) / r), e = t - pred;
        phase = std::abs(e) > r / 4 ? t : pred + e / 8;
      }
      s_vs_phase = phase, s_vs_period = waits ? r : 0;
    }
    if (std::chrono::steady_clock::now() - now < std::chrono::milliseconds(1))
      std::this_thread::sleep_for(std::chrono::milliseconds(1));  // (a swap that does not wait)
  }
  glDeleteFramebuffers(1, &read_fbo);
  SDL_GL_MakeCurrent(window, nullptr);
}

// Moves the game's finished audio to the sound device. Only samples the game has made are queued
// (topping up in fixed 32 ms pieces padded with silence put gaps into the sound). The game makes
// sound exactly as fast as the device plays it, so the queue only keeps a cushion it was given at
// the start: playback waits until 100 ms are queued, and if the device ever runs dry it pauses
// and fills the cushion again, 50 ms bigger each time (up to 250 ms) - a short pause instead of
// steady crackling (measured: with no cushion the queue sat at 0-2 ms and ran dry hundreds of
// times in five seconds; with 50 ms a Steam Deck's busy frames still emptied it about once a minute,
// heard as a crackle).
static void FeedAudio(SDL_AudioDeviceID dev) {
  if (dev <= 0) return;
  static int16_t abuf[1024 * 2];
  constexpr Uint32 kMs = 32 * 4;  // bytes per ms at 32 kHz, stereo s16
  static Uint32 cushion = 100 * kMs;
  static bool playing = false;
  // NWII_AUDIOLOG=1: how often the device ran dry and the queue's low point (every 5 s)
  static const bool alog = std::getenv("NWII_AUDIOLOG") != nullptr;
  static uint64_t feeds = 0, dry = 0, queued_frames = 0;
  static Uint32 low = ~0u;
  static auto t0 = std::chrono::steady_clock::now();
  const Uint32 before = SDL_GetQueuedAudioSize(dev);
  if (alog && playing) ++feeds, dry += before == 0, low = std::min(low, before);  // (only while playing)
  if (playing && before == 0) {
    SDL_PauseAudioDevice(dev, 1);  // ran dry: wait for a bigger cushion
    playing = false;
    cushion = std::min(cushion + 50 * kMs, 250 * kMs);
  }
  while (SDL_GetQueuedAudioSize(dev) < 2 * cushion) {
    const size_t n = nwii::runtime::hw::dsp_audio_pull(abuf, 1024, false);
    if (!n) break;
    if (const float v = nwii::runtime::settings::Volume(); v < 1.f)  // (the menu's volume)
      for (size_t i = 0; i < n * 2; ++i) abuf[i] = (int16_t)std::lround(abuf[i] * v);
    SDL_QueueAudio(dev, abuf, (Uint32)(n * 4));
    queued_frames += n;
  }
  if (!playing && SDL_GetQueuedAudioSize(dev) >= cushion) {
    SDL_PauseAudioDevice(dev, 0);
    playing = true;
  }
  if (alog && std::chrono::steady_clock::now() - t0 >= std::chrono::seconds(5)) {
    std::printf("[AUDIO] device: %llu frames queued (%.0f/s), ran dry at %llu of %llu checks, lowest %.1f ms queued (cushion %u ms); game backlog %zu frames\n",
                (unsigned long long)queued_frames, queued_frames / 5.0, (unsigned long long)dry, (unsigned long long)feeds,
                low / 4 / 32.0, cushion / kMs, nwii::runtime::hw::dsp_audio_backlog());
    feeds = dry = queued_frames = 0, low = ~0u, t0 = std::chrono::steady_clock::now();
  }
}

// In a profile-recording build (NWII_PGO=gen) the counts are written at a normal exit;
// NWII_PGO_DUMPAT=<s> writes them after s seconds and ends the run there (scripted runs).
extern "C" void __gcov_dump(void) __attribute__((weak));

int main(int argc, char **argv) {
  SDL_SetMainReady();  // (Windows: SDL_MAIN_HANDLED, main is the program's own)
#ifdef _WIN32
  // Output to a file or pipe (the launcher's logs/last-run.log) is held in a buffer: Windows has no
  // line buffering, and writing each piece of a line on its own was slow. The window loop empties it
  // a few times a second, so little is lost if the game stops abruptly.
  std::setvbuf(stdout, nullptr, _IOFBF, 1 << 16);
  nwii::runtime::host::LogInBackground();
#endif
  nwii_prof_init(); // NWII_PROF=<start s>: built-in sampling profiler (src/core/prof.cpp)
  if (const char *e = std::getenv("NWII_PGO_DUMPAT"); e && __gcov_dump) {
    const double secs = std::atof(e);
    std::thread([secs] {
      std::this_thread::sleep_for(std::chrono::duration<double>(secs));
      __gcov_dump();
      std::printf("[PGO] profile counts written\n");
      std::fflush(stdout);
      std::_Exit(0);
    }).detach();
  }
  // AnimalParade [game folder] [config.toml]: with no game folder, the one chosen on the start
  // screen (the player's settings, user_settings.h); with no config, config.toml next to the
  // program (else in the current folder)
  std::string config_path = argc >= 3 ? argv[2] : "config.toml";
  if (argc < 3) {
    if (char *base = SDL_GetBasePath()) {
      if (std::filesystem::exists(std::string(base) + "config.toml")) config_path = std::string(base) + "config.toml";
      SDL_free(base);
    }
  }
  nwii::runtime::ui::SetCommandLine(argc, argv);
  if (!nwii::runtime::init(config_path.c_str()))
    return 1;
  nwii::runtime::settings::Load();
  nwii::runtime::Config::get().game_dir = nwii::runtime::ui::FindGameDir(argc >= 2 ? argv[1] : nwii::runtime::settings::Get().game_dir);

  {
    using namespace nwii::runtime::input;
    auto& im = InputManager::get();
    im.add_source(make_ap_kpad_source());              // Animal Parade KPADRead (local addition)
    int mode = nwii::runtime::Config::get().input_mode;
    switch (mode) {
    case 1: 
      std::cout << "[Input] Mode 1 (Bluetooth Wiimote) not implemented, "
                   "falling back to keyboard+mouse" << std::endl;
      im.add_source(std::make_unique<MouseKeyboardSource>());
      break;
    case 2: 
    case 3: 
    case 4: 
      im.add_source(std::make_unique<GamepadSource>());
      
      im.add_source(std::make_unique<MouseKeyboardSource>());
      break;
    case 5: 
      im.add_source(std::make_unique<PhoneSource>());
      im.add_source(std::make_unique<MouseKeyboardSource>());
      break;
    case 7: 
      std::cout << "[Input] Mode 7 (touch): using pointer-as-touch mapping"
                << std::endl;
      im.add_source(std::make_unique<MouseKeyboardSource>());
      break;
    case 6:
    default:
      im.add_source(std::make_unique<MouseKeyboardSource>());
      im.add_source(std::make_unique<GamepadSource>());
      break;
    }
  }

  const char *headless_env = std::getenv("NWII_HEADLESS");
  bool headless = headless_env && headless_env[0] == '1';

  SDL_Window* window = nullptr;
  SDL_GLContext gl_ctx = nullptr;
  SDL_AudioDeviceID audio_dev = 0;
  GLuint efb_fbo = 0, efb_tex = 0;
  GLuint xfb_tex = 0;

  if (!headless) {
    // (the window's class on Linux: the .desktop file's name, which the desktop matches windows by)
    SDL_setenv("SDL_VIDEO_X11_WMCLASS", "animal-parade-remarched", 0);
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) < 0) {
      std::cerr << "SDL_Init failed: " << SDL_GetError() << "\n";
      return 1;
    }

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);

    
    SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    {
      SDL_DisplayMode dm;
      if (SDL_GetCurrentDisplayMode(0, &dm) == 0)
        std::cout << "[GL] display 0: " << dm.w << "x" << dm.h << " fmt="
                  << SDL_GetPixelFormatName(dm.format) << std::endl;
      else
        std::cerr << "[GL] no display mode: " << SDL_GetError()
                  << " (screen locked or no display attached?)" << std::endl;
    }
#ifdef __APPLE__

    
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS,
                        SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
#endif
    bool use_gl = (nwii::runtime::Config::get().backend == nwii::runtime::Backend::OpenGL);
    uint32_t window_flags = SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    // (RecompLauncher's Big Picture mode, for a controller and the couch: fullscreen this time, whatever the setting)
    const char *rl_mode = std::getenv("RECOMPLAUNCHER_MODE");
    if (nwii::runtime::Config::get().fullscreen || (rl_mode && !std::strcmp(rl_mode, "bigpicture")))
      window_flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
    if (use_gl) {
        window_flags |= SDL_WINDOW_OPENGL;
    } else {
#ifdef SDL_WINDOW_METAL
        window_flags |= SDL_WINDOW_METAL;
#endif
    }
    int win_w = nwii::runtime::Config::get().window_width;
    int win_h = [] {  // widescreen: a 16:9 window of the configured width
      // (as nwii_widescreen() will say, which can't be asked yet: the start screen may still change it)
      const auto &c = nwii::runtime::Config::get();
      const char *e = std::getenv("NWII_WIDESCREEN");
      return (e ? std::atoi(e) != 0 : c.widescreen) ? c.window_width * 9 / 16 : c.window_height;
    }();
    {  // smaller screens (a Steam Deck's 1280x800 under a taskbar): the window fits the usable area,
       // its title bar included, at the same shape
      SDL_Rect usable;
      // (not offscreen - tests: its made-up 1024x768 screen would shrink their pictures)
      const char *driver = SDL_GetCurrentVideoDriver();
      if (!nwii::runtime::Config::get().fullscreen && !(driver && std::string(driver) == "offscreen") &&
          SDL_GetDisplayUsableBounds(0, &usable) == 0 &&
          usable.w > 0 && usable.h > 0) {
        const double fit = std::min({1.0, double(usable.w) / win_w, double(usable.h - 40) / win_h});
        if (fit < 1.0) {
          std::cout << "[GL] window " << win_w << "x" << win_h << " doesn't fit the screen's "
                    << usable.w << "x" << usable.h << ": ";
          win_w = int(win_w * fit);
          win_h = int(win_h * fit);
          std::cout << win_w << "x" << win_h << std::endl;
        }
      }
    }
    window = SDL_CreateWindow("Animal Parade Remarched", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                              win_w, win_h, window_flags);
    if (!window) {
      std::cerr << "SDL_CreateWindow failed: " << SDL_GetError() << "\n";
      return 1;
    }

    
    extern void SetWindowIcon(SDL_Window *);  // (ui/window_icon.cpp)
    SetWindowIcon(window);
    extern void GX_SetWindow(void *);
    GX_SetWindow(window);
    if (use_gl) {
      gl_ctx = SDL_GL_CreateContext(window);
      if (!gl_ctx) {
        std::cerr << "SDL_GL_CreateContext failed: " << SDL_GetError() << "\n";
        return 1;
      }
      if (!gladLoadGLLoader((GLADloadproc)SDL_GL_GetProcAddress)) {
        std::cerr << "glad: failed to load GL functions\n";
        return 1;
      }
      std::cout << "[GL] " << (const char *)glGetString(GL_RENDERER) << " | "
                << (const char *)glGetString(GL_VERSION) << std::endl;
      SDL_GL_SetSwapInterval(1);
    }
    // the start screen: the game folder and settings (they take effect from here on)
    if (use_gl && nwii::runtime::ui::WantStartScreen() && !nwii::runtime::ui::StartScreen(window)) {
      SDL_Quit();
      return 0;
    }
    nwii::runtime::ui::MarkStarted();
    if (const std::string problem = nwii::runtime::ui::CheckGameDir(nwii::runtime::Config::get().game_dir); !problem.empty()) {
      std::cerr << "[Start] " << (nwii::runtime::Config::get().game_dir.empty() ? "no game folder" : nwii::runtime::Config::get().game_dir)
                << ": " << problem << std::endl;
      return 1;
    }
    
    extern int nwii_efb_scale();
    const int efb_s = nwii_efb_scale();  // internal resolution (renderer_gl.cpp)
    if (efb_s > 1) std::cout << "[GL] internal resolution " << 640 * efb_s << "x" << 480 * efb_s << std::endl;
    // With frame interpolation the EFB (colour and depth) has two layers: the frame as the game
    // made it and the in-between frame, drawn by the same instanced draw calls. Reads and blits
    // from a layered framebuffer see layer 0.
    const bool interp = nwii_interp_on();
    const GLenum efb_target = interp ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
    glGenFramebuffers(1, &efb_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, efb_fbo);
    glGenTextures(1, &efb_tex);
    g_efb_color_tex = efb_tex;
    glBindTexture(efb_target, efb_tex);
    if (interp)
      glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 640 * efb_s, 480 * efb_s, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    else
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 640 * efb_s, 480 * efb_s, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(efb_target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(efb_target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    if (interp) glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, efb_tex, 0);
    else glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, efb_tex, 0);
    {

      
      // a texture rather than a renderbuffer, so EFB depth copies (the
      // game's depth-of-field reads them) can sample it (renderer_gl.cpp)
      glGenTextures(1, &g_efb_depth_tex);
      glBindTexture(efb_target, g_efb_depth_tex);
      if (interp)
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_DEPTH_COMPONENT24, 640 * efb_s, 480 * efb_s, 2, 0,
                     GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
      else
        glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 640 * efb_s, 480 * efb_s, 0, GL_DEPTH_COMPONENT,
                     GL_UNSIGNED_INT, nullptr);
      glTexParameteri(efb_target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(efb_target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      if (interp) glFramebufferTexture(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, g_efb_depth_tex, 0);
      else glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, g_efb_depth_tex, 0);
    }
    {
      
      GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
      std::cout << "[GL] EFB FBO status: 0x" << std::hex << st << std::dec
                << (st == GL_FRAMEBUFFER_COMPLETE ? " (complete)" : " (INCOMPLETE!)")
                << std::endl;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    glGenTextures(1, &xfb_tex);
    glBindTexture(GL_TEXTURE_2D, xfb_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    SDL_AudioSpec want = {0}, have;
    want.freq = 32000;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);  // (FeedAudio starts it once filled)
  }

  auto ctx = std::make_unique<nwii::runtime::CPUContext>();
  // (the sampler reads the game's state from a signal: none once that is freed, as the program closes)
  struct StopSampler { ~StopSampler() { nwii_prof_stop(); } } stop_sampler;
  nwii::runtime::g_mmu = &ctx->mmu;

  nwii::loader::Executable exe;
  if (!exe.load_unpacked_game(nwii::runtime::Config::get().game_dir))
    return 1;
  nwii::runtime::mods::Init();  // (file replacements reach the virtual disc before its init)

  uint32_t arena_lo = 0x80000000;
  
  for (const auto &sec : exe.sections) {
    uint32_t end_addr = sec.address + sec.size;
    if (end_addr > arena_lo)
      arena_lo = end_addr;

    if (sec.is_bss) {
      for (size_t i = 0; i < sec.size; ++i)
        ctx->mmu.write8(sec.address + i, 0);
    }
  }

  for (const auto &sec : exe.sections) {
    if (!sec.is_bss) {
      std::cout << "[Loader] Loading section at 0x" << std::hex << sec.address << " size 0x" << sec.size << std::dec << std::endl;
      for (size_t i = 0; i < sec.size; ++i) {
        if ((sec.address + i) == 0x80003448) {
            std::cout << "[Loader] Found 0x80003448 inside section! val=" << std::hex << (uint32_t)sec.data[i] << std::dec << std::endl;
        }
        ctx->mmu.write8(sec.address + i, sec.data[i]);
      }
    }

    

    
    
    if (sec.is_text) {
      uint32_t start = sec.address;
      if (std::getenv("NWII_INTERP_LOW"))
        start = std::max<uint32_t>(sec.address, 0x80004000);
      uint32_t end = sec.address + sec.size;
      if (end > start)
        nwii::runtime::add_recompiled_range(start, end);
    }
  }

  arena_lo = (arena_lo + 31) & ~31;

  

  {
    uint32_t stack_top = 0;
    uint32_t hi = 0;
    bool have_hi = false;
    for (uint32_t off = 0; off < 0x200; off += 4) {
      uint32_t insn = ctx->mmu.read32(exe.entry_point + off);
      if ((insn & 0xFFFF0000) == 0x3C200000) { 
        hi = (insn & 0xFFFF) << 16;
        have_hi = true;
      } else if (have_hi && (insn & 0xFFFF0000) == 0x60210000) { 
        stack_top = hi | (insn & 0xFFFF);
        break;
      } else if (have_hi && (insn & 0xFFFF0000) == 0x38210000) { 
        stack_top = hi + (int16_t)(insn & 0xFFFF);
        break;
      }
    }
    if (stack_top >= arena_lo && stack_top < 0x81800000) {
      std::cout << "[Loader] crt stack top 0x" << std::hex << stack_top
                << " above section end 0x" << arena_lo
                << ", raising ArenaLo" << std::dec << std::endl;

      arena_lo = (stack_top + 0x100 + 31) & ~31u;
    }
  }

  bool is_gc = nwii::runtime::Config::get().platform ==
               nwii::runtime::Platform::GameCube;

  
  uint32_t arena_hi = 0x81700000;
  auto &vdisc = nwii::runtime::VirtualDisc::get();
  if (vdisc.init(nwii::runtime::Config::get().game_dir)) {
    const auto &boot = vdisc.boot_data();
    
    for (size_t i = 0; i < 0x20 && i < boot.size(); ++i)
      ctx->mmu.write8(0x80000000 + (uint32_t)i, boot[i]);

    const auto &fst = vdisc.fst_data();
    uint32_t fst_size = (uint32_t)fst.size();
    uint32_t fst_addr = (0x81800000 - fst_size) & ~63u;
    for (uint32_t i = 0; i < fst_size; ++i)
      ctx->mmu.write8(fst_addr + i, fst[i]);

    ctx->mmu.write32(0x80000038, fst_addr); 
    ctx->mmu.write32(0x8000003C, fst_size); 
    if (fst_addr < 0x81700000)
      arena_hi = fst_addr & ~31u;
    std::cout << "[Loader] FST loaded at 0x" << std::hex << fst_addr
              << " size 0x" << fst_size << std::dec << std::endl;
  }

  // Console type (Dolphin BootManager): Wii retail Hollywood = 0x10000006,
  
  uint32_t console_type = is_gc ? 0x00000003 : 0x10000006;
  uint32_t mem1_size = 24 * 1024 * 1024; 
  uint32_t mem2_size = 64 * 1024 * 1024; 

  ctx->mmu.write32(0x80000020, is_gc ? 0x0D15EA5E : console_type); 
  
  ctx->mmu.write32(0x80000024, mem1_size);
  
  ctx->mmu.write32(0x80000028, mem1_size);
  ctx->mmu.write32(0x8000002C, console_type);
  // Arena bounds, apploader-style (matches Dolphin BS2 emulation):

  

  if (!is_gc) {
    ctx->mmu.write32(0x80000030, arena_lo);
    ctx->mmu.write32(0x80000034, arena_hi);
  }
  if (!vdisc.valid()) {
    
    ctx->mmu.write32(0x80000038, arena_hi);
  }
  if (is_gc) {

    

    uint32_t gc_arena_hi = arena_hi;
    uint32_t fst_base = ctx->mmu.read32(0x80000038);
    if (fst_base >= 0x80000000 && fst_base < 0x81800000)
      gc_arena_hi = fst_base & ~31u;
    std::filesystem::path bi2_path =
        std::filesystem::path(nwii::runtime::Config::get().game_dir) / "sys" / "bi2.bin";
    if (std::filesystem::exists(bi2_path)) {
      std::ifstream bi2(bi2_path, std::ios::binary);
      std::vector<char> bi2_data((std::istreambuf_iterator<char>(bi2)),
                                 std::istreambuf_iterator<char>());
      uint32_t bi2_addr = 0x81200000; 
      for (size_t i = 0; i < bi2_data.size(); ++i)
        ctx->mmu.write8(bi2_addr + (uint32_t)i, (uint8_t)bi2_data[i]);
      ctx->mmu.write32(0x800000F4, bi2_addr);
      std::cout << "[Loader] BI2 loaded at 0x" << std::hex << bi2_addr
                << std::dec << std::endl;
    }

    
    
    ctx->mmu.write32(0x80000030, arena_lo);
    ctx->mmu.write32(0x80000034, gc_arena_hi);
    std::cout << "[Loader] GC Arena = 0x" << std::hex << arena_lo << " - 0x"
              << gc_arena_hi << " (" << std::dec
              << (gc_arena_hi - arena_lo) / 1024 << " KiB)" << std::endl;
  }
  
  ctx->mmu.write32(0x800000F0, mem1_size);

  

  
  
  auto poke_global = [&](uint32_t addr, uint32_t val) {
    for (const auto &sec : exe.sections)
      if (!sec.is_bss && addr >= sec.address && addr < sec.address + sec.size)
        return; 
    ctx->mmu.write32(addr, val);
  };

  if (!is_gc) {

    poke_global(0x80003118, mem2_size);
    poke_global(0x8000311C, mem2_size);
    
    poke_global(0x80003124, 0x90000800);
    poke_global(0x80003128, 0x93e00000);
    poke_global(0x80003130, 0x93e00000);
    poke_global(0x80003134, 0x94000000);
    
    poke_global(0x80003158, 0x00000023);
  }

  

  

  {
    const std::string &gid = nwii::runtime::Config::get().game_id;
    char region = gid.size() >= 4 ? gid[3] : 'E';
    
    bool pal = (region == 'P' || region == 'D' || region == 'F' ||
                region == 'I' || region == 'S' || region == 'H' ||
                region == 'U' || region == 'X' || region == 'Y' ||
                region == 'Z');
    poke_global(0x800000CC, pal ? 1u : 0u);
  }

  ctx->gpr[1] = 0x816FFFF0;

  // Low memory 0xF8/0xFC hold the BUS and CPU clocks (Dolphin writes

  
  
  if (is_gc) {
    ctx->mmu.write32(0x800000F8, 162000000); 
    ctx->mmu.write32(0x800000FC, 486000000); 
    ctx->tb_freq = 40500000;                 
  } else {
    ctx->mmu.write32(0x800000F8, 243000000); 
    ctx->mmu.write32(0x800000FC, 729000000); 
    ctx->tb_freq = 60750000;                 
  }

  ctx->tb_start = std::chrono::steady_clock::now();

  nwii::runtime::init_ipc_client(*ctx);

  {
    // widescreen for a game without its own 16:9 mode: the config's memory patches (its camera's
    // aspect), applied before the game starts
    const char *ws = std::getenv("NWII_WIDESCREEN");
    if (ws ? std::atoi(ws) != 0 : nwii::runtime::Config::get().widescreen)
      for (const auto &[addr, val] : nwii::runtime::Config::get().widescreen_patches) {
        std::cout << "[WIDE] patch " << std::hex << addr << " = " << val << " (was "
                  << ctx->mmu.read32(addr) << ")" << std::dec << std::endl;
        ctx->mmu.write32(addr, val);
      }
  }
  {
    std::vector<std::pair<uint32_t, uint32_t>> text;
    for (const auto &sec : exe.sections)
      if (sec.is_text) text.push_back({sec.address, sec.address + (uint32_t)sec.size});
    nwii::runtime::mods::ApplyMemory(*ctx, text);
  }
  {
    // the game code rewritten as readable C++ takes over its functions (src/game/game.h)
    extern void nwii_game_install();
    nwii_game_install();
  }
  std::thread cpu_thread(cpu_thread_func, ctx.get());

  if (headless) {
    
    uint64_t tick = 0;
    while (ctx->is_running) {
      std::this_thread::sleep_for(std::chrono::milliseconds(16));

      
      nwii::runtime::input::InputManager::get().update();
      if (NWII_ENV_FLAG("NWII_LOOPLOG")) {
        // NWII_LOOPLOG=1: report main-loop passes slower than 100 ms
        static auto prev = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - prev).count();
        if (ms > 100) std::printf("[LOOP] pass took %lld ms\n", (long long)ms);
        prev = now;
      }

      extern void ProcessGXFifo();
      ProcessGXFifo();
      ctx->vblank_pending = true;
      if (std::getenv("NWII_SAMPLE") && (++tick % 60) == 0) {
        std::cout << "[Sample] pc=0x" << std::hex << ctx->pc << " lr=0x"
                  << ctx->lr << " msr=0x" << ctx->msr << " r3=0x" << ctx->gpr[3]
                  << " cb=" << (ctx->in_callback ? 1 : 0) << " inst=" << std::dec
                  << ctx->inst_count << "\n";
        
        // NWII_PEEK=addr,words[;addr,words...]
        if (const char *env = std::getenv("NWII_PEEK")) {
          for (const char *q = env; q && *q;) {
            uint32_t pa = 0, pw = 8;
            if (std::sscanf(q, "%x,%u", &pa, &pw) >= 1 && pa) {
              std::cout << "[Peek] " << std::hex << pa << ":";
              for (uint32_t i = 0; i < pw && i < 32; i++)
                std::cout << " " << ctx->mmu.read32(pa + i * 4);
              std::cout << std::dec << "\n";
            }
            q = std::strchr(q, ';');
            if (q) q++;
          }
        }

        
        if ((tick % 300) == 0 && ctx->gpr[13] >= 0x80000000u) {
          uint32_t r13 = ctx->gpr[13];
          std::cout << "  [RunQ] bitmap=0x" << std::hex
                    << ctx->mmu.read32(r13 - 0x21c8) << " resched=0x"
                    << ctx->mmu.read32(r13 - 0x21c4) << " cur=0x"
                    << ctx->mmu.read32(0x800000E4)

                    << " retrace=" << std::dec << ctx->mmu.read32(r13 - 0x2358)
                    << std::hex << " postCB=0x" << ctx->mmu.read32(r13 - 0x2344)
                    << std::dec << "\n";

          
          uint32_t vs = ctx->mmu.read32(r13 - 0x29c0);

          
          uint32_t ef = ctx->mmu.read32(r13 - 0x2AF0);
          std::cout << "  [FlipG] vs=0x" << std::hex << vs
                    << " vsA2=" << std::dec << (int)ctx->mmu.read8(vs + 0xa2)
                    << " pend29b6=" << (int)ctx->mmu.read8(r13 - 0x29b6)
                    << " b29b5=" << (int)ctx->mmu.read8(r13 - 0x29b5)
                    << " b4808=" << (int)ctx->mmu.read8(r13 - 0x4808)
                    << " ef=0x" << std::hex << ef
                    << " efB0=0x" << (ef ? ctx->mmu.read32(ef + 0xb0) : 0)
                    << " efB4=0x" << (ef ? ctx->mmu.read32(ef + 0xb4) : 0)
                    << " efB8=" << std::dec << (ef ? (int)ctx->mmu.read8(ef + 0xb8) : -1)
                    << " efBE=" << (ef ? (int)ctx->mmu.read8(ef + 0xbe) : -1)
                    << " ef9C=" << (ef ? (int)ctx->mmu.read32(ef + 0x9c) : -1)
                    << " ddflag=" << (int)ctx->mmu.read8(r13 - 0x2368)
                    << std::hex << " tok=0x" << ctx->mmu.read16(r13 - 0x29b8)
                    << " pe_sr=0x" << nwii::runtime::hw::g_pe_sr
                    << std::dec << "\n";

          
          std::cout << "  [VIwrap] hwp=0x" << std::hex
                    << ctx->mmu.read32(r13 - 0x4118) << " shp=0x"
                    << ctx->mmu.read32(r13 - 0x239c) << " sdkPre=0x"
                    << ctx->mmu.read32(r13 - 0x2348) << " wrapPre=0x"
                    << ctx->mmu.read32(r13 - 0x237c) << std::dec << "\n";
        }

        
        
        if ((tick % 300) == 0) {
          uint32_t cur = ctx->mmu.read32(0x800000E4);
          uint32_t th = ctx->mmu.read32(0x800000DC);
          int guard = 0;
          while (th >= 0x80000000u && th < 0x81800000u && guard++ < 16) {
          uint32_t q = 0x803540e0;
          std::cout << "Queue " << std::hex << q << ": msgArray=" << ctx->mmu.read32(q+16) << " count=" << ctx->mmu.read32(q+20) << " first=" << ctx->mmu.read32(q+24) << " used=" << ctx->mmu.read32(q+28) << "\n";

            uint16_t state = ctx->mmu.read16(th + 0x2C8);
            uint32_t prio = ctx->mmu.read32(th + 0x2D0);
            uint32_t wq = ctx->mmu.read32(th + 0x2DC);
            uint32_t srr0 = ctx->mmu.read32(th + 0x198);
            std::cout << "  [Thr] 0x" << std::hex << th << (th == cur ? "*" : " ")
                      << " st=" << std::dec << state << " pr=" << prio
                      << " wq=0x" << std::hex << wq << " srr0=0x" << srr0;
            if (wq >= 0x80000000u && wq < 0x81800000u) {
              std::cout << " wq[-2..5]:";
              for (int i = -2; i < 6; ++i)
                std::cout << " " << ctx->mmu.read32(wq + i * 4);
            }
            std::cout << std::dec << "\n";
            th = ctx->mmu.read32(th + 0x2FC);
          }
        }
      }
    }
  } else {
    
    std::vector<unsigned char> xfb_px;
    unsigned xfb_w = 0, xfb_h = 0;
    bool quit = false;

    // the presenting thread (see PresentLoop): the renderer's context moves to a hidden window
    std::thread present_thread;
    SDL_Window *render_window = nullptr;
    SDL_GLContext present_ctx = nullptr;
    if (!headless && gl_ctx && nwii_game_interp() && !std::getenv("NWII_NOPRESENTTHREAD")) {
      render_window = SDL_CreateWindow("Animal Parade Remarched (render)", 0, 0, 16, 16, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
      SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1);
      present_ctx = render_window ? SDL_GL_CreateContext(window) : nullptr;  // (current here now)
      if (present_ctx && SDL_GL_MakeCurrent(render_window, gl_ctx) == 0) {
        s_present_on = true;
        present_thread = std::thread(PresentLoop, window, present_ctx);
        std::cout << "[GL] presenting from its own thread" << std::endl;
      } else {
        std::cerr << "[GL] no presenting thread: " << SDL_GetError() << std::endl;
        SDL_GL_MakeCurrent(window, gl_ctx);
        if (present_ctx) SDL_GL_DeleteContext(present_ctx), present_ctx = nullptr;
        if (render_window) SDL_DestroyWindow(render_window), render_window = nullptr;
      }
    }

    while (!quit && ctx->is_running) {
      if (!headless) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
          if (e.type == SDL_QUIT) quit = true;
          if (nwii::runtime::ui::OverlayEvent(e)) continue;  // (F1, the right stick: the in-game menu)
          // the mouse wheel: the game's menus and its quick tool switch (hle/ap_menumouse.cpp)
          if (e.type == SDL_MOUSEWHEEL && !nwii::runtime::ui::OverlayOpen()) {
            extern void MenuMouseWheel(int);
            extern bool nwii_playcam_wheel(int);
            if (const int n = e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e.wheel.y : e.wheel.y; !nwii_playcam_wheel(n)) MenuMouseWheel(n);
          }
          // (SDL sends SDL_QUIT only when the last window closes; the presenting thread's
          // renderer keeps a hidden window open)
          if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_CLOSE &&
              window && e.window.windowID == SDL_GetWindowID(window))
            quit = true;
          // F9: 10-second performance capture into perf-captures/<date-time>/ (core/prof.cpp)
          if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_F9 && !e.key.repeat) {
            extern void nwii_perf_capture(double);
            nwii_perf_capture(10.0);
          }
          // F8: list every draw of the next frame (renderer_gl.cpp, as NWII_DUMPAT)
          if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_F8 && !e.key.repeat) {
            extern std::atomic<bool> g_dump_key;
            g_dump_key = true;
          }
          // F10: log how the next two frames' 2D is placed in widescreen (widescreen-dump.txt)
          if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_F10 && !e.key.repeat) {
            extern std::atomic<int> g_wide_dump;
            g_wide_dump = 2;
          }
          // F11: borderless fullscreen on/off
          if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_F11 && !e.key.repeat && window) {
            const bool fs = SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN_DESKTOP;
            SDL_SetWindowFullscreen(window, fs ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
          }
        }
      }

      {
        // NWII_F8AT=<s>: one F8 press (frame dump) at s seconds (tests)
        static const char *f8_at = std::getenv("NWII_F8AT");
        static const auto f8_t0 = std::chrono::steady_clock::now();
        static bool f8_done = false;
        if (f8_at && !f8_done &&
            std::chrono::duration<double>(std::chrono::steady_clock::now() - f8_t0).count() >= std::atof(f8_at)) {
          f8_done = true;
          SDL_Event f8{};
          f8.type = SDL_KEYDOWN;
          f8.key.keysym.sym = SDLK_F8;
          SDL_PushEvent(&f8);
        }
        // NWII_QUITAT=<s>: quit at s seconds, as closing the window does (tests)
        static const char *quit_at = std::getenv("NWII_QUITAT");
        if (quit_at && std::chrono::duration<double>(std::chrono::steady_clock::now() - f8_t0).count() >= std::atof(quit_at))
          quit = true;
        // NWII_MENUAT=<open s>:<close s>: F1 presses for the in-game menu (tests)
        static const char *menu_at = std::getenv("NWII_MENUAT");
        static const auto menu_t0 = std::chrono::steady_clock::now();
        static int menu_step = 0;
        if (menu_at && menu_step < 2) {
          const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - menu_t0).count();
          const double due = menu_step == 0 ? std::atof(menu_at) : std::atof(std::strchr(menu_at, ':') ? std::strchr(menu_at, ':') + 1 : "1e9");
          if (t >= due) {
            SDL_Event f1{};
            f1.type = SDL_KEYDOWN;
            f1.key.keysym.sym = SDLK_F1;
            SDL_PushEvent(&f1);
            ++menu_step;
          }
        }
      }
      nwii::runtime::input::InputManager::get().update();
      {
        // NWII_PERFAT=<s>: start the F9 performance capture at that many seconds (scripted tests);
        // NWII_PERFSECS=<s>: its length (default 10)
        static const double perf_secs = std::getenv("NWII_PERFSECS") ? std::atof(std::getenv("NWII_PERFSECS")) : 10.0;
        static const double perf_at = std::getenv("NWII_PERFAT") ? std::atof(std::getenv("NWII_PERFAT")) : -1;
        static const auto perf_t0 = std::chrono::steady_clock::now();
        static bool perf_done = false;
        if (perf_at >= 0 && !perf_done &&
            std::chrono::duration<double>(std::chrono::steady_clock::now() - perf_t0).count() >= perf_at) {
          perf_done = true;
          extern void nwii_perf_capture(double);
          nwii_perf_capture(perf_secs);
        }
      }
      if (NWII_ENV_FLAG("NWII_LOOPLOG")) {
        // NWII_LOOPLOG=1: report main-loop passes slower than 100 ms
        static auto prev = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - prev).count();
        if (ms > 100) std::printf("[LOOP] pass took %lld ms\n", (long long)ms);
        prev = now;
      }

      if (!headless) {
        extern int nwii_efb_scale();
        glBindFramebuffer(GL_FRAMEBUFFER, efb_fbo);
        glViewport(0, 0, 640 * nwii_efb_scale(), 480 * nwii_efb_scale());
      }

      extern void GX_GetXfb(uint32_t*, unsigned*, unsigned*, unsigned*);
      uint32_t xfb_addr; unsigned xw, xh, xstride;
      GX_GetXfb(&xfb_addr, &xw, &xh, &xstride);
      if (nwii::runtime::hw::g_vi_top_field_base != 0) {
        xfb_addr = nwii::runtime::hw::g_vi_top_field_base;
      }

      if (xfb_addr && xw && xh && xw <= 720 && xh <= 576 && std::getenv("NWII_XFB") && !headless) {
        xfb_px.resize((size_t)xw * xh * 4);
        auto clamp8 = [](float v) -> unsigned char { return (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v); };
        for (unsigned y = 0; y < xh; ++y) {
          uint32_t row = (xfb_addr | 0x80000000u) + (uint32_t)y * xstride;
          for (unsigned x = 0; x < xw; x += 2) {
            uint8_t y0 = ctx->mmu.read8(row + x * 2 + 0);
            uint8_t cb = ctx->mmu.read8(row + x * 2 + 1);
            uint8_t y1 = ctx->mmu.read8(row + x * 2 + 2);
            uint8_t cr = ctx->mmu.read8(row + x * 2 + 3);
            float fcb = (float)cb - 128.0f, fcr = (float)cr - 128.0f;
            for (int k = 0; k < 2; ++k) {
              float yy = (float)(k ? y1 : y0);
              size_t p = ((size_t)y * xw + x + k) * 4;
              if (x + (unsigned)k >= xw) break;
              xfb_px[p + 0] = clamp8(yy + 1.371f * fcr);
              xfb_px[p + 1] = clamp8(yy - 0.336f * fcb - 0.698f * fcr);
              xfb_px[p + 2] = clamp8(yy + 1.732f * fcb);
              xfb_px[p + 3] = 255;
            }
          }
        }
        glBindTexture(GL_TEXTURE_2D, xfb_tex);
        if (xw != xfb_w || xh != xfb_h) {
          glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, xw, xh, 0, GL_RGBA, GL_UNSIGNED_BYTE, xfb_px.data());
          xfb_w = xw; xfb_h = xh;
        } else {
          glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, xw, xh, GL_RGBA, GL_UNSIGNED_BYTE, xfb_px.data());
        }
      }

      extern void ProcessGXFifo();
      ProcessGXFifo();

      // NWII_PRESENTONXFB=1 (experiment): present only when the game has
      // copied out a new frame (or after 50 ms) and drain the FIFO every
      // 250 us in between, instead of once per vsync'd pass. Tested
      // 2026-10-21 and made flicker worse (stray hay polygons over the boy in
      // the wagon scene, floor through clothes in the house), so it is off:
      // reading guest RAM sooner exposes more half-written vertex data, not
      // less. Kept for the investigation.
      if (!headless) {
        static const bool every = std::getenv("NWII_PRESENTONXFB") == nullptr;
        extern uint64_t nwii_xfb_copies();
        static uint64_t presented = 0;
        static auto last_present = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        const uint64_t copies = nwii_xfb_copies();
        if (!every && copies == presented && now - last_present < std::chrono::milliseconds(50)) {
          FeedAudio(audio_dev);
          nwii::runtime::host::SleepUs(250);
          continue;
        }
        presented = copies;
        last_present = now;
      }

      if (!headless) {
        static auto t0 = std::chrono::steady_clock::now();
        static int stat_n = 0;
        auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::seconds>(now - t0).count() >=
            5) {
          t0 = now;
          extern uint64_t g_stat_frames, g_stat_draws;
          extern std::atomic<uint64_t> g_stat_parse_us;
          extern uint64_t g_stat_render_us;
          extern uint64_t nwii_stat_hash0(), nwii_stat_shaders();
          std::vector<unsigned char> p(640 * 480 * 4);
          extern void nwii_read_efb_pixels(int, int, int, int, GLenum, void *);
          glBindFramebuffer(GL_READ_FRAMEBUFFER, efb_fbo);
          nwii_read_efb_pixels(0, 0, 640, 480, GL_RGBA, p.data());
          glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
          size_t nonblack = 0;
          for (size_t i = 0; i < p.size(); i += 4)
            if (p[i] | p[i + 1] | p[i + 2])
              ++nonblack;
          std::cout << std::dec << "[STAT] " << ++stat_n * 5 << "s frames=" << std::dec
                    << g_stat_frames << " ginst="
                    << (nwii::runtime::g_ctx_ptr ? nwii::runtime::g_ctx_ptr->inst_count : 0)
                    << " draws=" << g_stat_draws
                    << " parse_ms=" << g_stat_parse_us / 1000
                    << " render_ms=" << g_stat_render_us / 1000
                    << " efb_nonblack=" << nonblack << "/307200"
                    << " shaders=" << nwii_stat_shaders() << " hash0=0x"
                    << std::hex << nwii_stat_hash0();
          g_stat_parse_us = 0;
          g_stat_render_us = 0;

          std::cout << " E0..E7=";
          for (int i = 0xE0; i <= 0xE7; ++i)
            std::cout << nwii::runtime::gx::g_state.bp[i] << ",";

          
          std::cout << std::dec << " projType="
                    << nwii::runtime::gx::g_state.projType
                    << " projSet=" << (int)nwii::runtime::gx::g_state.projSet
                    << " proj=";
          for (int i = 0; i < 6; ++i)
            std::cout << nwii::runtime::gx::g_state.projection[i] << ",";

          
          uint32_t base = nwii::runtime::gx::g_state.texStages[0].base_addr;
          uint32_t toff = nwii::runtime::gx::g_state.texStages[0].tlut_offset;
          uint32_t tex_nz = 0, tlut_nz = 0;
          if (nwii::runtime::g_ctx_ptr) {
            for (uint32_t i = 0; i < 2048; ++i)
              if (nwii::runtime::g_ctx_ptr->mmu.read8(base + i))
                ++tex_nz;
          }
          for (uint32_t i = 0; i < 512; ++i) {
            uint32_t idx = toff + i;
            if (idx < sizeof(nwii::runtime::gx::g_state.tlutMem) &&
                nwii::runtime::gx::g_state.tlutMem[idx])
              ++tlut_nz;
          }
          std::cout << " tex0=" << std::hex << base << std::dec << "/"
                    << nwii::runtime::gx::g_state.texStages[0].width << "x"
                    << nwii::runtime::gx::g_state.texStages[0].height << "/f"
                    << (int)nwii::runtime::gx::g_state.texStages[0].format
                    << " texnz=" << tex_nz << "/2048 tlutnz=" << tlut_nz << "/512"
                    << std::endl;
        }
      }

      if (s_present_on) nwii::runtime::host::SleepUs(500);  // (drawing only)
      if (!headless && !s_present_on) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        int draw_w = 0, draw_h = 0;
        SDL_GL_GetDrawableSize(window, &draw_w, &draw_h);
        glViewport(0, 0, draw_w, draw_h);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);

        // Present the last frame the game copied out to its XFB (captured by
        // the renderer at copy time), scaled to the window as the video
        // interface does. Before the first XFB copy, fall back to the EFB.
        extern GLuint nwii_display_fbo(unsigned *, unsigned *);
        unsigned disp_w = 0, disp_h = 0;
        GLuint disp_fbo = std::getenv("NWII_SHOWEFB") ? 0 : nwii_display_fbo(&disp_w, &disp_h);
        if (disp_fbo) {
          // Finished frames are shown on a schedule (a small jitter buffer): the next game frame
          // takes the screen at the later of its arrival and one game frame (`per` refreshes)
          // after the current one did. A frame finished a few ms later than usual used to reach
          // the screen a refresh late (41 ms, then a 25 ms catch-up: jitter in town); now it moves
          // the schedule a refresh later once, and the frames after it keep an even rhythm. When
          // frames have all arrived at least a refresh early for 10 s, the schedule moves back.
          // With frame interpolation the first half of each frame's refreshes show its
          // in-between frame (halfway back to the previous one), the rest the frame itself.
          extern uint64_t nwii_xfb_copies();
          extern GLuint nwii_display_frame(uint64_t, bool, unsigned *, unsigned *);
          extern void nwii_perf_present(double, uint64_t, bool);
          static uint64_t swaps = 0, seen = 0, cur_start = 0, last_arrival = 0;
          static int64_t cur = -1;
          static std::deque<std::pair<uint64_t, uint64_t>> arrived;  // (frame, swap it arrived at)
          static double per = 4.0;  // refreshes per game frame, smoothed
          static int early = 0;     // frames in a row that arrived at least a refresh early
          ++swaps;
          for (const uint64_t copies = nwii_xfb_copies(); seen < copies; ++seen) {
            if (last_arrival && swaps - last_arrival >= 1 && swaps - last_arrival <= 12)
              per += 0.05 * ((double)(swaps - last_arrival) - per);
            last_arrival = swaps;
            arrived.push_back({seen, swaps});
          }
          // With the game's own in-between frames (hle/ap_gameinterp.cpp) every copy is a picture
          // for one retrace: the display's refreshes per retrace (2 on a 120 Hz display), shown in
          // turn. Pictures finish in pairs (the in-between and the real one), so the estimate
          // below settled near twice that and the catch-up (more than 2 waiting) dropped the
          // in-between ones; here a picture is dropped only when more than 3 wait (a stall).
          extern bool nwii_game_interp();
          const bool own_frames = nwii_game_interp() && g_vi_refreshes > 0;
          // (four pictures a tick: two a retrace, each for half its refreshes)
          if (own_frames) per = std::max(1.0, g_vi_refreshes * 2.0 / nwii_game_pictures());
          const uint64_t per_i = (uint64_t)std::max(1L, std::lround(per));
          if (own_frames) {
            // (timed, not counted in passes: drawing two pictures can make a pass span two refreshes
            // of a 120 Hz display; the next picture is due half a refresh early)
            static auto shown_at = std::chrono::steady_clock::now();
            const auto now = std::chrono::steady_clock::now();
            const double due = (per_i - 0.5) / (60.0 * g_vi_refreshes);
            while (arrived.size() > (size_t)nwii_game_pictures() + 1) arrived.pop_front();
            if (!arrived.empty() && (cur < 0 || std::chrono::duration<double>(now - shown_at).count() >= due)) {
              cur = (int64_t)arrived.front().first, cur_start = swaps;
              arrived.pop_front();
              shown_at = now;
            }
          } else {
          // behind by two frames (a stall; the ring would overwrite the one on screen): skip ahead
          while (arrived.size() > 2) arrived.pop_front();
          if (arrived.size() == 2) {
            cur = (int64_t)arrived.front().first, cur_start = swaps;
            arrived.pop_front();
          } else if (cur < 0 && !arrived.empty()) {
            cur = (int64_t)arrived.front().first, cur_start = swaps;
            arrived.pop_front();
          } else if (!arrived.empty()) {
            const uint64_t due = cur_start + per_i - (early >= 300 ? 1 : 0);
            const uint64_t at = arrived.front().second;
            if (swaps >= std::max(at, due)) {
              if (early >= 300) early = 0;  // moved back a refresh
              else early = at + 1 <= due ? early + 1 : 0;
              cur = (int64_t)arrived.front().first, cur_start = swaps;
              arrived.pop_front();
            }
          }
          }
          const bool want_mid = nwii_interp_on() && swaps - cur_start < std::max<uint64_t>(1, per_i / 2);
          unsigned fw = 0, fh = 0;
          GLuint f = cur >= 0 ? nwii_display_frame((uint64_t)cur, want_mid, &fw, &fh) : 0;
          const bool mid = f && want_mid;
          if (!f && cur >= 0) f = nwii_display_frame((uint64_t)cur, false, &fw, &fh);
          if (f) disp_fbo = f, disp_w = fw, disp_h = fh;
          static const bool ip_log = std::getenv("NWII_INTERPLOG") != nullptr;
          if (ip_log)
            printf("[PRESENT] frame=%lld k=%llu per=%.2f %s\n", (long long)cur,
                   (unsigned long long)(swaps - cur_start), per, mid ? "mid" : "real");
          static const auto t0 = std::chrono::steady_clock::now();
          nwii_perf_present(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(),
                            (uint64_t)std::max<int64_t>(cur, 0), mid);
        }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, disp_fbo ? disp_fbo : efb_fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        const GLint src_w = disp_fbo ? (GLint)disp_w : 640;
        const GLint src_h = disp_fbo ? (GLint)disp_h
                            : (xh > 0 && xh <= 480) ? (GLint)xh : 480;
        extern int nwii_efb_scale();
        extern int nwii_display_scale();
        const GLint S = disp_fbo ? nwii_display_scale() : nwii_efb_scale();  // (the display pictures D x, the EFB S x 640x480)
        // the picture keeps its shape (4:3, or 16:9 with widescreen) with black bars around it
        extern bool nwii_widescreen();
        const double aspect = nwii_widescreen() ? 16.0 / 9.0 : 4.0 / 3.0;
        GLint vw = draw_w, vh = draw_h;
        if ((double)draw_w / draw_h > aspect) vw = (GLint)std::lround(draw_h * aspect);
        else vh = (GLint)std::lround(draw_w / aspect);
        const GLint vx = (draw_w - vw) / 2, vy = (draw_h - vh) / 2;
        glBlitFramebuffer(0, (480 - src_h) * S, src_w * S, 480 * S, vx, vy, vx + vw, vy + vh,
                          GL_COLOR_BUFFER_BIT, GL_LINEAR);

        if (const char *shot_pfx = std::getenv("NWII_SCREENSHOT")) {
          static int shot_frame = 0;
          if ((++shot_frame % 300) == 0) {
            std::vector<unsigned char> px(640 * 480 * 4);
            extern void nwii_read_efb_pixels(int, int, int, int, GLenum, void *);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, efb_fbo);
            nwii_read_efb_pixels(0, 0, 640, 480, GL_RGBA, px.data());
            std::vector<unsigned char> flip(px.size());
            for (int y = 0; y < 480; ++y)
              std::memcpy(&flip[(size_t)y * 640 * 4],
                          &px[(size_t)(479 - y) * 640 * 4], 640 * 4);
            SDL_Surface *s = SDL_CreateRGBSurfaceFrom(
                flip.data(), 640, 480, 32, 640 * 4, 0x000000FF, 0x0000FF00,
                0x00FF0000, 0xFF000000);
            if (s) {
              std::string p = std::string(shot_pfx) + "_" +
                              std::to_string(shot_frame) + ".bmp";
              SDL_SaveBMP(s, p.c_str());
              SDL_FreeSurface(s);
            }
            glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
          }
        }

        nwii::runtime::ui::OverlayDraw(window);  // (the in-game menu, when open)
        SwapPaced(window);
        FakeVsync();
        ViLockAfterSwap(window);
      }

      FeedAudio(audio_dev);
#ifdef _WIN32
      {  // (the log's buffer: see the start of main)
        static auto last_flush = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        if (now - last_flush > std::chrono::milliseconds(200)) std::fflush(stdout), last_flush = now;
      }
#endif

      // The 60 Hz retrace comes from the timebase scheduler (ios.cpp). Raising
      // it per host frame too gave extra retraces at the monitor's refresh
      // rate and sped the game up. NWII_HOSTVBLANK=1 restores that.
      static const bool host_vblank = std::getenv("NWII_HOSTVBLANK") != nullptr;
      if (host_vblank || headless) ctx->vblank_pending = true;
      if (headless) std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }

    // The game's thread stops first: it may be drawing, playing sound or using the window, all
    // closed below (on Windows closing them under it crashed on every quit). A thread that doesn't
    // stop in 3 s (waiting for something that won't come) is left: the program ends without the
    // rest, as the system would close all of it anyway.
    ctx->is_running = false;
    ctx->pc = 0;
    for (int i = 0; i < 300 && !g_cpu_done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (!g_cpu_done) {
      std::cout << "[Thread] the game's thread didn't stop: ending without cleaning up" << std::endl;
      std::fflush(nullptr);
      nwii::runtime::host::DrainLog();
      std::_Exit(0);
    }
    if (cpu_thread.joinable()) cpu_thread.join();
#ifdef _WIN32
    // Nothing is left to save: closing the rest one by one (the presenting thread, the GL contexts,
    // SDL) hung under Wine for minutes, and Windows closes all of it with the program anyway.
    std::fflush(nullptr);
    nwii::runtime::host::DrainLog();
    std::_Exit(0);
#endif
    if (present_thread.joinable()) {
      s_present_stop = true;
      present_thread.join();
      SDL_GL_DeleteContext(present_ctx);
      SDL_DestroyWindow(render_window);
    }
    if (!headless) {
      extern void GX_StopParseThread();
      GX_StopParseThread();
      if (audio_dev > 0) SDL_CloseAudioDevice(audio_dev);
      SDL_GL_DeleteContext(gl_ctx);
      SDL_DestroyWindow(window);
      SDL_Quit();
    }
  }

  ctx->is_running = false;
  ctx->pc = 0; 
  if (cpu_thread.joinable())
    cpu_thread.join();

  nwii::runtime::shutdown();
  return 0;
}