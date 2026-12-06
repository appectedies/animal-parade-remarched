// The player's buttons (local addition for Harvest Moon: Animal Parade, RBIEE9): which keys, mouse
// buttons and controller buttons stand for the Wii controls (hle/ap_kpad.cpp reads them). Two sets:
//
//   keyboard    the Wii Remote and Nunchuk (keys and mouse buttons; the mouse is the pointer)
//   controller  the Classic Controller (any SDL game controller's buttons and triggers; the sticks
//               stay the sticks), and the button that opens the in-game menu
//
// Each control can have several inputs. Changed ones are kept in the player's settings file
// (user_settings.h) as names - keys by SDL scancode name ("Space", "Left Shift"), "Mouse Left",
// controller inputs by SDL's names ("a", "leftshoulder", "lefttrigger"):
//
//   [controls.keyboard]    a = ["Space", "E", "Mouse Left"]
//   [controls.controller]  menu = ["rightstick"]
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <toml++/toml.hpp>

struct _SDL_GameController;
typedef struct _SDL_GameController SDL_GameController;

namespace nwii::runtime::controls {

enum Device { Keyboard = 0, Controller = 1 };

struct Control {
  const char *id;     // the settings file's name for it
  const char *label;  // as the menu shows it
};
// The controls of a set, in the menu's order
const std::vector<Control> &Controls(Device d);

// A control's inputs (names, as kept in the settings file)
std::vector<std::string> Get(Device d, const std::string &id);
void Set(Device d, const std::string &id, const std::vector<std::string> &inputs);
void ResetToDefaults(Device d);
// An input's name as the player sees it ("Space", "Mouse Left", "L1", "R2")
std::string DisplayName(Device d, const std::string &input);

// Reading them (any thread). keys: SDL_GetKeyboardState; mouse: SDL_GetMouseState's buttons, or 0
// to leave mouse buttons out (the mouse is the 2P heart then)
bool KeyboardHeld(const char *id, const uint8_t *keys, uint32_t mouse);
// 0-1: a trigger's travel, 1 for a held button
float ControllerValue(SDL_GameController *pad, const char *id);
// Whether a controller button (SDL_GameControllerButton) is bound to the control
bool ControllerButtonIs(const char *id, int button);

// The input a menu waiting for "press a key" got from an SDL event, as a name ("" = none)
std::string InputFromEvent(Device d, const void *sdl_event);

// The settings file's [controls] (only what differs from the defaults is written)
void Load(const toml::table &controls);
void Save(toml::table &controls);

}  // namespace nwii::runtime::controls
