/* Hashless two-tree immediate UI (sibling-walk correspondence + monotonic
 * lifetime handles). Microui is only a transitional command encoder here. */
#include "fastc.h"
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#define UI_MAX_WIDGETS 1024
#define UI_MAX_SCOPES 64
#define UI_TEXT_BYTES 65536

typedef enum {
    UI_KIND_ROOT = 0,
    UI_KIND_COLUMN,
    UI_KIND_ROW,
    UI_KIND_LABEL,
    UI_KIND_BUTTON,
    UI_KIND_CHECKBOX,
    UI_KIND_SLIDER,
    UI_KIND_TEXTBOX,
    UI_KIND_PROGRESS,
} UIKind;

typedef struct UINode {
    UIWidget w;
    U64 lifetime;
    U8 kind, claimed;
    char name[64];
    char label[64];
    int parent, row, floating;
    int first_child, last_child, next_sibling;
    int prev_match, next_match;
    F32 natural[2];
    mu_Rect rect, clip;
    UISignal signal;
    F32 progress;
} UINode;

typedef struct {
    UINode nodes[UI_MAX_WIDGETS];
    int paint_order[UI_MAX_WIDGETS];
    int count, paint_count, duplicate_count;
} UITree;

typedef struct {
    int cur_node;
    int prior_node;
    int prior_cursor;
} UIScope;

typedef struct {
    U8 *state, *data;
    usize size, capacity, cursor, end, used;
    U64 owner;
    int slider;
} Undo;

struct UIStorage {
    Undo undo;
    mu_Context *ctx;
    AppRect overlays[1024];
    int overlay_count;
    UITree trees[2];
    int cur, in_frame;
    UIScope scopes[UI_MAX_SCOPES];
    int depth, sizes, text_used, valid_previous;
    UISize widths[UI_MAX_SCOPES], heights[UI_MAX_SCOPES];
    char strings[UI_TEXT_BYTES];
    U64 next_lifetime, active, focus, hover;
    int screen_w, screen_h;
};

#include "undo.h"

void fastc_register_bounds(App *app, void (*reg)(void *, usize)) {
    if (app && app->ui && reg) reg(app->ui, sizeof(*app->ui));
}

AppRect *app_rect(App *a, F32 x, F32 y, F32 w, F32 h, mu_Color color) {
    UIStorage *u = a->ui;
    if (!u || !u->in_frame || u->overlay_count >= 1024) return NULL;
    AppRect *r = &u->overlays[u->overlay_count++];
    *r = (AppRect){x, y, w, h, {color, color, color, color}, {0}, 0, 1};
    return r;
}

static void draw_range(UIStorage *u, int first, mu_Rect screen) {
    mu_Context *ctx = u->ctx;
    if (first == u->overlay_count || !screen.w || !screen.h) return;
    /* Match mu_push_command's alignment and strict capacity check. Text
     * commands may have reset the renderer clip to microui's default. */
    const int align = __alignof__(mu_Command);
    const int clip_size = (sizeof(mu_ClipCommand) + align - 1) & ~(align - 1);
    const int size = (sizeof(mu_SDFCommand) + align - 1) & ~(align - 1);
    if (ctx->command_list.idx + clip_size + size >= MU_COMMANDLIST_SIZE) return;
    mu_set_clip(ctx, screen);
    for (int i = first; i < u->overlay_count; i++) {
        AppRect *r = &u->overlays[i];
        if (!(r->w > 0 && r->h > 0)) continue;
        if (ctx->command_list.idx + size >= MU_COMMANDLIST_SIZE) break;
        mu_Command *cmd = mu_push_command(ctx, MU_COMMAND_SDF, size);
        cmd->sdf.rect = *r;
    }
}

UISize ui_px(F32 v) { UISize s = {UI_SIZE_PX, v}; return s; }
UISize ui_fill(void) { UISize s = {UI_SIZE_FILL, 1}; return s; }
UISize ui_percent(F32 v) { UISize s = {UI_SIZE_PERCENT, v}; return s; }
UISize ui_text_size(void) { UISize s = {UI_SIZE_TEXT, 0}; return s; }
UISize ui_children_size(void) { UISize s = {UI_SIZE_CHILDREN, 0}; return s; }

