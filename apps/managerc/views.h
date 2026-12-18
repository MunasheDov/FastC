#ifndef MANAGERC_VIEWS_H
#define MANAGERC_VIEWS_H

#include "tree_util.h"
#include "panel_chrome.h"

enum {
    PANE_MAX = 15,
    TAB_MAX = 24,
    PANE_HEADER_HEIGHT = 32,
    PANE_TAB_HEIGHT = 26,
};

typedef enum {
    PANE_EMPTY = 0,
    PANE_LEAF = 1,
    PANE_SPLIT_H = 2,
    PANE_SPLIT_V = 3,
    PANE_FLOATING = 4,
} PaneKind;

static int pane_is_leaf_kind(int kind) {
    return kind == PANE_LEAF || kind == PANE_FLOATING;
}

typedef enum {
    VIEW_SOURCE = 0,
    VIEW_GIT_DIFF = 1,
    VIEW_METRICS_TABLE = 2,
    VIEW_FILES = 3,
    VIEW_DECISIONS = 4,
    VIEW_KIND_COUNT = 5,
} ViewKind;

static const char *const VIEW_LABELS[VIEW_KIND_COUNT] = {
    "Source",
    "Git Diff",
    "Metrics Table",
    "Files",
    "Decisions",
};

enum {
    VIEW_PLUGINS_MAX = 2048,
    VIEW_TOTAL_MAX = VIEW_KIND_COUNT + VIEW_PLUGINS_MAX,
};

typedef struct {
    int count;
    int total_views;
    char names[VIEW_PLUGINS_MAX][64];
    char labels[VIEW_PLUGINS_MAX][80];
    const char *dropdown_labels[VIEW_TOTAL_MAX];
} DynamicViewRegistry;

static DynamicViewRegistry g_view_registry;

static void views_refresh_plugins(App *app) {
    for (int index = 0; index < VIEW_KIND_COUNT; ++index) {
        g_view_registry.dropdown_labels[index] = VIEW_LABELS[index];
    }
    g_view_registry.count = 0;
    if (app && app->host && app->host->plugin_info) {
        for (i32 slot = 0; g_view_registry.count < VIEW_PLUGINS_MAX; ++slot) {
            char pname[64];
            i32 has_draw = 0;
            if (!app->host->plugin_info(slot, pname, sizeof(pname), &has_draw)) break;
            if (!has_draw || !pname[0]) continue;
            int idx = g_view_registry.count++;
            StrBuf nb = sb_from_buf(g_view_registry.names[idx], sizeof(g_view_registry.names[idx]));
            sb_cstr(&nb, pname);
            StrBuf lb = sb_from_buf(g_view_registry.labels[idx], sizeof(g_view_registry.labels[idx]));
            int cap_next = 1;
            for (const char *p = pname; *p; ++p) {
                char ch = *p;
                if (ch == '_' || ch == '-') {
                    sb_char(&lb, ' ');
                    cap_next = 1;
                } else {
                    if (cap_next && ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
                    sb_char(&lb, ch);
                    cap_next = 0;
                }
            }
            g_view_registry.dropdown_labels[VIEW_KIND_COUNT + idx] = g_view_registry.labels[idx];
        }
    }
    g_view_registry.total_views = VIEW_KIND_COUNT + g_view_registry.count;
}

static const char *view_plugin_name_for_kind(int view_kind) {
    int idx = view_kind - VIEW_KIND_COUNT;
    if (idx < 0 || idx >= g_view_registry.count) return NULL;
    return g_view_registry.names[idx];
}

static int view_find_plugin_kind(const char *name) {
    if (!name || !name[0]) return -1;
    for (int idx = 0; idx < g_view_registry.count; ++idx) {
        if (cstr_match(g_view_registry.names[idx], name)) {
            return VIEW_KIND_COUNT + idx;
        }
    }
    return -1;
}

static int view_kind_treemap(void) {
    return view_find_plugin_kind("treemap");
}

static int view_default_kind(void) {
    int tm = view_kind_treemap();
    return tm >= 0 ? tm : VIEW_FILES;
}

static int pane_is_treemap_view(int view_kind) {
    int tm = view_kind_treemap();
    return tm >= 0 && view_kind == tm;
}

typedef struct {
    int rect_x[PANE_MAX];
    int rect_y[PANE_MAX];
    int rect_w[PANE_MAX];
    int rect_h[PANE_MAX];
    int div_x[PANE_MAX];
    int div_y[PANE_MAX];
    int div_w[PANE_MAX];
    int div_h[PANE_MAX];
    int div_hot[PANE_MAX];
    int div_vertical[PANE_MAX];
    int leaf_order[PANE_MAX];
    int leaf_count;
    int split_order[PANE_MAX];
    int split_count;
} WorkspaceLayout;

static WorkspaceLayout g_workspace;

typedef struct {
    int hot;
    int vertical;
} PaneSplitterDraw;

static void pane_splitter_draw(App *app, DrawRect bounds, void *data) {
    const PaneSplitterDraw *info = (const PaneSplitterDraw *)data;
    int hot = info ? info->hot : 0;
    int vertical = info ? info->vertical : 1;
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, PANEL_BG);
    DrawColor line = hot ? (DrawColor){82, 146, 224, 255} : SEAM_BG;
    DrawColor dot = hot ? (DrawColor){164, 206, 250, 255} : (DrawColor){74, 84, 100, 255};
    if (vertical) {
        int center_x = bounds.x + bounds.w / 2;
        int center_y = bounds.y + bounds.h / 2;
        app_rect(app, (f32)center_x, (f32)bounds.y, hot ? 2.0f : 1.0f, (f32)bounds.h, line);
        for (int index = -2; index <= 2; ++index) {
            app_rect(app, (f32)(center_x - 1), (f32)(center_y + index * 5), 2.0f, 2.0f, dot);
        }
    } else {
        int center_x = bounds.x + bounds.w / 2;
        int center_y = bounds.y + bounds.h / 2;
        app_rect(app, (f32)bounds.x, (f32)center_y, (f32)bounds.w, hot ? 2.0f : 1.0f, line);
        for (int index = -2; index <= 2; ++index) {
            app_rect(app, (f32)(center_x + index * 5), (f32)(center_y - 1), 2.0f, 2.0f, dot);
        }
    }
}

static void pane_undo_push(App *app, AppState *state) {
    undo_push(app, &state->show_source, sizeof(state->show_source));
    undo_push(app, &state->source_split, sizeof(state->source_split));
    undo_push(app, &state->source_focus, sizeof(state->source_focus));
    undo_push(app, &state->pane_initialized, sizeof(state->pane_initialized));
    undo_push(app, &state->pane_root, sizeof(state->pane_root));
    undo_push(app, &state->active_pane, sizeof(state->active_pane));
    undo_push(app, &state->pane_leaf_count, sizeof(state->pane_leaf_count));
    undo_push(app, state->pane_kind, sizeof(state->pane_kind));
    undo_push(app, state->pane_parent, sizeof(state->pane_parent));
    undo_push(app, state->pane_left, sizeof(state->pane_left));
    undo_push(app, state->pane_right, sizeof(state->pane_right));
    undo_push(app, state->pane_ratio, sizeof(state->pane_ratio));
    undo_push(app, state->pane_view, sizeof(state->pane_view));
    undo_push(app, state->pane_preview_view, sizeof(state->pane_preview_view));
    undo_push(app, state->pane_metric, sizeof(state->pane_metric));
    undo_push(app, state->pane_color, sizeof(state->pane_color));
    undo_push(app, state->pane_zoom, sizeof(state->pane_zoom));
    undo_push(app, state->pane_hide_wrappers, sizeof(state->pane_hide_wrappers));
    undo_push(app, state->pane_hide_binaries, sizeof(state->pane_hide_binaries));
    undo_push(app, state->pane_scroll, sizeof(state->pane_scroll));
    undo_push(app, state->pane_sort_col, sizeof(state->pane_sort_col));
    undo_push(app, state->pane_sort_desc, sizeof(state->pane_sort_desc));
    undo_push(app, state->tab_path_hash, sizeof(state->tab_path_hash));
    undo_push(app, &state->tab_initialized, sizeof(state->tab_initialized));
    undo_push(app, &state->tab_next_order, sizeof(state->tab_next_order));
    undo_push(app, state->tab_pane, sizeof(state->tab_pane));
    undo_push(app, state->tab_view, sizeof(state->tab_view));
    undo_push(app, state->tab_node, sizeof(state->tab_node));
    undo_push(app, state->tab_scroll, sizeof(state->tab_scroll));
    undo_push(app, state->tab_order, sizeof(state->tab_order));
    undo_push(app, state->pane_active_tab, sizeof(state->pane_active_tab));
    undo_push(app, state->pane_float_x, sizeof(state->pane_float_x));
    undo_push(app, state->pane_float_y, sizeof(state->pane_float_y));
    undo_push(app, state->pane_float_w, sizeof(state->pane_float_w));
    undo_push(app, state->pane_float_h, sizeof(state->pane_float_h));
    undo_push(app, state->pane_float_z, sizeof(state->pane_float_z));
    undo_push(app, &state->float_next_z, sizeof(state->float_next_z));
    undo_push(app, &state->closed_tab_count, sizeof(state->closed_tab_count));
    undo_push(app, state->closed_tab_hash, sizeof(state->closed_tab_hash));
    undo_push(app, state->closed_tab_view, sizeof(state->closed_tab_view));
    undo_push(app, state->closed_tab_node, sizeof(state->closed_tab_node));
    undo_push(app, state->closed_tab_pane, sizeof(state->closed_tab_pane));
}

static int pane_collect_floating_sorted(const AppState *state, int out_panes[PANE_MAX]) {
    int count = 0;
    for (int i = 0; i < PANE_MAX; ++i) {
        if (state->pane_kind[i] == PANE_FLOATING) {
            out_panes[count++] = i;
        }
    }
    for (int i = 1; i < count; ++i) {
        int key = out_panes[i];
        int key_z = state->pane_float_z[key];
        int j = i - 1;
        while (j >= 0 && (state->pane_float_z[out_panes[j]] > key_z ||
                          (state->pane_float_z[out_panes[j]] == key_z && out_panes[j] > key))) {
            out_panes[j + 1] = out_panes[j];
            j--;
        }
        out_panes[j + 1] = key;
    }
    return count;
}

static int pane_count_floating(const AppState *state) {
    int count = 0;
    for (int i = 0; i < PANE_MAX; ++i) {
        if (state->pane_kind[i] == PANE_FLOATING) count++;
    }
    return count;
}

static int pane_hit_floating(const AppState *state, int mx, int my) {
    int fpanes[PANE_MAX];
    int fcnt = pane_collect_floating_sorted(state, fpanes);
    for (int i = fcnt - 1; i >= 0; --i) {
        int p = fpanes[i];
        int fx = state->pane_float_x[p];
        int fy = state->pane_float_y[p];
        int fw = state->pane_float_w[p];
        int fh = state->pane_float_h[p];
        if (mx >= fx && mx < fx + fw && my >= fy && my < fy + fh) return p;
    }
    return -1;
}

static void pane_raise_floating(AppState *state, int pane_index) {
    if (pane_index < 0 || pane_index >= PANE_MAX || state->pane_kind[pane_index] != PANE_FLOATING) return;
    int max_z = state->float_next_z;
    for (int i = 0; i < PANE_MAX; ++i) {
        if (state->pane_kind[i] == PANE_FLOATING && state->pane_float_z[i] > max_z) {
            max_z = state->pane_float_z[i];
        }
    }
    if (state->pane_float_z[pane_index] < max_z || max_z == 0) {
        state->float_next_z = max_z + 1;
        state->pane_float_z[pane_index] = state->float_next_z;
    }
}

static void pane_clamp_floating(AppState *state, int min_x, int min_y, int area_w, int area_h) {
    int max_w = Max(260, area_w - 16);
    int max_h = Max(180, area_h - 16);
    for (int i = 0; i < PANE_MAX; ++i) {
        if (state->pane_kind[i] != PANE_FLOATING) continue;
        int w = Clamp(260, state->pane_float_w[i] > 0 ? state->pane_float_w[i] : 540, max_w);
        int h = Clamp(180, state->pane_float_h[i] > 0 ? state->pane_float_h[i] : 400, max_h);
        int x = Clamp(min_x + 4, state->pane_float_x[i], Max(min_x + 4, min_x + area_w - w - 4));
        int y = Clamp(min_y + 4, state->pane_float_y[i], Max(min_y + 4, min_y + area_h - h - 4));
        state->pane_float_x[i] = x;
        state->pane_float_y[i] = y;
        state->pane_float_w[i] = w;
        state->pane_float_h[i] = h;
    }
}

static int pane_first_leaf(const AppState *state, int start_node) {
    int current = start_node;
    int guard = 0;
    while (current >= 0 && current < PANE_MAX && guard++ < PANE_MAX) {
        if (state->pane_kind[current] == PANE_LEAF) return current;
        if (state->pane_kind[current] == PANE_SPLIT_H || state->pane_kind[current] == PANE_SPLIT_V) {
            current = state->pane_left[current];
        } else {
            break;
        }
    }
    return -1;
}

static int pane_find_view(const AppState *state, int view_kind) {
    if (!state->pane_initialized) return -1;
    FASTC_ASSERT(state->pane_root >= 0 && state->pane_root < PANE_MAX);
    int stack[PANE_MAX];
    int top = 0;
    stack[top++] = state->pane_root;
    int guard = 0;
    while (top > 0) {
        FASTC_ASSERT(guard++ < PANE_MAX * 2);
        int node = stack[--top];
        FASTC_ASSERT(node >= 0 && node < PANE_MAX);
        int kind = state->pane_kind[node];
        if (kind == PANE_LEAF) {
            if (state->pane_view[node] == view_kind) return node;
        } else if (kind == PANE_SPLIT_H || kind == PANE_SPLIT_V) {
            FASTC_ASSERT(top + 2 <= PANE_MAX);
            stack[top++] = state->pane_right[node];
            stack[top++] = state->pane_left[node];
        }
    }
    int fpanes[PANE_MAX];
    int fcnt = pane_collect_floating_sorted(state, fpanes);
    for (int i = fcnt - 1; i >= 0; --i) {
        int p = fpanes[i];
        if (state->pane_view[p] == view_kind) return p;
    }
    return -1;
}

