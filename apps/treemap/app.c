/*
 * Treemap — standalone disk treemap applet.
 *
 * Click a folder tile to zoom, click a file tile to open the viewer; mouse
 * Back returns to the treemap. Preview is an opt-in side panel. All scanning,
 * preview loading and file mutations run in host services; the UI consumes
 * immutable snapshots and never performs filesystem I/O on the draw thread.
 */

#include "fastc_widgets.h"
#include "app_state.h"
#include "treemap.h"
#include "oklab.h"
#include "treemap_lens.h"
#include "treemap_format.h"
#include "line_count_api.h"

enum {
    TM_TILE_CAP = 8192,
    TM_ANIM_CAP = 512,
    TM_PAL_MAX = 64,
    TM_PAL_CMDS_MAX = 24,
    TM_OLD_HASH_BITS = 14,
    TM_OLD_HASH_SIZE = 1 << TM_OLD_HASH_BITS,
    TM_PERSIST_MAGIC = 0x544d5031u,
    TM_PERSIST_VERSION = 5u,
    TM_COLOR_HUE_STEP = 37,
    TM_PREFS_ROOTS_MAX = 4,
    TM_DIR_COLOR_SEED_DEFAULT = 0x5EED1234,
    TM_DIR_PALETTE_SLOTS = 24,
};

enum {
    TM_DIFF_STYLE_INTENSITY = 0,
    TM_DIFF_STYLE_MAGNITUDE = 1,
    TM_DIFF_STYLE_DIVERGING = 2,
    TM_DIFF_STYLE_COUNT = 3,
};

enum {
    TM_CFG_TOGGLE_PREVIEW = 1,
    TM_CFG_LENS_BASE = 100,
    TM_CFG_PIN = 2,
    TM_CFG_OPEN_FOLDER = 3,
    TM_CFG_RESCAN = 4,
    TM_CFG_UNDO = 5,
    TM_CFG_REDO = 6,
    TM_CFG_EMPTY_TRASH = 7,
    TM_CFG_RENAME = 8,
    TM_CFG_MOVE = 9,
    TM_CFG_TRASH = 10,
    TM_CFG_PERM_DELETE = 11,
    TM_CFG_ANIM = 12,
    TM_CFG_OPTIONS = 13,
    TM_CFG_HELP = 14,
    TM_CFG_PARENT = 15,
    TM_CFG_METRIC_BYTES = 16,
    TM_CFG_METRIC_FILES = 17,
    TM_CFG_METRIC_LINES = 23,
    TM_CFG_HIDE_WRAPPERS = 18,
    TM_CFG_HIDE_BINARIES = 19,
    TM_CFG_UNHIDE_ALL = 20,
    TM_CFG_HIDE_SELECTED = 21,
    TM_CFG_HIDE_FOLDER = 22,
    TM_CFG_RANDOMIZE_COLORS = 24,
};

static const struct {
    const char *label;
    i32 id;
} g_cmd_defs[] = {
    { "Toggle preview panel", TM_CFG_TOGGLE_PREVIEW },
    { "Pin or unpin current folder", TM_CFG_PIN },
    { "Open folder...", TM_CFG_OPEN_FOLDER },
    { "Rescan current folder", TM_CFG_RESCAN },
    { "Undo", TM_CFG_UNDO },
    { "Redo", TM_CFG_REDO },
    { "Empty trash...", TM_CFG_EMPTY_TRASH },
    { "Rename selected...", TM_CFG_RENAME },
    { "Move selected...", TM_CFG_MOVE },
    { "Move selected to Trash", TM_CFG_TRASH },
    { "Delete selected permanently...", TM_CFG_PERM_DELETE },
    { "Toggle layout animation", TM_CFG_ANIM },
    { "Options...", TM_CFG_OPTIONS },
    { "Randomize folder colors", TM_CFG_RANDOMIZE_COLORS },
    { "Keyboard shortcuts", TM_CFG_HELP },
    { "Go to parent folder", TM_CFG_PARENT },
    { "Metric: Bytes", TM_CFG_METRIC_BYTES },
    { "Metric: File count", TM_CFG_METRIC_FILES },
    { "Metric: Code lines", TM_CFG_METRIC_LINES },
    { "Toggle folder wrappers", TM_CFG_HIDE_WRAPPERS },
    { "Toggle binary files", TM_CFG_HIDE_BINARIES },
    { "Filter: Show All Hidden Items", TM_CFG_UNHIDE_ALL },
    { "Filter: Hide Current File", TM_CFG_HIDE_SELECTED },
    { "Filter: Hide Current Folder", TM_CFG_HIDE_FOLDER },
    { "Lens: File type", TM_CFG_LENS_BASE + TREEMAP_LENS_FILE_TYPE },
    { "Lens: Directory", TM_CFG_LENS_BASE + TREEMAP_LENS_DIRECTORY },
    { "Lens: Activity heat", TM_CFG_LENS_BASE + TREEMAP_LENS_ACTIVITY },
    { "Lens: Recency", TM_CFG_LENS_BASE + TREEMAP_LENS_RECENCY },
    { "Lens: Git diff", TM_CFG_LENS_BASE + TREEMAP_LENS_GIT_DIFF },
    { "Lens: Coupling", TM_CFG_LENS_BASE + TREEMAP_LENS_COUPLING },
    { "Lens: Linter", TM_CFG_LENS_BASE + TREEMAP_LENS_LINTER },
    { "Lens: Repetition", TM_CFG_LENS_BASE + TREEMAP_LENS_REPETITION },
};

typedef struct {
    char root[TM_APP_PATH_MAX];
    i32 hide_wrappers;
    i32 hide_binaries;
    i32 hidden_count;
    char hidden_paths[TM_HIDDEN_MAX][TM_HIDDEN_PATH_MAX];
} TmRootPrefs;

typedef struct {
    u32 magic;
    u32 version;
    i32 lens;
    i32 metric;
    i32 theme_idx;
    i32 preview_enabled;
    i32 git_diff_style;
    i32 git_diff_log_scale;
    f32 git_diff_intensity;
    f32 git_diff_center_hue;
    f32 git_diff_center_chroma;
    f32 chroma_boost;
    f32 split_ratio;
    f32 anim_speed;
    u32 dir_color_seed;
    char last_root[TM_APP_PATH_MAX];
    i32 fav_count;
    char favorites[TM_APP_FAV_MAX][TM_APP_PATH_MAX];
    i32 recent_count;
    char recents[TM_APP_RECENT_MAX][TM_APP_PATH_MAX];
    i32 prefs_count;
    TmRootPrefs prefs[TM_PREFS_ROOTS_MAX];
} TmPersist;

static TmRootPrefs g_root_prefs[TM_PREFS_ROOTS_MAX];
static i32 g_root_prefs_count;

static void tm_root_prefs_store(AppState *st) {
    if (!st || !st->root[0]) return;
    i32 found = -1;
    for (i32 i = 0; i < g_root_prefs_count; ++i) {
        if (cstr_eq(g_root_prefs[i].root, st->root)) {
            found = i;
            break;
        }
    }
    if (found < 0) {
        i32 last = Min(g_root_prefs_count, TM_PREFS_ROOTS_MAX - 1);
        for (i32 i = last; i > 0; --i) g_root_prefs[i] = g_root_prefs[i - 1];
        if (g_root_prefs_count < TM_PREFS_ROOTS_MAX) g_root_prefs_count++;
        found = 0;
    }
    TmRootPrefs *p = &g_root_prefs[found];
    cstr_fmt(p->root, sizeof(p->root), "%s", st->root);
    p->hide_wrappers = st->hide_wrappers != 0;
    p->hide_binaries = st->hide_binaries != 0;
    p->hidden_count = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
    for (i32 i = 0; i < p->hidden_count; ++i) {
        cstr_fmt(p->hidden_paths[i], sizeof(p->hidden_paths[i]), "%s", st->hidden_paths[i]);
    }
}

static void tm_root_prefs_apply(AppState *st, const char *root) {
    st->hide_wrappers = 0;
    st->hide_binaries = 0;
    st->hidden_count = 0;
    if (!root || !root[0]) return;
    for (i32 i = 0; i < g_root_prefs_count; ++i) {
        if (!cstr_eq(g_root_prefs[i].root, root)) continue;
        TmRootPrefs *p = &g_root_prefs[i];
        st->hide_wrappers = p->hide_wrappers != 0;
        st->hide_binaries = p->hide_binaries != 0;
        st->hidden_count = Clamp(0, p->hidden_count, TM_HIDDEN_MAX);
        for (i32 h = 0; h < st->hidden_count; ++h) {
            cstr_fmt(st->hidden_paths[h], sizeof(st->hidden_paths[h]), "%s", p->hidden_paths[h]);
        }
        return;
    }
}

/* ---- Layout & animation scratch (single app instance) ---- */
static TreemapNode g_nodes[TM_INDEX_MAX_NODES];
static f64 g_agg[TM_INDEX_MAX_NODES];
static i32 g_visit[TM_INDEX_MAX_NODES];
static i32 g_order[TM_INDEX_MAX_NODES];
static TreemapItem g_items[TM_INDEX_MAX_NODES];
static TreemapRect g_rects[TM_INDEX_MAX_NODES];
static TreemapWorkFrame g_work[TM_INDEX_MAX_NODES];
static TreemapTreeScratch g_scratch;

static TreemapTile g_tiles[TM_TILE_CAP];
static u32 g_tile_count;
static char g_labels[TM_TILE_CAP][64];
static char g_subs[TM_TILE_CAP][48];
static DrawColor g_tile_colors[TM_TILE_CAP];
static u8 g_node_subdepth[TM_INDEX_MAX_NODES];
static u8 g_hidden_mask[TM_INDEX_MAX_NODES];
static f64 g_layout_root_total;
static u64 g_mtime_min;
static u64 g_mtime_max;
static DrawColor g_node_body[TM_INDEX_MAX_NODES];
static DrawColor g_node_hdr[TM_INDEX_MAX_NODES];
static DrawColor g_node_border[TM_INDEX_MAX_NODES];
static u32 g_node_color_tag[TM_INDEX_MAX_NODES];
static u32 g_color_serial = 1;
static i32 g_color_lens = -1;
static i32 g_color_theme = -1;
static f32 g_find_pulse_t;
static u64 g_git_data_rev;
static u8 g_git_status_node[TM_INDEX_MAX_NODES];
static u32 g_git_add_node[TM_INDEX_MAX_NODES];
static u32 g_git_del_node[TM_INDEX_MAX_NODES];
static u32 g_git_dirty_count[TM_INDEX_MAX_NODES];
static u32 g_git_commits_node[TM_INDEX_MAX_NODES];
static u32 g_git_last_node[TM_INDEX_MAX_NODES];
static u32 g_git_max_diff;
static u32 g_git_max_commits;
static TmGitSummary g_git_sum_app;
static TmBrowseView g_browse_view;
static i32 g_browse_have;
static u32 g_line_counts[TM_INDEX_MAX_NODES];
static u64 g_line_gen;
static u64 g_line_rev;
static TmLensNode g_lens_nodes[TM_INDEX_MAX_NODES];
static TmLensSummary g_lens_sum;
static u64 g_lens_gen;
static i32 g_label_valid;
static i32 g_label_lens = -1;
static i32 g_label_metric = -1;
static u64 g_label_git_rev;

static u64 g_layout_gen;
static char g_layout_zoom[TM_APP_PATH_MAX];
static i32 g_layout_w;
static i32 g_layout_h;
static i32 g_layout_x;
static i32 g_layout_y;
static i32 g_layout_metric = -1;
static i32 g_layout_valid;

typedef struct {
    u64 hash;
    f32 x;
    f32 y;
    f32 w;
    f32 h;
    char label[32];
    DrawColor color;
} OldTile;

typedef struct {
    f32 x;
    f32 y;
    f32 w;
    f32 h;
    char label[32];
    DrawColor color;
    u64 start_ms;
    u32 ms;
} GhostTile;

static OldTile g_old[TM_TILE_CAP];
static u32 g_old_count;
static u64 g_old_keys[TM_OLD_HASH_SIZE];
static u32 g_old_vals[TM_OLD_HASH_SIZE];
static f32 g_anim_fx[TM_TILE_CAP];
static f32 g_anim_fy[TM_TILE_CAP];
static f32 g_anim_fw[TM_TILE_CAP];
static f32 g_anim_fh[TM_TILE_CAP];
static u64 g_anim_start[TM_TILE_CAP];
static u32 g_anim_ms[TM_TILE_CAP];
static u8 g_anim_kind[TM_TILE_CAP];
static GhostTile g_ghosts[TM_ANIM_CAP];
static u32 g_ghost_count;

typedef struct {
    char path[TM_APP_PATH_MAX];
    char name[128];
    u64 bytes;
    i32 is_dir;
} PalItem;

static PalItem g_pal_items[TM_PAL_MAX];
static i32 g_pal_count;
/* ---- Small helpers ---- */
static u64 tm_now_ms(const FrameInput *in) {
    return in ? (in->time_ns / 1000000ULL) : 0ULL;
}

static void tm_set_toast(AppState *st, u64 now, const char *msg) {
    cstr_fmt(st->toast, sizeof(st->toast), "%s", msg ? msg : "");
    st->toast_until_ms = now + 3200ULL;
    st->toast_role = (i32)UI_ROLE_SECONDARY;
}

static void tm_mark_persist(AppState *st) {
    st->persist_dirty = 1;
}

static void tm_fav_resolve(const AppState *st, const char *path, char *out, u32 cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!path || !path[0]) return;
    if (cstr_eq(path, ".") && st && st->root[0]) path = st->root;
    i32 absolute = path[0] == '/' || path[0] == '\\' || (path[0] && path[1] == ':');
    if (absolute) {
        cstr_fmt(out, cap, "%s", path);
    } else if (st && st->root[0]) {
        cstr_fmt(out, cap, "%s/%s", st->root, path);
    } else {
        cstr_fmt(out, cap, "%s", path);
    }
    usize len = (usize)cstr_len(out);
    while (len > 1 && out[len - 1] == '/' && !(len == 3 && out[1] == ':')) {
        out[len - 1] = '\0';
        len--;
    }
}

static i32 tm_is_favorite(const AppState *st, const char *path) {
    if (!path || !path[0]) return 0;
    char resolved[TM_APP_PATH_MAX];
    tm_fav_resolve(st, path, resolved, sizeof(resolved));
    if (!resolved[0]) return 0;
    i32 n = Clamp(0, st->fav_count, TM_APP_FAV_MAX);
    for (i32 i = 0; i < n; ++i) {
        if (cstr_eq(st->favorites[i], resolved)) return 1;
    }
    return 0;
}

static void tm_recent_add(AppState *st, const char *path) {
    if (!path || !path[0]) return;
    i32 n = Clamp(0, st->recent_count, TM_APP_RECENT_MAX);
    i32 found = -1;
    for (i32 i = 0; i < n; ++i) {
        if (cstr_eq(st->recents[i], path)) {
            found = i;
            break;
        }
    }
    if (found >= 0) {
        for (i32 i = found; i > 0; --i) {
            cstr_fmt(st->recents[i], sizeof(st->recents[i]), "%s", st->recents[i - 1]);
        }
        cstr_fmt(st->recents[0], sizeof(st->recents[0]), "%s", path);
        return;
    }
    if (n >= TM_APP_RECENT_MAX) n = TM_APP_RECENT_MAX - 1;
    for (i32 i = n; i > 0; --i) {
        cstr_fmt(st->recents[i], sizeof(st->recents[i]), "%s", st->recents[i - 1]);
    }
    cstr_fmt(st->recents[0], sizeof(st->recents[0]), "%s", path);
    st->recent_count = n + 1;
}

static void tm_fav_toggle(AppState *st, const char *path) {
    if (!path || !path[0]) return;
    char resolved[TM_APP_PATH_MAX];
    tm_fav_resolve(st, path, resolved, sizeof(resolved));
    if (!resolved[0]) return;
    i32 n = Clamp(0, st->fav_count, TM_APP_FAV_MAX);
    for (i32 i = 0; i < n; ++i) {
        if (cstr_eq(st->favorites[i], resolved)) {
            for (i32 j = i + 1; j < n; ++j) {
                cstr_fmt(st->favorites[j - 1], sizeof(st->favorites[j - 1]), "%s", st->favorites[j]);
            }
            st->fav_count = n - 1;
            tm_mark_persist(st);
            return;
        }
    }
    if (n < TM_APP_FAV_MAX) {
        cstr_fmt(st->favorites[n], sizeof(st->favorites[n]), "%s", resolved);
        st->fav_count = n + 1;
        tm_mark_persist(st);
    }
}


static u64 tm_hash_path(const char *s) {
    u64 h = FNV1A_64_OFFSET;
    if (!s) return h;
    while (*s) {
        h ^= (u64)(u8)*s++;
        h *= FNV1A_64_PRIME;
    }
    return h;
}

static void tm_node_name(const FileIndexSnapshot *snap, u32 node, char *out, u32 cap) {
    out[0] = '\0';
    if (!snap || node >= snap->node_count || cap == 0) return;
    const FileIndexNode *n = &snap->nodes[node];
    u32 len = n->name_len < cap - 1 ? (u32)n->name_len : cap - 1;
    if (len > 0 && n->name_off + len <= snap->names_used) {
        MemoryCopy(out, snap->names + n->name_off, len);
    }
    out[len] = '\0';
}

