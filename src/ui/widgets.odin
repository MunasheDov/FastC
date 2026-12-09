package ui

import "core:fmt"
import "core:math"
import "core:strings"
import mu "deps:microui"
import sysinfo "../sysinfo"

trigger_copy :: proc(state: ^App_State, text: string) {
	if len(text) == 0 {
		return
	}
	sysinfo.set_clipboard(text)
	state.copy_toast_timer = COPY_TOAST_DURATION
	state.copy_toast_pos = state.mouse_pos
}

// Dynamic layout metrics derived from actual measured font metrics (scales cleanly 12px..28px).
text_w :: proc(s: string) -> i32 {
	return ttf_text_width(nil, s)
}

row_height :: proc() -> i32 {
	return i32(g_ui_font_size) + 6
}

header_height :: proc() -> i32 {
	return i32(g_ui_font_size) + 8
}

default_label_w :: proc() -> i32 {
	return text_w("Live Download (RX)") + 24
}

// Lightweight classical desktop section header: accented label + subtle 1px bottom hairline.
// Strictly non-interactive.
section_header :: proc(ctx: ^mu.Context, title: string, first := false) {
	if !first {
		mu.layout_row(ctx, {-1}, 4)
		mu.layout_next(ctx)
	}
	mu.layout_row(ctx, {-1}, header_height())
	r := mu.layout_next(ctx)
	draw_section_title_and_rule(ctx, r, title, false)
}

// Subtle full-width clickable section link for the Summary view.
section_link_header :: proc(ctx: ^mu.Context, state: ^App_State, title: string, first := false) -> bool {
	if !first {
		mu.layout_row(ctx, {-1}, 4)
		mu.layout_next(ctx)
	}
	mu.layout_row(ctx, {-1}, header_height())
	r := mu.layout_next(ctx)
	id := mu.get_id(ctx, title)
	mu.update_control(ctx, id, r, {})
	hovered := ctx.hover_id == id
	if hovered {
		state.hovering_clickable = true
		mu.draw_rect(ctx, r, {42, 48, 58, 255})
	}
	draw_section_title_and_rule(ctx, r, title, hovered)
	return ctx.mouse_pressed_bits == {.LEFT} && ctx.focus_id == id
}

@(private)
draw_section_title_and_rule :: proc(ctx: ^mu.Context, r: mu.Rect, title: string, hovered := false) {
	saved := ctx.style.colors[.TEXT]
	ctx.style.colors[.TEXT] = hovered ? mu.Color{110, 180, 250, 255} : THEME_ACCENT
	mu.draw_control_text(ctx, title, mu.Rect{r.x + 2, r.y, r.w - 4, r.h - 2}, .TEXT, {})
	ctx.style.colors[.TEXT] = saved

	rule_color := hovered ? THEME_ACCENT : ctx.style.colors[.BORDER]
	mu.draw_rect(ctx, mu.Rect{r.x, r.y + r.h - 1, r.w, 1}, rule_color)
}

// Store-listing minimal summary banner at the top of the Summary view.
// Automatically wraps across lines if wider than the panel so it never clips at large font sizes.
summary_banner :: proc(ctx: ^mu.Context, state: ^App_State, text: string) {
	cnt := mu.get_current_container(ctx)
	avail_w := max(cnt.body.w - ctx.style.padding * 2 - ctx.style.scrollbar_size - 20, 120)
	line_h := i32(g_ui_font_size) + 6

	// Word-wrap by "  |  " segments first (falls back to words if a single segment is too wide)
	lines := make([dynamic]string, 0, 3, context.temp_allocator)
	if text_w(text) <= avail_w {
		append(&lines, text)
	} else {
		words := strings.fields(text, context.temp_allocator)
		cur := ""
		for w in words {
			cand := len(cur) == 0 ? w : strings.concatenate({cur, " ", w}, context.temp_allocator)
			if text_w(cand) > avail_w && len(cur) > 0 {
				append(&lines, cur)
				cur = w
			} else {
				cur = cand
			}
		}
		if len(cur) > 0 {
			append(&lines, cur)
		}
	}

	banner_h := max(i32(len(lines)) * line_h + 8, i32(g_ui_font_size) + 12)
	mu.layout_row(ctx, {-1}, banner_h)
	r := mu.layout_next(ctx)
	id := mu.get_id(ctx, "summary_banner")
	mu.update_control(ctx, id, r, {})
	hovered := ctx.hover_id == id
	if hovered {
		state.hovering_clickable = true
	}

	bg := hovered ? mu.Color{42, 48, 58, 255} : THEME_HEADER_BG
	border := hovered ? THEME_ACCENT : ctx.style.colors[.BORDER]
	mu.draw_rect(ctx, r, bg)
	mu.draw_rect(ctx, mu.Rect{r.x, r.y, 3, r.h}, THEME_ACCENT)
	mu.draw_box(ctx, r, border)

	for line, li in lines {
		lr := mu.Rect{r.x + 10, r.y + 4 + i32(li) * line_h, r.w - 16, line_h}
		mu.draw_control_text(ctx, line, lr, .TITLE_TEXT, {})
	}

	if ctx.mouse_pressed_bits == {.LEFT} && ctx.focus_id == id {
		trigger_copy(state, text)
	}
}

