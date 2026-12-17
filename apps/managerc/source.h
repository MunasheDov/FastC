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
enum { Header = 32, Pitch = 20, MaxCols = 240, MaxLines = 65536 };

typedef struct {
    unsigned long long revision;
    const ProjectView *view;
    int length;
    int wrap;
    int line_count;
    int total_rows;
    int capped;
    int line_off[MaxLines + 1];
    int line_cols[MaxLines];
    U8  line_ascii[MaxLines];
    int line_prefix[MaxLines + 1];
} SourceIndex;

static SourceIndex g_src_idx;

static void source_build_lines(const ProjectView *v) {
    g_src_idx.line_count = fastc_index_lines(v->source, (S32)v->length,
                                             g_src_idx.line_off, g_src_idx.line_cols,
                                             g_src_idx.line_ascii, MaxLines, &g_src_idx.capped);
}

static int source_index(const ProjectView *v, int columns) {
    int len = (int)v->length;
    int data_dirty = (g_src_idx.view != v || g_src_idx.revision != v->source_revision || g_src_idx.length != len);
    if (data_dirty) {
        g_src_idx.view = v;
        g_src_idx.revision = v->source_revision;
        g_src_idx.length = len;
        g_src_idx.wrap = -1;
        source_build_lines(v);
    }
    if (g_src_idx.wrap != columns) {
        g_src_idx.wrap = columns;
        g_src_idx.total_rows = fastc_wrap_prefix(v->source, g_src_idx.line_off, g_src_idx.line_cols,
                                                 g_src_idx.line_ascii, g_src_idx.line_count,
                                                 columns, g_src_idx.line_prefix);
    }
    return g_src_idx.total_rows;
}

static SourceCursor source_seek(int row, int columns) {
    const ProjectView *v = g_src_idx.view;
    int len = g_src_idx.length;
    int nlines = g_src_idx.line_count;
    if (!v || nlines <= 0 || row <= 0)
        return (SourceCursor){ v ? v->source : "", len, 1, 0, 0 };
    if (row >= g_src_idx.total_rows)
        return (SourceCursor){ v->source + len, 0, nlines + 1, 0, 0 };
    /* Binary search logical line whose visual row span contains `row`. */
    int lo = 0, hi = nlines - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) >> 1;
        if (g_src_idx.line_prefix[mid] <= row) lo = mid;
        else hi = mid - 1;
    }
    int off = g_src_idx.line_off[lo];
    SourceCursor s = { v->source + off, len - off, lo + 1, 0, 0 };
    int skip = row - g_src_idx.line_prefix[lo];
    for (int i = 0; i < skip; ++i) source_row(&s, columns, 0, 0);
    return s;
}

static int source_row_for_byte(int byte_off, int columns) {
    const ProjectView *v = g_src_idx.view;
    int nlines = g_src_idx.line_count;
    if (!v || nlines <= 0 || byte_off <= 0) return 0;
    int lo = 0, hi = nlines - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) >> 1;
        if (g_src_idx.line_off[mid] <= byte_off) lo = mid;
        else hi = mid - 1;
    }
    int off = g_src_idx.line_off[lo];
    SourceCursor s = { v->source + off, g_src_idx.length - off, lo + 1, 0, 0 };
    int row = g_src_idx.line_prefix[lo];
    int limit = g_src_idx.line_prefix[lo + 1];
    while (row < limit) {
        source_row(&s, columns, 0, 0);
        if (s.data > v->source + byte_off) break;
        ++row;
    }
    return row;
}

