#ifndef MANAGERC_VIEWS_H
#define MANAGERC_VIEWS_H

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

enum {
    COLOR_FILE_TYPE = 0,
    COLOR_DIRECTORY = 1,
    COLOR_ACTIVITY_HEAT = 2,
    COLOR_RECENCY = 3,
    COLOR_GIT_DIFF = 4,
    COLOR_COUPLING = 5,
    COLOR_LINT_HEAT = 6,
    COLOR_MODE_COUNT = 7,
};

static const char *const COLOR_LABELS[COLOR_MODE_COUNT] = {
    "File type",
    "Directory",
    "Activity heat",
    "Recency",
    "Git diff",
    "Coupling",
    "Linter",
};

enum {
    PANE_MAX = 15,
    PANE_HEADER_HEIGHT = 32,
};

typedef enum {
    PANE_EMPTY = 0,
    PANE_LEAF = 1,
    PANE_SPLIT_H = 2,
    PANE_SPLIT_V = 3,
} PaneKind;

typedef enum {
    VIEW_TREEMAP = 0,
    VIEW_SOURCE = 1,
    VIEW_GIT_DIFF = 2,
    VIEW_METRICS_TABLE = 3,
    VIEW_FILES = 4,
    VIEW_DECISIONS = 5,
    VIEW_KIND_COUNT = 6,
} ViewKind;

static const char *const VIEW_LABELS[VIEW_KIND_COUNT] = {
    "Treemap",
    "Source",
    "Git Diff",
    "Metrics Table",
    "Files",
    "Decisions",
};

