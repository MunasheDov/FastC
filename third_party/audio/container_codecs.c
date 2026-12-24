/*
 * Cross-platform container demuxers, fast O(1)/bounded header+tag probes, and
 * streaming 48kHz stereo float32 decoders for:
 *   - Opus (.opus, Ogg Opus inside .ogg/.oga)
 *   - MP4 / M4A (.m4a, .mp4 audio track, ignoring video/subtitles)
 *   - WebM / Matroska (.webm, .weba, .mka audio track, ignoring video/subtitles)
 *
 * Design rules:
 *   - ZERO hard link dependencies on libopus, libfaad, MFPlat, MFReadWrite, or ole32.
 *   - Pure-C bounded iterative parsers (NO recursion anywhere!).
 *   - WebM/Matroska A_VORBIS uses the shared stb_vorbis pushdata API
 *     (single compilation unit lives in codecs_impl.c).
 *   - Opus uses runtime-loaded libopus (or MF on Windows / ffmpeg on POSIX fallback).
 *   - MP4/M4A uses Media Foundation on Windows (loaded dynamically via LoadLibraryW),
 *     libopus/libfaad on POSIX (loaded via dlopen), with safe fork/execvp ffmpeg fallback.
 */

#include "container_codecs.h"

#ifdef FASTC_HAS_BUILTIN_OPUS
#include "opus.h"
#include "opus_multistream.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef CINTERFACE
#define CINTERFACE
#endif
#include <windows.h>
#include <objbase.h>
#include <io.h>
#include <fcntl.h>
#ifdef EXTERN_GUID
#undef EXTERN_GUID
#endif
#define EXTERN_GUID(name, l, w1, w2, b1, b2, b3, b4, b5, b6, b7, b8) extern const GUID name
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#undef EXTERN_GUID
#else
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define CC_MAX_DURATION_SEC (86400.0 * 30.0)

static f64 cc_sanitize_duration(f64 d) {
    if (!isfinite(d) || d <= 0.0) return 0.0;
    if (d > CC_MAX_DURATION_SEC) return CC_MAX_DURATION_SEC;
    return d;
}

/* Expose stb_vorbis pushdata declarations (single implementation lives in codecs_impl.c). */
#define STB_VORBIS_HEADER_ONLY
#define STB_VORBIS_NO_PULLDATA_API
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_INTEGER_CONVERSION
#define STB_VORBIS_NO_COMMENTS
#define STB_VORBIS_MAX_CHANNELS 8
#include "stb_vorbis.c"

/* ============================================================================
 * Constants
 * ============================================================================ */

enum {
    CC_OUT_RATE          = 48000,
    CC_SRC_BUF_FRAMES    = 8192, /* large enough for 120ms Opus frame (5760) + Vorbis/AAC frames */
    CC_OPUS_MAX_SAMPLES  = 5760,
    CC_OGG_MAX_PAGE_SIZE = 65307,
    CC_OGG_MAX_PKT_SIZE  = 262144,
    CC_MP4_MAX_DEPTH     = 16,
    CC_MP4_MAX_BOXES     = 8192,
    CC_MKV_MAX_DEPTH     = 16,
    CC_MKV_MAX_ELEMS     = 16384,
    CC_MKV_MAX_CUES      = 4096,
    CC_MKV_MAX_LACE      = 256,
};

typedef enum {
    CC_DEC_NONE = 0,
    CC_DEC_OGG_OPUS,
    CC_DEC_MKV,
    CC_DEC_MP4_POSIX,
    CC_DEC_WIN_MF,
    CC_DEC_FFMPEG,
} CcDecKind;

typedef enum {
    CC_CODEC_UNKNOWN = 0,
    CC_CODEC_OPUS,
    CC_CODEC_VORBIS,
    CC_CODEC_AAC,
    CC_CODEC_FLAC,
    CC_CODEC_MP3,
    CC_CODEC_PCM_INT_LE,
    CC_CODEC_PCM_FLOAT_LE,
} CcCodecId;

/* ============================================================================
 * Low-level Endian & Safe File I/O Helpers
 * ============================================================================ */

static u16 cc_rd_u16_be(const u8 *p) {
    return (u16)(((u16)p[0] << 8) | (u16)p[1]);
}

static u32 cc_rd_u32_be(const u8 *p) {
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

static u64 cc_rd_u64_be(const u8 *p) {
    return ((u64)cc_rd_u32_be(p) << 32) | (u64)cc_rd_u32_be(p + 4);
}

static u16 cc_rd_u16_le(const u8 *p) {
    return (u16)((u16)p[0] | ((u16)p[1] << 8));
}

static i16 cc_rd_i16_le(const u8 *p) {
    return (i16)cc_rd_u16_le(p);
}

static u32 cc_rd_u32_le(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static u64 cc_rd_u64_le(const u8 *p) {
    return (u64)cc_rd_u32_le(p) | ((u64)cc_rd_u32_le(p + 4) << 32);
}

static i64 cc_rd_i64_le(const u8 *p) {
    return (i64)cc_rd_u64_le(p);
}

static f32 cc_rd_f32_le(const u8 *p) {
    u32 u = cc_rd_u32_le(p);
    f32 v = 0.0f;
    memcpy(&v, &u, sizeof(v));
    return v;
}

static f64 cc_rd_f64_le(const u8 *p) {
    u64 u = cc_rd_u64_le(p);
    f64 v = 0.0;
    memcpy(&v, &u, sizeof(v));
    return v;
}

static f32 cc_rd_f32_be(const u8 *p) {
    u32 u = cc_rd_u32_be(p);
    f32 v = 0.0f;
    memcpy(&v, &u, sizeof(v));
    return v;
}

static f64 cc_rd_f64_be(const u8 *p) {
    u64 u = cc_rd_u64_be(p);
    f64 v = 0.0;
    memcpy(&v, &u, sizeof(v));
    return v;
}

static u32 cc_fourcc(char a, char b, char c, char d) {
    return ((u32)(u8)a << 24) | ((u32)(u8)b << 16) | ((u32)(u8)c << 8) | (u32)(u8)d;
}

#ifdef _WIN32
static int cc_utf8_to_wide_long(const char *utf8, wchar_t *out, int cap) {
    if (!utf8 || !out || cap <= 0) return 0;
    wchar_t tmp[4096];
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, tmp, 4096);
    if (n <= 0) {
        out[0] = L'\0';
        return 0;
    }
    usize len = (usize)(n - 1);
    int already_ext = (len >= 4u && tmp[0] == L'\\' && tmp[1] == L'\\' &&
                       (tmp[2] == L'?' || tmp[2] == L'.') && tmp[3] == L'\\');
    if (len >= 248u && !already_ext) {
        for (usize i = 0u; i < len; ++i) {
            if (tmp[i] == L'/') tmp[i] = L'\\';
        }
        int is_unc = (len >= 2u && tmp[0] == L'\\' && tmp[1] == L'\\');
        const wchar_t *prefix = is_unc ? L"\\\\?\\UNC\\" : L"\\\\?\\";
        usize plen = is_unc ? 8u : 4u;
        const wchar_t *src = is_unc ? (tmp + 2) : tmp;
        usize slen = is_unc ? (len - 2u) : len;
        if (plen + slen + 1u > (usize)cap) {
            out[0] = L'\0';
            return 0;
        }
        memcpy(out, prefix, plen * sizeof(wchar_t));
        memcpy(out + plen, src, (slen + 1u) * sizeof(wchar_t));
        return 1;
    }
    if (len + 1u > (usize)cap) {
        out[0] = L'\0';
        return 0;
    }
    memcpy(out, tmp, (len + 1u) * sizeof(wchar_t));
    return 1;
}
#endif

static FILE *cc_fopen_rb(const char *path) {
    if (!path || !path[0]) return NULL;
#ifdef _WIN32
    wchar_t wpath[4096];
    if (!cc_utf8_to_wide_long(path, wpath, 4096)) return NULL;
    HANDLE h = CreateFileW(wpath, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    int fd = _open_osfhandle((intptr_t)h, _O_RDONLY | _O_BINARY);
    if (fd < 0) {
        CloseHandle(h);
        return NULL;
    }
    FILE *fp = _fdopen(fd, "rb");
    if (!fp) {
        _close(fd);
        return NULL;
    }
    return fp;
#else
    return fopen(path, "rb");
#endif
}

static b32 cc_fp_seek(FILE *fp, i64 offset, int whence) {
    if (!fp) return 0;
#ifdef _WIN32
    return _fseeki64(fp, (__int64)offset, whence) == 0 ? 1 : 0;
#else
    return fseeko(fp, (off_t)offset, whence) == 0 ? 1 : 0;
#endif
}

static b32 cc_fp_tell(FILE *fp, i64 *out_pos) {
    if (!fp || !out_pos) return 0;
#ifdef _WIN32
    __int64 pos = _ftelli64(fp);
#else
    off_t pos = ftello(fp);
#endif
    if (pos < 0) return 0;
    *out_pos = (i64)pos;
    return 1;
}

static b32 cc_fp_file_size(FILE *fp, u64 *out_size) {
    i64 cur = 0;
    if (!cc_fp_tell(fp, &cur)) return 0;
    if (!cc_fp_seek(fp, 0, SEEK_END)) return 0;
    i64 end = 0;
    b32 ok = cc_fp_tell(fp, &end);
    (void)cc_fp_seek(fp, cur, SEEK_SET);
    if (!ok || end < 0) return 0;
    *out_size = (u64)end;
    return 1;
}

static b32 cc_span_read(FILE *fp, const u8 *buf, usize got, u64 off, u8 *dst, usize n) {
    if (n == 0u) return 1;
    if (buf && off <= (u64)got && (u64)n <= (u64)got - off) {
        memcpy(dst, buf + (usize)off, n);
        return 1;
    }
    if (!fp) return 0;
    if (!cc_fp_seek(fp, (i64)off, SEEK_SET)) return 0;
    return fread(dst, 1, n, fp) == n ? 1 : 0;
}

static b32 cc_fp_read_at(FILE *fp, u64 off, u8 *dst, usize n) {
    if (n == 0u) return 1;
    if (!fp) return 0;
    if (!cc_fp_seek(fp, (i64)off, SEEK_SET)) return 0;
    return fread(dst, 1, n, fp) == n ? 1 : 0;
}

/* ============================================================================
 * Tag Helpers (matches codecs_impl.c conventions verbatim)
 * ============================================================================ */

static const char *const CC_ID3V1_GENRES[148] = {
    "Blues", "Classic Rock", "Country", "Dance", "Disco", "Funk", "Grunge", "Hip-Hop",
    "Jazz", "Metal", "New Age", "Oldies", "Other", "Pop", "R&B", "Rap",
    "Reggae", "Rock", "Techno", "Industrial", "Alternative", "Ska", "Death Metal", "Pranks",
    "Soundtrack", "Euro-Techno", "Ambient", "Trip-Hop", "Vocal", "Jazz+Funk", "Fusion", "Trance",
    "Classical", "Instrumental", "Acid", "House", "Game", "Sound Clip", "Gospel", "Noise",
    "Alt. Rock", "Bass", "Soul", "Punk", "Space", "Meditative", "Instrumental Pop", "Instrumental Rock",
    "Ethnic", "Gothic", "Darkwave", "Techno-Industrial", "Electronic", "Pop-Folk", "Eurodance", "Dream",
    "Southern Rock", "Comedy", "Cult", "Gangsta", "Top 40", "Christian Rap", "Pop/Funk", "Jungle",
    "Native American", "Cabaret", "New Wave", "Psychedelic", "Rave", "Showtunes", "Trailer", "Lo-Fi",
    "Tribal", "Acid Punk", "Acid Jazz", "Polka", "Retro", "Musical", "Rock & Roll", "Hard Rock",
    "Folk", "Folk-Rock", "National Folk", "Swing", "Fast Fusion", "Bebop", "Latin", "Revival",
    "Celtic", "Bluegrass", "Avantgarde", "Gothic Rock", "Progressive Rock", "Psychedelic Rock", "Symphonic Rock", "Slow Rock",
    "Big Band", "Chorus", "Easy Listening", "Acoustic", "Humour", "Speech", "Chanson", "Opera",
    "Chamber Music", "Sonata", "Symphony", "Booty Bass", "Primus", "Porn Groove", "Satire", "Slow Jam",
    "Club", "Tango", "Samba", "Folklore", "Ballad", "Power Ballad", "Rhythmic Soul", "Freestyle",
    "Duet", "Punk Rock", "Drum Solo", "A Cappella", "Euro-House", "Dance Hall", "Goa", "Drum & Bass",
    "Club-House", "Hardcore", "Terror", "Indie", "BritPop", "Negerpunk", "Polsk Punk", "Beat",
    "Christian Gangsta Rap", "Heavy Metal", "Black Metal", "Crossover", "Contemporary Christian", "Christian Rock",
    "Merengue", "Salsa", "Thrash Metal", "Anime", "JPop", "Synthpop"
};

static u8 ctag_lower(u8 c) {
    return (c >= 'A' && c <= 'Z') ? (u8)(c + 32u) : c;
}

static int ctag_eq_ci(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (ctag_lower((u8)*a) != ctag_lower((u8)*b)) return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static int ctag_starts_with_ci(const char *s, const char *prefix) {
    if (!s || !prefix) return 0;
    while (*prefix) {
        if (ctag_lower((u8)*s) != ctag_lower((u8)*prefix)) return 0;
        s++;
        prefix++;
    }
    return 1;
}

static usize ctag_utf8_encode(u32 cp, char *out, usize cap) {
    if (cp == 0u || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) cp = 0xFFFDu;
    if (cp < 0x80u) {
        if (cap < 1u) return 0u;
        out[0] = (char)cp;
        return 1u;
    } else if (cp < 0x800u) {
        if (cap < 2u) return 0u;
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2u;
    } else if (cp < 0x10000u) {
        if (cap < 3u) return 0u;
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3u;
    }
    if (cap < 4u) return 0u;
    out[0] = (char)(0xF0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4u;
}

static void ctag_sanitize_utf8(const u8 *src, usize len, char *out, usize cap) {
    if (!out || cap == 0u) return;
    out[0] = '\0';
    if (!src || len == 0u) return;
    usize n = 0u;
    while (n < len && src[n] != 0u) n++;
    usize s = 0u;
    while (s < n && src[s] <= 0x20u) s++;
    while (n > s && src[n - 1u] <= 0x20u) n--;
    usize w = 0u;
    int prev_space = 0;
    for (usize i = s; i < n && w + 1u < cap; ++i) {
        u8 c = src[i];
        if (c < 0x20u || c == 0x7Fu) {
            if (!prev_space && w > 0u) {
                out[w++] = ' ';
                prev_space = 1;
            }
        } else {
            out[w++] = (char)c;
            prev_space = (c == ' ') ? 1 : 0;
        }
    }
    while (w > 0u && out[w - 1u] == ' ') w--;
    while (w > 0u && (((u8)out[w - 1u] & 0xC0u) == 0x80u)) {
        usize start = w - 1u;
        while (start > 0u && (((u8)out[start] & 0xC0u) == 0x80u)) start--;
        u8 lead = (u8)out[start];
        usize expected = (lead >= 0xF0u) ? 4u : (lead >= 0xE0u) ? 3u : (lead >= 0xC0u) ? 2u : 1u;
        if (w - start < expected) {
            w = start;
            break;
        }
        break;
    }
    if (w > 0u && ((u8)out[w - 1u] >= 0xC0u)) w--;
    out[w] = '\0';
}

static void ctag_decode_utf16(const u8 *src, usize len, int big_endian, char *out, usize cap) {
    if (!out || cap == 0u) return;
    out[0] = '\0';
    if (!src || len < 2u) return;
    usize pos = 0u;
    if (src[0] == 0xFFu && src[1] == 0xFEu) {
        big_endian = 0;
        pos = 2u;
    } else if (src[0] == 0xFEu && src[1] == 0xFFu) {
        big_endian = 1;
        pos = 2u;
    }
    char tmp[384];
    usize w = 0u;
    while (pos + 2u <= len && w + 5u < sizeof(tmp)) {
        u16 cu = big_endian
            ? (u16)(((u16)src[pos] << 8) | (u16)src[pos + 1u])
            : (u16)(((u16)src[pos + 1u] << 8) | (u16)src[pos]);
        pos += 2u;
        if (cu == 0u) break;
        u32 cp = (u32)cu;
        if (cu >= 0xD800u && cu <= 0xDBFFu && pos + 2u <= len) {
            u16 lo = big_endian
                ? (u16)(((u16)src[pos] << 8) | (u16)src[pos + 1u])
                : (u16)(((u16)src[pos + 1u] << 8) | (u16)src[pos]);
            if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                cp = 0x10000u + (((u32)(cu - 0xD800u) << 10) | (u32)(lo - 0xDC00u));
                pos += 2u;
            }
        }
        w += ctag_utf8_encode(cp, tmp + w, sizeof(tmp) - 1u - w);
    }
    ctag_sanitize_utf8((const u8 *)tmp, w, out, cap);
}

static u16 ctag_parse_year(const char *s) {
    if (!s) return 0u;
    for (usize i = 0u; s[i] && s[i + 1] && s[i + 2] && s[i + 3]; ++i) {
        if (s[i] >= '0' && s[i] <= '9' &&
            s[i + 1] >= '0' && s[i + 1] <= '9' &&
            s[i + 2] >= '0' && s[i + 2] <= '9' &&
            s[i + 3] >= '0' && s[i + 3] <= '9') {
            u32 y = (u32)(s[i] - '0') * 1000u + (u32)(s[i + 1] - '0') * 100u +
                    (u32)(s[i + 2] - '0') * 10u + (u32)(s[i + 3] - '0');
            if (y >= 1000u && y <= 2999u) return (u16)y;
        }
    }
    return 0u;
}

static void ctag_set_or_join(char *dst, usize cap, const char *val) {
    if (!dst || cap == 0u || !val || !val[0]) return;
    if (!dst[0]) {
        usize n = strlen(val);
        if (n >= cap) n = cap - 1u;
        memcpy(dst, val, n);
        dst[n] = '\0';
        return;
    }
    if (strstr(dst, val) != NULL) return;
    usize cur = strlen(dst);
    usize add = strlen(val);
    if (cur + 2u + add < cap) {
        dst[cur] = ',';
        dst[cur + 1u] = ' ';
        memcpy(dst + cur + 2u, val, add + 1u);
    }
}

static void ctag_extra_append(MediaCodecTags *t, const char *raw_key, const char *val) {
    if (!t || !raw_key || !raw_key[0] || !val || !val[0]) return;
    char key[32];
    usize kw = 0u;
    for (usize i = 0u; raw_key[i] && kw + 1u < sizeof(key); ++i) {
        u8 c = (u8)raw_key[i];
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
            key[kw++] = (char)c;
        } else if (c >= 'A' && c <= 'Z') {
            key[kw++] = (char)(c + 32u);
        } else if (c == ' ' || c == '.' || c == '/') {
            if (kw > 0u && key[kw - 1u] != '_') key[kw++] = '_';
        }
    }
    while (kw > 0u && key[kw - 1u] == '_') kw--;
    key[kw] = '\0';
    if (kw == 0u) return;

    if (ctag_starts_with_ci(key, "replaygain") ||
        ctag_starts_with_ci(key, "itun") ||
        ctag_starts_with_ci(key, "accuraterip") ||
        ctag_starts_with_ci(key, "ctdb") ||
        ctag_eq_ci(key, "encoder") ||
        ctag_eq_ci(key, "encoded_by") ||
        ctag_eq_ci(key, "encoding_settings") ||
        ctag_eq_ci(key, "tool") ||
        ctag_eq_ci(key, "vendor") ||
        ctag_eq_ci(key, "major_brand") ||
        ctag_eq_ci(key, "minor_version") ||
        ctag_eq_ci(key, "compatible_brands") ||
        ctag_eq_ci(key, "tsse") ||
        ctag_eq_ci(key, "tenc") ||
        ctag_eq_ci(key, "metadata_block_picture") ||
        ctag_eq_ci(key, "coverart") ||
        ctag_eq_ci(key, "coverartmime")) {
        return;
    }

    const char *p = t->extra_tags;
    while (*p) {
        const char *sep = strchr(p, '\x1f');
        const char *eq = strchr(p, '=');
        if (eq && (!sep || eq < sep)) {
            usize elen = (usize)(eq - p);
            if (elen == kw && memcmp(p, key, kw) == 0) return;
        }
        if (!sep) break;
        p = sep + 1;
    }

    usize cur = strlen(t->extra_tags);
    usize vlen = strlen(val);
    usize need = (cur > 0u ? 1u : 0u) + kw + 1u + vlen;
    if (cur + need >= sizeof(t->extra_tags)) {
        usize avail = (cur + (cur > 0u ? 1u : 0u) + kw + 1u < sizeof(t->extra_tags))
            ? (sizeof(t->extra_tags) - 1u - cur - (cur > 0u ? 1u : 0u) - kw - 1u) : 0u;
        if (avail < 8u) return;
        vlen = avail;
        while (vlen > 0u && (((u8)val[vlen - 1u] & 0xC0u) == 0x80u)) vlen--;
        if (vlen > 0u && ((u8)val[vlen - 1u] >= 0xC0u)) vlen--;
        if (vlen == 0u) return;
    }
    if (cur > 0u) t->extra_tags[cur++] = '\x1f';
    memcpy(t->extra_tags + cur, key, kw);
    cur += kw;
    t->extra_tags[cur++] = '=';
    memcpy(t->extra_tags + cur, val, vlen);
    cur += vlen;
    t->extra_tags[cur] = '\0';
}

static void ctag_apply_kv(MediaCodecTags *t, const char *key, const char *val,
                          char *album_artist_out, usize aa_cap) {
    if (!t || !key || !key[0] || !val || !val[0]) return;
    if (ctag_eq_ci(key, "artist") || ctag_eq_ci(key, "author") || ctag_eq_ci(key, "performer")) {
        ctag_set_or_join(t->artist, sizeof(t->artist), val);
    } else if (ctag_eq_ci(key, "albumartist") || ctag_eq_ci(key, "album_artist") ||
               ctag_eq_ci(key, "album artist")) {
        if (album_artist_out && aa_cap > 0u && !album_artist_out[0]) {
            ctag_set_or_join(album_artist_out, aa_cap, val);
        }
    } else if (ctag_eq_ci(key, "album")) {
        if (!t->album[0]) ctag_set_or_join(t->album, sizeof(t->album), val);
    } else if (ctag_eq_ci(key, "title")) {
        if (!t->title[0]) ctag_set_or_join(t->title, sizeof(t->title), val);
    } else if (ctag_eq_ci(key, "genre")) {
        if (!t->genre[0]) ctag_set_or_join(t->genre, sizeof(t->genre), val);
    } else if (ctag_eq_ci(key, "date") || ctag_eq_ci(key, "year") ||
               ctag_eq_ci(key, "originaldate") || ctag_eq_ci(key, "date_released") ||
               ctag_eq_ci(key, "date_recorded")) {
        if (t->year == 0u) t->year = ctag_parse_year(val);
    } else {
        ctag_extra_append(t, key, val);
    }
}

static void ctag_finalize_album_artist(MediaCodecTags *t, const char *album_artist) {
    if (!t || !album_artist || !album_artist[0]) return;
    if (!t->artist[0]) {
        ctag_set_or_join(t->artist, sizeof(t->artist), album_artist);
    } else if (!ctag_eq_ci(t->artist, album_artist)) {
        ctag_extra_append(t, "album_artist", album_artist);
    }
}

static void cc_parse_vorbis_comments(const u8 *data, usize len, MediaCodecTags *out) {
    if (!data || len < 8u || !out) return;
    u32 vendor_len = cc_rd_u32_le(data);
    usize off = 4u;
    if ((u64)vendor_len > (u64)(len - off)) return;
    off += (usize)vendor_len;
    if (off + 4u > len) return;
    u32 count = cc_rd_u32_le(data + off);
    off += 4u;
    if (count > 256u) count = 256u;

    char album_artist[MEDIA_CODEC_TAG_STR_MAX] = "";
    for (u32 i = 0u; i < count && off + 4u <= len; ++i) {
        u32 clen = cc_rd_u32_le(data + off);
        off += 4u;
        if ((u64)clen > (u64)(len - off)) break;
        const u8 *entry = data + off;
        off += (usize)clen;
        const u8 *eq = (const u8 *)memchr(entry, '=', (usize)clen);
        if (!eq || eq == entry) continue;
        usize klen = (usize)(eq - entry);
        usize vlen = (usize)clen - klen - 1u;
        if (klen >= 64u || vlen == 0u) continue;
        char kbuf[64];
        memcpy(kbuf, entry, klen);
        kbuf[klen] = '\0';
        char vbuf[MEDIA_CODEC_TAG_STR_MAX];
        ctag_sanitize_utf8(eq + 1, vlen, vbuf, sizeof(vbuf));
        if (vbuf[0]) ctag_apply_kv(out, kbuf, vbuf, album_artist, sizeof(album_artist));
    }
    ctag_finalize_album_artist(out, album_artist);
}

/* ============================================================================
 * Ogg CRC-32 & Synthetic Ogg Page Wrapper (for stb_vorbis pushdata)
 * ============================================================================ */

static u32 cc_ogg_crc32_table[256];

static void cc_ogg_crc32_fill(void) {
    for (u32 i = 0u; i < 256u; ++i) {
        u32 r = i << 24;
        for (int b = 0; b < 8; ++b) {
            r = (r & 0x80000000u) ? ((r << 1) ^ 0x04C11DB7u) : (r << 1);
        }
        cc_ogg_crc32_table[i] = r;
    }
}

#ifdef _WIN32
static INIT_ONCE g_cc_ogg_crc_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK cc_ogg_crc32_once_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once;
    (void)param;
    (void)ctx;
    cc_ogg_crc32_fill();
    return TRUE;
}
static void cc_ogg_crc32_init(void) {
    InitOnceExecuteOnce(&g_cc_ogg_crc_once, cc_ogg_crc32_once_cb, NULL, NULL);
}
#else
static pthread_once_t g_cc_ogg_crc_once = PTHREAD_ONCE_INIT;
static void cc_ogg_crc32_init(void) {
    pthread_once(&g_cc_ogg_crc_once, cc_ogg_crc32_fill);
}
#endif

static u32 cc_ogg_crc32(const u8 *data, usize len) {
    cc_ogg_crc32_init();
    u32 crc = 0u;
    for (usize i = 0u; i < len; ++i) {
        crc = (crc << 8) ^ cc_ogg_crc32_table[((crc >> 24) ^ data[i]) & 0xFFu];
    }
    return crc;
}

/* Wraps one Vorbis packet into one or more OggS pages with valid CRC-32.
 * Returns total bytes written to out, or 0 on overflow. */
static usize cc_ogg_wrap_packet(u32 serial, u32 *io_pageno, i64 granule,
                                u8 bos, u8 eos,
                                const u8 *pkt, usize pkt_len,
                                u8 *out, usize out_cap) {
    usize written = 0u;
    usize off = 0u;
    int continued = 0;
    u32 page_guard = 0u;
    while (page_guard < 4096u) {
        page_guard++;
        usize rem = pkt_len - off;
        /* Max payload per Ogg page is 255 * 255 = 65025 bytes.
         * Use 255 segments only when continuing; otherwise end packet on last segment < 255. */
        usize nseg = 0u;
        usize chunk = 0u;
        u8 lace[255];
        if (rem >= 255u * 255u) {
            nseg = 255u;
            chunk = 255u * 255u;
            memset(lace, 255, 255u);
        } else {
            nseg = rem / 255u + 1u;
            for (usize i = 0u; i + 1u < nseg; ++i) lace[i] = 255u;
            lace[nseg - 1u] = (u8)(rem % 255u);
            chunk = rem;
        }
        b32 is_last = (off + chunk == pkt_len && (rem < 255u * 255u));
        usize page_sz = 27u + nseg + chunk;
        if (written + page_sz > out_cap) return 0u;
        u8 *p = out + written;
        memcpy(p, "OggS", 4u);
        p[4] = 0u;
        u8 htype = 0u;
        if (continued) htype |= 0x01u;
        if (bos && !continued) htype |= 0x02u;
        if (eos && is_last) htype |= 0x04u;
        p[5] = htype;
        i64 g = is_last ? granule : (i64)-1;
        for (int i = 0; i < 8; ++i) p[6 + i] = (u8)(((u64)g >> (i * 8)) & 0xFFu);
        p[14] = (u8)(serial & 0xFFu);
        p[15] = (u8)((serial >> 8) & 0xFFu);
        p[16] = (u8)((serial >> 16) & 0xFFu);
        p[17] = (u8)((serial >> 24) & 0xFFu);
        u32 pno = (*io_pageno)++;
        p[18] = (u8)(pno & 0xFFu);
        p[19] = (u8)((pno >> 8) & 0xFFu);
        p[20] = (u8)((pno >> 16) & 0xFFu);
        p[21] = (u8)((pno >> 24) & 0xFFu);
        p[22] = p[23] = p[24] = p[25] = 0u;
        p[26] = (u8)nseg;
        memcpy(p + 27u, lace, nseg);
        if (chunk > 0u) memcpy(p + 27u + nseg, pkt + off, chunk);
        u32 crc = cc_ogg_crc32(p, page_sz);
        p[22] = (u8)(crc & 0xFFu);
        p[23] = (u8)((crc >> 8) & 0xFFu);
        p[24] = (u8)((crc >> 16) & 0xFFu);
        p[25] = (u8)((crc >> 24) & 0xFFu);
        written += page_sz;
        off += chunk;
        continued = 1;
        if (is_last) return written;
    }
    return 0u;
}

/* ============================================================================
 * Dynamic Loaders (libopus, libfaad, Media Foundation) — ZERO hard link deps
 * ============================================================================ */

typedef struct OpusDecoderHandle OpusDecoderHandle;
typedef OpusDecoderHandle *(*cc_opus_create_fn)(i32 fs, i32 channels, i32 *error);
typedef i32 (*cc_opus_decode_float_fn)(OpusDecoderHandle *st, const u8 *data, i32 len,
                                       f32 *pcm, i32 frame_size, i32 decode_fec);
typedef i32 (*cc_opus_ctl_fn)(OpusDecoderHandle *st, i32 request, ...);
typedef void (*cc_opus_destroy_fn)(OpusDecoderHandle *st);

enum {
    CC_OPUS_RESET_STATE = 4028,
};

typedef struct {
    b32                     attempted;
    b32                     ok;
    cc_opus_create_fn       create;
    cc_opus_decode_float_fn decode_float;
    cc_opus_ctl_fn          ctl;
    cc_opus_destroy_fn      destroy;
} CcOpusLib;

static CcOpusLib g_cc_opus;

#ifdef FASTC_HAS_BUILTIN_OPUS
static OpusDecoderHandle *cc_builtin_opus_create(i32 fs, i32 channels, i32 *error) {
    int err = 0;
    OpusDecoder *dec = opus_decoder_create((opus_int32)fs, (int)channels, &err);
    if (error) *error = (i32)err;
    return (OpusDecoderHandle *)dec;
}

static i32 cc_builtin_opus_decode_float(OpusDecoderHandle *st, const u8 *data, i32 len,
                                        f32 *pcm, i32 frame_size, i32 decode_fec) {
    return (i32)opus_decode_float((OpusDecoder *)st, data, (opus_int32)len,
                                  pcm, (int)frame_size, (int)decode_fec);
}

static i32 cc_builtin_opus_ctl(OpusDecoderHandle *st, i32 request, ...) {
    if (request == CC_OPUS_RESET_STATE) {
        return (i32)opus_decoder_ctl((OpusDecoder *)st, OPUS_RESET_STATE);
    }
    return -1;
}

static void cc_builtin_opus_destroy(OpusDecoderHandle *st) {
    opus_decoder_destroy((OpusDecoder *)st);
}

static void cc_builtin_opus_init_fill(void) {
    g_cc_opus.attempted    = 1;
    g_cc_opus.create       = cc_builtin_opus_create;
    g_cc_opus.decode_float = cc_builtin_opus_decode_float;
    g_cc_opus.ctl          = cc_builtin_opus_ctl;
    g_cc_opus.destroy      = cc_builtin_opus_destroy;
    g_cc_opus.ok           = 1;
}

#ifdef _WIN32
static INIT_ONCE g_cc_builtin_opus_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK cc_builtin_opus_once_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once;
    (void)param;
    (void)ctx;
    cc_builtin_opus_init_fill();
    return TRUE;
}
static b32 cc_load_opus(void) {
    InitOnceExecuteOnce(&g_cc_builtin_opus_once, cc_builtin_opus_once_cb, NULL, NULL);
    return g_cc_opus.ok;
}
#else
static pthread_once_t g_cc_builtin_opus_once = PTHREAD_ONCE_INIT;
static b32 cc_load_opus(void) {
    pthread_once(&g_cc_builtin_opus_once, cc_builtin_opus_init_fill);
    return g_cc_opus.ok;
}
#endif
#elif defined(_WIN32)
static INIT_ONCE g_cc_opus_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK cc_opus_init_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    g_cc_opus.attempted = 1;
    HMODULE mod = LoadLibraryW(L"opus.dll");
    if (!mod) mod = LoadLibraryW(L"libopus-0.dll");
    if (!mod) return TRUE;
    g_cc_opus.create       = (cc_opus_create_fn)(void *)GetProcAddress(mod, "opus_decoder_create");
    g_cc_opus.decode_float = (cc_opus_decode_float_fn)(void *)GetProcAddress(mod, "opus_decode_float");
    g_cc_opus.ctl          = (cc_opus_ctl_fn)(void *)GetProcAddress(mod, "opus_decoder_ctl");
    g_cc_opus.destroy      = (cc_opus_destroy_fn)(void *)GetProcAddress(mod, "opus_decoder_destroy");
    if (g_cc_opus.create && g_cc_opus.decode_float && g_cc_opus.ctl && g_cc_opus.destroy) {
        g_cc_opus.ok = 1;
    }
    return TRUE;
}
static b32 cc_load_opus(void) {
    InitOnceExecuteOnce(&g_cc_opus_once, cc_opus_init_cb, NULL, NULL);
    return g_cc_opus.ok;
}
#else
static pthread_once_t g_cc_opus_once = PTHREAD_ONCE_INIT;
static void cc_opus_init_cb(void) {
    g_cc_opus.attempted = 1;
    void *mod = dlopen("libopus.so.0", RTLD_LAZY);
    if (!mod) mod = dlopen("libopus.so", RTLD_LAZY);
    if (!mod) mod = dlopen("libopus.0.dylib", RTLD_LAZY);
    if (!mod) return;
    g_cc_opus.create       = (cc_opus_create_fn)dlsym(mod, "opus_decoder_create");
    g_cc_opus.decode_float = (cc_opus_decode_float_fn)dlsym(mod, "opus_decode_float");
    g_cc_opus.ctl          = (cc_opus_ctl_fn)dlsym(mod, "opus_decoder_ctl");
    g_cc_opus.destroy      = (cc_opus_destroy_fn)dlsym(mod, "opus_decoder_destroy");
    if (g_cc_opus.create && g_cc_opus.decode_float && g_cc_opus.ctl && g_cc_opus.destroy) {
        g_cc_opus.ok = 1;
    }
}
static b32 cc_load_opus(void) {
    pthread_once(&g_cc_opus_once, cc_opus_init_cb);
    return g_cc_opus.ok;
}
#endif

