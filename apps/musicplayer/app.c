/*
 * FastC Dogfooding Applet: Zero-Latency Music Player
 *
 * Design: Tufte-inspired high data-ink ratio, custom crisp vector icons,
 * arbitrary-size virtualized library & persistent playlist, non-destructive
 * song cropping, content-hash rename resilience, and unified Ctrl+Z/Y undo.
 */

#include "fastc_widgets.h"
#include "oklab.h"
#include "fastc_keymap.h"
#include "app_state.h"
#include "mp_i18n_gen.h"

internal i32 mp_live_lang(const AppState *st) {
    return Clamp(0, st ? st->lang_preview_idx : 0, MP_LOCALE_COUNT - 1);
}

internal const char *mp_t(const AppState *st, MpStrId id) {
    return mp_tr(mp_live_lang(st), id);
}

enum {
    DRAG_NONE         = 0,
    DRAG_PANE_SPLIT   = 1,
    DRAG_COL_DIV      = 2,
    DRAG_PAINT_PL     = 4,
    DRAG_SCRUB        = 5,
    DRAG_CROP_START   = 6,
    DRAG_CROP_END     = 7,
    DRAG_PL_REORDER   = 8,
    DRAG_PAINT_REMOVE = 9,
    DRAG_COL_PL_LEN   = 10,
    DRAG_LIB_SCROLL   = 11,
    DRAG_PL_SCROLL    = 12,
};

enum {
    MODAL_NONE       = 0,
    MODAL_FOLDER     = 1,
    MODAL_PALETTE    = 2,
    MODAL_UPDATER    = 3,
    MODAL_SOUNDFONTS = 4,
    MODAL_SF_PICKER  = 5,
    MODAL_HELP       = 6,
    MODAL_OPTIONS    = 7,
};

enum {
    ROOT_PAD             = 5,
    GUTTER_W             = 24,
    GUTTER_SPLIT_GAP     = 10, /* Safe breathing room between transfer/remove gutters and split handle. */
    SCROLLBAR_W          = 10, /* Slim right-side scrollbar shown only when overflowing. */
    SCROLLBAR_GUTTER_GAP = 6,  /* Non-interactive hairline gap isolating Music scrollbar from + gutter. */
    COL_DIV_W            = 6,  /* Dedicated interactive column-resize handle between header columns. */
    DIVIDER_W            = 8,
    WAVE_POP_H           = 76,
    MP_FONT_COUNT        = 9,
    MP_FONT_DEFAULT      = 3,  /* 14 px */
};

static const f32 MP_FONT_SIZES[MP_FONT_COUNT] = {
    11.0f, 12.0f, 13.0f, 14.0f, 15.0f, 16.0f, 18.0f, 20.0f, 22.0f
};
static const char *const MP_FONT_LABELS[MP_FONT_COUNT] = {
    "11 px", "12 px", "13 px", "14 px", "15 px", "16 px", "18 px", "20 px", "22 px"
};

/* Preconfigured library column profiles (default is Minimal: zero tag noise). */
enum {
    MP_PROFILE_MINIMAL = 0,
    MP_PROFILE_ARTIST  = 1,
    MP_PROFILE_ALBUM   = 2,
    MP_PROFILE_FULL    = 3,
    MP_PROFILE_COUNT   = 4,
    MP_PROFILE_CUSTOM  = 4,
};

typedef struct {
    const char *name;
    const char *palette_label;
    u32         mask;
} MpColProfile;

static const MpColProfile MP_COL_PROFILES[MP_PROFILE_COUNT] = {
    { "Minimal", "Columns: Minimal (Name)",
      MEDIA_COL_TAG_NAME },
    { "Artist",  "Columns: Artist (Name, Artist, Length, Date)",
      MEDIA_COL_TAG_NAME | MEDIA_COL_ARTIST | MEDIA_COL_LENGTH | MEDIA_COL_DATE },
    { "Album",   "Columns: Album (Name, Artist, Album, Length)",
      MEDIA_COL_TAG_NAME | MEDIA_COL_ARTIST | MEDIA_COL_ALBUM | MEDIA_COL_LENGTH },
    { "Full",    "Columns: Full Tags (All Standard + Length)",
      MEDIA_COL_FILENAME | MEDIA_COL_TAG_NAME | MEDIA_COL_TITLE | MEDIA_COL_ARTIST | MEDIA_COL_ALBUM |
      MEDIA_COL_GENRE | MEDIA_COL_YEAR | MEDIA_COL_LENGTH },
};

internal i32 mp_profile_for_mask(u32 mask) {
    u32 norm = mask & MEDIA_COL_ALL_BITS;
    for (i32 i = 0; i < MP_PROFILE_COUNT; ++i) {
        if (MP_COL_PROFILES[i].mask == norm) return i;
    }
    return MP_PROFILE_CUSTOM;
}

typedef struct {
    u32         bit;
    u32         width_idx;
    u32         sort_col;
    b32         default_desc;
    b32         is_mono;
    f32         default_w;
    f32         min_w;
    f32         max_w;
    const char *label;
    const char *hdr_key;
    const char *div_key;
} MpLibColDef;

enum { MP_LIB_COL_MAX = 10 };

static const MpLibColDef MP_LIB_COLS[MP_LIB_COL_MAX] = {
    { MEDIA_COL_FILENAME, MEDIA_COL_IDX_PL_LEN,   MEDIA_SORT_NAME,     0, 0, 180.0f, 64.0f, 420.0f, "Filename", "mp_sort_filename", "mp_cdiv_filename" },
    { MEDIA_COL_TAG_NAME, MEDIA_COL_IDX_TAG_NAME, MEDIA_SORT_TAG_NAME, 0, 0, 160.0f, 64.0f, 360.0f, "Name",     "mp_sort_tag_name", "mp_cdiv_tag_name" },
    { MEDIA_COL_TITLE,    MEDIA_COL_IDX_TITLE,    MEDIA_SORT_TITLE,    0, 0, 160.0f, 76.0f, 320.0f, "Title",    "mp_sort_title",    "mp_cdiv_title"    },
    { MEDIA_COL_ARTIST,   MEDIA_COL_IDX_ARTIST,   MEDIA_SORT_ARTIST,   0, 0, 136.0f, 72.0f, 280.0f, "Artist",   "mp_sort_artist",   "mp_cdiv_artist"   },
    { MEDIA_COL_ALBUM,    MEDIA_COL_IDX_ALBUM,    MEDIA_SORT_ALBUM,    0, 0, 144.0f, 72.0f, 280.0f, "Album",    "mp_sort_album",    "mp_cdiv_album"    },
    { MEDIA_COL_GENRE,    MEDIA_COL_IDX_GENRE,    MEDIA_SORT_GENRE,    0, 0,  96.0f, 60.0f, 200.0f, "Genre",    "mp_sort_genre",    "mp_cdiv_genre"    },
    { MEDIA_COL_YEAR,     MEDIA_COL_IDX_YEAR,     MEDIA_SORT_YEAR,     1, 1,  56.0f, 48.0f,  92.0f, "Year",     "mp_sort_year",     "mp_cdiv_year"     },
    { MEDIA_COL_CUSTOM,   MEDIA_COL_IDX_CUSTOM,   MEDIA_SORT_CUSTOM,   0, 0, 110.0f, 64.0f, 240.0f, "Tag",      "mp_sort_custom",   "mp_cdiv_custom"   },
    { MEDIA_COL_LENGTH,   MEDIA_COL_IDX_LENGTH,   MEDIA_SORT_LENGTH,   1, 1,  70.0f, 52.0f, 180.0f, "Length",   "mp_sort_len",      "mp_cdiv_len"      },
    { MEDIA_COL_DATE,     MEDIA_COL_IDX_DATE,     MEDIA_SORT_CREATED,  1, 1, 114.0f, 76.0f, 220.0f, "Date",     "mp_sort_date",     "mp_cdiv_date"     },
};

internal void mp_init_default_col_widths(f32 widths[MEDIA_COL_COUNT]) {
    widths[MEDIA_COL_IDX_PL_LEN]   = 64.0f;
    widths[MEDIA_COL_IDX_ARTIST]   = 136.0f;
    widths[MEDIA_COL_IDX_ALBUM]    = 144.0f;
    widths[MEDIA_COL_IDX_TITLE]    = 160.0f;
    widths[MEDIA_COL_IDX_GENRE]    = 96.0f;
    widths[MEDIA_COL_IDX_YEAR]     = 56.0f;
    widths[MEDIA_COL_IDX_LENGTH]   = 70.0f;
    widths[MEDIA_COL_IDX_DATE]     = 114.0f;
    widths[MEDIA_COL_IDX_CUSTOM]   = 110.0f;
    widths[MEDIA_COL_IDX_TAG_NAME] = 160.0f;
}

internal void mp_format_tag_key_label(const char *key, char *out, usize cap) {
    if (!out || cap == 0u) return;
    out[0] = '\0';
    if (!key || !key[0]) return;
    usize w = 0u;
    b32 cap_next = 1;
    for (usize i = 0u; key[i] && w + 1u < cap; ++i) {
        u8 c = (u8)key[i];
        if (c == '_' || c == '-') {
            out[w++] = ' ';
            cap_next = 1;
        } else if (cap_next && c >= 'a' && c <= 'z') {
            out[w++] = (char)(c - 32u);
            cap_next = 0;
        } else {
            out[w++] = (char)c;
            cap_next = 0;
        }
    }
    out[w] = '\0';
}


internal i32 mp_font_idx_for_px(f32 px) {
    i32 best = MP_FONT_DEFAULT;
    f32 best_d = 1e9f;
    for (i32 i = 0; i < MP_FONT_COUNT; ++i) {
        f32 d = MP_FONT_SIZES[i] - px;
        if (d < 0.0f) d = -d;
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return best;
}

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

internal void mp_format_time_ex(f64 sec, b32 show_tenths, char *out, usize cap) {
    if (!out || cap == 0) return;
    if (sec < 0.0) sec = 0.0;
    u64 total = show_tenths ? (u64)(sec * 10.0 + 0.5) / 10u : (u64)(sec + 0.5);
    u64 t = show_tenths ? (u64)(sec * 10.0 + 0.5) % 10u : 0u;
    u64 h = total / 3600u;
    u64 m = (total % 3600u) / 60u;
    u64 s = total % 60u;
    if (show_tenths) {
        if (h > 0u) cstr_fmt(out, cap, "%llu:%02llu:%02llu.%llu", h, m, s, t);
        else cstr_fmt(out, cap, "%02llu:%02llu.%llu", m, s, t);
    } else {
        if (h > 0u) cstr_fmt(out, cap, "%llu:%02llu:%02llu", h, m, s);
        else cstr_fmt(out, cap, "%02llu:%02llu", m, s);
    }
}

internal void mp_format_time(f64 sec, char *out, usize cap) {
    mp_format_time_ex(sec, 0, out, cap);
}

internal void mp_format_time_tenths(f64 sec, char *out, usize cap) {
    mp_format_time_ex(sec, 1, out, cap);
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

internal DrawColor mp_row_stripe_bg(const UITheme *th) {
    if (th->is_light) {
        return draw_color((u8)Max(0, (i32)th->panel_bg.r - 8),
                          (u8)Max(0, (i32)th->panel_bg.g - 8),
                          (u8)Max(0, (i32)th->panel_bg.b - 6), 255);
    }
    return draw_color((u8)Min(255, (i32)th->panel_bg.r + 6),
                      (u8)Min(255, (i32)th->panel_bg.g + 6),
                      (u8)Min(255, (i32)th->panel_bg.b + 8), 255);
}

internal DrawColor mp_row_playing_bg(const UITheme *th, b32 hovered) {
    if (!hovered) return th->row_playing;
    if (th->is_light) {
        return draw_color((u8)Max(0, (i32)th->row_playing.r - 12),
                          (u8)Max(0, (i32)th->row_playing.g - 8),
                          (u8)Max(0, (i32)th->row_playing.b - 10), 255);
    }
    return draw_color((u8)Min(255, (i32)th->row_playing.r + 16),
                      (u8)Min(255, (i32)th->row_playing.g + 22),
                      (u8)Min(255, (i32)th->row_playing.b + 16), 255);
}

/* Highlight stripe drawn on the left edge of the actively playing row in its source lister. */
internal void mp_draw_playing_accent(App *app, DrawRect bounds, void *raw) {
    (void)raw;
    app_rect(app, (f32)bounds.x, (f32)bounds.y + 2.0f, 3.0f, Max(4.0f, (f32)bounds.h - 4.0f),
             ui_theme()->ok);
}


typedef struct {
    f32 thumb_frac;
    f32 scroll_frac;
    b32 hot;
    b32 dragging;
    DrawRect *out_bounds;
    b32 *out_has_bounds;
} MpModalSbDraw;

internal void mp_draw_modal_sb(App *app, DrawRect bounds, void *raw) {
    const MpModalSbDraw *d = (const MpModalSbDraw *)raw;
    if (!d || bounds.w <= 0 || bounds.h <= 0) return;
    if (d->out_bounds) *d->out_bounds = bounds;
    if (d->out_has_bounds) *d->out_has_bounds = 1;
    const UITheme *th = ui_theme();
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, th->sunken_bg);
    f32 th_px = Max(20.0f, (f32)bounds.h * Clamp(0.05f, d->thumb_frac, 1.0f));
    if (th_px > (f32)bounds.h) th_px = (f32)bounds.h;
    f32 travel = Max(0.0f, (f32)bounds.h - th_px);
    f32 ty = (f32)bounds.y + travel * Clamp(0.0f, d->scroll_frac, 1.0f);
    DrawColor col = d->dragging ? th->focus_border : (d->hot ? th->text_muted : th->border);
    app_rect(app, (f32)bounds.x + 1.0f, ty + 1.0f, Max(2.0f, (f32)bounds.w - 2.0f), Max(6.0f, th_px - 2.0f), col);
}

static UIVListState g_sfm_vlist;
static i32          g_sfm_drag_mode = 0;
static DrawRect     g_sfm_sb_bounds = { 0, 0, 0, 0 };
static b32          g_sfm_has_sb_bounds = 0;

typedef struct {
    u32  kind;
    f32  alpha;
    char text[160];
} MpToastDrawData;

internal void mp_draw_toast_overlay(App *app, DrawRect bounds, void *raw) {
    const MpToastDrawData *d = (const MpToastDrawData *)raw;
    if (!d || !d->text[0] || d->alpha <= 0.01f) return;
    const UITheme *th = ui_theme();
    f32 a = Clamp(0.0f, d->alpha, 1.0f);
    u8 bg_a = (u8)Clamp(0, (i32)(250.0f * a + 0.5f), 255);
    u8 fg_a = (u8)Clamp(0, (i32)(255.0f * a + 0.5f), 255);
    DrawColor bg = draw_color(th->chrome_bg.r, th->chrome_bg.g, th->chrome_bg.b, bg_a);
    DrawColor brd = th->border;
    DrawColor stripe = th->ok;
    if (d->kind == MEDIA_TOAST_ERR) {
        brd = th->err;
        stripe = th->err;
    } else if (d->kind == MEDIA_TOAST_WARN) {
        brd = th->warn;
        stripe = th->warn;
    } else if (d->kind == MEDIA_TOAST_INFO) {
        stripe = th->text_muted;
    } else {
        brd = th->focus_border;
        stripe = th->ok;
    }
    brd.a = bg_a;
    stripe.a = fg_a;
    DrawColor fg = draw_color(th->text.r, th->text.g, th->text.b, fg_a);
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, bg);
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, 1.0f, brd);
    app_rect(app, (f32)bounds.x, (f32)(bounds.y + bounds.h - 1), (f32)bounds.w, 1.0f, brd);
    app_rect(app, (f32)bounds.x, (f32)bounds.y, 1.0f, (f32)bounds.h, brd);
    app_rect(app, (f32)(bounds.x + bounds.w - 1), (f32)bounds.y, 1.0f, (f32)bounds.h, brd);
    app_rect(app, (f32)bounds.x + 1.0f, (f32)bounds.y + 3.0f, 3.0f, Max(4.0f, (f32)bounds.h - 6.0f), stripe);
    DrawRect tclip = draw_rect(bounds.x + 8, bounds.y + 2, Max(8, bounds.w - 14), Max(8, bounds.h - 4));
    f32 fpx = (app && app->text.size > 0.0f) ? app->text.size : 14.0f;
    char fit[160];
    ui_fit_ellipsis_px(app, FONT_REGULAR, fpx, d->text, (f32)(tclip.w - 4), -1.0f, -1.0f, 0, fit, (i32)sizeof(fit));
    app_text(app, (f32)(bounds.x + 12), (f32)(bounds.y + (bounds.h - (i32)(fpx * 1.15f)) / 2), tclip, fg, 0, "%s", fit);
}

typedef struct {
    f32  alpha;
    char badge[64];
} MpFlyPillData;

internal void mp_draw_sf_fly_pill(App *app, DrawRect bounds, void *raw) {
    const MpFlyPillData *d = (const MpFlyPillData *)raw;
    if (!d || !d->badge[0] || d->alpha <= 0.01f) return;
    const UITheme *th = ui_theme();
    f32 a = Clamp(0.0f, d->alpha, 1.0f);
    u8 bg_a = (u8)Clamp(0, (i32)(245.0f * a + 0.5f), 255);
    u8 fg_a = (u8)Clamp(0, (i32)(255.0f * a + 0.5f), 255);
    DrawColor bg = draw_color(th->accent_subtle.r, th->accent_subtle.g, th->accent_subtle.b, bg_a);
    DrawColor brd = draw_color(th->ok.r, th->ok.g, th->ok.b, fg_a);
    DrawColor fg = draw_color(th->text.r, th->text.g, th->text.b, fg_a);
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, bg);
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, 1.0f, brd);
    app_rect(app, (f32)bounds.x, (f32)(bounds.y + bounds.h - 1), (f32)bounds.w, 1.0f, brd);
    app_rect(app, (f32)bounds.x, (f32)bounds.y, 1.0f, (f32)bounds.h, brd);
    app_rect(app, (f32)(bounds.x + bounds.w - 1), (f32)bounds.y, 1.0f, (f32)bounds.h, brd);
    DrawRect tclip = draw_rect(bounds.x + 4, bounds.y + 1, Max(8, bounds.w - 8), Max(8, bounds.h - 2));
    f32 fpx = (app && app->text.size > 0.0f) ? app->text.size : 14.0f;
    char fit[64];
    ui_fit_ellipsis_px(app, FONT_REGULAR, fpx, d->badge, (f32)(tclip.w - 4), -1.0f, -1.0f, 0, fit, (i32)sizeof(fit));
    app_text(app, (f32)(bounds.x + 8), (f32)(bounds.y + (bounds.h - (i32)(fpx * 1.15f)) / 2), tclip, fg, 0, "%s", fit);
}

typedef struct {
    i32  lib_x, lib_y, lib_w, lib_h;
    i32  pl_x, pl_y, pl_w, pl_h;
    b32  full_window;      /* 1 for SoundFont-only or unsupported drop (pane-agnostic) */
    b32  on_playlist;      /* 1 if cursor is over Playlist pane */
    b32  is_warn;          /* 1 if nothing supported in dropped payload */
    b32  is_sf_accent;     /* 1 if SoundFont-only accent */
    char badge[32];        /* e.g. "LIBRARY", "PLAYLIST", "SOUNDFONT", "UNSUPPORTED" */
    char title[128];       /* primary action headline */
    char line1[160];       /* concrete items / counts */
    char line2[160];       /* SoundFont note or behavior / skipped summary */
    char line3[128];       /* optional skipped-files line when line2 holds SoundFont info */
    char other_title[48];  /* inactive pane label */
    char other_hint[96];   /* inactive pane 1-line hint */
} MpDragOverlayData;

internal void mp_draw_box_outline(App *app, f32 x, f32 y, f32 w, f32 h, f32 t, DrawColor col) {
    app_rect(app, x, y, w, t, col);
    app_rect(app, x, y + h - t, w, t, col);
    app_rect(app, x, y, t, h, col);
    app_rect(app, x + w - t, y, t, h, col);
}

