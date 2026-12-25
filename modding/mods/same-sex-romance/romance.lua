-- Same-sex romance: the part that used to be code patches. The game asks "is the player a boy or a
-- girl?" in a few places to decide who can be romanced; here those places get the candidate's side
-- of the romance list instead, so every regular bachelor and bachelorette works for either player.
-- (Data changes - love event triggers, the menu's candidate list - are in mod.json, made by make.py.)

local PLAYER_GENDER = 0x801071A8  -- returns the player's gender: 0 or 1
local WORLD_VAR = 0x80110148      -- returns world variable r3

-- the candidate's side: Renee-Luna (villagers 1-8), the Harvest Goddess (52) and the Witch Princess
-- (59) 0; Gil-Calvin (9-16), the Harvest King (60) and the Wizard (61) 1; nil for anyone else
local function side(villager)
  if (villager >= 1 and villager <= 8) or villager == 52 or villager == 59 then return 0 end
  if (villager >= 9 and villager <= 16) or villager == 60 or villager == 61 then return 1 end
end

-- where the game asks, by return address (the instruction after the call), and the register that
-- holds the villager it's asking about
local asks_gender = {
  [0x801DA304] = 31,  -- 0x801DA2EC: per-candidate "jilted" flag lines
  [0x801DA5F4] = 31,  -- 0x801DA5BC: romantic lines at 5+ hearts
  [0x801D0F20] = 29,  -- 0x801D0E50: your spouse's name as a villager says it - their own family use
                      --   a family word (ptnrCallBlood.db: one list for wives' families, one for
                      --   husbands'); r29 is your spouse
}
local asks_var = {
  [0x8010F0D0] = "calendar marker",         -- 0x8010F0B0: calendar marker for candidates
}

-- only on the disc these addresses come from (USA RBIEE9): each site must be a call to the function
local function calls(site, target)
  local w = game.read32(site)
  return w == (0x48000001 | ((target - site) & 0x3FFFFFC))
end
for ret in pairs(asks_gender) do assert(calls(ret - 4, PLAYER_GENDER), "not the USA disc?") end
for ret in pairs(asks_var) do assert(calls(ret - 4, WORLD_VAR), "not the USA disc?") end

local function keys(t)
  local out = {}
  for k in pairs(t) do out[#out + 1] = k end
  return out
end

-- (the lists of callers keep the hooks from running on the game's other calls - thousands a second)
game.hook(PLAYER_GENDER, function(ctx) return side(ctx.r[asks_gender[ctx.lr]]) end, keys(asks_gender))
game.hook(WORLD_VAR, function(ctx) return side(ctx.r[31]) end, keys(asks_var))

-- Rival events (a candidate courting someone else) are blocked once you've seen that candidate's
-- first love event, so courting them doesn't marry them off. mod.json writes that block as "the
-- first-love flag <= 0", which the game reads like "== 0"; here it also lets the event through once
-- you're married to someone else, so the rival couples still get together (and have children).
local CONDITION = 0x80130B68   -- one event condition: r4 kind, r5 a, r6 b, r7 compare, r8 value
local SPOUSE = 76              -- world variable: your spouse's villager number, -1 before the wedding
local FIRST_LOVE = {           -- each candidate's first love event flag -> the candidate (make.py checks these)
  [2062] = 1, [2334] = 2, [2388] = 3, [2442] = 4, [2496] = 5, [2550] = 6, [2604] = 7, [2658] = 8,
  [2712] = 9, [2766] = 10, [2820] = 11, [2874] = 12, [2928] = 13, [2982] = 14, [3036] = 15, [3090] = 16,
}
-- each candidate's "no rival marriage" flag -> the candidate: set when you answer "I don't think so..."
-- or "I hope it's me..." at their 5-heart visit (make.py checks these; the rival events carry it the
-- same way, as "<= 0", so it also gives way once you're married to someone else)
local RIVAL_STOP = {
  [1200] = 1, [1201] = 2, [1202] = 3, [1203] = 4, [1204] = 5, [1205] = 6, [1206] = 7, [1207] = 8,
  [1208] = 9, [1209] = 10, [1210] = 11, [1211] = 12, [1212] = 13, [1213] = 14, [1214] = 15, [1215] = 16,
}
-- the condition checker's three calls (0x80130DA8, the loop over an event's conditions)
local from_event_check = {0x80130E98, 0x80130EC8, 0x80130EF4}
for _, ret in ipairs(from_event_check) do assert(calls(ret - 4, CONDITION), "not the USA disc?") end

game.hook(CONDITION, function(ctx)
  local r = ctx.r
  -- story flag (kind 0), compared "<=" (5) with 0: only the rival block uses that form
  if r[4] ~= 0 or r[7] ~= 5 or r[8] ~= 0 then return nil end
  local candidate = FIRST_LOVE[r[5]] or RIVAL_STOP[r[5]]
  if candidate == nil then return nil end
  if game.flag(r[5]) == 0 then return 1 end           -- never romanced them (or no answer yet): as before
  local spouse = game.s32(game.world(SPOUSE))
  if spouse ~= -1 and spouse ~= candidate then return 1 end  -- married to someone else
  return 0                                             -- romancing them, or married to them
end, from_event_check)

-- What villagers call your spouse (param_la/<language>/<gender>/chara/ptnrCallName_W.stb for a wife,
-- _M for a husband: your children's "Mama" or "Papa", and so on) is loaded with a save, picked by your
-- gender (0x801D08AC: r3 0 = the wife names, 1 = the husband names). Here it's picked by your spouse
-- (or the one you're engaged to); the names villagers call you by (pcCallName, loaded just before)
-- stay by your own gender.
local SPOUSE_NAMES = 0x801D08AC
local FROM_SAVE_LOAD = 0x801CCFB8   -- (0x801CCF98, called with your gender when a save is loaded)
assert(calls(FROM_SAVE_LOAD - 4, SPOUSE_NAMES), "not the USA disc?")
local ENGAGED, PARTNER = 78, 190    -- world variables: 1 once engaged; who to
local function spouse_or_fiance()
  local s = game.s32(game.world(SPOUSE))
  if s == -1 and game.s32(game.world(ENGAGED)) == 1 then s = game.s32(game.world(PARTNER)) end
  return s
end
local loaded_side = nil   -- the set loaded now (0 wife names, 1 husband names)
game.hook(SPOUSE_NAMES, function(ctx)
  local s = side(spouse_or_fiance())
  if s ~= nil then ctx.r[3] = s end
  loaded_side = ctx.r[3]
  return nil   -- (the game's own loader goes on, with the choice changed)
end, {FROM_SAVE_LOAD})

-- The game loads the set only with a save, so after an engagement or a wedding to someone on the
-- other side, it's swapped right away (native port only: game.call). Unloaded as the game does when
-- leaving play (0x801D0CEC: 0x801CB738 empties the table at 0x805D3DC4, 0x801627D4 frees the file,
-- the pointer at r13-0x66B8 is cleared), then loaded the way 0x801D08AC does: 0x800F52CC (memory from
-- 0x80162688, the disc read, then 0x8007083C), the pointer kept, 0x801CB788 fills the table. The disc
-- read is game.read_disc_file, which doesn't wait for the drive; the file's path (in your game's
-- language) is the one the game's own size lookup 0x800507F4 builds at 0x804DF618.
local NAMES_TABLE, NAMES_FILE = 0x805D3DC4, 0x806BA620 - 0x66B8
local CLEAR_TABLE, FREE = 0x801CB738, 0x801627D4
local ALLOC, LOADED, SET_TABLE = 0x80162688, 0x8007083C, 0x801CB788
local FILE_SIZE, FILE_PATH = 0x800507F4, 0x804DF618
local ALLOC_SOURCE, ALLOC_LINE = 0x803DE230, 0x6A   -- (the loader's own debug note for the allocation)
local NAME_FILES = {[0] = 14994, [1] = 14993}       -- ptnrCallName_W.stb, ptnrCallName_M.stb
for site, target in pairs({[0x801D08E0] = 0x800F52CC, [0x801D08F4] = SET_TABLE, [0x800F52F4] = FILE_SIZE, [0x800F5314] = ALLOC,
                           [0x800F5334] = LOADED, [0x801D0E14] = CLEAR_TABLE, [0x801D0E28] = FREE}) do
  assert(calls(site, target), "not the USA disc?")
end
local function refresh_names()
  local want = side(spouse_or_fiance())
  if want == nil or loaded_side == nil or want == loaded_side or not game.call then return end
  -- find the file first (the game's lookup: its size, rounded up to 32 bytes, and its path)
  local n = NAME_FILES[want]
  local size = game.call(FILE_SIZE, n)
  local path = game.read_string(FILE_PATH)
  local real = game.read_disc_file(path)
  if real == 0 or real > size or size - real >= 32 then
    game.log("spouse names: " .. path .. " isn't the file the game expects; not switching")
    loaded_side = want   -- (don't try again every hour)
    return
  end
  local old = game.read32(NAMES_FILE)
  if old ~= 0 then
    game.call(CLEAR_TABLE, NAMES_TABLE)
    game.call(FREE, 0, old)
    game.write32(NAMES_FILE, 0)
  end
  local buf = game.call(ALLOC, 0, size, ALLOC_SOURCE, ALLOC_LINE, 0)
  if buf == 0 then
    game.log("spouse names: no memory to load them")
    return
  end
  game.read_disc_file(path, buf)
  game.call(LOADED, buf, n)
  game.write32(NAMES_FILE, buf)
  game.call(SET_TABLE, NAMES_TABLE, buf)
  loaded_side = want
  game.log("spouse names: switched to the " .. (want == 0 and "wife" or "husband") .. " set (" .. path .. ")")
end
game.on("map", refresh_names)
game.on("hour", refresh_names)

-- The wedding's group photo (love/loveGirl/LG_L000007 and loveBoy/LB_L000007, the same in both)
-- puts you and your new spouse on the same spot, x 88.8, and the photo pose moves a bride and a
-- groom apart from there - two brides or two grooms the same way, so one stood inside the other
-- and the photo showed only one. For such a couple they're placed 0.9 apart instead, you on the
-- right as in the rest of the wedding. Hooked: the script command that places an actor (0x86,
-- 0x80207C38; r6 its arguments, 8 bytes each: the actor, then x and z as a tag and a float).
-- (The Harvest Goddess's, King's, Witch Princess's and Wizard's weddings have no group photo.)
local PLACE_ACTOR = 0x80207C38
local GENDER_VAR = 35    -- world variable: your gender, 0 a boy, 1 a girl (the wedding scripts' own check)
assert(game.read32(0x804ABA00 + 4 * 0x86) == PLACE_ACTOR, "not the USA disc?")
game.hook(PLACE_ACTOR, function(ctx)
  local a = ctx.r[6]
  local who = game.s32(game.read32(a))
  if who ~= 0 and who ~= -10 then return nil end   -- you, or the one you marry
  local x, z = game.readf32(a + 8), game.readf32(a + 16)
  if math.abs(x - 88.8) > 0.001 then return nil end
  if math.abs(z - (who == 0 and 50.733 or 50.739)) > 0.001 then return nil end
  local s = side(spouse_or_fiance())
  -- (side 0, a bride, is the game's own match for a boy, 0: those weddings stay as they were)
  if s == nil or s == game.s32(game.world(GENDER_VAR)) then return nil end
  game.writef32(a + 8, who == 0 and x + 0.45 or x - 0.45)
  return nil
end)

-- Moves of your part. A motion number means a different file for each body type (cg/3d/chr/mot/
-- MOCnn), and the player moves with the body of their own gender (girls MOC02, boys MOC03, as every
-- candidate of that gender). Some of the romance scenes' moves are made for one part only: the bride's
-- walk down the aisle (570), the bride's (608) and the groom's (571) moves at the altar and their
-- halves of taking arms (572), and a reaction in the proposals and married scenes with a boy (313) or
-- a girl (386). The other body has a standing pose under that number, or (571) a walk no scene uses.
-- So with a candidate of your own gender, a girl in the groom's place walked off her mark at the
-- altar and a boy as the bride slid down the aisle standing still. Here, in romance events (event
-- category 2) with a candidate of your own gender, those six motions come from the body of your part
-- instead: the groom's when you're with a girl, the bride's when you're with a boy. The rest of your
-- moves stay your own body's.
-- Hooked: 0x8021543C (start event r3; its category: the event table 0x80485160, 12 bytes each) and
-- 0x800F16F8 (a character's model handle r3 -> its body type), at each call that asks for a motion's
-- body; at each, the registers holding the character (+1416 its number, 0 you) and the motion number
-- (or the character field that holds it: +1412 the motion playing, +1516 the one to time) are listed.
-- The scene's candidate is the script's actor -10 (0x805DEEC0, as the script commands look it up);
-- the special four's scripts name them instead, so then it's your spouse or fiance(e).
local START_EVENT, EVENT_TABLE = 0x8021543C, 0x80485160
local BODY_OF = 0x800F16F8
local ACTOR_MINUS_10 = 0x805DEEC0
local CHARA = 1416
local PART_MOTIONS = {[313] = true, [386] = true, [570] = true, [571] = true, [572] = true, [608] = true}
local BODY_CALLS = {   -- return address = {character register, motion register or field}
  [0x800B7E64] = {24, f = 1412}, [0x800B7EB0] = {24, 25}, [0x800B7F18] = {24, 25},
  [0x800B81D4] = {29, 30}, [0x800B81DC] = {29, 30}, [0x800B8208] = {29, 30},
  [0x800B833C] = {28, 29}, [0x800B835C] = {28, 29}, [0x800B838C] = {28, 29},
  [0x800B84FC] = {29, 30}, [0x800B8504] = {29, 30},
  [0x800BB1DC] = {31, f = 1516},
  [0x800BCEF4] = {30, 31}, [0x800BCF60] = {30, 31}, [0x800C1A38] = {30, 31}, [0x800C6060] = {30, 31},
  [0x800C4D74] = {31, 30}, [0x800C4DE0] = {31, 30}, [0x800C519C] = {31, 30}, [0x800C5208] = {31, 30},
  [0x800C5A38] = {31, 30}, [0x800C5C64] = {31, 30}, [0x800C5F4C] = {31, 30}, [0x800C5FC4] = {31, 30},
}
for ret in pairs(BODY_CALLS) do assert(calls(ret - 4, BODY_OF), "not the USA disc?") end
local in_romance = false   -- a romance event is playing
local part_body = nil      -- the body of your part in it (nil: not worked out yet, false: your own)
game.hook(START_EVENT, function(ctx)
  local e = ctx.r[3]
  in_romance = e >= 0 and e < 3322 and game.read32(EVENT_TABLE + 12 * e) == 2
  part_body = nil
  return nil
end)
local function body_of_part()
  local s = side(game.s32(game.read32(ACTOR_MINUS_10)))
  if s == nil then s = side(spouse_or_fiance()) end
  if s == nil or s == game.s32(game.world(GENDER_VAR)) then return false end   -- (the game's own match)
  return 3 - s   -- the groom's body (3) when you're with a girl (side 0), the bride's (2) with a boy
end
game.hook(BODY_OF, function(ctx)
  if not in_romance then return nil end
  local c = BODY_CALLS[ctx.lr]
  local o = ctx.r[c[1]]
  local n = c.f and game.read32(o + c.f) or ctx.r[c[2]]
  if not PART_MOTIONS[n] or game.read32(o + CHARA) ~= 0 then return nil end
  if part_body == nil then part_body = body_of_part() end
  if part_body then return part_body end
  return nil
end, (function() local t = {} for ret in pairs(BODY_CALLS) do t[#t + 1] = ret end return t end)())
game.on("map", function() part_body = nil end)
game.on("load", function() in_romance = false; part_body = nil end)

game.log("loaded: romance by candidate, not by player gender")
