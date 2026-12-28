// The player's own buttons in the game's button pictures (include/runtime/prompts.h)
#include "runtime/prompts.h"
#include "runtime/controls.h"
#include "runtime/hires_textures.h"
#include "runtime/user_settings.h"
#include <SDL.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

void nwii_forget_tex_mode(GLuint tex);                               // gx/renderer_gl.cpp
namespace nwii::runtime::hle { extern uint64_t nwii_tex_objects_gen; }  // texture_cache_gl.cpp

namespace nwii::runtime::prompts {
namespace {

// ---- which picture is where

// What a picture stands for: the Wii Remote and Nunchuk's control and the Classic Controller's that does
// the same (the game's message sheet has a row of each, in this order)
enum Role { Stick, Cross, A, B, C, Z, Plus, Minus, One, Two, R, kRoles };
struct Ids { const char *keyboard, *controller; };
constexpr Ids kIds[kRoles] = {{nullptr, nullptr}, {nullptr, nullptr}, {"a", "a"},      {"b", "b"},
                              {"c", "y"},         {"z", "l"},         {"plus", "plus"}, {"minus", "minus"},
                              {"one", "zl"},      {"two", "zr"},      {nullptr, "r"}};

struct Cell { Role role; int x, y, w, h; };
struct Sheet {
  const char *name;  // (paletted ones: any palette)
  int w, h;
  std::vector<Cell> cells;
};
std::vector<Cell> Row(int y, int size, std::initializer_list<Role> roles) {
  std::vector<Cell> out;
  int x = 0;
  for (const Role r : roles) out.push_back({r, x, y, size, size}), x += size;
  return out;
}
std::vector<Cell> operator+(std::vector<Cell> a, const std::vector<Cell> &b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}
// the title's "press the A button": the letter's place, in both lines (the Remote's A, the Classic's a)
std::vector<Cell> Title(int x0, int x1) { return {{A, x0, 0, x1 - x0, 32}, {A, x0, 32, x1 - x0, 32}}; }

const std::vector<Sheet> &Sheets() {
  static const std::vector<Sheet> s = {
      // system/msgIcon: in the text of messages
      {"264x96_b0b7c6e7e260a441", 264, 96,
       Row(24, 24, {Stick, Z, C, Minus, Plus, One, Two, A, B, Cross}) +
           Row(48, 24, {Stick, Z, C, Minus, Plus, One, Two, A, B, Cross, R})},
      // menu_CMN_000_help, _helps: along the bottom of menus, and what a press does on the field
      {"128x128_5732ce4f26a49064", 128, 128, Row(0, 32, {Stick, Cross, A, B}) + Row(32, 32, {C, Plus, Minus, Z})},
      {"80x40_8ab144039df0e509", 80, 40, Row(0, 20, {Stick, Cross, A, B})},
      // menu_CMN_000_Abutton: a message waiting
      {"64x32_60cd20fb277aaaba", 64, 32, Row(0, 32, {A, A})},
      // menu_NEW_010_crosskey: writing a name
      {"40x40_afea8a5284a137a2", 40, 40, Row(0, 40, {Cross})},
      // menu_OTHR_007_select: the title (English, French, German, Italian, Spanish, the disc's first one)
      {"256x64_0e558d89385d48d4", 256, 64, Title(136, 156)},
      {"256x64_8d07faece158a8a5", 256, 64, Title(235, 256)},
      {"256x64_be897153cf6871da", 256, 64, Title(33, 50)},
      {"256x64_dfb2e27ce8cb0695", 256, 64, Title(223, 242)},
      {"256x64_b231e0547fc74f1b", 256, 64, Title(210, 229)},
      {"256x64_b8b2e624c71152fb", 256, 64, Title(109, 131)},
  };
  return s;
}

// ---- the player's buttons, as text the drawing takes apart: "" the game's own picture; else a kind -
// 'K' a key (its name), 'M' a mouse button (SDL's number), 'P' a controller's (SDL's name) - and, for a
// stick or cross on keys, four of them ("K" first, up/down/left/right, each after a '\n')

enum Style { Xbox, PlayStation, Nintendo, Deck };
struct State {
  int style = Xbox;
  std::array<std::string, kRoles> icon;
  bool operator==(const State &o) const { return style == o.style && icon == o.icon; }
};
std::mutex g_mu;
State g_state;
std::atomic<uint32_t> g_gen{0};  // (0: not known yet)

bool Drawable(const std::string &name);  // (below)

std::string IconOf(controls::Device d, const char *id) {
  if (!id) return "";
  for (const std::string &in : controls::Get(d, id)) {
    if (d == controls::Controller) return "P" + in;
    static const char *const mouse[] = {"Mouse Left", "Mouse Middle", "Mouse Right", "Mouse Back", "Mouse Forward"};
    for (int i = 0; i < 5; ++i)
      if (in == mouse[i]) return "M" + std::to_string(i + 1);
    // as the player's keyboard has it, or (letters not drawn here) as a US one does
    const std::string shown = controls::DisplayName(d, in);
    return "K" + (Drawable(shown) ? shown : in);
  }
  return "";
}

std::string Four(const char *const (&ids)[4]) {
  std::string s;
  for (const char *id : ids) {
    const std::string one = IconOf(controls::Keyboard, id);
    if (one.empty()) return "";
    s += (s.empty() ? "" : "\n") + one;
  }
  return s;
}

int StyleOf(SDL_GameController *pad, int chosen) {
  if (chosen >= 2) return chosen - 2;
  static const bool deck = [] {
    const char *e = std::getenv("SteamDeck");  // (set by Steam on one)
    return e && std::atoi(e) != 0;
  }();
  switch (SDL_GameControllerGetType(pad)) {
    case SDL_CONTROLLER_TYPE_PS3:
    case SDL_CONTROLLER_TYPE_PS4:
    case SDL_CONTROLLER_TYPE_PS5: return PlayStation;
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO:
#if SDL_VERSION_ATLEAST(2, 24, 0)
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
#endif
      return Nintendo;
    default: return deck ? Deck : Xbox;  // (Steam shows the Deck's own buttons as an Xbox controller)
  }
}

// ---- drawing: shapes by their distance function, in a cell measured 0-1 across

struct Rgb { float r, g, b; };
constexpr Rgb kEdge{43, 6, 6}, kInk{62, 58, 54}, kLight{252, 252, 249}, kShade{221, 219, 208}, kSide{176, 172, 160},
    kPressed{232, 96, 44};

struct Canvas {
  std::vector<uint8_t> px;  // RGBA
  int w = 0, h = 0;
  // the cell being drawn: its square's corner and size, in pixels
  float ox = 0, oy = 0, size = 1;
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // (nothing is drawn outside)

