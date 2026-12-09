// New sub event 210: talking to Hamilton (anywhere) while carrying Radish Seeds, once the errand
// (example-hamilton-errand) is done. Talk events play where the two of you stand, so instead of
// fixed positions the scene uses the game's talk camera and turns Hamilton toward you.
actor_load(0)                      // the player
actor_load(17)                     // Hamilton
motion_load(17, 402)
motion_load(17, 403)
motion_load(0, 141)
msg_bank_load(9, 0)                // sub5.mpc
wait_loaded(0)
cam_talk(0, 17)                   // talk camera on the player and Hamilton
fade_in(~1f, 0)
actor_turn_to(17, 0, ~0.6f, 1)    // Hamilton turns to face the player
actor_turn_wait(17)
actor_turn_wait(0)

actor_motion(17, 402, 1, 0, ~-1f, ~-1f)
msg(5630, 17, 0, 0, 1, 0)
actor_motion(0, 141, 1, 0, ~-1f, ~-1f)
actor_motion(17, 403, 1, 0, ~-1f, ~-1f)
msg(5631, 17, 0, 0, 1, 0)
add_chara_var(17, 1, #100)         // +100 affection with Hamilton
set_flag(1000, #3)                 // next step: event 211

fade_out(~1f, 0)
actor_unload(0)
actor_unload(17)
msg_bank_unload(9, 0)
