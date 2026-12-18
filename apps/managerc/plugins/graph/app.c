#include "fastc.h"
#include "project_view.h"
#include "oklab.h"
#include "app_state.h"

/* Tufte small-multiples Horizon Graph plugin:
 * Visualizes codebase size over git commit history with own code vs. dependencies.
 * Zero recursion, zero allocations, batched solid-rect rendering.
 */

static const char *const GRAPH_FILTER_LABELS[3] = {
    "All (Own + Deps)",
    "Own code only",
    "Deps only",
};

enum {
    GRAPH_MAX_STRIPS = PROJECT_HISTORY_SERIES_MAX + 2,
};

typedef struct {
    char label[56];
    U8   is_dep;
    U8   is_hero;
    U8   is_hidden_dir;
    U8   pad;
    U32  max_lines;
    U32  current_lines;
    U32  lines[PROJECT_HISTORY_MAX];
} GraphStrip;

typedef struct {
    const ProjectView *view;
    int point_count;
    int total_commits;
    int strip_count;
    int filter_mode;
    int x_mode;
    int bands;
    int shared_scale;
    int scroll_px;
    int hovered_point;
    int hovered_strip;
    U32 shared_max_lines;
    U32 hero_max_lines;
    U32 total_at[PROJECT_HISTORY_MAX];
    U32 own_at[PROJECT_HISTORY_MAX];
    U32 dep_at[PROJECT_HISTORY_MAX];
    GraphStrip strips[GRAPH_MAX_STRIPS];
} GraphDrawData;

static GraphDrawData g_graph;
static U64 g_graph_cache_rev;
static U64 g_graph_cache_prefs_rev;
static int g_graph_cache_filter = -1;

static U64 graph_hash_cstr(const char *s) {
    U64 h = 14695981039346656037ULL;
    if (!s) return h;
    for (const U8 *p = (const U8 *)s; *p; ++p) {
        h ^= (U64)*p;
        h *= 1099511628211ULL;
    }
    return h;
}

static int graph_cstr_eq(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (*a != *b) return 0;
        a++;
        b++;
    }
    return *a == *b;
}

static int graph_is_hidden_in_treemap(const ProjectView *view, const char *series_name) {
    if (!view || !series_name || !series_name[0]) return 0;
    int count = Clamp(0, view->prefs.hidden_count, PROJECT_HIDDEN_MAX);
    for (int i = 0; i < count; ++i) {
        const char *hp = view->prefs.hidden_paths[i];
        if (!hp || !hp[0]) continue;
        U64 hlen = cstring8_length(hp);
        while (hlen > 0 && hp[hlen - 1] == '/') hlen--;
        if (hlen == 0) continue;
        U64 slen = cstring8_length(series_name);
        if (slen == hlen) {
            int same = 1;
            for (U64 k = 0; k < hlen; ++k) {
                if (series_name[k] != hp[k]) { same = 0; break; }
            }
            if (same) return 1;
        } else if (slen > hlen && series_name[hlen] == '/') {
            int same = 1;
            for (U64 k = 0; k < hlen; ++k) {
                if (series_name[k] != hp[k]) { same = 0; break; }
            }
            if (same) return 1;
        }
    }
    return 0;
}

static void graph_format_lines(U32 count, char out[24]) {
    StrBuf sb = sb_from_buf(out, 24);
    if (count >= 1000000u) {
        U32 m10 = (count + 50000u) / 100000u;
        sb_u64(&sb, m10 / 10u);
        sb_char(&sb, '.');
        sb_u64(&sb, m10 % 10u);
        sb_char(&sb, 'M');
    } else if (count >= 10000u) {
        U32 k10 = (count + 50u) / 100u;
        sb_u64(&sb, k10 / 10u);
        sb_char(&sb, '.');
        sb_u64(&sb, k10 % 10u);
        sb_char(&sb, 'k');
    } else if (count >= 1000u) {
        U32 k10 = (count + 50u) / 100u;
        sb_u64(&sb, k10 / 10u);
        sb_char(&sb, '.');
        sb_u64(&sb, k10 % 10u);
        sb_char(&sb, 'k');
    } else {
        sb_u64(&sb, count);
    }
}