  void Begin(const Cell &c, int scale) {
    x0 = (float)c.x * scale, y0 = (float)c.y * scale, x1 = x0 + c.w * scale, y1 = y0 + c.h * scale;
    size = std::min(x1 - x0, y1 - y0);
    ox = (x0 + x1 - size) / 2, oy = (y0 + y1 - size) / 2;
    for (int y = (int)y0; y < (int)y1; ++y) std::memset(&px[((size_t)y * w + (size_t)x0) * 4], 0, (size_t)(x1 - x0) * 4);
  }
  // d(x, y): the distance to the shape's edge, negative inside; colour from top to bottom of it
  template <class F> void Fill(F d, Rgb top, Rgb bottom, float t0 = 0.1f, float t1 = 0.9f) {
    for (int y = (int)y0; y < (int)y1; ++y)
      for (int x = (int)x0; x < (int)x1; ++x) {
        const float u = (x + 0.5f - ox) / size, v = (y + 0.5f - oy) / size;
        const float a = std::clamp(0.5f - d(u, v) * size, 0.f, 1.f);
        if (a <= 0) continue;
        const float t = std::clamp((v - t0) / (t1 - t0), 0.f, 1.f);
        const float c[3] = {top.r + (bottom.r - top.r) * t, top.g + (bottom.g - top.g) * t, top.b + (bottom.b - top.b) * t};
        uint8_t *p = &px[((size_t)y * w + x) * 4];
        const float pa = p[3] / 255.f, oa = a + pa * (1 - a);
        for (int i = 0; i < 3; ++i) p[i] = (uint8_t)std::lround((c[i] * a + p[i] * pa * (1 - a)) / oa);
        p[3] = (uint8_t)std::lround(oa * 255);
      }
  }
  template <class F> void Fill(F d, Rgb c) { Fill(d, c, c); }
};

auto Disc(float cx, float cy, float r) {
  return [=](float x, float y) { return std::hypot(x - cx, y - cy) - r; };
}
auto Box(float cx, float cy, float hw, float hh, float r) {
  return [=](float x, float y) {
    const float dx = std::fabs(x - cx) - hw + r, dy = std::fabs(y - cy) - hh + r;
    return std::hypot(std::max(dx, 0.f), std::max(dy, 0.f)) + std::min(std::max(dx, dy), 0.f) - r;
  };
}

// Letters and signs as pen strokes: points as pairs of digits (x, y), strokes apart by spaces, on a grid
// 6 high; x goes to 4 for letters, to 8 for signs
const char *Strokes(const std::string &c) {
  static const std::map<std::string, const char *> t = {
      {"A", "062046 1434"}, {"B", "0600304142330333444536 3606"}, {"C", "4130100105163645"}, {"D", "06002042442606"},
      {"E", "40000646 0333"}, {"F", "400006 0333"}, {"G", "41301001051636454323"}, {"H", "0006 4046 0343"},
      {"I", "2026"}, {"J", "4045361605"}, {"K", "0006 4003 1246"}, {"L", "000646"}, {"M", "0600234046"},
      {"N", "06004640"}, {"O", "103041453616050110"}, {"P", "06003041423303"}, {"Q", "103041453616050110 2446"},
      {"R", "06003041423303 2346"}, {"S", "413010010213334445361605"}, {"T", "0040 2026"}, {"U", "000516364540"},
      {"V", "002640"}, {"W", "0016223640"}, {"X", "0046 4006"}, {"Y", "002340 2326"}, {"Z", "00400646"},
      {"0", "103041453616050110"}, {"1", "112026"}, {"2", "01103041420646"}, {"3", "0110304142331333444536 361605"},
      {"4", "36300444"}, {"5", "4000023243453606"}, {"6", "3010010516364544331304"}, {"7", "004016"},
      {"8", "103041423313020110 13040516364544 4433"}, {"9", "163645413010010213 1343"},
      {"-", "0343"}, {"=", "0242 0444"}, {"+", "0343 2125"}, {".", "2626"}, {",", "2516"}, {";", "2222 2516"},
      {"'", "2021"}, {"/", "4006"}, {"\\", "0046"}, {"[", "30101636"}, {"]", "10303616"}, {"`", "1021"}, {"#", "1016 3036 0242 0444"},
      {"space", "03058583"}, {"enter", "808404 3104 0437"}, {"back", "032181852503 4264 6244"}, {"cross", "0066 6006"}, {"tab", "0363 4163 6345 8086"},
      {"shift", "4004242666648440"}, {"up", "4046 1340 4073"}, {"down", "4046 1346 4673"},
      {"left", "0383 3003 0336"}, {"right", "0383 5083 8356"}, {"menu", "1171 1373 1575"},
      {"view", "0050540400 7282863635"}, {"share", "4044 2240 4062 13167673"}, {"home", "034083 13167673"},
      {"pad", "0181850501"}, {"square", "0060660600"}, {"triangle", "40057540"},
  };
  auto it = t.find(c);
  return it == t.end() ? nullptr : it->second;
}

struct Glyph {
  std::vector<std::array<float, 4>> lines;  // x0 y0 x1 y1
  float width = 0, top = 0;  // (top: above the grid, for dots)
};
void AddGlyph(Glyph &g, const char *s) {
  float w = 0;
  const float x0 = g.lines.empty() && g.width == 0 ? 0 : g.width + 1.7f;
  bool have = false;
  float px = 0, py = 0, lo = 9;
  for (const char *p = s; *p; ++p)
    if (*p != ' ' && p[1]) lo = std::min(lo, (float)(*p - '0')), w = std::max(w, (float)(*p - '0')), ++p;
  for (const char *p = s; *p;) {
    if (*p == ' ') { have = false, ++p; continue; }
    const float x = x0 + (p[0] - '0') - lo, y = (float)(p[1] - '0');
    if (have) g.lines.push_back({px, py, x, y});
    px = x, py = y, have = true, p += 2;
  }
  g.width = x0 + w - lo;
}

// UTF-8 text in capitals; false if a letter isn't drawn here
bool AddText(Glyph &g, const std::string &text) {
  for (size_t i = 0; i < text.size(); ++i) {
    const unsigned char c = (unsigned char)text[i];
    if (c == 0xC3 && i + 1 < text.size()) {  // (Latin letters with dots above)
      const unsigned char u = (unsigned char)text[++i] & ~0x20;  // (small and capital)
      const char *base = u == 0x84 ? "A" : u == 0x96 ? "O" : u == 0x9C ? "U" : nullptr;
      if (!base) return false;
      AddGlyph(g, Strokes(base));
      const float mid = g.width - 2;
      g.top = -1.8f;
      g.lines.push_back({mid - 1, -1.8f, mid - 1, -1.8f}), g.lines.push_back({mid + 1, -1.8f, mid + 1, -1.8f});
      continue;
    }
    const char *s = c < 0x80 ? Strokes(std::string(1, (char)std::toupper(c))) : nullptr;
    if (!s) return false;
    AddGlyph(g, s);
  }
  return !text.empty();
}

// how a key is written on its cap: a sign from Strokes, or (sign false) text
struct Cap { std::string text; bool sign; };
Cap CapOf(const std::string &key) {
  static const std::map<std::string, Cap> t = {
      {"Space", {"space", true}}, {"Return", {"enter", true}}, {"Backspace", {"back", true}}, {"Tab", {"tab", true}},
      {"Left Shift", {"shift", true}}, {"Right Shift", {"shift", true}}, {"Up", {"up", true}}, {"Down", {"down", true}},
      {"Left", {"left", true}}, {"Right", {"right", true}}, {"Left Ctrl", {"CTRL", false}}, {"Right Ctrl", {"CTRL", false}},
      {"Left Alt", {"ALT", false}}, {"Right Alt", {"ALT", false}}, {"Escape", {"ESC", false}}, {"CapsLock", {"CAPS", false}},
      {"PageUp", {"PGUP", false}}, {"PageDown", {"PGDN", false}}, {"Delete", {"DEL", false}}, {"Insert", {"INS", false}},
      {"PrintScreen", {"PRT", false}}, {"ScrollLock", {"SCR", false}}, {"Numlock", {"NUM", false}}, {"Keypad Enter", {"enter", true}},
      {"Left GUI", {"META", false}}, {"Right GUI", {"META", false}}, {"Application", {"menu", true}},
  };
  if (auto it = t.find(key); it != t.end()) return it->second;
  if (key.rfind("Keypad ", 0) == 0) return {"N" + key.substr(7), false};
  std::string s;
  for (const char c : key)
    if (c != ' ' && s.size() < 5) s += c;
  return {s, false};
}
bool Drawable(const std::string &name) {
  Glyph g;
  const Cap c = CapOf(name);
  return c.sign || AddText(g, c.text);
}

// strokes fitted into a box around (cx, cy); pen: half the line's width
void Pen(Canvas &c, const Glyph &g, float cx, float cy, float max_w, float max_h, float pen, Rgb ink) {
  if (g.lines.empty()) return;
  const float w = std::max(g.width, 0.01f), k = std::min((max_w - 2 * pen) / w, (max_h - 2 * pen) / (6 - g.top));
  pen = std::min(pen, k * 0.72f);  // (small writing: a finer pen)
  const float x0 = cx - w * k / 2, y0 = cy - (6 + g.top) / 2 * k;
  c.Fill(
      [&](float x, float y) {
        float best = 1e9f;
        for (const auto &l : g.lines) {
          const float ax = x0 + l[0] * k, ay = y0 + l[1] * k, bx = x0 + l[2] * k - ax, by = y0 + l[3] * k - ay;
          const float n = bx * bx + by * by;
          const float t = n > 0 ? std::clamp(((x - ax) * bx + (y - ay) * by) / n, 0.f, 1.f) : 0.f;
          best = std::min(best, std::hypot(x - ax - bx * t, y - ay - by * t));
        }
        return best - pen;
      },
      ink);
}
void Write(Canvas &c, const std::string &text, float cx, float cy, float w, float h, float pen, Rgb ink = kInk) {
  Glyph g;
  if (AddText(g, text)) Pen(c, g, cx, cy, w, h, pen, ink);
}
void Sign(Canvas &c, const char *name, float cx, float cy, float w, float h, float pen, Rgb ink = kInk) {
  Glyph g;
  if (const char *s = Strokes(name)) AddGlyph(g, s), Pen(c, g, cx, cy, w, h, pen, ink);
}

// a keycap in the middle of (cx, cy), hw/hh: half its size
void Key(Canvas &c, const std::string &name, float cx, float cy, float hw, float hh, bool small) {
  const float edge = small ? 0.032f : 0.055f, r = small ? 0.05f : 0.10f, lip = small ? 0.035f : 0.06f;
  c.Fill(Box(cx, cy, hw, hh, r), kEdge);
  c.Fill(Box(cx, cy, hw - edge, hh - edge, r * 0.7f), kSide);
  c.Fill(Box(cx, cy - lip / 2, hw - edge - lip * 0.4f, hh - edge - lip / 2, r * 0.7f), kLight, kShade, cy - hh, cy + hh);
  const Cap cap = CapOf(name);
  const float w = 2 * (hw - edge - lip * 0.8f), h = 2 * (hh - edge - lip) * (small ? 0.80f : 0.70f), pen = small ? 0.024f : 0.036f;
  if (cap.sign) Sign(c, cap.text.c_str(), cx, cy - lip / 2, w * 0.88f, h * 0.9f, pen);
  else Write(c, cap.text, cx, cy - lip / 2, w * 0.96f, h, pen);
}

void Mouse(Canvas &c, int button) {
  const float cx = 0.5f, cy = 0.49f, hw = 0.30f, hh = 0.42f;
  if (button >= 4) {  // (the thumb's buttons: on the side, forward above)
    const float y = button == 5 ? 0.40f : 0.58f;
    c.Fill(Box(cx - hw, y, 0.10f, 0.095f, 0.05f), kEdge), c.Fill(Box(cx - hw, y, 0.06f, 0.055f, 0.03f), kPressed);
  }
  const auto body = Box(cx, cy, hw - 0.05f, hh - 0.05f, 0.22f);
  c.Fill(Box(cx, cy, hw, hh, 0.26f), kEdge);
  c.Fill(body, kLight, kShade);
  if (button == 1 || button == 3) {
    const float s = button == 1 ? 1.f : -1.f;
    c.Fill([=](float x, float y) { return std::max({body(x, y), (x - cx) * s, y - 0.42f}); }, kPressed);
  }
  c.Fill(Box(cx, 0.42f, hw - 0.04f, 0.018f, 0.01f), kEdge);
  c.Fill(Box(cx, 0.25f, 0.018f, 0.17f, 0.01f), kEdge);
  c.Fill(Box(cx, 0.27f, 0.055f, 0.10f, 0.05f), kEdge);
  c.Fill(Box(cx, 0.27f, 0.026f, 0.07f, 0.026f), button == 2 ? kPressed : kLight);
}

void Round(Canvas &c) {
  c.Fill(Disc(0.5f, 0.49f, 0.455f), kEdge);
  c.Fill(Disc(0.5f, 0.49f, 0.395f), kShade, kLight);  // (a rim lit from below, the cap from above)
  c.Fill(Disc(0.5f, 0.49f, 0.345f), kLight, kShade);
}

// a controller's button by SDL's name
void Pad(Canvas &c, const std::string &b, int style) {
  const bool ps = style == PlayStation, nin = style == Nintendo;
  static const std::map<std::string, std::array<const char *, 4>> shoulders = {
      {"leftshoulder", {"LB", "L1", "L", "L1"}}, {"rightshoulder", {"RB", "R1", "R", "R1"}},
      {"lefttrigger", {"LT", "L2", "ZL", "L2"}}, {"righttrigger", {"RT", "R2", "ZR", "R2"}}};
  if (auto it = shoulders.find(b); it != shoulders.end()) {
    const bool trigger = b.find("trigger") != std::string::npos;
    const float cy = 0.49f, hh = trigger ? 0.42f : 0.33f;
    // (a trigger: rounder and taller at the top)
    const auto shape = [=](float in) {
      return [=](float x, float y) {
        const float full = Box(0.5f, cy, 0.45f - in, hh - in, trigger ? 0.12f : 0.17f)(x, y);
        return trigger ? std::max(full, std::hypot((x - 0.5f) * 0.9f, y - 0.62f) - 0.56f + in) : full;
      };
    };
    c.Fill(shape(0), kEdge);
    c.Fill(shape(0.06f), kLight, kShade);
    Write(c, it->second[style], 0.5f, trigger ? 0.53f : cy, 0.62f, 0.38f, 0.038f);
    return;
  }
  Round(c);
  struct Face { const char *name, *sign; Rgb xbox, ps; };
  static const Face faces[] = {{"a", "cross", {58, 134, 52}, {72, 104, 178}},
                               {"b", "", {188, 48, 42}, {196, 62, 66}},
                               {"x", "square", {40, 92, 176}, {186, 92, 150}},
                               {"y", "triangle", {196, 142, 14}, {44, 146, 122}}};
  for (const Face &f : faces) {
    if (b != f.name) continue;
    if (!ps) {
      Write(c, b, 0.5f, 0.49f, 0.42f, 0.44f, 0.045f, style == Xbox ? f.xbox : kInk);
    } else if (*f.sign) {
      Sign(c, f.sign, 0.5f, b == "y" ? 0.43f : 0.49f, b == "y" ? 0.48f : 0.42f, b == "y" ? 0.62f : 0.42f, 0.034f, f.ps);
    } else {
      c.Fill([](float x, float y) { return std::fabs(std::hypot(x - 0.5f, y - 0.49f) - 0.185f) - 0.032f; }, f.ps);
    }
    return;
  }
  const auto sign = [&](const char *s) { Sign(c, s, 0.5f, 0.49f, 0.46f, 0.38f, 0.034f); };
  const auto text = [&](const std::string &s) { Write(c, s, 0.5f, 0.49f, 0.50f, 0.34f, 0.038f); };
  if (b == "start") nin ? text("+") : sign("menu");
  else if (b == "back") nin ? text("-") : sign(ps ? "share" : "view");
  else if (b == "guide") ps ? text("PS") : sign("home");
  else if (b == "leftstick") text(nin ? "L" : "L3");
  else if (b == "rightstick") text(nin ? "R" : "R3");
  else if (b == "touchpad") sign("pad");
  else if (b == "misc1") sign("share");
  else if (b.rfind("dp", 0) == 0) sign(b.c_str() + 2);
  else if (b.rfind("paddle", 0) == 0) text("P" + b.substr(6));
  else text("?");
}

void One_(Canvas &c, const std::string &icon, int style) {
  if (icon[0] == 'K') Key(c, icon.substr(1), 0.5f, 0.49f, 0.46f, 0.44f, false);
  else if (icon[0] == 'M') Mouse(c, std::atoi(icon.c_str() + 1));
  else Pad(c, icon.substr(1), style);
}

void Draw(Canvas &c, const std::string &icon, int style) {
  std::vector<std::string> four;
  for (size_t i = 0; i <= icon.size();) {
    const size_t e = std::min(icon.find('\n', i), icon.size());
    four.push_back(icon.substr(i, e - i)), i = e + 1;
  }
  if (four.size() == 1) return One_(c, icon, style);
  // up over left, down, right, as on a keyboard
  static const float at[4][2] = {{0.5f, 0.27f}, {0.5f, 0.73f}, {0.17f, 0.73f}, {0.83f, 0.73f}};
  for (int i = 0; i < 4; ++i) Key(c, four[i][0] == 'K' ? four[i].substr(1) : "?", at[i][0], at[i][1], 0.17f, 0.22f, true);
}

// ---- the sheets on the card (GL thread)

constexpr int kScale = 6;  // (more for a texture pack finer than that)
struct Made {
  std::vector<uint8_t> own;  // the game's picture
  std::vector<uint8_t> pack; // the player's texture pack's, once it is loaded
  int pack_w = 0, pack_h = 0, pack_id = -1;
  GLuint tex = 0;
  uint32_t gen = 0;
};
std::vector<Made> &All() {
  static std::vector<Made> m(Sheets().size());
  return m;
}

// a picture made out.w x out.h, smoothly, colours weighted by their opacity
void Resize(const std::vector<uint8_t> &src, int w, int h, Canvas &out) {
  const float step_x = (float)w / out.w, step_y = (float)h / out.h;
  out.px.assign((size_t)out.w * out.h * 4, 0);
  for (int y = 0; y < out.h; ++y)
    for (int x = 0; x < out.w; ++x) {
      const float sx = (x + 0.5f) * step_x - 0.5f, sy = (y + 0.5f) * step_y - 0.5f;
      const int ix = (int)std::floor(sx), iy = (int)std::floor(sy);
      float sum[4] = {};
      for (int k = 0; k < 4; ++k) {
        const int px = ix + (k & 1), py = iy + (k >> 1);
        const float f = ((k & 1) ? sx - ix : 1 - sx + ix) * ((k >> 1) ? sy - iy : 1 - sy + iy);
        const uint8_t *p = &src[((size_t)std::clamp(py, 0, h - 1) * w + std::clamp(px, 0, w - 1)) * 4];
        for (int i = 0; i < 3; ++i) sum[i] += p[i] * p[3] * f;
        sum[3] += p[3] * f;
      }
      uint8_t *o = &out.px[((size_t)y * out.w + x) * 4];
      if (sum[3] > 0)
        for (int i = 0; i < 3; ++i) o[i] = (uint8_t)std::lround(std::min(255.f, sum[i] / sum[3]));
      o[3] = (uint8_t)std::lround(sum[3]);
    }
}

}  // namespace

void Update(SDL_GameController *pad) {
  static SDL_GameController *last_pad = nullptr;
  static int last_choice = -1;
  static uint32_t calls = 0;
  const int choice = settings::ButtonPictures();
  // (changed keys, or another keyboard layout: seen within the second)
  if (choice == last_choice && pad == last_pad && calls++ % 60) return;
  last_choice = choice, last_pad = pad;
  if (!choice) return;
  State s;
  if (pad) s.style = StyleOf(pad, choice);
  const auto dev = pad ? controls::Controller : controls::Keyboard;
  for (int r = A; r < kRoles; ++r) s.icon[r] = IconOf(dev, pad ? kIds[r].controller : kIds[r].keyboard);
  if (!pad) {  // (a controller's sticks are the sticks, and a cross is a cross)
    s.icon[Stick] = Four({"stick_up", "stick_down", "stick_left", "stick_right"});
    s.icon[Cross] = Four({"up", "down", "left", "right"});
  }
  std::lock_guard<std::mutex> l(g_mu);
  if (g_gen && s == g_state) return;
  g_state = std::move(s);
  ++g_gen;
}

bool SheetSize(uint32_t w, uint32_t h) {
  for (const Sheet &s : Sheets())
    if ((uint32_t)s.w == w && (uint32_t)s.h == h) return true;
  return false;
}

int SheetOf(const std::string &name) {
  const auto &all = Sheets();
  for (size_t i = 0; i < all.size(); ++i)
    if (name.rfind(std::string(all[i].name) + "_", 0) == 0) return (int)i;
  return -1;
}

void Keep(int sheet, const uint8_t *rgba) {
  Made &m = All()[sheet];
  if (m.own.empty()) m.own.assign(rgba, rgba + (size_t)Sheets()[sheet].w * Sheets()[sheet].h * 4);
}

GLuint Get(int sheet, int hires_id) {
  if (!settings::ButtonPictures()) return 0;
  const uint32_t gen = g_gen.load();
  Made &m = All()[sheet];
  if (!gen || m.own.empty()) return 0;
  // what stays of the sheet (sticks, the cross, the words around a button) is the texture pack's, if it has
  // the sheet; the game's own until the pack's is loaded
  if (hires_id != m.pack_id) {
    const GLuint tex = hires_id >= 0 ? hle::hires::Get(hires_id) : 0;
    if (tex || hires_id < 0) {
      m.pack.clear(), m.pack_id = hires_id, m.gen = 0;
      if (tex) {
        ++hle::nwii_tex_objects_gen;
        glBindTexture(GL_TEXTURE_2D, tex);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &m.pack_w);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &m.pack_h);
        m.pack.resize((size_t)m.pack_w * m.pack_h * 4);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, m.pack.data());
      }
    }
  }
  if (m.tex && m.gen == gen) return m.tex;
  State s;
  {
    std::lock_guard<std::mutex> l(g_mu);
    s = g_state, m.gen = g_gen;
  }
  const Sheet &sh = Sheets()[sheet];
  Canvas c;
  const bool pack = !m.pack.empty();
  const int scale = pack ? std::clamp((m.pack_w + sh.w - 1) / sh.w, kScale, 12) : kScale;
  c.w = sh.w * scale, c.h = sh.h * scale;
  if (pack) Resize(m.pack, m.pack_w, m.pack_h, c);
  else Resize(m.own, sh.w, sh.h, c);
  for (const Cell &cell : sh.cells)
    if (!s.icon[cell.role].empty()) c.Begin(cell, scale), Draw(c, s.icon[cell.role], s.style);
  if (const char *dir = std::getenv("NWII_PROMPTDUMP"))  // <folder>: each sheet as drawn (tests)
    if (FILE *f = std::fopen((std::string(dir) + "/" + sh.name + ".pam").c_str(), "wb")) {
      std::fprintf(f, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", c.w, c.h);
      std::fwrite(c.px.data(), 1, c.px.size(), f);
      std::fclose(f);
    }
  if (!m.tex) {
    glGenTextures(1, &m.tex);
    hle::hires::MarkHires(m.tex);
  }
  ++hle::nwii_tex_objects_gen;  // (binds it to the active unit)
  glBindTexture(GL_TEXTURE_2D, m.tex);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, c.w, c.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, c.px.data());
  glGenerateMipmap(GL_TEXTURE_2D);
  nwii_forget_tex_mode(m.tex);
  return m.tex;
}

}  // namespace nwii::runtime::prompts