static int pane_primary_treemap(const AppState *state) {
    int tm = view_kind_treemap();
    if (tm < 0) return -1;
    return pane_find_view(state, tm);
}

static int pane_count_tiled_leaves(const AppState *state) {
    if (!state->pane_initialized) return 0;
    FASTC_ASSERT(state->pane_root >= 0 && state->pane_root < PANE_MAX);
    int stack[PANE_MAX];
    int top = 0;
    int leaves = 0;
    stack[top++] = state->pane_root;
    int guard = 0;
    while (top > 0) {
        FASTC_ASSERT(guard++ < PANE_MAX * 2);
        int node = stack[--top];
        FASTC_ASSERT(node >= 0 && node < PANE_MAX);
        int kind = state->pane_kind[node];
        if (kind == PANE_LEAF) {
            leaves++;
        } else if (kind == PANE_SPLIT_H || kind == PANE_SPLIT_V) {
            FASTC_ASSERT(top + 2 <= PANE_MAX);
            stack[top++] = state->pane_right[node];
            stack[top++] = state->pane_left[node];
        }
    }
    return leaves;
}

static int pane_count_leaves(const AppState *state) {
    return pane_count_tiled_leaves(state) + pane_count_floating(state);
}

static int tab_alloc_slot(const AppState *state) {
    for (int i = 0; i < TAB_MAX; ++i) {
        if (state->tab_pane[i] < 0) return i;
    }
    return -1;
}

static int tab_collect_for_pane(const AppState *state, int pane_index, int out_tabs[TAB_MAX]) {
    int count = 0;
    if (pane_index < 0 || pane_index >= PANE_MAX) return 0;
    for (int i = 0; i < TAB_MAX; ++i) {
        if (state->tab_pane[i] == pane_index) out_tabs[count++] = i;
    }
    for (int i = 1; i < count; ++i) {
        int key = out_tabs[i];
        int key_ord = state->tab_order[key];
        int j = i - 1;
        while (j >= 0 && (state->tab_order[out_tabs[j]] > key_ord ||
                          (state->tab_order[out_tabs[j]] == key_ord && out_tabs[j] > key))) {
            out_tabs[j + 1] = out_tabs[j];
            j--;
        }
        out_tabs[j + 1] = key;
    }
    return count;
}

static int pane_tab_count(const AppState *state, int pane_index) {
    if (!state->tab_initialized || pane_index < 0 || pane_index >= PANE_MAX) return 1;
    int count = 0;
    for (int i = 0; i < TAB_MAX; ++i) {
        if (state->tab_pane[i] == pane_index) count++;
    }
    return count > 0 ? count : 1;
}

static void tab_free_for_pane(AppState *state, int pane_index) {
    for (int i = 0; i < TAB_MAX; ++i) {
        if (state->tab_pane[i] == pane_index) {
            state->tab_pane[i] = -1;
            state->tab_view[i] = 0;
            state->tab_node[i] = 0;
            state->tab_scroll[i] = 0;
            state->tab_order[i] = 0;
            state->tab_path_hash[i] = 0;
        }
    }
    if (pane_index >= 0 && pane_index < PANE_MAX) {
        state->pane_active_tab[pane_index] = -1;
    }
}

static int tab_attach_initial(AppState *state, int pane_index, int view_kind, int node_idx, u64 path_hash) {
    int slot = tab_alloc_slot(state);
    if (slot < 0) return -1;
    state->tab_pane[slot] = pane_index;
    state->tab_view[slot] = view_kind;
    state->tab_node[slot] = node_idx;
    state->tab_scroll[slot] = 0;
    state->tab_order[slot] = ++state->tab_next_order;
    state->tab_path_hash[slot] = path_hash;
    state->pane_active_tab[pane_index] = slot;
    return slot;
}

static void tab_ensure_init(AppState *state) {
    if (!state->tab_initialized) {
        for (int i = 0; i < TAB_MAX; ++i) {
            state->tab_pane[i] = -1;
            state->tab_view[i] = 0;
            state->tab_node[i] = 0;
            state->tab_scroll[i] = 0;
            state->tab_order[i] = 0;
            state->tab_path_hash[i] = 0;
        }
        for (int p = 0; p < PANE_MAX; ++p) {
            state->pane_active_tab[p] = -1;
        }
        state->tab_next_order = 0;
        state->tab_initialized = 1;
    }
    /* Free orphaned tabs whose owning pane is no longer a leaf. */
    for (int i = 0; i < TAB_MAX; ++i) {
        int owner = state->tab_pane[i];
        if (owner >= 0 && (owner >= PANE_MAX || !pane_is_leaf_kind(state->pane_kind[owner]))) {
            state->tab_pane[i] = -1;
            state->tab_path_hash[i] = 0;
        }
    }
    /* Ensure every active leaf pane owns >= 1 tab and pane_active_tab is valid. */
    for (int p = 0; p < PANE_MAX; ++p) {
        if (!pane_is_leaf_kind(state->pane_kind[p])) {
            state->pane_active_tab[p] = -1;
            continue;
        }
        int at = state->pane_active_tab[p];
        if (at < 0 || at >= TAB_MAX || state->tab_pane[at] != p) {
            int tabs[TAB_MAX];
            int cnt = tab_collect_for_pane(state, p, tabs);
            if (cnt > 0) {
                state->pane_active_tab[p] = tabs[0];
            } else {
                tab_attach_initial(state, p, state->pane_view[p],
                                   pane_is_treemap_view(state->pane_view[p]) ? state->pane_zoom[p] : 0, 0);
            }
        }
        at = state->pane_active_tab[p];
        if (at >= 0 && at < TAB_MAX && state->tab_pane[at] == p) {
            if (state->tab_view[at] != state->pane_view[p]) {
                state->tab_view[at] = state->pane_view[p];
            }
        }
    }
}

static void pane_sync_flags(AppState *state) {
    tab_ensure_init(state);
    state->pane_leaf_count = pane_count_leaves(state);
    int source_pane = pane_find_view(state, VIEW_SOURCE);
    state->show_source = source_pane >= 0 ? 1 : 0;
    if (!state->show_source) {
        state->source_focus = 0;
        state->finding = 0;
    }
    if (state->active_pane < 0 || state->active_pane >= PANE_MAX ||
        !pane_is_leaf_kind(state->pane_kind[state->active_pane])) {
        int fallback = pane_first_leaf(state, state->pane_root);
        state->active_pane = fallback >= 0 ? fallback : 0;
    }
}

static void pane_ensure_init(AppState *state) {
    if (state->pane_initialized && state->pane_root >= 0 && state->pane_root < PANE_MAX &&
        state->pane_kind[state->pane_root] != PANE_EMPTY) {
        pane_sync_flags(state);
        return;
    }
    int def_view = view_default_kind();
    if (state->metric == 0 && state->applied_prefs_revision == 0 && state->applied_options_revision == 0) {
        state->metric = METRIC_CODE_LINES;
        state->preview_metric = METRIC_CODE_LINES;
    }
    for (int index = 0; index < PANE_MAX; ++index) {
        state->pane_kind[index] = PANE_EMPTY;
        state->pane_parent[index] = -1;
        state->pane_left[index] = -1;
        state->pane_right[index] = -1;
        state->pane_ratio[index] = 0.5f;
        state->pane_view[index] = def_view;
        state->pane_preview_view[index] = def_view;
        state->pane_metric[index] = state->metric;
        state->pane_color[index] = state->color_mode;
        state->pane_zoom[index] = state->treemap_zoom;
        state->pane_hide_wrappers[index] = state->hide_wrappers;
        state->pane_hide_binaries[index] = state->hide_binaries;
        state->pane_scroll[index] = 0;
        state->pane_sort_col[index] = 1;
        state->pane_sort_desc[index] = 1;
    }
    state->pane_initialized = 1;
    state->pane_root = 0;
    state->pane_kind[0] = PANE_LEAF;
    state->pane_view[0] = def_view;
    state->pane_preview_view[0] = def_view;
    state->active_pane = 0;
    state->pane_drag_node = -1;
    state->float_drag_pane = -1;
    state->float_drag_mode = 0;
    state->float_next_z = 0;
    for (int index = 0; index < PANE_MAX; ++index) {
        state->pane_active_tab[index] = -1;
        state->pane_float_x[index] = 0;
        state->pane_float_y[index] = 0;
        state->pane_float_w[index] = 0;
        state->pane_float_h[index] = 0;
        state->pane_float_z[index] = 0;
    }
    state->tab_initialized = 0;
    if (state->show_source) {
        state->pane_kind[1] = PANE_SPLIT_H;
        state->pane_parent[1] = -1;
        state->pane_left[1] = 0;
        state->pane_right[1] = 2;
        state->pane_ratio[1] = 0.58f;
        state->pane_parent[0] = 1;
        state->pane_kind[2] = PANE_LEAF;
        state->pane_parent[2] = 1;
        state->pane_view[2] = VIEW_SOURCE;
        state->pane_preview_view[2] = VIEW_SOURCE;
        state->pane_root = 1;
    }
    pane_sync_flags(state);
}

static int pane_alloc_slot(const AppState *state, int exclude_slot) {
    for (int index = 0; index < PANE_MAX; ++index) {
        if (index != exclude_slot && state->pane_kind[index] == PANE_EMPTY) return index;
    }
    return -1;
}

static int pane_split_node(App *app, AppState *state, int target_node,
                           int split_kind, int new_view, float ratio) {
    pane_ensure_init(state);
    if (target_node < 0 || target_node >= PANE_MAX || state->pane_kind[target_node] == PANE_EMPTY)
        return -1;
    if (state->pane_kind[target_node] == PANE_FLOATING) target_node = state->pane_root;
    int split_slot = pane_alloc_slot(state, -1);
    if (split_slot < 0) return -1;
    int leaf_slot = pane_alloc_slot(state, split_slot);
    if (leaf_slot < 0) return -1;

    pane_undo_push(app, state);
    int old_parent = state->pane_parent[target_node];
    state->pane_kind[split_slot] = split_kind;
    state->pane_parent[split_slot] = old_parent;
    state->pane_left[split_slot] = target_node;
    state->pane_right[split_slot] = leaf_slot;
    state->pane_ratio[split_slot] = Clamp(0.15f, ratio, 0.85f);

    if (old_parent < 0) {
        state->pane_root = split_slot;
    } else if (state->pane_left[old_parent] == target_node) {
        state->pane_left[old_parent] = split_slot;
    } else {
        state->pane_right[old_parent] = split_slot;
    }
    state->pane_parent[target_node] = split_slot;

    int inherit = pane_is_leaf_kind(state->pane_kind[target_node]) ? target_node : state->active_pane;
    if (inherit < 0 || inherit >= PANE_MAX) inherit = 0;
    int max_views = Max(VIEW_KIND_COUNT, g_view_registry.total_views);
    state->pane_kind[leaf_slot] = PANE_LEAF;
    state->pane_parent[leaf_slot] = split_slot;
    state->pane_left[leaf_slot] = -1;
    state->pane_right[leaf_slot] = -1;
    state->pane_ratio[leaf_slot] = 0.5f;
    state->pane_view[leaf_slot] = Clamp(0, new_view, max_views - 1);
    state->pane_preview_view[leaf_slot] = state->pane_view[leaf_slot];
    state->pane_metric[leaf_slot] = state->pane_metric[inherit];
    state->pane_color[leaf_slot] = state->pane_color[inherit];
    state->pane_zoom[leaf_slot] = state->pane_zoom[inherit];
    state->pane_hide_wrappers[leaf_slot] = state->pane_hide_wrappers[inherit];
    state->pane_hide_binaries[leaf_slot] = state->pane_hide_binaries[inherit];
    int same_view = (state->pane_view[leaf_slot] == state->pane_view[inherit]);
    state->pane_scroll[leaf_slot] = same_view ? state->pane_scroll[inherit] : 0;
    state->pane_sort_col[leaf_slot] = same_view ? state->pane_sort_col[inherit] : 1;
    state->pane_sort_desc[leaf_slot] = same_view ? state->pane_sort_desc[inherit] : 1;
    state->pane_active_tab[leaf_slot] = -1;

    state->active_pane = leaf_slot;
    if (new_view == VIEW_SOURCE) state->source_focus = 1;
    pane_sync_flags(state);
    if (same_view) {
        int src_tab = state->pane_active_tab[inherit];
        int dst_tab = state->pane_active_tab[leaf_slot];
        if (src_tab >= 0 && src_tab < TAB_MAX && dst_tab >= 0 && dst_tab < TAB_MAX &&
            state->tab_pane[src_tab] == inherit && state->tab_pane[dst_tab] == leaf_slot) {
            state->tab_node[dst_tab] = state->tab_node[src_tab];
            state->tab_path_hash[dst_tab] = state->tab_path_hash[src_tab];
            state->tab_scroll[dst_tab] = state->tab_scroll[src_tab];
        }
    }
    if (pane_is_treemap_view(state->pane_view[leaf_slot])) {
        tm_rpc_sync_pane(app, leaf_slot, state->pane_metric[leaf_slot], state->pane_color[leaf_slot],
                         state->pane_zoom[leaf_slot], state->pane_hide_wrappers[leaf_slot],
                         state->pane_hide_binaries[leaf_slot], 2);
    }
    undo_commit(app);
    return leaf_slot;
}

static int pane_split_clone(App *app, AppState *state, int target_node, int split_kind, float ratio) {
    pane_ensure_init(state);
    int src = (target_node >= 0 && target_node < PANE_MAX && pane_is_leaf_kind(state->pane_kind[target_node]))
              ? target_node : Clamp(0, state->active_pane, PANE_MAX - 1);
    return pane_split_node(app, state, target_node, split_kind, state->pane_view[src], ratio);
}