/* Howard Hinnant civil-from-days conversion (no libc time.h needed in TCC plugin). */
static void graph_format_date(U32 unix_sec, char out[16]) {
    if (unix_sec == 0) {
        StrBuf sb = sb_from_buf(out, 16);
        sb_cstr(&sb, "unknown");
        return;
    }
    S64 z = (S64)(unix_sec / 86400u) + 719468;
    S64 era = (z >= 0 ? z : z - 146096) / 146097;
    U64 doe = (U64)(z - era * 146097);
    U64 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    S64 y = (S64)yoe + era * 400;
    U64 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    U64 mp = (5 * doy + 2) / 153;
    U64 d = doy - (153 * mp + 2) / 5 + 1;
    U64 m = mp < 10 ? mp + 3 : mp - 9;
    y += (m <= 2);

    StrBuf sb = sb_from_buf(out, 16);
    sb_s64(&sb, y);
    sb_char(&sb, '-');
    if (m < 10) sb_char(&sb, '0');
    sb_u64(&sb, m);
    sb_char(&sb, '-');
    if (d < 10) sb_char(&sb, '0');
    sb_u64(&sb, d);
}

/* Single-hue Oklab horizon ramp with rising brightness/chroma and subtle hue shift. */
static mu_Color graph_band_color(int band_index, int band_count, int is_dep) {
    F32 t = band_count > 1 ? (F32)band_index / (F32)(band_count - 1) : 1.0f;
    t = Clamp(0.0f, t, 1.0f);
    F32 l = 0.34f + 0.42f * t;
    F32 c = is_dep ? (0.058f + 0.088f * t) : (0.072f + 0.092f * t);
    /* Unified cool-blue hue family: own shifts 242 -> 214 deg, deps shift subtly to 272 -> 252 deg. */
    F32 hue_deg = is_dep ? (272.0f - 20.0f * t) : (242.0f - 28.0f * t);
    F32 hue_rad = hue_deg * 0.01745329252f;
    return oklch_to_srgb(l, c, hue_rad, 255);
}

static void graph_rebuild_strips(const ProjectView *view, int filter_mode) {
    g_graph.view = view;
    g_graph.point_count = Clamp(0, view ? view->history_count : 0, PROJECT_HISTORY_MAX);
    g_graph.total_commits = view ? view->history_total_commits : 0;
    g_graph.strip_count = 0;
    g_graph.filter_mode = filter_mode;
    g_graph.shared_max_lines = 1;
    g_graph.hero_max_lines = 1;

    if (!view || !view->history_available || g_graph.point_count <= 0) return;

    int pc = g_graph.point_count;
    int sc = Clamp(0, view->history_series_count, PROJECT_HISTORY_SERIES_MAX);

    for (int p = 0; p < pc; ++p) {
        g_graph.own_at[p] = 0;
        g_graph.dep_at[p] = 0;
        g_graph.total_at[p] = 0;
    }

    U8 effective_dep[PROJECT_HISTORY_SERIES_MAX];
    U8 hidden_dir[PROJECT_HISTORY_SERIES_MAX];
    for (int s = 0; s < sc; ++s) {
        int hid = graph_is_hidden_in_treemap(view, view->history_series[s].name);
        hidden_dir[s] = (U8)hid;
        effective_dep[s] = (U8)(view->history_series[s].is_dep || hid);
        for (int p = 0; p < pc; ++p) {
            U32 v = view->history_series[s].lines[p];
            if (effective_dep[s]) g_graph.dep_at[p] += v;
            else g_graph.own_at[p] += v;
        }
    }
    for (int p = 0; p < pc; ++p) {
        g_graph.total_at[p] = g_graph.own_at[p] + g_graph.dep_at[p];
        if (sc == 0) {
            g_graph.total_at[p] = view->history_points[p].total_lines;
            g_graph.own_at[p] = view->history_points[p].own_lines;
            g_graph.dep_at[p] = view->history_points[p].dep_lines;
        }
    }

    /* Strip 0 (Hero): Total / Own code / Dependencies depending on active filter. */
    GraphStrip *hero = &g_graph.strips[g_graph.strip_count++];
    MemoryZero(hero, sizeof(*hero));
    hero->is_hero = 1;
    hero->is_dep = (U8)(filter_mode == 2);
    {
        StrBuf sb = sb_from_buf(hero->label, sizeof(hero->label));
        if (filter_mode == 0) sb_cstr(&sb, "Total codebase");
        else if (filter_mode == 1) sb_cstr(&sb, "Own code");
        else sb_cstr(&sb, "Dependencies");
    }
    for (int p = 0; p < pc; ++p) {
        U32 val = (filter_mode == 0) ? g_graph.total_at[p]
                : (filter_mode == 1) ? g_graph.own_at[p]
                                     : g_graph.dep_at[p];
        hero->lines[p] = val;
        if (val > hero->max_lines) hero->max_lines = val;
    }
    hero->current_lines = hero->lines[pc - 1];
    g_graph.hero_max_lines = Max(1u, hero->max_lines);

    /* In All mode, add an Own-code aggregate strip right under Total for instant comparison. */
    if (filter_mode == 0) {
        GraphStrip *own_s = &g_graph.strips[g_graph.strip_count++];
        MemoryZero(own_s, sizeof(*own_s));
        StrBuf sb = sb_from_buf(own_s->label, sizeof(own_s->label));
        sb_cstr(&sb, "Own code (all)");
        for (int p = 0; p < pc; ++p) {
            own_s->lines[p] = g_graph.own_at[p];
            if (own_s->lines[p] > own_s->max_lines) own_s->max_lines = own_s->lines[p];
        }
        own_s->current_lines = own_s->lines[pc - 1];
        if (own_s->max_lines > g_graph.shared_max_lines) g_graph.shared_max_lines = own_s->max_lines;
    }

    /* Small-multiples per directory / dependency series. */
    for (int s = 0; s < sc && g_graph.strip_count < GRAPH_MAX_STRIPS; ++s) {
        int is_dep = effective_dep[s];
        if (filter_mode == 1 && is_dep) continue;
        if (filter_mode == 2 && !is_dep) continue;
        const ProjectHistorySeries *src = &view->history_series[s];
        if (src->max_lines == 0) continue;

        GraphStrip *dst = &g_graph.strips[g_graph.strip_count++];
        MemoryZero(dst, sizeof(*dst));
        StrBuf sb = sb_from_buf(dst->label, sizeof(dst->label));
        sb_cstr(&sb, src->name);
        dst->is_dep = (U8)is_dep;
        dst->is_hidden_dir = hidden_dir[s];
        dst->max_lines = src->max_lines;
        dst->current_lines = src->current_lines;
        for (int p = 0; p < pc; ++p) dst->lines[p] = src->lines[p];
        if (dst->max_lines > g_graph.shared_max_lines) g_graph.shared_max_lines = dst->max_lines;
    }
}

