// Built-in sampling profiler (Linux x86-64), for when perf isn't available. (Elsewhere - Windows -
// the captures below keep their frame times, presents and events, without CPU samples.)
//   NWII_PROF=<start seconds>  NWII_PROF_SECS=<duration, default 20>
// A SIGPROF timer fires about 1000 times per CPU-second; each sample records
// the host instruction pointer, the thread id and the guest PC. When the window
// ends, prof_samples.txt (tid host_ip guest_pc per line) and prof_maps.txt
// (a copy of /proc/self/maps, to undo PIE relocation) are written to the
// working directory. NWII_PROF_STACKS=1 also records each sample's callers (up to 8 return
// addresses, via the unwinder) as extra columns, to see who calls memcpy or malloc.
#include "runtime/cpu_context.h"
#include "runtime/ui.h"
#ifdef __linux__
#include <execinfo.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <ucontext.h>
#include <unistd.h>
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <ctime>
#include <string>
#include <mutex>
#include <filesystem>
#include <deque>
#include <vector>
#include <algorithm>
#include "runtime/config.h"

namespace nwii::runtime {
extern CPUContext *g_ctx_ptr;
}

namespace {

constexpr size_t kMax = 1 << 20;
struct Sample {
  uint64_t ip;
  uint32_t tid;
  uint32_t guest_pc;
};
Sample g_samples[kMax];
constexpr size_t kStackMax = 1 << 18, kDepth = 8;
uint64_t g_stacks[kStackMax][kDepth];  // callers of sample i (i < kStackMax), with NWII_PROF_STACKS
bool g_want_stacks = false;
std::atomic<size_t> g_count{0};
std::atomic<bool> g_on{false};
// hitch capture (below): every sample also goes into a ring of the last few seconds, with its time
struct TSample { uint64_t ns; uint64_t ip; uint32_t tid; uint32_t guest_pc; };
constexpr size_t kRing = 1 << 15;  // (~8 s at the rate the busy threads give)
TSample g_ring[kRing];
std::atomic<uint64_t> g_ring_n{0};
std::atomic<bool> g_hitch_on{false};

#ifdef __linux__
void on_prof(int, siginfo_t *, void *uc_void) {
  if (g_hitch_on.load(std::memory_order_relaxed)) {
    TSample &s = g_ring[g_ring_n.fetch_add(1, std::memory_order_relaxed) & (kRing - 1)];
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    s.ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    s.ip = (uint64_t)static_cast<ucontext_t *>(uc_void)->uc_mcontext.gregs[REG_RIP];
    s.tid = (uint32_t)syscall(SYS_gettid);
    auto *c = nwii::runtime::g_ctx_ptr;
    s.guest_pc = c ? c->pc : 0;
  }
  if (!g_on.load(std::memory_order_relaxed)) return;
  const size_t i = g_count.fetch_add(1, std::memory_order_relaxed);
  if (i >= kMax) return;
  auto *uc = static_cast<ucontext_t *>(uc_void);
  g_samples[i].ip = (uint64_t)uc->uc_mcontext.gregs[REG_RIP];
  g_samples[i].tid = (uint32_t)syscall(SYS_gettid);
  auto *ctx = nwii::runtime::g_ctx_ptr;
  g_samples[i].guest_pc = ctx ? ctx->pc : 0;
  if (g_want_stacks && i < kStackMax) {
    void *buf[kDepth + 3];
    const int n = backtrace(buf, kDepth + 3);  // [0] this handler, [1] the signal trampoline
    for (size_t k = 0; k < kDepth; ++k) g_stacks[i][k] = (int)k + 2 < n ? (uint64_t)buf[k + 2] : 0;
  }
}

void set_timer(bool on) {
  on = on || g_hitch_on.load();  // (the hitch capture keeps it running)
  itimerval t{};
  if (on) t.it_interval.tv_usec = t.it_value.tv_usec = 1000;
  setitimer(ITIMER_PROF, &t, nullptr);
}
#else
void set_timer(bool) {}  // (no CPU samples)
#endif

} // namespace

