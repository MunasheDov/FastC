#ifndef MANAGERC_SETTINGS_SCHEMA_H
#define MANAGERC_SETTINGS_SCHEMA_H

/* Unified metadata-driven Settings registry (raddbg + File Pilot inspired).
 * Each setting declares its type, range limits, step, INI mapping, and scope
 * once; UI widgets for the main Options drawer, the Treemap Options popover,
 * and inline Command Palette rows are all auto-generated from this schema. */

typedef enum {
    SETTING_BOOL = 0,
    SETTING_ENUM = 1,
    SETTING_FLOAT = 2,
    SETTING_HUE_EXT = 3,
    SETTING_ACTION = 4,
} SettingKind;

typedef enum {
    SETTING_SCOPE_GLOBAL = 0,
    SETTING_SCOPE_TREEMAP = 1,
} SettingScope;

typedef enum {
    SET_THEME = 0,
    SET_PANEL_CHROME,
    SET_FONT_SIZE,
    SET_ANIM_SPEED,
    SET_GIT_DIFF_STYLE,
    SET_GIT_DIFF_LOG_SCALE,
    SET_GIT_DIFF_INTENSITY,
    SET_GIT_DIFF_CENTER_HUE,
    SET_GIT_DIFF_CENTER_CHROMA,
    SET_CHROMA_BOOST,
    SET_SHOW_FOLDERS,
    SET_SHOW_BINARIES,
    SET_HUE_EXT,
    SET_SAVE_TM_DEFAULTS,
    SETTING_COUNT,
} SettingId;

typedef struct {
    SettingId id;
    SettingScope scope;
    SettingKind kind;
    const char *widget_key;
    const char *ini_section;
    const char *ini_key;
    const char *category;
    const char *label;
    const char *palette_title;
    const char *tooltip;
    f32 min_val;
    f32 max_val;
    f32 step;
    i32 decimals;
    i32 dirty_bit;
    const char *const *enum_labels;
    const char *const *enum_keys;
    i32 enum_count;
} SettingDef;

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

static const char *const OPT_THEME_LABELS[UI_THEME_COUNT] = {
    "Slate Dark",
    "Paper Light",
    "Midnight",
    "High Contrast",
};

static const char *const OPT_THEME_KEYS[UI_THEME_COUNT] = {
    "slate_dark",
    "paper_light",
    "midnight",
    "high_contrast",
};

static const char *const OPT_PANEL_CHROME_LABELS[PANEL_CHROME_COUNT] = {
    "Tonal lift",
    "Oklab wrapper",
    "Minimal hairline",
};

static const char *const OPT_PANEL_CHROME_KEYS[PANEL_CHROME_COUNT] = {
    "classic",
    "oklab_tint",
    "essence_frame",
};