static F32 positive(F32 x) { return x > 0 ? x : 0; }
static mu_Rect intersect(mu_Rect a, mu_Rect b) {
    int x = Max(a.x, b.x), y = Max(a.y, b.y);
    return mu_rect(x, y, Max(0, Min(a.x + a.w, b.x + b.w) - x),
                   Max(0, Min(a.y + a.h, b.y + b.h) - y));
}
static int inside(mu_Rect r, F32 x, F32 y) {
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}
static void ui_fail(const char *message) { fprintf(stderr, "FastC UI: %s\n", message); abort(); }
static UINode *node(UIWidget *w) { return (UINode *)w; }
static UITree *cur_tree(UIStorage *u) { return &u->trees[u->cur]; }
static UITree *prev_tree(UIStorage *u) { return &u->trees[u->cur ^ 1]; }

static void copy_short(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strnlen(src, cap - 1);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* Simultaneous walk: match against unclaimed prior siblings of the same kind
 * and local key starting from the parent's cursor (wrapping once). On miss,
 * leave the cursor untouched and mint a fresh monotonic lifetime ID. */
static UINode *build(App *app, UIKind kind, const char *key, int row, int interactive) {
    UIStorage *u = app->ui;
    if (!u || !u->in_frame) ui_fail("build outside an initialized frame");
    UITree *cur = cur_tree(u);
    UITree *prev = prev_tree(u);
    if (cur->count >= UI_MAX_WIDGETS) ui_fail("widget capacity exceeded");

    UIScope *sc = &u->scopes[u->depth];
    int index = cur->count++;
    UINode *n = &cur->nodes[index];
    memset(n, 0, sizeof(*n));
    n->kind = (U8)kind;
    n->parent = sc->cur_node;
    n->row = row;
    n->progress = -1;
    n->prev_match = -1;
    n->next_match = -1;
    copy_short(n->name, sizeof(n->name), key);

    UINode *parent = &cur->nodes[sc->cur_node];
    if (n->name[0]) {
        for (int s = parent->first_child; s; s = cur->nodes[s].next_sibling) {
            if (cur->nodes[s].kind == n->kind && strcmp(cur->nodes[s].name, n->name) == 0) {
                cur->duplicate_count++;
                break;
            }
        }
    }
    if (parent->last_child) cur->nodes[parent->last_child].next_sibling = index;
    else parent->first_child = index;
    parent->last_child = index;

    if (sc->prior_node >= 0 && sc->prior_cursor > 0 && prev->count > sc->prior_node) {
        int first = prev->nodes[sc->prior_node].first_child;
        int start = sc->prior_cursor;
        int p = start;
        while (p > 0) {
            UINode *cand = &prev->nodes[p];
            if (!cand->claimed && cand->kind == n->kind && strcmp(cand->name, n->name) == 0) {
                cand->claimed = 1;
                cand->next_match = index;
                n->prev_match = p;
                n->lifetime = cand->lifetime;
                sc->prior_cursor = cand->next_sibling ? cand->next_sibling : first;
                break;
            }
            p = cand->next_sibling ? cand->next_sibling : first;
            if (p == start) break;
        }
    }
    if (n->prev_match < 0) n->lifetime = ++u->next_lifetime;

    n->w.width = row >= 0 ? ui_children_size() : ui_text_size();
    n->w.height = row >= 0 ? ui_children_size() : ui_text_size();
    n->w.gap = 6;
    n->w.padding = interactive ? 6 : 0;
    n->w.color = mu_color(235, 235, 235, 255);
    n->w.background = mu_color(55, 59, 66, 255);
    if (interactive) n->w.flags = UI_INTERACTIVE | UI_DRAW_BACKGROUND;
    if (u->sizes) { n->w.width = u->widths[u->sizes - 1]; n->w.height = u->heights[u->sizes - 1]; }

    if (u->valid_previous && interactive && n->prev_match >= 0) {
        n->signal.hovered = (u->hover == n->lifetime);
        n->signal.pressed = n->signal.hovered && mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT);
        if (n->signal.pressed) { u->active = n->lifetime; u->focus = n->lifetime; }
        n->signal.held = (u->active == n->lifetime) && mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT);
        n->signal.clicked = n->signal.pressed;
    }
    return n;
}

static const char *format_text(App *a, const char *fmt, va_list ap) {
    UIStorage *u = a->ui;
    int left = UI_TEXT_BYTES - u->text_used;
    if (left < 1) return "";
    char *p = u->strings + u->text_used;
    int n = vsnprintf(p, (size_t)left, fmt ? fmt : "", ap);
    if (n < 0) { *p = 0; n = 0; }
    u->text_used += Min(n, left - 1) + 1;
    return p;
}

