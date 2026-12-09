package main

import "core:dynlib"
import "core:fmt"
import "core:os"
import "core:strings"
import "core:time"
import k2 "deps:karl2d"
import mu "deps:microui"
import "api"

APP_LIB_PATH       :: "./libinfoapp_app.so"
RELOAD_CHECK_SECS  :: 0.25

@(private)
g_mu_ctx: mu.Context

App_Lib :: struct {
	handle:     dynlib.Library,
	procs:      api.App_Procs,
	mtime:      time.Time,
	generation: int,
	tmp_path:   string,
}

load_app_lib :: proc(gen: int) -> (lib: App_Lib, ok: bool) {
	mtime, m_err := os.modification_time_by_path(APP_LIB_PATH)
	if m_err != nil {
		fmt.eprintf("host: cannot stat %s: %v\n", APP_LIB_PATH, m_err)
		return {}, false
	}

	// Copy to a generation-numbered path so dlopen loads the fresh binary instead of a cached handle.
	data, r_err := os.read_entire_file_from_path(APP_LIB_PATH, context.temp_allocator)
	if r_err != nil {
		fmt.eprintf("host: cannot read %s: %v\n", APP_LIB_PATH, r_err)
		return {}, false
	}

	tmp_path := fmt.aprintf("/tmp/libinfoapp_app_%d_%d.so", os.get_pid(), gen)
	if w_err := os.write_entire_file_from_bytes(tmp_path, data); w_err != nil {
		fmt.eprintf("host: cannot write %s: %v\n", tmp_path, w_err)
		delete(tmp_path)
		return {}, false
	}

	handle, l_ok := dynlib.load_library(tmp_path)
	if !l_ok {
		fmt.eprintf("host: dynlib.load_library failed: %s\n", dynlib.last_error())
		_ = os.remove(tmp_path)
		delete(tmp_path)
		return {}, false
	}

	procs: api.App_Procs
	sym_ok := true
	bind :: proc(h: dynlib.Library, name: string, dst: ^$T, ok_flag: ^bool) {
		ptr, found := dynlib.symbol_address(h, name)
		if !found {
			fmt.eprintf("host: missing symbol '%s'\n", name)
			ok_flag^ = false
			return
		}
		dst^ = T(ptr)
	}

	bind(handle, "app_init",         &procs.init,         &sym_ok)
	bind(handle, "app_hot_reloaded", &procs.hot_reloaded, &sym_ok)
	bind(handle, "app_step",         &procs.step,         &sym_ok)
	bind(handle, "app_script_cmd",   &procs.script_cmd,   &sym_ok)
	bind(handle, "app_shutdown",     &procs.shutdown,     &sym_ok)

	if !sym_ok {
		dynlib.unload_library(handle)
		_ = os.remove(tmp_path)
		delete(tmp_path)
		return {}, false
	}

	return App_Lib{
		handle     = handle,
		procs      = procs,
		mtime      = mtime,
		generation = gen,
		tmp_path   = tmp_path,
	}, true
}

unload_app_lib :: proc(lib: ^App_Lib) {
	if lib.handle != nil {
		dynlib.unload_library(lib.handle)
		lib.handle = nil
	}
	if len(lib.tmp_path) > 0 {
		_ = os.remove(lib.tmp_path)
		delete(lib.tmp_path)
		lib.tmp_path = ""
	}
}