static int find_bar(App *app, AppState *st, const ProjectView *v, int columns, int rows) {
    char *q = (char *)st->query;
    int n = (int)cstring8_length(q), len = rows ? (int)v->length : 0;
    int ctrl = key_is_held(&app->input,KEY_CTRL);
    if (!st->modal && st->source_focus) {
        if (ctrl && pressed(app,'a')) st->find_all = 1;
        int bytes = Min(app->input.text_len,(U32)HOST_TEXT_INPUT_MAX);
        int erase = pressed(app,KEY_BACKSPACE);
        if (bytes || (erase && n)) {
            undo_push(app,q,sizeof(st->query));
            if (st->find_all) n = 0;
            else if (erase) n = modal_utf8_step(q,n,-1);
            st->find_all = 0;
            for (int i = 0; i < bytes && n < 255;) {
                U8 c = app->input.text[i];
                int size = c >= 240 ? 4 : c >= 224 ? 3 : c >= 192 ? 2 : 1;
                if (i+size > bytes || n+size > 255) break;
                if (c >= 32) { MemoryMove(q+n,app->input.text+i,size); n += size; }
                i += size;
            }
            q[n] = 0;
            undo_commit(app);
        }
    }
    band(app,"find",Header,3);
    UIWidget *field = ui_button(app,"query","Find: %s|",q);
    if (action(app,field,0,st->find_all,st->modal)) st->find_all = st->source_focus = 1;
    int prev = action(app,ui_button(app,"prev","Prev"),48,0,st->modal);
    int next = action(app,ui_button(app,"next","Next"),48,0,st->modal);
    int close = action(app,ui_button(app,"close","X"),26,0,st->modal);
    ui_end(app);
    if (st->modal) return -1;
    if (close || pressed(app,KEY_ESCAPE)) st->finding = 0;
    if (st->source_focus && pressed(app,KEY_ENTER)) {
        if (key_is_held(&app->input,KEY_SHIFT)) prev = 1;
        else next = 1;
    }
    int changed = (ctrl && pressed(app,'f')) || !cstr_match(q,(char *)st->last_query);
    if (!changed && !prev && !next) return -1;
    MemoryMove(st->last_query,q,sizeof(st->query));
    int start = changed ? 0 : prev ? Min(st->anchor,st->caret)-1 : Max(st->anchor,st->caret);
    st->anchor = st->caret = 0;
    for (int i = 0; n && i < len; ++i) {
        int at = (start+len+(prev ? -i : i))%len;
        if (at+n > len || !MemoryMatch(v->source+at,q,n)) continue;
        st->anchor = at;
        st->caret = at+n;
        return source_row_for_byte(at, columns);
    }
    return -1;
}

typedef struct {
    const ProjectView *view;
    int len;
    int digits;
    int gutter;
    int columns;
    int first;
    int total;
    int shift;
    int lo, hi;
    F32 cell;
} SourceDrawCtx;

static SourceDrawCtx g_src_draw;

/* Single-canvas custom_draw (raddbg rd_code_slice pattern):
   Pass 1 emits gutter + selection rects in one unbroken quad batch;
   Pass 2 emits all line numbers + syntax-colored mono spans under one shared
   pane clip so backend_x11_gl batches the entire code viewport into one draw call. */
