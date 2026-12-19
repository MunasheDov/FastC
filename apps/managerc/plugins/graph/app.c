#include "fastc.h"
#include "project_view.h"
#include "oklab.h"
#include "app_state.h"

/* Tufte Codebase History Graph plugin:
 * Visualizes codebase size over git commits with three live-preview chart styles:
 *   0. Horizon  - folded single-hue brightness bands (small multiples)
 *   1. Linear   - unwrapped proportional filled area strips (small multiples)
 *   2. Layered  - stacked proportional hill graph (own code layered with libraries)
 * Zero recursion, zero allocations, batched solid-rect rendering.
 */

enum {
    GRAPH_STYLE_HORIZON = 0,
    GRAPH_STYLE_LINEAR  = 1,
    GRAPH_STYLE_LAYERED = 2,
    GRAPH_STYLE_COUNT   = 3,
};

static const char *const GRAPH_STYLE_LABELS[GRAPH_STYLE_COUNT] = {
    "Horizon",
    "Linear",
    "Layered",
};

static const char *const GRAPH_FILTER_LABELS[3] = {
    "All (Own + Deps)",
    "Own code only",
    "Deps only",
};

enum {
    GRAPH_MAX_STRIPS = PROJECT_HISTORY_SERIES_MAX + 2,
    GRAPH_MAX_LAYERS = PROJECT_HISTORY_SERIES_MAX + 1,
};

typedef struct {
    char label[56];
    u8   is_dep;
    u8   is_hero;
    u8   is_hidden_dir;
    u8   pad;
    u32  max_lines;
    u32  current_lines;
    u32  lines[PROJECT_HISTORY_MAX];
} GraphStrip;

typedef struct {
    const ProjectView *view;
    int point_count;
    int total_commits;
    int strip_count;
    int layer_count;
    int style_mode;
    int filter_mode;
    int x_mode;
    int bands;
    int shared_scale;
    int scroll_px;
    int hovered_point;
    int hovered_strip;
    u32 shared_max_lines;
    u32 hero_max_lines;
    u32 layered_max_lines;
    u32 mono_ts[PROJECT_HISTORY_MAX];
    u32 total_at[PROJECT_HISTORY_MAX];
    u32 own_at[PROJECT_HISTORY_MAX];
    u32 dep_at[PROJECT_HISTORY_MAX];
    GraphStrip strips[GRAPH_MAX_STRIPS];
    GraphStrip layers[GRAPH_MAX_LAYERS];
} GraphDrawData;

static GraphDrawData g_graph;
static u64 g_graph_cache_rev;
static u64 g_graph_cache_prefs_rev;
static int g_graph_cache_filter = -1;
static u64 g_requested_root_hash;

static int graph_is_hidden_in_treemap(const ProjectView *view, const char *series_name) {
    if (!view || !series_name || !series_name[0]) return 0;
    s8 name = s8_from_cstr(series_name);
    int count = Clamp(0, view->prefs.hidden_count, PROJECT_HIDDEN_MAX);
    for (int i = 0; i < count; ++i) {
        s8 hp = s8_from_cstr(view->prefs.hidden_paths[i]);
        while (hp.len > 0 && hp.data[hp.len - 1] == '/') hp.len--;
        if (hp.len == 0) continue;
        if (s8_eq(name, hp)) return 1;
        if (name.len > hp.len && name.data[hp.len] == '/' && s8_starts_with(name, hp)) return 1;
    }
    return 0;
}

/* Unified single-hue Oklab ramp with lightness/chroma adaptation for dark and light themes. */
static DrawColor graph_band_color(int band_index, int band_count, int is_dep) {
    f32 t = band_count > 1 ? (f32)band_index / (f32)(band_count - 1) : 1.0f;
    t = Clamp(0.0f, t, 1.0f);
    b32 light = ui_theme()->is_light;
    f32 l = light ? (0.80f - 0.40f * t) : (0.34f + 0.42f * t);
    f32 c = is_dep
        ? (light ? (0.045f + 0.085f * t) : (0.058f + 0.088f * t))
        : (light ? (0.058f + 0.098f * t) : (0.072f + 0.092f * t));
    f32 hue_deg = is_dep ? (272.0f - 20.0f * t) : (242.0f - 28.0f * t);
    return oklch_to_srgb(l, c, hue_deg * 0.01745329252f, 255);
}

/* Layer color for stacked proportional hill graph: cohesive oceanic-slate ladder. */
static DrawColor graph_layer_color(int layer_idx, int layer_count, int is_dep, int is_edge) {
    f32 t = layer_count > 1 ? (f32)layer_idx / (f32)(layer_count - 1) : 0.0f;
    t = Clamp(0.0f, t, 1.0f);
    b32 light = ui_theme()->is_light;
    if (!is_dep) {
        /* Own code: rich cobalt-cerulean anchored at bottom. */
        f32 l = light
            ? ((is_edge ? 0.40f : 0.62f) - 0.14f * t)
            : ((is_edge ? 0.72f : 0.46f) + 0.14f * t);
        f32 c = light
            ? ((is_edge ? 0.135f : 0.110f) - 0.012f * t)
            : ((is_edge ? 0.135f : 0.105f) - 0.018f * t);
        f32 hue = 236.0f - 24.0f * t;
        return oklch_to_srgb(l, Max(0.04f, c), hue * 0.01745329252f, 255);
    }
    /* Libraries layered above own code: stepped indigo-slate to muted periwinkle-teal. */
    f32 l = light
        ? ((is_edge ? 0.50f : 0.74f) - 0.16f * t)
        : ((is_edge ? 0.64f : 0.34f) + 0.18f * t);
    f32 c = light
        ? ((is_edge ? 0.088f : 0.055f) + 0.022f * t)
        : ((is_edge ? 0.095f : 0.058f) + 0.025f * t);
    f32 hue = 266.0f - 18.0f * t;
    return oklch_to_srgb(l, c, hue * 0.01745329252f, 255);
}

