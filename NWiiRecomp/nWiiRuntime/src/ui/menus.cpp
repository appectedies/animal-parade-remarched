// The game's menus (include/runtime/ui.h): the start screen and the in-game menu, Dear ImGui in the
// game's window
#include "runtime/ui.h"
#include "runtime/config.h"
#include "runtime/controls.h"
#include "runtime/user_settings.h"
#include "runtime/mod_settings.h"
#include "runtime/looks.h"
#include "runtime/quick_items.h"
#include "runtime/host.h"
#include <SDL.h>
#include <cmath>
#define XXH_INLINE_ALL
#include <xxhash.h>
#include <glad/glad.h>
#include <imgui.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl2.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <memory>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

void nwii_set_smooth_mode(int mode);  // hle/ap_gameinterp.cpp: 0 off, 1 auto, 2 always (live)

int nwii_smooth_fps(int hz, bool full);  // hle/ap_gameinterp.cpp: timed smoothing's rate on this display
bool nwii_widescreen();  // (hle/gx/renderer_gl.cpp)
bool nwii_perf_rates(double *shown, double *game, double *worst_ms);  // (core/prof.cpp: the frame rate counter)

namespace nwii::runtime::ui {

namespace {

// the main.dol the port was translated from (USA, RBIEE9): its size and XXH64 (seed 0)
constexpr uint64_t kDolSize = 5078016, kDolHash = 0x91f3d6b3cf7196daULL;

void Restart();  // (the in-game menu: the program again, as it was started)

std::string Home(std::string p) { return host::ExpandHome(p); }

std::string ReadFile(const fs::path &p) {
  std::ifstream f(p, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

// ---- mods: each folder of the mods folder with a mod.json, as apmod.py lists them
struct ModEntry {
  fs::path file;
  std::string name, folder, error, description;
  bool enabled = true, texture_pack = false, script = false;
  int priority = 0;
  // settings (runtime/mod_settings.h): the declarations, the player's stored choices (settings.json)
  std::vector<mod_settings::json> settings;
  mod_settings::json stored = mod_settings::json::object();
  bool show_settings = false, settings_dirty = false, show_description = false;
};

std::vector<ModEntry> ListMods() {
  std::vector<ModEntry> out;
  const std::string folder = Home(Config::get().mods_folder);
  std::error_code ec;
  if (folder.empty() || !fs::is_directory(folder, ec)) return out;
  for (const auto &d : fs::directory_iterator(folder, ec)) {
    const fs::path f = d.path() / "mod.json";
    if (!fs::is_regular_file(f, ec)) continue;
    ModEntry m{f, d.path().filename().string(), d.path().filename().string()};
    try {
      const auto j = mod_settings::json::parse(ReadFile(f));
      m.name = j.value("name", m.folder);
      m.enabled = j.value("enabled", true);
      m.priority = j.value("priority", 0);
      if (j.contains("description") && j["description"].is_string()) m.description = j["description"].get<std::string>();
      m.texture_pack = j.contains("texture_pack");
      m.script = j.contains("script") || fs::is_regular_file(d.path() / "mod.lua", ec);
      m.settings = mod_settings::Declared(j);
      if (!m.settings.empty()) m.stored = mod_settings::LoadStored(d.path());
      // NWII_UISETTINGS=1: every mod's settings shown open (tests: NWII_UISHOT pictures)
      static const bool open_all = std::getenv("NWII_UISETTINGS") != nullptr;
      m.show_settings = open_all;
    } catch (const std::exception &e) {
      m.error = e.what();
    }
    out.push_back(std::move(m));
  }
  std::sort(out.begin(), out.end(), [](const ModEntry &a, const ModEntry &b) { return a.folder < b.folder; });
  std::stable_sort(out.begin(), out.end(), [](const ModEntry &a, const ModEntry &b) { return a.priority < b.priority; });
  return out;
}

// Sets a top-level key of a mod.json in place (the rest of the file as written): replaces its
// value, or adds it after the opening brace
bool SetModKey(const fs::path &file, const std::string &key, const std::string &value) {
  std::string s = ReadFile(file);
  const std::string quoted = "\"" + key + "\"";
  int depth = 0;
  bool in_str = false;
  size_t first_brace = std::string::npos;
  for (size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (in_str) {
      if (c == '\\') ++i;
      else if (c == '"') in_str = false;
      continue;
    }
    if (c == '{' || c == '[') {
      if (depth++ == 0 && c == '{') first_brace = i;
    } else if (c == '}' || c == ']') {
      --depth;
    } else if (c == '"') {
      if (depth == 1 && s.compare(i, quoted.size(), quoted) == 0) {
        size_t v = s.find(':', i + quoted.size());
        if (v == std::string::npos) return false;
        ++v;
        while (v < s.size() && std::isspace((unsigned char)s[v])) ++v;
        size_t e = v;
        while (e < s.size() && s[e] != ',' && s[e] != '}' && s[e] != '\n' && s[e] != '\r') ++e;
        while (e > v && std::isspace((unsigned char)s[e - 1])) --e;
        s.replace(v, e - v, value);
        goto write;
      }
      in_str = true;
    }
  }
  if (first_brace == std::string::npos) return false;
  {
    size_t n = first_brace + 1;
    while (n < s.size() && std::isspace((unsigned char)s[n])) ++n;
    const bool empty = n < s.size() && s[n] == '}';
    s.insert(first_brace + 1, "\n " + quoted + ": " + value + (empty ? "\n" : ","));
  }
write:
  // (beside the file, then renamed over it: a failed write leaves the mod.json as it was)
  fs::path tmp = file;
  tmp += ".tmp";
  std::error_code ec;
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    f << s;
    f.flush();
    if (!f) {
      f.close();
      fs::remove(tmp, ec);
      return false;
    }
  }
  fs::rename(tmp, file, ec);
  if (ec) fs::remove(tmp, ec);
  return !ec;
}

// ---- extracting the game from a disc image, with Wiimms ISO Tools (wit: a separate program, run
// as one - wit.wiimm.de): wit extract --psel data --pmode none gives sys/ and files/ as Dolphin's
// "Extract Entire Disc" does (checked file for file)
std::string Lower(std::string s) {
  for (char &c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}
bool EndsWith(const std::string &s, const char *e) {
  const size_t n = std::strlen(e);
  return s.size() >= n && s.compare(s.size() - n, n, e) == 0;
}
// what wit reads; .rvz (Dolphin's own format) is listed too, to say what to do with it
bool IsDiscImage(const std::string &name) {
  const std::string n = Lower(name);
  for (const char *e : {".iso", ".wbfs", ".wia", ".ciso", ".wdf", ".rvz"})
    if (EndsWith(n, e)) return true;
  return false;
}

// wit: NWII_WIT, next to the program (wit, tools/wit, or an unpacked wit-*/bin/wit), else on PATH
// (wit.exe on Windows)
std::string FindWit() {
  std::error_code ec;
  const std::string exe = host::ExeName("wit");
  if (const char *e = std::getenv("NWII_WIT"); e && host::Runnable(nwii::runtime::host::FromUtf8(e))) return e;
  if (char *b = SDL_GetBasePath()) {
    const fs::path base = nwii::runtime::host::FromUtf8(b);
    SDL_free(b);
    for (const fs::path &p : {base / exe, base / "tools" / exe})
      if (host::Runnable(p)) return nwii::runtime::host::Utf8(p);
    for (const auto &d : fs::directory_iterator(base, ec))
      if (d.path().filename().string().rfind("wit-", 0) == 0 && host::Runnable(d.path() / "bin" / exe))
        return nwii::runtime::host::Utf8(d.path() / "bin" / exe);
  }
  for (const fs::path &dir : host::PathDirs())
    if (host::Runnable(dir / exe)) return nwii::runtime::host::Utf8(dir / exe);
  return "";
}

// Runs a program, its output (stdout and stderr) to on_output as it comes; returns its exit status
// (-1: it couldn't start). proc: for stopping it
int Run(const std::vector<std::string> &args, host::Process &proc, const std::function<void(const std::string &)> &on_output) {
  return host::Run(args, on_output, &proc);
}

// The folder extracted games go to: ~/.local/share/nwii-animal-parade/game ($XDG_DATA_HOME), or
// game-2, game-3... when that holds something else
std::string ExtractFolder() {
  const fs::path base = host::DataHome() / "nwii-animal-parade";
  std::error_code ec;
  for (int i = 1;; ++i) {
    const fs::path p = base / (i == 1 ? std::string("game") : "game-" + std::to_string(i));
    if (!fs::exists(p, ec) || CheckGameDir(p.string()).empty()) return p.string();
  }
}

struct Extractor {
  enum State { Idle, Running, Done, Failed, Cancelled };
  std::atomic<int> state{Idle}, percent{0};
  host::Process pid;
  std::atomic<bool> cancel{false};
  std::mutex mu;
  std::string dest, message;  // (under mu while it runs)
  std::thread th;

  ~Extractor() {
    Stop();
    if (th.joinable()) th.join();
  }
  void Stop() {
    cancel = true;
    pid.Stop();
  }
  std::string Message() {
    std::lock_guard<std::mutex> l(mu);
    return message;
  }
  void Start(const std::string &wit, const std::string &image) {
    if (th.joinable()) th.join();
    state = Running, percent = 0, cancel = false;
    {
      std::lock_guard<std::mutex> l(mu);
      dest = ExtractFolder(), message.clear();
    }
    th = std::thread([this, wit, image] { Work(wit, image); });
  }
  void Fail(const std::string &m) {
    std::lock_guard<std::mutex> l(mu);
    message = m;
    state = cancel ? Cancelled : Failed;
  }
  void Work(const std::string &wit, std::string image) {
    std::error_code ec;
    std::string to;
    {
      std::lock_guard<std::mutex> l(mu);
      to = dest;
    }
    if (CheckGameDir(to).empty()) {  // (extracted before: use it)
      percent = 100, state = Done;
      return;
    }
    // the disc: Animal Parade, USA?
    std::string id;
    Run({wit, "ID6", image}, pid, [&](const std::string &o) { id += o; });
    while (!id.empty() && std::isspace((unsigned char)id.back())) id.pop_back();
    if (id.find("RBIEE9") == std::string::npos)
      return Fail(id.empty() ? "wit couldn't read that file."
                             : "That disc is " + id.substr(0, 40) + ", not the USA disc of Animal Parade (RBIEE9).");
    const fs::space_info sp = fs::space(fs::path(to).parent_path().parent_path(), ec);
    if (!ec && sp.available < (uintmax_t)2300 << 20) return Fail("Not enough free space: the game needs about 2 GB.");
    const std::string part = to + ".part";  // (renamed once complete: never a half-extracted game)
    fs::create_directories(fs::path(to).parent_path(), ec);
    fs::remove_all(part, ec);
    std::string tail;
    const int rc = Run({wit, "extract", "--psel", "data", "--pmode", "none", "--progress", image, part}, pid,
                       [&](const std::string &o) {
                         tail += o;
                         // "  52% copied in 0:04 (255.3 MiB/sec) -> ETA 0:03"
                         for (size_t at = tail.rfind("% copied"); at != std::string::npos && at > 0;) {
                           size_t b = at;
                           while (b > 0 && std::isdigit((unsigned char)tail[b - 1])) --b;
                           if (b < at) percent = std::atoi(tail.c_str() + b);
                           break;
                         }
                         if (tail.size() > 4096) tail.erase(0, tail.size() - 2048);
                       });
    if (rc != 0 || cancel) {
      fs::remove_all(part, ec);
      std::string last = tail.substr(tail.size() > 300 ? tail.size() - 300 : 0);
      std::replace(last.begin(), last.end(), '\r', '\n');
      return Fail(rc < 0 ? "wit couldn't be started." : "wit stopped: " + last);
    }
    fs::rename(part, to, ec);
    if (ec || !CheckGameDir(to).empty()) {
      fs::remove_all(part, ec);
      return Fail("The extracted files aren't complete.");
    }
    percent = 100, state = Done;
  }
};

// ---- the folder browser
struct Browser {
  bool open = false;
  std::string dir;
  char typed[1024] = {};
  std::vector<std::string> subdirs;
  bool want_files = false;         // (the disc image picker: files too)
  std::vector<std::string> files;  // (disc images, by their extension)
  void Go(const std::string &d) {
    std::error_code ec;
    fs::path p = fs::weakly_canonical(fs::path(Home(d)), ec);
    if (ec || !fs::is_directory(p, ec)) return;
    dir = p.string();
    std::snprintf(typed, sizeof typed, "%s", dir.c_str());
    subdirs.clear(), files.clear();
    for (const auto &e : fs::directory_iterator(p, fs::directory_options::skip_permission_denied, ec)) {
      const std::string n = e.path().filename().string();
      if (!n.empty() && n[0] != '.' && e.is_directory(ec)) subdirs.push_back(n);
      else if (want_files && !n.empty() && n[0] != '.' && e.is_regular_file(ec) && IsDiscImage(n)) files.push_back(n);
    }
    auto by_name = [](const std::string &a, const std::string &b) { return strcasecmp(a.c_str(), b.c_str()) < 0; };
    std::sort(subdirs.begin(), subdirs.end(), by_name);
    std::sort(files.begin(), files.end(), by_name);
  }
};

ImFont *g_title_font = nullptr;
float g_scale = 1.f;

void SetUpStyle(SDL_Window *window) {
  int dw = 0, dh = 0;
  SDL_GL_GetDrawableSize(window, &dw, &dh);
  g_scale = std::clamp(std::min(dw / 1280.f, dh / 800.f), 0.8f, 3.f);
  ImGuiIO &io = ImGui::GetIO();
  io.Fonts->Clear();
  ImGui::GetStyle() = ImGuiStyle();
  // a system font when there is one (the built-in one is a small pixel font)
  static const char *const fonts[] = {"/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/TTF/NotoSans-Regular.ttf",
                                      "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
                                      "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/dejavu/DejaVuSans.ttf"};
  const char *font = nullptr;
  std::error_code ec;
  for (const char *f : fonts)
    if (fs::exists(f, ec)) { font = f; break; }
  if (font) {
    io.Fonts->AddFontFromFileTTF(font, 20.f * g_scale);
    g_title_font = io.Fonts->AddFontFromFileTTF(font, 40.f * g_scale);
  } else {
    ImFontConfig cfg;
    cfg.SizePixels = 13.f * std::max(1.f, std::round(g_scale * 1.5f));
    io.Fonts->AddFontDefault(&cfg);
    g_title_font = nullptr;
  }
  ImGuiStyle &st = ImGui::GetStyle();
  st.WindowRounding = 10.f, st.FrameRounding = 6.f, st.GrabRounding = 6.f, st.ChildRounding = 8.f, st.PopupRounding = 8.f;
  st.FramePadding = ImVec2(10.f, 6.f), st.ItemSpacing = ImVec2(10.f, 9.f), st.WindowPadding = ImVec2(22.f, 18.f);
  st.ScaleAllSizes(g_scale);
  // the farm's colours: cream panels, leaf green, warm brown text
  ImVec4 *c = st.Colors;
  const ImVec4 text(0.27f, 0.20f, 0.13f, 1.f), panel(0.99f, 0.96f, 0.88f, 0.97f), green(0.42f, 0.66f, 0.30f, 1.f),
      green_hi(0.50f, 0.74f, 0.36f, 1.f), green_lo(0.35f, 0.56f, 0.24f, 1.f), frame(0.93f, 0.88f, 0.76f, 1.f);
  c[ImGuiCol_Text] = text;
  c[ImGuiCol_TextDisabled] = ImVec4(0.55f, 0.48f, 0.40f, 1.f);
  c[ImGuiCol_WindowBg] = panel;
  c[ImGuiCol_ChildBg] = ImVec4(0.97f, 0.93f, 0.83f, 1.f);
  c[ImGuiCol_PopupBg] = panel;
  c[ImGuiCol_Border] = ImVec4(0.80f, 0.70f, 0.52f, 0.8f);
  c[ImGuiCol_FrameBg] = frame;
  c[ImGuiCol_FrameBgHovered] = ImVec4(0.90f, 0.84f, 0.68f, 1.f);
  c[ImGuiCol_FrameBgActive] = ImVec4(0.86f, 0.80f, 0.62f, 1.f);
  c[ImGuiCol_Button] = frame;
  c[ImGuiCol_ButtonHovered] = ImVec4(0.89f, 0.82f, 0.64f, 1.f);
  c[ImGuiCol_ButtonActive] = ImVec4(0.84f, 0.76f, 0.56f, 1.f);
  c[ImGuiCol_Header] = ImVec4(0.90f, 0.84f, 0.68f, 1.f);
  c[ImGuiCol_HeaderHovered] = ImVec4(0.88f, 0.81f, 0.62f, 1.f);
  c[ImGuiCol_HeaderActive] = ImVec4(0.84f, 0.76f, 0.56f, 1.f);
  c[ImGuiCol_CheckMark] = green_lo;
  c[ImGuiCol_SliderGrab] = green;
  c[ImGuiCol_SliderGrabActive] = green_lo;
  c[ImGuiCol_TableRowBgAlt] = ImVec4(0.93f, 0.88f, 0.76f, 0.45f);
  c[ImGuiCol_TableHeaderBg] = ImVec4(0.90f, 0.84f, 0.68f, 1.f);
  c[ImGuiCol_Separator] = ImVec4(0.80f, 0.70f, 0.52f, 0.6f);
  c[ImGuiCol_NavCursor] = ImVec4(0.85f, 0.45f, 0.20f, 1.f);
  c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_ScrollbarGrab] = ImVec4(0.80f, 0.70f, 0.52f, 0.8f);
  (void)green_hi;
}

bool BigButton(const char *label, bool primary, float w) {
  if (primary) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.42f, 0.66f, 0.30f, 1.f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.50f, 0.74f, 0.36f, 1.f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.35f, 0.56f, 0.24f, 1.f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
  }
  const bool r = ImGui::Button(label, ImVec2(w, ImGui::GetFrameHeight() * 1.5f));
  if (primary) ImGui::PopStyleColor(4);
  return r;
}

void Hint(const char *text) {
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
  ImGui::TextWrapped("%s", text);
  ImGui::PopStyleColor();
}

// a section's heading: its name over a line
void Heading(const char *text) {
  ImGui::Spacing();
  ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.35f, 0.56f, 0.24f, 1.f));
  ImGui::SeparatorText(text);
  ImGui::PopStyleColor();
}

