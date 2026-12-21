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

enum {
    TM_TILE_CAP = 8192,
    TM_ANIM_CAP = 512,
    TM_PAL_MAX = 64,
    TM_PAL_CMDS_MAX = 24,
    TM_OLD_HASH_BITS = 14,
    TM_OLD_HASH_SIZE = 1 << TM_OLD_HASH_BITS,
    TM_PERSIST_MAGIC = 0x544d5031u,
    TM_PERSIST_VERSION = 2u,
    TM_COLOR_HUE_STEP = 37,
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
};

static const struct {
    const char *label;
    i32 id;
} g_cmd_defs[] = {
    { "Toggle preview panel", TM_CFG_TOGGLE_PREVIEW },
    { "Pin or unpin current folder", TM_CFG_PIN },
    { "Open folder...", TM_CFG_OPEN_FOLDER },
    { "Rescan current folder", TM_CFG_RESCAN },
    { "Undo file operation", TM_CFG_UNDO },
    { "Redo file operation", TM_CFG_REDO },
    { "Empty trash...", TM_CFG_EMPTY_TRASH },
    { "Rename selected...", TM_CFG_RENAME },
    { "Move selected...", TM_CFG_MOVE },
    { "Move selected to Trash", TM_CFG_TRASH },
    { "Delete selected permanently...", TM_CFG_PERM_DELETE },
    { "Toggle layout animation", TM_CFG_ANIM },
    { "Options...", TM_CFG_OPTIONS },
    { "Keyboard shortcuts", TM_CFG_HELP },
    { "Go to parent folder", TM_CFG_PARENT },
    { "Metric: Bytes", TM_CFG_METRIC_BYTES },
    { "Metric: File count", TM_CFG_METRIC_FILES },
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
    u32 magic;
    u32 version;
    i32 lens;
    i32 metric;
    i32 theme_idx;
    i32 preview_enabled;
    f32 split_ratio;
    f32 anim_speed;
    char last_root[TM_APP_PATH_MAX];
    i32 fav_count;
    char favorites[TM_APP_FAV_MAX][TM_APP_PATH_MAX];
    i32 recent_count;
    char recents[TM_APP_RECENT_MAX][TM_APP_PATH_MAX];
} TmPersist;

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
static char g_labels[TM_TILE_CAP][48];
static char g_subs[TM_TILE_CAP][24];
static DrawColor g_tile_colors[TM_TILE_CAP];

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