// High-density two-column key/value property row. Clicking the value copies it to clipboard.
kv_row :: proc(
	ctx: ^mu.Context,
	state: ^App_State,
	label: string,
	value: string,
	alt := false,
	label_w: i32 = 0,
	tooltip := "",
) {
	lw := label_w > 0 ? label_w : default_label_w()
	mu.layout_row(ctx, {lw, -1}, row_height())
	r_label := mu.layout_next(ctx)
	r_val := mu.layout_next(ctx)

	mu.push_id(ctx, label)
	id := mu.get_id(ctx, value)
	mu.pop_id(ctx)
	mu.update_control(ctx, id, r_val, {})
	hovered := ctx.hover_id == id
	if hovered {
		state.hovering_clickable = true
	}

	full := mu.Rect{r_label.x, r_label.y, (r_val.x + r_val.w) - r_label.x, r_label.h}
	if len(tooltip) > 0 && mu.mouse_over(ctx, full) {
		set_tooltip(state, tooltip)
	}

	if alt {
		mu.draw_rect(ctx, full, THEME_ROW_ALT)
	}
	if hovered {
		mu.draw_rect(ctx, r_val, {46, 52, 64, 255})
	}

	// Muted key label
	saved_text := ctx.style.colors[.TEXT]
	ctx.style.colors[.TEXT] = THEME_MUTED_TEXT
	mu.draw_control_text(ctx, label, r_label, .TEXT, {})
	ctx.style.colors[.TEXT] = saved_text

	// High-contrast value
	mu.draw_control_text(ctx, value, r_val, .TEXT, {})

	if ctx.mouse_pressed_bits == {.LEFT} && ctx.focus_id == id {
		trigger_copy(state, value)
	}
}

// Compact inline utilization bar with non-overlapping right-hand readout column.
usage_bar :: proc(
	ctx: ^mu.Context,
	state: ^App_State,
	label: string,
	fraction: f64,
	detail: string,
	label_w: i32 = 0,
	detail_w: i32 = 0,
	tooltip := "",
) {
	f := clamp(fraction, 0.0, 1.0)
	lw := label_w > 0 ? label_w : default_label_w()
	dw := detail_w > 0 ? detail_w : text_w(detail) + 18
	mu.layout_row(ctx, {lw, -dw, -1}, row_height())
	r_label := mu.layout_next(ctx)
	r_bar := mu.layout_next(ctx)
	r_detail := mu.layout_next(ctx)

	full := mu.Rect{r_label.x, r_label.y, (r_detail.x + r_detail.w) - r_label.x, r_label.h}
	if len(tooltip) > 0 && mu.mouse_over(ctx, full) {
		set_tooltip(state, tooltip)
	}

	saved_text := ctx.style.colors[.TEXT]
	ctx.style.colors[.TEXT] = THEME_MUTED_TEXT
	mu.draw_control_text(ctx, label, r_label, .TEXT, {})
	ctx.style.colors[.TEXT] = saved_text

	bar_rect := mu.Rect{r_bar.x, r_bar.y + 2, r_bar.w, max(r_bar.h - 4, 4)}
	mu.draw_rect(ctx, bar_rect, THEME_BAR_BG)
	fill_w := i32(f64(bar_rect.w) * f)
	if fill_w > 0 {
		bar_color := THEME_BAR_OK
		if f >= 0.85 {
			bar_color = THEME_BAR_CRIT
		} else if f >= 0.65 {
			bar_color = THEME_BAR_WARN
		}
		mu.draw_rect(ctx, mu.Rect{bar_rect.x, bar_rect.y, fill_w, bar_rect.h}, bar_color)
	}
	mu.draw_box(ctx, bar_rect, ctx.style.colors[.BORDER])

	mu.draw_control_text(ctx, detail, mu.Rect{r_detail.x + 8, r_detail.y, r_detail.w - 8, r_detail.h}, .TEXT, {})
}

