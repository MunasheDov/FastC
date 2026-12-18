/*
 * FastC Dogfooding Applet: Zero-Latency Music Player
 *
 * Features:
 *  - Arbitrary-size music library (windowed O(visible_rows) rendering via MediaAPI)
 *  - Full UTF-8 CJK & Cyrillic filename display (FreeType multi-font fallback)
 *  - Sortable Name, Length, Creation/Modified Date columns + draggable column splits
 *  - Double-click plays song immediately and shifts split toward active source
 *  - Painting semantics into persistent playlist: Shift+Click/Drag or left '+' gutter drag
 *  - Persistent playlist & non-destructive song crops (exact-name first, content-hash fallback on rename)
 *  - Interactive scrubber with grayed-out cropped slices & draggable [ / ] trim handles + Clear Crop
 *  - Loop (Off/All/One) & true no-repeat Shuffle (without reordering playlist)
 *  - Dynamic window title, VSync animation while playing, and unified Ctrl+Z / Ctrl+Y undo/redo
 */

#include "fastc.h"
#include "oklab.h"
#include "app_state.h"

enum {
    DRAG_NONE       = 0,
    DRAG_PANE_SPLIT = 1,
    DRAG_COL_LEN    = 2,
    DRAG_COL_DATE   = 3,
    DRAG_PAINT_PL   = 4,
    DRAG_SCRUB      = 5,
    DRAG_CROP_START = 6,
    DRAG_CROP_END   = 7,
    DRAG_PL_REORDER = 8,
};

enum {
    ROOT_PAD     = 10,
    TOP_BAR_H    = 36,
    HDR_ROW_H    = 28,
    LIST_ROW_H   = 26,
    SCRUB_BAR_H  = 54,
    TRANS_BAR_H  = 40,
    GUTTER_W     = 24,
    DIVIDER_W    = 6,
};

/* Pure integer Howard Hinnant civil_from_days: formats Unix seconds as YYYY-MM-DD (zero libc). */
internal void mp_format_date(i64 unix_sec, char *out, usize cap) {
    if (!out || cap == 0) return;
    if (unix_sec <= 0) {
        cstr_fmt(out, cap, "--");
        return;
    }
    i64 z = unix_sec / 86400 + 719468;
    i64 era = (z >= 0 ? z : z - 146096) / 146097;
    u64 doe = (u64)(z - era * 146097);
    u64 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    i64 y = (i64)yoe + era * 400;
    u64 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    u64 mp = (5 * doy + 2) / 153;
    u64 d = doy - (153 * mp + 2) / 5 + 1;
    u64 m = mp < 10 ? mp + 3 : mp - 9;
    y += (m <= 2) ? 1 : 0;
    cstr_fmt(out, cap, "%04lld-%02llu-%02llu", y, m, d);
}

internal void mp_format_time(f64 sec, char *out, usize cap) {
    if (!out || cap == 0) return;
    if (sec < 0.0) sec = 0.0;
    u64 total = (u64)(sec + 0.5);
    u64 h = total / 3600u;
    u64 m = (total % 3600u) / 60u;
    u64 s = total % 60u;
    if (h > 0u) cstr_fmt(out, cap, "%llu:%02llu:%02llu", h, m, s);
    else cstr_fmt(out, cap, "%02llu:%02llu", m, s);
}

internal f32 mp_row_effective_dur(const MediaRow *r) {
    if (!r) return 0.0f;
    f32 dur = r->duration_sec;
    if (!r->has_crop) return dur;
    f32 end = (r->crop_end_sec > r->crop_start_sec + 0.05f) ? r->crop_end_sec : dur;
    return Max(0.0f, end - r->crop_start_sec);
}

internal void mp_record_media_undo(App *app, AppState *st) {
    undo_push(app, &st->media_undo_cursor, sizeof(st->media_undo_cursor));
    st->media_undo_cursor += 1;
    st->synced_undo_cursor = st->media_undo_cursor;
}

internal DrawColor mp_oklab(f32 L, f32 a, f32 b, u8 alpha) {
    return oklab_to_srgb((Oklab){ L, a, b }, alpha);
}

internal void mp_style_box(UIWidget *w, i32 width, i32 height, f32 pad, DrawColor bg) {
    w->width = width > 0 ? ui_px((f32)width) : ui_fill();
    w->height = height > 0 ? ui_px((f32)height) : ui_fill();
    w->padding = pad;
    w->gap = 0;
    w->flags |= UI_DRAW_BACKGROUND;
    w->background = bg;
}

/* ---- Custom-Drawn Interactive Scrubber with Grayed-Out Cropped Slices & Trim Handles ---- */
typedef struct {
    f32 duration;
    f32 position;
    f32 crop_start;
    f32 crop_end;
    i32 has_track;
    i32 drag_mode;
    i32 hover_part; /* 0=none, 1=bar, 2=start handle, 3=end handle */
} ScrubberDrawData;

internal void mp_draw_scrubber(App *app, DrawRect bounds, void *raw) {
    const ScrubberDrawData *d = (const ScrubberDrawData *)raw;
    if (!d || bounds.w <= 20 || bounds.h <= 12) return;
    const UITheme *th = ui_theme();

    f32 pad_x = 10.0f;
    f32 bar_x = (f32)bounds.x + pad_x;
    f32 bar_w = Max(16.0f, (f32)bounds.w - pad_x * 2.0f);
    f32 bar_h = 10.0f;
    f32 bar_y = (f32)bounds.y + ((f32)bounds.h - bar_h) * 0.5f;

    /* Base track rail */
    AppRect *rail = app_rect(app, bar_x, bar_y, bar_w, bar_h, th->sunken_bg);
    rail->radii[0] = rail->radii[1] = rail->radii[2] = rail->radii[3] = 4.0f;

    if (!d->has_track || d->duration <= 0.01f) {
        AppRect *border = app_rect(app, bar_x, bar_y, bar_w, bar_h, th->border);
        border->border = 1.0f;
        border->radii[0] = border->radii[1] = border->radii[2] = border->radii[3] = 4.0f;
        return;
    }

    f32 dur = d->duration;
    f32 cs = Clamp(0.0f, d->crop_start, dur);
    f32 ce = (d->crop_end > cs + 0.05f && d->crop_end < dur - 0.02f) ? d->crop_end : dur;
    f32 pos = Clamp(cs, d->position, ce);

    f32 x_cs = bar_x + (cs / dur) * bar_w;
    f32 x_ce = bar_x + (ce / dur) * bar_w;
    f32 x_pos = bar_x + (pos / dur) * bar_w;

    /* Active uncropped track region */
    if (x_ce > x_cs + 1.0f) {
        AppRect *act = app_rect(app, x_cs, bar_y, x_ce - x_cs, bar_h, draw_color(52, 60, 74, 255));
        act->radii[0] = act->radii[1] = act->radii[2] = act->radii[3] = 3.0f;
    }

    /* Played progress fill inside active region */
    if (x_pos > x_cs + 0.5f) {
        DrawColor fill_col = mp_oklab(0.68f, -0.05f, -0.10f, 255);
        AppRect *prog = app_rect(app, x_cs, bar_y, x_pos - x_cs, bar_h, fill_col);
        prog->radii[0] = prog->radii[1] = prog->radii[2] = prog->radii[3] = 3.0f;
    }

    /* Grayed-out cropped slices (head & tail) with subtle diagonal/tick bars */
    DrawColor cut_bg = draw_color(28, 30, 34, 230);
    DrawColor cut_tick = draw_color(74, 78, 86, 140);
    if (x_cs > bar_x + 1.0f) {
        app_rect(app, bar_x, bar_y, x_cs - bar_x, bar_h, cut_bg);
        for (f32 tx = bar_x + 4.0f; tx < x_cs - 2.0f; tx += 7.0f) {
            app_rect(app, tx, bar_y + 2.0f, 2.0f, bar_h - 4.0f, cut_tick);
        }
    }
    if (x_ce < bar_x + bar_w - 1.0f) {
        f32 right_end = bar_x + bar_w;
        app_rect(app, x_ce, bar_y, right_end - x_ce, bar_h, cut_bg);
        for (f32 tx = x_ce + 4.0f; tx < right_end - 2.0f; tx += 7.0f) {
            app_rect(app, tx, bar_y + 2.0f, 2.0f, bar_h - 4.0f, cut_tick);
        }
    }

    /* Rail border */
    AppRect *border = app_rect(app, bar_x, bar_y, bar_w, bar_h, th->border);
    border->border = 1.0f;
    border->radii[0] = border->radii[1] = border->radii[2] = border->radii[3] = 4.0f;

    /* Draggable Start ([) and End (]) trim handles */
    int hot_start = (d->drag_mode == DRAG_CROP_START || d->hover_part == 2);
    int hot_end   = (d->drag_mode == DRAG_CROP_END   || d->hover_part == 3);
    DrawColor h_idle = draw_color(178, 188, 206, 220);
    DrawColor h_hot  = mp_oklab(0.84f, -0.02f, 0.12f, 255);
    DrawColor cs_col = (cs > 0.01f || hot_start) ? h_hot : h_idle;
    DrawColor ce_col = (ce < dur - 0.02f || hot_end) ? h_hot : h_idle;

    /* Start handle '[' */
    app_rect(app, x_cs - 2.0f, bar_y - 5.0f, 4.0f, bar_h + 10.0f, cs_col);
    app_rect(app, x_cs - 2.0f, bar_y - 5.0f, 7.0f, 2.0f, cs_col);
    app_rect(app, x_cs - 2.0f, bar_y + bar_h + 3.0f, 7.0f, 2.0f, cs_col);

    /* End handle ']' */
    app_rect(app, x_ce - 2.0f, bar_y - 5.0f, 4.0f, bar_h + 10.0f, ce_col);
    app_rect(app, x_ce - 5.0f, bar_y - 5.0f, 7.0f, 2.0f, ce_col);
    app_rect(app, x_ce - 5.0f, bar_y + bar_h + 3.0f, 7.0f, 2.0f, ce_col);

    /* Playhead thumb */
    DrawColor thumb_col = (d->drag_mode == DRAG_SCRUB || d->hover_part == 1)
        ? draw_color(250, 252, 255, 255)
        : draw_color(224, 234, 248, 255);
    AppRect *thumb = app_rect(app, x_pos - 4.0f, bar_y - 3.0f, 8.0f, bar_h + 6.0f, thumb_col);
    thumb->radii[0] = thumb->radii[1] = thumb->radii[2] = thumb->radii[3] = 3.0f;
}

