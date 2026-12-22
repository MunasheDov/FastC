#define DRAW_STREAM_OPS
#include "core_internal.h"

extern void fastc_prof_begin(const char *name) __attribute__((weak));
extern void fastc_prof_end(void) __attribute__((weak));
static inline void ui_prof_begin(const char *name) { if (fastc_prof_begin) fastc_prof_begin(name); }
static inline void ui_prof_end(void)               { if (fastc_prof_end) fastc_prof_end(); }

static void draw_range(UIStorage *u, int first, DrawRect screen);

UIOverlay *ui_overlay_slot(UIStorage *u, int index) {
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

void ui_free_overlays(UIStorage *u) {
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
            case DRAW_CMD_IMAGE: {
                if (cur_clip.w <= 0 || cur_clip.h <= 0) break;
                DrawRect r = c->u.image.rect;
                r.x += bounds.x;
                r.y += bounds.y;
                draw_stream_image_raw(ds, c->u.image.image_id, r, c->u.image.u0, c->u.image.v0,
                                      c->u.image.u1, c->u.image.v1, c->u.image.tint);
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

void app_image(App *a, u32 image_id, DrawRect rect, DrawColor tint) {
    if (!a || !a->ui || image_id == 0) return;
    UIStorage *u = a->ui;
    if (!u->in_frame) ui_fail("app_image outside active frame");
    if (u->in_custom_draw && u->overlay_count >= UI_OVERLAY_CHUNK &&
        (u->overlay_count % UI_OVERLAY_CHUNK) == 0) {
        flush_custom_overlays(u);
    }
    UIOverlay *ov = ui_overlay_slot(u, u->overlay_count++);
    ov->kind = 3;
    ov->u.image.image_id = image_id;
    ov->u.image.rect = rect;
    ov->u.image.tint = tint;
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
        } else if (ov->kind == 3 && ov->u.image.image_id != 0) {
            DrawRect ir = intersect(ov->u.image.rect, screen);
            if (ir.w <= 0 || ir.h <= 0) continue;
            draw_stream_set_clip(ds, screen);
            draw_stream_image_raw(ds, ov->u.image.image_id, ir, 0.0f, 0.0f, 1.0f, 1.0f, ov->u.image.tint);
        }
    }
}

static DrawColor shade_rgb(DrawColor c, int delta) {
    return draw_color((u8)Clamp(0, (int)c.r + delta, 255),
                    (u8)Clamp(0, (int)c.g + delta, 255),
                    (u8)Clamp(0, (int)c.b + delta, 255), c.a);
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
        int readonly = (n->w.flags & UI_READONLY) != 0;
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
            int sel_lo = Min(caret, anchor);
            int sel_hi = Max(caret, anchor);
            f32 caret_x = (len > 0 && caret > 0) ? measure_str(a, &n->w, s, caret) : 0.0f;
            f32 total_w = (len > 0) ? measure_str(a, &n->w, s, len) : 0.0f;
            scroll_x = (u->tb_owner == n->lifetime) ? u->tb_scroll_x : 0.0f;
            if (readonly && sel_hi <= sel_lo) {
                scroll_x = 0.0f;
            } else {
                f32 max_scroll = Max(0.0f, total_w - (f32)vis_w + 4.0f);
                if (caret_x - scroll_x > (f32)vis_w - 4.0f) scroll_x = caret_x - (f32)vis_w + 4.0f;
                if (caret_x - scroll_x < 2.0f) scroll_x = caret_x - 2.0f;
                scroll_x = Clamp(0.0f, scroll_x, max_scroll);
            }
            if (u->tb_owner == n->lifetime) u->tb_scroll_x = scroll_x;

            draw_stream_push_clip(ds, inner_clip);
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
            if (!readonly) {
                int cx = tx_base + (int)(caret_x - scroll_x + 0.5f);
                int cy = Max(n->rect.y + 2, ty - 1);
                int ch = Min(n->rect.h - 4, th + 2);
                if (ch < 4) ch = Max(3, th);
                draw_stream_rect(ds, draw_rect(cx, cy, 1, ch), ui_theme()->text);
                u->ime_active = 1;
                u->ime_x = cx;
                u->ime_y = cy;
                u->ime_h = ch;
            }
            draw_stream_pop_clip(ds);
        } else if (len > 0) {
            draw_stream_push_clip(ds, inner_clip);
            if (readonly && (n->w.flags & UI_ELLIPSIS) &&
                measure_str(a, &n->w, s, len) > (f32)vis_w + 0.5f) {
                char tmp[256];
                ui_fit_ellipsis_px(a, ftag, fpx, s, (f32)vis_w, -1.0f, 0.0f, 0, tmp, (i32)sizeof(tmp));
                draw_stream_text_sized(ds, ftag, n->w.font_px, draw_vec2(tx_base, ty), fg, tmp, -1);
            } else {
                draw_stream_text_sized(ds, ftag, n->w.font_px, draw_vec2(tx_base, ty), fg, s, len);
            }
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
    ui_core_intrinsic_all(a, 0);
    ui_core_intrinsic_all(a, 1);
    DrawRect screen = draw_rect(0, 0, Max(0, a->input.screen_w), Max(0, a->input.screen_h));
    ui_core_layout_all(a, screen);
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
            if ((n->w.flags & UI_FOCUS_UNDERLINE) && !(n->w.flags & UI_READONLY) && u->focus == n->lifetime) {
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