static F32 graph_point_x_fraction(const GraphDrawData *ctx, int idx) {
    if (!ctx || ctx->point_count <= 1) return 0.0f;
    if (ctx->x_mode == 0 || !ctx->view) {
        return (F32)idx / (F32)(ctx->point_count - 1);
    }
    U32 t0 = ctx->view->history_points[0].timestamp;
    U32 t1 = ctx->view->history_points[ctx->point_count - 1].timestamp;
    if (t1 <= t0) return (F32)idx / (F32)(ctx->point_count - 1);
    U32 ti = ctx->view->history_points[idx].timestamp;
    if (ti <= t0) return 0.0f;
    if (ti >= t1) return 1.0f;
    return (F32)(ti - t0) / (F32)(t1 - t0);
}

static int graph_find_nearest_point(const GraphDrawData *ctx, F32 frac) {
    if (!ctx || ctx->point_count <= 1) return 0;
    frac = Clamp(0.0f, frac, 1.0f);
    if (ctx->x_mode == 0) {
        int idx = (int)(frac * (F32)(ctx->point_count - 1) + 0.5f);
        return Clamp(0, idx, ctx->point_count - 1);
    }
    int best = 0;
    F32 best_d = 2.0f;
    for (int i = 0; i < ctx->point_count; ++i) {
        F32 fx = graph_point_x_fraction(ctx, i);
        F32 d = fx >= frac ? (fx - frac) : (frac - fx);
        if (d < best_d) { best_d = d; best = i; }
    }
    return best;
}

static F32 graph_sample_value(const GraphDrawData *ctx, const GraphStrip *strip, F32 frac) {
    int pc = ctx->point_count;
    if (pc <= 0) return 0.0f;
    if (pc == 1) return (F32)strip->lines[0];
    frac = Clamp(0.0f, frac, 1.0f);
    if (ctx->x_mode == 0) {
        F32 pos = frac * (F32)(pc - 1);
        int i0 = Clamp(0, (int)pos, pc - 1);
        int i1 = Min(pc - 1, i0 + 1);
        F32 a = pos - (F32)i0;
        return (F32)strip->lines[i0] * (1.0f - a) + (F32)strip->lines[i1] * a;
    }
    /* Iterative binary search over non-decreasing timestamps. */
    U32 t0 = ctx->view->history_points[0].timestamp;
    U32 t1 = ctx->view->history_points[pc - 1].timestamp;
    if (t1 <= t0) {
        int idx = Clamp(0, (int)(frac * (F32)(pc - 1) + 0.5f), pc - 1);
        return (F32)strip->lines[idx];
    }
    F32 target_t = (F32)t0 + frac * (F32)(t1 - t0);
    int lo = 0, hi = pc - 1;
    while (lo + 1 < hi) {
        int mid = lo + (hi - lo) / 2;
        if ((F32)ctx->view->history_points[mid].timestamp <= target_t) lo = mid;
        else hi = mid;
    }
    F32 a0 = (F32)ctx->view->history_points[lo].timestamp;
    F32 a1 = (F32)ctx->view->history_points[hi].timestamp;
    if (a1 <= a0) return (F32)strip->lines[hi];
    F32 alpha = Clamp(0.0f, (target_t - a0) / (a1 - a0), 1.0f);
    return (F32)strip->lines[lo] * (1.0f - alpha) + (F32)strip->lines[hi] * alpha;
}

