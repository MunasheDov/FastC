#ifndef MANAGERC_TREE_UTIL_H
#define MANAGERC_TREE_UTIL_H

#include "oklab.h"
#include "project_view.h"
#include "treemap_lens.h"

enum {
    METRIC_LINES = 0,
    METRIC_CODE_LINES = 1,
    METRIC_STATEMENTS = 2,
    METRIC_BYTES = 3,
    METRIC_COUNT = 4,
};

static const char *const METRIC_LABELS[METRIC_COUNT] = {
    "Lines",
    "Code lines",
    "Statements",
    "Bytes",
};

enum { TM_UI_METRIC_COUNT = 2 };

static const char *const TM_UI_METRIC_LABELS[TM_UI_METRIC_COUNT] = {
    "Code lines",
    "Bytes",
};

static inline i32 tm_metric_to_ui(i32 metric) {
    return metric == METRIC_BYTES ? 1 : 0;
}

static inline i32 tm_metric_from_ui(i32 ui_idx) {
    return ui_idx == 1 ? METRIC_BYTES : METRIC_CODE_LINES;
}

enum {
    COLOR_FILE_TYPE = TREEMAP_LENS_FILE_TYPE,
    COLOR_DIRECTORY = TREEMAP_LENS_DIRECTORY,
    COLOR_ACTIVITY_HEAT = TREEMAP_LENS_ACTIVITY,
    COLOR_RECENCY = TREEMAP_LENS_RECENCY,
    COLOR_GIT_DIFF = TREEMAP_LENS_GIT_DIFF,
    COLOR_COUPLING = TREEMAP_LENS_COUPLING,
    COLOR_LINT_HEAT = TREEMAP_LENS_LINTER,
    COLOR_REPETITION = TREEMAP_LENS_REPETITION,
    COLOR_MODE_COUNT = TREEMAP_LENS_COUNT,
};

#define COLOR_LABELS TREEMAP_LENS_LABELS

enum {
    TM_HIDDEN_MAX = 32,
    TM_NAV_MAX = 32,
    TM_INSTANCES_MAX = 15,
};

typedef enum {
    TM_ACTION_NONE = 0,
    TM_ACTION_TARGET_OPEN = 1,
    TM_ACTION_CTX_MENU = 2,
    TM_ACTION_ZOOM_DIR = 3,
    TM_ACTION_NAV_BACK = 4,
    TM_ACTION_NAV_FORWARD = 5,
    TM_ACTION_TOGGLE_TM_OPTIONS = 6,
    TM_ACTION_OPEN_PALETTE_QUERY = 7,
} TreemapActionKind;

enum {
    TM_OV_NAV    = 1u << 0,
    TM_OV_ROOT   = 1u << 1,
    TM_OV_TOGGLE = 1u << 2,
    TM_OV_COLOR  = 1u << 3,
    TM_OV_METRIC = 1u << 4,
};

typedef struct {
    i32       kind;
    i32       pane_index;
    i32       node_index;
    i32       prior_zoom;
    TargetRef target;
    u8        placement; /* ActionPlacement */
    u8        alt_view;  /* 1 = ACT_OPEN_ALT (Shift+Click) */
    u16       pad;
    i32       mouse_x;
    i32       mouse_y;
    char      relpath[256];
} TreemapAction;

typedef struct {
    i32 pane_index;
    i32 metric;
    i32 preview_metric;
    i32 color_mode;
    i32 preview_color;
    i32 zoom;
    i32 hide_wrappers;
    i32 hide_binaries;
    i32 tile_count;
    i32 hover_node;
    i32 hidden_count;
    i32 hidden_nodes[TM_HIDDEN_MAX];
    i32 needs_redraw;
    i32 sim_active;
    u32 overflow_mask;
    i32 find_active;
    i32 find_matches;
    char readout[256];
    char git_badge[96];
} TreemapPaneStatus;

typedef struct {
    i32   git_diff_style;
    i32   git_diff_log_scale;
    f32   git_diff_intensity;
    f32   git_diff_center_hue;
    f32   git_diff_center_chroma;
    f32   chroma_boost;
    f32   anim_speed;
    i32   hue_preview_active;
    char  hue_preview_ext[24];
    f32   hue_preview_deg;
} TreemapLiveVisuals;

