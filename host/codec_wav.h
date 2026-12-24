#ifndef FASTC_CODEC_WAV_H
#define FASTC_CODEC_WAV_H

#include "base.h"

/*
 * Freestanding, zero-malloc, bounded-loop RIFF / RF64 / Wave64 WAV decoder.
 * Supports:
 *   - 0x0001 PCM (8u, 16s, 24s, 32s LE)
 *   - 0x0003 IEEE Float (32f, 64f LE; NaN/Inf sanitized to 0.0f)
 *   - 0x0006 A-law, 0x0007 mu-law (ITU-T G.711)
 *   - 0x0011 IMA ADPCM, 0x0002 MS ADPCM (mono/stereo, bounded block state)
 *   - 0xFFFE WAVE_FORMAT_EXTENSIBLE (PCM / IEEE Float / A-law / mu-law)
 *   - RF64 (ds64 64-bit data size) and Sony Wave64 (16-byte GUID chunks)
 */

typedef usize (*FcWavReadFn)(void *ud, void *dst, usize bytes);
typedef b32   (*FcWavSeekFn)(void *ud, i64 offset, i32 origin);

enum {
    FC_WAV_SEEK_SET      = 0,
    FC_WAV_SEEK_CUR      = 1,
    FC_WAV_SEEK_END      = 2,
    FC_WAV_FMT_PCM       = 0x0001u,
    FC_WAV_FMT_MS_ADPCM  = 0x0002u,
    FC_WAV_FMT_FLOAT     = 0x0003u,
    FC_WAV_FMT_ALAW      = 0x0006u,
    FC_WAV_FMT_MULAW     = 0x0007u,
    FC_WAV_FMT_IMA_ADPCM = 0x0011u,
    FC_WAV_FMT_EXT       = 0xFFFEu,
    FC_WAV_MAX_CHANNELS  = 32u,
    FC_WAV_MAX_CHUNKS    = 4096u,
    FC_WAV_MAX_COEFFS    = 32u,
};

typedef struct {
    FcWavReadFn read_cb;
    FcWavSeekFn seek_cb;
    void       *ud;
    u32         sample_rate;
    u32         channels;
    u16         bits_per_sample;
    u16         format_tag;
    u16         block_align;
    u16         samples_per_block;
    b32         is_w64;
    u64         data_offset;
    u64         data_bytes;
    u64         fact_frames;
    u64         total_pcm_frames;
    u64         cursor_frame;
    u64         stream_pos;
    /* MS ADPCM predictor coefficients (default 7 pairs or custom from fmt). */
    u16         ms_coeff_count;
    i16         ms_coeff1[FC_WAV_MAX_COEFFS];
    i16         ms_coeff2[FC_WAV_MAX_COEFFS];
    /* Block-local ADPCM decode state (zero heap allocation). */
    u32         adpcm_bytes_left;
    u32         adpcm_cache_count;
    u32         adpcm_cache_pos;
    i16         adpcm_cache[16];
    i32         adpcm_pred[2];
    i32         adpcm_state[2]; /* IMA: step index, MS: delta */
    i32         adpcm_prev[2][2];
    u8          adpcm_pred_idx[2];
} FcWav;

static void fc_wav_zero(void *dst, usize n) {
    u8 *p = (u8 *)dst;
    for (usize i = 0; i < n; ++i) {
        p[i] = 0u;
    }
}

static b32 fc_wav_eq(const u8 *a, const u8 *b, usize n) {
    for (usize i = 0; i < n; ++i) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    return 1;
}

static u16 fc_wav_u16_le(const u8 *p) {
    return (u16)((u16)p[0] | ((u16)p[1] << 8));
}

static i16 fc_wav_i16_le(const u8 *p) {
    return (i16)fc_wav_u16_le(p);
}

