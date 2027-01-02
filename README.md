# Animal Parade Remarched

An unofficial native port (recomp) of *Harvest Moon: Animal Parade* (Wii, USA release, game ID
RBIEE9) for Windows, Linux and the Steam Deck, built with
[NWiiRecomp](https://github.com/BlackLineInteractive/NWiiRecomp). This is an early public preview.

The game's code is translated from **your own disc** into C++ and built on your machine, with a
native runtime in place of the Wii hardware. On top of that, this port adds:

- **[Lua modding](#lua-modding):** scripts that react to the game as it runs, and change it.
- **[Full mouse support](#mouse-support)** in a game that never used the Wii Remote's pointer in its menus.
- **[Character customization](#character-customization):** your own hair, eye and skin colours, kept with each save.
- **[A Mod Manager](#mods)** for items, shops, recipes, crops, dialogue, events, models and more.
- **[Quicker items](#rucksack-and-quick-items):** hold, eat or throw things away straight from the rucksack, and favourite items on buttons of their own.
- **[Smoother, sharper pictures](#graphics-and-camera):** 60, 120, 144 or 165 pictures a second to suit your display, widescreen, HD textures, a free camera and a better photo camera.

This is a fan project. It is not affiliated with or endorsed by Marvelous, Natsume, Nintendo or any
other rights holder, and all trademarks belong to their owners.

**No game code or data is included here**, and none may be shared: you need your own copy of the
USA disc. Built copies of the game (the `AnimalParade` program) contain the game's translated code,
so please don't share those either.

## Lua modding

A mod can carry a Lua 5.4 script. The port loads it when the game starts, so there is nothing to
compile: edit the script, start the game again, and the change is in. This is a whole mod, two small
files in a folder of their own in the mods folder:

`mod.json`
```json
{
 "name": "Morning Allowance",
 "settings": [{"id": "amount", "label": "Money each morning", "type": "int", "default": 100, "min": 0, "max": 1000}]
}
```

`mod.lua`
```lua
game.on("day", function(year, season, day)
  game.set_world("money", game.world("money") + game.setting("amount"))
  game.log("the morning's " .. game.setting("amount") .. "G is in your wallet")
end)
```

The setting appears as a slider in the game's own Mods tab. Scripts can:

- **react to events:** a save loading, a new day, a new hour, going to another map, talking to
  someone, or every game tick;
- **read and change the game's data by name:** money, date, weather, affection, story flags and more,
  without looking up any addresses;
- **go deeper:** hook the game's functions to change what they do, call them, and read or write its memory.

Villagers can also be given new lines with conditions of your own (time, season, weather, hearts, what
you're holding...) without writing any Lua. The full reference is in
[`modding/README.md`](modding/README.md#scripts-native-port).

## Mouse support

The original game's menus ignore the Wii Remote's pointer. Here, when you play with keyboard and mouse
(no controller connected), you can point and click:

- **Menus:** the highlight follows the mouse in the rucksack, storages, shops, cooking, choices and the
  save list. Left click takes, right click goes back, and tabs and page arrows can be clicked.
- **A new game:** click the arrows or turn the wheel to choose your character, and click the letters to
  type names.
- **Books and letters:** click a page to turn it.
- **The map:** point to move the cursor, scroll to zoom.
- **Tools:** scroll the wheel in the field to step through your tools.
- **The camera:** the mouse aims, the wheel zooms and a click takes the picture.
- **Villagers and animals:** hold Ctrl and rub them with the mouse, as the second player's heart does
  on the Wii. (With a controller connected, the mouse does this without Ctrl.)

Every key, mouse button and controller button can be changed on the menu's Controls page.

## Rucksack and quick items

Both are off by default: press **F1** (or click a controller's right stick) and look in the **Interface** tab.

- **Item menu in the rucksack:** choosing an item opens a small menu: Hold, Eat or Drink, Move and Throw
  Away. What you hold is in your character's hands when you close the rucksack, without the tool ring.
- **Quick item buttons:** give up to six items a button each, on keys **3** to **8**, or the right trigger
  with the D-pad for the first four. In the rucksack, highlight an item and press the button to give it
  to that item. Then press it while walking around to take the item in hand, and again to put it away.
  An upgraded tool keeps its button. Each save has its own set, kept when you save in the game.

## Character customization

Press **F1** (or click a controller's right stick) while playing and open the **Character** tab:

- **Hair:** 12 ready-made colours, or any colour you mix yourself.
- **Eyes:** 8 ready-made colours, or your own.
- **Skin:** from light to deep, cooler or warmer.
- **Your children's skin:** the game's own, yours, their other parent's, or a mix of the two.
  The Wizard's children can have one gold eye, like his.

Changes show on your character straight away, in all of the game's outfits and in the menu portraits,
and work with HD texture packs too. They belong to the save, so each farmer keeps their own look: save
in the game to keep them.

## Graphics and camera

- **Smooth motion, tested up to 165 pictures a second:** the game itself runs at 30, and the port makes
  the pictures in between: 60, 120 on a 120 or 240 Hz display, and on 144 or 165 Hz (or 75, 90, 100 ...)
  one for every refresh, each drawn for the moment it's shown. A 180 Hz display gets 60 for now: set it to
  144 or 165 Hz for more. The higher rates need a fast PC; busy places drop back to fewer. Menus,
  nameplates and fades are smooth too.
- **Blended smoothing** (Display tab, "Smoothing method"): the port works out most of the in-between
  pictures itself, which is much lighter above 60. It's new and off by default; try it if your
  display runs at 120 or more.
- **A frame rate counter** (Interface tab).
- **The port's own mouse cursor** (Interface tab), in place of the desktop's.
- **Button pictures that match your controls** (Controls tab): the game shows your own keys, or your
  Xbox, PlayStation, Nintendo or Steam Deck buttons, in place of the Wii Remote's.
- **Skip the opening screens** (Game tab): no wrist strap warning or company logos before the title.
- **Widescreen (16:9)**, up to 8x internal resolution, anti-aliasing, and a HUD that can be made smaller.
- **HD texture packs** in Dolphin's format (none is included).
- **A free camera while you play** (Interface tab, experimental, off by default): turn the camera around
  your character outdoors with the right stick, or tap the middle mouse button and move the mouse (the wheel
  zooms; tap again to stop). **Z** and **X** turn it too, and **R** gives the game's camera back. It can also
  follow behind you as you walk. Indoors and in events the game's own camera is used. The game was
  made to be seen from one side, so some scenery has no back.
- **Photo mode** (the game's own camera tool): a viewfinder you can hide, photos saved as PNG files, and
  a free camera of its own for framing pictures: take the camera out from the tool ring, then press
  **F** (**Y** on a controller) and move it with the movement keys or the right stick.

## What's here

- `NWiiRecomp/`: the recompiler and runtime, with this port's changes (BlackLine Interactive's
  history is kept).
- `animal-parade-config.toml`: the port's configuration (translation, hooks, graphics, mods,
  textures). Set `input_game_dir` to your extracted disc.
- `tools/`: translating (`regen.sh`), the Steam Deck build (`build-deck.sh`), profiling and test helpers.
- `tests/`: the regression suite's recorded routes (`regress.sh`, zsh). The saves and reference
  pictures it compares against aren't included (they're game pictures and save data).
- `SWITCHES.md`: every `NWII_*` environment switch.
- `modding/`: apmod (the mod builder), the Mod Manager (`apmod-gui.py`) and example mods; see
  `modding/README.md`.

## Playing a release (Windows)

You need 64-bit Windows and your own copy of the USA disc as a disc image (ISO, WBFS, ...). Everything
else comes in the `.zip`.

1. **Unzip it** into a folder of its own, somewhere you can write to (not Program Files).
2. **Start `Animal Parade Remarched.exe`.** The program isn't signed, so Windows may warn you about it
   the first time.
3. **Pick your disc image** when asked. The game is built from it on your PC, which takes a few minutes.
   Then it starts by itself.

Later starts go straight to the game after a short check. The first ones can take a minute longer,
behind a progress window, especially with an HD texture pack.

- **Controls:** keyboard and mouse, or a controller. F1 opens the menu and F11 switches between
  fullscreen and a window.
- **Mods:** switch them on and off in the menu's Mods tab, where "Open mods folder" shows where they go.
  The separate Mod Manager needs [Python](https://www.python.org) with PySide6
  (`pip install PySide6`); start it from a command prompt in the game's folder with
  `"Animal Parade Remarched.exe" --mods`.
- **RVZ images** can't be read directly: convert them to ISO with Dolphin first.
- **Saves** are in `%APPDATA%\nwii-animal-parade\nand`, outside the game's folder. Copy that folder to
  back them up. A new version unzipped elsewhere finds them there.
- **If something goes wrong,** look in the `logs` folder beside the program, and at
  `%LOCALAPPDATA%\animal-parade-remarched-launcher.log`.

## Playing through RecompLauncher (Windows, Linux, Steam Deck)

The releases carry what [RecompLauncher](https://recomplauncher.com) needs to set the game up from your
disc image, show its main settings and back up its saves. Started from there, everything the game
makes stays inside its own folder, in `recompdata`: saves are in `recompdata/nand`, mods in
`recompdata/mods` and photos in `recompdata/photos`. To carry on a save made outside it, copy your old
`nand` folder there.

## Playing a release (Linux, Steam Deck)

Releases come as an **AppImage** and as a **tarball** (`.tar.xz`) of the same thing. Both bring
everything they need, Python included; only the Mod Manager needs PySide6 from your system.

- **AppImage:** make it executable and start it. The first time, it asks for your disc image (or a
  folder extracted with Dolphin) and builds the game, which takes a few minutes. It keeps everything
  it makes in `~/.local/share/animal-parade-remarched` (the built game, its config, logs and your
  mods folder). Start it with `--mods` for the Mod Manager. A new version rebuilds the game the
  first time it starts. It also updates the mods that come with the port, except ones you've edited. If a start shows nothing, `~/.cache/animal-parade-remarched-launcher.log` says
  what happened.
- **Tarball:** unpack it anywhere, then run `./animal-parade-remarched --setup /path/to/your/disc.iso`
  once and `./animal-parade-remarched` to play (`--mods` for the Mod Manager). Everything stays in
  that folder.

With an HD texture pack of PNGs, a start first compresses the ones not compressed yet, all at once
(a progress window; cancelling leaves the rest to the game, which then does them while it plays,
choppy on a Steam Deck). A pack of DDS files needs none of this.

Saves go to `~/.local/share/nwii-animal-parade/nand` either way.

On a Steam Deck the setup picks the Deck's settings (2x resolution, fullscreen, the lighter way of
making the in-between frames for 60 fps) in place of a desktop PC's; `APR_DECK=1` or `APR_DECK=0`
before the setup chooses either set yourself. The in-game menu changes them as well.

## Setting up from the source (Linux)

The setup does everything from your disc image or extracted copy: it checks it's the right game,
extracts it, builds the recompiler, translates and builds the game, and writes `play.sh`.

```bash
git clone https://github.com/appectedies/animal-parade-remarched
cd animal-parade-remarched
python3 tools/setup.py /path/to/your/disc.iso
./play.sh
```

It builds in one of two ways:

- **With the prebuilt kit** (the runtime and its libraries, no game code: `tools/build-kit.sh` makes
  it) in `kit/` and the Zig compiler in `zig/`: then it needs only Python 3. The game is built for
  glibc 2.31, so it runs on a Steam Deck and any Linux since about 2020. About a minute on a desktop
  PC. (Releases come with both, and with `wit` for reading disc images.)
- **From source** otherwise: it needs CMake 3.20+, a C++20 compiler, git and internet access the
  first time (libraries such as SDL2 are fetched). A few minutes on a desktop PC.

Disc images (.iso, .wbfs, .ciso, .wia, ...) are read with Wiimms ISO Tools (`wit`): releases include
it as `bin/wit`; otherwise install it. Or skip it and extract the disc with Dolphin: right-click the
game in Dolphin's list, choose **Properties**, open the **Filesystem** tab, right-click the disc at the
top and choose **Extract Entire Disc**. Then give the setup that folder in place of the image. (RVZ
images can only be read this way, or converted to ISO with Dolphin first.)

Run it again after updating the port and it redoes only what changed. `python3 tools/setup.py --help`
lists the options.

## Building by hand (Linux)

Needs CMake 3.20+, a C++20 compiler, rsync, Python 3, internet access during the first build
(libraries such as SDL2 are fetched), and a tool to extract your disc, e.g. Wiimms ISO Tools (`wit`).

```bash
git clone https://github.com/appectedies/animal-parade-remarched
cd animal-parade-remarched
```

1. Build the recompiler: `cmake -S NWiiRecomp -B NWiiRecomp/build && cmake --build NWiiRecomp/build -j`
2. Extract your disc so that you have a folder holding `files/` and `sys/`, and set
   `input_game_dir` in `animal-parade-config.toml` to it.
3. Translate the game: `sh tools/regen.sh` (writes `out-nwii/`).
4. Build it: `cmake -S out-nwii -B out-nwii/build -DCMAKE_BUILD_TYPE=Release && cmake --build out-nwii/build -j`
5. Play: `out-nwii/build/AnimalParade /path/to/extracted/disc animal-parade-config.toml`

The port checks that `main.dol` is the exact USA release it was made for. Saves go to
`~/.local/share/nwii-animal-parade/nand`, with automatic backups in `save-backups/`.

**Steam Deck:** `tools/build-deck.sh` builds a Deck-compatible program inside Valve's Steam Runtime
SDK container (needs Docker), after step 3. Copy `out-nwii/build-deck/AnimalParade` to the Deck.

## Mods

The mod builder and the Mod Manager change items, shops, recipes, crops, fishing, mines, furniture,
clothes, house themes, dialogue, events, schedules, models and textures. A few mods come with the port,
all switched off to begin with; worked examples and templates to start from are in `modding/examples/`.

- **Same-sex romance:** court and marry anyone, whoever you play as, and raise a family together: a
  wish at the Goddess Tree, the Harvest Goddess bringing the baby home, and a second child later on, with
  lines of their own for each spouse.
- **Unlimited kinds of barn animals.**
- **Tree of Tranquility heights:** Owen tall and Luna small again, as they were in that game.

Mods live in `modding/mods/`; the config's `[mods]` section points there, and the game rebuilds
changed mods when it starts. Run the Mod Manager with `python3 modding/apmod-gui.py` (needs
PySide6). Mods never contain game files: anything made from the game is made on your machine.

## Credits and licences

- **NWiiRecomp** by Volodymyr Vovchok (BlackLine Interactive). The port is built on it and shared
  under its licence: **non-commercial use only**, keeping the credit and licence notice.
- **Made with AI:** most of this port's own code, its mod tools and the new dialogue in its mods were made
  by [Claude](https://claude.com/claude-code), Anthropic's AI model. The icon was drawn by appectedies.
- The mod tools in `modding/` are MIT-licensed.
- Releases include **Wiimms ISO Tools'** `wit` by Dirk Clemens (Wiimm), unmodified, under the GNU GPL
  v2 or later. It's a separate program the setup runs to read disc images; its source is published
  with each release.
- See `LICENSE.md` for which licence covers what.
