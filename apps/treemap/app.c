/*
 * Treemap — standalone disk treemap applet.
 *
 * Click a folder tile to zoom, click a file tile to open the viewer; mouse
 * Back returns to the treemap. Preview is an opt-in side panel. All scanning,
 * preview loading and file mutations run in host services; the UI consumes
 * immutable snapshots and never performs filesystem I/O on the draw thread.
 */

#include "fastc.h"
#include "app_state.h"
#include "treemap.h"
#include "oklab.h"
#include "treemap_lens.h"
#include "treemap_format.h"

enum {
    TM_TILE_CAP = 8192,
    TM_ANIM_CAP = 512,
    TM_PAL_MAX = 32,
    TM_PAL_CMDS_MAX = 24,
    TM_OLD_HASH_BITS = 14,
    TM_OLD_HASH_SIZE = 1 << TM_OLD_HASH_BITS,
    TM_PERSIST_MAGIC = 0x544d5031u,
    TM_PERSIST_VERSION = 1u,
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
    i32 preview_enabled;
    i32 preview_split_pct;
    i32 anim_speed_pct;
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
static u64 g_anim_now_ms;

typedef struct {
    char path[TM_APP_PATH_MAX];
    char name[128];
    u64 bytes;
    i32 is_dir;
} PalItem;

static PalItem g_pal_items[TM_PAL_MAX];
static i32 g_pal_count;
typedef struct {
    const char *label;
    i32 id;
} PalCmd;
static PalCmd g_pal_cmds[TM_PAL_CMDS_MAX];
static i32 g_pal_cmd_count;

/* ---- Small helpers ---- */
static u64 tm_now_ms(const FrameInput *in) {
    return in ? (in->time_ns / 1000000ULL) : 0ULL;
}

static void tm_set_toast(AppState *st, u64 now, const char *msg) {
    cstr_fmt(st->toast, sizeof(st->toast), "%s", msg ? msg : "");
    st->toast_until_ms = now + 3200ULL;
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

static DrawColor tm_tile_color(const AppState *st, const FileIndexSnapshot *snap, u32 node,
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
    switch (st->lens) {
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
    st->preview_enabled = p.preview_enabled != 0;
    st->preview_split_pct = Clamp(18, p.preview_split_pct, 70);
    st->anim_speed_pct = Clamp(0, p.anim_speed_pct, 300);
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
    p.preview_enabled = st->preview_enabled;
    p.preview_split_pct = st->preview_split_pct;
    p.anim_speed_pct = st->anim_speed_pct;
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
    st->focus_field = TM_FOCUS_NONE;
    st->palette_dirty = 1;
    g_layout_valid = 0;
    tm_recent_add(st, resolved);
    tm_mark_persist(st);
    return 1;
}

/* ---- Text editing ---- */
static void tm_edit_text(FrameInput *in, char *buf, usize cap) {
    usize len = (usize)cstr_len(buf);
    if ((in->modifiers & MODIFIER_CTRL) && key_went_down(in, 'u')) {
        buf[0] = '\0';
        return;
    }
    if (key_went_down(in, KEY_BACKSPACE) && len > 0) {
        len--;
        while (len > 0 && (((u8)buf[len] & 0xc0u) == 0x80u)) len--;
        buf[len] = '\0';
    }
    if (in->text_len > 0) {
        for (u32 i = 0; i < in->text_len && len + 1 < cap; ++i) {
            u8 c = (u8)in->text[i];
            if (c < 0x20u) continue;
            buf[len++] = (char)c;
        }
        buf[len] = '\0';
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
    return st->anim_speed_pct > 0;
}

static u32 tm_anim_duration(const AppState *st, u32 base_ms) {
    i32 speed = Clamp(1, st->anim_speed_pct, 300);
    u32 d = base_ms * 100u / (u32)speed;
    return Clamp(40u, d, 1200u);
}

static void tm_rebuild_layout(AppState *st, const TreemapServices *svc,
                              const FileIndexSnapshot *snap, DrawRect canvas, u64 now_ms) {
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
            dst->self_weight = dst->is_dir ? 0.0 : (f64)src->bytes;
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
        g_tile_colors[i] = tm_tile_color(st, snap, node, path, snap->nodes[node].flags & TM_NODE_DIR);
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
typedef struct {
    DrawRect bar;
    DrawRect back;
    DrawRect fwd;
    DrawRect crumb;
    DrawRect lens;
    DrawRect preview;
    DrawRect pin;
    DrawRect refresh;
    DrawRect find;
    DrawRect palette;
    DrawRect folder;
    DrawRect notice;
    DrawRect canvas;
    DrawRect preview_panel;
    DrawRect splitter;
    i32 notice_h;
} TmChrome;

static void tm_chrome_compute(const AppState *st, DrawRect b, TmChrome *c) {
    MemoryZeroStruct(c);
    c->notice_h = (st->lens == TREEMAP_LENS_GIT_DIFF && !st->git_repo) ? 24 : 0;
    i32 bar_h = 38;
    c->bar = draw_rect(b.x, b.y, b.w, bar_h);
    i32 x = b.x + 8;
    i32 y = b.y + 5;
    c->back = draw_rect(x, y, 30, 28);
    x += 34;
    c->fwd = draw_rect(x, y, 30, 28);
    x += 34;
    i32 rx = b.x + b.w - 8;
    c->palette = draw_rect(rx - 70, y, 70, 28);
    rx -= 74;
    c->find = draw_rect(rx - 52, y, 52, 28);
    rx -= 56;
    c->refresh = draw_rect(rx - 64, y, 64, 28);
    rx -= 68;
    c->pin = draw_rect(rx - 56, y, 56, 28);
    rx -= 60;
    c->preview = draw_rect(rx - 74, y, 74, 28);
    rx -= 78;
    c->folder = draw_rect(rx - 54, y, 54, 28);
    rx -= 58;
    c->lens = draw_rect(rx - 104, y, 104, 28);
    rx -= 108;
    c->crumb = draw_rect(x, y, Max(20, rx - x), 28);

    i32 content_y = b.y + bar_h + 1;
    c->notice = draw_rect(b.x, content_y, b.w, c->notice_h);
    content_y += c->notice_h;
    i32 full_w = b.w;
    i32 full_h = b.y + b.h - content_y;
    if (full_h < 20) full_h = 20;
    c->canvas = draw_rect(b.x, content_y, full_w, full_h);
    if (st->preview_enabled) {
        i32 pct = Clamp(18, st->preview_split_pct, 70);
        i32 pw = Clamp(260, (full_w * pct) / 100, Max(260, full_w - 340));
        if (full_w < 620) pw = Clamp(200, full_w / 3, full_w);
        i32 cw = full_w - pw - 5;
        if (cw < 120) cw = 120;
        c->canvas = draw_rect(b.x, content_y, cw, full_h);
        c->splitter = draw_rect(b.x + cw, content_y, 5, full_h);
        c->preview_panel = draw_rect(b.x + cw + 5, content_y, full_w - cw - 5, full_h);
    }
}

/* ---- Palette refresh / commands ---- */
static void tm_palette_refresh(AppState *st, const TreemapServices *svc, const FileIndexSnapshot *snap) {
    if (!st->palette_dirty && cstr_eq(st->palette_query, st->palette_last_query)) return;
    cstr_fmt(st->palette_last_query, sizeof(st->palette_last_query), "%s", st->palette_query);
    st->palette_dirty = 0;
    g_pal_count = 0;
    g_pal_cmd_count = 0;
    const char *q = st->palette_query;
    if (q[0] == '>') {
        const char *pat = q + 1;
        while (*pat == ' ') pat++;
        for (usize i = 0; i < ArrayCount(g_cmd_defs) && g_pal_cmd_count < TM_PAL_CMDS_MAX; ++i) {
            if (tm_ci_contains(g_cmd_defs[i].label, pat)) {
                g_pal_cmds[g_pal_cmd_count].label = g_cmd_defs[i].label;
                g_pal_cmds[g_pal_cmd_count].id = g_cmd_defs[i].id;
                g_pal_cmd_count++;
            }
        }
        if (st->palette_sel >= g_pal_cmd_count) st->palette_sel = Max(0, g_pal_cmd_count - 1);
        return;
    }
    if (!snap || !svc || !svc->files) return;
    if (!q[0]) {
        /* Recent files from the current root are useful before typing. */
        for (u32 i = snap->node_count; i > 1 && g_pal_count < TM_PAL_MAX; --i) {
            u32 n = i - 1;
            const FileIndexNode *node = &snap->nodes[n];
            if (node->flags & TM_NODE_DIR) continue;
            PalItem *it = &g_pal_items[g_pal_count];
            tm_node_path(svc, snap, n, it->path, sizeof(it->path));
            if (!it->path[0]) continue;
            tm_node_name(snap, n, it->name, sizeof(it->name));
            it->bytes = node->bytes;
            it->is_dir = 0;
            g_pal_count++;
        }
        if (st->palette_sel >= g_pal_count) st->palette_sel = Max(0, g_pal_count - 1);
        return;
    }
    u32 limit = snap->node_count;
    for (u32 n = 1; n < limit && g_pal_count < TM_PAL_MAX; ++n) {
        char name[256];
        tm_node_name(snap, n, name, sizeof(name));
        if (!tm_ci_contains(name, q)) continue;
        PalItem *it = &g_pal_items[g_pal_count];
        tm_node_path(svc, snap, n, it->path, sizeof(it->path));
        if (!it->path[0]) continue;
        cstr_fmt(it->name, sizeof(it->name), "%s", name);
        it->bytes = snap->nodes[n].bytes;
        it->is_dir = (snap->nodes[n].flags & TM_NODE_DIR) != 0;
        g_pal_count++;
    }
    if (st->palette_sel >= g_pal_count) st->palette_sel = Max(0, g_pal_count - 1);
}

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
        cstr_fmt(st->modal_input, sizeof(st->modal_input), "%s", st->root);
        st->focus_field = TM_FOCUS_MODAL;
        st->palette_open = 0;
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
        st->focus_field = TM_FOCUS_MODAL;
        st->palette_open = 0;
        return;
    }
    if (id == TM_CFG_ANIM) {
        st->anim_speed_pct = st->anim_speed_pct > 0 ? 0 : 100;
        tm_mark_persist(st);
        return;
    }
    if (id >= TM_CFG_LENS_BASE && id < TM_CFG_LENS_BASE + TREEMAP_LENS_COUNT) {
        st->lens = id - TM_CFG_LENS_BASE;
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
            st->focus_field = TM_FOCUS_MODAL;
        } else if (id == TM_CFG_MOVE) {
            st->modal = TM_MODAL_MOVE;
            cstr_fmt(st->modal_path, sizeof(st->modal_path), "%s", st->selected_path);
            cstr_fmt(st->modal_input, sizeof(st->modal_input), "%s", st->zoom_path[0] ? st->zoom_path : ".");
            st->focus_field = TM_FOCUS_MODAL;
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
            st->focus_field = TM_FOCUS_MODAL;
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
            st->focus_field = TM_FOCUS_NONE;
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
        st->focus_field = TM_FOCUS_NONE;
    } else if (st->modal == TM_MODAL_MOVE) {
        if (!st->modal_input[0]) {
            tm_set_toast(st, now, "Enter a destination folder");
            return;
        }
        tm_submit_simple(st, svc, TM_FILEOP_MOVE, st->modal_path, st->modal_input, now);
        st->modal = TM_MODAL_NONE;
        st->focus_field = TM_FOCUS_NONE;
    } else if (st->modal == TM_MODAL_PERM_DELETE) {
        tm_submit_simple(st, svc, TM_FILEOP_DELETE_PERMANENT, st->modal_path, "", now);
        st->modal = TM_MODAL_NONE;
        st->focus_field = TM_FOCUS_NONE;
    } else if (st->modal == TM_MODAL_EMPTY_TRASH) {
        tm_submit_simple(st, svc, TM_FILEOP_EMPTY_TRASH, "", "", now);
        st->modal = TM_MODAL_NONE;
        st->focus_field = TM_FOCUS_NONE;
    }
}

/* ---- Draw helpers ---- */
static void tm_draw_button(App *app, DrawRect r, const char *label, i32 active, i32 enabled) {
    const UITheme *th = ui_theme();
    DrawColor bg = active ? th->accent_fill : th->control_bg;
    if (!enabled) bg = th->sunken_bg;
    app_rect(app, (f32)r.x, (f32)r.y, (f32)r.w, (f32)r.h, bg);
    app_rect(app, (f32)r.x, (f32)(r.y + r.h - 1), (f32)r.w, 1.0f, th->seam);
    f32 tw = app->host && app->host->measure_text
        ? app->host->measure_text(0, (f32)app->text.size, label, (i32)cstr_len(label)) : (f32)cstr_len(label) * 7.0f;
    f32 tx = (f32)r.x + ((f32)r.w - tw) * 0.5f;
    if (tx < (f32)r.x + 3.0f) tx = (f32)r.x + 3.0f;
    app_text(app, tx, (f32)(r.y + (r.h - 16) / 2), r, enabled ? th->text : th->text_dim, 0, "%s", label);
}

static void tm_draw_toolbar(App *app, AppState *st, const TmChrome *c) {
    const UITheme *th = ui_theme();
    app_rect(app, (f32)c->bar.x, (f32)c->bar.y, (f32)c->bar.w, (f32)c->bar.h, th->chrome_bg);
    app_rect(app, (f32)c->bar.x, (f32)(c->bar.y + c->bar.h - 1), (f32)c->bar.w, 1.0f, th->seam);
    tm_draw_button(app, c->back, "<", 0, st->nav_pos > 0 || st->viewer_open || st->zoom_path[0]);
    tm_draw_button(app, c->fwd, ">", 0, st->nav_pos + 1 < st->nav_len);
    char crumb[512];
    if (st->zoom_path[0]) cstr_fmt(crumb, sizeof(crumb), "/ %s", st->zoom_path);
    else cstr_fmt(crumb, sizeof(crumb), "%s", st->root[0] ? st->root : "");
    app_text(app, (f32)c->crumb.x, (f32)(c->crumb.y + 6), c->crumb, th->text, 0, "%s", crumb);
    if (st->scanning) {
        app_text(app, (f32)(c->crumb.x + 8), (f32)(c->crumb.y + 6), c->crumb, th->text_muted, 0, "Scanning...");
    }
    tm_draw_button(app, c->lens, TREEMAP_LENS_LABELS[Clamp(0, st->lens, TREEMAP_LENS_COUNT - 1)], 0, 1);
    tm_draw_button(app, c->preview, "Preview", st->preview_enabled, 1);
    tm_draw_button(app, c->pin, tm_is_favorite(st, st->root) ? "Pinned" : "Pin", 0, st->root[0] != 0);
    tm_draw_button(app, c->refresh, "Rescan", 0, 1);
    tm_draw_button(app, c->find, "Find", st->find_open, 1);
    tm_draw_button(app, c->folder, "Open", 0, 1);
    tm_draw_button(app, c->palette, "Cmd", st->palette_open, 1);
    if (c->notice_h > 0) {
        app_rect(app, (f32)c->notice.x, (f32)c->notice.y, (f32)c->notice.w, (f32)c->notice.h,
                 tm_alpha(th->warn, 60));
        app_text(app, (f32)(c->notice.x + 10), (f32)(c->notice.y + 4), c->notice, th->text, 0,
                 "Not inside a Git repository - Git diff lens is unavailable here.");
    }
}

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
static void tm_draw_find_bar(App *app, AppState *st, DrawRect canvas, i32 matches) {
    const UITheme *th = ui_theme();
    i32 w = Min(460, Max(260, canvas.w - 40));
    DrawRect r = draw_rect(canvas.x + (canvas.w - w) / 2, canvas.y + 8, w, 32);
    app_rect(app, (f32)r.x - 1.0f, (f32)r.y - 1.0f, (f32)r.w + 2.0f, (f32)r.h + 2.0f, th->border);
    app_rect(app, (f32)r.x, (f32)r.y, (f32)r.w, (f32)r.h, th->popup_bg);
    char text[256];
    cstr_fmt(text, sizeof(text), "Find: %s", st->find_query);
    app_text(app, (f32)(r.x + 8), (f32)(r.y + 8), r, th->text, 0, "%s", text);
    if (matches >= 0) {
        char m[48];
        cstr_fmt(m, sizeof(m), "%d match%s", matches, matches == 1 ? "" : "es");
        app_text(app, (f32)(r.x + r.w - 90), (f32)(r.y + 8), r, th->text_muted, 0, "%s", m);
    }
    if (st->focus_field == TM_FOCUS_FIND) {
        app_rect(app, (f32)(r.x + r.w - 2), (f32)(r.y + 4), 1.0f, (f32)(r.h - 8), th->focus_border);
    }
}

static void tm_palette_activate(App *app, AppState *st, const TreemapServices *svc,
                                const FileIndexSnapshot *snap, u64 now) {
    (void)app;
    tm_palette_refresh(st, svc, snap);
    i32 total = st->palette_query[0] == '>' ? g_pal_cmd_count : g_pal_count;
    if (total <= 0) return;
    i32 sel = Clamp(0, st->palette_sel, total - 1);
    if (st->palette_query[0] == '>') {
        i32 id = g_pal_cmds[sel].id;
        st->palette_open = 0;
        st->focus_field = TM_FOCUS_NONE;
        tm_execute_cmd(st, svc, id, now);
    } else {
        char path[TM_APP_PATH_MAX];
        cstr_fmt(path, sizeof(path), "%s", g_pal_items[sel].path);
        st->palette_open = 0;
        st->focus_field = TM_FOCUS_NONE;
        tm_text_click_open(st, svc, path);
    }
}

static void tm_draw_palette(App *app, AppState *st, DrawRect b, const TreemapServices *svc,
                            const FileIndexSnapshot *snap) {
    const UITheme *th = ui_theme();
    tm_palette_refresh(st, svc, snap);
    i32 pw = Min(640, Max(360, b.w - 80));
    i32 ph = Min(430, Max(220, b.h - 120));
    i32 px = b.x + (b.w - pw) / 2;
    i32 py = b.y + Max(50, (b.h - ph) / 4);
    app_rect(app, (f32)px - 1.0f, (f32)py - 1.0f, (f32)pw + 2.0f, (f32)ph + 2.0f, th->popup_border);
    app_rect(app, (f32)px, (f32)py, (f32)pw, (f32)ph, th->popup_bg);
    app_rect(app, (f32)(px + 8), (f32)(py + 8), (f32)(pw - 16), 30.0f, th->sunken_bg);
    char qbuf[300];
    cstr_fmt(qbuf, sizeof(qbuf), "%s", st->palette_query);
    app_text(app, (f32)(px + 14), (f32)(py + 14), draw_rect(px, py, pw, 46), th->text, 0, "%s", qbuf);
    if (st->focus_field == TM_FOCUS_PALETTE) {
        f32 w = app->host && app->host->measure_text
            ? app->host->measure_text(0, (f32)app->text.size, qbuf, (i32)cstr_len(qbuf)) : 0.0f;
        app_rect(app, (f32)(px + 14) + w + 1.0f, (f32)(py + 11), 1.0f, 22.0f, th->focus_border);
    }
    i32 row_h = 25;
    i32 rows = (ph - 50) / row_h;
    i32 total = st->palette_query[0] == '>' ? g_pal_cmd_count : g_pal_count;
    if (total > rows) total = rows;
    for (i32 i = 0; i < total; ++i) {
        DrawRect rr = draw_rect(px + 6, py + 44 + i * row_h, pw - 12, row_h);
        if (i == st->palette_sel) app_rect(app, (f32)rr.x, (f32)rr.y, (f32)rr.w, (f32)rr.h, th->row_selected);
        char line[512];
        if (st->palette_query[0] == '>') {
            cstr_fmt(line, sizeof(line), "%s", g_pal_cmds[i].label);
        } else {
            char sz[32];
            treemap_fmt_size(g_pal_items[i].bytes, sz, sizeof(sz));
            cstr_fmt(line, sizeof(line), "%s%s  -  %s", g_pal_items[i].path,
                     g_pal_items[i].is_dir ? "/" : "", sz);
        }
        app_text(app, (f32)(rr.x + 6), (f32)(rr.y + 4), rr, i == st->palette_sel ? th->text : th->text_muted,
                 0, "%s", line);
    }
    if (total == 0) {
        app_text(app, (f32)(px + 16), (f32)(py + 50), draw_rect(px, py, pw, ph), th->text_muted, 0,
                 "No matches");
    }
    app_text(app, (f32)(px + 12), (f32)(py + ph - 22), draw_rect(px, py, pw, ph), th->text_dim, 0,
             "Type to search files; prefix > for commands. Enter opens, Esc closes.");
}

static void tm_draw_menu(App *app, AppState *st, const TreemapServices *svc) {
    const UITheme *th = ui_theme();
    if (st->menu_kind == TM_MENU_LENS) {
        i32 row_h = 25;
        i32 mw = 190;
        i32 mh = TREEMAP_LENS_COUNT * row_h + 8;
        DrawRect r = draw_rect(st->menu_x, st->menu_y, mw, mh);
        app_rect(app, (f32)r.x - 1.0f, (f32)r.y - 1.0f, (f32)r.w + 2.0f, (f32)r.h + 2.0f, th->popup_border);
        app_rect(app, (f32)r.x, (f32)r.y, (f32)r.w, (f32)r.h, th->popup_bg);
        for (i32 i = 0; i < TREEMAP_LENS_COUNT; ++i) {
            DrawRect rr = draw_rect(r.x + 4, r.y + 4 + i * row_h, mw - 8, row_h);
            if (i == st->lens) app_rect(app, (f32)rr.x, (f32)rr.y, (f32)rr.w, (f32)rr.h, th->row_selected);
            app_text(app, (f32)(rr.x + 6), (f32)(rr.y + 4), rr, th->text, 0, "%s", TREEMAP_LENS_LABELS[i]);
        }
        return;
    }
    if (st->menu_kind == TM_MENU_CONTEXT) {
        const char *items[10];
        i32 ids[10];
        i32 n = 0;
        items[n] = st->menu_is_dir ? "Open folder" : "Open";
        ids[n++] = 1;
        items[n] = "Preview in side panel";
        ids[n++] = 2;
        items[n] = "Rename...";
        ids[n++] = 10;
        items[n] = "Move to folder...";
        ids[n++] = 11;
        items[n] = "Move to Trash";
        ids[n++] = 12;
        items[n] = "Delete permanently...";
        ids[n++] = 13;
        if (!st->menu_is_dir && svc && svc->can_launch && svc->can_launch(st->menu_path)) {
            items[n] = "Run executable";
            ids[n++] = 14;
        }
        if (st->menu_is_dir) {
            items[n] = tm_is_favorite(st, st->menu_path) ? "Unpin folder" : "Pin folder";
            ids[n++] = 15;
        }
        i32 row_h = 25;
        i32 mw = 200;
        i32 mh = n * row_h + 8;
        DrawRect r = draw_rect(st->menu_x, st->menu_y, mw, mh);
        app_rect(app, (f32)r.x - 1.0f, (f32)r.y - 1.0f, (f32)r.w + 2.0f, (f32)r.h + 2.0f, th->popup_border);
        app_rect(app, (f32)r.x, (f32)r.y, (f32)r.w, (f32)r.h, th->popup_bg);
        for (i32 i = 0; i < n; ++i) {
            DrawRect rr = draw_rect(r.x + 4, r.y + 4 + i * row_h, mw - 8, row_h);
            app_text(app, (f32)(rr.x + 6), (f32)(rr.y + 4), rr, th->text, 0, "%s", items[i]);
        }
        (void)ids;
    }
}

static void tm_draw_modal(App *app, AppState *st, DrawRect b) {
    const UITheme *th = ui_theme();
    if (st->modal == TM_MODAL_NONE) return;
    app_rect(app, (f32)b.x, (f32)b.y, (f32)b.w, (f32)b.h, tm_alpha(draw_color(0, 0, 0, 255), 120));
    i32 mw = Min(560, b.w - 60);
    i32 mh = 190;
    i32 mx = b.x + (b.w - mw) / 2;
    i32 my = b.y + (b.h - mh) / 2;
    app_rect(app, (f32)mx - 1.0f, (f32)my - 1.0f, (f32)mw + 2.0f, (f32)mh + 2.0f, th->popup_border);
    app_rect(app, (f32)mx, (f32)my, (f32)mw, (f32)mh, th->popup_bg);
    const char *title = "Open folder";
    if (st->modal == TM_MODAL_RENAME) title = "Rename";
    else if (st->modal == TM_MODAL_MOVE) title = "Move to folder";
    else if (st->modal == TM_MODAL_PERM_DELETE) title = "Delete permanently";
    else if (st->modal == TM_MODAL_EMPTY_TRASH) title = "Empty trash";
    app_text(app, (f32)(mx + 18), (f32)(my + 14), draw_rect(mx, my, mw, 36), th->text, UI_BOLD, "%s", title);
    if (st->modal == TM_MODAL_PERM_DELETE || st->modal == TM_MODAL_EMPTY_TRASH) {
        app_text(app, (f32)(mx + 18), (f32)(my + 58), draw_rect(mx, my, mw, 80), th->text_muted, 0,
                 st->modal == TM_MODAL_PERM_DELETE
                     ? "This cannot be undone. Delete this item permanently?"
                     : "This permanently deletes everything in the app trash.");
        if (st->modal == TM_MODAL_PERM_DELETE) {
            app_text(app, (f32)(mx + 18), (f32)(my + 82), draw_rect(mx, my, mw, 40), th->text_dim, 0,
                     "%s", st->modal_path);
        }
    } else {
        app_rect(app, (f32)(mx + 18), (f32)(my + 62), (f32)(mw - 36), 32.0f, th->sunken_bg);
        if (st->modal_input[0]) {
            app_text(app, (f32)(mx + 26), (f32)(my + 70), draw_rect(mx, my, mw, 40), th->text, 0, "%s",
                     st->modal_input);
        } else {
            app_text(app, (f32)(mx + 26), (f32)(my + 70), draw_rect(mx, my, mw, 40), th->text_dim, 0,
                     "Folder path...");
        }
        if (st->focus_field == TM_FOCUS_MODAL) {
            f32 w = app->host && app->host->measure_text
                ? app->host->measure_text(0, (f32)app->text.size, st->modal_input,
                                          (i32)cstr_len(st->modal_input)) : 0.0f;
            app_rect(app, (f32)(mx + 26) + w + 1.0f, (f32)(my + 65), 1.0f, 26.0f, th->focus_border);
        }
        if (st->modal == TM_MODAL_MOVE) {
            app_text(app, (f32)(mx + 18), (f32)(my + 100), draw_rect(mx, my, mw, 30), th->text_dim, 0,
                     "Destination folder relative to root; use . for root.");
        } else if (st->modal == TM_MODAL_ROOT) {
            app_text(app, (f32)(mx + 18), (f32)(my + 100), draw_rect(mx, my, mw, 30), th->text_dim, 0,
                     "Current: %s  (relative paths resolve from here; Ctrl+U clears)",
                     st->modal_path[0] ? st->modal_path : st->root);
        }
    }
    DrawRect cancel = draw_rect(mx + mw - 200, my + mh - 44, 84, 28);
    DrawRect confirm = draw_rect(mx + mw - 106, my + mh - 44, 88, 28);
    tm_draw_button(app, cancel, "Cancel", 0, 1);
    tm_draw_button(app, confirm, st->modal == TM_MODAL_PERM_DELETE || st->modal == TM_MODAL_EMPTY_TRASH
                     ? "Delete" : "OK", 0, 1);
    (void)title;
}

/* ---- Control bridge command execution ---- */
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
typedef struct {
    AppState *st;
} TmDrawCtx;

static void tm_render(App *app, DrawRect bounds, void *data) {
    AppState *st = ((TmDrawCtx *)data)->st;
    const TreemapServices *svc = app->host ? app->host->treemap : NULL;
    FrameInput *in = &app->input;
    u64 now_ms = tm_now_ms(in);
    g_anim_now_ms = now_ms;
    app->text.size = 14;
    app->window.event_driven = 1;

    if (!svc) {
        app_text(app, (f32)(bounds.x + 20), (f32)(bounds.y + 20), bounds, ui_theme()->err, 0,
                 "Treemap services are unavailable.");
        return;
    }

    /* Keep the mirrored root in sync with host startup/forwarded paths. */
    const char *svc_root = svc->current_root ? svc->current_root() : "";
    if (svc_root && svc_root[0] && !cstr_eq(st->root, svc_root)) {
        cstr_fmt(st->root, sizeof(st->root), "%s", svc_root);
        cstr_fmt(st->last_root, sizeof(st->last_root), "%s", svc_root);
        st->zoom_path[0] = '\0';
        st->nav_len = 1;
        st->nav_pos = 0;
        st->nav[0][0] = '\0';
        st->viewer_open = 0;
        st->selected_valid = 0;
        st->hover_valid = 0;
        st->preview_req_valid = 0;
        st->index_gen = 0;
        g_layout_valid = 0;
        tm_recent_add(st, svc_root);
        tm_mark_persist(st);
    } else if ((!svc_root || !svc_root[0]) && st->root[0]) {
        st->root[0] = '\0';
        st->zoom_path[0] = '\0';
        st->nav_len = 1;
        st->nav_pos = 0;
        st->nav[0][0] = '\0';
        st->viewer_open = 0;
        st->index_gen = 0;
        g_layout_valid = 0;
    }

    /* Drain host/agent UI commands. */
    for (i32 ci = 0; ci < 4 && svc->poll_control; ++ci) {
        char cmd[2048];
        u64 seq = 0;
        if (!svc->poll_control(cmd, sizeof(cmd), &seq)) break;
        char reply[1024];
        tm_exec_control(app, st, svc, cmd, reply, sizeof(reply));
        if (svc->answer_control) svc->answer_control(seq, reply);
    }

    const FileIndexSnapshot *snap = svc->files ? svc->files->acquire() : NULL;
    const PreviewAPI *pvapi = svc->preview;

    if (snap) {
        if (snap->generation != st->index_gen) {
            st->index_gen = snap->generation;
            st->palette_dirty = 1;
        }
        st->scanning = (snap->flags & TM_INDEX_FLAG_SCANNING) || !(snap->flags & TM_INDEX_FLAG_COMPLETE) ||
                       (svc->files && svc->files->busy());
        st->truncated = (snap->flags & TM_INDEX_FLAG_TRUNCATED) != 0;
        st->total_bytes = snap->total_bytes;
        st->node_count = snap->node_count;
        st->scan_ms = snap->scan_ms;
    }
    if (pvapi && pvapi->repo_state) {
        char branch[64];
        branch[0] = '\0';
        i32 repo = pvapi->repo_state(branch, sizeof(branch));
        if (repo != st->git_repo || !cstr_eq(branch, st->git_branch)) {
            st->git_repo = repo;
            cstr_fmt(st->git_branch, sizeof(st->git_branch), "%s", branch);
            st->preview_req_valid = 0;
        }
    }
    if (svc->ops) {
        st->can_undo = svc->ops->can_undo() > 0;
        st->can_redo = svc->ops->can_redo() > 0;
        if (st->op_id) {
            FileOpStatus ost;
            MemoryZeroStruct(&ost);
            if (svc->ops->status(st->op_id, &ost)) {
                st->can_undo = ost.can_undo > 0;
                st->can_redo = ost.can_redo > 0;
                if ((ost.state == TM_FILEOP_STATE_DONE || ost.state == TM_FILEOP_STATE_FAILED) &&
                    !st->op_reported) {
                    st->op_reported = 1;
                    st->op_pid = ost.pid;
                    if (ost.state == TM_FILEOP_STATE_FAILED) {
                        tm_set_toast(st, now_ms, ost.message[0] ? ost.message : "File operation failed");
                    } else if (st->op_seen_kind == TM_FILEOP_LAUNCH) {
                        if (ost.pid > 1) {
                            char msg[64];
                            cstr_fmt(msg, sizeof(msg), "Launched (pid %lld)", (i64)ost.pid);
                            tm_set_toast(st, now_ms, msg);
                        } else {
                            tm_set_toast(st, now_ms, "Launched");
                        }
                    } else {
                        st->selected_valid = 0;
                        st->hover_valid = 0;
                        if (svc->files) svc->files->request_rescan();
                    }
                    st->op_id = 0;
                }
            }
        }
    }

    if (!st->root[0]) {
        /* Start screen */
        const UITheme *th = ui_theme();
        app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, th->canvas_bg);
        i32 x = bounds.x + 40;
        i32 y = bounds.y + 42;
        app_text(app, (f32)x, (f32)y, bounds, th->text, UI_BOLD, "Treemap");
        app_text(app, (f32)x, (f32)(y + 28), bounds, th->text_muted, 0,
                 "Fast disk treemap. Open a folder, pick a recent or pinned directory.");
        DrawRect input = draw_rect(x, y + 66, Max(260, bounds.w - 220), 34);
        DrawRect openbtn = draw_rect(input.x + input.w + 10, y + 66, 96, 34);
        app_rect(app, (f32)input.x, (f32)input.y, (f32)input.w, (f32)input.h, th->sunken_bg);
        app_text(app, (f32)(input.x + 10), (f32)(input.y + 8), input, th->text, 0, "%s",
                 st->root_input[0] ? st->root_input : "Folder path...");
        tm_draw_button(app, openbtn, "Open", 0, 1);
        i32 ly = input.y + 58;
        app_text(app, (f32)x, (f32)ly, bounds, th->text_muted, UI_BOLD, "Pinned");
        ly += 24;
        i32 fshown = 0;
        for (i32 i = 0; i < st->fav_count && fshown < 8; ++i) {
            DrawRect row = draw_rect(x, ly, bounds.w - 80, 26);
            if (tm_rect_contains(row, in->mouse_x, in->mouse_y)) {
                app_rect(app, (f32)row.x, (f32)row.y, (f32)row.w, (f32)row.h, th->row_hover);
            }
            app_text(app, (f32)(row.x + 6), (f32)(row.y + 4), row, th->text, 0, "%s", st->favorites[i]);
            ly += 27;
            fshown++;
        }
        if (fshown == 0) {
            app_text(app, (f32)x, (f32)ly, bounds, th->text_dim, 0, "No pinned folders yet.");
            ly += 24;
        }
        ly += 12;
        app_text(app, (f32)x, (f32)ly, bounds, th->text_muted, UI_BOLD, "Recent");
        ly += 24;
        i32 rshown = 0;
        for (i32 i = 0; i < st->recent_count && rshown < 8; ++i) {
            DrawRect row = draw_rect(x, ly, bounds.w - 80, 26);
            if (tm_rect_contains(row, in->mouse_x, in->mouse_y)) {
                app_rect(app, (f32)row.x, (f32)row.y, (f32)row.w, (f32)row.h, th->row_hover);
            }
            app_text(app, (f32)(row.x + 6), (f32)(row.y + 4), row, th->text, 0, "%s", st->recents[i]);
            ly += 27;
            rshown++;
        }
        if (rshown == 0) {
            app_text(app, (f32)x, (f32)ly, bounds, th->text_dim, 0, "No recent folders yet.");
        }
        if (st->focus_field == TM_FOCUS_NONE || st->focus_field == TM_FOCUS_ROOT) {
            st->focus_field = TM_FOCUS_ROOT;
            tm_edit_text(in, st->root_input, sizeof(st->root_input));
            if (key_went_down(in, KEY_ENTER) && st->root_input[0]) {
                if (!tm_open_root(st, svc, st->root_input, now_ms)) tm_set_toast(st, now_ms, "Unable to open folder");
            }
        }
        if (mouse_button_went_down(in, MOUSE_BUTTON_LEFT)) {
            if (tm_rect_contains(input, in->mouse_x, in->mouse_y)) st->focus_field = TM_FOCUS_ROOT;
            if (tm_rect_contains(openbtn, in->mouse_x, in->mouse_y)) {
                if (!st->root_input[0]) {
                    tm_set_toast(st, now_ms, "Enter a folder path first");
                } else if (!tm_open_root(st, svc, st->root_input, now_ms)) {
                    tm_set_toast(st, now_ms, "Unable to open that folder");
                }
            }
            i32 cy = input.y + 58 + 24;
            for (i32 i = 0; i < st->fav_count && i < 8; ++i, cy += 27) {
                DrawRect row = draw_rect(x, cy, bounds.w - 80, 26);
                if (tm_rect_contains(row, in->mouse_x, in->mouse_y)) {
                    if (!tm_open_root(st, svc, st->favorites[i], now_ms)) {
                        tm_set_toast(st, now_ms, "Pinned folder is unavailable");
                    }
                    break;
                }
            }
            cy = input.y + 58 + 24 + (Min(st->fav_count, 8) ? Min(st->fav_count, 8) * 27 + 12 : 36) + 24;
            for (i32 i = 0; i < st->recent_count && i < 8; ++i, cy += 27) {
                DrawRect row = draw_rect(x, cy, bounds.w - 80, 26);
                if (tm_rect_contains(row, in->mouse_x, in->mouse_y)) {
                    if (!tm_open_root(st, svc, st->recents[i], now_ms)) {
                        tm_set_toast(st, now_ms, "Recent folder is unavailable");
                    }
                    break;
                }
            }
        }
        if (now_ms < st->toast_until_ms && st->toast[0]) {
            DrawRect tr = draw_rect(bounds.x + 40, bounds.y + bounds.h - 40, 360, 26);
            app_rect(app, (f32)tr.x, (f32)tr.y, (f32)tr.w, (f32)tr.h, th->popup_bg);
            app_text(app, (f32)(tr.x + 8), (f32)(tr.y + 4), tr, th->text, 0, "%s", st->toast);
        }
        if (snap) svc->files->release(snap);
        tm_persist_save(st, svc);
        return;
    }

    /* Geometry */
    TmChrome c;
    if (st->viewer_open) {
        /* Viewer fills the window. */
        MemoryZeroStruct(&c);
    } else {
        tm_chrome_compute(st, bounds, &c);
    }

    if (!st->viewer_open) {
        i32 need = !g_layout_valid || g_layout_gen != st->index_gen ||
                   g_layout_w != c.canvas.w || g_layout_h != c.canvas.h ||
                   g_layout_x != c.canvas.x || g_layout_y != c.canvas.y ||
                   !cstr_eq(g_layout_zoom, st->zoom_path);
        if (need) {
            tm_rebuild_layout(st, svc, snap, c.canvas, now_ms);
        }
    }

    /* Hover + input */
    f32 mx = in->mouse_x;
    f32 my = in->mouse_y;
    i32 hover_tile = -1;
    if (!st->viewer_open && st->menu_kind == TM_MENU_NONE && st->modal == TM_MODAL_NONE) {
        if (tm_rect_contains(c.canvas, mx, my)) {
            for (i32 i = (i32)g_tile_count - 1; i >= 0; --i) {
                TreemapTile *t = &g_tiles[i];
                if (mx >= t->x && my >= t->y && mx < t->x + t->w && my < t->y + t->h) {
                    hover_tile = i;
                    break;
                }
            }
        }
        char hpath[TM_APP_PATH_MAX];
        hpath[0] = '\0';
        if (hover_tile >= 0 && snap) {
            tm_node_path(svc, snap, (u32)g_tiles[hover_tile].node_index, hpath, sizeof(hpath));
        }
        if (hpath[0]) {
            if (!st->hover_valid || !cstr_eq(st->hover_path, hpath)) {
                st->hover_valid = 1;
                cstr_fmt(st->hover_path, sizeof(st->hover_path), "%s", hpath);
                st->hover_since_ms = now_ms;
            }
        } else {
            st->hover_valid = 0;
            st->hover_path[0] = '\0';
        }
    }

    if (svc->files) {
        if (svc->files->needs_redraw) { /* host loop also polls this; harmless */ }
    }
    /* Back / forward mouse buttons and Alt+Left/Right. */
    if (mouse_button_went_down(in, MOUSE_BUTTON_BACK) || in->nav_back) {
        if (tm_nav_back(st)) st->preview_req_valid = 0;
    }
    if (mouse_button_went_down(in, MOUSE_BUTTON_FORWARD) || in->nav_forward) {
        tm_nav_forward(st);
    }

    /* Keyboard/mouse by context. */
    if (st->modal != TM_MODAL_NONE) {
        if (st->focus_field == TM_FOCUS_MODAL &&
            (st->modal == TM_MODAL_ROOT || st->modal == TM_MODAL_RENAME || st->modal == TM_MODAL_MOVE)) {
            tm_edit_text(in, st->modal_input, sizeof(st->modal_input));
        }
        if (key_went_down(in, KEY_ESCAPE)) {
            st->modal = TM_MODAL_NONE;
            st->focus_field = TM_FOCUS_NONE;
        } else if (key_went_down(in, KEY_ENTER) &&
                   (st->modal == TM_MODAL_ROOT || st->modal == TM_MODAL_RENAME || st->modal == TM_MODAL_MOVE)) {
            tm_modal_confirm(st, svc, now_ms);
        }
        if (mouse_button_went_down(in, MOUSE_BUTTON_LEFT)) {
            i32 mw = Min(560, bounds.w - 60);
            i32 mh = 190;
            i32 mx0 = bounds.x + (bounds.w - mw) / 2;
            i32 my0 = bounds.y + (bounds.h - mh) / 2;
            DrawRect cancel = draw_rect(mx0 + mw - 200, my0 + mh - 44, 84, 28);
            DrawRect confirm = draw_rect(mx0 + mw - 106, my0 + mh - 44, 88, 28);
            if (tm_rect_contains(cancel, mx, my)) {
                st->modal = TM_MODAL_NONE;
                st->focus_field = TM_FOCUS_NONE;
            } else if (tm_rect_contains(confirm, mx, my)) {
                tm_modal_confirm(st, svc, now_ms);
            } else if (st->modal == TM_MODAL_ROOT || st->modal == TM_MODAL_RENAME || st->modal == TM_MODAL_MOVE) {
                if (tm_rect_contains(draw_rect(mx0 + 18, my0 + 62, mw - 36, 32), mx, my)) {
                    st->focus_field = TM_FOCUS_MODAL;
                }
            }
        }
    } else if (st->palette_open) {
        st->focus_field = TM_FOCUS_PALETTE;
        tm_palette_refresh(st, svc, snap);
        tm_edit_text(in, st->palette_query, sizeof(st->palette_query));
        i32 total = st->palette_query[0] == '>' ? g_pal_cmd_count : g_pal_count;
        if (key_went_down(in, KEY_DOWN)) st->palette_sel = total > 0 ? (st->palette_sel + 1) % total : 0;
        if (key_went_down(in, KEY_UP)) st->palette_sel = total > 0 ? (st->palette_sel + total - 1) % total : 0;
        if (key_went_down(in, KEY_ESCAPE)) {
            st->palette_open = 0;
            st->focus_field = st->find_open ? TM_FOCUS_FIND : TM_FOCUS_NONE;
        } else if (key_went_down(in, KEY_ENTER) && total > 0) {
            tm_palette_activate(app, st, svc, snap, now_ms);
        }
        if (mouse_button_went_down(in, MOUSE_BUTTON_LEFT)) {
            i32 pw = Min(640, Max(360, bounds.w - 80));
            i32 ph = Min(430, Max(220, bounds.h - 120));
            i32 px = bounds.x + (bounds.w - pw) / 2;
            i32 py = bounds.y + Max(50, (bounds.h - ph) / 4);
            i32 row_h = 25;
            if (!tm_rect_contains(draw_rect(px, py, pw, ph), mx, my)) {
                st->palette_open = 0;
                st->focus_field = TM_FOCUS_NONE;
            } else {
                for (i32 i = 0; i < total && i < (ph - 50) / row_h; ++i) {
                    DrawRect rr = draw_rect(px + 6, py + 44 + i * row_h, pw - 12, row_h);
                    if (tm_rect_contains(rr, mx, my)) {
                        st->palette_sel = i;
                        tm_palette_activate(app, st, svc, snap, now_ms);
                        break;
                    }
                }
            }
        }
    } else if (st->menu_kind != TM_MENU_NONE) {
        if (key_went_down(in, KEY_ESCAPE)) {
            st->menu_kind = TM_MENU_NONE;
        } else if (mouse_button_went_down(in, MOUSE_BUTTON_LEFT)) {
            if (st->menu_kind == TM_MENU_LENS) {
                i32 row_h = 25;
                DrawRect r = draw_rect(st->menu_x, st->menu_y, 190, TREEMAP_LENS_COUNT * row_h + 8);
                i32 picked = -1;
                for (i32 i = 0; i < TREEMAP_LENS_COUNT; ++i) {
                    DrawRect rr = draw_rect(r.x + 4, r.y + 4 + i * row_h, 190 - 8, row_h);
                    if (tm_rect_contains(rr, mx, my)) picked = i;
                }
                if (picked >= 0) {
                    st->lens = picked;
                    st->preview_req_valid = 0;
                    tm_mark_persist(st);
                }
                st->menu_kind = TM_MENU_NONE;
            } else {
                i32 row_h = 25;
                i32 ids[10];
                i32 n = 0;
                ids[n++] = 1;
                ids[n++] = 2;
                ids[n++] = 10;
                ids[n++] = 11;
                ids[n++] = 12;
                ids[n++] = 13;
                if (!st->menu_is_dir && svc->can_launch && svc->can_launch(st->menu_path)) ids[n++] = 14;
                if (st->menu_is_dir) ids[n++] = 15;
                i32 mx0 = st->menu_x;
                i32 my0 = st->menu_y;
                i32 picked = -1;
                for (i32 i = 0; i < n; ++i) {
                    DrawRect rr = draw_rect(mx0 + 4, my0 + 4 + i * row_h, 200 - 8, row_h);
                    if (tm_rect_contains(rr, mx, my)) picked = ids[i];
                }
                st->menu_kind = TM_MENU_NONE;
                if (picked == 1) {
                    tm_text_click_open(st, svc, st->menu_path);
                } else if (picked == 2) {
                    cstr_fmt(st->selected_path, sizeof(st->selected_path), "%s", st->menu_path);
                    st->selected_valid = 1;
                    st->preview_enabled = 1;
                    st->preview_req_valid = 0;
                    tm_mark_persist(st);
                } else if (picked == 10) {
                    st->modal = TM_MODAL_RENAME;
                    cstr_fmt(st->modal_path, sizeof(st->modal_path), "%s", st->menu_path);
                    cstr_fmt(st->modal_input, sizeof(st->modal_input), "%s", tm_basename(st->menu_path));
                    st->focus_field = TM_FOCUS_MODAL;
                } else if (picked == 11) {
                    st->modal = TM_MODAL_MOVE;
                    cstr_fmt(st->modal_path, sizeof(st->modal_path), "%s", st->menu_path);
                    cstr_fmt(st->modal_input, sizeof(st->modal_input), "%s", st->zoom_path[0] ? st->zoom_path : ".");
                    st->focus_field = TM_FOCUS_MODAL;
                } else if (picked == 12) {
                    tm_submit_simple(st, svc, TM_FILEOP_TRASH, st->menu_path, "", now_ms);
                } else if (picked == 13) {
                    st->modal = TM_MODAL_PERM_DELETE;
                    cstr_fmt(st->modal_path, sizeof(st->modal_path), "%s", st->menu_path);
                    st->focus_field = TM_FOCUS_MODAL;
                } else if (picked == 14) {
                    tm_submit_simple(st, svc, TM_FILEOP_LAUNCH, st->menu_path, "", now_ms);
                } else if (picked == 15) {
                    tm_fav_toggle(st, st->menu_path);
                }
            }
        }
        if (st->menu_kind != TM_MENU_NONE && mouse_button_went_down(in, MOUSE_BUTTON_RIGHT)) {
            st->menu_kind = TM_MENU_NONE;
        }
    } else if (st->viewer_open) {
        i32 bh = 34;
        DrawRect vbar = draw_rect(bounds.x, bounds.y, bounds.w, bh);
        DrawRect back = draw_rect(bounds.x + 8, bounds.y + 4, 60, 26);
        i32 can_run = svc->can_launch && svc->can_launch(st->viewer_path);
        DrawRect runb = draw_rect(bounds.x + bounds.w - 78, bounds.y + 4, 70, 26);
        DrawRect body = draw_rect(bounds.x, bounds.y + bh + 1, bounds.w, bounds.h - bh - 1);
        if (key_went_down(in, KEY_ESCAPE)) {
            st->viewer_open = 0;
            st->viewer_path[0] = '\0';
            st->viewer_scroll = 0;
        }
        i32 rows = (body.h - 8) / 17;
        if (rows < 1) rows = 1;
        if (key_went_down(in, KEY_PAGEDOWN) || key_went_down(in, KEY_SPACE)) st->viewer_scroll += rows;
        if (key_went_down(in, KEY_PAGEUP)) st->viewer_scroll -= rows;
        if (key_went_down(in, KEY_DOWN)) st->viewer_scroll++;
        if (key_went_down(in, KEY_UP)) st->viewer_scroll--;
        if (in->wheel_y > 0.0f) st->viewer_scroll -= Max(1, (i32)in->wheel_y * 3);
        if (in->wheel_y < 0.0f) st->viewer_scroll += Max(1, (i32)(-in->wheel_y) * 3);
        if (st->viewer_scroll < 0) st->viewer_scroll = 0;
        if (mouse_button_went_down(in, MOUSE_BUTTON_LEFT)) {
            if (tm_rect_contains(back, mx, my)) {
                st->viewer_open = 0;
                st->viewer_path[0] = '\0';
                st->viewer_scroll = 0;
            } else if (can_run && tm_rect_contains(runb, mx, my)) {
                tm_submit_simple(st, svc, TM_FILEOP_LAUNCH, st->viewer_path, "", now_ms);
                st->viewer_click_ms = 0;
            } else if (tm_rect_contains(body, mx, my)) {
                if (now_ms > 0 && st->viewer_click_ms > 0 && now_ms - st->viewer_click_ms < 380 && can_run) {
                    tm_submit_simple(st, svc, TM_FILEOP_LAUNCH, st->viewer_path, "", now_ms);
                    st->viewer_click_ms = 0;
                } else {
                    st->viewer_click_ms = now_ms;
                }
            }
        }
        (void)vbar;
    } else {
        /* Normal treemap mode. */
        i32 in_find_field = (st->focus_field == TM_FOCUS_FIND && st->find_open);
        if (in_find_field) {
            tm_edit_text(in, st->find_query, sizeof(st->find_query));
            if (key_went_down(in, KEY_ESCAPE)) {
                st->find_open = 0;
                st->focus_field = TM_FOCUS_NONE;
            } else if (key_went_down(in, KEY_ENTER) && st->find_query[0]) {
                i32 matches = 0;
                char match_path[TM_APP_PATH_MAX];
                match_path[0] = '\0';
                for (u32 i = 0; i < g_tile_count; ++i) {
                    char nm[128];
                    tm_node_name(snap, (u32)g_tiles[i].node_index, nm, sizeof(nm));
                    if (tm_ci_contains(nm, st->find_query)) {
                        matches++;
                        tm_node_path(svc, snap, (u32)g_tiles[i].node_index, match_path, sizeof(match_path));
                    }
                }
                if (matches == 1) {
                    tm_text_click_open(st, svc, match_path);
                    st->find_open = 0;
                    st->focus_field = TM_FOCUS_NONE;
                } else if (matches > 1) {
                    st->find_open = 0;
                    st->palette_open = 1;
                    cstr_fmt(st->palette_query, sizeof(st->palette_query), "%s", st->find_query);
                    st->palette_last_query[0] = '\0';
                    st->palette_dirty = 1;
                    st->palette_sel = 0;
                    st->focus_field = TM_FOCUS_PALETTE;
                }
            }
        }
        int ctrl = (in->modifiers & MODIFIER_CTRL) != 0;
        if (!in_find_field) {
            if (key_went_down(in, KEY_ESCAPE)) {
                if (st->find_open) {
                    st->find_open = 0;
                    st->focus_field = TM_FOCUS_NONE;
                } else {
                    tm_nav_back(st);
                }
            }
            if (ctrl && key_went_down(in, 'f')) {
                st->find_open = 1;
                st->focus_field = TM_FOCUS_FIND;
            } else if (!ctrl && key_went_down(in, '/')) {
                st->find_open = 1;
                st->focus_field = TM_FOCUS_FIND;
            } else if (ctrl && (key_went_down(in, 'p') || key_went_down(in, 'k'))) {
                st->palette_open = 1;
                st->palette_query[0] = '\0';
                st->palette_last_query[0] = '\0';
                st->palette_dirty = 1;
                st->palette_sel = 0;
                st->focus_field = TM_FOCUS_PALETTE;
            } else if (!ctrl && key_went_down(in, 'p')) {
                st->preview_enabled = !st->preview_enabled;
                tm_mark_persist(st);
            } else if (!ctrl && key_went_down(in, 'g')) {
                st->lens = st->lens == TREEMAP_LENS_GIT_DIFF ? TREEMAP_LENS_FILE_TYPE : TREEMAP_LENS_GIT_DIFF;
                st->preview_req_valid = 0;
                tm_mark_persist(st);
            } else if (!ctrl && key_went_down(in, 'r')) {
                if (svc->files) svc->files->request_rescan();
                tm_set_toast(st, now_ms, "Rescan started");
            } else if (ctrl && key_went_down(in, 'z')) {
                tm_execute_cmd(st, svc, TM_CFG_UNDO, now_ms);
            } else if (ctrl && (key_went_down(in, 'y') || (key_is_held(in, KEY_SHIFT) && key_went_down(in, 'z')))) {
                tm_execute_cmd(st, svc, TM_CFG_REDO, now_ms);
            } else if (key_went_down(in, KEY_DELETE) && st->selected_valid) {
                tm_submit_simple(st, svc, TM_FILEOP_TRASH, st->selected_path, "", now_ms);
            } else if ((key_went_down(in, KEY_LEFT) || key_went_down(in, KEY_UP) ||
                        key_went_down(in, KEY_RIGHT) || key_went_down(in, KEY_DOWN)) && g_tile_count > 0) {
                i32 cur = -1;
                for (u32 i = 0; i < g_tile_count; ++i) {
                    char p[TM_APP_PATH_MAX];
                    p[0] = '\0';
                    tm_node_path(svc, snap, (u32)g_tiles[i].node_index, p, sizeof(p));
                    if (st->selected_valid && cstr_eq(p, st->selected_path)) {
                        cur = (i32)i;
                        break;
                    }
                }
                i32 delta = (key_went_down(in, KEY_LEFT) || key_went_down(in, KEY_UP)) ? -1 : 1;
                if (cur < 0) cur = 0;
                else cur = (cur + delta + (i32)g_tile_count) % (i32)g_tile_count;
                char p[TM_APP_PATH_MAX];
                p[0] = '\0';
                tm_node_path(svc, snap, (u32)g_tiles[cur].node_index, p, sizeof(p));
                if (p[0]) {
                    cstr_fmt(st->selected_path, sizeof(st->selected_path), "%s", p);
                    st->selected_valid = 1;
                    st->preview_req_valid = 0;
                }
            }
        }
        if (mouse_button_went_down(in, MOUSE_BUTTON_LEFT)) {
            if (tm_rect_contains(c.back, mx, my)) {
                tm_nav_back(st);
                st->preview_req_valid = 0;
            } else if (tm_rect_contains(c.fwd, mx, my)) {
                tm_nav_forward(st);
            } else if (tm_rect_contains(c.crumb, mx, my)) {
                tm_nav_enter(st, "");
            } else if (tm_rect_contains(c.lens, mx, my)) {
                st->menu_kind = TM_MENU_LENS;
                st->menu_x = c.lens.x;
                st->menu_y = c.lens.y + c.lens.h + 2;
            } else if (tm_rect_contains(c.preview, mx, my)) {
                st->preview_enabled = !st->preview_enabled;
                tm_mark_persist(st);
            } else if (tm_rect_contains(c.pin, mx, my)) {
                tm_fav_toggle(st, st->root);
            } else if (tm_rect_contains(c.refresh, mx, my)) {
                if (svc->files) svc->files->request_rescan();
                tm_set_toast(st, now_ms, "Rescan started");
            } else if (tm_rect_contains(c.find, mx, my)) {
                st->find_open = 1;
                st->focus_field = TM_FOCUS_FIND;
            } else if (tm_rect_contains(c.palette, mx, my)) {
                st->palette_open = 1;
                st->palette_query[0] = '\0';
                st->palette_last_query[0] = '\0';
                st->palette_dirty = 1;
                st->palette_sel = 0;
                st->focus_field = TM_FOCUS_PALETTE;
            } else if (tm_rect_contains(c.folder, mx, my)) {
                st->modal = TM_MODAL_ROOT;
                cstr_fmt(st->modal_path, sizeof(st->modal_path), "%s", st->root);
                st->modal_input[0] = '\0';
                st->focus_field = TM_FOCUS_MODAL;
            } else if (st->find_open && tm_rect_contains(draw_rect(c.canvas.x + (c.canvas.w - Min(460, Max(260, c.canvas.w - 40))) / 2, c.canvas.y + 8, Min(460, Max(260, c.canvas.w - 40)), 32), mx, my)) {
                st->focus_field = TM_FOCUS_FIND;
            } else if (st->preview_enabled && tm_rect_contains(c.preview_panel, mx, my)) {
                const char *p = st->preview_req_valid ? st->preview_req_path
                    : (st->hover_valid ? st->hover_path : st->selected_path);
                if (p && p[0]) {
                    cstr_fmt(st->viewer_path, sizeof(st->viewer_path), "%s", p);
                    st->viewer_open = 1;
                    st->viewer_scroll = 0;
                    st->preview_req_valid = 0;
                }
            } else if (st->preview_enabled && tm_rect_contains(c.splitter, mx, my)) {
                st->splitter_drag = 1;
            } else if (tm_rect_contains(c.canvas, mx, my) && hover_tile >= 0) {
                char path[TM_APP_PATH_MAX];
                path[0] = '\0';
                tm_node_path(svc, snap, (u32)g_tiles[hover_tile].node_index, path, sizeof(path));
                if (path[0]) {
                    cstr_fmt(st->selected_path, sizeof(st->selected_path), "%s", path);
                    st->selected_valid = 1;
                    st->preview_req_valid = 0;
                    i32 is_dir = snap && (snap->nodes[(u32)g_tiles[hover_tile].node_index].flags & TM_NODE_DIR);
                    if (is_dir) {
                        tm_nav_enter(st, path);
                    } else {
                        cstr_fmt(st->last_click_path, sizeof(st->last_click_path), "%s", path);
                        st->last_click_ms = now_ms;
                        tm_text_click_open(st, svc, path);
                    }
                }
            } else if (tm_rect_contains(c.canvas, mx, my)) {
                st->selected_valid = 0;
                st->preview_req_valid = 0;
            }
        }
        if (mouse_button_went_down(in, MOUSE_BUTTON_RIGHT)) {
            if (tm_rect_contains(c.canvas, mx, my) && hover_tile >= 0) {
                char path[TM_APP_PATH_MAX];
                path[0] = '\0';
                tm_node_path(svc, snap, (u32)g_tiles[hover_tile].node_index, path, sizeof(path));
                if (path[0]) {
                    st->menu_kind = TM_MENU_CONTEXT;
                    st->menu_x = (i32)mx;
                    st->menu_y = (i32)my;
                    cstr_fmt(st->menu_path, sizeof(st->menu_path), "%s", path);
                    st->menu_is_dir = snap && (snap->nodes[(u32)g_tiles[hover_tile].node_index].flags & TM_NODE_DIR);
                    cstr_fmt(st->selected_path, sizeof(st->selected_path), "%s", path);
                    st->selected_valid = 1;
                }
            }
        }
        if (st->splitter_drag) {
            if (mouse_button_is_held(in, MOUSE_BUTTON_LEFT)) {
                i32 pct = (i32)(((mx - (f32)bounds.x) / (f32)Max(1, bounds.w)) * 100.0f);
                st->preview_split_pct = Clamp(18, pct, 70);
                tm_mark_persist(st);
            } else {
                st->splitter_drag = 0;
            }
        }
        if (st->preview_enabled && in->wheel_y != 0.0f && tm_rect_contains(c.preview_panel, mx, my)) {
            i32 step = Max(1, (i32)(in->wheel_y < 0.0f ? -in->wheel_y * 3.0f : in->wheel_y * 3.0f));
            st->preview_scroll += in->wheel_y < 0.0f ? step : -step;
            if (st->preview_scroll < 0) st->preview_scroll = 0;
        }
    }

    /* Decide and request preview data after layout/selection updates. */
    const char *want_path = NULL;
    if (st->viewer_open) {
        want_path = st->viewer_path;
    } else if (st->preview_enabled) {
        if (st->hover_valid && now_ms >= st->hover_since_ms + 110ULL) want_path = st->hover_path;
        else if (st->selected_valid) want_path = st->selected_path;
    }
    i32 want_diff = st->lens == TREEMAP_LENS_GIT_DIFF && st->git_repo;
    if (pvapi && want_path && want_path[0]) {
        u64 sgen = snap ? snap->generation : 0;
        if (!st->preview_req_valid || !cstr_eq(st->preview_req_path, want_path) ||
            st->preview_req_want_diff != want_diff || st->preview_req_generation != sgen) {
            cstr_fmt(st->preview_req_path, sizeof(st->preview_req_path), "%s", want_path);
            st->preview_req_want_diff = want_diff;
            st->preview_req_generation = sgen;
            st->preview_req_valid = 1;
            pvapi->request(want_path, want_diff, sgen);
        }
    }
    const PreviewSnapshot *pv = pvapi ? pvapi->acquire() : NULL;

    /* Draw ------------------------------------------------------------------ */
    const UITheme *th = ui_theme();
    if (st->viewer_open) {
        app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, th->canvas_bg);
        i32 bh = 34;
        DrawRect vbar = draw_rect(bounds.x, bounds.y, bounds.w, bh);
        app_rect(app, (f32)vbar.x, (f32)vbar.y, (f32)vbar.w, (f32)vbar.h, th->chrome_bg);
        app_rect(app, (f32)vbar.x, (f32)(vbar.y + vbar.h - 1), (f32)vbar.w, 1.0f, th->seam);
        DrawRect back = draw_rect(bounds.x + 8, bounds.y + 4, 60, 26);
        tm_draw_button(app, back, "< Back", 0, 1);
        app_text(app, (f32)(back.x + back.w + 10), (f32)(bounds.y + 8),
                 draw_rect(back.x + back.w + 10, bounds.y, bounds.w - 260, bh), th->text, 0, "%s",
                 st->viewer_path);
        i32 can_run = svc->can_launch && svc->can_launch(st->viewer_path);
        if (can_run) {
            DrawRect runb = draw_rect(bounds.x + bounds.w - 78, bounds.y + 4, 70, 26);
            tm_draw_button(app, runb, "Run", 0, 1);
        }
        DrawRect body = draw_rect(bounds.x, bounds.y + bh + 1, bounds.w, bounds.h - bh - 1);
        tm_draw_preview_body(app, st, pv, body, &st->viewer_scroll, 1);
    } else {
        app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, th->canvas_bg);
        tm_draw_toolbar(app, st, &c);
        app_rect(app, (f32)c.canvas.x, (f32)c.canvas.y, (f32)c.canvas.w, (f32)c.canvas.h, th->sunken_bg);
        if (g_tile_count == 0) {
            const char *msg = st->scanning ? "Scanning folder..." : "No files in this folder";
            app_text(app, (f32)(c.canvas.x + 16), (f32)(c.canvas.y + 16), c.canvas, th->text_muted, 0, "%s", msg);
        }
        for (u32 i = 0; i < g_tile_count; ++i) {
            TreemapTile *t = &g_tiles[i];
            f32 x = 0.0f;
            f32 y = 0.0f;
            f32 w = 0.0f;
            f32 h = 0.0f;
            i32 animating = tm_animations_step(st, now_ms, &x, &y, &w, &h, i);
            f32 alpha_f = 1.0f;
            if (g_anim_kind[i] == 2 && g_anim_ms[i] > 0) {
                u64 elapsed = now_ms > g_anim_start[i] ? now_ms - g_anim_start[i] : 0;
                f32 k = Clamp(0.0f, (f32)elapsed / (f32)g_anim_ms[i], 1.0f);
                alpha_f = k;
            }
            if (w < 1.0f || h < 1.0f) continue;
            DrawColor fill = g_tile_colors[i];
            if (alpha_f < 1.0f) fill.a = (u8)((f32)fill.a * alpha_f);
            u32 node = (u32)t->node_index;
            i32 is_dir = snap && node < snap->node_count && (snap->nodes[node].flags & TM_NODE_DIR);
            char path[TM_APP_PATH_MAX];
            path[0] = '\0';
            tm_node_path(svc, snap, node, path, sizeof(path));
            i32 is_hover = st->hover_valid && cstr_eq(path, st->hover_path);
            i32 is_sel = st->selected_valid && cstr_eq(path, st->selected_path);
            i32 is_find = st->find_open && st->find_query[0] &&
                          g_labels[i][0] && tm_ci_contains(g_labels[i], st->find_query);
            f32 ix = x;
            f32 iy = y;
            f32 iw = w > 2.0f ? w - 1.0f : w;
            f32 ih = h > 2.0f ? h - 1.0f : h;
            if (is_dir && t->header_h >= 12.0f && ih > t->header_h + 1.0f) {
                DrawColor hdr = oklab_adjust(fill, th->is_light ? -0.05f : 0.06f, 1.12f);
                app_rect(app, ix, iy, iw, ih, tm_alpha(fill, 255));
                app_rect(app, ix + 1.0f, iy + 1.0f, Max(0.0f, iw - 2.0f), t->header_h - 1.0f, hdr);
                app_rect(app, ix + 1.0f, iy + t->header_h, Max(0.0f, iw - 2.0f), 1.0f,
                         oklab_adjust(fill, th->is_light ? -0.10f : 0.10f, 1.0f));
            } else {
                app_rect(app, ix, iy, iw, ih, fill);
            }
            if (is_find && alpha_f > 0.5f) {
                DrawColor edge = oklab_lerp(th->focus_border, th->text, 0.4f);
                app_rect(app, ix, iy, iw, 2.0f, edge);
                app_rect(app, ix, iy + ih - 2.0f, iw, 2.0f, edge);
                app_rect(app, ix, iy, 2.0f, ih, edge);
                app_rect(app, ix + iw - 2.0f, iy, 2.0f, ih, edge);
            }
            if (is_sel || is_hover) {
                DrawColor edge = is_sel ? th->focus_border : tm_alpha(th->text, 180);
                app_rect(app, ix, iy, iw, 2.0f, edge);
                app_rect(app, ix, iy + ih - 2.0f, iw, 2.0f, edge);
                app_rect(app, ix, iy, 2.0f, ih, edge);
                app_rect(app, ix + iw - 2.0f, iy, 2.0f, ih, edge);
            }
            DrawColor fg = tm_theme_text_on(fill);
            DrawRect clip = draw_rect((i32)ix + 1, (i32)iy + 1, Max(0, (i32)iw - 2), Max(0, (i32)ih - 2));
            if (alpha_f > 0.45f) {
                if (is_dir) {
                    if (t->header_h >= 14.0f && iw > 32.0f && g_labels[i][0]) {
                        DrawRect hc = draw_rect((i32)ix + 4, (i32)iy + 1, Max(0, (i32)iw - 8), Max(0, (i32)t->header_h - 1));
                        app_text(app, ix + 5.0f, iy + 2.0f, hc, fg, UI_BOLD, "%s", g_labels[i]);
                    }
                } else if (ih >= 20.0f && iw > 28.0f && g_labels[i][0]) {
                    app_text(app, ix + 5.0f, iy + 3.0f, clip, fg, 0, "%s", g_labels[i]);
                    if (ih >= 38.0f && iw > 54.0f && g_subs[i][0]) {
                        app_text(app, ix + 5.0f, iy + 19.0f, clip, tm_alpha(fg, 205), 0, "%s", g_subs[i]);
                    }
                }
            }
            (void)animating;
        }
        /* Deletion ghosts */
        for (u32 i = 0; i < g_ghost_count; ++i) {
            GhostTile *gh = &g_ghosts[i];
            u64 elapsed = now_ms > gh->start_ms ? now_ms - gh->start_ms : 0;
            f32 k = gh->ms ? Clamp(0.0f, (f32)elapsed / (f32)gh->ms, 1.0f) : 1.0f;
            f32 shrink = 1.0f - 0.10f * k;
            f32 cx = gh->x + gh->w * 0.5f;
            f32 cy = gh->y + gh->h * 0.5f;
            f32 w = gh->w * shrink;
            f32 h = gh->h * shrink;
            DrawColor col = gh->color;
            col.a = (u8)((f32)col.a * (1.0f - k));
            app_rect(app, cx - w * 0.5f, cy - h * 0.5f, w, h, col);
            if (h >= 22.0f && w > 30.0f && gh->label[0]) {
                app_text(app, cx - w * 0.5f + 5.0f, cy - h * 0.5f + 3.0f,
                         draw_rect((i32)(cx - w * 0.5f), (i32)(cy - h * 0.5f), (i32)w, (i32)h),
                         tm_alpha(tm_theme_text_on(gh->color), (u8)((f32)255 * (1.0f - k))), 0, "%s", gh->label);
            }
        }
        if (st->preview_enabled) {
            app_rect(app, (f32)c.splitter.x, (f32)c.splitter.y, (f32)c.splitter.w, (f32)c.splitter.h, th->seam);
            app_rect(app, (f32)c.preview_panel.x, (f32)c.preview_panel.y, (f32)c.preview_panel.w,
                     (f32)c.preview_panel.h, th->panel_bg);
            DrawRect ph = draw_rect(c.preview_panel.x, c.preview_panel.y, c.preview_panel.w, 26);
            app_rect(app, (f32)ph.x, (f32)ph.y, (f32)ph.w, (f32)ph.h, th->chrome_bg);
            app_text(app, (f32)(ph.x + 8), (f32)(ph.y + 4), ph, th->text_muted, 0, "%s  -  click to expand",
                     st->preview_req_path[0] ? st->preview_req_path : "Preview");
            DrawRect pbody = draw_rect(c.preview_panel.x, c.preview_panel.y + 27, c.preview_panel.w,
                                       Max(1, c.preview_panel.h - 27));
            tm_draw_preview_body(app, st, pv, pbody, &st->preview_scroll, 0);
        }
        if (st->find_open) {
            i32 matches = 0;
            if (st->find_query[0]) {
                for (u32 i = 0; i < g_tile_count; ++i) {
                    char nm[128];
                    tm_node_name(snap, (u32)g_tiles[i].node_index, nm, sizeof(nm));
                    if (tm_ci_contains(nm, st->find_query)) matches++;
                }
                tm_draw_find_bar(app, st, c.canvas, matches);
            } else {
                tm_draw_find_bar(app, st, c.canvas, -1);
            }
        }
        if (st->menu_kind != TM_MENU_NONE) tm_draw_menu(app, st, svc);
    }
    /* Ensure the annotations stay valid if compiler sees branches. */
    if (st->palette_open) tm_draw_palette(app, st, bounds, svc, snap);
    if (st->modal != TM_MODAL_NONE) tm_draw_modal(app, st, bounds);
    if (now_ms < st->toast_until_ms && st->toast[0]) {
        DrawRect tr = draw_rect(bounds.x + (bounds.w - 360) / 2, bounds.y + bounds.h - 40, 360, 28);
        app_rect(app, (f32)tr.x, (f32)tr.y, (f32)tr.w, (f32)tr.h, th->popup_bg);
        app_text(app, (f32)(tr.x + 10), (f32)(tr.y + 5), tr, th->text, 0, "%s", st->toast);
        app->window.event_driven = 0;
    }

