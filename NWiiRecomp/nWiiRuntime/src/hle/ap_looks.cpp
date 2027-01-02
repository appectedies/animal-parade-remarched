// The player's hair, eye and skin colours: include/runtime/looks.h. Local addition for Harvest Moon: Animal
// Parade (RBIEE9).
//
// The painting follows apmod/looks.py's notes: hair keeps each texel's shading (the new colour times the
// texel's brightness over the hair's median brightness, highlights softened), eyes get the new hue with
// the saturation scaled and the brightness kept (highlights stay white). A mask's red channel is how much
// of a texel is hair, green how much is iris.
#include "runtime/looks.h"
#include "runtime/config.h"
#include "runtime/host.h"
#include "runtime/hires_textures.h"
#include <nlohmann/json.hpp>
#include <spng.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <list>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <vector>

int32_t nwii_world_var(int n);  // core/script.cpp: a world variable, -1 with no save loaded

namespace nwii::runtime::devices {
std::filesystem::path nwii_nand_host_path(const std::string &wii);  // fs_device.cpp
}

namespace nwii::runtime::looks {

namespace {

namespace fs = std::filesystem;
constexpr int kMaskVersion = 3;  // apmod/looks.py VERSION
const char *const kLookKeys[4] = {"boy_a", "girl_a", "boy_b", "girl_b"};

std::mutex g_mu;  // g_colors, g_message, the masks' pixels
Colors g_colors;
std::atomic<uint32_t> g_gen{1};
std::atomic<int> g_look{-1};
std::atomic<int> g_masks{(int)Masks::None};
std::string g_message;

// ---- which textures show the player (from the game's texture list; independent of the masks)

struct Mask {
  std::string file;
  float hair_v = 0.5f, eye_s = 0.5f;
  float skin[3] = {0.96f, 0.82f, 0.70f};  // the skin's median colour (sRGB 0-1): what the new tone replaces
  int w = 0, h = 0;
  std::vector<uint8_t> px;  // RGB, loaded when first needed (g_mu)
  bool tried = false;
  bool child = false;  // one of the children's (apmod/looks_children.py)
  bool model = false;  // on the player's model, which the game's light brightens (ModelSkin)
};
struct Tex {
  std::vector<std::string> readable;  // every name the texture has (identical copies)
  unsigned looks = 0;                 // bit per look it shows
  Mask *mask[4] = {};                 // per look, once the masks are read
};
std::unordered_map<std::string, Tex> g_tex;  // Dolphin name (lower case) -> (filled once, then read-only)
std::atomic<bool> g_known{false};
std::unordered_map<std::string, std::unique_ptr<Mask>> g_mask_files;  // readable name + look -> mask

// ---- the children (apmod/looks_children.py)
constexpr unsigned kChild = 1u << 4;  // Tex::looks: shows one of the player's children
struct ChildTex {
  Mask *mask;
  int tc;  // whose child: the version of the texture (-1: any)
};
struct Spouse {
  float skin[3];
  int tc;
};
std::unordered_map<std::string, std::unique_ptr<Mask>> g_child_masks;  // mask file -> mask
std::unordered_map<std::string, ChildTex> g_child_tex;                 // readable name ->
std::unordered_map<int, Spouse> g_spouses;                             // talk number ->
struct OddEye {
  float h, s, v;
};
std::unordered_map<int, OddEye> g_odd;  // talk number -> their right eye: its hue, saturation and value over the left's
float g_player_cheek[4][3], g_player_skin[4][3];                       // per look: the cheek's, the masks' reference
std::atomic<bool> g_has_kids{false};
std::atomic<int> g_spouse{-1};           // the player's spouse (world variable 76)
std::atomic<int64_t> g_other_baby{-1};   // when another baby was last drawn (ms)
std::atomic<bool> g_other_near{false};

std::string Lower(std::string s) {
  for (char &c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

// the looks a readable texture name shows, as bits (0 = not the player). (Plain string tests, not
// std::regex: that reads the global locale, which another thread may be setting meanwhile.)
bool Ends(const std::string &s, const std::string &e) { return s.size() >= e.size() && s.compare(s.size() - e.size(), e.size(), e) == 0; }
unsigned LooksOf(const std::string &name) {
  static const std::string model = "cg/3d/chr/model/PCC/PCC", icon = "cg/2d/face_icon/pc/icon_CHR_00";
  if (name.rfind(model, 0) == 0 && name.size() > model.size() + 4 && name[model.size() + 3] == '/') {
    const std::string num = name.substr(model.size(), 3), tex = name.substr(model.size() + 4);
    if (!std::all_of(num.begin(), num.end(), [](char c) { return c >= '0' && c <= '9'; })) return 0;
    // the body texture and the expression sheet (eyes, brows and mouth: the boys' is named T_Mouth,
    // one boy B outfit's T_EyeL, the girls' T_BrowL)
    if (tex.rfind("T_Body", 0) != 0 && tex != "T_BrowL" && tex != "T_Mouth" && tex != "T_EyeL") return 0;
    const int n = std::stoi(num);
    if (n < 27) return 1u << 0;
    if (n < 54) return 1u << 1;
    if (n >= 121 && n < 148) return 1u << 2;
    if (n >= 148 && n < 175) return 1u << 3;
    return 0;
  }
  if (name.size() == icon.size() + 1 && name.rfind(icon, 0) == 0 && name.back() >= '1' && name.back() <= '4')
    return 1u << (name.back() - '1');  // 1 boy A, 2 girl A, 3 boy B, 4 girl B
  for (const char c : {'a', 'b', 'c', 'd'})  // a boy A, b boy B, c girl A, d girl B
    if (Ends(name, std::string("/menu_FLD_000") + c + "/arc/timg/FLD_000" + c + "_PC"))
      return 1u << (c == 'a' ? 0 : c == 'b' ? 2 : c == 'c' ? 1 : 3);
  if (Ends(name, "/menu_OTHR_001a/arc/timg/OTHR_001_PC")) return 15;
  if (name.rfind("cg/2d/face_icon/child/icon_CHR_", 0) == 0) return kChild;
  for (const char *stage : {"BABY", "LITB", "LITG", "BOYA", "BOYB", "GIRLA", "GIRLB"})
    if (name.rfind(std::string("cg/3d/chr/tex/") + stage + "/", 0) == 0) return kChild;
  return 0;
}

void KnowTextures() {
  static std::once_flag once;
  std::call_once(once, [] {
    std::thread([] {
      std::unordered_map<std::string, Tex> found;
      const auto all = hle::hires::ReadableNames(Config::get().game_dir + "/files", hle::hires::CacheDir());
      std::cout << "[Looks] " << all.size() << " game textures listed (" << hle::hires::CacheDir() << ")" << std::endl;
      for (auto &[name, dolphin] : all)
        if (unsigned l = name.rfind("cg", 0) == 0 ? LooksOf(name) : 0) {
          Tex &t = found[Lower(dolphin)];
          t.readable.push_back(name);
          t.looks |= l;
        }
      std::cout << "[Looks] " << found.size() << " textures show the player or their children" << std::endl;
      g_tex = std::move(found);
      g_known = true;
      if (g_masks == (int)Masks::Ready) g_gen++;
    }).detach();
  });
}

// ---- the masks

fs::path MaskDir() { return host::CacheHome() / "nwii-animal-parade" / "looks"; }

std::string Home(std::string p) { return host::ExpandHome(p); }

// what the masks are made from (a different one makes them again)
std::string Source() {
  return "version " + std::to_string(kMaskVersion) + "\ngame " + Config::get().game_dir + "\nclean " +
         Home(Config::get().looks_clean) + "\n";
}

bool ReadIndex(const fs::path &dir) {
  std::ifstream f(dir / "index.json");
  if (!f) return false;
  nlohmann::json j;
  try {
    f >> j;
  } catch (...) {
    return false;
  }
  if (j.value("version", 0) != kMaskVersion) return false;
  std::lock_guard<std::mutex> lk(g_mu);
  g_mask_files.clear();
  for (auto &[name, per] : j["textures"].items())
    for (auto &[look, e] : per.items()) {
      auto m = std::make_unique<Mask>();
      m->file = (dir / e.value("mask", "")).string();
      m->hair_v = std::max(0.05f, e.value("hair_v", 0.5f));
      m->eye_s = std::max(0.02f, e.value("eye_s", 0.5f));
      if (e.contains("skin") && e["skin"].is_array() && e["skin"].size() == 3)
        for (int k = 0; k < 3; ++k) m->skin[k] = std::clamp(e["skin"][k].get<float>(), 0.02f, 1.f);
      m->model = name.rfind("cg/3d/chr/model/PCC/", 0) == 0;
      if (m->model)
        for (int k = 0; k < 4; ++k)
          if (look == kLookKeys[k]) std::copy(m->skin, m->skin + 3, g_player_skin[k]);
      g_mask_files[name + "|" + look] = std::move(m);
    }
  // the children's part (missing from masks made before it was added: their skin stays the game's)
  g_child_masks.clear(), g_child_tex.clear(), g_spouses.clear(), g_odd.clear();
  g_has_kids = false;
  if (j.contains("children") && j["children"].value("version", 0) == 1) try {
      const auto &c = j["children"];
      auto rgb = [](const nlohmann::json &v, float *out) {
        for (int k = 0; k < 3; ++k) out[k] = std::clamp(v.at(k).get<float>(), 0.02f, 1.f);
      };
      auto rgb3 = [](const nlohmann::json &v, float *out) {
        for (int k = 0; k < 3; ++k) out[k] = std::clamp(v.at(k).get<float>(), 0.f, 4.f);
      };
      for (auto &[name, e] : c.at("textures").items()) {
        auto &m = g_child_masks[e.at("mask").get<std::string>()];
        if (!m) {
          m = std::make_unique<Mask>();
          m->child = true;
          m->file = (dir / e.at("mask").get<std::string>()).string();
          rgb(e.at("skin"), m->skin);
        }
        g_child_tex[name] = {m.get(), e.value("tc", -1)};
      }
      for (auto &[k, e] : c.at("spouses").items()) {
        Spouse s;
        rgb(e.at("skin"), s.skin), s.tc = e.at("tc").get<int>();
        g_spouses[std::stoi(k)] = s;
      }
      if (c.contains("odd_eyes"))
        for (auto &[k, e] : c["odd_eyes"].items()) {
          float v[3];
          rgb3(e, v);
          g_odd[std::stoi(k)] = {v[0], v[1], v[2]};
        }
      for (int k = 0; k < 4; ++k) rgb(c.at("players").at(kLookKeys[k]), g_player_cheek[k]);
      g_has_kids = true;
    } catch (const std::exception &e) {
      std::cout << "[Looks] the children's masks can't be read: " << e.what() << std::endl;
    }
  return true;
}

void MakeMasks() {
  std::error_code ec;
  // masks made elsewhere ([looks] masks): only read
  if (const std::string fixed = Home(Config::get().looks_masks); !fixed.empty()) {
    fs::path dir = fixed;
    if (dir.is_relative() && !Config::get().config_dir.empty()) dir = fs::path(Config::get().config_dir) / dir;
    if (ReadIndex(dir)) {
      g_masks = (int)Masks::Ready;
      g_gen++;
    } else {
      std::lock_guard<std::mutex> lk(g_mu);
      g_message = "No masks in " + dir.string() + " ([looks] masks): copy the looks folder from your PC's "
                  "~/.cache/nwii-animal-parade after using colours there.";
      g_masks = (int)Masks::Failed;
    }
    return;
  }
  // the masks that come with the mod builder (looks-masks beside apmod.py: made from cleaned textures
  // and fixed by hand); made here only when they're missing or out of date
  const std::string builder = Home(Config::get().mods_builder);
  if (!builder.empty() && ReadIndex(fs::path(builder).parent_path() / "looks-masks")) {
    std::cout << "[Looks] masks: " << (fs::path(builder).parent_path() / "looks-masks").string() << std::endl;
    g_masks = (int)Masks::Ready;
    g_gen++;
    return;
  }
  const fs::path dir = MaskDir();
  {
    std::ifstream sf(dir / "source.txt");
    std::stringstream ss;
    ss << sf.rdbuf();
    if (ss.str() == Source() && ReadIndex(dir) && g_has_kids) {
      g_masks = (int)Masks::Ready;
      g_gen++;
      return;
    }
  }
  if (builder.empty() || !fs::exists(builder, ec)) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_message = "Colours need the mod builder (apmod.py: [mods] builder in the config).";
    g_masks = (int)Masks::Failed;
    return;
  }
  {
    std::lock_guard<std::mutex> lk(g_mu);
    g_message = "Finding the hair and eyes on your copy of the game (once; about half a minute)...";
  }
  const fs::path tmp = dir.string() + ".new";
  fs::remove_all(tmp, ec);
  std::vector<std::string> args = {host::Python(), builder, "looks-masks", Config::get().game_dir + "/files",
                                   nwii::runtime::host::Utf8(tmp)};
  if (!Config::get().looks_clean.empty()) args.insert(args.end(), {"--clean", Home(Config::get().looks_clean)});
  std::string cmd;
  for (const auto &a : args) cmd += (cmd.empty() ? "" : " ") + a;
  std::cout << "[Looks] making the masks: " << cmd << std::endl;
  std::string out;
  const int rc = host::Run(args, [&](const std::string &o) {
    out += o;
    std::cout << o;
  });
  if (rc == 0) {
    std::ofstream(tmp / "source.txt") << Source();
    fs::remove_all(dir, ec);
    fs::create_directories(dir.parent_path(), ec);
    fs::rename(tmp, dir, ec);
  }
  if (rc != 0 || ec || !ReadIndex(dir)) {
    std::lock_guard<std::mutex> lk(g_mu);
    const size_t tail = out.size() > 600 ? out.size() - 600 : 0;
    g_message = "Couldn't find the hair and eyes: " + (ec ? ec.message() : out.substr(tail));
    g_masks = (int)Masks::Failed;
    return;
  }
  g_masks = (int)Masks::Ready;
  g_gen++;
}

// hand-edited masks: a file here with a mask's name is used in its place (never made again, unlike
// the masks themselves); [looks] edits in the config, else ~/.local/share/nwii-animal-parade/looks-edits.
// It may be the texture's size or larger (an HD texture's: the game's own texture gets it scaled down).
fs::path EditsDir() {
  if (const std::string e = Home(Config::get().looks_edits); !e.empty()) {
    fs::path dir = e;
    if (dir.is_relative() && !Config::get().config_dir.empty()) dir = fs::path(Config::get().config_dir) / dir;
    return dir;
  }
  return host::DataHome() / "nwii-animal-parade" / "looks-edits";
}

// g_mu held
bool LoadMask(Mask &m) {
  if (m.tried) return !m.px.empty();
  m.tried = true;
  std::error_code ec;
  std::string path = m.file;
  if (const fs::path edited = EditsDir() / fs::path(m.file).filename(); fs::is_regular_file(edited, ec)) {
    path = edited.string();
    std::cout << "[Looks] edited mask: " << path << std::endl;
  }
  FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  spng_ctx *ctx = spng_ctx_new(0);
  spng_ihdr ihdr;
  size_t size = 0;
  std::vector<uint8_t> rgb;
  if (ctx && !spng_set_png_file(ctx, f) && !spng_get_ihdr(ctx, &ihdr) && !spng_decoded_image_size(ctx, SPNG_FMT_RGB8, &size)) {
    rgb.resize(size);
    if (!spng_decode_image(ctx, rgb.data(), size, SPNG_FMT_RGB8, 0)) m.w = (int)ihdr.width, m.h = (int)ihdr.height;
    else rgb.clear();
  }
  spng_ctx_free(ctx);
  std::fclose(f);
  m.px = std::move(rgb);
  if (m.px.empty()) std::cout << "[Looks] can't read " << path << std::endl;
  return !m.px.empty();
}

// ---- painting

struct Hsv {
  float h, s, v;
};
Hsv ToHsv(float r, float g, float b) {
  const float v = std::max({r, g, b}), d = v - std::min({r, g, b});
  const float s = v > 0 ? d / v : 0;
  float h = 0;
  if (d > 0) {
    h = v == r ? (g - b) / d : v == g ? 2 + (b - r) / d : 4 + (r - g) / d;
    h = std::fmod(h / 6 + 1, 1.f);
  }
  return {h, s, v};
}
void FromHsv(Hsv c, float *rgb) {
  const float h6 = c.h * 6, f = h6 - std::floor(h6);
  const int i = (int)std::floor(h6) % 6;
  const float p = c.v * (1 - c.s), q = c.v * (1 - f * c.s), t = c.v * (1 - (1 - f) * c.s);
  const float tab[6][3] = {{c.v, t, p}, {q, c.v, p}, {p, c.v, t}, {p, q, c.v}, {t, p, c.v}, {c.v, p, q}};
  std::copy(tab[i], tab[i] + 3, rgb);
}
float HueDist(float a, float b) {
  const float d = std::fabs(a - b);
  return std::min(d, 1 - d);
}

// CIE Lab (D65) <-> sRGB 0-1: skin keeps its blush and shading as differences from the skin's own colour
float Lin(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
float Gam(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f; }
void ToLab(const float *rgb, float *lab) {
  const float r = Lin(rgb[0]), g = Lin(rgb[1]), b = Lin(rgb[2]);
  const float x = (0.4124f * r + 0.3576f * g + 0.1805f * b) / 0.95047f, y = 0.2126f * r + 0.7152f * g + 0.0722f * b,
              z = (0.0193f * r + 0.1192f * g + 0.9505f * b) / 1.08883f;
  auto f = [](float t) { return t > 0.008856f ? std::cbrt(t) : 7.787f * t + 16.f / 116; };
  const float fx = f(x), fy = f(y), fz = f(z);
  lab[0] = 116 * fy - 16, lab[1] = 500 * (fx - fy), lab[2] = 200 * (fy - fz);
}
void FromLab(const float *lab, float *rgb) {
  const float fy = (lab[0] + 16) / 116, fx = fy + lab[1] / 500, fz = fy - lab[2] / 200;
  auto f = [](float t) { return t > 0.2069f ? t * t * t : (t - 16.f / 116) / 7.787f; };
  const float x = f(fx) * 0.95047f, y = f(fy), z = f(fz) * 1.08883f;
  const float r = 3.2406f * x - 1.5372f * y - 0.4986f * z, g = -0.9689f * x + 1.8758f * y + 0.0415f * z,
              b = 0.0557f * x - 0.2040f * y + 1.0570f * z;
  rgb[0] = Gam(std::clamp(r, 0.f, 1.f)), rgb[1] = Gam(std::clamp(g, 0.f, 1.f)), rgb[2] = Gam(std::clamp(b, 0.f, 1.f));
}

// separable Gaussian blur of a w x h plane, mirrored at the edges (as scipy's "reflect")
void Blur(std::vector<float> &a, int w, int h, float sigma) {
  const int r = (int)(4 * sigma + 0.5f);
  std::vector<float> k(2 * r + 1);
  float sum = 0;
  for (int i = -r; i <= r; ++i) sum += k[i + r] = std::exp(-0.5f * (i / sigma) * (i / sigma));
  for (float &x : k) x /= sum;
  auto at = [](int i, int n) { return i < 0 ? -i - 1 : i >= n ? 2 * n - i - 1 : i; };
  std::vector<float> t(a.size());
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      float s = 0;
      for (int i = -r; i <= r; ++i) s += k[i + r] * a[(size_t)y * w + at(x + i, w)];
      t[(size_t)y * w + x] = s;
    }
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      float s = 0;
      for (int i = -r; i <= r; ++i) s += k[i + r] * t[(size_t)at(y + i, h) * w + x];
      a[(size_t)y * w + x] = s;
    }
}

float Median(std::vector<float> &v) {
  if (v.empty()) return 0;
  std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
  return v[v.size() / 2];
}
float Percentile(std::vector<float> &v, float p) {
  if (v.empty()) return 0;
  const size_t k = std::min(v.size() - 1, (size_t)(p * (v.size() - 1)));
  std::nth_element(v.begin(), v.begin() + k, v.end());
  return v[k];
}

// The mask scaled up to a larger picture (an HD replacement), its soft edge decided by the picture's own
// texels: in the band where the scaled mask is partial, a texel counts if it looks like the rest of the
// hair (hue and saturation, not lighter than the hair's light end: no rim of skin) or of the iris (not
// eye-white, not the dark lash line); then softened by a texel.
std::vector<float> ScaledPlane(const Mask &m, int ch, const uint8_t *rgba, int w, int h) {
  std::vector<float> up((size_t)w * h);
  const float sx = (float)m.w / w, sy = (float)m.h / h;
  for (int y = 0; y < h; ++y) {
    const float fy = std::clamp((y + 0.5f) * sy - 0.5f, 0.f, m.h - 1.f);
    const int y0 = (int)fy, y1 = std::min(y0 + 1, m.h - 1);
    const float ty = fy - y0;
    for (int x = 0; x < w; ++x) {
      const float fx = std::clamp((x + 0.5f) * sx - 0.5f, 0.f, m.w - 1.f);
      const int x0 = (int)fx, x1 = std::min(x0 + 1, m.w - 1);
      const float tx = fx - x0;
      auto px = [&](int xx, int yy) { return m.px[((size_t)yy * m.w + xx) * 3 + ch] / 255.f; };
      up[(size_t)y * w + x] = (px(x0, y0) * (1 - tx) + px(x1, y0) * tx) * (1 - ty) + (px(x0, y1) * (1 - tx) + px(x1, y1) * tx) * ty;
    }
  }
  if (w <= m.w) return up;
  if (m.child) {  // (its edges are as soft as the painted ones: only leaning to the skin, so that no line
                  // of the old skin stays along the hair)
    if (ch == 2) for (float &v : up) v = std::min(1.f, v * 1.6f);
    return up;
  }
  std::vector<Hsv> c((size_t)w * h);
  std::vector<float> hs, ss, vs;
  for (size_t i = 0; i < c.size(); ++i) {
    c[i] = ToHsv(rgba[i * 4] / 255.f, rgba[i * 4 + 1] / 255.f, rgba[i * 4 + 2] / 255.f);
    if (up[i] > 0.9f) hs.push_back(c[i].h), ss.push_back(c[i].s), vs.push_back(c[i].v);
  }
  if (hs.size() < 50) return up;
  const float hh = Median(hs), hsat = Median(ss), vhi = Percentile(vs, 0.9f);
  std::vector<float> sharp(up.size());
  for (size_t i = 0; i < up.size(); ++i) {
    if (up[i] >= 0.9f) {
      sharp[i] = 1;
    } else if (up[i] <= 0.02f) {
      sharp[i] = 0;
    } else if (ch == 0) {
      const bool like = HueDist(c[i].h, hh) < 0.05f && std::fabs(c[i].s - hsat) < 0.25f;
      sharp[i] = like ? std::clamp((vhi + 0.02f - c[i].v) / 0.08f, 0.f, 1.f) : 0.f;
    } else if (ch == 2) {
      sharp[i] = HueDist(c[i].h, hh) < 0.05f && std::fabs(c[i].s - hsat) < 0.2f;
    } else {
      const Hsv &p = c[i];
      const bool sclera = (p.h > 0.35f && p.h < 0.75f && p.s > 0.04f) || (p.s < 0.12f && p.v > 0.75f);
      sharp[i] = !sclera && p.v > 0.28f && HueDist(p.h, hh) < 0.08f && p.s > 0.18f;
    }
  }
  Blur(sharp, w, h, 1.0f);
  for (size_t i = 0; i < up.size(); ++i) up[i] = up[i] > 0.02f ? sharp[i] : 0.f;
  return up;
}

// the scaled masks of the HD pictures last painted (making one takes a while)
struct Scaled {
  std::string key;
  std::vector<float> hair, eyes, skin;
};
std::list<Scaled> g_scaled;  // g_mu

Mask *MaskFor(const Tex &t, int look) {
  for (const std::string &r : t.readable) {
    auto it = g_mask_files.find(r + "|" + kLookKeys[look]);
    if (it != g_mask_files.end()) return it->second.get();
  }
  return nullptr;
}

// skin: lightness scaled by the new tone's over the old, colour moved by the same amount (blush, lips'
// edges and shading keep their difference from the skin, a little less of it on a darker tone)
struct SkinShift {
  float ref[3], tone[3], l, c;
  SkinShift(const float *from, const float *to) {
    ToLab(from, ref), ToLab(to, tone);
    l = tone[0] / std::max(ref[0], 1.f), c = std::clamp(l, 0.6f, 1.f);
  }
  void Apply(float *rgb, float w) const {
    float lab[3], n[3];
    ToLab(rgb, lab);
    lab[0] = std::clamp(lab[0] * l, 0.f, 100.f);
    lab[1] = tone[1] + (lab[1] - ref[1]) * c, lab[2] = tone[2] + (lab[2] - ref[2]) * c;
    FromLab(lab, n);
    for (int k = 0; k < 3; ++k) rgb[k] = rgb[k] * (1 - w) + n[k] * w;
  }
};

// The chosen skin as the player's model is painted with it. The model's textures are darker than the
// icons' (skin around 0.86 red against 0.97) because the game's light brightens them: painted the icons'
// colour, the light tones all came out white, outdoors and in. So the light end of the scale is
// squeezed: the lightest is the lightest that still shows as skin, and from kSame on nothing changes.
// Cooler light tones take away less yellow for the same reason.
void ModelSkin(const float *chosen, float *out) {
  constexpr float kLightest = 0.35f, kSame = 0.6f;
  float tone = 0, warmth = 0;
  ToneOf(chosen, &tone, &warmth);
  std::copy(chosen, chosen + 3, out);
  if (tone >= kSame) return;
  const float f = tone / kSame;
  float from[3], to[3], lab[3];
  SkinTone(tone, warmth, from), SkinTone(kLightest + (kSame - kLightest) * f, warmth < 0 ? warmth * (0.35f + 0.65f * f) : warmth, to);
  ToLab(from, from), ToLab(to, to), ToLab(chosen, lab);
  for (int k = 0; k < 3; ++k) lab[k] += to[k] - from[k];  // (keeps what the scale can't say exactly)
  FromLab(lab, out);
}

// g_mu held. The skin on the player's cheek as it's drawn now
void PlayerTone(const Colors &c, int look, float *out) {
  std::copy(g_player_cheek[look], g_player_cheek[look] + 3, out);
  if (!c.skin_on) return;
  float skin[3];
  ModelSkin(c.skin, skin);
  SkinShift(g_player_skin[look], skin).Apply(out, 1.f);
}

// g_mu held. The children's skin; false if they keep the game's
bool ChildTone(const Colors &c, int look, float *out) {
  auto s = g_spouses.find(g_spouse);
  if (!g_has_kids || look < 0 || c.kids == Kids::Original || s == g_spouses.end()) return false;
  float a[3], b[3], n[3];
  PlayerTone(c, look, a);
  const float t = c.kids == Kids::Player ? 0.f : c.kids == Kids::Spouse ? 1.f : std::clamp(c.kids_mix, 0.f, 1.f);
  ToLab(a, a), ToLab(s->second.skin, b);
  for (int k = 0; k < 3; ++k) n[k] = a[k] * (1 - t) + b[k] * t;
  FromLab(n, out);
  return true;
}

// g_mu held. A child's texture's mask, if it's one of the player's own children's
Mask *ChildMask(const Tex &t) {
  auto s = g_spouses.find(g_spouse);
  if (s == g_spouses.end()) return nullptr;
  for (const std::string &r : t.readable) {
    auto it = g_child_tex.find(r);
    if (it == g_child_tex.end() || (it->second.tc >= 0 && it->second.tc != s->second.tc)) continue;
    // a face sheet a villagers' baby wears too, while that baby is in sight: theirs is the one to keep
    if (g_other_near && r.find("/BABY_facial_") != std::string::npos) return nullptr;
    return it->second.mask;
  }
  return nullptr;
}

const Tex *Find(const std::string &dolphin_name) {
  if (!g_known) return nullptr;
  auto it = g_tex.find(Lower(dolphin_name));
  return it == g_tex.end() ? nullptr : &it->second;
}

std::filesystem::path Companion(int slot) {
  char name[64];
  std::snprintf(name, sizeof name, "/title/00010000/52424945/data/save/s%04d.sv", slot);
  return std::filesystem::path(devices::nwii_nand_host_path(name).string() + ".look");
}

std::string Hex(const float *c) {
  char s[8];
  std::snprintf(s, sizeof s, "#%02X%02X%02X", (int)std::lround(c[0] * 255), (int)std::lround(c[1] * 255), (int)std::lround(c[2] * 255));
  return s;
}
bool ParseHex(const std::string &s, float *c) {
  unsigned v;
  if (s.size() != 7 || s[0] != '#' || std::sscanf(s.c_str() + 1, "%6x", &v) != 1) return false;
  c[0] = (v >> 16 & 255) / 255.f, c[1] = (v >> 8 & 255) / 255.f, c[2] = (v & 255) / 255.f;
  return true;
}

}  // namespace

static int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

int CurrentLook() {
  // world variable 35: the gender (0 boy, 1 girl); 32: the look (0 A, 1 B)
  const int32_t g = nwii_world_var(35), l = nwii_world_var(32);
  const int32_t spouse = nwii_world_var(76);
  if (g_spouse.exchange(spouse) != spouse) g_gen++;
  if (g_other_near && NowMs() - g_other_baby > 1000) g_other_near = false, g_gen++;
  if (g < 0 || g > 1 || l < 0 || l > 1) return -1;
  const int look = l * 2 + g;
  if (g_look.exchange(look) != look) {
    g_gen++;
    std::cout << "[Looks] the player: " << LookName(look) << " (gender " << g << ", look " << l << ")" << std::endl;
  }
  return look;
}

const char *LookName(int look) {
  static const char *const names[4] = {"Boy A", "Girl A", "Boy B", "Girl B"};
  return look >= 0 && look < 4 ? names[look] : "";
}

Colors Get() {
  std::lock_guard<std::mutex> lk(g_mu);
  return g_colors;
}

void Set(const Colors &c) {
  {
    std::lock_guard<std::mutex> lk(g_mu);
    g_colors = c;
  }
  if (c.Any()) PrepareMasks();
  g_gen++;
}

// g_mu held. The second painting of a child's face sheet, for the right eye: how that eye differs
static const OddEye *RightEyeOf(const Tex &t) {
  if (!g_colors.kids_eye || !(t.looks & kChild)) return nullptr;
  auto o = g_odd.find(g_spouse);
  if (o == g_odd.end() || !ChildMask(t)) return nullptr;
  for (const std::string &r : t.readable)
    if (r.find("_facial_") != std::string::npos) return &o->second;
  return nullptr;
}

// a name with kRightEye at its end: taken off
static bool TakeRightEye(std::string &name) {
  const size_t n = sizeof kRightEye - 1;
  if (name.size() < n || name.compare(name.size() - n, n, kRightEye)) return false;
  name.resize(name.size() - n);
  return true;
}

bool HasOddEyes() {
  if (!HasKids()) return false;
  std::lock_guard<std::mutex> lk(g_mu);
  return g_odd.count(g_spouse) > 0;
}

bool HasRightEye(const std::string &dolphin_name) {
  if (g_look.load() < 0 || g_masks != (int)Masks::Ready) return false;
  const Tex *t = Find(dolphin_name);
  if (!t) return false;
  std::lock_guard<std::mutex> lk(g_mu);
  return RightEyeOf(*t) != nullptr;
}

bool HasKids() { return g_has_kids && g_masks == (int)Masks::Ready; }

bool Tones(const Colors &c, KidTones *out) {
  static const std::unordered_map<int, const char *> names = {
      {1, "Renee"}, {2, "Kathy"}, {3, "Maya"}, {4, "Selena"}, {5, "Phoebe"}, {6, "Candace"}, {7, "Anissa"},
      {8, "Luna"}, {9, "Gill"}, {10, "Jin"}, {11, "Toby"}, {12, "Owen"}, {13, "Luke"}, {14, "Julius"},
      {15, "Chase"}, {16, "Calvin"}, {52, "Harvest Goddess"}, {59, "Witch Princess"}, {60, "Harvest King"}, {61, "Wizard"}};
  const int look = g_look.load();
  if (look < 0 || !HasKids()) return false;
  std::lock_guard<std::mutex> lk(g_mu);
  PlayerTone(c, look, out->player);
  out->spouse_name.clear();
  if (auto s = g_spouses.find(g_spouse); s != g_spouses.end()) {
    std::copy(s->second.skin, s->second.skin + 3, out->spouse);
    ChildTone(c, look, out->child);
    if (auto n = names.find(s->first); n != names.end()) out->spouse_name = n->second;
  }
  return true;
}

bool IsOtherBaby(const std::string &dolphin_name) {
  const Tex *t = Find(dolphin_name);
  if (!t || !(t->looks & kChild) || !HasKids()) return false;
  std::lock_guard<std::mutex> lk(g_mu);
  auto s = g_spouses.find(g_spouse);
  if (s == g_spouses.end()) return false;
  if (g_colors.kids == Kids::Original) return false;
  // only for a spouse whose face sheet a villagers' baby wears (Selena, Anissa, and Candace and Luna, who
  // share one)
  if (const int k = s->first; k != 4 && k != 7 && k != 6 && k != 8) return false;
  for (const std::string &r : t->readable)
    if (auto it = g_child_tex.find(r); it != g_child_tex.end() && r.find("/BABY_head_") != std::string::npos)
      return it->second.tc != s->second.tc;
  return false;
}

void SawOtherBaby() {
  g_other_baby = NowMs();
  if (!g_other_near.exchange(true)) g_gen++;
}

Masks MaskState(std::string *message) {
  if (message) {
    std::lock_guard<std::mutex> lk(g_mu);
    *message = g_message;
  }
  return (Masks)g_masks.load();
}

void PrepareMasks() {
  KnowTextures();
  int expect = (int)Masks::None;
  if (!g_masks.compare_exchange_strong(expect, (int)Masks::Making)) return;
  std::thread(MakeMasks).detach();
}

uint32_t Generation() { return g_gen.load(std::memory_order_relaxed); }

std::string EditsFolder() { return EditsDir().string(); }

void ReloadMasks() {
  {
    std::lock_guard<std::mutex> lk(g_mu);
    for (auto *files : {&g_mask_files, &g_child_masks})
      for (auto &[name, m] : *files) m->px.clear(), m->tried = false, m->w = m->h = 0;
    g_scaled.clear();
  }
  g_gen++;
}

int IsLook(const std::string &dolphin_name) {
  KnowTextures();
  if (!g_known) return -1;
  return Find(dolphin_name) ? 1 : 0;
}

bool Wants(const std::string &texture_name) {
  std::string dolphin_name = texture_name;
  if (TakeRightEye(dolphin_name)) return HasRightEye(dolphin_name);
  const int look = g_look.load();
  if (look < 0 || g_masks != (int)Masks::Ready) return false;
  const Tex *t = Find(dolphin_name);
  if (!t) return false;
  std::lock_guard<std::mutex> lk(g_mu);
  float tone[3];
  if (t->looks & kChild) return ChildTone(g_colors, look, tone) && ChildMask(*t);
  if (!(t->looks >> look & 1)) return false;
  return (g_colors.hair_on || g_colors.eyes_on || g_colors.skin_on) && MaskFor(*t, look);
}

bool Paint(const std::string &texture_name, int w, int h, uint8_t *rgba) {
  std::string dolphin_name = texture_name;
  const bool right_eye = TakeRightEye(dolphin_name);
  const int look = g_look.load();
  if (look < 0 || g_masks != (int)Masks::Ready) return false;
  const Tex *t = Find(dolphin_name);
  const bool child = t && t->looks & kChild;
  if (!t || (!child && !(t->looks >> look & 1))) return false;
  Colors col;
  std::vector<float> hair, eyes, skin;
  float hair_v, eye_s, skin_ref[3];
  OddEye odd{};
  const Mask *m;
  std::string key;
  {
    std::lock_guard<std::mutex> lk(g_mu);
    col = g_colors;
    if (child) {  // (the same painting, with the skin only)
      col.hair_on = col.eyes_on = false, col.skin_on = true;
      if (!ChildTone(g_colors, look, col.skin)) col.skin_on = false;
      if (right_eye)
        if (const OddEye *o = RightEyeOf(*t)) odd = *o, col.eyes_on = true;
    }
    if (!col.hair_on && !col.eyes_on && !col.skin_on) return false;
    Mask *mm = child ? ChildMask(*t) : MaskFor(*t, look);
    if (!mm || !LoadMask(*mm)) return false;
    m = mm;  // (its pixels don't change once read)
    hair_v = m->hair_v, eye_s = m->eye_s;
    std::copy(m->skin, m->skin + 3, skin_ref);
    if (m->model && col.skin_on) {
      const float chosen[3] = {col.skin[0], col.skin[1], col.skin[2]};
      ModelSkin(chosen, col.skin);
    }
    if (w == m->w && h == m->h) {
      hair.resize((size_t)w * h), eyes.resize((size_t)w * h), skin.resize((size_t)w * h);
      for (size_t i = 0; i < hair.size(); ++i)
        hair[i] = m->px[i * 3] / 255.f, eyes[i] = m->px[i * 3 + 1] / 255.f, skin[i] = m->px[i * 3 + 2] / 255.f;
    } else {
      key = m->file + "@" + std::to_string(w) + "x" + std::to_string(h) + "#" + dolphin_name;
      auto it = std::find_if(g_scaled.begin(), g_scaled.end(), [&](const Scaled &s) { return s.key == key; });
      if (it != g_scaled.end()) hair = it->hair, eyes = it->eyes, skin = it->skin, key.clear();
    }
  }
  if (!key.empty()) {  // (made outside the lock: it takes a while on a large picture)
    hair = ScaledPlane(*m, 0, rgba, w, h), eyes = ScaledPlane(*m, 1, rgba, w, h), skin = ScaledPlane(*m, 2, rgba, w, h);
    std::lock_guard<std::mutex> lk(g_mu);
    g_scaled.push_front({key, hair, eyes, skin});
    if (g_scaled.size() > 6) g_scaled.pop_back();
  }
  const Hsv eye = ToHsv(col.eyes[0], col.eyes[1], col.eyes[2]);
  const float vscale = 0.6f + 0.4f * eye.v / 0.6f;
  const SkinShift shift(skin_ref, col.skin);
  bool changed = false;
  for (size_t i = 0; i < hair.size(); ++i) {
    const float wh = col.hair_on ? hair[i] : 0.f, we = col.eyes_on ? eyes[i] : 0.f, ws = col.skin_on ? skin[i] : 0.f;
    if (wh <= 0.f && we <= 0.f && ws <= 0.f) continue;
    uint8_t *p = rgba + i * 4;
    float c[3] = {p[0] / 255.f, p[1] / 255.f, p[2] / 255.f};
    if (ws > 0) shift.Apply(c, ws);
    if (wh > 0) {
      float r = std::max({c[0], c[1], c[2]}) / hair_v;
      if (r > 1) r = 1 + (r - 1) * 0.35f;
      for (int k = 0; k < 3; ++k) c[k] = c[k] * (1 - wh) + std::clamp(col.hair[k] * r, 0.f, 1.f) * wh;
    }
    if (we > 0) {
      const Hsv src = ToHsv(c[0], c[1], c[2]);
      float n[3];
      if (child) FromHsv({odd.h, std::clamp(src.s * odd.s, 0.f, 1.f), std::clamp(src.v * odd.v, 0.f, 1.f)}, n);
      else FromHsv({eye.h, std::clamp(src.s / eye_s * eye.s, 0.f, 1.f), std::clamp(src.v * vscale, 0.f, 1.f)}, n);
      for (int k = 0; k < 3; ++k) c[k] = c[k] * (1 - we) + n[k] * we;
    }
    for (int k = 0; k < 3; ++k) p[k] = (uint8_t)std::lround(std::clamp(c[k], 0.f, 1.f) * 255);
    changed = true;
  }
  return changed;
}

static const char *const kKidsKeys[4] = {"original", "player", "mix", "spouse"};
static void ParseKids(const std::string &key, const std::string &value, Colors &c) {
  if (key == "kidsmix") c.kids_mix = std::clamp((float)std::atof(value.c_str()) / 100.f, 0.f, 1.f);
  if (key == "kidseye") c.kids_eye = value == "1";
  if (key != "kids") return;
  for (int k = 0; k < 4; ++k)
    if (value == kKidsKeys[k]) c.kids = (Kids)k;
}

void SaveSlot(int slot) {
  if (slot < 0 || slot > 2) return;
  const Colors c = Get();
  std::error_code ec;
  const fs::path file = Companion(slot);
  if (!c.Any()) {
    fs::remove(file, ec);
    return;
  }
  std::ofstream out(file);
  out << "# the player's colours (Animal Parade port: the in-game menu's Character tab)\n";
  if (c.hair_on) out << "hair " << Hex(c.hair) << "\n";
  if (c.eyes_on) out << "eyes " << Hex(c.eyes) << "\n";
  if (c.skin_on) out << "skin " << Hex(c.skin) << "\n";
  if (c.kids != Kids::Original) out << "kids " << kKidsKeys[(int)c.kids] << "\n";
  if (c.kids == Kids::Mix) out << "kidsmix " << (int)std::lround(c.kids_mix * 100) << "\n";
  if (c.kids_eye) out << "kidseye 1\n";
  if (!out) std::cerr << "[Looks] couldn't write " << file.string() << std::endl;
}

void LoadSlot(int slot) {
  Colors c;
  if (slot >= 0 && slot <= 2) {
    std::ifstream in(Companion(slot));
    std::string key, value;
    while (in >> key >> value) {
      if (key == "hair") c.hair_on = ParseHex(value, c.hair);
      else if (key == "eyes") c.eyes_on = ParseHex(value, c.eyes);
      else if (key == "skin") c.skin_on = ParseHex(value, c.skin);
      else ParseKids(key, value, c);
    }
  }
  // NWII_LOOKS="hair=#RRGGBB,eyes=#RRGGBB,skin=#RRGGBB,
  // kids=player|mix|spouse,kidsmix=50,kidseye=1": these colours for any save loaded (tests)
  if (const char *env = std::getenv("NWII_LOOKS")) {
    std::stringstream ss(env);
    std::string part;
    while (std::getline(ss, part, ',')) {
      if (part.rfind("hair=", 0) == 0) c.hair_on = ParseHex(part.substr(5), c.hair);
      if (part.rfind("eyes=", 0) == 0) c.eyes_on = ParseHex(part.substr(5), c.eyes);
      if (part.rfind("skin=", 0) == 0) c.skin_on = ParseHex(part.substr(5), c.skin);
      if (const size_t eq = part.find('='); eq != std::string::npos) ParseKids(part.substr(0, eq), part.substr(eq + 1), c);
    }
  }
  if (c.Any())
    std::cout << "[Looks] slot " << slot + 1 << ":" << (c.hair_on ? " hair " + Hex(c.hair) : "")
              << (c.eyes_on ? " eyes " + Hex(c.eyes) : "") << (c.skin_on ? " skin " + Hex(c.skin) : "")
              << (c.kids != Kids::Original ? std::string(" children ") + kKidsKeys[(int)c.kids] : "") << (c.kids_eye ? " one gold eye" : "") << std::endl;
  Set(c);
}

void NewGame() { Set(Colors{}); }

void SkinTone(float tone, float warmth, float *rgb) {
  // light to deep along natural skin colours, then warmer (yellow-red) or cooler (pink)
  static const float stops[6][3] = {{0.984f, 0.902f, 0.843f}, {0.949f, 0.796f, 0.690f}, {0.886f, 0.682f, 0.533f},
                                    {0.776f, 0.557f, 0.400f}, {0.604f, 0.400f, 0.267f}, {0.369f, 0.231f, 0.153f}};
  const float f = std::clamp(tone, 0.f, 1.f) * 5;
  const int i = std::min(4, (int)f);
  const float t = f - i;
  float c[3], lab[3];
  for (int k = 0; k < 3; ++k) c[k] = stops[i][k] * (1 - t) + stops[i + 1][k] * t;
  ToLab(c, lab);
  lab[1] += std::clamp(warmth, -1.f, 1.f) * 3.f, lab[2] += std::clamp(warmth, -1.f, 1.f) * 9.f;
  FromLab(lab, rgb);
}

void ToneOf(const float *rgb, float *tone, float *warmth) {
  float best = 1e9f;
  for (int i = 0; i <= 100; ++i)
    for (int j = -10; j <= 10; ++j) {
      float c[3];
      SkinTone(i / 100.f, j / 10.f, c);
      const float d = (c[0] - rgb[0]) * (c[0] - rgb[0]) + (c[1] - rgb[1]) * (c[1] - rgb[1]) + (c[2] - rgb[2]) * (c[2] - rgb[2]);
      if (d < best) best = d, *tone = i / 100.f, *warmth = j / 10.f;
    }
}

}  // namespace nwii::runtime::looks