// Button with muted styling when disabled (honest visual state for bounds like Back/Forward/Font).
stateful_button :: proc(ctx: ^mu.Context, label: string, enabled: bool, tint := mu.Color{}) -> bool {
	saved_bg := ctx.style.colors[.BUTTON]
	saved_hov := ctx.style.colors[.BUTTON_HOVER]
	saved_foc := ctx.style.colors[.BUTTON_FOCUS]
	saved_txt := ctx.style.colors[.TEXT]

	if !enabled {
		ctx.style.colors[.BUTTON] = {33, 36, 42, 255}
		ctx.style.colors[.BUTTON_HOVER] = {33, 36, 42, 255}
		ctx.style.colors[.BUTTON_FOCUS] = {33, 36, 42, 255}
		ctx.style.colors[.TEXT] = {95, 102, 114, 255}
	} else if tint.a > 0 {
		ctx.style.colors[.BUTTON] = tint
	}

	clicked := .SUBMIT in mu.button(ctx, label)

	ctx.style.colors[.BUTTON] = saved_bg
	ctx.style.colors[.BUTTON_HOVER] = saved_hov
	ctx.style.colors[.BUTTON_FOCUS] = saved_foc
	ctx.style.colors[.TEXT] = saved_txt
	return enabled && clicked
}

// Opens a microui popup anchored directly beneath `anchor` (classic desktop dropdown).
@(private)
open_dropdown_popup :: proc(ctx: ^mu.Context, name: string, anchor: mu.Rect) {
	mu.open_popup(ctx, name)
	if cnt := mu.get_container(ctx, name); cnt != nil {
		cnt.rect.x = anchor.x
		cnt.rect.y = anchor.y + anchor.h + 1
	}
}

// Dropdown font size picker (12px..28px in 2px steps) — zero-dead-space flush menu rows,
// exact button width, with the default size bolded.
font_size_picker :: proc(ctx: ^mu.Context, state: ^App_State) {
	cur_px := int(effective_font_px(state))
	btn_label := fmt.tprintf("Font: %dpx", cur_px)
	clicked := .SUBMIT in mu.button(ctx, btn_label)
	btn_rect := ctx.last_rect
	if clicked {
		open_dropdown_popup(ctx, "FontSizePopup", btn_rect)
	}
	if mu.mouse_over(ctx, btn_rect) {
		set_tooltip(state, "Change font size (or Ctrl + Wheel / Ctrl +/- / Ctrl 0)")
	}

	saved_pad := ctx.style.padding
	saved_spc := ctx.style.spacing
	ctx.style.padding = 1
	ctx.style.spacing = 0
	if mu.begin_popup(ctx, "FontSizePopup") {
		pop_w := max(btn_rect.w - 2, text_w("28px") + 16)
		row_h := i32(g_ui_font_size) + 10
		for px := int(MIN_FONT_PX); px <= int(MAX_FONT_PX); px += int(FONT_PX_STEP) {
			mu.layout_row(ctx, {pop_w}, row_h)
			ir := mu.layout_next(ctx)
			item_label := fmt.tprintf("%dpx", px)
			iid := mu.get_id(ctx, item_label)
			mu.update_control(ctx, iid, ir, {})
			ihov := ctx.hover_id == iid
			if ihov {
				state.hovering_clickable = true
			}

			selected := px == cur_px
			is_default := px == int(DEFAULT_FONT_PX)
			ibg := selected ? THEME_ACCENT_DARK : (ihov ? ctx.style.colors[.BUTTON_HOVER] : THEME_SIDEBAR_BG)
			mu.draw_rect(ctx, ir, ibg)

			saved_font := ctx.style.font
			if is_default {
				ctx.style.font = FONT_BOLD
			}
			mu.draw_control_text(ctx, item_label, ir, .TEXT, {.ALIGN_CENTER})
			ctx.style.font = saved_font

			if ctx.mouse_pressed_bits == {.LEFT} && ctx.focus_id == iid {
				state.font_px = f32(px)
				cnt := mu.get_current_container(ctx)
				cnt.open = false
			}
		}
		mu.end_popup(ctx)
	}
	ctx.style.padding = saved_pad
	ctx.style.spacing = saved_spc
}

