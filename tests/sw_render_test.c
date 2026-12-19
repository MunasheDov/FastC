#include "os.h"
#define DRAW_STREAM_OPS
#include "fastc.h"
#include "sw_render.h"
#define FASTC_ICONS_NO_GL 1
#include "backend_x11_icons.h"

enum {
    SW_TEST_W = 320,
    SW_TEST_H = 200,
    SW_FONT_FIRST = 32,
    SW_FONT_LAST = 126,
    SW_FONT_W = 5,
    SW_FONT_H = 7,
};

/* Compact 5x7 ASCII bitmap font (printable 32..126, MSB-first per row). */
static const u8 g_sw_font_5x7[SW_FONT_LAST - SW_FONT_FIRST + 1][SW_FONT_H] = {
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* 32 ' ' */
    { 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04 }, /* 33 '!' */
    { 0x0A, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* 34 '"' */
    { 0x0A, 0x1F, 0x0A, 0x0A, 0x1F, 0x0A, 0x00 }, /* 35 '#' */
    { 0x04, 0x0F, 0x14, 0x0E, 0x05, 0x1E, 0x04 }, /* 36 '$' */
    { 0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03 }, /* 37 '%' */
    { 0x0C, 0x12, 0x14, 0x08, 0x15, 0x12, 0x0D }, /* 38 '&' */
    { 0x04, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* 39 '\'' */
    { 0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02 }, /* 40 '(' */
    { 0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08 }, /* 41 ')' */
    { 0x00, 0x0A, 0x04, 0x1F, 0x04, 0x0A, 0x00 }, /* 42 '*' */
    { 0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00 }, /* 43 '+' */
    { 0x00, 0x00, 0x00, 0x00, 0x04, 0x04, 0x08 }, /* 44 ',' */
    { 0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00 }, /* 45 '-' */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04 }, /* 46 '.' */
    { 0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x00 }, /* 47 '/' */
    { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E }, /* 48 '0' */
    { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E }, /* 49 '1' */
    { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F }, /* 50 '2' */
    { 0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E }, /* 51 '3' */
    { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 }, /* 52 '4' */
    { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E }, /* 53 '5' */
    { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E }, /* 54 '6' */
    { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 }, /* 55 '7' */
    { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E }, /* 56 '8' */
    { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C }, /* 57 '9' */
    { 0x00, 0x00, 0x04, 0x00, 0x04, 0x00, 0x00 }, /* 58 ':' */
    { 0x00, 0x00, 0x04, 0x00, 0x04, 0x04, 0x08 }, /* 59 ';' */
    { 0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02 }, /* 60 '<' */
    { 0x00, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x00 }, /* 61 '=' */
    { 0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08 }, /* 62 '>' */
    { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04 }, /* 63 '?' */
    { 0x0E, 0x11, 0x17, 0x15, 0x17, 0x10, 0x0E }, /* 64 '@' */
    { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 }, /* 65 'A' */
    { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E }, /* 66 'B' */
    { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E }, /* 67 'C' */
    { 0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C }, /* 68 'D' */
    { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F }, /* 69 'E' */
    { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 }, /* 70 'F' */
    { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F }, /* 71 'G' */
    { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 }, /* 72 'H' */
    { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E }, /* 73 'I' */
    { 0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C }, /* 74 'J' */
    { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 }, /* 75 'K' */
    { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F }, /* 76 'L' */
    { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 }, /* 77 'M' */
    { 0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11 }, /* 78 'N' */
    { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E }, /* 79 'O' */
    { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 }, /* 80 'P' */
    { 0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D }, /* 81 'Q' */
    { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 }, /* 82 'R' */
    { 0x0E, 0x11, 0x10, 0x0E, 0x01, 0x11, 0x0E }, /* 83 'S' */
    { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 }, /* 84 'T' */
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E }, /* 85 'U' */
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 }, /* 86 'V' */
    { 0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11 }, /* 87 'W' */
    { 0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11 }, /* 88 'X' */
    { 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04 }, /* 89 'Y' */
    { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F }, /* 90 'Z' */
    { 0x0E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0E }, /* 91 '[' */
    { 0x00, 0x10, 0x08, 0x04, 0x02, 0x01, 0x00 }, /* 92 '\\' */
    { 0x0E, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0E }, /* 93 ']' */
    { 0x04, 0x0A, 0x11, 0x00, 0x00, 0x00, 0x00 }, /* 94 '^' */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F }, /* 95 '_' */
    { 0x08, 0x04, 0x02, 0x00, 0x00, 0x00, 0x00 }, /* 96 '`' */
    { 0x00, 0x00, 0x0E, 0x01, 0x0F, 0x11, 0x0F }, /* 97 'a' */
    { 0x10, 0x10, 0x16, 0x19, 0x11, 0x11, 0x1E }, /* 98 'b' */
    { 0x00, 0x00, 0x0E, 0x10, 0x10, 0x11, 0x0E }, /* 99 'c' */
    { 0x01, 0x01, 0x0D, 0x13, 0x11, 0x11, 0x0F }, /* 100 'd' */
    { 0x00, 0x00, 0x0E, 0x11, 0x1F, 0x10, 0x0E }, /* 101 'e' */
    { 0x06, 0x09, 0x08, 0x1C, 0x08, 0x08, 0x08 }, /* 102 'f' */
    { 0x00, 0x0F, 0x11, 0x11, 0x0F, 0x01, 0x0E }, /* 103 'g' */
    { 0x10, 0x10, 0x16, 0x19, 0x11, 0x11, 0x11 }, /* 104 'h' */
    { 0x04, 0x00, 0x0C, 0x04, 0x04, 0x04, 0x0E }, /* 105 'i' */
    { 0x02, 0x00, 0x06, 0x02, 0x02, 0x12, 0x0C }, /* 106 'j' */
    { 0x10, 0x10, 0x12, 0x14, 0x18, 0x14, 0x12 }, /* 107 'k' */
    { 0x0C, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E }, /* 108 'l' */
    { 0x00, 0x00, 0x1A, 0x15, 0x15, 0x11, 0x11 }, /* 109 'm' */
    { 0x00, 0x00, 0x16, 0x19, 0x11, 0x11, 0x11 }, /* 110 'n' */
    { 0x00, 0x00, 0x0E, 0x11, 0x11, 0x11, 0x0E }, /* 111 'o' */
    { 0x00, 0x00, 0x1E, 0x11, 0x1E, 0x10, 0x10 }, /* 112 'p' */
    { 0x00, 0x00, 0x0D, 0x13, 0x0F, 0x01, 0x01 }, /* 113 'q' */
    { 0x00, 0x00, 0x16, 0x19, 0x10, 0x10, 0x10 }, /* 114 'r' */
    { 0x00, 0x00, 0x0E, 0x10, 0x0E, 0x01, 0x1E }, /* 115 's' */
    { 0x08, 0x08, 0x1C, 0x08, 0x08, 0x09, 0x06 }, /* 116 't' */
    { 0x00, 0x00, 0x11, 0x11, 0x11, 0x13, 0x0D }, /* 117 'u' */
    { 0x00, 0x00, 0x11, 0x11, 0x11, 0x0A, 0x04 }, /* 118 'v' */
    { 0x00, 0x00, 0x11, 0x11, 0x15, 0x15, 0x0A }, /* 119 'w' */
    { 0x00, 0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11 }, /* 120 'x' */
    { 0x00, 0x00, 0x11, 0x11, 0x0F, 0x01, 0x0E }, /* 121 'y' */
    { 0x00, 0x00, 0x1F, 0x02, 0x04, 0x08, 0x1F }, /* 122 'z' */
    { 0x02, 0x04, 0x04, 0x08, 0x04, 0x04, 0x02 }, /* 123 '{' */
    { 0x04, 0x04, 0x04, 0x00, 0x04, 0x04, 0x04 }, /* 124 '|' */
    { 0x08, 0x04, 0x04, 0x02, 0x04, 0x04, 0x08 }, /* 125 '}' */
    { 0x00, 0x08, 0x15, 0x02, 0x00, 0x00, 0x00 }, /* 126 '~' */
};

