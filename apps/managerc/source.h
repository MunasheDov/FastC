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

static int pressed(App *app, int key);

/* Lazy wrap index: one checkpoint per block, invalidated on file or wrap
   changes. Even a one-column view consumes at most four rows per byte. */
static SourceCursor source_seek(const ProjectView *v, int columns, int viewport,
                                int pitch, AppState *st) {
    enum { Block = 128 };
    static SourceCursor checkpoints[4 * PROJECT_SOURCE_MAX / Block + 1], tail;
    static unsigned long long revision;
    static const ProjectView *view;
    static int wrap, indexed, length;
    if (view != v || revision != v->revision || wrap != columns || length != (int)v->length) {
        view = v;
        revision = v->revision;
        wrap = columns;
        length = (int)v->length;
        indexed = 0;
        checkpoints[0] = tail = (SourceCursor){v->source, length, 1, 0, 0};
    }
    int needed = st->source_offset + (viewport + (int)st->source_px + pitch - 1) / pitch;
    while (indexed < needed && (tail.len || tail.spaces)) {
        source_row(&tail, columns, 0);
        if (++indexed % Block == 0) checkpoints[indexed / Block] = tail;
    }
    if (!tail.len && !tail.spaces) {
        int bottom = Max(0, indexed * pitch - viewport);
        if (st->source_offset * pitch + (int)st->source_px >= bottom) {
            st->source_offset = bottom / pitch;
            st->source_px = (float)(bottom % pitch);
            st->source_velocity = 0;
        }
    }
    int block = st->source_offset / Block;
    SourceCursor start = checkpoints[block];
    for (int i = block * Block; i < st->source_offset; ++i) source_row(&start, columns, 0);
    return start;
}

static void source(App *app, AppState *st, const ProjectView *v,
                   int width, int height, int hovered) {
    enum { Header = 32, Pitch = 20, MaxRows = 128, MaxCols = 240 };
    UIWidget *w = ui_label(app, "file", "  SOURCE   %s",
                           v->selected[0] ? v->selected : "Select a file to preview");
    w->width = ui_fill();
    w->height = ui_px(Header);
    w->flags |= UI_MONO | UI_DRAW_BACKGROUND;
    w->background = (mu_Color){24, 43, 65, 255};
    w->color = (mu_Color){226, 245, 255, 255};

    UIWidget *body = ui_row(app, "workspace");
    body->width = body->height = ui_fill();
    body->gap = 0;
    body->flags |= UI_DRAW_BACKGROUND;
    body->background = (mu_Color){3, 6, 11, 255};
    int len = v->selected[0] ? (int)v->length : 0;
    if (!len) {
        st->source_offset = 0;
        st->source_px = st->source_velocity = 0;
    }
    if (!len || height < Header + Pitch || width < 20) return;

    int digits = 1;
    for (int i = len; i >= 10; i /= 10) ++digits;
    int gutter = (digits + 2) * 10;
    if (width < gutter + 50) gutter = 0;
    int columns = Clamp(1, (width - gutter - 8) / 10, MaxCols);
    int viewport = Min(height - Header, MaxRows * Pitch);
    int first = st->source_offset;
    if (!st->modal) {
        int page = pressed(app, KEY_PAGEDOWN) - pressed(app, KEY_PAGEUP);
        int line = st->source_focus ? pressed(app, KEY_DOWN) - pressed(app, KEY_UP) : 0;
        int home = pressed(app, KEY_HOME), last = pressed(app, KEY_END);
        if (home || last || page || line) {
            st->source_velocity = 0;
            first += page * Max(1, viewport / Pitch - 1) + line;
            if (home || last) {
                first = home ? 0 : len * 4;
                st->source_px = 0;
            }
        } else {
            /* Integrate damped velocity in px/s. One notch travels three rows
               regardless of frame rate, including the final subpixel tail. */
            float dt = Clamp(0.f, app->input.dt, 0.1f);
            float tau = 0.09f;
            float speed = st->source_velocity;
            if (hovered && app->input.wheel_y != 0) {
                float wheel = Clamp(-100.f, app->input.wheel_y, 100.f);
                if (wheel * speed > 0) speed = 0;
                speed -= wheel * (3 * Pitch) / tau;
            }
            float next = speed * tau / (tau + dt);
            if (next > -1 && next < 1) next = 0;
            st->source_px += (speed - next) * tau;
            st->source_velocity = next;
        }
    }
    int whole = (int)(st->source_px / Pitch);
    if (st->source_px < (float)(whole * Pitch)) --whole;
    first += whole;
    st->source_px -= (float)(whole * Pitch);
    if (first < 0) st->source_px = st->source_velocity = 0;
    st->source_offset = Clamp(0, first, len * 4);
    SourceCursor end = source_seek(v, columns, viewport, Pitch, st);
    first = st->source_offset;
    int begin = len - end.len;
    int shift = (int)st->source_px;
    int rows = (viewport + shift + Pitch - 1) / Pitch;
    ui_begin(app, body);
    UIWidget *lines = ui_column(app, "lines");
    lines->width = lines->height = ui_fill();
    lines->gap = 0;
    lines->scroll_y = shift;
    ui_begin(app, lines);
    for (int i = 0; i < rows && (end.len || end.spaces); ++i) {
        char key[] = {'L', (char)('A' + i/26), (char)('a' + i%26), 0};
        w = ui_row(app, key);
        w->width = ui_fill();
        w->height = ui_px(Pitch);
        w->gap = 0;
        ui_begin(app, w);
        if (gutter) {
            w = end.column ? ui_label(app, "number", "") :
                           ui_label(app, "number", " %*d", digits, end.line);
            w->width = ui_px((float)gutter);
            w->height = ui_fill();
            w->flags |= UI_MONO | UI_DRAW_BACKGROUND;
            w->background = (mu_Color){15, 24, 37, 255};
            w->color = (mu_Color){165, 201, 236, 255};
        }
        char text[4 * MaxCols + 1];
        source_row(&end, columns, text);
        w = ui_label(app, "code", "%s", text);
        w->width = w->height = ui_fill();
        w->flags |= UI_MONO;
        w->color = (mu_Color){250, 252, 255, 255};
        ui_end(app);
    }
    ui_end(app);

    /* Approximate progress by bytes, not a full-file wrap pass. */
    if (first || shift || end.len || end.spaces) {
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
        w->background = (mu_Color){134, 188, 239, 255};
        ui_end(app);
    }
    ui_end(app);
}
