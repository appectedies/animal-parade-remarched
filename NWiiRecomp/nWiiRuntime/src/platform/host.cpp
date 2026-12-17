// include/runtime/host.h: the player's folders, other programs, restarting (Linux and Windows).
#include "runtime/host.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>
#include <algorithm>
#include <chrono>
#include <ctime>
#include <deque>
#include <iterator>
#include <mutex>
#include <thread>
#include <unordered_map>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include <dwmapi.h>
#include <fcntl.h>
#include <io.h>
#include <x86intrin.h>
#else
#include <cerrno>
#include <csignal>
#include <spawn.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

bool nwii_hitch_on();                            // core/prof.cpp: the hitch capture is on
void nwii_hitch_event(const std::string &what);  // ...an event for it

namespace fs = std::filesystem;

namespace nwii::runtime::host {

namespace {
fs::path Env(const char *name) {
  const char *v = std::getenv(name);
  return v && *v ? FromUtf8(v) : fs::path();
}
#ifdef _WIN32
fs::path Known(REFKNOWNFOLDERID id) {
  PWSTR p = nullptr;
  fs::path r;
  if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) r = p;
  CoTaskMemFree(p);
  return r;
}
std::wstring Wide(const std::string &s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
  return w;
}
// one argument as CommandLineToArgvW (and the C runtime) read it back
std::wstring QuoteArg(const std::wstring &a) {
  if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) return a;
  std::wstring q = L"\"";
  for (size_t i = 0;; ++i) {
    size_t slashes = 0;
    while (i < a.size() && a[i] == L'\\') ++i, ++slashes;
    if (i == a.size()) {
      q.append(slashes * 2, L'\\');
      break;
    }
    if (a[i] == L'"') q.append(slashes * 2 + 1, L'\\'), q += L'"';
    else q.append(slashes, L'\\'), q += a[i];
  }
  return q + L"\"";
}
#endif
}  // namespace

std::string Utf8(const fs::path &p) {
  const auto u = p.u8string();
  return std::string(u.begin(), u.end());
}

fs::path FromUtf8(const std::string &s) { return fs::path(std::u8string(s.begin(), s.end())); }

fs::path HomeDir() {
  fs::path h = Env("HOME");
#ifdef _WIN32
  if (h.empty()) h = Env("USERPROFILE");
#endif
  return h.empty() ? fs::path(".") : h;
}

// Started by RecompLauncher: everything the game writes goes in the folder it gives (it moves, backs up
// and removes a game as its folder), not the system's usual places.
static fs::path LauncherData() { return Env("RECOMPLAUNCHER_DATA"); }

fs::path DataHome() {
  if (fs::path l = LauncherData(); !l.empty()) return l;
  if (fs::path x = Env("XDG_DATA_HOME"); !x.empty()) return x;
#ifdef _WIN32
  if (fs::path k = Known(FOLDERID_RoamingAppData); !k.empty()) return k;
#endif
  return HomeDir() / ".local" / "share";
}

fs::path CacheHome() {
  if (fs::path l = LauncherData(); !l.empty()) return l / "cache";
  if (fs::path x = Env("XDG_CACHE_HOME"); !x.empty()) return x;
#ifdef _WIN32
  if (fs::path k = Known(FOLDERID_LocalAppData); !k.empty()) return k;
#endif
  return HomeDir() / ".cache";
}

fs::path ConfigHome() {
  if (fs::path l = LauncherData(); !l.empty()) return l;
  if (fs::path x = Env("XDG_CONFIG_HOME"); !x.empty()) return x;
#ifdef _WIN32
  if (fs::path k = Known(FOLDERID_RoamingAppData); !k.empty()) return k;
#endif
  return HomeDir() / ".config";
}

fs::path PicturesDir() {
  if (fs::path l = LauncherData(); !l.empty()) return l / "photos";
  if (fs::path x = Env("XDG_PICTURES_DIR"); !x.empty()) return x;
#ifdef _WIN32
  if (fs::path k = Known(FOLDERID_Pictures); !k.empty()) return k;
#endif
  return HomeDir() / "Pictures";
}

