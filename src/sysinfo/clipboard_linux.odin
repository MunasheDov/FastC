package hwinfo

import "base:runtime"
import "core:strings"
import "core:sync"
import "core:thread"
import xlib "vendor:x11/xlib"

@(private)
X11_Clipboard :: struct {
	mu:          sync.Mutex,
	initialized: bool,
	dpy:         ^xlib.Display,
	win:         xlib.Window,
	atom_clip:   xlib.Atom,
	atom_utf8:   xlib.Atom,
	atom_targets: xlib.Atom,
	atom_string: xlib.Atom,
	text:        string,
	allocator:   runtime.Allocator,
}

@(private)
g_clip: X11_Clipboard

@(private)
x11_clipboard_thread_proc :: proc(t: ^thread.Thread) {
	ev: xlib.XEvent
	for {
		xlib.NextEvent(g_clip.dpy, &ev)
		#partial switch ev.type {
		case .SelectionRequest:
			req := ev.xselectionrequest
			resp: xlib.XEvent
			resp.xselection.type = .SelectionNotify
			resp.xselection.display = req.display
			resp.xselection.requestor = req.requestor
			resp.xselection.selection = req.selection
			resp.xselection.target = req.target
			resp.xselection.time = req.time
			resp.xselection.property = xlib.None

			prop := req.property != xlib.None ? req.property : req.target

			if req.target == g_clip.atom_targets {
				targets := [3]xlib.Atom{g_clip.atom_targets, g_clip.atom_utf8, g_clip.atom_string}
				xlib.ChangeProperty(
					req.display,
					req.requestor,
					prop,
					xlib.XA_ATOM,
					32,
					xlib.PropModeReplace,
					raw_data(targets[:]),
					len(targets),
				)
				resp.xselection.property = prop
			} else if req.target == g_clip.atom_utf8 || req.target == g_clip.atom_string {
				sync.mutex_lock(&g_clip.mu)
				data_ptr := raw_data(g_clip.text)
				data_len := i32(len(g_clip.text))
				xlib.ChangeProperty(
					req.display,
					req.requestor,
					prop,
					req.target,
					8,
					xlib.PropModeReplace,
					data_ptr,
					data_len,
				)
				sync.mutex_unlock(&g_clip.mu)
				resp.xselection.property = prop
			}

			xlib.SendEvent(req.display, req.requestor, false, {}, &resp)
			xlib.Flush(req.display)
		}
	}
}

@(private)
ensure_x11_clipboard :: proc() -> bool {
	if g_clip.initialized {
		return g_clip.dpy != nil
	}
	g_clip.initialized = true
	g_clip.allocator = context.allocator

	_ = xlib.InitThreads()
	dpy := xlib.OpenDisplay(nil)
	if dpy == nil {
		return false
	}
	screen := xlib.DefaultScreen(dpy)
	root := xlib.RootWindow(dpy, screen)
	win := xlib.CreateSimpleWindow(dpy, root, 0, 0, 1, 1, 0, 0, 0)

	g_clip.dpy = dpy
	g_clip.win = win
	g_clip.atom_clip = xlib.InternAtom(dpy, "CLIPBOARD", false)
	g_clip.atom_utf8 = xlib.InternAtom(dpy, "UTF8_STRING", false)
	g_clip.atom_targets = xlib.InternAtom(dpy, "TARGETS", false)
	g_clip.atom_string = xlib.InternAtom(dpy, "STRING", false)

	if th := thread.create(x11_clipboard_thread_proc); th != nil {
		thread.start(th)
	}
	return true
}

// Copies `text` to the X11 CLIPBOARD selection natively (no external CLI tools required).
set_clipboard :: proc(text: string) -> bool {
	if len(text) == 0 {
		return false
	}
	sync.mutex_lock(&g_clip.mu)
	defer sync.mutex_unlock(&g_clip.mu)

	if !ensure_x11_clipboard() {
		return false
	}

	if len(g_clip.text) > 0 {
		delete(g_clip.text, g_clip.allocator)
	}
	g_clip.text = strings.clone(text, g_clip.allocator)

	xlib.SetSelectionOwner(g_clip.dpy, g_clip.atom_clip, g_clip.win, xlib.CurrentTime)
	xlib.Flush(g_clip.dpy)
	return true
}