/* Typed binary RPC opcodes for HostAPI.plugin_call("treemap", ...). */
enum {
    TM_OP_BEGIN_FRAME    = 1,
    TM_OP_SET_OPT        = 2,
    TM_OP_SYNC_PANE      = 3,
    TM_OP_SET_HIDDEN     = 4,
    TM_OP_SIM            = 5,
    TM_OP_GET_STATUS     = 6,
    TM_OP_CONSUME_ACTION = 7,
    TM_OP_START_FIND     = 8,
};

enum {
    TM_SIM_EDIT      = 1,
    TM_SIM_UNTRACKED = 2,
    TM_SIM_COMMIT    = 3,
    TM_SIM_DISCARD   = 4,
    TM_SIM_SHOWCASE  = 5,
    TM_SIM_CLEAR     = 6,
};

typedef struct {
    f32 dt;
    u32 active_pane_mask;
    i32 primary_pane;
    i32 palette_preview_pane;
    i32 palette_preview_metric;
    i32 palette_preview_color;
    i32 diff_pane_open;
    i32 tm_options_open_pane;
    i32 outer_ov_open;
    i32 can_back;
    i32 can_fwd;
} TreemapFrameBegin;

typedef struct {
    i32 pane_index;
    i32 clear;
} TreemapFindRequest;

typedef struct {
    i32 pane_index;
    i32 metric;
    i32 color_mode;
    i32 zoom;
    i32 hide_wrappers;
    i32 hide_binaries;
    i32 record_undo;
} TreemapPaneSync;

typedef struct {
    i32 count;
    i32 nodes[TM_HIDDEN_MAX];
    i32 record_undo;
} TreemapHiddenSet;

static inline i32 tm_rpc_sync_pane(App *app, i32 pane_index, i32 metric, i32 color_mode,
                                   i32 zoom, i32 hide_wrappers, i32 hide_binaries, i32 record_undo) {
    if (!app || !app->host || !app->host->plugin_call) return 0;
    TreemapPaneSync sync = {
        .pane_index = pane_index,
        .metric = metric,
        .color_mode = color_mode,
        .zoom = zoom,
        .hide_wrappers = hide_wrappers,
        .hide_binaries = hide_binaries,
        .record_undo = record_undo,
    };
    return app->host->plugin_call("treemap", TM_OP_SYNC_PANE, &sync, sizeof sync, NULL, 0, NULL);
}

static inline i32 tm_rpc_set_hidden(App *app, i32 count, const i32 *nodes, i32 record_undo) {
    if (!app || !app->host || !app->host->plugin_call) return 0;
    TreemapHiddenSet hs = {0};
    hs.count = Clamp(0, count, TM_HIDDEN_MAX);
    for (i32 i = 0; i < hs.count; ++i) hs.nodes[i] = nodes ? nodes[i] : 0;
    hs.record_undo = record_undo;
    return app->host->plugin_call("treemap", TM_OP_SET_HIDDEN, &hs, sizeof hs, NULL, 0, NULL);
}

static inline f32 tm_deg_to_rad(f32 deg) {
    return deg * (3.14159265f / 180.0f);
}

static inline Oklab oklab_mix_struct(Oklab first, Oklab second, f32 amount) {
    Oklab out;
    out.L = first.L + (second.L - first.L) * amount;
    out.a = first.a + (second.a - first.a) * amount;
    out.b = first.b + (second.b - first.b) * amount;
    return out;
}

static inline u64 tm_hash_cstr(u64 seed, const char *s) {
    if (!s) return seed;
    return fnv1a_bytes(seed, s, cstring8_length(s));
}

static inline const char *tm_node_name(const ProjectView *v, i32 idx) {
    if (!v || idx < 0 || idx >= v->tree_count) return "";
    u32 off = v->tree[idx].name_off;
    if (off >= PROJECT_TREE_NAMES_MAX) return "";
    return v->tree_names + off;
}

static inline u32 tm_node_metric(const ProjectTreeNode *n, i32 metric) {
    if (!n) return 0;
    switch (metric) {
        case METRIC_CODE_LINES: return n->code_lines;
        case METRIC_STATEMENTS: return n->statements;
        case METRIC_BYTES:      return n->bytes;
        default:                return n->lines;
    }
}