static int pane_close_leaf(App *app, AppState *state, int leaf) {
    pane_ensure_init(state);
    FASTC_ASSERT(leaf >= 0 && leaf < PANE_MAX);
    if (state->pane_kind[leaf] == PANE_FLOATING) {
        pane_undo_push(app, state);
        tab_free_for_pane(state, leaf);
        state->pane_kind[leaf] = PANE_EMPTY;
        state->pane_parent[leaf] = -1;
        state->pane_float_z[leaf] = 0;
        if (state->float_drag_pane == leaf) {
            state->float_drag_pane = -1;
            state->float_drag_mode = 0;
        }
        if (state->active_pane == leaf) {
            int fpanes[PANE_MAX];
            int fcnt = pane_collect_floating_sorted(state, fpanes);
            state->active_pane = fcnt > 0 ? fpanes[fcnt - 1] : pane_first_leaf(state, state->pane_root);
        }
        pane_sync_flags(state);
        undo_commit(app);
        return 1;
    }
    if (state->pane_kind[leaf] != PANE_LEAF || leaf == state->pane_root) return 0;
    int parent = state->pane_parent[leaf];
    FASTC_ASSERT(parent >= 0 && parent < PANE_MAX);
    int sibling = (state->pane_left[parent] == leaf) ? state->pane_right[parent] : state->pane_left[parent];
    FASTC_ASSERT(sibling >= 0 && sibling < PANE_MAX);
    int grandparent = state->pane_parent[parent];

    pane_undo_push(app, state);
    tab_free_for_pane(state, leaf);
    state->pane_parent[sibling] = grandparent;
    if (grandparent < 0) {
        state->pane_root = sibling;
    } else if (state->pane_left[grandparent] == parent) {
        state->pane_left[grandparent] = sibling;
    } else {
        state->pane_right[grandparent] = sibling;
    }

    state->pane_kind[leaf] = PANE_EMPTY;
    state->pane_parent[leaf] = -1;
    state->pane_kind[parent] = PANE_EMPTY;
    state->pane_parent[parent] = -1;
    state->pane_left[parent] = -1;
    state->pane_right[parent] = -1;

    if (state->active_pane == leaf) {
        int next_active = pane_first_leaf(state, sibling);
        state->active_pane = next_active >= 0 ? next_active : pane_first_leaf(state, state->pane_root);
    }
    pane_sync_flags(state);
    undo_commit(app);
    return 1;
}

static int pane_ensure_source_open(App *app, AppState *state, int workspace_width) {
    pane_ensure_init(state);
    int existing = pane_find_view(state, VIEW_SOURCE);
    if (existing >= 0) {
        state->active_pane = existing;
        state->source_focus = 1;
        return existing;
    }
    float ratio = 0.58f;
    if (workspace_width > Divider + 400) {
        int src_max = Max(1, workspace_width - Divider - 200);
        int src_min = Min(200, src_max);
        int desired_src = state->source_split ? Clamp(src_min, state->source_split, src_max)
                                              : Max(src_min, workspace_width * 42 / 100);
        int left_w = Max(1, workspace_width - Divider - desired_src);
        ratio = Clamp(0.15f, (float)left_w / (float)Max(1, workspace_width - Divider), 0.85f);
    }
    pane_split_node(app, state, state->pane_root, PANE_SPLIT_H, VIEW_SOURCE, ratio);
    return pane_find_view(state, VIEW_SOURCE);
}

static int pane_toggle_decisions_view(App *app, AppState *state) {
    pane_ensure_init(state);
    int existing = pane_find_view(state, VIEW_DECISIONS);
    if (existing >= 0) {
        if (state->pane_leaf_count > 1) {
            return pane_close_leaf(app, state, existing);
        }
        pane_undo_push(app, state);
        int def_view = view_default_kind();
        state->pane_view[existing] = def_view;
        state->pane_preview_view[existing] = def_view;
        pane_sync_flags(state);
        undo_commit(app);
        return 1;
    }
    int created = pane_split_node(app, state, state->pane_root, PANE_SPLIT_H, VIEW_DECISIONS, 0.56f);
    return created >= 0;
}

static void pane_compute_layout(const AppState *state, int workspace_x, int workspace_y,
                                int workspace_w, int workspace_h) {
    g_workspace.leaf_count = 0;
    g_workspace.split_count = 0;
    if (!state->pane_initialized) return;
    FASTC_ASSERT(state->pane_root >= 0 && state->pane_root < PANE_MAX);

    int stack[PANE_MAX];
    int top = 0;
    g_workspace.rect_x[state->pane_root] = workspace_x;
    g_workspace.rect_y[state->pane_root] = workspace_y;
    g_workspace.rect_w[state->pane_root] = Max(1, workspace_w);
    g_workspace.rect_h[state->pane_root] = Max(1, workspace_h);
    stack[top++] = state->pane_root;

    int guard = 0;
    while (top > 0) {
        FASTC_ASSERT(guard++ < PANE_MAX * 2);
        int node = stack[--top];
        FASTC_ASSERT(node >= 0 && node < PANE_MAX);
        int kind = state->pane_kind[node];
        int x = g_workspace.rect_x[node];
        int y = g_workspace.rect_y[node];
        int w = g_workspace.rect_w[node];
        int h = g_workspace.rect_h[node];

        if (kind == PANE_LEAF) {
            FASTC_ASSERT(g_workspace.leaf_count < PANE_MAX);
            g_workspace.leaf_order[g_workspace.leaf_count++] = node;
            continue;
        }
        int left = state->pane_left[node];
        int right = state->pane_right[node];
        FASTC_ASSERT(left >= 0 && left < PANE_MAX && right >= 0 && right < PANE_MAX);

        float ratio = Clamp(0.15f, state->pane_ratio[node], 0.85f);
        if (kind == PANE_SPLIT_H) {
            int usable = Max(2, w - Divider);
            int min_side = Min(140, usable / 2);
            int left_w = Clamp(min_side, (int)((float)usable * ratio + 0.5f), Max(min_side, usable - min_side));
            int right_w = Max(1, usable - left_w);
            /* Preserve exact pixel formula for the classic [Treemap | Source] default split. */
            if (node == state->pane_root && state->pane_kind[right] == PANE_LEAF &&
                state->pane_view[right] == VIEW_SOURCE && state->source_split == 0 &&
                ratio > 0.575f && ratio < 0.585f) {
                int src_max = Max(1, w - Divider - 200);
                int src_min = Min(200, src_max);
                right_w = Clamp(src_min, Max(src_min, w * 42 / 100), src_max);
                left_w = Max(1, w - Divider - right_w);
            }
            g_workspace.div_x[node] = x + left_w;
            g_workspace.div_y[node] = y;
            g_workspace.div_w[node] = Divider;
            g_workspace.div_h[node] = h;
            g_workspace.div_vertical[node] = 1;
            g_workspace.rect_x[left] = x;
            g_workspace.rect_y[left] = y;
            g_workspace.rect_w[left] = left_w;
            g_workspace.rect_h[left] = h;
            g_workspace.rect_x[right] = x + left_w + Divider;
            g_workspace.rect_y[right] = y;
            g_workspace.rect_w[right] = right_w;
            g_workspace.rect_h[right] = h;
        } else if (kind == PANE_SPLIT_V) {
            int usable = Max(2, h - Divider);
            int min_side = Min(100, usable / 2);
            int top_h = Clamp(min_side, (int)((float)usable * ratio + 0.5f), Max(min_side, usable - min_side));
            int bot_h = Max(1, usable - top_h);
            g_workspace.div_x[node] = x;
            g_workspace.div_y[node] = y + top_h;
            g_workspace.div_w[node] = w;
            g_workspace.div_h[node] = Divider;
            g_workspace.div_vertical[node] = 0;
            g_workspace.rect_x[left] = x;
            g_workspace.rect_y[left] = y;
            g_workspace.rect_w[left] = w;
            g_workspace.rect_h[left] = top_h;
            g_workspace.rect_x[right] = x;
            g_workspace.rect_y[right] = y + top_h + Divider;
            g_workspace.rect_w[right] = w;
            g_workspace.rect_h[right] = bot_h;
        } else {
            continue;
        }

        FASTC_ASSERT(g_workspace.split_count < PANE_MAX);
        g_workspace.split_order[g_workspace.split_count++] = node;
        FASTC_ASSERT(top + 2 <= PANE_MAX);
        stack[top++] = right;
        stack[top++] = left;
    }
}

static void pane_make_key(char out[64], int pane_index, const char *suffix) {
    StrBuf buffer = sb_from_buf(out, 64);
    sb_char(&buffer, 'p');
    sb_u64(&buffer, (u64)(u32)pane_index);
    sb_char(&buffer, '_');
    sb_cstr(&buffer, suffix);
}

static int g_pane_overflow_open = -1;
static int g_pane_overflow_just_opened = 0;
static int g_tab_drag_pane = -1;
static int g_tab_drag_tab = -1;
static int g_tab_drag_start_x = 0;
static int g_tab_drag_start_y = 0;
static int g_tab_drag_detached = 0;

enum {
    TAB_DROP_NONE = 0,
    TAB_DROP_CENTER = 1,
    TAB_DROP_LEFT = 2,
    TAB_DROP_RIGHT = 3,
    TAB_DROP_TOP = 4,
    TAB_DROP_BOTTOM = 5,
    TAB_DROP_FLOAT = 6,
};

static int pane_can_split(const AppState *state) {
    int first_slot = pane_alloc_slot(state, -1);
    if (first_slot < 0) return 0;
    return pane_alloc_slot(state, first_slot) >= 0;
}

static int pane_can_float(const AppState *state, int pane_index) {
    if (pane_index < 0 || pane_index >= PANE_MAX) return 0;
    if (state->pane_kind[pane_index] != PANE_LEAF) return 0;
    int tcnt = pane_tab_count(state, pane_index);
    if (tcnt >= 2) return pane_alloc_slot(state, -1) >= 0;
    return pane_count_tiled_leaves(state) > 1;
}

static int pane_view_dropdown_width(int pane_width) {
    if (pane_width >= 520) return 118;
    if (pane_width >= 300) return 100;
    if (pane_width >= 210) return 90;
    return 74;
}

static int pane_show_inline_splits(const AppState *state, int pane_index, int pane_width) {
    if (pane_index >= 0 && pane_index < PANE_MAX && state->pane_kind[pane_index] == PANE_FLOATING) return 0;
    return pane_width >= 230;
}

static int pane_show_inline_new_tab(const AppState *state, int pane_index, int pane_width) {
    if (pane_tab_count(state, pane_index) >= 2) return 0;
    return pane_width >= 350;
}

static int pane_show_inline_float(const AppState *state, int pane_index, int pane_width) {
    if (pane_index < 0 || pane_index >= PANE_MAX) return 0;
    if (state->pane_kind[pane_index] == PANE_FLOATING) return pane_width >= 210;
    return pane_width >= 390 && pane_can_float(state, pane_index);
}

static int pane_show_close_btn(const AppState *state, int pane_index) {
    if (pane_index >= 0 && pane_index < PANE_MAX && state->pane_kind[pane_index] == PANE_FLOATING) return 1;
    return pane_count_tiled_leaves(state) > 1;
}

static int pane_overflow_std_count(const AppState *state, int pane_index, int pane_width) {
    int count = 0;
    int is_floating = (pane_index >= 0 && pane_index < PANE_MAX && state->pane_kind[pane_index] == PANE_FLOATING);
    if (pane_tab_count(state, pane_index) <= 1 && !pane_show_inline_new_tab(state, pane_index, pane_width)) {
        count++;
    }
    if (!pane_show_inline_float(state, pane_index, pane_width)) {
        if (is_floating || pane_can_float(state, pane_index)) count++;
    }
    if (!is_floating && !pane_show_inline_splits(state, pane_index, pane_width)) {
        count += 2;
    }
    return count;
}

static int pane_right_controls_width_for(const AppState *state, int pane_index, int pane_width, int include_overflow) {
    int button_count = 0;
    if (include_overflow) button_count++;
    if (pane_show_inline_new_tab(state, pane_index, pane_width)) button_count++;
    if (pane_show_inline_float(state, pane_index, pane_width)) button_count++;
    if (pane_show_inline_splits(state, pane_index, pane_width)) button_count += 2;
    if (pane_show_close_btn(state, pane_index)) button_count++;
    if (button_count <= 0) return 0;
    return button_count * 24 + (button_count - 1) * 4;
}

static int pane_middle_budget(const AppState *state, int pane_width, int include_overflow) {
    int pane_index = Clamp(0, state->active_pane, PANE_MAX - 1);
    int inner_width = Max(0, pane_width - 8);
    int left_width = pane_view_dropdown_width(pane_width);
    int right_width = pane_right_controls_width_for(state, pane_index, pane_width, include_overflow);
    int gaps = right_width > 0 ? 8 : 4;
    return Max(0, inner_width - left_width - right_width - gaps);
}

static int pane_view_dropdown_width_for_view(App *app, const AppState *state, int pane_index, int pane_width, int view_kind) {
    int base_w = pane_view_dropdown_width(pane_width);
    if (view_kind < VIEW_KIND_COUNT || view_kind >= g_view_registry.total_views) {
        return base_w;
    }
    const char *label = g_view_registry.dropdown_labels[view_kind];
    if (!label || !label[0]) return base_w;
    f32 text_w = ui_measure_text(app, 0, label, -1);
    int needed_w = (int)(text_w + 0.5f) + 40;
    int need_ov = pane_overflow_std_count(state, pane_index, pane_width) > 0;
    int right_w = pane_right_controls_width_for(state, pane_index, pane_width, need_ov);
    int max_w = Max(74, pane_width - 8 - right_w - (right_w > 0 ? 4 : 0));
    return Clamp(base_w, needed_w, max_w);
}

static int pane_plugin_middle_budget(App *app, const AppState *state, int pane_index, int pane_width,
                                     int view_kind, int include_overflow) {
    int inner_width = Max(0, pane_width - 8);
    int left_width = pane_view_dropdown_width_for_view(app, state, pane_index, pane_width, view_kind);
    int right_width = pane_right_controls_width_for(state, pane_index, pane_width, include_overflow);
    int gaps = right_width > 0 ? 8 : 4;
    return Max(0, inner_width - left_width - right_width - gaps);
}

static int tab_resolve_node(const ProjectView *v, AppState *state, int tab_idx) {
    if (!v || tab_idx < 0 || tab_idx >= TAB_MAX) return 0;
    int node = state->tab_node[tab_idx];
    u64 want_hash = state->tab_path_hash[tab_idx];
    if (want_hash == 0) {
        if (node >= 0 && node < v->tree_count) return node;
        return 0;
    }
    if (node > 0 && node < v->tree_count) {
        char rel[512];
        if (tm_relpath(v, node, rel, (i32)sizeof rel) > 0 &&
            tm_hash_cstr(FNV1A_64_OFFSET, rel) == want_hash) {
            return node;
        }
    }
    for (int i = 1; i < v->tree_count; ++i) {
        char rel[512];
        if (tm_relpath(v, i, rel, (i32)sizeof rel) > 0 &&
            tm_hash_cstr(FNV1A_64_OFFSET, rel) == want_hash) {
            state->tab_node[tab_idx] = i;
            return i;
        }
    }
    return 0;
}

