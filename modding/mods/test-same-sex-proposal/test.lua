-- Gets one candidate ready to be proposed to, for testing the same-sex romance mod (turn that one on too).
-- Use a save you don't mind changing: back it up first. Each time a save loads:
--   * CANDIDATE's affection goes up to 1000 (10 hearts; proposing needs 900),
--   * the story flag for their last heart event is set (the proposal waits for it),
--   * a Blue Feather goes into the first empty rucksack slot, unless you already carry one.
-- Then take the feather out, walk up to them and talk to them. The game's other requirements stay:
-- your house must have been extended at least once (the log says whether it has), and you mustn't
-- be engaged already. The engagement scene follows at Town Hall, and the wedding on the day it sets.
-- Turn this mod off again afterwards.

local CANDIDATE = 1   -- talk numbers: Renee 1, Kathy 2, Maya 3, Selena 4, Phoebe 5, Candace 6, Anissa 7,
                      -- Luna 8, Gill 9, Jin 10, Toby 11, Owen 12, Luke 13, Julius 14, Chase 15,
                      -- Calvin 16; Harvest Goddess 52, Witch Princess 59, Harvest King 60, Wizard 61

-- each candidate's proposal waits for this flag (their last heart event), from event/prm_love.epc
local LAST_HEART = {
  [1] = 2067, [2] = 2339, [3] = 2393, [4] = 2447, [5] = 2501, [6] = 2555, [7] = 2609, [8] = 2663,
  [9] = 2717, [10] = 2771, [11] = 2825, [12] = 2879, [13] = 2933, [14] = 2987, [15] = 3041, [16] = 3095,
  [52] = 2283, [59] = 2175, [60] = 2229, [61] = 2121,
}
local BLUE_FEATHER = 1269
local HOUSE_LEVEL = 85                -- world variable: 0 until the house is first extended
local RUCKSACK = 0x8011204C           -- returns the rucksack's slots: u32 each, item << 16 | count
local SLOTS = 24

game.on("load", function()
  local flag = LAST_HEART[CANDIDATE]
  if flag == nil then
    game.log("CANDIDATE " .. CANDIDATE .. " isn't someone you can marry; nothing changed")
    return
  end
  if game.affection(CANDIDATE) < 1000 then game.set_chara(CANDIDATE, 1, 1000) end
  game.set_flag(flag, 1)
  local base, free, have = game.call(RUCKSACK), nil, false
  for k = 0, SLOTS - 1 do
    local w = game.read32(base + 4 * k)
    if (w >> 16) == BLUE_FEATHER then have = true end
    if free == nil and (w >> 16) == 0xFFFF then free = k end
  end
  if not have and free then game.write32(base + 4 * free, (BLUE_FEATHER << 16) | 1) end
  game.log(string.format("candidate %d: affection %d, flag %d set; Blue Feather %s; house level %d%s",
    CANDIDATE, game.affection(CANDIDATE), flag,
    have and "already in the rucksack" or (free and ("put in slot " .. (free + 1)) or "NOT given (no empty slot)"),
    game.s32(game.world(HOUSE_LEVEL)),
    game.s32(game.world(HOUSE_LEVEL)) < 1 and " (extend the house first: the proposal needs level 1)" or ""))
end)