/* Reconstruct project-relative path iteratively by walking parent pointers. */
static inline i32 tm_relpath(const ProjectView *v, i32 idx, char *out, i32 cap) {
    if (!out || cap <= 0) return 0;
    out[0] = '\0';
    if (!v || idx <= 0 || idx >= v->tree_count) return 0;

    i32 chain[PROJECT_TREE_DEPTH_MAX + 2];
    i32 depth = 0;
    i32 cur = idx;
    while (cur > 0 && cur < v->tree_count && depth < PROJECT_TREE_DEPTH_MAX + 2) {
        chain[depth++] = cur;
        i32 p = v->tree[cur].parent;
        if (p < 0 || p >= cur) break;
        cur = p;
    }

    StrBuf sb = sb_from_buf(out, (u64)cap);
    for (i32 i = depth - 1; i >= 0; --i) {
        if (i < depth - 1) sb_char(&sb, '/');
        sb_cstr(&sb, tm_node_name(v, chain[i]));
    }
    return (i32)sb.len;
}

static inline f32 tm_repeat_fraction(const ProjectTreeNode *n) {
    return n->repeat_total ? Min(1.0f, (f32)n->repeat_tokens / (f32)n->repeat_total) : 0.0f;
}

static inline void tm_repeat_counts(StrBuf *sb, const ProjectTreeNode *n) {
    if (!n->repeat_kind) {
        sb_cstr(sb, "unknown");
        return;
    }
    sb_fmt(sb, "%u/%u", n->repeat_tokens, n->repeat_total);
}

static inline void tm_repeat_summary(const ProjectView *v, const ProjectTreeNode *n, char *out, i32 cap) {
    StrBuf sb = sb_from_buf(out, (u64)cap);
    sb_cstr(&sb, "Repetition: ");
    tm_repeat_counts(&sb, n);
    if (!n->repeat_kind) return;
    sb_fmt(&sb, " tokens (%d%%)", (i32)(100.0f * tm_repeat_fraction(n) + 0.5f));
    if (n->repeat_tokens && n->repeat_peer > 0 && n->repeat_peer < v->tree_count) {
        char peer[1024];
        tm_relpath(v, n->repeat_peer, peer, sizeof(peer));
        const char *kind = n->repeat_kind == 2 ? "exact" : n->repeat_kind == 3 ? "renamed" : "partial";
        sb_fmt(&sb, "  %s L%u -> %s:%u", kind, n->repeat_line, peer, n->repeat_peer_line);
    }
}

static inline i32 tm_find_by_relpath(const ProjectView *v, const char *rel) {
    if (!v || v->tree_count <= 0) return -1;
    if (!rel || !*rel) return 0;
    i32 cur = 0;
    const char *p = rel;
    while (*p && cur >= 0 && cur < v->tree_count) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *slash = p;
        while (*slash && *slash != '/') slash++;
        i32 seg_len = (i32)(slash - p);
        i32 found = -1;
        for (i32 c = v->tree[cur].first_child; c >= 0 && c < v->tree_count; c = v->tree[c].next_sibling) {
            const ProjectTreeNode *cn = &v->tree[c];
            if ((i32)cn->name_len == seg_len) {
                const char *cname = tm_node_name(v, c);
                i32 match = 1;
                for (i32 k = 0; k < seg_len; ++k) {
                    if (cname[k] != p[k]) {
                        match = 0;
                        break;
                    }
                }
                if (match) {
                    found = c;
                    break;
                }
            }
        }
        if (found < 0) return -1;
        cur = found;
        p = slash;
    }
    return cur;
}

static inline const char *git_status_label(u8 status) {
    switch (status) {
        case PROJECT_GIT_MODIFIED:  return "Modified";
        case PROJECT_GIT_ADDED:     return "Added";
        case PROJECT_GIT_UNTRACKED: return "Untracked";
        case PROJECT_GIT_CONFLICT:  return "Conflict";
        default:                    return "Clean";
    }
}