std::string ExpandHome(const std::string &p) {
  if (p.empty() || p[0] != '~' || (p.size() > 1 && p[1] != '/' && p[1] != '\\')) return p;
  return Utf8(HomeDir()) + p.substr(1);
}

std::string ExeName(const std::string &name) {
#ifdef _WIN32
  if (name.size() < 4 || name.compare(name.size() - 4, 4, ".exe") != 0) return name + ".exe";
#endif
  return name;
}

bool Runnable(const fs::path &p) {
  std::error_code ec;
  if (!fs::is_regular_file(p, ec)) return false;
#ifdef _WIN32
  return true;
#else
  return access(p.c_str(), X_OK) == 0;
#endif
}

std::vector<fs::path> PathDirs() {
  std::vector<fs::path> r;
  const char *path = std::getenv("PATH");
  if (!path) return r;
#ifdef _WIN32
  const char sep = ';';
#else
  const char sep = ':';
#endif
  std::stringstream ss(path);
  std::string dir;
  while (std::getline(ss, dir, sep))
    if (!dir.empty()) r.push_back(FromUtf8(dir));
  return r;
}

fs::path SelfExe() {
#ifdef _WIN32
  std::wstring buf(32768, L'\0');
  const DWORD n = GetModuleFileNameW(nullptr, buf.data(), (DWORD)buf.size());
  buf.resize(n);
  return fs::path(buf);
#else
  std::error_code ec;
  fs::path p = fs::read_symlink("/proc/self/exe", ec);
  return ec ? fs::path() : p;
#endif
}

std::string Python() {
  const char *py = std::getenv("NWII_PYTHON");
  if (py && *py) return py;
#ifdef _WIN32
  return "python";
#else
  return "python3";
#endif
}

void Process::Stop() {
  const intptr_t p = id.load();
  if (!p) return;
#ifdef _WIN32
  if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, (DWORD)p)) {
    TerminateProcess(h, 1);
    CloseHandle(h);
  }
#else
  kill((pid_t)p, SIGTERM);
#endif
}

int Run(const std::vector<std::string> &args, const std::function<void(const std::string &)> &on_output,
        Process *proc, const std::vector<std::string> &env) {
  if (args.empty()) return -1;
#ifdef _WIN32
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE rd = nullptr, wr = nullptr;
  if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
  SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
  std::wstring cmd;
  for (const std::string &a : args) cmd += (cmd.empty() ? L"" : L" ") + QuoteArg(Wide(a));
  // the environment: this program's, with env's settings in place of any of the same name
  std::wstring block;
  if (!env.empty()) {
    std::vector<std::wstring> vars;
    if (LPWCH cur = GetEnvironmentStringsW()) {
      for (LPWCH p = cur; *p; p += wcslen(p) + 1) vars.emplace_back(p);
      FreeEnvironmentStringsW(cur);
    }
    for (const std::string &e : env) {
      const std::wstring w = Wide(e);
      const std::wstring key = w.substr(0, w.find(L'=') + 1);
      bool replaced = false;
      for (auto &v : vars)
        if (_wcsnicmp(v.c_str(), key.c_str(), key.size()) == 0) v = w, replaced = true;
      if (!replaced) vars.push_back(w);
    }
    for (const auto &v : vars) block += v + L'\0';
    block += L'\0';
  }
  STARTUPINFOW si{};
  si.cb = sizeof si;
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = si.hStdError = wr;
  PROCESS_INFORMATION pi{};
  // (no application name: the command line's first word is looked for as Windows does - PATH, .exe)
  const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                                 CREATE_NO_WINDOW | (env.empty() ? 0 : CREATE_UNICODE_ENVIRONMENT),
                                 env.empty() ? nullptr : block.data(), nullptr, &si, &pi);
  CloseHandle(wr);
  if (!ok) {
    CloseHandle(rd);
    return -1;
  }
  CloseHandle(pi.hThread);
  if (proc) proc->id = (intptr_t)pi.dwProcessId;
  char buf[4096];
  DWORD n = 0;
  while (ReadFile(rd, buf, sizeof buf, &n, nullptr) && n > 0) on_output(std::string(buf, n));
  CloseHandle(rd);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  if (proc) proc->id = 0;
  return (int)code;
