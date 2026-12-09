package main

import "core:c"
import "core:fmt"
import "core:os"
import "core:strings"
import k2 "deps:karl2d"
import stbi "vendor:stb/image"
import "api"

Script_Runner :: struct {
	active:       bool,
	lines:        []string,
	cursor:       int,
	pending_shot: string,
	settle_left:  int,
}

init_script_runner :: proc(r: ^Script_Runner, path: string, allocator := context.allocator) -> bool {
	data: []u8
	err: os.Error
	if path == "-" {
		data, err = os.read_entire_file_from_file(os.stdin, allocator)
	} else {
		data, err = os.read_entire_file_from_path(path, allocator)
	}
	if err != nil {
		fmt.eprintf("script: failed to read '%s': %v\n", path, err)
		return false
	}
	r.lines = strings.split_lines(string(data), allocator)
	r.cursor = 0
	r.active = true
	return true
}

// Advances the script before a frame. Returns `should_quit`.
script_step :: proc(r: ^Script_Runner, procs: ^api.App_Procs, app_mem: rawptr) -> bool {
	if !r.active {
		return false
	}
	if r.settle_left > 0 {
		procs.script_cmd(app_mem, "redraw", "")
		return false
	}

	for r.cursor < len(r.lines) {
		raw := strings.trim_space(r.lines[r.cursor])
		r.cursor += 1
		if len(raw) == 0 || strings.has_prefix(raw, "#") {
			continue
		}

		fields := strings.fields(raw, context.temp_allocator)
		if len(fields) == 0 {
			continue
		}

		cmd := strings.to_lower(fields[0], context.temp_allocator)
		switch cmd {
		case "section", "font", "viz", "ramp", "scroll", "flags":
			if len(fields) >= 2 {
				procs.script_cmd(app_mem, cmd, fields[1])
			}

		case "shot":
			if len(fields) >= 2 {
				r.pending_shot = fields[1]
				r.settle_left = 2
				procs.script_cmd(app_mem, "redraw", "")
				return false
			}

		case "quit":
			return true
		}
	}

	return true
}

script_post_render :: proc(r: ^Script_Runner) {
	if !r.active || len(r.pending_shot) == 0 {
		return
	}
	if r.settle_left > 0 {
		r.settle_left -= 1
		if r.settle_left > 0 {
			return
		}
	}

	dump_framebuffer_png(r.pending_shot)
	r.pending_shot = ""
}

@(private)
dump_framebuffer_png :: proc(path: string) {
	img, ok_img := k2.load_image_from_screen(context.temp_allocator)
	if !ok_img || img.width <= 0 || img.height <= 0 {
		fmt.eprintf("shot: failed reading screen for %s\n", path)
		return
	}
	cpath := strings.clone_to_cstring(path, context.temp_allocator)
	stride := c.ptrdiff_t(img.width * 4)
	ok := stbi.write_png(cpath, i32(img.width), i32(img.height), 4, raw_data(img.pixels), stride)
	if ok != 0 {
		fmt.printf("shot: %s (%dx%d)\n", path, img.width, img.height)
	} else {
		fmt.eprintf("shot: failed writing %s\n", path)
	}
}
