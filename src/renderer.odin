package main

import "core:math"
import "core:os"
import "core:strings"
import "core:unicode/utf8"
import k2 "deps:karl2d"
import mu "deps:microui"
import "api"

FONT_BOLD_TAG := mu.Font(rawptr(uintptr(1)))

Renderer :: struct {
	atlas_tex: k2.Texture,
	font:      k2.Font,
	font_bold: k2.Font,
}

@(private)
g_host_font: k2.Font = k2.FONT_DEFAULT
@(private)
g_host_font_bold: k2.Font = k2.FONT_DEFAULT

host_measure_text :: proc(is_bold: bool, font_px: f32, text: string) -> f32 {
	if len(text) == 0 {
		return 0
	}
	f := is_bold ? g_host_font_bold : g_host_font
	return k2.measure_text(text, math.floor(font_px), f).x
}

init_renderer :: proc(r: ^Renderer) {
	w := mu.DEFAULT_ATLAS_WIDTH
	h := mu.DEFAULT_ATLAS_HEIGHT
	pixels := make([]u8, w * h * 4, context.temp_allocator)
	for i in 0 ..< w * h {
		pixels[i * 4 + 0] = 255
		pixels[i * 4 + 1] = 255
		pixels[i * 4 + 2] = 255
		pixels[i * 4 + 3] = mu.default_atlas_alpha[i]
	}
	r.atlas_tex, _ = k2.load_texture_from_bytes_raw(pixels, w, h, .RGBA_8_Norm)

	r.font = k2.FONT_DEFAULT
	candidates := [?]string{
		"/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf",
		"/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
		"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
	}
	for path in candidates {
		if os.exists(path) {
			if f, ok := k2.load_dynamic_font_from_file(path); ok {
				r.font = f
				break
			}
		}
	}
	g_host_font = r.font

	r.font_bold = r.font
	bold_candidates := [?]string{
		"/usr/share/fonts/truetype/ubuntu/Ubuntu-B.ttf",
		"/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
		"/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
	}
	for path in bold_candidates {
		if os.exists(path) {
			if f, ok := k2.load_dynamic_font_from_file(path); ok {
				r.font_bold = f
				break
			}
		}
	}
	g_host_font_bold = r.font_bold
}

feed_mu_input :: proc(ctx: ^mu.Context) {
	mp := k2.get_mouse_position()
	mx := i32(mp.x)
	my := i32(mp.y)
	mu.input_mouse_move(ctx, mx, my)

	if k2.mouse_button_went_down(.Left)   { mu.input_mouse_down(ctx, mx, my, .LEFT) }
	if k2.mouse_button_went_up(.Left)     { mu.input_mouse_up(ctx, mx, my, .LEFT) }
	if k2.mouse_button_went_down(.Right)  { mu.input_mouse_down(ctx, mx, my, .RIGHT) }
	if k2.mouse_button_went_up(.Right)    { mu.input_mouse_up(ctx, mx, my, .RIGHT) }
	if k2.mouse_button_went_down(.Middle) { mu.input_mouse_down(ctx, mx, my, .MIDDLE) }
	if k2.mouse_button_went_up(.Middle)   { mu.input_mouse_up(ctx, mx, my, .MIDDLE) }

	key_map := [?][2]int{
		{int(k2.Keyboard_Key.Left_Shift),    int(mu.Key.SHIFT)},
		{int(k2.Keyboard_Key.Right_Shift),   int(mu.Key.SHIFT)},
		{int(k2.Keyboard_Key.Left_Control),  int(mu.Key.CTRL)},
		{int(k2.Keyboard_Key.Right_Control), int(mu.Key.CTRL)},
		{int(k2.Keyboard_Key.Left_Alt),      int(mu.Key.ALT)},
		{int(k2.Keyboard_Key.Right_Alt),     int(mu.Key.ALT)},
		{int(k2.Keyboard_Key.Backspace),     int(mu.Key.BACKSPACE)},
		{int(k2.Keyboard_Key.Enter),         int(mu.Key.RETURN)},
	}
	for pair in key_map {
		kk := k2.Keyboard_Key(pair[0])
		mk := mu.Key(pair[1])
		if k2.key_went_down(kk) { mu.input_key_down(ctx, mk) }
		if k2.key_went_up(kk)   { mu.input_key_up(ctx, mk) }
	}

	for r in k2.get_typed_runes() {
		if r < 32 {
			continue
		}
		buf, n := utf8.encode_rune(r)
		mu.input_text(ctx, string(buf[:n]))
	}
}

@(private)
to_k2_color :: proc(c: mu.Color) -> k2.Color {
	return k2.Color{c.r, c.g, c.b, c.a}
}

@(private)
to_k2_rect :: proc(r: mu.Rect) -> k2.Rect {
	return k2.Rect{f32(r.x), f32(r.y), f32(r.w), f32(r.h)}
}

