#include "fastc.h"
#include "project_view.h"
#include "treemap.h"
#include "oklab.h"
#include "../../tree_util.h"
#include "app_state.h"

static inline i32 pressed(App *app, i32 key) {
    return key_went_down(&app->input, key) || key_repeat(&app->input, key);
}
#include "../../modal_input.h"

/* Real auxiliary ViewPlugin for the ManagerC Squarified Treemap.
 * Supports multiple independent pane instances per app, pane-local Color/Metric/
 * Bins/Folders/Breadcrumb controls, direct file-click navigation, middle-click
 * open in new pane, Oklab color ramps & transitions, and rich small-diff tooltips. */

#define TM_CHROME_BG (ui_theme()->chrome_bg)
#define TM_PANEL_BG  (ui_theme()->panel_bg)
#define TM_SUNKEN_BG (ui_theme()->sunken_bg)
#define TM_SEAM_BG   (ui_theme()->seam)
#define TM_EDGE_BG   (ui_theme()->control_bg)
#define TM_ACTIVE_BG (ui_theme()->accent_fill)
#define TM_MUTED_FG  (ui_theme()->text_muted)
#define TM_DIM_FG    (ui_theme()->text_dim)
#define TM_LIGHT_FG  (ui_theme()->text)

enum {
    TM_SLOTS_MAX = 4,
    TM_ANIM_CAP = 8192,
    TM_SIM_SLOTS = 32,
    TREEMAP_TILE_CAP = 4096,
    TREEMAP_COLOR_LUT_SIZE = 65,
    TREEMAP_COLOR_CACHE_CAP = 64,
    TM_ACTION_QUEUE_CAP = 16,
};

typedef struct {
    i32 active;
    u64 sim_rev;
    u64 root_hash;
    i32 slot_count;
    i32 node_idx[TM_SIM_SLOTS];
    u8 git_status[TM_SIM_SLOTS];
    u32 extra_commits[TM_SIM_SLOTS];
    u32 extra_edits[TM_SIM_SLOTS];
    i32 cursor_pick;
    i32 script_active;
    i32 script_stage;
    i32 script_just_started;
    f32 script_timer;
    i32 script_targets[6];
    i32 script_target_count;
    u8 pending_edit_status;
    i32 pending_commit_mode;
} TreemapGitSim;

