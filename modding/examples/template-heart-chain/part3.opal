// HEART CHAIN, PART 3 (6 hearts): a talk event after 17:00 with a gift and a heart. Ends the chain.
actor_load(0)
actor_load(17)
motion_load(17, 402)
motion_load(17, 403)
motion_load(0, 141)
msg_bank_load(9, 0)
wait_loaded(0)

cam_talk(0, 17)
fade_in(~1f, 0)
actor_turn_to(17, 0, ~0.5f, 0)
actor_turn_to(0, 17, ~0.5f, 0)
actor_turn_wait(17)
actor_turn_wait(0)

actor_motion(17, 403, 1, 0, ~-1f, ~-1f)
msg(@p3_hello, 17, 0, 0, 1, 0)
msg(@p3_story, 17, 0, 0, 1, 0)
actor_motion(17, 402, 1, 0, ~-1f, ~-1f)
msg(@p3_gift, 17, 0, 0, 1, 0)
give_item(825, 1)                  // CHANGE: the gift (825 = Apple Pie)
sys_msg(@p3_got)
add_chara_var(17, 1, #100)         // one heart
actor_motion(0, 141, 1, 0, ~-1f, ~-1f)
msg(@p3_bye, 17, 0, 0, 1, 0)
set_flag(@step, #3)                // the chain is finished

fade_out(~1f, 0)
actor_unload(0)
actor_unload(17)
msg_bank_unload(9, 0)
