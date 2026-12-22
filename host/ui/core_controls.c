#include "core_internal.h"

static u64 tb_hash_str(const char *s, int len) {
    u64 h = 14695981039346656037ULL;
    for (int i = 0; i < len; ++i) {
        h ^= (u64)(u8)s[i];
        h *= 1099511628211ULL;
    }
    return h;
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

static UIWidget *ui_textbox_impl(App *a, const char *key, char *buf, i32 cap,
                                 const char *ro_text, b32 readonly) {
    if (readonly) {
        if (!ro_text) ro_text = "";
    } else if (!buf || cap <= 0) {
        ui_fail("textbox requires a buffer and positive capacity");
    }
    const char *initial = readonly ? ro_text : buf;
    int length = 0;
    if (readonly) {
        length = (int)cstr_len(initial);
    } else {
        while (length < cap && buf[length]) length++;
        if (length == cap) ui_fail("textbox buffer is not terminated within capacity");
    }
    UINode *n = ui_core_build(a, UI_KIND_TEXTBOX, key, -1, 1);
    UIWidget *w = &n->w;
    w->flags |= UI_FOCUS_UNDERLINE;
    if (readonly) w->flags |= UI_READONLY;
    ui_core_widget_text(a, w, "%s", initial);
    if (!a->ui->sizes) w->width = ui_px(220);
    int enabled = 1;
    if (n->prev_match >= 0) enabled = !(prev_tree(a->ui)->nodes[n->prev_match].w.flags & UI_DISABLED);
    int is_readonly = readonly;
    if (n->prev_match >= 0 && (prev_tree(a->ui)->nodes[n->prev_match].w.flags & UI_READONLY)) {
        is_readonly = 1;
    }
    if (is_readonly) {
        w->flags |= UI_READONLY;
        w->flags &= ~(u32)UI_FOCUS_UNDERLINE;
    }
    if (readonly) {
        w->flags &= ~(u32)UI_DRAW_BACKGROUND;
        w->background = draw_color(0, 0, 0, 0);
        w->bg_hot = draw_color(0, 0, 0, 0);
        w->bg_active = draw_color(0, 0, 0, 0);
        w->border = draw_color(0, 0, 0, 0);
        w->border_hot = draw_color(0, 0, 0, 0);
        w->padding = 0.0f;
        w->pad_x = 0.0f;
        w->pad_y = 0.0f;
        w->radius = 0.0f;
    }
    UIStorage *u = a->ui;
    if (u->focus == n->lifetime && enabled) {
        int len = length;
        const char *view = is_readonly ? w->text : buf;
        u64 cur_hash = tb_hash_str(view, len);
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
        u->tb_caret = tb_clamp_utf8(view, len, u->tb_caret);
        u->tb_anchor = tb_clamp_utf8(view, len, u->tb_anchor);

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
                int hit = tb_hit_test(a, &pn->w, view, len, rel_x);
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
                    tb_word_bounds(view, len, hit, &wlo, &whi);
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
                        u->tb_caret = tb_hit_test(a, &pn->w, view, len, rel_x);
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
        int copy_key = ctrl && has_sel && key_went_down(&a->input, 'c');
        int cut_key = !is_readonly && ctrl && has_sel && key_went_down(&a->input, 'x');
        if (copy_key || cut_key) {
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
                MemoryCopy(clip, view + sel_lo, (usize)cn);
                clip[cn] = '\0';
                a->host->set_clipboard(clip);
                if (clip != stack_clip) os_mem_free(clip);
            }
            if (cut_key) {
                ui_core_undo_track(a, n->lifetime, 0, buf, cap);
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
        if (key_down_or_repeat(&a->input, KEY_LEFT)) {
            u->tb_dragging = 0;
            if (!shift && has_sel && !ctrl) {
                u->tb_caret = sel_lo;
                u->tb_anchor = sel_lo;
            } else {
                u->tb_caret = ctrl ? tb_prev_word(view, u->tb_caret) : tb_prev_cp(view, u->tb_caret);
                if (!shift) u->tb_anchor = u->tb_caret;
            }
        }
        if (key_down_or_repeat(&a->input, KEY_RIGHT)) {
            u->tb_dragging = 0;
            if (!shift && has_sel && !ctrl) {
                u->tb_caret = sel_hi;
                u->tb_anchor = sel_hi;
            } else {
                u->tb_caret = ctrl ? tb_next_word(view, len, u->tb_caret) : tb_next_cp(view, len, u->tb_caret);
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

        if (!is_readonly) {
            /* Backspace / Delete. */
            sel_lo = Min(u->tb_caret, u->tb_anchor);
            sel_hi = Max(u->tb_caret, u->tb_anchor);
            has_sel = (sel_hi > sel_lo);
            if (key_down_or_repeat(&a->input, KEY_BACKSPACE)) {
                u->tb_dragging = 0;
                if (has_sel) {
                    ui_core_undo_track(a, n->lifetime, 0, buf, cap);
                    tb_delete_range(buf, &len, sel_lo, sel_hi);
                    u->tb_caret = sel_lo;
                    u->tb_anchor = sel_lo;
                    n->signal.changed = 1;
                } else if (u->tb_caret > 0) {
                    int target = ctrl ? tb_prev_word(buf, u->tb_caret) : tb_prev_cp(buf, u->tb_caret);
                    ui_core_undo_track(a, n->lifetime, 0, buf, cap);
                    tb_delete_range(buf, &len, target, u->tb_caret);
                    u->tb_caret = target;
                    u->tb_anchor = target;
                    n->signal.changed = 1;
                }
            }
            sel_lo = Min(u->tb_caret, u->tb_anchor);
            sel_hi = Max(u->tb_caret, u->tb_anchor);
            has_sel = (sel_hi > sel_lo);
            if (key_down_or_repeat(&a->input, KEY_DELETE)) {
                u->tb_dragging = 0;
                if (has_sel) {
                    ui_core_undo_track(a, n->lifetime, 0, buf, cap);
                    tb_delete_range(buf, &len, sel_lo, sel_hi);
                    u->tb_caret = sel_lo;
                    u->tb_anchor = sel_lo;
                    n->signal.changed = 1;
                } else if (u->tb_caret < len) {
                    int target = ctrl ? tb_next_word(buf, len, u->tb_caret) : tb_next_cp(buf, len, u->tb_caret);
                    ui_core_undo_track(a, n->lifetime, 0, buf, cap);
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
                        if (!n->signal.changed) ui_core_undo_track(a, n->lifetime, 0, buf, cap);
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
        }

        if (!is_readonly) {
            buf[len] = 0;
            u->tb_last_hash = tb_hash_str(buf, len);
            w->text = buf;
            if (key_went_down(&a->input, KEY_ENTER)) undo_commit(a);
        } else {
            u->tb_last_hash = tb_hash_str(view, len);
        }
        if (key_went_down(&a->input, KEY_ESCAPE)) {
            u->focus = 0;
            u->focus_is_text = 0;
            u->tb_dragging = 0;
        }
    }
    return w;
}

UIWidget *ui_textbox(App *a, const char *key, char *buf, i32 cap) {
    return ui_textbox_impl(a, key, buf, cap, NULL, 0);
}

UIWidget *ui_textbox_readonly(App *a, const char *key, const char *text) {
    return ui_textbox_impl(a, key, NULL, 0, text ? text : "", 1);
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
    UINode *n = ui_core_build(a, UI_KIND_DROPDOWN, key, -1, 1);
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
        if (key_down_or_repeat(&a->input, KEY_DOWN)) {
            int cur = (u->dropdown_kbd < 0) ? *value : u->dropdown_kbd;
            u->dropdown_kbd = (cur + 1) % count;
            kbd_moved = 1;
        }
        if (key_down_or_repeat(&a->input, KEY_UP)) {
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
    ui_core_widget_text(a, w, "%s", label);
    return w;
}