static const SettingDef SETTINGS_SCHEMA[SETTING_COUNT] = {
    {
        .id = SET_THEME,
        .scope = SETTING_SCOPE_GLOBAL,
        .kind = SETTING_ENUM,
        .widget_key = "opt_theme",
        .ini_section = "ui",
        .ini_key = "theme",
        .category = "Interface",
        .label = "Theme",
        .palette_title = "Setting: Theme",
        .tooltip = "Global color theme across all panes, plugins, and host overlays\nHover options for live preview",
        .enum_labels = OPT_THEME_LABELS,
        .enum_keys = OPT_THEME_KEYS,
        .enum_count = UI_THEME_COUNT,
        .dirty_bit = -1,
    },
    {
        .id = SET_PANEL_CHROME,
        .scope = SETTING_SCOPE_GLOBAL,
        .kind = SETTING_ENUM,
        .widget_key = "opt_panel_chrome",
        .ini_section = "ui",
        .ini_key = "panel_chrome",
        .category = "Interface",
        .label = "Panel chrome",
        .palette_title = "Setting: Panel Chrome",
        .tooltip = "A/B pane header & hairline frame style\nHover options for live preview",
        .enum_labels = OPT_PANEL_CHROME_LABELS,
        .enum_keys = OPT_PANEL_CHROME_KEYS,
        .enum_count = PANEL_CHROME_COUNT,
        .dirty_bit = -1,
    },
    {
        .id = SET_FONT_SIZE,
        .scope = SETTING_SCOPE_GLOBAL,
        .kind = SETTING_FLOAT,
        .widget_key = "font_sz",
        .ini_section = "ui",
        .ini_key = "font_size",
        .category = "Interface",
        .label = "Font size",
        .palette_title = "Setting: Font Size",
        .tooltip = "Global UI and source font size (11..20 px)",
        .min_val = 11.0f,
        .max_val = 20.0f,
        .step = 0.5f,
        .decimals = 1,
        .dirty_bit = 4,
    },
    {
        .id = SET_ANIM_SPEED,
        .scope = SETTING_SCOPE_GLOBAL,
        .kind = SETTING_FLOAT,
        .widget_key = "anim_sp",
        .ini_section = "ui",
        .ini_key = "anim_speed",
        .category = "Interface",
        .label = "Anim speed",
        .palette_title = "Setting: Animation Speed",
        .tooltip = "Transition speed multiplier (0.25..3.00x)",
        .min_val = 0.25f,
        .max_val = 3.00f,
        .step = 0.25f,
        .decimals = 2,
        .dirty_bit = 5,
    },
    {
        .id = SET_GIT_DIFF_STYLE,
        .scope = SETTING_SCOPE_TREEMAP,
        .kind = SETTING_ENUM,
        .widget_key = "opt_git_style",
        .ini_section = "git_diff",
        .ini_key = "style",
        .category = "Git Diff Lens",
        .label = "Color style",
        .palette_title = "Setting: Git Diff Color Style",
        .tooltip = "How modified files scale by lines changed\nHover options for live treemap preview",
        .enum_labels = OPT_GIT_STYLE_LABELS,
        .enum_keys = OPT_GIT_STYLE_KEYS,
        .enum_count = GIT_DIFF_STYLE_COUNT,
        .dirty_bit = -1,
    },
    {
        .id = SET_GIT_DIFF_LOG_SCALE,
        .scope = SETTING_SCOPE_TREEMAP,
        .kind = SETTING_BOOL,
        .widget_key = "opt_git_scale",
        .ini_section = "git_diff",
        .ini_key = "scale",
        .category = "Git Diff Lens",
        .label = "Log relative line scale",
        .palette_title = "Setting: Git Diff Log Scale",
        .tooltip = "Log highlights small vs large diffs; unchecked scales strictly linearly",
        .dirty_bit = -1,
    },
    {
        .id = SET_GIT_DIFF_INTENSITY,
        .scope = SETTING_SCOPE_TREEMAP,
        .kind = SETTING_FLOAT,
        .widget_key = "git_int",
        .ini_section = "git_diff",
        .ini_key = "intensity",
        .category = "Git Diff Lens",
        .label = "Intensity",
        .palette_title = "Setting: Git Diff Intensity",
        .tooltip = "Oklab contrast intensity for modified tiles (0.50..1.50)",
        .min_val = 0.50f,
        .max_val = 1.50f,
        .step = 0.05f,
        .decimals = 2,
        .dirty_bit = 0,
    },
    {
        .id = SET_GIT_DIFF_CENTER_HUE,
        .scope = SETTING_SCOPE_TREEMAP,
        .kind = SETTING_FLOAT,
        .widget_key = "git_hue",
        .ini_section = "git_diff",
        .ini_key = "center_hue",
        .category = "Git Diff Lens",
        .label = "Center hue",
        .palette_title = "Setting: Git Diff Center Hue",
        .tooltip = "Midpoint Oklch hue in degrees (0..359)",
        .min_val = 0.0f,
        .max_val = 359.0f,
        .step = 10.0f,
        .decimals = 1,
        .dirty_bit = 1,
    },
    {
        .id = SET_GIT_DIFF_CENTER_CHROMA,
        .scope = SETTING_SCOPE_TREEMAP,
        .kind = SETTING_FLOAT,
        .widget_key = "git_chr",
        .ini_section = "git_diff",
        .ini_key = "center_chroma",
        .category = "Git Diff Lens",
        .label = "Center chroma",
        .palette_title = "Setting: Git Diff Center Chroma",
        .tooltip = "Midpoint Oklch chroma separation from gray (0.05..0.18)",
        .min_val = 0.05f,
        .max_val = 0.18f,
        .step = 0.01f,
        .decimals = 3,
        .dirty_bit = 2,
    },
    {
        .id = SET_CHROMA_BOOST,
        .scope = SETTING_SCOPE_TREEMAP,
        .kind = SETTING_FLOAT,
        .widget_key = "chroma",
        .ini_section = "treemap",
        .ini_key = "chroma_boost",
        .category = "Treemap",
        .label = "Chroma boost",
        .palette_title = "Setting: Treemap Chroma Boost",
        .tooltip = "Overall treemap color saturation multiplier (0.60..1.50)",
        .min_val = 0.60f,
        .max_val = 1.50f,
        .step = 0.05f,
        .decimals = 2,
        .dirty_bit = 3,
    },
    {
        .id = SET_SHOW_FOLDERS,
        .scope = SETTING_SCOPE_TREEMAP,
        .kind = SETTING_BOOL,
        .widget_key = "opt_wrap",
        .ini_section = "treemap",
        .ini_key = "hide_wrappers",
        .category = "Treemap",
        .label = "Show folders",
        .palette_title = "Setting: Treemap Show Folders",
        .tooltip = "Group files inside nested directory wrappers",
        .dirty_bit = -1,
    },
    {
        .id = SET_SHOW_BINARIES,
        .scope = SETTING_SCOPE_TREEMAP,
        .kind = SETTING_BOOL,
        .widget_key = "opt_bins",
        .ini_section = "treemap",
        .ini_key = "hide_binaries",
        .category = "Treemap",
        .label = "Show binaries",
        .palette_title = "Setting: Treemap Show Binaries",
        .tooltip = "Include binary files when sizing by Bytes",
        .dirty_bit = -1,
    },
    {
        .id = SET_HUE_EXT,
        .scope = SETTING_SCOPE_TREEMAP,
        .kind = SETTING_HUE_EXT,
        .widget_key = "opt_hue_ext",
        .ini_section = "colors",
        .ini_key = "",
        .category = "Filetype Hues ([colors])",
        .label = "Filetype hue",
        .palette_title = "Setting: Filetype Hues",
        .tooltip = "Tune Oklch hue per file extension",
        .min_val = 0.0f,
        .max_val = 359.0f,
        .step = 10.0f,
        .decimals = 1,
        .dirty_bit = 6,
    },
    {
        .id = SET_SAVE_TM_DEFAULTS,
        .scope = SETTING_SCOPE_TREEMAP,
        .kind = SETTING_ACTION,
        .widget_key = "opt_save_defaults",
        .ini_section = "treemap",
        .ini_key = "",
        .category = "Treemap",
        .label = "Save current lens & metric as default",
        .palette_title = "Setting: Save Current Treemap Defaults",
        .tooltip = "Write current Color lens and Metric into [treemap] in managerc.ini",
        .dirty_bit = -1,
    },
};