typedef struct {
    u8 *alpha;
    i32 cell_px;
    i32 w;
    i32 h;
} SwIconAtlas;

internal void sw_check(b32 cond, const char *msg, const char *file, i32 line) {
    if (!cond) {
        os_stderr_fmt("sw_render_test FAIL %s:%d: %s\n", file, line, msg);
        os_abort();
    }
}

#define SW_CHECK(cond, msg) sw_check((b32)(cond), (msg), __FILE__, __LINE__)

internal u32 sw_pack(DrawColor col) {
    return 0xFF000000u | ((u32)col.r << 16) | ((u32)col.g << 8) | (u32)col.b;
}

internal u32 sw_px_at(const SwCanvas *c, i32 x, i32 y) {
    return c->pixels[(usize)y * (usize)c->w + (usize)x];
}

internal i32 sw_rgb_dist(u32 a, u32 b) {
    i32 dr = (i32)((a >> 16) & 0xFFu) - (i32)((b >> 16) & 0xFFu);
    i32 dg = (i32)((a >> 8) & 0xFFu) - (i32)((b >> 8) & 0xFFu);
    i32 db = (i32)(a & 0xFFu) - (i32)(b & 0xFFu);
    if (dr < 0) dr = -dr;
    if (dg < 0) dg = -dg;
    if (db < 0) db = -db;
    return dr + dg + db;
}

