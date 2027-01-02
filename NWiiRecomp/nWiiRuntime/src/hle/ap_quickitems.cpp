// The quick items: include/runtime/quick_items.h. Local addition for Harvest Moon: Animal Parade (RBIEE9).
#include "runtime/quick_items.h"
#include "runtime/controls.h"
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>

uint64_t nwii_game_frames();
namespace nwii::runtime::devices {
std::filesystem::path nwii_nand_host_path(const std::string &path);
}

namespace nwii::runtime::quick {
namespace {
std::atomic<uint32_t> g_item[kCount] = {kNoItem, kNoItem, kNoItem, kNoItem, kNoItem, kNoItem};
std::atomic<int> g_press{-1};
std::atomic<uint64_t> g_press_at{0}, g_ready_at{~0ull}, g_tags_at{~0ull};
std::atomic<bool> g_controller{false};
std::mutex g_mu;  // the tags
int g_tags[30];

bool Lately(const std::atomic<uint64_t> &at, uint64_t frames) {
  const uint64_t a = at.load();
  return a != ~0ull && nwii_game_frames() - a <= frames;
}
std::filesystem::path Companion(int slot) {
  char name[64];
  std::snprintf(name, sizeof name, "/title/00010000/52424945/data/save/s%04d.sv", slot);
  return std::filesystem::path(devices::nwii_nand_host_path(name).string() + ".quick");
}
}  // namespace

void Pressed(int n) {
  if (n < 0 || n >= kCount) return;
  g_press_at = nwii_game_frames(), g_press = n;
}
int TakePress() {
  const int n = g_press.exchange(-1);
  return n >= 0 && Lately(g_press_at, 10) ? n : -1;
}

uint32_t Get(int n) { return n >= 0 && n < kCount ? g_item[n].load() : kNoItem; }
int ButtonOf(uint32_t item) {
  for (int i = 0; i < kCount && item != kNoItem; ++i)
    if (g_item[i] == item) return i;
  return -1;
}
bool Toggle(int n, uint32_t item) {
  if (n < 0 || n >= kCount || item == kNoItem) return false;
  const bool take_back = g_item[n] == item;
  for (auto &i : g_item)
    if (i == item) i = kNoItem;  // (one button an item)
  if (!take_back) g_item[n] = item;
  return !take_back;
}

void SetReady() { g_ready_at = nwii_game_frames(); }
bool Ready() { return Lately(g_ready_at, 3); }

void ShowTags(const int *buttons) {
  std::lock_guard<std::mutex> l(g_mu);
  std::copy(buttons, buttons + 30, g_tags);
  g_tags_at = nwii_game_frames();
}
bool Tags(int *buttons) {
  if (!Lately(g_tags_at, 2)) return false;
  std::lock_guard<std::mutex> l(g_mu);
  bool any = false;
  for (int i = 0; i < 30; ++i) buttons[i] = g_tags[i], any |= g_tags[i] >= 0;
  return any;
}

void SetController(bool on) { g_controller = on; }
const char *Label(int n, int *arrow) {
  static std::string name;  // (the window's thread only)
  *arrow = 0;
  const std::string id = "quick" + std::to_string(n + 1);
  const auto dev = g_controller ? controls::Controller : controls::Keyboard;
  const auto own = controls::Get(dev, id);
  if (!own.empty()) {
    name = controls::DisplayName(dev, own[0]);
    if (const size_t more = name.find(" ("); more != std::string::npos) name.resize(more);
    if (name.size() > 4) name = std::to_string(n + 1);  // (too long for a tag)
  }
  else if (g_controller && n < 4) *arrow = n + 1, name.clear();
  else name = std::to_string(n + 1);
  return name.c_str();
}

void SaveSlot(int slot) {
  if (slot < 0 || slot > 2) return;
  const auto file = Companion(slot);
  std::error_code ec;
  bool any = false;
  for (auto &i : g_item) any |= i != kNoItem;
  if (!any) {
    std::filesystem::remove(file, ec);
    return;
  }
  std::ofstream out(file);
  out << "# the quick items (Animal Parade port): button, item number\n";
  for (int i = 0; i < kCount; ++i)
    if (g_item[i] != kNoItem) out << i + 1 << " " << g_item[i] << "\n";
  if (!out) std::cerr << "[Quick] couldn't write " << file.string() << std::endl;
}
void LoadSlot(int slot) {
  NewGame();
  if (slot < 0 || slot > 2) return;
  std::ifstream in(Companion(slot));
  std::string line;
  while (std::getline(in, line)) {
    int n = 0;
    unsigned item = 0;
    if (std::sscanf(line.c_str(), "%d %u", &n, &item) == 2 && n >= 1 && n <= kCount && item < kNoItem) g_item[n - 1] = item;
  }
}
void NewGame() {
  for (auto &i : g_item) i = kNoItem;
}

}  // namespace nwii::runtime::quick