static void graph_rebuild_data(const ProjectView *view, int filter_mode) {
    g_graph.view = view;
    g_graph.point_count = Clamp(0, view ? view->history_count : 0, PROJECT_HISTORY_MAX);
    g_graph.total_commits = view ? view->history_total_commits : 0;
    g_graph.strip_count = 0;
    g_graph.layer_count = 0;
    g_graph.filter_mode = filter_mode;
    g_graph.shared_max_lines = 1;
    g_graph.hero_max_lines = 1;
    g_graph.layered_max_lines = 1;

    if (!view || !view->history_available || g_graph.point_count <= 0) return;

    int pc = g_graph.point_count;
    int sc = Clamp(0, view->history_series_count, PROJECT_HISTORY_SERIES_MAX);

    /* Enforce non-decreasing timestamps for safe By-time interpolation across rebases. */
    for (int p = 0; p < pc; ++p) {
        u32 ts = view->history_points[p].timestamp;
        if (p > 0 && ts < g_graph.mono_ts[p - 1]) ts = g_graph.mono_ts[p - 1];
        g_graph.mono_ts[p] = ts;
        g_graph.own_at[p] = 0;
        g_graph.dep_at[p] = 0;
        g_graph.total_at[p] = 0;
    }

    u8 effective_dep[PROJECT_HISTORY_SERIES_MAX];
    u8 hidden_dir[PROJECT_HISTORY_SERIES_MAX];
    for (int s = 0; s < sc; ++s) {
        int hid = graph_is_hidden_in_treemap(view, view->history_series[s].name);
        hidden_dir[s] = (u8)hid;
        effective_dep[s] = (u8)(view->history_series[s].is_dep || hid);
        for (int p = 0; p < pc; ++p) {
            u32 v = view->history_series[s].lines[p];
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

    /* ---- Build small-multiples strips (Horizon & Linear modes) ---- */
    GraphStrip *hero = &g_graph.strips[g_graph.strip_count++];
    MemoryZero(hero, sizeof(*hero));
    hero->is_hero = 1;
    hero->is_dep = (u8)(filter_mode == 2);
    {
        StrBuf sb = sb_from_buf(hero->label, sizeof(hero->label));
        if (filter_mode == 0) sb_cstr(&sb, "Total codebase");
        else if (filter_mode == 1) sb_cstr(&sb, "Own code");
        else sb_cstr(&sb, "Dependencies");
    }
    for (int p = 0; p < pc; ++p) {
        u32 val = (filter_mode == 0) ? g_graph.total_at[p]
                : (filter_mode == 1) ? g_graph.own_at[p]
                                     : g_graph.dep_at[p];
        hero->lines[p] = val;
        if (val > hero->max_lines) hero->max_lines = val;
    }
    hero->current_lines = hero->lines[pc - 1];
    g_graph.hero_max_lines = Max(1u, hero->max_lines);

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
        dst->is_dep = (u8)is_dep;
        dst->is_hidden_dir = hidden_dir[s];
        dst->max_lines = src->max_lines;
        dst->current_lines = src->current_lines;
        for (int p = 0; p < pc; ++p) dst->lines[p] = src->lines[p];
        if (dst->max_lines > g_graph.shared_max_lines) g_graph.shared_max_lines = dst->max_lines;
    }

    /* ---- Build stacked proportional layers (Layered hill mode) ---- */
    if (filter_mode == 0) {
        /* Anchor Own code solidly on y=0 baseline so its growth is directly readable,
           then stack individual libraries above it. */
        GraphStrip *own_layer = &g_graph.layers[g_graph.layer_count++];
        MemoryZero(own_layer, sizeof(*own_layer));
        StrBuf sb = sb_from_buf(own_layer->label, sizeof(own_layer->label));
        sb_cstr(&sb, "Own code");
        own_layer->is_dep = 0;
        for (int p = 0; p < pc; ++p) {
            own_layer->lines[p] = g_graph.own_at[p];
            if (own_layer->lines[p] > own_layer->max_lines) own_layer->max_lines = own_layer->lines[p];
        }
        own_layer->current_lines = own_layer->lines[pc - 1];

        for (int s = 0; s < sc && g_graph.layer_count < GRAPH_MAX_LAYERS; ++s) {
            if (!effective_dep[s]) continue;
            const ProjectHistorySeries *src = &view->history_series[s];
            if (src->max_lines == 0) continue;
            GraphStrip *dst = &g_graph.layers[g_graph.layer_count++];
            MemoryZero(dst, sizeof(*dst));
            StrBuf lsb = sb_from_buf(dst->label, sizeof(dst->label));
            sb_cstr(&lsb, src->name);
            dst->is_dep = 1;
            dst->max_lines = src->max_lines;
            dst->current_lines = src->current_lines;
            for (int p = 0; p < pc; ++p) dst->lines[p] = src->lines[p];
        }
    } else {
        /* Own code only or Deps only: stack individual directories/libraries cleanly from y=0. */
        for (int s = 0; s < sc && g_graph.layer_count < GRAPH_MAX_LAYERS; ++s) {
            int is_dep = effective_dep[s];
            if (filter_mode == 1 && is_dep) continue;
            if (filter_mode == 2 && !is_dep) continue;
            const ProjectHistorySeries *src = &view->history_series[s];
            if (src->max_lines == 0) continue;
            GraphStrip *dst = &g_graph.layers[g_graph.layer_count++];
            MemoryZero(dst, sizeof(*dst));
            StrBuf lsb = sb_from_buf(dst->label, sizeof(dst->label));
            sb_cstr(&lsb, src->name);
            dst->is_dep = (u8)is_dep;
            dst->max_lines = src->max_lines;
            dst->current_lines = src->current_lines;
            for (int p = 0; p < pc; ++p) dst->lines[p] = src->lines[p];
        }
    }

    u32 max_stack = 1;
    for (int p = 0; p < pc; ++p) {
        u32 sum = 0;
        for (int l = 0; l < g_graph.layer_count; ++l) sum += g_graph.layers[l].lines[p];
        if (sum > max_stack) max_stack = sum;
    }
    g_graph.layered_max_lines = max_stack;
}

static f32 graph_point_x_fraction(const GraphDrawData *ctx, int idx) {
    if (!ctx || ctx->point_count <= 1) return 0.0f;
    if (ctx->x_mode == 0) {
        return (f32)idx / (f32)(ctx->point_count - 1);
    }
    u32 t0 = ctx->mono_ts[0];
    u32 t1 = ctx->mono_ts[ctx->point_count - 1];
    if (t1 <= t0) return (f32)idx / (f32)(ctx->point_count - 1);
    u32 ti = ctx->mono_ts[idx];
    if (ti <= t0) return 0.0f;
    if (ti >= t1) return 1.0f;
    return (f32)(ti - t0) / (f32)(t1 - t0);
}

static int graph_find_nearest_point(const GraphDrawData *ctx, f32 frac) {
    if (!ctx || ctx->point_count <= 1) return 0;
    frac = Clamp(0.0f, frac, 1.0f);
    if (ctx->x_mode == 0) {
        int idx = (int)(frac * (f32)(ctx->point_count - 1) + 0.5f);
        return Clamp(0, idx, ctx->point_count - 1);
    }
    int best = 0;
    f32 best_d = 2.0f;
    for (int i = 0; i < ctx->point_count; ++i) {
        f32 fx = graph_point_x_fraction(ctx, i);
        f32 d = fx >= frac ? (fx - frac) : (frac - fx);
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return best;
}

static f32 graph_sample_value(const GraphDrawData *ctx, const GraphStrip *strip, f32 frac) {
    int pc = ctx->point_count;
    if (pc <= 0) return 0.0f;
    if (pc == 1) return (f32)strip->lines[0];
    frac = Clamp(0.0f, frac, 1.0f);
    if (ctx->x_mode == 0) {
        f32 pos = frac * (f32)(pc - 1);
        int i0 = Clamp(0, (int)pos, pc - 1);
        int i1 = Min(pc - 1, i0 + 1);
        f32 a = pos - (f32)i0;
        return (f32)strip->lines[i0] * (1.0f - a) + (f32)strip->lines[i1] * a;
    }
    u32 t0 = ctx->mono_ts[0];
    u32 t1 = ctx->mono_ts[pc - 1];
    if (t1 <= t0) {
        int idx = Clamp(0, (int)(frac * (f32)(pc - 1) + 0.5f), pc - 1);
        return (f32)strip->lines[idx];
    }
    f32 target_t = (f32)t0 + frac * (f32)(t1 - t0);
    int lo = 0, hi = pc - 1;
    while (lo + 1 < hi) {
        int mid = lo + (hi - lo) / 2;
        if ((f32)ctx->mono_ts[mid] <= target_t) lo = mid;
        else hi = mid;
    }
    f32 a0 = (f32)ctx->mono_ts[lo];
    f32 a1 = (f32)ctx->mono_ts[hi];
    if (a1 <= a0) return (f32)strip->lines[hi];
    f32 alpha = Clamp(0.0f, (target_t - a0) / (a1 - a0), 1.0f);
    return (f32)strip->lines[lo] * (1.0f - alpha) + (f32)strip->lines[hi] * alpha;
}

/* Draw single full-height stacked proportional hill graph (Own code layered with libraries). */
static void graph_draw_layered(App *app, DrawRect bounds, const GraphDrawData *ctx) {
    const UITheme *theme = ui_theme();
    DrawColor axis_col  = theme->border;
    DrawColor grid_col  = theme->seam;
    DrawColor muted_fg  = theme->text_muted;
    DrawColor dim_fg    = theme->text_dim;
    DrawColor light_fg  = theme->text;

    int pad_left = 54;
    int right_label_w = bounds.w >= 480 ? Clamp(140, bounds.w / 4, 196) : 0;
    int pad_right = right_label_w > 0 ? (right_label_w + 12) : 14;
    int pad_top = 18;
    int pad_bottom = 26;
    int plot_x = bounds.x + pad_left;
    int plot_y = bounds.y + pad_top;
    int plot_w = Max(40, bounds.w - pad_left - pad_right);
    int plot_h = Max(40, bounds.h - pad_top - pad_bottom);

    int lc = ctx->layer_count;
    if (lc <= 0) return;

    u32 max_y = Max(1u, ctx->layered_max_lines);
    DrawColor fill_col[GRAPH_MAX_LAYERS];
    DrawColor edge_col[GRAPH_MAX_LAYERS];
    int own_n = 0, dep_n = 0;
    for (int l = 0; l < lc; ++l) {
        if (ctx->layers[l].is_dep) dep_n++;
        else own_n++;
    }
    int own_i = 0, dep_i = 0;
    for (int l = 0; l < lc; ++l) {
        if (ctx->layers[l].is_dep) {
            fill_col[l] = graph_layer_color(dep_i, Max(1, dep_n), 1, 0);
            edge_col[l] = graph_layer_color(dep_i, Max(1, dep_n), 1, 1);
            dep_i++;
        } else {
            fill_col[l] = graph_layer_color(own_i, Max(1, own_n), 0, 0);
            edge_col[l] = graph_layer_color(own_i, Max(1, own_n), 0, 1);
            own_i++;
        }
    }

    /* Pass 1: subtle horizontal Tufte guide hairlines, stacked vertical slices, axes, crosshair. */
    for (int g = 1; g <= 3; ++g) {
        int gy = plot_y + plot_h - (plot_h * g) / 4;
        app_rect(app, (f32)plot_x, (f32)gy, (f32)plot_w, 1.0f, grid_col);
    }

    int slices = Min(plot_w / 2, 220);
    if (slices < 16) slices = Max(1, plot_w / 2);

    for (int i = 0; i < slices; ++i) {
        int x0 = plot_x + (i * plot_w) / slices;
        int x1 = plot_x + ((i + 1) * plot_w) / slices;
        int sw = Max(1, x1 - x0);
        f32 frac = slices > 1 ? ((f32)i + 0.5f) / (f32)slices : 0.0f;

        f32 cum = 0.0f;
        f32 prev_y = (f32)(plot_y + plot_h);
        for (int l = 0; l < lc; ++l) {
            f32 val = graph_sample_value(ctx, &ctx->layers[l], frac);
            if (val <= 0.0f) continue;
            cum += val;
            f32 next_y = (f32)(plot_y + plot_h) - Clamp(0.0f, cum / (f32)max_y, 1.0f) * (f32)plot_h;
            f32 seg_h = prev_y - next_y;
            if (seg_h < 1.5f) {
                seg_h = 1.5f;
                next_y = Max((f32)plot_y, prev_y - seg_h);
            }
            app_rect(app, (f32)x0, next_y, (f32)sw, seg_h, fill_col[l]);
            if (seg_h >= 2.0f) {
                app_rect(app, (f32)x0, next_y, (f32)sw, 1.5f, edge_col[l]);
            }
            prev_y = next_y;
        }
    }

    /* Range-frame axes (left & bottom hairlines). */
    app_rect(app, (f32)plot_x, (f32)plot_y, 1.0f, (f32)plot_h, axis_col);
    app_rect(app, (f32)plot_x, (f32)(plot_y + plot_h), (f32)plot_w, 1.0f, axis_col);

    if (ctx->hovered_point >= 0 && ctx->hovered_point < ctx->point_count) {
        f32 hx_frac = graph_point_x_fraction(ctx, ctx->hovered_point);
        f32 hx = (f32)plot_x + hx_frac * (f32)Max(1, plot_w - 1);
        DrawColor crosshair_col = draw_color(theme->text.r, theme->text.g, theme->text.b, 200);
        app_rect(app, hx, (f32)plot_y, 1.0f, (f32)plot_h, crosshair_col);
    }

    /* Pass 2: Y-axis ticks, X-axis endpoints, and collision-free direct right-edge layer labels. */
    int th = (int)((app->text.size > 0.0f ? app->text.size : 14.0f) * 1.16f + 0.5f);
    for (int g = 0; g <= 4; g += 2) {
        u32 tv = (max_y * (u32)g) / 4u;
        char tstr[24];
        fmt_compact_count(tv, tstr, sizeof(tstr));
        int gy = plot_y + plot_h - (plot_h * g) / 4 - th / 2;
        app_text(app, (f32)(bounds.x + 6), (f32)Clamp(bounds.y + 2, gy, bounds.y + bounds.h - th - 2),
                 bounds, dim_fg, UI_MONO, "%s", tstr);
    }

    /* X-axis start / end dates or commit indices. */
    char x_start[24], x_end[24];
    if (ctx->x_mode == 1) {
        fmt_utc_date(ctx->mono_ts[0], x_start, sizeof(x_start));
        fmt_utc_date(ctx->mono_ts[ctx->point_count - 1], x_end, sizeof(x_end));
    } else {
        StrBuf s0 = sb_from_buf(x_start, sizeof(x_start));
        sb_cstr(&s0, "#1");
        StrBuf s1 = sb_from_buf(x_end, sizeof(x_end));
        sb_char(&s1, '#');
        sb_u64(&s1, (u64)Max(1, ctx->total_commits));
    }
    int xy = plot_y + plot_h + 5;
    app_text(app, (f32)plot_x, (f32)xy, bounds, dim_fg, UI_MONO, "%s", x_start);
    f32 end_w = ui_measure_text(app, FONT_MONO, x_end, -1);
    app_text(app, (f32)(plot_x + plot_w) - end_w, (f32)xy, bounds, dim_fg, UI_MONO, "%s", x_end);

    /* Direct right-edge layer labels (push apart vertically so labels never overlap). */
    if (right_label_w > 0) {
        int active_pt = (ctx->hovered_point >= 0 && ctx->hovered_point < ctx->point_count)
                        ? ctx->hovered_point : (ctx->point_count - 1);
        int lbl_idx[GRAPH_MAX_LAYERS];
        int lbl_y[GRAPH_MAX_LAYERS];
        int lbl_n = 0;

        f32 cum = 0.0f;
        for (int l = 0; l < lc; ++l) {
            u32 v = ctx->layers[l].lines[active_pt];
            if (v == 0) continue;
            f32 mid = cum + (f32)v * 0.5f;
            cum += (f32)v;
            int cy = plot_y + plot_h - (int)(Clamp(0.0f, mid / (f32)max_y, 1.0f) * (f32)plot_h);
            lbl_idx[lbl_n] = l;
            lbl_y[lbl_n] = cy - th / 2;
            lbl_n++;
        }

        /* Sort labels top-to-bottom (increasing y) and push apart by min_gap. */
        for (int i = 0; i < lbl_n; ++i) {
            for (int j = i + 1; j < lbl_n; ++j) {
                if (lbl_y[j] < lbl_y[i]) {
                    int ty = lbl_y[i];
                    lbl_y[i] = lbl_y[j];
                    lbl_y[j] = ty;
                    int ti = lbl_idx[i];
                    lbl_idx[i] = lbl_idx[j];
                    lbl_idx[j] = ti;
                }
            }
        }
        int min_gap = th + 4;
        for (int i = 1; i < lbl_n; ++i) {
            if (lbl_y[i] < lbl_y[i - 1] + min_gap) lbl_y[i] = lbl_y[i - 1] + min_gap;
        }
        int max_ly = plot_y + plot_h - th;
        if (lbl_n > 0 && lbl_y[lbl_n - 1] > max_ly) {
            int shift = lbl_y[lbl_n - 1] - max_ly;
            for (int i = 0; i < lbl_n; ++i) lbl_y[i] -= shift;
        }

        int lx = plot_x + plot_w + 10;
        for (int i = 0; i < lbl_n; ++i) {
            if (lbl_y[i] < plot_y - 2 || lbl_y[i] + th > bounds.y + bounds.h) continue;
            int l = lbl_idx[i];
            u32 v = ctx->layers[l].lines[active_pt];
            char val_s[24], full[80], fitted[80];
            fmt_compact_count(v, val_s, sizeof(val_s));
            StrBuf sb = sb_from_buf(full, sizeof(full));
            sb_cstr(&sb, ctx->layers[l].label);
            sb_cstr(&sb, "  ");
            sb_cstr(&sb, val_s);
            ui_fit_ellipsis(app, 0, full, (f32)(right_label_w - 14), -1.0f, 0.0f, 0, fitted, (int)sizeof(fitted));
            app_rect(app, (f32)lx, (f32)(lbl_y[i] + 4), 8.0f, 8.0f, edge_col[l]);
            DrawColor col = ctx->layers[l].is_dep ? muted_fg : light_fg;
            app_text(app, (f32)(lx + 12), (f32)lbl_y[i], bounds, col,
                     ctx->layers[l].is_dep ? 0 : UI_BOLD, "%s", fitted);
        }
    }
}

static void graph_draw_canvas(App *app, DrawRect bounds, void *data) {
    const GraphDrawData *ctx = (const GraphDrawData *)data;
    if (!ctx || bounds.w < 60 || bounds.h < 40) return;

    const UITheme *theme = ui_theme();
    DrawColor well_bg   = theme->canvas_bg;
    DrawColor strip_bg  = theme->panel_bg;
    DrawColor strip_hov = theme->row_hover;
    DrawColor hair_col  = theme->seam;
    DrawColor muted_fg  = theme->text_muted;
    DrawColor dim_fg    = theme->text_dim;
    DrawColor light_fg  = theme->text;

    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, well_bg);

    const ProjectView *v = ctx->view;
    if (!v || !v->git_available) {
        app_text(app, (f32)(bounds.x + 14), (f32)(bounds.y + 16), bounds, muted_fg, 0,
                 "Git repository required for commit-size history");
        return;
    }
    if (v->history_scanning && !v->history_available) {
        app_text(app, (f32)(bounds.x + 14), (f32)(bounds.y + 16), bounds, muted_fg, 0,
                 "Scanning commit history (--first-parent --numstat)\xe2\x80\xa6");
        return;
    }
    if (!v->history_available || ctx->point_count <= 0 || ctx->strip_count <= 0) {
        app_text(app, (f32)(bounds.x + 14), (f32)(bounds.y + 16), bounds, muted_fg, 0,
                 "No commit size history available");
        return;
    }

    if (ctx->style_mode == GRAPH_STYLE_LAYERED) {
        graph_draw_layered(app, bounds, ctx);
        return;
    }

    int label_w = Clamp(112, bounds.w / 4, 176);
    int val_w = 56;
    int pad_x = 10;
    int plot_x = bounds.x + pad_x + label_w;
    int plot_w = Max(40, bounds.w - pad_x * 2 - label_w - val_w - 6);
    int val_x = plot_x + plot_w + 8;

    int is_linear = (ctx->style_mode == GRAPH_STYLE_LINEAR);
    int bands = Clamp(3, ctx->bands, 4);
    DrawColor own_band[4];
    DrawColor dep_band[4];
    for (int b = 0; b < bands; ++b) {
        own_band[b] = graph_band_color(b, bands, 0);
        dep_band[b] = graph_band_color(b, bands, 1);
    }
    DrawColor lin_own_fill = theme->is_light
        ? oklch_to_srgb(0.72f, 0.088f, 232.0f * 0.01745329252f, 255)
        : oklch_to_srgb(0.42f, 0.095f, 232.0f * 0.01745329252f, 255);
    DrawColor lin_own_edge = theme->is_light
        ? oklch_to_srgb(0.44f, 0.145f, 226.0f * 0.01745329252f, 255)
        : oklch_to_srgb(0.74f, 0.145f, 222.0f * 0.01745329252f, 255);
    DrawColor lin_dep_fill = theme->is_light
        ? oklch_to_srgb(0.76f, 0.062f, 266.0f * 0.01745329252f, 255)
        : oklch_to_srgb(0.40f, 0.072f, 266.0f * 0.01745329252f, 255);
    DrawColor lin_dep_edge = theme->is_light
        ? oklch_to_srgb(0.48f, 0.115f, 260.0f * 0.01745329252f, 255)
        : oklch_to_srgb(0.68f, 0.115f, 256.0f * 0.01745329252f, 255);

    int slices = Min(plot_w / 2, 200);
    if (slices < 16) slices = Max(1, plot_w / 2);

    int strip_y[GRAPH_MAX_STRIPS];
    int strip_h[GRAPH_MAX_STRIPS];
    int cursor_y = bounds.y + 8 - ctx->scroll_px;
    for (int s = 0; s < ctx->strip_count; ++s) {
        strip_y[s] = cursor_y;
        strip_h[s] = ctx->strips[s].is_hero ? 64 : 36;
        cursor_y += strip_h[s] + (ctx->strips[s].is_hero ? 10 : 5);
    }

    /* Pass 1: batched solid rects (backgrounds, linear/horizon curves, hairlines, crosshair). */
    for (int s = 0; s < ctx->strip_count; ++s) {
        int sy = strip_y[s];
        int sh = strip_h[s];
        if (sy + sh < bounds.y || sy > bounds.y + bounds.h) continue;

        const GraphStrip *st = &ctx->strips[s];
        int is_hov = (s == ctx->hovered_strip);
        app_rect(app, (f32)(bounds.x + 4), (f32)sy, (f32)(bounds.w - 8), (f32)sh,
                 is_hov ? strip_hov : strip_bg);

        u32 denom = st->is_hero ? ctx->hero_max_lines
                  : (ctx->shared_scale ? ctx->shared_max_lines : Max(1u, st->max_lines));
        if (denom < 1u) denom = 1u;

        if (is_linear) {
            DrawColor fill = st->is_dep ? lin_dep_fill : lin_own_fill;
            DrawColor edge = st->is_dep ? lin_dep_edge : lin_own_edge;
            for (int i = 0; i < slices; ++i) {
                int x0 = plot_x + (i * plot_w) / slices;
                int x1 = plot_x + ((i + 1) * plot_w) / slices;
                int sw = Max(1, x1 - x0);
                f32 frac = slices > 1 ? ((f32)i + 0.5f) / (f32)slices : 0.0f;
                f32 val = graph_sample_value(ctx, st, frac);
                if (val <= 0.0f) continue;

                f32 v_norm = Clamp(0.0f, val / (f32)denom, 1.0f);
                /* Minimum 2px filled flat line so quiet/small live directories never vanish. */
                f32 bar_h = Max(2.0f, v_norm * (f32)(sh - 2));
                f32 top_y = (f32)(sy + sh - 1) - bar_h;
                app_rect(app, (f32)x0, top_y, (f32)sw, bar_h, fill);
                app_rect(app, (f32)x0, top_y, (f32)sw, Min(2.0f, bar_h), edge);
            }
        } else {
            const DrawColor *palette = st->is_dep ? dep_band : own_band;
            for (int i = 0; i < slices; ++i) {
                int x0 = plot_x + (i * plot_w) / slices;
                int x1 = plot_x + ((i + 1) * plot_w) / slices;
                int sw = Max(1, x1 - x0);
                f32 frac = slices > 1 ? ((f32)i + 0.5f) / (f32)slices : 0.0f;
                f32 val = graph_sample_value(ctx, st, frac);
                if (val <= 0.0f) continue;

                f32 v_norm = Clamp(0.0f, val / (f32)denom, 1.0f);
                f32 scaled = v_norm * (f32)bands;
                int full_band = (int)scaled;
                if (full_band > bands) full_band = bands;

                if (full_band >= 1) {
                    app_rect(app, (f32)x0, (f32)sy, (f32)sw, (f32)sh, palette[full_band - 1]);
                }
                if (full_band < bands) {
                    f32 frac_h = scaled - (f32)full_band;
                    f32 bar_h = frac_h * (f32)sh;
                    if (full_band == 0 && bar_h < 2.0f) bar_h = 2.0f;
                    if (bar_h >= 0.75f) {
                        app_rect(app, (f32)x0, (f32)sy + (f32)sh - bar_h, (f32)sw, bar_h, palette[full_band]);
                    }
                }
            }
        }

        app_rect(app, (f32)plot_x, (f32)(sy + sh - 1), (f32)plot_w, 1.0f, hair_col);
        if (st->is_hero) {
            app_rect(app, (f32)(bounds.x + 8), (f32)(sy + sh + 4), (f32)(bounds.w - 16), 1.0f, hair_col);
        }
    }

    if (ctx->hovered_point >= 0 && ctx->hovered_point < ctx->point_count) {
        f32 hx_frac = graph_point_x_fraction(ctx, ctx->hovered_point);
        f32 hx = (f32)plot_x + hx_frac * (f32)Max(1, plot_w - 1);
        DrawColor crosshair_col = draw_color(theme->text.r, theme->text.g, theme->text.b, 190);
        app_rect(app, hx, (f32)bounds.y, 1.0f, (f32)bounds.h, crosshair_col);
    }

    /* Pass 2: direct Tufte labels and live values. */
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
        ui_fit_ellipsis(app, 0, st->label, (f32)(label_w - 10), -1.0f, 0.0f, 0, fitted, (int)sizeof(fitted));

        DrawColor dep_fg = theme->is_light
            ? oklch_to_srgb(0.44f, 0.075f, 270.0f * 0.01745329252f, 255)
            : oklch_to_srgb(0.74f, 0.068f, 272.0f * 0.01745329252f, 255);
        DrawColor lcol = st->is_hero ? light_fg : (st->is_dep ? dep_fg : muted_fg);
        u32 lflags = st->is_hero ? UI_BOLD : 0;
        if (st->is_hero && sh >= 48) {
            int y0 = sy + 12;
            int y1 = sy + 34;
            app_text(app, (f32)(bounds.x + pad_x), (f32)y0, bounds, lcol, lflags, "%s", fitted);
            char peak_s[24];
            fmt_compact_count(st->max_lines, peak_s, sizeof(peak_s));
            app_text(app, (f32)(bounds.x + pad_x), (f32)y1, bounds, dim_fg, 0, "peak %s ln", peak_s);
        } else {
            app_text(app, (f32)(bounds.x + pad_x), (f32)ty, bounds, lcol, lflags, "%s", fitted);
        }

        char val_s[24];
        fmt_compact_count(st->lines[active_pt], val_s, sizeof(val_s));
        DrawColor vcol = (ctx->hovered_point >= 0) ? light_fg : muted_fg;
        app_text(app, (f32)val_x, (f32)ty, bounds, vcol, UI_MONO, "%s", val_s);
    }
}

