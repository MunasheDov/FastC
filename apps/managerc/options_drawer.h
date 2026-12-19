#ifndef MANAGERC_OPTIONS_DRAWER_H
#define MANAGERC_OPTIONS_DRAWER_H

/* Unified, schema-driven Options Drawer (global Interface settings) and
 * Treemap Options Popover (Treemap / Git Diff / Filetype Hues settings),
 * sharing identical styling, auto-generated controls from SETTINGS_SCHEMA,
 * and bidirectional live sync with managerc.ini. */

typedef struct {
    f32 hue_slider_val;
    int hue_slider_ext;
    int hue_slider_init;
} OptionsDrawerScratch;

static OptionsDrawerScratch g_opt_ui;
static i32 g_theme_live = UI_THEME_SLATE_DARK;
static i32 g_theme_changed_frame;

static void options_sync_from_view(App *app, AppState *st, const ProjectView *v) {
    if (!st) return;
    if (st->opt_git_diff_intensity <= 0.0f) {
        st->opt_git_diff_style = GIT_DIFF_STYLE_INTENSITY;
        st->opt_git_diff_log_scale = 1;
        st->opt_git_diff_intensity = 1.0f;
        st->opt_git_diff_center_hue = 68.0f;
        st->opt_git_diff_center_chroma = 0.115f;
        st->opt_chroma_boost = 1.0f;
        st->opt_font_size = 14.0f;
        st->opt_anim_speed = 1.0f;
        st->opt_panel_chrome = PANEL_CHROME_OKLAB_TINT;
        st->opt_theme = UI_THEME_SLATE_DARK;
    }
    if (v && v->options_revision != 0 && v->options_revision != st->applied_options_revision) {
        const ProjectOptions *o = &v->options;
        int first_sync = (st->applied_options_revision == 0);
        st->opt_git_diff_style = Clamp(0, o->git_diff_style, GIT_DIFF_STYLE_COUNT - 1);
        st->opt_git_diff_log_scale = o->git_diff_log_scale ? 1 : 0;
        st->opt_git_diff_intensity = Clamp(0.50f, o->git_diff_intensity > 0.0f ? o->git_diff_intensity : 1.0f, 1.50f);
        st->opt_git_diff_center_hue = o->git_diff_center_hue;
        st->opt_git_diff_center_chroma = Clamp(0.05f, o->git_diff_center_chroma > 0.0f ? o->git_diff_center_chroma : 0.115f, 0.18f);
        st->opt_chroma_boost = Clamp(0.60f, o->chroma_boost > 0.0f ? o->chroma_boost : 1.0f, 1.50f);
        st->opt_font_size = Clamp(11.0f, o->font_size > 0.0f ? o->font_size : 14.0f, 20.0f);
        st->opt_anim_speed = Clamp(0.25f, o->anim_speed > 0.0f ? o->anim_speed : 1.0f, 3.00f);
        st->opt_panel_chrome = Clamp(0, o->panel_chrome_style, PANEL_CHROME_COUNT - 1);
        st->opt_theme = Clamp(0, o->theme_id, UI_THEME_COUNT - 1);
        g_theme_live = st->opt_theme;
        if (first_sync && !v->prefs.loaded) {
            st->metric = Clamp(0, o->default_metric, METRIC_COUNT - 1);
            st->color_mode = Clamp(0, o->default_color_mode, COLOR_MODE_COUNT - 1);
            st->hide_wrappers = o->hide_wrappers ? 1 : 0;
            st->hide_binaries = o->hide_binaries ? 1 : 0;
            int primary = pane_primary_treemap(st);
            if (primary >= 0 && primary < PANE_MAX) {
                st->pane_metric[primary] = st->metric;
                st->pane_color[primary] = st->color_mode;
                st->pane_hide_wrappers[primary] = st->hide_wrappers;
                st->pane_hide_binaries[primary] = st->hide_binaries;
                tm_rpc_sync_pane(app, primary, st->metric, st->color_mode, -1,
                                 st->hide_wrappers, st->hide_binaries, 0);
            }
        }
        st->applied_options_revision = v->options_revision;
        g_opt_ui.hue_slider_init = 0;
    }
    if (app && st->opt_font_size >= 11.0f && st->opt_font_size <= 20.0f) {
        app->text.size = st->opt_font_size;
    }
    ui_set_theme_preset((UIThemeId)Clamp(0, st->options_open ? g_theme_live : st->opt_theme, UI_THEME_COUNT - 1));
}