static u32 fc_wav_u32_le(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static u64 fc_wav_u64_le(const u8 *p) {
    return (u64)fc_wav_u32_le(p) | ((u64)fc_wav_u32_le(p + 4) << 32);
}

static i32 fc_wav_clamp_i32(i32 v, i32 lo, i32 hi) {
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static f32 fc_wav_read_f32_sanitized(const u8 *p) {
    u32 u = fc_wav_u32_le(p);
    if ((u & 0x7F800000u) == 0x7F800000u) {
        return 0.0f;
    }
    union {
        u32 u;
        f32 f;
    } cvt;
    cvt.u = u;
    return cvt.f;
}

static f32 fc_wav_read_f64_sanitized(const u8 *p) {
    u64 u = fc_wav_u64_le(p);
    if ((u & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL) {
        return 0.0f;
    }
    union {
        u64 u;
        f64 d;
    } cvt_d;
    union {
        u32 u;
        f32 f;
    } cvt_f;
    cvt_d.u = u;
    cvt_f.f = (f32)cvt_d.d;
    if ((cvt_f.u & 0x7F800000u) == 0x7F800000u) {
        return 0.0f;
    }
    return cvt_f.f;
}

static i16 fc_wav_alaw_to_i16(u8 sample) {
    u8 a = (u8)(sample ^ 0x55u);
    i32 t = (i32)((a & 0x0Fu) << 4);
    u32 seg = (u32)((a & 0x70u) >> 4);
    if (seg == 0u) {
        t += 8;
    } else if (seg == 1u) {
        t += 0x108;
    } else {
        t += 0x108;
        t <<= (seg - 1u);
    }
    return (a & 0x80u) ? (i16)t : (i16)(-t);
}

static i16 fc_wav_mulaw_to_i16(u8 sample) {
    u8 u = (u8)~sample;
    i32 t = ((((i32)(u & 0x0Fu) << 3) + 0x84) << ((u & 0x70u) >> 4));
    return (u & 0x80u) ? (i16)(0x84 - t) : (i16)(t - 0x84);
}

static b32 fc_wav_read_exact(FcWav *w, void *dst, usize n) {
    usize got = 0u;
    u8 *out = (u8 *)dst;
    for (u32 iter = 0u; iter < 16u && got < n; ++iter) {
        usize r = w->read_cb(w->ud, out + got, n - got);
        if (r == 0u || r > n - got) {
            return 0;
        }
        got += r;
        w->stream_pos += (u64)r;
    }
    return (got == n) ? 1 : 0;
}

static b32 fc_wav_seek_abs(FcWav *w, u64 pos) {
    if (pos > 0x7FFFFFFFFFFFFFFFULL) {
        return 0;
    }
    if (!w->seek_cb(w->ud, (i64)pos, FC_WAV_SEEK_SET)) {
        return 0;
    }
    w->stream_pos = pos;
    return 1;
}

static void fc_wav_reset_adpcm(FcWav *w) {
    w->adpcm_bytes_left = 0u;
    w->adpcm_cache_count = 0u;
    w->adpcm_cache_pos = 0u;
    fc_wav_zero(w->adpcm_cache, sizeof(w->adpcm_cache));
    fc_wav_zero(w->adpcm_pred, sizeof(w->adpcm_pred));
    fc_wav_zero(w->adpcm_state, sizeof(w->adpcm_state));
    fc_wav_zero(w->adpcm_prev, sizeof(w->adpcm_prev));
    w->adpcm_pred_idx[0] = 0u;
    w->adpcm_pred_idx[1] = 0u;
}

static b32 fc_wav_parse_fmt(FcWav *w, u64 chunk_bytes) {
    static const u8 KS_GUID_TAIL[12] = {
        0x00u, 0x00u, 0x10u, 0x00u, 0x80u, 0x00u, 0x00u, 0xAAu, 0x00u, 0x38u, 0x9Bu, 0x71u
    };
    static const i16 MS_DEF_C1[7] = { 256, 512, 0, 192, 240, 460, 392 };
    static const i16 MS_DEF_C2[7] = { 0, -256, 0, 64, 0, -208, -232 };
    if (chunk_bytes < 16u) {
        return 0;
    }
    u8 buf[256];
    usize to_read = (chunk_bytes > sizeof(buf)) ? sizeof(buf) : (usize)chunk_bytes;
    if (!fc_wav_read_exact(w, buf, to_read)) {
        return 0;
    }
    u16 tag = fc_wav_u16_le(buf + 0);
    u16 ch = fc_wav_u16_le(buf + 2);
    u32 sr = fc_wav_u32_le(buf + 4);
    u16 ba = fc_wav_u16_le(buf + 12);
    u16 bps = fc_wav_u16_le(buf + 14);
    if (ch == 0u || ch > FC_WAV_MAX_CHANNELS || sr == 0u) {
        return 0;
    }
    if (tag == FC_WAV_FMT_EXT) {
        if (to_read < 40u) {
            return 0;
        }
        u16 valid_bits = fc_wav_u16_le(buf + 18);
        if (valid_bits > bps) {
            return 0;
        }
        if (!fc_wav_eq(buf + 28, KS_GUID_TAIL, 12u)) {
            return 0;
        }
        u32 sub_tag = fc_wav_u32_le(buf + 24);
        if (sub_tag != FC_WAV_FMT_PCM && sub_tag != FC_WAV_FMT_FLOAT &&
            sub_tag != FC_WAV_FMT_ALAW && sub_tag != FC_WAV_FMT_MULAW) {
            return 0;
        }
        tag = (u16)sub_tag;
    }
    if (tag == FC_WAV_FMT_PCM) {
        if (bps != 8u && bps != 16u && bps != 24u && bps != 32u) {
            return 0;
        }
        u32 min_ba = (u32)ch * (u32)(bps / 8u);
        if (ba < min_ba) {
            return 0;
        }
    } else if (tag == FC_WAV_FMT_FLOAT) {
        if (bps != 32u && bps != 64u) {
            return 0;
        }
        u32 min_ba = (u32)ch * (u32)(bps / 8u);
        if (ba < min_ba) {
            return 0;
        }
    } else if (tag == FC_WAV_FMT_ALAW || tag == FC_WAV_FMT_MULAW) {
        if (ba < (u32)ch) {
            return 0;
        }
        bps = 8u;
    } else if (tag == FC_WAV_FMT_IMA_ADPCM) {
        if (ch > 2u || ba <= (u32)ch * 4u) {
            return 0;
        }
        u16 spb = (to_read >= 20u) ? fc_wav_u16_le(buf + 18) : 0u;
        u32 calc_spb = 1u + (((u32)ba - (u32)ch * 4u) * 2u) / (u32)ch;
        if (calc_spb == 0u || calc_spb > 65535u) {
            return 0;
        }
        if (spb == 0u || spb > calc_spb) {
            spb = (u16)calc_spb;
        }
        w->samples_per_block = spb;
    } else if (tag == FC_WAV_FMT_MS_ADPCM) {
        if (ch > 2u || ba <= (u32)ch * 7u) {
            return 0;
        }
        u16 spb = (to_read >= 20u) ? fc_wav_u16_le(buf + 18) : 0u;
        u32 calc_spb = 2u + (((u32)ba - (u32)ch * 7u) * 2u) / (u32)ch;
        if (calc_spb == 0u || calc_spb > 65535u) {
            return 0;
        }
        if (spb == 0u || spb > calc_spb) {
            spb = (u16)calc_spb;
        }
        w->samples_per_block = spb;
        w->ms_coeff_count = 7u;
        for (u32 i = 0u; i < 7u; ++i) {
            w->ms_coeff1[i] = MS_DEF_C1[i];
            w->ms_coeff2[i] = MS_DEF_C2[i];
        }
        if (to_read >= 22u) {
            u16 ncoeff = fc_wav_u16_le(buf + 20);
            if (ncoeff >= 7u && ncoeff <= FC_WAV_MAX_COEFFS && to_read >= 22u + (usize)ncoeff * 4u) {
                w->ms_coeff_count = ncoeff;
                for (u32 i = 0u; i < (u32)ncoeff; ++i) {
                    w->ms_coeff1[i] = fc_wav_i16_le(buf + 22u + i * 4u);
                    w->ms_coeff2[i] = fc_wav_i16_le(buf + 24u + i * 4u);
                }
            }
        }
    } else {
        return 0;
    }
    w->format_tag = tag;
    w->channels = (u32)ch;
    w->sample_rate = sr;
    w->block_align = ba;
    w->bits_per_sample = bps;
    return 1;
}

static u64 fc_wav_calc_frames(const FcWav *w, u64 data_bytes, u64 fact_frames) {
    if (w->block_align == 0u) {
        return 0u;
    }
    if (w->format_tag == FC_WAV_FMT_IMA_ADPCM || w->format_tag == FC_WAV_FMT_MS_ADPCM) {
        u64 spb = (u64)w->samples_per_block;
        u64 ba = (u64)w->block_align;
        u64 hdr = (w->format_tag == FC_WAV_FMT_IMA_ADPCM) ? (4u * (u64)w->channels) : (7u * (u64)w->channels);
        u64 max_frames = 0x7FFFFFFFFFFFFFFFULL;
        u64 full_blocks = data_bytes / ba;
        u64 tail = data_bytes % ba;
        u64 frames = (spb > 0u && full_blocks > max_frames / spb) ? max_frames : (full_blocks * spb);
        if (tail >= hdr) {
            u64 base = (w->format_tag == FC_WAV_FMT_IMA_ADPCM) ? 1u : 2u;
            u64 extra = ((tail - hdr) * 2u) / (u64)w->channels;
            u64 pf = (extra > max_frames - base) ? max_frames : (base + extra);
            if (pf > spb) {
                pf = spb;
            }
            frames = (pf > max_frames - frames) ? max_frames : (frames + pf);
        }
        if (fact_frames > 0u && fact_frames < frames) {
            return fact_frames;
        }
        return frames;
    }
    return data_bytes / (u64)w->block_align;
}

static b32 fc_wav_init(FcWav *w, FcWavReadFn read_cb, FcWavSeekFn seek_cb, void *ud) {
    if (!w || !read_cb || !seek_cb) {
        return 0;
    }
    fc_wav_zero(w, sizeof(*w));
    w->read_cb = read_cb;
    w->seek_cb = seek_cb;
    w->ud = ud;

    static const u8 W64_RIFF[16] = {
        0x72u, 0x69u, 0x66u, 0x66u, 0x2Eu, 0x91u, 0xCFu, 0x11u,
        0xA5u, 0xD6u, 0x28u, 0xDBu, 0x04u, 0xC1u, 0x00u, 0x00u
    };
    static const u8 W64_WAVE[16] = {
        0x77u, 0x61u, 0x76u, 0x65u, 0xF3u, 0xACu, 0xD3u, 0x11u,
        0x8Cu, 0xD1u, 0x00u, 0xC0u, 0x4Fu, 0x8Eu, 0xDBu, 0x8Au
    };
    static const u8 W64_FMT[16] = {
        0x66u, 0x6Du, 0x74u, 0x20u, 0xF3u, 0xACu, 0xD3u, 0x11u,
        0x8Cu, 0xD1u, 0x00u, 0xC0u, 0x4Fu, 0x8Eu, 0xDBu, 0x8Au
    };
    static const u8 W64_DATA[16] = {
        0x64u, 0x61u, 0x74u, 0x61u, 0xF3u, 0xACu, 0xD3u, 0x11u,
        0x8Cu, 0xD1u, 0x00u, 0xC0u, 0x4Fu, 0x8Eu, 0xDBu, 0x8Au
    };
    static const u8 W64_FACT[16] = {
        0x66u, 0x61u, 0x63u, 0x74u, 0xF3u, 0xACu, 0xD3u, 0x11u,
        0x8Cu, 0xD1u, 0x00u, 0xC0u, 0x4Fu, 0x8Eu, 0xDBu, 0x8Au
    };

    u8 hdr[40];
    if (!fc_wav_read_exact(w, hdr, 12u)) {
        return 0;
    }
    b32 is_rf64 = 0;
    u64 offset = 12u;
    if (fc_wav_eq(hdr, (const u8 *)"RIFF", 4u) && fc_wav_eq(hdr + 8, (const u8 *)"WAVE", 4u)) {
        w->is_w64 = 0;
    } else if (fc_wav_eq(hdr, (const u8 *)"RF64", 4u) && fc_wav_eq(hdr + 8, (const u8 *)"WAVE", 4u)) {
        w->is_w64 = 0;
        is_rf64 = 1;
    } else if (fc_wav_eq(hdr, W64_RIFF, 12u)) {
        if (!fc_wav_read_exact(w, hdr + 12u, 28u)) {
            return 0;
        }
        if (!fc_wav_eq(hdr, W64_RIFF, 16u) || !fc_wav_eq(hdr + 24u, W64_WAVE, 16u)) {
            return 0;
        }
        w->is_w64 = 1;
        offset = 40u;
    } else {
        return 0;
    }

    b32 have_fmt = 0;
    b32 have_data = 0;
    b32 have_ds64 = 0;
    u64 ds64_data_size = 0u;
    u64 ds64_sample_count = 0u;
    u64 fact_frames = 0u;
    u64 raw_data_size = 0u;

    for (u32 ci = 0u; ci < FC_WAV_MAX_CHUNKS; ++ci) {
        u8 chdr[24];
        u64 hdr_len = w->is_w64 ? 24u : 8u;
        if (!fc_wav_read_exact(w, chdr, (usize)hdr_len)) {
            break;
        }
        u64 payload_off = offset + hdr_len;
        u64 payload_len = 0u;
        u64 next_off = 0u;
        b32 is_fmt = 0;
        b32 is_data = 0;
        b32 is_ds64 = 0;
        b32 is_fact = 0;
        if (w->is_w64) {
            u64 total_sz = fc_wav_u64_le(chdr + 16);
            if (total_sz < 24u || total_sz > 0x7FFFFFFFFFFFFFE0ULL) {
                break;
            }
            payload_len = total_sz - 24u;
            u64 aligned = (total_sz + 7u) & ~7ULL;
            if (aligned > 0x7FFFFFFFFFFFFFFFULL - offset) {
                break;
            }
            next_off = offset + aligned;
            is_fmt = fc_wav_eq(chdr, W64_FMT, 16u);
            is_data = fc_wav_eq(chdr, W64_DATA, 16u);
            is_fact = fc_wav_eq(chdr, W64_FACT, 16u);
        } else {
            payload_len = (u64)fc_wav_u32_le(chdr + 4);
            u64 padded = payload_len + (payload_len & 1u);
            if (padded > 0x7FFFFFFFFFFFFFFFULL - payload_off) {
                break;
            }
            next_off = payload_off + padded;
            is_fmt = fc_wav_eq(chdr, (const u8 *)"fmt ", 4u);
            is_data = fc_wav_eq(chdr, (const u8 *)"data", 4u);
            is_ds64 = is_rf64 && fc_wav_eq(chdr, (const u8 *)"ds64", 4u);
            is_fact = fc_wav_eq(chdr, (const u8 *)"fact", 4u);
        }
        if (next_off <= offset) {
            break;
        }
        if (is_ds64 && payload_len >= 24u) {
            u8 dbuf[24];
            if (!fc_wav_read_exact(w, dbuf, 24u)) {
                return 0;
            }
            ds64_data_size = fc_wav_u64_le(dbuf + 8);
            ds64_sample_count = fc_wav_u64_le(dbuf + 16);
            have_ds64 = 1;
        } else if (is_fmt && !have_fmt) {
            if (!fc_wav_parse_fmt(w, payload_len)) {
                return 0;
            }
            have_fmt = 1;
        } else if (is_fact && payload_len >= 4u) {
            u8 fbuf[4];
            if (fc_wav_read_exact(w, fbuf, 4u)) {
                fact_frames = (u64)fc_wav_u32_le(fbuf);
            }
        } else if (is_data && !have_data) {
            w->data_offset = payload_off;
            raw_data_size = payload_len;
            have_data = 1;
            if (have_fmt && (!is_rf64 || have_ds64)) {
                break;
            }
        }
        if (!fc_wav_seek_abs(w, next_off)) {
            break;
        }
        offset = next_off;
    }

    if (!have_fmt || !have_data) {
        return 0;
    }
    w->data_bytes = (is_rf64 && have_ds64 && raw_data_size == 0xFFFFFFFFULL)
        ? ds64_data_size
        : raw_data_size;
    u64 fframes = (is_rf64 && have_ds64 && ds64_sample_count > 0u)
        ? ds64_sample_count
        : fact_frames;
    w->fact_frames = fframes;
    w->total_pcm_frames = fc_wav_calc_frames(w, w->data_bytes, fframes);
    w->cursor_frame = 0u;
    fc_wav_reset_adpcm(w);
    return fc_wav_seek_abs(w, w->data_offset);
}

static void fc_wav_clamp_file_size(FcWav *w, u64 file_size) {
    if (!w) {
        return;
    }
    u64 avail = (file_size > w->data_offset) ? (file_size - w->data_offset) : 0u;
    if (w->data_bytes > avail) {
        w->data_bytes = avail;
        w->total_pcm_frames = fc_wav_calc_frames(w, w->data_bytes, w->fact_frames);
    }
}

static i32 fc_wav_ms_calc(i32 p0, i32 p1, i32 c1, i32 c2, i32 nib, i32 delta) {
    i64 pred = (((i64)p1 * (i64)c1) + ((i64)p0 * (i64)c2)) >> 8;
    i64 val = pred + (i64)nib * (i64)delta;
    if (val < -32768) {
        return -32768;
    }
    if (val > 32767) {
        return 32767;
    }
    return (i32)val;
}

static b32 fc_wav_refill_ima(FcWav *w) {
    static const i16 STEP_TBL[89] = {
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
        50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
        253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
        1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
        3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487,
        12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
    };
    static const i8 IDX_TBL[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };
    u32 ch = w->channels;
    if (w->adpcm_bytes_left == 0u) {
        u8 hdr[8];
        u32 hlen = ch * 4u;
        if (!fc_wav_read_exact(w, hdr, (usize)hlen)) {
            return 0;
        }
        w->adpcm_bytes_left = (u32)w->block_align - hlen;
        for (u32 c = 0u; c < ch; ++c) {
            i32 pred = (i32)fc_wav_i16_le(hdr + c * 4u);
            i32 idx = fc_wav_clamp_i32((i32)hdr[c * 4u + 2u], 0, 88);
            w->adpcm_pred[c] = pred;
            w->adpcm_state[c] = idx;
            w->adpcm_cache[c] = (i16)pred;
        }
        w->adpcm_cache_pos = 0u;
        w->adpcm_cache_count = 1u;
        return 1;
    }
    if (w->adpcm_bytes_left < ch * 4u) {
        return 0;
    }
    for (u32 c = 0u; c < ch; ++c) {
        u8 nibs[4];
        if (!fc_wav_read_exact(w, nibs, 4u)) {
            return 0;
        }
        w->adpcm_bytes_left -= 4u;
        i32 pred = w->adpcm_pred[c];
        i32 idx = w->adpcm_state[c];
        for (u32 b = 0u; b < 4u; ++b) {
            for (u32 k = 0u; k < 2u; ++k) {
                u32 nib = (k == 0u) ? (u32)(nibs[b] & 0x0Fu) : (u32)(nibs[b] >> 4);
                i32 step = (i32)STEP_TBL[idx];
                i32 diff = step >> 3;
                if (nib & 1u) {
                    diff += step >> 2;
                }
                if (nib & 2u) {
                    diff += step >> 1;
                }
                if (nib & 4u) {
                    diff += step;
                }
                if (nib & 8u) {
                    diff = -diff;
                }
                pred = fc_wav_clamp_i32(pred + diff, -32768, 32767);
                idx = fc_wav_clamp_i32(idx + (i32)IDX_TBL[nib], 0, 88);
                w->adpcm_cache[(b * 2u + k) * ch + c] = (i16)pred;
            }
        }
        w->adpcm_pred[c] = pred;
        w->adpcm_state[c] = idx;
    }
    w->adpcm_cache_pos = 0u;
    w->adpcm_cache_count = 8u;
    return 1;
}

static b32 fc_wav_refill_ms(FcWav *w) {
    static const i32 ADAPT_TBL[16] = {
        230, 230, 230, 230, 307, 409, 512, 614, 768, 614, 512, 409, 307, 230, 230, 230
    };
    u32 ch = w->channels;
    if (w->adpcm_bytes_left == 0u) {
        u8 hdr[14];
        u32 hlen = ch * 7u;
        if (!fc_wav_read_exact(w, hdr, (usize)hlen)) {
            return 0;
        }
        w->adpcm_bytes_left = (u32)w->block_align - hlen;
        if (ch == 1u) {
            u8 p = hdr[0];
            if (p >= w->ms_coeff_count) {
                return 0;
            }
            w->adpcm_pred_idx[0] = p;
            w->adpcm_state[0] = (i32)fc_wav_i16_le(hdr + 1);
            w->adpcm_prev[0][1] = (i32)fc_wav_i16_le(hdr + 3);
            w->adpcm_prev[0][0] = (i32)fc_wav_i16_le(hdr + 5);
            w->adpcm_cache[0] = (i16)w->adpcm_prev[0][0];
            w->adpcm_cache[1] = (i16)w->adpcm_prev[0][1];
        } else {
            u8 p0 = hdr[0];
            u8 p1 = hdr[1];
            if (p0 >= w->ms_coeff_count || p1 >= w->ms_coeff_count) {
                return 0;
            }
            w->adpcm_pred_idx[0] = p0;
            w->adpcm_pred_idx[1] = p1;
            w->adpcm_state[0] = (i32)fc_wav_i16_le(hdr + 2);
            w->adpcm_state[1] = (i32)fc_wav_i16_le(hdr + 4);
            w->adpcm_prev[0][1] = (i32)fc_wav_i16_le(hdr + 6);
            w->adpcm_prev[1][1] = (i32)fc_wav_i16_le(hdr + 8);
            w->adpcm_prev[0][0] = (i32)fc_wav_i16_le(hdr + 10);
            w->adpcm_prev[1][0] = (i32)fc_wav_i16_le(hdr + 12);
            w->adpcm_cache[0] = (i16)w->adpcm_prev[0][0];
            w->adpcm_cache[1] = (i16)w->adpcm_prev[1][0];
            w->adpcm_cache[2] = (i16)w->adpcm_prev[0][1];
            w->adpcm_cache[3] = (i16)w->adpcm_prev[1][1];
        }
        w->adpcm_cache_pos = 0u;
        w->adpcm_cache_count = 2u;
        return 1;
    }
    u8 byte = 0u;
    if (!fc_wav_read_exact(w, &byte, 1u)) {
        return 0;
    }
    w->adpcm_bytes_left -= 1u;
    u32 u0 = (u32)(byte >> 4);
    u32 u1 = (u32)(byte & 0x0Fu);
    i32 n0 = (u0 & 8u) ? (i32)(u0 | 0xFFFFFFF0u) : (i32)u0;
    i32 n1 = (u1 & 8u) ? (i32)(u1 | 0xFFFFFFF0u) : (i32)u1;
    if (ch == 1u) {
        u8 p = w->adpcm_pred_idx[0];
        i32 c1 = (i32)w->ms_coeff1[p];
        i32 c2 = (i32)w->ms_coeff2[p];
        i32 s0 = fc_wav_ms_calc(w->adpcm_prev[0][0], w->adpcm_prev[0][1], c1, c2, n0, w->adpcm_state[0]);
        i64 d0 = ((i64)ADAPT_TBL[u0] * (i64)w->adpcm_state[0]) >> 8;
        w->adpcm_state[0] = (i32)((d0 < 16) ? 16 : (d0 > 0x7FFFFFFF) ? 0x7FFFFFFF : d0);
        w->adpcm_prev[0][0] = w->adpcm_prev[0][1];
        w->adpcm_prev[0][1] = s0;
        i32 s1 = fc_wav_ms_calc(w->adpcm_prev[0][0], w->adpcm_prev[0][1], c1, c2, n1, w->adpcm_state[0]);
        i64 d1 = ((i64)ADAPT_TBL[u1] * (i64)w->adpcm_state[0]) >> 8;
        w->adpcm_state[0] = (i32)((d1 < 16) ? 16 : (d1 > 0x7FFFFFFF) ? 0x7FFFFFFF : d1);
        w->adpcm_prev[0][0] = w->adpcm_prev[0][1];
        w->adpcm_prev[0][1] = s1;
        w->adpcm_cache[0] = (i16)s0;
        w->adpcm_cache[1] = (i16)s1;
        w->adpcm_cache_count = 2u;
    } else {
        i32 ns[2] = { n0, n1 };
        u32 us[2] = { u0, u1 };
        for (u32 c = 0u; c < 2u; ++c) {
            u8 p = w->adpcm_pred_idx[c];
            i32 s = fc_wav_ms_calc(w->adpcm_prev[c][0], w->adpcm_prev[c][1],
                                   (i32)w->ms_coeff1[p], (i32)w->ms_coeff2[p], ns[c], w->adpcm_state[c]);
            i64 d = ((i64)ADAPT_TBL[us[c]] * (i64)w->adpcm_state[c]) >> 8;
            w->adpcm_state[c] = (i32)((d < 16) ? 16 : (d > 0x7FFFFFFF) ? 0x7FFFFFFF : d);
            w->adpcm_prev[c][0] = w->adpcm_prev[c][1];
            w->adpcm_prev[c][1] = s;
            w->adpcm_cache[c] = (i16)s;
        }
        w->adpcm_cache_count = 1u;
    }
    w->adpcm_cache_pos = 0u;
    return 1;
}

static u64 fc_wav_read_f32(FcWav *w, u64 frames, f32 *out) {
    if (!w || !w->read_cb || frames == 0u || w->channels == 0u || w->block_align == 0u) {
        return 0u;
    }
    if (w->cursor_frame >= w->total_pcm_frames) {
        return 0u;
    }
    u64 rem = w->total_pcm_frames - w->cursor_frame;
    if (frames > rem) {
        frames = rem;
    }
    u32 ch = w->channels;
    u64 done = 0u;

    if (w->format_tag == FC_WAV_FMT_IMA_ADPCM || w->format_tag == FC_WAV_FMT_MS_ADPCM) {
        while (done < frames) {
            if (w->adpcm_cache_pos >= w->adpcm_cache_count) {
                b32 ok = (w->format_tag == FC_WAV_FMT_IMA_ADPCM)
                    ? fc_wav_refill_ima(w)
                    : fc_wav_refill_ms(w);
                if (!ok) {
                    break;
                }
            }
            if (out) {
                for (u32 c = 0u; c < ch; ++c) {
                    out[done * (u64)ch + (u64)c] = (f32)w->adpcm_cache[w->adpcm_cache_pos * ch + c] * (1.0f / 32768.0f);
                }
            }
            w->adpcm_cache_pos += 1u;
            done += 1u;
            w->cursor_frame += 1u;
        }
        return done;
    }

    u8 raw[2048];
    u64 ba = (u64)w->block_align;
    u64 max_batch = (u64)sizeof(raw) / ba;
    if (max_batch == 0u) {
        max_batch = 1u;
    }
    u32 bps_bytes = (w->format_tag == FC_WAV_FMT_ALAW || w->format_tag == FC_WAV_FMT_MULAW)
        ? 1u
        : (u32)(w->bits_per_sample / 8u);
    while (done < frames) {
        u64 chunk = frames - done;
        if (chunk > max_batch) {
            chunk = max_batch;
        }
        usize need = (usize)(chunk * ba);
        if (need > sizeof(raw)) {
            break;
        }
        usize got = w->read_cb(w->ud, raw, need);
        u64 got_frames = (u64)got / ba;
        w->stream_pos += (u64)got;
        if (got_frames == 0u) {
            break;
        }
        if (out) {
            for (u64 f = 0u; f < got_frames; ++f) {
                const u8 *fp = raw + (usize)(f * ba);
                f32 *op = out + (done + f) * (u64)ch;
                for (u32 c = 0u; c < ch; ++c) {
                    const u8 *sp = fp + (usize)(c * bps_bytes);
                    f32 v = 0.0f;
                    if (w->format_tag == FC_WAV_FMT_PCM) {
                        if (bps_bytes == 1u) {
                            v = ((f32)sp[0] - 128.0f) * (1.0f / 128.0f);
                        } else if (bps_bytes == 2u) {
                            v = (f32)fc_wav_i16_le(sp) * (1.0f / 32768.0f);
                        } else if (bps_bytes == 3u) {
                            u32 s = (u32)sp[0] | ((u32)sp[1] << 8) | ((u32)sp[2] << 16);
                            if (s & 0x800000u) {
                                s |= 0xFF000000u;
                            }
                            v = (f32)(i32)s * (1.0f / 8388608.0f);
                        } else {
                            v = (f32)((f64)(i32)fc_wav_u32_le(sp) * (1.0 / 2147483648.0));
                        }
                    } else if (w->format_tag == FC_WAV_FMT_FLOAT) {
                        v = (bps_bytes == 4u) ? fc_wav_read_f32_sanitized(sp) : fc_wav_read_f64_sanitized(sp);
                    } else if (w->format_tag == FC_WAV_FMT_ALAW) {
                        v = (f32)fc_wav_alaw_to_i16(sp[0]) * (1.0f / 32768.0f);
                    } else if (w->format_tag == FC_WAV_FMT_MULAW) {
                        v = (f32)fc_wav_mulaw_to_i16(sp[0]) * (1.0f / 32768.0f);
                    }
                    op[c] = v;
                }
            }
        }
        done += got_frames;
        w->cursor_frame += got_frames;
        if (got_frames < chunk) {
            break;
        }
    }
    return done;
}

static b32 fc_wav_seek_frame(FcWav *w, u64 target_frame) {
    if (!w || !w->seek_cb || w->block_align == 0u) {
        return 0;
    }
    if (target_frame > w->total_pcm_frames) {
        target_frame = w->total_pcm_frames;
    }
    if (w->format_tag == FC_WAV_FMT_IMA_ADPCM || w->format_tag == FC_WAV_FMT_MS_ADPCM) {
        if (w->samples_per_block == 0u) {
            return 0;
        }
        u64 blk = target_frame / (u64)w->samples_per_block;
        u64 skip = target_frame % (u64)w->samples_per_block;
        u64 byte_off = blk * (u64)w->block_align;
        if (byte_off > 0x7FFFFFFFFFFFFFFFULL - w->data_offset) {
            return 0;
        }
        if (!fc_wav_seek_abs(w, w->data_offset + byte_off)) {
            return 0;
        }
        w->cursor_frame = blk * (u64)w->samples_per_block;
        fc_wav_reset_adpcm(w);
        if (skip > 0u && fc_wav_read_f32(w, skip, (f32 *)0) != skip) {
            return 0;
        }
        return 1;
    }
    if (target_frame > 0x7FFFFFFFFFFFFFFFULL / (u64)w->block_align) {
        return 0;
    }
    u64 byte_off = target_frame * (u64)w->block_align;
    if (byte_off > 0x7FFFFFFFFFFFFFFFULL - w->data_offset) {
        return 0;
    }
    if (!fc_wav_seek_abs(w, w->data_offset + byte_off)) {
        return 0;
    }
    w->cursor_frame = target_frame;
    return 1;
}

#endif