internal i32 sw_lum(u32 px) {
    i32 r = (i32)((px >> 16) & 0xFFu);
    i32 g = (i32)((px >> 8) & 0xFFu);
    i32 b = (i32)(px & 0xFFu);
    return 299 * r + 587 * g + 114 * b;
}

internal i32 sw_text_scale(f32 font_px) {
    return font_px >= 16.0f ? 2 : 1;
}

internal DrawRect sw_text_bbox(DrawVec2 pos, f32 font_px, u32 len) {
    i32 sc = sw_text_scale(font_px);
    i32 advance = (SW_FONT_W + 1) * sc;
    i32 w = len > 0 ? (i32)len * advance - sc : 0;
    i32 h = SW_FONT_H * sc;
    return draw_rect(pos.x, pos.y, w, h);
}

internal void sw_draw_text(SwCanvas *c, DrawVec2 pos, f32 font_px,
                           const char *str, u32 len, DrawColor col) {
    if (!c || !c->pixels || !str || len == 0 || col.a == 0) return;
    i32 sc = sw_text_scale(font_px);
    i32 advance = (SW_FONT_W + 1) * sc;
    i32 pen_x = pos.x;
    i32 pen_y = pos.y;
    for (u32 i = 0; i < len; ++i) {
        u8 ch = (u8)str[i];
        if (ch < SW_FONT_FIRST || ch > SW_FONT_LAST) ch = '?';
        const u8 *rows = g_sw_font_5x7[ch - SW_FONT_FIRST];
        for (i32 ry = 0; ry < SW_FONT_H; ++ry) {
            u8 bits = rows[ry];
            for (i32 rx = 0; rx < SW_FONT_W; ++rx) {
                if ((bits >> (SW_FONT_W - 1 - rx)) & 1u) {
                    i32 px = pen_x + rx * sc;
                    i32 py = pen_y + ry * sc;
                    sw_canvas_fill_rect_grad_phys(c, px, py, px + sc, py + sc, col, col);
                }
            }
        }
        pen_x += advance;
    }
}

internal i32 sw_count_ink(const SwCanvas *c, DrawRect r, u32 bg_px, i32 min_dist) {
    i32 x0 = Clamp(0, r.x, c->w);
    i32 y0 = Clamp(0, r.y, c->h);
    i32 x1 = Clamp(x0, r.x + r.w, c->w);
    i32 y1 = Clamp(y0, r.y + r.h, c->h);
    i32 count = 0;
    for (i32 y = y0; y < y1; ++y) {
        for (i32 x = x0; x < x1; ++x) {
            if (sw_rgb_dist(sw_px_at(c, x, y), bg_px) >= min_dist) {
                count++;
            }
        }
    }
    return count;
}

