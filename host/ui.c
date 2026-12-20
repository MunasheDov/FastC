/* Hashless two-tree immediate UI (sibling-walk correspondence + monotonic
 * lifetime handles) emitting directly into FastC's pointer-free DrawStream. */
#define DRAW_STREAM_OPS
#include "fastc.h"
#include "oklab.h"
#include "guest_ipc.h"
#include "os.h"

extern void fastc_prof_begin(const char *name) __attribute__((weak));
extern void fastc_prof_end(void) __attribute__((weak));
static inline void ui_prof_begin(const char *name) { if (fastc_prof_begin) fastc_prof_begin(name); }
static inline void ui_prof_end(void)               { if (fastc_prof_end) fastc_prof_end(); }

#define UI_MAX_WIDGETS 2048
#define UI_MAX_SCOPES 64
#define UI_TEXT_BYTES (256 * 1024)
#define UI_OVERLAY_CHUNK 2048
#define UI_OVERLAY_CHUNKS_MAX 32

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
    UI_KIND_DROPDOWN,
} UIKind;

typedef struct {
    u8 kind; /* 0 = rect, 1 = text, 2 = icon */
    union {
        AppRect rect;
        struct {
            f32 x, y;
            DrawRect clip;
            DrawColor color;
            u32 flags;
            usize text_off;
        } text;
        struct {
            i32 id;
            DrawRect rect;
            DrawColor color;
        } icon;
    } u;
} UIOverlay;