UIWidget *ui_column(App *a, const char *key) { UINode *n = build(a, UI_KIND_COLUMN, key, 0, 0); return n ? &n->w : NULL; }
UIWidget *ui_row(App *a, const char *key) { UINode *n = build(a, UI_KIND_ROW, key, 1, 0); return n ? &n->w : NULL; }
UIWidget *ui_label(App *a, const char *key, const char *fmt, ...) {
    UINode *n = build(a, UI_KIND_LABEL, key, -1, 0); if (!n) return NULL;
    va_list ap; va_start(ap, fmt); n->w.text = format_text(a, fmt, ap); va_end(ap); return &n->w;
}
UIWidget *ui_button(App *a, const char *key, const char *fmt, ...) {
    UINode *n = build(a, UI_KIND_BUTTON, key, -1, 1); if (!n) return NULL;
    va_list ap; va_start(ap, fmt); n->w.text = format_text(a, fmt, ap); va_end(ap); return &n->w;
}

void ui_begin(App *a, UIWidget *w) {
    UIStorage *u = a->ui;
    if (!u || !u->in_frame || !w || u->depth + 1 >= UI_MAX_SCOPES) ui_fail("invalid or excessive widget scope");
    UITree *cur = cur_tree(u);
    UITree *prev = prev_tree(u);
    int idx = (int)(node(w) - cur->nodes);
    if (idx <= 0 || idx >= cur->count) ui_fail("invalid widget scope");
    int prior = cur->nodes[idx].prev_match;
    u->scopes[++u->depth] = (UIScope){
        .cur_node = idx,
        .prior_node = prior,
        .prior_cursor = (prior >= 0 && prior < prev->count) ? prev->nodes[prior].first_child : 0,
    };
}
void ui_end(App *a) { UIStorage *u = a->ui; if (u && u->depth) --u->depth; }
void ui_push_size(App *a, UISize w, UISize h) {
    UIStorage *u = a->ui;
    if (!u || u->sizes >= UI_MAX_SCOPES) ui_fail("size scope capacity exceeded");
    u->widths[u->sizes] = w; u->heights[u->sizes++] = h;
}
void ui_pop_size(App *a) { if (a->ui && a->ui->sizes) --a->ui->sizes; }

UISignal ui_signal(App *a, UIWidget *w) {
    UISignal s = {0}; (void)a;
    return w && !(w->flags & UI_DISABLED) ? node(w)->signal : s;
}
B32 ui_clicked(App *a, UIWidget *w) { return ui_signal(a, w).clicked; }
UIHandle ui_handle(App *a, UIWidget *w) {
    (void)a;
    return (UIHandle){ w ? node(w)->lifetime : 0 };
}
B32 ui_handle_alive(App *a, UIHandle h) {
    if (!a || !a->ui || !h.id) return 0;
    const UITree *cur = cur_tree(a->ui);
    for (int i = 1; i < cur->count; i++) {
        if (cur->nodes[i].lifetime == h.id) return 1;
    }
    return 0;
}

static void widget_text(App *a, UIWidget *w, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); w->text = format_text(a, fmt, ap); va_end(ap);
}

UIWidget *ui_checkbox(App *a, const char *key, B32 *v, const char *label) {
    UIWidget *w = &build(a, UI_KIND_CHECKBOX, key, -1, 1)->w;
    if (ui_clicked(a, w)) {
        undo_push(a, v, sizeof(*v)); *v = !*v; undo_commit(a);
        node(w)->signal.changed = 1;
    }
    widget_text(a, w, "%s %s", *v ? "[x]" : "[ ]", label);
    return w;
}

UIWidget *ui_slider(App *a, const char *key, F32 *v, F32 low, F32 high) {
    UINode *n = build(a, UI_KIND_SLIDER, key, -1, 1);
    UIWidget *w = &n->w;
    if (!a->ui->sizes) w->width = ui_px(180);
    if ((n->signal.held || n->signal.pressed) && n->prev_match >= 0) {
        mu_Rect r = prev_tree(a->ui)->nodes[n->prev_match].rect;
        F32 t = r.w > 0 ? (a->input.mouse_x - r.x) / (F32)r.w : 0;
        F32 next = low + Clamp(0, t, 1) * (high - low);
        if (next != *v) {
            undo_track(a, n->lifetime, 1, v, sizeof(*v));
            n->signal.changed = 1; *v = next;
        }
    }
    widget_text(a, w, "%.2f", (double)*v);
    n->progress = high > low ? Clamp(0, (*v - low) / (high - low), 1) : 0;
    return w;
}

