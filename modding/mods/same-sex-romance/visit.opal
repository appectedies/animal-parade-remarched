// The 5-heart visit (SC_S001213), made by make.py from your disc's own script: see make.py
game_script(SC_S001213, 0, 94)
!switch(0)
!case(0, answer_go)
!goto(check_2)
check_2:
!case(1, answer_stop)
!goto(answer_hope)
answer_go:
game_script(SC_S001213, 97, 128)
!goto(go_end)
answer_stop:
game_script(SC_S001213, 129, 156)
!goto(stop_end)
answer_hope:
game_script(SC_S001213, 97, 106)
msg(-312, -10, 0, 0, 1, 0)
game_script(SC_S001213, 107, 119)
msg(-311, -10, 0, 0, 1, 0)
game_script(SC_S001213, 120, 127)
add_chara_var(-10, 1, #50)
!goto(stop_end)
go_end:
fade_out(~1f, 0)
cmd_347(0, -10)
go_1:
cmd_347(1, 1)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(go_1_set)
!cmd_00c(go_2)
go_1_set:
set_flag(4421, #1)
set_flag(1184, #1)
set_flag(2062, #0)
!goto(unload)
go_2:
cmd_347(1, 2)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(go_2_set)
!cmd_00c(go_3)
go_2_set:
set_flag(4422, #1)
set_flag(1185, #1)
set_flag(2334, #0)
!goto(unload)
go_3:
cmd_347(1, 3)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(go_3_set)
!cmd_00c(go_4)
go_3_set:
set_flag(4423, #1)
set_flag(1186, #1)
set_flag(2388, #0)
!goto(unload)
go_4:
cmd_347(1, 4)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(go_4_set)
!cmd_00c(go_5)
go_4_set:
set_flag(4424, #1)
set_flag(1187, #1)
set_flag(2442, #0)
!goto(unload)
go_5:
cmd_347(1, 5)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(go_5_set)
!cmd_00c(go_6)
go_5_set:
set_flag(4425, #1)
set_flag(1188, #1)
set_flag(2496, #0)
!goto(unload)
go_6:
cmd_347(1, 6)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(go_6_set)
!cmd_00c(go_7)
go_6_set:
set_flag(4426, #1)
set_flag(1189, #1)
set_flag(2550, #0)
!goto(unload)
go_7:
cmd_347(1, 7)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(go_7_set)
!cmd_00c(go_8)
go_7_set:
set_flag(4427, #1)
set_flag(1190, #1)
set_flag(2604, #0)
!goto(unload)
go_8:
cmd_347(1, 8)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(go_8_set)
!cmd_00c(go_9)
go_8_set:
set_flag(4428, #1)
set_flag(1191, #1)
set_flag(2658, #0)
!goto(unload)
go_9:
cmd_347(1, 9)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(go_9_set)
!cmd_00c(go_10)
go_9_set:
set_flag(4429, #1)
set_flag(1192, #1)
set_flag(2712, #0)
!goto(unload)
go_10:
cmd_347(1, 10)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(go_10_set)
!cmd_00c(go_11)
go_10_set:
set_flag(4430, #1)
set_flag(1193, #1)
set_flag(2766, #0)
!goto(unload)
go_11:
cmd_347(1, 11)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(go_11_set)
!cmd_00c(go_12)
go_11_set:
set_flag(4431, #1)
set_flag(1194, #1)
set_flag(2820, #0)
!goto(unload)
go_12:
cmd_347(1, 12)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(go_12_set)
!cmd_00c(go_13)
go_12_set:
set_flag(4432, #1)
set_flag(1195, #1)
set_flag(2874, #0)
!goto(unload)
go_13:
cmd_347(1, 13)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(go_13_set)
!cmd_00c(go_14)
go_13_set:
set_flag(4433, #1)
set_flag(1196, #1)
set_flag(2928, #0)
!goto(unload)
go_14:
cmd_347(1, 14)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(go_14_set)
!cmd_00c(go_15)
go_14_set:
set_flag(4434, #1)
set_flag(1197, #1)
set_flag(2982, #0)
!goto(unload)
go_15:
cmd_347(1, 15)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(go_15_set)
!cmd_00c(go_16)
go_15_set:
set_flag(4435, #1)
set_flag(1198, #1)
set_flag(3036, #0)
!goto(unload)
go_16:
cmd_347(1, 16)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(go_16_set)
!cmd_00c(unload)
go_16_set:
set_flag(4436, #1)
set_flag(1199, #1)
set_flag(3090, #0)
!goto(unload)
stop_end:
fade_out(~1f, 0)
cmd_347(0, -10)
stop_1:
cmd_347(1, 1)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(stop_1_set)
!cmd_00c(stop_2)
stop_1_set:
set_flag(4421, #1)
set_flag(1200, #1)
!goto(unload)
stop_2:
cmd_347(1, 2)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(stop_2_set)
!cmd_00c(stop_3)
stop_2_set:
set_flag(4422, #1)
set_flag(1201, #1)
!goto(unload)
stop_3:
cmd_347(1, 3)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(stop_3_set)
!cmd_00c(stop_4)
stop_3_set:
set_flag(4423, #1)
set_flag(1202, #1)
!goto(unload)
stop_4:
cmd_347(1, 4)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(stop_4_set)
!cmd_00c(stop_5)
stop_4_set:
set_flag(4424, #1)
set_flag(1203, #1)
!goto(unload)
stop_5:
cmd_347(1, 5)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(stop_5_set)
!cmd_00c(stop_6)
stop_5_set:
set_flag(4425, #1)
set_flag(1204, #1)
!goto(unload)
stop_6:
cmd_347(1, 6)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(stop_6_set)
!cmd_00c(stop_7)
stop_6_set:
set_flag(4426, #1)
set_flag(1205, #1)
!goto(unload)
stop_7:
cmd_347(1, 7)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(stop_7_set)
!cmd_00c(stop_8)
stop_7_set:
set_flag(4427, #1)
set_flag(1206, #1)
!goto(unload)
stop_8:
cmd_347(1, 8)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(stop_8_set)
!cmd_00c(stop_9)
stop_8_set:
set_flag(4428, #1)
set_flag(1207, #1)
!goto(unload)
stop_9:
cmd_347(1, 9)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(stop_9_set)
!cmd_00c(stop_10)
stop_9_set:
set_flag(4429, #1)
set_flag(1208, #1)
!goto(unload)
stop_10:
cmd_347(1, 10)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(stop_10_set)
!cmd_00c(stop_11)
stop_10_set:
set_flag(4430, #1)
set_flag(1209, #1)
!goto(unload)
stop_11:
cmd_347(1, 11)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(stop_11_set)
!cmd_00c(stop_12)
stop_11_set:
set_flag(4431, #1)
set_flag(1210, #1)
!goto(unload)
stop_12:
cmd_347(1, 12)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(stop_12_set)
!cmd_00c(stop_13)
stop_12_set:
set_flag(4432, #1)
set_flag(1211, #1)
!goto(unload)
stop_13:
cmd_347(1, 13)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(stop_13_set)
!cmd_00c(stop_14)
stop_13_set:
set_flag(4433, #1)
set_flag(1212, #1)
!goto(unload)
stop_14:
cmd_347(1, 14)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(stop_14_set)
!cmd_00c(stop_15)
stop_14_set:
set_flag(4434, #1)
set_flag(1213, #1)
!goto(unload)
stop_15:
cmd_347(1, 15)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(stop_15_set)
!cmd_00c(stop_16)
stop_15_set:
set_flag(4435, #1)
set_flag(1214, #1)
!goto(unload)
stop_16:
cmd_347(1, 16)
!cmd_008(0, 0, 0x04000000, 1)
!cmd_00b(stop_16_set)
!cmd_00c(unload)
stop_16_set:
set_flag(4436, #1)
set_flag(1215, #1)
!goto(unload)
unload:
game_script(SC_S001213, 254, 260)