main :: proc() {
	old_libs := make([dynamic]App_Lib)
	defer {
		for &ol in old_libs {
			unload_app_lib(&ol)
		}
		delete(old_libs)
	}

	app_lib, lib_ok := load_app_lib(0)
	if !lib_ok {
		fmt.eprintln("host: build the app library first with `make app`")
		return
	}
	defer unload_app_lib(&app_lib)

	k2.init(1280, 800, "InfoApp - System Information", {window_mode = .Windowed_Resizable})
	defer k2.shutdown()

	renderer: Renderer
	init_renderer(&renderer)

	app_mem := app_lib.procs.init(&g_mu_ctx, host_measure_text)
	defer app_lib.procs.shutdown(app_mem)

	perf_mode := false
	script: Script_Runner
	for arg in os.args[1:] {
		if arg == "--perf" {
			perf_mode = true
		} else if strings.has_prefix(arg, "--script=") {
			init_script_runner(&script, strings.trim_prefix(arg, "--script="))
		} else if strings.has_prefix(arg, "--font=") {
			app_lib.procs.script_cmd(app_mem, "font", strings.trim_prefix(arg, "--font="))
		} else if strings.has_prefix(arg, "--section=") {
			app_lib.procs.script_cmd(app_mem, "section", strings.trim_prefix(arg, "--section="))
		}
	}

	last_w := k2.get_screen_width()
	last_h := k2.get_screen_height()
	last_cursor_hand := false
	reload_accum: f64 = 0

	// Instrumentation accumulators (core:time.Stopwatch)
	perf_frames := 0
	perf_draws := 0
	perf_poll_fast_ns: i64 = 0
	perf_poll_slow_ns: i64 = 0
	perf_ui_ns: i64 = 0
	perf_render_ns: i64 = 0
	perf_window_sw: time.Stopwatch
	time.stopwatch_start(&perf_window_sw)

	for k2.update() {
		defer free_all(context.temp_allocator)
		frame_start := time.tick_now()
		perf_frames += 1

		dt_f32 := k2.get_frame_time()

		// Hot-reload check (disabled during --script runs)
		if !script.active {
			reload_accum += f64(dt_f32)
			if reload_accum >= RELOAD_CHECK_SECS {
				reload_accum = 0
				if mtime, err := os.modification_time_by_path(APP_LIB_PATH); err == nil && mtime != app_lib.mtime {
					if next_lib, ok := load_app_lib(app_lib.generation + 1); ok {
						append(&old_libs, app_lib)
						app_lib = next_lib
						app_lib.procs.hot_reloaded(app_mem, &g_mu_ctx, host_measure_text)
						fmt.printf("host: hot-reloaded %s (gen %d)\n", APP_LIB_PATH, app_lib.generation)
					}
				}
			}
		}

		if script_step(&script, &app_lib.procs, app_mem) {
			break
		}

		cur_w := k2.get_screen_width()
		cur_h := k2.get_screen_height()
		resized := cur_w != last_w || cur_h != last_h
		last_w = cur_w
		last_h = cur_h

		alt_held := k2.key_is_held(.Left_Alt) || k2.key_is_held(.Right_Alt)
		ctrl_held := k2.key_is_held(.Left_Control) || k2.key_is_held(.Right_Control)
		mp := k2.get_mouse_position()

		feed_mu_input(&g_mu_ctx)

		frame_in := api.Frame_Input{
			screen_w    = i32(cur_w),
			screen_h    = i32(cur_h),
			dt          = dt_f32,
			mouse_pos   = {mp.x, mp.y},
			nav_back    = k2.mouse_button_went_down(k2.Mouse_Button(3)) || (alt_held && k2.key_went_down(.Left)),
			nav_forward = k2.mouse_button_went_down(k2.Mouse_Button(4)) || (alt_held && k2.key_went_down(.Right)),
			font_inc    = ctrl_held && k2.key_went_down(.Equal),
			font_dec    = ctrl_held && k2.key_went_down(.Minus),
			font_reset  = ctrl_held && k2.key_went_down(.N0),
			wheel_x     = k2.get_mouse_wheel_delta_horizontal(),
			wheel_y     = k2.get_mouse_wheel_delta(),
			ctrl_held   = ctrl_held,
			has_events  = len(k2.get_events()) > 0,
			resized     = resized,
		}

		out := app_lib.procs.step(app_mem, &g_mu_ctx, frame_in)
		perf_poll_fast_ns += out.poll_fast_ns
		perf_poll_slow_ns += out.poll_slow_ns
		perf_ui_ns += out.ui_ns

		if out.did_draw {
			if out.want_hand_cursor != last_cursor_hand {
				last_cursor_hand = out.want_hand_cursor
				k2.set_cursor(out.want_hand_cursor ? .Hand : .Default)
			}

			ren_sw: time.Stopwatch
			time.stopwatch_start(&ren_sw)
			k2.clear({23, 25, 29, 255})
			render_mu(&renderer, &g_mu_ctx, out.font_px)
			render_tooltip(&renderer, out, f32(cur_w), f32(cur_h))
			render_copy_toast(&renderer, out)
			script_post_render(&script)
			k2.present()
			time.stopwatch_stop(&ren_sw)
			perf_render_ns += time.duration_nanoseconds(time.stopwatch_duration(ren_sw))
			perf_draws += 1
		}

		if !script.active {
			frame_elapsed := time.tick_since(frame_start)
			target := 16 * time.Millisecond
			if frame_elapsed < target {
				time.sleep(target - frame_elapsed)
			}
		}

		if perf_mode && time.duration_seconds(time.stopwatch_duration(perf_window_sw)) >= 2.0 {
			elapsed := time.duration_seconds(time.stopwatch_duration(perf_window_sw))
			fps := f64(perf_draws) / elapsed
			avg_ui_us := perf_draws > 0 ? f64(perf_ui_ns) / f64(perf_draws) / 1000.0 : 0
			avg_ren_us := perf_draws > 0 ? f64(perf_render_ns) / f64(perf_draws) / 1000.0 : 0
			fmt.printf(
				"[perf %.1fs] loops=%d draws=%d (%.1f draw/s) | ui=%.1fus/f render=%.1fus/f | poll_10Hz=%.2fms poll_1Hz=%.2fms\n",
				elapsed,
				perf_frames,
				perf_draws,
				fps,
				avg_ui_us,
				avg_ren_us,
				f64(perf_poll_fast_ns) / 1e6,
				f64(perf_poll_slow_ns) / 1e6,
			)
			perf_frames = 0
			perf_draws = 0
			perf_poll_fast_ns = 0
			perf_poll_slow_ns = 0
			perf_ui_ns = 0
			perf_render_ns = 0
			time.stopwatch_reset(&perf_window_sw)
			time.stopwatch_start(&perf_window_sw)
		}
	}
}