namespace {

void install_handler() {
#ifdef __linux__
  static bool done = false;
  if (done) return;
  done = true;
  g_want_stacks = std::getenv("NWII_PROF_STACKS") != nullptr;
  if (g_want_stacks) {  // (the first backtrace loads the unwinder: not in a signal handler)
    void *warm[4];
    backtrace(warm, 4);
  }
  struct sigaction sa{};
  sa.sa_sigaction = on_prof;
  sa.sa_flags = SA_SIGINFO | SA_RESTART;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGPROF, &sa, nullptr);
#endif
}

std::atomic<bool> g_busy{false};

// Samples for `dur` seconds, then writes prof_samples.txt and prof_maps.txt into `dir`.
void sample_for(double dur, const std::string &dir) {
  g_count = 0;
  g_on = true;
  set_timer(true);
  std::this_thread::sleep_for(std::chrono::duration<double>(dur));
  set_timer(false);
  g_on = false;
  const size_t n = std::min(g_count.load(), kMax);
  if (FILE *f = std::fopen((dir + "prof_samples.txt").c_str(), "w")) {
    for (size_t i = 0; i < n; i++) {
      std::fprintf(f, "%u %llx %x", g_samples[i].tid,
                   (unsigned long long)g_samples[i].ip, g_samples[i].guest_pc);
      if (g_want_stacks && i < kStackMax)
        for (size_t k = 0; k < kDepth && g_stacks[i][k]; ++k) std::fprintf(f, " %llx", (unsigned long long)g_stacks[i][k]);
      std::fprintf(f, "\n");
    }
    std::fclose(f);
  }
  if (FILE *in = std::fopen("/proc/self/maps", "r")) {
    if (FILE *out = std::fopen((dir + "prof_maps.txt").c_str(), "w")) {
      char buf[4096];
      size_t r;
      while ((r = std::fread(buf, 1, sizeof buf, in)) > 0) std::fwrite(buf, 1, r, out);
      std::fclose(out);
    }
    std::fclose(in);
  }
  std::fprintf(stderr, "[PROF] wrote %zu samples\n", n);
}

// Per-frame log of a capture (perf-captures/.../frames.txt), written by the renderer.
std::mutex g_frames_mtx;
FILE *g_frames = nullptr;
FILE *g_presents = nullptr;  // presents.txt: what each window present showed
std::string g_shot_path;
std::atomic<bool> g_shot_pending{false};

} // namespace

void nwii_prof_init() {
  const char *start = std::getenv("NWII_PROF");
  if (!start) return;
  const double t0 = std::atof(start);
  const char *dur_env = std::getenv("NWII_PROF_SECS");
  const double dur = dur_env ? std::atof(dur_env) : 20.0;
  install_handler();
  std::thread([t0, dur] {
    std::this_thread::sleep_for(std::chrono::duration<double>(t0));
    std::fprintf(stderr, "[PROF] sampling for %.0f s\n", dur);
    g_busy = true;
    sample_for(dur, "");
    g_busy = false;
  }).detach();
}

// F9 (core/main.cpp): a performance capture of the next `secs` seconds wherever the player is,
// into perf-captures/<date-time>/ under the working directory: the CPU profile (as NWII_PROF),
// frames.txt (one line per finished frame: time, draws, renderer parse+decode and draw
// microseconds since the previous frame) and shot.ppm (the screen when it started).
void nwii_perf_capture(double secs) {
  if (g_busy.exchange(true)) return;
  install_handler();
  char stamp[32];
  const std::time_t now = std::time(nullptr);
  std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", std::localtime(&now));
  const std::string dir = std::string("perf-captures/") + stamp + "/";
  std::filesystem::create_directories(dir);
  {
    std::lock_guard<std::mutex> lk(g_frames_mtx);
    g_frames = std::fopen((dir + "frames.txt").c_str(), "w");
    if (g_frames) std::fprintf(g_frames, "# time_s draws parse_us render_us\n");
    g_presents = std::fopen((dir + "presents.txt").c_str(), "w");
    if (g_presents) std::fprintf(g_presents, "# time_s frame kind(m=in-between r=real)\n");
  }
  g_shot_path = dir + "shot.ppm";
  g_shot_pending = true;
  std::fprintf(stderr, "[PERF] capturing %.0f s into %s\n", secs, dir.c_str());
  std::thread([secs, dir] {
    sample_for(secs, dir);
    {
      std::lock_guard<std::mutex> lk(g_frames_mtx);
      if (g_frames) std::fclose(g_frames);
      g_frames = nullptr;
      if (g_presents) std::fclose(g_presents);
      g_presents = nullptr;
    }
    std::fprintf(stderr, "[PERF] capture done: %s\n", dir.c_str());
    g_busy = false;
  }).detach();
}

