// The player's own settings on top of config.toml (include/runtime/user_settings.h)
#include "runtime/host.h"
#include "runtime/user_settings.h"
#include "runtime/config.h"
#include "runtime/controls.h"
#include <toml++/toml.hpp>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <cmath>
#include <fstream>
#include <mutex>
#include <iostream>

namespace nwii::runtime::settings {

namespace {

User g_user;
std::atomic<float> g_volume{1.f};
// config.toml's values, before the player's (Save writes only what differs from them)
struct Base {
  int internal_resolution;
  bool fullscreen, interp, interp_always, widescreen, smoothing_renderer, smoothing_blend, smooth_120;
  std::string mods_folder;
} g_base;

// ([controls] button_pictures, by number)
const char *const kButtonPictures[] = {"game", "auto", "xbox", "playstation", "nintendo", "deck"};
std::string InterpName(bool on, bool always) { return !on ? "off" : always ? "always" : "auto"; }

}  // namespace

std::string Path() {
  namespace fs = std::filesystem;
  return nwii::runtime::host::Utf8(host::ConfigHome() / "nwii-animal-parade" / "settings.toml");
}

User &Get() { return g_user; }

namespace {
std::atomic<int> g_camera_boost{-1};  // (the player's choice, for the renderer's thread: -1 none)
}

void Load() {
  Config &c = Config::get();
  g_base = {c.internal_resolution, c.fullscreen, c.frame_interpolation, c.frame_interpolation_always, c.widescreen,
            c.smoothing_renderer, c.smoothing_blend, c.smooth_120, c.mods_folder};
  g_user.packs = c.texture_packs;
  const std::string path = Path();
  if (!std::filesystem::exists(path)) return;
  {
    // ([graphics] keys, as in config.toml; relative paths in the game's config stay relative to its
    // folder, not this one: the mods' patch was looked for under ~/.config/nwii-animal-parade)
    const std::string dir = c.config_dir;
    c.load(path);
    c.config_dir = dir;
  }
  try {
    const toml::table t = toml::parse_file(path);
    if (auto d = t["game"]["dir"].value<std::string>()) g_user.game_dir = *d;
    if (auto q = t["game"]["quick_fade"].value<bool>()) g_user.quick_fade = *q;
    if (auto a = t["game"]["area_name_card"].value<std::string>()) g_user.area_card = *a == "off" ? 2 : *a == "short" ? 1 : 0;
    if (auto p = t["game"]["play_camera"].value<bool>()) g_user.play_camera = *p;
    if (auto p = t["game"]["play_camera_speed"].value<int64_t>()) g_user.play_camera_speed = std::clamp((int)*p, 25, 200);
    if (auto p = t["game"]["play_camera_flip_x"].value<bool>()) g_user.play_camera_flip_x = *p;
    if (auto p = t["game"]["play_camera_flip_y"].value<bool>()) g_user.play_camera_flip_y = *p;
    if (auto p = t["game"]["play_camera_follow"].value<bool>()) g_user.play_camera_follow = *p;
    if (auto h = t["game"]["hold_from_rucksack"].value<bool>()) g_user.hold_from_rucksack = *h;
    if (auto q = t["game"]["quick_items"].value<bool>()) g_user.quick_items = *q;
    if (auto s = t["game"]["skip_opening"].value<bool>()) g_user.skip_opening = *s;
    if (auto e = t["textures"]["enabled"].value<bool>()) g_user.textures_on = *e;
    if (auto s = t["launcher"]["skip_start_screen"].value<bool>()) g_user.skip_start_screen = *s;
    if (auto u = t["launcher"]["check_updates"].value<bool>()) g_user.check_updates = *u ? 1 : 0;
    if (auto u = t["launcher"]["update_checked"].value<int64_t>()) g_user.update_checked = *u;
    if (auto u = t["launcher"]["update_latest"].value<std::string>()) g_user.update_latest = *u;
    if (auto u = t["launcher"]["update_failed"].value<bool>()) g_user.update_failed = *u;
    if (auto v = t["audio"]["volume"].value<double>()) SetVolume((float)*v);
    if (auto p = t["photos"]["save"].value<bool>()) g_user.photos_on = *p;
    if (auto d = t["photos"]["folder"].value<std::string>()) g_user.photo_dir = *d;
    if (auto b = t["photos"]["camera_boost"].value<bool>()) g_user.camera_boost = *b ? 1 : 0;
    if (auto m = t["graphics"]["msaa"].value<int64_t>()) g_user.msaa = (int)*m;
    if (auto g = t["graphics"]["grass_fix"].value<bool>()) g_user.grass_fix = *g;
    if (auto h = t["graphics"]["hide_button_prompts"].value<bool>()) g_user.hide_prompts = *h;
    if (auto f = t["graphics"]["show_fps"].value<bool>()) g_user.show_fps = *f;
    if (auto f = t["graphics"]["own_cursor"].value<bool>()) g_user.own_cursor = *f;
    if (auto h = t["graphics"]["hud_size"].value<int64_t>()) g_user.hud_size = std::clamp((int)*h, 50, 100);
    if (auto d = t["mods"]["folder"].value<std::string>()) g_user.mods_dir = *d;
    if (const toml::table *c = t["controls"].as_table()) controls::Load(*c);
    if (auto b = t["controls"]["button_pictures"].value<std::string>())
      for (int i = 0; i < 6; ++i)
        if (*b == kButtonPictures[i]) g_user.button_pictures = i;
  } catch (const toml::parse_error &e) {
    std::cerr << "[Settings] " << path << ": " << e << std::endl;
  }
  SetTextures(g_user.textures_on);
  SetModsFolder(g_user.mods_dir);
  g_camera_boost = g_user.camera_boost;
  std::cout << "[Settings] " << path << std::endl;
}

void SetTextures(bool on) {
  g_user.textures_on = on;
  Config::get().texture_packs = on ? g_user.packs : std::vector<std::string>{};
}

void SetVolume(float v) {
  g_user.volume = std::clamp(v, 0.f, 1.f);
  g_volume = g_user.volume;
}
float Volume() { return g_volume; }

namespace {
std::mutex g_photo_mu;  // (photos_on / photo_dir: read on the renderer's thread)
}
std::string PhotoDefault() {
  return nwii::runtime::host::Utf8(host::PicturesDir() / "Animal Parade");
}
std::string PhotoFolder() {
  std::lock_guard<std::mutex> l(g_photo_mu);
  if (!g_user.photos_on) return "";
  if (g_user.photo_dir.empty()) return PhotoDefault();
  if (g_user.photo_dir[0] == '~') return host::ExpandHome(g_user.photo_dir);
  return g_user.photo_dir;
}
int Msaa() {
  static const int n = [] {
    const char *e = std::getenv("NWII_MSAA");
    const int v = e ? std::atoi(e) : g_user.msaa;
    return v >= 8 ? 8 : v >= 4 ? 4 : v >= 2 ? 2 : 0;
  }();
  return n;
}
bool GrassFix() {
  static const bool off = std::getenv("NWII_NOGRASSFIX") != nullptr;
  return !off && g_user.grass_fix;  // (a bool the menu flips; read once per draw batch)
}
bool HidePrompts() { return g_user.hide_prompts; }  // (a bool the menu flips; read per draw)
bool ShowFps() {
  static const char *e = std::getenv("NWII_SHOWFPS");
  return e ? std::atoi(e) != 0 : g_user.show_fps;  // (a bool the menu flips; read per present)
}
bool OwnCursor() {
  static const char *e = std::getenv("NWII_OWNCURSOR");
  return e ? std::atoi(e) != 0 : g_user.own_cursor;  // (a bool the menu flips; read per present)
}
bool QuickFade() { return g_user.quick_fade; }
int AreaCard() { return g_user.area_card; }
int ButtonPictures() {
  static const char *e = std::getenv("NWII_PROMPTS");
  return e ? std::clamp(std::atoi(e), 0, 5) : g_user.button_pictures;  // (an int the menu sets)
}
bool PlayCamera() {
  static const char *e = std::getenv("NWII_PLAYCAM");
  return e ? std::atoi(e) != 0 : g_user.play_camera;  // (a bool the menu flips; read per tick)
}
bool HoldFromRucksack() {
  static const char *e = std::getenv("NWII_HOLDITEM");
  return e ? std::atoi(e) != 0 : g_user.hold_from_rucksack;  // (a bool the menu flips; read per tick)
}
bool QuickItems() {
  static const char *e = std::getenv("NWII_QUICKITEMS");
  return e ? std::atoi(e) != 0 : g_user.quick_items;  // (a bool the menu flips; read per tick)
}
bool SkipOpening() {
  static const char *e = std::getenv("NWII_SKIPOPENING");
  return e ? std::atoi(e) != 0 : g_user.skip_opening;
}
float HudScale() { return std::clamp(g_user.hud_size, 50, 100) / 100.f; }  // (an int the menu's slider sets)
bool CameraBoost() {
  const int v = g_camera_boost.load();
  if (v >= 0) return v != 0;
  const char *e = std::getenv("NWII_CAMBOOST");
  return !(e && std::atoi(e) == 0);
}
void SetCameraBoost(bool on) { g_user.camera_boost = on ? 1 : 0, g_camera_boost = g_user.camera_boost; }
std::string ModsDefault() { return g_base.mods_folder; }
void SetModsFolder(const std::string &dir) {
  g_user.mods_dir = dir;
  Config::get().mods_folder = dir.empty() ? g_base.mods_folder : dir;
}
void SetPhotos(bool on, const std::string &dir) {
  std::lock_guard<std::mutex> l(g_photo_mu);
  g_user.photos_on = on, g_user.photo_dir = dir;
}

bool Save() {
  const Config &c = Config::get();
  toml::table t, game, gfx, tex, launcher, audio, photos, mods, ctl;
  controls::Save(ctl);
  if (g_user.button_pictures) ctl.insert("button_pictures", kButtonPictures[std::clamp(g_user.button_pictures, 0, 5)]);
  // (RecompLauncher shows these settings on the game's page, read from this file: all of them are written
  // for it, as what one left out stands for differs between a Steam Deck and a PC)
  const bool all = std::getenv("RECOMPLAUNCHER_DATA") != nullptr;
  if (!g_user.game_dir.empty()) game.insert("dir", g_user.game_dir);
  if (g_user.quick_fade) game.insert("quick_fade", true);
  if (g_user.area_card) game.insert("area_name_card", g_user.area_card == 2 ? "off" : "short");
  if (g_user.play_camera) game.insert("play_camera", true);
  if (g_user.play_camera_speed != 100) game.insert("play_camera_speed", g_user.play_camera_speed);
  if (g_user.play_camera_flip_x) game.insert("play_camera_flip_x", true);
  if (g_user.play_camera_flip_y) game.insert("play_camera_flip_y", true);
  if (g_user.play_camera_follow) game.insert("play_camera_follow", true);
  if (g_user.hold_from_rucksack) game.insert("hold_from_rucksack", true);
  if (g_user.quick_items) game.insert("quick_items", true);
  if (g_user.skip_opening) game.insert("skip_opening", true);
  if (all || c.internal_resolution != g_base.internal_resolution) gfx.insert("internal_resolution", c.internal_resolution);
  if (all || c.fullscreen != g_base.fullscreen) gfx.insert("fullscreen", c.fullscreen);
  if (all || c.frame_interpolation != g_base.interp || c.frame_interpolation_always != g_base.interp_always)
    gfx.insert("frame_interpolation", InterpName(c.frame_interpolation, c.frame_interpolation_always));
  if (all || c.smoothing_renderer != g_base.smoothing_renderer || c.smoothing_blend != g_base.smoothing_blend)
    gfx.insert("smoothing_method", c.smoothing_renderer ? "renderer" : c.smoothing_blend ? "blend" : "game");
  if (all || c.smooth_120 != g_base.smooth_120) gfx.insert("smooth_120", c.smooth_120);
  if (all || c.widescreen != g_base.widescreen) gfx.insert("widescreen", c.widescreen);
  if (all || g_user.msaa) gfx.insert("msaa", g_user.msaa);
  if (!g_user.grass_fix) gfx.insert("grass_fix", false);
  if (g_user.hide_prompts) gfx.insert("hide_button_prompts", true);
  if (g_user.show_fps) gfx.insert("show_fps", true);
  if (g_user.own_cursor) gfx.insert("own_cursor", true);
  if (g_user.hud_size != 100) gfx.insert("hud_size", g_user.hud_size);
  if (!g_user.textures_on) tex.insert("enabled", false);
  if (g_user.skip_start_screen) launcher.insert("skip_start_screen", true);
  if (g_user.check_updates >= 0) launcher.insert("check_updates", g_user.check_updates == 1);
  if (g_user.update_checked) launcher.insert("update_checked", (int64_t)g_user.update_checked);
  if (!g_user.update_latest.empty()) launcher.insert("update_latest", g_user.update_latest);
  if (g_user.update_failed) launcher.insert("update_failed", true);
  if (g_user.volume < 1.f) audio.insert("volume", std::round(g_user.volume * 100) / 100);
  {
    std::lock_guard<std::mutex> l(g_photo_mu);
    if (!g_user.photos_on) photos.insert("save", false);
    if (!g_user.photo_dir.empty()) photos.insert("folder", g_user.photo_dir);
    if (g_user.camera_boost >= 0) photos.insert("camera_boost", g_user.camera_boost != 0);
  }
  if (!g_user.mods_dir.empty()) mods.insert("folder", g_user.mods_dir);
  for (auto &[name, tab] : {std::pair<const char *, toml::table *>{"game", &game}, {"graphics", &gfx}, {"textures", &tex},
                            {"launcher", &launcher}, {"audio", &audio}, {"photos", &photos}, {"mods", &mods}, {"controls", &ctl}})
    if (!tab->empty()) t.insert(name, *tab);
  const std::string path = Path();
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
  // written beside the file and renamed over it: a crash or a full disk leaves the old settings
  const std::string tmp = path + ".tmp";
  {
    std::ofstream f(tmp, std::ios::trunc);
    f << "# Animal Parade (native port): settings changed in the game, read on top of config.toml\n"
      // ("double quotes", as RecompLauncher writes them, not the formatter's 'single' ones)
      << toml::toml_formatter{t, toml::toml_formatter::default_flags & ~toml::format_flags::allow_literal_strings} << "\n";
    f.flush();
    if (!f) {
      std::cerr << "[Settings] can't write " << path << std::endl;
      f.close();
      std::filesystem::remove(tmp, ec);
      return false;
    }
  }
  std::filesystem::rename(tmp, path, ec);
  if (ec) {
    std::cerr << "[Settings] can't write " << path << ": " << ec.message() << std::endl;
    std::filesystem::remove(tmp, ec);
    return false;
  }
  return true;
}

}  // namespace nwii::runtime::settings
