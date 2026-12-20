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