// Hitch capture ([system] hitch_capture = true; NWII_HITCHCAP=1, or =<ms> for the threshold):
// the last seconds are kept all the time - finished frames, what each present showed, events
// (file reads, shader compiles, HD textures loaded, late game ticks) and CPU samples - and when a
// picture stays on screen for longer than [system] hitch_ms (60) and 2.5 times the usual, they
// are saved, with 2 s after it, into perf-captures/hitch-<date-time>/: frames.txt, presents.txt
// (as an F9 capture, times in seconds from the window's start; the hitch at hitch.txt's time),
// events.txt, prof_samples.txt + prof_times.txt (each sample's time) and prof_maps.txt, and
// shot.ppm (the picture after it). Not in the first 20 s, at most one every 15 s, 30 a run.
namespace {
struct HFrame { double t; unsigned draws; uint64_t parse_us, render_us; };
struct HPresent { double t; uint64_t frame; bool mid; };
struct HEvent { double t; std::string what; };
std::mutex g_h_mtx;
std::deque<HFrame> g_h_frames;
std::deque<HPresent> g_h_presents;
std::deque<HEvent> g_h_events;
double g_h_ms = 60;
constexpr double kKeep = 10.0;  // seconds kept
double HNow() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
template <class D> void Trim(D &d, double now) {
  while (!d.empty() && d.front().t < now - kKeep) d.pop_front();
}
void HitchSave(double at, double held_ms);
}  // namespace

bool nwii_hitch_on() { return g_hitch_on.load(std::memory_order_relaxed); }
void nwii_hitch_event(const std::string &what) {
  if (!g_hitch_on.load(std::memory_order_relaxed)) return;
  const double now = HNow();
  std::lock_guard<std::mutex> lk(g_h_mtx);
  g_h_events.push_back({now, what});
  Trim(g_h_events, now);
}

void nwii_hitch_init() {
  const char *e = std::getenv("NWII_HITCHCAP");
  const auto &c = nwii::runtime::Config::get();
  const bool on = e ? std::atoi(e) != 0 : c.hitch_capture;
  if (!on) return;
  g_h_ms = e && std::atoi(e) > 1 ? std::atoi(e) : c.hitch_ms;
  install_handler();
  g_hitch_on = true;
  set_timer(true);
  std::fprintf(stderr, "[HITCH] capturing hitches over %.0f ms into perf-captures/hitch-*\n", g_h_ms);
}

