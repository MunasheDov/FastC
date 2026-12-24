#include "base.h"
#include "os.h"
#include "png_write.h"
#include <math.h>

/*
 * Native deterministic Music Player icon generator.
 * Emits apps/musicplayer/icon.ico (multi-resolution ICO: DIB <256, PNG 256)
 * and apps/musicplayer/icon_rgba.bin (32x32 ICN1 ARGB blob for X11/FreeBSD).
 * Use --check to verify checked-in assets match without writing.
 */

enum {
    ICON_ICO_PATH_CAP = 1024,
    ICON_BLOB_PATH_CAP = 1024,
    ICON_MAX_SIZE = 256,
    ICON_RAW_CAP = ICON_MAX_SIZE * ICON_MAX_SIZE * 4 + ICON_MAX_SIZE,
    ICON_DEFLATE_CAP = 512 * 1024,
    ICON_PNG_CAP = 512 * 1024,
    ICON_ICO_CAP = 1024 * 1024,
    ICON_BLOB_CAP = 8 * 1024,
    ICON_ZLIB_CAP = 512 * 1024,
    ICON_HASH_BITS = 15,
    ICON_HASH_SIZE = 1 << ICON_HASH_BITS,
    ICON_WINDOW = 32768,
    ICON_MAX_CHAIN = 48,
    ICON_MAX_MATCH = 258,
    ICON_MIN_MATCH = 3,
    ICON_MAX_PAYLOAD = 512 * 1024,
    ICON_ENTRY_COUNT = 5,
    ICON_HEADER_SIZE = 6,
    ICON_ENTRY_SIZE = 16,
};

static const i32 ICON_SIZES[ICON_ENTRY_COUNT] = {16, 24, 32, 48, 256};

typedef struct {
    f64 r;
    f64 g;
    f64 b;
    f64 a;
} IconRgba;

typedef struct {
    u8 *data;
    usize cap;
    usize len;
    u32 bits;
    i32 bit_count;
    b32 overflow;
} IconBitWriter;

typedef struct {
    u8 *data;
    usize len;
    i32 size;
} IconPayload;

