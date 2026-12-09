/*
 * InfoApp UI module — 100% freestanding / zero libc headers.
 * Uses base.h (raddbg Arena/String8 + nullprogram print-is-append StrBuf),
 * Dependable C types, pure-data AppState (app_state.h), and HostAPI.
 */

#include "app_api.h"

#define POLL_INTERVAL_SECONDS     1.0
#define CPU_POLL_INTERVAL_SECONDS 0.1
#define COPY_TOAST_DURATION       1.1f
#define DEFAULT_FONT_PX           16.0f
#define MIN_FONT_PX               12.0f
#define MAX_FONT_PX               28.0f
#define FONT_PX_STEP              2.0f

typedef enum {
    SEC_SUMMARY = 0,
    SEC_CPU,
    SEC_MEMORY,
    SEC_MOTHERBOARD,
    SEC_STORAGE,
    SEC_GRAPHICS,
    SEC_NETWORK,
    SEC_OS,
    SEC_COUNT
} Section;

global const char *SECTION_LABELS[SEC_COUNT] = {
    "Summary", "CPU", "Memory", "Motherboard", "Storage", "Graphics", "Network", "OS / System"
};

typedef enum {
    VIZ_HEAT_STRIP = 0,
    VIZ_SPARKLINE,
    VIZ_HORIZON,
    VIZ_COUNT
} CpuVizMode;

global const char *VIZ_LABELS[VIZ_COUNT] = { "Heat Strip", "Sparkline", "Horizon" };

typedef enum {
    RAMP_GRAYSCALE = 0,
    RAMP_MAKO,
    RAMP_VIRIDIS,
    RAMP_INFERNO,
    RAMP_MAGMA,
    RAMP_CIVIDIS,
    RAMP_ROCKET,
    RAMP_COUNT
} ColorRamp;

global const char *RAMP_LABELS[RAMP_COUNT] = {
    "Grayscale", "Mako", "Viridis", "Inferno", "Magma", "Cividis", "Rocket"
};

/* Theme colors */
global const mu_Color COL_ACCENT      = { 72, 145, 220, 255 };
global const mu_Color COL_ACCENT_DARK = { 46,  92, 145, 255 };
global const mu_Color COL_ROW_ALT     = { 36,  39,  44, 255 };
global const mu_Color COL_BAR_BG      = { 24,  26,  30, 255 };
global const mu_Color COL_BAR_OK      = { 64, 132, 200, 255 };
global const mu_Color COL_BAR_WARN    = {215, 160,  60, 255 };
global const mu_Color COL_BAR_CRIT    = {205,  75,  75, 255 };
global const mu_Color COL_MUTED       = {155, 162, 174, 255 };
global const mu_Color COL_HEADER_BG   = { 44,  49,  58, 255 };
global const mu_Color COL_SIDEBAR_BG  = { 27,  29,  34, 255 };

/* Per-frame transient context (never serialized) */
typedef struct {
    AppState   *st;
    SystemInfo *info;
    Arena      *arena;
    char        tooltip_buf[256];
} UiCtx;

global const HostAPI *g_host = NULL;
global F32 g_font_px = DEFAULT_FONT_PX;
global mu_Color g_ramp_lut[256];
global B32 g_ramp_lut_valid = 0;
global ColorRamp g_ramp_lut_kind = RAMP_GRAYSCALE;

internal int mu_text_width_cb(mu_Font font, const char *str, int len) {
    if (!g_host || !str) return 0;
    if (len < 0) len = (int)cstring8_length(str);
    return (int)f32_ceil(g_host->measure_text(font == FONT_BOLD_TAG, g_font_px, str, len));
}

internal int mu_text_height_cb(mu_Font font) {
    (void)font;
    return (int)f32_ceil(g_font_px);
}

internal S32 text_w(const char *s) {
    return (S32)mu_text_width_cb(NULL, s, -1);
}

internal S32 row_height(void)      { return (S32)g_font_px + 6; }
internal S32 header_height(void)   { return (S32)g_font_px + 8; }
internal S32 default_label_w(void) { return text_w("Live Download (RX)") + 24; }

internal F32 effective_font_px(const AppState *st) {
    F32 px = st->font_px > 0.0f ? st->font_px : DEFAULT_FONT_PX;
    return Clamp(MIN_FONT_PX, px, MAX_FONT_PX);
}

internal void adjust_font_px(AppState *st, F32 delta) {
    st->font_px = Clamp(MIN_FONT_PX, effective_font_px(st) + delta, MAX_FONT_PX);
}

internal Section shown_section(const AppState *st) {
    S32 s = st->has_preview_section ? st->preview_section : st->active_section;
    return (Section)Clamp(0, s, SEC_COUNT - 1);
}

internal ColorRamp active_ramp(const AppState *st) {
    S32 r = st->has_preview_ramp ? st->preview_ramp : st->heat_ramp;
    return (ColorRamp)Clamp(0, r, RAMP_COUNT - 1);
}

internal void apply_theme(mu_Context *ctx) {
    mu_Style *s = ctx->style;
    s->padding        = 4;
    s->spacing        = 4;
    s->indent         = 16;
    s->title_height   = 22;
    s->scrollbar_size = 11;
    s->thumb_size     = 10;

    s->colors[MU_COLOR_TEXT]        = (mu_Color){226, 230, 236, 255};
    s->colors[MU_COLOR_BORDER]      = (mu_Color){ 58,  63,  72, 255};
    s->colors[MU_COLOR_WINDOWBG]    = (mu_Color){ 31,  34,  39, 255};
    s->colors[MU_COLOR_TITLEBG]     = (mu_Color){ 23,  25,  29, 255};
    s->colors[MU_COLOR_TITLETEXT]   = (mu_Color){235, 239, 245, 255};
    s->colors[MU_COLOR_PANELBG]     = (mu_Color){ 31,  34,  39, 255};
    s->colors[MU_COLOR_BUTTON]      = (mu_Color){ 48,  53,  62, 255};
    s->colors[MU_COLOR_BUTTONHOVER] = (mu_Color){ 62,  69,  82, 255};
    s->colors[MU_COLOR_BUTTONFOCUS] = (mu_Color){ 72, 145, 220, 255};
    s->colors[MU_COLOR_BASE]        = (mu_Color){ 24,  26,  30, 255};
    s->colors[MU_COLOR_BASEHOVER]   = (mu_Color){ 32,  35,  41, 255};
    s->colors[MU_COLOR_BASEFOCUS]   = (mu_Color){ 38,  42,  50, 255};
    s->colors[MU_COLOR_SCROLLBASE]  = (mu_Color){ 24,  26,  30, 255};
    s->colors[MU_COLOR_SCROLLTHUMB] = (mu_Color){ 74,  80,  92, 255};
}

/* ==================== Arena-backed Print-Is-Append Formatters ==================== */
internal const char *fmt_bytes(Arena *a, U64 bytes) {
    StrBuf sb = sb_from_arena(a, 48);
    F64 b = (F64)bytes;
    if (b >= 1099511627776.0)      { sb_f64(&sb, b / 1099511627776.0, 2); sb_cstr(&sb, " TiB"); }
    else if (b >= 1073741824.0)    { sb_f64(&sb, b / 1073741824.0, 2);    sb_cstr(&sb, " GiB"); }
    else if (b >= 1048576.0)       { sb_f64(&sb, b / 1048576.0, 1);       sb_cstr(&sb, " MiB"); }
    else if (b >= 1024.0)          { sb_f64(&sb, b / 1024.0, 1);          sb_cstr(&sb, " KiB"); }
    else                           { sb_u64(&sb, bytes);                  sb_cstr(&sb, " B");   }
    return sb_cstr_out(&sb);
}

internal const char *fmt_rate(Arena *a, F64 bps) {
    StrBuf sb = sb_from_arena(a, 48);
    if (bps >= 1073741824.0)       { sb_f64(&sb, bps / 1073741824.0, 2); sb_cstr(&sb, " GiB/s"); }
    else if (bps >= 1048576.0)     { sb_f64(&sb, bps / 1048576.0, 2);    sb_cstr(&sb, " MiB/s"); }
    else if (bps >= 1024.0)        { sb_f64(&sb, bps / 1024.0, 1);       sb_cstr(&sb, " KiB/s"); }
    else                           { sb_f64(&sb, bps, 0);                sb_cstr(&sb, " B/s");   }
    return sb_cstr_out(&sb);
}

internal const char *fmt_freq(Arena *a, F64 mhz) {
    StrBuf sb = sb_from_arena(a, 32);
    if (mhz <= 0.0)        { sb_cstr(&sb, "N/A"); }
    else if (mhz >= 1000.0){ sb_f64(&sb, mhz / 1000.0, 2); sb_cstr(&sb, " GHz"); }
    else                   { sb_f64(&sb, mhz, 0);          sb_cstr(&sb, " MHz"); }
    return sb_cstr_out(&sb);
}

internal const char *fmt_link(Arena *a, S32 mbps) {
    StrBuf sb = sb_from_arena(a, 32);
    if (mbps <= 0)                           { sb_cstr(&sb, "N/A"); }
    else if (mbps >= 1000 && mbps % 1000==0) { sb_s64(&sb, mbps / 1000); sb_cstr(&sb, " Gbps"); }
    else if (mbps >= 1000)                   { sb_f64(&sb, (F64)mbps / 1000.0, 1); sb_cstr(&sb, " Gbps"); }
    else                                     { sb_s64(&sb, mbps); sb_cstr(&sb, " Mbps"); }
    return sb_cstr_out(&sb);
}

