#include "os.h"
#include <assert.h>
#define DRAW_STREAM_OPS
#include "fastc_widgets.h"

extern i32 fastc_ui_duplicate_count(const App *a);
extern i32 fastc_find_widget_center(const App *a, const char *query, i32 *out_x, i32 *out_y);

static FrameInput make_input(i32 w, i32 h) {
    FrameInput in;
    MemoryZero(&in, sizeof(in));
    in.screen_w = w;
    in.screen_h = h;
    in.dt = 1.0f / 60.0f;
    in.scroll_lines = 3.0f;
    return in;
}

static void press_key(FrameInput *in, i32 key) {
    in->keys_went_down[key >> 5] |= (1u << (key & 31));
    in->has_events = 1;
}

static void test_icons_and_separators(void) {
    App app;
    DrawStream ds;
    MemoryZero(&ds, sizeof(ds));
    fastc_init(&app, &ds, NULL);
    ui_set_theme_preset(UI_THEME_SLATE_DARK);

    FrameInput in = make_input(640, 480);
    fastc_begin(&app, &in, NULL);
    UIWidget *row = ui_row(&app, "bar");
    row->width = ui_fill();
    row->height = ui_px(32.0f);
    ui_begin(&app, row);
    UIWidget *b1 = ui_icon_button(&app, "play", UI_ICON_PLAY, UI_ROLE_PRIMARY, "Play");
    assert(b1 && b1->icon == UI_ICON_PLAY && b1->role == UI_ROLE_PRIMARY);
    assert(b1->tooltip && cstr_eq(b1->tooltip, "Play"));
    ui_separator_v(&app, "vsep", 20.0f);
    UIWidget *b2 = ui_icon_toggle_button(&app, "shuf", UI_ICON_SHUFFLE, 1, "Shuffle");
    assert(b2 && b2->icon == UI_ICON_SHUFFLE);
    assert(b2->background.r == ui_theme()->accent_subtle.r &&
           b2->background.g == ui_theme()->accent_subtle.g &&
           b2->background.b == ui_theme()->accent_subtle.b);
    UIWidget *b3 = ui_icon_toggle_button(&app, "rep", UI_ICON_REPEAT, 0, NULL);
    assert(b3 && b3->background.a == 0);
    ui_end(&app);
    UIWidget *hs = ui_separator_h(&app, "hsep");
    assert(hs && hs->height.kind == UI_SIZE_PX && hs->height.value == 1.0f);
    assert(hs->background.r == ui_theme()->seam.r);
    fastc_end(&app);
    assert(fastc_ui_duplicate_count(&app) == 0);
    fastc_shutdown(&app);
}