static void tab_format_label(const ProjectView *v, AppState *state, int tab_idx, char *out, usize cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (tab_idx < 0 || tab_idx >= TAB_MAX) return;
    int view_kind = state->tab_view[tab_idx];
    int node = tab_resolve_node(v, state, tab_idx);
    StrBuf sb = sb_from_buf(out, cap);
    if (view_kind == VIEW_SOURCE && v && node > 0 && node < v->tree_count) {
        sb_cstr(&sb, tm_node_name(v, node));
        return;
    }
    if (view_kind == VIEW_GIT_DIFF && v && node > 0 && node < v->tree_count) {
        sb_cstr(&sb, "Diff: ");
        sb_cstr(&sb, tm_node_name(v, node));
        return;
    }
    if (pane_is_treemap_view(view_kind) && v && node > 0 && node < v->tree_count) {
        sb_cstr(&sb, "Map: ");
        sb_cstr(&sb, tm_node_name(v, node));
        return;
    }
    int max_views = Max(VIEW_KIND_COUNT, g_view_registry.total_views);
    if (view_kind >= 0 && view_kind < max_views && g_view_registry.dropdown_labels[view_kind]) {
        sb_cstr(&sb, g_view_registry.dropdown_labels[view_kind]);
    } else {
        sb_cstr(&sb, "Tab");
    }
}

static void tab_sync_active_to_host(App *app, AppState *state, const ProjectAPI *api, int pane_index, int tab_idx) {
    if (!state || pane_index < 0 || pane_index >= PANE_MAX || tab_idx < 0 || tab_idx >= TAB_MAX) return;
    const ProjectView *v = api ? api->view : NULL;
    int view_kind = state->tab_view[tab_idx];
    int node = tab_resolve_node(v, state, tab_idx);
    if (pane_is_treemap_view(view_kind)) {
        state->pane_zoom[pane_index] = node;
        tm_rpc_sync_pane(app, pane_index, -1, -1, node, -1, -1, 0);
    } else if ((view_kind == VIEW_SOURCE || view_kind == VIEW_GIT_DIFF) && v && api && node > 0 && node < v->tree_count) {
        char rel[1024];
        if (tm_relpath(v, node, rel, (i32)sizeof rel) > 0) {
            send_path(api, "select ", str8_cstring(rel));
            if (view_kind == VIEW_GIT_DIFF) {
                state->diff_all_files = 0;
                send_path(api, "diff ", str8_cstring(rel));
            }
        }
    }
}

static int tab_activate(App *app, AppState *state, const ProjectAPI *api, int pane_index, int tab_idx, int record_undo) {
    pane_ensure_init(state);
    if (pane_index < 0 || pane_index >= PANE_MAX || !pane_is_leaf_kind(state->pane_kind[pane_index])) return 0;
    if (tab_idx < 0 || tab_idx >= TAB_MAX || state->tab_pane[tab_idx] != pane_index) return 0;
    int old_tab = state->pane_active_tab[pane_index];
    if (record_undo) pane_undo_push(app, state);
    if (old_tab >= 0 && old_tab < TAB_MAX && state->tab_pane[old_tab] == pane_index) {
        state->tab_scroll[old_tab] = state->pane_scroll[pane_index];
        if (pane_is_treemap_view(state->tab_view[old_tab])) {
            state->tab_node[old_tab] = state->pane_zoom[pane_index];
        }
    }
    state->pane_active_tab[pane_index] = tab_idx;
    state->pane_view[pane_index] = state->tab_view[tab_idx];
    state->pane_preview_view[pane_index] = state->tab_view[tab_idx];
    state->pane_scroll[pane_index] = state->tab_scroll[tab_idx];
    state->active_pane = pane_index;
    if (state->pane_kind[pane_index] == PANE_FLOATING) pane_raise_floating(state, pane_index);
    state->source_focus = (state->tab_view[tab_idx] == VIEW_SOURCE) ? 1 : 0;
    state->anchor = state->caret = state->finding = 0;
    state->source_offset = 0;
    state->source_px = state->source_velocity = 0;
    pane_sync_flags(state);
    if (record_undo) undo_commit(app);
    tab_sync_active_to_host(app, state, api, pane_index, tab_idx);
    return 1;
}

static int tab_open_in_pane(App *app, AppState *state, const ProjectAPI *api, int pane_index,
                            int view_kind, int node_idx, const char *relpath, int activate) {
    pane_ensure_init(state);
    if (pane_index < 0 || pane_index >= PANE_MAX || !pane_is_leaf_kind(state->pane_kind[pane_index])) {
        pane_index = Clamp(0, state->active_pane, PANE_MAX - 1);
    }
    const ProjectView *v = api ? api->view : NULL;
    int resolved_node = node_idx;
    u64 ph = 0;
    if (relpath && relpath[0]) {
        ph = tm_hash_cstr(FNV1A_64_OFFSET, relpath);
        if (resolved_node <= 0 && v) resolved_node = tm_find_by_relpath(v, relpath);
    } else if (v && resolved_node > 0 && resolved_node < v->tree_count) {
        char tmp_rel[512];
        if (tm_relpath(v, resolved_node, tmp_rel, (i32)sizeof tmp_rel) > 0) {
            ph = tm_hash_cstr(FNV1A_64_OFFSET, tmp_rel);
        }
    }
    /* Deduplicate identical file tabs already open in the same pane. */
    if (ph != 0 && (view_kind == VIEW_SOURCE || view_kind == VIEW_GIT_DIFF)) {
        for (int i = 0; i < TAB_MAX; ++i) {
            if (state->tab_pane[i] == pane_index &&
                state->tab_view[i] == view_kind &&
                state->tab_path_hash[i] == ph) {
                if (activate) tab_activate(app, state, api, pane_index, i, 1);
                return i;
            }
        }
    }
    int slot = tab_alloc_slot(state);
    if (slot < 0) return -1;

    pane_undo_push(app, state);
    int old_tab = state->pane_active_tab[pane_index];
    if (old_tab >= 0 && old_tab < TAB_MAX && state->tab_pane[old_tab] == pane_index) {
        state->tab_scroll[old_tab] = state->pane_scroll[pane_index];
        if (pane_is_treemap_view(state->tab_view[old_tab])) {
            state->tab_node[old_tab] = state->pane_zoom[pane_index];
        }
    }
    int max_views = Max(VIEW_KIND_COUNT, g_view_registry.total_views);
    int clamped_view = Clamp(0, view_kind, max_views - 1);
    state->tab_pane[slot] = pane_index;
    state->tab_view[slot] = clamped_view;
    state->tab_node[slot] = Max(0, resolved_node);
    state->tab_scroll[slot] = 0;
    state->tab_order[slot] = ++state->tab_next_order;
    state->tab_path_hash[slot] = ph;
    if (activate) {
        state->pane_active_tab[pane_index] = slot;
        state->pane_view[pane_index] = clamped_view;
        state->pane_preview_view[pane_index] = clamped_view;
        state->pane_scroll[pane_index] = 0;
        if (pane_is_treemap_view(clamped_view)) {
            state->pane_zoom[pane_index] = Max(0, resolved_node);
            tm_rpc_sync_pane(app, pane_index, -1, -1, state->pane_zoom[pane_index], -1, -1, 2);
        }
        state->active_pane = pane_index;
        if (state->pane_kind[pane_index] == PANE_FLOATING) pane_raise_floating(state, pane_index);
        state->source_focus = (clamped_view == VIEW_SOURCE) ? 1 : 0;
        state->anchor = state->caret = state->finding = 0;
        state->source_offset = 0;
        state->source_px = state->source_velocity = 0;
        if (clamped_view == VIEW_GIT_DIFF) state->diff_all_files = 0;
    }
    pane_sync_flags(state);
    undo_commit(app);

    if (activate) {
        if (relpath && relpath[0] && api && (clamped_view == VIEW_SOURCE || clamped_view == VIEW_GIT_DIFF)) {
            send_path(api, "select ", str8_cstring(relpath));
            if (clamped_view == VIEW_GIT_DIFF) send_path(api, "diff ", str8_cstring(relpath));
        } else {
            tab_sync_active_to_host(app, state, api, pane_index, slot);
        }
    }
    return slot;
}

static int tab_open_default_in_pane(App *app, AppState *state, const ProjectAPI *api, int pane_index) {
    pane_ensure_init(state);
    if (pane_index < 0 || pane_index >= PANE_MAX || !pane_is_leaf_kind(state->pane_kind[pane_index])) {
        pane_index = Clamp(0, state->active_pane, PANE_MAX - 1);
    }
    int cur_view = state->pane_view[pane_index];
    int tm_kind = view_kind_treemap();
    int next_view = (cur_view == VIEW_SOURCE && tm_kind >= 0) ? tm_kind : VIEW_SOURCE;
    const ProjectView *v = api ? api->view : NULL;
    const char *sel = (next_view == VIEW_SOURCE && v && v->selected[0]) ? v->selected : "";
    return tab_open_in_pane(app, state, api, pane_index, next_view, 0, sel, 1);
}

static void pane_open_or_focus_plugin(App *app, AppState *state, const ProjectAPI *api, const char *plugin_name) {
    int vkind = view_find_plugin_kind(plugin_name);
    if (vkind < 0) return;
    pane_ensure_init(state);
    for (int t = 0; t < TAB_MAX; ++t) {
        int tp = state->tab_pane[t];
        if (tp >= 0 && tp < PANE_MAX && pane_is_leaf_kind(state->pane_kind[tp]) && state->tab_view[t] == vkind) {
            tab_activate(app, state, api, tp, t, 1);
            state->active_pane = tp;
            pane_sync_flags(state);
            return;
        }
    }
    tab_open_in_pane(app, state, api, state->active_pane, vkind, 0, NULL, 1);
    pane_sync_flags(state);
}

static int tab_close(App *app, AppState *state, const ProjectAPI *api, int pane_index, int tab_idx) {
    pane_ensure_init(state);
    if (pane_index < 0 || pane_index >= PANE_MAX || !pane_is_leaf_kind(state->pane_kind[pane_index])) return 0;
    int tabs[TAB_MAX];
    int count = tab_collect_for_pane(state, pane_index, tabs);
    if (count <= 0) return 0;
    if (tab_idx < 0 || tab_idx >= TAB_MAX || state->tab_pane[tab_idx] != pane_index) {
        tab_idx = state->pane_active_tab[pane_index];
    }
    if (count == 1) {
        if (state->pane_kind[pane_index] == PANE_FLOATING || pane_count_tiled_leaves(state) > 1) {
            return pane_close_leaf(app, state, pane_index);
        }
        return 0;
    }
    int pos = -1;
    for (int i = 0; i < count; ++i) {
        if (tabs[i] == tab_idx) {
            pos = i;
            break;
        }
    }
    if (pos < 0) return 0;
    int was_active = (state->pane_active_tab[pane_index] == tab_idx);
    int next_tab = was_active ? tabs[pos + 1 < count ? pos + 1 : pos - 1] : state->pane_active_tab[pane_index];

    pane_undo_push(app, state);
    /* Push closed tab onto 8-deep closed-tab stack for Ctrl+Shift+T reopen. */
    int cc = Clamp(0, state->closed_tab_count, 8);
    if (cc >= 8) {
        for (int k = 1; k < 8; ++k) {
            state->closed_tab_hash[k - 1] = state->closed_tab_hash[k];
            state->closed_tab_view[k - 1] = state->closed_tab_view[k];
            state->closed_tab_node[k - 1] = state->closed_tab_node[k];
            state->closed_tab_pane[k - 1] = state->closed_tab_pane[k];
        }
        cc = 7;
    }
    state->closed_tab_hash[cc] = state->tab_path_hash[tab_idx];
    state->closed_tab_view[cc] = state->tab_view[tab_idx];
    state->closed_tab_node[cc] = state->tab_node[tab_idx];
    state->closed_tab_pane[cc] = pane_index;
    state->closed_tab_count = cc + 1;

    state->tab_pane[tab_idx] = -1;
    state->tab_view[tab_idx] = 0;
    state->tab_node[tab_idx] = 0;
    state->tab_scroll[tab_idx] = 0;
    state->tab_order[tab_idx] = 0;
    state->tab_path_hash[tab_idx] = 0;
    if (was_active && next_tab >= 0 && next_tab < TAB_MAX) {
        state->pane_active_tab[pane_index] = next_tab;
        state->pane_view[pane_index] = state->tab_view[next_tab];
        state->pane_preview_view[pane_index] = state->tab_view[next_tab];
        state->pane_scroll[pane_index] = state->tab_scroll[next_tab];
        state->source_focus = (state->tab_view[next_tab] == VIEW_SOURCE) ? 1 : 0;
    }
    pane_sync_flags(state);
    undo_commit(app);
    if (was_active) tab_sync_active_to_host(app, state, api, pane_index, next_tab);
    return 1;
}

static int tab_reopen_closed(App *app, AppState *state, const ProjectAPI *api) {
    pane_ensure_init(state);
    int cc = Clamp(0, state->closed_tab_count, 8);
    if (cc <= 0) return 0;
    int idx = cc - 1;
    u64 hash = state->closed_tab_hash[idx];
    int vk = state->closed_tab_view[idx];
    int node = state->closed_tab_node[idx];
    int target_pane = state->closed_tab_pane[idx];
    if (target_pane < 0 || target_pane >= PANE_MAX || !pane_is_leaf_kind(state->pane_kind[target_pane])) {
        target_pane = Clamp(0, state->active_pane, PANE_MAX - 1);
    }
    const ProjectView *v = api ? api->view : NULL;
    char rel[512];
    rel[0] = '\0';
    if (v && node > 0 && node < v->tree_count) tm_relpath(v, node, rel, (i32)sizeof rel);
    else if (v && hash != 0) {
        for (int i = 1; i < v->tree_count; ++i) {
            if (tm_relpath(v, i, rel, (i32)sizeof rel) > 0 && tm_hash_cstr(FNV1A_64_OFFSET, rel) == hash) {
                node = i;
                break;
            }
            rel[0] = '\0';
        }
    }
    pane_undo_push(app, state);
    state->closed_tab_count = idx;
    int slot = tab_alloc_slot(state);
    if (slot < 0) {
        undo_commit(app);
        return 0;
    }
    int max_views = Max(VIEW_KIND_COUNT, g_view_registry.total_views);
    vk = Clamp(0, vk, max_views - 1);
    state->tab_pane[slot] = target_pane;
    state->tab_view[slot] = vk;
    state->tab_node[slot] = Max(0, node);
    state->tab_scroll[slot] = 0;
    state->tab_order[slot] = ++state->tab_next_order;
    state->tab_path_hash[slot] = hash;
    state->pane_active_tab[target_pane] = slot;
    state->pane_view[target_pane] = vk;
    state->pane_preview_view[target_pane] = vk;
    state->pane_scroll[target_pane] = 0;
    state->active_pane = target_pane;
    state->source_focus = (vk == VIEW_SOURCE) ? 1 : 0;
    pane_sync_flags(state);
    undo_commit(app);
    tab_sync_active_to_host(app, state, api, target_pane, slot);
    return 1;
}