internal i32 sw_mean_ink_lum(const SwCanvas *c, DrawRect r, u32 bg_px, i32 min_dist, i32 *out_count) {
    i32 x0 = Clamp(0, r.x, c->w);
    i32 y0 = Clamp(0, r.y, c->h);
    i32 x1 = Clamp(x0, r.x + r.w, c->w);
    i32 y1 = Clamp(y0, r.y + r.h, c->h);
    i64 sum = 0;
    i32 count = 0;
    for (i32 y = y0; y < y1; ++y) {
        for (i32 x = x0; x < x1; ++x) {
            u32 px = sw_px_at(c, x, y);
            if (sw_rgb_dist(px, bg_px) >= min_dist) {
                sum += (i64)sw_lum(px);
                count++;
            }
        }
    }
    if (out_count) *out_count = count;
    return count > 0 ? (i32)(sum / (i64)count) : 0;
}

internal SwIconAtlas sw_build_icon_atlas(f32 dpi_scale) {
    SwIconAtlas atlas = {0};
    atlas.cell_px = icon_cell_for_dpi(dpi_scale);
    i32 pitch = atlas.cell_px + ICON_PAD_PX * 2;
    atlas.w = ICON_ATLAS_COLS * pitch;
    atlas.h = ICON_ATLAS_ROWS * pitch;
    atlas.alpha = (u8 *)os_mem_calloc((usize)atlas.w * (usize)atlas.h, 1u);
    SW_CHECK(atlas.alpha != NULL, "icon atlas allocation failed");
    icon_atlas_render_alpha(atlas.alpha, atlas.cell_px);
    return atlas;
}

internal void sw_render_draw_stream(SwCanvas *c, const DrawStream *ds,
                                    const SwIconAtlas *atlas, f32 default_font_px) {
    sw_canvas_reset_clip(c);
    sw_canvas_clear(c, draw_color(0, 0, 0, 255));
    if (!ds) return;
    for (u32 i = 0; i < ds->cmd_count; ++i) {
        const DrawCmd *cmd = &ds->cmds[i];
        switch (cmd->type) {
            case DRAW_CMD_CLIP: {
                DrawRect r = cmd->u.clip.rect;
                if (r.w >= DRAW_STREAM_UNCLIPPED || r.h >= DRAW_STREAM_UNCLIPPED) {
                    sw_canvas_reset_clip(c);
                } else {
                    sw_canvas_set_clip(c, r);
                }
                break;
            }
            case DRAW_CMD_RECT: {
                DrawRect r = cmd->u.rect.rect;
                sw_canvas_draw_rect(c, (f32)r.x, (f32)r.y, (f32)r.w, (f32)r.h, cmd->u.rect.color);
                break;
            }
            case DRAW_CMD_SDF: {
                sw_canvas_draw_sdf(c, &cmd->u.sdf.rect);
                break;
            }
            case DRAW_CMD_TEXT: {
                f32 px = cmd->u.text.font_px > 0.0f ? cmd->u.text.font_px : default_font_px;
                sw_draw_text(c, cmd->u.text.pos, px, draw_stream_text_str(ds, cmd),
                             cmd->u.text.text_len, cmd->u.text.color);
                break;
            }
            case DRAW_CMD_ICON: {
                if (atlas && cmd->u.icon.id > UI_ICON_NONE) {
                    sw_canvas_draw_icon_atlas(c, atlas->alpha, atlas->w, atlas->h,
                                              atlas->cell_px, ICON_PAD_PX, ICON_ATLAS_COLS,
                                              ICON_ATLAS_SLOTS, cmd->u.icon.id,
                                              cmd->u.icon.rect, cmd->u.icon.color);
                }
                break;
            }
            default:
                break;
        }
    }
    sw_canvas_reset_clip(c);
}