static u32 g_settings_dirty_mask;

static void settings_send_str(const ProjectAPI *api, const char *section, const char *key, const char *val) {
    if (!api || !api->request || !section || !key || !val) return;
    char cmd[256];
    cstr_fmt(cmd, sizeof cmd, "opt %s %s %s", section, key, val);
    api->request(cmd);
}

static void settings_send_fixed(const ProjectAPI *api, const char *section, const char *key, f32 val, int decimals) {
    if (!api || !api->request || !section || !key) return;
    char cmd[256];
    cstr_fmt(cmd, sizeof cmd, "opt %s %s %.*f", section, key, decimals, (f64)val);
    api->request(cmd);
}

static f32 *setting_float_ptr(AppState *st, SettingId id) {
    switch (id) {
        case SET_FONT_SIZE:             return &st->opt_font_size;
        case SET_ANIM_SPEED:            return &st->opt_anim_speed;
        case SET_GIT_DIFF_INTENSITY:    return &st->opt_git_diff_intensity;
        case SET_GIT_DIFF_CENTER_HUE:   return &st->opt_git_diff_center_hue;
        case SET_GIT_DIFF_CENTER_CHROMA:return &st->opt_git_diff_center_chroma;
        case SET_CHROMA_BOOST:          return &st->opt_chroma_boost;
        default:                        return NULL;
    }
}

static i32 *setting_enum_ptr(AppState *st, SettingId id) {
    switch (id) {
        case SET_THEME:          return &st->opt_theme;
        case SET_PANEL_CHROME:   return &st->opt_panel_chrome;
        case SET_GIT_DIFF_STYLE: return &st->opt_git_diff_style;
        default:                 return NULL;
    }
}

static int setting_get_bool(const AppState *st, SettingId id) {
    switch (id) {
        case SET_GIT_DIFF_LOG_SCALE: return st->opt_git_diff_log_scale != 0;
        case SET_SHOW_FOLDERS:       return st->hide_wrappers == 0;
        case SET_SHOW_BINARIES:      return st->hide_binaries == 0;
        default:                     return 0;
    }
}