static i32 tm_lookup_node(const TreemapServices *svc, const FileIndexSnapshot *snap,
                         const char *relpath, u32 *out_node) {
    if (!svc || !svc->files || !svc->files->lookup) return 0;
    return svc->files->lookup(snap, relpath, out_node);
}

static void tm_node_path(const TreemapServices *svc, const FileIndexSnapshot *snap, u32 node,
                         char *out, u32 cap) {
    out[0] = '\0';
    if (!svc || !svc->files || !svc->files->node_path) return;
    svc->files->node_path(snap, node, out, cap);
}

static const char *tm_basename(const char *path) {
    const char *slash = cstr_find_last_char(path, '/');
    return slash ? slash + 1 : path;
}

static void tm_fav_toggle_feedback(AppState *st, const char *path, u64 now) {
    char resolved[TM_APP_PATH_MAX];
    tm_fav_resolve(st, path, resolved, sizeof(resolved));
    tm_fav_toggle(st, path);
    char msg[160];
    cstr_fmt(msg, sizeof(msg), "%s %s", tm_is_favorite(st, resolved) ? "Pinned" : "Unpinned",
             resolved[0] ? tm_basename(resolved) : "");
    tm_set_toast(st, now, msg);
}

static i32 tm_ci_contains(const char *hay, const char *needle) {
    if (!needle || !needle[0]) return 1;
    usize nlen = (usize)cstr_len(needle);
    if (!hay) return 0;
    usize hlen = (usize)cstr_len(hay);
    if (nlen > hlen) return 0;
    for (usize i = 0; i + nlen <= hlen; ++i) {
        usize j = 0;
        for (; j < nlen; ++j) {
            u8 a = (u8)hay[i + j];
            u8 b = (u8)needle[j];
            if (a >= 'A' && a <= 'Z') a = (u8)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (u8)(b + 32);
            if (a != b) break;
        }
        if (j == nlen) return 1;
    }
    return 0;
}

static DrawColor tm_alpha(DrawColor c, u8 alpha) {
    c.a = alpha;
    return c;
}

static DrawColor tm_color_lch(f32 L, f32 C, f32 hue_deg, u8 alpha) {
    const f32 pi = 3.14159265358979323846f;
    return oklch_to_srgb(L, C, hue_deg * (pi / 180.0f), alpha);
}

static f32 tm_deg_to_rad(f32 deg) {
    return deg * (3.14159265358979323846f / 180.0f);
}

static i32 tm_is_binary_name(const char *name) {
    if (!name) return 0;
    const char *dot = cstr_find_last_char(name, '.');
    if (!dot || !dot[1]) return 0;
    static const char *const exts[] = {
        ".png", ".jpg", ".jpeg", ".gif", ".bmp", ".webp", ".ico", ".tif", ".tiff", ".psd",
        ".zip", ".gz", ".tgz", ".bz2", ".xz", ".7z", ".rar", ".tar", ".zst", ".lz4",
        ".exe", ".dll", ".so", ".dylib", ".o", ".obj", ".a", ".lib", ".bin", ".class",
        ".jar", ".wasm", ".pdf", ".doc", ".docx", ".xls", ".xlsx", ".ppt", ".pptx",
        ".mp3", ".flac", ".ogg", ".opus", ".wav", ".m4a", ".aac", ".wma", ".mid",
        ".mp4", ".mkv", ".webm", ".mov", ".avi", ".wmv", ".ttf", ".otf", ".woff", ".woff2",
        ".sqlite", ".db", ".fcbin",
    };
    for (usize i = 0; i < ArrayCount(exts); ++i) {
        if (cstr_eq_nocase(dot, exts[i])) return 1;
    }
    return 0;
}

static f32 tm_stable_hue_deg(const char *key) {
    u64 h = hash64_u64(fnv1a_cstr(FNV1A_64_OFFSET, key ? key : ""));
    return (f32)(h % 36000ULL) * 0.01f;
}

static u32 tm_next_dir_color_seed(u32 seed, u64 now_ms) {
    u64 x = ((u64)seed << 32) ^ (u64)seed ^ now_ms ^ 0x9e3779b97f4a7c15ULL;
    u64 h = hash64_u64(x);
    u32 next = (u32)(h >> 32) ^ (u32)h;
    if (next == seed) next ^= 0xA5A5A5A5u;
    if (next == 0u) next = 1u;
    return next;
}

static u64 tm_full_path_hash(const TreemapServices *svc, const FileIndexSnapshot *snap, u32 node) {
    char rel[TM_INDEX_PATH_MAX];
    rel[0] = '\0';
    if (snap && node != 0) tm_node_path(svc, snap, node, rel, sizeof(rel));
    const char *root = snap && snap->root[0] ? snap->root : "";
    u64 h = fnv1a_cstr(FNV1A_64_OFFSET, root);
    if (rel[0]) {
        usize rlen = (usize)cstr_len(root);
        i32 has_slash = rlen > 0 && (root[rlen - 1] == '/' || root[rlen - 1] == '\\');
        if (!has_slash) {
            u8 sep = '/';
            h = fnv1a_bytes(h, &sep, 1);
        }
        h = fnv1a_cstr(h, rel);
    }
    return h;
}

/* Directory lens hue family: the top-level directory under the open root owns
 * an evenly spaced palette hue derived from its full path and the persisted
 * seed; nested directories and files inherit it shifted by depth like before. */
static f32 tm_dir_family_hue_deg(const AppState *st, const TreemapServices *svc,
                                 const FileIndexSnapshot *snap, u32 family_node) {
    u32 seed = st && st->dir_color_seed ? st->dir_color_seed : (u32)TM_DIR_COLOR_SEED_DEFAULT;
    u64 h = tm_full_path_hash(svc, snap, family_node);
    u64 mixed = hash64_u64(h ^ ((u64)seed * 0x9e3779b97f4a7c15ULL));
    u32 slot = (u32)(mixed % (u64)TM_DIR_PALETTE_SLOTS);
    f32 rotate = (f32)(hash64_u64((u64)seed ^ 0x9E3779B97F4A7C15ULL) % 36000ULL) * 0.01f;
    f32 step = 360.0f / (f32)TM_DIR_PALETTE_SLOTS;
    return 235.0f + rotate + (f32)slot * step;
}

static u32 tm_dir_family_node(const FileIndexSnapshot *snap, u32 node, i32 is_dir) {
    if (!snap || node == 0 || node >= snap->node_count) return 0xffffffffu;
    u32 cur = node;
    for (i32 depth = 0; depth < TM_INDEX_DEPTH_MAX; ++depth) {
        u32 parent = snap->nodes[cur].parent;
        if (parent == 0xffffffffu) return 0xffffffffu;
        if (parent == 0) {
            if (cur == node && !is_dir) return 0xffffffffu;
            return cur;
        }
        cur = parent;
    }
    return 0xffffffffu;
}

static void tm_dir_neutral_colors(i32 depth, DrawColor *body, DrawColor *hdr, DrawColor *border) {
    UIThemeId tid = ui_theme_active_id();
    i32 dep = Clamp(0, depth, 5);
    f32 d = (f32)dep;
    if (ui_theme()->is_light) {
        *body = tm_color_lch(0.948f - d * 0.020f, 0.008f, 85.0f, 255);
        *hdr = tm_color_lch(0.895f - d * 0.018f, 0.012f, 85.0f, 255);
        *border = tm_color_lch(0.755f - d * 0.020f, 0.014f, 85.0f, 255);
        return;
    }
    f32 dark_base = (tid == UI_THEME_HIGH_CONTRAST) ? 0.09f : (tid == UI_THEME_MIDNIGHT ? 0.13f : 0.22f);
    f32 dark_hdr = (tid == UI_THEME_HIGH_CONTRAST) ? 0.17f : (tid == UI_THEME_MIDNIGHT ? 0.21f : 0.30f);
    f32 dark_bdr = (tid == UI_THEME_HIGH_CONTRAST) ? 0.62f : (tid == UI_THEME_MIDNIGHT ? 0.36f : 0.45f);
    *body = tm_color_lch(dark_base + d * 0.024f, 0.014f, 255.0f, 255);
    *hdr = tm_color_lch(dark_hdr + d * 0.022f, 0.022f, 250.0f, 255);
    *border = tm_color_lch(dark_bdr + d * 0.018f, 0.030f, 248.0f, 255);
}

static DrawColor tm_coupling_color(i32 bucket, i32 light);
static DrawColor tm_lint_ramp_color(i32 bucket, i32 light);
static DrawColor tm_git_base_color(u32 status, i32 light);

static f32 tm_repeat_fraction(const TmLensNode *ln) {
    return (ln && ln->repeat_total) ? Min(1.0f, (f32)ln->repeat_tokens / (f32)ln->repeat_total) : 0.0f;
}

static void tm_repeat_counts(StrBuf *sb, const TmLensNode *ln) {
    if (!ln || !ln->repeat_kind) {
        sb_cstr(sb, "unknown");
        return;
    }
    sb_fmt(sb, "%u/%u", ln->repeat_tokens, ln->repeat_total);
}

static void tm_lint_summary_text(const TmLensNode *ln, char *out, u32 cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!ln || ln->lint_checked == 0) {
        cstr_fmt(out, cap, "not linted (non-C/H)");
        return;
    }
    if (ln->lint_checked == 3) {
        cstr_fmt(out, cap, "excluded by style_check (SKIP_DIRS)");
        return;
    }
    const char *suffix = "";
    if (ln->lint_checked == 2) suffix = " \xc2\xb7 libc/POSIX accepted by style_check (OS_LAYER_FILES)";
    else if (ln->lint_checked == 5) suffix = " \xc2\xb7 POSIX includes accepted by style_check (OS_TEST_HARNESS_FILES)";
    else if (ln->lint_checked == 4) suffix = " \xc2\xb7 legacy_types/raw_long accepted by style_check";
    if (ln->lint_total == 0) {
        cstr_fmt(out, cap, "clean (0 violations)%s", suffix);
    } else {
        cstr_fmt(out, cap, "%u %s%s", (u32)ln->lint_total,
                 ln->lint_total == 1 ? "violation" : "violations", suffix);
    }
}

static DrawColor tm_repeat_color(const TmLensNode *ln, i32 light) {
    if (!ln || !ln->repeat_kind) return ui_theme()->sunken_bg;
    i32 bucket = (i32)(tm_repeat_fraction(ln) * 64.0f + 0.5f);
    return tm_coupling_color(bucket, light);
}

static void tm_dir_wrapper_colors(const AppState *st, const FileIndexSnapshot *snap, u32 node,
                                  i32 lens, i32 depth, f32 dir_hue, i32 have_dir_hue,
                                  DrawColor *body, DrawColor *hdr, DrawColor *border) {
    i32 dep = Clamp(0, depth, 5);
    i32 light = ui_theme()->is_light ? 1 : 0;
    DrawColor neutral_body;
    DrawColor neutral_hdr;
    DrawColor neutral_border;
    tm_dir_neutral_colors(dep, &neutral_body, &neutral_hdr, &neutral_border);
    const TmLensNode *ln = NULL;
    if (snap && node < TM_INDEX_MAX_NODES && g_lens_gen == snap->generation) ln = &g_lens_nodes[node];
    if (lens == TREEMAP_LENS_DIRECTORY) {
        f32 hue = have_dir_hue ? dir_hue : 235.0f;
        f32 d = (f32)dep;
        if (light) {
            *body = tm_color_lch(0.945f - d * 0.018f, 0.022f, hue, 255);
            *hdr = tm_color_lch(0.892f - d * 0.016f, 0.044f, hue, 255);
            *border = tm_color_lch(0.735f - d * 0.018f, 0.062f, hue, 255);
        } else {
            *body = tm_color_lch(0.24f + d * 0.022f, 0.036f, hue, 255);
            *hdr = tm_color_lch(0.32f + d * 0.020f, 0.068f, hue, 255);
            *border = tm_color_lch(0.48f + d * 0.015f, 0.088f, hue, 255);
        }
        return;
    }
    if (lens == TREEMAP_LENS_REPETITION) {
        DrawColor rc = tm_repeat_color(ln, light);
        *body = oklab_lerp(neutral_body, rc, 0.2f);
        *hdr = rc;
        *border = neutral_border;
        return;
    }
    if (lens == TREEMAP_LENS_GIT_DIFF && st->git_repo && snap && node < snap->node_count &&
        g_git_dirty_count[node] > 0) {
        i32 status = Clamp(0, (i32)g_git_status_node[node], TM_GIT_CONFLICT);
        DrawColor accent = tm_git_base_color((u32)status, light);
        *body = oklab_lerp(neutral_body, accent, light ? 0.22f : 0.14f);
        *hdr = oklab_lerp(neutral_hdr, accent, light ? 0.42f : 0.34f);
        *border = oklab_lerp(neutral_border, accent, light ? 0.58f : 0.55f);
        return;
    }
    if (lens == TREEMAP_LENS_LINTER && ln && ln->lint_total > 0) {
        u32 max_v = g_lens_sum.lint_max_file > 0 ? g_lens_sum.lint_max_file : 1u;
        u32 scale_max = Max(max_v, 24u);
        f32 ratio = oklab__log2f(1.0f + (f32)ln->lint_total) /
                    oklab__log2f(1.0f + (f32)(scale_max * 2u));
        i32 bucket = Clamp(0, (i32)(Clamp(0.0f, ratio, 1.0f) * 64.0f + 0.5f), 64);
        DrawColor accent = tm_lint_ramp_color(bucket, light);
        *body = oklab_lerp(neutral_body, accent, light ? 0.22f : 0.14f);
        *hdr = oklab_lerp(neutral_hdr, accent, light ? 0.42f : 0.34f);
        *border = oklab_lerp(neutral_border, accent, light ? 0.58f : 0.55f);
        return;
    }
    if (lens == TREEMAP_LENS_LINTER && ln && ln->lint_checked == 3) {
        f32 d = (f32)dep;
        if (light) {
            *body = tm_color_lch(0.925f - d * 0.016f, 0.006f, 245.0f, 255);
            *hdr = tm_color_lch(0.875f - d * 0.015f, 0.008f, 245.0f, 255);
            *border = tm_color_lch(0.745f - d * 0.015f, 0.010f, 245.0f, 255);
        } else {
            *body = tm_color_lch(0.28f + d * 0.020f, 0.004f, 245.0f, 255);
            *hdr = tm_color_lch(0.36f + d * 0.018f, 0.005f, 245.0f, 255);
            *border = tm_color_lch(0.50f + d * 0.015f, 0.006f, 245.0f, 255);
        }
        return;
    }
    *body = neutral_body;
    *hdr = neutral_hdr;
    *border = neutral_border;
}

static DrawColor tm_ramp4_color(const Oklab stops[4], f32 s1, f32 s2, f32 pos) {
    f32 t = Clamp(0.0f, pos, 1.0f);
    Oklab sample;
    if (t <= s1) {
        f32 k = s1 > 0.0f ? t / s1 : 1.0f;
        sample = (Oklab){
            stops[0].L + (stops[1].L - stops[0].L) * k,
            stops[0].a + (stops[1].a - stops[0].a) * k,
            stops[0].b + (stops[1].b - stops[0].b) * k,
        };
    } else if (t <= s2) {
        f32 k = s2 > s1 ? (t - s1) / (s2 - s1) : 1.0f;
        sample = (Oklab){
            stops[1].L + (stops[2].L - stops[1].L) * k,
            stops[1].a + (stops[2].a - stops[1].a) * k,
            stops[1].b + (stops[2].b - stops[1].b) * k,
        };
    } else {
        f32 k = (1.0f - s2) > 0.0f ? (t - s2) / (1.0f - s2) : 1.0f;
        sample = (Oklab){
            stops[2].L + (stops[3].L - stops[2].L) * k,
            stops[2].a + (stops[3].a - stops[2].a) * k,
            stops[2].b + (stops[3].b - stops[2].b) * k,
        };
    }
    return oklab_to_srgb(sample, 255);
}

static DrawColor tm_ramp4_bucket(const Oklab stops[4], f32 s1, f32 s2, i32 bucket) {
    i32 b = Clamp(0, bucket, 64);
    return tm_ramp4_color(stops, s1, s2, (f32)b / 64.0f);
}

static DrawColor tm_heat_color(i32 bucket, i32 light) {
    Oklab stops[4];
    if (light) {
        stops[0] = oklab_from_lch(0.91f, 0.008f, tm_deg_to_rad(85.0f));
        stops[1] = oklab_from_lch(0.86f, 0.062f, tm_deg_to_rad(225.0f));
        stops[2] = oklab_from_lch(0.82f, 0.115f, tm_deg_to_rad(74.0f));
        stops[3] = oklab_from_lch(0.74f, 0.155f, tm_deg_to_rad(32.0f));
    } else {
        stops[0] = oklab_from_lch(0.31f, 0.016f, tm_deg_to_rad(250.0f));
        stops[1] = oklab_from_lch(0.41f, 0.072f, tm_deg_to_rad(225.0f));
        stops[2] = oklab_from_lch(0.55f, 0.135f, tm_deg_to_rad(74.0f));
        stops[3] = oklab_from_lch(0.60f, 0.175f, tm_deg_to_rad(32.0f));
    }
    return tm_ramp4_bucket(stops, 0.33f, 0.68f, bucket);
}

