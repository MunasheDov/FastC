#ifndef MANAGERC_ACTION_DISPATCH_H
#define MANAGERC_ACTION_DISPATCH_H

/* Milestone 6: Unified Action Dispatcher & Capability-Driven Target Context Menu.
 * Every hotkey, mouse click, context menu item, Command Palette command, and
 * auxiliary plugin action executes through action_dispatch() using binary TargetRef
 * and ViewerCap ranking. */

typedef struct {
    i32       active;
    i32       pane_index;
    i32       x;
    i32       y;
    i32       just_opened;
    u32       ctx;
    TargetRef target;
} TargetContextMenu;

static TargetContextMenu g_target_ctx_menu;

static void target_ctx_menu_open(i32 pane_index, TargetRef target, u32 ctx, i32 x, i32 y) {
    g_target_ctx_menu.active = 1;
    g_target_ctx_menu.pane_index = pane_index;
    g_target_ctx_menu.target = target;
    g_target_ctx_menu.ctx = ctx;
    g_target_ctx_menu.x = x;
    g_target_ctx_menu.y = y;
    g_target_ctx_menu.just_opened = 1;
}

static void target_ctx_menu_close(void) {
    g_target_ctx_menu.active = 0;
}

static i32 action_open_target_in_view(App *app, AppState *st, const ProjectAPI *api,
                                      i32 pane_index, TargetRef target,
                                      i32 chosen_view, ActionPlacement placement) {
    const ProjectView *v = api ? api->view : NULL;
    if (!st || !v) return 0;
    pane_ensure_init(st);
    i32 tp = (pane_index >= 0 && pane_index < PANE_MAX && pane_is_leaf_kind(st->pane_kind[pane_index]))
             ? pane_index : Clamp(0, st->active_pane, PANE_MAX - 1);

    i32 actual_view = (chosen_view == VIEWER_SENTINEL_MILLER) ? VIEW_FILES : chosen_view;
    i32 want_miller = (chosen_view == VIEWER_SENTINEL_MILLER);

    i32 ni = (target.kind == TARGET_NODE) ? target_resolve_node(v, target) : -1;
    char rel[512];
    rel[0] = '\0';
    if (ni > 0 && ni < v->tree_count) {
        tm_relpath(v, ni, rel, (i32)sizeof rel);
    }

    if (target.line > 0 && rel[0]) {
        st->pending_source_line = target.line;
        cstr_fmt((char *)st->pending_source_path, sizeof st->pending_source_path, "%s", rel);
    }

    /* PLACE_FLOATING: open as a new tab then tear off into a floating pane (Milestone 7 ready). */
    if (placement == PLACE_FLOATING) {
        action_open_target_in_view(app, st, api, tp, target, chosen_view, PLACE_NEW_TAB);
        pane_float_active(app, st, api, tp);
        return 1;
    }

    if (placement == PLACE_NEW_TAB) {
        if (want_miller) {
            undo_push(app, &st->files_miller_mode, sizeof(st->files_miller_mode));
            st->files_miller_mode = 1;
        }
        if (actual_view == VIEW_SOURCE && rel[0]) {
            pane_open_file_in_new_pane(app, st, api, tp, rel);
            return 1;
        }
        if (actual_view == VIEW_GIT_DIFF && rel[0]) {
            pane_open_diff_in_new_pane(app, st, api, tp, rel);
            return 1;
        }
        if (pane_is_treemap_view(actual_view)) {
            pane_open_treemap_in_new_pane(app, st, api, tp, Max(0, ni));
            return 1;
        }
        if (tab_open_in_pane(app, st, api, tp, actual_view, Max(0, ni), rel, 1) >= 0) {
            if (actual_view == VIEW_FILES && rel[0]) send_path(api, "cd ", str8_cstring(rel));
            return 1;
        }
        return 0;
    }

    if (placement == PLACE_NEW_SPLIT) {
        if (want_miller) {
            undo_push(app, &st->files_miller_mode, sizeof(st->files_miller_mode));
            st->files_miller_mode = 1;
        }
        if ((actual_view == VIEW_SOURCE || actual_view == VIEW_GIT_DIFF) && rel[0]) {
            pane_open_file_in_split(app, st, api, tp, rel, actual_view == VIEW_GIT_DIFF);
            return 1;
        }
        i32 created = pane_split_node(app, st, tp, PANE_SPLIT_H, actual_view, 0.54f);
        if (created >= 0 && created < PANE_MAX) {
            if (pane_is_treemap_view(actual_view) && ni >= 0) {
                st->pane_zoom[created] = ni;
                tm_rpc_sync_pane(app, created, st->pane_metric[created], st->pane_color[created],
                                 ni, st->pane_hide_wrappers[created], st->pane_hide_binaries[created], 0);
            } else if (actual_view == VIEW_FILES && rel[0]) {
                send_path(api, "cd ", str8_cstring(rel));
            }
            return 1;
        }
        return 0;
    }

    /* PLACE_IN_PLACE */
    if (pane_is_treemap_view(actual_view)) {
        nav_zoom_treemap(app, st, api, tp, Max(0, ni));
        return 1;
    }
    if ((actual_view == VIEW_SOURCE || actual_view == VIEW_GIT_DIFF) && rel[0]) {
        if (pane_is_treemap_view(st->pane_view[tp])) {
            nav_enter_file_from_treemap(app, st, api, tp, Max(0, ni),
                                        st->pane_zoom[tp], rel, actual_view == VIEW_GIT_DIFF);
            return 1;
        }
        ViewURI u;
        MemoryZero(&u, sizeof u);
        u.valid = 1;
        u.view_kind = actual_view;
        u.line = target.line;
        u.color_mode = -1;
        u.metric = -1;
        cstr_fmt(u.path, sizeof u.path, "%s", rel);
        return view_uri_navigate(app, st, api, tp, &u, VIEW_NAV_IN_PLACE);
    }

    ViewURI u;
    MemoryZero(&u, sizeof u);
    u.valid = 1;
    u.view_kind = actual_view;
    u.miller_mode = want_miller;
    u.color_mode = -1;
    u.metric = -1;
    if (rel[0]) cstr_fmt(u.path, sizeof u.path, "%s", rel);
    return view_uri_navigate(app, st, api, tp, &u, VIEW_NAV_IN_PLACE);
}

