typedef struct {
    const char *data;
    int len, line, column, spaces;
} SourceCursor;

/* A tab can straddle the wrap. Keep its remaining cells in the cursor. */
static int source_row(SourceCursor *s, int columns, char *out, int *remaining) {
    int n = 0, start = s->column;
    while (s->column - start < columns && n < 280 && (s->len || s->spaces)) {
        if (!s->spaces && s->len >= 2 && s->data[0] == '\r' && s->data[1] == '\n') {
            ++s->data;
            --s->len;
        }
        if (remaining) remaining[s->column-start] = s->len + !!s->spaces;
        if (!s->spaces && *s->data == '\n') break;
        if (remaining) remaining[s->column-start] = s->len + !!s->spaces;
        if (!s->spaces && *s->data == '\t') {
            s->spaces = 4 - s->column % 4;
            ++s->data;
            --s->len;
        }
        if (s->spaces) {
            --s->spaces;
            if (out) out[n] = ' ';
            ++n;
        } else {
            unsigned char c = (unsigned char)*s->data++;
            --s->len;
            if (out) out[n] = c < 32 || c == 127 ? ' ' : (char)c;
            ++n;
            /* Don't wrap in the middle of a UTF-8 character. */
            int extra = c >= 240 ? 3 : c >= 224 ? 2 : c >= 192;
            while (extra-- && s->len && (*s->data & 192) == 128) {
                if (out) out[n] = *s->data;
                ++n;
                ++s->data;
                --s->len;
            }
        }
        ++s->column;
        if (!s->spaces && s->len >= 2 && s->data[0] == '\r' && s->data[1] == '\n') {
            ++s->data;
            --s->len;
        }
    }
    int cells = s->column-start;
    if (remaining) remaining[cells] = s->len;
    if (!s->spaces && s->len && *s->data == '\n') {
        ++s->data;
        --s->len;
        ++s->line;
        s->column = 0;
    }
    if (out) out[n] = 0;
    return cells;
}

/* Content-addressed logical line index (raddbg TXT_TextInfo pattern):
   - Stage 1 (on revision/file change only): scan bytes once into logical lines
     recording byte offset, expanded column width, and ASCII flag.
   - Stage 2 (on wrap-width change during split drag): sum O(lines) integer
     wrap counts into g_line_prefix[], never re-scanning the source bytes. */
enum {
    Header = 32,
    Pitch = 20,
    MaxCols = 240,
    MaxLines = 65536,
    SourceGutterPadLeft = 6,
    SourceGutterPadRight = 8,
    SourceTextPad = 14,
    SourceTextPadNoGutter = 10,
    SourceTopPad = 6,
};

typedef struct {
    u64 revision;
    const char *text;
    int length;
    int wrap;
    int line_count;
    int total_rows;
    int capped;
    u32 lru_tick;
    int line_off[MaxLines + 1];
    int line_cols[MaxLines];
    u8  line_ascii[MaxLines];
    int line_prefix[MaxLines + 1];
} SourceIndex;

static SourceIndex g_src_slots[DOC_CACHE_SLOTS];
static SourceIndex *g_src_cur = &g_src_slots[0];
static u32 g_src_slot_clock;

static SourceIndex *source_acquire_slot(const char *src_text, int len, u64 rev) {
    int match = -1;
    for (int i = 0; i < DOC_CACHE_SLOTS; ++i) {
        if (g_src_slots[i].text == src_text && g_src_slots[i].revision == rev && g_src_slots[i].length == len) {
            match = i;
            break;
        }
    }
    if (match < 0) {
        u32 best = 0xffffffffu;
        match = 0;
        for (int i = 0; i < DOC_CACHE_SLOTS; ++i) {
            if (!g_src_slots[i].text) {
                match = i;
                break;
            }
            if (g_src_slots[i].lru_tick < best) {
                best = g_src_slots[i].lru_tick;
                match = i;
            }
        }
    }
    g_src_slots[match].lru_tick = ++g_src_slot_clock;
    g_src_cur = &g_src_slots[match];
    return g_src_cur;
}

static void source_build_lines(SourceIndex *idx, const char *src_text, int len) {
    idx->line_count = fastc_index_lines(src_text, (i32)len,
                                        idx->line_off, idx->line_cols,
                                        idx->line_ascii, MaxLines, &idx->capped);
}