UIWidget *ui_progress(App *a, const char *key, F32 v) {
    UINode *n = build(a, UI_KIND_PROGRESS, key, -1, 0);
    if (!n) return NULL;
    UIWidget *w = &n->w;
    w->text = "";
    w->flags |= UI_DRAW_BACKGROUND;
    w->width = ui_px(180); w->height = ui_px(20);
    n->progress = Clamp(0, v, 1);
    return w;
}

void ui_focus(App *a, UIWidget *w) {
    a->ui->focus = (w && node(w)->kind == UI_KIND_TEXTBOX && !(w->flags & UI_DISABLED)) ? node(w)->lifetime : 0;
}

UIWidget *ui_textbox(App *a, const char *key, char *buf, S32 cap) {
    if (!buf || cap <= 0) ui_fail("textbox requires a buffer and positive capacity");
    int length = 0; while (length < cap && buf[length]) length++;
    if (length == cap) ui_fail("textbox buffer is not terminated within capacity");
    UINode *n = build(a, UI_KIND_TEXTBOX, key, -1, 1);
    UIWidget *w = &n->w;
    widget_text(a, w, "%s", buf);
    if (!a->ui->sizes) w->width = ui_px(220);
    int enabled = 1;
    if (n->prev_match >= 0) enabled = !(prev_tree(a->ui)->nodes[n->prev_match].w.flags & UI_DISABLED);
    if (a->ui->focus == n->lifetime && enabled) {
        int len = length;
        if ((key_went_down(&a->input, KEY_BACKSPACE) || key_repeat(&a->input, KEY_BACKSPACE)) && len) {
            undo_track(a, n->lifetime, 0, buf, cap);
            do { --len; } while (len && ((U8)buf[len] & 0xc0) == 0x80);
            buf[len] = 0; n->signal.changed = 1;
        }
        U32 bytes = Min(a->input.text_len, (U32)HOST_TEXT_INPUT_MAX);
        for (U32 i = 0; i < bytes;) {
            U8 ch = (U8)a->input.text[i];
            U32 size = ch < 0x80 ? 1 : ch >= 0xc2 && ch <= 0xdf ? 2 : ch >= 0xe0 && ch <= 0xef ? 3 : ch >= 0xf0 && ch <= 0xf4 ? 4 : 0;
            if (!size || ch < 32 || ch == 127) { i++; continue; }
            if (i + size > bytes) break;
            int valid = 1;
            for (U32 j = 1; j < size; j++) if (((U8)a->input.text[i + j] & 0xc0) != 0x80) valid = 0;
            if (size >= 3) {
                U8 second = (U8)a->input.text[i + 1];
                if ((ch == 0xe0 && second < 0xa0) || (ch == 0xed && second >= 0xa0) ||
                    (ch == 0xf0 && second < 0x90) || (ch == 0xf4 && second >= 0x90)) valid = 0;
            }
            if (!valid) { i++; continue; }
            if (size > (U32)(cap - 1 - len)) break;
            if (!n->signal.changed) undo_track(a, n->lifetime, 0, buf, cap);
            memcpy(buf + len, a->input.text + i, size); len += (int)size; i += size; n->signal.changed = 1;
        }
        buf[len] = 0; w->text = buf;
        if (key_went_down(&a->input, KEY_ENTER)) undo_commit(a);
        if (key_went_down(&a->input, KEY_ESCAPE)) a->ui->focus = 0;
    }
    return w;
}

static mu_Font widget_font(const UIWidget *w) {
    return (w->flags & UI_MONO) ? FONT_MONO_TAG : FONT_REGULAR_TAG;
}