// Sidebar navigation button with active highlight. Returns (clicked, hovered).
nav_button :: proc(ctx: ^mu.Context, state: ^App_State, label: string, selected: bool) -> (bool, bool) {
	mu.layout_row(ctx, {-1}, i32(g_ui_font_size) + 12)
	r := mu.layout_next(ctx)
	id := mu.get_id(ctx, label)
	mu.update_control(ctx, id, r, {})
	hovered := ctx.hover_id == id
	if hovered {
		state.hovering_clickable = true
	}
	clicked := ctx.mouse_pressed_bits == {.LEFT} && ctx.focus_id == id

	bg := THEME_SIDEBAR_BG
	if selected {
		bg = THEME_ACCENT_DARK
	} else if hovered {
		bg = {42, 46, 54, 255}
	}
	mu.draw_rect(ctx, r, bg)
	if selected {
		mu.draw_rect(ctx, mu.Rect{r.x, r.y, 3, r.h}, THEME_ACCENT)
	}

	text_rect := mu.Rect{r.x + 10, r.y, r.w - 12, r.h}
	mu.draw_control_text(ctx, label, text_rect, .TEXT, {})
	return clicked, hovered
}

// Compact multi-column tag grid for dense lists like CPU ISA flags. Click any flag to copy.
flag_grid :: proc(ctx: ^mu.Context, state: ^App_State, flags: []string, max_cols := 8) {
	if len(flags) == 0 {
		kv_row(ctx, state, "Flags", "None")
		return
	}
	cnt := mu.get_current_container(ctx)
	avail_w := max(cnt.body.w - ctx.style.indent - ctx.style.padding * 2 - ctx.style.scrollbar_size, 120)
	spacing := ctx.style.spacing
	min_cell_w := max(text_w("avx512_vpopcntdq") + 14, 96)
	c := clamp(int((avail_w + spacing) / (min_cell_w + spacing)), 1, max_cols)
	col_w := max((avail_w - i32(c - 1) * spacing) / i32(c), 72)

	widths := make([]i32, c, context.temp_allocator)
	for i in 0 ..< c {
		widths[i] = col_w
	}

	idx := 0
	for idx < len(flags) {
		mu.layout_row(ctx, widths, row_height())
		for _ in 0 ..< c {
			r := mu.layout_next(ctx)
			if idx < len(flags) {
				fl := flags[idx]
				id := mu.get_id(ctx, fl)
				mu.update_control(ctx, id, r, {})
				hovered := ctx.hover_id == id
				if hovered {
					state.hovering_clickable = true
					set_tooltip(state, cpu_flag_tooltip(fl))
				}
				bg := hovered ? mu.Color{46, 52, 64, 255} : THEME_BAR_BG
				border := hovered ? THEME_ACCENT : ctx.style.colors[.BORDER]
				mu.draw_rect(ctx, r, bg)
				mu.draw_box(ctx, r, border)
				mu.draw_control_text(ctx, fl, mu.Rect{r.x + 5, r.y, r.w - 8, r.h}, .TEXT, {})
				if ctx.mouse_pressed_bits == {.LEFT} && ctx.focus_id == id {
					trigger_copy(state, fl)
				}
				idx += 1
			}
		}
	}
}

// ---------------------------------------------------------------------------
// Scrolling CPU Graph Modes (non-overlapping right-aligned readout column)
// ---------------------------------------------------------------------------

Color_Ramp :: enum {
	Grayscale,
	Mako,
	Viridis,
	Inferno,
	Magma,
	Cividis,
	Rocket,
}

COLOR_RAMP_LABELS :: [Color_Ramp]string{
	.Grayscale = "Grayscale",
	.Mako      = "Mako",
	.Viridis   = "Viridis",
	.Inferno   = "Inferno",
	.Magma     = "Magma",
	.Cividis   = "Cividis",
	.Rocket    = "Rocket",
}

@(private)
Oklab :: struct {
	L, a, b: f64,
}

