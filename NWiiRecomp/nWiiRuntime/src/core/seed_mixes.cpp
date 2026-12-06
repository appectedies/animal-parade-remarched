// Seed mix rules (local addition for Harvest Moon: Animal Parade, RBIEE9): a mod.json's "seed_mixes"
// decide which crops a seed mix grows and how likely each is, or make a new seed mix (e.g. a winter
// one in a spare seed slot). The port runs this Lua for every mod that has them, in its own Lua
// state, with the section in the global MIXES (mods/README: "Seed mixes (native port)").
//
//   "seed_mixes": {"114": {"crops": {"76": 3, "125": 0}},
//                  "126": {"season": "winter"}}
//
// Keys are seed items (114 Spring, 115 Summer, 116 Fall Seed Mix, or any seed item); "season" picks
// every crop of that season the way the game does, "crops" sets weights by seed item (0 = never; a
// crop not in the season is added), "only": true uses just the listed crops.
//
// How the game does it (main.dol 0x8023EE18, planting one tile): it turns the seed item into a crop
// row with 0x80156FE8 (the item's link, item table 0x8058CC50 + item * 0x50 + 0x48), and when that
// row's type is 4/5/6 picks, with equal odds, any crop-type row (type 0) among the first 136 whose
// season (growth records, 0x805005DC + row * 0x34) is spring/summer/fall. Crop rows: 0x805005D8, 24
// bytes each (type, seed item, harvests), count 0x805005F0. The hook answers that item-to-row call
// for the mixes the mod lists, with a row it picked, so the game plants that crop.
namespace nwii::runtime::script {

extern const char *const kSeedMixesLua = R"LUA(
local ITEMS, ROWS, GROWTH, COUNT = 0x8058CC50, 0x805005D8, 0x805005DC, 0x805005F0
local SEASON = {spring = 0, summer = 1, fall = 2, autumn = 2, winter = 3}
local SEASON_NAME = {[0] = "spring", "summer", "fall", "winter"}
local GAME_ROWS = 136   -- the game's mixes only look at the first 136 rows

local function rows() return game.s32(game.read32(COUNT)) end
local function row_type(r) return game.s32(game.read32(game.read32(ROWS) + r * 24)) end
local function row_seed(r) return game.s32(game.read32(game.read32(ROWS) + r * 24 + 4)) end
local function row_season(r) return game.s32(game.read32(game.read32(GROWTH) + r * 0x34)) end
local function item_row(item) return game.s16(game.read16(game.read32(ITEMS) + item * 0x50 + 0x48)) end

-- the crop row a seed item plants: its own link when that row lists it, else the row that does
local function seed_row(seed)
  local r = item_row(seed)
  if r >= 0 and r < rows() and row_seed(r) == seed then return r end
  for i = 0, rows() - 1 do
    local t = row_type(i)
    if row_seed(i) == seed and (t == 0 or t == 7) then return i end
  end
  return nil
end

local mixes = {}   -- seed item -> {rule, list = {{row, weight}}, total}

-- the weighted list for a mix (made once the game's tables are loaded)
local function build(item, rule)
  local weights, order = {}, {}
  local season = rule.season
  if season == nil then
    local t = row_type(math.max(item_row(item), 0))
    if t >= 4 and t <= 6 then season = t - 4 end   -- the game's own mixes keep their season
  elseif type(season) == "string" then
    season = SEASON[string.lower(season)]
  end
  local problems = {}
  if not rule.only and season ~= nil then
    for r = 0, math.min(rows(), GAME_ROWS) - 1 do
      if row_type(r) == 0 and row_season(r) == season then
        weights[r] = 1
        order[#order + 1] = r
      end
    end
  end
  for seed, w in pairs(rule.crops or {}) do
    local s = tonumber(seed)
    local r = s and seed_row(s)
    if r == nil then
      problems[#problems + 1] = "no crop grows from seed " .. tostring(seed)
    else
      if weights[r] == nil then order[#order + 1] = r end
      weights[r] = tonumber(w) or 0
    end
  end
  local list, total = {}, 0
  for _, r in ipairs(order) do
    if weights[r] > 0 then
      list[#list + 1] = {r, weights[r]}
      total = total + weights[r]
    end
  end
  return {list = list, total = total, season = season, problems = problems}
end

local function mix(item)
  local m = mixes[item]
  if m and not m.list then
    local b = build(item, m.rule)
    b.rule = m.rule
    mixes[item] = b
    m = b
  end
  return m
end

for key, rule in pairs(MIXES) do
  local item = tonumber(key)
  if item == nil or type(rule) ~= "table" then
    game.log("seed mix " .. tostring(key) .. ": the key must be a seed item number (left out)")
  else
    mixes[item] = {rule = rule}
  end
end

-- planting a tile: the game asks which crop row the seed is (0x80156FE8, from 0x8023EE34)
game.hook(0x80156FE8, function(ctx)
  local item = game.s32(ctx.r[3])
  if mixes[item] == nil then return nil end
  local m = mix(item)
  if m.total <= 0 then return nil end   -- nothing to pick: the game does what it always does
  local roll = math.random() * m.total
  for _, e in ipairs(m.list) do
    roll = roll - e[2]
    if roll < 0 then
      if m.rule.log then game.log(string.format("seed mix %d: planted row %d (seed %d)", item, e[1], row_seed(e[1]))) end
      return e[1]
    end
  end
  return m.list[#m.list][1]
end, {0x8023EE38})

-- on loading a save: what each mix grows
game.on("load", function()
  local keys = {}
  for item in pairs(mixes) do keys[#keys + 1] = item end
  table.sort(keys)
  for _, item in ipairs(keys) do
    local m = mix(item)
    local bits = {}
    for _, e in ipairs(m.list) do
      bits[#bits + 1] = string.format("seed %d x%s", row_seed(e[1]), tostring(e[2]))
    end
    local season = m.season and SEASON_NAME[m.season] or "no season"
    game.log(string.format("seed mix %d (%s): %s", item, season,
                           #bits > 0 and table.concat(bits, ", ") or "nothing (the game's own choice)"))
    for _, p in ipairs(m.problems) do game.log("seed mix " .. item .. ": " .. p) end
  end
end)
)LUA";

}  // namespace nwii::runtime::script
