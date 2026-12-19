#ifndef MANAGERC_DECISION_VIEW_H
#define MANAGERC_DECISION_VIEW_H

enum {
    DEC_FILTER_PENDING = 0,
    DEC_FILTER_ALL = 1,
    DEC_FILTER_CAPS = 2,
    DEC_FILTER_FALLBACKS = 3,
    DEC_FILTER_FOOTPRINT = 4,
    DEC_FILTER_SCHEMA = 5,
    DEC_FILTER_TESTS = 6,
    DEC_FILTER_NOTES = 7,
    DEC_FILTER_DEPS = 8,
    DEC_FILTER_REJECTED = 9,
    DEC_FILTER_EXPLAIN = 10,
    DEC_FILTER_LOCKED = 11,
    DEC_FILTER_COUNT = 12,
};

static const char *const DECISION_FILTER_LABELS[DEC_FILTER_COUNT] = {
    "Pending",
    "All",
    "Caps",
    "Fallbacks",
    "Footprint",
    "Schema",
    "Tests",
    "Notes",
    "Deps",
    "Redirected",
    "Explain",
    "Locked",
};

static const char *const DECISION_SCOPE_LABELS[PROJECT_DECISION_SCOPE_COUNT] = {
    "Working tree",
    "Last commit",
    "Last 5 commits",
    "Since checkpoint",
};

static const char *const DECISION_CAT_TAGS[PROJECT_DECISION_CATEGORY_COUNT] = {
    "CAP",
    "FALLBACK",
    "FOOTPRINT",
    "SCHEMA",
    "TEST",
    "NOTE",
    "DEP",
};

enum {
    DEC_SUMMARY_H = 30,
    DEC_BULK_BAR_H = 30,
    DEC_CARD_H = 82,
    DEC_ACT_NONE = 0,
    DEC_ACT_ACCEPT = 1,
    DEC_ACT_LOCK = 2,
    DEC_ACT_REDIRECT = 3,
    DEC_ACT_EXPLAIN = 4,
    DEC_ACT_PEEK = 5,
    DEC_ACT_RESET = 6,
    DEC_ACT_SAVE_NOTE = 7,
    DEC_ACT_CANCEL_NOTE = 8,
};

enum {
    DEC_EDIT_NONE = 0,
    DEC_EDIT_REDIRECT = 1,
    DEC_EDIT_EXPLAIN = 2,
};

typedef struct {
    int indices[PROJECT_DECISIONS_MAX];
    int count;
    int category_counts[PROJECT_DECISION_CATEGORY_COUNT];
} DecisionFilterResult;

typedef struct {
    const ProjectView *view;
    const ProjectDecision *items;
    int count;
    int total_found;
    int pending_count;
    int accepted_count;
    int locked_count;
    int rejected_count;
    int explain_count;
    int from_plugin;
} DecisionDataSource;

typedef struct {
    const DecisionDataSource *source;
    int filtered[PROJECT_DECISIONS_MAX];
    int count;
    int first_card;
    int selected_row;
    int selected_count;
    int hovered_row;
    int hovered_action;
    int editing;
    int edit_mode;
    u64 edit_fp;
    u64 sel_mask;
    const char *edit_note;
    int edit_cursor;
    int edit_sel_all;
    int active_pane;
} DecisionDrawContext;

static DecisionDataSource g_dec_source[PANE_MAX];
static ProjectDecision g_dec_plugin_items[PROJECT_DECISIONS_MAX];
static u64 g_dec_plugin_bytes;
static i32 g_dec_plugin_meta[3];
static u64 g_dec_plugin_meta_bytes;
static int g_dec_colors_ready;
static DrawColor g_dec_cat_accent[PROJECT_DECISION_CATEGORY_COUNT];
static DrawColor g_dec_cat_pill_bg[PROJECT_DECISION_CATEGORY_COUNT];
static DrawColor g_dec_cat_pill_fg[PROJECT_DECISION_CATEGORY_COUNT];
static int g_dec_live_scope_sent = -1;
static i32 g_dec_tx_last_state;
static i32 g_dec_tx_last_view;
static int g_dec_tx_synced_once;

static void decision_tx_bump(App *app, AppState *state, const ProjectAPI *api) {
    if (!app || !state || !api || !api->request) return;
    undo_push(app, &state->decision_tx, sizeof(state->decision_tx));
    state->decision_tx_seq++;
    state->decision_tx = state->decision_tx_seq;
    undo_commit(app);
    g_dec_tx_last_state = state->decision_tx;
    char snap_cmd[48];
    cstr_fmt(snap_cmd, sizeof snap_cmd, "decision-snap %d", state->decision_tx);
    api->request(snap_cmd);
}

static void decision_tx_sync(AppState *state, const ProjectAPI *api) {
    if (!state || !api || !api->view || !api->request) return;
    const ProjectView *v = api->view;
    if (!g_dec_tx_synced_once) {
        g_dec_tx_synced_once = 1;
        g_dec_tx_last_view = v->decision_tx;
        state->decision_tx = v->decision_tx;
        if (state->decision_tx_seq < v->decision_tx) state->decision_tx_seq = v->decision_tx;
        g_dec_tx_last_state = state->decision_tx;
        return;
    }
    /* If AppState.decision_tx changed externally (Ctrl+Z / Ctrl+Y), ask Host to restore it. */
    if (state->decision_tx != g_dec_tx_last_state) {
        g_dec_tx_last_state = state->decision_tx;
        if (state->decision_tx != v->decision_tx) {
            char goto_cmd[48];
            cstr_fmt(goto_cmd, sizeof goto_cmd, "decision-goto %d", state->decision_tx);
            api->request(goto_cmd);
        }
        return;
    }
    /* If Host reset decision_tx (e.g. CLI `project open`), resync state cleanly. */
    if (v->decision_tx != g_dec_tx_last_view) {
        g_dec_tx_last_view = v->decision_tx;
        if (v->decision_tx == 0 && state->decision_tx != 0) {
            state->decision_tx = 0;
            g_dec_tx_last_state = 0;
        }
    }
}

static void decision_resolve_source(App *app, const ProjectView *view, DecisionDataSource *out) {
    out->view = view;
    out->items = view ? view->decisions : NULL;
    out->count = view ? Clamp(0, view->decision_count, PROJECT_DECISIONS_MAX) : 0;
    out->total_found = view ? view->decision_total_found : 0;
    out->pending_count = view ? view->decision_pending_count : 0;
    out->accepted_count = view ? view->decision_accepted_count : 0;
    out->locked_count = view ? view->decision_locked_count : 0;
    out->rejected_count = view ? view->decision_rejected_count : 0;
    out->explain_count = view ? view->decision_explain_count : 0;
    out->from_plugin = 0;

    if (!app || !app->host || !app->host->plugin_query || !view) return;
    g_dec_plugin_bytes = 0;
    i32 ok = app->host->plugin_query("decision_scanner", "decisions",
                                     g_dec_plugin_items, sizeof(g_dec_plugin_items),
                                     &g_dec_plugin_bytes);
    if (!ok) return;
    int plugin_count = (int)(g_dec_plugin_bytes / sizeof(ProjectDecision));
    plugin_count = Clamp(0, plugin_count, PROJECT_DECISIONS_MAX);
    if (plugin_count == 0 && view->decision_count > 0 &&
        view->decision_raw_diff_len == 0 &&
        view->decision_raw_log_len == 0 &&
        view->decision_raw_notes_len == 0) {
        return;
    }
    out->items = g_dec_plugin_items;
    out->count = plugin_count;
    out->total_found = plugin_count;
    g_dec_plugin_meta_bytes = 0;
    if (app->host->plugin_query("decision_scanner", "meta",
                                g_dec_plugin_meta, sizeof(g_dec_plugin_meta),
                                &g_dec_plugin_meta_bytes) &&
        g_dec_plugin_meta_bytes >= 2u * sizeof(i32)) {
        out->total_found = Max(plugin_count, (int)g_dec_plugin_meta[1]);
    }
    int pending = 0, accepted = 0, locked = 0, rejected = 0, explain = 0;
    for (int index = 0; index < plugin_count; ++index) {
        switch (g_dec_plugin_items[index].status) {
            case PROJECT_DECISION_ACCEPTED: accepted++; break;
            case PROJECT_DECISION_LOCKED:   locked++; break;
            case PROJECT_DECISION_REJECTED: rejected++; break;
            case PROJECT_DECISION_EXPLAIN:  explain++; break;
            default:                        pending++; break;
        }
    }
    out->pending_count = pending;
    out->accepted_count = accepted;
    out->locked_count = locked;
    out->rejected_count = rejected;
    out->explain_count = explain;
    out->from_plugin = 1;
}

static i32 g_dec_colors_theme = -1;