internal void mp_draw_drag_hover_overlay(App *app, DrawRect bounds, void *raw) {
    const MpDragOverlayData *d = (const MpDragOverlayData *)raw;
    if (!d) return;
    const UITheme *th = ui_theme();
    f32 base_fpx = (app && app->text.size > 0.0f) ? app->text.size : 14.0f;

    /* Subtle full-area translucent veil so drop targets read cleanly over dense track lists. */
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h,
             draw_color(0, 0, 0, 128));

    DrawColor accent = d->is_warn ? th->warn : (d->is_sf_accent ? th->ok : th->focus_border);
    DrawColor active_tint = draw_color(accent.r, accent.g, accent.b, 26);
    DrawColor active_brd = draw_color(accent.r, accent.g, accent.b, 230);
    DrawColor idle_brd = draw_color(th->border.r, th->border.g, th->border.b, 170);

    i32 act_x = bounds.x + 8;
    i32 act_y = bounds.y + 8;
    i32 act_w = Max(160, bounds.w - 16);
    i32 act_h = Max(120, bounds.h - 16);

    if (d->full_window) {
        app_rect(app, (f32)act_x, (f32)act_y, (f32)act_w, (f32)act_h, active_tint);
        mp_draw_box_outline(app, (f32)act_x, (f32)act_y, (f32)act_w, (f32)act_h, 2.0f, active_brd);
    } else {
        i32 lx = d->lib_x + 6;
        i32 ly = d->lib_y + 6;
        i32 lw = Max(120, d->lib_w - 12);
        i32 lh = Max(100, d->lib_h - 12);
        i32 px = d->pl_x + 6;
        i32 py = d->pl_y + 6;
        i32 pw = Max(120, d->pl_w - 12);
        i32 ph = Max(100, d->pl_h - 12);

        if (d->on_playlist) {
            act_x = px;
            act_y = py;
            act_w = pw;
            act_h = ph;
            mp_draw_box_outline(app, (f32)lx, (f32)ly, (f32)lw, (f32)lh, 1.0f, idle_brd);
            app_rect(app, (f32)px, (f32)py, (f32)pw, (f32)ph, active_tint);
            mp_draw_box_outline(app, (f32)px, (f32)py, (f32)pw, (f32)ph, 2.0f, active_brd);
        } else {
            act_x = lx;
            act_y = ly;
            act_w = lw;
            act_h = lh;
            app_rect(app, (f32)lx, (f32)ly, (f32)lw, (f32)lh, active_tint);
            mp_draw_box_outline(app, (f32)lx, (f32)ly, (f32)lw, (f32)lh, 2.0f, active_brd);
            mp_draw_box_outline(app, (f32)px, (f32)py, (f32)pw, (f32)ph, 1.0f, idle_brd);
        }

        /* Compact inactive-pane hint card so pane-aware dropping is immediately clear. */
        i32 oth_x = d->on_playlist ? lx : px;
        i32 oth_y = d->on_playlist ? ly : py;
        i32 oth_w = d->on_playlist ? lw : pw;
        i32 oth_h = d->on_playlist ? lh : ph;
        if (d->other_title[0] && oth_w >= 170 && oth_h >= 90) {
            i32 hw = Clamp(150, oth_w - 32, 310);
            i32 hh = 56;
            i32 hx = oth_x + (oth_w - hw) / 2;
            i32 hy = oth_y + (oth_h - hh) / 2;
            DrawColor hbg = draw_color(th->panel_bg.r, th->panel_bg.g, th->panel_bg.b, 232);
            app_rect(app, (f32)hx, (f32)hy, (f32)hw, (f32)hh, hbg);
            mp_draw_box_outline(app, (f32)hx, (f32)hy, (f32)hw, (f32)hh, 1.0f, idle_brd);
            DrawRect hclip = draw_rect(hx + 10, hy + 4, Max(20, hw - 20), hh - 8);
            char hfit[96];
            ui_fit_ellipsis_px(app, FONT_BOLD, base_fpx, d->other_title, (f32)(hclip.w - 4), -1.0f, -1.0f, 0, hfit, (i32)sizeof(hfit));
            app_text(app, (f32)(hx + 12), (f32)(hy + 10), hclip, th->text_muted, UI_BOLD, "%s", hfit);
            if (d->other_hint[0]) {
                ui_fit_ellipsis_px(app, FONT_REGULAR, base_fpx, d->other_hint, (f32)(hclip.w - 4), -1.0f, -1.0f, 0, hfit, (i32)sizeof(hfit));
                app_text(app, (f32)(hx + 12), (f32)(hy + 30), hclip, th->text_dim, 0, "%s", hfit);
            }
        }
    }

    /* Primary Adaptive Action Card inside the active drop target. */
    i32 nlines = 2;
    if (d->line1[0]) nlines++;
    if (d->line2[0]) nlines++;
    if (d->line3[0]) nlines++;
    i32 line_step = Max(20, (i32)(base_fpx * 1.55f));
    i32 cw = Clamp(220, act_w - 36, d->full_window ? 520 : 450);
    i32 ch = Min(act_h - 20, 26 + nlines * line_step + 12);
    if (ch < 74) ch = Min(act_h - 8, 74);
    i32 cx = act_x + (act_w - cw) / 2;
    i32 cy = act_y + (act_h - ch) / 2;

    DrawColor cbg = draw_color(th->chrome_bg.r, th->chrome_bg.g, th->chrome_bg.b, 248);
    app_rect(app, (f32)cx, (f32)cy, (f32)cw, (f32)ch, cbg);
    mp_draw_box_outline(app, (f32)cx, (f32)cy, (f32)cw, (f32)ch, 1.0f, active_brd);
    app_rect(app, (f32)cx + 1.0f, (f32)cy + 4.0f, 4.0f, Max(8.0f, (f32)ch - 8.0f), active_brd);

    DrawRect cclip = draw_rect(cx + 14, cy + 6, Max(24, cw - 26), Max(24, ch - 12));
    i32 ty = cy + 12;
    char fit[160];

    if (d->badge[0]) {
        ui_fit_ellipsis_px(app, FONT_BOLD, base_fpx, d->badge, (f32)(cclip.w - 4), -1.0f, -1.0f, 0, fit, (i32)sizeof(fit));
        app_text(app, (f32)(cx + 16), (f32)ty, cclip, accent, UI_BOLD, "%s", fit);
        ty += line_step;
    }
    if (d->title[0] && ty + line_step <= cy + ch - 4) {
        ui_fit_ellipsis_px(app, FONT_BOLD, base_fpx, d->title, (f32)(cclip.w - 4), -1.0f, -1.0f, 0, fit, (i32)sizeof(fit));
        app_text(app, (f32)(cx + 16), (f32)ty, cclip, th->text, UI_BOLD, "%s", fit);
        ty += line_step + 2;
    }
    if (d->line1[0] && ty + line_step <= cy + ch - 4) {
        ui_fit_ellipsis_px(app, FONT_REGULAR, base_fpx, d->line1, (f32)(cclip.w - 4), -1.0f, -1.0f, 0, fit, (i32)sizeof(fit));
        app_text(app, (f32)(cx + 16), (f32)ty, cclip, th->text_muted, 0, "%s", fit);
        ty += line_step;
    }
    if (d->line2[0] && ty + line_step <= cy + ch - 4) {
        DrawColor c2 = (d->line3[0] || (!d->is_warn && !d->is_sf_accent && d->line2[0] == '+')) ? th->ok : th->text_dim;
        ui_fit_ellipsis_px(app, FONT_REGULAR, base_fpx, d->line2, (f32)(cclip.w - 4), -1.0f, -1.0f, 0, fit, (i32)sizeof(fit));
        app_text(app, (f32)(cx + 16), (f32)ty, cclip, c2, 0, "%s", fit);
        ty += line_step;
    }
    if (d->line3[0] && ty + line_step <= cy + ch - 4) {
        ui_fit_ellipsis_px(app, FONT_REGULAR, base_fpx, d->line3, (f32)(cclip.w - 4), -1.0f, -1.0f, 0, fit, (i32)sizeof(fit));
        app_text(app, (f32)(cx + 16), (f32)ty, cclip, th->text_dim, 0, "%s", fit);
    }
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
    if (!d || bounds.w <= 20 || bounds.h <= 10) return;
    const UITheme *th = ui_theme();

    f32 pad_x = 10.0f;
    f32 bar_x = (f32)bounds.x + pad_x;
    f32 bar_w = Max(16.0f, (f32)bounds.w - pad_x * 2.0f);
    f32 bar_h = 8.0f;
    /* Upper lane: sharp seek rail + bright vertical playhead line. Lower lane: pin-head crop handles. */
    f32 bar_y = (f32)bounds.y + Max(4.0f, (f32)(bounds.h - 24) * 0.5f);

    /* Base track rail (zero rounding — razor-sharp edges) */
    app_rect(app, bar_x, bar_y, bar_w, bar_h, th->sunken_bg);

    if (!d->has_track || d->duration <= 0.01f) {
        AppRect *border = app_rect(app, bar_x, bar_y, bar_w, bar_h, th->border);
        border->border = 1.0f;
        /* Sharp vertical playhead line flush with rail inner height when idle. */
        app_rect(app, bar_x + 1.0f, bar_y + 1.0f, 2.0f, bar_h - 2.0f, th->text_dim);
        return;
    }

    f32 dur = d->duration;
    f32 cs = Clamp(0.0f, d->crop_start, dur);
    f32 ce = (d->crop_end > cs + 0.05f && d->crop_end < dur - 0.02f) ? d->crop_end : dur;
    f32 pos = Clamp(cs, d->position, ce);

    f32 x_cs = bar_x + (cs / dur) * bar_w;
    f32 x_ce = bar_x + (ce / dur) * bar_w;
    f32 x_pos = bar_x + (pos / dur) * bar_w;

    /* Active uncropped region */
    if (x_ce > x_cs + 1.0f) {
        DrawColor active_bg = th->is_light ? draw_color(224, 226, 232, 255) : th->control_bg;
        app_rect(app, x_cs, bar_y, x_ce - x_cs, bar_h, active_bg);
    }

    /* Played progress fill inside active region */
    if (x_pos > x_cs + 0.5f) {
        app_rect(app, x_cs, bar_y, x_pos - x_cs, bar_h, th->accent_fill);
    }

    /* Grayed-out cropped slices (head & tail) with crisp hatch ticks */
    DrawColor cut_bg = th->is_light ? draw_color(210, 206, 198, 235) : draw_color(22, 24, 28, 235);
    DrawColor cut_tick = draw_color(th->text_dim.r, th->text_dim.g, th->text_dim.b,
                                    th->is_light ? 130 : 145);
    if (x_cs > bar_x + 1.0f) {
        app_rect(app, bar_x, bar_y, x_cs - bar_x, bar_h, cut_bg);
        for (f32 tx = bar_x + 4.0f; tx < x_cs - 2.0f; tx += 7.0f) {
            app_rect(app, tx, bar_y + 1.5f, 2.0f, bar_h - 3.0f, cut_tick);
        }
    }
    if (x_ce < bar_x + bar_w - 1.0f) {
        f32 right_end = bar_x + bar_w;
        app_rect(app, x_ce, bar_y, right_end - x_ce, bar_h, cut_bg);
        for (f32 tx = x_ce + 4.0f; tx < right_end - 2.0f; tx += 7.0f) {
            app_rect(app, tx, bar_y + 1.5f, 2.0f, bar_h - 3.0f, cut_tick);
        }
    }

    /* Rail hairline */
    AppRect *border = app_rect(app, bar_x, bar_y, bar_w, bar_h, th->border);
    border->border = 1.0f;

    /* Offset draggable Start & End crop pins cleanly below the scrubber rail:
     * Circle base + sharp tangent triangle top + thin needle line piercing all the way
     * through the bar to its top edge (bar_y) without protruding past it. */
    b32 hot_start = (d->drag_mode == DRAG_CROP_START || d->hover_part == 2);
    b32 hot_end   = (d->drag_mode == DRAG_CROP_END   || d->hover_part == 3);
    DrawColor pin_idle = th->is_light ? th->text : draw_color(246, 248, 252, 248);
    DrawColor pin_hot  = th->warn;
    DrawColor cs_col = hot_start ? pin_hot : pin_idle;
    DrawColor ce_col = hot_end   ? pin_hot : pin_idle;

    i32 pin_y_center = (i32)(bar_y + bar_h + 9.0f + 0.5f);
    f32 pin_tip_y = (f32)pin_y_center - 5.0f;

    /* Start crop pin (snapped to exact integer pixel column so 1px needle & icon apex align 1:1) */
    i32 ix_cs = (i32)(x_cs + 0.5f);
    if (hot_start) {
        app_rect(app, (f32)(ix_cs - 1), bar_y, 3.0f, pin_tip_y - bar_y,
                 draw_color(cs_col.r, cs_col.g, cs_col.b, 85));
    }
    app_rect(app, (f32)ix_cs, bar_y, 1.0f, pin_tip_y - bar_y, cs_col);
    app_icon(app, UI_ICON_PIN_UP, draw_rect(ix_cs - 10, pin_y_center - 10, 20, 20), cs_col);

    /* End crop pin */
    i32 ix_ce = (i32)(x_ce + 0.5f);
    if (hot_end) {
        app_rect(app, (f32)(ix_ce - 1), bar_y, 3.0f, pin_tip_y - bar_y,
                 draw_color(ce_col.r, ce_col.g, ce_col.b, 85));
    }
    app_rect(app, (f32)ix_ce, bar_y, 1.0f, pin_tip_y - bar_y, ce_col);
    app_icon(app, UI_ICON_PIN_UP, draw_rect(ix_ce - 10, pin_y_center - 10, 20, 20), ce_col);

    /* Single sharp bright vertical playhead line flush with rail inner height (no knob) */
    b32 hot_scrub = (d->drag_mode == DRAG_SCRUB || d->hover_part == 1);
    f32 lw = hot_scrub ? 3.0f : 2.0f;
    f32 lx = Clamp(bar_x + 1.0f, x_pos - lw * 0.5f, Max(bar_x + 1.0f, bar_x + bar_w - 1.0f - lw));
    DrawColor line_col = hot_scrub ? th->focus_border : th->text;
    app_rect(app, lx, bar_y + 1.0f, lw, bar_h - 2.0f, line_col);
}

/* ---- Blick-Style Frequency-Tinted Peak + RMS Audio Strength Graph Popover ---- */
typedef struct {
    f32 duration;
    f32 position;
    f32 crop_start;
    f32 crop_end;
    i32 drag_mode;
    i32 hover_part;
    b32 wave_ready;
    i32 lang_idx;
    u8  thresh_u8;
    u8  peak[MEDIA_WAVE_BINS];
    u8  rms[MEDIA_WAVE_BINS];
    u8  freq[MEDIA_WAVE_BINS];
} WavePopoverData;

/* Restrained Tufte Oklab spectral tint: bass (warm amber) -> mid (teal-slate) -> treble (cool ice-blue). */
internal DrawColor mp_wave_freq_color(f32 L, u8 freq, u8 alpha) {
    f32 t = (f32)freq / 255.0f;
    f32 a, b;
    if (t < 0.5f) {
        f32 u = t * 2.0f;
        a = 0.062f + (-0.036f - 0.062f) * u;
        b = 0.052f + (-0.014f - 0.052f) * u;
    } else {
        f32 u = (t - 0.5f) * 2.0f;
        a = -0.036f + (-0.022f - (-0.036f)) * u;
        b = -0.014f + (-0.088f - (-0.014f)) * u;
    }
    return mp_oklab(L, a, b, alpha);
}

internal void mp_draw_wave_popover(App *app, DrawRect bounds, void *raw) {
    const WavePopoverData *d = (const WavePopoverData *)raw;
    if (!d || bounds.w <= 40 || bounds.h <= 24 || d->duration <= 0.01f) return;
    const UITheme *th = ui_theme();

    f32 bx = (f32)bounds.x;
    f32 by = (f32)bounds.y;
    f32 bw = (f32)bounds.w;
    f32 bh = (f32)bounds.h;

    /* Calm neutral backdrop + crisp 1px hairline border (no decorative chrome). */
    AppRect *bg = app_rect(app, bx, by, bw, bh, th->popup_bg);
    bg->radii[0] = bg->radii[1] = bg->radii[2] = bg->radii[3] = 4.0f;
    AppRect *bd = app_rect(app, bx, by, bw, bh, th->popup_border);
    bd->border = 1.0f;
    bd->radii[0] = bd->radii[1] = bd->radii[2] = bd->radii[3] = 4.0f;

    /* Plot region aligned 1:1 horizontally with scrubber rail below (pad_x = 10px). */
    f32 fpx = app->text.size > 0.0f ? app->text.size : 14.0f;
    f32 hdr_h = Max(20.0f, fpx + 6.0f);
    f32 plot_x = bx + 10.0f;
    f32 plot_w = Max(16.0f, bw - 20.0f);
    f32 plot_top = by + hdr_h;
    f32 plot_bot = by + bh - 6.0f;
    f32 plot_h = Max(12.0f, plot_bot - plot_top);

    f32 dur = d->duration;
    f32 cs = Clamp(0.0f, d->crop_start, dur);
    f32 ce = (d->crop_end > cs + 0.05f && d->crop_end < dur - 0.02f) ? d->crop_end : dur;
    f32 pos = Clamp(cs, d->position, ce);

    f32 x_cs  = plot_x + (cs / dur) * plot_w;
    f32 x_ce  = plot_x + (ce / dur) * plot_w;
    f32 x_pos = plot_x + (pos / dur) * plot_w;

    /* Subtle cropped-slice background shading (layering & separation without heavy boxes). */
    DrawColor cut_shade = th->is_light ? draw_color(40, 36, 30, 36) : draw_color(0, 0, 0, 125);
    if (x_cs > plot_x + 1.0f) {
        app_rect(app, plot_x, plot_top, x_cs - plot_x, plot_h, cut_shade);
    }
    if (x_ce < plot_x + plot_w - 1.0f) {
        app_rect(app, x_ce, plot_top, (plot_x + plot_w) - x_ce, plot_h, cut_shade);
    }

    /* Whisper-subtle baseline + proportional auto-crop deadspace floor hairline. */
    app_rect(app, plot_x, plot_bot - 1.0f, plot_w, 1.0f,
             draw_color(th->border.r, th->border.g, th->border.b, 140));
    if (d->thresh_u8 > 0u) {
        f32 thresh_y = plot_bot - ((f32)d->thresh_u8 / 255.0f) * plot_h;
        app_rect(app, plot_x, thresh_y, plot_w, 1.0f,
                 draw_color(th->text_dim.r, th->text_dim.g, th->text_dim.b, 72));
    }

    /* Blick-style dual-layer Peak (outer transient crest) + RMS (inner loudness core), frequency-tinted.
     * Snap every column cleanly to integer pixel edges (zero subpixel moire gaps at wide resolutions). */
    if (d->wave_ready) {
        DrawColor cut_pk  = draw_color(th->text_dim.r, th->text_dim.g, th->text_dim.b,
                                       th->is_light ? 90 : 96);
        DrawColor cut_rms = draw_color(th->text_dim.r, th->text_dim.g, th->text_dim.b,
                                       th->is_light ? 130 : 148);
        i32 px_x0 = (i32)(plot_x + 0.5f);
        i32 px_w  = Max(1, (i32)(plot_w + 0.5f));
        /* Keep <= 900 flush pixel columns (single GL batch even at 4K) while matching 1px density up to 900px. */
        i32 cols = Min(px_w, 900);
        for (i32 c = 0; c < cols; ++c) {
            i32 ix0 = px_x0 + (c * px_w) / cols;
            i32 ix1 = px_x0 + ((c + 1) * px_w) / cols;
            if (ix1 <= ix0) continue;

            f32 pk = 0.0f;
            f32 rm = 0.0f;
            u8  fq = 128u;
            i32 b0 = (c * MEDIA_WAVE_BINS) / cols;
            i32 b1 = ((c + 1) * MEDIA_WAVE_BINS) / cols;
            if (b1 > b0) {
                /* Downsample bin range: preserve transient max peak, average RMS, peak-weighted frequency. */
                f32 rm_sum = 0.0f;
                f32 fq_wsum = 0.0f;
                f32 fq_wtot = 0.0f;
                for (i32 b = b0; b < b1; ++b) {
                    f32 bpk = (f32)d->peak[b] / 255.0f;
                    f32 brm = (f32)d->rms[b] / 255.0f;
                    if (bpk > pk) pk = bpk;
                    rm_sum += brm;
                    f32 wt = bpk + 0.02f;
                    fq_wsum += (f32)d->freq[b] * wt;
                    fq_wtot += wt;
                }
                rm = rm_sum / (f32)(b1 - b0);
                fq = (u8)Clamp(0.0f, fq_wtot > 0.0f ? (fq_wsum / fq_wtot + 0.5f) : 128.0f, 255.0f);
            } else {
                /* Upsample smoothly via linear interpolation between adjacent bins. */
                f32 bf = ((f32)c + 0.5f) * (f32)(MEDIA_WAVE_BINS - 1) / (f32)Max(1, cols);
                i32 i0 = Clamp(0, (i32)bf, MEDIA_WAVE_BINS - 1);
                i32 i1 = Min(i0 + 1, MEDIA_WAVE_BINS - 1);
                f32 frac = bf - (f32)i0;
                pk = ((f32)d->peak[i0] * (1.0f - frac) + (f32)d->peak[i1] * frac) / 255.0f;
                rm = ((f32)d->rms[i0]  * (1.0f - frac) + (f32)d->rms[i1]  * frac) / 255.0f;
                fq = (u8)Clamp(0.0f, (f32)d->freq[i0] * (1.0f - frac) + (f32)d->freq[i1] * frac + 0.5f, 255.0f);
            }
            if (pk <= 0.005f) continue;

            f32 x0 = (f32)ix0;
            f32 w  = (f32)(ix1 - ix0);
            f32 hp = Max(1.0f, pk * plot_h);
            f32 hr = rm > 0.005f ? Max(1.0f, rm * plot_h) : 0.0f;
            f32 xc = x0 + w * 0.5f;
            b32 in_cut = (xc < x_cs || xc > x_ce);
            b32 played = (!in_cut && xc <= x_pos);

            f32 pk_L  = th->is_light ? (played ? 0.52f : 0.66f) : (played ? 0.66f : 0.54f);
            f32 rms_L = th->is_light ? (played ? 0.40f : 0.56f) : (played ? 0.78f : 0.65f);
            DrawColor pk_col = in_cut ? cut_pk
                             : mp_wave_freq_color(pk_L, fq, played ? 168 : 124);
            app_rect(app, x0, plot_bot - hp, w, hp, pk_col);

            if (hr > 0.0f) {
                DrawColor rms_col = in_cut ? cut_rms
                                  : mp_wave_freq_color(rms_L, fq, played ? 248 : 220);
                app_rect(app, x0, plot_bot - hr, w, hr, rms_col);
            }
        }
    } else {
        app_text(app, plot_x + 4.0f, plot_top + Max(0.0f, (plot_h - fpx * 1.16f) * 0.5f),
                 bounds, th->text_dim, 0, "%s", mp_tr(d->lang_idx, MP_STR_WAVE_ANALYZING));
    }

    /* Crisp vertical hairlines aligned 1:1 with scrubber handles & playhead below. */
    DrawColor trim_col = th->warn;
    if (cs > 0.01f || d->drag_mode == DRAG_CROP_START || d->hover_part == 2) {
        app_rect(app, x_cs - 0.75f, plot_top, 1.5f, plot_h, trim_col);
    }
    if (ce < dur - 0.02f || d->drag_mode == DRAG_CROP_END || d->hover_part == 3) {
        app_rect(app, x_ce - 0.75f, plot_top, 1.5f, plot_h, trim_col);
    }
    app_rect(app, x_pos - 0.75f, plot_top, 1.5f, plot_h, th->text);

    /* Direct, non-overlapping top readout strip (pure data, zero instructional text). */
    char p_s[20], d_s[20], cs_s[20], ce_s[20], act_s[20];
    mp_format_time_tenths((f64)pos, p_s, sizeof(p_s));
    mp_format_time_tenths((f64)dur, d_s, sizeof(d_s));
    mp_format_time_tenths((f64)cs, cs_s, sizeof(cs_s));
    mp_format_time_tenths((f64)ce, ce_s, sizeof(ce_s));
    mp_format_time_tenths((f64)Max(0.0f, ce - cs), act_s, sizeof(act_s));

    b32 cropped = (cs > 0.01f || ce < dur - 0.02f);
    char info[128];
    if (d->drag_mode == DRAG_SCRUB) {
        if (cropped) {
            cstr_fmt(info, sizeof(info), "%s / %s  (%s \xe2\x80\x93 %s)",
                     p_s, d_s, cs_s, ce_s);
        } else {
            cstr_fmt(info, sizeof(info), "%s / %s", p_s, d_s);
        }
    } else if (cropped) {
        cstr_fmt(info, sizeof(info), mp_tr(d->lang_idx, MP_STR_WAVE_CROP_RANGE),
                 cs_s, ce_s, act_s);
    } else {
        cstr_fmt(info, sizeof(info), mp_tr(d->lang_idx, MP_STR_WAVE_FULL_TRACK), d_s);
    }

    const char *right_lbl = "-42 dB";
    f32 info_w = ui_measure_text_px(app, FONT_MONO, fpx, info, -1);
    f32 right_w = ui_measure_text_px(app, FONT_REGULAR, fpx, right_lbl, -1);
    b32 show_right = (info_w + 16.0f + right_w <= plot_w);
    f32 info_y = by + Max(2.0f, (hdr_h - fpx * 1.24f) * 0.5f);
    f32 right_y = by + Max(2.0f, (hdr_h - fpx * 1.16f) * 0.5f);

    DrawRect info_clip = draw_rect((i32)plot_x, bounds.y,
                                   (i32)Max(8.0f, show_right ? (plot_w - right_w - 12.0f) : plot_w),
                                   (i32)hdr_h);
    app_text(app, plot_x, info_y, info_clip, th->text_muted, UI_MONO, "%s", info);

    if (show_right) {
        DrawRect r_clip = draw_rect((i32)(plot_x + plot_w - right_w - 2.0f), bounds.y,
                                    (i32)(right_w + 4.0f), (i32)hdr_h);
        app_text(app, plot_x + plot_w - right_w, right_y, r_clip, th->text_dim, 0, "%s", right_lbl);
    }
}

/* Custom vertical splitter line with subtle grab grip */
internal void mp_draw_splitter(App *app, DrawRect bounds, void *raw) {
    i32 hot = raw ? *(const i32 *)raw : 0;
    const UITheme *th = ui_theme();
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, th->canvas_bg);
    f32 cx = (f32)bounds.x + (f32)bounds.w * 0.5f;
    DrawColor line = hot ? th->focus_border : th->seam;
    app_rect(app, cx - (hot ? 1.0f : 0.5f), (f32)bounds.y, hot ? 2.0f : 1.0f, (f32)bounds.h, line);
    if (hot) {
        f32 my = (f32)bounds.y + (f32)bounds.h * 0.5f;
        app_rect(app, cx - 1.5f, my - 14.0f, 3.0f, 28.0f, th->focus_border);
    }
}

/* Dedicated header column-split resize handle (1px hairline at rest, 2px focus glow on hover/drag). */
internal void mp_draw_col_divider(App *app, DrawRect bounds, void *raw) {
    i32 hot = raw ? *(const i32 *)raw : 0;
    const UITheme *th = ui_theme();
    f32 cx = (f32)bounds.x + (f32)bounds.w * 0.5f;
    if (hot) {
        app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h,
                 draw_color(th->focus_border.r, th->focus_border.g, th->focus_border.b, 36));
        app_rect(app, cx - 1.0f, (f32)bounds.y + 1.0f, 2.0f, Max(4.0f, (f32)bounds.h - 2.0f),
                 th->focus_border);
    } else {
        app_rect(app, cx - 0.5f, (f32)bounds.y + 4.0f, 1.0f, Max(4.0f, (f32)bounds.h - 8.0f),
                 draw_color(th->seam.r, th->seam.g, th->seam.b, 200));
    }
}