// The display's refresh rate (Hz; 0 unknown) and its refreshes per game retrace, as core/main.cpp
// counts them (60 Hz: 1, 120 Hz: 2; 0 when it isn't a multiple of 60)
int DisplayRefreshes(SDL_Window *window, int *hz) {
  int r = 0;
  if (const char *f = std::getenv("NWII_DISPLAYHZ")) r = std::atoi(f);  // testing: pretend this rate
  else {
    SDL_DisplayMode mode{};
    const int d = SDL_GetWindowDisplayIndex(window);
    if (d >= 0 && SDL_GetCurrentDisplayMode(d, &mode) == 0) r = mode.refresh_rate;
  }
  if (hz) *hz = r;
  return r > 0 && (r + 1) / 60 >= 1 && std::abs(r - 60 * ((r + 1) / 60)) <= 1 ? (r + 1) / 60 : 0;
}

// A newer release. The release's launcher says which release this is and where releases are
// published on GitHub (the switches below); without them (a build of one's own) there is nothing
// to check. With the player's yes, at most once a day, the start screen
// asks GitHub for the newest release's tag in the background (curl); nothing is downloaded, and the
// menu only says a newer one is out, with a button that opens its page in the browser.
struct Updates {
  std::string version, repo;
  std::atomic<int> state{0};  // 0 not started, 1 looking, 2 just finished, 3 finished (seen)
  std::string found;          // the tag found ("" if it couldn't tell); written before state = 2
  Updates() {
    // NWII_VERSION=<this release: 0.1.0> (set by the release's launcher)
    const char *v = std::getenv("NWII_VERSION");
    // NWII_UPDATE_REPO=<owner/name>: where releases are published on GitHub (set by the release's launcher)
    const char *r = std::getenv("NWII_UPDATE_REPO");
    if (v && *v && r && Safe(r)) version = v, repo = r;
  }
  static bool Safe(const std::string &r) {  // (it goes into a command line)
    if (r.empty() || r.find("..") != std::string::npos || r.find('/') == std::string::npos) return false;
    for (unsigned char c : r)
      if (!std::isalnum(c) && !std::strchr("-_./", c)) return false;
    return true;
  }
  bool Known() const { return !version.empty(); }
  std::string Page() const { return "https://github.com/" + repo + "/releases/latest"; }
  void Start() {
    state = 1;
    std::thread([this] {
      // (curl: on Linux systems, and in Windows 10 and 11; -s without -S: no messages in the output)
      std::string out = host::Capture({host::ExeName("curl"), "-fsL", "--max-time", "10", "-H",
                                       "Accept: application/vnd.github+json",
                                       "https://api.github.com/repos/" + repo + "/releases/latest"});
      if (out.size() > (1u << 20)) out.clear();
      std::string tag;
      try {
        const auto j = nlohmann::json::parse(out);
        if (j.contains("tag_name") && j["tag_name"].is_string()) tag = j["tag_name"].get<std::string>();
      } catch (const std::exception &) {
      }
      found = tag;
      state = 2;
    }).detach();
  }
  // a later version than b ("v0.1.10" > "0.1.9"; numbers compared one by one)
  static bool Newer(const std::string &a, const std::string &b) {
    auto parts = [](std::string v) {
      std::vector<long> out;
      if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) v.erase(0, 1);
      std::stringstream ss(v);
      std::string p;
      while (std::getline(ss, p, '.')) out.push_back(std::atol(p.c_str()));
      return out;
    };
    const auto x = parts(a), y = parts(b);
    for (size_t i = 0; i < std::max(x.size(), y.size()); ++i) {
      const long p = i < x.size() ? x[i] : 0, q = i < y.size() ? y[i] : 0;
      if (p != q) return p > q;
    }
    return false;
  }
  // a newer release than this one, as last found ("" none)
  std::string Available() const {
    const std::string &l = settings::Get().update_latest;
    return Known() && settings::Get().check_updates == 1 && !l.empty() && Newer(l, version) ? l : "";
  }
};
Updates &TheUpdates() {
  static Updates *u = new Updates;  // (never freed: the check's thread may outlive the menus)
  return *u;
}

// the settings the game started with (those that need a restart to change)
struct Started {
  int resolution = 0;
  bool interp = false, widescreen = false, textures = false, renderer_smoothing = false;
  int msaa = 0;
} g_started;
bool g_mods_changed = false;
std::atomic<bool> g_capturing{false};

// a controller button or trigger held
bool PadHeld() {
  for (int i = 0; i < SDL_NumJoysticks(); ++i) {
    SDL_GameController *c = SDL_IsGameController(i) ? SDL_GameControllerFromInstanceID(SDL_JoystickGetDeviceInstanceID(i)) : nullptr;
    if (!c) continue;
    for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; ++b)
      if (SDL_GameControllerGetButton(c, (SDL_GameControllerButton)b)) return true;
    if (SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 8000 ||
        SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 8000)
      return true;
  }
  return false;
}  // (a menu waits for a press to bind: the menu button doesn't close it)  // (in the game: a mod switched or reordered since it started)

bool NeedsRestart() {
  const Config &c = Config::get();
  return c.internal_resolution != g_started.resolution || c.widescreen != g_started.widescreen ||
         settings::Get().textures_on != g_started.textures || (c.frame_interpolation && !g_started.interp) || g_mods_changed ||
         (c.smoothing_renderer != g_started.renderer_smoothing && g_started.interp) || settings::Get().msaa != g_started.msaa;
}

void AfterRestart(bool differs) {
  if (differs) ImGui::TextColored(ImVec4(0.75f, 0.45f, 0.10f, 1.f), "Takes effect after a restart.");
}

