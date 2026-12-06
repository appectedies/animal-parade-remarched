// TEST: entering Town Hall readies Renee's (villager 1) proposal (event 773's conditions).
msg_bank_load(9, 0)
wait_loaded(0)
fade_in(~1f, 0)
set_chara_var(1, 1, #900)          // affection 900
set_flag(2067, #1)                 // her last heart event seen (the proposal checks this flag)
give_item(1269, 1)                 // the Blue Feather
sys_msg(@ready)
fade_out(~1f, 0)
msg_bank_unload(9, 0)
