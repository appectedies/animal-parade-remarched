// The player's own settings (local addition for Harvest Moon: Animal Parade, RBIEE9): what the
// start screen and the settings menu change, kept in ~/.config/nwii-animal-parade/settings.toml
// ($XDG_CONFIG_HOME if set). It holds only what differs from config.toml, in config.toml's own
// sections, and is read on top of it - so config.toml stays as written (comments and all), and a
// setting changed there still applies unless the player changed it in the game.
//
//   [game]      dir = "<the extracted disc: sys/, files/>",
//               quick_fade = true (map changes: the music fades out quicker, so less waiting in black),
//               area_name_card = "short" / "off" (map changes: the place's name card shown briefly, or not),
//               play_camera = true (outdoors the player turns the camera: ap_orbit.cpp), play_camera_speed = 25-200 (percent),
//               play_camera_flip_x, play_camera_flip_y = true (its directions turned round),
//               play_camera_follow = true (it swings round behind the character),
//               hold_from_rucksack = true (an item's menu in the rucksack: hold, eat, move, throw away),
//               quick_items = true (items on buttons of their own: quick_items.h),
//               skip_opening = true (no wrist strap warning or company logos before the title screen)
//   [graphics]  internal_resolution, fullscreen, frame_interpolation ("auto", "always", "off"), widescreen,
//               msaa = 0/2/4/8 (anti-aliasing: smooth edges, the alpha-tested ones too),
//               grass_fix = false (fuzzy grass hides what's behind it even where faint, as on the Wii),
//               hide_button_prompts = true (the field's corner prompts - Help, Check... - not drawn),
//               hud_size = 50-100 (the field HUD's size, percent, each piece toward its corner)
//   [textures]  enabled = false   (the texture packs off)
//   [launcher]  skip_start_screen = true,
//               check_updates = true/false (once a day, ask GitHub whether a newer release is out: ui/menus.cpp),
//               update_checked = <unix time of the last check>, update_latest = "<the newest release's tag then>",
//               update_failed = true (the last look couldn't tell)
//   [audio]     volume = 0.0-1.0
//   [photos]    save = false (the camera's pictures not saved as PNGs), folder = "<where they go>",
//               camera_boost = true/false (the camera's view drawn at twice the resolution)
//   [mods]      folder = "<the mods folder>" (in place of config.toml's)
//   [controls]  button_pictures = "auto" (the game's button pictures shown as the player's; prompts.h)
//   [controls.keyboard], [controls.controller]   changed buttons (controls.h)
#pragma once
#include <string>
#include <vector>

namespace nwii::runtime::settings {

struct User {
  std::string game_dir;     // "" = none chosen (the command line's wins)
  bool textures_on = true;  // the texture packs (config.toml's [textures] packs) in use
  bool skip_start_screen = false;
  int check_updates = -1;          // look for a newer release: 1 yes, 0 no, -1 not asked yet
  long long update_checked = 0;    // when it last looked (unix time)
  std::string update_latest;       // the newest release's tag it found then
  bool update_failed = false;      // the last look couldn't tell (no connection, or nothing published)
  float volume = 1.f;
  bool photos_on = true;    // the camera's pictures saved as PNGs too
  std::string photo_dir;    // where ("" = the default, PhotoDefault())
  int msaa = 0;             // anti-aliasing samples (0 off; 2, 4, 8): read at the start (restart to change)
  std::string mods_dir;     // the mods folder chosen ("" = config.toml's, ModsDefault())
  bool grass_fix = true;    // faint fuzzy grass doesn't hide what's drawn behind it after it (GrassFix)
  bool show_fps = false;      // the frame rate counter at the top of the screen (ShowFps; NWII_SHOWFPS=0/1)
  bool own_cursor = false;    // the mouse's cursor drawn by the port, the desktop's hidden (OwnCursor; NWII_OWNCURSOR=0/1)
  bool hide_prompts = false;  // the field's button prompts in the top-right corner not drawn (HidePrompts)
  int hud_size = 100;         // the field HUD's size in percent, 50-100 (HudScale)
  int camera_boost = -1;    // the camera's view at twice the resolution: 1 on, 0 off, -1 the default (CameraBoost)
  bool quick_fade = false;  // map changes: the music's fade-out before loading shortened (ap_transitions.cpp)
  int area_card = 0;        // map changes: the place's name card 0 as the game shows it, 1 briefly, 2 not at all
  // the game's button pictures ([controls] button_pictures): 0 its own, 1 the player's keys or controller
  // buttons ("auto"), 2-5 the same with the controller taken for an "xbox", "playstation", "nintendo", "deck"
  int button_pictures = 0;
  bool play_camera = false;    // the free camera in play, outdoors (PlayCamera; ap_orbit.cpp)
  int play_camera_speed = 100;  // how fast it turns, percent
  bool play_camera_flip_x = false, play_camera_flip_y = false;
  bool play_camera_follow = false;  // it swings round behind the character as it walks
  bool hold_from_rucksack = false;  // an item's menu in the rucksack: hold, eat... (ap_holditem.cpp)
  bool quick_items = false;  // items on buttons of their own (quick_items.h)
  bool skip_opening = false;  // the wrist strap warning and the logos before the title left out (ap_transitions.cpp)
  std::vector<std::string> packs;  // config.toml's texture packs (Config's list is emptied when off)
};

// The settings file's path
std::string Path();
// Reads the file on top of the loaded config.toml (call right after Config::load)
void Load();
User &Get();
// Writes what differs from config.toml; false (and a log line) if it can't
bool Save();
// The texture packs on or off (Config::texture_packs follows)
void SetTextures(bool on);
// The sound's volume, 0-1 (read by the audio feed on another thread)
void SetVolume(float v);
float Volume();
// The camera's pictures as PNGs (the renderer's thread asks, the menus change it): the folder to
// save in, "" when they aren't saved
std::string PhotoFolder();
std::string PhotoDefault();  // ~/Pictures/Animal Parade (XDG_PICTURES_DIR's when set)
void SetPhotos(bool on, const std::string &dir);
// The camera's resolution boost (any thread): the player's choice, else on - off with NWII_CAMBOOST=0
// (the Steam Deck's launcher)
bool CameraBoost();
// The grass fix on (the renderer's thread asks; NWII_NOGRASSFIX=1 turns it off)
bool GrassFix();
bool HidePrompts();
bool ShowFps();
bool OwnCursor();
bool QuickFade();  // (bools/ints the menu sets; read by the game thread's hooks)
int AreaCard();
int ButtonPictures();  // (NWII_PROMPTS=0-5)
bool PlayCamera();   // (NWII_PLAYCAM=0/1)
bool HoldFromRucksack();  // (NWII_HOLDITEM overrides)
bool QuickItems();  // (NWII_QUICKITEMS=0/1)
bool SkipOpening();  // (NWII_SKIPOPENING=0/1)
float HudScale();
// Anti-aliasing samples the game started with (0 = off; NWII_MSAA overrides the setting)
int Msaa();
void SetCameraBoost(bool on);
// The mods folder: config.toml's, and the player's choice in its place ("" = config.toml's again;
// Config::mods_folder follows)
std::string ModsDefault();
void SetModsFolder(const std::string &dir);

}  // namespace nwii::runtime::settings
