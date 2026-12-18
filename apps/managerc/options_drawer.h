#ifndef MANAGERC_OPTIONS_DRAWER_H
#define MANAGERC_OPTIONS_DRAWER_H

/* Unobtrusive right-side live Options drawer synced bidirectionally with
 * managerc.ini (Prospero-style in-place line editing + live disk reload). */

static const char *const OPT_GIT_STYLE_LABELS[GIT_DIFF_STYLE_COUNT] = {
    "Intensity",
    "Magnitude ramp",
    "Net +/- ramp",
};

static const char *const OPT_GIT_STYLE_KEYS[GIT_DIFF_STYLE_COUNT] = {
    "intensity",
    "magnitude",
    "diverging",
};

static const char *const OPT_METRIC_KEYS[METRIC_COUNT] = {
    "lines",
    "code_lines",
    "statements",
    "bytes",
};

static const char *const OPT_COLOR_KEYS[COLOR_MODE_COUNT] = {
    "file_type",
    "directory",
    "activity_heat",
    "recency",
    "git_diff",
    "coupling",
    "linter",
};

static const char *const OPT_PANEL_CHROME_LABELS[PANEL_CHROME_COUNT] = {
    "Classic",
    "Oklab tint",
    "Essence frame",
};

static const char *const OPT_PANEL_CHROME_KEYS[PANEL_CHROME_COUNT] = {
    "classic",
    "oklab_tint",
    "essence_frame",
};

typedef struct {
    u32 dirty_mask; /* bits 0..7 track sliders waiting for mouse-release INI flush */
    f32 hue_slider_val;
    int hue_slider_ext;
    int hue_slider_init;
    int preview_style;
} OptionsDrawerScratch;

static OptionsDrawerScratch g_opt_ui;

static void options_send_str(const ProjectAPI *api, const char *section, const char *key, const char *val) {
    if (!api || !api->request || !section || !key || !val) return;
    char cmd[256];
    cstr_fmt(cmd, sizeof cmd, "opt %s %s %s", section, key, val);
    api->request(cmd);
}

static void options_send_fixed(const ProjectAPI *api, const char *section, const char *key, f32 val, int decimals) {
    if (!api || !api->request || !section || !key) return;
    char cmd[256];
    cstr_fmt(cmd, sizeof cmd, "opt %s %s %.*f", section, key, decimals, (f64)val);
    api->request(cmd);
}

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
}

static DrawRect options_drawer_rect(const App *app, int has_diag) {
    int sw = Max(320, app->input.screen_w);
    int sh = Max(240, app->input.screen_h);
    int w = Min(312, sw - 20);
    int desired_h = has_diag ? 574 : 550;
    int h = Min(sh - 80, desired_h);
    if (h < 220) h = Max(120, sh - 60);
    return draw_rect(sw - w - 10, 46, w, h);
}

static int options_drawer_contains(const App *app, const AppState *st, int mx, int my) {
    if (!st || !st->options_open) return 0;
    const ProjectAPI *api = (app && app->host) ? app->host->project : NULL;
    int has_diag = (api && api->view && api->view->options_diag[0] != '\0');
    DrawRect r = options_drawer_rect(app, has_diag);
    return mx >= r.x && mx < r.x + r.w && my >= r.y && my < r.y + r.h;
}