    tm_purge_ghosts(now_ms);
    i32 animating = g_ghost_count > 0;
    for (u32 i = 0; i < g_tile_count; ++i) {
        if (g_anim_kind[i] != 0) {
            animating = 1;
            break;
        }
    }
    st->anim_active = animating;
    if (animating || st->splitter_drag) app->window.event_driven = 0;

    if (svc->publish_ui) {
        TreemapUiState ui;
        MemoryZeroStruct(&ui);
        ui.lens = st->lens;
        ui.preview_enabled = st->preview_enabled;
        ui.viewer_open = st->viewer_open;
        cstr_fmt(ui.zoom, sizeof(ui.zoom), "%s", st->zoom_path);
        cstr_fmt(ui.selected, sizeof(ui.selected), "%s", st->selected_valid ? st->selected_path : "");
        cstr_fmt(ui.viewer, sizeof(ui.viewer), "%s", st->viewer_open ? st->viewer_path : "");
        svc->publish_ui(&ui);
    }
    if (pv) pvapi->release(pv);
    if (snap) svc->files->release(snap);
    tm_persist_save(st, svc);
}

/* ---- Lifecycle ---- */
void setup(App *app, AppState *st) {
    app->window.title = "Treemap";
    app->window.size = (Vec2){ 1320.0f, 840.0f };
    app->window.event_driven = 1;
    const TreemapServices *svc = app->host ? app->host->treemap : NULL;
    if (!st->initialized) {
        st->lens = TREEMAP_LENS_FILE_TYPE;
        st->preview_enabled = 0;
        st->preview_split_pct = 38;
        st->anim_speed_pct = 100;
        st->focus_field = TM_FOCUS_NONE;
        st->initialized = 1;
        tm_persist_load(st, svc);
    }
    st->lens = Clamp(0, st->lens, TREEMAP_LENS_COUNT - 1);
    st->preview_split_pct = Clamp(18, st->preview_split_pct, 70);
    st->anim_speed_pct = Clamp(0, st->anim_speed_pct, 300);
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
    st->focus_field = st->root[0] ? TM_FOCUS_NONE : TM_FOCUS_ROOT;
}

void draw(App *app, AppState *st) {
    ui_set_root_padding(app, 0.0f);
    UIWidget *root = ui_column(app, "tm_root");
    if (!root) return;
    root->width = ui_fill();
    root->height = ui_fill();
    root->padding = 0.0f;
    root->gap = 0.0f;
    root->flags |= UI_INTERACTIVE;
    ui_begin(app, root);
    UIWidget *canvas = ui_box(app, "tm_canvas", 0);
    if (!canvas) {
        ui_end(app);
        return;
    }
    canvas->width = ui_fill();
    canvas->height = ui_fill();
    canvas->padding = 0.0f;
    canvas->gap = 0.0f;
    canvas->flags |= UI_INTERACTIVE;
    ui_end(app);
    TmDrawCtx ctx;
    ctx.st = st;
    ui_custom_draw(app, canvas, tm_render, &ctx, sizeof(ctx));
}
