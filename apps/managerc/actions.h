#ifndef MANAGERC_ACTIONS_H
#define MANAGERC_ACTIONS_H

/* Milestone 6: Binary TargetRef helpers, Viewer Capability Registry & Ranker,
 * ContextBits builder, and unified Action schema.
 *
 * Source of truth is real C code + flat POD structs; text URIs are edge
 * adapters only (Command Palette / Copy Address / CLI / [viewers] INI). */

typedef enum {
    ACT_NONE = 0,
    /* Target / semantic viewer verbs */
    ACT_OPEN,
    ACT_OPEN_ALT,
    ACT_OPEN_WITH_VIEW,
    ACT_ZOOM,
    ACT_HIDE,
    ACT_UNHIDE_ALL,
    /* Panel-specific & workspace navigation */
    ACT_FIND,
    ACT_NAV_BACK,
    ACT_NAV_FORWARD,
    ACT_ZOOM_ROOT,
    /* Global workspace modals & toggles */
    ACT_OPEN_PROJECT,
    ACT_QUICK_JUMP,
    ACT_COMMAND_PALETTE,
    ACT_TOGGLE_OPTIONS,
    ACT_TOGGLE_FILE_RAIL,
    ACT_TOGGLE_DECISIONS,
    /* Tab & pane windowing */
    ACT_TAB_NEW,
    ACT_TAB_CLOSE,
    ACT_TAB_REOPEN,
    ACT_TAB_NEXT,
    ACT_TAB_PREV,
    ACT_TAB_SELECT_SLOT,
    ACT_PANE_SPLIT_H,
    ACT_PANE_SPLIT_V,
    ACT_PANE_CLOSE,
    ACT_PANE_FLOAT_TOGGLE,
    ACT_PANE_COMPARE_TREEMAPS,
    /* Simulation shortcuts */
    ACT_SIM_FAKE_EDIT,
    ACT_SIM_FAKE_COMMIT,
    ACT_SIM_SHOWCASE,
    ACT_COUNT,
} ActionId;

enum {
    ACT_FLAG_NONE          = 0,
    ACT_FLAG_UNDOABLE      = 1u << 0,
    ACT_FLAG_NEEDS_CONFIRM = 1u << 1,
    ACT_FLAG_NEEDS_TARGET  = 1u << 2,
};

typedef struct {
    ActionId    id;
    const char *name;
    const char *label;
    const char *category;
    u32         flags;
} ActionDef;