static F32 intrinsic(App *a, int idx, int axis) {
    UITree *cur = cur_tree(a->ui);
    UINode *n = &cur->nodes[idx];
    UISize s = axis ? n->w.height : n->w.width;
    F32 text = 0;
    if (n->w.text && (*n->w.text || n->kind == UI_KIND_TEXTBOX)) {
        int len = (int)strlen(n->w.text);
        if (axis) text = a->text.size;
        else if (a->host && a->host->measure_text)
            text = a->host->measure_text((S32)(usize)widget_font(&n->w), a->text.size, n->w.text, len);
        else text = len * a->text.size * ((n->w.flags & UI_MONO) ? FONT_MONO_ADVANCE : .55f);
    }
    F32 children = 0; int count = 0;
    for (int i = n->first_child; i; i = cur->nodes[i].next_sibling) {
        F32 v = intrinsic(a, i, axis);
        if (cur->nodes[i].w.flags & UI_FLOATING) continue;
        if (axis == (n->row ? 0 : 1)) children += v; else children = Max(children, v);
        count++;
    }
    if (count > 1 && axis == (n->row ? 0 : 1)) children += (count - 1) * positive(n->w.gap);
    F32 v = s.kind == UI_SIZE_PX ? s.value : ((s.kind == UI_SIZE_TEXT ? text : Max(text, children)) + 2 * positive(n->w.padding));
    n->natural[axis] = positive(v);
    return n->natural[axis];
}

static F32 resolve(UISize s, F32 natural, F32 available) {
    if (s.kind == UI_SIZE_PX) return positive(s.value);
    if (s.kind == UI_SIZE_PERCENT) return positive(available * s.value);
    if (s.kind == UI_SIZE_FILL) return positive(available);
    return natural;
}

static void layout(App *a, int idx, mu_Rect rect, mu_Rect clip) {
    UIStorage *u = a->ui;
    UITree *cur = cur_tree(u);
    UINode *n = &cur->nodes[idx];
    n->rect = rect;
    n->clip = intersect(rect, clip);
    int pad = (int)positive(n->w.padding), axis = n->row ? 0 : 1, count = 0, fills = 0;
    mu_Rect inner = mu_rect(rect.x + pad, rect.y + pad, Max(0, rect.w - 2 * pad), Max(0, rect.h - 2 * pad));
    F32 available = axis ? inner.h : inner.w, used = 0;
    for (int i = n->first_child; i; i = cur->nodes[i].next_sibling) {
        UINode *c = &cur->nodes[i];
        UISize s = axis ? c->w.height : c->w.width;
        if (c->w.flags & UI_FLOATING) continue;
        count++;
        if (s.kind == UI_SIZE_FILL) fills++; else used += resolve(s, c->natural[axis], available);
    }
    used += Max(0, count - 1) * positive(n->w.gap);
    F32 share = fills ? positive(available - used) / fills : 0;
    F32 cursor = axis ? inner.y - n->w.scroll_y : inner.x;
    for (int i = n->first_child; i; i = cur->nodes[i].next_sibling) {
        UINode *c = &cur->nodes[i];
        c->floating = n->floating || (c->w.flags & UI_FLOATING);
        if (c->w.flags & UI_FLOATING) {
            if (c->w.width.kind != UI_SIZE_PX || c->w.height.kind != UI_SIZE_PX)
                ui_fail("floating widgets require pixel width and height");
            layout(a, i, mu_rect(c->w.x, c->w.y, (int)c->natural[0], (int)c->natural[1]), cur->nodes[0].clip);
            continue;
        }
        F32 w = resolve(c->w.width, c->natural[0], inner.w);
        F32 h = resolve(c->w.height, c->natural[1], inner.h);
        if (axis == 0 && c->w.width.kind == UI_SIZE_FILL) w = share;
        if (axis == 1 && c->w.height.kind == UI_SIZE_FILL) h = share;
        mu_Rect r = mu_rect(axis ? inner.x : (int)cursor, axis ? (int)cursor : inner.y, (int)w, (int)h);
        layout(a, i, r, intersect(n->clip, inner));
        cursor += (axis ? h : w) + positive(n->w.gap);
    }
}

void fastc_init(App *a, mu_Context *ctx, const HostAPI *host) {
    memset(a, 0, sizeof(*a));
    a->host = host; a->text.size = 18; a->window.title = "FastC";
    a->ui = (UIStorage *)calloc(1, sizeof(UIStorage));
    if (!a->ui) ui_fail("allocation failed");
    a->ui->ctx = ctx;
    a->ui->next_lifetime = 1;
}

void fastc_reset_ui(App *a) {
    if (a->ui) {
        free(a->ui->undo.data);
        mu_Context *ctx = a->ui->ctx;
        U64 next = a->ui->next_lifetime ? a->ui->next_lifetime : 1;
        memset(a->ui, 0, sizeof(*a->ui));
        a->ui->ctx = ctx;
        a->ui->next_lifetime = next;
    }
}