static inline void format_relative_age(u32 now_seconds, u32 commit_seconds, char *output, i32 capacity) {
    StrBuf buffer = sb_from_buf(output, (u64)capacity);
    if (commit_seconds == 0) {
        sb_cstr(&buffer, "uncommitted");
        return;
    }
    u32 age = now_seconds > commit_seconds ? (now_seconds - commit_seconds) : 0;
    if (age < 90u) {
        sb_cstr(&buffer, "just now");
    } else if (age < 3600u) {
        sb_u64(&buffer, (u64)(age / 60u));
        sb_cstr(&buffer, "m ago");
    } else if (age < 86400u) {
        sb_u64(&buffer, (u64)(age / 3600u));
        sb_cstr(&buffer, "h ago");
    } else if (age < 86400u * 30u) {
        sb_u64(&buffer, (u64)(age / 86400u));
        sb_cstr(&buffer, "d ago");
    } else if (age < 86400u * 365u) {
        sb_u64(&buffer, (u64)(age / (86400u * 30u)));
        sb_cstr(&buffer, "mo ago");
    } else {
        sb_u64(&buffer, (u64)(age / (86400u * 365u)));
        sb_cstr(&buffer, "y ago");
    }
}

static inline void tm_format_metric(u32 val, i32 metric, char *out, i32 cap) {
    StrBuf sb = sb_from_buf(out, (u64)cap);
    if (metric == METRIC_BYTES) {
        if (val >= 1024u * 1024u) {
            u32 mb10 = (u32)(((u64)val * 10u) / (1024u * 1024u));
            sb_u64(&sb, mb10 / 10u);
            sb_char(&sb, '.');
            sb_u64(&sb, mb10 % 10u);
            sb_cstr(&sb, " MB");
        } else if (val >= 1024u) {
            u32 kb10 = (u32)(((u64)val * 10u) / 1024u);
            sb_u64(&sb, kb10 / 10u);
            sb_char(&sb, '.');
            sb_u64(&sb, kb10 % 10u);
            sb_cstr(&sb, " KB");
        } else {
            sb_u64(&sb, val);
            sb_cstr(&sb, " B");
        }
        return;
    }
    const char *unit = metric == METRIC_CODE_LINES ? " code"
                     : metric == METRIC_STATEMENTS ? " stmt"
                     : " ln";
    if (val >= 10000u) {
        u32 k10 = val / 100u;
        sb_u64(&sb, k10 / 10u);
        sb_char(&sb, '.');
        sb_u64(&sb, k10 % 10u);
        sb_char(&sb, 'k');
        sb_cstr(&sb, unit);
    } else {
        sb_u64(&sb, val);
        sb_cstr(&sb, unit);
    }
}