namespace {
void HitchPresent(uint64_t frame, bool mid) {
  const double now = HNow();
  static const double start = now;
  static uint64_t last_frame = ~0ull;
  static double last_change = 0, usual = 1.0 / 60, armed_at = 0;
  static int saved = 0;
  {
    std::lock_guard<std::mutex> lk(g_h_mtx);
    g_h_presents.push_back({now, frame, mid});
    Trim(g_h_presents, now);
  }
  // (the in-game menu pauses the game: a picture held while it was open isn't a hitch)
  static bool menu = false;
  menu |= nwii::runtime::ui::OverlayOpen();
  if (frame == last_frame) return;
  last_frame = frame;
  const bool paused = menu;
  menu = false;
  if (last_change > 0) {
    const double gap = now - last_change;
    if (!paused && gap * 1000 > g_h_ms && gap > 2.5 * usual && now - start > 20 && now >= armed_at && saved < 30) {
      ++saved;
      armed_at = now + 15;
      HitchSave(last_change, gap * 1000);
    }
    usual += 0.05 * (std::min(gap, 0.1) - usual);
  }
  last_change = now;
}

void HitchSave(double at, double held_ms) {
  char stamp[32];
  const std::time_t wall = std::time(nullptr);
  std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", std::localtime(&wall));
  const std::string dir = std::string("perf-captures/hitch-") + stamp + "/";
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  if (ec) return;
  g_shot_path = dir + "shot.ppm";
  g_shot_pending = true;
  std::fprintf(stderr, "[HITCH] a picture held %.0f ms: saving %s\n", held_ms, dir.c_str());
  std::thread([dir, at, held_ms] {
    std::this_thread::sleep_for(std::chrono::seconds(2));
    std::vector<HFrame> fr;
    std::vector<HPresent> pr;
    std::vector<HEvent> ev;
    {
      std::lock_guard<std::mutex> lk(g_h_mtx);
      fr.assign(g_h_frames.begin(), g_h_frames.end());
      pr.assign(g_h_presents.begin(), g_h_presents.end());
      ev.assign(g_h_events.begin(), g_h_events.end());
    }
    const double t0 = !pr.empty() ? pr.front().t : at - kKeep;
    if (FILE *f = std::fopen((dir + "hitch.txt").c_str(), "w")) {
      std::fprintf(f, "picture held %.1f ms from t=%.4f s (times are seconds from the window's start)\n", held_ms, at - t0);
      std::fclose(f);
    }
    if (FILE *f = std::fopen((dir + "frames.txt").c_str(), "w")) {
      std::fprintf(f, "# time_s draws parse_us render_us\n");
      for (const auto &x : fr) std::fprintf(f, "%.4f %u %llu %llu\n", x.t - t0, x.draws, (unsigned long long)x.parse_us, (unsigned long long)x.render_us);
      std::fclose(f);
    }
    if (FILE *f = std::fopen((dir + "presents.txt").c_str(), "w")) {
      std::fprintf(f, "# time_s frame kind(m=in-between r=real)\n");
      for (const auto &x : pr) std::fprintf(f, "%.4f %llu %c\n", x.t - t0, (unsigned long long)x.frame, x.mid ? 'm' : 'r');
      std::fclose(f);
    }
    if (FILE *f = std::fopen((dir + "events.txt").c_str(), "w")) {
      std::fprintf(f, "# time_s event\n");
      for (const auto &x : ev) std::fprintf(f, "%.4f %s\n", x.t - t0, x.what.c_str());
      std::fclose(f);
    }
    // the samples of the window (the ring wraps: the oldest ones may be gone)
    const uint64_t n = g_ring_n.load(), first = n > kRing ? n - kRing : 0;
    const uint64_t lo_ns = (uint64_t)(t0 * 1e9);
    FILE *fs = std::fopen((dir + "prof_samples.txt").c_str(), "w"), *ft = std::fopen((dir + "prof_times.txt").c_str(), "w");
    size_t kept = 0;
    for (uint64_t i = first; i < n && fs && ft; ++i) {
      const TSample s = g_ring[i & (kRing - 1)];
      if (s.ns < lo_ns) continue;
      std::fprintf(fs, "%u %llx %x\n", s.tid, (unsigned long long)s.ip, s.guest_pc);
      std::fprintf(ft, "%.4f\n", s.ns / 1e9 - t0);
      ++kept;
    }
    if (fs) std::fclose(fs);
    if (ft) std::fclose(ft);
    if (FILE *in = std::fopen("/proc/self/maps", "r")) {
      if (FILE *out = std::fopen((dir + "prof_maps.txt").c_str(), "w")) {
        char buf[4096];
        size_t r;
        while ((r = std::fread(buf, 1, sizeof buf, in)) > 0) std::fwrite(buf, 1, r, out);
        std::fclose(out);
      }
      std::fclose(in);
    }
    std::fprintf(stderr, "[HITCH] saved %s (%zu samples)\n", dir.c_str(), kept);
  }).detach();
}
}  // namespace

