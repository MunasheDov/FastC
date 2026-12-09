package ui

import "core:fmt"
import mu "deps:microui"
import "../api"
import sysinfo "../sysinfo"

COPY_TOAST_DURATION :: f32(1.1)
DEFAULT_FONT_PX     :: f32(16.0)
MIN_FONT_PX         :: f32(12.0)
MAX_FONT_PX         :: f32(28.0)
FONT_PX_STEP        :: f32(2.0)

Section :: enum {
	Summary,
	Cpu,
	Memory,
	Motherboard,
	Storage,
	Graphics,
	Network,
	Os,
}

SECTION_LABELS :: [Section]string{
	.Summary     = "Summary",
	.Cpu         = "CPU",
	.Memory      = "Memory",
	.Motherboard = "Motherboard",
	.Storage     = "Storage",
	.Graphics    = "Graphics",
	.Network     = "Network",
	.Os          = "OS / System",
}

Cpu_Viz_Mode :: enum {
	Heat_Strip,
	Sparkline,
	Horizon,
}

CPU_VIZ_LABELS :: [Cpu_Viz_Mode]string{
	.Heat_Strip = "Heat Strip",
	.Sparkline  = "Sparkline",
	.Horizon    = "Horizon",
}

// ZII-valid UI state.
App_State :: struct {
	active_section:      Section,
	preview_section:     Maybe(Section),
	safe_tri_active:     bool,
	safe_tri_anchor:     api.Vec2,
	safe_tri_top:        api.Vec2,
	safe_tri_bot:        api.Vec2,
	cpu_viz_mode:        Cpu_Viz_Mode,
	heat_ramp:           Color_Ramp,
	preview_ramp:        Maybe(Color_Ramp),
	font_px:             f32, // 0 => DEFAULT_FONT_PX
	scroll_override_y:   i32,
	has_scroll_override: bool,
	scroll_rem_x:        f32,
	scroll_rem_y:        f32,
	scroll_accum_x:      f32,
	scroll_accum_y:      f32,
	force_flags_open:    bool,
	history:             [64]Section,
	history_len:         int,
	history_idx:         int,
	live_paused:         bool,
	mouse_pos:           api.Vec2,
	copy_toast_timer:    f32,
	copy_toast_pos:      api.Vec2,
	hovering_clickable:  bool,
	tooltip_text:        string,
}

effective_font_px :: proc(state: ^App_State) -> f32 {
	if state.font_px <= 0 {
		return DEFAULT_FONT_PX
	}
	return clamp(state.font_px, MIN_FONT_PX, MAX_FONT_PX)
}

@(private)
point_in_triangle :: proc(p, a, b, c: api.Vec2) -> bool {
	cross :: proc(o, u, v: api.Vec2) -> f32 {
		return (u.x - o.x) * (v.y - o.y) - (u.y - o.y) * (v.x - o.x)
	}
	d1 := cross(p, a, b)
	d2 := cross(p, b, c)
	d3 := cross(p, c, a)
	has_neg := (d1 < 0) || (d2 < 0) || (d3 < 0)
	has_pos := (d1 > 0) || (d2 > 0) || (d3 > 0)
	return !(has_neg && has_pos)
}

shown_section :: proc(state: ^App_State) -> Section {
	if s, ok := state.preview_section.?; ok {
		return s
	}
	return state.active_section
}

active_heat_ramp :: proc(state: ^App_State) -> Color_Ramp {
	if r, ok := state.preview_ramp.?; ok {
		return r
	}
	return state.heat_ramp
}

adjust_font_px :: proc(state: ^App_State, delta: f32) {
	cur := effective_font_px(state)
	state.font_px = clamp(cur + delta, MIN_FONT_PX, MAX_FONT_PX)
}