static void setting_apply_bool(App *app, AppState *st, const ProjectAPI *api, SettingId id, int checked) {
    checked = checked ? 1 : 0;
    if (id == SET_GIT_DIFF_LOG_SCALE) {
        undo_push(app, &st->opt_git_diff_log_scale, sizeof(st->opt_git_diff_log_scale));
        st->opt_git_diff_log_scale = checked;
        undo_commit(app);
        settings_send_str(api, "git_diff", "scale", checked ? "log" : "linear");
    } else if (id == SET_SHOW_FOLDERS) {
        int hide = !checked;
        int primary = pane_primary_treemap(st);
        undo_push(app, &st->hide_wrappers, sizeof(st->hide_wrappers));
        st->hide_wrappers = hide;
        if (primary >= 0 && primary < PANE_MAX) {
            undo_push(app, &st->pane_hide_wrappers[primary], sizeof(st->pane_hide_wrappers[primary]));
            st->pane_hide_wrappers[primary] = hide;
            tm_rpc_sync_pane(app, primary, -1, -1, -1, hide, -1, 2);
        }
        undo_commit(app);
        settings_send_str(api, "treemap", "hide_wrappers", hide ? "true" : "false");
    } else if (id == SET_SHOW_BINARIES) {
        int hide = !checked;
        int primary = pane_primary_treemap(st);
        undo_push(app, &st->hide_binaries, sizeof(st->hide_binaries));
        st->hide_binaries = hide;
        if (primary >= 0 && primary < PANE_MAX) {
            undo_push(app, &st->pane_hide_binaries[primary], sizeof(st->pane_hide_binaries[primary]));
            st->pane_hide_binaries[primary] = hide;
            tm_rpc_sync_pane(app, primary, -1, -1, -1, -1, hide, 2);
        }
        undo_commit(app);
        settings_send_str(api, "treemap", "hide_binaries", hide ? "true" : "false");
    }
}

static void setting_apply_enum(App *app, AppState *st, const ProjectAPI *api, const SettingDef *def, i32 val) {
    i32 *ptr = setting_enum_ptr(st, def->id);
    if (!ptr || def->enum_count <= 0) return;
    val = Clamp(0, val, def->enum_count - 1);
    if (*ptr != val) {
        undo_push(app, ptr, sizeof(*ptr));
        *ptr = val;
        undo_commit(app);
    }
    if (def->id == SET_THEME) ui_set_theme_preset((UIThemeId)val);
    if (def->id == SET_PANEL_CHROME) g_panel_chrome_live = val;
    if (def->enum_keys) settings_send_str(api, def->ini_section, def->ini_key, def->enum_keys[val]);
}

static void setting_nudge_float(App *app, AppState *st, const ProjectAPI *api, const SettingDef *def, int dir) {
    f32 *ptr = setting_float_ptr(st, def->id);
    if (!ptr || dir == 0) return;
    f32 next = Clamp(def->min_val, *ptr + (f32)dir * def->step, def->max_val);
    if (next != *ptr) {
        undo_push(app, ptr, sizeof(*ptr));
        *ptr = next;
        undo_commit(app);
        if (def->id == SET_FONT_SIZE && app) app->text.size = next;
        settings_send_fixed(api, def->ini_section, def->ini_key, next, def->decimals);
    }
}

static void setting_run_action(AppState *st, const ProjectAPI *api, SettingId id) {
    if (id == SET_SAVE_TM_DEFAULTS) {
        settings_send_str(api, "treemap", "default_metric", OPT_METRIC_KEYS[Clamp(0, st->metric, METRIC_COUNT - 1)]);
        settings_send_str(api, "treemap", "default_color", OPT_COLOR_KEYS[Clamp(0, st->color_mode, COLOR_MODE_COUNT - 1)]);
    }
}