static void test_modal_dismiss_and_nesting(void) {
    App app;
    DrawStream ds;
    MemoryZero(&ds, sizeof(ds));
    fastc_init(&app, &ds, NULL);
    ui_set_theme_preset(UI_THEME_SLATE_DARK);

    b32 open = 0;
    FrameInput in = make_input(800, 600);
    fastc_begin(&app, &in, NULL);
    assert(!ui_modal_begin(&app, "m1", 400.0f, 300.0f, "Modal", &open));
    fastc_end(&app);

    /* Open and warm up layout. */
    open = 1;
    fastc_begin(&app, &in, NULL);
    b32 entered = ui_modal_begin(&app, "m1", 400.0f, 300.0f, "Modal", &open);
    assert(entered);
    ui_label(&app, "body_lbl", "Inside");
    ui_modal_end(&app);
    fastc_end(&app);
    assert(open == 1);

    /* Click inside card should NOT dismiss. */
    in = make_input(800, 600);
    in.mouse_x = 400.0f;
    in.mouse_y = 300.0f;
    in.mouse_went_down = (1u << MOUSE_BUTTON_LEFT);
    in.mouse_held = (1u << MOUSE_BUTTON_LEFT);
    fastc_begin(&app, &in, NULL);
    entered = ui_modal_begin(&app, "m1", 400.0f, 300.0f, "Modal", &open);
    assert(entered);
    ui_label(&app, "body_lbl", "Inside");
    ui_modal_end(&app);
    fastc_end(&app);
    assert(open == 1);

    /* Release mouse. */
    in = make_input(800, 600);
    fastc_begin(&app, &in, NULL);
    if (ui_modal_begin(&app, "m1", 400.0f, 300.0f, "Modal", &open)) {
        ui_label(&app, "body_lbl", "Inside");
        ui_modal_end(&app);
    }
    fastc_end(&app);

    /* Backdrop click outside centered 400x300 card closes modal. */
    in = make_input(800, 600);
    in.mouse_x = 12.0f;
    in.mouse_y = 12.0f;
    in.mouse_went_down = (1u << MOUSE_BUTTON_LEFT);
    in.mouse_held = (1u << MOUSE_BUTTON_LEFT);
    fastc_begin(&app, &in, NULL);
    entered = ui_modal_begin(&app, "m1", 400.0f, 300.0f, "Modal", &open);
    assert(!entered);
    assert(open == 0);
    fastc_end(&app);

    /* Nested modals: Escape closes inner only. */
    b32 outer_open = 1;
    b32 inner_open = 1;
    in = make_input(800, 600);
    fastc_begin(&app, &in, NULL);
    assert(ui_modal_begin(&app, "outer", 500.0f, 400.0f, "Outer", &outer_open));
    assert(ui_modal_begin(&app, "inner", 320.0f, 220.0f, "Inner", &inner_open));
    ui_modal_end(&app);
    ui_modal_end(&app);
    fastc_end(&app);

    in = make_input(800, 600);
    press_key(&in, KEY_ESCAPE);
    fastc_begin(&app, &in, NULL);
    if (ui_modal_begin(&app, "outer", 500.0f, 400.0f, "Outer", &outer_open)) {
        if (ui_modal_begin(&app, "inner", 320.0f, 220.0f, "Inner", &inner_open)) {
            ui_modal_end(&app);
        }
        ui_modal_end(&app);
    }
    fastc_end(&app);
    assert(outer_open == 1 && inner_open == 0);

    in = make_input(800, 600);
    press_key(&in, KEY_ESCAPE);
    fastc_begin(&app, &in, NULL);
    if (ui_modal_begin(&app, "outer", 500.0f, 400.0f, "Outer", &outer_open)) {
        ui_modal_end(&app);
    }
    fastc_end(&app);
    assert(outer_open == 0);

    fastc_shutdown(&app);
}