navigate_to :: proc(state: ^App_State, target: Section) {
	if state.history_len == 0 {
		state.history[0] = state.active_section
		state.history_len = 1
		state.history_idx = 0
	}
	if state.active_section == target {
		return
	}
	// Truncate any forward history when navigating to a new section
	state.history_len = state.history_idx + 1
	if state.history_len < len(state.history) {
		state.history[state.history_len] = target
		state.history_idx = state.history_len
		state.history_len += 1
	} else {
		// Shift left if full
		for i in 1 ..< len(state.history) {
			state.history[i - 1] = state.history[i]
		}
		state.history[len(state.history) - 1] = target
		state.history_idx = len(state.history) - 1
	}
	state.active_section = target
	state.scroll_override_y = 0
	state.has_scroll_override = true
	state.scroll_rem_y = 0
}

navigate_back :: proc(state: ^App_State) {
	if state.history_idx > 0 {
		state.history_idx -= 1
		state.active_section = state.history[state.history_idx]
		state.scroll_override_y = 0
		state.has_scroll_override = true
		state.scroll_rem_y = 0
	}
}

navigate_forward :: proc(state: ^App_State) {
	if state.history_idx + 1 < state.history_len {
		state.history_idx += 1
		state.active_section = state.history[state.history_idx]
		state.scroll_override_y = 0
		state.has_scroll_override = true
		state.scroll_rem_y = 0
	}
}

Frame_Actions :: struct {
	request_refresh: bool,
}