/* Ultra-subtle vertical column guide aligning list rows with header dividers. */
internal void mp_draw_col_guide(App *app, DrawRect bounds, void *raw) {
    i32 hot = raw ? *(const i32 *)raw : 0;
    const UITheme *th = ui_theme();
    f32 cx = (f32)bounds.x + (f32)bounds.w * 0.5f;
    DrawColor col = hot
        ? draw_color(th->focus_border.r, th->focus_border.g, th->focus_border.b, 130)
        : draw_color(th->seam.r, th->seam.g, th->seam.b, 85);
    app_rect(app, cx - 0.5f, (f32)bounds.y, 1.0f, (f32)bounds.h, col);
}

internal b32 mp_paint_rm_has(const AppState *st, i32 r) {
    if (st->paint_rm_start < 0 || st->paint_last_row < 0) return 0;
    i32 lo = Min(st->paint_rm_start, st->paint_last_row);
    i32 hi = Max(st->paint_rm_start, st->paint_last_row);
    return r >= lo && r <= hi;
}

internal void mp_commit_paint_remove(App *app, AppState *st, const MediaAPI *m, const MediaView *v) {
    if (st->paint_rm_start < 0 || st->paint_last_row < 0 || !m->playlist_remove_row) {
        st->paint_rm_start = -1;
        return;
    }
    i32 lo = Min(st->paint_rm_start, st->paint_last_row);
    i32 hi = Max(st->paint_rm_start, st->paint_last_row);
    if (m->undo_begin_group) m->undo_begin_group();
    b32 any = 0;
    for (i32 r = hi; r >= lo; --r) {
        i32 pidx = st->paint_rm_base + r;
        if (pidx >= 0 && (u32)pidx < v->playlist_count) {
            if (!any) {
                mp_record_media_undo(app, st);
                any = 1;
            }
            m->playlist_remove_row((u32)pidx);
        }
    }
    if (m->undo_end_group) m->undo_end_group();
    if (any) undo_commit(app);
    st->paint_rm_start = -1;
}

internal void mp_open_folder_modal(AppState *st, const MediaAPI *m, const MediaView *v) {
    st->col_menu_open = 0;
    st->modal = MODAL_FOLDER;
    st->modal_choice = 0;
    st->modal_scroll = 0;
    st->modal_focus_req = 1;
    if (v && v->music_dir[0]) {
        s8_copy_z(s8_from_cstr(v->music_dir), st->picker_path, sizeof(st->picker_path));
    } else {
        st->picker_path[0] = '\0';
    }
    s8_copy_z(s8_from_cstr(st->picker_path), st->last_browse_sent, sizeof(st->last_browse_sent));
    if (m && m->browse_dir) m->browse_dir(st->picker_path);
}

internal void mp_open_palette_modal(AppState *st) {
    st->col_menu_open = 0;
    st->modal = MODAL_PALETTE;
    st->modal_choice = 0;
    st->modal_scroll = 0;
    st->modal_focus_req = 1;
    st->palette_query[0] = '\0';
}

internal void mp_open_soundfonts_modal(AppState *st, const MediaAPI *m) {
    st->col_menu_open = 0;
    st->modal = MODAL_SOUNDFONTS;
    st->modal_choice = 0;
    st->sf_modal_scroll = 0;
    st->sf_modal_choice = 0;
    st->sf_def_preview = -1;
    st->sf_filter_buf[0] = '\0';
    st->sf_filter_focus_req = 0;
    st->modal_focus_req = 0;
    if (m && m->soundfont_rescan) m->soundfont_rescan();
}

internal void mp_open_sf_picker_modal(AppState *st, const MediaAPI *m, const MediaView *v,
                                      i32 return_modal, b32 set_as_default) {
    st->col_menu_open = 0;
    st->modal = MODAL_SF_PICKER;
    st->sf_picker_return_modal = return_modal;
    st->sf_picker_set_default = set_as_default ? 1 : 0;
    st->modal_choice = 0;
    st->modal_scroll = 0;
    st->modal_focus_req = 1;
    if (v && v->music_dir[0]) {
        s8_copy_z(s8_from_cstr(v->music_dir), st->picker_path, sizeof(st->picker_path));
    } else {
        st->picker_path[0] = '\0';
    }
    s8_copy_z(s8_from_cstr(st->picker_path), st->last_browse_sent, sizeof(st->last_browse_sent));
    if (m && m->browse_files) {
        m->browse_files(st->picker_path, MEDIA_BROWSE_SOUNDFONT);
    } else if (m && m->browse_dir) {
        m->browse_dir(st->picker_path);
    }
}

internal void mp_parent_dir(char *path, usize cap) {
    usize n = (usize)cstr_len(path);
    for (usize i = 0; i < n; ++i) {
        if (path[i] == '\\') path[i] = '/';
    }
    while (n > 1 && path[n - 1] == '/') {
        if (n == 3 && path[1] == ':') return;
        path[--n] = '\0';
    }
    const char *sl = cstr_find_last_char(path, '/');
    if (!sl) {
        if (n >= 2 && path[1] == ':') {
            path[2] = '/';
            path[3] = '\0';
        } else {
            s8_copy_z(s8_lit("/"), path, cap);
        }
    } else if (sl == path) {
        path[1] = '\0';
    } else if ((usize)(sl - path) == 2 && path[1] == ':') {
        path[3] = '\0';
    } else {
        usize d = (usize)(sl - path);
        path[d] = '\0';
    }
}

internal void mp_toggle_shuffle(App *app, AppState *st, const MediaAPI *m) {
    undo_push(app, &st->shuffle, sizeof(st->shuffle));
    st->shuffle = !st->shuffle;
    st->last_shuffle = st->shuffle;
    undo_commit(app);
    if (m->set_shuffle) m->set_shuffle(st->shuffle);
}

internal void mp_cycle_loop(App *app, AppState *st, const MediaAPI *m) {
    undo_push(app, &st->loop_mode, sizeof(st->loop_mode));
    st->loop_mode = (st->loop_mode + 1) % 3;
    st->last_loop_mode = st->loop_mode;
    undo_commit(app);
    if (m->set_loop) m->set_loop((u32)st->loop_mode);
}

internal void mp_toggle_mute(App *app, AppState *st, const MediaAPI *m) {
    undo_push(app, &st->muted, sizeof(st->muted));
    st->muted = !st->muted;
    st->last_muted = st->muted;
    undo_commit(app);
    if (m->set_volume) m->set_volume(st->volume, st->muted);
}

internal void mp_set_sort(App *app, AppState *st, const MediaAPI *m,
                          i32 col, i32 desc, b32 toggle_same, i32 set_date_mode) {
    if (set_date_mode >= 0) undo_push(app, &st->date_mode, sizeof(st->date_mode));
    undo_push(app, &st->sort_col, sizeof(st->sort_col));
    undo_push(app, &st->sort_desc, sizeof(st->sort_desc));
    if (set_date_mode >= 0) st->date_mode = set_date_mode;
    if (toggle_same && st->sort_col == col) {
        st->sort_desc = !st->sort_desc;
    } else {
        st->sort_col = col;
        st->sort_desc = desc;
    }
    undo_commit(app);
    if (m->set_sort) m->set_sort((u32)st->sort_col, st->sort_desc);
}

enum { OPT_POS = 1u, OPT_CROP = 2u };

internal void mp_opt_pos(AppState *st, const MediaView *v, f32 pos) {
    st->opt_view_rev = v->revision;
    st->opt_pos = Max(0.0f, pos);
    st->opt_mask |= OPT_POS;
}

internal void mp_opt_crop(AppState *st, const MediaView *v, f32 cs, f32 ce) {
    st->opt_view_rev = v->revision;
    st->opt_crop_start = Max(0.0f, cs);
    st->opt_crop_end = Max(0.0f, ce);
    st->opt_mask |= OPT_CROP;
}

internal void mp_effective_playhead(const AppState *st, const MediaView *v,
                                    f32 *out_cs, f32 *out_ce, f32 *out_eff_end,
                                    f32 *out_pos, b32 *out_cropped) {
    f32 dur = v->duration_sec;
    f32 cs = (st->drag_mode == DRAG_CROP_START || st->drag_mode == DRAG_CROP_END)
           ? st->crop_preview_start
           : ((st->opt_mask & OPT_CROP) ? st->opt_crop_start : v->crop_start_sec);
    f32 ce = (st->drag_mode == DRAG_CROP_START || st->drag_mode == DRAG_CROP_END)
           ? st->crop_preview_end
           : ((st->opt_mask & OPT_CROP) ? st->opt_crop_end : v->crop_end_sec);
    f32 pos = (st->drag_mode == DRAG_SCRUB)
            ? st->scrub_preview_sec
            : ((st->opt_mask & OPT_POS) ? st->opt_pos : v->position_sec);
    f32 eff_end = (ce > cs + 0.05f && ce < dur - 0.02f) ? ce : dur;
    if (out_cs) *out_cs = cs;
    if (out_ce) *out_ce = ce;
    if (out_eff_end) *out_eff_end = eff_end;
    if (out_pos) *out_pos = pos;
    if (out_cropped) *out_cropped = v->has_track && (cs > 0.01f || (ce > 0.05f && ce < dur - 0.02f));
}

/* ---- Declarative Context, Actions & YouTube-Style Keymap (Shared include/keymap.h) ---- */
enum {
    MP_CTX_GLOBAL        = (1u << 0),
    MP_CTX_MODAL         = (1u << 1),
    MP_CTX_POPUP         = (1u << 2),
    MP_CTX_TEXT_INPUT    = (1u << 3),
    MP_CTX_LIST_LIBRARY  = (1u << 4),
    MP_CTX_LIST_PLAYLIST = (1u << 5),
    MP_CTX_HELP_OPEN     = (1u << 6),
};

typedef enum {
    MP_ACT_NONE = 0,
    MP_ACT_OPEN_FOLDER,
    MP_ACT_COMMAND_PALETTE,
    MP_ACT_FOCUS_FILTER,
    MP_ACT_RESCAN,
    MP_ACT_PLAY_PAUSE,
    MP_ACT_SEEK_REL,
    MP_ACT_SEEK_PCT,
    MP_ACT_VOL_STEP,
    MP_ACT_NEXT_TRACK,
    MP_ACT_PREV_TRACK,
    MP_ACT_SHUFFLE,
    MP_ACT_LOOP,
    MP_ACT_MUTE,
    MP_ACT_NORMALIZE,
    MP_ACT_AUTOPLAY,
    MP_ACT_CROP_IN,
    MP_ACT_CROP_OUT,
    MP_ACT_CROP_CLEAR,
    MP_ACT_CROP_AUTO,
    MP_ACT_PL_CLEAR,
    MP_ACT_PRUNE_MISSING,
    MP_ACT_SORT_ADDED,
    MP_ACT_SORT_MOD,
    MP_ACT_SORT_NAME,
    MP_ACT_SORT_TAG_NAME,
    MP_ACT_SORT_LEN,
    MP_ACT_SORT_ARTIST,
    MP_ACT_SORT_ALBUM,
    MP_ACT_SORT_TITLE,
    MP_ACT_SORT_GENRE,
    MP_ACT_SORT_YEAR,
    MP_ACT_COL_PROFILE,
    MP_ACT_LIST_HOME,
    MP_ACT_LIST_END,
    MP_ACT_LIST_PAGE_UP,
    MP_ACT_LIST_PAGE_DOWN,
    MP_ACT_OPEN_UPDATER,
    MP_ACT_OPEN_SOUNDFONTS,
    MP_ACT_ADD_SOUNDFONT,
    MP_ACT_OPEN_HELP,
    MP_ACT_OPEN_OPTIONS,
} MpActionId;

#define MP_FORBID_BARE (MP_CTX_MODAL | MP_CTX_POPUP | MP_CTX_TEXT_INPUT)

