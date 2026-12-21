#include "image_decode.h"
#include "os.h"
#include "preview_api.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_THREAD_LOCALS
#define STBI_MAX_DIMENSIONS 8192
#define STBI_MALLOC(sz) os_mem_alloc(sz)
#define STBI_REALLOC(p, newsz) os_mem_realloc((p), (newsz))
#define STBI_FREE(p) os_mem_free(p)
#include "stb_image.h"

static u32 be32(const u8 *p) {
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

static u32 le32(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static u32 le16(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8);
}

static i32 image_peek_jpeg(const u8 *data, usize len, u32 *w, u32 *h) {
    usize pos = 2;
    while (pos + 4 <= len) {
        if (data[pos] != 0xff) {
            pos++;
            continue;
        }
        u8 marker = data[pos + 1];
        pos += 2;
        if (marker == 0xd8 || marker == 0xd9 || (marker >= 0xd0 && marker <= 0xd7)) continue;
        if (pos + 2 > len) return 0;
        u32 seg_len = ((u32)data[pos] << 8) | (u32)data[pos + 1];
        if (seg_len < 2 || pos + seg_len > len) return 0;
        i32 sof = (marker >= 0xc0 && marker <= 0xc3) || (marker >= 0xc5 && marker <= 0xc7) ||
                  (marker >= 0xc9 && marker <= 0xcb) || (marker >= 0xcd && marker <= 0xcf);
        if (sof && seg_len >= 7) {
            *h = ((u32)data[pos + 3] << 8) | (u32)data[pos + 4];
            *w = ((u32)data[pos + 5] << 8) | (u32)data[pos + 6];
            return 1;
        }
        pos += seg_len;
    }
    return 0;
}

static i32 image_peek_dims(const u8 *data, usize len, u32 *w, u32 *h) {
    *w = 0;
    *h = 0;
    if (len >= 24 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G') {
        *w = be32(data + 16);
        *h = be32(data + 20);
        return 1;
    }
    if (len >= 10 && data[0] == 'G' && data[1] == 'I' && data[2] == 'F') {
        *w = le16(data + 6);
        *h = le16(data + 8);
        return 1;
    }
    if (len >= 26 && data[0] == 'B' && data[1] == 'M') {
        *w = le32(data + 18);
        i32 hh = (i32)le32(data + 22);
        *h = (u32)(hh < 0 ? -hh : hh);
        return 1;
    }
    if (len >= 4 && data[0] == 0xff && data[1] == 0xd8) {
        return image_peek_jpeg(data, len, w, h);
    }
    return 0;
}

u8 *image_decode_memory(const u8 *data, usize len, i32 *out_w, i32 *out_h,
                        u32 *out_pixels, const char **out_err) {
    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
    if (out_pixels) *out_pixels = 0;
    if (out_err) *out_err = "";
    if (!data || len < 8 || len > (usize)TM_PREVIEW_IMAGE_MAX_BYTES * 2u) {
        if (out_err) *out_err = "unsupported or oversized image";
        return NULL;
    }
    u32 w = 0;
    u32 h = 0;
    if (image_peek_dims(data, len, &w, &h)) {
        if (w == 0 || h == 0 || w > TM_PREVIEW_IMAGE_MAX_DIM || h > TM_PREVIEW_IMAGE_MAX_DIM ||
            (u64)w * (u64)h > (u64)TM_PREVIEW_IMAGE_MAX_PIXELS) {
            if (out_err) *out_err = "image dimensions exceed preview limits";
            return NULL;
        }
    }
    i32 x = 0;
    i32 y = 0;
    i32 comp = 0;
    u8 *rgba = stbi_load_from_memory(data, (i32)len, &x, &y, &comp, 4);
    if (!rgba) {
        if (out_err) *out_err = "unsupported or corrupt image data";
        return NULL;
    }
    if (x <= 0 || y <= 0 || x > (i32)TM_PREVIEW_IMAGE_MAX_DIM || y > (i32)TM_PREVIEW_IMAGE_MAX_DIM ||
        (u64)(u32)x * (u64)(u32)y > (u64)TM_PREVIEW_IMAGE_MAX_PIXELS) {
        os_mem_free(rgba);
        if (out_err) *out_err = "image dimensions exceed preview limits";
        return NULL;
    }
    if (out_w) *out_w = x;
    if (out_h) *out_h = y;
    if (out_pixels) *out_pixels = (u32)x * (u32)y;
    return rgba;
}
