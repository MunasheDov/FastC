#include "core_internal.h"

static f32 widget_pad_y(const UIWidget *w) {
    return w->pad_y > 0.0f ? w->pad_y : positive(w->padding);
}

/* Iterative bottom-up intrinsic sizing: parent < child holds for every node. */
void ui_core_intrinsic_all(App *a, int axis) {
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
void ui_core_layout_all(App *a, DrawRect screen) {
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
