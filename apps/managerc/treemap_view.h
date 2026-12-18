#ifndef MANAGERC_TREEMAP_VIEW_H
#define MANAGERC_TREEMAP_VIEW_H

#include "treemap.h"
#include "oklab.h"

enum {
    TM_HIDDEN_MAX = 32,
    TM_NAV_MAX = 32,
    TM_SLOTS_MAX = 4,
    TM_ANIM_CAP = 8192,
    TM_SIM_SLOTS = 32,
    TREEMAP_TILE_CAP = 4096,
    TREEMAP_COLOR_LUT_SIZE = 65,
    TREEMAP_COLOR_CACHE_CAP = 64,
};

typedef struct {
    int active;
    u64 sim_rev;
    u64 root_hash;
    int slot_count;
    int node_idx[TM_SIM_SLOTS];
    u8 git_status[TM_SIM_SLOTS];
    u32 extra_commits[TM_SIM_SLOTS];
    u32 extra_edits[TM_SIM_SLOTS];
    int cursor_pick;
    int script_active;
    int script_stage;
    int script_just_started;
    f32 script_timer;
    int script_targets[6];
    int script_target_count;
    u8 pending_edit_status;
    int pending_commit_mode; /* 1=commit, 2=discard */
} TreemapGitSim;

typedef struct {
    int   git_diff_style;
    int   git_diff_log_scale;
    f32   git_diff_intensity;
    f32   git_diff_center_hue;
    f32   git_diff_center_chroma;
    f32   chroma_boost;
    f32   anim_speed;
    int   hue_preview_active;
    char  hue_preview_ext[24];
    f32   hue_preview_deg;
} TreemapLiveVisuals;

static TreemapLiveVisuals g_tm_opt;
static u64 g_tm_opt_hash;
static u64 g_tm_opt_palette_hash;

static u64 tm_compute_opt_hash(const TreemapLiveVisuals *o) {
    return fnv1a_bytes(FNV1A_64_OFFSET, o, sizeof(*o));
}

static void tm_sync_live_visuals(const AppState *st, int preview_style,
                                 int hue_preview_active, const char *hue_preview_ext, f32 hue_preview_deg) {
    TreemapLiveVisuals next = {0};
    next.git_diff_style = Clamp(0, preview_style >= 0 ? preview_style : st->opt_git_diff_style, GIT_DIFF_STYLE_COUNT - 1);
    next.git_diff_log_scale = st->opt_git_diff_log_scale ? 1 : 0;
    next.git_diff_intensity = Clamp(0.50f, st->opt_git_diff_intensity > 0.0f ? st->opt_git_diff_intensity : 1.0f, 1.50f);
    next.git_diff_center_hue = st->opt_git_diff_center_hue;
    while (next.git_diff_center_hue < 0.0f) next.git_diff_center_hue += 360.0f;
    while (next.git_diff_center_hue >= 360.0f) next.git_diff_center_hue -= 360.0f;
    next.git_diff_center_chroma = Clamp(0.05f, st->opt_git_diff_center_chroma > 0.0f ? st->opt_git_diff_center_chroma : 0.115f, 0.18f);
    next.chroma_boost = Clamp(0.60f, st->opt_chroma_boost > 0.0f ? st->opt_chroma_boost : 1.0f, 1.50f);
    next.anim_speed = Clamp(0.25f, st->opt_anim_speed > 0.0f ? st->opt_anim_speed : 1.0f, 3.00f);
    next.hue_preview_active = hue_preview_active ? 1 : 0;
    if (hue_preview_active && hue_preview_ext && hue_preview_ext[0]) {
        StrBuf eb = sb_from_buf(next.hue_preview_ext, sizeof(next.hue_preview_ext));
        sb_cstr(&eb, hue_preview_ext);
        next.hue_preview_deg = hue_preview_deg;
    }
    g_tm_opt = next;
    g_tm_opt_hash = tm_compute_opt_hash(&g_tm_opt);
}

static TreemapGitSim g_tm_sim;

typedef struct {
    u64 path_hash;
    Oklab current;
    Oklab target;
    mu_Color target_srgb;
    f32 flash;
    f32 commit_seal;
    f32 speed;
    u32 last_bytes;
    u32 last_lines;
    u32 last_git_commits;
    u32 last_git_last_commit;
    u8 last_git_status;
    u8 active;
    u8 just_started;
    u8 initialized;
} TreemapAnimEntry;

typedef struct {
    u32 rgb_key;
    u8 valid;
    Oklab lab;
} TmSrgbLabSlot;

static TmSrgbLabSlot g_tm_srgb_lab_cache[64];

static Oklab tm_oklab_from_srgb_cached(mu_Color c) {
    u32 key = ((u32)c.r << 16) | ((u32)c.g << 8) | (u32)c.b;
    u32 slot = (key * 2654435761u) & 63u;
    if (g_tm_srgb_lab_cache[slot].valid && g_tm_srgb_lab_cache[slot].rgb_key == key) {
        return g_tm_srgb_lab_cache[slot].lab;
    }
    Oklab lab = oklab_from_srgb(c);
    g_tm_srgb_lab_cache[slot] = (TmSrgbLabSlot){ .rgb_key = key, .valid = 1, .lab = lab };
    return lab;
}

typedef struct {
    u64 key_hash;
    u64 revision;
    mu_Color color;
} FileTypeColorSlot;

typedef struct {
    u32 key;
    u8 valid;
    mu_Color color;
} DirectoryColorSlot;

typedef struct {
    int initialized;
    u8 heat_ready;
    u8 recency_ready;
    u8 coupling_ready;
    u8 lint_ready;
    mu_Color heat_ramp[TREEMAP_COLOR_LUT_SIZE];
    mu_Color recency_ramp[TREEMAP_COLOR_LUT_SIZE];
    mu_Color coupling_ramp[TREEMAP_COLOR_LUT_SIZE];
    mu_Color lint_ramp[TREEMAP_COLOR_LUT_SIZE];
    mu_Color lint_unchecked;
    mu_Color lint_clean;
    mu_Color lint_excluded;
    mu_Color lint_accepted;
    mu_Color git_diff_colors[5];
    mu_Color dir_neutral_body[6];
    mu_Color dir_neutral_hdr[6];
    mu_Color dir_neutral_border[6];
    mu_Color dir_git_body[6][5];
    mu_Color dir_git_hdr[6][5];
    mu_Color dir_git_border[6][5];
    u8 dir_git_ready[6][5];
    mu_Color dir_lint_excl_body[6];
    mu_Color dir_lint_excl_hdr[6];
    mu_Color dir_lint_excl_border[6];
    u8 dir_lint_excl_ready[6];
    FileTypeColorSlot filetype_color_cache[TREEMAP_COLOR_CACHE_CAP];
    DirectoryColorSlot directory_color_cache[TREEMAP_COLOR_CACHE_CAP];
} TreemapPalettes;

typedef struct {
    f64 agg_weights[PROJECT_TREE_MAX];
    i32 visit_order[PROJECT_TREE_MAX];
    i32 order_scratch[PROJECT_TREE_MAX];
    TreemapItem items[PROJECT_TREE_MAX];
    TreemapRect rects[PROJECT_TREE_MAX];
    TreemapWorkFrame work[PROJECT_TREE_MAX];
} TreemapBuildScratch;

typedef struct {
    int slot_index;
    int owner_pane;
    u64 revision;
    u64 sim_rev;
    const ProjectView *view;
    int zoom;
    int metric;
    int color_mode;
    int hide_wrappers;
    int hide_binaries;
    u64 hidden_sig;
    u64 opt_hash;
    u64 hue_rules_hash;
    f32 font_px;
    f32 ellipsis_w_reg;
    f32 ellipsis_w_bold;
    int selected_node;
    int hover_node;
    int anim_active;
    int anim_list_count;
    int anim_color_mode;
    int canvas_x, canvas_y, canvas_w, canvas_h;
    int tile_count;
    int file_count;
    f64 root_total;
    u8 hidden_mask[PROJECT_TREE_MAX];
    u64 node_path_hash[PROJECT_TREE_MAX];
    u64 path_hash_rev;
    int anim_tile_indices[TREEMAP_TILE_CAP];
    int dir_group_rank[PROJECT_TREE_MAX]; /* top-level dir index under zoom (-1 if root file) */
    int dir_sub_depth[PROJECT_TREE_MAX];  /* nesting depth beneath top-level dir */
    mu_Color node_fill[PROJECT_TREE_MAX];
    mu_Color node_hdr[PROJECT_TREE_MAX];
    mu_Color node_border[PROJECT_TREE_MAX];
    u8 node_color_ready[PROJECT_TREE_MAX];
    f32 node_name_w[PROJECT_TREE_MAX];
    TreemapNode nodes[PROJECT_TREE_MAX];
    TreemapTile tiles[TREEMAP_TILE_CAP];
    mu_Color tile_fill[TREEMAP_TILE_CAP];
    mu_Color tile_target_fill[TREEMAP_TILE_CAP];
    mu_Color tile_hdr[TREEMAP_TILE_CAP];
    mu_Color tile_target_hdr[TREEMAP_TILE_CAP];
    mu_Color tile_border[TREEMAP_TILE_CAP];
    char tile_label[TREEMAP_TILE_CAP][64];
    char tile_sub[TREEMAP_TILE_CAP][32];
} TreemapCache;

static TreemapPalettes g_tm_palettes;
static TreemapBuildScratch g_tm_scratch;
static TreemapCache g_tm_slots[TM_SLOTS_MAX];
static TreemapAnimEntry g_tm_anim[TM_SLOTS_MAX][TM_ANIM_CAP];
static u64 g_tm_anim_root_hash[TM_SLOTS_MAX];
static int g_tm_slots_ready;
static int g_tm_any_animating;
static u64 g_tm_sel_source_rev;
static u64 g_tm_sel_root_hash;

static f32 tm_deg_to_rad(f32 deg) {
    return deg * 0.017453292519943295f;
}

static Oklab oklab_mix_struct(Oklab first, Oklab second, f32 amount) {
    return (Oklab){
        .L = first.L + (second.L - first.L) * amount,
        .a = first.a + (second.a - first.a) * amount,
        .b = first.b + (second.b - first.b) * amount,
    };
}

static u64 tm_hash_cstr(u64 seed, const char *s) {
    u64 h = fnv1a_cstr(seed ? seed : FNV1A_64_OFFSET, s);
    return h ? h : 1ULL;
}

static TreemapCache *tm_slot_for_pane(int pane_index);
static TreemapAnimEntry *tm_anim_lookup(int slot_idx, u64 path_hash, int create);
static void treemap_init_palettes(void);

static int tm_sim_find_slot(int node_idx) {
    if (!g_tm_sim.active || node_idx <= 0) return -1;
    for (int i = 0; i < g_tm_sim.slot_count; ++i) {
        if (g_tm_sim.node_idx[i] == node_idx) return i;
    }
    return -1;
}

static int tm_sim_get_or_add_slot(const ProjectView *v, int node_idx) {
    if (!v || node_idx <= 0 || node_idx >= v->tree_count) return -1;
    u64 rh = tm_hash_cstr(FNV1A_64_OFFSET, v->root);
    if (g_tm_sim.root_hash != rh) {
        g_tm_sim.slot_count = 0;
        g_tm_sim.script_active = 0;
        g_tm_sim.root_hash = rh;
    }
    for (int i = 0; i < g_tm_sim.slot_count; ++i) {
        if (g_tm_sim.node_idx[i] == node_idx) return i;
    }
    int slot = g_tm_sim.slot_count;
    if (slot >= TM_SIM_SLOTS) {
        for (int i = 1; i < TM_SIM_SLOTS; ++i) {
            g_tm_sim.node_idx[i - 1] = g_tm_sim.node_idx[i];
            g_tm_sim.git_status[i - 1] = g_tm_sim.git_status[i];
            g_tm_sim.extra_commits[i - 1] = g_tm_sim.extra_commits[i];
            g_tm_sim.extra_edits[i - 1] = g_tm_sim.extra_edits[i];
        }
        slot = TM_SIM_SLOTS - 1;
    } else {
        g_tm_sim.slot_count++;
    }
    g_tm_sim.node_idx[slot] = node_idx;
    g_tm_sim.git_status[slot] = v->tree[node_idx].git_status;
    g_tm_sim.extra_commits[slot] = 0;
    g_tm_sim.extra_edits[slot] = 0;
    return slot;
}

static int tm_effective_git_available(const ProjectView *v) {
    return (v && v->git_available) || g_tm_sim.active;
}

static u8 tm_effective_file_status(const ProjectView *v, int node_idx) {
    if (!v || node_idx < 0 || node_idx >= v->tree_count) return PROJECT_GIT_NONE;
    if (g_tm_sim.active) {
        int slot = tm_sim_find_slot(node_idx);
        if (slot >= 0) return g_tm_sim.git_status[slot];
    }
    return v->tree[node_idx].git_status;
}

static u32 tm_effective_commits(const ProjectView *v, int node_idx) {
    if (!v || node_idx < 0 || node_idx >= v->tree_count) return 0;
    u32 base = v->tree[node_idx].git_commits;
    if (g_tm_sim.active) {
        int slot = tm_sim_find_slot(node_idx);
        if (slot >= 0) return base + g_tm_sim.extra_commits[slot];
    }
    return base;
}

static u32 tm_effective_edit_token(const ProjectView *v, int node_idx) {
    if (!v || node_idx < 0 || node_idx >= v->tree_count) return 0;
    u32 tok = v->tree[node_idx].bytes ^ (v->tree[node_idx].lines * 2654435761u);
    if (g_tm_sim.active) {
        int slot = tm_sim_find_slot(node_idx);
        if (slot >= 0) tok ^= (g_tm_sim.extra_edits[slot] * 1597334677u);
    }
    return tok;
}

static void tm_effective_dir_git(const ProjectView *v, int dir_idx,
                                 int *out_dirty_files, u8 *out_status, u32 *out_commit_bump) {
    int dirty = (v && dir_idx >= 0 && dir_idx < v->tree_count) ? (int)v->tree[dir_idx].git_dirty_files : 0;
    u8 status = (v && dir_idx >= 0 && dir_idx < v->tree_count) ? v->tree[dir_idx].git_status : PROJECT_GIT_NONE;
    u32 cbump = 0;
    if (g_tm_sim.active && v && dir_idx >= 0 && dir_idx < v->tree_count) {
        for (int s = 0; s < g_tm_sim.slot_count; ++s) {
            int ni = g_tm_sim.node_idx[s];
            if (ni <= 0 || ni >= v->tree_count) continue;
            int cur = v->tree[ni].parent;
            int guard = 0;
            int inside_dir = 0;
            while (cur >= 0 && cur < v->tree_count && guard++ < PROJECT_TREE_DEPTH_MAX + 2) {
                if (cur == dir_idx) {
                    inside_dir = 1;
                    break;
                }
                if (cur == 0) break;
                int next_p = v->tree[cur].parent;
                if (next_p < 0 || next_p >= cur) break;
                cur = next_p;
            }
            if (!inside_dir) continue;
            int real_dirty = (v->tree[ni].git_status != PROJECT_GIT_NONE);
            int sim_dirty = (g_tm_sim.git_status[s] != PROJECT_GIT_NONE);
            dirty += sim_dirty - real_dirty;
            if (sim_dirty && g_tm_sim.git_status[s] > status) status = g_tm_sim.git_status[s];
            cbump += g_tm_sim.extra_commits[s];
        }
        if (dirty < 0) dirty = 0;
        if (dirty == 0) status = PROJECT_GIT_NONE;
        else if (status == PROJECT_GIT_NONE) status = PROJECT_GIT_MODIFIED;
    }
    if (out_dirty_files) *out_dirty_files = dirty;
    if (out_status) *out_status = status;
    if (out_commit_bump) *out_commit_bump = cbump;
}

static void tm_sim_clear(void) {
    if (!g_tm_sim.active && !g_tm_sim.script_active && g_tm_sim.slot_count == 0) return;
    g_tm_sim.active = 0;
    g_tm_sim.slot_count = 0;
    g_tm_sim.script_active = 0;
    g_tm_sim.script_stage = 0;
    g_tm_sim.script_timer = 0.0f;
    g_tm_sim.sim_rev++;
}

static int tm_sim_pick_visible_file(const AppState *st, const ProjectView *v, int avoid_dirty) {
    if (!v || v->tree_count <= 1) return -1;
    if (st && st->treemap_hover > 0 && st->treemap_hover < v->tree_count &&
        !v->tree[st->treemap_hover].is_dir) {
        return st->treemap_hover;
    }
    int primary = st ? pane_primary_treemap(st) : 0;
    TreemapCache *tm = (primary >= 0 && primary < PANE_MAX) ? tm_slot_for_pane(primary) : &g_tm_slots[0];
    int candidates[64];
    int count = 0;
    for (int i = 0; i < tm->tile_count && count < 64; ++i) {
        const TreemapTile *t = &tm->tiles[i];
        if (t->is_dir || t->node_index <= 0 || t->node_index >= v->tree_count) continue;
        if (t->w < 36.0f || t->h < 22.0f) continue;
        if (avoid_dirty && tm_effective_file_status(v, t->node_index) != PROJECT_GIT_NONE) continue;
        candidates[count++] = t->node_index;
    }
    if (count == 0 && avoid_dirty) {
        for (int i = 0; i < tm->tile_count && count < 64; ++i) {
            const TreemapTile *t = &tm->tiles[i];
            if (t->is_dir || t->node_index <= 0 || t->node_index >= v->tree_count) continue;
            candidates[count++] = t->node_index;
        }
    }
    if (count <= 0) return -1;
    int pick = candidates[g_tm_sim.cursor_pick % count];
    g_tm_sim.cursor_pick = (g_tm_sim.cursor_pick + 1) % Max(1, count);
    return pick;
}

static void tm_sim_ensure_git_lens(AppState *st) {
    if (!st) return;
    if (st->color_mode != COLOR_GIT_DIFF) {
        st->color_mode = COLOR_GIT_DIFF;
        st->preview_color = COLOR_GIT_DIFF;
        int primary = pane_primary_treemap(st);
        if (primary >= 0 && primary < PANE_MAX) st->pane_color[primary] = COLOR_GIT_DIFF;
    }
}

static void tm_sim_fake_edit(AppState *st, const ProjectView *v, u8 status_kind) {
    if (st && st->color_mode != COLOR_GIT_DIFF) {
        tm_sim_ensure_git_lens(st);
        g_tm_sim.active = 1;
        g_tm_sim.root_hash = v ? tm_hash_cstr(FNV1A_64_OFFSET, v->root) : 0;
        g_tm_sim.pending_edit_status = status_kind;
        g_tm_any_animating = 1;
        return;
    }
    int target = tm_sim_pick_visible_file(st, v, 1);
    if (target <= 0) return;
    g_tm_sim.active = 1;
    int slot = tm_sim_get_or_add_slot(v, target);
    if (slot < 0) return;
    g_tm_sim.git_status[slot] = status_kind;
    g_tm_sim.extra_edits[slot]++;
    g_tm_sim.sim_rev++;
}

