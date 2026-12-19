/*
 * Zero-dependency Standard MIDI File (SMF Type 0, 1, 2) parser, fast probe/tag
 * extractor, and streaming OPL3 48kHz stereo float32 decoder backed by opl.h.
 *
 * Verified opl.h native synthesis rate:
 *   YMF262 (OPL3) clock / 288 = 14318180 / 288 = 49715.90278 Hz (~49716 Hz).
 *   DOSMid's freqtable/octavetable places melodic notes 1 octave (+12 semitones)
 *   above concert pitch, so melodic channels (ch != 9) shift down 12 semitones
 *   when note >= 12. Percussion (ch == 9) keeps its exact GM drum note index.
 */

#include "midi_decoder.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#if defined(__clang__)
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
#endif

#define OPL_IMPLEMENTATION
#include "opl.h"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

enum {
    MIDI_OPL_NATIVE_RATE  = 49716u,
    MIDI_OUT_RATE         = 48000u,
    MIDI_SRC_BUF_FRAMES   = 512,
    MIDI_MAX_FILE_BYTES   = 16 * 1024 * 1024,
    MIDI_MAX_TRACKS       = 1024u,
    MIDI_MAX_TEMPOS       = 65536u,
    MIDI_MAX_EVENTS       = (1u << 20),
    MIDI_DEFAULT_USEC_QN  = 500000u, /* 120 BPM */
};

static const f32 MIDI_RELEASE_TAIL_SEC = 0.8f;
static const f32 MIDI_MIN_DURATION_SEC = 0.1f;
static const f32 MIDI_MAX_DURATION_SEC = 3600.0f;
static const f32 MIDI_FADE_OUT_SEC     = 0.020f;
static const f64 MIDI_NATIVE_RATE_F64  = 49715.90277777778;

typedef struct {
    u64 tick;
    u32 order;
    u32 usec_per_qnote;
} MidiTempo;

typedef struct {
    u64 tick;
    u32 order;
    u8  status;
    u8  d1;
    u8  d2;
    u8  pad;
} MidiRawEvent;

typedef struct {
    f32 time_sec;
    u8  status;
    u8  d1;
    u8  d2;
    u8  pad;
} MidiEvent;

typedef struct {
    MidiTempo    *tempos;
    u32           tempo_count;
    u32           tempo_cap;
    MidiRawEvent *raw_events;
    u32           ev_count;
    u32           ev_cap;
    u32           next_order;
    u16           format;
    u16           num_tracks;
    b32           is_smpte;
    u16           ticks_per_qnote;
    f64           smpte_sec_per_tick;
    u64           last_voice_tick;
    u64           last_any_tick;
    b32           has_voice_event;
    b32           want_events;
    MediaCodecTags *tags;
} MidiParseCtx;

struct MidiDecoder {
    opl_t     *opl;
    MidiEvent *events;
    u32        ev_count;
    u32        ev_idx;

    f32        duration_sec;
    u64        total_out_frames;
    u64        cur_out_frame;
    f64        opl_sec;

    /* Per-channel state for proper GM volume (CC7 * CC11) and pitch bend */
    u8         ch_cc7[16];
    u8         ch_cc11[16];
    i32        ch_pitch[16];

    /* OPL3 native-rate stereo buffer + linear resampler state (49716 -> 48000) */
    f32        src_buf[MIDI_SRC_BUF_FRAMES * 2];
    i32        src_len;
    i32        src_idx;
    f64        src_frac;
    f32        prev_l;
    f32        prev_r;
    b32        has_prev;
};

/* ---------- File I/O helpers (UTF-8 Windows + POSIX) ---------- */

static FILE *midi_fopen_rb(const char *path) {
    if (!path || !path[0]) {
        return NULL;
    }
#ifdef _WIN32
    wchar_t wide[4096];
    wchar_t tmp[4096];
    int n = MultiByteToWideChar(CP_UTF8, 0, path, -1, tmp, 4096);
    if (n <= 0) {
        return NULL;
    }
    usize len = (usize)(n - 1);
    int already_ext = (len >= 4u && tmp[0] == L'\\' && tmp[1] == L'\\' &&
                       (tmp[2] == L'?' || tmp[2] == L'.') && tmp[3] == L'\\');
    if (len >= 248u && !already_ext) {
        for (usize i = 0; i < len; ++i) {
            if (tmp[i] == L'/') {
                tmp[i] = L'\\';
            }
        }
        int is_unc = (len >= 2u && tmp[0] == L'\\' && tmp[1] == L'\\');
        const wchar_t *prefix = is_unc ? L"\\\\?\\UNC\\" : L"\\\\?\\";
        usize plen = is_unc ? 8u : 4u;
        const wchar_t *src = is_unc ? (tmp + 2) : tmp;
        usize slen = is_unc ? (len - 2u) : len;
        if (plen + slen + 1u > 4096u) {
            return NULL;
        }
        memcpy(wide, prefix, plen * sizeof(wchar_t));
        memcpy(wide + plen, src, (slen + 1u) * sizeof(wchar_t));
    } else {
        if (len + 1u > 4096u) {
            return NULL;
        }
        memcpy(wide, tmp, (len + 1u) * sizeof(wchar_t));
    }
    return _wfopen(wide, L"rb");
#else
    return fopen(path, "rb");
#endif
}

static b32 midi_fp_seek(FILE *fp, i64 offset, int origin) {
#ifdef _WIN32
    return _fseeki64(fp, (__int64)offset, origin) == 0;
#else
    return fseeko(fp, (off_t)offset, origin) == 0;
#endif
}