static const ActionDef ACTIONS_SCHEMA[ACT_COUNT] = {
    [ACT_NONE]                  = { ACT_NONE,                  "none",             "",                     "",           0 },
    [ACT_OPEN]                  = { ACT_OPEN,                  "open",             "Open",                 "Target",     ACT_FLAG_UNDOABLE | ACT_FLAG_NEEDS_TARGET },
    [ACT_OPEN_ALT]              = { ACT_OPEN_ALT,              "open_alt",         "Open Alternate View",  "Target",     ACT_FLAG_UNDOABLE | ACT_FLAG_NEEDS_TARGET },
    [ACT_OPEN_WITH_VIEW]        = { ACT_OPEN_WITH_VIEW,        "open_with",        "Open With Viewer",     "Target",     ACT_FLAG_UNDOABLE | ACT_FLAG_NEEDS_TARGET },
    [ACT_ZOOM]                  = { ACT_ZOOM,                  "zoom",             "Zoom Into Folder",     "Navigation", ACT_FLAG_UNDOABLE | ACT_FLAG_NEEDS_TARGET },
    [ACT_HIDE]                  = { ACT_HIDE,                  "hide",             "Hide Item",            "Filter",     ACT_FLAG_UNDOABLE | ACT_FLAG_NEEDS_TARGET },
    [ACT_UNHIDE_ALL]            = { ACT_UNHIDE_ALL,            "unhide_all",       "Show All Hidden",      "Filter",     ACT_FLAG_UNDOABLE },
    [ACT_FIND]                  = { ACT_FIND,                  "find",             "Find in Active Pane",  "Pane",       0 },
    [ACT_NAV_BACK]              = { ACT_NAV_BACK,              "nav_back",         "Back",                 "Navigation", ACT_FLAG_UNDOABLE },
    [ACT_NAV_FORWARD]           = { ACT_NAV_FORWARD,           "nav_forward",      "Forward",              "Navigation", ACT_FLAG_UNDOABLE },
    [ACT_ZOOM_ROOT]             = { ACT_ZOOM_ROOT,             "zoom_root",        "Zoom to Project Root", "Navigation", ACT_FLAG_UNDOABLE },
    [ACT_OPEN_PROJECT]          = { ACT_OPEN_PROJECT,          "open_project",     "Open Project",         "Project",    0 },
    [ACT_QUICK_JUMP]            = { ACT_QUICK_JUMP,            "quick_jump",       "Go to File or Folder", "Jump",       0 },
    [ACT_COMMAND_PALETTE]       = { ACT_COMMAND_PALETTE,       "command_palette",  "Command Palette",      "Jump",       0 },
    [ACT_TOGGLE_OPTIONS]        = { ACT_TOGGLE_OPTIONS,        "toggle_options",   "Options",              "View",       0 },
    [ACT_TOGGLE_FILE_RAIL]      = { ACT_TOGGLE_FILE_RAIL,      "toggle_rail",      "Toggle File Sidebar",  "View",       ACT_FLAG_UNDOABLE },
    [ACT_TOGGLE_DECISIONS]      = { ACT_TOGGLE_DECISIONS,      "toggle_decisions", "Toggle Decision Inbox", "View",       ACT_FLAG_UNDOABLE },
    [ACT_TAB_NEW]               = { ACT_TAB_NEW,               "tab_new",          "New Tab",              "Tab",        ACT_FLAG_UNDOABLE },
    [ACT_TAB_CLOSE]             = { ACT_TAB_CLOSE,             "tab_close",        "Close Tab",            "Tab",        ACT_FLAG_UNDOABLE },
    [ACT_TAB_REOPEN]            = { ACT_TAB_REOPEN,            "tab_reopen",       "Reopen Closed Tab",    "Tab",        ACT_FLAG_UNDOABLE },
    [ACT_TAB_NEXT]              = { ACT_TAB_NEXT,              "tab_next",         "Next Tab",             "Tab",        ACT_FLAG_UNDOABLE },
    [ACT_TAB_PREV]              = { ACT_TAB_PREV,              "tab_prev",         "Previous Tab",         "Tab",        ACT_FLAG_UNDOABLE },
    [ACT_TAB_SELECT_SLOT]       = { ACT_TAB_SELECT_SLOT,       "tab_slot",         "Select Tab Slot",      "Tab",        ACT_FLAG_UNDOABLE },
    [ACT_PANE_SPLIT_H]          = { ACT_PANE_SPLIT_H,          "pane_split_h",     "Split Right",          "Pane",       ACT_FLAG_UNDOABLE },
    [ACT_PANE_SPLIT_V]          = { ACT_PANE_SPLIT_V,          "pane_split_v",     "Split Down",           "Pane",       ACT_FLAG_UNDOABLE },
    [ACT_PANE_CLOSE]            = { ACT_PANE_CLOSE,            "pane_close",       "Close Active Pane",    "Pane",       ACT_FLAG_UNDOABLE },
    [ACT_PANE_FLOAT_TOGGLE]     = { ACT_PANE_FLOAT_TOGGLE,     "pane_float",       "Float / Dock Pane",    "Pane",       ACT_FLAG_UNDOABLE },
    [ACT_PANE_COMPARE_TREEMAPS] = { ACT_PANE_COMPARE_TREEMAPS, "pane_compare_tm",  "Compare Two Treemaps", "Pane",       ACT_FLAG_UNDOABLE },
    [ACT_SIM_FAKE_EDIT]         = { ACT_SIM_FAKE_EDIT,         "sim_edit",         "Sim: Fake Edit",       "Sim",        0 },
    [ACT_SIM_FAKE_COMMIT]       = { ACT_SIM_FAKE_COMMIT,       "sim_commit",       "Sim: Fake Commit",     "Sim",        0 },
    [ACT_SIM_SHOWCASE]          = { ACT_SIM_SHOWCASE,          "sim_showcase",     "Sim: Showcase",        "Sim",        0 },
};