#ifndef _WIN32
/* libfaad2 dynamic loader (POSIX only) */
typedef void *CcFaadHandle;
typedef struct {
    u8  defObjectType;
    u32 defSampleRate;
    u8  outputFormat;
    u8  downMatrix;
    u8  useOldADTSFormat;
    u8  dontUpSampleImplicitSBR;
} CcFaadConfig;

typedef struct {
    unsigned long bytesconsumed;
    unsigned long samples;
    unsigned char channels;
    unsigned char error;
    unsigned long samplerate;
    unsigned char sbr;
    unsigned char object_type;
    unsigned char header_type;
    unsigned char num_front_channels;
    unsigned char num_side_channels;
    unsigned char num_back_channels;
    unsigned char num_lfe_channels;
    unsigned char channel_position[64];
    unsigned char ps;
} CcFaadFrameInfo;

enum { CC_FAAD_FMT_FLOAT = 4 };

typedef CcFaadHandle  (*cc_faad_open_fn)(void);
typedef CcFaadConfig *(*cc_faad_get_cfg_fn)(CcFaadHandle h);
typedef u8            (*cc_faad_set_cfg_fn)(CcFaadHandle h, CcFaadConfig *cfg);
typedef signed char   (*cc_faad_init2_fn)(CcFaadHandle h, u8 *buf, unsigned long sz,
                                          unsigned long *sr, u8 *ch);
typedef void         *(*cc_faad_decode_fn)(CcFaadHandle h, CcFaadFrameInfo *info,
                                           u8 *buf, unsigned long sz);
typedef void          (*cc_faad_reset_fn)(CcFaadHandle h, long frame);
typedef void          (*cc_faad_close_fn)(CcFaadHandle h);

typedef struct {
    b32                ok;
    cc_faad_open_fn    open;
    cc_faad_get_cfg_fn get_cfg;
    cc_faad_set_cfg_fn set_cfg;
    cc_faad_init2_fn   init2;
    cc_faad_decode_fn  decode;
    cc_faad_reset_fn   reset; /* optional */
    cc_faad_close_fn   close;
} CcFaadLib;

static CcFaadLib g_cc_faad;
static pthread_once_t g_cc_faad_once = PTHREAD_ONCE_INIT;

static void cc_faad_init_cb(void) {
    void *mod = dlopen("libfaad.so.2", RTLD_LAZY);
    if (!mod) mod = dlopen("libfaad.so", RTLD_LAZY);
    if (!mod) return;
    g_cc_faad.open    = (cc_faad_open_fn)dlsym(mod, "NeAACDecOpen");
    g_cc_faad.get_cfg = (cc_faad_get_cfg_fn)dlsym(mod, "NeAACDecGetCurrentConfiguration");
    g_cc_faad.set_cfg = (cc_faad_set_cfg_fn)dlsym(mod, "NeAACDecSetConfiguration");
    g_cc_faad.init2   = (cc_faad_init2_fn)dlsym(mod, "NeAACDecInit2");
    g_cc_faad.decode  = (cc_faad_decode_fn)dlsym(mod, "NeAACDecDecode");
    g_cc_faad.reset   = (cc_faad_reset_fn)dlsym(mod, "NeAACDecPostSeekReset");
    g_cc_faad.close   = (cc_faad_close_fn)dlsym(mod, "NeAACDecClose");
    if (g_cc_faad.open && g_cc_faad.get_cfg && g_cc_faad.set_cfg &&
        g_cc_faad.init2 && g_cc_faad.decode && g_cc_faad.close) {
        g_cc_faad.ok = 1;
    }
}

static b32 cc_load_faad(void) {
    pthread_once(&g_cc_faad_once, cc_faad_init_cb);
    return g_cc_faad.ok;
}
#endif

#ifdef _WIN32
/* Dynamic Media Foundation loader (ZERO link flags required!) */
typedef HRESULT (WINAPI *cc_MFStartup_fn)(ULONG version, DWORD flags);
typedef HRESULT (WINAPI *cc_MFShutdown_fn)(void);
typedef HRESULT (WINAPI *cc_MFCreateMediaType_fn)(IMFMediaType **out);
typedef HRESULT (WINAPI *cc_MFCreateSourceReaderFromURL_fn)(LPCWSTR url, IMFAttributes *attrs,
                                                            IMFSourceReader **out);
typedef HRESULT (WINAPI *cc_CoInitializeEx_fn)(LPVOID reserved, DWORD coinit);
typedef void    (WINAPI *cc_CoUninitialize_fn)(void);
typedef HRESULT (WINAPI *cc_PropVariantClear_fn)(PROPVARIANT *pvar);

typedef struct {
    b32                               ok;
    cc_MFStartup_fn                   MFStartup;
    cc_MFShutdown_fn                  MFShutdown;
    cc_MFCreateMediaType_fn           MFCreateMediaType;
    cc_MFCreateSourceReaderFromURL_fn MFCreateSourceReaderFromURL;
    cc_CoInitializeEx_fn              CoInitializeEx;
    cc_CoUninitialize_fn              CoUninitialize;
    cc_PropVariantClear_fn            PropVariantClear;
} CcMfLib;

static CcMfLib g_cc_mf;
static INIT_ONCE g_cc_mf_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK cc_mf_init_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    HMODULE ole = LoadLibraryW(L"ole32.dll");
    HMODULE plat = LoadLibraryW(L"mfplat.dll");
    HMODULE rw = LoadLibraryW(L"mfreadwrite.dll");
    if (!ole || !plat || !rw) return TRUE;
    g_cc_mf.CoInitializeEx              = (cc_CoInitializeEx_fn)(void *)GetProcAddress(ole, "CoInitializeEx");
    g_cc_mf.CoUninitialize              = (cc_CoUninitialize_fn)(void *)GetProcAddress(ole, "CoUninitialize");
    g_cc_mf.PropVariantClear            = (cc_PropVariantClear_fn)(void *)GetProcAddress(ole, "PropVariantClear");
    g_cc_mf.MFStartup                   = (cc_MFStartup_fn)(void *)GetProcAddress(plat, "MFStartup");
    g_cc_mf.MFShutdown                  = (cc_MFShutdown_fn)(void *)GetProcAddress(plat, "MFShutdown");
    g_cc_mf.MFCreateMediaType           = (cc_MFCreateMediaType_fn)(void *)GetProcAddress(plat, "MFCreateMediaType");
    g_cc_mf.MFCreateSourceReaderFromURL = (cc_MFCreateSourceReaderFromURL_fn)(void *)GetProcAddress(rw, "MFCreateSourceReaderFromURL");
    if (g_cc_mf.CoInitializeEx && g_cc_mf.CoUninitialize && g_cc_mf.PropVariantClear &&
        g_cc_mf.MFStartup && g_cc_mf.MFShutdown && g_cc_mf.MFCreateMediaType &&
        g_cc_mf.MFCreateSourceReaderFromURL) {
        g_cc_mf.ok = 1;
    }
    return TRUE;
}

static b32 cc_load_mf(void) {
    InitOnceExecuteOnce(&g_cc_mf_once, cc_mf_init_cb, NULL, NULL);
    return g_cc_mf.ok;
}

/* Local GUIDs so we never need to link -lmfuuid. */
static const GUID cc_GUID_NULL =
    { 0x00000000, 0x0000, 0x0000, { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 } };
