// Quick items (local addition for Harvest Moon: Animal Parade, RBIEE9): six items of the player's choice, each
// on a button of its own. In the rucksack the button gives itself to the highlighted item (again: takes it
// back); while walking around it takes that item in hand, or puts it away. hle/ap_quickitems.cpp keeps them,
// hle/ap_holditem.cpp does what the buttons ask for, hle/ap_kpad.cpp reads them, ui/menus.cpp draws the tags.
// Kept with each save: s000N.sv.quick, beside the slot (written when the game saves).
#pragma once
#include <cstdint>

namespace nwii::runtime::quick {

constexpr int kCount = 6;
constexpr uint32_t kNoItem = 0xFFFF;

// a button went down (any thread); and the game asking for the last one, once (-1: none lately)
void Pressed(int n);
int TakePress();

uint32_t Get(int n);           // the item on a button (kNoItem: none)
int ButtonOf(uint32_t item);   // and the button an item is on (-1: none)
// the button given to an item; its own again: taken back (false)
bool Toggle(int n, uint32_t item);

// Whether the D-pad belongs to the quick items while their button is held: walking around, or in the rucksack
void SetReady();
bool Ready();

// What the rucksack shows: the button (or -1) of each of its 30 slots, for the tags drawn over it. Good for
// a few frames: gone with the page
void ShowTags(const int *buttons);
bool Tags(int *buttons);
// How a button is called at the moment: a key's name, or for a controller's D-pad direction 1-4 (up, right,
// down, left) in *arrow
void SetController(bool on);
const char *Label(int n, int *arrow);

void SaveSlot(int slot);
void LoadSlot(int slot);
void NewGame();

}  // namespace nwii::runtime::quick