static void test_splitter_and_divider(void) {
    App app;
    DrawStream ds;
    MemoryZero(&ds, sizeof(ds));
    fastc_init(&app, &ds, NULL);

    f32 ratio = 0.9f; /* out of range -> clamped to 0.7 */
    f32 col_w = 50.0f; /* out of range -> clamped to 120 */
    i32 drag_mode = 0;

    FrameInput in = make_input(640, 240);
    fastc_begin(&app, &in, NULL);
    UIWidget *row = ui_row(&app, "srow");
    row->width = ui_fill();
    row->height = ui_px(100.0f);
    ui_begin(&app, row);
    ui_splitter_v(&app, "sp", &ratio, 0.2f, 0.7f, 400.0f, 0.35f, &drag_mode, 1);
    ui_col_divider(&app, "cd", &col_w, 120.0f, 300.0f, 180.0f, 0, &drag_mode, 2);
    ui_end(&app);
    fastc_end(&app);
    assert(ratio == 0.7f);
    assert(col_w == 120.0f);

    i32 sx = 0;
    i32 sy = 0;
    assert(fastc_find_widget_center(&app, "sp", &sx, &sy));

    /* First click on splitter. */
    in = make_input(640, 240);
    in.time_ns = 100000000ULL;
    in.mouse_x = (f32)sx;
    in.mouse_y = (f32)sy;
    in.mouse_went_down = (1u << MOUSE_BUTTON_LEFT);
    in.mouse_held = (1u << MOUSE_BUTTON_LEFT);
    fastc_begin(&app, &in, NULL);
    row = ui_row(&app, "srow");
    row->width = ui_fill();
    row->height = ui_px(100.0f);
    ui_begin(&app, row);
    ui_splitter_v(&app, "sp", &ratio, 0.2f, 0.7f, 400.0f, 0.35f, &drag_mode, 1);
    ui_col_divider(&app, "cd", &col_w, 120.0f, 300.0f, 180.0f, 0, &drag_mode, 2);
    ui_end(&app);
    fastc_end(&app);
    assert(drag_mode == 1);

    /* Drag left by 80px -> delta -0.2. */
    in = make_input(640, 240);
    in.time_ns = 120000000ULL;
    in.mouse_x = (f32)sx - 80.0f;
    in.mouse_y = (f32)sy;
    in.mouse_dx = -80.0f;
    in.mouse_held = (1u << MOUSE_BUTTON_LEFT);
    fastc_begin(&app, &in, NULL);
    row = ui_row(&app, "srow");
    row->width = ui_fill();
    row->height = ui_px(100.0f);
    ui_begin(&app, row);
    b32 changed = ui_splitter_v(&app, "sp", &ratio, 0.2f, 0.7f, 400.0f, 0.35f, &drag_mode, 1);
    ui_col_divider(&app, "cd", &col_w, 120.0f, 300.0f, 180.0f, 0, &drag_mode, 2);
    ui_end(&app);
    fastc_end(&app);
    assert(changed);
    assert(ratio > 0.49f && ratio < 0.51f);

    /* Release mouse. */
    in = make_input(640, 240);
    in.time_ns = 150000000ULL;
    in.mouse_x = (f32)sx;
    in.mouse_y = (f32)sy;
    in.mouse_went_up = (1u << MOUSE_BUTTON_LEFT);
    fastc_begin(&app, &in, NULL);
    row = ui_row(&app, "srow");
    row->width = ui_fill();
    row->height = ui_px(100.0f);
    ui_begin(&app, row);
    ui_splitter_v(&app, "sp", &ratio, 0.2f, 0.7f, 400.0f, 0.35f, &drag_mode, 1);
    ui_end(&app);
    fastc_end(&app);
    assert(drag_mode == 0);

    /* Double-click resets to default_ratio (0.35f). */
    in = make_input(640, 240);
    in.time_ns = 200000000ULL;
    in.mouse_x = (f32)sx;
    in.mouse_y = (f32)sy;
    in.mouse_went_down = (1u << MOUSE_BUTTON_LEFT);
    in.mouse_held = (1u << MOUSE_BUTTON_LEFT);
    fastc_begin(&app, &in, NULL);
    row = ui_row(&app, "srow");
    row->width = ui_fill();
    row->height = ui_px(100.0f);
    ui_begin(&app, row);
    changed = ui_splitter_v(&app, "sp", &ratio, 0.2f, 0.7f, 400.0f, 0.35f, &drag_mode, 1);
    ui_end(&app);
    fastc_end(&app);
    assert(changed);
    assert(ratio > 0.34f && ratio < 0.36f);

    fastc_shutdown(&app);
}

static void test_toast_and_scrubber(void) {
    App app;
    DrawStream ds;
    MemoryZero(&ds, sizeof(ds));
    fastc_init(&app, &ds, NULL);

    f32 frac = 0.25f;
    b32 act_clicked = 0;
    b32 dismissed = 0;
    UIScrubberOpts opts;
    MemoryZero(&opts, sizeof(opts));
    opts.show_marks = 1;
    opts.mark_start = 0.1f;
    opts.mark_end = 0.6f;
    opts.tooltip = "Seek";

    FrameInput in = make_input(420, 240);
    fastc_begin(&app, &in, NULL);
    ui_toast_bar(&app, "toast", "Build failed", UI_ROLE_DANGER, "Retry",
                 &act_clicked, &dismissed);
    UIScrubberResult sr = ui_scrubber(&app, "scrub", &frac, 1, &opts);
    fastc_end(&app);
    assert(!act_clicked && !dismissed && !sr.changed);

    /* Click on Retry button. */
    i32 ax = 0;
    i32 ay = 0;
    assert(fastc_find_widget_center(&app, "Retry", &ax, &ay));
    in = make_input(420, 240);
    in.mouse_x = (f32)ax;
    in.mouse_y = (f32)ay;
    in.mouse_went_down = (1u << MOUSE_BUTTON_LEFT);
    in.mouse_held = (1u << MOUSE_BUTTON_LEFT);
    fastc_begin(&app, &in, NULL);
    ui_toast_bar(&app, "toast", "Build failed", UI_ROLE_DANGER, "Retry",
                 &act_clicked, &dismissed);
    sr = ui_scrubber(&app, "scrub", &frac, 1, &opts);
    fastc_end(&app);
    assert(act_clicked == 1 && dismissed == 0);

    /* Click near 75% of scrubber bounds. */
    i32 sx = 0;
    i32 sy = 0;
    assert(fastc_find_widget_center(&app, "scrub", &sx, &sy));
    in = make_input(420, 240);
    in.mouse_x = (f32)sr.bounds.x + (f32)sr.bounds.w * 0.75f;
    in.mouse_y = (f32)sy;
    in.mouse_went_down = (1u << MOUSE_BUTTON_LEFT);
    in.mouse_held = (1u << MOUSE_BUTTON_LEFT);
    fastc_begin(&app, &in, NULL);
    ui_toast_bar(&app, "toast", "Build failed", UI_ROLE_DANGER, "Retry",
                 &act_clicked, &dismissed);
    sr = ui_scrubber(&app, "scrub", &frac, 1, &opts);
    fastc_end(&app);
    assert(sr.changed);
    assert(frac > 0.70f && frac < 0.80f);

    fastc_shutdown(&app);
}