// renderer: called at each finished frame (XFB copy)
void nwii_perf_frame(double t, unsigned draws, uint64_t parse_us, uint64_t render_us) {
  if (g_hitch_on.load(std::memory_order_relaxed)) {
    const double now = HNow();
    std::lock_guard<std::mutex> lk(g_h_mtx);
    g_h_frames.push_back({now, draws, parse_us, render_us});
    Trim(g_h_frames, now);
  }
  std::lock_guard<std::mutex> lk(g_frames_mtx);
  if (g_frames)
    std::fprintf(g_frames, "%.4f %u %llu %llu\n", t, draws, (unsigned long long)parse_us,
                 (unsigned long long)render_us);
}

// The frame rate counter (ui/menus.cpp, Interface tab): pictures shown a second (a picture shown again
// at the next refresh isn't counted), the game's ticks a second (30 at full speed; the other pictures are
// smoothing's in-between ones) and the longest a picture stayed on screen, over the last half second.
uint64_t nwii_game_frames();  // hle/ap_gameinterp.cpp: the game's ticks so far
namespace {
std::mutex g_rate_mu;
struct Rates {
  std::chrono::steady_clock::time_point t0, last;
  bool started = false;
  int shown = 0;
  uint64_t ticks0 = 0;
  double worst = 0;
  uint64_t frame = ~0ull;
  bool mid = false;
  double r_shown = 0, r_game = 0, r_worst = 0;
} g_rates;
void CountPresent(uint64_t frame, bool mid) {
  const auto now = std::chrono::steady_clock::now();
  std::lock_guard<std::mutex> lk(g_rate_mu);
  Rates &r = g_rates;
  if (r.started && frame == r.frame && mid == r.mid) return;  // (the same picture again)
  if (!r.started) r.started = true, r.t0 = now, r.last = now, r.ticks0 = nwii_game_frames();
  r.worst = std::max(r.worst, std::chrono::duration<double>(now - r.last).count());
  ++r.shown;
  r.frame = frame, r.mid = mid, r.last = now;
  const double span = std::chrono::duration<double>(now - r.t0).count();
  if (span >= 0.5) {
    const uint64_t ticks = nwii_game_frames();
    r.r_shown = r.shown / span, r.r_game = (double)(ticks - r.ticks0) / span, r.r_worst = r.worst * 1000;
    r.shown = 0, r.ticks0 = ticks, r.worst = 0, r.t0 = now;
  }
}
}  // namespace

// (the counter's numbers; false before the first half second)
bool nwii_perf_rates(double *shown, double *game, double *worst_ms) {
  std::lock_guard<std::mutex> lk(g_rate_mu);
  *shown = g_rates.r_shown, *game = g_rates.r_game, *worst_ms = g_rates.r_worst;
  // (nothing shown for a while - a loading screen: what has passed counts)
  if (g_rates.started) {
    const double held = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_rates.last).count();
    if (held > 0.5) *shown = *game = 0, *worst_ms = std::max(*worst_ms, held * 1000);
  }
  return g_rates.r_shown > 0 || *worst_ms > 0;
}

// window loop: one line per present during a capture (which game frame, in-between or real)
void nwii_perf_present(double t, uint64_t frame, bool mid) {
  CountPresent(frame, mid);
  if (g_hitch_on.load(std::memory_order_relaxed)) HitchPresent(frame, mid);
  std::lock_guard<std::mutex> lk(g_frames_mtx);
  if (g_presents) std::fprintf(g_presents, "%.4f %llu %c\n", t, (unsigned long long)frame, mid ? 'm' : 'r');
}

// renderer: the screenshot path when a capture just started (once), else empty
std::string nwii_perf_take_shot() {
  return g_shot_pending.exchange(false) ? g_shot_path : std::string();
}

// no more samples (core/main.cpp, before the game's state is freed)
void nwii_prof_stop() { g_hitch_on.store(false), g_on.store(false); }
