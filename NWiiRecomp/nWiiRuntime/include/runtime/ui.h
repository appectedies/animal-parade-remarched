// The game's own menus (local addition for Harvest Moon: Animal Parade, RBIEE9), drawn with Dear
// ImGui (MIT license) in the game's window, and usable with a controller (the Steam Deck):
//
//   the start screen   before the game starts: the game folder (the extracted disc), graphics,
//                      mods (on/off, order), controls; Play starts the game
//   the in-game menu   F1, or click the right stick: the game pauses (at its next tick) under it;
//                      volume, graphics (what can't change live says so, and the menu can restart
//                      the game), mods, controls, the start screen on/off, quit
//
// Changes go to the player's settings file (user_settings.h); config.toml is left as it is.
#pragma once
#include <string>

struct SDL_Window;
union SDL_Event;

namespace nwii::runtime::ui {

// Whether to show the start screen: not with no window or in a scripted run (an offscreen video
// driver, NWII_INPUT_REPLAY), nor when the player chose to skip it - NWII_START=1/0 decides instead
bool WantStartScreen();

// Runs the start screen in the window (its GL context current on this thread) until the player
// chooses Play (true; Config and the settings file then hold their choices) or quits (false).
// NWII_UISHOT=<file.ppm>: save a picture of it after a few frames and quit (NWII_UITAB=<n>: that tab;
// NWII_UIPLAY=1: Play instead of quitting - also without a picture, once the game folder is ready;
// NWII_UIEXTRACT=<disc image>: extract it at once)
bool StartScreen(SDL_Window *window);

// The game folder for a folder chosen: itself, or the DATA folder in it (Dolphin's "Extract Entire
// Disc" puts sys/ and files/ there); "~" expanded
std::string FindGameDir(const std::string &dir);

// The game folder's problem, or "" when it holds the USA disc of Animal Parade (sys/boot.bin
// RBIEE9, sys/main.dol, files/)
std::string CheckGameDir(const std::string &dir);

// The program's command line (for the menu's restart)
void SetCommandLine(int argc, char **argv);
// The game starts now: settings changed from here on that need a restart say so
void MarkStarted();

// The in-game menu. Main thread: each window event; true = it opened or closed the menu (F1, the
// right stick's click) and goes no further
bool OverlayEvent(const SDL_Event &e);
bool OverlayOpen();
// The port's own cursor (settings::OwnCursor) is to be drawn in the window: told by the main thread's
// input (hle/ap_kpad.cpp), which hides the desktop's
void ShowOwnCursor(bool on);
bool OverlayPaused();  // the game is held while the menu is open
// Presenting thread (its GL context current): draws the menu over the picture, when open
void OverlayDraw(SDL_Window *window);
// Game thread, between ticks: while the menu is open (and until what closed it is let go) the game
// waits here; returns how long, in seconds (0 when the menu is closed). running(arg) false: stop
// waiting (the program is quitting)
double OverlayHold(bool (*running)(void *), void *arg);

}  // namespace nwii::runtime::ui