void ApplyWindowShape(SDL_Window *window, bool in_game) {
  const Config &c = Config::get();
  SDL_SetWindowFullscreen(window, c.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
  if (!c.fullscreen && !in_game) {  // (in the game the picture keeps the shape it started with)
    int w = 0, h = 0;
    SDL_GetWindowSize(window, &w, &h);
    SDL_SetWindowSize(window, w, c.widescreen ? w * 9 / 16 : w * 3 / 4);
  }
}

struct Screen {
  SDL_Window *window;
  bool in_game = false;
  int tab = 0;
  bool close = false;  // (in the game: Resume)
  std::string game_dir, game_problem;
  Browser browser;
  std::vector<ModEntry> mods;
  bool mods_changed = false;
  Extractor extract;
  std::string wit = FindWit();
  std::string image_note;  // (the picker's word about the file picked)
  std::string status;

  void SetGameDir(const std::string &d) {
    game_dir = FindGameDir(d);
    game_problem = CheckGameDir(game_dir);
  }

  void GameTab() {
    Heading("Game folder");
    ImGui::BeginChild("##dir", ImVec2(0, ImGui::GetFrameHeightWithSpacing() * 2.2f), ImGuiChildFlags_Borders);
    ImGui::TextWrapped("%s", game_dir.empty() ? "(none chosen)" : game_dir.c_str());
    if (game_problem.empty()) ImGui::TextColored(ImVec4(0.30f, 0.55f, 0.20f, 1.f), "Harvest Moon: Animal Parade (USA) - ready");
    else ImGui::TextColored(ImVec4(0.75f, 0.25f, 0.15f, 1.f), "%s", game_problem.c_str());
    ImGui::EndChild();
    const int st = extract.state;
    ImGui::BeginDisabled(st == Extractor::Running);
    if (ImGui::Button("Choose folder...")) {
      browser.want_files = false;
      browser.Go(!game_dir.empty() ? fs::path(game_dir).parent_path().string() : Home("~"));
      browser.open = true;
      ImGui::OpenPopup("Choose the game folder");
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(wit.empty());
    if (ImGui::Button("Extract from a disc image...")) {
      browser.want_files = true;
      browser.Go(!game_dir.empty() ? fs::path(game_dir).parent_path().string() : Home("~"));
      browser.open = true;
      image_note.clear();
      ImGui::OpenPopup("Choose your disc image");
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    BrowserPopup();
    ImagePopup();
    // the extraction
    if (st == Extractor::Running) {
      ImGui::ProgressBar(extract.percent / 100.f, ImVec2(ImGui::GetContentRegionAvail().x * 0.7f, 0),
                         extract.percent ? nullptr : "Checking the disc...");
      ImGui::SameLine();
      if (ImGui::Button("Cancel")) extract.Stop();
    } else if (st == Extractor::Done) {
      std::lock_guard<std::mutex> l(extract.mu);
      if (game_dir != extract.dest) {
        SetGameDir(extract.dest);
        settings::Get().game_dir = game_dir;
        settings::Save();
      }
      ImGui::TextColored(ImVec4(0.30f, 0.55f, 0.20f, 1.f), "Extracted - ready to play.");
    } else if (st == Extractor::Failed) {
      ImGui::PushTextWrapPos(0);
      ImGui::TextColored(ImVec4(0.75f, 0.25f, 0.15f, 1.f), "%s", extract.Message().c_str());
      ImGui::PopTextWrapPos();
    } else if (st == Extractor::Cancelled) {
      Hint("Stopped.");
    }
    ImGui::Spacing();
    Hint(("Choose the folder holding sys and files (the disc extracted with Dolphin or Wiimms ISO Tools), or extract "
          "your disc image (.iso, .wbfs, .wia, .ciso, .wdf) here: it goes into " + ExtractFolder() + " (about 2 GB).").c_str());
    if (wit.empty())
      Hint("Extracting needs Wiimms ISO Tools: get it from wit.wiimm.de (on Arch Linux: the wiimms-iso-tools package), "
           "or unpack it next to this game, then start the game again.");
    GeneralSection();
  }

  // the volume and the start screen (the start screen's Game page, the game's General page)
  void GeneralSection() {
    settings::User &u = settings::Get();
    Heading("General");
    int vol = (int)std::lround(u.volume * 100);
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
    if (ImGui::SliderInt("Volume", &vol, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) settings::SetVolume(vol / 100.f);
    if (ImGui::IsItemDeactivatedAfterEdit() || (ImGui::IsItemFocused() && ImGui::IsKeyReleased(ImGuiKey_GamepadDpadLeft)) ||
        (ImGui::IsItemFocused() && ImGui::IsKeyReleased(ImGuiKey_GamepadDpadRight)))
      settings::Save();
    bool start = !u.skip_start_screen;
    if (ImGui::Checkbox("Show the start screen when the game starts", &start)) {
      u.skip_start_screen = !start;
      settings::Save();
    }
    Hint("Without it the game starts straight away; the in-game menu (F1, or click the right stick) has the same settings.");
    if (ImGui::Checkbox("Skip the opening screens", &u.skip_opening)) settings::Save();
    Hint("The wrist strap warning and the company logos aren't shown when the game starts: it goes straight to "
         "checking your save, then the title screen.");
    UpdatesSetting();
  }

  // the check for a newer release (Updates): asked once, then a setting
  void UpdatesSetting() {
    Updates &up = TheUpdates();
    if (!up.Known()) return;
    settings::User &u = settings::Get();
    const std::string about = "Once a day the start screen asks GitHub (github.com/" + up.repo +
                              ") whether a newer release is out. Nothing is downloaded or sent besides that question.";
    if (u.check_updates < 0) {
      ImGui::Spacing();
      ImGui::TextUnformatted("Look for new versions?");
      Hint(about.c_str());
      if (ImGui::Button("Yes, once a day")) u.check_updates = 1, settings::Save();
      ImGui::SameLine();
      if (ImGui::Button("No")) u.check_updates = 0, settings::Save();
      return;
    }
    bool on = u.check_updates == 1;
    if (ImGui::Checkbox("Look for new versions", &on)) u.check_updates = on ? 1 : 0, settings::Save();
    std::string st = about;
    if (on) {
      const std::string avail = up.Available();
      if (up.state == 1) st = "Looking...";
      else if (!avail.empty()) st.clear();
      else if (u.update_failed)
        st = "Couldn't find out last time (no connection, or no release published yet); it tries again the next day.";
      else if (u.update_checked) {
        char when[32];
        const std::time_t t = (std::time_t)u.update_checked;
        std::strftime(when, sizeof when, "%Y-%m-%d", std::localtime(&t));
        st = std::string("This is the newest version (checked ") + when + ").";
      }
    }
    if (!st.empty()) Hint(st.c_str());
  }

  // each frame: a finished check kept; a new one started when due (the start screen only)
  void UpdatesPoll() {
    Updates &up = TheUpdates();
    if (!up.Known()) return;
    settings::User &u = settings::Get();
    if (up.state == 2) {
      up.state = 3;
      if (!up.found.empty()) u.update_latest = up.found;
      u.update_failed = up.found.empty();
      u.update_checked = (long long)std::time(nullptr);
      settings::Save();
    }
    if (up.state == 0 && !in_game && u.check_updates == 1 && std::time(nullptr) - u.update_checked >= 24 * 3600) up.Start();
  }

  // under the title: this version, and a newer one when there is
  void VersionLine() {
    Updates &up = TheUpdates();
    std::string sub = in_game ? "Paused" : "Native port";
    if (up.Known()) sub += "   -   v" + (up.version[0] == 'v' ? up.version.substr(1) : up.version);
    Hint(sub.c_str());
    const std::string avail = up.Available();
    if (avail.empty()) return;
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.35f, 0.56f, 0.24f, 1.f), "   %s is out.", avail.c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("Open its page") && SDL_OpenURL(up.Page().c_str()) != 0)
      status = std::string("Couldn't open the browser: ") + SDL_GetError();
  }

  // The camera's pictures as PNG files (the Interface page)
  void PhotosSection() {
    settings::User &u = settings::Get();
    Heading("Photos");
    bool on = u.photos_on;
    if (ImGui::Checkbox("Save the camera's pictures as PNG files", &on)) {
      settings::SetPhotos(on, u.photo_dir);
      settings::Save();
    }
    ImGui::BeginDisabled(!on);
    const std::string shown = u.photo_dir.empty() ? settings::PhotoDefault() : Home(u.photo_dir);
    ImGui::BeginChild("##photodir", ImVec2(0, ImGui::GetFrameHeightWithSpacing() * 1.6f), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
    ImGui::TextWrapped("%s%s", shown.c_str(), u.photo_dir.empty() ? "  (the default)" : "");
    ImGui::EndChild();
    if (ImGui::Button("Choose photo folder...")) {
      browser.want_files = false;
      std::error_code ec;
      std::string start = shown;
      while (!start.empty() && !fs::is_directory(start, ec)) start = fs::path(start).parent_path().string();
      browser.Go(start.empty() ? Home("~") : start);
      browser.open = true;
      ImGui::OpenPopup("Choose the photo folder");
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(u.photo_dir.empty());
    if (ImGui::Button("Use the default")) {
      settings::SetPhotos(u.photos_on, "");
      settings::Save();
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    Hint("Each picture the camera takes is also saved here at the game's drawing resolution (the in-game album "
         "keeps its own copy either way). The folder is made if it isn't there.");
    bool boost = settings::CameraBoost();
    if (ImGui::Checkbox("Draw the camera's view at twice the resolution", &boost)) {
      settings::SetCameraBoost(boost);
      settings::Save();
    }
    Hint("While the camera is out the game is drawn at twice the internal resolution, so its view and the "
         "pictures' PNG files are sharper. It asks more of the graphics card while you aim.");
    PhotoFolderPopup();
  }

  void PhotoFolderPopup() {
    const ImVec2 size = ImGui::GetMainViewport()->WorkSize;
    ImGui::SetNextWindowSize(ImVec2(size.x * 0.8f, size.y * 0.8f), ImGuiCond_Always);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("Choose the photo folder", &browser.open, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) return;
    auto close = [&] {
      browser.open = false;
      ImGui::CloseCurrentPopup();
    };
    if (!ImGui::IsAnyItemActive() && (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight))) {
      close();
      ImGui::EndPopup();
      return;
    }
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputText("##path", browser.typed, sizeof browser.typed, ImGuiInputTextFlags_EnterReturnsTrue))
      browser.Go(browser.typed);
    Hint("Open the folder the pictures should go in, then Use this folder.");
    const float footer = ImGui::GetFrameHeightWithSpacing() * 1.8f;
    ImGui::BeginChild("##list", ImVec2(0, -footer), ImGuiChildFlags_Borders);
    std::string go;
    if (ImGui::Selectable(".. (up a folder)")) go = fs::path(browser.dir).parent_path().string();
    for (const auto &d : browser.subdirs)
      if (ImGui::Selectable((d + "/").c_str())) go = (fs::path(browser.dir) / d).string();
    ImGui::EndChild();
    if (!go.empty()) browser.Go(go);
    if (BigButton("Use this folder", true, ImGui::GetContentRegionAvail().x * 0.5f)) {
      settings::SetPhotos(settings::Get().photos_on, browser.dir);
      settings::Save();
      close();
    }
    ImGui::SameLine();
    if (BigButton("Cancel", false, -1)) close();
    ImGui::EndPopup();
  }

  void ModsFolderPopup() {
    const ImVec2 size = ImGui::GetMainViewport()->WorkSize;
    ImGui::SetNextWindowSize(ImVec2(size.x * 0.8f, size.y * 0.8f), ImGuiCond_Always);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("Choose the mods folder", &browser.open, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) return;
    auto close = [&] {
      browser.open = false;
      ImGui::CloseCurrentPopup();
    };
    if (!ImGui::IsAnyItemActive() && (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight))) {
      close();
      ImGui::EndPopup();
      return;
    }
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputText("##path", browser.typed, sizeof browser.typed, ImGuiInputTextFlags_EnterReturnsTrue))
      browser.Go(browser.typed);
    // (how many mods the open folder holds: a hint that it is the right one)
    int found = 0;
    {
      std::error_code ec;
      for (const auto &d : browser.subdirs) found += fs::exists(fs::path(browser.dir) / d / "mod.json", ec);
    }
    if (found) ImGui::TextColored(ImVec4(0.30f, 0.55f, 0.20f, 1.f), "This folder holds %d mod%s.", found, found == 1 ? "" : "s");
    else Hint("Open the folder your mods are in (each mod a folder with a mod.json), then Use this folder.");
    const float footer = ImGui::GetFrameHeightWithSpacing() * 1.8f;
    ImGui::BeginChild("##list", ImVec2(0, -footer), ImGuiChildFlags_Borders);
    std::string go;
    if (ImGui::Selectable(".. (up a folder)")) go = fs::path(browser.dir).parent_path().string();
    for (const auto &d : browser.subdirs)
      if (ImGui::Selectable((d + "/").c_str())) go = (fs::path(browser.dir) / d).string();
    ImGui::EndChild();
    if (!go.empty()) browser.Go(go);
    if (BigButton("Use this folder", true, ImGui::GetContentRegionAvail().x * 0.5f)) {
      settings::SetModsFolder(browser.dir);
      settings::Save();
      mods = ListMods(), mods_changed = true;
      close();
    }
    ImGui::SameLine();
    if (BigButton("Cancel", false, -1)) close();
    ImGui::EndPopup();
  }

  void ImagePopup() {
    const ImVec2 size = ImGui::GetMainViewport()->WorkSize;
    ImGui::SetNextWindowSize(ImVec2(size.x * 0.8f, size.y * 0.8f), ImGuiCond_Always);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("Choose your disc image", &browser.open, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) return;
    auto close = [&] {
      browser.open = false, browser.want_files = false;
      ImGui::CloseCurrentPopup();
    };
    if (!ImGui::IsAnyItemActive() && (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight))) {
      close();
      ImGui::EndPopup();
      return;
    }
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputText("##path", browser.typed, sizeof browser.typed, ImGuiInputTextFlags_EnterReturnsTrue))
      browser.Go(browser.typed);
    if (image_note.empty()) Hint("Pick the disc image of Harvest Moon: Animal Parade (USA).");
    else ImGui::TextColored(ImVec4(0.75f, 0.25f, 0.15f, 1.f), "%s", image_note.c_str());
    const float footer = ImGui::GetFrameHeightWithSpacing() * 1.8f;
    ImGui::BeginChild("##list", ImVec2(0, -footer), ImGuiChildFlags_Borders);
    std::string go, pick;
    if (ImGui::Selectable(".. (up a folder)")) go = fs::path(browser.dir).parent_path().string();
    for (const auto &d : browser.subdirs)
      if (ImGui::Selectable((d + "/").c_str())) go = (fs::path(browser.dir) / d).string();
    for (const auto &f : browser.files) {
      ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.30f, 0.50f, 0.20f, 1.f));
      if (ImGui::Selectable(f.c_str())) pick = (fs::path(browser.dir) / f).string();
      ImGui::PopStyleColor();
    }
    ImGui::EndChild();
    if (!go.empty()) browser.Go(go);
    if (!pick.empty()) {
      if (EndsWith(Lower(pick), ".rvz")) {
        image_note = "Wiimms ISO Tools can't read .rvz (Dolphin's format). In Dolphin: right-click the game, Convert File, "
                     "Format ISO - then pick the .iso it makes.";
      } else {
        extract.Start(wit, pick);
        close();
      }
    }
    if (BigButton("Cancel", false, -1)) close();
    ImGui::EndPopup();
  }

  void BrowserPopup() {
    const ImVec2 size = ImGui::GetMainViewport()->WorkSize;
    ImGui::SetNextWindowSize(ImVec2(size.x * 0.8f, size.y * 0.8f), ImGuiCond_Always);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("Choose the game folder", &browser.open, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) return;
    if (!ImGui::IsAnyItemActive() && (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight))) {
      browser.open = false;  // (B / Esc: back)
      ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
      return;
    }
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputText("##path", browser.typed, sizeof browser.typed, ImGuiInputTextFlags_EnterReturnsTrue))
      browser.Go(browser.typed);
    const std::string here = FindGameDir(browser.dir), problem = CheckGameDir(here);
    if (problem.empty()) ImGui::TextColored(ImVec4(0.30f, 0.55f, 0.20f, 1.f), "This folder holds the game.");
    else Hint("Open the folder that holds sys and files (or the DATA folder Dolphin made).");
    const float footer = ImGui::GetFrameHeightWithSpacing() * 1.8f;
    ImGui::BeginChild("##list", ImVec2(0, -footer), ImGuiChildFlags_Borders);
    std::string go;
    if (ImGui::Selectable(".. (up a folder)")) go = fs::path(browser.dir).parent_path().string();
    for (const auto &d : browser.subdirs) {
      std::error_code ec;
      const bool game = fs::exists(fs::path(browser.dir) / d / "sys" / "boot.bin", ec) ||
                        fs::exists(fs::path(browser.dir) / d / "DATA" / "sys" / "boot.bin", ec);
      const std::string label = (game ? "[game]  " : "") + d;
      if (ImGui::Selectable(label.c_str())) go = (fs::path(browser.dir) / d).string();
    }
    ImGui::EndChild();
    if (!go.empty()) browser.Go(go);
    ImGui::BeginDisabled(!problem.empty());
    if (BigButton("Use this folder", true, ImGui::GetContentRegionAvail().x * 0.5f)) {
      SetGameDir(browser.dir);
      settings::Get().game_dir = game_dir;
      settings::Save();
      browser.open = false;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (BigButton("Cancel", false, -1)) {
      browser.open = false;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }

  void DisplayTab() {
    Config &c = Config::get();
    settings::User &u = settings::Get();
    bool changed = false;
    const float w = ImGui::GetContentRegionAvail().x * 0.45f;

    Heading("Window");
    if (ImGui::Checkbox("Fullscreen", &c.fullscreen)) changed = true, ApplyWindowShape(window, in_game);
    Hint("F11 switches fullscreen while playing.");
    if (ImGui::Checkbox("Widescreen (16:9)", &c.widescreen)) changed = true, ApplyWindowShape(window, in_game);
    if (in_game) AfterRestart(c.widescreen != g_started.widescreen);

    Heading("Picture");
    char fmt[64];
    std::snprintf(fmt, sizeof fmt, "%%dx  (%dx%d)", 640 * c.internal_resolution, 480 * c.internal_resolution);
    ImGui::SetNextItemWidth(w);
    changed |= ImGui::SliderInt("Internal resolution", &c.internal_resolution, 1, 8, fmt, ImGuiSliderFlags_AlwaysClamp);
    Hint("How sharp the picture is drawn. 2x suits the Steam Deck; higher needs a faster graphics card.");
    if (in_game) AfterRestart(c.internal_resolution != g_started.resolution);
    {
      static const char *const aa[] = {"Off", "2x", "4x", "8x"};
      int i = u.msaa >= 8 ? 3 : u.msaa >= 4 ? 2 : u.msaa >= 2 ? 1 : 0;
      ImGui::SetNextItemWidth(w);
      if (ImGui::Combo("Anti-aliasing", &i, aa, 4)) u.msaa = i ? 1 << i : 0, changed = true;
      Hint("Smooths jagged edges - the cut-out ones too (leaves, grass, hair, fences): their transparent edges "
           "are blended instead of cut. 4x is a good choice; more asks more of the graphics card.");
      if (in_game) AfterRestart(u.msaa != g_started.msaa);
    }
    if (ImGui::Checkbox("Grass fix", &u.grass_fix)) changed = true;
    Hint("Faint edges of fuzzy grass no longer hide the trees, buildings and logs behind them (the original game "
         "sometimes shows the sky there instead). Off looks like the Wii.");
    // (texture packs are mods - "texture_pack" in mod.json - turned on and off in the Mods tab;
    // this is for packs still listed in config.toml's [textures] packs)
    if (!u.packs.empty()) {
      bool tex = u.textures_on;
      if (ImGui::Checkbox("Texture packs from config.toml", &tex)) settings::SetTextures(tex), changed = true;
      if (in_game) AfterRestart(u.textures_on != g_started.textures);
      for (const auto &p : u.packs) Hint(p.c_str());
    }

    Heading("Motion");
    // what smoothing gives on this display: 60 fps, or 120 on one at 120 Hz (or 240) when the game
    // draws the in-between pictures (hle/ap_gameinterp.cpp MaxPictures); on one that isn't a
    // multiple of 60 Hz (144, 165 ...) the game draws a picture for each refresh, or for every
    // other one or third (timed pictures: core/main.cpp)
    int hz = 0;
    const int per = DisplayRefreshes(window, &hz);
    const bool can120 = per >= 2 && per % 2 == 0;
    const bool timed = !per && hz >= 61 && !std::getenv("NWII_NOTIMED");
    const int full = timed ? nwii_smooth_fps(hz, true) : 120, least = timed ? nwii_smooth_fps(hz, false) : 60;
    const bool choice = (can120 || (timed && full != least)) && !c.smoothing_renderer;
    const int top = c.smoothing_renderer ? 60 : (can120 || timed) && c.smooth_120 ? full : least;
    std::string labels[3] = {"Off (30 fps, as on the Wii)",
                             "Auto (up to " + std::to_string(top) + " fps)",
                             "Always (" + std::to_string(top) + " fps)"};
    const char *const smoothing[] = {labels[0].c_str(), labels[1].c_str(), labels[2].c_str()};
    int s = !c.frame_interpolation ? 0 : c.frame_interpolation_always ? 2 : 1;
    ImGui::SetNextItemWidth(w);
    if (ImGui::Combo("Frame smoothing", &s, smoothing, 3)) {
      c.frame_interpolation = s != 0, c.frame_interpolation_always = s == 2;
      if (in_game) nwii_set_smooth_mode(s);
      changed = true;
    }
    {
      std::string h = "The game runs 30 times a second; smoothing draws in-between pictures to fill the display's refreshes. "
                      "Auto draws fewer while the computer can't keep up; Always keeps them.";
      if (hz > 0 && !per && !timed)
        h += " This display runs at " + std::to_string(hz) + " Hz, which isn't a multiple of 60, so smoothing gives 60 fps.";
      else if (timed)
        h += " This display runs at " + std::to_string(hz) + " Hz: each picture is drawn for the moment its refresh "
             "shows it.";
      else if (hz > 0 && !can120)
        h += " On a 120 Hz or faster display it can give more.";
      Hint(h.c_str());
    }
    if (in_game) AfterRestart(c.frame_interpolation && !g_started.interp);
    static const char *const methods[] = {"By the game (exact; needs a fast computer)",
                                          "By the game, blended (experimental; lighter above 60 fps)",
                                          "By the renderer (light, up to 60 fps; for the Steam Deck)"};
    int m = c.smoothing_renderer ? 2 : c.smoothing_blend ? 1 : 0;
    ImGui::BeginDisabled(!c.frame_interpolation);
    ImGui::SetNextItemWidth(w);
    if (ImGui::Combo("Smoothing method", &m, methods, 3)) c.smoothing_renderer = m == 2, c.smoothing_blend = m == 1, changed = true;
    ImGui::EndDisabled();
    Hint("By the game: the game draws each in-between picture itself. Blended: it draws one of them, and the others are worked "
         "out from that one and the real picture (the same up to 60 fps). By the renderer: the game draws once and the renderer "
         "makes the in-between picture from it - much less work for the computer's processor, for slower ones.");
    if (in_game) AfterRestart(c.smoothing_renderer != g_started.renderer_smoothing && g_started.interp);
    if (can120 || (timed && full != least)) {
      const std::string r0 = std::to_string(least) + " fps", r1 = std::to_string(full) + " fps";
      const char *const rates[] = {r0.c_str(), r1.c_str()};
      int r = c.smooth_120 ? 1 : 0;
      ImGui::BeginDisabled(!c.frame_interpolation || !choice);
      ImGui::SetNextItemWidth(w);
      if (ImGui::Combo("Highest frame rate", &r, rates, 2)) c.smooth_120 = r == 1, changed = true;
      ImGui::EndDisabled();
      if (can120)
        Hint(("This display runs at " + std::to_string(hz) + " Hz. 120 fps draws three in-between pictures for each of the "
              "game's instead of one, about three times the processor work; Auto drops to 60 while a scene is too busy.")
                 .c_str());
      else
        Hint(("This display runs at " + std::to_string(hz) + " Hz. " + r1 + " draws a picture for every refresh, " +
              std::to_string((int)std::lround(hz / 30.0 - 1)) + " or so in-between pictures for each of the game's, a lot of "
              "processor work; " + r0 + " draws one for every few. Auto draws fewer while a scene is too busy.")
                 .c_str());
    }
    if (changed) settings::Save();
  }

  // the HUD, map changes and photos
  void InterfaceTab() {
    settings::User &u = settings::Get();
    bool changed = false;
    Heading("On screen");
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
    if (ImGui::SliderInt("HUD size", &u.hud_size, 50, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) changed = true;
    Hint("The clock, money, stamina and the other things shown while you walk around, smaller - each toward its "
         "corner of the screen. Menus and conversations keep their size.");
    if (ImGui::Checkbox("Hide button prompts", &u.hide_prompts)) changed = true;
    Hint("The button prompts in the top-right corner while you walk around (Help, Check, Use...) aren't shown. "
         "Prompts over people and things, and menus' own buttons, stay.");
    if (ImGui::Checkbox("Frame rate counter", &u.show_fps)) changed = true;
    Hint("At the top of the screen: the pictures shown a second, the game's own speed (30 at full speed; the other "
         "pictures are smoothing's in-between ones), and the longest a picture stayed on screen in the last half "
         "second, in milliseconds (yellow from 50: a stutter you can see).");
    if (ImGui::Checkbox("Item menu in the rucksack", &u.hold_from_rucksack)) changed = true;
    Hint("Choosing an item in the rucksack opens a small menu: Hold (your character is holding it when you close the "
         "rucksack), Eat or Drink, Move and Throw Away. Dragging with the mouse still moves an item directly. D-pad down "
         "(the Down arrow key unless you changed it) is a shortcut for Hold.");
    if (ImGui::Checkbox("Quick item buttons", &u.quick_items)) changed = true;
    Hint("Up to six items on buttons of their own. Open the rucksack, highlight an item and press 3, 4, 5, 6, 7 or 8 to "
         "give it that key (again to take it back): a small tag shows it. Then the key takes the item in hand while you "
         "walk around, and puts it away again. With a controller: hold the right trigger and press the D-pad, for the "
         "first four. An upgraded tool keeps its button. They can be changed under Controls, and are kept when you save.");
    if (ImGui::Checkbox("The port's own mouse cursor", &u.own_cursor)) changed = true;
    Hint("A small arrow drawn by the port in place of the desktop's cursor, in the game and this menu. With a "
         "controller connected it goes away when the mouse has been still for a while. (KDE's Shake Cursor effect "
         "can still enlarge the cursor: turn it off in KDE's System Settings.)");
    if (changed) settings::Save();
    CameraSection();
    TransitionsSection();
    PhotosSection();
  }

  // (the mods folder as shown: a relative one - the Steam Deck package's "mods" - from the folder the
  // game runs in)
  static std::string ModsShown(const std::string &dir) {
    if (dir.empty()) return "";
    std::error_code ec;
    const fs::path a = fs::absolute(Home(dir), ec);
    return ec ? Home(dir) : a.lexically_normal().string();
  }

  // a mod's settings under its name: a Settings button, then one control each (mod_settings.h)
  void ModSettings(ModEntry &m) {
    using mod_settings::json;
    ImGui::SameLine();
    if (ImGui::SmallButton(m.show_settings ? "Hide settings" : "Settings")) m.show_settings = !m.show_settings;
    if (m.show_settings) {
      const fs::path dir = m.file.parent_path();
      ImGui::Indent();
      const float w = std::min(ImGui::GetContentRegionAvail().x * 0.6f, 360.f * g_scale);
      for (const json &st : m.settings) {
        const std::string id = st["id"].get<std::string>(), type = st["type"].get<std::string>();
        const std::string label = st.value("label", id);
        ImGui::PushID(id.c_str());
        json cur = m.stored.contains(id) ? mod_settings::Valid(st, m.stored[id]) : json();
        if (cur.is_null()) cur = mod_settings::DefaultOf(st);
        json next;
        if (type == "bool") {
          bool b = cur.get<bool>();
          if (ImGui::Checkbox(label.c_str(), &b)) next = b;
        } else if (type == "choice") {
          const json vals = mod_settings::OptionValues(st);
          int sel = 0;
          std::vector<std::string> names;
          for (size_t i = 0; i < vals.size(); ++i) {
            const json &o = st["options"][i];
            names.push_back(o.is_object() && o.contains("label") ? o["label"].get<std::string>()
                            : vals[i].is_string() ? vals[i].get<std::string>() : vals[i].dump());
            if (vals[i] == cur) sel = (int)i;
          }
          ImGui::SetNextItemWidth(w);
          if (ImGui::BeginCombo(label.c_str(), names.empty() ? "" : names[sel].c_str())) {
            for (size_t i = 0; i < names.size(); ++i)
              if (ImGui::Selectable(names[i].c_str(), (int)i == sel)) next = vals[i];
            ImGui::EndCombo();
          }
        } else {
          const bool ranged = st.contains("min") && st["min"].is_number() && st.contains("max") && st["max"].is_number();
          ImGui::SetNextItemWidth(w);
          if (type == "int") {
            int v = (int)cur.get<long long>();
            const bool ch = ranged ? ImGui::SliderInt(label.c_str(), &v, st["min"].get<int>(), st["max"].get<int>(), "%d",
                                                      ImGuiSliderFlags_AlwaysClamp)
                                   : ImGui::InputInt(label.c_str(), &v);
            if (ch) next = v;
          } else {
            float v = (float)cur.get<double>();
            const double step = st.value("step", 0.0);
            const char *fmt = step >= 1 ? "%.0f" : step >= 0.1 ? "%.1f" : step >= 0.01 ? "%.2f" : "%.3f";
            const bool ch = ranged ? ImGui::SliderFloat(label.c_str(), &v, st["min"].get<float>(), st["max"].get<float>(), fmt,
                                                        ImGuiSliderFlags_AlwaysClamp)
                                   : ImGui::InputFloat(label.c_str(), &v, 0, 0, fmt);
            if (ch) next = step > 0 ? std::round(v / step) * step : (double)v;
          }
        }
        if (!next.is_null()) {
          const json ok = mod_settings::Valid(st, next);
          if (!ok.is_null()) m.stored[id] = ok, m.settings_dirty = true;
        }
        if (st.contains("description") && st["description"].is_string()) {
          ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
          ImGui::TextWrapped("%s", st["description"].get<std::string>().c_str());
          ImGui::PopStyleColor();
        }
        ImGui::PopID();
      }
      if (ImGui::SmallButton("Reset to defaults")) m.stored = json::object(), m.settings_dirty = true;
      ImGui::Unindent();
      // (saved once a slider or field is let go, not every frame of a drag)
      if (m.settings_dirty && !ImGui::IsAnyItemActive()) {
        m.settings_dirty = false;
        if (mod_settings::SaveStored(dir, m.stored)) mods_changed = true;
        else status = "Couldn't save " + (dir / "settings.json").string();
      }
    }
  }

  // a mod's description: one line (cut with "..."), all of it after "more"
  void ModDescription(ModEntry &m) {
    const float avail = ImGui::GetContentRegionAvail().x;
    const std::string &d = m.description;
    const bool fits = d.find('\n') == std::string::npos && ImGui::CalcTextSize(d.c_str()).x <= avail;
    if (fits || m.show_description) {
      Hint(d.c_str());
      if (!fits && ImGui::SmallButton("less")) m.show_description = false;
      return;
    }
    const float more = ImGui::CalcTextSize("more").x + ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetStyle().ItemSpacing.x;
    const float room = avail - more - ImGui::CalcTextSize("...").x;
    size_t n = std::min(d.find('\n'), d.size());
    while (n > 0 && ImGui::CalcTextSize(d.c_str(), d.c_str() + n).x > room) --n;
    while (n > 0 && d[n - 1] != ' ') --n;  // (at a word's end)
    std::string line = d.substr(0, n ? n - 1 : 0);
    while (!line.empty() && std::strchr(".,;:-( ", line.back())) line.pop_back();
    line += "...";
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(line.c_str());
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::SmallButton("more")) m.show_description = true;
  }

  void ModsTab() {
    const Config &c = Config::get();
    const settings::User &u = settings::Get();
    Heading("Mods folder");
    ImGui::BeginChild("##modsdir", ImVec2(0, ImGui::GetFrameHeightWithSpacing() * 1.6f), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
    if (c.mods_folder.empty()) ImGui::TextWrapped("(none chosen)");
    else ImGui::TextWrapped("%s%s", ModsShown(c.mods_folder).c_str(), u.mods_dir.empty() ? "  (the default)" : "");
    ImGui::EndChild();
    if (ImGui::Button("Choose mods folder...")) {
      browser.want_files = false;
      std::error_code ec;
      std::string start = ModsShown(c.mods_folder);
      while (!start.empty() && !fs::is_directory(start, ec)) start = fs::path(start).parent_path().string();
      browser.Go(start.empty() ? Home("~") : start);
      browser.open = true;
      ImGui::OpenPopup("Choose the mods folder");
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(u.mods_dir.empty());
    if (ImGui::Button("Use the default")) {
      settings::SetModsFolder("");
      settings::Save();
      mods = ListMods(), mods_changed = true;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(c.mods_folder.empty());
    const bool open_folder = ImGui::Button("Open mods folder");
    ImGui::EndDisabled();
    ModsFolderPopup();
    if (c.mods_folder.empty()) {
      Hint("Choose the folder your mods are in: each mod is a folder in it with a mod.json.");
      return;
    }
    {
      int on = 0;
      for (const auto &m : mods) on += m.enabled;
      ImGui::Text("%d of %d mod%s on", on, (int)mods.size(), mods.size() == 1 ? "" : "s");
    }
    Hint("Mods apply in this order: a mod lower in the list wins where two change the same thing. The arrows move a mod.");
    if (open_folder) {
      // in the system's file manager (file:// URL, percent-encoded)
      std::string url = "file://";
      for (unsigned char ch : Home(c.mods_folder)) {
        if (std::isalnum(ch) || std::strchr("/-_.~", ch)) url += (char)ch;
        else {
          char hex[4];
          std::snprintf(hex, sizeof hex, "%%%02X", ch);
          url += hex;
        }
      }
      std::error_code ec;
      std::filesystem::create_directories(Home(c.mods_folder), ec);
      if (SDL_OpenURL(url.c_str()) != 0) status = std::string("Couldn't open the mods folder: ") + SDL_GetError();
    }
    if (mods_changed)
      ImGui::TextColored(ImVec4(0.75f, 0.45f, 0.10f, 1.f), "%s",
                         c.mods_builder.empty() ? "Changed: rebuild the mods (apmod.py build) before playing."
                         : in_game              ? "Changed: takes effect after a restart (the mods are rebuilt then)."
                                                : "Changed: the mods are rebuilt when you press Play.");
    g_mods_changed |= in_game && mods_changed;
    ImGui::BeginChild("##mods", ImVec2(0, 0), ImGuiChildFlags_Borders);
    if (ImGui::BeginTable("mods", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("On", ImGuiTableColumnFlags_WidthFixed);
      ImGui::TableSetupColumn("Mod", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn("Order", ImGuiTableColumnFlags_WidthFixed);
      ImGui::TableHeadersRow();
      int move = -1, to = -1;  // (a mod moved by its arrows: from, to)
      for (int i = 0; i < (int)mods.size(); ++i) {
        ModEntry &m = mods[i];
        ImGui::PushID(m.folder.c_str());
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (ImGui::Checkbox("##on", &m.enabled)) {
          if (SetModKey(m.file, "enabled", m.enabled ? "true" : "false")) mods_changed = true;
          else status = "Couldn't change " + m.file.string();
        }
        ImGui::TableNextColumn();
        if (!m.enabled) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(m.name.c_str());
        if (!m.enabled) ImGui::PopStyleColor();
        // (what kind of mod: tags after its name)
        for (const char *tag : {m.texture_pack ? "texture pack" : nullptr, m.script ? "script" : nullptr}) {
          if (!tag) continue;
          ImGui::SameLine();
          ImGui::TextColored(ImVec4(0.35f, 0.56f, 0.24f, 1.f), "[%s]", tag);
        }
        if (!m.settings.empty()) ModSettings(m);
        if (!m.description.empty()) ModDescription(m);
        if (!m.error.empty()) ImGui::TextColored(ImVec4(0.75f, 0.25f, 0.15f, 1.f), "mod.json: %s", m.error.c_str());
        ImGui::TableNextColumn();
        ImGui::BeginDisabled(i == 0);
        if (ImGui::ArrowButton("##up", ImGuiDir_Up)) move = i, to = i - 1;
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(i + 1 == (int)mods.size());
        if (ImGui::ArrowButton("##down", ImGuiDir_Down)) move = i, to = i + 1;
        ImGui::EndDisabled();
        ImGui::PopID();
      }
      ImGui::EndTable();
      // a move: the mods numbered again in their new order ("priority" in each mod.json that changes)
      if (move >= 0) {
        std::swap(mods[move], mods[to]);
        for (int i = 0; i < (int)mods.size(); ++i) {
          if (mods[i].priority == i) continue;
          if (SetModKey(mods[i].file, "priority", std::to_string(i))) mods[i].priority = i, mods_changed = true;
          else status = "Couldn't change " + mods[i].file.string();
        }
      }
    }
    ImGui::EndChild();
  }

  // in the game: resume, sound, restart, quit
  std::string confirm;  // "restart" / "quit" while asking

  // the free camera in play (hle/ap_orbit.cpp)
  void CameraSection() {
    settings::User &u = settings::Get();
    Heading("Free camera (experimental)");
    if (ImGui::Checkbox("Turn the camera yourself outdoors", &u.play_camera)) settings::Save();
    Hint("Turn the camera around your character with a controller's right stick, or tap the middle mouse button and "
         "move the mouse (the wheel zooms); tap it again to stop. Z and X turn it too, and R gives the game's camera back (the Controls "
         "tab has them all). Indoors, in events and when you come to a new area the game's own camera is used. "
         "The game was made to be seen from one side: some scenery has no back, and the next area isn't there until "
         "you walk into it.");
    if (!u.play_camera) return;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
    ImGui::SliderInt("Turning speed", &u.play_camera_speed, 25, 200, "%d%%", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemDeactivatedAfterEdit() || (ImGui::IsItemFocused() && ImGui::IsKeyReleased(ImGuiKey_GamepadDpadLeft)) ||
        (ImGui::IsItemFocused() && ImGui::IsKeyReleased(ImGuiKey_GamepadDpadRight)))
      settings::Save();
    if (ImGui::Checkbox("Turn left and right the other way round", &u.play_camera_flip_x)) settings::Save();
    if (ImGui::Checkbox("Tilt up and down the other way round", &u.play_camera_flip_y)) settings::Save();
    if (ImGui::Checkbox("Follow behind while walking", &u.play_camera_follow)) settings::Save();
    Hint("The camera slowly swings round behind your character as you walk, unless you're turning it.");
  }

  // map changes: the waits the game puts around loading (ap_transitions.cpp)
  void TransitionsSection() {
    settings::User &u = settings::Get();
    Heading("Map changes");
    if (ImGui::Checkbox("Quicker fade-out", &u.quick_fade)) settings::Save();
    Hint("Going through a door, the game waits for the music to fade out before it loads the next place (about "
         "a second of black screen). This fades the music out faster, so the wait is short.");
    static const char *const cards[] = {"As the game shows it", "Briefly", "Off"};
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
    if (ImGui::Combo("Place name card", &u.area_card, cards, 3)) settings::Save();
    Hint("The card with the place's name shown after loading (\"Memoria Farm\"): normally up for 1.5 seconds "
         "after it opens; briefly, 0.4 seconds; off, not shown - the place appears straight away.");
  }

  // the player's hair and eye colours (runtime/looks.h), kept with the save
  float pick_hsv[2][3] = {};   // the sliders' hue, saturation and brightness (hue kept while grey)
  float pick_rgb[2][3] = {-1, -1, -1};

  bool ColourSection(int k, const char *title, const char *toggle, bool &on, float *rgb,
                     const std::vector<std::pair<const char *, uint32_t>> &presets) {
    Heading(title);
    bool changed = ImGui::Checkbox(toggle, &on);
    if (!on) return changed;
    // the sliders follow a colour set elsewhere (a swatch, a save loaded)
    if (std::memcmp(pick_rgb[k], rgb, sizeof pick_rgb[k])) {
      float h, s, v;
      ImGui::ColorConvertRGBtoHSV(rgb[0], rgb[1], rgb[2], h, s, v);
      if (s > 0.001f) pick_hsv[k][0] = h;
      pick_hsv[k][1] = s, pick_hsv[k][2] = v;
      std::memcpy(pick_rgb[k], rgb, sizeof pick_rgb[k]);
    }
    const float sw = ImGui::GetFrameHeight() * 1.3f;
    for (size_t i = 0; i < presets.size(); ++i) {
      const uint32_t c = presets[i].second;
      const ImVec4 col((c >> 16 & 255) / 255.f, (c >> 8 & 255) / 255.f, (c & 255) / 255.f, 1.f);
      if (i && ImGui::GetContentRegionAvail().x > sw * 1.2f) ImGui::SameLine();
      ImGui::PushID((int)i);
      if (ImGui::ColorButton(presets[i].first, col, ImGuiColorEditFlags_NoAlpha, ImVec2(sw, sw))) {
        rgb[0] = col.x, rgb[1] = col.y, rgb[2] = col.z;
        changed = true;
      }
      ImGui::PopID();
    }
    float *hsv = pick_hsv[k];
    const float w = ImGui::GetContentRegionAvail().x * 0.45f;
    bool moved = false;
    ImGui::SetNextItemWidth(w);
    moved |= ImGui::SliderFloat("Hue", &hsv[0], 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetNextItemWidth(w);
    moved |= ImGui::SliderFloat("Saturation", &hsv[1], 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetNextItemWidth(w);
    moved |= ImGui::SliderFloat("Brightness", &hsv[2], 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    if (moved) {
      ImGui::ColorConvertHSVtoRGB(hsv[0], hsv[1], hsv[2], rgb[0], rgb[1], rgb[2]);
      std::memcpy(pick_rgb[k], rgb, sizeof pick_rgb[k]);
      changed = true;
    }
    ImGui::SameLine();
    ImGui::ColorButton("##now", ImVec4(rgb[0], rgb[1], rgb[2], 1.f), ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_NoTooltip,
                       ImVec2(sw * 1.6f, sw));
    return changed;
  }

  // skin: a tone from light to deep and a warmth, not any colour (looks::SkinTone)
  float skin_tone = 0.4f, skin_warmth = 0.f, skin_seen[3] = {-1, -1, -1};

  bool SkinSection(looks::Colors &c) {
    Heading("Skin");
    bool changed = ImGui::Checkbox("Change the skin tone", &c.skin_on);
    if (!c.skin_on) return changed;
    if (std::memcmp(skin_seen, c.skin, sizeof skin_seen)) {
      looks::ToneOf(c.skin, &skin_tone, &skin_warmth);
      std::memcpy(skin_seen, c.skin, sizeof skin_seen);
    }
    const float sw = ImGui::GetFrameHeight() * 1.3f;
    static const float tones[] = {0.04f, 0.18f, 0.32f, 0.46f, 0.6f, 0.74f, 0.88f, 1.f};
    for (int i = 0; i < 8; ++i) {
      float rgb[3];
      looks::SkinTone(tones[i], 0, rgb);
      if (i) ImGui::SameLine();
      ImGui::PushID(i);
      if (ImGui::ColorButton("##tone", ImVec4(rgb[0], rgb[1], rgb[2], 1), ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_NoTooltip,
                             ImVec2(sw, sw))) {
        skin_tone = tones[i], skin_warmth = 0, changed = true;
        looks::SkinTone(skin_tone, skin_warmth, c.skin);
        std::memcpy(skin_seen, c.skin, sizeof skin_seen);
      }
      ImGui::PopID();
    }
    const float w = ImGui::GetContentRegionAvail().x * 0.45f;
    bool moved = false;
    ImGui::SetNextItemWidth(w);
    moved |= ImGui::SliderFloat("Tone (light - deep)", &skin_tone, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetNextItemWidth(w);
    moved |= ImGui::SliderFloat("Warmth (cool - warm)", &skin_warmth, -1.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    if (moved) {
      looks::SkinTone(skin_tone, skin_warmth, c.skin);
      std::memcpy(skin_seen, c.skin, sizeof skin_seen);
      changed = true;
    }
    ImGui::SameLine();
    ImGui::ColorButton("##now", ImVec4(c.skin[0], c.skin[1], c.skin[2], 1.f), ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_NoTooltip,
                       ImVec2(sw * 1.6f, sw));
    return changed;
  }

  // the children's skin (looks::Kids)
  bool ChildrenSection(looks::Colors &c) {
    Heading("Children's skin");
    if (looks::MaskState() == looks::Masks::Ready && !looks::HasKids()) {
      Hint("This needs newer masks: update the mod builder (or copy its looks-masks folder here again).");
      return false;
    }
    bool changed = false;
    static const char *const names[4] = {"Original", "Like you", "Mix of both parents", "Like your spouse"};
    for (int k = 0; k < 4; ++k) {
      if (k) ImGui::SameLine();
      if (ImGui::RadioButton(names[k], (int)c.kids == k)) c.kids = (looks::Kids)k, changed = true;
    }
    if (looks::HasOddEyes()) changed |= ImGui::Checkbox("One gold eye, like the Wizard", &c.kids_eye);
    if (c.kids == looks::Kids::Original) return changed;
    if (c.kids == looks::Kids::Mix) {
      ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
      changed |= ImGui::SliderFloat("Mix (you - your spouse)", &c.kids_mix, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    }
    looks::KidTones t;
    if (looks::Tones(c, &t)) {
      const float sw = ImGui::GetFrameHeight() * 1.3f;
      auto show = [&](const char *id, const char *label, const float *rgb) {
        ImGui::ColorButton(id, ImVec4(rgb[0], rgb[1], rgb[2], 1), ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_NoTooltip, ImVec2(sw, sw));
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
      };
      if (t.spouse_name.empty()) {
        Hint("You aren't married yet: this waits until you have a child.");
      } else {
        show("##you", "You", t.player);
        ImGui::SameLine(0, sw);
        show("##child", "Your children", t.child);
        ImGui::SameLine(0, sw);
        show("##spouse", t.spouse_name.c_str(), t.spouse);
      }
    }
    return changed;
  }

  void CharacterTab() {
    const int look = looks::CurrentLook();
    Heading("Your character");
    if (look < 0) {
      Hint("Load a save or start a new game first: the colours are kept with each save.");
      return;
    }
    ImGui::Text("Look: %s", looks::LookName(look));
    std::string msg;
    const looks::Masks st = looks::MaskState(&msg);
    if (st == looks::Masks::Making) Hint(msg.c_str());
    else if (st == looks::Masks::Failed) {
      ImGui::PushTextWrapPos(0);
      ImGui::TextColored(ImVec4(0.75f, 0.25f, 0.15f, 1.f), "%s", msg.c_str());
      ImGui::PopTextWrapPos();
    }
    looks::Colors c = looks::Get();
    bool changed = false;
    PushID("hair");
    changed |= ColourSection(0, "Hair", "Change the hair colour", c.hair_on, c.hair,
                             {{"Black", 0x26252B}, {"Dark brown", 0x4A3021}, {"Brown", 0x7A4E2D}, {"Auburn", 0x8E3B24},
                              {"Ginger", 0xC2622D}, {"Blonde", 0xEDCC78}, {"Platinum", 0xE8E2CF}, {"Grey", 0x9A9A9E},
                              {"Pink", 0xE86FA6}, {"Blue", 0x4F7FD8}, {"Green", 0x4FA060}, {"Purple", 0x8A5BC9}});
    ImGui::PopID();
    PushID("eyes");
    changed |= ColourSection(1, "Eyes", "Change the eye colour", c.eyes_on, c.eyes,
                             {{"Brown", 0x6B3E22}, {"Hazel", 0x8E7436}, {"Amber", 0xC98A2B}, {"Green", 0x3FA05A},
                              {"Blue", 0x3A7BD5}, {"Grey", 0x8C98A4}, {"Violet", 0x8A5BC9}, {"Red", 0xC23B3B}});
    ImGui::PopID();
    ImGui::PushID("skin");
    changed |= SkinSection(c);
    ImGui::PopID();
    ImGui::PushID("kids");
    changed |= ChildrenSection(c);
    ImGui::PopID();
    if (changed) looks::Set(c);
    ImGui::Spacing();
    Hint("The colours are kept with this save the next time you save in the game (your diary).");
    // hand-edited masks (looks.h): shown once that folder exists
    std::error_code ec;
    if (st == looks::Masks::Ready && fs::is_directory(looks::EditsFolder(), ec)) {
      Heading("Masks");
      if (ImGui::Button("Reload edited masks")) looks::ReloadMasks();
      Hint(("Hand-edited masks from " + looks::EditsFolder() + " (red: hair, green: eyes, blue: skin) replace the others of the same name.").c_str());
    }
  }

  static void PushID(const char *id) { ImGui::PushID(id); }

  void GeneralTab() {
    GeneralSection();
    Heading("Game");
    Hint("The game keeps your progress only when you save in it (your diary at home).");
    const bool paused = OverlayPaused();
    if (!paused) Hint("Waiting for the game to pause...");
    ImGui::BeginDisabled(!paused);
    if (NeedsRestart()) {
      ImGui::TextColored(ImVec4(0.75f, 0.45f, 0.10f, 1.f), "Some changes take effect after a restart.");
      if (ImGui::Button("Restart the game")) confirm = "restart";
      ImGui::SameLine();
    }
    if (ImGui::Button("Quit the game")) confirm = "quit";
    ImGui::EndDisabled();
    if (!confirm.empty()) ImGui::OpenPopup("Sure?");
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Sure?", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
      ImGui::TextUnformatted(confirm == "restart" ? "Restart the game now?" : "Quit the game now?");
      Hint("Anything since you last saved in the game is lost.");
      if (BigButton(confirm == "restart" ? "Restart" : "Quit", true, 220.f * g_scale)) {
        settings::Save();
        if (confirm == "restart") Restart();
        SDL_Event q{};
        q.type = SDL_QUIT;
        SDL_PushEvent(&q);
        confirm.clear();
        ImGui::CloseCurrentPopup();
      }
      ImGui::SameLine();
      if (BigButton("Cancel", false, 220.f * g_scale) || ImGui::IsKeyPressed(ImGuiKey_Escape) ||
          ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight)) {
        confirm.clear();
        ImGui::CloseCurrentPopup();
      }
      ImGui::EndPopup();
    }
  }

  // ---- the buttons (runtime/controls.h): pick a control's input, then press the new one
  int ctl_dev = controls::Keyboard;
  struct Capture {
    bool on = false;
    controls::Device dev = controls::Keyboard;
    std::string id, label;
    int slot = -1;  // the input replaced (-1: one added)
    double t0 = 0;
  } capture;

  void StartCapture(controls::Device d, const controls::Control &c, int slot) {
    capture = {true, d, c.id, c.label, slot, ImGui::GetTime()};
    g_capturing = true;
    // (the press is for the binding, not for moving about the menu)
    ImGui::GetIO().ConfigFlags &= ~(ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad);
  }
  bool pad_wait = false;  // (after a capture: the controller drives the menu again once let go)
  void EndCapture() {
    capture.on = false;
    g_capturing = false;
    // (ImGui reads the controller by polling; a button still down when it starts again would count
    // as a new press - and press the binding again)
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    pad_wait = true;
  }

  // a window event, before the menu sees it: true = it was the press being waited for (or Esc)
  bool OnEvent(const SDL_Event &e) {
    if (!capture.on) return false;
    if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE) {
      EndCapture();
      return true;
    }
    const std::string in = controls::InputFromEvent(capture.dev, &e);
    if (!in.empty()) {
      std::vector<std::string> list = controls::Get(capture.dev, capture.id);
      list.erase(std::remove(list.begin(), list.end(), in), list.end());
      if (capture.slot >= 0 && capture.slot < (int)list.size()) list[capture.slot] = in;
      else list.push_back(in);
      controls::Set(capture.dev, capture.id, list);
      settings::Save();
      EndCapture();
      return true;
    }
    // (other presses don't reach the menu while it waits)
    return e.type == SDL_KEYDOWN || e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_CONTROLLERBUTTONDOWN ||
           e.type == SDL_CONTROLLERAXISMOTION;
  }

  void ControlsTab() {
    {
      static const char *const kinds[] = {"The game's own (Wii)", "Your keys or controller", "Your keys or Xbox buttons",
                                          "Your keys or PlayStation buttons", "Your keys or Nintendo buttons",
                                          "Your keys or Steam Deck buttons"};
      ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
      if (ImGui::Combo("Button pictures in the game", &settings::Get().button_pictures, kinds, 6)) settings::Save();
    }
    const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) / 2;
    for (int d = 0; d < 2; ++d) {
      if (d) ImGui::SameLine();
      const bool sel = ctl_dev == d;
      if (sel) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.42f, 0.66f, 0.30f, 1.f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.50f, 0.74f, 0.36f, 1.f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
      }
      if (ImGui::Button(d == 0 ? "Keyboard and mouse (Wii Remote and Nunchuk)" : "Controller (Classic Controller)", ImVec2(half, 0)))
        ctl_dev = d;
      if (sel) ImGui::PopStyleColor(3);
    }
    const auto dev = (controls::Device)ctl_dev;
    Hint(dev == controls::Keyboard
             ? "Used when no controller is connected. The mouse is the pointer. Select an input to change it, x to remove it, + to add one."
             : "Used when a controller is connected; the sticks are the sticks. F1 on the keyboard also opens this menu.");
    if (ImGui::Button("Back to the defaults")) {
      controls::ResetToDefaults(dev);
      settings::Save();
    }
    ImGui::BeginChild("##binds", ImVec2(0, 0), ImGuiChildFlags_Borders);
    if (static const char *scroll = std::getenv("NWII_UISCROLL"); scroll) ImGui::SetScrollY(ImGui::GetScrollMaxY() * std::atof(scroll));  // (tests)
    if (ImGui::BeginTable("binds", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("Control", ImGuiTableColumnFlags_WidthStretch, 1.f);
      ImGui::TableSetupColumn("Inputs", ImGuiTableColumnFlags_WidthStretch, 2.f);
      ImGui::TableHeadersRow();
      for (const controls::Control &c : controls::Controls(dev)) {
        ImGui::PushID(c.id);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::TextWrapped("%s", c.label);  // (the photo camera's are longer than the column)
        ImGui::TableNextColumn();
        const std::vector<std::string> list = controls::Get(dev, c.id);
        const ImVec2 square(ImGui::GetFrameHeight(), ImGui::GetFrameHeight());  // (the x and + buttons)
        for (int i = 0; i < (int)list.size(); ++i) {
          ImGui::PushID(i);
          if (i) ImGui::SameLine();
          if (ImGui::Button(controls::DisplayName(dev, list[i]).c_str())) StartCapture(dev, c, i);
          ImGui::SameLine(0, 2.f * g_scale);
          // (red: it takes the input away)
          ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.80f, 0.30f, 0.24f, 1.f));
          ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.88f, 0.38f, 0.30f, 1.f));
          ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.68f, 0.22f, 0.18f, 1.f));
          ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
          const bool remove = ImGui::Button("x", square);
          ImGui::PopStyleColor(4);
          if (remove) {
            std::vector<std::string> l = list;
            l.erase(l.begin() + i);
            controls::Set(dev, c.id, l);
            settings::Save();
          }
          ImGui::PopID();
        }
        if (list.size() < 4) {
          if (!list.empty()) ImGui::SameLine();
          // (green: it adds one)
          ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.42f, 0.66f, 0.30f, 1.f));
          ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.50f, 0.74f, 0.36f, 1.f));
          ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.35f, 0.56f, 0.24f, 1.f));
          ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
          const bool add = list.empty() ? ImGui::Button("+ (none)") : ImGui::Button("+", square);
          ImGui::PopStyleColor(4);
          if (add) StartCapture(dev, c, -1);
        }
        ImGui::PopID();
      }
      ImGui::EndTable();
    }
    ImGui::EndChild();
    // waiting for the press
    if (capture.on) {
      const double left = 5.0 - (ImGui::GetTime() - capture.t0);
      if (left <= 0) EndCapture();
      ImGui::OpenPopup("Press");
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Press", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar)) {
      if (!capture.on) ImGui::CloseCurrentPopup();
      ImGui::Text("%s", capture.label.c_str());
      ImGui::TextUnformatted(capture.dev == controls::Keyboard ? "Press a key or a mouse button..." : "Press a button on the controller...");
      Hint(("Esc: cancel   (" + std::to_string((int)std::ceil(std::max(0.0, 5.0 - (ImGui::GetTime() - capture.t0)))) + ")").c_str());
      ImGui::EndPopup();
    }
  }

  // one frame; returns 1 = play, -1 = quit, 0 = carry on
  int Frame() {
    if (pad_wait && !PadHeld()) {
      pad_wait = false;
      ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    }
    const ImGuiViewport *vp = ImGui::GetMainViewport();
    // the backdrop: a soft sky over a meadow (in the game: the game, dimmed)
    ImDrawList *bg = ImGui::GetBackgroundDrawList();
    const ImVec2 a = vp->Pos, b(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y);
    const float horizon = a.y + vp->Size.y * 0.62f;
    if (in_game) bg->AddRectFilled(a, b, IM_COL32(20, 16, 10, 140));
    if (in_game) ImGui::SetNextWindowBgAlpha(1.f);  // (the game's own text would show through)
    else bg->AddRectFilledMultiColor(a, ImVec2(b.x, horizon), IM_COL32(134, 196, 236, 255), IM_COL32(134, 196, 236, 255),
                                IM_COL32(214, 236, 246, 255), IM_COL32(214, 236, 246, 255));
    if (!in_game) bg->AddRectFilledMultiColor(ImVec2(a.x, horizon), b, IM_COL32(150, 200, 104, 255), IM_COL32(150, 200, 104, 255),
                                IM_COL32(104, 160, 70, 255), IM_COL32(104, 160, 70, 255));

    const float width = std::min(vp->Size.x - 40.f * g_scale, 980.f * g_scale);
    const float height = std::min(vp->Size.y - 40.f * g_scale, 720.f * g_scale);
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);
    ImGui::Begin("##start", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    if (g_title_font) ImGui::PushFont(g_title_font);
    ImGui::TextUnformatted("Harvest Moon: Animal Parade");
    if (g_title_font) ImGui::PopFont();
    UpdatesPoll();
    VersionLine();
    ImGui::Spacing();

    // the tabs (L1 / R1 or Ctrl+Tab on a keyboard switch them)
    static const char *const start_tabs[] = {"Game", "Display", "Interface", "Mods", "Controls"};
    static const char *const game_tabs[] = {"General", "Character", "Display", "Interface", "Mods", "Controls"};
    const char *const *tabs = in_game ? game_tabs : start_tabs;
    const int ntabs = in_game ? 6 : 5;
    if (tab >= ntabs) tab = 0;
    if (!ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) && !capture.on) {
      if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1)) tab = (tab + ntabs - 1) % ntabs;
      if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1)) tab = (tab + 1) % ntabs;
    }
    const float tw = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * (ntabs - 1)) / ntabs;
    for (int i = 0; i < ntabs; ++i) {
      if (i) ImGui::SameLine();
      const bool sel = i == tab;
      if (sel) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.42f, 0.66f, 0.30f, 1.f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.50f, 0.74f, 0.36f, 1.f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
      }
      if (ImGui::Button(tabs[i], ImVec2(tw, 0))) tab = i;
      if (sel) ImGui::PopStyleColor(3);
    }
    ImGui::Separator();

    const float footer = ImGui::GetFrameHeight() * 1.5f + ImGui::GetStyle().ItemSpacing.y * 3 + ImGui::GetTextLineHeightWithSpacing();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("##page", ImVec2(0, -footer), ImGuiChildFlags_None);
    ImGui::PopStyleColor();
    // NWII_UISCROLL=<0..1>: the page scrolled that far (tests: NWII_UISHOT pictures of a long page's end)
    if (static const char *scroll = std::getenv("NWII_UISCROLL"); scroll) ImGui::SetScrollY(ImGui::GetScrollMaxY() * std::atof(scroll));
    const std::string page = tabs[tab];
    if (page == "Game") GameTab();
    else if (page == "General") GeneralTab();
    else if (page == "Character") CharacterTab();
    else if (page == "Display") DisplayTab();
    else if (page == "Interface") InterfaceTab();
    else if (page == "Mods") ModsTab();
    else ControlsTab();
    ImGui::EndChild();

    ImGui::Separator();
    if (!status.empty()) ImGui::TextColored(ImVec4(0.75f, 0.25f, 0.15f, 1.f), "%s", status.c_str());
    else Hint(in_game ? "A / Enter: choose    B / Esc: back to the game    L1 / R1: switch tabs"
                      : "A / Enter: choose    B / Esc: back    L1 / R1: switch tabs");
    int result = 0;
    if (in_game) {
      if (BigButton("Resume", true, -1)) close = true;
      if (!ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) && !ImGui::IsAnyItemActive() && !capture.on &&
          (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)))
        close = true;  // (B / Esc: back to the game)
      ImGui::End();
      return 0;
    }
    ImGui::BeginDisabled(!game_problem.empty() || extract.state == Extractor::Running);
    if (BigButton("Play", true, ImGui::GetContentRegionAvail().x * 0.7f)) result = 1;
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (BigButton("Quit", false, -1)) result = -1;
    ImGui::End();
    return result;
  }
};