#else
  int fd[2];
  if (pipe(fd) != 0) return -1;
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, fd[1], 1);
  posix_spawn_file_actions_adddup2(&fa, fd[1], 2);
  posix_spawn_file_actions_addclose(&fa, fd[0]);
  std::vector<char *> av;
  for (const std::string &a : args) av.push_back(const_cast<char *>(a.c_str()));
  av.push_back(nullptr);
  // the environment: this program's, with env's settings in place of any of the same name
  std::vector<std::string> vars;
  std::vector<char *> ev;
  char **envp = environ;
  if (!env.empty()) {
    for (char **e = environ; *e; ++e) {
      const std::string v = *e, key = v.substr(0, v.find('=') + 1);
      bool replaced = false;
      for (const std::string &n : env)
        if (n.compare(0, key.size(), key) == 0) replaced = true;
      if (!replaced) vars.push_back(v);
    }
    vars.insert(vars.end(), env.begin(), env.end());
    for (std::string &v : vars) ev.push_back(v.data());
    ev.push_back(nullptr);
    envp = ev.data();
  }
  pid_t p = 0;
  const int rc = posix_spawnp(&p, args[0].c_str(), &fa, nullptr, av.data(), envp);
  posix_spawn_file_actions_destroy(&fa);
  close(fd[1]);
  if (rc != 0) {
    close(fd[0]);
    return -1;
  }
  if (proc) proc->id = (intptr_t)p;
  char buf[4096];
  ssize_t n;
  while ((n = read(fd[0], buf, sizeof buf)) > 0) on_output(std::string(buf, (size_t)n));
  close(fd[0]);
  int status = 0;
  while (waitpid(p, &status, 0) < 0 && errno == EINTR) {
  }
  if (proc) proc->id = 0;
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
#endif
}

std::string Capture(const std::vector<std::string> &args, int *status, const std::vector<std::string> &env) {
  std::string out;
  const int rc = Run(args, [&](const std::string &s) { out += s; }, nullptr, env);
  if (status) *status = rc;
  return out;
}