static void tab_cycle(App *app, AppState *state, const ProjectAPI *api, int pane_index, int delta) {
    pane_ensure_init(state);
    int tabs[TAB_MAX];
    int count = tab_collect_for_pane(state, pane_index, tabs);
    if (count < 2) return;
    int cur = 0;
    for (int i = 0; i < count; ++i) {
        if (tabs[i] == state->pane_active_tab[pane_index]) {
            cur = i;
            break;
        }
    }
    int next = (cur + delta) % count;
    if (next < 0) next += count;
    tab_activate(app, state, api, pane_index, tabs[next], 1);
}

static void tab_select_slot(App *app, AppState *state, const ProjectAPI *api, int pane_index, int ordinal) {
    pane_ensure_init(state);
    int tabs[TAB_MAX];
    int count = tab_collect_for_pane(state, pane_index, tabs);
    if (ordinal < 0 || ordinal >= count) return;
    tab_activate(app, state, api, pane_index, tabs[ordinal], 1);
}

static void tab_reorder_to(App *app, AppState *state, int pane_index, int tab_idx, int target_pos) {
    int tabs[TAB_MAX];
    int count = tab_collect_for_pane(state, pane_index, tabs);
    if (count < 2) return;
    int cur_pos = -1;
    for (int i = 0; i < count; ++i) {
        if (tabs[i] == tab_idx) {
            cur_pos = i;
            break;
        }
    }
    target_pos = Clamp(0, target_pos, count - 1);
    if (cur_pos < 0 || cur_pos == target_pos) return;
    pane_undo_push(app, state);
    int moved = tabs[cur_pos];
    if (cur_pos < target_pos) {
        for (int i = cur_pos; i < target_pos; ++i) tabs[i] = tabs[i + 1];
    } else {
        for (int i = cur_pos; i > target_pos; --i) tabs[i] = tabs[i - 1];
    }
    tabs[target_pos] = moved;
    for (int i = 0; i < count; ++i) {
        state->tab_order[tabs[i]] = ++state->tab_next_order;
    }
    undo_commit(app);
}

static int pane_float_active(App *app, AppState *state, const ProjectAPI *api, int pane_index) {
    pane_ensure_init(state);
    if (pane_index < 0 || pane_index >= PANE_MAX || state->pane_kind[pane_index] != PANE_LEAF) return -1;
    int tabs[TAB_MAX];
    int tcnt = tab_collect_for_pane(state, pane_index, tabs);
    int sw = Max(640, app->input.screen_w);
    int sh = Max(480, app->input.screen_h);
    int fcnt = pane_count_floating(state);
    int off = (fcnt * 28) % 112;

    if (tcnt >= 2) {
        /* EssenceOS tab tear-off: move the active tab into a new floating pane. */
        int fslot = pane_alloc_slot(state, -1);
        if (fslot < 0) return -1;
        int at = state->pane_active_tab[pane_index];
        int pos = 0;
        for (int i = 0; i < tcnt; ++i) {
            if (tabs[i] == at) {
                pos = i;
                break;
            }
        }
        int remain_tab = tabs[pos + 1 < tcnt ? pos + 1 : pos - 1];

        pane_undo_push(app, state);
        state->pane_kind[fslot] = PANE_FLOATING;
        state->pane_parent[fslot] = -1;
        state->pane_left[fslot] = -1;
        state->pane_right[fslot] = -1;
        state->pane_ratio[fslot] = 0.5f;
        state->pane_view[fslot] = state->tab_view[at];
        state->pane_preview_view[fslot] = state->tab_view[at];
        state->pane_metric[fslot] = state->pane_metric[pane_index];
        state->pane_color[fslot] = state->pane_color[pane_index];
        state->pane_zoom[fslot] = pane_is_treemap_view(state->tab_view[at]) ? state->tab_node[at] : state->pane_zoom[pane_index];
        state->pane_hide_wrappers[fslot] = state->pane_hide_wrappers[pane_index];
        state->pane_hide_binaries[fslot] = state->pane_hide_binaries[pane_index];
        state->pane_scroll[fslot] = state->tab_scroll[at];
        state->pane_sort_col[fslot] = 1;
        state->pane_sort_desc[fslot] = 1;

        int fw = Clamp(340, sw * 46 / 100, 660);
        int fh = Clamp(260, sh * 54 / 100, 520);
        state->pane_float_w[fslot] = fw;
        state->pane_float_h[fslot] = fh;
        state->pane_float_x[fslot] = Clamp(24, (sw - fw) / 2 + off - 32, Max(24, sw - fw - 18));
        state->pane_float_y[fslot] = Clamp(56, (sh - fh) / 2 + off - 24, Max(56, sh - fh - 32));
        pane_raise_floating(state, fslot);

        state->tab_pane[at] = fslot;
        state->pane_active_tab[fslot] = at;
        state->pane_active_tab[pane_index] = remain_tab;
        state->pane_view[pane_index] = state->tab_view[remain_tab];
        state->pane_preview_view[pane_index] = state->tab_view[remain_tab];
        state->pane_scroll[pane_index] = state->tab_scroll[remain_tab];
        state->active_pane = fslot;
        state->source_focus = (state->pane_view[fslot] == VIEW_SOURCE) ? 1 : 0;
        if (pane_is_treemap_view(state->pane_view[fslot])) {
            tm_rpc_sync_pane(app, fslot, state->pane_metric[fslot], state->pane_color[fslot],
                             state->pane_zoom[fslot], state->pane_hide_wrappers[fslot],
                             state->pane_hide_binaries[fslot], 0);
        }
        pane_sync_flags(state);
        undo_commit(app);
        tab_sync_active_to_host(app, state, api, fslot, at);
        return fslot;
    }

    /* Detach entire tiled leaf when another tiled pane remains. */
    if (pane_count_tiled_leaves(state) <= 1 || pane_index == state->pane_root) return -1;
    int parent = state->pane_parent[pane_index];
    if (parent < 0 || parent >= PANE_MAX) return -1;
    int sibling = (state->pane_left[parent] == pane_index) ? state->pane_right[parent] : state->pane_left[parent];
    int grandparent = state->pane_parent[parent];

    pane_undo_push(app, state);
    state->pane_parent[sibling] = grandparent;
    if (grandparent < 0) {
        state->pane_root = sibling;
    } else if (state->pane_left[grandparent] == parent) {
        state->pane_left[grandparent] = sibling;
    } else {
        state->pane_right[grandparent] = sibling;
    }
    state->pane_kind[parent] = PANE_EMPTY;
    state->pane_parent[parent] = -1;
    state->pane_left[parent] = -1;
    state->pane_right[parent] = -1;

    state->pane_kind[pane_index] = PANE_FLOATING;
    state->pane_parent[pane_index] = -1;
    int fw = Clamp(320, g_workspace.rect_w[pane_index] > 0 ? g_workspace.rect_w[pane_index] - 24 : 540, 680);
    int fh = Clamp(240, g_workspace.rect_h[pane_index] > 0 ? g_workspace.rect_h[pane_index] - 32 : 420, 540);
    int fx = g_workspace.rect_w[pane_index] > 0 ? g_workspace.rect_x[pane_index] + 12 : (sw - fw) / 2 + off;
    int fy = g_workspace.rect_h[pane_index] > 0 ? g_workspace.rect_y[pane_index] + 16 : (sh - fh) / 2 + off;
    state->pane_float_w[pane_index] = fw;
    state->pane_float_h[pane_index] = fh;
    state->pane_float_x[pane_index] = Clamp(24, fx, Max(24, sw - fw - 18));
    state->pane_float_y[pane_index] = Clamp(56, fy, Max(56, sh - fh - 32));
    pane_raise_floating(state, pane_index);
    state->active_pane = pane_index;
    pane_sync_flags(state);
    undo_commit(app);
    return pane_index;
}

static int pane_dock_floating(App *app, AppState *state, int pane_index) {
    pane_ensure_init(state);
    if (pane_index < 0 || pane_index >= PANE_MAX || state->pane_kind[pane_index] != PANE_FLOATING) return 0;
    int split_slot = pane_alloc_slot(state, -1);
    if (split_slot < 0) return 0;

    pane_undo_push(app, state);
    int old_root = state->pane_root;
    state->pane_kind[split_slot] = PANE_SPLIT_H;
    state->pane_parent[split_slot] = -1;
    state->pane_left[split_slot] = old_root;
    state->pane_right[split_slot] = pane_index;
    state->pane_ratio[split_slot] = 0.55f;
    state->pane_parent[old_root] = split_slot;
    state->pane_root = split_slot;

    state->pane_kind[pane_index] = PANE_LEAF;
    state->pane_parent[pane_index] = split_slot;
    state->pane_float_z[pane_index] = 0;
    if (state->float_drag_pane == pane_index) {
        state->float_drag_pane = -1;
        state->float_drag_mode = 0;
    }
    state->active_pane = pane_index;
    pane_sync_flags(state);
    undo_commit(app);
    return 1;
}

static int tab_drag_resolve_drop(const AppState *state, int mx, int my,
                                 int *out_pane, int *out_zone, DrawRect *out_rect) {
    *out_pane = -1;
    *out_zone = TAB_DROP_NONE;
    *out_rect = draw_rect(0, 0, 0, 0);
    if (!state || g_tab_drag_pane < 0 || g_tab_drag_tab < 0) return 0;

    int hit = pane_hit_floating(state, mx, my);
    int rx = 0, ry = 0, rw = 0, rh = 0;
    if (hit >= 0) {
        rx = state->pane_float_x[hit];
        ry = state->pane_float_y[hit];
        rw = state->pane_float_w[hit];
        rh = state->pane_float_h[hit];
    } else {
        for (int i = 0; i < g_workspace.leaf_count; ++i) {
            int leaf = g_workspace.leaf_order[i];
            int lx = g_workspace.rect_x[leaf], ly = g_workspace.rect_y[leaf];
            int lw = g_workspace.rect_w[leaf], lh = g_workspace.rect_h[leaf];
            if (mx >= lx && mx < lx + lw && my >= ly && my < ly + lh) {
                hit = leaf;
                rx = lx;
                ry = ly;
                rw = lw;
                rh = lh;
                break;
            }
        }
    }

    if (hit < 0) {
        *out_zone = TAB_DROP_FLOAT;
        *out_rect = draw_rect(Max(16, mx - 180), Max(48, my - 24), 360, 240);
        return 1;
    }

    *out_pane = hit;
    int edge_x = Clamp(40, rw / 4, 140);
    int edge_y = Clamp(40, rh / 4, 120);
    int is_floating = (state->pane_kind[hit] == PANE_FLOATING);
    int can_split = !is_floating && pane_can_split(state);

    if (my < ry + PANE_TAB_HEIGHT + PANE_HEADER_HEIGHT) {
        *out_zone = TAB_DROP_CENTER;
        *out_rect = draw_rect(rx + 2, ry + 2, Max(1, rw - 4), PANE_TAB_HEIGHT + PANE_HEADER_HEIGHT);
    } else if (can_split && mx < rx + edge_x) {
        *out_zone = TAB_DROP_LEFT;
        *out_rect = draw_rect(rx + 2, ry + 2, Max(1, rw / 2 - 4), Max(1, rh - 4));
    } else if (can_split && mx >= rx + rw - edge_x) {
        *out_zone = TAB_DROP_RIGHT;
        *out_rect = draw_rect(rx + rw / 2 + 2, ry + 2, Max(1, rw / 2 - 4), Max(1, rh - 4));
    } else if (can_split && my < ry + PANE_HEADER_HEIGHT + edge_y) {
        *out_zone = TAB_DROP_TOP;
        *out_rect = draw_rect(rx + 2, ry + 2, Max(1, rw - 4), Max(1, rh / 2 - 4));
    } else if (can_split && my >= ry + rh - edge_y) {
        *out_zone = TAB_DROP_BOTTOM;
        *out_rect = draw_rect(rx + 2, ry + rh / 2 + 2, Max(1, rw - 4), Max(1, rh / 2 - 4));
    } else {
        *out_zone = TAB_DROP_CENTER;
        *out_rect = draw_rect(rx + 4, ry + 4, Max(1, rw - 8), Max(1, rh - 8));
    }
    return 1;
}

static void tab_drop_zone_draw(App *app, DrawRect bounds, void *data) {
    (void)data;
    f32 h_rad = tm_deg_to_rad(245.0f);
    DrawColor fill = oklch_to_srgb(0.48f, 0.085f, h_rad, 84);
    DrawColor edge = oklch_to_srgb(0.68f, 0.105f, h_rad, 224);
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, fill);
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, 2.0f, edge);
    app_rect(app, (f32)bounds.x, (f32)(bounds.y + bounds.h - 2), (f32)bounds.w, 2.0f, edge);
    app_rect(app, (f32)bounds.x, (f32)bounds.y, 2.0f, (f32)bounds.h, edge);
    app_rect(app, (f32)(bounds.x + bounds.w - 2), (f32)bounds.y, 2.0f, (f32)bounds.h, edge);
}

