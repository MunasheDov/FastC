/*
 * FastC Dogfooding Applet: Zero-Latency Music Player
 *
 * Design: Tufte-inspired high data-ink ratio, custom crisp vector icons,
 * arbitrary-size virtualized library & persistent playlist, non-destructive
 * song cropping, content-hash rename resilience, and unified Ctrl+Z/Y undo.
 */

#include "fastc.h"
#include "oklab.h"
#include "fastc_keymap.h"
#include "ui_scroll.h"
#include "app_state.h"

enum {
    DRAG_NONE         = 0,
    DRAG_PANE_SPLIT   = 1,
    DRAG_COL_LEN      = 2,
    DRAG_COL_DATE     = 3,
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
    MODAL_NONE    = 0,
    MODAL_FOLDER  = 1,
    MODAL_PALETTE = 2,
    MODAL_UPDATER = 3,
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

/* Highlight stripe drawn on the left edge of the actively playing row in its source lister. */
internal void mp_draw_playing_accent(App *app, DrawRect bounds, void *raw) {
    (void)raw;
    DrawColor bar = mp_oklab(0.78f, -0.09f, 0.04f, 255);
    app_rect(app, (f32)bounds.x, (f32)bounds.y + 2.0f, 3.0f, Max(4.0f, (f32)bounds.h - 4.0f), bar);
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
        app_rect(app, bar_x + 1.0f, bar_y + 1.0f, 2.0f, bar_h - 2.0f,
                 draw_color(142, 152, 168, 220));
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
        app_rect(app, x_cs, bar_y, x_ce - x_cs, bar_h, draw_color(52, 60, 74, 255));
    }

    /* Played progress fill inside active region */
    if (x_pos > x_cs + 0.5f) {
        DrawColor fill_col = mp_oklab(0.68f, -0.05f, -0.10f, 255);
        app_rect(app, x_cs, bar_y, x_pos - x_cs, bar_h, fill_col);
    }

    /* Grayed-out cropped slices (head & tail) with crisp hatch ticks */
    DrawColor cut_bg = draw_color(28, 30, 34, 235);
    DrawColor cut_tick = draw_color(76, 80, 88, 145);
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
    DrawColor pin_idle = draw_color(246, 248, 252, 248);
    DrawColor pin_hot  = mp_oklab(0.84f, -0.02f, 0.12f, 255);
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
    DrawColor line_col = hot_scrub
        ? draw_color(134, 226, 255, 255)
        : draw_color(210, 238, 255, 255);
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

    /* Calm dark neutral backdrop + crisp 1px hairline border (no decorative chrome). */
    AppRect *bg = app_rect(app, bx, by, bw, bh, draw_color(24, 27, 33, 255));
    bg->radii[0] = bg->radii[1] = bg->radii[2] = bg->radii[3] = 4.0f;
    AppRect *bd = app_rect(app, bx, by, bw, bh, th->border);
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
    DrawColor cut_shade = draw_color(12, 14, 18, 130);
    if (x_cs > plot_x + 1.0f) {
        app_rect(app, plot_x, plot_top, x_cs - plot_x, plot_h, cut_shade);
    }
    if (x_ce < plot_x + plot_w - 1.0f) {
        app_rect(app, x_ce, plot_top, (plot_x + plot_w) - x_ce, plot_h, cut_shade);
    }

    /* Whisper-subtle baseline + proportional auto-crop deadspace floor hairline. */
    app_rect(app, plot_x, plot_bot - 1.0f, plot_w, 1.0f, draw_color(64, 70, 82, 130));
    if (d->thresh_u8 > 0u) {
        f32 thresh_y = plot_bot - ((f32)d->thresh_u8 / 255.0f) * plot_h;
        app_rect(app, plot_x, thresh_y, plot_w, 1.0f, draw_color(148, 160, 178, 48));
    }

    /* Blick-style dual-layer Peak (outer transient crest) + RMS (inner loudness core), frequency-tinted.
     * Snap every column cleanly to integer pixel edges (zero subpixel moire gaps at wide resolutions). */
    if (d->wave_ready) {
        DrawColor cut_pk  = draw_color(72, 78, 90, 96);
        DrawColor cut_rms = draw_color(92, 98, 112, 148);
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

            DrawColor pk_col = in_cut ? cut_pk
                             : mp_wave_freq_color(played ? 0.66f : 0.54f, fq, played ? 168 : 124);
            app_rect(app, x0, plot_bot - hp, w, hp, pk_col);

            if (hr > 0.0f) {
                DrawColor rms_col = in_cut ? cut_rms
                                  : mp_wave_freq_color(played ? 0.78f : 0.65f, fq, played ? 248 : 220);
                app_rect(app, x0, plot_bot - hr, w, hr, rms_col);
            }
        }
    } else {
        app_text(app, plot_x + 4.0f, plot_top + Max(0.0f, (plot_h - fpx * 1.16f) * 0.5f),
                 bounds, th->text_dim, 0, "Analyzing audio strength...");
    }

    /* Crisp vertical hairlines aligned 1:1 with scrubber handles & playhead below. */
    DrawColor trim_col = mp_oklab(0.84f, -0.02f, 0.12f, 235);
    if (cs > 0.01f || d->drag_mode == DRAG_CROP_START || d->hover_part == 2) {
        app_rect(app, x_cs - 0.75f, plot_top, 1.5f, plot_h, trim_col);
    }
    if (ce < dur - 0.02f || d->drag_mode == DRAG_CROP_END || d->hover_part == 3) {
        app_rect(app, x_ce - 0.75f, plot_top, 1.5f, plot_h, trim_col);
    }
    app_rect(app, x_pos - 0.75f, plot_top, 1.5f, plot_h, draw_color(242, 246, 252, 235));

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
        cstr_fmt(info, sizeof(info), "In %s \xc2\xb7 Out %s \xc2\xb7 %s",
                 cs_s, ce_s, act_s);
    } else {
        cstr_fmt(info, sizeof(info), "Full track \xc2\xb7 %s", d_s);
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
    DrawColor line = hot ? th->focus_border : th->border;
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
                 draw_color(th->border.r, th->border.g, th->border.b, 200));
    }
}

/* Ultra-subtle vertical column guide aligning list rows with header dividers. */
internal void mp_draw_col_guide(App *app, DrawRect bounds, void *raw) {
    i32 hot = raw ? *(const i32 *)raw : 0;
    const UITheme *th = ui_theme();
    f32 cx = (f32)bounds.x + (f32)bounds.w * 0.5f;
    DrawColor col = hot
        ? draw_color(th->focus_border.r, th->focus_border.g, th->focus_border.b, 130)
        : draw_color(th->border.r, th->border.g, th->border.b, 55);
    app_rect(app, cx - 0.5f, (f32)bounds.y, 1.0f, (f32)bounds.h, col);
}

/* Subtle 1px vertical separator inside transport bar. */
internal void mp_draw_bar_sep(App *app, DrawRect bounds, void *raw) {
    (void)raw;
    const UITheme *th = ui_theme();
    f32 cx = (f32)bounds.x + (f32)bounds.w * 0.5f;
    app_rect(app, cx - 0.5f, (f32)bounds.y + 4.0f, 1.0f, Max(4.0f, (f32)bounds.h - 8.0f), th->border);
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
    st->modal = MODAL_PALETTE;
    st->modal_choice = 0;
    st->modal_scroll = 0;
    st->modal_focus_req = 1;
    st->palette_query[0] = '\0';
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

internal b32 mp_str_contains_ci(const char *hay, const char *needle) {
    if (!needle || !needle[0]) return 1;
    if (!hay) return 0;
    return s8_find_nocase(s8_from_cstr(hay), s8_from_cstr(needle)) >= 0;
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

internal void mp_begin_modal(App *app, const char *shade_key, const char *frame_key,
                             i32 sw, i32 sh, i32 fw, i32 fh, i32 fy, u8 shade_a) {
    const UITheme *th = ui_theme();
    UIWidget *shade = ui_column(app, shade_key);
    mp_style_box(shade, sw, sh, 0.0f, draw_color(0, 3, 9, shade_a));
    shade->flags |= UI_FLOATING | UI_POPUP;
    shade->x = 0;
    shade->y = 0;

    UIWidget *frame = ui_column(app, frame_key);
    mp_style_box(frame, fw, fh, 10.0f, th->panel_bg);
    frame->flags |= UI_FLOATING | UI_POPUP | UI_SHADOW;
    frame->x = (sw - fw) / 2;
    frame->y = fy;
    frame->radius = 5.0f;
    frame->border = th->popup_border;
    frame->gap = 6;
    ui_begin(app, frame);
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
    MP_ACT_CROP_IN,
    MP_ACT_CROP_OUT,
    MP_ACT_CROP_CLEAR,
    MP_ACT_CROP_AUTO,
    MP_ACT_PL_CLEAR,
    MP_ACT_PRUNE_MISSING,
    MP_ACT_SORT_ADDED,
    MP_ACT_SORT_MOD,
    MP_ACT_SORT_NAME,
    MP_ACT_SORT_LEN,
    MP_ACT_LIST_HOME,
    MP_ACT_LIST_END,
    MP_ACT_LIST_PAGE_UP,
    MP_ACT_LIST_PAGE_DOWN,
    MP_ACT_OPEN_UPDATER,
} MpActionId;

#define MP_FORBID_BARE (MP_CTX_MODAL | MP_CTX_POPUP | MP_CTX_TEXT_INPUT)

static const KeymapBinding MP_KEYMAP[] = {
    /* Global modals & search */
    { KM_KEY('o', MODIFIER_CTRL, 0),            MP_CTX_GLOBAL, 0,                             MP_ACT_OPEN_FOLDER,     0, 0 },
    { KM_KEY('p', MODIFIER_CTRL, 0),            MP_CTX_GLOBAL, 0,                             MP_ACT_COMMAND_PALETTE, 0, 0 },
    { KM_KEY('f', MODIFIER_CTRL, 0),            MP_CTX_GLOBAL, MP_CTX_MODAL | MP_CTX_POPUP,   MP_ACT_FOCUS_FILTER,    0, 0 },
    { KM_KEY('/', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_FOCUS_FILTER,    0, 0 },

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
            if (u && u->check_now && uv && uv->configured &&
                (uv->state == UPDATER_IDLE || uv->state == UPDATER_UP_TO_DATE || uv->state == UPDATER_ERROR)) {
                u->check_now();
            }
        } break;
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
            if (m->prune_missing) {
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
        case MP_ACT_SORT_LEN:
            mp_set_sort(app, st, m, MEDIA_SORT_LENGTH, 1, 0, -1);
            break;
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

internal void mp_draw_folder_modal(App *app, AppState *st, const MediaAPI *m, const MediaView *v,
                                   b32 allow_backdrop_close) {
    const UITheme *th = ui_theme();
    if (key_went_down(&app->input, KEY_ESCAPE)) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        return;
    }

    f32 fpx = app->text.size > 0.0f ? app->text.size : 14.0f;
    i32 m_ctrl_h = Max(26, (i32)(fpx + 12.0f));
    i32 m_row_h  = Max(24, (i32)(fpx + 10.0f));
    i32 m_meta_h = Max(18, (i32)(fpx + 6.0f));
    i32 cancel_w = Max(64, (i32)(ui_measure_text_px(app, FONT_REGULAR, fpx, "Cancel", -1) + 20.0f));
    i32 open_w   = Max(64, (i32)(ui_measure_text_px(app, FONT_REGULAR, fpx, "Open", -1) + 20.0f));

    i32 sw = Max(480, app->input.screen_w);
    i32 sh = Max(360, app->input.screen_h);
    i32 fw = Clamp(360, sw - 40, Max(560, (i32)(fpx * 38.0f)));
    i32 chrome_h = m_ctrl_h + m_ctrl_h + m_meta_h + 52;
    i32 max_rows = Clamp(3, (sh - chrome_h - 60) / m_row_h, 12);
    i32 vis_rows = Min(max_rows, Max(1, (i32)v->browse_count));
    i32 fh = Clamp(220, chrome_h + vis_rows * m_row_h, sh - 40);
    i32 fx = (sw - fw) / 2;
    i32 fy = (sh - fh) / 2;

    if (allow_backdrop_close &&
        (mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT) ||
         mouse_button_went_down(&app->input, MOUSE_BUTTON_RIGHT))) {
        f32 mx = app->input.mouse_x;
        f32 my = app->input.mouse_y;
        if (mx < (f32)fx || mx >= (f32)(fx + fw) || my < (f32)fy || my >= (f32)(fy + fh)) {
            st->modal = MODAL_NONE;
            ui_focus(app, NULL);
            return;
        }
    }

    mp_begin_modal(app, "mp_m_shade", "mp_m_folder", sw, sh, fw, fh, fy, 168);

    /* Title Row */
    UIWidget *trow = ui_row(app, "mp_mf_hdr");
    trow->width = ui_fill();
    trow->height = ui_px((f32)m_ctrl_h);
    trow->gap = 6;
    ui_begin(app, trow);

    UIWidget *tlbl = ui_label(app, "mp_mf_t", "Open Music Folder");
    tlbl->width = ui_fill();
    tlbl->height = ui_px((f32)m_ctrl_h);
    tlbl->flags |= UI_BOLD | UI_ELLIPSIS;
    tlbl->color = th->text;

    UIWidget *cancel_btn = ui_button(app, "mp_mf_cancel", "Cancel");
    ui_apply_role(cancel_btn, UI_ROLE_SECONDARY);
    cancel_btn->width = ui_px((f32)cancel_w);
    cancel_btn->height = ui_px((f32)(m_ctrl_h - 2));
    cancel_btn->tooltip = "Close dialog  (Esc)";

    UIWidget *open_btn = ui_button(app, "mp_mf_open", "Open");
    ui_apply_role(open_btn, UI_ROLE_PRIMARY);
    open_btn->width = ui_px((f32)open_w);
    open_btn->height = ui_px((f32)(m_ctrl_h - 2));
    open_btn->tooltip = "Use this directory as your music library  (Enter)";
    if (!v->browse_valid) open_btn->flags |= UI_DISABLED;
    ui_end(app);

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
    up_btn->tooltip = "Go to parent directory";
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
        cstr_fmt(info, sizeof(info), "%u audio file%s  \xc2\xb7  %u subfolder%s",
                 v->browse_audio_count, v->browse_audio_count == 1u ? "" : "s",
                 v->browse_count, v->browse_count == 1u ? "" : "s");
    } else {
        cstr_fmt(info, sizeof(info), "%u matching subfolder%s  (Tab to complete)",
                 v->browse_count, v->browse_count == 1u ? "" : "s");
    }
    UIWidget *meta = ui_label(app, "mp_mf_meta", "%s", info);
    meta->width = ui_fill();
    meta->height = ui_px((f32)m_meta_h);
    meta->flags |= UI_ELLIPSIS;
    meta->color = th->text_muted;

    /* Keyboard navigation inside folder list (Home/End stay with filepath when focused) */
    i32 count = (i32)v->browse_count;
    b32 pbox_focused = ui_is_focused(app, pbox);
    if (count > 0) {
        if (key_went_down(&app->input, KEY_DOWN) || key_repeat(&app->input, KEY_DOWN))
            st->modal_choice = (st->modal_choice + 1) % count;
        if (key_went_down(&app->input, KEY_UP) || key_repeat(&app->input, KEY_UP))
            st->modal_choice = (st->modal_choice + count - 1) % count;
        if (key_went_down(&app->input, KEY_PAGEDOWN) || key_repeat(&app->input, KEY_PAGEDOWN))
            st->modal_choice = Min(count - 1, st->modal_choice + Max(1, max_rows - 1));
        if (key_went_down(&app->input, KEY_PAGEUP) || key_repeat(&app->input, KEY_PAGEUP))
            st->modal_choice = Max(0, st->modal_choice - Max(1, max_rows - 1));
        if (!pbox_focused && key_went_down(&app->input, KEY_HOME)) st->modal_choice = 0;
        if (!pbox_focused && key_went_down(&app->input, KEY_END))  st->modal_choice = count - 1;
        st->modal_choice = Clamp(0, st->modal_choice, count - 1);
        if (st->modal_choice < st->modal_scroll) st->modal_scroll = st->modal_choice;
        if (st->modal_choice >= st->modal_scroll + max_rows) st->modal_scroll = st->modal_choice - max_rows + 1;
    } else {
        st->modal_choice = 0;
        st->modal_scroll = 0;
    }
    if (app->input.wheel_y != 0.0f && count > max_rows) {
        f32 lines = get_scroll_lines(&app->input, max_rows);
        st->modal_scroll = Clamp(0, st->modal_scroll - (i32)(app->input.wheel_y * lines), count - max_rows);
    }

    b32 descend_selected = key_went_down(&app->input, KEY_TAB) && count > 0;
    i32 descend_idx = st->modal_choice;

    UIWidget *list = ui_column(app, "mp_mf_list");
    list->width = ui_fill();
    list->height = ui_fill();
    list->gap = 0;
    ui_begin(app, list);
    if (count == 0) {
        UIWidget *none = ui_label(app, "mp_mf_none", "  No subfolders");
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
            if (i == st->modal_choice) b->background = th->control_bg;
            if (ui_clicked(app, b)) {
                descend_selected = 1;
                descend_idx = i;
            }
        }
    }
    ui_end(app);
    ui_end(app); /* mp_m_folder */

    if (ui_clicked(app, cancel_btn)) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        return;
    }
    if (descend_selected && descend_idx >= 0 && descend_idx < count) {
        char next_path[256];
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
        if (m->set_dir) m->set_dir(v->browse_dir);
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
    }
}

