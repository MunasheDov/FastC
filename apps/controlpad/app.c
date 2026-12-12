/*
 * ControlPad - GUI playground plugin (100% libc-free, live-reloadable).
 * Layout: header / sidebar (accent+stats) / main (sliders+note+buttons) /
 * footer. Built with rect_cut carving + the microui widget pack so the
 * user (and agents) can reshape it live while the host window stays open.
 *
 * Audio test: "Play tone" pushes audio_tone through the platform audio
 * path; listen + verify with the audio_stats MCP tool.
 */

#include "plugin_api.h"
#include "app_state.h"

global const HostAPI *g_host = NULL;
global F32 g_font_px = 18.0f;

internal int pad_text_w(mu_Font font, const char *str, int len) {
    if (!g_host || !str) return 0;
    if (len < 0) len = (int)cstring8_length(str);
    return (int)f32_ceil(g_host->measure_text((S32)(usize)font, g_font_px, str, len));
}
internal int pad_text_h(mu_Font font) {
    F32 scale = 1.0f;
    switch ((S32)(usize)font) {
        case 2: scale = 0.80f; break;
        case 3: scale = 1.35f; break;
        case 4: scale = 1.75f; break;
        default: break;
    }
    return (int)f32_ceil(g_font_px * scale);
}

U32 app_api_version(void) { return PLATFORM_PLUGIN_API_VERSION; }
U64 app_state_size(void)  { return (U64)sizeof(AppState); }

static void pad_defaults(AppState *st) {
    if (st->font_px <= 0.0f) st->font_px = 18.0f;
    if (st->vol_master <= 0.0f) st->vol_master = 0.6f;
    if (st->tone_freq < 40.0f) st->tone_freq = 440.0f;
    if (st->tone_ms < 50.0f) st->tone_ms = 250.0f;
    if (st->accent_idx < 0 || st->accent_idx > 4) st->accent_idx = 0;
}

void app_init(void *raw, mu_Context *ctx, const HostAPI *host) {
    AppState *st = (AppState *)raw;
    g_host = host;
    MemoryZeroStruct(st);
    st->font_px = 18.0f;
    st->toggles = 3; /* sound + grid on */
    st->note_len = 0;
    pad_defaults(st);
    /* Default riff: C major pentatonic-ish 16-step loop so Play sings
       immediately. Notes are MIDI numbers (60=C4). */
    {
        static const int32 k_on[16]   = {1,0,1,0, 1,0,1,0, 1,0,1,0, 1,0,1,1};
        static const int32 k_note[16] = {60,60,64,60, 67,64,60,60, 62,60,64,60, 69,67,64,72};
        for (int i = 0; i < 16; i++) { st->seq_on[i] = k_on[i]; st->seq_note[i] = k_note[i]; }
    }
    st->seq_bpm = 120.0f;
    st->seq_selected = 0;
    st->redraw_frames = 3;
    mu_init(ctx);
    ctx->text_width = pad_text_w;
    ctx->text_height = pad_text_h;
}

void app_reloaded(void *raw, mu_Context *ctx, const HostAPI *host) {
    AppState *st = (AppState *)raw;
    g_host = host;
    mu_init(ctx);
    ctx->text_width = pad_text_w;
    ctx->text_height = pad_text_h;
    pad_defaults(st);
    if (st->seq_bpm < 40.0f) st->seq_bpm = 120.0f;
    st->redraw_frames = 2;
}

/* Accent palette (index = accent_idx). Plugin-local RGB (no plugin_api RGB). */
typedef struct { U8 r, g, b; } RGB2;
global const RGB2 ACCENTS[5] = {
    {  70, 130, 245 }, /* blue   */
    {  46, 205, 140 }, /* teal   */
    { 240, 170,  60 }, /* amber  */
    { 230,  80, 120 }, /* rose   */
    { 170, 110, 240 }  /* violet */
};

internal void draw_centered(mu_Context *ctx, mu_Font font, const char *s, mu_Rect r, mu_Color c) {
    S32 tw = (S32)pad_text_w(font, s, -1);
    S32 th = (S32)pad_text_h(font);
    mu_draw_text(ctx, font, s, -1, mu_vec2(r.x + (r.w - tw) / 2, r.y + (r.h - th) / 2), c);
}

internal void panel(mu_Context *ctx, mu_Rect r, const char *title) {
    mu_draw_rect(ctx, r, mu_color(24, 28, 38, 255));
    mu_draw_box(ctx, r, mu_color(58, 66, 86, 255));
    mu_Rect hdr = mu_rect_cut_top(&r, 28);
    mu_draw_rect(ctx, hdr, mu_color(33, 39, 54, 255));
    draw_centered(ctx, FONT_SMALL_TAG, title, hdr, mu_color(175, 190, 220, 255));
    mu_draw_rect(ctx, mu_rect(r.x + 10, r.y, r.w - 20, 1), mu_color(48, 57, 78, 255));
}