static i32 action_dispatch(App *app, AppState *st, const ProjectAPI *api,
                           u32 ctx, ActionInvocation inv) {
    const ProjectView *v = api ? api->view : NULL;
    if (!st) return 0;
    pane_ensure_init(st);
    i32 tp = (inv.source_pane >= 0 && inv.source_pane < PANE_MAX && pane_is_leaf_kind(st->pane_kind[inv.source_pane]))
             ? inv.source_pane : Clamp(0, st->active_pane, PANE_MAX - 1);

    switch (inv.verb) {
        case ACT_OPEN:
        case ACT_OPEN_ALT: {
            RankedViewer ranked[8];
            i32 rcnt = viewer_rank_for_target(ctx, v, inv.target, ranked, 8);
            if (rcnt <= 0) return 0;
            i32 pick = (inv.verb == ACT_OPEN_ALT && rcnt >= 2) ? 1 : 0;
            return action_open_target_in_view(app, st, api, tp, inv.target, ranked[pick].view_kind, inv.placement);
        }
        case ACT_OPEN_WITH_VIEW: {
            return action_open_target_in_view(app, st, api, tp, inv.target, inv.arg, inv.placement);
        }
        case ACT_ZOOM: {
            i32 tm_kind = view_kind_treemap();
            if (tm_kind < 0) return 0;
            return action_open_target_in_view(app, st, api, tp, inv.target, tm_kind, inv.placement);
        }
        case ACT_HIDE: {
            if (!v || inv.target.kind != TARGET_NODE) return 0;
            i32 ni = target_resolve_node(v, inv.target);
            if (ni > 0) {
                tm_hide_node(app, st, ni);
                return 1;
            }
            return 0;
        }
        case ACT_UNHIDE_ALL: {
            tm_unhide_all(app, st);
            return 1;
        }
        case ACT_FIND: {
            manager_execute_command(app, st, api, CMD_FIND_IN_PANE, 0);
            return 1;
        }
        case ACT_NAV_BACK: {
            nav_step(app, st, api, -1);
            return 1;
        }
        case ACT_NAV_FORWARD: {
            nav_step(app, st, api, +1);
            return 1;
        }
        case ACT_ZOOM_ROOT: {
            nav_zoom_treemap(app, st, api, tp, 0);
            return 1;
        }
        case ACT_OPEN_PROJECT: {
            manager_execute_command(app, st, api, CMD_OPEN_PROJECT, 0);
            return 1;
        }
        case ACT_QUICK_JUMP: {
            if (st->modal != MODAL_OPEN_PROJECT) palette_open(st, MODAL_QUICK_JUMP);
            return 1;
        }
        case ACT_COMMAND_PALETTE: {
            if (st->modal != MODAL_OPEN_PROJECT) palette_open(st, MODAL_COMMAND_PALETTE);
            return 1;
        }
        case ACT_TOGGLE_OPTIONS: {
            st->options_open = !st->options_open;
            if (st->options_open) g_tm_options_pane = -1;
            return 1;
        }
        case ACT_TOGGLE_FILE_RAIL: {
            manager_execute_command(app, st, api, CMD_TOGGLE_FILE_RAIL, 0);
            return 1;
        }
        case ACT_TOGGLE_DECISIONS: {
            manager_execute_command(app, st, api, CMD_TOGGLE_DECISIONS, 0);
            return 1;
        }
        case ACT_TAB_NEW: {
            tab_open_default_in_pane(app, st, api, tp);
            return 1;
        }
        case ACT_TAB_CLOSE: {
            tab_close(app, st, api, tp, st->pane_active_tab[tp]);
            return 1;
        }
        case ACT_TAB_REOPEN: {
            tab_reopen_closed(app, st, api);
            return 1;
        }
        case ACT_TAB_NEXT: {
            tab_cycle(app, st, api, tp, +1);
            return 1;
        }
        case ACT_TAB_PREV: {
            tab_cycle(app, st, api, tp, -1);
            return 1;
        }
        case ACT_TAB_SELECT_SLOT: {
            tab_select_slot(app, st, api, tp, inv.arg);
            return 1;
        }
        case ACT_PANE_SPLIT_H: {
            pane_split_clone(app, st, tp, PANE_SPLIT_H, 0.5f);
            return 1;
        }
        case ACT_PANE_SPLIT_V: {
            pane_split_clone(app, st, tp, PANE_SPLIT_V, 0.5f);
            return 1;
        }
        case ACT_PANE_CLOSE: {
            pane_close_leaf(app, st, tp);
            return 1;
        }
        case ACT_PANE_FLOAT_TOGGLE: {
            manager_execute_command(app, st, api, CMD_PANE_FLOAT_TOGGLE, 0);
            return 1;
        }
        case ACT_PANE_COMPARE_TREEMAPS: {
            manager_execute_command(app, st, api, CMD_PANE_COMPARE_TREEMAPS, 0);
            return 1;
        }
        case ACT_SIM_FAKE_EDIT: {
            manager_execute_command(app, st, api, CMD_SIM_FAKE_EDIT, 0);
            return 1;
        }
        case ACT_SIM_FAKE_COMMIT: {
            manager_execute_command(app, st, api, CMD_SIM_FAKE_COMMIT, 0);
            return 1;
        }
        case ACT_SIM_SHOWCASE: {
            manager_execute_command(app, st, api, CMD_SIM_SHOWCASE, 0);
            return 1;
        }
        default: break;
    }
    return 0;
}