static int tab_drop_execute(App *app, AppState *state, const ProjectAPI *api,
                            int src_pane, int tab_idx, int dst_pane, int zone) {
    if (!app || !state || src_pane < 0 || src_pane >= PANE_MAX ||
        tab_idx < 0 || tab_idx >= TAB_MAX || state->tab_pane[tab_idx] != src_pane) return 0;
    if (zone == TAB_DROP_NONE) return 0;
    if (zone == TAB_DROP_CENTER && dst_pane == src_pane) return 0;

    int src_tabs[TAB_MAX];
    int src_count = tab_collect_for_pane(state, src_pane, src_tabs);
    if (src_count <= 0) return 0;

    if (zone == TAB_DROP_FLOAT) {
        state->pane_active_tab[src_pane] = tab_idx;
        return pane_float_active(app, state, api, src_pane) >= 0;
    }

    if (dst_pane < 0 || dst_pane >= PANE_MAX || !pane_is_leaf_kind(state->pane_kind[dst_pane])) return 0;

    if (zone == TAB_DROP_CENTER) {
        if (src_count == 1 && state->pane_kind[src_pane] != PANE_FLOATING &&
            pane_count_tiled_leaves(state) <= 1) return 0;
        int remain_tab = -1;
        for (int i = 0; i < src_count; ++i) {
            if (src_tabs[i] != tab_idx) {
                remain_tab = src_tabs[i];
                break;
            }
        }
        pane_undo_push(app, state);
        state->tab_pane[tab_idx] = dst_pane;
        state->tab_order[tab_idx] = ++state->tab_next_order;
        state->pane_active_tab[dst_pane] = tab_idx;
        state->pane_view[dst_pane] = state->tab_view[tab_idx];
        state->pane_preview_view[dst_pane] = state->tab_view[tab_idx];
        state->pane_scroll[dst_pane] = state->tab_scroll[tab_idx];
        if (remain_tab >= 0) {
            state->pane_active_tab[src_pane] = remain_tab;
            state->pane_view[src_pane] = state->tab_view[remain_tab];
            state->pane_preview_view[src_pane] = state->tab_view[remain_tab];
            state->pane_scroll[src_pane] = state->tab_scroll[remain_tab];
        } else {
            if (state->pane_kind[src_pane] == PANE_FLOATING) {
                state->pane_kind[src_pane] = PANE_EMPTY;
                state->pane_float_z[src_pane] = 0;
            } else {
                int par = state->pane_parent[src_pane];
                if (par >= 0 && par < PANE_MAX) {
                    int sib = (state->pane_left[par] == src_pane) ? state->pane_right[par] : state->pane_left[par];
                    int gp = state->pane_parent[par];
                    state->pane_parent[sib] = gp;
                    if (gp < 0) state->pane_root = sib;
                    else if (state->pane_left[gp] == par) state->pane_left[gp] = sib;
                    else state->pane_right[gp] = sib;
                    state->pane_kind[par] = PANE_EMPTY;
                    state->pane_kind[src_pane] = PANE_EMPTY;
                }
            }
        }
        state->active_pane = dst_pane;
        state->source_focus = (state->tab_view[tab_idx] == VIEW_SOURCE) ? 1 : 0;
        pane_sync_flags(state);
        undo_commit(app);
        tab_sync_active_to_host(app, state, api, dst_pane, tab_idx);
        return 1;
    }

    if (src_count < 2 && src_pane == dst_pane) return 0;
    int split_kind = (zone == TAB_DROP_LEFT || zone == TAB_DROP_RIGHT) ? PANE_SPLIT_H : PANE_SPLIT_V;
    int put_first  = (zone == TAB_DROP_LEFT || zone == TAB_DROP_TOP);
    int split_slot = pane_alloc_slot(state, -1);
    int new_leaf   = pane_alloc_slot(state, split_slot);
    if (split_slot < 0 || new_leaf < 0) return 0;

    int remain_tab = -1;
    for (int i = 0; i < src_count; ++i) {
        if (src_tabs[i] != tab_idx) {
            remain_tab = src_tabs[i];
            break;
        }
    }

    pane_undo_push(app, state);
    int parent = state->pane_parent[dst_pane];
    state->pane_kind[split_slot] = split_kind;
    state->pane_parent[split_slot] = parent;
    state->pane_left[split_slot] = put_first ? new_leaf : dst_pane;
    state->pane_right[split_slot] = put_first ? dst_pane : new_leaf;
    state->pane_ratio[split_slot] = 0.5f;
    if (parent < 0) state->pane_root = split_slot;
    else if (state->pane_left[parent] == dst_pane) state->pane_left[parent] = split_slot;
    else state->pane_right[parent] = split_slot;
    state->pane_parent[dst_pane] = split_slot;

    state->pane_kind[new_leaf] = PANE_LEAF;
    state->pane_parent[new_leaf] = split_slot;
    state->pane_left[new_leaf] = -1;
    state->pane_right[new_leaf] = -1;
    state->pane_ratio[new_leaf] = 0.5f;
    state->pane_view[new_leaf] = state->tab_view[tab_idx];
    state->pane_preview_view[new_leaf] = state->tab_view[tab_idx];
    state->pane_metric[new_leaf] = state->pane_metric[src_pane];
    state->pane_color[new_leaf] = state->pane_color[src_pane];
    state->pane_zoom[new_leaf] = pane_is_treemap_view(state->tab_view[tab_idx]) ? state->tab_node[tab_idx] : state->pane_zoom[src_pane];
    state->pane_hide_wrappers[new_leaf] = state->pane_hide_wrappers[src_pane];
    state->pane_hide_binaries[new_leaf] = state->pane_hide_binaries[src_pane];
    state->pane_scroll[new_leaf] = state->tab_scroll[tab_idx];
    state->pane_sort_col[new_leaf] = 1;
    state->pane_sort_desc[new_leaf] = 1;
    state->pane_active_tab[new_leaf] = tab_idx;

    state->tab_pane[tab_idx] = new_leaf;
    state->tab_order[tab_idx] = ++state->tab_next_order;
    if (remain_tab >= 0) {
        state->pane_active_tab[src_pane] = remain_tab;
        state->pane_view[src_pane] = state->tab_view[remain_tab];
        state->pane_preview_view[src_pane] = state->tab_view[remain_tab];
        state->pane_scroll[src_pane] = state->tab_scroll[remain_tab];
    }
    state->active_pane = new_leaf;
    state->source_focus = (state->tab_view[tab_idx] == VIEW_SOURCE) ? 1 : 0;
    pane_sync_flags(state);
    undo_commit(app);
    tab_sync_active_to_host(app, state, api, new_leaf, tab_idx);
    return 1;
}

typedef struct {
    int activate_tab;
    int close_tab;
    int new_tab;
    int reorder_tab;
    int reorder_pos;
} PaneTabStripAction;

/* Compact 26px EssenceOS tab strip; only rendered when a pane owns 2+ tabs. */
static PaneTabStripAction pane_draw_tab_strip(App *app, AppState *state, const ProjectAPI *api,
                                              int pane_index, int px, int pw, int locked) {
    PaneTabStripAction act = { .activate_tab = -1, .close_tab = -1, .new_tab = 0, .reorder_tab = -1, .reorder_pos = -1 };
    int tabs[TAB_MAX];
    int count = tab_collect_for_pane(state, pane_index, tabs);
    if (count < 2) return act;

    int is_floating = (state->pane_kind[pane_index] == PANE_FLOATING);
    int pane_active = (state->active_pane == pane_index);
    PanelChromeColors ch = panel_chrome_resolve(g_panel_chrome_live, pane_active, is_floating);

    char key[64];
    pane_make_key(key, pane_index, "tabs");
    UIWidget *strip = ui_row(app, key);
    style(strip, 0, PANE_TAB_HEIGHT, 0, ch.tab_strip_bg);
    strip->flags &= ~(u32)UI_DRAW_BACKGROUND;
    strip->gap = 0;
    PaneTabStripDrawInfo sinfo = { .active = pane_active, .floating = is_floating };
    ui_custom_draw(app, strip, pane_tab_strip_draw, &sinfo, sizeof sinfo);
    ui_begin(app, strip);

    int avail = Max(48, pw - 26);
    int tab_w = avail / count;
    if (tab_w > 168) tab_w = 168;
    if (tab_w < 38) tab_w = Max(28, avail / count);
    int show_x = (tab_w >= 64);

    /* Tab drag release is finalized after draw_pane_tree so cross-pane drop zones execute cleanly. */

    const ProjectView *v = api ? api->view : NULL;
    for (int i = 0; i < count; ++i) {
        int t = tabs[i];
        int is_cur = (state->pane_active_tab[pane_index] == t);
        int is_dragged = (g_tab_drag_pane == pane_index && g_tab_drag_tab == t);

        char tkey[64];
        cstr_fmt(tkey, sizeof tkey, "p%d_tab_%d", pane_index, t);
        UIWidget *item = ui_row(app, tkey);
        item->width = ui_px((f32)tab_w);
        item->height = ui_px((f32)PANE_TAB_HEIGHT);
        item->padding = 0;
        item->gap = 0;
        PaneTabItemDrawInfo tinfo = {
            .tab_active = is_cur,
            .pane_active = pane_active,
            .floating = is_floating,
            .dragged = is_dragged,
        };
        ui_custom_draw(app, item, pane_tab_item_draw, &tinfo, sizeof tinfo);
        ui_begin(app, item);

        char label[64];
        tab_format_label(v, state, t, label, sizeof label);
        char lkey[64];
        cstr_fmt(lkey, sizeof lkey, "p%d_tablbl_%d", pane_index, t);
        UIWidget *lbtn = ui_button(app, lkey, "%s", label);
        lbtn->width = ui_fill();
        lbtn->height = ui_px((f32)PANE_TAB_HEIGHT);
        lbtn->padding = 6;
        lbtn->flags &= ~(u32)UI_DRAW_BACKGROUND;
        lbtn->flags |= UI_ELLIPSIS | UI_ALIGN_LEFT | (is_cur ? UI_BOLD : 0);
        lbtn->color = is_cur ? ch.tab_active_fg : ch.tab_inactive_fg;
        ui_tooltip(app, lbtn, "%s\nClick: switch  \xc2\xb7  Drag: reorder  \xc2\xb7  Middle-click: close", label);
        if (locked) lbtn->flags |= UI_DISABLED;
        UISignal lsig = ui_signal(app, lbtn);
        if (lsig.clicked) {
            act.activate_tab = t;
            g_tab_drag_pane = pane_index;
            g_tab_drag_tab = t;
            g_tab_drag_start_x = (int)app->input.mouse_x;
            g_tab_drag_start_y = (int)app->input.mouse_y;
            g_tab_drag_detached = 0;
        } else if (lsig.middle_clicked) {
            act.close_tab = t;
        }

        if (show_x) {
            char xkey[64];
            cstr_fmt(xkey, sizeof xkey, "p%d_tabx_%d", pane_index, t);
            UIWidget *xbtn = ui_button(app, xkey, "");
            xbtn->width = ui_px(20);
            xbtn->height = ui_px((f32)PANE_TAB_HEIGHT);
            xbtn->padding = 0;
            xbtn->flags &= ~(u32)UI_DRAW_BACKGROUND;
            xbtn->icon = UI_ICON_CLOSE;
            xbtn->color = is_cur ? MUTED_FG : DIM_FG;
            xbtn->tooltip = "Close tab (Ctrl+W)";
            if (locked) xbtn->flags |= UI_DISABLED;
            if (ui_clicked(app, xbtn)) act.close_tab = t;
        }
        ui_end(app);
    }

    if (g_tab_drag_pane == pane_index && g_tab_drag_tab >= 0 && !locked &&
        mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT)) {
        ui_set_cursor(app, UI_CURSOR_GRABBING);
        int mx = (int)app->input.mouse_x;
        int my = (int)app->input.mouse_y;
        int dy = my - g_tab_drag_start_y;
        if (dy > 24 || dy < -24 || mx < px - 12 || mx >= px + pw + 12) {
            g_tab_drag_detached = 1;
        } else if (!g_tab_drag_detached) {
            int dx = mx - g_tab_drag_start_x;
            if (dx > 10 || dx < -10) {
                int target_pos = Clamp(0, (mx - px) / Max(1, tab_w), count - 1);
                act.reorder_tab = g_tab_drag_tab;
                act.reorder_pos = target_pos;
                g_tab_drag_start_x = mx;
            }
        }
    }

    pane_make_key(key, pane_index, "tab_sp");
    UIWidget *sp = ui_label(app, key, "");
    sp->width = ui_fill();
    sp->height = ui_px((f32)PANE_TAB_HEIGHT);

    pane_make_key(key, pane_index, "tab_add");
    UIWidget *add_btn = ui_button(app, key, "");
    add_btn->width = ui_px(24);
    add_btn->height = ui_px((f32)PANE_TAB_HEIGHT);
    add_btn->padding = 0;
    add_btn->flags &= ~(u32)UI_DRAW_BACKGROUND;
    add_btn->icon = UI_ICON_PLUS;
    add_btn->color = tab_alloc_slot(state) >= 0 ? MUTED_FG : DIM_FG;
    add_btn->tooltip = "New tab (Ctrl+T)";
    if (locked || tab_alloc_slot(state) < 0) add_btn->flags |= UI_DISABLED;
    if (ui_clicked(app, add_btn)) act.new_tab = 1;

    ui_end(app);
    return act;
}

/* Compact 32px Tufte pane header: live-preview View switcher on the left,
 * view-specific content in the middle, and responsive Tab/Float/Split/Close on the right. */
static void pane_header_begin(App *app, AppState *state, int pane_index, int pane_width, int locked) {
    FASTC_ASSERT(pane_index >= 0 && pane_index < PANE_MAX);
    int is_floating = (state->pane_kind[pane_index] == PANE_FLOATING);
    int has_tabs = (pane_tab_count(state, pane_index) >= 2);
    char key[64];
    pane_make_key(key, pane_index, "hdr");
    UIWidget *row = ui_row(app, key);
    style(row, 0, PANE_HEADER_HEIGHT, 4, CHROME_BG);
    row->flags &= ~(u32)UI_DRAW_BACKGROUND;
    row->gap = 4;
    int hdr_active = (state->active_pane == pane_index && (state->pane_leaf_count > 1 || is_floating));
    PaneHeaderDrawInfo hinfo = { .active = hdr_active, .floating = is_floating, .has_tabs = has_tabs };
    ui_custom_draw(app, row, pane_header_draw, &hinfo, sizeof hinfo);
    ui_begin(app, row);

    char view_key[64];
    pane_make_key(view_key, pane_index, "view");
    int max_views = Max(VIEW_KIND_COUNT, g_view_registry.total_views);
    if (state->pane_view[pane_index] >= max_views) {
        state->pane_view[pane_index] = view_default_kind();
    }
    i32 live_view = state->pane_view[pane_index];
    UIDropdownSection plugin_section = { VIEW_KIND_COUNT, "Plugins" };
    UIWidget *dropdown = ui_dropdown_ex(app, view_key, &state->pane_view[pane_index], &live_view,
                                        g_view_registry.dropdown_labels, max_views,
                                        g_view_registry.count > 0 ? &plugin_section : NULL);
    if (ui_signal(app, dropdown).changed) {
        int at = state->pane_active_tab[pane_index];
        if (at >= 0 && at < TAB_MAX && state->tab_pane[at] == pane_index) {
            state->tab_view[at] = state->pane_view[pane_index];
            state->tab_node[at] = 0;
            state->tab_path_hash[at] = 0;
        }
    }
    int preview_kind = Clamp(0, live_view, max_views - 1);
    dropdown_size(dropdown, pane_view_dropdown_width_for_view(app, state, pane_index, pane_width, preview_kind));
    dropdown->tooltip = "Switch pane view\nHover options for live preview";
    if (locked) dropdown->flags |= UI_DISABLED;
    state->pane_preview_view[pane_index] = preview_kind;
}

