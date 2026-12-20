#ifndef MANAGERC_VIEW_URI_H
#define MANAGERC_VIEW_URI_H

/* Unified View URI model (Phase 5C):
 * Every pane/tab represents a declarative View URI:
 *   treemap://<dir>?lens=<l>&metric=<m>
 *   source://<path>#L<line>
 *   diff://<path>  |  diff://?scope=all
 *   table://?sort=<col>&dir=<asc|desc>
 *   decisions://?filter=<f>
 *   files://<dir>  |  miller://<dir>
 *   graph://  |  hotspots://  |  recorder://  |  plugin://<name>
 *
 * Raw URIs remain internal (exposed in Command Palette / copy-URI / CLI) so
 * normal GUI headers stay clean and readable. */

typedef enum {
    VIEW_NAV_IN_PLACE = 0,
    VIEW_NAV_NEW_TAB = 1,
    VIEW_NAV_NEW_SPLIT = 2,
} ViewNavVerb;

typedef struct {
    i32 valid;
    i32 view_kind;      /* VIEW_* or VIEW_KIND_COUNT + plugin idx */
    i32 line;           /* >0 from #L<n> fragment */
    i32 diff_all;       /* 1 if diff://?scope=all */
    i32 miller_mode;    /* 1 if miller:// */
    i32 color_mode;     /* >=0 if ?lens= specified */
    i32 metric;         /* >=0 if ?metric= specified */
    char path[256];     /* project-relative path or dir */
} ViewURI;

static i32 view_uri_match_prefix(const char *s, const char *prefix) {
    if (!s || !prefix) return 0;
    while (*prefix) {
        char a = *s++;
        char b = *prefix++;
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return 0;
    }
    return 1;
}

static i32 view_uri_parse(const char *raw, ViewURI *out) {
    if (!out) return 0;
    MemoryZero(out, sizeof *out);
    out->color_mode = -1;
    out->metric = -1;
    if (!raw) return 0;
    while (*raw == ' ' || *raw == '\t') raw++;
    const char *sep = NULL;
    for (const char *p = raw; p[0] && p[1] && p[2]; ++p) {
        if (p[0] == ':' && p[1] == '/' && p[2] == '/') {
            sep = p;
            break;
        }
    }
    if (!sep || sep == raw) return 0;

    char scheme[32];
    int slen = (int)(sep - raw);
    if (slen <= 0 || slen >= (int)sizeof(scheme)) return 0;
    for (int i = 0; i < slen; ++i) {
        char ch = raw[i];
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
        scheme[i] = ch;
    }
    scheme[slen] = '\0';

    const char *rest = sep + 3;
    const char *qmark = NULL;
    const char *hash = NULL;
    for (const char *p = rest; *p; ++p) {
        if (*p == '?' && !qmark && !hash) qmark = p;
        else if (*p == '#' && !hash) hash = p;
    }

    const char *path_end = qmark ? qmark : (hash ? hash : rest + cstring8_length(rest));
    while (rest < path_end && *rest == '/') rest++;
    int plen = (int)(path_end - rest);
    if (plen > 0) {
        int copy_n = Min(plen, (int)sizeof(out->path) - 1);
        MemoryCopy(out->path, rest, (u64)copy_n);
        out->path[copy_n] = '\0';
    }

    if (cstr_match(scheme, "source") || cstr_match(scheme, "file")) {
        out->view_kind = VIEW_SOURCE;
    } else if (cstr_match(scheme, "diff")) {
        out->view_kind = VIEW_GIT_DIFF;
    } else if (cstr_match(scheme, "table") || cstr_match(scheme, "metrics")) {
        out->view_kind = VIEW_METRICS_TABLE;
    } else if (cstr_match(scheme, "files")) {
        out->view_kind = VIEW_FILES;
    } else if (cstr_match(scheme, "miller")) {
        out->view_kind = VIEW_FILES;
        out->miller_mode = 1;
    } else if (cstr_match(scheme, "decisions") || cstr_match(scheme, "inbox")) {
        out->view_kind = VIEW_DECISIONS;
    } else if (cstr_match(scheme, "plugin")) {
        int pk = view_find_plugin_kind(out->path);
        if (pk < 0) return 0;
        out->view_kind = pk;
        out->path[0] = '\0';
    } else {
        int pk = view_find_plugin_kind(scheme);
        if (pk < 0) return 0;
        out->view_kind = pk;
    }

    /* Parse #L<line> fragment. */
    if (hash && (hash[1] == 'L' || hash[1] == 'l')) {
        i64 line = cstr_parse_i64_prefix(hash + 2, NULL);
        if (line > 0 && line < 10000000LL) out->line = (i32)line;
    }

    /* Parse lightweight ?key=value pairs. */
    if (qmark) {
        const char *qp = qmark + 1;
        const char *qend = hash ? hash : qp + cstring8_length(qp);
        while (qp < qend) {
            const char *amp = qp;
            while (amp < qend && *amp != '&') amp++;
            if (view_uri_match_prefix(qp, "scope=all")) out->diff_all = 1;
            else if (view_uri_match_prefix(qp, "lens=git_diff")) out->color_mode = COLOR_GIT_DIFF;
            else if (view_uri_match_prefix(qp, "lens=file_type")) out->color_mode = COLOR_FILE_TYPE;
            else if (view_uri_match_prefix(qp, "lens=directory")) out->color_mode = COLOR_DIRECTORY;
            else if (view_uri_match_prefix(qp, "lens=activity")) out->color_mode = COLOR_ACTIVITY_HEAT;
            else if (view_uri_match_prefix(qp, "lens=recency")) out->color_mode = COLOR_RECENCY;
            else if (view_uri_match_prefix(qp, "lens=coupling")) out->color_mode = COLOR_COUPLING;
            else if (view_uri_match_prefix(qp, "lens=linter")) out->color_mode = COLOR_LINT_HEAT;
            else if (view_uri_match_prefix(qp, "lens=repetition")) out->color_mode = COLOR_REPETITION;
            else if (view_uri_match_prefix(qp, "metric=lines")) out->metric = METRIC_LINES;
            else if (view_uri_match_prefix(qp, "metric=code")) out->metric = METRIC_CODE_LINES;
            else if (view_uri_match_prefix(qp, "metric=statements")) out->metric = METRIC_STATEMENTS;
            else if (view_uri_match_prefix(qp, "metric=bytes")) out->metric = METRIC_BYTES;
            qp = (amp < qend) ? amp + 1 : qend;
        }
    }

    out->valid = 1;
    return 1;
}