internal void mp_draw_palette_modal(App *app, AppState *st, const MediaAPI *m, const MediaView *v,
                                    const MpActionEnv *env, b32 allow_backdrop_close) {
    static const MpPaletteCmd CMDS[] = {
        { MP_ACT_OPEN_FOLDER,    0,   "Open Music Folder...",     NULL    },
        { MP_ACT_RESCAN,         0,   "Rescan Music Folder",      NULL    },
        { MP_ACT_FOCUS_FILTER,   0,   "Filter Tracks",            NULL    },
        { MP_ACT_PLAY_PAUSE,     0,   "Play / Pause",             "Space/K" },
        { MP_ACT_SEEK_REL,       -10, "Seek Backward 10s",        "J"     },
        { MP_ACT_SEEK_REL,       +10, "Seek Forward 10s",         "L"     },
        { MP_ACT_SEEK_REL,       -5,  "Seek Backward 5s",         "Left"  },
        { MP_ACT_SEEK_REL,       +5,  "Seek Forward 5s",          "Right" },
        { MP_ACT_SEEK_PCT,       0,   "Jump to Track Start (0%)", "0-9"   },
        { MP_ACT_NEXT_TRACK,     0,   "Next Track",               NULL    },
        { MP_ACT_PREV_TRACK,     0,   "Previous / Restart Track", NULL    },
        { MP_ACT_SHUFFLE,        0,   "Toggle Shuffle",           NULL    },
        { MP_ACT_LOOP,           0,   "Cycle Repeat Mode",        NULL    },
        { MP_ACT_MUTE,           0,   "Mute / Unmute",            NULL    },
        { MP_ACT_CROP_IN,        0,   "Set Crop Start (In)",      NULL    },
        { MP_ACT_CROP_OUT,       0,   "Set Crop End (Out)",       NULL    },
        { MP_ACT_CROP_AUTO,      0,   "Auto-Crop Deadspace",      NULL    },
        { MP_ACT_CROP_CLEAR,     0,   "Clear Song Crop",          NULL    },
        { MP_ACT_PL_CLEAR,       0,   "Clear Playlist",           NULL    },
        { MP_ACT_PRUNE_MISSING,  0,   "Remove Missing Tracks",    NULL    },
        { MP_ACT_SORT_ADDED,     0,   "Sort by Recently Added",   NULL    },
        { MP_ACT_SORT_MOD,       0,   "Sort by Modified Date",    NULL    },
        { MP_ACT_SORT_NAME,      0,   "Sort by Name",             NULL    },
        { MP_ACT_SORT_LEN,       0,   "Sort by Length",           NULL    },
        { MP_ACT_OPEN_UPDATER,   0,   "Check for Updates / Settings", NULL },
    };
    const i32 total_cmds = (i32)(sizeof(CMDS) / sizeof(CMDS[0]));
    const UITheme *th = ui_theme();

    if (key_went_down(&app->input, KEY_ESCAPE)) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        return;
    }

    char hints[32][24];
    i32 matches[32];
    i32 mcount = 0;
    for (i32 i = 0; i < total_cmds; ++i) {
        if (CMDS[i].extra_hint && CMDS[i].extra_hint[0]) {
            s8_copy_z(s8_from_cstr(CMDS[i].extra_hint), hints[i], sizeof(hints[i]));
        } else {
            mp_format_shortcut(CMDS[i].action, hints[i], (i32)sizeof(hints[i]));
        }
        if (mp_str_contains_ci(CMDS[i].label, st->palette_query) ||
            mp_str_contains_ci(hints[i], st->palette_query)) {
            matches[mcount++] = i;
        }
    }

    f32 fpx = app->text.size > 0.0f ? app->text.size : 14.0f;
    i32 m_ctrl_h = Max(28, (i32)(fpx + 14.0f));
    i32 m_row_h  = Max(26, (i32)(fpx + 10.0f));
    i32 sc_w     = Max(68, (i32)(ui_measure_text_px(app, FONT_MONO, fpx, "Shift+P", -1) + 18.0f));

    i32 sw = Max(480, app->input.screen_w);
    i32 sh = Max(360, app->input.screen_h);
    i32 fw = Clamp(340, sw - 40, Max(480, (i32)(fpx * 34.0f)));
    i32 max_vis = Clamp(4, (sh - m_ctrl_h - 80) / m_row_h, 11);
    i32 vis = Min(max_vis, Max(1, mcount));
    i32 fh = Clamp(110, m_ctrl_h + 34 + vis * m_row_h, sh - 40);
    i32 fx = (sw - fw) / 2;
    i32 fy = Max(24, (sh - fh) / 3);

    if (allow_backdrop_close &&
        (mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT) ||
         mouse_button_went_down(&app->input, MOUSE_BUTTON_RIGHT))) {
        f32 mx = app->input.mouse_x;
        f32 my = app->input.mouse_y;
        if (mx < (f32)fx || mx >= (f32)(fx + fw) || my < (f32)fy || my >= (f32)(fy + fh)) {
            st->modal = MODAL_NONE;
            ui_focus(app, NULL);
            return;
        }
    }

    if (mcount > 0) {
        if (key_went_down(&app->input, KEY_DOWN) || key_repeat(&app->input, KEY_DOWN))
            st->modal_choice = (st->modal_choice + 1) % mcount;
        if (key_went_down(&app->input, KEY_UP) || key_repeat(&app->input, KEY_UP))
            st->modal_choice = (st->modal_choice + mcount - 1) % mcount;
        if (key_went_down(&app->input, KEY_PAGEDOWN) || key_repeat(&app->input, KEY_PAGEDOWN))
            st->modal_choice = Min(mcount - 1, st->modal_choice + Max(1, vis - 1));
        if (key_went_down(&app->input, KEY_PAGEUP) || key_repeat(&app->input, KEY_PAGEUP))
            st->modal_choice = Max(0, st->modal_choice - Max(1, vis - 1));
        if (key_went_down(&app->input, KEY_HOME)) st->modal_choice = 0;
        if (key_went_down(&app->input, KEY_END))  st->modal_choice = mcount - 1;
        st->modal_choice = Clamp(0, st->modal_choice, mcount - 1);
    } else {
        st->modal_choice = 0;
    }

    mp_begin_modal(app, "mp_p_shade", "mp_m_pal", sw, sh, fw, fh, fy, 150);

    UIWidget *qbox = ui_textbox(app, "mp_pal_query", st->palette_query, (i32)sizeof(st->palette_query));
    qbox->width = ui_fill();
    qbox->height = ui_px((f32)m_ctrl_h);
    qbox->background = th->sunken_bg;
    qbox->border = th->focus_border;
    if (st->modal_focus_req) {
        ui_focus(app, qbox);
        st->modal_focus_req = 0;
    }

    i32 run_idx = -1;
    if (key_went_down(&app->input, KEY_ENTER) && mcount > 0) {
        run_idx = matches[st->modal_choice];
    }

    UIWidget *list = ui_column(app, "mp_pal_list");
    list->width = ui_fill();
    list->height = ui_fill();
    list->gap = 0;
    ui_begin(app, list);
    if (mcount == 0) {
        UIWidget *none = ui_label(app, "mp_pal_none", "  No matching commands");
        none->width = ui_fill();
        none->height = ui_px((f32)m_row_h);
        none->color = th->text_dim;
    } else {
        i32 start_i = Clamp(0, st->modal_choice - vis + 1, Max(0, mcount - vis));
        i32 end_i = Min(mcount, start_i + vis);
        for (i32 k = start_i; k < end_i; ++k) {
            i32 ci = matches[k];
            const MpPaletteCmd *c = &CMDS[ci];
            char rk[32];
            cstr_fmt(rk, sizeof(rk), "mp_pc_%d", k - start_i);
            UIWidget *row = ui_row(app, rk);
            row->width = ui_fill();
            row->height = ui_px((f32)m_row_h);
            row->gap = 4;
            if (k == st->modal_choice) {
                row->flags |= UI_DRAW_BACKGROUND;
                row->background = th->control_bg;
                row->radius = 3.0f;
            }
            ui_begin(app, row);

            char bk[32];
            cstr_fmt(bk, sizeof(bk), "mp_pcb_%d", k - start_i);
            UIWidget *b = ui_button(app, bk, "%s", c->label);
            ui_apply_role(b, UI_ROLE_QUIET);
            b->width = ui_fill();
            b->height = ui_px((f32)m_row_h);
            b->pad_x = 8.0f;
            b->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            if (ui_clicked(app, b)) run_idx = ci;

            if (hints[ci][0]) {
                char sk[32];
                cstr_fmt(sk, sizeof(sk), "mp_pcs_%d", k - start_i);
                UIWidget *sc = ui_label(app, sk, "%s", hints[ci]);
                sc->width = ui_px((f32)sc_w);
                sc->height = ui_px((f32)m_row_h);
                sc->flags |= UI_MONO | UI_ALIGN_CENTER | UI_ELLIPSIS;
                sc->color = th->text_dim;
            }
            ui_end(app);
        }
    }
    ui_end(app);
    ui_end(app);

    if (run_idx >= 0 && run_idx < total_cmds) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        mp_dispatch_action(app, st, m, v, CMDS[run_idx].action, CMDS[run_idx].arg, env);
    }
}

internal void mp_draw_updater_modal(App *app, AppState *st, b32 allow_backdrop_close) {
    const UITheme *th = ui_theme();
    const UpdaterAPI *u = (app->host && app->host->updater) ? app->host->updater : NULL;
    const UpdaterView *uv = u ? u->view : NULL;

    if (key_went_down(&app->input, KEY_ESCAPE)) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        return;
    }

    i32 sw = Max(480, app->input.screen_w);
    i32 sh = Max(360, app->input.screen_h);
    i32 fw = Clamp(400, sw - 48, 560);
    i32 fh = Clamp(260, 380, sh - 48);
    i32 fx = (sw - fw) / 2;
    i32 fy = Max(24, (sh - fh) / 3);

    if (allow_backdrop_close &&
        (mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT) ||
         mouse_button_went_down(&app->input, MOUSE_BUTTON_RIGHT))) {
        f32 mx = app->input.mouse_x;
        f32 my = app->input.mouse_y;
        if (mx < (f32)fx || mx >= (f32)(fx + fw) || my < (f32)fy || my >= (f32)(fy + fh)) {
            st->modal = MODAL_NONE;
            ui_focus(app, NULL);
            return;
        }
    }

    ui_push_font_px(app, 14.0f);
    UIWidget *box = ui_column(app, "mp_upd_modal");
    box->flags |= UI_FLOATING | UI_DRAW_BACKGROUND;
    box->x = fx;
    box->y = fy;
    box->width = ui_px((f32)fw);
    box->height = ui_px((f32)fh);
    box->padding = 16;
    box->gap = 10;
    box->background = th->popup_bg;
    box->border = th->popup_border;
    box->radius = 6.0f;
    ui_begin(app, box);

    /* Title row */
    UIWidget *hdr = ui_row(app, "mp_upd_hdr");
    hdr->width = ui_fill();
    hdr->height = ui_px(24);
    hdr->gap = 8;
    ui_begin(app, hdr);
    {
        UIWidget *tl = ui_label(app, "mp_upd_title", "Software Updates  (v%s)",
                                (uv && uv->current_version[0]) ? uv->current_version : "0.1.0");
        tl->flags |= UI_BOLD;
        tl->color = th->text;
        tl->width = ui_fill();

        UIWidget *cls = ui_button(app, "mp_upd_close", "Close");
        ui_apply_role(cls, UI_ROLE_QUIET);
        cls->height = ui_px(22);
        if (ui_clicked(app, cls)) {
            st->modal = MODAL_NONE;
            ui_focus(app, NULL);
        }
    }
    ui_end(app);

    if (!u || !uv) {
        UIWidget *na = ui_label(app, "mp_upd_na", "Auto-updater is not linked in this build.");
        na->color = th->text_muted;
        ui_end(app);
        ui_pop_font_px(app);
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
                                "Recovered automatically: rolled back from v%s after startup failure.",
                                uv->rolled_back_from);
        rb->font_px = 12.5f;
        rb->color = draw_color(240, 185, 110, 255);
    }

    const char *st_text = "Enter a signed manifest URL to check for updates.";
    DrawColor st_col = th->text_muted;
    char st_dyn[192];
    if (uv->state == UPDATER_CHECKING) {
        st_text = "Checking signed manifest...";
        st_col = th->text;
    } else if (uv->state == UPDATER_UP_TO_DATE) {
        st_text = "You are on the latest signed release.";
        st_col = draw_color(134, 226, 162, 255);
    } else if (uv->state == UPDATER_AVAILABLE) {
        u64 sz = uv->using_delta ? uv->delta_size : uv->full_size;
        cstr_fmt(st_dyn, sizeof(st_dyn), "Update v%s available  (%.1f KB %s)",
                 uv->available_version, (f64)sz / 1024.0,
                 uv->using_delta ? "zstd delta" : "zstd");
        st_text = st_dyn;
        st_col = draw_color(134, 226, 162, 255);
    } else if (uv->state == UPDATER_DOWNLOADING) {
        i32 pct = uv->download_total > 0
            ? (i32)((uv->download_bytes * 100u) / uv->download_total)
            : 0;
        cstr_fmt(st_dyn, sizeof(st_dyn), "Downloading v%s...  %d%%  (%.1f / %.1f KB)",
                 uv->available_version, pct,
                 (f64)uv->download_bytes / 1024.0, (f64)uv->download_total / 1024.0);
        st_text = st_dyn;
        st_col = th->text;
    } else if (uv->state == UPDATER_APPLYING) {
        st_text = "Verifying Ed25519 + SHA-256 and staging update...";
        st_col = th->text;
    } else if (uv->state == UPDATER_READY_RESTART) {
        cstr_fmt(st_dyn, sizeof(st_dyn), "v%s verified and staged — restart to apply.",
                 uv->available_version);
        st_text = st_dyn;
        st_col = draw_color(134, 226, 162, 255);
    } else if (uv->state == UPDATER_ERROR) {
        st_text = uv->error[0] ? uv->error : "Update check failed.";
        st_col = draw_color(255, 148, 138, 255);
    }

    UIWidget *st_lbl = ui_label(app, "mp_upd_st", "%s", st_text);
    st_lbl->font_px = 13.0f;
    st_lbl->color = st_col;

    if (uv->notes[0] && (uv->state == UPDATER_AVAILABLE || uv->state == UPDATER_DOWNLOADING ||
                         uv->state == UPDATER_READY_RESTART)) {
        UIWidget *n_lbl = ui_label(app, "mp_upd_notes", "Notes: %s", uv->notes);
        n_lbl->font_px = 12.5f;
        n_lbl->color = th->text_muted;
        n_lbl->flags |= UI_ELLIPSIS;
    }

    /* Editable Feed URL or IP:PORT (auto-expands host[:port] -> /musicplayer/manifest.txt) */
    UIWidget *ulbl = ui_label(app, "mp_upd_url_lbl", "Update Server Address or URL (paste IP:PORT, hostname, or full URL):");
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

        UIWidget *svb = ui_button(app, "mp_upd_save_url", "Save");
        ui_apply_role(svb, UI_ROLE_SECONDARY);
        svb->height = ui_px(26);
        if (ui_clicked(app, svb)) {
            if (u->set_feed_url) u->set_feed_url(st->upd_url_buf);
            if (u->set_access_token) u->set_access_token(st->upd_tok_buf);
        }
    }
    ui_end(app);

    /* Optional Per-User Access Key (sent only to self-hosted server, never GitHub) */
    UIWidget *klbl = ui_label(app, "mp_upd_tok_lbl", "Personal Access Key (optional; required for private servers):");
    klbl->font_px = 12.0f;
    klbl->color = th->text_dim;

    UIWidget *ktb = ui_textbox(app, "mp_upd_tok_tb", st->upd_tok_buf, (i32)sizeof(st->upd_tok_buf));
    ktb->width = ui_fill();
    ktb->height = ui_px(26);
    ktb->font_px = 12.5f;

    if (uv->active_source_url[0]) {
        UIWidget *src_l = ui_label(app, "mp_upd_src", "Source: %s", uv->active_source_url);
        src_l->flags |= UI_MONO | UI_ELLIPSIS;
        src_l->font_px = 11.5f;
        src_l->color = th->text_dim;
    }

    /* Auto-check toggle */
    b32 ac = uv->auto_check;
    UIWidget *ac_cb = ui_checkbox(app, "mp_upd_auto_cb", &ac, "Check quietly on startup (at most once every 24h)");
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
            UIWidget *cb = ui_button(app, "mp_upd_cancel", "Cancel");
            ui_apply_role(cb, UI_ROLE_SECONDARY);
            cb->height = ui_px(26);
            if (ui_clicked(app, cb) && u->cancel) u->cancel();
        } else if (uv->state == UPDATER_READY_RESTART) {
            UIWidget *rb = ui_button(app, "mp_upd_restart", "Restart & Apply");
            ui_apply_role(rb, UI_ROLE_PRIMARY);
            rb->height = ui_px(26);
            if (ui_clicked(app, rb) && u->apply_and_restart) u->apply_and_restart();
        } else if (uv->state == UPDATER_AVAILABLE) {
            UIWidget *db = ui_button(app, "mp_upd_dl", "Download Update");
            ui_apply_role(db, UI_ROLE_PRIMARY);
            db->height = ui_px(26);
            if (ui_clicked(app, db) && u->download) u->download();
        } else {
            UIWidget *chk = ui_button(app, "mp_upd_chk", "Check Now");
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

    ui_end(app);
    ui_pop_font_px(app);
}

