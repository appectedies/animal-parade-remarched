// The player's buttons (include/runtime/controls.h)
#include "runtime/controls.h"
#include <SDL.h>
#include <toml++/toml.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>

namespace nwii::runtime::controls {

namespace {

const std::vector<Control> kKeyboard = {
    {"stick_up", "Nunchuk stick: up"},     {"stick_down", "Nunchuk stick: down"},
    {"stick_left", "Nunchuk stick: left"}, {"stick_right", "Nunchuk stick: right"},
    {"a", "A"},                            {"b", "B"},
    {"c", "C"},                            {"z", "Z"},
    {"one", "1"},                          {"two", "2"},
    {"plus", "+"},                         {"minus", "-"},
    {"home", "Home"},                      {"up", "D-pad up"},
    {"down", "D-pad down"},                {"left", "D-pad left"},
    {"right", "D-pad right"},              {"rub", "Rub with the mouse (2P heart), held"},
    {"viewfinder", "Photo camera: hide / show the viewfinder"},
    {"freecam", "Photo camera: free camera on / off, only while the camera tool is out (then move: stick keys; up / down: D-pad up / down)"},
    {"playcam", "Free camera in play: tap to turn it with the mouse (the wheel zooms), tap again to stop; or hold. Switch it on under Interface"},
    {"playcam_left", "Free camera in play: turn left"},
    {"playcam_right", "Free camera in play: turn right"},
    {"playcam_reset", "Free camera in play: the game's camera again"},
    {"quick1", "Quick item 1 (in the rucksack: gives this key to the highlighted item). Switch them on under Interface"},
    {"quick2", "Quick item 2"},
    {"quick3", "Quick item 3"},
    {"quick4", "Quick item 4"},
    {"quick5", "Quick item 5"},
    {"quick6", "Quick item 6"},
};
const std::vector<Control> kController = {
    {"a", "A"},           {"b", "B"},           {"x", "X"},           {"y", "Y"},
    {"l", "L"},           {"r", "R"},           {"zl", "ZL"},         {"zr", "ZR"},
    {"plus", "+"},        {"minus", "-"},       {"home", "Home"},     {"up", "D-pad up"},
    {"down", "D-pad down"}, {"left", "D-pad left"}, {"right", "D-pad right"},
    {"menu", "Open this menu"},            {"viewfinder", "Photo camera: hide / show the viewfinder"},
    {"freecam", "Photo camera: free camera on / off, only while the camera tool is out (then move: right stick; up / down: D-pad up / down)"},
    {"playcam", "Free camera in play (turned with the right stick), held: right stick up / down nearer / farther (tapped: the game's camera again; switch it on under Interface)"},
    {"quick", "Quick items 1-4, held: with D-pad up, right, down, left (in the rucksack: gives it to the highlighted item). Switch them on under Interface"},
    {"quick1", "Quick item 1, on a button of its own"},
    {"quick2", "Quick item 2, on a button of its own"},
    {"quick3", "Quick item 3, on a button of its own"},
    {"quick4", "Quick item 4, on a button of its own"},
    {"quick5", "Quick item 5, on a button of its own"},
    {"quick6", "Quick item 6, on a button of its own"},
};
// as the game read them before the buttons could be changed
const std::map<std::string, std::vector<std::string>> kKeyboardDefaults = {
    {"stick_up", {"W"}},     {"stick_down", {"S"}},  {"stick_left", {"A"}},       {"stick_right", {"D"}},
    {"a", {"Space", "E", "Mouse Left"}}, {"b", {"Q", "Mouse Right"}}, {"c", {"Tab"}}, {"z", {"Left Shift", "Right Shift"}},
    {"one", {"1"}},          {"two", {"2"}},         {"plus", {"Return"}},        {"minus", {"Backspace"}},
    {"home", {"H"}},         {"up", {"Up"}},         {"down", {"Down"}},          {"left", {"Left", "Mouse Back"}},
    {"right", {"Right", "Mouse Forward"}},    {"rub", {"Left Ctrl", "Right Ctrl"}},
    {"viewfinder", {"V", "Mouse Middle"}},  {"freecam", {"F"}},
    {"playcam", {"Mouse Middle"}},          {"playcam_left", {"Z"}},
    {"playcam_right", {"X"}},               {"playcam_reset", {"R"}},
    {"quick1", {"3"}},       {"quick2", {"4"}},       {"quick3", {"5"}},
    {"quick4", {"6"}},       {"quick5", {"7"}},       {"quick6", {"8"}},
};
const std::map<std::string, std::vector<std::string>> kControllerDefaults = {
    {"a", {"a"}},           {"b", {"b"}},           {"x", {"x"}},           {"y", {"y"}},
    {"l", {"lefttrigger"}}, {"r", {"righttrigger"}}, {"zl", {"leftshoulder"}}, {"zr", {"rightshoulder"}},
    {"plus", {"start"}},    {"minus", {"back"}},    {"home", {"guide"}},    {"up", {"dpup"}},
    {"down", {"dpdown"}},   {"left", {"dpleft"}},   {"right", {"dpright"}}, {"menu", {"rightstick"}},
    {"viewfinder", {"leftstick"}},       {"freecam", {"y"}},
    {"playcam", {"leftstick"}},          {"quick", {"righttrigger"}},
};

// an input, resolved for reading: a key (scancode), a mouse button, a controller button or trigger
struct Input {
  enum Kind { None, Key, Mouse, Button, Trigger } kind = None;
  int code = 0;
};
const char *const kMouse[] = {"", "Mouse Left", "Mouse Middle", "Mouse Right", "Mouse Back", "Mouse Forward"};

Input Resolve(Device d, const std::string &name) {
  Input in;
  if (d == Keyboard) {
    for (int b = 1; b <= 5; ++b)
      if (name == kMouse[b]) return {Input::Mouse, b};
    const SDL_Scancode sc = SDL_GetScancodeFromName(name.c_str());
    if (sc != SDL_SCANCODE_UNKNOWN) in = {Input::Key, (int)sc};
  } else {
    if (name == "lefttrigger") return {Input::Trigger, SDL_CONTROLLER_AXIS_TRIGGERLEFT};
    if (name == "righttrigger") return {Input::Trigger, SDL_CONTROLLER_AXIS_TRIGGERRIGHT};
    const SDL_GameControllerButton b = SDL_GameControllerGetButtonFromString(name.c_str());
    if (b != SDL_CONTROLLER_BUTTON_INVALID) in = {Input::Button, (int)b};
  }
  return in;
}

struct Bindings {
  std::map<std::string, std::vector<std::string>> names[2];
  std::map<std::string, std::vector<Input>> inputs[2];
  void Build(Device d) {
    inputs[d].clear();
    for (const auto &[id, list] : names[d])
      for (const auto &n : list)
        if (const Input in = Resolve(d, n); in.kind != Input::None) inputs[d][id].push_back(in);
  }
};

std::mutex g_mu;
std::shared_ptr<const Bindings> g_cur;  // (readers take a copy of the pointer: no lock while reading)

std::shared_ptr<const Bindings> Current() {
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_cur) {
    auto b = std::make_shared<Bindings>();
    b->names[Keyboard] = kKeyboardDefaults, b->names[Controller] = kControllerDefaults;
    b->Build(Keyboard), b->Build(Controller);
    g_cur = b;
  }
  return g_cur;
}

template <class F> void Change(F f) {
  auto b = std::make_shared<Bindings>(*Current());
  f(*b);
  b->Build(Keyboard), b->Build(Controller);
  std::lock_guard<std::mutex> l(g_mu);
  g_cur = b;
}

const std::vector<Input> &Of(const Bindings &b, Device d, const char *id) {
  static const std::vector<Input> none;
  auto it = b.inputs[d].find(id);
  return it == b.inputs[d].end() ? none : it->second;
}

}  // namespace

