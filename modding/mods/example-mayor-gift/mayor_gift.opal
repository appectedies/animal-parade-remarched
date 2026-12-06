// A new scene for sub event 349 (S000525, normally the mayor's Harmony Day visit): Hamilton greets
// you outside your house and offers a gift. Messages 5600-5605 are added to sub5.mpc (bank 9).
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
msg(5600, 17, 0, 0, 1, 0)
choice(5601, 5602, 0, -1f)
!switch(0)
!case(0, yes)
!goto(check_no)
yes:
actor_motion(17, 403, 1, 147, ~0.35f, ~0.35f)
msg(5603, 17, 0, 0, 1, 0)
give_item(125, 5)                  // 5 Radish Seeds (item 125, from example-radish)
sys_msg(5606)                      // "You got 5 Radish Seeds!" (no speaker)
actor_motion(0, 141, 1, 0, ~0.35f, ~0.35f)
msg(5604, 17, 0, 0, 1, 0)
!goto(end)
check_no:
!case(1, no)
!goto(end)
no:
msg(5605, 17, 0, 0, 1, 0)
end:
actor_motion(17, 241, 1, 0, ~0.35f, ~0.35f)
wait(0.5f)
fade_out(~1f, 0)
actor_unload(0)
actor_unload(17)
msg_bank_unload(9, 0)