static DrawColor tm_recency_color(i32 bucket, i32 light) {
    Oklab stops[4];
    if (light) {
        stops[0] = oklab_from_lch(0.91f, 0.008f, tm_deg_to_rad(85.0f));
        stops[1] = oklab_from_lch(0.87f, 0.045f, tm_deg_to_rad(238.0f));
        stops[2] = oklab_from_lch(0.83f, 0.085f, tm_deg_to_rad(194.0f));
        stops[3] = oklab_from_lch(0.77f, 0.120f, tm_deg_to_rad(158.0f));
    } else {
        stops[0] = oklab_from_lch(0.29f, 0.014f, tm_deg_to_rad(255.0f));
        stops[1] = oklab_from_lch(0.38f, 0.048f, tm_deg_to_rad(238.0f));
        stops[2] = oklab_from_lch(0.48f, 0.095f, tm_deg_to_rad(194.0f));
        stops[3] = oklab_from_lch(0.58f, 0.135f, tm_deg_to_rad(158.0f));
    }
    return tm_ramp4_bucket(stops, 0.34f, 0.68f, bucket);
}

static DrawColor tm_coupling_color(i32 bucket, i32 light) {
    Oklab stops[4];
    if (light) {
        stops[0] = oklab_from_lch(0.91f, 0.008f, tm_deg_to_rad(85.0f));
        stops[1] = oklab_from_lch(0.86f, 0.062f, tm_deg_to_rad(222.0f));
        stops[2] = oklab_from_lch(0.81f, 0.115f, tm_deg_to_rad(315.0f));
        stops[3] = oklab_from_lch(0.74f, 0.150f, tm_deg_to_rad(15.0f));
    } else {
        stops[0] = oklab_from_lch(0.30f, 0.015f, tm_deg_to_rad(252.0f));
        stops[1] = oklab_from_lch(0.41f, 0.072f, tm_deg_to_rad(222.0f));
        stops[2] = oklab_from_lch(0.51f, 0.135f, tm_deg_to_rad(315.0f));
        stops[3] = oklab_from_lch(0.59f, 0.170f, tm_deg_to_rad(15.0f));
    }
    return tm_ramp4_bucket(stops, 0.33f, 0.68f, bucket);
}

static DrawColor tm_lint_ramp_color(i32 bucket, i32 light) {
    Oklab stops[4];
    if (light) {
        stops[0] = oklab_from_lch(0.86f, 0.090f, tm_deg_to_rad(84.0f));
        stops[1] = oklab_from_lch(0.82f, 0.125f, tm_deg_to_rad(62.0f));
        stops[2] = oklab_from_lch(0.78f, 0.150f, tm_deg_to_rad(38.0f));
        stops[3] = oklab_from_lch(0.73f, 0.165f, tm_deg_to_rad(24.0f));
    } else {
        stops[0] = oklab_from_lch(0.50f, 0.115f, tm_deg_to_rad(84.0f));
        stops[1] = oklab_from_lch(0.57f, 0.150f, tm_deg_to_rad(62.0f));
        stops[2] = oklab_from_lch(0.56f, 0.180f, tm_deg_to_rad(38.0f));
        stops[3] = oklab_from_lch(0.52f, 0.195f, tm_deg_to_rad(24.0f));
    }
    return tm_ramp4_bucket(stops, 0.33f, 0.68f, bucket);
}

static DrawColor tm_lint_flat_color(u8 checked, i32 light) {
    UIThemeId tid = ui_theme_active_id();
    if (light) {
        if (checked == 0) return tm_color_lch(0.920f, 0.006f, 85.0f, 255);
        if (checked == 3) return tm_color_lch(0.885f, 0.008f, 245.0f, 255);
        if (checked == 2 || checked == 4 || checked == 5) return tm_color_lch(0.855f, 0.012f, 245.0f, 255);
        return tm_color_lch(0.870f, 0.052f, 178.0f, 255);
    }
    f32 none_l = (tid == UI_THEME_HIGH_CONTRAST) ? 0.18f : (tid == UI_THEME_MIDNIGHT ? 0.22f : 0.30f);
    if (checked == 0) return tm_color_lch(none_l + 0.05f, 0.005f, 245.0f, 255);
    if (checked == 3) return tm_color_lch(0.43f, 0.004f, 245.0f, 255);
    if (checked == 2 || checked == 4 || checked == 5) return tm_color_lch(0.51f, 0.006f, 245.0f, 255);
    return tm_color_lch(0.44f, 0.048f, 178.0f, 255);
}

static DrawColor tm_git_base_color(u32 status, i32 light) {
    UIThemeId tid = ui_theme_active_id();
    if (light) {
        if (status == TM_GIT_MODIFIED) return tm_color_lch(0.820f, 0.115f, 76.0f, 255);
        if (status == TM_GIT_ADDED) return tm_color_lch(0.830f, 0.105f, 152.0f, 255);
        if (status == TM_GIT_UNTRACKED) return tm_color_lch(0.840f, 0.095f, 226.0f, 255);
        if (status == TM_GIT_CONFLICT) return tm_color_lch(0.790f, 0.145f, 28.0f, 255);
        return tm_color_lch(0.915f, 0.008f, 85.0f, 255);
    }
    f32 none_l = (tid == UI_THEME_HIGH_CONTRAST) ? 0.18f : (tid == UI_THEME_MIDNIGHT ? 0.22f : 0.30f);
    if (status == TM_GIT_MODIFIED) return tm_color_lch(0.56f, 0.145f, 76.0f, 255);
    if (status == TM_GIT_ADDED) return tm_color_lch(0.54f, 0.135f, 152.0f, 255);
    if (status == TM_GIT_UNTRACKED) return tm_color_lch(0.52f, 0.115f, 226.0f, 255);
    if (status == TM_GIT_CONFLICT) return tm_color_lch(0.54f, 0.175f, 28.0f, 255);
    return tm_color_lch(none_l, 0.014f, 250.0f, 255);
}

static u64 tm_weight_u64(f64 weight, u64 fallback) {
    if (!(weight > 0.0)) return fallback;
    if (weight >= 18446744073709549568.0) return 0xffffffffffffffffULL;
    return (u64)(weight + 0.5);
}

static void tm_metric_text(const FileIndexNode *n, f64 weight, i32 metric, char *out, u32 cap) {
    if (metric == TM_METRIC_FILES) {
        u32 cnt = (n->flags & TM_NODE_DIR) ? (u32)(weight + 0.5) : 1u;
        cstr_fmt(out, cap, "%u %s", cnt, cnt == 1 ? "file" : "files");
    } else if (metric == TM_METRIC_LINES) {
        u32 cnt = weight > 0.0 ? (u32)(weight + 0.5) : 0u;
        if (cnt >= 10000u) {
            u32 k10 = cnt / 100u;
            cstr_fmt(out, cap, "%u.%uk code", k10 / 10u, k10 % 10u);
        } else {
            cstr_fmt(out, cap, "%u code", cnt);
        }
    } else {
        u64 bytes = tm_weight_u64(weight, n->bytes);
        treemap_fmt_size(bytes, out, cap);
    }
}

static DrawColor tm_filetype_key_color(const char *name, i32 is_bin, i32 light, f32 cboost) {
    const char *dot = cstr_find_last_char(name, '.');
    const char *src = dot ? dot : (name ? name : "");
    char key[24];
    usize n = 0;
    while (src[n] && n + 1 < sizeof(key)) {
        u8 c = (u8)src[n];
        if (c >= 'A' && c <= 'Z') c = (u8)(c - 'A' + 'a');
        key[n] = (char)c;
        n++;
    }
    key[n] = '\0';
    const char *lookup_key = key[0] ? key : (name ? name : "");
    static const struct {
        const char *ext;
        f32 hue;
        f32 chroma;
    } rules[] = {
        { ".c", 248.0f, 0.112f }, { ".cc", 248.0f, 0.112f },
        { ".cpp", 248.0f, 0.112f }, { ".cxx", 248.0f, 0.112f },
        { ".h", 194.0f, 0.102f }, { ".hpp", 194.0f, 0.102f },
        { ".py", 148.0f, 0.108f }, { ".sh", 148.0f, 0.108f },
        { ".mk", 148.0f, 0.108f }, { "makefile", 148.0f, 0.108f },
        { ".md", 68.0f, 0.104f }, { ".txt", 68.0f, 0.104f },
        { ".json", 306.0f, 0.105f }, { ".toml", 306.0f, 0.105f },
        { ".yaml", 306.0f, 0.105f }, { ".yml", 306.0f, 0.105f },
        { ".rs", 32.0f, 0.112f }, { ".go", 216.0f, 0.108f },
        { ".js", 92.0f, 0.105f }, { ".ts", 232.0f, 0.110f },
    };
    for (usize i = 0; i < ArrayCount(rules); ++i) {
        if (!cstr_match(lookup_key, rules[i].ext)) continue;
        f32 base_c = rules[i].chroma > 0.0f ? rules[i].chroma : 0.105f;
        f32 chroma = light ? Clamp(0.030f, base_c * 0.76f * cboost, 0.15f)
                           : Clamp(0.04f, base_c * cboost, 0.21f);
        f32 L = light ? (is_bin ? 0.875f : 0.835f)
                      : (is_bin ? 0.41f : 0.475f);
        return tm_color_lch(L, chroma, rules[i].hue, 255);
    }
    f32 hue = tm_stable_hue_deg(lookup_key);
    if (light) {
        if (is_bin) return tm_color_lch(0.885f, Clamp(0.015f, 0.025f * cboost, 0.07f), hue, 255);
        return tm_color_lch(0.838f, Clamp(0.032f, 0.078f * cboost, 0.145f), hue, 255);
    }
    if (is_bin) return tm_color_lch(0.37f, Clamp(0.020f, 0.032f * cboost, 0.10f), hue, 255);
    return tm_color_lch(0.475f, Clamp(0.040f, 0.102f * cboost, 0.20f), hue, 255);
}

static const char *tm_git_status_label(u32 status) {
    if (status == TM_GIT_MODIFIED) return "Modified";
    if (status == TM_GIT_ADDED) return "Added";
    if (status == TM_GIT_UNTRACKED) return "Untracked";
    if (status == TM_GIT_CONFLICT) return "Conflict";
    return "Clean";
}


static Oklab tm_ok_mix(Oklab a, Oklab b, f32 t) {
    Oklab out;
    out.L = a.L + (b.L - a.L) * t;
    out.a = a.a + (b.a - a.a) * t;
    out.b = a.b + (b.b - a.b) * t;
    return out;
}

static DrawColor tm_git_modified_color(const AppState *st, f32 mag_t, f32 net_balance, i32 light) {
    f32 t = Clamp(0.0f, mag_t, 1.0f);
    f32 b = Clamp(-1.0f, net_balance, 1.0f);
    f32 intensity = Clamp(0.50f, st->git_diff_intensity > 0.0f ? st->git_diff_intensity : 1.0f, 1.50f);
    f32 cboost = Clamp(0.60f, st->chroma_boost > 0.0f ? st->chroma_boost : 1.0f, 1.50f);
    f32 center_hue = st->git_diff_center_hue;
    while (center_hue < 0.0f) center_hue += 360.0f;
    while (center_hue >= 360.0f) center_hue -= 360.0f;
    f32 center_chroma = Clamp(0.05f, st->git_diff_center_chroma > 0.0f ? st->git_diff_center_chroma : 0.115f, 0.18f);
    i32 style = Clamp(0, st->git_diff_style_preview, TM_DIFF_STYLE_COUNT - 1);
    if (style == TM_DIFF_STYLE_MAGNITUDE) {
        if (light) {
            Oklab low = oklab_from_lch(0.87f, Clamp(0.040f, 0.068f * cboost, 0.12f), tm_deg_to_rad(202.0f));
            Oklab mid = oklab_from_lch(0.82f, Clamp(0.055f, center_chroma * 0.85f * intensity * cboost, 0.16f), tm_deg_to_rad(center_hue));
            Oklab hi = oklab_from_lch(0.75f, Clamp(0.085f, 0.145f * intensity * cboost, 0.19f), tm_deg_to_rad(26.0f));
            Oklab mix = (t <= 0.5f) ? tm_ok_mix(low, mid, t * 2.0f) : tm_ok_mix(mid, hi, (t - 0.5f) * 2.0f);
            return oklab_to_srgb(mix, 255);
        }
        Oklab low = oklab_from_lch(0.44f, Clamp(0.055f, 0.090f * cboost, 0.16f), tm_deg_to_rad(202.0f));
        Oklab mid = oklab_from_lch(0.55f, Clamp(0.060f, center_chroma * intensity * cboost, 0.20f), tm_deg_to_rad(center_hue));
        Oklab hi = oklab_from_lch(0.61f, Clamp(0.090f, 0.178f * intensity * cboost, 0.23f), tm_deg_to_rad(26.0f));
        Oklab mix = (t <= 0.5f) ? tm_ok_mix(low, mid, t * 2.0f) : tm_ok_mix(mid, hi, (t - 0.5f) * 2.0f);
        return oklab_to_srgb(mix, 255);
    }
    if (style == TM_DIFF_STYLE_DIVERGING) {
        f32 l_boost = 0.12f * t;
        f32 c_boost = 0.045f * t * intensity;
        if (light) {
            Oklab del_c = oklab_from_lch(Clamp(0.72f, 0.86f - l_boost * 0.85f, 0.88f),
                                         Clamp(0.055f, (0.095f + c_boost) * cboost, 0.18f), tm_deg_to_rad(24.0f));
            Oklab mid_c = oklab_from_lch(Clamp(0.74f, 0.87f - l_boost * 0.80f, 0.89f),
                                         Clamp(0.050f, (center_chroma * 0.82f + c_boost * 0.65f) * intensity * cboost, 0.16f),
                                         tm_deg_to_rad(center_hue));
            Oklab add_c = oklab_from_lch(Clamp(0.72f, 0.86f - l_boost * 0.85f, 0.88f),
                                         Clamp(0.055f, (0.090f + c_boost) * cboost, 0.17f), tm_deg_to_rad(152.0f));
            Oklab mix = (b < 0.0f) ? tm_ok_mix(mid_c, del_c, -b) : tm_ok_mix(mid_c, add_c, b);
            return oklab_to_srgb(mix, 255);
        }
        Oklab del_c = oklab_from_lch(Clamp(0.38f, 0.46f + l_boost, 0.68f),
                                     Clamp(0.065f, (0.115f + c_boost) * cboost, 0.22f), tm_deg_to_rad(24.0f));
        Oklab mid_c = oklab_from_lch(Clamp(0.40f, 0.48f + l_boost, 0.70f),
                                     Clamp(0.060f, (center_chroma + c_boost * 0.70f) * intensity * cboost, 0.20f),
                                     tm_deg_to_rad(center_hue));
        Oklab add_c = oklab_from_lch(Clamp(0.38f, 0.46f + l_boost, 0.68f),
                                     Clamp(0.065f, (0.105f + c_boost) * cboost, 0.21f), tm_deg_to_rad(152.0f));
        Oklab mix = (b < 0.0f) ? tm_ok_mix(mid_c, del_c, -b) : tm_ok_mix(mid_c, add_c, b);
        return oklab_to_srgb(mix, 255);
    }
    if (light) {
        f32 L = Clamp(0.72f, 0.88f - (0.14f * t) * (0.85f + 0.15f * intensity), 0.89f);
        f32 C = Clamp(0.050f, (center_chroma * 0.60f + 0.085f * t) * intensity * cboost, 0.18f);
        return tm_color_lch(L, C, center_hue, 255);
    }
    f32 L = Clamp(0.38f, (0.42f + 0.26f * t) * (0.85f + 0.15f * intensity), 0.74f);
    f32 C = Clamp(0.055f, (center_chroma * 0.65f + 0.095f * t) * intensity * cboost, 0.21f);
    return tm_color_lch(L, C, center_hue, 255);
}

static DrawColor tm_git_color(const AppState *st, u32 status, u32 added, u32 deleted) {
    i32 light = ui_theme()->is_light ? 1 : 0;
    if (!st->git_repo) return tm_git_base_color(TM_GIT_NONE, light);
    f32 cboost = Clamp(0.60f, st->chroma_boost > 0.0f ? st->chroma_boost : 1.0f, 1.50f);
    if (status == TM_GIT_MODIFIED) {
        u32 total = added + deleted;
        f32 mag_t = 0.14f;
        if (total > 0 && g_git_max_diff > 0) {
            if (st->git_diff_log_scale) {
                f32 denom = oklab__log2f(1.0f + (f32)g_git_max_diff);
                mag_t = denom > 0.001f ? (oklab__log2f(1.0f + (f32)total) / denom) : 1.0f;
            } else {
                mag_t = (f32)total / (f32)g_git_max_diff;
            }
        }
        f32 balance = total > 0 ? ((f32)((i32)added - (i32)deleted) / (f32)total) : 0.0f;
        return tm_git_modified_color(st, mag_t, balance, light);
    }
    if (status == TM_GIT_ADDED || status == TM_GIT_UNTRACKED) {
        u32 total = added + deleted;
        u32 max_tot = g_git_max_diff;
        if (total > max_tot) max_tot = total;
        f32 mag_t = (total > 0 && max_tot > 0)
            ? (oklab__log2f(1.0f + (f32)total) / Max(0.001f, oklab__log2f(1.0f + (f32)max_tot)))
            : 0.45f;
        f32 hue = status == TM_GIT_ADDED ? 152.0f : 224.0f;
        f32 L = light ? Clamp(0.74f, 0.87f - 0.11f * mag_t, 0.88f)
                      : Clamp(0.42f, 0.45f + 0.14f * mag_t, 0.64f);
        f32 C = light ? Clamp(0.055f, (0.075f + 0.055f * mag_t) * cboost, 0.16f)
                      : Clamp(0.065f, (0.095f + 0.060f * mag_t) * cboost, 0.19f);
        return tm_color_lch(L, C, hue, 255);
    }
    DrawColor c = tm_git_base_color(status, light);
    return (status != TM_GIT_NONE && cboost != 1.0f) ? oklab_adjust(c, 0.0f, cboost) : c;
}