static void test_vlist(void) {
    App app;
    DrawStream ds;
    MemoryZero(&ds, sizeof(ds));
    fastc_init(&app, &ds, NULL);

    UIVListState st;
    MemoryZero(&st, sizeof(st));
    i32 drag_mode = 0;
    DrawRect r = draw_rect(0, 0, 300, 200);

    FrameInput in = make_input(400, 300);
    fastc_begin(&app, &in, NULL);
    UIVListResult vr = ui_vlist_update(&app, &st, 100, 20, 200.0f, r, 10, 1, 1, &drag_mode, 5);
    fastc_end(&app);
    assert(vr.first_row == 0 && vr.vis_rows == 10 && vr.end_row > 10);
    assert(vr.thumb.visible == 1);

    ui_vlist_ensure_visible(&st, 50, 100, 20, 200.0f);
    assert(st.target_px > 0.0f);

    in = make_input(400, 300);
    press_key(&in, KEY_END);
    fastc_begin(&app, &in, NULL);
    vr = ui_vlist_update(&app, &st, 100, 20, 200.0f, r, 10, 1, 1, &drag_mode, 5);
    fastc_end(&app);
    assert(vr.selection_changed && st.selected == 99);
    assert(vr.animating == 1);

    fastc_shutdown(&app);
}

static void test_command_palette(void) {
    App app;
    DrawStream ds;
    MemoryZero(&ds, sizeof(ds));
    fastc_init(&app, &ds, NULL);

    static const UICommandItem k_items[4] = {
        { "Open File", "Ctrl+O", "File", 10 },
        { "Toggle Theme", "Ctrl+T", "View", 20 },
        { "Reload App", "Ctrl+R", "Host", 30 },
        { "Keyboard Shortcuts", "?", "Help", 40 },
    };
    b32 open = 1;
    char query[64];
    MemoryZero(query, sizeof(query));
    i32 sel = 0;

    /* Frame 0: open palette (auto-focuses textbox). */
    FrameInput in = make_input(800, 600);
    fastc_begin(&app, &in, NULL);
    i32 id = ui_command_palette(&app, "cp", &open, query, sizeof(query), &sel, k_items, 4);
    fastc_end(&app);
    assert(id == -1 && open == 1);

    /* Frame 1: type "rel" and hit Enter -> triggers Reload App (id 30). */
    in = make_input(800, 600);
    in.text[0] = 'r';
    in.text[1] = 'e';
    in.text[2] = 'l';
    in.text_len = 3;
    press_key(&in, KEY_ENTER);
    fastc_begin(&app, &in, NULL);
    id = ui_command_palette(&app, "cp", &open, query, sizeof(query), &sel, k_items, 4);
    fastc_end(&app);
    assert(id == 30 && open == 0);

    fastc_shutdown(&app);
}