static void graph_fit_label(App *app, const char *src, F32 max_w, char *out, int cap) {
    out[0] = '\0';
    if (!src || !src[0] || cap < 5) return;
    int len = (int)cstring8_length(src);
    if (len >= cap) len = cap - 1;
    F32 fpx = app->text.size > 0.0f ? app->text.size : 14.0f;
    F32 full_w = (app->host && app->host->measure_text)
                 ? app->host->measure_text(0, fpx, src, len)
                 : (F32)len * fpx * 0.54f;
    if (full_w <= max_w) {
        MemoryMove(out, src, (U64)len);
        out[len] = '\0';
        return;
    }
    const char *ell = "\xe2\x80\xa6";
    F32 ew = (app->host && app->host->measure_text) ? app->host->measure_text(0, fpx, ell, 3) : 10.0f;
    F32 avail = max_w - ew;
    if (avail <= 4.0f) return;
    int fit = len;
    while (fit > 0) {
        fit--;
        while (fit > 0 && ((U8)src[fit] & 0xc0) == 0x80) fit--;
        F32 w = (app->host && app->host->measure_text)
                ? app->host->measure_text(0, fpx, src, fit)
                : (F32)fit * fpx * 0.54f;
        if (w <= avail) break;
    }
    int cp = Min(fit, cap - 4);
    if (cp > 0) MemoryMove(out, src, (U64)cp);
    out[cp + 0] = '\xe2';
    out[cp + 1] = '\x80';
    out[cp + 2] = '\xa6';
    out[cp + 3] = '\0';
}