// Immediate-mode root UI: fills the entire viewport with a classical desktop layout.
draw_app :: proc(
	ctx: ^mu.Context,
	state: ^App_State,
	info: ^sysinfo.System_Info,
	input: api.Frame_Input,
) -> Frame_Actions {
	actions: Frame_Actions
	state.hovering_clickable = false
	state.tooltip_text = ""

	screen_w := input.screen_w
	screen_h := input.screen_h

	if input.nav_back {
		navigate_back(state)
	}
	if input.nav_forward {
		navigate_forward(state)
	}
	if input.font_inc {
		adjust_font_px(state, FONT_PX_STEP)
	} else if input.font_dec {
		adjust_font_px(state, -FONT_PX_STEP)
	} else if input.font_reset {
		state.font_px = DEFAULT_FONT_PX
	}

	// Keep microui's built-in style metrics (treenode, header, label) in sync with active font size
	ctx.style.size.y = row_height()
	ctx.style.title_height = header_height()
	ctx.style.indent = i32(effective_font_px(state)) + 4

	opts := mu.Options{.NO_TITLE, .NO_RESIZE, .NO_CLOSE, .NO_SCROLL}
	if mu.begin_window(ctx, "InfoAppRoot", mu.Rect{0, 0, screen_w, screen_h}, opts) {
		win := mu.get_current_container(ctx)
		win.rect = mu.Rect{0, 0, screen_w, screen_h}

		// --- Top Toolbar (every width measured from current font size; no redundant app title) ---
		cur_font := effective_font_px(state)
		tb_h := i32(cur_font) + 12
		w_nav := text_w("<") + 20
		w_font_btn := text_w("Font: 28px") + 18
		w_live := text_w("Live: PAUSED") + 18
		w_refresh := text_w("Refresh") + 22
		sp := ctx.style.spacing
		right_cluster := w_font_btn + w_live + w_refresh + sp * 3
		mu.layout_row(ctx, {w_nav, w_nav, -right_cluster, w_font_btn, w_live, -1}, tb_h)

		can_back := state.history_idx > 0
		can_fwd := state.history_idx + 1 < state.history_len
		if stateful_button(ctx, "<", can_back) {
			navigate_back(state)
		}
		if mu.mouse_over(ctx, ctx.last_rect) {
			set_tooltip(state, can_back ? "Navigate back (Mouse Back / Alt+Left)" : "No previous view in history")
		}
		if stateful_button(ctx, ">", can_fwd) {
			navigate_forward(state)
		}
		if mu.mouse_over(ctx, ctx.last_rect) {
			set_tooltip(state, can_fwd ? "Navigate forward (Mouse Forward / Alt+Right)" : "No forward view in history")
		}

		mu.label(ctx, fmt.tprintf("%s  |  Uptime: %s", info.os.hostname, sysinfo.format_uptime(info.os.uptime_seconds)))

		font_size_picker(ctx, state)

		live_label := state.live_paused ? "Live: PAUSED" : "Live: ON"
		paused_tint := state.live_paused ? mu.Color{130, 88, 32, 255} : mu.Color{}
		if stateful_button(ctx, live_label, true, paused_tint) {
			state.live_paused = !state.live_paused
		}
		if mu.mouse_over(ctx, ctx.last_rect) {
			set_tooltip(state, "Pause or resume live metric polling (CPU 10 Hz, other 1 Hz)")
		}
		if .SUBMIT in mu.button(ctx, "Refresh") {
			actions.request_refresh = true
		}
		if mu.mouse_over(ctx, ctx.last_rect) {
			set_tooltip(state, "Re-scan all static hardware inventory")
		}

		// --- Main Split: Sidebar + Detail Pane ---
		sidebar_w := max(text_w("Motherboard") + 32, 160)
		mu.layout_row(ctx, {sidebar_w, -1}, -1)

		// Left Sidebar (zero dead gaps between navigation items)
		saved_panel_bg := ctx.style.colors[.PANEL_BG]
		saved_pad := ctx.style.padding
		saved_spc := ctx.style.spacing
		ctx.style.colors[.PANEL_BG] = THEME_SIDEBAR_BG
		ctx.style.padding = 1
		ctx.style.spacing = 0
		mu.begin_panel(ctx, "SidebarPanel")
		ctx.style.colors[.PANEL_BG] = saved_panel_bg

		sb_rect := mu.get_current_container(ctx).rect
		mp := input.mouse_pos
		content_left_x := f32(sb_rect.x + sb_rect.w)

		// Update Safe Triangle: stay active only while moving diagonally right toward ContentPanel.
		if state.safe_tri_active {
			in_tri := point_in_triangle(mp, state.safe_tri_anchor, state.safe_tri_top, state.safe_tri_bot)
			if mp.x >= content_left_x || mp.x < state.safe_tri_anchor.x - 4 || !in_tri {
				state.safe_tri_active = false
			}
		}

		section_labels := SECTION_LABELS
		hovered_any_nav := false
		for sec in Section {
			clicked, hovered := nav_button(ctx, state, section_labels[sec], state.active_section == sec)
			if hovered && !state.safe_tri_active {
				state.preview_section = sec
				hovered_any_nav = true
			}
			if clicked {
				navigate_to(state, sec)
				state.preview_section = nil
				hovered_any_nav = false
				// Anchor safe triangle from click point to ContentPanel's left edge
				state.safe_tri_active = true
				state.safe_tri_anchor = {mp.x - 2, mp.y}
				state.safe_tri_top = {content_left_x, f32(sb_rect.y)}
				state.safe_tri_bot = {content_left_x, f32(sb_rect.y + sb_rect.h)}
			}
		}
		if !hovered_any_nav {
			state.preview_section = nil
		}
		mu.end_panel(ctx)
		ctx.style.padding = saved_pad
		ctx.style.spacing = saved_spc

		// Right Main Content Pane
		mu.begin_panel(ctx, "ContentPanel")
		if state.has_scroll_override {
			cnt := mu.get_current_container(ctx)
			cnt.scroll.y = state.scroll_override_y
			state.has_scroll_override = false
		}
		switch shown_section(state) {
		case .Summary:     draw_summary_view(ctx, state, info)
		case .Cpu:         draw_cpu_view(ctx, state, info)
		case .Memory:      draw_memory_view(ctx, state, info)
		case .Motherboard: draw_motherboard_view(ctx, state, info)
		case .Storage:     draw_storage_view(ctx, state, info)
		case .Graphics:    draw_graphics_view(ctx, state, info)
		case .Network:     draw_network_view(ctx, state, info)
		case .Os:          draw_os_view(ctx, state, info)
		}
		mu.end_panel(ctx)

		mu.end_window(ctx)
	}

	return actions
}