static f64 icon_clamp(f64 v, f64 lo, f64 hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static f64 icon_smoothstep(f64 e0, f64 e1, f64 x) {
    f64 t = icon_clamp((x - e0) / (e1 - e0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

static f64 icon_sd_round_box(f64 px, f64 py, f64 bx, f64 by, f64 r) {
    f64 qx = fabs(px) - bx + r;
    f64 qy = fabs(py) - by + r;
    f64 m = qx > qy ? qx : qy;
    if (m > 0.0) m = 0.0;
    return hypot(qx > 0.0 ? qx : 0.0, qy > 0.0 ? qy : 0.0) + m - r;
}

static f64 icon_sd_triangle(f64 px, f64 py, f64 ax, f64 ay,
                            f64 bx, f64 by, f64 cx, f64 cy) {
    f64 e0x = bx - ax;
    f64 e0y = by - ay;
    f64 e1x = cx - bx;
    f64 e1y = cy - by;
    f64 e2x = ax - cx;
    f64 e2y = ay - cy;
    f64 v0x = px - ax;
    f64 v0y = py - ay;
    f64 v1x = px - bx;
    f64 v1y = py - by;
    f64 v2x = px - cx;
    f64 v2y = py - cy;
    f64 h0 = icon_clamp((v0x * e0x + v0y * e0y) / (e0x * e0x + e0y * e0y), 0.0, 1.0);
    f64 h1 = icon_clamp((v1x * e1x + v1y * e1y) / (e1x * e1x + e1y * e1y), 0.0, 1.0);
    f64 h2 = icon_clamp((v2x * e2x + v2y * e2y) / (e2x * e2x + e2y * e2y), 0.0, 1.0);
    f64 pq0x = v0x - e0x * h0;
    f64 pq0y = v0y - e0y * h0;
    f64 pq1x = v1x - e1x * h1;
    f64 pq1y = v1y - e1y * h1;
    f64 pq2x = v2x - e2x * h2;
    f64 pq2y = v2y - e2y * h2;
    f64 s = (e0x * e2y - e0y * e2x) >= 0.0 ? 1.0 : -1.0;
    f64 d0sq = pq0x * pq0x + pq0y * pq0y;
    f64 d1sq = pq1x * pq1x + pq1y * pq1y;
    f64 d2sq = pq2x * pq2x + pq2y * pq2y;
    f64 d0sg = s * (v0x * e0y - v0y * e0x);
    f64 d1sg = s * (v1x * e1y - v1y * e1x);
    f64 d2sg = s * (v2x * e2y - v2y * e2x);
    f64 d_sq = d0sq < d1sq ? d0sq : d1sq;
    if (d2sq < d_sq) d_sq = d2sq;
    f64 d_sgn = d0sg < d1sg ? d0sg : d1sg;
    if (d2sg < d_sgn) d_sgn = d2sg;
    f64 root = sqrt(d_sq);
    return d_sgn > 0.0 ? -root : root;
}

static f64 icon_blend_channel(f64 dst, f64 src, f64 a) {
    if (a <= 0.0) return dst;
    return dst * (1.0 - a) + src * a;
}

static IconRgba icon_sample_pixel(f64 u, f64 v, f64 px_size) {
    IconRgba out;
    MemoryZeroStruct(&out);
    f64 aa = 1.6 / px_size;
    f64 tile_d = icon_sd_round_box(u, v, 0.90, 0.90, 0.24);
    f64 tile_a = 1.0 - icon_smoothstep(-aa, aa, tile_d);
    if (tile_a <= 0.0) return out;

    f64 grad = icon_clamp((v + 0.90) / 1.80, 0.0, 1.0);
    f64 bg_r = 0.135 - 0.030 * grad;
    f64 bg_g = 0.158 - 0.032 * grad;
    f64 bg_b = 0.205 - 0.035 * grad;

    f64 du = u + 0.06;
    f64 glow = exp(-((du * du) + v * v) * 2.6);
    bg_r = icon_blend_channel(bg_r, 0.12, glow * 0.38);
    bg_g = icon_blend_channel(bg_g, 0.36, glow * 0.38);
    bg_b = icon_blend_channel(bg_b, 0.32, glow * 0.38);

    f64 rim_w = 2.2 / px_size;
    if (rim_w < 0.045) rim_w = 0.045;
    f64 rim_d = fabs(tile_d + rim_w * 0.5) - rim_w * 0.5;
    f64 rim_a = (1.0 - icon_smoothstep(-aa, aa, rim_d)) * 0.85;
    f64 col_r = icon_blend_channel(bg_r, 0.31, rim_a);
    f64 col_g = icon_blend_channel(bg_g, 0.38, rim_a);
    f64 col_b = icon_blend_channel(bg_b, 0.49, rim_a);

    f64 tri_d = icon_sd_triangle(u, v, -0.44, -0.44, -0.44, 0.44, 0.24, 0.0) - 0.045;
    f64 tri_a = 1.0 - icon_smoothstep(-aa, aa, tri_d);
    f64 tri_grad = icon_clamp((u + 0.48) / 0.78, 0.0, 1.0);
    col_r = icon_blend_channel(col_r, 0.44 + 0.14 * tri_grad, tri_a);
    col_g = icon_blend_channel(col_g, 0.92 - 0.06 * tri_grad, tri_a);
    col_b = icon_blend_channel(col_b, 0.76 + 0.14 * tri_grad, tri_a);

    f64 bar1_d = icon_sd_round_box(u - 0.40, v, 0.065, 0.25, 0.03);
    f64 bar2_d = icon_sd_round_box(u - 0.60, v, 0.065, 0.38, 0.03);
    f64 bar1_a = 1.0 - icon_smoothstep(-aa, aa, bar1_d);
    f64 bar2_a = 1.0 - icon_smoothstep(-aa, aa, bar2_d);
    col_r = icon_blend_channel(col_r, 0.48, bar1_a * 0.92);
    col_g = icon_blend_channel(col_g, 0.84, bar1_a * 0.92);
    col_b = icon_blend_channel(col_b, 0.96, bar1_a * 0.92);
    col_r = icon_blend_channel(col_r, 0.64, bar2_a * 0.96);
    col_g = icon_blend_channel(col_g, 0.93, bar2_a * 0.96);
    col_b = icon_blend_channel(col_b, 0.80, bar2_a * 0.96);

    out.r = col_r;
    out.g = col_g;
    out.b = col_b;
    out.a = tile_a;
    return out;
}

static u8 icon_quant(f64 v) {
    f64 c = icon_clamp(v, 0.0, 1.0) * 255.0 + 0.5;
    i32 n = (i32)c;
    if (n < 0) n = 0;
    if (n > 255) n = 255;
    return (u8)n;
}

static f64 icon_sample_coord(i32 pixel, f64 off, f64 px_size) {
    return (((f64)pixel + 0.5 + off) / px_size) * 2.0 - 1.0;
}

static void icon_render_rgba(i32 size, u8 *out) {
    static const f64 OFFS[3] = {-0.3333, 0.0, 0.3333};
    i32 idx = 0;
    f64 px_size = (f64)size;
    for (i32 y = 0; y < size; y++) {
        for (i32 x = 0; x < size; x++) {
            f64 sr = 0.0;
            f64 sg = 0.0;
            f64 sb = 0.0;
            f64 sa = 0.0;
            for (i32 oi = 0; oi < 3; oi++) {
                f64 v = icon_sample_coord(y, OFFS[oi], px_size);
                for (i32 oj = 0; oj < 3; oj++) {
                    f64 u = icon_sample_coord(x, OFFS[oj], px_size);
                    IconRgba c = icon_sample_pixel(u, v, px_size);
                    sr += c.r * c.a;
                    sg += c.g * c.a;
                    sb += c.b * c.a;
                    sa += c.a;
                }
            }
            f64 a_avg = sa / 9.0;
            f64 r_avg = 0.0;
            f64 g_avg = 0.0;
            f64 b_avg = 0.0;
            if (a_avg > 1e-5) {
                r_avg = sr / sa;
                g_avg = sg / sa;
                b_avg = sb / sa;
            }
            out[idx] = icon_quant(r_avg);
            out[idx + 1] = icon_quant(g_avg);
            out[idx + 2] = icon_quant(b_avg);
            out[idx + 3] = icon_quant(a_avg);
            idx += 4;
        }
    }
}

static void icon_bw_put_bit(IconBitWriter *bw, u32 bit) {
    if (bw->overflow) return;
    bw->bits |= (bit & 1u) << bw->bit_count;
    bw->bit_count++;
    if (bw->bit_count == 8) {
        if (bw->len >= bw->cap) {
            bw->overflow = 1;
            return;
        }
        bw->data[bw->len++] = (u8)bw->bits;
        bw->bits = 0;
        bw->bit_count = 0;
    }
}

static void icon_bw_lsb(IconBitWriter *bw, u32 value, i32 nbits) {
    for (i32 i = 0; i < nbits; i++) {
        icon_bw_put_bit(bw, (value >> i) & 1u);
    }
}

static void icon_bw_msb(IconBitWriter *bw, u32 value, i32 nbits) {
    for (i32 i = nbits - 1; i >= 0; i--) {
        icon_bw_put_bit(bw, (value >> i) & 1u);
    }
}

static void icon_bw_fixed_sym(IconBitWriter *bw, u32 sym) {
    if (sym <= 143u) {
        icon_bw_msb(bw, 0x30u + sym, 8);
    } else if (sym <= 255u) {
        icon_bw_msb(bw, 0x190u + (sym - 144u), 9);
    } else if (sym <= 279u) {
        icon_bw_msb(bw, sym - 256u, 7);
    } else {
        icon_bw_msb(bw, 0xC0u + (sym - 280u), 8);
    }
}

static void icon_deflate_len_code(i32 len, u32 *out_sym, u32 *out_extra, i32 *out_bits) {
    static const i32 BASE[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258,
    };
    static const i32 EXTRA[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0,
    };
    for (i32 i = 28; i >= 0; i--) {
        if (len >= BASE[i]) {
            *out_sym = 257u + (u32)i;
            *out_extra = (u32)(len - BASE[i]);
            *out_bits = EXTRA[i];
            return;
        }
    }
    *out_sym = 257u;
    *out_extra = 0u;
    *out_bits = 0;
}

static void icon_deflate_dist_code(u32 dist, u32 *out_code, u32 *out_extra, i32 *out_bits) {
    static const u32 BASE[30] = {
        1u, 2u, 3u, 4u, 5u, 7u, 9u, 13u, 17u, 25u,
        33u, 49u, 65u, 97u, 129u, 193u, 257u, 385u, 513u, 769u,
        1025u, 1537u, 2049u, 3073u, 4097u, 6145u, 8193u, 12289u, 16385u, 24577u,
    };
    static const i32 EXTRA[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3,
        4, 4, 5, 5, 6, 6, 7, 7, 8, 8,
        9, 9, 10, 10, 11, 11, 12, 12, 13, 13,
    };
    for (i32 i = 29; i >= 0; i--) {
        if (dist >= BASE[i]) {
            *out_code = (u32)i;
            *out_extra = dist - BASE[i];
            *out_bits = EXTRA[i];
            return;
        }
    }
    *out_code = 0u;
    *out_extra = 0u;
    *out_bits = 0;
}

static u32 icon_hash3(const u8 *p) {
    u32 h = ((u32)p[0] << 10) ^ ((u32)p[1] << 5) ^ (u32)p[2];
    return (h * 2654435761u) >> (32 - ICON_HASH_BITS);
}

static i32 icon_match_len(const u8 *raw, usize a, usize b, usize max_len) {
    usize n = 0u;
    while (n < max_len && raw[a + n] == raw[b + n]) n++;
    return (i32)n;
}

static void icon_deflate_fixed(const u8 *raw, usize raw_len, u8 *out, usize cap,
                               usize *out_len) {
    IconBitWriter bw;
    MemoryZeroStruct(&bw);
    bw.data = out;
    bw.cap = cap;
    icon_bw_lsb(&bw, 1u, 1);
    icon_bw_lsb(&bw, 1u, 2);

    u32 *head = (u32 *)os_mem_alloc((usize)ICON_HASH_SIZE * sizeof(u32));
    u32 *prev = (u32 *)os_mem_alloc(raw_len * sizeof(u32));
    if (!head || !prev || raw_len == 0u) {
        os_mem_free(head);
        os_mem_free(prev);
        *out_len = 0u;
        return;
    }
    MemoryZero(head, (usize)ICON_HASH_SIZE * sizeof(u32));
    MemoryZero(prev, raw_len * sizeof(u32));

    usize pos = 0u;
    while (pos < raw_len && !bw.overflow) {
        i32 best_len = 0;
        u32 best_dist = 0u;
        if (pos + (usize)ICON_MIN_MATCH <= raw_len) {
            u32 h = icon_hash3(raw + pos);
            u32 entry = head[h];
            u32 cand = entry ? entry - 1u : 0xFFFFFFFFu;
            usize max_len = raw_len - pos;
            if (max_len > (usize)ICON_MAX_MATCH) max_len = (usize)ICON_MAX_MATCH;
            for (i32 chain = 0; chain < ICON_MAX_CHAIN && cand != 0xFFFFFFFFu; chain++) {
                if (cand >= pos) break;
                u32 dist = (u32)(pos - cand);
                if (dist > (u32)ICON_WINDOW) break;
                i32 n = icon_match_len(raw, pos, (usize)cand, max_len);
                if (n > best_len && n >= ICON_MIN_MATCH) {
                    best_len = n;
                    best_dist = dist;
                    if (best_len >= (i32)max_len) break;
                }
                u32 pv = prev[cand];
                cand = pv ? pv - 1u : 0xFFFFFFFFu;
            }
            prev[pos] = entry;
            head[h] = (u32)pos + 1u;
        }
        if (best_len >= ICON_MIN_MATCH) {
            u32 sym = 0u;
            u32 extra = 0u;
            u32 dcode = 0u;
            u32 dextra = 0u;
            i32 lbits = 0;
            i32 dbits = 0;
            icon_deflate_len_code(best_len, &sym, &extra, &lbits);
            icon_bw_fixed_sym(&bw, sym);
            icon_bw_lsb(&bw, extra, lbits);
            icon_deflate_dist_code(best_dist, &dcode, &dextra, &dbits);
            icon_bw_msb(&bw, dcode, 5);
            icon_bw_lsb(&bw, dextra, dbits);
            for (i32 k = 1; k < best_len; k++) {
                usize ipos = pos + (usize)k;
                if (ipos + (usize)ICON_MIN_MATCH <= raw_len) {
                    u32 h = icon_hash3(raw + ipos);
                    prev[ipos] = head[h];
                    head[h] = (u32)ipos + 1u;
                }
            }
            pos += (usize)best_len;
        } else {
            icon_bw_fixed_sym(&bw, (u32)raw[pos]);
            pos++;
        }
    }
    icon_bw_fixed_sym(&bw, 256u);
    if (bw.bit_count > 0 && bw.len < bw.cap) {
        bw.data[bw.len++] = (u8)bw.bits;
        bw.bits = 0;
        bw.bit_count = 0;
    }
    if (bw.overflow) {
        *out_len = 0u;
    } else {
        *out_len = bw.len;
    }
    os_mem_free(head);
    os_mem_free(prev);
}

static b32 icon_png_chunk_append(u8 *out, usize cap, usize *pos, const char *tag,
                                 const u8 *data, usize len) {
    if (*pos + 12u + len > cap) return 0;
    fc_png_put_u32_be(out + *pos, (u32)len);
    *pos += 4u;
    usize tag_pos = *pos;
    out[*pos] = (u8)tag[0];
    out[*pos + 1] = (u8)tag[1];
    out[*pos + 2] = (u8)tag[2];
    out[*pos + 3] = (u8)tag[3];
    *pos += 4u;
    if (len > 0u) {
        MemoryCopy(out + *pos, data, len);
        *pos += len;
    }
    fc_png_put_u32_be(out + *pos, fc_png_crc32(out + tag_pos, 4u + len));
    *pos += 4u;
    return 1;
}

static b32 icon_encode_png_rgba(i32 w, i32 h, const u8 *rgba, u8 *out, usize cap,
                                usize *out_len) {
    if (w <= 0 || h <= 0 || w * 4 > 4096) return 0;
    usize stride = (usize)w * 4u;
    usize raw_len = ((usize)h) * (stride + 1u);
    if (raw_len > (usize)ICON_RAW_CAP) return 0;
    u8 *raw = (u8 *)os_mem_alloc(raw_len);
    u8 *zlib = (u8 *)os_mem_alloc(ICON_ZLIB_CAP);
    u8 *deflated = (u8 *)os_mem_alloc(ICON_DEFLATE_CAP);
    if (!raw || !zlib || !deflated) {
        os_mem_free(raw);
        os_mem_free(zlib);
        os_mem_free(deflated);
        return 0;
    }
    usize rp = 0u;
    for (i32 y = 0; y < h; y++) {
        raw[rp++] = 0u;
        MemoryCopy(raw + rp, rgba + (usize)y * stride, stride);
        rp += stride;
    }
    usize deflated_len = 0u;
    icon_deflate_fixed(raw, raw_len, deflated, ICON_DEFLATE_CAP, &deflated_len);
    b32 ok = deflated_len > 0u && deflated_len + 6u <= (usize)ICON_ZLIB_CAP;
    usize zlen = 0u;
    if (ok) {
        zlib[0] = 0x78u;
        zlib[1] = 0x01u;
        MemoryCopy(zlib + 2u, deflated, deflated_len);
        zlen = 2u + deflated_len;
        u32 s1 = 1u;
        u32 s2 = 0u;
        fc_png_adler32_bytes(&s1, &s2, raw, raw_len);
        fc_png_put_u32_be(zlib + zlen, (s2 << 16) | s1);
        zlen += 4u;
    }
    static const u8 PNG_SIG[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    usize pos = 0u;
    if (ok && cap >= 8u) {
        MemoryCopy(out, PNG_SIG, 8u);
        pos = 8u;
    } else {
        ok = 0;
    }
    u8 ihdr[13];
    MemoryZero(ihdr, sizeof(ihdr));
    fc_png_put_u32_be(ihdr, (u32)w);
    fc_png_put_u32_be(ihdr + 4u, (u32)h);
    ihdr[8] = 8u;
    ihdr[9] = 6u;
    if (ok && !icon_png_chunk_append(out, cap, &pos, "IHDR", ihdr, sizeof(ihdr))) ok = 0;
    if (ok && !icon_png_chunk_append(out, cap, &pos, "IDAT", zlib, zlen)) ok = 0;
    if (ok && !icon_png_chunk_append(out, cap, &pos, "IEND", NULL, 0u)) ok = 0;
    os_mem_free(raw);
    os_mem_free(zlib);
    os_mem_free(deflated);
    if (!ok) return 0;
    *out_len = pos;
    return 1;
}

static void icon_put_u32_le(u8 *dst, u32 v) {
    dst[0] = (u8)(v & 0xFFu);
    dst[1] = (u8)((v >> 8) & 0xFFu);
    dst[2] = (u8)((v >> 16) & 0xFFu);
    dst[3] = (u8)((v >> 24) & 0xFFu);
}

static u16 icon_get_u16_le(const u8 *src) {
    return (u16)((u32)src[0] | ((u32)src[1] << 8));
}

static u32 icon_get_u32_le(const u8 *src) {
    return (u32)src[0] | ((u32)src[1] << 8) | ((u32)src[2] << 16) | ((u32)src[3] << 24);
}

static b32 icon_encode_dib(i32 w, i32 h, const u8 *rgba, u8 *out, usize cap, usize *out_len) {
    usize xor_len = (usize)w * (usize)h * 4u;
    usize and_stride = (((usize)w + 31u) / 32u) * 4u;
    usize and_len = and_stride * (usize)h;
    usize total = 40u + xor_len + and_len;
    if (total > cap) return 0;
    MemoryZero(out, total);
    icon_put_u32_le(out, 40u);
    icon_put_u32_le(out + 4u, (u32)w);
    icon_put_u32_le(out + 8u, (u32)(h * 2));
    fc_png_put_u16_le(out + 12u, 1u);
    fc_png_put_u16_le(out + 14u, 32u);
    /* Bytes 16..19 are biCompression (0 = BI_RGB); bytes 20..23 are biSizeImage. */
    icon_put_u32_le(out + 16u, 0u);
    icon_put_u32_le(out + 20u, (u32)xor_len);
    usize dst = 40u;
    for (i32 y = h - 1; y >= 0; y--) {
        usize row_off = (usize)y * (usize)w * 4u;
        for (i32 x = 0; x < w; x++) {
            usize p = row_off + (usize)x * 4u;
            out[dst++] = rgba[p + 2u];
            out[dst++] = rgba[p + 1u];
            out[dst++] = rgba[p];
            out[dst++] = rgba[p + 3u];
        }
    }
    usize and_off = 40u + xor_len;
    for (i32 y = 0; y < h; y++) {
        i32 src_y = h - 1 - y;
        usize row_off = (usize)src_y * (usize)w * 4u;
        usize and_row = and_off + (usize)y * and_stride;
        for (i32 x = 0; x < w; x++) {
            if (rgba[row_off + (usize)x * 4u + 3u] < 16u) {
                out[and_row + ((usize)x >> 3)] |= (u8)(0x80u >> ((usize)x & 7u));
            }
        }
    }
    *out_len = total;
    return 1;
}

static b32 icon_build_ico(u8 *ico, usize *ico_len, u8 *rgba32) {
    IconPayload payloads[ICON_ENTRY_COUNT];
    MemoryZero(payloads, sizeof(payloads));
    u8 *rgba = (u8 *)os_mem_alloc((usize)ICON_MAX_SIZE * (usize)ICON_MAX_SIZE * 4u);
    if (!rgba) return 0;
    b32 ok = 1;
    for (i32 i = 0; i < ICON_ENTRY_COUNT && ok; i++) {
        i32 size = ICON_SIZES[i];
        icon_render_rgba(size, rgba);
        if (size == 32) MemoryCopy(rgba32, rgba, 32u * 32u * 4u);
        u8 *payload = (u8 *)os_mem_alloc((usize)ICON_MAX_PAYLOAD);
        if (!payload) {
            ok = 0;
            break;
        }
        usize plen = 0u;
        if (size >= 256) {
            ok = icon_encode_png_rgba(size, size, rgba, payload, ICON_MAX_PAYLOAD, &plen);
        } else {
            ok = icon_encode_dib(size, size, rgba, payload, ICON_MAX_PAYLOAD, &plen);
        }
        payloads[i].data = payload;
        payloads[i].len = plen;
        payloads[i].size = size;
    }
    os_mem_free(rgba);
    if (ok) {
        usize pos = (usize)ICON_HEADER_SIZE + (usize)ICON_ENTRY_SIZE * (usize)ICON_ENTRY_COUNT;
        if (pos > ICON_ICO_CAP) ok = 0;
        for (i32 i = 0; i < ICON_ENTRY_COUNT && ok; i++) {
            if (pos + payloads[i].len > ICON_ICO_CAP) ok = 0;
            else pos += payloads[i].len;
        }
        if (ok) {
            MemoryZero(ico, pos);
            fc_png_put_u16_le(ico, 0u);
            fc_png_put_u16_le(ico + 2u, 1u);
            fc_png_put_u16_le(ico + 4u, (u16)ICON_ENTRY_COUNT);
            u32 offset = (u32)(ICON_HEADER_SIZE + ICON_ENTRY_SIZE * ICON_ENTRY_COUNT);
            for (i32 i = 0; i < ICON_ENTRY_COUNT; i++) {
                u8 *ent = ico + ICON_HEADER_SIZE + i * ICON_ENTRY_SIZE;
                u8 dim = payloads[i].size >= 256 ? 0u : (u8)payloads[i].size;
                ent[0] = dim;
                ent[1] = dim;
                ent[2] = 0u;
                ent[3] = 0u;
                fc_png_put_u16_le(ent + 4u, 1u);
                fc_png_put_u16_le(ent + 6u, 32u);
                icon_put_u32_le(ent + 8u, (u32)payloads[i].len);
                icon_put_u32_le(ent + 12u, offset);
                MemoryCopy(ico + offset, payloads[i].data, payloads[i].len);
                offset += (u32)payloads[i].len;
            }
            *ico_len = pos;
        }
    }
    for (i32 i = 0; i < ICON_ENTRY_COUNT; i++) os_mem_free(payloads[i].data);
    return ok && *ico_len > 0u;
}

static b32 icon_validate_ico(const u8 *ico, usize ico_len) {
    static const u8 PNG_SIG[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    usize hdr_end = (usize)ICON_HEADER_SIZE + (usize)ICON_ENTRY_SIZE * (usize)ICON_ENTRY_COUNT;
    if (!ico || ico_len < hdr_end) return 0;
    if (icon_get_u16_le(ico) != 0u || icon_get_u16_le(ico + 2u) != 1u ||
        icon_get_u16_le(ico + 4u) != (u16)ICON_ENTRY_COUNT) {
        return 0;
    }
    for (i32 i = 0; i < ICON_ENTRY_COUNT; i++) {
        const u8 *ent = ico + ICON_HEADER_SIZE + i * ICON_ENTRY_SIZE;
        i32 sz = ICON_SIZES[i];
        u8 expect_dim = sz >= 256 ? 0u : (u8)sz;
        if (ent[0] != expect_dim || ent[1] != expect_dim) return 0;
        if (icon_get_u16_le(ent + 4u) != 1u || icon_get_u16_le(ent + 6u) != 32u) return 0;
        u32 plen = icon_get_u32_le(ent + 8u);
        u32 poff = icon_get_u32_le(ent + 12u);
        if ((usize)poff < hdr_end || (usize)plen == 0u || (usize)poff + (usize)plen > ico_len) {
            return 0;
        }
        const u8 *p = ico + poff;
        if (sz >= 256) {
            if (plen < 8u || !MemoryMatch(p, PNG_SIG, 8u)) return 0;
        } else {
            u32 xor_len = (u32)(sz * sz * 4);
            if (plen < 40u + xor_len) return 0;
            if (icon_get_u32_le(p) != 40u) return 0;
            if (icon_get_u32_le(p + 4u) != (u32)sz) return 0;
            if (icon_get_u32_le(p + 8u) != (u32)(sz * 2)) return 0;
            if (icon_get_u16_le(p + 12u) != 1u || icon_get_u16_le(p + 14u) != 32u) return 0;
            if (icon_get_u32_le(p + 16u) != 0u) return 0;
            if (icon_get_u32_le(p + 20u) != xor_len) return 0;
        }
    }
    return 1;
}

static u32 icon_build_blob(u8 *blob, const u8 *rgba32) {
    MemoryZero(blob, ICON_BLOB_CAP);
    blob[0] = 'I';
    blob[1] = 'C';
    blob[2] = 'N';
    blob[3] = '1';
    for (usize i = 0; i < 4u; i++) {
        blob[4u + i] = (u8)((32u >> (i * 8u)) & 0xFFu);
        blob[8u + i] = (u8)((32u >> (i * 8u)) & 0xFFu);
    }
    usize pos = 12u;
    for (usize i = 0; i < 32u * 32u * 4u; i += 4u) {
        u8 r = rgba32[i];
        u8 g = rgba32[i + 1u];
        u8 b = rgba32[i + 2u];
        u8 a = rgba32[i + 3u];
        blob[pos++] = b;
        blob[pos++] = g;
        blob[pos++] = r;
        blob[pos++] = a;
    }
    return (u32)pos;
}

static b32 icon_write_or_check(const char *path, const u8 *data, usize len, b32 check_only) {
    if (!check_only) {
        if (!os_file_write_all(path, data, len)) {
            os_stderr_fmt("ERR cannot write %s\n", path);
            return 0;
        }
        return 1;
    }
    usize have_len = 0u;
    u8 *have = os_file_read_alloc(path, len + 1u, &have_len);
    b32 ok = have && have_len == len && MemoryMatch(have, data, len);
    if (!ok) os_stderr_fmt("ERR generated icon differs: %s (run bin/gen_musicplayer_icon)\n", path);
    os_mem_free(have);
    return ok;
}

int main(int argc, char **argv) {
    char ico_path[ICON_ICO_PATH_CAP] = "apps/musicplayer/icon.ico";
    char blob_path[ICON_BLOB_PATH_CAP] = "apps/musicplayer/icon_rgba.bin";
    b32 check_only = 0;
    for (i32 i = 1; i < argc; i++) {
        if (cstr_eq(argv[i], "--check")) {
            check_only = 1;
        } else if (cstr_eq(argv[i], "--ico") && i + 1 < argc) {
            s8_copy_z(s8_from_cstr(argv[++i]), ico_path, sizeof(ico_path));
        } else if (cstr_eq(argv[i], "--blob") && i + 1 < argc) {
            s8_copy_z(s8_from_cstr(argv[++i]), blob_path, sizeof(blob_path));
        } else {
            os_stderr_fmt("usage: gen_musicplayer_icon [--check] [--ico PATH] [--blob PATH]\n");
            return 2;
        }
    }
    u8 *ico = (u8 *)os_mem_alloc(ICON_ICO_CAP);
    u8 *blob = (u8 *)os_mem_alloc(ICON_BLOB_CAP);
    u8 *rgba32 = (u8 *)os_mem_alloc(32u * 32u * 4u);
    if (!ico || !blob || !rgba32) {
        os_mem_free(ico);
        os_mem_free(blob);
        os_mem_free(rgba32);
        os_stderr_fmt("ERR icon allocation failed\n");
        return 1;
    }
    usize ico_len = 0u;
    b32 ok = icon_build_ico(ico, &ico_len, rgba32) && icon_validate_ico(ico, ico_len);
    u32 blob_len = 0u;
    if (ok) blob_len = icon_build_blob(blob, rgba32);
    if (ok) {
        ok = icon_write_or_check(ico_path, ico, ico_len, check_only) &&
             icon_write_or_check(blob_path, blob, (usize)blob_len, check_only);
    }
    if (ok && check_only) os_stdout_fmt("ICON OK: %s %s\n", ico_path, blob_path);
    if (ok && !check_only) {
        os_stdout_fmt("Generated %s (%u bytes), %s\n", ico_path, (u32)ico_len, blob_path);
    }
    if (!ok && !check_only) os_stderr_fmt("ERR icon generation failed\n");
    os_mem_free(ico);
    os_mem_free(blob);
    os_mem_free(rgba32);
    return ok ? 0 : 1;
}
