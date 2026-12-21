#ifndef FC_ICON_H
#define FC_ICON_H

/* Handwritten thin reader for the packed ICN1 icon blob (magic, w, h, ARGB u32le). */
#include "base.h"

#define FC_ICON_MAGIC 0x314e4349u
#define FC_ICON_HEADER_SIZE 12u

typedef struct {
    const u32 *argb;
    i32 w;
    i32 h;
} FcIcon;

static inline u32 fc_icon_load_u32(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static inline b32 fc_icon_decode(const void *blob, usize len, FcIcon *out) {
    if (!out) return 0;
    MemoryZeroStruct(out);
    if (!blob || len < FC_ICON_HEADER_SIZE) return 0;
    const u8 *data = (const u8 *)blob;
    if (fc_icon_load_u32(data) != FC_ICON_MAGIC) return 0;
    u32 w = fc_icon_load_u32(data + 4);
    u32 h = fc_icon_load_u32(data + 8);
    if (w == 0u || h == 0u || w > 1024u || h > 1024u) return 0;
    u64 pixels = (u64)w * (u64)h;
    if (pixels > (len - FC_ICON_HEADER_SIZE) / 4u) return 0;
    if (((uptr)(data + FC_ICON_HEADER_SIZE)) & 3u) return 0;
    out->argb = (const u32 *)(data + FC_ICON_HEADER_SIZE);
    out->w = (i32)w;
    out->h = (i32)h;
    return 1;
}

#endif