static u32 tm_git_status_priority(u32 status) {
    switch (status) {
        case TM_GIT_CONFLICT: return 4;
        case TM_GIT_MODIFIED: return 3;
        case TM_GIT_ADDED: return 2;
        case TM_GIT_UNTRACKED: return 1;
        default: return 0;
    }
}

static void tm_git_sync_data(const TreemapServices *svc, const FileIndexSnapshot *snap, u32 count) {
    if (!svc || !svc->preview || !svc->preview->git_revision || !snap) return;
    u64 rev = svc->preview->git_revision();
    if (rev == g_git_data_rev) return;
    g_git_data_rev = rev;
    if (count > TM_INDEX_MAX_NODES) count = TM_INDEX_MAX_NODES;
    if (count > 0) {
        MemoryZero(g_git_status_node, count);
        MemoryZero(g_git_add_node, sizeof(u32) * count);
        MemoryZero(g_git_del_node, sizeof(u32) * count);
        MemoryZero(g_git_dirty_count, sizeof(u32) * count);
        MemoryZero(g_git_commits_node, sizeof(u32) * count);
        MemoryZero(g_git_last_node, sizeof(u32) * count);
    }
    g_git_max_diff = 0;
    g_git_max_commits = 0;
    MemoryZeroStruct(&g_git_sum_app);
    i32 repo = svc->preview->git_summary ? svc->preview->git_summary(&g_git_sum_app) : 0;
    u32 max_modified_diff = 0;
    u32 max_any_diff = 0;
    i32 lens_ready = g_lens_gen == snap->generation;
    if (repo && svc->preview->git_file) {
        for (u32 i = 1; i < count; ++i) {
            if (snap->nodes[i].flags & TM_NODE_DIR) continue;
            char path[TM_HIDDEN_PATH_MAX];
            path[0] = '\0';
            if (!svc->files->node_path(snap, i, path, sizeof(path)) || !path[0]) continue;
            TmGitFileInfo info;
            MemoryZeroStruct(&info);
            if (!svc->preview->git_file(path, &info)) continue;
            u32 commits = info.commits > 65535u ? 65535u : info.commits;
            u32 added = info.added > 65535u ? 65535u : info.added;
            u32 deleted = info.deleted > 65535u ? 65535u : info.deleted;
            if (info.status == TM_GIT_UNTRACKED && added == 0 && deleted == 0 &&
                lens_ready && i < TM_INDEX_MAX_NODES && g_lens_nodes[i].lines > 0) {
                added = g_lens_nodes[i].lines > 65535u ? 65535u : g_lens_nodes[i].lines;
            }
            g_git_commits_node[i] = commits;
            g_git_last_node[i] = info.last_commit;
            if (commits > g_git_max_commits) g_git_max_commits = commits;
            if (info.status != TM_GIT_NONE) {
                g_git_status_node[i] = (u8)info.status;
                g_git_add_node[i] = added;
                g_git_del_node[i] = deleted;
                g_git_dirty_count[i] = 1;
                u32 tot = added + deleted;
                if (info.status == TM_GIT_MODIFIED && tot > max_modified_diff) max_modified_diff = tot;
                if (tot > max_any_diff) max_any_diff = tot;
            }
        }
    }
    g_git_max_diff = max_modified_diff > 0 ? max_modified_diff : max_any_diff;
    for (u32 i = count; i > 1; --i) {
        u32 idx = i - 1;
        u32 parent = snap->nodes[idx].parent;
        if (parent == 0xffffffffu || parent >= count) continue;
        if (tm_git_status_priority(g_git_status_node[idx]) > tm_git_status_priority(g_git_status_node[parent])) {
            g_git_status_node[parent] = g_git_status_node[idx];
        }
        u32 dirty = g_git_dirty_count[parent] + g_git_dirty_count[idx];
        g_git_dirty_count[parent] = dirty > 65535u ? 65535u : dirty;
        u32 commits = g_git_commits_node[parent] + g_git_commits_node[idx];
        g_git_commits_node[parent] = commits > 65535u ? 65535u : commits;
        u32 added = g_git_add_node[parent] + g_git_add_node[idx];
        g_git_add_node[parent] = added > 65535u ? 65535u : added;
        u32 deleted = g_git_del_node[parent] + g_git_del_node[idx];
        g_git_del_node[parent] = deleted > 65535u ? 65535u : deleted;
        if (g_git_last_node[idx] > g_git_last_node[parent]) g_git_last_node[parent] = g_git_last_node[idx];
    }
    g_color_serial++;
    if (g_color_serial == 0) g_color_serial = 1;
    g_label_valid = 0;
}

static void tm_relative_age(u32 now, u32 stamp, char *out, u32 cap) {
    out[0] = '\0';
    if (stamp == 0) {
        cstr_fmt(out, cap, "uncommitted");
        return;
    }
    u32 age = now > stamp ? now - stamp : 0;
    if (age < 90u) cstr_fmt(out, cap, "just now");
    else if (age < 3600u) cstr_fmt(out, cap, "%u" "m ago", age / 60u);
    else if (age < 86400u) cstr_fmt(out, cap, "%u" "h ago", age / 3600u);
    else if (age < 86400u * 30u) cstr_fmt(out, cap, "%u" "d ago", age / 86400u);
    else if (age < 86400u * 365u) cstr_fmt(out, cap, "%u" "mo ago", age / (86400u * 30u));
    else cstr_fmt(out, cap, "%u" "y ago", age / (86400u * 365u));
}

static void tm_relabel_tiles(App *app, const AppState *st, const TreemapServices *svc,
                             const FileIndexSnapshot *snap, i32 lens, i32 metric) {
    g_label_valid = 1;
    g_label_lens = lens;
    g_label_metric = metric;
    g_label_git_rev = g_git_data_rev;
    if (!snap || !svc || !svc->files) return;
    f32 ell_reg = ui_measure_text_px(app, FONT_REGULAR, app->text.size, "\xe2\x80\xa6", -1);
    f32 ell_bold = ui_measure_text_px(app, FONT_BOLD, app->text.size, "\xe2\x80\xa6", -1);
    for (u32 i = 0; i < g_tile_count; ++i) {
        TreemapTile *t = &g_tiles[i];
        g_labels[i][0] = '\0';
        g_subs[i][0] = '\0';
        u32 node = (u32)t->node_index;
        if (node >= snap->node_count) continue;
        char name[512];
        tm_node_name(snap, node, name, sizeof(name));
        const FileIndexNode *n = &snap->nodes[node];
        i32 is_dir = (n->flags & TM_NODE_DIR) != 0;
        const TmLensNode *ln = NULL;
        if (snap && g_lens_gen == snap->generation && node < TM_INDEX_MAX_NODES) ln = &g_lens_nodes[node];
        f32 w = t->w > 2.0f ? t->w - 1.0f : t->w;
        f32 h = t->h > 2.0f ? t->h - 1.0f : t->h;
        if (is_dir) {
            char full[256];
            StrBuf fb = sb_from_buf(full, sizeof(full));
            sb_cstr(&fb, name);
            if (w >= 120.0f) {
                if (lens == TREEMAP_LENS_GIT_DIFF && st->git_repo && g_git_dirty_count[node] > 0) {
                    sb_cstr(&fb, "  \xc2\xb7  ");
                    sb_u64(&fb, (u64)g_git_dirty_count[node]);
                    sb_cstr(&fb, " dirty");
                } else if (lens == TREEMAP_LENS_REPETITION) {
                    sb_cstr(&fb, "  \xc2\xb7  ");
                    tm_repeat_counts(&fb, ln);
                } else if (lens == TREEMAP_LENS_LINTER && ln && ln->lint_total > 0) {
                    sb_cstr(&fb, "  \xc2\xb7  ");
                    sb_u64(&fb, (u64)ln->lint_total);
                    sb_cstr(&fb, " lint");
                } else {
                    char mtxt[32];
                    tm_metric_text(n, t->weight, metric, mtxt, sizeof(mtxt));
                    sb_cstr(&fb, "  \xc2\xb7  ");
                    sb_cstr(&fb, mtxt);
                }
            }
            if (t->header_h >= 14.0f && w >= 24.0f) {
                ui_fit_ellipsis(app, FONT_BOLD, full, w - 10.0f, -1.0f, ell_bold, 4,
                                g_labels[i], (i32)sizeof(g_labels[i]));
            }
        } else {
            if (w >= 24.0f && h >= 22.0f) {
                ui_fit_ellipsis(app, FONT_REGULAR, name, w - 10.0f, -1.0f, ell_reg, 4,
                                g_labels[i], (i32)sizeof(g_labels[i]));
            }
            if (w >= 58.0f && h >= 40.0f) {
                if (lens == TREEMAP_LENS_ACTIVITY && st->git_repo) {
                    u32 commits = g_git_commits_node[node];
                    cstr_fmt(g_subs[i], sizeof(g_subs[i]), "%u %s", commits,
                             commits == 1 ? "commit" : "commits");
                } else if (lens == TREEMAP_LENS_RECENCY && st->git_repo) {
                    tm_relative_age(g_git_sum_app.now, g_git_last_node[node],
                                    g_subs[i], sizeof(g_subs[i]));
                } else if (lens == TREEMAP_LENS_GIT_DIFF && st->git_repo && g_git_status_node[node] != TM_GIT_NONE) {
                    u32 add = g_git_add_node[node];
                    u32 del = g_git_del_node[node];
                    if (add + del > 0) cstr_fmt(g_subs[i], sizeof(g_subs[i]), "+%u / -%u", add, del);
                    else cstr_fmt(g_subs[i], sizeof(g_subs[i]), "%s",
                                  tm_git_status_label(g_git_status_node[node]));
                } else if (lens == TREEMAP_LENS_REPETITION) {
                    StrBuf sb = sb_from_buf(g_subs[i], sizeof(g_subs[i]));
                    tm_repeat_counts(&sb, ln);
                } else if (lens == TREEMAP_LENS_COUPLING) {
                    u32 fin = ln ? (u32)ln->fan_in : 0u;
                    u32 fout = ln ? (u32)ln->fan_out : 0u;
                    if (fin == 0 && fout == 0) cstr_fmt(g_subs[i], sizeof(g_subs[i]), "isolated");
                    else cstr_fmt(g_subs[i], sizeof(g_subs[i]), "%u in \xc2\xb7 %u out", fin, fout);
                } else if (lens == TREEMAP_LENS_LINTER) {
                    if (ln && ln->lint_total > 0) {
                        cstr_fmt(g_subs[i], sizeof(g_subs[i]), "%u lint", (u32)ln->lint_total);
                    }
                } else {
                    char mtxt[32];
                    tm_metric_text(n, t->weight, metric, mtxt, sizeof(mtxt));
                    i32 pct = g_layout_root_total > 0.0
                        ? (i32)((t->weight * 100.0 / g_layout_root_total) + 0.5) : 0;
                    if (w >= 110.0f && pct > 0) cstr_fmt(g_subs[i], sizeof(g_subs[i]), "%s (%d%%)", mtxt, pct);
                    else cstr_fmt(g_subs[i], sizeof(g_subs[i]), "%s", mtxt);
                }
            }
        }
    }
}

static void tm_ensure_node_colors(const TreemapServices *svc, const AppState *st, i32 lens,
                                  const FileIndexSnapshot *snap, u32 node, i32 depth) {
    i32 tid = (i32)ui_theme_active_id();
    if (lens != g_color_lens || tid != g_color_theme) {
        g_color_lens = lens;
        g_color_theme = tid;
        g_color_serial++;
        if (g_color_serial == 0) g_color_serial = 1;
    }
    if (node >= TM_INDEX_MAX_NODES || g_node_color_tag[node] == g_color_serial) return;
    const FileIndexNode *n = &snap->nodes[node];
    char name[256];
    tm_node_name(snap, node, name, sizeof(name));
    i32 is_dir = (n->flags & TM_NODE_DIR) != 0;
    const TmLensNode *ln = NULL;
    if (g_lens_gen == snap->generation && node < TM_INDEX_MAX_NODES) ln = &g_lens_nodes[node];
    i32 is_bin = ln ? (ln->binary != 0) : tm_is_binary_name(name);
    i32 light = ui_theme()->is_light ? 1 : 0;
    i32 subdep = g_node_subdepth[node];
    f32 dir_hue = 0.0f;
    i32 have_dir_hue = 0;
    if (lens == TREEMAP_LENS_DIRECTORY) {
        u32 family = tm_dir_family_node(snap, node, is_dir);
        if (family != 0xffffffffu) {
            dir_hue = tm_dir_family_hue_deg(st, svc, snap, family) +
                      (f32)Min(subdep, 4) * 14.0f;
            have_dir_hue = 1;
        }
    }
    if (is_dir) {
        tm_dir_wrapper_colors(st, snap, node, lens, depth, dir_hue, have_dir_hue,
                              &g_node_body[node], &g_node_hdr[node], &g_node_border[node]);
        g_node_color_tag[node] = g_color_serial;
        return;
    }
    DrawColor col = tm_color_lch(light ? 0.84f : 0.48f, 0.07f, 250.0f, 255);
    f32 cboost = Clamp(0.60f, st->chroma_boost > 0.0f ? st->chroma_boost : 1.0f, 1.50f);
    switch (lens) {
        case TREEMAP_LENS_DIRECTORY: {
            if (!have_dir_hue) {
                col = light ? tm_color_lch(0.88f, 0.022f, 252.0f, 255)
                            : tm_color_lch(0.45f, 0.032f, 252.0f, 255);
                break;
            }
            i32 clamped_depth = Min(subdep, 4);
            f32 hue = dir_hue;
            f32 L = light ? Clamp(0.77f, 0.86f - (f32)clamped_depth * 0.018f, 0.89f)
                          : Clamp(0.38f, 0.48f - (f32)clamped_depth * 0.018f, 0.54f);
            f32 base_c = light ? (is_bin ? 0.038f : 0.082f)
                               : (is_bin ? 0.055f : 0.112f);
            f32 C = light ? Clamp(0.025f, base_c * cboost, 0.15f)
                          : Clamp(0.03f, base_c * cboost, 0.21f);
            col = tm_color_lch(L, C, hue, 255);
            break;
        }
        case TREEMAP_LENS_ACTIVITY: {
            if (!st->git_repo || g_git_max_commits == 0 || g_git_commits_node[node] == 0) {
                col = tm_heat_color(0, light);
            } else {
                f32 ratio = oklab__log2f(1.0f + (f32)g_git_commits_node[node]) /
                            oklab__log2f(1.0f + (f32)g_git_max_commits);
                i32 bucket = Clamp(1, (i32)(Clamp(0.0f, ratio, 1.0f) * 64.0f + 0.5f), 64);
                col = tm_heat_color(bucket, light);
                if (cboost != 1.0f) col = oklab_adjust(col, 0.0f, cboost);
            }
            break;
        }
        case TREEMAP_LENS_RECENCY: {
            if (!st->git_repo) {
                col = tm_recency_color(0, light);
            } else if (g_git_last_node[node] == 0) {
                if (g_git_status_node[node] == TM_GIT_UNTRACKED ||
                    g_git_status_node[node] == TM_GIT_ADDED) {
                    col = tm_recency_color(64, light);
                } else {
                    col = tm_recency_color(0, light);
                }
            } else {
                u32 age_sec = g_git_sum_app.now > g_git_last_node[node]
                    ? g_git_sum_app.now - g_git_last_node[node] : 0;
                f32 age_hours = (f32)age_sec / 3600.0f;
                f32 freshness = 1.0f -
                    (oklab__log2f(1.0f + age_hours) / oklab__log2f(1.0f + 24.0f * 365.0f));
                i32 bucket = Clamp(0, (i32)(Clamp(0.0f, freshness, 1.0f) * 64.0f + 0.5f), 64);
                col = tm_recency_color(bucket, light);
                if (cboost != 1.0f) col = oklab_adjust(col, 0.0f, cboost);
            }
            break;
        }
        case TREEMAP_LENS_GIT_DIFF:
            col = tm_git_color(st, g_git_status_node[node], g_git_add_node[node], g_git_del_node[node]);
            break;
        case TREEMAP_LENS_REPETITION:
            col = tm_repeat_color(ln, light);
            break;
        case TREEMAP_LENS_COUPLING: {
            u32 max_score = g_lens_sum.max_fan_in * 2u + g_lens_sum.max_fan_out;
            u32 score = ln ? ((u32)ln->fan_in * 2u + (u32)ln->fan_out) : 0u;
            if (max_score == 0u || score == 0u) {
                col = tm_coupling_color(0, light);
            } else {
                f32 ratio = oklab__log2f(1.0f + (f32)score) /
                            oklab__log2f(1.0f + (f32)max_score);
                i32 bucket = Clamp(1, (i32)(Clamp(0.0f, ratio, 1.0f) * 64.0f + 0.5f), 64);
                col = tm_coupling_color(bucket, light);
                if (cboost != 1.0f) col = oklab_adjust(col, 0.0f, cboost);
            }
            break;
        }
        case TREEMAP_LENS_LINTER: {
            if (!ln || ln->lint_checked == 0) {
                col = tm_lint_flat_color(0, light);
            } else if (ln->lint_checked == 3) {
                col = tm_lint_flat_color(3, light);
            } else if (ln->lint_total == 0) {
                col = tm_lint_flat_color(ln->lint_checked, light);
            } else {
                u32 max_v = g_lens_sum.lint_max_file > 0 ? g_lens_sum.lint_max_file : 1u;
                u32 scale_max = Max(max_v, 24u);
                f32 ratio = oklab__log2f(1.0f + (f32)ln->lint_total) /
                            oklab__log2f(1.0f + (f32)scale_max);
                i32 bucket = Clamp(0, (i32)(Clamp(0.0f, ratio, 1.0f) * 64.0f + 0.5f), 64);
                col = tm_lint_ramp_color(bucket, light);
                if (cboost != 1.0f) col = oklab_adjust(col, 0.0f, cboost);
            }
            break;
        }
        default:
            col = tm_filetype_key_color(name, is_bin, light, cboost);
            break;
    }
    g_node_body[node] = col;
    g_node_hdr[node] = col;
    g_node_border[node] = col;
    g_node_color_tag[node] = g_color_serial;
}

