// The player's hair, eye and skin colours (local addition for Harvest Moon: Animal Parade, RBIEE9): chosen in
// the in-game menu's Character tab, kept with each save, and painted onto every texture that shows the
// player (the 27 outfit models of each look, the map marker, the HUD bust, the save screen) as the
// texture is loaded - the game's own textures and HD pack replacements alike.
//
// Where the hair, eyes and skin are on each texture comes from masks: the ones that come with the mod
// builder (looks-masks beside apmod.py), or else ones it finds on the player's own copy of the game
// (apmod.py looks-masks; apmod/looks.py), made in the background the first time colours are used and
// kept in ~/.cache/nwii-animal-parade/looks. Hand-edited masks go in
// ~/.local/share/nwii-animal-parade/looks-edits ([looks] edits) under the same file names and win.
// [looks] clean_textures in the config: a folder of cleaned copies of the player textures
// (PCCnnn_cmp/tex1_*.png, as Dolphin dumps them) to find the masks on instead of the block-compressed
// originals.
//
// The colours belong to the loaded save: s000N.sv.look beside the save slot (written when the game saves
// the slot, read when it loads it; a new game starts without).
#pragma once
#include <cstdint>
#include <string>

namespace nwii::runtime::looks {

struct Colors {
  bool hair_on = false, eyes_on = false, skin_on = false;
  float hair[3] = {0.4f, 0.25f, 0.15f}, eyes[3] = {0.35f, 0.2f, 0.1f};  // RGB 0-1
  float skin[3] = {0.886f, 0.682f, 0.533f};                              // the new skin's main colour
};

// skin colours for the menu: tone 0 (light) to 1 (deep), warmth -1 (cool, pinker) to 1 (warm, golder);
// ToneOf finds the nearest tone and warmth of a colour
void SkinTone(float tone, float warmth, float *rgb);
void ToneOf(const float *rgb, float *tone, float *warmth);

// the player's look: 0 boy A, 1 girl A, 2 boy B, 3 girl B; -1 when no save is loaded
int CurrentLook();
const char *LookName(int look);

Colors Get();
void Set(const Colors &c);  // takes effect at once (the textures are painted again)

// the masks: ready, being made (message: what's happening), or failed (message: why)
enum class Masks { None, Making, Ready, Failed };
Masks MaskState(std::string *message = nullptr);
void PrepareMasks();  // starts making them if they aren't there (background)
std::string EditsFolder();  // where hand-edited masks go
void ReloadMasks();         // reads the masks again (hand edits made while playing)

// bumped whenever the painted textures change (colours, look, masks ready)
uint32_t Generation();

// texture loading: whether a texture (Dolphin name, e.g. "512x512_0123..._14") shows the player: 1 yes,
// 0 no, -1 not known yet (the game's texture list is still being read)
int IsLook(const std::string &dolphin_name);
// whether it would be painted now
bool Wants(const std::string &dolphin_name);
// paints rgba (w x h, RGBA8) if it should be; true if it changed. Any size: a texture larger than its
// mask (an HD replacement) gets the mask scaled up and its edges matched to the picture. Thread-safe.
bool Paint(const std::string &dolphin_name, int w, int h, uint8_t *rgba);

// save hooks (hle/ap_clothes.cpp: the same places in the game)
void SaveSlot(int slot);
void LoadSlot(int slot);
void NewGame();

}  // namespace nwii::runtime::looks