static void graph_draw_canvas(App *app, mu_Rect bounds, void *data) {
    const GraphDrawData *ctx = (const GraphDrawData *)data;
    if (!ctx || bounds.w < 60 || bounds.h < 40) return;

    mu_Color well_bg   = (mu_Color){14, 17, 22, 255};
    mu_Color strip_bg  = (mu_Color){18, 22, 29, 255};
    mu_Color strip_hov = (mu_Color){24, 30, 40, 255};
    mu_Color hair_col  = (mu_Color){34, 41, 53, 255};
    mu_Color muted_fg  = (mu_Color){148, 160, 178, 255};
    mu_Color dim_fg    = (mu_Color){98, 110, 128, 255};
    mu_Color light_fg  = (mu_Color){228, 234, 242, 255};

    app_rect(app, (F32)bounds.x, (F32)bounds.y, (F32)bounds.w, (F32)bounds.h, well_bg);

    const ProjectView *v = ctx->view;
    if (!v || !v->git_available) {
        app_text(app, (F32)(bounds.x + 14), (F32)(bounds.y + 16), bounds, muted_fg, 0,
                 "Git repository required for commit-size history");
        return;
    }
    if (v->history_scanning && !v->history_available) {
        app_text(app, (F32)(bounds.x + 14), (F32)(bounds.y + 16), bounds, muted_fg, 0,
                 "Scanning commit history (--first-parent --numstat)\xe2\x80\xa6");
        return;
    }
    if (!v->history_available || ctx->point_count <= 0 || ctx->strip_count <= 0) {
        app_text(app, (F32)(bounds.x + 14), (F32)(bounds.y + 16), bounds, muted_fg, 0,
                 "No commit size history available");
        return;
    }

    int label_w = Clamp(112, bounds.w / 4, 176);
    int val_w = 56;
    int pad_x = 10;
    int plot_x = bounds.x + pad_x + label_w;
    int plot_w = Max(40, bounds.w - pad_x * 2 - label_w - val_w - 6);
    int val_x = plot_x + plot_w + 8;

    int bands = Clamp(3, ctx->bands, 4);
    mu_Color own_band[4];
    mu_Color dep_band[4];
    for (int b = 0; b < bands; ++b) {
        own_band[b] = graph_band_color(b, bands, 0);
        dep_band[b] = graph_band_color(b, bands, 1);
    }

    int slices = Min(plot_w / 2, 200);
    if (slices < 16) slices = Max(1, plot_w / 2);

    /* Compute per-strip vertical positions (Hero strip 64px, small multiples 36px). */
    int strip_y[GRAPH_MAX_STRIPS];
    int strip_h[GRAPH_MAX_STRIPS];
    int cursor_y = bounds.y + 8 - ctx->scroll_px;
    for (int s = 0; s < ctx->strip_count; ++s) {
        strip_y[s] = cursor_y;
        strip_h[s] = ctx->strips[s].is_hero ? 64 : 36;
        cursor_y += strip_h[s] + (ctx->strips[s].is_hero ? 10 : 5);
    }

    /* Pass 1: ALL batched solid rects (strip backgrounds, horizon bands, hairlines, crosshair). */
    for (int s = 0; s < ctx->strip_count; ++s) {
        int sy = strip_y[s];
        int sh = strip_h[s];
        if (sy + sh < bounds.y || sy > bounds.y + bounds.h) continue;

        const GraphStrip *st = &ctx->strips[s];
        int is_hov = (s == ctx->hovered_strip);
        app_rect(app, (F32)(bounds.x + 4), (F32)sy, (F32)(bounds.w - 8), (F32)sh,
                 is_hov ? strip_hov : strip_bg);

        U32 denom = st->is_hero ? ctx->hero_max_lines
                  : (ctx->shared_scale ? ctx->shared_max_lines : Max(1u, st->max_lines));
        if (denom < 1u) denom = 1u;
        const mu_Color *palette = st->is_dep ? dep_band : own_band;

        for (int i = 0; i < slices; ++i) {
            int x0 = plot_x + (i * plot_w) / slices;
            int x1 = plot_x + ((i + 1) * plot_w) / slices;
            int sw = Max(1, x1 - x0);
            F32 frac = slices > 1 ? ((F32)i + 0.5f) / (F32)slices : 0.0f;
            F32 val = graph_sample_value(ctx, st, frac);
            if (val <= 0.0f) continue;

            F32 v_norm = Clamp(0.0f, val / (F32)denom, 1.0f);
            F32 scaled = v_norm * (F32)bands;
            int full_band = (int)scaled;
            if (full_band > bands) full_band = bands;

            if (full_band >= 1) {
                app_rect(app, (F32)x0, (F32)sy, (F32)sw, (F32)sh, palette[full_band - 1]);
            }
            if (full_band < bands) {
                F32 frac_h = scaled - (F32)full_band;
                F32 bar_h = frac_h * (F32)sh;
                if (bar_h >= 0.75f) {
                    app_rect(app, (F32)x0, (F32)sy + (F32)sh - bar_h, (F32)sw, bar_h, palette[full_band]);
                }
            }
        }

        /* Crisp baseline hairline along each strip bottom. */
        app_rect(app, (F32)plot_x, (F32)(sy + sh - 1), (F32)plot_w, 1.0f, hair_col);
        if (st->is_hero) {
            app_rect(app, (F32)(bounds.x + 8), (F32)(sy + sh + 4), (F32)(bounds.w - 16), 1.0f, hair_col);
        }
    }

    /* Linked vertical hover crosshair across all visible strips. */
    if (ctx->hovered_point >= 0 && ctx->hovered_point < ctx->point_count) {
        F32 hx_frac = graph_point_x_fraction(ctx, ctx->hovered_point);
        F32 hx = (F32)plot_x + hx_frac * (F32)Max(1, plot_w - 1);
        app_rect(app, hx, (F32)bounds.y, 1.0f, (F32)bounds.h, (mu_Color){240, 246, 255, 190});
    }

    /* Pass 2: direct Tufte labels and live values (clipped strictly to canvas bounds). */
    int active_pt = (ctx->hovered_point >= 0 && ctx->hovered_point < ctx->point_count)
                    ? ctx->hovered_point : (ctx->point_count - 1);
    int th = (int)((app->text.size > 0.0f ? app->text.size : 14.0f) * 1.16f + 0.5f);

    for (int s = 0; s < ctx->strip_count; ++s) {
        int sy = strip_y[s];
        int sh = strip_h[s];
        if (sy + sh < bounds.y || sy > bounds.y + bounds.h) continue;

        const GraphStrip *st = &ctx->strips[s];
        int ty = sy + Max(0, (sh - th) / 2);
        char fitted[56];
        F32 max_lbl_w = (F32)(label_w - 10);
        graph_fit_label(app, st->label, max_lbl_w, fitted, (int)sizeof(fitted));

        mu_Color lcol = st->is_hero ? light_fg : (st->is_dep ? (mu_Color){168, 174, 214, 255} : muted_fg);
        U32 lflags = st->is_hero ? UI_BOLD : 0;
        if (st->is_hero && sh >= 48) {
            int y0 = sy + 12;
            int y1 = sy + 34;
            app_text(app, (F32)(bounds.x + pad_x), (F32)y0, bounds, lcol, lflags, "%s", fitted);
            char peak_s[24];
            graph_format_lines(st->max_lines, peak_s);
            app_text(app, (F32)(bounds.x + pad_x), (F32)y1, bounds, dim_fg, 0, "peak %s ln", peak_s);
        } else {
            app_text(app, (F32)(bounds.x + pad_x), (F32)ty, bounds, lcol, lflags, "%s", fitted);
        }

        char val_s[24];
        graph_format_lines(st->lines[active_pt], val_s);
        mu_Color vcol = (ctx->hovered_point >= 0) ? light_fg : muted_fg;
        app_text(app, (F32)val_x, (F32)ty, bounds, vcol, UI_MONO, "%s", val_s);
    }
}