static void graph_draw_band_key(App *app, DrawRect b, void *data) {
    (void)data;
    int bands = Clamp(3, g_graph.bands, 4);
    int is_dep = (g_graph.filter_mode == 2);
    int chip_w = Max(8, (b.w - (bands - 1) * 2) / bands);
    for (int i = 0; i < bands; ++i) {
        DrawColor c = graph_band_color(i, bands, is_dep);
        app_rect(app, (f32)(b.x + i * (chip_w + 2)), (f32)(b.y + 4),
                 (f32)chip_w, (f32)Max(8, b.h - 8), c);
    }
}

void plugin_setup(AppState *state, const HostAPI *host) {
    (void)host;
    if (!state) return;
    state->style_mode = GRAPH_STYLE_HORIZON;
    state->preview_style = GRAPH_STYLE_HORIZON;
    state->filter_mode = 0;
    state->preview_filter = 0;
    state->hide_deps = 0;
    state->x_mode = 0;
    state->bands = 4;
    state->shared_scale = 1;
    state->scroll_px = 0;
    state->hovered_point = -1;
    g_requested_root_hash = 0;
}

void plugin_on_reload(AppState *state, const HostAPI *host) {
    (void)state;
    (void)host;
    g_requested_root_hash = 0;
}

static UIWidget *graph_toolbar_dropdown(App *app, const char *key, i32 *value, i32 *preview,
                                        const char *const *labels, i32 count, f32 w,
                                        const char *tip, i32 locked) {
    UIWidget *dd = ui_dropdown(app, key, value, preview, labels, count);
    dd->width = ui_px(w);
    dd->height = ui_px(24);
    dd->pad_x = 6.0f;
    dd->pad_y = 2.0f;
    dd->tooltip = tip;
    if (locked) dd->flags |= UI_DISABLED;
    return dd;
}