static void source_custom_draw(App *app, mu_Rect bounds, void *data) {
    prof_begin("source_rows");
    const SourceDrawCtx *d = (const SourceDrawCtx *)data;
    if (!d || !d->view || bounds.w <= 0 || bounds.h <= 0) { prof_end(); return; }

    app_rect(app, (F32)bounds.x, (F32)bounds.y, (F32)bounds.w, (F32)bounds.h, SUNKEN_BG);
    if (d->gutter > 0) {
        app_rect(app, (F32)bounds.x, (F32)bounds.y, (F32)d->gutter, (F32)bounds.h, (mu_Color){19, 23, 30, 255});
    }
    if (d->total <= 0) { prof_end(); return; }

    int rows = Min(64, (bounds.h + d->shift + Pitch - 1) / Pitch);
    int th = (int)app->text.size;
    int y_text_off = Max(0, (Pitch - th) / 2);
    mu_Rect no_clip = mu_rect(0, 0, 0, 0); /* inherit widget bounds clip */

    /* Pass 1: selection highlight rects (if any selection exists). */
    if (d->lo < d->hi) {
        SourceCursor sc = source_seek(d->first, d->columns);
        int map[MaxCols + 1];
        for (int i = 0; i < rows && d->first + i < d->total; ++i) {
            int cells = source_row(&sc, d->columns, 0, map);
            if (!cells) continue;
            int a = 0, b = 0;
            while (a < cells && d->len - map[a] < d->lo) ++a;
            while (b < cells && d->len - map[b] < d->hi) ++b;
            if (a < b) {
                F32 rx = (F32)(bounds.x + d->gutter) + (F32)((int)(a * d->cell));
                F32 rw = (F32)((int)(b * d->cell + 0.5f) - (int)(a * d->cell));
                F32 ry = (F32)(bounds.y + i * Pitch - d->shift);
                if (rw < 1.0f) rw = 1.0f;
                app_rect(app, rx, ry, rw, (F32)Pitch, ACTIVE_BG);
            }
        }
    }

    /* Pass 2: line numbers + syntax-colored spans (one shared clip, one mono font atlas). */
    SourceCursor end = source_seek(d->first, d->columns);
    int map[MaxCols + 1];
    char text[4 * MaxCols + 1];
    int bpos[MaxCols + 1];
    for (int i = 0; i < rows && d->first + i < d->total; ++i) {
        F32 ry = (F32)(bounds.y + i * Pitch - d->shift + y_text_off);
        if (d->gutter > 0 && end.column == 0) {
            app_text(app, (F32)bounds.x, ry, no_clip, DIM_FG, UI_MONO, " %*d", d->digits, end.line);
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
            U8 ch = (U8)text[bp];
            bpos[c + 1] = ch < 0x80 ? bp + 1 : modal_utf8_step(text, bp, 1);
        }
        int ti = tok_find_index(d->len - map[0]);
        int c = 0, spans = 0;
        while (c < cells) {
            int sel = (a < b && c >= a && c < b);
            U8 kind = TOK_NONE;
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
                        U8 nk = g_tokens.tag[ti];
                        if (nk != TOK_NONE && kind == TOK_NONE) kind = nk;
                        else if (nk != TOK_NONE && nk != kind) break;
                    }
                    run_end++;
                }
            }
            int blen = bpos[run_end] - bpos[c];
            if (blen > 0) {
                F32 tx = (F32)(bounds.x + d->gutter + (int)(c * d->cell));
                mu_Color col = sel ? (mu_Color){244, 248, 255, 255} : tok_color(kind);
                app_text(app, tx, ry, no_clip, col, UI_MONO, "%.*s", blen, text + bpos[c]);
            }
            c = run_end;
            spans++;
        }
    }
    prof_end();
}