static i32 tm_is_c_like(const char *path) {
    const char *dot = cstr_find_last_char(path, '.');
    if (!dot) return 0;
    return cstr_eq_nocase(dot, ".c") || cstr_eq_nocase(dot, ".h") ||
           cstr_eq_nocase(dot, ".cpp") || cstr_eq_nocase(dot, ".cc") ||
           cstr_eq_nocase(dot, ".hpp") || cstr_eq_nocase(dot, ".m") ||
           cstr_eq_nocase(dot, ".java") || cstr_eq_nocase(dot, ".js") ||
           cstr_eq_nocase(dot, ".ts");
}

/* ---- Persistence ---- */
static void tm_persist_load(AppState *st, const TreemapServices *svc) {
    g_root_prefs_count = 0;
    if (!svc || !svc->store || !svc->store->load) return;
    TmPersist p;
    usize len = 0;
    if (!svc->store->load("settings.bin", &p, sizeof(p), &len) || len != sizeof(p)) return;
    if (p.magic != TM_PERSIST_MAGIC || p.version != TM_PERSIST_VERSION) return;
    st->lens = Clamp(0, p.lens, TREEMAP_LENS_COUNT - 1);
    st->lens_preview = st->lens;
    st->metric = Clamp(0, p.metric, TM_METRIC_COUNT - 1);
    st->metric_preview = st->metric;
    st->theme_idx = Clamp(0, p.theme_idx, UI_THEME_COUNT - 1);
    st->theme_preview = st->theme_idx;
    st->theme_last = st->theme_idx;
    st->preview_enabled = p.preview_enabled != 0;
    st->git_diff_style = Clamp(0, p.git_diff_style, TM_DIFF_STYLE_COUNT - 1);
    st->git_diff_style_preview = st->git_diff_style;
    st->git_diff_log_scale = p.git_diff_log_scale ? 1 : 0;
    st->git_diff_intensity = clamp_f32(0.50f, p.git_diff_intensity > 0.0f ? p.git_diff_intensity : 1.0f, 1.50f);
    st->git_diff_center_hue = p.git_diff_center_hue > 0.0f ? p.git_diff_center_hue : 68.0f;
    while (st->git_diff_center_hue >= 360.0f) st->git_diff_center_hue -= 360.0f;
    st->git_diff_center_chroma = clamp_f32(0.05f, p.git_diff_center_chroma > 0.0f ? p.git_diff_center_chroma : 0.115f, 0.18f);
    st->chroma_boost = clamp_f32(0.60f, p.chroma_boost > 0.0f ? p.chroma_boost : 1.0f, 1.50f);
    st->split_ratio = clamp_f32(0.22f, p.split_ratio, 0.72f);
    st->anim_speed = clamp_f32(0.0f, p.anim_speed, 3.0f);
    st->dir_color_seed = p.dir_color_seed ? p.dir_color_seed : (u32)TM_DIR_COLOR_SEED_DEFAULT;
    cstr_fmt(st->last_root, sizeof(st->last_root), "%s", p.last_root);
    st->fav_count = Clamp(0, p.fav_count, TM_APP_FAV_MAX);
    for (i32 i = 0; i < st->fav_count; ++i) {
        const char *src = p.favorites[i];
        i32 absolute = src[0] == '/' || src[0] == '\\' || (src[0] && src[1] == ':');
        if (absolute || !p.last_root[0]) {
            cstr_fmt(st->favorites[i], sizeof(st->favorites[i]), "%s", src);
        } else {
            cstr_fmt(st->favorites[i], sizeof(st->favorites[i]), "%s/%s", p.last_root, src);
        }
    }
    st->recent_count = Clamp(0, p.recent_count, TM_APP_RECENT_MAX);
    for (i32 i = 0; i < st->recent_count; ++i) {
        cstr_fmt(st->recents[i], sizeof(st->recents[i]), "%s", p.recents[i]);
    }
    g_root_prefs_count = Clamp(0, p.prefs_count, TM_PREFS_ROOTS_MAX);
    for (i32 i = 0; i < g_root_prefs_count; ++i) {
        g_root_prefs[i] = p.prefs[i];
        g_root_prefs[i].hidden_count = Clamp(0, g_root_prefs[i].hidden_count, TM_HIDDEN_MAX);
        g_root_prefs[i].root[sizeof(g_root_prefs[i].root) - 1] = '\0';
    }
}

static void tm_persist_save(AppState *st, const TreemapServices *svc) {
    if (!st->persist_dirty) return;
    if (!svc || !svc->store || !svc->store->save) {
        st->persist_dirty = 0;
        return;
    }
    TmPersist p;
    MemoryZeroStruct(&p);
    p.magic = TM_PERSIST_MAGIC;
    p.version = TM_PERSIST_VERSION;
    p.lens = st->lens;
    p.metric = st->metric;
    p.theme_idx = st->theme_idx;
    p.preview_enabled = st->preview_enabled;
    p.git_diff_style = st->git_diff_style;
    p.git_diff_log_scale = st->git_diff_log_scale;
    p.git_diff_intensity = st->git_diff_intensity;
    p.git_diff_center_hue = st->git_diff_center_hue;
    p.git_diff_center_chroma = st->git_diff_center_chroma;
    p.chroma_boost = st->chroma_boost;
    p.split_ratio = st->split_ratio;
    p.anim_speed = st->anim_speed;
    p.dir_color_seed = st->dir_color_seed ? st->dir_color_seed : (u32)TM_DIR_COLOR_SEED_DEFAULT;
    cstr_fmt(p.last_root, sizeof(p.last_root), "%s", st->last_root);
    p.fav_count = Clamp(0, st->fav_count, TM_APP_FAV_MAX);
    for (i32 i = 0; i < p.fav_count; ++i) {
        cstr_fmt(p.favorites[i], sizeof(p.favorites[i]), "%s", st->favorites[i]);
    }
    p.recent_count = Clamp(0, st->recent_count, TM_APP_RECENT_MAX);
    for (i32 i = 0; i < p.recent_count; ++i) {
        cstr_fmt(p.recents[i], sizeof(p.recents[i]), "%s", st->recents[i]);
    }
    tm_root_prefs_store(st);
    p.prefs_count = Clamp(0, g_root_prefs_count, TM_PREFS_ROOTS_MAX);
    for (i32 i = 0; i < p.prefs_count; ++i) p.prefs[i] = g_root_prefs[i];
    if (svc->store->save("settings.bin", &p, sizeof(p))) st->persist_dirty = 0;
}

static void tm_sync_last_dir(AppState *st) {
    if (!st || !st->root[0]) return;
    char cur[TM_APP_PATH_MAX];
    if (st->zoom_path[0]) cstr_fmt(cur, sizeof(cur), "%s/%s", st->root, st->zoom_path);
    else cstr_fmt(cur, sizeof(cur), "%s", st->root);
    if (cur[0] && !cstr_eq(st->last_root, cur)) {
        cstr_fmt(st->last_root, sizeof(st->last_root), "%s", cur);
        tm_mark_persist(st);
    }
}

/* ---- Navigation ---- */
static void tm_nav_enter(AppState *st, const char *rel) {
    char target[TM_APP_PATH_MAX];
    cstr_fmt(target, sizeof(target), "%s", rel ? rel : "");
    if (st->nav_len <= 0) {
        st->nav_len = 1;
        st->nav_pos = 0;
        st->nav[0][0] = '\0';
    }
    if (st->nav_pos + 1 >= TM_APP_NAV_MAX) {
        for (i32 i = 1; i < TM_APP_NAV_MAX; ++i) {
            cstr_fmt(st->nav[i - 1], sizeof(st->nav[i - 1]), "%s", st->nav[i]);
        }
        st->nav_pos = TM_APP_NAV_MAX - 2;
        st->nav_len = TM_APP_NAV_MAX - 1;
    }
    st->nav_pos++;
    cstr_fmt(st->nav[st->nav_pos], sizeof(st->nav[st->nav_pos]), "%s", target);
    st->nav_len = st->nav_pos + 1;
    cstr_fmt(st->zoom_path, sizeof(st->zoom_path), "%s", target);
    st->viewer_open = 0;
    st->selected_valid = 0;
    st->hover_valid = 0;
    st->preview_req_valid = 0;
    st->preview_scroll = 0;
    st->menu_kind = TM_MENU_NONE;
    tm_sync_last_dir(st);
}

static i32 tm_nav_back(AppState *st) {
    if (st->viewer_open) {
        st->viewer_open = 0;
        st->viewer_path[0] = '\0';
        st->viewer_scroll = 0;
        return 1;
    }
    if (st->nav_pos > 0) {
        st->nav_pos--;
        cstr_fmt(st->zoom_path, sizeof(st->zoom_path), "%s", st->nav[st->nav_pos]);
        st->selected_valid = 0;
        st->hover_valid = 0;
        st->preview_req_valid = 0;
        st->preview_scroll = 0;
        st->menu_kind = TM_MENU_NONE;
        tm_sync_last_dir(st);
        return 1;
    }
    if (st->zoom_path[0]) {
        st->zoom_path[0] = '\0';
        st->selected_valid = 0;
        st->hover_valid = 0;
        st->preview_req_valid = 0;
        st->preview_scroll = 0;
        tm_sync_last_dir(st);
        return 1;
    }
    return 0;
}

static i32 tm_nav_forward(AppState *st) {
    if (st->viewer_open) return 0;
    if (st->nav_pos + 1 < st->nav_len) {
        st->nav_pos++;
        cstr_fmt(st->zoom_path, sizeof(st->zoom_path), "%s", st->nav[st->nav_pos]);
        st->selected_valid = 0;
        st->hover_valid = 0;
        st->preview_req_valid = 0;
        st->preview_scroll = 0;
        tm_sync_last_dir(st);
        return 1;
    }
    return 0;
}

static void tm_path_expand(const TreemapServices *svc, AppState *st, const char *in,
                           char *out, usize cap) {
    out[0] = '\0';
    if (!in || cap == 0) return;
    while (*in == ' ' || *in == '\t') in++;
    usize len = (usize)cstr_len(in);
    while (len > 0 && (in[len - 1] == ' ' || in[len - 1] == '\t')) len--;
    if (len >= 2 && ((in[0] == '"' && in[len - 1] == '"') || (in[0] == '\'' && in[len - 1] == '\''))) {
        in++;
        len -= 2;
    }
    if (len == 0) return;
    char buf[TM_APP_PATH_MAX];
    usize n = len < sizeof(buf) - 1 ? len : sizeof(buf) - 1;
    MemoryCopy(buf, in, n);
    buf[n] = '\0';
    if (buf[0] == '~' && (buf[1] == '/' || buf[1] == '\\' || buf[1] == '\0')) {
        const char *home = (svc && svc->default_root) ? svc->default_root() : "";
        if (home && home[0]) {
            cstr_fmt(out, cap, "%s%s", home, buf + 1);
            return;
        }
    }
    i32 absolute = buf[0] == '/' || buf[0] == '\\' || (buf[0] && buf[1] == ':');
    if (!absolute && st && st->root[0]) {
        cstr_fmt(out, cap, "%s/%s", st->root, buf);
        return;
    }
    if (!absolute && svc && svc->default_root) {
        const char *home = svc->default_root();
        if (home && home[0]) {
            cstr_fmt(out, cap, "%s/%s", home, buf);
            return;
        }
    }
    cstr_fmt(out, cap, "%s", buf);
}

static i32 tm_open_root(AppState *st, const TreemapServices *svc, const char *path, u64 now) {
    (void)now;
    if (!svc || !svc->set_root || !path || !path[0]) return 0;
    char expanded[TM_APP_PATH_MAX];
    tm_path_expand(svc, st, path, expanded, sizeof(expanded));
    if (!expanded[0]) return 0;
    tm_root_prefs_store(st);
    if (!svc->set_root(expanded)) return 0;
    const char *resolved = (svc->current_root ? svc->current_root() : expanded);
    if (!resolved || !resolved[0]) return 0;
    cstr_fmt(st->root, sizeof(st->root), "%s", resolved);
    tm_root_prefs_apply(st, resolved);
    cstr_fmt(st->last_root, sizeof(st->last_root), "%s", resolved);
    st->zoom_path[0] = '\0';
    st->nav_len = 1;
    st->nav_pos = 0;
    st->nav[0][0] = '\0';
    st->viewer_open = 0;
    st->viewer_path[0] = '\0';
    st->viewer_scroll = 0;
    st->selected_valid = 0;
    st->hover_valid = 0;
    st->preview_req_valid = 0;
    st->preview_scroll = 0;
    st->index_gen = 0;
    st->modal = TM_MODAL_NONE;
    st->menu_kind = TM_MENU_NONE;
    st->find_open = 0;
    st->palette_open = 0;
    st->palette_dirty = 1;
    st->modal_focus_req = 0;
    g_layout_valid = 0;
    tm_recent_add(st, resolved);
    tm_mark_persist(st);
    return 1;
}

static void tm_browse_parent(const char *path, char *out, u32 cap);

static void tm_go_up(App *app, AppState *st, const TreemapServices *svc, u64 now) {
    (void)app;
    if (!st) return;
    if (st->zoom_path[0]) {
        const char *p = st->zoom_path;
        const char *slash = cstr_find_last_char(p, '/');
        if (slash && slash > p) {
            char up[TM_APP_PATH_MAX];
            usize n = (usize)(slash - p);
            if (n >= sizeof(up)) n = sizeof(up) - 1;
            MemoryCopy(up, p, n);
            up[n] = '\0';
            tm_nav_enter(st, up);
        } else {
            tm_nav_enter(st, "");
        }
        return;
    }
    if (!st->root[0]) return;
    char parent[TM_APP_PATH_MAX];
    tm_browse_parent(st->root, parent, sizeof(parent));
    if (parent[0] && !cstr_eq(parent, st->root)) {
        if (!tm_open_root(st, svc, parent, now)) {
            tm_set_toast(st, now, "Unable to open parent folder");
        }
    }
}

/* ---- Layout build and animation ---- */
static DrawColor tm_theme_text_on(const DrawColor fill) {
    u32 lum = (u32)fill.r * 54u + (u32)fill.g * 183u + (u32)fill.b * 19u;
    if (lum > 140u * 256u) return draw_color(22, 24, 28, 255);
    return draw_color(246, 246, 246, 255);
}

static i32 tm_rect_contains(DrawRect r, f32 x, f32 y) {
    return x >= (f32)r.x && y >= (f32)r.y && x < (f32)(r.x + r.w) && y < (f32)(r.y + r.h);
}

static void tm_old_hash_clear(void) {
    MemoryZero(g_old_keys, sizeof(g_old_keys));
    MemoryZero(g_old_vals, sizeof(g_old_vals));
}

static void tm_old_hash_insert(u64 hash, u32 index) {
    u64 key = hash ? hash : 1ULL;
    u32 slot = (u32)(key & (TM_OLD_HASH_SIZE - 1));
    for (u32 probe = 0; probe < TM_OLD_HASH_SIZE; ++probe) {
        u32 at = (slot + probe) & (TM_OLD_HASH_SIZE - 1);
        if (g_old_keys[at] == 0) {
            g_old_keys[at] = key;
            g_old_vals[at] = index + 1;
            return;
        }
        if (g_old_keys[at] == key) {
            g_old_vals[at] = index + 1;
            return;
        }
    }
}

static i32 tm_old_hash_find(u64 hash, u32 *out_index) {
    u64 key = hash ? hash : 1ULL;
    u32 slot = (u32)(key & (TM_OLD_HASH_SIZE - 1));
    for (u32 probe = 0; probe < TM_OLD_HASH_SIZE; ++probe) {
        u32 at = (slot + probe) & (TM_OLD_HASH_SIZE - 1);
        if (g_old_keys[at] == 0) return 0;
        if (g_old_keys[at] == key) {
            if (out_index) *out_index = g_old_vals[at] - 1;
            return 1;
        }
    }
    return 0;
}

static i32 tm_anim_enabled(const AppState *st) {
    return st->anim_speed > 0.05f;
}

static u32 tm_anim_duration(const AppState *st, u32 base_ms) {
    f32 speed = clamp_f32(0.1f, st->anim_speed, 3.0f);
    u32 d = (u32)((f32)base_ms / speed);
    return Clamp(40u, d, 1200u);
}

