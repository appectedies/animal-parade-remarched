// TEST: entering Town Hall sets Hamilton's (17) affection to 600.
msg_bank_load(9, 0)
wait_loaded(0)
fade_in(~1f, 0)
set_chara_var(17, 1, #600)
sys_msg(@done)
fade_out(~1f, 0)
msg_bank_unload(9, 0)