static void settings_draw_slider_row(App *app, AppState *st, const ProjectAPI *api,
                                     const SettingDef *def, const char *key_prefix) {
    f32 *val = setting_float_ptr(st, def->id);
    if (!val) return;
    char rkey[56], lkey[56], skey[56];
    cstr_fmt(rkey, sizeof rkey, "%s_r_%s", key_prefix, def->widget_key);
    cstr_fmt(lkey, sizeof lkey, "%s_l_%s", key_prefix, def->widget_key);
    cstr_fmt(skey, sizeof skey, "%s_s_%s", key_prefix, def->widget_key);

    UIWidget *row = ui_row(app, rkey);
    row->width = ui_fill();
    row->height = ui_px(22);
    row->gap = 6;
    ui_begin(app, row);

    UIWidget *lbl = ui_label(app, lkey, "%s", def->label);
    lbl->width = ui_px(96);
    lbl->height = ui_px(22);
    lbl->padding = 0;
    lbl->color = MUTED_FG;
    if (def->tooltip) lbl->tooltip = def->tooltip;

    UIWidget *sl = ui_slider(app, skey, val, def->min_val, def->max_val);
    sl->width = ui_fill();
    sl->height = ui_px(22);
    sl->padding = 4;
    sl->background = SUNKEN_BG;
    sl->color = LIGHT_FG;
    if (def->tooltip) sl->tooltip = def->tooltip;
    UISignal sig = ui_signal(app, sl);
    if (def->dirty_bit >= 0) {
        if (sig.changed) g_settings_dirty_mask |= (1u << (u32)def->dirty_bit);
        if ((g_settings_dirty_mask & (1u << (u32)def->dirty_bit)) && !sig.held) {
            g_settings_dirty_mask &= ~(1u << (u32)def->dirty_bit);
            settings_send_fixed(api, def->ini_section, def->ini_key, *val, def->decimals);
        }
    }
    if (def->id == SET_FONT_SIZE && app) {
        app->text.size = Clamp(def->min_val, *val, def->max_val);
    }
    ui_end(app);
}

static void settings_draw_enum_row(App *app, AppState *st, const ProjectAPI *api,
                                   const SettingDef *def, i32 *out_live) {
    i32 *ptr = setting_enum_ptr(st, def->id);
    if (!ptr || def->enum_count <= 0) return;
    *ptr = Clamp(0, *ptr, def->enum_count - 1);
    i32 live = *ptr;

    char rkey[56], lkey[56];
    cstr_fmt(rkey, sizeof rkey, "r_%s", def->widget_key);
    cstr_fmt(lkey, sizeof lkey, "l_%s", def->widget_key);

    UIWidget *row = ui_row(app, rkey);
    row->width = ui_fill();
    row->height = ui_px(24);
    row->gap = 6;
    ui_begin(app, row);

    UIWidget *lbl = ui_label(app, lkey, "%s", def->label);
    lbl->width = ui_px(96);
    lbl->height = ui_px(24);
    lbl->padding = 0;
    lbl->color = MUTED_FG;

    UIWidget *dd = ui_dropdown(app, def->widget_key, ptr, &live, def->enum_labels, def->enum_count);
    dropdown_size(dd, 0);
    if (def->tooltip) dd->tooltip = def->tooltip;
    if (ui_signal(app, dd).changed) {
        if (def->enum_keys) {
            settings_send_str(api, def->ini_section, def->ini_key,
                              def->enum_keys[Clamp(0, *ptr, def->enum_count - 1)]);
        }
    }
    ui_end(app);
    if (out_live) *out_live = Clamp(0, live, def->enum_count - 1);
}

static void settings_draw_bool_row(App *app, AppState *st, const ProjectAPI *api, const SettingDef *def) {
    char rkey[56];
    cstr_fmt(rkey, sizeof rkey, "r_%s", def->widget_key);
    UIWidget *row = ui_row(app, rkey);
    row->width = ui_fill();
    row->height = ui_px(24);
    row->gap = 6;
    ui_begin(app, row);

    int cur = setting_get_bool(st, def->id);
    UIWidget *btn = ui_button(app, def->widget_key, "%s", def->label);
    if (def->tooltip) btn->tooltip = def->tooltip;
    if (checkbox_btn(app, btn, 0, cur, 0)) {
        setting_apply_bool(app, st, api, def->id, !cur);
    }
    ui_end(app);
}

/* Inline setting row inside the Command Palette (raddbg + File Pilot style):
 * renders a live slider, classical checkbox, or enum cycler directly inside the row! */