static const KeymapBinding MP_KEYMAP[] = {
    /* Global modals & search */
    { KM_KEY('o', MODIFIER_CTRL, 0),            MP_CTX_GLOBAL, 0,                             MP_ACT_OPEN_FOLDER,     0, 0 },
    { KM_KEY('p', MODIFIER_CTRL, 0),            MP_CTX_GLOBAL, 0,                             MP_ACT_COMMAND_PALETTE, 0, 0 },
    { KM_KEY('f', MODIFIER_CTRL, 0),            MP_CTX_GLOBAL, MP_CTX_MODAL | MP_CTX_POPUP,   MP_ACT_FOCUS_FILTER,    0, 0 },
    { KM_KEY('/', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_FOCUS_FILTER,    0, 0 },
    { KM_KEY(KEY_F1, 0, 0),                     MP_CTX_GLOBAL,    0,                             MP_ACT_OPEN_HELP,       0, 0 },
    { KM_KEY('/', MODIFIER_SHIFT, 0),           MP_CTX_GLOBAL,    MP_FORBID_BARE,                MP_ACT_OPEN_HELP,       0, 0 },
    { KM_KEY('?', 0, 0),                        MP_CTX_GLOBAL,    MP_FORBID_BARE,                MP_ACT_OPEN_HELP,       0, 0 },
    { KM_KEY('?', MODIFIER_SHIFT, 0),           MP_CTX_GLOBAL,    MP_FORBID_BARE,                MP_ACT_OPEN_HELP,       0, 0 },
    { KM_KEY('/', MODIFIER_SHIFT, 0),           MP_CTX_HELP_OPEN, 0,                             MP_ACT_OPEN_HELP,       0, 0 },
    { KM_KEY('?', 0, 0),                        MP_CTX_HELP_OPEN, 0,                             MP_ACT_OPEN_HELP,       0, 0 },
    { KM_KEY('?', MODIFIER_SHIFT, 0),           MP_CTX_HELP_OPEN, 0,                             MP_ACT_OPEN_HELP,       0, 0 },

    /* Hardware media keys & OS taskbar thumbnail Prev/Play/Next buttons (always active) */
    { KM_KEY(KEY_MEDIA_PLAY_PAUSE, 0, 0),       MP_CTX_GLOBAL, 0,                             MP_ACT_PLAY_PAUSE,      0, 0 },
    { KM_KEY(KEY_MEDIA_NEXT, 0, 0),             MP_CTX_GLOBAL, 0,                             MP_ACT_NEXT_TRACK,      0, 0 },
    { KM_KEY(KEY_MEDIA_PREV, 0, 0),             MP_CTX_GLOBAL, 0,                             MP_ACT_PREV_TRACK,      0, 0 },

    /* YouTube-style playback & transport controls */
    { KM_KEY(KEY_SPACE, 0, 0),                  MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_PLAY_PAUSE,      0, 0 },
    { KM_KEY('k', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_PLAY_PAUSE,      0, 0 },
    { KM_KEY('j', 0, 1),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_REL,        0, -10 },
    { KM_KEY('l', 0, 1),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_REL,        0, +10 },
    { KM_KEY(KEY_LEFT, 0, 1),                   MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_REL,        0, -5 },
    { KM_KEY(KEY_RIGHT, 0, 1),                  MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_REL,        0, +5 },
    { KM_KEY(KEY_UP, 0, 1),                     MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_VOL_STEP,        0, +5 },
    { KM_KEY(KEY_DOWN, 0, 1),                   MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_VOL_STEP,        0, -5 },
    { KM_KEY('m', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_MUTE,            0, 0 },
    { KM_KEY('n', MODIFIER_SHIFT, 0),           MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_NEXT_TRACK,      0, 0 },
    { KM_KEY('p', MODIFIER_SHIFT, 0),           MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_PREV_TRACK,      0, 0 },
    { KM_KEY('0', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 0 },
    { KM_KEY('1', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 10 },
    { KM_KEY('2', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 20 },
    { KM_KEY('3', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 30 },
    { KM_KEY('4', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 40 },
    { KM_KEY('5', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 50 },
    { KM_KEY('6', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 60 },
    { KM_KEY('7', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 70 },
    { KM_KEY('8', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 80 },
    { KM_KEY('9', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 90 },

    /* Mode & non-destructive crop shortcuts */
    { KM_KEY('r', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_LOOP,            0, 0 },
    { KM_KEY('s', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SHUFFLE,         0, 0 },
    { KM_KEY('i', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_CROP_IN,         0, 0 },
    { KM_KEY('o', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_CROP_OUT,        0, 0 },

    /* Long-list navigation (routes to active/hovered list: Library or Playlist) */
    { KM_KEY(KEY_HOME, 0, 0),                   MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_LIST_HOME,       0, 0 },
    { KM_KEY(KEY_END, 0, 0),                    MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_LIST_END,        0, 0 },
    { KM_KEY(KEY_PAGEUP, 0, 1),                 MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_LIST_PAGE_UP,    0, 0 },
    { KM_KEY(KEY_PAGEDOWN, 0, 1),               MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_LIST_PAGE_DOWN,  0, 0 },
};

internal void mp_format_shortcut(MpActionId action, char *out, i32 cap) {
    keymap_format_shortcut_table(MP_KEYMAP, (i32)(sizeof(MP_KEYMAP) / sizeof(MP_KEYMAP[0])),
                                 (i32)action, 0, out, cap);
}

typedef struct {
    i32 list_row_h;
    i32 lib_vis;
    f32 lib_max_px;
    i32 pl_vis;
    f32 pl_max_px;
    b32 *media_cmd_sent;
} MpActionEnv;

internal void mp_dispatch_action(App *app, AppState *st, const MediaAPI *m, const MediaView *v,
                                 MpActionId action, i32 arg, const MpActionEnv *env) {
    if (!app || !st || !m || !v || action == MP_ACT_NONE) return;
    f32 cur_cs = 0.0f, cur_ce = 0.0f, eff_end = 0.0f, cur_pos = 0.0f;
    b32 is_cropped = 0;
    mp_effective_playhead(st, v, &cur_cs, &cur_ce, &eff_end, &cur_pos, &is_cropped);
    (void)is_cropped;

    switch (action) {
        case MP_ACT_OPEN_FOLDER:
            if (st->modal == MODAL_FOLDER) {
                st->modal = MODAL_NONE;
                ui_focus(app, NULL);
            } else if (m && m->open_native_picker) {
                m->open_native_picker(MEDIA_BROWSE_DIR, v->music_dir, 0, 0);
            } else {
                mp_open_folder_modal(st, m, v);
            }
            break;
        case MP_ACT_COMMAND_PALETTE:
            if (st->modal == MODAL_PALETTE) {
                st->modal = MODAL_NONE;
                ui_focus(app, NULL);
            } else {
                mp_open_palette_modal(st);
            }
            break;
        case MP_ACT_FOCUS_FILTER:
            st->filter_focus_req = 1;
            break;
        case MP_ACT_RESCAN:
            if (m->rescan) m->rescan();
            break;
        case MP_ACT_OPEN_UPDATER: {
            const UpdaterAPI *u = (app->host && app->host->updater) ? app->host->updater : NULL;
            const UpdaterView *uv = u ? u->view : NULL;
            st->modal = MODAL_UPDATER;
            if (uv) {
                s8_copy_z(s8_from_cstr(uv->feed_url), st->upd_url_buf, sizeof(st->upd_url_buf));
                s8_copy_z(s8_from_cstr(uv->access_token), st->upd_tok_buf, sizeof(st->upd_tok_buf));
                st->upd_url_loaded = 1;
            }
            if (u && u->check_now && uv && uv->configured && uv->auto_check &&
                (uv->state == UPDATER_IDLE || uv->state == UPDATER_UP_TO_DATE || uv->state == UPDATER_ERROR)) {
                u->check_now();
            }
        } break;
        case MP_ACT_OPEN_SOUNDFONTS:
            if (st->modal == MODAL_SOUNDFONTS) {
                st->modal = MODAL_NONE;
                ui_focus(app, NULL);
            } else {
                mp_open_soundfonts_modal(st, m);
            }
            break;
        case MP_ACT_ADD_SOUNDFONT: {
            b32 active_midi = (v->has_track && v->track_format == MEDIA_FMT_MIDI) ? 1 : 0;
            st->sf_picker_return_modal = MODAL_NONE;
            if (m && m->open_native_picker) {
                m->open_native_picker(MEDIA_BROWSE_SOUNDFONT, v->music_dir, active_midi, active_midi ? 0 : 1);
            } else {
                mp_open_sf_picker_modal(st, m, v, MODAL_NONE, active_midi ? 0 : 1);
            }
        } break;
        case MP_ACT_OPEN_HELP:
            if (st->modal == MODAL_HELP) {
                st->modal = MODAL_NONE;
                ui_focus(app, NULL);
            } else if (st->modal == MODAL_NONE) {
                st->col_menu_open = 0;
                st->modal = MODAL_HELP;
                ui_focus(app, NULL);
            }
            break;
        case MP_ACT_OPEN_OPTIONS:
            if (st->modal == MODAL_OPTIONS) {
                st->modal = MODAL_NONE;
                ui_focus(app, NULL);
            } else if (st->modal == MODAL_NONE) {
                st->col_menu_open = 0;
                st->modal = MODAL_OPTIONS;
                ui_focus(app, NULL);
            }
            break;
        case MP_ACT_PLAY_PAUSE:
            if (v->has_track) {
                mp_record_media_undo(app, st);
                if (m->set_paused) m->set_paused(v->playing ? 1 : 0);
                undo_commit(app);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
            } else if (v->playlist_count > 0 && m->play_playlist_row) {
                mp_record_media_undo(app, st);
                m->play_playlist_row(0);
                undo_commit(app);
                mp_opt_pos(st, v, 0.0f);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
            } else if (v->filtered_tracks > 0 && m->play_library_row) {
                mp_record_media_undo(app, st);
                m->play_library_row(0);
                undo_commit(app);
                mp_opt_pos(st, v, 0.0f);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
            }
            break;
        case MP_ACT_SEEK_REL:
            if (v->has_track && v->duration_sec > 0.01f && m->seek) {
                f32 next_p = Clamp(cur_cs, cur_pos + (f32)arg, eff_end);
                mp_record_media_undo(app, st);
                m->seek(next_p);
                undo_commit(app);
                mp_opt_pos(st, v, next_p);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
            }
            break;
        case MP_ACT_SEEK_PCT:
            if (v->has_track && v->duration_sec > 0.01f && m->seek) {
                f32 span = Max(0.0f, eff_end - cur_cs);
                f32 frac = Clamp(0.0f, (f32)arg / 100.0f, 0.99f);
                f32 next_p = Clamp(cur_cs, cur_cs + span * frac, eff_end);
                mp_record_media_undo(app, st);
                m->seek(next_p);
                undo_commit(app);
                mp_opt_pos(st, v, next_p);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
            }
            break;
        case MP_ACT_VOL_STEP: {
            f32 next_v = Clamp(0.0f, st->volume + (f32)arg / 100.0f, 1.0f);
            if (next_v != st->volume || (arg > 0 && st->muted)) {
                undo_push(app, &st->volume, sizeof(st->volume));
                undo_push(app, &st->muted, sizeof(st->muted));
                st->volume = next_v;
                if (arg > 0 && st->muted) st->muted = 0;
                st->last_volume = st->volume;
                st->last_muted = st->muted;
                undo_commit(app);
                if (m->set_volume) m->set_volume(st->volume, st->muted);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
            }
            break;
        }
        case MP_ACT_NEXT_TRACK:
            if (v->has_track) {
                mp_record_media_undo(app, st);
                if (m->to_end) m->to_end();
                undo_commit(app);
                mp_opt_pos(st, v, 0.0f);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
            }
            break;
        case MP_ACT_PREV_TRACK:
            if (v->has_track) {
                mp_record_media_undo(app, st);
                if (m->to_start) m->to_start();
                undo_commit(app);
                mp_opt_pos(st, v, cur_cs);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
            }
            break;
        case MP_ACT_SHUFFLE:
            mp_toggle_shuffle(app, st, m);
            break;
        case MP_ACT_LOOP:
            mp_cycle_loop(app, st, m);
            break;
        case MP_ACT_MUTE:
            mp_toggle_mute(app, st, m);
            break;
        case MP_ACT_NORMALIZE:
            undo_push(app, &st->normalize, sizeof(st->normalize));
            st->normalize = !st->normalize;
            st->last_normalize = st->normalize;
            undo_commit(app);
            if (m->set_normalize) m->set_normalize(st->normalize);
            break;
        case MP_ACT_AUTOPLAY:
            undo_push(app, &st->autoplay_on_launch, sizeof(st->autoplay_on_launch));
            st->autoplay_on_launch = !st->autoplay_on_launch;
            st->last_autoplay_on_launch = st->autoplay_on_launch;
            undo_commit(app);
            if (m->set_autoplay) m->set_autoplay(st->autoplay_on_launch);
            break;
        case MP_ACT_CROP_IN:
            if (v->has_track && m->set_crop) {
                mp_record_media_undo(app, st);
                m->set_crop(cur_pos, cur_ce, 1);
                mp_opt_crop(st, v, cur_pos, cur_ce);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
                undo_commit(app);
            }
            break;
        case MP_ACT_CROP_OUT:
            if (v->has_track && m->set_crop) {
                mp_record_media_undo(app, st);
                m->set_crop(cur_cs, cur_pos, 1);
                mp_opt_crop(st, v, cur_cs, cur_pos);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
                undo_commit(app);
            }
            break;
        case MP_ACT_CROP_CLEAR:
            if (v->has_track && m->clear_crop) {
                mp_record_media_undo(app, st);
                m->clear_crop();
                mp_opt_crop(st, v, 0.0f, 0.0f);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
                undo_commit(app);
            }
            break;
        case MP_ACT_CROP_AUTO:
            if (v->has_track && m->auto_crop) {
                mp_record_media_undo(app, st);
                m->auto_crop();
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
                undo_commit(app);
            }
            break;
        case MP_ACT_PL_CLEAR:
            if (v->playlist_count > 0 && m->playlist_clear) {
                mp_record_media_undo(app, st);
                m->playlist_clear();
                undo_commit(app);
            }
            break;
        case MP_ACT_PRUNE_MISSING:
            if (m->prune_missing && (v->missing_tracks > 0u || v->playlist_missing > 0u)) {
                mp_record_media_undo(app, st);
                m->prune_missing();
                undo_commit(app);
            }
            break;
        case MP_ACT_SORT_ADDED:
            mp_set_sort(app, st, m, MEDIA_SORT_CREATED, 1, 0, 0);
            break;
        case MP_ACT_SORT_MOD:
            mp_set_sort(app, st, m, MEDIA_SORT_MODIFIED, 1, 0, 1);
            break;
        case MP_ACT_SORT_NAME:
            mp_set_sort(app, st, m, MEDIA_SORT_NAME, 0, 0, -1);
            break;
        case MP_ACT_SORT_TAG_NAME:
            mp_set_sort(app, st, m, MEDIA_SORT_TAG_NAME, 0, 0, -1);
            break;
        case MP_ACT_SORT_LEN:
            mp_set_sort(app, st, m, MEDIA_SORT_LENGTH, 1, 0, -1);
            break;
        case MP_ACT_SORT_ARTIST:
            mp_set_sort(app, st, m, MEDIA_SORT_ARTIST, 0, 0, -1);
            break;
        case MP_ACT_SORT_ALBUM:
            mp_set_sort(app, st, m, MEDIA_SORT_ALBUM, 0, 0, -1);
            break;
        case MP_ACT_SORT_TITLE:
            mp_set_sort(app, st, m, MEDIA_SORT_TITLE, 0, 0, -1);
            break;
        case MP_ACT_SORT_GENRE:
            mp_set_sort(app, st, m, MEDIA_SORT_GENRE, 0, 0, -1);
            break;
        case MP_ACT_SORT_YEAR:
            mp_set_sort(app, st, m, MEDIA_SORT_YEAR, 1, 0, -1);
            break;
        case MP_ACT_COL_PROFILE: {
            i32 pidx = Clamp(0, arg, MP_PROFILE_COUNT - 1);
            u32 next_mask = MP_COL_PROFILES[pidx].mask;
            if (st->col_mask != next_mask) {
                undo_push(app, &st->col_mask, sizeof(st->col_mask));
                undo_push(app, &st->col_profile_idx, sizeof(st->col_profile_idx));
                st->col_mask = next_mask;
                st->last_col_mask = next_mask;
                st->col_profile_idx = pidx;
                st->col_profile_preview = pidx;
                undo_commit(app);
                if (m->set_columns) m->set_columns(st->col_mask, st->date_mode, st->custom_col_key);
            }
        } break;
        case MP_ACT_LIST_HOME:
        case MP_ACT_LIST_END:
        case MP_ACT_LIST_PAGE_UP:
        case MP_ACT_LIST_PAGE_DOWN:
            if (env && env->list_row_h > 0) {
                f32 *cur_px = (st->active_list == 1) ? &st->pl_scroll_px     : &st->lib_scroll_px;
                f32 *tgt_px = (st->active_list == 1) ? &st->pl_scroll_target : &st->lib_scroll_target;
                i32 vis     = (st->active_list == 1) ? env->pl_vis           : env->lib_vis;
                f32 max_px  = (st->active_list == 1) ? env->pl_max_px        : env->lib_max_px;
                f32 page_px = (f32)(Max(1, vis - 1) * env->list_row_h);
                f32 glide   = (f32)(5 * env->list_row_h);
                f32 dst     = *tgt_px;
                if (action == MP_ACT_LIST_HOME)           dst = 0.0f;
                else if (action == MP_ACT_LIST_END)       dst = max_px;
                else if (action == MP_ACT_LIST_PAGE_UP)   dst = *tgt_px - page_px;
                else if (action == MP_ACT_LIST_PAGE_DOWN) dst = *tgt_px + page_px;
                ui_scroll_jump_smooth(cur_px, tgt_px, dst, max_px, glide);
            }
            break;
        default:
            break;
    }
}

typedef struct {
    MpActionId action;
    i32 arg;
    const char *label;
    const char *extra_hint; /* optional non-keymap hint override (e.g. "0-9") */
} MpPaletteCmd;

/* Shared folder/SoundFont selection and scrolling; callers own Tab and activation. */
internal void mp_picker_list_scroll(App *app, AppState *st, UIWidget *pbox, i32 count, i32 max_rows) {
    b32 pbox_focused = ui_is_focused(app, pbox);
    if (count > 0) {
        b32 kb_moved = 0;
        if (key_down_or_repeat(&app->input, KEY_DOWN)) {
            st->modal_choice = (st->modal_choice + 1) % count;
            kb_moved = 1;
        }
        if (key_down_or_repeat(&app->input, KEY_UP)) {
            st->modal_choice = (st->modal_choice + count - 1) % count;
            kb_moved = 1;
        }
        if (key_down_or_repeat(&app->input, KEY_PAGEDOWN)) {
            st->modal_choice = Min(count - 1, st->modal_choice + Max(1, max_rows - 1));
            kb_moved = 1;
        }
        if (key_down_or_repeat(&app->input, KEY_PAGEUP)) {
            st->modal_choice = Max(0, st->modal_choice - Max(1, max_rows - 1));
            kb_moved = 1;
        }
        if (!pbox_focused && key_went_down(&app->input, KEY_HOME)) {
            st->modal_choice = 0;
            kb_moved = 1;
        }
        if (!pbox_focused && key_went_down(&app->input, KEY_END)) {
            st->modal_choice = count - 1;
            kb_moved = 1;
        }
        st->modal_choice = Clamp(0, st->modal_choice, count - 1);
        if (kb_moved) {
            if (st->modal_choice < st->modal_scroll) st->modal_scroll = st->modal_choice;
            if (st->modal_choice >= st->modal_scroll + max_rows) st->modal_scroll = st->modal_choice - max_rows + 1;
        }
        st->modal_scroll = Clamp(0, st->modal_scroll, Max(0, count - max_rows));
    } else {
        st->modal_choice = 0;
        st->modal_scroll = 0;
    }
    if (app->input.wheel_y != 0.0f && count > max_rows) {
        f32 lines = get_scroll_lines(&app->input, max_rows);
        st->modal_scroll = Clamp(0, st->modal_scroll - (i32)(app->input.wheel_y * lines), count - max_rows);
    }
}

internal void mp_draw_folder_modal(App *app, AppState *st, const MediaAPI *m, const MediaView *v) {
    const UITheme *th = ui_theme();
    ui_push_font_px(app, 14.0f);
    f32 fpx = 14.0f;
    i32 m_ctrl_h = 26;
    i32 m_row_h  = 24;
    i32 m_meta_h = 20;
    i32 cancel_w = Max(64, (i32)(ui_measure_text_px(app, FONT_REGULAR, fpx, mp_t(st, MP_STR_BTN_CANCEL), -1) + 20.0f));
    i32 open_w   = Max(64, (i32)(ui_measure_text_px(app, FONT_REGULAR, fpx, mp_t(st, MP_STR_BTN_OPEN), -1) + 20.0f));

    i32 sw = Max(480, app->input.screen_w);
    i32 sh = Max(360, app->input.screen_h);
    i32 fw = Clamp(360, sw - 40, 560);
    i32 chrome_h = 37 + 24 + m_ctrl_h + m_ctrl_h + m_meta_h + 24;
    i32 max_rows = Clamp(3, (sh - chrome_h - 60) / m_row_h, 12);
    i32 vis_rows = Min(max_rows, Max(1, (i32)v->browse_count));
    i32 fh = Clamp(240, chrome_h + vis_rows * m_row_h, sh - 32);

    b32 modal_alive = 1;
    if (!ui_modal_begin(app, "mp_m_folder", (f32)fw, (f32)fh, mp_t(st, MP_STR_MODAL_FOLDER_TITLE), &modal_alive)) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        ui_pop_font_px(app);
        return;
    }

    /* Path Input + Parent Button Row */
    UIWidget *prow = ui_row(app, "mp_mf_prow");
    prow->width = ui_fill();
    prow->height = ui_px((f32)(m_ctrl_h + 2));
    prow->gap = 6;
    ui_begin(app, prow);

    UIWidget *up_btn = ui_button(app, "mp_mf_up", "..");
    ui_apply_role(up_btn, UI_ROLE_SECONDARY);
    up_btn->width = ui_px((f32)Max(32, m_ctrl_h + 6));
    up_btn->height = ui_px((f32)m_ctrl_h);
    up_btn->tooltip = mp_t(st, MP_STR_TIP_PARENT_DIR);
    if (ui_clicked(app, up_btn)) {
        mp_parent_dir(st->picker_path, sizeof(st->picker_path));
        st->modal_choice = 0;
        st->modal_scroll = 0;
        if (m->browse_dir) m->browse_dir(st->picker_path);
        s8_copy_z(s8_from_cstr(st->picker_path), st->last_browse_sent, sizeof(st->last_browse_sent));
    }

    UIWidget *pbox = ui_textbox(app, "mp_picker_path", st->picker_path, (i32)sizeof(st->picker_path));
    pbox->width = ui_fill();
    pbox->height = ui_px((f32)m_ctrl_h);
    pbox->background = th->sunken_bg;
    pbox->border = th->border;
    pbox->flags |= UI_MONO;
    if (st->modal_focus_req) {
        ui_focus(app, pbox);
        st->modal_focus_req = 0;
    }
    if (!cstr_eq(st->picker_path, st->last_browse_sent)) {
        s8_copy_z(s8_from_cstr(st->picker_path), st->last_browse_sent, sizeof(st->last_browse_sent));
        st->modal_choice = 0;
        st->modal_scroll = 0;
        if (m->browse_dir) m->browse_dir(st->picker_path);
    }
    ui_end(app);

    /* Status / summary line */
    char info[128];
    if (v->browse_valid) {
        MpStrId fid = (v->browse_audio_count == 1u)
            ? ((v->browse_count == 1u) ? MP_STR_MODAL_FOLDER_META_1A1S : MP_STR_MODAL_FOLDER_META_1A)
            : ((v->browse_count == 1u) ? MP_STR_MODAL_FOLDER_META_1S : MP_STR_MODAL_FOLDER_META);
        cstr_fmt(info, sizeof(info), mp_t(st, fid),
                 v->browse_audio_count, v->browse_count);
    } else {
        MpStrId mid = (v->browse_count == 1u) ? MP_STR_MODAL_FOLDER_MATCH_ONE : MP_STR_MODAL_FOLDER_MATCH_MANY;
        cstr_fmt(info, sizeof(info), mp_t(st, mid), v->browse_count);
    }
    UIWidget *meta = ui_label(app, "mp_mf_meta", "%s", info);
    meta->width = ui_fill();
    meta->height = ui_px((f32)m_meta_h);
    meta->flags |= UI_ELLIPSIS;
    meta->color = th->text_muted;

    /* Keyboard navigation inside folder list (Home/End stay with filepath when focused) */
    i32 count = (i32)v->browse_count;
    mp_picker_list_scroll(app, st, pbox, count, max_rows);

    b32 descend_selected = key_went_down(&app->input, KEY_TAB) && count > 0;
    i32 descend_idx = st->modal_choice;

    UIWidget *list = ui_column(app, "mp_mf_list");
    list->width = ui_fill();
    list->height = ui_fill();
    list->gap = 0;
    ui_begin(app, list);
    if (count == 0) {
        UIWidget *none = ui_label(app, "mp_mf_none", "%s", mp_t(st, MP_STR_MODAL_FOLDER_NONE));
        none->width = ui_fill();
        none->height = ui_px((f32)m_row_h);
        none->color = th->text_dim;
    } else {
        i32 end_i = Min(count, st->modal_scroll + max_rows);
        for (i32 i = st->modal_scroll; i < end_i; ++i) {
            char bk[32];
            cstr_fmt(bk, sizeof(bk), "mp_bdir_%d", i - st->modal_scroll);
            UIWidget *b = ui_button(app, bk, "%s", v->browse_entries[i]);
            ui_apply_role(b, UI_ROLE_QUIET);
            b->width = ui_fill();
            b->height = ui_px((f32)m_row_h);
            b->icon = UI_ICON_FOLDER;
            b->pad_x = 6.0f;
            b->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            if (i == st->modal_choice) b->background = th->row_selected;
            if (ui_clicked(app, b)) {
                descend_selected = 1;
                descend_idx = i;
            }
        }
    }
    ui_end(app);

    /* Action Row */
    UIWidget *frow = ui_row(app, "mp_mf_acts");
    frow->width = ui_fill();
    frow->height = ui_px((f32)m_ctrl_h);
    frow->gap = 6;
    ui_begin(app, frow);

    UIWidget *fsp = ui_column(app, "mp_mf_sp");
    fsp->width = ui_fill();
    fsp->height = ui_px((f32)m_ctrl_h);

    UIWidget *cancel_btn = ui_button(app, "mp_mf_cancel", "%s", mp_t(st, MP_STR_BTN_CANCEL));
    ui_apply_role(cancel_btn, UI_ROLE_SECONDARY);
    cancel_btn->width = ui_px((f32)cancel_w);
    cancel_btn->height = ui_px((f32)m_ctrl_h);
    cancel_btn->tooltip = mp_t(st, MP_STR_TIP_CLOSE_DIALOG);

    UIWidget *open_btn = ui_button(app, "mp_mf_open", "%s", mp_t(st, MP_STR_BTN_OPEN));
    ui_apply_role(open_btn, UI_ROLE_PRIMARY);
    open_btn->width = ui_px((f32)open_w);
    open_btn->height = ui_px((f32)m_ctrl_h);
    open_btn->tooltip = mp_t(st, MP_STR_TIP_FOLDER_OPEN);
    if (!v->browse_valid) open_btn->flags |= UI_DISABLED;
    ui_end(app);

    ui_modal_end(app);
    ui_pop_font_px(app);

    if (!modal_alive || ui_clicked(app, cancel_btn)) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        return;
    }
    if (descend_selected && descend_idx >= 0 && descend_idx < count) {
        char next_path[512];
        usize bdir_len = (usize)cstr_len(v->browse_dir);
        if (bdir_len > 0 && v->browse_dir[bdir_len - 1] == '/') {
            cstr_fmt(next_path, sizeof(next_path), "%s%s", v->browse_dir, v->browse_entries[descend_idx]);
        } else {
            cstr_fmt(next_path, sizeof(next_path), "%s/%s", v->browse_dir, v->browse_entries[descend_idx]);
        }
        s8_copy_z(s8_from_cstr(next_path), st->picker_path, sizeof(st->picker_path));
        s8_copy_z(s8_from_cstr(next_path), st->last_browse_sent, sizeof(st->last_browse_sent));
        st->modal_choice = 0;
        st->modal_scroll = 0;
        if (m->browse_dir) m->browse_dir(st->picker_path);
        return;
    }
    if ((ui_clicked(app, open_btn) || key_went_down(&app->input, KEY_ENTER)) && v->browse_valid) {
        if (v->music_dir[0] && !cstr_eq(v->browse_dir, v->music_dir)) {
            mp_record_media_undo(app, st);
            undo_commit(app);
        }
        if (m->set_dir) m->set_dir(v->browse_dir);
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
    }
}

internal b32 mp_draw_palette_modal(App *app, AppState *st, const MediaAPI *m, const MediaView *v,
                                   const MpActionEnv *env) {
    typedef struct {
        i32         action;
        i32         arg;
        MpStrId     label_id;
        const char *extra_hint;
    } MpPalCmdDef;

    static const MpPalCmdDef CMDS[] = {
        { MP_ACT_OPEN_FOLDER,    0,   MP_STR_CMD_OPEN_FOLDER,     NULL      },
        { MP_ACT_RESCAN,         0,   MP_STR_CMD_RESCAN,          NULL      },
        { MP_ACT_FOCUS_FILTER,   0,   MP_STR_CMD_FOCUS_FILTER,    NULL      },
        { MP_ACT_PLAY_PAUSE,     0,   MP_STR_CMD_PLAY_PAUSE,      "Space/K" },
        { MP_ACT_SEEK_REL,       -10, MP_STR_CMD_SEEK_BACK10,     "J"       },
        { MP_ACT_SEEK_REL,       +10, MP_STR_CMD_SEEK_FWD10,      "L"       },
        { MP_ACT_SEEK_REL,       -5,  MP_STR_CMD_SEEK_BACK5,      "Left"    },
        { MP_ACT_SEEK_REL,       +5,  MP_STR_CMD_SEEK_FWD5,       "Right"   },
        { MP_ACT_SEEK_PCT,       0,   MP_STR_CMD_JUMP_START,      "0-9"     },
        { MP_ACT_NEXT_TRACK,     0,   MP_STR_CMD_NEXT_TRACK,      NULL      },
        { MP_ACT_PREV_TRACK,     0,   MP_STR_CMD_PREV_TRACK,      NULL      },
        { MP_ACT_CROP_IN,        0,   MP_STR_CMD_CROP_IN,         NULL      },
        { MP_ACT_CROP_OUT,       0,   MP_STR_CMD_CROP_OUT,        NULL      },
        { MP_ACT_CROP_AUTO,      0,   MP_STR_CMD_CROP_AUTO,       NULL      },
        { MP_ACT_CROP_CLEAR,     0,   MP_STR_CMD_CROP_CLEAR,      NULL      },
        { MP_ACT_PL_CLEAR,       0,   MP_STR_CMD_PL_CLEAR,        NULL      },
        { MP_ACT_PRUNE_MISSING,  0,   MP_STR_CMD_PRUNE_MISSING,   NULL      },
        { MP_ACT_SORT_ADDED,     0,   MP_STR_CMD_SORT_ADDED,      NULL      },
        { MP_ACT_SORT_MOD,       0,   MP_STR_CMD_SORT_MOD,        NULL      },
        { MP_ACT_SORT_NAME,      0,   MP_STR_CMD_SORT_NAME,       NULL      },
        { MP_ACT_SORT_TAG_NAME,  0,   MP_STR_CMD_SORT_TAG_NAME,   NULL      },
        { MP_ACT_SORT_LEN,       0,   MP_STR_CMD_SORT_LEN,        NULL      },
        { MP_ACT_SORT_ARTIST,    0,   MP_STR_CMD_SORT_ARTIST,     NULL      },
        { MP_ACT_SORT_ALBUM,     0,   MP_STR_CMD_SORT_ALBUM,      NULL      },
        { MP_ACT_SORT_TITLE,     0,   MP_STR_CMD_SORT_TITLE,      NULL      },
        { MP_ACT_SORT_GENRE,     0,   MP_STR_CMD_SORT_GENRE,      NULL      },
        { MP_ACT_SORT_YEAR,      0,   MP_STR_CMD_SORT_YEAR,       NULL      },
        { MP_ACT_OPEN_SOUNDFONTS, 0,  MP_STR_CMD_OPEN_SOUNDFONTS, NULL      },
        { MP_ACT_ADD_SOUNDFONT,   0,  MP_STR_CMD_ADD_SOUNDFONT,   NULL      },
        { MP_ACT_OPEN_HELP,       0,  MP_STR_CMD_OPEN_HELP,       "F1 / ?"  },
        { MP_ACT_OPEN_OPTIONS,    0,  MP_STR_CMD_OPEN_OPTIONS,    NULL      },
        { MP_ACT_OPEN_UPDATER,   0,   MP_STR_CMD_OPEN_UPDATER,    NULL      },
    };
    const i32 total_cmds = (i32)(sizeof(CMDS) / sizeof(CMDS[0]));

    const char *theme_opts[UI_THEME_COUNT] = {
        mp_t(st, MP_STR_THEME_SLATE_DARK),
        mp_t(st, MP_STR_THEME_PAPER_LIGHT),
        mp_t(st, MP_STR_THEME_MIDNIGHT),
        mp_t(st, MP_STR_THEME_HIGH_CONTRAST),
    };
    const char *repeat_opts[3] = {
        mp_t(st, MP_STR_REPEAT_OFF),
        mp_t(st, MP_STR_REPEAT_ALL),
        mp_t(st, MP_STR_REPEAT_ONE),
    };
    const char *profile_opts[MP_PROFILE_COUNT] = {
        mp_t(st, MP_STR_PROF_MINIMAL),
        mp_t(st, MP_STR_PROF_ARTIST),
        mp_t(st, MP_STR_PROF_ALBUM),
        mp_t(st, MP_STR_PROF_FULL),
    };

    enum {
        MP_PAL_SET_VOLUME   = 1001,
        MP_PAL_SET_MUTE     = 1002,
        MP_PAL_SET_SHUFFLE  = 1003,
        MP_PAL_SET_NORM     = 1004,
        MP_PAL_SET_AUTOPLAY = 1005,
        MP_PAL_SET_REPEAT   = 1006,
        MP_PAL_SET_THEME    = 1007,
        MP_PAL_SET_FONT     = 1008,
        MP_PAL_SET_PROFILE  = 1009,
        MP_PAL_SET_LANG     = 1010,
        MP_PAL_SET_SEEK_BTNS = 1011,
    };

    if (st->modal_focus_req) {
        ui_focus(app, NULL);
        st->modal_focus_req = 0;
    }

    char hints[48][24];
    UIPaletteItem items[48];
    i32 n = 0;

    for (i32 i = 0; i < total_cmds && n < 48; ++i) {
        MemoryZero(&items[n], sizeof(items[n]));
        if (CMDS[i].action == MP_ACT_OPEN_SOUNDFONTS) {
            const char *gname = v->sf_global_resolved_name[0] ? v->sf_global_resolved_name : "OPL3 FM";
            s8_copy_z(s8_from_cstr(gname), hints[i], sizeof(hints[i]));
        } else if (CMDS[i].extra_hint && CMDS[i].extra_hint[0]) {
            s8_copy_z(s8_from_cstr(CMDS[i].extra_hint), hints[i], sizeof(hints[i]));
        } else {
            mp_format_shortcut(CMDS[i].action, hints[i], (i32)sizeof(hints[i]));
        }
        items[n].label = mp_t(st, CMDS[i].label_id);
        items[n].hint = hints[i][0] ? hints[i] : NULL;
        items[n].id = i;
        items[n].kind = (u8)UI_PAL_ACTION;
        n++;
    }

    /* Real inline setting & config widgets inside the Command Palette! */
    i32 prof_val = Clamp(0, st->col_profile_idx, MP_PROFILE_COUNT - 1);
    i32 prof_prev = prof_val;

    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_VOLUME);
        items[n].category = mp_t(st, MP_STR_CAT_AUDIO);
        items[n].id = MP_PAL_SET_VOLUME;
        items[n].kind = (u8)UI_PAL_SLIDER;
        items[n].float_val = &st->volume;
        items[n].float_min = 0.0f;
        items[n].float_max = 1.0f;
        items[n].float_step = 0.05f;
        items[n].float_scale = 100.0f;
        items[n].float_fmt = "%.0f%%";
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_MUTE);
        items[n].category = mp_t(st, MP_STR_CAT_AUDIO);
        items[n].id = MP_PAL_SET_MUTE;
        items[n].kind = (u8)UI_PAL_TOGGLE;
        items[n].bool_val = &st->muted;
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_SHUFFLE);
        items[n].category = mp_t(st, MP_STR_CAT_PLAYBACK);
        items[n].id = MP_PAL_SET_SHUFFLE;
        items[n].kind = (u8)UI_PAL_TOGGLE;
        items[n].bool_val = &st->shuffle;
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_REPEAT);
        items[n].category = mp_t(st, MP_STR_CAT_PLAYBACK);
        items[n].id = MP_PAL_SET_REPEAT;
        items[n].kind = (u8)UI_PAL_DROPDOWN;
        items[n].enum_val = &st->loop_mode;
        items[n].enum_options = repeat_opts;
        items[n].enum_count = 3;
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_NORM);
        items[n].category = mp_t(st, MP_STR_CAT_AUDIO);
        items[n].id = MP_PAL_SET_NORM;
        items[n].kind = (u8)UI_PAL_TOGGLE;
        items[n].bool_val = &st->normalize;
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_AUTOPLAY);
        items[n].category = mp_t(st, MP_STR_CAT_PLAYBACK);
        items[n].id = MP_PAL_SET_AUTOPLAY;
        items[n].kind = (u8)UI_PAL_TOGGLE;
        items[n].bool_val = &st->autoplay_on_launch;
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_SEEK_BTNS);
        items[n].category = mp_t(st, MP_STR_CAT_PLAYBACK);
        items[n].id = MP_PAL_SET_SEEK_BTNS;
        items[n].kind = (u8)UI_PAL_TOGGLE;
        items[n].bool_val = &st->show_seek_btns;
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_THEME);
        items[n].category = mp_t(st, MP_STR_CAT_APPEARANCE);
        items[n].id = MP_PAL_SET_THEME;
        items[n].kind = (u8)UI_PAL_DROPDOWN;
        items[n].enum_val = &st->theme_idx;
        items[n].enum_preview = &st->theme_preview;
        items[n].enum_options = theme_opts;
        items[n].enum_count = UI_THEME_COUNT;
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_FONT);
        items[n].category = mp_t(st, MP_STR_CAT_APPEARANCE);
        items[n].id = MP_PAL_SET_FONT;
        items[n].kind = (u8)UI_PAL_DROPDOWN;
        items[n].enum_val = &st->font_idx;
        items[n].enum_preview = &st->font_preview_idx;
        items[n].enum_options = MP_FONT_LABELS;
        items[n].enum_count = MP_FONT_COUNT;
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_LANG);
        items[n].category = mp_t(st, MP_STR_CAT_APPEARANCE);
        items[n].id = MP_PAL_SET_LANG;
        items[n].kind = (u8)UI_PAL_DROPDOWN;
        items[n].enum_val = &st->lang_idx;
        items[n].enum_preview = &st->lang_preview_idx;
        items[n].enum_options = MP_LOCALE_NAMES;
        items[n].enum_count = MP_LOCALE_COUNT;
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_PROFILE);
        items[n].category = mp_t(st, MP_STR_CAT_COLUMNS);
        items[n].id = MP_PAL_SET_PROFILE;
        items[n].kind = (u8)UI_PAL_DROPDOWN;
        items[n].enum_val = &prof_val;
        items[n].enum_preview = &prof_prev;
        items[n].enum_options = profile_opts;
        items[n].enum_count = MP_PROFILE_COUNT;
        n++;
    }

    UIPaletteConfig pcfg;
    MemoryZero(&pcfg, sizeof(pcfg));
    pcfg.title = mp_t(st, MP_STR_PAL_TITLE);
    pcfg.width_px = 580.0f;
    pcfg.max_height_px = 428.0f;
    pcfg.light_scrim = 1;
    pcfg.tip_hist_back = mp_t(st, MP_STR_PAL_TIP_HIST_BACK);
    pcfg.tip_hist_fwd = mp_t(st, MP_STR_PAL_TIP_HIST_FWD);
    pcfg.empty_label = mp_t(st, MP_STR_PAL_EMPTY);
    pcfg.no_match_label = mp_t(st, MP_STR_PAL_NO_MATCH);

    b32 pal_open = 1;
    i32 prev_pal_lang = st->lang_idx;
    ui_push_font_px(app, 14.0f);
    UIPaletteResult pres = ui_command_palette_ex(app, "mp_m_pal", &pal_open,
                                                 st->palette_query, (i32)sizeof(st->palette_query),
                                                 &st->modal_choice, items, n, &pcfg);
    ui_pop_font_px(app);

    /* Apply inline setting changes immediately. */
    if (pres.changed_id == MP_PAL_SET_VOLUME || pres.changed_id == MP_PAL_SET_MUTE) {
        st->last_volume = st->volume;
        st->last_muted = st->muted;
        if (m && m->set_volume) m->set_volume(st->volume, st->muted);
    } else if (pres.changed_id == MP_PAL_SET_SHUFFLE) {
        st->last_shuffle = st->shuffle;
        if (m && m->set_shuffle) m->set_shuffle(st->shuffle);
    } else if (pres.changed_id == MP_PAL_SET_REPEAT) {
        st->last_loop_mode = st->loop_mode;
        if (m && m->set_loop) m->set_loop((u32)st->loop_mode);
    } else if (pres.changed_id == MP_PAL_SET_NORM) {
        st->last_normalize = st->normalize;
        if (m && m->set_normalize) m->set_normalize(st->normalize);
    } else if (pres.changed_id == MP_PAL_SET_AUTOPLAY) {
        if (m && m->set_autoplay) m->set_autoplay(st->autoplay_on_launch);
    } else if (pres.changed_id == MP_PAL_SET_SEEK_BTNS) {
        st->last_show_seek_btns = st->show_seek_btns;
        if (m && m->set_show_seek_btns) m->set_show_seek_btns(st->show_seek_btns);
    } else if (pres.changed_id == MP_PAL_SET_THEME) {
        st->theme_last = st->theme_idx;
        st->theme_preview = st->theme_idx;
        ui_set_theme_preset((UIThemeId)st->theme_idx);
        if (m && m->set_theme_id) m->set_theme_id(st->theme_idx);
    } else if (pres.changed_id == MP_PAL_SET_FONT) {
        st->last_font_idx = st->font_idx;
        st->font_preview_idx = st->font_idx;
        if (m && m->set_font_px) m->set_font_px(MP_FONT_SIZES[Clamp(0, st->font_idx, MP_FONT_COUNT - 1)]);
    } else if (pres.changed_id == MP_PAL_SET_LANG) {
        i32 next_lang = Clamp(0, st->lang_idx, MP_LOCALE_COUNT - 1);
        if (next_lang != prev_pal_lang) {
            st->lang_idx = prev_pal_lang;
            undo_push(app, &st->lang_idx, sizeof(st->lang_idx));
            st->lang_idx = next_lang;
            undo_commit(app);
        }
        st->last_lang_idx = next_lang;
        st->lang_preview_idx = next_lang;
        if (m && m->set_lang) m->set_lang(MP_LOCALES[next_lang].code);
    } else if (pres.changed_id == MP_PAL_SET_PROFILE) {
        mp_dispatch_action(app, st, m, v, MP_ACT_COL_PROFILE, prof_val, env);
    }

    if (!pal_open) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
    }
    if (pres.triggered_id >= 0 && pres.triggered_id < total_cmds) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        mp_dispatch_action(app, st, m, v, CMDS[pres.triggered_id].action, CMDS[pres.triggered_id].arg, env);
    }
    return pres.animating;
}

internal void mp_draw_updater_modal(App *app, AppState *st) {
    const UITheme *th = ui_theme();
    const UpdaterAPI *u = (app->host && app->host->updater) ? app->host->updater : NULL;
    const UpdaterView *uv = u ? u->view : NULL;

    char title_buf[96];
    cstr_fmt(title_buf, sizeof(title_buf), mp_t(st, MP_STR_MODAL_UPD_TITLE),
             (uv && uv->current_version[0]) ? uv->current_version : "0.1.0");

    b32 upd_open = 1;
    ui_push_font_px(app, 14.0f);
    if (!ui_modal_begin(app, "mp_upd_modal", 560.0f, 380.0f, title_buf, &upd_open)) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        ui_pop_font_px(app);
        return;
    }

    if (!u || !uv) {
        UIWidget *na = ui_label(app, "mp_upd_na", "%s", mp_t(st, MP_STR_MODAL_UPD_NOT_LINKED));
        na->color = th->text_muted;
        ui_modal_end(app);
        ui_pop_font_px(app);
        if (!upd_open) {
            st->modal = MODAL_NONE;
            ui_focus(app, NULL);
        }
        return;
    }

    if (!st->upd_url_loaded) {
        s8_copy_z(s8_from_cstr(uv->feed_url), st->upd_url_buf, sizeof(st->upd_url_buf));
        s8_copy_z(s8_from_cstr(uv->access_token), st->upd_tok_buf, sizeof(st->upd_tok_buf));
        st->upd_url_loaded = 1;
    }

    /* Status summary */
    if (uv->rolled_back) {
        UIWidget *rb = ui_label(app, "mp_upd_rb",
                                mp_t(st, MP_STR_MODAL_UPD_ROLLED_BACK),
                                uv->rolled_back_from);
        rb->font_px = 12.5f;
        rb->color = th->warn;
    }

    const char *st_text = uv->configured
        ? mp_t(st, MP_STR_MODAL_UPD_IDLE_CFG)
        : mp_t(st, MP_STR_MODAL_UPD_IDLE_UNCFG);
    DrawColor st_col = th->text_muted;
    char st_dyn[192];
    if (uv->state == UPDATER_CHECKING) {
        st_text = mp_t(st, MP_STR_MODAL_UPD_CHECKING);
        st_col = th->text;
    } else if (uv->state == UPDATER_UP_TO_DATE) {
        st_text = mp_t(st, MP_STR_MODAL_UPD_UP_TO_DATE);
        st_col = th->ok;
    } else if (uv->state == UPDATER_AVAILABLE) {
        u64 sz = uv->using_delta ? uv->delta_size : uv->full_size;
        cstr_fmt(st_dyn, sizeof(st_dyn), mp_t(st, MP_STR_MODAL_UPD_AVAIL),
                 uv->available_version, (f64)sz / 1024.0,
                 uv->using_delta ? "zstd delta" : "zstd");
        st_text = st_dyn;
        st_col = th->ok;
    } else if (uv->state == UPDATER_DOWNLOADING) {
        i32 pct = uv->download_total > 0
            ? (i32)((uv->download_bytes * 100u) / uv->download_total)
            : 0;
        cstr_fmt(st_dyn, sizeof(st_dyn), mp_t(st, MP_STR_MODAL_UPD_DL_PROG),
                 uv->available_version, pct,
                 (f64)uv->download_bytes / 1024.0, (f64)uv->download_total / 1024.0);
        st_text = st_dyn;
        st_col = th->text;
    } else if (uv->state == UPDATER_APPLYING) {
        st_text = mp_t(st, MP_STR_MODAL_UPD_APPLYING);
        st_col = th->text;
    } else if (uv->state == UPDATER_READY_RESTART) {
        cstr_fmt(st_dyn, sizeof(st_dyn), mp_t(st, MP_STR_MODAL_UPD_READY_MSG),
                 uv->available_version);
        st_text = st_dyn;
        st_col = th->ok;
    } else if (uv->state == UPDATER_ERROR) {
        st_text = uv->error[0] ? uv->error : mp_t(st, MP_STR_MODAL_UPD_FAILED);
        st_col = th->err;
    }

    UIWidget *st_lbl = ui_label(app, "mp_upd_st", "%s", st_text);
    st_lbl->width = ui_fill();
    st_lbl->flags |= UI_ELLIPSIS;
    st_lbl->font_px = 13.0f;
    st_lbl->color = st_col;

    if (uv->notes[0] && (uv->state == UPDATER_AVAILABLE || uv->state == UPDATER_DOWNLOADING ||
                         uv->state == UPDATER_READY_RESTART)) {
        UIWidget *n_lbl = ui_label(app, "mp_upd_notes", mp_t(st, MP_STR_MODAL_UPD_NOTES), uv->notes);
        n_lbl->width = ui_fill();
        n_lbl->font_px = 12.5f;
        n_lbl->color = th->text_muted;
        n_lbl->flags |= UI_ELLIPSIS;
    }

    /* Editable Feed URL override (blank uses baked default GitHub Releases feed). */
    UIWidget *ulbl = ui_label(app, "mp_upd_url_lbl", "%s",
        uv->fallback_url[0]
            ? mp_t(st, MP_STR_MODAL_UPD_URL_OVR)
            : mp_t(st, MP_STR_MODAL_UPD_URL_DIRECT));
    ulbl->width = ui_fill();
    ulbl->flags |= UI_ELLIPSIS;
    ulbl->font_px = 12.0f;
    ulbl->color = th->text_dim;

    UIWidget *url_row = ui_row(app, "mp_upd_url_row");
    url_row->width = ui_fill();
    url_row->height = ui_px(28);
    url_row->gap = 6;
    ui_begin(app, url_row);
    {
        UIWidget *utb = ui_textbox(app, "mp_upd_url_tb", st->upd_url_buf, (i32)sizeof(st->upd_url_buf));
        utb->width = ui_fill();
        utb->height = ui_px(26);
        utb->font_px = 12.5f;

        if (st->upd_url_buf[0] || uv->feed_url[0]) {
            UIWidget *clb = ui_button(app, "mp_upd_clear_url", "%s", mp_t(st, MP_STR_BTN_CLEAR));
            ui_apply_role(clb, UI_ROLE_SECONDARY);
            clb->height = ui_px(26);
            if (ui_clicked(app, clb)) {
                undo_push(app, st->upd_url_buf, sizeof(st->upd_url_buf));
                st->upd_url_buf[0] = '\0';
                if (u->set_feed_url) u->set_feed_url("");
            }
        }

        UIWidget *svb = ui_button(app, "mp_upd_save_url", "%s", mp_t(st, MP_STR_BTN_SAVE));
        ui_apply_role(svb, UI_ROLE_SECONDARY);
        svb->height = ui_px(26);
        if (ui_clicked(app, svb)) {
            if (u->set_feed_url) u->set_feed_url(st->upd_url_buf);
            if (u->set_access_token) u->set_access_token(st->upd_tok_buf);
        }
    }
    ui_end(app);

    /* Optional Per-User Access Key (sent only to self-hosted server, never GitHub) */
    UIWidget *klbl = ui_label(app, "mp_upd_tok_lbl", "%s", mp_t(st, MP_STR_MODAL_UPD_TOK_LBL));
    klbl->width = ui_fill();
    klbl->flags |= UI_ELLIPSIS;
    klbl->font_px = 12.0f;
    klbl->color = th->text_dim;

    UIWidget *tok_row = ui_row(app, "mp_upd_tok_row");
    tok_row->width = ui_fill();
    tok_row->height = ui_px(28);
    tok_row->gap = 6;
    ui_begin(app, tok_row);
    {
        UIWidget *ktb = ui_textbox(app, "mp_upd_tok_tb", st->upd_tok_buf, (i32)sizeof(st->upd_tok_buf));
        ktb->width = ui_fill();
        ktb->height = ui_px(26);
        ktb->font_px = 12.5f;

        if (st->upd_tok_buf[0] || uv->access_token[0]) {
            UIWidget *ctb = ui_button(app, "mp_upd_clear_tok", "%s", mp_t(st, MP_STR_BTN_CLEAR));
            ui_apply_role(ctb, UI_ROLE_SECONDARY);
            ctb->height = ui_px(26);
            if (ui_clicked(app, ctb)) {
                undo_push(app, st->upd_tok_buf, sizeof(st->upd_tok_buf));
                st->upd_tok_buf[0] = '\0';
                if (u->set_access_token) u->set_access_token("");
            }
        }
    }
    ui_end(app);

    if (uv->active_source_url[0]) {
        UIWidget *src_l = ui_label(app, "mp_upd_src", mp_t(st, MP_STR_MODAL_UPD_SRC), uv->active_source_url);
        src_l->width = ui_fill();
        src_l->flags |= UI_MONO | UI_ELLIPSIS;
        src_l->font_px = 11.5f;
        src_l->color = th->text_dim;
    } else if (uv->fallback_url[0]) {
        UIWidget *src_l = ui_label(app, "mp_upd_src", mp_t(st, MP_STR_MODAL_UPD_DEF), uv->fallback_url);
        src_l->width = ui_fill();
        src_l->flags |= UI_MONO | UI_ELLIPSIS;
        src_l->font_px = 11.5f;
        src_l->color = th->text_dim;
    }

    /* Auto-check toggle */
    b32 ac = uv->auto_check;
    UIWidget *ac_cb = ui_checkbox(app, "mp_upd_auto_cb", &ac, mp_t(st, MP_STR_MODAL_UPD_AUTO_CB));
    ac_cb->font_px = 12.5f;
    if (ac != uv->auto_check && u->set_auto_check) {
        u->set_auto_check(ac);
    }

    /* Action buttons */
    UIWidget *act_row = ui_row(app, "mp_upd_acts");
    act_row->width = ui_fill();
    act_row->height = ui_px(28);
    act_row->gap = 8;
    ui_begin(app, act_row);
    {
        UIWidget *sp = ui_column(app, "mp_upd_sp");
        sp->width = ui_fill();
        sp->height = ui_px(28);

        if (uv->state == UPDATER_DOWNLOADING || uv->state == UPDATER_CHECKING) {
            UIWidget *cb = ui_button(app, "mp_upd_cancel", "%s", mp_t(st, MP_STR_BTN_CANCEL));
            ui_apply_role(cb, UI_ROLE_SECONDARY);
            cb->height = ui_px(26);
            if (ui_clicked(app, cb) && u->cancel) u->cancel();
        } else if (uv->state == UPDATER_READY_RESTART) {
            UIWidget *rb = ui_button(app, "mp_upd_restart", "%s", mp_t(st, MP_STR_MODAL_UPD_RESTART));
            ui_apply_role(rb, UI_ROLE_PRIMARY);
            rb->height = ui_px(26);
            if (ui_clicked(app, rb) && u->apply_and_restart) u->apply_and_restart();
        } else if (uv->state == UPDATER_AVAILABLE) {
            UIWidget *db = ui_button(app, "mp_upd_dl", "%s", mp_t(st, MP_STR_MODAL_UPD_DOWNLOAD));
            ui_apply_role(db, UI_ROLE_PRIMARY);
            db->height = ui_px(26);
            if (ui_clicked(app, db) && u->download) u->download();
        } else {
            UIWidget *chk = ui_button(app, "mp_upd_chk", "%s", mp_t(st, MP_STR_MODAL_UPD_CHECK));
            ui_apply_role(chk, UI_ROLE_PRIMARY);
            chk->height = ui_px(26);
            if (ui_clicked(app, chk)) {
                if (u->set_feed_url && !cstr_eq(st->upd_url_buf, uv->feed_url)) {
                    u->set_feed_url(st->upd_url_buf);
                }
                if (u->set_access_token && !cstr_eq(st->upd_tok_buf, uv->access_token)) {
                    u->set_access_token(st->upd_tok_buf);
                }
                if (u->check_now) u->check_now();
            }
        }
    }
    ui_end(app);

    ui_modal_end(app);
    ui_pop_font_px(app);
    if (!upd_open) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
    }
}