/* Custom vertical splitter line */
internal void mp_draw_splitter(App *app, DrawRect bounds, void *raw) {
    i32 hot = raw ? *(const i32 *)raw : 0;
    const UITheme *th = ui_theme();
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, th->canvas_bg);
    f32 cx = (f32)bounds.x + (f32)bounds.w * 0.5f;
    DrawColor line = hot ? th->focus_border : th->border;
    app_rect(app, cx - (hot ? 1.0f : 0.5f), (f32)bounds.y, hot ? 2.0f : 1.0f, (f32)bounds.h, line);
}

void setup(App *app, AppState *st) {
    app->window.title = "Music Player";
    app->window.size = (Vec2){ 1200.0f, 760.0f };
    app->text.size = 14.0f;

    st->initialized = 1;
    st->split_ratio = 0.62f;
    st->col_len_w = 74.0f;
    st->col_date_w = 104.0f;
    st->sort_col = MEDIA_SORT_CREATED;
    st->sort_desc = 1;
    st->date_mode = 0;
    st->lib_selected = -1;
    st->pl_selected = -1;
    st->paint_last_row = -1;
    st->pl_drag_from = -1;
    st->volume = 0.85f;
    st->muted = 0;
    st->loop_mode = MEDIA_LOOP_OFF;
    st->shuffle = 0;
    s8_copy_z(s8_lit("Music Player"), st->title_buf, sizeof(st->title_buf));

    if (app->host && app->host->media && app->host->media->set_app_name) {
        app->host->media->set_app_name("musicplayer");
    }
}