// ---------------------------------------------------------------------------
// Summary Overview (Default Landing View)
// ---------------------------------------------------------------------------

@(private)
draw_summary_view :: proc(ctx: ^mu.Context, state: ^App_State, info: ^sysinfo.System_Info) {
	// Store-listing minimal spec line (precomputed in static arena; click to copy)
	summary_banner(ctx, state, info.summary_line)

	// CPU
	if section_link_header(ctx, state, "CPU") {
		navigate_to(state, .Cpu)
	}
	kv_row(ctx, state, "Processor", info.cpu.model_name, alt = false)
	kv_row(
		ctx,
		state,
		"Cores / Threads",
		fmt.tprintf("%d Physical / %d Logical (%s)", info.cpu.physical_cores, info.cpu.logical_cores, info.cpu.architecture),
		alt = true,
	)
	speed_str: string
	if info.cpu.avg_mhz > 0 || info.cpu.max_mhz > 0 {
		speed_str = fmt.tprintf(
			"%s avg  (Max: %s)",
			sysinfo.format_freq_mhz(info.cpu.avg_mhz),
			sysinfo.format_freq_mhz(info.cpu.max_mhz),
		)
	} else {
		speed_str = "N/A (not exposed by host/VM)"
	}
	if info.cpu.has_temp {
		speed_str = fmt.tprintf("%s  |  Temp: %.1f C", speed_str, info.cpu.temp_celsius)
	}
	kv_row(ctx, state, "Clock / Temp", speed_str, alt = false)
	draw_total_cpu_meter(ctx, state, &info.cpu, label = "CPU Load", label_w = default_label_w())

	// Memory
	if section_link_header(ctx, state, "Memory") {
		navigate_to(state, .Memory)
	}
	ram_frac := info.ram.total_bytes > 0 ? f64(info.ram.used_bytes) / f64(info.ram.total_bytes) : 0
	usage_bar(
		ctx,
		state,
		"RAM Usage",
		ram_frac,
		fmt.tprintf(
			"%s / %s (%.1f%%)",
			sysinfo.format_bytes(info.ram.used_bytes),
			sysinfo.format_bytes(info.ram.total_bytes),
			ram_frac * 100.0,
		),
		tooltip = "Used physical RAM (MemTotal - MemAvailable from /proc/meminfo)",
	)

	// Motherboard
	if section_link_header(ctx, state, "Motherboard / BIOS") {
		navigate_to(state, .Motherboard)
	}
	kv_row(ctx, state, "Board", fmt.tprintf("%s %s", info.motherboard.vendor, info.motherboard.name), alt = false)
	kv_row(ctx, state, "BIOS", fmt.tprintf("%s %s (%s)", info.motherboard.bios_vendor, info.motherboard.bios_version, info.motherboard.bios_date), alt = true)

	// Graphics
	if section_link_header(ctx, state, "Graphics") {
		navigate_to(state, .Graphics)
	}
	if len(info.gpus) == 0 {
		kv_row(ctx, state, "GPU", "No DRM graphics adapters detected")
	} else {
		for gpu, i in info.gpus {
			val := fmt.tprintf("%s (Device %s, Driver: %s)", gpu.vendor, gpu.device_id, gpu.driver)
			if gpu.has_vram {
				val = fmt.tprintf("%s, VRAM: %s", val, sysinfo.format_bytes(gpu.vram_bytes))
			}
			kv_row(ctx, state, gpu.card_name, val, alt = (i % 2 == 1))
		}
	}

	// Storage
	if section_link_header(ctx, state, "Storage") {
		navigate_to(state, .Storage)
	}
	if len(info.storage) == 0 {
		kv_row(ctx, state, "Drives", "No physical block devices detected")
	} else {
		for dev, i in info.storage {
			kv_row(
				ctx,
				state,
				fmt.tprintf("/dev/%s (%s)", dev.name, dev.kind),
				fmt.tprintf("%s  -  %s", dev.model, sysinfo.format_bytes(dev.size_bytes)),
				alt = (i % 2 == 1),
			)
		}
	}

	// Network
	if section_link_header(ctx, state, "Network Interfaces") {
		navigate_to(state, .Network)
	}
	if len(info.interfaces) == 0 {
		kv_row(ctx, state, "Interfaces", "None detected")
	} else {
		for iface, i in info.interfaces {
			if iface.name == "lo" {
				continue
			}
			kind := iface.is_wireless ? "Wi-Fi" : "Ethernet"
			kv_row(
				ctx,
				state,
				fmt.tprintf("%s (%s)", iface.name, kind),
				fmt.tprintf(
					"State: %s  |  Link: %s  |  RX: %s  TX: %s",
					iface.operstate,
					sysinfo.format_link_speed(iface.speed_mbps),
					sysinfo.format_rate(iface.rx_bytes_per_s),
					sysinfo.format_rate(iface.tx_bytes_per_s),
				),
				alt = (i % 2 == 1),
			)
		}
	}

	// OS
	if section_link_header(ctx, state, "Operating System") {
		navigate_to(state, .Os)
	}
	kv_row(ctx, state, "Distribution", info.os.distro_name, alt = false)
	kv_row(ctx, state, "Kernel", fmt.tprintf("%s (%s)", info.os.kernel_release, info.os.architecture), alt = true)
}