internal void mp_format_bytes_short(u64 bytes, char *out, usize cap) {
    if (!out || cap == 0u) return;
    if (bytes >= 1024u * 1024u) {
        cstr_fmt(out, cap, "%.1f MB", (f64)bytes / (1024.0 * 1024.0));
    } else if (bytes >= 1024u) {
        cstr_fmt(out, cap, "%.0f KB", (f64)bytes / 1024.0);
    } else {
        cstr_fmt(out, cap, "%llu B", (u64)bytes);
    }
}

/* Shared non-reentrant tooltip buffers (keeps TinyCC Guest stack frames small). */
static char g_mp_sf_tip_buf[MEDIA_SF_MAX + 3][512];
static char g_mp_sf_lbl_buf[MEDIA_SF_MAX + 3][112];
static const char *g_mp_sf_lbls[MEDIA_SF_MAX + 3];
static const char *g_mp_sf_tips[MEDIA_SF_MAX + 3];
static char g_mp_sf_refs[MEDIA_SF_MAX + 3][MEDIA_PATH_MAX];
static char g_mp_def_lbl_buf[MEDIA_SF_MAX + 2][112];
static const char *g_mp_def_lbls[MEDIA_SF_MAX + 2];
static const char *g_mp_def_tips[MEDIA_SF_MAX + 2];
static char g_mp_def_refs[MEDIA_SF_MAX + 2][MEDIA_PATH_MAX];
static char g_mp_sf_tip_scratch[640];

internal const char *mp_sf_src_label(const AppState *st, const MediaSoundFontEntry *e) {
    if (!e) return mp_t(st, MP_STR_SF_SRC_SYSTEM);
    if (e->missing) return mp_t(st, MP_STR_SF_SRC_MISSING);
    if (e->source == MEDIA_SF_SRC_USER_ADDED) return mp_t(st, MP_STR_SF_SRC_ADDED);
    if (e->source == MEDIA_SF_SRC_MUSIC_DIR) return mp_t(st, MP_STR_SF_SRC_MUSIC_DIR);
    if (e->source == MEDIA_SF_SRC_USER_DIR) return mp_t(st, MP_STR_SF_SRC_USER);
    return mp_t(st, MP_STR_SF_SRC_SYSTEM);
}

internal b32 mp_path_eq(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b) {
        u8 ca = (u8)*a++;
        u8 cb = (u8)*b++;
        if (ca == '\\') ca = '/';
        if (cb == '\\') cb = '/';
#ifdef _WIN32
        if (ca >= 'A' && ca <= 'Z') ca = (u8)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (u8)(cb + ('a' - 'A'));
#endif
        if (ca != cb) return 0;
    }
    return (*a == '\0' && *b == '\0') ? 1 : 0;
}

internal const MediaSoundFontEntry *mp_find_sf_entry(const MediaView *v, const char *path) {
    if (!v || !path || !path[0]) return NULL;
    for (u32 i = 0; i < v->sf_count && i < MEDIA_SF_MAX; ++i) {
        if (mp_path_eq(v->sf_entries[i].path, path)) {
            return &v->sf_entries[i];
        }
    }
    return NULL;
}

internal void mp_format_opl3_tooltip(const AppState *st, const char *action_hint, char *out, usize cap) {
    if (!out || cap == 0u) return;
    StrBuf sb = sb_from_buf(out, (u64)cap);
    sb_cstr(&sb, mp_t(st, MP_STR_SF_TIP_OPL3_BODY));
    if (action_hint && action_hint[0]) {
        sb_char(&sb, '\n');
        sb_cstr(&sb, action_hint);
    }
}