void draw(App *app, AppState *st) {
    const UITheme *th = ui_theme();
    const MediaAPI *m = (app->host && app->host->media) ? app->host->media : NULL;
    const MediaView *v = m ? m->view : NULL;

    if (!st->initialized) setup(app, st);
    if (st->split_ratio < 0.20f || st->split_ratio > 0.85f) st->split_ratio = 0.62f;
    if (st->col_len_w < 52.0f || st->col_len_w > 180.0f) st->col_len_w = 74.0f;
    if (st->col_date_w < 78.0f || st->col_date_w > 220.0f) st->col_date_w = 104.0f;

    if (!m || !v) {
        UIWidget *root = ui_column(app, "mp_offline");
        mp_style_box(root, 0, 0, 20.0f, th->canvas_bg);
        ui_begin(app, root);
        UIWidget *lbl = ui_label(app, "mp_no_media", "Media service unavailable in this runtime.");
        lbl->color = th->text_muted;
        ui_end(app);
        return;
    }

    /* Ensure app-scoped persistent state is initialized after reload/preview startup. */
    if (!v->music_dir[0] && !v->scan_busy && m->set_app_name) {
        m->set_app_name("musicplayer");
    }
    if (!st->editing_dir && v->music_dir[0] && !cstr_eq(st->dir_buf, v->music_dir)) {
        s8_copy_z(s8_from_cstr(v->music_dir), st->dir_buf, sizeof(st->dir_buf));
    }

    /* Unified Ctrl+Z / Ctrl+Y sync: if FastC Undo/Redo moved st->media_undo_cursor, restore Host snapshot! */
    if (st->media_undo_cursor != st->synced_undo_cursor) {
        st->synced_undo_cursor = st->media_undo_cursor;
        if (m->sync_undo_cursor) m->sync_undo_cursor(st->media_undo_cursor);
    }

    /* Keep local sort/loop/shuffle/vol mirrored from persisted Host state after initial load. */
    if (st->last_scan_rev == 0 && v->scan_revision > 0) {
        st->last_scan_rev = (i32)v->scan_revision;
        st->sort_col = (i32)v->sort_col;
        st->sort_desc = v->sort_desc ? 1 : 0;
        st->date_mode = (v->sort_col == MEDIA_SORT_MODIFIED) ? 1 : 0;
        st->loop_mode = (i32)v->loop_mode;
        st->shuffle = v->shuffle ? 1 : 0;
        st->volume = v->volume;
        st->muted = v->muted ? 1 : 0;
        st->media_undo_cursor = v->undo_cursor;
        st->synced_undo_cursor = v->undo_cursor;
    } else if ((i32)v->sort_col != st->sort_col || (v->sort_desc ? 1 : 0) != st->sort_desc) {
        /* If Undo/Redo changed AppState.sort_col/sort_desc, re-sync Host sorting immediately. */
        if (m->set_sort) m->set_sort((u32)st->sort_col, st->sort_desc);
    }

    /* Dynamic Window Title: show app name + currently playing song. */
    if (v->has_track && v->track_name[0]) {
        cstr_fmt(st->title_buf, sizeof(st->title_buf), "Music Player \xe2\x80\x94 %s%s",
                 v->paused ? "[Paused] " : "", v->track_name);
    } else {
        s8_copy_z(s8_lit("Music Player"), st->title_buf, sizeof(st->title_buf));
    }
    app->window.title = st->title_buf;

    /* Global hotkeys (blocked when any textbox has keyboard focus). */
    b32 typing = ui_has_focus(app) || (st->editing_dir != 0);
    if (!typing && !key_is_held(&app->input, KEY_CTRL)) {
        if (key_went_down(&app->input, KEY_SPACE)) {
            if (v->has_track) {
                if (m->set_paused) m->set_paused(v->playing ? 1 : 0);
            } else if (v->playlist_count > 0 && m->play_playlist_row) {
                m->play_playlist_row(0);
            } else if (v->filtered_tracks > 0 && m->play_library_row) {
                m->play_library_row(0);
            }
        } else if (key_went_down(&app->input, KEY_LEFT) && v->has_track && m->seek) {
            m->seek(v->position_sec - 5.0f);
        } else if (key_went_down(&app->input, KEY_RIGHT) && v->has_track && m->seek) {
            m->seek(v->position_sec + 5.0f);
        } else if (key_went_down(&app->input, KEY_HOME) && m->to_start) {
            m->to_start();
        } else if (key_went_down(&app->input, KEY_END) && m->to_end) {
            m->to_end();
        } else if (key_went_down(&app->input, 'i') && v->has_track && m->set_crop) {
            mp_record_media_undo(app, st);
            m->set_crop(v->position_sec, v->crop_end_sec, 1);
            undo_commit(app);
        } else if (key_went_down(&app->input, 'o') && v->has_track && m->set_crop) {
            mp_record_media_undo(app, st);
            m->set_crop(v->crop_start_sec, v->position_sec, 1);
            undo_commit(app);
        } else if (key_went_down(&app->input, 'm') && m->set_volume) {
            undo_push(app, &st->muted, sizeof(st->muted));
            st->muted = !st->muted;
            m->set_volume(st->volume, st->muted);
            undo_commit(app);
        } else if (key_went_down(&app->input, 'l') && m->set_loop) {
            undo_push(app, &st->loop_mode, sizeof(st->loop_mode));
            st->loop_mode = (st->loop_mode + 1) % 3;
            m->set_loop((u32)st->loop_mode);
            undo_commit(app);
        } else if (key_went_down(&app->input, 's') && m->set_shuffle) {
            undo_push(app, &st->shuffle, sizeof(st->shuffle));
            st->shuffle = !st->shuffle;
            m->set_shuffle(st->shuffle);
            undo_commit(app);
        } else if (key_went_down(&app->input, KEY_DELETE) && st->pl_selected >= 0 &&
                   (u32)st->pl_selected < v->playlist_count && m->playlist_remove_row) {
            mp_record_media_undo(app, st);
            m->playlist_remove_row((u32)st->pl_selected);
            undo_commit(app);
            if (st->pl_selected > 0 && (u32)st->pl_selected >= v->playlist_count - 1u) st->pl_selected--;
        }
    }

    i32 view_x = ROOT_PAD;
    i32 view_y = ROOT_PAD;
    i32 win_w = Max(460, app->input.screen_w - ROOT_PAD * 2);
    i32 win_h = Max(340, app->input.screen_h - ROOT_PAD * 2);
    f32 mx = app->input.mouse_x;
    f32 my = app->input.mouse_y;
    b32 ldown = mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT);
    b32 lheld = mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT);
    b32 shift_held = (app->input.modifiers & MODIFIER_SHIFT) != 0 || key_is_held(&app->input, KEY_SHIFT);

    /* Release active drags cleanly & commit undo groups. */
    if (!lheld && st->drag_mode != DRAG_NONE) {
        if (st->drag_mode == DRAG_PAINT_PL || st->drag_mode == DRAG_PL_REORDER) {
            if (m->undo_end_group) m->undo_end_group();
            if (st->paint_dirty) undo_commit(app);
            st->paint_dirty = 0;
        } else if (st->drag_mode == DRAG_CROP_START || st->drag_mode == DRAG_CROP_END) {
            mp_record_media_undo(app, st);
            if (m->set_crop) m->set_crop(st->crop_preview_start, st->crop_preview_end, 1);
            undo_commit(app);
        } else if (st->drag_mode == DRAG_PANE_SPLIT || st->drag_mode == DRAG_COL_LEN || st->drag_mode == DRAG_COL_DATE) {
            undo_commit(app);
        }
        st->drag_mode = DRAG_NONE;
        st->paint_last_row = -1;
        st->pl_drag_from = -1;
    }

    /* ================= Root Vertical Layout ================= */
    UIWidget *root = ui_column(app, "mp_root");
    mp_style_box(root, 0, 0, 0.0f, th->canvas_bg);
    root->gap = 0;
    ui_begin(app, root);

    /* ---- 1. Top Bar: Music Directory + Rescan + Search Filter ---- */
    UIWidget *topbar = ui_row(app, "mp_top");
    mp_style_box(topbar, 0, TOP_BAR_H, 6.0f, th->chrome_bg);
    topbar->gap = 6;
    topbar->border = th->border;
    ui_begin(app, topbar);

    UIWidget *dir_lbl = ui_label(app, "mp_dir_lbl", "Folder:");
    dir_lbl->height = ui_px(24);
    dir_lbl->color = th->text_muted;

    UIWidget *dir_box = ui_textbox(app, "mp_dir_box", st->dir_buf, (i32)sizeof(st->dir_buf));
    dir_box->width = ui_fill();
    dir_box->height = ui_px(24);
    dir_box->background = th->sunken_bg;
    dir_box->border = th->border;
    UISignal dir_sig = ui_signal(app, dir_box);
    if (dir_sig.clicked || ui_is_focused(app, dir_box)) st->editing_dir = 1;
    else if (st->editing_dir && !ui_is_focused(app, dir_box)) st->editing_dir = 0;
    if (st->editing_dir && key_went_down(&app->input, KEY_ENTER)) {
        st->editing_dir = 0;
        if (m->set_dir && st->dir_buf[0]) m->set_dir(st->dir_buf);
        ui_focus(app, NULL);
    } else if (st->editing_dir && key_went_down(&app->input, KEY_ESCAPE)) {
        st->editing_dir = 0;
        s8_copy_z(s8_from_cstr(v->music_dir), st->dir_buf, sizeof(st->dir_buf));
        ui_focus(app, NULL);
    }

    UIWidget *go_btn = ui_button(app, "mp_dir_go", "Load");
    ui_apply_role(go_btn, UI_ROLE_SECONDARY);
    go_btn->width = ui_px(48);
    go_btn->height = ui_px(24);
    go_btn->tooltip = "Load music from this directory";
    if (ui_clicked(app, go_btn)) {
        st->editing_dir = 0;
        if (m->set_dir && st->dir_buf[0]) m->set_dir(st->dir_buf);
    }

    UIWidget *rescan_btn = ui_button(app, "mp_rescan", v->scan_busy ? "Scanning" : "Rescan");
    ui_apply_role(rescan_btn, UI_ROLE_QUIET);
    rescan_btn->width = ui_px(68);
    rescan_btn->height = ui_px(24);
    rescan_btn->tooltip = "Rescan music directory for added/renamed files";
    if (ui_clicked(app, rescan_btn) && m->rescan) m->rescan();

    UIWidget *flt_box = ui_textbox(app, "mp_filter", st->filter_buf, (i32)sizeof(st->filter_buf));
    flt_box->width = ui_px(Clamp(120, win_w / 5, 220));
    flt_box->height = ui_px(24);
    flt_box->background = th->sunken_bg;
    flt_box->border = th->border;
    flt_box->tooltip = "Filter songs by filename (UTF-8 / CJK / Cyrillic)";
    if (!cstr_eq(st->filter_buf, st->last_filter_sent)) {
        s8_copy_z(s8_from_cstr(st->filter_buf), st->last_filter_sent, sizeof(st->last_filter_sent));
        if (m->set_filter) m->set_filter(st->filter_buf);
    }
    if (st->filter_buf[0]) {
        UIWidget *clr_f = ui_button(app, "mp_flt_clr", "\xc3\x97");
        ui_apply_role(clr_f, UI_ROLE_QUIET);
        clr_f->width = ui_px(24);
        clr_f->height = ui_px(24);
        if (ui_clicked(app, clr_f)) {
            st->filter_buf[0] = '\0';
            st->last_filter_sent[0] = '\0';
            if (m->set_filter) m->set_filter("");
        }
    }
    ui_end(app);

    /* ---- 2. Main Split Area: [Music Directory] | [Persistent Playlist] ---- */
    i32 main_y = view_y + TOP_BAR_H;
    i32 main_h = Max(120, win_h - TOP_BAR_H - SCRUB_BAR_H - TRANS_BAR_H);
    i32 usable_w = Max(200, win_w - DIVIDER_W);

    if (st->drag_mode == DRAG_PANE_SPLIT && lheld) {
        st->split_ratio = Clamp(0.25f, (mx - (f32)view_x) / (f32)win_w, 0.80f);
    }

    i32 lib_w = Clamp(220, (i32)((f32)usable_w * st->split_ratio), Max(220, usable_w - 200));
    i32 pl_w = Max(180, usable_w - lib_w);
    i32 div_x = view_x + lib_w;
    i32 pl_x = view_x + lib_w + DIVIDER_W;

    i32 div_hot = (my >= (f32)main_y && my < (f32)(main_y + main_h) &&
                   mx >= (f32)(div_x - 2) && mx <= (f32)(div_x + DIVIDER_W + 2));
    if (div_hot && ldown) {
        undo_push(app, &st->split_ratio, sizeof(st->split_ratio));
        st->drag_mode = DRAG_PANE_SPLIT;
    }

    UIWidget *split_row = ui_row(app, "mp_split");
    mp_style_box(split_row, 0, main_h, 0.0f, th->canvas_bg);
    split_row->gap = 0;
    ui_begin(app, split_row);

    /* === Left Pane: Music Directory === */
    b32 src_is_lib = (v->play_source == MEDIA_SOURCE_LIBRARY && v->has_track);
    b32 src_is_pl  = (v->play_source == MEDIA_SOURCE_PLAYLIST && v->has_track);

    UIWidget *lib_pane = ui_column(app, "mp_lib_pane");
    mp_style_box(lib_pane, lib_w, main_h, 0.0f, th->panel_bg);
    lib_pane->gap = 0;
    ui_begin(app, lib_pane);

    /* Source banner bar (3px accent when active + crisp title strip) */
    UIWidget *lib_banner = ui_row(app, "mp_lib_banner");
    mp_style_box(lib_banner, lib_w, 26, 4.0f,
                 src_is_lib ? mp_oklab(0.27f, -0.02f, -0.04f, 255) : th->chrome_bg);
    lib_banner->gap = 6;
    lib_banner->border = src_is_lib ? th->focus_border : th->border;
    ui_begin(app, lib_banner);
    char lib_dur_s[32];
    mp_format_time(v->library_total_sec, lib_dur_s, sizeof(lib_dur_s));
    char lib_hdr_buf[96];
    if (v->filter_query[0]) {
        cstr_fmt(lib_hdr_buf, sizeof(lib_hdr_buf), "Music (%u / %u \xc2\xb7 %s)",
                 v->filtered_tracks, v->total_tracks, lib_dur_s);
    } else {
        cstr_fmt(lib_hdr_buf, sizeof(lib_hdr_buf), "Music (%u \xc2\xb7 %s)",
                 v->total_tracks, lib_dur_s);
    }
    UIWidget *lib_title = ui_label(app, "mp_lib_t", "%s", lib_hdr_buf);
    lib_title->width = ui_fill();
    lib_title->height = ui_px(18);
    lib_title->flags |= UI_BOLD | UI_ELLIPSIS;
    lib_title->color = src_is_lib ? draw_color(170, 226, 255, 255) : th->text;
    if (src_is_lib) {
        UIWidget *badge = ui_label(app, "mp_lib_badge", "PLAYING SINGLE");
        badge->height = ui_px(18);
        badge->flags |= UI_BOLD;
        badge->color = draw_color(134, 224, 192, 255);
    }
    ui_end(app);

    /* Column Header Row with Sort + User-Adjustable Column Splits */
    i32 date_w = Clamp(78, (i32)st->col_date_w, Min(200, Max(78, lib_w - 160)));
    i32 len_w  = Clamp(52, (i32)st->col_len_w, Min(140, Max(52, lib_w - date_w - 100)));
    i32 name_w = Max(60, lib_w - GUTTER_W - len_w - date_w - 4);
    i32 col_hdr_y = main_y + 26;

    /* Column divider drag handling */
    f32 x_div_len  = (f32)(view_x + GUTTER_W + name_w);
    f32 x_div_date = (f32)(view_x + GUTTER_W + name_w + len_w + 2);
    if (my >= (f32)col_hdr_y && my < (f32)(col_hdr_y + HDR_ROW_H) && ldown) {
        if (mx >= x_div_len - 4.0f && mx <= x_div_len + 4.0f) {
            undo_push(app, &st->col_len_w, sizeof(st->col_len_w));
            st->drag_mode = DRAG_COL_LEN;
            st->drag_anchor_x = mx;
            st->drag_start_val = st->col_len_w;
        } else if (mx >= x_div_date - 4.0f && mx <= x_div_date + 4.0f) {
            undo_push(app, &st->col_date_w, sizeof(st->col_date_w));
            st->drag_mode = DRAG_COL_DATE;
            st->drag_anchor_x = mx;
            st->drag_start_val = st->col_date_w;
        }
    }
    if (st->drag_mode == DRAG_COL_LEN && lheld) {
        st->col_len_w = Clamp(52.0f, st->drag_start_val - (mx - st->drag_anchor_x), 180.0f);
    } else if (st->drag_mode == DRAG_COL_DATE && lheld) {
        st->col_date_w = Clamp(78.0f, st->drag_start_val - (mx - st->drag_anchor_x), 220.0f);
    }

    UIWidget *col_hdr = ui_row(app, "mp_col_hdr");
    mp_style_box(col_hdr, lib_w, HDR_ROW_H, 2.0f, th->chrome_bg);
    col_hdr->gap = 0;
    col_hdr->border = th->border;
    ui_begin(app, col_hdr);

    UIWidget *g_hdr = ui_label(app, "mp_g_hdr", "+");
    g_hdr->width = ui_px((f32)GUTTER_W);
    g_hdr->height = ui_px(24);
    g_hdr->flags |= UI_ALIGN_CENTER;
    g_hdr->color = th->text_dim;
    g_hdr->tooltip = "Click or drag down this '+' column (or Shift+Drag anywhere) to paint songs into playlist";

    const char *arrow = st->sort_desc ? " \xe2\x96\xbe" : " \xe2\x96\xb4";
    UIWidget *h_name = ui_button(app, "mp_sort_name", "Name%s",
                                 st->sort_col == MEDIA_SORT_NAME ? arrow : "");
    ui_apply_role(h_name, UI_ROLE_QUIET);
    h_name->width = ui_px((f32)name_w);
    h_name->height = ui_px(24);
    h_name->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
    if (st->sort_col == MEDIA_SORT_NAME) h_name->flags |= UI_BOLD;
    if (ui_clicked(app, h_name) && st->drag_mode == DRAG_NONE) {
        undo_push(app, &st->sort_col, sizeof(st->sort_col));
        undo_push(app, &st->sort_desc, sizeof(st->sort_desc));
        if (st->sort_col == MEDIA_SORT_NAME) st->sort_desc = !st->sort_desc;
        else {
            st->sort_col = MEDIA_SORT_NAME;
            st->sort_desc = 0;
        }
        undo_commit(app);
        if (m->set_sort) m->set_sort((u32)st->sort_col, st->sort_desc);
    }

    UIWidget *h_len = ui_button(app, "mp_sort_len", "Length%s",
                                st->sort_col == MEDIA_SORT_LENGTH ? arrow : "");
    ui_apply_role(h_len, UI_ROLE_QUIET);
    h_len->width = ui_px((f32)len_w);
    h_len->height = ui_px(24);
    h_len->flags |= UI_ELLIPSIS;
    h_len->tooltip = "Sort by length (drag left edge to resize column)";
    if (st->sort_col == MEDIA_SORT_LENGTH) h_len->flags |= UI_BOLD;
    if (ui_clicked(app, h_len) && st->drag_mode == DRAG_NONE) {
        undo_push(app, &st->sort_col, sizeof(st->sort_col));
        undo_push(app, &st->sort_desc, sizeof(st->sort_desc));
        if (st->sort_col == MEDIA_SORT_LENGTH) st->sort_desc = !st->sort_desc;
        else {
            st->sort_col = MEDIA_SORT_LENGTH;
            st->sort_desc = 1;
        }
        undo_commit(app);
        if (m->set_sort) m->set_sort((u32)st->sort_col, st->sort_desc);
    }

    u32 date_sort_id = st->date_mode ? MEDIA_SORT_MODIFIED : MEDIA_SORT_CREATED;
    UIWidget *h_date = ui_button(app, "mp_sort_date", "%s%s",
                                 st->date_mode ? "Modified" : "Added",
                                 (u32)st->sort_col == date_sort_id ? arrow : "");
    ui_apply_role(h_date, UI_ROLE_QUIET);
    h_date->width = ui_px((f32)date_w);
    h_date->height = ui_px(24);
    h_date->flags |= UI_ELLIPSIS;
    h_date->tooltip = "Left-click: sort by date | Right-click: toggle Creation vs Modified date | Drag left edge to resize";
    if ((u32)st->sort_col == date_sort_id) h_date->flags |= UI_BOLD;
    UISignal date_sig = ui_signal(app, h_date);
    if (date_sig.right_clicked) {
        undo_push(app, &st->date_mode, sizeof(st->date_mode));
        undo_push(app, &st->sort_col, sizeof(st->sort_col));
        st->date_mode = !st->date_mode;
        st->sort_col = st->date_mode ? MEDIA_SORT_MODIFIED : MEDIA_SORT_CREATED;
        undo_commit(app);
        if (m->set_sort) m->set_sort((u32)st->sort_col, st->sort_desc);
    } else if (date_sig.clicked && st->drag_mode == DRAG_NONE) {
        undo_push(app, &st->sort_col, sizeof(st->sort_col));
        undo_push(app, &st->sort_desc, sizeof(st->sort_desc));
        if ((u32)st->sort_col == date_sort_id) st->sort_desc = !st->sort_desc;
        else {
            st->sort_col = (i32)date_sort_id;
            st->sort_desc = 1;
        }
        undo_commit(app);
        if (m->set_sort) m->set_sort((u32)st->sort_col, st->sort_desc);
    }
    ui_end(app);

    /* Virtualized Library Rows (O(visible rows) regardless of total_tracks!) */
    i32 lib_list_y = col_hdr_y + HDR_ROW_H;
    i32 lib_list_h = Max(LIST_ROW_H, main_h - 26 - HDR_ROW_H);
    i32 lib_vis = Clamp(1, lib_list_h / LIST_ROW_H, MEDIA_WINDOW_ROWS);
    i32 lib_max_scroll = Max(0, (i32)v->filtered_tracks - lib_vis);
    b32 in_lib = (mx >= (f32)view_x && mx < (f32)(view_x + lib_w) &&
                  my >= (f32)lib_list_y && my < (f32)(lib_list_y + lib_list_h));
    if (in_lib && app->input.wheel_y != 0.0f) {
        st->lib_scroll -= (i32)(app->input.wheel_y * 3.0f);
    }
    st->lib_scroll = Clamp(0, st->lib_scroll, lib_max_scroll);
    if ((u32)st->lib_scroll != v->lib_offset && m->set_lib_window) {
        m->set_lib_window((u32)st->lib_scroll);
    }

    UIWidget *lib_list = ui_column(app, "mp_lib_list");
    mp_style_box(lib_list, lib_w, lib_list_h, 0.0f, th->panel_bg);
    lib_list->gap = 0;
    ui_begin(app, lib_list);

    if (v->error_text[0] && v->total_tracks == 0) {
        UIWidget *err = ui_label(app, "mp_lib_err", "  %s", v->error_text);
        err->width = ui_fill();
        err->height = ui_px(28);
        err->flags |= UI_ELLIPSIS;
        err->color = draw_color(255, 154, 146, 255);
    } else if (v->filtered_tracks == 0) {
        UIWidget *emp = ui_label(app, "mp_lib_empty",
            v->scan_busy ? "  Scanning music directory..."
                         : "  No audio files found (MP3, FLAC, WAV, OGG, PCM). Enter a folder above.");
        emp->width = ui_fill();
        emp->height = ui_px(28);
        emp->flags |= UI_ELLIPSIS;
        emp->color = th->text_muted;
    } else {
        i32 rows_to_draw = Min(lib_vis, (i32)v->lib_count);
        for (i32 r = 0; r < rows_to_draw; ++r) {
            const MediaRow *row = &v->lib_rows[r];
            u32 abs_idx = v->lib_offset + (u32)r;
            b32 is_sel = (st->lib_selected == (i32)abs_idx);

            char rk[32];
            cstr_fmt(rk, sizeof(rk), "lr_%d", r);
            UIWidget *rw = ui_row(app, rk);
            DrawColor rbg = row->is_playing ? mp_oklab(0.30f, -0.03f, -0.04f, 255)
                          : is_sel          ? draw_color(44, 56, 74, 255)
                          : (r & 1)         ? draw_color(31, 34, 40, 255)
                                            : th->panel_bg;
            mp_style_box(rw, lib_w, LIST_ROW_H, 0.0f, rbg);
            rw->gap = 0;
            ui_begin(app, rw);

            /* Dedicated '+' paint gutter: click or drag paints straight into playlist! */
            char gk[32];
            cstr_fmt(gk, sizeof(gk), "lg_%d", r);
            UIWidget *gut = ui_button(app, gk, row->in_playlist ? "\xe2\x9c\x93" : "+");
            ui_apply_role(gut, UI_ROLE_QUIET);
            gut->width = ui_px((f32)GUTTER_W);
            gut->height = ui_px((f32)LIST_ROW_H);
            gut->color = row->in_playlist ? draw_color(134, 220, 184, 255) : th->text_dim;
            gut->tooltip = "Click or drag down to paint songs into playlist";
            UISignal gsig = ui_signal(app, gut);
            if (gsig.pressed) {
                st->drag_mode = DRAG_PAINT_PL;
                st->paint_last_row = (i32)abs_idx;
                st->paint_dirty = 0;
                if (m->undo_begin_group) m->undo_begin_group();
                if (!row->in_playlist) {
                    mp_record_media_undo(app, st);
                    st->paint_dirty = 1;
                    if (m->playlist_add_lib_row) m->playlist_add_lib_row(abs_idx);
                }
            }

            /* Main clickable row button (Name) */
            char nk[32];
            cstr_fmt(nk, sizeof(nk), "ln_%d", r);
            UIWidget *nb = ui_button(app, nk, "%s%s", row->has_crop ? "[trim] " : "", row->name);
            ui_apply_role(nb, UI_ROLE_QUIET);
            nb->width = ui_px((f32)name_w);
            nb->height = ui_px((f32)LIST_ROW_H);
            nb->pad_x = 6.0f;
            nb->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            if (row->is_playing) nb->flags |= UI_BOLD;
            nb->color = row->is_playing ? draw_color(156, 232, 200, 255) : th->text;
            UISignal nsig = ui_signal(app, nb);

            if (nsig.double_clicked) {
                st->lib_selected = (i32)abs_idx;
                if (m->play_library_row) m->play_library_row(abs_idx);
                /* Shift split toward Library when playing a single track from Library. */
                if (st->split_ratio < 0.62f) {
                    undo_push(app, &st->split_ratio, sizeof(st->split_ratio));
                    st->split_ratio = 0.66f;
                    undo_commit(app);
                }
            } else if (nsig.pressed) {
                st->lib_selected = (i32)abs_idx;
                if (shift_held) {
                    st->drag_mode = DRAG_PAINT_PL;
                    st->paint_last_row = (i32)abs_idx;
                    st->paint_dirty = 0;
                    if (m->undo_begin_group) m->undo_begin_group();
                    if (!row->in_playlist) {
                        mp_record_media_undo(app, st);
                        st->paint_dirty = 1;
                        if (m->playlist_add_lib_row) m->playlist_add_lib_row(abs_idx);
                    }
                }
            }

            /* Continuous paint-drag over library rows */
            if (st->drag_mode == DRAG_PAINT_PL && lheld && (nsig.hovered || gsig.hovered)) {
                if (st->paint_last_row != (i32)abs_idx) {
                    i32 step = (abs_idx > (u32)st->paint_last_row) ? 1 : -1;
                    i32 cur = st->paint_last_row;
                    i32 guard = 0;
                    while (cur != (i32)abs_idx && guard++ < 64) {
                        cur += step;
                        if (cur >= 0 && (u32)cur < v->filtered_tracks && m->playlist_add_lib_row) {
                            b32 already_in = 0;
                            if ((u32)cur >= v->lib_offset && (u32)cur < v->lib_offset + v->lib_count) {
                                already_in = v->lib_rows[(u32)cur - v->lib_offset].in_playlist ? 1 : 0;
                            }
                            if (!already_in) {
                                if (!st->paint_dirty) {
                                    mp_record_media_undo(app, st);
                                    st->paint_dirty = 1;
                                }
                                m->playlist_add_lib_row((u32)cur);
                            }
                        }
                    }
                    st->paint_last_row = (i32)abs_idx;
                }
            }

            /* Length column */
            char lbuf[24];
            mp_format_time((f64)mp_row_effective_dur(row), lbuf, sizeof(lbuf));
            char lk[32];
            cstr_fmt(lk, sizeof(lk), "ll_%d", r);
            UIWidget *ll = ui_label(app, lk, "%s", lbuf);
            ll->width = ui_px((f32)len_w);
            ll->height = ui_px((f32)LIST_ROW_H);
            ll->flags |= UI_MONO | UI_ALIGN_CENTER | UI_ELLIPSIS;
            ll->color = row->has_crop ? draw_color(240, 206, 134, 255) : th->text_muted;

            /* Date column (Created or Modified) */
            char dbuf[24];
            mp_format_date(st->date_mode ? row->modified_sec : row->created_sec, dbuf, sizeof(dbuf));
            char dk[32];
            cstr_fmt(dk, sizeof(dk), "ld_%d", r);
            UIWidget *dl = ui_label(app, dk, "%s", dbuf);
            dl->width = ui_px((f32)date_w);
            dl->height = ui_px((f32)LIST_ROW_H);
            dl->flags |= UI_MONO | UI_ALIGN_CENTER | UI_ELLIPSIS;
            dl->color = th->text_dim;

            ui_end(app);
        }
    }
    ui_end(app);
    ui_end(app);

    /* === Center Vertical Split Divider === */
    UIWidget *div_w = ui_column(app, "mp_div");
    mp_style_box(div_w, DIVIDER_W, main_h, 0.0f, th->canvas_bg);
    i32 div_state = (div_hot || st->drag_mode == DRAG_PANE_SPLIT) ? 1 : 0;
    ui_custom_draw(app, div_w, mp_draw_splitter, &div_state, sizeof(div_state));

    /* === Right Pane: Persistent Playlist === */
    UIWidget *pl_pane = ui_column(app, "mp_pl_pane");
    mp_style_box(pl_pane, pl_w, main_h, 0.0f, th->panel_bg);
    pl_pane->gap = 0;
    ui_begin(app, pl_pane);

    UIWidget *pl_hdr = ui_row(app, "mp_pl_hdr");
    mp_style_box(pl_hdr, pl_w, 26 + HDR_ROW_H, 6.0f,
                 src_is_pl ? mp_oklab(0.27f, -0.02f, -0.04f, 255) : th->chrome_bg);
    pl_hdr->gap = 6;
    pl_hdr->border = src_is_pl ? th->focus_border : th->border;
    ui_begin(app, pl_hdr);

    UIWidget *pl_meta = ui_column(app, "mp_pl_meta");
    pl_meta->width = ui_fill();
    pl_meta->height = ui_px(42);
    pl_meta->gap = 0;
    ui_begin(app, pl_meta);

    char pl_dur_s[32];
    mp_format_time(v->playlist_total_sec, pl_dur_s, sizeof(pl_dur_s));
    UIWidget *pl_title = ui_label(app, "mp_pl_t", "Playlist (%u · %s)", v->playlist_count, pl_dur_s);
    pl_title->width = ui_fill();
    pl_title->height = ui_px(21);
    pl_title->flags |= UI_BOLD | UI_ELLIPSIS;
    pl_title->color = src_is_pl ? draw_color(170, 226, 255, 255) : th->text;

    UIWidget *pl_sub = ui_label(app, "mp_pl_sub",
        src_is_pl ? "PLAYING FROM PLAYLIST  \xc2\xb7  Double-click to jump"
                  : "Shift+Drag or drag '+' gutter to add tracks");
    pl_sub->width = ui_fill();
    pl_sub->height = ui_px(19);
    pl_sub->flags |= UI_ELLIPSIS;
    pl_sub->color = src_is_pl ? draw_color(134, 224, 192, 255) : th->text_muted;
    ui_end(app);

    UIWidget *pl_clr = ui_button(app, "mp_pl_clr", "Clear");
    ui_apply_role(pl_clr, UI_ROLE_QUIET);
    pl_clr->width = ui_px(50);
    pl_clr->height = ui_px(24);
    pl_clr->tooltip = "Clear entire playlist (Ctrl+Z to undo)";
    if (v->playlist_count == 0) pl_clr->flags |= UI_DISABLED;
    if (v->playlist_count > 0 && ui_clicked(app, pl_clr) && m->playlist_clear) {
        mp_record_media_undo(app, st);
        m->playlist_clear();
        undo_commit(app);
    }
    ui_end(app);

    i32 pl_list_y = main_y + 26 + HDR_ROW_H;
    i32 pl_list_h = Max(LIST_ROW_H, main_h - 26 - HDR_ROW_H);
    i32 pl_vis = Clamp(1, pl_list_h / LIST_ROW_H, MEDIA_WINDOW_ROWS);
    i32 pl_max_scroll = Max(0, (i32)v->playlist_count - pl_vis);
    b32 in_pl = (mx >= (f32)pl_x && mx < (f32)(view_x + win_w) &&
                 my >= (f32)pl_list_y && my < (f32)(pl_list_y + pl_list_h));
    if (in_pl && app->input.wheel_y != 0.0f) {
        st->pl_scroll -= (i32)(app->input.wheel_y * 3.0f);
    }
    st->pl_scroll = Clamp(0, st->pl_scroll, pl_max_scroll);
    if ((u32)st->pl_scroll != v->pl_offset && m->set_pl_window) {
        m->set_pl_window((u32)st->pl_scroll);
    }

    UIWidget *pl_list = ui_column(app, "mp_pl_list");
    mp_style_box(pl_list, pl_w, pl_list_h, 0.0f, th->panel_bg);
    pl_list->gap = 0;
    ui_begin(app, pl_list);

    if (v->playlist_count == 0) {
        UIWidget *pe = ui_label(app, "mp_pl_empty", "  Playlist is empty.");
        pe->width = ui_fill();
        pe->height = ui_px(28);
        pe->color = th->text_muted;
    } else {
        i32 rows_to_draw = Min(pl_vis, (i32)v->pl_count);
        i32 pl_name_w = Max(60, pl_w - 28 - 58 - 24);
        for (i32 r = 0; r < rows_to_draw; ++r) {
            const MediaRow *row = &v->pl_rows[r];
            u32 pidx = v->pl_offset + (u32)r;
            b32 is_sel = (st->pl_selected == (i32)pidx);

            char rk[32];
            cstr_fmt(rk, sizeof(rk), "pr_%d", r);
            UIWidget *rw = ui_row(app, rk);
            DrawColor rbg = row->is_playing ? mp_oklab(0.30f, -0.03f, -0.04f, 255)
                          : is_sel          ? draw_color(44, 56, 74, 255)
                          : (r & 1)         ? draw_color(31, 34, 40, 255)
                                            : th->panel_bg;
            mp_style_box(rw, pl_w, LIST_ROW_H, 0.0f, rbg);
            rw->gap = 0;
            ui_begin(app, rw);

            char ik[32];
            cstr_fmt(ik, sizeof(ik), "pi_%d", r);
            UIWidget *idx_lbl = ui_label(app, ik, row->is_playing ? "\xe2\x96\xb8" : "%u", pidx + 1u);
            idx_lbl->width = ui_px(28);
            idx_lbl->height = ui_px((f32)LIST_ROW_H);
            idx_lbl->flags |= UI_MONO | UI_ALIGN_CENTER;
            idx_lbl->color = row->is_playing ? draw_color(134, 224, 192, 255) : th->text_dim;

            char nk[32];
            cstr_fmt(nk, sizeof(nk), "pn_%d", r);
            UIWidget *nb = ui_button(app, nk, "%s%s", row->has_crop ? "[trim] " : "", row->name);
            ui_apply_role(nb, UI_ROLE_QUIET);
            nb->width = ui_px((f32)pl_name_w);
            nb->height = ui_px((f32)LIST_ROW_H);
            nb->pad_x = 4.0f;
            nb->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            if (row->is_playing) nb->flags |= UI_BOLD;
            nb->color = row->is_playing ? draw_color(156, 232, 200, 255) : th->text;
            UISignal nsig = ui_signal(app, nb);
            if (nsig.double_clicked) {
                st->pl_selected = (i32)pidx;
                if (m->play_playlist_row) m->play_playlist_row(pidx);
                /* Shift split to give Playlist more horizontal room when playing from Playlist! */
                if (st->split_ratio > 0.48f) {
                    undo_push(app, &st->split_ratio, sizeof(st->split_ratio));
                    st->split_ratio = 0.44f;
                    undo_commit(app);
                }
            } else if (nsig.middle_clicked) {
                if (m->playlist_remove_row) {
                    mp_record_media_undo(app, st);
                    m->playlist_remove_row(pidx);
                    undo_commit(app);
                }
            } else if (nsig.pressed) {
                st->pl_selected = (i32)pidx;
                st->drag_mode = DRAG_PL_REORDER;
                st->pl_drag_from = (i32)pidx;
                st->paint_dirty = 0;
                if (m->undo_begin_group) m->undo_begin_group();
            }
            if (st->drag_mode == DRAG_PL_REORDER && lheld && nsig.hovered &&
                st->pl_drag_from >= 0 && st->pl_drag_from != (i32)pidx) {
                if (m->playlist_move_row) {
                    if (!st->paint_dirty) {
                        mp_record_media_undo(app, st);
                        st->paint_dirty = 1;
                    }
                    m->playlist_move_row((u32)st->pl_drag_from, pidx);
                    st->pl_drag_from = (i32)pidx;
                    st->pl_selected = (i32)pidx;
                }
            }

            char lbuf[24];
            mp_format_time((f64)mp_row_effective_dur(row), lbuf, sizeof(lbuf));
            char lk[32];
            cstr_fmt(lk, sizeof(lk), "pl_%d", r);
            UIWidget *ll = ui_label(app, lk, "%s", lbuf);
            ll->width = ui_px(58);
            ll->height = ui_px((f32)LIST_ROW_H);
            ll->flags |= UI_MONO | UI_ALIGN_CENTER;
            ll->color = row->has_crop ? draw_color(240, 206, 134, 255) : th->text_muted;

            char xk[32];
            cstr_fmt(xk, sizeof(xk), "px_%d", r);
            UIWidget *rm = ui_button(app, xk, "\xc3\x97");
            ui_apply_role(rm, UI_ROLE_QUIET);
            rm->width = ui_px(24);
            rm->height = ui_px((f32)LIST_ROW_H);
            rm->color = th->text_dim;
            rm->tooltip = "Remove from playlist";
            if (ui_clicked(app, rm) && m->playlist_remove_row) {
                mp_record_media_undo(app, st);
                m->playlist_remove_row(pidx);
                undo_commit(app);
            }

            ui_end(app);
        }
    }
    ui_end(app);
    ui_end(app);
    ui_end(app); /* mp_split */

    /* ---- 3. Scrubber + Non-Destructive Crop Bar ---- */
    i32 scrub_y = main_y + main_h;
    UIWidget *scrub_bar = ui_column(app, "mp_scrub_bar");
    mp_style_box(scrub_bar, 0, SCRUB_BAR_H, 6.0f, th->chrome_bg);
    scrub_bar->gap = 2;
    scrub_bar->border = th->border;
    ui_begin(app, scrub_bar);

    /* Top line inside scrubber bar: Now Playing + Time + Crop controls */
    UIWidget *now_row = ui_row(app, "mp_now_row");
    now_row->width = ui_fill();
    now_row->height = ui_px(20);
    now_row->gap = 8;
    ui_begin(app, now_row);

    f32 cur_dur = v->duration_sec;
    f32 cur_cs  = (st->drag_mode == DRAG_CROP_START || st->drag_mode == DRAG_CROP_END)
                ? st->crop_preview_start : v->crop_start_sec;
    f32 cur_ce  = (st->drag_mode == DRAG_CROP_START || st->drag_mode == DRAG_CROP_END)
                ? st->crop_preview_end : v->crop_end_sec;
    f32 cur_pos = (st->drag_mode == DRAG_SCRUB) ? st->scrub_preview_sec : v->position_sec;
    f32 eff_end = (cur_ce > cur_cs + 0.05f && cur_ce < cur_dur - 0.02f) ? cur_ce : cur_dur;
    b32 is_cropped = v->has_track && (cur_cs > 0.01f || (cur_ce > 0.05f && cur_ce < cur_dur - 0.02f));

    const char *src_tag = src_is_pl ? "[Playlist] " : (src_is_lib ? "[Single] " : "");
    UIWidget *now_lbl = ui_label(app, "mp_now_lbl", "%s%s",
                                 src_tag,
                                 (v->has_track && v->track_name[0]) ? v->track_name : "No track playing");
    now_lbl->width = ui_fill();
    now_lbl->height = ui_px(20);
    now_lbl->flags |= UI_BOLD | UI_ELLIPSIS;
    now_lbl->color = v->has_track ? th->text : th->text_muted;

    char pos_s[24], dur_s[24];
    mp_format_time((f64)Max(0.0f, cur_pos - cur_cs), pos_s, sizeof(pos_s));
    mp_format_time((f64)Max(0.0f, eff_end - cur_cs), dur_s, sizeof(dur_s));
    UIWidget *time_lbl = ui_label(app, "mp_time_lbl", "%s / %s", pos_s, dur_s);
    time_lbl->height = ui_px(20);
    time_lbl->flags |= UI_MONO;
    time_lbl->color = th->text;

    UIWidget *in_btn = ui_button(app, "mp_crop_in", "Set In");
    ui_apply_role(in_btn, UI_ROLE_QUIET);
    in_btn->width = ui_px(52);
    in_btn->height = ui_px(20);
    in_btn->tooltip = "Trim song start to current playhead (I)";
    if (!v->has_track) in_btn->flags |= UI_DISABLED;
    if (v->has_track && ui_clicked(app, in_btn) && m->set_crop) {
        mp_record_media_undo(app, st);
        m->set_crop(v->position_sec, v->crop_end_sec, 1);
        undo_commit(app);
    }

    UIWidget *out_btn = ui_button(app, "mp_crop_out", "Set Out");
    ui_apply_role(out_btn, UI_ROLE_QUIET);
    out_btn->width = ui_px(58);
    out_btn->height = ui_px(20);
    out_btn->tooltip = "Trim song end to current playhead (O)";
    if (!v->has_track) out_btn->flags |= UI_DISABLED;
    if (v->has_track && ui_clicked(app, out_btn) && m->set_crop) {
        mp_record_media_undo(app, st);
        m->set_crop(v->crop_start_sec, v->position_sec, 1);
        undo_commit(app);
    }

    UIWidget *clr_crop = ui_button(app, "mp_crop_clr", "Clear Crop");
    ui_apply_role(clr_crop, is_cropped ? UI_ROLE_SECONDARY : UI_ROLE_QUIET);
    clr_crop->width = ui_px(82);
    clr_crop->height = ui_px(20);
    clr_crop->tooltip = "Remove non-destructive start/end trim for this song (Ctrl+Z to undo)";
    if (!is_cropped) clr_crop->flags |= UI_DISABLED;
    if (is_cropped && ui_clicked(app, clr_crop) && m->clear_crop) {
        mp_record_media_undo(app, st);
        m->clear_crop();
        undo_commit(app);
    }
    ui_end(app);

    /* Interactive Scrubber Strip */
    i32 s_x = view_x + 6;
    i32 s_w = Max(40, win_w - 12);
    i32 s_y = scrub_y + 28;
    i32 s_h = 22;
    f32 bar_x = (f32)s_x + 10.0f;
    f32 bar_w = Max(16.0f, (f32)s_w - 20.0f);
    i32 hover_part = 0;

    if (v->has_track && cur_dur > 0.01f) {
        f32 x_cs = bar_x + (Clamp(0.0f, cur_cs, cur_dur) / cur_dur) * bar_w;
        f32 x_ce = bar_x + (Clamp(0.0f, eff_end, cur_dur) / cur_dur) * bar_w;
        b32 in_scrub = (mx >= (f32)s_x && mx < (f32)(s_x + s_w) && my >= (f32)s_y && my < (f32)(s_y + s_h));
        if (in_scrub) {
            if (mx >= x_cs - 8.0f && mx <= x_cs + 8.0f) hover_part = 2;
            else if (mx >= x_ce - 8.0f && mx <= x_ce + 8.0f) hover_part = 3;
            else hover_part = 1;

            if (ldown && st->drag_mode == DRAG_NONE) {
                f32 t = Clamp(0.0f, (mx - bar_x) / bar_w, 1.0f) * cur_dur;
                if (hover_part == 2) {
                    st->drag_mode = DRAG_CROP_START;
                    st->crop_preview_start = cur_cs;
                    st->crop_preview_end = cur_ce;
                } else if (hover_part == 3) {
                    st->drag_mode = DRAG_CROP_END;
                    st->crop_preview_start = cur_cs;
                    st->crop_preview_end = eff_end;
                } else {
                    st->drag_mode = DRAG_SCRUB;
                    st->scrub_preview_sec = Clamp(cur_cs, t, eff_end);
                    if (m->seek) m->seek(st->scrub_preview_sec);
                }
            }
        }
        if (lheld) {
            f32 t = Clamp(0.0f, (mx - bar_x) / bar_w, 1.0f) * cur_dur;
            if (st->drag_mode == DRAG_SCRUB) {
                st->scrub_preview_sec = Clamp(cur_cs, t, eff_end);
                if (m->seek) m->seek(st->scrub_preview_sec);
            } else if (st->drag_mode == DRAG_CROP_START) {
                f32 max_s = Max(0.0f, (st->crop_preview_end > 0.05f ? st->crop_preview_end : cur_dur) - 0.25f);
                st->crop_preview_start = Clamp(0.0f, t, max_s);
                if (m->set_crop) m->set_crop(st->crop_preview_start, st->crop_preview_end, 0);
            } else if (st->drag_mode == DRAG_CROP_END) {
                f32 min_e = Min(cur_dur, st->crop_preview_start + 0.25f);
                f32 next_e = Clamp(min_e, t, cur_dur);
                st->crop_preview_end = (next_e >= cur_dur - 0.15f) ? 0.0f : next_e;
                if (m->set_crop) m->set_crop(st->crop_preview_start, st->crop_preview_end, 0);
            }
        }
    }

    UIWidget *scrub_w = ui_column(app, "mp_scrubber");
    scrub_w->width = ui_fill();
    scrub_w->height = ui_px((f32)s_h);
    ScrubberDrawData sdata = {
        .duration = cur_dur,
        .position = cur_pos,
        .crop_start = cur_cs,
        .crop_end = cur_ce,
        .has_track = v->has_track,
        .drag_mode = st->drag_mode,
        .hover_part = hover_part,
    };
    ui_custom_draw(app, scrub_w, mp_draw_scrubber, &sdata, sizeof(sdata));
    ui_end(app); /* mp_scrub_bar */

    /* ---- 4. Transport Controls Bar: [To Start | Play/Pause | To End | Loop | Shuffle | Volume] ---- */
    UIWidget *trans = ui_row(app, "mp_trans");
    mp_style_box(trans, 0, TRANS_BAR_H, 7.0f, th->chrome_active_bg);
    trans->gap = 8;
    ui_begin(app, trans);

    UIWidget *btn_start = ui_button(app, "mp_to_start", "|<");
    ui_apply_role(btn_start, UI_ROLE_SECONDARY);
    btn_start->width = ui_px(40);
    btn_start->height = ui_px(26);
    btn_start->tooltip = "Jump to start of song (or previous track in playlist) [Home]";
    if (ui_clicked(app, btn_start) && m->to_start) m->to_start();

    UIWidget *btn_back5 = ui_button(app, "mp_back5", "-5s");
    ui_apply_role(btn_back5, UI_ROLE_QUIET);
    btn_back5->width = ui_px(38);
    btn_back5->height = ui_px(26);
    btn_back5->tooltip = "Seek backward 5 seconds [Left]";
    if (!v->has_track) btn_back5->flags |= UI_DISABLED;
    if (v->has_track && ui_clicked(app, btn_back5) && m->seek) m->seek(v->position_sec - 5.0f);

    UIWidget *btn_play = ui_button(app, "mp_play", v->playing ? "Pause" : "Play");
    ui_apply_role(btn_play, UI_ROLE_PRIMARY);
    btn_play->width = ui_px(76);
    btn_play->height = ui_px(26);
    btn_play->flags |= UI_BOLD;
    btn_play->tooltip = "Play / Pause [Space]";
    if (ui_clicked(app, btn_play)) {
        if (v->has_track) {
            if (m->set_paused) m->set_paused(v->playing ? 1 : 0);
        } else if (v->playlist_count > 0 && m->play_playlist_row) {
            m->play_playlist_row(0);
        } else if (v->filtered_tracks > 0 && m->play_library_row) {
            m->play_library_row(0);
        }
    }

    UIWidget *btn_fwd5 = ui_button(app, "mp_fwd5", "+5s");
    ui_apply_role(btn_fwd5, UI_ROLE_QUIET);
    btn_fwd5->width = ui_px(38);
    btn_fwd5->height = ui_px(26);
    btn_fwd5->tooltip = "Seek forward 5 seconds [Right]";
    if (!v->has_track) btn_fwd5->flags |= UI_DISABLED;
    if (v->has_track && ui_clicked(app, btn_fwd5) && m->seek) m->seek(v->position_sec + 5.0f);

    UIWidget *btn_end = ui_button(app, "mp_to_end", ">|");
    ui_apply_role(btn_end, UI_ROLE_SECONDARY);
    btn_end->width = ui_px(40);
    btn_end->height = ui_px(26);
    btn_end->tooltip = "Next track in playlist (or jump to end of single track) [End]";
    if (ui_clicked(app, btn_end) && m->to_end) m->to_end();

    static const char *const LOOP_LABELS[3] = { "Loop: Off", "Loop: All", "Loop: One" };
    UIWidget *btn_loop = ui_button(app, "mp_loop", "%s", LOOP_LABELS[Clamp(0, st->loop_mode, 2)]);
    ui_apply_role(btn_loop, st->loop_mode ? UI_ROLE_SECONDARY : UI_ROLE_QUIET);
    btn_loop->width = ui_px(82);
    btn_loop->height = ui_px(26);
    btn_loop->tooltip = "Cycle repeat mode: Off / All / One [L]";
    if (ui_clicked(app, btn_loop)) {
        undo_push(app, &st->loop_mode, sizeof(st->loop_mode));
        st->loop_mode = (st->loop_mode + 1) % 3;
        undo_commit(app);
        if (m->set_loop) m->set_loop((u32)st->loop_mode);
    }

    b32 shuf_b = st->shuffle ? 1 : 0;
    UIWidget *chk_shuf = ui_checkbox(app, "mp_shuffle", &shuf_b, "Shuffle");
    chk_shuf->width = ui_px(78);
    chk_shuf->height = ui_px(26);
    chk_shuf->tooltip = "Play playlist in random no-repeat order without reordering the list [S]";
    if ((shuf_b ? 1 : 0) != st->shuffle) {
        undo_push(app, &st->shuffle, sizeof(st->shuffle));
        st->shuffle = shuf_b ? 1 : 0;
        undo_commit(app);
        if (m->set_shuffle) m->set_shuffle(st->shuffle);
    }

    UIWidget *spacer = ui_column(app, "mp_trans_sp");
    spacer->width = ui_fill();
    spacer->height = ui_px(26);

    UIWidget *btn_mute = ui_button(app, "mp_mute", st->muted ? "Muted" : "Vol");
    ui_apply_role(btn_mute, st->muted ? UI_ROLE_DANGER : UI_ROLE_QUIET);
    btn_mute->width = ui_px(52);
    btn_mute->height = ui_px(26);
    btn_mute->tooltip = "Mute / Unmute [M]";
    if (ui_clicked(app, btn_mute)) {
        undo_push(app, &st->muted, sizeof(st->muted));
        st->muted = !st->muted;
        undo_commit(app);
        if (m->set_volume) m->set_volume(st->volume, st->muted);
    }

    f32 prev_vol = st->volume;
    UIWidget *vol_sl = ui_slider(app, "mp_vol", &st->volume, 0.0f, 1.0f);
    vol_sl->width = ui_px(110);
    vol_sl->height = ui_px(26);
    vol_sl->tooltip = "Master volume";
    if (st->volume != prev_vol && m->set_volume) {
        m->set_volume(st->volume, st->muted);
    }

    UIWidget *vol_pct = ui_label(app, "mp_vol_pct", "%3d%%", (i32)(st->volume * 100.0f + 0.5f));
    vol_pct->width = ui_px(44);
    vol_pct->height = ui_px(26);
    vol_pct->flags |= UI_MONO;
    vol_pct->color = th->text_muted;

    ui_end(app); /* mp_trans */
    ui_end(app); /* mp_root */

    /* Target VSync continuously while playing, scanning, or dragging; zero idle CPU when paused. */
    app->window.event_driven = (!v->playing && !v->scan_busy && st->drag_mode == DRAG_NONE);
}
