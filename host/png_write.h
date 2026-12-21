#ifndef FASTC_PNG_WRITE_H
#define FASTC_PNG_WRITE_H

/*
 * Minimal, hardened RGB8 PNG writer (zero <stdio.h>, zero assert()).
 * Emits a valid PNG using uncompressed stored DEFLATE blocks inside a single
 * zlib stream with filter byte 0x00 per scanline.
 */

#include "base.h"
#include "os.h"

enum {
    FC_PNG_MAX_DIM        = 16384,
    FC_PNG_MAX_DEFLATE_BL = 65535,
    FC_PNG_ADLER_MOD      = 65521,
    FC_PNG_ADLER_NMAX     = 5552,
};

static inline void fc_png_put_u16_le(u8 *dst, u16 v) {
    dst[0] = (u8)(v & 0xFFu);
    dst[1] = (u8)((v >> 8) & 0xFFu);
}

static inline void fc_png_put_u32_be(u8 *dst, u32 v) {
    dst[0] = (u8)((v >> 24) & 0xFFu);
    dst[1] = (u8)((v >> 16) & 0xFFu);
    dst[2] = (u8)((v >> 8) & 0xFFu);
    dst[3] = (u8)(v & 0xFFu);
}

static inline u32 fc_png_crc32(const u8 *data, usize len) {
    u32 table[256];
    for (u32 i = 0; i < 256u; i++) {
        u32 c = i;
        for (u32 k = 0; k < 8u; k++) {
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        table[i] = c;
    }
    u32 crc = 0xFFFFFFFFu;
    for (usize i = 0; i < len; i++) {
        crc = table[(crc ^ (u32)data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

static inline void fc_png_adler32_bytes(u32 *s1, u32 *s2, const u8 *src, usize len) {
    u32 a = *s1;
    u32 b = *s2;
    usize pos = 0;
    while (pos < len) {
        usize chunk = len - pos;
        if (chunk > (usize)FC_PNG_ADLER_NMAX) chunk = (usize)FC_PNG_ADLER_NMAX;
        for (usize i = 0; i < chunk; i++) {
            a += (u32)src[pos + i];
            b += a;
        }
        a %= (u32)FC_PNG_ADLER_MOD;
        b %= (u32)FC_PNG_ADLER_MOD;
        pos += chunk;
    }
    *s1 = a;
    *s2 = b;
}

typedef struct {
    u8   *dst;
    usize pos;
    usize cap;
    u64   raw_left;
    u32   block_rem;
    u32   s1;
    u32   s2;
} FcPngZlibWriter;

static inline b32 fc_png_zlib_begin_block(FcPngZlibWriter *zw) {
    if (zw->raw_left == 0 || zw->pos > zw->cap || zw->cap - zw->pos < 5u) return 0;
    u32 blen = (zw->raw_left > (u64)FC_PNG_MAX_DEFLATE_BL)
               ? (u32)FC_PNG_MAX_DEFLATE_BL
               : (u32)zw->raw_left;
    u8 bfinal = (zw->raw_left == (u64)blen) ? 1u : 0u;
    u16 len16 = (u16)blen;
    zw->dst[zw->pos + 0] = bfinal;
    fc_png_put_u16_le(zw->dst + zw->pos + 1, len16);
    fc_png_put_u16_le(zw->dst + zw->pos + 3, (u16)(~len16));
    zw->pos += 5u;
    zw->block_rem = blen;
    return 1;
}

static inline b32 fc_png_zlib_write(FcPngZlibWriter *zw, const u8 *src, usize len) {
    usize off = 0;
    while (off < len) {
        if (zw->block_rem == 0) {
            if (!fc_png_zlib_begin_block(zw)) return 0;
        }
        usize avail = len - off;
        usize take = (avail < (usize)zw->block_rem) ? avail : (usize)zw->block_rem;
        if (take == 0 || zw->pos > zw->cap || zw->cap - zw->pos < take) return 0;
        MemoryCopy(zw->dst + zw->pos, src + off, take);
        fc_png_adler32_bytes(&zw->s1, &zw->s2, src + off, take);
        zw->pos += take;
        zw->block_rem -= (u32)take;
        zw->raw_left -= (u64)take;
        off += take;
    }
    return 1;
}

static inline b32 fc_write_png_rgb8(const char *path, i32 w, i32 h, const u8 *rgb, i32 stride_bytes) {
    if (!path || !path[0] || !rgb) return 0;
    if (w <= 0 || h <= 0 || w > FC_PNG_MAX_DIM || h > FC_PNG_MAX_DIM) return 0;
    if (stride_bytes < w * 3) return 0;

    static const u8 png_sig[8] = { 0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au };
    usize row_bytes = (usize)w * 3u;
    usize raw_row = row_bytes + 1u;
    u64 raw_size64 = (u64)raw_row * (u64)h;
    u64 num_blocks64 = (raw_size64 + (u64)FC_PNG_MAX_DEFLATE_BL - 1ULL) / (u64)FC_PNG_MAX_DEFLATE_BL;
    u64 zlib_size64 = 2ULL + num_blocks64 * 5ULL + raw_size64 + 4ULL;
    u64 total_size64 = 8ULL + (12ULL + 13ULL) + (12ULL + zlib_size64) + 12ULL;

    usize usize_max = ~(usize)0;
    if (zlib_size64 > 0xFFFFFFFFULL || total_size64 > (u64)usize_max) return 0;

    usize total_size = (usize)total_size64;
    usize zlib_size = (usize)zlib_size64;
    u8 *out = (u8 *)os_mem_alloc(total_size);
    if (!out) return 0;

    usize pos = 0;
    MemoryCopy(out + pos, png_sig, 8u);
    pos += 8u;

    /* IHDR chunk: 13 bytes payload. */
    fc_png_put_u32_be(out + pos, 13u);
    pos += 4u;
    usize ihdr_type_pos = pos;
    out[pos + 0] = 'I';
    out[pos + 1] = 'H';
    out[pos + 2] = 'D';
    out[pos + 3] = 'R';
    pos += 4u;
    fc_png_put_u32_be(out + pos, (u32)w);
    fc_png_put_u32_be(out + pos + 4u, (u32)h);
    out[pos + 8u]  = 8u; /* bit depth */
    out[pos + 9u]  = 2u; /* color type: truecolor RGB */
    out[pos + 10u] = 0u; /* compression method: deflate */
    out[pos + 11u] = 0u; /* filter method: adaptive */
    out[pos + 12u] = 0u; /* interlace method: none */
    pos += 13u;
    fc_png_put_u32_be(out + pos, fc_png_crc32(out + ihdr_type_pos, 17u));
    pos += 4u;

    /* IDAT chunk header + zlib header (CMF=0x78, FLG=0x01). */
    fc_png_put_u32_be(out + pos, (u32)zlib_size);
    pos += 4u;
    usize idat_type_pos = pos;
    out[pos + 0] = 'I';
    out[pos + 1] = 'D';
    out[pos + 2] = 'A';
    out[pos + 3] = 'T';
    pos += 4u;
    out[pos + 0] = 0x78u;
    out[pos + 1] = 0x01u;
    pos += 2u;

    FcPngZlibWriter zw;
    zw.dst = out;
    zw.pos = pos;
    zw.cap = total_size - 20u; /* reserve Adler-32 (4) + IDAT CRC (4) + IEND (12) */
    zw.raw_left = raw_size64;
    zw.block_rem = 0;
    zw.s1 = 1u;
    zw.s2 = 0u;

    u8 filter_none = 0u;
    b32 ok = 1;
    usize stride = (usize)stride_bytes;
    for (i32 y = 0; y < h; y++) {
        if (!fc_png_zlib_write(&zw, &filter_none, 1u) ||
            !fc_png_zlib_write(&zw, rgb + (usize)y * stride, row_bytes)) {
            ok = 0;
            break;
        }
    }

    if (ok) {
        pos = zw.pos;
        if (zw.raw_left != 0 || zw.block_rem != 0 || pos - (idat_type_pos + 4u) != zlib_size - 4u) {
            ok = 0;
        }
    }

    if (ok) {
        u32 adler = (zw.s2 << 16) | zw.s1;
        fc_png_put_u32_be(out + pos, adler);
        pos += 4u;
        fc_png_put_u32_be(out + pos, fc_png_crc32(out + idat_type_pos, 4u + zlib_size));
        pos += 4u;

        /* IEND chunk: 0 bytes payload. */
        fc_png_put_u32_be(out + pos, 0u);
        pos += 4u;
        usize iend_type_pos = pos;
        out[pos + 0] = 'I';
        out[pos + 1] = 'E';
        out[pos + 2] = 'N';
        out[pos + 3] = 'D';
        pos += 4u;
        fc_png_put_u32_be(out + pos, fc_png_crc32(out + iend_type_pos, 4u));
        pos += 4u;

        if (pos == total_size) {
            ok = os_file_write_all(path, out, total_size);
        } else {
            ok = 0;
        }
    }

    os_mem_free(out);
    return ok;
}

#endif /* FASTC_PNG_WRITE_H */
