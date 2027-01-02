// Clothes past the save's 470 ownership flags (local addition for Harvest Moon: Animal Parade, RBIEE9).
//
// The game keeps one u32 "owned" flag per clothes record (menu/costume.dat) at save + 0x679D8,
// read and written only through 0x8010C580 (get) and 0x8010C564 (set, from a pointer), and the
// next save array follows right after record 469. Records a mod adds past that keep their flags
// here instead, and each save slot gets a companion file beside it,
// title/00010000/52424945/data/save/s000N.sv.clothes (one owned record number per line):
// - 0x801E7368 (a slot is written: r3 = slot 0-2) writes the slot's companion (the old one is
//   kept in save-backups/ first, like the saves themselves);
// - 0x801E7480 (a slot is loaded into the save memory: r3 = slot) reads it;
// - 0x8010FF10 (the save memory is cleared: a new game) forgets them.
// The .sv files stay exactly as the game writes them (Dolphin reads them; it just doesn't know
// these clothes).
#include "runtime/cpu_context.h"
#include "runtime/looks.h"
#include "runtime/quick_items.h"
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace nwii::runtime::devices {
std::filesystem::path nwii_nand_host_path(const std::string& wii);  // fs_device.cpp
}

using namespace nwii::runtime;
using nwii::runtime::devices::nwii_nand_host_path;

namespace {
constexpr uint32_t kSaveBase = 27296;     // r13 - this: the save memory's address
constexpr uint32_t kOwned = 0x679D8;      // the game's flags
constexpr int kGameSlots = 470;           // ...one per record up to here
constexpr int kMaxRecord = 4096;          // a sanity bound for numbers from a file
std::map<int, uint32_t> g_extra;          // record -> flag, records >= kGameSlots

uint32_t SaveMemory(CPUContext& ctx) { return ctx.mmu.read32(ctx.gpr[13] - kSaveBase); }

std::filesystem::path Companion(int slot) {
  char name[64];
  std::snprintf(name, sizeof name, "/title/00010000/52424945/data/save/s%04d.sv", slot);
  return std::filesystem::path(nwii_nand_host_path(name).string() + ".clothes");
}

// the old companion goes to save-backups/<name>.<date-time> (the newest 10 per slot stay)
void BackUp(const std::filesystem::path& file) {
  namespace fs = std::filesystem;
  std::error_code ec;
  if (!fs::is_regular_file(file, ec)) return;
  const fs::path dir = nwii_nand_host_path("/save-backups");
  fs::create_directories(dir, ec);
  char stamp[32];
  const std::time_t now = std::time(nullptr);
  std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", std::localtime(&now));
  const std::string prefix = file.filename().string() + ".";
  fs::copy_file(file, dir / (prefix + stamp), fs::copy_options::skip_existing, ec);
  std::vector<fs::path> old;
  for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
    if (it->path().filename().string().rfind(prefix, 0) == 0) old.push_back(it->path());
  std::sort(old.begin(), old.end());
  for (size_t i = 0; i + 10 < old.size(); ++i) fs::remove(old[i], ec);
}
}  // namespace

// 0x8010C580 (r3 = record): owned?
extern "C" void AP_ClothesOwned(CPUContext& ctx) {
  const int32_t i = (int32_t)ctx.gpr[3];
  if (i >= 0 && i < kGameSlots) {
    ctx.gpr[3] = ctx.mmu.read32(SaveMemory(ctx) + kOwned + 4 * i);
  } else {
    auto it = g_extra.find(i);
    ctx.gpr[3] = it == g_extra.end() ? 0 : it->second;
  }
}

// 0x8010C564 (r3 = record, r4 = pointer to the flag)
extern "C" void AP_ClothesSetOwned(CPUContext& ctx) {
  const int32_t i = (int32_t)ctx.gpr[3];
  const uint32_t v = ctx.mmu.read32(ctx.gpr[4]);
  if (i >= 0 && i < kGameSlots) {
    ctx.mmu.write32(SaveMemory(ctx) + kOwned + 4 * i, v);
  } else if (i >= kGameSlots && i < kMaxRecord) {
    if (v) g_extra[i] = v;
    else g_extra.erase(i);
  }
}

// 0x8010FF10 (the save memory cleared), pre-hook; the player's colours too (looks.h)
extern "C" void AP_ClothesForget(CPUContext&) {
  g_extra.clear();
  looks::NewGame();
  quick::NewGame();
}

// 0x801E7368 (slot r3 written), pre-hook
extern "C" void AP_ClothesSave(CPUContext& ctx) {
  const int slot = (int)ctx.gpr[3];
  if (slot < 0 || slot > 2) return;
  looks::SaveSlot(slot);  // (the player's colours: s000N.sv.look)
  quick::SaveSlot(slot);  // (the quick items: s000N.sv.quick)
  namespace fs = std::filesystem;
  const fs::path file = Companion(slot);
  std::error_code ec;
  BackUp(file);
  if (g_extra.empty()) {
    fs::remove(file, ec);
    return;
  }
  const fs::path tmp = file.string() + ".tmp";
  {
    std::ofstream out(tmp);
    out << "# clothes this save owns past the game's 470 (Animal Parade port; one record number per line)\n";
    for (const auto& [i, v] : g_extra)
      if (v) out << i << "\n";
    if (!out) {
      std::cerr << "[Clothes] couldn't write " << tmp.string() << std::endl;
      return;
    }
  }
  fs::rename(tmp, file, ec);
  if (ec) std::cerr << "[Clothes] couldn't write " << file.string() << ": " << ec.message() << std::endl;
}

// 0x801E7480 (slot r3 loaded), pre-hook
extern "C" void AP_ClothesLoad(CPUContext& ctx) {
  const int slot = (int)ctx.gpr[3];
  g_extra.clear();
  looks::LoadSlot(slot);  // (the player's colours: s000N.sv.look)
  quick::LoadSlot(slot);  // (the quick items: s000N.sv.quick)
  if (slot < 0 || slot > 2) return;
  std::ifstream in(Companion(slot));
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    try {
      const int i = std::stoi(line);
      if (i >= kGameSlots && i < kMaxRecord) g_extra[i] = 1;
    } catch (...) {
    }
  }
  if (!g_extra.empty())
    std::cout << "[Clothes] slot " << slot + 1 << ": " << g_extra.size() << " added clothes owned" << std::endl;
}