void SavePicture(SDL_Window *window, const char *path) {
  int w = 0, h = 0;
  SDL_GL_GetDrawableSize(window, &w, &h);
  std::vector<unsigned char> px((size_t)w * h * 3);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, px.data());
  if (FILE *f = std::fopen(path, "wb")) {
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = h - 1; y >= 0; --y) std::fwrite(&px[(size_t)y * w * 3], 1, (size_t)w * 3, f);
    std::fclose(f);
  }
}

}  // namespace

std::string FindGameDir(const std::string &d) {
  std::error_code ec;
  const fs::path p = Home(d);
  if (!d.empty() && !fs::exists(p / "sys", ec) && fs::exists(p / "DATA" / "sys", ec)) return (p / "DATA").string();
  return d.empty() ? d : p.string();
}

std::string CheckGameDir(const std::string &dir) {
  std::error_code ec;
  if (dir.empty()) return "Choose the folder with the game's files.";
  const fs::path p = Home(dir);
  if (!fs::is_directory(p, ec)) return "That folder doesn't exist.";
  if (!fs::exists(p / "sys" / "boot.bin", ec) || !fs::exists(p / "sys" / "main.dol", ec))
    return "No game here: the folder should hold sys (with boot.bin and main.dol) and files.";
  if (!fs::is_directory(p / "files", ec)) return "The files folder is missing.";
  char id[7] = {};
  if (std::ifstream f(p / "sys" / "boot.bin", std::ios::binary); f)
    if (!f.read(id, 6)) id[0] = 0;
  if (std::strcmp(id, "RBIEE9") != 0)
    return std::string("This is another game or version (") + (id[0] ? id : "unreadable") +
           "): the port needs the USA disc of Animal Parade (RBIEE9).";
  // The port is a translation of one exact main.dol: another one with the same ID (another
  // revision, or a patched copy) would misbehave in ways that are hard to trace. NWII_ANYDOL=1
  // skips the check. (Checked once per file state: the folder browser asks about many folders.)
  if (!std::getenv("NWII_ANYDOL")) {
    const fs::path dol = p / "sys" / "main.dol";
    const uint64_t size = fs::file_size(dol, ec);
    const auto time = fs::last_write_time(dol, ec).time_since_epoch().count();
    static std::map<std::string, std::pair<long long, bool>> checked;  // path -> (time, matches)
    auto it = checked.find(dol.string());
    if (it == checked.end() || it->second.first != (long long)time) {
      bool same = size == kDolSize;
      if (same) {
        const std::string data = ReadFile(dol);
        same = data.size() == kDolSize && XXH64(data.data(), data.size(), 0) == kDolHash;
      }
      it = checked.insert_or_assign(dol.string(), std::make_pair((long long)time, same)).first;
    }
    if (!it->second.second)
      return "This copy's main.dol is not the one the port was made from (another revision of the "
             "game, or a modified copy). The port needs an unmodified USA disc (RBIEE9).";
  }
  return "";
}