static void tm_sim_fake_commit_or_discard(AppState *st, const ProjectView *v, int is_commit) {
    if (st && st->color_mode != COLOR_GIT_DIFF) {
        tm_sim_ensure_git_lens(st);
        g_tm_sim.active = 1;
        g_tm_sim.root_hash = v ? tm_hash_cstr(FNV1A_64_OFFSET, v->root) : 0;
        g_tm_sim.pending_commit_mode = is_commit ? 1 : 2;
        g_tm_any_animating = 1;
        return;
    }
    treemap_init_palettes();
    int affected = 0;
    if (g_tm_sim.active) {
        for (int i = 0; i < g_tm_sim.slot_count; ++i) {
            if (g_tm_sim.git_status[i] != PROJECT_GIT_NONE) {
                g_tm_sim.git_status[i] = PROJECT_GIT_NONE;
                if (is_commit) g_tm_sim.extra_commits[i]++;
                affected++;
            }
        }
    }
    /* Also allow committing/discarding real dirty files visually (without touching git!)
     * or, if the repo is completely clean, trigger the seal directly on hovered/prominent tiles. */
    if (affected == 0 && v) {
        g_tm_sim.active = 1;
        for (int ni = 1; ni < v->tree_count && affected < 8; ++ni) {
            if (!v->tree[ni].is_dir && v->tree[ni].git_status != PROJECT_GIT_NONE) {
                int slot = tm_sim_get_or_add_slot(v, ni);
                if (slot >= 0) {
                    g_tm_sim.git_status[slot] = PROJECT_GIT_NONE;
                    if (is_commit) g_tm_sim.extra_commits[slot]++;
                    affected++;
                }
            }
        }
    }
    if (affected == 0 && v && is_commit) {
        /* Repo is clean: trigger a clean preview seal directly on hovered or top 3 tiles. */
        int primary = st ? pane_primary_treemap(st) : 0;
        TreemapCache *tm = (primary >= 0 && primary < PANE_MAX) ? tm_slot_for_pane(primary) : &g_tm_slots[0];
        int targets[3];
        int tcount = 0;
        if (st && st->treemap_hover > 0 && st->treemap_hover < v->tree_count &&
            !v->tree[st->treemap_hover].is_dir) {
            targets[tcount++] = st->treemap_hover;
        }
        for (int i = 0; i < tm->tile_count && tcount < 3; ++i) {
            const TreemapTile *t = &tm->tiles[i];
            if (t->is_dir || t->node_index <= 0 || t->node_index >= v->tree_count) continue;
            if (t->w < 44.0f || t->h < 24.0f) continue;
            int dup = 0;
            for (int k = 0; k < tcount; ++k) if (targets[k] == t->node_index) dup = 1;
            if (!dup) targets[tcount++] = t->node_index;
        }
        for (int k = 0; k < tcount; ++k) {
            u64 ph = tm->node_path_hash[targets[k]];
            TreemapAnimEntry *entry = tm_anim_lookup(tm->slot_index, ph, 1);
            if (entry) {
                Oklab clean_lab = tm_oklab_from_srgb_cached(g_tm_palettes.git_diff_colors[PROJECT_GIT_NONE]);
                entry->current = tm_oklab_from_srgb_cached(g_tm_palettes.git_diff_colors[PROJECT_GIT_MODIFIED]);
                entry->target = clean_lab;
                entry->target_srgb = g_tm_palettes.git_diff_colors[PROJECT_GIT_NONE];
                entry->flash = 0.0f;
                entry->commit_seal = 1.0f;
                entry->speed = 5.0f;
                entry->active = 1;
                entry->just_started = 1;
                entry->initialized = 1;
                affected++;
            }
        }
    }
    if (affected > 0) g_tm_sim.sim_rev++;
}

static void tm_sim_start_showcase(AppState *st, const ProjectView *v) {
    if (!v || v->tree_count <= 1) return;
    tm_sim_clear();
    tm_sim_ensure_git_lens(st);
    int primary = st ? pane_primary_treemap(st) : 0;
    TreemapCache *tm = (primary >= 0 && primary < PANE_MAX) ? tm_slot_for_pane(primary) : &g_tm_slots[0];

    /* Pick up to 5 well-sized, visually spread-out visible files in the current treemap. */
    int pool[96];
    int pool_count = 0;
    for (int i = 0; i < tm->tile_count && pool_count < 96; ++i) {
        const TreemapTile *t = &tm->tiles[i];
        if (t->is_dir || t->node_index <= 0 || t->node_index >= v->tree_count) continue;
        if (t->w < 38.0f || t->h < 22.0f) continue;
        pool[pool_count++] = t->node_index;
    }
    if (pool_count == 0) {
        for (int ni = 1; ni < v->tree_count && pool_count < 16; ++ni) {
            if (!v->tree[ni].is_dir) pool[pool_count++] = ni;
        }
    }
    if (pool_count == 0) return;

    int want = Min(5, pool_count);
    g_tm_sim.script_target_count = 0;
    for (int k = 0; k < want; ++k) {
        int idx = (k * pool_count) / want;
        g_tm_sim.script_targets[g_tm_sim.script_target_count++] = pool[idx];
    }
    g_tm_sim.active = 1;
    g_tm_sim.script_active = 1;
    g_tm_sim.script_stage = 0;
    g_tm_sim.script_just_started = 1;
    g_tm_sim.script_timer = 0.0f;
    g_tm_sim.root_hash = tm_hash_cstr(FNV1A_64_OFFSET, v->root);
    g_tm_sim.sim_rev++;
}

static void tm_sim_tick(AppState *st, const ProjectView *v, f32 raw_dt) {
    if (!g_tm_sim.active) return;
    u64 rh = v ? tm_hash_cstr(FNV1A_64_OFFSET, v->root) : 0;
    if (rh && g_tm_sim.root_hash != rh) {
        tm_sim_clear();
        return;
    }
    if (g_tm_sim.pending_edit_status) {
        u8 status = g_tm_sim.pending_edit_status;
        g_tm_sim.pending_edit_status = 0;
        tm_sim_fake_edit(st, v, status);
    }
    if (g_tm_sim.pending_commit_mode) {
        int mode = g_tm_sim.pending_commit_mode;
        g_tm_sim.pending_commit_mode = 0;
        tm_sim_fake_commit_or_discard(st, v, mode == 1);
    }
    if (!g_tm_sim.script_active) return;

    f32 step_dt = g_tm_sim.script_just_started ? 0.016f : Clamp(0.001f, raw_dt, 0.05f);
    g_tm_sim.script_just_started = 0;
    g_tm_sim.script_timer += step_dt;
    g_tm_any_animating = 1;

    int n = g_tm_sim.script_target_count;
    if (n <= 0) {
        tm_sim_clear();
        return;
    }

    /* Stage 0 (0.00s): File 0 becomes Modified (amber flare). */
    if (g_tm_sim.script_stage == 0 && g_tm_sim.script_timer >= 0.02f) {
        int s = tm_sim_get_or_add_slot(v, g_tm_sim.script_targets[0]);
        if (s >= 0) {
            g_tm_sim.git_status[s] = PROJECT_GIT_MODIFIED;
            g_tm_sim.extra_edits[s]++;
        }
        g_tm_sim.script_stage = 1;
        g_tm_sim.sim_rev++;
    }
    /* Stage 1 (0.60s): File 1 Added + File 2 Modified. */
    else if (g_tm_sim.script_stage == 1 && g_tm_sim.script_timer >= 0.60f) {
        if (n > 1) {
            int s = tm_sim_get_or_add_slot(v, g_tm_sim.script_targets[1]);
            if (s >= 0) {
                g_tm_sim.git_status[s] = PROJECT_GIT_ADDED;
                g_tm_sim.extra_edits[s]++;
            }
        }
        if (n > 2) {
            int s = tm_sim_get_or_add_slot(v, g_tm_sim.script_targets[2]);
            if (s >= 0) {
                g_tm_sim.git_status[s] = PROJECT_GIT_MODIFIED;
                g_tm_sim.extra_edits[s]++;
            }
        }
        g_tm_sim.script_stage = 2;
        g_tm_sim.sim_rev++;
    }
    /* Stage 2 (1.25s): File 0 re-edit pulse + File 3 Untracked. */
    else if (g_tm_sim.script_stage == 2 && g_tm_sim.script_timer >= 1.25f) {
        int s0 = tm_sim_get_or_add_slot(v, g_tm_sim.script_targets[0]);
        if (s0 >= 0) g_tm_sim.extra_edits[s0]++;
        if (n > 3) {
            int s3 = tm_sim_get_or_add_slot(v, g_tm_sim.script_targets[3]);
            if (s3 >= 0) {
                g_tm_sim.git_status[s3] = PROJECT_GIT_UNTRACKED;
                g_tm_sim.extra_edits[s3]++;
            }
        }
        g_tm_sim.script_stage = 3;
        g_tm_sim.sim_rev++;
    }
    /* Stage 3 (1.90s): File 4 Modified. */
    else if (g_tm_sim.script_stage == 3 && g_tm_sim.script_timer >= 1.90f) {
        if (n > 4) {
            int s4 = tm_sim_get_or_add_slot(v, g_tm_sim.script_targets[4]);
            if (s4 >= 0) {
                g_tm_sim.git_status[s4] = PROJECT_GIT_MODIFIED;
                g_tm_sim.extra_edits[s4]++;
            }
        }
        g_tm_sim.script_stage = 4;
        g_tm_sim.sim_rev++;
    }
    /* Stage 4 (7.40s — after ~5.5s uncommitted hover window): Discard File 3 -> quiet fade to gray. */
    else if (g_tm_sim.script_stage == 4 && g_tm_sim.script_timer >= 7.40f) {
        if (n > 3) {
            int s3 = tm_sim_find_slot(g_tm_sim.script_targets[3]);
            if (s3 >= 0) g_tm_sim.git_status[s3] = PROJECT_GIT_NONE;
        }
        g_tm_sim.script_stage = 5;
        g_tm_sim.sim_rev++;
    }
    /* Stage 5 (8.90s): Commit Files 0, 1, 2, 4 -> pearl-white -> soft sage -> archival gray seal! */
    else if (g_tm_sim.script_stage == 5 && g_tm_sim.script_timer >= 8.90f) {
        for (int k = 0; k < n; ++k) {
            if (k == 3 && n > 3) continue;
            int s = tm_sim_find_slot(g_tm_sim.script_targets[k]);
            if (s >= 0) {
                g_tm_sim.git_status[s] = PROJECT_GIT_NONE;
                g_tm_sim.extra_commits[s]++;
            }
        }
        g_tm_sim.script_stage = 6;
        g_tm_sim.sim_rev++;
    }
    /* Stage 6 (10.50s): Finish showcase and restore exact real Git state. */
    else if (g_tm_sim.script_stage == 6 && g_tm_sim.script_timer >= 10.50f) {
        tm_sim_clear();
        (void)st;
    }
}

static TreemapAnimEntry *tm_anim_lookup(int slot_idx, u64 path_hash, int create) {
    FASTC_ASSERT(slot_idx >= 0 && slot_idx < TM_SLOTS_MAX);
    if (!path_hash) return NULL;
    TreemapAnimEntry *table = g_tm_anim[slot_idx];
    u32 mask = TM_ANIM_CAP - 1u;
    u32 idx = (u32)(path_hash ^ (path_hash >> 32)) & mask;
    int first_empty = -1;
    for (int probe = 0; probe < 16; ++probe) {
        u32 pos = (idx + (u32)probe) & mask;
        if (table[pos].path_hash == path_hash) return &table[pos];
        if (table[pos].path_hash == 0 && first_empty < 0) {
            first_empty = (int)pos;
            if (!create) return NULL;
            break;
        }
    }
    if (!create) return NULL;
    u32 target_pos = (first_empty >= 0) ? (u32)first_empty : idx;
    table[target_pos] = (TreemapAnimEntry){ .path_hash = path_hash };
    return &table[target_pos];
}

static void tm_anim_reset_slot(int slot_idx, u64 root_hash) {
    FASTC_ASSERT(slot_idx >= 0 && slot_idx < TM_SLOTS_MAX);
    if (g_tm_anim_root_hash[slot_idx] != 0) {
        for (int i = 0; i < TM_ANIM_CAP; ++i) {
            g_tm_anim[slot_idx][i].path_hash = 0;
        }
    }
    g_tm_anim_root_hash[slot_idx] = root_hash;
}

static void tm_anim_sync_targets(TreemapCache *tm, const ProjectView *v, int color_mode) {
    if (!tm || !v) return;
    int slot = tm->slot_index;
    FASTC_ASSERT(slot >= 0 && slot < TM_SLOTS_MAX);
    u64 root_hash = tm_hash_cstr(FNV1A_64_OFFSET, v->root);
    int mode_switched = (tm->anim_color_mode != color_mode);
    tm->anim_color_mode = color_mode;
    if (g_tm_anim_root_hash[slot] != root_hash) {
        tm_anim_reset_slot(slot, root_hash);
        mode_switched = 1;
    }
    int n = Min(v->tree_count, PROJECT_TREE_MAX);
    int active_count = 0;

    for (int i = 0; i < tm->tile_count; ++i) {
        const TreemapTile *t = &tm->tiles[i];
        int ni = t->node_index;
        if (ni < 0 || ni >= n) continue;
        const ProjectTreeNode *pn = &v->tree[ni];
        u64 ph = tm->node_path_hash[ni];
        if (!ph) continue;
        TreemapAnimEntry *entry = tm_anim_lookup(slot, ph, 1);
        if (!entry) continue;
        mu_Color target_srgb = pn->is_dir ? tm->tile_target_hdr[i] : tm->tile_target_fill[i];
        int dir_dirty = 0;
        u8 dir_status = PROJECT_GIT_NONE;
        u32 dir_cbump = 0;
        if (pn->is_dir) tm_effective_dir_git(v, ni, &dir_dirty, &dir_status, &dir_cbump);
        u8 cur_status = pn->is_dir ? (dir_dirty > 0 ? 1 : 0) : tm_effective_file_status(v, ni);
        u32 cur_commits = pn->is_dir ? (pn->git_commits + dir_cbump) : tm_effective_commits(v, ni);
        u32 cur_edit_tok = pn->is_dir ? 0u : tm_effective_edit_token(v, ni);

        if (!entry->initialized || mode_switched) {
            Oklab tgt = tm_oklab_from_srgb_cached(target_srgb);
            entry->current = tgt;
            entry->target = tgt;
            entry->target_srgb = target_srgb;
            entry->flash = 0.0f;
            entry->commit_seal = 0.0f;
            entry->speed = 8.0f;
            entry->last_bytes = cur_edit_tok;
            entry->last_lines = pn->lines;
            entry->last_git_commits = cur_commits;
            entry->last_git_last_commit = pn->git_last_commit;
            entry->last_git_status = cur_status;
            entry->active = 0;
            entry->just_started = 0;
            entry->initialized = 1;
            if (pn->is_dir) tm->tile_hdr[i] = target_srgb;
            else tm->tile_fill[i] = target_srgb;
            continue;
        }

        int same_srgb = (target_srgb.r == entry->target_srgb.r &&
                         target_srgb.g == entry->target_srgb.g &&
                         target_srgb.b == entry->target_srgb.b);
        int was_clean = (entry->last_git_status == PROJECT_GIT_NONE);
        int now_dirty = (cur_status != PROJECT_GIT_NONE);
        int became_dirty = (was_clean && now_dirty);
        int became_clean = (!was_clean && !now_dirty);
        int was_committed = became_clean &&
                            (cur_commits > entry->last_git_commits ||
                             pn->git_last_commit > entry->last_git_last_commit);
        int content_changed = (!pn->is_dir && now_dirty && cur_edit_tok != entry->last_bytes);
        entry->last_git_status = cur_status;
        entry->last_bytes = cur_edit_tok;
        entry->last_lines = pn->lines;
        entry->last_git_commits = cur_commits;
        entry->last_git_last_commit = pn->git_last_commit;

        if (same_srgb && !became_dirty && !became_clean && !content_changed) {
            if (entry->active && active_count < TREEMAP_TILE_CAP) {
                tm->anim_tile_indices[active_count++] = i;
            } else {
                if (pn->is_dir) tm->tile_hdr[i] = target_srgb;
                else tm->tile_fill[i] = target_srgb;
            }
            continue;
        }

        Oklab tgt = tm_oklab_from_srgb_cached(target_srgb);
        entry->target_srgb = target_srgb;

        if (color_mode == COLOR_GIT_DIFF && (became_dirty || content_changed)) {
            entry->target = tgt;
            entry->flash = pn->is_dir ? 0.55f : (became_dirty ? 1.0f : 0.72f);
            entry->commit_seal = 0.0f;
            entry->speed = 2.8f;
            entry->active = 1;
            entry->just_started = 1;
        } else if (color_mode == COLOR_GIT_DIFF && was_committed) {
            /* Committed into Git history: brief cool pearl-sage confirmation seal, then settle to gray. */
            entry->target = tgt;
            entry->flash = 0.0f;
            entry->commit_seal = 1.0f;
            entry->speed = 5.0f;
            entry->active = 1;
            entry->just_started = 1;
        } else if (color_mode == COLOR_GIT_DIFF && became_clean) {
            /* Reverted/discarded without a new commit: quiet direct fade to neutral gray. */
            entry->target = tgt;
            entry->flash = 0.0f;
            entry->commit_seal = 0.0f;
            entry->speed = 3.8f;
            entry->active = 1;
            entry->just_started = 1;
        } else {
            entry->target = tgt;
            entry->commit_seal = 0.0f;
            if (!entry->active) entry->just_started = 1;
            entry->speed = 5.5f;
            entry->active = 1;
        }

        if (entry->active && active_count < TREEMAP_TILE_CAP) {
            tm->anim_tile_indices[active_count++] = i;
        }
    }
    tm->anim_list_count = active_count;
    tm->anim_active = (active_count > 0);
}