void Restart(const std::vector<std::string> &args) {
  std::cout << "[Host] restarting" << std::endl;
  std::fflush(nullptr);
#ifdef _WIN32
  // (Windows has no exec: a new process, then this one ends)
  std::wstring cmd;
  std::vector<std::string> a = args;
  if (a.empty()) a.push_back(Utf8(SelfExe()));
  for (const std::string &s : a) cmd += (cmd.empty() ? L"" : L" ") + QuoteArg(Wide(s));
  STARTUPINFOW si{};
  si.cb = sizeof si;
  PROCESS_INFORMATION pi{};
  if (CreateProcessW(SelfExe().c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    DrainLog();
    std::_Exit(0);
  }
  std::cerr << "[Host] restart failed: error " << GetLastError() << std::endl;
#else
  std::vector<char *> av;
  std::vector<std::string> a = args;
  for (std::string &s : a) av.push_back(s.data());
  av.push_back(nullptr);
  const fs::path self = SelfExe();
  execv(self.empty() ? "/proc/self/exe" : self.c_str(), av.data());
  std::cerr << "[Host] restart failed: " << std::strerror(errno) << std::endl;
#endif
}

#ifdef _WIN32
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x2
#endif
void SleepUs(int64_t us) {
  LARGE_INTEGER f, t0, t1;
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&t0);
  // one timer per thread (Windows 10 1803 and later; older: yield until it's time)
  thread_local HANDLE timer =
      CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  LARGE_INTEGER due;
  due.QuadPart = -(LONGLONG)std::max<int64_t>(us, 1) * 10;  // (100 ns units; negative: from now)
  if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
    WaitForSingleObject(timer, INFINITE);
  } else {
    const LONGLONG until = t0.QuadPart + us * f.QuadPart / 1000000;
    do SwitchToThread(), QueryPerformanceCounter(&t1);
    while (t1.QuadPart < until);
  }
  QueryPerformanceCounter(&t1);
  // how long they really take, once a minute
  static std::atomic<int64_t> n{0}, asked{0}, took{0}, worst{0}, last{0};
  const int64_t took_us = (t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart;
  n.fetch_add(1, std::memory_order_relaxed), asked.fetch_add(us, std::memory_order_relaxed);
  took.fetch_add(took_us, std::memory_order_relaxed);
  int64_t w = worst.load(std::memory_order_relaxed);
  while (took_us > w && !worst.compare_exchange_weak(w, took_us, std::memory_order_relaxed)) {}
  int64_t l = last.load(std::memory_order_relaxed);
  if (l == 0) last.compare_exchange_strong(l, t1.QuadPart);
  else if (t1.QuadPart - l > 60 * f.QuadPart && last.compare_exchange_strong(l, t1.QuadPart)) {
    const int64_t nn = std::max<int64_t>(n.exchange(0), 1);
    std::printf("[Host] short sleeps: %lld, asked %lld us, took %lld us on average (longest %lld us, %s)\n",
                (long long)nn, (long long)(asked.exchange(0) / nn), (long long)(took.exchange(0) / nn),
                (long long)worst.exchange(0), timer ? "high-resolution timer" : "yielding");
  }
}

bool WaitForCompositor() { return SUCCEEDED(DwmFlush()); }
bool CompositorRefresh(uint64_t &refresh) {
  DWM_TIMING_INFO t{};
  t.cbSize = sizeof t;
  if (FAILED(DwmGetCompositionTimingInfo(nullptr, &t))) return false;
  refresh = t.cRefresh;
  return true;
}

double ThreadCpuMs() {
  // cycles count at the timestamp counter's rate, measured over the time since the first call
  static const struct Start {
    LARGE_INTEGER q;
    uint64_t tsc;
    Start() {
      QueryPerformanceCounter(&q), tsc = __rdtsc();
      Sleep(20);  // (so that the first answers have a rate to go by)
    }
  } start;
  static const double qpf = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return (double)f.QuadPart; }();
  static std::atomic<double> rate{0};       // cycles per ms
  static std::atomic<int64_t> rate_at{0};   // the rate is settled after 10 s
  double r = rate.load(std::memory_order_relaxed);
  if (r == 0 || rate_at.load(std::memory_order_relaxed) < (int64_t)(10 * qpf)) {
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    const uint64_t tsc = __rdtsc();
    r = (double)(tsc - start.tsc) / ((double)(q.QuadPart - start.q.QuadPart) * 1000.0 / qpf);
    rate.store(r, std::memory_order_relaxed), rate_at.store(q.QuadPart - start.q.QuadPart, std::memory_order_relaxed);
  }
  ULONG64 cycles = 0;
  if (!QueryThreadCycleTime(GetCurrentThread(), &cycles) || !cycles) {  // (Wine doesn't count them)
    timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
  }
  return (double)cycles / r;
}

void BackgroundThread() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); }

bool KeepsFilesOpen() {
  static const bool on = std::getenv("NWII_NOKEEPOPEN") == nullptr;
  return on;
}