static void decision_init_colors(void) {
    i32 tid = (i32)ui_theme_active_id();
    if (g_dec_colors_ready && g_dec_colors_theme == tid) return;
    g_dec_colors_ready = 1;
    g_dec_colors_theme = tid;
    b32 is_light = ui_theme()->is_light;
    static const f32 hues[PROJECT_DECISION_CATEGORY_COUNT] = {
        62.0f,   /* CAP: amber */
        24.0f,   /* FALLBACK: coral-rust */
        204.0f,  /* FOOTPRINT: slate-teal */
        266.0f,  /* SCHEMA: cobalt-violet */
        12.0f,   /* TEST: crimson-rose */
        152.0f,  /* NOTE: sage-green */
        322.0f,  /* DEP: plum-magenta */
    };
    for (int index = 0; index < PROJECT_DECISION_CATEGORY_COUNT; ++index) {
        f32 rad = tm_deg_to_rad(hues[index]);
        if (is_light) {
            g_dec_cat_accent[index]  = oklch_to_srgb(0.52f, 0.135f, rad, 255);
            g_dec_cat_pill_bg[index] = oklch_to_srgb(0.90f, 0.042f, rad, 255);
            g_dec_cat_pill_fg[index] = oklch_to_srgb(0.34f, 0.105f, rad, 255);
        } else {
            g_dec_cat_accent[index]  = oklch_to_srgb(0.64f, 0.135f, rad, 255);
            g_dec_cat_pill_bg[index] = oklch_to_srgb(0.28f, 0.055f, rad, 255);
            g_dec_cat_pill_fg[index] = oklch_to_srgb(0.84f, 0.085f, rad, 255);
        }
    }
}

static void decision_sb_hex64(StrBuf *buffer, u64 value) {
    static const char hex[16] = "0123456789abcdef";
    for (int shift = 60; shift >= 0; shift -= 4) {
        sb_char(buffer, hex[(value >> shift) & 0xfu]);
    }
}

static void decision_send_triage(const ProjectAPI *api, u64 fingerprint,
                                 const char *action_name, const char *note) {
    if (!api || !api->request || !fingerprint || !action_name) return;
    char command[320];
    StrBuf buffer = sb_from_buf(command, sizeof(command));
    sb_cstr(&buffer, "decision-triage ");
    decision_sb_hex64(&buffer, fingerprint);
    sb_char(&buffer, ' ');
    sb_cstr(&buffer, action_name);
    if (note && *note) {
        sb_char(&buffer, ' ');
        sb_cstr(&buffer, note);
    }
    api->request(command);
}

static void decision_send_batch(const ProjectAPI *api, const DecisionDataSource *source,
                                u64 mask, const char *action_name, const char *note) {
    if (!api || !api->request || !source || !source->items || !mask || !action_name) return;
    char command[2048];
    StrBuf buffer = sb_from_buf(command, sizeof(command));
    sb_cstr(&buffer, "decision-triage-batch ");
    sb_cstr(&buffer, action_name);
    sb_char(&buffer, ' ');
    int added = 0;
    int total = Clamp(0, source->count, PROJECT_DECISIONS_MAX);
    for (int index = 0; index < total; ++index) {
        if (!(mask & (1ULL << (u32)index))) continue;
        u64 fp = source->items[index].fingerprint;
        if (!fp) continue;
        if (added > 0) sb_char(&buffer, ',');
        decision_sb_hex64(&buffer, fp);
        added++;
    }
    if (added <= 0) return;
    if (note && *note) {
        sb_char(&buffer, '\t');
        sb_cstr(&buffer, note);
    }
    api->request(command);
}

static void decision_send_scope(const ProjectAPI *api, int scope, int preview_only) {
    if (!api || !api->request) return;
    char command[48];
    StrBuf buffer = sb_from_buf(command, sizeof(command));
    sb_cstr(&buffer, preview_only ? "decision-preview " : "decision-scope ");
    sb_u64(&buffer, (u64)(u32)Clamp(0, scope, PROJECT_DECISION_SCOPE_COUNT - 1));
    api->request(command);
}

static int decision_append_export_section(StrBuf *out, const DecisionDataSource *source,
                                          u8 status, const char *heading,
                                          const char *note_label, const char *fallback_note) {
    int num = 0;
    for (int index = 0; index < source->count && index < PROJECT_DECISIONS_MAX; ++index) {
        const ProjectDecision *item = &source->items[index];
        if (item->status != status) continue;
        if (num == 0) sb_fmt(out, "\n## %s\n", heading);
        num++;
        const char *tag = item->category < PROJECT_DECISION_CATEGORY_COUNT
                        ? DECISION_CAT_TAGS[item->category] : "OTHER";
        sb_fmt(out, "%d. [%s] `%s:%u` -- %s\n", num, tag, item->path, item->line, item->title);
        if (item->detail[0]) sb_fmt(out, "   Detail: `%s`\n", item->detail);
        sb_fmt(out, "   %s: %s\n", note_label, item->note[0] ? item->note : fallback_note);
    }
    return num;
}

static void decision_copy_redirects(App *app, AppState *state, const DecisionDataSource *source) {
    if (!source || !source->items || !app || !app->host || !app->host->set_clipboard) return;
    static char prompt_buf[16384];
    StrBuf out = sb_from_buf(prompt_buf, sizeof(prompt_buf));
    sb_cstr(&out, "Please address these ManagerC redirects and questions:\n");
    int count = 0;
    if (source->rejected_count > 0) {
        count += decision_append_export_section(&out, source, PROJECT_DECISION_REJECTED,
                                                "Redirects", "Directive",
                                                "Reconsider or revise this decision");
    }
    if (source->explain_count > 0) {
        count += decision_append_export_section(&out, source, PROJECT_DECISION_EXPLAIN,
                                                "Explain", "Question",
                                                "Explain why this was chosen and what alternatives were considered");
    }
    if (count > 0) {
        app->host->set_clipboard(prompt_buf);
        state->decision_copied_flash = 90;
    }
}

static int decision_matches_filter(const ProjectDecision *item, int filter_mode) {
    switch (filter_mode) {
        case DEC_FILTER_PENDING:   return item->status == PROJECT_DECISION_PENDING;
        case DEC_FILTER_ALL:       return 1;
        case DEC_FILTER_CAPS:      return item->category == PROJECT_DECISION_CAP;
        case DEC_FILTER_FALLBACKS: return item->category == PROJECT_DECISION_FALLBACK;
        case DEC_FILTER_FOOTPRINT: return item->category == PROJECT_DECISION_FOOTPRINT;
        case DEC_FILTER_SCHEMA:    return item->category == PROJECT_DECISION_SCHEMA;
        case DEC_FILTER_TESTS:     return item->category == PROJECT_DECISION_TEST;
        case DEC_FILTER_NOTES:     return item->category == PROJECT_DECISION_NOTE;
        case DEC_FILTER_DEPS:      return item->category == PROJECT_DECISION_DEP;
        case DEC_FILTER_REJECTED:  return item->status == PROJECT_DECISION_REJECTED;
        case DEC_FILTER_EXPLAIN:   return item->status == PROJECT_DECISION_EXPLAIN;
        case DEC_FILTER_LOCKED:    return item->status == PROJECT_DECISION_LOCKED;
        default:                   return 1;
    }
}

static void decision_build_filtered(const DecisionDataSource *source, int filter_mode,
                                    DecisionFilterResult *out) {
    out->count = 0;
    for (int cat = 0; cat < PROJECT_DECISION_CATEGORY_COUNT; ++cat) out->category_counts[cat] = 0;
    if (!source || !source->items) return;
    int total = Clamp(0, source->count, PROJECT_DECISIONS_MAX);
    for (int index = 0; index < total; ++index) {
        const ProjectDecision *item = &source->items[index];
        if (item->category < PROJECT_DECISION_CATEGORY_COUNT) {
            out->category_counts[item->category]++;
        }
        if (decision_matches_filter(item, filter_mode)) {
            out->indices[out->count++] = index;
        }
    }
}

typedef struct {
    int action_id;
    int x, y, w, h;
    const char *label;
    const char *tooltip;
} DecisionCardButton;