internal void build_ui_scene(App *a, f32 *slider_val) {
    UIWidget *col = ui_column(a, "root_col");
    col->width = ui_fill();
    col->height = ui_fill();
    col->gap = 8.0f;
    ui_begin(a, col);

    UIWidget *lbl = ui_label(a, "title", "FastC SW Render");
    lbl->color = ui_theme()->text;

    UIWidget *btn_row = ui_row(a, "btn_row");
    btn_row->width = ui_fill();
    btn_row->gap = 6.0f;
    ui_begin(a, btn_row);

    UIWidget *play_btn = ui_button(a, "play", "Play");
    play_btn->icon = UI_ICON_PLAY;
    play_btn->width = ui_px(92.0f);
    play_btn->height = ui_px(28.0f);

    UIWidget *folder_btn = ui_button(a, "folder", "Open");
    folder_btn->icon = UI_ICON_FOLDER;
    folder_btn->width = ui_px(92.0f);
    folder_btn->height = ui_px(28.0f);

    UIWidget *search_btn = ui_button(a, "search", "Find");
    search_btn->icon = UI_ICON_SEARCH;
    search_btn->width = ui_px(92.0f);
    search_btn->height = ui_px(28.0f);

    ui_end(a);

    UIWidget *prog = ui_progress(a, "prog", 0.65f);
    prog->width = ui_fill();
    prog->height = ui_px(12.0f);

    UIWidget *sldr = ui_slider(a, "sldr", slider_val, 0.0f, 1.0f);
    sldr->width = ui_fill();
    sldr->height = ui_px(18.0f);

    ui_end(a);
}

internal const DrawCmd *find_text_cmd(const DrawStream *ds, const char *needle) {
    for (u32 i = 0; i < ds->cmd_count; ++i) {
        const DrawCmd *cmd = &ds->cmds[i];
        if (cmd->type == DRAW_CMD_TEXT && cstr_eq(draw_stream_text_str(ds, cmd), needle)) {
            return cmd;
        }
    }
    return NULL;
}

internal const DrawCmd *find_icon_cmd(const DrawStream *ds, i32 icon_id) {
    for (u32 i = 0; i < ds->cmd_count; ++i) {
        const DrawCmd *cmd = &ds->cmds[i];
        if (cmd->type == DRAW_CMD_ICON && cmd->u.icon.id == icon_id) {
            return cmd;
        }
    }
    return NULL;
}

internal void test_clear_and_sdf(SwCanvas *c) {
    DrawColor bg = ui_theme()->canvas_bg;
    u32 bg_px = sw_pack(bg);
    sw_canvas_reset_clip(c);
    sw_canvas_clear(c, bg);
    for (i32 y = 0; y < c->h; ++y) {
        for (i32 x = 0; x < c->w; ++x) {
            SW_CHECK(sw_px_at(c, x, y) == bg_px, "clear did not fill canvas_bg");
        }
    }

    DrawColor fill = draw_color(70, 140, 210, 255);
    u32 fill_px = sw_pack(fill);
    DrawSDFRect rounded = {
        .x = 40.0f,
        .y = 40.0f,
        .w = 80.0f,
        .h = 60.0f,
        .colors = { fill, fill, fill, fill },
        .radii = { 12.0f, 12.0f, 12.0f, 12.0f },
        .border = 0.0f,
        .softness = 1.0f,
    };
    sw_canvas_draw_sdf(c, &rounded);
    SW_CHECK(sw_px_at(c, 40, 40) == bg_px, "rounded SDF corner should stay background");
    SW_CHECK(sw_px_at(c, 80, 70) == fill_px, "rounded SDF center should match fill");

    i32 aa_pixels = 0;
    for (i32 y = 40; y < 56; ++y) {
        for (i32 x = 40; x < 56; ++x) {
            u32 px = sw_px_at(c, x, y);
            if (px != bg_px && px != fill_px) {
                aa_pixels++;
            }
        }
    }
    SW_CHECK(aa_pixels > 0, "rounded SDF corner should have anti-aliased edge pixels");

    DrawColor rim = draw_color(240, 190, 60, 255);
    DrawSDFRect bordered = {
        .x = 160.0f,
        .y = 40.0f,
        .w = 80.0f,
        .h = 60.0f,
        .colors = { rim, rim, rim, rim },
        .radii = { 10.0f, 10.0f, 10.0f, 10.0f },
        .border = 3.0f,
        .softness = 1.0f,
    };
    sw_canvas_draw_sdf(c, &bordered);
    SW_CHECK(sw_px_at(c, 200, 70) == bg_px, "bordered SDF interior should remain background");
    SW_CHECK(sw_px_at(c, 160, 40) == bg_px, "bordered SDF outer corner should remain background");
    SW_CHECK(sw_rgb_dist(sw_px_at(c, 200, 41), bg_px) > 100, "bordered SDF top rim missing");
    SW_CHECK(sw_rgb_dist(sw_px_at(c, 200, 98), bg_px) > 100, "bordered SDF bottom rim missing");
    SW_CHECK(sw_rgb_dist(sw_px_at(c, 161, 70), bg_px) > 100, "bordered SDF left rim missing");
    SW_CHECK(sw_rgb_dist(sw_px_at(c, 238, 70), bg_px) > 100, "bordered SDF right rim missing");
}