static i32 graph_toolbar_btn(App *app, const char *key, const char *label, f32 w,
                             i32 active, i32 locked, const char *tip) {
    UIWidget *btn = ui_button(app, key, "%s", label);
    ui_apply_role(btn, UI_ROLE_QUIET);
    btn->width = ui_px(w);
    btn->height = ui_px(24);
    btn->pad_x = 4.0f;
    btn->pad_y = 2.0f;
    btn->flags |= UI_ELLIPSIS;
    if (active) {
        const UITheme *t = ui_theme();
        btn->background = t->control_bg;
        btn->border = t->border;
        btn->color = t->text;
    }
    btn->tooltip = tip;
    if (locked) {
        btn->flags |= UI_DISABLED;
        btn->color = ui_theme()->text_dim;
    }
    return !locked && ui_clicked(app, btn);
}

static i32 graph_toolbar_checkbox(App *app, const char *key, const char *label, f32 w,
                                  i32 checked, i32 locked, const char *tip) {
    UIWidget *cb = ui_button(app, key, "%s", label);
    ui_apply_role(cb, UI_ROLE_CHECKBOX);
    cb->width = ui_px(w);
    cb->height = ui_px(24);
    cb->pad_x = 4.0f;
    cb->pad_y = 2.0f;
    cb->flags |= UI_ELLIPSIS;
    if (checked) cb->flags |= UI_CHECKED;
    cb->tooltip = tip;
    if (locked) {
        cb->flags |= UI_DISABLED;
        cb->color = ui_theme()->text_dim;
    }
    return !locked && ui_clicked(app, cb);
}

