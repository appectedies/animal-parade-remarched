// TEST: the proposal needs world variable 85 (the house's upgrade level) at 1 or more.
msg_bank_load(9, 0)
wait_loaded(0)
fade_in(~1f, 0)
set_var(85, #1)
sys_msg(@house_done)
fade_out(~1f, 0)
msg_bank_unload(9, 0)