internal void mp_format_sf_tooltip(const AppState *st, const MediaSoundFontEntry *e, const char *action_hint,
                                   char *out, usize cap) {
    if (!out || cap == 0u) return;
    out[0] = '\0';
    if (!e) {
        mp_format_opl3_tooltip(st, action_hint, out, cap);
        return;
    }

    StrBuf sb = sb_from_buf(out, (u64)cap);
    const char *title = e->bank_name[0] ? e->bank_name : e->name;
    sb_cstr(&sb, title);
    sb_cstr(&sb, "  \xc2\xb7  ");
    sb_cstr(&sb, e->is_sf3 ? "SF3" : "SF2");
    if (e->ver_major > 0u) {
        char vbuf[24];
        cstr_fmt(vbuf, sizeof(vbuf), " %u.%u", (u32)e->ver_major, (u32)e->ver_minor);
        sb_cstr(&sb, vbuf);
    }
    if (!e->missing && e->preset_count > 0u) {
        char pbuf[48];
        MpStrId pid = (e->preset_count == 1u) ? MP_STR_SF_TIP_PRESET_ONE : MP_STR_SF_TIP_PRESET_MANY;
        cstr_fmt(pbuf, sizeof(pbuf), mp_t(st, pid), e->preset_count);
        sb_cstr(&sb, pbuf);
    }
    sb_cstr(&sb, "  \xc2\xb7  ");
    if (e->missing) {
        sb_cstr(&sb, mp_t(st, MP_STR_SF_SRC_MISSING));
    } else {
        char sz_buf[24];
        mp_format_bytes_short(e->file_size, sz_buf, sizeof(sz_buf));
        sb_cstr(&sb, sz_buf);
    }

    if (e->author[0]) {
        sb_cstr(&sb, mp_t(st, MP_STR_SF_TIP_AUTHOR));
        sb_cstr(&sb, e->author);
    }
    if (e->comment[0]) {
        sb_cstr(&sb, mp_t(st, MP_STR_SF_TIP_NOTES));
        usize clen = (usize)cstr_len(e->comment);
        if (clen > 108u) {
            char note[112];
            usize cut = 104u;
            while (cut > 0u && (((u8)e->comment[cut] & 0xC0u) == 0x80u)) {
                cut--;
            }
            MemoryCopy(note, e->comment, cut);
            note[cut] = '.';
            note[cut + 1u] = '.';
            note[cut + 2u] = '.';
            note[cut + 3u] = '\0';
            sb_cstr(&sb, note);
        } else {
            sb_cstr(&sb, e->comment);
        }
    }

    sb_char(&sb, '\n');
    sb_cstr(&sb, mp_sf_src_label(st, e));
    sb_cstr(&sb, ": ");
    sb_cstr(&sb, e->path);

    if (e->missing) {
        sb_cstr(&sb, mp_t(st, MP_STR_SF_TIP_MISSING_HEAL));
    } else if (action_hint && action_hint[0]) {
        sb_char(&sb, '\n');
        sb_cstr(&sb, action_hint);
    }
}

internal void mp_draw_sf_picker_modal(App *app, AppState *st, const MediaAPI *m, const MediaView *v) {
    const UITheme *th = ui_theme();
    ui_push_font_px(app, 14.0f);
    f32 fpx = 14.0f;
    i32 m_ctrl_h = 26;
    i32 m_row_h  = 24;
    i32 m_meta_h = 20;
    i32 cancel_w = Max(64, (i32)(ui_measure_text_px(app, FONT_REGULAR, fpx, mp_t(st, MP_STR_BTN_CANCEL), -1) + 20.0f));
    i32 add_w    = Max(72, (i32)(ui_measure_text_px(app, FONT_REGULAR, fpx, mp_t(st, MP_STR_BTN_ADD), -1) + 24.0f));

    i32 sw = Max(480, app->input.screen_w);
    i32 sh = Max(360, app->input.screen_h);
    i32 fw = Clamp(380, sw - 40, 580);
    i32 chrome_h = 37 + 24 + m_ctrl_h + m_ctrl_h + m_meta_h + 28 + 24;
    i32 max_rows = Clamp(3, (sh - chrome_h - 60) / m_row_h, 11);
    i32 vis_rows = Min(max_rows, Max(1, (i32)v->browse_count));
    i32 fh = Clamp(260, chrome_h + vis_rows * m_row_h, sh - 32);

    b32 modal_alive = 1;
    if (!ui_modal_begin(app, "mp_m_sfpick", (f32)fw, (f32)fh, mp_t(st, MP_STR_MODAL_SF_PICKER_TITLE), &modal_alive)) {
        st->modal = st->sf_picker_return_modal;
        ui_focus(app, NULL);
        ui_pop_font_px(app);
        return;
    }

    UIWidget *prow = ui_row(app, "mp_sfp_prow");
    prow->width = ui_fill();
    prow->height = ui_px((f32)(m_ctrl_h + 2));
    prow->gap = 6;
    ui_begin(app, prow);

    UIWidget *up_btn = ui_button(app, "mp_sfp_up", "..");
    ui_apply_role(up_btn, UI_ROLE_SECONDARY);
    up_btn->width = ui_px((f32)Max(32, m_ctrl_h + 6));
    up_btn->height = ui_px((f32)m_ctrl_h);
    up_btn->tooltip = mp_t(st, MP_STR_TIP_PARENT_DIR);
    if (ui_clicked(app, up_btn)) {
        mp_parent_dir(st->picker_path, sizeof(st->picker_path));
        st->modal_choice = 0;
        st->modal_scroll = 0;
        if (m->browse_files) m->browse_files(st->picker_path, MEDIA_BROWSE_SOUNDFONT);
        s8_copy_z(s8_from_cstr(st->picker_path), st->last_browse_sent, sizeof(st->last_browse_sent));
    }

    UIWidget *pbox = ui_textbox(app, "mp_sfp_path", st->picker_path, (i32)sizeof(st->picker_path));
    pbox->width = ui_fill();
    pbox->height = ui_px((f32)m_ctrl_h);
    pbox->background = th->sunken_bg;
    pbox->border = th->border;
    pbox->flags |= UI_MONO;
    if (st->modal_focus_req) {
        ui_focus(app, pbox);
        st->modal_focus_req = 0;
    }
    if (!cstr_eq(st->picker_path, st->last_browse_sent)) {
        s8_copy_z(s8_from_cstr(st->picker_path), st->last_browse_sent, sizeof(st->last_browse_sent));
        st->modal_choice = 0;
        st->modal_scroll = 0;
        if (m->browse_files) m->browse_files(st->picker_path, MEDIA_BROWSE_SOUNDFONT);
    }
    ui_end(app);

    char info[160];
    if (v->browse_valid && v->browse_mode == MEDIA_BROWSE_SOUNDFONT) {
        s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_MODAL_SF_PICKER_READY)), info, sizeof(info));
    } else {
        MpStrId sfid = (v->browse_audio_count == 1u) ? MP_STR_MODAL_SF_PICKER_ONE : MP_STR_MODAL_SF_PICKER_MANY;
        cstr_fmt(info, sizeof(info), mp_t(st, sfid), v->browse_audio_count);
    }
    UIWidget *meta = ui_label(app, "mp_sfp_meta", "%s", info);
    meta->width = ui_fill();
    meta->height = ui_px((f32)m_meta_h);
    meta->flags |= UI_ELLIPSIS;
    meta->color = (v->browse_valid && v->browse_mode == MEDIA_BROWSE_SOUNDFONT) ? th->ok : th->text_muted;

    i32 count = (i32)v->browse_count;
    mp_picker_list_scroll(app, st, pbox, count, max_rows);

    b32 pick_entry = key_went_down(&app->input, KEY_TAB) && count > 0;
    i32 pick_idx = st->modal_choice;

    UIWidget *list = ui_column(app, "mp_sfp_list");
    list->width = ui_fill();
    list->height = ui_fill();
    list->gap = 0;
    ui_begin(app, list);
    if (count == 0) {
        UIWidget *none = ui_label(app, "mp_sfp_none", "%s", mp_t(st, MP_STR_MODAL_SF_PICKER_NONE));
        none->width = ui_fill();
        none->height = ui_px((f32)m_row_h);
        none->color = th->text_dim;
    } else {
        i32 end_i = Min(count, st->modal_scroll + max_rows);
        for (i32 i = st->modal_scroll; i < end_i; ++i) {
            char bk[32];
            cstr_fmt(bk, sizeof(bk), "mp_sfpe_%d", i - st->modal_scroll);
            b32 is_d = v->browse_entry_is_dir[i] != 0u;
            UIWidget *b = ui_button(app, bk, "%s%s", is_d ? "" : "  ", v->browse_entries[i]);
            ui_apply_role(b, UI_ROLE_QUIET);
            b->width = ui_fill();
            b->height = ui_px((f32)m_row_h);
            if (is_d) b->icon = UI_ICON_FOLDER;
            b->pad_x = 6.0f;
            b->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            b->color = is_d ? th->text_muted : th->text;
            if (i == st->modal_choice) b->background = th->row_selected;
            if (ui_clicked(app, b)) {
                pick_entry = 1;
                pick_idx = i;
            }
        }
    }
    ui_end(app);

    b32 set_def = st->sf_picker_set_default;
    UIWidget *def_cb = ui_checkbox(app, "mp_sfp_def_cb", &set_def,
                                   mp_t(st, MP_STR_MODAL_SF_PICKER_SET_DEF));
    def_cb->font_px = 12.5f;
    st->sf_picker_set_default = set_def ? 1 : 0;

    UIWidget *frow = ui_row(app, "mp_sfp_acts");
    frow->width = ui_fill();
    frow->height = ui_px((f32)m_ctrl_h);
    frow->gap = 6;
    ui_begin(app, frow);

    UIWidget *fsp = ui_column(app, "mp_sfp_sp");
    fsp->width = ui_fill();
    fsp->height = ui_px((f32)m_ctrl_h);

    UIWidget *cancel_btn = ui_button(app, "mp_sfp_cancel", "%s", mp_t(st, MP_STR_BTN_CANCEL));
    ui_apply_role(cancel_btn, UI_ROLE_SECONDARY);
    cancel_btn->width = ui_px((f32)cancel_w);
    cancel_btn->height = ui_px((f32)m_ctrl_h);
    cancel_btn->tooltip = mp_t(st, MP_STR_TIP_CLOSE_DIALOG);

    b32 can_add = (v->browse_valid && v->browse_mode == MEDIA_BROWSE_SOUNDFONT) ? 1 : 0;
    UIWidget *add_btn = ui_button(app, "mp_sfp_add", "%s", mp_t(st, MP_STR_BTN_ADD));
    ui_apply_role(add_btn, UI_ROLE_PRIMARY);
    add_btn->width = ui_px((f32)add_w);
    add_btn->height = ui_px((f32)m_ctrl_h);
    if (!can_add) add_btn->flags |= UI_DISABLED;
    ui_end(app);

    ui_modal_end(app);
    ui_pop_font_px(app);

    if (!modal_alive || ui_clicked(app, cancel_btn)) {
        st->modal = st->sf_picker_return_modal;
        ui_focus(app, NULL);
        return;
    }
    if (pick_entry && pick_idx >= 0 && pick_idx < count) {
        char base_dir[MEDIA_PATH_MAX];
        s8_copy_z(s8_from_cstr(v->browse_dir), base_dir, sizeof(base_dir));
        if (can_add) {
            mp_parent_dir(base_dir, sizeof(base_dir));
        }
        char next_path[512];
        usize bdir_len = (usize)cstr_len(base_dir);
        if (bdir_len > 0 && base_dir[bdir_len - 1] == '/') {
            cstr_fmt(next_path, sizeof(next_path), "%s%s", base_dir, v->browse_entries[pick_idx]);
        } else {
            cstr_fmt(next_path, sizeof(next_path), "%s/%s", base_dir, v->browse_entries[pick_idx]);
        }
        s8_copy_z(s8_from_cstr(next_path), st->picker_path, sizeof(st->picker_path));
        s8_copy_z(s8_from_cstr(next_path), st->last_browse_sent, sizeof(st->last_browse_sent));
        st->modal_choice = 0;
        st->modal_scroll = 0;
        if (m->browse_files) m->browse_files(st->picker_path, MEDIA_BROWSE_SOUNDFONT);
        return;
    }
    if ((ui_clicked(app, add_btn) || key_went_down(&app->input, KEY_ENTER)) && can_add) {
        if (m->soundfont_add) {
            b32 active_midi = (v->has_track && v->track_format == MEDIA_FMT_MIDI) ? 1 : 0;
            mp_record_media_undo(app, st);
            m->soundfont_add(v->browse_dir, active_midi, st->sf_picker_set_default);
            undo_commit(app);
        }
        st->modal = st->sf_picker_return_modal;
        ui_focus(app, NULL);
    }
}

internal b32 mp_draw_soundfonts_modal(App *app, AppState *st, const MediaAPI *m, const MediaView *v) {
    const UITheme *th = ui_theme();
    ui_push_font_px(app, 14.0f);
    i32 sw = Max(500, app->input.screen_w);
    i32 sh = Max(380, app->input.screen_h);
    i32 mw = Clamp(440, sw - 40, 580);
    i32 mh = Clamp(340, sh - 40, 460);

    b32 sf_open = 1;
    if (!ui_modal_begin(app, "mp_m_sf", (f32)mw, (f32)mh, mp_t(st, MP_STR_MODAL_SF_TITLE), &sf_open)) {
        if (st->sf_filter_buf[0] && key_went_down(&app->input, KEY_ESCAPE)) {
            st->sf_filter_buf[0] = '\0';
            st->sf_modal_scroll = 0;
            st->sf_modal_choice = 0;
        } else {
            st->modal = MODAL_NONE;
            ui_focus(app, NULL);
        }
        ui_pop_font_px(app);
        return 0;
    }

    i32 def_n = 0;
    i32 def_cur = 0;

    const MediaSoundFontEntry *auto_e = mp_find_sf_entry(v, v->sf_auto_path);
    b32 auto_is_opl3 = (auto_e == NULL) ? 1 : 0;

    cstr_fmt(g_mp_def_lbl_buf[def_n], sizeof(g_mp_def_lbl_buf[def_n]), mp_t(st, MP_STR_SF_AUTO_FMT),
             v->sf_auto_name[0] ? v->sf_auto_name : "OPL3 FM");
    g_mp_def_lbls[def_n] = g_mp_def_lbl_buf[def_n];
    {
        const char *auto_hint = mp_t(st, MP_STR_SF_TIP_AUTO_HINT);
        if (auto_e) {
            mp_format_sf_tooltip(st, auto_e, auto_hint,
                                 g_mp_sf_tip_buf[def_n], sizeof(g_mp_sf_tip_buf[def_n]));
        } else {
            mp_format_opl3_tooltip(st, auto_hint,
                                   g_mp_sf_tip_buf[def_n], sizeof(g_mp_sf_tip_buf[def_n]));
        }
        g_mp_def_tips[def_n] = g_mp_sf_tip_buf[def_n];
    }
    g_mp_def_refs[def_n][0] = '\0';
    def_n++;

    b32 def_is_opl3_explicit = cstr_eq(v->sf_default_ref, MEDIA_SF_OPL3_REF);
    if (!auto_is_opl3 || def_is_opl3_explicit) {
        s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_SF_OPL3_BUILT_IN)), g_mp_def_lbl_buf[def_n], sizeof(g_mp_def_lbl_buf[def_n]));
        g_mp_def_lbls[def_n] = g_mp_def_lbl_buf[def_n];
        mp_format_opl3_tooltip(st, mp_t(st, MP_STR_SF_TIP_SET_OPL3_DEF),
                               g_mp_sf_tip_buf[def_n], sizeof(g_mp_sf_tip_buf[def_n]));
        g_mp_def_tips[def_n] = g_mp_sf_tip_buf[def_n];
        s8_copy_z(s8_lit(MEDIA_SF_OPL3_REF), g_mp_def_refs[def_n], sizeof(g_mp_def_refs[def_n]));
        if (def_is_opl3_explicit) def_cur = def_n;
        def_n++;
    }

    for (u32 i = 0; i < v->sf_count && i < MEDIA_SF_MAX; ++i) {
        const MediaSoundFontEntry *e = &v->sf_entries[i];
        b32 is_explicit = (v->sf_default_ref[0] && cstr_eq(v->sf_default_ref, e->path)) ? 1 : 0;
        if (auto_e && cstr_eq(auto_e->path, e->path) && !is_explicit) continue;
        if (e->missing) {
            cstr_fmt(g_mp_def_lbl_buf[def_n], sizeof(g_mp_def_lbl_buf[def_n]), mp_t(st, MP_STR_SF_MISSING_FMT), e->name);
        } else {
            s8_copy_z(s8_from_cstr(e->name), g_mp_def_lbl_buf[def_n], sizeof(g_mp_def_lbl_buf[def_n]));
        }
        g_mp_def_lbls[def_n] = g_mp_def_lbl_buf[def_n];
        mp_format_sf_tooltip(st, e, mp_t(st, MP_STR_SF_TIP_SET_DEF),
                             g_mp_sf_tip_buf[def_n], sizeof(g_mp_sf_tip_buf[def_n]));
        g_mp_def_tips[def_n] = g_mp_sf_tip_buf[def_n];
        s8_copy_z(s8_from_cstr(e->path), g_mp_def_refs[def_n], sizeof(g_mp_def_refs[def_n]));
        if (is_explicit) def_cur = def_n;
        def_n++;
    }

    UIWidget *drow = ui_row(app, "mp_sfm_drow");
    drow->width = ui_fill();
    drow->height = ui_px(28);
    drow->gap = 8;
    ui_begin(app, drow);
    {
        UIWidget *dlbl = ui_label(app, "mp_sfm_dlbl", "%s", mp_t(st, MP_STR_MODAL_SF_DEFAULT_LBL));
        dlbl->height = ui_px(26);
        dlbl->color = th->text_muted;

        i32 next_def = def_cur;
        UIWidget *ddd = ui_dropdown_tips(app, "mp_sf_def_dd", &next_def, &st->sf_def_preview,
                                         g_mp_def_lbls, g_mp_def_tips, def_n);
        ddd->width = ui_fill();
        ddd->height = ui_px(26);
        {
            const char *cur_ref = (def_cur == 0) ? v->sf_auto_path : g_mp_def_refs[def_cur];
            const MediaSoundFontEntry *cur_e = (cur_ref && !cstr_eq(cur_ref, MEDIA_SF_OPL3_REF))
                                                   ? mp_find_sf_entry(v, cur_ref)
                                                   : NULL;
            const char *dhint = mp_t(st, MP_STR_SF_TIP_DEF_DESC);
            if (cur_e) {
                mp_format_sf_tooltip(st, cur_e, dhint,
                                     g_mp_sf_tip_scratch, sizeof(g_mp_sf_tip_scratch));
            } else {
                mp_format_opl3_tooltip(st, dhint,
                                       g_mp_sf_tip_scratch, sizeof(g_mp_sf_tip_scratch));
            }
            ui_tooltip(app, ddd, "%s", g_mp_sf_tip_scratch);
        }
        if (next_def != def_cur && next_def >= 0 && next_def < def_n && m->soundfont_set_default) {
            mp_record_media_undo(app, st);
            m->soundfont_set_default(g_mp_def_refs[next_def]);
            undo_commit(app);
        }
    }
    ui_end(app);

    b32 active_midi = (v->has_track && v->track_format == MEDIA_FMT_MIDI) ? 1 : 0;
    if (active_midi) {
        UIWidget *trow = ui_row(app, "mp_sfm_trow");
        trow->width = ui_fill();
        trow->height = ui_px(24);
        trow->gap = 8;
        ui_begin(app, trow);
        {
            const char *eff_n = v->track_sf_effective_name[0] ? v->track_sf_effective_name : "OPL3 FM";
            UIWidget *tlbl = ui_label(app, "mp_sfm_tlbl", mp_t(st, MP_STR_MODAL_SF_ACTIVE_FMT),
                                      eff_n,
                                      v->track_sf_is_override ? mp_t(st, MP_STR_MODAL_SF_PER_SONG) : mp_t(st, MP_STR_MODAL_SF_USING_DEF),
                                      v->track_sf_missing ? mp_t(st, MP_STR_MODAL_SF_FALLBACK_SUF) : "");
            tlbl->width = ui_fill();
            tlbl->height = ui_px(22);
            tlbl->font_px = 12.5f;
            tlbl->flags |= UI_ELLIPSIS;
            tlbl->color = v->track_sf_missing ? th->err : (v->track_sf_is_override ? th->ok : th->text_muted);

            if (v->track_sf_is_override) {
                UIWidget *clr = ui_button(app, "mp_sfm_tclr", "%s", mp_t(st, MP_STR_SF_USE_DEFAULT));
                ui_apply_role(clr, UI_ROLE_QUIET);
                clr->height = ui_px(22);
                clr->font_px = 12.0f;
                if (ui_clicked(app, clr) && m->soundfont_set_track) {
                    mp_record_media_undo(app, st);
                    m->soundfont_set_track("");
                    undo_commit(app);
                }
            }
        }
        ui_end(app);
    }

    /* Search bar (Ctrl+F focuses filter; Esc clears filter first before closing modal). */
    b32 sf_ctrl = (app->input.modifiers & MODIFIER_CTRL) != 0 || key_is_held(&app->input, KEY_CTRL);
    if (sf_ctrl && key_went_down(&app->input, 'f')) {
        st->sf_filter_focus_req = 1;
    }

    UIWidget *frow = ui_row(app, "mp_sfm_frow");
    frow->width = ui_fill();
    frow->height = ui_px(26);
    frow->gap = 6;
    ui_begin(app, frow);
    {
        UIWidget *flbl = ui_label(app, "mp_sfm_flbl", "%s", mp_t(st, MP_STR_MODAL_SF_SEARCH));
        flbl->height = ui_px(24);
        flbl->font_px = 12.5f;
        flbl->color = th->text_dim;

        UIWidget *ftb = ui_textbox(app, "mp_sfm_filter", st->sf_filter_buf, (i32)sizeof(st->sf_filter_buf));
        ftb->width = ui_fill();
        ftb->height = ui_px(24);
        ftb->font_px = 12.5f;
        ftb->tooltip = mp_t(st, MP_STR_SF_TIP_FILTER);
        if (st->sf_filter_focus_req) {
            ui_focus(app, ftb);
            st->sf_filter_focus_req = 0;
        }
        if (st->sf_filter_buf[0]) {
            UIWidget *fclr = ui_button(app, "mp_sfm_fclr", "\xc3\x97");
            ui_apply_role(fclr, UI_ROLE_QUIET);
            fclr->width = ui_px(24);
            fclr->height = ui_px(24);
            fclr->tooltip = mp_t(st, MP_STR_SF_TIP_FILTER_CLR);
            if (ui_clicked(app, fclr)) {
                st->sf_filter_buf[0] = '\0';
                st->sf_modal_scroll = 0;
                st->sf_modal_choice = 0;
            }
        }
    }
    ui_end(app);

    /* Fuzzy-filter & score-rank SoundFont catalog across name, bank, author, and path. */
    i32 sf_vis_idx[MEDIA_SF_MAX];
    i32 sf_vis_n = m->rank_soundfonts(v, st->sf_filter_buf, sf_vis_idx);
    b32 sf_has_q = (st->sf_filter_buf[0] != '\0') ? 1 : 0;
    char hdr_buf[160];
    if (sf_has_q) {
        cstr_fmt(hdr_buf, sizeof(hdr_buf), mp_t(st, MP_STR_MODAL_SF_HDR_MATCH),
                 sf_vis_n, v->sf_count);
    } else {
        cstr_fmt(hdr_buf, sizeof(hdr_buf),
                 mp_t(st, MP_STR_MODAL_SF_HDR_ALL),
                 v->sf_count);
    }
    UIWidget *hdr = ui_label(app, "mp_sfm_hdr", "%s", hdr_buf);
    hdr->width = ui_fill();
    hdr->flags |= UI_ELLIPSIS;
    hdr->font_px = 12.0f;
    hdr->color = th->text_dim;

    i32 list_max_rows = active_midi ? 5 : 6;
    b32 sf_kb_moved = 0;
    if (sf_vis_n > 0) {
        if (key_down_or_repeat(&app->input, KEY_DOWN)) {
            st->sf_modal_choice = (st->sf_modal_choice + 1) % sf_vis_n;
            sf_kb_moved = 1;
        }
        if (key_down_or_repeat(&app->input, KEY_UP)) {
            st->sf_modal_choice = (st->sf_modal_choice + sf_vis_n - 1) % sf_vis_n;
            sf_kb_moved = 1;
        }
        st->sf_modal_choice = Clamp(0, st->sf_modal_choice, sf_vis_n - 1);
        if (key_went_down(&app->input, KEY_ENTER)) {
            const MediaSoundFontEntry *sel = &v->sf_entries[sf_vis_idx[st->sf_modal_choice]];
            if (!sel->missing && (active_midi || !cstr_eq(v->sf_default_ref, sel->path))) {
                mp_record_media_undo(app, st);
                if (active_midi && m->soundfont_set_track) m->soundfont_set_track(sel->path);
                else if (m->soundfont_set_default) m->soundfont_set_default(sel->path);
                undo_commit(app);
            }
        }
        if (!ui_has_text_focus(app) && key_went_down(&app->input, KEY_DELETE) && m->soundfont_remove) {
            const MediaSoundFontEntry *sel = &v->sf_entries[sf_vis_idx[st->sf_modal_choice]];
            mp_record_media_undo(app, st);
            m->soundfont_remove(sel->path);
            undo_commit(app);
        }
    } else {
        st->sf_modal_choice = 0;
    }

    const i32 sf_row_step = 28;
    const f32 sf_view_h = (f32)(list_max_rows * sf_row_step);
    b32 sf_show_sb = (sf_vis_n > list_max_rows) ? 1 : 0;
    if (sf_kb_moved && sf_vis_n > 0) {
        ui_vlist_ensure_visible(&g_sfm_vlist, st->sf_modal_choice, sf_vis_n, sf_row_step, sf_view_h);
    }
    DrawRect sf_list_rect = g_sfm_has_sb_bounds
        ? draw_rect(Max(0, g_sfm_sb_bounds.x - 600), g_sfm_sb_bounds.y, 610, g_sfm_sb_bounds.h)
        : draw_rect(0, 0, app->input.screen_w, app->input.screen_h);
    UIVListResult sf_vr = ui_vlist_update(app, &g_sfm_vlist, sf_vis_n, sf_row_step, sf_view_h,
                                          sf_list_rect, sf_show_sb ? 10 : 0, 1, 0,
                                          &g_sfm_drag_mode, 1);
    if (sf_vr.thumb.hot || sf_vr.thumb.dragging) ui_set_cursor(app, UI_CURSOR_HAND);
    st->sf_modal_scroll = sf_vr.first_row;

    UIWidget *sbrow = ui_row(app, "mp_sfm_brow");
    sbrow->width = ui_fill();
    sbrow->height = ui_fill();
    sbrow->gap = sf_show_sb ? 6 : 0;
    ui_begin(app, sbrow);

    UIWidget *slist = ui_column(app, "mp_sfm_list");
    slist->width = ui_fill();
    slist->height = ui_fill();
    slist->gap = 2;
    slist->scroll_y = (f32)sf_vr.scroll_offset_px;
    ui_begin(app, slist);
    if (v->sf_count == 0u) {
        UIWidget *empty = ui_label(app, "mp_sfm_empty", "%s", mp_t(st, MP_STR_MODAL_SF_EMPTY));
        empty->width = ui_fill();
        empty->height = ui_px(26);
        empty->font_px = 12.5f;
        empty->color = th->text_muted;
    } else if (sf_vis_n == 0) {
        UIWidget *empty = ui_label(app, "mp_sfm_empty", mp_t(st, MP_STR_MODAL_SF_NO_MATCH), st->sf_filter_buf);
        empty->width = ui_fill();
        empty->height = ui_px(26);
        empty->font_px = 12.5f;
        empty->color = th->text_muted;
        empty->flags |= UI_ELLIPSIS;
    } else {
        i32 start_i = Clamp(0, sf_vr.first_row, sf_vis_n);
        i32 end_i = Clamp(start_i, sf_vr.end_row, sf_vis_n);
        for (i32 vi = start_i; vi < end_i; ++vi) {
            const MediaSoundFontEntry *e = &v->sf_entries[sf_vis_idx[vi]];
            i32 rel_row = vi - start_i;
            char rk[32];
            cstr_fmt(rk, sizeof(rk), "mp_sfr_%d", rel_row);
            UIWidget *row = ui_row(app, rk);
            row->width = ui_fill();
            row->height = ui_px(26);
            row->gap = 6;
            if (vi == st->sf_modal_choice) {
                row->flags |= UI_DRAW_BACKGROUND;
                row->background = th->row_hover;
            }
            ui_begin(app, row);

            const char *src_lbl = mp_sf_src_label(st, e);
            char sz_buf[24];
            if (e->missing) s8_copy_z(s8_lit("--"), sz_buf, sizeof(sz_buf));
            else mp_format_bytes_short(e->file_size, sz_buf, sizeof(sz_buf));

            b32 is_eff = active_midi && v->track_sf_effective_path[0] &&
                         cstr_eq(v->track_sf_effective_path, e->path);

            char bk[32];
            cstr_fmt(bk, sizeof(bk), "mp_sfb_%d", rel_row);
            UIWidget *btn = ui_button(app, bk, "%s%s", is_eff ? "\xe2\x96\xb8 " : "", e->name);
            ui_apply_role(btn, UI_ROLE_QUIET);
            btn->width = ui_fill();
            btn->height = ui_px(24);
            btn->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            if (is_eff) btn->flags |= UI_BOLD;
            btn->color = e->missing ? th->err : (is_eff ? th->ok : th->text);
            mp_format_sf_tooltip(st, e,
                                 active_midi ? mp_t(st, MP_STR_SF_TIP_USE_ACTIVE_MIDI)
                                             : mp_t(st, MP_STR_SF_TIP_SET_DEF),
                                 g_mp_sf_tip_scratch, sizeof(g_mp_sf_tip_scratch));
            ui_tooltip(app, btn, "%s", g_mp_sf_tip_scratch);
            if (e->missing) btn->flags |= UI_DISABLED;
            if (!e->missing && ui_clicked(app, btn)) {
                st->sf_modal_choice = vi;
                if (active_midi || !cstr_eq(v->sf_default_ref, e->path)) {
                    mp_record_media_undo(app, st);
                    if (active_midi && m->soundfont_set_track) {
                        m->soundfont_set_track(e->path);
                    } else if (m->soundfont_set_default) {
                        m->soundfont_set_default(e->path);
                    }
                    undo_commit(app);
                }
            }

            char sk[32];
            cstr_fmt(sk, sizeof(sk), "mp_sfs_%d", rel_row);
            UIWidget *slbl = ui_label(app, sk, "%s  %s", src_lbl, sz_buf);
            slbl->height = ui_px(24);
            slbl->font_px = 11.5f;
            slbl->flags |= UI_MONO;
            slbl->color = e->missing ? th->err : th->text_dim;

            char xk[32];
            cstr_fmt(xk, sizeof(xk), "mp_sfx_%d", rel_row);
            UIWidget *rm = ui_button(app, xk, "\xc3\x97");
            ui_apply_role(rm, UI_ROLE_QUIET);
            rm->width = ui_px(24);
            rm->height = ui_px(24);
            rm->color = th->text_dim;
            rm->color_hot = th->err;
            rm->tooltip = mp_t(st, MP_STR_SF_TIP_REMOVE);
            if (ui_clicked(app, rm) && m->soundfont_remove) {
                mp_record_media_undo(app, st);
                m->soundfont_remove(e->path);
                undo_commit(app);
            }
            ui_end(app);
        }
    }
    ui_end(app); /* slist */
    if (sf_show_sb) {
        UIWidget *sf_sb = ui_box(app, "mp_sfm_sb", UI_INTERACTIVE);
        sf_sb->width = ui_px(10.0f);
        sf_sb->height = ui_fill();
        MpModalSbDraw sbd;
        MemoryZero(&sbd, sizeof(sbd));
        f32 sf_content_px = (f32)sf_vis_n * (f32)sf_row_step;
        sbd.thumb_frac = (sf_content_px > 1.0f) ? (sf_view_h / sf_content_px) : 1.0f;
        sbd.scroll_frac = (sf_vr.max_scroll_px > 0.5f) ? (g_sfm_vlist.scroll_px / sf_vr.max_scroll_px) : 0.0f;
        sbd.hot = sf_vr.thumb.hot;
        sbd.dragging = sf_vr.thumb.dragging;
        sbd.out_bounds = &g_sfm_sb_bounds;
        sbd.out_has_bounds = &g_sfm_has_sb_bounds;
        ui_custom_draw(app, sf_sb, mp_draw_modal_sb, &sbd, sizeof(sbd));
    }
    ui_end(app); /* sbrow */

    UIWidget *arow = ui_row(app, "mp_sfm_acts");
    arow->width = ui_fill();
    arow->height = ui_px(28);
    arow->gap = 8;
    ui_begin(app, arow);
    {
        UIWidget *rsb = ui_button(app, "mp_sfm_rescan", "%s", mp_t(st, MP_STR_BTN_RESCAN));
        ui_apply_role(rsb, UI_ROLE_SECONDARY);
        rsb->height = ui_px(26);
        rsb->tooltip = mp_t(st, MP_STR_SF_TIP_RESCAN);
        if (ui_clicked(app, rsb) && m->soundfont_rescan) {
            m->soundfont_rescan();
        }

        UIWidget *addb = ui_button(app, "mp_sfm_add", "+ %s", mp_t(st, MP_STR_MODAL_SF_ADD));
        ui_apply_role(addb, UI_ROLE_SECONDARY);
        addb->height = ui_px(26);
        if (ui_clicked(app, addb)) {
            st->sf_picker_return_modal = MODAL_SOUNDFONTS;
            if (m && m->open_native_picker) {
                m->open_native_picker(MEDIA_BROWSE_SOUNDFONT, v->music_dir, active_midi, active_midi ? 0 : 1);
            } else {
                mp_open_sf_picker_modal(st, m, v, MODAL_SOUNDFONTS, active_midi ? 0 : 1);
            }
        }

        UIWidget *sp = ui_column(app, "mp_sfm_sp");
        sp->width = ui_fill();
        sp->height = ui_px(26);

        UIWidget *doneb = ui_button(app, "mp_sfm_done", "%s", mp_t(st, MP_STR_BTN_DONE));
        ui_apply_role(doneb, UI_ROLE_PRIMARY);
        doneb->height = ui_px(26);
        if (ui_clicked(app, doneb)) sf_open = 0;
    }
    ui_end(app);

    b32 esc_had_filter = (st->sf_filter_buf[0] != '\0' && key_went_down(&app->input, KEY_ESCAPE)) ? 1 : 0;
    ui_modal_end(app);
    ui_pop_font_px(app);
    if (!sf_open && st->modal == MODAL_SOUNDFONTS) {
        if (esc_had_filter) {
            st->sf_filter_buf[0] = '\0';
            st->sf_modal_scroll = 0;
            st->sf_modal_choice = 0;
            g_sfm_vlist.scroll_px = 0.0f;
            g_sfm_vlist.target_px = 0.0f;
        } else {
            st->modal = MODAL_NONE;
            ui_focus(app, NULL);
        }
    }
    return sf_vr.animating;
}