static void view_uri_format_pane(const ProjectView *v, const AppState *st, int pane_index,
                                 char *out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = '\0';
    if (!st || pane_index < 0 || pane_index >= PANE_MAX) return;
    int vk = st->pane_view[pane_index];
    int at = st->pane_active_tab[pane_index];
    char rel[256];
    rel[0] = '\0';
    if (v && at >= 0 && at < TAB_MAX && st->tab_pane[at] == pane_index) {
        int node = tab_resolve_node(v, (AppState *)st, at);
        if (node > 0 && node < v->tree_count) tm_relpath(v, node, rel, (i32)sizeof(rel));
    }

    if (vk == VIEW_SOURCE) {
        const char *p = rel[0] ? rel : (v ? v->selected : "");
        cstr_fmt(out, (u64)cap, "source://%s", p);
    } else if (vk == VIEW_GIT_DIFF) {
        if (st->diff_all_files) cstr_fmt(out, (u64)cap, "diff://?scope=all");
        else {
            const char *p = rel[0] ? rel : (v && v->diff_target[0] ? v->diff_target : (v ? v->selected : ""));
            cstr_fmt(out, (u64)cap, "diff://%s", p);
        }
    } else if (vk == VIEW_METRICS_TABLE) {
        cstr_fmt(out, (u64)cap, "table://");
    } else if (vk == VIEW_FILES) {
        cstr_fmt(out, (u64)cap, "%s://%s", st->files_miller_mode ? "miller" : "files",
                 v ? v->directory : "");
    } else if (vk == VIEW_DECISIONS) {
        cstr_fmt(out, (u64)cap, "decisions://");
    } else {
        const char *pname = view_plugin_name_for_kind(vk);
        if (!pname) pname = "treemap";
        if (pane_is_treemap_view(vk) && v) {
            char zrel[256];
            zrel[0] = '\0';
            int z = st->pane_zoom[pane_index];
            if (z > 0 && z < v->tree_count) tm_relpath(v, z, zrel, (i32)sizeof(zrel));
            cstr_fmt(out, (u64)cap, "treemap://%s", zrel);
        } else {
            cstr_fmt(out, (u64)cap, "%s://", pname);
        }
    }
}

/* Execute any parsed ViewURI with uniform mouse/keyboard verb semantics:
 *   VIEW_NAV_IN_PLACE  (Left-click / Enter)  -- navigate active tab & push history
 *   VIEW_NAV_NEW_TAB   (Middle-click)        -- open new tab in target pane
 *   VIEW_NAV_NEW_SPLIT (Ctrl+Click)          -- split target pane and open URI */