internal const char *fmt_uptime(Arena *a, F64 secs) {
    StrBuf sb = sb_from_arena(a, 48);
    U64 t  = secs > 0.0 ? (U64)secs : 0;
    U64 d  = t / 86400;
    U64 h  = (t % 86400) / 3600;
    U64 mn = (t % 3600) / 60;
    U64 s  = t % 60;
    if (d > 0) { sb_u64(&sb, d); sb_cstr(&sb, "d "); }
    sb_u64_pad(&sb, h, 2, '0');  sb_cstr(&sb, "h ");
    sb_u64_pad(&sb, mn, 2, '0'); sb_cstr(&sb, "m ");
    sb_u64_pad(&sb, s, 2, '0');  sb_char(&sb, 's');
    return sb_cstr_out(&sb);
}

internal const char *fmt_pct1(Arena *a, F64 pct) {
    StrBuf sb = sb_from_arena(a, 24);
    sb_f64(&sb, pct, 1);
    sb_char(&sb, '%');
    return sb_cstr_out(&sb);
}

/* ============================ Oklab Color Ramps ============================ */
typedef struct { F64 L, a, b; } Oklab;

internal U8 srgb_enc(F64 c) {
    c = Clamp(0.0, c, 1.0);
    F64 e = c <= 0.0031308
        ? 12.92 * c
        : 1.055 * (F64)g_host->math_powf((F32)c, (F32)(1.0 / 2.4)) - 0.055;
    S32 v = (S32)(e * 255.0 + 0.5);
    return (U8)Clamp(0, v, 255);
}

internal mu_Color oklab_to_srgb(Oklab c) {
    F64 l_ = c.L + 0.3963377774 * c.a + 0.2158037573 * c.b;
    F64 m_ = c.L - 0.1055613458 * c.a - 0.0638541728 * c.b;
    F64 s_ = c.L - 0.0894841775 * c.a - 1.2914855480 * c.b;
    F64 l = l_ * l_ * l_, m = m_ * m_ * m_, s = s_ * s_ * s_;
    F64 r = +4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s;
    F64 g = -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s;
    F64 b = -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s;
    return (mu_Color){ srgb_enc(r), srgb_enc(g), srgb_enc(b), 255 };
}

internal mu_Color sample_ramp(ColorRamp ramp, F64 t) {
    t = Clamp(0.0, t, 1.0);
    if (ramp == RAMP_GRAYSCALE) {
        Oklab c = { 0.20 + t * 0.76, 0.0, 0.0 };
        return oklab_to_srgb(c);
    }
    local_persist const Oklab RAMPS[RAMP_COUNT][5] = {
        [RAMP_MAKO]    = {{0.20, 0.02,-0.04},{0.36,-0.01,-0.10},{0.55,-0.08,-0.05},{0.74,-0.11, 0.03},{0.93,-0.05, 0.03}},
        [RAMP_VIRIDIS] = {{0.24, 0.08,-0.10},{0.42,-0.03,-0.10},{0.58,-0.10,-0.01},{0.75,-0.11, 0.12},{0.92,-0.04, 0.18}},
        [RAMP_INFERNO] = {{0.18, 0.01,-0.02},{0.37, 0.12,-0.10},{0.56, 0.18, 0.04},{0.74, 0.11, 0.15},{0.95,-0.03, 0.15}},
        [RAMP_MAGMA]   = {{0.18, 0.01,-0.02},{0.36, 0.10,-0.10},{0.56, 0.17,-0.02},{0.76, 0.13, 0.09},{0.96, 0.00, 0.06}},
        [RAMP_CIVIDIS] = {{0.23,-0.02,-0.10},{0.41,-0.02,-0.06},{0.58,-0.01, 0.01},{0.75, 0.00, 0.09},{0.91,-0.01, 0.16}},
        [RAMP_ROCKET]  = {{0.19, 0.03,-0.02},{0.38, 0.12, 0.01},{0.57, 0.18, 0.06},{0.77, 0.11, 0.07},{0.94, 0.03, 0.04}},
    };
    F64 scaled = t * 4.0;
    S32 idx = (S32)scaled;
    if (idx > 3) idx = 3;
    F64 f = scaled - (F64)idx;
    Oklab a = RAMPS[ramp][idx], b = RAMPS[ramp][idx + 1];
    Oklab c = { a.L + (b.L - a.L) * f, a.a + (b.a - a.a) * f, a.b + (b.b - a.b) * f };
    return oklab_to_srgb(c);
}

internal void ensure_ramp_lut(ColorRamp ramp) {
    if (g_ramp_lut_valid && g_ramp_lut_kind == ramp) return;
    for (S32 i = 0; i < 256; i++) {
        F64 u = (F64)g_host->math_powf((F32)i / 255.0f, 0.55f);
        g_ramp_lut[i] = sample_ramp(ramp, u);
    }
    g_ramp_lut_kind = ramp;
    g_ramp_lut_valid = 1;
}