internal void test_clip_scissor(SwCanvas *c, const SwIconAtlas *atlas) {
    DrawColor bg = draw_color(20, 24, 30, 255);
    DrawColor inside_col = draw_color(255, 0, 255, 255);
    DrawColor outside_col = draw_color(255, 255, 0, 255);
    DrawRect clip = draw_rect(50, 40, 60, 50);

    DrawStream ds;
    draw_stream_init(&ds);
    draw_stream_rect_raw(&ds, draw_rect(0, 0, c->w, c->h), bg);
    draw_stream_clip_raw(&ds, clip);
    draw_stream_rect_raw(&ds, draw_rect(0, 0, c->w, c->h), inside_col);
    draw_stream_rect_raw(&ds, draw_rect(180, 10, 80, 80), outside_col);

    sw_render_draw_stream(c, &ds, atlas, 14.0f);
    draw_stream_free(&ds);

    u32 bg_px = sw_pack(bg);
    u32 in_px = sw_pack(inside_col);
    i32 outside_modified = 0;
    i32 inside_ok = 0;
    for (i32 y = 0; y < c->h; ++y) {
        for (i32 x = 0; x < c->w; ++x) {
            b32 in_clip = (x >= clip.x && x < clip.x + clip.w &&
                           y >= clip.y && y < clip.y + clip.h);
            u32 px = sw_px_at(c, x, y);
            if (in_clip) {
                if (px == in_px) inside_ok++;
            } else if (px != bg_px) {
                outside_modified++;
            }
        }
    }
    SW_CHECK(outside_modified == 0, "pixels outside DRAW_CMD_CLIP were modified");
    SW_CHECK(inside_ok == clip.w * clip.h, "pixels inside DRAW_CMD_CLIP were not filled");
}

internal void test_icon_atlas_ink(SwCanvas *c, const SwIconAtlas *atlas, const DrawStream *ui_ds) {
    static const i32 icons[3] = { UI_ICON_PLAY, UI_ICON_FOLDER, UI_ICON_SEARCH };
    DrawColor bg = draw_color(24, 28, 34, 255);
    DrawColor fg = draw_color(230, 234, 240, 255);
    u32 bg_px = sw_pack(bg);

    /* Verify emitted UI_ICON_* commands exist in the rendered ui.c stream. */
    for (i32 i = 0; i < 3; ++i) {
        const DrawCmd *icmd = find_icon_cmd(ui_ds, icons[i]);
        SW_CHECK(icmd != NULL, "ui.c stream missing expected DRAW_CMD_ICON");
        DrawRect r = icmd->u.icon.rect;
        u32 local_bg = sw_px_at(c, Clamp(0, r.x, c->w - 1), Clamp(0, r.y, c->h - 1));
        i32 ui_ink = sw_count_ink(c, r, local_bg, 24);
        SW_CHECK(ui_ink >= 16, "rendered UI button icon has insufficient ink pixels");
    }

    /* Also verify each SDF icon directly on a clean background canvas. */
    sw_canvas_reset_clip(c);
    sw_canvas_clear(c, bg);
    for (i32 i = 0; i < 3; ++i) {
        DrawRect r = draw_rect(24 + i * 40, 40, 24, 24);
        sw_canvas_draw_icon_atlas(c, atlas->alpha, atlas->w, atlas->h,
                                  atlas->cell_px, ICON_PAD_PX, ICON_ATLAS_COLS,
                                  ICON_ATLAS_SLOTS, icons[i], r, fg);
        i32 ink = sw_count_ink(c, r, bg_px, 24);
        SW_CHECK(ink >= 20, "direct SDF icon atlas blit has insufficient ink pixels");
    }
}