@(private)
srgb_transfer :: proc(c: f64) -> u8 {
	v := clamp(c, 0.0, 1.0)
	enc := v <= 0.0031308 ? 12.92 * v : 1.055 * math.pow(v, 1.0 / 2.4) - 0.055
	return u8(clamp(enc * 255.0 + 0.5, 0.0, 255.0))
}

@(private)
oklab_to_srgb :: proc(c: Oklab) -> mu.Color {
	l_ := c.L + 0.3963377774 * c.a + 0.2158037573 * c.b
	m_ := c.L - 0.1055613458 * c.a - 0.0638541728 * c.b
	s_ := c.L - 0.0894841775 * c.a - 1.2914855480 * c.b

	l := l_ * l_ * l_
	m := m_ * m_ * m_
	s := s_ * s_ * s_

	r := +4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s
	g := -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s
	b := -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s

	return mu.Color{srgb_transfer(r), srgb_transfer(g), srgb_transfer(b), 255}
}

@(private)
lerp_oklab :: proc(x, y: Oklab, t: f64) -> Oklab {
	return Oklab{
		L = x.L + (y.L - x.L) * t,
		a = x.a + (y.a - x.a) * t,
		b = x.b + (y.b - x.b) * t,
	}
}

@(private)
sample_ramp :: proc(ramp: Color_Ramp, t_in: f64) -> mu.Color {
	t := clamp(t_in, 0.0, 1.0)
	if ramp == .Grayscale {
		return oklab_to_srgb(Oklab{L = 0.20 + t * 0.76, a = 0, b = 0})
	}

	stops: [5]Oklab
	switch ramp {
	case .Grayscale:
		return oklab_to_srgb(Oklab{L = 0.20 + t * 0.76, a = 0, b = 0})
	case .Mako:
		// Deep midnight -> navy -> teal -> mint-cyan
		stops = {
			{0.20,  0.02, -0.04},
			{0.36, -0.01, -0.10},
			{0.55, -0.08, -0.05},
			{0.74, -0.11,  0.03},
			{0.93, -0.05,  0.03},
		}
	case .Viridis:
		// Dark purple -> blue -> teal -> green -> yellow
		stops = {
			{0.24,  0.08, -0.10},
			{0.42, -0.03, -0.10},
			{0.58, -0.10, -0.01},
			{0.75, -0.11,  0.12},
			{0.92, -0.04,  0.18},
		}
	case .Inferno:
		// Deep black -> purple -> crimson -> orange -> bright yellow
		stops = {
			{0.18,  0.01, -0.02},
			{0.37,  0.12, -0.10},
			{0.56,  0.18,  0.04},
			{0.74,  0.11,  0.15},
			{0.95, -0.03,  0.15},
		}
	case .Magma:
		// Deep black -> dark purple -> rose-red -> warm orange -> cream
		stops = {
			{0.18,  0.01, -0.02},
			{0.36,  0.10, -0.10},
			{0.56,  0.17, -0.02},
			{0.76,  0.13,  0.09},
			{0.96,  0.00,  0.06},
		}
	case .Cividis:
		// Deep navy -> slate-blue -> olive-gray -> warm yellow (colorblind-safe)
		stops = {
			{0.23, -0.02, -0.10},
			{0.41, -0.02, -0.06},
			{0.58, -0.01,  0.01},
			{0.75,  0.00,  0.09},
			{0.91, -0.01,  0.16},
		}
	case .Rocket:
		// Deep charcoal -> plum -> crimson-coral -> pale cream
		stops = {
			{0.19,  0.03, -0.02},
			{0.38,  0.12,  0.01},
			{0.57,  0.18,  0.06},
			{0.77,  0.11,  0.07},
			{0.94,  0.03,  0.04},
		}
	}

	scaled := t * 4.0
	idx := min(int(scaled), 3)
	frac := clamp(scaled - f64(idx), 0.0, 1.0)
	return oklab_to_srgb(lerp_oklab(stops[idx], stops[idx + 1], frac))
}

@(private)
g_ramp_lut: [256]mu.Color
@(private)
g_ramp_lut_valid: bool
@(private)
g_ramp_lut_kind: Color_Ramp

@(private)
ensure_ramp_lut :: proc(ramp: Color_Ramp) {
	if g_ramp_lut_valid && g_ramp_lut_kind == ramp {
		return
	}
	for i in 0 ..< 256 {
		raw := f64(i) / 255.0
		t := math.pow(raw, 0.55)
		g_ramp_lut[i] = sample_ramp(ramp, t)
	}
	g_ramp_lut_kind = ramp
	g_ramp_lut_valid = true
}