static void graph_draw_band_key(App *app, mu_Rect b, void *data) {
    (void)data;
    int bands = Clamp(3, g_graph.bands, 4);
    int is_dep = (g_graph.filter_mode == 2);
    int chip_w = Max(8, (b.w - (bands - 1) * 2) / bands);
    for (int i = 0; i < bands; ++i) {
        mu_Color c = graph_band_color(i, bands, is_dep);
        app_rect(app, (F32)(b.x + i * (chip_w + 2)), (F32)(b.y + 4),
                 (F32)chip_w, (F32)Max(8, b.h - 8), c);
    }
}

void plugin_setup(AppState *state, const HostAPI *host) {
    (void)host;
    if (!state) return;
    state->filter_mode = 0;
    state->preview_filter = 0;
    state->hide_deps = 0;
    state->x_mode = 0;
    state->bands = 4;
    state->shared_scale = 1;
    state->scroll_px = 0;
    state->hovered_point = -1;
    state->requested_root_hash = 0;
}

void plugin_draw_pane(AppState *state, App *app, S32 x, S32 y, S32 w, S32 h, S32 hovered, S32 locked) {
    if (!state || !app) return;
    if (state->bands != 3 && state->bands != 4) state->bands = 4;
    state->filter_mode = Clamp(0, state->filter_mode, 2);

    const ProjectAPI *api = (app->host && app->host->project) ? app->host->project : NULL;
    const ProjectView *v = api ? api->view : NULL;

    /* Trigger on-demand async commit-size history scan once per opened repo. */
    if (v && v->root[0] && v->git_available && api && api->request) {
        U64 rhash = graph_hash_cstr(v->root);
        if (!v->history_available && !v->history_scanning && state->requested_root_hash != rhash) {
            state->requested_root_hash = rhash;
            api->request("history");
        }
    }

    mu_Color panel_bg = (mu_Color){22, 26, 33, 255};
    mu_Color edge_bg  = (mu_Color){46, 54, 68, 255};
    mu_Color act_bg   = (mu_Color){42, 82, 134, 255};
    mu_Color muted_fg = (mu_Color){148, 160, 178, 255};
    mu_Color dim_fg   = (mu_Color){98, 110, 128, 255};
    mu_Color light_fg = (mu_Color){228, 234, 242, 255};

    UIWidget *root = ui_column(app, "gr_root");
    root->width = ui_fill();
    root->height = ui_fill();
    root->padding = 6;
    root->gap = 6;
    root->flags |= UI_DRAW_BACKGROUND;
    root->background = panel_bg;
    ui_begin(app, root);

    /* 1. Compact control toolbar: Filter dropdown + Hide deps toggle + X-axis + Bands + Scale. */
    UIWidget *bar = ui_row(app, "gr_bar");
    bar->width = ui_fill();
    bar->height = ui_px(26);
    bar->gap = 6;
    ui_begin(app, bar);

    S32 live_filter = state->filter_mode;
    UIWidget *fdd = ui_dropdown(app, "gr_filter", &state->filter_mode, &live_filter,
                                GRAPH_FILTER_LABELS, 3);
    fdd->width = ui_px(w >= 460 ? 148.0f : 118.0f);
    fdd->height = ui_px(24);
    fdd->padding = 8;
    fdd->flags |= UI_DRAW_BACKGROUND;
    fdd->background = edge_bg;
    fdd->color = light_fg;
    fdd->tooltip = "Filter codebase horizon graph\nHover options for live preview";
    if (locked) fdd->flags |= UI_DISABLED;
    if (ui_signal(app, fdd).changed) {
        state->hide_deps = (state->filter_mode == 1) ? 1 : 0;
    }
    state->preview_filter = Clamp(0, live_filter, 2);

    /* Direct Hide-deps checkbox button for 1-click toggle to own code only. */
    B32 hide_val = (state->filter_mode == 1) ? 1 : 0;
    UIWidget *hchk = ui_checkbox(app, "gr_hide_deps", &hide_val, "Hide deps");
    hchk->height = ui_px(24);
    hchk->padding = 4;
    hchk->color = light_fg;
    hchk->tooltip = "Hide standard dependency folders (third_party/, vendor/, ...) and Treemap-hidden folders";
    if (locked) hchk->flags |= UI_DISABLED;
    if (ui_signal(app, hchk).changed) {
        undo_push(app, &state->filter_mode, sizeof(state->filter_mode));
        state->hide_deps = hide_val ? 1 : 0;
        state->filter_mode = hide_val ? 1 : 0;
        state->preview_filter = state->filter_mode;
        undo_commit(app);
    }

    UIWidget *xbtn = ui_button(app, "gr_xmode", state->x_mode ? "By time" : "By commit");
    xbtn->width = ui_px(76);
    xbtn->height = ui_px(24);
    xbtn->padding = 6;
    xbtn->flags |= UI_DRAW_BACKGROUND | UI_RAISED;
    xbtn->background = state->x_mode ? act_bg : edge_bg;
    xbtn->color = light_fg;
    xbtn->tooltip = "Toggle X-axis between even commit spacing and proportional calendar time";
    if (locked) xbtn->flags |= UI_DISABLED;
    if (!locked && ui_clicked(app, xbtn)) {
        undo_push(app, &state->x_mode, sizeof(state->x_mode));
        state->x_mode = !state->x_mode;
        undo_commit(app);
    }

    if (w >= 430) {
        UIWidget *bbtn = ui_button(app, "gr_bands", state->bands == 4 ? "4 bands" : "3 bands");
        bbtn->width = ui_px(64);
        bbtn->height = ui_px(24);
        bbtn->padding = 6;
        bbtn->flags |= UI_DRAW_BACKGROUND | UI_RAISED;
        bbtn->background = edge_bg;
        bbtn->color = light_fg;
        bbtn->tooltip = "Number of folded brightness bands in each horizon strip";
        if (locked) bbtn->flags |= UI_DISABLED;
        if (!locked && ui_clicked(app, bbtn)) {
            undo_push(app, &state->bands, sizeof(state->bands));
            state->bands = (state->bands == 4) ? 3 : 4;
            undo_commit(app);
        }
    }

    if (w >= 520) {
        UIWidget *sbtn = ui_button(app, "gr_scale", state->shared_scale ? "Shared scale" : "Auto scale");
        sbtn->width = ui_px(96);
        sbtn->height = ui_px(24);
        sbtn->padding = 6;
        sbtn->flags |= UI_DRAW_BACKGROUND | UI_RAISED;
        sbtn->background = state->shared_scale ? act_bg : edge_bg;
        sbtn->color = light_fg;
        sbtn->tooltip = "Shared scale compares strip magnitudes honestly; Auto zooms each strip independently";
        if (locked) sbtn->flags |= UI_DISABLED;
        if (!locked && ui_clicked(app, sbtn)) {
            undo_push(app, &state->shared_scale, sizeof(state->shared_scale));
            state->shared_scale = !state->shared_scale;
            undo_commit(app);
        }
    }

    UIWidget *sp = ui_label(app, "gr_sp", "");
    sp->width = ui_fill();
    sp->height = ui_px(24);

    if (w >= 590) {
        UIWidget *bkey = ui_column(app, "gr_bkey");
        bkey->width = ui_px(46);
        bkey->height = ui_px(24);
        bkey->custom_draw = graph_draw_band_key;
        bkey->tooltip = "Horizon band brightness scale (low -> high)";
    }

    ui_end(app);

    /* Rebuild strips when history revision, prefs (Treemap hidden dirs), or live filter changes. */
    U64 hrev = v ? v->history_revision : 0;
    U64 prev = v ? v->prefs_revision : 0;
    int eff_filter = state->preview_filter;
    if (g_graph_cache_rev != hrev || g_graph_cache_prefs_rev != prev || g_graph_cache_filter != eff_filter) {
        graph_rebuild_strips(v, eff_filter);
        g_graph_cache_rev = hrev;
        g_graph_cache_prefs_rev = prev;
        g_graph_cache_filter = eff_filter;
    }

    int canvas_y = y + 6 + 26 + 6;
    int footer_h = 22;
    int canvas_h = Max(40, h - 12 - 26 - 6 - footer_h - 6);
    int content_h = 16;
    for (int s = 0; s < g_graph.strip_count; ++s) {
        content_h += g_graph.strips[s].is_hero ? 74 : 41;
    }
    int max_scroll = Max(0, content_h - canvas_h);
    if (!locked && hovered && app->input.wheel_y != 0.0f) {
        state->scroll_px -= (int)(app->input.wheel_y * 42.0f);
    }
    state->scroll_px = Clamp(0, state->scroll_px, max_scroll);

    /* Interactive hover scrub across linked horizon strips. */
    int hover_pt = -1;
    int hover_strip = -1;
    if (!locked && hovered && g_graph.point_count > 0 && g_graph.strip_count > 0) {
        int mx = (int)app->input.mouse_x;
        int my = (int)app->input.mouse_y;
        int canvas_x = x + 6;
        int canvas_w = Max(60, w - 12);
        if (mx >= canvas_x && mx < canvas_x + canvas_w && my >= canvas_y && my < canvas_y + canvas_h) {
            int label_w = Clamp(112, canvas_w / 4, 176);
            int val_w = 56;
            int plot_x = canvas_x + 10 + label_w;
            int plot_w = Max(40, canvas_w - 20 - label_w - val_w - 6);
            if (mx >= plot_x && mx < plot_x + plot_w) {
                F32 frac = (F32)(mx - plot_x) / (F32)Max(1, plot_w - 1);
                hover_pt = graph_find_nearest_point(&g_graph, frac);
            }
            int cy = canvas_y + 8 - state->scroll_px;
            for (int s = 0; s < g_graph.strip_count; ++s) {
                int sh = g_graph.strips[s].is_hero ? 64 : 36;
                if (my >= cy && my < cy + sh) { hover_strip = s; break; }
                cy += sh + (g_graph.strips[s].is_hero ? 10 : 5);
            }
        }
    }
    state->hovered_point = hover_pt;

    g_graph.x_mode = state->x_mode;
    g_graph.bands = state->bands;
    g_graph.shared_scale = state->shared_scale;
    g_graph.scroll_px = state->scroll_px;
    g_graph.hovered_point = hover_pt;
    g_graph.hovered_strip = hover_strip;

    /* 2. Main horizon small-multiples canvas. */
    UIWidget *canvas = ui_column(app, "gr_canvas");
    canvas->width = ui_fill();
    canvas->height = ui_fill();
    canvas->flags |= UI_INTERACTIVE;
    canvas->custom_draw = graph_draw_canvas;
    canvas->draw_data = &g_graph;

    /* 3. Quantitative hover/summary footer readout. */
    char foot_buf[256];
    StrBuf fb = sb_from_buf(foot_buf, sizeof(foot_buf));
    if (v && v->history_available && g_graph.point_count > 0) {
        int idx = (hover_pt >= 0 && hover_pt < g_graph.point_count) ? hover_pt : (g_graph.point_count - 1);
        const ProjectHistoryPoint *pt = &v->history_points[idx];
        char date_s[16], tot_s[24], own_s[24], dep_s[24];
        graph_format_date(pt->timestamp, date_s);
        graph_format_lines(g_graph.total_at[idx], tot_s);
        graph_format_lines(g_graph.own_at[idx], own_s);
        graph_format_lines(g_graph.dep_at[idx], dep_s);
        if (hover_pt >= 0) {
            sb_cstr(&fb, pt->hash[0] ? pt->hash : "commit");
            sb_cstr(&fb, "  \xc2\xb7  ");
            sb_cstr(&fb, date_s);
            sb_cstr(&fb, "  \xc2\xb7  Own ");
            sb_cstr(&fb, own_s);
            sb_cstr(&fb, " / Deps ");
            sb_cstr(&fb, dep_s);
            sb_cstr(&fb, "  (+");
            sb_u64(&fb, pt->added_lines);
            sb_cstr(&fb, "/-");
            sb_u64(&fb, pt->deleted_lines);
            sb_cstr(&fb, ")  ");
            sb_cstr(&fb, pt->subject);
        } else {
            sb_u64(&fb, (U64)g_graph.total_commits);
            sb_cstr(&fb, " commits  \xc2\xb7  Total ");
            sb_cstr(&fb, tot_s);
            sb_cstr(&fb, " ln (Own ");
            sb_cstr(&fb, own_s);
            sb_cstr(&fb, ", Deps ");
            sb_cstr(&fb, dep_s);
            sb_cstr(&fb, ")  \xc2\xb7  Hover graph to scrub commits");
        }
    } else if (v && v->history_scanning) {
        sb_cstr(&fb, "Scanning git commit history\xe2\x80\xa6");
    } else {
        sb_cstr(&fb, "Open a Git repository to inspect codebase size over time");
    }

    UIWidget *footer = ui_label(app, "gr_foot", "%s", foot_buf);
    footer->width = ui_fill();
    footer->height = ui_px((F32)footer_h);
    footer->flags |= UI_ELLIPSIS;
    footer->color = (hover_pt >= 0) ? light_fg : dim_fg;

    ui_end(app);
}