static void test_theme_dropdown_live_preview(void) {
    App app;
    DrawStream ds;
    MemoryZero(&ds, sizeof(ds));
    fastc_init(&app, &ds, NULL);
    ui_set_theme_preset(UI_THEME_SLATE_DARK);

    i32 committed = (i32)UI_THEME_SLATE_DARK;
    i32 preview = committed;

    /* Frame 0: render closed dropdown. */
    FrameInput in = make_input(640, 480);
    fastc_begin(&app, &in, NULL);
    b32 ch = ui_theme_dropdown(&app, "thdd", &committed, &preview);
    fastc_end(&app);
    assert(!ch && ui_theme_active_id() == UI_THEME_SLATE_DARK);

    /* Frame 1: click to open dropdown. */
    i32 dx = 0;
    i32 dy = 0;
    assert(fastc_find_widget_center(&app, "thdd", &dx, &dy));
    in = make_input(640, 480);
    in.mouse_x = (f32)dx;
    in.mouse_y = (f32)dy;
    in.mouse_went_down = (1u << MOUSE_BUTTON_LEFT);
    in.mouse_held = (1u << MOUSE_BUTTON_LEFT);
    fastc_begin(&app, &in, NULL);
    ch = ui_theme_dropdown(&app, "thdd", &committed, &preview);
    fastc_end(&app);
    assert(!ch);

    /* Frame 2: press Down -> live-previews Paper Light without mutating committed. */
    in = make_input(640, 480);
    press_key(&in, KEY_DOWN);
    fastc_begin(&app, &in, NULL);
    ch = ui_theme_dropdown(&app, "thdd", &committed, &preview);
    fastc_end(&app);
    assert(!ch);
    assert(committed == (i32)UI_THEME_SLATE_DARK);
    assert(preview == (i32)UI_THEME_PAPER_LIGHT);
    assert(ui_theme_active_id() == UI_THEME_PAPER_LIGHT);
    assert(ui_theme()->is_light == 1);

    /* Frame 3: press Escape -> reverts theme back to Slate Dark. */
    in = make_input(640, 480);
    press_key(&in, KEY_ESCAPE);
    fastc_begin(&app, &in, NULL);
    ch = ui_theme_dropdown(&app, "thdd", &committed, &preview);
    fastc_end(&app);
    assert(!ch);
    assert(committed == (i32)UI_THEME_SLATE_DARK);
    assert(preview == (i32)UI_THEME_SLATE_DARK);
    assert(ui_theme_active_id() == UI_THEME_SLATE_DARK);
    assert(ui_theme()->is_light == 0);

    fastc_shutdown(&app);
}

static void test_keybind_sheet(void) {
    App app;
    DrawStream ds;
    MemoryZero(&ds, sizeof(ds));
    fastc_init(&app, &ds, NULL);

    static const UIKeybindEntry k_entries[6] = {
        { "Ctrl+P", "Command Palette" },
        { "Ctrl+R", "Reload" },
        { "Ctrl+Z", "Undo" },
        { "Ctrl+Y", "Redo" },
        { "?", "Shortcuts" },
        { "Esc", "Close Modal" },
    };

    b32 open = 1;
    FrameInput in = make_input(800, 600);
    fastc_begin(&app, &in, NULL);
    ui_keybind_sheet(&app, "kbs", &open, "Shortcuts", k_entries, 6);
    fastc_end(&app);
    assert(open == 1);
    assert(fastc_ui_duplicate_count(&app) == 0);

    in = make_input(800, 600);
    press_key(&in, KEY_ESCAPE);
    fastc_begin(&app, &in, NULL);
    ui_keybind_sheet(&app, "kbs", &open, "Shortcuts", k_entries, 6);
    fastc_end(&app);
    assert(open == 0);

    fastc_shutdown(&app);
}