@(private)
heat_strip_color_fast :: proc(pct: f64) -> mu.Color {
	idx := clamp(int(pct * 2.55 + 0.5), 0, 255)
	return g_ramp_lut[idx]
}

@(private)
draw_ramp_preview :: proc(ctx: ^mu.Context, r: mu.Rect, ramp: Color_Ramp) {
	if r.w <= 0 || r.h <= 0 {
		return
	}
	steps := min(int(r.w), 32)
	for i in 0 ..< steps {
		x0 := r.x + i32(i * int(r.w) / steps)
		x1 := r.x + i32((i + 1) * int(r.w) / steps)
		t := f64(i) / f64(max(steps - 1, 1))
		mu.draw_rect(ctx, mu.Rect{x0, r.y, max(x1 - x0, 1), r.h}, sample_ramp(ramp, t))
	}
	mu.draw_box(ctx, r, ctx.style.colors[.BORDER])
}

// Visual dropdown ramp picker showing each ramp's name + live Oklab gradient preview.
ramp_picker :: proc(ctx: ^mu.Context, state: ^App_State) {
	labels := COLOR_RAMP_LABELS
	r := mu.layout_next(ctx)
	id := mu.get_id(ctx, "ramp_picker_btn")
	mu.update_control(ctx, id, r, {})
	if ctx.hover_id == id {
		state.hovering_clickable = true
	}

	// Use microui's native button frame so height & border match sibling buttons identically.
	mu.draw_control_frame(ctx, id, r, .BUTTON)

	shown_ramp := active_heat_ramp(state)
	name_w := text_w("Grayscale") + 6
	mu.draw_control_text(ctx, labels[shown_ramp], mu.Rect{r.x + 6, r.y, name_w, r.h}, .TEXT, {})
	btn_prev_x := r.x + 6 + name_w + 4
	btn_prev_w := max((r.x + r.w - 5) - btn_prev_x, 32)
	draw_ramp_preview(ctx, mu.Rect{btn_prev_x, r.y + 4, btn_prev_w, r.h - 8}, shown_ramp)

	if ctx.mouse_pressed_bits == {.LEFT} && ctx.focus_id == id {
		open_dropdown_popup(ctx, "RampPickerPopup", r)
	}

	hovered_any := false
	saved_pad := ctx.style.padding
	saved_spc := ctx.style.spacing
	ctx.style.padding = 1
	ctx.style.spacing = 0
	if mu.begin_popup(ctx, "RampPickerPopup") {
		// Exact outer width == r.w (1px border on left and right, zero dead gaps)
		pop_w := r.w - 2
		for ramp in Color_Ramp {
			mu.layout_row(ctx, {pop_w}, i32(g_ui_font_size) + 10)
			ir := mu.layout_next(ctx)
			iid := mu.get_id(ctx, labels[ramp])
			mu.update_control(ctx, iid, ir, {})
			ihov := ctx.hover_id == iid
			if ihov {
				state.hovering_clickable = true
				state.preview_ramp = ramp
				hovered_any = true
			}

			ibg := state.heat_ramp == ramp ? THEME_ACCENT_DARK : (ihov ? ctx.style.colors[.BUTTON_HOVER] : THEME_SIDEBAR_BG)
			mu.draw_rect(ctx, ir, ibg)
			mu.draw_control_text(ctx, labels[ramp], mu.Rect{ir.x + 5, ir.y, name_w, ir.h}, .TEXT, {})
			item_prev_x := ir.x + 5 + name_w + 4
			item_prev_w := max((ir.x + ir.w - 4) - item_prev_x, 32)
			draw_ramp_preview(ctx, mu.Rect{item_prev_x, ir.y + 4, item_prev_w, ir.h - 8}, ramp)

			if ctx.mouse_pressed_bits == {.LEFT} && ctx.focus_id == iid {
				state.heat_ramp = ramp
				state.preview_ramp = nil
				hovered_any = false
				cnt := mu.get_current_container(ctx)
				cnt.open = false
			}
		}
		mu.end_popup(ctx)
	}
	ctx.style.padding = saved_pad
	ctx.style.spacing = saved_spc
	if !hovered_any {
		state.preview_ramp = nil
	}
}