static void tm_anim_step(TreemapCache *tm, const ProjectView *v, f32 raw_dt) {
    if (!tm || !v || !tm->anim_active || tm->anim_list_count <= 0) return;
    int slot = tm->slot_index;
    FASTC_ASSERT(slot >= 0 && slot < TM_SLOTS_MAX);
    int n = Min(v->tree_count, PROJECT_TREE_MAX);
    f32 speed_mul = Clamp(0.25f, g_tm_opt.anim_speed > 0.0f ? g_tm_opt.anim_speed : 1.0f, 3.00f);
    f32 clamped_dt = Clamp(0.001f, raw_dt, 0.05f) * speed_mul;
    int next_count = 0;

    for (int k = 0; k < tm->anim_list_count; ++k) {
        int i = tm->anim_tile_indices[k];
        if (i < 0 || i >= tm->tile_count) continue;
        const TreemapTile *t = &tm->tiles[i];
        int ni = t->node_index;
        if (ni < 0 || ni >= n) continue;
        u64 ph = tm->node_path_hash[ni];
        if (!ph) continue;
        TreemapAnimEntry *entry = tm_anim_lookup(slot, ph, 0);
        if (!entry || !entry->active) continue;

        f32 step_dt = entry->just_started ? 0.016f : clamped_dt;
        entry->just_started = 0;

        f32 kdt = entry->speed * step_dt;
        f32 alpha = Clamp(0.0f, kdt / (1.0f + kdt * 0.5f), 1.0f);
        entry->current = oklab_mix_struct(entry->current, entry->target, alpha);

        if (entry->flash > 0.0f) {
            entry->flash = Max(0.0f, entry->flash - step_dt * 1.35f);
        }
        if (entry->commit_seal > 0.0f) {
            entry->commit_seal = Max(0.0f, entry->commit_seal - step_dt * 1.25f);
        }

        Oklab disp = entry->current;
        if (entry->commit_seal > 0.0f) {
            /* Two-phase commit seal: brief cool pearl-white flash -> soft sage-silver -> archival gray. */
            f32 p = entry->commit_seal;
            Oklab pearl = oklab_from_lch(0.84f, 0.022f, tm_deg_to_rad(172.0f));
            Oklab sage  = oklab_from_lch(0.56f, 0.082f, tm_deg_to_rad(156.0f));
            if (p > 0.65f) {
                f32 u = (1.0f - p) / 0.35f; /* 0 -> 1 over ~0.28s */
                f32 bell = 1.0f - (2.0f * u - 1.0f) * (2.0f * u - 1.0f);
                Oklab mid = oklab_mix_struct(entry->current, sage, u);
                disp = oklab_mix_struct(mid, pearl, bell * 0.72f);
            } else {
                f32 u = p / 0.65f; /* 1 -> 0 over ~0.52s */
                f32 ease = u * u;
                disp = oklab_mix_struct(entry->target, sage, ease);
            }
        } else if (entry->flash > 0.0f) {
            f32 flare = entry->flash * entry->flash;
            disp.L = Clamp(0.0f, disp.L + 0.17f * flare, 0.92f);
            disp.a *= (1.0f + 0.25f * flare);
            disp.b *= (1.0f + 0.25f * flare);
        }

        f32 dL = entry->target.L - entry->current.L;
        if (dL < 0.0f) dL = -dL;
        f32 da = entry->target.a - entry->current.a;
        if (da < 0.0f) da = -da;
        f32 db = entry->target.b - entry->current.b;
        if (db < 0.0f) db = -db;
        const ProjectTreeNode *pn = &v->tree[ni];
        if (dL + da + db <= 0.0025f && entry->flash <= 0.004f && entry->commit_seal <= 0.004f) {
            entry->current = entry->target;
            entry->flash = 0.0f;
            entry->commit_seal = 0.0f;
            entry->active = 0;
            if (pn->is_dir) tm->tile_hdr[i] = tm->tile_target_hdr[i];
            else tm->tile_fill[i] = tm->tile_target_fill[i];
        } else {
            mu_Color c = oklab_to_srgb(disp, 255);
            if (pn->is_dir) tm->tile_hdr[i] = c;
            else tm->tile_fill[i] = c;
            tm->anim_tile_indices[next_count++] = i;
        }
    }

    tm->anim_list_count = next_count;
    tm->anim_active = (next_count > 0);
    if (tm->anim_active) g_tm_any_animating = 1;
}

static TreemapCache *tm_slot_for_pane(int pane_index) {
    FASTC_ASSERT(pane_index >= 0 && pane_index < PANE_MAX);
    if (!g_tm_slots_ready) {
        g_tm_slots_ready = 1;
        for (int index = 0; index < TM_SLOTS_MAX; ++index) {
            g_tm_slots[index].slot_index = index;
            g_tm_slots[index].owner_pane = -1;
        }
    }
    for (int index = 0; index < TM_SLOTS_MAX; ++index) {
        if (g_tm_slots[index].owner_pane == pane_index) return &g_tm_slots[index];
    }
    for (int index = 0; index < TM_SLOTS_MAX; ++index) {
        if (g_tm_slots[index].owner_pane < 0) {
            g_tm_slots[index].slot_index = index;
            g_tm_slots[index].owner_pane = pane_index;
            g_tm_slots[index].revision = 0;
            return &g_tm_slots[index];
        }
    }
    int slot = pane_index >= 0 ? (pane_index % TM_SLOTS_MAX) : 0;
    g_tm_slots[slot].slot_index = slot;
    g_tm_slots[slot].owner_pane = pane_index;
    g_tm_slots[slot].revision = 0;
    return &g_tm_slots[slot];
}

static void tm_release_stale_slots(const AppState *state) {
    if (!g_tm_slots_ready) return;
    for (int index = 0; index < TM_SLOTS_MAX; ++index) {
        int owner = g_tm_slots[index].owner_pane;
        if (owner >= 0 && (owner >= PANE_MAX || state->pane_kind[owner] != PANE_LEAF ||
                           (state->pane_view[owner] != VIEW_TREEMAP &&
                            state->pane_preview_view[owner] != VIEW_TREEMAP))) {
            g_tm_slots[index].owner_pane = -1;
            g_tm_slots[index].revision = 0;
        }
    }
}

static void tm_widget_key(char out[64], int is_primary, int pane_index, const char *base) {
    StrBuf buffer = sb_from_buf(out, 64);
    if (!is_primary) {
        sb_char(&buffer, 'p');
        sb_u64(&buffer, (u64)(u32)pane_index);
        sb_char(&buffer, '_');
    }
    sb_cstr(&buffer, base);
}

static const char *tm_node_name(const ProjectView *v, int idx) {
    if (!v || idx < 0 || idx >= v->tree_count) return "";
    unsigned off = v->tree[idx].name_off;
    if (off >= PROJECT_TREE_NAMES_MAX) return "";
    return v->tree_names + off;
}

static unsigned tm_node_metric(const ProjectTreeNode *n, int metric) {
    if (!n) return 0;
    switch (metric) {
        case METRIC_CODE_LINES: return n->code_lines;
        case METRIC_STATEMENTS: return n->statements;
        case METRIC_BYTES:      return n->bytes;
        default:                return n->lines;
    }
}

/* Reconstruct project-relative path iteratively by walking parent pointers. */
static int tm_relpath(const ProjectView *v, int idx, char *out, int cap) {
    if (!out || cap <= 0) return 0;
    out[0] = '\0';
    if (!v || idx <= 0 || idx >= v->tree_count) return 0;

    int chain[PROJECT_TREE_DEPTH_MAX + 2];
    int depth = 0;
    int cur = idx;
    while (cur > 0 && cur < v->tree_count && depth < PROJECT_TREE_DEPTH_MAX + 2) {
        chain[depth++] = cur;
        int p = v->tree[cur].parent;
        if (p < 0 || p >= cur) break;
        cur = p;
    }

    StrBuf sb = sb_from_buf(out, (u64)cap);
    for (int i = depth - 1; i >= 0; --i) {
        if (i < depth - 1) sb_char(&sb, '/');
        sb_cstr(&sb, tm_node_name(v, chain[i]));
    }
    return (int)sb.len;
}