// ---------------------------------------------------------------------------
// Detail Views
// ---------------------------------------------------------------------------

@(private)
draw_cpu_viz_switcher :: proc(ctx: ^mu.Context, state: ^App_State) {
	bh := i32(effective_font_px(state)) + 10
	w0 := text_w("Heat Strip") + 20
	w1 := text_w("Sparkline") + 20
	w2 := text_w("Horizon") + 20
	w_ramp := text_w("Grayscale") + 90
	mu.layout_row(ctx, {w0, w1, w2, w_ramp}, bh)
	labels := CPU_VIZ_LABELS
	for mode in Cpu_Viz_Mode {
		selected := state.cpu_viz_mode == mode
		saved := ctx.style.colors[.BUTTON]
		if selected {
			ctx.style.colors[.BUTTON] = THEME_ACCENT_DARK
		}
		if .SUBMIT in mu.button(ctx, labels[mode]) {
			state.cpu_viz_mode = mode
		}
		ctx.style.colors[.BUTTON] = saved
	}
	ramp_picker(ctx, state)
}

@(private)
draw_cpu_graph_row :: proc(
	ctx: ^mu.Context,
	state: ^App_State,
	label: string,
	history: []f32,
	head: int,
	pct_str: string,
	clock_str: string,
	label_w: i32,
	pct_w: i32,
	clock_w: i32,
) {
	ramp := active_heat_ramp(state)
	switch state.cpu_viz_mode {
	case .Heat_Strip:
		heat_strip_row(ctx, state, label, history, head, pct_str, clock_str, ramp, label_w, pct_w, clock_w)
	case .Sparkline:
		sparkline_row(ctx, state, label, history, head, pct_str, clock_str, ramp, label_w, pct_w, clock_w)
	case .Horizon:
		horizon_row(ctx, state, label, history, head, pct_str, clock_str, ramp, label_w, pct_w, clock_w)
	}
}

@(private)
draw_total_cpu_meter :: proc(ctx: ^mu.Context, state: ^App_State, cpu: ^sysinfo.Cpu_Info, label: string, label_w: i32) {
	pct_str := fmt.tprintf("%.1f%%", cpu.display_peak_total)
	pw := text_w("100.0%") + 14
	draw_cpu_graph_row(ctx, state, label, cpu.total_history[:], cpu.history_head, pct_str, "", label_w, pw, 0)
}

