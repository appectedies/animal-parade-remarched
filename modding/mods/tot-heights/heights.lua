-- Tree of Tranquility heights: kisses and embraces. The game's kiss (motion 948: every wedding) and
-- its embrace (169: the proposal, and later scenes with your spouse) are made for everyone's usual
-- height, so with Luna shorter and Owen taller their faces missed yours. While one of those plays,
-- Luna stands 0.3 higher and Owen 0.17 lower (about the height each one's ToT proportions changed);
-- the close shots of those scenes hardly show the feet. A fudge until the animations are edited.
-- Native port only: Dolphin can't run this script.

local OFFSET = {}
if game.setting("luna") then OFFSET[8] = 0.3 end     -- villager numbers: Luna 8, Owen 12
if game.setting("owen") then OFFSET[12] = -0.17 end
local KISS, EMBRACE = 948, 169

-- Script command 0x8B (actor_motion, 0x8020817C) starts a motion: r6 its arguments - the actor, then
-- the motion. A scene's actors are numbered by the scene: 0 and up as they are, the negative ones
-- through the table at 0x805DEEC0 (-10 the first entry), -16 nobody - as the command that places an
-- actor (0x80207C38) reads them.
local MOTION_CMD, SCENE_ACTORS = 0x8020817C, 0x805DEEC0
assert(game.read32(0x804ABA00 + 4 * 0x8B) == MOTION_CMD, "not the USA disc?")
local function villager(actor)
  if actor >= 0 then return actor end
  if actor == -16 then return -1 end
  return game.s32(game.read32(SCENE_ACTORS + 4 * (actor + 10)))
end

local active = {}   -- villager -> height offset, while their kiss or embrace plays
game.hook(MOTION_CMD, function(ctx)
  local a = ctx.r[6]
  local v = villager(game.s32(game.read32(a)))
  if OFFSET[v] then
    local m = game.s32(game.read32(a + 4))
    active[v] = (m == KISS or m == EMBRACE) and OFFSET[v] or nil
  end
  return nil
end)
game.on("map", function() active = {} end)

-- The scene's actors: 20 slots of 20 bytes at 0x80501804 (in use: +0 set, +16 clear; +4 the
-- actor's handle); 0x800B94F0(handle) has the villager number at +76 (0x800CB980 looks them up so).
local SLOTS = 0x80501804
local function handle_of(v)
  for i = 0, 19 do
    local s = SLOTS + 20 * i
    if game.read32(s) ~= 0 and game.read32(s + 16) == 0 then
      local h = game.read32(s + 4)
      if game.s32(game.read32(game.call(0x800B94F0, h) + 76)) == v then return h end
    end
  end
end
local moved = {}    -- handle + 4 (its position: x, y, z at +4) -> offset, for this frame
game.on("tick", function()
  moved = {}
  for v, d in pairs(active) do
    local h = handle_of(v)
    if h then moved[h + 4] = d end
  end
end)

-- Every frame 0x8003EFC0 puts each actor back on the ground (0x80066844 sets the position), then
-- 0x8006876C copies the position into the actor's matrix: the offset goes in just before that.
local TO_MATRIX, FROM_GROUND = 0x8006876C, 0x8003F088
assert(game.read32(FROM_GROUND - 4) == (0x48000001 | ((TO_MATRIX - (FROM_GROUND - 4)) & 0x3FFFFFC)), "not the USA disc?")
game.hook(TO_MATRIX, function(ctx)
  local d = moved[ctx.r[3]]
  if d then game.writef32(ctx.r[3] + 8, game.readf32(ctx.r[3] + 8) + d) end
  return nil
end, {FROM_GROUND})
