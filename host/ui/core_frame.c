#include "core_internal.h"

#include "guest_ipc.h"
#include "undo.h"
void fastc_ui_state_save(const App *a, UIStateSnapshot *out);
void fastc_ui_state_restore(App *a, const UIStateSnapshot *in);


void ui_core_undo_track(App *a, u64 owner, int slider, void *ptr, usize size) {
    undo_track(a, owner, slider, ptr, size);
}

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
