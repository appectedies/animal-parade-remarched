// HEART CHAIN, PART 2, "yes" version (4 hearts, garden = 1): a map event. It plays as you step out of
// your house onto the farm, so the scene places everyone itself: the player at the door, the
// villager out in the field, who walks up while the camera glides in. (Positions from the mayor's
// own visit; CHANGE them for another place.)
actor_load(0)
actor_load(17)
motion_load(17, 402)
motion_load(17, 403)
motion_load(0, 141)
msg_bank_load(9, 0)
wait_loaded(0)

actor_pos(0, 69.317f, 31.946f)     // the player, at the door
actor_rot(0, 0f, 50f, 0f)          // facing the field
actor_pos(17, 63.5f, 34f)          // the villager, out in the field
actor_rot(17, 0f, 70f, 0f)
cam_pos(71.19f, 11.39f, 39.58f)    // a wide shot...
cam_dir(0.586f, 0.142f, 0.798f)
cmd_2e5(0)
cmd_2e6(0)
fade_in(~1f, 0)

actor_walk(17, 67.98f, 32.687f, 0)                // ...while the villager walks up
cam_move_pos(70.618f, 10.68f, 34.741f, ~3f, 1)     // and the camera glides in
actor_move_wait(17)
cam_move_wait(0)
actor_turn_to(17, 0, ~0.5f, 0)
actor_turn_to(0, 17, ~0.5f, 0)
actor_turn_wait(17)
actor_turn_wait(0)

actor_motion(17, 402, 1, 0, ~-1f, ~-1f)
msg(@p2y_hello, 17, 0, 0, 1, 0)
actor_motion(17, 403, 1, 0, ~-1f, ~-1f)
msg(@p2y_seeds, 17, 0, 0, 1, 0)
give_item(118, 3)                  // CHANGE: the gift (118 = Moondrop Flower Seeds)
sys_msg(@p2y_got)
actor_motion(0, 141, 1, 0, ~-1f, ~-1f)
msg(@p2y_bye, 17, 0, 0, 1, 0)
add_chara_var(17, 1, #50)
set_flag(@step, #2)

actor_walk(17, 56f, 35.5f, 0)      // walks back out
cam_move_pos(68f, 11.95f, 43.6f, ~1.5f, 1)
actor_move_wait(17)
fade_out(~1f, 0)
actor_unload(0)
actor_unload(17)
msg_bank_unload(9, 0)