static int source_index_buf(SourceIndex *idx, const char *src_text, int len, u64 rev, int columns) {
    int data_dirty = (idx->text != src_text || idx->revision != rev || idx->length != len);
    if (data_dirty) {
        idx->text = src_text;
        idx->revision = rev;
        idx->length = len;
        idx->wrap = -1;
        source_build_lines(idx, src_text, len);
    }
    if (idx->wrap != columns) {
        idx->wrap = columns;
        idx->total_rows = fastc_wrap_prefix(src_text, idx->line_off, idx->line_cols,
                                            idx->line_ascii, idx->line_count,
                                            columns, idx->line_prefix);
    }
    return idx->total_rows;
}

static SourceCursor source_seek_idx(const SourceIndex *idx, int row, int columns) {
    const char *src = idx ? idx->text : NULL;
    int len = idx ? idx->length : 0;
    int nlines = idx ? idx->line_count : 0;
    if (!src || nlines <= 0 || row <= 0)
        return (SourceCursor){ src ? src : "", len, 1, 0, 0 };
    if (row >= idx->total_rows)
        return (SourceCursor){ src + len, 0, nlines + 1, 0, 0 };
    /* Binary search logical line whose visual row span contains `row`. */
    int lo = 0, hi = nlines - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) >> 1;
        if (idx->line_prefix[mid] <= row) lo = mid;
        else hi = mid - 1;
    }
    int off = idx->line_off[lo];
    SourceCursor s = { src + off, len - off, lo + 1, 0, 0 };
    int skip = row - idx->line_prefix[lo];
    for (int i = 0; i < skip; ++i) source_row(&s, columns, 0, 0);
    return s;
}

static int source_line_for_row(const SourceIndex *idx, int row) {
    int nlines = idx ? idx->line_count : 0;
    if (nlines <= 0 || row <= 0) return 1;
    if (row >= idx->total_rows) return nlines;
    int lo = 0, hi = nlines - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) >> 1;
        if (idx->line_prefix[mid] <= row) lo = mid;
        else hi = mid - 1;
    }
    return lo + 1;
}

static int source_count_digits(int value) {
    int digits = 1;
    for (int v = Max(1, value); v >= 10; v /= 10) ++digits;
    return digits;
}

static void source_compute_geometry(int width, float cell, int digits,
                                    int *out_gutter, int *out_text_pad, int *out_columns) {
    int cell_px = Max(6, (int)(cell + 0.99f));
    int gutter = SourceGutterPadLeft + digits * cell_px + SourceGutterPadRight;
    int text_pad = SourceTextPad;
    if (width < gutter + text_pad + 50 + Bar) {
        gutter = 0;
        text_pad = SourceTextPadNoGutter;
    }
    int usable_w = Max(1, width - gutter - text_pad - Bar - 8);
    *out_gutter = gutter;
    *out_text_pad = text_pad;
    *out_columns = Clamp(1, (int)((float)usable_w / Max(4.0f, cell)), MaxCols);
}

static int source_row_for_byte(const SourceIndex *idx, int byte_off, int columns) {
    const char *src = idx ? idx->text : NULL;
    int nlines = idx ? idx->line_count : 0;
    if (!src || nlines <= 0 || byte_off <= 0) return 0;
    int lo = 0, hi = nlines - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) >> 1;
        if (idx->line_off[mid] <= byte_off) lo = mid;
        else hi = mid - 1;
    }
    int off = idx->line_off[lo];
    SourceCursor s = { src + off, idx->length - off, lo + 1, 0, 0 };
    int row = idx->line_prefix[lo];
    int limit = idx->line_prefix[lo + 1];
    while (row < limit) {
        source_row(&s, columns, 0, 0);
        if (s.data > src + byte_off) break;
        ++row;
    }
    return row;
}