static int decision_card_buttons(int card_x, int card_y, int card_w,
                                 const ProjectDecision *item, int editing,
                                 DecisionCardButton out[7]) {
    int count = 0;
    int row_y = card_y + 52;
    int btn_h = 22;
    if (editing) {
        int cancel_w = 58;
        int save_w = 54;
        int right = card_x + card_w - 10;
        out[count++] = (DecisionCardButton){
            DEC_ACT_SAVE_NOTE, right - cancel_w - 6 - save_w, row_y, save_w, btn_h,
            "Save", "Save note and submit (Enter)"
        };
        out[count++] = (DecisionCardButton){
            DEC_ACT_CANCEL_NOTE, right - cancel_w, row_y, cancel_w, btn_h,
            "Cancel", "Cancel editing (Esc)"
        };
        return count;
    }

    int cursor_x = card_x + 12;
    int max_x = card_x + card_w - 10;
    if (item->status != PROJECT_DECISION_ACCEPTED && cursor_x + 56 <= max_x) {
        out[count++] = (DecisionCardButton){
            DEC_ACT_ACCEPT, cursor_x, row_y, 56, btn_h,
            "Accept", "Approve this decision and clear from Pending (A)"
        };
        cursor_x += 61;
    }
    if (cursor_x + 68 <= max_x) {
        out[count++] = (DecisionCardButton){
            DEC_ACT_REDIRECT, cursor_x, row_y, 68, btn_h,
            item->status == PROJECT_DECISION_REJECTED ? "Edit Note" : "Redirect",
            "Flag for change with a steering note for agents (R)"
        };
        cursor_x += 73;
    }
    if (cursor_x + 62 <= max_x) {
        out[count++] = (DecisionCardButton){
            DEC_ACT_EXPLAIN, cursor_x, row_y, 62, btn_h,
            item->status == PROJECT_DECISION_EXPLAIN ? "Edit Q" : "Explain",
            "Ask the agent to explain rationale and alternatives (E)"
        };
        cursor_x += 67;
    }
    if (item->path[0] && item->path[0] != '.' && cursor_x + 48 <= max_x) {
        out[count++] = (DecisionCardButton){
            DEC_ACT_PEEK, cursor_x, row_y, 48, btn_h,
            "Peek", "Click: open Source (Back returns)  \xc2\xb7  Middle-click: new tab  \xc2\xb7  Shift: Git Diff  \xc2\xb7  Ctrl: split"
        };
        cursor_x += 53;
    }
    if (item->status != PROJECT_DECISION_PENDING && cursor_x + 50 <= max_x) {
        out[count++] = (DecisionCardButton){
            DEC_ACT_RESET, cursor_x, row_y, 50, btn_h,
            "Reset", "Return this card to Pending status (U)"
        };
    }
    return count;
}

static void decision_peek_verb(App *app, AppState *state, const ProjectAPI *api,
                               int pane_index, const ProjectDecision *item,
                               ViewNavVerb verb, int open_diff) {
    if (!item || !item->path[0] || str8_match(str8_cstring(item->path), str8_lit("git-log"))) return;
    const ProjectView *v = api ? api->view : NULL;
    TargetRef tref = target_from_relpath(v, item->path, (i32)item->line);
    u32 ctx = action_build_context(state, v, pane_index, tref);
    ActionPlacement place = verb == VIEW_NAV_NEW_TAB   ? PLACE_NEW_TAB
                          : verb == VIEW_NAV_NEW_SPLIT ? PLACE_NEW_SPLIT
                                                       : PLACE_IN_PLACE;
    ActionInvocation inv = {
        .verb = ACT_OPEN_WITH_VIEW,
        .placement = place,
        .target = tref,
        .source_pane = pane_index,
        .arg = open_diff ? VIEW_GIT_DIFF : VIEW_SOURCE,
    };
    action_dispatch(app, state, api, ctx, inv);
}

static void decision_begin_edit_note(AppState *state, const ProjectDecision *item, int edit_mode) {
    state->decision_editing = 1;
    state->decision_edit_mode = edit_mode;
    state->decision_edit_fp = item ? item->fingerprint : 0;
    StrBuf nb = sb_from_buf((char *)state->decision_note, sizeof(state->decision_note));
    sb_cstr(&nb, item ? item->note : "");
    state->decision_note_cursor = (i32)nb.len;
    state->decision_note_sel_all = nb.len > 0 ? 1 : 0;
}

static int decision_pill_width(unsigned char cat) {
    static const int widths[PROJECT_DECISION_CATEGORY_COUNT] = {
        42,  /* CAP */
        78,  /* FALLBACK */
        88,  /* FOOTPRINT */
        70,  /* SCHEMA */
        48,  /* TEST */
        50,  /* NOTE */
        44,  /* DEP */
    };
    return cat < PROJECT_DECISION_CATEGORY_COUNT ? widths[cat] : 54;
}

static void decision_summary_draw(App *app, DrawRect bounds, void *data) {
    decision_init_colors();
    const DecisionDataSource *source = (const DecisionDataSource *)data;
    const ProjectView *view = source ? source->view : NULL;
    if (!source || !view || bounds.w <= 0 || bounds.h <= 0) return;

    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, PANEL_BG);
    app_rect(app, (f32)bounds.x, (f32)(bounds.y + bounds.h - 1), (f32)bounds.w, 1.0f, SEAM_BG);

    /* Tufte stacked category proportion bar along the bottom 3px edge. */
    int total = Clamp(0, source->count, PROJECT_DECISIONS_MAX);
    if (total > 0 && source->items) {
        int cat_counts[PROJECT_DECISION_CATEGORY_COUNT] = {0};
        for (int index = 0; index < total; ++index) {
            unsigned char cat = source->items[index].category;
            if (cat < PROJECT_DECISION_CATEGORY_COUNT) cat_counts[cat]++;
        }
        f32 cursor_x = (f32)bounds.x;
        for (int cat = 0; cat < PROJECT_DECISION_CATEGORY_COUNT; ++cat) {
            if (cat_counts[cat] <= 0) continue;
            f32 seg_w = ((f32)cat_counts[cat] / (f32)total) * (f32)bounds.w;
            if (seg_w < 2.0f) seg_w = 2.0f;
            app_rect(app, cursor_x, (f32)(bounds.y + bounds.h - 4), seg_w, 3.0f, g_dec_cat_accent[cat]);
            cursor_x += seg_w;
        }
    }

    char left_text[160];
    StrBuf lb = sb_from_buf(left_text, sizeof(left_text));
    if (view->decision_scanning) {
        sb_cstr(&lb, "Scanning diff\xe2\x80\xa6");
    } else {
        sb_fmt(&lb, "%d pending", source->pending_count);
        if (source->rejected_count > 0) sb_fmt(&lb, "  \xc2\xb7  %d redir", source->rejected_count);
        if (source->explain_count > 0)  sb_fmt(&lb, "  \xc2\xb7  %d explain", source->explain_count);
        if (source->locked_count > 0)   sb_fmt(&lb, "  \xc2\xb7  %d locked", source->locked_count);
        if (source->accepted_count > 0) sb_fmt(&lb, "  \xc2\xb7  %d accepted", source->accepted_count);
    }

    char right_text[96];
    right_text[0] = '\0';
    if (view->decision_head[0]) {
        if (view->decision_checkpoint[0]) {
            cstr_fmt(right_text, sizeof(right_text), "HEAD %.8s  \xc2\xb7  cp %.8s",
                     view->decision_head, view->decision_checkpoint);
        } else {
            cstr_fmt(right_text, sizeof(right_text), "HEAD %.8s", view->decision_head);
        }
    }

    f32 text_y = (f32)(bounds.y + 6);
    f32 right_w = right_text[0] ? ui_measure_text(app, FONT_MONO, right_text, -1) : 0.0f;
    int left_max_w = Max(40, bounds.w - (int)right_w - 28);
    DrawRect left_clip = draw_rect(bounds.x + 10, bounds.y, left_max_w, bounds.h - 4);
    app_text(app, (f32)(bounds.x + 10), text_y, left_clip,
             source->pending_count > 0 ? LIGHT_FG : MUTED_FG, 0, "%s", left_text);
    if (right_text[0] && bounds.w > (int)right_w + 130) {
        int rx = bounds.x + bounds.w - (int)right_w - 14;
        DrawRect right_clip = draw_rect(rx - 2, bounds.y, (int)right_w + 10, bounds.h - 4);
        app_text(app, (f32)rx, text_y, right_clip, DIM_FG, UI_MONO, "%s", right_text);
    }
}