@(private)
draw_cpu_view :: proc(ctx: ^mu.Context, state: ^App_State, info: ^sysinfo.System_Info) {
	section_header(ctx, "Processor Specification", first = true)
	kv_row(ctx, state, "Model Name", info.cpu.model_name, alt = false)
	kv_row(ctx, state, "Vendor ID", info.cpu.vendor_id, alt = true)
	kv_row(ctx, state, "Architecture", info.cpu.architecture, alt = false)
	kv_row(ctx, state, "Physical Cores", fmt.tprintf("%d", info.cpu.physical_cores), alt = true)
	kv_row(ctx, state, "Logical Threads", fmt.tprintf("%d", info.cpu.logical_cores), alt = false)
	kv_row(ctx, state, "Base Frequency", sysinfo.format_freq_mhz(info.cpu.base_mhz), alt = true)
	kv_row(ctx, state, "Max Frequency", sysinfo.format_freq_mhz(info.cpu.max_mhz), alt = false)
	kv_row(ctx, state, "Current Avg Clock", sysinfo.format_freq_mhz(info.cpu.avg_mhz), alt = true)
	if info.cpu.has_temp {
		kv_row(ctx, state, "Package Temp", fmt.tprintf("%.1f C", info.cpu.temp_celsius), alt = false)
	}
	draw_total_cpu_meter(ctx, state, &info.cpu, label = "Total Load", label_w = default_label_w())

	if len(info.cpu.caches) > 0 {
		section_header(ctx, "Cache Hierarchy")
		for c, i in info.cpu.caches {
			kv_row(ctx, state, fmt.tprintf("L%d %s", c.level, c.type), c.size, alt = (i % 2 == 1))
		}
	}

	section_header(ctx, "Per-Core Live Clocks & Utilization")
	draw_cpu_viz_switcher(ctx, state)

	core_lw := text_w("Core 99") + 22
	pct_w := text_w("100.0%") + 14
	show_clocks := info.cpu.avg_mhz > 0
	clock_w := show_clocks ? text_w("9.99 GHz") + 16 : 0
	for i in 0 ..< len(info.cpu.per_core_history) {
		pk := info.cpu.per_core_display_peak[i]
		mhz := i < len(info.cpu.per_core_mhz) ? info.cpu.per_core_mhz[i] : 0
		pct_str := fmt.tprintf("%.1f%%", pk)
		clock_str := show_clocks ? sysinfo.format_freq_mhz(mhz) : ""
		draw_cpu_graph_row(
			ctx,
			state,
			fmt.tprintf("Core %02d", i),
			info.cpu.per_core_history[i][:],
			info.cpu.history_head,
			pct_str,
			clock_str,
			core_lw,
			pct_w,
			clock_w,
		)
	}

	section_header(ctx, "Instruction Set Extensions")
	if len(info.cpu.simd_summary) > 0 {
		kv_row(ctx, state, "SIMD / Vector", info.cpu.simd_summary, alt = false)
	}
	if len(info.cpu.crypto_summary) > 0 {
		kv_row(ctx, state, "Crypto / Security", info.cpu.crypto_summary, alt = true)
	}
	if len(info.cpu.virt_summary) > 0 {
		kv_row(ctx, state, "Virtualization", info.cpu.virt_summary, alt = false)
	}

	flags_opt := state.force_flags_open ? mu.Options{.EXPANDED} : mu.Options{}
	if .ACTIVE in mu.begin_treenode(ctx, fmt.tprintf("All CPU Flags (%d)", len(info.cpu.all_flags)), flags_opt) {
		flag_grid(ctx, state, info.cpu.all_flags)
		mu.end_treenode(ctx)
	}
}

