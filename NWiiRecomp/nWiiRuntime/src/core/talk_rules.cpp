// Custom talk rules (local addition for Harvest Moon: Animal Parade, RBIEE9): a mod.json's "talk_rules"
// make villagers say a talk line under the mod's own conditions. The port runs this Lua for every mod
// that has rules, in its own Lua state, with the rules in the global RULES (mods/README: "Your own
// talk rules"). How the game picks talk lines: Animal Parade Modding/apmod/talk_triggers.py.
//
// The talk code keeps the conversation in fixed places: 0x806B3F90 the greeting line, 0x806B3F94 the
// main line (-1 = none yet), 0x806B3F9C who you're talking to, 0x806B3FA0 the item you're holding,
// 0x806B3FA8 who you're carrying. Main-line rules run when the game is about to check festivals (its
// first check after gifts and carried animals: 0x801D8230, called from 0x801D470C); greeting rules
// when it picks the greeting (0x801D4D00). A line that is said gets the game's "already said" bits
// (today: 0x805D3E60, this area visit: 0x805D4E60; 64 bytes per villager, bit line % 8 of byte
// line / 8), which "how_often" reads.
namespace nwii::runtime::script {

extern const char *const kTalkRulesLua = R"LUA(
local GREETING, MAIN, WHO, HELD = 0x806B3F90, 0x806B3F94, 0x806B3F9C, 0x806B3FA0
local SAID = {day = 0x805D3E60, visit = 0x805D4E60}
local NONE = 0xFFFFFFFF

local WORLD = {year = 0, season = 1, day = 2, hour = 3, minute = 4, weather = 6, wind = 7, weather_type = 9,
               weekday = 13, look = 32, outfit = 34, gender = 35, money = 40, map_category = 54, map = 55,
               spouse = 76, engaged = 78, partner = 190}
local NAMES = {
  season = {spring = 0, summer = 1, autumn = 2, fall = 2, winter = 3},
  weather = {clear = 0, sunny = 1, cloudy = 2, rain = 3, thunderstorm = 4, typhoon = 5, snow = 6, heavy_snow = 7},
  weather_type = {fine = 0, rain = 1, snow = 2},
  weekday = {sunday = 0, monday = 1, tuesday = 2, wednesday = 3, thursday = 4, friday = 5, saturday = 6},
}

local function said(kind, who, line)
  local b = game.read8(SAID[kind] + who * 64 + (line >> 3))
  return (b >> (line & 7)) & 1 == 1
end

-- what a condition reads, and the names its values may use
local function source(c, who)
  if c.world ~= nil then
    local n = WORLD[c.world] or c.world
    return game.s32(game.world(n)), NAMES[c.world]
  elseif c.flag ~= nil then
    return game.flag(c.flag)
  elseif c.chara ~= nil then
    return game.chara(c.chara == "talker" and who or c.chara, c.var or 1)
  elseif c.talk == "hearts" then
    return math.floor(game.affection(who) / 100)
  elseif c.talk == "affection" then
    return game.affection(who)
  elseif c.talk == "spouse" then          -- 1 when you're talking to your spouse
    return (game.s32(game.world(76)) == who) and 1 or 0
  elseif c.talk == "married" then         -- 1 when you're married (to anyone)
    return (game.s32(game.world(76)) ~= -1) and 1 or 0
  elseif c.talk == "held_item" then       -- the item you're holding (-1 none)
    return game.s32(game.read32(HELD))
  end
  error("unknown condition (use world, flag, chara or talk)", 0)
end

local function value(v, names)
  if type(v) == "string" then
    local n = names and names[string.lower(v)]
    if n == nil then error("unknown value " .. v, 0) end
    return n
  end
  return v
end

local function passes(c, who)
  local x, names = source(c, who)
  for op, want in pairs(c) do
    local ok = true
    if op == "is" or op == "not" then
      local hit = false
      for _, w in ipairs(type(want) == "table" and want or {want}) do
        hit = hit or x == value(w, names)
      end
      ok = (op == "is") == hit
    elseif op == ">" then ok = x > value(want, names)
    elseif op == "<" then ok = x < value(want, names)
    elseif op == ">=" then ok = x >= value(want, names)
    elseif op == "<=" then ok = x <= value(want, names)
    end
    if not ok then return false end
  end
  return true
end

local function for_who(rule, who)
  local w = rule.who
  if w == nil or w == "any" then return true end
  for _, n in ipairs(type(w) == "table" and w or {w}) do
    if n == who then return true end
  end
  return false
end

-- why a rule wouldn't fire now (nil: it can fire), without the chance roll
local function blocked(rule, who)
  if not for_who(rule, who) then return "not this villager" end
  local how = rule.how_often or "day"
  if (how == "day" or how == "visit") and said(how, who, rule.line) then return "already said (" .. how .. ")" end
  if how == "once" then
    if not rule.flag then return "\"once\" needs a flag (build the mods once)" end
    if game.flag(rule.flag) ~= 0 then return "already said once" end
  end
  for i, c in ipairs(rule.conditions or {}) do
    local ok, res = pcall(passes, c, who)
    if not ok then return "condition " .. i .. ": " .. tostring(res) end
    if not res then return "condition " .. i end
  end
  return nil
end

local function pick(slot, place)
  if game.read32(place) ~= NONE then return false end
  local who = game.s32(game.read32(WHO))
  for _, rule in ipairs(RULES) do
    if (rule.slot or "main") == slot and blocked(rule, who) == nil
        and math.random(1, 100) <= (rule.chance or 100) then
      game.write32(place, rule.line)
      if (rule.how_often or "day") == "once" then game.set_flag(rule.flag, 1) end
      if rule.log then game.log(string.format("talk rule: villager %d says line %d", who, rule.line)) end
      return true
    end
  end
  return false
end

-- greeting: let the game's own picker run afterwards (it keeps a greeting that is already set)
game.hook(0x801D4D00, function(ctx) pick("greeting", GREETING) end, {0x801D4734})
-- main line: a rule's line ends the game's checks (returning 1 as its festival check does)
game.hook(0x801D8230, function(ctx)
  if pick("main", MAIN) then return 1 end
end, {0x801D4970})

for i, rule in ipairs(RULES) do
  if type(rule.line) ~= "number" or rule.line < 0 or rule.line > 511 then
    game.log("talk rule " .. i .. ": \"line\" must be 0-511 (it is left out)")
    rule.who = {}
  end
end
game.log(#RULES .. " talk rules")
-- on loading a save: each rule's state for its first villager (why it would not fire now)
game.on("load", function()
  for i, rule in ipairs(RULES) do
    local who = type(rule.who) == "table" and rule.who[1] or rule.who
    if type(who) == "number" then
      game.log(string.format("talk rule %d (villager %d, line %d): %s", i, who, rule.line,
                             blocked(rule, who) or "can fire now"))
    end
  end
end)
)LUA";

}  // namespace nwii::runtime::script