internal void mp_help_section_title(App *app, const char *key, const char *title, b32 compact) {
    const UITheme *th = ui_theme();
    UIWidget *lbl = ui_label(app, key, "%s", title);
    lbl->width = ui_fill();
    lbl->height = ui_px(compact ? 18.0f : 20.0f);
    lbl->font_px = compact ? 11.5f : 12.0f;
    lbl->flags |= UI_BOLD | UI_ELLIPSIS;
    lbl->color = th->ok;
}

internal void mp_help_key_row(App *app, const char *rk, const char *kk, const char *dk,
                              const char *keycap, const char *desc, b32 compact) {
    const UITheme *th = ui_theme();
    f32 rh = compact ? 22.0f : 26.0f;
    f32 ih = compact ? 20.0f : 24.0f;
    UIWidget *row = ui_row(app, rk);
    row->width = ui_fill();
    row->height = ui_px(rh);
    row->gap = compact ? 8.0f : 10.0f;
    ui_begin(app, row);
    {
        UIWidget *kp = ui_label(app, kk, "%s", keycap);
        kp->width = ui_px(compact ? 100.0f : 112.0f);
        kp->height = ui_px(ih);
        kp->pad_x = 6.0f;
        kp->font_px = compact ? 11.5f : 12.0f;
        kp->flags |= UI_MONO | UI_ALIGN_CENTER | UI_DRAW_BACKGROUND | UI_ELLIPSIS;
        kp->background = th->chrome_bg;
        kp->border = th->seam;
        kp->color = th->text;

        UIWidget *dl = ui_label(app, dk, "%s", desc);
        dl->width = ui_fill();
        dl->height = ui_px(ih);
        dl->font_px = compact ? 12.0f : 13.0f;
        dl->flags |= UI_ELLIPSIS;
        dl->color = th->text_muted;
    }
    ui_end(app);
}

internal void mp_help_tip_line(App *app, const char *key, const char *text, b32 compact) {
    const UITheme *th = ui_theme();
    UIWidget *tl = ui_label(app, key, "\xe2\x80\xa2  %s", text);
    tl->width = ui_fill();
    tl->height = ui_px(compact ? 20.0f : 24.0f);
    tl->font_px = compact ? 12.0f : 13.0f;
    tl->flags |= UI_ELLIPSIS;
    tl->color = th->text_muted;
}

internal void mp_draw_help_modal(App *app, AppState *st) {
    const UITheme *th = ui_theme();
    ui_push_font_px(app, 14.0f);
    i32 sw = Max(500, app->input.screen_w);
    i32 sh = Max(380, app->input.screen_h);
    i32 mw = Clamp(560, sw - 48, 860);
    i32 mh = Clamp(440, sh - 36, 550);
    b32 compact = (mh < 530);

    b32 help_open = 1;
    if (!ui_modal_begin(app, "mp_m_help", (f32)mw, (f32)mh, mp_t(st, MP_STR_HELP_TITLE), &help_open)) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        ui_pop_font_px(app);
        return;
    }

    UIWidget *grid = ui_row(app, "mp_h_grid");
    grid->width = ui_fill();
    grid->height = ui_fill();
    grid->gap = compact ? 10.0f : 14.0f;
    ui_begin(app, grid);
    {
        /* Left Card: Core Controls & Organization */
        UIWidget *left = ui_column(app, "mp_h_left");
        left->width = ui_fill();
        left->height = ui_fill();
        left->padding = compact ? 10.0f : 16.0f;
        left->gap = compact ? 4.0f : 7.0f;
        left->flags |= UI_DRAW_BACKGROUND;
        left->background = th->sunken_bg;
        left->border = th->seam;
        ui_begin(app, left);
        {
            mp_help_section_title(app, "mp_h_s1", mp_t(st, MP_STR_HELP_SEC_PLAYBACK), compact);
            mp_help_key_row(app, "mp_hr_1", "mp_hk_1", "mp_hd_1", "Space / K", mp_t(st, MP_STR_HELP_PLAY_PAUSE), compact);
            mp_help_key_row(app, "mp_hr_2", "mp_hk_2", "mp_hd_2", "Left / Right", mp_t(st, MP_STR_HELP_SEEK5), compact);
            mp_help_key_row(app, "mp_hr_3", "mp_hk_3", "mp_hd_3", "Shift+N / P", mp_t(st, MP_STR_HELP_PREV_NEXT), compact);
            mp_help_key_row(app, "mp_hr_4", "mp_hk_4", "mp_hd_4", "Up / Down", mp_t(st, MP_STR_HELP_VOLUME), compact);
            mp_help_key_row(app, "mp_hr_5", "mp_hk_5", "mp_hd_5", "R  /  S", mp_t(st, MP_STR_HELP_REPEAT_SHUFFLE), compact);

            UIWidget *gap1 = ui_column(app, "mp_h_g1");
            gap1->width = ui_fill();
            gap1->height = ui_px(compact ? 6.0f : 12.0f);

            mp_help_section_title(app, "mp_h_s2", mp_t(st, MP_STR_HELP_SEC_LIBRARY), compact);
            mp_help_key_row(app, "mp_hr_6", "mp_hk_6", "mp_hd_6", "Ctrl+F / /", mp_t(st, MP_STR_HELP_FILTER), compact);
            mp_help_key_row(app, "mp_hr_7", "mp_hk_7", "mp_hd_7", "Gutter ->", mp_t(st, MP_STR_HELP_GUTTER_ADD), compact);
            mp_help_key_row(app, "mp_hr_8", "mp_hk_8", "mp_hd_8", "Drag Row", mp_t(st, MP_STR_HELP_REORDER), compact);
            mp_help_key_row(app, "mp_hr_9", "mp_hk_9", "mp_hd_9", "x  /  Del", mp_t(st, MP_STR_HELP_REMOVE), compact);
            mp_help_key_row(app, "mp_hr_10", "mp_hk_10", "mp_hd_10", "Ctrl+Z / Y", mp_t(st, MP_STR_HELP_UNDO), compact);
        }
        ui_end(app);

        /* Right Card: Drag & Drop, Audio Tools & Quick Access */
        UIWidget *right = ui_column(app, "mp_h_right");
        right->width = ui_fill();
        right->height = ui_fill();
        right->padding = compact ? 10.0f : 16.0f;
        right->gap = compact ? 3.0f : 5.0f;
        right->flags |= UI_DRAW_BACKGROUND;
        right->background = th->sunken_bg;
        right->border = th->seam;
        ui_begin(app, right);
        {
            mp_help_section_title(app, "mp_h_s3", mp_t(st, MP_STR_HELP_SEC_DROP), compact);
            mp_help_tip_line(app, "mp_ht_1", mp_t(st, MP_STR_HELP_DROP_LIB), compact);
            mp_help_tip_line(app, "mp_ht_2", mp_t(st, MP_STR_HELP_DROP_PL), compact);
            mp_help_tip_line(app, "mp_ht_3", mp_t(st, MP_STR_HELP_DROP_SF), compact);

            UIWidget *gap2 = ui_column(app, "mp_h_g2");
            gap2->width = ui_fill();
            gap2->height = ui_px(compact ? 6.0f : 10.0f);

            mp_help_section_title(app, "mp_h_s4", mp_t(st, MP_STR_HELP_SEC_CROP), compact);
            mp_help_tip_line(app, "mp_ht_4", mp_t(st, MP_STR_HELP_TIP_HOVER), compact);
            mp_help_tip_line(app, "mp_ht_5", mp_t(st, MP_STR_HELP_TIP_IO), compact);
            mp_help_tip_line(app, "mp_ht_6", mp_t(st, MP_STR_HELP_TIP_HDR), compact);
            mp_help_tip_line(app, "mp_ht_7", mp_t(st, MP_STR_HELP_TIP_MIDI), compact);

            UIWidget *gap3 = ui_column(app, "mp_h_g3");
            gap3->width = ui_fill();
            gap3->height = ui_px(compact ? 6.0f : 10.0f);

            mp_help_section_title(app, "mp_h_s5", mp_t(st, MP_STR_HELP_SEC_GENERAL), compact);
            mp_help_key_row(app, "mp_hr_11", "mp_hk_11", "mp_hd_11", "Ctrl+O", mp_t(st, MP_STR_HELP_OPEN_FOLDER), compact);
            mp_help_key_row(app, "mp_hr_12", "mp_hk_12", "mp_hd_12", "Ctrl+P", mp_t(st, MP_STR_HELP_PALETTE), compact);
            mp_help_key_row(app, "mp_hr_13", "mp_hk_13", "mp_hd_13", "F1  /  ?", mp_t(st, MP_STR_HELP_HELP), compact);
        }
        ui_end(app);
    }
    ui_end(app);

    UIWidget *frow = ui_row(app, "mp_h_foot");
    frow->width = ui_fill();
    frow->height = ui_px(26.0f);
    frow->gap = 8.0f;
    ui_begin(app, frow);
    {
        UIWidget *hint = ui_label(app, "mp_h_hint", "%s", mp_t(st, MP_STR_HELP_FOOT_HINT));
        hint->width = ui_fill();
        hint->height = ui_px(24.0f);
        hint->font_px = 12.0f;
        hint->color = th->text_dim;

        UIWidget *done = ui_button(app, "mp_h_done", "%s", mp_t(st, MP_STR_HELP_GOT_IT));
        ui_apply_role(done, UI_ROLE_PRIMARY);
        done->height = ui_px(26.0f);
        if (ui_clicked(app, done)) help_open = 0;
    }
    ui_end(app);

    ui_modal_end(app);
    ui_pop_font_px(app);
    if (!help_open && st->modal == MODAL_HELP) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
    }
}

internal b32 mp_draw_options_modal(App *app, AppState *st, const MediaAPI *m) {
    const UITheme *th = ui_theme();
    ui_push_font_px(app, 14.0f);
    i32 sw = Max(460, app->input.screen_w);
    i32 sh = Max(360, app->input.screen_h);
    i32 mw = Clamp(380, sw - 48, 430);
    i32 mh = Clamp(320, sh - 40, 356);

    b32 opt_open = 1;
    if (!ui_modal_begin(app, "mp_m_options", (f32)mw, (f32)mh, mp_t(st, MP_STR_MODAL_OPT_TITLE), &opt_open)) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        ui_pop_font_px(app);
        return 0;
    }

    b32 live_changed = 0;
    const f32 lbl_w = 110.0f;
    const f32 row_h = 28.0f;

    /* Theme (live-preview, localized) */
    i32 prev_theme_pre = st->theme_preview;
    const char *theme_labels[UI_THEME_COUNT] = {
        mp_t(st, MP_STR_THEME_SLATE_DARK),
        mp_t(st, MP_STR_THEME_PAPER_LIGHT),
        mp_t(st, MP_STR_THEME_MIDNIGHT),
        mp_t(st, MP_STR_THEME_HIGH_CONTRAST),
    };
    UIWidget *r_th = ui_row(app, "mp_opt_r_th");
    r_th->width = ui_fill();
    r_th->height = ui_px(row_h);
    r_th->gap = 8;
    ui_begin(app, r_th);
    {
        UIWidget *l = ui_label(app, "mp_opt_l_th", "%s", mp_t(st, MP_STR_OPT_THEME_LBL));
        l->width = ui_px(lbl_w);
        l->height = ui_px(row_h);
        l->color = th->text_muted;

        ui_push_size(app, ui_fill(), ui_px(row_h));
        b32 th_comm = 0;
        ui_theme_dropdown_ex(app, "mp_theme_dd", &st->theme_idx, &st->theme_preview,
                             theme_labels, mp_t(st, MP_STR_TIP_THEME), &th_comm);
        ui_pop_size(app);
        if (th_comm && m && m->set_theme_id) {
            m->set_theme_id(st->theme_idx);
        }
    }
    ui_end(app);
    if (st->theme_preview != prev_theme_pre || st->theme_idx != st->theme_last) live_changed = 1;

    /* Font Size (live-preview, pinned to 14px) */
    i32 prev_font_pre = st->font_preview_idx;
    UIWidget *r_fn = ui_row(app, "mp_opt_r_fn");
    r_fn->width = ui_fill();
    r_fn->height = ui_px(row_h);
    r_fn->gap = 8;
    ui_begin(app, r_fn);
    {
        UIWidget *l = ui_label(app, "mp_opt_l_fn", "%s", mp_t(st, MP_STR_OPT_FONT_LBL));
        l->width = ui_px(lbl_w);
        l->height = ui_px(row_h);
        l->color = th->text_muted;

        UIWidget *font_dd = ui_dropdown(app, "mp_font_dd", &st->font_idx, &st->font_preview_idx,
                                        MP_FONT_LABELS, MP_FONT_COUNT);
        font_dd->width = ui_fill();
        font_dd->height = ui_px(row_h);
        font_dd->tooltip = mp_t(st, MP_STR_TIP_FONT);
    }
    ui_end(app);
    if (st->font_preview_idx != prev_font_pre || st->font_idx != st->last_font_idx) live_changed = 1;

    /* Language (live-preview, native endonyms) */
    i32 prev_lang_pre = st->lang_preview_idx;
    i32 prev_lang_idx = st->lang_idx;
    UIWidget *r_lg = ui_row(app, "mp_opt_r_lg");
    r_lg->width = ui_fill();
    r_lg->height = ui_px(row_h);
    r_lg->gap = 8;
    ui_begin(app, r_lg);
    {
        UIWidget *l = ui_label(app, "mp_opt_l_lg", "%s", mp_t(st, MP_STR_OPT_LANG_LBL));
        l->width = ui_px(lbl_w);
        l->height = ui_px(row_h);
        l->color = th->text_muted;

        UIWidget *lang_dd = ui_dropdown(app, "mp_lang_dd", &st->lang_idx, &st->lang_preview_idx,
                                        MP_LOCALE_NAMES, MP_LOCALE_COUNT);
        lang_dd->width = ui_fill();
        lang_dd->height = ui_px(row_h);
        lang_dd->tooltip = mp_t(st, MP_STR_TIP_LANG);
    }
    ui_end(app);
    if (st->lang_idx != prev_lang_idx) {
        i32 next_lang = Clamp(0, st->lang_idx, MP_LOCALE_COUNT - 1);
        st->lang_idx = prev_lang_idx;
        undo_push(app, &st->lang_idx, sizeof(st->lang_idx));
        st->lang_idx = next_lang;
        st->last_lang_idx = next_lang;
        st->lang_preview_idx = next_lang;
        undo_commit(app);
        if (m && m->set_lang) m->set_lang(MP_LOCALES[next_lang].code);
    }
    if (st->lang_preview_idx != prev_lang_pre || st->lang_idx != prev_lang_idx) live_changed = 1;

    ui_separator_h(app, "mp_opt_sep1");

    /* Playback & UI Toggles (all persisted + undoable) */
    b32 norm_val = st->normalize ? 1 : 0;
    UIWidget *cb_norm = ui_checkbox(app, "mp_norm", &norm_val, mp_t(st, MP_STR_OPT_NORM_CB));
    cb_norm->width = ui_fill();
    cb_norm->height = ui_px(24.0f);
    cb_norm->tooltip = st->normalize ? mp_t(st, MP_STR_TIP_NORM_ON) : mp_t(st, MP_STR_TIP_NORM_OFF);
    if (norm_val != (st->normalize ? 1 : 0)) {
        undo_push(app, &st->normalize, sizeof(st->normalize));
        st->normalize = norm_val ? 1 : 0;
        st->last_normalize = st->normalize;
        undo_commit(app);
        if (m && m->set_normalize) m->set_normalize(st->normalize);
    }

    b32 ap_val = st->autoplay_on_launch ? 1 : 0;
    UIWidget *cb_ap = ui_checkbox(app, "mp_opt_autoplay", &ap_val, mp_t(st, MP_STR_OPT_AUTOPLAY_CB));
    cb_ap->width = ui_fill();
    cb_ap->height = ui_px(24.0f);
    if (ap_val != (st->autoplay_on_launch ? 1 : 0)) {
        undo_push(app, &st->autoplay_on_launch, sizeof(st->autoplay_on_launch));
        st->autoplay_on_launch = ap_val ? 1 : 0;
        st->last_autoplay_on_launch = st->autoplay_on_launch;
        undo_commit(app);
        if (m && m->set_autoplay) m->set_autoplay(st->autoplay_on_launch);
    }

    b32 sb_val = st->show_seek_btns ? 1 : 0;
    UIWidget *cb_sb = ui_checkbox(app, "mp_opt_seek_btns", &sb_val, mp_t(st, MP_STR_OPT_SEEK_BTNS_CB));
    cb_sb->width = ui_fill();
    cb_sb->height = ui_px(24.0f);
    if (sb_val != (st->show_seek_btns ? 1 : 0)) {
        undo_push(app, &st->show_seek_btns, sizeof(st->show_seek_btns));
        st->show_seek_btns = sb_val ? 1 : 0;
        st->last_show_seek_btns = st->show_seek_btns;
        undo_commit(app);
        if (m && m->set_show_seek_btns) m->set_show_seek_btns(st->show_seek_btns);
    }

    ui_separator_h(app, "mp_opt_sep2");

    /* Bottom action row: MIDI SoundFonts settings + Done */
    UIWidget *frow = ui_row(app, "mp_opt_foot");
    frow->width = ui_fill();
    frow->height = ui_px(28.0f);
    frow->gap = 8;
    ui_begin(app, frow);
    {
        UIWidget *midi_btn = ui_button(app, "mp_opt_midi", "%s", mp_t(st, MP_STR_OPT_MIDI_BTN));
        ui_apply_role(midi_btn, UI_ROLE_SECONDARY);
        midi_btn->height = ui_px(26.0f);
        if (ui_clicked(app, midi_btn)) {
            mp_open_soundfonts_modal(st, m);
        }

        UIWidget *sp = ui_column(app, "mp_opt_sp");
        sp->width = ui_fill();
        sp->height = ui_px(26.0f);

        UIWidget *done_btn = ui_button(app, "mp_opt_done", "%s", mp_t(st, MP_STR_BTN_DONE));
        ui_apply_role(done_btn, UI_ROLE_PRIMARY);
        done_btn->height = ui_px(26.0f);
        if (ui_clicked(app, done_btn)) opt_open = 0;
    }
    ui_end(app);

    ui_modal_end(app);
    ui_pop_font_px(app);
    if (!opt_open && st->modal == MODAL_OPTIONS) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
    }
    return live_changed;
}

