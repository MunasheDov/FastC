/*
 * FastC Dogfooding Applet: Zero-Latency Music Player
 *
 * Design: Tufte-inspired high data-ink ratio, custom crisp vector icons,
 * arbitrary-size virtualized library & persistent playlist, non-destructive
 * song cropping, content-hash rename resilience, and unified Ctrl+Z/Y undo.
 */

#include "fastc.h"
#include "oklab.h"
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
};

enum {
    MODAL_NONE    = 0,
    MODAL_FOLDER  = 1,
    MODAL_PALETTE = 2,
};

enum {
    ROOT_PAD         = 5,
    SCRUB_BAR_H      = 38,
    TRANS_BAR_H      = 34,
    GUTTER_W         = 24,
    GUTTER_SPLIT_GAP = 10, /* Safe breathing room between transfer/remove gutters and split handle. */
    COL_DIV_W        = 6,  /* Dedicated interactive column-resize handle between header columns. */
    DIVIDER_W        = 8,
    WAVE_POP_H       = 76,
    MP_FONT_COUNT    = 9,
    MP_FONT_DEFAULT  = 3,  /* 14 px */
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

internal void mp_format_time_tenths(f64 sec, char *out, usize cap) {
    if (!out || cap == 0) return;
    if (sec < 0.0) sec = 0.0;
    u64 tenths = (u64)(sec * 10.0 + 0.5);
    u64 t = tenths % 10u;
    u64 total = tenths / 10u;
    u64 h = total / 3600u;
    u64 m = (total % 3600u) / 60u;
    u64 s = total % 60u;
    if (h > 0u) cstr_fmt(out, cap, "%llu:%02llu:%02llu.%llu", h, m, s, t);
    else cstr_fmt(out, cap, "%02llu:%02llu.%llu", m, s, t);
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
    f32 rail_r = 1.0f;
    /* Upper lane: crisp seek rail + rectangular playhead. Lower lane: offset white crop pins. */
    f32 bar_y = (f32)bounds.y + 4.0f;
    f32 pin_cy = (f32)bounds.y + 23.0f;
    DrawColor knob_edge = draw_color(20, 23, 29, 235);

    /* Base track rail */
    AppRect *rail = app_rect(app, bar_x, bar_y, bar_w, bar_h, th->sunken_bg);
    rail->radii[0] = rail->radii[1] = rail->radii[2] = rail->radii[3] = rail_r;

    if (!d->has_track || d->duration <= 0.01f) {
        AppRect *border = app_rect(app, bar_x, bar_y, bar_w, bar_h, th->border);
        border->border = 1.0f;
        border->radii[0] = border->radii[1] = border->radii[2] = border->radii[3] = rail_r;
        /* Always show the rectangular playhead knob (resting cleanly at rail start when idle). */
        f32 kw = 7.0f;
        f32 kh = 14.0f;
        f32 kr = 1.0f;
        f32 kx = bar_x - kw * 0.5f;
        f32 ky = bar_y + (bar_h - kh) * 0.5f;
        AppRect *thumb = app_rect(app, kx, ky, kw, kh, draw_color(142, 152, 168, 225));
        thumb->radii[0] = thumb->radii[1] = thumb->radii[2] = thumb->radii[3] = kr;
        AppRect *tbd = app_rect(app, kx, ky, kw, kh, knob_edge);
        tbd->border = 1.0f;
        tbd->radii[0] = tbd->radii[1] = tbd->radii[2] = tbd->radii[3] = kr;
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
        AppRect *act = app_rect(app, x_cs, bar_y, x_ce - x_cs, bar_h, draw_color(52, 60, 74, 255));
        act->radii[0] = act->radii[1] = act->radii[2] = act->radii[3] = rail_r;
    }

    /* Played progress fill inside active region */
    if (x_pos > x_cs + 0.5f) {
        DrawColor fill_col = mp_oklab(0.68f, -0.05f, -0.10f, 255);
        AppRect *prog = app_rect(app, x_cs, bar_y, x_pos - x_cs, bar_h, fill_col);
        prog->radii[0] = prog->radii[1] = prog->radii[2] = prog->radii[3] = rail_r;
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
    border->radii[0] = border->radii[1] = border->radii[2] = border->radii[3] = rail_r;

    /* Offset draggable Start & End crop pins cleanly below the scrubber rail.
     * Sharp white rectangles at rest, warm Tufte amber on hover/drag. */
    b32 hot_start = (d->drag_mode == DRAG_CROP_START || d->hover_part == 2);
    b32 hot_end   = (d->drag_mode == DRAG_CROP_END   || d->hover_part == 3);
    DrawColor pin_idle = draw_color(242, 245, 250, 240);
    DrawColor pin_hot  = mp_oklab(0.84f, -0.02f, 0.12f, 255);
    DrawColor cs_col = hot_start ? pin_hot : pin_idle;
    DrawColor ce_col = hot_end   ? pin_hot : pin_idle;
    f32 pin_r = 1.0f;

    /* Start crop pin (stem up to rail bottom + crisp rectangular knob offset below rail) */
    f32 sw = hot_start ? 9.0f : 7.0f;
    f32 sh = hot_start ? 11.0f : 10.0f;
    app_rect(app, x_cs - 0.75f, bar_y + bar_h, 1.5f, (pin_cy - sh * 0.5f) - (bar_y + bar_h), cs_col);
    AppRect *sk = app_rect(app, x_cs - sw * 0.5f, pin_cy - sh * 0.5f, sw, sh, cs_col);
    sk->radii[0] = sk->radii[1] = sk->radii[2] = sk->radii[3] = pin_r;
    AppRect *sb = app_rect(app, x_cs - sw * 0.5f, pin_cy - sh * 0.5f, sw, sh, knob_edge);
    sb->border = 1.0f;
    sb->radii[0] = sb->radii[1] = sb->radii[2] = sb->radii[3] = pin_r;

    /* End crop pin */
    f32 ew = hot_end ? 9.0f : 7.0f;
    f32 eh = hot_end ? 11.0f : 10.0f;
    app_rect(app, x_ce - 0.75f, bar_y + bar_h, 1.5f, (pin_cy - eh * 0.5f) - (bar_y + bar_h), ce_col);
    AppRect *ek = app_rect(app, x_ce - ew * 0.5f, pin_cy - eh * 0.5f, ew, eh, ce_col);
    ek->radii[0] = ek->radii[1] = ek->radii[2] = ek->radii[3] = pin_r;
    AppRect *eb = app_rect(app, x_ce - ew * 0.5f, pin_cy - eh * 0.5f, ew, eh, knob_edge);
    eb->border = 1.0f;
    eb->radii[0] = eb->radii[1] = eb->radii[2] = eb->radii[3] = pin_r;

    /* Crisp rectangular playhead knob matching volume slider & crop pins */
    b32 hot_scrub = (d->drag_mode == DRAG_SCRUB || d->hover_part == 1);
    f32 kw = hot_scrub ? 8.0f : 7.0f;
    f32 kh = hot_scrub ? 16.0f : 14.0f;
    f32 kr = 1.0f;
    f32 kx = x_pos - kw * 0.5f;
    f32 ky = bar_y + (bar_h - kh) * 0.5f;
    DrawColor thumb_col = hot_scrub
        ? draw_color(250, 252, 255, 255)
        : draw_color(222, 230, 240, 255);
    AppRect *thumb = app_rect(app, kx, ky, kw, kh, thumb_col);
    thumb->radii[0] = thumb->radii[1] = thumb->radii[2] = thumb->radii[3] = kr;
    AppRect *tbd = app_rect(app, kx, ky, kw, kh, knob_edge);
    tbd->border = 1.0f;
    tbd->radii[0] = tbd->radii[1] = tbd->radii[2] = tbd->radii[3] = kr;
}

/* ---- Blick-Style Frequency-Tinted Peak + RMS Audio Strength Graph Popover ---- */
typedef struct {
    f32 duration;
    f32 position;
    f32 crop_start;
    f32 crop_end;
    i32 drag_mode;
    i32 hover_part;
    i32 hover_btn; /* 0=none, 1=in_btn, 2=out_btn */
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
    f32 hdr_h = Max(20.0f, app->text.size + 6.0f);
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
        app_text(app, plot_x + 4.0f, plot_top + plot_h * 0.5f - 7.0f,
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

    const char *right_lbl = (d->hover_btn == 1) ? "Set Crop Start (I)"
                          : (d->hover_btn == 2) ? "Set Crop End (O)"
                          : "-42 dB";
    f32 info_w = ui_measure_text(app, 5, info, -1);
    f32 right_w = ui_measure_text(app, 0, right_lbl, -1);
    b32 show_right = (info_w + 16.0f + right_w <= plot_w);

    DrawRect info_clip = draw_rect((i32)plot_x, bounds.y,
                                   (i32)Max(8.0f, show_right ? (plot_w - right_w - 12.0f) : plot_w),
                                   (i32)hdr_h);
    app_text(app, plot_x, by + 3.0f, info_clip, th->text_muted, UI_MONO, "%s", info);

    if (show_right) {
        DrawRect r_clip = draw_rect((i32)(plot_x + plot_w - right_w - 2.0f), bounds.y,
                                    (i32)(right_w + 4.0f), (i32)hdr_h);
        app_text(app, plot_x + plot_w - right_w, by + 3.0f, r_clip, th->text_dim, 0, "%s", right_lbl);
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

internal void mp_paint_rm_mark(AppState *st, i32 r) {
    if (r < 0 || r >= 128) return;
    if (r < 64) st->paint_rm_lo |= (1ULL << (u32)r);
    else st->paint_rm_hi |= (1ULL << (u32)(r - 64));
}

internal b32 mp_paint_rm_has(const AppState *st, i32 r) {
    if (r < 0 || r >= 128) return 0;
    if (r < 64) return (st->paint_rm_lo & (1ULL << (u32)r)) != 0ULL;
    return (st->paint_rm_hi & (1ULL << (u32)(r - 64))) != 0ULL;
}

internal void mp_commit_paint_remove(App *app, AppState *st, const MediaAPI *m, const MediaView *v) {
    if ((st->paint_rm_lo == 0ULL && st->paint_rm_hi == 0ULL) || !m->playlist_remove_row) {
        st->paint_rm_lo = 0ULL;
        st->paint_rm_hi = 0ULL;
        return;
    }
    if (m->undo_begin_group) m->undo_begin_group();
    b32 any = 0;
    for (i32 r = 127; r >= 0; --r) {
        if (!mp_paint_rm_has(st, r)) continue;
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
    st->paint_rm_lo = 0ULL;
    st->paint_rm_hi = 0ULL;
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
    while (n > 1 && path[n - 1] == '/') path[--n] = '\0';
    const char *sl = cstr_find_last_char(path, '/');
    if (!sl) {
        s8_copy_z(s8_lit("/"), path, cap);
    } else if (sl == path) {
        path[1] = '\0';
    } else {
        usize d = (usize)(sl - path);
        path[d] = '\0';
    }
}

internal b32 mp_str_contains_ci(const char *hay, const char *needle) {
    if (!needle || !needle[0]) return 1;
    if (!hay) return 0;
    usize nl = (usize)cstr_len(needle);
    for (const char *p = hay; *p; ++p) {
        usize k = 0;
        while (k < nl && p[k] && ascii_lower((u8)p[k]) == ascii_lower((u8)needle[k])) k++;
        if (k == nl) return 1;
    }
    return 0;
}

typedef struct {
    i32 id;
    const char *label;
    const char *shortcut;
} MpPaletteCmd;

enum {
    PCMD_OPEN_FOLDER = 1,
    PCMD_RESCAN      = 2,
    PCMD_PLAY_PAUSE  = 3,
    PCMD_NEXT        = 4,
    PCMD_PREV        = 5,
    PCMD_SHUFFLE     = 6,
    PCMD_LOOP        = 7,
    PCMD_MUTE        = 8,
    PCMD_CROP_IN     = 9,
    PCMD_CROP_OUT    = 10,
    PCMD_CROP_CLEAR  = 11,
    PCMD_CROP_AUTO   = 12,
    PCMD_PL_CLEAR    = 13,
    PCMD_SORT_ADDED  = 14,
    PCMD_SORT_MOD    = 15,
    PCMD_SORT_NAME   = 16,
    PCMD_SORT_LEN    = 17,
};

internal void mp_exec_palette_cmd(App *app, AppState *st, const MediaAPI *m, const MediaView *v, i32 cmd_id) {
    st->modal = MODAL_NONE;
    if (cmd_id == PCMD_OPEN_FOLDER) {
        mp_open_folder_modal(st, m, v);
    } else if (cmd_id == PCMD_RESCAN) {
        if (m->rescan) m->rescan();
    } else if (cmd_id == PCMD_PLAY_PAUSE) {
        if (v->has_track) {
            if (m->set_paused) m->set_paused(v->playing ? 1 : 0);
        } else if (v->playlist_count > 0 && m->play_playlist_row) {
            m->play_playlist_row(0);
        } else if (v->filtered_tracks > 0 && m->play_library_row) {
            m->play_library_row(0);
        }
    } else if (cmd_id == PCMD_NEXT) {
        if (m->to_end) m->to_end();
    } else if (cmd_id == PCMD_PREV) {
        if (m->to_start) m->to_start();
    } else if (cmd_id == PCMD_SHUFFLE) {
        undo_push(app, &st->shuffle, sizeof(st->shuffle));
        st->shuffle = !st->shuffle;
        undo_commit(app);
        if (m->set_shuffle) m->set_shuffle(st->shuffle);
    } else if (cmd_id == PCMD_LOOP) {
        undo_push(app, &st->loop_mode, sizeof(st->loop_mode));
        st->loop_mode = (st->loop_mode + 1) % 3;
        undo_commit(app);
        if (m->set_loop) m->set_loop((u32)st->loop_mode);
    } else if (cmd_id == PCMD_MUTE) {
        undo_push(app, &st->muted, sizeof(st->muted));
        st->muted = !st->muted;
        undo_commit(app);
        if (m->set_volume) m->set_volume(st->volume, st->muted);
    } else if (cmd_id == PCMD_CROP_IN && v->has_track && m->set_crop) {
        mp_record_media_undo(app, st);
        m->set_crop(v->position_sec, v->crop_end_sec, 1);
        undo_commit(app);
    } else if (cmd_id == PCMD_CROP_OUT && v->has_track && m->set_crop) {
        mp_record_media_undo(app, st);
        m->set_crop(v->crop_start_sec, v->position_sec, 1);
        undo_commit(app);
    } else if (cmd_id == PCMD_CROP_CLEAR && v->has_track && m->clear_crop) {
        mp_record_media_undo(app, st);
        m->clear_crop();
        undo_commit(app);
    } else if (cmd_id == PCMD_CROP_AUTO && v->has_track && m->auto_crop) {
        mp_record_media_undo(app, st);
        m->auto_crop();
        undo_commit(app);
    } else if (cmd_id == PCMD_PL_CLEAR && v->playlist_count > 0 && m->playlist_clear) {
        mp_record_media_undo(app, st);
        m->playlist_clear();
        undo_commit(app);
    } else if (cmd_id == PCMD_SORT_ADDED) {
        undo_push(app, &st->date_mode, sizeof(st->date_mode));
        undo_push(app, &st->sort_col, sizeof(st->sort_col));
        undo_push(app, &st->sort_desc, sizeof(st->sort_desc));
        st->date_mode = 0;
        st->sort_col = MEDIA_SORT_CREATED;
        st->sort_desc = 1;
        undo_commit(app);
        if (m->set_sort) m->set_sort(MEDIA_SORT_CREATED, 1);
    } else if (cmd_id == PCMD_SORT_MOD) {
        undo_push(app, &st->date_mode, sizeof(st->date_mode));
        undo_push(app, &st->sort_col, sizeof(st->sort_col));
        undo_push(app, &st->sort_desc, sizeof(st->sort_desc));
        st->date_mode = 1;
        st->sort_col = MEDIA_SORT_MODIFIED;
        st->sort_desc = 1;
        undo_commit(app);
        if (m->set_sort) m->set_sort(MEDIA_SORT_MODIFIED, 1);
    } else if (cmd_id == PCMD_SORT_NAME) {
        undo_push(app, &st->sort_col, sizeof(st->sort_col));
        undo_push(app, &st->sort_desc, sizeof(st->sort_desc));
        st->sort_col = MEDIA_SORT_NAME;
        st->sort_desc = 0;
        undo_commit(app);
        if (m->set_sort) m->set_sort(MEDIA_SORT_NAME, 0);
    } else if (cmd_id == PCMD_SORT_LEN) {
        undo_push(app, &st->sort_col, sizeof(st->sort_col));
        undo_push(app, &st->sort_desc, sizeof(st->sort_desc));
        st->sort_col = MEDIA_SORT_LENGTH;
        st->sort_desc = 1;
        undo_commit(app);
        if (m->set_sort) m->set_sort(MEDIA_SORT_LENGTH, 1);
    }
}

internal void mp_draw_folder_modal(App *app, AppState *st, const MediaAPI *m, const MediaView *v) {
    const UITheme *th = ui_theme();
    if (key_went_down(&app->input, KEY_ESCAPE)) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        return;
    }

    i32 sw = Max(480, app->input.screen_w);
    i32 sh = Max(360, app->input.screen_h);
    i32 fw = Clamp(340, sw - 40, 560);
    i32 max_rows = Clamp(3, (sh - 210) / 26, 12);
    i32 vis_rows = Min(max_rows, Max(1, (i32)v->browse_count));
    i32 fh = Clamp(220, 140 + vis_rows * 26, sh - 40);

    UIWidget *shade = ui_column(app, "mp_m_shade");
    mp_style_box(shade, sw, sh, 0.0f, draw_color(0, 3, 9, 168));
    shade->flags |= UI_FLOATING | UI_POPUP;
    shade->x = 0;
    shade->y = 0;

    UIWidget *frame = ui_column(app, "mp_m_folder");
    mp_style_box(frame, fw, fh, 10.0f, th->panel_bg);
    frame->flags |= UI_FLOATING | UI_POPUP | UI_SHADOW;
    frame->x = (sw - fw) / 2;
    frame->y = (sh - fh) / 2;
    frame->radius = 5.0f;
    frame->border = th->popup_border;
    frame->gap = 6;
    ui_begin(app, frame);

    /* Title Row */
    UIWidget *trow = ui_row(app, "mp_mf_hdr");
    trow->width = ui_fill();
    trow->height = ui_px(26);
    trow->gap = 6;
    ui_begin(app, trow);

    UIWidget *tlbl = ui_label(app, "mp_mf_t", "Open Music Folder");
    tlbl->width = ui_fill();
    tlbl->height = ui_px(26);
    tlbl->flags |= UI_BOLD;
    tlbl->color = th->text;

    UIWidget *cancel_btn = ui_button(app, "mp_mf_cancel", "Cancel");
    ui_apply_role(cancel_btn, UI_ROLE_QUIET);
    cancel_btn->width = ui_px(64);
    cancel_btn->height = ui_px(24);
    cancel_btn->tooltip = "Close dialog  (Esc)";

    UIWidget *open_btn = ui_button(app, "mp_mf_open", "Open");
    ui_apply_role(open_btn, UI_ROLE_PRIMARY);
    open_btn->width = ui_px(64);
    open_btn->height = ui_px(24);
    open_btn->tooltip = "Use this directory as your music library  (Enter)";
    if (!v->browse_valid) open_btn->flags |= UI_DISABLED;
    ui_end(app);

    /* Path Input + Parent Button Row */
    UIWidget *prow = ui_row(app, "mp_mf_prow");
    prow->width = ui_fill();
    prow->height = ui_px(28);
    prow->gap = 6;
    ui_begin(app, prow);

    UIWidget *up_btn = ui_button(app, "mp_mf_up", "..");
    ui_apply_role(up_btn, UI_ROLE_SECONDARY);
    up_btn->width = ui_px(32);
    up_btn->height = ui_px(26);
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
    pbox->height = ui_px(26);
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
    meta->height = ui_px(18);
    meta->color = th->text_muted;

    /* Keyboard navigation inside folder list */
    i32 count = (i32)v->browse_count;
    if (count > 0) {
        if (key_went_down(&app->input, KEY_DOWN)) st->modal_choice = (st->modal_choice + 1) % count;
        if (key_went_down(&app->input, KEY_UP)) st->modal_choice = (st->modal_choice + count - 1) % count;
        st->modal_choice = Clamp(0, st->modal_choice, count - 1);
        if (st->modal_choice < st->modal_scroll) st->modal_scroll = st->modal_choice;
        if (st->modal_choice >= st->modal_scroll + max_rows) st->modal_scroll = st->modal_choice - max_rows + 1;
    } else {
        st->modal_choice = 0;
        st->modal_scroll = 0;
    }
    if (app->input.wheel_y != 0.0f && count > max_rows) {
        st->modal_scroll = Clamp(0, st->modal_scroll - (i32)(app->input.wheel_y * 2.0f), count - max_rows);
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
        none->height = ui_px(24);
        none->color = th->text_dim;
    } else {
        i32 end_i = Min(count, st->modal_scroll + max_rows);
        for (i32 i = st->modal_scroll; i < end_i; ++i) {
            char bk[32];
            cstr_fmt(bk, sizeof(bk), "mp_bdir_%d", i - st->modal_scroll);
            UIWidget *b = ui_button(app, bk, "%s", v->browse_entries[i]);
            ui_apply_role(b, UI_ROLE_QUIET);
            b->width = ui_fill();
            b->height = ui_px(24);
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
        if (cstr_eq(v->browse_dir, "/")) {
            cstr_fmt(next_path, sizeof(next_path), "/%s", v->browse_entries[descend_idx]);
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

internal void mp_draw_palette_modal(App *app, AppState *st, const MediaAPI *m, const MediaView *v) {
    static const MpPaletteCmd CMDS[] = {
        { PCMD_OPEN_FOLDER, "Open Music Folder...",     "Ctrl+O" },
        { PCMD_RESCAN,      "Rescan Music Folder",      ""       },
        { PCMD_PLAY_PAUSE,  "Play / Pause",             "Space"  },
        { PCMD_NEXT,        "Next Track / End",         "End"    },
        { PCMD_PREV,        "Previous / Restart Track", "Home"   },
        { PCMD_SHUFFLE,     "Toggle Shuffle",           "S"      },
        { PCMD_LOOP,        "Cycle Repeat Mode",        "L"      },
        { PCMD_MUTE,        "Mute / Unmute",            "M"      },
        { PCMD_CROP_IN,     "Set Crop Start (In)",      "I"      },
        { PCMD_CROP_OUT,    "Set Crop End (Out)",       "O"      },
        { PCMD_CROP_AUTO,   "Auto-Crop Deadspace",      ""       },
        { PCMD_CROP_CLEAR,  "Clear Song Crop",          ""       },
        { PCMD_PL_CLEAR,    "Clear Playlist",           ""       },
        { PCMD_SORT_ADDED,  "Sort by Recently Added",   ""       },
        { PCMD_SORT_MOD,    "Sort by Modified Date",    ""       },
        { PCMD_SORT_NAME,   "Sort by Name",             ""       },
        { PCMD_SORT_LEN,    "Sort by Length",           ""       },
    };
    const i32 total_cmds = (i32)(sizeof(CMDS) / sizeof(CMDS[0]));
    const UITheme *th = ui_theme();

    if (key_went_down(&app->input, KEY_ESCAPE)) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        return;
    }

    i32 matches[32];
    i32 mcount = 0;
    for (i32 i = 0; i < total_cmds; ++i) {
        if (mp_str_contains_ci(CMDS[i].label, st->palette_query) ||
            mp_str_contains_ci(CMDS[i].shortcut, st->palette_query)) {
            matches[mcount++] = i;
        }
    }

    if (mcount > 0) {
        if (key_went_down(&app->input, KEY_DOWN)) st->modal_choice = (st->modal_choice + 1) % mcount;
        if (key_went_down(&app->input, KEY_UP)) st->modal_choice = (st->modal_choice + mcount - 1) % mcount;
        st->modal_choice = Clamp(0, st->modal_choice, mcount - 1);
    } else {
        st->modal_choice = 0;
    }

    i32 sw = Max(480, app->input.screen_w);
    i32 sh = Max(360, app->input.screen_h);
    i32 fw = Clamp(320, sw - 40, 480);
    i32 vis = Min(10, Max(1, mcount));
    i32 fh = Clamp(110, 62 + vis * 26, sh - 40);

    UIWidget *shade = ui_column(app, "mp_p_shade");
    mp_style_box(shade, sw, sh, 0.0f, draw_color(0, 3, 9, 150));
    shade->flags |= UI_FLOATING | UI_POPUP;
    shade->x = 0;
    shade->y = 0;

    UIWidget *frame = ui_column(app, "mp_m_pal");
    mp_style_box(frame, fw, fh, 10.0f, th->panel_bg);
    frame->flags |= UI_FLOATING | UI_POPUP | UI_SHADOW;
    frame->x = (sw - fw) / 2;
    frame->y = Max(24, (sh - fh) / 3);
    frame->radius = 5.0f;
    frame->border = th->popup_border;
    frame->gap = 6;
    ui_begin(app, frame);

    UIWidget *qbox = ui_textbox(app, "mp_pal_query", st->palette_query, (i32)sizeof(st->palette_query));
    qbox->width = ui_fill();
    qbox->height = ui_px(28);
    qbox->background = th->sunken_bg;
    qbox->border = th->focus_border;
    if (st->modal_focus_req) {
        ui_focus(app, qbox);
        st->modal_focus_req = 0;
    }

    i32 run_cmd = 0;
    if (key_went_down(&app->input, KEY_ENTER) && mcount > 0) {
        run_cmd = CMDS[matches[st->modal_choice]].id;
    }

    UIWidget *list = ui_column(app, "mp_pal_list");
    list->width = ui_fill();
    list->height = ui_fill();
    list->gap = 0;
    ui_begin(app, list);
    if (mcount == 0) {
        UIWidget *none = ui_label(app, "mp_pal_none", "  No matching commands");
        none->width = ui_fill();
        none->height = ui_px(24);
        none->color = th->text_dim;
    } else {
        i32 start_i = Clamp(0, st->modal_choice - vis + 1, Max(0, mcount - vis));
        i32 end_i = Min(mcount, start_i + vis);
        for (i32 k = start_i; k < end_i; ++k) {
            const MpPaletteCmd *c = &CMDS[matches[k]];
            char rk[32];
            cstr_fmt(rk, sizeof(rk), "mp_pc_%d", k - start_i);
            UIWidget *row = ui_row(app, rk);
            row->width = ui_fill();
            row->height = ui_px(26);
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
            b->height = ui_px(26);
            b->pad_x = 8.0f;
            b->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            if (ui_clicked(app, b)) run_cmd = c->id;

            if (c->shortcut[0]) {
                char sk[32];
                cstr_fmt(sk, sizeof(sk), "mp_pcs_%d", k - start_i);
                UIWidget *sc = ui_label(app, sk, "%s", c->shortcut);
                sc->width = ui_px(56);
                sc->height = ui_px(26);
                sc->flags |= UI_MONO | UI_ALIGN_CENTER;
                sc->color = th->text_dim;
            }
            ui_end(app);
        }
    }
    ui_end(app);
    ui_end(app);

    if (run_cmd != 0) {
        ui_focus(app, NULL);
        mp_exec_palette_cmd(app, st, m, v, run_cmd);
    }
}

void setup(App *app, AppState *st) {
    app->window.title = "Music Player";
    app->window.size = (Vec2){ 1200.0f, 760.0f };
    app->text.size = 14.0f;

    st->initialized = 1;
    st->split_ratio = 0.62f;
    st->col_len_w = 68.0f;
    st->col_date_w = 100.0f;
    st->col_pl_len_w = 62.0f;
    st->sort_col = MEDIA_SORT_CREATED;
    st->sort_desc = 1;
    st->date_mode = 0;
    st->paint_last_row = -1;
    st->pl_drag_from = -1;
    st->volume = 0.85f;
    st->muted = 0;
    st->loop_mode = MEDIA_LOOP_OFF;
    st->shuffle = 0;
    st->modal = MODAL_NONE;
    st->font_idx = MP_FONT_DEFAULT;
    st->font_preview_idx = MP_FONT_DEFAULT;
    st->last_font_idx = MP_FONT_DEFAULT;
    s8_copy_z(s8_lit("Music Player"), st->title_buf, sizeof(st->title_buf));

    if (app->host && app->host->media && app->host->media->set_app_name) {
        app->host->media->set_app_name("musicplayer");
    }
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

    /* Clear optimistic scrubber overrides once Host publishes a newer MediaView revision. */
    if (st->opt_mask && v->revision != st->opt_view_rev) {
        st->opt_mask = 0;
    }
    b32 media_cmd_sent = 0;

    /* Unified Ctrl+Z / Ctrl+Y sync with Host dynamic playlist/crop snapshots. */
    if (st->media_undo_cursor != st->synced_undo_cursor) {
        st->synced_undo_cursor = st->media_undo_cursor;
        if (m->sync_undo_cursor) m->sync_undo_cursor(st->media_undo_cursor);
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
        if (v->font_px >= 10.0f && v->font_px <= 28.0f) {
            i32 fi = mp_font_idx_for_px(v->font_px);
            st->font_idx = fi;
            st->font_preview_idx = fi;
            st->last_font_idx = fi;
        }
        st->media_undo_cursor = v->undo_cursor;
        st->synced_undo_cursor = v->undo_cursor;
    } else if ((i32)v->sort_col != st->sort_col || (v->sort_desc ? 1 : 0) != st->sort_desc) {
        if (m->set_sort) m->set_sort((u32)st->sort_col, st->sort_desc);
    }

    /* Persist committed font size changes (including Ctrl+Z / Ctrl+Y undo) and apply live preview size. */
    if (st->font_idx != st->last_font_idx) {
        st->last_font_idx = st->font_idx;
        st->font_preview_idx = st->font_idx;
        if (m->set_font_px) m->set_font_px(MP_FONT_SIZES[Clamp(0, st->font_idx, MP_FONT_COUNT - 1)]);
    }
    f32 live_font_px = MP_FONT_SIZES[Clamp(0, st->font_preview_idx, MP_FONT_COUNT - 1)];
    app->text.size = live_font_px;
    i32 pane_title_h = Max(24, (i32)(live_font_px + 14.0f));
    i32 hdr_row_h    = Max(22, (i32)(live_font_px + 12.0f));
    i32 list_row_h   = Max(20, (i32)(live_font_px + 10.0f));
    i32 title_ctrl_h = pane_title_h - 6;

    /* Dynamic Window Title: app name + currently playing song. */
    if (v->has_track && v->track_name[0]) {
        cstr_fmt(st->title_buf, sizeof(st->title_buf), "Music Player \xe2\x80\x94 %s%s",
                 v->paused ? "[Paused] " : "", v->track_name);
    } else {
        s8_copy_z(s8_lit("Music Player"), st->title_buf, sizeof(st->title_buf));
    }
    app->window.title = st->title_buf;

    /* Ctrl shortcuts (work anytime; toggle Folder Picker & Command Palette). */
    b32 ctrl_held = (app->input.modifiers & MODIFIER_CTRL) != 0 || key_is_held(&app->input, KEY_CTRL);
    if (ctrl_held) {
        if (key_went_down(&app->input, 'o')) {
            if (st->modal == MODAL_FOLDER) st->modal = MODAL_NONE;
            else mp_open_folder_modal(st, m, v);
        } else if (key_went_down(&app->input, 'p')) {
            if (st->modal == MODAL_PALETTE) st->modal = MODAL_NONE;
            else mp_open_palette_modal(st);
        }
    }

    b32 modal_open = (st->modal != MODAL_NONE);
    b32 typing = ui_has_focus(app) || modal_open;
    if (!typing && !ctrl_held) {
        if (key_went_down(&app->input, KEY_SPACE)) {
            if (v->has_track) {
                if (m->set_paused) m->set_paused(v->playing ? 1 : 0);
            } else if (v->playlist_count > 0 && m->play_playlist_row) {
                m->play_playlist_row(0);
                mp_opt_pos(st, v, 0.0f);
                media_cmd_sent = 1;
            } else if (v->filtered_tracks > 0 && m->play_library_row) {
                m->play_library_row(0);
                mp_opt_pos(st, v, 0.0f);
                media_cmd_sent = 1;
            }
        } else if (key_went_down(&app->input, KEY_LEFT) && v->has_track && m->seek) {
            f32 base_p = (st->opt_mask & OPT_POS) ? st->opt_pos : v->position_sec;
            f32 next_p = Max(0.0f, base_p - 5.0f);
            m->seek(next_p);
            mp_opt_pos(st, v, next_p);
            media_cmd_sent = 1;
        } else if (key_went_down(&app->input, KEY_RIGHT) && v->has_track && m->seek) {
            f32 base_p = (st->opt_mask & OPT_POS) ? st->opt_pos : v->position_sec;
            f32 next_p = Min(v->duration_sec, base_p + 5.0f);
            m->seek(next_p);
            mp_opt_pos(st, v, next_p);
            media_cmd_sent = 1;
        } else if (key_went_down(&app->input, KEY_HOME) && m->to_start) {
            m->to_start();
            mp_opt_pos(st, v, v->crop_start_sec);
            media_cmd_sent = 1;
        } else if (key_went_down(&app->input, KEY_END) && m->to_end) {
            m->to_end();
            mp_opt_pos(st, v, 0.0f);
            media_cmd_sent = 1;
        } else if (key_went_down(&app->input, 'i') && v->has_track && m->set_crop) {
            f32 p = (st->opt_mask & OPT_POS) ? st->opt_pos : v->position_sec;
            f32 ce = (st->opt_mask & OPT_CROP) ? st->opt_crop_end : v->crop_end_sec;
            mp_record_media_undo(app, st);
            m->set_crop(p, ce, 1);
            mp_opt_crop(st, v, p, ce);
            media_cmd_sent = 1;
            undo_commit(app);
        } else if (key_went_down(&app->input, 'o') && v->has_track && m->set_crop) {
            f32 p = (st->opt_mask & OPT_POS) ? st->opt_pos : v->position_sec;
            f32 cs = (st->opt_mask & OPT_CROP) ? st->opt_crop_start : v->crop_start_sec;
            mp_record_media_undo(app, st);
            m->set_crop(cs, p, 1);
            mp_opt_crop(st, v, cs, p);
            media_cmd_sent = 1;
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
        }
    }

    i32 view_x = ROOT_PAD;
    i32 view_y = ROOT_PAD;
    i32 win_w = Max(460, app->input.screen_w - ROOT_PAD * 2);
    i32 win_h = Max(340, app->input.screen_h - ROOT_PAD * 2);
    f32 mx = app->input.mouse_x;
    f32 my = app->input.mouse_y;
    b32 ldown = !modal_open && mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT);
    b32 lheld = !modal_open && mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT);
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
                /* Clean single-click on a Playlist row plays immediately. */
                if (m->play_playlist_row) m->play_playlist_row((u32)st->pl_drag_from);
                mp_opt_pos(st, v, 0.0f);
                media_cmd_sent = 1;
                if (st->split_ratio > 0.48f) {
                    undo_push(app, &st->split_ratio, sizeof(st->split_ratio));
                    st->split_ratio = 0.44f;
                    undo_commit(app);
                }
            }
            st->paint_dirty = 0;
        } else if (st->drag_mode == DRAG_PAINT_REMOVE) {
            mp_commit_paint_remove(app, st, m, v);
        } else if (st->drag_mode == DRAG_SCRUB) {
            mp_opt_pos(st, v, st->scrub_preview_sec);
            media_cmd_sent = 1;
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

    /* ---- 1. Main Split Area: [Music Dir | → | gap | Split | gap | × | Persistent Playlist] ---- */
    i32 main_y = view_y;
    i32 main_h = Max(120, win_h - SCRUB_BAR_H - TRANS_BAR_H);
    i32 usable_w = Max(200, win_w - DIVIDER_W);

    if (st->drag_mode == DRAG_PANE_SPLIT && lheld) {
        st->split_ratio = Clamp(0.25f, (mx - (f32)view_x) / (f32)win_w, 0.80f);
    }

    i32 lib_w = Clamp(260, (i32)((f32)usable_w * st->split_ratio), Max(260, usable_w - 220));
    i32 pl_w = Max(200, usable_w - lib_w);
    i32 div_x = view_x + lib_w;
    i32 pl_x = view_x + lib_w + DIVIDER_W;

    b32 popup_block = ui_pointer_in_popup(app);
    i32 div_hot = (!modal_open && !popup_block && my >= (f32)main_y && my < (f32)(main_y + main_h) &&
                   mx >= (f32)(div_x - 3) && mx <= (f32)(div_x + DIVIDER_W + 3));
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

    /* Compact Music pane header with inline filter (eliminates dedicated top bar). */
    UIWidget *lib_banner = ui_row(app, "mp_lib_banner");
    mp_style_box(lib_banner, lib_w, pane_title_h, 3.0f,
                 src_is_lib ? mp_oklab(0.27f, -0.02f, -0.04f, 255) : th->chrome_bg);
    lib_banner->gap = 4;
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
    flt_box->tooltip = "Filter Tracks\nMatch UTF-8 / CJK / Cyrillic filenames";
    if (modal_open) flt_box->flags |= UI_DISABLED;
    if (!cstr_eq(st->filter_buf, st->last_filter_sent)) {
        s8_copy_z(s8_from_cstr(st->filter_buf), st->last_filter_sent, sizeof(st->last_filter_sent));
        if (m->set_filter) m->set_filter(st->filter_buf);
    }
    if (st->filter_buf[0]) {
        UIWidget *clr_f = ui_button(app, "mp_flt_clr", "");
        ui_apply_role(clr_f, UI_ROLE_QUIET);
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

    /* Column Layout: [Name | div | Length | div | Date | → Gutter | Safe Gap] */
    i32 min_len_w = Max(52, (i32)(live_font_px * 3.7f));
    i32 min_date_w = Max(76, (i32)(live_font_px * 5.4f));
    i32 cols_avail = Max(180, lib_w - GUTTER_W - GUTTER_SPLIT_GAP - COL_DIV_W * 2);
    i32 max_date_w = Min(220, Max(min_date_w, cols_avail - min_len_w - 64));
    i32 date_w = Clamp(min_date_w, (i32)st->col_date_w, max_date_w);
    i32 max_len_w  = Min(170, Max(min_len_w, cols_avail - date_w - 64));
    i32 len_w  = Clamp(min_len_w, (i32)st->col_len_w, max_len_w);
    i32 name_w = Max(56, cols_avail - len_w - date_w);
    i32 col_hdr_y = main_y + pane_title_h;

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
        undo_push(app, &st->date_mode, sizeof(st->date_mode));
        undo_push(app, &st->sort_col, sizeof(st->sort_col));
        st->date_mode = !st->date_mode;
        st->sort_col = st->date_mode ? MEDIA_SORT_MODIFIED : MEDIA_SORT_CREATED;
        undo_commit(app);
        if (m->set_sort) m->set_sort((u32)st->sort_col, st->sort_desc);
    } else if (!modal_open && date_sig.clicked && st->drag_mode == DRAG_NONE) {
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

    /* Virtualized Library Rows (O(visible rows)) */
    i32 lib_list_y = col_hdr_y + hdr_row_h;
    i32 lib_list_h = Max(list_row_h, main_h - pane_title_h - hdr_row_h);
    i32 lib_vis = Clamp(1, lib_list_h / list_row_h, MEDIA_WINDOW_ROWS);
    i32 lib_max_scroll = Max(0, (i32)v->filtered_tracks - lib_vis);
    b32 in_lib = (!modal_open && !popup_block && mx >= (f32)view_x && mx < (f32)(view_x + lib_w) &&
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
                         : "  No audio files found. Open a folder (Ctrl+O).");
        emp->width = ui_fill();
        emp->height = ui_px(28);
        emp->flags |= UI_ELLIPSIS;
        emp->color = th->text_muted;
    } else {
        i32 rows_to_draw = Min(lib_vis, (i32)v->lib_count);
        for (i32 r = 0; r < rows_to_draw; ++r) {
            const MediaRow *row = &v->lib_rows[r];
            u32 abs_idx = v->lib_offset + (u32)r;

            char rk[32];
            cstr_fmt(rk, sizeof(rk), "lr_%d", r);
            UIWidget *rw = ui_row(app, rk);
            DrawColor rbg = row->is_playing ? mp_oklab(0.32f, -0.03f, -0.04f, 255)
                          : (r & 1)         ? draw_color(31, 34, 40, 255)
                                            : th->panel_bg;
            mp_style_box(rw, lib_w, list_row_h, 0.0f, rbg);
            rw->gap = 0;
            if (row->is_playing) {
                ui_custom_draw(app, rw, mp_draw_playing_accent, NULL, 0);
            }
            ui_begin(app, rw);

            /* Main clickable row button: single-click plays immediately, Shift+Click/Drag adds to Playlist. */
            char nk[32];
            cstr_fmt(nk, sizeof(nk), "ln_%d", r);
            UIWidget *nb = ui_button(app, nk, "%s%s",
                                     row->is_playing ? "\xe2\x96\xb8 " : "",
                                     row->name);
            ui_apply_role(nb, UI_ROLE_QUIET);
            nb->width = ui_px((f32)name_w);
            nb->height = ui_px((f32)list_row_h);
            nb->pad_x = 8.0f;
            nb->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            if (row->is_playing) nb->flags |= UI_BOLD;
            nb->color = row->is_playing ? draw_color(164, 238, 206, 255) : th->text;
            if (modal_open) nb->flags |= UI_DISABLED;
            UISignal nsig = ui_signal(app, nb);

            if (!modal_open && nsig.pressed) {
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
                } else {
                    if (m->play_library_row) m->play_library_row(abs_idx);
                    mp_opt_pos(st, v, 0.0f);
                    media_cmd_sent = 1;
                    if (st->split_ratio < 0.62f) {
                        undo_push(app, &st->split_ratio, sizeof(st->split_ratio));
                        st->split_ratio = 0.66f;
                        undo_commit(app);
                    }
                }
            }

            /* Subtle vertical column guide between Name and Length */
            char d1k[32];
            cstr_fmt(d1k, sizeof(d1k), "ld1_%d", r);
            UIWidget *dg1 = ui_column(app, d1k);
            dg1->width = ui_px((f32)COL_DIV_W);
            dg1->height = ui_px((f32)list_row_h);
            ui_custom_draw(app, dg1, mp_draw_col_guide, &cdiv_len_hot, sizeof(cdiv_len_hot));

            /* Length column */
            char lbuf[24];
            mp_format_time((f64)mp_row_effective_dur(row), lbuf, sizeof(lbuf));
            char lk[32];
            cstr_fmt(lk, sizeof(lk), "ll_%d", r);
            UIWidget *ll = ui_label(app, lk, "%s", lbuf);
            ll->width = ui_px((f32)len_w);
            ll->height = ui_px((f32)list_row_h);
            ll->flags |= UI_MONO | UI_ALIGN_CENTER | UI_ELLIPSIS;
            ll->color = row->has_crop ? draw_color(240, 206, 134, 255) : th->text_muted;

            /* Subtle vertical column guide between Length and Date */
            char d2k[32];
            cstr_fmt(d2k, sizeof(d2k), "ld2_%d", r);
            UIWidget *dg2 = ui_column(app, d2k);
            dg2->width = ui_px((f32)COL_DIV_W);
            dg2->height = ui_px((f32)list_row_h);
            ui_custom_draw(app, dg2, mp_draw_col_guide, &cdiv_date_hot, sizeof(cdiv_date_hot));

            /* Date column (Created or Modified) */
            char dbuf[24];
            mp_format_date(st->date_mode ? row->modified_sec : row->created_sec, dbuf, sizeof(dbuf));
            char dk[32];
            cstr_fmt(dk, sizeof(dk), "ld_%d", r);
            UIWidget *dl = ui_label(app, dk, "%s", dbuf);
            dl->width = ui_px((f32)date_w);
            dl->height = ui_px((f32)list_row_h);
            dl->flags |= UI_MONO | UI_ALIGN_CENTER | UI_ELLIPSIS;
            dl->color = th->text_dim;

            /* Transfer gutter placed adjacent to the split, with safe breathing room before divider! */
            char gk[32];
            cstr_fmt(gk, sizeof(gk), "lg_%d", r);
            UIWidget *gut = ui_button(app, gk, "");
            ui_apply_role(gut, UI_ROLE_QUIET);
            gut->icon = row->in_playlist ? UI_ICON_CHECK : UI_ICON_ARROW_RIGHT;
            gut->width = ui_px((f32)GUTTER_W);
            gut->height = ui_px((f32)list_row_h);
            gut->color = row->in_playlist ? draw_color(134, 220, 184, 255) : th->text_dim;
            gut->tooltip = row->in_playlist
                ? "In Playlist"
                : "Add to Playlist\nClick or drag down to paint multiple tracks";
            if (modal_open) gut->flags |= UI_DISABLED;
            UISignal gsig = ui_signal(app, gut);
            if (!modal_open && gsig.pressed) {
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

            /* Continuous paint-drag over library rows or transfer gutter */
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

            /* Safe non-interactive gap between transfer gutter and split divider */
            char sk[32];
            cstr_fmt(sk, sizeof(sk), "ls_%d", r);
            UIWidget *safe_gap = ui_column(app, sk);
            safe_gap->width = ui_px((f32)GUTTER_SPLIT_GAP);
            safe_gap->height = ui_px((f32)list_row_h);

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
    UIWidget *pl_title = ui_label(app, "mp_pl_t", "Playlist (%u \xc2\xb7 %s)", v->playlist_count, pl_dur_s);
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
    ui_apply_role(pl_clr, UI_ROLE_QUIET);
    f32 clr_w = ui_measure_text_px(app, FONT_REGULAR, live_font_px, "Clear", -1) + 16.0f;
    pl_clr->width = ui_px(Max(46.0f, clr_w));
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

    /* Mirrored Playlist Column Header: [Safe Gap | × Remove Gutter | Track | div | Length] */
    i32 pl_avail = Max(116, pl_w - GUTTER_SPLIT_GAP - GUTTER_W - COL_DIV_W);
    i32 max_pl_len_w = Min(150, Max(min_len_w, pl_avail - 64));
    i32 pl_len_w = Clamp(min_len_w, (i32)st->col_pl_len_w, max_pl_len_w);
    i32 pl_name_w = Max(56, pl_avail - pl_len_w);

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
    ui_end(app);

    i32 pl_list_y = main_y + pane_title_h + hdr_row_h;
    i32 pl_list_h = Max(list_row_h, main_h - pane_title_h - hdr_row_h);
    i32 pl_vis = Clamp(1, pl_list_h / list_row_h, MEDIA_WINDOW_ROWS);
    i32 pl_max_scroll = Max(0, (i32)v->playlist_count - pl_vis);
    b32 in_pl = (!modal_open && !popup_block && mx >= (f32)pl_x && mx < (f32)(view_x + win_w) &&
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

    if (v->playlist_count > 0) {
        i32 rows_to_draw = Min(pl_vis, (i32)v->pl_count);
        for (i32 r = 0; r < rows_to_draw; ++r) {
            const MediaRow *row = &v->pl_rows[r];
            u32 pidx = v->pl_offset + (u32)r;
            b32 marked_rm = (st->drag_mode == DRAG_PAINT_REMOVE && mp_paint_rm_has(st, r));

            char rk[32];
            cstr_fmt(rk, sizeof(rk), "pr_%d", r);
            UIWidget *rw = ui_row(app, rk);
            DrawColor rbg = marked_rm       ? mp_oklab(0.28f, 0.07f, 0.02f, 255)
                          : row->is_playing ? mp_oklab(0.32f, -0.03f, -0.04f, 255)
                          : (r & 1)         ? draw_color(31, 34, 40, 255)
                                            : th->panel_bg;
            mp_style_box(rw, pl_w, list_row_h, 0.0f, rbg);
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
                st->drag_mode = DRAG_PAINT_REMOVE;
                st->paint_rm_base = (i32)v->pl_offset;
                st->paint_rm_lo = 0ULL;
                st->paint_rm_hi = 0ULL;
                st->paint_last_row = r;
                mp_paint_rm_mark(st, r);
            }

            char nk[32];
            cstr_fmt(nk, sizeof(nk), "pn_%d", r);
            UIWidget *nb = ui_button(app, nk, "%s%s",
                                     row->is_playing ? "\xe2\x96\xb8 " : "",
                                     row->name);
            ui_apply_role(nb, UI_ROLE_QUIET);
            nb->width = ui_px((f32)pl_name_w);
            nb->height = ui_px((f32)list_row_h);
            nb->pad_x = 6.0f;
            nb->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            if (row->is_playing) nb->flags |= UI_BOLD;
            nb->color = marked_rm ? draw_color(240, 152, 148, 255)
                      : row->is_playing ? draw_color(164, 238, 206, 255)
                      : th->text;
            if (modal_open) nb->flags |= UI_DISABLED;
            UISignal nsig = ui_signal(app, nb);
            if (!modal_open && nsig.middle_clicked) {
                if (m->playlist_remove_row) {
                    mp_record_media_undo(app, st);
                    m->playlist_remove_row(pidx);
                    undo_commit(app);
                }
            } else if (!modal_open && nsig.pressed) {
                if (shift_held) {
                    st->drag_mode = DRAG_PAINT_REMOVE;
                    st->paint_rm_base = (i32)v->pl_offset;
                    st->paint_rm_lo = 0ULL;
                    st->paint_rm_hi = 0ULL;
                    st->paint_last_row = r;
                    mp_paint_rm_mark(st, r);
                } else {
                    st->drag_mode = DRAG_PL_REORDER;
                    st->pl_drag_from = (i32)pidx;
                    st->paint_dirty = 0;
                    if (m->undo_begin_group) m->undo_begin_group();
                }
            }
            if (st->drag_mode == DRAG_PAINT_REMOVE && lheld && (rsig.hovered || nsig.hovered)) {
                if (st->paint_last_row != r) {
                    i32 step = (r > st->paint_last_row) ? 1 : -1;
                    i32 cur = st->paint_last_row;
                    i32 guard = 0;
                    while (cur != r && guard++ < 128) {
                        cur += step;
                        mp_paint_rm_mark(st, cur);
                    }
                    st->paint_last_row = r;
                }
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
                }
            }

            char pdk[32];
            cstr_fmt(pdk, sizeof(pdk), "pd_%d", r);
            UIWidget *pdg = ui_column(app, pdk);
            pdg->width = ui_px((f32)COL_DIV_W);
            pdg->height = ui_px((f32)list_row_h);
            ui_custom_draw(app, pdg, mp_draw_col_guide, &cdiv_pl_len_hot, sizeof(cdiv_pl_len_hot));

            char lbuf[24];
            mp_format_time((f64)mp_row_effective_dur(row), lbuf, sizeof(lbuf));
            char lk[32];
            cstr_fmt(lk, sizeof(lk), "pl_%d", r);
            UIWidget *ll = ui_label(app, lk, "%s", lbuf);
            ll->width = ui_px((f32)pl_len_w);
            ll->height = ui_px((f32)list_row_h);
            ll->flags |= UI_MONO | UI_ALIGN_CENTER | UI_ELLIPSIS;
            ll->color = marked_rm ? draw_color(240, 144, 140, 255)
                      : row->has_crop ? draw_color(240, 206, 134, 255)
                      : th->text_muted;

            ui_end(app);
        }
    }
    ui_end(app);
    ui_end(app);
    ui_end(app); /* mp_split */

    /* ---- 2. Tufte-Minimal Scrubber + Crop Strip (Wheel-Scrollable!) ---- */
    i32 scrub_y = main_y + main_h;
    UIWidget *scrub_bar = ui_row(app, "mp_scrub_bar");
    mp_style_box(scrub_bar, 0, SCRUB_BAR_H, 3.0f, th->chrome_bg);
    scrub_bar->gap = 4;
    scrub_bar->border = th->border;
    ui_begin(app, scrub_bar);

    f32 cur_dur = v->duration_sec;
    f32 cur_cs  = (st->drag_mode == DRAG_CROP_START || st->drag_mode == DRAG_CROP_END)
                ? st->crop_preview_start
                : ((st->opt_mask & OPT_CROP) ? st->opt_crop_start : v->crop_start_sec);
    f32 cur_ce  = (st->drag_mode == DRAG_CROP_START || st->drag_mode == DRAG_CROP_END)
                ? st->crop_preview_end
                : ((st->opt_mask & OPT_CROP) ? st->opt_crop_end : v->crop_end_sec);
    f32 cur_pos = (st->drag_mode == DRAG_SCRUB)
                ? st->scrub_preview_sec
                : ((st->opt_mask & OPT_POS) ? st->opt_pos : v->position_sec);
    f32 eff_end = (cur_ce > cur_cs + 0.05f && cur_ce < cur_dur - 0.02f) ? cur_ce : cur_dur;
    b32 is_cropped = v->has_track && (cur_cs > 0.01f || (cur_ce > 0.05f && cur_ce < cur_dur - 0.02f));

    /* Reserve right-side width for tabular time + compact crop controls */
    f32 time_tw = ui_measure_text_px(app, FONT_MONO, live_font_px, "00:00 / 00:00", -1) + 16.0f;
    i32 time_w = Max(112, (i32)time_tw);
    i32 crop_in_w = 24;
    i32 crop_out_w = 24;
    f32 crop_clr_tw = ui_measure_text_px(app, FONT_REGULAR, live_font_px, "Clear Crop", -1) + 16.0f;
    i32 crop_clr_w = Max(74, (i32)crop_clr_tw);
    i32 right_total = time_w + crop_in_w + crop_out_w + crop_clr_w + 4 * 4;
    i32 s_x = view_x + 3;
    i32 s_w = Max(80, win_w - 6 - right_total);
    i32 s_y = scrub_y + 3;
    i32 s_h = SCRUB_BAR_H - 6;
    f32 bar_x = (f32)s_x + 10.0f;
    f32 bar_w = Max(16.0f, (f32)s_w - 20.0f);
    i32 hover_part = 0;

    if (!modal_open && !popup_block && v->has_track && cur_dur > 0.01f) {
        f32 x_cs = bar_x + (Clamp(0.0f, cur_cs, cur_dur) / cur_dur) * bar_w;
        f32 x_ce = bar_x + (Clamp(0.0f, eff_end, cur_dur) / cur_dur) * bar_w;
        b32 in_scrub = (mx >= (f32)s_x && mx < (f32)(s_x + s_w) && my >= (f32)s_y && my < (f32)(s_y + s_h));
        if (in_scrub) {
            /* Two non-overlapping vertical hit lanes: upper seek rail vs lower offset crop pins. */
            f32 pin_lane_y = (f32)s_y + 15.0f;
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
                    m->seek(next_p);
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
    cur_cs  = (st->drag_mode == DRAG_CROP_START || st->drag_mode == DRAG_CROP_END)
            ? st->crop_preview_start
            : ((st->opt_mask & OPT_CROP) ? st->opt_crop_start : v->crop_start_sec);
    cur_ce  = (st->drag_mode == DRAG_CROP_START || st->drag_mode == DRAG_CROP_END)
            ? st->crop_preview_end
            : ((st->opt_mask & OPT_CROP) ? st->opt_crop_end : v->crop_end_sec);
    cur_pos = (st->drag_mode == DRAG_SCRUB)
            ? st->scrub_preview_sec
            : ((st->opt_mask & OPT_POS) ? st->opt_pos : v->position_sec);
    eff_end = (cur_ce > cur_cs + 0.05f && cur_ce < cur_dur - 0.02f) ? cur_ce : cur_dur;
    is_cropped = v->has_track && (cur_cs > 0.01f || (cur_ce > 0.05f && cur_ce < cur_dur - 0.02f));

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

    UIWidget *in_btn = ui_button(app, "mp_crop_in", "");
    ui_apply_role(in_btn, UI_ROLE_QUIET);
    in_btn->icon = UI_ICON_CROP_IN;
    in_btn->width = ui_px((f32)crop_in_w);
    in_btn->height = ui_px((f32)s_h);
    if (!v->has_track) in_btn->tooltip = "Set Crop Start  (I)";
    if (!v->has_track || modal_open) in_btn->flags |= UI_DISABLED;
    UISignal in_sig = ui_signal(app, in_btn);
    if (!modal_open && v->has_track && in_sig.clicked && m->set_crop) {
        mp_record_media_undo(app, st);
        m->set_crop(cur_pos, cur_ce, 1);
        mp_opt_crop(st, v, cur_pos, cur_ce);
        media_cmd_sent = 1;
        undo_commit(app);
    }

    UIWidget *out_btn = ui_button(app, "mp_crop_out", "");
    ui_apply_role(out_btn, UI_ROLE_QUIET);
    out_btn->icon = UI_ICON_CROP_OUT;
    out_btn->width = ui_px((f32)crop_out_w);
    out_btn->height = ui_px((f32)s_h);
    if (!v->has_track) out_btn->tooltip = "Set Crop End  (O)";
    if (!v->has_track || modal_open) out_btn->flags |= UI_DISABLED;
    UISignal out_sig = ui_signal(app, out_btn);
    if (!modal_open && v->has_track && out_sig.clicked && m->set_crop) {
        mp_record_media_undo(app, st);
        m->set_crop(cur_cs, cur_pos, 1);
        mp_opt_crop(st, v, cur_cs, cur_pos);
        media_cmd_sent = 1;
        undo_commit(app);
    }

    UIWidget *clr_crop = ui_button(app, "mp_crop_clr", "Clear Crop");
    ui_apply_role(clr_crop, is_cropped ? UI_ROLE_SECONDARY : UI_ROLE_QUIET);
    clr_crop->width = ui_px((f32)crop_clr_w);
    clr_crop->height = ui_px((f32)s_h);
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
    ui_end(app); /* mp_scrub_bar */

    /* ---- 3. Compact Transport Bar + Folder/Palette in Dead Space + Wheel-Scrollable Volume ---- */
    UIWidget *trans = ui_row(app, "mp_trans");
    mp_style_box(trans, 0, TRANS_BAR_H, 4.0f, th->chrome_active_bg);
    trans->gap = 5;
    ui_begin(app, trans);

    UIWidget *btn_start = ui_button(app, "mp_to_start", "");
    ui_apply_role(btn_start, UI_ROLE_QUIET);
    btn_start->icon = UI_ICON_SKIP_PREV;
    btn_start->width = ui_px(30);
    btn_start->height = ui_px(26);
    btn_start->tooltip = "Previous / Restart  (Home)";
    if (modal_open) btn_start->flags |= UI_DISABLED;
    if (!modal_open && ui_clicked(app, btn_start) && m->to_start) {
        m->to_start();
        mp_opt_pos(st, v, cur_cs);
        media_cmd_sent = 1;
    }

    UIWidget *btn_back5 = ui_button(app, "mp_back5", "-5s");
    ui_apply_role(btn_back5, UI_ROLE_QUIET);
    f32 back5_tw = ui_measure_text_px(app, FONT_REGULAR, live_font_px, "-5s", -1) + 14.0f;
    btn_back5->width = ui_px(Max(32.0f, back5_tw));
    btn_back5->height = ui_px(26);
    btn_back5->flags |= UI_ELLIPSIS;
    btn_back5->tooltip = "Seek Backward 5s  (Left)";
    if (!v->has_track || modal_open) btn_back5->flags |= UI_DISABLED;
    if (!modal_open && v->has_track && ui_clicked(app, btn_back5) && m->seek) {
        f32 next_p = Clamp(cur_cs, cur_pos - 5.0f, eff_end);
        m->seek(next_p);
        mp_opt_pos(st, v, next_p);
        media_cmd_sent = 1;
    }

    /* Focal Play/Pause button: calm neutral elevated chrome (no loud blue highlight), crisp icon, no tooltip. */
    UIWidget *btn_play = ui_button(app, "mp_play", "");
    ui_apply_role(btn_play, UI_ROLE_SECONDARY);
    btn_play->icon = v->playing ? UI_ICON_PAUSE : UI_ICON_PLAY;
    btn_play->width = ui_px(42);
    btn_play->height = ui_px(26);
    btn_play->radius = 2.0f;
    if (modal_open) btn_play->flags |= UI_DISABLED;
    if (!modal_open && ui_clicked(app, btn_play)) {
        if (v->has_track) {
            if (m->set_paused) m->set_paused(v->playing ? 1 : 0);
            media_cmd_sent = 1;
        } else if (v->playlist_count > 0 && m->play_playlist_row) {
            m->play_playlist_row(0);
            mp_opt_pos(st, v, 0.0f);
            media_cmd_sent = 1;
        } else if (v->filtered_tracks > 0 && m->play_library_row) {
            m->play_library_row(0);
            mp_opt_pos(st, v, 0.0f);
            media_cmd_sent = 1;
        }
    }

    UIWidget *btn_fwd5 = ui_button(app, "mp_fwd5", "+5s");
    ui_apply_role(btn_fwd5, UI_ROLE_QUIET);
    f32 fwd5_tw = ui_measure_text_px(app, FONT_REGULAR, live_font_px, "+5s", -1) + 14.0f;
    btn_fwd5->width = ui_px(Max(32.0f, fwd5_tw));
    btn_fwd5->height = ui_px(26);
    btn_fwd5->flags |= UI_ELLIPSIS;
    btn_fwd5->tooltip = "Seek Forward 5s  (Right)";
    if (!v->has_track || modal_open) btn_fwd5->flags |= UI_DISABLED;
    if (!modal_open && v->has_track && ui_clicked(app, btn_fwd5) && m->seek) {
        f32 next_p = Clamp(cur_cs, cur_pos + 5.0f, eff_end);
        m->seek(next_p);
        mp_opt_pos(st, v, next_p);
        media_cmd_sent = 1;
    }

    UIWidget *btn_end = ui_button(app, "mp_to_end", "");
    ui_apply_role(btn_end, UI_ROLE_QUIET);
    btn_end->icon = UI_ICON_SKIP_NEXT;
    btn_end->width = ui_px(30);
    btn_end->height = ui_px(26);
    btn_end->tooltip = "Next Track  (End)";
    if (modal_open) btn_end->flags |= UI_DISABLED;
    if (!modal_open && ui_clicked(app, btn_end) && m->to_end) {
        m->to_end();
        mp_opt_pos(st, v, 0.0f);
        media_cmd_sent = 1;
    }

    UIWidget *tsep1 = ui_column(app, "mp_tsep1");
    tsep1->width = ui_px(7);
    tsep1->height = ui_px(26);
    ui_custom_draw(app, tsep1, mp_draw_bar_sep, NULL, 0);

    DrawColor active_ico = mp_oklab(0.78f, -0.08f, -0.08f, 255);

    static const char *const LOOP_TIPS[3] = {
        "Repeat: Off  (L)",
        "Repeat: All  (L)",
        "Repeat: One  (L)"
    };
    UIWidget *btn_loop = ui_button(app, "mp_loop", "");
    ui_apply_role(btn_loop, st->loop_mode ? UI_ROLE_SECONDARY : UI_ROLE_QUIET);
    btn_loop->icon = (st->loop_mode == MEDIA_LOOP_ONE) ? UI_ICON_REPEAT_ONE : UI_ICON_REPEAT;
    btn_loop->width = ui_px(30);
    btn_loop->height = ui_px(26);
    if (st->loop_mode) btn_loop->color = active_ico;
    btn_loop->tooltip = LOOP_TIPS[Clamp(0, st->loop_mode, 2)];
    if (modal_open) btn_loop->flags |= UI_DISABLED;
    if (!modal_open && ui_clicked(app, btn_loop)) {
        undo_push(app, &st->loop_mode, sizeof(st->loop_mode));
        st->loop_mode = (st->loop_mode + 1) % 3;
        undo_commit(app);
        if (m->set_loop) m->set_loop((u32)st->loop_mode);
    }

    UIWidget *btn_shuf = ui_button(app, "mp_shuffle", "");
    ui_apply_role(btn_shuf, st->shuffle ? UI_ROLE_SECONDARY : UI_ROLE_QUIET);
    btn_shuf->icon = UI_ICON_SHUFFLE;
    btn_shuf->width = ui_px(30);
    btn_shuf->height = ui_px(26);
    if (st->shuffle) btn_shuf->color = active_ico;
    btn_shuf->tooltip = st->shuffle ? "Shuffle: On  (S)" : "Shuffle: Off  (S)";
    if (modal_open) btn_shuf->flags |= UI_DISABLED;
    if (!modal_open && ui_clicked(app, btn_shuf)) {
        undo_push(app, &st->shuffle, sizeof(st->shuffle));
        st->shuffle = !st->shuffle;
        undo_commit(app);
        if (m->set_shuffle) m->set_shuffle(st->shuffle);
    }

    UIWidget *spacer = ui_column(app, "mp_trans_sp");
    spacer->width = ui_fill();
    spacer->height = ui_px(26);

    /* Live-preview Font Size dropdown: pins its own trigger + popup to 14px while previewing the app live. */
    i32 prev_font_preview = st->font_preview_idx;
    ui_push_font_px(app, 14.0f);
    UIWidget *font_dd = ui_dropdown(app, "mp_font_dd", &st->font_idx, &st->font_preview_idx,
                                    MP_FONT_LABELS, MP_FONT_COUNT);
    font_dd->width = ui_px(64);
    font_dd->height = ui_px(26);
    font_dd->tooltip = "Font Size\nHover to preview live, click to apply, Esc to revert";
    if (modal_open) font_dd->flags |= UI_DISABLED;
    ui_pop_font_px(app);
    b32 font_changed = (st->font_preview_idx != prev_font_preview || st->font_idx != st->last_font_idx);

    /* Folder & Command Palette live cleanly in the transport bar dead space (no top bar needed). */
    UIWidget *open_dir_btn = ui_button(app, "mp_open_folder", "");
    ui_apply_role(open_dir_btn, UI_ROLE_QUIET);
    open_dir_btn->icon = UI_ICON_FOLDER;
    open_dir_btn->width = ui_px(28);
    open_dir_btn->height = ui_px(26);
    ui_tooltip(app, open_dir_btn, "Open Music Folder  (Ctrl+O)\nCurrent: %s",
               v->music_dir[0] ? v->music_dir : "(none)");
    if (modal_open) open_dir_btn->flags |= UI_DISABLED;
    if (!modal_open && ui_clicked(app, open_dir_btn)) {
        mp_open_folder_modal(st, m, v);
    }

    UIWidget *cmd_btn = ui_button(app, "mp_cmd_btn", "");
    ui_apply_role(cmd_btn, UI_ROLE_QUIET);
    cmd_btn->icon = UI_ICON_COMMAND;
    cmd_btn->width = ui_px(28);
    cmd_btn->height = ui_px(26);
    cmd_btn->tooltip = "Command Palette  (Ctrl+P)\nSwitch folders, control playback, or sort";
    if (modal_open) cmd_btn->flags |= UI_DISABLED;
    if (!modal_open && ui_clicked(app, cmd_btn)) {
        mp_open_palette_modal(st);
    }

    UIWidget *tsep2 = ui_column(app, "mp_tsep2");
    tsep2->width = ui_px(7);
    tsep2->height = ui_px(26);
    ui_custom_draw(app, tsep2, mp_draw_bar_sep, NULL, 0);

    UIWidget *btn_mute = ui_button(app, "mp_mute", "");
    ui_apply_role(btn_mute, st->muted ? UI_ROLE_DANGER : UI_ROLE_QUIET);
    btn_mute->icon = st->muted ? UI_ICON_VOLUME_MUTE : UI_ICON_VOLUME;
    btn_mute->width = ui_px(28);
    btn_mute->height = ui_px(26);
    if (modal_open) btn_mute->flags |= UI_DISABLED;
    if (!modal_open && ui_clicked(app, btn_mute)) {
        undo_push(app, &st->muted, sizeof(st->muted));
        st->muted = !st->muted;
        undo_commit(app);
        if (m->set_volume) m->set_volume(st->volume, st->muted);
    }

    f32 prev_vol = st->volume;
    UIWidget *vol_sl = ui_slider(app, "mp_vol", &st->volume, 0.0f, 1.0f);
    vol_sl->width = ui_px(114);
    vol_sl->height = ui_px(26);
    vol_sl->radius = 1.0f;
    vol_sl->flags |= UI_NO_TEXT;
    vol_sl->accent = st->muted ? th->border : mp_oklab(0.68f, -0.05f, -0.10f, 255);
    if (modal_open) vol_sl->flags |= UI_DISABLED;
    if (!modal_open && st->volume != prev_vol && m->set_volume) {
        m->set_volume(st->volume, st->muted);
    }

    ui_end(app); /* mp_trans */
    ui_end(app); /* mp_root */

    /* Finalize scrubber & waveform draw state AFTER all crop/transport buttons ran (zero stale frame!). */
    cur_cs  = (st->drag_mode == DRAG_CROP_START || st->drag_mode == DRAG_CROP_END)
            ? st->crop_preview_start
            : ((st->opt_mask & OPT_CROP) ? st->opt_crop_start : v->crop_start_sec);
    cur_ce  = (st->drag_mode == DRAG_CROP_START || st->drag_mode == DRAG_CROP_END)
            ? st->crop_preview_end
            : ((st->opt_mask & OPT_CROP) ? st->opt_crop_end : v->crop_end_sec);
    cur_pos = (st->drag_mode == DRAG_SCRUB)
            ? st->scrub_preview_sec
            : ((st->opt_mask & OPT_POS) ? st->opt_pos : v->position_sec);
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
                      in_sig.hovered || out_sig.hovered || clr_sig.hovered));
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
        wdata.hover_btn = in_sig.hovered ? 1 : (out_sig.hovered ? 2 : 0);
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
        } else if (st->drag_mode == DRAG_SCRUB || st->drag_mode == DRAG_PL_REORDER) {
            ui_set_cursor(app, UI_CURSOR_GRABBING);
        } else if (hover_part == 1) {
            ui_set_cursor(app, UI_CURSOR_HAND);
        }
    }

    /* Floating Modals (Folder Picker / Command Palette) */
    if (st->modal == MODAL_FOLDER) {
        mp_draw_folder_modal(app, st, m, v);
    } else if (st->modal == MODAL_PALETTE) {
        mp_draw_palette_modal(app, st, m, v);
    }

    /* Target VSync continuously while playing, scanning, analyzing, dragging, or applying live UI/media updates. */
    app->window.event_driven = (!v->playing && !v->scan_busy &&
                                !(v->has_track && !v->wave_ready) &&
                                !font_changed && !media_cmd_sent &&
                                st->drag_mode == DRAG_NONE);
}