const std::vector<Control> &Controls(Device d) { return d == Keyboard ? kKeyboard : kController; }

std::vector<std::string> Get(Device d, const std::string &id) {
  const auto b = Current();
  auto it = b->names[d].find(id);
  return it == b->names[d].end() ? std::vector<std::string>{} : it->second;
}

void Set(Device d, const std::string &id, const std::vector<std::string> &inputs) {
  Change([&](Bindings &b) { b.names[d][id] = inputs; });
}

void ResetToDefaults(Device d) {
  Change([&](Bindings &b) { b.names[d] = d == Keyboard ? kKeyboardDefaults : kControllerDefaults; });
}

std::string DisplayName(Device d, const std::string &input) {
  const Input in = Resolve(d, input);
  if (in.kind == Input::Key) {
    const char *n = SDL_GetKeyName(SDL_GetKeyFromScancode((SDL_Scancode)in.code));  // (the player's layout)
    return n && *n ? n : input;
  }
  if (in.kind == Input::Trigger) return in.code == SDL_CONTROLLER_AXIS_TRIGGERLEFT ? "L2" : "R2";
  if (in.kind == Input::Button) {
    static const std::map<int, const char *> names = {
        {SDL_CONTROLLER_BUTTON_A, "A"},           {SDL_CONTROLLER_BUTTON_B, "B"},
        {SDL_CONTROLLER_BUTTON_X, "X"},           {SDL_CONTROLLER_BUTTON_Y, "Y"},
        {SDL_CONTROLLER_BUTTON_BACK, "Back / View"}, {SDL_CONTROLLER_BUTTON_GUIDE, "Guide"},
        {SDL_CONTROLLER_BUTTON_START, "Start / Menu"}, {SDL_CONTROLLER_BUTTON_LEFTSTICK, "L3 (left stick click)"},
        {SDL_CONTROLLER_BUTTON_RIGHTSTICK, "R3 (right stick click)"}, {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, "L1"},
        {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, "R1"}, {SDL_CONTROLLER_BUTTON_DPAD_UP, "D-pad up"},
        {SDL_CONTROLLER_BUTTON_DPAD_DOWN, "D-pad down"}, {SDL_CONTROLLER_BUTTON_DPAD_LEFT, "D-pad left"},
        {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, "D-pad right"}, {SDL_CONTROLLER_BUTTON_MISC1, "Share / Capture"},
        {SDL_CONTROLLER_BUTTON_PADDLE1, "Back paddle 1"}, {SDL_CONTROLLER_BUTTON_PADDLE2, "Back paddle 2"},
        {SDL_CONTROLLER_BUTTON_PADDLE3, "Back paddle 3"}, {SDL_CONTROLLER_BUTTON_PADDLE4, "Back paddle 4"},
        {SDL_CONTROLLER_BUTTON_TOUCHPAD, "Touchpad click"},
    };
    auto it = names.find(in.code);
    if (it != names.end()) return it->second;
  }
  return input;
}