typedef struct {
    int split_h;
    int split_v;
    int close_pane;
    int new_tab;
    int float_or_dock;
    int overflow_open;
    int inline_splits;
    int inline_new_tab;
    int inline_float;
} PaneHeaderAction;

static PaneHeaderAction pane_header_end(App *app, AppState *state, int pane_index,
                                        int pane_width, int locked, int has_view_overflow) {
    PaneHeaderAction result = {0};
    int is_floating = (state->pane_kind[pane_index] == PANE_FLOATING);
    int inline_splits = pane_show_inline_splits(state, pane_index, pane_width);
    int inline_new_tab = pane_show_inline_new_tab(state, pane_index, pane_width);
    int inline_float = pane_show_inline_float(state, pane_index, pane_width);
    result.inline_splits = inline_splits;
    result.inline_new_tab = inline_new_tab;
    result.inline_float = inline_float;
    int can_split = pane_can_split(state);
    int std_ov = pane_overflow_std_count(state, pane_index, pane_width);
    int show_overflow = has_view_overflow || (std_ov > 0);
    if (locked || !show_overflow) {
        if (g_pane_overflow_open == pane_index) g_pane_overflow_open = -1;
    }

    char key[64];
    if (show_overflow) {
        pane_make_key(key, pane_index, "more");
        int is_open = (g_pane_overflow_open == pane_index);
        UIWidget *more_btn = ui_button(app, key, "");
        more_btn->icon = UI_ICON_MORE;
        more_btn->tooltip = "More pane actions";
        if (btn_quiet(app, more_btn, 24, is_open, locked)) {
            if (is_open) {
                g_pane_overflow_open = -1;
            } else {
                g_pane_overflow_open = pane_index;
                g_pane_overflow_just_opened = 1;
            }
        }
    }

    if (inline_new_tab) {
        int can_tab = tab_alloc_slot(state) >= 0;
        pane_make_key(key, pane_index, "new_tab");
        UIWidget *nt_btn = ui_button(app, key, "");
        nt_btn->icon = UI_ICON_PLUS;
        nt_btn->tooltip = can_tab ? "New tab in pane (Ctrl+T)" : "Maximum tab count reached";
        if (btn_quiet(app, nt_btn, 24, 0, locked || !can_tab)) result.new_tab = 1;
    }

    if (inline_float) {
        pane_make_key(key, pane_index, is_floating ? "dock" : "float");
        UIWidget *fl_btn = ui_button(app, key, "");
        fl_btn->icon = is_floating ? UI_ICON_DOCK : UI_ICON_FLOAT;
        fl_btn->tooltip = is_floating ? "Dock floating pane into workspace"
                        : (pane_tab_count(state, pane_index) >= 2
                           ? "Tear off active tab into floating pane"
                           : "Float pane above workspace");
        if (btn_quiet(app, fl_btn, 24, 0, locked)) result.float_or_dock = 1;
    }

    if (inline_splits) {
        pane_make_key(key, pane_index, "split_h");
        UIWidget *split_h = ui_button(app, key, "");
        split_h->icon = UI_ICON_SPLIT_V;
        split_h->tooltip = can_split ? "Split pane right" : "Maximum pane count reached";
        if (btn_quiet(app, split_h, 24, 0, locked || !can_split)) result.split_h = 1;

        pane_make_key(key, pane_index, "split_v");
        UIWidget *split_v = ui_button(app, key, "");
        split_v->icon = UI_ICON_SPLIT_H;
        split_v->tooltip = can_split ? "Split pane down" : "Maximum pane count reached";
        if (btn_quiet(app, split_v, 24, 0, locked || !can_split)) result.split_v = 1;
    }

    if (pane_show_close_btn(state, pane_index)) {
        pane_make_key(key, pane_index, "close");
        UIWidget *close_btn = ui_button(app, key, "");
        close_btn->icon = UI_ICON_CLOSE;
        close_btn->tooltip = "Close pane";
        if (btn_quiet(app, close_btn, 24, 0, locked)) {
            if (g_pane_overflow_open == pane_index) g_pane_overflow_open = -1;
            result.close_pane = 1;
        }
    }
    ui_end(app);

    if (g_pane_overflow_open == pane_index && key_went_down(&app->input, KEY_ESCAPE)) {
        g_pane_overflow_open = -1;
    }
    result.overflow_open = (g_pane_overflow_open == pane_index) && show_overflow && !locked;
    return result;
}

typedef struct {
    int popup_x, popup_y, popup_w, popup_h;
    int any_clicked;
    int pane_index;
} PaneOverflowMenu;

static PaneOverflowMenu pane_overflow_begin(App *app, const AppState *state, int pane_index, int pane_x, int pane_y,
                                            int pane_w, int view_item_count) {
    int item_count = Max(1, view_item_count + pane_overflow_std_count(state, pane_index, pane_w));
    int row_h = 26;
    int pad = 4;
    int pop_w = 192;
    int pop_h = item_count * row_h + Max(0, item_count - 1) * 2 + pad * 2;
    int screen_w = Max(1, app->input.screen_w);
    int screen_h = Max(1, app->input.screen_h);
    int pop_x = pane_x + pane_w - pop_w - 4;
    if (pop_x + pop_w > screen_w - 6) pop_x = screen_w - pop_w - 6;
    if (pop_x < 6) pop_x = 6;
    int pop_y = pane_y + PANE_HEADER_HEIGHT + 2;
    if (pop_y + pop_h > screen_h - 6) pop_y = Max(6, screen_h - pop_h - 6);

    char key[64];
    pane_make_key(key, pane_index, "overflow_menu");
    UIWidget *popup = ui_column(app, key);
    popup->flags |= UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND | UI_SHADOW;
    popup->x = pop_x;
    popup->y = pop_y;
    popup->width = ui_px((f32)pop_w);
    popup->height = ui_px((f32)pop_h);
    popup->padding = (f32)pad;
    popup->gap = 2;
    popup->radius = 4.0f;
    popup->background = (DrawColor){24, 28, 36, 255};
    popup->border = (DrawColor){66, 76, 92, 255};
    ui_begin(app, popup);

    return (PaneOverflowMenu){
        .popup_x = pop_x, .popup_y = pop_y, .popup_w = pop_w, .popup_h = pop_h,
        .any_clicked = 0, .pane_index = pane_index,
    };
}

static int pane_overflow_item(App *app, PaneOverflowMenu *menu, const char *suffix,
                              const char *label, int active, int disabled) {
    char key[64];
    pane_make_key(key, menu->pane_index, suffix);
    UIWidget *btn = ui_button(app, key, "%s", label);
    btn->width = ui_fill();
    btn->height = ui_px(26);
    btn->padding = 6;
    btn->radius = 2.5f;
    btn->flags |= UI_ELLIPSIS | UI_ALIGN_LEFT;
    btn->background = active ? (DrawColor){38, 72, 118, 255} : (DrawColor){24, 28, 36, 255};
    btn->color = disabled ? DIM_FG : (active ? (DrawColor){244, 248, 255, 255} : LIGHT_FG);
    if (disabled) btn->flags |= UI_DISABLED;
    int clicked = ui_clicked(app, btn);
    if (clicked) menu->any_clicked = 1;
    return clicked;
}

static void pane_overflow_end(App *app, const AppState *state, PaneOverflowMenu *menu,
                              PaneHeaderAction *header_action) {
    int p = menu->pane_index;
    int is_floating = (p >= 0 && p < PANE_MAX && state->pane_kind[p] == PANE_FLOATING);
    if (pane_tab_count(state, p) <= 1 && !header_action->inline_new_tab) {
        int can_tab = tab_alloc_slot(state) >= 0;
        if (pane_overflow_item(app, menu, "ov_new_tab", "New tab   Ctrl+T", 0, !can_tab)) {
            header_action->new_tab = 1;
        }
    }
    if (!header_action->inline_float && (is_floating || pane_can_float(state, p))) {
        const char *fl_lbl = is_floating ? "Dock into workspace" : "Float pane";
        if (pane_overflow_item(app, menu, "ov_float", fl_lbl, 0, 0)) {
            header_action->float_or_dock = 1;
        }
    }
    if (!is_floating && !header_action->inline_splits) {
        int can_split = pane_can_split(state);
        if (pane_overflow_item(app, menu, "ov_split_h", "Split right   |", 0, !can_split)) {
            header_action->split_h = 1;
        }
        if (pane_overflow_item(app, menu, "ov_split_v", "Split down   \xe2\x80\x94", 0, !can_split)) {
            header_action->split_v = 1;
        }
    }
    ui_end(app);

    int mx = (int)app->input.mouse_x;
    int my = (int)app->input.mouse_y;
    int inside_popup = mx >= menu->popup_x && mx < menu->popup_x + menu->popup_w &&
                       my >= menu->popup_y && my < menu->popup_y + menu->popup_h;
    if (menu->any_clicked) {
        g_pane_overflow_open = -1;
    } else if (!g_pane_overflow_just_opened &&
               mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT) && !inside_popup) {
        g_pane_overflow_open = -1;
    }
}

static void pane_apply_header_action(App *app, AppState *state, const ProjectAPI *api,
                                     int pane_index, PaneHeaderAction act) {
    if (act.close_pane) {
        pane_close_leaf(app, state, pane_index);
        return;
    }
    if (act.new_tab) {
        tab_open_default_in_pane(app, state, api, pane_index);
        return;
    }
    if (act.float_or_dock) {
        if (state->pane_kind[pane_index] == PANE_FLOATING) {
            pane_dock_floating(app, state, pane_index);
        } else {
            pane_float_active(app, state, api, pane_index);
        }
        return;
    }
    if (act.split_h) {
        pane_split_clone(app, state, pane_index, PANE_SPLIT_H, 0.5f);
        return;
    }
    if (act.split_v) {
        pane_split_clone(app, state, pane_index, PANE_SPLIT_V, 0.5f);
    }
}

/* Unified Back/Forward navigation history across Treemap, Source, Git Diff, and Decisions. */
enum {
    NAV_ENTRY_TREEMAP = 0,
    NAV_ENTRY_SOURCE = 1,
    NAV_ENTRY_GIT_DIFF = 2,
    NAV_ENTRY_DECISIONS = 3,
};

static void nav_sync_files_dir(AppState *st, const ProjectAPI *api, int node_idx) {
    const ProjectView *v = api ? api->view : NULL;
    if (!v || !api->request) return;
    if (node_idx <= 0 || node_idx >= v->tree_count) {
        send_path(api, "cd ", str8_lit("."));
    } else {
        char rel[1024];
        if (tm_relpath(v, node_idx, rel, (i32)sizeof(rel)) > 0) {
            send_path(api, "cd ", str8_cstring(rel));
        }
    }
    st->cursor = st->files_offset = 0;
    st->files_px = st->files_velocity = 0;
}

static void nav_ensure_init(AppState *st) {
    if (st->nav_len <= 0 || st->nav_len > TM_NAV_MAX) {
        int pane = pane_primary_treemap(st);
        if (pane < 0) pane = Clamp(0, st->active_pane, PANE_MAX - 1);
        st->nav_hist[0] = st->treemap_zoom;
        st->nav_zoom[0] = st->treemap_zoom;
        st->nav_view[0] = NAV_ENTRY_TREEMAP;
        st->nav_pane[0] = (u8)pane;
        st->nav_len = 1;
        st->nav_pos = 0;
    } else {
        st->nav_pos = Clamp(0, st->nav_pos, st->nav_len - 1);
    }
}

static int nav_can_back(const AppState *st) {
    return st && st->nav_len > 1 && st->nav_pos > 0;
}

static int nav_can_forward(const AppState *st) {
    return st && st->nav_len > 1 && st->nav_pos + 1 < st->nav_len;
}

static void nav_undo_push(App *app, AppState *st) {
    undo_push(app, &st->treemap_zoom, sizeof(st->treemap_zoom));
    undo_push(app, st->nav_hist, sizeof(st->nav_hist));
    undo_push(app, st->nav_zoom, sizeof(st->nav_zoom));
    undo_push(app, st->nav_view, sizeof(st->nav_view));
    undo_push(app, st->nav_pane, sizeof(st->nav_pane));
    undo_push(app, &st->nav_len, sizeof(st->nav_len));
    undo_push(app, &st->nav_pos, sizeof(st->nav_pos));
}

static void nav_append_entry(AppState *st, u8 entry_view, u8 pane_index, i32 node_idx, i32 zoom_idx) {
    st->nav_len = st->nav_pos + 1;
    if (st->nav_len >= TM_NAV_MAX) {
        for (int i = 1; i < TM_NAV_MAX; ++i) {
            st->nav_hist[i - 1] = st->nav_hist[i];
            st->nav_zoom[i - 1] = st->nav_zoom[i];
            st->nav_view[i - 1] = st->nav_view[i];
            st->nav_pane[i - 1] = st->nav_pane[i];
        }
        st->nav_len = TM_NAV_MAX - 1;
    }
    int slot = st->nav_len++;
    st->nav_hist[slot] = node_idx;
    st->nav_zoom[slot] = zoom_idx;
    st->nav_view[slot] = entry_view;
    st->nav_pane[slot] = pane_index;
    st->nav_pos = slot;
}