static DrawRect options_drawer_rect(const App *app, int has_diag) {
    int sw = Max(320, app->input.screen_w);
    int sh = Max(240, app->input.screen_h);
    int w = Min(312, sw - 20);
    int desired_h = has_diag ? 274 : 250;
    int h = Min(sh - 80, desired_h);
    if (h < 180) h = Max(120, sh - 60);
    return draw_rect(sw - w - 10, 46, w, h);
}

static DrawRect tm_options_popover_rect(const App *app, int pane_index, u32 ov_mask, int hidden_count) {
    int sw = Max(320, app->input.screen_w);
    int sh = Max(240, app->input.screen_h);
    int w = Min(316, sw - 20);
    int extra = 0;
    if (ov_mask & TM_OV_NAV) extra += 30;
    if (ov_mask & (TM_OV_COLOR | TM_OV_METRIC)) extra += 30;
    if (hidden_count > 0) extra += 30;
    int desired_h = 420 + extra;
    int h = Min(sh - 88, desired_h);
    if (h < 220) h = Max(140, sh - 60);

    int anchor_x = sw - w - 10;
    int anchor_y = 80;
    if (pane_index >= 0 && pane_index < PANE_MAX && g_workspace.rect_w[pane_index] > 0) {
        anchor_x = Clamp(10, g_workspace.rect_x[pane_index] + g_workspace.rect_w[pane_index] - w - 6,
                         Max(10, sw - w - 10));
        anchor_y = Clamp(46, g_workspace.rect_y[pane_index] + PANE_HEADER_HEIGHT + 4,
                         Max(46, sh - h - 10));
    }
    return draw_rect(anchor_x, anchor_y, w, h);
}

static int options_drawer_contains(const App *app, const AppState *st, int mx, int my) {
    if (!st) return 0;
    const ProjectAPI *api = (app && app->host) ? app->host->project : NULL;
    if (st->options_open) {
        int has_diag = (api && api->view && api->view->options_diag[0] != '\0');
        DrawRect r = options_drawer_rect(app, has_diag);
        if (mx >= r.x && mx < r.x + r.w && my >= r.y && my < r.y + r.h) return 1;
    }
    if (g_tm_options_pane >= 0 && g_tm_options_pane < PANE_MAX) {
        DrawRect r = tm_options_popover_rect(app, g_tm_options_pane, g_tm_pane_overflow_mask[g_tm_options_pane],
                                             st->hidden_count);
        if (mx >= r.x && mx < r.x + r.w && my >= r.y && my < r.y + r.h) return 1;
    }
    return 0;
}

static void options_ramp_preview_draw(App *app, DrawRect b, void *data) {
    (void)data;
    if (b.w < 40 || b.h < 10) return;
    const UITheme *t = ui_theme();
    int gray_w = 46;
    DrawColor gray = t->control_bg;
    app_rect(app, (f32)b.x, (f32)b.y, (f32)gray_w, (f32)b.h, gray);
    app_rect(app, (f32)(b.x + gray_w), (f32)b.y, 1.0f, (f32)b.h, t->seam);
    app_text(app, (f32)(b.x + 5), (f32)(b.y + 3), draw_rect(b.x, b.y, gray_w, b.h),
             t->text_muted, 0, "Clean");

    int rx = b.x + gray_w + 5;
    int rw = b.w - gray_w - 5;
    if (rw < 24) return;
    int steps = 28;
    for (int i = 0; i < steps; ++i) {
        int x0 = rx + (i * rw) / steps;
        int x1 = rx + ((i + 1) * rw) / steps;
        f32 u = ((f32)i + 0.5f) / (f32)steps;
        DrawColor c;
        if (g_tm_opt.git_diff_style == GIT_DIFF_STYLE_DIVERGING) {
            f32 bal = u * 2.0f - 1.0f;
            f32 mag = 0.55f;
            c = tm_git_diff_modified_color(mag, bal, &g_tm_opt);
        } else {
            c = tm_git_diff_modified_color(u, 0.0f, &g_tm_opt);
        }
        app_rect(app, (f32)x0, (f32)b.y, (f32)Max(1, x1 - x0), (f32)b.h, c);
    }
    int mid_x = rx + rw / 2;
    app_rect(app, (f32)mid_x, (f32)b.y, 1.0f, (f32)b.h, draw_color(t->text.r, t->text.g, t->text.b, 185));
    DrawColor bd = t->border;
    app_rect(app, (f32)b.x, (f32)b.y, (f32)b.w, 1.0f, bd);
    app_rect(app, (f32)b.x, (f32)(b.y + b.h - 1), (f32)b.w, 1.0f, bd);
    app_rect(app, (f32)b.x, (f32)b.y, 1.0f, (f32)b.h, bd);
    app_rect(app, (f32)(b.x + b.w - 1), (f32)b.y, 1.0f, (f32)b.h, bd);
}

