package ui

import mu "deps:microui"

// Classical, high-density power-user desktop theme (crisp dark slate palette).
THEME_ACCENT       :: mu.Color{72, 145, 220, 255}
THEME_ACCENT_DARK  :: mu.Color{46, 92, 145, 255}
THEME_ROW_ALT      :: mu.Color{36, 39, 44, 255}
THEME_BAR_BG       :: mu.Color{24, 26, 30, 255}
THEME_BAR_OK       :: mu.Color{64, 132, 200, 255}
THEME_BAR_WARN     :: mu.Color{215, 160, 60, 255}
THEME_BAR_CRIT     :: mu.Color{205, 75, 75, 255}
THEME_MUTED_TEXT   :: mu.Color{155, 162, 174, 255}
THEME_HEADER_BG    :: mu.Color{44, 49, 58, 255}
THEME_SIDEBAR_BG   :: mu.Color{27, 29, 34, 255}
THEME_TOPBAR_BG    :: mu.Color{23, 25, 29, 255}

apply_desktop_theme :: proc(ctx: ^mu.Context) {
	s := ctx.style
	// Tight, high-density classical desktop metrics
	s.padding = 4
	s.spacing = 4
	s.indent = 16
	s.title_height = 22
	s.scrollbar_size = 11
	s.thumb_size = 10

	s.colors[.TEXT]         = {226, 230, 236, 255}
	s.colors[.BORDER]       = {58, 63, 72, 255}
	s.colors[.WINDOW_BG]    = {31, 34, 39, 255}
	s.colors[.TITLE_BG]     = {23, 25, 29, 255}
	s.colors[.TITLE_TEXT]   = {235, 239, 245, 255}
	s.colors[.PANEL_BG]     = {31, 34, 39, 255}
	s.colors[.BUTTON]       = {48, 53, 62, 255}
	s.colors[.BUTTON_HOVER] = {62, 69, 82, 255}
	s.colors[.BUTTON_FOCUS] = {72, 145, 220, 255}
	s.colors[.BASE]         = {24, 26, 30, 255}
	s.colors[.BASE_HOVER]   = {32, 35, 41, 255}
	s.colors[.BASE_FOCUS]   = {38, 42, 50, 255}
	s.colors[.SCROLL_BASE]  = {24, 26, 30, 255}
	s.colors[.SCROLL_THUMB] = {74, 80, 92, 255}
}