static int tm_find_by_relpath(const ProjectView *v, const char *rel) {
    if (!v || v->tree_count <= 0) return -1;
    if (!rel || !*rel) return 0;
    int cur = 0;
    const char *p = rel;
    while (*p && cur >= 0 && cur < v->tree_count) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *slash = p;
        while (*slash && *slash != '/') slash++;
        int seg_len = (int)(slash - p);
        int found = -1;
        for (int c = v->tree[cur].first_child; c >= 0 && c < v->tree_count; c = v->tree[c].next_sibling) {
            const ProjectTreeNode *cn = &v->tree[c];
            if ((int)cn->name_len == seg_len) {
                const char *cname = tm_node_name(v, c);
                int match = 1;
                for (int k = 0; k < seg_len; ++k) {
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

/* Extract lowercase filetype key: extension from last '.' (".c", ".gitignore")
 * or full lowercase basename when no '.' is present ("makefile"). */
static void tm_filetype_key(const char *name, char out[24]) {
    out[0] = '\0';
    if (!name || !*name) return;
    int len = (int)cstring8_length(name);
    int dot = -1;
    for (int i = len - 1; i >= 0; --i) {
        if (name[i] == '.') {
            dot = i;
            break;
        }
    }
    const char *src = (dot >= 0) ? (name + dot) : name;
    int j = 0;
    while (src[j] && j < 23) {
        char c = src[j];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        out[j++] = c;
    }
    out[j] = '\0';
}

/* Deterministic stable hue [0, 360) for any filetype not present in config. */
static f32 tm_stable_hue_deg(const char *key) {
    u64 h = hash64_u64(fnv1a_cstr(FNV1A_64_OFFSET, key));
    return (f32)(h % 36000ULL) * 0.01f;
}

static f32 tm_dir_hue_rad(int group_rank, int sub_depth) {
    f32 base_deg = 235.0f + (f32)group_rank * 137.508f + (f32)Min(sub_depth, 4) * 14.0f;
    return tm_deg_to_rad(base_deg);
}

static void treemap_init_ramp4(mu_Color out[TREEMAP_COLOR_LUT_SIZE],
                               const Oklab stops[4], f32 s1, f32 s2) {
    for (int index = 0; index < TREEMAP_COLOR_LUT_SIZE; ++index) {
        f32 position = (f32)index / (f32)(TREEMAP_COLOR_LUT_SIZE - 1);
        Oklab sample;
        if (position <= s1) {
            sample = oklab_mix_struct(stops[0], stops[1], position / s1);
        } else if (position <= s2) {
            sample = oklab_mix_struct(stops[1], stops[2], (position - s1) / (s2 - s1));
        } else {
            sample = oklab_mix_struct(stops[2], stops[3], (position - s2) / (1.0f - s2));
        }
        out[index] = oklab_to_srgb(sample, 255);
    }
}

static void treemap_ensure_heat_ramp(void) {
    if (g_tm_palettes.heat_ready) return;
    g_tm_palettes.heat_ready = 1;
    /* Activity heat ramp: recessed cool slate -> indigo-teal -> amber -> vermilion. */
    Oklab heat_stops[4] = {
        oklab_from_lch(0.31f, 0.016f, tm_deg_to_rad(250.0f)),
        oklab_from_lch(0.41f, 0.072f, tm_deg_to_rad(225.0f)),
        oklab_from_lch(0.55f, 0.135f, tm_deg_to_rad(74.0f)),
        oklab_from_lch(0.60f, 0.175f, tm_deg_to_rad(32.0f)),
    };
    treemap_init_ramp4(g_tm_palettes.heat_ramp, heat_stops, 0.33f, 0.68f);
}

static void treemap_ensure_recency_ramp(void) {
    if (g_tm_palettes.recency_ready) return;
    g_tm_palettes.recency_ready = 1;
    /* Recency ramp: ancient deep graphite -> slate-blue -> steel-teal -> fresh emerald. */
    Oklab recency_stops[4] = {
        oklab_from_lch(0.29f, 0.014f, tm_deg_to_rad(255.0f)),
        oklab_from_lch(0.38f, 0.048f, tm_deg_to_rad(238.0f)),
        oklab_from_lch(0.48f, 0.095f, tm_deg_to_rad(194.0f)),
        oklab_from_lch(0.58f, 0.135f, tm_deg_to_rad(158.0f)),
    };
    treemap_init_ramp4(g_tm_palettes.recency_ramp, recency_stops, 0.34f, 0.68f);
}

static void treemap_ensure_coupling_ramp(void) {
    if (g_tm_palettes.coupling_ready) return;
    g_tm_palettes.coupling_ready = 1;
    /* Coupling ramp: isolated slate -> cool blue -> violet -> hub coral. */
    Oklab coupling_stops[4] = {
        oklab_from_lch(0.30f, 0.015f, tm_deg_to_rad(252.0f)),
        oklab_from_lch(0.41f, 0.072f, tm_deg_to_rad(222.0f)),
        oklab_from_lch(0.51f, 0.135f, tm_deg_to_rad(315.0f)),
        oklab_from_lch(0.59f, 0.170f, tm_deg_to_rad(15.0f)),
    };
    treemap_init_ramp4(g_tm_palettes.coupling_ramp, coupling_stops, 0.33f, 0.68f);
}

static void treemap_ensure_lint_ramp(void) {
    if (g_tm_palettes.lint_ready) return;
    g_tm_palettes.lint_ready = 1;
    Oklab lint_stops[4] = {
        oklab_from_lch(0.50f, 0.115f, tm_deg_to_rad(84.0f)),
        oklab_from_lch(0.57f, 0.150f, tm_deg_to_rad(62.0f)),
        oklab_from_lch(0.56f, 0.180f, tm_deg_to_rad(38.0f)),
        oklab_from_lch(0.52f, 0.195f, tm_deg_to_rad(24.0f)),
    };
    treemap_init_ramp4(g_tm_palettes.lint_ramp, lint_stops, 0.33f, 0.68f);
}

static void treemap_init_palettes(void) {
    if (g_tm_palettes.initialized) return;
    g_tm_palettes.initialized = 1;

    g_tm_palettes.git_diff_colors[PROJECT_GIT_NONE]      = oklch_to_srgb(0.30f, 0.014f, tm_deg_to_rad(250.0f), 255);
    g_tm_palettes.git_diff_colors[PROJECT_GIT_MODIFIED]  = oklch_to_srgb(0.56f, 0.145f, tm_deg_to_rad(76.0f), 255);
    g_tm_palettes.git_diff_colors[PROJECT_GIT_ADDED]     = oklch_to_srgb(0.54f, 0.135f, tm_deg_to_rad(152.0f), 255);
    g_tm_palettes.git_diff_colors[PROJECT_GIT_UNTRACKED] = oklch_to_srgb(0.52f, 0.115f, tm_deg_to_rad(226.0f), 255);
    g_tm_palettes.git_diff_colors[PROJECT_GIT_CONFLICT]  = oklch_to_srgb(0.54f, 0.175f, tm_deg_to_rad(28.0f), 255);

    /* Linter heat map:
     * - unchecked non-C/H: clean mid-dark neutral charcoal (no black voids)
     * - checked & clean C/H: pleasant muted sage-teal
     * - third-party / skipped-dir excluded: normal neutral gray
     * - intentionally accepted / exempted (OS layer, base.h, OS test harness): lighter neutral gray
     * - violations > 0: warm amber -> orange -> crimson Oklab ramp */
    g_tm_palettes.lint_unchecked = oklch_to_srgb(0.35f, 0.005f, tm_deg_to_rad(245.0f), 255);
    g_tm_palettes.lint_clean     = oklch_to_srgb(0.44f, 0.048f, tm_deg_to_rad(178.0f), 255);
    g_tm_palettes.lint_excluded  = oklch_to_srgb(0.43f, 0.004f, tm_deg_to_rad(245.0f), 255);
    g_tm_palettes.lint_accepted  = oklch_to_srgb(0.51f, 0.006f, tm_deg_to_rad(245.0f), 255);
    for (int depth = 0; depth < 6; ++depth) {
        f32 d = (f32)depth;
        g_tm_palettes.dir_neutral_body[depth]   = oklch_to_srgb(0.22f + d * 0.026f, 0.016f, tm_deg_to_rad(255.0f), 255);
        g_tm_palettes.dir_neutral_hdr[depth]    = oklch_to_srgb(0.30f + d * 0.024f, 0.026f, tm_deg_to_rad(250.0f), 255);
        g_tm_palettes.dir_neutral_border[depth] = oklch_to_srgb(0.45f + d * 0.020f, 0.036f, tm_deg_to_rad(248.0f), 255);
    }
}

static u64 tm_compute_hue_rules_hash(const ProjectView *v) {
    if (!v) return 1ULL;
    int rcnt = Clamp(0, v->hue_rule_count, PROJECT_HUE_RULES_MAX);
    u64 h = fnv1a_bytes(FNV1A_64_OFFSET, &rcnt, sizeof(rcnt));
    if (rcnt > 0) {
        h = fnv1a_bytes(h, v->hue_rules, (usize)rcnt * sizeof(v->hue_rules[0]));
    }
    return h ? h : 1ULL;
}

static void tm_format_lint_summary(const ProjectTreeNode *n, char *out, int cap) {
    StrBuf sb = sb_from_buf(out, (u64)cap);
    if (!n || n->lint_checked == PROJECT_LINT_STATUS_UNCHECKED) {
        sb_cstr(&sb, "not linted (non-C/H)");
        return;
    }
    if (n->lint_checked == PROJECT_LINT_STATUS_EXCLUDED) {
        sb_cstr(&sb, "excluded by scripts/style_check.py (SKIP_DIRS)");
        return;
    }
    if (n->lint_total == 0) {
        if (n->lint_checked == PROJECT_LINT_STATUS_OS_LAYER) {
            sb_cstr(&sb, "clean (0 violations) \xc2\xb7 libc/POSIX accepted by scripts/style_check.py (OS_LAYER_FILES)");
        } else if (n->lint_checked == PROJECT_LINT_STATUS_OS_TEST) {
            sb_cstr(&sb, "clean (0 violations) \xc2\xb7 POSIX includes accepted by scripts/style_check.py (OS_TEST_HARNESS_FILES)");
        } else if (n->lint_checked == PROJECT_LINT_STATUS_BASE_EXEMPT) {
            sb_cstr(&sb, "clean (0 violations) \xc2\xb7 legacy_types/raw_long accepted by scripts/style_check.py");
        } else {
            sb_cstr(&sb, "clean (0 violations)");
        }
        return;
    }
    sb_u64(&sb, (u64)n->lint_total);
    sb_cstr(&sb, n->lint_total == 1 ? " violation  (" : " violations  (");
    static const char *const RULE_SHORT[PROJECT_LINT_RULE_COUNT] = {
        "types", "long", "comma", "multi", "libc", "posix"
    };
    int parts = 0;
    for (int r = 0; r < PROJECT_LINT_RULE_COUNT; ++r) {
        if (n->lint_counts[r] == 0) continue;
        if (parts > 0) sb_cstr(&sb, " \xc2\xb7 ");
        sb_u64(&sb, (u64)n->lint_counts[r]);
        sb_char(&sb, ' ');
        sb_cstr(&sb, RULE_SHORT[r]);
        parts++;
    }
    sb_char(&sb, ')');
    if (n->lint_checked == PROJECT_LINT_STATUS_OS_LAYER) {
        sb_cstr(&sb, " \xc2\xb7 libc/POSIX accepted by scripts/style_check.py (OS_LAYER_FILES)");
    } else if (n->lint_checked == PROJECT_LINT_STATUS_OS_TEST) {
        sb_cstr(&sb, " \xc2\xb7 POSIX includes accepted by scripts/style_check.py (OS_TEST_HARNESS_FILES)");
    } else if (n->lint_checked == PROJECT_LINT_STATUS_BASE_EXEMPT) {
        sb_cstr(&sb, " \xc2\xb7 legacy_types/raw_long accepted by scripts/style_check.py");
    }
}

static char g_tm_lint_req_path[1024];
static u64 g_tm_lint_req_tree_rev;

static const char *git_status_label(unsigned char status) {
    switch (status) {
        case PROJECT_GIT_MODIFIED:  return "Modified";
        case PROJECT_GIT_ADDED:     return "Added";
        case PROJECT_GIT_UNTRACKED: return "Untracked";
        case PROJECT_GIT_CONFLICT:  return "Conflict";
        default:                    return "Clean";
    }
}

static void format_relative_age(unsigned now_seconds, unsigned commit_seconds, char *output, int capacity) {
    StrBuf buffer = sb_from_buf(output, (u64)capacity);
    if (commit_seconds == 0) {
        sb_cstr(&buffer, "uncommitted");
        return;
    }
    unsigned age = now_seconds > commit_seconds ? (now_seconds - commit_seconds) : 0;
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

/* Perceptually uniform Oklab Git Diff tile color for modified files.
 * mag_t in [0, 1] is relative changed-line magnitude; net_balance in [-1, +1]
 * is (added - deleted) / (added + deleted). Shared by treemap tiles and the
 * live ramp preview strip in the Options drawer. */
static mu_Color tm_git_diff_modified_color(f32 mag_t, f32 net_balance, const TreemapLiveVisuals *opt) {
    f32 t = Clamp(0.0f, mag_t, 1.0f);
    f32 b = Clamp(-1.0f, net_balance, 1.0f);
    f32 intensity = (opt && opt->git_diff_intensity > 0.0f) ? opt->git_diff_intensity : 1.0f;
    f32 cboost = (opt && opt->chroma_boost > 0.0f) ? opt->chroma_boost : 1.0f;
    f32 center_hue = opt ? opt->git_diff_center_hue : 68.0f;
    f32 center_chroma = (opt && opt->git_diff_center_chroma > 0.0f) ? opt->git_diff_center_chroma : 0.115f;
    int style = opt ? opt->git_diff_style : GIT_DIFF_STYLE_INTENSITY;

    if (style == GIT_DIFF_STYLE_MAGNITUDE) {
        /* 3-stop sequential Oklab ramp: cool teal-cyan -> distinct warm center -> hot coral. */
        Oklab low = oklab_from_lch(0.44f, Clamp(0.055f, 0.090f * cboost, 0.16f), tm_deg_to_rad(202.0f));
        Oklab mid = oklab_from_lch(0.55f, Clamp(0.060f, center_chroma * intensity * cboost, 0.20f), tm_deg_to_rad(center_hue));
        Oklab hi  = oklab_from_lch(0.61f, Clamp(0.090f, 0.178f * intensity * cboost, 0.23f), tm_deg_to_rad(26.0f));
        Oklab mix = (t <= 0.5f) ? oklab_mix_struct(low, mid, t * 2.0f)
                                : oklab_mix_struct(mid, hi, (t - 0.5f) * 2.0f);
        return oklab_to_srgb(mix, 255);
    }

    if (style == GIT_DIFF_STYLE_DIVERGING) {
        /* 3-stop diverging Oklab ramp: deletions (coral) <-> distinct non-gray center <-> additions (jade),
           with lightness and chroma scaled by total lines changed. */
        f32 l_boost = 0.12f * t;
        f32 c_boost = 0.045f * t * intensity;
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

    /* Default (Intensity): single-hue relative scaling anchored on center_hue. */
    f32 L = Clamp(0.38f, (0.42f + 0.26f * t) * (0.85f + 0.15f * intensity), 0.74f);
    f32 C = Clamp(0.055f, (center_chroma * 0.65f + 0.095f * t) * intensity * cboost, 0.21f);
    return oklch_to_srgb(L, C, tm_deg_to_rad(center_hue), 255);
}

static void tm_effective_diff_counts(const ProjectView *v, int node_idx,
                                     unsigned *out_added, unsigned *out_deleted, unsigned *out_max_total) {
    unsigned add = 0, del = 0;
    unsigned max_tot = v ? v->git_max_diff_lines : 0u;
    if (v && node_idx >= 0 && node_idx < v->tree_count) {
        add = v->tree[node_idx].git_lines_added;
        del = v->tree[node_idx].git_lines_deleted;
    }
    if (g_tm_sim.active) {
        int slot = tm_sim_find_slot(node_idx);
        if (slot >= 0 && g_tm_sim.git_status[slot] != PROJECT_GIT_NONE) {
            /* Give simulated edits varied realistic line counts so relative scaling shines in demos. */
            unsigned edits = g_tm_sim.extra_edits[slot] ? g_tm_sim.extra_edits[slot] : 1u;
            add = 4u + ((u32)(slot * 19 + 7) % 48u) * edits;
            del = (g_tm_sim.git_status[slot] == PROJECT_GIT_ADDED) ? 0u : (((u32)(slot * 11 + 3) % 24u) * edits);
            if (max_tot < 80u) max_tot = 80u;
        }
    }
    if (add + del > max_tot) max_tot = add + del;
    if (out_added) *out_added = add;
    if (out_deleted) *out_deleted = del;
    if (out_max_total) *out_max_total = max_tot;
}

/* Rich, perceptually uniform Oklab/Oklch colors for file tiles. */
static mu_Color tm_file_base_color(const TreemapCache *tm, const ProjectView *v, const ProjectTreeNode *n,
                                   const char *name, int node_idx, int color_mode) {
    treemap_init_palettes();
    f32 cboost = g_tm_opt.chroma_boost > 0.0f ? g_tm_opt.chroma_boost : 1.0f;

    if (color_mode == COLOR_ACTIVITY_HEAT) {
        treemap_ensure_heat_ramp();
        if (!v || !v->git_available || v->git_max_commits == 0 || n->git_commits == 0) {
            return g_tm_palettes.heat_ramp[0];
        }
        f32 ratio = oklab__log2f(1.0f + (f32)n->git_commits) /
                    oklab__log2f(1.0f + (f32)v->git_max_commits);
        int bucket = Clamp(1, (int)(Clamp(0.0f, ratio, 1.0f) * (f32)(TREEMAP_COLOR_LUT_SIZE - 1) + 0.5f),
                           TREEMAP_COLOR_LUT_SIZE - 1);
        mu_Color c = g_tm_palettes.heat_ramp[bucket];
        return (cboost != 1.0f) ? oklab_adjust(c, 0.0f, cboost) : c;
    }

    if (color_mode == COLOR_RECENCY) {
        treemap_ensure_recency_ramp();
        if (!v || !v->git_available) return g_tm_palettes.recency_ramp[0];
        if (n->git_last_commit == 0) {
            if (n->git_status == PROJECT_GIT_UNTRACKED || n->git_status == PROJECT_GIT_ADDED)
                return g_tm_palettes.recency_ramp[TREEMAP_COLOR_LUT_SIZE - 1];
            return g_tm_palettes.recency_ramp[0];
        }
        unsigned age_seconds = v->git_now > n->git_last_commit ? (v->git_now - n->git_last_commit) : 0;
        f32 age_hours = (f32)age_seconds * (1.0f / 3600.0f);
        /* Log scale from 0 hours (1.0) to 1 year (0.0) so hours/days/weeks stay distinct. */
        f32 freshness = 1.0f - (oklab__log2f(1.0f + age_hours) / oklab__log2f(1.0f + 24.0f * 365.0f));
        int bucket = Clamp(0, (int)(Clamp(0.0f, freshness, 1.0f) * (f32)(TREEMAP_COLOR_LUT_SIZE - 1) + 0.5f),
                           TREEMAP_COLOR_LUT_SIZE - 1);
        mu_Color c = g_tm_palettes.recency_ramp[bucket];
        return (cboost != 1.0f) ? oklab_adjust(c, 0.0f, cboost) : c;
    }

    if (color_mode == COLOR_GIT_DIFF) {
        if (!tm_effective_git_available(v)) return g_tm_palettes.git_diff_colors[PROJECT_GIT_NONE];
        int status = Clamp(0, (int)tm_effective_file_status(v, node_idx), PROJECT_GIT_CONFLICT);
        if (status == PROJECT_GIT_MODIFIED) {
            unsigned add = 0, del = 0, max_tot = 0;
            tm_effective_diff_counts(v, node_idx, &add, &del, &max_tot);
            unsigned total = add + del;
            f32 mag_t = 0.14f;
            if (total > 0 && max_tot > 0) {
                if (g_tm_opt.git_diff_log_scale) {
                    f32 denom = oklab__log2f(1.0f + (f32)max_tot);
                    mag_t = denom > 0.001f ? (oklab__log2f(1.0f + (f32)total) / denom) : 1.0f;
                } else {
                    mag_t = (f32)total / (f32)max_tot;
                }
            }
            f32 balance = total > 0 ? ((f32)((i32)add - (i32)del) / (f32)total) : 0.0f;
            return tm_git_diff_modified_color(mag_t, balance, &g_tm_opt);
        }
        if (status == PROJECT_GIT_ADDED || status == PROJECT_GIT_UNTRACKED) {
            unsigned add = 0, del = 0, max_tot = 0;
            tm_effective_diff_counts(v, node_idx, &add, &del, &max_tot);
            unsigned total = add + del;
            f32 mag_t = (total > 0 && max_tot > 0)
                        ? (oklab__log2f(1.0f + (f32)total) / Max(0.001f, oklab__log2f(1.0f + (f32)max_tot)))
                        : 0.45f;
            f32 hue = (status == PROJECT_GIT_ADDED) ? 152.0f : 224.0f;
            f32 L = Clamp(0.42f, 0.45f + 0.14f * mag_t, 0.64f);
            f32 C = Clamp(0.065f, (0.095f + 0.060f * mag_t) * cboost, 0.19f);
            return oklch_to_srgb(L, C, tm_deg_to_rad(hue), 255);
        }
        mu_Color c = g_tm_palettes.git_diff_colors[status];
        return (status != PROJECT_GIT_NONE && cboost != 1.0f) ? oklab_adjust(c, 0.0f, cboost) : c;
    }

    if (color_mode == COLOR_COUPLING) {
        treemap_ensure_coupling_ramp();
        unsigned max_score = v ? (v->max_fan_in * 2u + v->max_fan_out) : 0u;
        unsigned score = (unsigned)n->fan_in * 2u + (unsigned)n->fan_out;
        if (max_score == 0u || score == 0u) return g_tm_palettes.coupling_ramp[0];
        f32 ratio = oklab__log2f(1.0f + (f32)score) / oklab__log2f(1.0f + (f32)max_score);
        int bucket = Clamp(1, (int)(Clamp(0.0f, ratio, 1.0f) * (f32)(TREEMAP_COLOR_LUT_SIZE - 1) + 0.5f),
                           TREEMAP_COLOR_LUT_SIZE - 1);
        mu_Color c = g_tm_palettes.coupling_ramp[bucket];
        return (cboost != 1.0f) ? oklab_adjust(c, 0.0f, cboost) : c;
    }

    if (color_mode == COLOR_LINT_HEAT) {
        treemap_ensure_lint_ramp();
        if (n->lint_checked == PROJECT_LINT_STATUS_UNCHECKED) return g_tm_palettes.lint_unchecked;
        if (n->lint_checked == PROJECT_LINT_STATUS_EXCLUDED) return g_tm_palettes.lint_excluded;
        if (n->lint_total == 0) {
            if (n->lint_checked == PROJECT_LINT_STATUS_OS_LAYER ||
                n->lint_checked == PROJECT_LINT_STATUS_OS_TEST ||
                n->lint_checked == PROJECT_LINT_STATUS_BASE_EXEMPT) {
                return g_tm_palettes.lint_accepted;
            }
            return g_tm_palettes.lint_clean;
        }
        unsigned max_v = (v && v->lint_max_file > 0) ? v->lint_max_file : 1u;
        unsigned scale_max = Max(max_v, 24u);
        f32 ratio = oklab__log2f(1.0f + (f32)n->lint_total) / oklab__log2f(1.0f + (f32)scale_max);
        int bucket = Clamp(0, (int)(Clamp(0.0f, ratio, 1.0f) * (f32)(TREEMAP_COLOR_LUT_SIZE - 1) + 0.5f),
                           TREEMAP_COLOR_LUT_SIZE - 1);
        mu_Color c = g_tm_palettes.lint_ramp[bucket];
        return (cboost != 1.0f) ? oklab_adjust(c, 0.0f, cboost) : c;
    }

    if (color_mode == COLOR_DIRECTORY) {
        int rank = (tm && node_idx >= 0 && node_idx < PROJECT_TREE_MAX) ? tm->dir_group_rank[node_idx] : -1;
        int sdep = (tm && node_idx >= 0 && node_idx < PROJECT_TREE_MAX) ? tm->dir_sub_depth[node_idx] : 0;
        if (rank < 0) {
            return oklch_to_srgb(0.45f, 0.032f, tm_deg_to_rad(252.0f), 255);
        }
        int clamped_depth = Min(sdep, 4);
        u32 cache_key = ((u32)(rank + 1) << 4) | ((u32)clamped_depth << 1) | (u32)(n->is_binary != 0);
        u32 cache_slot = (cache_key * 2654435761u) & (TREEMAP_COLOR_CACHE_CAP - 1);
        if (g_tm_opt_palette_hash == g_tm_opt_hash &&
            g_tm_palettes.directory_color_cache[cache_slot].valid &&
            g_tm_palettes.directory_color_cache[cache_slot].key == cache_key) {
            return g_tm_palettes.directory_color_cache[cache_slot].color;
        }
        f32 hue = tm_dir_hue_rad(rank, clamped_depth);
        f32 L = Clamp(0.38f, 0.48f - (f32)clamped_depth * 0.018f, 0.54f);
        f32 C = Clamp(0.03f, (n->is_binary ? 0.055f : 0.112f) * cboost, 0.21f);
        mu_Color color = oklch_to_srgb(L, C, hue, 255);
        g_tm_palettes.directory_color_cache[cache_slot] = (DirectoryColorSlot){
            .key = cache_key, .valid = 1, .color = color
        };
        return color;
    }

    /* File-type mode: live hue slider preview > config hue_rules > deterministic stable fallback hue. */
    char key[24];
    tm_filetype_key(name, key);
    const char *lookup_key = key[0] ? key : name;
    if (g_tm_opt.hue_preview_active && g_tm_opt.hue_preview_ext[0] &&
        cstr_match(lookup_key, g_tm_opt.hue_preview_ext)) {
        f32 L = n->is_binary ? 0.41f : 0.475f;
        f32 C = Clamp(0.04f, 0.112f * cboost, 0.21f);
        return oklch_to_srgb(L, C, tm_deg_to_rad(g_tm_opt.hue_preview_deg), 255);
    }

    u64 key_hash = fnv1a_cstr(FNV1A_64_OFFSET ^ (u64)(n->is_binary != 0), lookup_key);
    u64 rules_sig = (tm && tm->hue_rules_hash) ? tm->hue_rules_hash : tm_compute_hue_rules_hash(v);
    u32 cache_slot = (u32)(key_hash & (TREEMAP_COLOR_CACHE_CAP - 1));
    if (g_tm_opt_palette_hash == g_tm_opt_hash &&
        g_tm_palettes.filetype_color_cache[cache_slot].revision == rules_sig &&
        g_tm_palettes.filetype_color_cache[cache_slot].key_hash == key_hash &&
        rules_sig != 0) {
        return g_tm_palettes.filetype_color_cache[cache_slot].color;
    }

    mu_Color resolved;
    int matched = 0;
    if (v && key[0]) {
        int rcnt = Clamp(0, v->hue_rule_count, PROJECT_HUE_RULES_MAX);
        for (int i = 0; i < rcnt; ++i) {
            if (cstr_match(key, v->hue_rules[i].ext)) {
                f32 hue_deg = v->hue_rules[i].hue_deg;
                f32 chroma  = Clamp(0.04f, (v->hue_rules[i].chroma > 0.0f ? v->hue_rules[i].chroma : 0.105f) * cboost, 0.21f);
                f32 L       = n->is_binary ? 0.41f : 0.475f;
                resolved = oklch_to_srgb(L, chroma, tm_deg_to_rad(hue_deg), 255);
                matched = 1;
                break;
            }
        }
    }
    if (!matched) {
        f32 stable_deg = tm_stable_hue_deg(lookup_key);
        resolved = n->is_binary
                   ? oklch_to_srgb(0.37f, Clamp(0.02f, 0.032f * cboost, 0.10f), tm_deg_to_rad(stable_deg), 255)
                   : oklch_to_srgb(0.475f, Clamp(0.04f, 0.102f * cboost, 0.20f), tm_deg_to_rad(stable_deg), 255);
    }
    g_tm_palettes.filetype_color_cache[cache_slot] = (FileTypeColorSlot){
        .key_hash = key_hash, .revision = rules_sig, .color = resolved
    };
    return resolved;
}

static void tm_dir_wrapper_colors(const TreemapCache *tm, const ProjectView *v, int node_idx, int depth, int color_mode, int is_hov,
                                  mu_Color *out_body, mu_Color *out_hdr, mu_Color *out_border) {
    treemap_init_palettes();
    mu_Color body, hdr, border;
    if (color_mode == COLOR_DIRECTORY) {
        int rank = (tm && node_idx >= 0 && node_idx < PROJECT_TREE_MAX) ? tm->dir_group_rank[node_idx] : 0;
        int sdep = (tm && node_idx >= 0 && node_idx < PROJECT_TREE_MAX) ? tm->dir_sub_depth[node_idx] : 0;
        if (rank < 0) rank = 0;
        f32 hue = tm_dir_hue_rad(rank, sdep);
        f32 d = (f32)Min(depth, 5);
        body   = oklch_to_srgb(0.24f + d * 0.022f, 0.036f, hue, 255);
        hdr    = oklch_to_srgb(0.32f + d * 0.020f, 0.068f, hue, 255);
        border = oklch_to_srgb(0.48f + d * 0.015f, 0.088f, hue, 255);
    } else if (color_mode == COLOR_GIT_DIFF && tm_effective_git_available(v) &&
               node_idx >= 0 && node_idx < v->tree_count) {
        int dir_dirty = 0;
        u8 dir_status = PROJECT_GIT_NONE;
        tm_effective_dir_git(v, node_idx, &dir_dirty, &dir_status, NULL);
        if (dir_dirty > 0) {
            int dep = Clamp(0, depth, 5);
            int status = Clamp(0, (int)dir_status, PROJECT_GIT_CONFLICT);
            if (!g_tm_palettes.dir_git_ready[dep][status]) {
                f32 d = (f32)dep;
                mu_Color accent = g_tm_palettes.git_diff_colors[status];
                g_tm_palettes.dir_git_body[dep][status] =
                    oklab_lerp(oklch_to_srgb(0.22f + d * 0.022f, 0.014f, tm_deg_to_rad(252.0f), 255), accent, 0.14f);
                g_tm_palettes.dir_git_hdr[dep][status] =
                    oklab_lerp(oklch_to_srgb(0.30f + d * 0.020f, 0.022f, tm_deg_to_rad(250.0f), 255), accent, 0.34f);
                g_tm_palettes.dir_git_border[dep][status] =
                    oklab_lerp(oklch_to_srgb(0.45f + d * 0.018f, 0.030f, tm_deg_to_rad(248.0f), 255), accent, 0.55f);
                g_tm_palettes.dir_git_ready[dep][status] = 1;
            }
            body   = g_tm_palettes.dir_git_body[dep][status];
            hdr    = g_tm_palettes.dir_git_hdr[dep][status];
            border = g_tm_palettes.dir_git_border[dep][status];
        } else {
            int dep = Clamp(0, depth, 5);
            body   = g_tm_palettes.dir_neutral_body[dep];
            hdr    = g_tm_palettes.dir_neutral_hdr[dep];
            border = g_tm_palettes.dir_neutral_border[dep];
        }
    } else if (color_mode == COLOR_LINT_HEAT && v && node_idx >= 0 && node_idx < v->tree_count &&
               v->tree[node_idx].lint_total > 0) {
        treemap_ensure_lint_ramp();
        f32 d = (f32)Min(depth, 5);
        unsigned max_v = v->lint_max_file > 0 ? v->lint_max_file : 1u;
        unsigned scale_max = Max(max_v, 24u);
        f32 ratio = oklab__log2f(1.0f + (f32)v->tree[node_idx].lint_total) / oklab__log2f(1.0f + (f32)(scale_max * 2u));
        int bucket = Clamp(0, (int)(Clamp(0.0f, ratio, 1.0f) * (f32)(TREEMAP_COLOR_LUT_SIZE - 1) + 0.5f),
                           TREEMAP_COLOR_LUT_SIZE - 1);
        mu_Color accent = g_tm_palettes.lint_ramp[bucket];
        body   = oklab_lerp(oklch_to_srgb(0.24f + d * 0.022f, 0.010f, tm_deg_to_rad(245.0f), 255), accent, 0.14f);
        hdr    = oklab_lerp(oklch_to_srgb(0.32f + d * 0.020f, 0.014f, tm_deg_to_rad(245.0f), 255), accent, 0.34f);
        border = oklab_lerp(oklch_to_srgb(0.46f + d * 0.018f, 0.018f, tm_deg_to_rad(245.0f), 255), accent, 0.55f);
    } else if (color_mode == COLOR_LINT_HEAT && v && node_idx >= 0 && node_idx < v->tree_count &&
               v->tree[node_idx].lint_checked == PROJECT_LINT_STATUS_EXCLUDED) {
        int dep = Clamp(0, depth, 5);
        if (!g_tm_palettes.dir_lint_excl_ready[dep]) {
            f32 d = (f32)dep;
            g_tm_palettes.dir_lint_excl_body[dep]   = oklch_to_srgb(0.28f + d * 0.020f, 0.004f, tm_deg_to_rad(245.0f), 255);
            g_tm_palettes.dir_lint_excl_hdr[dep]    = oklch_to_srgb(0.36f + d * 0.018f, 0.005f, tm_deg_to_rad(245.0f), 255);
            g_tm_palettes.dir_lint_excl_border[dep] = oklch_to_srgb(0.50f + d * 0.015f, 0.006f, tm_deg_to_rad(245.0f), 255);
            g_tm_palettes.dir_lint_excl_ready[dep] = 1;
        }
        body   = g_tm_palettes.dir_lint_excl_body[dep];
        hdr    = g_tm_palettes.dir_lint_excl_hdr[dep];
        border = g_tm_palettes.dir_lint_excl_border[dep];
    } else {
        int dep = Clamp(0, depth, 5);
        body   = g_tm_palettes.dir_neutral_body[dep];
        hdr    = g_tm_palettes.dir_neutral_hdr[dep];
        border = g_tm_palettes.dir_neutral_border[dep];
    }
    if (is_hov) {
        hdr    = oklab_adjust(hdr, +0.08f, 1.25f);
        border = oklab_adjust(border, +0.16f, 1.30f);
    }
    *out_body = body;
    *out_hdr = hdr;
    *out_border = border;
}

static void tm_format_metric(unsigned val, int metric, char *out, int cap) {
    StrBuf sb = sb_from_buf(out, (u64)cap);
    if (metric == METRIC_BYTES) {
        if (val >= 1024u * 1024u) {
            unsigned mb10 = (unsigned)(((u64)val * 10u) / (1024u * 1024u));
            sb_u64(&sb, mb10 / 10u);
            sb_char(&sb, '.');
            sb_u64(&sb, mb10 % 10u);
            sb_cstr(&sb, " MB");
        } else if (val >= 1024u) {
            unsigned kb10 = (unsigned)(((u64)val * 10u) / 1024u);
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
        unsigned k10 = val / 100u;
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

/* Navigation history helpers (bounded stack of TM_NAV_MAX entries). */
static void tm_sync_files_dir(AppState *st, const ProjectAPI *api, int node_idx) {
    const ProjectView *v = api->view;
    if (node_idx <= 0 || node_idx >= v->tree_count) {
        send_path(api, "cd ", str8_lit("."));
    } else {
        char rel[1024];
        if (tm_relpath(v, node_idx, rel, sizeof(rel)) > 0)
            send_path(api, "cd ", str8_cstring(rel));
    }
    st->cursor = st->files_offset = 0;
    st->files_px = st->files_velocity = 0;
}

static void tm_nav_ensure_init(AppState *st) {
    if (st->nav_len <= 0 || st->nav_len > TM_NAV_MAX) {
        st->nav_hist[0] = st->treemap_zoom;
        st->nav_len = 1;
        st->nav_pos = 0;
    } else {
        st->nav_pos = Clamp(0, st->nav_pos, st->nav_len - 1);
    }
}

static void tm_navigate(App *app, AppState *st, const ProjectAPI *api, int target_zoom) {
    const ProjectView *v = api->view;
    if (target_zoom < 0 || target_zoom >= v->tree_count) target_zoom = 0;
    tm_nav_ensure_init(st);
    if (target_zoom == st->treemap_zoom) return;

    undo_push(app, &st->treemap_zoom, sizeof(st->treemap_zoom));
    undo_push(app, st->nav_hist, sizeof(st->nav_hist));
    undo_push(app, &st->nav_len, sizeof(st->nav_len));
    undo_push(app, &st->nav_pos, sizeof(st->nav_pos));

    st->nav_len = st->nav_pos + 1;
    if (st->nav_len >= TM_NAV_MAX) {
        for (int i = 1; i < TM_NAV_MAX; ++i) st->nav_hist[i - 1] = st->nav_hist[i];
        st->nav_len = TM_NAV_MAX - 1;
    }
    st->nav_hist[st->nav_len++] = target_zoom;
    st->nav_pos = st->nav_len - 1;
    st->treemap_zoom = target_zoom;
    int primary = pane_primary_treemap(st);
    if (primary >= 0 && primary < PANE_MAX) {
        undo_push(app, &st->pane_zoom[primary], sizeof(st->pane_zoom[primary]));
        st->pane_zoom[primary] = target_zoom;
    }
    undo_commit(app);

    tm_sync_files_dir(st, api, target_zoom);
}

static void tm_nav_step(App *app, AppState *st, const ProjectAPI *api, int dir) {
    const ProjectView *v = api->view;
    tm_nav_ensure_init(st);
    int next_pos = st->nav_pos + dir;
    if (next_pos < 0 || next_pos >= st->nav_len) return;
    int target = st->nav_hist[next_pos];
    if (target < 0 || target >= v->tree_count || !v->tree[target].is_dir) target = 0;

    undo_push(app, &st->treemap_zoom, sizeof(st->treemap_zoom));
    undo_push(app, &st->nav_pos, sizeof(st->nav_pos));
    st->nav_pos = next_pos;
    st->treemap_zoom = target;
    int primary = pane_primary_treemap(st);
    if (primary >= 0 && primary < PANE_MAX) {
        undo_push(app, &st->pane_zoom[primary], sizeof(st->pane_zoom[primary]));
        st->pane_zoom[primary] = target;
    }
    undo_commit(app);

    tm_sync_files_dir(st, api, target);
}

static int tm_is_hidden(const AppState *st, int node_idx) {
    int cnt = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
    for (int i = 0; i < cnt; ++i) {
        if (st->hidden_nodes[i] == node_idx) return 1;
    }
    return 0;
}

static void tm_hide_node(App *app, AppState *st, int node_idx) {
    if (node_idx <= 0 || node_idx == st->treemap_zoom) return;
    if (tm_is_hidden(st, node_idx)) return;
    int cnt = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
    if (cnt >= TM_HIDDEN_MAX) return;
    undo_push(app, &st->hidden_count, sizeof(st->hidden_count));
    undo_push(app, st->hidden_nodes, sizeof(st->hidden_nodes));
    st->hidden_nodes[cnt] = node_idx;
    st->hidden_count = cnt + 1;
    undo_commit(app);
}

static void tm_unhide_at(App *app, AppState *st, int slot) {
    int cnt = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
    if (slot < 0 || slot >= cnt) return;
    undo_push(app, &st->hidden_count, sizeof(st->hidden_count));
    undo_push(app, st->hidden_nodes, sizeof(st->hidden_nodes));
    for (int i = slot + 1; i < cnt; ++i) st->hidden_nodes[i - 1] = st->hidden_nodes[i];
    st->hidden_count = cnt - 1;
    undo_commit(app);
}

static void tm_unhide_all(App *app, AppState *st) {
    if (st->hidden_count <= 0) return;
    undo_push(app, &st->hidden_count, sizeof(st->hidden_count));
    undo_push(app, st->hidden_nodes, sizeof(st->hidden_nodes));
    st->hidden_count = 0;
    undo_commit(app);
}

static u64 tm_hidden_signature(const AppState *st) {
    int cnt = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
    u64 h = FNV1A_64_OFFSET ^ (u64)(u32)cnt;
    for (int i = 0; i < cnt; ++i) {
        h = (h ^ (u64)(u32)st->hidden_nodes[i]) * FNV1A_64_PRIME;
    }
    return h;
}

static u64 treemap_preferences_signature(const AppState *state, const ProjectView *view) {
    u64 hash = FNV1A_64_OFFSET;
    hash = (hash ^ (u64)(u32)state->metric) * FNV1A_64_PRIME;
    hash = (hash ^ (u64)(u32)state->color_mode) * FNV1A_64_PRIME;
    hash = (hash ^ (u64)(u32)(state->hide_wrappers != 0)) * FNV1A_64_PRIME;
    hash = (hash ^ (u64)(u32)(state->hide_binaries != 0)) * FNV1A_64_PRIME;
    int hidden_count = Clamp(0, state->hidden_count, TM_HIDDEN_MAX);
    hash = (hash ^ (u64)(u32)hidden_count) * FNV1A_64_PRIME;
    for (int index = 0; index < hidden_count; ++index) {
        char relative_path[PROJECT_HIDDEN_PATH_MAX];
        int length = tm_relpath(view, state->hidden_nodes[index], relative_path, sizeof(relative_path));
        hash = fnv1a_bytes(hash, relative_path, (usize)length);
        hash = (hash ^ 0xffULL) * FNV1A_64_PRIME;
    }
    return hash;
}

static void treemap_preferences_hydrate(AppState *state, const ProjectView *view) {
    if (!view || view->prefs_revision == 0 || view->prefs_revision == state->applied_prefs_revision) return;
    if (view->prefs.loaded) {
        state->metric = Clamp(0, view->prefs.metric, METRIC_COUNT - 1);
        state->preview_metric = state->metric;
        state->color_mode = Clamp(0, view->prefs.color_mode, COLOR_MODE_COUNT - 1);
        state->preview_color = state->color_mode;
        state->hide_wrappers = view->prefs.hide_wrappers != 0;
        state->hide_binaries = view->prefs.hide_binaries != 0;
        state->hidden_count = 0;
        int saved_count = Clamp(0, view->prefs.hidden_count, PROJECT_HIDDEN_MAX);
        for (int index = 0; index < saved_count && state->hidden_count < TM_HIDDEN_MAX; ++index) {
            int node_index = tm_find_by_relpath(view, view->prefs.hidden_paths[index]);
            if (node_index > 0 && !tm_is_hidden(state, node_index)) {
                state->hidden_nodes[state->hidden_count++] = node_index;
            }
        }
    } else {
        state->hidden_count = 0;
    }
    state->applied_prefs_revision = view->prefs_revision;
    state->synced_prefs_hash = treemap_preferences_signature(state, view);
}

static void treemap_preferences_flush(AppState *state, const ProjectAPI *api) {
    if (!api || !api->view || !api->request || state->pending || state->modal) return;
    const ProjectView *view = api->view;
    if (view->prefs_revision == 0 || view->prefs_revision != state->applied_prefs_revision) return;
    u64 current_hash = treemap_preferences_signature(state, view);
    if (current_hash == state->synced_prefs_hash) return;

    char command[8192];
    StrBuf buffer = sb_from_buf(command, sizeof(command));
    sb_cstr(&buffer, "prefs ");
    sb_u64(&buffer, (u64)(u32)Clamp(0, state->metric, METRIC_COUNT - 1));
    sb_char(&buffer, ' ');
    sb_u64(&buffer, (u64)(u32)Clamp(0, state->color_mode, COLOR_MODE_COUNT - 1));
    sb_char(&buffer, ' ');
    sb_u64(&buffer, (u64)(u32)(state->hide_wrappers != 0));
    sb_char(&buffer, ' ');
    sb_u64(&buffer, (u64)(u32)(state->hide_binaries != 0));

    int hidden_count = Clamp(0, state->hidden_count, TM_HIDDEN_MAX);
    for (int index = 0; index < hidden_count; ++index) {
        char relative_path[PROJECT_HIDDEN_PATH_MAX];
        int length = tm_relpath(view, state->hidden_nodes[index], relative_path, sizeof(relative_path));
        if (length > 0 && buffer.len + (u64)length + 2 < sizeof(command)) {
            sb_char(&buffer, '\t');
            sb_cstr(&buffer, relative_path);
        }
    }
    api->request(command);
    state->synced_prefs_hash = current_hash;
}

/* Assign top-level directory group rank & sub-depth iteratively under zoom root. */
static void tm_assign_dir_groups(TreemapCache *tm, const ProjectView *v, int zoom) {
    int n = v->tree_count;
    if (n > PROJECT_TREE_MAX) n = PROJECT_TREE_MAX;
    for (int i = 0; i < n; ++i) {
        tm->dir_group_rank[i] = -1;
        tm->dir_sub_depth[i] = 0;
    }
    if (zoom < 0 || zoom >= n) return;

    int rank = 0;
    int head = 0, tail = 0;
    for (int c = v->tree[zoom].first_child; c >= 0 && c < n; c = v->tree[c].next_sibling) {
        if (tm->hidden_mask[c]) continue;
        if (v->tree[c].is_dir) {
            tm->dir_group_rank[c] = rank++;
            tm->dir_sub_depth[c] = 0;
            if (tail < n) g_tm_scratch.visit_order[tail++] = c;
        }
    }
    while (head < tail) {
        int u = g_tm_scratch.visit_order[head++];
        int urank = tm->dir_group_rank[u];
        int udep = tm->dir_sub_depth[u];
        for (int c = v->tree[u].first_child; c >= 0 && c < n; c = v->tree[c].next_sibling) {
            if (tm->hidden_mask[c]) continue;
            tm->dir_group_rank[c] = urank;
            tm->dir_sub_depth[c] = v->tree[c].is_dir ? udep + 1 : udep;
            if (v->tree[c].is_dir && tail < n) g_tm_scratch.visit_order[tail++] = c;
        }
    }
}

static void tm_fit_ellipsis_fast(App *app, const char *src, u32 flags, f32 known_full_w,
                                 f32 ew, f32 max_w, char *out, int cap);

static void tm_rebuild_layout(App *app, TreemapCache *tm, const ProjectView *v, const AppState *st,
                              int zoom, int metric, int color_mode,
                              int hide_wrappers, int hide_binaries,
                              int cx, int cy, int cw, int ch) {
    if (!v || v->tree_count <= 0 || cw <= 4 || ch <= 4) {
        tm->tile_count = 0;
        tm->file_count = 0;
        tm->root_total = 0.0;
        return;
    }
    if (zoom < 0 || zoom >= v->tree_count) zoom = 0;
    u64 hsig = tm_hidden_signature(st);
    f32 fpx = app->text.size;

    int geometry_dirty = (tm->view != v || tm->revision != v->tree_revision || tm->zoom != zoom ||
                          tm->metric != metric || tm->hide_binaries != hide_binaries ||
                          tm->hidden_sig != hsig);
    int layout_dirty = geometry_dirty || (tm->hide_wrappers != hide_wrappers ||
                       tm->canvas_x != cx || tm->canvas_y != cy ||
                       tm->canvas_w != cw || tm->canvas_h != ch);
    int color_dirty = layout_dirty || (tm->color_mode != color_mode || tm->font_px != fpx ||
                                       tm->sim_rev != g_tm_sim.sim_rev || tm->opt_hash != g_tm_opt_hash);
    if (!color_dirty) return;

    prof_begin("tm_rebuild_layout");
    treemap_init_palettes();
    int n = v->tree_count;
    if (n > PROJECT_TREE_MAX) n = PROJECT_TREE_MAX;

    if (tm->font_px != fpx || tm->view != v) {
        tm->font_px = fpx;
        const char *ell = "\xe2\x80\xa6";
        tm->ellipsis_w_reg  = ui_measure_text(app, (i32)(usize)FONT_REGULAR_TAG, ell, 3);
        tm->ellipsis_w_bold = ui_measure_text(app, (i32)(usize)FONT_BOLD_TAG, ell, 3);
        for (int i = 0; i < n; ++i) tm->node_name_w[i] = -1.0f;
    }

    /* Level 1 (content-addressed geometry): weights and directory groups.
       Skipped during split-divider drags and Color-mode live previews. */
    if (geometry_dirty) {
        prof_begin("tm_data_colors");
        tm->view = v;
        tm->revision = v->tree_revision;
        tm->zoom = zoom;
        tm->metric = metric;
        tm->hide_binaries = hide_binaries;
        tm->hidden_sig = hsig;
        tm->hue_rules_hash = tm_compute_hue_rules_hash(v);

        for (int i = 0; i < n; ++i) tm->hidden_mask[i] = 0;
        int hcnt = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
        for (int i = 0; i < hcnt; ++i) {
            int hi = st->hidden_nodes[i];
            if (hi > 0 && hi < n && hi != zoom) tm->hidden_mask[hi] = 1;
        }

        tm_assign_dir_groups(tm, v, zoom);

        int need_hashes = (tm->path_hash_rev != v->tree_revision);
        if (need_hashes) tm->path_hash_rev = v->tree_revision;
        for (int i = 0; i < n; ++i) {
            const ProjectTreeNode *pn = &v->tree[i];
            if (need_hashes) {
                u64 prev_h = tm->node_path_hash[i];
                u64 parent_h = (i > 0 && pn->parent >= 0 && pn->parent < i)
                             ? tm->node_path_hash[pn->parent]
                             : FNV1A_64_OFFSET;
                u64 h = (parent_h ^ (u64)'/') * FNV1A_64_PRIME;
                const char *np = v->tree_names + pn->name_off;
                int nlen = (int)pn->name_len;
                for (int k = 0; k < nlen; ++k) {
                    h = (h ^ (u64)(u8)np[k]) * FNV1A_64_PRIME;
                }
                u64 new_h = h ? h : 1ULL;
                tm->node_path_hash[i] = new_h;
                if (new_h != prev_h) tm->node_name_w[i] = -1.0f;
            }
            f64 w = 0.0;
            if (!pn->is_dir) {
                int allow_bin = (!hide_binaries && metric == METRIC_BYTES);
                if (!pn->is_binary || allow_bin)
                    w = (f64)tm_node_metric(pn, metric);
            }
            tm->nodes[i] = (TreemapNode){
                .id = (u64)(u32)i,
                .parent = pn->parent,
                .first_child = pn->first_child,
                .next_sibling = pn->next_sibling,
                .is_dir = pn->is_dir != 0,
                .self_weight = w,
            };
        }

        int files = 0;
        int head = 0, tail = 0;
        g_tm_scratch.visit_order[tail++] = zoom;
        while (head < tail) {
            int u = g_tm_scratch.visit_order[head++];
            const ProjectTreeNode *pn = &v->tree[u];
            tm->node_color_ready[u] = 0;
            if (!pn->is_dir && tm->nodes[u].self_weight > 0.0) {
                files++;
            }
            for (int c = pn->first_child; c >= 0 && c < n; c = v->tree[c].next_sibling) {
                if (tm->hidden_mask[c]) continue;
                if (tail < n) g_tm_scratch.visit_order[tail++] = c;
            }
        }
        tm->file_count = files;
        prof_end();
    }

    if (layout_dirty) {
        tm->hide_wrappers = hide_wrappers;
        tm->canvas_x = cx;
        tm->canvas_y = cy;
        tm->canvas_w = cw;
        tm->canvas_h = ch;

        TreemapTreeScratch sc = {
            .agg_weights = g_tm_scratch.agg_weights,
            .visit_order = g_tm_scratch.visit_order,
            .order_scratch = g_tm_scratch.order_scratch,
            .items = g_tm_scratch.items,
            .rects = g_tm_scratch.rects,
            .work = g_tm_scratch.work,
            .work_cap = PROJECT_TREE_MAX,
        };
        TreemapConfig cfg = {
            .header_h = 21.0f,
            .inset = 3.0f,
            .min_size = 8.0f,
            .max_depth = 8,
            .flat_files = hide_wrappers != 0,
            .hidden = tm->hidden_mask,
        };
        prof_begin("tm_squarify");
        tm->tile_count = fastc_treemap_layout_tree(tm->nodes, n, zoom,
                                                   (f32)cx, (f32)cy, (f32)cw, (f32)ch,
                                                   cfg, tm->tiles, TREEMAP_TILE_CAP, &sc);
        prof_end();
        tm->root_total = (zoom >= 0 && zoom < n) ? g_tm_scratch.agg_weights[zoom] : 0.0;
    }

    int opt_changed = (tm->opt_hash != g_tm_opt_hash);
    if (opt_changed) {
        MemoryZero(g_tm_palettes.filetype_color_cache, sizeof(g_tm_palettes.filetype_color_cache));
        MemoryZero(g_tm_palettes.directory_color_cache, sizeof(g_tm_palettes.directory_color_cache));
        g_tm_opt_palette_hash = g_tm_opt_hash;
    }
    int color_or_sim_changed = (tm->color_mode != color_mode || tm->sim_rev != g_tm_sim.sim_rev || opt_changed);
    int recolor_only = !layout_dirty && color_or_sim_changed;
    tm->color_mode = color_mode;
    tm->sim_rev = g_tm_sim.sim_rev;
    tm->opt_hash = g_tm_opt_hash;
    if (opt_changed) tm->anim_color_mode = -1; /* snap colors live while dragging option sliders */

    /* Level 2 (viewport + color pass): cached colors and ellipsis labels for emitted tiles. */
    prof_begin("tm_colors_labels");
    for (int i = 0; i < tm->tile_count; ++i) {
        const TreemapTile *t = &tm->tiles[i];
        int ni = t->node_index;
        if (ni < 0 || ni >= n) {
            tm->tile_label[i][0] = '\0';
            tm->tile_sub[i][0] = '\0';
            continue;
        }
        if (recolor_only) tm->node_color_ready[ni] = 0;
        const ProjectTreeNode *pn = &v->tree[ni];
        const char *name = tm_node_name(v, ni);
        f32 w = t->w > 2.0f ? t->w - 1.0f : t->w;
        f32 h = t->h > 2.0f ? t->h - 1.0f : t->h;
        if (pn->is_dir) {
            if (!tm->node_color_ready[ni]) {
                int dep = (ni == zoom) ? 0 : tm->dir_sub_depth[ni] + 1;
                tm_dir_wrapper_colors(tm, v, ni, dep, color_mode, 0,
                                      &tm->node_fill[ni], &tm->node_hdr[ni], &tm->node_border[ni]);
                tm->node_color_ready[ni] = 1;
            }
            tm->tile_fill[i]        = tm->node_fill[ni];
            tm->tile_target_fill[i] = tm->node_fill[ni];
            tm->tile_hdr[i]         = tm->node_hdr[ni];
            tm->tile_target_hdr[i]  = tm->node_hdr[ni];
            tm->tile_border[i]      = tm->node_border[ni];
            tm->tile_label[i][0] = '\0';
            tm->tile_sub[i][0] = '\0';
            if (t->header_h >= 14.0f && w >= 24.0f) {
                char full_hdr[128];
                StrBuf hb = sb_from_buf(full_hdr, sizeof(full_hdr));
                sb_cstr(&hb, name);
                if (w >= 120.0f) {
                    int dir_dirty = 0;
                    if (color_mode == COLOR_GIT_DIFF && tm_effective_git_available(v)) {
                        tm_effective_dir_git(v, ni, &dir_dirty, NULL, NULL);
                    }
                    if (color_mode == COLOR_GIT_DIFF && dir_dirty > 0) {
                        sb_cstr(&hb, "  \xc2\xb7  ");
                        sb_u64(&hb, (u64)dir_dirty);
                        sb_cstr(&hb, " dirty");
                    } else if (color_mode == COLOR_LINT_HEAT && pn->lint_total > 0) {
                        sb_cstr(&hb, "  \xc2\xb7  ");
                        sb_u64(&hb, (u64)pn->lint_total);
                        sb_cstr(&hb, " lint");
                    } else {
                        char mtxt[32];
                        tm_format_metric((unsigned)t->weight, metric, mtxt, sizeof(mtxt));
                        sb_cstr(&hb, "  \xc2\xb7  ");
                        sb_cstr(&hb, mtxt);
                    }
                }
                ui_fit_ellipsis(app, (i32)(usize)FONT_BOLD_TAG, full_hdr,
                                w - 10.0f, -1.0f, tm->ellipsis_w_bold, 4,
                                tm->tile_label[i], (i32)sizeof(tm->tile_label[i]));
            }
        } else {
            if (!tm->node_color_ready[ni]) {
                tm->node_fill[ni] = tm_file_base_color(tm, v, pn, name, ni, color_mode);
                tm->node_color_ready[ni] = 1;
            }
            tm->tile_fill[i]        = tm->node_fill[ni];
            tm->tile_target_fill[i] = tm->node_fill[ni];
            if (!recolor_only) {
                tm->tile_label[i][0] = '\0';
                if (w >= 24.0f && h >= 22.0f) {
                    int nlen = (int)pn->name_len;
                    if (tm->node_name_w[ni] < 0.0f) {
                        tm->node_name_w[ni] = (app->host && app->host->measure_text)
                                            ? app->host->measure_text((i32)(usize)FONT_REGULAR_TAG, fpx, name, nlen)
                                            : (f32)nlen * fpx * 0.55f;
                    }
                    f32 max_lw = w - 10.0f;
                    if (tm->node_name_w[ni] <= max_lw + 0.5f && nlen < (int)sizeof(tm->tile_label[i])) {
                        MemoryCopy(tm->tile_label[i], name, (usize)nlen);
                        tm->tile_label[i][nlen] = '\0';
                    } else {
                        ui_fit_ellipsis(app, (i32)(usize)FONT_REGULAR_TAG, name,
                                        max_lw, tm->node_name_w[ni], tm->ellipsis_w_reg, 4,
                                        tm->tile_label[i], (i32)sizeof(tm->tile_label[i]));
                    }
                }
            }
            tm->tile_sub[i][0] = '\0';
            if (w >= 58.0f && h >= 40.0f) {
                StrBuf sb = sb_from_buf(tm->tile_sub[i], sizeof(tm->tile_sub[i]));
                if (color_mode == COLOR_ACTIVITY_HEAT && v->git_available) {
                    sb_u64(&sb, (u64)pn->git_commits);
                    sb_cstr(&sb, pn->git_commits == 1 ? " commit" : " commits");
                } else if (color_mode == COLOR_RECENCY && v->git_available) {
                    format_relative_age(v->git_now, pn->git_last_commit,
                                        tm->tile_sub[i], (int)sizeof(tm->tile_sub[i]));
                } else if (color_mode == COLOR_GIT_DIFF && tm_effective_git_available(v) &&
                           tm_effective_file_status(v, ni) != PROJECT_GIT_NONE) {
                    unsigned dadd = 0, ddel = 0, dmax = 0;
                    tm_effective_diff_counts(v, ni, &dadd, &ddel, &dmax);
                    if (dadd > 0 || ddel > 0) {
                        sb_char(&sb, '+');
                        sb_u64(&sb, (u64)dadd);
                        sb_cstr(&sb, " / -");
                        sb_u64(&sb, (u64)ddel);
                    } else {
                        sb_cstr(&sb, git_status_label(tm_effective_file_status(v, ni)));
                    }
                } else if (color_mode == COLOR_COUPLING) {
                    if (pn->fan_in == 0 && pn->fan_out == 0) {
                        sb_cstr(&sb, "isolated");
                    } else {
                        sb_u64(&sb, (u64)pn->fan_in);
                        sb_cstr(&sb, " in \xc2\xb7 ");
                        sb_u64(&sb, (u64)pn->fan_out);
                        sb_cstr(&sb, " out");
                    }
                } else if (color_mode == COLOR_LINT_HEAT) {
                    if (pn->lint_total > 0) {
                        sb_u64(&sb, (u64)pn->lint_total);
                        sb_cstr(&sb, " lint");
                    }
                } else {
                    char mtxt[32];
                    tm_format_metric((unsigned)t->weight, metric, mtxt, sizeof(mtxt));
                    int pct = (tm->root_total > 0.0) ? (int)((t->weight * 100.0 / tm->root_total) + 0.5) : 0;
                    sb_cstr(&sb, mtxt);
                    if (w >= 110.0f && pct > 0) {
                        sb_cstr(&sb, " (");
                        sb_u64(&sb, (u64)(u32)pct);
                        sb_cstr(&sb, "%)");
                    }
                }
            }
        }
    }
    if (geometry_dirty || color_or_sim_changed || tm->anim_active) {
        prof_begin("tm_anim_sync");
        tm_anim_sync_targets(tm, v, color_mode);
        prof_end();
    }
    prof_end();
    prof_end();
}

static int tm_hit_test(const TreemapCache *tm, f32 mx, f32 my, int *out_header_hit) {
    if (out_header_hit) *out_header_hit = 0;
    for (int i = tm->tile_count - 1; i >= 0; --i) {
        const TreemapTile *t = &tm->tiles[i];
        if (mx >= t->x && mx < t->x + t->w && my >= t->y && my < t->y + t->h) {
            if (t->is_dir && t->header_h > 0.0f && my < t->y + t->header_h && out_header_hit)
                *out_header_hit = 1;
            return i;
        }
    }
    return -1;
}

static void tm_fit_ellipsis_fast(App *app, const char *src, u32 flags, f32 known_full_w,
                                 f32 ew, f32 max_w, char *out, int cap) {
    i32 ftag = (flags & UI_MONO) ? (i32)(usize)FONT_MONO_TAG
             : (flags & UI_BOLD) ? (i32)(usize)FONT_BOLD_TAG
             : (i32)(usize)FONT_REGULAR_TAG;
    if (max_w <= 12.0f) {
        if (out && cap > 0) out[0] = '\0';
        return;
    }
    ui_fit_ellipsis(app, ftag, src, max_w, known_full_w, ew, 4, out, cap);
}

/* Two-pass renderer: Pass 1 submits ALL solid rectangles in one unbroken GL batch;
 * Pass 2 submits ALL clipped text labels (zero interleaved shader/scissor flushes). */
static void tm_custom_draw(App *app, mu_Rect bounds, void *data) {
    prof_begin("tm_custom_draw");
    TreemapCache *tm = (TreemapCache *)data;
    if (!tm || !tm->view) {
        prof_end();
        return;
    }
    const ProjectView *v = tm->view;

    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, SUNKEN_BG);

    if (tm->tile_count == 0) {
        const char *mname = METRIC_LABELS[Clamp(0, tm->metric, METRIC_COUNT - 1)];
        if (v->tree_scanning) {
            app_text(app, (f32)(bounds.x + 14), (f32)(bounds.y + 16), bounds,
                     MUTED_FG, 0, "Scanning file metrics in parallel\xe2\x80\xa6");
        } else {
            app_text(app, (f32)(bounds.x + 14), (f32)(bounds.y + 16), bounds,
                     MUTED_FG, 0, "No visible files with %s > 0 in this folder", mname);
        }
        prof_end();
        return;
    }

    /* Pass 1: all wrapper frames, headers, file fills, and Oklab hover/selection hairlines. */
    for (int i = 0; i < tm->tile_count; ++i) {
        const TreemapTile *t = &tm->tiles[i];
        if (t->node_index < 0 || t->node_index >= v->tree_count) continue;
        const ProjectTreeNode *pn = &v->tree[t->node_index];
        const char *name = tm_node_name(v, t->node_index);

        f32 x = t->x;
        f32 y = t->y;
        f32 w = t->w > 2.0f ? t->w - 1.0f : t->w;
        f32 h = t->h > 2.0f ? t->h - 1.0f : t->h;
        if (w < 1.0f || h < 1.0f) continue;

        int is_sel = (!pn->is_dir && t->node_index == tm->selected_node);
        int is_hov = (t->node_index == tm->hover_node);

        if (pn->is_dir) {
            mu_Color body   = tm->tile_fill[i];
            mu_Color hdr    = tm->tile_hdr[i];
            mu_Color border = tm->tile_border[i];
            if (is_hov) {
                hdr    = oklab_adjust(hdr, +0.08f, 1.25f);
                border = oklab_adjust(border, +0.16f, 1.30f);
            }
            /* Outer 1px distinct wrapper frame, interior fill, and dedicated header strip. */
            app_rect(app, x, y, w, h, border);
            if (w > 2.0f && h > 2.0f) {
                app_rect(app, x + 1.0f, y + 1.0f, w - 2.0f, h - 2.0f, body);
            }
            if (t->header_h >= 12.0f && w > 2.0f && h > t->header_h + 1.0f) {
                app_rect(app, x + 1.0f, y + 1.0f, w - 2.0f, t->header_h - 1.0f, hdr);
                app_rect(app, x + 1.0f, y + t->header_h, w - 2.0f, 1.0f, border);
            }
        } else {
            mu_Color fill = tm->tile_fill[i];
            if (is_sel) {
                fill = oklab_lerp(fill, (mu_Color){72, 152, 246, 255}, 0.50f);
            }
            if (is_hov) {
                fill = oklab_adjust(fill, +0.09f, 1.18f);
            }
            app_rect(app, x, y, w, h, fill);

            if (is_sel || is_hov) {
                mu_Color edge = is_sel ? oklab_lerp(fill, (mu_Color){220, 238, 255, 255}, 0.65f)
                                       : oklab_adjust(fill, +0.24f, 1.10f);
                app_rect(app, x, y, w, 1.0f, edge);
                app_rect(app, x, y + h - 1.0f, w, 1.0f, edge);
                app_rect(app, x, y, 1.0f, h, edge);
                app_rect(app, x + w - 1.0f, y, 1.0f, h, edge);
            }
        }
    }

    /* Pass 2: all direct clipped labels (folders + files). */
    for (int i = 0; i < tm->tile_count; ++i) {
        const TreemapTile *t = &tm->tiles[i];
        if (t->node_index < 0 || t->node_index >= v->tree_count) continue;
        const ProjectTreeNode *pn = &v->tree[t->node_index];
        const char *name = tm_node_name(v, t->node_index);

        f32 x = t->x;
        f32 y = t->y;
        f32 w = t->w > 2.0f ? t->w - 1.0f : t->w;
        f32 h = t->h > 2.0f ? t->h - 1.0f : t->h;
        if (w < 24.0f || h < 18.0f) continue;

        int is_sel = (!pn->is_dir && t->node_index == tm->selected_node);
        int is_hov = (t->node_index == tm->hover_node);

        if (pn->is_dir) {
            if (t->header_h >= 14.0f && tm->tile_label[i][0]) {
                mu_Rect hclip = mu_rect((int)x + 4, (int)y + 1, Max(0, (int)w - 8), Max(0, (int)t->header_h - 1));
                mu_Color hcol = is_hov ? (mu_Color){248, 250, 255, 255} : (mu_Color){222, 229, 240, 255};
                app_text(app, x + 5.0f, y + 3.0f, hclip, hcol, UI_BOLD, "%s", tm->tile_label[i]);
            }
        } else {
            if (h >= 22.0f && tm->tile_label[i][0]) {
                mu_Rect tclip = mu_rect((int)x + 4, (int)y + 1, Max(0, (int)w - 8), Max(0, (int)h - 2));
                f32 ty = h >= 26.0f ? y + 4.0f : y + 2.0f;
                mu_Color fg = (is_sel || is_hov) ? (mu_Color){250, 252, 255, 255} : (mu_Color){236, 241, 248, 255};
                app_text(app, x + 5.0f, ty, tclip, fg, 0, "%s", tm->tile_label[i]);
                if (h >= 40.0f && tm->tile_sub[i][0]) {
                    mu_Color sub = (is_sel || is_hov) ? (mu_Color){220, 234, 250, 255} : (mu_Color){192, 204, 220, 255};
                    app_text(app, x + 5.0f, ty + 17.0f, tclip, sub, 0, "%s", tm->tile_sub[i]);
                }
            }
        }
    }
    prof_end();
}

static void tm_pane_zoom(App *app, AppState *st, const ProjectAPI *api,
                         int pane_index, int is_primary, int target_zoom) {
    const ProjectView *v = api->view;
    if (target_zoom < 0 || target_zoom >= v->tree_count) target_zoom = 0;
    if (is_primary) {
        tm_navigate(app, st, api, target_zoom);
        return;
    }
    FASTC_ASSERT(pane_index >= 0 && pane_index < PANE_MAX);
    if (st->pane_zoom[pane_index] == target_zoom) return;
    undo_push(app, &st->pane_zoom[pane_index], sizeof(st->pane_zoom[pane_index]));
    st->pane_zoom[pane_index] = target_zoom;
    undo_commit(app);
}

static f32 tm_measure_ui_text(App *app, const char *text, int bold) {
    return ui_measure_text(app, bold ? 1 : 0, text, -1);
}

static int tm_diff_tip_track(App *app, const AppState *st, const ProjectAPI *api,
                             int node_index, const ProjectTreeNode *node, const char *relpath,
                             int suppressed, int *out_too_large,
                             int *out_added, int *out_removed, int *out_total_lines);

static PaneHeaderAction treemap_pane(App *app, AppState *st, const ProjectAPI *api,
                                     int pane_index, int is_primary,
                                     int x, int y, int width, int height,
                                     int live_metric, int live_color,
                                     int can_interact, int locked) {
    const ProjectView *v = api->view;
    TreemapCache *tm = tm_slot_for_pane(pane_index);
    int cur_zoom = is_primary ? st->treemap_zoom : st->pane_zoom[pane_index];
    if (cur_zoom < 0 || cur_zoom >= v->tree_count) cur_zoom = 0;
    if (is_primary) {
        st->treemap_zoom = cur_zoom;
        st->pane_zoom[pane_index] = cur_zoom;
        tm_nav_ensure_init(st);
        /* Handle mouse Back/Forward buttons (X11 8/9) and Alt+Left/Right. */
        if (!locked) {
            if (app->input.nav_back) tm_nav_step(app, st, api, -1);
            if (app->input.nav_forward) tm_nav_step(app, st, api, +1);
            cur_zoom = st->treemap_zoom;
        }
    } else {
        st->pane_zoom[pane_index] = cur_zoom;
    }

    int pane_live_metric = live_metric;
    int pane_live_color = live_color;

    int chain[PROJECT_TREE_DEPTH_MAX + 2];
    int depth = 0;
    int cur = cur_zoom;
    while (cur > 0 && cur < v->tree_count && depth < PROJECT_TREE_DEPTH_MAX + 2) {
        chain[depth++] = cur;
        int p = v->tree[cur].parent;
        if (p < 0 || p >= cur) break;
        cur = p;
    }

    const char *root_base = v->root;
    String8 rs = str8_cstring(v->root);
    int rpos = basename_at(rs);
    if (rpos > 0 && v->root[rpos]) root_base = v->root + rpos;
    const char *root_label = *root_base ? root_base : "/";

    int full_crumbs_w = (int)tm_measure_ui_text(app, root_label, depth == 0) + 12;
    for (int i = depth - 1; i >= 0; --i) {
        const char *cname = tm_node_name(v, chain[i]);
        full_crumbs_w += 4 + (int)tm_measure_ui_text(app, cname, i == 0) + 24;
    }

    /* Plan which middle controls fit cleanly in the header budget; overflow the rest to '...'. */
    int nav_w = is_primary ? 56 : 0; /* Back (24) + gap (4) + Fwd (24) + gap (4) */
    int toggles_w = is_primary ? (72 + 4 + 88 + 4) : 0;
    int sec_color_w = !is_primary ? (110 + 4) : 0;
    int sec_metric_w = !is_primary ? (96 + 4) : 0;
    int inline_splits = pane_show_inline_splits(width);
    int budget_no_ov = pane_middle_budget(st, width, 0);
    int all_req_w = nav_w + full_crumbs_w + toggles_w + sec_color_w + sec_metric_w;
    int has_view_overflow = 0;
    int show_nav = 0;
    int show_toggles = 0;
    int show_sec_color = 0;
    int show_sec_metric = 0;
    int show_full_crumbs = 0;
    int show_compact_crumb = 0;
    int avail_middle = 0;
    int used_middle = 0;

    if (inline_splits && all_req_w <= budget_no_ov) {
        avail_middle = budget_no_ov;
        show_nav = is_primary;
        show_toggles = is_primary;
        show_sec_color = !is_primary;
        show_sec_metric = !is_primary;
        show_full_crumbs = 1;
        used_middle = all_req_w;
    } else {
        has_view_overflow = 1;
        avail_middle = pane_middle_budget(st, width, 1);
        if (is_primary) {
            if (used_middle + nav_w <= avail_middle) {
                show_nav = 1;
                used_middle += nav_w;
            }
            if (used_middle + toggles_w <= avail_middle) {
                show_toggles = 1;
                used_middle += toggles_w;
            }
        } else {
            if (used_middle + sec_color_w <= avail_middle) {
                show_sec_color = 1;
                used_middle += sec_color_w;
            }
            if (used_middle + sec_metric_w <= avail_middle) {
                show_sec_metric = 1;
                used_middle += sec_metric_w;
            }
        }
        int crumb_room = avail_middle - used_middle;
        if (crumb_room >= full_crumbs_w) {
            show_full_crumbs = 1;
            used_middle += full_crumbs_w;
        } else if (crumb_room >= 56) {
            show_compact_crumb = 1;
            used_middle = avail_middle;
        }
    }

    /* 1. Unified 32px pane header: View switcher + Nav/Breadcrumbs + Controls + Overflow/Split/Close. */
    pane_header_begin(app, st, pane_index, width, locked);

    char wkey[64];
    int can_back = is_primary && st->nav_pos > 0;
    int can_fwd  = is_primary && st->nav_pos + 1 < st->nav_len;
    if (show_nav) {
        UIWidget *back_btn = ui_button(app, "tm_back", "");
        back_btn->width = ui_px(24);
        back_btn->height = ui_px(24);
        back_btn->padding = 0;
        back_btn->flags |= UI_RAISED;
        back_btn->icon = UI_ICON_CHEVRON_LEFT;
        back_btn->background = EDGE_BG;
        back_btn->color = can_back ? LIGHT_FG : DIM_FG;
        back_btn->tooltip = can_back ? "Back to previous folder\nAlt+Left or Mouse Back"
                                     : "No previous folder in history";
        if (locked || !can_back) back_btn->flags |= UI_DISABLED;
        if (ui_clicked(app, back_btn)) tm_nav_step(app, st, api, -1);

        UIWidget *fwd_btn = ui_button(app, "tm_forward", "");
        fwd_btn->width = ui_px(24);
        fwd_btn->height = ui_px(24);
        fwd_btn->padding = 0;
        fwd_btn->flags |= UI_RAISED;
        fwd_btn->icon = UI_ICON_CHEVRON_RIGHT;
        fwd_btn->background = EDGE_BG;
        fwd_btn->color = can_fwd ? LIGHT_FG : DIM_FG;
        fwd_btn->tooltip = can_fwd ? "Forward to next folder\nAlt+Right or Mouse Forward"
                                   : "No forward folder in history";
        if (locked || !can_fwd) fwd_btn->flags |= UI_DISABLED;
        if (ui_clicked(app, fwd_btn)) tm_nav_step(app, st, api, +1);
    }

    if (show_full_crumbs) {
        tm_widget_key(wkey, is_primary, pane_index, "tm_crumb_root");
        UIWidget *rb = ui_button(app, wkey, "%s", root_label);
        rb->width = ui_text_size();
        rb->height = ui_px(24);
        rb->padding = 5;
        if (depth > 0) {
            rb->flags |= UI_RAISED;
            rb->background = EDGE_BG;
            rb->color = MUTED_FG;
            ui_tooltip(app, rb, "Zoom out to project root\n%s", v->root);
        } else {
            rb->flags &= ~(u32)UI_DRAW_BACKGROUND;
            rb->flags |= UI_BOLD;
            rb->color = LIGHT_FG;
            ui_tooltip(app, rb, "Project root\n%s", v->root);
        }
        if (locked) rb->flags |= UI_DISABLED;
        if (ui_clicked(app, rb) && cur_zoom != 0) tm_pane_zoom(app, st, api, pane_index, is_primary, 0);

        for (int i = depth - 1; i >= 0; --i) {
            int node_i = chain[i];
            char ckey[64];
            StrBuf kb = sb_from_buf(ckey, sizeof(ckey));
            if (!is_primary) {
                sb_char(&kb, 'p');
                sb_u64(&kb, (u64)(u32)pane_index);
                sb_char(&kb, '_');
            }
            sb_cstr(&kb, "tm_crumb_");
            sb_u64(&kb, (u64)(u32)node_i);
            const char *cname = tm_node_name(v, node_i);
            UIWidget *cb = ui_button(app, ckey, "/ %s", cname);
            cb->width = ui_text_size();
            cb->height = ui_px(24);
            cb->padding = 5;
            if (i > 0) {
                cb->flags |= UI_RAISED;
                cb->background = EDGE_BG;
                cb->color = MUTED_FG;
                ui_tooltip(app, cb, "Zoom to folder %s", cname);
            } else {
                cb->flags &= ~(u32)UI_DRAW_BACKGROUND;
                cb->flags |= UI_BOLD;
                cb->color = LIGHT_FG;
                char cur_path[512];
                tm_relpath(v, node_i, cur_path, sizeof(cur_path));
                ui_tooltip(app, cb, "Current zoomed folder\n%s", cur_path);
            }
            if (locked) cb->flags |= UI_DISABLED;
            if (ui_clicked(app, cb) && cur_zoom != node_i) tm_pane_zoom(app, st, api, pane_index, is_primary, node_i);
        }

        tm_widget_key(wkey, is_primary, pane_index, "tm_sp");
        UIWidget *spacer = ui_label(app, wkey, "");
        spacer->width = ui_fill();
    } else if (show_compact_crumb) {
        const char *compact_label = depth > 0 ? tm_node_name(v, chain[0]) : root_label;
        tm_widget_key(wkey, is_primary, pane_index, "tm_crumb_root");
        UIWidget *rb = ui_button(app, wkey, "%s%s", depth > 0 ? "\xe2\x80\xa6 / " : "", compact_label);
        rb->width = ui_fill();
        rb->height = ui_px(24);
        rb->padding = 4;
        rb->flags |= UI_ELLIPSIS | UI_BOLD | UI_ALIGN_LEFT;
        rb->flags &= ~(u32)UI_DRAW_BACKGROUND;
        rb->color = LIGHT_FG;
        if (depth > 0) {
            char cur_path[512];
            tm_relpath(v, cur_zoom, cur_path, sizeof(cur_path));
            ui_tooltip(app, rb, "%s\nClick to return to project root", cur_path);
        } else {
            ui_tooltip(app, rb, "Project root\n%s", v->root);
        }
        if (locked) rb->flags |= UI_DISABLED;
        if (ui_clicked(app, rb) && cur_zoom != 0) tm_pane_zoom(app, st, api, pane_index, is_primary, 0);
    } else {
        tm_widget_key(wkey, is_primary, pane_index, "tm_sp");
        UIWidget *spacer = ui_label(app, wkey, "");
        spacer->width = ui_fill();
    }

    if (!is_primary) {
        /* Independent live-preview Color & Metric dropdowns for side-by-side comparison. */
        i32 sec_color = Clamp(0, st->pane_color[pane_index], COLOR_MODE_COUNT - 1);
        i32 sec_metric = Clamp(0, st->pane_metric[pane_index], METRIC_COUNT - 1);
        if (show_sec_color) {
            pane_make_key(wkey, pane_index, "color");
            UIWidget *scdd = ui_dropdown(app, wkey, &st->pane_color[pane_index], &sec_color,
                                         COLOR_LABELS, COLOR_MODE_COUNT);
            style(scdd, 110, 24, 6, EDGE_BG);
            scdd->tooltip = "Pane color lens\nHover options for live preview";
            if (locked) scdd->flags |= UI_DISABLED;
            pane_live_color = sec_color;
        } else {
            pane_live_color = st->pane_color[pane_index];
        }

        if (show_sec_metric) {
            pane_make_key(wkey, pane_index, "metric");
            UIWidget *smdd = ui_dropdown(app, wkey, &st->pane_metric[pane_index], &sec_metric,
                                         METRIC_LABELS, METRIC_COUNT);
            style(smdd, 96, 24, 6, EDGE_BG);
            smdd->tooltip = "Pane area metric\nHover options for live preview";
            if (locked) smdd->flags |= UI_DISABLED;
            pane_live_metric = sec_metric;
        } else {
            pane_live_metric = st->pane_metric[pane_index];
        }
    } else if (show_toggles) {
        /* Toggle showing binaries (applies in Bytes mode) and nested folder wrappers. */
        UIWidget *bin_btn = ui_button(app, "binaries_toggle", st->hide_binaries ? "Bins: Off" : "Bins: On");
        bin_btn->width = ui_px(72);
        bin_btn->height = ui_px(24);
        bin_btn->padding = 6;
        bin_btn->flags |= UI_RAISED;
        bin_btn->background = st->hide_binaries ? ACTIVE_BG : EDGE_BG;
        if (st->hide_binaries) bin_btn->border = (mu_Color){84, 142, 216, 255};
        bin_btn->color = LIGHT_FG;
        bin_btn->tooltip = st->hide_binaries ? "Binary files hidden\nClick to include binaries in Bytes mode"
                                             : "Binary files shown in Bytes mode\nClick to hide all binaries";
        if (locked) bin_btn->flags |= UI_DISABLED;
        if (ui_clicked(app, bin_btn)) {
            undo_push(app, &st->hide_binaries, sizeof(st->hide_binaries));
            st->hide_binaries = !st->hide_binaries;
            undo_commit(app);
        }

        UIWidget *wrap_btn = ui_button(app, "wrappers_toggle", st->hide_wrappers ? "Folders: Off" : "Folders: On");
        wrap_btn->width = ui_px(88);
        wrap_btn->height = ui_px(24);
        wrap_btn->padding = 6;
        wrap_btn->flags |= UI_RAISED;
        wrap_btn->background = st->hide_wrappers ? ACTIVE_BG : EDGE_BG;
        if (st->hide_wrappers) wrap_btn->border = (mu_Color){84, 142, 216, 255};
        wrap_btn->color = LIGHT_FG;
        wrap_btn->tooltip = st->hide_wrappers ? "Flat file view (folder wrappers hidden)\nClick to group files in folders"
                                              : "Nested folder frames enabled\nClick to flatten all files";
        if (locked) wrap_btn->flags |= UI_DISABLED;
        if (ui_clicked(app, wrap_btn)) {
            undo_push(app, &st->hide_wrappers, sizeof(st->hide_wrappers));
            st->hide_wrappers = !st->hide_wrappers;
            undo_commit(app);
        }
    }

    int show_hidden_bar = is_primary && (st->hidden_count > 0);
    int hidden_bar_h = show_hidden_bar ? 28 : 0;
    int hdr_h = PANE_HEADER_HEIGHT, readout_h = 26;
    int cx = x + 4;
    int cy = y + hdr_h + hidden_bar_h + 4;
    int cw = Max(1, width - 8);
    int ch = Max(1, height - hdr_h - hidden_bar_h - readout_h - 8);
    tm_rebuild_layout(app, tm, v, st, cur_zoom, pane_live_metric, pane_live_color,
                      st->hide_wrappers, st->hide_binaries, cx, cy, cw, ch);
    tm_anim_step(tm, v, app->input.dt);
    if (is_primary) st->treemap_tiles = tm->tile_count;

    int is_preview = is_primary
                     ? ((pane_live_metric != st->metric) || (pane_live_color != st->color_mode))
                     : ((pane_live_metric != st->pane_metric[pane_index]) ||
                        (pane_live_color != st->pane_color[pane_index]));
    if (!has_view_overflow && (avail_middle - used_middle) >= 145) {
        char total_buf[48];
        tm_format_metric((unsigned)tm->root_total, pane_live_metric, total_buf, sizeof(total_buf));
        tm_widget_key(wkey, is_primary, pane_index, "tm_summary");
        UIWidget *summary = ui_label(app, wkey, "%d files  \xc2\xb7  %s%s%s%s",
                                     tm->file_count, total_buf,
                                     is_preview ? "  [preview]" : "",
                                     v->tree_scanning ? "  [scanning\xe2\x80\xa6]" : "",
                                     v->tree_truncated ? "  [capped]" : "");
        summary->width = ui_text_size();
        summary->height = ui_px(24);
        summary->padding = 4;
        summary->color = is_preview ? (mu_Color){145, 198, 252, 255} : MUTED_FG;
        ui_tooltip(app, summary, "%d visible files totaling %s", tm->file_count, total_buf);
    }

    PaneHeaderAction header_action = pane_header_end(app, st, pane_index, width, locked, has_view_overflow);

    if (header_action.overflow_open) {
        int ov_items = 0;
        if (is_primary && !show_nav) ov_items += 2;
        if (cur_zoom != 0 && !show_full_crumbs) ov_items += 1;
        if (is_primary && !show_toggles) ov_items += 2;
        if (!is_primary && !show_sec_color) ov_items += 1;
        if (!is_primary && !show_sec_metric) ov_items += 1;
        if (!header_action.inline_splits) ov_items += 2;
        if (ov_items < 1) ov_items = 1;
        PaneOverflowMenu ov = pane_overflow_begin(app, pane_index, x, y, width, ov_items);
        if (is_primary && !show_nav) {
            if (pane_overflow_item(app, &ov, "ov_back", "\xe2\x80\xb9  Back folder", 0, !can_back))
                tm_nav_step(app, st, api, -1);
            if (pane_overflow_item(app, &ov, "ov_fwd", "\xe2\x80\xba  Forward folder", 0, !can_fwd))
                tm_nav_step(app, st, api, +1);
        }
        if (cur_zoom != 0 && !show_full_crumbs) {
            if (pane_overflow_item(app, &ov, "ov_root", "Zoom to project root", 0, 0))
                tm_pane_zoom(app, st, api, pane_index, is_primary, 0);
        }
        if (is_primary && !show_toggles) {
            if (pane_overflow_item(app, &ov, "ov_bins",
                                   st->hide_binaries ? "Binaries: Off (show)" : "Binaries: On (hide)",
                                   st->hide_binaries, 0)) {
                undo_push(app, &st->hide_binaries, sizeof(st->hide_binaries));
                st->hide_binaries = !st->hide_binaries;
                undo_commit(app);
            }
            if (pane_overflow_item(app, &ov, "ov_wrap",
                                   st->hide_wrappers ? "Folders: Off (show)" : "Folders: On (hide)",
                                   st->hide_wrappers, 0)) {
                undo_push(app, &st->hide_wrappers, sizeof(st->hide_wrappers));
                st->hide_wrappers = !st->hide_wrappers;
                undo_commit(app);
            }
        }
        if (!is_primary && !show_sec_color) {
            char clab[64];
            StrBuf cb = sb_from_buf(clab, sizeof(clab));
            sb_cstr(&cb, "Color: ");
            sb_cstr(&cb, COLOR_LABELS[Clamp(0, st->pane_color[pane_index], COLOR_MODE_COUNT - 1)]);
            if (pane_overflow_item(app, &ov, "ov_color", clab, 0, 0)) {
                undo_push(app, &st->pane_color[pane_index], sizeof(st->pane_color[pane_index]));
                st->pane_color[pane_index] = (st->pane_color[pane_index] + 1) % COLOR_MODE_COUNT;
                undo_commit(app);
            }
        }
        if (!is_primary && !show_sec_metric) {
            char mlab[64];
            StrBuf mb = sb_from_buf(mlab, sizeof(mlab));
            sb_cstr(&mb, "Metric: ");
            sb_cstr(&mb, METRIC_LABELS[Clamp(0, st->pane_metric[pane_index], METRIC_COUNT - 1)]);
            if (pane_overflow_item(app, &ov, "ov_metric", mlab, 0, 0)) {
                undo_push(app, &st->pane_metric[pane_index], sizeof(st->pane_metric[pane_index]));
                st->pane_metric[pane_index] = (st->pane_metric[pane_index] + 1) % METRIC_COUNT;
                undo_commit(app);
            }
        }
        pane_overflow_end(app, st, &ov, &header_action);
    }

    /* 1b. Hidden items restore bar (only visible on primary pane when >= 1 item is hidden). */
    if (show_hidden_bar) {
        band(app, "tm_hidden_bar", hidden_bar_h, 3);
        UIWidget *hlbl = ui_label(app, "tm_hlbl", "Hidden:");
        hlbl->width = ui_text_size();
        hlbl->height = ui_px(22);
        hlbl->padding = 4;
        hlbl->color = MUTED_FG;

        int hcnt = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
        int remove_slot = -1;
        for (int i = 0; i < hcnt; ++i) {
            int hnode = st->hidden_nodes[i];
            int valid = (hnode > 0 && hnode < v->tree_count);
            const char *hname = valid ? tm_node_name(v, hnode) : "?";
            int is_dir = valid && v->tree[hnode].is_dir;
            char key[48];
            StrBuf kb = sb_from_buf(key, sizeof(key));
            sb_cstr(&kb, "tm_unhide_");
            sb_u64(&kb, (u64)(u32)hnode);
            UIWidget *chip = ui_button(app, key, "%s  \xc3\x97", hname);
            chip->width = ui_text_size();
            chip->height = ui_px(22);
            chip->padding = 6;
            chip->flags |= UI_RAISED;
            chip->background = EDGE_BG;
            chip->color = is_dir ? (mu_Color){142, 196, 248, 255} : LIGHT_FG;
            ui_tooltip(app, chip, "Restore hidden %s %s", is_dir ? "folder" : "file", hname);
            if (locked) chip->flags |= UI_DISABLED;
            if (ui_clicked(app, chip)) remove_slot = i;
        }
        UIWidget *hsp = ui_label(app, "tm_hsp", "");
        hsp->width = ui_fill();
        UIWidget *show_all = ui_button(app, "tm_show_all", "Show all");
        show_all->width = ui_text_size();
        show_all->height = ui_px(22);
        show_all->padding = 7;
        show_all->flags |= UI_RAISED;
        show_all->background = EDGE_BG;
        show_all->color = LIGHT_FG;
        show_all->tooltip = "Restore all hidden files and folders";
        if (locked) show_all->flags |= UI_DISABLED;
        int clear_all = ui_clicked(app, show_all);
        ui_end(app);

        if (clear_all) tm_unhide_all(app, st);
        else if (remove_slot >= 0) tm_unhide_at(app, st, remove_slot);
    }

    /* 2. Treemap Canvas widget (custom_draw with 2-pass batched rects + clipped labels). */
    u64 sel_root_h = tm_hash_cstr(FNV1A_64_OFFSET, v->root);
    if (sel_root_h != g_tm_sel_root_hash) {
        g_tm_sel_root_hash = sel_root_h;
        g_tm_sel_source_rev = v->source_revision;
        g_tm_sel_active = 0;
    } else if (v->source_revision != g_tm_sel_source_rev) {
        g_tm_sel_source_rev = v->source_revision;
        g_tm_sel_active = (v->selected[0] != '\0');
    }

    tm->selected_node = g_tm_sel_active ? tm_find_by_relpath(v, v->selected) : -1;

    tm_widget_key(wkey, is_primary, pane_index, "tm_canvas");
    UIWidget *canvas = ui_column(app, wkey);
    canvas->width = ui_fill();
    canvas->height = ui_fill();
    canvas->padding = 4;
    canvas->flags |= UI_DRAW_BACKGROUND | UI_INTERACTIVE;
    canvas->background = (mu_Color){12, 15, 20, 255};
    canvas->custom_draw = tm_custom_draw;
    canvas->draw_data = tm;

    if (is_primary) {
        st->treemap_click_age += Clamp(0.0f, app->input.dt, 0.1f);
        if (st->treemap_click_age > 10.0f) st->treemap_click_age = 10.0f;
    }

    int canvas_hov = can_interact && ui_signal(app, canvas).hovered;
    int hover_tile = -1, header_hit = 0;
    f32 mx = app->input.mouse_x, my = app->input.mouse_y;
    if (canvas_hov && mx >= (f32)cx && mx < (f32)(cx + cw) &&
        my >= (f32)cy && my < (f32)(cy + ch)) {
        hover_tile = tm_hit_test(tm, mx, my, &header_hit);
    }
    tm->hover_node = (hover_tile >= 0) ? tm->tiles[hover_tile].node_index : -1;
    if (is_primary) st->treemap_hover = tm->hover_node;

    if (!locked && st->active_pane == pane_index && !st->source_focus && !st->finding &&
        g_pane_overflow_open < 0 && key_went_down(&app->input, KEY_ESCAPE)) {
        g_tm_sel_active = 0;
        tm->selected_node = -1;
    }

    /* Right-click (or 'h' while hovering) hides the hovered tile (file OR directory);
     * Shift+Right-click (or Shift+H) on a file hides its parent directory. */
    if (canvas_hov && hover_tile >= 0 &&
        (mouse_button_went_down(&app->input, MOUSE_BUTTON_RIGHT) ||
         (!st->source_focus && !st->finding && key_went_down(&app->input, 'h')))) {
        const TreemapTile *ht = &tm->tiles[hover_tile];
        int target = ht->node_index;
        if (!ht->is_dir && key_is_held(&app->input, KEY_SHIFT) &&
            target > 0 && target < v->tree_count && v->tree[target].parent > 0) {
            target = v->tree[target].parent;
        }
        if (target > 0 && target != cur_zoom) {
            tm_hide_node(app, st, target);
        }
    }

    if (canvas_hov && mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT)) {
        if (hover_tile < 0) {
            g_tm_sel_active = 0;
            tm->selected_node = -1;
        } else {
            const TreemapTile *ht = &tm->tiles[hover_tile];
            int nidx = ht->node_index;
            int dbl = (nidx == st->treemap_last_click && st->treemap_click_age < 0.45f);
            st->treemap_last_click = nidx;
            st->treemap_click_age = 0.0f;

            if (ht->is_dir) {
                if (header_hit || dbl) {
                    tm_pane_zoom(app, st, api, pane_index, is_primary, nidx);
                } else {
                    g_tm_sel_active = 0;
                    tm->selected_node = -1;
                }
            } else if (key_is_held(&app->input, KEY_CTRL) && tm->selected_node == nidx) {
                g_tm_sel_active = 0;
                tm->selected_node = -1;
            } else {
                g_tm_sel_active = 1;
                tm->selected_node = nidx;
                int open_diff = (nidx >= 0 && nidx < v->tree_count && v->git_available &&
                                 v->tree[nidx].git_status != PROJECT_GIT_NONE) &&
                                (key_is_held(&app->input, KEY_SHIFT) ||
                                 (dbl && pane_live_color == COLOR_GIT_DIFF));
                char rel[1024];
                if (tm_relpath(v, nidx, rel, sizeof(rel)) > 0) {
                    send_path(api, "select ", str8_cstring(rel));
                    if (open_diff) send_path(api, "diff ", str8_cstring(rel));
                    st->anchor = st->caret = st->finding = 0;
                    st->source_offset = 0;
                    st->source_px = st->source_velocity = 0;
                }
                if (open_diff) {
                    pane_ensure_diff_open(app, st);
                } else if (dbl && !st->show_source) {
                    pane_ensure_source_open(app, st, Max(1, (int)app->input.screen_w - 20 - st->split - Divider));
                }
            }
        }
    }

    /* 3. Inline quantitative readout bar (with Git metadata when available). */
    tm_widget_key(wkey, is_primary, pane_index, "tm_readout");
    band(app, wkey, readout_h, 0);
    int inspect_idx = tm->hover_node >= 0 ? tm->hover_node : tm->selected_node;
    if (inspect_idx >= 0 && inspect_idx < v->tree_count) {
        const ProjectTreeNode *in = &v->tree[inspect_idx];
        char rpath[1024];
        if (inspect_idx == 0) {
            StrBuf sb = sb_from_buf(rpath, sizeof(rpath));
            sb_cstr(&sb, *root_base ? root_base : "/");
        } else {
            tm_relpath(v, inspect_idx, rpath, sizeof(rpath));
        }
        char btxt[32];
        tm_format_metric(in->bytes, METRIC_BYTES, btxt, sizeof(btxt));
        unsigned mval = tm_node_metric(in, pane_live_metric);
        int pct10 = (tm->root_total > 0.0) ? (int)((f64)mval * 1000.0 / tm->root_total + 0.5) : 0;

        char readout_text[1408];
        StrBuf rb = sb_from_buf(readout_text, sizeof(readout_text));
        sb_char(&rb, ' ');
        sb_cstr(&rb, rpath);
        sb_cstr(&rb, "   \xc2\xb7   ");
        sb_u64(&rb, (u64)in->lines);
        sb_cstr(&rb, " lines  \xc2\xb7  ");
        sb_u64(&rb, (u64)in->code_lines);
        sb_cstr(&rb, " code  \xc2\xb7  ");
        sb_u64(&rb, (u64)in->statements);
        sb_cstr(&rb, " stmts  \xc2\xb7  ");
        sb_cstr(&rb, btxt);
        sb_cstr(&rb, " (");
        sb_u64(&rb, (u64)(u32)(pct10 / 10));
        sb_char(&rb, '.');
        sb_u64(&rb, (u64)(u32)(pct10 % 10));
        sb_cstr(&rb, "%)");
        if (in->fan_in > 0 || in->fan_out > 0 || pane_live_color == COLOR_COUPLING) {
            sb_cstr(&rb, "   \xc2\xb7   ");
            sb_u64(&rb, (u64)in->fan_in);
            sb_cstr(&rb, " in / ");
            sb_u64(&rb, (u64)in->fan_out);
            sb_cstr(&rb, " out");
        }
        if (pane_live_color == COLOR_LINT_HEAT || in->lint_total > 0) {
            char lint_sum[160];
            tm_format_lint_summary(in, lint_sum, (int)sizeof(lint_sum));
            sb_cstr(&rb, "   \xc2\xb7   Linter: ");
            sb_cstr(&rb, lint_sum);
        }

        if (v->git_available) {
            sb_cstr(&rb, "   \xc2\xb7   ");
            sb_u64(&rb, (u64)in->git_commits);
            sb_cstr(&rb, in->git_commits == 1 ? " commit" : " commits");
            if (in->git_last_commit > 0) {
                char age_text[32];
                format_relative_age(v->git_now, in->git_last_commit, age_text, sizeof(age_text));
                sb_cstr(&rb, "  \xc2\xb7  ");
                sb_cstr(&rb, age_text);
            }
            if (in->git_author_index > 0 && in->git_author_index <= v->git_author_count) {
                sb_cstr(&rb, "  \xc2\xb7  ");
                sb_cstr(&rb, v->git_authors[in->git_author_index - 1]);
            }
            if (in->git_status != PROJECT_GIT_NONE) {
                sb_cstr(&rb, "  \xc2\xb7  ");
                sb_cstr(&rb, git_status_label(in->git_status));
            }
        }
        tm_widget_key(wkey, is_primary, pane_index, "tm_info");
        UIWidget *info = ui_label(app, wkey, "%s", readout_text);
        style(info, 0, readout_h, 6, PANEL_BG);
        info->flags |= UI_ELLIPSIS;
        info->color = tm->hover_node >= 0 ? LIGHT_FG : MUTED_FG;
        ui_tooltip(app, info, "%s", readout_text + 1);
        if (can_interact && tm->hover_node >= 0 && g_pane_overflow_open < 0) {
            if (!in->is_dir && in->lint_total > 0 && api && api->request && !locked && !is_preview &&
                (!cstr_match(g_tm_lint_req_path, rpath) || g_tm_lint_req_tree_rev != v->tree_revision)) {
                StrBuf lpb = sb_from_buf(g_tm_lint_req_path, sizeof(g_tm_lint_req_path));
                sb_cstr(&lpb, rpath);
                g_tm_lint_req_tree_rev = v->tree_revision;
                send_path(api, "lint ", str8_cstring(rpath));
            }
            if (pane_live_color == COLOR_LINT_HEAT) {
                char lint_sum[160];
                tm_format_lint_summary(in, lint_sum, (int)sizeof(lint_sum));
                if (!in->is_dir && in->lint_total > 0 && cstr_match(v->lint_target, rpath) && v->lint_detail[0]) {
                    ui_set_tooltip(app, "%s\n%u lines  \xc2\xb7  %u code  \xc2\xb7  %s (%d.%d%%)\nLinter: %s\n%s",
                                   rpath, in->lines, in->code_lines, btxt,
                                   pct10 / 10, pct10 % 10, lint_sum, v->lint_detail);
                } else {
                    ui_set_tooltip(app, "%s\n%u lines  \xc2\xb7  %u code  \xc2\xb7  %s (%d.%d%%)\nLinter: %s",
                                   rpath, in->lines, in->code_lines, btxt,
                                   pct10 / 10, pct10 % 10, lint_sum);
                }
            } else {
            int diff_too_large = 0, diff_add = 0, diff_rem = 0, diff_total = 0;
            int rich_diff_tip = tm_diff_tip_track(app, st, api, tm->hover_node, in, rpath,
                                                  locked || is_preview,
                                                  &diff_too_large, &diff_add,
                                                  &diff_rem, &diff_total);
            if (!rich_diff_tip) {
                char lint_line[192];
                lint_line[0] = '\0';
                if (in->lint_total > 0) {
                    char lint_sum[160];
                    tm_format_lint_summary(in, lint_sum, (int)sizeof(lint_sum));
                    cstr_fmt(lint_line, sizeof(lint_line), "\nLinter: %s", lint_sum);
                }
                if (v->git_available) {
                    char age_text[32];
                    age_text[0] = '\0';
                    if (in->git_last_commit > 0) {
                        format_relative_age(v->git_now, in->git_last_commit, age_text, sizeof(age_text));
                    }
                    if (diff_too_large) {
                        const char *diff_hint = (pane_live_color == COLOR_GIT_DIFF)
                            ? "Double-click or Shift+Click for Git Diff"
                            : "Shift+Click for Git Diff";
                        ui_set_tooltip(app, "%s\n%u lines  \xc2\xb7  %u code  \xc2\xb7  %u stmts  \xc2\xb7  %s (%d.%d%%)\n%u %s%s%s  \xc2\xb7  %s\nDiff: +%d / -%d (%d lines \xc2\xb7 %s)%s",
                                       rpath, in->lines, in->code_lines, in->statements, btxt,
                                       pct10 / 10, pct10 % 10,
                                       in->git_commits, in->git_commits == 1 ? "commit" : "commits",
                                       age_text[0] ? "  \xc2\xb7  " : "", age_text,
                                       git_status_label(in->git_status),
                                       diff_add, diff_rem, diff_total, diff_hint, lint_line);
                    } else {
                        unsigned dadd = 0, ddel = 0, dmax = 0;
                        tm_effective_diff_counts(v, tm->hover_node, &dadd, &ddel, &dmax);
                        if (in->git_status != PROJECT_GIT_NONE && (dadd > 0 || ddel > 0)) {
                            unsigned rel_pct = dmax > 0 ? (((dadd + ddel) * 100u + dmax / 2u) / dmax) : 100u;
                            ui_set_tooltip(app, "%s\n%u lines  \xc2\xb7  %u code  \xc2\xb7  %u stmts  \xc2\xb7  %s (%d.%d%%)\n%s  \xc2\xb7  +%u / -%u lines (%u%% of max)\n%u %s%s%s  \xc2\xb7  %u in / %u out%s",
                                           rpath, in->lines, in->code_lines, in->statements, btxt,
                                           pct10 / 10, pct10 % 10,
                                           git_status_label(in->git_status), dadd, ddel, rel_pct,
                                           in->git_commits, in->git_commits == 1 ? "commit" : "commits",
                                           age_text[0] ? "  \xc2\xb7  " : "", age_text,
                                           in->fan_in, in->fan_out, lint_line);
                        } else {
                            ui_set_tooltip(app, "%s\n%u lines  \xc2\xb7  %u code  \xc2\xb7  %u stmts  \xc2\xb7  %s (%d.%d%%)\n%u %s%s%s%s%s  \xc2\xb7  %u in / %u out%s",
                                           rpath, in->lines, in->code_lines, in->statements, btxt,
                                           pct10 / 10, pct10 % 10,
                                           in->git_commits, in->git_commits == 1 ? "commit" : "commits",
                                           age_text[0] ? "  \xc2\xb7  " : "", age_text,
                                           in->git_status != PROJECT_GIT_NONE ? "  \xc2\xb7  " : "",
                                           in->git_status != PROJECT_GIT_NONE ? git_status_label(in->git_status) : "",
                                           in->fan_in, in->fan_out, lint_line);
                        }
                    }
                } else {
                    ui_set_tooltip(app, "%s\n%u lines  \xc2\xb7  %u code  \xc2\xb7  %s (%d.%d%%)\n%u in / %u out%s",
                                   rpath, in->lines, in->code_lines, btxt,
                                   pct10 / 10, pct10 % 10, in->fan_in, in->fan_out, lint_line);
                }
            }
            }
        }
    } else {
        const char *fallback = " Click folder: zoom  \xc2\xb7  Right-click / H: hide  \xc2\xb7  Mouse Back/Fwd: history";
        if (pane_live_color >= COLOR_ACTIVITY_HEAT && pane_live_color <= COLOR_GIT_DIFF && !v->git_available) {
            fallback = v->git_scanning ? " Scanning Git history\xe2\x80\xa6" : " Not a Git repository";
        }
        tm_widget_key(wkey, is_primary, pane_index, "tm_info");
        UIWidget *hint = ui_label(app, wkey, "%s", fallback);
        style(hint, 0, readout_h, 6, PANEL_BG);
        hint->flags |= UI_ELLIPSIS;
        hint->color = MUTED_FG;
    }
    if (is_primary && width >= 300 && (v->git_available || v->git_scanning)) {
        char git_summary[128];
        StrBuf gb = sb_from_buf(git_summary, sizeof(git_summary));
        if (v->git_available) {
            sb_cstr(&gb, "git:");
            sb_cstr(&gb, *v->git_branch ? v->git_branch : "HEAD");
            int dirty_total = v->git_modified_files + v->git_added_files +
                              v->git_untracked_files + v->git_conflict_files;
            if (dirty_total > 0) {
                if (v->git_modified_files > 0) {
                    sb_cstr(&gb, "  \xc2\xb7  ");
                    sb_u64(&gb, (u64)(u32)v->git_modified_files);
                    sb_cstr(&gb, " mod");
                }
                if (v->git_added_files > 0) {
                    sb_cstr(&gb, "  \xc2\xb7  ");
                    sb_u64(&gb, (u64)(u32)v->git_added_files);
                    sb_cstr(&gb, " add");
                }
                if (v->git_untracked_files > 0) {
                    sb_cstr(&gb, "  \xc2\xb7  ");
                    sb_u64(&gb, (u64)(u32)v->git_untracked_files);
                    sb_cstr(&gb, " new");
                }
                if (v->git_conflict_files > 0) {
                    sb_cstr(&gb, "  \xc2\xb7  ");
                    sb_u64(&gb, (u64)(u32)v->git_conflict_files);
                    sb_cstr(&gb, " conflict");
                }
            } else {
                sb_cstr(&gb, "  \xc2\xb7  clean");
            }
            if (g_tm_sim.active) sb_cstr(&gb, "  [sim]");
            sb_cstr(&gb, "  ");
        } else {
            sb_cstr(&gb, "git: scanning\xe2\x80\xa6  ");
        }
        UIWidget *git_badge = ui_label(app, "tm_git_badge", "%s", git_summary);
        git_badge->width = ui_text_size();
        git_badge->height = ui_px((f32)readout_h);
        git_badge->padding = 6;
        git_badge->color = v->git_available ? MUTED_FG : DIM_FG;
    }
    ui_end(app);
    return header_action;
}

#endif /* MANAGERC_TREEMAP_VIEW_H */
