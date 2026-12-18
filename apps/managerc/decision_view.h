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
    U64 edit_fp;
    U64 sel_mask;
    const char *edit_note;
    int edit_cursor;
    int edit_sel_all;
    int active_pane;
} DecisionDrawContext;

static DecisionDataSource g_dec_source[PANE_MAX];
static DecisionDrawContext g_dec_draw[PANE_MAX];
static ProjectDecision g_dec_plugin_items[PROJECT_DECISIONS_MAX];
static U64 g_dec_plugin_bytes;
static S32 g_dec_plugin_meta[3];
static U64 g_dec_plugin_meta_bytes;
static int g_dec_colors_ready;
static mu_Color g_dec_cat_accent[PROJECT_DECISION_CATEGORY_COUNT];
static mu_Color g_dec_cat_pill_bg[PROJECT_DECISION_CATEGORY_COUNT];
static mu_Color g_dec_cat_pill_fg[PROJECT_DECISION_CATEGORY_COUNT];
static int g_dec_live_scope_sent = -1;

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
    S32 ok = app->host->plugin_query("decision_scanner", "decisions",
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
        g_dec_plugin_meta_bytes >= 2u * sizeof(S32)) {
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

static void decision_init_colors(void) {
    if (g_dec_colors_ready) return;
    g_dec_colors_ready = 1;
    static const F32 hues[PROJECT_DECISION_CATEGORY_COUNT] = {
        62.0f,   /* CAP: amber */
        24.0f,   /* FALLBACK: coral-rust */
        204.0f,  /* FOOTPRINT: slate-teal */
        266.0f,  /* SCHEMA: cobalt-violet */
        12.0f,   /* TEST: crimson-rose */
        152.0f,  /* NOTE: sage-green */
        322.0f,  /* DEP: plum-magenta */
    };
    for (int index = 0; index < PROJECT_DECISION_CATEGORY_COUNT; ++index) {
        F32 rad = tm_deg_to_rad(hues[index]);
        g_dec_cat_accent[index]  = oklch_to_srgb(0.64f, 0.135f, rad, 255);
        g_dec_cat_pill_bg[index] = oklch_to_srgb(0.28f, 0.055f, rad, 255);
        g_dec_cat_pill_fg[index] = oklch_to_srgb(0.84f, 0.085f, rad, 255);
    }
}

static void decision_sb_hex64(StrBuf *buffer, U64 value) {
    static const char hex[16] = "0123456789abcdef";
    for (int shift = 60; shift >= 0; shift -= 4) {
        sb_char(buffer, hex[(value >> shift) & 0xfu]);
    }
}

static void decision_send_triage(const ProjectAPI *api, U64 fingerprint,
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
                                U64 mask, const char *action_name, const char *note) {
    if (!api || !api->request || !source || !source->items || !mask || !action_name) return;
    char command[2048];
    StrBuf buffer = sb_from_buf(command, sizeof(command));
    sb_cstr(&buffer, "decision-triage-batch ");
    sb_cstr(&buffer, action_name);
    sb_char(&buffer, ' ');
    int added = 0;
    int total = Clamp(0, source->count, PROJECT_DECISIONS_MAX);
    for (int index = 0; index < total; ++index) {
        if (!(mask & (1ULL << (U32)index))) continue;
        U64 fp = source->items[index].fingerprint;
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
    sb_u64(&buffer, (U64)(U32)Clamp(0, scope, PROJECT_DECISION_SCOPE_COUNT - 1));
    api->request(command);
}

static void decision_copy_redirects(App *app, AppState *state, const DecisionDataSource *source) {
    if (!source || !source->items || !app || !app->host || !app->host->set_clipboard) return;
    static char prompt_buf[16384];
    StrBuf out = sb_from_buf(prompt_buf, sizeof(prompt_buf));
    sb_cstr(&out, "Please address these ManagerC redirects and questions:\n");
    int count = 0;
    if (source->rejected_count > 0) {
        sb_cstr(&out, "\n## Redirects\n");
        int num = 0;
        for (int index = 0; index < source->count && index < PROJECT_DECISIONS_MAX; ++index) {
            const ProjectDecision *item = &source->items[index];
            if (item->status != PROJECT_DECISION_REJECTED) continue;
            count++;
            num++;
            sb_u64(&out, (U64)(U32)num);
            sb_cstr(&out, ". [");
            sb_cstr(&out, item->category < PROJECT_DECISION_CATEGORY_COUNT
                          ? DECISION_CAT_TAGS[item->category] : "OTHER");
            sb_cstr(&out, "] `");
            sb_cstr(&out, item->path);
            sb_char(&out, ':');
            sb_u64(&out, (U64)item->line);
            sb_cstr(&out, "` -- ");
            sb_cstr(&out, item->title);
            sb_char(&out, '\n');
            if (item->detail[0]) {
                sb_cstr(&out, "   Detail: `");
                sb_cstr(&out, item->detail);
                sb_cstr(&out, "`\n");
            }
            sb_cstr(&out, "   Directive: ");
            sb_cstr(&out, item->note[0] ? item->note : "Reconsider or revise this decision");
            sb_char(&out, '\n');
        }
    }
    if (source->explain_count > 0) {
        sb_cstr(&out, "\n## Explain\n");
        int num = 0;
        for (int index = 0; index < source->count && index < PROJECT_DECISIONS_MAX; ++index) {
            const ProjectDecision *item = &source->items[index];
            if (item->status != PROJECT_DECISION_EXPLAIN) continue;
            count++;
            num++;
            sb_u64(&out, (U64)(U32)num);
            sb_cstr(&out, ". [");
            sb_cstr(&out, item->category < PROJECT_DECISION_CATEGORY_COUNT
                          ? DECISION_CAT_TAGS[item->category] : "OTHER");
            sb_cstr(&out, "] `");
            sb_cstr(&out, item->path);
            sb_char(&out, ':');
            sb_u64(&out, (U64)item->line);
            sb_cstr(&out, "` -- ");
            sb_cstr(&out, item->title);
            sb_char(&out, '\n');
            if (item->detail[0]) {
                sb_cstr(&out, "   Detail: `");
                sb_cstr(&out, item->detail);
                sb_cstr(&out, "`\n");
            }
            sb_cstr(&out, "   Question: ");
            sb_cstr(&out, item->note[0] ? item->note : "Explain why this was chosen and what alternatives were considered");
            sb_char(&out, '\n');
        }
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
    if (item->status != PROJECT_DECISION_LOCKED && cursor_x + 48 <= max_x) {
        out[count++] = (DecisionCardButton){
            DEC_ACT_LOCK, cursor_x, row_y, 48, btn_h,
            "Lock", "Lock as a permanent rule in .managerc_contracts (L)"
        };
        cursor_x += 53;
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
            "Peek", "Open file and jump to this line in Source (Enter)"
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

static void decision_peek(App *app, AppState *state, const ProjectAPI *api,
                          const ProjectDecision *item) {
    if (!item || !item->path[0] || !str8_match(str8_cstring(item->path), str8_lit("git-log"))) {
        if (!item || !item->path[0]) return;
        send_path(api, "select ", str8_cstring(item->path));
        state->anchor = state->caret = state->finding = 0;
        state->pending_source_line = item->line > 0 ? (S32)item->line : 1;
        StrBuf path_buf = sb_from_buf((char *)state->pending_source_path, sizeof(state->pending_source_path));
        sb_cstr(&path_buf, item->path);

        int width = (int)app->input.screen_w;
        int inner_w = Max(1, width - 20);
        int maximum = Max(1, inner_w - Divider - 220);
        int minimum = Min(120, maximum);
        int split = Clamp(minimum, state->split ? state->split : Min(280, width / 4), maximum);
        int remain = Max(1, inner_w - split - Divider);
        pane_ensure_source_open(app, state, remain);
    }
}

static void decision_begin_edit_note(AppState *state, const ProjectDecision *item, int edit_mode) {
    state->decision_editing = 1;
    state->decision_edit_mode = edit_mode;
    state->decision_edit_fp = item ? item->fingerprint : 0;
    StrBuf nb = sb_from_buf((char *)state->decision_note, sizeof(state->decision_note));
    sb_cstr(&nb, item ? item->note : "");
    state->decision_note_cursor = (S32)nb.len;
    state->decision_note_sel_all = nb.len > 0 ? 1 : 0;
}

static F32 decision_text_width(App *app, const char *text, int mono) {
    if (!text || !*text) return 0.0f;
    S32 len = (S32)cstring8_length(text);
    if (app && app->host && app->host->measure_text) {
        return app->host->measure_text(mono ? FONT_MONO_ID : 0, app->text.size, text, len);
    }
    return (F32)len * app->text.size * (mono ? FONT_MONO_ADVANCE : 0.56f);
}

static F32 decision_text_width_tag(App *app, int font_tag, const char *text, int len) {
    if (!text || len <= 0) return 0.0f;
    if (app && app->host && app->host->measure_text) {
        return app->host->measure_text(font_tag, app->text.size, text, len);
    }
    return (F32)len * app->text.size * (font_tag == FONT_MONO_ID ? FONT_MONO_ADVANCE : 0.56f);
}

static void decision_fit_ellipsis(App *app, int font_tag, const char *src, F32 max_w,
                                  char *out, int out_cap) {
    if (!out || out_cap <= 0) return;
    out[0] = '\0';
    if (!src || !*src || max_w <= 8.0f) return;
    int len = (int)cstring8_length(src);
    if (decision_text_width_tag(app, font_tag, src, len) <= max_w) {
        int copy = Min(len, out_cap - 1);
        MemoryCopy(out, src, (U64)copy);
        out[copy] = '\0';
        return;
    }
    static const char ell[4] = "\xe2\x80\xa6";
    F32 ell_w = decision_text_width_tag(app, font_tag, ell, 3);
    F32 avail = max_w - ell_w;
    if (avail <= 4.0f) return;

    int lo = 0;
    int hi = Min(len, out_cap - 4);
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        int adj = mid;
        while (adj > 0 && ((U8)src[adj] & 0xc0) == 0x80) --adj;
        if (decision_text_width_tag(app, font_tag, src, adj) <= avail) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    while (lo > 0 && ((U8)src[lo] & 0xc0) == 0x80) --lo;
    while (lo > 0 && src[lo - 1] == ' ') --lo;
    if (lo > 0) MemoryCopy(out, src, (U64)lo);
    out[lo] = '\xe2';
    out[lo + 1] = '\x80';
    out[lo + 2] = '\xa6';
    out[lo + 3] = '\0';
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

static void decision_summary_draw(App *app, mu_Rect bounds, void *data) {
    decision_init_colors();
    const DecisionDataSource *source = (const DecisionDataSource *)data;
    const ProjectView *view = source ? source->view : NULL;
    if (!source || !view || bounds.w <= 0 || bounds.h <= 0) return;

    app_rect(app, (F32)bounds.x, (F32)bounds.y, (F32)bounds.w, (F32)bounds.h, (mu_Color){19, 23, 30, 255});
    app_rect(app, (F32)bounds.x, (F32)(bounds.y + bounds.h - 1), (F32)bounds.w, 1.0f, SEAM_BG);

    /* Tufte stacked category proportion bar along the bottom 3px edge. */
    int total = Clamp(0, source->count, PROJECT_DECISIONS_MAX);
    if (total > 0 && source->items) {
        int cat_counts[PROJECT_DECISION_CATEGORY_COUNT] = {0};
        for (int index = 0; index < total; ++index) {
            unsigned char cat = source->items[index].category;
            if (cat < PROJECT_DECISION_CATEGORY_COUNT) cat_counts[cat]++;
        }
        F32 cursor_x = (F32)bounds.x;
        for (int cat = 0; cat < PROJECT_DECISION_CATEGORY_COUNT; ++cat) {
            if (cat_counts[cat] <= 0) continue;
            F32 seg_w = ((F32)cat_counts[cat] / (F32)total) * (F32)bounds.w;
            if (seg_w < 2.0f) seg_w = 2.0f;
            app_rect(app, cursor_x, (F32)(bounds.y + bounds.h - 4), seg_w, 3.0f, g_dec_cat_accent[cat]);
            cursor_x += seg_w;
        }
    }

    char left_text[160];
    StrBuf lb = sb_from_buf(left_text, sizeof(left_text));
    if (view->decision_scanning) {
        sb_cstr(&lb, "Scanning diff\xe2\x80\xa6");
    } else {
        sb_u64(&lb, (U64)(U32)source->pending_count);
        sb_cstr(&lb, " pending");
        if (source->rejected_count > 0) {
            sb_cstr(&lb, "  \xc2\xb7  ");
            sb_u64(&lb, (U64)(U32)source->rejected_count);
            sb_cstr(&lb, " redir");
        }
        if (source->explain_count > 0) {
            sb_cstr(&lb, "  \xc2\xb7  ");
            sb_u64(&lb, (U64)(U32)source->explain_count);
            sb_cstr(&lb, " explain");
        }
        if (source->locked_count > 0) {
            sb_cstr(&lb, "  \xc2\xb7  ");
            sb_u64(&lb, (U64)(U32)source->locked_count);
            sb_cstr(&lb, " locked");
        }
        if (source->accepted_count > 0) {
            sb_cstr(&lb, "  \xc2\xb7  ");
            sb_u64(&lb, (U64)(U32)source->accepted_count);
            sb_cstr(&lb, " accepted");
        }
    }

    char right_text[96];
    StrBuf rb = sb_from_buf(right_text, sizeof(right_text));
    if (view->decision_head[0]) {
        sb_cstr(&rb, "HEAD ");
        int head_len = (int)cstring8_length(view->decision_head);
        sb_str8(&rb, str8((U8 *)view->decision_head, (U64)Min(head_len, 8)));
        if (view->decision_checkpoint[0]) {
            sb_cstr(&rb, "  \xc2\xb7  cp ");
            int cp_len = (int)cstring8_length(view->decision_checkpoint);
            sb_str8(&rb, str8((U8 *)view->decision_checkpoint, (U64)Min(cp_len, 8)));
        }
    }

    F32 text_y = (F32)(bounds.y + 6);
    F32 right_w = right_text[0] ? decision_text_width(app, right_text, 1) : 0.0f;
    int left_max_w = Max(40, bounds.w - (int)right_w - 28);
    mu_Rect left_clip = mu_rect(bounds.x + 10, bounds.y, left_max_w, bounds.h - 4);
    app_text(app, (F32)(bounds.x + 10), text_y, left_clip,
             source->pending_count > 0 ? LIGHT_FG : MUTED_FG, 0, "%s", left_text);
    if (right_text[0] && bounds.w > (int)right_w + 130) {
        int rx = bounds.x + bounds.w - (int)right_w - 14;
        mu_Rect right_clip = mu_rect(rx - 2, bounds.y, (int)right_w + 10, bounds.h - 4);
        app_text(app, (F32)rx, text_y, right_clip, DIM_FG, UI_MONO, "%s", right_text);
    }
}

static void decision_custom_draw(App *app, mu_Rect bounds, void *data) {
    prof_begin("decision_custom_draw");
    decision_init_colors();
    const DecisionDrawContext *ctx = (const DecisionDrawContext *)data;
    const DecisionDataSource *source = ctx ? ctx->source : NULL;
    const ProjectView *view = source ? source->view : NULL;
    if (!ctx || !source || !view || bounds.w <= 0 || bounds.h <= 0) { prof_end(); return; }

    app_rect(app, (F32)bounds.x, (F32)bounds.y, (F32)bounds.w, (F32)bounds.h, SUNKEN_BG);

    if (ctx->count <= 0 || !source->items) {
        const char *msg = "No decisions match this filter";
        if (view->decision_scanning) msg = "Scanning Git diffs for decisions\xe2\x80\xa6";
        else if (!view->decision_head[0] && source->count == 0) msg = "Open a Git repository or add .managerc_decisions";
        else if (source->count > 0 && source->pending_count == 0) msg = "Inbox clear \xe2\x80\x94 all decisions triaged (switch filter to All)";
        else if (source->count == 0) msg = "No judgment calls detected in this scope (try Last 5 commits)";
        app_text(app, (F32)(bounds.x + 14), (F32)(bounds.y + 16), bounds, MUTED_FG, 0, "%s", msg);
        prof_end();
        return;
    }

    int visible = Min(32, (bounds.h + DEC_CARD_H - 1) / DEC_CARD_H + 1);
    int first = Clamp(0, ctx->first_card, Max(0, ctx->count - 1));
    int last = Min(ctx->count, first + visible);
    mu_Color multi_bg = (mu_Color){30, 48, 74, 255};
    mu_Color hov_bg = (mu_Color){22, 28, 38, 255};
    mu_Color rej_bg = (mu_Color){36, 24, 28, 255};
    mu_Color exp_bg = (mu_Color){22, 30, 42, 255};
    mu_Color lock_bg = (mu_Color){22, 32, 28, 255};
    int left_x = bounds.x + 12;

    /* Pass 1: card backgrounds, selection highlights, category stripes, pill frames, and buttons. */
    for (int row = first; row < last; ++row) {
        int item_index = ctx->filtered[row];
        const ProjectDecision *item = &source->items[item_index];
        int cy = bounds.y + (row - first) * DEC_CARD_H;
        if (cy >= bounds.y + bounds.h) break;
        int is_in_sel = (ctx->sel_mask & (1ULL << (U32)item_index)) != 0;
        int is_focused = (row == ctx->selected_row);
        int is_hovered = (row == ctx->hovered_row);
        int is_editing = (ctx->editing && item->fingerprint == ctx->edit_fp);
        unsigned char cat = item->category < PROJECT_DECISION_CATEGORY_COUNT
                          ? item->category : PROJECT_DECISION_NOTE;

        mu_Color bg = SUNKEN_BG;
        if (is_in_sel) bg = multi_bg;
        else if (is_hovered) bg = hov_bg;
        else if (item->status == PROJECT_DECISION_REJECTED) bg = rej_bg;
        else if (item->status == PROJECT_DECISION_EXPLAIN) bg = exp_bg;
        else if (item->status == PROJECT_DECISION_LOCKED) bg = lock_bg;
        app_rect(app, (F32)bounds.x, (F32)cy, (F32)bounds.w, (F32)DEC_CARD_H, bg);

        /* Left category stripe. */
        mu_Color stripe = g_dec_cat_accent[cat];
        if (item->status == PROJECT_DECISION_ACCEPTED) {
            stripe = (mu_Color){58, 66, 80, 255};
        }
        app_rect(app, (F32)bounds.x, (F32)cy, 3.0f, (F32)(DEC_CARD_H - 1), stripe);

        /* Subtle classic Win32 focus hairline on focused row while pane is active. */
        if (is_focused && ctx->selected_row >= 0 && ctx->active_pane) {
            mu_Color focus_line = (mu_Color){92, 152, 228, 255};
            app_rect(app, (F32)(bounds.x + 3), (F32)cy, (F32)Max(0, bounds.w - 3), 1.0f, focus_line);
            app_rect(app, (F32)(bounds.x + 3), (F32)(cy + DEC_CARD_H - 2), (F32)Max(0, bounds.w - 3), 1.0f, focus_line);
        }

        /* Category pill background. */
        int pill_w = decision_pill_width(cat);
        app_rect(app, (F32)left_x, (F32)(cy + 8), (F32)pill_w, 18.0f, g_dec_cat_pill_bg[cat]);

        /* Bottom hairline divider. */
        app_rect(app, (F32)bounds.x, (F32)(cy + DEC_CARD_H - 1), (F32)bounds.w, 1.0f, (mu_Color){34, 40, 50, 255});

        /* Inline editor input box OR high-contrast action buttons on hovered / single-selected card. */
        int show_buttons = is_hovered || (is_in_sel && ctx->selected_count == 1);
        if (is_editing) {
            int input_x = left_x;
            int input_w = Max(60, bounds.w - (left_x - bounds.x) - 132);
            app_rect(app, (F32)input_x, (F32)(cy + 52), (F32)input_w, 22.0f, (mu_Color){12, 15, 20, 255});
            app_rect(app, (F32)input_x, (F32)(cy + 52), (F32)input_w, 1.0f, (mu_Color){84, 142, 216, 255});
            app_rect(app, (F32)input_x, (F32)(cy + 73), (F32)input_w, 1.0f, (mu_Color){84, 142, 216, 255});
            const char *note_str = ctx->edit_note ? ctx->edit_note : "";
            int nlen = (int)cstring8_length(note_str);
            int cur = Clamp(0, ctx->edit_cursor, nlen);
            F32 caret_x = (F32)(input_x + 6) + decision_text_width_tag(app, 0, note_str, cur);
            if (caret_x < (F32)(input_x + input_w - 4)) {
                app_rect(app, caret_x, (F32)(cy + 55), 1.5f, 16.0f, (mu_Color){142, 198, 252, 255});
            }
            DecisionCardButton buttons[7];
            int btn_count = decision_card_buttons(bounds.x, cy, bounds.w, item, 1, buttons);
            for (int b = 0; b < btn_count; ++b) {
                int hot = is_hovered && ctx->hovered_action == buttons[b].action_id;
                mu_Color bbg = buttons[b].action_id == DEC_ACT_SAVE_NOTE
                             ? (hot ? (mu_Color){64, 126, 210, 255} : (mu_Color){48, 98, 168, 255})
                             : (hot ? (mu_Color){74, 88, 110, 255} : (mu_Color){54, 64, 80, 255});
                mu_Color bbd = buttons[b].action_id == DEC_ACT_SAVE_NOTE
                             ? (hot ? (mu_Color){166, 214, 255, 255} : (mu_Color){114, 176, 246, 255})
                             : (hot ? (mu_Color){156, 174, 202, 255} : (mu_Color){112, 128, 152, 255});
                app_rect(app, (F32)buttons[b].x, (F32)buttons[b].y, (F32)buttons[b].w, (F32)buttons[b].h, bbd);
                app_rect(app, (F32)(buttons[b].x + 1), (F32)(buttons[b].y + 1),
                         (F32)Max(0, buttons[b].w - 2), (F32)Max(0, buttons[b].h - 2), bbg);
            }
        } else if (show_buttons) {
            DecisionCardButton buttons[7];
            int btn_count = decision_card_buttons(bounds.x, cy, bounds.w, item, 0, buttons);
            for (int b = 0; b < btn_count; ++b) {
                int hot = is_hovered && ctx->hovered_action == buttons[b].action_id;
                mu_Color bbg = hot ? (mu_Color){74, 88, 110, 255} : (mu_Color){54, 64, 80, 255};
                mu_Color bbd = hot ? (mu_Color){156, 174, 202, 255} : (mu_Color){112, 128, 152, 255};
                if (buttons[b].action_id == DEC_ACT_ACCEPT) {
                    bbg = hot ? (mu_Color){58, 118, 198, 255} : (mu_Color){44, 86, 146, 255};
                    bbd = hot ? (mu_Color){156, 206, 255, 255} : (mu_Color){104, 166, 240, 255};
                } else if (buttons[b].action_id == DEC_ACT_LOCK) {
                    bbg = hot ? (mu_Color){48, 114, 86, 255} : (mu_Color){38, 76, 62, 255};
                    bbd = hot ? (mu_Color){132, 214, 174, 255} : (mu_Color){88, 162, 128, 255};
                } else if (buttons[b].action_id == DEC_ACT_REDIRECT) {
                    bbg = hot ? (mu_Color){138, 54, 66, 255} : (mu_Color){84, 42, 50, 255};
                    bbd = hot ? (mu_Color){232, 134, 146, 255} : (mu_Color){178, 96, 108, 255};
                } else if (buttons[b].action_id == DEC_ACT_EXPLAIN) {
                    bbg = hot ? (mu_Color){54, 104, 164, 255} : (mu_Color){42, 68, 104, 255};
                    bbd = hot ? (mu_Color){146, 198, 252, 255} : (mu_Color){98, 152, 218, 255};
                }
                mu_Color top_hi = oklab_adjust(bbg, +0.07f, 1.0f);
                app_rect(app, (F32)buttons[b].x, (F32)buttons[b].y, (F32)buttons[b].w, (F32)buttons[b].h, bbd);
                app_rect(app, (F32)(buttons[b].x + 1), (F32)(buttons[b].y + 1),
                         (F32)Max(0, buttons[b].w - 2), (F32)Max(0, buttons[b].h - 2), bbg);
                app_rect(app, (F32)(buttons[b].x + 1), (F32)(buttons[b].y + 1),
                         (F32)Max(0, buttons[b].w - 2), 1.0f, top_hi);
            }
        }
    }

    /* Pass 2: crisp text labels (pills, titles, path:line, detail/note, buttons). */
    for (int row = first; row < last; ++row) {
        int item_index = ctx->filtered[row];
        const ProjectDecision *item = &source->items[item_index];
        int cy = bounds.y + (row - first) * DEC_CARD_H;
        if (cy >= bounds.y + bounds.h) break;
        int is_in_sel = (ctx->sel_mask & (1ULL << (U32)item_index)) != 0;
        int is_hovered = (row == ctx->hovered_row);
        int is_editing = (ctx->editing && item->fingerprint == ctx->edit_fp);
        int show_buttons = is_hovered || (is_in_sel && ctx->selected_count == 1);
        unsigned char cat = item->category < PROJECT_DECISION_CATEGORY_COUNT
                          ? item->category : PROJECT_DECISION_NOTE;
        int dimmed = (item->status == PROJECT_DECISION_ACCEPTED);

        int pill_w = decision_pill_width(cat);
        mu_Rect pill_clip = mu_rect(left_x, cy + 8, pill_w, 18);
        app_text(app, (F32)(left_x + 6), (F32)(cy + 10), pill_clip,
                 dimmed ? MUTED_FG : g_dec_cat_pill_fg[cat], UI_BOLD, "%s", DECISION_CAT_TAGS[cat]);

        /* Right-aligned basename:line (full path:line when wide) + optional status badge. */
        char loc_buf[160];
        StrBuf loc = sb_from_buf(loc_buf, sizeof(loc_buf));
        if (item->status == PROJECT_DECISION_LOCKED) sb_cstr(&loc, "[LOCK] ");
        else if (item->status == PROJECT_DECISION_REJECTED) sb_cstr(&loc, "[REDIR] ");
        else if (item->status == PROJECT_DECISION_EXPLAIN) sb_cstr(&loc, "[EXPLAIN] ");
        else if (item->status == PROJECT_DECISION_ACCEPTED) sb_cstr(&loc, "[OK] ");
        String8 full_path = str8_cstring(item->path);
        const char *display_path = item->path;
        if (bounds.w < 580 && full_path.size > 0) {
            int base_off = basename_at(full_path);
            if (base_off > 0 && base_off < (int)full_path.size) {
                display_path = item->path + base_off;
            }
        }
        sb_cstr(&loc, display_path);
        if (item->line > 0) {
            sb_char(&loc, ':');
            sb_u64(&loc, (U64)item->line);
        }
        F32 loc_w = decision_text_width(app, loc_buf, 1);
        int show_loc = bounds.w >= 320;
        int max_loc_w = bounds.w * 36 / 100;
        int loc_draw_w = show_loc ? Min((int)loc_w + 2, max_loc_w) : 0;

        int title_x = left_x + pill_w + 8;
        int title_w = Max(40, bounds.w - (title_x - bounds.x) - loc_draw_w - 20);
        char fitted_title[128];
        decision_fit_ellipsis(app, 1, item->title, (F32)title_w, fitted_title, (int)sizeof(fitted_title));
        mu_Rect title_clip = mu_rect(title_x, cy + 6, title_w + 2, 22);
        app_text(app, (F32)title_x, (F32)(cy + 10), title_clip,
                 dimmed ? MUTED_FG : LIGHT_FG, UI_BOLD, "%s", fitted_title);

        if (show_loc && loc_draw_w > 24) {
            char fitted_loc[160];
            decision_fit_ellipsis(app, FONT_MONO_ID, loc_buf, (F32)loc_draw_w, fitted_loc, (int)sizeof(fitted_loc));
            F32 actual_loc_w = decision_text_width(app, fitted_loc, 1);
            int loc_x = bounds.x + bounds.w - (int)actual_loc_w - 10;
            mu_Rect loc_clip = mu_rect(loc_x - 2, cy + 6, (int)actual_loc_w + 6, 22);
            mu_Color loc_col = item->status == PROJECT_DECISION_REJECTED ? (mu_Color){244, 152, 148, 255}
                             : item->status == PROJECT_DECISION_EXPLAIN ? (mu_Color){142, 198, 250, 255}
                             : item->status == PROJECT_DECISION_LOCKED ? (mu_Color){142, 224, 174, 255}
                             : DIM_FG;
            app_text(app, (F32)loc_x, (F32)(cy + 10), loc_clip, loc_col, UI_MONO, "%s", fitted_loc);
        }

        /* Row 2: concise detail or saved directive/question note (clean ellipsis). */
        int detail_w = Max(40, bounds.w - (left_x - bounds.x) - 12);
        mu_Rect detail_clip = mu_rect(left_x, cy + 30, detail_w, 20);
        if (item->note[0] && !is_editing) {
            char note_line[160];
            StrBuf nlb = sb_from_buf(note_line, sizeof(note_line));
            sb_cstr(&nlb, item->status == PROJECT_DECISION_EXPLAIN ? "Question: " : "Directive: ");
            sb_cstr(&nlb, item->note);
            char fitted_note[160];
            decision_fit_ellipsis(app, 0, note_line, (F32)detail_w, fitted_note, (int)sizeof(fitted_note));
            mu_Color note_col = item->status == PROJECT_DECISION_REJECTED
                              ? (mu_Color){248, 198, 134, 255}
                              : item->status == PROJECT_DECISION_EXPLAIN
                              ? (mu_Color){154, 208, 252, 255}
                              : (mu_Color){156, 216, 178, 255};
            app_text(app, (F32)left_x, (F32)(cy + 32), detail_clip,
                     note_col, 0, "%s", fitted_note);
        } else if (item->detail[0]) {
            char fitted_detail[160];
            decision_fit_ellipsis(app, FONT_MONO_ID, item->detail, (F32)detail_w, fitted_detail, (int)sizeof(fitted_detail));
            app_text(app, (F32)left_x, (F32)(cy + 32), detail_clip,
                     dimmed ? DIM_FG : MUTED_FG, UI_MONO, "%s", fitted_detail);
        }

        /* Row 3: inline note editor OR action buttons OR subtle hint when idle. */
        if (is_editing) {
            int input_x = left_x;
            int input_w = Max(60, bounds.w - (left_x - bounds.x) - 132);
            mu_Rect in_clip = mu_rect(input_x + 6, cy + 52, Max(20, input_w - 12), 22);
            const char *note_str = ctx->edit_note ? ctx->edit_note : "";
            if (*note_str) {
                app_text(app, (F32)(input_x + 6), (F32)(cy + 56), in_clip, LIGHT_FG, 0, "%s", note_str);
            } else {
                const char *placeholder = (ctx->edit_mode == DEC_EDIT_EXPLAIN)
                    ? "Type question for agent (Enter to save)\xe2\x80\xa6"
                    : "Type steering directive for agent (Enter to save)\xe2\x80\xa6";
                app_text(app, (F32)(input_x + 6), (F32)(cy + 56), in_clip, DIM_FG, 0, "%s", placeholder);
            }
            DecisionCardButton buttons[7];
            int btn_count = decision_card_buttons(bounds.x, cy, bounds.w, item, 1, buttons);
            for (int b = 0; b < btn_count; ++b) {
                mu_Rect bclip = mu_rect(buttons[b].x, buttons[b].y, buttons[b].w, buttons[b].h);
                app_text(app, (F32)(buttons[b].x + 7), (F32)(buttons[b].y + 4), bclip,
                         LIGHT_FG, 0, "%s", buttons[b].label);
            }
        } else if (show_buttons) {
            DecisionCardButton buttons[7];
            int btn_count = decision_card_buttons(bounds.x, cy, bounds.w, item, 0, buttons);
            for (int b = 0; b < btn_count; ++b) {
                mu_Rect bclip = mu_rect(buttons[b].x, buttons[b].y, buttons[b].w, buttons[b].h);
                int hot = is_hovered && ctx->hovered_action == buttons[b].action_id;
                U32 bflags = (buttons[b].action_id == DEC_ACT_ACCEPT) ? UI_BOLD : 0;
                app_text(app, (F32)(buttons[b].x + 7), (F32)(buttons[b].y + 4), bclip,
                         hot ? (mu_Color){255, 255, 255, 255} : (mu_Color){240, 245, 252, 255},
                         bflags, "%s", buttons[b].label);
            }
        } else if (item->note[0] && item->detail[0]) {
            mu_Rect sub_clip = mu_rect(left_x, cy + 54, detail_w, 18);
            app_text(app, (F32)left_x, (F32)(cy + 55), sub_clip, DIM_FG, UI_MONO, "%s", item->detail);
        }
    }
    prof_end();
}

static int decision_count_mask(U64 mask) {
    int count = 0;
    while (mask) {
        count += (int)(mask & 1ULL);
        mask >>= 1;
    }
    return count;
}

static U64 decision_visible_pending_mask(const DecisionDataSource *source, const DecisionFilterResult *filtered) {
    U64 mask = 0;
    if (!source || !source->items || !filtered) return 0;
    for (int row = 0; row < filtered->count; ++row) {
        int item_index = filtered->indices[row];
        if (item_index >= 0 && item_index < source->count &&
            source->items[item_index].status == PROJECT_DECISION_PENDING) {
            mask |= (1ULL << (U32)item_index);
        }
    }
    return mask;
}

static PaneHeaderAction decision_view_pane(App *app, AppState *state, const ProjectAPI *api,
                                           int pane_index, int pane_x, int pane_y,
                                           int width, int height, int hovered, int locked) {
    const ProjectView *view = api->view;
    int draw_slot = Clamp(0, pane_index, PANE_MAX - 1);
    DecisionDataSource *source = &g_dec_source[draw_slot];
    decision_resolve_source(app, view, source);

    if (state->decision_copied_flash > 0) state->decision_copied_flash--;
    if (!state->decision_scope_synced && view->decision_revision > 0) {
        state->decision_scope_ui = Clamp(0, view->decision_scope, PROJECT_DECISION_SCOPE_COUNT - 1);
        state->decision_scope_synced = 1;
    }

    int committed_scope = Clamp(0, state->decision_scope_ui, PROJECT_DECISION_SCOPE_COUNT - 1);
    S32 live_scope = committed_scope;
    S32 live_filter = Clamp(0, state->decision_filter, DEC_FILTER_COUNT - 1);

    /* Mask out any selection bits beyond current source->count. */
    int total_items = Clamp(0, source->count, PROJECT_DECISIONS_MAX);
    U64 valid_mask = total_items >= 64 ? ~0ULL : ((1ULL << (U32)total_items) - 1ULL);
    state->decision_sel_mask &= valid_mask;

    /* Pre-compute filtered list so header Accept All knows visible pending count. */
    DecisionFilterResult filtered;
    decision_build_filtered(source, Clamp(0, state->decision_preview_filter, DEC_FILTER_COUNT - 1), &filtered);
    U64 pending_vis_mask = decision_visible_pending_mask(source, &filtered);
    int pending_vis_count = decision_count_mask(pending_vis_mask);
    int feedback_count = source->rejected_count + source->explain_count;

    /* Responsive header layout budgeting. */
    int inline_splits = pane_show_inline_splits(width);
    int filter_w = width >= 540 ? 104 : 82;
    int scope_w = width >= 540 ? 128 : 96;
    int accept_all_w = 88;
    int copy_w = 78;
    int cp_w = 78;
    int ref_w = 60;
    int full_mid = filter_w + 4 + scope_w + 4 + accept_all_w + 4 + copy_w + 4 + cp_w + 4 + ref_w;
    int compact_mid = filter_w + 4 + scope_w;
    int show_actions = inline_splits && (pane_middle_budget(state, width, 0) >= full_mid);
    int show_scope = pane_middle_budget(state, width, !show_actions) >= compact_mid;
    int has_view_overflow = !show_actions || !show_scope;

    pane_header_begin(app, state, pane_index, width, locked);
    char key[64];

    pane_make_key(key, pane_index, "dec_filt");
    UIWidget *fdd = ui_dropdown(app, key, &state->decision_filter, &live_filter,
                                DECISION_FILTER_LABELS, DEC_FILTER_COUNT);
    style(fdd, filter_w, 24, 6, EDGE_BG);
    fdd->tooltip = "Filter decision cards\nHover options for live preview";
    if (locked) fdd->flags |= UI_DISABLED;
    state->decision_preview_filter = Clamp(0, live_filter, DEC_FILTER_COUNT - 1);

    if (show_scope) {
        pane_make_key(key, pane_index, "dec_scope");
        UIWidget *sdd = ui_dropdown(app, key, &state->decision_scope_ui, &live_scope,
                                    DECISION_SCOPE_LABELS, PROJECT_DECISION_SCOPE_COUNT);
        style(sdd, scope_w, 24, 6, EDGE_BG);
        sdd->tooltip = "Git range scanned for decisions\nHover options for live preview";
        if (locked) sdd->flags |= UI_DISABLED;
    }

    int trigger_accept_all = 0;
    int trigger_copy = 0;
    int trigger_checkpoint = 0;
    int trigger_refresh = 0;

    if (show_actions) {
        pane_make_key(key, pane_index, "dec_acc_all");
        char aa_label[32];
        StrBuf aab = sb_from_buf(aa_label, sizeof(aa_label));
        sb_cstr(&aab, "Accept all");
        if (pending_vis_count > 0) {
            sb_cstr(&aab, " (");
            sb_u64(&aab, (U64)(U32)pending_vis_count);
            sb_char(&aab, ')');
        }
        UIWidget *aa_btn = ui_button(app, key, "%s", aa_label);
        aa_btn->tooltip = "Accept all pending cards matching the current filter";
        trigger_accept_all = action(app, aa_btn, accept_all_w, 0, locked || pending_vis_count <= 0);

        pane_make_key(key, pane_index, "dec_copy");
        char copy_label[32];
        StrBuf cb = sb_from_buf(copy_label, sizeof(copy_label));
        if (state->decision_copied_flash > 0) {
            sb_cstr(&cb, "Copied!");
        } else if (feedback_count > 0) {
            sb_cstr(&cb, "Copy (");
            sb_u64(&cb, (U64)(U32)feedback_count);
            sb_char(&cb, ')');
        } else {
            sb_cstr(&cb, "Copy");
        }
        UIWidget *copy_btn = ui_button(app, key, "%s", copy_label);
        copy_btn->tooltip = feedback_count > 0
            ? "Copy all Redirects and Explain questions as a compact agent prompt"
            : "Redirect or mark Explain on at least one card to export a prompt";
        trigger_copy = action(app, copy_btn, copy_w, state->decision_copied_flash > 0,
                              locked || feedback_count <= 0);

        pane_make_key(key, pane_index, "dec_cp");
        UIWidget *cp_btn = ui_button(app, key, "Checkpoint");
        ui_tooltip(app, cp_btn,
                   view->decision_checkpoint[0]
                       ? "Mark current HEAD as reviewed checkpoint\nCurrent checkpoint: %s"
                       : "Mark current HEAD as reviewed checkpoint for 'Since checkpoint' scope",
                   view->decision_checkpoint);
        trigger_checkpoint = action(app, cp_btn, cp_w, 0, locked || !view->decision_head[0]);

        pane_make_key(key, pane_index, "dec_ref");
        UIWidget *ref_btn = ui_button(app, key, "Refresh");
        ref_btn->tooltip = "Re-scan Git diffs and .managerc_decisions";
        trigger_refresh = action(app, ref_btn, ref_w, 0, locked);
    }

    UIWidget *spacer = ui_label(app, "dec_pad", "");
    style(spacer, 0, 24, 0, CHROME_BG);
    spacer->flags &= ~UI_DRAW_BACKGROUND;

    PaneHeaderAction header_action = pane_header_end(app, state, pane_index, width, locked, has_view_overflow);

    if (header_action.overflow_open) {
        int extra_rows = (show_actions ? 0 : 4) + (show_scope ? 0 : 1);
        PaneOverflowMenu ov = pane_overflow_begin(app, pane_index, pane_x, pane_y, width, extra_rows + 2);
        if (!show_scope) {
            int next_scope = (committed_scope + 1) % PROJECT_DECISION_SCOPE_COUNT;
            char slabel[48];
            StrBuf sb = sb_from_buf(slabel, sizeof(slabel));
            sb_cstr(&sb, "Scope: ");
            sb_cstr(&sb, DECISION_SCOPE_LABELS[committed_scope]);
            if (pane_overflow_item(app, &ov, "scope_cycle", slabel, 0, 0)) {
                state->decision_scope_ui = next_scope;
                live_scope = next_scope;
                g_pane_overflow_open = -1;
            }
        }
        if (!show_actions) {
            if (pane_overflow_item(app, &ov, "acc_all", "Accept All Visible Pending",
                                   0, pending_vis_count <= 0)) {
                trigger_accept_all = 1;
                g_pane_overflow_open = -1;
            }
            if (pane_overflow_item(app, &ov, "copy", "Copy Redirects & Questions",
                                   0, feedback_count <= 0)) {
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

    /* Rebuild filtered list if live preview filter changed during header draw. */
    decision_build_filtered(source, state->decision_preview_filter, &filtered);
    pending_vis_mask = decision_visible_pending_mask(source, &filtered);
    pending_vis_count = decision_count_mask(pending_vis_mask);

    /* Handle live-preview & committed scope transitions + header actions cleanly. */
    if (!locked) {
        int new_committed = Clamp(0, state->decision_scope_ui, PROJECT_DECISION_SCOPE_COUNT - 1);
        int preview_scope = Clamp(0, live_scope, PROJECT_DECISION_SCOPE_COUNT - 1);
        if (new_committed != committed_scope) {
            g_dec_live_scope_sent = new_committed;
            state->decision_sel_mask = 0;
            decision_send_scope(api, new_committed, 0);
        } else if (preview_scope != new_committed) {
            if (g_dec_live_scope_sent != preview_scope) {
                g_dec_live_scope_sent = preview_scope;
                decision_send_scope(api, preview_scope, 1);
            }
        } else if (g_dec_live_scope_sent >= 0 && g_dec_live_scope_sent != new_committed) {
            g_dec_live_scope_sent = new_committed;
            decision_send_scope(api, new_committed, 1);
        }
        if (trigger_accept_all && pending_vis_mask) {
            decision_send_batch(api, source, pending_vis_mask, "accept", "");
            state->decision_sel_mask &= ~pending_vis_mask;
            state->decision_editing = 0;
        }
        if (trigger_copy) decision_copy_redirects(app, state, source);
        if (trigger_checkpoint && api->request) api->request("decision-checkpoint");
        if (trigger_refresh && api->request) api->request("decision-refresh");
    }

    /* 2. Fixed-height 30px band: swaps cleanly in-place between Tufte summary
     * and bulk triage bar when 2+ cards are multi-selected so cards never shift. */
    int selected_count = decision_count_mask(state->decision_sel_mask);
    if (selected_count >= 2) {
        pane_make_key(key, pane_index, "dec_bulk");
        UIWidget *bulk = ui_row(app, key);
        style(bulk, 0, DEC_SUMMARY_H, 3, (mu_Color){28, 38, 54, 255});
        bulk->gap = 4;
        ui_begin(app, bulk);

        pane_make_key(key, pane_index, "dec_bsel");
        UIWidget *lbl = ui_label(app, key, " %d sel", selected_count);
        lbl->width = ui_text_size();
        lbl->height = ui_px(24);
        lbl->padding = 4;
        lbl->flags |= UI_BOLD;
        lbl->color = (mu_Color){166, 210, 252, 255};

        pane_make_key(key, pane_index, "dec_bacc");
        UIWidget *b_acc = ui_button(app, key, "Accept");
        b_acc->tooltip = "Accept all selected cards (A)";
        if (action(app, b_acc, 62, 1, locked)) {
            decision_send_batch(api, source, state->decision_sel_mask, "accept", "");
            state->decision_sel_mask = 0;
            state->decision_selected = -1;
            state->decision_anchor = -1;
            state->decision_editing = 0;
        }

        pane_make_key(key, pane_index, "dec_blck");
        UIWidget *b_lck = ui_button(app, key, "Lock");
        b_lck->tooltip = "Lock all selected cards into .managerc_contracts (L)";
        if (action(app, b_lck, 50, 0, locked)) {
            decision_send_batch(api, source, state->decision_sel_mask, "lock", "");
            state->decision_sel_mask = 0;
            state->decision_selected = -1;
            state->decision_anchor = -1;
            state->decision_editing = 0;
        }

        pane_make_key(key, pane_index, "dec_bexp");
        UIWidget *b_exp = ui_button(app, key, "Explain");
        b_exp->tooltip = "Ask the agent to explain all selected cards (E)";
        if (action(app, b_exp, 66, 0, locked)) {
            decision_send_batch(api, source, state->decision_sel_mask, "explain", "");
            state->decision_sel_mask = 0;
            state->decision_selected = -1;
            state->decision_anchor = -1;
            state->decision_editing = 0;
        }

        if (width >= 350) {
            pane_make_key(key, pane_index, "dec_bred");
            UIWidget *b_red = ui_button(app, key, "Redirect");
            b_red->tooltip = "Redirect all selected cards with one shared note (R)";
            if (action(app, b_red, 70, 0, locked) && filtered.count > 0 && source->items) {
                int target_row = state->decision_selected >= 0 ? Clamp(0, state->decision_selected, filtered.count - 1) : 0;
                const ProjectDecision *anchor_item = &source->items[filtered.indices[target_row]];
                decision_begin_edit_note(state, anchor_item, DEC_EDIT_REDIRECT);
            }
        }
        if (width >= 420) {
            pane_make_key(key, pane_index, "dec_brst");
            UIWidget *b_rst = ui_button(app, key, "Reset");
            b_rst->tooltip = "Reset all selected cards back to Pending (U)";
            if (action(app, b_rst, 54, 0, locked)) {
                decision_send_batch(api, source, state->decision_sel_mask, "reset", "");
                state->decision_sel_mask = 0;
                state->decision_selected = -1;
                state->decision_anchor = -1;
                state->decision_editing = 0;
            }
        }
        pane_make_key(key, pane_index, "dec_bclr");
        UIWidget *b_clr = ui_button(app, key, "\xc3\x97");
        b_clr->tooltip = "Clear multi-selection (Esc)";
        if (action(app, b_clr, 24, 0, locked)) {
            state->decision_sel_mask = 0;
            state->decision_selected = -1;
            state->decision_anchor = -1;
        }
        ui_end(app);
    } else {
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
    }

    /* 3. Filtered card list + scrollbar + Win32 selection interaction. */
    if (filtered.count > 0) {
        if (state->decision_selected >= filtered.count) state->decision_selected = filtered.count - 1;
        if (state->decision_selected < -1) state->decision_selected = -1;
        if (state->decision_anchor >= filtered.count) state->decision_anchor = filtered.count - 1;
        if (state->decision_anchor < -1) state->decision_anchor = -1;
    } else {
        state->decision_selected = -1;
        state->decision_anchor = -1;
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
    if (!locked && g_pane_overflow_open < 0 && !in_pane &&
        mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT)) {
        state->decision_sel_mask = 0;
        state->decision_selected = -1;
        state->decision_anchor = -1;
        state->decision_editing = 0;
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
        int rel_y = mouse_y - body_top;
        int candidate_row = first_card + rel_y / DEC_CARD_H;
        if (candidate_row >= 0 && candidate_row < filtered.count && source->items) {
            hovered_row = candidate_row;
            int card_y = body_top + (candidate_row - first_card) * DEC_CARD_H;
            const ProjectDecision *item = &source->items[filtered.indices[candidate_row]];
            int is_editing = (state->decision_editing && item->fingerprint == state->decision_edit_fp);
            DecisionCardButton buttons[7];
            int btn_count = decision_card_buttons(pane_x, card_y, content_w, item, is_editing, buttons);
            for (int b = 0; b < btn_count; ++b) {
                if (mouse_x >= buttons[b].x && mouse_x < buttons[b].x + buttons[b].w &&
                    mouse_y >= buttons[b].y && mouse_y < buttons[b].y + buttons[b].h) {
                    hovered_action = buttons[b].action_id;
                    hovered_tooltip = buttons[b].tooltip;
                    break;
                }
            }
        }
    }

    /* Inline note keyboard editing (for Redirect or Explain question). */
    if (!locked && state->decision_editing) {
        ModalLineEdit edit = {
            .buffer = (char *)state->decision_note,
            .capacity = (int)sizeof(state->decision_note),
            .cursor = &state->decision_note_cursor,
            .select_all = &state->decision_note_sel_all,
            .record_undo = 0,
            .skip_text_input = 0,
            .allow_copy = 1,
            .word_break_on_space = 1,
        };
        modal_edit_line(app, &edit);
        if (pressed(app, KEY_ESCAPE)) {
            state->decision_editing = 0;
        } else if (pressed(app, KEY_ENTER)) {
            const char *verb = (state->decision_edit_mode == DEC_EDIT_EXPLAIN) ? "explain" : "reject";
            if (decision_count_mask(state->decision_sel_mask) >= 2) {
                decision_send_batch(api, source, state->decision_sel_mask, verb, (const char *)state->decision_note);
                state->decision_sel_mask = 0;
            } else {
                decision_send_triage(api, state->decision_edit_fp, verb, (const char *)state->decision_note);
            }
            state->decision_editing = 0;
        }
    } else if (!locked && state->active_pane == pane_index && !state->source_focus && filtered.count > 0) {
        int ctrl = key_is_held(&app->input, KEY_CTRL);
        int shift = key_is_held(&app->input, KEY_SHIFT);
        int moved = 0;
        if (pressed(app, KEY_DOWN) || (!ctrl && pressed(app, 'j'))) {
            state->decision_selected = state->decision_selected < 0
                ? 0 : Min(filtered.count - 1, state->decision_selected + 1);
            moved = 1;
        } else if (pressed(app, KEY_UP) || (!ctrl && pressed(app, 'k'))) {
            state->decision_selected = state->decision_selected < 0
                ? filtered.count - 1 : Max(0, state->decision_selected - 1);
            moved = 1;
        }
        if (moved) {
            if (shift) {
                if (state->decision_anchor < 0) state->decision_anchor = state->decision_selected;
                int lo = Min(state->decision_anchor, state->decision_selected);
                int hi = Max(state->decision_anchor, state->decision_selected);
                U64 range_mask = ctrl ? state->decision_sel_mask : 0ULL;
                for (int row = lo; row <= hi; ++row) {
                    range_mask |= (1ULL << (U32)filtered.indices[row]);
                }
                state->decision_sel_mask = range_mask;
            } else if (!ctrl) {
                state->decision_anchor = state->decision_selected;
                state->decision_sel_mask = (1ULL << (U32)filtered.indices[state->decision_selected]);
            }
            int visible_cards = Max(1, viewport_h / DEC_CARD_H);
            if (state->decision_selected < first_card) {
                first_card = state->decision_selected;
            } else if (state->decision_selected >= first_card + visible_cards) {
                first_card = state->decision_selected - visible_cards + 1;
            }
            state->pane_scroll[pane_index] = Clamp(0, first_card, max_row);
        }

        int active_row = state->decision_selected >= 0 ? state->decision_selected : 0;
        int sel_idx = filtered.indices[active_row];
        const ProjectDecision *sel_item = &source->items[sel_idx];
        if (ctrl && key_went_down(&app->input, 'a')) {
            U64 all_vis = 0;
            for (int row = 0; row < filtered.count; ++row) {
                all_vis |= (1ULL << (U32)filtered.indices[row]);
            }
            state->decision_sel_mask = all_vis;
            if (state->decision_selected < 0) {
                state->decision_selected = 0;
                state->decision_anchor = 0;
            }
        } else if (key_went_down(&app->input, KEY_SPACE)) {
            /* Ctrl+Space (or Space) toggles focused item in classic Windows list style. */
            if (state->decision_selected < 0) state->decision_selected = 0;
            int tog_idx = filtered.indices[state->decision_selected];
            state->decision_sel_mask ^= (1ULL << (U32)tog_idx);
            state->decision_anchor = state->decision_selected;
        } else if (!ctrl) {
            if (key_went_down(&app->input, KEY_ESCAPE) &&
                (state->decision_sel_mask || state->decision_selected >= 0)) {
                state->decision_sel_mask = 0;
                state->decision_selected = -1;
                state->decision_anchor = -1;
            } else if (key_went_down(&app->input, 'a')) {
                if (decision_count_mask(state->decision_sel_mask) >= 2) {
                    decision_send_batch(api, source, state->decision_sel_mask, "accept", "");
                    state->decision_sel_mask = 0;
                } else {
                    decision_send_triage(api, sel_item->fingerprint, "accept", "");
                    state->decision_sel_mask = 0;
                }
            } else if (key_went_down(&app->input, 'l')) {
                if (decision_count_mask(state->decision_sel_mask) >= 2) {
                    decision_send_batch(api, source, state->decision_sel_mask, "lock", "");
                    state->decision_sel_mask = 0;
                } else {
                    decision_send_triage(api, sel_item->fingerprint, "lock", sel_item->note);
                    state->decision_sel_mask = 0;
                }
            } else if (key_went_down(&app->input, 'e')) {
                if (shift) {
                    decision_begin_edit_note(state, sel_item, DEC_EDIT_EXPLAIN);
                } else if (decision_count_mask(state->decision_sel_mask) >= 2) {
                    decision_send_batch(api, source, state->decision_sel_mask, "explain", "");
                    state->decision_sel_mask = 0;
                } else if (sel_item->status == PROJECT_DECISION_EXPLAIN) {
                    decision_begin_edit_note(state, sel_item, DEC_EDIT_EXPLAIN);
                } else {
                    decision_send_triage(api, sel_item->fingerprint, "explain", "");
                    state->decision_sel_mask = 0;
                }
            } else if (key_went_down(&app->input, 'r')) {
                decision_begin_edit_note(state, sel_item, DEC_EDIT_REDIRECT);
            } else if (key_went_down(&app->input, 'u')) {
                if (decision_count_mask(state->decision_sel_mask) >= 2) {
                    decision_send_batch(api, source, state->decision_sel_mask, "reset", "");
                    state->decision_sel_mask = 0;
                } else {
                    decision_send_triage(api, sel_item->fingerprint, "reset", "");
                    state->decision_sel_mask = 0;
                }
            } else if (key_went_down(&app->input, KEY_ENTER)) {
                decision_peek(app, state, api, sel_item);
            }
        }
    }

    g_dec_draw[draw_slot] = (DecisionDrawContext){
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
        MemoryCopy(g_dec_draw[draw_slot].filtered, filtered.indices,
                   (U64)filtered.count * sizeof(int));
    }

    int thumb_size = max_px > 0 ? Min(viewport_h, Max(28, (int)((F32)viewport_h * viewport_h / (F32)Max(1, total_px)))) : viewport_h;
    int travel = viewport_h - thumb_size;
    int pos_px = first_card * DEC_CARD_H;
    Thumb thumb = {
        max_px > 0 ? (int)((F32)travel * Clamp(0.0f, (F32)pos_px, (F32)max_px) / (F32)max_px + 0.5f) : 0,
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
    canvas->custom_draw = decision_custom_draw;
    canvas->draw_data = &g_dec_draw[draw_slot];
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

    /* Classic Win32 list selection + click empty space to deselect + inline card buttons. */
    if (ui_signal(app, canvas).hovered &&
        mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT)) {
        if (hovered_row < 0 || hovered_row >= filtered.count || !source->items) {
            state->decision_sel_mask = 0;
            state->decision_selected = -1;
            state->decision_anchor = -1;
            state->decision_editing = 0;
        } else {
            int item_index = filtered.indices[hovered_row];
            const ProjectDecision *item = &source->items[item_index];
            int ctrl = key_is_held(&app->input, KEY_CTRL);
            int shift = key_is_held(&app->input, KEY_SHIFT);

            if (hovered_action == DEC_ACT_NONE && shift) {
                if (state->decision_anchor < 0) {
                    state->decision_anchor = state->decision_selected >= 0 ? state->decision_selected : hovered_row;
                }
                int lo = Min(state->decision_anchor, hovered_row);
                int hi = Max(state->decision_anchor, hovered_row);
                U64 range_mask = ctrl ? state->decision_sel_mask : 0ULL;
                for (int row = lo; row <= hi; ++row) {
                    range_mask |= (1ULL << (U32)filtered.indices[row]);
                }
                state->decision_sel_mask = range_mask;
                state->decision_selected = hovered_row;
            } else if (hovered_action == DEC_ACT_NONE && ctrl) {
                state->decision_sel_mask ^= (1ULL << (U32)item_index);
                state->decision_selected = hovered_row;
                state->decision_anchor = hovered_row;
            } else if (hovered_action == DEC_ACT_ACCEPT) {
                state->decision_selected = hovered_row;
                state->decision_editing = 0;
                decision_send_triage(api, item->fingerprint, "accept", "");
                state->decision_sel_mask &= ~(1ULL << (U32)item_index);
            } else if (hovered_action == DEC_ACT_LOCK) {
                state->decision_selected = hovered_row;
                state->decision_editing = 0;
                decision_send_triage(api, item->fingerprint, "lock", item->note);
                state->decision_sel_mask &= ~(1ULL << (U32)item_index);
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
                    state->decision_sel_mask &= ~(1ULL << (U32)item_index);
                }
            } else if (hovered_action == DEC_ACT_PEEK) {
                state->decision_selected = hovered_row;
                state->decision_editing = 0;
                decision_peek(app, state, api, item);
            } else if (hovered_action == DEC_ACT_RESET) {
                state->decision_selected = hovered_row;
                state->decision_editing = 0;
                decision_send_triage(api, item->fingerprint, "reset", "");
                state->decision_sel_mask &= ~(1ULL << (U32)item_index);
            } else if (hovered_action == DEC_ACT_SAVE_NOTE) {
                const char *verb = (state->decision_edit_mode == DEC_EDIT_EXPLAIN) ? "explain" : "reject";
                if (decision_count_mask(state->decision_sel_mask) >= 2) {
                    decision_send_batch(api, source, state->decision_sel_mask, verb, (const char *)state->decision_note);
                    state->decision_sel_mask = 0;
                } else {
                    decision_send_triage(api, state->decision_edit_fp, verb, (const char *)state->decision_note);
                }
                state->decision_editing = 0;
            } else if (hovered_action == DEC_ACT_CANCEL_NOTE) {
                state->decision_editing = 0;
            } else {
                state->decision_selected = hovered_row;
                state->decision_anchor = hovered_row;
                state->decision_sel_mask = (1ULL << (U32)item_index);
                if (state->decision_editing && item->fingerprint != state->decision_edit_fp) {
                    state->decision_editing = 0;
                }
            }
        }
    }

    return header_action;
}

#endif