static void decision_draw_card_rects(App *app, DrawRect bounds, const DecisionDrawContext *ctx,
                                     int first, int last, int left_x) {
    const DecisionDataSource *source = ctx->source;
    for (int row = first; row < last; ++row) {
        int item_index = ctx->filtered[row];
        const ProjectDecision *item = &source->items[item_index];
        int cy = bounds.y + (row - first) * DEC_CARD_H;
        if (cy >= bounds.y + bounds.h) break;
        int is_in_sel = (ctx->sel_mask & (1ULL << (u32)item_index)) != 0;
        int is_hovered = (row == ctx->hovered_row);
        int is_editing = (ctx->editing && item->fingerprint == ctx->edit_fp);
        unsigned char cat = item->category < PROJECT_DECISION_CATEGORY_COUNT
                          ? item->category : PROJECT_DECISION_NOTE;

        const UITheme *t = ui_theme();
        DrawColor bg = is_in_sel ? t->row_selected
                    : is_hovered ? t->row_hover
                    : item->status == PROJECT_DECISION_REJECTED ? oklab_lerp(t->sunken_bg, t->danger_bg, 0.55f)
                    : item->status == PROJECT_DECISION_EXPLAIN  ? oklab_lerp(t->sunken_bg, t->accent_subtle, 0.55f)
                    : item->status == PROJECT_DECISION_LOCKED   ? oklab_lerp(t->sunken_bg, t->row_playing, 0.65f)
                    : t->sunken_bg;
        app_rect(app, (f32)bounds.x, (f32)cy, (f32)bounds.w, (f32)DEC_CARD_H, bg);

        DrawColor stripe = item->status == PROJECT_DECISION_ACCEPTED
                        ? t->border : g_dec_cat_accent[cat];
        app_rect(app, (f32)bounds.x, (f32)cy, 3.0f, (f32)(DEC_CARD_H - 1), stripe);

        if (row == ctx->selected_row && ctx->selected_row >= 0 && ctx->active_pane) {
            DrawColor focus_line = t->focus_border;
            app_rect(app, (f32)(bounds.x + 3), (f32)cy, (f32)Max(0, bounds.w - 3), 1.0f, focus_line);
            app_rect(app, (f32)(bounds.x + 3), (f32)(cy + DEC_CARD_H - 2), (f32)Max(0, bounds.w - 3), 1.0f, focus_line);
        }

        app_rect(app, (f32)left_x, (f32)(cy + 8), (f32)decision_pill_width(cat), 18.0f, g_dec_cat_pill_bg[cat]);
        app_rect(app, (f32)bounds.x, (f32)(cy + DEC_CARD_H - 1), (f32)bounds.w, 1.0f, t->seam);

        int show_buttons = is_hovered || (is_in_sel && ctx->selected_count == 1);
        if (!is_editing && !show_buttons) continue;

        if (is_editing) {
            int input_w = Max(60, bounds.w - (left_x - bounds.x) - 132);
            app_rect(app, (f32)left_x, (f32)(cy + 52), (f32)input_w, 22.0f, t->canvas_bg);
            app_rect(app, (f32)left_x, (f32)(cy + 52), (f32)input_w, 1.0f, t->focus_border);
            app_rect(app, (f32)left_x, (f32)(cy + 73), (f32)input_w, 1.0f, t->focus_border);
            const char *note_str = ctx->edit_note ? ctx->edit_note : "";
            int cur = Clamp(0, ctx->edit_cursor, (int)cstring8_length(note_str));
            f32 caret_x = (f32)(left_x + 6) + ui_measure_text(app, 0, note_str, cur);
            if (caret_x < (f32)(left_x + input_w - 4)) {
                app_rect(app, caret_x, (f32)(cy + 55), 1.5f, 16.0f, t->focus_border);
            }
        }
        DecisionCardButton buttons[7];
        int btn_count = decision_card_buttons(bounds.x, cy, bounds.w, item, is_editing, buttons);
        for (int b = 0; b < btn_count; ++b) {
            int hot = is_hovered && ctx->hovered_action == buttons[b].action_id;
            DrawColor bbg, bbd;
            if (is_editing && buttons[b].action_id == DEC_ACT_SAVE_NOTE) {
                bbg = hot ? t->primary_hot_bg : t->primary_bg;
                bbd = hot ? t->focus_border : t->primary_border;
            } else if (!is_editing && hot && buttons[b].action_id == DEC_ACT_ACCEPT) {
                bbg = t->primary_bg;
                bbd = t->focus_border;
            } else {
                bbg = hot ? t->control_hot_bg : t->control_bg;
                bbd = hot ? t->border_hot : t->border;
            }
            app_rect(app, (f32)buttons[b].x, (f32)buttons[b].y, (f32)buttons[b].w, (f32)buttons[b].h, bbd);
            app_rect(app, (f32)(buttons[b].x + 1), (f32)(buttons[b].y + 1),
                     (f32)Max(0, buttons[b].w - 2), (f32)Max(0, buttons[b].h - 2), bbg);
            if (!is_editing) {
                app_rect(app, (f32)(buttons[b].x + 1), (f32)(buttons[b].y + 1),
                         (f32)Max(0, buttons[b].w - 2), 1.0f, oklab_adjust(bbg, +0.06f, 1.0f));
            }
        }
    }
}

static void decision_draw_card_text(App *app, DrawRect bounds, const DecisionDrawContext *ctx,
                                    int first, int last, int left_x) {
    const DecisionDataSource *source = ctx->source;
    for (int row = first; row < last; ++row) {
        int item_index = ctx->filtered[row];
        const ProjectDecision *item = &source->items[item_index];
        int cy = bounds.y + (row - first) * DEC_CARD_H;
        if (cy >= bounds.y + bounds.h) break;
        int is_in_sel = (ctx->sel_mask & (1ULL << (u32)item_index)) != 0;
        int is_hovered = (row == ctx->hovered_row);
        int is_editing = (ctx->editing && item->fingerprint == ctx->edit_fp);
        int show_buttons = is_hovered || (is_in_sel && ctx->selected_count == 1);
        unsigned char cat = item->category < PROJECT_DECISION_CATEGORY_COUNT
                          ? item->category : PROJECT_DECISION_NOTE;
        int dimmed = (item->status == PROJECT_DECISION_ACCEPTED);

        int pill_w = decision_pill_width(cat);
        app_text(app, (f32)(left_x + 6), (f32)(cy + 10), draw_rect(left_x, cy + 8, pill_w, 18),
                 dimmed ? MUTED_FG : g_dec_cat_pill_fg[cat], UI_BOLD, "%s", DECISION_CAT_TAGS[cat]);

        const char *badge = item->status == PROJECT_DECISION_LOCKED   ? "[LOCK] "
                          : item->status == PROJECT_DECISION_REJECTED ? "[REDIR] "
                          : item->status == PROJECT_DECISION_EXPLAIN  ? "[EXPLAIN] "
                          : item->status == PROJECT_DECISION_ACCEPTED ? "[OK] " : "";
        String8 full_path = str8_cstring(item->path);
        const char *display_path = item->path;
        if (bounds.w < 580 && full_path.size > 0) {
            int base_off = basename_at(full_path);
            if (base_off > 0 && base_off < (int)full_path.size) display_path = item->path + base_off;
        }
        char loc_buf[160];
        if (item->line > 0) cstr_fmt(loc_buf, sizeof(loc_buf), "%s%s:%u", badge, display_path, item->line);
        else                cstr_fmt(loc_buf, sizeof(loc_buf), "%s%s", badge, display_path);

        f32 loc_w = ui_measure_text(app, FONT_MONO, loc_buf, -1);
        int show_loc = bounds.w >= 320;
        int loc_draw_w = show_loc ? Min((int)loc_w + 2, bounds.w * 36 / 100) : 0;

        int title_x = left_x + pill_w + 8;
        int title_w = Max(40, bounds.w - (title_x - bounds.x) - loc_draw_w - 20);
        char fitted_title[128];
        ui_fit_ellipsis(app, 1, item->title, (f32)title_w, -1.0f, 0.0f, 0, fitted_title, (int)sizeof(fitted_title));
        app_text(app, (f32)title_x, (f32)(cy + 10), draw_rect(title_x, cy + 6, title_w + 2, 22),
                 dimmed ? MUTED_FG : LIGHT_FG, UI_BOLD, "%s", fitted_title);

        if (show_loc && loc_draw_w > 24) {
            char fitted_loc[160];
            ui_fit_ellipsis(app, FONT_MONO, loc_buf, (f32)loc_draw_w, -1.0f, 0.0f, 0, fitted_loc, (int)sizeof(fitted_loc));
            f32 actual_loc_w = ui_measure_text(app, FONT_MONO, fitted_loc, -1);
            int loc_x = bounds.x + bounds.w - (int)actual_loc_w - 10;
            const UITheme *t = ui_theme();
            DrawColor loc_col = item->status == PROJECT_DECISION_REJECTED ? t->err
                             : item->status == PROJECT_DECISION_EXPLAIN  ? t->focus_border
                             : item->status == PROJECT_DECISION_LOCKED   ? t->ok
                             : t->text_dim;
            app_text(app, (f32)loc_x, (f32)(cy + 10), draw_rect(loc_x - 2, cy + 6, (int)actual_loc_w + 6, 22),
                     loc_col, UI_MONO, "%s", fitted_loc);
        }

        int detail_w = Max(40, bounds.w - (left_x - bounds.x) - 12);
        DrawRect detail_clip = draw_rect(left_x, cy + 30, detail_w, 20);
        if (item->note[0] && !is_editing) {
            char note_line[160], fitted_note[160];
            cstr_fmt(note_line, sizeof(note_line), "%s%s",
                     item->status == PROJECT_DECISION_EXPLAIN ? "Question: " : "Directive: ", item->note);
            ui_fit_ellipsis(app, 0, note_line, (f32)detail_w, -1.0f, 0.0f, 0, fitted_note, (int)sizeof(fitted_note));
            const UITheme *t = ui_theme();
            DrawColor note_col = item->status == PROJECT_DECISION_REJECTED ? t->warn
                              : item->status == PROJECT_DECISION_EXPLAIN  ? t->focus_border
                              : t->ok;
            app_text(app, (f32)left_x, (f32)(cy + 32), detail_clip, note_col, 0, "%s", fitted_note);
        } else if (item->detail[0]) {
            char fitted_detail[160];
            ui_fit_ellipsis(app, FONT_MONO, item->detail, (f32)detail_w, -1.0f, 0.0f, 0, fitted_detail, (int)sizeof(fitted_detail));
            app_text(app, (f32)left_x, (f32)(cy + 32), detail_clip,
                     dimmed ? DIM_FG : MUTED_FG, UI_MONO, "%s", fitted_detail);
        }

        if (is_editing || show_buttons) {
            if (is_editing) {
                int input_w = Max(60, bounds.w - (left_x - bounds.x) - 132);
                DrawRect in_clip = draw_rect(left_x + 6, cy + 52, Max(20, input_w - 12), 22);
                const char *note_str = ctx->edit_note ? ctx->edit_note : "";
                const char *placeholder = (ctx->edit_mode == DEC_EDIT_EXPLAIN)
                    ? "Type question for agent (Enter to save)\xe2\x80\xa6"
                    : "Type steering directive for agent (Enter to save)\xe2\x80\xa6";
                app_text(app, (f32)(left_x + 6), (f32)(cy + 56), in_clip,
                         *note_str ? LIGHT_FG : DIM_FG, 0, "%s", *note_str ? note_str : placeholder);
            }
            DecisionCardButton buttons[7];
            int btn_count = decision_card_buttons(bounds.x, cy, bounds.w, item, is_editing, buttons);
            for (int b = 0; b < btn_count; ++b) {
                DrawRect bclip = draw_rect(buttons[b].x, buttons[b].y, buttons[b].w, buttons[b].h);
                int hot = is_hovered && ctx->hovered_action == buttons[b].action_id;
                u32 bflags = (!is_editing && buttons[b].action_id == DEC_ACT_ACCEPT) ? UI_BOLD : 0;
                const UITheme *t = ui_theme();
                b32 primary_btn = (is_editing && buttons[b].action_id == DEC_ACT_SAVE_NOTE) ||
                                  (!is_editing && hot && buttons[b].action_id == DEC_ACT_ACCEPT);
                DrawColor col = primary_btn ? t->text_on_accent : t->text;
                app_text(app, (f32)(buttons[b].x + 7), (f32)(buttons[b].y + 4), bclip, col, bflags, "%s", buttons[b].label);
            }
        } else if (item->note[0] && item->detail[0]) {
            app_text(app, (f32)left_x, (f32)(cy + 55), draw_rect(left_x, cy + 54, detail_w, 18),
                     DIM_FG, UI_MONO, "%s", item->detail);
        }
    }
}

