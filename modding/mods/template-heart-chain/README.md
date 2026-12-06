# Template: heart event chain

Three heart events for one villager, chained with flags, written with names instead of numbers so
the build picks free event slots, flags and message ids for you (see the main README, "Named events,
flags and messages").

| part | when | trigger | conditions |
|---|---|---|---|
| 1 | 2 hearts | talk to Hamilton, 6:00-18:00 | step = 0 |
| 2 (yes) | 4 hearts | step out of your house before noon | step = 1, garden = 1 |
| 2 (not now) | 4 hearts | the same | step = 1, garden = 2 |
| 3 | 6 hearts | talk to Hamilton after 17:00 | step = 2 |

- `step` is how far the chain has got (each part sets the next number), so the parts play in order
  and only once each.
- `garden` remembers the answer in part 1. Part 2 comes in two versions with different conditions;
  that's how a later event reacts to an earlier choice.
- Hearts are character variable 1 (`{"chara": 17, ">=": 400}` = 4 hearts; 100 per heart).
- Talk events play where you're standing and use the talk camera; the map event (part 2) places
  everyone itself.

## Make your own

1. Copy this folder and give it a new name (the folder name keeps your numbers separate from this
   template's in `mods/allocations.json`).
2. In `mod.json`: change the name and description, `charaId` and the `chara` conditions to your
   villager's talk-file number (`talk/NPC_nnName.tak`: 1 Renee ... 17 Hamilton ... 61), the heart
   thresholds, times and triggers, and the text. Message names are yours to choose; scripts use them
   as `@name`.
3. In the `.opal` scripts: the villager number in `actor_load`, `motion_load`, `cam_talk`,
   `actor_turn_to` and `msg`, the motions (each villager has their own: keep 402/403 for Hamilton,
   or copy the `motion_load` numbers from one of your villager's own event scripts), gifts (`give_item(item, count)`), and the
   positions in map events.
4. Run `python3 apmod.py build ...` and test. To replay, use a save from before the first part.