static void test_command_palette_ex_widgets_and_history(void) {
    App app;
    DrawStream ds;
    MemoryZero(&ds, sizeof(ds));
    fastc_init(&app, &ds, NULL);

    static const char *const k_modes[3] = { "Off", "All", "One" };
    b32 flag_val = 0;
    f32 vol_val = 0.50f;
    i32 mode_val = 0;
    i32 mode_prev = 0;

    UIPaletteItem items[4];
    MemoryZero(items, sizeof(items));
    items[0].label = "Run Action";
    items[0].id = 10;
    items[0].kind = (u8)UI_PAL_ACTION;

    items[1].label = "Setting: Shuffle";
    items[1].id = 20;
    items[1].kind = (u8)UI_PAL_TOGGLE;
    items[1].bool_val = &flag_val;

    items[2].label = "Setting: Volume";
    items[2].id = 30;
    items[2].kind = (u8)UI_PAL_SLIDER;
    items[2].float_val = &vol_val;
    items[2].float_min = 0.0f;
    items[2].float_max = 1.0f;
    items[2].float_step = 0.1f;
    items[2].float_scale = 100.0f;
    items[2].float_fmt = "%.0f%%";

    items[3].label = "Setting: Repeat";
    items[3].id = 40;
    items[3].kind = (u8)UI_PAL_DROPDOWN;
    items[3].enum_val = &mode_val;
    items[3].enum_preview = &mode_prev;
    items[3].enum_options = k_modes;
    items[3].enum_count = 3;

    b32 open = 1;
    char query[64];
    MemoryZero(query, sizeof(query));
    i32 sel = 0;

    /* Frame 0: open palette and verify inline widgets render without duplicate keys + IME caret rect! */
    FrameInput in = make_input(800, 600);
    fastc_begin(&app, &in, NULL);
    UIPaletteResult r = ui_command_palette_ex(&app, "cpex", &open, query, sizeof(query), &sel, items, 4, NULL);
    FrameOutput out0 = fastc_end(&app);
    assert(open == 1 && r.triggered_id == -1 && fastc_ui_duplicate_count(&app) == 0);
    assert(out0.ime_active == 1 && out0.ime_x > 0 && out0.ime_y > 0 && out0.ime_h >= 8);

    /* Frame 1: click inline checkbox (id 20) -> toggles flag_val, palette stays open! */
    i32 cx = 0, cy = 0;
    assert(fastc_find_widget_center(&app, "cpex__cb20", &cx, &cy));
    in = make_input(800, 600);
    in.mouse_x = (f32)cx;
    in.mouse_y = (f32)cy;
    in.mouse_went_down = (1u << MOUSE_BUTTON_LEFT);
    in.mouse_held = (1u << MOUSE_BUTTON_LEFT);
    fastc_begin(&app, &in, NULL);
    r = ui_command_palette_ex(&app, "cpex", &open, query, sizeof(query), &sel, items, 4, NULL);
    fastc_end(&app);
    assert(open == 1 && r.changed_id == 20 && flag_val == 1);

    /* Frame 2: verify inline slider & dropdown exist; select slider and nudge Right. */
    assert(fastc_find_widget_center(&app, "cpex__sl30", &cx, &cy));
    assert(fastc_find_widget_center(&app, "cpex__dd40", &cx, &cy));
    sel = 2;
    in = make_input(800, 600);
    press_key(&in, KEY_RIGHT);
    fastc_begin(&app, &in, NULL);
    r = ui_command_palette_ex(&app, "cpex", &open, query, sizeof(query), &sel, items, 4, NULL);
    fastc_end(&app);
    assert(open == 1 && r.changed_id == 30 && vol_val > 0.55f);

    /* Frame 3: type "run" and press Enter -> executes action (id 10) and records "run" in history. */
    in = make_input(800, 600);
    in.text[0] = 'r';
    in.text[1] = 'u';
    in.text[2] = 'n';
    in.text_len = 3;
    press_key(&in, KEY_ENTER);
    fastc_begin(&app, &in, NULL);
    r = ui_command_palette_ex(&app, "cpex", &open, query, sizeof(query), &sel, items, 4, NULL);
    fastc_end(&app);
    assert(open == 0 && r.triggered_id == 10);

    /* Frame 4: reopen palette with draft "vol", press Alt+Left -> restores "run" from history! */
    open = 1;
    sel = 0;
    query[0] = 'v';
    query[1] = 'o';
    query[2] = 'l';
    query[3] = '\0';
    in = make_input(800, 600);
    in.modifiers = MODIFIER_ALT;
    press_key(&in, KEY_LEFT);
    fastc_begin(&app, &in, NULL);
    r = ui_command_palette_ex(&app, "cpex", &open, query, sizeof(query), &sel, items, 4, NULL);
    fastc_end(&app);
    assert(open == 1 && r.query_changed == 1 && s8_eq(s8_from_cstr(query), s8_lit("run")));

    /* Frame 5: press Alt+Right -> restores draft "vol"! */
    in = make_input(800, 600);
    in.modifiers = MODIFIER_ALT;
    press_key(&in, KEY_RIGHT);
    fastc_begin(&app, &in, NULL);
    r = ui_command_palette_ex(&app, "cpex", &open, query, sizeof(query), &sel, items, 4, NULL);
    fastc_end(&app);
    assert(open == 1 && r.query_changed == 1 && s8_eq(s8_from_cstr(query), s8_lit("vol")));

    /* Frame 6: clear query; click the LEFT LABEL of the dropdown row (full-row interactive!) -> opens dropdown! */
    query[0] = '\0';
    in = make_input(800, 600);
    fastc_begin(&app, &in, NULL);
    r = ui_command_palette_ex(&app, "cpex", &open, query, sizeof(query), &sel, items, 4, NULL);
    fastc_end(&app);
    assert(fastc_find_widget_center(&app, "cpex__l3", &cx, &cy));
    in = make_input(800, 600);
    in.mouse_x = (f32)cx;
    in.mouse_y = (f32)cy;
    in.mouse_went_down = (1u << MOUSE_BUTTON_LEFT);
    in.mouse_held = (1u << MOUSE_BUTTON_LEFT);
    fastc_begin(&app, &in, NULL);
    r = ui_command_palette_ex(&app, "cpex", &open, query, sizeof(query), &sel, items, 4, NULL);
    fastc_end(&app);
    assert(ui_dropdown_is_open(&app) == 1);

    /* Frame 7: render open dropdown menu and verify option is clickable (strictly above modal layer!). */
    in = make_input(800, 600);
    fastc_begin(&app, &in, NULL);
    r = ui_command_palette_ex(&app, "cpex", &open, query, sizeof(query), &sel, items, 4, NULL);
    fastc_end(&app);
    assert(fastc_find_widget_center(&app, "cpex__dd40:One", &cx, &cy));

    /* Smart wheel-routing heuristic: claiming scroll wheel locks slider wheel until mouse moves >= 6px! */
    in = make_input(800, 600);
    press_key(&in, KEY_ESCAPE); /* close dropdown */
    fastc_begin(&app, &in, NULL);
    r = ui_command_palette_ex(&app, "cpex", &open, query, sizeof(query), &sel, items, 4, NULL);
    fastc_end(&app);
    assert(fastc_find_widget_center(&app, "cpex__sl30", &cx, &cy));
    f32 vol_before = vol_val;
    in = make_input(800, 600);
    in.time_ns = 1000000000ULL;
    in.mouse_x = (f32)cx;
    in.mouse_y = (f32)cy;
    fastc_begin(&app, &in, NULL);
    ui_scroll_claim_wheel(&app); /* simulate active list scroll gesture */
    r = ui_command_palette_ex(&app, "cpex", &open, query, sizeof(query), &sel, items, 4, NULL);
    fastc_end(&app);
    in = make_input(800, 600);
    in.time_ns = 1050000000ULL; /* 50ms later, stationary mouse over slider while scroll-locked */
    in.mouse_x = (f32)cx;
    in.mouse_y = (f32)cy;
    in.wheel_y = 2.0f;
    fastc_begin(&app, &in, NULL);
    r = ui_command_palette_ex(&app, "cpex", &open, query, sizeof(query), &sel, items, 4, NULL);
    fastc_end(&app);
    assert(vol_val == vol_before); /* slider MUST NOT steal wheel during active scroll! */

    /* Moving mouse >= 6px onto slider releases lock so wheel adjusts slider! */
    in = make_input(800, 600);
    in.time_ns = 1060000000ULL;
    in.mouse_x = (f32)(cx + 8);
    in.mouse_y = (f32)cy;
    in.wheel_y = 1.0f;
    fastc_begin(&app, &in, NULL);
    r = ui_command_palette_ex(&app, "cpex", &open, query, sizeof(query), &sel, items, 4, NULL);
    fastc_end(&app);
    assert(vol_val > vol_before);

    fastc_shutdown(&app);
}

i32 main(void) {
    FrameInput keys = {0};
    assert(!key_down_or_repeat(&keys, KEY_DOWN));
    keys.keys_repeat[KEY_DOWN >> 5] = 1u << (KEY_DOWN & 31);
    assert(key_down_or_repeat(&keys, KEY_DOWN));
    assert(!key_went_down(&keys, KEY_DOWN));
    assert(!key_down_or_repeat(&keys, KEY_UP));
    test_icons_and_separators();
    test_modal_dismiss_and_nesting();
    test_splitter_and_divider();
    test_toast_and_scrubber();
    test_vlist();
    test_command_palette();
    test_command_palette_ex_widgets_and_history();
    test_theme_dropdown_live_preview();
    test_keybind_sheet();
    return 0;
}
