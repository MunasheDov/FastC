#ifndef FASTC_DRAW_STREAM_H
#define FASTC_DRAW_STREAM_H

/*
 * FastC pointer-free draw command stream (replaces third_party/microui).
 *
 * Pure value types and constructors require zero libc headers so TCC app
 * plugins can include this header freely via fastc.h / plugin_api.h.
 * Define DRAW_STREAM_OPS before including (after <stdlib.h> and <string.h>)
 * in host/renderer/test translation units to get the growable command
 * encoder helpers.
 */

#include "base.h"

typedef struct { int x, y; } DrawVec2;
typedef struct { int x, y, w, h; } DrawRect;
typedef struct { unsigned char r, g, b, a; } DrawColor;

typedef struct {
    float x, y, w, h;
    DrawColor colors[4]; /* TL, TR, BR, BL */
    float radii[4];      /* TL, TR, BR, BL */
    float border, softness;
} DrawSDFRect;

static inline DrawVec2 draw_vec2(int x, int y) {
    DrawVec2 v = { x, y };
    return v;
}

static inline DrawRect draw_rect(int x, int y, int w, int h) {
    DrawRect r = { x, y, w, h };
    return r;
}

static inline DrawColor draw_color(int r, int g, int b, int a) {
    DrawColor c = { (unsigned char)r, (unsigned char)g, (unsigned char)b, (unsigned char)a };
    return c;
}

enum {
    DRAW_CMD_CLIP = 1,
    DRAW_CMD_RECT = 2,
    DRAW_CMD_TEXT = 3,
    DRAW_CMD_ICON = 4,
    DRAW_CMD_SDF  = 5,
    DRAW_CMD_IMAGE = 6,
};

typedef enum {
    UI_ICON_NONE = 0,
    UI_ICON_CHEVRON_LEFT = 1,
    UI_ICON_CHEVRON_RIGHT = 2,
    UI_ICON_CHEVRON_DOWN = 3,
    UI_ICON_CHEVRON_UP = 4,
    UI_ICON_CLOSE = 5,
    UI_ICON_SPLIT_V = 6,
    UI_ICON_SPLIT_H = 7,
    UI_ICON_MORE = 8,
    UI_ICON_CHECK = 9,
    UI_ICON_PLUS = 10,
    UI_ICON_FLOAT = 11,
    UI_ICON_DOCK = 12,
    UI_ICON_PLAY = 13,
    UI_ICON_PAUSE = 14,
    UI_ICON_SKIP_PREV = 15,
    UI_ICON_SKIP_NEXT = 16,
    UI_ICON_VOLUME = 17,
    UI_ICON_VOLUME_MUTE = 18,
    UI_ICON_REPEAT = 19,
    UI_ICON_REPEAT_ONE = 20,
    UI_ICON_SHUFFLE = 21,
    UI_ICON_FOLDER = 22,
    UI_ICON_REFRESH = 23,
    UI_ICON_SEARCH = 24,
    UI_ICON_CROP_IN = 25,
    UI_ICON_CROP_OUT = 26,
    UI_ICON_COMMAND = 27,
    UI_ICON_ARROW_RIGHT = 28,
    UI_ICON_PIN_UP = 29,
    UI_ICON_GEAR = 30,
} UIIcon;

#define DRAW_STREAM_CLIP_STACK_MAX 64
#define DRAW_STREAM_MAX_CMDS       (1u << 20)
#define DRAW_STREAM_MAX_TEXT       (64u * 1024u * 1024u)
#define DRAW_STREAM_UNCLIPPED      0x1000000

typedef struct {
    i32 type; /* DRAW_CMD_* */
    union {
        struct { DrawRect rect; } clip;
        struct { DrawRect rect; DrawColor color; } rect;
        struct { i32 font_tag; f32 font_px; DrawVec2 pos; DrawColor color; u32 text_off; u32 text_len; } text;
        struct { DrawRect rect; i32 id; DrawColor color; } icon;
        struct { DrawSDFRect rect; } sdf;
        struct { DrawRect rect; u32 image_id; u32 pad; f32 u0, v0, u1, v1; DrawColor tint; } image;
    } u;
} DrawCmd;

