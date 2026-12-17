typedef struct {
    const char *data;
    int len, line, column, spaces;
} SourceCursor;

/* A tab can straddle the wrap. Keep its remaining cells in the cursor. */
static void source_row(SourceCursor *s, int columns, char *out) {
    int n = 0, start = s->column;
    /* Reserve room in the frame text arena for the file list, too. */
    while (s->column - start < columns && n < 280 && (s->len || s->spaces)) {
        if (!s->spaces && s->len >= 2 && s->data[0] == '\r' && s->data[1] == '\n') {
            ++s->data;
            --s->len;
        }
        if (!s->spaces && *s->data == '\n') break;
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
    if (!s->spaces && s->len && *s->data == '\n') {
        ++s->data;
        --s->len;
        ++s->line;
        s->column = 0;
    }
    if (out) out[n] = 0;
}

static void source(App *app, AppState *st, const ProjectView *v,
                   int width, int height, int hovered) {
    enum { Header = 32, Pitch = 20, MaxRows = 128, MaxCols = 240 };
    UIWidget *w = ui_label(app, "file", "  SOURCE   %s",
                           v->selected[0] ? v->selected : "Select a file to preview");
    w->width = ui_fill();
    w->height = ui_px(Header);
    w->flags |= UI_MONO | UI_DRAW_BACKGROUND;
    w->background = (mu_Color){29, 36, 46, 255};
    w->color = (mu_Color){170, 205, 231, 255};

    UIWidget *body = ui_row(app, "workspace");
    body->width = body->height = ui_fill();
    body->gap = 0;
    body->flags |= UI_DRAW_BACKGROUND;
    body->background = (mu_Color){16, 20, 27, 255};
    int len = v->selected[0] ? (int)v->length : 0;
    if (!len) st->source_offset = 0;
    if (!len || height < Header + Pitch || width < 20) return;

    int digits = 1;
    for (int i = len; i >= 10; i /= 10) ++digits;
    int gutter = (digits + 2) * 10;
    if (width < gutter + 50) gutter = 0;
    int columns = Clamp(1, (width - gutter - 8) / 10, MaxCols);
    int rows = Clamp(1, (height - Header) / Pitch, MaxRows);
    int first = st->source_offset;
    if (hovered && app->input.wheel_y != 0) {
        float wheel = app->input.wheel_y;
        int step = (int)(Clamp(-100, wheel, 100) * 3);
        first -= step ? step : wheel > 0 ? 1 : -1;
    }
    first = Clamp(0, first, len * 4);

    /* Stop at the viewport bottom. Retain one screen of starts so that
       overscroll and resizing at EOF never leave a partial last page. */
    SourceCursor starts[MaxRows], end = {v->source, len, 1, 0, 0};
    int count = 0;
    while ((end.len || end.spaces) && count < first + rows) {
        starts[count++ % rows] = end;
        source_row(&end, columns, 0);
    }
    first = st->source_offset = Max(0, count - rows);
    int begin = len - starts[first % rows].len;
    ui_begin(app, body);
    UIWidget *lines = ui_column(app, "lines");
    lines->width = lines->height = ui_fill();
    lines->gap = 0;
    ui_begin(app, lines);
    for (int i = first; i < count; ++i) {
        SourceCursor s = starts[i % rows];
        char key[] = {'L', (char)('A' + (i-first)/26), (char)('a' + (i-first)%26), 0};
        w = ui_row(app, key);
        w->width = ui_fill();
        w->height = ui_px(Pitch);
        w->gap = 0;
        ui_begin(app, w);
        if (gutter) {
            w = s.column ? ui_label(app, "number", "") :
                           ui_label(app, "number", " %*d", digits, s.line);
            w->width = ui_px((float)gutter);
            w->height = ui_fill();
            w->flags |= UI_MONO;
            w->color = (mu_Color){111, 128, 149, 255};
        }
        char text[4 * MaxCols + 1];
        source_row(&s, columns, text);
        w = ui_label(app, "code", "%s", text);
        w->width = w->height = ui_fill();
        w->flags |= UI_MONO;
        w->color = (mu_Color){212, 221, 232, 255};
        ui_end(app);
    }
    ui_end(app);

    /* Approximate progress by bytes, not a full-file wrap pass. */
    if (first || end.len || end.spaces) {
        int track = height - Header;
        int span = len - end.len - begin;
        int thumb = Clamp(14, (int)((float)track * ((float)span / (float)len)), track);
        int top = span == len ? 0 : (int)((float)(track - thumb) * ((float)begin / (float)(len - span)));
        w = ui_column(app, "track");
        w->width = ui_px(4);
        w->height = ui_fill();
        w->gap = 0;
        ui_begin(app, w);
        ui_column(app, "before")->height = ui_px((float)top);
        w = ui_column(app, "thumb");
        w->width = ui_fill();
        w->height = ui_px((float)thumb);
        w->flags |= UI_DRAW_BACKGROUND;
        w->background = (mu_Color){77, 95, 117, 255};
        ui_end(app);
    }
    ui_end(app);
}