bool WantStartScreen() {
  if (const char *e = std::getenv("NWII_START")) return std::atoi(e) != 0;
  if (std::getenv("NWII_INPUT_REPLAY") || std::getenv("NWII_HEADLESS")) return false;
  if (const char *v = std::getenv("SDL_VIDEODRIVER"); v && !std::strcmp(v, "offscreen")) return false;
  return !settings::Get().skip_start_screen;
}

bool StartScreen(SDL_Window *window) {
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
  SetUpStyle(window);
  ImGui_ImplSDL2_InitForOpenGL(window, SDL_GL_GetCurrentContext());
  ImGui_ImplOpenGL3_Init("#version 150");

  Screen s{window};
  s.SetGameDir(Config::get().game_dir);
  s.mods = ListMods();
  const char *shot = std::getenv("NWII_UISHOT");
  const bool play_after = std::getenv("NWII_UIPLAY") != nullptr;  // (tests: then Play)
  if (const char *t = std::getenv("NWII_UITAB")) s.tab = std::clamp(std::atoi(t), 0, 5);
  if (const char *x = std::getenv("NWII_UIEXTRACT"); x && !s.wit.empty()) s.extract.Start(s.wit, x);  // (tests)
  int result = 0, frames = 0;
  bool shot_taken = false;
  while (!result) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
      if (!s.OnEvent(e)) ImGui_ImplSDL2_ProcessEvent(&e);
      if (e.type == SDL_QUIT) result = -1;
      if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_F11) {
        Config::get().fullscreen = !Config::get().fullscreen;
        ApplyWindowShape(window, false);
      }
    }
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    ImGui::NewFrame();
    const bool settled = s.extract.state != Extractor::Running;  // (as drawn this frame)
    if (const int r = s.Frame()) result = r;
    ImGui::Render();
    int dw = 0, dh = 0;
    SDL_GL_GetDrawableSize(window, &dw, &dh);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, dw, dh);
    glClearColor(0.53f, 0.77f, 0.93f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    ++frames;
    if (shot && frames >= 8 && settled && !shot_taken) {
      shot_taken = true;
      SavePicture(window, shot);
      result = play_after ? 1 : -1;
    } else if (play_after && frames >= 8 && s.game_problem.empty() && s.extract.state != Extractor::Running) {
      result = 1;
    }
    SDL_GL_SwapWindow(window);
  }
  ImGui_ImplOpenGL3_Shutdown();
  ImGui_ImplSDL2_Shutdown();
  ImGui::DestroyContext();
  if (result > 0) {
    Config::get().game_dir = s.game_dir;
    settings::Save();
    std::cout << "[Start] playing from " << s.game_dir << std::endl;
  }
  return result > 0;
}

