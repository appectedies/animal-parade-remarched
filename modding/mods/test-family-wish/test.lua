-- Gets a married couple ready for the "want kids?" talk, for testing the same-sex romance mod's family
-- wish (turn that one on too). Use a save you don't mind changing: back it up first. Each time a save
-- loads, unless that couple has already made their wish:
--   * you're married to CANDIDATE (the game's own "married" flag, and the spouse world variable),
--   * their affection goes up to the talk's minimum if it's below it.
-- Then go to bed: the talk plays the next morning when you wake up. (mod.json drops two of the talk's
-- conditions: the house extension, and a daily marker the game sets on its own timetable.) With the
-- Harvest Goddess, talk to her at the Goddess Tree instead; her scene is her own.
-- A same-sex couple goes on to the Goddess Tree; the baby arrives about two weeks later.
-- Turn this mod off again afterwards.

local CANDIDATE = 8   -- talk numbers: Renee 1, Kathy 2, Maya 3, Selena 4, Phoebe 5, Candace 6, Anissa 7,
                      -- Luna 8, Gill 9, Jin 10, Toby 11, Owen 12, Luke 13, Julius 14, Chase 15,
                      -- Calvin 16; Harvest Goddess 52, Witch Princess 59, Wizard 61

-- from event/prm_love.epc, the talk's conditions: married flag, "wish made" flag, affection needed
local COUPLE = {
  [1] = {2071, 2083, 1400}, [2] = {2343, 2355, 1400}, [3] = {2397, 2409, 1400}, [4] = {2451, 2463, 1400},
  [5] = {2505, 2517, 1400}, [6] = {2559, 2571, 1400}, [7] = {2613, 2625, 1400}, [8] = {2667, 2679, 1400},
  [9] = {2721, 2733, 1400}, [10] = {2775, 2787, 1400}, [11] = {2829, 2841, 1400}, [12] = {2883, 2895, 1400},
  [13] = {2937, 2949, 1400}, [14] = {2991, 3003, 1400}, [15] = {3045, 3057, 1400}, [16] = {3099, 3111, 1400},
  [52] = {2287, 2299, 1600}, [59] = {2179, 2191, 1500}, [61] = {2125, 2137, 1500},
}
local SPOUSE, ENGAGED, PARTNER = 76, 78, 190   -- world variables
local CALLED = 82                               -- what your spouse calls you (-1 until the game asks)

game.on("load", function()
  local c = COUPLE[CANDIDATE]
  if c == nil then
    game.log("CANDIDATE " .. CANDIDATE .. " isn't someone this test can marry you to; nothing changed")
    return
  end
  local married, wished, needed = c[1], c[2], c[3]
  if game.flag(wished) ~= 0 then
    game.log(string.format("candidate %d: the wish is already made (flag %d); nothing changed", CANDIDATE, wished))
    return
  end
  local other = game.s32(game.world(SPOUSE))
  if other ~= -1 and other ~= CANDIDATE then
    game.log(string.format("you're married to %d already; nothing changed", other))
    return
  end
  game.set_flag(married, 1)
  game.set_world(SPOUSE, CANDIDATE); game.set_world(ENGAGED, 0); game.set_world(PARTNER, CANDIDATE)
  if game.affection(CANDIDATE) < needed then game.set_chara(CANDIDATE, 1, needed) end
  -- a save that never had a wedding hasn't asked what your spouse calls you: use your name
  if game.s32(game.world(CALLED)) == -1 then game.set_world(CALLED, 0) end
  game.log(string.format("married to %d (flag %d), affection %d; go to bed, the talk comes in the morning",
    CANDIDATE, married, game.affection(CANDIDATE)))
end)