void setup(App *app, AppState *st) {
    app->window.title = "Music Player";
    app->window.size = (Vec2){ 1200.0f, 760.0f };
    app->text.size = 14.0f;

    st->initialized = 1;
    st->split_ratio = 0.62f;
    mp_init_default_col_widths(st->col_widths);
    mp_init_default_col_widths(st->last_col_widths);
    st->col_mask = MEDIA_COL_DEFAULT;
    st->last_col_mask = MEDIA_COL_DEFAULT;
    st->col_profile_idx = MP_PROFILE_MINIMAL;
    st->col_profile_preview = MP_PROFILE_MINIMAL;
    st->col_menu_open = 0;
    st->col_drag_slot = -1;
    st->sort_col = MEDIA_SORT_CREATED;
    st->sort_desc = 1;
    st->date_mode = 0;
    st->last_date_mode = 0;
    st->paint_last_row = -1;
    st->paint_rm_start = -1;
    st->pl_drag_from = -1;
    st->volume = 0.65f;
    st->muted = 0;
    st->loop_mode = MEDIA_LOOP_OFF;
    st->shuffle = 0;
    st->normalize = 0;
    st->autoplay_on_launch = 0;
    st->last_volume = st->volume;
    st->last_muted = st->muted;
    st->last_loop_mode = st->loop_mode;
    st->last_shuffle = st->shuffle;
    st->last_normalize = st->normalize;
    st->last_autoplay_on_launch = st->autoplay_on_launch;
    st->sf_dd_preview = -1;
    st->sf_def_preview = -1;
    st->sf_picker_return_modal = MODAL_NONE;
    st->sf_picker_set_default = 0;
    st->sf_modal_scroll = 0;
    st->last_play_source = MEDIA_SOURCE_NONE;
    st->last_lib_playing_idx = -1;
    st->last_pl_playing_idx = -1;
    st->modal = MODAL_NONE;
    st->font_idx = MP_FONT_DEFAULT;
    st->font_preview_idx = MP_FONT_DEFAULT;
    st->last_font_idx = MP_FONT_DEFAULT;
    st->theme_idx = UI_THEME_SLATE_DARK;
    st->theme_preview = UI_THEME_SLATE_DARK;
    st->theme_last = UI_THEME_SLATE_DARK;
    st->theme_synced = 0;
    st->lang_idx = 0;
    st->lang_preview_idx = 0;
    st->last_lang_idx = 0;
    st->lang_synced = 0;
    s8_copy_z(s8_lit("Music Player"), st->title_buf, sizeof(st->title_buf));

    if (app->host && app->host->media && app->host->media->set_app_name) {
        app->host->media->set_app_name("musicplayer");
    }
}

/* Concise Tufte multi-line hover tooltip: shows all 5 standard tags + custom/extended tags
 * on both Library and Playlist rows even when tag columns are hidden. */
internal b32 mp_format_track_tooltip(const AppState *st, const MediaAPI *m, const MediaView *v, const MediaRow *row,
                                     b32 always_show_name, char *out, usize cap) {
    if (!out || cap == 0u || !row) return 0;
    out[0] = '\0';
    b32 has_tags = m->row_has_tags(row);
    if (!row->missing && !has_tags && !row->has_crop && !row->is_external && !always_show_name) return 0;

    StrBuf sb = sb_from_buf(out, (u64)cap);
    if (row->missing) {
        char exp_p[MEDIA_PATH_MAX];
        m->format_expected_path(v, row, exp_p, sizeof(exp_p));
        sb_cstr(&sb, mp_t(st, MP_STR_TIP_TRACK_MISSING_HDR));
        sb_cstr(&sb, exp_p);
    } else if (row->title[0]) {
        sb_cstr(&sb, row->title);
        sb_cstr(&sb, "  (");
        sb_cstr(&sb, row->name);
        sb_cstr(&sb, ")");
    } else {
        sb_cstr(&sb, row->name);
    }

    if (row->artist[0] || row->album[0] || row->genre[0] || row->year > 0u) {
        sb_char(&sb, '\n');
        b32 first = 1;
        if (row->artist[0]) {
            sb_cstr(&sb, mp_t(st, MP_STR_TIP_TRACK_ARTIST));
            sb_cstr(&sb, row->artist);
            first = 0;
        }
        if (row->album[0]) {
            if (!first) sb_cstr(&sb, "  \xc2\xb7  ");
            sb_cstr(&sb, mp_t(st, MP_STR_TIP_TRACK_ALBUM));
            sb_cstr(&sb, row->album);
            if (row->year > 0u) {
                char yb[12];
                cstr_fmt(yb, sizeof(yb), " (%u)", (u32)row->year);
                sb_cstr(&sb, yb);
            }
            first = 0;
        } else if (row->year > 0u) {
            if (!first) sb_cstr(&sb, "  \xc2\xb7  ");
            char yb[24];
            cstr_fmt(yb, sizeof(yb), mp_t(st, MP_STR_TIP_TRACK_YEAR), (u32)row->year);
            sb_cstr(&sb, yb);
            first = 0;
        }
        if (row->genre[0]) {
            if (!first) sb_cstr(&sb, "  \xc2\xb7  ");
            sb_cstr(&sb, mp_t(st, MP_STR_TIP_TRACK_GENRE));
            sb_cstr(&sb, row->genre);
        }
    }

    if (row->extra_tags[0]) {
        const char *p = row->extra_tags;
        i32 pair_i = 0;
        while (*p && sb.len + 12u < sb.cap) {
            const char *sep = cstr_find_char(p, '\x1f');
            const char *end = sep ? sep : (p + cstr_len(p));
            const char *eq = cstr_find_char(p, '=');
            if (eq && eq > p && eq < end) {
                char kbuf[MEDIA_CUSTOM_KEY_MAX];
                char klbl[MEDIA_CUSTOM_KEY_MAX];
                usize kl = Min((usize)(eq - p), sizeof(kbuf) - 1u);
                MemoryCopy(kbuf, p, kl);
                kbuf[kl] = '\0';
                mp_format_tag_key_label(kbuf, klbl, sizeof(klbl));
                sb_cstr(&sb, (pair_i % 3 == 0) ? "\n" : "  \xc2\xb7  ");
                sb_cstr(&sb, klbl);
                sb_cstr(&sb, ": ");
                sb_s8(&sb, s8_from_parts((const u8 *)(eq + 1), (isize)(end - (eq + 1))));
                pair_i++;
            }
            if (!sep) break;
            p = sep + 1;
        }
    }

    if (row->has_crop && !row->missing) {
        char cs_s[20], ce_s[20];
        mp_format_time((f64)row->crop_start_sec, cs_s, sizeof(cs_s));
        f32 eff_end = (row->crop_end_sec > row->crop_start_sec + 0.05f) ? row->crop_end_sec : row->duration_sec;
        mp_format_time((f64)eff_end, ce_s, sizeof(ce_s));
        sb_cstr(&sb, mp_t(st, MP_STR_TIP_TRACK_CROP));
        sb_cstr(&sb, cs_s);
        sb_cstr(&sb, " \xe2\x80\x93 ");
        sb_cstr(&sb, ce_s);
    }
    if (row->is_external) {
        sb_cstr(&sb, mp_t(st, MP_STR_TIP_TRACK_EXTERNAL));
    }
    return out[0] != '\0' ? 1 : 0;
}

internal void mp_draw_col_menu(App *app, AppState *st, const MediaAPI *m, const MediaView *v, b32 just_opened) {
    if (!st->col_menu_open) return;
    const UITheme *th = ui_theme();
    const f32 menu_fpx = 13.0f;
    ui_push_font_px(app, menu_fpx);

    static const struct { u32 bit; const char *key; MpStrId label_id; } STD_COLS[9] = {
        { MEDIA_COL_FILENAME, "mp_cm_filename", MP_STR_COL_FILENAME      },
        { MEDIA_COL_TAG_NAME, "mp_cm_tag_name", MP_STR_COL_NAME          },
        { MEDIA_COL_ARTIST,   "mp_cm_artist",   MP_STR_COL_ARTIST_AUTHOR },
        { MEDIA_COL_ALBUM,    "mp_cm_album",    MP_STR_COL_ALBUM         },
        { MEDIA_COL_TITLE,    "mp_cm_title",    MP_STR_COL_TITLE         },
        { MEDIA_COL_GENRE,    "mp_cm_genre",    MP_STR_COL_GENRE         },
        { MEDIA_COL_YEAR,     "mp_cm_year",     MP_STR_COL_YEAR          },
        { MEDIA_COL_LENGTH,   "mp_cm_len",      MP_STR_COL_LENGTH        },
        { MEDIA_COL_DATE,     "mp_cm_date",     MP_STR_COL_DATE          },
    };

    i32 row_h = 24;
    i32 gap_px = 1;
    i32 pad_px = 6;
    i32 chdr_h = row_h - 2;
    i32 sw = Max(320, app->input.screen_w);
    i32 sh = Max(240, app->input.screen_h);

    /* Base section: 1 profile dropdown + 1px sep + 9 standard checkboxes + 1 "Date shows" button. */
    i32 base_inner_h = row_h + gap_px + 1 + gap_px + 10 * row_h + 9 * gap_px;
    i32 custom_avail = Min((i32)v->custom_tag_key_count, 8);
    i32 custom_n = 0;
    if (custom_avail > 0) {
        /* Custom section overhead: gap + 1px sep + gap + chdr_h. */
        i32 max_menu_h = Max(120, sh - 12);
        i32 rem_h = max_menu_h - (pad_px * 2 + 2 + base_inner_h + gap_px + 1 + gap_px + chdr_h);
        i32 fit_custom = (rem_h > 0) ? (rem_h / (row_h + gap_px)) : 0;
        custom_n = Clamp(0, fit_custom, custom_avail);
    }

    i32 inner_h = base_inner_h;
    if (custom_n > 0) {
        inner_h += gap_px + 1 + gap_px + chdr_h + custom_n * (gap_px + row_h);
    }
    i32 menu_h = pad_px * 2 + inner_h + 2;

    char dm_mod_buf[64], dm_add_buf[64];
    cstr_fmt(dm_mod_buf, sizeof(dm_mod_buf), mp_t(st, MP_STR_COL_MENU_DATE_SHOWS), mp_t(st, MP_STR_COL_MODIFIED));
    cstr_fmt(dm_add_buf, sizeof(dm_add_buf), mp_t(st, MP_STR_COL_MENU_DATE_SHOWS), mp_t(st, MP_STR_COL_ADDED));
    f32 max_tw = Max(ui_measure_text_px(app, FONT_REGULAR, menu_fpx, dm_mod_buf, -1),
                     ui_measure_text_px(app, FONT_REGULAR, menu_fpx, dm_add_buf, -1));
    for (i32 i = 0; i < 9; ++i) {
        f32 tw = ui_measure_text_px(app, FONT_REGULAR, menu_fpx, mp_t(st, STD_COLS[i].label_id), -1) + 22.0f;
        if (tw > max_tw) max_tw = tw;
    }
    for (i32 i = 0; i < custom_n; ++i) {
        const char *ckey = v->custom_tag_keys[i];
        if (!ckey[0]) continue;
        char wlbl[MEDIA_CUSTOM_KEY_MAX];
        mp_format_tag_key_label(ckey, wlbl, sizeof(wlbl));
        f32 tw = ui_measure_text_px(app, FONT_REGULAR, menu_fpx, wlbl, -1) + 22.0f;
        if (tw > max_tw) max_tw = tw;
    }
    i32 menu_w = Clamp(188, (i32)(max_tw + 0.999f) + pad_px * 2 + 18, Min(320, sw - 12));
    i32 mx0 = Clamp(6, st->col_menu_x, Max(6, sw - menu_w - 6));
    i32 my0 = Clamp(6, st->col_menu_y, Max(6, sh - menu_h - 6));

    b32 dd_open = ui_dropdown_is_open(app);
    b32 click_outside = !just_opened && !dd_open &&
                        (mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT) ||
                         mouse_button_went_down(&app->input, MOUSE_BUTTON_RIGHT)) &&
                        (app->input.mouse_x < (f32)mx0 || app->input.mouse_x >= (f32)(mx0 + menu_w) ||
                         app->input.mouse_y < (f32)my0 || app->input.mouse_y >= (f32)(my0 + menu_h));
    if ((!dd_open && key_went_down(&app->input, KEY_ESCAPE)) || click_outside) {
        st->col_menu_open = 0;
        st->col_profile_preview = st->col_profile_idx;
        ui_pop_font_px(app);
        return;
    }

    UIWidget *pop = ui_column(app, "mp_col_menu");
    pop->flags |= UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND | UI_SHADOW;
    pop->x = mx0;
    pop->y = my0;
    pop->width = ui_px((f32)menu_w);
    pop->height = ui_px((f32)menu_h);
    pop->padding = (f32)pad_px;
    pop->gap = (f32)gap_px;
    pop->background = th->chrome_bg;
    pop->border = th->border;
    pop->radius = 4.0f;
    ui_begin(app, pop);

    /* Live-preview Column Profile dropdown at the top of the column menu. */
    i32 prof_choice = st->col_profile_idx;
    i32 prof_count = (st->col_profile_idx == MP_PROFILE_CUSTOM) ? (MP_PROFILE_COUNT + 1) : MP_PROFILE_COUNT;
    const char *prof_lbls[MP_PROFILE_COUNT + 1] = {
        mp_t(st, MP_STR_PROF_MINIMAL),
        mp_t(st, MP_STR_PROF_ARTIST),
        mp_t(st, MP_STR_PROF_ALBUM),
        mp_t(st, MP_STR_PROF_FULL),
        mp_t(st, MP_STR_PROF_CUSTOM),
    };
    UIWidget *prof_dd = ui_dropdown(app, "mp_col_profile_dd", &prof_choice, &st->col_profile_preview,
                                    prof_lbls, prof_count);
    prof_dd->width = ui_fill();
    prof_dd->height = ui_px((f32)row_h);
    prof_dd->background = th->panel_bg;
    prof_dd->border = th->seam;
    prof_dd->color = th->text_muted;
    prof_dd->tooltip = mp_t(st, MP_STR_TIP_COL_PROFILE);
    if (prof_choice != st->col_profile_idx && prof_choice >= 0 && prof_choice < MP_PROFILE_COUNT) {
        u32 next_mask = MP_COL_PROFILES[prof_choice].mask;
        undo_push(app, &st->col_mask, sizeof(st->col_mask));
        undo_push(app, &st->col_profile_idx, sizeof(st->col_profile_idx));
        st->col_mask = next_mask;
        st->last_col_mask = next_mask;
        st->col_profile_idx = prof_choice;
        st->col_profile_preview = prof_choice;
        undo_commit(app);
        if (m->set_columns) m->set_columns(st->col_mask, st->date_mode, st->custom_col_key);
    }
    ui_separator_h(app, "mp_cm_psep");

    for (i32 i = 0; i < 9; ++i) {
        b32 on = (st->col_mask & STD_COLS[i].bit) != 0u;
        b32 prev = on;
        UIWidget *cb = ui_checkbox(app, STD_COLS[i].key, &on, mp_t(st, STD_COLS[i].label_id));
        cb->width = ui_fill();
        cb->height = ui_px((f32)row_h);
        cb->flags |= UI_ELLIPSIS;
        if (STD_COLS[i].bit == MEDIA_COL_TAG_NAME) {
            cb->tooltip = mp_t(st, MP_STR_TIP_COL_TAG_NAME);
        }
        if (on != prev) {
            undo_push(app, &st->col_mask, sizeof(st->col_mask));
            if (on) st->col_mask |= STD_COLS[i].bit;
            else st->col_mask &= ~STD_COLS[i].bit;
            st->last_col_mask = st->col_mask;
            st->col_profile_idx = mp_profile_for_mask(st->col_mask);
            st->col_profile_preview = st->col_profile_idx;
            undo_commit(app);
            if (m->set_columns) m->set_columns(st->col_mask, st->date_mode, st->custom_col_key);
        }
    }

    UIWidget *dm_btn = ui_button(app, "mp_cm_dmode", "%s",
                                 st->date_mode ? dm_mod_buf : dm_add_buf);
    ui_apply_role(dm_btn, UI_ROLE_QUIET);
    dm_btn->width = ui_fill();
    dm_btn->height = ui_px((f32)row_h);
    dm_btn->pad_x = 6.0f;
    dm_btn->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
    dm_btn->color = th->text_muted;
    if (ui_clicked(app, dm_btn)) {
        i32 next_dm = !st->date_mode;
        undo_push(app, &st->date_mode, sizeof(st->date_mode));
        st->date_mode = next_dm;
        st->last_date_mode = next_dm;
        if (st->sort_col == MEDIA_SORT_CREATED || st->sort_col == MEDIA_SORT_MODIFIED) {
            undo_push(app, &st->sort_col, sizeof(st->sort_col));
            st->sort_col = next_dm ? MEDIA_SORT_MODIFIED : MEDIA_SORT_CREATED;
            if (m->set_sort) m->set_sort((u32)st->sort_col, st->sort_desc);
        }
        undo_commit(app);
        if (m->set_columns) m->set_columns(st->col_mask, st->date_mode, st->custom_col_key);
    }

    if (custom_n > 0) {
        ui_separator_h(app, "mp_cm_sep");
        UIWidget *chdr = ui_label(app, "mp_cm_chdr", "%s", mp_t(st, MP_STR_COL_MENU_CUSTOM_TAGS));
        chdr->width = ui_fill();
        chdr->height = ui_px((f32)chdr_h);
        chdr->pad_x = 4.0f;
        chdr->flags |= UI_BOLD | UI_ALIGN_LEFT;
        chdr->color = th->text_muted;

        for (i32 i = 0; i < custom_n; ++i) {
            const char *ckey = v->custom_tag_keys[i];
            if (!ckey[0]) continue;
            b32 active = ((st->col_mask & MEDIA_COL_CUSTOM) != 0u) && cstr_eq(st->custom_col_key, ckey);
            b32 prev = active;
            char wkey[32], wlbl[MEDIA_CUSTOM_KEY_MAX];
            cstr_fmt(wkey, sizeof(wkey), "mp_cm_x_%d", i);
            mp_format_tag_key_label(ckey, wlbl, sizeof(wlbl));
            UIWidget *cb = ui_checkbox(app, wkey, &active, wlbl);
            cb->width = ui_fill();
            cb->height = ui_px((f32)row_h);
            cb->flags |= UI_ELLIPSIS;
            if (active != prev) {
                undo_push(app, &st->col_mask, sizeof(st->col_mask));
                undo_push(app, st->custom_col_key, sizeof(st->custom_col_key));
                if (active) {
                    st->col_mask |= MEDIA_COL_CUSTOM;
                    s8_copy_z(s8_from_cstr(ckey), st->custom_col_key, sizeof(st->custom_col_key));
                } else {
                    st->col_mask &= ~MEDIA_COL_CUSTOM;
                    st->custom_col_key[0] = '\0';
                }
                st->last_col_mask = st->col_mask;
                s8_copy_z(s8_from_cstr(st->custom_col_key), st->last_custom_col_key, sizeof(st->last_custom_col_key));
                st->col_profile_idx = mp_profile_for_mask(st->col_mask);
                st->col_profile_preview = st->col_profile_idx;
                undo_commit(app);
                if (m->set_columns) m->set_columns(st->col_mask, st->date_mode, st->custom_col_key);
            }
        }
    }

    ui_end(app);
    ui_pop_font_px(app);
}

#include "mp_frame.h"
#include "mp_library.h"
#include "mp_playlist.h"
#include "mp_transport.h"
#include "mp_frame_end.h"

void draw(App *app, AppState *st) {
    MpFrame frame = {0};
    if (!mp_begin_frame(app, st, &frame)) return;
    mp_draw_library(app, st, &frame);
    mp_draw_playlist(app, st, &frame);
    mp_draw_transport(app, st, &frame);
    mp_finish_frame(app, st, &frame);
}
