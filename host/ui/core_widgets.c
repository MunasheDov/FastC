#include "core_internal.h"
#include "guest_ipc.h"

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
UINode *ui_core_build(App *app, UIKind kind, const char *key, int row, int interactive) {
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

UIWidget *ui_box(App *a, const char *key, u32 flags) {
    int is_row = (flags & UI_LAYOUT_ROW) ? 1 : 0;
    int inter = (flags & UI_INTERACTIVE) ? 1 : 0;
    UINode *n = ui_core_build(a, is_row ? UI_KIND_ROW : UI_KIND_COLUMN, key, is_row, inter);
    if (!n) return NULL;
    n->w.flags |= flags;
    return &n->w;
}

UIWidget *ui_column(App *a, const char *key) {
    UINode *n = ui_core_build(a, UI_KIND_COLUMN, key, 0, 0);
    return n ? &n->w : NULL;
}
UIWidget *ui_row(App *a, const char *key) {
    UINode *n = ui_core_build(a, UI_KIND_ROW, key, 1, 0);
    if (n) n->w.flags |= UI_LAYOUT_ROW;
    return n ? &n->w : NULL;
}
UIWidget *ui_label(App *a, const char *key, const char *fmt, ...) {
    UINode *n = ui_core_build(a, UI_KIND_LABEL, key, -1, 0);
    if (!n) return NULL;
    va_list ap;
    va_start(ap, fmt);
    n->w.text = format_text(a, fmt, ap);
    va_end(ap);
    return &n->w;
}
UIWidget *ui_button(App *a, const char *key, const char *fmt, ...) {
    UINode *n = ui_core_build(a, UI_KIND_BUTTON, key, -1, 1);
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

void ui_core_widget_text(App *a, UIWidget *w, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    w->text = format_text(a, fmt, ap);
    va_end(ap);
}

UIWidget *ui_checkbox(App *a, const char *key, b32 *v, const char *label) {
    UIWidget *w = &ui_core_build(a, UI_KIND_CHECKBOX, key, -1, 1)->w;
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
    ui_core_widget_text(a, w, "%s", label ? label : "");
    return w;
}

UIWidget *ui_slider(App *a, const char *key, f32 *v, f32 low, f32 high) {
    UINode *n = ui_core_build(a, UI_KIND_SLIDER, key, -1, 1);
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
            ui_core_undo_track(a, n->lifetime, 1, v, sizeof(*v));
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
                ui_core_undo_track(a, n->lifetime, 1, v, sizeof(*v));
                n->signal.changed = 1;
                *v = next;
            }
            a->input.wheel_y = 0.0f;
        }
    }
    ui_core_widget_text(a, w, "%.2f", (double)*v);
    n->progress = high > low ? Clamp(0, (*v - low) / (high - low), 1) : 0;
    return w;
}

UIWidget *ui_progress(App *a, const char *key, f32 v) {
    UINode *n = ui_core_build(a, UI_KIND_PROGRESS, key, -1, 0);
    if (!n) return NULL;
    UIWidget *w = &n->w;
    w->text = "";
    w->flags |= UI_DRAW_BACKGROUND;
    w->width = ui_px(180);
    w->height = ui_px(20);
    n->progress = Clamp(0, v, 1);
    return w;
}