internal void render_theme_frame(App *a, DrawStream *ds, SwCanvas *c, const SwIconAtlas *atlas,
                               UIThemeId theme_id, f32 *slider_val,
                               u32 *out_bg_px, i32 *out_text_lum, i32 *out_ink_count) {
    ui_set_theme_preset(theme_id);
    FrameInput in = {0};
    in.screen_w = c->w;
    in.screen_h = c->h;
    fastc_begin(a, &in, NULL);
    build_ui_scene(a, slider_val);
    fastc_end(a);

    sw_render_draw_stream(c, ds, atlas, a->text.size);

    u32 expected_bg = sw_pack(ui_theme()->canvas_bg);
    u32 corner_bg = sw_px_at(c, 2, 2);
    SW_CHECK(corner_bg == expected_bg, "rendered background does not match ui_theme()->canvas_bg");

    const DrawCmd *title = find_text_cmd(ds, "FastC SW Render");
    SW_CHECK(title != NULL, "missing FastC SW Render DRAW_CMD_TEXT");
    f32 fpx = title->u.text.font_px > 0.0f ? title->u.text.font_px : a->text.size;
    DrawRect bbox = sw_text_bbox(title->u.text.pos, fpx, title->u.text.text_len);
    i32 ink_count = 0;
    i32 text_lum = sw_mean_ink_lum(c, bbox, corner_bg, 24, &ink_count);
    SW_CHECK(ink_count >= 40, "DRAW_CMD_TEXT bounding box contains blank/insufficient ink");

    if (out_bg_px) *out_bg_px = corner_bg;
    if (out_text_lum) *out_text_lum = text_lum;
    if (out_ink_count) *out_ink_count = ink_count;
}

int main(void) {
    u32 *pixels = (u32 *)os_mem_calloc((usize)SW_TEST_W * (usize)SW_TEST_H, sizeof(u32));
    SW_CHECK(pixels != NULL, "pixel buffer allocation failed");

    SwCanvas canvas;
    sw_canvas_init(&canvas, pixels, SW_TEST_W, SW_TEST_H, 1.0f);

    SwIconAtlas atlas = sw_build_icon_atlas(1.0f);

    DrawStream ds;
    draw_stream_init(&ds);

    App app;
    fastc_init(&app, &ds, NULL);
    app.text.size = 14.0f;

    /* 1. Clear & rounded/bordered SDF correctness. */
    ui_set_theme_preset(UI_THEME_SLATE_DARK);
    test_clear_and_sdf(&canvas);

    /* 2. Clip scissor correctness. */
    test_clip_scissor(&canvas, &atlas);

    /* 3 & 5. Real ui.c frames across Slate Dark and Paper Light themes + text ink + luminance inversion. */
    f32 slider_val = 0.4f;
    u32 dark_bg = 0;
    i32 dark_text_lum = 0;
    i32 dark_ink = 0;
    render_theme_frame(&app, &ds, &canvas, &atlas, UI_THEME_SLATE_DARK, &slider_val,
                       &dark_bg, &dark_text_lum, &dark_ink);

    /* 4. Non-blank icon ink assertion on the rendered Slate Dark frame + direct atlas blits. */
    test_icon_atlas_ink(&canvas, &atlas, &ds);

    u32 light_bg = 0;
    i32 light_text_lum = 0;
    i32 light_ink = 0;
    render_theme_frame(&app, &ds, &canvas, &atlas, UI_THEME_PAPER_LIGHT, &slider_val,
                       &light_bg, &light_text_lum, &light_ink);

    i32 dark_bg_lum = sw_lum(dark_bg);
    i32 light_bg_lum = sw_lum(light_bg);
    SW_CHECK(light_bg_lum > dark_bg_lum, "Paper Light background should be brighter than Slate Dark");
    SW_CHECK(light_text_lum < light_bg_lum, "Paper Light text ink should be darker than background");
    SW_CHECK(dark_text_lum > dark_bg_lum, "Slate Dark text ink should be lighter than background");

    fastc_shutdown(&app);
    draw_stream_free(&ds);
    os_mem_free(atlas.alpha);
    os_mem_free(pixels);

    os_stdout_fmt("sw_render_test: PASS (all pixel/clip/text/icon/theme checks)\n");
    return 0;
}