static void decision_custom_draw(App *app, DrawRect bounds, void *data) {
    prof_begin("decision_custom_draw");
    decision_init_colors();
    const DecisionDrawContext *ctx = (const DecisionDrawContext *)data;
    const DecisionDataSource *source = ctx ? ctx->source : NULL;
    const ProjectView *view = source ? source->view : NULL;
    if (!ctx || !source || !view || bounds.w <= 0 || bounds.h <= 0) {
        prof_end();
        return;
    }

    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, SUNKEN_BG);

    if (ctx->count <= 0 || !source->items) {
        const char *msg = "No decisions match this filter";
        if (view->decision_scanning) msg = "Scanning Git diffs for decisions\xe2\x80\xa6";
        else if (!view->decision_head[0] && source->count == 0) msg = "Open a Git repository or add .managerc_decisions";
        else if (source->count > 0 && source->pending_count == 0) msg = "Inbox clear \xe2\x80\x94 all decisions triaged (switch filter to All)";
        else if (source->count == 0) msg = "No judgment calls detected in this scope (try Last 5 commits)";
        app_text(app, (f32)(bounds.x + 14), (f32)(bounds.y + 16), bounds, MUTED_FG, 0, "%s", msg);
        prof_end();
        return;
    }

    int visible = Min(32, (bounds.h + DEC_CARD_H - 1) / DEC_CARD_H + 1);
    int first = Clamp(0, ctx->first_card, Max(0, ctx->count - 1));
    int last = Min(ctx->count, first + visible);
    int left_x = bounds.x + 12;
    decision_draw_card_rects(app, bounds, ctx, first, last, left_x);
    decision_draw_card_text(app, bounds, ctx, first, last, left_x);
    prof_end();
}

static int decision_count_mask(u64 mask) {
    int count = 0;
    while (mask) {
        count += (int)(mask & 1ULL);
        mask >>= 1;
    }
    return count;
}

static u64 decision_visible_pending_mask(const DecisionDataSource *source, const DecisionFilterResult *filtered) {
    u64 mask = 0;
    if (!source || !source->items || !filtered) return 0;
    for (int row = 0; row < filtered->count; ++row) {
        int item_index = filtered->indices[row];
        if (item_index >= 0 && item_index < source->count &&
            source->items[item_index].status == PROJECT_DECISION_PENDING) {
            mask |= (1ULL << (u32)item_index);
        }
    }
    return mask;
}

static void decision_clear_selection(AppState *state, int clear_editing) {
    state->decision_sel_mask = 0;
    state->decision_selected = -1;
    state->decision_anchor = -1;
    if (clear_editing) state->decision_editing = 0;
}

static void decision_select_range(AppState *state, const DecisionFilterResult *filtered,
                                  int target_row, int add_to_existing) {
    if (state->decision_anchor < 0) {
        state->decision_anchor = state->decision_selected >= 0 ? state->decision_selected : target_row;
    }
    int lo = Min(state->decision_anchor, target_row);
    int hi = Max(state->decision_anchor, target_row);
    u64 range_mask = add_to_existing ? state->decision_sel_mask : 0ULL;
    for (int row = lo; row <= hi; ++row) {
        range_mask |= (1ULL << (u32)filtered->indices[row]);
    }
    state->decision_sel_mask = range_mask;
}

static void decision_save_note(App *app, AppState *state, const ProjectAPI *api, const DecisionDataSource *source) {
    const char *verb = (state->decision_edit_mode == DEC_EDIT_EXPLAIN) ? "explain" : "reject";
    if (decision_count_mask(state->decision_sel_mask) >= 2) {
        decision_send_batch(api, source, state->decision_sel_mask, verb, (const char *)state->decision_note);
        decision_tx_bump(app, state, api);
        state->decision_sel_mask = 0;
    } else {
        decision_send_triage(api, state->decision_edit_fp, verb, (const char *)state->decision_note);
        decision_tx_bump(app, state, api);
    }
    state->decision_editing = 0;
}

static void decision_triage_selected(App *app, AppState *state, const ProjectAPI *api,
                                     const DecisionDataSource *source,
                                     const ProjectDecision *sel_item,
                                     const char *verb, const char *single_note) {
    if (decision_count_mask(state->decision_sel_mask) >= 2) {
        decision_send_batch(api, source, state->decision_sel_mask, verb, "");
        decision_tx_bump(app, state, api);
    } else {
        decision_send_triage(api, sel_item->fingerprint, verb, single_note);
        decision_tx_bump(app, state, api);
    }
    state->decision_sel_mask = 0;
}