static void tm_rebuild_layout(App *app, AppState *st, const TreemapServices *svc,
                              const FileIndexSnapshot *snap, DrawRect canvas, u64 now_ms,
                              i32 metric) {
    g_scratch.agg_weights = g_agg;
    g_scratch.visit_order = g_visit;
    g_scratch.order_scratch = g_order;
    g_scratch.items = g_items;
    g_scratch.rects = g_rects;
    g_scratch.work = g_work;
    g_scratch.work_cap = (i32)ArrayCount(g_work);

    u32 zoom_node = 0;
    if (snap && st->zoom_path[0]) {
        if (!tm_lookup_node(svc, snap, st->zoom_path, &zoom_node)) {
            st->zoom_path[0] = '\0';
            zoom_node = 0;
            if (st->nav_len > 0) {
                st->nav_pos = 0;
                st->nav_len = 1;
                st->nav[0][0] = '\0';
            }
        }
    }
    u32 count = snap ? snap->node_count : 0;
    if (count > TM_INDEX_MAX_NODES) count = TM_INDEX_MAX_NODES;

    for (u32 i = 0; i < count; ++i) {
        g_hidden_mask[i] = 0;
        g_node_subdepth[i] = 0;
    }
    if (snap && zoom_node < count) {
        for (i32 h = 0; h < Clamp(0, st->hidden_count, TM_HIDDEN_MAX); ++h) {
            u32 hn = 0;
            if (st->hidden_paths[h][0] && tm_lookup_node(svc, snap, st->hidden_paths[h], &hn) &&
                hn > 0 && hn < count && hn != zoom_node) {
                g_hidden_mask[hn] = 1;
            }
        }
        u32 head = 0;
        u32 tail = 0;
        for (u32 c = snap->nodes[zoom_node].first_child; c != 0xffffffffu && c < count;
             c = snap->nodes[c].next_sibling) {
            if (g_hidden_mask[c]) continue;
            if (snap->nodes[c].flags & TM_NODE_DIR) {
                g_node_subdepth[c] = 0;
                if (tail < TM_INDEX_MAX_NODES) g_visit[tail++] = (i32)c;
            }
        }
        while (head < tail) {
            u32 u = (u32)g_visit[head++];
            u8 udep = g_node_subdepth[u];
            for (u32 c = snap->nodes[u].first_child; c != 0xffffffffu && c < count;
                 c = snap->nodes[c].next_sibling) {
                if (g_hidden_mask[c]) continue;
                if (snap->nodes[c].flags & TM_NODE_DIR) {
                    g_node_subdepth[c] = (u8)Min(255, (i32)udep + 1);
                    if (tail < TM_INDEX_MAX_NODES) g_visit[tail++] = (i32)c;
                } else {
                    g_node_subdepth[c] = udep;
                }
            }
        }
    }

    g_mtime_min = 0xffffffffffffffffULL;
    g_mtime_max = 0;
    for (u32 i = 1; i < count; ++i) {
        if (g_hidden_mask[i] || (snap->nodes[i].flags & TM_NODE_DIR)) continue;
        u64 mt = snap->nodes[i].mtime_sec;
        if (mt == 0) continue;
        if (mt < g_mtime_min) g_mtime_min = mt;
        if (mt > g_mtime_max) g_mtime_max = mt;
    }
    if (g_mtime_min == 0xffffffffffffffffULL) g_mtime_min = 0;

    u32 tile_count = 0;
    g_layout_root_total = 0.0;
    if (snap && count > 0 && canvas.w > 0 && canvas.h > 0) {
        for (u32 i = 0; i < count; ++i) {
            const FileIndexNode *src = &snap->nodes[i];
            TreemapNode *dst = &g_nodes[i];
            dst->id = (u64)i;
            dst->parent = src->parent == 0xffffffffu ? -1 : (i32)src->parent;
            dst->first_child = src->first_child == 0xffffffffu ? -1 : (i32)src->first_child;
            dst->next_sibling = src->next_sibling == 0xffffffffu ? -1 : (i32)src->next_sibling;
            dst->is_dir = (src->flags & TM_NODE_DIR) != 0;
            if (dst->is_dir) {
                dst->self_weight = 0.0;
            } else {
                char name[256];
                tm_node_name(snap, i, name, sizeof(name));
                i32 lens_ready = g_lens_gen == snap->generation && i < TM_INDEX_MAX_NODES;
                i32 is_binary = lens_ready ? (g_lens_nodes[i].binary != 0) : tm_is_binary_name(name);
                i32 is_exec = (src->flags & TM_NODE_EXECUTABLE) != 0;
                i32 excluded = 0;
                if (metric == TM_METRIC_BYTES) {
                    excluded = st->hide_binaries && (is_binary || is_exec);
                } else {
                    /* Original Code lines gating: binaries never enter non-bytes metrics. */
                    excluded = is_binary;
                }
                if (excluded) {
                    dst->self_weight = 0.0;
                } else if (metric == TM_METRIC_FILES) {
                    dst->self_weight = 1.0;
                } else if (metric == TM_METRIC_LINES) {
                    if (lens_ready) {
                        u32 lc = g_lens_nodes[i].code_lines;
                        dst->self_weight = lc > 0 ? (f64)lc : 0.0;
                    } else if (i < TM_INDEX_MAX_NODES && g_line_gen == snap->generation &&
                               g_line_counts[i] != TM_LINE_UNKNOWN) {
                        u32 lc = g_line_counts[i];
                        dst->self_weight = lc > 0 ? (f64)lc : 0.0;
                    } else {
                        dst->self_weight = 1.0;
                    }
                } else {
                    dst->self_weight = (f64)src->bytes;
                }
            }
        }
        TreemapConfig cfg;
        MemoryZeroStruct(&cfg);
        cfg.header_h = 21.0f;
        cfg.inset = 3.0f;
        cfg.min_size = 8.0f;
        cfg.max_depth = 8;
        cfg.flat_files = st->hide_wrappers != 0;
        cfg.hidden = g_hidden_mask;
        i32 got = treemap_layout_tree(g_nodes, (i32)count, (i32)zoom_node,
                                      (f32)canvas.x, (f32)canvas.y, (f32)canvas.w, (f32)canvas.h,
                                      cfg, g_tiles, TM_TILE_CAP, &g_scratch);
        if (got < 0) got = 0;
        tile_count = (u32)got;
        if (zoom_node < count) g_layout_root_total = g_scratch.agg_weights[zoom_node];
    }
    g_tile_count = tile_count;
    g_color_serial++;
    if (g_color_serial == 0) g_color_serial = 1;
    tm_git_sync_data(svc, snap, count);

    tm_old_hash_clear();
    for (u32 i = 0; i < g_old_count; ++i) tm_old_hash_insert(g_old[i].hash, i);

    i32 anim = tm_anim_enabled(st) && g_old_count > 0 && g_layout_valid;
    if (anim) {
        u32 changes = 0;
        for (u32 i = 0; i < tile_count; ++i) {
            char path[TM_APP_PATH_MAX];
            path[0] = '\0';
            tm_node_path(svc, snap, (u32)g_tiles[i].node_index, path, sizeof(path));
            u32 oi = 0;
            if (!tm_old_hash_find(tm_hash_path(path), &oi)) changes++;
        }
        if (changes > TM_ANIM_CAP) anim = 0;
    }
    u32 dur_move = tm_anim_duration(st, 190);
    u32 dur_new = tm_anim_duration(st, 210);
    u32 dur_ghost = tm_anim_duration(st, 240);

    static u8 old_used[TM_TILE_CAP];
    MemoryZero(old_used, sizeof(old_used));
    for (u32 i = 0; i < tile_count; ++i) {
        TreemapTile *t = &g_tiles[i];
        g_anim_kind[i] = 0;
        g_anim_ms[i] = 0;
        g_anim_start[i] = now_ms;
        g_anim_fx[i] = t->x;
        g_anim_fy[i] = t->y;
        g_anim_fw[i] = t->w;
        g_anim_fh[i] = t->h;
        g_labels[i][0] = '\0';
        g_subs[i][0] = '\0';
        g_tile_colors[i] = draw_color(80, 80, 80, 255);
        u32 node = (u32)t->node_index;
        if (!snap || node >= snap->node_count) continue;
        char path[TM_APP_PATH_MAX];
        path[0] = '\0';
        tm_node_path(svc, snap, node, path, sizeof(path));
        char name[512];
        tm_node_name(snap, node, name, sizeof(name));
        const FileIndexNode *n = &snap->nodes[node];
        i32 is_dir = (n->flags & TM_NODE_DIR) != 0;
        tm_ensure_node_colors(svc, st, st->lens, snap, node, t->depth);
        g_tile_colors[i] = g_node_body[node];
        (void)is_dir;
        if (anim) {
            u64 hsh = tm_hash_path(path);
            u32 oi = 0;
            if (tm_old_hash_find(hsh, &oi) && oi < g_old_count) {
                old_used[oi] = 1;
                OldTile *o = &g_old[oi];
                i32 moved = f32_abs(o->x - t->x) > 1.0f || f32_abs(o->y - t->y) > 1.0f ||
                            f32_abs(o->w - t->w) > 1.0f || f32_abs(o->h - t->h) > 1.0f;
                if (moved) {
                    g_anim_kind[i] = 1;
                    g_anim_start[i] = now_ms;
                    g_anim_ms[i] = dur_move;
                    g_anim_fx[i] = o->x;
                    g_anim_fy[i] = o->y;
                    g_anim_fw[i] = o->w;
                    g_anim_fh[i] = o->h;
                }
            } else {
                g_anim_kind[i] = 2;
                g_anim_start[i] = now_ms;
                g_anim_ms[i] = dur_new;
                f32 cx = t->x + t->w * 0.5f;
                f32 cy = t->y + t->h * 0.5f;
                f32 sw = t->w * 0.82f;
                f32 sh = t->h * 0.82f;
                g_anim_fx[i] = cx - sw * 0.5f;
                g_anim_fy[i] = cy - sh * 0.5f;
                g_anim_fw[i] = sw;
                g_anim_fh[i] = sh;
            }
        }
    }
    tm_relabel_tiles(app, st, svc, snap, Clamp(0, st->lens_preview, TREEMAP_LENS_COUNT - 1), metric);
    if (anim) {
        g_ghost_count = 0;
        for (u32 i = 0; i < g_old_count && g_ghost_count < TM_ANIM_CAP; ++i) {
            if (old_used[i]) continue;
            GhostTile *gh = &g_ghosts[g_ghost_count++];
            MemoryZeroStruct(gh);
            gh->x = g_old[i].x;
            gh->y = g_old[i].y;
            gh->w = g_old[i].w;
            gh->h = g_old[i].h;
            cstr_fmt(gh->label, sizeof(gh->label), "%s", g_old[i].label);
            gh->color = g_old[i].color;
            gh->start_ms = now_ms;
            gh->ms = dur_ghost;
        }
    } else {
        g_ghost_count = 0;
    }

    g_old_count = 0;
    for (u32 i = 0; i < tile_count && i < TM_TILE_CAP; ++i) {
        TreemapTile *t = &g_tiles[i];
        OldTile *o = &g_old[g_old_count++];
        MemoryZeroStruct(o);
        o->x = t->x;
        o->y = t->y;
        o->w = t->w;
        o->h = t->h;
        cstr_fmt(o->label, sizeof(o->label), "%s", g_labels[i]);
        o->color = g_tile_colors[i];
        char path[TM_APP_PATH_MAX];
        path[0] = '\0';
        tm_node_path(svc, snap, (u32)t->node_index, path, sizeof(path));
        o->hash = tm_hash_path(path);
    }
    g_layout_gen = snap ? snap->generation : 0;
    cstr_fmt(g_layout_zoom, sizeof(g_layout_zoom), "%s", st->zoom_path);
    g_layout_w = canvas.w;
    g_layout_h = canvas.h;
    g_layout_x = canvas.x;
    g_layout_y = canvas.y;
    g_layout_metric = metric;
    g_layout_valid = 1;
}


static f32 tm_ease_out(f32 t) {
    t = Clamp(0.0f, t, 1.0f);
    return 1.0f - (1.0f - t) * (1.0f - t);
}

static i32 tm_animations_step(AppState *st, u64 now_ms, f32 *out_x, f32 *out_y, f32 *out_w, f32 *out_h,
                              u32 i) {
    TreemapTile *t = &g_tiles[i];
    *out_x = t->x;
    *out_y = t->y;
    *out_w = t->w;
    *out_h = t->h;
    if (g_anim_kind[i] == 0 || g_anim_ms[i] == 0) return 0;
    u64 elapsed = now_ms > g_anim_start[i] ? now_ms - g_anim_start[i] : 0;
    if (elapsed >= g_anim_ms[i]) {
        g_anim_kind[i] = 0;
        return 0;
    }
    f32 k = tm_ease_out((f32)elapsed / (f32)g_anim_ms[i]);
    *out_x = g_anim_fx[i] + (t->x - g_anim_fx[i]) * k;
    *out_y = g_anim_fy[i] + (t->y - g_anim_fy[i]) * k;
    *out_w = g_anim_fw[i] + (t->w - g_anim_fw[i]) * k;
    *out_h = g_anim_fh[i] + (t->h - g_anim_fh[i]) * k;
    (void)st;
    return 1;
}

static void tm_purge_ghosts(u64 now_ms) {
    u32 keep = 0;
    for (u32 i = 0; i < g_ghost_count; ++i) {
        u64 elapsed = now_ms > g_ghosts[i].start_ms ? now_ms - g_ghosts[i].start_ms : 0;
        if (elapsed < g_ghosts[i].ms) {
            if (keep != i) g_ghosts[keep] = g_ghosts[i];
            keep++;
        }
    }
    g_ghost_count = keep;
}

/* ---- UI geometry ---- */
static void tm_text_click_open(AppState *st, const TreemapServices *svc, const char *path) {
    if (!path || !path[0]) return;
    const FileIndexSnapshot *snap = svc && svc->files ? svc->files->acquire() : NULL;
    u32 node = 0;
    i32 is_dir = 0;
    if (snap && tm_lookup_node(svc, snap, path, &node)) is_dir = (snap->nodes[node].flags & TM_NODE_DIR) != 0;
    if (snap) svc->files->release(snap);
    if (is_dir) {
        tm_nav_enter(st, path);
    } else {
        cstr_fmt(st->selected_path, sizeof(st->selected_path), "%s", path);
        st->selected_valid = 1;
        cstr_fmt(st->viewer_path, sizeof(st->viewer_path), "%s", path);
        st->viewer_open = 1;
        st->viewer_scroll = 0;
        st->viewer_click_ms = 0;
        st->preview_req_valid = 0;
    }
}

static void tm_ui_open_folder_modal(App *app, AppState *st);
static void tm_hidden_add(App *app, AppState *st, const char *path);
static void tm_parent_path(const char *path, char *out, u32 cap);

static void tm_after_state_undo(AppState *st) {
    st->lens_preview = st->lens;
    st->metric_preview = st->metric;
    st->theme_preview = st->theme_idx;
    st->git_diff_style_preview = st->git_diff_style;
    st->preview_req_valid = 0;
    st->last_undo_kind = 1;
    g_layout_valid = 0;
    g_color_serial++;
    if (g_color_serial == 0) g_color_serial = 1;
    tm_mark_persist(st);
}

static void tm_submit_journal(AppState *st, const TreemapServices *svc, i32 kind) {
    if (!svc || !svc->ops) return;
    u64 oid = kind == TM_FILEOP_REDO ? svc->ops->redo() : svc->ops->undo();
    if (!oid) return;
    st->op_id = oid;
    st->op_seen_state = TM_FILEOP_STATE_RUNNING;
    st->op_seen_kind = (u32)kind;
    st->op_reported = 0;
    st->op_pid = 0;
    st->last_undo_kind = 2;
}

/* One undo/redo step: prefer whichever kind of action happened most recently.
 * Text focus always routes to the toolkit stack so edits can be undone. */
static void tm_undo_redo(App *app, AppState *st, const TreemapServices *svc, i32 redo, u64 now) {
    i32 prefer_state = ui_has_text_focus(app) || st->last_undo_kind != 2;
    i32 file_ok = svc && svc->ops && (redo ? svc->ops->can_redo() > 0 : svc->ops->can_undo() > 0);
    if (prefer_state) {
        if (undo_perform(app, redo ? 1 : 0)) {
            tm_after_state_undo(st);
            return;
        }
        if (file_ok) {
            tm_submit_journal(st, svc, redo ? TM_FILEOP_REDO : TM_FILEOP_UNDO);
            return;
        }
    } else {
        if (file_ok) {
            tm_submit_journal(st, svc, redo ? TM_FILEOP_REDO : TM_FILEOP_UNDO);
            return;
        }
        if (undo_perform(app, redo ? 1 : 0)) {
            tm_after_state_undo(st);
            return;
        }
    }
    tm_set_toast(st, now, redo ? "Nothing to redo" : "Nothing to undo");
}