typedef struct {
    u64 path_hash;
    Oklab current;
    Oklab target;
    DrawColor target_srgb;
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

typedef struct {
    u64 key_hash;
    u64 revision;
    DrawColor color;
} FileTypeColorSlot;

typedef struct {
    u32 key;
    u8 valid;
    DrawColor color;
} DirectoryColorSlot;

typedef struct {
    i32 initialized;
    i32 theme_id;
    u8 heat_ready;
    u8 recency_ready;
    u8 coupling_ready;
    u8 lint_ready;
    DrawColor heat_ramp[TREEMAP_COLOR_LUT_SIZE];
    DrawColor recency_ramp[TREEMAP_COLOR_LUT_SIZE];
    DrawColor coupling_ramp[TREEMAP_COLOR_LUT_SIZE];
    DrawColor lint_ramp[TREEMAP_COLOR_LUT_SIZE];
    DrawColor lint_unchecked;
    DrawColor lint_clean;
    DrawColor lint_excluded;
    DrawColor lint_accepted;
    DrawColor git_diff_colors[5];
    DrawColor dir_neutral_body[6];
    DrawColor dir_neutral_hdr[6];
    DrawColor dir_neutral_border[6];
    DrawColor dir_git_body[6][5];
    DrawColor dir_git_hdr[6][5];
    DrawColor dir_git_border[6][5];
    u8 dir_git_ready[6][5];
    DrawColor dir_lint_excl_body[6];
    DrawColor dir_lint_excl_hdr[6];
    DrawColor dir_lint_excl_border[6];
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
    i32 slot_index;
    i32 owner_pane;
    u64 revision;
    u64 sim_rev;
    const ProjectView *view;
    i32 zoom;
    i32 metric;
    i32 color_mode;
    i32 hide_wrappers;
    i32 hide_binaries;
    u64 hidden_sig;
    u64 opt_hash;
    u64 hue_rules_hash;
    f32 font_px;
    f32 ellipsis_w_reg;
    f32 ellipsis_w_bold;
    i32 hover_node;
    i32 anim_active;
    i32 anim_list_count;
    i32 anim_color_mode;
    i32 canvas_x;
    i32 canvas_y;
    i32 canvas_w;
    i32 canvas_h;
    i32 tile_count;
    i32 file_count;
    f64 root_total;
    u8 hidden_mask[PROJECT_TREE_MAX];
    u64 node_path_hash[PROJECT_TREE_MAX];
    u64 path_hash_rev;
    i32 anim_tile_indices[TREEMAP_TILE_CAP];
    i32 dir_group_rank[PROJECT_TREE_MAX];
    i32 dir_sub_depth[PROJECT_TREE_MAX];
    DrawColor node_fill[PROJECT_TREE_MAX];
    DrawColor node_hdr[PROJECT_TREE_MAX];
    DrawColor node_border[PROJECT_TREE_MAX];
    u8 node_color_ready[PROJECT_TREE_MAX];
    f32 node_name_w[PROJECT_TREE_MAX];
    TreemapNode nodes[PROJECT_TREE_MAX];
    TreemapTile tiles[TREEMAP_TILE_CAP];
    DrawColor tile_fill[TREEMAP_TILE_CAP];
    DrawColor tile_target_fill[TREEMAP_TILE_CAP];
    DrawColor tile_hdr[TREEMAP_TILE_CAP];
    DrawColor tile_target_hdr[TREEMAP_TILE_CAP];
    DrawColor tile_border[TREEMAP_TILE_CAP];
    char tile_label[TREEMAP_TILE_CAP][64];
    char tile_sub[TREEMAP_TILE_CAP][32];
} TreemapCache;

typedef struct {
    i32 host_bridge;
    i32 primary_pane;
    i32 can_back;
    i32 can_fwd;
    i32 diff_pane_open;
    i32 tm_options_open_pane;
    i32 outer_ov_open;
    i32 palette_preview_pane;
    i32 palette_preview_metric;
    i32 palette_preview_color;
} TmFrameCtx;

typedef struct {
    i32 show_nav;
    i32 show_color;
    i32 show_metric;
    i32 show_toggles;
    i32 show_overflow;
    i32 show_full_crumbs;
    i32 show_compact_crumb;
    i32 show_hidden_btn;
    i32 color_w;
    i32 metric_w;
    i32 spare_w;
    u32 overflow_mask;
} TmToolbarPlan;

typedef struct {
    i32 active;
    i32 pane_index;
    i32 cursor;
    i32 select_all;
    i32 init;
    i32 match_count;
    i32 single_node;
    f32 pulse_t;
    char query[128];
} TmFindState;

static TreemapLiveVisuals g_tm_opt;
static u64 g_tm_opt_hash;
static u64 g_tm_opt_palette_hash;
static TreemapGitSim g_tm_sim;
static TmSrgbLabSlot g_tm_srgb_lab_cache[64];
static TreemapPalettes g_tm_palettes;
static TreemapBuildScratch g_tm_scratch;
static TreemapCache g_tm_slots[TM_SLOTS_MAX];
static TreemapAnimEntry g_tm_anim[TM_SLOTS_MAX][TM_ANIM_CAP];
static u64 g_tm_anim_root_hash[TM_SLOTS_MAX];
static i32 g_tm_slots_ready;
static i32 g_tm_any_animating;
static char g_tm_lint_req_path[1024];
static u64 g_tm_lint_req_tree_rev;
static TmFrameCtx g_tm_ctx;
static TmToolbarPlan g_tm_pane_plan[TM_INSTANCES_MAX];
static App *g_tm_app;
static TreemapAction g_tm_actions[TM_ACTION_QUEUE_CAP];
static i32 g_tm_action_head;
static i32 g_tm_action_count;
static i32 g_tm_ov_open_pane = -1;
static i32 g_tm_ov_just_opened;
static i32 g_tm_hidden_pop_pane = -1;
static i32 g_tm_hidden_pop_just_opened;
static TmFindState g_tm_find;
static u8 g_tm_find_tile_match[TREEMAP_TILE_CAP];

static TreemapCache *tm_slot_for_pane(i32 pane_index);
static TreemapAnimEntry *tm_anim_lookup(i32 slot_idx, u64 path_hash, i32 create);
static void treemap_init_palettes(void);

static Oklab tm_oklab_from_srgb_cached(DrawColor c) {
    u32 key = ((u32)c.r << 16) | ((u32)c.g << 8) | (u32)c.b;
    u32 slot = (key * 2654435761u) & 63u;
    if (g_tm_srgb_lab_cache[slot].valid && g_tm_srgb_lab_cache[slot].rgb_key == key) {
        return g_tm_srgb_lab_cache[slot].lab;
    }
    Oklab lab = oklab_from_srgb(c);
    g_tm_srgb_lab_cache[slot] = (TmSrgbLabSlot){ .rgb_key = key, .valid = 1, .lab = lab };
    return lab;
}

#include "treemap_sim.h"
#include "treemap_diff_tip.h"

static TargetRef tm_make_target(const ProjectView *v, i32 node_index) {
    TargetRef r;
    MemoryZero(&r, sizeof r);
    if (!v || node_index < 0 || node_index >= v->tree_count) return r;
    const ProjectTreeNode *n = &v->tree[node_index];
    r.kind = TARGET_NODE;
    r.index = node_index;
    r.flags = n->is_dir ? TARGET_FLAG_DIR : TARGET_FLAG_FILE;
    if (n->is_binary) r.flags |= TARGET_FLAG_BINARY;
    if (v->git_available && n->git_status != PROJECT_GIT_NONE) r.flags |= TARGET_FLAG_DIRTY;
    if (node_index > 0) {
        char rel[512];
        if (tm_relpath(v, node_index, rel, (i32)sizeof rel) > 0) {
            r.id_hash = tm_hash_cstr(FNV1A_64_OFFSET, rel);
        }
    }
    return r;
}

static void tm_push_target_action(i32 kind, i32 pane_index, i32 node_index, i32 prior_zoom,
                                  TargetRef target, u8 placement, u8 alt_view, i32 mx, i32 my,
                                  const char *relpath) {
    if (g_tm_action_count >= TM_ACTION_QUEUE_CAP) {
        g_tm_action_head = (g_tm_action_head + 1) % TM_ACTION_QUEUE_CAP;
        g_tm_action_count--;
    }
    i32 write_idx = (g_tm_action_head + g_tm_action_count) % TM_ACTION_QUEUE_CAP;
    TreemapAction *a = &g_tm_actions[write_idx];
    MemoryZero(a, sizeof *a);
    a->kind = kind;
    a->pane_index = pane_index;
    a->node_index = node_index;
    a->prior_zoom = prior_zoom;
    a->target = target;
    a->placement = placement;
    a->alt_view = alt_view;
    a->mouse_x = mx;
    a->mouse_y = my;
    if (relpath && relpath[0]) {
        StrBuf sb = sb_from_buf(a->relpath, sizeof a->relpath);
        sb_cstr(&sb, relpath);
    }
    g_tm_action_count++;
}

static void tm_push_action(i32 kind, i32 pane_index, i32 node_index, i32 prior_zoom, const char *relpath) {
    TargetRef empty;
    MemoryZero(&empty, sizeof empty);
    tm_push_target_action(kind, pane_index, node_index, prior_zoom, empty, PLACE_IN_PLACE, 0, 0, 0, relpath);
}

static i32 tm_pop_action(TreemapAction *out) {
    if (g_tm_action_count <= 0 || !out) return 0;
    *out = g_tm_actions[g_tm_action_head];
    g_tm_action_head = (g_tm_action_head + 1) % TM_ACTION_QUEUE_CAP;
    g_tm_action_count--;
    return 1;
}

static void tm_sync_opt_from_state(const AppState *st) {
    TreemapLiveVisuals next = {0};
    next.git_diff_style = Clamp(0, st->opt_git_diff_style, GIT_DIFF_STYLE_COUNT - 1);
    next.git_diff_log_scale = st->opt_git_diff_log_scale ? 1 : 0;
    next.git_diff_intensity = Clamp(0.50f, st->opt_git_diff_intensity > 0.0f ? st->opt_git_diff_intensity : 1.0f, 1.50f);
    next.git_diff_center_hue = st->opt_git_diff_center_hue;
    while (next.git_diff_center_hue < 0.0f) next.git_diff_center_hue += 360.0f;
    while (next.git_diff_center_hue >= 360.0f) next.git_diff_center_hue -= 360.0f;
    next.git_diff_center_chroma = Clamp(0.05f, st->opt_git_diff_center_chroma > 0.0f ? st->opt_git_diff_center_chroma : 0.115f, 0.18f);
    next.chroma_boost = Clamp(0.60f, st->opt_chroma_boost > 0.0f ? st->opt_chroma_boost : 1.0f, 1.50f);
    next.anim_speed = Clamp(0.25f, st->opt_anim_speed > 0.0f ? st->opt_anim_speed : 1.0f, 3.00f);
    next.hue_preview_active = st->opt_hue_preview_active ? 1 : 0;
    if (next.hue_preview_active && st->opt_hue_preview_ext[0]) {
        StrBuf eb = sb_from_buf(next.hue_preview_ext, sizeof next.hue_preview_ext);
        sb_cstr(&eb, (const char *)st->opt_hue_preview_ext);
        next.hue_preview_deg = st->opt_hue_preview_deg;
    }
    g_tm_opt = next;
    g_tm_opt_hash = tm_compute_opt_hash(&g_tm_opt);
}

static void tm_state_init_defaults(AppState *st) {
    MemoryZero(st, sizeof *st);
    for (i32 i = 0; i < TM_INSTANCES_MAX; ++i) {
        st->pane_hover[i] = -1;
        st->pane_metric[i] = METRIC_CODE_LINES;
        st->pane_preview_metric[i] = METRIC_CODE_LINES;
    }
    st->last_click_node = -1;
    st->opt_git_diff_style = GIT_DIFF_STYLE_INTENSITY;
    st->opt_git_diff_log_scale = 1;
    st->opt_git_diff_intensity = 1.0f;
    st->opt_git_diff_center_hue = 68.0f;
    st->opt_git_diff_center_chroma = 0.115f;
    st->opt_chroma_boost = 1.0f;
    st->opt_anim_speed = 1.0f;
    tm_sync_opt_from_state(st);
}

static TreemapAnimEntry *tm_anim_lookup(i32 slot_idx, u64 path_hash, i32 create) {
    FASTC_ASSERT(slot_idx >= 0 && slot_idx < TM_SLOTS_MAX);
    if (!path_hash) return NULL;
    TreemapAnimEntry *table = g_tm_anim[slot_idx];
    u32 mask = TM_ANIM_CAP - 1u;
    u32 idx = (u32)(path_hash ^ (path_hash >> 32)) & mask;
    i32 first_empty = -1;
    for (i32 probe = 0; probe < 16; ++probe) {
        u32 pos = (idx + (u32)probe) & mask;
        if (table[pos].path_hash == path_hash) return &table[pos];
        if (table[pos].path_hash == 0 && first_empty < 0) {
            first_empty = (i32)pos;
            if (!create) return NULL;
            break;
        }
    }
    if (!create) return NULL;
    u32 target_pos = (first_empty >= 0) ? (u32)first_empty : idx;
    table[target_pos] = (TreemapAnimEntry){ .path_hash = path_hash };
    return &table[target_pos];
}

static void tm_anim_reset_slot(i32 slot_idx, u64 root_hash) {
    FASTC_ASSERT(slot_idx >= 0 && slot_idx < TM_SLOTS_MAX);
    if (g_tm_anim_root_hash[slot_idx] != 0) {
        for (i32 i = 0; i < TM_ANIM_CAP; ++i) {
            g_tm_anim[slot_idx][i].path_hash = 0;
        }
    }
    g_tm_anim_root_hash[slot_idx] = root_hash;
}

static void tm_anim_sync_targets(TreemapCache *tm, const ProjectView *v, i32 color_mode) {
    if (!tm || !v) return;
    i32 slot = tm->slot_index;
    FASTC_ASSERT(slot >= 0 && slot < TM_SLOTS_MAX);
    u64 root_hash = tm_hash_cstr(FNV1A_64_OFFSET, v->root);
    i32 mode_switched = (tm->anim_color_mode != color_mode);
    tm->anim_color_mode = color_mode;
    if (g_tm_anim_root_hash[slot] != root_hash) {
        tm_anim_reset_slot(slot, root_hash);
        mode_switched = 1;
    }
    i32 n = Min(v->tree_count, PROJECT_TREE_MAX);
    i32 active_count = 0;

    for (i32 i = 0; i < tm->tile_count; ++i) {
        const TreemapTile *t = &tm->tiles[i];
        i32 ni = t->node_index;
        if (ni < 0 || ni >= n) continue;
        const ProjectTreeNode *pn = &v->tree[ni];
        u64 ph = tm->node_path_hash[ni];
        if (!ph) continue;
        TreemapAnimEntry *entry = tm_anim_lookup(slot, ph, 1);
        if (!entry) continue;
        DrawColor target_srgb = pn->is_dir ? tm->tile_target_hdr[i] : tm->tile_target_fill[i];
        i32 dir_dirty = 0;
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

        i32 same_srgb = (target_srgb.r == entry->target_srgb.r &&
                         target_srgb.g == entry->target_srgb.g &&
                         target_srgb.b == entry->target_srgb.b);
        i32 was_clean = (entry->last_git_status == PROJECT_GIT_NONE);
        i32 now_dirty = (cur_status != PROJECT_GIT_NONE);
        i32 became_dirty = (was_clean && now_dirty);
        i32 became_clean = (!was_clean && !now_dirty);
        i32 was_committed = became_clean &&
                            (cur_commits > entry->last_git_commits ||
                             pn->git_last_commit > entry->last_git_last_commit);
        i32 content_changed = (!pn->is_dir && now_dirty && cur_edit_tok != entry->last_bytes);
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
            entry->target = tgt;
            entry->flash = 0.0f;
            entry->commit_seal = 1.0f;
            entry->speed = 5.0f;
            entry->active = 1;
            entry->just_started = 1;
        } else if (color_mode == COLOR_GIT_DIFF && became_clean) {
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
    i32 slot = tm->slot_index;
    FASTC_ASSERT(slot >= 0 && slot < TM_SLOTS_MAX);
    i32 n = Min(v->tree_count, PROJECT_TREE_MAX);
    f32 speed_mul = Clamp(0.25f, g_tm_opt.anim_speed > 0.0f ? g_tm_opt.anim_speed : 1.0f, 3.00f);
    f32 clamped_dt = Clamp(0.001f, raw_dt, 0.05f) * speed_mul;
    i32 next_count = 0;

    for (i32 k = 0; k < tm->anim_list_count; ++k) {
        i32 i = tm->anim_tile_indices[k];
        if (i < 0 || i >= tm->tile_count) continue;
        const TreemapTile *t = &tm->tiles[i];
        i32 ni = t->node_index;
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
            f32 p = entry->commit_seal;
            Oklab pearl = oklab_from_lch(0.84f, 0.022f, tm_deg_to_rad(172.0f));
            Oklab sage  = oklab_from_lch(0.56f, 0.082f, tm_deg_to_rad(156.0f));
            if (p > 0.65f) {
                f32 u = (1.0f - p) / 0.35f;
                f32 bell = 1.0f - (2.0f * u - 1.0f) * (2.0f * u - 1.0f);
                Oklab mid = oklab_mix_struct(entry->current, sage, u);
                disp = oklab_mix_struct(mid, pearl, bell * 0.72f);
            } else {
                f32 u = p / 0.65f;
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
            DrawColor c = oklab_to_srgb(disp, 255);
            if (pn->is_dir) tm->tile_hdr[i] = c;
            else tm->tile_fill[i] = c;
            tm->anim_tile_indices[next_count++] = i;
        }
    }

    tm->anim_list_count = next_count;
    tm->anim_active = (next_count > 0);
    if (tm->anim_active) g_tm_any_animating = 1;
}

static TreemapCache *tm_slot_for_pane(i32 pane_index) {
    pane_index = Clamp(0, pane_index, TM_INSTANCES_MAX - 1);
    if (!g_tm_slots_ready) {
        g_tm_slots_ready = 1;
        for (i32 index = 0; index < TM_SLOTS_MAX; ++index) {
            g_tm_slots[index].slot_index = index;
            g_tm_slots[index].owner_pane = -1;
        }
    }
    for (i32 index = 0; index < TM_SLOTS_MAX; ++index) {
        if (g_tm_slots[index].owner_pane == pane_index) return &g_tm_slots[index];
    }
    for (i32 index = 0; index < TM_SLOTS_MAX; ++index) {
        if (g_tm_slots[index].owner_pane < 0) {
            g_tm_slots[index].slot_index = index;
            g_tm_slots[index].owner_pane = pane_index;
            g_tm_slots[index].revision = 0;
            return &g_tm_slots[index];
        }
    }
    i32 slot = pane_index % TM_SLOTS_MAX;
    g_tm_slots[slot].slot_index = slot;
    g_tm_slots[slot].owner_pane = pane_index;
    g_tm_slots[slot].revision = 0;
    return &g_tm_slots[slot];
}

static void tm_release_slots_by_mask(u32 active_mask) {
    if (!g_tm_slots_ready) return;
    for (i32 index = 0; index < TM_SLOTS_MAX; ++index) {
        i32 owner = g_tm_slots[index].owner_pane;
        if (owner >= 0 && (owner >= TM_INSTANCES_MAX || ((active_mask & (1u << (u32)owner)) == 0))) {
            g_tm_slots[index].owner_pane = -1;
            g_tm_slots[index].revision = 0;
        }
    }
}

static void tm_widget_key(char out[64], i32 is_primary, i32 pane_index, const char *base) {
    if (is_primary) cstr_fmt(out, 64, "%s", base);
    else cstr_fmt(out, 64, "p%d_%s", pane_index, base);
}

static void tm_filetype_key(const char *name, char out[24]) {
    out[0] = '\0';
    if (!name || !*name) return;
    i32 len = (i32)cstring8_length(name);
    i32 dot = -1;
    for (i32 i = len - 1; i >= 0; --i) {
        if (name[i] == '.') {
            dot = i;
            break;
        }
    }
    const char *src = (dot >= 0) ? (name + dot) : name;
    i32 j = 0;
    while (src[j] && j < 23) {
        char c = src[j];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        out[j++] = c;
    }
    out[j] = '\0';
}

static f32 tm_stable_hue_deg(const char *key) {
    u64 h = hash64_u64(fnv1a_cstr(FNV1A_64_OFFSET, key));
    return (f32)(h % 36000ULL) * 0.01f;
}

static f32 tm_dir_hue_rad(i32 group_rank, i32 sub_depth) {
    f32 base_deg = 235.0f + (f32)group_rank * 137.508f + (f32)Min(sub_depth, 4) * 14.0f;
    return tm_deg_to_rad(base_deg);
}

static void treemap_init_ramp4(DrawColor out[TREEMAP_COLOR_LUT_SIZE],
                               const Oklab stops[4], f32 s1, f32 s2) {
    for (i32 index = 0; index < TREEMAP_COLOR_LUT_SIZE; ++index) {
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
    if (ui_theme()->is_light) {
        Oklab stops[4] = {
            oklab_from_lch(0.91f, 0.008f, tm_deg_to_rad(85.0f)),
            oklab_from_lch(0.86f, 0.062f, tm_deg_to_rad(225.0f)),
            oklab_from_lch(0.82f, 0.115f, tm_deg_to_rad(74.0f)),
            oklab_from_lch(0.74f, 0.155f, tm_deg_to_rad(32.0f)),
        };
        treemap_init_ramp4(g_tm_palettes.heat_ramp, stops, 0.33f, 0.68f);
        return;
    }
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
    if (ui_theme()->is_light) {
        Oklab stops[4] = {
            oklab_from_lch(0.91f, 0.008f, tm_deg_to_rad(85.0f)),
            oklab_from_lch(0.87f, 0.045f, tm_deg_to_rad(238.0f)),
            oklab_from_lch(0.83f, 0.085f, tm_deg_to_rad(194.0f)),
            oklab_from_lch(0.77f, 0.120f, tm_deg_to_rad(158.0f)),
        };
        treemap_init_ramp4(g_tm_palettes.recency_ramp, stops, 0.34f, 0.68f);
        return;
    }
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
    if (ui_theme()->is_light) {
        Oklab stops[4] = {
            oklab_from_lch(0.91f, 0.008f, tm_deg_to_rad(85.0f)),
            oklab_from_lch(0.86f, 0.062f, tm_deg_to_rad(222.0f)),
            oklab_from_lch(0.81f, 0.115f, tm_deg_to_rad(315.0f)),
            oklab_from_lch(0.74f, 0.150f, tm_deg_to_rad(15.0f)),
        };
        treemap_init_ramp4(g_tm_palettes.coupling_ramp, stops, 0.33f, 0.68f);
        return;
    }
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
    if (ui_theme()->is_light) {
        Oklab stops[4] = {
            oklab_from_lch(0.86f, 0.090f, tm_deg_to_rad(84.0f)),
            oklab_from_lch(0.82f, 0.125f, tm_deg_to_rad(62.0f)),
            oklab_from_lch(0.78f, 0.150f, tm_deg_to_rad(38.0f)),
            oklab_from_lch(0.73f, 0.165f, tm_deg_to_rad(24.0f)),
        };
        treemap_init_ramp4(g_tm_palettes.lint_ramp, stops, 0.33f, 0.68f);
        return;
    }
    Oklab lint_stops[4] = {
        oklab_from_lch(0.50f, 0.115f, tm_deg_to_rad(84.0f)),
        oklab_from_lch(0.57f, 0.150f, tm_deg_to_rad(62.0f)),
        oklab_from_lch(0.56f, 0.180f, tm_deg_to_rad(38.0f)),
        oklab_from_lch(0.52f, 0.195f, tm_deg_to_rad(24.0f)),
    };
    treemap_init_ramp4(g_tm_palettes.lint_ramp, lint_stops, 0.33f, 0.68f);
}

static void treemap_init_palettes(void) {
    UIThemeId tid = ui_theme_active_id();
    if (g_tm_palettes.initialized && g_tm_palettes.theme_id == (i32)tid) return;
    MemoryZero(&g_tm_palettes, sizeof(g_tm_palettes));
    g_tm_palettes.initialized = 1;
    g_tm_palettes.theme_id = (i32)tid;

    if (ui_theme()->is_light) {
        g_tm_palettes.git_diff_colors[PROJECT_GIT_NONE]      = oklch_to_srgb(0.915f, 0.008f, tm_deg_to_rad(85.0f), 255);
        g_tm_palettes.git_diff_colors[PROJECT_GIT_MODIFIED]  = oklch_to_srgb(0.820f, 0.115f, tm_deg_to_rad(76.0f), 255);
        g_tm_palettes.git_diff_colors[PROJECT_GIT_ADDED]     = oklch_to_srgb(0.830f, 0.105f, tm_deg_to_rad(152.0f), 255);
        g_tm_palettes.git_diff_colors[PROJECT_GIT_UNTRACKED] = oklch_to_srgb(0.840f, 0.095f, tm_deg_to_rad(226.0f), 255);
        g_tm_palettes.git_diff_colors[PROJECT_GIT_CONFLICT]  = oklch_to_srgb(0.790f, 0.145f, tm_deg_to_rad(28.0f), 255);

        g_tm_palettes.lint_unchecked = oklch_to_srgb(0.920f, 0.006f, tm_deg_to_rad(85.0f), 255);
        g_tm_palettes.lint_clean     = oklch_to_srgb(0.870f, 0.052f, tm_deg_to_rad(178.0f), 255);
        g_tm_palettes.lint_excluded  = oklch_to_srgb(0.885f, 0.008f, tm_deg_to_rad(245.0f), 255);
        g_tm_palettes.lint_accepted  = oklch_to_srgb(0.855f, 0.012f, tm_deg_to_rad(245.0f), 255);
        for (i32 depth = 0; depth < 6; ++depth) {
            f32 d = (f32)depth;
            g_tm_palettes.dir_neutral_body[depth]   = oklch_to_srgb(0.948f - d * 0.020f, 0.008f, tm_deg_to_rad(85.0f), 255);
            g_tm_palettes.dir_neutral_hdr[depth]    = oklch_to_srgb(0.895f - d * 0.018f, 0.012f, tm_deg_to_rad(85.0f), 255);
            g_tm_palettes.dir_neutral_border[depth] = oklch_to_srgb(0.755f - d * 0.020f, 0.014f, tm_deg_to_rad(85.0f), 255);
        }
        return;
    }

    f32 dark_base = (tid == UI_THEME_HIGH_CONTRAST) ? 0.09f : (tid == UI_THEME_MIDNIGHT ? 0.13f : 0.22f);
    f32 dark_hdr  = (tid == UI_THEME_HIGH_CONTRAST) ? 0.17f : (tid == UI_THEME_MIDNIGHT ? 0.21f : 0.30f);
    f32 dark_bdr  = (tid == UI_THEME_HIGH_CONTRAST) ? 0.62f : (tid == UI_THEME_MIDNIGHT ? 0.36f : 0.45f);
    f32 none_l    = (tid == UI_THEME_HIGH_CONTRAST) ? 0.18f : (tid == UI_THEME_MIDNIGHT ? 0.22f : 0.30f);

    g_tm_palettes.git_diff_colors[PROJECT_GIT_NONE]      = oklch_to_srgb(none_l, 0.014f, tm_deg_to_rad(250.0f), 255);
    g_tm_palettes.git_diff_colors[PROJECT_GIT_MODIFIED]  = oklch_to_srgb(0.56f, 0.145f, tm_deg_to_rad(76.0f), 255);
    g_tm_palettes.git_diff_colors[PROJECT_GIT_ADDED]     = oklch_to_srgb(0.54f, 0.135f, tm_deg_to_rad(152.0f), 255);
    g_tm_palettes.git_diff_colors[PROJECT_GIT_UNTRACKED] = oklch_to_srgb(0.52f, 0.115f, tm_deg_to_rad(226.0f), 255);
    g_tm_palettes.git_diff_colors[PROJECT_GIT_CONFLICT]  = oklch_to_srgb(0.54f, 0.175f, tm_deg_to_rad(28.0f), 255);

    g_tm_palettes.lint_unchecked = oklch_to_srgb(none_l + 0.05f, 0.005f, tm_deg_to_rad(245.0f), 255);
    g_tm_palettes.lint_clean     = oklch_to_srgb(0.44f, 0.048f, tm_deg_to_rad(178.0f), 255);
    g_tm_palettes.lint_excluded  = oklch_to_srgb(0.43f, 0.004f, tm_deg_to_rad(245.0f), 255);
    g_tm_palettes.lint_accepted  = oklch_to_srgb(0.51f, 0.006f, tm_deg_to_rad(245.0f), 255);
    for (i32 depth = 0; depth < 6; ++depth) {
        f32 d = (f32)depth;
        g_tm_palettes.dir_neutral_body[depth]   = oklch_to_srgb(dark_base + d * 0.024f, 0.014f, tm_deg_to_rad(255.0f), 255);
        g_tm_palettes.dir_neutral_hdr[depth]    = oklch_to_srgb(dark_hdr + d * 0.022f, 0.022f, tm_deg_to_rad(250.0f), 255);
        g_tm_palettes.dir_neutral_border[depth] = oklch_to_srgb(dark_bdr + d * 0.018f, 0.030f, tm_deg_to_rad(248.0f), 255);
    }
}

static u64 tm_compute_hue_rules_hash(const ProjectView *v) {
    if (!v) return 1ULL;
    i32 rcnt = Clamp(0, v->hue_rule_count, PROJECT_HUE_RULES_MAX);
    u64 h = fnv1a_bytes(FNV1A_64_OFFSET, &rcnt, sizeof(rcnt));
    if (rcnt > 0) {
        h = fnv1a_bytes(h, v->hue_rules, (usize)rcnt * sizeof(v->hue_rules[0]));
    }
    return h ? h : 1ULL;
}

static void tm_format_lint_summary(const ProjectTreeNode *n, char *out, i32 cap) {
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
    i32 parts = 0;
    for (i32 r = 0; r < PROJECT_LINT_RULE_COUNT; ++r) {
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

static void tm_effective_diff_counts(const ProjectView *v, i32 node_idx,
                                     u32 *out_added, u32 *out_deleted, u32 *out_max_total) {
    u32 add = 0;
    u32 del = 0;
    u32 max_tot = v ? v->git_max_diff_lines : 0u;
    if (v && node_idx >= 0 && node_idx < v->tree_count) {
        add = v->tree[node_idx].git_lines_added;
        del = v->tree[node_idx].git_lines_deleted;
    }
    if (g_tm_sim.active) {
        i32 slot = tm_sim_find_slot(node_idx);
        if (slot >= 0 && g_tm_sim.git_status[slot] != PROJECT_GIT_NONE) {
            u32 edits = g_tm_sim.extra_edits[slot] ? g_tm_sim.extra_edits[slot] : 1u;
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

static DrawColor tm_repeat_color(const ProjectTreeNode *n) {
    if (!n->repeat_kind) return TM_SUNKEN_BG;
    treemap_ensure_coupling_ramp();
    i32 bucket = (i32)(tm_repeat_fraction(n) * (TREEMAP_COLOR_LUT_SIZE - 1) + 0.5f);
    return g_tm_palettes.coupling_ramp[bucket];
}

static DrawColor tm_file_base_color(const TreemapCache *tm, const ProjectView *v, const ProjectTreeNode *n,
                                    const char *name, i32 node_idx, i32 color_mode) {
    treemap_init_palettes();
    f32 cboost = g_tm_opt.chroma_boost > 0.0f ? g_tm_opt.chroma_boost : 1.0f;

    if (color_mode == COLOR_ACTIVITY_HEAT) {
        treemap_ensure_heat_ramp();
        if (!v || !v->git_available || v->git_max_commits == 0 || n->git_commits == 0) {
            return g_tm_palettes.heat_ramp[0];
        }
        f32 ratio = oklab__log2f(1.0f + (f32)n->git_commits) /
                    oklab__log2f(1.0f + (f32)v->git_max_commits);
        i32 bucket = Clamp(1, (i32)(Clamp(0.0f, ratio, 1.0f) * (f32)(TREEMAP_COLOR_LUT_SIZE - 1) + 0.5f),
                           TREEMAP_COLOR_LUT_SIZE - 1);
        DrawColor c = g_tm_palettes.heat_ramp[bucket];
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
        u32 age_seconds = v->git_now > n->git_last_commit ? (v->git_now - n->git_last_commit) : 0;
        f32 age_hours = (f32)age_seconds * (1.0f / 3600.0f);
        f32 freshness = 1.0f - (oklab__log2f(1.0f + age_hours) / oklab__log2f(1.0f + 24.0f * 365.0f));
        i32 bucket = Clamp(0, (i32)(Clamp(0.0f, freshness, 1.0f) * (f32)(TREEMAP_COLOR_LUT_SIZE - 1) + 0.5f),
                           TREEMAP_COLOR_LUT_SIZE - 1);
        DrawColor c = g_tm_palettes.recency_ramp[bucket];
        return (cboost != 1.0f) ? oklab_adjust(c, 0.0f, cboost) : c;
    }

    if (color_mode == COLOR_GIT_DIFF) {
        if (!tm_effective_git_available(v)) return g_tm_palettes.git_diff_colors[PROJECT_GIT_NONE];
        i32 status = Clamp(0, (i32)tm_effective_file_status(v, node_idx), PROJECT_GIT_CONFLICT);
        if (status == PROJECT_GIT_MODIFIED) {
            u32 add = 0;
            u32 del = 0;
            u32 max_tot = 0;
            tm_effective_diff_counts(v, node_idx, &add, &del, &max_tot);
            u32 total = add + del;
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
            u32 add = 0;
            u32 del = 0;
            u32 max_tot = 0;
            tm_effective_diff_counts(v, node_idx, &add, &del, &max_tot);
            u32 total = add + del;
            f32 mag_t = (total > 0 && max_tot > 0)
                        ? (oklab__log2f(1.0f + (f32)total) / Max(0.001f, oklab__log2f(1.0f + (f32)max_tot)))
                        : 0.45f;
            f32 hue = (status == PROJECT_GIT_ADDED) ? 152.0f : 224.0f;
            b32 is_light = ui_theme()->is_light;
            f32 L = is_light ? Clamp(0.74f, 0.87f - 0.11f * mag_t, 0.88f)
                             : Clamp(0.42f, 0.45f + 0.14f * mag_t, 0.64f);
            f32 C = is_light ? Clamp(0.055f, (0.075f + 0.055f * mag_t) * cboost, 0.16f)
                             : Clamp(0.065f, (0.095f + 0.060f * mag_t) * cboost, 0.19f);
            return oklch_to_srgb(L, C, tm_deg_to_rad(hue), 255);
        }
        DrawColor c = g_tm_palettes.git_diff_colors[status];
        return (status != PROJECT_GIT_NONE && cboost != 1.0f) ? oklab_adjust(c, 0.0f, cboost) : c;
    }

    if (color_mode == COLOR_REPETITION) return tm_repeat_color(n);

    if (color_mode == COLOR_COUPLING) {
        treemap_ensure_coupling_ramp();
        u32 max_score = v ? (v->max_fan_in * 2u + v->max_fan_out) : 0u;
        u32 score = (u32)n->fan_in * 2u + (u32)n->fan_out;
        if (max_score == 0u || score == 0u) return g_tm_palettes.coupling_ramp[0];
        f32 ratio = oklab__log2f(1.0f + (f32)score) / oklab__log2f(1.0f + (f32)max_score);
        i32 bucket = Clamp(1, (i32)(Clamp(0.0f, ratio, 1.0f) * (f32)(TREEMAP_COLOR_LUT_SIZE - 1) + 0.5f),
                           TREEMAP_COLOR_LUT_SIZE - 1);
        DrawColor c = g_tm_palettes.coupling_ramp[bucket];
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
        u32 max_v = (v && v->lint_max_file > 0) ? v->lint_max_file : 1u;
        u32 scale_max = Max(max_v, 24u);
        f32 ratio = oklab__log2f(1.0f + (f32)n->lint_total) / oklab__log2f(1.0f + (f32)scale_max);
        i32 bucket = Clamp(0, (i32)(Clamp(0.0f, ratio, 1.0f) * (f32)(TREEMAP_COLOR_LUT_SIZE - 1) + 0.5f),
                           TREEMAP_COLOR_LUT_SIZE - 1);
        DrawColor c = g_tm_palettes.lint_ramp[bucket];
        return (cboost != 1.0f) ? oklab_adjust(c, 0.0f, cboost) : c;
    }

    if (color_mode == COLOR_DIRECTORY) {
        i32 rank = (tm && node_idx >= 0 && node_idx < PROJECT_TREE_MAX) ? tm->dir_group_rank[node_idx] : -1;
        i32 sdep = (tm && node_idx >= 0 && node_idx < PROJECT_TREE_MAX) ? tm->dir_sub_depth[node_idx] : 0;
        if (rank < 0) {
            return ui_theme()->is_light
                ? oklch_to_srgb(0.88f, 0.022f, tm_deg_to_rad(252.0f), 255)
                : oklch_to_srgb(0.45f, 0.032f, tm_deg_to_rad(252.0f), 255);
        }
        i32 clamped_depth = Min(sdep, 4);
        u32 cache_key = ((u32)(rank + 1) << 4) | ((u32)clamped_depth << 1) | (u32)(n->is_binary != 0);
        u32 cache_slot = (cache_key * 2654435761u) & (TREEMAP_COLOR_CACHE_CAP - 1);
        if (g_tm_opt_palette_hash == g_tm_opt_hash &&
            g_tm_palettes.directory_color_cache[cache_slot].valid &&
            g_tm_palettes.directory_color_cache[cache_slot].key == cache_key) {
            return g_tm_palettes.directory_color_cache[cache_slot].color;
        }
        b32 is_light = ui_theme()->is_light;
        f32 hue = tm_dir_hue_rad(rank, clamped_depth);
        f32 L = is_light ? Clamp(0.77f, 0.86f - (f32)clamped_depth * 0.018f, 0.89f)
                         : Clamp(0.38f, 0.48f - (f32)clamped_depth * 0.018f, 0.54f);
        f32 C = is_light ? Clamp(0.025f, (n->is_binary ? 0.038f : 0.082f) * cboost, 0.15f)
                         : Clamp(0.03f, (n->is_binary ? 0.055f : 0.112f) * cboost, 0.21f);
        DrawColor color = oklch_to_srgb(L, C, hue, 255);
        g_tm_palettes.directory_color_cache[cache_slot] = (DirectoryColorSlot){
            .key = cache_key, .valid = 1, .color = color
        };
        return color;
    }

    char key[24];
    tm_filetype_key(name, key);
    const char *lookup_key = key[0] ? key : name;
    b32 is_light = ui_theme()->is_light;
    if (g_tm_opt.hue_preview_active && g_tm_opt.hue_preview_ext[0] &&
        cstr_match(lookup_key, g_tm_opt.hue_preview_ext)) {
        f32 L = is_light ? (n->is_binary ? 0.87f : 0.835f) : (n->is_binary ? 0.41f : 0.475f);
        f32 C = is_light ? Clamp(0.035f, 0.084f * cboost, 0.15f) : Clamp(0.04f, 0.112f * cboost, 0.21f);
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

    DrawColor resolved;
    i32 matched = 0;
    if (v && key[0]) {
        i32 rcnt = Clamp(0, v->hue_rule_count, PROJECT_HUE_RULES_MAX);
        for (i32 i = 0; i < rcnt; ++i) {
            if (cstr_match(key, v->hue_rules[i].ext)) {
                f32 hue_deg = v->hue_rules[i].hue_deg;
                f32 base_c  = v->hue_rules[i].chroma > 0.0f ? v->hue_rules[i].chroma : 0.105f;
                f32 chroma  = is_light ? Clamp(0.030f, base_c * 0.76f * cboost, 0.15f)
                                       : Clamp(0.04f, base_c * cboost, 0.21f);
                f32 L       = is_light ? (n->is_binary ? 0.875f : 0.835f)
                                       : (n->is_binary ? 0.41f : 0.475f);
                resolved = oklch_to_srgb(L, chroma, tm_deg_to_rad(hue_deg), 255);
                matched = 1;
                break;
            }
        }
    }
    if (!matched) {
        f32 stable_deg = tm_stable_hue_deg(lookup_key);
        if (is_light) {
            resolved = n->is_binary
                       ? oklch_to_srgb(0.885f, Clamp(0.015f, 0.025f * cboost, 0.07f), tm_deg_to_rad(stable_deg), 255)
                       : oklch_to_srgb(0.838f, Clamp(0.032f, 0.078f * cboost, 0.145f), tm_deg_to_rad(stable_deg), 255);
        } else {
            resolved = n->is_binary
                       ? oklch_to_srgb(0.37f, Clamp(0.02f, 0.032f * cboost, 0.10f), tm_deg_to_rad(stable_deg), 255)
                       : oklch_to_srgb(0.475f, Clamp(0.04f, 0.102f * cboost, 0.20f), tm_deg_to_rad(stable_deg), 255);
        }
    }
    g_tm_palettes.filetype_color_cache[cache_slot] = (FileTypeColorSlot){
        .key_hash = key_hash, .revision = rules_sig, .color = resolved
    };
    return resolved;
}

static void tm_dir_wrapper_colors(const TreemapCache *tm, const ProjectView *v, i32 node_idx, i32 depth,
                                  i32 color_mode, i32 is_hov,
                                  DrawColor *out_body, DrawColor *out_hdr, DrawColor *out_border) {
    treemap_init_palettes();
    b32 is_light = ui_theme()->is_light;
    DrawColor body;
    DrawColor hdr;
    DrawColor border;
    if (color_mode == COLOR_DIRECTORY) {
        i32 rank = (tm && node_idx >= 0 && node_idx < PROJECT_TREE_MAX) ? tm->dir_group_rank[node_idx] : 0;
        i32 sdep = (tm && node_idx >= 0 && node_idx < PROJECT_TREE_MAX) ? tm->dir_sub_depth[node_idx] : 0;
        if (rank < 0) rank = 0;
        f32 hue = tm_dir_hue_rad(rank, sdep);
        f32 d = (f32)Min(depth, 5);
        if (is_light) {
            body   = oklch_to_srgb(0.945f - d * 0.018f, 0.022f, hue, 255);
            hdr    = oklch_to_srgb(0.892f - d * 0.016f, 0.044f, hue, 255);
            border = oklch_to_srgb(0.735f - d * 0.018f, 0.062f, hue, 255);
        } else {
            body   = oklch_to_srgb(0.24f + d * 0.022f, 0.036f, hue, 255);
            hdr    = oklch_to_srgb(0.32f + d * 0.020f, 0.068f, hue, 255);
            border = oklch_to_srgb(0.48f + d * 0.015f, 0.088f, hue, 255);
        }
    } else if (color_mode == COLOR_REPETITION && v && node_idx >= 0 && node_idx < v->tree_count) {
        i32 dep = Clamp(0, depth, 5);
        hdr = tm_repeat_color(&v->tree[node_idx]);
        body = oklab_lerp(g_tm_palettes.dir_neutral_body[dep], hdr, 0.2f);
        border = g_tm_palettes.dir_neutral_border[dep];
    } else if (color_mode == COLOR_GIT_DIFF && tm_effective_git_available(v) &&
               node_idx >= 0 && node_idx < v->tree_count) {
        i32 dir_dirty = 0;
        u8 dir_status = PROJECT_GIT_NONE;
        tm_effective_dir_git(v, node_idx, &dir_dirty, &dir_status, NULL);
        if (dir_dirty > 0) {
            i32 dep = Clamp(0, depth, 5);
            i32 status = Clamp(0, (i32)dir_status, PROJECT_GIT_CONFLICT);
            if (!g_tm_palettes.dir_git_ready[dep][status]) {
                DrawColor accent = g_tm_palettes.git_diff_colors[status];
                g_tm_palettes.dir_git_body[dep][status] =
                    oklab_lerp(g_tm_palettes.dir_neutral_body[dep], accent, is_light ? 0.22f : 0.14f);
                g_tm_palettes.dir_git_hdr[dep][status] =
                    oklab_lerp(g_tm_palettes.dir_neutral_hdr[dep], accent, is_light ? 0.42f : 0.34f);
                g_tm_palettes.dir_git_border[dep][status] =
                    oklab_lerp(g_tm_palettes.dir_neutral_border[dep], accent, is_light ? 0.58f : 0.55f);
                g_tm_palettes.dir_git_ready[dep][status] = 1;
            }
            body   = g_tm_palettes.dir_git_body[dep][status];
            hdr    = g_tm_palettes.dir_git_hdr[dep][status];
            border = g_tm_palettes.dir_git_border[dep][status];
        } else {
            i32 dep = Clamp(0, depth, 5);
            body   = g_tm_palettes.dir_neutral_body[dep];
            hdr    = g_tm_palettes.dir_neutral_hdr[dep];
            border = g_tm_palettes.dir_neutral_border[dep];
        }
    } else if (color_mode == COLOR_LINT_HEAT && v && node_idx >= 0 && node_idx < v->tree_count &&
               v->tree[node_idx].lint_total > 0) {
        treemap_ensure_lint_ramp();
        i32 dep = Clamp(0, depth, 5);
        u32 max_v = v->lint_max_file > 0 ? v->lint_max_file : 1u;
        u32 scale_max = Max(max_v, 24u);
        f32 ratio = oklab__log2f(1.0f + (f32)v->tree[node_idx].lint_total) / oklab__log2f(1.0f + (f32)(scale_max * 2u));
        i32 bucket = Clamp(0, (i32)(Clamp(0.0f, ratio, 1.0f) * (f32)(TREEMAP_COLOR_LUT_SIZE - 1) + 0.5f),
                           TREEMAP_COLOR_LUT_SIZE - 1);
        DrawColor accent = g_tm_palettes.lint_ramp[bucket];
        body   = oklab_lerp(g_tm_palettes.dir_neutral_body[dep], accent, is_light ? 0.22f : 0.14f);
        hdr    = oklab_lerp(g_tm_palettes.dir_neutral_hdr[dep], accent, is_light ? 0.42f : 0.34f);
        border = oklab_lerp(g_tm_palettes.dir_neutral_border[dep], accent, is_light ? 0.58f : 0.55f);
    } else if (color_mode == COLOR_LINT_HEAT && v && node_idx >= 0 && node_idx < v->tree_count &&
               v->tree[node_idx].lint_checked == PROJECT_LINT_STATUS_EXCLUDED) {
        i32 dep = Clamp(0, depth, 5);
        if (!g_tm_palettes.dir_lint_excl_ready[dep]) {
            f32 d = (f32)dep;
            if (is_light) {
                g_tm_palettes.dir_lint_excl_body[dep]   = oklch_to_srgb(0.925f - d * 0.016f, 0.006f, tm_deg_to_rad(245.0f), 255);
                g_tm_palettes.dir_lint_excl_hdr[dep]    = oklch_to_srgb(0.875f - d * 0.015f, 0.008f, tm_deg_to_rad(245.0f), 255);
                g_tm_palettes.dir_lint_excl_border[dep] = oklch_to_srgb(0.745f - d * 0.015f, 0.010f, tm_deg_to_rad(245.0f), 255);
            } else {
                g_tm_palettes.dir_lint_excl_body[dep]   = oklch_to_srgb(0.28f + d * 0.020f, 0.004f, tm_deg_to_rad(245.0f), 255);
                g_tm_palettes.dir_lint_excl_hdr[dep]    = oklch_to_srgb(0.36f + d * 0.018f, 0.005f, tm_deg_to_rad(245.0f), 255);
                g_tm_palettes.dir_lint_excl_border[dep] = oklch_to_srgb(0.50f + d * 0.015f, 0.006f, tm_deg_to_rad(245.0f), 255);
            }
            g_tm_palettes.dir_lint_excl_ready[dep] = 1;
        }
        body   = g_tm_palettes.dir_lint_excl_body[dep];
        hdr    = g_tm_palettes.dir_lint_excl_hdr[dep];
        border = g_tm_palettes.dir_lint_excl_border[dep];
    } else {
        i32 dep = Clamp(0, depth, 5);
        body   = g_tm_palettes.dir_neutral_body[dep];
        hdr    = g_tm_palettes.dir_neutral_hdr[dep];
        border = g_tm_palettes.dir_neutral_border[dep];
    }
    if (is_hov) {
        hdr    = oklab_adjust(hdr, is_light ? -0.055f : +0.08f, 1.25f);
        border = oklab_adjust(border, is_light ? -0.14f : +0.16f, 1.30f);
    }
    *out_body = body;
    *out_hdr = hdr;
    *out_border = border;
}

static i32 tm_is_hidden(const AppState *st, i32 node_idx) {
    i32 cnt = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
    for (i32 i = 0; i < cnt; ++i) {
        if (st->hidden_nodes[i] == node_idx) return 1;
    }
    return 0;
}

static i32 tm_hide_node_local(AppState *st, i32 pane_index, i32 node_idx) {
    if (node_idx <= 0 || node_idx == st->pane_zoom[pane_index]) return 0;
    if (tm_is_hidden(st, node_idx)) return 0;
    i32 cnt = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
    if (cnt >= TM_HIDDEN_MAX) return 0;
    st->hidden_nodes[cnt] = node_idx;
    st->hidden_count = cnt + 1;
    return 1;
}

static i32 tm_unhide_at_local(AppState *st, i32 slot) {
    i32 cnt = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
    if (slot < 0 || slot >= cnt) return 0;
    for (i32 i = slot + 1; i < cnt; ++i) st->hidden_nodes[i - 1] = st->hidden_nodes[i];
    st->hidden_count = cnt - 1;
    return 1;
}

static i32 tm_unhide_all_local(AppState *st) {
    if (st->hidden_count <= 0) return 0;
    st->hidden_count = 0;
    return 1;
}

static u64 tm_hidden_signature(const AppState *st) {
    i32 cnt = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
    u64 h = FNV1A_64_OFFSET ^ (u64)(u32)cnt;
    for (i32 i = 0; i < cnt; ++i) {
        h = (h ^ (u64)(u32)st->hidden_nodes[i]) * FNV1A_64_PRIME;
    }
    return h;
}

static void tm_assign_dir_groups(TreemapCache *tm, const ProjectView *v, i32 zoom) {
    i32 n = v->tree_count;
    if (n > PROJECT_TREE_MAX) n = PROJECT_TREE_MAX;
    for (i32 i = 0; i < n; ++i) {
        tm->dir_group_rank[i] = -1;
        tm->dir_sub_depth[i] = 0;
    }
    if (zoom < 0 || zoom >= n) return;

    i32 rank = 0;
    i32 head = 0;
    i32 tail = 0;
    for (i32 c = v->tree[zoom].first_child; c >= 0 && c < n; c = v->tree[c].next_sibling) {
        if (tm->hidden_mask[c]) continue;
        if (v->tree[c].is_dir) {
            tm->dir_group_rank[c] = rank++;
            tm->dir_sub_depth[c] = 0;
            if (tail < n) g_tm_scratch.visit_order[tail++] = c;
        }
    }
    while (head < tail) {
        i32 u = g_tm_scratch.visit_order[head++];
        i32 urank = tm->dir_group_rank[u];
        i32 udep = tm->dir_sub_depth[u];
        for (i32 c = v->tree[u].first_child; c >= 0 && c < n; c = v->tree[c].next_sibling) {
            if (tm->hidden_mask[c]) continue;
            tm->dir_group_rank[c] = urank;
            tm->dir_sub_depth[c] = v->tree[c].is_dir ? udep + 1 : udep;
            if (v->tree[c].is_dir && tail < n) g_tm_scratch.visit_order[tail++] = c;
        }
    }
}

static void tm_rebuild_layout(App *app, TreemapCache *tm, const ProjectView *v, const AppState *st,
                              i32 zoom, i32 metric, i32 color_mode,
                              i32 hide_wrappers, i32 hide_binaries,
                              i32 cx, i32 cy, i32 cw, i32 ch) {
    if (!v || v->tree_count <= 0 || cw <= 4 || ch <= 4) {
        tm->tile_count = 0;
        tm->file_count = 0;
        tm->root_total = 0.0;
        return;
    }
    if (zoom < 0 || zoom >= v->tree_count) zoom = 0;
    u64 hsig = tm_hidden_signature(st);
    f32 fpx = app->text.size;
    g_tm_opt_hash = tm_compute_opt_hash(&g_tm_opt);

    i32 geometry_dirty = (tm->view != v || tm->revision != v->tree_revision || tm->zoom != zoom ||
                          tm->metric != metric || tm->hide_binaries != hide_binaries ||
                          tm->hidden_sig != hsig);
    i32 layout_dirty = geometry_dirty || (tm->hide_wrappers != hide_wrappers ||
                       tm->canvas_x != cx || tm->canvas_y != cy ||
                       tm->canvas_w != cw || tm->canvas_h != ch);
    i32 color_dirty = layout_dirty || (tm->color_mode != color_mode || tm->font_px != fpx ||
                                       tm->sim_rev != g_tm_sim.sim_rev || tm->opt_hash != g_tm_opt_hash);
    if (!color_dirty) return;

    prof_begin("tm_rebuild_layout");
    treemap_init_palettes();
    i32 n = v->tree_count;
    if (n > PROJECT_TREE_MAX) n = PROJECT_TREE_MAX;

    if (tm->font_px != fpx || tm->view != v) {
        tm->font_px = fpx;
        const char *ell = "\xe2\x80\xa6";
        tm->ellipsis_w_reg  = ui_measure_text(app, FONT_REGULAR, ell, 3);
        tm->ellipsis_w_bold = ui_measure_text(app, FONT_BOLD, ell, 3);
        for (i32 i = 0; i < n; ++i) tm->node_name_w[i] = -1.0f;
    }

    if (geometry_dirty) {
        prof_begin("tm_data_colors");
        tm->view = v;
        tm->revision = v->tree_revision;
        tm->zoom = zoom;
        tm->metric = metric;
        tm->hide_binaries = hide_binaries;
        tm->hidden_sig = hsig;
        tm->hue_rules_hash = tm_compute_hue_rules_hash(v);

        for (i32 i = 0; i < n; ++i) tm->hidden_mask[i] = 0;
        i32 hcnt = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
        for (i32 i = 0; i < hcnt; ++i) {
            i32 hi = st->hidden_nodes[i];
            if (hi > 0 && hi < n && hi != zoom) tm->hidden_mask[hi] = 1;
        }

        tm_assign_dir_groups(tm, v, zoom);

        i32 need_hashes = (tm->path_hash_rev != v->tree_revision);
        if (need_hashes) tm->path_hash_rev = v->tree_revision;
        for (i32 i = 0; i < n; ++i) {
            const ProjectTreeNode *pn = &v->tree[i];
            if (need_hashes) {
                u64 prev_h = tm->node_path_hash[i];
                u64 parent_h = (i > 0 && pn->parent >= 0 && pn->parent < i)
                             ? tm->node_path_hash[pn->parent]
                             : FNV1A_64_OFFSET;
                u64 h = (parent_h ^ (u64)'/') * FNV1A_64_PRIME;
                const char *np = v->tree_names + pn->name_off;
                i32 nlen = (i32)pn->name_len;
                for (i32 k = 0; k < nlen; ++k) {
                    h = (h ^ (u64)(u8)np[k]) * FNV1A_64_PRIME;
                }
                u64 new_h = h ? h : 1ULL;
                tm->node_path_hash[i] = new_h;
                if (new_h != prev_h) tm->node_name_w[i] = -1.0f;
            }
            f64 w = 0.0;
            if (!pn->is_dir) {
                i32 allow_bin = (!hide_binaries && metric == METRIC_BYTES);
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

        i32 files = 0;
        i32 head = 0;
        i32 tail = 0;
        g_tm_scratch.visit_order[tail++] = zoom;
        while (head < tail) {
            i32 u = g_tm_scratch.visit_order[head++];
            const ProjectTreeNode *pn = &v->tree[u];
            tm->node_color_ready[u] = 0;
            if (!pn->is_dir && tm->nodes[u].self_weight > 0.0) {
                files++;
            }
            for (i32 c = pn->first_child; c >= 0 && c < n; c = v->tree[c].next_sibling) {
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

    i32 opt_changed = (tm->opt_hash != g_tm_opt_hash);
    if (opt_changed) {
        MemoryZero(g_tm_palettes.filetype_color_cache, sizeof(g_tm_palettes.filetype_color_cache));
        MemoryZero(g_tm_palettes.directory_color_cache, sizeof(g_tm_palettes.directory_color_cache));
        g_tm_opt_palette_hash = g_tm_opt_hash;
    }
    i32 color_or_sim_changed = (tm->color_mode != color_mode || tm->sim_rev != g_tm_sim.sim_rev || opt_changed);
    i32 recolor_only = !layout_dirty && color_or_sim_changed;
    tm->color_mode = color_mode;
    tm->sim_rev = g_tm_sim.sim_rev;
    tm->opt_hash = g_tm_opt_hash;
    if (opt_changed) tm->anim_color_mode = -1;

    prof_begin("tm_colors_labels");
    for (i32 i = 0; i < tm->tile_count; ++i) {
        const TreemapTile *t = &tm->tiles[i];
        i32 ni = t->node_index;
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
                i32 dep = (ni == zoom) ? 0 : tm->dir_sub_depth[ni] + 1;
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
                    i32 dir_dirty = 0;
                    if (color_mode == COLOR_GIT_DIFF && tm_effective_git_available(v)) {
                        tm_effective_dir_git(v, ni, &dir_dirty, NULL, NULL);
                    }
                    if (color_mode == COLOR_GIT_DIFF && dir_dirty > 0) {
                        sb_cstr(&hb, "  \xc2\xb7  ");
                        sb_u64(&hb, (u64)dir_dirty);
                        sb_cstr(&hb, " dirty");
                    } else if (color_mode == COLOR_REPETITION) {
                        sb_cstr(&hb, "  \xc2\xb7  ");
                        tm_repeat_counts(&hb, pn);
                    } else if (color_mode == COLOR_LINT_HEAT && pn->lint_total > 0) {
                        sb_cstr(&hb, "  \xc2\xb7  ");
                        sb_u64(&hb, (u64)pn->lint_total);
                        sb_cstr(&hb, " lint");
                    } else {
                        char mtxt[32];
                        tm_format_metric((u32)t->weight, metric, mtxt, (i32)sizeof(mtxt));
                        sb_cstr(&hb, "  \xc2\xb7  ");
                        sb_cstr(&hb, mtxt);
                    }
                }
                ui_fit_ellipsis(app, FONT_BOLD, full_hdr,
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
                    i32 nlen = (i32)pn->name_len;
                    if (tm->node_name_w[ni] < 0.0f) {
                        tm->node_name_w[ni] = (app->host && app->host->measure_text)
                                            ? app->host->measure_text(FONT_REGULAR, fpx, name, nlen)
                                            : (f32)nlen * fpx * 0.55f;
                    }
                    f32 max_lw = w - 10.0f;
                    if (tm->node_name_w[ni] <= max_lw + 0.5f && nlen < (i32)sizeof(tm->tile_label[i])) {
                        MemoryCopy(tm->tile_label[i], name, (usize)nlen);
                        tm->tile_label[i][nlen] = '\0';
                    } else {
                        ui_fit_ellipsis(app, FONT_REGULAR, name,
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
                                        tm->tile_sub[i], (i32)sizeof(tm->tile_sub[i]));
                } else if (color_mode == COLOR_GIT_DIFF && tm_effective_git_available(v) &&
                           tm_effective_file_status(v, ni) != PROJECT_GIT_NONE) {
                    u32 dadd = 0;
                    u32 ddel = 0;
                    u32 dmax = 0;
                    tm_effective_diff_counts(v, ni, &dadd, &ddel, &dmax);
                    if (dadd > 0 || ddel > 0) {
                        sb_char(&sb, '+');
                        sb_u64(&sb, (u64)dadd);
                        sb_cstr(&sb, " / -");
                        sb_u64(&sb, (u64)ddel);
                    } else {
                        sb_cstr(&sb, git_status_label(tm_effective_file_status(v, ni)));
                    }
                } else if (color_mode == COLOR_REPETITION) {
                    tm_repeat_counts(&sb, pn);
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
                    tm_format_metric((u32)t->weight, metric, mtxt, (i32)sizeof(mtxt));
                    i32 pct = (tm->root_total > 0.0) ? (i32)((t->weight * 100.0 / tm->root_total) + 0.5) : 0;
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

static i32 tm_hit_test(const TreemapCache *tm, f32 mx, f32 my, i32 *out_header_hit) {
    if (out_header_hit) *out_header_hit = 0;
    for (i32 i = tm->tile_count - 1; i >= 0; --i) {
        const TreemapTile *t = &tm->tiles[i];
        if (mx >= t->x && mx < t->x + t->w && my >= t->y && my < t->y + t->h) {
            if (t->is_dir && t->header_h > 0.0f && my < t->y + t->header_h && out_header_hit)
                *out_header_hit = 1;
            return i;
        }
    }
    return -1;
}

static f32 tm_find_pulse_wave(f32 t) {
    /* Smooth 0..1 periodic wave without libm sinf/cosf. */
    i32 k = (i32)t;
    f32 frac = t - (f32)k;
    if (frac < 0.0f) frac += 1.0f;
    f32 tri = frac < 0.5f ? (frac * 2.0f) : ((1.0f - frac) * 2.0f);
    return tri * tri * (3.0f - 2.0f * tri);
}

static i32 tm_ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c;
}

static i32 tm_find_substr_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return 0;
    for (i32 i = 0; hay[i]; ++i) {
        i32 j = 0;
        while (needle[j] && hay[i + j] && tm_ascii_lower(hay[i + j]) == tm_ascii_lower(needle[j])) {
            j++;
        }
        if (!needle[j]) return 1;
    }
    return 0;
}

static void tm_find_eval_tiles(const TreemapCache *tm, const ProjectView *v) {
    g_tm_find.match_count = 0;
    g_tm_find.single_node = -1;
    if (!tm || !v || !g_tm_find.active || g_tm_find.pane_index != tm->owner_pane || !g_tm_find.query[0]) {
        return;
    }
    i32 n = Min(tm->tile_count, TREEMAP_TILE_CAP);
    for (i32 i = 0; i < n; ++i) {
        g_tm_find_tile_match[i] = 0;
        i32 ni = tm->tiles[i].node_index;
        if (ni < 0 || ni >= v->tree_count) continue;
        const char *name = tm_node_name(v, ni);
        i32 matched = tm_find_substr_ci(name, g_tm_find.query);
        if (!matched) {
            char rel[512];
            if (tm_relpath(v, ni, rel, (i32)sizeof rel) > 0) {
                matched = tm_find_substr_ci(rel, g_tm_find.query);
            }
        }
        if (matched) {
            g_tm_find_tile_match[i] = 1;
            g_tm_find.match_count++;
            if (g_tm_find.match_count == 1) g_tm_find.single_node = ni;
            else g_tm_find.single_node = -1;
        }
    }
}

static void tm_custom_draw(App *app, DrawRect bounds, void *data) {
    prof_begin("tm_custom_draw");
    TreemapCache *tm = (TreemapCache *)data;
    if (!tm || !tm->view) {
        prof_end();
        return;
    }
    const ProjectView *v = tm->view;

    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, TM_SUNKEN_BG);

    if (tm->tile_count == 0) {
        const char *mname = TM_UI_METRIC_LABELS[tm_metric_to_ui(tm->metric)];
        if (v->tree_scanning) {
            app_text(app, (f32)(bounds.x + 14), (f32)(bounds.y + 16), bounds,
                     TM_MUTED_FG, 0, "Scanning file metrics in parallel\xe2\x80\xa6");
        } else {
            app_text(app, (f32)(bounds.x + 14), (f32)(bounds.y + 16), bounds,
                     TM_MUTED_FG, 0, "No visible files with %s > 0 in this folder", mname);
        }
        prof_end();
        return;
    }

    i32 find_highlighting = (g_tm_find.active && g_tm_find.pane_index == tm->owner_pane &&
                             g_tm_find.query[0] != '\0');
    f32 pulse = find_highlighting ? tm_find_pulse_wave(g_tm_find.pulse_t) : 0.0f;

    for (i32 i = 0; i < tm->tile_count; ++i) {
        const TreemapTile *t = &tm->tiles[i];
        if (t->node_index < 0 || t->node_index >= v->tree_count) continue;
        const ProjectTreeNode *pn = &v->tree[t->node_index];

        f32 x = t->x;
        f32 y = t->y;
        f32 w = t->w > 2.0f ? t->w - 1.0f : t->w;
        f32 h = t->h > 2.0f ? t->h - 1.0f : t->h;
        if (w < 1.0f || h < 1.0f) continue;

        i32 is_hov = (t->node_index == tm->hover_node);
        i32 is_find_match = (find_highlighting && i < TREEMAP_TILE_CAP && g_tm_find_tile_match[i]);

        const UITheme *th = ui_theme();
        b32 is_light = th->is_light;
        if (pn->is_dir) {
            DrawColor body   = tm->tile_fill[i];
            DrawColor hdr    = tm->tile_hdr[i];
            DrawColor border = tm->tile_border[i];
            if (is_find_match) {
                hdr    = oklab_adjust(hdr, is_light ? (-0.06f - 0.05f * pulse) : (+0.09f + 0.07f * pulse), 1.25f);
                border = oklab_lerp(border, th->focus_border, 0.55f + 0.35f * pulse);
            } else if (find_highlighting) {
                hdr = oklab_adjust(hdr, is_light ? +0.04f : -0.05f, 0.55f);
            }
            if (is_hov) {
                hdr    = oklab_adjust(hdr, is_light ? -0.055f : +0.08f, 1.25f);
                border = oklab_adjust(border, is_light ? -0.14f : +0.16f, 1.30f);
            }
            app_rect(app, x, y, w, h, border);
            if (w > 2.0f && h > 2.0f) {
                app_rect(app, x + 1.0f, y + 1.0f, w - 2.0f, h - 2.0f, body);
            }
            if (t->header_h >= 12.0f && w > 2.0f && h > t->header_h + 1.0f) {
                app_rect(app, x + 1.0f, y + 1.0f, w - 2.0f, t->header_h - 1.0f, hdr);
                app_rect(app, x + 1.0f, y + t->header_h, w - 2.0f, 1.0f, border);
            }
        } else {
            DrawColor fill = tm->tile_fill[i];
            if (is_find_match) {
                fill = oklab_adjust(fill, is_light ? (-0.06f - 0.06f * pulse) : (+0.08f + 0.09f * pulse), 1.18f);
            } else if (find_highlighting) {
                fill = oklab_adjust(fill, is_light ? +0.05f : -0.09f, 0.42f);
            }
            if (is_hov) fill = oklab_adjust(fill, is_light ? -0.06f : +0.09f, 1.18f);
            app_rect(app, x, y, w, h, fill);

            if (is_find_match) {
                DrawColor edge = oklab_lerp(th->focus_border, th->text, pulse * 0.55f);
                f32 bw = (w >= 8.0f && h >= 8.0f) ? 2.0f : 1.0f;
                app_rect(app, x, y, w, bw, edge);
                app_rect(app, x, y + h - bw, w, bw, edge);
                app_rect(app, x, y, bw, h, edge);
                app_rect(app, x + w - bw, y, bw, h, edge);
            } else if (is_hov) {
                DrawColor edge = oklab_adjust(fill, is_light ? -0.24f : +0.24f, 1.10f);
                app_rect(app, x, y, w, 1.0f, edge);
                app_rect(app, x, y + h - 1.0f, w, 1.0f, edge);
                app_rect(app, x, y, 1.0f, h, edge);
                app_rect(app, x + w - 1.0f, y, 1.0f, h, edge);
            }
        }
    }

    const UITheme *lth = ui_theme();
    for (i32 i = 0; i < tm->tile_count; ++i) {
        const TreemapTile *t = &tm->tiles[i];
        if (t->node_index < 0 || t->node_index >= v->tree_count) continue;
        const ProjectTreeNode *pn = &v->tree[t->node_index];

        f32 x = t->x;
        f32 y = t->y;
        f32 w = t->w > 2.0f ? t->w - 1.0f : t->w;
        f32 h = t->h > 2.0f ? t->h - 1.0f : t->h;
        if (w < 24.0f || h < 18.0f) continue;

        i32 is_hov = (t->node_index == tm->hover_node);
        i32 is_find_match = (find_highlighting && i < TREEMAP_TILE_CAP && g_tm_find_tile_match[i]);

        if (pn->is_dir) {
            if (t->header_h >= 14.0f && tm->tile_label[i][0]) {
                DrawRect hclip = draw_rect((i32)x + 4, (i32)y + 1, Max(0, (i32)w - 8), Max(0, (i32)t->header_h - 1));
                DrawColor hcol = (is_hov || is_find_match) ? lth->text
                               : find_highlighting ? lth->text_dim
                               : lth->text;
                app_text(app, x + 5.0f, y + 3.0f, hclip, hcol, UI_BOLD, "%s", tm->tile_label[i]);
            }
        } else if (h >= 22.0f && tm->tile_label[i][0]) {
            DrawRect tclip = draw_rect((i32)x + 4, (i32)y + 1, Max(0, (i32)w - 8), Max(0, (i32)h - 2));
            f32 ty = h >= 26.0f ? y + 4.0f : y + 2.0f;
            DrawColor fg = (is_hov || is_find_match) ? lth->text
                         : find_highlighting ? lth->text_dim
                         : lth->text;
            app_text(app, x + 5.0f, ty, tclip, fg, is_find_match ? UI_BOLD : 0, "%s", tm->tile_label[i]);
            if (h >= 40.0f && tm->tile_sub[i][0]) {
                DrawColor sub = (is_hov || is_find_match) ? lth->text
                              : find_highlighting ? lth->text_dim
                              : lth->text_muted;
                app_text(app, x + 5.0f, ty + 17.0f, tclip, sub, 0, "%s", tm->tile_sub[i]);
            }
        }
    }
    prof_end();
}

static void tm_style_widget(UIWidget *w, i32 width, i32 height, i32 pad, DrawColor bg) {
    w->width = width ? ui_px((f32)width) : ui_fill();
    w->height = height ? ui_px((f32)height) : ui_fill();
    w->gap = 0;
    w->padding = (f32)pad;
    w->flags |= UI_DRAW_BACKGROUND;
    w->background = bg;
    w->color = TM_LIGHT_FG;
}

static void tm_toolbar_bg_draw(App *app, DrawRect bounds, void *data) {
    (void)data;
    const UITheme *t = ui_theme();
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, t->chrome_bg);
    app_rect(app, (f32)bounds.x, (f32)(bounds.y + bounds.h - 1), (f32)bounds.w, 1.0f, t->seam);
}

static i32 tm_basename_pos(const char *s) {
    if (!s) return 0;
    i32 len = (i32)cstring8_length(s);
    while (len > 0 && s[len - 1] != '/') --len;
    return len;
}

static TmToolbarPlan tm_plan_toolbar(i32 budget_w, i32 full_crumbs_w, i32 hidden_count) {
    TmToolbarPlan p;
    MemoryZero(&p, sizeof p);
    i32 inner = Max(0, budget_w - 4);
    p.color_w = inner >= 520 ? 112 : 96;
    p.metric_w = inner >= 520 ? 96 : 84;
    /* Always show the unified Treemap Options ('...') button so treemap settings are 1 click away. */
    p.show_overflow = 1;

    i32 opt_btn_w = 28;
    i32 hidden_w = hidden_count > 0 ? 84 : 0;
    i32 nav_w = 56;
    i32 toggles_w = 82 + 4 + 78 + 4;
    i32 color_req = p.color_w + 4;
    i32 metric_req = p.metric_w + 4;
    i32 all_w = opt_btn_w + hidden_w + nav_w + full_crumbs_w + color_req + metric_req + toggles_w;

    if (all_w <= inner) {
        p.show_nav = 1;
        p.show_color = 1;
        p.show_metric = 1;
        p.show_toggles = 1;
        p.show_full_crumbs = 1;
        p.show_hidden_btn = hidden_count > 0;
        p.spare_w = inner - all_w;
        p.overflow_mask = 0;
        return p;
    }

    i32 used = opt_btn_w;
    if (used + color_req <= inner) {
        p.show_color = 1;
        used += color_req;
    }
    if (used + metric_req <= inner) {
        p.show_metric = 1;
        used += metric_req;
    }
    if (hidden_count > 0 && used + hidden_w <= inner) {
        p.show_hidden_btn = 1;
        used += hidden_w;
    }
    if (used + nav_w <= inner) {
        p.show_nav = 1;
        used += nav_w;
    }
    if (used + toggles_w + 56 <= inner) {
        p.show_toggles = 1;
        used += toggles_w;
    }
    i32 crumb_room = inner - used;
    if (crumb_room >= full_crumbs_w) {
        p.show_full_crumbs = 1;
        p.spare_w = crumb_room - full_crumbs_w;
    } else if (crumb_room >= 52) {
        p.show_compact_crumb = 1;
        p.spare_w = 0;
    }
    if (!p.show_nav) p.overflow_mask |= TM_OV_NAV;
    if (!p.show_full_crumbs) p.overflow_mask |= TM_OV_ROOT;
    if (!p.show_toggles) p.overflow_mask |= TM_OV_TOGGLE;
    if (!p.show_color) p.overflow_mask |= TM_OV_COLOR;
    if (!p.show_metric) p.overflow_mask |= TM_OV_METRIC;
    return p;
}

static void tm_draw_hidden_popover(App *app, AppState *st, const ProjectView *v,
                                   i32 pane_index, i32 is_primary, i32 px, i32 py, i32 pw, i32 locked) {
    i32 hcnt = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
    if (hcnt <= 0 || locked) {
        g_tm_hidden_pop_pane = -1;
        return;
    }
    i32 row_h = 26;
    i32 pad = 10;
    i32 pop_w = 248;
    i32 visible = Min(hcnt, 10);
    i32 pop_h = pad * 2 + 24 + 6 + visible * (row_h + 4) + 28;
    i32 sw = Max(1, app->input.screen_w);
    i32 sh = Max(1, app->input.screen_h);
    i32 pop_x = Clamp(6, px + pw - pop_w - 36, Max(6, sw - pop_w - 6));
    i32 pop_y = Clamp(6, py + 2, Max(6, sh - pop_h - 6));

    char wkey[64];
    tm_widget_key(wkey, is_primary, pane_index, "tm_hidden_pop");
    UIWidget *pop = ui_column(app, wkey);
    pop->flags |= UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND | UI_SHADOW;
    pop->x = pop_x;
    pop->y = pop_y;
    pop->width = ui_px((f32)pop_w);
    pop->height = ui_px((f32)pop_h);
    pop->padding = (f32)pad;
    pop->gap = 4;
    pop->radius = 5.0f;
    const UITheme *t = ui_theme();
    pop->background = draw_color(t->popup_bg.r, t->popup_bg.g, t->popup_bg.b, 248);
    pop->border = t->popup_border;
    ui_begin(app, pop);

    tm_widget_key(wkey, is_primary, pane_index, "tm_hp_hdr");
    UIWidget *hdr = ui_row(app, wkey);
    hdr->width = ui_fill();
    hdr->height = ui_px(24);
    hdr->gap = 6;
    ui_begin(app, hdr);
    tm_widget_key(wkey, is_primary, pane_index, "tm_hlbl");
    UIWidget *hlbl = ui_label(app, wkey, "Hidden (%d)", hcnt);
    hlbl->width = ui_fill();
    hlbl->height = ui_px(24);
    hlbl->padding = 0;
    hlbl->flags |= UI_BOLD;
    hlbl->color = TM_LIGHT_FG;

    tm_widget_key(wkey, is_primary, pane_index, "tm_show_all");
    UIWidget *show_all = ui_button(app, wkey, "Show all");
    ui_apply_role(show_all, UI_ROLE_SECONDARY);
    show_all->width = ui_text_size();
    show_all->height = ui_px(22);
    show_all->pad_x = 7.0f;
    show_all->pad_y = 2.0f;
    show_all->tooltip = "Restore all hidden files and folders";
    i32 clear_all = ui_clicked(app, show_all);
    ui_end(app);

    i32 remove_slot = -1;
    for (i32 i = 0; i < visible; ++i) {
        i32 hnode = st->hidden_nodes[i];
        i32 valid = (hnode > 0 && hnode < v->tree_count);
        const char *hname = valid ? tm_node_name(v, hnode) : "?";
        i32 is_dir = valid && v->tree[hnode].is_dir;
        char key[64];
        if (is_primary) cstr_fmt(key, sizeof key, "tm_unhide_%u", (u32)hnode);
        else cstr_fmt(key, sizeof key, "p%d_tm_unhide_%u", pane_index, (u32)hnode);
        UIWidget *chip = ui_button(app, key, "%s  \xc3\x97", hname);
        ui_apply_role(chip, UI_ROLE_QUIET);
        chip->width = ui_fill();
        chip->height = ui_px((f32)row_h);
        chip->pad_x = 7.0f;
        chip->pad_y = 2.0f;
        chip->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
        chip->background = TM_EDGE_BG;
        chip->border = ui_theme()->border;
        chip->color = is_dir ? ui_theme()->focus_border : TM_LIGHT_FG;
        ui_tooltip(app, chip, "Restore hidden %s %s", is_dir ? "folder" : "file", hname);
        if (ui_clicked(app, chip)) remove_slot = i;
    }

    ui_end(app);

    if (clear_all) {
        undo_push(app, &st->hidden_count, sizeof(st->hidden_count));
        undo_push(app, st->hidden_nodes, sizeof(st->hidden_nodes));
        tm_unhide_all_local(st);
        undo_commit(app);
        g_tm_hidden_pop_pane = -1;
    } else if (remove_slot >= 0) {
        undo_push(app, &st->hidden_count, sizeof(st->hidden_count));
        undo_push(app, st->hidden_nodes, sizeof(st->hidden_nodes));
        if (tm_unhide_at_local(st, remove_slot)) undo_commit(app);
        if (st->hidden_count <= 0) g_tm_hidden_pop_pane = -1;
    } else if (key_went_down(&app->input, KEY_ESCAPE)) {
        g_tm_hidden_pop_pane = -1;
    } else if (!g_tm_hidden_pop_just_opened && mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT)) {
        i32 mx = (i32)app->input.mouse_x;
        i32 my = (i32)app->input.mouse_y;
        if (mx < pop_x || mx >= pop_x + pop_w || my < pop_y || my >= pop_y + pop_h) {
            g_tm_hidden_pop_pane = -1;
        }
    }
}

static void tm_draw_hover_tooltip(App *app, const ProjectAPI *api,
                                  const TreemapCache *tm, const ProjectTreeNode *in,
                                  const char *rpath, const char *btxt, i32 pct10,
                                  i32 pane_live_color, i32 locked, i32 is_preview) {
    const ProjectView *v = api->view;
    if (!in->is_dir && in->lint_total > 0 && api && api->request && !locked && !is_preview &&
        (!cstr_match(g_tm_lint_req_path, rpath) || g_tm_lint_req_tree_rev != v->tree_revision)) {
        cstr_fmt(g_tm_lint_req_path, sizeof g_tm_lint_req_path, "%s", rpath);
        g_tm_lint_req_tree_rev = v->tree_revision;
        char lcmd[1088];
        StrBuf lb = sb_from_buf(lcmd, sizeof lcmd);
        sb_cstr(&lb, "lint ");
        sb_cstr(&lb, rpath);
        api->request(lcmd);
    }
    const char *action_hint = in->is_dir
        ? "\nClick header: zoom  \xc2\xb7  Mid: new tab  \xc2\xb7  Right-click: menu"
        : (pane_live_color == COLOR_GIT_DIFF && v->git_available && in->git_status != PROJECT_GIT_NONE)
            ? "\nClick: git diff  \xc2\xb7  Mid: diff tab  \xc2\xb7  Shift+Click: source  \xc2\xb7  Right-click: menu"
            : (v->git_available && in->git_status != PROJECT_GIT_NONE)
                ? "\nClick: open  \xc2\xb7  Mid: new tab  \xc2\xb7  Shift+Click: git diff  \xc2\xb7  Right-click: menu"
                : "\nClick: open  \xc2\xb7  Mid: new tab  \xc2\xb7  Right-click: menu";

    if (pane_live_color == COLOR_LINT_HEAT) {
        char lint_sum[160];
        tm_format_lint_summary(in, lint_sum, (i32)sizeof(lint_sum));
        if (!in->is_dir && in->lint_total > 0 && cstr_match(v->lint_target, rpath) && v->lint_detail[0]) {
            ui_set_tooltip(app, "%s\n%u lines  \xc2\xb7  %u code  \xc2\xb7  %s (%d.%d%%)\nLinter: %s\n%s%s",
                           rpath, in->lines, in->code_lines, btxt,
                           pct10 / 10, pct10 % 10, lint_sum, v->lint_detail, action_hint);
        } else {
            ui_set_tooltip(app, "%s\n%u lines  \xc2\xb7  %u code  \xc2\xb7  %s (%d.%d%%)\nLinter: %s%s",
                           rpath, in->lines, in->code_lines, btxt,
                           pct10 / 10, pct10 % 10, lint_sum, action_hint);
        }
        return;
    }

    i32 diff_too_large = 0;
    i32 diff_add = 0;
    i32 diff_rem = 0;
    i32 diff_total = 0;
    if (tm_diff_tip_track(app, api, tm->hover_node, in, rpath, locked || is_preview,
                          g_tm_ctx.diff_pane_open,
                          &diff_too_large, &diff_add, &diff_rem, &diff_total)) {
        return;
    }

    char lint_line[192] = "";
    if (in->lint_total > 0) {
        char lint_sum[160];
        tm_format_lint_summary(in, lint_sum, (i32)sizeof(lint_sum));
        cstr_fmt(lint_line, sizeof(lint_line), "\nLinter: %s", lint_sum);
    }
    if (!v->git_available) {
        ui_set_tooltip(app, "%s\n%u lines  \xc2\xb7  %u code  \xc2\xb7  %s (%d.%d%%)\n%u in / %u out%s%s",
                       rpath, in->lines, in->code_lines, btxt,
                       pct10 / 10, pct10 % 10, in->fan_in, in->fan_out, lint_line, action_hint);
        return;
    }

    char age_text[32] = "";
    if (in->git_last_commit > 0) {
        format_relative_age(v->git_now, in->git_last_commit, age_text, (i32)sizeof(age_text));
    }
    if (diff_too_large) {
        const char *diff_hint = (pane_live_color == COLOR_GIT_DIFF)
            ? "Click for Git Diff"
            : "Shift+Click for Git Diff";
        ui_set_tooltip(app, "%s\n%u lines  \xc2\xb7  %u code  \xc2\xb7  %u stmts  \xc2\xb7  %s (%d.%d%%)\n%u %s%s%s  \xc2\xb7  %s\nDiff: +%d / -%d (%d lines \xc2\xb7 %s)%s%s",
                       rpath, in->lines, in->code_lines, in->statements, btxt,
                       pct10 / 10, pct10 % 10,
                       in->git_commits, in->git_commits == 1 ? "commit" : "commits",
                       age_text[0] ? "  \xc2\xb7  " : "", age_text,
                       git_status_label(in->git_status),
                       diff_add, diff_rem, diff_total, diff_hint, lint_line, action_hint);
        return;
    }

    u32 dadd = 0;
    u32 ddel = 0;
    u32 dmax = 0;
    tm_effective_diff_counts(v, tm->hover_node, &dadd, &ddel, &dmax);
    if (in->git_status != PROJECT_GIT_NONE && (dadd > 0 || ddel > 0)) {
        u32 rel_pct = dmax > 0 ? (((dadd + ddel) * 100u + dmax / 2u) / dmax) : 100u;
        ui_set_tooltip(app, "%s\n%u lines  \xc2\xb7  %u code  \xc2\xb7  %u stmts  \xc2\xb7  %s (%d.%d%%)\n%s  \xc2\xb7  +%u / -%u lines (%u%% of max)\n%u %s%s%s  \xc2\xb7  %u in / %u out%s%s",
                       rpath, in->lines, in->code_lines, in->statements, btxt,
                       pct10 / 10, pct10 % 10,
                       git_status_label(in->git_status), dadd, ddel, rel_pct,
                       in->git_commits, in->git_commits == 1 ? "commit" : "commits",
                       age_text[0] ? "  \xc2\xb7  " : "", age_text,
                       in->fan_in, in->fan_out, lint_line, action_hint);
    } else {
        ui_set_tooltip(app, "%s\n%u lines  \xc2\xb7  %u code  \xc2\xb7  %u stmts  \xc2\xb7  %s (%d.%d%%)\n%u %s%s%s%s%s  \xc2\xb7  %u in / %u out%s%s",
                       rpath, in->lines, in->code_lines, in->statements, btxt,
                       pct10 / 10, pct10 % 10,
                       in->git_commits, in->git_commits == 1 ? "commit" : "commits",
                       age_text[0] ? "  \xc2\xb7  " : "", age_text,
                       in->git_status != PROJECT_GIT_NONE ? "  \xc2\xb7  " : "",
                       in->git_status != PROJECT_GIT_NONE ? git_status_label(in->git_status) : "",
                       in->fan_in, in->fan_out, lint_line, action_hint);
    }
}

static char g_tm_pane_readout[TM_INSTANCES_MAX][256];
static char g_tm_pane_git_badge[TM_INSTANCES_MAX][96];

static void tm_update_readout_and_tooltip(App *app, const ProjectAPI *api,
                                          const TreemapCache *tm, i32 pane_index, i32 is_primary,
                                          i32 width, i32 readout_h, const char *root_base,
                                          i32 pane_live_metric, i32 pane_live_color,
                                          i32 can_interact, i32 locked, i32 is_preview,
                                          i32 emit_bar) {
    const ProjectView *v = api->view;
    char readout_text[256];
    readout_text[0] = '\0';

    i32 inspect_idx = tm->hover_node;
    if (pane_live_color == COLOR_REPETITION && v->tree_count > 0) {
        if (inspect_idx < 0) inspect_idx = tm_find_by_relpath(v, v->selected);
        if (inspect_idx <= 0 || inspect_idx >= v->tree_count) inspect_idx = 0;
        char summary[1152];
        char path[1024];
        tm_repeat_summary(v, &v->tree[inspect_idx], summary, sizeof(summary));
        tm_relpath(v, inspect_idx, path, sizeof(path));
        const char *label = inspect_idx ? path : root_base;
        cstr_fmt(readout_text, sizeof(readout_text), "%s  %s", summary, label);
        if (can_interact && tm->hover_node >= 0 && !g_tm_ctx.outer_ov_open &&
            g_tm_ov_open_pane < 0 && g_tm_hidden_pop_pane < 0) {
            ui_set_tooltip(app, "%s\n%s", label, summary);
        }
    } else if (inspect_idx >= 0 && inspect_idx < v->tree_count) {
        const ProjectTreeNode *in = &v->tree[inspect_idx];
        char rpath[1024];
        if (inspect_idx == 0) cstr_fmt(rpath, sizeof rpath, "%s", *root_base ? root_base : "/");
        else tm_relpath(v, inspect_idx, rpath, (i32)sizeof(rpath));

        char btxt[32];
        tm_format_metric(in->bytes, METRIC_BYTES, btxt, (i32)sizeof(btxt));
        u32 mval = tm_node_metric(in, pane_live_metric);
        i32 pct10 = (tm->root_total > 0.0) ? (i32)((f64)mval * 1000.0 / tm->root_total + 0.5) : 0;

        StrBuf rb = sb_from_buf(readout_text, sizeof(readout_text));
        sb_fmt(&rb, "%s   \xc2\xb7   %u lines  \xc2\xb7  %u code  \xc2\xb7  %u stmts  \xc2\xb7  %s (%d.%d%%)",
               rpath, in->lines, in->code_lines, in->statements, btxt, pct10 / 10, pct10 % 10);
        if (in->fan_in > 0 || in->fan_out > 0 || pane_live_color == COLOR_COUPLING) {
            sb_fmt(&rb, "  \xc2\xb7  %u in / %u out", in->fan_in, in->fan_out);
        }
        if (pane_live_color == COLOR_LINT_HEAT || in->lint_total > 0) {
            char lint_sum[160];
            tm_format_lint_summary(in, lint_sum, (i32)sizeof(lint_sum));
            sb_fmt(&rb, "  \xc2\xb7  Linter: %s", lint_sum);
        }
        if (v->git_available) {
            sb_fmt(&rb, "  \xc2\xb7  %u %s", in->git_commits, in->git_commits == 1 ? "commit" : "commits");
            if (in->git_last_commit > 0) {
                char age_text[32];
                format_relative_age(v->git_now, in->git_last_commit, age_text, (i32)sizeof(age_text));
                sb_fmt(&rb, "  \xc2\xb7  %s", age_text);
            }
            if (in->git_author_index > 0 && in->git_author_index <= v->git_author_count) {
                sb_fmt(&rb, "  \xc2\xb7  %s", v->git_authors[in->git_author_index - 1]);
            }
            if (in->git_status != PROJECT_GIT_NONE) {
                sb_fmt(&rb, "  \xc2\xb7  %s", git_status_label(in->git_status));
            }
        }
        if (can_interact && tm->hover_node >= 0 && !g_tm_ctx.outer_ov_open &&
            g_tm_ov_open_pane < 0 && g_tm_hidden_pop_pane < 0) {
            tm_draw_hover_tooltip(app, api, tm, in, rpath, btxt, pct10,
                                  pane_live_color, locked, is_preview);
        }
    } else if (pane_live_color >= COLOR_ACTIVITY_HEAT && pane_live_color <= COLOR_GIT_DIFF && !v->git_available) {
        cstr_fmt(readout_text, sizeof(readout_text), "%s",
                 v->git_scanning ? "Scanning Git history\xe2\x80\xa6" : "Not a Git repository");
    } else if (tm->file_count > 0) {
        char total_buf[48];
        tm_format_metric((u32)tm->root_total, pane_live_metric, total_buf, (i32)sizeof(total_buf));
        cstr_fmt(readout_text, sizeof(readout_text), "%d %s  \xc2\xb7  %s",
                 tm->file_count, tm->file_count == 1 ? "file" : "files", total_buf);
    }

    char git_summary[96];
    git_summary[0] = '\0';
    if (v->git_available || v->git_scanning) {
        StrBuf gb = sb_from_buf(git_summary, sizeof(git_summary));
        if (v->git_available) {
            sb_fmt(&gb, "git:%s", *v->git_branch ? v->git_branch : "HEAD");
            i32 dirty_total = v->git_modified_files + v->git_added_files +
                              v->git_untracked_files + v->git_conflict_files;
            if (dirty_total > 0) {
                if (v->git_modified_files > 0) sb_fmt(&gb, " \xc2\xb7 %d mod", v->git_modified_files);
                if (v->git_added_files > 0) sb_fmt(&gb, " \xc2\xb7 %d add", v->git_added_files);
                if (v->git_untracked_files > 0) sb_fmt(&gb, " \xc2\xb7 %d new", v->git_untracked_files);
                if (v->git_conflict_files > 0) sb_fmt(&gb, " \xc2\xb7 %d conflict", v->git_conflict_files);
            } else {
                sb_cstr(&gb, " \xc2\xb7 clean");
            }
            if (g_tm_sim.active) sb_cstr(&gb, " [sim]");
        } else {
            sb_cstr(&gb, "git: scanning\xe2\x80\xa6");
        }
    }

    i32 slot = Clamp(0, pane_index, TM_INSTANCES_MAX - 1);
    cstr_fmt(g_tm_pane_readout[slot], sizeof(g_tm_pane_readout[slot]), "%s", readout_text);
    cstr_fmt(g_tm_pane_git_badge[slot], sizeof(g_tm_pane_git_badge[slot]), "%s", git_summary);

    if (!emit_bar || readout_h <= 0) return;

    char wkey[64];
    tm_widget_key(wkey, is_primary, pane_index, "tm_readout");
    UIWidget *bar = ui_row(app, wkey);
    tm_style_widget(bar, 0, readout_h, 0, TM_CHROME_BG);
    bar->gap = 6;
    ui_begin(app, bar);

    tm_widget_key(wkey, is_primary, pane_index, "tm_info");
    UIWidget *info = ui_label(app, wkey, " %s", readout_text);
    tm_style_widget(info, 0, readout_h, 6, TM_PANEL_BG);
    info->flags |= UI_ELLIPSIS;
    info->color = tm->hover_node >= 0 ? TM_LIGHT_FG : TM_MUTED_FG;
    ui_tooltip(app, info, "%s", readout_text);

    if (is_primary && width >= 300 && git_summary[0]) {
        UIWidget *git_badge = ui_label(app, "tm_git_badge", "%s  ", git_summary);
        git_badge->width = ui_text_size();
        git_badge->height = ui_px((f32)readout_h);
        git_badge->padding = 6;
        git_badge->color = v->git_available ? TM_MUTED_FG : TM_DIM_FG;
    }
    ui_end(app);
}

static void tm_request_zoom(App *app, AppState *st, i32 pane_index, i32 target_zoom, i32 cur_zoom) {
    if (target_zoom == cur_zoom) return;
    undo_push(app, &st->pane_zoom[pane_index], sizeof(st->pane_zoom[pane_index]));
    st->pane_zoom[pane_index] = target_zoom;
    if (g_tm_ctx.host_bridge) {
        tm_push_action(TM_ACTION_ZOOM_DIR, pane_index, target_zoom, cur_zoom, "");
    } else {
        undo_commit(app);
    }
}

static void tm_trigger_node_left_click(App *app, AppState *st, const ProjectAPI *api,
                                       i32 pane_index, i32 nidx, i32 cur_zoom,
                                       i32 pane_live_color, i32 shift) {
    (void)pane_live_color;
    const ProjectView *v = api->view;
    if (!v || nidx < 0 || nidx >= v->tree_count) return;
    if (v->tree[nidx].is_dir) {
        tm_request_zoom(app, st, pane_index, nidx, cur_zoom);
        return;
    }
    char rel[256];
    tm_relpath(v, nidx, rel, (i32)sizeof rel);
    if (g_tm_ctx.host_bridge) {
        TargetRef tref = tm_make_target(v, nidx);
        u8 place = key_is_held(&app->input, KEY_CTRL) ? (u8)PLACE_NEW_SPLIT : (u8)PLACE_IN_PLACE;
        tm_push_target_action(TM_ACTION_TARGET_OPEN, pane_index, nidx, cur_zoom,
                              tref, place, shift ? 1u : 0u, 0, 0, rel);
    } else if (api->request && rel[0]) {
        char cmd[320];
        StrBuf cb = sb_from_buf(cmd, sizeof cmd);
        sb_cstr(&cb, "select ");
        sb_cstr(&cb, rel);
        api->request(cmd);
    }
}

static void tm_handle_canvas_input(App *app, AppState *st, const ProjectAPI *api,
                                   TreemapCache *tm, i32 pane_index, i32 cur_zoom,
                                   i32 pane_live_color,
                                   i32 cx, i32 cy, i32 cw, i32 ch,
                                   i32 can_interact, UIWidget *canvas) {
    const ProjectView *v = api->view;
    i32 popup_blocking = (g_tm_ov_open_pane >= 0 || g_tm_hidden_pop_pane >= 0 ||
                          g_tm_ctx.outer_ov_open || g_tm_ctx.tm_options_open_pane >= 0);
    i32 canvas_hov = can_interact && !popup_blocking && ui_signal(app, canvas).hovered;
    i32 hover_tile = -1;
    i32 header_hit = 0;
    f32 mx = app->input.mouse_x;
    f32 my = app->input.mouse_y;
    if (canvas_hov && mx >= (f32)cx && mx < (f32)(cx + cw) &&
        my >= (f32)cy && my < (f32)(cy + ch)) {
        hover_tile = tm_hit_test(tm, mx, my, &header_hit);
    }
    tm->hover_node = (hover_tile >= 0) ? tm->tiles[hover_tile].node_index : -1;
    st->pane_hover[pane_index] = tm->hover_node;

    /* Right-click opens ManagerC's unified capability-ranked target context menu. */
    if (canvas_hov && hover_tile >= 0 && mouse_button_went_down(&app->input, MOUSE_BUTTON_RIGHT)) {
        const TreemapTile *ht = &tm->tiles[hover_tile];
        TargetRef tref = tm_make_target(v, ht->node_index);
        char rel[256];
        tm_relpath(v, ht->node_index, rel, (i32)sizeof rel);
        tm_push_target_action(TM_ACTION_CTX_MENU, pane_index, ht->node_index, cur_zoom,
                              tref, PLACE_IN_PLACE, 0, (i32)mx, (i32)my, rel);
        return;
    }

    /* H / Shift+H keyboard shortcut still hides hovered tile (or parent dir) with undo. */
    i32 find_typing = (g_tm_find.active && g_tm_find.pane_index == pane_index);
    if (canvas_hov && !find_typing && hover_tile >= 0 && key_went_down(&app->input, 'h')) {
        const TreemapTile *ht = &tm->tiles[hover_tile];
        i32 target = ht->node_index;
        if (!ht->is_dir && key_is_held(&app->input, KEY_SHIFT) &&
            target > 0 && target < v->tree_count && v->tree[target].parent > 0) {
            target = v->tree[target].parent;
        }
        if (target > 0 && target != cur_zoom) {
            undo_push(app, &st->hidden_count, sizeof(st->hidden_count));
            undo_push(app, st->hidden_nodes, sizeof(st->hidden_nodes));
            if (tm_hide_node_local(st, pane_index, target)) {
                undo_commit(app);
            }
        }
        return;
    }

    if (canvas_hov && hover_tile >= 0 && mouse_button_went_down(&app->input, MOUSE_BUTTON_MIDDLE)) {
        const TreemapTile *ht = &tm->tiles[hover_tile];
        i32 nidx = ht->node_index;
        char rel[256];
        tm_relpath(v, nidx, rel, (i32)sizeof rel);
        TargetRef tref = tm_make_target(v, nidx);
        u8 alt = (!ht->is_dir && key_is_held(&app->input, KEY_SHIFT)) ? 1u : 0u;
        tm_push_target_action(TM_ACTION_TARGET_OPEN, pane_index, nidx, cur_zoom,
                              tref, PLACE_NEW_TAB, alt, 0, 0, rel);
        return;
    }

    if (!canvas_hov || !mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT)) return;
    if (hover_tile < 0) return;

    const TreemapTile *ht = &tm->tiles[hover_tile];
    i32 nidx = ht->node_index;
    i32 dbl = (nidx == st->last_click_node && st->click_age < 0.45f);
    st->last_click_node = nidx;
    st->click_age = 0.0f;

    if (ht->is_dir) {
        if (header_hit || dbl) {
            tm_request_zoom(app, st, pane_index, nidx, cur_zoom);
        }
        return;
    }

    tm_trigger_node_left_click(app, st, api, pane_index, nidx, cur_zoom,
                               pane_live_color, key_is_held(&app->input, KEY_SHIFT));
}

static void tm_draw_find_bar(App *app, AppState *st, const ProjectAPI *api,
                             i32 pane_index, i32 cur_zoom, i32 pane_live_color,
                             i32 px, i32 py, i32 pw, i32 locked) {
    if (!g_tm_find.active || g_tm_find.pane_index != pane_index) return;
    if (locked) {
        g_tm_find.active = 0;
        return;
    }

    i32 first_frame = g_tm_find.init;
    if (first_frame) g_tm_find.init = 0;

    if (key_went_down(&app->input, KEY_ESCAPE)) {
        g_tm_find.active = 0;
        app->input.keys_went_down[KEY_ESCAPE >> 5] &= ~(1u << (KEY_ESCAPE & 31));
        return;
    }

    ModalLineEdit edit = {
        .buffer = g_tm_find.query,
        .capacity = (i32)sizeof(g_tm_find.query),
        .cursor = &g_tm_find.cursor,
        .select_all = &g_tm_find.select_all,
        .record_undo = 0,
        .skip_text_input = first_frame,
        .allow_copy = 1,
        .word_break_on_space = 1,
    };
    modal_edit_line(app, &edit);

    if (key_went_down(&app->input, KEY_ENTER) && g_tm_find.query[0]) {
        if (g_tm_find.match_count == 1 && g_tm_find.single_node >= 0) {
            i32 target = g_tm_find.single_node;
            g_tm_find.active = 0;
            tm_trigger_node_left_click(app, st, api, pane_index, target, cur_zoom,
                                       pane_live_color, key_is_held(&app->input, KEY_SHIFT));
            return;
        }
        if (g_tm_find.match_count > 1) {
            char qbuf[128];
            cstr_fmt(qbuf, sizeof qbuf, "%s", g_tm_find.query);
            g_tm_find.active = 0;
            tm_push_action(TM_ACTION_OPEN_PALETTE_QUERY, pane_index, -1, cur_zoom, qbuf);
            return;
        }
    }

    i32 bar_w = Clamp(220, pw - 16, 336);
    i32 bar_h = 34;
    i32 bar_x = Max(px + 8, px + pw - bar_w - 8);
    i32 bar_y = py + 8;

    UIWidget *bar = ui_row(app, "tm_find_bar");
    bar->flags |= UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND | UI_SHADOW;
    bar->x = bar_x;
    bar->y = bar_y;
    bar->width = ui_px((f32)bar_w);
    bar->height = ui_px((f32)bar_h);
    bar->padding = 4;
    bar->gap = 6;
    bar->radius = 5.0f;
    const UITheme *t = ui_theme();
    bar->background = draw_color(t->popup_bg.r, t->popup_bg.g, t->popup_bg.b, 248);
    bar->border = t->focus_border;
    ui_begin(app, bar);

    UIWidget *field = ui_row(app, "tm_find_input");
    field->width = ui_fill();
    field->height = ui_px(26);
    field->padding = 5;
    field->flags |= UI_DRAW_BACKGROUND | UI_SUNKEN;
    field->background = g_tm_find.select_all ? TM_ACTIVE_BG : TM_SUNKEN_BG;
    ui_begin(app, field);

    i32 qlen = (i32)cstring8_length(g_tm_find.query);
    i32 pos = Clamp(0, g_tm_find.cursor, qlen);
    if (pos > 0) {
        UIWidget *pre = ui_label(app, "tm_find_pre", "%.*s", pos, g_tm_find.query);
        pre->flags |= UI_MONO;
        pre->width = ui_text_size();
        pre->color = TM_LIGHT_FG;
    }
    UIWidget *caret = ui_column(app, "tm_find_caret");
    caret->width = ui_px(2);
    caret->height = ui_px(16);
    caret->flags |= UI_DRAW_BACKGROUND;
    caret->background = TM_LIGHT_FG;

    UIWidget *suf = ui_label(app, "tm_find_suf", "%s",
                             g_tm_find.query[0] ? (g_tm_find.query + pos) : "Find file in treemap\xe2\x80\xa6");
    suf->flags |= UI_MONO | UI_ELLIPSIS;
    suf->color = g_tm_find.query[0] ? TM_LIGHT_FG : TM_MUTED_FG;
    ui_end(app);

    UIWidget *cnt = ui_label(app, "tm_find_count", "%d", g_tm_find.match_count);
    cnt->width = ui_text_size();
    cnt->height = ui_px(26);
    cnt->padding = 4;
    cnt->color = !g_tm_find.query[0] ? TM_DIM_FG
               : g_tm_find.match_count > 0 ? t->focus_border
               : t->err;
    ui_tooltip(app, cnt, g_tm_find.match_count == 1
                         ? "1 match \xc2\xb7 Press Enter to open"
                         : "%d matches \xc2\xb7 Press Enter to pick in Command Palette",
               g_tm_find.match_count);

    UIWidget *cls = ui_button(app, "tm_find_close", "");
    ui_apply_role(cls, UI_ROLE_QUIET);
    cls->width = ui_px(24);
    cls->height = ui_px(24);
    cls->pad_x = 0.0f;
    cls->pad_y = 0.0f;
    cls->icon = UI_ICON_CLOSE;
    cls->tooltip = "Close treemap find (Esc)";
    if (ui_clicked(app, cls)) g_tm_find.active = 0;

    ui_end(app);
}

static void tm_draw_overflow_popup(App *app, AppState *st, i32 pane_index, i32 cur_zoom,
                                   i32 can_back, i32 can_fwd, const TmToolbarPlan *plan,
                                   i32 x, i32 y, i32 w) {
    i32 items = 0;
    if (!plan->show_nav) items += 2;
    if (cur_zoom != 0 && !plan->show_full_crumbs) items += 1;
    if (!plan->show_toggles) items += 2;
    if (!plan->show_color) items += 1;
    if (!plan->show_metric) items += 1;
    if (items < 1) items = 1;

    i32 row_h = 26;
    i32 pad = 4;
    i32 pop_w = 188;
    i32 pop_h = items * row_h + Max(0, items - 1) * 2 + pad * 2;
    i32 sw = Max(1, app->input.screen_w);
    i32 sh = Max(1, app->input.screen_h);
    i32 pop_x = Clamp(6, x + w - pop_w - 4, Max(6, sw - pop_w - 6));
    i32 pop_y = Clamp(6, y + 2, Max(6, sh - pop_h - 6));

    char key[64];
    cstr_fmt(key, sizeof key, "p%d_tm_ov_menu", pane_index);
    UIWidget *pop = ui_column(app, key);
    pop->flags |= UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND | UI_SHADOW;
    pop->x = pop_x;
    pop->y = pop_y;
    pop->width = ui_px((f32)pop_w);
    pop->height = ui_px((f32)pop_h);
    pop->padding = (f32)pad;
    pop->gap = 2;
    pop->radius = 4.0f;
    const UITheme *t = ui_theme();
    pop->background = t->popup_bg;
    pop->border = t->popup_border;
    ui_begin(app, pop);

    i32 any_clicked = 0;
    if (!plan->show_nav) {
        cstr_fmt(key, sizeof key, "p%d_tm_ov_back", pane_index);
        UIWidget *b = ui_button(app, key, "\xe2\x80\xb9  Back");
        tm_style_widget(b, 0, row_h, 6, t->popup_bg);
        b->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
        if (!can_back) {
            b->flags |= UI_DISABLED;
            b->color = TM_DIM_FG;
        }
        if (ui_clicked(app, b)) {
            any_clicked = 1;
            tm_push_action(TM_ACTION_NAV_BACK, pane_index, -1, cur_zoom, "");
        }

        cstr_fmt(key, sizeof key, "p%d_tm_ov_fwd", pane_index);
        UIWidget *f = ui_button(app, key, "\xe2\x80\xba  Forward");
        tm_style_widget(f, 0, row_h, 6, t->popup_bg);
        f->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
        if (!can_fwd) {
            f->flags |= UI_DISABLED;
            f->color = TM_DIM_FG;
        }
        if (ui_clicked(app, f)) {
            any_clicked = 1;
            tm_push_action(TM_ACTION_NAV_FORWARD, pane_index, -1, cur_zoom, "");
        }
    }
    if (cur_zoom != 0 && !plan->show_full_crumbs) {
        cstr_fmt(key, sizeof key, "p%d_tm_ov_root", pane_index);
        UIWidget *r = ui_button(app, key, "Zoom to project root");
        tm_style_widget(r, 0, row_h, 6, t->popup_bg);
        r->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
        if (ui_clicked(app, r)) {
            any_clicked = 1;
            tm_request_zoom(app, st, pane_index, 0, cur_zoom);
        }
    }
    if (!plan->show_toggles) {
        cstr_fmt(key, sizeof key, "p%d_tm_ov_bins", pane_index);
        UIWidget *bb = ui_button(app, key, "Show binaries");
        ui_apply_role(bb, UI_ROLE_CHECKBOX);
        bb->width = ui_fill();
        bb->height = ui_px((f32)row_h);
        bb->pad_x = 6.0f;
        bb->pad_y = 2.0f;
        bb->flags |= UI_ELLIPSIS;
        if (!st->pane_hide_binaries[pane_index]) bb->flags |= UI_CHECKED;
        if (ui_clicked(app, bb)) {
            any_clicked = 1;
            undo_push(app, &st->pane_hide_binaries[pane_index], sizeof(st->pane_hide_binaries[pane_index]));
            st->pane_hide_binaries[pane_index] = !st->pane_hide_binaries[pane_index];
            undo_commit(app);
        }

        cstr_fmt(key, sizeof key, "p%d_tm_ov_wrap", pane_index);
        UIWidget *wb = ui_button(app, key, "Show folders");
        ui_apply_role(wb, UI_ROLE_CHECKBOX);
        wb->width = ui_fill();
        wb->height = ui_px((f32)row_h);
        wb->pad_x = 6.0f;
        wb->pad_y = 2.0f;
        wb->flags |= UI_ELLIPSIS;
        if (!st->pane_hide_wrappers[pane_index]) wb->flags |= UI_CHECKED;
        if (ui_clicked(app, wb)) {
            any_clicked = 1;
            undo_push(app, &st->pane_hide_wrappers[pane_index], sizeof(st->pane_hide_wrappers[pane_index]));
            st->pane_hide_wrappers[pane_index] = !st->pane_hide_wrappers[pane_index];
            undo_commit(app);
        }
    }
    if (!plan->show_color) {
        cstr_fmt(key, sizeof key, "p%d_tm_ov_color", pane_index);
        UIWidget *cb = ui_button(app, key, "Color: %s",
                                 COLOR_LABELS[Clamp(0, st->pane_color[pane_index], COLOR_MODE_COUNT - 1)]);
        tm_style_widget(cb, 0, row_h, 6, t->popup_bg);
        cb->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
        if (ui_clicked(app, cb)) {
            any_clicked = 1;
            undo_push(app, &st->pane_color[pane_index], sizeof(st->pane_color[pane_index]));
            st->pane_color[pane_index] = (st->pane_color[pane_index] + 1) % COLOR_MODE_COUNT;
            st->pane_preview_color[pane_index] = st->pane_color[pane_index];
            undo_commit(app);
        }
    }
    if (!plan->show_metric) {
        cstr_fmt(key, sizeof key, "p%d_tm_ov_metric", pane_index);
        UIWidget *mb = ui_button(app, key, "Metric: %s",
                                 TM_UI_METRIC_LABELS[tm_metric_to_ui(st->pane_metric[pane_index])]);
        tm_style_widget(mb, 0, row_h, 6, t->popup_bg);
        mb->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
        if (ui_clicked(app, mb)) {
            any_clicked = 1;
            undo_push(app, &st->pane_metric[pane_index], sizeof(st->pane_metric[pane_index]));
            st->pane_metric[pane_index] = tm_metric_from_ui(!tm_metric_to_ui(st->pane_metric[pane_index]));
            st->pane_preview_metric[pane_index] = st->pane_metric[pane_index];
            undo_commit(app);
        }
    }
    ui_end(app);

    i32 mx = (i32)app->input.mouse_x;
    i32 my = (i32)app->input.mouse_y;
    i32 inside = mx >= pop_x && mx < pop_x + pop_w && my >= pop_y && my < pop_y + pop_h;
    if (any_clicked || key_went_down(&app->input, KEY_ESCAPE)) {
        g_tm_ov_open_pane = -1;
    } else if (!g_tm_ov_just_opened && mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT) && !inside) {
        g_tm_ov_open_pane = -1;
    }
}

i32 plugin_viewer_caps(ViewerCap *out) {
    if (!out) return 0;
    MemoryZero(out, sizeof *out);
    cstr_fmt(out->scheme, sizeof out->scheme, "treemap");
    cstr_fmt(out->label, sizeof out->label, "Treemap");
    out->accepts = VIEWER_CAP_DIR | VIEWER_CAP_PROJECT_ROOT | VIEWER_CAP_TOOLTIP;
    out->preferred_ctx = CTX_VIEW_TREEMAP;
    out->base_priority = 65;
    return 1;
}

void plugin_setup(AppState *state, const HostAPI *host) {
    (void)host;
    if (!state) return;
    tm_state_init_defaults(state);
    g_tm_ctx.palette_preview_pane = -1;
    g_tm_ctx.palette_preview_metric = -1;
    g_tm_ctx.palette_preview_color = -1;
}

void plugin_on_reload(AppState *state, const HostAPI *host) {
    (void)host;
    if (!state) return;
    tm_sync_opt_from_state(state);
    g_tm_slots_ready = 0;
    g_tm_ov_open_pane = -1;
    g_tm_hidden_pop_pane = -1;
    g_tm_find.active = 0;
    g_tm_app = NULL;
    g_tm_ctx.palette_preview_pane = -1;
    g_tm_ctx.palette_preview_metric = -1;
    g_tm_ctx.palette_preview_color = -1;
}

static void tm_fill_pane_status(const AppState *state, i32 pane, TreemapPaneStatus *st_out) {
    pane = Clamp(0, pane, TM_INSTANCES_MAX - 1);
    MemoryZero(st_out, sizeof *st_out);
    st_out->pane_index = pane;
    st_out->metric = state->pane_metric[pane];
    st_out->preview_metric = state->pane_preview_metric[pane];
    st_out->color_mode = state->pane_color[pane];
    st_out->preview_color = state->pane_preview_color[pane];
    st_out->zoom = state->pane_zoom[pane];
    st_out->hide_wrappers = state->pane_hide_wrappers[pane];
    st_out->hide_binaries = state->pane_hide_binaries[pane];
    st_out->tile_count = state->pane_tiles[pane];
    st_out->hover_node = state->pane_hover[pane];
    st_out->hidden_count = Clamp(0, state->hidden_count, TM_HIDDEN_MAX);
    for (i32 i = 0; i < st_out->hidden_count; ++i) {
        st_out->hidden_nodes[i] = state->hidden_nodes[i];
    }
    i32 find_pulsing = (g_tm_find.active && g_tm_find.pane_index == pane &&
                        g_tm_find.query[0] != '\0' && g_tm_find.match_count > 0);
    st_out->needs_redraw = (g_tm_any_animating || tm_diff_tip_needs_redraw() || find_pulsing) ? 1 : 0;
    st_out->sim_active = g_tm_sim.active ? 1 : 0;
    st_out->overflow_mask = g_tm_pane_plan[pane].overflow_mask;
    st_out->find_active = (g_tm_find.active && g_tm_find.pane_index == pane) ? 1 : 0;
    st_out->find_matches = (g_tm_find.active && g_tm_find.pane_index == pane) ? g_tm_find.match_count : 0;
    cstr_fmt(st_out->readout, sizeof(st_out->readout), "%s", g_tm_pane_readout[pane]);
    cstr_fmt(st_out->git_badge, sizeof(st_out->git_badge), "%s", g_tm_pane_git_badge[pane]);
}

i32 plugin_call(AppState *state, const HostAPI *host, u32 op,
                const void *in, u64 in_size,
                void *out, u64 out_cap, u64 *out_size) {
    if (out_size) *out_size = 0;
    if (!state) return 0;
    const ProjectView *v = (host && host->project) ? host->project->view : NULL;

    switch (op) {
        case TM_OP_BEGIN_FRAME: {
            if (!in || in_size != sizeof(TreemapFrameBegin)) return 0;
            const TreemapFrameBegin *fb = (const TreemapFrameBegin *)in;
            g_tm_ctx.host_bridge = 1;
            g_tm_ctx.primary_pane = fb->primary_pane;
            if (fb->primary_pane >= 0 && fb->primary_pane < TM_INSTANCES_MAX) {
                state->primary_pane = fb->primary_pane;
            }
            g_tm_ctx.palette_preview_pane = fb->palette_preview_pane;
            g_tm_ctx.palette_preview_metric = fb->palette_preview_metric;
            g_tm_ctx.palette_preview_color = fb->palette_preview_color;
            g_tm_ctx.diff_pane_open = fb->diff_pane_open != 0;
            g_tm_ctx.tm_options_open_pane = fb->tm_options_open_pane;
            g_tm_ctx.outer_ov_open = fb->outer_ov_open != 0;
            g_tm_ctx.can_back = fb->can_back != 0;
            g_tm_ctx.can_fwd = fb->can_fwd != 0;
            g_tm_any_animating = 0;
            g_tm_ov_just_opened = 0;
            g_tm_hidden_pop_just_opened = 0;
            if (g_tm_find.active && g_tm_find.query[0]) {
                g_tm_find.pulse_t += Clamp(0.001f, fb->dt, 0.05f) * 1.45f;
            }
            tm_release_slots_by_mask(fb->active_pane_mask);
            tm_diff_tip_begin_frame();
            tm_sim_tick(state, v, fb->dt);
            return 1;
        }
        case TM_OP_SET_OPT: {
            if (!in || in_size != sizeof(TreemapLiveVisuals)) return 0;
            const TreemapLiveVisuals *opt = (const TreemapLiveVisuals *)in;
            state->opt_git_diff_style = Clamp(0, opt->git_diff_style, GIT_DIFF_STYLE_COUNT - 1);
            state->opt_git_diff_log_scale = opt->git_diff_log_scale != 0;
            state->opt_git_diff_intensity = opt->git_diff_intensity;
            state->opt_git_diff_center_hue = opt->git_diff_center_hue;
            state->opt_git_diff_center_chroma = opt->git_diff_center_chroma;
            state->opt_chroma_boost = opt->chroma_boost;
            state->opt_anim_speed = opt->anim_speed;
            state->opt_hue_preview_active = opt->hue_preview_active != 0;
            state->opt_hue_preview_deg = opt->hue_preview_deg;
            StrBuf eb = sb_from_buf((char *)state->opt_hue_preview_ext, sizeof state->opt_hue_preview_ext);
            if (opt->hue_preview_active && opt->hue_preview_ext[0]) sb_cstr(&eb, opt->hue_preview_ext);
            tm_sync_opt_from_state(state);
            return 1;
        }
        case TM_OP_SYNC_PANE: {
            if (!in || in_size != sizeof(TreemapPaneSync)) return 0;
            const TreemapPaneSync *s = (const TreemapPaneSync *)in;
            i32 p = Clamp(0, s->pane_index, TM_INSTANCES_MAX - 1);
            if (s->record_undo && g_tm_app) {
                undo_push(g_tm_app, &state->pane_metric[p], sizeof(state->pane_metric[p]));
                undo_push(g_tm_app, &state->pane_color[p], sizeof(state->pane_color[p]));
                undo_push(g_tm_app, &state->pane_zoom[p], sizeof(state->pane_zoom[p]));
                undo_push(g_tm_app, &state->pane_hide_wrappers[p], sizeof(state->pane_hide_wrappers[p]));
                undo_push(g_tm_app, &state->pane_hide_binaries[p], sizeof(state->pane_hide_binaries[p]));
            }
            if (s->metric >= 0) {
                state->pane_metric[p] = Clamp(0, s->metric, METRIC_COUNT - 1);
                state->pane_preview_metric[p] = state->pane_metric[p];
            }
            if (s->color_mode >= 0) {
                state->pane_color[p] = Clamp(0, s->color_mode, COLOR_MODE_COUNT - 1);
                state->pane_preview_color[p] = state->pane_color[p];
            }
            if (s->zoom >= 0) {
                state->pane_zoom[p] = s->zoom;
            }
            if (s->hide_wrappers >= 0) {
                state->pane_hide_wrappers[p] = s->hide_wrappers != 0;
            }
            if (s->hide_binaries >= 0) {
                state->pane_hide_binaries[p] = s->hide_binaries != 0;
            }
            state->pane_initialized[p] = 1;
            if (s->record_undo == 1 && g_tm_app) undo_commit(g_tm_app);
            return 1;
        }
        case TM_OP_SET_HIDDEN: {
            if (!in || in_size != sizeof(TreemapHiddenSet)) return 0;
            const TreemapHiddenSet *hs = (const TreemapHiddenSet *)in;
            if (hs->record_undo && g_tm_app) {
                undo_push(g_tm_app, &state->hidden_count, sizeof(state->hidden_count));
                undo_push(g_tm_app, state->hidden_nodes, sizeof(state->hidden_nodes));
            }
            i32 cnt = Clamp(0, hs->count, TM_HIDDEN_MAX);
            state->hidden_count = cnt;
            for (i32 i = 0; i < cnt; ++i) state->hidden_nodes[i] = hs->nodes[i];
            if (hs->record_undo == 1 && g_tm_app) undo_commit(g_tm_app);
            return 1;
        }
        case TM_OP_SIM: {
            if (!in || in_size != sizeof(i32)) return 0;
            i32 sim_op = *(const i32 *)in;
            if (sim_op == TM_SIM_EDIT) tm_sim_fake_edit(state, v, PROJECT_GIT_MODIFIED);
            else if (sim_op == TM_SIM_UNTRACKED) tm_sim_fake_edit(state, v, PROJECT_GIT_UNTRACKED);
            else if (sim_op == TM_SIM_COMMIT) tm_sim_fake_commit_or_discard(state, v, 1);
            else if (sim_op == TM_SIM_DISCARD) tm_sim_fake_commit_or_discard(state, v, 0);
            else if (sim_op == TM_SIM_SHOWCASE) tm_sim_start_showcase(state, v);
            else if (sim_op == TM_SIM_CLEAR) tm_sim_clear();
            return 1;
        }
        case TM_OP_GET_STATUS: {
            if (!out || out_cap < sizeof(TreemapPaneStatus)) return 0;
            i32 pane = (in && in_size == sizeof(i32)) ? *(const i32 *)in : state->active_pane;
            TreemapPaneStatus st_out;
            tm_fill_pane_status(state, pane, &st_out);
            MemoryCopy(out, &st_out, sizeof st_out);
            if (out_size) *out_size = sizeof st_out;
            return 1;
        }
        case TM_OP_CONSUME_ACTION: {
            if (!out || out_cap < sizeof(TreemapAction)) return 0;
            TreemapAction act;
            if (!tm_pop_action(&act)) return 0;
            MemoryCopy(out, &act, sizeof act);
            if (out_size) *out_size = sizeof act;
            return 1;
        }
        case TM_OP_START_FIND: {
            if (!in || in_size != sizeof(TreemapFindRequest)) return 0;
            const TreemapFindRequest *fr = (const TreemapFindRequest *)in;
            if (fr->clear) {
                g_tm_find.active = 0;
                return 1;
            }
            g_tm_find.active = 1;
            g_tm_find.pane_index = Clamp(0, fr->pane_index, TM_INSTANCES_MAX - 1);
            g_tm_find.init = 1;
            g_tm_find.select_all = g_tm_find.query[0] != '\0';
            g_tm_find.cursor = (i32)cstring8_length(g_tm_find.query);
            g_tm_find.pulse_t = 0.0f;
            return 1;
        }
        default: break;
    }
    return 0;
}

i32 plugin_query(AppState *state, const HostAPI *host, const char *topic,
                 void *dst, u64 cap, u64 *out_size) {
    (void)host;
    if (out_size) *out_size = 0;
    if (!state || !topic) return 0;

    if (cstr_eq(topic, "pane_status")) {
        if (!dst || cap < sizeof(TreemapPaneStatus)) return 0;
        TreemapPaneStatus st_out;
        tm_fill_pane_status(state, state->active_pane, &st_out);
        MemoryCopy(dst, &st_out, sizeof st_out);
        if (out_size) *out_size = sizeof st_out;
        return 1;
    }
    return 0;
}

static void tm_ensure_root_and_defaults(AppState *state, const ProjectView *v) {
    u64 rh = tm_hash_cstr(FNV1A_64_OFFSET, v->root);
    if (state->root_hash != 0 && state->root_hash != rh) {
        for (i32 i = 0; i < TM_INSTANCES_MAX; ++i) {
            state->pane_zoom[i] = 0;
            state->pane_hover[i] = -1;
        }
        state->hidden_count = 0;
    }
    state->root_hash = rh;

    if (state->opt_git_diff_intensity <= 0.0f) {
        state->opt_git_diff_intensity = 1.0f;
        state->opt_git_diff_log_scale = 1;
        state->opt_git_diff_center_hue = 68.0f;
        state->opt_git_diff_center_chroma = 0.115f;
        state->opt_chroma_boost = 1.0f;
        state->opt_anim_speed = 1.0f;
        tm_sync_opt_from_state(state);
    } else if (g_tm_opt.git_diff_intensity <= 0.0f) {
        tm_sync_opt_from_state(state);
    }
}

/* Inline controls rendered directly inside ManagerC's single 32px pane header row. */
i32 plugin_draw_header(AppState *state, App *app, PluginPaneHeaderParams *params) {
    if (!state || !app || !params) return 0;
    const ProjectAPI *api = app->host ? app->host->project : NULL;
    const ProjectView *v = api ? api->view : NULL;
    if (!v) return 0;

    g_tm_app = app;
    i32 pane_index = Clamp(0, (i32)params->instance_id, TM_INSTANCES_MAX - 1);
    i32 is_primary = params->is_primary != 0;
    i32 locked = params->locked != 0;
    i32 can_back = g_tm_ctx.host_bridge ? g_tm_ctx.can_back : 0;
    i32 can_fwd = g_tm_ctx.host_bridge ? g_tm_ctx.can_fwd : 0;
    state->active_pane = pane_index;
    if (is_primary) state->primary_pane = pane_index;
    if (locked && g_tm_ov_open_pane == pane_index) g_tm_ov_open_pane = -1;

    tm_ensure_root_and_defaults(state, v);

    i32 cur_zoom = state->pane_zoom[pane_index];
    if (cur_zoom < 0 || cur_zoom >= v->tree_count) cur_zoom = 0;
    state->pane_zoom[pane_index] = cur_zoom;

    i32 chain[PROJECT_TREE_DEPTH_MAX + 2];
    i32 depth = 0;
    i32 cur = cur_zoom;
    while (cur > 0 && cur < v->tree_count && depth < PROJECT_TREE_DEPTH_MAX + 2) {
        chain[depth++] = cur;
        i32 p = v->tree[cur].parent;
        if (p < 0 || p >= cur) break;
        cur = p;
    }

    const char *root_base = v->root;
    i32 rpos = tm_basename_pos(v->root);
    if (rpos > 0 && v->root[rpos]) root_base = v->root + rpos;
    const char *root_label = *root_base ? root_base : "/";

    i32 full_crumbs_w = (i32)ui_measure_text(app, depth == 0 ? FONT_BOLD : FONT_REGULAR, root_label, -1) + 12;
    for (i32 i = depth - 1; i >= 0; --i) {
        full_crumbs_w += 4 + (i32)ui_measure_text(app, i == 0 ? FONT_BOLD : FONT_REGULAR, tm_node_name(v, chain[i]), -1) + 24;
    }
    TmToolbarPlan plan = tm_plan_toolbar(params->middle_budget, full_crumbs_w, state->hidden_count);
    g_tm_pane_plan[pane_index] = plan;

    char wkey[64];
    if (plan.show_nav) {
        tm_widget_key(wkey, is_primary, pane_index, "tm_back");
        UIWidget *back_btn = ui_button(app, wkey, "");
        ui_apply_role(back_btn, UI_ROLE_QUIET);
        back_btn->width = ui_px(24);
        back_btn->height = ui_px(24);
        back_btn->pad_x = 0.0f;
        back_btn->pad_y = 0.0f;
        back_btn->icon = UI_ICON_CHEVRON_LEFT;
        back_btn->tooltip = can_back ? "Back in navigation history\nAlt+Left or Mouse Back"
                                     : "No previous location in history";
        if (locked || !can_back) {
            back_btn->flags |= UI_DISABLED;
            back_btn->color = TM_DIM_FG;
        }
        if (ui_clicked(app, back_btn)) {
            tm_push_action(TM_ACTION_NAV_BACK, pane_index, -1, cur_zoom, "");
        }

        tm_widget_key(wkey, is_primary, pane_index, "tm_forward");
        UIWidget *fwd_btn = ui_button(app, wkey, "");
        ui_apply_role(fwd_btn, UI_ROLE_QUIET);
        fwd_btn->width = ui_px(24);
        fwd_btn->height = ui_px(24);
        fwd_btn->pad_x = 0.0f;
        fwd_btn->pad_y = 0.0f;
        fwd_btn->icon = UI_ICON_CHEVRON_RIGHT;
        fwd_btn->tooltip = can_fwd ? "Forward in navigation history\nAlt+Right or Mouse Forward"
                                   : "No forward location in history";
        if (locked || !can_fwd) {
            fwd_btn->flags |= UI_DISABLED;
            fwd_btn->color = TM_DIM_FG;
        }
        if (ui_clicked(app, fwd_btn)) {
            tm_push_action(TM_ACTION_NAV_FORWARD, pane_index, -1, cur_zoom, "");
        }
    }

    if (plan.show_full_crumbs) {
        tm_widget_key(wkey, is_primary, pane_index, "tm_crumb_root");
        UIWidget *rb = ui_button(app, wkey, "%s", root_label);
        ui_apply_role(rb, UI_ROLE_QUIET);
        rb->width = ui_text_size();
        rb->height = ui_px(24);
        rb->pad_x = 5.0f;
        rb->pad_y = 2.0f;
        if (depth > 0) {
            ui_tooltip(app, rb, "Zoom out to project root\n%s", v->root);
        } else {
            rb->flags |= UI_BOLD;
            rb->color = TM_LIGHT_FG;
            ui_tooltip(app, rb, "Project root\n%s", v->root);
        }
        if (locked) rb->flags |= UI_DISABLED;
        if (ui_clicked(app, rb) && cur_zoom != 0) {
            tm_request_zoom(app, state, pane_index, 0, cur_zoom);
            cur_zoom = 0;
        }

        for (i32 i = depth - 1; i >= 0; --i) {
            i32 node_i = chain[i];
            char ckey[64];
            if (is_primary) cstr_fmt(ckey, sizeof ckey, "tm_crumb_%u", (u32)node_i);
            else cstr_fmt(ckey, sizeof ckey, "p%d_tm_crumb_%u", pane_index, (u32)node_i);
            const char *cname = tm_node_name(v, node_i);
            UIWidget *cb = ui_button(app, ckey, "/ %s", cname);
            ui_apply_role(cb, UI_ROLE_QUIET);
            cb->width = ui_text_size();
            cb->height = ui_px(24);
            cb->pad_x = 5.0f;
            cb->pad_y = 2.0f;
            if (i > 0) {
                ui_tooltip(app, cb, "Zoom to folder %s", cname);
            } else {
                cb->flags |= UI_BOLD;
                cb->color = TM_LIGHT_FG;
                char cur_path[512];
                tm_relpath(v, node_i, cur_path, (i32)sizeof(cur_path));
                ui_tooltip(app, cb, "Current zoomed folder\n%s", cur_path);
            }
            if (locked) cb->flags |= UI_DISABLED;
            if (ui_clicked(app, cb) && cur_zoom != node_i) {
                tm_request_zoom(app, state, pane_index, node_i, cur_zoom);
                cur_zoom = node_i;
            }
        }
        tm_widget_key(wkey, is_primary, pane_index, "tm_sp");
        ui_label(app, wkey, "")->width = ui_fill();
    } else if (plan.show_compact_crumb) {
        const char *compact_label = depth > 0 ? tm_node_name(v, chain[0]) : root_label;
        tm_widget_key(wkey, is_primary, pane_index, "tm_crumb_root");
        UIWidget *rb = ui_button(app, wkey, "%s%s", depth > 0 ? "\xe2\x80\xa6 / " : "", compact_label);
        ui_apply_role(rb, UI_ROLE_QUIET);
        rb->width = ui_fill();
        rb->height = ui_px(24);
        rb->pad_x = 4.0f;
        rb->pad_y = 2.0f;
        rb->flags |= UI_ELLIPSIS | UI_BOLD | UI_ALIGN_LEFT;
        rb->color = TM_LIGHT_FG;
        if (depth > 0) {
            char cur_path[512];
            tm_relpath(v, cur_zoom, cur_path, (i32)sizeof(cur_path));
            ui_tooltip(app, rb, "%s\nClick to return to project root", cur_path);
        } else {
            ui_tooltip(app, rb, "Project root\n%s", v->root);
        }
        if (locked) rb->flags |= UI_DISABLED;
        if (ui_clicked(app, rb) && cur_zoom != 0) {
            tm_request_zoom(app, state, pane_index, 0, cur_zoom);
            cur_zoom = 0;
        }
    } else {
        tm_widget_key(wkey, is_primary, pane_index, "tm_sp");
        ui_label(app, wkey, "")->width = ui_fill();
    }

    i32 pane_live_color = Clamp(0, state->pane_color[pane_index], COLOR_MODE_COUNT - 1);
    i32 pane_live_metric = Clamp(0, state->pane_metric[pane_index], METRIC_COUNT - 1);

    if (plan.show_color) {
        if (is_primary) cstr_fmt(wkey, sizeof wkey, "color_mode");
        else cstr_fmt(wkey, sizeof wkey, "p%d_color", pane_index);
        UIWidget *cdd = ui_dropdown(app, wkey, &state->pane_color[pane_index], &pane_live_color,
                                    COLOR_LABELS, COLOR_MODE_COUNT);
        cdd->width = ui_px((f32)plan.color_w);
        cdd->height = ui_px(24.0f);
        cdd->pad_x = 7.0f;
        cdd->pad_y = 2.0f;
        cdd->tooltip = "Treemap color lens\nHover options for live preview";
        if (locked) cdd->flags |= UI_DISABLED;
    }

    if (plan.show_metric) {
        if (is_primary) cstr_fmt(wkey, sizeof wkey, "metric");
        else cstr_fmt(wkey, sizeof wkey, "p%d_metric", pane_index);
        i32 ui_metric = tm_metric_to_ui(state->pane_metric[pane_index]);
        i32 ui_live_metric = ui_metric;
        UIWidget *mdd = ui_dropdown(app, wkey, &ui_metric, &ui_live_metric,
                                    TM_UI_METRIC_LABELS, TM_UI_METRIC_COUNT);
        mdd->width = ui_px((f32)plan.metric_w);
        mdd->height = ui_px(24.0f);
        mdd->pad_x = 7.0f;
        mdd->pad_y = 2.0f;
        mdd->tooltip = "Treemap tile area metric (Code lines / Bytes)\nHover options for live preview";
        if (locked) mdd->flags |= UI_DISABLED;
        if (ui_signal(app, mdd).changed) {
            i32 next_metric = tm_metric_from_ui(ui_metric);
            if (next_metric != state->pane_metric[pane_index]) {
                undo_push(app, &state->pane_metric[pane_index], sizeof(state->pane_metric[pane_index]));
                state->pane_metric[pane_index] = next_metric;
                undo_commit(app);
            }
        }
        pane_live_metric = (ui_live_metric != tm_metric_to_ui(state->pane_metric[pane_index]))
                         ? tm_metric_from_ui(ui_live_metric)
                         : state->pane_metric[pane_index];
    }

    if (plan.show_hidden_btn && state->hidden_count > 0) {
        tm_widget_key(wkey, is_primary, pane_index, "tm_hidden_btn");
        i32 hpop = (g_tm_hidden_pop_pane == pane_index);
        UIWidget *hbtn = ui_button(app, wkey, "Hidden (%d)", state->hidden_count);
        ui_apply_role(hbtn, UI_ROLE_QUIET);
        hbtn->width = ui_text_size();
        hbtn->height = ui_px(24);
        hbtn->pad_x = 6.0f;
        hbtn->pad_y = 2.0f;
        if (hpop) {
            hbtn->background = TM_EDGE_BG;
            hbtn->border = ui_theme()->border;
            hbtn->color = TM_LIGHT_FG;
        }
        hbtn->tooltip = "View or restore hidden files and folders";
        if (locked) hbtn->flags |= UI_DISABLED;
        if (ui_clicked(app, hbtn)) {
            if (hpop) {
                g_tm_hidden_pop_pane = -1;
            } else {
                g_tm_hidden_pop_pane = pane_index;
                g_tm_hidden_pop_just_opened = 1;
            }
        }
    }

    if (plan.show_toggles) {
        tm_widget_key(wkey, is_primary, pane_index, "binaries_toggle");
        UIWidget *bbtn = ui_button(app, wkey, "Binaries");
        ui_apply_role(bbtn, UI_ROLE_CHECKBOX);
        bbtn->width = ui_px(82);
        bbtn->height = ui_px(24);
        bbtn->pad_x = 5.0f;
        bbtn->pad_y = 2.0f;
        bbtn->flags |= UI_ELLIPSIS;
        if (!state->pane_hide_binaries[pane_index]) bbtn->flags |= UI_CHECKED;
        bbtn->tooltip = state->pane_hide_binaries[pane_index]
                        ? "Binary files hidden\nCheck to include binaries in Bytes mode"
                        : "Binary files shown in Bytes mode\nUncheck to hide all binaries";
        if (locked) bbtn->flags |= UI_DISABLED;
        if (ui_clicked(app, bbtn)) {
            undo_push(app, &state->pane_hide_binaries[pane_index], sizeof(state->pane_hide_binaries[pane_index]));
            state->pane_hide_binaries[pane_index] = !state->pane_hide_binaries[pane_index];
            undo_commit(app);
        }

        tm_widget_key(wkey, is_primary, pane_index, "wrappers_toggle");
        UIWidget *wbtn = ui_button(app, wkey, "Folders");
        ui_apply_role(wbtn, UI_ROLE_CHECKBOX);
        wbtn->width = ui_px(78);
        wbtn->height = ui_px(24);
        wbtn->pad_x = 5.0f;
        wbtn->pad_y = 2.0f;
        wbtn->flags |= UI_ELLIPSIS;
        if (!state->pane_hide_wrappers[pane_index]) wbtn->flags |= UI_CHECKED;
        wbtn->tooltip = state->pane_hide_wrappers[pane_index]
                        ? "Flat file view (folder wrappers hidden)\nCheck to group files in folders"
                        : "Nested folder frames enabled\nUncheck to flatten all files";
        if (locked) wbtn->flags |= UI_DISABLED;
        if (ui_clicked(app, wbtn)) {
            undo_push(app, &state->pane_hide_wrappers[pane_index], sizeof(state->pane_hide_wrappers[pane_index]));
            state->pane_hide_wrappers[pane_index] = !state->pane_hide_wrappers[pane_index];
            undo_commit(app);
        }
    }

    if (g_tm_ctx.palette_preview_pane == pane_index) {
        if (g_tm_ctx.palette_preview_metric >= 0) {
            pane_live_metric = Clamp(0, g_tm_ctx.palette_preview_metric, METRIC_COUNT - 1);
        }
        if (g_tm_ctx.palette_preview_color >= 0) {
            pane_live_color = Clamp(0, g_tm_ctx.palette_preview_color, COLOR_MODE_COUNT - 1);
        }
    }
    state->pane_preview_metric[pane_index] = pane_live_metric;
    state->pane_preview_color[pane_index] = pane_live_color;

    TreemapCache *tm = tm_slot_for_pane(pane_index);
    i32 is_preview = (pane_live_metric != state->pane_metric[pane_index]) ||
                     (pane_live_color != state->pane_color[pane_index]);
    if (!plan.show_overflow && plan.spare_w >= 145 && tm->view == v) {
        char total_buf[48];
        tm_format_metric((u32)tm->root_total, pane_live_metric, total_buf, (i32)sizeof(total_buf));
        tm_widget_key(wkey, is_primary, pane_index, "tm_summary");
        UIWidget *summary = ui_label(app, wkey, "%d files  \xc2\xb7  %s%s%s%s",
                                     tm->file_count, total_buf,
                                     is_preview ? "  [preview]" : "",
                                     v->tree_scanning ? "  [scanning\xe2\x80\xa6]" : "",
                                     v->tree_truncated ? "  [capped]" : "");
        summary->width = ui_text_size();
        summary->height = ui_px(24);
        summary->padding = 4;
        summary->color = is_preview ? ui_theme()->focus_border : TM_MUTED_FG;
        ui_tooltip(app, summary, "%d visible files totaling %s", tm->file_count, total_buf);
    }

    if (plan.show_overflow) {
        cstr_fmt(wkey, sizeof wkey, "p%d_tm_more", pane_index);
        i32 ov_open = g_tm_ctx.host_bridge ? (g_tm_ctx.tm_options_open_pane == pane_index)
                                           : (g_tm_ov_open_pane == pane_index);
        UIWidget *mbtn = ui_button(app, wkey, "");
        ui_apply_role(mbtn, UI_ROLE_QUIET);
        mbtn->width = ui_px(24);
        mbtn->height = ui_px(24);
        mbtn->pad_x = 0.0f;
        mbtn->pad_y = 0.0f;
        mbtn->icon = UI_ICON_MORE;
        if (ov_open) {
            mbtn->background = TM_EDGE_BG;
            mbtn->border = ui_theme()->border;
            mbtn->color = TM_LIGHT_FG;
        }
        mbtn->tooltip = "Treemap options & lens settings";
        if (locked) mbtn->flags |= UI_DISABLED;
        if (ui_clicked(app, mbtn)) {
            if (g_tm_ctx.host_bridge) {
                tm_push_action(TM_ACTION_TOGGLE_TM_OPTIONS, pane_index, -1, cur_zoom, "");
            } else if (ov_open) {
                g_tm_ov_open_pane = -1;
            } else {
                g_tm_ov_open_pane = pane_index;
                g_tm_ov_just_opened = 1;
            }
        }
    }
    return 1;
}

void plugin_draw_pane_ex(AppState *state, App *app, PluginPaneParams *params) {
    if (!state || !app || !params) return;
    const ProjectAPI *api = app->host ? app->host->project : NULL;
    const ProjectView *v = api ? api->view : NULL;
    if (!v) {
        ui_label(app, "tm_empty", "No project loaded");
        return;
    }

    g_tm_app = app;
    i32 pane_index = Clamp(0, (i32)params->instance_id, TM_INSTANCES_MAX - 1);
    i32 is_primary = params->is_primary != 0;
    i32 locked = params->locked != 0;
    i32 can_interact = params->can_interact != 0;
    i32 can_back = g_tm_ctx.host_bridge ? g_tm_ctx.can_back : 0;
    i32 can_fwd = g_tm_ctx.host_bridge ? g_tm_ctx.can_fwd : 0;
    state->active_pane = pane_index;
    if (is_primary) state->primary_pane = pane_index;

    tm_ensure_root_and_defaults(state, v);

    i32 cur_zoom = state->pane_zoom[pane_index];
    if (cur_zoom < 0 || cur_zoom >= v->tree_count) cur_zoom = 0;
    state->pane_zoom[pane_index] = cur_zoom;

    TmToolbarPlan plan = g_tm_pane_plan[pane_index];
    if (!g_tm_ctx.host_bridge && g_tm_ov_open_pane == pane_index && plan.show_overflow && !locked) {
        tm_draw_overflow_popup(app, state, pane_index, cur_zoom, can_back, can_fwd,
                               &plan, params->x, params->y, params->w);
    }

    i32 pane_live_metric = Clamp(0, state->pane_preview_metric[pane_index], METRIC_COUNT - 1);
    i32 pane_live_color = Clamp(0, state->pane_preview_color[pane_index], COLOR_MODE_COUNT - 1);
    i32 is_preview = (pane_live_metric != state->pane_metric[pane_index]) ||
                     (pane_live_color != state->pane_color[pane_index]);

    TreemapCache *tm = tm_slot_for_pane(pane_index);
    i32 emit_readout_bar = g_tm_ctx.host_bridge ? 0 : 1;
    i32 readout_h = emit_readout_bar ? 26 : 0;
    i32 cx = params->x + 4;
    i32 cy = params->y + 4;
    i32 cw = Max(1, params->w - 8);
    i32 ch = Max(1, params->h - readout_h - 8);

    tm_rebuild_layout(app, tm, v, state, cur_zoom, pane_live_metric, pane_live_color,
                      state->pane_hide_wrappers[pane_index], state->pane_hide_binaries[pane_index],
                      cx, cy, cw, ch);
    tm_anim_step(tm, v, app->input.dt);
    state->pane_tiles[pane_index] = tm->tile_count;
    tm_find_eval_tiles(tm, v);

    char wkey[64];
    tm_widget_key(wkey, is_primary, pane_index, "tm_canvas");
    UIWidget *canvas = ui_column(app, wkey);
    canvas->width = ui_fill();
    canvas->height = ui_fill();
    canvas->padding = 4;
    canvas->flags |= UI_DRAW_BACKGROUND | UI_INTERACTIVE;
    canvas->background = ui_theme()->canvas_bg;
    ui_custom_draw(app, canvas, tm_custom_draw, NULL, 0);
    canvas->draw_data = tm;

    if (is_primary) {
        state->click_age = Min(10.0f, state->click_age + Clamp(0.0f, app->input.dt, 0.1f));
    }
    tm_handle_canvas_input(app, state, api, tm, pane_index, cur_zoom, pane_live_color,
                           cx, cy, cw, ch, can_interact, canvas);

    if (g_tm_hidden_pop_pane == pane_index) {
        tm_draw_hidden_popover(app, state, v, pane_index, is_primary,
                               params->x, params->y, params->w, locked);
    }
    tm_draw_find_bar(app, state, api, pane_index, cur_zoom, pane_live_color,
                     params->x, params->y, params->w, locked);

    const char *root_base = v->root;
    i32 rpos = tm_basename_pos(v->root);
    if (rpos > 0 && v->root[rpos]) root_base = v->root + rpos;
    tm_update_readout_and_tooltip(app, api, tm, pane_index, is_primary, params->w, readout_h, root_base,
                                  pane_live_metric, pane_live_color, can_interact, locked, is_preview,
                                  emit_readout_bar);

    tm_diff_tip_emit_floating(app, pane_index, locked,
                              g_tm_ctx.outer_ov_open || g_tm_ov_open_pane >= 0 ||
                              g_tm_hidden_pop_pane >= 0);
    i32 find_pulsing = (g_tm_find.active && g_tm_find.pane_index == pane_index &&
                        g_tm_find.query[0] != '\0' && g_tm_find.match_count > 0);
    params->want_redraw = (g_tm_any_animating || tm_diff_tip_needs_redraw() || find_pulsing) ? 1 : 0;
}

/* Standalone fallback for hosts that only call legacy plugin_draw_pane(). */
void plugin_draw_pane(AppState *state, App *app, i32 x, i32 y, i32 w, i32 h,
                      i32 hovered, i32 locked) {
    if (!state || !app) return;
    i32 bar_h = 30;
    UIWidget *bar = ui_row(app, "tm_bar");
    tm_style_widget(bar, 0, bar_h, 3, TM_CHROME_BG);
    bar->flags &= ~(u32)UI_DRAW_BACKGROUND;
    bar->gap = 4;
    ui_custom_draw(app, bar, tm_toolbar_bg_draw, NULL, 0);
    ui_begin(app, bar);
    PluginPaneHeaderParams hp = {
        .instance_id = 0,
        .pane_x = x,
        .pane_y = y,
        .pane_w = w,
        .middle_budget = Max(0, w - 8),
        .locked = locked,
        .is_primary = 1,
        .inline_splits = 1,
    };
    plugin_draw_header(state, app, &hp);
    ui_end(app);

    PluginPaneParams pp = {
        .x = x,
        .y = y + bar_h,
        .w = w,
        .h = Max(1, h - bar_h),
        .instance_id = 0,
        .hovered = hovered,
        .locked = locked,
        .is_primary = 1,
        .can_interact = !locked,
        .want_redraw = 0,
    };
    plugin_draw_pane_ex(state, app, &pp);
}

void draw(App *app, AppState *state) {
    (void)app;
    (void)state;
}
