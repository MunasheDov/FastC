package ui

import "core:math"
import "core:mem/virtual"
import "core:strconv"
import "core:strings"
import "core:time"
import mu "deps:microui"
import "../api"
import sysinfo "../sysinfo"

POLL_INTERVAL_SECONDS     :: 1.0
CPU_POLL_INTERVAL_SECONDS :: 0.10

FONT_BOLD := mu.Font(rawptr(uintptr(1)))

@(private)
g_measure_text: api.Measure_Text_Proc
@(private)
g_ui_font_size: f32 = DEFAULT_FONT_PX

App_Mem :: struct {
	static_arena:   virtual.Arena,
	info:           sysinfo.System_Info,
	state:          App_State,
	poll_accum:     f64,
	cpu_poll_accum: f64,
	redraw_frames:  int,
}

@(private)
ttf_text_width :: proc(font: mu.Font, str: string) -> i32 {
	if len(str) == 0 || g_measure_text == nil {
		return 0
	}
	return i32(math.ceil(g_measure_text(font == FONT_BOLD, g_ui_font_size, str)))
}

@(private)
ttf_text_height :: proc(font: mu.Font) -> i32 {
	return i32(math.ceil(g_ui_font_size))
}

@(private)
bind_mu_callbacks :: proc(ctx: ^mu.Context, measure: api.Measure_Text_Proc) {
	g_measure_text = measure
	ctx.text_width = ttf_text_width
	ctx.text_height = ttf_text_height
}

@(export)
app_init :: proc(mu_ctx: ^mu.Context, measure: api.Measure_Text_Proc) -> rawptr {
	mem := new(App_Mem)
	_ = virtual.arena_init_growing(&mem.static_arena)
	static_alloc := virtual.arena_allocator(&mem.static_arena)

	sysinfo.collect_static_info(&mem.info, static_alloc)
	sysinfo.poll_cpu_fast(&mem.info)

	mu.init(mu_ctx)
	bind_mu_callbacks(mu_ctx, measure)
	apply_desktop_theme(mu_ctx)

	mem.redraw_frames = 2
	return mem
}

@(export)
app_hot_reloaded :: proc(raw: rawptr, mu_ctx: ^mu.Context, measure: api.Measure_Text_Proc) {
	mem := (^App_Mem)(raw)
	mu.init(mu_ctx)
	bind_mu_callbacks(mu_ctx, measure)
	apply_desktop_theme(mu_ctx)

	// Re-collect static info so no string literals point into an older .so's .rodata.
	static_alloc := virtual.arena_allocator(&mem.static_arena)
	virtual.arena_free_all(&mem.static_arena)
	mem.info = {}
	sysinfo.collect_static_info(&mem.info, static_alloc)
	sysinfo.poll_cpu_fast(&mem.info)
	mem.state.tooltip_text = ""
	mem.redraw_frames = max(mem.redraw_frames, 2)
}

@(export)
app_script_cmd :: proc(raw: rawptr, cmd: string, arg: string) {
	mem := (^App_Mem)(raw)
	state := &mem.state

	switch cmd {
	case "section":
		switch strings.to_lower(arg, context.temp_allocator) {
		case "summary":     state.active_section = .Summary
		case "cpu":         state.active_section = .Cpu
		case "memory":      state.active_section = .Memory
		case "motherboard": state.active_section = .Motherboard
		case "storage":     state.active_section = .Storage
		case "graphics":    state.active_section = .Graphics
		case "network":     state.active_section = .Network
		case "os":          state.active_section = .Os
		}
		mem.redraw_frames = max(mem.redraw_frames, 2)

	case "font":
		if v, ok := strconv.parse_f32(arg); ok {
			state.font_px = v
			mem.redraw_frames = max(mem.redraw_frames, 2)
		}

	case "viz":
		switch strings.to_lower(arg, context.temp_allocator) {
		case "heat":      state.cpu_viz_mode = .Heat_Strip
		case "sparkline": state.cpu_viz_mode = .Sparkline
		case "horizon":   state.cpu_viz_mode = .Horizon
		}
		mem.redraw_frames = max(mem.redraw_frames, 2)

	case "ramp":
		switch strings.to_lower(arg, context.temp_allocator) {
		case "grayscale": state.heat_ramp = .Grayscale
		case "mako":      state.heat_ramp = .Mako
		case "viridis":   state.heat_ramp = .Viridis
		case "inferno":   state.heat_ramp = .Inferno
		case "magma":     state.heat_ramp = .Magma
		case "cividis":   state.heat_ramp = .Cividis
		case "rocket":    state.heat_ramp = .Rocket
		}
		mem.redraw_frames = max(mem.redraw_frames, 2)

	case "scroll":
		if y, ok := strconv.parse_int(arg); ok {
			state.scroll_override_y = i32(y)
			state.has_scroll_override = true
			mem.redraw_frames = max(mem.redraw_frames, 2)
		}

	case "flags":
		state.force_flags_open = strings.to_lower(arg, context.temp_allocator) == "open"
		mem.redraw_frames = max(mem.redraw_frames, 2)

	case "redraw":
		mem.redraw_frames = max(mem.redraw_frames, 2)
	}
}