static int view_uri_navigate(App *app, AppState *st, const ProjectAPI *api,
                             int source_pane, const ViewURI *uri, ViewNavVerb verb) {
    if (!app || !st || !api || !api->view || !uri || !uri->valid) return 0;
    const ProjectView *v = api->view;
    pane_ensure_init(st);
    int pane = (source_pane >= 0 && source_pane < PANE_MAX && pane_is_leaf_kind(st->pane_kind[source_pane]))
               ? source_pane : Clamp(0, st->active_pane, PANE_MAX - 1);
    int target_node = uri->path[0] ? tm_find_by_relpath(v, uri->path) : 0;
    if (target_node < 0) target_node = 0;

    if (uri->line > 0 && uri->path[0]) {
        st->pending_source_line = uri->line;
        StrBuf pb = sb_from_buf((char *)st->pending_source_path, sizeof(st->pending_source_path));
        sb_cstr(&pb, uri->path);
    }

    if (verb == VIEW_NAV_NEW_SPLIT) {
        int created = pane_split_node(app, st, pane, PANE_SPLIT_H, uri->view_kind, 0.54f);
        if (created < 0) created = pane;
        pane = created;
        verb = VIEW_NAV_IN_PLACE;
    }

    if (verb == VIEW_NAV_NEW_TAB) {
        if (uri->view_kind == VIEW_FILES) st->files_miller_mode = uri->miller_mode;
        if (uri->view_kind == VIEW_GIT_DIFF) st->diff_all_files = uri->diff_all;
        int nt = tab_open_in_pane(app, st, api, pane, uri->view_kind, target_node, uri->path, 1);
        if (nt >= 0) {
            if (pane_is_treemap_view(uri->view_kind)) {
                if (uri->color_mode >= 0) st->pane_color[pane] = uri->color_mode;
                if (uri->metric >= 0) st->pane_metric[pane] = uri->metric;
                st->pane_zoom[pane] = target_node;
                tm_rpc_sync_pane(app, pane, st->pane_metric[pane], st->pane_color[pane],
                                 target_node, -1, -1, 0);
            }
            return 1;
        }
    }

    /* VIEW_NAV_IN_PLACE: push current location onto history so Back returns cleanly! */
    nav_ensure_init(st);
    nav_undo_push(app, st);
    pane_undo_push(app, st);

    int prev_vk = st->pane_view[pane];
    u8 prev_nav = pane_is_treemap_view(prev_vk) ? NAV_ENTRY_TREEMAP
                : prev_vk == VIEW_GIT_DIFF ? NAV_ENTRY_GIT_DIFF
                : prev_vk == VIEW_DECISIONS ? NAV_ENTRY_DECISIONS
                : NAV_ENTRY_SOURCE;
    int prev_node = pane_is_treemap_view(prev_vk) ? st->pane_zoom[pane]
                  : (st->pane_active_tab[pane] >= 0 && st->pane_active_tab[pane] < TAB_MAX
                     ? st->tab_node[st->pane_active_tab[pane]] : 0);
    if (st->nav_view[st->nav_pos] != prev_nav || st->nav_pane[st->nav_pos] != (u8)pane ||
        st->nav_hist[st->nav_pos] != prev_node) {
        nav_append_entry(st, prev_nav, (u8)pane, prev_node, st->pane_zoom[pane]);
    }

    u8 next_nav = pane_is_treemap_view(uri->view_kind) ? NAV_ENTRY_TREEMAP
                : uri->view_kind == VIEW_GIT_DIFF ? NAV_ENTRY_GIT_DIFF
                : uri->view_kind == VIEW_DECISIONS ? NAV_ENTRY_DECISIONS
                : NAV_ENTRY_SOURCE;
    nav_append_entry(st, next_nav, (u8)pane, target_node,
                     pane_is_treemap_view(uri->view_kind) ? target_node : st->pane_zoom[pane]);

    st->pane_view[pane] = uri->view_kind;
    st->pane_preview_view[pane] = uri->view_kind;
    st->active_pane = pane;
    st->source_focus = (uri->view_kind == VIEW_SOURCE) ? 1 : 0;
    if (uri->view_kind == VIEW_FILES) st->files_miller_mode = uri->miller_mode;
    if (uri->view_kind == VIEW_GIT_DIFF) {
        st->diff_all_files = uri->diff_all;
        st->pane_scroll[pane] = 0;
    }
    if (pane_is_treemap_view(uri->view_kind)) {
        st->pane_zoom[pane] = target_node;
        st->treemap_zoom = target_node;
        if (uri->color_mode >= 0) st->pane_color[pane] = uri->color_mode;
        if (uri->metric >= 0) st->pane_metric[pane] = uri->metric;
        tm_rpc_sync_pane(app, pane, st->pane_metric[pane], st->pane_color[pane],
                         target_node, -1, -1, 2);
    }

    int at = st->pane_active_tab[pane];
    if (at >= 0 && at < TAB_MAX && st->tab_pane[at] == pane) {
        st->tab_view[at] = uri->view_kind;
        st->tab_node[at] = target_node;
        st->tab_path_hash[at] = uri->path[0] ? tm_hash_cstr(FNV1A_64_OFFSET, uri->path) : 0ULL;
    }
    st->anchor = st->caret = st->finding = 0;
    st->source_offset = 0;
    st->source_px = st->source_velocity = 0;
    pane_sync_flags(st);
    undo_commit(app);

    if (uri->view_kind == VIEW_SOURCE && uri->path[0]) {
        send_path(api, "select ", str8_cstring(uri->path));
    } else if (uri->view_kind == VIEW_GIT_DIFF) {
        if (uri->diff_all || !uri->path[0]) {
            if (api->request) api->request("diff");
        } else {
            send_path(api, "select ", str8_cstring(uri->path));
            send_path(api, "diff ", str8_cstring(uri->path));
        }
    } else if (uri->view_kind == VIEW_FILES && uri->path[0]) {
        send_path(api, "cd ", str8_cstring(uri->path));
    }
    return 1;
}

#endif /* MANAGERC_VIEW_URI_H */
