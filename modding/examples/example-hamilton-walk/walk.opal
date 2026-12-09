// New sub event 212: the next time you step out of your house, Hamilton walks up from the field
// while the camera glides in, chats, then takes a short walk (2 units) and a long one (10 units) to
// show whether the game picks walking or running by distance.
// Positions are the ones the mayor's own visit (S000525) uses in front of your house; cam_dir is
// the direction from the point looked at back to the camera, so the "wide" shot below is the same
// angle moved 8 units back from the middle of the path.
actor_load(0)                      // the player
actor_load(17)                     // Hamilton
motion_load(17, 0)                 // standing (walking needs no extra motion)
motion_load(17, 402)
motion_load(17, 403)
motion_load(0, 141)
msg_bank_load(9, 0)                // sub5.mpc
wait_loaded(0)

actor_pos(0, 69.317f, 31.946f)     // the player, at the door
actor_rot(0, 0f, 50f, 0f)          // looking out toward the field (angles: ~245 faces the door side,
                                   // ~50 the field side, as in the mayor's own visit)
actor_pos(17, 63.5f, 34f)          // Hamilton, 5 units out in the field
actor_rot(17, 0f, 70f, 0f)
cam_pos(71.19f, 11.39f, 39.58f)    // wide shot
cam_dir(0.586f, 0.142f, 0.798f)
cmd_2e5(0)
cmd_2e6(0)
fade_in(~1f, 0)

actor_walk(17, 67.98f, 32.687f, 0)               // walk up to the player
cam_move_pos(70.618f, 10.68f, 34.741f, ~3f, 1)    // and glide in to the usual close-up
actor_move_wait(17)
cam_move_wait(0)
actor_turn_to(17, 0, ~0.5f, 0)                    // face each other
actor_turn_to(0, 17, ~0.5f, 0)
actor_turn_wait(17)
actor_turn_wait(0)

actor_motion(17, 402, 1, 0, ~-1f, ~-1f)
msg(5650, 17, 0, 0, 1, 0)
actor_motion(17, 403, 1, 0, ~-1f, ~-1f)
msg(5651, 17, 0, 0, 1, 0)
actor_motion(0, 141, 1, 0, ~-1f, ~-1f)

// walk/run test: a short move (2 units) and then a long one (10 units)
msg(5652, 17, 0, 0, 1, 0)                         // "First, a little stroll..."
actor_walk(17, 66f, 33.2f, 0)                     // 2 units
actor_move_wait(17)
actor_turn_to(17, 0, ~0.5f, 0)
actor_turn_wait(17)
msg(5653, 17, 0, 0, 1, 0)                         // "...and now all the way back!"
cam_move_pos(68f, 11.95f, 43.6f, ~1.5f, 1)        // pull far back to see the whole path
actor_walk(17, 56f, 35.5f, 0)                     // 10 units
actor_move_wait(17)
wait(1f)
fade_out(~1f, 0)
actor_unload(0)
actor_unload(17)
msg_bank_unload(9, 0)