static i32 tm_is_favorite(const AppState *st, const char *path) {
    if (!path) return 0;
    i32 n = Clamp(0, st->fav_count, TM_APP_FAV_MAX);
    for (i32 i = 0; i < n; ++i) {
        if (cstr_eq(st->favorites[i], path)) return 1;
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
    i32 n = Clamp(0, st->fav_count, TM_APP_FAV_MAX);
    for (i32 i = 0; i < n; ++i) {
        if (cstr_eq(st->favorites[i], path)) {
            for (i32 j = i + 1; j < n; ++j) {
                cstr_fmt(st->favorites[j - 1], sizeof(st->favorites[j - 1]), "%s", st->favorites[j]);
            }
            st->fav_count = n - 1;
            tm_mark_persist(st);
            return;
        }
    }
    if (n < TM_APP_FAV_MAX) {
        cstr_fmt(st->favorites[n], sizeof(st->favorites[n]), "%s", path);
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

static DrawColor tm_tile_color(const AppState *st, i32 lens, const FileIndexSnapshot *snap, u32 node,
                               const char *path, i32 is_dir) {
    const UITheme *th = ui_theme();
    f32 L = th->is_light ? 0.74f : 0.62f;
    f32 C = 0.115f;
    f32 hue = 210.0f;
    if (is_dir) {
        u64 h = tm_hash_path(path);
        hue = (f32)((h >> 11) % 360ULL);
        L = th->is_light ? 0.70f : 0.48f;
        C = 0.055f;
        return tm_color_lch(L, C, hue, 255);
    }
    const char *dot = cstr_find_last_char(path, '.');
    char ext[24];
    ext[0] = '\0';
    if (dot && dot[1]) {
        usize n = (usize)cstr_len(dot + 1);
        if (n >= sizeof(ext)) n = sizeof(ext) - 1;
        for (usize i = 0; i < n; ++i) {
            u8 c = (u8)dot[1 + i];
            ext[i] = (char)((c >= 'A' && c <= 'Z') ? c + 32 : c);
        }
        ext[n] = '\0';
    }
    u64 h = tm_hash_path(ext[0] ? ext : tm_basename(path));
    hue = (f32)((h >> 9) % 360ULL);
    switch (lens) {
        case TREEMAP_LENS_DIRECTORY: {
            u64 ph = tm_hash_path(path);
            hue = (f32)((ph >> 13) % 360ULL);
            break;
        }
        case TREEMAP_LENS_ACTIVITY: {
            u64 n = snap && node < snap->node_count ? snap->nodes[node].bytes : 0;
            f32 t = Clamp(0.0f, (f32)n / (f32)(16ULL * 1024ULL * 1024ULL), 1.0f);
            hue = 220.0f - 160.0f * t;
            L = th->is_light ? (0.78f - 0.08f * t) : (0.66f - 0.10f * t);
            break;
        }
        case TREEMAP_LENS_RECENCY: {
            u64 mt = snap && node < snap->node_count ? snap->nodes[node].mtime_sec : 0;
            hue = 250.0f - (f32)((mt / 3600ULL) % 200ULL);
            break;
        }
        case TREEMAP_LENS_GIT_DIFF: {
            if (!st->git_repo) {
                return tm_color_lch(th->is_light ? 0.82f : 0.40f, 0.012f, 250.0f, 255);
            }
            hue = 150.0f;
            C = 0.085f;
            break;
        }
        case TREEMAP_LENS_COUPLING:
        case TREEMAP_LENS_LINTER:
        case TREEMAP_LENS_REPETITION: {
            C = 0.075f;
            L = th->is_light ? 0.76f : 0.58f;
            break;
        }
        default:
            break;
    }
    return tm_color_lch(L, C, hue, 255);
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
    st->split_ratio = clamp_f32(0.22f, p.split_ratio, 0.72f);
    st->anim_speed = clamp_f32(0.0f, p.anim_speed, 3.0f);
    cstr_fmt(st->last_root, sizeof(st->last_root), "%s", p.last_root);
    st->fav_count = Clamp(0, p.fav_count, TM_APP_FAV_MAX);
    for (i32 i = 0; i < st->fav_count; ++i) {
        cstr_fmt(st->favorites[i], sizeof(st->favorites[i]), "%s", p.favorites[i]);
    }
    st->recent_count = Clamp(0, p.recent_count, TM_APP_RECENT_MAX);
    for (i32 i = 0; i < st->recent_count; ++i) {
        cstr_fmt(st->recents[i], sizeof(st->recents[i]), "%s", p.recents[i]);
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
    p.split_ratio = st->split_ratio;
    p.anim_speed = st->anim_speed;
    cstr_fmt(p.last_root, sizeof(p.last_root), "%s", st->last_root);
    p.fav_count = Clamp(0, st->fav_count, TM_APP_FAV_MAX);
    for (i32 i = 0; i < p.fav_count; ++i) {
        cstr_fmt(p.favorites[i], sizeof(p.favorites[i]), "%s", st->favorites[i]);
    }
    p.recent_count = Clamp(0, st->recent_count, TM_APP_RECENT_MAX);
    for (i32 i = 0; i < p.recent_count; ++i) {
        cstr_fmt(p.recents[i], sizeof(p.recents[i]), "%s", st->recents[i]);
    }
    if (svc->store->save("settings.bin", &p, sizeof(p))) st->persist_dirty = 0;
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
        return 1;
    }
    if (st->zoom_path[0]) {
        st->zoom_path[0] = '\0';
        st->selected_valid = 0;
        st->hover_valid = 0;
        st->preview_req_valid = 0;
        st->preview_scroll = 0;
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
    if (!svc->set_root(expanded)) return 0;
    const char *resolved = (svc->current_root ? svc->current_root() : expanded);
    if (!resolved || !resolved[0]) return 0;
    cstr_fmt(st->root, sizeof(st->root), "%s", resolved);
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

static void tm_rebuild_layout(AppState *st, const TreemapServices *svc,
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
    u32 tile_count = 0;
    u64 root_total = 0;
    if (snap && snap->node_count > 0 && canvas.w > 0 && canvas.h > 0) {
        u32 count = snap->node_count;
        if (count > TM_INDEX_MAX_NODES) count = TM_INDEX_MAX_NODES;
        for (u32 i = 0; i < count; ++i) {
            const FileIndexNode *src = &snap->nodes[i];
            TreemapNode *dst = &g_nodes[i];
            dst->id = (u64)i;
            dst->parent = src->parent == 0xffffffffu ? -1 : (i32)src->parent;
            dst->first_child = src->first_child == 0xffffffffu ? -1 : (i32)src->first_child;
            dst->next_sibling = src->next_sibling == 0xffffffffu ? -1 : (i32)src->next_sibling;
            dst->is_dir = (src->flags & TM_NODE_DIR) != 0;
            dst->self_weight = dst->is_dir ? 0.0
                : (metric == TM_METRIC_FILES ? 1.0 : (f64)src->bytes);
        }
        TreemapConfig cfg;
        MemoryZeroStruct(&cfg);
        cfg.header_h = 20.0f;
        cfg.inset = 3.0f;
        cfg.min_size = 4.0f;
        cfg.max_depth = 8;
        cfg.flat_files = 0;
        cfg.hidden = NULL;
        i32 got = treemap_layout_tree(g_nodes, (i32)count, (i32)zoom_node,
                                      (f32)canvas.x, (f32)canvas.y, (f32)canvas.w, (f32)canvas.h,
                                      cfg, g_tiles, TM_TILE_CAP, &g_scratch);
        if (got < 0) got = 0;
        tile_count = (u32)got;
        root_total = snap->nodes[zoom_node].bytes;
        (void)root_total;
    }
    g_tile_count = tile_count;

    tm_old_hash_clear();
    for (u32 i = 0; i < g_old_count; ++i) tm_old_hash_insert(g_old[i].hash, i);

    i32 anim = tm_anim_enabled(st) && g_old_count > 0 && g_layout_valid;
    if (anim) {
        u32 changes = 0;
        for (u32 i = 0; i < tile_count; ++i) {
            u64 h = 0;
            char path[TM_APP_PATH_MAX];
            path[0] = '\0';
            tm_node_path(svc, snap, (u32)g_tiles[i].node_index, path, sizeof(path));
            h = tm_hash_path(path);
            u32 oi = 0;
            if (!tm_old_hash_find(h, &oi)) changes++;
        }
        for (u32 i = 0; i < g_old_count; ++i) {
            u64 h = g_old[i].hash;
            (void)h;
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
        usize nlen = (usize)cstr_len(name);
        if (nlen > 28) nlen = 28;
        MemoryCopy(g_labels[i], name, nlen);
        g_labels[i][nlen] = '\0';
        treemap_fmt_size(snap->nodes[node].bytes, g_subs[i], sizeof(g_subs[i]));
        g_tile_colors[i] = tm_tile_color(st, st->lens, snap, node, path, snap->nodes[node].flags & TM_NODE_DIR);
        if (anim) {
            u64 h = tm_hash_path(path);
            u32 oi = 0;
            if (tm_old_hash_find(h, &oi) && oi < g_old_count) {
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

    /* Save the new tile set as the animation baseline. */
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

static void tm_execute_cmd(AppState *st, const TreemapServices *svc, i32 id, u64 now) {
    if (id == TM_CFG_TOGGLE_PREVIEW) {
        st->preview_enabled = !st->preview_enabled;
        tm_mark_persist(st);
        return;
    }
    if (id == TM_CFG_PIN) {
        if (st->root[0]) tm_fav_toggle(st, st->root);
        return;
    }
    if (id == TM_CFG_OPEN_FOLDER) {
        st->modal = TM_MODAL_ROOT;
        cstr_fmt(st->modal_path, sizeof(st->modal_path), "%s", st->root);
        st->modal_input[0] = '\0';
        st->modal_focus_req = 1;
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
        }
        return;
    }
    if (id == TM_CFG_METRIC_BYTES || id == TM_CFG_METRIC_FILES) {
        st->metric = id == TM_CFG_METRIC_BYTES ? TM_METRIC_BYTES : TM_METRIC_FILES;
        st->metric_preview = st->metric;
        tm_mark_persist(st);
        return;
    }
    if (id == TM_CFG_RESCAN) {
        if (svc && svc->files) svc->files->request_rescan();
        tm_set_toast(st, now, "Rescan started");
        return;
    }
    if (id == TM_CFG_UNDO) {
        if (svc && svc->ops) {
            u64 oid = svc->ops->undo();
            if (oid) {
                st->op_id = oid;
                st->op_reported = 0;
                st->op_seen_kind = TM_FILEOP_UNDO;
            }
        }
        return;
    }
    if (id == TM_CFG_REDO) {
        if (svc && svc->ops) {
            u64 oid = svc->ops->redo();
            if (oid) {
                st->op_id = oid;
                st->op_reported = 0;
                st->op_seen_kind = TM_FILEOP_REDO;
            }
        }
        return;
    }
    if (id == TM_CFG_EMPTY_TRASH) {
        st->modal = TM_MODAL_EMPTY_TRASH;
        st->palette_open = 0;
        return;
    }
    if (id == TM_CFG_ANIM) {
        st->anim_speed = st->anim_speed > 0.05f ? 0.0f : 1.0f;
        tm_mark_persist(st);
        return;
    }
    if (id >= TM_CFG_LENS_BASE && id < TM_CFG_LENS_BASE + TREEMAP_LENS_COUNT) {
        st->lens = id - TM_CFG_LENS_BASE;
        st->lens_preview = st->lens;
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
        cstr_fmt(reply, reply_cap, "bytes");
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
        st->split_ratio = 0.38f;
        st->anim_speed = 1.0f;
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
    if (!st->root[0] && !st->root_input[0] && svc && svc->default_root) {
        const char *fallback = svc->default_root();
        if (fallback && fallback[0]) cstr_fmt(st->root_input, sizeof(st->root_input), "%s", fallback);
    }
}


void draw(App *app, AppState *st) {
    tm_ui_frame(app, st);
}
