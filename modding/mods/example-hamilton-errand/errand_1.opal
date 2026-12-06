// New sub event 208 (an empty slot): the first time you step out of your house, Hamilton gives you
// a few Radish Seeds and asks you to grow them. Sets mod flag 1000 to 1, which event 209 waits for.
// Messages 5610-5619 are added to sub5.mpc (bank 9).
actor_load(0)                      // the player
actor_load(17)                     // Hamilton
motion_load(17, 402)
motion_load(17, 403)
motion_load(17, 147)
motion_load(17, 241)
motion_load(0, 141)
msg_bank_load(9, 0)                // sub5.mpc
wait_loaded(0)

cam_pos(70.618f, 10.68f, 34.741f)
cam_dir(0.586f, 0.142f, 0.798f)
actor_pos(0, 69.317f, 31.946f)
actor_rot(0, 0f, 30.247f, 0f)
actor_pos(17, 67.98f, 32.687f)
actor_rot(17, 0f, 245.836f, 0f)
cmd_2e5(0)
cmd_2e6(0)
fade_in_start?(~1f, 0)


actor_motion(17, 402, 1, 147, ~0.35f, ~0.35f)
msg(5610, 17, 0, 0, 1, 0)
actor_motion(17, 403, 1, 147, ~0.35f, ~0.35f)
msg(5611, 17, 0, 0, 1, 0)
give_item(125, 3)                  // 3 Radish Seeds (item 125, from example-radish)
sys_msg(5612)
actor_motion(0, 141, 1, 0, ~0.35f, ~0.35f)
msg(5613, 17, 0, 0, 1, 0)
set_flag(1000, #1)                 // errand started
actor_motion(17, 241, 1, 0, ~0.35f, ~0.35f)
wait(0.5f)
fade_out(~1f, 0)
actor_unload(0)
actor_unload(17)
msg_bank_unload(9, 0)