void fastc_shutdown(App *a) {
    if (a->ui) free(a->ui->undo.data);
    free(a->ui);
    a->ui = NULL;
}

void fastc_begin(App *a, FrameInput *in, Arena *arena) {
    (void)arena;
    if (in) a->input = *in;
    UIStorage *u = a->ui;
    if (!u) return;
    undo_shortcuts(a);

    /* Swap pools: last completed tree becomes prior; fresh pool becomes current. */
    u->cur ^= 1;
    UITree *cur = cur_tree(u);
    UITree *prev = prev_tree(u);

    u->valid_previous = prev->count > 0 && !a->input.resized &&
                        u->screen_w == a->input.screen_w && u->screen_h == a->input.screen_h;
    u->hover = 0;
    if (!u->valid_previous) u->active = 0;
    if (u->valid_previous) {
        for (int i = prev->paint_count - 1; i >= 0; i--) {
            const UINode *p = &prev->nodes[prev->paint_order[i]];
            if ((p->w.flags & UI_INTERACTIVE) && !(p->w.flags & UI_DISABLED) &&
                inside(p->clip, a->input.mouse_x, a->input.mouse_y)) {
                u->hover = p->lifetime;
                break;
            }
            if ((p->w.flags & UI_FLOATING) && inside(p->clip, a->input.mouse_x, a->input.mouse_y))
                break;
        }
    }
    if (mouse_button_went_down(&a->input, MOUSE_BUTTON_LEFT)) {
        u->active = 0;
        u->focus = u->hover;
        if (u->undo.owner) undo_commit(a);
    }

    u->overlay_count = 0;
    u->depth = 0;
    u->sizes = 0;
    u->text_used = 0;
    u->in_frame = 1;
    cur->count = 1;
    cur->paint_count = 0;
    cur->duplicate_count = 0;

    UINode *root = &cur->nodes[0];
    memset(root, 0, sizeof(*root));
    root->kind = UI_KIND_ROOT;
    root->lifetime = 1;
    root->parent = -1;
    root->prev_match = prev->count > 0 ? 0 : -1;
    root->next_match = -1;
    root->w.padding = 10;
    root->w.gap = 6;
    root->progress = -1;

    u->scopes[0] = (UIScope){
        .cur_node = 0,
        .prior_node = prev->count > 0 ? 0 : -1,
        .prior_cursor = prev->count > 0 ? prev->nodes[0].first_child : 0,
    };
}

