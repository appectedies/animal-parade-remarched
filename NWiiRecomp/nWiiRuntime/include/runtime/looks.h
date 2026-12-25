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
// The player's children can have the player's skin, their other parent's, or a mix of the two (the skin only;
// their hair and eyes are the game's). A child's textures come in one version per possible spouse, so only
// the ones of the player's own spouse are painted: the villagers' babies wear the others.
//
// The colours belong to the loaded save: s000N.sv.look beside the save slot (written when the game saves
// the slot, read when it loads it; a new game starts without).
#pragma once
#include <cstdint>
#include <string>

namespace nwii::runtime::looks {

enum class Kids { Original, Player, Mix, Spouse };  // whose skin the player's children have

struct Colors {
  bool hair_on = false, eyes_on = false, skin_on = false;
  float hair[3] = {0.4f, 0.25f, 0.15f}, eyes[3] = {0.35f, 0.2f, 0.1f};  // RGB 0-1
  float skin[3] = {0.886f, 0.682f, 0.533f};                              // the new skin's main colour
  Kids kids = Kids::Original;
  float kids_mix = 0.5f;  // Kids::Mix: 0 the player's skin, 1 the spouse's
  bool kids_eye = false;  // the Wizard's children: one gold eye, like their father (HasOddEyes)
  bool Any() const { return hair_on || eyes_on || skin_on || kids != Kids::Original || kids_eye; }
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

// the children's skin: whether the masks for it are there, and the skins as the menu shows them (the
// cheeks' colours, sRGB 0-1). Tones is false with no save loaded or no masks; spouse_name is empty (and spouse
// and child aren't set) when the player isn't married.
bool HasKids();
struct KidTones {
  float player[3], spouse[3], child[3];
  std::string spouse_name;
};
bool Tones(const Colors &c, KidTones *out);
// texture loading: whether a texture is the head of a baby that isn't the player's (the villagers' babies
// share a few face sheets with the player's), and that one is being drawn now
bool IsOtherBaby(const std::string &dolphin_name);
void SawOtherBaby();

// Eyes of two colours. The Wizard's face sheet has a second row of eyes for his right one; his children's
// has one set, drawn on both sides (the icons of them have his two colours). Their right eye is a
// piece of its own, so it can be drawn from a second painting of the sheet: Paint and Wants take a texture's
// name with kRightEye added for that one.
inline constexpr char kRightEye[] = "#eye";
bool HasOddEyes();                                   // the player's spouse has them (and the masks know)
bool HasRightEye(const std::string &dolphin_name);  // this texture has such a second painting now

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