static DrawColor g_opt_hue_swatch_color;

static void options_hue_swatch_draw(App *app, DrawRect b, void *data) {
    (void)data;
    app_rect(app, (f32)b.x, (f32)b.y, (f32)b.w, (f32)b.h, g_opt_hue_swatch_color);
    DrawColor bd = ui_theme()->border_hot;
    app_rect(app, (f32)b.x, (f32)b.y, (f32)b.w, 1.0f, bd);
    app_rect(app, (f32)b.x, (f32)(b.y + b.h - 1), (f32)b.w, 1.0f, bd);
    app_rect(app, (f32)b.x, (f32)b.y, 1.0f, (f32)b.h, bd);
    app_rect(app, (f32)(b.x + b.w - 1), (f32)b.y, 1.0f, (f32)b.h, bd);
}

static void options_section_header(App *app, const char *key, const char *title) {
    UIWidget *lbl = ui_label(app, key, "%s", title);
    lbl->width = ui_fill();
    lbl->height = ui_px(18);
    lbl->padding = 0;
    lbl->flags |= UI_BOLD;
    lbl->color = ui_theme()->focus_border;
}

static void options_begin_row(App *app, const char *key) {
    UIWidget *row = ui_row(app, key);
    row->width = ui_fill();
    row->height = ui_px(24);
    row->gap = 6;
    ui_begin(app, row);
}

static UIWidget *options_drawer_surface_begin(App *app, const char *key, DrawRect dr) {
    const UITheme *t = ui_theme();
    UIWidget *drawer = ui_column(app, key);
    drawer->flags |= UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND | UI_SHADOW;
    drawer->x = dr.x;
    drawer->y = dr.y;
    drawer->width = ui_px((f32)dr.w);
    drawer->height = ui_px((f32)dr.h);
    drawer->padding = 10;
    drawer->gap = 6;
    drawer->radius = 5.0f;
    drawer->background = draw_color(t->popup_bg.r, t->popup_bg.g, t->popup_bg.b, 248);
    drawer->border = t->popup_border;
    ui_begin(app, drawer);
    return drawer;
}