static int find_bar(App *app, AppState *st, const ProjectView *v, int width, int columns, int rows) {
    char *q = (char *)st->query;
    int n = (int)cstring8_length(q), len = rows ? (int)v->length : 0;
    int ctrl = key_is_held(&app->input, KEY_CTRL);
    if (!st->modal && st->source_focus) {
        if (ctrl && pressed(app, 'a')) st->find_all = 1;
        int bytes = (int)Min(app->input.text_len, (u32)HOST_TEXT_INPUT_MAX);
        int erase = pressed(app, KEY_BACKSPACE);
        if (bytes || (erase && n)) {
            undo_push(app, q, sizeof(st->query));
            if (st->find_all) n = 0;
            else if (erase) n = modal_utf8_step(q, n,-1);
            st->find_all = 0;
            for (int i = 0; i < bytes && n < 255;) {
                u8 c = app->input.text[i];
                int size = c >= 240 ? 4 : c >= 224 ? 3 : c >= 192 ? 2 : 1;
                if (i+size > bytes || n+size > 255) break;
                if (c >= 32) {
                    MemoryMove(q + n, app->input.text + i, (usize)size);
                    n += size;
                }
                i += size;
            }
            q[n] = 0;
            undo_commit(app);
        }
    }
    band(app, "find", Header, 3);
    UIWidget *field = ui_button(app, "query", "Find: %s|", q);
    field->tooltip = "Type to search in file\nEnter: next  ·  Shift+Enter: previous  ·  Esc: close";
    if (btn_secondary(app, field, 0, st->modal)) st->find_all = st->source_focus = 1;
    field->flags |= UI_ALIGN_LEFT;
    if (st->find_all) field->background = ACTIVE_BG;
    int compact = width < 280;
    UIWidget *prev_btn = ui_button(app, "prev", compact ? "" : "Prev");
    if (compact) prev_btn->icon = UI_ICON_CHEVRON_LEFT;
    prev_btn->tooltip = "Previous match (Shift+Enter)";
    int prev = btn_quiet(app, prev_btn, compact ? 26 : 48, 0, st->modal);
    UIWidget *next_btn = ui_button(app, "next", compact ? "" : "Next");
    if (compact) next_btn->icon = UI_ICON_CHEVRON_RIGHT;
    next_btn->tooltip = "Next match (Enter)";
    int next = btn_quiet(app, next_btn, compact ? 26 : 48, 0, st->modal);
    UIWidget *close_btn = ui_button(app, "close", "");
    close_btn->icon = UI_ICON_CLOSE;
    close_btn->tooltip = "Close find bar (Esc)";
    int close = btn_quiet(app, close_btn, 26, 0, st->modal);
    ui_end(app);
    if (st->modal) return -1;
    if (close || pressed(app, KEY_ESCAPE)) st->finding = 0;
    if (st->source_focus && pressed(app, KEY_ENTER)) {
        if (key_is_held(&app->input, KEY_SHIFT)) prev = 1;
        else next = 1;
    }
    int changed = (ctrl && pressed(app, 'f')) || !cstr_match(q, (char *)st->last_query);
    if (!changed && !prev && !next) return -1;
    MemoryMove(st->last_query, q, sizeof(st->query));
    int start = changed ? 0 : prev ? Min(st->anchor, st->caret)-1 : Max(st->anchor, st->caret);
    st->anchor = st->caret = 0;
    for (int i = 0; n && i < len; ++i) {
        int at = (start+len+(prev ? -i : i))%len;
        if (at + n > len || !MemoryMatch(v->source + at, q, (usize)n)) continue;
        st->anchor = at;
        st->caret = at+n;
        return source_row_for_byte(g_src_cur, at, columns);
    }
    return -1;
}

typedef struct {
    const SourceIndex *idx;
    int is_active_doc;
    int len;
    int digits;
    int gutter;
    int text_pad;
    int columns;
    int first;
    int total;
    int shift;
    int lo, hi;
    f32 cell;
} SourceDrawCtx;
static int g_src_last_digits[PANE_MAX];

/* Single-canvas custom_draw (raddbg rd_code_slice pattern):
   Pass 1 emits gutter + separator + selection rects in one unbroken quad batch;
   Pass 2 emits all line numbers + syntax-colored mono spans under one shared
   pane clip so backend_x11_gl batches the entire code viewport into one draw call. */
