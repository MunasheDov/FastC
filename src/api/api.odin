package api

import mu "deps:microui"

Vec2 :: [2]f32

Measure_Text_Proc :: #type proc(is_bold: bool, font_px: f32, text: string) -> f32

Frame_Input :: struct {
	screen_w:     i32,
	screen_h:     i32,
	dt:           f32,
	mouse_pos:    Vec2,
	nav_back:     bool,
	nav_forward:  bool,
	font_inc:     bool,
	font_dec:     bool,
	font_reset:   bool,
	wheel_x:      f32,
	wheel_y:      f32,
	ctrl_held:    bool,
	has_events:   bool,
	resized:      bool,
}

Frame_Output :: struct {
	did_draw:         bool,
	want_hand_cursor: bool,
	font_px:          f32,
	tooltip_text:     string,
	copy_toast_timer: f32,
	copy_toast_pos:   Vec2,
	poll_fast_ns:     i64,
	poll_slow_ns:     i64,
	ui_ns:            i64,
}

// Host <-> App DLL function table (bound via core:dynlib in dev, or statically in release).
App_Procs :: struct {
	init:         proc(mu_ctx: ^mu.Context, measure: Measure_Text_Proc) -> rawptr,
	hot_reloaded: proc(mem: rawptr, mu_ctx: ^mu.Context, measure: Measure_Text_Proc),
	step:         proc(mem: rawptr, mu_ctx: ^mu.Context, input: Frame_Input) -> Frame_Output,
	script_cmd:   proc(mem: rawptr, cmd: string, arg: string),
	shutdown:     proc(mem: rawptr),
}