FrameOutput app_step(void *raw, Arena *arena, mu_Context *ctx, FrameInput in, InputPrev prev) {
    (void)prev;
    AppState *st = (AppState *)raw;
    FrameOutput out;
    MemoryZeroStruct(&out);
    arena_clear(arena);
    st->frames++;

    if (in.font_inc)   st->font_px = Clamp(12.0f, st->font_px + 2.0f, 26.0f);
    if (in.font_dec)   st->font_px = Clamp(12.0f, st->font_px - 2.0f, 26.0f);
    if (in.font_reset) st->font_px = 18.0f;
    g_font_px = st->font_px;
    ctx->style->size.y = (int)g_font_px + 8;

    /* Demo progress: slow sine-ish sweep 0..1 over ~8s. */
    st->progress += in.dt * 0.125f;
    if (st->progress > 1.0f) st->progress -= 1.0f;

    /* Sequencer transport: advance playhead at BPM/4 steps per second. */
    if (st->seq_playing) {
        float step_dur = 60.0f / (st->seq_bpm > 1.0f ? st->seq_bpm : 120.0f) / 4.0f;
        st->seq_timer += in.dt;
        while (st->seq_timer >= step_dur) {
            st->seq_timer -= step_dur;
            st->seq_step = (st->seq_step + 1) & 15;
            if (st->seq_on[st->seq_step] && (st->toggles & 1) && g_host && g_host->audio_tone) {
                /* MIDI -> Hz (equal temperament, A4=69=440Hz). */
                float semis = (float)(st->seq_note[st->seq_step] - 69);
                float hz = 440.0f * g_host->math_powf(2.0f, semis / 12.0f);
                S32 ms = (S32)(step_dur * 1000.0f * 0.9f);
                if (ms < 30) ms = 30;
                g_host->audio_tone(hz, ms, st->vol_master);
            }
        }
    }

    RGB2 acc = ACCENTS[Clamp(0, st->accent_idx, 4)];
    (void)acc;

    out.did_draw = 1;
    out.want_continuous_redraw = 1;
    out.window_title = "FastC ControlPad";
    ctx->style->colors[MU_COLOR_WINDOWBG]    = mu_color(15, 18, 25, 255);
    ctx->style->colors[MU_COLOR_BUTTON]      = mu_color(44, 52, 72, 255);
    ctx->style->colors[MU_COLOR_BUTTONHOVER] = mu_color(60, 72, 100, 255);
    ctx->style->colors[MU_COLOR_BUTTONFOCUS] = mu_color(76, 94, 130, 255);
    ctx->style->colors[MU_COLOR_TEXT]        = mu_color(230, 236, 248, 255);

    mu_begin(ctx);
    int opt = MU_OPT_NOTITLE | MU_OPT_NORESIZE | MU_OPT_NOCLOSE | MU_OPT_NOSCROLL | MU_OPT_NOFRAME;
    if (mu_begin_window_ex(ctx, "PadRoot", mu_rect(0, 0, in.screen_w, in.screen_h), opt)) {
        mu_get_current_container(ctx)->rect = mu_rect(0, 0, in.screen_w, in.screen_h);
        mu_draw_rect(ctx, mu_rect(0, 0, in.screen_w, in.screen_h), mu_color(15, 18, 25, 255));

        /* Root carve: header / (sidebar | main) / footer */
        mu_Rect root = mu_rect(16, 14, in.screen_w - 32, in.screen_h - 28);
        mu_Rect header = mu_rect_cut_top_gap(&root, 54, 14);
        draw_centered(ctx, FONT_TITLE_TAG, "CONTROL PAD", header, mu_color(235, 242, 255, 255));
        mu_Rect footer = mu_rect_cut_bottom(&root, 30);
        draw_centered(ctx, FONT_SMALL_TAG, "rect_cut layout · microui widgets · live reload — edit me while I run",
                      footer, mu_color(110, 122, 148, 255));

        mu_Rect sidebar = mu_rect_cut_left_gap(&root, 240, 14);
        /* --- Sidebar: accent swatches + stats --- */
        {
            mu_Rect p = mu_rect_cut_top_gap(&sidebar, 150, 14);
            panel(ctx, p, "ACCENT");
            mu_Rect body = mu_rect_inset(mu_rect_cut_top(&p, 28), 0);
            (void)body;
            mu_Rect row = mu_rect(p.x + 10, p.y + 36, p.w - 20, 34);
            for (S32 i = 0; i < 5; i++) {
                mu_Rect sw = mu_rect(row.x + i * (row.w / 5) + 3, row.y, row.w / 5 - 6, row.h);
                RGB2 c = ACCENTS[i];
                mu_draw_rect(ctx, sw, mu_color(c.r, c.g, c.b, 255));
                if (i == st->accent_idx) mu_draw_box(ctx, mu_rect(sw.x - 2, sw.y - 2, sw.w + 4, sw.h + 4),
                                                     mu_color(235, 242, 255, 255));
            }
            mu_Rect hint = mu_rect_cut_top(&p, 0); (void)hint;
            draw_centered(ctx, FONT_SMALL_TAG, "click a swatch (or keys 1-5)",
                          mu_rect(p.x, p.y + 76, p.w, 28), mu_color(110, 122, 148, 255));

            mu_Rect sp = mu_rect_cut_top_gap(&sidebar, 170, 14);
            panel(ctx, sp, "STATS");
            const char *labels[4] = { "frames", "clicks", "accent", "toggles" };
            S32 vals[4] = { st->frames, st->clicks, st->accent_idx, st->toggles };
            for (S32 i = 0; i < 4; i++) {
                S32 y = sp.y + 40 + i * 32;
                mu_draw_text(ctx, NULL, labels[i], -1, mu_vec2(sp.x + 14, y),
                             mu_color(130, 144, 175, 255));
                StrBuf sb = sb_from_arena(arena, 32);
                sb_s64(&sb, vals[i]);
                const char *vs = sb_cstr_out(&sb);
                S32 vw = (S32)pad_text_w(FONT_BOLD_TAG, vs, -1);
                mu_draw_text(ctx, FONT_BOLD_TAG, vs, -1, mu_vec2(sp.x + sp.w - 14 - vw, y),
                             mu_color(235, 242, 255, 255));
                if (i < 3)
                    mu_draw_rect(ctx, mu_rect(sp.x + 12, y + 24, sp.w - 24, 1), mu_color(36, 42, 58, 255));
            }
        }

        /* --- Main: real panel container so layout rows anchor correctly --- */
        {
            mu_Rect root2 = mu_rect_cut_top(&root, 380);
            panel(ctx, root2, "CONTROLS");
            /* Panel widgets start below the manual title bar. */
            mu_Rect inner = mu_rect_cut_top(&root2, 36);
            inner = mu_rect_inset(inner, 0);
            mu_layout_set_next(ctx, mu_rect_inset(root2, 6), 0);
            mu_begin_panel_ex(ctx, "PadControls", MU_OPT_NOFRAME | MU_OPT_NOSCROLL);
            mu_layout_row(ctx, 2, (int[]){ 110, -1 }, 30);
            mu_label(ctx, "Volume");
            mu_slider_ex(ctx, (mu_Real *)&st->vol_master, 0.0f, 1.0f, 0.01f, "%.2f", 0);
            mu_layout_row(ctx, 2, (int[]){ 110, -1 }, 30);
            mu_label(ctx, "Tone Hz");
            mu_slider_ex(ctx, (mu_Real *)&st->tone_freq, 40.0f, 2000.0f, 5.0f, "%.0f", 0);
            mu_layout_row(ctx, 2, (int[]){ 110, -1 }, 30);
            mu_label(ctx, "Tone ms");
            mu_slider_ex(ctx, (mu_Real *)&st->tone_ms, 50.0f, 1000.0f, 10.0f, "%.0f", 0);

            mu_layout_row(ctx, 3, (int[]){ -1, -1, -1 }, 30);
            {
                const char *tnames[3] = { "sound", "grid", "labels" };
                for (S32 i = 0; i < 3; i++) {
                    S32 bit = (st->toggles >> i) & 1;
                    if (mu_checkbox(ctx, tnames[i], &bit)) {
                        st->toggles &= ~(1 << i);
                        if (bit) st->toggles |= (1 << i);
                        st->clicks++;
                    }
                }
            }

            /* note textbox */
            {
                char nbuf[64];
                memcpy(nbuf, st->note, sizeof(nbuf));
                mu_layout_row(ctx, 2, (int[]){ 110, -1 }, 32);
                mu_label(ctx, "Note");
                if (mu_textbox_ex(ctx, nbuf, sizeof(nbuf), 0)) {
                    memcpy(st->note, nbuf, sizeof(st->note));
                    st->note_len = (S32)strlen(nbuf);
                }
            }

            /* buttons row */
            mu_layout_row(ctx, 3, (int[]){ -1, -1, -1 }, 36);
            if (mu_button_ex2(ctx, "Play tone", -1, MU_OPT_ALIGNCENTER)) {
                st->clicks++;
                if ((st->toggles & 1) && g_host && g_host->audio_tone)
                    g_host->audio_tone(st->tone_freq, (S32)st->tone_ms, st->vol_master);
            }
            if (mu_button_ex2(ctx, "Accent++", -1, MU_OPT_ALIGNCENTER)) {
                st->accent_idx = (st->accent_idx + 1) % 5;
                st->clicks++;
            }
            if (mu_button_ex2(ctx, "Reset note", -1, MU_OPT_ALIGNCENTER)) {
                memset(st->note, 0, sizeof(st->note));
                st->note_len = 0;
                st->clicks++;
            }

            /* progress */
            mu_layout_row(ctx, 1, (int[]){ -1 }, 30);
            {
                StrBuf sb = sb_from_arena(arena, 48);
                sb_cstr(&sb, "progress ");
                sb_s64(&sb, (S32)(st->progress * 100.0f));
                sb_cstr(&sb, "%");
                mu_progress(ctx, st->progress, sb_cstr_out(&sb));
            }
            mu_end_panel(ctx);
        }

        /* --- Sequencer: 16-step grid, click toggles, keys 1-5 select accent --- */
        {
            mu_Rect seq_panel = mu_rect_cut_top_gap(&root, 150, 14);
            panel(ctx, seq_panel, "SEQUENCER");
            mu_Rect grid = seq_panel;
            mu_rect_cut_top(&grid, 36);
            grid = mu_rect(grid.x + 10, grid.y + 6, grid.w - 20, 56);
            S32 cw = grid.w / 16;
            for (S32 i = 0; i < 16; i++) {
                mu_Rect cell = mu_rect(grid.x + i * cw + 2, grid.y, cw - 4, grid.h);
                int is_on = st->seq_on[i] != 0;
                int is_head = (st->seq_playing && st->seq_step == i);
                int is_sel = (st->seq_selected == i);
                mu_Color base = is_on ? mu_color(70, 130, 245, 255) : mu_color(38, 44, 60, 255);
                if (is_head) base = mu_color(235, 242, 255, 255);
                mu_draw_rect(ctx, cell, base);
                if (is_sel) mu_draw_box(ctx, mu_rect(cell.x - 2, cell.y - 2, cell.w + 4, cell.h + 4),
                                        mu_color(246, 211, 45, 255));
                if (i % 4 == 0) {
                    mu_draw_rect(ctx, mu_rect(cell.x - 2, grid.y + grid.h + 4, 2, 6),
                                 mu_color(90, 100, 125, 255));
                }
                /* click handling via mouse state */
                if (mouse_button_went_down(&in, MOUSE_BUTTON_LEFT) &&
                    in.mouse_x >= cell.x && in.mouse_x < cell.x + cell.w &&
                    in.mouse_y >= cell.y && in.mouse_y < cell.y + cell.h) {
                    st->seq_on[i] = st->seq_on[i] ? 0 : 1;
                    st->seq_selected = i;
                    st->clicks++;
                }
            }
            /* Transport row: play/stop + tempo + pitch stepper for selected. */
            {
                mu_Rect trow = mu_rect(seq_panel.x + 10, seq_panel.y + 100, seq_panel.w - 20, 34);
                mu_Rect save_rect = mu_get_current_container(ctx)->rect;
                mu_get_current_container(ctx)->rect = mu_rect(trow.x, trow.y, 420, 34);
                mu_layout_row(ctx, 4, (int[]){ 90, 110, 90, 110 }, 30);
                if (mu_button_ex2(ctx, st->seq_playing ? "Stop" : "Play", -1, MU_OPT_ALIGNCENTER)) {
                    st->seq_playing = st->seq_playing ? 0 : 1;
                    if (st->seq_playing) { st->seq_step = 15; st->seq_timer = 1e9f; }
                    st->clicks++;
                }
                mu_label(ctx, "BPM");
                mu_slider_ex(ctx, (mu_Real *)&st->seq_bpm, 40.0f, 240.0f, 1.0f, "%.0f", 0);
                mu_label(ctx, "Pitch");
                {
                    mu_Rect save2 = mu_get_current_container(ctx)->rect;
                    (void)save2;
                    mu_layout_row(ctx, 3, (int[]){ 44, 70, 44 }, 30);
                    if (mu_button_ex2(ctx, "-", -1, MU_OPT_ALIGNCENTER)) {
                        if (st->seq_note[st->seq_selected] > 0) st->seq_note[st->seq_selected]--;
                        st->clicks++;
                    }
                    {
                        StrBuf sb = sb_from_arena(arena, 32);
                        sb_s64(&sb, st->seq_note[st->seq_selected]);
                        mu_label(ctx, sb_cstr_out(&sb));
                    }
                    if (mu_button_ex2(ctx, "+", -1, MU_OPT_ALIGNCENTER)) {
                        if (st->seq_note[st->seq_selected] < 127) st->seq_note[st->seq_selected]++;
                        st->clicks++;
                    }
                }
                mu_get_current_container(ctx)->rect = save_rect;
            }
        }

        mu_end_window(ctx);
    }
    mu_end(ctx);
    out.font_px = g_font_px;
    out.tooltip_text = "";
    return out;
}

void app_shutdown(void *raw) { (void)raw; }