static void source_custom_draw(App *app, DrawRect bounds, void *data) {
    prof_begin("source_rows");
    const SourceDrawCtx *d = (const SourceDrawCtx *)data;
    if (!d || !d->idx || bounds.w <= 0 || bounds.h <= 0) {
        prof_end();
        return;
    }

    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, SUNKEN_BG);
    if (d->gutter > 0) {
        app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)d->gutter, (f32)bounds.h, (DrawColor){18, 22, 29, 255});
        app_rect(app, (f32)(bounds.x + d->gutter - 1), (f32)bounds.y, 1.0f, (f32)bounds.h, (DrawColor){38, 45, 56, 255});
    }
    if (d->total <= 0) {
        prof_end();
        return;
    }

    int rows = Min(128, (bounds.h - SourceTopPad + d->shift + Pitch - 1) / Pitch);
    int th = (int)app->text.size;
    int y_text_off = Max(0, (Pitch - th) / 2);
    int text_origin_x = bounds.x + d->gutter + d->text_pad;
    DrawRect no_clip = draw_rect(0, 0, 0, 0); /* inherit widget bounds clip */

    /* Pass 1: selection highlight rects (if any selection exists). */
    if (d->lo < d->hi) {
        SourceCursor sc = source_seek_idx(d->idx, d->first, d->columns);
        int map[MaxCols + 1];
        for (int i = 0; i < rows && d->first + i < d->total; ++i) {
            int cells = source_row(&sc, d->columns, 0, map);
            if (!cells) continue;
            int a = 0, b = 0;
            while (a < cells && d->len - map[a] < d->lo) ++a;
            while (b < cells && d->len - map[b] < d->hi) ++b;
            if (a < b) {
                f32 rx = (f32)text_origin_x + (f32)((int)((f32)a * d->cell));
                f32 rw = (f32)((int)((f32)b * d->cell + 0.5f) - (int)((f32)a * d->cell));
                f32 ry = (f32)(bounds.y + SourceTopPad + i * Pitch - d->shift);
                if (rw < 1.0f) rw = 1.0f;
                app_rect(app, rx, ry, rw, (f32)Pitch, ACTIVE_BG);
            }
        }
    }

    /* Pass 2: line numbers + syntax-colored spans (one shared clip, one mono font atlas). */
    SourceCursor end = source_seek_idx(d->idx, d->first, d->columns);
    int map[MaxCols + 1];
    char text[4 * MaxCols + 1];
    int bpos[MaxCols + 1];
    for (int i = 0; i < rows && d->first + i < d->total; ++i) {
        f32 ry = (f32)(bounds.y + SourceTopPad + i * Pitch - d->shift + y_text_off);
        if (d->gutter > 0 && end.column == 0) {
            app_text(app, (f32)(bounds.x + SourceGutterPadLeft), ry, no_clip, DIM_FG, UI_MONO,
                     "%*d", d->digits, end.line);
        }
        int cells = source_row(&end, d->columns, text, map);
        if (!cells) continue;
        int a = 0, b = 0;
        if (d->lo < d->hi) {
            while (a < cells && d->len - map[a] < d->lo) ++a;
            while (b < cells && d->len - map[b] < d->hi) ++b;
        }
        bpos[0] = 0;
        for (int c = 0; c < cells; ++c) {
            int bp = bpos[c];
            u8 ch = (u8)text[bp];
            bpos[c + 1] = ch < 0x80 ? bp + 1 : modal_utf8_step(text, bp, 1);
        }
        int ti = d->is_active_doc ? tok_find_index(d->len - map[0]) : -1;
        int c = 0, spans = 0;
        while (c < cells) {
            int sel = (a < b && c >= a && c < b);
            u8 kind = TOK_NONE;
            if (!sel && ti >= 0) {
                int off = d->len - map[c];
                while (ti + 1 < g_tokens.span_count && (int)g_tokens.start[ti + 1] <= off) ti++;
                kind = g_tokens.tag[ti];
            }
            int run_end = c + 1;
            if (spans >= 12) {
                run_end = cells;
            } else {
                while (run_end < cells) {
                    int nsel = (a < b && run_end >= a && run_end < b);
                    if (nsel != sel) break;
                    if (!sel && ti >= 0) {
                        int noff = d->len - map[run_end];
                        while (ti + 1 < g_tokens.span_count && (int)g_tokens.start[ti + 1] <= noff) ti++;
                        u8 nk = g_tokens.tag[ti];
                        if (nk != TOK_NONE && kind == TOK_NONE) kind = nk;
                        else if (nk != TOK_NONE && nk != kind) break;
                    }
                    run_end++;
                }
            }
            int blen = bpos[run_end] - bpos[c];
            if (blen > 0) {
                f32 tx = (f32)(text_origin_x + (int)((f32)c * d->cell));
                DrawColor col = sel ? (DrawColor){244, 248, 255, 255} : tok_color(kind);
                app_text(app, tx, ry, no_clip, col, UI_MONO, "%.*s", blen, text + bpos[c]);
            }
            c = run_end;
            spans++;
        }
    }
    prof_end();
}