internal B32 color_eq(mu_Color a, mu_Color b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

internal B32 mouse_over_rect(mu_Context *ctx, mu_Rect r) {
    return ctx->mouse_pos.x >= r.x && ctx->mouse_pos.x < r.x + r.w &&
           ctx->mouse_pos.y >= r.y && ctx->mouse_pos.y < r.y + r.h;
}

internal void set_tooltip(UiCtx *u, const char *txt) {
    if (txt && txt[0]) {
        StrBuf sb = sb_from_buf(u->tooltip_buf, sizeof(u->tooltip_buf));
        sb_cstr(&sb, txt);
    }
}

internal void trigger_copy(AppState *st, const char *txt) {
    if (!txt || !txt[0] || !g_host) return;
    g_host->set_clipboard(txt);
    st->copy_toast_timer = COPY_TOAST_DURATION;
    st->copy_toast_x = st->mouse_x;
    st->copy_toast_y = st->mouse_y;
}

/* ============================ Navigation History ============================ */
internal void navigate_to(AppState *st, Section target) {
    if (st->history_len == 0) {
        st->history[0] = st->active_section;
        st->history_len = 1;
        st->history_idx = 0;
    }
    if (st->active_section == (S32)target) return;
    st->history_len = st->history_idx + 1;
    if (st->history_len < 64) {
        st->history[st->history_len] = (S32)target;
        st->history_idx = st->history_len;
        st->history_len++;
    } else {
        MemoryMove(&st->history[0], &st->history[1], 63 * sizeof(S32));
        st->history[63] = (S32)target;
        st->history_idx = 63;
    }
    st->active_section = (S32)target;
    st->reset_scroll = 1;
    st->scroll_rem_y = 0.0f;
}

internal void navigate_back(AppState *st) {
    if (st->history_idx > 0) {
        st->history_idx--;
        st->active_section = st->history[st->history_idx];
        st->reset_scroll = 1;
        st->scroll_rem_y = 0.0f;
    }
}

internal void navigate_forward(AppState *st) {
    if (st->history_idx + 1 < st->history_len) {
        st->history_idx++;
        st->active_section = st->history[st->history_idx];
        st->reset_scroll = 1;
        st->scroll_rem_y = 0.0f;
    }
}

internal F32 tri_cross(Vec2 o, Vec2 u, Vec2 v) {
    return (u.x - o.x) * (v.y - o.y) - (u.y - o.y) * (v.x - o.x);
}

internal B32 point_in_triangle(Vec2 p, Vec2 a, Vec2 b, Vec2 c) {
    F32 d1 = tri_cross(p, a, b), d2 = tri_cross(p, b, c), d3 = tri_cross(p, c, a);
    B32 neg = (d1 < 0) || (d2 < 0) || (d3 < 0);
    B32 pos = (d1 > 0) || (d2 > 0) || (d3 > 0);
    return !(neg && pos);
}

/* ============================ Widgets ============================ */
internal void draw_section_title(mu_Context *ctx, mu_Rect r, const char *title, B32 hovered) {
    mu_Color saved = ctx->style->colors[MU_COLOR_TEXT];
    ctx->style->colors[MU_COLOR_TEXT] = hovered ? (mu_Color){110, 180, 250, 255} : COL_ACCENT;
    mu_draw_control_text(ctx, title, mu_rect(r.x + 2, r.y, r.w - 4, r.h - 2), MU_COLOR_TEXT, 0);
    ctx->style->colors[MU_COLOR_TEXT] = saved;
    mu_draw_rect(ctx, mu_rect(r.x, r.y + r.h - 1, r.w, 1),
                 hovered ? COL_ACCENT : ctx->style->colors[MU_COLOR_BORDER]);
}

internal void section_header(mu_Context *ctx, const char *title, B32 first) {
    if (!first) {
        mu_layout_row(ctx, 1, (int[]){-1}, 4);
        mu_layout_next(ctx);
    }
    mu_layout_row(ctx, 1, (int[]){-1}, header_height());
    draw_section_title(ctx, mu_layout_next(ctx), title, 0);
}

internal B32 section_link_header(mu_Context *ctx, UiCtx *u, const char *title, B32 first) {
    if (!first) {
        mu_layout_row(ctx, 1, (int[]){-1}, 4);
        mu_layout_next(ctx);
    }
    mu_layout_row(ctx, 1, (int[]){-1}, header_height());
    mu_Rect r = mu_layout_next(ctx);
    mu_Id id = mu_get_id(ctx, title, (int)cstring8_length(title));
    mu_update_control(ctx, id, r, 0);
    B32 hovered = (ctx->hover == id);
    if (hovered) {
        u->st->hovering_clickable = 1;
        mu_draw_rect(ctx, r, (mu_Color){42, 48, 58, 255});
    }
    draw_section_title(ctx, r, title, hovered);
    return ctx->mouse_pressed == MU_MOUSE_LEFT && ctx->focus == id;
}

internal void kv_row(mu_Context *ctx, UiCtx *u, const char *label, const char *val, B32 alt, S32 label_w, const char *tip) {
    S32 lw = label_w > 0 ? label_w : default_label_w();
    mu_layout_row(ctx, 2, (int[]){lw, -1}, row_height());
    mu_Rect rl = mu_layout_next(ctx);
    mu_Rect rv = mu_layout_next(ctx);

    mu_push_id(ctx, label, (int)cstring8_length(label));
    mu_Id id = mu_get_id(ctx, val, (int)cstring8_length(val));
    mu_pop_id(ctx);
    mu_update_control(ctx, id, rv, 0);
    B32 hovered = (ctx->hover == id);
    if (hovered) u->st->hovering_clickable = 1;

    mu_Rect full = mu_rect(rl.x, rl.y, (rv.x + rv.w) - rl.x, rl.h);
    if (tip && tip[0] && mouse_over_rect(ctx, full)) set_tooltip(u, tip);
    if (alt) mu_draw_rect(ctx, full, COL_ROW_ALT);
    if (hovered) mu_draw_rect(ctx, rv, (mu_Color){46, 52, 64, 255});

    mu_Color saved = ctx->style->colors[MU_COLOR_TEXT];
    ctx->style->colors[MU_COLOR_TEXT] = COL_MUTED;
    mu_draw_control_text(ctx, label, rl, MU_COLOR_TEXT, 0);
    ctx->style->colors[MU_COLOR_TEXT] = saved;
    mu_draw_control_text(ctx, val, rv, MU_COLOR_TEXT, 0);

    if (ctx->mouse_pressed == MU_MOUSE_LEFT && ctx->focus == id) trigger_copy(u->st, val);
}

internal void usage_bar(mu_Context *ctx, UiCtx *u, const char *label, F64 frac, const char *detail, S32 label_w, const char *tip) {
    frac = Clamp(0.0, frac, 1.0);
    S32 lw = label_w > 0 ? label_w : default_label_w();
    S32 dw = text_w(detail) + 18;
    mu_layout_row(ctx, 3, (int[]){lw, -dw, -1}, row_height());
    mu_Rect rl = mu_layout_next(ctx);
    mu_Rect rb = mu_layout_next(ctx);
    mu_Rect rd = mu_layout_next(ctx);

    mu_Rect full = mu_rect(rl.x, rl.y, (rd.x + rd.w) - rl.x, rl.h);
    if (tip && tip[0] && mouse_over_rect(ctx, full)) set_tooltip(u, tip);

    mu_Color saved = ctx->style->colors[MU_COLOR_TEXT];
    ctx->style->colors[MU_COLOR_TEXT] = COL_MUTED;
    mu_draw_control_text(ctx, label, rl, MU_COLOR_TEXT, 0);
    ctx->style->colors[MU_COLOR_TEXT] = saved;

    mu_Rect bar = mu_rect(rb.x, rb.y + 2, rb.w, rb.h > 6 ? rb.h - 4 : 4);
    mu_draw_rect(ctx, bar, COL_BAR_BG);
    S32 fw = (S32)((F64)bar.w * frac);
    if (fw > 0) {
        mu_Color c = frac >= 0.85 ? COL_BAR_CRIT : (frac >= 0.65 ? COL_BAR_WARN : COL_BAR_OK);
        mu_draw_rect(ctx, mu_rect(bar.x, bar.y, fw, bar.h), c);
    }
    mu_draw_box(ctx, bar, ctx->style->colors[MU_COLOR_BORDER]);
    mu_draw_control_text(ctx, detail, mu_rect(rd.x + 8, rd.y, rd.w - 8, rd.h), MU_COLOR_TEXT, 0);
}

internal void summary_banner(mu_Context *ctx, UiCtx *u, const char *text) {
    Temp scratch = temp_begin(u->arena);
    mu_Container *cnt = mu_get_current_container(ctx);
    S32 avail_w = cnt->body.w - ctx->style->padding * 2 - ctx->style->scrollbar_size - 20;
    if (avail_w < 120) avail_w = 120;
    S32 lh = (S32)g_font_px + 6;

    const char *lines[3] = { NULL, NULL, NULL };
    S32 line_count = 0;

    if (text_w(text) <= avail_w) {
        lines[0] = text;
        line_count = 1;
    } else {
        StrBuf cur  = sb_from_arena(u->arena, 512);
        StrBuf cand = sb_from_arena(u->arena, 512);
        const char *p = text;
        while (*p && line_count < 3) {
            while (*p == ' ') p++;
            if (!*p) break;
            const char *start = p;
            while (*p && *p != ' ') p++;
            String8 tok = str8((U8 *)start, (U64)(p - start));

            cand.len = 0;
            if (cur.len > 0) { sb_str8(&cand, sb_str(&cur)); sb_char(&cand, ' '); }
            sb_str8(&cand, tok);

            if (text_w(sb_cstr_out(&cand)) > avail_w && cur.len > 0) {
                StrBuf fin = sb_from_arena(u->arena, cur.len + 1);
                sb_str8(&fin, sb_str(&cur));
                lines[line_count++] = sb_cstr_out(&fin);
                cur.len = 0;
                sb_str8(&cur, tok);
            } else {
                cur.len = 0;
                sb_str8(&cur, sb_str(&cand));
            }
        }
        if (cur.len > 0 && line_count < 3) {
            StrBuf fin = sb_from_arena(u->arena, cur.len + 1);
            sb_str8(&fin, sb_str(&cur));
            lines[line_count++] = sb_cstr_out(&fin);
        }
    }

    S32 bh = Max(line_count * lh + 8, (S32)g_font_px + 12);
    mu_layout_row(ctx, 1, (int[]){-1}, bh);
    mu_Rect r = mu_layout_next(ctx);
    mu_Id id = mu_get_id(ctx, "summary_banner", 14);
    mu_update_control(ctx, id, r, 0);
    B32 hovered = (ctx->hover == id);
    if (hovered) u->st->hovering_clickable = 1;

    mu_draw_rect(ctx, r, hovered ? (mu_Color){42, 48, 58, 255} : COL_HEADER_BG);
    mu_draw_rect(ctx, mu_rect(r.x, r.y, 3, r.h), COL_ACCENT);
    mu_draw_box(ctx, r, hovered ? COL_ACCENT : ctx->style->colors[MU_COLOR_BORDER]);

    for (S32 i = 0; i < line_count; i++) {
        mu_draw_control_text(ctx, lines[i], mu_rect(r.x + 10, r.y + 4 + i * lh, r.w - 16, lh), MU_COLOR_TITLETEXT, 0);
    }
    if (ctx->mouse_pressed == MU_MOUSE_LEFT && ctx->focus == id) trigger_copy(u->st, text);
    temp_end(scratch);
}

internal B32 stateful_button(mu_Context *ctx, const char *label, B32 enabled, mu_Color tint) {
    mu_Color sb = ctx->style->colors[MU_COLOR_BUTTON];
    mu_Color sh = ctx->style->colors[MU_COLOR_BUTTONHOVER];
    mu_Color sf = ctx->style->colors[MU_COLOR_BUTTONFOCUS];
    mu_Color st = ctx->style->colors[MU_COLOR_TEXT];
    if (!enabled) {
        mu_Color dis = {33, 36, 42, 255};
        ctx->style->colors[MU_COLOR_BUTTON]      = dis;
        ctx->style->colors[MU_COLOR_BUTTONHOVER] = dis;
        ctx->style->colors[MU_COLOR_BUTTONFOCUS] = dis;
        ctx->style->colors[MU_COLOR_TEXT]        = (mu_Color){95, 102, 114, 255};
    } else if (tint.a > 0) {
        ctx->style->colors[MU_COLOR_BUTTON] = tint;
    }
    int clicked = mu_button(ctx, label);
    ctx->style->colors[MU_COLOR_BUTTON]      = sb;
    ctx->style->colors[MU_COLOR_BUTTONHOVER] = sh;
    ctx->style->colors[MU_COLOR_BUTTONFOCUS] = sf;
    ctx->style->colors[MU_COLOR_TEXT]        = st;
    return enabled && clicked;
}

internal void open_dropdown_popup(mu_Context *ctx, const char *name, mu_Rect anchor) {
    mu_open_popup(ctx, name);
    mu_Container *cnt = mu_get_container(ctx, name);
    if (cnt) {
        cnt->rect.x = anchor.x;
        cnt->rect.y = anchor.y + anchor.h + 1;
    }
}

internal void font_size_picker(mu_Context *ctx, UiCtx *u) {
    S32 cur_px = (S32)effective_font_px(u->st);
    StrBuf btn = sb_from_arena(u->arena, 32);
    sb_cstr(&btn, "Font: "); sb_s64(&btn, cur_px); sb_cstr(&btn, "px");

    int clicked = mu_button(ctx, sb_cstr_out(&btn));
    mu_Rect br = ctx->last_rect;
    if (clicked) open_dropdown_popup(ctx, "FontSizePopup", br);
    if (mouse_over_rect(ctx, br)) set_tooltip(u, "Change font size (or Ctrl + Wheel / Ctrl +/- / Ctrl 0)");

    int sp = ctx->style->padding, ss = ctx->style->spacing;
    ctx->style->padding = 1;
    ctx->style->spacing = 0;
    if (mu_begin_popup(ctx, "FontSizePopup")) {
        S32 pop_w = Max(br.w - 2, text_w("28px") + 16);
        S32 rh = (S32)g_font_px + 10;
        for (S32 px = (S32)MIN_FONT_PX; px <= (S32)MAX_FONT_PX; px += (S32)FONT_PX_STEP) {
            mu_layout_row(ctx, 1, (int[]){pop_w}, rh);
            mu_Rect ir = mu_layout_next(ctx);
            StrBuf lbl = sb_from_arena(u->arena, 16);
            sb_s64(&lbl, px); sb_cstr(&lbl, "px");
            mu_Id id = mu_get_id(ctx, sb_cstr_out(&lbl), (int)lbl.len);
            mu_update_control(ctx, id, ir, 0);
            B32 ihov = (ctx->hover == id);
            if (ihov) u->st->hovering_clickable = 1;

            mu_Color bg = (px == cur_px) ? COL_ACCENT_DARK : (ihov ? ctx->style->colors[MU_COLOR_BUTTONHOVER] : COL_SIDEBAR_BG);
            mu_draw_rect(ctx, ir, bg);
            mu_Font sf = ctx->style->font;
            if (px == (S32)DEFAULT_FONT_PX) ctx->style->font = FONT_BOLD_TAG;
            mu_draw_control_text(ctx, sb_cstr_out(&lbl), ir, MU_COLOR_TEXT, MU_OPT_ALIGNCENTER);
            ctx->style->font = sf;

            if (ctx->mouse_pressed == MU_MOUSE_LEFT && ctx->focus == id) {
                u->st->font_px = (F32)px;
                mu_get_current_container(ctx)->open = 0;
            }
        }
        mu_end_popup(ctx);
    }
    ctx->style->padding = sp;
    ctx->style->spacing = ss;
}

internal void draw_ramp_preview(mu_Context *ctx, mu_Rect r, ColorRamp ramp) {
    if (r.w <= 0 || r.h <= 0) return;
    S32 steps = Min(r.w, 32);
    for (S32 i = 0; i < steps; i++) {
        S32 x0 = r.x + i * r.w / steps;
        S32 x1 = r.x + (i + 1) * r.w / steps;
        F64 t = (F64)i / (F64)(steps > 1 ? steps - 1 : 1);
        mu_draw_rect(ctx, mu_rect(x0, r.y, Max(x1 - x0, 1), r.h), sample_ramp(ramp, t));
    }
    mu_draw_box(ctx, r, ctx->style->colors[MU_COLOR_BORDER]);
}

internal void ramp_picker(mu_Context *ctx, UiCtx *u) {
    mu_Rect r = mu_layout_next(ctx);
    mu_Id id = mu_get_id(ctx, "ramp_picker", 11);
    mu_update_control(ctx, id, r, 0);
    if (ctx->hover == id) u->st->hovering_clickable = 1;
    mu_draw_control_frame(ctx, id, r, MU_COLOR_BUTTON, 0);

    ColorRamp shown = active_ramp(u->st);
    S32 name_w = text_w("Grayscale") + 6;
    mu_draw_control_text(ctx, RAMP_LABELS[shown], mu_rect(r.x + 6, r.y, name_w, r.h), MU_COLOR_TEXT, 0);
    S32 px = r.x + 6 + name_w + 4;
    S32 pw = Max((r.x + r.w - 5) - px, 32);
    draw_ramp_preview(ctx, mu_rect(px, r.y + 4, pw, r.h - 8), shown);

    if (ctx->mouse_pressed == MU_MOUSE_LEFT && ctx->focus == id) {
        open_dropdown_popup(ctx, "RampPickerPopup", r);
    }

    B32 hovered_any = 0;
    int sp = ctx->style->padding, ss = ctx->style->spacing;
    ctx->style->padding = 1;
    ctx->style->spacing = 0;
    if (mu_begin_popup(ctx, "RampPickerPopup")) {
        S32 pop_w = r.w - 2;
        for (S32 ri = 0; ri < RAMP_COUNT; ri++) {
            mu_layout_row(ctx, 1, (int[]){pop_w}, (S32)g_font_px + 10);
            mu_Rect ir = mu_layout_next(ctx);
            mu_Id iid = mu_get_id(ctx, RAMP_LABELS[ri], (int)cstring8_length(RAMP_LABELS[ri]));
            mu_update_control(ctx, iid, ir, 0);
            B32 ihov = (ctx->hover == iid);
            if (ihov) {
                u->st->hovering_clickable = 1;
                u->st->has_preview_ramp = 1;
                u->st->preview_ramp = ri;
                hovered_any = 1;
            }
            mu_Color bg = (ri == u->st->heat_ramp) ? COL_ACCENT_DARK :
                          (ihov ? ctx->style->colors[MU_COLOR_BUTTONHOVER] : COL_SIDEBAR_BG);
            mu_draw_rect(ctx, ir, bg);
            mu_draw_control_text(ctx, RAMP_LABELS[ri], mu_rect(ir.x + 5, ir.y, name_w, ir.h), MU_COLOR_TEXT, 0);
            S32 ipx = ir.x + 5 + name_w + 4;
            S32 ipw = Max((ir.x + ir.w - 4) - ipx, 32);
            draw_ramp_preview(ctx, mu_rect(ipx, ir.y + 4, ipw, ir.h - 8), (ColorRamp)ri);

            if (ctx->mouse_pressed == MU_MOUSE_LEFT && ctx->focus == iid) {
                u->st->heat_ramp = ri;
                u->st->has_preview_ramp = 0;
                hovered_any = 0;
                mu_get_current_container(ctx)->open = 0;
            }
        }
        mu_end_popup(ctx);
    }
    ctx->style->padding = sp;
    ctx->style->spacing = ss;
    if (!hovered_any) u->st->has_preview_ramp = 0;
}

internal void draw_cpu_graph_row(
    mu_Context *ctx, UiCtx *u, const char *label, const F32 *hist, S32 head,
    const char *pct_str, const char *clock_str, S32 lw, S32 pw, S32 cw
) {
    B32 has_clock = cw > 0;
    if (has_clock) {
        S32 rw = pw + cw + ctx->style->spacing;
        mu_layout_row(ctx, 4, (int[]){lw, -rw, pw, -1}, row_height());
    } else {
        mu_layout_row(ctx, 3, (int[]){lw, -pw, -1}, row_height());
    }
    mu_Rect rl = mu_layout_next(ctx);
    mu_Rect rg = mu_layout_next(ctx);
    mu_Rect rp = mu_layout_next(ctx);
    mu_Rect rc = has_clock ? mu_layout_next(ctx) : mu_rect(0, 0, 0, 0);

    mu_Color saved = ctx->style->colors[MU_COLOR_TEXT];
    ctx->style->colors[MU_COLOR_TEXT] = COL_MUTED;
    mu_draw_control_text(ctx, label, rl, MU_COLOR_TEXT, 0);
    ctx->style->colors[MU_COLOR_TEXT] = saved;

    ColorRamp ramp = active_ramp(u->st);
    ensure_ramp_lut(ramp);

    if (u->st->viz_mode == VIZ_HEAT_STRIP) {
        mu_Rect strip = mu_rect(rg.x, rg.y + 1, rg.w, Max(rg.h - 2, 1));
        mu_draw_rect(ctx, strip, g_ramp_lut[0]);
        if (strip.w > 2) {
            S32 run_start = 0;
            S32 idx0 = Clamp(0, (S32)(hist[head % CPU_HISTORY_LEN] * 2.55f + 0.5f), 255);
            mu_Color run_col = g_ramp_lut[idx0];
            for (S32 i = 1; i <= CPU_HISTORY_LEN; i++) {
                mu_Color col = {0, 0, 0, 0};
                if (i < CPU_HISTORY_LEN) {
                    S32 idx = Clamp(0, (S32)(hist[(head + i) % CPU_HISTORY_LEN] * 2.55f + 0.5f), 255);
                    col = g_ramp_lut[idx];
                }
                if (i == CPU_HISTORY_LEN || !color_eq(col, run_col)) {
                    if (!color_eq(run_col, g_ramp_lut[0])) {
                        S32 x0 = strip.x + (S32)((F64)run_start * strip.w / CPU_HISTORY_LEN);
                        S32 x1 = strip.x + (S32)((F64)i * strip.w / CPU_HISTORY_LEN);
                        mu_draw_rect(ctx, mu_rect(x0, strip.y, Max(x1 - x0, 1), strip.h), run_col);
                    }
                    run_start = i;
                    run_col = col;
                }
            }
        }
    } else if (u->st->viz_mode == VIZ_SPARKLINE) {
        mu_draw_rect(ctx, rg, COL_BAR_BG);
        if (rg.w > 4) {
            F64 iw = (F64)(rg.w - 2), ih = (F64)(rg.h - 2);
            for (S32 i = 0; i < CPU_HISTORY_LEN; i++) {
                F64 val = hist[(head + i) % CPU_HISTORY_LEN];
                if (val <= 0.5) continue;
                S32 x0 = rg.x + 1 + (S32)((F64)i * iw / CPU_HISTORY_LEN);
                S32 x1 = rg.x + 1 + (S32)((F64)(i + 1) * iw / CPU_HISTORY_LEN);
                S32 bh = Max((S32)((val / 100.0) * ih), 1);
                S32 lut_i = Min((S32)(Max(val, 22.0) * 2.55 + 0.5), 255);
                mu_draw_rect(ctx, mu_rect(x0, rg.y + rg.h - 1 - bh, Max(x1 - x0, 1), bh), g_ramp_lut[lut_i]);
            }
        }
        mu_draw_box(ctx, rg, ctx->style->colors[MU_COLOR_BORDER]);
    } else {
        mu_draw_rect(ctx, rg, COL_BAR_BG);
        mu_Color bands[4] = {
            sample_ramp(ramp, 0.25), sample_ramp(ramp, 0.50),
            sample_ramp(ramp, 0.75), sample_ramp(ramp, 1.00)
        };
        if (rg.w > 4) {
            F64 iw = (F64)(rg.w - 2), ih = (F64)(rg.h - 2);
            for (S32 i = 0; i < CPU_HISTORY_LEN; i++) {
                F64 val = hist[(head + i) % CPU_HISTORY_LEN];
                if (val <= 0.5) continue;
                S32 x0 = rg.x + 1 + (S32)((F64)i * iw / CPU_HISTORY_LEN);
                S32 x1 = rg.x + 1 + (S32)((F64)(i + 1) * iw / CPU_HISTORY_LEN);
                S32 bw = Max(x1 - x0, 1);
                S32 band = Min((S32)(val / 25.0), 3);
                if (band > 0) mu_draw_rect(ctx, mu_rect(x0, rg.y + 1, bw, rg.h - 2), bands[band - 1]);
                F64 rem = (val - band * 25.0) / 25.0;
                S32 bh = Max((S32)(rem * ih), 1);
                mu_draw_rect(ctx, mu_rect(x0, rg.y + rg.h - 1 - bh, bw, bh), bands[band]);
            }
        }
        mu_draw_box(ctx, rg, ctx->style->colors[MU_COLOR_BORDER]);
    }

    mu_draw_control_text(ctx, pct_str, mu_rect(rp.x, rp.y, rp.w - 4, rp.h), MU_COLOR_TEXT, MU_OPT_ALIGNRIGHT);
    if (has_clock) {
        ctx->style->colors[MU_COLOR_TEXT] = COL_MUTED;
        mu_draw_control_text(ctx, clock_str, mu_rect(rc.x + 6, rc.y, rc.w - 6, rc.h), MU_COLOR_TEXT, 0);
        ctx->style->colors[MU_COLOR_TEXT] = saved;
    }
}

/* ============================ Views ============================ */
internal void draw_summary(mu_Context *ctx, UiCtx *u) {
    SystemInfo *info = u->info;
    Arena *a = u->arena;

    summary_banner(ctx, u, info->summary_line);

    if (section_link_header(ctx, u, "CPU", 0)) navigate_to(u->st, SEC_CPU);
    kv_row(ctx, u, "Processor", info->cpu.model_name, 0, 0, NULL);
    {
        StrBuf sb = sb_from_arena(a, 128);
        sb_s64(&sb, info->cpu.physical_cores); sb_cstr(&sb, " Physical / ");
        sb_s64(&sb, info->cpu.logical_cores);  sb_cstr(&sb, " Logical (");
        sb_cstr(&sb, info->cpu.architecture);  sb_char(&sb, ')');
        kv_row(ctx, u, "Cores / Threads", sb_cstr_out(&sb), 1, 0, NULL);
    }
    {
        StrBuf sb = sb_from_arena(a, 128);
        if (info->cpu.avg_mhz > 0 || info->cpu.max_mhz > 0) {
            sb_cstr(&sb, fmt_freq(a, info->cpu.avg_mhz)); sb_cstr(&sb, " avg  (Max: ");
            sb_cstr(&sb, fmt_freq(a, info->cpu.max_mhz)); sb_char(&sb, ')');
        } else {
            sb_cstr(&sb, "N/A (not exposed by host/VM)");
        }
        kv_row(ctx, u, "Clock / Temp", sb_cstr_out(&sb), 0, 0, NULL);
    }
    draw_cpu_graph_row(ctx, u, "CPU Load", info->cpu.total_history, info->cpu.history_head,
                       fmt_pct1(a, info->cpu.display_peak_total), "", default_label_w(), text_w("100.0%") + 14, 0);

    if (section_link_header(ctx, u, "Memory", 0)) navigate_to(u->st, SEC_MEMORY);
    {
        F64 rfrac = info->ram.total_bytes > 0 ? (F64)info->ram.used_bytes / (F64)info->ram.total_bytes : 0.0;
        StrBuf sb = sb_from_arena(a, 128);
        sb_cstr(&sb, fmt_bytes(a, info->ram.used_bytes));  sb_cstr(&sb, " / ");
        sb_cstr(&sb, fmt_bytes(a, info->ram.total_bytes)); sb_cstr(&sb, " (");
        sb_f64(&sb, rfrac * 100.0, 1); sb_cstr(&sb, "%)");
        usage_bar(ctx, u, "RAM Usage", rfrac, sb_cstr_out(&sb), 0, "Used physical RAM (MemTotal - MemAvailable)");
    }

    if (section_link_header(ctx, u, "Motherboard / BIOS", 0)) navigate_to(u->st, SEC_MOTHERBOARD);
    {
        StrBuf sb = sb_from_arena(a, 256);
        sb_cstr(&sb, info->motherboard.vendor); sb_char(&sb, ' '); sb_cstr(&sb, info->motherboard.name);
        kv_row(ctx, u, "Board", sb_cstr_out(&sb), 0, 0, NULL);

        StrBuf bs = sb_from_arena(a, 256);
        sb_cstr(&bs, info->motherboard.bios_vendor);  sb_char(&bs, ' ');
        sb_cstr(&bs, info->motherboard.bios_version); sb_cstr(&bs, " (");
        sb_cstr(&bs, info->motherboard.bios_date);    sb_char(&bs, ')');
        kv_row(ctx, u, "BIOS", sb_cstr_out(&bs), 1, 0, NULL);
    }

    if (section_link_header(ctx, u, "Graphics", 0)) navigate_to(u->st, SEC_GRAPHICS);
    for (S32 i = 0; i < info->gpu_count; i++) {
        GpuInfo *g = &info->gpus[i];
        StrBuf sb = sb_from_arena(a, 256);
        sb_cstr(&sb, g->vendor); sb_cstr(&sb, " (Device "); sb_cstr(&sb, g->device_id);
        sb_cstr(&sb, ", Driver: "); sb_cstr(&sb, g->driver); sb_char(&sb, ')');
        kv_row(ctx, u, g->card_name, sb_cstr_out(&sb), i & 1, 0, NULL);
    }

    if (section_link_header(ctx, u, "Storage", 0)) navigate_to(u->st, SEC_STORAGE);
    for (S32 i = 0; i < info->storage_count; i++) {
        StorageDevice *d = &info->storage[i];
        StrBuf lbl = sb_from_arena(a, 96);
        sb_cstr(&lbl, "/dev/"); sb_cstr(&lbl, d->name); sb_cstr(&lbl, " ("); sb_cstr(&lbl, d->kind); sb_char(&lbl, ')');
        StrBuf val = sb_from_arena(a, 192);
        sb_cstr(&val, d->model); sb_cstr(&val, "  -  "); sb_cstr(&val, fmt_bytes(a, d->size_bytes));
        kv_row(ctx, u, sb_cstr_out(&lbl), sb_cstr_out(&val), i & 1, 0, NULL);
    }

    if (section_link_header(ctx, u, "Network Interfaces", 0)) navigate_to(u->st, SEC_NETWORK);
    for (S32 i = 0; i < info->iface_count; i++) {
        NetInterface *ni = &info->interfaces[i];
        if (cstr_match(ni->name, "lo")) continue;
        StrBuf lbl = sb_from_arena(a, 96);
        sb_cstr(&lbl, ni->name); sb_cstr(&lbl, ni->is_wireless ? " (Wi-Fi)" : " (Ethernet)");
        StrBuf val = sb_from_arena(a, 256);
        sb_cstr(&val, "State: "); sb_cstr(&val, ni->operstate);
        sb_cstr(&val, "  |  Link: "); sb_cstr(&val, fmt_link(a, ni->speed_mbps));
        sb_cstr(&val, "  |  RX: ");   sb_cstr(&val, fmt_rate(a, ni->rx_bytes_per_s));
        sb_cstr(&val, "  TX: ");      sb_cstr(&val, fmt_rate(a, ni->tx_bytes_per_s));
        kv_row(ctx, u, sb_cstr_out(&lbl), sb_cstr_out(&val), i & 1, 0, NULL);
    }

    if (section_link_header(ctx, u, "Operating System", 0)) navigate_to(u->st, SEC_OS);
    kv_row(ctx, u, "Distribution", info->os.distro_name, 0, 0, NULL);
    {
        StrBuf sb = sb_from_arena(a, 192);
        sb_cstr(&sb, info->os.kernel_release); sb_cstr(&sb, " (");
        sb_cstr(&sb, info->os.architecture);   sb_char(&sb, ')');
        kv_row(ctx, u, "Kernel", sb_cstr_out(&sb), 1, 0, NULL);
    }
}

internal void draw_cpu(mu_Context *ctx, UiCtx *u) {
    CpuInfo *cpu = &u->info->cpu;
    Arena *a = u->arena;

    section_header(ctx, "Processor Specification", 1);
    kv_row(ctx, u, "Model Name", cpu->model_name, 0, 0, NULL);
    kv_row(ctx, u, "Vendor ID", cpu->vendor_id, 1, 0, NULL);
    kv_row(ctx, u, "Architecture", cpu->architecture, 0, 0, NULL);
    {
        StrBuf p = sb_from_arena(a, 24); sb_s64(&p, cpu->physical_cores);
        kv_row(ctx, u, "Physical Cores", sb_cstr_out(&p), 1, 0, NULL);
        StrBuf l = sb_from_arena(a, 24); sb_s64(&l, cpu->logical_cores);
        kv_row(ctx, u, "Logical Threads", sb_cstr_out(&l), 0, 0, NULL);
    }
    kv_row(ctx, u, "Base Frequency",    fmt_freq(a, cpu->base_mhz), 1, 0, NULL);
    kv_row(ctx, u, "Max Frequency",     fmt_freq(a, cpu->max_mhz),  0, 0, NULL);
    kv_row(ctx, u, "Current Avg Clock", fmt_freq(a, cpu->avg_mhz),  1, 0, NULL);
    draw_cpu_graph_row(ctx, u, "Total Load", cpu->total_history, cpu->history_head,
                       fmt_pct1(a, cpu->display_peak_total), "", default_label_w(), text_w("100.0%") + 14, 0);

    if (cpu->cache_count > 0) {
        section_header(ctx, "Cache Hierarchy", 0);
        for (S32 i = 0; i < cpu->cache_count; i++) {
            StrBuf sb = sb_from_arena(a, 64);
            sb_char(&sb, 'L'); sb_s64(&sb, cpu->caches[i].level); sb_char(&sb, ' '); sb_cstr(&sb, cpu->caches[i].type);
            kv_row(ctx, u, sb_cstr_out(&sb), cpu->caches[i].size, i & 1, 0, NULL);
        }
    }

    section_header(ctx, "Per-Core Live Clocks & Utilization", 0);
    S32 bh = (S32)g_font_px + 10;
    mu_layout_row(ctx, 4, (int[]){text_w("Heat Strip") + 20, text_w("Sparkline") + 20, text_w("Horizon") + 20, text_w("Grayscale") + 90}, bh);
    for (S32 vi = 0; vi < VIZ_COUNT; vi++) {
        mu_Color sb = ctx->style->colors[MU_COLOR_BUTTON];
        if (vi == u->st->viz_mode) ctx->style->colors[MU_COLOR_BUTTON] = COL_ACCENT_DARK;
        if (mu_button(ctx, VIZ_LABELS[vi])) u->st->viz_mode = vi;
        ctx->style->colors[MU_COLOR_BUTTON] = sb;
    }
    ramp_picker(ctx, u);

    S32 core_lw = text_w("Core 99") + 22;
    S32 pct_w = text_w("100.0%") + 14;
    B32 show_clocks = cpu->avg_mhz > 0.0;
    S32 clock_w = show_clocks ? text_w("9.99 GHz") + 16 : 0;
    for (S32 i = 0; i < cpu->logical_cores; i++) {
        StrBuf cl = sb_from_arena(a, 24);
        sb_cstr(&cl, "Core "); sb_u64_pad(&cl, (U64)i, 2, '0');
        const char *clk = show_clocks ? fmt_freq(a, cpu->per_core_mhz[i]) : "";
        draw_cpu_graph_row(ctx, u, sb_cstr_out(&cl), cpu->per_core_history[i], cpu->history_head,
                           fmt_pct1(a, cpu->per_core_display_peak[i]), clk, core_lw, pct_w, clock_w);
    }

    section_header(ctx, "Instruction Set Extensions", 0);
    if (cpu->simd_summary[0])   kv_row(ctx, u, "SIMD / Vector",     cpu->simd_summary,   0, 0, NULL);
    if (cpu->crypto_summary[0]) kv_row(ctx, u, "Crypto / Security", cpu->crypto_summary, 1, 0, NULL);
    if (cpu->virt_summary[0])   kv_row(ctx, u, "Virtualization",    cpu->virt_summary,   0, 0, NULL);

    StrBuf fhdr = sb_from_arena(a, 48);
    sb_cstr(&fhdr, "All CPU Flags ("); sb_s64(&fhdr, cpu->flag_count); sb_char(&fhdr, ')');
    if (mu_begin_treenode(ctx, sb_cstr_out(&fhdr))) {
        mu_Container *cnt = mu_get_current_container(ctx);
        S32 avail = cnt->body.w - ctx->style->indent - ctx->style->padding * 2 - ctx->style->scrollbar_size;
        S32 min_w = Max(text_w("avx512_vpopcntdq") + 14, 96);
        S32 cols = Clamp(1, (avail + ctx->style->spacing) / (min_w + ctx->style->spacing), 8);
        int widths[8];
        S32 col_w = (avail - (cols - 1) * ctx->style->spacing) / cols;
        for (S32 c = 0; c < cols; c++) widths[c] = col_w;

        for (S32 i = 0; i < cpu->flag_count; ) {
            mu_layout_row(ctx, cols, widths, row_height());
            for (S32 c = 0; c < cols; c++) {
                mu_Rect r = mu_layout_next(ctx);
                if (i < cpu->flag_count) {
                    const char *fl = cpu->all_flags[i++];
                    mu_Id id = mu_get_id(ctx, fl, (int)cstring8_length(fl));
                    mu_update_control(ctx, id, r, 0);
                    B32 hov = (ctx->hover == id);
                    if (hov) {
                        u->st->hovering_clickable = 1;
                        StrBuf tip = sb_from_arena(a, 128);
                        sb_cstr(&tip, "CPU feature flag '"); sb_cstr(&tip, fl); sb_cstr(&tip, "' (click to copy)");
                        set_tooltip(u, sb_cstr_out(&tip));
                    }
                    mu_draw_rect(ctx, r, hov ? (mu_Color){46, 52, 64, 255} : COL_BAR_BG);
                    mu_draw_box(ctx, r, hov ? COL_ACCENT : ctx->style->colors[MU_COLOR_BORDER]);
                    mu_draw_control_text(ctx, fl, mu_rect(r.x + 5, r.y, r.w - 8, r.h), MU_COLOR_TEXT, 0);
                    if (ctx->mouse_pressed == MU_MOUSE_LEFT && ctx->focus == id) trigger_copy(u->st, fl);
                }
            }
        }
        mu_end_treenode(ctx);
    }
}

internal void draw_memory(mu_Context *ctx, UiCtx *u) {
    RamInfo *ram = &u->info->ram;
    Arena *a = u->arena;
    section_header(ctx, "System Memory (RAM)", 1);
    F64 rf = ram->total_bytes > 0 ? (F64)ram->used_bytes / (F64)ram->total_bytes : 0.0;
    usage_bar(ctx, u, "Utilization", rf, fmt_pct1(a, rf * 100.0), 0, "Active physical RAM usage excluding reclaimable page cache");
    kv_row(ctx, u, "Total Physical", fmt_bytes(a, ram->total_bytes),     0, 0, NULL);
    kv_row(ctx, u, "Used",           fmt_bytes(a, ram->used_bytes),      1, 0, NULL);
    kv_row(ctx, u, "Available",      fmt_bytes(a, ram->available_bytes), 0, 0, NULL);
    kv_row(ctx, u, "Page Cache",     fmt_bytes(a, ram->cached_bytes),    1, 0, NULL);
    kv_row(ctx, u, "Buffers",        fmt_bytes(a, ram->buffers_bytes),   0, 0, NULL);

    section_header(ctx, "Swap Memory", 0);
    if (ram->swap_total > 0) {
        F64 sf = (F64)ram->swap_used / (F64)ram->swap_total;
        StrBuf sb = sb_from_arena(a, 128);
        sb_cstr(&sb, fmt_bytes(a, ram->swap_used));  sb_cstr(&sb, " / ");
        sb_cstr(&sb, fmt_bytes(a, ram->swap_total)); sb_cstr(&sb, " (");
        sb_f64(&sb, sf * 100.0, 1); sb_cstr(&sb, "%)");
        usage_bar(ctx, u, "Swap Used", sf, sb_cstr_out(&sb), 0, "Disk-backed virtual memory");
    } else {
        kv_row(ctx, u, "Swap", "Disabled / 0 B", 0, 0, NULL);
    }
}

internal void draw_motherboard(mu_Context *ctx, UiCtx *u) {
    MotherboardInfo *mb = &u->info->motherboard;
    section_header(ctx, "Motherboard (DMI / SMBIOS)", 1);
    kv_row(ctx, u, "Manufacturer", mb->vendor,       0, 0, NULL);
    kv_row(ctx, u, "Product Name", mb->name,         1, 0, NULL);
    kv_row(ctx, u, "Version",      mb->version,      0, 0, NULL);
    kv_row(ctx, u, "Chassis Type", mb->chassis_type, 1, 0, NULL);
    section_header(ctx, "BIOS / UEFI Firmware", 0);
    kv_row(ctx, u, "Vendor",       mb->bios_vendor,  0, 0, NULL);
    kv_row(ctx, u, "Version",      mb->bios_version, 1, 0, NULL);
    kv_row(ctx, u, "Release Date", mb->bios_date,    0, 0, NULL);
}

internal void draw_storage(mu_Context *ctx, UiCtx *u) {
    Arena *a = u->arena;
    section_header(ctx, "Physical Block Devices", 1);
    for (S32 i = 0; i < u->info->storage_count; i++) {
        StorageDevice *d = &u->info->storage[i];
        StrBuf lbl = sb_from_arena(a, 96);
        sb_cstr(&lbl, "/dev/"); sb_cstr(&lbl, d->name);
        StrBuf val = sb_from_arena(a, 224);
        sb_cstr(&val, d->model); sb_cstr(&val, "  ("); sb_cstr(&val, d->kind);
        sb_cstr(&val, ", "); sb_cstr(&val, fmt_bytes(a, d->size_bytes)); sb_char(&val, ')');
        kv_row(ctx, u, sb_cstr_out(&lbl), sb_cstr_out(&val), i & 1, 0, NULL);
    }
    section_header(ctx, "Mounted Filesystems", 0);
    S32 mlw = default_label_w();
    for (S32 i = 0; i < u->info->mount_count; i++) {
        MountInfo *mp = &u->info->mounts[i];
        StrBuf lbl = sb_from_arena(a, 160);
        sb_cstr(&lbl, mp->mount_point); sb_cstr(&lbl, " ("); sb_cstr(&lbl, mp->fs_type); sb_char(&lbl, ')');
        mlw = Max(mlw, text_w(sb_cstr_out(&lbl)) + 20);
    }
    for (S32 i = 0; i < u->info->mount_count; i++) {
        MountInfo *mp = &u->info->mounts[i];
        F64 f = mp->total_bytes > 0 ? (F64)mp->used_bytes / (F64)mp->total_bytes : 0.0;
        StrBuf lbl = sb_from_arena(a, 160);
        sb_cstr(&lbl, mp->mount_point); sb_cstr(&lbl, " ("); sb_cstr(&lbl, mp->fs_type); sb_char(&lbl, ')');
        StrBuf val = sb_from_arena(a, 256);
        sb_cstr(&val, fmt_bytes(a, mp->used_bytes));  sb_cstr(&val, " / ");
        sb_cstr(&val, fmt_bytes(a, mp->total_bytes)); sb_cstr(&val, "  (Free: ");
        sb_cstr(&val, fmt_bytes(a, mp->free_bytes));  sb_cstr(&val, ")  [");
        sb_cstr(&val, mp->device); sb_char(&val, ']');
        usage_bar(ctx, u, sb_cstr_out(&lbl), f, sb_cstr_out(&val), mlw, "Filesystem capacity via statvfs");
    }
}

internal void draw_graphics(mu_Context *ctx, UiCtx *u) {
    Arena *a = u->arena;
    if (u->info->gpu_count == 0) {
        section_header(ctx, "Graphics Adapters (DRM / PCI)", 1);
        kv_row(ctx, u, "Adapters", "None detected", 0, 0, NULL);
        return;
    }
    for (S32 i = 0; i < u->info->gpu_count; i++) {
        GpuInfo *g = &u->info->gpus[i];
        StrBuf hdr = sb_from_arena(a, 96);
        sb_cstr(&hdr, "Graphics Adapter: "); sb_cstr(&hdr, g->card_name);
        section_header(ctx, sb_cstr_out(&hdr), i == 0);
        kv_row(ctx, u, "Vendor",        g->vendor,    0, 0, NULL);
        kv_row(ctx, u, "PCI Device ID", g->device_id, 1, 0, NULL);
        kv_row(ctx, u, "Kernel Driver", g->driver,    0, 0, NULL);
        if (g->has_vram) {
            kv_row(ctx, u, "Dedicated VRAM", fmt_bytes(a, g->vram_bytes), 1, 0, NULL);
        }
    }
}

internal void draw_network(mu_Context *ctx, UiCtx *u) {
    Arena *a = u->arena;
    for (S32 i = 0; i < u->info->iface_count; i++) {
        NetInterface *ni = &u->info->interfaces[i];
        const char *kind = cstr_match(ni->name, "lo") ? "Loopback" : (ni->is_wireless ? "Wi-Fi" : "Ethernet");
        StrBuf hdr = sb_from_arena(a, 96);
        sb_cstr(&hdr, ni->name); sb_cstr(&hdr, "  ("); sb_cstr(&hdr, kind); sb_char(&hdr, ')');
        section_header(ctx, sb_cstr_out(&hdr), i == 0);
        kv_row(ctx, u, "Oper State",         ni->operstate,                   0, 0, NULL);
        kv_row(ctx, u, "Link Speed",         fmt_link(a, ni->speed_mbps),     1, 0, NULL);
        kv_row(ctx, u, "MAC Address",        ni->mac_address,                 0, 0, NULL);
        kv_row(ctx, u, "Driver",             ni->driver,                      1, 0, NULL);
        kv_row(ctx, u, "Live Download (RX)", fmt_rate(a, ni->rx_bytes_per_s), 0, 0, NULL);
        kv_row(ctx, u, "Live Upload (TX)",   fmt_rate(a, ni->tx_bytes_per_s), 1, 0, NULL);
        StrBuf tot = sb_from_arena(a, 128);
        sb_cstr(&tot, fmt_bytes(a, ni->rx_bytes)); sb_cstr(&tot, "  /  "); sb_cstr(&tot, fmt_bytes(a, ni->tx_bytes));
        kv_row(ctx, u, "Total RX / TX", sb_cstr_out(&tot), 0, 0, NULL);
    }
}

internal void draw_os(mu_Context *ctx, UiCtx *u) {
    Arena *a = u->arena;
    section_header(ctx, "Operating System & Kernel", 1);
    kv_row(ctx, u, "Distribution",   u->info->os.distro_name,                    0, 0, NULL);
    kv_row(ctx, u, "Hostname",       u->info->os.hostname,                       1, 0, NULL);
    kv_row(ctx, u, "Architecture",   u->info->os.architecture,                   0, 0, NULL);
    kv_row(ctx, u, "Kernel Release", u->info->os.kernel_release,                 1, 0, NULL);
    kv_row(ctx, u, "Kernel Version", u->info->os.kernel_version,                 0, 0, NULL);
    kv_row(ctx, u, "System Uptime",  fmt_uptime(a, u->info->os.uptime_seconds),  1, 0, NULL);

    section_header(ctx, "Unravel / Marshal Store", 0);
    StrBuf mb = sb_from_arena(a, 128);
    sb_u64(&mb, u->info->marshal_bytes);
    sb_cstr(&mb, " bytes (serialized single-handle schema + comments)");
    kv_row(ctx, u, "Marshal Snapshot", sb_cstr_out(&mb), 0, 0, "Serialized via Eskil Steenberg's Unravel/Marshal library");
}

/* Smooth scroll helper */
internal S32 step_scroll(F32 *rem, F32 *accum, F32 dt) {
    if (f32_abs(*rem) < 0.25f) { *rem = 0.0f; *accum = 0.0f; return 0; }
    F32 cdt = Clamp(0.001f, dt, 0.05f);
    F32 delta = (*rem) * (1.0f - g_host->math_expf(-cdt * 18.0f));
    *rem -= delta;
    *accum += delta;
    S32 whole = (S32)(*accum);
    *accum -= (F32)whole;
    return whole;
}

/* ============================ Exported App Entry Points ============================ */
U64 app_state_size(void) {
    return (U64)sizeof(AppState);
}

void app_init(AppState *st, SystemInfo *info, mu_Context *ctx, const HostAPI *host) {
    g_host = host;
    MemoryZeroStruct(st);
    st->font_px = DEFAULT_FONT_PX;
    st->redraw_frames = 2;
    g_host->collect_static(info);

    mu_init(ctx);
    ctx->text_width  = mu_text_width_cb;
    ctx->text_height = mu_text_height_cb;
    apply_theme(ctx);
}

void app_reloaded(AppState *st, SystemInfo *info, mu_Context *ctx, const HostAPI *host) {
    (void)info;
    g_host = host;
    g_ramp_lut_valid = 0;
    mu_init(ctx);
    ctx->text_width  = mu_text_width_cb;
    ctx->text_height = mu_text_height_cb;
    apply_theme(ctx);
    if (st->font_px <= 0.0f) st->font_px = DEFAULT_FONT_PX;
    st->redraw_frames = 2;
}

FrameOutput app_step(AppState *st, SystemInfo *info, Arena *frame_arena, mu_Context *ctx, FrameInput in) {
    FrameOutput out;
    MemoryZeroStruct(&out);
    arena_clear(frame_arena);

    UiCtx u;
    u.st = st;
    u.info = info;
    u.arena = frame_arena;
    u.tooltip_buf[0] = '\0';

    st->mouse_x = in.mouse_pos.x;
    st->mouse_y = in.mouse_pos.y;

    if (in.ctrl_held && in.wheel_y != 0.0f) {
        adjust_font_px(st, in.wheel_y > 0.0f ? FONT_PX_STEP : -FONT_PX_STEP);
        st->redraw_frames = 2;
    } else {
        if (in.wheel_y != 0.0f) st->scroll_rem_y += in.wheel_y * -96.0f;
        if (in.wheel_x != 0.0f) st->scroll_rem_x += in.wheel_x * -96.0f;
    }

    if (st->copy_toast_timer > 0.0f) {
        st->copy_toast_timer -= in.dt;
        if (st->copy_toast_timer < 0.0f) st->copy_toast_timer = 0.0f;
        st->redraw_frames = Max(st->redraw_frames, 2);
    }
    if (f32_abs(st->scroll_rem_y) >= 0.25f || f32_abs(st->scroll_rem_x) >= 0.25f) {
        st->redraw_frames = Max(st->redraw_frames, 1);
    }
    if (in.has_events || in.resized) {
        st->redraw_frames = Max(st->redraw_frames, 2);
    }

    if (!st->live_paused) {
        st->cpu_poll_accum += (F64)in.dt;
        if (st->cpu_poll_accum >= CPU_POLL_INTERVAL_SECONDS) {
            g_host->poll_cpu_fast(info);
            st->cpu_poll_accum = 0.0;
            Section cs = shown_section(st);
            if (cs == SEC_SUMMARY || cs == SEC_CPU) {
                st->redraw_frames = Max(st->redraw_frames, 1);
            }
        }
        st->poll_accum += (F64)in.dt;
        if (st->poll_accum >= POLL_INTERVAL_SECONDS) {
            g_host->poll_live(info, st->poll_accum);
            st->poll_accum = 0.0;
            st->redraw_frames = Max(st->redraw_frames, 1);
        }
    }

    if (st->redraw_frames > 0) {
        st->redraw_frames--;
        out.did_draw = 1;
        st->hovering_clickable = 0;

        S32 sx = step_scroll(&st->scroll_rem_x, &st->scroll_accum_x, in.dt);
        S32 sy = step_scroll(&st->scroll_rem_y, &st->scroll_accum_y, in.dt);
        if (sx != 0 || sy != 0) mu_input_scroll(ctx, sx, sy);

        if (in.nav_back)        navigate_back(st);
        if (in.nav_forward)     navigate_forward(st);
        if (in.font_inc)        adjust_font_px(st, FONT_PX_STEP);
        else if (in.font_dec)   adjust_font_px(st, -FONT_PX_STEP);
        else if (in.font_reset) st->font_px = DEFAULT_FONT_PX;

        F32 fpx = effective_font_px(st);
        g_font_px = f32_floor(fpx);
        ctx->style->size.y = row_height();
        ctx->style->title_height = header_height();
        ctx->style->indent = (int)fpx + 4;

        mu_begin(ctx);
        int opt = MU_OPT_NOTITLE | MU_OPT_NORESIZE | MU_OPT_NOCLOSE | MU_OPT_NOSCROLL;
        if (mu_begin_window_ex(ctx, "InfoAppRoot", mu_rect(0, 0, in.screen_w, in.screen_h), opt)) {
            mu_get_current_container(ctx)->rect = mu_rect(0, 0, in.screen_w, in.screen_h);

            /* Top Toolbar */
            S32 tb_h   = (S32)fpx + 12;
            S32 w_nav  = text_w("<") + 20;
            S32 w_font = text_w("Font: 28px") + 18;
            S32 w_live = text_w("Live: PAUSED") + 18;
            S32 w_ref  = text_w("Refresh") + 22;
            S32 rc_w   = w_font + w_live + w_ref + ctx->style->spacing * 3;
            mu_layout_row(ctx, 6, (int[]){w_nav, w_nav, -rc_w, w_font, w_live, -1}, tb_h);

            B32 can_back = st->history_idx > 0;
            B32 can_fwd  = st->history_idx + 1 < st->history_len;
            if (stateful_button(ctx, "<", can_back, (mu_Color){0})) navigate_back(st);
            if (mouse_over_rect(ctx, ctx->last_rect)) set_tooltip(&u, can_back ? "Navigate back (Alt+Left)" : "No previous view");
            if (stateful_button(ctx, ">", can_fwd, (mu_Color){0})) navigate_forward(st);
            if (mouse_over_rect(ctx, ctx->last_rect)) set_tooltip(&u, can_fwd ? "Navigate forward (Alt+Right)" : "No forward view");

            StrBuf hdr = sb_from_arena(frame_arena, 256);
            sb_cstr(&hdr, info->os.hostname); sb_cstr(&hdr, "  |  Uptime: ");
            sb_cstr(&hdr, fmt_uptime(frame_arena, info->os.uptime_seconds));
            mu_label(ctx, sb_cstr_out(&hdr));

            font_size_picker(ctx, &u);

            mu_Color ptint = st->live_paused ? (mu_Color){130, 88, 32, 255} : (mu_Color){0};
            if (stateful_button(ctx, st->live_paused ? "Live: PAUSED" : "Live: ON", 1, ptint)) {
                st->live_paused = !st->live_paused;
            }
            if (mu_button(ctx, "Refresh")) {
                g_host->collect_static(info);
                st->poll_accum = 0.0;
                st->redraw_frames = 2;
            }

            /* Sidebar + Content */
            S32 sb_w = Max(text_w("Motherboard") + 32, 160);
            mu_layout_row(ctx, 2, (int[]){sb_w, -1}, -1);

            mu_Color spbg = ctx->style->colors[MU_COLOR_PANELBG];
            int spad = ctx->style->padding, sspc = ctx->style->spacing;
            ctx->style->colors[MU_COLOR_PANELBG] = COL_SIDEBAR_BG;
            ctx->style->padding = 1;
            ctx->style->spacing = 0;
            mu_begin_panel(ctx, "SidebarPanel");
            ctx->style->colors[MU_COLOR_PANELBG] = spbg;

            mu_Rect sbr = mu_get_current_container(ctx)->rect;
            F32 content_lx = (F32)(sbr.x + sbr.w);
            if (st->safe_tri_active) {
                Vec2 a = { st->safe_tri_anchor_x, st->safe_tri_anchor_y };
                Vec2 b = { st->safe_tri_top_x,    st->safe_tri_top_y };
                Vec2 c = { st->safe_tri_bot_x,    st->safe_tri_bot_y };
                B32 in_t = point_in_triangle(in.mouse_pos, a, b, c);
                if (in.mouse_pos.x >= content_lx || in.mouse_pos.x < a.x - 4.0f || !in_t) {
                    st->safe_tri_active = 0;
                }
            }

            B32 hovered_any_nav = 0;
            for (S32 si = 0; si < SEC_COUNT; si++) {
                mu_layout_row(ctx, 1, (int[]){-1}, (S32)g_font_px + 12);
                mu_Rect nr = mu_layout_next(ctx);
                mu_Id nid = mu_get_id(ctx, SECTION_LABELS[si], (int)cstring8_length(SECTION_LABELS[si]));
                mu_update_control(ctx, nid, nr, 0);
                B32 hov = (ctx->hover == nid);
                B32 sel = (si == st->active_section);
                if (hov) st->hovering_clickable = 1;
                mu_draw_rect(ctx, nr, sel ? COL_ACCENT_DARK : (hov ? (mu_Color){42, 46, 54, 255} : COL_SIDEBAR_BG));
                if (sel) mu_draw_rect(ctx, mu_rect(nr.x, nr.y, 3, nr.h), COL_ACCENT);
                mu_draw_control_text(ctx, SECTION_LABELS[si], mu_rect(nr.x + 10, nr.y, nr.w - 12, nr.h), MU_COLOR_TEXT, 0);

                if (hov && !st->safe_tri_active) {
                    st->has_preview_section = 1;
                    st->preview_section = si;
                    hovered_any_nav = 1;
                }
                if (ctx->mouse_pressed == MU_MOUSE_LEFT && ctx->focus == nid) {
                    navigate_to(st, (Section)si);
                    st->has_preview_section = 0;
                    hovered_any_nav = 0;
                    st->safe_tri_active   = 1;
                    st->safe_tri_anchor_x = in.mouse_pos.x - 2.0f;
                    st->safe_tri_anchor_y = in.mouse_pos.y;
                    st->safe_tri_top_x    = content_lx;
                    st->safe_tri_top_y    = (F32)sbr.y;
                    st->safe_tri_bot_x    = content_lx;
                    st->safe_tri_bot_y    = (F32)(sbr.y + sbr.h);
                }
            }
            if (!hovered_any_nav) st->has_preview_section = 0;
            mu_end_panel(ctx);
            ctx->style->padding = spad;
            ctx->style->spacing = sspc;

            mu_begin_panel(ctx, "ContentPanel");
            if (st->reset_scroll) {
                mu_get_current_container(ctx)->scroll.y = 0;
                st->reset_scroll = 0;
            }
            switch (shown_section(st)) {
                case SEC_SUMMARY:     draw_summary(ctx, &u); break;
                case SEC_CPU:         draw_cpu(ctx, &u); break;
                case SEC_MEMORY:      draw_memory(ctx, &u); break;
                case SEC_MOTHERBOARD: draw_motherboard(ctx, &u); break;
                case SEC_STORAGE:     draw_storage(ctx, &u); break;
                case SEC_GRAPHICS:    draw_graphics(ctx, &u); break;
                case SEC_NETWORK:     draw_network(ctx, &u); break;
                case SEC_OS:          draw_os(ctx, &u); break;
                default: break;
            }
            mu_end_panel(ctx);
            mu_end_window(ctx);
        }
        mu_end(ctx);

        if (effective_font_px(st) != fpx) st->redraw_frames = 2;
    }

    /* Copy tooltip string into frame_arena so pointer stays valid after app_step returns */
    if (u.tooltip_buf[0]) {
        StrBuf tb = sb_from_arena(frame_arena, 256);
        sb_cstr(&tb, u.tooltip_buf);
        out.tooltip_text = sb_cstr_out(&tb);
    } else {
        out.tooltip_text = "";
    }
    out.want_hand_cursor = st->hovering_clickable;
    out.font_px = effective_font_px(st);
    out.copy_toast_timer = st->copy_toast_timer;
    out.copy_toast_pos = (Vec2){ st->copy_toast_x, st->copy_toast_y };
    return out;
}

void app_shutdown(AppState *st, SystemInfo *info) {
    (void)st;
    if (info && g_host) g_host->free_sysinfo(info);
}