static void options_drawer_draw(App *app, AppState *st, const ProjectAPI *api, int locked) {
    const ProjectView *v = api ? api->view : NULL;
    g_theme_changed_frame = 0;
    if (!st || locked) {
        if (st) st->opt_hue_preview_active = 0;
        g_tm_options_pane = -1;
        g_panel_chrome_live = Clamp(0, st ? st->opt_panel_chrome : PANEL_CHROME_OKLAB_TINT, PANEL_CHROME_COUNT - 1);
        g_theme_live = Clamp(0, st ? st->opt_theme : UI_THEME_SLATE_DARK, UI_THEME_COUNT - 1);
        ui_set_theme_preset((UIThemeId)g_theme_live);
        if (st) tm_sync_live_visuals(st, st->opt_git_diff_style, 0, NULL, 0.0f);
        return;
    }

    i32 live_style = Clamp(0, st->opt_git_diff_style, GIT_DIFF_STYLE_COUNT - 1);
    i32 live_chrome = Clamp(0, st->opt_panel_chrome, PANEL_CHROME_COUNT - 1);
    i32 prev_theme_live = g_theme_live;
    i32 live_theme = Clamp(0, st->opt_theme, UI_THEME_COUNT - 1);
    const char *active_ext = NULL;
    int close_tm_popover = 0;

    /* ---- 1. Main Global Options Drawer (Ctrl+,) ---- */
    if (st->options_open) {
        DrawRect dr = options_drawer_rect(app, (v && v->options_diag[0]) ? 1 : 0);
        UIWidget *drawer = options_drawer_surface_begin(app, "options_drawer", dr);

        options_begin_row(app, "opt_hdr");
        UIWidget *title = ui_label(app, "opt_title", "Options");
        title->width = ui_fill();
        title->height = ui_px(24);
        title->padding = 0;
        title->flags |= UI_BOLD;
        title->color = LIGHT_FG;

        UIWidget *reset_btn = ui_button(app, "opt_reset", "Reset");
        reset_btn->tooltip = "Reset managerc.ini to commented defaults (asks confirmation)";
        if (btn_quiet(app, reset_btn, 52, 0, 0)) {
            st->options_open = 0;
            g_tm_options_pane = -1;
            confirm_modal_open(st, CONFIRM_ACTION_RESET_INI);
        }
        UIWidget *close_btn = ui_button(app, "opt_close", "");
        close_btn->icon = UI_ICON_CLOSE;
        close_btn->tooltip = "Close Options (Esc or Ctrl+,)";
        if (btn_quiet(app, close_btn, 24, 0, 0)) st->options_open = 0;
        ui_end(app);

        options_section_header(app, "opt_sec_ui", "Interface");
        for (int i = 0; i < SETTING_COUNT; ++i) {
            const SettingDef *def = &SETTINGS_SCHEMA[i];
            if (def->scope != SETTING_SCOPE_GLOBAL) continue;
            if (def->kind == SETTING_ENUM) {
                i32 live_val = 0;
                settings_draw_enum_row(app, st, api, def, &live_val);
                if (def->id == SET_THEME) live_theme = live_val;
                if (def->id == SET_PANEL_CHROME) live_chrome = live_val;
            } else if (def->kind == SETTING_FLOAT) {
                settings_draw_slider_row(app, st, api, def, "opt");
            } else if (def->kind == SETTING_BOOL) {
                settings_draw_bool_row(app, st, api, def);
            }
        }

        int primary_tm = pane_primary_treemap(st);
        if (primary_tm >= 0) {
            options_begin_row(app, "opt_r_tm_jump");
            UIWidget *tm_jump = ui_button(app, "opt_open_tm", "Treemap & lens options\xe2\x80\xa6");
            tm_jump->tooltip = "Open Treemap, Git Diff lens, and Filetype Hue settings";
            if (btn_secondary(app, tm_jump, 0, 0)) {
                st->options_open = 0;
                g_tm_options_pane = primary_tm;
                g_tm_options_just_opened = 1;
            }
            ui_end(app);
        }

        const char *ini_display = (v && v->options_path[0]) ? v->options_path : "~/.config/managerc/managerc.ini";
        UIWidget *fpath = ui_label(app, "opt_ini_path", "%s", ini_display);
        fpath->width = ui_fill();
        fpath->height = ui_px(18);
        fpath->padding = 0;
        fpath->flags |= UI_ELLIPSIS;
        fpath->color = DIM_FG;
        ui_tooltip(app, fpath, "Live-synced INI config (edits preserve comments):\n%s", ini_display);

        if (v && v->options_diag[0]) {
            UIWidget *diag = ui_label(app, "opt_ini_diag", "%s", v->options_diag);
            diag->width = ui_fill();
            diag->height = ui_px(18);
            diag->padding = 0;
            diag->flags |= UI_ELLIPSIS;
            diag->color = ui_theme()->warn;
            ui_tooltip(app, diag, "INI diagnostic: %s", v->options_diag);
        }
        ui_end(app);

        if (key_went_down(&app->input, KEY_ESCAPE)) {
            st->options_open = 0;
            app->input.keys_went_down[KEY_ESCAPE >> 5] &= ~(1u << (KEY_ESCAPE & 31));
            drawer->width = ui_px(0);
            drawer->height = ui_px(0);
            drawer->flags &= ~(u32)(UI_DRAW_BACKGROUND | UI_SHADOW);
            drawer->flags |= UI_DISABLED;
            drawer->border.a = 0;
        }
    }

    /* ---- 2. Unified Treemap Options Popover (from '...' in any Treemap pane) ---- */
    if (g_tm_options_pane >= 0 && g_tm_options_pane < PANE_MAX &&
        pane_is_leaf_kind(st->pane_kind[g_tm_options_pane]) &&
        pane_is_treemap_view(st->pane_view[g_tm_options_pane])) {
        int tp = g_tm_options_pane;
        u32 ov_mask = g_tm_pane_overflow_mask[tp];
        DrawRect tr = tm_options_popover_rect(app, tp, ov_mask, st->hidden_count);
        UIWidget *pop = options_drawer_surface_begin(app, "tm_options_popover", tr);

        options_begin_row(app, "tm_opt_hdr");
        UIWidget *title = ui_label(app, "tm_opt_title", "Treemap Options");
        title->width = ui_fill();
        title->height = ui_px(24);
        title->padding = 0;
        title->flags |= UI_BOLD;
        title->color = LIGHT_FG;

        UIWidget *close_btn = ui_button(app, "tm_opt_close", "");
        close_btn->icon = UI_ICON_CLOSE;
        close_btn->tooltip = "Close Treemap Options (Esc)";
        if (btn_quiet(app, close_btn, 24, 0, 0)) close_tm_popover = 1;
        ui_end(app);

        /* Overflowed narrow-pane navigation/lens quick controls when header is tight. */
        if (ov_mask & TM_OV_NAV) {
            options_begin_row(app, "tm_ov_nav_row");
            UIWidget *bb = ui_button(app, "tm_ov_back", "Back");
            if (btn_secondary(app, bb, 68, !nav_can_back(st))) nav_step(app, st, api, -1);
            UIWidget *fb = ui_button(app, "tm_ov_fwd", "Forward");
            if (btn_secondary(app, fb, 76, !nav_can_forward(st))) nav_step(app, st, api, +1);
            if (st->pane_zoom[tp] > 0) {
                UIWidget *rb = ui_button(app, "tm_ov_root", "Root");
                if (btn_secondary(app, rb, 0, 0)) nav_zoom_treemap(app, st, api, tp, 0);
            }
            ui_end(app);
        }
        if (ov_mask & (TM_OV_COLOR | TM_OV_METRIC)) {
            options_begin_row(app, "tm_ov_lens_row");
            if (ov_mask & TM_OV_COLOR) {
                UIWidget *cb = ui_button(app, "tm_ov_color", "Color: %s",
                                         COLOR_LABELS[Clamp(0, st->pane_color[tp], COLOR_MODE_COUNT - 1)]);
                if (btn_secondary(app, cb, 0, 0)) {
                    int next = (st->pane_color[tp] + 1) % COLOR_MODE_COUNT;
                    undo_push(app, &st->pane_color[tp], sizeof(st->pane_color[tp]));
                    st->pane_color[tp] = next;
                    tm_rpc_sync_pane(app, tp, -1, next, -1, -1, -1, 2);
                    undo_commit(app);
                }
            }
            if (ov_mask & TM_OV_METRIC) {
                UIWidget *mb = ui_button(app, "tm_ov_metric", "Size: %s",
                                         TM_UI_METRIC_LABELS[tm_metric_to_ui(st->pane_metric[tp])]);
                if (btn_secondary(app, mb, 0, 0)) {
                    int next = tm_metric_from_ui(!tm_metric_to_ui(st->pane_metric[tp]));
                    undo_push(app, &st->pane_metric[tp], sizeof(st->pane_metric[tp]));
                    st->pane_metric[tp] = next;
                    tm_rpc_sync_pane(app, tp, next, -1, -1, -1, -1, 2);
                    undo_commit(app);
                }
            }
            ui_end(app);
        }

        /* Auto-generated SETTING_SCOPE_TREEMAP controls grouped by category. */
        options_section_header(app, "opt_sec_git", "Git Diff Lens");
        settings_draw_enum_row(app, st, api, &SETTINGS_SCHEMA[SET_GIT_DIFF_STYLE], &live_style);

        UIWidget *ramp = ui_column(app, "opt_ramp_preview");
        ramp->width = ui_fill();
        ramp->height = ui_px(20);
        ramp->custom_draw = options_ramp_preview_draw;
        ramp->tooltip = "Left: untouched gray  \xc2\xb7  Right: modified ramp with center-point tick";

        settings_draw_bool_row(app, st, api, &SETTINGS_SCHEMA[SET_GIT_DIFF_LOG_SCALE]);
        settings_draw_slider_row(app, st, api, &SETTINGS_SCHEMA[SET_GIT_DIFF_INTENSITY], "opt");
        settings_draw_slider_row(app, st, api, &SETTINGS_SCHEMA[SET_GIT_DIFF_CENTER_HUE], "opt");
        settings_draw_slider_row(app, st, api, &SETTINGS_SCHEMA[SET_GIT_DIFF_CENTER_CHROMA], "opt");

        options_section_header(app, "opt_sec_tm", "Treemap");
        settings_draw_slider_row(app, st, api, &SETTINGS_SCHEMA[SET_CHROMA_BOOST], "opt");

        options_begin_row(app, "opt_r_toggles");
        const SettingDef *fdef = &SETTINGS_SCHEMA[SET_SHOW_FOLDERS];
        UIWidget *wbtn = ui_button(app, fdef->widget_key, "%s", fdef->label);
        wbtn->tooltip = fdef->tooltip;
        if (checkbox_btn(app, wbtn, 0, setting_get_bool(st, SET_SHOW_FOLDERS), 0)) {
            setting_apply_bool(app, st, api, SET_SHOW_FOLDERS, !setting_get_bool(st, SET_SHOW_FOLDERS));
        }
        const SettingDef *bdef = &SETTINGS_SCHEMA[SET_SHOW_BINARIES];
        UIWidget *bbtn = ui_button(app, bdef->widget_key, "%s", bdef->label);
        bbtn->tooltip = bdef->tooltip;
        if (checkbox_btn(app, bbtn, 0, setting_get_bool(st, SET_SHOW_BINARIES), 0)) {
            setting_apply_bool(app, st, api, SET_SHOW_BINARIES, !setting_get_bool(st, SET_SHOW_BINARIES));
        }
        ui_end(app);

        options_begin_row(app, "opt_r_def");
        const SettingDef *sdef = &SETTINGS_SCHEMA[SET_SAVE_TM_DEFAULTS];
        UIWidget *save_def = ui_button(app, sdef->widget_key, "%s", sdef->label);
        save_def->tooltip = sdef->tooltip;
        if (btn_secondary(app, save_def, 0, 0)) {
            setting_run_action(st, api, SET_SAVE_TM_DEFAULTS);
        }
        ui_end(app);

        if (st->hidden_count > 0) {
            options_begin_row(app, "opt_r_hidden");
            UIWidget *hlbl = ui_label(app, "opt_hlbl", "Hidden items (%d)", st->hidden_count);
            hlbl->width = ui_fill();
            hlbl->height = ui_px(24);
            hlbl->padding = 0;
            hlbl->color = MUTED_FG;
            UIWidget *hclr = ui_button(app, "opt_show_all_hidden", "Show all");
            hclr->tooltip = "Restore all hidden files and folders in treemap";
            if (btn_secondary(app, hclr, 76, 0)) {
                tm_unhide_all(app, st);
            }
            ui_end(app);
        }

        /* Filetype Hues ([colors]) */
        options_section_header(app, "opt_sec_colors", "Filetype Hues ([colors])");
        int ext_count = (v && v->hue_rule_count > 0) ? Min(v->hue_rule_count, PROJECT_HUE_RULES_MAX) : 0;
        const char *ext_labels[PROJECT_HUE_RULES_MAX];
        for (int i = 0; i < ext_count; ++i) ext_labels[i] = v->hue_rules[i].ext;

        if (ext_count > 0) {
            st->opt_hue_ext_index = Clamp(0, st->opt_hue_ext_index, ext_count - 1);
            i32 live_ext = st->opt_hue_ext_index;

            options_begin_row(app, "opt_r_ext");
            UIWidget *edd = ui_dropdown(app, "opt_hue_ext", &st->opt_hue_ext_index, &live_ext,
                                        ext_labels, ext_count);
            dropdown_size(edd, 112);
            edd->tooltip = "Select filetype extension to tune its Oklch hue";

            int chosen_ext = Clamp(0, live_ext, ext_count - 1);
            active_ext = v->hue_rules[chosen_ext].ext;
            if (!g_opt_ui.hue_slider_init || g_opt_ui.hue_slider_ext != chosen_ext) {
                g_opt_ui.hue_slider_val = v->hue_rules[chosen_ext].hue_deg;
                g_opt_ui.hue_slider_ext = chosen_ext;
                g_opt_ui.hue_slider_init = 1;
            }

            f32 sw_chroma = v->hue_rules[chosen_ext].chroma > 0.0f ? v->hue_rules[chosen_ext].chroma : 0.105f;
            g_opt_hue_swatch_color = oklch_to_srgb(0.475f, Clamp(0.04f, sw_chroma * st->opt_chroma_boost, 0.21f),
                                                   tm_deg_to_rad(g_opt_ui.hue_slider_val), 255);
            UIWidget *sw = ui_column(app, "opt_hue_sw");
            sw->width = ui_px(24);
            sw->height = ui_px(24);
            sw->custom_draw = options_hue_swatch_draw;

            UIWidget *hsl = ui_slider(app, "opt_s_fthue", &g_opt_ui.hue_slider_val, 0.0f, 359.0f);
            hsl->width = ui_fill();
            hsl->height = ui_px(24);
            hsl->padding = 4;
            hsl->background = SUNKEN_BG;
            hsl->color = LIGHT_FG;
            UISignal hsig = ui_signal(app, hsl);
            if (hsig.changed) g_settings_dirty_mask |= (1u << 6);
            st->opt_hue_preview_active = (hsig.held || (g_settings_dirty_mask & (1u << 6))) ? 1 : 0;
            st->opt_hue_preview_deg = g_opt_ui.hue_slider_val;
            if ((g_settings_dirty_mask & (1u << 6)) && !hsig.held) {
                g_settings_dirty_mask &= ~(1u << 6);
                settings_send_fixed(api, "colors", active_ext, g_opt_ui.hue_slider_val, 1);
                st->opt_hue_preview_active = 0;
            }
            ui_end(app);
        }

        ui_end(app);

        if (key_went_down(&app->input, KEY_ESCAPE)) {
            close_tm_popover = 1;
            app->input.keys_went_down[KEY_ESCAPE >> 5] &= ~(1u << (KEY_ESCAPE & 31));
        } else if (!g_tm_options_just_opened && mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT)) {
            int mx = (int)app->input.mouse_x;
            int my = (int)app->input.mouse_y;
            int in_pop = mx >= tr.x && mx < tr.x + tr.w && my >= tr.y && my < tr.y + tr.h;
            if (!in_pop && !ui_pointer_in_popup(app)) close_tm_popover = 1;
        }
        if (close_tm_popover) {
            g_tm_options_pane = -1;
            st->opt_hue_preview_active = 0;
            pop->width = ui_px(0);
            pop->height = ui_px(0);
            pop->flags &= ~(u32)(UI_DRAW_BACKGROUND | UI_SHADOW);
            pop->flags |= UI_DISABLED;
            pop->border.a = 0;
        }
    } else {
        g_tm_options_pane = -1;
        st->opt_hue_preview_active = 0;
    }

    g_tm_options_just_opened = 0;
    g_panel_chrome_live = Clamp(0, live_chrome, PANEL_CHROME_COUNT - 1);
    g_theme_live = Clamp(0, live_theme, UI_THEME_COUNT - 1);
    ui_set_theme_preset((UIThemeId)g_theme_live);
    if (g_theme_live != prev_theme_live) g_theme_changed_frame = 1;
    app->text.size = Clamp(11.0f, st->opt_font_size, 20.0f);
    tm_sync_live_visuals(st, live_style, st->opt_hue_preview_active, active_ext, st->opt_hue_preview_deg);
}

#endif /* MANAGERC_OPTIONS_DRAWER_H */