static void tm_execute_cmd(App *app, AppState *st, const TreemapServices *svc, i32 id, u64 now) {
    if (id == TM_CFG_TOGGLE_PREVIEW) {
        undo_push(app, &st->preview_enabled, sizeof(st->preview_enabled));
        st->preview_enabled = !st->preview_enabled;
        undo_commit(app);
        tm_mark_persist(st);
        return;
    }
    if (id == TM_CFG_PIN) {
        if (st->root[0]) tm_fav_toggle_feedback(st, st->root, now);
        return;
    }
    if (id == TM_CFG_OPEN_FOLDER) {
        tm_ui_open_folder_modal(app, st);
        st->palette_open = 0;
        return;
    }
    if (id == TM_CFG_OPTIONS) {
        st->modal = TM_MODAL_OPTIONS;
        st->palette_open = 0;
        return;
    }
    if (id == TM_CFG_HELP) {
        st->modal = TM_MODAL_HELP;
        st->palette_open = 0;
        return;
    }
    if (id == TM_CFG_PARENT) {
        tm_go_up(app, st, svc, now);
        return;
    }
    if (id == TM_CFG_METRIC_BYTES || id == TM_CFG_METRIC_FILES || id == TM_CFG_METRIC_LINES) {
        undo_push(app, &st->metric, sizeof(st->metric));
        st->metric = id == TM_CFG_METRIC_BYTES ? TM_METRIC_BYTES
                     : (id == TM_CFG_METRIC_FILES ? TM_METRIC_FILES : TM_METRIC_LINES);
        st->metric_preview = st->metric;
        undo_commit(app);
        tm_mark_persist(st);
        return;
    }
    if (id == TM_CFG_RESCAN) {
        if (svc && svc->files) svc->files->request_rescan();
        tm_set_toast(st, now, "Rescan started");
        return;
    }
    if (id == TM_CFG_UNDO) {
        tm_undo_redo(app, st, svc, 0, now);
        return;
    }
    if (id == TM_CFG_REDO) {
        tm_undo_redo(app, st, svc, 1, now);
        return;
    }
    if (id == TM_CFG_EMPTY_TRASH) {
        st->modal = TM_MODAL_EMPTY_TRASH;
        st->palette_open = 0;
        return;
    }
    if (id == TM_CFG_HIDE_WRAPPERS) {
        undo_push(app, &st->hide_wrappers, sizeof(st->hide_wrappers));
        st->hide_wrappers = st->hide_wrappers ? 0 : 1;
        undo_commit(app);
        g_layout_valid = 0;
        tm_mark_persist(st);
        return;
    }
    if (id == TM_CFG_HIDE_BINARIES) {
        undo_push(app, &st->hide_binaries, sizeof(st->hide_binaries));
        st->hide_binaries = st->hide_binaries ? 0 : 1;
        undo_commit(app);
        g_layout_valid = 0;
        tm_mark_persist(st);
        return;
    }
    if (id == TM_CFG_UNHIDE_ALL) {
        if (st->hidden_count > 0) {
            undo_push(app, &st->hidden_count, sizeof(st->hidden_count));
            undo_push(app, st->hidden_paths, sizeof(st->hidden_paths));
            st->hidden_count = 0;
            undo_commit(app);
            g_layout_valid = 0;
            st->preview_req_valid = 0;
            tm_mark_persist(st);
        }
        return;
    }
    if (id == TM_CFG_HIDE_SELECTED) {
        if (!st->selected_valid || !st->selected_path[0]) {
            tm_set_toast(st, now, "Select a file or folder first");
            return;
        }
        if (cstr_eq(st->selected_path, st->zoom_path)) {
            tm_set_toast(st, now, "Cannot hide the open folder");
            return;
        }
        tm_hidden_add(app, st, st->selected_path);
        return;
    }
    if (id == TM_CFG_HIDE_FOLDER) {
        if (!st->zoom_path[0]) {
            tm_set_toast(st, now, "Zoom into a folder to hide it");
            return;
        }
        char target[TM_HIDDEN_PATH_MAX];
        cstr_fmt(target, sizeof(target), "%s", st->zoom_path);
        char up[TM_APP_PATH_MAX];
        tm_parent_path(target, up, sizeof(up));
        tm_nav_enter(st, up[0] ? up : "");
        tm_hidden_add(app, st, target);
        return;
    }
    if (id == TM_CFG_ANIM) {
        undo_push(app, &st->anim_speed, sizeof(st->anim_speed));
        st->anim_speed = st->anim_speed > 0.05f ? 0.0f : 1.0f;
        undo_commit(app);
        tm_mark_persist(st);
        return;
    }
    if (id == TM_CFG_RANDOMIZE_COLORS) {
        undo_push(app, &st->dir_color_seed, sizeof(st->dir_color_seed));
        st->dir_color_seed = tm_next_dir_color_seed(st->dir_color_seed, now);
        undo_commit(app);
        g_color_serial++;
        if (g_color_serial == 0) g_color_serial = 1;
        tm_mark_persist(st);
        tm_set_toast(st, now, "Folder colors randomized");
        return;
    }
    if (id >= TM_CFG_LENS_BASE && id < TM_CFG_LENS_BASE + TREEMAP_LENS_COUNT) {
        undo_push(app, &st->lens, sizeof(st->lens));
        st->lens = id - TM_CFG_LENS_BASE;
        st->lens_preview = st->lens;
        undo_commit(app);
        st->preview_req_valid = 0;
        tm_mark_persist(st);
        return;
    }
    if (id == TM_CFG_RENAME || id == TM_CFG_MOVE || id == TM_CFG_TRASH || id == TM_CFG_PERM_DELETE) {
        if (!st->selected_valid || !st->selected_path[0]) {
            tm_set_toast(st, now, "Select a file or folder first");
            return;
        }
        if (id == TM_CFG_RENAME) {
            st->modal = TM_MODAL_RENAME;
            cstr_fmt(st->modal_path, sizeof(st->modal_path), "%s", st->selected_path);
            cstr_fmt(st->modal_input, sizeof(st->modal_input), "%s", tm_basename(st->selected_path));
            st->modal_focus_req = 1;
        } else if (id == TM_CFG_MOVE) {
            st->modal = TM_MODAL_MOVE;
            cstr_fmt(st->modal_path, sizeof(st->modal_path), "%s", st->selected_path);
            cstr_fmt(st->modal_input, sizeof(st->modal_input), "%s", st->zoom_path[0] ? st->zoom_path : ".");
            st->modal_focus_req = 1;
        } else if (id == TM_CFG_TRASH) {
            FileOpRequest req;
            MemoryZeroStruct(&req);
            req.kind = TM_FILEOP_TRASH;
            cstr_fmt(req.src, sizeof(req.src), "%s", st->selected_path);
            u64 oid = (svc && svc->ops) ? svc->ops->submit(&req) : 0;
            if (oid) {
                st->op_id = oid;
                st->op_reported = 0;
                st->op_seen_kind = TM_FILEOP_TRASH;
            } else {
                tm_set_toast(st, now, "Cannot start trash operation");
            }
        } else {
            st->modal = TM_MODAL_PERM_DELETE;
            cstr_fmt(st->modal_path, sizeof(st->modal_path), "%s", st->selected_path);
        }
        st->palette_open = 0;
    }
}

/* ---- Modal confirm ---- */
static void tm_submit_simple(AppState *st, const TreemapServices *svc, i32 kind, const char *src,
                             const char *dst, u64 now) {
    FileOpRequest req;
    MemoryZeroStruct(&req);
    req.kind = kind;
    cstr_fmt(req.src, sizeof(req.src), "%s", src ? src : "");
    cstr_fmt(req.dst, sizeof(req.dst), "%s", dst ? dst : "");
    u64 oid = (svc && svc->ops) ? svc->ops->submit(&req) : 0;
    if (!oid) {
        tm_set_toast(st, now, "File operation unavailable");
        return;
    }
    st->op_id = oid;
    st->op_seen_state = TM_FILEOP_STATE_RUNNING;
    st->op_seen_kind = (u32)kind;
    st->op_reported = 0;
    st->op_pid = 0;
}

static void tm_modal_confirm(AppState *st, const TreemapServices *svc, u64 now) {
    if (st->modal == TM_MODAL_ROOT) {
        if (!st->modal_input[0]) {
            tm_set_toast(st, now, "Enter a folder path");
            return;
        }
        if (tm_open_root(st, svc, st->modal_input, now)) {
            st->modal = TM_MODAL_NONE;
                    } else {
            tm_set_toast(st, now, "Unable to open that folder");
        }
    } else if (st->modal == TM_MODAL_RENAME) {
        if (!st->modal_input[0] || cstr_find(st->modal_input, "/") || cstr_find(st->modal_input, "\\")) {
            tm_set_toast(st, now, "Invalid name");
            return;
        }
        tm_submit_simple(st, svc, TM_FILEOP_RENAME, st->modal_path, st->modal_input, now);
        st->modal = TM_MODAL_NONE;
            } else if (st->modal == TM_MODAL_MOVE) {
        if (!st->modal_input[0]) {
            tm_set_toast(st, now, "Enter a destination folder");
            return;
        }
        tm_submit_simple(st, svc, TM_FILEOP_MOVE, st->modal_path, st->modal_input, now);
        st->modal = TM_MODAL_NONE;
            } else if (st->modal == TM_MODAL_PERM_DELETE) {
        tm_submit_simple(st, svc, TM_FILEOP_DELETE_PERMANENT, st->modal_path, "", now);
        st->modal = TM_MODAL_NONE;
            } else if (st->modal == TM_MODAL_EMPTY_TRASH) {
        tm_submit_simple(st, svc, TM_FILEOP_EMPTY_TRASH, "", "", now);
        st->modal = TM_MODAL_NONE;
            }
}

/* ---- Draw helpers ---- */
static void tm_draw_code_line(App *app, const char *line, i32 len, f32 x, f32 y, DrawRect clip,
                              i32 syntax) {
    const UITheme *th = ui_theme();
    char buf[512];
    i32 n = 0;
    for (i32 i = 0; i < len && n < (i32)sizeof(buf) - 1; ++i) {
        char ch = line[i];
        if (ch == '\t') {
            for (i32 k = 0; k < 4 && n < (i32)sizeof(buf) - 1; ++k) buf[n++] = ' ';
        } else if (ch != '\r') {
            buf[n++] = ch;
        }
    }
    buf[n] = '\0';
    if (!syntax || n == 0) {
        app_text(app, x, y, clip, th->text, UI_MONO, "%s", buf);
        return;
    }
    u8 tags[256];
    u32 starts[257];
    i32 cap = n < 256 ? n : 256;
    i32 nt = fastc_lex_c(buf, cap, tags, starts, 256, NULL);
    if (nt <= 0) {
        app_text(app, x, y, clip, th->text, UI_MONO, "%s", buf);
        return;
    }
    f32 cx = x;
    for (i32 t = 0; t < nt && t < 256; ++t) {
        i32 s = (i32)starts[t];
        i32 e = (i32)starts[t + 1];
        if (s < 0) s = 0;
        if (e > n) e = n;
        if (e <= s) continue;
        DrawColor col = th->text;
        switch (tags[t]) {
            case FASTC_TOK_KEYWORD: col = draw_color(120, 170, 255, 255); break;
            case FASTC_TOK_STRING: col = draw_color(130, 205, 150, 255); break;
            case FASTC_TOK_COMMENT: col = th->text_muted; break;
            case FASTC_TOK_NUMBER: col = draw_color(230, 170, 100, 255); break;
            case FASTC_TOK_PREPROC: col = draw_color(190, 145, 230, 255); break;
            case FASTC_TOK_PUNCT: col = th->text_dim; break;
            default: break;
        }
        char seg[256];
        i32 sl = e - s;
        if (sl > (i32)sizeof(seg) - 1) sl = (i32)sizeof(seg) - 1;
        MemoryCopy(seg, buf + s, (usize)sl);
        seg[sl] = '\0';
        app_text(app, cx, y, clip, col, UI_MONO, "%s", seg);
        f32 w = app->host && app->host->measure_text
            ? app->host->measure_text(5, (f32)app->text.size, seg, sl) : (f32)sl * 7.4f;
        cx += w;
        if (cx > (f32)(clip.x + clip.w) + 20.0f) break;
    }
}

static void tm_draw_text_lines(App *app, const char *text, u32 text_len, u32 line_count,
                               const char *path, i32 *scroll, DrawRect area, i32 diff, i32 show_gutter) {
    const UITheme *th = ui_theme();
    if (!text) text = "";
    i32 row_h = 17;
    i32 rows = area.h / row_h;
    if (rows < 1) rows = 1;
    i32 total = (i32)line_count;
    i32 max_scroll = total > rows ? total - rows : 0;
    if (*scroll > max_scroll) *scroll = max_scroll;
    if (*scroll < 0) *scroll = 0;
    i32 syntax = !diff && tm_is_c_like(path);
    i32 gutter = show_gutter ? 46 : 4;
    const u8 *p = (const u8 *)text;
    const u8 *end = p + text_len;
    i32 line_no = 1;
    for (i32 skip = 0; skip < *scroll && p < end; ++skip) {
        while (p < end && *p != '\n') p++;
        if (p < end) p++;
        line_no++;
    }
    for (i32 row = 0; row < rows && p <= end; ++row) {
        const u8 *line = p;
        while (p < end && *p != '\n') p++;
        i32 len = (i32)(p - line);
        if (p < end && *p == '\n') p++;
        if (len == 0 && row > 0 && p > end) break;
        f32 y = (f32)(area.y + 4 + row * row_h);
        if (diff && len > 0) {
            char first = (char)line[0];
            i32 plus = first == '+' && !(len >= 3 && line[1] == '+' && line[2] == '+');
            i32 minus = first == '-' && !(len >= 3 && line[1] == '-' && line[2] == '-');
            if (plus) app_rect(app, (f32)area.x, y - 1.0f, (f32)area.w, (f32)row_h,
                               draw_color(50, 150, 90, 46));
            else if (minus) app_rect(app, (f32)area.x, y - 1.0f, (f32)area.w, (f32)row_h,
                                     draw_color(190, 70, 70, 46));
        }
        DrawRect clip = draw_rect(area.x + gutter, area.y, Max(0, area.w - gutter - 2), area.h);
        if (show_gutter) {
            char num[16];
            cstr_fmt(num, sizeof(num), "%d", line_no);
            app_text(app, (f32)(area.x + 6), y, area, th->text_dim, UI_MONO, "%s", num);
        }
        tm_draw_code_line(app, (const char *)line, len, (f32)(area.x + gutter), y, clip, syntax);
        line_no++;
        if (len == 0 && p >= end) break;
    }
    if (*scroll < max_scroll) {
        app_rect(app, (f32)(area.x + area.w - 5), (f32)(area.y + 2), 2.0f,
                 (f32)Max(12, (area.h * rows) / Max(1, total)), th->text_dim);
    }
}

static void tm_fit_rect(i32 iw, i32 ih, DrawRect area, DrawRect *out) {
    if (iw <= 0 || ih <= 0) {
        *out = draw_rect(area.x, area.y, 0, 0);
        return;
    }
    f32 sx = (f32)area.w / (f32)iw;
    f32 sy = (f32)area.h / (f32)ih;
    f32 s = sx < sy ? sx : sy;
    f32 w = (f32)iw * s;
    f32 h = (f32)ih * s;
    *out = draw_rect(area.x + (i32)(((f32)area.w - w) * 0.5f),
                     area.y + (i32)(((f32)area.h - h) * 0.5f),
                     (i32)w, (i32)h);
}

static void tm_draw_preview_body(App *app, AppState *st, const PreviewSnapshot *pv, DrawRect area,
                                 i32 *scroll, i32 is_viewer) {
    const UITheme *th = ui_theme();
    app_rect(app, (f32)area.x, (f32)area.y, (f32)area.w, (f32)area.h, th->sunken_bg);
    if (!pv) {
        app_text(app, (f32)(area.x + 12), (f32)(area.y + 12), area, th->text_muted, 0,
                 "Hover or select a file to preview.");
        return;
    }
    if (pv->state == TM_PREVIEW_STATE_LOADING || pv->state == TM_PREVIEW_STATE_IDLE) {
        app_text(app, (f32)(area.x + 12), (f32)(area.y + 12), area, th->text_muted, 0, "Loading preview...");
        return;
    }
    if (pv->state == TM_PREVIEW_STATE_ERROR) {
        app_text(app, (f32)(area.x + 12), (f32)(area.y + 12), area, th->err, 0, "%s",
                 pv->message[0] ? pv->message : "Preview error");
        return;
    }
    if (pv->kind == TM_PREVIEW_KIND_IMAGE) {
        i32 iw = (i32)pv->image_w;
        i32 ih = (i32)pv->image_h;
        DrawRect fit;
        DrawRect inner = draw_rect(area.x + 8, area.y + 8, Max(1, area.w - 16), Max(1, area.h - 16));
        tm_fit_rect(iw, ih, inner, &fit);
        app_rect(app, (f32)area.x, (f32)area.y, (f32)area.w, (f32)area.h, draw_color(24, 26, 30, 255));
        if (fit.w > 0 && fit.h > 0) {
            app_image(app, pv->image_id, fit, draw_color(255, 255, 255, 255));
        }
        if (pv->detail && pv->detail[0]) {
            app_text(app, (f32)(area.x + 8), (f32)(area.y + 6), area, th->text_muted, 0, "%s", pv->detail);
        }
        return;
    }
    if (pv->kind == TM_PREVIEW_KIND_BINARY) {
        i32 info_h = Min(area.h / 2, 150);
        DrawRect info = draw_rect(area.x + 8, area.y + 6, Max(1, area.w - 16), Max(1, info_h));
        app_text(app, (f32)info.x, (f32)info.y, info, th->text, UI_MONO, "%s",
                 pv->detail ? pv->detail : "");
        DrawRect hex = draw_rect(area.x + 4, area.y + info_h + 8, Max(1, area.w - 8),
                                 Max(1, area.h - info_h - 12));
        u32 lines = 0;
        if (pv->text) {
            for (u32 i = 0; i < pv->text_len; ++i) {
                if (pv->text[i] == '\n') lines++;
            }
            lines++;
        }
        tm_draw_text_lines(app, pv->text, pv->text_len, lines, "", scroll, hex, 0, 0);
        return;
    }
    if (pv->kind == TM_PREVIEW_KIND_DIR) {
        u32 lines = 0;
        if (pv->detail) {
            for (u32 i = 0; i < (u32)cstr_len(pv->detail); ++i) {
                if (pv->detail[i] == '\n') lines++;
            }
            lines++;
        }
        tm_draw_text_lines(app, pv->detail, pv->detail ? (u32)cstr_len(pv->detail) : 0,
                           lines, "", scroll, area, 0, 0);
        return;
    }
    if (pv->kind == TM_PREVIEW_KIND_DIFF) {
        tm_draw_text_lines(app, pv->text, pv->text_len, pv->line_count, pv->path, scroll, area, 1, 0);
        return;
    }
    tm_draw_text_lines(app, pv->text, pv->text_len, pv->line_count, pv->path, scroll, area, 0, 1);
    (void)is_viewer;
    (void)st;
}