static PaneHeaderAction source(App *app, AppState *st, const ProjectView *v,
                               int pane_index, int pane_x, int pane_y,
                               int width, int height, int hovered, int locked) {
    PaneHeaderAction header_action = {0};
    int len = v->selected[0] ? (int)v->length : 0;
    tok_rebuild(v);
    if (st->tok_revision != v->source_revision || !len) {
        st->tok_revision = len ? v->source_revision : 0;
        st->tok_total    = g_tokens.stats.total;
        st->tok_keywords = g_tokens.stats.keywords;
        st->tok_idents   = g_tokens.stats.idents;
        st->tok_numbers  = g_tokens.stats.numbers;
        st->tok_strings  = g_tokens.stats.strings;
        st->tok_comments = g_tokens.stats.comments;
        st->tok_preproc  = g_tokens.stats.preproc;
        st->tok_punct    = g_tokens.stats.punct;
    }
    int digits = 1;
    for (int i = len; i >= 10; i /= 10) ++digits;
    int gutter = (digits+2)*10;
    if (width < gutter+50+Bar) gutter = 0;
    float cell = app->text.size*FONT_MONO_ADVANCE;
    int columns = Clamp(1,(int)((width-gutter-Bar-4)/cell),MaxCols);
    prof_begin("source_index");
    int total = len ? source_index(v,columns) : 0;
    prof_end();
    int viewport = Max(1,height-Header);
    int match = -1;
    if (st->finding) {
        match = find_bar(app,st,v,columns,total);
    } else {
        pane_header_begin(app, st, pane_index, locked);
        UIWidget *file = len
            ? ui_label(app,"file"," %s  \xc2\xb7  %d tok (%d kw, %d id, %d num, %d str, %d cmt, %d pp)",
                       v->selected, st->tok_total, st->tok_keywords, st->tok_idents,
                       st->tok_numbers, st->tok_strings, st->tok_comments, st->tok_preproc)
            : ui_label(app,"file"," Select a file to inspect");
        style(file,0,24,6,CHROME_BG);
        file->flags |= UI_ELLIPSIS | UI_BOLD;
        file->color = len ? LIGHT_FG : MUTED_FG;
        header_action = pane_header_end(app, st, pane_index, locked);
    }
    int right = pane_x + width, top = pane_y + Header;
    int x = (int)app->input.mouse_x-(pane_x+gutter), y = (int)app->input.mouse_y-top;
    int pos = st->source_offset*Pitch+(int)st->source_px;
    if (!locked) {
        int page = pressed(app,KEY_PAGEDOWN)-pressed(app,KEY_PAGEUP);
        int line = st->source_focus ? pressed(app,KEY_DOWN)-pressed(app,KEY_UP) : 0;
        int home = pressed(app,KEY_HOME), last = pressed(app,KEY_END);
        if (hovered && y >= 0 && app->input.mouse_x < right-Bar && !st->drag &&
            mouse_button_went_down(&app->input,MOUSE_BUTTON_LEFT)) st->drag = SelectDrag;
        if (match >= 0 || home || last || page || line || st->drag == SelectDrag) {
            pos += (page*Max(1,viewport/Pitch-1)+line)*Pitch;
            if (home || last) pos = home ? 0 : total*Pitch;
            if (match >= 0) pos = Max(0,match-viewport/Pitch/2)*Pitch;
            if (st->drag == SelectDrag) pos += y < 0 ? -Pitch : y >= viewport ? Pitch : 0;
            st->source_offset = pos/Pitch;
            st->source_px = (float)(pos%Pitch);
            st->source_velocity = 0;
        }
    }
    Thumb thumb = scroll(app,st,SourceDrag,right,top,viewport,total*Pitch,Pitch,hovered,
                         &st->source_offset,&st->source_px,&st->source_velocity);
    int shift = (int)st->source_px;
    int first = st->source_offset;
    int map[MaxCols+1];
    if (st->drag == SelectDrag && total) {
        int row = first+(Clamp(0,y,viewport-1)+shift)/Pitch;
        int at = len;
        if (row < total) {
            SourceCursor hit = source_seek(row,columns);
            int cells = source_row(&hit,columns,0,map);
            at -= map[Clamp(0,(int)(x/cell+.5f),cells)];
        }
        if (mouse_button_went_down(&app->input,MOUSE_BUTTON_LEFT)) st->anchor = at;
        st->caret = at;
    }
    if (!locked && st->source_focus && key_is_held(&app->input,KEY_CTRL)) {
        if (!st->finding && pressed(app,'a')) { st->anchor = 0; st->caret = len; }
    }
    int lo = Min(st->anchor,st->caret), hi = Max(st->anchor,st->caret);
    if (!locked && st->source_focus && key_is_held(&app->input,KEY_CTRL) && pressed(app,'c') &&
        lo >= 0 && hi <= len && hi > lo && app->host->set_clipboard) {
        static char text[PROJECT_SOURCE_MAX+1];
        MemoryMove(text,v->source+lo,hi-lo);
        text[hi-lo] = 0;
        app->host->set_clipboard(text);
    }
    g_src_draw = (SourceDrawCtx){
        .view = v, .len = len, .digits = digits, .gutter = gutter,
        .columns = columns, .first = first, .total = total, .shift = shift,
        .lo = lo, .hi = hi, .cell = cell,
    };
    UIWidget *body = ui_row(app,"workspace");
    style(body,0,0,0,SUNKEN_BG);
    ui_begin(app,body);
    UIWidget *canvas = ui_column(app,"lines");
    canvas->width = canvas->height = ui_fill();
    canvas->custom_draw = source_custom_draw;
    canvas->draw_data = &g_src_draw;
    scrollbar(app,thumb);
    ui_end(app);
    return header_action;
}