// ---- the in-game menu
namespace {

std::atomic<bool> g_open{false}, g_paused{false};
std::mutex g_events_mu;
std::vector<SDL_Event> g_events;  // from the main thread, for the presenting thread's menu
std::vector<std::string> g_args;
std::unique_ptr<Screen> g_menu;   // (and its ImGui context, made on the presenting thread)
int g_built_w = 0, g_built_h = 0;  // the window size its fonts were made for

void Restart() { host::Restart(g_args); }

// a key, mouse button or controller button still held (the one that closed the menu, say)
bool AnythingHeld() {
  int n = 0;
  const Uint8 *k = SDL_GetKeyboardState(&n);
  for (int i = 0; i < n; ++i)
    if (k[i]) return true;
  if (SDL_GetMouseState(nullptr, nullptr)) return true;
  if (PadHeld()) return true;
  return false;
}

}  // namespace

void SetCommandLine(int argc, char **argv) { g_args.assign(argv, argv + argc); }

void MarkStarted() {
  const Config &c = Config::get();
  g_started = {c.internal_resolution, c.frame_interpolation, c.widescreen, settings::Get().textures_on, c.smoothing_renderer,
               settings::Get().msaa};
}

bool OverlayEvent(const SDL_Event &e) {
  const bool toggle = (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_F1 && !e.key.repeat) ||
                      (e.type == SDL_CONTROLLERBUTTONDOWN && controls::ControllerButtonIs("menu", e.cbutton.button));
  if (toggle && !g_capturing) {
    g_open = !g_open;
    std::cout << (g_open ? "[Menu] open" : "[Menu] closed") << std::endl;
    return true;
  }
  // (while closed only releases go on, so the menu doesn't think a key is still down next time)
  const bool release = e.type == SDL_KEYUP || e.type == SDL_MOUSEBUTTONUP || e.type == SDL_CONTROLLERBUTTONUP ||
                       e.type == SDL_CONTROLLERDEVICEADDED || e.type == SDL_CONTROLLERDEVICEREMOVED || e.type == SDL_WINDOWEVENT;
  if (g_open || release) {
    std::lock_guard<std::mutex> l(g_events_mu);
    g_events.push_back(e);
  }
  return false;
}

