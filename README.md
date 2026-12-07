# Animal Parade Remarched

An unofficial native PC and Steam Deck port (recomp) of *Harvest Moon: Animal Parade* (Wii, USA
release, game ID RBIEE9), built with [NWiiRecomp](https://github.com/BlackLineInteractive/NWiiRecomp).
Version 0.1.0, a first public preview.

The game's code is translated from **your own disc** into C++ and built on your machine, with a
native runtime in place of the Wii hardware. It comes with a mod builder and a Mod Manager for
changing items, shops, recipes, crops, fishing, mines, furniture, clothes, house themes, dialogue,
events, schedules, models and textures.

This is a fan project. It is not affiliated with or endorsed by Marvelous, Natsume, Nintendo or any
other rights holder, and all trademarks belong to their owners.

**No game code or data is included here**, and none may be shared: you need your own copy of the
USA disc. Built copies of the game (the `AnimalParade` program) contain the game's translated code,
so please don't share those either.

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

## Playing a release (Linux, Steam Deck)

Releases come as an **AppImage** and as a **tarball** (`.tar.xz`) of the same thing. Both bring
everything they need, Python included; only the Mod Manager needs PySide6 from your system.
[RecompLauncher](https://recomplauncher.com) can install and set them up for you as well.

- **AppImage:** make it executable and start it. The first time, it asks for your disc image (or a
  folder extracted with Dolphin) and builds the game, which takes a few minutes. It keeps everything
  it makes in `~/.local/share/animal-parade-remarched` (the built game, its config, logs and your
  mods folder). Start it with `--mods` for the Mod Manager. A new version rebuilds the game the
  first time it starts. If a start shows nothing, `~/.cache/animal-parade-remarched-launcher.log` says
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

Support for RecompLauncher is planned.

## Mods

Mods live in `modding/mods/`; the config's `[mods]` section points there, and the game rebuilds
changed mods when it starts. Run the Mod Manager with `python3 modding/apmod-gui.py` (needs
PySide6). Mods never contain game files: anything made from the game is made on your machine.

## Credits and licences

- **NWiiRecomp** by Volodymyr Vovchok (BlackLine Interactive). The port is built on it and shared
  under its licence: **non-commercial use only**, keeping the credit and licence notice.
- The mod tools in `modding/` are MIT-licensed.
- Releases include **Wiimms ISO Tools'** `wit` by Dirk Clemens (Wiimm), unmodified, under the GNU GPL
  v2 or later. It's a separate program the setup runs to read disc images; its source is published
  with each release.
- See `LICENSE.md` for which licence covers what.
