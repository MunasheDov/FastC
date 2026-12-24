internal i32 mp_live_lang(const AppState *st) {
    return Clamp(0, st ? st->lang_preview_idx : 0, mp_i18n_count() - 1);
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
    DRAG_COL_MENU_SB  = 13,
    DRAG_SONG_MENU_SB = 14,
    DRAG_DETAILS_SB   = 15,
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
    MODAL_DETAILS    = 8,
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


internal f32 mp_live_font_px(const AppState *st) {
    return MP_FONT_SIZES[Clamp(0, st ? st->font_preview_idx : MP_FONT_DEFAULT, MP_FONT_COUNT - 1)];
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

internal b32 mp_f32_finite(f32 x) {
    return (x == x) && (x > -1e30f && x < 1e30f);
}

internal b32 mp_f64_finite(f64 x) {
    return (x == x) && (x > -1e30 && x < 1e30);
}

internal usize mp_copy_utf8_trunc_n(const char *src, usize src_len, char *dst, usize cap) {
    if (!dst || cap == 0u) return 0u;
    if (!src || src_len == 0u) {
        dst[0] = '\0';
        return 0u;
    }
    usize max_bytes = cap - 1u;
    usize len = Min(src_len, max_bytes);
    if (len < src_len) {
        while (len > 0u && (((u8)src[len] & 0xC0u) == 0x80u)) {
            len--;
        }
    }
    if (len > 0u) MemoryCopy(dst, src, len);
    dst[len] = '\0';
    return len;
}

internal usize mp_copy_utf8_trunc(const char *src, char *dst, usize cap) {
    if (!dst || cap == 0u) return 0u;
    if (!src) {
        dst[0] = '\0';
        return 0u;
    }
    return mp_copy_utf8_trunc_n(src, (usize)cstr_len(src), dst, cap);
}

internal void mp_utf8_trim_tail(char *buf) {
    if (!buf) return;
    usize len = (usize)cstr_len(buf);
    if (len == 0u) return;
    usize i = len;
    usize cont = 0u;
    while (i > 0u && (((u8)buf[i - 1u] & 0xC0u) == 0x80u) && cont < 3u) {
        i--;
        cont++;
    }
    if (i == 0u) return;
    u8 lead = (u8)buf[i - 1u];
    usize expected = 0u;
    if ((lead & 0xE0u) == 0xC0u) expected = 2u;
    else if ((lead & 0xF0u) == 0xE0u) expected = 3u;
    else if ((lead & 0xF8u) == 0xF0u) expected = 4u;
    if (expected > 0u && (1u + cont) < expected) {
        buf[i - 1u] = '\0';
    }
}

internal void mp_dismiss_menus_and_previews(AppState *st) {
    if (!st) return;
    st->song_menu_open = 0;
    st->song_menu_just_opened = 0;
    st->col_menu_open = 0;
    if (st->drag_mode == DRAG_COL_MENU_SB || st->drag_mode == DRAG_SONG_MENU_SB) {
        st->drag_mode = DRAG_NONE;
    }
    st->theme_preview = st->theme_idx;
    st->font_preview_idx = st->font_idx;
    st->lang_preview_idx = st->lang_idx;
    st->col_profile_preview = st->col_profile_idx;
    st->sf_dd_preview = -1;
    st->sf_def_preview = -1;
}

internal void mp_format_time_ex(f64 sec, b32 show_tenths, char *out, usize cap) {
    if (!out || cap == 0) return;
    if (!mp_f64_finite(sec) || sec < 0.0) sec = 0.0;
    if (sec > 359999999.0) sec = 359999999.0;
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