@(private)
draw_memory_view :: proc(ctx: ^mu.Context, state: ^App_State, info: ^sysinfo.System_Info) {
	section_header(ctx, "System Memory (RAM)", first = true)
	ram_frac := info.ram.total_bytes > 0 ? f64(info.ram.used_bytes) / f64(info.ram.total_bytes) : 0
	usage_bar(ctx, state, "Utilization", ram_frac, fmt.tprintf("%.1f%%", ram_frac * 100.0), tooltip = "Active physical RAM usage excluding reclaimable page cache")
	kv_row(ctx, state, "Total Physical", sysinfo.format_bytes(info.ram.total_bytes), alt = false, tooltip = "Total usable physical RAM reported by the kernel")
	kv_row(ctx, state, "Used", sysinfo.format_bytes(info.ram.used_bytes), alt = true, tooltip = "MemTotal minus MemAvailable (memory actively used by apps/kernel)")
	kv_row(ctx, state, "Available", sysinfo.format_bytes(info.ram.available_bytes), alt = false, tooltip = "Estimated RAM available for starting new applications without swapping")
	kv_row(ctx, state, "Page Cache", sysinfo.format_bytes(info.ram.cached_bytes), alt = true, tooltip = "RAM used by Linux to cache disk files; reclaimed automatically when needed")
	kv_row(ctx, state, "Buffers", sysinfo.format_bytes(info.ram.buffers_bytes), alt = false, tooltip = "RAM used for raw block-device metadata buffers")

	section_header(ctx, "Swap Memory")
	if info.ram.swap_total > 0 {
		swap_frac := f64(info.ram.swap_used) / f64(info.ram.swap_total)
		usage_bar(
			ctx,
			state,
			"Swap Used",
			swap_frac,
			fmt.tprintf("%s / %s (%.1f%%)", sysinfo.format_bytes(info.ram.swap_used), sysinfo.format_bytes(info.ram.swap_total), swap_frac * 100.0),
			tooltip = "Disk-backed virtual memory currently in use",
		)
	} else {
		kv_row(ctx, state, "Swap", "Disabled / 0 B")
	}
}

@(private)
draw_motherboard_view :: proc(ctx: ^mu.Context, state: ^App_State, info: ^sysinfo.System_Info) {
	section_header(ctx, "Motherboard (DMI / SMBIOS)", first = true)
	kv_row(ctx, state, "Manufacturer", info.motherboard.vendor, alt = false)
	kv_row(ctx, state, "Product Name", info.motherboard.name, alt = true)
	kv_row(ctx, state, "Version", info.motherboard.version, alt = false)
	kv_row(ctx, state, "Chassis Type", info.motherboard.chassis_type, alt = true)

	section_header(ctx, "BIOS / UEFI Firmware")
	kv_row(ctx, state, "Vendor", info.motherboard.bios_vendor, alt = false)
	kv_row(ctx, state, "Version", info.motherboard.bios_version, alt = true)
	kv_row(ctx, state, "Release Date", info.motherboard.bios_date, alt = false)
}

@(private)
draw_storage_view :: proc(ctx: ^mu.Context, state: ^App_State, info: ^sysinfo.System_Info) {
	section_header(ctx, "Physical Block Devices", first = true)
	if len(info.storage) == 0 {
		kv_row(ctx, state, "Devices", "None detected")
	} else {
		for dev, i in info.storage {
			kv_row(ctx, state, fmt.tprintf("/dev/%s", dev.name), fmt.tprintf("%s  (%s, %s)", dev.model, dev.kind, sysinfo.format_bytes(dev.size_bytes)), alt = (i % 2 == 1))
		}
	}

	section_header(ctx, "Mounted Filesystems")
	if len(info.mounts) == 0 {
		kv_row(ctx, state, "Mounts", "None detected")
	} else {
		mount_lw := default_label_w()
		for m in info.mounts {
			ml := fmt.tprintf("%s (%s)", m.mount_point, m.fs_type)
			mount_lw = max(mount_lw, text_w(ml) + 20)
		}
		for m in info.mounts {
			frac := m.total_bytes > 0 ? f64(m.used_bytes) / f64(m.total_bytes) : 0
			usage_bar(
				ctx,
				state,
				fmt.tprintf("%s (%s)", m.mount_point, m.fs_type),
				frac,
				fmt.tprintf(
					"%s / %s  (Free: %s)  [%s]",
					sysinfo.format_bytes(m.used_bytes),
					sysinfo.format_bytes(m.total_bytes),
					sysinfo.format_bytes(m.free_bytes),
					m.device,
				),
				label_w = mount_lw,
				tooltip = "Filesystem capacity and free space reported by statvfs",
			)
		}
	}
}

