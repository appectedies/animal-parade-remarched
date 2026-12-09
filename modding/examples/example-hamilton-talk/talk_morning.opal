// New sub event 211: talking to Hamilton before noon (world variable "hour" < 12), after event 210.
// He pays you 500 G for the radish favor (add_var on world variable 40, money).
actor_load(0)
actor_load(17)
motion_load(17, 402)
motion_load(17, 403)
motion_load(0, 141)
msg_bank_load(9, 0)
wait_loaded(0)
cam_talk(0, 17)
fade_in(~1f, 0)
actor_turn_to(17, 0, ~0.6f, 1)
actor_turn_wait(17)
actor_turn_wait(0)

actor_motion(17, 402, 1, 0, ~-1f, ~-1f)
msg(5640, 17, 0, 0, 1, 0)
actor_motion(17, 403, 1, 0, ~-1f, ~-1f)
msg(5641, 17, 0, 0, 1, 0)
add_var(40, #500)                  // +500 G
sys_msg(5642)
actor_motion(0, 141, 1, 0, ~-1f, ~-1f)
msg(5643, 17, 0, 0, 1, 0)
set_flag(1000, #4)                 // the chain is finished

fade_out(~1f, 0)
actor_unload(0)
actor_unload(17)
msg_bank_unload(9, 0)