static void graph_draw_controls(AppState *state, App *app, i32 budget_w, i32 locked) {
    i32 used = 0;
    i32 style_w = 84;
    i32 live_style = Clamp(0, state->style_mode, GRAPH_STYLE_COUNT - 1);
    if (budget_w >= style_w) {
        graph_toolbar_dropdown(app, "gr_style", &state->style_mode, &live_style,
                               GRAPH_STYLE_LABELS, GRAPH_STYLE_COUNT, (f32)style_w,
                               "Graph visualization mode\nHover options for live preview", locked);
        used += style_w + 4;
    }
    state->preview_style = Clamp(0, live_style, GRAPH_STYLE_COUNT - 1);

    i32 filt_w = budget_w >= 540 ? 132 : 108;
    i32 live_filter = Clamp(0, state->filter_mode, 2);
    if (budget_w >= 360 && used + filt_w <= budget_w) {
        UIWidget *fdd = graph_toolbar_dropdown(app, "gr_filter", &state->filter_mode, &live_filter,
                                               GRAPH_FILTER_LABELS, 3, (f32)filt_w,
                                               "Filter own code vs. dependencies\nHover options for live preview", locked);
        if (ui_signal(app, fdd).changed) {
            state->hide_deps = (state->filter_mode == 1) ? 1 : 0;
        }
        used += filt_w + 4;
    }
    state->preview_filter = Clamp(0, live_filter, 2);

    i32 deps_off = (state->filter_mode == 1);
    if (used + 62 <= budget_w) {
        if (graph_toolbar_checkbox(app, "gr_hide_deps", "Deps", 62.0f, !deps_off, locked,
                                   "Include dependency folders (third_party/, vendor/, and hidden folders)")) {
            undo_push(app, &state->filter_mode, sizeof(state->filter_mode));
            state->hide_deps = deps_off ? 0 : 1;
            state->filter_mode = deps_off ? 0 : 1;
            state->preview_filter = state->filter_mode;
            undo_commit(app);
        }
        used += 66;
    }

    if (used + 72 <= budget_w) {
        if (graph_toolbar_btn(app, "gr_xmode", state->x_mode ? "By time" : "By commit", 72.0f,
                              state->x_mode, locked,
                              "Toggle X-axis between even commit spacing and proportional calendar time")) {
            undo_push(app, &state->x_mode, sizeof(state->x_mode));
            state->x_mode = !state->x_mode;
            undo_commit(app);
        }
        used += 76;
    }

    i32 eff_style = state->preview_style;
    if (eff_style == GRAPH_STYLE_HORIZON && used + 64 <= budget_w) {
        if (graph_toolbar_btn(app, "gr_bands", state->bands == 4 ? "4 bands" : "3 bands", 64.0f, 0, locked,
                              "Number of folded brightness bands in each horizon strip")) {
            undo_push(app, &state->bands, sizeof(state->bands));
            state->bands = (state->bands == 4) ? 3 : 4;
            undo_commit(app);
        }
        used += 68;
    }

    if (eff_style != GRAPH_STYLE_LAYERED && used + 104 <= budget_w) {
        if (graph_toolbar_checkbox(app, "gr_scale", "Shared scale", 104.0f, state->shared_scale, locked,
                                   "Shared scale compares strip magnitudes honestly; unchecked zooms each strip independently")) {
            undo_push(app, &state->shared_scale, sizeof(state->shared_scale));
            state->shared_scale = !state->shared_scale;
            undo_commit(app);
        }
        used += 108;
    }

    UIWidget *sp = ui_label(app, "gr_sp", "");
    sp->width = ui_fill();
    sp->height = ui_px(24);

    if (eff_style == GRAPH_STYLE_HORIZON && used + 52 <= budget_w) {
        UIWidget *bkey = ui_column(app, "gr_bkey");
        bkey->width = ui_px(46);
        bkey->height = ui_px(24);
        bkey->custom_draw = graph_draw_band_key;
        bkey->tooltip = "Horizon band brightness scale (low -> high)";
    }
}