bool OverlayOpen() { return g_open; }
bool OverlayPaused() { return g_paused; }

namespace {
std::atomic<bool> g_own_cursor{false};
// the port's own cursor: a plain arrow, its tip at the mouse, sized for the window's height
void DrawCursor() {
  int mx = 0, my = 0;
  SDL_GetMouseState(&mx, &my);
  const float k = std::max(1.f, ImGui::GetIO().DisplaySize.y / 900.f) * 1.15f;
  const ImVec2 o((float)mx, (float)my);
  auto at = [&](float x, float y) { return ImVec2(o.x + (x + 0.4f) * k, o.y + (y + 2.8f) * k); };  // (the outline's point reaches out past the corner)
  const ImVec2 p[7] = {at(1, 1), at(1, 18), at(5.1f, 14.4f), at(8, 21), at(11.2f, 19.6f), at(8.4f, 13.2f), at(13.6f, 12.8f)};
  ImDrawList *d = ImGui::GetForegroundDrawList();
  const ImU32 line = IM_COL32(84, 52, 30, 255), fill = IM_COL32(255, 248, 226, 255);
  d->AddPolyline(p, 7, line, ImDrawFlags_Closed, 3.2f * k);
  // (an arrow is concave: its head and its tail)
  const ImDrawListFlags aa = d->Flags;
  d->Flags &= ~ImDrawListFlags_AntiAliasedFill;  // (no seams between the parts; the edges lie under the line's middle)
  d->AddTriangleFilled(p[0], p[1], p[2], fill), d->AddTriangleFilled(p[0], p[2], p[5], fill), d->AddTriangleFilled(p[0], p[5], p[6], fill);
  d->AddTriangleFilled(p[2], p[3], p[4], fill), d->AddTriangleFilled(p[2], p[4], p[5], fill);
  d->Flags = aa;
  d->AddPolyline(p, 7, line, ImDrawFlags_Closed, 1.4f * k);
}

// the quick items' tags over the rucksack's slots: 10 x 3 in the game's 640 x 448 picture, which is the middle
// of a wide one
void DrawQuickTags(const int *buttons) {
  const ImVec2 win = ImGui::GetIO().DisplaySize;
  const bool wide = nwii_widescreen();
  const float aspect = wide ? 16.f / 9.f : 4.f / 3.f;
  float w = win.x, h = win.y, x = 0, y = 0;
  if (w / h > aspect) w = h * aspect, x = (win.x - w) / 2;
  else h = w / aspect, y = (win.y - h) / 2;
  if (wide) x += w * 0.125f, w *= 0.75f;
  const float cw = w * 0.075f, ch = h * 0.0993f, x0 = x + w * 0.125f, y0 = y + h * 0.3147f, size = ch * 0.36f;
  ImDrawList *d = ImGui::GetForegroundDrawList();
  const ImU32 line = IM_COL32(84, 52, 30, 255), fill = IM_COL32(255, 248, 226, 255);
  for (int i = 0; i < 30; ++i) {
    if (buttons[i] < 0) continue;
    int arrow = 0;
    const char *text = quick::Label(buttons[i], &arrow);
    const ImVec2 t = arrow ? ImVec2(size * 0.6f, size) : ImGui::GetFont()->CalcTextSizeA(size, 1e9f, 0, text);
    const ImVec2 a(x0 + cw * (i % 10) + ch * 0.04f, y0 + ch * (i / 10) + ch * 0.04f);
    const ImVec2 b(a.x + std::max(size, t.x + size * 0.4f), a.y + size);
    d->AddRectFilled(a, b, fill, size * 0.28f);
    d->AddRect(a, b, line, size * 0.28f, 0, std::max(1.f, size * 0.09f));
    const ImVec2 c((a.x + b.x) / 2, (a.y + b.y) / 2);
    if (arrow) {
      static const float dir[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
      const float r = size * 0.27f, ux = dir[arrow - 1][0], uy = dir[arrow - 1][1], bx = c.x - ux * r * 0.7f, by = c.y - uy * r * 0.7f;
      d->AddTriangleFilled(ImVec2(c.x + ux * r, c.y + uy * r), ImVec2(bx - uy * r, by + ux * r), ImVec2(bx + uy * r, by - ux * r), line);
    } else {
      d->AddText(ImGui::GetFont(), size, ImVec2(c.x - t.x / 2, c.y - t.y / 2), line, text);
    }
  }
}

// over the game, with the menu closed: the frame rate counter (Interface tab) at the top of the screen
// (core/prof.cpp counts) and the port's own cursor
void DrawOver(SDL_Window *window, bool fps, bool cursor, const int *tags) {
  double shown = 0, game = 0, worst = 0;
  const bool any = nwii_perf_rates(&shown, &game, &worst);
  int dw = 0, dh = 0;
  SDL_GL_GetDrawableSize(window, &dw, &dh);
  ImGuiIO &io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;  // (the game's own cursor stays as it is)
  ImGui_ImplOpenGL3_NewFrame();
  ImGui_ImplSDL2_NewFrame();
  ImGui::NewFrame();
  if (tags) DrawQuickTags(tags);
  if (cursor) DrawCursor();
  char buf[96];
  if (any) std::snprintf(buf, sizeof buf, "%.0f fps   game %.0f   longest %.0f ms", shown, game, worst);
  else std::snprintf(buf, sizeof buf, "-- fps");
  ImDrawList *d = ImGui::GetForegroundDrawList();
  const float pad = ImGui::GetFontSize() * 0.3f;
  const ImVec2 size = ImGui::CalcTextSize(buf);
  const ImVec2 p((io.DisplaySize.x - size.x) * 0.5f - pad, pad);
  if (fps) d->AddRectFilled(p, ImVec2(p.x + size.x + 2 * pad, p.y + size.y + 2 * pad), IM_COL32(0, 0, 0, 160), pad);
  // (yellow: a picture held for 50 ms or more - a stutter you can see)
  if (fps) d->AddText(ImVec2(p.x + pad, p.y + pad), worst >= 50 ? IM_COL32(255, 210, 80, 255) : IM_COL32(255, 255, 255, 255), buf);
  ImGui::Render();
  io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, dw, dh);
  ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
  // NWII_FPSSHOT=<file.ppm>[:<n>]: a picture of the window with the counter at its nth drawing (tests; 1200)
  static const char *shot = std::getenv("NWII_FPSSHOT");
  static int drawn = 0;
  if (shot) {
    static const std::string s = shot;
    static const size_t colon = s.rfind(':');
    static const int at = colon != std::string::npos && colon > 1 ? std::atoi(s.c_str() + colon + 1) : 1200;
    if (++drawn == at) SavePicture(window, colon != std::string::npos && colon > 1 ? s.substr(0, colon).c_str() : shot);
  }
}
}  // namespace

