# Animal Parade Modding (RBIEE9)

Tools for modding Harvest Moon: Animal Parade's data files, plus notes on the formats.
Mods are small JSON patches; `apmod.py build` merges them over your own disc's files and
writes a Riivolution patch that Dolphin loads. Nothing from the game is stored here: you
supply your own extracted disc.

Needs Python 3.8+ and nothing else.

## Commands

Run these from this folder. The first argument is the extracted disc's `files/` folder.

```bash
python3 apmod.py build  "../Animal Parade Files/DATA/files" mods       # apply mods/*/mod.json, write to Dolphin
python3 apmod.py dump   "../Animal Parade Files/DATA/files" reference  # readable JSON of all items and shops
python3 apmod.py verify "../Animal Parade Files/DATA/files"            # every supported file must rebuild byte-for-byte
```

**Run `build` again after every change to a `mod.json`.** Dolphin only sees what the last build wrote.

`build` writes into `~/.local/share/dolphin-emu/Load/Riivolution/` (change it with `--dolphin`).
In Dolphin: right-click the game → **Start with Riivolution Patches** → enable the option → Start.

## Mod manager (GUI)

```bash
python3 apmod-gui.py
```

A window for the everyday parts of modding (needs PySide6: `pip install PySide6`, or the
distribution's `python-pyside6`). It finds the game files, mods folder and builder from the port's
config.toml (and the folder chosen in the game's Mods tab); **Settings** changes them.

- **Mod list:** switch mods on and off and set their priority, as the game's Mods tab does (only
  those two values change in the mod.json). Things two enabled mods both change are listed below it.
  **New mod** makes a folder with a mod.json.
- **Overview:** the mod's name and description, and what it changes.
- **Items:** every item, filtered by name, category or the free slots (484 unused slots for new
  items). Change the name, description (with the game's 79-character limit), shipping price,
  stamina, category and earnings row, and each villager's gift value, with the reaction it gives
  (love, like, neutral, dislike, hate). Villager names come from your game's people table. "Make a copy
  of another item" turns a slot into a copy (`copy_from`: model, icon and gift values included).
  **"Change look…"** gives the item its own look, in Dolphin and in the port: pick the item it's shaped
  like, export the marked texture, paint over it and use your PNG (one of another size is resized to what
  the game takes, if you agree). Only this item changes; the one it was copied from stays as it is.
  "Show advanced fields" shows the crop link, model reference and the undecoded fields. Saving
  writes `"items"`, only what differs from the game (or from the copied item), and `"item_models"`.
- **Shops:** pick a shop and change prices, seasons, names and descriptions, remove entries, or add
  items (starting from the selected entry's unlock). "Unlocks at" says when each thing starts to be
  sold - from the start, or at a level of the shop - and the menu in the details says what that level
  needs and changes it. A new entry
  starts with the price the game would ask (from its shipping price, or its dish's for a recipe). Click a column's title to sort (Unlocks at puts yours next to the game's of the
  same level; Tab is the shop's own order), or pick one level beside the filter. Changed entries are highlighted. "Same changes
  for the phone order" writes them to the phone-order copies of the shop too, at twice the price (the
  game's phone files hold doubled prices). Saving writes the
  `"shops"` rules (edit / remove / add by id and tab), only what differs from the game. The numbers
  are items in some shops and furniture, clothes, recipes, land, buildings, animals or books in others;
  each entry says which, and "Add" offers what the chosen tab sells.
- **Recipes:** every recipe and the free slots for new ones; change the dish, utensil, ingredients
  (an ingredient group such as "any fish", or a list of items) and the minimum count. Saving writes
  `"recipes"`, only the fields that differ.
  Beside each recipe is its **recipe-book page** (found by recipe number, through the game's
  table of which dish teaches which recipe): title, subtitle, utensil and ingredient lines. Editing a
  game page makes the mod replace it; a recipe without a page gets "Add a page", filled in from the
  dish and ingredients (ingredient groups take the names the game's pages use, like "Fish"). Other
  quality tiers can be set to teach the same recipe (the page's own dish always does). Saving writes `"recipe_pages"` and
  `"recipe_dishes"`. To sell the recipe, add its number on a shop's Recipes tab.
- **Crops:** every crop row: type, season, regrowing, the four harvest items, days per growth
  stage (one row for every growth speed, or five) and field models per stage. "Make a new crop
  from…" fills a free row (19, 55-73) from an existing crop, with its seed set to item 70 + row.
  Saving checks the rows the way `build` does, then writes `"crops"`. Each row shows which seed mixes
  grow it and how likely. **Seed mixes…** sets which crops each mix grows and how likely each is,
  and makes new mixes (a Winter Seed Mix in a free seed slot); saving writes `"seed_mixes"`
  (native port only).
- **Foraging:** the 10 forage tables (up to 6 items per season, with the chance each works out to)
  and the 30 forage spots (table, min, max). Saving writes `"forage_tables"` and `"forage_spots"`.
- **Fishing:** three pages. *Areas*: each fishing area's 8 slots, with each fish's chance, the
  area's bite chance (its total weight) and which maps' boxes use it; 48-63 are free for new areas.
  *Fish*: item, weight, class, size, the fight numbers and when it bites (weather, time of day,
  season); "Copy from this fish" turns a free slot (52-63) into a new fish. *Where (boxes)*: every
  box by map, with its area, centre, size and turn editable, and new boxes on any outdoor or mine
  map. Saving checks it the way `build` does, then writes `"fishing"`, only what differs.
- **Mines:** pick a mine, then one or several floors (Shift/Ctrl) and change floor size, darkness,
  objects, pickups, the mole, pitfall/jet distances, what ore and crystal rocks drop (with a check
  that weights add up to 100) and which traps they hold. A change applies to every selected floor;
  saving writes `"mines"`, joining neighbouring floors with the same changes into ranges like `"2-9"`.
- **Appraisal:** what the jeweler turns each Wonderful into and what each ore becomes: up to 4
  results with chances that must add up to 100%, any item (new gems and metals too). "Add something
  to appraise" makes a new item appraisable (a new Wonderful or ore type); "Found in" lists the mine
  floors whose rocks give it. Saving writes `"identify"`, only what differs from the game.
- **Furniture:** all 192 pieces, filtered by name, kind or the 17 spare slots (175-191). Change the
  name, description, size on the room's grid, kind (what it does), which of its kind, how much it
  holds, and its model and style ("Show advanced fields" shows placement, flags and the undecoded
  fields). "Make a copy of another piece" starts new furniture in a spare slot. *This mod's furniture
  models* makes a game model with new textures: pick the model it starts from, see each texture
  (= style) with a preview, "Export the game's texture" to paint over (that PNG is art from your
  copy of the game: don't share it, ship a `make_*.py` script instead), "Use a PNG" (copied into the
  mod's folder), and optionally a `.glb` for a new shape. Sell new pieces with the Shops tab (013).
  Saving writes `"furniture"` (only what differs from the game or the copied piece) and
  `"furniture_models"`.
- **House themes:** the 24 restylable parts (Casual, Luxury, Country and Cute at House Lv. 2-4,
  outside and inside), each with its textures, sizes and previews. "Theme's own" marks the textures
  whose pictures differ between the themes (roof, walls, floors); the rest are shared. "Export the
  game's texture" / "Export all" to paint over, "Use a PNG" (copied into the mod's folder), "Back to
  the game's", and optionally a `.glb` shape. Saving writes `"house_themes"`. The furniture models
  dialog uses the same texture panel.
- **Clothes:** all 470 records, filtered by name, kind (player outfits, children's outfits, accessories,
  jewellery) or who wears them, with each one's model or textures. Change the name, description, value
  and wardrobe tab (advanced: kind, who, outfit/accessory number, part, item). The *Look* panel recolours a
  record: a player outfit's `T_Body` is changed in both model sets together; for an accessory only the
  record's own style (texture) is changed, and the panel names which records the model's other textures
  belong to. Children's outfits are shown but can't be recoloured yet. Saving writes `"clothes"` and the
  recolours as `"textures"` entries on the model files (the port reads those straight from the mods folder).
  **"New accessory from this one…"** makes a new accessory from the selected one: tick the wearers (male,
  female, boy, girl: the records sharing its name), give it a name, description and value, and optionally
  sell it at the clothing shop where the original is sold. Each wearer gets a copy of the model
  (`accessory_models`), a new accessory number (`accessories`) and a new record (`clothes`); recolour the
  copy in the Look panel (the game's own model stays as it is). "Remove this added record" takes one out
  again, with its accessory, model and shop entries when nothing else uses them. Added clothes need the
  native port to be remembered (see *New clothes*).
- **Dialogue:** every villager's everyday talk (`.tak`, listed by villager) and the event dialogue
  (`.mpc`: main story, events, romance events), read from your game. Pick a line to see the game's
  text (and the male-player version when it differs), write your own with an "Insert code" menu
  (wait for a button, new page, item name, colour, and every name: yours, your spouse's, your
  children's, your ranch's, your pet's...), and see it split into pages as
  the message window shows them. It warns about lines wider or pages taller than the game's own.
  Event files can be grouped by event or by speaker, with a Speaker column; names show as [you],
  [spouse], [child 1]... in the list and the preview. Talk lines also have an **Expression** choice: the speaker's emote presets, each described (face,
  motion, effect, sound), with the speaker's own face for the chosen preset beside it (drawn from
  your copy of the game: their model's expression cells), saved as `"talk_expressions"`. Talk files are grouped by **when the game
  says each line** (greetings, gifts, festivals, story progress, hearts, walks, weather...), in the
  order it checks them, with a When column and each line's "how often" rule, which you can change
  (`"talk_how_often"`; see "When villagers say each line").
  "Only the English game" keeps other languages' lines (`{"eng": ...}`); talk lines also have their
  chance (`"talk_chances"`). "Add a new message" (event files) makes a named message for your own
  event scripts, numbered by `build`. Saving writes `"messages"`.
- **Cutscenes:** make a villager scene without writing a script. Pick the villager, how it starts
  (talking to them anywhere, or stepping out of your house with them waiting at the door), the hours,
  the hearts needed, a season, "only after another cutscene" (and which answer was picked there) and
  "only once". Then add steps: their lines and narration (with the page preview), motions, faces and
  effects by name, turning to face each other, waits, gifts handed over the game's way, affection
  changes, and choices with 2-3 answers that each have their own steps. Each cutscene is kept as
  `cutscenes/<name>.json` in the mod; saving writes `cutscenes/<name>.opal` and the mod.json's named
  event, flags (`<name>_done`, `<name>_answer`) and messages (`apmod/cutscene.py`), checked like the
  build checks scripts. Hand-written events in the same mod are left alone.
- **Schedules:** where each villager goes, hour by hour. Villagers are listed with their schedule
  files (the one from the start, and the ones the game switches to after story flags, such as
  Hamilton's SchA0141); files no villager uses that way are under "Other schedule files". Pick a day
  type (normal, rain, day off, each festival) and edit its steps: the hour, the map (by name), the spot
  (the map's path points plus every spot the game's own schedules use there; another name can be
  typed) and the action numbers. "Copy from…" takes another day type's steps; "Back to the game's day"
  undoes a day. The build's rules are checked as you edit: a step that can't be reached is shown red,
  with a note naming a building to step into first. Saving writes `"schedules"` (keyed by villager
  number for their first file, by file name for the others), only for days that differ from the game.
- **Textures:** every texture in your game, by folder (readable names), with thumbnails. The first
  visit reads them from your disc and keeps small thumbnails in `~/.cache/nwii-animal-parade/` (about
  15 seconds, once). For a mod with a `"texture_pack"`, it shows which textures the pack replaces
  (readable or Dolphin `tex1_` names, matched as the game matches them), with the game's picture next
  to the pack's. "Replace with a PNG…" (or dropping a PNG on the right side) puts a file in the pack
  under the texture's readable name; "Remove replacement" moves the pack's file to the trash. "Export
  this folder's originals…" saves a folder's textures as PNGs to edit, and "Import edited PNGs…" copies
  them back into the pack. A mod without a pack gets "Give this mod a texture pack folder" (a
  `textures` folder in the mod). Pack files need no build.
- **Build mods** runs `apmod.py build` and shows its output; **Play** starts the port.

Every other section of a mod.json is kept as it is, but saving from an editor rewrites the file's
layout (one-space indent, short lists on one line). The editors show the English text.

## Playing mods in the native port

The port loads the same Riivolution patch `build` writes, set in
`animal-parade-config.toml` (at the top of this repository):

```toml
code_patches = "~/.local/share/dolphin-emu/Load/Riivolution/riivolution/apmod.xml"   # top of the file

[mods]
riivolution = "~/.local/share/dolphin-emu/Load/Riivolution/riivolution/apmod.xml"
builder = "/path/to/animal-parade-mods/apmod.py"
folder = "/path/to/animal-parade-mods/mods"
```

- **Another mods folder:** the start screen's (or in-game menu's) Mods tab shows the mods folder;
  "Choose mods folder..." picks another one (kept in settings.toml as `[mods] folder`, in place of
  config.toml's; "Use the default" goes back), "Open mods folder" shows it in the file manager. The
  patch is rebuilt for the new folder when the game next starts (the folder it was built from is
  kept beside it, `<patch>.xml.folder`).
- **No build step:** with `builder` and `folder` set, the game runs `apmod.py build` itself when
  any file in `mods/` is newer than the patch. Edit a `mod.json`, start the game, and the change is
  in. If the build fails, the game says so and starts with the mods as last built.
- **Files and data changes** (items, shops, crops, models, textures, events, schedules, and memory
  patches outside the game's code, such as the event and romance tables) take effect at once.
- **Code changes** (a mod's `"code"` list and the automatic seed-slot patches) are translated into
  the game itself, so a change to them means translating again and rebuilding (~15 minutes):
  `./NWiiRecomp/build/nWiiRecomp/nwiirecomp animal-parade-config.toml`, then
  `cmake --build out-nwii/build -j16`. The game compares and shows a warning at startup when the
  mods' code changes differ from the build's; the other changes still apply. **The release does
  this itself:** before the game starts, its launcher has the mods built and checked, and when their
  code changes differ from the build's it translates and builds the game again with them (a few
  minutes, behind a progress window).
- `NWII_MODS=0` starts without mods for one run (`NWII_MODS=<xml>` uses another patch, without
  building). Any Riivolution patch for RBIE with `<file>` and `<memory>` elements works.
- **Texture packs** (HD textures in Dolphin's custom-texture format, `tex1_...png`/`.dds`, subfolders
  included, or under readable names: see below) are mods: `"texture_pack": "<folder>"` in a mod's mod.json, or a list of places to look
  - the first that exists is used (relative to the mod's folder, `~` = home). `mods/hd-textures` is
  the HD pack: `["textures", "../../textures/RBIEE9", "~/.local/share/dolphin-emu/Load/Textures/RBIEE9"]`
  (a copy in the mod, the Steam Deck folder's compressed copy, Dolphin's folder). On and off in the
  start screen's Mods tab (its "Open mods folder" button shows the folder in the file manager); enabled packs load in mod order (later ones win) after any in
  config.toml's `[textures] packs`, and a mod's single `"textures"` win over all packs. The pack's
  files are read by the game directly: changing them needs no build. No textures ship with a mod.
- **Loose model and texture files:** the port reads `"models"`, `"textures"`, `"model_names"`,
  `"model_scale"` and `"crop_models"` straight from the mods folder when it starts (about 0.2 s for all current mods),
  in place of the copies `build` makes. Editing a `.glb` or `.png` therefore needs no build at all.
  Meshes import exactly as `build` imports them (checked byte for byte), but textures are not
  converted to the game's formats: each one is drawn from its PNG at full size and quality, with no
  power-of-two limit and with soft transparency. The same goes for `"item_models"` (built into
  the spare file `build` picks; `build` still writes item.dat) and for 2D pictures, `"images"` and
  `"archive_images"`: their files aren't rebuilt at all - the port draws the PNG wherever the
  original picture is drawn, in every language's copy, at the PNG's own size.
- **Saves:** in `~/.local/share/nwii-animal-parade/nand` (the files under `title/.../data/save`).
  Each time the game saves, the save it replaces is first copied to `nand/save-backups/` as
  `s000N.sv.<date-time>`; the newest 10 per slot are kept. To go back, copy one over the save file
  under its plain name (`s0000.sv` = slot 1). A save that can't be written in full (disk full) never
  replaces the old one: the port shows an error box and the previous save stays.
- **Game check:** the port only starts with the exact `main.dol` it was translated from (the USA
  disc, RBIEE9); another revision or a modified copy is refused with a message. `NWII_ANYDOL=1`
  skips the check.
- **HD texture packs:** Dolphin custom texture packs work unchanged. `[textures] packs` in the
  config lists their folders (now `~/.local/share/dolphin-emu/Load/Textures/RBIEE9`), and
  `NWII_TEXPACK=0` turns them off for one run. A mod's own textures win over the pack's. Packs
  may hold PNG or DDS files (BC1/DXT1, BC2/DXT3, BC3/DXT5 or BC7, with or without mipmaps).
- **Readable texture names:** a pack file may be named after where the texture is stored in the
  game's files instead of by Dolphin's hash, e.g. `cg/3d/fld/fld_p/FLD011/T_flower_A.png` in place
  of `tex1_256x256_bfd2ea753af39eee_14.png` (same pack folders, any case; both kinds can be mixed).
  Model textures use the model's own texture names, layout pictures their archive path
  (`cg/2d/lyt/menu_HOME_009/arc/timg/HOME_009_w_rc`), and unnamed ones a number. A file replaces
  that image everywhere the game uses it, as a hash name does; when two files name the same image,
  the first in the pack wins. The port names the game's textures from your game files at startup
  when a pack needs it (under a second, then kept in the texture cache); names that match nothing are
  listed in the log (`NWII_HIRESLOG=1` lists all). Font glyph sheets are named by sheet number
  (`system/font/font00/0`; the archived fonts' sheets are decompressed to find them).
  - `python3 apmod.py pack-export GAME_FILES OUT_DIR [--only cg/3d/bld]` saves every game texture
    as a PNG under its readable name (one per distinct image) plus `texture-names.txt`: each name,
    its Dolphin name and the other places the same image is stored. A starting point for a pack,
    made from your own copy of the game.
  - `python3 apmod.py pack-rename GAME_FILES PACK OUT_DIR` copies a Dolphin pack with its files
    renamed to readable names (files without one, such as fonts, keep theirs). On a full HD pack:
    6182 of 6184 renamed (the other two match no game file); the copy replaces exactly the same textures as the original.
  - `python3 apmod.py pack-wrap GAME_FILES OUT.txt [--seen FILE]` lists how the game wraps each
    texture, i.e. which padding to upscale it with: replicate (stretched or clamped), wrap (tiled),
    mirror, or "any" when the edges are fully see-through. Sources, best first: what the port
    recorded while playing (run it with `NWII_TEXWRAP=<file>`; that file is `--seen`, and keeps
    growing over several sessions), the menu layouts' materials, 3D models (always tiled: every one
    the port has recorded), the effects' emitters (`apmod/breff.py`: matches every effect texture
    the port has recorded), and otherwise the image's own header (a guess, used for the other 2D
    folders and the TV pictures).
  - They run a little faster with the `xxhash` Python module, but don't need it. The naming rules are in
    `apmod/texnames.py` and the port's `texture_names.cpp`, which give identical lists (21742 names).
- **Texture cache:** the first time a PNG texture (from a pack or a mod) is used, a compressed BC7
  copy is made in the background and kept in `~/.cache/nwii-animal-parade/textures` (`[textures]
  cache`). After that it loads from the copy, using a quarter of the video memory (town route:
  837 MB -> 209 MB). To compress a whole pack at once (under 2 minutes for this one on a fast
  PC, and roughly as large on disk as the PNGs), run the game once with `NWII_TEXCACHE_BUILD=1`;
  it exits when done. The encoder is bc7e, which keeps transparent edges (leaves, hair, grass)
  close to the PNGs. It needs the ISPC compiler when building the game (`pacman -S ispc`).
  Without it the build falls back to bc7enc, which gives rougher edges, and warns. The copies are named by texture and content, so the cache folder can be
  copied to another machine with the same pack, such as a Steam Deck.

## Playing the native port: graphics and the camera

(The Steam Deck package's `README.txt` describes all controls, the mouse in menus included.)

- **Anti-aliasing** (start screen or in-game menu > Display > Anti-aliasing: Off / 2x / 4x / 8x; takes
  effect after a restart; `NWII_MSAA=<n>` for one run). The game is drawn into a multisampled buffer,
  which smooths the edges of shapes, and cut-out textures (grass, fences, hair) drawn without blending
  get soft edges in place of the hard 1-bit cut (alpha to coverage; `NWII_NOA2C=1` keeps the hard cut).
  The game's blended foliage pass keeps its own edges. Off by default. Measured on the PC (town,
  1920x1440 internal, RTX 5090): 2x and 4x add about 0.5 ms of renderer time a frame, 8x about 3 ms;
  the graphics chip's own cost isn't in that figure. On a weak graphics chip (an Intel UHD 770, slower
  than the Steam Deck's, at 2x internal resolution, town): off 11.7 ms of GPU time a picture, 2x 13.7,
  4x ~18, 8x ~35 - 2x keeps 60 pictures a second there, 4x drops to ~40. On a Steam Deck start with 2x.
- **The camera tool** (take it out from the tool ring):
  - The mouse aims (the pointer is held while it is out), the wheel zooms, a click takes the picture.
  - **Viewfinder:** V, the middle mouse button or a click of the left stick hides or shows it.
  - **Free camera:** F (a controller: Y). Movement keys / right stick move it, the arrow keys up and
    down / D-pad raise and lower it; it stays within about 15 steps and returns when the camera is
    put away. Works indoors and out.
  - **Timer** (the camera's - button): the mouse still turns the view while you walk into the
    picture, and standing still turns you to face the camera.
  - **Pictures** go to the in-game album and, as PNG files of the whole view without the viewfinder,
    to `~/Pictures/Animal Parade` (Interface page: another folder, or off).
  - **Twice the resolution while the camera is out** (same page; off by default on the Steam Deck):
    sharper view and PNGs.
  - While the camera is out, scenery is kept up to the picture's edges (the game's culling was made
    for its fixed 4:3 camera).
- **Developer switches:** `SWITCHES.md` (at the top of this repository) lists every `NWII_*` environment switch
  (generated by `tools/switches.py`).
- **Tests:** `tests/regress.sh` runs 11 recorded routes offscreen (about 12 minutes) and
  compares their pictures with kept ones; `AP_BIN=out-nwii/build-asan/AnimalParade SLOW=3` runs
  them under the memory checker (see its header). `tools/bench.sh` measures the town route,
  `tools/pgo-train.sh` renews the optimised builds' profile.

## Scripts (native port)

A mod can carry a Lua 5.4 script (`"script": "x.lua"` in mod.json, or a `mod.lua` in its folder).
The port loads it when the game starts: no build, no translation of the game, and editing it applies
at the next start. Dolphin can't run scripts, so a mod that needs the same change in Dolphin also
writes it as code patches whose comment starts with `[dolphin]` (the port skips those). Each mod's
script has its own Lua state with a global `game`:

| | |
|---|---|
| `game.hook(addr, fn [, callers])` | run `fn(ctx)` when the game function at `addr` is entered. Return a number to skip the function and return that (r3), `true` to skip it without a value, nothing to let it run. `callers`: a list of return addresses - the hook only runs for calls from those (checked without entering Lua; use it for functions the game calls often) |
| `ctx.r[n]`, `ctx.f[n]` | registers r0-r31 (unsigned 32-bit) and f0-f31, readable and writable inside a hook |
| `ctx.lr`, `ctx.ctr`, `ctx.addr` | link register (= where the call returns: identifies the caller), count register, the hooked function |
| `game.read8/16/32(a)`, `game.readf32(a)`, `game.read_string(a [, max])` | read the game's memory |
| `game.write8/16/32(a, v)`, `game.writef32(a, v)` | write it |
| `game.s8/s16/s32(v)` | a value read as signed |
| `game.log(...)` | a line in the game's log, tagged with the mod's name |
| `game.mod_name`, `game.mod_dir` | the mod's name and folder; `require` finds `.lua` files in the folder |

A script runs once at startup (after the game's code and data patches are in memory, before the
game starts); its hooks then run on the game thread whenever the game reaches them. Hooks can't call
game functions (a thread switch inside one would break the port's call stack); they read and change
state and decide a function's result. Example (simplified from `mods/same-sex-romance/romance.lua`):

```lua
local PLAYER_GENDER = 0x801071A8   -- returns the player's gender: 0 or 1
local function side(v)              -- villagers 1-8 one side, 9-16 the other
  if v >= 1 and v <= 8 then return 0 end
  if v >= 9 and v <= 16 then return 1 end
end
-- only when the romantic-talk check asks (it returns to 0x801DA5F4; the villager is in r31)
game.hook(PLAYER_GENDER, function(ctx) return side(ctx.r[31]) end, {0x801DA5F4})
```

### The game's data and events

Scripts can also read and change the game's own data, where the save keeps it, and react to what
happens, without knowing any addresses. Values written are clamped to the game's own limits.

| | |
|---|---|
| `game.world(n)`, `game.set_world(n, v)` | world variables, by number or name: `year`, `season`, `day`, `hour`, `minute`, `weekday`, `weather`, `weather_type`, `wind`, `money`, `look`, `outfit`, `gender`, `map_category`, `map`, `engaged`, `partner` (the full list is `game.WORLD`) |
| `game.chara(c, n)`, `game.set_chara(c, n, v)` | character `c`'s variable `n`. Characters are numbered as their talk files (`NPC_01Rina.tak` = 1); 1-16 are the marriage candidates |
| `game.affection(c)`, `game.add_affection(c, v)` | character variable 1: 100 per heart |
| `game.flag(n)`, `game.set_flag(n, v)` | story flags 0-4735, as event scripts use them; 319-1215 are unused by the game, free for mods |
| `game.in_game()` | true while a save is in play (not on the title screen or while a map loads) |
| `game.on(event, fn)` | call `fn` when the event happens (below) |
| `game.call(addr, ...)` | run one of the game's functions (up to 8 arguments, in r3-r10) and return its r3. Only inside event handlers, between the game's frames; every register is put back afterwards. Functions that wait for the disc drive never return there: use `game.read_disc_file` for the reading |
| `game.read_disc_file(file [, a])` | a disc file's size (`file` is its path, such as `"/param/chara/ptnrCallBlood.db"`, or its number in the disc's file table); with `a`, also copies it into the game's memory at `a`. Mods' replacement files are what's read |

Events run on the game thread, once per game tick at most, and only while a save is in play:

| event | `fn` gets | when |
|---|---|---|
| `"load"` | | the first tick of a save: set things up here, not at startup (the save isn't loaded then) |
| `"tick"` | | every tick, 30 a second |
| `"day"` | year, season, day | the date changed (a new morning, or a save loaded on another day) |
| `"hour"` | hour | |
| `"map"` | category, map, old category, old map | the player went to another map (category 0 = outdoors, 1 = indoors; the numbers are listed in `apmod/evt_db.py`) |
| `"talk"` | who, held item | the player started talking to someone (character number; item ID or -1) |

```lua
-- a small allowance every morning, and a hint the first time the player talks to villager 3
game.on("day", function(year, season, day)
  game.set_world("money", game.world("money") + 100)
end)
game.on("talk", function(who, item)
  if who == 3 and game.flag(400) == 0 then
    game.set_flag(400, 1)
    game.add_affection(3, 50)   -- half a heart
  end
end)
```

`NWII_HOOKLOG=1` logs how often each hooked function ran and how often a hook took it over.

## Writing a mod

Make `mods/<your-mod>/mod.json`. List only what you change; several mods can touch the same
item or shop. `"priority"` (default 0) sets the order: higher numbers apply later and win.
`"enabled": false` skips a mod.

Worked examples and templates are in `examples/`, outside the mods folder so they don't fill the mod
list. To try one, or to start from one, copy its folder into your mods folder.

```json
{
 "name": "Cheap Turnips",
 "items": {
  "76":   {"ship_price": 5},
  "1490": {"copy_from": 825, "name": "Peach Pie", "description": "A sweet pie full of peaches."}
 },
 "shops": {
  "4":  {"edit":   [{"match": {"id": 76, "tab": 0}, "set": {"price": 1}}],
         "remove": [{"match": {"id": 71, "tab": 0}}],
         "add":    [{"copy_from": {"id": 825, "tab": 0}, "id": 1490, "name": "Peach Pie",
                     "description": "...", "price": 1600, "seasons": ["spring", "fall"]}]},
  "47": {"edit":   [{"match": {"id": 76, "tab": 0}, "set": {"price": 1}}]}
 }
}
```

Item and shop IDs come from `reference/items.json` and `reference/shops/`. Recipe and ingredient-group
numbers come from `reference/recipes.txt`.

Recipes (`menu/cook.dat`) are edited by recipe index. There are 57 unused slots: 265–281, 297–316 and 346–365.
Each ingredient is either an existing group number (`0` = any egg, `45` = any fish, `324` = Pie Crust)
or a list of item IDs, which becomes a new group. `recipe_groups` adds items to an existing group,
e.g. a new fish into "any fish" so it works in every fish recipe:

```json
 "recipes": {
  "265": {"dish": 1490, "utensil": "oven", "min_ingredients": 3, "quality_value": 0,
          "ingredients": [324, 0, 42]}
 },
 "recipe_groups": {"45": {"add": [1491]}}
```

Crops (`param/crop/crp.dat`, shared by every language) are edited by crop row; `reference/crops.txt`
lists them. A seed item's `link` field is its crop row (Turnip Seeds → 6).

```json
 "crops": {
  "6": {"season": "summer", "regrows": true, "harvest": [387, 387, 387, 387],
        "stage_days": [0, 1, 1, 1, 1, 1]}
 }
```

`season` is `spring`/`summer`/`fall`/`winter`; `harvest` is the Decent/Good/Perfect/Shining items;
`stage_days` is days per growth stage (first number always 0). A crop has 5 rows of these, one per growth
speed, and their totals are the "Days: 5-7" range shown in the Crop List. Give one row to use it for all
five, or all five rows. Changing a crop doesn't update its Crop List page or seed description, so change
those texts too.

`models` sets a crop's field model for each growth stage: 6 entries, the first being the planted seed
(model 0), then the plant's stages (flowers and grass use 3, then -1). `model_groups` (6 entries) is
the archive group of each, 0 for crops. The numbers refer to the crop model archives
`cg/3d/crp/<season>.cmp`; `reference/crops.txt` lists each crop's models (turnip 0 37 38 39 40 41,
strawberry 0 102...106). Confirmed in-game: turnips given `"models": [0, 102, 103, 104, 105, 106]`
grow as strawberry plants. A crop must use models from the
archive of the season it grows in.

**New field models:** `crop_models` adds models to those archives (or edits existing ones), keyed by
model number; the game uses group-0 numbers up to 201, so new ones can start at 300:

```json
"crop_models": {
  "300": {"archive": "spring", "copy_from": 37, "model": "radish_1.glb",
          "textures": {"T_CRP037_KABU": "radish.png"}}
}
```

`copy_from` copies an existing crop model into `archive` under the new number; `model` (a glTF edited
from `export-model`'s output) and `textures` are applied like the model-file sections of the same
names, using the original's mesh, material and texture names. Afterwards the copy's names take its
number (`T_CRP037_KABU` → `T_CRP300_KABU`). Without `copy_from` the existing model of that number is
edited in place. Point a crop at the new models with `"models": [0, 300, 301, ...]`. The archives
rebuild byte-identical when nothing changes. `examples/example-radish` makes its PNG and GLB files with
`make_radish.py GAME_FILES` from your own copy of the game, so the mod itself contains no game assets.

**New crops:** use crop row 19 or rows **55–73**. A seed must be item 70 + its crop row (every vanilla
seed follows this); items 89 and 125–143 are placeholder seeds waiting for those rows. The game decides
which held items are seeds by hardcoded item ranges (main.dol 0x8015734C: 70–123 except 89), so when a
mod uses item 89 or 124–143 the build adds small code patches (Riivolution `<memory>` patches, checked
against the original instructions) that make them seeds too. Row 54 is not free: it's the withered
crop a plant turns into when its season ends (pulled out, not harvested; the game checks for row 54 by
number), and rows without seeds can still have models (124–135 are rocks, stumps and ore veins).
Copy an existing crop row with `copy_from` so its model groups and flag come along. `examples/example-radish` (confirmed in-game)
adds Radish in row 55: seed item 125 copied from Turnip Seeds and sold at Marimba's, the crop row
copied from turnip, and four new harvest items in unused slots.

Foraging (`param/etc/find_item.pBin`) has 10 forage tables and 30 forage spots; `reference/forage.json`
lists them. Each table has up to 6 items per season, and listing an item twice makes it twice as likely.
Each spot uses one table, plus two numbers (`min`/`max`) that look like how many items it gives.

```json
 "forage_tables": {"8": {"spring": [557, 557, 556, 556, 556, 556]}},
 "forage_spots": {"0": {"table": 8}}
```

Fishing (decoded from the game's code; the `fishing` mod section below): `reference/fishing.txt` lists
every fish and every fishing area with each fish's share, `reference/fishing.json` the same as data
(with every box), and `apmod/fishing_dat.py` has the details.

- **The fish** (`param/fishing/fish_param.dat`): 64 slots, 52 used (the game's fish plus the junk),
  **12 empty**. Each slot has the item caught, a weight, a size range (x0.1: Swordfish 80-150), two
  fight numbers, and when it bites: any of 8 weathers, 4 times of day (morning 5-7, day 8-14, evening
  15-18, night 19-4 o'clock) and 4 seasons. The fish in your hands is the item's own model.
- **Fishing areas** (`param/fishing/fish_table.dat`): 64 rows of 8 slots, 48 used, **16 empty**
  (all Empty Can). Each slot names a fish; a fish in two slots is twice as likely.
- **Where each area is**: boxes in the maps' info files (`param/field/info/fld_info{4N}.pBin`, and
  `param/dungeon/info/drm_info*.pBin` for the mines' water), 170 in all, each naming its row. The
  game looks down from the float and the highest box it is in wins: the farm pond is two big boxes
  of row 8 with smaller ones of rows 5, 6 and 7 along its banks, which is why its sides catch
  different fish.
- **Bites**: every 5 seconds with the line in, the game adds up the weights of the area's fish that
  may bite now (weather, time, season) and rolls 0-100; a fish bites when the roll is at most that
  total, then one is picked by weight. So weights set both the mix and how often anything bites.
  After 23 seconds without a bite the line comes back empty.

```json
 "fishing": {
  "fish":  {"0": {"weight": 8},
            "52": {"copy_from": 26, "item": 1490, "size": [300, 900], "when": {"season": ["summer", "fall"]}}},
  "areas": {"8": [0, 0, 0, 0, 52, 52, 13, 13]},
  "boxes": {"FLD000fpl003": {"row": 48}},
  "new_boxes": [{"map": 2, "row": 48, "centre": [1, 2, 3], "size": [4, 1, 4], "yaw": 0}]
 }
```

- `fish`: change a fish by number (`item`, `weight`, `class`, `size`, `fight_a`, `fight_b`, `f_c`,
  `when`), or make a new one in an unused slot (52-63), usually with `copy_from`. `when` lists
  `weather` (clear, sunny, cloudy, rain, thunderstorm, typhoon, snow, heavy_snow), `time` (morning,
  day, evening, night) and `season`; only the kinds you give change.
- `areas`: an area's slots as fish numbers (1-8; a shorter list leaves the rest empty, so they never
  bite). Rows 48-63 are free for new areas. Remember the total weight is also the bite chance.
- `boxes`: change a box by name (`row`, `centre`, `size`, `yaw` in radians); `new_boxes` adds one to
  an outdoor map (`"map"`, the numbers in `reference/fishing.txt`) or a mine map (`"mine"`), even one
  with no fishing yet. `size` is the box's whole width (confirmed in-game).

A handy way to find an area: make every area catch only the fish numbered like it (area 19 catches
fish 19, the Saury), in any weather, time and season, then fish where you want to know.
Confirmed in-game (2026-12-01): that way the pond on Area 3 (PC-Mtn) caught Saury in its middle (area
19, the box `FLD052fpl000`), so the areas, the boxes' rows and fish edits (weight, "when") all work.
Boxes were tested on that pond: its big box re-pointed to area 48 (Swordfish), the bank boxes sunk out
of the way, and a new 10-wide box at the centre for area 49 (Sardine) - Sardine only in the middle
means `size` is the whole width, almost everywhere means half. Confirmed in-game
(2026-12-01): Swordfish at the edges and Sardine around the middle, so editing and adding boxes work
and `size` is the whole width.

Furniture (`param_la/<lang>/<gender>/prop/prp.dat`, the copy the game reads; `apmod/prp_dat.py`):
192 slots, 0-174 the game's furniture and **175-191 spare**. `reference/furniture.txt` lists them.
Each has a name (31 characters) and description (127), its size on the room's grid (`width`,
`depth`), `kind` (what it does: 31 cabinet/dresser, 43 shelf/fridge/toolbox with a `capacity`, 36
bed, 32 TV, 7 phone, 14 frame/poster, 29 kitchen utensil, -1 a plain piece), `subkind`, `placement`,
`flags`, and its look: `model` (the model file: entry 0x273A + model of the game's file table, i.e.
`cg/3d/prp/PRP*.pBin` in order) and `variant` (the style within that model: the small cabinet is
model 18, variants 0 Normal, 1 Chic, 2 Cute). The carpenter's furniture tab (shop 13; 56 is its
phone order) sells pieces by their slot number.

```json
 "furniture": {"175": {"copy_from": 63, "name": "Test Cabinet", "description": "..."}},
 "shops": {"13": {"add": [{"copy_from": {"id": 63, "tab": 0}, "id": 175, "name": "Test Cabinet", "price": 10}]}}
```

Confirmed in-game (2026-12-02): a Test Cabinet made this way was sold at the
carpenter, delivered, and placed in the house.

New furniture can have its own model: `furniture_models` copies a furniture model (`"PRP063"`, or a
furniture number for the model it uses), replaces textures (by name or number) and meshes (`"model":
"x.glb"`, as `models` does), and puts it in a spare disc file; a piece then names it as its `model`. A
model's textures are its styles: texture N is variant N (PRP063: 0 `T_PRP063_CLSTS` Normal, 1 Chic, 2
Cute), so a recolour replaces the texture of the variant the piece uses. Spare files are shared with
item models and new events (183 in all).

```json
 "furniture_models": {"blue_cabinet": {"copy_from": "PRP063", "textures": {"T_PRP063_CLSTS": "blue_cabinet.png"}}},
 "furniture": {"176": {"copy_from": 63, "name": "Blue Cabinet", "model": "blue_cabinet", "variant": 0}}
```

Mods can't ship the game's textures: paint a recolour from your own copy of the game (export the
model, edit its texture). Confirmed in-game (2026-12-02): a Blue Cabinet made this way was bought,
placed, and shows its blue model.

House themes (`apmod/house_themes.py`): the carpenter's remodels (shop 12 tab 1, orders 11-14 in
`param/menu/house_rebuild.dat`) set the house's theme: 0 Casual, 1 Luxury, 2 Country, 3 Cute. The
house outside is `cg/3d/bld/bld_p/BLD<n>.cmp` and inside `cg/3d/ins/ins_p/INS<n>.cmp`, n = 1 + 4 ×
(level − 2) + theme for House Lv. 2-4 (main.dol 0x80237700 and 0x80150334 with the tables in
`param/bld/bld_model.dat` and `param/ins/ins.pBin`); Lv. 1 is BLD000 / INS000 for every theme. Each of
those files belongs to the house alone, and within a level the four themes are the same model with
their own pictures under the same texture names (`T_PCLv3_b0` holds Lv. 3's roof, `_b1` its walls), so
a theme is restyled by replacing its textures or meshes. `house_themes` names them by theme, level
and outside/inside, and becomes the `models` / `textures` entries of those files when the mod is
loaded (by `build` and by the port), so it works in Dolphin and the port alike:

```json
 "house_themes": {"cute": {"3": {"outside": {"textures": {"T_PCLv3_b0": "roof.png"}, "model": "house.glb"},
                                 "inside": {"textures": {"INS005_BASE_1": "rooms.png"}}}}}
```

`reference/house_themes.txt` lists each theme's files and textures (names and sizes). The level is
the shop's House Lv. (2-4). A test that painted every theme's roof purple and tinted its
rooms green at Lv. 2-4 was checked offscreen (the port loads 24 textures in 24 files, and the
late-game save's room shows the green tint) and confirmed in-game (2026-12-02): the house's roof shows purple. A new fifth theme
would need port code (the 13-model layout is fixed in the game's code) and isn't supported.

Clothes (`param_la/<lang>/<gender>/menu/costume.dat` and `costume_text.dat`, the copies the game reads;
`apmod/costume_dat.py`, decoded so far, not yet a mod section): 470 records, listed in
`reference/clothes.txt`. Each has a `kind` (0 a player's outfit, 1 a child's outfit, 2 an accessory), `who`
(1 male player, 2 female player, 3 boy, 4 girl, 0 anyone), its `accessory` number (0-383) or `outfit`
number (0-26 for the players, 0-15 for children), the `part` an accessory is worn on, its `value` (the
price shown, also added up over everything worn), the wardrobe `tab` (0 accessories, 1 outfits, 2
jewellery, -1 never listed) and, for jewellery, the `item` it is made from; plus a name (31 characters)
and description (127). The clothing shops (014, 041, phone order 057) sell clothes by record number.
The game keeps what you wear as numbers (world value 0x22 the outfit, 0x42-0x4A nine accessory slots;
children in their own save records) and what you own as one flag per record in the save, with room for
exactly 470 (main.dol 0x8010C580: the next save array follows). So new clothes past record 469 will
need the port to move that array; only records 91, 92 and 138 (untranslated jewellery with no price)
and 155 ("Book", never listed) look unused.

What each record looks like (`costume_dat.looks()`; the model or textures are listed in
`reference/clothes.txt`):
- **Player outfits** are models: `param/chara/ChDL_Pc.cd0` gives each body's 27 outfits a file in
  `cg/3d/chr/model/PCC` (male outfit n = PCC000 + n, female = PCC027 + n; a second male/female set,
  PCC121-147 / PCC148-174, whose use isn't known yet; Mii players wear one model for everything).
- **Children's outfits** are textures on the child's model, not models: `cg/3d/chr/tex/<BOYA|BOYB|GIRLA|
  GIRLB>/..._SM_body_tc0N.tex` (outfits 0-7, summer) and `_WI_body_tc0N.tex` (8-15, winter), for both of
  a child's looks. Babies and toddlers have one body.
- **Accessories** use `param/atc/atc_define.dat` (384 entries: model, attach point, variant): the model
  is a file in `cg/3d/atc` (169 models) and the variant is its texture, like furniture styles (the Blue
  and Red Straw Hats are one model, styles 0 and 1).

Recolouring uses the `textures` section on those files (by texture name, or number for unnamed ones).
A test recoloured the Normal outfit's clothes for both players (and the second set), leaving face,
skin and hair alone, and the Blue Straw Hat (style 0 of ATC070 / ATC148). Checked offscreen: it builds,
and the port loads its 6 textures. Confirmed in-game (2026-12-03): the recoloured Normal outfit and straw hat show. Children's
outfit textures (`.tex`) are another format, not handled yet.

`clothes` changes a record's text and fields by number (all 12 language copies get the same text):

```json
 "clothes": {"157": {"name": "Green Straw Hat", "description": "...", "value": 650}}
```

Fields: `name` (31 characters), `description` (127), `value`, `tab` (0 accessories, 1 outfits, 2 jewellery,
-1 not listed) and, as advanced fields, `kind`, `who`, `outfit`, `accessory`, `part`, `item`. The clothing
shops have their own name, description and price per entry (Shops tab), so rename a record there too.

**New clothes (native port only).** A record past the game's 470 (up to 511: the wardrobe lists at most
512) is made with `copy_from`; gaps are filled with hidden records. The save has an owned flag for only
470 records, so the port keeps the rest itself: it replaces the game's get/set (main.dol 0x8010C580 /
0x8010C564) and keeps the added records' flags in a file beside each save,
`title/00010000/52424945/data/save/s000N.sv.clothes` (one record number per line): written when the
game writes that slot (0x801E7368; the old one goes to `save-backups/` first), read when it loads the
slot (0x801E7480), forgotten on a new game (0x8010FF10). The `.sv` files stay as the game makes them;
**copy the `.clothes` file along with a save** (e.g. to the Steam Deck). In Dolphin, added clothes can be
bought but aren't remembered.

New **accessories** are the practical kind: `accessories` adds or changes entries of
`param/atc/atc_define.dat` by accessory number (384 and up are new), and `accessory_models` copies an
ATC model with new textures (or a `.glb` shape) into a spare file, like `furniture_models`:

```json
 "accessory_models": {"green_hat_m": {"copy_from": "ATC070", "textures": {"0": "green_hat.png"}}},
 "accessories": {"384": {"copy_from": 70, "model": "green_hat_m", "variant": 0}},
 "clothes": {"470": {"copy_from": 156, "name": "Green Straw Hat", "accessory": 384}},
 "shops": {"14": {"add": [{"copy_from": {"id": 156, "tab": 1}, "id": 470, "name": "Green Straw Hat", "price": 10}]}}
```

A texture can also come from another model of the player's own copy of the game, so a mod can reuse the game's
art without holding a copy of it: `"game:<file>#<texture name or number>"` in place of a PNG, in any
section that takes `textures` and is built (`item_models`, `furniture_models`, `accessory_models`, `crop_models`,
and `textures` itself in Dolphin; in the port, `textures` and `crop_models` are read by the game and take PNGs only).
For example, a ring that takes the look of the matching item:

```json
 "accessory_models": {"cut_ring": {"copy_from": "ATC026", "textures": {"2": "game:cg/3d/itm/ACC/ACC026.cmp#2"}}}
```

(An accessory entry is `model`, `attach` point, `variant` = texture within the model, `flag`.) New
**player outfits** aren't possible yet: each body's model table (`ChDL_Pc.cd0`) has exactly 27 outfit
slots, all used. A test added a Green Straw Hat for the male and female player, sold
for 10G on the clothing shop's accessories tab. Checked offscreen:
the build makes both models and 472 records in every language copy, and the port reads a slot's
`.clothes` file when the slot loads. Confirmed in-game (2026-12-03): the Green Straw Hat was bought, worn, and still
owned after saving and loading the save again.

Mines (`param/dungeon/DungeonTable_*.dat`): `A` Watery Cave (50 floors), `B` Garmon Upper Mines (45),
`C` Garmon Lower Mine (30), `D` the Fugue Forest (15; confirmed in-game: two kinds of trees and stones instead
of ore and crystal rocks, Fugue Mushrooms). Floors are in-game floor numbers (1 = the entrance floor; the Upper Mines file is
stored top-down, which the tool handles); `reference/mines/` lists them all. The fields below were
read from the floor code in main.dol (see `apmod/mine_dat.py`); "confirmed" means also tested in-game.

| field | meaning |
|---|---|
| `pitfalls`, `water_jets` | how many (confirmed). Keep both at 0 next to an intermission floor, as the game does |
| `travel_distance` | `[short, long]` weights for how far a pitfall drops you, or a water jet sends you back: 1–2 or 3–5 floors, skipping fixed floors (confirmed) |
| `ore_rocks`, `crystal_rocks` | how many ordinary and crystal rocks |
| `stones`, `small_rocks`, `large_rocks` | field rocks (crop-table rows 125, 128, 129; confirmed) |
| `hali_trees_a`, `hali_trees_b` | the Fugue Forest's two kinds of trees (D only: 1 and 30 a floor) |
| `common_mushrooms`, `mushrooms`, `toadstools`, `fugue_mushrooms`, `bananas` | pickups placed on the floor (confirmed) |
| `mole`, `pearl`, `black_pearl` | the mole and the Pearl/Black Pearl spots (matched against every known floor) |
| `rock_nothing`, `crystal_nothing` | % chance a broken rock gives nothing; otherwise its item is picked by `*_weights` (0 = always an item; the game uses 75-90 for crystal rocks, so Wonderfuls are rare). Read from the code (main.dol 0x80117004, 0x801170D4) and confirmed in-game: 100 gave nothing at all. The older names `rock_rate` / `crystal_rate` (once misread as the chance of an item) still work and set the same byte |
| `rock_trap`, `crystal_trap` | % chance a broken rock is a trap (confirmed) |
| `trap_weights` | 16 weights: which gas a trapped rock releases, by slot (all confirmed in-game): 0 orange darkness, 1 white speed-up, 2 white slow-down, 3 and 4 purple confusion, 5 blue power-up (no stamina loss), 6 yellow sickness (sick), 7 yellow sleeping (tired), 8 red poison (small stamina loss), 9 red poison (large), 10 green healing (spreads), 11 green healing (one tile, heals more). Slots 12–15 are never used |
| `map_size` | floor size (8–14; 14 gives a visibly larger floor, confirmed) |
| `darkness` | how dark the floor is (0.04–0.10, darker deeper down; 0.5 leaves only a small circle of light, confirmed) |
| `visit_chance`, `unknown_18`, `unknown_c2` | a % rolled per floor on entering; 1–3 of something with no model; two weights nothing reads |

```json
 "mines": {"C": {"3": {"pitfalls": 0, "water_jets": 0, "mole": true}}}
```

Each floor has ordinary rocks (`rock_*`, the seven ores) and crystal rocks (`crystal_*`, the six
Wonderfuls), 16 item slots each. `*_weights` are percentages per item slot that add up to 100
(confirmed in-game). (The table has room for 16 more crystal slots, but the game never reads them;
older mods' 32-long crystal lists still build when the second half is empty.)

```json
 "mines": {"C": {"2-9": {"rock_weights": [5, 20, 30, 20, 15, 5, 5, 0, 0, 0, 0, 0, 0, 0, 0, 0]}}}
```

What the jeweler identifies a Wonderful into, and what an ore turns into, is in `menu/item_judgment.dat`
(`reference/identify.json`). Each input has up to 4 results with percent chances that add up to 100:

```json
 "identify": {"958": [[986, 70], [1000, 20], [996, 10]]}
```

Results can be any item, including new ones in free item slots (a new gem or metal: `copy_from` an
existing gem keeps its model, category and gift values). A new input item adds a row, and that alone
makes it appraisable: the game finds rows by item number (main.dol 0x801B11EC-0x801B12AC) and reads
the row count from the file, with no fixed list of Wonderfuls or ores. To make a new Wonderful or ore
type, copy an existing one into a free slot, give it a row here, and put it in a floor's
`crystal_items` (16 slots, 6 used) or `rock_items` (16 slots, 7 used) with a weight.
A test did both (new Moonstone from Red Wonderfuls; a new Pink Wonderful in the
Garmon Lower Mine, floors 1-3). Confirmed in-game 2026-12-01: a Red Wonderful appraised to the new
Moonstone; the new Pink Wonderful turned up in the mine's crystal rocks and appraised to the new
Rose Quartz, so new Wonderful types work end to end.

Seed mixes (crop types 4-6) need no list: planting one picks, with equal odds, any crop-type row
among the first 136 rows whose season matches (spring, summer or fall; main.dol 0x8023EE18). A new
crop in a free row joins its season's mix by itself.

### Mod settings

A mod can offer settings that players change without editing its files: in the native port, the
Mods tab shows a **Settings** button under a mod that has any (on the start screen and in the game's
menu). Declare them in the mod.json's `"settings"` list, in the order they should appear:

```json
"settings": [
  {"id": "price", "label": "Turnip Seed price", "type": "int", "default": 1, "min": 1, "max": 999,
   "description": "What a bag of Turnip Seeds costs."},
  {"id": "note", "label": "Say so in the description", "type": "bool", "default": true},
  {"id": "size", "label": "Size", "type": "float", "default": 1.0, "min": 0.5, "max": 2.0, "step": 0.05},
  {"id": "who", "label": "Who", "type": "choice", "default": "owen",
   "options": [{"value": "owen", "label": "Owen"}, {"value": "luna", "label": "Luna"}]}
]
```

Types: `bool` (a checkbox), `int` and `float` (a slider when both `min` and `max` are given, otherwise
a number field; `step` rounds a float), `choice` (a list; `options` are `{"value", "label"}` objects
or plain values). `label` and `description` are optional.

Then use them anywhere else in the mod.json:

- `{"$setting": "price"}` - the value itself, e.g. `"set": {"price": {"$setting": "price"}}`.
- `"only ${price}G!"` - the value written into text (messages, descriptions).
- `"$if"` in an object - the object is used only when the test passes; otherwise it is removed from
  its list (or from its parent): `{"$if": "note", ...}` (a setting that is on),
  `{"$if": {"setting": "who", "is": "luna"}, ...}`, with `is`, `not`, `in` (a list of values),
  `<`, `<=`, `>`, `>=`. This works on a whole section too, e.g. one event under `"events"`.
- Scripts (`mod.lua`): `game.setting("price")`, or the table `game.settings`.

The player's choices are saved in the mod's folder as `settings.json` (`{"price": 25}`); anything
missing or out of range uses the default (numbers are clamped to `min`/`max`). Don't ship a
`settings.json` with a mod, so updating the mod keeps the player's choices. Settings apply when the
mods are built (on Play, or after a restart when changed in the game's menu); `apmod.py build`
applies them too, for Dolphin. `examples/example-cheap-turnips` uses all three.

In the Mod Manager (`apmod-gui.py`), the **Mod settings** tab edits a mod's settings (add, remove,
reorder; ID, label, type, description, lowest/highest/step, options, default; renaming an ID renames
its uses in the mod when you save) and shows where each is used and any use of a setting that doesn't
exist. Its **Your choices** panel changes this computer's `settings.json`, like the game's Mods tab.
An editor tab whose sections use settings shows them with your choices applied and is read-only
("uses settings" on the tab), since saving there would write the values in place of the settings;
change those parts in the mod.json.

### Seed mixes (native port)

`seed_mixes` changes which crops a seed mix grows and how likely each is, or makes a new mix. Keys are
the mix's seed item:

```json
 "seed_mixes": {
  "114": {"crops": {"88": 3, "71": 0}},
  "126": {"season": "winter"}
 }
```

- `season`: `spring`, `summer`, `fall` or `winter`: every crop of that season, each counting 1, as the
  game does (crop-type rows among the first 136). The game's three mixes (114 Spring, 115 Summer, 116
  Fall Seed Mix) keep their own season when it's left out.
- `crops`: `{seed item: weight}`: a weight next to the season crops' 1 (3 = three times as likely,
  0 = never). A crop outside the season is added.
- `only`: `true` = just the listed crops. `log`: `true` = a line in the game's log per planted tile.
- A new mix is a seed item the game lets you plant: 70-143 (126-143 and 89 are free; the build makes
  them seeds). Make it a copy of a seed mix on the Items tab (`copy_from` 116 keeps its model and
  icon), name it and add it to a shop. Tested with a spring mix of only Strawberries and
  Turnips (3:1) and a Winter Seed Mix (item 126).

The port answers the game's seed-to-crop-row lookup (0x80156FE8) when it is called from the planting
code (returns to 0x8023EE38) for a listed mix, with a row picked by weight; the game then plants that
crop (NWiiRecomp `seed_mixes.cpp`). On loading a save the log lists what each mix grows. Dolphin
can't run this: there the game's own mixes work as always, and a new mix plants what its item's
`link` row grows. In the port the seed-slot patches (`[dolphin]`) are done by the port itself, so new
seeds need no new translation of the game.

Utensils: `cutting_board`, `frying_pan`, `pot`, `oven`, `mixer`, `aging_pot` (fermented: yogurt, cocktails,
sardines in oil), `bonfire` (the outdoor fire lit with matches: grilled fish, roasted chestnuts),
`ice_cream_maker`.
A recipe's slots are the ingredients you *may* use; `min_ingredients` is how many must be filled.
Quality tiers (Decent/Good/Perfect/Shining) are separate recipes for separate items, with rising
`quality_value` thresholds.

A recipe also needs a **page** in its utensil's recipe book (`menu/book.dat`) to show in that utensil's
recipe list. Pages are identified by **recipe number**, which is also what shops sell on their Recipes
tabs. The number is the `cook.dat` index with each dish's quality tiers counted once. For the unused
slots that's the slot minus 24: slots 265–281, 297–316 and 346–365 are numbers 241–257, 273–292 and
322–341. A page with an existing number replaces that page; a new number goes at the end of its book.
Cooking a dish teaches its recipe through a separate lookup table (`menu/ecp_rgst.dat`) that maps every dish
item to its recipe number. `build` registers each added page's dish there automatically. For a dish
with several quality tiers, register the other tier items too:

```json
 "recipe_dishes": {"1492": 243, "1493": 243}
```

```json
 "recipe_pages": [{"number": 241, "book": "oven", "dish": 1490, "title": "Peach Pie",
                   "subtitle": "Peach Pie Recipe", "ingredients_text": ["Pie Crust", "Egg", "Mushroom"]}],
 "shops": {"7": {"add": [{"copy_from": {"id": 152, "tab": 2}, "id": 241, "name": "Peach Pie",
                          "description": "Peach Pie Recipe"}]}}
```

Limits and gotchas:
- Item names fit 31 characters and descriptions 79. Shop names fit 31 characters and descriptions 127.
  Use `\n` for a line break. `build` stops with an error if text is too long.
- Every shop you reach by phone has a second file. Patch both, e.g. 004 (seed shop) and 047 (its phone order),
  with twice the price in the phone's: the game doubles nothing itself.
- Match shop entries by `id` and `tab`, not `name`: names differ between languages, and patches apply to every language folder.
- Patches apply to every language folder. English text you add appears in the French and Spanish games too.
- Item edits are written to every localized `item.dat` and to the Japanese master copy
  `param/item/item.dat`, which gameplay code reads some fields from (such as a seed's crop link).
- **New items work** (confirmed in-game): 524 slots are unused (placeholders named `Item ####`/`アイテム####`,
  e.g. 1490–1499). `copy_from` copies another item, including `model_ref`, so the new item shows that item's
  icon. A "Peach Pie" in slot 1490, copied from Apple Pie, was bought and went into the rucksack with
  its own name and description and Apple Pie's icon.
- **Shops can grow** (confirmed in-game): `add` puts new entries at the end of their tab. The game
  counts how many entries have each `tab` value and hands entries out to the tabs in file order, so
  `build` keeps every shop sorted by tab. Larger files need Riivolution's `resize="true"`, which
  `build` writes for every file. Without it, the game only reads the original number of entries.

## Dialogue

`messages` replaces lines of dialogue by message id, in every language's copy of the file:

```json
"messages": {"NPC_01Rina.tak": {"0": "Wow, I LOVE this.♪\nThank you!\n%k%"},
             "main1.mpc": {"5": {"eng": "English text", "fre": "Texte français", "*": "anything else"}}}
```

`.tak` files (`talk_la/<lang>/<gender>/`) are everyday NPC talk: a pBin with a DAT chunk (each
line's chance, see "How villagers pick a line") and an MPC chunk holding the lines. `.mpc` files (`msglang/<lang>/<gender>/`)
are event and festival dialogue. Lines use `\n` for a new line, `%k%` to wait for a button, `%g%`
for a new page, `%Nc%`...`%0c%` for colored text, `%NIt%` for item N's name and `%Ni%` for an icon.
The message window's size is recomputed from the text. A text can differ by the player's gender: `{"female": "..."}` changes only the female player's copy (`msglang/<lang>/female/`), `"male"` the male player's.

Names the game fills in (worked out from how the game's own lines use them; `%A%` seen in the game):

| code | name |
|---|---|
| `%A%` | your name |
| `%a%` | what your spouse calls you (your name or the pet name you chose) |
| `%H%` | your spouse |
| `%0D%`, `%1D%` | your first and second child (`%2D%`: the child an event is about) |
| `%B%` | your ranch |
| `%T%` | your pet |
| `%L%` / `%Lc%` | the farm animal an event is about / an animal you've just named |
| `%Md%` | the wedding date |
| `%0x%` | talk lines: what the line is about (a contest you won, the animal you're walking) |
| `%R%`, `%Ip%`, `%Ib%` | a title you earned; an item your spouse gives you |
| `%Uc%` `%Uf%` `%Ur%` `%Ui%` | the fortune teller: whose heart, their feelings, your rival, the gift they'd like |
| `%NRc%` `%NBk%` `%NCs%` `%NPrp%` | recipe, book, outfit and furniture number N |

In the mod manager's Dialogue tab, event files can be grouped by event or by speaker: which event
shows each line and who says it comes from the game's event scripts (`msg`, `sys_msg`, `choice`
after `msg_bank_load`; a script without one uses its folder's file).

Scripts several characters share (the romance events every candidate uses, `script/love/loveCommon`,
`LG_`/`LB_`, and the sub events they reuse, `SC_`) ask for lines with negative numbers: message
-320 + 32 x group + n. Before the scene the game fills a 320-entry table (main.dol 0x805E1048; setter
0x8020E3B4, filled at 0x80215EC0) from named message sets in `event/msgSet_loveW.db` /
`msgSet_loveM.db` (female / male player), `msgSet_sub.db` and `msgSet_main.db`: group 0 is the
character's own set, named `<TAG>_<script without its prefix>` (Anissa's version of `LC_L000002` is
`ANIS_L000002`), group 1 your child's (`CLD_<script>M<n>`); entry n of a set (`msgN`) is the real
message number. Child sets come in one per personality (`M0`-`M3`, and `W0`-`W3`, likely for a
female player): in the main story's child scenes, group n is personality n, and the script uses
the group that matches your child. The Dialogue tab follows these, so the candidates' files group by scene too (about 9 in
10 of their lines; the rest aren't shown by any script).

## Models

```bash
python3 apmod.py export-model "../Animal Parade Files/DATA/files/cg/3d/chr/model/PCC/PCC161.cmp" model-export
```

Writes one `.glb` file per model (Blender: File > Import > glTF 2.0) with textures, vertex colors,
see-through and cutout materials, two-sided plants, and the light glows (unlit, fading at the edges).
Reads 1,657 of the game's 1,697 `.cmp` models; meshes are placed by the node hierarchy, and characters
export in their T-pose. Objects and materials carry the developers' original names (e.g.
`obj_lampShape`, `M_FD231830`).

Animals and creatures (`chr/model/BST`, `CRT`, `PET`) keep their textures outside the model, in
`cg/3d/chr/tex/<MODEL>/<MODEL>_tcNN.ptex`, one file per colour variant; the export picks them up
automatically and writes `NAME.glb` (variant tc00) plus `NAME_tc01.glb`... for the other coats.
Many of them also carry a small crown mesh the game only shows at times; hide it in Blender.

Crop, tree and rock models live in the archives `cg/3d/crp/{spring,summer,automn,winter,all}.cmp`
(385 models; see `apmod/crop_archive.py`). Pass an archive to `export-model` and it writes a folder
named after it with one file per model, e.g. `spring/g0_041_CRP041_KABU.glb` (group 0 crops, one model
per growth stage, numbered as in crp.dat's model table; group 1 the fruit trees' look that season;
group 2 rocks and ore veins in `all.cmp`, 4 of which can't be read yet).

Many models change with the season and time of day (roof snow, night lights). By default the export
shows the model as the game does in spring at 12:00:

- `--season summer|fall|winter` and `--hour 0-23` pick another moment (e.g. `--hour 20` for lit windows)
- `--all` includes every mesh; the season/time-dependent ones are grouped under named empties
  (e.g. "lit 18:00-23:59", "seasons: winter") so you can hide them in Blender's outliner
- `--format obj` writes the older OBJ + MTL + PNG export instead

### Editing models (import)

1. Export with `--all` so every mesh is included:
   `python3 apmod.py export-model ".../BLD000.cmp" model-export --all`
2. In Blender: File > Import > glTF 2.0, edit, then File > Export > glTF 2.0 (.glb), default settings.
   Keep each object's name (it starts with the game's mesh number, e.g. `11_obj_lampShape`); you
   can move, reshape, add or delete faces, and assign faces to any of the model's existing materials.
3. Put the .glb in your mod folder and list it in mod.json:

```json
"models": {"cg/3d/bld/bld_p/BLD000.cmp": "BLD000.glb"}
```

   or write a patched model directly: `python3 apmod.py import-model ORIGINAL.cmp EDITED.glb OUT.cmp`.

Exported .glb files contain the game's textures, so don't share them; `.gitignore` excludes them
from `mods/`. Not supported yet: character (skinned) meshes, new materials or textures, and a
material's second texture-coordinate layer (it's filled from the first).

### Editing textures

```bash
python3 apmod.py export-textures "../Animal Parade Files/DATA/files/cg/3d/bld/bld_p/BLD000.cmp" model-export/textures
```

writes one PNG per texture, named after the original (`BLD000_04_T_PCLv1_door.png`). Edit it in any
image editor and list it in mod.json by texture name (or number):

```json
"textures": {"cg/3d/bld/bld_p/BLD000.cmp": {"T_PCLv1_door": "door.png"}}
```

The texture keeps its original format: most are CMPR (the GameCube's compressed format: on/off
transparency only, so pixels under 50% opacity become fully transparent), a few are I4/I8
(grayscale, used for masks and shadows). Sizes may change, but width and height must be powers of
two, at most 1024. `import-textures MODEL.cmp OUT.cmp NAME=FILE.png...` writes a patched model
directly. Mods apply mesh imports first, then textures, then `model_names`, then `model_scale`.

Character faces: the eyes, brows and mouth are extra draw groups in the face mesh using the
`M_EyeL/R`, `M_BrowL/R`, `M_Mouth` materials and the face sheet (a 4x4 grid of eyes, brows and
mouths); the export shows the default expression.

**Expressions (UVM).** Each UVM chunk of a character model is one expression: for each face part
(`T_BrowL`, `T_BrowR`, `T_EyeL`, `T_EyeR`, `T_Mouth`; animals and pets just `T_Eye`) a move across
and down the face sheet in whole cells, applied to the material of the same name (`M_EyeL`...). The
layout is a motion's (FMOT, channels 9 and 10; `apmod/expressions.py` has the details); nothing in
them changes over time. People have 32 (checked on all 369 models), animals and pets 2 (eyes open,
blink):

| Expressions | What they are |
|---|---|
| 0-15 | the faces the game asks for by number (`actor_face`, emote presets): normal, happy, troubled, annoyed, laughing, mouth open, upset, angry, eyes closed, eyes closed with mouth open, shocked, shocked with mouth open, a wink, two more normals, eyes closed and calm |
| 16 | every part back to its first cell |
| 17-19 | the mouth alone: talking shapes |
| 20-22 | the eyes alone: blinking (open, half closed, closed) |
| 23-31 | nine more faces (a grin, raised or angry brows with other eyes and mouths) |

`expressions MODEL.cmp [--preview OUT.png]` lists them with each part's cell and draws them all
into one picture; `export-model --face N` exports a model with that expression on its face.

Texture coordinates are (u, v) float pairs measured from the top of the image, with repeat
wrapping; note the array begins 4 bytes after the offset stored in the mesh header.

Material and mesh names (FNTD name table) carry tags that the game parses at load time
(`main.dol`, material setup at 0x800F9E40):

| Tag | Read from | Meaning |
|---|---|---|
| `_SSabcd` | material | Shown in spring/summer/fall/winter; a `0` digit hides it that season (roof snow is `SS0001`). Confirmed in code. |
| `_FDeesscd` | material | Time-of-day visibility: shown while `ss <= hour <= ee` (hours wrap past midnight); `c` non-zero enables it; `d` 1-4 adds a condition on another game value (0-7, maybe weather). `M_FD231830` = lit 18:00-23:59; confirmed in-game, including renaming it to change the hours. |
| `_RT...`, `_wdRT...`, `_wtRT...` | mesh | Rotation / wind sway animation (e.g. the bushes' `wdRTxB003xB006000`: axis `x`, then two strengths, the second always double the first). The sway follows the day's wind level (none, light, strong, typhoon/blizzard), so the two numbers may be strengths for different wind levels; not decoded yet. |

A mod can rename these with `model_names` (path of the model, then old name -> new name; the new
name must be the same length). `examples/example-noon-lights` turns the starting house's lights on at
12:00 (confirmed in-game):

```json
"model_names": {
  "cg/3d/bld/bld_p/BLD000.cmp": {"M_FD231830": "M_FD231230", "M_glare_FD231830": "M_glare_FD231230"}
}
```

**Character size (`model_scale`).** A character's skeleton hangs under a node called `Bone_Root`,
and the game honours that node's scale: the whole character is drawn bigger or smaller with the feet
still on the floor, animations playing normally and the shadow and held items scaling along
(confirmed in-game on the player, 2026-11-25). No code changes, so it works in Dolphin too. Models
are named by file; a number scales `Bone_Root`, or name nodes yourself (the joint names in an
`export-model` .glb; a factor multiplies the node's own scale):

```json
"model_scale": {"HRK077": 1.066, "HRK049": {"Bone_Root": 0.874}}
```

Each villager has seven model files in the character table, but only three carry a skeleton
(everyday, second outfit, wedding); the other four hold face expressions only, so scale those three.
`mods/tot-heights` puts Owen and Luna back to their Tree of Tranquility proportions, measured on the
ToT models (`HRKH_OSE_0`, `HRKH_LUMI_0`): Owen's head is the same size in both games but his body
is shorter here, so his body grows (`Bone_Root` x1.114) and his head shrinks back (`Head` x0.875):
about 1.94 tall with a 0.63 head, as in ToT. Luna (HRK049/052/055) is the opposite: same head, taller body, so `Bone_Root` x0.816 and `Head`
x1.205 (about 1.46 tall with her ToT-sized head). No
motion animates the head's scale, so a `Head` factor holds in every animation; only the head's own
parts (hair, face, the hat point) hang under it. Little-endian models can't be scaled by the port yet (no character
uses that layout).

Their kisses and embraces (`mods/tot-heights/heights.lua`, native port only): the wedding kiss
(motion 948) and the embrace of the proposal and later scenes with your spouse (169) are made for the
usual heights, so their faces missed yours. While one of those plays, the difference (Luna 0.3, Owen
0.17) is split between the two of you - Luna rises half of it and you go down the other half, Owen
goes down and you rise - eased in and out over 20 frames, so neither floats or sinks much. The script
command that starts a motion, `0x8B`, says when it begins; it ends when the actor's playing motion (16
bits at its handle + 0x5EE) is no longer the kiss or embrace, or the map changes. The offset goes into
the actor's position each frame after the game puts it back on the ground, 0x8003EFC0, before
0x8006876C copies it into the actor's matrix. An edited animation would be the real fix.

The night glows (lamp halo, lit windows) are additive: vertex colors on a plain white texture. In an
OBJ they appear as plain white shapes, so hide them in Blender.

Every model file exports (1,547 files with meshes; the 145 character files without meshes hold only
expression animations, UVM). 40 files are in a little-endian layout from a PC tool: the harbour
plaza pieces FLD056-063, the ground patches GRD004-022 (weeds, rocks, dry soil), the FAC005
billboard, and one collision-box placeholder copied into 19 unused interior slots (INS030, 040, 043,
045, 050, 057-070). They export like the rest; importing edits into them isn't supported yet.

**Characters come rigged.** All 282 character models (villagers, player looks, animals, pets,
Harvest Sprites, creatures, event characters) export with their skeleton: Blender imports an armature
with the game's bone names (Hips, Spine, Head, LeftArm, HairFrontA, SkirtA, TailA...), the meshes bound
to it with the game's weights, in the rest (T) pose, so you can pose them. Locators (LOC_R_item and the
like, where held items attach) are bones too; they and a held item's model sit at scale 0 until the game
uses them, so the item is hidden. Not yet: importing edited character meshes.

**Animations** (`apmod/motion.py`): add `--animations` to export a character with the everyday
motions the game loads with them (its motion pack: `cg/3d/chr/mot/P/...`; 7-210 motions, named by
pack and number, e.g. `moc02_003`), and `--motion N` (repeatable, or `all`) for cutscene motions by
the number `motion_load` uses (named from `apmod/motions.py` where known, e.g. `0153 raise a hand
high (greeting, wave)`). In Blender each is an action on the armature (Dope Sheet > Action Editor).

```
python3 apmod.py export-model ".../chr/model/NPC/NPC017.cmp" out --animations --motion 153
```

Each character moves with a body type, a folder of motions: the player MOC02 (as the game loads it),
the villagers MOC00, MOC01, MOC03 or MOC04 by build, animals and creatures MOAnn. The export picks it
from the model's bones and hip height; `--body MOC03` picks one yourself. Motions play at 30 frames a
second, the rate they were made at: 61% of all 6,621 motions end exactly on a whole second at 30
(89 frames = 3 s for 2,492 of them, 29 = 1 s for 965, 59 = 2 s for 294), against 6-8% for 24, 25 or
60, and the game's logic runs 30 times a second. (Not measured frame by frame in the running game:
the game may still speed a motion up or down, as a walk to match a walking pace.) Checked: a villager's
wave (153) raises her hand as in the game, and pack motions play on the player, a pet and an animal.
Format details are in `apmod/model.py` and `apmod/motion.py`.

## Format notes

### `param_la/<lang>/<gender>/item/item.dat`
The English game reads `param_la/eng/`. `female` and `male` are identical copies.
For each item (1500 slots), the per-item fields are:

| field | meaning | confidence |
|---|---|---|
| `name` | display name | certain |
| `description` | menu description | certain |
| `category` | 8 seed, 11 crop, 16 fish, 17 dish, 22 ore/gem, 33 unused… | strong |
| `stamina` | stamina restored when eaten (signed: Spicy Pepper is −40) | strong |
| `ship_price` | gold paid when shipped (**confirmed in-game**: one Turnip Seed shipped for 20G). Herbs match known prices (Green/Purple 30, Blue 60), and quality tiers step up (Herb Fish 112/322/602/1162). Tools can't be shipped, but the blacksmith charges exactly 1.2× this value. Shop prices are set separately in the shop files. | certain |
| `link` | seeds: which crop they grow into | likely |
| `model_ref` | index into the model table below: the item's 3D model, which is also its icon | certain (main.dol 0x80151F8C) |
| `earnings` | which row of the end-of-day earnings screen shipping it counts toward: 0 Farming, 1 Fishing, 2 Mining, 3 Animals, 4 Other | strong (Turnip Seed = 0 showed under Farming) |
| `flags_a`, `flags_b`, `unk_0c` | unknown | — |

After the descriptions: 92 bytes per item (not decoded; likely gift reactions), then the **model
table** (`models` in a dump; its length is the header's second count, 1281), then 18 × 24 bytes (not
decoded). A model entry is `[file, level, group, sparkle, 0]`: the model file is number
`first file of group + file` in main.dol's file table, which lists every file on the disc;
`group` is 0 EQP, 1 SED, 2 GRW, 3 NAE, 4 BBY, 5 DAI, 6 MAD, 7 FRM, 8 FLW, 9 FND, 10 FSH, 11 EAT,
12 STN, 13 DRS, 14 DRL, 15 ACC, 16 EVT, 17 SPC (folders of `cg/3d/itm/`; first files in
`item_dat.MODEL_GROUPS`). `file` counts the group's files in name order, so FRM024 (Turnip) is
file 6 of FRM. `level` is a tool's level, or 0 for a crop's lowest quality and 1 for the others;
`sparkle` is 0–2 on the top three qualities. All four turnip qualities share FRM024. 32 of the 52
FRM models have a second, brighter texture with no name of its own; items with `level` 1 (Good
quality and up) show it, so repaint both (give the second one as `"1"` in `textures`).

**New item models:** `item_models` defines a model, copied from a file in `cg/3d/itm` and edited
like a crop model; an item uses it with `"model": NAME`:

```json
"item_models": {"radish": {"copy_from": "FRM024", "model": "radish_item.glb",
                           "textures": {"T_FRM024_KABU": "radish_item.png"}}},
"items": {"1491": {"copy_from": 384, "name": "Decent Radish", "model": "radish"}}
```

A model file must be one the disc already has, because the game finds it by number in main.dol's
file table. So `build` stores each new model in a spare file instead: the developer sample scripts
`script/test/sample/sample_127.opb` and down (128 of them), which normal play never loads. Each
item using it gets a new model-table entry appended to the table, with the level and
sparkle of the entry it had before (so copied crop qualities keep their sparkles).

### `param_la/<lang>/<gender>/menu/cook.dat`
recipes (371) → ingredient slots (841, each a group number) → groups (620) → group members (964 item IDs),
plus the dish each utensil gives when cooking fails (Failed Dish, Weird Dish, Failed Soup). Each recipe
has: dish item, utensil, `min_ingredients`, `quality_value`, and a field that's always 1.
English, British and German each differ slightly from the Japanese file (e.g. one item in a group);
every language's file is patched separately, so those differences are kept.

### `param_la/<lang>/<gender>/menu/book.dat`
The library: 64 books (item lists, one recipe book per utensil, guidebooks), then 223 item-list
pages, 343 recipe page slots (286 used, the rest empty) and the guidebook pages, all 844 bytes except
the guidebooks. Recipe pages are decoded: dish, book, recipe number, title, subtitle, utensil text and
up to 7 ingredient lines. Item-list pages (Crop List, Fish List...) are decoded too: item (whose
model is shown; crops show the Good quality), book, page **number**, title, subtitle, info lines
("Season: Spring\nDays: 5\nRegrow: N\nEat Raw: Y\nCost: 170G and up", Cost being the lowest
quality's ship price) and description. The number, not the position, is what unlocks a page: the save
keeps one byte per number (room for 256; the game uses 0-223 and skips 177, so Glass at position 177 is
number 178). New pages with numbers from 224 can go into any list without shifting anyone's saved
unlocks:

```json
"item_pages": [{"book": "crops", "number": 224, "item": 1492, "title": "Radish",
                "info": "Season: Spring\nDays: 5\nRegrow: N\nEat Raw: Y\nCost: 150G and up",
                "description": "A small, round spring root.\nCrisp and a little peppery,\ngreat in salads.",
                "unlocked_by": [1491, 1492, 1493, 1494]}]
```

Books: `crops`, `flowers`, `animals`, `animal_products`, `fish`, `mining`, `foraged`, `other` (or 0-7).
An existing number replaces that page; a new one goes at the end of its book. `unlocked_by` adds the
items to `ecp_rgst.dat`'s item rows (`[number, item, 0, book]`). Guidebook pages are kept as-is. The Japanese copy has leftover data in its
empty slots and isn't supported.

### `param/crop/crp.dat`
136 crop rows (type, seed, 4 harvest items), then one 52-byte growth record per row: season, harvests
(1 once / -1 regrows), 5×6 days-per-stage grid, stage count. Checked against all 50 Crop List and
Flower List pages. Types: 0 crop, 1 tree (4 rows per tree), 3 grass, 4-6 seed mixes, 7 flower. After the
growth records: 136 x 28 bytes (not decoded), then the model table (52 bytes per row: 6 model groups,
6 model numbers (one per stage, stage 0 = planted seed), a flag: 0 for taller crops such as corn and
cocoa, 1 for the rest, 2 for the withered crop), then 3224 bytes (not decoded). Crop models live
in `cg/3d/crp/<season>.cmp` archives: a pBin of complete models plus a DAT chunk (u32 count, then the
model ID of each embedded model, e.g. 37 = `CRP037_KABU`, turnip stage 1). Trees use IDs from 0x10000.

### `param_la/<lang>/<gender>/menu/ecp_rgst.dat`
What unlocks bookshelf entries: 337 item rows (item → item-list page, e.g. any Chicken Egg → its Animal
Product List page), 39 animal rows, then 313 recipe rows (recipe number, dish item), one per quality
tier. Rows after the header's count are leftovers from an older table and ignored by the game; new
recipe rows replace them, so the file keeps its size. Identical in every language.

### `param_la/<lang>/<gender>/shop/shop_item/SHOP_ITEM_###.dat`
A 24-byte header, 10 shopkeeper lines, then 384-byte stock entries. Each entry has name, description,
`price`, `tab`, `seasons` (bitmask 1/2/4/8), `id` and 12 `conditions`: four (item, count) pairs,
the materials you hand over (-1, 0: none), then four story flags (-1: none); with flags, the entry is sold once any
of them is set (0x801B4BDC). The shops' levels are flags 66-126, set at the end of the day by the conditions in
`event/evtFlgDayEnd.epc` (`apmod_gui/unlocks.py` names them; e.g. the bar's levels 2-4 are 78-80).
What `id` refers to is the low byte of `unk`: 0 an item, 1 land, 2 a building, 3 furniture, 4 an animal,
5 animal feed (an item), 6 a book, 7 clothes (the `clothes` record), 8 a recipe (its recipe-page number).
`unk` has 0x100 added for things you can own only once (furniture 259, clothes 263, recipes 264).
`copy_from` brings the right `unk` along; an entry added without it needs its own.

| shops | what |
|---|---|
| 000 | land and vacation homes |
| 001 / 002–003 | animal shop goods / animals |
| 004 | Marimba Farm: tabs 0 seeds, 1 saplings, 2 fertilizer/feed, 3 crops, 4 recipes |
| 005 | clinic |
| 006 | general goods (kitchen tools…) |
| 007 / 008 | restaurant / bar |
| 009 | blacksmith (tool upgrades) |
| 010–011 | jeweler: 010 sells the items (to give or ship), 011 the same pieces as clothes records (to wear); by phone 054 |
| 012–013 | carpenter: buildings / furniture |
| 014, 041 | clothing |
| 015 | fish |
| 016, 040 | tropical and herb seeds |
| 017 | cameras |
| 030–039 | small vendors (festival and island stalls?) |
| 042–060 | phone-order versions of the shops above |
| 018–029, 045–046, 052–053, 055, 061–065 | untranslated or dummy: probably unused |

The Japanese shop files in `param/` use a different, shorter layout and aren't supported yet.

### Events (`event/`, `script/`, `msglang/`)
The event system is data-driven, and most of it is plain text that the game parses at runtime:
- `event/trig_{main,sub,love}.db`: **triggers**, one `{ class "trig" ... }` block per event: `evtNo`,
  `type` (`map`, `panel`, ...), `nowMapCtg`/`nowMapId` (the map you enter), `preMapCtg`/`preMapId`
  (where from), `timeS`/`timeE`, `fes`, `charaId`, `oneShot`, `cndExId*` (extra conditions), ...
- `event/varSet_*.db`, `msgSet_*.db`: which characters and message sets each event uses.
- `event/prm_{main,sub,love}.epc`: each event's **preconditions** (EVTP format, `apmod/evtp.py`),
  checked after its trigger matches. Most main-story events need story flag 1472 + their number
  ("this event is next"), set by the event before. `event_conditions` replaces an event's list, e.g.
  `"event_conditions": {"main": {"1": []}}` lets event 1 play whenever its trigger matches;
  `{"sub": {"654": {"add": [{"flag": 2062, "is": 0}]}}}` adds conditions and keeps the event's own.
- The game keeps **one trigger per event** (a table indexed by event number); a trigger added for an
  event that already has one replaces it. Triggers can be edited or added with `event_triggers` (see `apmod/evt_db.py` for every key, map
  and character numbering). An event can have several triggers; an added one is repeatable and has no
  chapter or gender condition unless you give `oneShot`/`attr`:

```json
"event_triggers": {"main": {"add": [{"evtNo": 1, "type": "map", "nowMapCtg": 0, "nowMapId": 1}],
                            "edit": [{"match": {"evtNo": 13}, "set": {"timeS": 6, "timeE": 12}}]}}
```

- `script/<category>/<sub>/<name>.opb`: the event scripts, OPAL bytecode (`apmod/opal.py`): a table of
  statements, each a command number plus argument words. The VM runs statements by index (command 0 =
  goto, 1 = wait frames); everything else goes to main.dol's command table (0x804ABA00 + 4 x command).
  280 commands are used; the main families are characters (0x82-0xA1), messages and choices
  (0xA2-0xAD), camera (0xC2-0xD2), fades (0xE2-0xE9), flags (0x102), variables (0x122, variable 40 =
  money), items (0x306 `give_item(item, count)`), music/sound (0x2A2-0x2C8). Message ids are looked up in a **message bank**
  loaded with `msg_bank_load(bank, 0)`: 1-3 = main1-3.mpc, 4-19 = sub0-15.mpc, 20+ = love files.
  `apmod/opal.py` lists scripts as text with named commands and assembles text back (all 1187 normal
  scripts round-trip byte-identically).
- `viewer/script/scriptViewer.db`: a developer list of all 3322 events: script name, event number,
  category and map, e.g. main event 1 = `M010201` on map 0/1, matching trigger 1 in `trig_main.db`.
- `msglang/<lang>/<gender>/*.mpc`: the events' dialogue (see Dialogue).

### Writing an event scene
`scripts` replaces an event's script with one written as text (`examples/example-mayor-gift/mayor_gift.opal`):

```
actor_load(17)                         // Hamilton
msg_bank_load(9, 0)                    // sub5.mpc, where the scene's messages are
wait_loaded(0)
cam_pos(70.618f, 10.68f, 34.741f)
actor_pos(17, 67.98f, 32.687f)
msg(5600, 17, 0, 0, 1, 0)              // message 5600, spoken by 17
choice(5601, 5602, 0, -1f)             // question, answers (one per line)
!switch(0)
!case(0, yes)
...
yes:
give_item(125, 5)                      // 5 of item 125 into the rucksack
sys_msg(5606)                          // message without a speaker: "You got ...!"
```

One command per line, `//` comments, `label:` lines for `goto`/`case` targets. `1.5f` is a float
(tagged, as the game writes most), `~1.5f` an untagged float, `#5` a tagged integer. `build` checks
every command's argument count against the game's own scripts and shows an example when it differs,
and rejects commands 0x42-0x57: the debug setup scripts in `script/config` use them (e.g. 0x45, an
older give-item), but the retail game's handlers for them are empty, so they silently do nothing.
`python3 -c "from apmod import opal; print(opal.listing(opal.parse(open(PATH,'rb').read()), labels=True))"`
prints any game script in the same form.

A line `game_script(NAME, from, to)` stands for those statements of the game's own script (`to` not
included), read from your disc when the mod is built. With jumps in them, give a label prefix and a
label for jumps past the end: `game_script(LC_L000015, 0, 440, v, done)`. Use it to keep part of a scene:
a mod you share then contains only what you wrote, not the game's scene.

### Named events, flags and messages (recommended)
Instead of picking numbers, give names; the build picks free numbers, keeps them in
`mods/allocations.json` (so they stay the same on every build: saves remember events and flags by
number) and never hands one out twice, even after a mod is removed (`apmod/alloc.py`):

```json
"flags": ["greeted"],
"events": {"part2": {"script": "part2.opal", "trigger": {...},
                     "conditions": [{"flag": "@greeted", "is": 1}]}},
"messages": {"sub5.mpc": {"bye": "Goodbye!\n%k%"}}
```

and in the script `msg(@bye, 17, 0, 0, 1, 0)` / `set_flag(@greeted, #2)`. `@name` works anywhere in
the mod.json and in event scripts (not in comments). Where the numbers come from:

- **events**: 1373 empty slots in the event table (no script, trigger, conditions or message set):
  91 sub events, then 1271 love events (the unused tail of each candidate's block of 128 first), then
  11 main. The category only decides which `prm_*.epc` holds the conditions (the game merges all
  three trigger files into one table by event number), so a love-category slot works like any other.
- **flags**: 319-1215, which the game never uses.
- **message ids**: 28000 up, above every id on the disc (.mpc event messages; talk lines in .tak files
  are fixed at 0-511).
- Numbers any mod in the folder uses directly (including disabled mods) are skipped.
- **Event scripts** go into the developers' test scripts (`script/test/`, 183 files, all but
  `matsuzawa/`, which events 256-258 use); item models share the same pool.

`build` warns when two mods set the same message, and stops when two mods patch the same code bytes.
`examples/template-heart-chain` uses named events, flags and messages.

### Adding a new event
`events` adds an event in one of the game's empty event slots: main.dol's event table (0x80485160,
3322 x [category 0 main / 1 sub / 2 love, script file number, character variant]) has entries with no
script and no trigger, e.g. sub events 208-226. The build puts the script into a spare disc file,
points the table entry at it with a Riivolution memory patch, and adds the trigger and a condition
block (the game skips an event that has no block at all) (`examples/example-hamilton-errand`):

```
"events": {"208": {"script": "errand_1.opal",
                   "trigger": {"type": "map", "oneShot": 1, "nowMapCtg": 0, "nowMapId": 0,
                               "preMapCtg": 1, "preMapId": 0},
                   "conditions": []},
           "209": {"script": "errand_2.opal", "trigger": {...},
                   "conditions": [[0, 1000, -1, 0, 0, 1]]}}
```

- `oneShot: 1` makes an event play once: the game keeps a "seen" bit per event number.
- Events that share a script (`"script"` the same file in one mod) share one spare disc file.
- Character -10 and message bank -1 come from the event's entry in `event/varSet_*.db` (`chara0`, `msgPack`;
  `msg0_0` names the message set of lines -320 + n). A new event has none; add one with
  `"event_vars": {"loveW": {"893": {"chara0": 1, "msgPack": 40, "msg0_0": "RENA_L000015"}}}` (files `main`,
  `sub`, `loveM`, `loveW`; bank numbers as in `msg_bank_load`, e.g. 40 = `loveChild.mpc`).
- Story flags are bytes (save offset 280 + flag number, flags 0-4735). Scripts set them with
  `set_flag(flag, #value)`. Flags **319-1215** are used by no script, condition, flag table or code
  constant in the game, so mods can use them.
- Conditions (all must hold) can be written readably; `apmod/evtp.py` turns them into the game's form:

| condition | meaning |
|---|---|
| `{"flag": 1000, "is": 2}` | story flag 1000 is 2 |
| `{"world": "season", "is": "spring"}` | spring (or 0; summer 1, autumn 2, winter 3) |
| `{"world": "wind", ">=": "medium"}` | wind strength, as shown by the HUD windmill: `calm` 0, `light` 1, `medium` 2, `strong` 3 (0, 2 and 3 confirmed in-game) |
| `{"world": "weather_type", "is": "rain"}` | a rainy day: `fine` (sunny/fair/cloudy), `rain` (rain, thunderstorm, typhoon) or `snow` |
| `{"world": "weather", "is": "cloudy"}` | today's weather: `clear` 0, `sunny` 1, `cloudy` 2, `rain` 3, `thunderstorm` 4 (all but `clear` confirmed in-game), `typhoon` 5, `snow` 6, `heavy_snow` 7 (from the TV forecast order). Ordinary sunny days are 1; for "any sunny day" use `{"world": "weather", "<=": 1}` |
| `{"world": "hour", "<": 12}` | before noon; also `year`, `day` (1-28), `weekday` (0 = Sunday, 1 = Monday ... 6 = Saturday; the 1st, 8th, 15th and 22nd are Sundays), `money` |
| `{"chara": 17, ">=": 400}` | Hamilton's affection (character variable 1) at least 400, i.e. 4 hearts (100 points = 1 heart in the Friends menu; confirmed) |
| `{"item": 125, "count": 1}` | at least 1 Radish Seeds in the rucksack |
| `{"item": 1269, "where": "held"}` | holding the Blue Feather in your hands (`"either"`: held or in the rucksack) |

  Comparisons: `is`, `not`, `>`, `<`, `>=`, `<=`. The world and character variables are defined in
  `param/init/val*DataBase.dat` (type, min, max each; no names); the world ones above come from the
  day-advance code (0x8010B9E8), affection from the love events (Renee's need 200, 400, ... 1600).
- Festivals are a trigger setting: `"festival": "harmony_day"` plays the event only on that day
  (`flower` Spring 14, `animal` Spring 28, `firefly` Summer 7, `summer` Summer 17, `moon` Autumn 14,
  `harvest` Autumn 27, `harmony_day` Winter 5, `starry_night` Winter 11, `new_years` Winter 28,
  `circus` the 22nd of each season, `wedding`, `anniversary`, `baby_day`, `birthday`); `"any"` any
  of festivals 1-14, `"not_festival"` none of them, `"none"` no festival or special day at all.
  Seasons have 28 days. (From `festival.dat` and the check at 0x8012E15C.)
- Triggers: `"type": "map"` (entering a map, see trigger keys) or `"type": "talk"` with `"charaId"`
  (talking to that villager, optionally only on `mapCtg`/`mapId`). A talk event plays wherever you
  stand, so its script uses the talk camera instead of positions (`examples/example-hamilton-talk`):
  `cam_talk(0, 17)`, then `actor_turn_to(17, 0, ~0.6f, 1)` / `actor_turn_wait(17)`.
- Movement (`examples/example-hamilton-walk`): `actor_walk(17, x, z, 0)` starts Hamilton walking (mode 1
  glides the actor without a walking animation, keeping whatever motion is playing; the game has
  no run mode here) and the script goes straight on, so several actors and the
  camera can move at once; `actor_move_wait(17)` waits until he has arrived. `cam_move_pos(x, y, z,
  ~seconds, 1)` / `cam_move_dir(...)` glide the camera, `cam_move_wait(0)` waits for it.
  `cam_dir` is the direction from the point looked at back to the camera (so camera = point +
  distance x cam_dir). `actor_turn(17, 0f, angle, 0f, ~seconds)` turns to an angle,
  `actor_turn_to(17, 0, ~0.5f, 0)` toward another actor; `actor_turn_wait(17)` waits.
  Walking speed scales with distance (same walk animation, played faster for a longer move; tested
  with 2, 4.6 and 10 units), so a move takes roughly the same time however far it goes. For a slow,
  long walk, chain several short `actor_walk` + `actor_move_wait` legs.
- **Template:** `examples/template-heart-event` is a complete heart event to copy: a talk trigger with a
  time window, an affection condition (100 points per heart), the talk camera, a three-answer choice
  that raises or lowers affection and gives a gift, and a flag that records the answer for follow-up
  events. Its `heart.opal` marks every line to change with `CHANGE`.
- **Motions and effects in cutscenes** (a survey of all 1280 event scripts, then each one watched in
  the game, each played with a caption, 2026-11-22). The names are in `apmod/motions.py`.
  - `motion_load(actor, n)` (before `wait_loaded(0)`) loads, `actor_motion(actor, n, 1, 0, ~-1f, ~-1f)`
    plays motion n. Motions are files `cg/3d/chr/mot/MOCnn/mocnn0NNN.motma`, one folder per body type,
    so a number means the same move for everyone who shares a body. Some are one character's own:
    402-404 Hamilton's, 533/764/765 the Harvest Goddess's and Harvest King's, about 650-1000 Finn's.
  - Common ones (seen in the game): 0 stand, 141 stand talking, 147 explain with a hand out, 153 raise
    a hand (greeting), 152 bow, 814 deep bow, 154 shrug, 155 / 157 / 877 thinking (hand on chin, hand to
    head, arms folded), 161 hands to the face (surprised), 156 shy, 178 slump (sad), 182 cheer (arms up),
    19 sit on the ground, 143 hold out both hands, 815 wave, 166 receive an item. The rest:
    `apmod/motions.py`.
  - **Effects** (the marks over a character's head, and sparkles): `prop_load(#slot)` before
    `wait_loaded(0)` readies effect slot 0 or 1 (without it nothing shows), `cmd_28b(#slot, actor, 0)`
    puts the slot on a character, `cmd_28d(#slot, n, 1, -1, 0f, 0f, 0f)` plays effect n there
    (`prop_unload(#slot)` at the end). Seen in the game: 96 heart, 97 burst of hearts, 98 "..." bubble,
    99 skull bubble (gloom), 100 / 101 anger mark, 104 "!", 105 bigger "!", 106 "!" then "?", 108 Zzz,
    110 scribble bubble (confused), 111 sweat drop, 112 blush, 113 music note, 114 flash lines
    (startled), 116 twinkling stars, 117 clovers, 118 tear, 120 music notes; 17 / 19 / 21 item-get
    sparkles. (102, 107, 109, 115, 119, 822 and 823 showed nothing on Hamilton.)
  - **Handing over an item**, as the game's own scenes do it (120 scenes; `examples/template-heart-event`
    now does it): the jingle `sound?(211)`, an effect slot on the player `cmd_28b(#0, 0, 0)`, a sparkle
    `cmd_28d(#0, 19, 1, -1, 0f, 0f, 0f)` (or 17 / 21), the player's receive motion
    `actor_motion(0, 166, 1, 0, ~-1f, ~-1f)` (loaded with `motion_load(0, 166)`), then
    `give_item(item, count)` and usually a `sys_msg`. Finn plays his own hand-over, 787, alongside.
  - Faces (`actor_face(actor, n)`, 0-15, the same numbers emote presets use): 0 normal, 1 happy,
    2 troubled, 3 annoyed, 4 laughing, 6 upset, 7 angry, 10 / 11 shocked, 8 / 12 / 15 eyes closed
    (`apmod/motions.py`).
- Script commands for variables: `add_var(40, #500)` adds 500 G (world variable 40 = money; `set_var`
  sets), `add_chara_var(17, 1, #100)` adds 100 affection with Hamilton (`set_chara_var`, `sub_chara_var`).

### Gifts
Each item stores one gift value per villager (`item.dat`, 92 signed bytes per item after the
descriptions). Giving a villager an item adds that value to their affection (100 = one heart) and
picks their reaction:

| value | reaction (their talk file's message) |
|---|---|
| 9 to 30 | love (0; birthday 5) |
| 5 to 8 | like (1; birthday 6) |
| 0 to 4 | neutral thanks (2; birthday 7) |
| -1 to -3 | dislike (3; birthday 8) |
| -4 and below | hate (4; birthday 9) |

Birthdays add a bonus per reaction, a Harmony Day cake +10. In a mod, `"gifts"` sets values by villager
number (the talk-file numbers: 1 Renee, 2 Katie, 3 Maya, 4 Selena, 5 Pat ... 17 Hamilton ... 61, see
`talk/NPC_nnName.tak`):

```
"items": {"825": {"gifts": {"17": 20, "12": -5}}}
```

An item made with `copy_from` also copies the source item's gift values (before, new items stayed at 0,
neutral for everyone). Bytes 61-88 hold two more groups (4 and 24 entries, probably pets and animals),
not editable yet. main.dol: talk-gift code 0x801D5B90, affection added at 0x801D6BE4.

The value ranges in the table are exact (from the game's code, not yet tested at the edges): a value
above 30 or below -5 matches no reaction, so the villager says an everyday line instead. The value is
still added to their affection. Keep gift values between -5 and 30 to get a reaction line.

#### How villagers pick a line
Each talk file's DAT chunk has one entry per line (512): a chance from 0 to 100, and an expression or
animation number (Hamilton's gift lines use 33 to 37, from love to hate). When the game wants a line,
for a gift or for everyday chat, it rolls 1-100 and only uses the line if the roll is at or under its
chance; otherwise it moves on. Each line also has a "how often" rule (below). In the original game
every villager's gift lines are 100%, so gift reactions never vary; everyday chat uses lower chances
(Hamilton: line 34 at 70%, line 36 at 50%).

#### When villagers say each line
There's no trigger data: the talk code in main.dol (0x801D22D0-0x801DA700) picks line numbers itself,
the same numbers for every villager (`apmod/talk_triggers.py` has the full table; the Dialogue tab
shows it). A conversation is an opening line (greeting, 0x801D4D00) and a main line (0x801D470C),
which goes down a fixed list of checks and stops at the first line that passes:

| order | lines | when |
|---|---|---|
| greeting | 295-300, 302; spouse 366-371, 373 | by hour (6-8, 9-11, noon-2, 3-5, 6-9 pm, 10 pm+; nothing before 6 am); 302 / 238: you married someone else after romancing them; 373: spouse at affection 901-1,099. 3-5 pm reuses 297, so 298 is never said |
| 1 | 0-12, 15 | gifts (talking to them holding an item) |
| 2 | 13, 14 | you're carrying your pet / your baby |
| 3 | 152-184 | festivals: the day before, on the day, after it ends; Harmony Day cake (178, or 184 if your rucksack is full; 177 under 5 hearts); 182 you won a contest (%0x%) |
| 4 | 24-82 | **story progress**: each line between two main-story flags (1472 + N = main event N reached); at most two of these per villager per area visit |
| 5 | 278-283 | they worked for you today (character variable 15 = 5) |
| 6 | 183 | once ever (character variable 16), affection 300+, after main event 99 |
| 7 | 216-251 | not your spouse: 238 jilted, 216-220 hearts 0-4; 233-237 hearts 5-9+ when you could romance them (239 engaged, 227 wearing something they like), otherwise 221-225; 244-251 they're married (no children / baby / older child) |
| 8 | 261-270 | your spouse: (affection - 1,000) / 100 = 0-9+ |
| 9 | 303-306, 374-377 | outdoors, walking together: pet, a pet they like, your spouse, your child (%0x%) |
| 10 | 307-341 | everyday chat: family news when you're married (307-318), season and half-month (319-326), typhoon tomorrow (331), today's weather 6 am-4 pm (327-334), then 341, the catch-all |
| 11 | 378-412 | the same for your spouse (412 the catch-all) |

Lines with text but no trigger: 175, 226, 240, 245 (a married villager's pregnancy, at 0%), 298,
335-340, 406-411 (cut, or used by other code). Every other line is a placeholder holding just its
number, free for mods.

**How often** (one byte per line, main.dol 0x804A9F40, checked at 0x801D9FFC): 0 = once a day (the
bits at 0x805D3E60 are cleared each morning, 0x8012A910), 1 = **once per area visit** (bits at
0x805D4E60, cleared every map change, 0x8012611C), 255 = any time. The story-progress lines (24-82),
greetings and most closeness lines are once per area visit, which is why the same story line comes
back every time you meet the villager somewhere new. Decoded from the code, not yet confirmed in-game.

Change it with `talk_how_often`, by line number (it applies to that line in every villager's file):

```json
"talk_how_often": {"24": "day", "25": "day", "341": "visit", "13": "any"}
```

`"day"` once a day, `"visit"` once per area visit, `"any"` no limit. The build writes one-byte memory
patches to the table (checked against your main.dol's original byte), which the port applies at boot
and Riivolution applies in Dolphin. In the Dialogue tab: pick a talk line, set **How often**, or
"Same for the whole group" to set every line of a group at once (e.g. all story-progress lines to
once a day). Checked: the port writes all 54 patches of such a mod at boot; whether the lines then
come back only the next day is not yet tested in-game.

#### Your own talk rules (native port)
`talk_rules` make a villager say a talk line under your own conditions, Stardew-style: checked when
the game picks the main line, right after gifts and carried animals and before festivals, story lines
and everything else (or, with `"slot": "greeting"`, before the game's greetings). The first rule that
passes and wins its chance roll is said; otherwise the game goes on as usual.

```json
"messages": {"NPC_17Hrbl.tak": {"100": "Lovely evening, isn't it?%k%\n"}},
"flags": ["hamilton_evening"],
"talk_rules": [
  {"who": 17, "line": 100, "chance": 60, "how_often": "once", "flag": "@hamilton_evening",
   "conditions": [{"world": "hour", ">=": 18}, {"world": "season", "not": "winter"},
                  {"talk": "hearts", ">=": 2}, {"flag": 1515, "not": 0}]}
]
```

- `who`: a talk number (17 = Hamilton, from `NPC_17Hrbl.tak`), a list, or `"any"` (everyone; the line
  number is the same in every talk file, so give each villager's file its text).
- `line`: 0-511. The free placeholder lines (Dialogue tab: "Unused (free)") are the place for new
  lines; write their text with `messages`. The game's own lines work too.
- `chance` (default 100) and `how_often`: `"day"` (default), `"visit"`, `"any"`, or `"once"` (once
  ever, kept in a story flag: `"flag": "@name"` listed under the mod's `flags`). These are the rule's
  own; the line's chance and how-often table only matter when the game picks it itself.
- `conditions` (all must hold): `{"world": name or number, op: value}` (hour, season, weekday,
  weather, weather_type, day, year, map_category, map, money... names for seasons, weekdays and
  weather), `{"flag": n or "@name", op: v}` (main story: flag 1472 + N is non-zero once main event N
  is reached), `{"chara": n or "talker", "var": n, op: v}`, `{"talk": "hearts" | "affection" |
  "spouse" | "married" | "held_item", op: v}`. Ops: `is` (a value or a list: any of them), `not` (none
  of them), `>`, `<`, `>=`, `<=`. `"log": true` writes a line to the game's log when the rule fires.

The Dialogue tab edits them: pick a talk line, "Add a rule…" (who, greeting or main line, chance, how
often, hours, seasons, days, weather, hearts, spouse, married or single, story range, held item).
Lines with rules are grouped under "Your rules". `apmod.py build` checks the rules (`apmod/talk_rules.py`).

How it works: the port gives every mod with rules a Lua state running a built-in engine
(NWiiRecomp `nWiiRuntime/src/core/talk_rules.cpp`) that hooks the greeting picker (0x801D4D00) and
the festival check (0x801D8230, the first check after gifts) and writes the chosen line where the
talk code keeps it (0x806B3F90 / 0x806B3F94). `@names` come from `mods/allocations.json` (build once
after adding a flag). On loading a save the log lists each rule and whether it can fire right then
(or which condition blocks it). Dolphin can't run them.

Checked offscreen: the engine loads, resolves named flags and evaluates the conditions against the
save (an evening-only rule blocked at 6:40 am, a spring rule passing). Confirmed in-game (2026-11-23):
a greeting rule and a main-line rule for Hamilton were said in conversation.

The gift-related lines, the same numbers in every villager's talk file:

| line | when |
|---|---|
| 0-4 | love / like / neutral / dislike / hate |
| 5-9 | the same on their birthday (5-7 also add 8 affection) |
| 10 | you show them a Blue Feather (item 1269) |
| 11 | an item they can't accept |
| 12 | a Harmony Day cake on Harmony Day |
| 13, 14 | you bring your pet, your baby |
| 15 | a second gift on the same day ("I've received enough") |

**Expressions:** the second number of each line picks one of the speaker's **emote presets** in
`param/emote/emt.dat` (41 per character, 62 characters; `apmod/emt_dat.py`). A preset is a face, and
often a motion, an effect over the head and a sound; the game plays it while the line shows and
resets it afterwards (main.dol 0x801D2948 -> 0x800BD790; the table is loaded by file number at
0x80089FE0). Every villager's gift lines use 33-37 (love to hate: for Hamilton a happy face with a
burst of hearts, a heart, three music notes, gloom lines, blue broken hearts, each with its sound).
Presets differ per character; the mod manager's Dialogue tab lists each villager's with what they
do, and the face, motion and effect names are in `apmod/motions.py`. Change a line's expression with

```json
"talk_expressions": {"NPC_17Hrbl.tak": {"34": 10}}
```

`talk_chances` sets a line's chance in every language's copy of a talk file:

```json
"talk_chances": {"NPC_17Hrbl.tak": {"34": 100, "36": 0}}
```

main.dol: the talk code is 0x801D22D0-0x801DA700 (0x801D23CC runs a conversation; it loads the talk file
and the chance table at 0x805D3E58). "Already said" bits are 0x805D3E60 + villager × 64 (512 bits each).

### Schedules
`param/sche/SchA0000-0182.sca` hold each villager's day plans (`apmod/schedule.py`). Each file has 17
day types: `normal`, `normal_rain`, `day_off`, `day_off_rain`, then one per festival (`flower` ...
`new_years`, `circus_spring` ... `circus_winter`). `ScheCnd.scd` picks today's type: festivals first,
otherwise the villager's day off (Harmonica Town villagers Sunday, Flute Fields Wednesday, the Garmon
Mine district Thursday; a season's 1st, 8th, 15th and 22nd are Sundays) and whether it rains.
`conditional.dat` swaps in whole alternative files (SchA0064+) after story flags: e.g. Hamilton uses
SchA0020 only until main event 14 (flag 1486), then SchA0141 for the rest of the game, and married
villagers get their own files. Edit the file the villager actually uses (`"SchA0141"`); the build
notes when a villager-number key has later files.

A day is a list of steps; at each step's hour the villager walks to a named point on a map and stays:

```
"schedules": {"17": {"normal": [
  {"hour": 6,  "map": [1, 14], "point": "TG_HRBL_1ST", "behaviour": [-1, -1, -1]},
  {"hour": 9,  "map": [0, 0],  "point": "TG_TAO_00"},
  {"hour": 12, "map": [1, 14], "point": "TG_HRBL_1ST", "behaviour": [-1, -1, -1]}]}}
```

Keys are talk numbers (17 = Hamilton; the build translates them to file numbers) or a file name such as
`"SchA0141"`. Points must exist on that map: they are the routes in the map's info file
(`param/field/info/fld_info{4N}.pBin` for field map N, `param/ins/info/ins_infoNNN.pBin` for interiors;
`schedule.points()` lists them). `behaviour` (three numbers, default 0, 1, 2) is what the villager does
there; 11, 11, 11 is used at home, -1 x 3 by Hamilton at Town Hall.

Confirmed in-game: edited schedules take effect (Hamilton stood outside Town Hall all day), and the
day types are as listed (normal days Monday-Saturday, Sunday = his day off). Villagers move between
buildings freely, but only step outdoors through a door on that map (each outdoor point's route starts
at a door, `JP_...`): to visit the Church Grounds, go into the church first and come back out through it. Steps onto
your farm (field 0) did nothing for Hamilton: its points (`TG_PTN_00`, `TG_TAO_00`) are only used by
married villagers' schedules, so the farm probably only admits family.

`build` checks these rules and prints a warning (the build still goes ahead) when a step:
- goes outdoors from a building whose door has no route to the point. The warning names the building to
  step into first (`step into building 10 first`);
- moves between two outdoor points on one field that no route links;
- goes from one field straight to another, or onto the farm;
- names a point that doesn't exist on that field (festival days are skipped: their stalls come from
  the festival's own layout).

The game's own schedules pass the check on 1442 of their 1444 outdoor steps (the exceptions: one farm
step and one step with no route). Routes are stored in either direction and are used both ways. Each
map's door list is the first chunk of its `fld_info` file (`schedule.field_routes()`).

## Same-sex romance (`mods/same-sex-romance`)

Lets either player romance all 16 regular bachelors and bachelorettes and the four special candidates
(the Harvest Goddess, Witch Princess, Harvest King and Wizard). `mod.json` is generated from your own disc:
`python3 mods/same-sex-romance/make.py "../Animal Parade Files/DATA/files"`. What it changes:

- **Love events** (796: 672 of the regular sixteen, 124 of the special four) and **romance side events**
  (356: dates and invitations, the Witch Princess's and Wizard's 40 included) lose their player-gender
  gate (`attr`). Their text and characters come from `msgSet_loveM`/`loveW`, which the event table picks
  per candidate (field +8: 2 male candidate, 3 female candidate), not per player.
- **Rival events** (a candidate courting someone else, 3 each) stop once you've seen that candidate's
  first love event, so courting someone doesn't marry them off. In the native port they come back once
  you've married someone else, so the rival couples still get together and have children. The block is
  written as "first-love flag <= 0", which the game reads like "== 0" (flags are never negative);
  `romance.lua` hooks the condition checker (0x80130B68) and passes that one form when your spouse
  (world variable 76, -1 before the wedding) is someone other than that candidate. In Dolphin the block
  stays for good. Confirmed in-game (2026-11-25, set up by a test script): with Renee romanced, her
  rival visit plays when you're married to someone else, and not while you're single or married to her.
- **The 5-heart visit** (rival events 654-669: a candidate of your own gender comes to your farm and
  asks your advice about someone they like). All 16 share one script, `SC_S001213`, which `make.py`
  rewrites into `visit.opal` from your disc's own: the visitor names nobody (lines in
  `visit_lines.json`, messages 8000 + 20 × (k - 1) + n in `sub12.mpc`), and the choice gets a third
  answer. "Go for it!" (+30 affection, as the original) ends that candidate's love events and dates
  (flags 1184-1199) and clears their first-love flag so their rival scenes can play; "I don't think
  so..." (-30, as the original) and "I hope it's me..." (+50) keep the romance open and stop their
  rival marriage (flags 1200-1215, written "<= 0" like the first-love block, so in the native port it
  gives way once you're married to someone else). The visit plays while you're courting them, but not
  once you're engaged or married. In the original both answers only change affection and set a flag
  (4420 + k) that nothing reads. Confirmed in-game (2026-12-20).
- **Who-can-be-romanced checks**: three functions ask for the player's gender (world variable 35):
  romantic talk lines at 5+ hearts (0x801DA5BC; otherwise friendship lines 221-225), "jilted" lines
  (0x801DA2EC) and the calendar marker (0x8010F0B0). They get the candidate's side instead (1-8, the
  Goddess 52 and the Witch 59 → 0; 9-16, the King 60 and the Wizard 61 → 1; anyone else → the real
  gender; those two functions already list the special four, the calendar only ever the sixteen). In the native port that is `romance.lua`, a script (see
  "Scripts": two hooks, no code change); for Dolphin `make.py` also writes it as code patches (a 72-byte
  helper at 0x80005020 in padding after an exception vector, three redirected calls), marked
  `[dolphin]` so the port skips them. The menu's candidate table (0x804A7F20, 16 × villager, gender,
  data) gets gender 2 so everyone you've met is listed.

Confirmed in-game with a female player and Renee (2026-10-18): her first love event, romantic talk, and
the rival block. Seen in test runs (2026-12-18, female player): once Renee is at 9 hearts Mira comes by
to tell you about the Blue Feather, Renee and Selena pay their own visits, and the romantic-talk check
says yes for all twenty candidates (no for the other side with the mod off). Played in game
(2026-12-18, female player and Renee): the proposal, the engagement at the Town Hall and the wedding,
both of you in wedding dresses, and the first morning together. Not yet seen: married life past that,
and children.

**The family wish** (both the port and Dolphin; text all new, in `wish_lines.json`). The married
couple's "want kids?" talk (`LC_L000015`, a 6 o'clock event: it plays when you wake up) is shared by the
sixteen, the Witch Princess and the Wizard. `make.py` rewrites it into `wish.opal` from your disc's own.
It reads the player's gender (world variable 35, 0 male) with `cmd_123(slot, var)`, and the spouse's
side by comparing -10 with each villager (`cmd_347`). An opposite-sex couple gets the game's scene,
untouched. A same-sex couple's spouse asks about a family instead: "Not yet..." costs 50 affection, as
the original does. On a yes, Finn (only you see him) suggests the Goddess Tree and the talk ends with flag `wish_go`
set. A second event per spouse (`wish_go.opal`, slot 766 + 128 × (k - 1) + 126, "any" trigger at home)
plays as soon as you're back in control: it only fades out and moves you to the tree (`cmd_302(5)`
with `player_pos_after?`, as the story's own scenes do) with flag `wish_pending` set. Your spouse's
morning box lunch can come in between. Played in game (2026-12-21, female + Luna, with the test mod `test-family-wish`): the talk on waking, the lunch, Finn, and the wish at the tree. The move can't come
from the talk itself: a 6 o'clock event that moves you outdoors left the map white and unlit in game
(2026-12-21), and the game's own 6 o'clock events only ever move you home. At the tree one new event per spouse plays `wish_tree.opal`:
- The tree events sit in the last, unused slot of each spouse's block of 128 love events, 766 + 128 × (k - 1)
  + 127, 3067 for the Witch and 3321 for the Wizard. Each has a `varSet` entry naming the spouse as -10,
  and a map trigger for field 5 with the conditions `wish_pending` and spouse (world 76) = k.
- You walk up together (`cmd_26e(actor, x, z, 21, ~1f)`), your spouse asks who you picture and says what
  they'd give the child (`promise`), and you both wish with your eyes closed. The Goddess isn't there: she
  appears once you've walked away and thinks it over (motion 157), Finn beside her. The five sprites
  gather if the story has brought them back (flag 1574, from `M020801`), as `S000474` checks.
- You choose a boy, a girl, or "What about you?" (your spouse picks one like you), with `cmd_382(62,
  0, #g)` as the original. Then the game's own "wish made" flag of that spouse and the baby day
  (`cmd_319`) are set, so the baby day comes as in the game.
- Gill alone has one extra line: he almost hears Finn.
- **Each spouse's own lines**: `wish_lines.json` "spouses" (villager number, then "scene.line") replaces
  shared lines for that spouse; `make.py` writes the checks (`say(...)`). They are used when
  `use_spouse_lines` is true, or for one build with `--spouse-lines`. On since 2026-12-24.
- `wrap()` breaks a sentence too long for one box at the comma or "..." nearest its middle.
- `cam_move_wait(0)` never returned after a `cam_move_dir` alone (2026-12-24): the scenes `wait` instead.
- An extra `event_vars` entry past this mod's 54 left -10 unknown in every new event, which then waits forever
  on a black screen (2026-12-24): there seems to be a limit. Try a scene by swapping in its script for one the game
  already has an entry for.

The Harvest Goddess keeps her own scenes, at the tree. For a female player her "you choose" lines
(`loveGdss.mpc` 18388, 18396, 18397) no longer say the child takes after you. Seen in test runs
(2026-12-21, set up by a test mod, female + Luna, male + Gill, and male + Luna for the original): both
parts play, the wish flag and pregnancy are set, and male + Luna still gets the original scene.

**The baby arrives** (both the port and Dolphin; text all new, in `wish_lines.json` "arrival"). On the
baby day the birth (a 6 o'clock event) runs one of two shared scripts: `LG_L000016` for a wife (the
bachelorettes and the Witch Princess) and `LB_L000016` for a husband (the bachelors and the Wizard).
Each is replaced (`birth_g.opal`, `birth_b.opal`) by a script that asks your gender: an opposite-sex
couple gets the game's own clinic scene; a same-sex couple stays home, and the Harvest Goddess brings
the baby, staged as her own birth scene (`GDSS_L000016`).
- The game's own steps are kept: the naming screen (`cmd_3c2(2, -16)`), the "how will you raise
  them" choice (`cmd_30b(62, 0 or 3, 1)`), +100 affection, the child (`set_chara_var(62, 0, #1)`),
  `cmd_3a2(7, #0)`, `cmd_31a(0)`, the script's own flag (2014 or 2013), then 8 in the evening and home.
- The evening is a new event per spouse (`arrival_eve.opal`, slot 766 + 128 × (k - 1) + 125, "any"
  at home, flag `arrival_eve`; your spouse holds the baby, motions 184 and 609 as in `LB_L000016`), whose `varSet` entry copies the birth's (so `sys_msg(-303)` is the
  book message). It plays the evening lines and gives the Childcare Basics book (`cmd_30c(27)`).
- Seen in test runs (2026-12-21, female + Luna, the birth started at load by a test mod): both parts
  play, flag 2014 is set, and you have control at 20:00. In that converted test save the baby's name
  (`%0D%`) shows as garbage, in the game's own clinic scene too, and after the naming screen `%A%`
  shows the baby's name, so no line after naming uses `%A%`. Seen since (2026-12-24, offscreen,
  the reworked scenes): the wish with Luna, Gill, the Witch and the Wizard, the birth with Luna, Candace and
  Jin (`LB_L000016`), the evening with Luna, Gill and Owen. Not yet: Dolphin.

**The second child** (`use_second_child` in `wish_lines.json`, on since 2026-12-24; `--second-child` for one build). The game's second talk (`LC_L000029`: affection 1600, `[9, 6] == 2`, the first child's walk
event seen) and birth (`LG/LB_L000030`, flag 2031) are separate scripts, replaced the same way by `wish2.opal` and
`birth2_*.opal`. Off, a same-sex couple gets the game's own: a short talk, then the clinic.
- The first child (character 62) comes along if they're grown (`cmd_383(slot, 62, 5)` = 4, else the
  game's own scene plays); the baby is 63. "What about you?" gives the opposite of the first child, as the game does.
- The way to the tree, the tree and the evening reuse the first child's events, because of the `event_vars` limit:
  their scripts branch on flag `second_child` (`either()` in `make.py`).
- The first child's moves: 979 walk, 166 jump for joy, 400 wave, 156 wish, 161 surprised, 141 talk.
- Each spouse's own lines are under `spouses2` in `wish_lines.json` (`use_second_spouse_lines`, on since 2026-12-24;
  `--second-spouse-lines` for one build). They work like `spouses`: anything not listed uses the shared line.
- After the naming screen `%A%` shows the baby's name here too. `cmd_28e(#slot)` stops an effect.
- Seen in test runs (2026-12-24, offscreen): everything with Luna, the talk with the Witch, the tree with
  Owen, Julius and the Wizard, baby day and the evening with Gill, Calvin and Candace, all the answers, the game's own
  talk for male + Luna. Not yet: Dolphin.

**The wedding photo** (native port, `romance.lua`): the regular weddings (`LG_L000007`, `LB_L000007`)
put you and your spouse on one spot (x 88.8) for the group photo, and the photo pose moves a bride and
a groom apart from there - two brides or two grooms the same way, so one stood inside the other and
the photo showed only one of you. For a same-gender couple the script command that places an actor
(`0x86`, 0x80207C38) puts you 0.45 to the right and your spouse 0.45 to the left; the game's own
couples are left as they are. The special four's weddings have no group photo. In Dolphin the photo
still shows one of you.


**Moves of your part** (native port, `romance.lua`): a motion number names a different file for each
body type (`cg/3d/chr/mot/MOCnn/mocnn0NNN.motma`), and the player moves with the body of their own
gender: a girl MOC02, as the girl candidates; a boy MOC03, as the boy candidates (seen in the file log,
`NWII_FILELOG=1`, with world variable 35 set either way). Six moves the romance scenes give the player
are made for one part only, and the other body has a standing pose under that number (or, for 571, a
long walk no scene uses): 570 the bride's walk down the aisle, 608 the bride's move at the altar, 571 the
groom's turn with a hand held out, 572 each one's half of taking arms (both bodies, different moves),
313 a reaction in the scenes with a boy (proposals, weddings and married scenes of `LB`, `GOD`, `WIZD`)
and 386 one in the scenes with a girl (`LG`, `GDSS`, `WICH`). Wedding scripts that use them: the
regular two (`LG_L000007`, `LB_L000007`: 570-572, 608), the Witch Princess's (571, 572), the Wizard's
(572, 608), the Harvest King's (`GOD_L000007`: 313, 608) and the Harvest Goddess's (`GDSS_L000007`: 386).
So a girl in the groom's place walked off her mark and took arms as a bride, a boy as the bride slid
down the aisle standing still, and in the special four's weddings a gesture was a standing pose.
In romance events (event category 2: 0x8021543C starts event r3, the event table 0x80485160 gives the
category) with a candidate of your own gender, `romance.lua` gives the player the body of their part
for those six motions: 0x800F16F8 (a character's model handle -> body type, 2 or 3) is hooked at the
24 calls that ask on a motion's behalf, each listed with the registers that hold the character
(+1416: 0 is you) and the motion (or +1412, the one playing, and +1516, the one being timed). The
scene's candidate is the script's actor -10 (0x805DEEC0, as the script commands look it up), or for
the special four, who are named in their scripts, your fiance(e) or spouse. The game then loads and
plays the other body's files. Seen in test runs (2026-12-20; a male player by setting world variable 35
to 0 in a test script): a girl marrying Luna, the Harvest Goddess or the Witch Princess and a boy
marrying Gill, the Harvest King or the Wizard each load the other body's files for these moves, and
the regular weddings load the same files as the game's own (a girl marrying Gill). Answering every
body question for you during the wedding instead left the church black for a girl. Proposals use 313
and 386 the same way and are covered by the same rule, not watched. In Dolphin the moves stay as they
were.

What's known about those: the proposal scripts are per side of the candidate (`love/loveGirl/LG_L000005`,
`love/loveBoy/LB_L000005`, and the special four's own) and treat the player only as "the player"; none
of the code on the way asks for the player's gender (the engagement, script command `0x312` →
0x8021AF5C: the wedding day on the calendar, world variables 78 engaged and 190 partner; the spouse,
0x80107864: world variable 76). Every wedding script dresses the player by the player's own gender
(`cmd_123(0, 35)`, then outfit 156 or 295), so two brides or two grooms each wear their own. The
proposal only starts from talking to the candidate (its script waits for the conversation), with
affection 900, their last heart event's flag (Renee: 2067), the Blue Feather held, house level 1+
(world variable 85, 0-4) and not being engaged. `mods/test-same-sex-proposal` (disabled) sets that up
on a save you don't mind changing: see its `test.lua`.

**What villagers call your spouse** (native port, `romance.lua`): `param_la/<language>/<gender>/chara/
ptnrCallName_W.stb` (wife) or `_M` (husband) holds, per villager, your spouse's name and, for their
own family, a family word or nickname ("Sis", "Sir", "Child"...); your children (entries 62, 63) say
"Mother" or "Father". `ptnrCallBlood.db` lists who is family to whom (`ptnrCallW`: the bachelorettes'
families, `ptnrCallM`: the bachelors'). The game picked both by your gender; the script picks them by
your spouse (or fiancé): the name set when a save is loaded (0x801D08AC, from 0x801CCF98), the family
list when a name is looked up (0x801D0E50). The names villagers call you by (`pcCallName`) stay by your
own gender. The game only loads the name set with a save, so when you get engaged or married to
someone on the other side, the script swaps it at the next map change or game hour: it unloads the
set as the game does when leaving play (0x801D0CEC) and loads the other the way 0x801D08AC does, with
the file read by `game.read_disc_file` (its path from the game's own lookup, 0x800507F4, so in your
game's language). Seen working in test runs: the wife names chosen at load for a girl married to a
woman, and swapped in after a test marriage mid-game (the game kept running normally); the family
words and the children's lines themselves haven't been seen in game yet.

## Player looks

The new-game screen offers four fixed looks (boy A, girl A, girl B,
boy B): world variable 35 is the gender, 32 the look (0/1), 34 the outfit (0-26). Each look is 27
complete models in `cg/3d/chr/model/PCC` (boy A 0-26, girl A 27-53, boy B 121-147, girl B 148-174;
54 is a baby, 175 a child), each one figure (face, hair, body and clothes meshes) with a 512x512
`T_Body` texture holding skin, hair, eyes and clothes, and a 256x256 sheet of eye/brow/mouth
expressions. So changing a look means repainting the same parts of 27 textures.

A proof-of-concept recolour (not included; an in-game character customisation mod is planned instead)
did that for hair and eyes, from the player's disc. What it painted:

- the 27 body textures: hair found from the hair mesh's own texture area plus darker hair-colored
  pixels in the face corner (the hairline and the hair behind the neck are painted on the face mesh),
  keeping each pixel's shading; the painted eye's iris (the non-skin blob in the eye area, minus lash
  line and eye-white) gets the eye color by a hue swap that keeps highlights white;
- the 27 expression sheets: the three open-eye tiles (top-left, next to it, below it);
- the map marker (`cg/2d/face_icon/pc/icon_CHR_001-004.tpl`, 48x48, one per look);
- the HUD bust (`cg/2d/lyt/menu_FLD_000a-d.arc`, image `FLD_000?_PC.tpl`: 4 expressions; a boy A,
  b boy B, c girl A, d girl B) and the save/load screen (`menu_OTHR_001a.arc`, `OTHR_001_PC.tpl`: the four
  looks side by side). The 2D pictures use eye boxes measured by hand.

Mods replace standalone 2D images with `"images": {"path.tpl": "file.png"}` and images inside layout
archives with `"archive_images": {"cg/2d/lyt/x.arc": {"name.tpl": "file.png"}}` (every language's copy
in `cg_la/2d/*/*/lyt` is patched too; the image keeps its size and format, `apmod/u8.py`).

Skin tone: the native port's Character tab (below).

**In the native port: the Character tab.** The in-game menu's Character tab sets the player's hair and
eye colours (swatches, or hue, saturation and brightness sliders) and skin tone (a tone from light to
deep and a warmth), painted live onto every texture above, the game's own and HD pack replacements
alike (an HD texture gets the mask scaled up, its soft edge decided by the HD picture's own texels).
Skin keeps its shading and blush: each texel's lightness is scaled by the new tone's over the old skin's,
and its colour keeps its difference from the old skin's (CIE Lab). The colours belong to the save: the
game writes them beside the save slot as `s000N.sv.look` when it saves, reads them when it loads the
slot, and a new game starts without. World variable 35 is 1 for a girl (32: 0 look A, 1 look B).

Where the hair, eyes and skin are comes from masks: PNGs with red = hair, green = iris, blue = skin
(0-255, together at most 255), one per texture and look. `looks-masks/` beside `apmod.py` holds the ones
that come with the port, made from cleaned copies of the textures and fixed by hand; they're shapes only,
no picture. Without them, `apmod.py looks-masks GAME_FILES OUT_DIR [--clean DIR]` makes them from your
own copy of the game (`apmod/looks.py`, numpy and Pillow only): the port runs it in the background the
first time colours are used (about a minute) and keeps the result in `~/.cache/nwii-animal-parade/looks`.
The game's textures are block-compressed, which makes the masks' edges lumpy; `[looks] clean_textures`
in the config can point at cleaned copies of the player textures (`PCCnnn_cmp/tex1_*.png`, as Dolphin
dumps them) to find them on instead. The 2D pictures' skin is the roughest (small, cel-shaded, clothes
of similar colours).

Fixing a mask by hand: copy it into `~/.local/share/nwii-animal-parade/looks-edits` (`[looks] edits`
in the config) under the same name and paint it (at the texture's size, or at an HD texture's for finer
edges). Masks there win and are never made again; the Character tab's "Reload edited masks" shows an
edit without restarting.

All of a look's outfits share one head: the face, ears and hair sit in the same place on every outfit's
body texture, and the expression sheet is the same picture in all of them. So a fix there only needs
making once: `apmod.py looks-spread MASK... [--out DIR]` copies it from the mask(s) you edited to the
same look's other outfits (from a body texture, only the head area, from `shared-<look>.png` beside the
masks; an expression sheet whole). The results go beside the edited mask unless `--out` says otherwise,
and masks they replace are kept in `spread-backup/` there. The resting face's eyebrows are on the body
texture; the expression sheet's brows only show while the player pulls a face.

**The children's skin** (Character tab, "Children's skin"): the game's own, the player's, their other
parent's, or a mix of the two (`kids` and `kidsmix`, 0-100, in `s000N.sv.look`). Only the skin changes;
hair and eye colours stay the game's, which gives a child its other parent's.

`param/chara/ChDL_Chd.cd6` says how children look: 4 types x 5 growth stages (model ids; the baby is
shared), the type picked by gender and by which child it is (first or second), so two boys never look the
same; then 22 (parent, gender) pairs whose place in the list is the version (`tcNN`) of the child's textures:
0 and 1 the player, 2-17 villagers 1-16, 18 the Harvest King, 19 the Goddess, 20 the Wizard, 21 the
Witch. Both the head's (hair colour) and the expression sheet's (eye colour) are the spouse's
(0x8010AC60 makes a child: `(62 or 63, gender)`; 0x8010AF68 sets its stage: `(62 or 63, 0-4)`). The four
weights per spouse at the end pick something else about the child, probably its personality.

- Textures: `cg/3d/chr/tex/<BABY|LITB|LITG|BOYA|BOYB|GIRLA|GIRLB>/`: `_head_tcNN` (face, hands, legs, hair),
  `_facial_tcNN` (expressions) and the outfits' bodies, and the map markers `cg/2d/face_icon/child`.
- Masks: 31 (`child_*.png` in `looks-masks/`, blue = skin, green = iris), made by `apmod/looks_children.py`; `apmod.py
  looks-masks GAME_FILES looks-masks --children [--clean DIR]` makes only them again. All versions of a texture
  have the same skin, so one mask does for all, and what differs between them is exactly the hair or iris.
  Bare skin shows on five of each girl's outfits, on none of the boys'. Hand edits work as above.
- **One gold eye** (`kidseye 1`; only married to the Wizard): his face sheet has a row of eyes for each side
  (green left, gold right), his children's one set for both, though their map markers show his two
  colours. The port paints a second copy of their sheet, its irises changed the way his right eye differs from
  his left (`odd_eyes` in `index.json`, measured from his model: hue, and saturation and value as ratios),
  and draws the right eye from it: `M_EyeR`'s triangles run the other way round in the texture than
  `M_EyeL`'s, on all 11 children's models. The irises are the masks' green (`child_*_facial.png`).
- The skins' colours (every spouse's, the four looks', the children's) are measured the same way, on the lit
  part of the face, so a child given a parent's skin shows that parent's colour.
- Only the versions of the player's own spouse are painted. The villagers' babies (`SET101`-`108` and some
  house interiors) wear the same heads and sheets of other versions, but some borrow the sheet of someone who
  isn't their parent: Selena's, Anissa's, and Candace's and Luna's (who share one). Married to one of
  those four, the baby's sheet is left alone while such a baby is on screen.

## Unlimited barn animal kinds (`mods/unlimited-barn-types`)

Removes "You can only have 3 types of animals in your barn at one time": you can keep cattle,
horses, sheep, goats and ostriches all at once (coop animals were never limited). The barn's space
is unchanged, so a full barn is still full, and the shop's money check stays. One code change: the
kind counter at 0x80097B30 always answers "fits" (`li r3,1; blr`). It is used by the animal
shop's check (0x800979D0, reason 3 of the buy check 0x801B4660) and by the incubator when an
ostrich egg hatches (0x80098888). Being a code change, it is built into the port (translate again
and rebuild after changing it; the release's launcher does that itself at the next start). In Dolphin it works through the Riivolution patch like any other
mod. Confirmed in game.

## Reading the game's code (Ghidra)

For finding out how the game does something, not needed for writing mods. Needs Ghidra 12.1.2
(`sudo pacman -S ghidra` on Arch/CachyOS) and the GameCube loader extension
([Cuyler36/Ghidra-GameCube-Loader](https://github.com/Cuyler36/Ghidra-GameCube-Loader), the Ghidra 12.1 build,
with `version=` in its `extension.properties` set to `12.1.2`) unzipped into
`~/.config/ghidra/ghidra_12.1.2_DEV/Extensions/`. It adds the Wii's processor (`PowerPC:BE:32:Gekko_Broadway`);
compile it once with `/opt/ghidra/support/sleigh .../data/languages/ppc_gekko_broadway.slaspec`.

```bash
python3 tools/dol2elf.py        # main.dol -> ghidra/main.elf
/opt/ghidra/support/analyzeHeadless ghidra AnimalParade -import ghidra/main.elf -overwrite -processor PowerPC:BE:32:Gekko_Broadway -cspec default -scriptPath tools/ghidra_scripts -preScript APSetup.java
tools/ghidra.sh 8020bd38 801d6be4    # decompile the functions at these addresses, with their callers
```

Analysis takes about a minute. `APSetup.java` sets the small-data registers (r2 = 0x806BCE60,
r13 = 0x806BA620) so globals resolve. The `ghidra/` folder holds the game's code: keep it local, never
share it. The project opens in Ghidra's window too (File → Open Project → `ghidra/AnimalParade.gpr`), but close
the window before running `tools/ghidra.sh`, because a project can only be open once.
Script command handlers get their arguments through r6 (Ghidra shows it as `in_r6`).

## Status / next up
- [x] item table: names, descriptions, core stats
- [x] shops: stock, prices, seasons, dialogue
- [x] confirmed in-game: shop price + description edits, item ship price (2026-10-13)
- [x] new item in a free slot: works (2026-10-13)
- [x] adding entries to shops, including new items (2026-10-13)
- [x] cooking recipes: format decoded, round-trips, patchable (2026-10-13)
- [x] new recipe in an unused slot cooks correctly (2026-10-13)
- [x] new recipe shows in its utensil's recipe list once its recipe is bought (2026-10-13); the page's
  picture comes from the dish's `model_ref`
- [x] new recipes learned by cooking them, via `ecp_rgst.dat` registration (2026-10-14)
- [x] crops: seasons, growth time, regrow, harvests decoded and patchable (2026-10-14)
- [x] crop edits confirmed in-game: harvest items and regrowing (2026-10-14)
- [x] crop → field model table decoded; `models` editable, confirmed in-game (2026-10-14)
- [x] brand-new crops (rows 19, 55-73): plant, grow, show, water and harvest, confirmed in-game with Radish (2026-10-14)
- [x] new field models added to the season archives (`crop_models`; radish models 300-304), confirmed in-game (2026-10-14)
- [x] bookshelf item-list pages decoded; new Crop List page for the radish via `item_pages`, confirmed in-game with no shift in other lists (2026-10-14)
- [x] item model table decoded (`model_ref` → group + file); new item models via `item_models` in spare disc files, confirmed in-game with the radish (2026-10-14)
- [x] foraging and mine tables decoded and patchable (2026-10-14)
- [x] forage tables (mushroom and herb spots) and mine ore weights (exclusive Rare Ore test) confirmed in-game (2026-10-14)
- [x] mine `rock_trap` = gas-trap chance, confirmed in-game (2026-10-14)
- [x] mine floor numbering (Upper Mines stored top-down) and mole / Pearl / Black Pearl flags, matched to known floors (2026-10-14)
- [x] mine pitfalls / water jets per floor, confirmed in-game (2026-10-14)
- [x] mine floor record decoded from main.dol and confirmed in-game: field rocks, pickups, pitfall/water-jet distance, trap slots 1-2, darkness, map size (2026-10-14)
- [x] all twelve trap slots identified in-game (2026-10-14)
- [ ] mine `visit_chance`, `unknown_18`, `unknown_c2`; how trap slots 3 and 4 differ
- [ ] forage spot min/max
- [x] dialogue files decoded: `.mpc` event text and `.tak` NPC talk, editable via `messages`, confirmed in-game (Renee's gift line, window sized correctly; 2026-10-14)
- [x] event system mapped: text triggers, script viewer list, OPAL scripts and command table located (2026-10-14)
- [x] text tables (`.db`) read/written byte-identically; `event_triggers` and `event_conditions` editing, confirmed in-game: the mayor's Harmony Day visit (sub event 349) made to play every time you leave the house (2026-10-16). Main-story events stay gated by story flags
- [x] villager schedules (`schedules`): confirmed in-game (2026-10-17): day types, days off by area, multi-step days, a new Church Grounds visit (in through the church, out its door); farm visits by non-family don't happen
- [x] gift values per villager (`gifts`): confirmed in-game, Apple Pie at 100 for Hamilton gave his top reaction and a full heart (2026-10-17)
- [x] weather and festival conditions confirmed in-game (2026-10-17): festival day, sunny (code 1), cloudy, rain, thunderstorm; clear (0), typhoon and snow codes not seen yet; wind strength = world variable 7, confirmed in-game
- [x] template heart event (`template-heart-event`, sub event 213): talk trigger with time window, 2-heart condition, three-answer choice, +1 heart with gift and -1 heart confirmed in-game (2026-10-16)
- [x] movement: walking and camera glides confirmed in-game (`example-hamilton-walk`, 2026-10-16); mode 1 = glide without walk animation
- [x] talk-triggered events and readable conditions, confirmed in-game with `example-hamilton-talk`: talk trigger, talk camera, item in rucksack, hour, money via `add_var` (2026-10-16); `add_chara_var(17, 1, #100)` = +1 heart in the Friends menu, confirmed (2026-10-16)
- [x] new events in empty slots (`events`, `example-hamilton-errand`): oneShot and a flag-gated follow-up, confirmed in-game (2026-10-16)
- [x] OPAL scripts: format, VM, command table, ~60 commands named, text assembler; new scene `example-mayor-gift` confirmed in-game: dialogue, choice and `give_item` (0x306); a full rucksack gets the game's own throw-away screen after the event (2026-10-16)
- [ ] remaining OPAL commands
- [x] named events/flags/messages + allocations.json, 1373 event slots, 183 spare script files, clash checks; confirmed in-game 2026-10-19 (love-category slot 847, named sub event 280, flag 319, message ids 28000+)
- [x] heart event chain template (`examples/template-heart-chain`): confirmed in-game 2026-10-19 (parts 1, 2 "yes" with seeds, 3 with Apple Pie; the "not now" version untested)
- [x] player hair recolor (proof of concept, not included): confirmed in-game 2026-10-19 (girl A blonde on character select, girl B black in play); eyes, map marker, HUD bust and save screen confirmed in-game 2026-10-19 (small pale shine band can remain in 2D hair); skin not yet
- [x] same-sex romance: love events, romantic talk, rival block confirmed (2026-10-18), rival events return after marrying someone else (port, 2026-11-25); proposal and wedding played (2026-12-18), wedding photo and the wedding moves fixed in the port (2026-12-20); reworded 5-heart visit played (2026-12-20); the family wish at the Goddess Tree played (2026-12-21); both babies' arrivals and the second wish seen in test runs only
- [x] `.tak` DAT chunk decoded (line chances, via Ghidra); `talk_chances` confirmed in-game (2026-10-18: Hamilton gave no gift reaction with lines 0-4 at 0%, line 15 still played)
- [x] custom talk rules (`talk_rules`, native port): greeting rule and main-line rule confirmed in-game (2026-11-23)
- [x] models: meshes, materials, textures, node placement decoded; OBJ export for 1,657 of 1,697 files (2026-10-14)
- [x] models: glTF (.glb) export with names, vertex colors, transparency, glows, season/hour view (2026-10-14)
- [x] models: renaming material tags via `model_names` (light hours confirmed in-game, 2026-10-14)
- [x] models: importing edited meshes from glTF (`models` in mod.json; static meshes), confirmed in-game (2026-10-14)
- [x] models: texture import from PNG (`textures` in mod.json; CMPR/I4/I8/RGBA8 encoders), confirmed in-game incl. a size change (2026-10-14)
- [x] models: the little-endian FMES layout (40 files), export only
- [x] models: skeletons and skin weights (characters export rigged)
- [x] models: animations (motions and motion packs) export
- [x] models: expressions (UVM chunks): decoded, listed and previewed, exported with --face
- [x] models: animation speed: 30 frames a second (motion lengths; see Animations)
- [ ] models: skinned-mesh import; importing into little-endian models