i32 plugin_draw_header(AppState *state, App *app, PluginPaneHeaderParams *params) {
    if (!state || !app || !params) return 0;
    if (state->bands != 3 && state->bands != 4) state->bands = 4;
    state->style_mode = Clamp(0, state->style_mode, GRAPH_STYLE_COUNT - 1);
    state->filter_mode = Clamp(0, state->filter_mode, 2);
    graph_draw_controls(state, app, params->middle_budget, params->locked);
    return 1;
}

static void graph_update_hover(AppState *state, App *app, i32 x, i32 y, i32 w, i32 h,
                               i32 eff_style, i32 hovered, i32 locked, i32 top_inset, i32 footer_h,
                               i32 *out_pt, i32 *out_strip) {
    i32 canvas_y = y + top_inset;
    i32 canvas_h = Max(40, h - top_inset - 6 - footer_h - 6);
    if (eff_style != GRAPH_STYLE_LAYERED) {
        i32 content_h = 16;
        for (i32 s = 0; s < g_graph.strip_count; ++s) {
            content_h += g_graph.strips[s].is_hero ? 74 : 41;
        }
        i32 max_scroll = Max(0, content_h - canvas_h);
        if (!locked && hovered && app->input.wheel_y != 0.0f) {
            state->scroll_px -= (i32)(app->input.wheel_y * 42.0f);
        }
        state->scroll_px = Clamp(0, state->scroll_px, max_scroll);
    }

    i32 hover_pt = -1;
    i32 hover_strip = -1;
    if (!locked && hovered && g_graph.point_count > 0 && g_graph.strip_count > 0) {
        i32 mx = (i32)app->input.mouse_x;
        i32 my = (i32)app->input.mouse_y;
        i32 canvas_x = x + 6;
        i32 canvas_w = Max(60, w - 12);
        if (mx >= canvas_x && mx < canvas_x + canvas_w && my >= canvas_y && my < canvas_y + canvas_h) {
            i32 plot_x, plot_w;
            if (eff_style == GRAPH_STYLE_LAYERED) {
                i32 pad_left = 54;
                i32 right_label_w = canvas_w >= 480 ? Clamp(140, canvas_w / 4, 196) : 0;
                i32 pad_right = right_label_w > 0 ? (right_label_w + 12) : 14;
                plot_x = canvas_x + pad_left;
                plot_w = Max(40, canvas_w - pad_left - pad_right);
            } else {
                i32 label_w = Clamp(112, canvas_w / 4, 176);
                i32 val_w = 56;
                plot_x = canvas_x + 10 + label_w;
                plot_w = Max(40, canvas_w - 20 - label_w - val_w - 6);
                i32 cy = canvas_y + 8 - state->scroll_px;
                for (i32 s = 0; s < g_graph.strip_count; ++s) {
                    i32 sh = g_graph.strips[s].is_hero ? 64 : 36;
                    if (my >= cy && my < cy + sh) {
                        hover_strip = s;
                        break;
                    }
                    cy += sh + (g_graph.strips[s].is_hero ? 10 : 5);
                }
            }
            if (mx >= plot_x && mx < plot_x + plot_w) {
                f32 frac = (f32)(mx - plot_x) / (f32)Max(1, plot_w - 1);
                hover_pt = graph_find_nearest_point(&g_graph, frac);
            }
        }
    }
    *out_pt = hover_pt;
    *out_strip = hover_strip;
}