typedef struct UINode {
    UIWidget w;
    u64 lifetime;
    u8 kind, claimed;
    char name[64];
    char label[64];
    int parent, row, floating;
    int first_child, last_child, next_sibling;
    int prev_match, next_match;
    f32 natural[2];
    DrawRect rect, clip, hit;
    UISignal signal;
    f32 progress;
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

enum { UNDO_SLOTS_LIMIT = 4097 }; /* slot 0 = primary + up to 4096 aux plugins */
typedef struct {
    u8 *state;
    usize size;
} UndoTarget;

typedef struct {
    UndoTarget *targets;
    int target_cap;
    u8 *data;
    usize capacity, cursor, end, used;
    u64 owner;
    int slider;
} Undo;

struct UIStorage {
    Undo undo;
    DrawStream *ds;
    Arena *frame_arena;
    void (*bound_reg)(void *, usize);
    UIOverlay *overlay_chunks[UI_OVERLAY_CHUNKS_MAX];
    int overlay_count;
    char *overlay_strings;
    usize overlay_text_used;
    usize overlay_text_cap;
    int in_custom_draw;
    int custom_first;
    usize custom_first_text;
    DrawRect custom_clip;
    UITree trees[2];
    int cur, in_frame;
    UIScope scopes[UI_MAX_SCOPES];
    int depth, sizes, font_px_depth, text_used, valid_previous;
    UISize widths[UI_MAX_SCOPES], heights[UI_MAX_SCOPES];
    f32 font_px_stack[UI_MAX_SCOPES];
    char strings[UI_TEXT_BYTES];
    u64 next_lifetime, active, focus, hover;
    int focus_is_text, hover_is_text, hover_is_slider;
    u64 scroll_wheel_lock_ns;
    f32 scroll_lock_x, scroll_lock_y;
    int ime_active, ime_x, ime_y, ime_h;
    u64 last_click_target, last_click_ns;
    f32 last_click_x, last_click_y;
    u64 tooltip_hover, tooltip_target;
    f32 tooltip_hover_sec, tooltip_warm_sec;
    int tooltip_visible;
    int forwarded_tooltip_theme;
    char explicit_tooltip[2048];
    char forwarded_tooltip[2048];
    char active_tooltip[2048];
    u64 dropdown_open;
    i32 dropdown_kbd;
    int dropdown_scroll;
    int dropdown_was_open;
    int dropdown_pinned;
    DrawRect dropdown_pin_trigger;
    DrawRect dropdown_pin_popup;
    f32 dropdown_pin_font_px;
    int pointer_in_floating;
    int pointer_in_popup;
    char pending_dropdown_path[256];
    i32 pending_dropdown_kbd;
    int pending_dropdown_scroll;
    DrawRect pending_dropdown_rect;
    char pending_focus_path[256];
    int screen_w, screen_h;
    i32 cursor_override;
    u64 tb_owner;
    int tb_caret;
    int tb_anchor;
    f32 tb_scroll_x;
    u64 tb_last_hash;
    int tb_dragging;
    int tb_click_count;
    u64 tb_click_ns;
    f32 tb_click_x;
    f32 tb_click_y;
};

#include "undo.h"

void fastc_register_bounds(App *app, void (*reg)(void *, usize)) {
    if (app && app->ui && reg) {
        app->ui->bound_reg = reg;
        reg(app->ui, sizeof(*app->ui));
        for (int c = 0; c < UI_OVERLAY_CHUNKS_MAX; c++) {
            if (app->ui->overlay_chunks[c]) {
                reg(app->ui->overlay_chunks[c], (usize)UI_OVERLAY_CHUNK * sizeof(UIOverlay));
            }
        }
    }
}

static void ui_fail(const char *message);
static DrawRect intersect(DrawRect a, DrawRect b);
static void draw_range(UIStorage *u, int first, DrawRect screen);

static UIOverlay *ui_overlay_slot(UIStorage *u, int index) {
    int chunk = index / UI_OVERLAY_CHUNK;
    int slot = index % UI_OVERLAY_CHUNK;
    if (chunk < 0 || chunk >= UI_OVERLAY_CHUNKS_MAX) ui_fail("overlay limit exceeded");
    if (!u->overlay_chunks[chunk]) {
        UIOverlay *buf = (UIOverlay *)os_mem_alloc((usize)UI_OVERLAY_CHUNK * sizeof(UIOverlay));
        if (!buf) ui_fail("overlay allocation failed");
        u->overlay_chunks[chunk] = buf;
        if (u->bound_reg) u->bound_reg(buf, (usize)UI_OVERLAY_CHUNK * sizeof(UIOverlay));
    }
    return &u->overlay_chunks[chunk][slot];
}

static void ui_free_overlays(UIStorage *u) {
    for (int c = 0; c < UI_OVERLAY_CHUNKS_MAX; c++) {
        os_mem_free(u->overlay_chunks[c]);
        u->overlay_chunks[c] = NULL;
    }
    os_mem_free(u->overlay_strings);
    u->overlay_strings = NULL;
    u->overlay_text_used = 0;
    u->overlay_text_cap = 0;
    u->overlay_count = 0;
}

static void ui_grow_overlay_text(UIStorage *u, usize need) {
    if (need <= u->overlay_text_cap) return;
    usize next = u->overlay_text_cap > 0 ? u->overlay_text_cap * 2 : 4096;
    while (next < need) next *= 2;
    char *buf = (char *)os_mem_alloc(next);
    if (!buf) ui_fail("overlay text allocation failed");
    if (u->overlay_strings && u->overlay_text_used > 0) {
        MemoryCopy(buf, u->overlay_strings, u->overlay_text_used);
    }
    os_mem_free(u->overlay_strings);
    u->overlay_strings = buf;
    u->overlay_text_cap = next;
}

static void flush_custom_overlays(UIStorage *u) {
    if (!u || !u->in_custom_draw) return;
    draw_range(u, u->custom_first, u->custom_clip);
    u->overlay_count = u->custom_first;
    u->overlay_text_used = u->custom_first_text;
}

void ui_blit_draw_stream(App *a, DrawRect bounds, const DrawStream *src) {
    if (!a || !a->ui || !src) return;
    UIStorage *u = a->ui;
    if (!u->in_custom_draw || !u->ds) return;
    flush_custom_overlays(u);
    DrawStream *ds = u->ds;
    DrawRect base_clip = intersect(bounds, u->custom_clip);
    if (base_clip.w <= 0 || base_clip.h <= 0) return;

    draw_stream_set_clip(ds, base_clip);
    DrawRect cur_clip = base_clip;
    for (u32 i = 0; i < src->cmd_count; ++i) {
        const DrawCmd *c = &src->cmds[i];
        switch (c->type) {
            case DRAW_CMD_CLIP: {
                DrawRect r = c->u.clip.rect;
                if (r.w >= DRAW_STREAM_UNCLIPPED || r.h >= DRAW_STREAM_UNCLIPPED) {
                    cur_clip = base_clip;
                } else {
                    r.x += bounds.x;
                    r.y += bounds.y;
                    cur_clip = intersect(r, base_clip);
                }
                draw_stream_set_clip(ds, cur_clip);
                break;
            }
            case DRAW_CMD_RECT: {
                if (cur_clip.w <= 0 || cur_clip.h <= 0) break;
                DrawRect r = c->u.rect.rect;
                r.x += bounds.x;
                r.y += bounds.y;
                draw_stream_rect_raw(ds, r, c->u.rect.color);
                break;
            }
            case DRAW_CMD_SDF: {
                if (cur_clip.w <= 0 || cur_clip.h <= 0) break;
                DrawSDFRect r = c->u.sdf.rect;
                r.x += (f32)bounds.x;
                r.y += (f32)bounds.y;
                draw_stream_sdf_raw(ds, r);
                break;
            }
            case DRAW_CMD_TEXT: {
                if (cur_clip.w <= 0 || cur_clip.h <= 0) break;
                if (!src->text || c->u.text.text_off + c->u.text.text_len > src->text_len) break;
                DrawVec2 pos = c->u.text.pos;
                pos.x += bounds.x;
                pos.y += bounds.y;
                f32 eff_px = (c->u.text.font_px > 0.0f) ? c->u.text.font_px : src->font_px;
                draw_stream_text_sized_raw(ds, c->u.text.font_tag, eff_px, pos, c->u.text.color,
                                           src->text + c->u.text.text_off, (i32)c->u.text.text_len);
                break;
            }
            case DRAW_CMD_ICON: {
                if (cur_clip.w <= 0 || cur_clip.h <= 0) break;
                DrawRect r = c->u.icon.rect;
                r.x += bounds.x;
                r.y += bounds.y;
                draw_stream_icon_raw(ds, c->u.icon.id, r, c->u.icon.color);
                break;
            }
            default: break;
        }
    }
    draw_stream_set_clip(ds, u->custom_clip);
}

AppRect *app_rect(App *a, f32 x, f32 y, f32 w, f32 h, DrawColor color) {
    UIStorage *u = a ? a->ui : NULL;
    if (!u || !u->in_frame) ui_fail("app_rect outside active frame");
    if (u->in_custom_draw && u->overlay_count >= UI_OVERLAY_CHUNK &&
        (u->overlay_count % UI_OVERLAY_CHUNK) == 0) {
        flush_custom_overlays(u);
    }
    UIOverlay *ov = ui_overlay_slot(u, u->overlay_count++);
    ov->kind = 0;
    ov->u.rect = (AppRect){x, y, w, h, {color, color, color, color}, {0}, 0, 1};
    return &ov->u.rect;
}

void ui_custom_draw(App *a, UIWidget *w, void (*fn)(App *, DrawRect bounds, void *data),
                    const void *data, usize data_size) {
    if (!a || !a->ui || !w) return;
    UIStorage *u = a->ui;
    if (!u->in_frame) ui_fail("ui_custom_draw outside active frame");
    w->custom_draw = fn;
    if (!data || data_size == 0) {
        w->draw_data = (void *)data;
        return;
    }
    void *copy = NULL;
    if (u->frame_arena && u->frame_arena->base && u->frame_arena->cap > 0) {
        copy = arena_push(u->frame_arena, data_size, 8, 0);
    }
    if (!copy) {
        usize aligned = ((usize)u->text_used + 7u) & ~(usize)7u;
        if (aligned + data_size > sizeof(u->strings)) ui_fail("custom_draw frame storage exhausted");
        copy = u->strings + aligned;
        u->text_used = (int)(aligned + data_size);
    }
    MemoryCopy(copy, data, data_size);
    w->draw_data = copy;
}

void app_text(App *a, f32 x, f32 y, DrawRect clip, DrawColor color, u32 flags, const char *fmt, ...) {
    UIStorage *u = a ? a->ui : NULL;
    if (!u || !u->in_frame) ui_fail("app_text outside active frame");
    if (u->in_custom_draw && u->ds) {
        flush_custom_overlays(u);
        if (u->custom_clip.w <= 0 || u->custom_clip.h <= 0) return;
        DrawRect text_clip = (clip.w > 0 && clip.h > 0)
                            ? intersect(clip, u->custom_clip)
                            : u->custom_clip;
        if (text_clip.w <= 0 || text_clip.h <= 0) return;
        char formatted[512];
        usize length = 0;
        if (fmt) {
            va_list args;
            va_start(args, fmt);
            length = cstr_vfmt(formatted, sizeof(formatted), fmt, args);
            va_end(args);
        } else {
            formatted[0] = '\0';
        }
        if (length == 0) return;
        i32 font_tag = (flags & UI_MONO) ? FONT_MONO
                     : (flags & UI_BOLD) ? 1
                     : 0;
        draw_stream_set_clip(u->ds, text_clip);
        if (length < sizeof(formatted)) {
            draw_stream_text_raw(u->ds, font_tag, draw_vec2((int)x, (int)y), color, formatted, (i32)length);
        } else {
            char *heap_buf = (char *)os_mem_alloc(length + 1);
            if (!heap_buf) ui_fail("app_text allocation failed");
            va_list args2;
            va_start(args2, fmt);
            cstr_vfmt(heap_buf, length + 1, fmt, args2);
            va_end(args2);
            draw_stream_text_raw(u->ds, font_tag, draw_vec2((int)x, (int)y), color, heap_buf, (i32)length);
            os_mem_free(heap_buf);
        }
        return;
    }
    if (!fmt) return;
    char probe[256];
    va_list ap;
    va_start(ap, fmt);
    usize n = cstr_vfmt(probe, sizeof(probe), fmt, ap);
    va_end(ap);
    if (n == 0) return;
    ui_grow_overlay_text(u, u->overlay_text_used + n + 1);
    usize off = u->overlay_text_used;
    char *dst = u->overlay_strings + off;
    if (n < sizeof(probe)) {
        MemoryCopy(dst, probe, n + 1);
    } else {
        va_list ap2;
        va_start(ap2, fmt);
        cstr_vfmt(dst, n + 1, fmt, ap2);
        va_end(ap2);
    }
    u->overlay_text_used += n + 1;
    UIOverlay *ov = ui_overlay_slot(u, u->overlay_count++);
    ov->kind = 1;
    ov->u.text.x = x;
    ov->u.text.y = y;
    ov->u.text.clip = clip;
    ov->u.text.color = color;
    ov->u.text.flags = flags;
    ov->u.text.text_off = off;
}

void app_icon(App *a, i32 icon_id, DrawRect rect, DrawColor color) {
    UIStorage *u = a ? a->ui : NULL;
    if (!u || !u->in_frame) ui_fail("app_icon outside active frame");
    if (icon_id <= UI_ICON_NONE || rect.w <= 0 || rect.h <= 0) return;
    if (u->in_custom_draw && u->ds) {
        flush_custom_overlays(u);
        if (u->custom_clip.w <= 0 || u->custom_clip.h <= 0) return;
        draw_stream_set_clip(u->ds, u->custom_clip);
        draw_stream_icon_raw(u->ds, icon_id, rect, color);
        return;
    }
    UIOverlay *ov = ui_overlay_slot(u, u->overlay_count++);
    ov->kind = 2;
    ov->u.icon.id = icon_id;
    ov->u.icon.rect = rect;
    ov->u.icon.color = color;
}

static void draw_range(UIStorage *u, int first, DrawRect screen) {
    DrawStream *ds = u->ds;
    if (!ds || first == u->overlay_count || screen.w <= 0 || screen.h <= 0) return;
    draw_stream_set_clip(ds, screen);
    for (int i = first; i < u->overlay_count; i++) {
        UIOverlay *ov = ui_overlay_slot(u, i);
        if (ov->kind == 0) {
            AppRect *r = &ov->u.rect;
            if (!(r->w > 0 && r->h > 0)) continue;
            draw_stream_set_clip(ds, screen);
            draw_stream_sdf_raw(ds, *r);
        } else if (ov->kind == 1 && u->overlay_strings && ov->u.text.text_off < u->overlay_text_used) {
            const char *txt = u->overlay_strings + ov->u.text.text_off;
            if (!txt[0]) continue;
            DrawRect tc = (ov->u.text.clip.w > 0 && ov->u.text.clip.h > 0)
                             ? intersect(ov->u.text.clip, screen)
                             : screen;
            if (tc.w <= 0 || tc.h <= 0) continue;
            i32 ftag = (ov->u.text.flags & UI_MONO) ? FONT_MONO
                     : (ov->u.text.flags & UI_BOLD) ? 1
                     : 0;
            draw_stream_set_clip(ds, tc);
            draw_stream_text_raw(ds, ftag, draw_vec2((int)ov->u.text.x, (int)ov->u.text.y),
                                 ov->u.text.color, txt, -1);
        } else if (ov->kind == 2 && ov->u.icon.id > UI_ICON_NONE) {
            draw_stream_set_clip(ds, screen);
            draw_stream_icon_raw(ds, ov->u.icon.id, ov->u.icon.rect, ov->u.icon.color);
        }
    }
}

UISize ui_px(f32 v) {
    UISize s = {UI_SIZE_PX, v};
    return s;
}
UISize ui_fill(void) {
    UISize s = {UI_SIZE_FILL, 1};
    return s;
}
UISize ui_percent(f32 v) {
    UISize s = {UI_SIZE_PERCENT, v};
    return s;
}
UISize ui_text_size(void) {
    UISize s = {UI_SIZE_TEXT, 0};
    return s;
}
UISize ui_children_size(void) {
    UISize s = {UI_SIZE_CHILDREN, 0};
    return s;
}

static f32 positive(f32 x) { return x > 0 ? x : 0; }
static DrawRect intersect(DrawRect a, DrawRect b) {
    int x = Max(a.x, b.x), y = Max(a.y, b.y);
    return draw_rect(x, y, Max(0, Min(a.x + a.w, b.x + b.w) - x),
                   Max(0, Min(a.y + a.h, b.y + b.h) - y));
}
static int inside(DrawRect r, f32 x, f32 y) {
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}
static void ui_fail(const char *message) {
    os_stderr_fmt("FastC UI: %s\n", message);
    os_abort();
}
static UINode *node(UIWidget *w) { return (UINode *)w; }
static UITree *cur_tree(UIStorage *u) { return &u->trees[u->cur]; }
static UITree *prev_tree(UIStorage *u) { return &u->trees[u->cur ^ 1]; }

static void copy_short(char *dst, usize cap, const char *src) {
    s8_copy_z(s8_from_cstr(src), dst, cap);
}

static void build_node_key_path(const UITree *tree, int idx, char out[256]) {
    out[0] = '\0';
    if (!tree || idx <= 0 || idx >= tree->count) return;
    int chain[UI_MAX_SCOPES + 2];
    int depth = 0;
    int cur = idx;
    while (cur > 0 && cur < tree->count && depth < UI_MAX_SCOPES + 2) {
        chain[depth++] = cur;
        int p = tree->nodes[cur].parent;
        if (p < 0 || p >= cur) break;
        cur = p;
    }
    StrBuf sb = sb_from_buf(out, 256);
    for (int i = depth - 1; i >= 0; --i) {
        int ni = chain[i];
        const UINode *n = &tree->nodes[ni];
        if (i != depth - 1) sb_char(&sb, '/');
        if (n->name[0]) {
            sb_cstr(&sb, n->name);
        } else {
            int ord = 0;
            int parent_idx = n->parent;
            if (parent_idx >= 0 && parent_idx < tree->count) {
                for (int s = tree->nodes[parent_idx].first_child; s && s != ni; s = tree->nodes[s].next_sibling) {
                    if (tree->nodes[s].kind == n->kind && !tree->nodes[s].name[0]) ord++;
                }
            }
            sb_fmt(&sb, "#%u:%d", (unsigned)n->kind, ord);
        }
    }
}

void fastc_ui_state_save(const App *a, UIStateSnapshot *out) {
    if (!out) return;
    MemoryZero(out, sizeof(*out));
    out->dropdown_kbd = -1;
    if (!a || !a->ui) return;
    const UIStorage *u = a->ui;
    const UITree *t = &u->trees[u->cur];
    if (t->count <= 1) t = &u->trees[u->cur ^ 1];

    if (u->dropdown_open != 0) {
        for (int i = 1; i < t->count; ++i) {
            if (t->nodes[i].lifetime == u->dropdown_open) {
                build_node_key_path(t, i, out->dropdown_path);
                out->dropdown_kbd = u->dropdown_kbd;
                out->dropdown_scroll = u->dropdown_scroll;
                out->dropdown_rect[0] = t->nodes[i].rect.x;
                out->dropdown_rect[1] = t->nodes[i].rect.y;
                out->dropdown_rect[2] = t->nodes[i].rect.w;
                out->dropdown_rect[3] = t->nodes[i].rect.h;
                break;
            }
        }
    } else if (u->pending_dropdown_path[0]) {
        copy_short(out->dropdown_path, sizeof(out->dropdown_path), u->pending_dropdown_path);
        out->dropdown_kbd = u->pending_dropdown_kbd;
        out->dropdown_scroll = u->pending_dropdown_scroll;
        out->dropdown_rect[0] = u->pending_dropdown_rect.x;
        out->dropdown_rect[1] = u->pending_dropdown_rect.y;
        out->dropdown_rect[2] = u->pending_dropdown_rect.w;
        out->dropdown_rect[3] = u->pending_dropdown_rect.h;
    }

    if (u->focus != 0) {
        for (int i = 1; i < t->count; ++i) {
            if (t->nodes[i].lifetime == u->focus) {
                build_node_key_path(t, i, out->focus_path);
                break;
            }
        }
    } else if (u->pending_focus_path[0]) {
        copy_short(out->focus_path, sizeof(out->focus_path), u->pending_focus_path);
    }
}

void fastc_ui_state_restore(App *a, const UIStateSnapshot *in) {
    if (!a || !a->ui) return;
    UIStorage *u = a->ui;
    u->pending_dropdown_path[0] = '\0';
    u->pending_dropdown_kbd = -1;
    u->pending_dropdown_scroll = 0;
    u->pending_dropdown_rect = draw_rect(0, 0, 0, 0);
    u->pending_focus_path[0] = '\0';
    if (!in) return;
    if (in->dropdown_path[0]) {
        copy_short(u->pending_dropdown_path, sizeof(u->pending_dropdown_path), in->dropdown_path);
        u->pending_dropdown_kbd = in->dropdown_kbd;
        u->pending_dropdown_scroll = Max(0, in->dropdown_scroll);
        u->pending_dropdown_rect = draw_rect(in->dropdown_rect[0], in->dropdown_rect[1],
                                           in->dropdown_rect[2], in->dropdown_rect[3]);
    }
    if (in->focus_path[0]) {
        copy_short(u->pending_focus_path, sizeof(u->pending_focus_path), in->focus_path);
    }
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
    MemoryZero(n, sizeof(*n));
    n->kind = (u8)kind;
    n->parent = sc->cur_node;
    n->row = row;
    n->progress = -1;
    n->prev_match = -1;
    n->next_match = -1;
    copy_short(n->name, sizeof(n->name), key);

    UINode *parent = &cur->nodes[sc->cur_node];
    if (n->name[0]) {
        for (int s = parent->first_child; s; s = cur->nodes[s].next_sibling) {
            if (cur->nodes[s].kind == n->kind && s8_eq(s8_from_cstr(cur->nodes[s].name), s8_from_cstr(n->name))) {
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
            if (!cand->claimed && cand->kind == n->kind && s8_eq(s8_from_cstr(cand->name), s8_from_cstr(n->name))) {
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

    if (u->pending_dropdown_path[0] && kind == UI_KIND_DROPDOWN) {
        char path[256];
        build_node_key_path(cur, index, path);
        if (s8_eq(s8_from_cstr(path), s8_from_cstr(u->pending_dropdown_path))) {
            u->dropdown_open = n->lifetime;
            u->dropdown_kbd = u->pending_dropdown_kbd;
            u->dropdown_scroll = u->pending_dropdown_scroll;
            u->dropdown_pinned = 0;
            u->dropdown_pin_font_px = 0.0f;
            u->pending_dropdown_path[0] = '\0';
        }
    }
    if (u->pending_focus_path[0] && interactive) {
        char path[256];
        build_node_key_path(cur, index, path);
        if (s8_eq(s8_from_cstr(path), s8_from_cstr(u->pending_focus_path))) {
            u->focus = n->lifetime;
            u->focus_is_text = (kind == UI_KIND_TEXTBOX) ? 1 : 0;
            u->pending_focus_path[0] = '\0';
        }
    }

    n->w.width = row >= 0 ? ui_children_size() : ui_text_size();
    n->w.height = row >= 0 ? ui_children_size() : ui_text_size();
    n->w.gap = 6;
    n->w.padding = interactive ? 6 : 0;
    const UITheme *t = ui_theme();
    n->w.color = t->text;
    n->w.background = t->control_bg;
    if (interactive) n->w.flags = UI_INTERACTIVE | UI_DRAW_BACKGROUND;
    if (u->sizes) {
        n->w.width = u->widths[u->sizes - 1];
        n->w.height = u->heights[u->sizes - 1];
    }
    if (u->font_px_depth > 0) {
        n->w.font_px = u->font_px_stack[u->font_px_depth - 1];
    }

    int was_interactive = interactive || (n->prev_match >= 0 && (prev->nodes[n->prev_match].w.flags & UI_INTERACTIVE));
    if (u->valid_previous && was_interactive && n->prev_match >= 0) {
        n->signal.hovered = (u->hover == n->lifetime);
        n->signal.pressed = n->signal.hovered && mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT);
        if (n->signal.pressed) {
            u64 now_ns = app->input.time_ns;
            f32 dx = app->input.mouse_x - u->last_click_x;
            f32 dy = app->input.mouse_y - u->last_click_y;
            if (u->last_click_target == n->lifetime &&
                now_ns >= u->last_click_ns &&
                (now_ns - u->last_click_ns) <= 400000000ULL &&
                (dx * dx + dy * dy) <= 36.0f) {
                n->signal.double_clicked = 1;
                u->last_click_target = 0;
            } else {
                u->last_click_target = n->lifetime;
                u->last_click_ns = now_ns;
                u->last_click_x = app->input.mouse_x;
                u->last_click_y = app->input.mouse_y;
            }
            u->active = n->lifetime;
            u->focus = n->lifetime;
            u->focus_is_text = (kind == UI_KIND_TEXTBOX) ? 1 : 0;
        }
        n->signal.held = (u->active == n->lifetime) && mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT);
        n->signal.clicked = n->signal.pressed;
        n->signal.middle_clicked = n->signal.hovered && mouse_button_went_down(&app->input, MOUSE_BUTTON_MIDDLE);
        n->signal.right_clicked = n->signal.hovered && mouse_button_went_down(&app->input, MOUSE_BUTTON_RIGHT);
    }
    return n;
}

static const char *format_text(App *a, const char *fmt, va_list ap) {
    UIStorage *u = a->ui;
    int left = UI_TEXT_BYTES - u->text_used;
    if (left < 1) ui_fail("UI text capacity exceeded");
    char *p = u->strings + u->text_used;
    int n = fmt ? (int)cstr_vfmt(p, (usize)left, fmt, ap) : 0;
    if (!fmt) *p = 0;
    if (n >= left) ui_fail("UI text capacity exceeded");
    u->text_used += n + 1;
    return p;
}

static UITheme g_ui_themes[UI_THEME_COUNT];
static UITheme g_ui_theme_active;
static UIThemeId g_ui_theme_id;
static int g_ui_theme_ready;

static f32 ui__sqrtf(f32 x) {
    if (x <= 0.0f) return 0.0f;
    u32 u = oklab__f2u(x);
    f32 y = oklab__u2f((u >> 1) + 0x1fc00000u);
    y = 0.5f * (y + x / y);
    y = 0.5f * (y + x / y);
    y = 0.5f * (y + x / y);
    return y;
}

static DrawColor ui__oklab_uc(f32 L, f32 C, f32 ua, f32 ub, u8 alpha) {
    return oklab_to_srgb((Oklab){ .L = L, .a = C * ua, .b = C * ub }, alpha);
}

static void ui_init_themes(void) {
    if (g_ui_theme_ready) return;
    g_ui_theme_ready = 1;
    const f32 deg = 3.14159265f / 180.0f;
    f32 h_cool = 248.0f * deg;
    f32 h_act  = 244.0f * deg;
    f32 h_red  = 24.0f  * deg;
    f32 h_ok   = 152.0f * deg;
    f32 h_warn = 78.0f  * deg;
    f32 h_warm = 86.0f  * deg;
    f32 h_ink  = 250.0f * deg;
    f32 h_mid  = 258.0f * deg;
    f32 h_hc   = 225.0f * deg;

    g_ui_themes[UI_THEME_SLATE_DARK] = (UITheme){
        .canvas_bg         = oklch_to_srgb(0.165f, 0.010f, h_cool, 255),
        .panel_bg          = oklch_to_srgb(0.205f, 0.011f, h_cool, 255),
        .sunken_bg         = oklch_to_srgb(0.180f, 0.010f, h_cool, 255),
        .chrome_bg         = oklch_to_srgb(0.232f, 0.012f, h_cool, 255),
        .chrome_active_bg  = oklch_to_srgb(0.268f, 0.020f, h_act,  255),
        .control_bg        = oklch_to_srgb(0.265f, 0.013f, h_cool, 255),
        .control_hot_bg    = oklch_to_srgb(0.315f, 0.016f, h_cool, 255),
        .control_active_bg = oklch_to_srgb(0.238f, 0.014f, h_cool, 255),
        .primary_bg        = oklch_to_srgb(0.345f, 0.056f, h_act,  255),
        .primary_hot_bg    = oklch_to_srgb(0.395f, 0.066f, h_act,  255),
        .primary_border    = oklch_to_srgb(0.560f, 0.082f, h_act,  255),
        .danger_bg         = oklch_to_srgb(0.335f, 0.085f, h_red,  255),
        .danger_border     = oklch_to_srgb(0.540f, 0.125f, h_red,  255),
        .seam              = oklch_to_srgb(0.295f, 0.013f, h_cool, 255),
        .border            = oklch_to_srgb(0.355f, 0.015f, h_cool, 255),
        .border_hot        = oklch_to_srgb(0.455f, 0.022f, h_cool, 255),
        .focus_border      = oklch_to_srgb(0.565f, 0.078f, h_act,  255),
        .accent_fill       = oklch_to_srgb(0.460f, 0.072f, h_act,  255),
        .text              = oklch_to_srgb(0.915f, 0.008f, h_cool, 255),
        .text_muted        = oklch_to_srgb(0.700f, 0.012f, h_cool, 255),
        .text_dim          = oklch_to_srgb(0.500f, 0.010f, h_cool, 255),
        .popup_bg          = oklch_to_srgb(0.228f, 0.013f, h_cool, 255),
        .popup_border      = oklch_to_srgb(0.385f, 0.018f, h_cool, 255),
        .ok                = oklch_to_srgb(0.680f, 0.120f, h_ok,   255),
        .warn              = oklch_to_srgb(0.760f, 0.130f, h_warn, 255),
        .err               = oklch_to_srgb(0.640f, 0.165f, h_red,  255),
        .accent_subtle     = oklch_to_srgb(0.275f, 0.036f, h_act,  255),
        .row_hover         = oklch_to_srgb(0.245f, 0.012f, h_cool, 255),
        .row_selected      = oklch_to_srgb(0.295f, 0.044f, h_act,  255),
        .row_playing       = oklch_to_srgb(0.265f, 0.042f, h_ok,   255),
        .scrim             = draw_color(0, 0, 0, 140),
        .text_on_accent    = oklch_to_srgb(0.960f, 0.006f, h_act,  255),
        .is_light          = 0,
    };

    g_ui_themes[UI_THEME_PAPER_LIGHT] = (UITheme){
        .canvas_bg         = oklch_to_srgb(0.965f, 0.008f, h_warm, 255),
        .panel_bg          = oklch_to_srgb(0.985f, 0.005f, h_warm, 255),
        .sunken_bg         = oklch_to_srgb(0.935f, 0.010f, h_warm, 255),
        .chrome_bg         = oklch_to_srgb(0.925f, 0.009f, h_warm, 255),
        .chrome_active_bg  = oklch_to_srgb(0.875f, 0.022f, h_cool, 255),
        .control_bg        = oklch_to_srgb(0.955f, 0.007f, h_warm, 255),
        .control_hot_bg    = oklch_to_srgb(0.905f, 0.012f, h_warm, 255),
        .control_active_bg = oklch_to_srgb(0.860f, 0.016f, h_warm, 255),
        .primary_bg        = oklch_to_srgb(0.460f, 0.115f, h_cool, 255),
        .primary_hot_bg    = oklch_to_srgb(0.410f, 0.125f, h_cool, 255),
        .primary_border    = oklch_to_srgb(0.360f, 0.110f, h_cool, 255),
        .danger_bg         = oklch_to_srgb(0.480f, 0.155f, h_red,  255),
        .danger_border     = oklch_to_srgb(0.390f, 0.145f, h_red,  255),
        .seam              = oklch_to_srgb(0.870f, 0.010f, h_warm, 255),
        .border            = oklch_to_srgb(0.790f, 0.012f, h_warm, 255),
        .border_hot        = oklch_to_srgb(0.620f, 0.020f, h_warm, 255),
        .focus_border      = oklch_to_srgb(0.470f, 0.130f, h_cool, 255),
        .accent_fill       = oklch_to_srgb(0.480f, 0.120f, h_cool, 255),
        .text              = oklch_to_srgb(0.210f, 0.012f, h_ink,  255),
        .text_muted        = oklch_to_srgb(0.415f, 0.012f, h_ink,  255),
        .text_dim          = oklch_to_srgb(0.575f, 0.010f, h_ink,  255),
        .popup_bg          = oklch_to_srgb(0.990f, 0.004f, h_warm, 255),
        .popup_border      = oklch_to_srgb(0.740f, 0.012f, h_warm, 255),
        .ok                = oklch_to_srgb(0.480f, 0.125f, h_ok,   255),
        .warn              = oklch_to_srgb(0.580f, 0.135f, h_warn, 255),
        .err               = oklch_to_srgb(0.490f, 0.165f, h_red,  255),
        .accent_subtle     = oklch_to_srgb(0.905f, 0.032f, h_cool, 255),
        .row_hover         = oklch_to_srgb(0.925f, 0.009f, h_warm, 255),
        .row_selected      = oklch_to_srgb(0.880f, 0.042f, h_cool, 255),
        .row_playing       = oklch_to_srgb(0.905f, 0.042f, h_ok,   255),
        .scrim             = draw_color(30, 28, 24, 96),
        .text_on_accent    = oklch_to_srgb(0.985f, 0.004f, h_warm, 255),
        .is_light          = 1,
    };

    g_ui_themes[UI_THEME_MIDNIGHT] = (UITheme){
        .canvas_bg         = oklch_to_srgb(0.085f, 0.008f, h_mid,  255),
        .panel_bg          = oklch_to_srgb(0.130f, 0.010f, h_mid,  255),
        .sunken_bg         = oklch_to_srgb(0.065f, 0.007f, h_mid,  255),
        .chrome_bg         = oklch_to_srgb(0.155f, 0.012f, h_mid,  255),
        .chrome_active_bg  = oklch_to_srgb(0.205f, 0.025f, 252.0f * deg, 255),
        .control_bg        = oklch_to_srgb(0.195f, 0.013f, h_mid,  255),
        .control_hot_bg    = oklch_to_srgb(0.255f, 0.018f, h_mid,  255),
        .control_active_bg = oklch_to_srgb(0.165f, 0.014f, h_mid,  255),
        .primary_bg        = oklch_to_srgb(0.320f, 0.070f, 252.0f * deg, 255),
        .primary_hot_bg    = oklch_to_srgb(0.375f, 0.082f, 252.0f * deg, 255),
        .primary_border    = oklch_to_srgb(0.575f, 0.105f, 252.0f * deg, 255),
        .danger_bg         = oklch_to_srgb(0.305f, 0.095f, h_red,  255),
        .danger_border     = oklch_to_srgb(0.560f, 0.145f, h_red,  255),
        .seam              = oklch_to_srgb(0.230f, 0.012f, h_mid,  255),
        .border            = oklch_to_srgb(0.295f, 0.016f, h_mid,  255),
        .border_hot        = oklch_to_srgb(0.425f, 0.026f, h_mid,  255),
        .focus_border      = oklch_to_srgb(0.590f, 0.100f, 252.0f * deg, 255),
        .accent_fill       = oklch_to_srgb(0.465f, 0.092f, 252.0f * deg, 255),
        .text              = oklch_to_srgb(0.925f, 0.008f, h_mid,  255),
        .text_muted        = oklch_to_srgb(0.695f, 0.014f, h_mid,  255),
        .text_dim          = oklch_to_srgb(0.480f, 0.012f, h_mid,  255),
        .popup_bg          = oklch_to_srgb(0.145f, 0.012f, h_mid,  255),
        .popup_border      = oklch_to_srgb(0.340f, 0.020f, h_mid,  255),
        .ok                = oklch_to_srgb(0.700f, 0.130f, h_ok,   255),
        .warn              = oklch_to_srgb(0.780f, 0.140f, h_warn, 255),
        .err               = oklch_to_srgb(0.660f, 0.175f, h_red,  255),
        .accent_subtle     = oklch_to_srgb(0.215f, 0.040f, 252.0f * deg, 255),
        .row_hover         = oklch_to_srgb(0.175f, 0.013f, h_mid,  255),
        .row_selected      = oklch_to_srgb(0.245f, 0.052f, 252.0f * deg, 255),
        .row_playing       = oklch_to_srgb(0.215f, 0.048f, h_ok,   255),
        .scrim             = draw_color(0, 0, 0, 175),
        .text_on_accent    = oklch_to_srgb(0.970f, 0.005f, 252.0f * deg, 255),
        .is_light          = 0,
    };

    g_ui_themes[UI_THEME_HIGH_CONTRAST] = (UITheme){
        .canvas_bg         = draw_color(0, 0, 0, 255),
        .panel_bg          = draw_color(14, 14, 18, 255),
        .sunken_bg         = draw_color(6, 6, 8, 255),
        .chrome_bg         = draw_color(24, 24, 30, 255),
        .chrome_active_bg  = oklch_to_srgb(0.340f, 0.095f, h_hc,   255),
        .control_bg        = draw_color(32, 32, 38, 255),
        .control_hot_bg    = draw_color(52, 54, 64, 255),
        .control_active_bg = draw_color(22, 24, 30, 255),
        .primary_bg        = oklch_to_srgb(0.390f, 0.125f, h_hc,   255),
        .primary_hot_bg    = oklch_to_srgb(0.455f, 0.135f, h_hc,   255),
        .primary_border    = oklch_to_srgb(0.750f, 0.140f, h_hc,   255),
        .danger_bg         = oklch_to_srgb(0.380f, 0.145f, h_red,  255),
        .danger_border     = oklch_to_srgb(0.740f, 0.195f, h_red,  255),
        .seam              = draw_color(104, 108, 120, 255),
        .border            = draw_color(156, 160, 174, 255),
        .border_hot        = draw_color(235, 238, 245, 255),
        .focus_border      = oklch_to_srgb(0.840f, 0.145f, h_warn, 255),
        .accent_fill       = oklch_to_srgb(0.560f, 0.140f, h_hc,   255),
        .text              = draw_color(255, 255, 255, 255),
        .text_muted        = draw_color(218, 222, 230, 255),
        .text_dim          = draw_color(170, 174, 184, 255),
        .popup_bg          = draw_color(12, 12, 16, 255),
        .popup_border      = draw_color(210, 214, 224, 255),
        .ok                = oklch_to_srgb(0.800f, 0.175f, h_ok,   255),
        .warn              = oklch_to_srgb(0.865f, 0.165f, h_warn, 255),
        .err               = oklch_to_srgb(0.720f, 0.210f, h_red,  255),
        .accent_subtle     = oklch_to_srgb(0.260f, 0.065f, h_hc,   255),
        .row_hover         = draw_color(38, 40, 48, 255),
        .row_selected      = oklch_to_srgb(0.320f, 0.090f, h_hc,   255),
        .row_playing       = oklch_to_srgb(0.300f, 0.090f, h_ok,   255),
        .scrim             = draw_color(0, 0, 0, 210),
        .text_on_accent    = draw_color(255, 255, 255, 255),
        .is_light          = 0,
    };

    g_ui_theme_id = UI_THEME_SLATE_DARK;
    g_ui_theme_active = g_ui_themes[UI_THEME_SLATE_DARK];
}

const UITheme *ui_theme(void) {
    ui_init_themes();
    return &g_ui_theme_active;
}

const UITheme *ui_theme_preset(UIThemeId id) {
    ui_init_themes();
    if ((int)id < 0 || (int)id >= UI_THEME_COUNT) id = UI_THEME_SLATE_DARK;
    return &g_ui_themes[id];
}

const char *ui_theme_preset_name(UIThemeId id) {
    switch (id) {
        case UI_THEME_SLATE_DARK:    return "Slate Dark";
        case UI_THEME_PAPER_LIGHT:   return "Paper Light";
        case UI_THEME_MIDNIGHT:      return "Midnight";
        case UI_THEME_HIGH_CONTRAST: return "High Contrast";
        default:                     return "Slate Dark";
    }
}

UIThemeId ui_theme_active_id(void) {
    ui_init_themes();
    return g_ui_theme_id;
}

void ui_set_theme(const UITheme *theme) {
    ui_init_themes();
    if (!theme) return;
    g_ui_theme_active = *theme;
    for (int i = 0; i < UI_THEME_COUNT; i++) {
        if (theme == &g_ui_themes[i]) {
            g_ui_theme_id = (UIThemeId)i;
            break;
        }
    }
}

void ui_set_theme_preset(UIThemeId id) {
    ui_init_themes();
    if ((int)id < 0 || (int)id >= UI_THEME_COUNT) id = UI_THEME_SLATE_DARK;
    g_ui_theme_id = id;
    g_ui_theme_active = g_ui_themes[id];
}

UITheme ui_theme_with_accent(const UITheme *base, DrawColor accent) {
    ui_init_themes();
    UITheme out = base ? *base : g_ui_theme_active;
    Oklab lab = oklab_from_srgb(accent);
    f32 c = ui__sqrtf(lab.a * lab.a + lab.b * lab.b);
    f32 ua = c > 0.001f ? (lab.a / c) : 0.0f;
    f32 ub = c > 0.001f ? (lab.b / c) : 0.0f;
    f32 base_c = Clamp(0.0f, c, 0.22f);
    if (out.is_light) {
        out.primary_bg     = ui__oklab_uc(0.460f, Clamp(0.0f, base_c, 0.140f), ua, ub, 255);
        out.primary_hot_bg = ui__oklab_uc(0.405f, Clamp(0.0f, base_c * 1.08f, 0.155f), ua, ub, 255);
        out.primary_border = ui__oklab_uc(0.355f, Clamp(0.0f, base_c, 0.135f), ua, ub, 255);
        out.focus_border   = ui__oklab_uc(0.470f, Clamp(0.0f, base_c * 1.10f, 0.160f), ua, ub, 255);
        out.accent_fill    = ui__oklab_uc(0.480f, Clamp(0.0f, base_c, 0.150f), ua, ub, 255);
        out.accent_subtle  = ui__oklab_uc(0.905f, Clamp(0.0f, base_c * 0.30f, 0.042f), ua, ub, 255);
        out.row_selected   = ui__oklab_uc(0.875f, Clamp(0.0f, base_c * 0.38f, 0.055f), ua, ub, 255);
    } else {
        out.primary_bg     = ui__oklab_uc(0.345f, Clamp(0.0f, base_c * 0.72f, 0.095f), ua, ub, 255);
        out.primary_hot_bg = ui__oklab_uc(0.395f, Clamp(0.0f, base_c * 0.85f, 0.115f), ua, ub, 255);
        out.primary_border = ui__oklab_uc(0.560f, Clamp(0.0f, base_c, 0.145f), ua, ub, 255);
        out.focus_border   = ui__oklab_uc(0.585f, Clamp(0.0f, base_c * 1.05f, 0.155f), ua, ub, 255);
        out.accent_fill    = ui__oklab_uc(0.470f, Clamp(0.0f, base_c * 0.92f, 0.135f), ua, ub, 255);
        out.accent_subtle  = ui__oklab_uc(0.270f, Clamp(0.0f, base_c * 0.42f, 0.050f), ua, ub, 255);
        out.row_selected   = ui__oklab_uc(0.295f, Clamp(0.0f, base_c * 0.55f, 0.068f), ua, ub, 255);
    }
    Oklab pbg = oklab_from_srgb(out.primary_bg);
    out.text_on_accent = pbg.L > 0.65f
        ? ui__oklab_uc(0.180f, 0.008f, ua, ub, 255)
        : ui__oklab_uc(0.970f, 0.005f, ua, ub, 255);
    return out;
}

void ui_apply_role(UIWidget *w, UIRole role) {
    if (!w) return;
    w->role = (u8)role;
    const UITheme *t = ui_theme();
    if (role == UI_ROLE_QUIET) {
        w->flags &= ~(u32)(UI_RAISED | UI_SUNKEN);
        w->flags |= UI_DRAW_BACKGROUND;
        w->background = draw_color(0, 0, 0, 0);
        w->bg_hot = t->control_hot_bg;
        w->bg_active = t->control_active_bg;
        w->border = draw_color(0, 0, 0, 0);
        w->border_hot = t->border;
        w->color = t->text_muted;
        w->color_hot = t->text;
        w->radius = 3.0f;
    } else if (role == UI_ROLE_SECONDARY || role == UI_ROLE_DROPDOWN) {
        w->flags &= ~(u32)(UI_RAISED | UI_SUNKEN);
        w->flags |= UI_DRAW_BACKGROUND;
        w->background = t->control_bg;
        w->bg_hot = t->control_hot_bg;
        w->bg_active = t->control_active_bg;
        w->border = t->border;
        w->border_hot = t->border_hot;
        w->color = t->text;
        w->color_hot = t->text;
        w->radius = 3.0f;
    } else if (role == UI_ROLE_PRIMARY) {
        w->flags &= ~(u32)(UI_RAISED | UI_SUNKEN);
        w->flags |= UI_DRAW_BACKGROUND;
        w->background = t->primary_bg;
        w->bg_hot = t->primary_hot_bg;
        w->bg_active = t->is_light ? t->primary_border : t->control_active_bg;
        w->border = t->primary_border;
        w->border_hot = t->focus_border;
        w->color = t->text_on_accent;
        w->color_hot = t->text_on_accent;
        w->radius = 3.0f;
    } else if (role == UI_ROLE_DANGER) {
        w->flags &= ~(u32)(UI_RAISED | UI_SUNKEN);
        w->flags |= UI_DRAW_BACKGROUND;
        w->background = t->danger_bg;
        w->bg_hot = t->danger_border;
        w->bg_active = t->is_light ? t->danger_border : t->control_active_bg;
        w->border = t->danger_border;
        w->border_hot = t->danger_border;
        w->color = t->text_on_accent;
        w->color_hot = t->text_on_accent;
        w->radius = 3.0f;
    } else if (role == UI_ROLE_CHECKBOX) {
        w->flags &= ~(u32)(UI_RAISED | UI_SUNKEN);
        w->flags |= UI_DRAW_BACKGROUND | UI_DRAW_CHECKBOX | UI_ALIGN_LEFT;
        w->background = draw_color(0, 0, 0, 0);
        w->bg_hot = draw_color(t->control_hot_bg.r, t->control_hot_bg.g, t->control_hot_bg.b, 140);
        w->bg_active = t->control_active_bg;
        w->border = draw_color(0, 0, 0, 0);
        w->border_hot = draw_color(0, 0, 0, 0);
        w->color = t->text;
        w->color_hot = t->text;
        w->accent = t->focus_border;
        w->radius = 3.0f;
    } else if (role == UI_ROLE_PILL) {
        w->flags &= ~(u32)(UI_RAISED | UI_SUNKEN);
        w->flags |= UI_DRAW_BACKGROUND;
        w->background = t->chrome_bg;
        w->bg_hot = t->control_hot_bg;
        w->bg_active = t->control_active_bg;
        w->border = t->border;
        w->border_hot = t->border_hot;
        w->color = t->text_muted;
        w->color_hot = t->text;
        w->radius = 3.0f;
    }
}

UIWidget *ui_box(App *a, const char *key, u32 flags) {
    int is_row = (flags & UI_LAYOUT_ROW) ? 1 : 0;
    int inter = (flags & UI_INTERACTIVE) ? 1 : 0;
    UINode *n = build(a, is_row ? UI_KIND_ROW : UI_KIND_COLUMN, key, is_row, inter);
    if (!n) return NULL;
    n->w.flags |= flags;
    return &n->w;
}

UIWidget *ui_column(App *a, const char *key) {
    UINode *n = build(a, UI_KIND_COLUMN, key, 0, 0);
    return n ? &n->w : NULL;
}
UIWidget *ui_row(App *a, const char *key) {
    UINode *n = build(a, UI_KIND_ROW, key, 1, 0);
    if (n) n->w.flags |= UI_LAYOUT_ROW;
    return n ? &n->w : NULL;
}
UIWidget *ui_label(App *a, const char *key, const char *fmt, ...) {
    UINode *n = build(a, UI_KIND_LABEL, key, -1, 0);
    if (!n) return NULL;
    va_list ap;
    va_start(ap, fmt);
    n->w.text = format_text(a, fmt, ap);
    va_end(ap);
    return &n->w;
}
UIWidget *ui_button(App *a, const char *key, const char *fmt, ...) {
    UINode *n = build(a, UI_KIND_BUTTON, key, -1, 1);
    if (!n) return NULL;
    va_list ap;
    va_start(ap, fmt);
    n->w.text = format_text(a, fmt, ap);
    va_end(ap);
    return &n->w;
}
void ui_tooltip(App *a, UIWidget *w, const char *fmt, ...) {
    if (!a || !a->ui || !a->ui->in_frame || !w) return;
    va_list ap;
    va_start(ap, fmt);
    w->tooltip = format_text(a, fmt, ap);
    va_end(ap);
}
void ui_set_tooltip(App *a, const char *fmt, ...) {
    if (!a || !a->ui || !a->ui->in_frame) return;
    if (fmt) {
        va_list ap;
        va_start(ap, fmt);
        (void)cstr_vfmt(a->ui->explicit_tooltip, sizeof(a->ui->explicit_tooltip), fmt, ap);
        va_end(ap);
    } else {
        a->ui->explicit_tooltip[0] = '\0';
    }
}

void ui_forward_tooltip_themed(App *a, const char *text, i32 theme_id) {
    if (!a || !a->ui || !a->ui->in_frame) return;
    if (text && text[0]) {
        s8_copy_z(s8_from_cstr(text), a->ui->forwarded_tooltip, sizeof(a->ui->forwarded_tooltip));
        a->ui->forwarded_tooltip_theme = (int)theme_id;
    } else {
        a->ui->forwarded_tooltip[0] = '\0';
        a->ui->forwarded_tooltip_theme = -1;
    }
}

void ui_forward_tooltip(App *a, const char *text) {
    ui_forward_tooltip_themed(a, text, -1);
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
void ui_end(App *a) {
    UIStorage *u = a ? a->ui : NULL;
    if (!u || !u->in_frame || u->depth <= 0) ui_fail("unmatched ui_end");
    --u->depth;
}
void ui_push_size(App *a, UISize w, UISize h) {
    UIStorage *u = a ? a->ui : NULL;
    if (!u || !u->in_frame || u->sizes >= UI_MAX_SCOPES) ui_fail("size scope capacity exceeded");
    u->widths[u->sizes] = w;
    u->heights[u->sizes++] = h;
}
void ui_pop_size(App *a) {
    UIStorage *u = a ? a->ui : NULL;
    if (!u || !u->in_frame || u->sizes <= 0) ui_fail("unmatched ui_pop_size");
    --u->sizes;
}
void ui_push_font_px(App *a, f32 font_px) {
    UIStorage *u = a ? a->ui : NULL;
    if (!u || !u->in_frame || u->font_px_depth >= UI_MAX_SCOPES) ui_fail("excessive ui_push_font_px");
    u->font_px_stack[u->font_px_depth++] = font_px;
}
void ui_pop_font_px(App *a) {
    UIStorage *u = a ? a->ui : NULL;
    if (!u || !u->in_frame || u->font_px_depth <= 0) ui_fail("unmatched ui_pop_font_px");
    --u->font_px_depth;
}

UISignal ui_signal(App *a, UIWidget *w) {
    UISignal s = {0};
    (void)a;
    return w && !(w->flags & UI_DISABLED) ? node(w)->signal : s;
}
b32 ui_clicked(App *a, UIWidget *w) { return ui_signal(a, w).clicked; }
UIHandle ui_handle(App *a, UIWidget *w) {
    (void)a;
    return (UIHandle){ w ? node(w)->lifetime : 0 };
}
b32 ui_handle_alive(App *a, UIHandle h) {
    if (!a || !a->ui || !h.id) return 0;
    const UITree *cur = cur_tree(a->ui);
    for (int i = 1; i < cur->count; i++) {
        if (cur->nodes[i].lifetime == h.id) return 1;
    }
    return 0;
}

b32 ui_pointer_in_floating(App *a) {
    if (!a || !a->ui) return 0;
    const UIStorage *u = a->ui;
    return (u->pointer_in_floating || u->dropdown_open != 0 || u->dropdown_was_open) ? 1 : 0;
}

b32 ui_pointer_in_popup(App *a) {
    if (!a || !a->ui) return 0;
    const UIStorage *u = a->ui;
    return (u->pointer_in_popup || u->dropdown_open != 0 || u->dropdown_was_open) ? 1 : 0;
}

b32 ui_dropdown_is_open(App *a) {
    if (!a || !a->ui) return 0;
    const UIStorage *u = a->ui;
    return (u->dropdown_open != 0 || u->dropdown_was_open) ? 1 : 0;
}

void ui_dropdown_toggle(App *a, UIWidget *w) {
    if (!a || !a->ui || !w || (w->flags & UI_DISABLED)) return;
    UIStorage *u = a->ui;
    UINode *n = node(w);
    if (u->dropdown_open == n->lifetime) {
        u->dropdown_open = 0;
        u->dropdown_kbd = -1;
        u->dropdown_scroll = 0;
        u->dropdown_pinned = 0;
        u->dropdown_pin_font_px = 0.0f;
    } else {
        u->dropdown_open = n->lifetime;
        u->dropdown_kbd = -1;
        u->dropdown_scroll = 0;
        u->dropdown_pinned = 0;
        u->dropdown_pin_font_px = 0.0f;
    }
}

b32 ui_hover_is_slider(App *a) {
    if (!a || !a->ui) return 0;
    return a->ui->hover_is_slider ? 1 : 0;
}

void ui_scroll_claim_wheel(App *a) {
    if (!a || !a->ui) return;
    UIStorage *u = a->ui;
    u64 now = a->input.time_ns;
    u->scroll_wheel_lock_ns = (now > 0u) ? (now + 350000000ULL) : 350000000ULL;
    u->scroll_lock_x = a->input.mouse_x;
    u->scroll_lock_y = a->input.mouse_y;
}

b32 ui_scroll_wheel_locked(App *a) {
    if (!a || !a->ui) return 0;
    const UIStorage *u = a->ui;
    if (u->scroll_wheel_lock_ns == 0u) return 0;
    return (a->input.time_ns < u->scroll_wheel_lock_ns) ? 1 : 0;
}

b32 ui_has_hover(App *a) {
    return (a && a->ui && a->ui->hover != 0) ? 1 : 0;
}

b32 ui_has_focus(App *a) {
    return (a && a->ui && a->ui->focus != 0) ? 1 : 0;
}

b32 ui_has_text_focus(App *a) {
    return (a && a->ui && a->ui->focus != 0 && a->ui->focus_is_text) ? 1 : 0;
}

b32 ui_is_focused(App *a, UIWidget *w) {
    return (a && a->ui && w && a->ui->focus != 0 && a->ui->focus == node(w)->lifetime) ? 1 : 0;
}

void ui_set_root_padding(App *a, f32 pad) {
    if (!a || !a->ui || !a->ui->in_frame) return;
    UITree *cur = cur_tree(a->ui);
    if (cur->count > 0) cur->nodes[0].w.padding = pad > 0.0f ? pad : 0.0f;
}

void ui_set_cursor(App *a, i32 cursor) {
    if (!a || !a->ui || !a->ui->in_frame) return;
    if (cursor < UI_CURSOR_DEFAULT || cursor >= UI_CURSOR_COUNT) cursor = UI_CURSOR_DEFAULT;
    a->ui->cursor_override = cursor;
}

static void widget_text(App *a, UIWidget *w, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    w->text = format_text(a, fmt, ap);
    va_end(ap);
}

UIWidget *ui_checkbox(App *a, const char *key, b32 *v, const char *label) {
    UIWidget *w = &build(a, UI_KIND_CHECKBOX, key, -1, 1)->w;
    if (ui_clicked(a, w)) {
        undo_push(a, v, sizeof(*v));
        *v = !*v;
        undo_commit(a);
        node(w)->signal.changed = 1;
    }
    ui_apply_role(w, UI_ROLE_CHECKBOX);
    w->pad_x = 5.0f;
    w->pad_y = 2.0f;
    if (*v) w->flags |= UI_CHECKED;
    else w->flags &= ~(u32)UI_CHECKED;
    widget_text(a, w, "%s", label ? label : "");
    return w;
}

UIWidget *ui_slider(App *a, const char *key, f32 *v, f32 low, f32 high) {
    UINode *n = build(a, UI_KIND_SLIDER, key, -1, 1);
    UIWidget *w = &n->w;
    if (!a->ui->sizes) w->width = ui_px(180);
    if ((n->signal.hovered || n->signal.held) && !(w->flags & UI_DISABLED)) {
        ui_set_cursor(a, n->signal.held ? UI_CURSOR_GRABBING : UI_CURSOR_GRAB);
    }
    if ((n->signal.held || n->signal.pressed) && n->prev_match >= 0) {
        const UINode *pn = &prev_tree(a->ui)->nodes[n->prev_match];
        DrawRect r = pn->rect;
        f32 inset = (r.w > 16) ? 4.0f : 2.0f;
        f32 span = (f32)r.w - inset * 2.0f;
        f32 t = span > 0.0f ? (a->input.mouse_x - ((f32)r.x + inset)) / span : 0.0f;
        f32 next = low + Clamp(0, t, 1) * (high - low);
        if (next != *v) {
            undo_track(a, n->lifetime, 1, v, sizeof(*v));
            n->signal.changed = 1;
            *v = next;
        }
    } else if (n->signal.hovered && a->input.wheel_y != 0.0f && high > low &&
               n->prev_match >= 0 && !ui_scroll_wheel_locked(a)) {
        const UINode *pn = &prev_tree(a->ui)->nodes[n->prev_match];
        if (!(pn->w.flags & UI_DISABLED)) {
            b32 fine = (a->input.modifiers & MODIFIER_SHIFT) != 0 || key_is_held(&a->input, KEY_SHIFT);
            f32 step = (high - low) * (fine ? 0.01f : 0.05f);
            f32 next = Clamp(low, *v + a->input.wheel_y * step, high);
            if (next != *v) {
                undo_track(a, n->lifetime, 1, v, sizeof(*v));
                n->signal.changed = 1;
                *v = next;
            }
            a->input.wheel_y = 0.0f;
        }
    }
    widget_text(a, w, "%.2f", (double)*v);
    n->progress = high > low ? Clamp(0, (*v - low) / (high - low), 1) : 0;
    return w;
}

UIWidget *ui_progress(App *a, const char *key, f32 v) {
    UINode *n = build(a, UI_KIND_PROGRESS, key, -1, 0);
    if (!n) return NULL;
    UIWidget *w = &n->w;
    w->text = "";
    w->flags |= UI_DRAW_BACKGROUND;
    w->width = ui_px(180);
    w->height = ui_px(20);
    n->progress = Clamp(0, v, 1);
    return w;
}

static i32 widget_font(const UIWidget *w);
static f32 widget_font_px(const App *a, const UIWidget *w);
static f32 measure_str(App *a, const UIWidget *w, const char *s, int len);
static f32 widget_pad_x(const UIWidget *w);

static u64 tb_hash_str(const char *s, int len) {
    u64 h = 14695981039346656037ULL;
    for (int i = 0; i < len; ++i) {
        h ^= (u64)(u8)s[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static int tb_clamp_utf8(const char *buf, int len, int pos) {
    if (pos <= 0) return 0;
    if (pos >= len) return len;
    while (pos > 0 && ((u8)buf[pos] & 0xc0) == 0x80) pos--;
    return pos;
}

static int tb_prev_cp(const char *buf, int pos) {
    if (pos <= 0) return 0;
    pos--;
    while (pos > 0 && ((u8)buf[pos] & 0xc0) == 0x80) pos--;
    return pos;
}

static int tb_next_cp(const char *buf, int len, int pos) {
    if (pos >= len) return len;
    pos++;
    while (pos < len && ((u8)buf[pos] & 0xc0) == 0x80) pos++;
    return pos;
}

static int tb_char_class(u8 c) {
    if (c == ' ' || c == '\t') return 0;
    if (c >= 0x80 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '_') return 1;
    return 2;
}

static int tb_prev_word(const char *buf, int pos) {
    pos = tb_clamp_utf8(buf, pos, pos);
    while (pos > 0) {
        int p = tb_prev_cp(buf, pos);
        if (tb_char_class((u8)buf[p]) != 0) break;
        pos = p;
    }
    if (pos <= 0) return 0;
    int cls = tb_char_class((u8)buf[tb_prev_cp(buf, pos)]);
    while (pos > 0) {
        int p = tb_prev_cp(buf, pos);
        if (tb_char_class((u8)buf[p]) != cls) break;
        pos = p;
    }
    return pos;
}

static int tb_next_word(const char *buf, int len, int pos) {
    pos = tb_clamp_utf8(buf, len, pos);
    if (pos >= len) return len;
    int cls = tb_char_class((u8)buf[pos]);
    while (pos < len && tb_char_class((u8)buf[pos]) == cls) {
        pos = tb_next_cp(buf, len, pos);
    }
    while (pos < len && tb_char_class((u8)buf[pos]) == 0) {
        pos = tb_next_cp(buf, len, pos);
    }
    return pos;
}

static void tb_word_bounds(const char *buf, int len, int pos, int *out_lo, int *out_hi) {
    if (len <= 0) {
        *out_lo = 0;
        *out_hi = 0;
        return;
    }
    int p = tb_clamp_utf8(buf, len, pos);
    if (p >= len) p = tb_prev_cp(buf, len);
    int cls = tb_char_class((u8)buf[p]);
    int lo = p;
    while (lo > 0) {
        int prev = tb_prev_cp(buf, lo);
        if (tb_char_class((u8)buf[prev]) != cls) break;
        lo = prev;
    }
    int hi = tb_next_cp(buf, len, p);
    while (hi < len && tb_char_class((u8)buf[hi]) == cls) {
        hi = tb_next_cp(buf, len, hi);
    }
    *out_lo = lo;
    *out_hi = hi;
}

static int tb_hit_test(App *a, const UIWidget *ref_w, const char *buf, int len, f32 rel_x) {
    if (rel_x <= 0.0f || len <= 0) return 0;
    int offs[513];
    int count = 0;
    int p = 0;
    while (p < len && count < 512) {
        offs[count++] = p;
        p = tb_next_cp(buf, len, p);
    }
    offs[count] = p;
    if (p == len) {
        f32 total_w = measure_str(a, ref_w, buf, len);
        if (rel_x >= total_w) return len;
        int lo = 0, hi = count;
        while (lo + 1 < hi) {
            int mid = (lo + hi) / 2;
            f32 mx = measure_str(a, ref_w, buf, offs[mid]);
            if (mx <= rel_x) lo = mid;
            else hi = mid;
        }
        f32 x0 = measure_str(a, ref_w, buf, offs[lo]);
        f32 x1 = measure_str(a, ref_w, buf, offs[lo + 1]);
        return (rel_x < (x0 + x1) * 0.5f) ? offs[lo] : offs[lo + 1];
    }
    f32 prev_x = 0.0f;
    for (int pos = 0; pos < len;) {
        int next = tb_next_cp(buf, len, pos);
        f32 x1 = measure_str(a, ref_w, buf, next);
        if (rel_x < (prev_x + x1) * 0.5f) return pos;
        prev_x = x1;
        pos = next;
    }
    return len;
}

static void tb_delete_range(char *buf, int *len_io, int lo, int hi) {
    int len = *len_io;
    if (lo < 0) lo = 0;
    if (hi > len) hi = len;
    if (hi <= lo) return;
    MemoryMove(buf + lo, buf + hi, (usize)(len - hi + 1));
    *len_io = len - (hi - lo);
}

void ui_focus(App *a, UIWidget *w) {
    a->ui->focus = (w && node(w)->kind == UI_KIND_TEXTBOX && !(w->flags & UI_DISABLED)) ? node(w)->lifetime : 0;
    a->ui->focus_is_text = (a->ui->focus != 0) ? 1 : 0;
    a->ui->tb_dragging = 0;
}

UIWidget *ui_textbox(App *a, const char *key, char *buf, i32 cap) {
    if (!buf || cap <= 0) ui_fail("textbox requires a buffer and positive capacity");
    int length = 0;
    while (length < cap && buf[length]) length++;
    if (length == cap) ui_fail("textbox buffer is not terminated within capacity");
    UINode *n = build(a, UI_KIND_TEXTBOX, key, -1, 1);
    UIWidget *w = &n->w;
    w->flags |= UI_FOCUS_UNDERLINE;
    widget_text(a, w, "%s", buf);
    if (!a->ui->sizes) w->width = ui_px(220);
    int enabled = 1;
    if (n->prev_match >= 0) enabled = !(prev_tree(a->ui)->nodes[n->prev_match].w.flags & UI_DISABLED);
    UIStorage *u = a->ui;
    if (u->focus == n->lifetime && enabled) {
        int len = length;
        u64 cur_hash = tb_hash_str(buf, len);
        if (u->tb_owner != n->lifetime) {
            u->tb_owner = n->lifetime;
            u->tb_caret = len;
            u->tb_anchor = len;
            u->tb_scroll_x = 0.0f;
            u->tb_dragging = 0;
            u->tb_click_count = 0;
            u->tb_last_hash = cur_hash;
        } else if (cur_hash != u->tb_last_hash) {
            /* Buffer was mutated externally (e.g. undo, folder completion, or reset). */
            u->tb_caret = len;
            u->tb_anchor = len;
            u->tb_dragging = 0;
            u->tb_last_hash = cur_hash;
        }
        u->tb_caret = tb_clamp_utf8(buf, len, u->tb_caret);
        u->tb_anchor = tb_clamp_utf8(buf, len, u->tb_anchor);

        int ctrl = ((a->input.modifiers & MODIFIER_CTRL) != 0 || key_is_held(&a->input, KEY_CTRL)) &&
                   !((a->input.modifiers & MODIFIER_ALT) != 0 || key_is_held(&a->input, KEY_ALT));
        int shift = (a->input.modifiers & MODIFIER_SHIFT) != 0 || key_is_held(&a->input, KEY_SHIFT);

        /* Mouse click / double-click / triple-click / drag selection. */
        if (n->prev_match >= 0) {
            const UINode *pn = &prev_tree(u)->nodes[n->prev_match];
            f32 pad_x = widget_pad_x(&pn->w);
            f32 inner_l = (f32)pn->rect.x + pad_x;
            f32 inner_r = (f32)(pn->rect.x + pn->rect.w) - pad_x;
            if (n->signal.pressed) {
                f32 rel_x = a->input.mouse_x - (inner_l - u->tb_scroll_x);
                int hit = tb_hit_test(a, &pn->w, buf, len, rel_x);
                u64 now_ns = a->input.time_ns;
                f32 dx = a->input.mouse_x - u->tb_click_x;
                f32 dy = a->input.mouse_y - u->tb_click_y;
                if (u->tb_click_count > 0 && now_ns >= u->tb_click_ns &&
                    (now_ns - u->tb_click_ns) <= 400000000ULL &&
                    (dx * dx + dy * dy) <= 36.0f && !shift) {
                    u->tb_click_count = (u->tb_click_count % 3) + 1;
                } else {
                    u->tb_click_count = 1;
                }
                u->tb_click_ns = now_ns;
                u->tb_click_x = a->input.mouse_x;
                u->tb_click_y = a->input.mouse_y;
                if (u->tb_click_count == 2) {
                    int wlo = hit, whi = hit;
                    tb_word_bounds(buf, len, hit, &wlo, &whi);
                    u->tb_anchor = wlo;
                    u->tb_caret = whi;
                    u->tb_dragging = 0;
                } else if (u->tb_click_count == 3) {
                    u->tb_anchor = 0;
                    u->tb_caret = len;
                    u->tb_dragging = 0;
                } else if (shift) {
                    u->tb_caret = hit;
                    u->tb_dragging = 1;
                } else {
                    u->tb_caret = hit;
                    u->tb_anchor = hit;
                    u->tb_dragging = 1;
                }
            } else if (u->tb_dragging) {
                if (mouse_button_is_held(&a->input, MOUSE_BUTTON_LEFT)) {
                    int moved = (a->input.mouse_dx != 0.0f || a->input.mouse_dy != 0.0f);
                    int out_l = (a->input.mouse_x < inner_l);
                    int out_r = (a->input.mouse_x > inner_r);
                    if (moved || out_l || out_r) {
                        if (out_l) u->tb_scroll_x = Max(0.0f, u->tb_scroll_x - Max(4.0f, (inner_l - a->input.mouse_x) * 0.25f));
                        else if (out_r) u->tb_scroll_x += Max(4.0f, (a->input.mouse_x - inner_r) * 0.25f);
                        f32 rel_x = a->input.mouse_x - (inner_l - u->tb_scroll_x);
                        u->tb_caret = tb_hit_test(a, &pn->w, buf, len, rel_x);
                    }
                } else {
                    u->tb_dragging = 0;
                }
            }
        } else if (!mouse_button_is_held(&a->input, MOUSE_BUTTON_LEFT)) {
            u->tb_dragging = 0;
        }

        /* Select all / Copy / Cut shortcuts. */
        if (ctrl && key_went_down(&a->input, 'a')) {
            u->tb_anchor = 0;
            u->tb_caret = len;
            u->tb_dragging = 0;
        }
        int sel_lo = Min(u->tb_caret, u->tb_anchor);
        int sel_hi = Max(u->tb_caret, u->tb_anchor);
        int has_sel = (sel_hi > sel_lo);
        if (ctrl && has_sel && (key_went_down(&a->input, 'c') || key_went_down(&a->input, 'x'))) {
            int is_cut = key_went_down(&a->input, 'x');
            if (a->host && a->host->set_clipboard) {
                int cn = sel_hi - sel_lo;
                char stack_clip[4096];
                char *clip = stack_clip;
                if (cn >= (int)sizeof(stack_clip)) {
                    clip = (char *)os_mem_alloc((usize)cn + 1);
                    if (!clip) {
                        clip = stack_clip;
                        cn = (int)sizeof(stack_clip) - 1;
                    }
                }
                MemoryCopy(clip, buf + sel_lo, (usize)cn);
                clip[cn] = '\0';
                a->host->set_clipboard(clip);
                if (clip != stack_clip) os_mem_free(clip);
            }
            if (is_cut) {
                undo_track(a, n->lifetime, 0, buf, cap);
                tb_delete_range(buf, &len, sel_lo, sel_hi);
                u->tb_caret = sel_lo;
                u->tb_anchor = sel_lo;
                n->signal.changed = 1;
                has_sel = 0;
                sel_lo = sel_hi = u->tb_caret;
            }
            u->tb_dragging = 0;
        }

        /* Caret movement & Shift-selection. */
        if (key_went_down(&a->input, KEY_LEFT) || key_repeat(&a->input, KEY_LEFT)) {
            u->tb_dragging = 0;
            if (!shift && has_sel && !ctrl) {
                u->tb_caret = sel_lo;
                u->tb_anchor = sel_lo;
            } else {
                u->tb_caret = ctrl ? tb_prev_word(buf, u->tb_caret) : tb_prev_cp(buf, u->tb_caret);
                if (!shift) u->tb_anchor = u->tb_caret;
            }
        }
        if (key_went_down(&a->input, KEY_RIGHT) || key_repeat(&a->input, KEY_RIGHT)) {
            u->tb_dragging = 0;
            if (!shift && has_sel && !ctrl) {
                u->tb_caret = sel_hi;
                u->tb_anchor = sel_hi;
            } else {
                u->tb_caret = ctrl ? tb_next_word(buf, len, u->tb_caret) : tb_next_cp(buf, len, u->tb_caret);
                if (!shift) u->tb_anchor = u->tb_caret;
            }
        }
        if (key_went_down(&a->input, KEY_HOME)) {
            u->tb_dragging = 0;
            u->tb_caret = 0;
            if (!shift) u->tb_anchor = 0;
        }
        if (key_went_down(&a->input, KEY_END)) {
            u->tb_dragging = 0;
            u->tb_caret = len;
            if (!shift) u->tb_anchor = len;
        }

        /* Backspace / Delete. */
        sel_lo = Min(u->tb_caret, u->tb_anchor);
        sel_hi = Max(u->tb_caret, u->tb_anchor);
        has_sel = (sel_hi > sel_lo);
        if (key_went_down(&a->input, KEY_BACKSPACE) || key_repeat(&a->input, KEY_BACKSPACE)) {
            u->tb_dragging = 0;
            if (has_sel) {
                undo_track(a, n->lifetime, 0, buf, cap);
                tb_delete_range(buf, &len, sel_lo, sel_hi);
                u->tb_caret = sel_lo;
                u->tb_anchor = sel_lo;
                n->signal.changed = 1;
            } else if (u->tb_caret > 0) {
                int target = ctrl ? tb_prev_word(buf, u->tb_caret) : tb_prev_cp(buf, u->tb_caret);
                undo_track(a, n->lifetime, 0, buf, cap);
                tb_delete_range(buf, &len, target, u->tb_caret);
                u->tb_caret = target;
                u->tb_anchor = target;
                n->signal.changed = 1;
            }
        }
        sel_lo = Min(u->tb_caret, u->tb_anchor);
        sel_hi = Max(u->tb_caret, u->tb_anchor);
        has_sel = (sel_hi > sel_lo);
        if (key_went_down(&a->input, KEY_DELETE) || key_repeat(&a->input, KEY_DELETE)) {
            u->tb_dragging = 0;
            if (has_sel) {
                undo_track(a, n->lifetime, 0, buf, cap);
                tb_delete_range(buf, &len, sel_lo, sel_hi);
                u->tb_caret = sel_lo;
                u->tb_anchor = sel_lo;
                n->signal.changed = 1;
            } else if (u->tb_caret < len) {
                int target = ctrl ? tb_next_word(buf, len, u->tb_caret) : tb_next_cp(buf, len, u->tb_caret);
                undo_track(a, n->lifetime, 0, buf, cap);
                tb_delete_range(buf, &len, u->tb_caret, target);
                u->tb_anchor = u->tb_caret;
                n->signal.changed = 1;
            }
        }

        /* UTF-8 typed text / clipboard paste (replaces active selection if any). */
        u32 bytes = Min(a->input.text_len, (u32)HOST_TEXT_INPUT_MAX);
        if (bytes > 0) {
            u8 clean[HOST_TEXT_INPUT_MAX];
            u32 clean_len = 0;
            for (u32 i = 0; i < bytes;) {
                u8 ch = (u8)a->input.text[i];
                u32 size = ch < 0x80 ? 1 : ch >= 0xc2 && ch <= 0xdf ? 2 : ch >= 0xe0 && ch <= 0xef ? 3 : ch >= 0xf0 && ch <= 0xf4 ? 4 : 0;
                if (!size || ch < 32 || ch == 127) {
                    i++;
                    continue;
                }
                if (i + size > bytes) break;
                int valid = 1;
                for (u32 j = 1; j < size; j++) if (((u8)a->input.text[i + j] & 0xc0) != 0x80) valid = 0;
                if (size >= 3) {
                    u8 second = (u8)a->input.text[i + 1];
                    if ((ch == 0xe0 && second < 0xa0) || (ch == 0xed && second >= 0xa0) ||
                        (ch == 0xf0 && second < 0x90) || (ch == 0xf4 && second >= 0x90)) valid = 0;
                }
                if (!valid) {
                    i++;
                    continue;
                }
                if (clean_len + size > (u32)sizeof(clean)) break;
                MemoryCopy(clean + clean_len, a->input.text + i, size);
                clean_len += size;
                i += size;
            }
            if (clean_len > 0) {
                u->tb_dragging = 0;
                sel_lo = Min(u->tb_caret, u->tb_anchor);
                sel_hi = Max(u->tb_caret, u->tb_anchor);
                has_sel = (sel_hi > sel_lo);
                int avail = (cap - 1 - len) + (has_sel ? (sel_hi - sel_lo) : 0);
                /* Count how many complete UTF-8 codepoints from clean[] fit in avail. */
                u32 fit = 0;
                for (u32 i = 0; i < clean_len;) {
                    u8 ch = clean[i];
                    u32 size = ch < 0x80 ? 1 : ch <= 0xdf ? 2 : ch <= 0xef ? 3 : 4;
                    if (fit + size > (u32)Max(0, avail)) break;
                    fit += size;
                    i += size;
                }
                if (fit > 0 || has_sel) {
                    if (!n->signal.changed) undo_track(a, n->lifetime, 0, buf, cap);
                    if (has_sel) {
                        tb_delete_range(buf, &len, sel_lo, sel_hi);
                        u->tb_caret = sel_lo;
                        u->tb_anchor = sel_lo;
                    }
                    if (fit > 0) {
                        MemoryMove(buf + u->tb_caret + fit, buf + u->tb_caret, (usize)(len - u->tb_caret + 1));
                        MemoryCopy(buf + u->tb_caret, clean, fit);
                        len += (int)fit;
                        u->tb_caret += (int)fit;
                        u->tb_anchor = u->tb_caret;
                    }
                    n->signal.changed = 1;
                }
            }
        }
        buf[len] = 0;
        u->tb_last_hash = tb_hash_str(buf, len);
        w->text = buf;
        if (key_went_down(&a->input, KEY_ENTER)) undo_commit(a);
        if (key_went_down(&a->input, KEY_ESCAPE)) {
            u->focus = 0;
            u->focus_is_text = 0;
            u->tb_dragging = 0;
        }
    }
    return w;
}

static void dropdown_sep_draw(App *a, DrawRect b, void *data) {
    const char *title = (const char *)data;
    const UITheme *t = ui_theme();
    DrawColor line_col = t->seam;
    if (title && title[0]) {
        int len = (int)cstring8_length(title);
        f32 fpx = a->text.size > 0.0f ? a->text.size : 14.0f;
        f32 tw = ui_measure_text(a, FONT_REGULAR, title, len);
        int tx = b.x + 8;
        int th = (int)(fpx * 1.16f + 0.5f);
        int ty = b.y + Max(0, (b.h - th) / 2);
        app_text(a, (f32)tx, (f32)ty, b, t->text_muted, 0, "%s", title);
        int lx = tx + (int)(tw + 0.5f) + 8;
        int lw = (b.x + b.w - 6) - lx;
        if (lw > 4) {
            app_rect(a, (f32)lx, (f32)(b.y + b.h / 2), (f32)lw, 1.0f, line_col);
        }
    } else {
        int lw = Max(0, b.w - 12);
        if (lw > 0) {
            app_rect(a, (f32)(b.x + 6), (f32)(b.y + b.h / 2), (f32)lw, 1.0f, line_col);
        }
    }
}

static UIWidget *ui_dropdown_impl(App *a, const char *key, i32 *value, i32 *preview,
                                  const char *const *options,
                                  const char *const *option_tooltips, i32 count,
                                  const UIDropdownSection *section);

UIWidget *ui_dropdown(App *a, const char *key, i32 *value, i32 *preview,
                      const char *const *options, i32 count) {
    return ui_dropdown_impl(a, key, value, preview, options, NULL, count, NULL);
}

UIWidget *ui_dropdown_tips(App *a, const char *key, i32 *value, i32 *preview_out,
                           const char *const *options,
                           const char *const *option_tooltips, i32 count) {
    return ui_dropdown_impl(a, key, value, preview_out, options, option_tooltips, count, NULL);
}

UIWidget *ui_dropdown_ex(App *a, const char *key, i32 *value, i32 *preview,
                         const char *const *options, i32 count,
                         const UIDropdownSection *section) {
    return ui_dropdown_impl(a, key, value, preview, options, NULL, count, section);
}

static UIWidget *ui_dropdown_impl(App *a, const char *key, i32 *value, i32 *preview,
                                  const char *const *options,
                                  const char *const *option_tooltips, i32 count,
                                  const UIDropdownSection *section) {
    if (!value || !options || count <= 0) ui_fail("dropdown requires valid value and options");
    *value = Clamp(0, *value, count - 1);
    UIStorage *u = a->ui;
    i32 sep_before = section ? section->before_index : -1;
    char sep_label[32];
    copy_short(sep_label, sizeof(sep_label), (section && section->title) ? section->title : "");
    int has_sep = (sep_before > 0 && sep_before < count);
    int sep_h = has_sep ? (sep_label[0] ? 20 : 9) : 0;
    UINode *n = build(a, UI_KIND_DROPDOWN, key, -1, 1);
    UIWidget *w = &n->w;
    if (!u->sizes) w->width = ui_px(150);

    int enabled = 1;
    if (n->prev_match >= 0)
        enabled = !(prev_tree(u)->nodes[n->prev_match].w.flags & UI_DISABLED);
    int is_open = enabled && (u->dropdown_open == n->lifetime);
    int just_opened = 0;

    if (n->signal.pressed && enabled) {
        if (is_open) {
            u->dropdown_open = 0;
            u->dropdown_kbd = -1;
            u->dropdown_scroll = 0;
            u->dropdown_pinned = 0;
            u->dropdown_pin_font_px = 0.0f;
            is_open = 0;
        } else {
            u->dropdown_open = n->lifetime;
            u->dropdown_kbd = -1;
            u->dropdown_scroll = 0;
            u->dropdown_pinned = 0;
            u->dropdown_pin_font_px = 0.0f;
            is_open = 1;
            just_opened = 1;
        }
    }

    i32 live = *value;
    if (is_open && key_went_down(&a->input, KEY_ESCAPE)) {
        u->dropdown_open = 0;
        u->dropdown_kbd = -1;
        u->dropdown_scroll = 0;
        u->dropdown_pinned = 0;
        u->dropdown_pin_font_px = 0.0f;
        is_open = 0;
        a->input.keys_went_down[KEY_ESCAPE >> 5] &= ~(1u << (KEY_ESCAPE & 31));
    }

    if (is_open) {
        DrawRect tr;
        int pop_x, pop_y, pop_w, pop_h;
        f32 dd_fpx = (w->font_px > 0.0f) ? w->font_px : (a->text.size > 0.0f ? a->text.size : 14.0f);
        if (just_opened || !u->dropdown_pinned) {
            tr = (n->prev_match >= 0) ? prev_tree(u)->nodes[n->prev_match].rect
                                      : ((u->pending_dropdown_rect.w > 0 && u->pending_dropdown_rect.h > 0)
                                             ? u->pending_dropdown_rect
                                             : draw_rect(10, 40, 150, 26));
            int cap_row_h = Max(24, (int)dd_fpx + 10);
            f32 max_tw = 0;
            for (i32 i = 0; i < count; i++) {
                const char *opt = options[i] ? options[i] : "";
                int len = (int)cstring8_length(opt);
                f32 tw = ui_measure_text_px(a, FONT_BOLD, dd_fpx, opt, len);
                if (tw > max_tw) max_tw = tw;
            }
            pop_w = Max(tr.w, (int)(max_tw + 0.999f) + 28);
            if (u->screen_w > 16 && pop_w > u->screen_w - 8) pop_w = u->screen_w - 8;
            int cap_pad = 3;
            int cap_full_h = count * cap_row_h + cap_pad * 2 + Max(0, count - 1) + (has_sep ? (sep_h + 1) : 0);
            int max_pop_h = (u->screen_h > 64) ? Min(310, u->screen_h - 16) : 310;
            pop_h = Min(cap_full_h, max_pop_h);
            pop_x = tr.x;
            if (u->screen_w > 0 && pop_x + pop_w > u->screen_w - 4) pop_x = Max(4, u->screen_w - pop_w - 4);
            pop_y = tr.y + tr.h + 2;
            if (u->screen_h > 0 && pop_y + pop_h > u->screen_h - 4) {
                if (tr.y - pop_h - 2 >= 4)
                    pop_y = tr.y - pop_h - 2;
                else
                    pop_y = Max(4, u->screen_h - pop_h - 4);
            }
            u->dropdown_pin_trigger = tr;
            u->dropdown_pin_popup = draw_rect(pop_x, pop_y, pop_w, pop_h);
            u->dropdown_pin_font_px = dd_fpx;
            u->dropdown_pinned = 1;
        } else {
            tr = u->dropdown_pin_trigger;
            pop_x = u->dropdown_pin_popup.x;
            pop_y = u->dropdown_pin_popup.y;
            pop_w = u->dropdown_pin_popup.w;
            pop_h = u->dropdown_pin_popup.h;
            if (u->dropdown_pin_font_px > 0.0f) dd_fpx = u->dropdown_pin_font_px;
        }
        int row_h = Max(24, (int)dd_fpx + 10);
        int row_step = row_h + 1;
        int pop_pad = 3;
        int full_h = count * row_h + pop_pad * 2 + Max(0, count - 1) + (has_sep ? (sep_h + 1) : 0);
        int max_scroll = Max(0, full_h - pop_h);

        if (just_opened && max_scroll > 0) {
            int sel_y = (*value) * row_step;
            int vis_h = pop_h - pop_pad * 2;
            u->dropdown_scroll = Clamp(0, sel_y - vis_h / 2 + row_h / 2, max_scroll);
        }
        if (max_scroll > 0 && a->input.wheel_y != 0.0f &&
            inside(draw_rect(pop_x, pop_y, pop_w, pop_h), a->input.mouse_x, a->input.mouse_y)) {
            int vis_rows = Max(1, (pop_h - pop_pad * 2) / Max(1, row_step));
            f32 lines = get_scroll_lines(&a->input, vis_rows);
            int next_scroll = u->dropdown_scroll - (int)(a->input.wheel_y * lines * (f32)row_step * 0.5f);
            u->dropdown_scroll = Clamp(0, next_scroll, max_scroll);
            a->input.wheel_y = 0.0f;
        }
        u->dropdown_scroll = Clamp(0, u->dropdown_scroll, max_scroll);

        char pop_key[64];
        StrBuf pkb = sb_from_buf(pop_key, sizeof(pop_key));
        sb_cstr(&pkb, key ? key : "dd");
        sb_cstr(&pkb, "__menu");
        UIWidget *popup = ui_column(a, pop_key);
        popup->flags |= UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND | UI_SHADOW;
        popup->x = pop_x;
        popup->y = pop_y;
        popup->width = ui_px((f32)pop_w);
        popup->height = ui_px((f32)pop_h);
        popup->padding = (f32)pop_pad;
        popup->gap = 1;
        popup->scroll_y = u->dropdown_scroll;
        popup->radius = 4.0f;
        popup->background = ui_theme()->popup_bg;
        popup->border = ui_theme()->popup_border;
        ui_begin(a, popup);

        i32 hovered_idx = -1, clicked_idx = -1;
        int any_opt_pressed = 0;

        for (i32 i = 0; i < count; i++) {
            if (has_sep && i == sep_before) {
                char sep_key[64];
                StrBuf skb = sb_from_buf(sep_key, sizeof(sep_key));
                sb_cstr(&skb, key ? key : "dd");
                sb_cstr(&skb, "__sep");
                UIWidget *sep = ui_column(a, sep_key);
                sep->width = ui_fill();
                sep->height = ui_px((f32)sep_h);
                ui_custom_draw(a, sep, dropdown_sep_draw, sep_label, sizeof(sep_label));
            }
            const char *opt = options[i] ? options[i] : "";
            char opt_key[64];
            StrBuf okb = sb_from_buf(opt_key, sizeof(opt_key));
            sb_cstr(&okb, key ? key : "dd");
            sb_char(&okb, ':');
            sb_cstr(&okb, opt);
            UIWidget *item = ui_button(a, opt_key, "%s", opt);
            item->font_px = dd_fpx;
            item->width = ui_fill();
            item->height = ui_px((f32)row_h);
            item->padding = 8;
            item->radius = 2.5f;
            item->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            if (i == *value) item->flags |= UI_BOLD;
            const UITheme *dt = ui_theme();
            item->color = (i == *value) ? dt->text : dt->text_muted;
            item->color_hot = dt->text;
            item->background = (i == *value) ? dt->accent_subtle : dt->popup_bg;
            item->bg_hot = dt->row_hover;
            item->bg_active = dt->chrome_active_bg;
            if (option_tooltips && option_tooltips[i] && option_tooltips[i][0]) {
                ui_tooltip(a, item, "%s", option_tooltips[i]);
            }
            UISignal sig = ui_signal(a, item);
            if (sig.hovered) hovered_idx = i;
            if (sig.pressed) {
                clicked_idx = i;
                any_opt_pressed = 1;
            }
        }
        ui_end(a);

        int kbd_moved = 0;
        if (key_went_down(&a->input, KEY_DOWN) || key_repeat(&a->input, KEY_DOWN)) {
            int cur = (u->dropdown_kbd < 0) ? *value : u->dropdown_kbd;
            u->dropdown_kbd = (cur + 1) % count;
            kbd_moved = 1;
        }
        if (key_went_down(&a->input, KEY_UP) || key_repeat(&a->input, KEY_UP)) {
            int cur = (u->dropdown_kbd < 0) ? *value : u->dropdown_kbd;
            u->dropdown_kbd = (cur + count - 1) % count;
            kbd_moved = 1;
        }
        if (kbd_moved && max_scroll > 0 && u->dropdown_kbd >= 0) {
            int ky0 = u->dropdown_kbd * row_step;
            int ky1 = ky0 + row_h;
            int vis_h = pop_h - pop_pad * 2;
            if (ky0 < u->dropdown_scroll) u->dropdown_scroll = ky0;
            else if (ky1 > u->dropdown_scroll + vis_h) u->dropdown_scroll = ky1 - vis_h;
            u->dropdown_scroll = Clamp(0, u->dropdown_scroll, max_scroll);
            popup->scroll_y = u->dropdown_scroll;
        }

        if (hovered_idx >= 0) {
            u->dropdown_kbd = -1;
            live = hovered_idx;
        } else if (u->dropdown_kbd >= 0 && u->dropdown_kbd < count) {
            live = u->dropdown_kbd;
        } else {
            live = *value;
        }

        if (key_went_down(&a->input, KEY_ENTER)) {
            clicked_idx = live;
        }

        UITree *cur = cur_tree(u);
        if (live >= 0 && live != hovered_idx) {
            i32 opt_idx = 0;
            for (int c = node(popup)->first_child; c; c = cur->nodes[c].next_sibling) {
                if (cur->nodes[c].kind != UI_KIND_BUTTON) continue;
                if (opt_idx == live) {
                    const UITheme *dt = ui_theme();
                    cur->nodes[c].w.background = dt->row_selected;
                    cur->nodes[c].w.color = dt->text;
                    break;
                }
                opt_idx++;
            }
        }

        int closing = 0;
        if (clicked_idx >= 0) {
            if (clicked_idx != *value) {
                undo_push(a, value, sizeof(*value));
                *value = clicked_idx;
                undo_commit(a);
                n->signal.changed = 1;
            }
            live = *value;
            u->dropdown_open = 0;
            u->dropdown_kbd = -1;
            u->dropdown_pinned = 0;
            u->dropdown_pin_font_px = 0.0f;
            closing = 1;
        } else if (!just_opened && mouse_button_went_down(&a->input, MOUSE_BUTTON_LEFT) &&
                   !n->signal.pressed && !any_opt_pressed) {
            live = *value;
            u->dropdown_open = 0;
            u->dropdown_kbd = -1;
            u->dropdown_pinned = 0;
            u->dropdown_pin_font_px = 0.0f;
            closing = 1;
        }

        if (closing) {
            popup->width = ui_px(0);
            popup->height = ui_px(0);
            popup->flags &= ~(UI_DRAW_BACKGROUND | UI_SHADOW);
            popup->flags |= UI_DISABLED;
            popup->border.a = 0;
            for (int c = node(popup)->first_child; c; c = cur->nodes[c].next_sibling) {
                if (cur->nodes[c].kind == UI_KIND_BUTTON) cur->nodes[c].w.flags |= UI_DISABLED;
            }
            is_open = 0;
        } else {
            w->font_px = dd_fpx;
        }
    }

    if (preview) *preview = live;
    const char *label = options[live] ? options[live] : "";
    ui_apply_role(w, UI_ROLE_DROPDOWN);
    w->flags |= UI_ICON_RIGHT | UI_ELLIPSIS | UI_ALIGN_LEFT;
    w->icon = is_open ? UI_ICON_CHEVRON_UP : UI_ICON_CHEVRON_DOWN;
    widget_text(a, w, "%s", label);
    return w;
}

static i32 widget_font(const UIWidget *w) {
    if (w->flags & UI_MONO) return FONT_MONO;
    if (w->flags & UI_BOLD) return FONT_BOLD;
    return FONT_REGULAR;
}

static DrawColor shade_rgb(DrawColor c, int delta) {
    return draw_color((u8)Clamp(0, (int)c.r + delta, 255),
                    (u8)Clamp(0, (int)c.g + delta, 255),
                    (u8)Clamp(0, (int)c.b + delta, 255), c.a);
}

static f32 widget_font_px(const App *a, const UIWidget *w) {
    if (w && w->font_px > 0.0f) return w->font_px;
    return (a && a->text.size > 0.0f) ? a->text.size : 14.0f;
}

static f32 measure_str(App *a, const UIWidget *w, const char *s, int len) {
    return ui_measure_text_px(a, widget_font(w), widget_font_px(a, w), s, len);
}

static f32 widget_pad_x(const UIWidget *w) {
    return w->pad_x > 0.0f ? w->pad_x : positive(w->padding);
}

static f32 widget_pad_y(const UIWidget *w) {
    return w->pad_y > 0.0f ? w->pad_y : positive(w->padding);
}

static void draw_widget_text(App *a, DrawStream *ds, const UINode *n, DrawColor fg, int hovered, int disabled) {
    const char *s = (n->w.flags & UI_NO_TEXT) ? NULL : n->w.text;
    int has_text = (s && *s);
    int has_checkbox = (n->w.flags & UI_DRAW_CHECKBOX) != 0;
    int icon_right = (n->w.flags & UI_ICON_RIGHT) != 0;
    int has_icon = (n->w.icon > UI_ICON_NONE);
    int reserve_gutter = (n->w.icon == -1);
    int is_focused_tb = (n->kind == UI_KIND_TEXTBOX && a->ui->focus == n->lifetime && !disabled);
    if (!has_text && !has_icon && !has_checkbox && !is_focused_tb) return;

    int pad_x = (int)widget_pad_x(&n->w);
    f32 fpx = widget_font_px(a, &n->w);
    int th = (int)(fpx * ((n->w.flags & UI_MONO) ? 1.24f : 1.16f) + 0.5f);
    int ty = n->rect.y + Max(0, (n->rect.h - th) / 2);
    i32 ftag = widget_font(&n->w);
    int clip_right = (n->clip.w > 0) ? (n->clip.x + n->clip.w) : (n->rect.x + n->rect.w);

    if (n->kind == UI_KIND_TEXTBOX) {
        int tx_base = n->rect.x + pad_x;
        int right_edge = Min(n->rect.x + n->rect.w - pad_x, clip_right);
        int vis_w = Max(0, right_edge - tx_base);
        DrawRect inner_clip = intersect(draw_rect(tx_base - 1, n->rect.y, vis_w + 3, n->rect.h), n->clip);
        if (inner_clip.w <= 0 || inner_clip.h <= 0) return;
        int len = has_text ? (int)cstring8_length(s) : 0;
        f32 scroll_x = 0.0f;
        UIStorage *u = a->ui;
        if (is_focused_tb) {
            int caret = (u->tb_owner == n->lifetime) ? tb_clamp_utf8(s ? s : "", len, u->tb_caret) : len;
            int anchor = (u->tb_owner == n->lifetime) ? tb_clamp_utf8(s ? s : "", len, u->tb_anchor) : caret;
            f32 caret_x = (len > 0 && caret > 0) ? measure_str(a, &n->w, s, caret) : 0.0f;
            f32 total_w = (len > 0) ? measure_str(a, &n->w, s, len) : 0.0f;
            scroll_x = (u->tb_owner == n->lifetime) ? u->tb_scroll_x : 0.0f;
            f32 max_scroll = Max(0.0f, total_w - (f32)vis_w + 4.0f);
            if (caret_x - scroll_x > (f32)vis_w - 4.0f) scroll_x = caret_x - (f32)vis_w + 4.0f;
            if (caret_x - scroll_x < 2.0f) scroll_x = caret_x - 2.0f;
            scroll_x = Clamp(0.0f, scroll_x, max_scroll);
            if (u->tb_owner == n->lifetime) u->tb_scroll_x = scroll_x;

            draw_stream_push_clip(ds, inner_clip);
            int sel_lo = Min(caret, anchor);
            int sel_hi = Max(caret, anchor);
            if (sel_hi > sel_lo && len > 0) {
                f32 x0 = sel_lo > 0 ? measure_str(a, &n->w, s, sel_lo) : 0.0f;
                f32 x1 = measure_str(a, &n->w, s, sel_hi);
                int sx = tx_base + (int)(x0 - scroll_x + 0.5f);
                int sw = Max(2, (int)(x1 - x0 + 0.5f));
                int sy = Max(n->rect.y + 2, ty - 1);
                int sh = Min(n->rect.h - 4, th + 2);
                if (sh < 4) sh = Max(3, th);
                DrawColor af = ui_theme()->accent_fill;
                draw_stream_rect(ds, draw_rect(sx, sy, sw, sh), draw_color(af.r, af.g, af.b, 155));
            }
            if (len > 0) {
                draw_stream_text_sized(ds, ftag, n->w.font_px,
                                       draw_vec2(tx_base - (int)(scroll_x + 0.5f), ty), fg, s, len);
            }
            int cx = tx_base + (int)(caret_x - scroll_x + 0.5f);
            int cy = Max(n->rect.y + 2, ty - 1);
            int ch = Min(n->rect.h - 4, th + 2);
            if (ch < 4) ch = Max(3, th);
            draw_stream_rect(ds, draw_rect(cx, cy, 1, ch), ui_theme()->text);
            u->ime_active = 1;
            u->ime_x = cx;
            u->ime_y = cy;
            u->ime_h = ch;
            draw_stream_pop_clip(ds);
        } else if (len > 0) {
            draw_stream_push_clip(ds, inner_clip);
            draw_stream_text_sized(ds, ftag, n->w.font_px, draw_vec2(tx_base, ty), fg, s, len);
            draw_stream_pop_clip(ds);
        }
        return;
    }

    if (icon_right) {
        int caret_slot = 18;
        int tx = n->rect.x + pad_x;
        int right_edge = Min(n->rect.x + n->rect.w - caret_slot - 4, clip_right - caret_slot - 4);
        f32 avail = (f32)(right_edge - tx);
        if (has_text) {
            int len = (int)cstring8_length(s);
            if ((n->w.flags & UI_ELLIPSIS) && measure_str(a, &n->w, s, len) > avail + 0.5f) {
                if (avail > 14.0f) {
                    char tmp[256];
                    ui_fit_ellipsis_px(a, ftag, fpx, s, avail, -1.0f, 0.0f, 0, tmp, (i32)sizeof(tmp));
                    draw_stream_text_sized(ds, ftag, n->w.font_px, draw_vec2(tx, ty), fg, tmp, -1);
                }
            } else {
                draw_stream_text_sized(ds, ftag, n->w.font_px, draw_vec2(tx, ty), fg, s, -1);
            }
        }
        if (has_icon) {
            DrawRect ir = draw_rect(n->rect.x + n->rect.w - caret_slot - 3, n->rect.y, caret_slot, n->rect.h);
            DrawColor ic = draw_color(
                (u8)((int)fg.r * 4 / 5),
                (u8)((int)fg.g * 4 / 5),
                (u8)((int)fg.b * 4 / 5),
                fg.a);
            draw_stream_icon(ds, n->clip, n->w.icon, ir, ic);
        }
        return;
    }

    if (has_icon && !has_text && !has_checkbox) {
        draw_stream_icon(ds, n->clip, n->w.icon, n->rect, fg);
        return;
    }

    int left_inset = pad_x;
    if (has_checkbox) {
        /* Classical recessed square checkbox (13x13) with crisp 1px border & checkmark. */
        const UITheme *t = ui_theme();
        int box_sz = 13;
        int bx = n->rect.x + pad_x;
        int by = n->rect.y + Max(0, (n->rect.h - box_sz) / 2);
        int checked = (n->w.flags & UI_CHECKED) != 0;
        DrawColor box_bg = t->sunken_bg;
        DrawColor box_bd = disabled ? t->seam
                         : hovered  ? t->border_hot
                         : checked  ? (n->w.accent.a > 0 ? n->w.accent : t->focus_border)
                                    : t->border;
        draw_stream_rect(ds, draw_rect(bx, by, box_sz, box_sz), box_bg);
        draw_stream_rect(ds, draw_rect(bx, by, box_sz, 1), box_bd);
        draw_stream_rect(ds, draw_rect(bx, by + box_sz - 1, box_sz, 1), box_bd);
        draw_stream_rect(ds, draw_rect(bx, by, 1, box_sz), box_bd);
        draw_stream_rect(ds, draw_rect(bx + box_sz - 1, by, 1, box_sz), box_bd);
        if (checked) {
            DrawColor chk = disabled ? t->text_dim : t->text;
            draw_stream_icon(ds, n->clip, UI_ICON_CHECK, draw_rect(bx, by, box_sz, box_sz), chk);
        }
        left_inset = pad_x + box_sz + 6;
    } else if (has_icon || reserve_gutter) {
        if (has_icon) {
            DrawRect ir = draw_rect(n->rect.x + pad_x, n->rect.y, 14, n->rect.h);
            draw_stream_icon(ds, n->clip, n->w.icon, ir, fg);
        }
        left_inset = pad_x + 18;
    }

    if (!has_text) return;
    int len = (int)cstring8_length(s);
    int right_edge = Min(n->rect.x + n->rect.w - pad_x, clip_right);
    f32 avail = (f32)(right_edge - (n->rect.x + left_inset));
    const char *draw_s = s;
    int draw_len = len;
    char tmp[256];
    if ((n->w.flags & UI_ELLIPSIS) && measure_str(a, &n->w, s, len) > avail + 0.5f) {
        if (avail <= 14.0f) return;
        ui_fit_ellipsis_px(a, ftag, fpx, s, avail, -1.0f, 0.0f, 0, tmp, (i32)sizeof(tmp));
        draw_s = tmp;
        draw_len = (int)cstring8_length(tmp);
    }

    int center = ((n->w.flags & UI_ALIGN_CENTER) ||
                  (n->kind == UI_KIND_BUTTON && !(n->w.flags & UI_ALIGN_LEFT) && !has_icon && !reserve_gutter && !has_checkbox)) &&
                 !(n->w.flags & UI_ALIGN_LEFT);
    int tx = n->rect.x + left_inset;
    if (center) {
        f32 tw = measure_str(a, &n->w, draw_s, draw_len);
        int vis_w = Min(n->rect.w, Max(0, clip_right - n->rect.x));
        int inner_w = vis_w - 2 * pad_x;
        if (tw < (f32)inner_w) {
            tx = n->rect.x + (vis_w - (int)(tw + 0.5f)) / 2;
        }
    }
    draw_stream_text_sized(ds, ftag, n->w.font_px, draw_vec2(tx, ty), fg, draw_s, draw_len);
}

/* Iterative bottom-up intrinsic sizing: parent < child holds for every node. */
static void intrinsic_all(App *a, int axis) {
    UITree *cur = cur_tree(a->ui);
    for (int idx = cur->count - 1; idx >= 0; --idx) {
        UINode *n = &cur->nodes[idx];
        UISize s = axis ? n->w.height : n->w.width;
        f32 text = 0;
        if (n->w.text && (*n->w.text || (n->w.flags & UI_FOCUS_UNDERLINE))) {
            int len = (int)cstring8_length(n->w.text);
            f32 fpx = widget_font_px(a, &n->w);
            if (axis) text = (f32)(int)(fpx * ((n->w.flags & UI_MONO) ? 1.32f : 1.22f) + 0.5f);
            else text = (f32)(int)(ui_measure_text_px(a, widget_font(&n->w), fpx, n->w.text, len) + 0.999f);
            if (!axis && (n->w.flags & UI_ICON_RIGHT)) text += 20.0f;
            else if (!axis && (n->w.flags & UI_DRAW_CHECKBOX)) text += 20.0f;
            else if (!axis && (n->w.icon > UI_ICON_NONE || n->w.icon == -1)) text += 18.0f;
        } else if (n->w.icon > UI_ICON_NONE || (n->w.flags & UI_DRAW_CHECKBOX)) {
            text = 14.0f;
        }
        int is_row = (n->row > 0) || ((n->w.flags & UI_LAYOUT_ROW) != 0);
        f32 children = 0;
        int count = 0;
        for (int i = n->first_child; i; i = cur->nodes[i].next_sibling) {
            if (cur->nodes[i].w.flags & UI_FLOATING) continue;
            f32 v = cur->nodes[i].natural[axis];
            if (axis == (is_row ? 0 : 1)) children += v;
            else children = Max(children, v);
            count++;
        }
        if (count > 1 && axis == (is_row ? 0 : 1)) children += (count - 1) * positive(n->w.gap);
        f32 pad = axis ? widget_pad_y(&n->w) : widget_pad_x(&n->w);
        f32 v = s.kind == UI_SIZE_PX ? s.value
                                     : ((s.kind == UI_SIZE_TEXT ? text : Max(text, children)) + 2 * pad);
        n->natural[axis] = positive(v);
    }
}

static f32 resolve(UISize s, f32 natural, f32 available) {
    if (s.kind == UI_SIZE_PX) return positive(s.value);
    if (s.kind == UI_SIZE_PERCENT) return positive(available * s.value);
    if (s.kind == UI_SIZE_FILL) return positive(available);
    return natural;
}

/* Iterative top-down layout: parent < child holds for every node. */
static void layout_all(App *a, DrawRect screen) {
    UIStorage *u = a->ui;
    UITree *cur = cur_tree(u);
    cur->nodes[0].rect = screen;
    cur->nodes[0].clip = screen;
    cur->nodes[0].hit  = screen;
    for (int idx = 0; idx < cur->count; ++idx) {
        UINode *n = &cur->nodes[idx];
        DrawRect rect = n->rect;
        int pad_x = (int)widget_pad_x(&n->w);
        int pad_y = (int)widget_pad_y(&n->w);
        int axis = ((n->row > 0) || ((n->w.flags & UI_LAYOUT_ROW) != 0)) ? 0 : 1;
        int count = 0, fills = 0;
        DrawRect inner = draw_rect(rect.x + pad_x, rect.y + pad_y, Max(0, rect.w - 2 * pad_x), Max(0, rect.h - 2 * pad_y));
        f32 available = axis ? inner.h : inner.w, used = 0;
        for (int i = n->first_child; i; i = cur->nodes[i].next_sibling) {
            UINode *c = &cur->nodes[i];
            UISize s = axis ? c->w.height : c->w.width;
            if (c->w.flags & UI_FLOATING) continue;
            count++;
            if (s.kind == UI_SIZE_FILL) fills++;
            else used += resolve(s, c->natural[axis], available);
        }
        used += Max(0, count - 1) * positive(n->w.gap);
        f32 share = fills ? positive(available - used) / fills : 0;
        f32 cursor = axis ? inner.y - n->w.scroll_y : inner.x;
        DrawRect child_clip = intersect(n->clip, inner);
        for (int i = n->first_child; i; i = cur->nodes[i].next_sibling) {
            UINode *c = &cur->nodes[i];
            if (c->w.flags & UI_POPUP) {
                c->floating = Min(5, Max(n->floating + 1, 2));
            } else if (c->w.flags & UI_FLOATING) {
                c->floating = Min(5, n->floating + 1);
            } else {
                c->floating = n->floating;
            }
            if (c->w.flags & UI_FLOATING) {
                if (c->w.width.kind != UI_SIZE_PX || c->w.height.kind != UI_SIZE_PX)
                    ui_fail("floating widgets require pixel width and height");
                c->rect = draw_rect(c->w.x, c->w.y, (int)c->natural[0], (int)c->natural[1]);
                c->clip = intersect(c->rect, cur->nodes[0].clip);
                c->hit  = c->clip;
                continue;
            }
            f32 w = resolve(c->w.width, c->natural[0], inner.w);
            f32 h = resolve(c->w.height, c->natural[1], inner.h);
            if (axis == 0 && c->w.width.kind == UI_SIZE_FILL) w = share;
            if (axis == 1 && c->w.height.kind == UI_SIZE_FILL) h = share;
            c->rect = draw_rect(axis ? inner.x : (int)cursor, axis ? (int)cursor : inner.y, (int)w, (int)h);
            c->clip = intersect(c->rect, child_clip);
            c->hit  = c->clip;
            cursor += (axis ? h : w) + positive(n->w.gap);
        }
        /* Eliminate dead-space hit gaps between consecutive interactive siblings in
         * lists, menus, and toolbars while keeping visual rect/clip untouched. */
        if (n->row >= 0 && n->clip.w > 0 && n->clip.h > 0) {
            int prev_idx = 0;
            int first_vis = 0;
            int last_vis = 0;
            for (int i = n->first_child; i; i = cur->nodes[i].next_sibling) {
                UINode *c = &cur->nodes[i];
                if ((c->w.flags & UI_FLOATING) ||
                    (u->dropdown_open != 0 && u->dropdown_pinned && c->lifetime == u->dropdown_open)) {
                    continue;
                }
                int c_live = (c->w.flags & UI_INTERACTIVE) && !(c->w.flags & UI_DISABLED) &&
                             c->clip.w > 0 && c->clip.h > 0;
                if (c_live) {
                    if (!first_vis) first_vis = i;
                    last_vis = i;
                }
                if (prev_idx > 0 && c_live) {
                    UINode *p = &cur->nodes[prev_idx];
                    int p_live = (p->w.flags & UI_INTERACTIVE) && !(p->w.flags & UI_DISABLED) &&
                                 p->clip.w > 0 && p->clip.h > 0;
                    if (p_live) {
                        if (axis == 1) {
                            int p_end = p->hit.y + p->hit.h;
                            int c_start = c->hit.y;
                            if (c_start > p_end) {
                                int mid = p_end + (c_start - p_end + 1) / 2;
                                p->hit.h = Max(0, mid - p->hit.y);
                                int c_end = c->hit.y + c->hit.h;
                                c->hit.y = mid;
                                c->hit.h = Max(0, c_end - mid);
                                p->hit = intersect(p->hit, n->clip);
                                c->hit = intersect(c->hit, n->clip);
                            }
                        } else {
                            int p_end = p->hit.x + p->hit.w;
                            int c_start = c->hit.x;
                            if (c_start > p_end) {
                                int mid = p_end + (c_start - p_end + 1) / 2;
                                p->hit.w = Max(0, mid - p->hit.x);
                                int c_end = c->hit.x + c->hit.w;
                                c->hit.x = mid;
                                c->hit.w = Max(0, c_end - mid);
                                p->hit = intersect(p->hit, n->clip);
                                c->hit = intersect(c->hit, n->clip);
                            }
                        }
                    }
                }
                prev_idx = i;
            }
            if ((n->w.flags & UI_FLOATING) && first_vis > 0) {
                int pad_lim = Max(pad_x, pad_y) + 2;
                for (int i = n->first_child; i; i = cur->nodes[i].next_sibling) {
                    UINode *c = &cur->nodes[i];
                    if ((c->w.flags & UI_FLOATING) || !(c->w.flags & UI_INTERACTIVE) ||
                        (c->w.flags & UI_DISABLED) || c->clip.w <= 0 || c->clip.h <= 0) {
                        continue;
                    }
                    if (axis == 1) {
                        if (c->hit.x > n->clip.x && c->hit.x - n->clip.x <= pad_lim) {
                            int x_end = c->hit.x + c->hit.w;
                            c->hit.x = n->clip.x;
                            c->hit.w = Max(0, x_end - c->hit.x);
                        }
                        int n_right = n->clip.x + n->clip.w;
                        int c_right = c->hit.x + c->hit.w;
                        if (n_right > c_right && n_right - c_right <= pad_lim) {
                            c->hit.w = n_right - c->hit.x;
                        }
                    } else {
                        if (c->hit.y > n->clip.y && c->hit.y - n->clip.y <= pad_lim) {
                            int y_end = c->hit.y + c->hit.h;
                            c->hit.y = n->clip.y;
                            c->hit.h = Max(0, y_end - c->hit.y);
                        }
                        int n_bot = n->clip.y + n->clip.h;
                        int c_bot = c->hit.y + c->hit.h;
                        if (n_bot > c_bot && n_bot - c_bot <= pad_lim) {
                            c->hit.h = n_bot - c->hit.y;
                        }
                    }
                    c->hit = intersect(c->hit, n->clip);
                }
                UINode *first_n = &cur->nodes[first_vis];
                UINode *last_n  = &cur->nodes[last_vis];
                if (axis == 1) {
                    if (first_n->hit.y > n->clip.y && first_n->hit.y - n->clip.y <= pad_lim) {
                        int y_end = first_n->hit.y + first_n->hit.h;
                        first_n->hit.y = n->clip.y;
                        first_n->hit.h = Max(0, y_end - first_n->hit.y);
                    }
                    int n_bot = n->clip.y + n->clip.h;
                    int l_bot = last_n->hit.y + last_n->hit.h;
                    if (n_bot > l_bot && n_bot - l_bot <= pad_lim) {
                        last_n->hit.h = n_bot - last_n->hit.y;
                    }
                } else {
                    if (first_n->hit.x > n->clip.x && first_n->hit.x - n->clip.x <= pad_lim) {
                        int x_end = first_n->hit.x + first_n->hit.w;
                        first_n->hit.x = n->clip.x;
                        first_n->hit.w = Max(0, x_end - first_n->hit.x);
                    }
                    int n_right = n->clip.x + n->clip.w;
                    int l_right = last_n->hit.x + last_n->hit.w;
                    if (n_right > l_right && n_right - l_right <= pad_lim) {
                        last_n->hit.w = n_right - last_n->hit.x;
                    }
                }
                first_n->hit = intersect(first_n->hit, n->clip);
                last_n->hit  = intersect(last_n->hit, n->clip);
            }
        }
    }
    if (u->dropdown_open != 0 && u->dropdown_pinned) {
        for (int i = 1; i < cur->count; ++i) {
            UINode *n = &cur->nodes[i];
            if (n->lifetime == u->dropdown_open && !(n->w.flags & UI_DISABLED)) {
                n->rect = u->dropdown_pin_trigger;
                n->clip = intersect(screen, u->dropdown_pin_trigger);
                n->hit = n->clip;
                if (n->floating < 1) n->floating = 1;
                break;
            }
        }
    }
}

void fastc_init(App *a, DrawStream *ds, const HostAPI *host) {
    MemoryZero(a, sizeof(*a));
    a->host = host;
    a->text.size = 18;
    a->window.title = "FastC";
    a->ui = (UIStorage *)os_mem_calloc(1, sizeof(UIStorage));
    if (!a->ui) ui_fail("allocation failed");
    a->ui->ds = ds;
    a->ui->next_lifetime = 1;
    a->ui->overlay_chunks[0] = (UIOverlay *)os_mem_calloc(UI_OVERLAY_CHUNK, sizeof(UIOverlay));
    if (!a->ui->overlay_chunks[0]) ui_fail("overlay allocation failed");
}

void fastc_reset_ui(App *a) {
    if (a->ui) {
        os_mem_free(a->ui->undo.data);
        os_mem_free(a->ui->undo.targets);
        for (int c = 1; c < UI_OVERLAY_CHUNKS_MAX; c++) {
            os_mem_free(a->ui->overlay_chunks[c]);
            a->ui->overlay_chunks[c] = NULL;
        }
        UIOverlay *chunk0 = a->ui->overlay_chunks[0];
        os_mem_free(a->ui->overlay_strings);
        DrawStream *ds = a->ui->ds;
        void (*bound_reg)(void *, usize) = a->ui->bound_reg;
        u64 next = a->ui->next_lifetime ? a->ui->next_lifetime : 1;
        MemoryZero(a->ui, sizeof(*a->ui));
        a->ui->ds = ds;
        a->ui->bound_reg = bound_reg;
        a->ui->next_lifetime = next;
        a->ui->overlay_chunks[0] = chunk0;
        if (!a->ui->overlay_chunks[0]) (void)ui_overlay_slot(a->ui, 0);
    }
}

/* Drop previous-frame UITree pointers (e.g. tooltip literals from a reloaded/unloaded
 * aux plugin module) without wiping the app's undo history or open dropdown/focus state. */
void fastc_invalidate_ui_cache(App *a) {
    if (!a || !a->ui) return;
    UIStateSnapshot saved;
    fastc_ui_state_save(a, &saved);
    UIStorage *u = a->ui;
    u->trees[0].count = u->trees[0].paint_count = 0;
    u->trees[1].count = u->trees[1].paint_count = 0;
    u->valid_previous = 0;
    u->hover = 0;
    u->hover_is_text = 0;
    u->hover_is_slider = 0;
    if (u->scroll_wheel_lock_ns != 0u) {
        f32 ldx = a->input.mouse_x - u->scroll_lock_x;
        f32 ldy = a->input.mouse_y - u->scroll_lock_y;
        if (a->input.time_ns >= u->scroll_wheel_lock_ns ||
            (ldx * ldx + ldy * ldy) >= 36.0f ||
            mouse_button_went_down(&a->input, MOUSE_BUTTON_LEFT)) {
            u->scroll_wheel_lock_ns = 0u;
        }
    }
    u->active = 0;
    u->focus = 0;
    u->focus_is_text = 0;
    u->tooltip_hover = 0;
    u->tooltip_target = 0;
    u->tooltip_visible = 0;
    u->explicit_tooltip[0] = '\0';
    u->forwarded_tooltip[0] = '\0';
    u->forwarded_tooltip_theme = -1;
    u->cursor_override = -1;
    u->active_tooltip[0] = '\0';
    u->dropdown_open = 0;
    u->dropdown_kbd = -1;
    u->dropdown_scroll = 0;
    u->dropdown_was_open = 0;
    u->dropdown_pinned = 0;
    u->dropdown_pin_font_px = 0.0f;
    u->pointer_in_floating = 0;
    fastc_ui_state_restore(a, &saved);
}

void fastc_shutdown(App *a) {
    if (a->ui) {
        os_mem_free(a->ui->undo.targets);
        os_mem_free(a->ui->undo.data);
        ui_free_overlays(a->ui);
    }
    os_mem_free(a->ui);
    a->ui = NULL;
}

void fastc_begin(App *a, FrameInput *in, Arena *arena) {
    if (in) a->input = *in;
    UIStorage *u = a->ui;
    if (!u) return;
    u->frame_arena = arena;
    int embedded_focused = (a->host && a->host->control && a->host->control->preview_is_focused &&
                            a->host->control->preview_is_focused()) ? 1 : 0;
    if (!embedded_focused) undo_shortcuts(a);

    /* Swap pools: last completed tree becomes prior; fresh pool becomes current. */
    u->cur ^= 1;
    UITree *cur = cur_tree(u);
    UITree *prev = prev_tree(u);

    u->valid_previous = prev->count > 0 && !a->input.resized &&
                        u->screen_w == a->input.screen_w && u->screen_h == a->input.screen_h;
    u->hover = 0;
    u->hover_is_text = 0;
    u->hover_is_slider = 0;
    if (u->scroll_wheel_lock_ns != 0u) {
        f32 ldx = a->input.mouse_x - u->scroll_lock_x;
        f32 ldy = a->input.mouse_y - u->scroll_lock_y;
        if (a->input.time_ns >= u->scroll_wheel_lock_ns ||
            (ldx * ldx + ldy * ldy) >= 36.0f ||
            mouse_button_went_down(&a->input, MOUSE_BUTTON_LEFT)) {
            u->scroll_wheel_lock_ns = 0u;
        }
    }
    u->tooltip_hover = 0;
    u->pointer_in_floating = 0;
    u->pointer_in_popup = 0;
    u->dropdown_was_open = (u->dropdown_open != 0 || u->pending_dropdown_path[0] != '\0');
    u->explicit_tooltip[0] = '\0';
    u->forwarded_tooltip[0] = '\0';
    u->forwarded_tooltip_theme = -1;
    u->cursor_override = -1;
    if (!u->valid_previous) u->active = 0;
    if (u->valid_previous) {
        for (int i = prev->paint_count - 1; i >= 0; i--) {
            const UINode *p = &prev->nodes[prev->paint_order[i]];
            DrawRect hr = (p->w.flags & UI_INTERACTIVE) ? p->hit : p->clip;
            if ((p->w.flags & (UI_DISABLED | UI_PASS_THROUGH)) || !inside(hr, a->input.mouse_x, a->input.mouse_y))
                continue;
            if (p->floating > 0) u->pointer_in_floating = 1;
            if (p->floating >= 2) u->pointer_in_popup = 1;
            if (p->w.flags & UI_INTERACTIVE) {
                u->hover = p->lifetime;
                u->hover_is_text = (p->kind == UI_KIND_TEXTBOX) ? 1 : 0;
                u->hover_is_slider = (p->kind == UI_KIND_SLIDER) ? 1 : 0;
                break;
            }
            if (p->w.flags & UI_FLOATING)
                break;
        }
        for (int i = prev->paint_count - 1; i >= 0; i--) {
            const UINode *p = &prev->nodes[prev->paint_order[i]];
            DrawRect hr = (p->w.flags & UI_INTERACTIVE) ? p->hit : p->clip;
            if ((p->w.flags & UI_PASS_THROUGH) || !inside(hr, a->input.mouse_x, a->input.mouse_y))
                continue;
            if (p->w.tooltip && p->w.tooltip[0]) {
                u->tooltip_hover = p->lifetime;
                break;
            }
            if ((p->w.flags & UI_INTERACTIVE) || ((p->w.flags & UI_FLOATING) && !(p->w.flags & UI_DISABLED)))
                break;
        }
    }
    if (mouse_button_went_down(&a->input, MOUSE_BUTTON_LEFT)) {
        u->active = 0;
        u->focus = u->hover;
        u->focus_is_text = u->hover_is_text;
        if (u->undo.owner) undo_commit(a);
    }

    u->overlay_count = 0;
    u->overlay_text_used = 0;
    u->depth = 0;
    u->sizes = 0;
    u->font_px_depth = 0;
    u->text_used = 0;
    u->in_frame = 1;
    cur->count = 1;
    cur->paint_count = 0;
    cur->duplicate_count = 0;

    UINode *root = &cur->nodes[0];
    MemoryZero(root, sizeof(*root));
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
    out.theme_id = (i32)ui_theme_active_id();
    out.tooltip_theme_id = out.theme_id;
    out.window_title = a->window.title;
    out.media_flags  = a->window.media_flags;
    out.window_size = a->window.size;
    UIStorage *u = a->ui;
    if (!u || !u->in_frame) return out;

    UITree *cur = cur_tree(u);
    ui_prof_begin("ui_layout");
    intrinsic_all(a, 0);
    intrinsic_all(a, 1);
    DrawRect screen = draw_rect(0, 0, Max(0, a->input.screen_w), Max(0, a->input.screen_h));
    layout_all(a, screen);
    ui_prof_end();

    ui_prof_begin("ui_emit");
    DrawStream *ds = u->ds;
    if (ds) {
        draw_stream_reset(ds);
        ds->font_px = a->text.size;
        draw_stream_push_clip(ds, screen);
        draw_stream_set_clip(ds, screen);
        draw_stream_rect(ds, screen, ui_theme()->canvas_bg);
    }

    cur->paint_count = 0;
    u->ime_active = 0;
    int active_alive = 0, focus_alive = 0, dropdown_alive = 0;
    const char *hovered_widget_tooltip = NULL;
    u64 hovered_widget_target = 0;
    int hovered_widget_floating = 0;
    /* Keep paint and reverse hit-test order identical (6 layers: 0=base, 1=pane, 2=scrim, 3=modal, 4=dropdown, 5=nested). */
    for (int layer = 0; layer < 6; layer++) {
        for (int i = 1; i < cur->count; i++) {
            UINode *n = &cur->nodes[i];
            if (n->floating != layer) continue;
            cur->paint_order[cur->paint_count++] = i;
            copy_short(n->label, sizeof(n->label), n->w.text);
            if (u->tooltip_hover && u->tooltip_hover == n->lifetime &&
                n->w.tooltip && n->w.tooltip[0]) {
                hovered_widget_tooltip = n->w.tooltip;
                hovered_widget_target = n->lifetime;
                hovered_widget_floating = n->floating;
            }
            if (n->w.flags & UI_DISABLED) {
                if (u->active == n->lifetime) u->active = 0;
                if (u->focus == n->lifetime) {
                    u->focus = 0;
                    u->focus_is_text = 0;
                }
                if (u->dropdown_open == n->lifetime) {
                    u->dropdown_open = 0;
                    u->dropdown_kbd = -1;
                    u->dropdown_pinned = 0;
                    u->dropdown_pin_font_px = 0.0f;
                }
            } else {
                if (u->active && u->active == n->lifetime) active_alive = 1;
                if (u->focus && u->focus == n->lifetime) focus_alive = 1;
                if (u->dropdown_open && u->dropdown_open == n->lifetime) dropdown_alive = 1;
            }
            if (n->signal.held && !(n->w.flags & UI_DISABLED) && n->kind == UI_KIND_SLIDER) {
                out.cursor_kind = UI_CURSOR_GRABBING;
            } else if (n->signal.hovered && !(n->w.flags & UI_DISABLED)) {
                if (n->kind == UI_KIND_TEXTBOX) {
                    out.cursor_kind = UI_CURSOR_TEXT;
                } else if (n->kind == UI_KIND_SLIDER) {
                    if (out.cursor_kind == UI_CURSOR_DEFAULT) out.cursor_kind = UI_CURSOR_HAND;
                } else if (n->kind == UI_KIND_BUTTON || n->kind == UI_KIND_CHECKBOX ||
                           n->kind == UI_KIND_DROPDOWN) {
                    if (out.cursor_kind == UI_CURSOR_DEFAULT) out.cursor_kind = UI_CURSOR_HAND;
                }
            }
            if (!ds || n->clip.w <= 0 || n->clip.h <= 0) continue;
            int disabled = (n->w.flags & UI_DISABLED) != 0;
            int hovered  = n->signal.hovered && !disabled;
            int pressed  = n->signal.held && !disabled;
            const UITheme *t = ui_theme();
            int dir = t->is_light ? -1 : 1;
            DrawColor bg = n->w.background;
            DrawColor bc = n->w.border;
            DrawColor fg = n->w.color;
            if (pressed) {
                if (n->w.bg_active.a > 0) bg = n->w.bg_active;
                else if (bg.a > 0) bg = shade_rgb(bg, t->is_light ? -20 : -6);
            } else if (hovered) {
                if (n->w.bg_hot.a > 0) bg = n->w.bg_hot;
                else if (bg.a > 0) bg = shade_rgb(bg, dir * ((n->w.flags & (UI_RAISED | UI_SUNKEN)) ? 12 : 20));
                if (n->w.border_hot.a > 0) bc = n->w.border_hot;
                else if (bc.a > 0) bc = shade_rgb(bc, dir * 16);
                if (n->w.color_hot.a > 0) fg = n->w.color_hot;
            }
            if (disabled) {
                fg = t->text_dim;
            }
            int use_sdf_round = (n->w.radius >= 2.5f) && (bg.a > 0 || bc.a > 0);
            int styled = (n->w.flags & (UI_RAISED | UI_SUNKEN | UI_SHADOW)) ||
                         n->w.radius > 0.0f || bc.a > 0;
            if (n->w.flags & UI_SHADOW) {
                f32 sr = (n->w.radius > 0.0f ? n->w.radius : 4.0f) + 2.0f;
                DrawColor scrim = t->scrim;
                DrawColor sc = draw_color(scrim.r, scrim.g, scrim.b, (u8)(t->is_light ? 72 : 130));
                draw_stream_sdf(ds, screen, (AppRect){
                    (f32)n->rect.x - 3.0f, (f32)n->rect.y + 4.0f,
                    (f32)n->rect.w + 6.0f, (f32)n->rect.h + 6.0f,
                    {sc, sc, sc, sc}, {sr, sr, sr, sr}, 0.0f, 7.0f
                });
            }
            draw_stream_push_clip(ds, n->clip);
            int track_slider = (n->kind == UI_KIND_SLIDER);
            if (track_slider) {
                int inset = (n->rect.w > 16) ? 4 : 2;
                int tx = n->rect.x + inset;
                int tw = Max(8, n->rect.w - inset * 2);
                int th = Min(10, Max(6, n->rect.h - 10));
                int ty = n->rect.y + (n->rect.h - th) / 2;
                DrawColor rail_bg = t->sunken_bg;
                DrawColor rail_bd = hovered ? t->border_hot : t->border;
                draw_stream_rect(ds, draw_rect(tx, ty, tw, th), rail_bg);
                f32 p = Clamp(0.0f, n->progress, 1.0f);
                int fw = (int)((f32)tw * p + 0.5f);
                if (fw > 0) {
                    DrawColor fill_c = (n->w.accent.a > 0) ? n->w.accent : t->accent_fill;
                    if (disabled) fill_c = t->border;
                    draw_stream_rect(ds, draw_rect(tx, ty, fw, th), fill_c);
                }
                draw_stream_rect(ds, draw_rect(tx, ty, tw, 1), rail_bd);
                draw_stream_rect(ds, draw_rect(tx, ty + th - 1, tw, 1), rail_bd);
                draw_stream_rect(ds, draw_rect(tx, ty, 1, th), rail_bd);
                draw_stream_rect(ds, draw_rect(tx + tw - 1, ty, 1, th), rail_bd);
                /* Single sharp bright vertical indicator line flush with bar inner height. */
                int lw = (hovered || pressed) ? 3 : 2;
                int lh = Max(2, th - 2);
                int lx = Clamp(tx + 1, tx + fw - lw / 2, Max(tx + 1, tx + tw - 1 - lw));
                int ly = ty + 1;
                DrawColor line_c = disabled ? t->text_dim
                                 : (hovered || pressed) ? t->focus_border
                                                        : t->text;
                draw_stream_rect(ds, draw_rect(lx, ly, lw, lh), line_c);
            } else if (use_sdf_round) {
                f32 rad = n->w.radius;
                if ((n->w.flags & UI_DRAW_BACKGROUND) && bg.a > 0) {
                    DrawColor top = bg, bot = bg;
                    if (n->w.flags & UI_RAISED) {
                        if (pressed) {
                            top = shade_rgb(bg, -6);
                            bot = shade_rgb(bg, +4);
                        }
                        else if (!disabled) {
                            top = shade_rgb(bg, +7);
                            bot = shade_rgb(bg, -6);
                        }
                    } else if (n->w.flags & UI_SUNKEN) {
                        top = shade_rgb(bg, -5);
                        bot = shade_rgb(bg, +3);
                    }
                    draw_stream_sdf(ds, n->clip, (AppRect){
                        (f32)n->rect.x, (f32)n->rect.y, (f32)n->rect.w, (f32)n->rect.h,
                        {top, top, bot, bot}, {rad, rad, rad, rad}, 0.0f, 0.75f
                    });
                }
                if (bc.a > 0) {
                    draw_stream_sdf(ds, n->clip, (AppRect){
                        (f32)n->rect.x, (f32)n->rect.y, (f32)n->rect.w, (f32)n->rect.h,
                        {bc, bc, bc, bc}, {rad, rad, rad, rad}, 1.0f, 0.65f
                    });
                }
            } else if (styled) {
                /* Classic desktop tactile bevel + 1px crisp border using the
                 * fast batched vertical-gradient quad path (0 SDF shader switches). */
                DrawRect r = n->rect;
                if ((n->w.flags & UI_DRAW_BACKGROUND) && bg.a > 0) {
                    DrawColor top = bg, bot = bg;
                    if (n->w.flags & UI_RAISED) {
                        if (pressed) {
                            top = shade_rgb(bg, -6);
                            bot = shade_rgb(bg, +4);
                        }
                        else if (!disabled) {
                            top = shade_rgb(bg, +8);
                            bot = shade_rgb(bg, -6);
                        }
                    } else if (n->w.flags & UI_SUNKEN) {
                        top = shade_rgb(bg, -5);
                        bot = shade_rgb(bg, +3);
                    }
                    if (r.w > 2 && r.h > 2 && (n->w.flags & (UI_RAISED | UI_SUNKEN))) {
                        /* Fast vertical gradient interior via 0-radius SDF fast path. */
                        DrawRect ir = intersect(draw_rect(r.x + 1, r.y + 1, r.w - 2, r.h - 2), n->clip);
                        if (ir.w > 0 && ir.h > 0) {
                            if (ds->active_clip_valid && !ds__rect_contains(ds->active_clip, ir))
                                draw_stream_set_clip(ds, screen);
                            draw_stream_sdf_raw(ds, (AppRect){
                                (f32)ir.x, (f32)ir.y, (f32)ir.w, (f32)ir.h,
                                {top, top, bot, bot}, {0}, 0.0f, 1.0f
                            });
                        }
                        if ((n->w.flags & UI_RAISED) && !pressed && !disabled && r.w > 4 && r.h > 4) {
                            DrawColor hi_src = t->is_light ? t->panel_bg : t->text;
                            DrawColor hi = draw_color(hi_src.r, hi_src.g, hi_src.b,
                                                      (u8)(t->is_light ? (hovered ? 120 : 80) : (hovered ? 26 : 16)));
                            draw_stream_rect(ds, draw_rect(r.x + 2, r.y + 1, r.w - 4, 1), hi);
                        }
                    } else {
                        draw_stream_rect(ds, r, bg);
                    }
                }
                if (bc.a == 0 && (n->w.flags & (UI_RAISED | UI_SUNKEN))) {
                    if (n->w.flags & UI_RAISED)
                        bc = disabled ? shade_rgb(bg, dir * 8) : hovered ? shade_rgb(bg, dir * 36) : shade_rgb(bg, dir * 22);
                    else
                        bc = (u->focus == n->lifetime) ? t->focus_border : shade_rgb(bg, dir * 20);
                }
                if (bc.a > 0 && r.w > 2 && r.h > 2) {
                    int ch = (n->w.flags & (UI_RAISED | UI_SUNKEN)) ? 1 : 0; /* subtle 1px corner chamfer */
                    draw_stream_rect(ds, draw_rect(r.x + ch, r.y, r.w - 2 * ch, 1), bc);
                    draw_stream_rect(ds, draw_rect(r.x + ch, r.y + r.h - 1, r.w - 2 * ch, 1), bc);
                    draw_stream_rect(ds, draw_rect(r.x, r.y + ch, 1, r.h - 2 * ch), bc);
                    draw_stream_rect(ds, draw_rect(r.x + r.w - 1, r.y + ch, 1, r.h - 2 * ch), bc);
                }
            } else {
                if ((n->w.flags & UI_DRAW_BACKGROUND) && bg.a > 0) draw_stream_rect(ds, n->rect, bg);
            }
            if (n->progress >= 0 && !track_slider) {
                DrawRect r = n->rect;
                r.w = (int)(r.w * n->progress);
                draw_stream_rect(ds, r, ui_theme()->accent_fill);
            }
            if (!track_slider && ((!(n->w.flags & UI_NO_TEXT) && n->w.text && *n->w.text) ||
                n->w.icon > UI_ICON_NONE || (n->w.flags & UI_DRAW_CHECKBOX) ||
                (n->kind == UI_KIND_TEXTBOX && u->focus == n->lifetime && !disabled)))
                draw_widget_text(a, ds, n, fg, hovered, disabled);
            if ((n->w.flags & UI_FOCUS_UNDERLINE) && u->focus == n->lifetime) {
                DrawRect line = n->rect;
                line.y += line.h - 2;
                line.h = 2;
                draw_stream_rect(ds, line, ui_theme()->focus_border);
            }
            if (n->w.custom_draw) {
                ui_prof_begin("ui_custom_draw");
                int first = u->overlay_count;
                usize first_text = u->overlay_text_used;
                u->in_custom_draw = 1;
                u->custom_first = first;
                u->custom_first_text = first_text;
                u->custom_clip = n->clip;
                n->w.custom_draw(a, n->rect, n->w.draw_data);
                flush_custom_overlays(u);
                u->in_custom_draw = 0;
                draw_stream_set_clip(ds, screen);
                ui_prof_end();
            }
            draw_stream_pop_clip(ds);
        }
    }
    if (ds) {
        draw_range(u, 0, screen);
        draw_stream_pop_clip(ds);
    }
    ui_prof_end();

    if (!active_alive) u->active = 0;
    if (!focus_alive) {
        u->focus = 0;
        u->focus_is_text = 0;
        u->tb_dragging = 0;
    }
    if (!dropdown_alive) {
        u->dropdown_open = 0;
        u->dropdown_kbd = -1;
        u->dropdown_pinned = 0;
        u->dropdown_pin_font_px = 0.0f;
    }

    {
        const f32 tooltip_delay_sec = 0.35f;
        const f32 tooltip_warm_sec = 0.35f;
        const u64 explicit_target = ~(u64)0;
        f32 dt = Clamp(0.0f, a->input.dt, 2.0f);
        int suppress_mouse = mouse_button_is_held(&a->input, MOUSE_BUTTON_LEFT) ||
                             mouse_button_is_held(&a->input, MOUSE_BUTTON_RIGHT) ||
                             mouse_button_went_down(&a->input, MOUSE_BUTTON_LEFT) ||
                             mouse_button_went_down(&a->input, MOUSE_BUTTON_RIGHT);
        int allow_popup_tip = (hovered_widget_tooltip && hovered_widget_tooltip[0] &&
                               hovered_widget_floating >= 2);
        int suppress = suppress_mouse || (u->dropdown_open != 0 && !allow_popup_tip);
        const char *candidate = NULL;
        u64 candidate_target = 0;
        if (!suppress) {
            if (u->dropdown_open == 0 && u->explicit_tooltip[0]) {
                candidate = u->explicit_tooltip;
                candidate_target = explicit_target;
            } else if (hovered_widget_tooltip && hovered_widget_tooltip[0]) {
                candidate = hovered_widget_tooltip;
                candidate_target = hovered_widget_target;
            }
        }
        if (candidate && candidate[0]) {
            int target_changed = (candidate_target != u->tooltip_target) ||
                                 (candidate_target == explicit_target &&
                                  !s8_eq(s8_from_cstr(candidate), s8_from_cstr(u->active_tooltip)));
            if (target_changed) {
                u->tooltip_target = candidate_target;
                copy_short(u->active_tooltip, sizeof(u->active_tooltip), candidate);
                if (u->tooltip_visible || u->tooltip_warm_sec > 0.0f) {
                    u->tooltip_hover_sec = tooltip_delay_sec;
                } else {
                    u->tooltip_hover_sec = 0.0f;
                }
            } else {
                copy_short(u->active_tooltip, sizeof(u->active_tooltip), candidate);
                u->tooltip_hover_sec += dt;
            }
            if (u->tooltip_hover_sec >= tooltip_delay_sec) {
                u->tooltip_visible = 1;
                u->tooltip_warm_sec = tooltip_warm_sec;
                out.tooltip_text = u->active_tooltip;
            } else {
                u->tooltip_visible = 0;
                out.want_continuous_redraw = 1;
            }
        } else {
            u->tooltip_target = 0;
            u->tooltip_hover_sec = 0.0f;
            u->active_tooltip[0] = '\0';
            if (u->tooltip_visible) {
                u->tooltip_visible = 0;
                u->tooltip_warm_sec = tooltip_warm_sec;
                out.want_continuous_redraw = 1;
            } else if (u->tooltip_warm_sec > 0.0f) {
                u->tooltip_warm_sec = Max(0.0f, u->tooltip_warm_sec - dt);
                if (u->tooltip_warm_sec > 0.0f) out.want_continuous_redraw = 1;
            }
        }
    }
    if (mouse_button_went_up(&a->input, MOUSE_BUTTON_LEFT) || !mouse_button_is_held(&a->input, MOUSE_BUTTON_LEFT))
        u->active = 0;
    if (u->undo.owner && u->undo.owner != (u->undo.slider ? u->active : u->focus)) undo_commit(a);
    if (!u->undo.owner && !mouse_button_is_held(&a->input, MOUSE_BUTTON_LEFT)) undo_commit(a);

    if (u->forwarded_tooltip[0] && (!out.tooltip_text || !out.tooltip_text[0])) {
        out.tooltip_text = u->forwarded_tooltip;
        if (u->forwarded_tooltip_theme >= 0) out.tooltip_theme_id = u->forwarded_tooltip_theme;
    }
    if (u->cursor_override >= UI_CURSOR_DEFAULT && u->cursor_override < UI_CURSOR_COUNT) {
        out.cursor_kind = u->cursor_override;
    }
    out.want_hand_cursor = (out.cursor_kind == UI_CURSOR_HAND) ? 1 : 0;

    u->pending_dropdown_path[0] = '\0';
    u->pending_dropdown_kbd = -1;
    u->pending_dropdown_scroll = 0;
    u->pending_dropdown_rect = draw_rect(0, 0, 0, 0);
    u->pending_focus_path[0] = '\0';
    u->frame_arena = NULL;
    out.ime_active = u->ime_active;
    out.ime_x = u->ime_x;
    out.ime_y = u->ime_y;
    out.ime_h = u->ime_h;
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
                    DrawRect *rect, DrawRect *clip, u32 *flags) {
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
            if (cand[0] && s8_eq(s8_from_cstr(cand), s8_from_cstr(query))) {
                if (out_x) *out_x = n->clip.x + n->clip.w / 2;
                if (out_y) *out_y = n->clip.y + n->clip.h / 2;
                return 1;
            }
        }
    }
    return 0;
}