@(private)
draw_graphics_view :: proc(ctx: ^mu.Context, state: ^App_State, info: ^sysinfo.System_Info) {
	if len(info.gpus) == 0 {
		section_header(ctx, "Graphics Adapters (DRM / PCI)", first = true)
		kv_row(ctx, state, "Adapters", "No DRM graphics adapters found")
		return
	}
	for gpu, i in info.gpus {
		section_header(ctx, fmt.tprintf("Graphics Adapter: %s", gpu.card_name), first = (i == 0))
		kv_row(ctx, state, "Vendor", gpu.vendor, alt = false)
		kv_row(ctx, state, "PCI Device ID", gpu.device_id, alt = true)
		kv_row(ctx, state, "Kernel Driver", gpu.driver, alt = false)
		if gpu.has_vram {
			kv_row(ctx, state, "Dedicated VRAM", sysinfo.format_bytes(gpu.vram_bytes), alt = true)
		}
	}
}

@(private)
draw_network_view :: proc(ctx: ^mu.Context, state: ^App_State, info: ^sysinfo.System_Info) {
	if len(info.interfaces) == 0 {
		section_header(ctx, "Network Interfaces (NICs)", first = true)
		kv_row(ctx, state, "Interfaces", "None detected")
		return
	}
	for iface, i in info.interfaces {
		kind := iface.name == "lo" ? "Loopback" : (iface.is_wireless ? "Wi-Fi" : "Ethernet")
		section_header(ctx, fmt.tprintf("%s  (%s)", iface.name, kind), first = (i == 0))
		kv_row(ctx, state, "Oper State", iface.operstate, alt = false)
		kv_row(ctx, state, "Link Speed", sysinfo.format_link_speed(iface.speed_mbps), alt = true)
		kv_row(ctx, state, "MAC Address", iface.mac_address, alt = false)
		kv_row(ctx, state, "Driver", iface.driver, alt = true)
		kv_row(ctx, state, "Live Download (RX)", sysinfo.format_rate(iface.rx_bytes_per_s), alt = false)
		kv_row(ctx, state, "Live Upload (TX)", sysinfo.format_rate(iface.tx_bytes_per_s), alt = true)
		kv_row(ctx, state, "Total RX / TX", fmt.tprintf("%s  /  %s", sysinfo.format_bytes(iface.rx_bytes), sysinfo.format_bytes(iface.tx_bytes)), alt = false)
	}
}

@(private)
draw_os_view :: proc(ctx: ^mu.Context, state: ^App_State, info: ^sysinfo.System_Info) {
	section_header(ctx, "Operating System & Kernel", first = true)
	kv_row(ctx, state, "Distribution", info.os.distro_name, alt = false)
	kv_row(ctx, state, "Hostname", info.os.hostname, alt = true)
	kv_row(ctx, state, "Architecture", info.os.architecture, alt = false)
	kv_row(ctx, state, "Kernel Release", info.os.kernel_release, alt = true)
	kv_row(ctx, state, "Kernel Version", info.os.kernel_version, alt = false)
	kv_row(ctx, state, "System Uptime", sysinfo.format_uptime(info.os.uptime_seconds), alt = true)
}