enum {
    VIEW_PLUGINS_MAX = 7,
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
        for (i32 slot = 0; slot < VIEW_PLUGINS_MAX; ++slot) {
            char pname[64];
            i32 has_draw = 0;
            if (!app->host->plugin_info(slot, pname, sizeof(pname), &has_draw)) continue;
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

static PaneSplitterDraw g_pane_splitter_draws[PANE_MAX];

static void pane_splitter_draw(App *app, mu_Rect bounds, void *data) {
    const PaneSplitterDraw *info = (const PaneSplitterDraw *)data;
    int hot = info ? info->hot : 0;
    int vertical = info ? info->vertical : 1;
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, PANEL_BG);
    mu_Color line = hot ? (mu_Color){82, 146, 224, 255} : SEAM_BG;
    mu_Color dot = hot ? (mu_Color){164, 206, 250, 255} : (mu_Color){74, 84, 100, 255};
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
    undo_push(app, state->pane_scroll, sizeof(state->pane_scroll));
    undo_push(app, state->pane_sort_col, sizeof(state->pane_sort_col));
    undo_push(app, state->pane_sort_desc, sizeof(state->pane_sort_desc));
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
    return -1;
}

static int pane_primary_treemap(const AppState *state) {
    return pane_find_view(state, VIEW_TREEMAP);
}

static int pane_count_leaves(const AppState *state) {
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

static void pane_sync_flags(AppState *state) {
    state->pane_leaf_count = pane_count_leaves(state);
    int source_pane = pane_find_view(state, VIEW_SOURCE);
    state->show_source = source_pane >= 0 ? 1 : 0;
    if (!state->show_source) {
        state->source_focus = 0;
        state->finding = 0;
    }
    if (state->active_pane < 0 || state->active_pane >= PANE_MAX ||
        state->pane_kind[state->active_pane] != PANE_LEAF) {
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
    for (int index = 0; index < PANE_MAX; ++index) {
        state->pane_kind[index] = PANE_EMPTY;
        state->pane_parent[index] = -1;
        state->pane_left[index] = -1;
        state->pane_right[index] = -1;
        state->pane_ratio[index] = 0.5f;
        state->pane_view[index] = VIEW_TREEMAP;
        state->pane_preview_view[index] = VIEW_TREEMAP;
        state->pane_metric[index] = state->metric;
        state->pane_color[index] = state->color_mode;
        state->pane_zoom[index] = state->treemap_zoom;
        state->pane_scroll[index] = 0;
        state->pane_sort_col[index] = 1;
        state->pane_sort_desc[index] = 1;
    }
    state->pane_initialized = 1;
    state->pane_root = 0;
    state->pane_kind[0] = PANE_LEAF;
    state->pane_view[0] = VIEW_TREEMAP;
    state->pane_preview_view[0] = VIEW_TREEMAP;
    state->active_pane = 0;
    state->pane_drag_node = -1;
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

    int inherit = state->pane_kind[target_node] == PANE_LEAF ? target_node : state->active_pane;
    if (inherit < 0 || inherit >= PANE_MAX) inherit = 0;
    state->pane_kind[leaf_slot] = PANE_LEAF;
    state->pane_parent[leaf_slot] = split_slot;
    state->pane_left[leaf_slot] = -1;
    state->pane_right[leaf_slot] = -1;
    state->pane_ratio[leaf_slot] = 0.5f;
    state->pane_view[leaf_slot] = Clamp(0, new_view, VIEW_KIND_COUNT - 1);
    state->pane_preview_view[leaf_slot] = state->pane_view[leaf_slot];
    state->pane_metric[leaf_slot] = state->pane_metric[inherit];
    state->pane_color[leaf_slot] = state->pane_color[inherit];
    state->pane_zoom[leaf_slot] = state->pane_zoom[inherit];
    state->pane_scroll[leaf_slot] = 0;
    state->pane_sort_col[leaf_slot] = 1;
    state->pane_sort_desc[leaf_slot] = 1;

    state->active_pane = leaf_slot;
    if (new_view == VIEW_SOURCE) state->source_focus = 1;
    pane_sync_flags(state);
    undo_commit(app);
    return leaf_slot;
}

static int pane_close_leaf(App *app, AppState *state, int leaf) {
    pane_ensure_init(state);
    FASTC_ASSERT(leaf >= 0 && leaf < PANE_MAX);
    if (state->pane_kind[leaf] != PANE_LEAF || leaf == state->pane_root) return 0;
    int parent = state->pane_parent[leaf];
    FASTC_ASSERT(parent >= 0 && parent < PANE_MAX);
    int sibling = (state->pane_left[parent] == leaf) ? state->pane_right[parent] : state->pane_left[parent];
    FASTC_ASSERT(sibling >= 0 && sibling < PANE_MAX);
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

static int pane_toggle_source_view(App *app, AppState *state, int workspace_width) {
    pane_ensure_init(state);
    int existing = pane_find_view(state, VIEW_SOURCE);
    if (existing >= 0) {
        if (state->pane_leaf_count > 1) {
            return pane_close_leaf(app, state, existing);
        }
        pane_undo_push(app, state);
        state->pane_view[existing] = VIEW_TREEMAP;
        state->pane_preview_view[existing] = VIEW_TREEMAP;
        pane_sync_flags(state);
        undo_commit(app);
        return 1;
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
    int created = pane_split_node(app, state, state->pane_root, PANE_SPLIT_H, VIEW_SOURCE, ratio);
    return created >= 0;
}

static int pane_ensure_source_open(App *app, AppState *state, int workspace_width) {
    pane_ensure_init(state);
    int existing = pane_find_view(state, VIEW_SOURCE);
    if (existing >= 0) {
        state->active_pane = existing;
        state->source_focus = 1;
        return existing;
    }
    pane_toggle_source_view(app, state, workspace_width);
    return pane_find_view(state, VIEW_SOURCE);
}

static int pane_ensure_diff_open(App *app, AppState *state) {
    pane_ensure_init(state);
    int existing = pane_find_view(state, VIEW_GIT_DIFF);
    if (existing >= 0) {
        state->active_pane = existing;
        state->source_focus = 0;
        state->diff_all_files = 0;
        state->pane_scroll[existing] = 0;
        return existing;
    }
    int created = pane_split_node(app, state, state->pane_root, PANE_SPLIT_H, VIEW_GIT_DIFF, 0.56f);
    if (created >= 0) {
        state->diff_all_files = 0;
        state->pane_scroll[created] = 0;
    }
    return created;
}

static int pane_toggle_decisions_view(App *app, AppState *state) {
    pane_ensure_init(state);
    int existing = pane_find_view(state, VIEW_DECISIONS);
    if (existing >= 0) {
        if (state->pane_leaf_count > 1) {
            return pane_close_leaf(app, state, existing);
        }
        pane_undo_push(app, state);
        state->pane_view[existing] = VIEW_TREEMAP;
        state->pane_preview_view[existing] = VIEW_TREEMAP;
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

static int g_pane_header_active[PANE_MAX];
static int g_pane_overflow_open = -1;
static int g_pane_overflow_just_opened = 0;

static void pane_header_draw(App *app, mu_Rect bounds, void *data) {
    int active = data ? *(const int *)data : 0;
    mu_Color background = active ? (mu_Color){34, 40, 50, 255} : (mu_Color){27, 31, 39, 255};
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, background);
    if (active) {
        app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, 2.0f, (mu_Color){78, 140, 218, 255});
    }
    app_rect(app, (f32)bounds.x, (f32)(bounds.y + bounds.h - 1), (f32)bounds.w, 1.0f, SEAM_BG);
}

static int pane_view_dropdown_width(int pane_width) {
    if (pane_width >= 300) return 118;
    if (pane_width >= 210) return 94;
    return 74;
}

static int pane_show_inline_splits(int pane_width) {
    return pane_width >= 230;
}

static int pane_right_controls_width(const AppState *state, int pane_width, int include_overflow) {
    int button_count = 0;
    if (include_overflow) button_count++;
    if (pane_show_inline_splits(pane_width)) button_count += 2;
    if (state->pane_leaf_count > 1) button_count++;
    if (button_count <= 0) return 0;
    return button_count * 24 + (button_count - 1) * 4;
}

static int pane_middle_budget(const AppState *state, int pane_width, int include_overflow) {
    int inner_width = Max(0, pane_width - 8);
    int left_width = pane_view_dropdown_width(pane_width);
    int right_width = pane_right_controls_width(state, pane_width, include_overflow);
    int gaps = right_width > 0 ? 8 : 4;
    return Max(0, inner_width - left_width - right_width - gaps);
}

static int pane_view_dropdown_width_for_view(App *app, const AppState *state, int pane_width, int view_kind) {
    int base_w = pane_view_dropdown_width(pane_width);
    if (view_kind < VIEW_KIND_COUNT || view_kind >= g_view_registry.total_views) {
        return base_w;
    }
    const char *label = g_view_registry.dropdown_labels[view_kind];
    if (!label || !label[0]) return base_w;
    int len = (int)cstring8_length(label);
    f32 text_w = (app && app->host && app->host->measure_text)
                 ? app->host->measure_text(0, app->text.size > 0.0f ? app->text.size : 14.0f, label, len)
                 : (f32)len * 8.0f;
    int needed_w = (int)(text_w + 0.5f) + 40;
    int right_w = pane_right_controls_width(state, pane_width, !pane_show_inline_splits(pane_width));
    int max_w = Max(74, pane_width - 8 - right_w - (right_w > 0 ? 4 : 0));
    return Clamp(base_w, needed_w, max_w);
}

/* Compact 32px Tufte pane header: live-preview View switcher on the left,
 * view-specific content in the middle, and responsive Split / Overflow / Close on the right. */
static void pane_header_begin(App *app, AppState *state, int pane_index, int pane_width, int locked) {
    FASTC_ASSERT(pane_index >= 0 && pane_index < PANE_MAX);
    char key[64];
    pane_make_key(key, pane_index, "hdr");
    UIWidget *row = ui_row(app, key);
    style(row, 0, PANE_HEADER_HEIGHT, 4, CHROME_BG);
    row->flags &= ~(u32)UI_DRAW_BACKGROUND;
    row->gap = 4;
    g_pane_header_active[pane_index] = (state->active_pane == pane_index && state->pane_leaf_count > 1);
    row->custom_draw = pane_header_draw;
    row->draw_data = &g_pane_header_active[pane_index];
    ui_begin(app, row);

    char view_key[64];
    pane_make_key(view_key, pane_index, "view");
    int max_views = Max(VIEW_KIND_COUNT, g_view_registry.total_views);
    if (state->pane_view[pane_index] >= max_views) {
        state->pane_view[pane_index] = VIEW_TREEMAP;
    }
    i32 live_view = state->pane_view[pane_index];
    if (g_view_registry.count > 0) {
        ui_dropdown_section(app, VIEW_KIND_COUNT, "Plugins");
    }
    UIWidget *dropdown = ui_dropdown(app, view_key, &state->pane_view[pane_index], &live_view,
                                     g_view_registry.dropdown_labels, max_views);
    int preview_kind = Clamp(0, live_view, max_views - 1);
    style(dropdown, pane_view_dropdown_width_for_view(app, state, pane_width, preview_kind), 24, 8, EDGE_BG);
    dropdown->tooltip = "Switch pane view\nHover options for live preview";
    if (locked) dropdown->flags |= UI_DISABLED;
    state->pane_preview_view[pane_index] = preview_kind;
}

typedef struct {
    int split_h;
    int split_v;
    int close_pane;
    int overflow_open;
    int inline_splits;
} PaneHeaderAction;

static int pane_can_split(const AppState *state) {
    int first_slot = pane_alloc_slot(state, -1);
    if (first_slot < 0) return 0;
    return pane_alloc_slot(state, first_slot) >= 0;
}

static PaneHeaderAction pane_header_end(App *app, AppState *state, int pane_index,
                                        int pane_width, int locked, int has_view_overflow) {
    PaneHeaderAction result = {0};
    int inline_splits = pane_show_inline_splits(pane_width);
    result.inline_splits = inline_splits;
    int can_split = pane_can_split(state);
    int show_overflow = has_view_overflow || !inline_splits;
    if (locked || !show_overflow) {
        if (g_pane_overflow_open == pane_index) g_pane_overflow_open = -1;
    }

    char key[64];
    if (show_overflow) {
        pane_make_key(key, pane_index, "more");
        int is_open = (g_pane_overflow_open == pane_index);
        UIWidget *more_btn = ui_button(app, key, "");
        style(more_btn, 24, 24, 0, is_open ? ACTIVE_BG : EDGE_BG);
        more_btn->flags |= UI_RAISED;
        more_btn->icon = UI_ICON_MORE;
        if (is_open) more_btn->border = (mu_Color){84, 142, 216, 255};
        more_btn->color = LIGHT_FG;
        more_btn->tooltip = "More pane actions";
        if (locked) more_btn->flags |= UI_DISABLED;
        if (ui_clicked(app, more_btn)) {
            if (is_open) {
                g_pane_overflow_open = -1;
            } else {
                g_pane_overflow_open = pane_index;
                g_pane_overflow_just_opened = 1;
            }
        }
    }

    if (inline_splits) {
        pane_make_key(key, pane_index, "split_h");
        UIWidget *split_h = ui_button(app, key, "");
        style(split_h, 24, 24, 0, EDGE_BG);
        split_h->flags |= UI_RAISED;
        split_h->icon = UI_ICON_SPLIT_V;
        split_h->color = can_split ? LIGHT_FG : DIM_FG;
        split_h->tooltip = can_split ? "Split pane right" : "Maximum pane count reached";
        if (locked || !can_split) split_h->flags |= UI_DISABLED;
        if (ui_clicked(app, split_h)) result.split_h = 1;

        pane_make_key(key, pane_index, "split_v");
        UIWidget *split_v = ui_button(app, key, "");
        style(split_v, 24, 24, 0, EDGE_BG);
        split_v->flags |= UI_RAISED;
        split_v->icon = UI_ICON_SPLIT_H;
        split_v->color = can_split ? LIGHT_FG : DIM_FG;
        split_v->tooltip = can_split ? "Split pane down" : "Maximum pane count reached";
        if (locked || !can_split) split_v->flags |= UI_DISABLED;
        if (ui_clicked(app, split_v)) result.split_v = 1;
    }

    if (state->pane_leaf_count > 1) {
        pane_make_key(key, pane_index, "close");
        UIWidget *close_btn = ui_button(app, key, "");
        style(close_btn, 24, 24, 0, EDGE_BG);
        close_btn->flags |= UI_RAISED;
        close_btn->icon = UI_ICON_CLOSE;
        close_btn->color = MUTED_FG;
        close_btn->tooltip = "Close pane";
        if (locked) close_btn->flags |= UI_DISABLED;
        if (ui_clicked(app, close_btn)) {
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

static PaneOverflowMenu pane_overflow_begin(App *app, int pane_index, int pane_x, int pane_y,
                                            int pane_w, int item_count) {
    int row_h = 26;
    int pad = 4;
    int pop_w = 184;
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
    popup->flags |= UI_FLOATING | UI_DRAW_BACKGROUND | UI_SHADOW;
    popup->x = pop_x;
    popup->y = pop_y;
    popup->width = ui_px((f32)pop_w);
    popup->height = ui_px((f32)pop_h);
    popup->padding = (f32)pad;
    popup->gap = 2;
    popup->radius = 4.0f;
    popup->background = (mu_Color){24, 28, 36, 255};
    popup->border = (mu_Color){66, 76, 92, 255};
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
    btn->background = active ? (mu_Color){38, 72, 118, 255} : (mu_Color){24, 28, 36, 255};
    btn->color = disabled ? DIM_FG : (active ? (mu_Color){244, 248, 255, 255} : LIGHT_FG);
    if (disabled) btn->flags |= UI_DISABLED;
    int clicked = ui_clicked(app, btn);
    if (clicked) menu->any_clicked = 1;
    return clicked;
}

static void pane_overflow_end(App *app, const AppState *state, PaneOverflowMenu *menu,
                              PaneHeaderAction *header_action) {
    if (!header_action->inline_splits) {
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

static void pane_apply_header_action(App *app, AppState *state, int pane_index, PaneHeaderAction act) {
    if (act.close_pane) {
        pane_close_leaf(app, state, pane_index);
        return;
    }
    if (act.split_h) {
        int next_view = state->pane_view[pane_index] == VIEW_TREEMAP ? VIEW_TREEMAP : VIEW_SOURCE;
        int created = pane_split_node(app, state, pane_index, PANE_SPLIT_H, next_view, 0.5f);
        if (created >= 0 && next_view == VIEW_TREEMAP) {
            /* Default side-by-side comparison to a contrasting color lens. */
            state->pane_color[created] = (state->pane_color[pane_index] == COLOR_FILE_TYPE)
                                         ? COLOR_ACTIVITY_HEAT : COLOR_FILE_TYPE;
        }
        return;
    }
    if (act.split_v) {
        int next_view = state->pane_view[pane_index] == VIEW_TREEMAP ? VIEW_METRICS_TABLE : VIEW_GIT_DIFF;
        pane_split_node(app, state, pane_index, PANE_SPLIT_V, next_view, 0.55f);
    }
}

#endif /* MANAGERC_VIEWS_H */