typedef struct {
    ActionId        verb;
    ActionPlacement placement;
    TargetRef       target;
    i32             source_pane;
    i32             arg; /* e.g., explicit view_kind for ACT_OPEN_WITH_VIEW, or tab slot */
} ActionInvocation;

/* ---- Binary TargetRef constructors & rescan-healing resolvers ---- */

static TargetRef target_none(void) {
    TargetRef r;
    MemoryZero(&r, sizeof r);
    return r;
}

static TargetRef target_from_node(const ProjectView *v, i32 node_index, i32 line) {
    TargetRef r = target_none();
    if (!v || node_index < 0 || node_index >= v->tree_count) return r;
    const ProjectTreeNode *n = &v->tree[node_index];
    r.kind = TARGET_NODE;
    r.index = node_index;
    r.line = line > 0 ? line : 0;
    if (n->is_dir) r.flags |= TARGET_FLAG_DIR;
    else r.flags |= TARGET_FLAG_FILE;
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

static TargetRef target_from_relpath(const ProjectView *v, const char *relpath, i32 line) {
    if (!v || !relpath || !relpath[0]) return target_none();
    i32 idx = tm_find_by_relpath(v, relpath);
    if (idx >= 0) return target_from_node(v, idx, line);
    TargetRef r = target_none();
    r.kind = TARGET_NODE;
    r.flags = TARGET_FLAG_FILE;
    r.index = -1;
    r.line = line > 0 ? line : 0;
    r.id_hash = tm_hash_cstr(FNV1A_64_OFFSET, relpath);
    return r;
}

static i32 target_resolve_node(const ProjectView *v, TargetRef ref) {
    if (!v || ref.kind != TARGET_NODE) return -1;
    if (ref.index >= 0 && ref.index < v->tree_count) {
        if (ref.index == 0 || ref.id_hash == 0) return ref.index;
        char rel[512];
        if (tm_relpath(v, ref.index, rel, (i32)sizeof rel) > 0 &&
            tm_hash_cstr(FNV1A_64_OFFSET, rel) == ref.id_hash) {
            return ref.index;
        }
    }
    if (ref.id_hash == 0) return -1;
    /* Auto-heal after tree rescans by matching path hash. */
    i32 count = Min(v->tree_count, PROJECT_TREE_MAX);
    for (i32 i = 1; i < count; ++i) {
        char rel[512];
        if (tm_relpath(v, i, rel, (i32)sizeof rel) > 0 &&
            tm_hash_cstr(FNV1A_64_OFFSET, rel) == ref.id_hash) {
            return i;
        }
    }
    return -1;
}

static i32 target_extract_ext_lower(const char *name, char *out, i32 cap) {
    if (!name || !out || cap <= 1) return 0;
    out[0] = '\0';
    i32 len = (i32)cstring8_length(name);
    i32 dot = -1;
    for (i32 i = len - 1; i >= 0; --i) {
        if (name[i] == '/') break;
        if (name[i] == '.') {
            dot = i;
            break;
        }
    }
    if (dot < 0 || dot + 1 >= len) return 0;
    i32 n = 0;
    for (i32 i = dot; i < len && n + 1 < cap; ++i) {
        char c = name[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        out[n++] = c;
    }
    out[n] = '\0';
    return n;
}

/* ---- Viewer Capability Registry & Ranker ---- */

enum {
    VIEWER_REG_MAX = 24,
    VIEWER_SENTINEL_MILLER = -2, /* VIEW_FILES + miller_mode = 1 */
};

typedef struct {
    i32       view_kind;  /* VIEW_* or VIEW_KIND_COUNT + plugin_idx; VIEWER_SENTINEL_MILLER for Miller */
    ViewerCap cap;
} ViewerEntry;

typedef struct {
    i32         count;
    ViewerEntry entries[VIEWER_REG_MAX];
} ViewerCapRegistry;

static ViewerCapRegistry g_viewer_caps;

static void viewer_cap_push(ViewerCapRegistry *reg, i32 view_kind, const ViewerCap *cap) {
    if (!reg || !cap || reg->count >= VIEWER_REG_MAX) return;
    reg->entries[reg->count].view_kind = view_kind;
    reg->entries[reg->count].cap = *cap;
    reg->count++;
}

static void viewer_caps_refresh(App *app) {
    g_viewer_caps.count = 0;

    /* Built-in viewers (real C capabilities, zero hardcoding in keymap). */
    ViewerCap src_cap = {
        .scheme = "source",
        .label = "Source",
        .accepts = VIEWER_CAP_FILE | VIEWER_CAP_DIRTY | VIEWER_CAP_TOOLTIP,
        .requires_all = 0,
        .extensions = "*",
        .preferred_ctx = CTX_VIEW_SOURCE,
        .base_priority = 50,
    };
    viewer_cap_push(&g_viewer_caps, VIEW_SOURCE, &src_cap);

    ViewerCap diff_cap = {
        .scheme = "diff",
        .label = "Git Diff",
        .accepts = VIEWER_CAP_FILE | VIEWER_CAP_DIRTY | VIEWER_CAP_PROJECT_ROOT | VIEWER_CAP_TOOLTIP,
        .requires_all = 0,
        .extensions = "*",
        .preferred_ctx = CTX_LENS_GIT_DIFF | CTX_VIEW_DIFF,
        .base_priority = 35,
    };
    viewer_cap_push(&g_viewer_caps, VIEW_GIT_DIFF, &diff_cap);

    ViewerCap tbl_cap = {
        .scheme = "table",
        .label = "Metrics Table",
        .accepts = VIEWER_CAP_DIR | VIEWER_CAP_PROJECT_ROOT,
        .requires_all = 0,
        .extensions = "",
        .preferred_ctx = CTX_VIEW_TABLE,
        .base_priority = 40,
    };
    viewer_cap_push(&g_viewer_caps, VIEW_METRICS_TABLE, &tbl_cap);

    ViewerCap miller_cap = {
        .scheme = "miller",
        .label = "Miller Columns",
        .accepts = VIEWER_CAP_DIR | VIEWER_CAP_PROJECT_ROOT,
        .requires_all = 0,
        .extensions = "",
        .preferred_ctx = 0,
        .base_priority = 48,
    };
    viewer_cap_push(&g_viewer_caps, VIEWER_SENTINEL_MILLER, &miller_cap);

    ViewerCap files_cap = {
        .scheme = "files",
        .label = "Files",
        .accepts = VIEWER_CAP_DIR | VIEWER_CAP_PROJECT_ROOT,
        .requires_all = 0,
        .extensions = "",
        .preferred_ctx = CTX_VIEW_FILES,
        .base_priority = 36,
    };
    viewer_cap_push(&g_viewer_caps, VIEW_FILES, &files_cap);

    ViewerCap dec_cap = {
        .scheme = "decisions",
        .label = "Decisions",
        .accepts = VIEWER_CAP_DECISION | VIEWER_CAP_PROJECT_ROOT | VIEWER_CAP_TOOLTIP,
        .requires_all = 0,
        .extensions = "",
        .preferred_ctx = CTX_VIEW_DECISIONS,
        .base_priority = 60,
    };
    viewer_cap_push(&g_viewer_caps, VIEW_DECISIONS, &dec_cap);

    /* Auxiliary ViewPlugins query their live ViewerCap via HostAPI.plugin_viewer_caps(). */
    for (i32 i = 0; i < g_view_registry.count; ++i) {
        ViewerCap pcap;
        MemoryZero(&pcap, sizeof pcap);
        i32 got = 0;
        if (app && app->host && app->host->plugin_viewer_caps) {
            got = app->host->plugin_viewer_caps(g_view_registry.names[i], &pcap);
        }
        if (!got) {
            cstr_fmt(pcap.scheme, sizeof pcap.scheme, "%s", g_view_registry.names[i]);
            cstr_fmt(pcap.label, sizeof pcap.label, "%s", g_view_registry.labels[i]);
            pcap.accepts = VIEWER_CAP_PROJECT_ROOT;
            pcap.base_priority = 25;
        }
        viewer_cap_push(&g_viewer_caps, VIEW_KIND_COUNT + i, &pcap);
    }
}

static i32 viewer_ext_list_match(const char *ext_list, const char *ext, i32 *out_exact) {
    if (out_exact) *out_exact = 0;
    if (!ext_list || !ext_list[0]) return 0;
    if (ext_list[0] == '*' && ext_list[1] == '\0') return 1;
    if (!ext || !ext[0]) return 0;
    const char *p = ext_list;
    while (*p) {
        while (*p == ' ' || *p == ',') p++;
        if (!*p) break;
        const char *start = p;
        while (*p && *p != ',' && *p != ' ') p++;
        i32 tlen = (i32)(p - start);
        if (tlen == 1 && start[0] == '*') return 1;
        i32 elen = (i32)cstring8_length(ext);
        if (tlen == elen) {
            i32 eq = 1;
            for (i32 i = 0; i < tlen; ++i) {
                char a = start[i];
                if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
                if (a != ext[i]) {
                    eq = 0;
                    break;
                }
            }
            if (eq) {
                if (out_exact) *out_exact = 1;
                return 1;
            }
        }
    }
    return 0;
}

typedef struct {
    i32 view_kind;
    i32 score;
    const ViewerCap *cap;
} RankedViewer;

static i32 viewer_rank_for_target(u32 ctx, const ProjectView *v, TargetRef target,
                                  RankedViewer *out, i32 max_out) {
    if (!out || max_out <= 0) return 0;
    u32 traits = 0;
    char ext[24];
    ext[0] = '\0';

    if (target.kind == TARGET_NODE && v) {
        i32 ni = target_resolve_node(v, target);
        if (ni >= 0 && ni < v->tree_count) {
            const ProjectTreeNode *n = &v->tree[ni];
            traits |= n->is_dir ? VIEWER_CAP_DIR : VIEWER_CAP_FILE;
            if (n->is_binary) traits |= VIEWER_CAP_BINARY;
            if (v->git_available && n->git_status != PROJECT_GIT_NONE) traits |= VIEWER_CAP_DIRTY;
            if (!n->is_dir) target_extract_ext_lower(tm_node_name(v, ni), ext, (i32)sizeof ext);
        } else {
            traits |= (target.flags & TARGET_FLAG_DIR) ? VIEWER_CAP_DIR : VIEWER_CAP_FILE;
            if (target.flags & TARGET_FLAG_BINARY) traits |= VIEWER_CAP_BINARY;
            if (target.flags & TARGET_FLAG_DIRTY) traits |= VIEWER_CAP_DIRTY;
        }
    } else if (target.kind == TARGET_DECISION) {
        traits = VIEWER_CAP_DECISION;
    } else {
        traits = VIEWER_CAP_PROJECT_ROOT;
    }

    /* Check user [viewers] INI preference for this extension. */
    const char *ini_pref_scheme = NULL;
    if (v && ext[0] && v->options.viewer_rule_count > 0) {
        i32 rcnt = Min(v->options.viewer_rule_count, PROJECT_VIEWER_RULES_MAX);
        for (i32 r = 0; r < rcnt; ++r) {
            if (cstr_match(v->options.viewer_rules[r].ext, ext)) {
                ini_pref_scheme = v->options.viewer_rules[r].scheme;
                break;
            }
        }
    }

    i32 count = 0;
    for (i32 i = 0; i < g_viewer_caps.count; ++i) {
        const ViewerEntry *e = &g_viewer_caps.entries[i];
        const ViewerCap *c = &e->cap;
        if ((c->accepts & traits) == 0) continue;
        if (c->requires_all && ((traits & c->requires_all) != c->requires_all)) continue;

        /* File target checks: require extension match (or explicit binary acceptance). */
        i32 exact_ext = 0;
        if (traits & VIEWER_CAP_FILE) {
            if (!(c->accepts & VIEWER_CAP_FILE)) continue;
            if (c->extensions[0] && !viewer_ext_list_match(c->extensions, ext, &exact_ext)) continue;
            /* Git Diff only applies to files when git is available or in Git Diff lens. */
            if (e->view_kind == VIEW_GIT_DIFF && v && !v->git_available && !(ctx & CTX_LENS_GIT_DIFF)) continue;
        } else if (traits & VIEWER_CAP_DIR) {
            if (!(c->accepts & VIEWER_CAP_DIR)) continue;
        }

        i32 score = c->base_priority;
        if (exact_ext) score += 45;
        if (c->preferred_ctx && (ctx & c->preferred_ctx)) {
            if (e->view_kind != VIEW_GIT_DIFF || !(traits & VIEWER_CAP_FILE) || (traits & VIEWER_CAP_DIRTY)) {
                score += 40;
            }
        }
        if (e->view_kind == VIEW_GIT_DIFF && (traits & VIEWER_CAP_DIRTY)) score += 10;
        if ((traits & VIEWER_CAP_BINARY) && !(c->accepts & VIEWER_CAP_BINARY) && !exact_ext) score -= 25;
        if (ini_pref_scheme && cstr_match(c->scheme, ini_pref_scheme)) score += 100;

        /* Insertion sort descending by score. */
        i32 pos = count < max_out ? count : max_out - 1;
        if (count == max_out && score <= out[pos].score) continue;
        while (pos > 0 && score > out[pos - 1].score) {
            out[pos] = out[pos - 1];
            pos--;
        }
        out[pos] = (RankedViewer){ .view_kind = e->view_kind, .score = score, .cap = c };
        if (count < max_out) count++;
    }
    return count;
}

static u32 action_build_context(const AppState *st, const ProjectView *v, i32 pane_index, TargetRef target) {
    u32 ctx = CTX_GLOBAL;
    if (!st) return ctx;
    if (st->modal != 0) ctx |= CTX_MODAL | CTX_TEXT_INPUT;
    else ctx |= CTX_WORKSPACE;

    if (st->finding || st->decision_editing || g_tm_find_active) ctx |= CTX_TEXT_INPUT;
    if (st->options_open || g_tm_options_pane >= 0 || g_pane_overflow_open >= 0) ctx |= CTX_POPUP;
    if (nav_can_back(st)) ctx |= CTX_CAN_BACK;
    if (nav_can_forward(st)) ctx |= CTX_CAN_FORWARD;

    i32 p = (pane_index >= 0 && pane_index < PANE_MAX && pane_is_leaf_kind(st->pane_kind[pane_index]))
            ? pane_index : Clamp(0, st->active_pane, PANE_MAX - 1);
    if (p >= 0 && p < PANE_MAX && pane_is_leaf_kind(st->pane_kind[p])) {
        i32 vk = st->pane_view[p];
        if (pane_is_treemap_view(vk)) {
            ctx |= CTX_VIEW_TREEMAP;
            if (st->pane_color[p] == COLOR_GIT_DIFF) ctx |= CTX_LENS_GIT_DIFF;
        } else if (vk == VIEW_SOURCE) {
            ctx |= CTX_VIEW_SOURCE;
            if (st->anchor != st->caret) ctx |= CTX_HAS_SELECTION;
        } else if (vk == VIEW_GIT_DIFF) {
            ctx |= CTX_VIEW_DIFF;
        } else if (vk == VIEW_METRICS_TABLE) {
            ctx |= CTX_VIEW_TABLE;
        } else if (vk == VIEW_FILES) {
            ctx |= CTX_VIEW_FILES;
        } else if (vk == VIEW_DECISIONS) {
            ctx |= CTX_VIEW_DECISIONS;
            if (st->decision_sel_mask != 0 || st->decision_selected >= 0) ctx |= CTX_HAS_SELECTION;
        }
    }

    if (target.kind == TARGET_NODE) {
        i32 ni = v ? target_resolve_node(v, target) : -1;
        if (ni >= 0 && v && ni < v->tree_count) {
            const ProjectTreeNode *n = &v->tree[ni];
            ctx |= n->is_dir ? CTX_TARGET_DIR : CTX_TARGET_FILE;
            if (n->is_binary) ctx |= CTX_TARGET_BINARY;
            if (v->git_available && n->git_status != PROJECT_GIT_NONE) ctx |= CTX_TARGET_DIRTY;
        } else {
            if (target.flags & TARGET_FLAG_DIR) ctx |= CTX_TARGET_DIR;
            else ctx |= CTX_TARGET_FILE;
            if (target.flags & TARGET_FLAG_BINARY) ctx |= CTX_TARGET_BINARY;
            if (target.flags & TARGET_FLAG_DIRTY) ctx |= CTX_TARGET_DIRTY;
        }
    }
    return ctx;
}

static i32 action_dispatch(App *app, AppState *st, const ProjectAPI *api,
                           u32 ctx, ActionInvocation inv);
static void target_ctx_menu_open(i32 pane_index, TargetRef target, u32 ctx, i32 x, i32 y);

#endif /* MANAGERC_ACTIONS_H */
