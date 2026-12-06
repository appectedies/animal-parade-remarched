// HEART CHAIN, PART 1 (2 hearts): a talk event with a choice.
// Talk events play wherever you and the villager are standing, so they use the talk camera.
// The answer is stored in the flag "garden" (1 yes, 2 not now) for part 2 to pick its version,
// and "step" = 1 moves the chain on.
actor_load(0)                      // the player
actor_load(17)                     // CHANGE: the villager (talk-file number; 17 = Hamilton)
motion_load(17, 402)               // CHANGE: motions this villager uses below
motion_load(17, 403)
msg_bank_load(9, 0)                // the .mpc holding the lines (9 = sub5.mpc, where mod.json puts them)
wait_loaded(0)

cam_talk(0, 17)
fade_in(~1f, 0)
actor_turn_to(17, 0, ~0.5f, 0)
actor_turn_to(0, 17, ~0.5f, 0)
actor_turn_wait(17)
actor_turn_wait(0)

actor_motion(17, 402, 1, 0, ~-1f, ~-1f)
msg(@p1_hello, 17, 0, 0, 1, 0)
actor_motion(17, 403, 1, 0, ~-1f, ~-1f)
msg(@p1_story, 17, 0, 0, 1, 0)

// the choice: question, then the answers (one per line); case value = answer number from 0
choice(@p1_ask, @p1_answers, 0, -1f)
!switch(0)
!case(0, yes)
!goto(not_yes)
not_yes:
!case(1, no)
!goto(end)

yes:
actor_motion(17, 402, 1, 0, ~-1f, ~-1f)
msg(@p1_yes, 17, 0, 0, 1, 0)
add_chara_var(17, 1, #50)          // half a heart (character variable 1 = affection, 100 = one heart)
set_flag(@garden, #1)
!goto(end)

no:
msg(@p1_no, 17, 0, 0, 1, 0)
set_flag(@garden, #2)

end:
set_flag(@step, #1)
fade_out(~1f, 0)
actor_unload(0)
actor_unload(17)
msg_bank_unload(9, 0)