FrameOutput fastc_end(App *a) {
    if (!(a->text.size > 0)) a->text.size = 18;
    FrameOutput out = {0};
    out.did_draw = 1;
    out.want_continuous_redraw = !a->window.event_driven;
    out.font_px = a->text.size;
    out.window_title = a->window.title;
    out.window_size = a->window.size;
    UIStorage *u = a->ui;
    if (!u || !u->in_frame) return out;

    UITree *cur = cur_tree(u);
    intrinsic(a, 0, 0);
    intrinsic(a, 0, 1);
    mu_Rect screen = mu_rect(0, 0, Max(0, a->input.screen_w), Max(0, a->input.screen_h));
    layout(a, 0, screen, screen);

    mu_Context *ctx = u->ctx;
    if (ctx) {
        mu_begin(ctx);
        ctx->clip_stack.items[0] = screen;
        ctx->clip_stack.idx = 1;
        mu_draw_rect(ctx, screen, mu_color(27, 29, 34, 255));
    }

    cur->paint_count = 0;
    int active_alive = 0, focus_alive = 0;
    /* Keep paint and reverse hit-test order identical. */
    for (int layer = 0; layer < 2; layer++) {
        for (int i = 1; i < cur->count; i++) {
            UINode *n = &cur->nodes[i];
            if (n->floating != layer) continue;
            cur->paint_order[cur->paint_count++] = i;
            copy_short(n->label, sizeof(n->label), n->w.text);
            if (n->w.flags & UI_DISABLED) {
                if (u->active == n->lifetime) u->active = 0;
                if (u->focus == n->lifetime) u->focus = 0;
            } else {
                if (u->active && u->active == n->lifetime) active_alive = 1;
                if (u->focus && u->focus == n->lifetime) focus_alive = 1;
            }
            if (n->signal.hovered && !(n->w.flags & UI_DISABLED)) out.want_hand_cursor = 1;
            if (!ctx || n->clip.w <= 0 || n->clip.h <= 0) continue;
            mu_push_clip_rect(ctx, n->clip);
            mu_Color bg = n->w.background;
            if (n->signal.hovered && !(n->w.flags & UI_DISABLED)) {
                bg.r = (U8)Min(255, bg.r + 20);
                bg.g = (U8)Min(255, bg.g + 20);
                bg.b = (U8)Min(255, bg.b + 20);
            }
            if (n->w.flags & UI_DRAW_BACKGROUND) mu_draw_rect(ctx, n->rect, bg);
            if (n->progress >= 0) {
                mu_Rect r = n->rect;
                r.w = (int)(r.w * n->progress);
                mu_draw_rect(ctx, r, mu_color(55, 112, 165, 255));
            }
            if (n->w.text && *n->w.text)
                mu_draw_text(ctx, widget_font(&n->w), n->w.text, -1,
                             mu_vec2(n->rect.x + (int)n->w.padding, n->rect.y + (int)n->w.padding), n->w.color);
            if (n->kind == UI_KIND_TEXTBOX && u->focus == n->lifetime) {
                mu_Rect line = n->rect;
                line.y += line.h - 2; line.h = 2;
                mu_draw_rect(ctx, line, mu_color(100, 185, 255, 255));
            }
            if (n->w.custom_draw) {
                int first = u->overlay_count;
                n->w.custom_draw(a, n->rect, n->w.draw_data);
                draw_range(u, first, n->clip);
                u->overlay_count = first;
                mu_set_clip(ctx, screen);
            }
            mu_pop_clip_rect(ctx);
        }
    }
    if (ctx) { draw_range(u, 0, screen); mu_pop_clip_rect(ctx); mu_end(ctx); }

    if (!active_alive) u->active = 0;
    if (!focus_alive) u->focus = 0;
    if (mouse_button_went_up(&a->input, MOUSE_BUTTON_LEFT) || !mouse_button_is_held(&a->input, MOUSE_BUTTON_LEFT))
        u->active = 0;
    if (u->undo.owner && u->undo.owner != (u->undo.slider ? u->active : u->focus)) undo_commit(a);
    if (!u->undo.owner && !mouse_button_is_held(&a->input, MOUSE_BUTTON_LEFT)) undo_commit(a);

    u->in_frame = 0;
    u->screen_w = a->input.screen_w;
    u->screen_h = a->input.screen_h;
    return out;
}

int fastc_ui_duplicate_count(const App *a) {
    return (a && a->ui) ? cur_tree(a->ui)->duplicate_count : 0;
}

int fastc_widget_count(const App *a) {
    return (a && a->ui) ? cur_tree(a->ui)->paint_count : 0;
}

int fastc_widget_at(const App *a, int idx, const char **name, const char **label,
                    mu_Rect *rect, mu_Rect *clip, U32 *flags) {
    if (!a || !a->ui) return 0;
    const UITree *cur = cur_tree(a->ui);
    if (idx < 0 || idx >= cur->paint_count) return 0;
    const UINode *n = &cur->nodes[cur->paint_order[idx]];
    if (name)  *name  = n->name;
    if (label) *label = n->label;
    if (rect)  *rect  = n->rect;
    if (clip)  *clip  = n->clip;
    if (flags) *flags = n->w.flags;
    return 1;
}

int fastc_find_widget_center(const App *a, const char *query, int *out_x, int *out_y) {
    if (!a || !a->ui || !query || !query[0]) return 0;
    const UITree *cur = cur_tree(a->ui);
    for (int pass = 0; pass < 2; pass++) {
        for (int i = cur->paint_count - 1; i >= 0; i--) {
            const UINode *n = &cur->nodes[cur->paint_order[i]];
            if (!(n->w.flags & UI_INTERACTIVE) || (n->w.flags & UI_DISABLED)) continue;
            if (n->clip.w <= 0 || n->clip.h <= 0) continue;
            const char *cand = pass == 0 ? n->name : n->label;
            if (cand[0] && strcmp(cand, query) == 0) {
                if (out_x) *out_x = n->clip.x + n->clip.w / 2;
                if (out_y) *out_y = n->clip.y + n->clip.h / 2;
                return 1;
            }
        }
    }
    return 0;
}