void setup(App *app, AppState *st) {
    app->window.title = "Music Player";
    app->window.size = (Vec2){ 1200.0f, 760.0f };
    app->text.size = 14.0f;

    st->initialized = 1;
    st->split_ratio = 0.62f;
    st->col_len_w = 70.0f;
    st->col_date_w = 114.0f;
    st->col_pl_len_w = 64.0f;
    st->sort_col = MEDIA_SORT_CREATED;
    st->sort_desc = 1;
    st->date_mode = 0;
    st->paint_last_row = -1;
    st->paint_rm_start = -1;
    st->pl_drag_from = -1;
    st->volume = 0.65f;
    st->muted = 0;
    st->loop_mode = MEDIA_LOOP_OFF;
    st->shuffle = 0;
    st->last_volume = st->volume;
    st->last_muted = st->muted;
    st->last_loop_mode = st->loop_mode;
    st->last_shuffle = st->shuffle;
    st->last_play_source = MEDIA_SOURCE_NONE;
    st->last_lib_playing_idx = -1;
    st->last_pl_playing_idx = -1;
    st->modal = MODAL_NONE;
    st->font_idx = MP_FONT_DEFAULT;
    st->font_preview_idx = MP_FONT_DEFAULT;
    st->last_font_idx = MP_FONT_DEFAULT;
    s8_copy_z(s8_lit("Music Player"), st->title_buf, sizeof(st->title_buf));

    if (app->host && app->host->media && app->host->media->set_app_name) {
        app->host->media->set_app_name("musicplayer");
    }
}

internal void mp_format_expected_path(const MediaView *v, const MediaRow *row, char *out, usize cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!row || !row->relpath[0]) return;
    const char *rp = row->relpath;
    b32 is_abs = (rp[0] == '/') ||
                 (((rp[0] >= 'A' && rp[0] <= 'Z') || (rp[0] >= 'a' && rp[0] <= 'z')) &&
                  rp[1] == ':' && (rp[2] == '/' || rp[2] == '\\'));
    if (is_abs || !v || !v->music_dir[0]) {
        s8_copy_z(s8_from_cstr(rp), out, cap);
    } else {
        usize mlen = (usize)cstr_len(v->music_dir);
        if (v->music_dir[mlen - 1] == '/') {
            cstr_fmt(out, cap, "%s%s", v->music_dir, rp);
        } else {
            cstr_fmt(out, cap, "%s/%s", v->music_dir, rp);
        }
    }
}