render_mu :: proc(r: ^Renderer, ctx: ^mu.Context, font_px: f32) {
	sz := math.floor(font_px)
	cmd: ^mu.Command
	for mu.next_command(ctx, &cmd) {
		switch c in cmd.variant {
		case ^mu.Command_Clip:
			if c.rect.w >= 0x1000000 || c.rect.h >= 0x1000000 {
				k2.set_scissor_rect(nil)
			} else {
				k2.set_scissor_rect(to_k2_rect(c.rect))
			}

		case ^mu.Command_Rect:
			k2.draw_texture_fit(
				r.atlas_tex,
				{126, 69, 1, 1},
				to_k2_rect(c.rect),
				tint = to_k2_color(c.color),
			)

		case ^mu.Command_Line:
			k2.draw_line(
				{f32(c.a.x), f32(c.a.y)},
				{f32(c.b.x), f32(c.b.y)},
				c.thickness,
				to_k2_color(c.color),
			)

		case ^mu.Command_Text:
			f := c.font == FONT_BOLD_TAG ? r.font_bold : r.font
			k2.draw_text(
				c.str,
				{math.floor(f32(c.pos.x)), math.floor(f32(c.pos.y))},
				sz,
				to_k2_color(c.color),
				f,
			)

		case ^mu.Command_Icon:
			src := mu.default_atlas[c.id]
			x := math.floor(f32(c.rect.x + (c.rect.w - src.w) / 2))
			y := math.floor(f32(c.rect.y + (c.rect.h - src.h) / 2))
			k2.draw_texture_rect(
				r.atlas_tex,
				to_k2_rect(src),
				{x, y},
				tint = to_k2_color(c.color),
			)

		case ^mu.Command_Jump:
		}
	}
	k2.set_scissor_rect(nil)
}

render_copy_toast :: proc(r: ^Renderer, out: api.Frame_Output) {
	if out.copy_toast_timer <= 0 {
		return
	}
	alpha_f := clamp(out.copy_toast_timer / 0.45, 0.0, 1.0)
	a := u8(alpha_f * 240.0)
	drift_y := (1.1 - out.copy_toast_timer) * 24.0

	label := "Copied!"
	sz := max(math.floor(out.font_px) - 1, 12)
	text_sz := k2.measure_text(label, sz, r.font)
	pad_x: f32 = 10
	pad_y: f32 = 5
	box_w := text_sz.x + pad_x * 2
	box_h := sz + pad_y * 2
	x := math.floor(out.copy_toast_pos.x + 12)
	y := math.floor(out.copy_toast_pos.y - box_h - 8 - drift_y)

	k2.draw_rect({x, y, box_w, box_h}, {31, 34, 39, a})
	k2.draw_rect_outline({x, y, box_w, box_h}, 1, {58, 63, 72, a})
	k2.draw_text(label, {x + pad_x, y + pad_y}, sz, {228, 233, 240, a}, r.font)
}

render_tooltip :: proc(r: ^Renderer, out: api.Frame_Output, screen_w, screen_h: f32) {
	if len(out.tooltip_text) == 0 {
		return
	}

	sz := max(math.floor(out.font_px) - 1, 12)
	max_line_w: f32 = 420
	line_h := math.ceil(sz * 1.25)
	pad_x: f32 = 10
	pad_y: f32 = 6

	words := strings.fields(out.tooltip_text, context.temp_allocator)
	lines := make([dynamic]string, 0, 4, context.temp_allocator)
	cur := ""
	max_w: f32 = 0

	for w in words {
		candidate := len(cur) == 0 ? w : strings.concatenate({cur, " ", w}, context.temp_allocator)
		cw := k2.measure_text(candidate, sz, r.font).x
		if cw > max_line_w && len(cur) > 0 {
			append(&lines, cur)
			max_w = max(max_w, k2.measure_text(cur, sz, r.font).x)
			cur = w
		} else {
			cur = candidate
		}
	}
	if len(cur) > 0 {
		append(&lines, cur)
		max_w = max(max_w, k2.measure_text(cur, sz, r.font).x)
	}
	if len(lines) == 0 {
		return
	}

	box_w := math.ceil(max_w + pad_x * 2)
	box_h := math.ceil(f32(len(lines)) * line_h + pad_y * 2)

	mp := k2.get_mouse_position()
	x := math.floor(mp.x + 14)
	y := math.floor(mp.y + 18)
	if x + box_w > screen_w - 6 {
		x = math.floor(max(mp.x - box_w - 10, 6))
	}
	if y + box_h > screen_h - 6 {
		y = math.floor(max(mp.y - box_h - 10, 6))
	}

	k2.draw_rect({x, y, box_w, box_h}, {31, 34, 39, 250})
	k2.draw_rect_outline({x, y, box_w, box_h}, 1, {58, 63, 72, 255})

	tint := k2.Color{228, 233, 240, 255}
	for line, li in lines {
		k2.draw_text(line, {x + pad_x, y + pad_y + f32(li) * line_h}, sz, tint, r.font)
	}
}