@(private)
step_smooth_scroll :: proc(rem, accum: ^f32, dt: f32) -> i32 {
	if abs(rem^) < 0.25 {
		rem^ = 0
		accum^ = 0
		return 0
	}
	alpha := 1.0 - math.exp(-clamp(dt, 0.001, 0.05) * 18.0)
	delta := rem^ * alpha
	rem^ -= delta
	accum^ += delta
	whole := i32(accum^)
	accum^ -= f32(whole)
	return whole
}

@(export)
app_step :: proc(raw: rawptr, mu_ctx: ^mu.Context, input: api.Frame_Input) -> api.Frame_Output {
	mem := (^App_Mem)(raw)
	state := &mem.state
	out: api.Frame_Output

	dt := f64(input.dt)
	state.mouse_pos = input.mouse_pos

	// Ctrl + Wheel scales font; otherwise smooth exponential scroll
	if input.ctrl_held && input.wheel_y != 0 {
		adjust_font_px(state, input.wheel_y > 0 ? FONT_PX_STEP : -FONT_PX_STEP)
		mem.redraw_frames = max(mem.redraw_frames, 2)
	} else {
		if input.wheel_y != 0 { state.scroll_rem_y += input.wheel_y * -96.0 }
		if input.wheel_x != 0 { state.scroll_rem_x += input.wheel_x * -96.0 }
	}

	if state.copy_toast_timer > 0 {
		state.copy_toast_timer = max(state.copy_toast_timer - input.dt, 0)
		mem.redraw_frames = max(mem.redraw_frames, 2)
	}
	if abs(state.scroll_rem_y) >= 0.25 || abs(state.scroll_rem_x) >= 0.25 {
		mem.redraw_frames = max(mem.redraw_frames, 1)
	}
	if input.has_events || input.resized {
		mem.redraw_frames = max(mem.redraw_frames, 2)
	}

	// Polling
	if !state.live_paused {
		mem.cpu_poll_accum += dt
		if mem.cpu_poll_accum >= CPU_POLL_INTERVAL_SECONDS {
			sw: time.Stopwatch
			time.stopwatch_start(&sw)
			sysinfo.poll_cpu_fast(&mem.info)
			time.stopwatch_stop(&sw)
			out.poll_fast_ns = time.duration_nanoseconds(time.stopwatch_duration(sw))
			mem.cpu_poll_accum = 0
			cur_sec := shown_section(state)
			if cur_sec == .Summary || cur_sec == .Cpu {
				mem.redraw_frames = max(mem.redraw_frames, 1)
			}
		}
		mem.poll_accum += dt
		if mem.poll_accum >= POLL_INTERVAL_SECONDS {
			sw: time.Stopwatch
			time.stopwatch_start(&sw)
			sysinfo.poll_live_metrics(&mem.info, mem.poll_accum)
			time.stopwatch_stop(&sw)
			out.poll_slow_ns = time.duration_nanoseconds(time.stopwatch_duration(sw))
			mem.poll_accum = 0
			mem.redraw_frames = max(mem.redraw_frames, 1)
		}
	}

	if mem.redraw_frames > 0 {
		mem.redraw_frames -= 1
		out.did_draw = true

		// Integrate smooth scroll into microui
		sx := step_smooth_scroll(&state.scroll_rem_x, &state.scroll_accum_x, input.dt)
		sy := step_smooth_scroll(&state.scroll_rem_y, &state.scroll_accum_y, input.dt)
		if sx != 0 || sy != 0 {
			mu.input_scroll(mu_ctx, sx, sy)
		}

		font_px := effective_font_px(state)
		g_ui_font_size = math.floor(font_px)

		ui_sw: time.Stopwatch
		time.stopwatch_start(&ui_sw)
		mu.begin(mu_ctx)
		actions := draw_app(mu_ctx, state, &mem.info, input)
		mu.end(mu_ctx)
		time.stopwatch_stop(&ui_sw)
		out.ui_ns = time.duration_nanoseconds(time.stopwatch_duration(ui_sw))

		if actions.request_refresh {
			static_alloc := virtual.arena_allocator(&mem.static_arena)
			virtual.arena_free_all(&mem.static_arena)
			mem.info = {}
			sysinfo.collect_static_info(&mem.info, static_alloc)
			sysinfo.poll_cpu_fast(&mem.info)
			mem.poll_accum = 0
			mem.redraw_frames = max(mem.redraw_frames, 2)
		}
		if effective_font_px(state) != font_px {
			mem.redraw_frames = max(mem.redraw_frames, 2)
		}
	}

	out.want_hand_cursor = state.hovering_clickable
	out.font_px = effective_font_px(state)
	out.tooltip_text = state.tooltip_text
	out.copy_toast_timer = state.copy_toast_timer
	out.copy_toast_pos = state.copy_toast_pos
	return out
}

@(export)
app_shutdown :: proc(raw: rawptr) {
	if raw == nil {
		return
	}
	mem := (^App_Mem)(raw)
	virtual.arena_destroy(&mem.static_arena)
	free(mem)
}