void ShowOwnCursor(bool on) { g_own_cursor = on; }

void OverlayDraw(SDL_Window *window) {
  // NWII_MENUOPENAT=<seconds>: the menu opens that long after the game started (tests, with NWII_MENUSHOT)
  if (static const char *at = std::getenv("NWII_MENUOPENAT"); at && !g_menu) {
    static const auto t0 = std::chrono::steady_clock::now();
    if (std::chrono::steady_clock::now() - t0 > std::chrono::duration<double>(std::atof(at))) g_open = true;
  }
  const bool fps = settings::ShowFps(), cursor = g_own_cursor;
  int tags[30];
  const bool quick_tags = settings::QuickItems() && quick::Tags(tags);
  if (!g_open && !g_menu && !fps && !cursor && !quick_tags) return;
  if (!g_menu) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    SetUpStyle(window);
    SDL_GL_GetDrawableSize(window, &g_built_w, &g_built_h);
    ImGui_ImplSDL2_InitForOpenGL(window, SDL_GL_GetCurrentContext());
    ImGui_ImplOpenGL3_Init("#version 150");
    g_menu = std::make_unique<Screen>();
    g_menu->window = window, g_menu->in_game = true;
  }
  std::vector<SDL_Event> events;
  {
    std::lock_guard<std::mutex> l(g_events_mu);
    events.swap(g_events);
  }
  for (SDL_Event &e : events)
    if (!g_menu->OnEvent(e)) ImGui_ImplSDL2_ProcessEvent(&e);
  static bool was_open = false;
  if (!g_open) {
    was_open = false;
    if (fps || cursor || quick_tags) DrawOver(window, fps, cursor, quick_tags ? tags : nullptr);
    return;
  }
  if (!was_open) g_menu->mods = ListMods(), was_open = true;
  // a window much bigger or smaller (fullscreen): fonts and spacing for its size
  int dw = 0, dh = 0;
  SDL_GL_GetDrawableSize(window, &dw, &dh);
  if (std::abs(dh - g_built_h) * 8 > g_built_h || std::abs(dw - g_built_w) * 8 > g_built_w) {
    SetUpStyle(window);
    ImGui_ImplOpenGL3_DestroyFontsTexture();
    ImGui_ImplOpenGL3_CreateFontsTexture();
    g_built_w = dw, g_built_h = dh;
  }
  // (the port's own cursor: the menu's library leaves the desktop's hidden)
  if (cursor) ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
  else ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
  ImGui_ImplOpenGL3_NewFrame();
  ImGui_ImplSDL2_NewFrame();
  ImGui::NewFrame();
  g_menu->Frame();
  if (cursor) DrawCursor();
  if (g_menu->close) {
    g_menu->close = false;
    g_open = false;
    std::cout << "[Menu] closed" << std::endl;
  }
  ImGui::Render();
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, dw, dh);
  ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
  // NWII_MENUSHOT=<file.ppm>: a picture of the window with the menu (tests; NWII_UITAB=<n>: that tab;
  // NWII_MENUSHOTAT=<n>: its nth drawing, 20)
  static const char *shot = std::getenv("NWII_MENUSHOT");
  static int frames = 0;
  if (shot && ++frames == 1)
    if (const char *t = std::getenv("NWII_UITAB")) g_menu->tab = std::clamp(std::atoi(t), 0, 5);
  static const int shot_at = std::getenv("NWII_MENUSHOTAT") ? std::atoi(std::getenv("NWII_MENUSHOTAT")) : 20;
  if (shot && frames == shot_at) SavePicture(window, shot);
}

double OverlayHold(bool (*running)(void *), void *arg) {
  if (!g_open) return 0;
  const auto t0 = std::chrono::steady_clock::now();
  g_paused = true;
  auto closed = t0;
  bool was_open = true;
  while (running(arg)) {
    const auto now = std::chrono::steady_clock::now();
    if (g_open) {
      was_open = true;
    } else {
      if (was_open) closed = now, was_open = false;
      // back to the game once what closed the menu is let go (at most 2 s)
      if (!AnythingHeld() || now - closed > std::chrono::seconds(2)) break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  g_paused = false;
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

}  // namespace nwii::runtime::ui