static void decision_draw_bulk_or_summary(App *app, AppState *state, const ProjectAPI *api,
                                          const DecisionDataSource *source,
                                          const DecisionFilterResult *filtered,
                                          int pane_index, int width, int locked) {
    char key[64];
    int selected_count = decision_count_mask(state->decision_sel_mask);
    if (selected_count < 2) {
        pane_make_key(key, pane_index, "dec_sum");
        UIWidget *summary = ui_column(app, key);
        style(summary, 0, DEC_SUMMARY_H, 0, PANEL_BG);
        summary->custom_draw = decision_summary_draw;
        summary->draw_data = (void *)source;
        ui_tooltip(app, summary, "Decisions found: %d (showing %d)\n%d pending \xc2\xb7 %d redirected \xc2\xb7 %d explain \xc2\xb7 %d locked \xc2\xb7 %d accepted\nScanner: %s",
                   source->total_found, source->count,
                   source->pending_count, source->rejected_count,
                   source->explain_count, source->locked_count,
                   source->accepted_count,
                   source->from_plugin ? "decision_scanner plugin (live)" : "host fallback");
        return;
    }

    const UITheme *t = ui_theme();
    pane_make_key(key, pane_index, "dec_bulk");
    UIWidget *bulk = ui_row(app, key);
    style(bulk, 0, DEC_SUMMARY_H, 3, t->accent_subtle);
    bulk->gap = 4;
    ui_begin(app, bulk);

    pane_make_key(key, pane_index, "dec_bsel");
    UIWidget *lbl = ui_label(app, key, " %d sel", selected_count);
    lbl->width = ui_text_size();
    lbl->height = ui_px(24);
    lbl->padding = 4;
    lbl->flags |= UI_BOLD;
    lbl->color = t->focus_border;

    pane_make_key(key, pane_index, "dec_bacc");
    UIWidget *b_acc = ui_button(app, key, "Accept");
    b_acc->tooltip = "Accept all selected cards (A)";
    if (btn_primary(app, b_acc, 62, locked)) {
        decision_send_batch(api, source, state->decision_sel_mask, "accept", "");
        decision_tx_bump(app, state, api);
        decision_clear_selection(state, 1);
    }

    pane_make_key(key, pane_index, "dec_bexp");
    UIWidget *b_exp = ui_button(app, key, "Explain");
    b_exp->tooltip = "Ask the agent to explain all selected cards (E)";
    if (btn_quiet(app, b_exp, 66, 0, locked)) {
        decision_send_batch(api, source, state->decision_sel_mask, "explain", "");
        decision_tx_bump(app, state, api);
        decision_clear_selection(state, 1);
    }

    if (width >= 350) {
        pane_make_key(key, pane_index, "dec_bred");
        UIWidget *b_red = ui_button(app, key, "Redirect");
        b_red->tooltip = "Redirect all selected cards with one shared note (R)";
        if (btn_quiet(app, b_red, 70, 0, locked) && filtered->count > 0 && source->items) {
            int target_row = state->decision_selected >= 0 ? Clamp(0, state->decision_selected, filtered->count - 1) : 0;
            decision_begin_edit_note(state, &source->items[filtered->indices[target_row]], DEC_EDIT_REDIRECT);
        }
    }
    if (width >= 420) {
        pane_make_key(key, pane_index, "dec_brst");
        UIWidget *b_rst = ui_button(app, key, "Reset");
        b_rst->tooltip = "Reset all selected cards back to Pending (U)";
        if (btn_quiet(app, b_rst, 54, 0, locked)) {
            decision_send_batch(api, source, state->decision_sel_mask, "reset", "");
            decision_tx_bump(app, state, api);
            decision_clear_selection(state, 1);
        }
    }
    pane_make_key(key, pane_index, "dec_bclr");
    UIWidget *b_clr = ui_button(app, key, "");
    b_clr->icon = UI_ICON_CLOSE;
    b_clr->tooltip = "Clear multi-selection (Esc)";
    if (btn_quiet(app, b_clr, 24, 0, locked)) decision_clear_selection(state, 0);
    ui_end(app);
}

static void decision_handle_keyboard(App *app, AppState *state, const ProjectAPI *api,
                                     const DecisionDataSource *source,
                                     const DecisionFilterResult *filtered,
                                     int pane_index, int viewport_h, int max_row,
                                     int *first_card, int locked) {
    if (locked) return;
    if (state->decision_editing) {
        ModalLineEdit edit = {
            .buffer = (char *)state->decision_note,
            .capacity = (int)sizeof(state->decision_note),
            .cursor = &state->decision_note_cursor,
            .select_all = &state->decision_note_sel_all,
            .allow_copy = 1,
            .word_break_on_space = 1,
        };
        modal_edit_line(app, &edit);
        if (pressed(app, KEY_ESCAPE)) state->decision_editing = 0;
        else if (pressed(app, KEY_ENTER)) decision_save_note(app, state, api, source);
        return;
    }
    if (state->active_pane != pane_index || state->source_focus || filtered->count <= 0) return;

    int ctrl = key_is_held(&app->input, KEY_CTRL);
    int shift = key_is_held(&app->input, KEY_SHIFT);
    int moved = 0;
    if (pressed(app, KEY_DOWN) || (!ctrl && pressed(app, 'j'))) {
        state->decision_selected = state->decision_selected < 0
            ? 0 : Min(filtered->count - 1, state->decision_selected + 1);
        moved = 1;
    } else if (pressed(app, KEY_UP) || (!ctrl && pressed(app, 'k'))) {
        state->decision_selected = state->decision_selected < 0
            ? filtered->count - 1 : Max(0, state->decision_selected - 1);
        moved = 1;
    }
    if (moved) {
        if (shift) {
            decision_select_range(state, filtered, state->decision_selected, ctrl);
        } else if (!ctrl) {
            state->decision_anchor = state->decision_selected;
            state->decision_sel_mask = (1ULL << (u32)filtered->indices[state->decision_selected]);
        }
        int visible_cards = Max(1, viewport_h / DEC_CARD_H);
        if (state->decision_selected < *first_card) {
            *first_card = state->decision_selected;
        } else if (state->decision_selected >= *first_card + visible_cards) {
            *first_card = state->decision_selected - visible_cards + 1;
        }
        state->pane_scroll[pane_index] = Clamp(0, *first_card, max_row);
    }

    int active_row = state->decision_selected >= 0 ? state->decision_selected : 0;
    const ProjectDecision *sel_item = &source->items[filtered->indices[active_row]];
    if (ctrl && key_went_down(&app->input, 'a')) {
        u64 all_vis = 0;
        for (int row = 0; row < filtered->count; ++row) all_vis |= (1ULL << (u32)filtered->indices[row]);
        state->decision_sel_mask = all_vis;
        if (state->decision_selected < 0) state->decision_selected = state->decision_anchor = 0;
    } else if (key_went_down(&app->input, KEY_SPACE)) {
        if (state->decision_selected < 0) state->decision_selected = 0;
        state->decision_sel_mask ^= (1ULL << (u32)filtered->indices[state->decision_selected]);
        state->decision_anchor = state->decision_selected;
    } else if (!ctrl) {
        if (key_went_down(&app->input, KEY_ESCAPE) &&
            (state->decision_sel_mask || state->decision_selected >= 0)) {
            decision_clear_selection(state, 0);
        } else if (key_went_down(&app->input, 'a')) {
            decision_triage_selected(app, state, api, source, sel_item, "accept", "");
        } else if (key_went_down(&app->input, 'l')) {
            decision_triage_selected(app, state, api, source, sel_item, "lock", sel_item->note);
        } else if (key_went_down(&app->input, 'e')) {
            if (shift || (decision_count_mask(state->decision_sel_mask) < 2 &&
                          sel_item->status == PROJECT_DECISION_EXPLAIN)) {
                decision_begin_edit_note(state, sel_item, DEC_EDIT_EXPLAIN);
            } else {
                decision_triage_selected(app, state, api, source, sel_item, "explain", "");
            }
        } else if (key_went_down(&app->input, 'r')) {
            decision_begin_edit_note(state, sel_item, DEC_EDIT_REDIRECT);
        } else if (key_went_down(&app->input, 'u')) {
            decision_triage_selected(app, state, api, source, sel_item, "reset", "");
        } else if (key_went_down(&app->input, KEY_ENTER)) {
            decision_peek_verb(app, state, api, pane_index, sel_item, VIEW_NAV_IN_PLACE, shift);
        }
    }
}

static void decision_handle_canvas_click(App *app, AppState *state, const ProjectAPI *api,
                                         const DecisionDataSource *source,
                                         const DecisionFilterResult *filtered,
                                         int pane_index, int hovered_row, int hovered_action,
                                         int is_middle_click) {
    if (hovered_row < 0 || hovered_row >= filtered->count || !source->items) {
        if (!is_middle_click) decision_clear_selection(state, 1);
        return;
    }
    int item_index = filtered->indices[hovered_row];
    const ProjectDecision *item = &source->items[item_index];
    int ctrl = key_is_held(&app->input, KEY_CTRL);
    int shift = key_is_held(&app->input, KEY_SHIFT);

    if (is_middle_click) {
        if (hovered_action == DEC_ACT_PEEK) {
            state->decision_selected = hovered_row;
            state->decision_editing = 0;
            decision_peek_verb(app, state, api, pane_index, item, VIEW_NAV_NEW_TAB, shift);
        }
        return;
    }

    if (hovered_action == DEC_ACT_NONE && shift) {
        decision_select_range(state, filtered, hovered_row, ctrl);
        state->decision_selected = hovered_row;
    } else if (hovered_action == DEC_ACT_NONE && ctrl) {
        state->decision_sel_mask ^= (1ULL << (u32)item_index);
        state->decision_selected = state->decision_anchor = hovered_row;
    } else if (hovered_action == DEC_ACT_ACCEPT || hovered_action == DEC_ACT_LOCK ||
               hovered_action == DEC_ACT_RESET) {
        const char *verb = hovered_action == DEC_ACT_ACCEPT ? "accept"
                         : hovered_action == DEC_ACT_LOCK   ? "lock" : "reset";
        state->decision_selected = hovered_row;
        state->decision_editing = 0;
        decision_send_triage(api, item->fingerprint, verb,
                             hovered_action == DEC_ACT_LOCK ? item->note : "");
        decision_tx_bump(app, state, api);
        state->decision_sel_mask &= ~(1ULL << (u32)item_index);
    } else if (hovered_action == DEC_ACT_REDIRECT) {
        state->decision_selected = hovered_row;
        state->decision_sel_mask = 0;
        decision_begin_edit_note(state, item, DEC_EDIT_REDIRECT);
    } else if (hovered_action == DEC_ACT_EXPLAIN) {
        state->decision_selected = hovered_row;
        if (item->status == PROJECT_DECISION_EXPLAIN) {
            state->decision_sel_mask = 0;
            decision_begin_edit_note(state, item, DEC_EDIT_EXPLAIN);
        } else {
            state->decision_editing = 0;
            decision_send_triage(api, item->fingerprint, "explain", "");
            decision_tx_bump(app, state, api);
            state->decision_sel_mask &= ~(1ULL << (u32)item_index);
        }
    } else if (hovered_action == DEC_ACT_PEEK) {
        state->decision_selected = hovered_row;
        state->decision_editing = 0;
        ViewNavVerb verb = ctrl ? VIEW_NAV_NEW_SPLIT : VIEW_NAV_IN_PLACE;
        decision_peek_verb(app, state, api, pane_index, item, verb, shift);
    } else if (hovered_action == DEC_ACT_SAVE_NOTE) {
        decision_save_note(app, state, api, source);
    } else if (hovered_action == DEC_ACT_CANCEL_NOTE) {
        state->decision_editing = 0;
    } else {
        state->decision_selected = state->decision_anchor = hovered_row;
        state->decision_sel_mask = (1ULL << (u32)item_index);
        if (state->decision_editing && item->fingerprint != state->decision_edit_fp) {
            state->decision_editing = 0;
        }
    }
}

