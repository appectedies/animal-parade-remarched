// TEMPLATE HEART EVENT: copy this folder, then change the parts marked "CHANGE".
//
// Hamilton's 2-heart event: talk to him (anywhere) once his affection is at least 200 (2 hearts).
// He shares a memory and asks a question; your answer changes his affection, and the kind answer
// gets a gift. The answer is stored in flag 1001 (1 kind, 2 polite, 3 rude) so later events can
// react to it, e.g. a 4-heart event with the condition {"flag": 1001, "is": 1}.
//
// Talk events play wherever you and the villager stand, so this uses the talk camera instead of
// fixed positions. Lines are in sub5.mpc (bank 9), ids 5660-5669 (see mod.json).

// --- setup: load the actors, their motions and the message file --------------------------------
actor_load(0)                      // the player
actor_load(17)                     // CHANGE: the villager (talk-file number: 17 = Hamilton)
motion_load(17, 402)               // CHANGE: motions this villager uses below
motion_load(17, 403)
motion_load(0, 141)
motion_load(0, 166)                // the player's receive-an-item motion (for the gift)
msg_bank_load(9, 0)                // the .mpc holding the lines: 9 = sub5.mpc
prop_load(#0)                      // readies effect slot 0 (the gift's sparkle)
wait_loaded(0)

// --- start: talk camera, face each other ---------------------------------------------------------
cam_talk(0, 17)
fade_in(~1f, 0)
actor_turn_to(17, 0, ~0.5f, 0)
actor_turn_to(0, 17, ~0.5f, 0)
actor_turn_wait(17)
actor_turn_wait(0)

// --- the story -------------------------------------------------------------------------------
actor_motion(17, 402, 1, 0, ~-1f, ~-1f)
msg(5660, 17, 0, 0, 1, 0)          // msg(id, speaker, 0, 0, 1, 0)
msg(5661, 17, 0, 0, 1, 0)
actor_motion(17, 403, 1, 0, ~-1f, ~-1f)
msg(5662, 17, 0, 0, 1, 0)

// --- the choice: question 5663, answers 5664 (one per line); case value = answer number ------
choice(5663, 5664, 0, -1f)
!switch(0)
!case(0, kind)
!goto(not_kind)
not_kind:
!case(1, polite)
!goto(not_polite)
not_polite:
!case(2, rude)
!goto(end)

kind:                              // +100 affection (one heart) and a gift
actor_motion(17, 402, 1, 0, ~-1f, ~-1f)
msg(5665, 17, 0, 0, 1, 0)
add_chara_var(17, 1, #100)         // character variable 1 = affection; 100 = one heart
// the game's own way of handing over an item: jingle, sparkle on the player, receive motion
sound?(211)
cmd_28b(#0, 0, 0)                  // effect slot 0 on the player
cmd_28d(#0, 19, 1, -1, 0f, 0f, 0f) // gold star burst (17: notes and stars, 21: green stars)
actor_motion(0, 166, 1, 0, ~-1f, ~-1f)
give_item(825, 1)                  // CHANGE: the gift (825 = Apple Pie)
sys_msg(5668)
set_flag(1001, #1)
!goto(end)

polite:                            // no change
msg(5666, 17, 0, 0, 1, 0)
set_flag(1001, #2)
!goto(end)

rude:                              // -100 affection
msg(5667, 17, 0, 0, 1, 0)
sub_chara_var(17, 1, #100)
set_flag(1001, #3)

// --- end: fade out and unload everything that was loaded ---------------------------------------
end:
fade_out(~1f, 0)
actor_unload(0)
actor_unload(17)
prop_unload(#0)
msg_bank_unload(9, 0)
