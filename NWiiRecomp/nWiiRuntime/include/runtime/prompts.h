// The game's button pictures, drawn as the player's own keys or controller buttons (local addition for
// Harvest Moon: Animal Parade, RBIEE9; hle/ap_prompts.cpp). The game keeps them on a few texture sheets,
// known by their Dolphin-style names (hires_textures.h). While the setting is on ([controls]
// button_pictures, NWII_PROMPTS), a sheet is replaced by a larger copy whose button cells are drawn
// here, from the bindings (controls.h) and the kind of controller; the rest of it stays the game's.
#pragma once
#include <glad/glad.h>
#include <cstdint>
#include <string>

struct _SDL_GameController;

namespace nwii::runtime::prompts {

// Main thread, each frame: the controller the game is played with (null: keyboard and mouse)
void Update(_SDL_GameController *pad);

// Whether a texture of this size could be one of the sheets (before working out its name)
bool SheetSize(uint32_t w, uint32_t h);
// The sheet with this name, or -1
int SheetOf(const std::string &dolphin_name);
// GL thread: the game's own picture of a sheet (RGBA)
void Keep(int sheet, const uint8_t *rgba);
// GL thread: the sheet with the player's buttons, or 0 while the game's own is wanted. hires_id: the
// texture pack's version of it (hires::Find), which the rest of the sheet is taken from; -1 none
GLuint Get(int sheet, int hires_id);

}  // namespace nwii::runtime::prompts