// Helper: lays out a 3- or 4-column CPU graph row with right-aligned percentage and optional clock column.
@(private)
begin_cpu_graph_row :: proc(
	ctx: ^mu.Context,
	state: ^App_State,
	label: string,
	label_w: i32,
	pct_w: i32,
	clock_w: i32,
	tooltip: string,
) -> (r_graph, r_pct, r_clock: mu.Rect, has_clock: bool) {
	has_clock = clock_w > 0
	if has_clock {
		right_w := pct_w + clock_w + ctx.style.spacing
		mu.layout_row(ctx, {label_w, -right_w, pct_w, -1}, row_height())
	} else {
		mu.layout_row(ctx, {label_w, -pct_w, -1}, row_height())
	}
	r_label := mu.layout_next(ctx)
	r_graph = mu.layout_next(ctx)
	r_pct = mu.layout_next(ctx)
	if has_clock {
		r_clock = mu.layout_next(ctx)
	}

	right_edge := has_clock ? (r_clock.x + r_clock.w) : (r_pct.x + r_pct.w)
	full := mu.Rect{r_label.x, r_label.y, right_edge - r_label.x, r_label.h}
	if len(tooltip) > 0 && mu.mouse_over(ctx, full) {
		set_tooltip(state, tooltip)
	}

	saved_text := ctx.style.colors[.TEXT]
	ctx.style.colors[.TEXT] = THEME_MUTED_TEXT
	mu.draw_control_text(ctx, label, r_label, .TEXT, {})
	ctx.style.colors[.TEXT] = saved_text
	return
}

@(private)
draw_cpu_graph_readout :: proc(ctx: ^mu.Context, r_pct, r_clock: mu.Rect, has_clock: bool, pct_str, clock_str: string) {
	mu.draw_control_text(ctx, pct_str, mu.Rect{r_pct.x, r_pct.y, r_pct.w - 4, r_pct.h}, .TEXT, {.ALIGN_RIGHT})
	if has_clock {
		saved := ctx.style.colors[.TEXT]
		ctx.style.colors[.TEXT] = THEME_MUTED_TEXT
		mu.draw_control_text(ctx, clock_str, mu.Rect{r_clock.x + 6, r_clock.y, r_clock.w - 6, r_clock.h}, .TEXT, {})
		ctx.style.colors[.TEXT] = saved
	}
}

// 1. 1D "top-down" scrolling heatmap (lasagna plot) — Tufte-inspired high data-ink.
heat_strip_row :: proc(
	ctx: ^mu.Context,
	state: ^App_State,
	label: string,
	history: []f32,
	head: int,
	pct_str: string,
	clock_str: string,
	ramp: Color_Ramp,
	label_w: i32,
	pct_w: i32,
	clock_w: i32,
	tooltip := "",
) {
	r_graph, r_pct, r_clock, has_clock := begin_cpu_graph_row(ctx, state, label, label_w, pct_w, clock_w, tooltip)

	// Slightly inset vertically for crisp separation between stacked small-multiple strips
	strip := mu.Rect{r_graph.x, r_graph.y + 1, r_graph.w, max(r_graph.h - 2, 1)}
	// Clip-cull off-screen rows before doing any per-sample work
	vis := mu.intersect_rects(strip, mu.get_clip_rect(ctx))
	if vis.w > 0 && vis.h > 0 {
		ensure_ramp_lut(ramp)
		mu.draw_rect(ctx, strip, g_ramp_lut[0])

		n := len(history)
		if n > 0 && strip.w > 2 {
			inner_w := f64(strip.w)
			// Run-length coalesce adjacent samples with identical LUT color
			run_start := 0
			run_col := heat_strip_color_fast(f64(history[head % n]))
			for i in 1 ..= n {
				col: mu.Color
				if i < n {
					col = heat_strip_color_fast(f64(history[(head + i) % n]))
				}
				if i == n || col != run_col {
					if run_col != g_ramp_lut[0] {
						x0 := strip.x + i32(f64(run_start) * inner_w / f64(n))
						x1 := strip.x + i32(f64(i) * inner_w / f64(n))
						bw := max(x1 - x0, 1)
						mu.draw_rect(ctx, mu.Rect{x0, strip.y, bw, strip.h}, run_col)
					}
					run_start = i
					run_col = col
				}
			}
		}
	}

	draw_cpu_graph_readout(ctx, r_pct, r_clock, has_clock, pct_str, clock_str)
}