void draw(App *app, AppState *st) {
    const UITheme *th = ui_theme();
    const MediaAPI *m = (app->host && app->host->media) ? app->host->media : NULL;
    const MediaView *v = m ? m->view : NULL;

    if (!st->initialized) setup(app, st);
    ui_set_root_padding(app, (f32)ROOT_PAD);
    if (st->split_ratio < 0.25f || st->split_ratio > 0.80f) st->split_ratio = 0.62f;
    if (st->col_len_w < 52.0f || st->col_len_w > 180.0f) st->col_len_w = 68.0f;
    if (st->col_date_w < 76.0f || st->col_date_w > 220.0f) st->col_date_w = 100.0f;
    if (st->col_pl_len_w < 52.0f || st->col_pl_len_w > 160.0f) st->col_pl_len_w = 62.0f;
    if (st->font_idx < 0 || st->font_idx >= MP_FONT_COUNT) st->font_idx = MP_FONT_DEFAULT;
    if (st->font_preview_idx < 0 || st->font_preview_idx >= MP_FONT_COUNT) st->font_preview_idx = st->font_idx;
    if (st->last_font_idx < 0 || st->last_font_idx >= MP_FONT_COUNT) st->last_font_idx = st->font_idx;

    if (!m || !v) {
        UIWidget *root = ui_column(app, "mp_offline");
        mp_style_box(root, 0, 0, 20.0f, th->canvas_bg);
        ui_begin(app, root);
        UIWidget *lbl = ui_label(app, "mp_no_media", "Media service unavailable in this runtime.");
        lbl->color = th->text_muted;
        ui_end(app);
        return;
    }

    if (!v->music_dir[0] && !v->scan_busy && m->set_app_name) {
        m->set_app_name("musicplayer");
    }

    /* Detect external music_dir changes (e.g. dropping a folder onto the window):
     * reset library scroll and dismiss the folder picker if it was open. */
    if (v->music_dir[0]) {
        if (!st->last_music_dir[0]) {
            s8_copy_z(s8_from_cstr(v->music_dir), st->last_music_dir, sizeof(st->last_music_dir));
        } else if (!cstr_eq(v->music_dir, st->last_music_dir)) {
            s8_copy_z(s8_from_cstr(v->music_dir), st->last_music_dir, sizeof(st->last_music_dir));
            st->lib_scroll = 0;
            st->lib_scroll_px = 0.0f;
            st->lib_scroll_target = 0.0f;
            if (st->modal == MODAL_FOLDER) {
                st->modal = MODAL_NONE;
                ui_focus(app, NULL);
            }
        }
    }

    /* Clear optimistic scrubber overrides once Host publishes a newer MediaView revision. */
    if (st->opt_mask && v->revision != st->opt_view_rev) {
        st->opt_mask = 0;
    }
    b32 media_cmd_sent = 0;

    /* Unified Ctrl+Z / Ctrl+Y sync with Host dynamic playlist/crop/drop snapshots. */
    if (st->media_undo_cursor != st->synced_undo_cursor) {
        st->synced_undo_cursor = st->media_undo_cursor;
        if (m->sync_undo_cursor) m->sync_undo_cursor(st->media_undo_cursor);
    } else if (v->undo_cursor != st->last_host_undo_cursor) {
        if (v->undo_cursor > st->media_undo_cursor) {
            undo_push(app, &st->media_undo_cursor, sizeof(st->media_undo_cursor));
            st->media_undo_cursor = v->undo_cursor;
            st->synced_undo_cursor = v->undo_cursor;
            undo_commit(app);
        }
        st->last_host_undo_cursor = v->undo_cursor;
    }

    /* Sync initial persisted sort/loop/shuffle/volume once after first scan. */
    if (st->last_scan_rev == 0 && v->scan_revision > 0) {
        st->last_scan_rev = (i32)v->scan_revision;
        st->sort_col = (i32)v->sort_col;
        st->sort_desc = v->sort_desc ? 1 : 0;
        st->date_mode = (v->sort_col == MEDIA_SORT_MODIFIED) ? 1 : 0;
        st->loop_mode = (i32)v->loop_mode;
        st->shuffle = v->shuffle ? 1 : 0;
        st->volume = v->volume;
        st->muted = v->muted ? 1 : 0;
        st->last_loop_mode = st->loop_mode;
        st->last_shuffle = st->shuffle;
        st->last_volume = st->volume;
        st->last_muted = st->muted;
        if (v->font_px >= 10.0f && v->font_px <= 28.0f) {
            i32 fi = mp_font_idx_for_px(v->font_px);
            st->font_idx = fi;
            st->font_preview_idx = fi;
            st->last_font_idx = fi;
        }
        st->media_undo_cursor = v->undo_cursor;
        st->synced_undo_cursor = v->undo_cursor;
    } else {
        if ((i32)v->sort_col != st->sort_col || (v->sort_desc ? 1 : 0) != st->sort_desc) {
            if (m->set_sort) m->set_sort((u32)st->sort_col, st->sort_desc);
        }
        /* Propagate Ctrl+Z / Ctrl+Y restored playback toggles & volume back to Host audio engine. */
        if (st->loop_mode != st->last_loop_mode) {
            st->last_loop_mode = st->loop_mode;
            if (m->set_loop) m->set_loop((u32)st->loop_mode);
        }
        if (st->shuffle != st->last_shuffle) {
            st->last_shuffle = st->shuffle;
            if (m->set_shuffle) m->set_shuffle(st->shuffle);
        }
        if (st->volume != st->last_volume || st->muted != st->last_muted) {
            st->last_volume = st->volume;
            st->last_muted = st->muted;
            if (m->set_volume) m->set_volume(st->volume, st->muted);
        }
    }

    /* Persist committed font size changes (including Ctrl+Z / Ctrl+Y undo) and apply live preview size. */
    if (st->font_idx != st->last_font_idx) {
        st->last_font_idx = st->font_idx;
        st->font_preview_idx = st->font_idx;
        if (m->set_font_px) m->set_font_px(MP_FONT_SIZES[Clamp(0, st->font_idx, MP_FONT_COUNT - 1)]);
    }
    f32 live_font_px = MP_FONT_SIZES[Clamp(0, st->font_preview_idx, MP_FONT_COUNT - 1)];
    app->text.size = live_font_px;
    i32 pane_title_h = Max(26, (i32)(live_font_px + 14.0f));
    i32 hdr_row_h    = Max(22, (i32)(live_font_px + 10.0f));
    i32 list_row_h   = Max(20, (i32)(live_font_px + 10.0f));
    i32 title_ctrl_h = pane_title_h - 6;
    i32 ctrl_h       = Max(26, (i32)(live_font_px + 12.0f));
    i32 scrub_bar_h  = Max(38, (i32)(live_font_px + 24.0f));
    i32 trans_bar_h  = Max(34, ctrl_h + 8);

    i32 view_x = ROOT_PAD;
    i32 view_y = ROOT_PAD;
    i32 win_w = Max(460, app->input.screen_w - ROOT_PAD * 2);
    i32 win_h = Max(340, app->input.screen_h - ROOT_PAD * 2);
    f32 mx = app->input.mouse_x;
    f32 my = app->input.mouse_y;

    /* Compute split & list viewport geometry up front so keymap list-nav has exact page sizes. */
    b32 show_notice = (v->missing_tracks > 0u || v->playlist_missing > 0u ||
                       (v->error_text[0] && v->total_tracks > 0u)) ? 1 : 0;
    i32 notice_bar_h = show_notice ? Max(26, ctrl_h + 2) : 0;
    i32 main_y = view_y;
    i32 main_h = Max(120, win_h - notice_bar_h - scrub_bar_h - trans_bar_h);
    i32 usable_w = Max(200, win_w - DIVIDER_W);
    i32 lib_w = Clamp(260, (i32)((f32)usable_w * st->split_ratio), Max(260, usable_w - 220));
    i32 pl_w = Max(200, usable_w - lib_w);
    i32 div_x = view_x + lib_w;
    i32 pl_x = view_x + lib_w + DIVIDER_W;

    if (m->set_playlist_rect &&
        (st->last_pl_rect[0] != pl_x || st->last_pl_rect[1] != main_y ||
         st->last_pl_rect[2] != pl_w || st->last_pl_rect[3] != main_h)) {
        st->last_pl_rect[0] = pl_x;
        st->last_pl_rect[1] = main_y;
        st->last_pl_rect[2] = pl_w;
        st->last_pl_rect[3] = main_h;
        m->set_playlist_rect(pl_x, main_y, pl_w, main_h);
    }

    i32 col_hdr_y = main_y + pane_title_h;
    i32 lib_list_y = col_hdr_y + hdr_row_h;
    i32 lib_list_h = Max(list_row_h, main_h - pane_title_h - hdr_row_h);
    i32 lib_vis = Clamp(1, lib_list_h / list_row_h, MEDIA_WINDOW_ROWS);
    f32 lib_content_px = (f32)((i32)v->filtered_tracks * list_row_h);
    f32 lib_max_px = Max(0.0f, lib_content_px - (f32)lib_list_h);

    i32 pl_list_y = lib_list_y;
    i32 pl_list_h = lib_list_h;
    i32 pl_vis = Clamp(1, pl_list_h / list_row_h, MEDIA_WINDOW_ROWS);
    f32 pl_content_px = (f32)((i32)v->playlist_count * list_row_h);
    f32 pl_max_px = Max(0.0f, pl_content_px - (f32)pl_list_h);

    /* Auto-scroll Library or Playlist into view when playback context shifts or track changes off-screen
     * (e.g., removing the last playing song from Playlist, clearing Playlist, or Undo/Redo). */
    if (v->has_track && v->play_source == MEDIA_SOURCE_LIBRARY && v->lib_playing_idx >= 0 &&
        st->drag_mode != DRAG_LIB_SCROLL &&
        (st->last_play_source != (i32)v->play_source || st->last_lib_playing_idx != v->lib_playing_idx)) {
        f32 row_top = (f32)(v->lib_playing_idx * list_row_h);
        f32 row_bot = row_top + (f32)list_row_h;
        if (row_top < st->lib_scroll_target || row_bot > st->lib_scroll_target + (f32)lib_list_h) {
            f32 dst = Clamp(0.0f, row_top - (f32)lib_list_h * 0.4f, lib_max_px);
            ui_scroll_jump_smooth(&st->lib_scroll_px, &st->lib_scroll_target, dst,
                                  lib_max_px, (f32)(5 * list_row_h));
        }
    } else if (v->has_track && v->play_source == MEDIA_SOURCE_PLAYLIST && v->playlist_playing_idx >= 0 &&
               st->drag_mode != DRAG_PL_SCROLL &&
               (st->last_play_source != (i32)v->play_source || st->last_pl_playing_idx != v->playlist_playing_idx)) {
        f32 row_top = (f32)(v->playlist_playing_idx * list_row_h);
        f32 row_bot = row_top + (f32)list_row_h;
        if (row_top < st->pl_scroll_target || row_bot > st->pl_scroll_target + (f32)pl_list_h) {
            f32 dst = Clamp(0.0f, row_top - (f32)pl_list_h * 0.4f, pl_max_px);
            ui_scroll_jump_smooth(&st->pl_scroll_px, &st->pl_scroll_target, dst,
                                  pl_max_px, (f32)(5 * list_row_h));
        }
    }
    st->last_play_source = (i32)v->play_source;
    st->last_lib_playing_idx = v->lib_playing_idx;
    st->last_pl_playing_idx = v->playlist_playing_idx;

    b32 modal_open = (st->modal != MODAL_NONE);
    b32 popup_block = ui_pointer_in_popup(app);

    /* Track which list (Library vs Playlist) is hovered/active for Home/End/PgUp/PgDn. */
    if (!modal_open && !popup_block && my >= (f32)main_y && my < (f32)(main_y + main_h)) {
        if (mx >= (f32)view_x && mx < (f32)(view_x + lib_w)) st->active_list = 0;
        else if (mx >= (f32)pl_x && mx < (f32)(view_x + win_w)) st->active_list = 1;
    }

    /* Esc cleanly unfocuses the inline Filter textbox when no modal/popup is open. */
    if (!modal_open && !popup_block && ui_has_text_focus(app) && key_went_down(&app->input, KEY_ESCAPE)) {
        ui_focus(app, NULL);
    }

    /* Unified declarative keymap dispatch (shared include/fastc_keymap.h). */
    MpActionEnv act_env = {
        .list_row_h = list_row_h,
        .lib_vis = lib_vis,
        .lib_max_px = lib_max_px,
        .pl_vis = pl_vis,
        .pl_max_px = pl_max_px,
        .media_cmd_sent = &media_cmd_sent,
    };
    u32 mp_ctx = MP_CTX_GLOBAL
               | (modal_open ? MP_CTX_MODAL : 0u)
               | (popup_block ? MP_CTX_POPUP : 0u)
               | (ui_has_text_focus(app) ? MP_CTX_TEXT_INPUT : 0u)
               | ((st->active_list == 1) ? MP_CTX_LIST_PLAYLIST : MP_CTX_LIST_LIBRARY);
    KeymapBinding kb_hit;
    if (keymap_resolve_table(app, MP_KEYMAP, (i32)(sizeof(MP_KEYMAP) / sizeof(MP_KEYMAP[0])),
                             mp_ctx, &kb_hit)) {
        mp_dispatch_action(app, st, m, v, (MpActionId)kb_hit.verb, kb_hit.arg, &act_env);
        modal_open = (st->modal != MODAL_NONE);
    }

    b32 ldown = !modal_open && mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT);
    b32 lheld = !modal_open && mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT);
    b32 mdown = !modal_open && mouse_button_went_down(&app->input, MOUSE_BUTTON_MIDDLE);
    b32 shift_held = (app->input.modifiers & MODIFIER_SHIFT) != 0 || key_is_held(&app->input, KEY_SHIFT);

    /* Release active drags cleanly & commit grouped undo strokes. */
    if (!lheld && st->drag_mode != DRAG_NONE) {
        if (st->drag_mode == DRAG_PAINT_PL) {
            if (m->undo_end_group) m->undo_end_group();
            if (st->paint_dirty) undo_commit(app);
            st->paint_dirty = 0;
        } else if (st->drag_mode == DRAG_PL_REORDER) {
            if (m->undo_end_group) m->undo_end_group();
            if (st->paint_dirty) {
                undo_commit(app);
            } else if (st->pl_drag_from >= 0 && (u32)st->pl_drag_from < v->playlist_count) {
                /* Clean single-click on a Playlist row plays immediately (undoable with split shift). */
                mp_record_media_undo(app, st);
                if (m->play_playlist_row) m->play_playlist_row((u32)st->pl_drag_from);
                mp_opt_pos(st, v, 0.0f);
                media_cmd_sent = 1;
                if (st->split_ratio > 0.48f) {
                    undo_push(app, &st->split_ratio, sizeof(st->split_ratio));
                    st->split_ratio = 0.44f;
                }
                undo_commit(app);
            }
            st->paint_dirty = 0;
        } else if (st->drag_mode == DRAG_PAINT_REMOVE) {
            mp_commit_paint_remove(app, st, m, v);
        } else if (st->drag_mode == DRAG_SCRUB) {
            mp_record_media_undo(app, st);
            if (m->undo_end_group) m->undo_end_group();
            mp_opt_pos(st, v, st->scrub_preview_sec);
            media_cmd_sent = 1;
            undo_commit(app);
        } else if (st->drag_mode == DRAG_CROP_START || st->drag_mode == DRAG_CROP_END) {
            mp_record_media_undo(app, st);
            if (m->set_crop) m->set_crop(st->crop_preview_start, st->crop_preview_end, 1);
            mp_opt_crop(st, v, st->crop_preview_start, st->crop_preview_end);
            media_cmd_sent = 1;
            undo_commit(app);
        } else if (st->drag_mode == DRAG_PANE_SPLIT || st->drag_mode == DRAG_COL_LEN ||
                   st->drag_mode == DRAG_COL_DATE || st->drag_mode == DRAG_COL_PL_LEN) {
            undo_commit(app);
        }
        st->drag_mode = DRAG_NONE;
        st->paint_last_row = -1;
        st->pl_drag_from = -1;
    }

    /* ================= Root Vertical Layout (Zero Outer Padding, Zero Top Bar) ================= */
    UIWidget *root = ui_column(app, "mp_root");
    mp_style_box(root, 0, 0, 0.0f, th->canvas_bg);
    root->gap = 0;
    ui_begin(app, root);

    /* ---- 1. Main Split Area: [Music Dir | sb | → | gap | Split | gap | × | Playlist | sb] ---- */
    if (st->drag_mode == DRAG_PANE_SPLIT && lheld) {
        st->split_ratio = Clamp(0.25f, (mx - (f32)view_x) / (f32)win_w, 0.80f);
        lib_w = Clamp(260, (i32)((f32)usable_w * st->split_ratio), Max(260, usable_w - 220));
        pl_w = Max(200, usable_w - lib_w);
        div_x = view_x + lib_w;
        pl_x = view_x + lib_w + DIVIDER_W;
    }

    i32 div_hot = (!modal_open && !popup_block && my >= (f32)main_y && my < (f32)(main_y + main_h) &&
                   mx >= (f32)(div_x - 3) && mx <= (f32)(div_x + DIVIDER_W + 3));
    if (div_hot && ldown && st->drag_mode == DRAG_NONE) {
        undo_push(app, &st->split_ratio, sizeof(st->split_ratio));
        st->drag_mode = DRAG_PANE_SPLIT;
    }
    b32 any_song_row_hov = 0;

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

    /* Compact Music pane header with inline filter (eliminates dedicated top bar). */
    UIWidget *lib_banner = ui_row(app, "mp_lib_banner");
    mp_style_box(lib_banner, lib_w, pane_title_h, 3.0f,
                 src_is_lib ? mp_oklab(0.27f, -0.02f, -0.04f, 255) : th->chrome_bg);
    lib_banner->gap = 4;
    lib_banner->border = src_is_lib ? th->focus_border : th->border;
    ui_begin(app, lib_banner);
    char lib_dur_s[32];
    mp_format_time(v->library_total_sec, lib_dur_s, sizeof(lib_dur_s));
    char lib_hdr_buf[128];
    if (v->filter_query[0] && v->missing_tracks > 0u) {
        cstr_fmt(lib_hdr_buf, sizeof(lib_hdr_buf), "Music (%u / %u \xc2\xb7 %s \xc2\xb7 %u missing)",
                 v->filtered_tracks, v->total_tracks, lib_dur_s, v->missing_tracks);
    } else if (v->filter_query[0]) {
        cstr_fmt(lib_hdr_buf, sizeof(lib_hdr_buf), "Music (%u / %u \xc2\xb7 %s)",
                 v->filtered_tracks, v->total_tracks, lib_dur_s);
    } else if (v->missing_tracks > 0u) {
        cstr_fmt(lib_hdr_buf, sizeof(lib_hdr_buf), "Music (%u \xc2\xb7 %s \xc2\xb7 %u missing)",
                 v->total_tracks, lib_dur_s, v->missing_tracks);
    } else {
        cstr_fmt(lib_hdr_buf, sizeof(lib_hdr_buf), "Music (%u \xc2\xb7 %s)",
                 v->total_tracks, lib_dur_s);
    }
    UIWidget *lib_title = ui_label(app, "mp_lib_t", "%s", lib_hdr_buf);
    lib_title->width = ui_fill();
    lib_title->height = ui_px((f32)title_ctrl_h);
    lib_title->pad_x = 4.0f;
    lib_title->flags |= UI_BOLD | UI_ELLIPSIS;
    lib_title->color = src_is_lib ? draw_color(176, 228, 255, 255) : th->text;
    if (src_is_lib) {
        UIWidget *badge = ui_label(app, "mp_lib_badge", "LIBRARY");
        badge->height = ui_px((f32)title_ctrl_h);
        badge->flags |= UI_BOLD;
        badge->color = draw_color(134, 224, 192, 255);
    }

    UIWidget *search_ico = ui_label(app, "mp_flt_ico", "");
    search_ico->icon = UI_ICON_SEARCH;
    search_ico->width = ui_px(18);
    search_ico->height = ui_px((f32)title_ctrl_h);
    search_ico->color = th->text_dim;

    UIWidget *flt_box = ui_textbox(app, "mp_filter", st->filter_buf, (i32)sizeof(st->filter_buf));
    flt_box->width = ui_px(Clamp(96, lib_w / 3, 180));
    flt_box->height = ui_px((f32)title_ctrl_h);
    flt_box->background = th->sunken_bg;
    flt_box->border = th->border;
    flt_box->radius = 3.0f;
    flt_box->tooltip = "Filter Tracks  (/ or Ctrl+F)\nMatch UTF-8 / CJK / Cyrillic filenames";
    if (modal_open) flt_box->flags |= UI_DISABLED;
    if (!modal_open && st->filter_focus_req) {
        ui_focus(app, flt_box);
        st->filter_focus_req = 0;
    }
    if (!cstr_eq(st->filter_buf, st->last_filter_sent)) {
        s8_copy_z(s8_from_cstr(st->filter_buf), st->last_filter_sent, sizeof(st->last_filter_sent));
        if (m->set_filter) m->set_filter(st->filter_buf);
    }
    if (st->filter_buf[0]) {
        UIWidget *clr_f = ui_button(app, "mp_flt_clr", "");
        ui_apply_role(clr_f, UI_ROLE_SECONDARY);
        clr_f->icon = UI_ICON_CLOSE;
        clr_f->width = ui_px((f32)title_ctrl_h);
        clr_f->height = ui_px((f32)title_ctrl_h);
        clr_f->tooltip = "Clear Filter";
        if (modal_open) clr_f->flags |= UI_DISABLED;
        if (!modal_open && ui_clicked(app, clr_f)) {
            st->filter_buf[0] = '\0';
            st->last_filter_sent[0] = '\0';
            if (m->set_filter) m->set_filter("");
        }
    }
    ui_end(app);

    /* Column Layout: [Name | div | Length | div | Date | (sb + gap) | → Gutter | Safe Gap] */
    b32 lib_has_sb = (lib_max_px > 0.5f);
    i32 lib_sb_w   = lib_has_sb ? SCROLLBAR_W : 0;
    i32 lib_sb_gap = lib_has_sb ? SCROLLBAR_GUTTER_GAP : 0;
    i32 min_len_w  = Max(52, (i32)(ui_measure_text_px(app, FONT_MONO, live_font_px, "00:00", -1) + 10.0f));
    i32 min_date_w = Max(76, (i32)(ui_measure_text_px(app, FONT_MONO, live_font_px, "2026-12-31", -1) + 8.0f));
    i32 cols_avail = Max(160, lib_w - GUTTER_W - GUTTER_SPLIT_GAP - lib_sb_w - lib_sb_gap - COL_DIV_W * 2);
    i32 max_date_w = Min(240, Max(min_date_w, cols_avail - min_len_w - 64));
    i32 date_w = Clamp(min_date_w, (i32)st->col_date_w, max_date_w);
    i32 max_len_w  = Min(180, Max(min_len_w, cols_avail - date_w - 64));
    i32 len_w  = Clamp(min_len_w, (i32)st->col_len_w, max_len_w);
    i32 name_w = Max(56, cols_avail - len_w - date_w);
    i32 song_area_w = name_w + COL_DIV_W + len_w + COL_DIV_W + date_w;

    /* Dedicated 6px interactive column-split dividers (exact 1:1 mouse tracking, zero sort collision). */
    f32 x_div_len  = (f32)(view_x + name_w);
    f32 x_div_date = (f32)(view_x + name_w + COL_DIV_W + len_w);
    b32 in_lib_hdr = (!modal_open && !popup_block && my >= (f32)col_hdr_y && my < (f32)(col_hdr_y + hdr_row_h));
    i32 cdiv_len_hot  = (st->drag_mode == DRAG_COL_LEN) ||
                        (in_lib_hdr && mx >= x_div_len - 2.0f && mx <= x_div_len + (f32)COL_DIV_W + 2.0f);
    i32 cdiv_date_hot = (st->drag_mode == DRAG_COL_DATE) ||
                        (in_lib_hdr && mx >= x_div_date - 2.0f && mx <= x_div_date + (f32)COL_DIV_W + 2.0f);
    if (in_lib_hdr && ldown && st->drag_mode == DRAG_NONE) {
        if (cdiv_len_hot) {
            undo_push(app, &st->col_len_w, sizeof(st->col_len_w));
            st->drag_mode = DRAG_COL_LEN;
            st->drag_anchor_x = mx;
            st->drag_start_val = (f32)len_w;
        } else if (cdiv_date_hot) {
            undo_push(app, &st->col_date_w, sizeof(st->col_date_w));
            undo_push(app, &st->col_len_w, sizeof(st->col_len_w));
            st->drag_mode = DRAG_COL_DATE;
            st->drag_anchor_x = mx;
            st->drag_start_val = (f32)date_w;
            st->drag_start_val2 = (f32)len_w;
        }
    }
    if (st->drag_mode == DRAG_COL_LEN && lheld) {
        f32 dx = mx - st->drag_anchor_x;
        st->col_len_w = Clamp((f32)min_len_w, st->drag_start_val - dx, (f32)max_len_w);
    } else if (st->drag_mode == DRAG_COL_DATE && lheld) {
        /* Move ONLY the Length|Date seam: Name stays fixed while Length & Date trade width 1:1. */
        f32 dx = mx - st->drag_anchor_x;
        f32 min_dx = Max((f32)min_len_w - st->drag_start_val2, st->drag_start_val - (f32)max_date_w);
        f32 max_dx = Min(170.0f - st->drag_start_val2, st->drag_start_val - (f32)min_date_w);
        if (min_dx > max_dx) min_dx = max_dx = 0.0f;
        f32 eff_dx = Clamp(min_dx, dx, max_dx);
        st->col_date_w = st->drag_start_val - eff_dx;
        st->col_len_w  = st->drag_start_val2 + eff_dx;
    }

    UIWidget *col_hdr = ui_row(app, "mp_col_hdr");
    mp_style_box(col_hdr, lib_w, hdr_row_h, 0.0f, th->chrome_bg);
    col_hdr->gap = 0;
    col_hdr->border = th->border;
    ui_begin(app, col_hdr);

    const char *arrow = st->sort_desc ? " \xe2\x96\xbe" : " \xe2\x96\xb4";
    UIWidget *h_name = ui_button(app, "mp_sort_name", "Name%s",
                                 st->sort_col == MEDIA_SORT_NAME ? arrow : "");
    ui_apply_role(h_name, UI_ROLE_QUIET);
    h_name->width = ui_px((f32)name_w);
    h_name->height = ui_px((f32)hdr_row_h);
    h_name->pad_x = 8.0f;
    h_name->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
    h_name->tooltip = "Sort by Name";
    if (st->sort_col == MEDIA_SORT_NAME) h_name->flags |= UI_BOLD;
    if (modal_open) h_name->flags |= UI_DISABLED;
    if (!modal_open && ui_clicked(app, h_name) && st->drag_mode == DRAG_NONE) {
        mp_set_sort(app, st, m, MEDIA_SORT_NAME, 0, 1, -1);
    }

    UIWidget *cdiv_len = ui_column(app, "mp_cdiv_len");
    cdiv_len->width = ui_px((f32)COL_DIV_W);
    cdiv_len->height = ui_px((f32)hdr_row_h);
    cdiv_len->tooltip = "Drag to resize Name / Length columns";
    ui_custom_draw(app, cdiv_len, mp_draw_col_divider, &cdiv_len_hot, sizeof(cdiv_len_hot));

    UIWidget *h_len = ui_button(app, "mp_sort_len", "Length%s",
                                st->sort_col == MEDIA_SORT_LENGTH ? arrow : "");
    ui_apply_role(h_len, UI_ROLE_QUIET);
    h_len->width = ui_px((f32)len_w);
    h_len->height = ui_px((f32)hdr_row_h);
    h_len->flags |= UI_ELLIPSIS;
    h_len->tooltip = "Sort by Length";
    if (st->sort_col == MEDIA_SORT_LENGTH) h_len->flags |= UI_BOLD;
    if (modal_open) h_len->flags |= UI_DISABLED;
    if (!modal_open && ui_clicked(app, h_len) && st->drag_mode == DRAG_NONE) {
        mp_set_sort(app, st, m, MEDIA_SORT_LENGTH, 1, 1, -1);
    }

    UIWidget *cdiv_date = ui_column(app, "mp_cdiv_date");
    cdiv_date->width = ui_px((f32)COL_DIV_W);
    cdiv_date->height = ui_px((f32)hdr_row_h);
    cdiv_date->tooltip = "Drag to resize Length / Date columns";
    ui_custom_draw(app, cdiv_date, mp_draw_col_divider, &cdiv_date_hot, sizeof(cdiv_date_hot));

    u32 date_sort_id = st->date_mode ? MEDIA_SORT_MODIFIED : MEDIA_SORT_CREATED;
    UIWidget *h_date = ui_button(app, "mp_sort_date", "%s%s",
                                 st->date_mode ? "Modified" : "Added",
                                 (u32)st->sort_col == date_sort_id ? arrow : "");
    ui_apply_role(h_date, UI_ROLE_QUIET);
    h_date->width = ui_px((f32)date_w);
    h_date->height = ui_px((f32)hdr_row_h);
    h_date->flags |= UI_ELLIPSIS;
    h_date->tooltip = "Sort by Date\nRight-click to switch Added / Modified";
    if ((u32)st->sort_col == date_sort_id) h_date->flags |= UI_BOLD;
    if (modal_open) h_date->flags |= UI_DISABLED;
    UISignal date_sig = ui_signal(app, h_date);
    if (!modal_open && date_sig.right_clicked) {
        i32 next_dm = !st->date_mode;
        mp_set_sort(app, st, m, next_dm ? MEDIA_SORT_MODIFIED : MEDIA_SORT_CREATED, st->sort_desc, 0, next_dm);
    } else if (!modal_open && date_sig.clicked && st->drag_mode == DRAG_NONE) {
        mp_set_sort(app, st, m, (i32)date_sort_id, 1, 1, -1);
    }

    if (lib_has_sb) {
        UIWidget *sb_hdr_sp = ui_column(app, "mp_lib_sb_hdr");
        sb_hdr_sp->width = ui_px((f32)(lib_sb_w + lib_sb_gap));
        sb_hdr_sp->height = ui_px((f32)hdr_row_h);
    }

    UIWidget *g_hdr = ui_label(app, "mp_g_hdr", "");
    g_hdr->icon = UI_ICON_ARROW_RIGHT;
    g_hdr->width = ui_px((f32)GUTTER_W);
    g_hdr->height = ui_px((f32)hdr_row_h);
    g_hdr->color = th->text_dim;
    g_hdr->tooltip = "Transfer Gutter\nClick or drag down (or Shift+Click/Drag rows) to add tracks to Playlist";

    UIWidget *g_gap_hdr = ui_column(app, "mp_g_gap_hdr");
    g_gap_hdr->width = ui_px((f32)GUTTER_SPLIT_GAP);
    g_gap_hdr->height = ui_px((f32)hdr_row_h);
    ui_end(app);

    /* Virtualized Library Rows (O(visible rows)) + Smooth Sub-Pixel Scroll + Right-Side Scrollbar */
    b32 in_lib = (!modal_open && !popup_block && mx >= (f32)view_x && mx < (f32)(view_x + lib_w) &&
                  my >= (f32)lib_list_y && my < (f32)(lib_list_y + lib_list_h));
    if (in_lib && st->drag_mode == DRAG_NONE && app->input.wheel_y != 0.0f) {
        f32 lines = get_scroll_lines(&app->input, lib_vis);
        st->lib_scroll_target = Clamp(0.0f, st->lib_scroll_target - app->input.wheel_y * lines * (f32)list_row_h, lib_max_px);
    }
    i32 lib_sb_x = view_x + song_area_w;
    UIScrollThumb lib_thumb = ui_scrollbar_update_px(
        app, lib_sb_x, lib_list_y, SCROLLBAR_W, lib_list_h,
        lib_content_px, (f32)lib_list_h, &st->lib_scroll_px, &st->lib_scroll_target,
        !modal_open && !popup_block, &st->drag_mode, DRAG_LIB_SCROLL, &st->scroll_drag_grab);
    b32 scroll_anim = ui_scroll_smooth_step(&st->lib_scroll_px, &st->lib_scroll_target, lib_max_px, app->input.dt);
    i32 lib_first_row = (v->filtered_tracks > 0)
                      ? Clamp(0, (i32)(st->lib_scroll_px / (f32)list_row_h), (i32)v->filtered_tracks - 1)
                      : 0;
    st->lib_scroll = (i32)(st->lib_scroll_target / (f32)list_row_h + 0.5f);
    b32 lib_win_miss = (lib_first_row < (i32)v->lib_offset) ||
                       ((u32)(lib_first_row + lib_vis + 2) > v->lib_offset + v->lib_count &&
                        v->lib_offset + v->lib_count < v->filtered_tracks);
    if (lib_win_miss && m->set_lib_window) {
        u32 next_off = (u32)Max(0, lib_first_row - 32);
        m->set_lib_window(next_off);
    }
    i32 lib_win_base = (lib_first_row >= (i32)v->lib_offset)
                     ? Clamp(0, lib_first_row - (i32)v->lib_offset, (i32)v->lib_count)
                     : 0;
    i32 lib_sub_px = (i32)(st->lib_scroll_px - (f32)(lib_first_row * list_row_h) + 0.5f);

    UIWidget *lib_body = ui_row(app, "mp_lib_body");
    mp_style_box(lib_body, lib_w, lib_list_h, 0.0f, th->panel_bg);
    lib_body->gap = 0;
    ui_begin(app, lib_body);

    UIWidget *lib_list = ui_column(app, "mp_lib_list");
    mp_style_box(lib_list, song_area_w, lib_list_h, 0.0f, th->panel_bg);
    lib_list->gap = 0;
    lib_list->scroll_y = lib_sub_px;
    ui_begin(app, lib_list);

    i32 lib_rows_to_draw = 0;
    if (v->error_text[0] && v->total_tracks == 0) {
        UIWidget *err = ui_label(app, "mp_lib_err", "  %s", v->error_text);
        err->width = ui_fill();
        err->height = ui_px((f32)(list_row_h + 4));
        err->flags |= UI_ELLIPSIS;
        err->color = draw_color(255, 154, 146, 255);
    } else if (v->filtered_tracks == 0) {
        UIWidget *emp = ui_label(app, "mp_lib_empty",
            v->scan_busy ? "  Scanning music directory..."
                         : "  No audio files found. Open a folder (Ctrl+O).");
        emp->width = ui_fill();
        emp->height = ui_px((f32)(list_row_h + 4));
        emp->flags |= UI_ELLIPSIS;
        emp->color = th->text_muted;
    } else {
        i32 lib_avail = Max(0, (i32)v->lib_count - lib_win_base);
        lib_rows_to_draw = Min(Min(lib_vis + 2, MEDIA_WINDOW_ROWS), lib_avail);
        for (i32 r = 0; r < lib_rows_to_draw; ++r) {
            const MediaRow *row = &v->lib_rows[lib_win_base + r];
            u32 abs_idx = v->lib_offset + (u32)(lib_win_base + r);
            i32 ry0 = lib_list_y + r * list_row_h - lib_sub_px;
            b32 row_hov = (!modal_open && !popup_block &&
                           (st->drag_mode == DRAG_NONE || st->drag_mode == DRAG_PAINT_PL) &&
                           mx >= (f32)view_x && mx < (f32)(view_x + song_area_w) &&
                           my >= (f32)lib_list_y && my < (f32)(lib_list_y + lib_list_h) &&
                           my >= (f32)ry0 && my < (f32)(ry0 + list_row_h));
            if (row_hov) any_song_row_hov = 1;

            char rk[32];
            cstr_fmt(rk, sizeof(rk), "lr_%d", r);
            UIWidget *rw = ui_row(app, rk);
            DrawColor rbg = (row->is_playing && row_hov) ? mp_oklab(0.39f, -0.060f, 0.016f, 255)
                          : row->is_playing              ? mp_oklab(0.32f, -0.045f, 0.010f, 255)
                          : row_hov                      ? th->control_hot_bg
                          : (abs_idx & 1u)               ? draw_color(31, 34, 40, 255)
                                                         : th->panel_bg;
            mp_style_box(rw, song_area_w, list_row_h, 0.0f, rbg);
            rw->gap = 0;
            if (row->is_playing) {
                ui_custom_draw(app, rw, mp_draw_playing_accent, NULL, 0);
            }
            ui_begin(app, rw);

            DrawColor no_bg = draw_color(0, 0, 0, 0);
            DrawColor play_fg = row_hov ? draw_color(198, 252, 226, 255) : draw_color(164, 238, 206, 255);
            DrawColor miss_fg = draw_color(192, 126, 126, 255);
            DrawColor miss_tag_fg = draw_color(224, 134, 128, 255);

            /* Full-row clickable columns: Name, Length, and Date all trigger play / Shift+Click add. */
            char nk[32];
            cstr_fmt(nk, sizeof(nk), "ln_%d", r);
            UIWidget *nb = ui_button(app, nk, "%s%s",
                                     row->is_playing ? "\xe2\x96\xb8 " : "",
                                     row->name);
            ui_apply_role(nb, UI_ROLE_QUIET);
            nb->width = ui_px((f32)name_w);
            nb->height = ui_px((f32)list_row_h);
            nb->pad_x = 8.0f;
            nb->bg_hot = no_bg;
            nb->bg_active = no_bg;
            nb->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            if (row->is_playing) nb->flags |= UI_BOLD;
            nb->color = row->missing    ? miss_fg
                      : row->is_playing ? play_fg
                                        : th->text;
            nb->color_hot = nb->color;
            if (row->missing) {
                char exp_p[MEDIA_PATH_MAX];
                mp_format_expected_path(v, row, exp_p, sizeof(exp_p));
                ui_tooltip(app, nb, "File not found\nExpected: %s", exp_p);
            }
            if (modal_open) nb->flags |= UI_DISABLED;
            UISignal nsig = ui_signal(app, nb);

            /* Subtle vertical column guide between Name and Length */
            char d1k[32];
            cstr_fmt(d1k, sizeof(d1k), "ld1_%d", r);
            UIWidget *dg1 = ui_column(app, d1k);
            dg1->width = ui_px((f32)COL_DIV_W);
            dg1->height = ui_px((f32)list_row_h);
            ui_custom_draw(app, dg1, mp_draw_col_guide, &cdiv_len_hot, sizeof(cdiv_len_hot));

            /* Length column (clickable part of row) */
            char lbuf[24];
            if (row->missing) {
                s8_copy_z(s8_lit("missing"), lbuf, sizeof(lbuf));
            } else if (row->duration_sec <= 0.0f && v->scan_busy) {
                s8_copy_z(s8_lit("--:--"), lbuf, sizeof(lbuf));
            } else {
                mp_format_time((f64)mp_row_effective_dur(row), lbuf, sizeof(lbuf));
            }
            char lk[32];
            cstr_fmt(lk, sizeof(lk), "ll_%d", r);
            UIWidget *ll = ui_button(app, lk, "%s", lbuf);
            ui_apply_role(ll, UI_ROLE_QUIET);
            ll->width = ui_px((f32)len_w);
            ll->height = ui_px((f32)list_row_h);
            ll->pad_x = 3.0f;
            ll->bg_hot = no_bg;
            ll->bg_active = no_bg;
            ll->flags |= UI_MONO | UI_ALIGN_CENTER | UI_ELLIPSIS;
            ll->color = row->missing    ? miss_tag_fg
                      : row->has_crop   ? draw_color(240, 206, 134, 255)
                      : row->is_playing ? play_fg
                                        : th->text_muted;
            ll->color_hot = ll->color;
            if (row->missing) {
                char exp_p[MEDIA_PATH_MAX];
                mp_format_expected_path(v, row, exp_p, sizeof(exp_p));
                ui_tooltip(app, ll, "File not found\nExpected: %s", exp_p);
            }
            if (modal_open) ll->flags |= UI_DISABLED;
            UISignal lsig = ui_signal(app, ll);

            /* Subtle vertical column guide between Length and Date */
            char d2k[32];
            cstr_fmt(d2k, sizeof(d2k), "ld2_%d", r);
            UIWidget *dg2 = ui_column(app, d2k);
            dg2->width = ui_px((f32)COL_DIV_W);
            dg2->height = ui_px((f32)list_row_h);
            ui_custom_draw(app, dg2, mp_draw_col_guide, &cdiv_date_hot, sizeof(cdiv_date_hot));

            /* Date column (Created or Modified — clickable part of row) */
            char dbuf[24];
            mp_format_date(st->date_mode ? row->modified_sec : row->created_sec, dbuf, sizeof(dbuf));
            char dk[32];
            cstr_fmt(dk, sizeof(dk), "ld_%d", r);
            UIWidget *dl = ui_button(app, dk, "%s", dbuf);
            ui_apply_role(dl, UI_ROLE_QUIET);
            dl->width = ui_px((f32)date_w);
            dl->height = ui_px((f32)list_row_h);
            dl->pad_x = 3.0f;
            dl->bg_hot = no_bg;
            dl->bg_active = no_bg;
            dl->flags |= UI_MONO | UI_ALIGN_CENTER | UI_ELLIPSIS;
            dl->color = row->is_playing ? draw_color(142, 214, 184, 255) : th->text_dim;
            dl->color_hot = dl->color;
            if (modal_open) dl->flags |= UI_DISABLED;
            UISignal dsig = ui_signal(app, dl);

            b32 row_pressed = !modal_open && (nsig.pressed || lsig.pressed || dsig.pressed ||
                                              (row_hov && ldown && st->drag_mode == DRAG_NONE));
            if (row_pressed) {
                st->active_list = 0;
                if (shift_held) {
                    if (!row->missing) {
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
                } else {
                    if (row->missing) {
                        /* Re-probe immediately on click: plays if file returned, otherwise reports missing. */
                        if (m->play_library_row) m->play_library_row(abs_idx);
                        media_cmd_sent = 1;
                    } else {
                        mp_record_media_undo(app, st);
                        if (m->play_library_row) m->play_library_row(abs_idx);
                        mp_opt_pos(st, v, 0.0f);
                        media_cmd_sent = 1;
                        if (st->split_ratio < 0.62f) {
                            undo_push(app, &st->split_ratio, sizeof(st->split_ratio));
                            st->split_ratio = 0.66f;
                        }
                        undo_commit(app);
                    }
                }
            }

            /* Continuous paint-drag over library rows */
            if (st->drag_mode == DRAG_PAINT_PL && lheld &&
                (row_hov || nsig.hovered || lsig.hovered || dsig.hovered)) {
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

            ui_end(app); /* lr_%d */
        }
    }
    ui_end(app); /* mp_lib_list */

    /* Right-side overflow scrollbar + guarded non-interactive hairline gap before + transfer gutter */
    if (lib_has_sb) {
        ui_scrollbar_draw(app, "lib_sb", SCROLLBAR_W, lib_list_h, lib_thumb);
        UIWidget *sb_gap = ui_column(app, "mp_lib_sb_gap");
        sb_gap->width = ui_px((f32)SCROLLBAR_GUTTER_GAP);
        sb_gap->height = ui_px((f32)lib_list_h);
        i32 sb_hot = lib_thumb.hot ? 1 : 0;
        ui_custom_draw(app, sb_gap, mp_draw_col_guide, &sb_hot, sizeof(sb_hot));
    }

    /* Dedicated Transfer Gutter Column (+ add button + safe gap before center splitter) */
    UIWidget *gut_col = ui_column(app, "mp_lib_gut_col");
    mp_style_box(gut_col, GUTTER_W + GUTTER_SPLIT_GAP, lib_list_h, 0.0f, th->panel_bg);
    gut_col->gap = 0;
    gut_col->scroll_y = lib_sub_px;
    ui_begin(app, gut_col);
    for (i32 r = 0; r < lib_rows_to_draw; ++r) {
        const MediaRow *row = &v->lib_rows[lib_win_base + r];
        u32 abs_idx = v->lib_offset + (u32)(lib_win_base + r);
        char grk[32];
        cstr_fmt(grk, sizeof(grk), "lgr_%d", r);
        UIWidget *grw = ui_row(app, grk);
        DrawColor gbg = row->is_playing ? mp_oklab(0.32f, -0.045f, 0.010f, 255)
                      : (abs_idx & 1u)  ? draw_color(31, 34, 40, 255)
                                        : th->panel_bg;
        mp_style_box(grw, GUTTER_W + GUTTER_SPLIT_GAP, list_row_h, 0.0f, gbg);
        grw->gap = 0;
        ui_begin(app, grw);

        char gk[32];
        cstr_fmt(gk, sizeof(gk), "lg_%d", r);
        UIWidget *gut = ui_button(app, gk, "");
        ui_apply_role(gut, UI_ROLE_QUIET);
        gut->icon = row->in_playlist ? UI_ICON_CHECK : UI_ICON_ARROW_RIGHT;
        gut->width = ui_px((f32)GUTTER_W);
        gut->height = ui_px((f32)list_row_h);
        gut->color = row->in_playlist ? draw_color(134, 220, 184, 255) : th->text_dim;
        gut->tooltip = row->missing
            ? "File not found on disk"
            : row->in_playlist
                ? "In Playlist"
                : "Add to Playlist\nClick or drag down to paint multiple tracks";
        if (modal_open || row->missing) gut->flags |= UI_DISABLED;
        UISignal gsig = ui_signal(app, gut);
        if (!modal_open && !row->missing && gsig.pressed) {
            st->active_list = 0;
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
        if (st->drag_mode == DRAG_PAINT_PL && lheld && gsig.hovered) {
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

        char sk[32];
        cstr_fmt(sk, sizeof(sk), "ls_%d", r);
        UIWidget *safe_gap = ui_column(app, sk);
        safe_gap->width = ui_px((f32)GUTTER_SPLIT_GAP);
        safe_gap->height = ui_px((f32)list_row_h);

        ui_end(app); /* lgr_%d */
    }
    ui_end(app); /* mp_lib_gut_col */
    ui_end(app); /* mp_lib_body */
    ui_end(app); /* mp_lib_pane */

    /* === Center Vertical Split Divider === */
    UIWidget *div_w = ui_column(app, "mp_div");
    mp_style_box(div_w, DIVIDER_W, main_h, 0.0f, th->canvas_bg);
    i32 div_state = (div_hot || st->drag_mode == DRAG_PANE_SPLIT) ? 1 : 0;
    ui_custom_draw(app, div_w, mp_draw_splitter, &div_state, sizeof(div_state));

    /* === Right Pane: Persistent Playlist (Mirrored × Remove Gutter Adjacent to Split) === */
    UIWidget *pl_pane = ui_column(app, "mp_pl_pane");
    mp_style_box(pl_pane, pl_w, main_h, 0.0f, th->panel_bg);
    pl_pane->gap = 0;
    ui_begin(app, pl_pane);

    UIWidget *pl_banner = ui_row(app, "mp_pl_hdr");
    mp_style_box(pl_banner, pl_w, pane_title_h, 3.0f,
                 src_is_pl ? mp_oklab(0.27f, -0.02f, -0.04f, 255) : th->chrome_bg);
    pl_banner->gap = 4;
    pl_banner->border = src_is_pl ? th->focus_border : th->border;
    ui_begin(app, pl_banner);

    char pl_dur_s[32];
    mp_format_time(v->playlist_total_sec, pl_dur_s, sizeof(pl_dur_s));
    char pl_hdr_buf[128];
    if (v->playlist_missing > 0u) {
        cstr_fmt(pl_hdr_buf, sizeof(pl_hdr_buf), "Playlist (%u \xc2\xb7 %s \xc2\xb7 %u missing)",
                 v->playlist_count, pl_dur_s, v->playlist_missing);
    } else {
        cstr_fmt(pl_hdr_buf, sizeof(pl_hdr_buf), "Playlist (%u \xc2\xb7 %s)",
                 v->playlist_count, pl_dur_s);
    }
    UIWidget *pl_title = ui_label(app, "mp_pl_t", "%s", pl_hdr_buf);
    pl_title->tooltip = "Playlist\nDrop a folder or audio files here to add them directly";
    pl_title->width = ui_fill();
    pl_title->height = ui_px((f32)title_ctrl_h);
    pl_title->pad_x = 4.0f;
    pl_title->flags |= UI_BOLD | UI_ELLIPSIS;
    pl_title->color = src_is_pl ? draw_color(176, 228, 255, 255) : th->text;

    if (src_is_pl) {
        UIWidget *pbadge = ui_label(app, "mp_pl_badge", "PLAYLIST");
        pbadge->height = ui_px((f32)title_ctrl_h);
        pbadge->flags |= UI_BOLD;
        pbadge->color = draw_color(134, 224, 192, 255);
    }

    UIWidget *pl_clr = ui_button(app, "mp_pl_clr", "Clear");
    ui_apply_role(pl_clr, UI_ROLE_SECONDARY);
    f32 clr_w = ui_measure_text_px(app, FONT_REGULAR, live_font_px, "Clear", -1) + 18.0f;
    pl_clr->width = ui_px(Max(48.0f, clr_w));
    pl_clr->height = ui_px((f32)title_ctrl_h);
    pl_clr->flags |= UI_ELLIPSIS;
    pl_clr->tooltip = "Clear Playlist\nRemove all tracks (Ctrl+Z to undo)";
    if (v->playlist_count == 0 || modal_open) pl_clr->flags |= UI_DISABLED;
    if (!modal_open && v->playlist_count > 0 && ui_clicked(app, pl_clr) && m->playlist_clear) {
        mp_record_media_undo(app, st);
        m->playlist_clear();
        undo_commit(app);
    }
    ui_end(app);

    /* Mirrored Playlist Column Header: [Safe Gap | × Remove Gutter | Track | div | Length | (sb)] */
    b32 pl_has_sb = (pl_max_px > 0.5f);
    i32 pl_sb_w   = pl_has_sb ? SCROLLBAR_W : 0;
    i32 pl_avail  = Max(116, pl_w - GUTTER_SPLIT_GAP - GUTTER_W - pl_sb_w - COL_DIV_W);
    i32 max_pl_len_w = Min(160, Max(min_len_w, pl_avail - 64));
    i32 pl_len_w = Clamp(min_len_w, (i32)st->col_pl_len_w, max_pl_len_w);
    i32 pl_name_w = Max(56, pl_avail - pl_len_w);
    i32 pl_row_w = pl_w - pl_sb_w;

    f32 x_div_pl_len = (f32)(pl_x + GUTTER_SPLIT_GAP + GUTTER_W + pl_name_w);
    i32 cdiv_pl_len_hot = (st->drag_mode == DRAG_COL_PL_LEN) ||
                          (in_lib_hdr && mx >= x_div_pl_len - 2.0f && mx <= x_div_pl_len + (f32)COL_DIV_W + 2.0f);
    if (in_lib_hdr && ldown && st->drag_mode == DRAG_NONE && cdiv_pl_len_hot) {
        undo_push(app, &st->col_pl_len_w, sizeof(st->col_pl_len_w));
        st->drag_mode = DRAG_COL_PL_LEN;
        st->drag_anchor_x = mx;
        st->drag_start_val = (f32)pl_len_w;
    }
    if (st->drag_mode == DRAG_COL_PL_LEN && lheld) {
        f32 dx = mx - st->drag_anchor_x;
        st->col_pl_len_w = Clamp((f32)min_len_w, st->drag_start_val - dx, (f32)max_pl_len_w);
    }

    UIWidget *pl_col = ui_row(app, "mp_pl_col");
    mp_style_box(pl_col, pl_w, hdr_row_h, 0.0f, th->chrome_bg);
    pl_col->gap = 0;
    pl_col->border = th->border;
    ui_begin(app, pl_col);

    UIWidget *pl_gap_hdr = ui_column(app, "mp_pl_gap_hdr");
    pl_gap_hdr->width = ui_px((f32)GUTTER_SPLIT_GAP);
    pl_gap_hdr->height = ui_px((f32)hdr_row_h);

    UIWidget *pc_rm = ui_label(app, "mp_pc_rm", "");
    pc_rm->icon = UI_ICON_CLOSE;
    pc_rm->width = ui_px((f32)GUTTER_W);
    pc_rm->height = ui_px((f32)hdr_row_h);
    pc_rm->color = th->text_dim;
    pc_rm->tooltip = "Remove Gutter\nClick or drag down (or Shift+Click/Drag rows) to remove tracks";

    UIWidget *pc_trk = ui_label(app, "mp_pc_trk", "Track");
    pc_trk->width = ui_px((f32)pl_name_w);
    pc_trk->height = ui_px((f32)hdr_row_h);
    pc_trk->pad_x = 6.0f;
    pc_trk->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
    pc_trk->color = th->text_muted;

    UIWidget *cdiv_pl_len = ui_column(app, "mp_cdiv_pl_len");
    cdiv_pl_len->width = ui_px((f32)COL_DIV_W);
    cdiv_pl_len->height = ui_px((f32)hdr_row_h);
    cdiv_pl_len->tooltip = "Drag to resize Track / Length columns";
    ui_custom_draw(app, cdiv_pl_len, mp_draw_col_divider, &cdiv_pl_len_hot, sizeof(cdiv_pl_len_hot));

    UIWidget *pc_len = ui_label(app, "mp_pc_len", "Length");
    pc_len->width = ui_px((f32)pl_len_w);
    pc_len->height = ui_px((f32)hdr_row_h);
    pc_len->flags |= UI_ALIGN_CENTER | UI_ELLIPSIS;
    pc_len->color = th->text_muted;
    if (pl_has_sb) {
        UIWidget *pl_sb_hdr = ui_column(app, "mp_pl_sb_hdr");
        pl_sb_hdr->width = ui_px((f32)pl_sb_w);
        pl_sb_hdr->height = ui_px((f32)hdr_row_h);
    }
    ui_end(app);

    b32 in_pl = (!modal_open && !popup_block && mx >= (f32)pl_x && mx < (f32)(view_x + win_w) &&
                 my >= (f32)pl_list_y && my < (f32)(pl_list_y + pl_list_h));
    if (in_pl && st->drag_mode == DRAG_NONE && app->input.wheel_y != 0.0f) {
        f32 lines = get_scroll_lines(&app->input, pl_vis);
        st->pl_scroll_target = Clamp(0.0f, st->pl_scroll_target - app->input.wheel_y * lines * (f32)list_row_h, pl_max_px);
    }
    i32 pl_sb_x = pl_x + pl_row_w;
    UIScrollThumb pl_thumb = ui_scrollbar_update_px(
        app, pl_sb_x, pl_list_y, SCROLLBAR_W, pl_list_h,
        pl_content_px, (f32)pl_list_h, &st->pl_scroll_px, &st->pl_scroll_target,
        !modal_open && !popup_block, &st->drag_mode, DRAG_PL_SCROLL, &st->scroll_drag_grab);
    scroll_anim |= ui_scroll_smooth_step(&st->pl_scroll_px, &st->pl_scroll_target, pl_max_px, app->input.dt);
    i32 pl_first_row = (v->playlist_count > 0)
                     ? Clamp(0, (i32)(st->pl_scroll_px / (f32)list_row_h), (i32)v->playlist_count - 1)
                     : 0;
    st->pl_scroll = (i32)(st->pl_scroll_target / (f32)list_row_h + 0.5f);
    b32 pl_win_miss = (pl_first_row < (i32)v->pl_offset) ||
                      ((u32)(pl_first_row + pl_vis + 2) > v->pl_offset + v->pl_count &&
                       v->pl_offset + v->pl_count < v->playlist_count);
    if (pl_win_miss && m->set_pl_window) {
        u32 next_off = (u32)Max(0, pl_first_row - 32);
        m->set_pl_window(next_off);
    }
    i32 pl_win_base = (pl_first_row >= (i32)v->pl_offset)
                    ? Clamp(0, pl_first_row - (i32)v->pl_offset, (i32)v->pl_count)
                    : 0;
    i32 pl_sub_px = (i32)(st->pl_scroll_px - (f32)(pl_first_row * list_row_h) + 0.5f);

    UIWidget *pl_body = ui_row(app, "mp_pl_body");
    mp_style_box(pl_body, pl_w, pl_list_h, 0.0f, th->panel_bg);
    pl_body->gap = 0;
    ui_begin(app, pl_body);

    UIWidget *pl_list = ui_column(app, "mp_pl_list");
    mp_style_box(pl_list, pl_row_w, pl_list_h, 0.0f, th->panel_bg);
    pl_list->gap = 0;
    pl_list->scroll_y = pl_sub_px;
    ui_begin(app, pl_list);

    if (v->playlist_count > 0) {
        i32 pl_rows_avail = Max(0, (i32)v->pl_count - pl_win_base);
        i32 rows_to_draw = Min(Min(pl_vis + 2, MEDIA_WINDOW_ROWS), pl_rows_avail);
        i32 pl_song_x0 = pl_x + GUTTER_SPLIT_GAP + GUTTER_W;
        i32 pl_song_x1 = pl_x + pl_row_w;
        for (i32 r = 0; r < rows_to_draw; ++r) {
            const MediaRow *row = &v->pl_rows[pl_win_base + r];
            u32 pidx = v->pl_offset + (u32)(pl_win_base + r);
            b32 marked_rm = (st->drag_mode == DRAG_PAINT_REMOVE && mp_paint_rm_has(st, r));
            i32 ry0 = pl_list_y + r * list_row_h - pl_sub_px;
            b32 row_hov = (!modal_open && !popup_block &&
                           (st->drag_mode == DRAG_NONE || st->drag_mode == DRAG_PL_REORDER ||
                            st->drag_mode == DRAG_PAINT_REMOVE) &&
                           mx >= (f32)pl_song_x0 && mx < (f32)pl_song_x1 &&
                           my >= (f32)pl_list_y && my < (f32)(pl_list_y + pl_list_h) &&
                           my >= (f32)ry0 && my < (f32)(ry0 + list_row_h));
            if (row_hov) any_song_row_hov = 1;

            char rk[32];
            cstr_fmt(rk, sizeof(rk), "pr_%d", r);
            UIWidget *rw = ui_row(app, rk);
            DrawColor rbg = marked_rm                    ? mp_oklab(0.28f, 0.07f, 0.02f, 255)
                          : (row->is_playing && row_hov) ? mp_oklab(0.39f, -0.060f, 0.016f, 255)
                          : row->is_playing              ? mp_oklab(0.32f, -0.045f, 0.010f, 255)
                          : row_hov                      ? th->control_hot_bg
                          : (pidx & 1u)                  ? draw_color(31, 34, 40, 255)
                                                         : th->panel_bg;
            mp_style_box(rw, pl_row_w, list_row_h, 0.0f, rbg);
            rw->gap = 0;
            if (row->is_playing && !marked_rm) {
                ui_custom_draw(app, rw, mp_draw_playing_accent, NULL, 0);
            }
            ui_begin(app, rw);

            /* Mirrored safe non-interactive gap between split divider and × remove gutter */
            char psk[32];
            cstr_fmt(psk, sizeof(psk), "ps_%d", r);
            UIWidget *pl_gap = ui_column(app, psk);
            pl_gap->width = ui_px((f32)GUTTER_SPLIT_GAP);
            pl_gap->height = ui_px((f32)list_row_h);

            /* Mirrored × remove gutter: click or drag down to paint removals atomically */
            char xk[32];
            cstr_fmt(xk, sizeof(xk), "px_%d", r);
            UIWidget *rm = ui_button(app, xk, "");
            ui_apply_role(rm, UI_ROLE_QUIET);
            rm->icon = UI_ICON_CLOSE;
            rm->width = ui_px((f32)GUTTER_W);
            rm->height = ui_px((f32)list_row_h);
            rm->color = marked_rm ? draw_color(255, 134, 130, 255) : th->text_dim;
            rm->tooltip = "Remove from Playlist\nClick or drag down to paint-remove multiple tracks";
            if (modal_open) rm->flags |= UI_DISABLED;
            UISignal rsig = ui_signal(app, rm);
            if (!modal_open && rsig.pressed) {
                st->active_list = 1;
                st->drag_mode = DRAG_PAINT_REMOVE;
                st->paint_rm_base = (i32)v->pl_offset + pl_win_base;
                st->paint_rm_start = r;
                st->paint_last_row = r;
            }

            DrawColor no_bg = draw_color(0, 0, 0, 0);
            DrawColor play_fg = row_hov ? draw_color(198, 252, 226, 255) : draw_color(164, 238, 206, 255);
            DrawColor miss_fg = draw_color(192, 126, 126, 255);
            DrawColor miss_tag_fg = draw_color(224, 134, 128, 255);

            char nk[32];
            cstr_fmt(nk, sizeof(nk), "pn_%d", r);
            UIWidget *nb = ui_button(app, nk, "%s%s",
                                     row->is_playing ? "\xe2\x96\xb8 " : "",
                                     row->name);
            ui_apply_role(nb, UI_ROLE_QUIET);
            nb->width = ui_px((f32)pl_name_w);
            nb->height = ui_px((f32)list_row_h);
            nb->pad_x = 6.0f;
            nb->bg_hot = no_bg;
            nb->bg_active = no_bg;
            nb->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            if (row->is_playing) nb->flags |= UI_BOLD;
            nb->color = marked_rm       ? draw_color(240, 152, 148, 255)
                      : row->missing    ? miss_fg
                      : row->is_playing ? play_fg
                                        : th->text;
            nb->color_hot = nb->color;
            if (row->missing) {
                char exp_p[MEDIA_PATH_MAX];
                mp_format_expected_path(v, row, exp_p, sizeof(exp_p));
                ui_tooltip(app, nb, "File not found\nExpected: %s", exp_p);
            }
            if (modal_open) nb->flags |= UI_DISABLED;
            UISignal nsig = ui_signal(app, nb);

            char pdk[32];
            cstr_fmt(pdk, sizeof(pdk), "pd_%d", r);
            UIWidget *pdg = ui_column(app, pdk);
            pdg->width = ui_px((f32)COL_DIV_W);
            pdg->height = ui_px((f32)list_row_h);
            ui_custom_draw(app, pdg, mp_draw_col_guide, &cdiv_pl_len_hot, sizeof(cdiv_pl_len_hot));

            char lbuf[24];
            if (row->missing) {
                s8_copy_z(s8_lit("missing"), lbuf, sizeof(lbuf));
            } else {
                mp_format_time((f64)mp_row_effective_dur(row), lbuf, sizeof(lbuf));
            }
            char lk[32];
            cstr_fmt(lk, sizeof(lk), "pl_%d", r);
            UIWidget *ll = ui_button(app, lk, "%s", lbuf);
            ui_apply_role(ll, UI_ROLE_QUIET);
            ll->width = ui_px((f32)pl_len_w);
            ll->height = ui_px((f32)list_row_h);
            ll->pad_x = 3.0f;
            ll->bg_hot = no_bg;
            ll->bg_active = no_bg;
            ll->flags |= UI_MONO | UI_ALIGN_CENTER | UI_ELLIPSIS;
            ll->color = marked_rm       ? draw_color(240, 144, 140, 255)
                      : row->missing    ? miss_tag_fg
                      : row->has_crop   ? draw_color(240, 206, 134, 255)
                      : row->is_playing ? play_fg
                                        : th->text_muted;
            ll->color_hot = ll->color;
            if (row->missing) {
                char exp_p[MEDIA_PATH_MAX];
                mp_format_expected_path(v, row, exp_p, sizeof(exp_p));
                ui_tooltip(app, ll, "File not found\nExpected: %s", exp_p);
            }
            if (modal_open) ll->flags |= UI_DISABLED;
            UISignal lsig = ui_signal(app, ll);

            b32 row_mid = !modal_open && (nsig.middle_clicked || lsig.middle_clicked || (row_hov && mdown));
            b32 row_pressed = !modal_open && (nsig.pressed || lsig.pressed ||
                                              (row_hov && ldown && st->drag_mode == DRAG_NONE));
            if (row_mid) {
                st->active_list = 1;
                if (m->playlist_remove_row) {
                    mp_record_media_undo(app, st);
                    m->playlist_remove_row(pidx);
                    undo_commit(app);
                }
            } else if (row_pressed) {
                st->active_list = 1;
                if (shift_held) {
                    st->drag_mode = DRAG_PAINT_REMOVE;
                    st->paint_rm_base = (i32)v->pl_offset + pl_win_base;
                    st->paint_rm_start = r;
                    st->paint_last_row = r;
                } else {
                    st->drag_mode = DRAG_PL_REORDER;
                    st->pl_drag_from = (i32)pidx;
                    st->paint_dirty = 0;
                    if (m->undo_begin_group) m->undo_begin_group();
                }
            }
            if (st->drag_mode == DRAG_PAINT_REMOVE && lheld &&
                (rsig.hovered || row_hov || nsig.hovered || lsig.hovered)) {
                st->paint_last_row = r;
            }
            if (st->drag_mode == DRAG_PL_REORDER && lheld && (row_hov || nsig.hovered || lsig.hovered) &&
                st->pl_drag_from >= 0 && st->pl_drag_from != (i32)pidx) {
                if (m->playlist_move_row) {
                    if (!st->paint_dirty) {
                        mp_record_media_undo(app, st);
                        st->paint_dirty = 1;
                    }
                    m->playlist_move_row((u32)st->pl_drag_from, pidx);
                    st->pl_drag_from = (i32)pidx;
                }
            }

            ui_end(app);
        }
    }
    ui_end(app); /* mp_pl_list */
    if (pl_has_sb) {
        ui_scrollbar_draw(app, "pl_sb", SCROLLBAR_W, pl_list_h, pl_thumb);
    }
    ui_end(app); /* mp_pl_body */
    ui_end(app); /* mp_pl_pane */
    ui_end(app); /* mp_split */

    /* ---- 1b. Quiet Tufte Missing-File / Error Notice Strip (0px when healthy) ---- */
    if (show_notice) {
        UIWidget *nbar = ui_row(app, "mp_notice_bar");
        mp_style_box(nbar, 0, notice_bar_h, 3.0f, mp_oklab(0.22f, 0.032f, 0.012f, 255));
        nbar->gap = 6;
        nbar->border = mp_oklab(0.42f, 0.065f, 0.024f, 255);
        ui_begin(app, nbar);

        char nmsg[320];
        if (v->error_text[0]) {
            s8_copy_z(s8_from_cstr(v->error_text), nmsg, sizeof(nmsg));
        } else {
            u32 miss_n = Max(v->missing_tracks, v->playlist_missing);
            cstr_fmt(nmsg, sizeof(nmsg), "%u song%s not found at expected path",
                     miss_n, miss_n == 1u ? "" : "s");
        }
        UIWidget *nlbl = ui_label(app, "mp_notice_lbl", "%s", nmsg);
        nlbl->width = ui_fill();
        nlbl->height = ui_px((f32)(notice_bar_h - 6));
        nlbl->pad_x = 6.0f;
        nlbl->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
        nlbl->color = draw_color(236, 168, 164, 255);

        i32 rescan_w = Max(64, (i32)(ui_measure_text_px(app, FONT_REGULAR, live_font_px, "Rescan", -1) + 16.0f));
        UIWidget *btn_rs = ui_button(app, "mp_miss_rescan", "Rescan");
        ui_apply_role(btn_rs, UI_ROLE_SECONDARY);
        btn_rs->width = ui_px((f32)rescan_w);
        btn_rs->height = ui_px((f32)(notice_bar_h - 6));
        btn_rs->tooltip = "Rescan music folder to re-check files on disk";
        if (modal_open) btn_rs->flags |= UI_DISABLED;
        if (!modal_open && ui_clicked(app, btn_rs) && m->rescan) {
            m->rescan();
            media_cmd_sent = 1;
        }

        if (v->missing_tracks > 0u || v->playlist_missing > 0u) {
            i32 prune_w = Max(112, (i32)(ui_measure_text_px(app, FONT_REGULAR, live_font_px, "Remove Missing", -1) + 16.0f));
            UIWidget *btn_pr = ui_button(app, "mp_miss_prune", "Remove Missing");
            ui_apply_role(btn_pr, UI_ROLE_DANGER);
            btn_pr->width = ui_px((f32)prune_w);
            btn_pr->height = ui_px((f32)(notice_bar_h - 6));
            btn_pr->tooltip = "Remove missing entries from Library and Playlist";
            if (modal_open) btn_pr->flags |= UI_DISABLED;
            if (!modal_open && ui_clicked(app, btn_pr) && m->prune_missing) {
                mp_record_media_undo(app, st);
                m->prune_missing();
                media_cmd_sent = 1;
                undo_commit(app);
            }
        }
        ui_end(app);
    }

    /* ---- 2. Tufte-Minimal Scrubber + Crop Strip (Wheel-Scrollable!) ---- */
    i32 scrub_y = main_y + main_h + notice_bar_h;
    UIWidget *scrub_bar = ui_row(app, "mp_scrub_bar");
    mp_style_box(scrub_bar, 0, scrub_bar_h, 3.0f, th->chrome_bg);
    scrub_bar->gap = 4;
    scrub_bar->border = th->border;
    ui_begin(app, scrub_bar);

    f32 cur_dur = v->duration_sec;
    f32 cur_cs = 0.0f, cur_ce = 0.0f, eff_end = 0.0f, cur_pos = 0.0f;
    b32 is_cropped = 0;
    mp_effective_playhead(st, v, &cur_cs, &cur_ce, &eff_end, &cur_pos, &is_cropped);

    /* Reserve right-side width for tabular time + subtle Clear Crop button */
    f32 time_tw = ui_measure_text_px(app, FONT_MONO, live_font_px, "00:00 / 00:00", -1) + 16.0f;
    i32 time_w = Max(112, (i32)time_tw);
    f32 crop_clr_tw = ui_measure_text_px(app, FONT_REGULAR, live_font_px, "Clear Crop", -1) + 16.0f;
    i32 crop_clr_w = Max(72, (i32)crop_clr_tw);
    i32 right_total = time_w + crop_clr_w + 4 * 2;
    i32 s_x = view_x + 3;
    i32 s_w = Max(80, win_w - 6 - right_total);
    i32 s_y = scrub_y + 3;
    i32 s_h = scrub_bar_h - 6;
    f32 bar_x = (f32)s_x + 10.0f;
    f32 bar_w = Max(16.0f, (f32)s_w - 20.0f);
    i32 hover_part = 0;

    if (!modal_open && !popup_block && v->has_track && cur_dur > 0.01f) {
        f32 x_cs = bar_x + (Clamp(0.0f, cur_cs, cur_dur) / cur_dur) * bar_w;
        f32 x_ce = bar_x + (Clamp(0.0f, eff_end, cur_dur) / cur_dur) * bar_w;
        b32 in_scrub = (mx >= (f32)s_x && mx < (f32)(s_x + s_w) && my >= (f32)s_y && my < (f32)(s_y + s_h));
        if (in_scrub) {
            /* Two non-overlapping vertical hit lanes aligned 1:1 with mp_draw_scrubber. */
            f32 pin_lane_y = (f32)s_y + Max(4.0f, (f32)(s_h - 24) * 0.5f) + 11.0f;
            if (my < pin_lane_y) {
                hover_part = 1;
            } else {
                f32 d_cs = (mx >= x_cs) ? (mx - x_cs) : (x_cs - mx);
                f32 d_ce = (mx >= x_ce) ? (mx - x_ce) : (x_ce - mx);
                if (d_cs <= 11.0f && d_cs <= d_ce) hover_part = 2;
                else if (d_ce <= 11.0f) hover_part = 3;
            }

            /* Mouse wheel adjustment on scrubber & trim handles (Shift for fine precision). */
            if (app->input.wheel_y != 0.0f && st->drag_mode == DRAG_NONE) {
                if (hover_part == 2 && m->set_crop) {
                    f32 delta = app->input.wheel_y * (shift_held ? 0.1f : 0.5f);
                    f32 max_s = Max(0.0f, eff_end - 0.25f);
                    f32 next_s = Clamp(0.0f, cur_cs + delta, max_s);
                    if (next_s != cur_cs) {
                        mp_record_media_undo(app, st);
                        m->set_crop(next_s, cur_ce, 1);
                        mp_opt_crop(st, v, next_s, cur_ce);
                        media_cmd_sent = 1;
                        undo_commit(app);
                    }
                } else if (hover_part == 3 && m->set_crop) {
                    f32 delta = app->input.wheel_y * (shift_held ? 0.1f : 0.5f);
                    f32 min_e = Min(cur_dur, cur_cs + 0.25f);
                    f32 next_e = Clamp(min_e, eff_end + delta, cur_dur);
                    f32 store_e = (next_e >= cur_dur - 0.1f) ? 0.0f : next_e;
                    if (store_e != cur_ce) {
                        mp_record_media_undo(app, st);
                        m->set_crop(cur_cs, store_e, 1);
                        mp_opt_crop(st, v, cur_cs, store_e);
                        media_cmd_sent = 1;
                        undo_commit(app);
                    }
                } else if (hover_part == 1 && m->seek) {
                    f32 delta = app->input.wheel_y * (shift_held ? 0.5f : 3.0f);
                    f32 next_p = Clamp(cur_cs, cur_pos + delta, eff_end);
                    mp_record_media_undo(app, st);
                    m->seek(next_p);
                    undo_commit(app);
                    mp_opt_pos(st, v, next_p);
                    media_cmd_sent = 1;
                }
            }

            if (ldown && st->drag_mode == DRAG_NONE && hover_part != 0) {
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
                    if (m->undo_begin_group) m->undo_begin_group();
                    if (m->seek) m->seek(st->scrub_preview_sec);
                    mp_opt_pos(st, v, st->scrub_preview_sec);
                    media_cmd_sent = 1;
                }
            }
        }
        if (lheld) {
            f32 t = Clamp(0.0f, (mx - bar_x) / bar_w, 1.0f) * cur_dur;
            if (st->drag_mode == DRAG_SCRUB) {
                st->scrub_preview_sec = Clamp(cur_cs, t, eff_end);
                if (m->seek) m->seek(st->scrub_preview_sec);
                mp_opt_pos(st, v, st->scrub_preview_sec);
                media_cmd_sent = 1;
            } else if (st->drag_mode == DRAG_CROP_START) {
                /* Visual-only preview while dragging (commits cleanly on release; zero seek stutter). */
                f32 max_s = Max(0.0f, (st->crop_preview_end > 0.05f ? st->crop_preview_end : cur_dur) - 0.25f);
                st->crop_preview_start = Clamp(0.0f, t, max_s);
            } else if (st->drag_mode == DRAG_CROP_END) {
                f32 min_e = Min(cur_dur, st->crop_preview_start + 0.25f);
                f32 next_e = Clamp(min_e, t, cur_dur);
                st->crop_preview_end = (next_e >= cur_dur - 0.15f) ? 0.0f : next_e;
            }
        }
    }

    /* Recompute live scrubber/crop coordinates immediately after scrubber input (zero 1-frame lag). */
    mp_effective_playhead(st, v, &cur_cs, &cur_ce, &eff_end, &cur_pos, &is_cropped);

    UIWidget *scrub_w = ui_column(app, "mp_scrubber");
    scrub_w->width = ui_fill();
    scrub_w->height = ui_px((f32)s_h);

    /* Always show tabular time readout (00:00 / 00:00 when idle). */
    char time_buf[48];
    if (v->has_track) {
        char pos_s[20], dur_s[20];
        mp_format_time((f64)Max(0.0f, cur_pos - cur_cs), pos_s, sizeof(pos_s));
        mp_format_time((f64)Max(0.0f, eff_end - cur_cs), dur_s, sizeof(dur_s));
        cstr_fmt(time_buf, sizeof(time_buf), "%s / %s", pos_s, dur_s);
    } else {
        s8_copy_z(s8_lit("00:00 / 00:00"), time_buf, sizeof(time_buf));
    }
    UIWidget *time_lbl = ui_label(app, "mp_time_lbl", "%s", time_buf);
    time_lbl->width = ui_px((f32)time_w);
    time_lbl->height = ui_px((f32)s_h);
    time_lbl->flags |= UI_MONO | UI_ALIGN_CENTER | UI_ELLIPSIS;
    time_lbl->color = v->has_track ? th->text_muted : th->text_dim;

    /* Subtle framed Clear Crop button centered vertically inside the scrubber strip. */
    i32 clr_h = Clamp(20, ctrl_h - 4, s_h);
    UIWidget *clr_wrap = ui_column(app, "mp_crop_clr_wrap");
    clr_wrap->width = ui_px((f32)crop_clr_w);
    clr_wrap->height = ui_px((f32)s_h);
    clr_wrap->pad_y = (f32)Max(0, (s_h - clr_h) / 2);
    ui_begin(app, clr_wrap);
    UIWidget *clr_crop = ui_button(app, "mp_crop_clr", "Clear Crop");
    ui_apply_role(clr_crop, UI_ROLE_PILL);
    clr_crop->background = th->panel_bg;
    clr_crop->border = is_cropped ? th->border : th->seam;
    clr_crop->color = is_cropped ? th->text_muted : th->text_dim;
    clr_crop->width = ui_px((f32)crop_clr_w);
    clr_crop->height = ui_px((f32)clr_h);
    clr_crop->flags |= UI_ELLIPSIS;
    if (!is_cropped || modal_open) clr_crop->flags |= UI_DISABLED;
    UISignal clr_sig = ui_signal(app, clr_crop);
    if (!modal_open && is_cropped && clr_sig.clicked && m->clear_crop) {
        mp_record_media_undo(app, st);
        m->clear_crop();
        mp_opt_crop(st, v, 0.0f, 0.0f);
        media_cmd_sent = 1;
        undo_commit(app);
    }
    ui_end(app); /* mp_crop_clr_wrap */
    ui_end(app); /* mp_scrub_bar */

    /* ---- 3. Compact Transport Bar + Framed Action Buttons + Wheel-Scrollable Volume ---- */
    i32 ico_btn_w = Max(28, ctrl_h + 2);
    UIWidget *trans = ui_row(app, "mp_trans");
    mp_style_box(trans, 0, trans_bar_h, 4.0f, th->chrome_active_bg);
    trans->gap = 5;
    ui_begin(app, trans);

    UIWidget *btn_start = ui_button(app, "mp_to_start", "");
    ui_apply_role(btn_start, UI_ROLE_SECONDARY);
    btn_start->icon = UI_ICON_SKIP_PREV;
    btn_start->width = ui_px((f32)ico_btn_w);
    btn_start->height = ui_px((f32)ctrl_h);
    btn_start->tooltip = "Previous / Restart  (Shift+P)";
    if (!v->has_track || modal_open) btn_start->flags |= UI_DISABLED;
    if (!modal_open && v->has_track && ui_clicked(app, btn_start)) {
        mp_dispatch_action(app, st, m, v, MP_ACT_PREV_TRACK, 0, &act_env);
    }

    UIWidget *btn_back5 = ui_button(app, "mp_back5", "-5s");
    ui_apply_role(btn_back5, UI_ROLE_SECONDARY);
    f32 back5_tw = ui_measure_text_px(app, FONT_REGULAR, live_font_px, "-5s", -1) + 14.0f;
    btn_back5->width = ui_px(Max(34.0f, back5_tw));
    btn_back5->height = ui_px((f32)ctrl_h);
    btn_back5->flags |= UI_ELLIPSIS;
    btn_back5->tooltip = "Seek Backward 5s  (Left · J for -10s)";
    if (!v->has_track || modal_open) btn_back5->flags |= UI_DISABLED;
    if (!modal_open && v->has_track && ui_clicked(app, btn_back5)) {
        mp_dispatch_action(app, st, m, v, MP_ACT_SEEK_REL, -5, &act_env);
    }

    /* Focal Play/Pause button: calm neutral framed chrome matching every other button, crisp icon, no tooltip. */
    UIWidget *btn_play = ui_button(app, "mp_play", "");
    ui_apply_role(btn_play, UI_ROLE_SECONDARY);
    btn_play->icon = v->playing ? UI_ICON_PAUSE : UI_ICON_PLAY;
    btn_play->width = ui_px((f32)Max(42, ctrl_h + 16));
    btn_play->height = ui_px((f32)ctrl_h);
    if (modal_open) btn_play->flags |= UI_DISABLED;
    if (!modal_open && ui_clicked(app, btn_play)) {
        mp_dispatch_action(app, st, m, v, MP_ACT_PLAY_PAUSE, 0, &act_env);
    }

    UIWidget *btn_fwd5 = ui_button(app, "mp_fwd5", "+5s");
    ui_apply_role(btn_fwd5, UI_ROLE_SECONDARY);
    f32 fwd5_tw = ui_measure_text_px(app, FONT_REGULAR, live_font_px, "+5s", -1) + 14.0f;
    btn_fwd5->width = ui_px(Max(34.0f, fwd5_tw));
    btn_fwd5->height = ui_px((f32)ctrl_h);
    btn_fwd5->flags |= UI_ELLIPSIS;
    btn_fwd5->tooltip = "Seek Forward 5s  (Right · L for +10s)";
    if (!v->has_track || modal_open) btn_fwd5->flags |= UI_DISABLED;
    if (!modal_open && v->has_track && ui_clicked(app, btn_fwd5)) {
        mp_dispatch_action(app, st, m, v, MP_ACT_SEEK_REL, +5, &act_env);
    }

    UIWidget *btn_end = ui_button(app, "mp_to_end", "");
    ui_apply_role(btn_end, UI_ROLE_SECONDARY);
    btn_end->icon = UI_ICON_SKIP_NEXT;
    btn_end->width = ui_px((f32)ico_btn_w);
    btn_end->height = ui_px((f32)ctrl_h);
    btn_end->tooltip = "Next Track  (Shift+N)";
    if (!v->has_track || modal_open) btn_end->flags |= UI_DISABLED;
    if (!modal_open && v->has_track && ui_clicked(app, btn_end)) {
        mp_dispatch_action(app, st, m, v, MP_ACT_NEXT_TRACK, 0, &act_env);
    }

    UIWidget *tsep1 = ui_column(app, "mp_tsep1");
    tsep1->width = ui_px(7);
    tsep1->height = ui_px((f32)ctrl_h);
    ui_custom_draw(app, tsep1, mp_draw_bar_sep, NULL, 0);

    DrawColor active_ico = mp_oklab(0.78f, -0.08f, -0.08f, 255);
    DrawColor active_bg  = mp_oklab(0.32f, -0.025f, -0.045f, 255);

    static const char *const LOOP_TIPS[3] = {
        "Repeat: Off  (R)",
        "Repeat: All  (R)",
        "Repeat: One  (R)"
    };
    UIWidget *btn_loop = ui_button(app, "mp_loop", "");
    ui_apply_role(btn_loop, UI_ROLE_SECONDARY);
    btn_loop->icon = (st->loop_mode == MEDIA_LOOP_ONE) ? UI_ICON_REPEAT_ONE : UI_ICON_REPEAT;
    btn_loop->width = ui_px((f32)ico_btn_w);
    btn_loop->height = ui_px((f32)ctrl_h);
    if (st->loop_mode) {
        btn_loop->background = active_bg;
        btn_loop->border = th->focus_border;
        btn_loop->color = active_ico;
        btn_loop->color_hot = active_ico;
    }
    btn_loop->tooltip = LOOP_TIPS[Clamp(0, st->loop_mode, 2)];
    if (modal_open) btn_loop->flags |= UI_DISABLED;
    if (!modal_open && ui_clicked(app, btn_loop)) mp_dispatch_action(app, st, m, v, MP_ACT_LOOP, 0, &act_env);

    UIWidget *btn_shuf = ui_button(app, "mp_shuffle", "");
    ui_apply_role(btn_shuf, UI_ROLE_SECONDARY);
    btn_shuf->icon = UI_ICON_SHUFFLE;
    btn_shuf->width = ui_px((f32)ico_btn_w);
    btn_shuf->height = ui_px((f32)ctrl_h);
    if (st->shuffle) {
        btn_shuf->background = active_bg;
        btn_shuf->border = th->focus_border;
        btn_shuf->color = active_ico;
        btn_shuf->color_hot = active_ico;
    }
    btn_shuf->tooltip = st->shuffle ? "Shuffle: On  (S)" : "Shuffle: Off  (S)";
    if (modal_open) btn_shuf->flags |= UI_DISABLED;
    if (!modal_open && ui_clicked(app, btn_shuf)) mp_dispatch_action(app, st, m, v, MP_ACT_SHUFFLE, 0, &act_env);

    UIWidget *spacer = ui_column(app, "mp_trans_sp");
    spacer->width = ui_fill();
    spacer->height = ui_px((f32)ctrl_h);

    /* Subtle Tufte update pill (zero pixels at rest; appears only when actionable or rolled back). */
    const UpdaterAPI *uapi = (app->host && app->host->updater) ? app->host->updater : NULL;
    const UpdaterView *uview = uapi ? uapi->view : NULL;
    if (uview && (uview->state == UPDATER_AVAILABLE || uview->state == UPDATER_DOWNLOADING ||
                  uview->state == UPDATER_READY_RESTART || uview->rolled_back)) {
        char ulbl[40];
        if (uview->state == UPDATER_READY_RESTART) {
            cstr_fmt(ulbl, sizeof(ulbl), "Restart v%s", uview->available_version);
        } else if (uview->state == UPDATER_DOWNLOADING) {
            i32 pct = uview->download_total > 0
                ? (i32)((uview->download_bytes * 100u) / uview->download_total)
                : 0;
            cstr_fmt(ulbl, sizeof(ulbl), "Updating %d%%", pct);
        } else if (uview->state == UPDATER_AVAILABLE) {
            cstr_fmt(ulbl, sizeof(ulbl), "v%s ready", uview->available_version);
        } else {
            cstr_fmt(ulbl, sizeof(ulbl), "Rolled back");
        }
        ui_push_font_px(app, 13.0f);
        UIWidget *upill = ui_button(app, "mp_upd_pill", "%s", ulbl);
        ui_apply_role(upill, uview->state == UPDATER_READY_RESTART ? UI_ROLE_PRIMARY : UI_ROLE_PILL);
        upill->height = ui_px((f32)ctrl_h);
        upill->color = uview->rolled_back
            ? draw_color(240, 185, 110, 255)
            : draw_color(134, 226, 162, 255);
        upill->tooltip = "Software Update\nClick to view release notes, download, or apply";
        if (modal_open) upill->flags |= UI_DISABLED;
        if (!modal_open && ui_clicked(app, upill)) {
            if (uview->state == UPDATER_READY_RESTART && uapi->apply_and_restart) {
                uapi->apply_and_restart();
            } else {
                mp_dispatch_action(app, st, m, v, MP_ACT_OPEN_UPDATER, 0, &act_env);
            }
        }
        ui_pop_font_px(app);
    }

    /* Live-preview Font Size dropdown: pins its own trigger + popup to 14px while previewing the app live. */
    i32 prev_font_preview = st->font_preview_idx;
    ui_push_font_px(app, 14.0f);
    UIWidget *font_dd = ui_dropdown(app, "mp_font_dd", &st->font_idx, &st->font_preview_idx,
                                    MP_FONT_LABELS, MP_FONT_COUNT);
    font_dd->width = ui_px(64);
    font_dd->height = ui_px((f32)ctrl_h);
    font_dd->tooltip = "Font Size\nHover to preview live, click to apply, Esc to revert";
    if (modal_open) font_dd->flags |= UI_DISABLED;
    ui_pop_font_px(app);
    b32 font_changed = (st->font_preview_idx != prev_font_preview || st->font_idx != st->last_font_idx);

    /* Folder & Command Palette framed buttons in transport bar dead space. */
    UIWidget *open_dir_btn = ui_button(app, "mp_open_folder", "");
    ui_apply_role(open_dir_btn, UI_ROLE_SECONDARY);
    open_dir_btn->icon = UI_ICON_FOLDER;
    open_dir_btn->width = ui_px((f32)ico_btn_w);
    open_dir_btn->height = ui_px((f32)ctrl_h);
    ui_tooltip(app, open_dir_btn, "Open Music Folder  (Ctrl+O)\nDrop a folder on Library to switch, or on Playlist to add\nCurrent: %s",
               v->music_dir[0] ? v->music_dir : "(none)");
    if (modal_open) open_dir_btn->flags |= UI_DISABLED;
    if (!modal_open && ui_clicked(app, open_dir_btn)) {
        mp_open_folder_modal(st, m, v);
    }

    UIWidget *cmd_btn = ui_button(app, "mp_cmd_btn", "");
    ui_apply_role(cmd_btn, UI_ROLE_SECONDARY);
    cmd_btn->icon = UI_ICON_COMMAND;
    cmd_btn->width = ui_px((f32)ico_btn_w);
    cmd_btn->height = ui_px((f32)ctrl_h);
    cmd_btn->tooltip = "Command Palette  (Ctrl+P)\nSwitch folders, control playback, or sort";
    if (modal_open) cmd_btn->flags |= UI_DISABLED;
    if (!modal_open && ui_clicked(app, cmd_btn)) {
        mp_open_palette_modal(st);
    }

    UIWidget *tsep2 = ui_column(app, "mp_tsep2");
    tsep2->width = ui_px(7);
    tsep2->height = ui_px((f32)ctrl_h);
    ui_custom_draw(app, tsep2, mp_draw_bar_sep, NULL, 0);

    UIWidget *btn_mute = ui_button(app, "mp_mute", "");
    ui_apply_role(btn_mute, st->muted ? UI_ROLE_DANGER : UI_ROLE_SECONDARY);
    btn_mute->icon = st->muted ? UI_ICON_VOLUME_MUTE : UI_ICON_VOLUME;
    btn_mute->width = ui_px((f32)ico_btn_w);
    btn_mute->height = ui_px((f32)ctrl_h);
    if (modal_open) btn_mute->flags |= UI_DISABLED;
    if (!modal_open && ui_clicked(app, btn_mute)) mp_dispatch_action(app, st, m, v, MP_ACT_MUTE, 0, &act_env);

    f32 prev_vol = st->volume;
    UIWidget *vol_sl = ui_slider(app, "mp_vol", &st->volume, 0.0f, 1.0f);
    vol_sl->width = ui_px(114);
    vol_sl->height = ui_px((f32)ctrl_h);
    vol_sl->flags |= UI_NO_TEXT;
    vol_sl->accent = st->muted ? th->border : mp_oklab(0.68f, -0.05f, -0.10f, 255);
    if (modal_open) vol_sl->flags |= UI_DISABLED;
    if (!modal_open && st->volume != prev_vol) {
        st->last_volume = st->volume;
        if (m->set_volume) m->set_volume(st->volume, st->muted);
    }

    ui_end(app); /* mp_trans */
    ui_end(app); /* mp_root */

    /* Finalize scrubber & waveform draw state AFTER all crop/transport buttons ran (zero stale frame!). */
    mp_effective_playhead(st, v, &cur_cs, &cur_ce, &eff_end, &cur_pos, &is_cropped);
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

    /* Contextual Tufte Audio Strength Graph Popover above scrubber when cropping or scrubbing. */
    b32 show_wave = (!modal_open && v->has_track && cur_dur > 0.01f &&
                     (st->drag_mode == DRAG_SCRUB ||
                      st->drag_mode == DRAG_CROP_START ||
                      st->drag_mode == DRAG_CROP_END ||
                      hover_part == 2 || hover_part == 3 ||
                      clr_sig.hovered));
    if (show_wave) {
        UIWidget *wpop = ui_column(app, "mp_wave_pop");
        wpop->flags |= UI_FLOATING | UI_POPUP | UI_PASS_THROUGH | UI_SHADOW;
        wpop->x = s_x;
        wpop->y = Max(view_y + 4, scrub_y - WAVE_POP_H - 2);
        wpop->width = ui_px((f32)s_w);
        wpop->height = ui_px((f32)WAVE_POP_H);
        WavePopoverData wdata;
        MemoryZero(&wdata, sizeof(wdata));
        wdata.duration = cur_dur;
        wdata.position = cur_pos;
        wdata.crop_start = cur_cs;
        wdata.crop_end = cur_ce;
        wdata.drag_mode = st->drag_mode;
        wdata.hover_part = hover_part;
        wdata.wave_ready = v->wave_ready;
        wdata.thresh_u8 = v->wave_thresh_u8;
        if (v->wave_ready) {
            MemoryCopy(wdata.peak, v->wave_peak, MEDIA_WAVE_BINS);
            MemoryCopy(wdata.rms,  v->wave_rms,  MEDIA_WAVE_BINS);
            MemoryCopy(wdata.freq, v->wave_freq, MEDIA_WAVE_BINS);
        }
        ui_custom_draw(app, wpop, mp_draw_wave_popover, &wdata, sizeof(wdata));
    }

    /* OS-standard contextual mouse cursor feedback (with platform fallback). */
    if (!modal_open) {
        if (st->drag_mode == DRAG_PANE_SPLIT || st->drag_mode == DRAG_COL_LEN ||
            st->drag_mode == DRAG_COL_DATE || st->drag_mode == DRAG_COL_PL_LEN ||
            st->drag_mode == DRAG_CROP_START || st->drag_mode == DRAG_CROP_END ||
            div_hot || cdiv_len_hot || cdiv_date_hot || cdiv_pl_len_hot ||
            hover_part == 2 || hover_part == 3) {
            ui_set_cursor(app, UI_CURSOR_RESIZE_EW);
        } else if (st->drag_mode == DRAG_SCRUB || st->drag_mode == DRAG_PL_REORDER ||
                   st->drag_mode == DRAG_LIB_SCROLL || st->drag_mode == DRAG_PL_SCROLL) {
            ui_set_cursor(app, UI_CURSOR_GRABBING);
        } else if (hover_part == 1 || lib_thumb.hot || pl_thumb.hot || any_song_row_hov) {
            ui_set_cursor(app, UI_CURSOR_HAND);
        }
    }

    /* Floating Modals (Folder Picker / Command Palette / Updater; click backdrop to dismiss) */
    if (st->modal == MODAL_FOLDER) {
        mp_draw_folder_modal(app, st, m, v, modal_open);
    } else if (st->modal == MODAL_PALETTE) {
        mp_draw_palette_modal(app, st, m, v, &act_env, modal_open);
    } else if (st->modal == MODAL_UPDATER) {
        mp_draw_updater_modal(app, st, modal_open);
    }

    /* Dynamic Window Title & OS Taskbar Media State (computed after actions/buttons for zero lag). */
    if (v->has_track && v->track_name[0]) {
        cstr_fmt(st->title_buf, sizeof(st->title_buf), "Music Player \xe2\x80\x94 %s%s",
                 v->paused ? "[Paused] " : "", v->track_name);
    } else {
        s8_copy_z(s8_lit("Music Player"), st->title_buf, sizeof(st->title_buf));
    }
    app->window.title = st->title_buf;
    app->window.media_flags = WINDOW_MEDIA_ENABLED
                            | (v->playing ? WINDOW_MEDIA_PLAYING : 0u)
                            | (v->has_track ? WINDOW_MEDIA_CAN_NAV : 0u);

    /* Keep 60+ FPS VSync during active interaction/animation; during untouched playback,
     * event_driven=1 lets media_needs_redraw() pace calm ~6 Hz scrubber ticks (0 Hz when minimized/paused). */
    app->window.event_driven = (!v->scan_busy &&
                                !(v->has_track && !v->wave_ready) &&
                                !font_changed && !media_cmd_sent && !scroll_anim &&
                                hover_part == 0 && !show_wave &&
                                st->drag_mode == DRAG_NONE);
}