/* Perceptually uniform Oklab Git Diff tile color for modified files. */
static inline DrawColor tm_git_diff_modified_color(f32 mag_t, f32 net_balance, const TreemapLiveVisuals *opt) {
    f32 t = Clamp(0.0f, mag_t, 1.0f);
    f32 b = Clamp(-1.0f, net_balance, 1.0f);
    f32 intensity = (opt && opt->git_diff_intensity > 0.0f) ? opt->git_diff_intensity : 1.0f;
    f32 cboost = (opt && opt->chroma_boost > 0.0f) ? opt->chroma_boost : 1.0f;
    f32 center_hue = opt ? opt->git_diff_center_hue : 68.0f;
    f32 center_chroma = (opt && opt->git_diff_center_chroma > 0.0f) ? opt->git_diff_center_chroma : 0.115f;
    i32 style = opt ? opt->git_diff_style : GIT_DIFF_STYLE_INTENSITY;
    b32 is_light = ui_theme()->is_light;

    if (style == GIT_DIFF_STYLE_MAGNITUDE) {
        if (is_light) {
            Oklab low = oklab_from_lch(0.87f, Clamp(0.040f, 0.068f * cboost, 0.12f), tm_deg_to_rad(202.0f));
            Oklab mid = oklab_from_lch(0.82f, Clamp(0.055f, center_chroma * 0.85f * intensity * cboost, 0.16f), tm_deg_to_rad(center_hue));
            Oklab hi  = oklab_from_lch(0.75f, Clamp(0.085f, 0.145f * intensity * cboost, 0.19f), tm_deg_to_rad(26.0f));
            Oklab mix = (t <= 0.5f) ? oklab_mix_struct(low, mid, t * 2.0f)
                                    : oklab_mix_struct(mid, hi, (t - 0.5f) * 2.0f);
            return oklab_to_srgb(mix, 255);
        }
        Oklab low = oklab_from_lch(0.44f, Clamp(0.055f, 0.090f * cboost, 0.16f), tm_deg_to_rad(202.0f));
        Oklab mid = oklab_from_lch(0.55f, Clamp(0.060f, center_chroma * intensity * cboost, 0.20f), tm_deg_to_rad(center_hue));
        Oklab hi  = oklab_from_lch(0.61f, Clamp(0.090f, 0.178f * intensity * cboost, 0.23f), tm_deg_to_rad(26.0f));
        Oklab mix = (t <= 0.5f) ? oklab_mix_struct(low, mid, t * 2.0f)
                                : oklab_mix_struct(mid, hi, (t - 0.5f) * 2.0f);
        return oklab_to_srgb(mix, 255);
    }

    if (style == GIT_DIFF_STYLE_DIVERGING) {
        f32 l_boost = 0.12f * t;
        f32 c_boost = 0.045f * t * intensity;
        if (is_light) {
            Oklab del_c = oklab_from_lch(Clamp(0.72f, 0.86f - l_boost * 0.85f, 0.88f),
                                         Clamp(0.055f, (0.095f + c_boost) * cboost, 0.18f),
                                         tm_deg_to_rad(24.0f));
            Oklab mid_c = oklab_from_lch(Clamp(0.74f, 0.87f - l_boost * 0.80f, 0.89f),
                                         Clamp(0.050f, (center_chroma * 0.82f + c_boost * 0.65f) * intensity * cboost, 0.16f),
                                         tm_deg_to_rad(center_hue));
            Oklab add_c = oklab_from_lch(Clamp(0.72f, 0.86f - l_boost * 0.85f, 0.88f),
                                         Clamp(0.055f, (0.090f + c_boost) * cboost, 0.17f),
                                         tm_deg_to_rad(152.0f));
            Oklab mix = (b < 0.0f) ? oklab_mix_struct(mid_c, del_c, -b)
                                   : oklab_mix_struct(mid_c, add_c, b);
            return oklab_to_srgb(mix, 255);
        }
        Oklab del_c = oklab_from_lch(Clamp(0.38f, 0.46f + l_boost, 0.68f),
                                     Clamp(0.065f, (0.115f + c_boost) * cboost, 0.22f),
                                     tm_deg_to_rad(24.0f));
        Oklab mid_c = oklab_from_lch(Clamp(0.40f, 0.48f + l_boost, 0.70f),
                                     Clamp(0.060f, (center_chroma + c_boost * 0.70f) * intensity * cboost, 0.20f),
                                     tm_deg_to_rad(center_hue));
        Oklab add_c = oklab_from_lch(Clamp(0.38f, 0.46f + l_boost, 0.68f),
                                     Clamp(0.065f, (0.105f + c_boost) * cboost, 0.21f),
                                     tm_deg_to_rad(152.0f));
        Oklab mix = (b < 0.0f) ? oklab_mix_struct(mid_c, del_c, -b)
                               : oklab_mix_struct(mid_c, add_c, b);
        return oklab_to_srgb(mix, 255);
    }

    if (is_light) {
        f32 L = Clamp(0.72f, 0.88f - (0.14f * t) * (0.85f + 0.15f * intensity), 0.89f);
        f32 C = Clamp(0.050f, (center_chroma * 0.60f + 0.085f * t) * intensity * cboost, 0.18f);
        return oklch_to_srgb(L, C, tm_deg_to_rad(center_hue), 255);
    }
    f32 L = Clamp(0.38f, (0.42f + 0.26f * t) * (0.85f + 0.15f * intensity), 0.74f);
    f32 C = Clamp(0.055f, (center_chroma * 0.65f + 0.095f * t) * intensity * cboost, 0.21f);
    return oklch_to_srgb(L, C, tm_deg_to_rad(center_hue), 255);
}

static inline u64 tm_compute_opt_hash(const TreemapLiveVisuals *o) {
    u64 h = fnv1a_bytes(FNV1A_64_OFFSET, o, sizeof(*o));
    i32 tid = (i32)ui_theme_active_id();
    return fnv1a_bytes(h, &tid, sizeof(tid));
}

#endif /* MANAGERC_TREE_UTIL_H */