static PaneHeaderAction decision_view_pane(App *app, AppState *state, const ProjectAPI *api,
                                           int pane_index, int pane_x, int pane_y,
                                           int width, int height, int hovered, int locked) {
    const ProjectView *view = api->view;
    FASTC_ASSERT(pane_index >= 0 && pane_index < PANE_MAX);
    int draw_slot = pane_index;
    DecisionDataSource *source = &g_dec_source[draw_slot];
    decision_resolve_source(app, view, source);

    if (state->decision_copied_flash > 0) state->decision_copied_flash--;
    if (!state->decision_scope_synced && view->decision_revision > 0) {
        state->decision_scope_ui = Clamp(0, view->decision_scope, PROJECT_DECISION_SCOPE_COUNT - 1);
        state->decision_scope_synced = 1;
    }

    int committed_scope = Clamp(0, state->decision_scope_ui, PROJECT_DECISION_SCOPE_COUNT - 1);
    i32 live_scope = committed_scope;
    i32 live_filter = Clamp(0, state->decision_filter, DEC_FILTER_COUNT - 1);

    int total_items = Clamp(0, source->count, PROJECT_DECISIONS_MAX);
    u64 valid_mask = total_items >= 64 ? ~0ULL : ((1ULL << (u32)total_items) - 1ULL);
    state->decision_sel_mask &= valid_mask;

    DecisionFilterResult filtered;
    decision_build_filtered(source, Clamp(0, state->decision_preview_filter, DEC_FILTER_COUNT - 1), &filtered);
    u64 pending_vis_mask = decision_visible_pending_mask(source, &filtered);
    int pending_vis_count = decision_count_mask(pending_vis_mask);
    int feedback_count = source->rejected_count + source->explain_count;

    int inline_splits = pane_show_inline_splits(state, pane_index, width);
    int filter_w = width >= 540 ? 104 : 82;
    int scope_w = width >= 540 ? 128 : 96;
    int full_mid = filter_w + 4 + scope_w + 4 + 88 + 4 + 78 + 4 + 78 + 4 + 60;
    int compact_mid = filter_w + 4 + scope_w;
    int show_actions = inline_splits && (pane_middle_budget(state, width, 0) >= full_mid);
    int show_scope = pane_middle_budget(state, width, !show_actions) >= compact_mid;
    int has_view_overflow = !show_actions || !show_scope;

    pane_header_begin(app, state, pane_index, width, locked);
    char key[64];

    pane_make_key(key, pane_index, "dec_filt");
    UIWidget *fdd = ui_dropdown(app, key, &state->decision_filter, &live_filter,
                                DECISION_FILTER_LABELS, DEC_FILTER_COUNT);
    dropdown_size(fdd, filter_w);
    fdd->tooltip = "Filter decision cards\nHover options for live preview";
    if (locked) fdd->flags |= UI_DISABLED;
    state->decision_preview_filter = Clamp(0, live_filter, DEC_FILTER_COUNT - 1);

    if (show_scope) {
        pane_make_key(key, pane_index, "dec_scope");
        UIWidget *sdd = ui_dropdown(app, key, &state->decision_scope_ui, &live_scope,
                                    DECISION_SCOPE_LABELS, PROJECT_DECISION_SCOPE_COUNT);
        dropdown_size(sdd, scope_w);
        sdd->tooltip = "Git range scanned for decisions\nHover options for live preview";
        if (locked) sdd->flags |= UI_DISABLED;
    }

    int trigger_accept_all = 0, trigger_copy = 0, trigger_checkpoint = 0, trigger_refresh = 0;
    if (show_actions) {
        char lbl_buf[32];
        const char *lbl;
        pane_make_key(key, pane_index, "dec_acc_all");
        if (pending_vis_count > 0) {
            cstr_fmt(lbl_buf, sizeof(lbl_buf), "Accept all (%d)", pending_vis_count);
            lbl = lbl_buf;
        } else {
            lbl = "Accept all";
        }
        UIWidget *aa_btn = ui_button(app, key, "%s", lbl);
        aa_btn->tooltip = "Accept all pending cards matching the current filter";
        trigger_accept_all = btn_quiet(app, aa_btn, 88, 0, locked || pending_vis_count <= 0);

        pane_make_key(key, pane_index, "dec_copy");
        if (state->decision_copied_flash > 0) {
            lbl = "Copied!";
        } else if (feedback_count > 0) {
            cstr_fmt(lbl_buf, sizeof(lbl_buf), "Copy (%d)", feedback_count);
            lbl = lbl_buf;
        } else {
            lbl = "Copy";
        }
        UIWidget *copy_btn = ui_button(app, key, "%s", lbl);
        copy_btn->tooltip = feedback_count > 0
            ? "Copy all Redirects and Explain questions as a compact agent prompt"
            : "Redirect or mark Explain on at least one card to export a prompt";
        trigger_copy = btn_quiet(app, copy_btn, 78, state->decision_copied_flash > 0, locked || feedback_count <= 0);

        pane_make_key(key, pane_index, "dec_cp");
        UIWidget *cp_btn = ui_button(app, key, "Checkpoint");
        ui_tooltip(app, cp_btn,
                   view->decision_checkpoint[0]
                       ? "Mark current HEAD as reviewed checkpoint\nCurrent checkpoint: %s"
                       : "Mark current HEAD as reviewed checkpoint for 'Since checkpoint' scope",
                   view->decision_checkpoint);
        trigger_checkpoint = btn_quiet(app, cp_btn, 78, 0, locked || !view->decision_head[0]);

        pane_make_key(key, pane_index, "dec_ref");
        UIWidget *ref_btn = ui_button(app, key, "Refresh");
        ref_btn->tooltip = "Re-scan Git diffs and .managerc_decisions";
        trigger_refresh = btn_quiet(app, ref_btn, 60, 0, locked);
    }

    UIWidget *spacer = ui_label(app, "dec_pad", "");
    style(spacer, 0, 24, 0, CHROME_BG);
    spacer->flags &= ~(u32)UI_DRAW_BACKGROUND;

    PaneHeaderAction header_action = pane_header_end(app, state, pane_index, width, locked, has_view_overflow);

    if (header_action.overflow_open) {
        int extra_rows = (show_actions ? 0 : 4) + (show_scope ? 0 : 1);
        PaneOverflowMenu ov = pane_overflow_begin(app, state, pane_index, pane_x, pane_y, width, extra_rows);
        if (!show_scope) {
            int next_scope = (committed_scope + 1) % PROJECT_DECISION_SCOPE_COUNT;
            char slabel[48];
            cstr_fmt(slabel, sizeof(slabel), "Scope: %s", DECISION_SCOPE_LABELS[committed_scope]);
            if (pane_overflow_item(app, &ov, "scope_cycle", slabel, 0, 0)) {
                state->decision_scope_ui = live_scope = next_scope;
                g_pane_overflow_open = -1;
            }
        }
        if (!show_actions) {
            if (pane_overflow_item(app, &ov, "acc_all", "Accept All Visible Pending", 0, pending_vis_count <= 0)) {
                trigger_accept_all = 1;
                g_pane_overflow_open = -1;
            }
            if (pane_overflow_item(app, &ov, "copy", "Copy Redirects & Questions", 0, feedback_count <= 0)) {
                trigger_copy = 1;
                g_pane_overflow_open = -1;
            }
            if (pane_overflow_item(app, &ov, "cp", "Mark Checkpoint at HEAD", 0, !view->decision_head[0])) {
                trigger_checkpoint = 1;
                g_pane_overflow_open = -1;
            }
            if (pane_overflow_item(app, &ov, "ref", "Refresh Decisions", 0, 0)) {
                trigger_refresh = 1;
                g_pane_overflow_open = -1;
            }
        }
        pane_overflow_end(app, state, &ov, &header_action);
    }

    decision_build_filtered(source, state->decision_preview_filter, &filtered);
    pending_vis_mask = decision_visible_pending_mask(source, &filtered);

    if (!locked) {
        int new_committed = Clamp(0, state->decision_scope_ui, PROJECT_DECISION_SCOPE_COUNT - 1);
        int preview_scope = Clamp(0, live_scope, PROJECT_DECISION_SCOPE_COUNT - 1);
        if (new_committed != committed_scope) {
            g_dec_live_scope_sent = new_committed;
            state->decision_sel_mask = 0;
            decision_send_scope(api, new_committed, 0);
            decision_tx_bump(app, state, api);
        } else if (preview_scope != new_committed && g_dec_live_scope_sent != preview_scope) {
            g_dec_live_scope_sent = preview_scope;
            decision_send_scope(api, preview_scope, 1);
        } else if (preview_scope == new_committed && g_dec_live_scope_sent >= 0 &&
                   g_dec_live_scope_sent != new_committed) {
            g_dec_live_scope_sent = new_committed;
            decision_send_scope(api, new_committed, 1);
        }
        if (trigger_accept_all && pending_vis_mask) {
            decision_send_batch(api, source, pending_vis_mask, "accept", "");
            decision_tx_bump(app, state, api);
            state->decision_sel_mask &= ~pending_vis_mask;
            state->decision_editing = 0;
        }
        if (trigger_copy) decision_copy_redirects(app, state, source);
        if (trigger_checkpoint && api->request) {
            api->request("decision-checkpoint");
            decision_tx_bump(app, state, api);
        }
        if (trigger_refresh && api->request) api->request("decision-refresh");
    }

    decision_draw_bulk_or_summary(app, state, api, source, &filtered, pane_index, width, locked);

    if (filtered.count > 0) {
        state->decision_selected = Clamp(-1, state->decision_selected, filtered.count - 1);
        state->decision_anchor = Clamp(-1, state->decision_anchor, filtered.count - 1);
    } else {
        state->decision_selected = state->decision_anchor = -1;
        state->decision_editing = 0;
    }

    int body_top = pane_y + PANE_HEADER_HEIGHT + DEC_SUMMARY_H;
    int viewport_h = Max(1, height - PANE_HEADER_HEIGHT - DEC_SUMMARY_H);
    int total_px = filtered.count * DEC_CARD_H;
    int max_px = Max(0, total_px - viewport_h);
    int max_row = max_px > 0 ? (max_px + DEC_CARD_H - 1) / DEC_CARD_H : 0;

    int mouse_x = (int)app->input.mouse_x;
    int mouse_y = (int)app->input.mouse_y;
    int in_pane = (mouse_x >= pane_x && mouse_x < pane_x + width &&
                   mouse_y >= pane_y && mouse_y < pane_y + height);
    if (!locked && !ui_pointer_in_popup(app) && g_pane_overflow_open < 0 && !in_pane &&
        mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT)) {
        decision_clear_selection(state, 1);
    }

    int over_body = !locked && hovered && g_pane_overflow_open < 0 &&
                    mouse_x >= pane_x && mouse_x < pane_x + width &&
                    mouse_y >= body_top && mouse_y < body_top + viewport_h;
    if (over_body && !state->drag && app->input.wheel_y != 0.0f) {
        int step_cards = app->input.wheel_y > 0.0f ? -1 : 1;
        state->pane_scroll[pane_index] = Clamp(0, state->pane_scroll[pane_index] + step_cards, max_row);
    }

    int first_card = Clamp(0, state->pane_scroll[pane_index], max_row);
    state->pane_scroll[pane_index] = first_card;

    int content_w = Max(1, width - Bar);
    int hovered_row = -1;
    int hovered_action = DEC_ACT_NONE;
    const char *hovered_tooltip = NULL;
    if (over_body && mouse_x < pane_x + content_w && filtered.count > 0) {
        int candidate_row = first_card + (mouse_y - body_top) / DEC_CARD_H;
        if (candidate_row >= 0 && candidate_row < filtered.count && source->items) {
            hovered_row = candidate_row;
            int card_y = body_top + (candidate_row - first_card) * DEC_CARD_H;
            const ProjectDecision *item = &source->items[filtered.indices[candidate_row]];
            int is_editing = (state->decision_editing && item->fingerprint == state->decision_edit_fp);
            DecisionCardButton buttons[7];
            int btn_count = decision_card_buttons(pane_x, card_y, content_w, item, is_editing, buttons);
            for (int b = 0; b < btn_count; ++b) {
                int x0 = buttons[b].x;
                int x1 = buttons[b].x + buttons[b].w;
                if (b > 0) {
                    int prev_end = buttons[b - 1].x + buttons[b - 1].w;
                    if (x0 > prev_end) x0 = prev_end + (x0 - prev_end + 1) / 2;
                }
                if (b + 1 < btn_count) {
                    int next_start = buttons[b + 1].x;
                    if (next_start > x1) x1 = x1 + (next_start - x1 + 1) / 2;
                }
                if (mouse_x >= x0 && mouse_x < x1 &&
                    mouse_y >= buttons[b].y && mouse_y < buttons[b].y + buttons[b].h) {
                    hovered_action = buttons[b].action_id;
                    hovered_tooltip = buttons[b].tooltip;
                    break;
                }
            }
        }
    }

    decision_handle_keyboard(app, state, api, source, &filtered, pane_index,
                             viewport_h, max_row, &first_card, locked);

    DecisionDrawContext draw_ctx = {
        .source = source,
        .count = filtered.count,
        .first_card = first_card,
        .selected_row = state->decision_selected,
        .selected_count = decision_count_mask(state->decision_sel_mask),
        .hovered_row = hovered_row,
        .hovered_action = hovered_action,
        .editing = state->decision_editing,
        .edit_mode = state->decision_edit_mode,
        .edit_fp = state->decision_edit_fp,
        .sel_mask = state->decision_sel_mask,
        .edit_note = (const char *)state->decision_note,
        .edit_cursor = state->decision_note_cursor,
        .edit_sel_all = state->decision_note_sel_all,
        .active_pane = (state->active_pane == pane_index),
    };
    if (filtered.count > 0) {
        MemoryCopy(draw_ctx.filtered, filtered.indices,
                   (u64)filtered.count * sizeof(int));
    }

    int raw_thumb = max_px > 0 ? (int)((f32)viewport_h * (f32)viewport_h / (f32)Max(1, total_px)) : viewport_h;
    int thumb_size = max_px > 0 ? Min(viewport_h, Max(28, raw_thumb)) : viewport_h;
    int travel = viewport_h - thumb_size;
    int pos_px = first_card * DEC_CARD_H;
    Thumb thumb = {
        max_px > 0 ? (int)((f32)travel * Clamp(0.0f, (f32)pos_px, (f32)max_px) / (f32)max_px + 0.5f) : 0,
        thumb_size,
        over_body && mouse_x >= pane_x + width - Bar,
    };

    pane_make_key(key, pane_index, "dec_body");
    UIWidget *body = ui_row(app, key);
    style(body, 0, 0, 0, SUNKEN_BG);
    ui_begin(app, body);
    pane_make_key(key, pane_index, "dec_canvas");
    UIWidget *canvas = ui_column(app, key);
    canvas->width = canvas->height = ui_fill();
    canvas->flags |= UI_INTERACTIVE;
    ui_custom_draw(app, canvas, decision_custom_draw, &draw_ctx, sizeof(draw_ctx));
    if (hovered_tooltip) {
        ui_tooltip(app, canvas, "%s", hovered_tooltip);
    } else if (hovered_row >= 0 && hovered_row < filtered.count && source->items) {
        const ProjectDecision *item = &source->items[filtered.indices[hovered_row]];
        if (item->note[0]) {
            ui_tooltip(app, canvas, "%s\n%s:%u\n%s\n%s: %s",
                       item->title, item->path, item->line, item->detail,
                       item->status == PROJECT_DECISION_EXPLAIN ? "Question" : "Directive",
                       item->note);
        } else {
            ui_tooltip(app, canvas, "%s\n%s:%u\n%s",
                       item->title, item->path, item->line, item->detail);
        }
    }
    scrollbar(app, thumb);
    ui_end(app);

    if (ui_signal(app, canvas).hovered) {
        if (mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT)) {
            decision_handle_canvas_click(app, state, api, source, &filtered, pane_index, hovered_row, hovered_action, 0);
        } else if (mouse_button_went_down(&app->input, MOUSE_BUTTON_MIDDLE)) {
            decision_handle_canvas_click(app, state, api, source, &filtered, pane_index, hovered_row, hovered_action, 1);
        }
    }

    return header_action;
}

#endif