static void options_ramp_preview_draw(App *app, DrawRect b, void *data) {
    (void)data;
    if (b.w < 40 || b.h < 10) return;
    /* Left chip: untouched cool slate-gray so midpoint separation is immediately obvious. */
    int gray_w = 46;
    DrawColor gray = oklch_to_srgb(0.305f, 0.012f, tm_deg_to_rad(248.0f), 255);
    app_rect(app, (f32)b.x, (f32)b.y, (f32)gray_w, (f32)b.h, gray);
    app_rect(app, (f32)(b.x + gray_w), (f32)b.y, 1.0f, (f32)b.h, SEAM_BG);
    app_text(app, (f32)(b.x + 5), (f32)(b.y + 3), draw_rect(b.x, b.y, gray_w, b.h),
             (DrawColor){185, 194, 208, 255}, 0, "Clean");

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
    /* Hairline center tick marking the distinct non-gray midpoint. */
    int mid_x = rx + rw / 2;
    app_rect(app, (f32)mid_x, (f32)b.y, 1.0f, (f32)b.h, (DrawColor){244, 248, 255, 185});
    /* Subtle outer frame. */
    DrawColor bd = (DrawColor){72, 82, 98, 255};
    app_rect(app, (f32)b.x, (f32)b.y, (f32)b.w, 1.0f, bd);
    app_rect(app, (f32)b.x, (f32)(b.y + b.h - 1), (f32)b.w, 1.0f, bd);
    app_rect(app, (f32)b.x, (f32)b.y, 1.0f, (f32)b.h, bd);
    app_rect(app, (f32)(b.x + b.w - 1), (f32)b.y, 1.0f, (f32)b.h, bd);
}

static DrawColor g_opt_hue_swatch_color;

static void options_hue_swatch_draw(App *app, DrawRect b, void *data) {
    (void)data;
    app_rect(app, (f32)b.x, (f32)b.y, (f32)b.w, (f32)b.h, g_opt_hue_swatch_color);
    DrawColor bd = (DrawColor){86, 98, 118, 255};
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
    lbl->color = (DrawColor){142, 186, 236, 255};
}

static void options_slider_row(App *app, const ProjectAPI *api,
                               const char *key, const char *label,
                               f32 *val, f32 lo, f32 hi,
                               int dirty_bit, const char *ini_section, const char *ini_key,
                               int decimals) {
    char rkey[48], lkey[48], skey[48];
    StrBuf rb = sb_from_buf(rkey, sizeof(rkey));
    sb_cstr(&rb, "opt_r_");
    sb_cstr(&rb, key);
    StrBuf lb = sb_from_buf(lkey, sizeof(lkey));
    sb_cstr(&lb, "opt_l_");
    sb_cstr(&lb, key);
    StrBuf sb = sb_from_buf(skey, sizeof(skey));
    sb_cstr(&sb, "opt_s_");
    sb_cstr(&sb, key);

    UIWidget *row = ui_row(app, rkey);
    row->width = ui_fill();
    row->height = ui_px(22);
    row->gap = 6;
    ui_begin(app, row);

    UIWidget *lbl = ui_label(app, lkey, "%s", label);
    lbl->width = ui_px(96);
    lbl->height = ui_px(22);
    lbl->padding = 0;
    lbl->color = MUTED_FG;

    UIWidget *sl = ui_slider(app, skey, val, lo, hi);
    sl->width = ui_fill();
    sl->height = ui_px(22);
    sl->padding = 4;
    sl->background = SUNKEN_BG;
    sl->color = LIGHT_FG;
    UISignal sig = ui_signal(app, sl);
    if (sig.changed) g_opt_ui.dirty_mask |= (1u << dirty_bit);
    if ((g_opt_ui.dirty_mask & (1u << dirty_bit)) && !sig.held) {
        g_opt_ui.dirty_mask &= ~(1u << dirty_bit);
        options_send_fixed(api, ini_section, ini_key, *val, decimals);
    }

    ui_end(app);
}

static void options_begin_row(App *app, const char *key) {
    UIWidget *row = ui_row(app, key);
    row->width = ui_fill();
    row->height = ui_px(24);
    row->gap = 6;
    ui_begin(app, row);
}