static PaneHeaderAction source(App *app, AppState *st, const ProjectAPI *api,
                               int pane_index, int pane_x, int pane_y,
                               int width, int height, int hovered, int locked) {
    const ProjectView *v = api->view;
    PaneHeaderAction header_action = {0};

    /* Resolve this pane's active tab document from the 4-slot LRU multi-doc cache
     * (falling back cleanly to ProjectView's selected source). */
    char pane_rel[256];
    pane_rel[0] = '\0';
    int at = (pane_index >= 0 && pane_index < PANE_MAX) ? st->pane_active_tab[pane_index] : -1;
    if (at >= 0 && at < TAB_MAX && st->tab_pane[at] == pane_index) {
        int tnode = tab_resolve_node(v, st, at);
        if (tnode > 0 && tnode < v->tree_count && !v->tree[tnode].is_dir) {
            tm_relpath(v, tnode, pane_rel, (i32)sizeof pane_rel);
        }
    }
    const char *doc_path = pane_rel[0] ? pane_rel : v->selected;
    const char *src_text = v->source;
    int len = v->selected[0] ? (int)v->length : 0;
    u64 src_rev = v->source_revision;
    int is_active_doc = (!pane_rel[0] || cstr_match(pane_rel, v->selected));
    if (!is_active_doc) {
        const DocCacheSlot *cached = doc_cache_find(pane_rel);
        if (cached) {
            src_text = cached->text;
            len = (int)cached->length;
            src_rev = cached->source_revision;
        } else {
            doc_cache_request_if_missing(api, pane_rel);
        }
    }

    tok_rebuild(v);
    if (st->tok_revision != v->source_revision || !v->selected[0]) {
        st->tok_revision = v->selected[0] ? v->source_revision : 0;
        st->tok_total    = g_tokens.stats.total;
        st->tok_keywords = g_tokens.stats.keywords;
        st->tok_idents   = g_tokens.stats.idents;
        st->tok_numbers  = g_tokens.stats.numbers;
        st->tok_strings  = g_tokens.stats.strings;
        st->tok_comments = g_tokens.stats.comments;
        st->tok_preproc  = g_tokens.stats.preproc;
        st->tok_punct    = g_tokens.stats.punct;
    }
    float cell = app->text.size * FONT_MONO_ADVANCE;
    int last_digits = (pane_index >= 0 && pane_index < PANE_MAX && g_src_last_digits[pane_index] > 0)
                      ? g_src_last_digits[pane_index] : 2;
    int digits = Clamp(1, last_digits, 6);
    int gutter = 0, text_pad = SourceTextPad, columns = 1;
    source_compute_geometry(width, cell, digits, &gutter, &text_pad, &columns);
    SourceIndex *sidx = source_acquire_slot(src_text, len, src_rev);
    prof_begin("source_index");
    int total = len ? source_index_buf(sidx, src_text, len, src_rev, columns) : 0;
    prof_end();
    int viewport = Max(1, height - Header);
    int content_view = Max(1, viewport - SourceTopPad);
    int match = -1;
    if (st->finding) {
        match = find_bar(app, st, v, width, columns, total);
    } else {
        pane_header_begin(app, st, pane_index, width, locked);
        int can_back = nav_can_back(st);
        int can_fwd = nav_can_forward(st);
        if ((can_back || can_fwd) && pane_middle_budget(st, width, 0) >= 120) {
            char nkey[64];
            pane_make_key(nkey, pane_index, "nav_back");
            UIWidget *b_btn = ui_button(app, nkey, "");
            b_btn->icon = UI_ICON_CHEVRON_LEFT;
            b_btn->tooltip = can_back ? "Back to previous location\nAlt+Left or Mouse Back"
                                      : "No previous location";
            if (btn_quiet(app, b_btn, 24, 0, locked || !can_back)) nav_step(app, st, api, -1);

            pane_make_key(nkey, pane_index, "nav_fwd");
            UIWidget *f_btn = ui_button(app, nkey, "");
            f_btn->icon = UI_ICON_CHEVRON_RIGHT;
            f_btn->tooltip = can_fwd ? "Forward to next location\nAlt+Right or Mouse Forward"
                                     : "No forward location";
            if (btn_quiet(app, f_btn, 24, 0, locked || !can_fwd)) nav_step(app, st, api, +1);
        }
        UIWidget *file = len
            ? (is_active_doc
                ? ui_label(app, "file", " %s  \xc2\xb7  %d tok (%d kw, %d id, %d num, %d str, %d cmt, %d pp)",
                           doc_path, st->tok_total, st->tok_keywords, st->tok_idents,
                           st->tok_numbers, st->tok_strings, st->tok_comments, st->tok_preproc)
                : ui_label(app, "file", " %s  \xc2\xb7  %d lines", doc_path, sidx->line_count))
            : ui_label(app, "file", " Select a file to inspect");
        style(file, 0, 24, 6, CHROME_BG);
        file->flags &= ~(u32)UI_DRAW_BACKGROUND;
        file->flags |= UI_ELLIPSIS | UI_BOLD;
        file->color = len ? LIGHT_FG : MUTED_FG;
        if (len) {
            ui_tooltip(app, file, "%s\n%d lines  \xc2\xb7  %d tokens (%d kw, %d id, %d num, %d str, %d cmt, %d pp)",
                       doc_path, sidx->line_count, st->tok_total, st->tok_keywords,
                       st->tok_idents, st->tok_numbers, st->tok_strings, st->tok_comments, st->tok_preproc);
        }
        header_action = pane_header_end(app, st, pane_index, width, locked, 0);
        if (header_action.overflow_open) {
            PaneOverflowMenu ov = pane_overflow_begin(app, st, pane_index, pane_x, pane_y, width, 0);
            pane_overflow_end(app, st, &ov, &header_action);
        }
    }
    if (st->pending_source_line > 0 && len > 0 && *doc_path &&
        (!st->pending_source_path[0] || str8_match(str8_cstring(doc_path), str8_cstring((const char *)st->pending_source_path)))) {
        int target_line = Clamp(0, st->pending_source_line - 1, Max(0, sidx->line_count - 1));
        if (sidx->line_count > 0) {
            match = sidx->line_prefix[target_line];
            st->anchor = sidx->line_off[target_line];
            st->caret = sidx->line_off[target_line + 1];
            while (st->caret > st->anchor && (src_text[st->caret - 1] == '\n' || src_text[st->caret - 1] == '\r')) {
                st->caret--;
            }
        }
        st->pending_source_line = 0;
        st->pending_source_path[0] = '\0';
    }
    int right = pane_x + width, top = pane_y + Header;
    int y = (int)app->input.mouse_y - (top + SourceTopPad);
    int pos = st->source_offset * Pitch + (int)st->source_px;
    if (!locked) {
        int page = pressed(app, KEY_PAGEDOWN)-pressed(app, KEY_PAGEUP);
        int line = st->source_focus ? pressed(app, KEY_DOWN)-pressed(app, KEY_UP) : 0;
        int home = pressed(app, KEY_HOME), last = pressed(app, KEY_END);
        if (match >= 0 || home || last || page || line || st->drag == SelectDrag) {
            pos += (page*Max(1, content_view/Pitch-1)+line)*Pitch;
            if (home || last) pos = home ? 0 : total*Pitch;
            if (match >= 0) pos = Max(0, match-content_view/Pitch/2)*Pitch;
            if (st->drag == SelectDrag) pos += y < 0 ? -Pitch : y >= content_view ? Pitch : 0;
            st->source_offset = pos/Pitch;
            st->source_px = (float)(pos%Pitch);
            st->source_velocity = 0;
        }
    }
    Thumb thumb = scroll(app, st, SourceDrag, right, top, viewport, total*Pitch + SourceTopPad, Pitch, hovered,
                         &st->source_offset, &st->source_px, &st->source_velocity);
    int shift = (int)st->source_px;
    int first = st->source_offset;

    /* Adjust gutter width to fit only the maximum line number currently visible. */
    if (len && total > 0) {
        int prev_digits = digits;
        int visible_rows = Max(1, (content_view + shift + Pitch - 1) / Pitch);
        int last_visible_row = Clamp(0, first + visible_rows - 1, Max(0, total - 1));
        int max_visible_line = source_line_for_row(sidx, last_visible_row);
        int exact_digits = source_count_digits(max_visible_line);
        if (exact_digits != digits) {
            for (int pass = 0; pass < 2; ++pass) {
                digits = exact_digits;
                source_compute_geometry(width, cell, digits, &gutter, &text_pad, &columns);
                total = source_index_buf(sidx, src_text, len, src_rev, columns);
                if (match >= 0 && st->anchor >= 0 && st->anchor <= len) {
                    int updated_match = source_row_for_byte(sidx, st->anchor, columns);
                    int centered_px = Max(0, updated_match - content_view / Pitch / 2) * Pitch;
                    st->source_offset = centered_px / Pitch;
                    st->source_px = (float)(centered_px % Pitch);
                }
                int total_px = total * Pitch + SourceTopPad;
                int max_px = Max(0, total_px - viewport);
                f32 cur_px = Clamp(0.0f, (f32)(st->source_offset * Pitch) + st->source_px, (f32)max_px);
                st->source_offset = (int)cur_px / Pitch;
                st->source_px = cur_px - (f32)(st->source_offset * Pitch);
                shift = (int)st->source_px;
                first = st->source_offset;
                int raw_sz = max_px ? (int)((f32)viewport * (f32)viewport / (f32)total_px) : viewport;
                int size = max_px ? Min(viewport, Max(28, raw_sz)) : viewport;
                int travel = viewport - size;
                thumb.size = size;
                thumb.top = max_px ? (int)((f32)travel * cur_px / (f32)max_px + 0.5f) : 0;

                /* Prevent 2-cycle flicker when shrinking digits unwraps a larger line into view. */
                visible_rows = Max(1, (content_view + shift + Pitch - 1) / Pitch);
                last_visible_row = Clamp(0, first + visible_rows - 1, Max(0, total - 1));
                int recheck_digits = source_count_digits(source_line_for_row(sidx, last_visible_row));
                if (recheck_digits <= digits) break;
                exact_digits = recheck_digits;
            }
            (void)prev_digits;
        }
        FASTC_ASSERT(pane_index >= 0 && pane_index < PANE_MAX);
        g_src_last_digits[pane_index] = digits;
    } else {
        digits = 1;
        source_compute_geometry(width, cell, digits, &gutter, &text_pad, &columns);
        FASTC_ASSERT(pane_index >= 0 && pane_index < PANE_MAX);
        g_src_last_digits[pane_index] = 1;
    }

    UIWidget *body = ui_row(app, "workspace");
    style(body, 0, 0, 0, SUNKEN_BG);
    ui_begin(app, body);
    UIWidget *canvas = ui_column(app, "lines");
    canvas->width = canvas->height = ui_fill();
    canvas->flags |= UI_INTERACTIVE;
    scrollbar(app, thumb);
    ui_end(app);

    int canvas_hov = !locked && hovered && g_pane_overflow_open < 0 && ui_signal(app, canvas).hovered;
    if (canvas_hov || st->drag == SelectDrag) ui_set_cursor(app, UI_CURSOR_TEXT);
    if (canvas_hov && !st->drag && mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT)) {
        st->drag = SelectDrag;
    }

    int x = (int)app->input.mouse_x - (pane_x + gutter + text_pad);
    int map[MaxCols+1];
    if (st->drag == SelectDrag && total) {
        int row = first + (Clamp(0, y, content_view - 1) + shift) / Pitch;
        int byte_pos = len;
        if (row < total) {
            SourceCursor hit = source_seek_idx(sidx, row, columns);
            int cells = source_row(&hit, columns, 0, map);
            byte_pos -= map[Clamp(0, (int)((f32)x / cell + 0.5f), cells)];
        }
        if (mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT)) st->anchor = byte_pos;
        st->caret = byte_pos;
    }
    if (!locked && st->source_focus && key_is_held(&app->input, KEY_CTRL)) {
        if (!st->finding && pressed(app, 'a')) {
            st->anchor = 0;
            st->caret = len;
        }
    }
    int lo = Min(st->anchor, st->caret), hi = Max(st->anchor, st->caret);
    if (!locked && st->source_focus && key_is_held(&app->input, KEY_CTRL) && pressed(app, 'c') &&
        lo >= 0 && hi <= len && hi > lo && app->host->set_clipboard) {
        static char text[PROJECT_SOURCE_MAX+1];
        MemoryMove(text, src_text + lo, (usize)(hi - lo));
        text[hi-lo] = 0;
        app->host->set_clipboard(text);
    }
    SourceDrawCtx draw_ctx = {
        .idx = sidx, .is_active_doc = is_active_doc, .len = len, .digits = digits, .gutter = gutter,
        .text_pad = text_pad, .columns = columns, .first = first, .total = total, .shift = shift,
        .lo = lo, .hi = hi, .cell = cell,
    };
    ui_custom_draw(app, canvas, source_custom_draw, &draw_ctx, sizeof(draw_ctx));
    return header_action;
}
