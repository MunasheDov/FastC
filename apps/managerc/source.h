typedef struct {
    const char *data;
    int len, line, column, spaces;
} SourceCursor;

/* A tab can straddle the wrap. Keep its remaining cells in the cursor. */
static int source_row(SourceCursor *s, int columns, char *out, int *remaining) {
    int n = 0, start = s->column;
    /* Reserve room in the frame text arena for the file list, too. */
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

/* One checkpoint per block. Even at one column a byte takes at most four rows. */
enum { Block = 128, Header = 32, Pitch = 20, MaxCols = 240 };
static SourceCursor checkpoints[4 * PROJECT_SOURCE_MAX / Block + 1];

static int source_index(const ProjectView *v, int columns) {
    static unsigned long long revision;
    static const ProjectView *view;
    static int wrap, indexed, length;
    if (view != v || revision != v->revision || wrap != columns || length != (int)v->length) {
        view = v;
        revision = v->revision;
        wrap = columns;
        length = (int)v->length;
        indexed = 0;
        SourceCursor tail = checkpoints[0] = (SourceCursor){v->source,length,1,0,0};
        while (tail.len || tail.spaces) {
            source_row(&tail,columns,0,0);
            if (++indexed % Block == 0) checkpoints[indexed / Block] = tail;
        }
    }
    return indexed;
}

static SourceCursor source_seek(int row, int columns) {
    SourceCursor s = checkpoints[row/Block];
    for (int i = 0; i < row%Block; ++i) source_row(&s,columns,0,0);
    return s;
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
            else if (erase) n = picker_step(q,n,-1);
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
        int block = 0;
        while (block < rows/Block && checkpoints[block+1].data <= v->source+at) ++block;
        SourceCursor s = checkpoints[block];
        int row = block*Block;
        while (row < rows) {
            source_row(&s,columns,0,0);
            if (s.data > v->source+at) break;
            ++row;
        }
        return row;
    }
    return -1;
}

static void source(App *app, AppState *st, const ProjectView *v,
                   int width, int height, int hovered) {
    int len = v->selected[0] ? (int)v->length : 0;
    int digits = 1;
    for (int i = len; i >= 10; i /= 10) ++digits;
    int gutter = (digits+2)*10;
    if (width < gutter+50+Bar) gutter = 0;
    float cell = app->text.size*FONT_MONO_ADVANCE;
    int columns = Clamp(1,(int)((width-gutter-Bar-4)/cell),MaxCols);
    int total = len ? source_index(v,columns) : 0;
    int viewport = Max(1,height-Header);
    int match = -1;
    if (st->finding) match = find_bar(app,st,v,columns,total);
    else {
        UIWidget *file = ui_label(app,"file","  SOURCE   %s",len ? v->selected : "Select a file to preview");
        style(file,0,Header,0,(mu_Color){24,43,65,255});
        file->flags |= UI_MONO;
    }
    int right = app->input.screen_w-10, top = 47+Header;
    int x = (int)app->input.mouse_x-(right-width+gutter), y = (int)app->input.mouse_y-top;
    int pos = st->source_offset*Pitch+(int)st->source_px;
    if (!st->modal) {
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
    if (!st->modal && st->source_focus && key_is_held(&app->input,KEY_CTRL)) {
        if (!st->finding && pressed(app,'a')) { st->anchor = 0; st->caret = len; }
    }
    int lo = Min(st->anchor,st->caret), hi = Max(st->anchor,st->caret);
    if (!st->modal && st->source_focus && key_is_held(&app->input,KEY_CTRL) && pressed(app,'c') &&
        lo >= 0 && hi <= len && hi > lo && app->host->set_clipboard) {
        static char text[PROJECT_SOURCE_MAX+1];
        MemoryMove(text,v->source+lo,hi-lo);
        text[hi-lo] = 0;
        app->host->set_clipboard(text);
    }
    UIWidget *body = ui_row(app,"workspace");
    style(body,0,0,0,(mu_Color){3,6,11,255});
    ui_begin(app,body);
    UIWidget *lines = ui_column(app,"lines");
    lines->width = lines->height = ui_fill();
    lines->gap = 0;
    lines->scroll_y = shift;
    ui_begin(app,lines);
    SourceCursor end = source_seek(first,columns);
    int rows = Min(128,(viewport+shift+Pitch-1)/Pitch);
    for (int i = 0; i < rows && first+i < total; ++i) {
        char key[] = {'L',(char)('A'+i/26),(char)('a'+i%26),0};
        UIWidget *w = ui_row(app,key);
        w->width = ui_fill();
        w->height = ui_px(Pitch);
        w->gap = 0;
        ui_begin(app,w);
        if (gutter) {
            w = end.column ? ui_label(app,"number","") : ui_label(app,"number"," %*d",digits,end.line);
            style(w,gutter,0,0,(mu_Color){15,24,37,255});
            w->flags |= UI_MONO;
            w->color = (mu_Color){165,201,236,255};
        }
        char text[4*MaxCols+1];
        int cells = source_row(&end,columns,text,map);
        int a = 0, b = 0;
        while (a < cells && len-map[a] < lo) ++a;
        while (b < cells && len-map[b] < hi) ++b;
        if (a < b) {
            int start = 0, stop = 0;
            for (int j = 0; j < b; ++j) {
                if (j == a) start = stop;
                stop = picker_step(text,stop,1);
            }
            if (a) {
                w = ui_label(app,"prefix","%.*s",start,text);
                w->width = ui_px(a*cell);
                w->flags |= UI_MONO;
                w->color = LIGHT_FG;
            }
            w = ui_label(app,"selection","%.*s",stop-start,text+start);
            style(w,(int)(b*cell+.5f)-(int)(a*cell),0,0,ACTIVE_BG);
            w->flags |= UI_MONO;
            w = ui_label(app,"code","%s",text+stop);
        } else w = ui_label(app,"code","%s",text);
        w->width = w->height = ui_fill();
        w->flags |= UI_MONO;
        w->color = LIGHT_FG;
        ui_end(app);
    }
    ui_end(app);
    scrollbar(app,thumb);
    ui_end(app);
}