static i32 target_ctx_menu_contains(const App *app, i32 mx, i32 my) {
    (void)app;
    if (!g_target_ctx_menu.active) return 0;
    return mx >= g_target_ctx_menu.x - 4 && mx < g_target_ctx_menu.x + 240 &&
           my >= g_target_ctx_menu.y - 4 && my < g_target_ctx_menu.y + 320;
}

/* Auto-generated right-click context menu powered by ViewerCap ranking + TargetRef. */
static void target_ctx_menu_draw(App *app, AppState *st, const ProjectAPI *api, i32 locked) {
    if (!g_target_ctx_menu.active || locked) {
        if (locked) g_target_ctx_menu.active = 0;
        return;
    }
    const ProjectView *v = api ? api->view : NULL;
    if (!v || g_target_ctx_menu.target.kind != TARGET_NODE) {
        g_target_ctx_menu.active = 0;
        return;
    }
    i32 ni = target_resolve_node(v, g_target_ctx_menu.target);
    if (ni <= 0 || ni >= v->tree_count) {
        g_target_ctx_menu.active = 0;
        return;
    }

    const ProjectTreeNode *pn = &v->tree[ni];
    const char *name = tm_node_name(v, ni);
    i32 is_dir = pn->is_dir != 0;
    i32 tp = g_target_ctx_menu.pane_index;
    u32 ctx = g_target_ctx_menu.ctx;
    i32 from_treemap = (ctx & CTX_VIEW_TREEMAP) != 0;
    i32 cur_zoom = (tp >= 0 && tp < PANE_MAX) ? st->pane_zoom[tp] : 0;
    i32 parent = pn->parent;
    i32 has_parent = (from_treemap && !is_dir && parent > 0 && parent != cur_zoom && parent < v->tree_count);

    RankedViewer ranked[6];
    i32 rcnt = viewer_rank_for_target(ctx, v, g_target_ctx_menu.target, ranked, 6);
    if (rcnt <= 0) {
        g_target_ctx_menu.active = 0;
        return;
    }

    i32 alt_count = Min(rcnt - 1, 3);
    i32 items = 3 + alt_count + (from_treemap ? 1 : 0) + (has_parent ? 1 : 0);
    i32 row_h = 26;
    i32 pad = 6;
    i32 pop_w = 224;
    i32 pop_h = items * row_h + Max(0, items - 1) * 2 + pad * 2;
    i32 sw = Max(1, app->input.screen_w);
    i32 sh = Max(1, app->input.screen_h);
    i32 pop_x = Clamp(6, g_target_ctx_menu.x + 2, Max(6, sw - pop_w - 6));
    i32 pop_y = Clamp(6, g_target_ctx_menu.y + 2, Max(6, sh - pop_h - 6));

    UIWidget *pop = ui_column(app, "tm_ctx_menu");
    pop->flags |= UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND | UI_SHADOW;
    pop->x = pop_x;
    pop->y = pop_y;
    pop->width = ui_px((f32)pop_w);
    pop->height = ui_px((f32)pop_h);
    pop->padding = (f32)pad;
    pop->gap = 2;
    pop->radius = 5.0f;
    const UITheme *th = ui_theme();
    pop->background = draw_color(th->popup_bg.r, th->popup_bg.g, th->popup_bg.b, 250);
    pop->border = th->popup_border;
    ui_begin(app, pop);

    i32 any_clicked = 0;
    ActionInvocation pending = {0};

    /* 1. Primary capability-ranked viewer (in-place). */
    const char *p0_key = is_dir ? "tm_ctx_zoom" : "tm_ctx_open";
    UIWidget *ob = is_dir && pane_is_treemap_view(ranked[0].view_kind)
                   ? ui_button(app, p0_key, "Zoom into %s", name)
                   : ui_button(app, p0_key, "Open in %s", ranked[0].cap->label);
    ui_apply_role(ob, UI_ROLE_QUIET);
    ob->width = ui_fill();
    ob->height = ui_px((f32)row_h);
    ob->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
    if (ui_clicked(app, ob)) {
        any_clicked = 1;
        pending = (ActionInvocation){
            .verb = ACT_OPEN_WITH_VIEW,
            .placement = PLACE_IN_PLACE,
            .target = g_target_ctx_menu.target,
            .source_pane = tp,
            .arg = ranked[0].view_kind,
        };
    }

    /* 2. Placement variants: New Tab & Split. */
    UIWidget *tb = ui_button(app, "tm_ctx_newtab", "Open in New Tab");
    ui_apply_role(tb, UI_ROLE_QUIET);
    tb->width = ui_fill();
    tb->height = ui_px((f32)row_h);
    tb->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
    if (ui_clicked(app, tb)) {
        any_clicked = 1;
        pending = (ActionInvocation){
            .verb = ACT_OPEN_WITH_VIEW,
            .placement = PLACE_NEW_TAB,
            .target = g_target_ctx_menu.target,
            .source_pane = tp,
            .arg = ranked[0].view_kind,
        };
    }

    UIWidget *sb = ui_button(app, "tm_ctx_split", "Open in Split");
    ui_apply_role(sb, UI_ROLE_QUIET);
    sb->width = ui_fill();
    sb->height = ui_px((f32)row_h);
    sb->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
    if (ui_clicked(app, sb)) {
        any_clicked = 1;
        pending = (ActionInvocation){
            .verb = ACT_OPEN_WITH_VIEW,
            .placement = PLACE_NEW_SPLIT,
            .target = g_target_ctx_menu.target,
            .source_pane = tp,
            .arg = ranked[0].view_kind,
        };
    }

    /* 3. Auto-generated alternate viewers ranked by ViewerCap. */
    for (i32 k = 1; k <= alt_count; ++k) {
        char akey[32];
        cstr_fmt(akey, sizeof akey, "tm_ctx_alt_%d", k);
        UIWidget *ab = ui_button(app, akey, "Open in %s", ranked[k].cap->label);
        ui_apply_role(ab, UI_ROLE_QUIET);
        ab->width = ui_fill();
        ab->height = ui_px((f32)row_h);
        ab->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
        if (ui_clicked(app, ab)) {
            any_clicked = 1;
            pending = (ActionInvocation){
                .verb = ACT_OPEN_WITH_VIEW,
                .placement = PLACE_IN_PLACE,
                .target = g_target_ctx_menu.target,
                .source_pane = tp,
                .arg = ranked[k].view_kind,
            };
        }
    }

    /* 4. Treemap-context target actions (Hide item / Hide parent folder). */
    if (from_treemap) {
        UIWidget *hb = ui_button(app, "tm_ctx_hide", "Hide %s  (H)", name);
        ui_apply_role(hb, UI_ROLE_QUIET);
        hb->width = ui_fill();
        hb->height = ui_px((f32)row_h);
        hb->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
        if (ni == cur_zoom) hb->flags |= UI_DISABLED;
        if (ui_clicked(app, hb) && ni != cur_zoom) {
            any_clicked = 1;
            pending = (ActionInvocation){
                .verb = ACT_HIDE,
                .placement = PLACE_IN_PLACE,
                .target = g_target_ctx_menu.target,
                .source_pane = tp,
            };
        }

        if (has_parent) {
            const char *pname = tm_node_name(v, parent);
            UIWidget *pb = ui_button(app, "tm_ctx_hide_dir", "Hide folder %s", pname);
            ui_apply_role(pb, UI_ROLE_QUIET);
            pb->width = ui_fill();
            pb->height = ui_px((f32)row_h);
            pb->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            if (ui_clicked(app, pb)) {
                any_clicked = 1;
                pending = (ActionInvocation){
                    .verb = ACT_HIDE,
                    .placement = PLACE_IN_PLACE,
                    .target = target_from_node(v, parent, 0),
                    .source_pane = tp,
                };
            }
        }
    }

    ui_end(app);

    if (any_clicked && pending.verb != ACT_NONE) {
        g_target_ctx_menu.active = 0;
        action_dispatch(app, st, api, ctx, pending);
        return;
    }

    i32 mx = (i32)app->input.mouse_x;
    i32 my = (i32)app->input.mouse_y;
    i32 inside = mx >= pop_x && mx < pop_x + pop_w && my >= pop_y && my < pop_y + pop_h;
    if (key_went_down(&app->input, KEY_ESCAPE)) {
        g_target_ctx_menu.active = 0;
        app->input.keys_went_down[KEY_ESCAPE >> 5] &= ~(1u << (KEY_ESCAPE & 31));
    } else if (!g_target_ctx_menu.just_opened &&
               (mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT) ||
                mouse_button_went_down(&app->input, MOUSE_BUTTON_RIGHT)) && !inside) {
        g_target_ctx_menu.active = 0;
    }
    g_target_ctx_menu.just_opened = 0;
}

#endif /* MANAGERC_ACTION_DISPATCH_H */