static void graph_draw_footer(App *app, const ProjectView *v, i32 hover_pt, i32 footer_h) {
    char foot_buf[256];
    const char *foot_text = foot_buf;
    if (v && v->history_available && g_graph.point_count > 0) {
        i32 idx = (hover_pt >= 0 && hover_pt < g_graph.point_count) ? hover_pt : (g_graph.point_count - 1);
        const ProjectHistoryPoint *pt = &v->history_points[idx];
        char date_s[16], tot_s[24], own_s[24], dep_s[24];
        fmt_utc_date(pt->timestamp, date_s, sizeof(date_s));
        fmt_compact_count(g_graph.total_at[idx], tot_s, sizeof(tot_s));
        fmt_compact_count(g_graph.own_at[idx], own_s, sizeof(own_s));
        fmt_compact_count(g_graph.dep_at[idx], dep_s, sizeof(dep_s));
        if (hover_pt >= 0) {
            cstr_fmt(foot_buf, sizeof(foot_buf),
                     "%s  \xc2\xb7  %s  \xc2\xb7  Own %s / Deps %s  (+%u/-%u)  %s",
                     pt->hash[0] ? pt->hash : "commit", date_s, own_s, dep_s,
                     pt->added_lines, pt->deleted_lines, pt->subject);
        } else {
            cstr_fmt(foot_buf, sizeof(foot_buf),
                     "%d commits  \xc2\xb7  Total %s ln (Own %s, Deps %s)  \xc2\xb7  Hover graph to scrub commits",
                     g_graph.total_commits, tot_s, own_s, dep_s);
        }
    } else if (v && v->history_scanning) {
        foot_text = "Scanning git commit history\xe2\x80\xa6";
    } else {
        foot_text = "Open a Git repository to inspect codebase size over time";
    }

    UIWidget *footer = ui_label(app, "gr_foot", "%s", foot_text);
    footer->width = ui_fill();
    footer->height = ui_px((f32)footer_h);
    footer->flags |= UI_ELLIPSIS;
    const UITheme *th = ui_theme();
    footer->color = (hover_pt >= 0) ? th->text : th->text_dim;
}