// 2. Inline scrolling bar sparkline (last 150 samples, linear 0-100% Y-axis, colored by active Oklab ramp).
sparkline_row :: proc(
	ctx: ^mu.Context,
	state: ^App_State,
	label: string,
	history: []f32,
	head: int,
	pct_str: string,
	clock_str: string,
	ramp: Color_Ramp,
	label_w: i32,
	pct_w: i32,
	clock_w: i32,
	tooltip := "",
) {
	r_graph, r_pct, r_clock, has_clock := begin_cpu_graph_row(ctx, state, label, label_w, pct_w, clock_w, tooltip)

	mu.draw_rect(ctx, r_graph, THEME_BAR_BG)

	vis := mu.intersect_rects(r_graph, mu.get_clip_rect(ctx))
	n := len(history)
	if vis.w > 0 && vis.h > 0 && n > 0 && r_graph.w > 4 {
		ensure_ramp_lut(ramp)
		inner_w := f64(r_graph.w - 2)
		inner_h := f64(r_graph.h - 2)
		for i in 0 ..< n {
			val := clamp(f64(history[(head + i) % n]), 0.0, 100.0)
			sample := val / 100.0
			if sample <= 0.005 {
				continue
			}
			x0 := r_graph.x + 1 + i32(f64(i) * inner_w / f64(n))
			x1 := r_graph.x + 1 + i32(f64(i + 1) * inner_w / f64(n))
			bw := max(x1 - x0, 1)
			bh := max(i32(sample * inner_h), 1)
			by := r_graph.y + r_graph.h - 1 - bh

			// Lift minimum bar color slightly so short bars remain clearly visible against dark bg
			col := heat_strip_color_fast(max(val, 22.0))
			mu.draw_rect(ctx, mu.Rect{x0, by, bw, bh}, col)
		}
	}
	mu.draw_box(ctx, r_graph, ctx.style.colors[.BORDER])
	draw_cpu_graph_readout(ctx, r_pct, r_clock, has_clock, pct_str, clock_str)
}

// 3. 4-band Horizon Chart (0-25%, 25-50%, 50-75%, 75-100% folded into row height, colored by active Oklab ramp).
horizon_row :: proc(
	ctx: ^mu.Context,
	state: ^App_State,
	label: string,
	history: []f32,
	head: int,
	pct_str: string,
	clock_str: string,
	ramp: Color_Ramp,
	label_w: i32,
	pct_w: i32,
	clock_w: i32,
	tooltip := "",
) {
	r_graph, r_pct, r_clock, has_clock := begin_cpu_graph_row(ctx, state, label, label_w, pct_w, clock_w, tooltip)

	mu.draw_rect(ctx, r_graph, THEME_BAR_BG)

	bands := [4]mu.Color{
		sample_ramp(ramp, 0.25),
		sample_ramp(ramp, 0.50),
		sample_ramp(ramp, 0.75),
		sample_ramp(ramp, 1.00),
	}

	vis := mu.intersect_rects(r_graph, mu.get_clip_rect(ctx))
	n := len(history)
	if vis.w > 0 && vis.h > 0 && n > 0 && r_graph.w > 4 {
		inner_w := f64(r_graph.w - 2)
		inner_h := f64(r_graph.h - 2)
		for i in 0 ..< n {
			val := clamp(f64(history[(head + i) % n]), 0.0, 100.0)
			if val <= 0.5 {
				continue
			}
			x0 := r_graph.x + 1 + i32(f64(i) * inner_w / f64(n))
			x1 := r_graph.x + 1 + i32(f64(i + 1) * inner_w / f64(n))
			bw := max(x1 - x0, 1)

			band := min(int(val / 25.0), 3)
			if band > 0 {
				mu.draw_rect(ctx, mu.Rect{x0, r_graph.y + 1, bw, r_graph.h - 2}, bands[band - 1])
			}
			rem := (val - f64(band) * 25.0) / 25.0
			bh := max(i32(clamp(rem, 0.0, 1.0) * inner_h), 1)
			by := r_graph.y + r_graph.h - 1 - bh
			mu.draw_rect(ctx, mu.Rect{x0, by, bw, bh}, bands[band])
		}
	}
	mu.draw_box(ctx, r_graph, ctx.style.colors[.BORDER])
	draw_cpu_graph_readout(ctx, r_pct, r_clock, has_clock, pct_str, clock_str)
}