static void settings_draw_palette_row(App *app, AppState *st, const ProjectAPI *api,
                                      const SettingDef *def, int row_idx, int is_selected,
                                      int *out_hovered, int *out_interacted) {
    char rkey[40], lkey[40], ckey[40];
    cstr_fmt(rkey, sizeof rkey, "pal_srow_%d", row_idx);
    cstr_fmt(lkey, sizeof lkey, "pal_slbl_%d", row_idx);
    cstr_fmt(ckey, sizeof ckey, "pal_sctl_%d", row_idx);

    UIWidget *row = ui_row(app, rkey);
    style(row, 0, 26, 2, is_selected ? ACTIVE_BG : EDGE_BG);
    row->pad_x = 6.0f;
    row->pad_y = 2.0f;
    row->gap = 8;
    row->flags |= UI_INTERACTIVE;
    UISignal rsig = ui_signal(app, row);
    if (rsig.hovered && out_hovered) *out_hovered = 1;
    ui_begin(app, row);

    if (def->kind == SETTING_BOOL) {
        int cur = setting_get_bool(st, def->id);
        UIWidget *cb = ui_button(app, ckey, "%s", def->palette_title);
        ui_apply_role(cb, UI_ROLE_CHECKBOX);
        cb->width = ui_fill();
        cb->height = ui_px(22);
        cb->pad_x = 4.0f;
        cb->pad_y = 1.0f;
        cb->flags |= UI_ELLIPSIS;
        if (cur) cb->flags |= UI_CHECKED;
        if (is_selected) cb->color = LIGHT_FG;
        UISignal csig = ui_signal(app, cb);
        if (csig.hovered && out_hovered) *out_hovered = 1;
        if (ui_clicked(app, cb)) {
            setting_apply_bool(app, st, api, def->id, !cur);
            if (out_interacted) *out_interacted = 1;
        }
    } else if (def->kind == SETTING_FLOAT) {
        f32 *ptr = setting_float_ptr(st, def->id);
        UIWidget *lbl = ui_label(app, lkey, "%s", def->palette_title);
        lbl->width = ui_fill();
        lbl->height = ui_px(22);
        lbl->padding = 2;
        lbl->flags |= UI_ELLIPSIS;
        lbl->color = LIGHT_FG;

        if (ptr) {
            UIWidget *sl = ui_slider(app, ckey, ptr, def->min_val, def->max_val);
            sl->width = ui_px(156);
            sl->height = ui_px(20);
            sl->padding = 3;
            sl->background = SUNKEN_BG;
            sl->color = LIGHT_FG;
            UISignal ssig = ui_signal(app, sl);
            if (ssig.hovered && out_hovered) *out_hovered = 1;
            if (def->dirty_bit >= 0) {
                if (ssig.changed) {
                    g_settings_dirty_mask |= (1u << (u32)def->dirty_bit);
                    if (out_interacted) *out_interacted = 1;
                }
                if ((g_settings_dirty_mask & (1u << (u32)def->dirty_bit)) && !ssig.held) {
                    g_settings_dirty_mask &= ~(1u << (u32)def->dirty_bit);
                    settings_send_fixed(api, def->ini_section, def->ini_key, *ptr, def->decimals);
                }
            }
            if (def->id == SET_FONT_SIZE && app) {
                app->text.size = Clamp(def->min_val, *ptr, def->max_val);
            }
        }
    } else if (def->kind == SETTING_ENUM) {
        i32 *ptr = setting_enum_ptr(st, def->id);
        i32 cur = ptr ? Clamp(0, *ptr, Max(1, def->enum_count) - 1) : 0;
        UIWidget *lbl = ui_label(app, lkey, "%s", def->palette_title);
        lbl->width = ui_fill();
        lbl->height = ui_px(22);
        lbl->padding = 2;
        lbl->flags |= UI_ELLIPSIS;
        lbl->color = LIGHT_FG;

        const char *val_lbl = (def->enum_labels && cur < def->enum_count) ? def->enum_labels[cur] : "";
        UIWidget *btn = ui_button(app, ckey, "\xe2\x80\xb9 %s \xe2\x80\xba", val_lbl);
        ui_apply_role(btn, UI_ROLE_SECONDARY);
        btn->width = ui_px(148);
        btn->height = ui_px(20);
        btn->pad_x = 6.0f;
        btn->pad_y = 1.0f;
        btn->flags |= UI_ELLIPSIS;
        UISignal bsig = ui_signal(app, btn);
        if (bsig.hovered && out_hovered) *out_hovered = 1;
        if (ui_clicked(app, btn) && def->enum_count > 0) {
            setting_apply_enum(app, st, api, def, (cur + 1) % def->enum_count);
            if (out_interacted) *out_interacted = 1;
        }
    } else {
        UIWidget *btn = ui_button(app, ckey, "%s", def->palette_title);
        ui_apply_role(btn, UI_ROLE_QUIET);
        btn->width = ui_fill();
        btn->height = ui_px(22);
        btn->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
        UISignal bsig = ui_signal(app, btn);
        if (bsig.hovered && out_hovered) *out_hovered = 1;
        if (ui_clicked(app, btn)) {
            setting_run_action(st, api, def->id);
            if (out_interacted) *out_interacted = 1;
        }
    }
    ui_end(app);
}

#endif /* MANAGERC_SETTINGS_SCHEMA_H */