static void graph_draw_body(AppState *state, App *app, i32 x, i32 y, i32 w, i32 h,
                            i32 hovered, i32 locked, i32 with_inline_toolbar) {
    if (!state || !app) return;
    if (state->bands != 3 && state->bands != 4) state->bands = 4;
    state->style_mode = Clamp(0, state->style_mode, GRAPH_STYLE_COUNT - 1);
    state->filter_mode = Clamp(0, state->filter_mode, 2);

    const ProjectAPI *api = (app->host && app->host->project) ? app->host->project : NULL;
    const ProjectView *v = api ? api->view : NULL;
    if (v && v->root[0] && v->git_available && api && api->request) {
        u64 rhash = s8_hash(s8_from_cstr(v->root));
        if (!v->history_available && !v->history_scanning && g_requested_root_hash != rhash) {
            g_requested_root_hash = rhash;
            api->request("history");
        }
    }

    UIWidget *root = ui_column(app, "gr_root");
    root->width = ui_fill();
    root->height = ui_fill();
    root->padding = 6;
    root->gap = 6;
    root->flags |= UI_DRAW_BACKGROUND;
    root->background = ui_theme()->panel_bg;
    ui_begin(app, root);

    i32 top_inset = 6;
    if (with_inline_toolbar) {
        UIWidget *bar = ui_row(app, "gr_bar");
        bar->width = ui_fill();
        bar->height = ui_px(26);
        bar->gap = 6;
        ui_begin(app, bar);
        graph_draw_controls(state, app, Max(0, w - 12), locked);
        ui_end(app);
        top_inset = 6 + 26 + 6;
    }

    u64 hrev = v ? v->history_revision : 0;
    u64 prev = v ? v->prefs_revision : 0;
    i32 eff_filter = state->preview_filter;
    if (g_graph_cache_rev != hrev || g_graph_cache_prefs_rev != prev || g_graph_cache_filter != eff_filter) {
        graph_rebuild_data(v, eff_filter);
        g_graph_cache_rev = hrev;
        g_graph_cache_prefs_rev = prev;
        g_graph_cache_filter = eff_filter;
    }

    i32 footer_h = 22;
    i32 hover_pt = -1;
    i32 hover_strip = -1;
    graph_update_hover(state, app, x, y, w, h, state->preview_style, hovered, locked, top_inset, footer_h,
                       &hover_pt, &hover_strip);
    state->hovered_point = hover_pt;

    g_graph.style_mode = state->preview_style;
    g_graph.x_mode = state->x_mode;
    g_graph.bands = state->bands;
    g_graph.shared_scale = state->shared_scale;
    g_graph.scroll_px = state->scroll_px;
    g_graph.hovered_point = hover_pt;
    g_graph.hovered_strip = hover_strip;

    UIWidget *canvas = ui_column(app, "gr_canvas");
    canvas->width = ui_fill();
    canvas->height = ui_fill();
    canvas->flags |= UI_INTERACTIVE;
    canvas->custom_draw = graph_draw_canvas;
    canvas->draw_data = &g_graph;

    graph_draw_footer(app, v, hover_pt, footer_h);
    ui_end(app);
}

void plugin_draw_pane_ex(AppState *state, App *app, PluginPaneParams *params) {
    if (!params) return;
    graph_draw_body(state, app, params->x, params->y, params->w, params->h,
                    params->can_interact, params->locked, 0);
}

void plugin_draw_pane(AppState *state, App *app, i32 x, i32 y, i32 w, i32 h, i32 hovered, i32 locked) {
    graph_draw_body(state, app, x, y, w, h, hovered, locked, 1);
}

void plugin_viewer_caps(ViewerCap *out) {
    if (!out) return;
    MemoryZero(out, sizeof(*out));
    cstr_fmt(out->scheme, sizeof(out->scheme), "graph");
    cstr_fmt(out->label, sizeof(out->label), "Graph");
    out->accepts = VIEWER_CAP_PROJECT_ROOT;
    out->base_priority = 30;
}