/* ---- Overlay drawing ---- */
static i32 tm_split_cmd(char *line, char **argv, i32 max) {
    i32 n = 0;
    char *p = line;
    while (*p && n < max) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (!*p) break;
        char *dst = p;
        char *start = dst;
        if (*p == '"' || *p == '\'') {
            char q = *p++;
            while (*p && *p != q) {
                if (*p == '\\' && p[1]) p++;
                *dst++ = *p++;
            }
            if (*p == q) p++;
        } else {
            while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
                if (*p == '\\' && p[1]) p++;
                *dst++ = *p++;
            }
            if (*p) p++;
        }
        *dst = '\0';
        argv[n++] = start;
    }
    return n;
}

static i32 tm_arg_pos(i32 argc, char **argv, i32 which) {
    i32 seen = 0;
    for (i32 i = 0; i < argc; ++i) {
        if (!argv[i] || !argv[i][0] || argv[i][0] == '-') continue;
        if (seen == which) return i;
        seen++;
    }
    return -1;
}

static void tm_exec_control(App *app, AppState *st, const TreemapServices *svc, char *line,
                            char *reply, u32 reply_cap) {
    (void)app;
    reply[0] = '\0';
    char work[2048];
    cstr_fmt(work, sizeof(work), "%s", line);
    char *argv[12];
    i32 argc = tm_split_cmd(work, argv, 12);
    if (argc <= 0) {
        cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"empty command\"}");
        return;
    }
    const char *cmd = argv[0];
    char **args = argv + 1;
    i32 nargs = argc - 1;
    u64 now = tm_now_ms(&app->input);
    if (cstr_eq(cmd, "hover")) {
        i32 ai = tm_arg_pos(nargs, args, 0);
        i32 bi = tm_arg_pos(nargs, args, 1);
        if (ai < 0 || bi < 0) {
            cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"hover requires x and y\"}");
            return;
        }
        const char *ex = NULL;
        i64 cx = cstr_parse_i64_prefix(args[ai], &ex);
        i64 cy = cstr_parse_i64_prefix(args[bi], &ex);
        app->input.mouse_x = (f32)cx;
        app->input.mouse_y = (f32)cy;
        app->input.has_events = 1;
        cstr_fmt(reply, reply_cap, "hovered %lld %lld", cx, cy);
        return;
    }
    if (cstr_eq(cmd, "key")) {
        i32 ai = tm_arg_pos(nargs, args, 0);
        if (ai < 0) {
            cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"key requires a name\"}");
            return;
        }
        const char *kn = args[ai];
        i32 key = 0;
        if (cstr_eq(kn, "esc") || cstr_eq(kn, "escape")) key = KEY_ESCAPE;
        else if (cstr_eq(kn, "enter")) key = KEY_ENTER;
        else if (cstr_eq(kn, "delete")) key = KEY_DELETE;
        else if (cstr_eq(kn, "backspace")) key = KEY_BACKSPACE;
        else if (cstr_eq(kn, "tab")) key = KEY_TAB;
        else if (cstr_eq(kn, "space")) key = KEY_SPACE;
        else if (cstr_eq(kn, "up")) key = KEY_UP;
        else if (cstr_eq(kn, "down")) key = KEY_DOWN;
        else if (cstr_eq(kn, "left")) key = KEY_LEFT;
        else if (cstr_eq(kn, "right")) key = KEY_RIGHT;
        else if (cstr_eq(kn, "pageup")) key = KEY_PAGEUP;
        else if (cstr_eq(kn, "pagedown")) key = KEY_PAGEDOWN;
        else if (cstr_eq(kn, "home")) key = KEY_HOME;
        else if (cstr_eq(kn, "end")) key = KEY_END;
        else if (cstr_eq(kn, "f1")) key = KEY_F1;
        else if (kn[0] && !kn[1]) key = (u8)kn[0];
        if (key <= 0 || key >= 128) {
            cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"unknown key\"}");
            return;
        }
        app->input.keys_went_down[key >> 5] |= (1u << (key & 31));
        app->input.has_events = 1;
        cstr_fmt(reply, reply_cap, "key %s", kn);
        return;
    }
    if (cstr_eq(cmd, "click")) {
        i32 ai = tm_arg_pos(nargs, args, 0);
        i32 bi = tm_arg_pos(nargs, args, 1);
        if (ai < 0 || bi < 0) {
            cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"click requires x and y\"}");
            return;
        }
        const char *ex = NULL;
        i64 cx = cstr_parse_i64_prefix(args[ai], &ex);
        i64 cy = cstr_parse_i64_prefix(args[bi], &ex);
        app->input.mouse_x = (f32)cx;
        app->input.mouse_y = (f32)cy;
        app->input.mouse_went_down |= (1u << MOUSE_BUTTON_LEFT);
        app->input.has_events = 1;
        cstr_fmt(reply, reply_cap, "clicked %lld %lld", cx, cy);
        return;
    }
    if (cstr_eq(cmd, "type")) {
        const char *rest = line;
        while (*rest == ' ') rest++;
        if (cstr_starts_with(rest, "type")) rest += 4;
        if (*rest == ' ') rest++;
        u32 tlen = (u32)cstr_len(rest);
        if (tlen > 0) {
            u32 room = (u32)((i32)sizeof(app->input.text) - (i32)app->input.text_len - 1);
            if (room > tlen) room = tlen;
            MemoryCopy(app->input.text + app->input.text_len, rest, room);
            app->input.text_len += room;
            app->input.text[app->input.text_len] = '\0';
            app->input.has_events = 1;
        }
        cstr_fmt(reply, reply_cap, "typed");
        return;
    }
    if (cstr_eq(cmd, "open") || cstr_eq(cmd, "zoom") || cstr_eq(cmd, "selection")) {
        i32 ai = tm_arg_pos(nargs, args, 0);
        if (ai < 0) {
            cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"%s requires a path\"}", cmd);
            return;
        }
        const char *path = args[ai];
        if (cstr_eq(cmd, "selection")) {
            cstr_fmt(st->selected_path, sizeof(st->selected_path), "%s", path);
            st->selected_valid = 1;
            st->preview_req_valid = 0;
            cstr_fmt(reply, reply_cap, "selected");
            return;
        }
        if (cstr_eq(cmd, "zoom") && cstr_eq(path, "root")) {
            tm_nav_enter(st, "");
            cstr_fmt(reply, reply_cap, "root");
            return;
        }
        const FileIndexSnapshot *snap = svc && svc->files ? svc->files->acquire() : NULL;
        u32 node = 0;
        i32 is_dir = 0;
        i32 found = snap && tm_lookup_node(svc, snap, path, &node);
        if (found) is_dir = (snap->nodes[node].flags & TM_NODE_DIR) != 0;
        if (snap) svc->files->release(snap);
        if (!found) {
            cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"path not found\"}");
            return;
        }
        if (cstr_eq(cmd, "zoom")) {
            if (!is_dir) {
                cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"not a folder\"}");
                return;
            }
            tm_nav_enter(st, path);
            cstr_fmt(reply, reply_cap, "zoomed");
            return;
        }
        tm_text_click_open(st, svc, path);
        cstr_fmt(reply, reply_cap, "opened");
        return;
    }
    if (cstr_eq(cmd, "lens")) {
        i32 ai = tm_arg_pos(nargs, args, 0);
        if (ai < 0) {
            cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"lens requires a name\"}");
            return;
        }
        i32 found = -1;
        for (i32 i = 0; i < TREEMAP_LENS_COUNT; ++i) {
            if (tm_ci_contains(TREEMAP_LENS_LABELS[i], args[ai]) || tm_ci_contains(args[ai], TREEMAP_LENS_LABELS[i])) {
                found = i;
                break;
            }
        }
        if (found < 0) {
            cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"unknown lens\"}");
            return;
        }
        st->lens = found;
        st->preview_req_valid = 0;
        tm_mark_persist(st);
        cstr_fmt(reply, reply_cap, "lens %s", TREEMAP_LENS_LABELS[found]);
        return;
    }
    if (cstr_eq(cmd, "metric")) {
        i32 ai = tm_arg_pos(nargs, args, 0);
        if (ai >= 0) {
            i32 found = -1;
            if (cstr_eq_nocase(args[ai], "bytes")) found = TM_METRIC_BYTES;
            else if (cstr_eq_nocase(args[ai], "files") || cstr_eq_nocase(args[ai], "file count")) found = TM_METRIC_FILES;
            else if (cstr_eq_nocase(args[ai], "lines") || cstr_eq_nocase(args[ai], "line count") ||
                     cstr_eq_nocase(args[ai], "code") || cstr_eq_nocase(args[ai], "code lines"))
                found = TM_METRIC_LINES;
            if (found < 0) {
                cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"unknown metric\"}");
                return;
            }
            st->metric = found;
            st->metric_preview = found;
            tm_mark_persist(st);
        }
        static const char *const metric_names[] = { "bytes", "files", "code lines" };
        cstr_fmt(reply, reply_cap, "%s", metric_names[Clamp(0, st->metric, TM_METRIC_COUNT - 1)]);
        return;
    }
    if (cstr_eq(cmd, "preview")) {
        i32 ai = tm_arg_pos(nargs, args, 0);
        if (ai >= 0 && cstr_eq(args[ai], "on")) {
            st->preview_enabled = 1;
            tm_mark_persist(st);
            cstr_fmt(reply, reply_cap, "preview on");
            return;
        }
        if (ai >= 0 && cstr_eq(args[ai], "off")) {
            st->preview_enabled = 0;
            tm_mark_persist(st);
            cstr_fmt(reply, reply_cap, "preview off");
            return;
        }
        if (ai >= 0) {
            st->preview_enabled = 1;
            cstr_fmt(st->selected_path, sizeof(st->selected_path), "%s", args[ai]);
            st->selected_valid = 1;
            st->preview_req_valid = 0;
            tm_mark_persist(st);
            cstr_fmt(reply, reply_cap, "preview %s", args[ai]);
            return;
        }
        cstr_fmt(reply, reply_cap, "preview %s", st->preview_enabled ? "on" : "off");
        return;
    }
    if (cstr_eq(cmd, "root")) {
        i32 ai = tm_arg_pos(nargs, args, 0);
        if (ai < 0) {
            cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"root requires a folder\"}");
            return;
        }
        if (tm_open_root(st, svc, args[ai], now)) {
            cstr_fmt(reply, reply_cap, "root %s", st->root);
        } else {
            cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"cannot open folder\"}");
        }
        return;
    }
    if (cstr_eq(cmd, "pin") || cstr_eq(cmd, "unpin")) {
        i32 ai = tm_arg_pos(nargs, args, 0);
        const char *path = ai >= 0 ? args[ai] : (st->root[0] ? st->root : "");
        if (!path[0]) {
            cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"no folder\"}");
            return;
        }
        i32 pinned = tm_is_favorite(st, path);
        if (cstr_eq(cmd, "pin") && !pinned) tm_fav_toggle(st, path);
        else if (cstr_eq(cmd, "unpin") && pinned) tm_fav_toggle(st, path);
        cstr_fmt(reply, reply_cap, "%s %s", cstr_eq(cmd, "pin") ? "pinned" : "unpinned", path);
        return;
    }
    if (cstr_eq(cmd, "show")) {
        cstr_fmt(reply, reply_cap, "shown");
        return;
    }
    if (cstr_eq(cmd, "back")) {
        if (tm_nav_back(st)) st->preview_req_valid = 0;
        cstr_fmt(reply, reply_cap, "back");
        return;
    }
    if (cstr_eq(cmd, "rename") || cstr_eq(cmd, "move") || cstr_eq(cmd, "trash") ||
        cstr_eq(cmd, "delete")) {
        i32 ai = tm_arg_pos(nargs, args, 0);
        if (ai < 0 && st->selected_valid) ai = -2;
        const char *path = ai == -2 ? st->selected_path : (ai >= 0 ? args[ai] : NULL);
        if (!path) {
            cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"path required\"}");
            return;
        }
        if (cstr_eq(cmd, "rename")) {
            i32 bi = tm_arg_pos(nargs, args, 1);
            if (bi < 0) {
                cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"new name required\"}");
                return;
            }
            tm_submit_simple(st, svc, TM_FILEOP_RENAME, path, args[bi], now);
        } else if (cstr_eq(cmd, "move")) {
            i32 bi = tm_arg_pos(nargs, args, 1);
            if (bi < 0) {
                cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"destination required\"}");
                return;
            }
            tm_submit_simple(st, svc, TM_FILEOP_MOVE, path, args[bi], now);
        } else {
            tm_submit_simple(st, svc, TM_FILEOP_TRASH, path, "", now);
        }
        if (st->op_id) cstr_fmt(reply, reply_cap, "queued");
        else cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"operation failed\"}");
        return;
    }
    cstr_fmt(reply, reply_cap, "{\"ok\":false,\"error\":\"unsupported command\"}");
}

/* ---- Main render callback ---- */
#include "tm_ui.h"

/* ---- Lifecycle ---- */
void setup(App *app, AppState *st) {
    app->window.title = "Treemap";
    app->window.size = (Vec2){ 1320.0f, 840.0f };
    app->window.event_driven = 1;
    app->custom_undo = 1;
    const TreemapServices *svc = app->host ? app->host->treemap : NULL;
    app->text.size = 14.0f;
    if (!st->initialized) {
        st->lens = TREEMAP_LENS_FILE_TYPE;
        st->lens_preview = st->lens;
        st->metric = TM_METRIC_BYTES;
        st->metric_preview = st->metric;
        st->theme_idx = UI_THEME_SLATE_DARK;
        st->theme_preview = st->theme_idx;
        st->theme_last = st->theme_idx;
        st->preview_enabled = 0;
        st->hide_wrappers = 0;
        st->hide_binaries = 0;
        st->hidden_count = 0;
        st->git_diff_style = 0;
        st->git_diff_style_preview = 0;
        st->git_diff_log_scale = 1;
        st->git_diff_intensity = 1.0f;
        st->git_diff_center_hue = 68.0f;
        st->git_diff_center_chroma = 0.115f;
        st->chroma_boost = 1.0f;
        st->split_ratio = 0.38f;
        st->anim_speed = 1.0f;
        st->dir_color_seed = (u32)TM_DIR_COLOR_SEED_DEFAULT;
        st->initialized = 1;
        tm_persist_load(st, svc);
    }
    st->lens = Clamp(0, st->lens, TREEMAP_LENS_COUNT - 1);
    st->lens_preview = Clamp(0, st->lens_preview, TREEMAP_LENS_COUNT - 1);
    st->metric = Clamp(0, st->metric, TM_METRIC_COUNT - 1);
    st->metric_preview = Clamp(0, st->metric_preview, TM_METRIC_COUNT - 1);
    st->theme_idx = Clamp(0, st->theme_idx, UI_THEME_COUNT - 1);
    st->theme_preview = Clamp(0, st->theme_preview, UI_THEME_COUNT - 1);
    st->theme_last = Clamp(0, st->theme_last, UI_THEME_COUNT - 1);
    st->split_ratio = clamp_f32(0.22f, st->split_ratio, 0.72f);
    st->anim_speed = clamp_f32(0.0f, st->anim_speed, 3.0f);
    if (svc && svc->current_root && svc->set_root) {
        const char *r = svc->current_root();
        if (!r || !r[0]) {
            const char *fallback = st->last_root[0] ? st->last_root
                                 : (svc->default_root ? svc->default_root() : "");
            if (fallback && fallback[0] && !svc->set_root(fallback)) {
                const char *cwd = svc->default_root ? svc->default_root() : "";
                if (cwd && cwd[0] && !cstr_eq(cwd, fallback)) svc->set_root(cwd);
            }
            r = svc->current_root();
        }
        if (r && r[0]) {
            cstr_fmt(st->root, sizeof(st->root), "%s", r);
            cstr_fmt(st->last_root, sizeof(st->last_root), "%s", r);
            st->nav_len = 1;
            st->nav_pos = 0;
            st->nav[0][0] = '\0';
            st->zoom_path[0] = '\0';
            tm_recent_add(st, r);
            tm_mark_persist(st);
        }
    }
    if (st->root[0]) tm_root_prefs_apply(st, st->root);
    if (!st->root[0] && !st->root_input[0] && svc && svc->default_root) {
        const char *fallback = svc->default_root();
        if (fallback && fallback[0]) cstr_fmt(st->root_input, sizeof(st->root_input), "%s", fallback);
    }
}


void draw(App *app, AppState *st) {
    tm_ui_frame(app, st);
}