static const GUID cc_MFMediaType_Audio =
    { 0x73647561, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID cc_MFAudioFormat_Float =
    { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID cc_MF_MT_MAJOR_TYPE =
    { 0x48eba18e, 0xf8c9, 0x4687, { 0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f } };
static const GUID cc_MF_MT_SUBTYPE =
    { 0xf7e34c9a, 0x42e8, 0x4714, { 0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5 } };
static const GUID cc_MF_MT_AUDIO_NUM_CHANNELS =
    { 0x37e48bf5, 0x645e, 0x4c5b, { 0x89, 0xde, 0xad, 0xa9, 0xe2, 0x9b, 0x69, 0x6a } };
static const GUID cc_MF_MT_AUDIO_SAMPLES_PER_SECOND =
    { 0x5faeeae7, 0x0290, 0x4c31, { 0x9e, 0x8a, 0xc5, 0x34, 0xf6, 0x8d, 0x9d, 0xba } };
static const GUID cc_MF_MT_AUDIO_BITS_PER_SAMPLE =
    { 0xf2deb57f, 0x40fa, 0x4764, { 0xaa, 0x33, 0xed, 0x4f, 0x2d, 0x1f, 0xf6, 0x69 } };
static const GUID cc_MF_MT_AUDIO_BLOCK_ALIGNMENT =
    { 0x322de230, 0x9eeb, 0x43bd, { 0xab, 0x7a, 0xff, 0x41, 0x22, 0x51, 0x54, 0x1d } };
static const GUID cc_MF_MT_AUDIO_AVG_BYTES_PER_SECOND =
    { 0x1aab75c8, 0xcfef, 0x451c, { 0xab, 0x95, 0xac, 0x03, 0x4b, 0x8e, 0x17, 0x31 } };
static const GUID cc_MF_PD_DURATION =
    { 0x6c990d33, 0xbb8e, 0x477a, { 0x85, 0x98, 0x0d, 0x5d, 0x96, 0xfc, 0xd8, 0x8a } };
#endif

/* ============================================================================
 * Ogg Opus Probe & Page Reader
 * ============================================================================ */

b32 container_ogg_is_opus(const u8 *buf, usize got) {
    if (!buf || got < 28u) return 0;
    if (memcmp(buf, "OggS", 4u) != 0 || buf[4] != 0u) return 0;
    usize nseg = (usize)buf[26];
    if (got < 27u + nseg + 8u) return 0;
    return memcmp(buf + 27u + nseg, "OpusHead", 8u) == 0 ? 1 : 0;
}

static b32 cc_parse_opus_head(const u8 *pkt, usize len,
                              u8 *out_ch, u16 *out_pre_skip,
                              u32 *out_input_sr, i16 *out_gain_q8) {
    if (!pkt || len < 19u) return 0;
    if (memcmp(pkt, "OpusHead", 8u) != 0) return 0;
    u8 ver = pkt[8];
    if ((ver & 0xF0u) != 0u) return 0; /* RFC 7845 major version 0 */
    u8 ch = pkt[9];
    if (ch == 0u) return 0;
    if (out_ch) *out_ch = ch;
    if (out_pre_skip) *out_pre_skip = cc_rd_u16_le(pkt + 10);
    if (out_input_sr) *out_input_sr = cc_rd_u32_le(pkt + 12);
    if (out_gain_q8) *out_gain_q8 = cc_rd_i16_le(pkt + 16);
    return 1;
}

static f32 cc_opus_gain_to_linear(i16 gain_q8) {
    if (gain_q8 == 0) return 1.0f;
    return powf(10.0f, (f32)gain_q8 / (256.0f * 20.0f));
}

typedef struct {
    u64 page_off;
    u64 next_off;
    u8  header_type;
    i64 granule;
    u32 serial;
    u32 pageno;
    u8  nseg;
    u8  lace[255];
    u32 body_len;
    u8  body[CC_OGG_MAX_PAGE_SIZE];
} CcOggPage;

static b32 cc_ogg_read_page_at(FILE *fp, u64 off, u64 file_size, CcOggPage *pg) {
    if (!fp || !pg || off + 27u > file_size) return 0;
    u8 hdr[27];
    if (!cc_fp_read_at(fp, off, hdr, 27u)) return 0;
    if (memcmp(hdr, "OggS", 4u) != 0 || hdr[4] != 0u) return 0;
    u8 nseg = hdr[26];
    if (off + 27u + (u64)nseg > file_size) return 0;
    u8 lace[255];
    if (nseg > 0u && fread(lace, 1, nseg, fp) != nseg) return 0;
    u32 body_len = 0u;
    for (u32 i = 0u; i < (u32)nseg; ++i) body_len += (u32)lace[i];
    if (body_len > CC_OGG_MAX_PAGE_SIZE) return 0;
    if (off + 27u + (u64)nseg + (u64)body_len > file_size) return 0;
    if (body_len > 0u && fread(pg->body, 1, body_len, fp) != body_len) return 0;

    pg->page_off = off;
    pg->next_off = off + 27u + (u64)nseg + (u64)body_len;
    pg->header_type = hdr[5];
    pg->granule = cc_rd_i64_le(hdr + 6);
    pg->serial = cc_rd_u32_le(hdr + 14);
    pg->pageno = cc_rd_u32_le(hdr + 18);
    pg->nseg = nseg;
    if (nseg > 0u) memcpy(pg->lace, lace, nseg);
    pg->body_len = body_len;
    return 1;
}

/* Scan forward up to max_scan bytes for the next valid OggS page matching serial (or any if !match_serial). */
static b32 cc_ogg_find_next_page(FILE *fp, u64 start_off, u64 file_size, u64 max_scan,
                                 b32 match_serial, u32 serial, CcOggPage *pg) {
    u64 end_scan = start_off + max_scan;
    if (end_scan > file_size || end_scan < start_off) end_scan = file_size;
    u8 win[4096];
    u64 pos = start_off;
    while (pos + 27u <= end_scan) {
        u64 avail = end_scan - pos;
        usize to_read = avail > sizeof(win) ? sizeof(win) : (usize)avail;
        if (!cc_fp_read_at(fp, pos, win, to_read)) return 0;
        for (usize i = 0u; i + 4u <= to_read; ++i) {
            if (win[i] == 'O' && win[i + 1u] == 'g' && win[i + 2u] == 'g' && win[i + 3u] == 'S') {
                u64 cand = pos + (u64)i;
                if (cc_ogg_read_page_at(fp, cand, file_size, pg)) {
                    if (!match_serial || pg->serial == serial) return 1;
                }
            }
        }
        if (to_read < sizeof(win)) break;
        pos += (u64)(to_read - 3u);
    }
    return 0;
}

static i64 cc_ogg_find_last_granule(FILE *fp, u64 file_size, u32 serial) {
    if (!fp || file_size < 27u) return -1;
    u64 win_sz = file_size < 65536u ? file_size : 65536u;
    u64 start = file_size - win_sz;
    u8 *tail = (u8 *)malloc((usize)win_sz);
    if (!tail) return -1;
    i64 last_gran = -1;
    if (cc_fp_read_at(fp, start, tail, (usize)win_sz)) {
        for (usize i = (usize)win_sz; i >= 27u; --i) {
            usize idx = i - 27u;
            if (tail[idx] == 'O' && tail[idx + 1u] == 'g' &&
                tail[idx + 2u] == 'g' && tail[idx + 3u] == 'S' &&
                tail[idx + 4u] == 0u) {
                u32 pg_serial = cc_rd_u32_le(tail + idx + 14u);
                i64 gran = cc_rd_i64_le(tail + idx + 6u);
                if (pg_serial == serial && gran > 0) {
                    last_gran = gran;
                    break;
                }
            }
            if (idx == 0u) break;
        }
    }
    free(tail);
    return last_gran;
}

static b32 cc_probe_opus(FILE *fp, const u8 *buf, usize got, u64 file_size,
                         f32 *out_dur, u32 *out_sr, MediaCodecTags *out_tags) {
    if (!container_ogg_is_opus(buf, got)) return 0;
    u8 nseg0 = buf[26];
    if (got < 27u + (usize)nseg0) return 0;
    u32 serial = cc_rd_u32_le(buf + 14);
    usize body0_off = 27u + (usize)nseg0;
    usize body0_len = 0u;
    for (u32 i = 0u; i < (u32)nseg0; ++i) body0_len += (usize)buf[27u + i];
    if (body0_off + body0_len > got) return 0;

    u8 ch = 0u;
    u16 pre_skip = 0u;
    u32 in_sr = 0u;
    i16 gain_q8 = 0;
    if (!cc_parse_opus_head(buf + body0_off, body0_len, &ch, &pre_skip, &in_sr, &gain_q8)) {
        return 0;
    }

    if (out_sr) *out_sr = CC_OUT_RATE;
    if (out_dur) {
        *out_dur = 0.0f;
        if (fp && file_size > 27u) {
            i64 last_g = cc_ogg_find_last_granule(fp, file_size, serial);
            if (last_g > (i64)pre_skip) {
                *out_dur = (f32)((f64)(last_g - (i64)pre_skip) / 48000.0);
            }
        }
    }

    if (out_tags && fp) {
        /* Assemble OpusTags packet across page 1+ (bounded: max 64 pages / 256 KiB).
         * Start with an 8 KiB buffer and grow only for unusually large tag packets (e.g. cover art). */
        u64 pos = (u64)(body0_off + body0_len);
        usize pcap = 8192u;
        u8 *pkt = (u8 *)malloc(pcap);
        CcOggPage *pg = (CcOggPage *)malloc(sizeof(CcOggPage));
        if (pkt && pg) {
            usize plen = 0u;
            b32 done = 0;
            for (int piter = 0; piter < 64 && !done && plen < CC_OGG_MAX_PKT_SIZE; ++piter) {
                if (!cc_ogg_read_page_at(fp, pos, file_size, pg)) break;
                pos = pg->next_off;
                if (pg->serial != serial) continue;
                usize boff = 0u;
                for (u32 si = 0u; si < (u32)pg->nseg; ++si) {
                    u8 sl = pg->lace[si];
                    if (boff + (usize)sl > (usize)pg->body_len) { done = 1; break; }
                    if (plen + (usize)sl <= CC_OGG_MAX_PKT_SIZE) {
                        if (plen + (usize)sl > pcap) {
                            usize ncap = pcap * 2u;
                            if (ncap < plen + (usize)sl) ncap = plen + (usize)sl;
                            if (ncap > CC_OGG_MAX_PKT_SIZE) ncap = CC_OGG_MAX_PKT_SIZE;
                            u8 *npkt = (u8 *)realloc(pkt, ncap);
                            if (npkt) {
                                pkt = npkt;
                                pcap = ncap;
                            }
                        }
                        if (plen + (usize)sl <= pcap) {
                            memcpy(pkt + plen, pg->body + boff, sl);
                            plen += (usize)sl;
                        }
                    }
                    boff += (usize)sl;
                    if (sl < 255u) {
                        done = 1;
                        break;
                    }
                }
            }
            if (plen > 16u && memcmp(pkt, "OpusTags", 8u) == 0) {
                cc_parse_vorbis_comments(pkt + 8u, plen - 8u, out_tags);
            }
        }
        free(pg);
        free(pkt);
    }
    return 1;
}

/* ============================================================================
 * MP4 / M4A Iterative Probe, Tag Extractor & Sample Table Parser
 * ============================================================================ */

typedef struct {
    u64 pos;
    u64 end;
    u32 type;
} CcMp4Frame;

static b32 cc_mp4_read_box_hdr(FILE *fp, const u8 *buf, usize got, u64 pos, u64 parent_end,
                               u32 *out_type, u64 *out_hdr_sz, u64 *out_box_sz) {
    if (pos + 8u > parent_end) return 0;
    u8 hdr[16];
    if (!cc_span_read(fp, buf, got, pos, hdr, 8u)) return 0;
    u64 sz = (u64)cc_rd_u32_be(hdr);
    u32 tp = cc_rd_u32_be(hdr + 4);
    u64 hsz = 8u;
    if (sz == 1u) {
        if (pos + 16u > parent_end) return 0;
        if (!cc_span_read(fp, buf, got, pos + 8u, hdr + 8u, 8u)) return 0;
        sz = cc_rd_u64_be(hdr + 8u);
        hsz = 16u;
    } else if (sz == 0u) {
        sz = parent_end - pos;
    }
    if (sz < hsz || sz > parent_end - pos) return 0;
    *out_type = tp;
    *out_hdr_sz = hsz;
    *out_box_sz = sz;
    return 1;
}

static b32 cc_mp4_is_meta_fullbox(FILE *fp, const u8 *buf, usize got, u64 payload, u64 end) {
    if (payload + 8u > end) return 1;
    u8 peek[8];
    if (!cc_span_read(fp, buf, got, payload, peek, 8u)) return 1;
    /* Standard ISO-BMFF 'meta' is a FullBox (4 bytes ver/flags before child boxes).
     * Rare QuickTime files omit ver/flags and start immediately with hdlr/ilst. */
    if (memcmp(peek + 4u, "hdlr", 4u) == 0 || memcmp(peek + 4u, "ilst", 4u) == 0) {
        return 0;
    }
    return 1;
}

static void cc_mp4_parse_ilst_item(FILE *fp, const u8 *buf, usize got,
                                   u32 item_type, u64 start, u64 end,
                                   MediaCodecTags *out_tags, char *album_artist, usize aa_cap) {
    if (!out_tags) return;
    u64 pos = start;
    char freeform_name[64] = "";
    char val_buf[MEDIA_CODEC_TAG_STR_MAX] = "";
    int iters = 0;

    while (pos + 8u <= end && iters++ < 32) {
        u32 sub_tp = 0u;
        u64 sub_hsz = 0u, sub_sz = 0u;
        if (!cc_mp4_read_box_hdr(fp, buf, got, pos, end, &sub_tp, &sub_hsz, &sub_sz)) break;
        u64 pstart = pos + sub_hsz;
        u64 pend = pos + sub_sz;
        u64 plen = pend - pstart;
        pos = pend;

        if (sub_tp == cc_fourcc('n', 'a', 'm', 'e') && plen > 4u) {
            usize rd = (plen - 4u) > 63u ? 63u : (usize)(plen - 4u);
            u8 tmp[64];
            if (cc_span_read(fp, buf, got, pstart + 4u, tmp, rd)) {
                ctag_sanitize_utf8(tmp, rd, freeform_name, sizeof(freeform_name));
            }
        } else if (sub_tp == cc_fourcc('d', 'a', 't', 'a') && plen > 8u) {
            u8 dhdr[8];
            if (!cc_span_read(fp, buf, got, pstart, dhdr, 8u)) continue;
            u32 dtype = cc_rd_u32_be(dhdr) & 0x00FFFFFFu;
            u64 dstart = pstart + 8u;
            u64 dlen = pend - dstart;
            usize rd = dlen > 384u ? 384u : (usize)dlen;
            u8 raw[384];
            if (rd > 0u && !cc_span_read(fp, buf, got, dstart, raw, rd)) continue;

            if (item_type == cc_fourcc('g', 'n', 'r', 'e')) {
                if (rd >= 2u) {
                    u16 gidx = cc_rd_u16_be(raw);
                    if (gidx >= 1u && gidx <= 148u && !out_tags->genre[0]) {
                        ctag_set_or_join(out_tags->genre, sizeof(out_tags->genre),
                                         CC_ID3V1_GENRES[gidx - 1u]);
                    }
                }
                continue;
            }
            if (item_type == cc_fourcc('t', 'm', 'p', 'o')) {
                if (rd >= 2u) {
                    u16 bpm = cc_rd_u16_be(raw);
                    if (bpm > 0u) {
                        char num[16];
                        snprintf(num, sizeof(num), "%u", (unsigned)bpm);
                        ctag_extra_append(out_tags, "bpm", num);
                    }
                }
                continue;
            }
            if (item_type == cc_fourcc('t', 'r', 'k', 'n') || item_type == cc_fourcc('d', 'i', 's', 'k')) {
                if (rd >= 4u) {
                    u16 num = cc_rd_u16_be(raw + 2);
                    u16 tot = (rd >= 6u) ? cc_rd_u16_be(raw + 4) : 0u;
                    if (num > 0u) {
                        char nb[24];
                        if (tot > 0u) snprintf(nb, sizeof(nb), "%u/%u", (unsigned)num, (unsigned)tot);
                        else snprintf(nb, sizeof(nb), "%u", (unsigned)num);
                        ctag_extra_append(out_tags,
                                          item_type == cc_fourcc('t', 'r', 'k', 'n') ? "track" : "disc",
                                          nb);
                    }
                }
                continue;
            }

            if (dtype == 1u) {
                ctag_sanitize_utf8(raw, rd, val_buf, sizeof(val_buf));
            } else if (dtype == 2u) {
                ctag_decode_utf16(raw, rd, 1, val_buf, sizeof(val_buf));
            } else if (dtype == 21u) {
                if (rd == 1u) snprintf(val_buf, sizeof(val_buf), "%d", (int)(i8)raw[0]);
                else if (rd == 2u) snprintf(val_buf, sizeof(val_buf), "%d", (int)(i16)cc_rd_u16_be(raw));
                else if (rd == 4u) snprintf(val_buf, sizeof(val_buf), "%d", (int)(i32)cc_rd_u32_be(raw));
            } else if (dtype == 65u && rd >= 1u) {
                snprintf(val_buf, sizeof(val_buf), "%u", (unsigned)raw[0]);
            } else if (dtype == 0u && rd > 0u) {
                ctag_sanitize_utf8(raw, rd, val_buf, sizeof(val_buf));
            }
        }
    }

    if (!val_buf[0]) return;
    if (item_type == cc_fourcc('\xA9', 'A', 'R', 'T')) {
        ctag_set_or_join(out_tags->artist, sizeof(out_tags->artist), val_buf);
    } else if (item_type == cc_fourcc('a', 'A', 'R', 'T')) {
        if (album_artist && aa_cap > 0u && !album_artist[0]) {
            ctag_set_or_join(album_artist, aa_cap, val_buf);
        }
    } else if (item_type == cc_fourcc('\xA9', 'a', 'l', 'b')) {
        if (!out_tags->album[0]) ctag_set_or_join(out_tags->album, sizeof(out_tags->album), val_buf);
    } else if (item_type == cc_fourcc('\xA9', 'n', 'a', 'm')) {
        if (!out_tags->title[0]) ctag_set_or_join(out_tags->title, sizeof(out_tags->title), val_buf);
    } else if (item_type == cc_fourcc('\xA9', 'g', 'e', 'n')) {
        if (!out_tags->genre[0]) ctag_set_or_join(out_tags->genre, sizeof(out_tags->genre), val_buf);
    } else if (item_type == cc_fourcc('\xA9', 'd', 'a', 'y')) {
        if (out_tags->year == 0u) out_tags->year = ctag_parse_year(val_buf);
    } else if (item_type == cc_fourcc('\xA9', 'w', 'r', 't')) {
        ctag_extra_append(out_tags, "composer", val_buf);
    } else if (item_type == cc_fourcc('\xA9', 'c', 'm', 't')) {
        ctag_extra_append(out_tags, "comment", val_buf);
    } else if (item_type == cc_fourcc('-', '-', '-', '-') && freeform_name[0]) {
        ctag_apply_kv(out_tags, freeform_name, val_buf, album_artist, aa_cap);
    }
}

static void cc_mp4_parse_stsd_audio(FILE *fp, const u8 *buf, usize got, u64 start, u64 end,
                                    u32 *out_fourcc, u32 *out_sr, u32 *out_ch,
                                    u8 *out_esds, usize *out_esds_len,
                                    u16 *out_opus_preskip, i16 *out_opus_gain) {
    if (start + 16u > end) return;
    u8 hdr[8];
    if (!cc_span_read(fp, buf, got, start, hdr, 8u)) return;
    u32 count = cc_rd_u32_be(hdr + 4);
    if (count == 0u) return;

    u64 epos = start + 8u;
    u32 fmt_cc = 0u;
    u64 ehsz = 0u, esz = 0u;
    if (!cc_mp4_read_box_hdr(fp, buf, got, epos, end, &fmt_cc, &ehsz, &esz)) return;
    u64 epay = epos + ehsz;
    u64 eend = epos + esz;
    if (epay + 28u > eend) return;

    u8 ae[48];
    usize ae_len = (eend - epay) > sizeof(ae) ? sizeof(ae) : (usize)(eend - epay);
    if (!cc_span_read(fp, buf, got, epay, ae, ae_len)) return;

    if (out_fourcc) *out_fourcc = fmt_cc;
    u16 ver = cc_rd_u16_be(ae + 8);
    u16 ch = cc_rd_u16_be(ae + 16);
    u32 sr = cc_rd_u32_be(ae + 24) >> 16;
    u64 child_off = epay + 28u;
    if (ver == 1u && ae_len >= 44u) {
        child_off = epay + 44u;
    } else if (ver == 2u && ae_len >= 48u) {
        f64 sr_f64 = cc_rd_f64_be(ae + 32);
        if (sr_f64 > 0.0 && sr_f64 < 384000.0) sr = (u32)(sr_f64 + 0.5);
        u32 ch32 = cc_rd_u32_be(ae + 40);
        if (ch32 > 0u && ch32 <= 16u) ch = (u16)ch32;
        child_off = epay + 64u;
    }
    if (out_sr && sr > 0u) *out_sr = sr;
    if (out_ch && ch > 0u) *out_ch = ch;

    if (!out_esds && !out_opus_preskip) return;
    /* Scan child boxes inside AudioSampleEntry (esds, dOps, wave/esds). */
    u64 pos = child_off;
    int depth = 0;
    u64 ends[4] = { eend, 0u, 0u, 0u };
    int iters = 0;
    while (depth >= 0 && iters++ < 64) {
        if (pos + 8u > ends[depth]) {
            pos = ends[depth];
            depth--;
            continue;
        }
        u32 ctp = 0u;
        u64 chsz = 0u, csz = 0u;
        if (!cc_mp4_read_box_hdr(fp, buf, got, pos, ends[depth], &ctp, &chsz, &csz)) {
            pos = ends[depth];
            depth--;
            continue;
        }
        u64 cpay = pos + chsz;
        u64 cend = pos + csz;
        pos = cend;

        if (ctp == cc_fourcc('w', 'a', 'v', 'e') && depth < 3) {
            ends[++depth] = cend;
            pos = cpay;
            continue;
        }
        if (ctp == cc_fourcc('d', 'O', 'p', 's') && cend - cpay >= 10u) {
            u8 dops[10];
            if (cc_span_read(fp, buf, got, cpay, dops, 10u)) {
                if (out_ch && dops[1] > 0u) *out_ch = dops[1];
                if (out_opus_preskip) *out_opus_preskip = cc_rd_u16_be(dops + 2);
                if (out_opus_gain) *out_opus_gain = (i16)cc_rd_u16_be(dops + 8);
                if (out_sr) *out_sr = CC_OUT_RATE;
            }
        } else if (ctp == cc_fourcc('e', 's', 'd', 's') && out_esds && out_esds_len && cend - cpay > 8u) {
            u64 elen = cend - cpay - 4u;
            if (elen > 2048u) elen = 2048u;
            u8 *ebuf = (u8 *)malloc((usize)elen);
            if (ebuf && cc_span_read(fp, buf, got, cpay + 4u, ebuf, (usize)elen)) {
                /* Iterative MPEG-4 descriptor scan for tag 0x05 (DecoderSpecificInfo). */
                usize ep = 0u;
                while (ep + 2u <= (usize)elen) {
                    u8 tag = ebuf[ep++];
                    usize dlen = 0u;
                    for (int k = 0; k < 4 && ep < (usize)elen; ++k) {
                        u8 b = ebuf[ep++];
                        dlen = (dlen << 7) | (usize)(b & 0x7Fu);
                        if (!(b & 0x80u)) break;
                    }
                    if (dlen > (usize)elen - ep) break;
                    if (tag == 0x03u) {
                        if (dlen < 3u) break;
                        u8 fl = ebuf[ep + 2u];
                        ep += 3u;
                        if (fl & 0x80u) ep += 2u;
                        if (fl & 0x40u) {
                            if (ep >= (usize)elen) break;
                            ep += 1u + (usize)ebuf[ep];
                        }
                        if (fl & 0x20u) ep += 2u;
                    } else if (tag == 0x04u) {
                        if (dlen < 13u) break;
                        ep += 13u;
                    } else if (tag == 0x05u) {
                        usize copy = dlen > 128u ? 128u : dlen;
                        memcpy(out_esds, ebuf + ep, copy);
                        *out_esds_len = copy;
                        break;
                    } else {
                        ep += dlen;
                    }
                }
            }
            free(ebuf);
        }
    }
}

static b32 cc_probe_mp4(FILE *fp, const u8 *buf, usize got, u64 file_size,
                        f32 *out_dur, u32 *out_sr, MediaCodecTags *out_tags) {
    u64 limit = file_size > 0u ? file_size : (u64)got;
    if (limit < 16u) return 0;

    /* Locate 'moov' across top-level boxes (handles faststart AND tail-moov). */
    u64 pos = 0u;
    u64 moov_pay = 0u, moov_end = 0u;
    b32 found_moov = 0;
    for (int i = 0; i < 256 && pos + 8u <= limit; ++i) {
        u32 tp = 0u;
        u64 hsz = 0u, sz = 0u;
        if (!cc_mp4_read_box_hdr(fp, buf, got, pos, limit, &tp, &hsz, &sz)) break;
        if (tp == cc_fourcc('m', 'o', 'o', 'v')) {
            moov_pay = pos + hsz;
            moov_end = pos + sz;
            found_moov = 1;
            break;
        }
        pos += sz;
    }
    if (!found_moov) return 0;

    f64 mvhd_dur = 0.0;
    f64 audio_dur = 0.0;
    u32 audio_sr = 0u;
    b32 have_audio = 0;

    u32 cur_hdlr = 0u;
    f64 cur_mdhd_dur = 0.0;
    u32 cur_stsd_sr = 0u;
    char album_artist[MEDIA_CODEC_TAG_STR_MAX] = "";

    CcMp4Frame stack[CC_MP4_MAX_DEPTH];
    int sp = 0;
    stack[0].pos = moov_pay;
    stack[0].end = moov_end;
    stack[0].type = cc_fourcc('m', 'o', 'o', 'v');

    int iters = 0;
    while (sp >= 0 && iters++ < CC_MP4_MAX_BOXES) {
        CcMp4Frame *f = &stack[sp];
        if (f->pos + 8u > f->end) {
            if (f->type == cc_fourcc('t', 'r', 'a', 'k')) {
                if (cur_hdlr == cc_fourcc('s', 'o', 'u', 'n') && !have_audio) {
                    have_audio = 1;
                    audio_dur = cur_mdhd_dur;
                    audio_sr = cur_stsd_sr;
                }
            }
            sp--;
            continue;
        }
        u32 tp = 0u;
        u64 hsz = 0u, sz = 0u;
        if (!cc_mp4_read_box_hdr(fp, buf, got, f->pos, f->end, &tp, &hsz, &sz)) {
            sp--;
            continue;
        }
        u64 pstart = f->pos + hsz;
        u64 pend = f->pos + sz;
        f->pos = pend;

        if (tp == cc_fourcc('m', 'v', 'h', 'd') && pend - pstart >= 20u) {
            u8 mh[32];
            usize rd = (pend - pstart) > 32u ? 32u : (usize)(pend - pstart);
            if (cc_span_read(fp, buf, got, pstart, mh, rd)) {
                u8 ver = mh[0];
                if (ver == 0u && rd >= 20u) {
                    u32 ts = cc_rd_u32_be(mh + 12);
                    u32 dr = cc_rd_u32_be(mh + 16);
                    if (ts > 0u) mvhd_dur = cc_sanitize_duration((f64)dr / (f64)ts);
                } else if (ver == 1u && rd >= 32u) {
                    u32 ts = cc_rd_u32_be(mh + 20);
                    u64 dr = cc_rd_u64_be(mh + 24);
                    if (ts > 0u) mvhd_dur = cc_sanitize_duration((f64)dr / (f64)ts);
                }
            }
        } else if (tp == cc_fourcc('t', 'r', 'a', 'k')) {
            if (sp + 1 < CC_MP4_MAX_DEPTH) {
                cur_hdlr = 0u;
                cur_mdhd_dur = 0.0;
                cur_stsd_sr = 0u;
                stack[++sp].pos = pstart;
                stack[sp].end = pend;
                stack[sp].type = tp;
            }
        } else if (tp == cc_fourcc('m', 'd', 'i', 'a') ||
                   tp == cc_fourcc('m', 'i', 'n', 'f') ||
                   tp == cc_fourcc('s', 't', 'b', 'l') ||
                   tp == cc_fourcc('u', 'd', 't', 'a')) {
            if (tp == cc_fourcc('u', 'd', 't', 'a') && !out_tags) continue;
            if (sp + 1 < CC_MP4_MAX_DEPTH) {
                stack[++sp].pos = pstart;
                stack[sp].end = pend;
                stack[sp].type = tp;
            }
        } else if (tp == cc_fourcc('m', 'e', 't', 'a') && out_tags) {
            if (sp + 1 < CC_MP4_MAX_DEPTH) {
                u64 skip = cc_mp4_is_meta_fullbox(fp, buf, got, pstart, pend) ? 4u : 0u;
                if (pstart + skip < pend) {
                    stack[++sp].pos = pstart + skip;
                    stack[sp].end = pend;
                    stack[sp].type = tp;
                }
            }
        } else if (tp == cc_fourcc('i', 'l', 's', 't') && out_tags) {
            if (sp + 1 < CC_MP4_MAX_DEPTH) {
                stack[++sp].pos = pstart;
                stack[sp].end = pend;
                stack[sp].type = tp;
            }
        } else if (f->type == cc_fourcc('i', 'l', 's', 't') && out_tags) {
            cc_mp4_parse_ilst_item(fp, buf, got, tp, pstart, pend, out_tags,
                                   album_artist, sizeof(album_artist));
        } else if (tp == cc_fourcc('m', 'd', 'h', 'd') && pend - pstart >= 20u) {
            u8 mh[32];
            usize rd = (pend - pstart) > 32u ? 32u : (usize)(pend - pstart);
            if (cc_span_read(fp, buf, got, pstart, mh, rd)) {
                u8 ver = mh[0];
                if (ver == 0u && rd >= 20u) {
                    u32 ts = cc_rd_u32_be(mh + 12);
                    u32 dr = cc_rd_u32_be(mh + 16);
                    if (ts > 0u) cur_mdhd_dur = cc_sanitize_duration((f64)dr / (f64)ts);
                } else if (ver == 1u && rd >= 32u) {
                    u32 ts = cc_rd_u32_be(mh + 20);
                    u64 dr = cc_rd_u64_be(mh + 24);
                    if (ts > 0u) cur_mdhd_dur = cc_sanitize_duration((f64)dr / (f64)ts);
                }
            }
        } else if (tp == cc_fourcc('h', 'd', 'l', 'r') && pend - pstart >= 12u) {
            u8 hh[12];
            if (cc_span_read(fp, buf, got, pstart, hh, 12u)) {
                if (f->type == cc_fourcc('m', 'd', 'i', 'a')) {
                    cur_hdlr = cc_rd_u32_be(hh + 8);
                }
            }
        } else if (tp == cc_fourcc('s', 't', 's', 'd') && cur_hdlr == cc_fourcc('s', 'o', 'u', 'n')) {
            u32 dummy_cc = 0u, dummy_ch = 0u;
            cc_mp4_parse_stsd_audio(fp, buf, got, pstart, pend,
                                    &dummy_cc, &cur_stsd_sr, &dummy_ch,
                                    NULL, NULL, NULL, NULL);
        }
    }

    if (out_tags) ctag_finalize_album_artist(out_tags, album_artist);
    if (!have_audio && mvhd_dur <= 0.0) return 0;
    if (out_dur) {
        f64 d = cc_sanitize_duration((have_audio && audio_dur > 0.0) ? audio_dur : mvhd_dur);
        *out_dur = (f32)d;
    }
    if (out_sr) {
        *out_sr = (audio_sr > 0u) ? audio_sr : CC_OUT_RATE;
    }
    return 1;
}

/* Sample table for POSIX MP4/M4A streaming (Opus / AAC) */
#ifndef _WIN32
typedef struct { u32 count; u32 delta; } CcMp4Stts;
typedef struct { u32 first_chunk; u32 spc; u32 desc; } CcMp4Stsc;

typedef struct {
    u32        codec_fourcc;
    u32        sample_rate;
    u32        channels;
    u32        timescale;
    u64        duration_ts;
    u16        opus_preskip;
    i16        opus_gain;
    u8         esds[128];
    usize      esds_len;

    CcMp4Stts *stts;
    u32        stts_count;
    CcMp4Stsc *stsc;
    u32        stsc_count;
    u32        stsz_default;
    u32       *stsz;
    u32        stsz_count;
    u64       *stco;
    u32        stco_count;
    u32        total_samples;

    /* Sequential cursor */
    u32        cur_sample;
    u32        cur_chunk;      /* 0-based */
    u32        cur_in_chunk;
    u64        cur_chunk_off;
    u32        cur_stsc_idx;
} CcMp4Table;

static void cc_mp4_table_free(CcMp4Table *t) {
    if (!t) return;
    free(t->stts);
    free(t->stsc);
    free(t->stsz);
    free(t->stco);
    memset(t, 0, sizeof(*t));
}

static u32 cc_mp4_sample_size(const CcMp4Table *t, u32 sample_idx) {
    if (t->stsz_default > 0u) return t->stsz_default;
    if (sample_idx < t->stsz_count && t->stsz) return t->stsz[sample_idx];
    return 0u;
}

static b32 cc_mp4_seek_sample(CcMp4Table *t, u32 target_sample) {
    if (target_sample >= t->total_samples) {
        t->cur_sample = t->total_samples;
        return 1;
    }
    if (!t->stco || t->stco_count == 0u || !t->stsc || t->stsc_count == 0u) return 0;
    u64 s_acc = 0u;
    for (u32 i = 0u; i < t->stsc_count; ++i) {
        u32 first_c = (t->stsc[i].first_chunk > 0u) ? (t->stsc[i].first_chunk - 1u) : 0u;
        u32 next_c = (i + 1u < t->stsc_count && t->stsc[i + 1u].first_chunk > 0u)
            ? (t->stsc[i + 1u].first_chunk - 1u) : t->stco_count;
        if (next_c > t->stco_count) next_c = t->stco_count;
        if (first_c >= next_c) continue;
        u32 spc = t->stsc[i].spc;
        if (spc == 0u) continue;
        u64 run_samples = (u64)(next_c - first_c) * (u64)spc;
        if ((u64)target_sample < s_acc + run_samples) {
            u64 rel64 = (u64)target_sample - s_acc;
            u32 chunk = first_c + (u32)(rel64 / (u64)spc);
            u32 in_c = (u32)(rel64 % (u64)spc);
            if (chunk >= t->stco_count) return 0;
            u64 off = t->stco[chunk];
            u32 chunk_start_s = target_sample - in_c;
            for (u32 k = 0u; k < in_c; ++k) {
                off += (u64)cc_mp4_sample_size(t, chunk_start_s + k);
            }
            t->cur_sample = target_sample;
            t->cur_chunk = chunk;
            t->cur_in_chunk = in_c;
            t->cur_chunk_off = off;
            t->cur_stsc_idx = i;
            return 1;
        }
        s_acc += run_samples;
        if (s_acc > (u64)t->total_samples) break;
    }
    return 0;
}

static u32 cc_mp4_sec_to_sample(const CcMp4Table *t, f32 pos_sec) {
    if (!isfinite(pos_sec) || pos_sec <= 0.0f || t->timescale == 0u || !t->stts || t->stts_count == 0u) return 0u;
    f64 scaled = (f64)pos_sec * (f64)t->timescale + 0.5;
    if (!isfinite(scaled) || scaled <= 0.0) return 0u;
    u64 target_ts = (scaled >= 1e18) ? 1000000000000000000ULL : (u64)scaled;
    u64 ts_acc = 0u;
    u32 s_acc = 0u;
    for (u32 i = 0u; i < t->stts_count; ++i) {
        u64 run_ts = (u64)t->stts[i].count * (u64)t->stts[i].delta;
        if (t->stts[i].delta > 0u && target_ts < ts_acc + run_ts) {
            return s_acc + (u32)((target_ts - ts_acc) / (u64)t->stts[i].delta);
        }
        ts_acc += run_ts;
        s_acc += t->stts[i].count;
    }
    return t->total_samples;
}

static b32 cc_mp4_read_next_sample(FILE *fp, CcMp4Table *t, u8 *out_buf, usize out_cap, usize *out_len) {
    if (t->cur_sample >= t->total_samples) return 0;
    if (t->cur_chunk >= t->stco_count || t->cur_stsc_idx >= t->stsc_count) return 0;
    u32 sz = cc_mp4_sample_size(t, t->cur_sample);
    if (sz == 0u || (usize)sz > out_cap) return 0;
    if (!cc_fp_read_at(fp, t->cur_chunk_off, out_buf, (usize)sz)) return 0;
    *out_len = (usize)sz;

    t->cur_sample++;
    t->cur_chunk_off += (u64)sz;
    t->cur_in_chunk++;
    while (t->cur_stsc_idx + 1u < t->stsc_count &&
           t->stsc[t->cur_stsc_idx + 1u].first_chunk <= t->cur_chunk + 1u) {
        t->cur_stsc_idx++;
    }
    u32 spc = t->stsc[t->cur_stsc_idx].spc;
    if (t->cur_in_chunk >= spc) {
        t->cur_chunk++;
        t->cur_in_chunk = 0u;
        if (t->cur_chunk < t->stco_count) {
            t->cur_chunk_off = t->stco[t->cur_chunk];
            while (t->cur_stsc_idx + 1u < t->stsc_count &&
                   t->stsc[t->cur_stsc_idx + 1u].first_chunk <= t->cur_chunk + 1u) {
                t->cur_stsc_idx++;
            }
        }
    }
    return 1;
}

static b32 cc_mp4_parse_sample_table(FILE *fp, u64 file_size, CcMp4Table *out) {
    memset(out, 0, sizeof(*out));
    u64 pos = 0u, moov_pay = 0u, moov_end = 0u;
    b32 found_moov = 0;
    for (int i = 0; i < 256 && pos + 8u <= file_size; ++i) {
        u32 tp = 0u;
        u64 hsz = 0u, sz = 0u;
        if (!cc_mp4_read_box_hdr(fp, NULL, 0u, pos, file_size, &tp, &hsz, &sz)) break;
        if (tp == cc_fourcc('m', 'o', 'o', 'v')) {
            moov_pay = pos + hsz;
            moov_end = pos + sz;
            found_moov = 1;
            break;
        }
        pos += sz;
    }
    if (!found_moov) return 0;

    CcMp4Table cur;
    memset(&cur, 0, sizeof(cur));
    u32 cur_hdlr = 0u;
    b32 have = 0;

    CcMp4Frame stack[CC_MP4_MAX_DEPTH];
    int sp = 0;
    stack[0].pos = moov_pay;
    stack[0].end = moov_end;
    stack[0].type = cc_fourcc('m', 'o', 'o', 'v');

    int iters = 0;
    while (sp >= 0 && iters++ < CC_MP4_MAX_BOXES) {
        CcMp4Frame *f = &stack[sp];
        if (f->pos + 8u > f->end) {
            if (f->type == cc_fourcc('t', 'r', 'a', 'k')) {
                if (cur_hdlr == cc_fourcc('s', 'o', 'u', 'n') && !have && cur.stco && cur.stsc) {
                    *out = cur;
                    memset(&cur, 0, sizeof(cur));
                    have = 1;
                } else {
                    cc_mp4_table_free(&cur);
                }
            }
            sp--;
            continue;
        }
        u32 tp = 0u;
        u64 hsz = 0u, sz = 0u;
        if (!cc_mp4_read_box_hdr(fp, NULL, 0u, f->pos, f->end, &tp, &hsz, &sz)) {
            sp--;
            continue;
        }
        u64 pstart = f->pos + hsz;
        u64 pend = f->pos + sz;
        f->pos = pend;

        if (tp == cc_fourcc('t', 'r', 'a', 'k')) {
            if (!have && sp + 1 < CC_MP4_MAX_DEPTH) {
                cc_mp4_table_free(&cur);
                cur_hdlr = 0u;
                stack[++sp].pos = pstart;
                stack[sp].end = pend;
                stack[sp].type = tp;
            }
        } else if (tp == cc_fourcc('m', 'd', 'i', 'a') ||
                   tp == cc_fourcc('m', 'i', 'n', 'f') ||
                   tp == cc_fourcc('s', 't', 'b', 'l')) {
            if (sp + 1 < CC_MP4_MAX_DEPTH) {
                stack[++sp].pos = pstart;
                stack[sp].end = pend;
                stack[sp].type = tp;
            }
        } else if (tp == cc_fourcc('m', 'd', 'h', 'd') && pend - pstart >= 20u) {
            u8 mh[32];
            usize rd = (pend - pstart) > 32u ? 32u : (usize)(pend - pstart);
            if (cc_fp_read_at(fp, pstart, mh, rd)) {
                if (mh[0] == 0u && rd >= 20u) {
                    cur.timescale = cc_rd_u32_be(mh + 12);
                    cur.duration_ts = (u64)cc_rd_u32_be(mh + 16);
                } else if (mh[0] == 1u && rd >= 32u) {
                    cur.timescale = cc_rd_u32_be(mh + 20);
                    cur.duration_ts = cc_rd_u64_be(mh + 24);
                }
            }
        } else if (tp == cc_fourcc('h', 'd', 'l', 'r') && pend - pstart >= 12u) {
            u8 hh[12];
            if (cc_fp_read_at(fp, pstart, hh, 12u) && f->type == cc_fourcc('m', 'd', 'i', 'a')) {
                cur_hdlr = cc_rd_u32_be(hh + 8);
            }
        } else if (tp == cc_fourcc('s', 't', 's', 'd') && cur_hdlr == cc_fourcc('s', 'o', 'u', 'n')) {
            cc_mp4_parse_stsd_audio(fp, NULL, 0u, pstart, pend,
                                    &cur.codec_fourcc, &cur.sample_rate, &cur.channels,
                                    cur.esds, &cur.esds_len,
                                    &cur.opus_preskip, &cur.opus_gain);
        } else if (tp == cc_fourcc('s', 't', 't', 's') && pend - pstart >= 8u && cur_hdlr == cc_fourcc('s', 'o', 'u', 'n')) {
            u8 h[8];
            if (cc_fp_read_at(fp, pstart, h, 8u)) {
                u32 cnt = cc_rd_u32_be(h + 4);
                if (cnt > 0u && cnt <= 1000000u && (u64)cnt * 8u <= pend - pstart - 8u) {
                    CcMp4Stts *arr = (CcMp4Stts *)malloc((usize)cnt * sizeof(CcMp4Stts));
                    if (arr && cc_fp_read_at(fp, pstart + 8u, (u8 *)arr, (usize)cnt * 8u)) {
                        const u8 *raw = (const u8 *)arr;
                        for (u32 i = 0u; i < cnt; ++i) {
                            u32 c0 = cc_rd_u32_be(raw + (usize)i * 8u);
                            u32 d0 = cc_rd_u32_be(raw + (usize)i * 8u + 4u);
                            arr[i].count = c0;
                            arr[i].delta = d0;
                        }
                        free(cur.stts);
                        cur.stts = arr;
                        cur.stts_count = cnt;
                        arr = NULL;
                    }
                    free(arr);
                }
            }
        } else if (tp == cc_fourcc('s', 't', 's', 'c') && pend - pstart >= 8u && cur_hdlr == cc_fourcc('s', 'o', 'u', 'n')) {
            u8 h[8];
            if (cc_fp_read_at(fp, pstart, h, 8u)) {
                u32 cnt = cc_rd_u32_be(h + 4);
                if (cnt > 0u && cnt <= 1000000u && (u64)cnt * 12u <= pend - pstart - 8u) {
                    CcMp4Stsc *arr = (CcMp4Stsc *)malloc((usize)cnt * sizeof(CcMp4Stsc));
                    if (arr && cc_fp_read_at(fp, pstart + 8u, (u8 *)arr, (usize)cnt * 12u)) {
                        const u8 *raw = (const u8 *)arr;
                        for (u32 i = 0u; i < cnt; ++i) {
                            u32 fc = cc_rd_u32_be(raw + (usize)i * 12u);
                            u32 sp_c = cc_rd_u32_be(raw + (usize)i * 12u + 4u);
                            u32 ds = cc_rd_u32_be(raw + (usize)i * 12u + 8u);
                            arr[i].first_chunk = fc;
                            arr[i].spc         = sp_c;
                            arr[i].desc        = ds;
                        }
                        free(cur.stsc);
                        cur.stsc = arr;
                        cur.stsc_count = cnt;
                        arr = NULL;
                    }
                    free(arr);
                }
            }
        } else if (tp == cc_fourcc('s', 't', 's', 'z') && pend - pstart >= 12u && cur_hdlr == cc_fourcc('s', 'o', 'u', 'n')) {
            u8 h[12];
            if (cc_fp_read_at(fp, pstart, h, 12u)) {
                u32 def_sz = cc_rd_u32_be(h + 4);
                u32 cnt = cc_rd_u32_be(h + 8);
                cur.stsz_default = def_sz;
                if (def_sz > 0u && cnt <= 1000000u) {
                    cur.total_samples = cnt;
                } else if (def_sz == 0u && cnt > 0u && cnt <= 1000000u &&
                           (u64)cnt * 4u <= pend - pstart - 12u) {
                    u32 *arr = (u32 *)malloc((usize)cnt * sizeof(u32));
                    if (arr && cc_fp_read_at(fp, pstart + 12u, (u8 *)arr, (usize)cnt * 4u)) {
                        const u8 *raw = (const u8 *)arr;
                        for (u32 i = 0u; i < cnt; ++i) arr[i] = cc_rd_u32_be(raw + (usize)i * 4u);
                        free(cur.stsz);
                        cur.stsz = arr;
                        cur.stsz_count = cnt;
                        cur.total_samples = cnt;
                        arr = NULL;
                    }
                    free(arr);
                }
            }
        } else if ((tp == cc_fourcc('s', 't', 'c', 'o') || tp == cc_fourcc('c', 'o', '6', '4')) &&
                   pend - pstart >= 8u && cur_hdlr == cc_fourcc('s', 'o', 'u', 'n')) {
            u8 h[8];
            if (cc_fp_read_at(fp, pstart, h, 8u)) {
                u32 cnt = cc_rd_u32_be(h + 4);
                usize esz = (tp == cc_fourcc('c', 'o', '6', '4')) ? 8u : 4u;
                if (cnt > 0u && cnt <= 1000000u && (u64)cnt * (u64)esz <= pend - pstart - 8u) {
                    u64 *arr = (u64 *)malloc((usize)cnt * sizeof(u64));
                    if (arr && cc_fp_read_at(fp, pstart + 8u, (u8 *)arr, (usize)cnt * esz)) {
                        const u8 *raw = (const u8 *)arr;
                        if (esz == 8u) {
                            for (u32 i = 0u; i < cnt; ++i) arr[i] = cc_rd_u64_be(raw + (usize)i * 8u);
                        } else {
                            /* Expand 4-byte BE entries in-place from back to front (zero extra alloc). */
                            for (u32 i = cnt; i > 0u; --i) {
                                u32 idx = i - 1u;
                                arr[idx] = (u64)cc_rd_u32_be(raw + (usize)idx * 4u);
                            }
                        }
                        free(cur.stco);
                        cur.stco = arr;
                        cur.stco_count = cnt;
                        arr = NULL;
                    }
                    free(arr);
                }
            }
        }
    }
    cc_mp4_table_free(&cur);
    if (!have) return 0;
    return cc_mp4_seek_sample(out, 0u);
}
#endif /* !_WIN32 */

/* ============================================================================
 * WebM / Matroska Iterative EBML Probe & Cluster Reader
 * ============================================================================ */

static b32 cc_ebml_read_id(const u8 *p, usize len, u32 *out_id, usize *out_n) {
    if (!p || len < 1u) return 0;
    u8 b0 = p[0];
    if (b0 == 0u) return 0;
    usize n = 0u;
    u8 mask = 0x80u;
    for (usize i = 1u; i <= 4u; ++i) {
        if (b0 & mask) { n = i; break; }
        mask >>= 1;
    }
    if (n == 0u || n > len) return 0;
    u32 id = 0u;
    for (usize i = 0u; i < n; ++i) id = (id << 8) | (u32)p[i];
    *out_id = id;
    *out_n = n;
    return 1;
}

static b32 cc_ebml_read_vint(const u8 *p, usize len, u64 *out_val, usize *out_n, b32 *out_unknown) {
    if (!p || len < 1u) return 0;
    u8 b0 = p[0];
    if (b0 == 0u) return 0;
    usize n = 0u;
    u8 mask = 0x80u;
    for (usize i = 1u; i <= 8u; ++i) {
        if (b0 & mask) { n = i; break; }
        mask >>= 1;
    }
    if (n == 0u || n > len) return 0;
    u64 val = (u64)(b0 & (mask - 1u));
    u64 all_ones = (u64)(mask - 1u);
    for (usize i = 1u; i < n; ++i) {
        val = (val << 8) | (u64)p[i];
        all_ones = (all_ones << 8) | 0xFFu;
    }
    *out_val = val;
    *out_n = n;
    if (out_unknown) *out_unknown = (val == all_ones) ? 1 : 0;
    return 1;
}

static b32 cc_ebml_read_elem_hdr(FILE *fp, const u8 *buf, usize got, u64 pos, u64 limit,
                                 u32 *out_id, u64 *out_hsz, u64 *out_sz, b32 *out_unknown) {
    if (pos + 2u > limit) return 0;
    u8 tmp[12];
    usize avail = (limit - pos) > sizeof(tmp) ? sizeof(tmp) : (usize)(limit - pos);
    if (!cc_span_read(fp, buf, got, pos, tmp, avail)) return 0;
    u32 id = 0u;
    usize id_n = 0u;
    if (!cc_ebml_read_id(tmp, avail, &id, &id_n)) return 0;
    u64 sz = 0u;
    usize sz_n = 0u;
    b32 unk = 0;
    if (!cc_ebml_read_vint(tmp + id_n, avail - id_n, &sz, &sz_n, &unk)) return 0;
    *out_id = id;
    *out_hsz = (u64)(id_n + sz_n);
    *out_sz = sz;
    if (out_unknown) *out_unknown = unk;
    return 1;
}

static u64 cc_ebml_read_uint(const u8 *p, usize n) {
    u64 v = 0u;
    for (usize i = 0u; i < n && i < 8u; ++i) v = (v << 8) | (u64)p[i];
    return v;
}

static f64 cc_ebml_read_float(const u8 *p, usize n) {
    if (n == 4u) return (f64)cc_rd_f32_be(p);
    if (n == 8u) return cc_rd_f64_be(p);
    return 0.0;
}

static CcCodecId cc_mkv_codec_from_str(const char *s) {
    if (!s) return CC_CODEC_UNKNOWN;
    if (strcmp(s, "A_OPUS") == 0) return CC_CODEC_OPUS;
    if (strcmp(s, "A_VORBIS") == 0) return CC_CODEC_VORBIS;
    if (strncmp(s, "A_AAC", 5u) == 0) return CC_CODEC_AAC;
    if (strcmp(s, "A_FLAC") == 0) return CC_CODEC_FLAC;
    if (strcmp(s, "A_MPEG/L3") == 0) return CC_CODEC_MP3;
    if (strcmp(s, "A_PCM/INT/LIT") == 0) return CC_CODEC_PCM_INT_LE;
    if (strcmp(s, "A_PCM/FLOAT/IEEE") == 0) return CC_CODEC_PCM_FLOAT_LE;
    return CC_CODEC_UNKNOWN;
}

/* Split Xiph-laced Vorbis CodecPrivate into 3 packets (pointers into priv). */
static b32 cc_mkv_split_vorbis_private(const u8 *priv, usize priv_len,
                                       const u8 *out_pkt[3], usize out_len[3]) {
    if (!priv || priv_len < 6u || priv[0] != 2u) return 0;
    usize off = 1u;
    usize lens[2] = { 0u, 0u };
    for (int i = 0; i < 2; ++i) {
        usize sum = 0u;
        b32 done = 0;
        for (u32 iter = 0u; iter < 65536u; ++iter) {
            if (off >= priv_len) return 0;
            u8 b = priv[off++];
            if ((usize)b > priv_len - sum) return 0;
            sum += (usize)b;
            if (b < 255u) {
                done = 1;
                break;
            }
        }
        if (!done) return 0;
        lens[i] = sum;
    }
    if (lens[0] >= priv_len - off || lens[1] >= priv_len - off - lens[0]) return 0;
    out_pkt[0] = priv + off;
    out_len[0] = lens[0];
    off += lens[0];
    out_pkt[1] = priv + off;
    out_len[1] = lens[1];
    off += lens[1];
    out_pkt[2] = priv + off;
    out_len[2] = priv_len - off;
    return 1;
}

typedef struct {
    u64 pos;
    u64 end;
    u32 id;
    b32 unk;
} CcMkvFrame;

typedef struct {
    u64 time_ns;
    u64 cluster_off;
} CcMkvCue;

typedef struct {
    u64       seg_data_off;
    u64       seg_end;
    u64       ts_scale_ns;
    f64       duration_sec;
    u64       tags_off;
    u64       cues_off;
    u64       first_cluster_off;

    b32       have_audio;
    u64       audio_track_num;
    CcCodecId codec;
    u32       sample_rate;
    u32       channels;
    u32       bit_depth;
    u64       codec_delay_ns;
    u8       *codec_priv;
    usize     codec_priv_len;

    CcMkvCue *cues;
    u32       cue_count;
} CcMkvInfo;

static void cc_mkv_info_free(CcMkvInfo *mi) {
    if (!mi) return;
    free(mi->codec_priv);
    free(mi->cues);
    memset(mi, 0, sizeof(*mi));
}

static void cc_mkv_parse_tags_at(FILE *fp, const u8 *buf, usize got, u64 start, u64 limit,
                                 MediaCodecTags *out_tags) {
    if (!out_tags) return;
    u32 id = 0u;
    u64 hsz = 0u, sz = 0u;
    b32 unk = 0;
    if (!cc_ebml_read_elem_hdr(fp, buf, got, start, limit, &id, &hsz, &sz, &unk)) return;
    if (id != 0x1254C367u) return;
    u64 tags_end = (!unk && start + hsz + sz <= limit) ? (start + hsz + sz) : limit;

    CcMkvFrame stack[8];
    int sp = 0;
    stack[0].pos = start + hsz;
    stack[0].end = tags_end;
    stack[0].id = 0x1254C367u;
    stack[0].unk = unk;

    char tag_name[64] = "";
    char tag_val[MEDIA_CODEC_TAG_STR_MAX] = "";
    char album_artist[MEDIA_CODEC_TAG_STR_MAX] = "";
    int iters = 0;

    while (sp >= 0 && iters++ < 2048) {
        CcMkvFrame *f = &stack[sp];
        if (f->pos + 2u > f->end) {
            if (f->id == 0x67C8u && tag_name[0] && tag_val[0]) {
                ctag_apply_kv(out_tags, tag_name, tag_val, album_artist, sizeof(album_artist));
            }
            sp--;
            continue;
        }
        u32 cid = 0u;
        u64 chsz = 0u, csz = 0u;
        b32 cunk = 0;
        if (!cc_ebml_read_elem_hdr(fp, buf, got, f->pos, f->end, &cid, &chsz, &csz, &cunk)) {
            sp--;
            continue;
        }
        u64 pstart = f->pos + chsz;
        u64 pend = (!cunk && csz <= f->end - pstart) ? (pstart + csz) : f->end;
        f->pos = pend;

        if (cid == 0x7373u || cid == 0x67C8u) {
            if (cid == 0x67C8u) {
                tag_name[0] = '\0';
                tag_val[0] = '\0';
            }
            if (sp + 1 < 8) {
                stack[++sp].pos = pstart;
                stack[sp].end = pend;
                stack[sp].id = cid;
                stack[sp].unk = cunk;
            }
        } else if (cid == 0x45A3u && f->id == 0x67C8u) {
            usize rd = (pend - pstart) > 63u ? 63u : (usize)(pend - pstart);
            u8 raw[64];
            if (rd > 0u && cc_span_read(fp, buf, got, pstart, raw, rd)) {
                ctag_sanitize_utf8(raw, rd, tag_name, sizeof(tag_name));
            }
        } else if (cid == 0x4487u && f->id == 0x67C8u) {
            usize rd = (pend - pstart) > 383u ? 383u : (usize)(pend - pstart);
            u8 raw[384];
            if (rd > 0u && cc_span_read(fp, buf, got, pstart, raw, rd)) {
                ctag_sanitize_utf8(raw, rd, tag_val, sizeof(tag_val));
            }
        }
    }
    ctag_finalize_album_artist(out_tags, album_artist);
}

static void cc_mkv_parse_cues_at(FILE *fp, u64 start, u64 limit, CcMkvInfo *mi) {
    u32 id = 0u;
    u64 hsz = 0u, sz = 0u;
    b32 unk = 0;
    if (!cc_ebml_read_elem_hdr(fp, NULL, 0u, start, limit, &id, &hsz, &sz, &unk)) return;
    if (id != 0x1C53BB6Bu) return;
    u64 cues_end = (!unk && start + hsz + sz <= limit) ? (start + hsz + sz) : limit;

    u32 cap = 64u;
    CcMkvCue *arr = (CcMkvCue *)malloc((usize)cap * sizeof(CcMkvCue));
    if (!arr) return;
    u32 count = 0u;
    b32 have_audio_cues = 0;

    CcMkvFrame stack[6];
    int sp = 0;
    stack[0].pos = start + hsz;
    stack[0].end = cues_end;
    stack[0].id = 0x1C53BB6Bu;
    stack[0].unk = unk;

    u64 cue_time = 0u;
    u64 cue_track = 0u;
    u64 cue_pos = 0u;
    b32 have_time = 0, have_pos = 0;
    int iters = 0;

    while (sp >= 0 && iters++ < 32768) {
        CcMkvFrame *f = &stack[sp];
        if (f->pos + 2u > f->end) {
            if (f->id == 0xB7u && have_time && have_pos &&
                cue_pos < mi->seg_end - mi->seg_data_off) {
                b32 is_audio = (cue_track == mi->audio_track_num) ? 1 : 0;
                if (is_audio && !have_audio_cues) {
                    /* First audio-track cue seen: prefer audio cues over earlier video-track cues. */
                    count = 0u;
                    have_audio_cues = 1;
                }
                if ((is_audio || !have_audio_cues) && count < CC_MKV_MAX_CUES) {
                    u64 coff = mi->seg_data_off + cue_pos;
                    if (count == 0u || arr[count - 1u].cluster_off != coff) {
                        if (count == cap) {
                            u32 ncap = cap * 2u;
                            if (ncap > CC_MKV_MAX_CUES) ncap = CC_MKV_MAX_CUES;
                            CcMkvCue *narr = (CcMkvCue *)realloc(arr, (usize)ncap * sizeof(CcMkvCue));
                            if (narr) {
                                arr = narr;
                                cap = ncap;
                            }
                        }
                        if (count < cap) {
                            arr[count].time_ns = cue_time * mi->ts_scale_ns;
                            arr[count].cluster_off = coff;
                            count++;
                        }
                    }
                }
            }
            sp--;
            continue;
        }
        u32 cid = 0u;
        u64 chsz = 0u, csz = 0u;
        b32 cunk = 0;
        if (!cc_ebml_read_elem_hdr(fp, NULL, 0u, f->pos, f->end, &cid, &chsz, &csz, &cunk)) {
            sp--;
            continue;
        }
        u64 pstart = f->pos + chsz;
        u64 pend = (!cunk && csz <= f->end - pstart) ? (pstart + csz) : f->end;
        f->pos = pend;

        if (cid == 0xBBu || cid == 0xB7u) {
            if (cid == 0xBBu) { have_time = 0; cue_time = 0u; }
            if (cid == 0xB7u) { have_pos = 0; cue_track = 0u; cue_pos = 0u; }
            if (sp + 1 < 6) {
                stack[++sp].pos = pstart;
                stack[sp].end = pend;
                stack[sp].id = cid;
                stack[sp].unk = cunk;
            }
        } else if (cid == 0xB3u && pend - pstart <= 8u) {
            u8 raw[8];
            if (cc_fp_read_at(fp, pstart, raw, (usize)(pend - pstart))) {
                cue_time = cc_ebml_read_uint(raw, (usize)(pend - pstart));
                have_time = 1;
            }
        } else if (cid == 0xF7u && pend - pstart <= 8u) {
            u8 raw[8];
            if (cc_fp_read_at(fp, pstart, raw, (usize)(pend - pstart))) {
                cue_track = cc_ebml_read_uint(raw, (usize)(pend - pstart));
            }
        } else if (cid == 0xF1u && pend - pstart <= 8u) {
            u8 raw[8];
            if (cc_fp_read_at(fp, pstart, raw, (usize)(pend - pstart))) {
                cue_pos = cc_ebml_read_uint(raw, (usize)(pend - pstart));
                have_pos = 1;
            }
        }
    }
    if (count > 0u) {
        free(mi->cues);
        mi->cues = arr;
        mi->cue_count = count;
    } else {
        free(arr);
    }
}

static b32 cc_mkv_parse_header(FILE *fp, const u8 *buf, usize got, u64 file_size,
                               CcMkvInfo *mi, MediaCodecTags *out_tags, b32 keep_priv) {
    memset(mi, 0, sizeof(*mi));
    mi->ts_scale_ns = 1000000u; /* default 1ms */
    u64 limit = file_size > 0u ? file_size : (u64)got;
    if (limit < 12u) return 0;

    u32 id0 = 0u;
    u64 hsz0 = 0u, sz0 = 0u;
    b32 unk0 = 0;
    if (!cc_ebml_read_elem_hdr(fp, buf, got, 0u, limit, &id0, &hsz0, &sz0, &unk0) ||
        id0 != 0x1A45DFA3u || unk0 || sz0 > limit - hsz0) {
        return 0;
    }
    u64 seg_pos = hsz0 + sz0;
    if (seg_pos + 4u > limit) return 0;

    u32 sid = 0u;
    u64 shsz = 0u, ssz = 0u;
    b32 sunk = 0;
    if (!cc_ebml_read_elem_hdr(fp, buf, got, seg_pos, limit, &sid, &shsz, &ssz, &sunk) || sid != 0x18538067u) {
        return 0;
    }
    mi->seg_data_off = seg_pos + shsz;
    mi->seg_end = (!sunk && ssz <= limit - mi->seg_data_off) ? (mi->seg_data_off + ssz) : limit;

    f64 raw_dur = 0.0;
    b32 have_tags_inline = 0;

    /* Per-track scratch */
    u64 trk_num = 0u, trk_type = 0u, trk_delay = 0u;
    CcCodecId trk_codec = CC_CODEC_UNKNOWN;
    u32 trk_sr = 8000u, trk_ch = 1u, trk_bits = 16u;
    u8 *trk_priv = NULL;
    usize trk_priv_len = 0u;

    /* SeekHead scratch */
    u64 seek_id = 0u, seek_pos = 0u;

    CcMkvFrame stack[CC_MKV_MAX_DEPTH];
    int sp = 0;
    stack[0].pos = mi->seg_data_off;
    stack[0].end = mi->seg_end;
    stack[0].id = 0x18538067u;
    stack[0].unk = sunk;

    int iters = 0;
    while (sp >= 0 && iters++ < CC_MKV_MAX_ELEMS) {
        CcMkvFrame *f = &stack[sp];
        if (f->pos + 2u > f->end) {
            if (f->id == 0xAEu) {
                if (trk_type == 2u && !mi->have_audio && trk_num > 0u) {
                    mi->have_audio = 1;
                    mi->audio_track_num = trk_num;
                    mi->codec = trk_codec;
                    mi->sample_rate = (trk_sr > 0u) ? trk_sr : 48000u;
                    mi->channels = (trk_ch > 0u) ? trk_ch : 2u;
                    mi->bit_depth = trk_bits;
                    mi->codec_delay_ns = trk_delay;
                    if (trk_priv && trk_priv_len > 0u) {
                        if (out_tags && trk_codec == CC_CODEC_VORBIS) {
                            const u8 *vp[3];
                            usize vl[3];
                            if (cc_mkv_split_vorbis_private(trk_priv, trk_priv_len, vp, vl)) {
                                if (vl[1] > 15u && memcmp(vp[1], "\x03vorbis", 7u) == 0) {
                                    cc_parse_vorbis_comments(vp[1] + 7u, vl[1] - 7u, out_tags);
                                }
                            }
                        }
                        if (keep_priv) {
                            mi->codec_priv = trk_priv;
                            mi->codec_priv_len = trk_priv_len;
                            trk_priv = NULL;
                            trk_priv_len = 0u;
                        }
                    }
                }
                free(trk_priv);
                trk_priv = NULL;
                trk_priv_len = 0u;
            } else if (f->id == 0x4DBBu && seek_id > 0u && seek_pos < mi->seg_end - mi->seg_data_off) {
                if (seek_id == 0x1254C367u) mi->tags_off = mi->seg_data_off + seek_pos;
                else if (seek_id == 0x1C53BB6Bu) mi->cues_off = mi->seg_data_off + seek_pos;
            }
            sp--;
            continue;
        }
        u32 cid = 0u;
        u64 chsz = 0u, csz = 0u;
        b32 cunk = 0;
        if (!cc_ebml_read_elem_hdr(fp, buf, got, f->pos, f->end, &cid, &chsz, &csz, &cunk)) {
            sp--;
            continue;
        }
        u64 elem_off = f->pos;
        u64 pstart = f->pos + chsz;
        u64 pend = (!cunk && csz <= f->end - pstart) ? (pstart + csz) : f->end;
        f->pos = pend;

        /* Stop scanning Segment once we hit the first Cluster! */
        if (cid == 0x1F43B675u && sp == 0) {
            mi->first_cluster_off = elem_off;
            break;
        }
        if (cid == 0x1254C367u && sp == 0) {
            if (out_tags) {
                cc_mkv_parse_tags_at(fp, buf, got, elem_off, mi->seg_end, out_tags);
                have_tags_inline = 1;
            }
            continue;
        }
        if (cid == 0x1C53BB6Bu && sp == 0) {
            mi->cues_off = elem_off;
            continue;
        }
        if (cid == 0x114D9B74u || cid == 0x4DBBu ||
            cid == 0x1549A966u || cid == 0x1654AE6Bu ||
            cid == 0xAEu || cid == 0xE1u) {
            if (cid == 0x4DBBu) { seek_id = 0u; seek_pos = 0u; }
            if (cid == 0xAEu) {
                trk_num = 0u; trk_type = 0u; trk_delay = 0u;
                trk_codec = CC_CODEC_UNKNOWN;
                trk_sr = 8000u; trk_ch = 1u; trk_bits = 16u;
                free(trk_priv);
                trk_priv = NULL;
                trk_priv_len = 0u;
            }
            if (sp + 1 < CC_MKV_MAX_DEPTH) {
                stack[++sp].pos = pstart;
                stack[sp].end = pend;
                stack[sp].id = cid;
                stack[sp].unk = cunk;
            }
            continue;
        }

        u64 plen = pend - pstart;
        if (f->id == 0x4DBBu) {
            if (cid == 0x53ABu && plen <= 4u) {
                u8 r[4];
                if (cc_span_read(fp, buf, got, pstart, r, (usize)plen)) {
                    seek_id = cc_ebml_read_uint(r, (usize)plen);
                }
            } else if (cid == 0x53ACu && plen <= 8u) {
                u8 r[8];
                if (cc_span_read(fp, buf, got, pstart, r, (usize)plen)) {
                    seek_pos = cc_ebml_read_uint(r, (usize)plen);
                }
            }
        } else if (f->id == 0x1549A966u) {
            if (cid == 0x2AD7B1u && plen <= 8u) {
                u8 r[8];
                if (cc_span_read(fp, buf, got, pstart, r, (usize)plen)) {
                    u64 ts = cc_ebml_read_uint(r, (usize)plen);
                    if (ts > 0u) mi->ts_scale_ns = ts;
                }
            } else if (cid == 0x4489u && (plen == 4u || plen == 8u)) {
                u8 r[8];
                if (cc_span_read(fp, buf, got, pstart, r, (usize)plen)) {
                    raw_dur = cc_ebml_read_float(r, (usize)plen);
                }
            }
        } else if (f->id == 0xAEu) {
            if (cid == 0xD7u && plen <= 8u) {
                u8 r[8];
                if (cc_span_read(fp, buf, got, pstart, r, (usize)plen)) {
                    trk_num = cc_ebml_read_uint(r, (usize)plen);
                }
            } else if (cid == 0x83u && plen <= 8u) {
                u8 r[8];
                if (cc_span_read(fp, buf, got, pstart, r, (usize)plen)) {
                    trk_type = cc_ebml_read_uint(r, (usize)plen);
                }
            } else if (cid == 0x56AAu && plen <= 8u) {
                u8 r[8];
                if (cc_span_read(fp, buf, got, pstart, r, (usize)plen)) {
                    trk_delay = cc_ebml_read_uint(r, (usize)plen);
                }
            } else if (cid == 0x86u && plen > 0u && plen < 64u) {
                char cs[64];
                if (cc_span_read(fp, buf, got, pstart, (u8 *)cs, (usize)plen)) {
                    cs[plen] = '\0';
                    trk_codec = cc_mkv_codec_from_str(cs);
                }
            } else if (cid == 0x63A2u && plen > 0u && plen <= 65536u && (keep_priv || out_tags)) {
                free(trk_priv);
                trk_priv = (u8 *)malloc((usize)plen);
                if (trk_priv && cc_span_read(fp, buf, got, pstart, trk_priv, (usize)plen)) {
                    trk_priv_len = (usize)plen;
                } else {
                    free(trk_priv);
                    trk_priv = NULL;
                    trk_priv_len = 0u;
                }
            }
        } else if (f->id == 0xE1u) {
            if (cid == 0xB5u && (plen == 4u || plen == 8u)) {
                u8 r[8];
                if (cc_span_read(fp, buf, got, pstart, r, (usize)plen)) {
                    f64 sr = cc_ebml_read_float(r, (usize)plen);
                    if (sr > 0.0 && sr < 384000.0) trk_sr = (u32)(sr + 0.5);
                }
            } else if (cid == 0x9Fu && plen <= 8u) {
                u8 r[8];
                if (cc_span_read(fp, buf, got, pstart, r, (usize)plen)) {
                    u64 ch = cc_ebml_read_uint(r, (usize)plen);
                    if (ch > 0u && ch <= 16u) trk_ch = (u32)ch;
                }
            } else if (cid == 0x6264u && plen <= 8u) {
                u8 r[8];
                if (cc_span_read(fp, buf, got, pstart, r, (usize)plen)) {
                    u64 bd = cc_ebml_read_uint(r, (usize)plen);
                    if (bd > 0u && bd <= 64u) trk_bits = (u32)bd;
                }
            }
        }
    }
    free(trk_priv);

    if (raw_dur > 0.0) {
        mi->duration_sec = cc_sanitize_duration(raw_dur * ((f64)mi->ts_scale_ns * 1e-9));
    } else if (fp && mi->seg_end > mi->seg_data_off + 16u) {
        /* Fallback for streamed / MediaRecorder WebM files that omit Info.Duration:
         * scan the last 256 KiB of the Segment for the final Cluster Timestamp (0xE7). */
        u64 tail_win = 262144u;
        u64 tail_start = (mi->seg_end > mi->seg_data_off + tail_win)
            ? (mi->seg_end - tail_win) : mi->seg_data_off;
        usize tail_len = (usize)(mi->seg_end - tail_start);
        u8 *tbuf = (u8 *)malloc(tail_len);
        if (tbuf) {
            if (cc_fp_read_at(fp, tail_start, tbuf, tail_len)) {
                u64 last_cluster = 0u;
                for (usize i = tail_len >= 4u ? tail_len - 4u : 0u; ; --i) {
                    if (tbuf[i] == 0x1Fu && tbuf[i + 1u] == 0x43u &&
                        tbuf[i + 2u] == 0xB6u && tbuf[i + 3u] == 0x75u) {
                        u32 cid = 0u;
                        u64 chsz = 0u, csz = 0u;
                        b32 cunk = 0;
                        if (cc_ebml_read_elem_hdr(NULL, tbuf, tail_len, (u64)i, (u64)tail_len,
                                                  &cid, &chsz, &csz, &cunk) && cid == 0x1F43B675u) {
                            last_cluster = (u64)i + chsz;
                            break;
                        }
                    }
                    if (i == 0u) break;
                }
                if (last_cluster > 0u && last_cluster < (u64)tail_len) {
                    u64 pos = last_cluster;
                    u64 cl_ts = 0u;
                    b32 got_ts = 0;
                    i64 max_rel = 0;
                    for (int k = 0; k < 2048 && pos + 2u <= (u64)tail_len; ++k) {
                        u32 eid = 0u;
                        u64 ehsz = 0u, esz = 0u;
                        b32 eunk = 0;
                        if (!cc_ebml_read_elem_hdr(NULL, tbuf, tail_len, pos, (u64)tail_len,
                                                   &eid, &ehsz, &esz, &eunk)) break;
                        u64 ps = pos + ehsz;
                        u64 pe = (!eunk && esz <= (u64)tail_len - ps) ? (ps + esz) : (u64)tail_len;
                        if (eid == 0xE7u && pe - ps <= 8u) {
                            cl_ts = cc_ebml_read_uint(tbuf + ps, (usize)(pe - ps));
                            got_ts = 1;
                        } else if ((eid == 0xA3u || eid == 0xA1u) && pe - ps >= 4u) {
                            u64 btrk = 0u;
                            usize bn = 0u;
                            if (cc_ebml_read_vint(tbuf + ps, (usize)(pe - ps), &btrk, &bn, NULL) &&
                                ps + bn + 2u <= pe) {
                                i16 rts = (i16)cc_rd_u16_be(tbuf + ps + bn);
                                if ((i64)rts > max_rel) max_rel = (i64)rts;
                            }
                        } else if (eid == 0x1F43B675u || eid == 0x1C53BB6Bu || eid == 0x1254C367u) {
                            break;
                        }
                        if (pe <= pos) break;
                        pos = pe;
                    }
                    if (got_ts) {
                        i64 total_ts = (i64)cl_ts + max_rel;
                        if (total_ts > 0) {
                            mi->duration_sec = cc_sanitize_duration((f64)total_ts * ((f64)mi->ts_scale_ns * 1e-9));
                        }
                    }
                }
            }
            free(tbuf);
        }
    }
    if (out_tags && !have_tags_inline && mi->tags_off > 0u && mi->tags_off < mi->seg_end && fp) {
        cc_mkv_parse_tags_at(fp, buf, got, mi->tags_off, mi->seg_end, out_tags);
    }
    return mi->have_audio ? 1 : (mi->duration_sec > 0.0 ? 1 : 0);
}

static b32 cc_probe_webm(FILE *fp, const u8 *buf, usize got, u64 file_size,
                         f32 *out_dur, u32 *out_sr, MediaCodecTags *out_tags) {
    CcMkvInfo mi;
    b32 ok = cc_mkv_parse_header(fp, buf, got, file_size, &mi, out_tags, 0);
    if (ok) {
        if (out_dur) *out_dur = mi.duration_sec > 0.0 ? (f32)mi.duration_sec : 0.0f;
        if (out_sr) *out_sr = (mi.sample_rate > 0u) ? mi.sample_rate : CC_OUT_RATE;
    }
    cc_mkv_info_free(&mi);
    return ok;
}

/* ============================================================================
 * ContainerDecoder Definition
 * ============================================================================ */

struct ContainerDecoder {
    CcDecKind kind;
    CcCodecId codec;
    u8        fmt;
    FILE     *fp;
    u64       file_size;

    u32       src_rate;
    u32       src_channels;
    f32       duration_sec;
    u64       out_frames_delivered;
    f64       seek_base_sec;
    b32       eof;

    /* Linear resampler buffer (interleaved stereo float32 at src_rate) */
    f32       src_buf[CC_SRC_BUF_FRAMES * 2];
    i32       src_len;
    f64       src_cursor;
    f32       last_l;
    f32       last_r;

    /* Opus handle (used by Ogg Opus, MKV A_OPUS, MP4 Opus) */
    OpusDecoderHandle *opus;
#ifdef FASTC_HAS_BUILTIN_OPUS
    OpusMSDecoder *opus_ms;
    f32       *opus_ms_buf;
#endif
    u16       opus_preskip;
    f32       opus_gain_lin;
    i64       opus_skip_samples;

    /* Ogg Opus reader state */
    u32       ogg_serial;
    u64       ogg_data_start;
    u64       ogg_cur_off;
    i64       ogg_total_granules;
    i64       ogg_cur_granule;
    u64       ogg_decoded_from_start;
    CcOggPage *ogg_pg;
    u32       ogg_seg_idx;
    u32       ogg_body_off;
    b32       ogg_drop_continued;
    u8       *pkt_buf;
    usize     pkt_len;

    /* MKV/WebM reader state */
    CcMkvInfo mkv;
    u64       mkv_cur_off;
    u64       mkv_cluster_end;
    u64       mkv_cluster_ts;
    u64       mkv_seek_target_ns;
    u64       mkv_blk_group_end;
    u8       *mkv_blk_buf;
    usize     mkv_blk_len;
    u32       mkv_frame_count;
    u32       mkv_frame_idx;
    usize     mkv_frame_offs[CC_MKV_MAX_LACE];
    usize     mkv_frame_lens[CC_MKV_MAX_LACE];
    b32       mkv_in_cluster;

    /* Private pushdata stb_vorbis state (for WebM/MKV A_VORBIS) */
    stb_vorbis *vorbis;
    u32       vorbis_serial;
    u32       vorbis_pageno;
    i64       vorbis_granule;
    b32       vorbis_need_resync;
    u8       *vorbis_page_buf;

    /* MP4 POSIX reader state */
#ifndef _WIN32
    CcMp4Table mp4;
    CcFaadHandle faad;
    b32       faad_init;
#endif

#ifdef _WIN32
    /* Windows Media Foundation state */
    IMFSourceReader *mf_reader;
    b32       mf_com_init;
    b32       mf_started;
    u32       mf_ch;
    u32       mf_sr;
#endif

#ifndef _WIN32
    /* POSIX ffmpeg fallback state */
    pid_t     ff_pid;
    int       ff_fd;
    char      path_copy[4096];
#endif
};

/* ============================================================================
 * Audio Conversion & Linear Resampling Helpers
 * ============================================================================ */

static void cc_mix_interleaved_to_stereo(const f32 *in, i32 frames, u32 ch, f32 *out) {
    if (frames <= 0) return;
    if (ch == 2u) {
        memcpy(out, in, (usize)frames * 2u * sizeof(f32));
    } else if (ch == 1u) {
        for (i32 i = 0; i < frames; ++i) {
            f32 s = in[i];
            out[i * 2] = s;
            out[i * 2 + 1] = s;
        }
    } else {
        for (i32 i = 0; i < frames; ++i) {
            out[i * 2] = in[(usize)i * (usize)ch];
            out[i * 2 + 1] = in[(usize)i * (usize)ch + 1u];
        }
    }
}

static void cc_mix_planar_to_stereo(f32 **in, i32 frames, u32 ch, f32 *out) {
    if (frames <= 0) return;
    if (ch == 1u) {
        const f32 *c0 = in[0];
        for (i32 i = 0; i < frames; ++i) {
            out[i * 2] = c0[i];
            out[i * 2 + 1] = c0[i];
        }
    } else {
        const f32 *c0 = in[0];
        const f32 *c1 = in[1];
        for (i32 i = 0; i < frames; ++i) {
            out[i * 2] = c0[i];
            out[i * 2 + 1] = c1[i];
        }
    }
}

static void cc_apply_gain(f32 *stereo, i32 frames, f32 gain) {
    if (gain == 1.0f || frames <= 0) return;
    for (i32 i = 0; i < frames * 2; ++i) stereo[i] *= gain;
}

static void cc_reset_resampler(ContainerDecoder *d) {
    d->src_len = 0;
    d->src_cursor = 0.0;
    d->last_l = 0.0f;
    d->last_r = 0.0f;
}

/* ============================================================================
 * Ogg Opus Streaming Implementation
 * ============================================================================ */

static b32 cc_ogg_next_packet(ContainerDecoder *d, const u8 **out_pkt, usize *out_len) {
    if (!d->ogg_pg || !d->pkt_buf) return 0;
    d->pkt_len = 0u;
    int guard = 0;
    while (guard++ < 4096) {
        while (d->ogg_seg_idx < (u32)d->ogg_pg->nseg) {
            u8 sl = d->ogg_pg->lace[d->ogg_seg_idx++];
            if (d->ogg_body_off + (u32)sl > d->ogg_pg->body_len) {
                d->ogg_seg_idx = d->ogg_pg->nseg;
                break;
            }
            if (d->pkt_len + (usize)sl <= CC_OGG_MAX_PKT_SIZE) {
                memcpy(d->pkt_buf + d->pkt_len, d->ogg_pg->body + d->ogg_body_off, sl);
                d->pkt_len += (usize)sl;
            }
            d->ogg_body_off += (u32)sl;
            if (sl < 255u) {
                *out_pkt = d->pkt_buf;
                *out_len = d->pkt_len;
                return 1;
            }
        }
        /* Read next page matching serialno */
        b32 found = 0;
        for (int ptry = 0; ptry < 64; ++ptry) {
            if (!cc_ogg_read_page_at(d->fp, d->ogg_cur_off, d->file_size, d->ogg_pg)) {
                if (!cc_ogg_find_next_page(d->fp, d->ogg_cur_off, d->file_size,
                                           65536u, 1, d->ogg_serial, d->ogg_pg)) {
                    return 0;
                }
            }
            d->ogg_cur_off = d->ogg_pg->next_off;
            if (d->ogg_pg->serial == d->ogg_serial) {
                d->ogg_cur_granule = d->ogg_pg->granule;
                d->ogg_seg_idx = 0u;
                d->ogg_body_off = 0u;
                /* Right after a mid-stream seek, discard any leading packet fragment continued
                 * from the page before our seek point so Opus never decodes a truncated packet. */
                if (d->ogg_drop_continued) {
                    d->ogg_drop_continued = 0;
                    if ((d->ogg_pg->header_type & 0x01u) != 0u) {
                        while (d->ogg_seg_idx < (u32)d->ogg_pg->nseg) {
                            u8 sl = d->ogg_pg->lace[d->ogg_seg_idx++];
                            d->ogg_body_off += (u32)sl;
                            if (sl < 255u) break;
                        }
                    }
                }
                found = 1;
                break;
            }
        }
        if (!found) return 0;
    }
    return 0;
}

static void cc_mix_opus_to_stereo(const f32 *in, i32 frames, u32 ch, f32 *out) {
    if (frames <= 0) return;
    if (ch <= 2u) {
        cc_mix_interleaved_to_stereo(in, frames, ch, out);
        return;
    }
    /* RFC 7845 / Vorbis channel mapping family 1 downmix to stereo. */
    for (i32 i = 0; i < frames; ++i) {
        const f32 *s = in + (usize)i * (usize)ch;
        f32 l = 0.0f;
        f32 r = 0.0f;
        if (ch == 3u) {
            l = s[0] + 0.70710678f * s[1];
            r = s[2] + 0.70710678f * s[1];
        } else if (ch == 4u) {
            l = s[0] + 0.70710678f * s[2];
            r = s[1] + 0.70710678f * s[3];
        } else if (ch == 5u || ch == 6u) {
            l = s[0] + 0.70710678f * s[1] + 0.70710678f * s[3];
            r = s[2] + 0.70710678f * s[1] + 0.70710678f * s[4];
        } else if (ch == 7u) {
            l = s[0] + 0.70710678f * s[1] + 0.70710678f * s[3] + 0.5f * s[5];
            r = s[2] + 0.70710678f * s[1] + 0.70710678f * s[4] + 0.5f * s[5];
        } else {
            l = s[0] + 0.70710678f * s[1] + 0.70710678f * s[3] + 0.5f * s[5];
            r = s[2] + 0.70710678f * s[1] + 0.70710678f * s[4] + 0.5f * s[6];
        }
        out[i * 2] = l * 0.70710678f;
        out[i * 2 + 1] = r * 0.70710678f;
    }
}

static i32 cc_opus_decode_pkt(ContainerDecoder *d, const u8 *pkt, usize plen,
                              f32 *stereo_tmp, f32 **out_pcm) {
#ifdef FASTC_HAS_BUILTIN_OPUS
    if (d->opus_ms && d->opus_ms_buf) {
        *out_pcm = d->opus_ms_buf;
        return (i32)opus_multistream_decode_float(d->opus_ms, pkt, (opus_int32)plen,
                                                  d->opus_ms_buf, CC_OPUS_MAX_SAMPLES, 0);
    }
#endif
    *out_pcm = stereo_tmp;
    return g_cc_opus.decode_float(d->opus, pkt, (i32)plen, stereo_tmp, CC_OPUS_MAX_SAMPLES, 0);
}

static void cc_opus_reset_dec(ContainerDecoder *d) {
#ifdef FASTC_HAS_BUILTIN_OPUS
    if (d->opus_ms) {
        opus_multistream_decoder_ctl(d->opus_ms, OPUS_RESET_STATE);
        return;
    }
#endif
    if (d->opus) g_cc_opus.ctl(d->opus, CC_OPUS_RESET_STATE);
}

static i32 cc_ogg_opus_fill(ContainerDecoder *d) {
#ifdef FASTC_HAS_BUILTIN_OPUS
    if ((!d->opus && !d->opus_ms) || d->eof) return 0;
#else
    if (!d->opus || d->eof) return 0;
#endif
    f32 tmp[CC_OPUS_MAX_SAMPLES * 2];
    for (int tries = 0; tries < 256; ++tries) {
        const u8 *pkt = NULL;
        usize plen = 0u;
        if (!cc_ogg_next_packet(d, &pkt, &plen)) {
            d->eof = 1;
            return 0;
        }
        if (plen == 0u) continue;
        if (plen >= 8u && memcmp(pkt, "OpusTags", 8u) == 0) continue;
        f32 *pcm = tmp;
        i32 dec_n = cc_opus_decode_pkt(d, pkt, plen, tmp, &pcm);
        if (dec_n <= 0) continue;

        i32 start = 0;
        if (d->opus_skip_samples > 0) {
            if (d->opus_skip_samples >= (i64)dec_n) {
                d->opus_skip_samples -= (i64)dec_n;
                continue;
            }
            start = (i32)d->opus_skip_samples;
            d->opus_skip_samples = 0;
        }
        i32 avail = dec_n - start;
        if (avail <= 0) continue;
        if (avail > CC_SRC_BUF_FRAMES) avail = CC_SRC_BUF_FRAMES;
        u32 ch = d->src_channels > 0u ? d->src_channels : 2u;
        cc_mix_opus_to_stereo(pcm + (usize)start * (usize)ch, avail, ch, d->src_buf);
        cc_apply_gain(d->src_buf, avail, d->opus_gain_lin);
        d->src_len = avail;
        d->src_cursor = 0.0;
        return avail;
    }
    return 0;
}

static b32 cc_ogg_opus_seek(ContainerDecoder *d, f32 pos_sec) {
    if (!isfinite(pos_sec) || pos_sec < 0.0f) pos_sec = 0.0f;
    if (d->duration_sec > 0.0f && pos_sec > d->duration_sec) pos_sec = d->duration_sec;

    i64 target_gran = (i64)d->opus_preskip + (i64)((f64)pos_sec * 48000.0 + 0.5);
    i64 preroll_gran = target_gran - 3840; /* 80ms RFC 7845 pre-roll */
    if (preroll_gran < (i64)d->opus_preskip) preroll_gran = 0;

    u64 seek_off = d->ogg_data_start;
    u64 seek_next_off = d->ogg_data_start;
    i64 seek_gran = 0;

    if (preroll_gran > 0 && d->ogg_total_granules > 0) {
        /* Iterative binary search over byte range (max 18 steps). */
        u64 lo = d->ogg_data_start;
        u64 hi = d->file_size;
        CcOggPage *pg = d->ogg_pg;
        for (int it = 0; it < 18 && lo + 1024u < hi; ++it) {
            u64 mid = lo + (hi - lo) / 2u;
            if (!cc_ogg_find_next_page(d->fp, mid, hi, 65536u, 1, d->ogg_serial, pg)) {
                hi = mid;
                continue;
            }
            if (pg->granule >= 0 && pg->granule <= preroll_gran) {
                seek_off = pg->page_off;
                seek_next_off = pg->next_off;
                seek_gran = pg->granule;
                lo = pg->next_off;
            } else {
                hi = mid;
            }
        }
    }

    /* pg->granule is the granule position at the END of page pg, so audio starting at seek_gran
     * begins on seek_next_off (or at ogg_data_start when seeking near the start). */
    u64 start_off = (seek_off > d->ogg_data_start && seek_next_off < d->file_size)
        ? seek_next_off : d->ogg_data_start;
    d->ogg_cur_off = start_off;
    d->ogg_cur_granule = (start_off == d->ogg_data_start) ? 0 : seek_gran;
    d->ogg_pg->nseg = 0u;
    d->ogg_seg_idx = 0u;
    d->ogg_body_off = 0u;
    d->ogg_drop_continued = (start_off > d->ogg_data_start) ? 1 : 0;
    cc_opus_reset_dec(d);

    if (start_off == d->ogg_data_start) {
        d->opus_skip_samples = target_gran;
    } else if (target_gran > seek_gran) {
        d->opus_skip_samples = target_gran - seek_gran;
    } else {
        d->opus_skip_samples = 0;
    }
    d->eof = 0;
    cc_reset_resampler(d);
    d->seek_base_sec = (f64)pos_sec;
    d->out_frames_delivered = 0u;
    return 1;
}

static b32 cc_ogg_opus_open(ContainerDecoder *d, const char *path) {
    if (!cc_load_opus()) return 0;
    FILE *fp = cc_fopen_rb(path);
    if (!fp) return 0;
    u64 fsz = 0u;
    if (!cc_fp_file_size(fp, &fsz)) {
        fclose(fp);
        return 0;
    }
    CcOggPage *pg = (CcOggPage *)malloc(sizeof(CcOggPage));
    u8 *pkt = (u8 *)malloc(CC_OGG_MAX_PKT_SIZE);
    if (!pg || !pkt) {
        free(pg);
        free(pkt);
        fclose(fp);
        return 0;
    }
    if (!cc_ogg_read_page_at(fp, 0u, fsz, pg)) {
        if (!cc_ogg_find_next_page(fp, 0u, fsz, 65536u, 0, 0u, pg)) {
            free(pg);
            free(pkt);
            fclose(fp);
            return 0;
        }
    }
    u8 ch = 0u;
    u16 pre_skip = 0u;
    u32 in_sr = 0u;
    i16 gain_q8 = 0;
    if (!cc_parse_opus_head(pg->body, pg->body_len, &ch, &pre_skip, &in_sr, &gain_q8)) {
        free(pg);
        free(pkt);
        fclose(fp);
        return 0;
    }
    u8 mapping_family = pg->body[18];
    u8 ms_streams = 0u;
    u8 ms_coupled = 0u;
    u8 ms_mapping[8];
    memset(ms_mapping, 0, sizeof(ms_mapping));
    if (ch > 2u) {
#ifdef FASTC_HAS_BUILTIN_OPUS
        if (ch > 8u || mapping_family == 0u || pg->body_len < 21u + (u32)ch) {
            free(pg);
            free(pkt);
            fclose(fp);
            return 0;
        }
        ms_streams = pg->body[19];
        ms_coupled = pg->body[20];
        memcpy(ms_mapping, pg->body + 21, ch);
#else
        free(pg);
        free(pkt);
        fclose(fp);
        return 0;
#endif
    }
    u32 serial = pg->serial;
    u64 data_start = pg->next_off;

    /* Skip OpusTags packet (which may span hundreds of pages when cover art is embedded)
     * to find the exact start of audio packets. If audio packets share the final OpusTags
     * page, preserve that page and start at the segment immediately following OpusTags. */
    u64 cur = pg->next_off;
    b32 skipped_tags = 0;
    b32 resume_mid_page = 0;
    u32 resume_seg_idx = 0u;
    u32 resume_body_off = 0u;
    for (int i = 0; i < 4096 && !skipped_tags; ++i) {
        if (!cc_ogg_read_page_at(fp, cur, fsz, pg)) break;
        cur = pg->next_off;
        if (pg->serial != serial) continue;
        u32 boff = 0u;
        for (u32 si = 0u; si < (u32)pg->nseg; ++si) {
            u8 sl = pg->lace[si];
            boff += (u32)sl;
            if (sl < 255u) {
                skipped_tags = 1;
                if (si + 1u < (u32)pg->nseg && boff <= pg->body_len) {
                    data_start = pg->page_off;
                    resume_mid_page = 1;
                    resume_seg_idx = si + 1u;
                    resume_body_off = boff;
                } else {
                    data_start = pg->next_off;
                }
                break;
            }
        }
    }

    i32 oerr = 0;
    OpusDecoderHandle *opus = NULL;
#ifdef FASTC_HAS_BUILTIN_OPUS
    OpusMSDecoder *opus_ms = NULL;
    f32 *opus_ms_buf = NULL;
    if (ch > 2u) {
        int merr = 0;
        opus_ms = opus_multistream_decoder_create(CC_OUT_RATE, (int)ch,
                                                  (int)ms_streams, (int)ms_coupled,
                                                  ms_mapping, &merr);
        if (!opus_ms || merr != OPUS_OK) {
            if (opus_ms) opus_multistream_decoder_destroy(opus_ms);
            free(pg);
            free(pkt);
            fclose(fp);
            return 0;
        }
        opus_ms_buf = (f32 *)malloc((usize)CC_OPUS_MAX_SAMPLES * (usize)ch * sizeof(f32));
        if (!opus_ms_buf) {
            opus_multistream_decoder_destroy(opus_ms);
            free(pg);
            free(pkt);
            fclose(fp);
            return 0;
        }
    } else
#endif
    {
        opus = g_cc_opus.create(CC_OUT_RATE, (i32)ch, &oerr);
        if (!opus || oerr != 0) {
            if (opus) g_cc_opus.destroy(opus);
            free(pg);
            free(pkt);
            fclose(fp);
            return 0;
        }
    }

    i64 last_g = cc_ogg_find_last_granule(fp, fsz, serial);
    d->kind = CC_DEC_OGG_OPUS;
    d->codec = CC_CODEC_OPUS;
    d->fp = fp;
    d->file_size = fsz;
    d->src_rate = CC_OUT_RATE;
    d->src_channels = (u32)ch;
    d->opus = opus;
#ifdef FASTC_HAS_BUILTIN_OPUS
    d->opus_ms = opus_ms;
    d->opus_ms_buf = opus_ms_buf;
#endif
    d->opus_preskip = pre_skip;
    d->opus_gain_lin = cc_opus_gain_to_linear(gain_q8);
    d->opus_skip_samples = (i64)pre_skip;
    d->ogg_serial = serial;
    d->ogg_data_start = data_start;
    d->ogg_cur_off = resume_mid_page ? pg->next_off : data_start;
    d->ogg_total_granules = last_g;
    d->ogg_pg = pg;
    if (resume_mid_page) {
        d->ogg_seg_idx = resume_seg_idx;
        d->ogg_body_off = resume_body_off;
    } else {
        d->ogg_pg->nseg = 0u;
    }
    d->pkt_buf = pkt;
    d->duration_sec = (last_g > (i64)pre_skip) ? (f32)((f64)(last_g - (i64)pre_skip) / 48000.0) : 0.0f;
    return 1;
}

/* ============================================================================
 * WebM / Matroska Streaming Implementation (A_VORBIS, A_OPUS, A_PCM)
 * ============================================================================ */

static b32 cc_mkv_parse_block_lacing(const u8 *blk, usize len,
                                     u64 *out_track, i16 *out_rel_ts,
                                     u32 *out_fcount, usize *out_offs, usize *out_lens) {
    u64 trk = 0u;
    usize tn = 0u;
    if (!cc_ebml_read_vint(blk, len, &trk, &tn, NULL)) return 0;
    if (tn + 3u > len) return 0;
    i16 rel_ts = (i16)cc_rd_u16_be(blk + tn);
    u8 flags = blk[tn + 2u];
    u8 lacing = (flags >> 1) & 0x03u;
    usize p = tn + 3u;

    *out_track = trk;
    *out_rel_ts = rel_ts;

    if (lacing == 0u) {
        *out_fcount = 1u;
        out_offs[0] = p;
        out_lens[0] = len - p;
        return 1;
    }
    if (p >= len) return 0;
    u32 nframes = (u32)blk[p++] + 1u;
    if (nframes > CC_MKV_MAX_LACE) return 0;

    if (lacing == 1u) { /* Xiph lacing */
        usize sum = 0u;
        for (u32 i = 0u; i + 1u < nframes; ++i) {
            usize fsz = 0u;
            b32 done = 0;
            for (u32 iter = 0u; iter < 65536u; ++iter) {
                if (p >= len) return 0;
                u8 b = blk[p++];
                if ((usize)b > len - fsz) return 0;
                fsz += (usize)b;
                if (b < 255u) {
                    done = 1;
                    break;
                }
            }
            if (!done) return 0;
            out_lens[i] = fsz;
            if (fsz > len - sum) return 0;
            sum += fsz;
        }
        if (sum > len - p) return 0;
        out_lens[nframes - 1u] = len - p - sum;
    } else if (lacing == 2u) { /* Fixed-size lacing */
        usize rem = len - p;
        usize fsz = rem / nframes;
        for (u32 i = 0u; i < nframes; ++i) out_lens[i] = fsz;
    } else { /* EBML lacing */
        u64 first = 0u;
        usize n = 0u;
        if (!cc_ebml_read_vint(blk + p, len - p, &first, &n, NULL)) return 0;
        p += n;
        if (first > (u64)(len - p)) return 0;
        i64 cur = (i64)first;
        out_lens[0] = (usize)cur;
        usize sum = (usize)cur;
        for (u32 i = 1u; i + 1u < nframes; ++i) {
            u64 raw = 0u;
            if (!cc_ebml_read_vint(blk + p, len - p, &raw, &n, NULL)) return 0;
            p += n;
            i64 bias = (1LL << (7 * (i32)n - 1)) - 1LL;
            cur += (i64)raw - bias;
            if (cur < 0 || (u64)cur > (u64)len) return 0;
            out_lens[i] = (usize)cur;
            if ((usize)cur > len - sum) return 0;
            sum += (usize)cur;
        }
        if (p + sum > len) return 0;
        out_lens[nframes - 1u] = len - p - sum;
    }
    usize cur_off = p;
    for (u32 i = 0u; i < nframes; ++i) {
        if (cur_off + out_lens[i] > len) return 0;
        out_offs[i] = cur_off;
        cur_off += out_lens[i];
    }
    *out_fcount = nframes;
    return 1;
}

static b32 cc_mkv_next_packet(ContainerDecoder *d, const u8 **out_pkt, usize *out_len) {
    if (d->mkv_frame_idx < d->mkv_frame_count) {
        u32 idx = d->mkv_frame_idx++;
        *out_pkt = d->mkv_blk_buf + d->mkv_frame_offs[idx];
        *out_len = d->mkv_frame_lens[idx];
        return 1;
    }

    int guard = 0;
    while (guard++ < 131072 && d->mkv_cur_off + 2u <= d->mkv.seg_end) {
        if (d->mkv_blk_group_end > 0u && d->mkv_cur_off >= d->mkv_blk_group_end) {
            d->mkv_blk_group_end = 0u;
        }
        if (d->mkv_in_cluster && d->mkv_cur_off >= d->mkv_cluster_end) {
            d->mkv_in_cluster = 0;
            d->mkv_blk_group_end = 0u;
        }
        u64 limit = d->mkv_blk_group_end > 0u ? d->mkv_blk_group_end
                  : d->mkv_in_cluster ? d->mkv_cluster_end : d->mkv.seg_end;
        u32 id = 0u;
        u64 hsz = 0u, sz = 0u;
        b32 unk = 0;
        if (!cc_ebml_read_elem_hdr(d->fp, NULL, 0u, d->mkv_cur_off, limit, &id, &hsz, &sz, &unk)) {
            if (d->mkv_blk_group_end > 0u) {
                d->mkv_cur_off = d->mkv_blk_group_end;
                d->mkv_blk_group_end = 0u;
                continue;
            }
            if (d->mkv_in_cluster) {
                d->mkv_cur_off = d->mkv_cluster_end;
                d->mkv_in_cluster = 0;
                continue;
            }
            return 0;
        }
        u64 pstart = d->mkv_cur_off + hsz;
        u64 pend = (!unk && sz <= limit - pstart) ? (pstart + sz) : limit;

        if (id == 0x1F43B675u) { /* Cluster */
            d->mkv_in_cluster = 1;
            d->mkv_cluster_end = (!unk && sz <= d->mkv.seg_end - pstart) ? (pstart + sz) : d->mkv.seg_end;
            d->mkv_cluster_ts = 0u;
            d->mkv_blk_group_end = 0u;
            d->mkv_cur_off = pstart;
            continue;
        }
        if (id == 0xE7u && pend - pstart <= 8u) {
            u8 r[8];
            if (cc_fp_read_at(d->fp, pstart, r, (usize)(pend - pstart))) {
                d->mkv_cluster_ts = cc_ebml_read_uint(r, (usize)(pend - pstart));
            }
            d->mkv_cur_off = pend;
            continue;
        }
        if (id == 0xA0u) { /* BlockGroup */
            d->mkv_blk_group_end = pend;
            d->mkv_cur_off = pstart;
            continue;
        }
        if ((id == 0xA3u || id == 0xA1u) && d->mkv_in_cluster) {
            d->mkv_cur_off = pend;
            u64 plen = pend - pstart;
            if (plen < 4u) continue;
            /* Peek the track number VINT before reading the block payload so multi-megabyte
             * VP9/AV1 video frames are skipped in O(1) without touching disk or memory! */
            u8 peek[12];
            usize peek_n = plen > sizeof(peek) ? sizeof(peek) : (usize)plen;
            if (!cc_fp_read_at(d->fp, pstart, peek, peek_n)) continue;
            u64 peek_trk = 0u;
            usize peek_tn = 0u;
            if (!cc_ebml_read_vint(peek, peek_n, &peek_trk, &peek_tn, NULL)) continue;
            if (peek_trk != d->mkv.audio_track_num) continue;
            if (plen > CC_OGG_MAX_PKT_SIZE) continue;
            if (plen > d->mkv_blk_len) {
                u8 *nb = (u8 *)realloc(d->mkv_blk_buf, (usize)plen);
                if (!nb) continue;
                d->mkv_blk_buf = nb;
                d->mkv_blk_len = (usize)plen;
            }
            if (!cc_fp_read_at(d->fp, pstart, d->mkv_blk_buf, (usize)plen)) continue;

            u64 trk = 0u;
            i16 rel_ts = 0;
            u32 fc = 0u;
            if (!cc_mkv_parse_block_lacing(d->mkv_blk_buf, (usize)plen,
                                           &trk, &rel_ts, &fc,
                                           d->mkv_frame_offs, d->mkv_frame_lens)) {
                continue;
            }
            if (trk != d->mkv.audio_track_num || fc == 0u) continue;
            if (d->mkv_seek_target_ns > 0u) {
                i64 blk_ts = (i64)d->mkv_cluster_ts + (i64)rel_ts;
                u64 blk_ns = (blk_ts > 0) ? ((u64)blk_ts * d->mkv.ts_scale_ns) : 0u;
                if (blk_ns + 20000000u < d->mkv_seek_target_ns) {
                    continue;
                }
                d->mkv_seek_target_ns = 0u;
            }
            d->mkv_frame_count = fc;
            d->mkv_frame_idx = 1u;
            *out_pkt = d->mkv_blk_buf + d->mkv_frame_offs[0];
            *out_len = d->mkv_frame_lens[0];
            return 1;
        }
        d->mkv_cur_off = pend;
    }
    return 0;
}

static i32 cc_mkv_fill(ContainerDecoder *d) {
    if (d->eof) return 0;
    for (int tries = 0; tries < 256; ++tries) {
        const u8 *pkt = NULL;
        usize plen = 0u;
        if (!cc_mkv_next_packet(d, &pkt, &plen)) {
            d->eof = 1;
            return 0;
        }
        if (plen == 0u) continue;

        if (d->codec == CC_CODEC_OPUS) {
#ifdef FASTC_HAS_BUILTIN_OPUS
            if (!d->opus && !d->opus_ms) continue;
#else
            if (!d->opus) continue;
#endif
            f32 tmp[CC_OPUS_MAX_SAMPLES * 2];
            f32 *pcm = tmp;
            i32 dec_n = cc_opus_decode_pkt(d, pkt, plen, tmp, &pcm);
            if (dec_n <= 0) continue;
            i32 start = 0;
            if (d->opus_skip_samples > 0) {
                if (d->opus_skip_samples >= (i64)dec_n) {
                    d->opus_skip_samples -= (i64)dec_n;
                    continue;
                }
                start = (i32)d->opus_skip_samples;
                d->opus_skip_samples = 0;
            }
            i32 avail = dec_n - start;
            if (avail > CC_SRC_BUF_FRAMES) avail = CC_SRC_BUF_FRAMES;
            u32 ch = d->src_channels > 0u ? d->src_channels : 2u;
            cc_mix_opus_to_stereo(pcm + (usize)start * (usize)ch, avail, ch, d->src_buf);
            cc_apply_gain(d->src_buf, avail, d->opus_gain_lin);
            d->src_len = avail;
            d->src_cursor = 0.0;
            return avail;
        }

        if (d->codec == CC_CODEC_VORBIS && d->vorbis && d->vorbis_page_buf) {
            usize w = cc_ogg_wrap_packet(d->vorbis_serial, &d->vorbis_pageno,
                                         d->vorbis_granule, 0u, 0u,
                                         pkt, plen, d->vorbis_page_buf, CC_OGG_MAX_PKT_SIZE + 4092u);
            if (w == 0u) continue;
            if (d->vorbis_need_resync) {
                /* vorbis_search_for_page_pushdata() subtracts 3 from data_len before scanning
                 * CRC bytes; append 4 zero pad bytes so a single-page CRC completes cleanly. */
                memset(d->vorbis_page_buf + w, 0, 4u);
                int vch = 0;
                f32 **vout = NULL;
                int vsamp = 0;
                (void)stb_vorbis_decode_frame_pushdata(d->vorbis, d->vorbis_page_buf,
                                                       (int)(w + 4u), &vch, &vout, &vsamp);
                d->vorbis_need_resync = 0;
                continue;
            }
            int vch = 0;
            f32 **vout = NULL;
            int vsamp = 0;
            (void)stb_vorbis_decode_frame_pushdata(d->vorbis, d->vorbis_page_buf, (int)w,
                                                   &vch, &vout, &vsamp);
            if (vsamp <= 0 || !vout || vch <= 0) continue;
            d->vorbis_granule += (i64)vsamp;
            if (vsamp > CC_SRC_BUF_FRAMES) vsamp = CC_SRC_BUF_FRAMES;
            cc_mix_planar_to_stereo(vout, vsamp, (u32)vch, d->src_buf);
            d->src_len = vsamp;
            d->src_cursor = 0.0;
            return vsamp;
        }

        if (d->codec == CC_CODEC_PCM_INT_LE || d->codec == CC_CODEC_PCM_FLOAT_LE) {
            u32 ch = d->src_channels > 0u ? d->src_channels : 2u;
            u32 bps = d->mkv.bit_depth > 0u ? (d->mkv.bit_depth / 8u) : 2u;
            if (d->codec == CC_CODEC_PCM_FLOAT_LE) {
                if (bps != 4u && bps != 8u) continue;
            } else if (bps < 1u || bps > 4u) {
                bps = 2u;
            }
            usize frame_bytes = (usize)ch * (usize)bps;
            i32 nframes = (i32)(plen / frame_bytes);
            if (nframes <= 0) continue;
            if (nframes > CC_SRC_BUF_FRAMES) nframes = CC_SRC_BUF_FRAMES;
            for (i32 i = 0; i < nframes; ++i) {
                f32 lr[2] = { 0.0f, 0.0f };
                for (u32 c = 0u; c < 2u; ++c) {
                    u32 sc = (ch == 1u) ? 0u : c;
                    const u8 *sp = pkt + (usize)i * frame_bytes + (usize)sc * (usize)bps;
                    f32 v = 0.0f;
                    if (d->codec == CC_CODEC_PCM_FLOAT_LE) {
                        v = (bps == 8u) ? (f32)cc_rd_f64_le(sp) : cc_rd_f32_le(sp);
                    } else if (bps == 1u) {
                        v = ((f32)sp[0] - 128.0f) / 128.0f;
                    } else if (bps == 2u) {
                        v = (f32)cc_rd_i16_le(sp) / 32768.0f;
                    } else if (bps == 3u) {
                        i32 s = (i32)((u32)sp[0] | ((u32)sp[1] << 8) | ((u32)sp[2] << 16));
                        if (s & 0x800000) s |= ~0xFFFFFF;
                        v = (f32)s / 8388608.0f;
                    } else if (bps == 4u) {
                        i32 s = (i32)cc_rd_u32_le(sp);
                        v = (f32)((f64)s / 2147483648.0);
                    }
                    lr[c] = v;
                }
                d->src_buf[i * 2] = lr[0];
                d->src_buf[i * 2 + 1] = lr[1];
            }
            d->src_len = nframes;
            d->src_cursor = 0.0;
            return nframes;
        }
    }
    return 0;
}

static b32 cc_mkv_seek(ContainerDecoder *d, f32 pos_sec) {
    if (!isfinite(pos_sec) || pos_sec < 0.0f) pos_sec = 0.0f;
    if (d->duration_sec > 0.0f && pos_sec > d->duration_sec) pos_sec = d->duration_sec;

    u64 target_ns = (u64)((f64)pos_sec * 1e9);
    u64 seek_off = d->mkv.first_cluster_off;
    if (d->mkv.cues && d->mkv.cue_count > 0u) {
        for (u32 i = 0u; i < d->mkv.cue_count; ++i) {
            if (d->mkv.cues[i].time_ns <= target_ns) {
                seek_off = d->mkv.cues[i].cluster_off;
            } else {
                break;
            }
        }
    } else if (d->duration_sec > 0.0f && pos_sec > 0.0f && d->file_size > d->mkv.first_cluster_off) {
        /* Proportional cluster resync scan when no Cues element is present. */
        f64 frac = (f64)pos_sec / (f64)d->duration_sec;
        u64 approx = d->mkv.first_cluster_off +
                     (u64)(frac * (f64)(d->file_size - d->mkv.first_cluster_off));
        if (approx > d->mkv.first_cluster_off) {
            u8 win[8192];
            u64 scan = approx;
            b32 found = 0;
            while (scan + 4u < d->mkv.seg_end && scan < approx + 4u * 1024u * 1024u) {
                usize rd = (d->mkv.seg_end - scan) > sizeof(win) ? sizeof(win) : (usize)(d->mkv.seg_end - scan);
                if (!cc_fp_read_at(d->fp, scan, win, rd)) break;
                for (usize i = 0u; i + 4u <= rd; ++i) {
                    if (win[i] == 0x1Fu && win[i + 1u] == 0x43u &&
                        win[i + 2u] == 0xB6u && win[i + 3u] == 0x75u) {
                        seek_off = scan + (u64)i;
                        found = 1;
                        break;
                    }
                }
                if (found || rd < sizeof(win)) break;
                scan += (u64)(rd - 3u);
            }
        }
    }

    d->mkv_cur_off = seek_off;
    d->mkv_in_cluster = 0;
    d->mkv_blk_group_end = 0u;
    d->mkv_frame_count = 0u;
    d->mkv_frame_idx = 0u;
    d->mkv_seek_target_ns = target_ns;
    d->eof = 0;
    cc_reset_resampler(d);
    if (d->codec == CC_CODEC_OPUS) {
        cc_opus_reset_dec(d);
        d->opus_skip_samples = (pos_sec <= 0.001f) ? (i64)d->opus_preskip : 0;
    }
    if (d->codec == CC_CODEC_VORBIS && d->vorbis) {
        stb_vorbis_flush_pushdata(d->vorbis);
        d->vorbis_need_resync = 1;
    }
    d->seek_base_sec = (f64)pos_sec;
    d->out_frames_delivered = 0u;
    return 1;
}

static b32 cc_mkv_open(ContainerDecoder *d, const char *path) {
    FILE *fp = cc_fopen_rb(path);
    if (!fp) return 0;
    u64 fsz = 0u;
    if (!cc_fp_file_size(fp, &fsz)) {
        fclose(fp);
        return 0;
    }
    CcMkvInfo mi;
    if (!cc_mkv_parse_header(fp, NULL, 0u, fsz, &mi, NULL, 1) || !mi.have_audio) {
        cc_mkv_info_free(&mi);
        fclose(fp);
        return 0;
    }
    if (mi.cues_off > 0u && mi.cues_off < mi.seg_end) {
        cc_mkv_parse_cues_at(fp, mi.cues_off, mi.seg_end, &mi);
    }
    if (mi.first_cluster_off == 0u) {
        /* Fallback: scan from seg_data_off for first Cluster ID 0x1F43B675. */
        u8 win[4096];
        u64 scan = mi.seg_data_off;
        while (scan + 4u < mi.seg_end && scan < mi.seg_data_off + 2u * 1024u * 1024u) {
            usize rd = (mi.seg_end - scan) > sizeof(win) ? sizeof(win) : (usize)(mi.seg_end - scan);
            if (!cc_fp_read_at(fp, scan, win, rd)) break;
            for (usize i = 0u; i + 4u <= rd; ++i) {
                if (win[i] == 0x1Fu && win[i + 1u] == 0x43u &&
                    win[i + 2u] == 0xB6u && win[i + 3u] == 0x75u) {
                    mi.first_cluster_off = scan + (u64)i;
                    break;
                }
            }
            if (mi.first_cluster_off > 0u || rd < sizeof(win)) break;
            scan += (u64)(rd - 3u);
        }
    }
    if (mi.first_cluster_off == 0u) {
        cc_mkv_info_free(&mi);
        fclose(fp);
        return 0;
    }

    if (mi.codec == CC_CODEC_VORBIS) {
        const u8 *vp[3];
        usize vl[3];
        if (!cc_mkv_split_vorbis_private(mi.codec_priv, mi.codec_priv_len, vp, vl)) {
            cc_mkv_info_free(&mi);
            fclose(fp);
            return 0;
        }
        usize hcap = vl[0] + vl[1] + vl[2] +
                     ((vl[0] / 65025u) + (vl[1] / 65025u) + (vl[2] / 65025u) + 6u) * 300u;
        u8 *hbuf = (u8 *)malloc(hcap);
        u8 *pbuf = (u8 *)malloc(CC_OGG_MAX_PKT_SIZE + 4096u);
        if (!hbuf || !pbuf) {
            free(hbuf);
            free(pbuf);
            cc_mkv_info_free(&mi);
            fclose(fp);
            return 0;
        }
        u32 pno = 0u;
        u32 serial = 0x564F5242u;
        usize hlen = 0u;
        hlen += cc_ogg_wrap_packet(serial, &pno, 0, 1u, 0u, vp[0], vl[0], hbuf + hlen, hcap - hlen);
        hlen += cc_ogg_wrap_packet(serial, &pno, 0, 0u, 0u, vp[1], vl[1], hbuf + hlen, hcap - hlen);
        hlen += cc_ogg_wrap_packet(serial, &pno, 0, 0u, 0u, vp[2], vl[2], hbuf + hlen, hcap - hlen);
        int consumed = 0, verr = 0;
        stb_vorbis *v = stb_vorbis_open_pushdata(hbuf, (int)hlen, &consumed, &verr, NULL);
        free(hbuf);
        if (!v) {
            free(pbuf);
            cc_mkv_info_free(&mi);
            fclose(fp);
            return 0;
        }
        stb_vorbis_info vinfo = stb_vorbis_get_info(v);
        d->kind = CC_DEC_MKV;
        d->codec = CC_CODEC_VORBIS;
        d->fp = fp;
        d->file_size = fsz;
        d->mkv = mi;
        d->mkv_cur_off = mi.first_cluster_off;
        d->src_rate = vinfo.sample_rate > 0u ? vinfo.sample_rate : mi.sample_rate;
        d->src_channels = vinfo.channels > 0 ? (u32)vinfo.channels : mi.channels;
        d->duration_sec = mi.duration_sec > 0.0 ? (f32)mi.duration_sec : 0.0f;
        d->vorbis = v;
        d->vorbis_serial = serial;
        d->vorbis_pageno = pno;
        d->vorbis_page_buf = pbuf;
        return 1;
    }

    if (mi.codec == CC_CODEC_OPUS) {
        if (!cc_load_opus()) {
            cc_mkv_info_free(&mi);
            fclose(fp);
            return 0;
        }
        u8 ch = (u8)(mi.channels > 0u ? mi.channels : 2u);
        u16 pre_skip = 0u;
        i16 gain_q8 = 0;
        if (mi.codec_priv && mi.codec_priv_len >= 19u) {
            u32 dummy_sr = 0u;
            cc_parse_opus_head(mi.codec_priv, mi.codec_priv_len, &ch, &pre_skip, &dummy_sr, &gain_q8);
        }
        if (pre_skip == 0u && mi.codec_delay_ns > 0u) {
            pre_skip = (u16)((mi.codec_delay_ns * 48u) / 1000000u);
        }
        if (ch == 0u || ch > 8u) {
            cc_mkv_info_free(&mi);
            fclose(fp);
            return 0;
        }
        i32 oerr = 0;
        OpusDecoderHandle *opus = NULL;
#ifdef FASTC_HAS_BUILTIN_OPUS
        OpusMSDecoder *opus_ms = NULL;
        f32 *opus_ms_buf = NULL;
        if (ch > 2u) {
            if (!mi.codec_priv || mi.codec_priv_len < 21u + (usize)ch || mi.codec_priv[18] == 0u) {
                cc_mkv_info_free(&mi);
                fclose(fp);
                return 0;
            }
            opus_ms = opus_multistream_decoder_create(CC_OUT_RATE, (int)ch,
                                                      (int)mi.codec_priv[19],
                                                      (int)mi.codec_priv[20],
                                                      mi.codec_priv + 21, &oerr);
            opus_ms_buf = opus_ms ? (f32 *)malloc((usize)CC_OPUS_MAX_SAMPLES * (usize)ch * sizeof(f32)) : NULL;
            if (!opus_ms || oerr != 0 || !opus_ms_buf) {
                if (opus_ms) opus_multistream_decoder_destroy(opus_ms);
                free(opus_ms_buf);
                cc_mkv_info_free(&mi);
                fclose(fp);
                return 0;
            }
        } else {
            opus = g_cc_opus.create(CC_OUT_RATE, (i32)ch, &oerr);
            if (!opus || oerr != 0) {
                if (opus) g_cc_opus.destroy(opus);
                cc_mkv_info_free(&mi);
                fclose(fp);
                return 0;
            }
        }
#else
        if (ch > 2u) {
            cc_mkv_info_free(&mi);
            fclose(fp);
            return 0;
        }
        opus = g_cc_opus.create(CC_OUT_RATE, (i32)ch, &oerr);
        if (!opus || oerr != 0) {
            if (opus) g_cc_opus.destroy(opus);
            cc_mkv_info_free(&mi);
            fclose(fp);
            return 0;
        }
#endif
        d->kind = CC_DEC_MKV;
        d->codec = CC_CODEC_OPUS;
        d->fp = fp;
        d->file_size = fsz;
        d->mkv = mi;
        d->mkv_cur_off = mi.first_cluster_off;
        d->src_rate = CC_OUT_RATE;
        d->src_channels = (u32)ch;
        d->duration_sec = mi.duration_sec > 0.0 ? (f32)mi.duration_sec : 0.0f;
        d->opus = opus;
#ifdef FASTC_HAS_BUILTIN_OPUS
        d->opus_ms = opus_ms;
        d->opus_ms_buf = opus_ms_buf;
#endif
        d->opus_preskip = pre_skip;
        d->opus_gain_lin = cc_opus_gain_to_linear(gain_q8);
        d->opus_skip_samples = (i64)pre_skip;
        return 1;
    }

    if (mi.codec == CC_CODEC_PCM_INT_LE || mi.codec == CC_CODEC_PCM_FLOAT_LE) {
        if (mi.codec == CC_CODEC_PCM_FLOAT_LE && mi.bit_depth != 32u && mi.bit_depth != 64u) {
            cc_mkv_info_free(&mi);
            fclose(fp);
            return 0;
        }
        d->kind = CC_DEC_MKV;
        d->codec = mi.codec;
        d->fp = fp;
        d->file_size = fsz;
        d->mkv = mi;
        d->mkv_cur_off = mi.first_cluster_off;
        d->src_rate = mi.sample_rate > 0u ? mi.sample_rate : CC_OUT_RATE;
        d->src_channels = mi.channels > 0u ? mi.channels : 2u;
        d->duration_sec = mi.duration_sec > 0.0 ? (f32)mi.duration_sec : 0.0f;
        return 1;
    }

    cc_mkv_info_free(&mi);
    fclose(fp);
    return 0;
}

/* ============================================================================
 * POSIX MP4/M4A Streaming (libopus / libfaad2)
 * ============================================================================ */

#ifndef _WIN32
static b32 cc_mp4_posix_open(ContainerDecoder *d, const char *path) {
    FILE *fp = cc_fopen_rb(path);
    if (!fp) return 0;
    u64 fsz = 0u;
    if (!cc_fp_file_size(fp, &fsz)) {
        fclose(fp);
        return 0;
    }
    CcMp4Table tbl;
    if (!cc_mp4_parse_sample_table(fp, fsz, &tbl)) {
        fclose(fp);
        return 0;
    }
    u8 *pbuf = (u8 *)malloc(CC_OGG_MAX_PKT_SIZE);
    if (!pbuf) {
        cc_mp4_table_free(&tbl);
        fclose(fp);
        return 0;
    }
    f32 dur = (tbl.timescale > 0u && tbl.duration_ts > 0u)
        ? (f32)cc_sanitize_duration((f64)tbl.duration_ts / (f64)tbl.timescale) : 0.0f;

    if (tbl.codec_fourcc == cc_fourcc('O', 'p', 'u', 's')) {
        if (!cc_load_opus() || tbl.channels == 0u || tbl.channels > 2u) {
            free(pbuf);
            cc_mp4_table_free(&tbl);
            fclose(fp);
            return 0;
        }
        i32 oerr = 0;
        OpusDecoderHandle *opus = g_cc_opus.create(CC_OUT_RATE, (i32)tbl.channels, &oerr);
        if (!opus || oerr != 0) {
            if (opus) g_cc_opus.destroy(opus);
            free(pbuf);
            cc_mp4_table_free(&tbl);
            fclose(fp);
            return 0;
        }
        d->kind = CC_DEC_MP4_POSIX;
        d->codec = CC_CODEC_OPUS;
        d->fp = fp;
        d->file_size = fsz;
        d->mp4 = tbl;
        d->pkt_buf = pbuf;
        d->opus = opus;
        d->opus_preskip = tbl.opus_preskip;
        d->opus_gain_lin = cc_opus_gain_to_linear(tbl.opus_gain);
        d->opus_skip_samples = (i64)tbl.opus_preskip;
        d->src_rate = CC_OUT_RATE;
        d->src_channels = tbl.channels;
        d->duration_sec = dur;
        return 1;
    }

    if (tbl.codec_fourcc == cc_fourcc('m', 'p', '4', 'a') && tbl.esds_len > 0u) {
        if (!cc_load_faad()) {
            free(pbuf);
            cc_mp4_table_free(&tbl);
            fclose(fp);
            return 0;
        }
        CcFaadHandle fh = g_cc_faad.open();
        if (!fh) {
            free(pbuf);
            cc_mp4_table_free(&tbl);
            fclose(fp);
            return 0;
        }
        CcFaadConfig *cfg = g_cc_faad.get_cfg(fh);
        if (cfg) {
            cfg->outputFormat = CC_FAAD_FMT_FLOAT;
            cfg->downMatrix = 1u;
            cfg->useOldADTSFormat = 0u;
            g_cc_faad.set_cfg(fh, cfg);
        }
        unsigned long sr = 0u;
        u8 ch = 0u;
        if (g_cc_faad.init2(fh, tbl.esds, (unsigned long)tbl.esds_len, &sr, &ch) < 0 ||
            sr == 0u || ch == 0u) {
            g_cc_faad.close(fh);
            free(pbuf);
            cc_mp4_table_free(&tbl);
            fclose(fp);
            return 0;
        }
        d->kind = CC_DEC_MP4_POSIX;
        d->codec = CC_CODEC_AAC;
        d->fp = fp;
        d->file_size = fsz;
        d->mp4 = tbl;
        d->pkt_buf = pbuf;
        d->faad = fh;
        d->faad_init = 1;
        d->src_rate = (u32)sr;
        d->src_channels = (u32)ch;
        d->duration_sec = dur;
        return 1;
    }

    free(pbuf);
    cc_mp4_table_free(&tbl);
    fclose(fp);
    return 0;
}

static i32 cc_mp4_posix_fill(ContainerDecoder *d) {
    if (d->eof) return 0;
    for (int tries = 0; tries < 256; ++tries) {
        usize plen = 0u;
        if (!cc_mp4_read_next_sample(d->fp, &d->mp4, d->pkt_buf, CC_OGG_MAX_PKT_SIZE, &plen)) {
            d->eof = 1;
            return 0;
        }
        if (plen == 0u) continue;
        if (d->codec == CC_CODEC_OPUS && d->opus) {
            f32 tmp[CC_OPUS_MAX_SAMPLES * 2];
            i32 dec_n = g_cc_opus.decode_float(d->opus, d->pkt_buf, (i32)plen,
                                               tmp, CC_OPUS_MAX_SAMPLES, 0);
            if (dec_n <= 0) continue;
            i32 start = 0;
            if (d->opus_skip_samples > 0) {
                if (d->opus_skip_samples >= (i64)dec_n) {
                    d->opus_skip_samples -= (i64)dec_n;
                    continue;
                }
                start = (i32)d->opus_skip_samples;
                d->opus_skip_samples = 0;
            }
            i32 avail = dec_n - start;
            if (avail > CC_SRC_BUF_FRAMES) avail = CC_SRC_BUF_FRAMES;
            u32 ch = (d->src_channels == 1u) ? 1u : 2u;
            cc_mix_interleaved_to_stereo(tmp + (usize)start * (usize)ch, avail, ch, d->src_buf);
            cc_apply_gain(d->src_buf, avail, d->opus_gain_lin);
            d->src_len = avail;
            d->src_cursor = 0.0;
            return avail;
        }
        if (d->codec == CC_CODEC_AAC && d->faad) {
            CcFaadFrameInfo info;
            memset(&info, 0, sizeof(info));
            f32 *pcm = (f32 *)g_cc_faad.decode(d->faad, &info, d->pkt_buf, (unsigned long)plen);
            if (!pcm || info.error != 0u || info.samples == 0u || info.channels == 0u) continue;
            i32 frames = (i32)(info.samples / (unsigned long)info.channels);
            if (frames <= 0) continue;
            if (info.samplerate > 0u) d->src_rate = (u32)info.samplerate;
            if (frames > CC_SRC_BUF_FRAMES) frames = CC_SRC_BUF_FRAMES;
            cc_mix_interleaved_to_stereo(pcm, frames, (u32)info.channels, d->src_buf);
            d->src_len = frames;
            d->src_cursor = 0.0;
            return frames;
        }
    }
    return 0;
}

static b32 cc_mp4_posix_seek(ContainerDecoder *d, f32 pos_sec) {
    if (!isfinite(pos_sec) || pos_sec < 0.0f) pos_sec = 0.0f;
    if (d->duration_sec > 0.0f && pos_sec > d->duration_sec) pos_sec = d->duration_sec;
    u32 sample_idx = cc_mp4_sec_to_sample(&d->mp4, pos_sec);
    if (!cc_mp4_seek_sample(&d->mp4, sample_idx)) return 0;
    if (d->codec == CC_CODEC_OPUS) {
        cc_opus_reset_dec(d);
        d->opus_skip_samples = (pos_sec <= 0.001f) ? (i64)d->opus_preskip : 0;
    } else if (d->codec == CC_CODEC_AAC && d->faad && g_cc_faad.reset) {
        g_cc_faad.reset(d->faad, -1);
    }
    d->eof = 0;
    cc_reset_resampler(d);
    d->seek_base_sec = (f64)pos_sec;
    d->out_frames_delivered = 0u;
    return 1;
}
#endif /* !_WIN32 */

/* ============================================================================
 * Windows Media Foundation Streaming Backend (Win 7/8/10/11 & Wine)
 * ============================================================================ */

#ifdef _WIN32
static b32 cc_mf_open(ContainerDecoder *d, const char *path) {
    if (!cc_load_mf()) return 0;
    wchar_t wpath[4096];
    if (!cc_utf8_to_wide_long(path, wpath, 4096)) return 0;

    HRESULT co_hr = g_cc_mf.CoInitializeEx(NULL, COINIT_MULTITHREADED);
    b32 co_owned = (co_hr == S_OK || co_hr == S_FALSE) ? 1 : 0;
    if (FAILED(co_hr) && co_hr != RPC_E_CHANGED_MODE) return 0;

    if (FAILED(g_cc_mf.MFStartup(0x00020070u, 1u))) {
        if (co_owned) g_cc_mf.CoUninitialize();
        return 0;
    }

    IMFSourceReader *reader = NULL;
    if (FAILED(g_cc_mf.MFCreateSourceReaderFromURL(wpath, NULL, &reader)) || !reader) {
        g_cc_mf.MFShutdown();
        if (co_owned) g_cc_mf.CoUninitialize();
        return 0;
    }

    (void)reader->lpVtbl->SetStreamSelection(reader, MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (FAILED(reader->lpVtbl->SetStreamSelection(reader, MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE))) {
        reader->lpVtbl->Release(reader);
        g_cc_mf.MFShutdown();
        if (co_owned) g_cc_mf.CoUninitialize();
        return 0;
    }

    IMFMediaType *out_mt = NULL;
    if (FAILED(g_cc_mf.MFCreateMediaType(&out_mt)) || !out_mt) {
        reader->lpVtbl->Release(reader);
        g_cc_mf.MFShutdown();
        if (co_owned) g_cc_mf.CoUninitialize();
        return 0;
    }
    (void)out_mt->lpVtbl->SetGUID(out_mt, &cc_MF_MT_MAJOR_TYPE, &cc_MFMediaType_Audio);
    (void)out_mt->lpVtbl->SetGUID(out_mt, &cc_MF_MT_SUBTYPE, &cc_MFAudioFormat_Float);
    (void)out_mt->lpVtbl->SetUINT32(out_mt, &cc_MF_MT_AUDIO_NUM_CHANNELS, 2u);
    (void)out_mt->lpVtbl->SetUINT32(out_mt, &cc_MF_MT_AUDIO_SAMPLES_PER_SECOND, CC_OUT_RATE);
    (void)out_mt->lpVtbl->SetUINT32(out_mt, &cc_MF_MT_AUDIO_BITS_PER_SAMPLE, 32u);
    (void)out_mt->lpVtbl->SetUINT32(out_mt, &cc_MF_MT_AUDIO_BLOCK_ALIGNMENT, 8u);
    (void)out_mt->lpVtbl->SetUINT32(out_mt, &cc_MF_MT_AUDIO_AVG_BYTES_PER_SECOND, CC_OUT_RATE * 8u);

    HRESULT hr = reader->lpVtbl->SetCurrentMediaType(reader, MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, out_mt);
    out_mt->lpVtbl->Release(out_mt);
    if (FAILED(hr)) {
        /* Fallback: request float32 at native rate/channels and let our resampler handle it. */
        out_mt = NULL;
        if (SUCCEEDED(g_cc_mf.MFCreateMediaType(&out_mt)) && out_mt) {
            (void)out_mt->lpVtbl->SetGUID(out_mt, &cc_MF_MT_MAJOR_TYPE, &cc_MFMediaType_Audio);
            (void)out_mt->lpVtbl->SetGUID(out_mt, &cc_MF_MT_SUBTYPE, &cc_MFAudioFormat_Float);
            hr = reader->lpVtbl->SetCurrentMediaType(reader, MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, out_mt);
            out_mt->lpVtbl->Release(out_mt);
        }
    }
    if (FAILED(hr)) {
        reader->lpVtbl->Release(reader);
        g_cc_mf.MFShutdown();
        if (co_owned) g_cc_mf.CoUninitialize();
        return 0;
    }

    u32 sr = CC_OUT_RATE, ch = 2u;
    IMFMediaType *cur_mt = NULL;
    if (SUCCEEDED(reader->lpVtbl->GetCurrentMediaType(reader, MF_SOURCE_READER_FIRST_AUDIO_STREAM, &cur_mt)) && cur_mt) {
        UINT32 v = 0u;
        if (SUCCEEDED(cur_mt->lpVtbl->GetUINT32(cur_mt, &cc_MF_MT_AUDIO_SAMPLES_PER_SECOND, &v)) && v > 0u) sr = v;
        if (SUCCEEDED(cur_mt->lpVtbl->GetUINT32(cur_mt, &cc_MF_MT_AUDIO_NUM_CHANNELS, &v)) && v > 0u) ch = v;
        cur_mt->lpVtbl->Release(cur_mt);
    }

    PROPVARIANT pv;
    memset(&pv, 0, sizeof(pv));
    if (SUCCEEDED(reader->lpVtbl->GetPresentationAttribute(reader, MF_SOURCE_READER_MEDIASOURCE,
                                                           &cc_MF_PD_DURATION, &pv))) {
        if (pv.vt == VT_UI8 && pv.uhVal.QuadPart > 0u) {
            d->duration_sec = (f32)cc_sanitize_duration((f64)pv.uhVal.QuadPart / 10000000.0);
        } else if (pv.vt == VT_I8 && pv.hVal.QuadPart > 0) {
            d->duration_sec = (f32)cc_sanitize_duration((f64)pv.hVal.QuadPart / 10000000.0);
        }
        g_cc_mf.PropVariantClear(&pv);
    }

    d->kind = CC_DEC_WIN_MF;
    d->mf_reader = reader;
    d->mf_com_init = co_owned;
    d->mf_started = 1;
    d->mf_sr = sr;
    d->mf_ch = ch;
    d->src_rate = sr;
    d->src_channels = ch;
    return 1;
}

static i32 cc_mf_fill(ContainerDecoder *d) {
    if (!d->mf_reader || d->eof) return 0;
    for (int tries = 0; tries < 32; ++tries) {
        DWORD stream_idx = 0u, flags = 0u;
        LONGLONG ts = 0;
        IMFSample *samp = NULL;
        HRESULT hr = d->mf_reader->lpVtbl->ReadSample(
            d->mf_reader, MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0u,
            &stream_idx, &flags, &ts, &samp);
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
            if (samp) samp->lpVtbl->Release(samp);
            d->eof = 1;
            return 0;
        }
        if (!samp) continue;
        IMFMediaBuffer *mb = NULL;
        hr = samp->lpVtbl->ConvertToContiguousBuffer(samp, &mb);
        if (FAILED(hr) || !mb) {
            samp->lpVtbl->Release(samp);
            continue;
        }
        BYTE *ptr = NULL;
        DWORD max_len = 0u, cur_len = 0u;
        if (SUCCEEDED(mb->lpVtbl->Lock(mb, &ptr, &max_len, &cur_len)) && ptr && cur_len > 0u) {
            u32 ch = d->mf_ch > 0u ? d->mf_ch : 2u;
            i32 frames = (i32)(cur_len / (ch * sizeof(f32)));
            if (frames > CC_SRC_BUF_FRAMES) frames = CC_SRC_BUF_FRAMES;
            if (frames > 0) {
                cc_mix_interleaved_to_stereo((const f32 *)ptr, frames, ch, d->src_buf);
                d->src_len = frames;
                d->src_cursor = 0.0;
            }
            mb->lpVtbl->Unlock(mb);
            mb->lpVtbl->Release(mb);
            samp->lpVtbl->Release(samp);
            if (frames > 0) return frames;
        } else {
            mb->lpVtbl->Release(mb);
            samp->lpVtbl->Release(samp);
        }
    }
    return 0;
}

static b32 cc_mf_seek(ContainerDecoder *d, f32 pos_sec) {
    if (!d->mf_reader) return 0;
    if (!isfinite(pos_sec) || pos_sec < 0.0f) pos_sec = 0.0f;
    if (d->duration_sec > 0.0f && pos_sec > d->duration_sec) pos_sec = d->duration_sec;
    PROPVARIANT pv;
    memset(&pv, 0, sizeof(pv));
    pv.vt = VT_I8;
    pv.hVal.QuadPart = (LONGLONG)((f64)pos_sec * 10000000.0 + 0.5);
    HRESULT hr = d->mf_reader->lpVtbl->SetCurrentPosition(d->mf_reader, &cc_GUID_NULL, &pv);
    if (FAILED(hr)) return 0;
    d->eof = 0;
    cc_reset_resampler(d);
    d->seek_base_sec = (f64)pos_sec;
    d->out_frames_delivered = 0u;
    return 1;
}
#endif /* _WIN32 */

/* ============================================================================
 * POSIX ffmpeg Fallback (fork/execvp ONLY — NEVER sh -c!)
 * ============================================================================ */

#ifndef _WIN32
static b32 cc_has_ffmpeg(void) {
    const char *path_env = getenv("PATH");
    if (!path_env || !path_env[0]) return 0;
    char buf[4096];
    usize plen = strlen(path_env);
    if (plen >= sizeof(buf)) plen = sizeof(buf) - 1u;
    memcpy(buf, path_env, plen);
    buf[plen] = '\0';
    char *p = buf;
    while (p && *p) {
        char *colon = strchr(p, ':');
        if (colon) *colon = '\0';
        if (*p) {
            char cand[4096];
            int n = snprintf(cand, sizeof(cand), "%s/ffmpeg", p);
            if (n > 0 && (usize)n < sizeof(cand) && access(cand, X_OK) == 0) {
                return 1;
            }
        }
        p = colon ? (colon + 1) : NULL;
    }
    return 0;
}

static void cc_ff_stop(ContainerDecoder *d) {
    if (d->ff_fd >= 0) {
        close(d->ff_fd);
        d->ff_fd = -1;
    }
    if (d->ff_pid > 0) {
        kill(d->ff_pid, SIGKILL);
        int status = 0;
        (void)waitpid(d->ff_pid, &status, 0);
        d->ff_pid = -1;
    }
}

static b32 cc_ff_spawn(ContainerDecoder *d, f32 start_sec) {
    cc_ff_stop(d);
    /* Format arguments BEFORE fork() so child stays strictly async-signal-safe, and guard
     * filenames starting with '-' against ffmpeg option interpretation. */
    char ss_buf[32];
    ss_buf[0] = '\0';
    b32 use_ss = (start_sec > 0.001f) ? 1 : 0;
    if (use_ss) {
        snprintf(ss_buf, sizeof(ss_buf), "%.3f", (f64)start_sec);
    }
    char path_arg[4100];
    if (d->path_copy[0] == '-') {
        snprintf(path_arg, sizeof(path_arg), "./%s", d->path_copy);
    } else {
        usize plen = strlen(d->path_copy);
        if (plen >= sizeof(path_arg)) return 0;
        memcpy(path_arg, d->path_copy, plen + 1u);
    }

    isize max_fd_sys = (isize)sysconf(_SC_OPEN_MAX);
    i32 close_limit = (max_fd_sys >= 3 && max_fd_sys <= 4096) ? (i32)max_fd_sys : 4096;
    int fds[2];
    if (pipe(fds) != 0) return 0;
    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return 0;
    }
    if (pid == 0) {
        (void)dup2(fds[1], STDOUT_FILENO);
        close(fds[0]);
        close(fds[1]);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            (void)dup2(devnull, STDIN_FILENO);
            (void)dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        for (i32 fd = 3; fd < close_limit; ++fd) {
            close(fd);
        }
        if (use_ss) {
            char *argv[] = {
                "ffmpeg", "-v", "error", "-nostdin",
                "-ss", ss_buf, "-i", path_arg,
                "-vn", "-sn", "-dn",
                "-f", "f32le", "-ar", "48000", "-ac", "2",
                "pipe:1", NULL
            };
            execvp("ffmpeg", argv);
        } else {
            char *argv[] = {
                "ffmpeg", "-v", "error", "-nostdin",
                "-i", path_arg,
                "-vn", "-sn", "-dn",
                "-f", "f32le", "-ar", "48000", "-ac", "2",
                "pipe:1", NULL
            };
            execvp("ffmpeg", argv);
        }
        _exit(127);
    }
    close(fds[1]);
    d->ff_pid = pid;
    d->ff_fd = fds[0];
    d->eof = 0;
    return 1;
}

static b32 cc_ff_open(ContainerDecoder *d, const char *path) {
    if (!cc_has_ffmpeg()) return 0;
    usize plen = strlen(path);
    if (plen >= sizeof(d->path_copy)) return 0;
    memcpy(d->path_copy, path, plen + 1u);
    d->ff_pid = -1;
    d->ff_fd = -1;
    if (!cc_ff_spawn(d, 0.0f)) return 0;
    d->kind = CC_DEC_FFMPEG;
    d->src_rate = CC_OUT_RATE;
    d->src_channels = 2u;
    return 1;
}

static i32 cc_ff_read_exact(ContainerDecoder *d, f32 *out_stereo, i32 out_frames) {
    if (d->ff_fd < 0 || out_frames <= 0) return 0;
    usize want = (usize)out_frames * 2u * sizeof(f32);
    u8 *dst = (u8 *)out_stereo;
    usize got = 0u;
    u32 eintr_count = 0u;
    u32 timeout_ms_left = 5000u;
    while (got < want) {
        struct pollfd pfd;
        pfd.fd = d->ff_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        i32 wait_ms = (timeout_ms_left > 250u) ? 250 : (i32)timeout_ms_left;
        i32 pr = poll(&pfd, 1, wait_ms);
        if (pr == 0) {
            if (timeout_ms_left <= (u32)wait_ms) {
                d->eof = 1;
                break;
            }
            timeout_ms_left -= (u32)wait_ms;
            continue;
        }
        if (pr < 0) {
            if (errno == EINTR && eintr_count < 64u) {
                eintr_count++;
                continue;
            }
            d->eof = 1;
            break;
        }
        ssize_t n = read(d->ff_fd, dst + got, want - got);
        if (n > 0) {
            got += (usize)n;
            eintr_count = 0u;
            timeout_ms_left = 5000u;
        } else if (n == 0) {
            d->eof = 1;
            break;
        } else if (errno == EINTR && eintr_count < 64u) {
            eintr_count++;
        } else {
            d->eof = 1;
            break;
        }
    }
    return (i32)(got / (2u * sizeof(f32)));
}
#endif /* !_WIN32 */

/* ============================================================================
 * Public API
 * ============================================================================ */

b32 container_probe_fast(const char *path, u8 fmt, FILE *fp,
                         const u8 *buf, usize got, u64 file_size,
                         f32 *out_duration_sec, u32 *out_sample_rate,
                         MediaCodecTags *out_tags) {
    (void)path;
    if (out_duration_sec) *out_duration_sec = 0.0f;
    if (out_sample_rate) *out_sample_rate = 0u;
    if (!buf || got == 0u) return 0;

    if (fmt == CONTAINER_FMT_OPUS) {
        if (cc_probe_opus(fp, buf, got, file_size, out_duration_sec, out_sample_rate, out_tags)) {
            return 1;
        }
        /* Some .opus downloads (e.g. yt-dlp) are WebM/Matroska containers with EBML magic. */
        if (got >= 4u && buf[0] == 0x1Au && buf[1] == 0x45u && buf[2] == 0xDFu && buf[3] == 0xA3u) {
            return cc_probe_webm(fp, buf, got, file_size, out_duration_sec, out_sample_rate, out_tags);
        }
        return 0;
    }
    if (fmt == CONTAINER_FMT_MP4) {
        return cc_probe_mp4(fp, buf, got, file_size, out_duration_sec, out_sample_rate, out_tags);
    }
    if (fmt == CONTAINER_FMT_WEBM) {
        return cc_probe_webm(fp, buf, got, file_size, out_duration_sec, out_sample_rate, out_tags);
    }
    return 0;
}

ContainerDecoder *container_decoder_open(const char *path, u8 fmt,
                                         f32 *out_duration_sec, u32 *out_sample_rate) {
    if (out_duration_sec) *out_duration_sec = 0.0f;
    if (out_sample_rate) *out_sample_rate = 0u;
    if (!path || !path[0]) return NULL;

    ContainerDecoder *d = (ContainerDecoder *)calloc(1u, sizeof(ContainerDecoder));
    if (!d) return NULL;
    d->fmt = fmt;
#ifndef _WIN32
    d->ff_pid = -1;
    d->ff_fd = -1;
#endif

    b32 ok = 0;
    if (fmt == CONTAINER_FMT_OPUS) {
        ok = cc_ogg_opus_open(d, path);
        if (!ok) {
            ok = cc_mkv_open(d, path);
        }
    } else if (fmt == CONTAINER_FMT_WEBM) {
        ok = cc_mkv_open(d, path);
    } else if (fmt == CONTAINER_FMT_MP4) {
#ifdef _WIN32
        ok = cc_mf_open(d, path);
#else
        ok = cc_mp4_posix_open(d, path);
#endif
    }

#ifdef _WIN32
    if (!ok && (fmt == CONTAINER_FMT_OPUS || fmt == CONTAINER_FMT_MP4 || fmt == CONTAINER_FMT_WEBM)) {
        ok = cc_mf_open(d, path);
    }
#else
    if (!ok && (fmt == CONTAINER_FMT_OPUS || fmt == CONTAINER_FMT_MP4 || fmt == CONTAINER_FMT_WEBM)) {
        /* Validate container header BEFORE spawning ffmpeg so 0-byte / corrupt files never fork! */
        FILE *pfp = cc_fopen_rb(path);
        f32 pdur = 0.0f;
        u32 psr = CC_OUT_RATE;
        b32 valid_hdr = 0;
        if (pfp) {
            u64 fsz = 0u;
            u8 head[4096];
            if (cc_fp_file_size(pfp, &fsz) && fsz >= 12u) {
                usize got = fread(head, 1, sizeof(head), pfp);
                valid_hdr = container_probe_fast(path, fmt, pfp, head, got, fsz, &pdur, &psr, NULL);
            }
            fclose(pfp);
        }
        if (valid_hdr && cc_ff_open(d, path)) {
            d->duration_sec = pdur;
            d->src_rate = psr > 0u ? psr : CC_OUT_RATE;
            ok = 1;
        }
    }
#endif

    if (!ok) {
        container_decoder_close(d);
        return NULL;
    }
    d->duration_sec = (f32)cc_sanitize_duration((f64)d->duration_sec);
    if (out_duration_sec) *out_duration_sec = d->duration_sec;
    if (out_sample_rate) *out_sample_rate = (d->src_rate > 0u) ? d->src_rate : CC_OUT_RATE;
    return d;
}

b32 container_decoder_seek_sec(ContainerDecoder *dec, f32 pos_sec) {
    if (!dec) return 0;
    if (!isfinite(pos_sec) || pos_sec < 0.0f) pos_sec = 0.0f;
    if (dec->kind == CC_DEC_OGG_OPUS) return cc_ogg_opus_seek(dec, pos_sec);
    if (dec->kind == CC_DEC_MKV) return cc_mkv_seek(dec, pos_sec);
#ifdef _WIN32
    if (dec->kind == CC_DEC_WIN_MF) return cc_mf_seek(dec, pos_sec);
#else
    if (dec->kind == CC_DEC_MP4_POSIX) return cc_mp4_posix_seek(dec, pos_sec);
    if (dec->kind == CC_DEC_FFMPEG) {
        if (pos_sec < 0.0f) pos_sec = 0.0f;
        if (dec->duration_sec > 0.0f && pos_sec > dec->duration_sec) pos_sec = dec->duration_sec;
        if (!cc_ff_spawn(dec, pos_sec)) return 0;
        dec->seek_base_sec = (f64)pos_sec;
        dec->out_frames_delivered = 0u;
        return 1;
    }
#endif
    return 0;
}

static i32 cc_fill_src(ContainerDecoder *d) {
    if (d->kind == CC_DEC_OGG_OPUS) return cc_ogg_opus_fill(d);
    if (d->kind == CC_DEC_MKV) return cc_mkv_fill(d);
#ifdef _WIN32
    if (d->kind == CC_DEC_WIN_MF) return cc_mf_fill(d);
#else
    if (d->kind == CC_DEC_MP4_POSIX) return cc_mp4_posix_fill(d);
#endif
    return 0;
}

i32 container_decoder_read_48k_stereo(ContainerDecoder *dec, f32 *out_stereo, i32 out_frames) {
    if (!dec || !out_stereo || out_frames <= 0) return 0;

#ifndef _WIN32
    if (dec->kind == CC_DEC_FFMPEG) {
        i32 got = cc_ff_read_exact(dec, out_stereo, out_frames);
        dec->out_frames_delivered += (u64)(got > 0 ? got : 0);
        return got;
    }
#endif

    i32 written = 0;
    while (written < out_frames) {
        if (dec->src_len == 0 || dec->src_cursor >= (f64)dec->src_len) {
            if (dec->src_len > 0) {
                dec->last_l = dec->src_buf[(dec->src_len - 1) * 2];
                dec->last_r = dec->src_buf[(dec->src_len - 1) * 2 + 1];
            }
            f64 frac = (dec->src_len > 0) ? (dec->src_cursor - (f64)dec->src_len) : 0.0;
            if (cc_fill_src(dec) <= 0) break;
            if (dec->src_rate != CC_OUT_RATE && frac >= 0.0 && frac < (f64)dec->src_len) {
                dec->src_cursor = frac;
            }
        }

        if (dec->src_rate == CC_OUT_RATE || dec->src_rate == 0u) {
            i32 start = (i32)dec->src_cursor;
            i32 avail = dec->src_len - start;
            i32 take = out_frames - written;
            if (take > avail) take = avail;
            if (take <= 0) break;
            memcpy(out_stereo + (usize)written * 2u,
                   dec->src_buf + (usize)start * 2u,
                   (usize)take * 2u * sizeof(f32));
            written += take;
            dec->src_cursor += (f64)take;
        } else {
            f64 step = (f64)dec->src_rate / (f64)CC_OUT_RATE;
            while (written < out_frames && dec->src_cursor < (f64)dec->src_len) {
                i32 idx = (i32)floor(dec->src_cursor);
                f32 t = (f32)(dec->src_cursor - (f64)idx);
                f32 l0, r0, l1, r1;
                if (idx < 0) {
                    l0 = dec->last_l;
                    r0 = dec->last_r;
                } else {
                    l0 = dec->src_buf[idx * 2];
                    r0 = dec->src_buf[idx * 2 + 1];
                }
                i32 idx1 = idx + 1;
                if (idx1 < dec->src_len) {
                    l1 = dec->src_buf[idx1 * 2];
                    r1 = dec->src_buf[idx1 * 2 + 1];
                } else {
                    l1 = l0;
                    r1 = r0;
                }
                out_stereo[written * 2]     = l0 + (l1 - l0) * t;
                out_stereo[written * 2 + 1] = r0 + (r1 - r0) * t;
                written++;
                dec->src_cursor += step;
            }
        }
    }

    dec->out_frames_delivered += (u64)(written > 0 ? written : 0);
    return written;
}

f32 container_decoder_position_sec(const ContainerDecoder *dec) {
    if (!dec) return 0.0f;
    f64 p = dec->seek_base_sec + (f64)dec->out_frames_delivered / (f64)CC_OUT_RATE;
    if (dec->duration_sec > 0.0f && p > (f64)dec->duration_sec) p = (f64)dec->duration_sec;
    return (f32)p;
}

void container_decoder_close(ContainerDecoder *dec) {
    if (!dec) return;
    if (dec->opus) {
        g_cc_opus.destroy(dec->opus);
        dec->opus = NULL;
    }
#ifdef FASTC_HAS_BUILTIN_OPUS
    if (dec->opus_ms) {
        opus_multistream_decoder_destroy(dec->opus_ms);
        dec->opus_ms = NULL;
    }
    free(dec->opus_ms_buf);
    dec->opus_ms_buf = NULL;
#endif
    if (dec->vorbis) {
        stb_vorbis_close(dec->vorbis);
        dec->vorbis = NULL;
    }
    free(dec->vorbis_page_buf);
    free(dec->ogg_pg);
    free(dec->pkt_buf);
    free(dec->mkv_blk_buf);
    cc_mkv_info_free(&dec->mkv);
#ifndef _WIN32
    cc_mp4_table_free(&dec->mp4);
    if (dec->faad) {
        g_cc_faad.close(dec->faad);
        dec->faad = NULL;
    }
    cc_ff_stop(dec);
#endif
#ifdef _WIN32
    if (dec->mf_reader) {
        dec->mf_reader->lpVtbl->Release(dec->mf_reader);
        dec->mf_reader = NULL;
    }
    if (dec->mf_started) {
        g_cc_mf.MFShutdown();
        dec->mf_started = 0;
    }
    if (dec->mf_com_init) {
        g_cc_mf.CoUninitialize();
        dec->mf_com_init = 0;
    }
#endif
    if (dec->fp) {
        fclose(dec->fp);
        dec->fp = NULL;
    }
    free(dec);
}