typedef struct {
    DrawCmd *cmds;
    u32      cmd_count;
    u32      cmd_cap;
    char    *text;
    u32      text_len;
    u32      text_cap;
    f32      font_px;
    DrawRect  clip_stack[DRAW_STREAM_CLIP_STACK_MAX];
    i32      clip_depth;
    DrawRect  active_clip;
    i32      active_clip_valid;
} DrawStream;

#ifdef DRAW_STREAM_OPS
extern void *os_mem_alloc(usize size);
extern void  os_mem_free(void *ptr);

static inline int ds__rect_eq(DrawRect a, DrawRect b) {
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

static inline DrawRect ds__rect_intersect(DrawRect a, DrawRect b) {
    int x0 = a.x > b.x ? a.x : b.x;
    int y0 = a.y > b.y ? a.y : b.y;
    int x1a = a.x + a.w, x1b = b.x + b.w;
    int y1a = a.y + a.h, y1b = b.y + b.h;
    int x1 = x1a < x1b ? x1a : x1b;
    int y1 = y1a < y1b ? y1a : y1b;
    return draw_rect(x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0);
}

static inline int ds__rect_contains(DrawRect outer, DrawRect inner) {
    if (outer.w >= DRAW_STREAM_UNCLIPPED || outer.h >= DRAW_STREAM_UNCLIPPED) return 1;
    return inner.x >= outer.x && inner.y >= outer.y &&
           (inner.x + inner.w) <= (outer.x + outer.w) &&
           (inner.y + inner.h) <= (outer.y + outer.h);
}

/* Explicit malloc+memcpy+free avoids freestanding WASM realloc's 4096-byte cap. */
static inline void ds__grow_cmds(DrawStream *ds, u32 need) {
    if (need <= ds->cmd_cap) return;
    FASTC_ASSERT(need <= DRAW_STREAM_MAX_CMDS);
    u32 cap = ds->cmd_cap ? ds->cmd_cap * 2u : 512u;
    while (cap < need && cap < DRAW_STREAM_MAX_CMDS) cap *= 2u;
    if (cap > DRAW_STREAM_MAX_CMDS) cap = DRAW_STREAM_MAX_CMDS;
    DrawCmd *buf = (DrawCmd *)os_mem_alloc((usize)cap * sizeof(DrawCmd));
    FASTC_ASSERT(buf != NULL);
    if (ds->cmds && ds->cmd_count > 0)
        MemoryCopy(buf, ds->cmds, (usize)ds->cmd_count * sizeof(DrawCmd));
    os_mem_free(ds->cmds);
    ds->cmds = buf;
    ds->cmd_cap = cap;
}

static inline void ds__grow_text(DrawStream *ds, u32 need) {
    if (need <= ds->text_cap) return;
    FASTC_ASSERT(need <= DRAW_STREAM_MAX_TEXT);
    u32 cap = ds->text_cap ? ds->text_cap * 2u : 4096u;
    while (cap < need && cap < DRAW_STREAM_MAX_TEXT) cap *= 2u;
    if (cap > DRAW_STREAM_MAX_TEXT) cap = DRAW_STREAM_MAX_TEXT;
    char *buf = (char *)os_mem_alloc((usize)cap);
    FASTC_ASSERT(buf != NULL);
    if (ds->text && ds->text_len > 0)
        MemoryCopy(buf, ds->text, (usize)ds->text_len);
    os_mem_free(ds->text);
    ds->text = buf;
    ds->text_cap = cap;
}

static inline void draw_stream_init(DrawStream *ds) {
    if (!ds) return;
    MemoryZero(ds, sizeof(*ds));
}

static inline void draw_stream_reset(DrawStream *ds) {
    if (!ds) return;
    ds->cmd_count = 0;
    ds->text_len = 0;
    ds->font_px = 0.0f;
    ds->clip_depth = 0;
    ds->active_clip_valid = 0;
}

static inline void draw_stream_free(DrawStream *ds) {
    if (!ds) return;
    os_mem_free(ds->cmds);
    os_mem_free(ds->text);
    MemoryZero(ds, sizeof(*ds));
}

static inline DrawRect draw_stream_top_clip(const DrawStream *ds) {
    if (!ds || ds->clip_depth <= 0)
        return draw_rect(0, 0, DRAW_STREAM_UNCLIPPED, DRAW_STREAM_UNCLIPPED);
    return ds->clip_stack[ds->clip_depth - 1];
}

static inline void draw_stream_push_clip(DrawStream *ds, DrawRect r) {
    FASTC_ASSERT(ds != NULL);
    FASTC_ASSERT(ds->clip_depth >= 0 && ds->clip_depth < DRAW_STREAM_CLIP_STACK_MAX);
    if (ds->clip_depth > 0) r = ds__rect_intersect(ds->clip_stack[ds->clip_depth - 1], r);
    ds->clip_stack[ds->clip_depth++] = r;
}

static inline void draw_stream_pop_clip(DrawStream *ds) {
    FASTC_ASSERT(ds != NULL);
    FASTC_ASSERT(ds->clip_depth > 0);
    ds->clip_depth--;
}

static inline DrawCmd *ds__push_cmd(DrawStream *ds, i32 type) {
    FASTC_ASSERT(ds != NULL);
    ds__grow_cmds(ds, ds->cmd_count + 1u);
    DrawCmd *cmd = &ds->cmds[ds->cmd_count++];
    MemoryZero(cmd, sizeof(*cmd));
    cmd->type = type;
    return cmd;
}

static inline void draw_stream_clip_raw(DrawStream *ds, DrawRect r) {
    DrawCmd *cmd = ds__push_cmd(ds, DRAW_CMD_CLIP);
    if (!cmd) return;
    cmd->u.clip.rect = r;
    ds->active_clip = r;
    ds->active_clip_valid = 1;
}

static inline void draw_stream_set_clip(DrawStream *ds, DrawRect r) {
    if (!ds) return;
    if (ds->active_clip_valid && ds__rect_eq(ds->active_clip, r)) return;
    draw_stream_clip_raw(ds, r);
}

static inline void draw_stream_rect_raw(DrawStream *ds, DrawRect r, DrawColor c) {
    DrawCmd *cmd = ds__push_cmd(ds, DRAW_CMD_RECT);
    if (!cmd) return;
    cmd->u.rect.rect = r;
    cmd->u.rect.color = c;
}

static inline void draw_stream_rect(DrawStream *ds, DrawRect r, DrawColor c) {
    if (!ds) return;
    r = ds__rect_intersect(r, draw_stream_top_clip(ds));
    if (r.w <= 0 || r.h <= 0) return;
    /* Rect is already software-clipped to the top clip; widen active scissor
       to the root clip only if a prior narrower clip would crop it. */
    if (ds->active_clip_valid && !ds__rect_contains(ds->active_clip, r)) {
        DrawRect root = ds->clip_depth > 0
            ? ds->clip_stack[0]
            : draw_rect(0, 0, DRAW_STREAM_UNCLIPPED, DRAW_STREAM_UNCLIPPED);
        draw_stream_set_clip(ds, root);
    }
    draw_stream_rect_raw(ds, r, c);
}

static inline void draw_stream_text_sized_raw(DrawStream *ds, i32 font_tag, f32 font_px,
                                              DrawVec2 pos, DrawColor c, const char *str, i32 len) {
    FASTC_ASSERT(ds != NULL);
    if (!str) {
        str = "";
        len = 0;
    }
    else if (len < 0) len = (i32)cstring8_length(str);
    u32 ulen = (u32)len;
    FASTC_ASSERT(ulen <= DRAW_STREAM_MAX_TEXT - 1u);
    ds__grow_text(ds, ds->text_len + ulen + 1u);
    ds__grow_cmds(ds, ds->cmd_count + 1u);
    u32 off = ds->text_len;
    if (ulen > 0) MemoryCopy(ds->text + off, str, (usize)ulen);
    ds->text[off + ulen] = '\0';
    ds->text_len += ulen + 1u;
    DrawCmd *cmd = &ds->cmds[ds->cmd_count++];
    MemoryZero(cmd, sizeof(*cmd));
    cmd->type = DRAW_CMD_TEXT;
    cmd->u.text.font_tag = font_tag;
    cmd->u.text.font_px = font_px;
    cmd->u.text.pos = pos;
    cmd->u.text.color = c;
    cmd->u.text.text_off = off;
    cmd->u.text.text_len = ulen;
}

static inline void draw_stream_text_raw(DrawStream *ds, i32 font_tag, DrawVec2 pos,
                                        DrawColor c, const char *str, i32 len) {
    draw_stream_text_sized_raw(ds, font_tag, 0.0f, pos, c, str, len);
}

static inline void draw_stream_text_sized(DrawStream *ds, i32 font_tag, f32 font_px,
                                          DrawVec2 pos, DrawColor c, const char *str, i32 len) {
    if (!ds) return;
    DrawRect clip = draw_stream_top_clip(ds);
    if (clip.w <= 0 || clip.h <= 0) return;
    draw_stream_set_clip(ds, clip);
    draw_stream_text_sized_raw(ds, font_tag, font_px, pos, c, str, len);
}

static inline void draw_stream_text(DrawStream *ds, i32 font_tag, DrawVec2 pos,
                                    DrawColor c, const char *str, i32 len) {
    draw_stream_text_sized(ds, font_tag, 0.0f, pos, c, str, len);
}

static inline void draw_stream_sdf_raw(DrawStream *ds, DrawSDFRect r) {
    DrawCmd *cmd = ds__push_cmd(ds, DRAW_CMD_SDF);
    if (!cmd) return;
    cmd->u.sdf.rect = r;
}

static inline void draw_stream_sdf(DrawStream *ds, DrawRect clip, DrawSDFRect r) {
    if (!ds || !(r.w > 0.0f && r.h > 0.0f) || clip.w <= 0 || clip.h <= 0) return;
    draw_stream_set_clip(ds, clip);
    draw_stream_sdf_raw(ds, r);
}

static inline void draw_stream_icon_raw(DrawStream *ds, i32 id, DrawRect r, DrawColor c) {
    DrawCmd *cmd = ds__push_cmd(ds, DRAW_CMD_ICON);
    if (!cmd) return;
    cmd->u.icon.id = id;
    cmd->u.icon.rect = r;
    cmd->u.icon.color = c;
}

static inline void draw_stream_icon(DrawStream *ds, DrawRect clip, i32 id, DrawRect r, DrawColor c) {
    if (!ds || id == UI_ICON_NONE || r.w <= 0 || r.h <= 0 || clip.w <= 0 || clip.h <= 0) return;
    draw_stream_set_clip(ds, clip);
    draw_stream_icon_raw(ds, id, r, c);
}

static inline void draw_stream_image_raw(DrawStream *ds, u32 image_id, DrawRect r,
                                         f32 u0, f32 v0, f32 u1, f32 v1, DrawColor tint) {
    DrawCmd *cmd = ds__push_cmd(ds, DRAW_CMD_IMAGE);
    if (!cmd) return;
    cmd->u.image.rect = r;
    cmd->u.image.image_id = image_id;
    cmd->u.image.u0 = u0;
    cmd->u.image.v0 = v0;
    cmd->u.image.u1 = u1;
    cmd->u.image.v1 = v1;
    cmd->u.image.tint = tint;
}

static inline const char *draw_stream_text_str(const DrawStream *ds, const DrawCmd *cmd) {
    if (!ds || !cmd || cmd->type != DRAW_CMD_TEXT || !ds->text) return "";
    if (cmd->u.text.text_off >= ds->text_len) return "";
    return ds->text + cmd->u.text.text_off;
}

#endif /* DRAW_STREAM_OPS */
#endif /* FASTC_DRAW_STREAM_H */