bool KeyboardHeld(const char *id, const uint8_t *keys, uint32_t mouse) {
  const auto b = Current();
  for (const Input &in : Of(*b, Keyboard, id)) {
    if (in.kind == Input::Key && keys && keys[in.code]) return true;
    if (in.kind == Input::Mouse && (mouse & SDL_BUTTON(in.code))) return true;
  }
  return false;
}

float ControllerValue(SDL_GameController *pad, const char *id) {
  if (!pad) return 0.f;
  const auto b = Current();
  float v = 0.f;
  for (const Input &in : Of(*b, Controller, id)) {
    if (in.kind == Input::Button && SDL_GameControllerGetButton(pad, (SDL_GameControllerButton)in.code)) v = 1.f;
    if (in.kind == Input::Trigger) {
      float t = SDL_GameControllerGetAxis(pad, (SDL_GameControllerAxis)in.code) / 32767.f;
      if (t < 0.2f) t = 0.f;  // dead zone
      v = std::max(v, std::min(1.f, t));
    }
  }
  return v;
}

bool ControllerButtonIs(const char *id, int button) {
  const auto b = Current();
  for (const Input &in : Of(*b, Controller, id))
    if (in.kind == Input::Button && in.code == button) return true;
  return false;
}

std::string InputFromEvent(Device d, const void *ev) {
  const SDL_Event &e = *static_cast<const SDL_Event *>(ev);
  if (d == Keyboard) {
    if (e.type == SDL_KEYDOWN && !e.key.repeat) return SDL_GetScancodeName(e.key.keysym.scancode);
    if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button >= 1 && e.button.button <= 5) return kMouse[e.button.button];
  } else {
    if (e.type == SDL_CONTROLLERBUTTONDOWN)
      if (const char *n = SDL_GameControllerGetStringForButton((SDL_GameControllerButton)e.cbutton.button)) return n;
    if (e.type == SDL_CONTROLLERAXISMOTION && e.caxis.value > 24000) {
      if (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT) return "lefttrigger";
      if (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) return "righttrigger";
    }
  }
  return "";
}

void Load(const toml::table &t) {
  Change([&](Bindings &b) {
    for (const Device d : {Keyboard, Controller}) {
      const toml::table *set = t[d == Keyboard ? "keyboard" : "controller"].as_table();
      if (!set) continue;
      for (const Control &c : Controls(d)) {
        const toml::array *a = (*set)[c.id].as_array();
        if (!a) continue;
        std::vector<std::string> list;
        a->for_each([&](const toml::value<std::string> &v) { list.push_back(*v); });
        b.names[d][c.id] = list;
      }
    }
  });
}

void Save(toml::table &t) {
  const auto b = Current();
  for (const Device d : {Keyboard, Controller}) {
    const auto &defaults = d == Keyboard ? kKeyboardDefaults : kControllerDefaults;
    toml::table set;
    for (const auto &[id, list] : b->names[d]) {
      auto it = defaults.find(id);
      if (it != defaults.end() && it->second == list) continue;
      toml::array a;
      for (const auto &n : list) a.push_back(n);
      set.insert(id, a);
    }
    if (!set.empty()) t.insert(d == Keyboard ? "keyboard" : "controller", set);
  }
}

}  // namespace nwii::runtime::controls