static void nav_zoom_treemap(App *app, AppState *st, const ProjectAPI *api, int pane_index, int target_zoom) {
    const ProjectView *v = api ? api->view : NULL;
    if (!v) return;
    if (target_zoom < 0 || target_zoom >= v->tree_count) target_zoom = 0;
    int primary = pane_primary_treemap(st);
    int target_pane = (pane_index >= 0 && pane_index < PANE_MAX && pane_is_leaf_kind(st->pane_kind[pane_index]))
                      ? pane_index : primary;
    int is_primary = (target_pane < 0 || target_pane == primary);

    if (!is_primary) {
        if (st->pane_zoom[target_pane] == target_zoom) return;
        undo_push(app, &st->pane_zoom[target_pane], sizeof(st->pane_zoom[target_pane]));
        st->pane_zoom[target_pane] = target_zoom;
        tm_rpc_sync_pane(app, target_pane, -1, -1, target_zoom, -1, -1, 2);
        undo_commit(app);
        return;
    }

    nav_ensure_init(st);
    if (st->nav_view[st->nav_pos] == NAV_ENTRY_TREEMAP && st->treemap_zoom == target_zoom) return;

    nav_undo_push(app, st);
    pane_undo_push(app, st);
    int pane_slot = target_pane >= 0 ? target_pane : Clamp(0, st->active_pane, PANE_MAX - 1);
    nav_append_entry(st, NAV_ENTRY_TREEMAP, (u8)pane_slot, target_zoom, target_zoom);
    st->treemap_zoom = target_zoom;
    int tm_kind = view_kind_treemap();
    if (target_pane >= 0 && target_pane < PANE_MAX) {
        st->pane_zoom[target_pane] = target_zoom;
        if (tm_kind >= 0) {
            st->pane_view[target_pane] = tm_kind;
            st->pane_preview_view[target_pane] = tm_kind;
            int at = st->pane_active_tab[target_pane];
            if (at >= 0 && at < TAB_MAX && st->tab_pane[at] == target_pane) {
                st->tab_view[at] = tm_kind;
                st->tab_node[at] = target_zoom;
                st->tab_path_hash[at] = 0;
            }
        }
        tm_rpc_sync_pane(app, target_pane, -1, -1, target_zoom, -1, -1, 2);
    }
    pane_sync_flags(st);
    undo_commit(app);
    nav_sync_files_dir(st, api, target_zoom);
}

/* Direct file-click from Treemap: enters the file in-place (Source or Git Diff)
 * and records prior treemap zoom so Back returns cleanly to the treemap. */
static void nav_enter_file_from_treemap(App *app, AppState *st, const ProjectAPI *api,
                                        int pane_index, int node_index, int prior_zoom,
                                        const char *relpath, int open_diff) {
    const ProjectView *v = api ? api->view : NULL;
    if (!v || pane_index < 0 || pane_index >= PANE_MAX || !pane_is_leaf_kind(st->pane_kind[pane_index])) return;
    if (prior_zoom < 0 || prior_zoom >= v->tree_count) prior_zoom = 0;

    nav_ensure_init(st);
    nav_undo_push(app, st);
    pane_undo_push(app, st);

    /* Ensure the current history position captures the treemap & zoom we're leaving. */
    if (st->nav_view[st->nav_pos] != NAV_ENTRY_TREEMAP ||
        st->nav_zoom[st->nav_pos] != prior_zoom ||
        st->nav_pane[st->nav_pos] != (u8)pane_index) {
        if (st->nav_len == 1 && st->nav_pos == 0 && st->nav_view[0] == NAV_ENTRY_TREEMAP) {
            st->nav_hist[0] = prior_zoom;
            st->nav_zoom[0] = prior_zoom;
            st->nav_pane[0] = (u8)pane_index;
        } else {
            nav_append_entry(st, NAV_ENTRY_TREEMAP, (u8)pane_index, prior_zoom, prior_zoom);
        }
    }

    u8 next_nav = open_diff ? NAV_ENTRY_GIT_DIFF : NAV_ENTRY_SOURCE;
    int next_view = open_diff ? VIEW_GIT_DIFF : VIEW_SOURCE;
    nav_append_entry(st, next_nav, (u8)pane_index, node_index, prior_zoom);

    st->pane_zoom[pane_index] = prior_zoom;
    st->pane_view[pane_index] = next_view;
    st->pane_preview_view[pane_index] = next_view;
    int at = st->pane_active_tab[pane_index];
    if (at >= 0 && at < TAB_MAX && st->tab_pane[at] == pane_index) {
        st->tab_view[at] = next_view;
        st->tab_node[at] = Max(0, node_index);
        st->tab_path_hash[at] = (relpath && relpath[0]) ? tm_hash_cstr(FNV1A_64_OFFSET, relpath) : 0ULL;
    }
    st->active_pane = pane_index;
    st->source_focus = (next_view == VIEW_SOURCE) ? 1 : 0;
    st->anchor = st->caret = st->finding = 0;
    st->source_offset = 0;
    st->source_px = st->source_velocity = 0;
    if (open_diff) {
        st->diff_all_files = 0;
        st->pane_scroll[pane_index] = 0;
    }
    pane_sync_flags(st);
    undo_commit(app);

    if (relpath && relpath[0]) {
        send_path(api, "select ", str8_cstring(relpath));
        if (open_diff) send_path(api, "diff ", str8_cstring(relpath));
    }
}

/* Middle-click file tile: open in a new Source tab in the current pane (EssenceOS tab lifecycle). */
static void pane_open_file_in_new_pane(App *app, AppState *st, const ProjectAPI *api,
                                       int source_pane, const char *relpath) {
    if (!api || !relpath || !relpath[0]) return;
    pane_ensure_init(st);
    int target_pane = (source_pane >= 0 && source_pane < PANE_MAX && pane_is_leaf_kind(st->pane_kind[source_pane]))
                      ? source_pane : Clamp(0, st->active_pane, PANE_MAX - 1);
    if (tab_open_in_pane(app, st, api, target_pane, VIEW_SOURCE, 0, relpath, 1) >= 0) return;

    /* Fallback to split if TAB_MAX is exhausted. */
    send_path(api, "select ", str8_cstring(relpath));
    pane_split_node(app, st, target_pane, PANE_SPLIT_H, VIEW_SOURCE, 0.56f);
}

/* Middle-click file tile in Git diff lens: open Git Diff in a new tab in the current pane. */
static void pane_open_diff_in_new_pane(App *app, AppState *st, const ProjectAPI *api,
                                       int source_pane, const char *relpath) {
    if (!api || !relpath || !relpath[0]) return;
    pane_ensure_init(st);
    int target_pane = (source_pane >= 0 && source_pane < PANE_MAX && pane_is_leaf_kind(st->pane_kind[source_pane]))
                      ? source_pane : Clamp(0, st->active_pane, PANE_MAX - 1);
    if (tab_open_in_pane(app, st, api, target_pane, VIEW_GIT_DIFF, 0, relpath, 1) >= 0) return;

    /* Fallback to split if TAB_MAX is exhausted. */
    send_path(api, "select ", str8_cstring(relpath));
    send_path(api, "diff ", str8_cstring(relpath));
    st->diff_all_files = 0;
    pane_split_node(app, st, target_pane, PANE_SPLIT_H, VIEW_GIT_DIFF, 0.56f);
}

/* Context menu "Open in Split": split active pane horizontally to show Source or Git Diff. */
static void pane_open_file_in_split(App *app, AppState *st, const ProjectAPI *api,
                                    int source_pane, const char *relpath, int open_diff) {
    if (!api || !relpath || !relpath[0]) return;
    pane_ensure_init(st);
    int target_pane = (source_pane >= 0 && source_pane < PANE_MAX && pane_is_leaf_kind(st->pane_kind[source_pane]))
                      ? source_pane : Clamp(0, st->active_pane, PANE_MAX - 1);
    int view_kind = open_diff ? VIEW_GIT_DIFF : VIEW_SOURCE;
    int created = pane_split_node(app, st, target_pane, PANE_SPLIT_H, view_kind, 0.56f);
    if (created >= 0 && created < PANE_MAX) {
        const ProjectView *v = api->view;
        int at = st->pane_active_tab[created];
        if (at >= 0 && at < TAB_MAX && st->tab_pane[at] == created) {
            st->tab_view[at] = view_kind;
            st->tab_node[at] = v ? Max(0, tm_find_by_relpath(v, relpath)) : 0;
            st->tab_path_hash[at] = tm_hash_cstr(FNV1A_64_OFFSET, relpath);
        }
        st->active_pane = created;
        st->source_focus = (view_kind == VIEW_SOURCE) ? 1 : 0;
    }
    send_path(api, "select ", str8_cstring(relpath));
    if (open_diff) {
        st->diff_all_files = 0;
        send_path(api, "diff ", str8_cstring(relpath));
    }
}

/* Middle-click folder tile: open zoomed Treemap in a new tab in the current pane. */
static void pane_open_treemap_in_new_pane(App *app, AppState *st, const ProjectAPI *api,
                                          int source_pane, int zoom_node) {
    pane_ensure_init(st);
    int tm_kind = view_kind_treemap();
    if (tm_kind < 0) return;
    int target_pane = (source_pane >= 0 && source_pane < PANE_MAX && pane_is_leaf_kind(st->pane_kind[source_pane]))
                      ? source_pane : Clamp(0, st->active_pane, PANE_MAX - 1);
    if (tab_open_in_pane(app, st, api, target_pane, tm_kind, Max(0, zoom_node), "", 1) >= 0) return;

    int created = pane_split_node(app, st, target_pane, PANE_SPLIT_H, tm_kind, 0.5f);
    if (created >= 0 && created < PANE_MAX) {
        st->pane_zoom[created] = Max(0, zoom_node);
        tm_rpc_sync_pane(app, created, st->pane_metric[created], st->pane_color[created],
                         st->pane_zoom[created], st->pane_hide_wrappers[created],
                         st->pane_hide_binaries[created], 0);
    }
}

static void nav_step(App *app, AppState *st, const ProjectAPI *api, int dir) {
    const ProjectView *v = api ? api->view : NULL;
    if (!v) return;
    nav_ensure_init(st);
    int next_pos = st->nav_pos + dir;
    if (next_pos < 0 || next_pos >= st->nav_len) return;

    u8 entry_view = st->nav_view[next_pos];
    int target_node = st->nav_hist[next_pos];
    int target_zoom = st->nav_zoom[next_pos];
    int target_pane = (int)st->nav_pane[next_pos];
    if (target_pane < 0 || target_pane >= PANE_MAX || !pane_is_leaf_kind(st->pane_kind[target_pane])) {
        target_pane = Clamp(0, st->active_pane, PANE_MAX - 1);
    }
    if (target_zoom < 0 || target_zoom >= v->tree_count || !v->tree[target_zoom].is_dir) {
        target_zoom = 0;
    }

    nav_undo_push(app, st);
    pane_undo_push(app, st);
    st->nav_pos = next_pos;

    if (entry_view == NAV_ENTRY_TREEMAP) {
        if (target_node < 0 || target_node >= v->tree_count || !v->tree[target_node].is_dir) {
            target_node = target_zoom;
        }
        st->treemap_zoom = target_node;
        int tm_kind = view_kind_treemap();
        if (target_pane >= 0 && target_pane < PANE_MAX && pane_is_leaf_kind(st->pane_kind[target_pane])) {
            st->pane_zoom[target_pane] = target_node;
            if (tm_kind >= 0) {
                st->pane_view[target_pane] = tm_kind;
                st->pane_preview_view[target_pane] = tm_kind;
                int at = st->pane_active_tab[target_pane];
                if (at >= 0 && at < TAB_MAX && st->tab_pane[at] == target_pane) {
                    st->tab_view[at] = tm_kind;
                    st->tab_node[at] = target_node;
                    st->tab_path_hash[at] = 0;
                }
            }
            tm_rpc_sync_pane(app, target_pane, -1, -1, target_node, -1, -1, 2);
            st->active_pane = target_pane;
            st->source_focus = 0;
        }
        pane_sync_flags(st);
        undo_commit(app);
        nav_sync_files_dir(st, api, target_node);
        return;
    }

    if (entry_view == NAV_ENTRY_DECISIONS) {
        if (target_pane >= 0 && target_pane < PANE_MAX && pane_is_leaf_kind(st->pane_kind[target_pane])) {
            st->pane_view[target_pane] = VIEW_DECISIONS;
            st->pane_preview_view[target_pane] = VIEW_DECISIONS;
            int at = st->pane_active_tab[target_pane];
            if (at >= 0 && at < TAB_MAX && st->tab_pane[at] == target_pane) {
                st->tab_view[at] = VIEW_DECISIONS;
                st->tab_node[at] = 0;
                st->tab_path_hash[at] = 0;
            }
            st->active_pane = target_pane;
            st->source_focus = 0;
        }
        pane_sync_flags(st);
        undo_commit(app);
        return;
    }

    /* NAV_ENTRY_SOURCE or NAV_ENTRY_GIT_DIFF */
    int want_view = (entry_view == NAV_ENTRY_GIT_DIFF) ? VIEW_GIT_DIFF : VIEW_SOURCE;
    if (target_pane >= 0 && target_pane < PANE_MAX && pane_is_leaf_kind(st->pane_kind[target_pane])) {
        st->pane_zoom[target_pane] = target_zoom;
        st->pane_view[target_pane] = want_view;
        st->pane_preview_view[target_pane] = want_view;
        int at = st->pane_active_tab[target_pane];
        if (at >= 0 && at < TAB_MAX && st->tab_pane[at] == target_pane) {
            st->tab_view[at] = want_view;
            st->tab_node[at] = Max(0, target_node);
            char trel[512];
            st->tab_path_hash[at] = (target_node > 0 && tm_relpath(v, target_node, trel, (i32)sizeof trel) > 0)
                                    ? tm_hash_cstr(FNV1A_64_OFFSET, trel) : 0ULL;
        }
        st->active_pane = target_pane;
        st->source_focus = (want_view == VIEW_SOURCE) ? 1 : 0;
    }
    st->anchor = st->caret = st->finding = 0;
    st->source_offset = 0;
    st->source_px = st->source_velocity = 0;
    pane_sync_flags(st);
    undo_commit(app);

    if (target_node > 0 && target_node < v->tree_count && !v->tree[target_node].is_dir) {
        char rel[1024];
        if (tm_relpath(v, target_node, rel, (i32)sizeof rel) > 0) {
            send_path(api, "select ", str8_cstring(rel));
            if (want_view == VIEW_GIT_DIFF) send_path(api, "diff ", str8_cstring(rel));
        }
    }
}

#endif /* MANAGERC_VIEWS_H */