static void options_drawer_draw(App *app, AppState *st, const ProjectAPI *api, int locked) {
    const ProjectView *v = api ? api->view : NULL;
    if (!st || !st->options_open || locked) {
        st->opt_hue_preview_active = 0;
        g_panel_chrome_live = Clamp(0, st ? st->opt_panel_chrome : PANEL_CHROME_OKLAB_TINT, PANEL_CHROME_COUNT - 1);
        tm_sync_live_visuals(st, st->opt_git_diff_style, 0, NULL, 0.0f);
        return;
    }

    DrawRect dr = options_drawer_rect(app, (v && v->options_diag[0]) ? 1 : 0);
    UIWidget *drawer = ui_column(app, "options_drawer");
    drawer->flags |= UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND | UI_SHADOW;
    drawer->x = dr.x;
    drawer->y = dr.y;
    drawer->width = ui_px((f32)dr.w);
    drawer->height = ui_px((f32)dr.h);
    drawer->padding = 10;
    drawer->gap = 6;
    drawer->radius = 5.0f;
    drawer->background = (DrawColor){24, 28, 36, 248};
    drawer->border = (DrawColor){68, 78, 94, 255};
    ui_begin(app, drawer);

    /* Header row */
    options_begin_row(app, "opt_hdr");
    UIWidget *title = ui_label(app, "opt_title", "Options");
    title->width = ui_fill();
    title->height = ui_px(24);
    title->padding = 0;
    title->flags |= UI_BOLD;
    title->color = LIGHT_FG;

    UIWidget *reset_btn = ui_button(app, "opt_reset", "Reset");
    reset_btn->tooltip = "Reset managerc.ini to commented defaults";
    if (action(app, reset_btn, 52, 0, 0) && api && api->request) {
        api->request("opt-reset");
        g_opt_ui.dirty_mask = 0;
        g_opt_ui.hue_slider_init = 0;
    }
    UIWidget *close_btn = ui_button(app, "opt_close", "");
    close_btn->icon = UI_ICON_CLOSE;
    close_btn->tooltip = "Close Options (Esc or Ctrl+,)";
    if (action(app, close_btn, 24, 0, 0)) st->options_open = 0;
    ui_end(app);

    /* ---- Git Diff section ---- */
    options_section_header(app, "opt_sec_git", "Git Diff");

    i32 live_style = Clamp(0, st->opt_git_diff_style, GIT_DIFF_STYLE_COUNT - 1);
    options_begin_row(app, "opt_r_style");
    UIWidget *slbl = ui_label(app, "opt_l_style", "Color style");
    slbl->width = ui_px(96);
    slbl->height = ui_px(24);
    slbl->padding = 0;
    slbl->color = MUTED_FG;
    UIWidget *sdd = ui_dropdown(app, "opt_git_style", &st->opt_git_diff_style, &live_style,
                                OPT_GIT_STYLE_LABELS, GIT_DIFF_STYLE_COUNT);
    style(sdd, 0, 24, 8, EDGE_BG);
    sdd->tooltip = "How modified files scale by lines changed\nHover options for live treemap preview";
    if (ui_signal(app, sdd).changed) {
        options_send_str(api, "git_diff", "style", OPT_GIT_STYLE_KEYS[Clamp(0, st->opt_git_diff_style, GIT_DIFF_STYLE_COUNT - 1)]);
    }
    ui_end(app);

    UIWidget *ramp = ui_column(app, "opt_ramp_preview");
    ramp->width = ui_fill();
    ramp->height = ui_px(22);
    ramp->custom_draw = options_ramp_preview_draw;
    ramp->tooltip = "Left: untouched gray  \xc2\xb7  Right: modified ramp with center-point tick";

    options_begin_row(app, "opt_r_scale");
    UIWidget *sclbl = ui_label(app, "opt_l_scale", "Line scale");
    sclbl->width = ui_px(96);
    sclbl->height = ui_px(24);
    sclbl->padding = 0;
    sclbl->color = MUTED_FG;
    UIWidget *scale_btn = ui_button(app, "opt_git_scale",
                                    st->opt_git_diff_log_scale ? "Log relative" : "Linear relative");
    scale_btn->tooltip = "Log highlights small vs large diffs; Linear scales strictly proportionally";
    if (action(app, scale_btn, 0, st->opt_git_diff_log_scale, 0)) {
        undo_push(app, &st->opt_git_diff_log_scale, sizeof(st->opt_git_diff_log_scale));
        st->opt_git_diff_log_scale = !st->opt_git_diff_log_scale;
        undo_commit(app);
        options_send_str(api, "git_diff", "scale", st->opt_git_diff_log_scale ? "log" : "linear");
    }
    ui_end(app);

    options_slider_row(app, api, "git_int", "Intensity", &st->opt_git_diff_intensity, 0.50f, 1.50f,
                       0, "git_diff", "intensity", 2);
    options_slider_row(app, api, "git_hue", "Center hue", &st->opt_git_diff_center_hue, 0.0f, 359.0f,
                       1, "git_diff", "center_hue", 1);
    options_slider_row(app, api, "git_chr", "Center chroma", &st->opt_git_diff_center_chroma, 0.05f, 0.18f,
                       2, "git_diff", "center_chroma", 3);

    /* ---- Treemap section ---- */
    options_section_header(app, "opt_sec_tm", "Treemap");
    options_slider_row(app, api, "chroma", "Chroma boost", &st->opt_chroma_boost, 0.60f, 1.50f,
                       3, "treemap", "chroma_boost", 2);

    options_begin_row(app, "opt_r_toggles");
    UIWidget *wbtn = ui_button(app, "opt_wrap", st->hide_wrappers ? "Folders: Off" : "Folders: On");
    if (action(app, wbtn, 0, st->hide_wrappers, 0)) {
        int primary = pane_primary_treemap(st);
        undo_push(app, &st->hide_wrappers, sizeof(st->hide_wrappers));
        st->hide_wrappers = !st->hide_wrappers;
        if (primary >= 0 && primary < PANE_MAX) {
            undo_push(app, &st->pane_hide_wrappers[primary], sizeof(st->pane_hide_wrappers[primary]));
            st->pane_hide_wrappers[primary] = st->hide_wrappers;
            tm_rpc_sync_pane(app, primary, -1, -1, -1, st->hide_wrappers, -1, 2);
        }
        undo_commit(app);
        options_send_str(api, "treemap", "hide_wrappers", st->hide_wrappers ? "true" : "false");
    }
    UIWidget *bbtn = ui_button(app, "opt_bins", st->hide_binaries ? "Bins: Off" : "Bins: On");
    if (action(app, bbtn, 0, st->hide_binaries, 0)) {
        int primary = pane_primary_treemap(st);
        undo_push(app, &st->hide_binaries, sizeof(st->hide_binaries));
        st->hide_binaries = !st->hide_binaries;
        if (primary >= 0 && primary < PANE_MAX) {
            undo_push(app, &st->pane_hide_binaries[primary], sizeof(st->pane_hide_binaries[primary]));
            st->pane_hide_binaries[primary] = st->hide_binaries;
            tm_rpc_sync_pane(app, primary, -1, -1, -1, -1, st->hide_binaries, 2);
        }
        undo_commit(app);
        options_send_str(api, "treemap", "hide_binaries", st->hide_binaries ? "true" : "false");
    }
    ui_end(app);

    options_begin_row(app, "opt_r_def");
    UIWidget *save_def = ui_button(app, "opt_save_defaults", "Save current lens & metric as default");
    save_def->tooltip = "Write current Color lens and Metric into [treemap] in managerc.ini";
    if (action(app, save_def, 0, 0, 0)) {
        options_send_str(api, "treemap", "default_metric", OPT_METRIC_KEYS[Clamp(0, st->metric, METRIC_COUNT - 1)]);
        options_send_str(api, "treemap", "default_color", OPT_COLOR_KEYS[Clamp(0, st->color_mode, COLOR_MODE_COUNT - 1)]);
    }
    ui_end(app);

    /* ---- Filetype Hue ([colors]) section ---- */
    options_section_header(app, "opt_sec_colors", "Filetype Hues ([colors])");
    int ext_count = (v && v->hue_rule_count > 0) ? Min(v->hue_rule_count, PROJECT_HUE_RULES_MAX) : 0;
    const char *ext_labels[PROJECT_HUE_RULES_MAX];
    for (int i = 0; i < ext_count; ++i) ext_labels[i] = v->hue_rules[i].ext;

    const char *active_ext = NULL;
    if (ext_count > 0) {
        st->opt_hue_ext_index = Clamp(0, st->opt_hue_ext_index, ext_count - 1);
        i32 live_ext = st->opt_hue_ext_index;

        options_begin_row(app, "opt_r_ext");
        UIWidget *edd = ui_dropdown(app, "opt_hue_ext", &st->opt_hue_ext_index, &live_ext,
                                    ext_labels, ext_count);
        style(edd, 112, 24, 8, EDGE_BG);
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
        if (hsig.changed) g_opt_ui.dirty_mask |= (1u << 6);
        st->opt_hue_preview_active = (hsig.held || (g_opt_ui.dirty_mask & (1u << 6))) ? 1 : 0;
        st->opt_hue_preview_deg = g_opt_ui.hue_slider_val;
        if ((g_opt_ui.dirty_mask & (1u << 6)) && !hsig.held) {
            g_opt_ui.dirty_mask &= ~(1u << 6);
            options_send_fixed(api, "colors", active_ext, g_opt_ui.hue_slider_val, 1);
            st->opt_hue_preview_active = 0;
        }
        ui_end(app);
    }

    /* ---- UI section ---- */
    options_section_header(app, "opt_sec_ui", "Interface");
    i32 live_chrome = Clamp(0, st->opt_panel_chrome, PANEL_CHROME_COUNT - 1);
    options_begin_row(app, "opt_r_chrome");
    UIWidget *clbl = ui_label(app, "opt_l_chrome", "Panel chrome");
    clbl->width = ui_px(96);
    clbl->height = ui_px(24);
    clbl->padding = 0;
    clbl->color = MUTED_FG;
    UIWidget *cdd = ui_dropdown(app, "opt_panel_chrome", &st->opt_panel_chrome, &live_chrome,
                                OPT_PANEL_CHROME_LABELS, PANEL_CHROME_COUNT);
    style(cdd, 0, 24, 8, EDGE_BG);
    cdd->tooltip = "A/B pane header & hairline frame style\nHover options for live preview";
    if (ui_signal(app, cdd).changed) {
        options_send_str(api, "ui", "panel_chrome",
                         OPT_PANEL_CHROME_KEYS[Clamp(0, st->opt_panel_chrome, PANEL_CHROME_COUNT - 1)]);
    }
    ui_end(app);
    g_panel_chrome_live = Clamp(0, live_chrome, PANEL_CHROME_COUNT - 1);

    options_slider_row(app, api, "font_sz", "Font size", &st->opt_font_size, 11.0f, 20.0f,
                       4, "ui", "font_size", 1);
    options_slider_row(app, api, "anim_sp", "Anim speed", &st->opt_anim_speed, 0.25f, 3.00f,
                       5, "ui", "anim_speed", 2);
    app->text.size = Clamp(11.0f, st->opt_font_size, 20.0f);

    /* Footer: INI path + Prospero-style non-fatal parse diagnostic */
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
        diag->color = (DrawColor){236, 192, 118, 255};
        ui_tooltip(app, diag, "INI diagnostic: %s", v->options_diag);
    }

    ui_end(app);

    /* Escape closes the drawer only if no dropdown inside it consumed Escape. */
    if (key_went_down(&app->input, KEY_ESCAPE)) {
        st->options_open = 0;
        st->opt_hue_preview_active = 0;
        app->input.keys_went_down[KEY_ESCAPE >> 5] &= ~(1u << (KEY_ESCAPE & 31));
        drawer->width = ui_px(0);
        drawer->height = ui_px(0);
        drawer->flags &= ~(u32)(UI_DRAW_BACKGROUND | UI_SHADOW);
        drawer->flags |= UI_DISABLED;
        drawer->border.a = 0;
    }

    /* Apply live preview values immediately before workspace panes draw (zero-frame lag!). */
    tm_sync_live_visuals(st, live_style, st->opt_hue_preview_active, active_ext, st->opt_hue_preview_deg);
}

#endif /* MANAGERC_OPTIONS_DRAWER_H */
