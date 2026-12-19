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

-- The scene's actors: 20 slots of 20 bytes at 0x80501804 (in use: +0 set, +16 clear; +4 the
-- actor's handle); 0x800B94F0(handle) has the villager number at +76 - looked up as the game's own
-- actor commands do (0x800CB980); once as each kiss or embrace begins.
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

-- position (handle + 4: x, y, z at +4) -> {offset, whose kiss it is, how far eased in (0-1), easing
-- in (1) or out (-1), frames left, the partner's handle}: until the partner's kiss or embrace is over,
-- at most 1200 frames, never past the end of the scene's map
local RAMP = 20   -- frames to ease in or out
local moved, starting = {}, {}   -- (starting: villagers whose kiss or embrace begins)
local function ease_out(v)
  for _, m in pairs(moved) do if m.v == v then m.dir = -1 end end
end
local function ease_in(h, d, v, watch)
  local m = moved[h + 4]
  moved[h + 4] = {d = d, v = v, w = m and m.w or 0, dir = 1, left = 1200, watch = watch}
end
-- the motion an actor is playing (16 bits at handle + 0x5EE: the kiss or embrace while it plays, then
-- 0 or -1 once the actor has gone back to standing - no script command says so)
local PLAYING = 0x5EE
local function playing(h) return game.read16(h + PLAYING) end
game.hook(MOTION_CMD, function(ctx)
  local a = ctx.r[6]
  local v = villager(game.s32(game.read32(a)))
  if OFFSET[v] then
    ease_out(v)
    local m = game.s32(game.read32(a + 4))
    starting[v] = (m == KISS or m == EMBRACE) or nil
  end
  return nil
end)
game.on("map", function() moved, starting = {}, {} end)
game.on("tick", function()
  -- (the actors are looked up here, on the next frame: game.call works in event handlers only)
  for v in pairs(starting) do
    local h, you = handle_of(v), handle_of(0)
    if h then
      ease_in(h, OFFSET[v] / 2, v, h)
      if you then ease_in(you, -OFFSET[v] / 2, v, h) end
    end
  end
  starting = {}
  for k, m in pairs(moved) do
    m.left = m.left - 1
    if m.left <= 0 then m.dir = -1 end
    local now = m.watch and playing(m.watch)
    if m.dir > 0 and now ~= KISS and now ~= EMBRACE and m.w >= 1 then m.dir = -1 end
    m.w = m.w + m.dir / RAMP
    if m.w >= 1 then m.w = 1 elseif m.w <= 0 and m.dir < 0 then moved[k] = nil end
  end
end)

-- Every frame 0x8003EFC0 puts each actor back on the ground (0x80066844 sets the position), then
-- 0x8006876C copies the position into the actor's matrix: the offset goes in just before that.
local TO_MATRIX, FROM_GROUND = 0x8006876C, 0x8003F088
assert(game.read32(FROM_GROUND - 4) == (0x48000001 | ((TO_MATRIX - (FROM_GROUND - 4)) & 0x3FFFFFC)), "not the USA disc?")
game.hook(TO_MATRIX, function(ctx)
  local m = moved[ctx.r[3]]
  if m then
    local e = m.w * m.w * (3 - 2 * m.w)   -- (smoothstep: no jolt at either end)
    game.writef32(ctx.r[3] + 8, game.readf32(ctx.r[3] + 8) + m.d * e)
  end
  return nil
end, {FROM_GROUND})