// (closed by Windows when the program ends)
static HANDLE Kept(const std::string &path, bool &close) {
  static std::mutex mu;
  static std::unordered_map<std::string, HANDLE> kept;
  // how long opening takes, once a minute (opens the game had to wait for and those ahead of it alike)
  static int opens = 0;
  static double sum = 0, worst = 0;
  static auto told = std::chrono::steady_clock::now();
  close = !KeepsFilesOpen();
  if (!close) {
    std::lock_guard<std::mutex> lk(mu);
    if (auto it = kept.find(path); it != kept.end()) return it->second;
  }
  const auto t0 = std::chrono::steady_clock::now();
  const HANDLE h = CreateFileW(Wide(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  const auto t1 = std::chrono::steady_clock::now();
  const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  std::lock_guard<std::mutex> lk(mu);
  ++opens, sum += ms, worst = std::max(worst, ms);
  if (t1 - told > std::chrono::seconds(60)) {
    std::printf("[Host] %d files opened, %.2f ms each on average (longest %.1f ms); %zu kept open\n", opens, sum / opens,
                worst, kept.size());
    opens = 0, sum = worst = 0, told = t1;
  }
  if (h == INVALID_HANDLE_VALUE || close) return h;
  const auto [it, added] = kept.emplace(path, h);
  if (!added) CloseHandle(h);  // (another thread was first)
  return it->second;
}

static int64_t ReadAt(HANDLE h, uint64_t offset, void *dst, size_t len) {
  size_t done = 0;
  while (done < len) {
    OVERLAPPED at{};  // (the place is given with each read: threads can share the file)
    at.Offset = (DWORD)(offset + done), at.OffsetHigh = (DWORD)((offset + done) >> 32);
    DWORD got = 0;
    if (!ReadFile(h, (char *)dst + done, (DWORD)std::min<size_t>(len - done, 1u << 30), &got, &at) || !got) break;
    done += got;
  }
  return (int64_t)done;
}

int64_t ReadKept(const std::string &path, uint64_t offset, void *dst, size_t len) {
  bool close;
  const HANDLE h = Kept(path, close);
  if (h == INVALID_HANDLE_VALUE) return -1;
  const auto t0 = std::chrono::steady_clock::now();
  const int64_t n = ReadAt(h, offset, dst, len);
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  if (ms > 5 && nwii_hitch_on())
    nwii_hitch_event("slow read: " + std::to_string(ms) + " ms, " + std::to_string(len) + " bytes of " +
                     path.substr(path.find_last_of("/\\") + 1));
  if (close) CloseHandle(h);
  return n;
}

void ReadAhead(const std::string &path, uint64_t offset) {
  constexpr uint64_t kPart = 1 << 19;  // (half a megabyte: several seconds of music)
  static std::mutex mu;
  static std::unordered_map<std::string, uint64_t> part;  // the last part asked for, of each file
  const uint64_t next = offset / kPart + 1;
  {
    std::lock_guard<std::mutex> lk(mu);
    uint64_t &p = part[path];
    if (p == next) return;
    p = next;
  }
  std::vector<std::function<void()>> work;
  work.push_back([path, next] {
    thread_local std::vector<char> buf(1 << 16);
    for (uint64_t at = next * kPart; at < (next + 1) * kPart; at += buf.size())
      if (ReadKept(path, at, buf.data(), buf.size()) < (int64_t)buf.size()) break;
  });
  InBackground(std::move(work), true);
}

static std::thread *s_log_writer;

void LogInBackground() {
  const HANDLE file = GetStdHandle(STD_OUTPUT_HANDLE);
  if (GetFileType(file) == FILE_TYPE_CHAR || GetFileType(file) == FILE_TYPE_UNKNOWN) return;  // (a console, or none)
  int ends[2];
  if (_pipe(ends, 4 << 20, _O_BINARY | _O_NOINHERIT)) return;
  const int out = _dup(1);
  if (out < 0 || _dup2(ends[1], 1)) return;
  _close(ends[1]);
  SetStdHandle(STD_OUTPUT_HANDLE, file);  // (programs started from here get the file itself)
  s_log_writer = new std::thread([in = ends[0], out] {
    std::vector<char> buf(1 << 16);
    for (int n; (n = _read(in, buf.data(), (unsigned)buf.size())) > 0;) {
      const auto t0 = std::chrono::steady_clock::now();
      for (int at = 0, w; at < n; at += w)
        if ((w = _write(out, buf.data() + at, (unsigned)(n - at))) <= 0) break;
      const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      if (ms > 5 && nwii_hitch_on()) nwii_hitch_event("slow log write: " + std::to_string(ms) + " ms (in the background)");
    }
  });
}

void DrainLog() {
  std::fflush(stdout);
  if (!s_log_writer) return;
  // (closing the pipe's last writing end ends the thread, once it has read the rest)
  const int none = _open("NUL", _O_WRONLY);
  if (none < 0 || _dup2(none, 1)) return;
  s_log_writer->join();
  s_log_writer = nullptr;
}

bool ReadKeptWhole(const std::string &path, std::vector<uint8_t> &out) {
  bool close;
  const HANDLE h = Kept(path, close);
  if (h == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER size{};
  GetFileSizeEx(h, &size);
  out.resize((size_t)size.QuadPart);
  out.resize((size_t)ReadAt(h, 0, out.data(), out.size()));
  if (close) CloseHandle(h);
  return true;
}

void InBackground(std::vector<std::function<void()>> work, bool first) {
  if (work.empty()) return;
  // (never destroyed: the threads may still use them at exit)
  static std::mutex &mu = *new std::mutex;
  static std::deque<std::function<void()>> &todo = *new std::deque<std::function<void()>>;
  static int running = 0;
  static size_t done = 0;
  static std::chrono::steady_clock::time_point t0;
  std::lock_guard<std::mutex> lk(mu);
  todo.insert(first ? todo.begin() : todo.end(), std::make_move_iterator(work.begin()), std::make_move_iterator(work.end()));
  if (!running) t0 = std::chrono::steady_clock::now(), done = 0;
  for (; running < 3; ++running)
    std::thread([] {
      // (not Windows' background mode: so low a priority could keep a lock the game waits for)
      BackgroundThread();
      for (;;) {
        std::function<void()> f;
        {
          std::lock_guard<std::mutex> lk(mu);
          if (todo.empty()) {
            if (--running == 0 && done >= 100)  // (not for a part of a film or a song)
              std::printf("[Host] %zu files opened ahead of the game in %.1f s\n", done,
                          std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
            return;
          }
          f = std::move(todo.front());
          todo.pop_front();
          ++done;
        }
        f();
      }
    }).detach();
}
#else
void SleepUs(int64_t us) { std::this_thread::sleep_for(std::chrono::microseconds(us)); }

bool WaitForCompositor() { return false; }
bool CompositorRefresh(uint64_t &) { return false; }

double ThreadCpuMs() {
  timespec ts;
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
  return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

void BackgroundThread() {
#ifdef __linux__
  setpriority(PRIO_PROCESS, (id_t)gettid(), 10);
#endif
}

bool KeepsFilesOpen() { return false; }

int64_t ReadKept(const std::string &path, uint64_t offset, void *dst, size_t len) {
  FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) return -1;
  const int64_t n = fseeko(f, (off_t)offset, SEEK_SET) ? 0 : (int64_t)std::fread(dst, 1, len, f);
  std::fclose(f);
  return n;
}

bool ReadKeptWhole(const std::string &path, std::vector<uint8_t> &out) {
  FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  std::setvbuf(f, nullptr, _IONBF, 0);  // (straight into out)
  std::fseek(f, 0, SEEK_END);
  const long n = std::ftell(f);
  std::rewind(f);
  out.resize(n > 0 ? (size_t)n : 0);
  out.resize(out.empty() ? 0 : std::fread(out.data(), 1, out.size(), f));
  std::fclose(f);
  return true;
}

void InBackground(std::vector<std::function<void()>>, bool) {}
void ReadAhead(const std::string &, uint64_t) {}
void LogInBackground() {}
void DrainLog() { std::fflush(stdout); }
#endif

}  // namespace nwii::runtime::host