static b32 midi_fp_tell(FILE *fp, i64 *out_pos) {
#ifdef _WIN32
    __int64 p = _ftelli64(fp);
    if (p < 0) {
        return 0;
    }
    *out_pos = (i64)p;
    return 1;
#else
    off_t p = ftello(fp);
    if (p < 0) {
        return 0;
    }
    *out_pos = (i64)p;
    return 1;
#endif
}

/* ---------- Binary reading helpers ---------- */

static u16 midi_read_be16(const u8 *p) {
    return (u16)(((u16)p[0] << 8) | (u16)p[1]);
}

static u32 midi_read_be32(const u8 *p) {
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

static b32 midi_read_vlq(const u8 *data, usize end, usize *io_pos, u32 *out_val) {
    u32 val = 0;
    usize pos = *io_pos;
    for (i32 i = 0; i < 4; ++i) {
        if (pos >= end) {
            return 0;
        }
        u8 b = data[pos++];
        val = (val << 7) | (u32)(b & 0x7Fu);
        if ((b & 0x80u) == 0u) {
            *io_pos = pos;
            *out_val = val;
            return 1;
        }
    }
    /* Overlong VLQ (> 4 bytes): fail cleanly to prevent desync */
    return 0;
}

/* ---------- Tag sanitization & packing helpers ---------- */

static b32 midi_is_valid_utf8(const u8 *s, usize len) {
    usize i = 0;
    while (i < len) {
        u8 c = s[i];
        if (c < 0x80u) {
            i++;
        } else if ((c & 0xE0u) == 0xC0u) {
            if (i + 1u >= len || (s[i + 1u] & 0xC0u) != 0x80u || c < 0xC2u) {
                return 0;
            }
            i += 2u;
        } else if ((c & 0xF0u) == 0xE0u) {
            if (i + 2u >= len ||
                (s[i + 1u] & 0xC0u) != 0x80u ||
                (s[i + 2u] & 0xC0u) != 0x80u) {
                return 0;
            }
            i += 3u;
        } else if ((c & 0xF8u) == 0xF0u && c <= 0xF4u) {
            if (i + 3u >= len ||
                (s[i + 1u] & 0xC0u) != 0x80u ||
                (s[i + 2u] & 0xC0u) != 0x80u ||
                (s[i + 3u] & 0xC0u) != 0x80u) {
                return 0;
            }
            i += 4u;
        } else {
            return 0;
        }
    }
    return 1;
}

static usize midi_sanitize_text(const u8 *src, usize src_len, char *dst, usize dst_cap) {
    if (!dst || dst_cap == 0u) {
        return 0u;
    }
    dst[0] = '\0';
    if (!src || src_len == 0u || dst_cap < 2u) {
        return 0u;
    }
    /* Cap raw scan so giant text blobs stay cheap */
    if (src_len > 512u) {
        src_len = 512u;
    }
    b32 utf8 = midi_is_valid_utf8(src, src_len);
    usize out = 0u;
    b32 prev_space = 1;

    for (usize i = 0; i < src_len && out + 1u < dst_cap; ++i) {
        u8 c = src[i];
        if (c == 0u) {
            break;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == 0x1Fu) {
            if (!prev_space && out + 1u < dst_cap) {
                dst[out++] = ' ';
                prev_space = 1;
            }
            continue;
        }
        if (c < 0x20u || c == 0x7Fu) {
            continue;
        }
        if (c < 0x80u) {
            dst[out++] = (char)c;
            prev_space = 0;
        } else if (utf8) {
            usize seq = 1u;
            if ((c & 0xE0u) == 0xC0u) {
                seq = 2u;
            } else if ((c & 0xF0u) == 0xE0u) {
                seq = 3u;
            } else if ((c & 0xF8u) == 0xF0u) {
                seq = 4u;
            }
            if (i + seq > src_len || out + seq >= dst_cap) {
                break;
            }
            memcpy(dst + out, src + i, seq);
            out += seq;
            i += seq - 1u;
            prev_space = 0;
        } else {
            /* Latin-1 byte -> 2-byte UTF-8 */
            if (out + 2u >= dst_cap) {
                break;
            }
            dst[out++] = (char)(0xC0u | (c >> 6));
            dst[out++] = (char)(0x80u | (c & 0x3Fu));
            prev_space = 0;
        }
    }

    while (out > 0u && dst[out - 1u] == ' ') {
        out--;
    }
    dst[out] = '\0';
    return out;
}

static b32 midi_extra_has_key(const char *extra, const char *key, usize klen) {
    const char *p = extra;
    while (*p) {
        const char *sep = strchr(p, '\x1f');
        const char *eq = strchr(p, '=');
        if (eq && (!sep || eq < sep)) {
            if ((usize)(eq - p) == klen && memcmp(p, key, klen) == 0) {
                return 1;
            }
        }
        if (!sep) {
            break;
        }
        p = sep + 1;
    }
    return 0;
}

static void midi_extra_put(MediaCodecTags *tags, const char *key, const char *val) {
    if (!tags || !key || !val || !val[0]) {
        return;
    }
    usize klen = strlen(key);
    if (midi_extra_has_key(tags->extra_tags, key, klen)) {
        return;
    }
    usize cur = strlen(tags->extra_tags);
    usize vlen = strlen(val);
    usize prefix = (cur > 0u ? 1u : 0u) + klen + 1u;
    if (cur + prefix >= sizeof(tags->extra_tags)) {
        return;
    }
    usize avail = sizeof(tags->extra_tags) - 1u - cur - prefix;
    if (vlen > avail) {
        if (avail < 8u) {
            return;
        }
        vlen = avail;
        while (vlen > 0u && (((u8)val[vlen - 1u] & 0xC0u) == 0x80u)) {
            vlen--;
        }
        if (vlen > 0u && ((u8)val[vlen - 1u] >= 0xC0u)) {
            vlen--;
        }
        if (vlen == 0u) {
            return;
        }
    }
    if (cur > 0u) {
        tags->extra_tags[cur++] = '\x1f';
    }
    memcpy(tags->extra_tags + cur, key, klen);
    cur += klen;
    tags->extra_tags[cur++] = '=';
    memcpy(tags->extra_tags + cur, val, vlen);
    cur += vlen;
    tags->extra_tags[cur] = '\0';
}

static b32 midi_has_printable_alnum(const char *s) {
    for (usize i = 0; s[i] != '\0'; ++i) {
        u8 c = (u8)s[i];
        if ((c >= '0' && c <= '9') ||
            (c >= 'A' && c <= 'Z') ||
            (c >= 'a' && c <= 'z') ||
            c >= 0x80u) {
            return 1;
        }
    }
    return 0;
}

static void midi_apply_meta_tag(MediaCodecTags *tags, u8 meta_type, const u8 *data, usize len) {
    if (!tags || len == 0u) {
        return;
    }
    if (meta_type == 0x03u) {
        if (tags->title[0] == '\0') {
            char tmp[MEDIA_CODEC_TAG_STR_MAX];
            if (midi_sanitize_text(data, len, tmp, sizeof(tmp)) > 0u &&
                midi_has_printable_alnum(tmp)) {
                memcpy(tags->title, tmp, strlen(tmp) + 1u);
            }
        }
    } else if (meta_type == 0x02u) {
        char tmp[128];
        if (midi_sanitize_text(data, len, tmp, sizeof(tmp)) > 0u &&
            midi_has_printable_alnum(tmp)) {
            midi_extra_put(tags, "copyright", tmp);
        }
    } else if (meta_type == 0x01u) {
        if (len <= 128u) {
            char tmp[128];
            if (midi_sanitize_text(data, len, tmp, sizeof(tmp)) > 0u &&
                midi_has_printable_alnum(tmp)) {
                midi_extra_put(tags, "comment", tmp);
            }
        }
    } else if (meta_type == 0x04u) {
        char tmp[96];
        if (midi_sanitize_text(data, len, tmp, sizeof(tmp)) > 0u &&
            midi_has_printable_alnum(tmp)) {
            midi_extra_put(tags, "instrument", tmp);
        }
    }
}

/* ---------- Dynamic array helpers ---------- */

static b32 midi_push_tempo(MidiParseCtx *ctx, u64 tick, u32 usec_per_qnote) {
    if (usec_per_qnote == 0u || ctx->tempo_count >= MIDI_MAX_TEMPOS) {
        return 1;
    }
    if (ctx->tempo_count == ctx->tempo_cap) {
        u32 ncap = ctx->tempo_cap ? (ctx->tempo_cap * 2u) : 64u;
        if (ncap > MIDI_MAX_TEMPOS) {
            ncap = MIDI_MAX_TEMPOS;
        }
        MidiTempo *nbuf = (MidiTempo *)realloc(ctx->tempos, (usize)ncap * sizeof(MidiTempo));
        if (!nbuf) {
            return 0;
        }
        ctx->tempos = nbuf;
        ctx->tempo_cap = ncap;
    }
    MidiTempo *t = &ctx->tempos[ctx->tempo_count++];
    t->tick = tick;
    t->order = ctx->next_order++;
    t->usec_per_qnote = usec_per_qnote;
    return 1;
}

static b32 midi_push_event(MidiParseCtx *ctx, u64 tick, u8 status, u8 d1, u8 d2) {
    if (!ctx->want_events || ctx->ev_count >= MIDI_MAX_EVENTS) {
        return 1;
    }
    if (ctx->ev_count == ctx->ev_cap) {
        u32 ncap = ctx->ev_cap ? (ctx->ev_cap * 2u) : 1024u;
        if (ncap > MIDI_MAX_EVENTS) {
            ncap = MIDI_MAX_EVENTS;
        }
        MidiRawEvent *nbuf = (MidiRawEvent *)realloc(ctx->raw_events, (usize)ncap * sizeof(MidiRawEvent));
        if (!nbuf) {
            return 0;
        }
        ctx->raw_events = nbuf;
        ctx->ev_cap = ncap;
    }
    MidiRawEvent *ev = &ctx->raw_events[ctx->ev_count++];
    ev->tick = tick;
    ev->order = ctx->next_order++;
    ev->status = status;
    ev->d1 = d1;
    ev->d2 = d2;
    ev->pad = 0u;
    return 1;
}

/* ---------- Iterative heapsort (zero recursion) ---------- */

static b32 midi_tempo_less(const MidiTempo *a, const MidiTempo *b) {
    if (a->tick != b->tick) {
        return a->tick < b->tick;
    }
    return a->order < b->order;
}

static void midi_sort_tempos(MidiTempo *arr, u32 n) {
    if (n < 2u) {
        return;
    }
    /* Build max-heap */
    for (u32 start = n / 2u; start > 0u; ) {
        start--;
        u32 root = start;
        MidiTempo val = arr[root];
        for (;;) {
            u32 child = root * 2u + 1u;
            if (child >= n) {
                break;
            }
            if (child + 1u < n && midi_tempo_less(&arr[child], &arr[child + 1u])) {
                child++;
            }
            if (!midi_tempo_less(&val, &arr[child])) {
                break;
            }
            arr[root] = arr[child];
            root = child;
        }
        arr[root] = val;
    }
    /* Extract max */
    for (u32 end = n; end > 1u; ) {
        end--;
        MidiTempo val = arr[end];
        arr[end] = arr[0];
        u32 root = 0u;
        for (;;) {
            u32 child = root * 2u + 1u;
            if (child >= end) {
                break;
            }
            if (child + 1u < end && midi_tempo_less(&arr[child], &arr[child + 1u])) {
                child++;
            }
            if (!midi_tempo_less(&val, &arr[child])) {
                break;
            }
            arr[root] = arr[child];
            root = child;
        }
        arr[root] = val;
    }
}

static u8 midi_status_prio(u8 status) {
    u8 type = status & 0xF0u;
    switch (type) {
        case 0xC0u: return 0u; /* Program Change */
        case 0xB0u: return 1u; /* Control Change */
        case 0xE0u: return 2u; /* Pitch Bend */
        case 0x80u: return 3u; /* Note Off */
        case 0x90u: return 4u; /* Note On */
        default:    return 5u;
    }
}

static b32 midi_event_less(const MidiRawEvent *a, const MidiRawEvent *b) {
    if (a->tick != b->tick) {
        return a->tick < b->tick;
    }
    u8 pa = midi_status_prio(a->status);
    u8 pb = midi_status_prio(b->status);
    if (pa != pb) {
        return pa < pb;
    }
    return a->order < b->order;
}

static void midi_sort_events(MidiRawEvent *arr, u32 n) {
    if (n < 2u) {
        return;
    }
    for (u32 start = n / 2u; start > 0u; ) {
        start--;
        u32 root = start;
        MidiRawEvent val = arr[root];
        for (;;) {
            u32 child = root * 2u + 1u;
            if (child >= n) {
                break;
            }
            if (child + 1u < n && midi_event_less(&arr[child], &arr[child + 1u])) {
                child++;
            }
            if (!midi_event_less(&val, &arr[child])) {
                break;
            }
            arr[root] = arr[child];
            root = child;
        }
        arr[root] = val;
    }
    for (u32 end = n; end > 1u; ) {
        end--;
        MidiRawEvent val = arr[end];
        arr[end] = arr[0];
        u32 root = 0u;
        for (;;) {
            u32 child = root * 2u + 1u;
            if (child >= end) {
                break;
            }
            if (child + 1u < end && midi_event_less(&arr[child], &arr[child + 1u])) {
                child++;
            }
            if (!midi_event_less(&val, &arr[child])) {
                break;
            }
            arr[root] = arr[child];
            root = child;
        }
        arr[root] = val;
    }
}

/* ---------- SMF Parser ---------- */

static b32 midi_parse_smf(const u8 *data, usize size, MidiParseCtx *ctx) {
    if (!data || size < 14u || memcmp(data, "MThd", 4) != 0) {
        return 0;
    }
    u32 hdr_len = midi_read_be32(data + 4);
    if (hdr_len < 6u || (usize)hdr_len > size - 8u) {
        return 0;
    }
    u16 format = midi_read_be16(data + 8);
    u16 num_tracks = midi_read_be16(data + 10);
    u16 division = midi_read_be16(data + 12);

    if (format > 2u || num_tracks == 0u || num_tracks > MIDI_MAX_TRACKS) {
        return 0;
    }
    ctx->format = format;
    ctx->num_tracks = num_tracks;

    if ((division & 0x8000u) == 0u) {
        if (division == 0u) {
            return 0;
        }
        ctx->is_smpte = 0;
        ctx->ticks_per_qnote = division;
        ctx->smpte_sec_per_tick = 0.0;
    } else {
        i8 neg_fps = (i8)(division >> 8);
        u8 tpf = (u8)(division & 0xFFu);
        if (neg_fps >= 0 || tpf == 0u) {
            return 0;
        }
        f64 fps = (neg_fps == -29) ? 29.97 : (f64)(-(i32)neg_fps);
        ctx->is_smpte = 1;
        ctx->ticks_per_qnote = 0u;
        ctx->smpte_sec_per_tick = 1.0 / (fps * (f64)tpf);
    }

    usize offset = 8u + (usize)hdr_len;
    u16 tracks_parsed = 0u;
    u64 type2_base_tick = 0u;

    while (offset + 8u <= size && tracks_parsed < num_tracks) {
        const u8 *chunk_id = data + offset;
        u32 chunk_len = midi_read_be32(data + offset + 4);
        usize trk_start = offset + 8u;
        usize avail = size - trk_start;
        usize trk_len = (chunk_len <= avail) ? (usize)chunk_len : avail;
        usize trk_end = trk_start + trk_len;
        offset = trk_end;

        if (memcmp(chunk_id, "MTrk", 4) != 0) {
            continue;
        }
        tracks_parsed++;

        usize pos = trk_start;
        u64 tick = (format == 2u) ? type2_base_tick : 0u;
        u8 running_status = 0u;
        u32 ev_guard = 0u;

        while (pos < trk_end && ev_guard < MIDI_MAX_EVENTS) {
            ev_guard++;
            u32 delta = 0u;
            if (!midi_read_vlq(data, trk_end, &pos, &delta)) {
                break;
            }
            tick += (u64)delta;
            if (tick > ctx->last_any_tick) {
                ctx->last_any_tick = tick;
            }
            if (pos >= trk_end) {
                break;
            }

            u8 b = data[pos];
            u8 status = 0u;
            if ((b & 0x80u) != 0u) {
                pos++;
                status = b;
                if (b < 0xF0u) {
                    running_status = b;
                } else if (b < 0xF8u) {
                    running_status = 0u;
                }
            } else {
                if (running_status == 0u) {
                    break;
                }
                status = running_status;
            }

            if (status == 0xFFu) {
                if (pos >= trk_end) {
                    break;
                }
                u8 meta_type = data[pos++];
                u32 meta_len = 0u;
                if (!midi_read_vlq(data, trk_end, &pos, &meta_len)) {
                    break;
                }
                usize mavail = trk_end - pos;
                usize mlen = (meta_len <= mavail) ? (usize)meta_len : mavail;
                const u8 *mdata = data + pos;
                pos += mlen;

                if (meta_type == 0x2Fu) {
                    break;
                } else if (meta_type == 0x51u && mlen == 3u && !ctx->is_smpte) {
                    u32 usec = ((u32)mdata[0] << 16) | ((u32)mdata[1] << 8) | (u32)mdata[2];
                    if (usec > 0u) {
                        if (!midi_push_tempo(ctx, tick, usec)) {
                            return 0;
                        }
                    }
                } else if (ctx->tags &&
                           (meta_type == 0x01u || meta_type == 0x02u ||
                            meta_type == 0x03u || meta_type == 0x04u)) {
                    midi_apply_meta_tag(ctx->tags, meta_type, mdata, mlen);
                }
            } else if (status == 0xF0u || status == 0xF7u) {
                u32 sysex_len = 0u;
                if (!midi_read_vlq(data, trk_end, &pos, &sysex_len)) {
                    break;
                }
                usize savail = trk_end - pos;
                pos += (sysex_len <= savail) ? (usize)sysex_len : savail;
            } else if (status >= 0xF0u) {
                usize skip = 0u;
                if (status == 0xF2u) {
                    skip = 2u;
                } else if (status == 0xF1u || status == 0xF3u) {
                    skip = 1u;
                }
                if (pos + skip > trk_end) {
                    break;
                }
                pos += skip;
            } else {
                u8 type = status & 0xF0u;
                u8 d1 = 0u;
                u8 d2 = 0u;
                if (type == 0xC0u || type == 0xD0u) {
                    if (pos >= trk_end) {
                        break;
                    }
                    d1 = data[pos++] & 0x7Fu;
                } else {
                    if (pos + 2u > trk_end) {
                        break;
                    }
                    d1 = data[pos++] & 0x7Fu;
                    d2 = data[pos++] & 0x7Fu;
                }

                /* Note On with velocity 0 is semantically Note Off */
                if (type == 0x90u && d2 == 0u) {
                    status = (u8)(0x80u | (status & 0x0Fu));
                    type = 0x80u;
                }

                if (type == 0x80u || type == 0x90u || type == 0xB0u ||
                    type == 0xC0u || type == 0xE0u) {
                    ctx->has_voice_event = 1;
                    if (tick > ctx->last_voice_tick) {
                        ctx->last_voice_tick = tick;
                    }
                    if (!midi_push_event(ctx, tick, status, d1, d2)) {
                        return 0;
                    }
                }
            }
        }

        if (format == 2u) {
            type2_base_tick = ctx->last_any_tick;
        }
    }

    return (tracks_parsed > 0u) ? 1 : 0;
}

static f64 midi_tick_to_sec_at(const MidiParseCtx *ctx, u64 target_tick) {
    if (ctx->is_smpte) {
        return (f64)target_tick * ctx->smpte_sec_per_tick;
    }
    f64 sec_per_tick = (f64)MIDI_DEFAULT_USEC_QN / (1000000.0 * (f64)ctx->ticks_per_qnote);
    f64 cur_sec = 0.0;
    u64 cur_tick = 0u;
    for (u32 i = 0; i < ctx->tempo_count; ++i) {
        const MidiTempo *t = &ctx->tempos[i];
        if (t->tick >= target_tick) {
            break;
        }
        if (t->tick > cur_tick) {
            cur_sec += (f64)(t->tick - cur_tick) * sec_per_tick;
            cur_tick = t->tick;
        }
        sec_per_tick = (f64)t->usec_per_qnote / (1000000.0 * (f64)ctx->ticks_per_qnote);
    }
    if (target_tick > cur_tick) {
        cur_sec += (f64)(target_tick - cur_tick) * sec_per_tick;
    }
    return cur_sec;
}

static f32 midi_compute_duration(f64 last_event_sec, b32 has_voice) {
    if (!has_voice && last_event_sec <= 0.0) {
        return MIDI_MIN_DURATION_SEC;
    }
    if (last_event_sec > (f64)MIDI_MAX_DURATION_SEC) {
        return MIDI_MAX_DURATION_SEC;
    }
    f32 dur = (f32)last_event_sec + MIDI_RELEASE_TAIL_SEC;
    if (dur < MIDI_MIN_DURATION_SEC) {
        dur = MIDI_MIN_DURATION_SEC;
    } else if (dur > MIDI_MAX_DURATION_SEC) {
        dur = MIDI_MAX_DURATION_SEC;
    }
    return dur;
}

/* ---------- Public Probe API ---------- */

b32 midi_probe_fast(const u8 *buf, usize got, FILE *fp, u64 file_size,
                    f32 *out_duration_sec, u32 *out_sample_rate,
                    MediaCodecTags *out_tags) {
    if (out_duration_sec) {
        *out_duration_sec = 0.0f;
    }
    if (out_sample_rate) {
        *out_sample_rate = 0u;
    }
    if (!buf || got < 14u || memcmp(buf, "MThd", 4) != 0) {
        return 0;
    }
    if (out_tags) {
        memset(out_tags, 0, sizeof(*out_tags));
    }

    const u8 *data = buf;
    usize data_size = got;
    u8 *owned = NULL;

    /* If the caller's header buffer does not hold the full file, read the whole SMF. */
    if (fp && (file_size == 0u || file_size > (u64)got)) {
        i64 saved_pos = 0;
        b32 have_saved = midi_fp_tell(fp, &saved_pos);
        u64 total = file_size;
        if (total == 0u) {
            if (midi_fp_seek(fp, 0, SEEK_END)) {
                i64 end_pos = 0;
                if (midi_fp_tell(fp, &end_pos) && end_pos > 0) {
                    total = (u64)end_pos;
                }
            }
        }
        if (total > (u64)got && total <= (u64)MIDI_MAX_FILE_BYTES) {
            if (midi_fp_seek(fp, 0, SEEK_SET)) {
                owned = (u8 *)malloc((usize)total);
                if (owned) {
                    usize nread = fread(owned, 1, (usize)total, fp);
                    if (nread >= 14u && memcmp(owned, "MThd", 4) == 0) {
                        data = owned;
                        data_size = nread;
                    } else {
                        free(owned);
                        owned = NULL;
                    }
                }
            }
        }
        if (have_saved) {
            midi_fp_seek(fp, saved_pos, SEEK_SET);
        }
    }

    MidiParseCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.want_events = 0;
    ctx.tags = out_tags;

    b32 ok = midi_parse_smf(data, data_size, &ctx);
    if (ok) {
        if (ctx.tempo_count > 1u) {
            midi_sort_tempos(ctx.tempos, ctx.tempo_count);
        }
        u64 end_tick = ctx.has_voice_event ? ctx.last_voice_tick : ctx.last_any_tick;
        f64 end_sec = midi_tick_to_sec_at(&ctx, end_tick);
        if (out_duration_sec) {
            *out_duration_sec = midi_compute_duration(end_sec, ctx.has_voice_event);
        }
        if (out_sample_rate) {
            *out_sample_rate = MIDI_OPL_NATIVE_RATE;
        }
    }

    free(ctx.tempos);
    free(owned);
    return ok;
}

/* ---------- OPL3 Event Dispatch ---------- */

static void midi_apply_channel_vol(MidiDecoder *dec, i32 ch) {
    i32 combined = ((i32)dec->ch_cc7[ch] * (i32)dec->ch_cc11[ch]) / 127;
    if (combined < 0) {
        combined = 0;
    } else if (combined > 127) {
        combined = 127;
    }
    opl_midi_controller(dec->opl, ch, 11, combined);
}

static void midi_apply_event(MidiDecoder *dec, const MidiEvent *ev, b32 seek_replay) {
    u8 type = ev->status & 0xF0u;
    i32 ch = (i32)(ev->status & 0x0Fu);
    i32 d1 = (i32)(ev->d1 & 0x7Fu);
    i32 d2 = (i32)(ev->d2 & 0x7Fu);

    if (type == 0xC0u) {
        opl_midi_changeprog(dec->opl, ch, d1);
    } else if (type == 0xB0u) {
        if (d1 == 7) {
            dec->ch_cc7[ch] = (u8)d2;
            midi_apply_channel_vol(dec, ch);
        } else if (d1 == 11) {
            dec->ch_cc11[ch] = (u8)d2;
            midi_apply_channel_vol(dec, ch);
        } else if (d1 == 121) {
            dec->ch_cc11[ch] = 127u;
            dec->ch_pitch[ch] = 0;
            midi_apply_channel_vol(dec, ch);
            opl_midi_pitchwheel(dec->opl, ch, 0);
        } else if (!seek_replay && (d1 == 120 || d1 == 123)) {
            opl_midi_controller(dec->opl, ch, d1, d2);
        }
    } else if (type == 0xE0u) {
        i32 bend14 = ((d2 << 7) | d1) - 8192;
        i32 pitch = bend14 >> 6;
        if (pitch < -128) {
            pitch = -128;
        } else if (pitch > 127) {
            pitch = 127;
        }
        dec->ch_pitch[ch] = pitch;
        if (!seek_replay) {
            opl_midi_pitchwheel(dec->opl, ch, pitch);
        }
    } else if (!seek_replay && type == 0x80u) {
        i32 note = (ch == 9) ? d1 : (d1 >= 12 ? (d1 - 12) : d1);
        opl_midi_noteoff(dec->opl, ch, note);
    } else if (!seek_replay && type == 0x90u) {
        if (d2 == 0) {
            i32 note = (ch == 9) ? d1 : (d1 >= 12 ? (d1 - 12) : d1);
            opl_midi_noteoff(dec->opl, ch, note);
        } else {
            i32 note = (ch == 9) ? d1 : (d1 >= 12 ? (d1 - 12) : d1);
            opl_midi_noteon(dec->opl, ch, note, d2);
            if (dec->ch_pitch[ch] != 0) {
                opl_midi_pitchwheel(dec->opl, ch, dec->ch_pitch[ch]);
            }
        }
    }
}

static void midi_reset_channel_state(MidiDecoder *dec) {
    for (i32 ch = 0; ch < 16; ++ch) {
        dec->ch_cc7[ch] = 127u;
        dec->ch_cc11[ch] = 127u;
        dec->ch_pitch[ch] = 0;
    }
}

/* ---------- Public Streaming Decoder API ---------- */

MidiDecoder *midi_decoder_open(const char *path, f32 *out_duration_sec, u32 *out_sample_rate) {
    if (out_duration_sec) {
        *out_duration_sec = 0.0f;
    }
    if (out_sample_rate) {
        *out_sample_rate = 0u;
    }
    if (!path || !path[0]) {
        return NULL;
    }

    FILE *fp = midi_fopen_rb(path);
    if (!fp) {
        return NULL;
    }
    if (!midi_fp_seek(fp, 0, SEEK_END)) {
        fclose(fp);
        return NULL;
    }
    i64 fsize = 0;
    if (!midi_fp_tell(fp, &fsize) || fsize < 14 || fsize > (i64)MIDI_MAX_FILE_BYTES) {
        fclose(fp);
        return NULL;
    }
    if (!midi_fp_seek(fp, 0, SEEK_SET)) {
        fclose(fp);
        return NULL;
    }

    u8 *file_buf = (u8 *)malloc((usize)fsize);
    if (!file_buf) {
        fclose(fp);
        return NULL;
    }
    usize nread = fread(file_buf, 1, (usize)fsize, fp);
    fclose(fp);
    if (nread < 14u || memcmp(file_buf, "MThd", 4) != 0) {
        free(file_buf);
        return NULL;
    }

    MidiParseCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.want_events = 1;
    ctx.tags = NULL;

    b32 ok = midi_parse_smf(file_buf, nread, &ctx);
    free(file_buf);
    if (!ok) {
        free(ctx.tempos);
        free(ctx.raw_events);
        return NULL;
    }

    if (ctx.tempo_count > 1u) {
        midi_sort_tempos(ctx.tempos, ctx.tempo_count);
    }
    if (ctx.ev_count > 1u) {
        midi_sort_events(ctx.raw_events, ctx.ev_count);
    }

    MidiEvent *events = NULL;
    if (ctx.ev_count > 0u) {
        events = (MidiEvent *)malloc((usize)ctx.ev_count * sizeof(MidiEvent));
        if (!events) {
            free(ctx.tempos);
            free(ctx.raw_events);
            return NULL;
        }
    }

    /* Integrate exact event timestamps using the sorted tempo map. */
    f64 sec_per_tick = ctx.is_smpte
        ? ctx.smpte_sec_per_tick
        : ((f64)MIDI_DEFAULT_USEC_QN / (1000000.0 * (f64)ctx.ticks_per_qnote));
    f64 cur_sec = 0.0;
    u64 cur_tick = 0u;
    u32 ti = 0u;
    f64 last_ev_sec = 0.0;

    for (u32 i = 0; i < ctx.ev_count; ++i) {
        const MidiRawEvent *re = &ctx.raw_events[i];
        while (ti < ctx.tempo_count && ctx.tempos[ti].tick <= re->tick) {
            if (ctx.tempos[ti].tick > cur_tick) {
                cur_sec += (f64)(ctx.tempos[ti].tick - cur_tick) * sec_per_tick;
                cur_tick = ctx.tempos[ti].tick;
            }
            if (!ctx.is_smpte) {
                sec_per_tick = (f64)ctx.tempos[ti].usec_per_qnote /
                               (1000000.0 * (f64)ctx.ticks_per_qnote);
            }
            ti++;
        }
        if (re->tick > cur_tick) {
            cur_sec += (f64)(re->tick - cur_tick) * sec_per_tick;
            cur_tick = re->tick;
        }
        if (cur_sec > (f64)MIDI_MAX_DURATION_SEC) {
            cur_sec = (f64)MIDI_MAX_DURATION_SEC;
        }
        events[i].time_sec = (f32)cur_sec;
        events[i].status = re->status;
        events[i].d1 = re->d1;
        events[i].d2 = re->d2;
        events[i].pad = 0u;
        last_ev_sec = cur_sec;
    }

    if (!ctx.has_voice_event && ctx.last_any_tick > 0u) {
        last_ev_sec = midi_tick_to_sec_at(&ctx, ctx.last_any_tick);
    }

    free(ctx.tempos);
    free(ctx.raw_events);

    opl_t *opl = opl_create();
    if (!opl) {
        free(events);
        return NULL;
    }

    MidiDecoder *dec = (MidiDecoder *)calloc(1, sizeof(MidiDecoder));
    if (!dec) {
        opl_destroy(opl);
        free(events);
        return NULL;
    }

    dec->opl = opl;
    dec->events = events;
    dec->ev_count = ctx.ev_count;
    dec->ev_idx = 0u;
    dec->duration_sec = midi_compute_duration(last_ev_sec, ctx.has_voice_event);
    dec->total_out_frames = (u64)((f64)dec->duration_sec * (f64)MIDI_OUT_RATE + 0.5);
    dec->cur_out_frame = 0u;
    dec->opl_sec = 0.0;
    midi_reset_channel_state(dec);

    if (out_duration_sec) {
        *out_duration_sec = dec->duration_sec;
    }
    if (out_sample_rate) {
        *out_sample_rate = MIDI_OPL_NATIVE_RATE;
    }
    return dec;
}

b32 midi_decoder_seek_sec(MidiDecoder *dec, f32 pos_sec) {
    if (!dec || !dec->opl) {
        return 0;
    }
    if (pos_sec < 0.0f) {
        pos_sec = 0.0f;
    } else if (pos_sec > dec->duration_sec) {
        pos_sec = dec->duration_sec;
    }

    /* Recreate OPL3 for spotless envelope/LFO/feedback state on seek. */
    opl_t *fresh = opl_create();
    if (fresh) {
        opl_destroy(dec->opl);
        dec->opl = fresh;
    } else {
        opl_clear(dec->opl);
    }
    midi_reset_channel_state(dec);

    /* Replay PC/CC/Pitch Bend up to pos_sec without retriggering notes. */
    u32 idx = 0u;
    while (idx < dec->ev_count && dec->events[idx].time_sec <= pos_sec) {
        u8 type = dec->events[idx].status & 0xF0u;
        if (type == 0xC0u || type == 0xB0u || type == 0xE0u) {
            midi_apply_event(dec, &dec->events[idx], 1);
        }
        if (dec->events[idx].time_sec < pos_sec) {
            idx++;
        } else {
            break;
        }
    }

    dec->ev_idx = idx;
    dec->cur_out_frame = (u64)((f64)pos_sec * (f64)MIDI_OUT_RATE + 0.5);
    if (dec->cur_out_frame > dec->total_out_frames) {
        dec->cur_out_frame = dec->total_out_frames;
    }
    dec->opl_sec = (f64)dec->cur_out_frame / (f64)MIDI_OUT_RATE;
    dec->src_len = 0;
    dec->src_idx = 0;
    dec->src_frac = 0.0;
    dec->prev_l = 0.0f;
    dec->prev_r = 0.0f;
    dec->has_prev = 0;
    return 1;
}

static void midi_refill_src(MidiDecoder *dec) {
    short tmp[MIDI_SRC_BUF_FRAMES * 2];
    const f32 scale = 1.0f / 32768.0f;
    i32 filled = 0;

    while (filled < MIDI_SRC_BUF_FRAMES) {
        while (dec->ev_idx < dec->ev_count &&
               (f64)dec->events[dec->ev_idx].time_sec <= dec->opl_sec) {
            midi_apply_event(dec, &dec->events[dec->ev_idx], 0);
            dec->ev_idx++;
        }

        i32 chunk = MIDI_SRC_BUF_FRAMES - filled;
        if (dec->ev_idx < dec->ev_count) {
            f64 dt = (f64)dec->events[dec->ev_idx].time_sec - dec->opl_sec;
            if (dt > 0.0) {
                f64 f_until = dt * MIDI_NATIVE_RATE_F64 + 0.999999;
                if (f_until < (f64)chunk) {
                    i32 frames_until = (i32)f_until;
                    if (frames_until < 1) {
                        frames_until = 1;
                    }
                    chunk = frames_until;
                }
            } else {
                chunk = 1;
            }
        }

        opl_render(dec->opl, tmp, chunk, 1.0f);
        for (i32 i = 0; i < chunk; ++i) {
            f32 l = (f32)tmp[i * 2] * scale;
            f32 r = (f32)tmp[i * 2 + 1] * scale;
            if (l < -1.0f) {
                l = -1.0f;
            } else if (l > 1.0f) {
                l = 1.0f;
            }
            if (r < -1.0f) {
                r = -1.0f;
            } else if (r > 1.0f) {
                r = 1.0f;
            }
            dec->src_buf[(filled + i) * 2] = l;
            dec->src_buf[(filled + i) * 2 + 1] = r;
        }
        filled += chunk;
        dec->opl_sec += (f64)chunk / MIDI_NATIVE_RATE_F64;
    }

    dec->src_len = filled;
    dec->src_idx = 0;
}

i32 midi_decoder_read_48k_stereo(MidiDecoder *dec, f32 *out_stereo, i32 out_frames) {
    if (!dec || !dec->opl || !out_stereo || out_frames <= 0) {
        return 0;
    }
    if (dec->cur_out_frame >= dec->total_out_frames) {
        return 0;
    }

    u64 rem = dec->total_out_frames - dec->cur_out_frame;
    i32 to_read = (rem < (u64)out_frames) ? (i32)rem : out_frames;
    const f64 step = MIDI_NATIVE_RATE_F64 / (f64)MIDI_OUT_RATE;
    const u64 fade_frames = (u64)(MIDI_FADE_OUT_SEC * (f32)MIDI_OUT_RATE + 0.5f);
    i32 produced = 0;

    while (produced < to_read) {
        while (dec->src_idx >= dec->src_len) {
            if (dec->src_len > 0) {
                i32 overshoot = dec->src_idx - dec->src_len;
                dec->prev_l = dec->src_buf[(dec->src_len - 1) * 2];
                dec->prev_r = dec->src_buf[(dec->src_len - 1) * 2 + 1];
                dec->has_prev = 1;
                midi_refill_src(dec);
                dec->src_idx = overshoot;
            } else {
                midi_refill_src(dec);
                if (!dec->has_prev && dec->src_len > 0) {
                    dec->prev_l = dec->src_buf[0];
                    dec->prev_r = dec->src_buf[1];
                    dec->has_prev = 1;
                }
            }
        }

        f32 l0 = (dec->src_idx == 0) ? dec->prev_l : dec->src_buf[(dec->src_idx - 1) * 2];
        f32 r0 = (dec->src_idx == 0) ? dec->prev_r : dec->src_buf[(dec->src_idx - 1) * 2 + 1];
        f32 l1 = dec->src_buf[dec->src_idx * 2];
        f32 r1 = dec->src_buf[dec->src_idx * 2 + 1];
        f32 t = (f32)dec->src_frac;

        f32 l = l0 + (l1 - l0) * t;
        f32 r = r0 + (r1 - r0) * t;

        u64 frame_idx = dec->cur_out_frame + (u64)produced;
        if (fade_frames > 0u && dec->total_out_frames > fade_frames) {
            u64 fade_start = dec->total_out_frames - fade_frames;
            if (frame_idx >= fade_start) {
                f32 gain = (f32)(dec->total_out_frames - frame_idx) / (f32)fade_frames;
                l *= gain;
                r *= gain;
            }
        }

        out_stereo[produced * 2] = l;
        out_stereo[produced * 2 + 1] = r;
        produced++;

        dec->src_frac += step;
        while (dec->src_frac >= 1.0) {
            dec->src_frac -= 1.0;
            dec->src_idx++;
        }
    }

    dec->cur_out_frame += (u64)produced;
    return produced;
}

f32 midi_decoder_position_sec(const MidiDecoder *dec) {
    if (!dec) {
        return 0.0f;
    }
    return (f32)((f64)dec->cur_out_frame / (f64)MIDI_OUT_RATE);
}

void midi_decoder_close(MidiDecoder *dec) {
    if (!dec) {
        return;
    }
    if (dec->opl) {
        opl_destroy(dec->opl);
        dec->opl = NULL;
    }
    free(dec->events);
    dec->events = NULL;
    free(dec);
}
