/*
 * Single compilation unit for zero-dep public-domain audio decoders:
 *   - dr_wav  (WAV)
 *   - dr_mp3  (MP3)
 *   - dr_flac (FLAC)
 *   - stb_vorbis (OGG Vorbis)
 *   - raw PCM (.pcm / .raw: 48kHz stereo float32 or 44.1kHz stereo s16le fallback)
 *
 * Includes linear resampler to 48kHz stereo float32 for HostAudio output.
 */

#include "codecs_impl.h"

#define DR_WAV_IMPLEMENTATION
#define DR_WAV_NO_STDIO
#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#define DR_MP3_NO_SIMD
#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#define DR_FLAC_NO_OGG
#define DR_FLAC_NO_SIMD
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_NO_INTEGER_CONVERSION
#define STB_VORBIS_NO_COMMENTS
#define STB_VORBIS_MAX_CHANNELS 8
#include "dr_wav.h"
#include "dr_mp3.h"
#include "dr_flac.h"
#define int64  stbv_internal_int64
#define uint64 stbv_internal_uint64
#include "stb_vorbis.c"
#undef int64
#undef uint64

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <io.h>
#include <fcntl.h>

static int codec_utf8_to_wide_long(const char *utf8, wchar_t *out, int cap) {
    if (!utf8 || !out || cap <= 0) return 0;
    wchar_t tmp[4096];
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, tmp, 4096);
    if (n <= 0) {
        out[0] = L'\0';
        return 0;
    }
    size_t len = (size_t)(n - 1);
    int already_ext = (len >= 4 && tmp[0] == L'\\' && tmp[1] == L'\\' &&
                       (tmp[2] == L'?' || tmp[2] == L'.') && tmp[3] == L'\\');
    if (len >= 248 && !already_ext) {
        for (size_t i = 0; i < len; ++i) {
            if (tmp[i] == L'/') tmp[i] = L'\\';
        }
        int is_unc = (len >= 2 && tmp[0] == L'\\' && tmp[1] == L'\\');
        const wchar_t *prefix = is_unc ? L"\\\\?\\UNC\\" : L"\\\\?\\";
        size_t plen = is_unc ? 8u : 4u;
        const wchar_t *src = is_unc ? (tmp + 2) : tmp;
        size_t slen = is_unc ? (len - 2u) : len;
        if (plen + slen + 1u > (size_t)cap) {
            out[0] = L'\0';
            return 0;
        }
        memcpy(out, prefix, plen * sizeof(wchar_t));
        memcpy(out + plen, src, (slen + 1u) * sizeof(wchar_t));
        return 1;
    }
    if (len + 1u > (size_t)cap) {
        out[0] = L'\0';
        return 0;
    }
    memcpy(out, tmp, (len + 1u) * sizeof(wchar_t));
    return 1;
}
#endif

static const char *codec_basename(const char *path) {
    if (!path) return "";
    const char *s1 = strrchr(path, '/');
    const char *s2 = strrchr(path, '\\');
    const char *s = (s1 && s2) ? (s1 > s2 ? s1 : s2) : (s1 ? s1 : s2);
    return (s && s[1]) ? (s + 1) : path;
}

enum {
    CODEC_FMT_WAV  = 1,
    CODEC_FMT_MP3  = 2,
    CODEC_FMT_FLAC = 3,
    CODEC_FMT_OGG  = 4,
    CODEC_FMT_PCM  = 5,
    CODEC_OUT_RATE = 48000,
    CODEC_SRC_BUF_FRAMES = 1024,
};

struct MediaDecoder {
    u8   fmt;
    u32  src_rate;
    u32  src_channels;
    u64  total_src_frames;
    u64  cur_src_frame;
    f32  duration_sec;

    drwav       wav;
    drmp3       mp3;
    drflac     *flac;
    stb_vorbis *ogg;
    FILE       *pcm_fp;
    FILE       *owned_fp; /* Share-delete FILE* backing dr_wav/dr_mp3/dr_flac on Windows */
    int         pcm_is_f32;

    /* Source-rate stereo float buffer for linear resampling to 48kHz. */
    f32  src_buf[CODEC_SRC_BUF_FRAMES * 2];
    i32  src_len;     /* valid stereo frames in src_buf */
    f64  src_cursor;  /* fractional index into src_buf */
    f32  last_l;
    f32  last_r;
    int  eof;
};

/* Open read-only with FILE_SHARE_DELETE on Windows so playing tracks can be
 * deleted, renamed, or moved in Explorer without sharing-violation locks. */
static FILE *codec_fopen_rb(const char *path) {
#ifdef _WIN32
    wchar_t wpath[4096];
    if (!codec_utf8_to_wide_long(path, wpath, 4096)) return NULL;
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

static size_t codec_fp_read(void *ud, void *out, size_t n) {
    return fread(out, 1, n, (FILE *)ud);
}
static int codec_fp_seek_impl(FILE *fp, i64 offset, int origin_idx) {
    int whence = (origin_idx == 1) ? SEEK_CUR : (origin_idx == 2) ? SEEK_END : SEEK_SET;
#ifdef _WIN32
    return _fseeki64(fp, (__int64)offset, whence) == 0 ? 1 : 0;
#else
    return fseeko(fp, (off_t)offset, whence) == 0 ? 1 : 0;
#endif
}
static int codec_fp_tell_impl(FILE *fp, i64 *cursor) {
#ifdef _WIN32
    __int64 pos = _ftelli64(fp);
#else
    off_t pos = ftello(fp);
#endif
    if (pos < 0) return 0;
    *cursor = (i64)pos;
    return 1;
}
static drwav_bool32 codec_wav_seek(void *ud, int off, drwav_seek_origin orig) {
    int oi = (orig == DRWAV_SEEK_CUR) ? 1 : (orig == DRWAV_SEEK_END) ? 2 : 0;
    return codec_fp_seek_impl((FILE *)ud, (i64)off, oi) ? DRWAV_TRUE : DRWAV_FALSE;
}
static drwav_bool32 codec_wav_tell(void *ud, drwav_int64 *cur) {
    i64 pos = 0;
    if (!codec_fp_tell_impl((FILE *)ud, &pos)) return DRWAV_FALSE;
    *cur = (drwav_int64)pos;
    return DRWAV_TRUE;
}
static drmp3_bool32 codec_mp3_seek(void *ud, int off, drmp3_seek_origin orig) {
    int oi = (orig == DRMP3_SEEK_CUR) ? 1 : (orig == DRMP3_SEEK_END) ? 2 : 0;
    return codec_fp_seek_impl((FILE *)ud, (i64)off, oi) ? DRMP3_TRUE : DRMP3_FALSE;
}
static drmp3_bool32 codec_mp3_tell(void *ud, drmp3_int64 *cur) {
    i64 pos = 0;
    if (!codec_fp_tell_impl((FILE *)ud, &pos)) return DRMP3_FALSE;
    *cur = (drmp3_int64)pos;
    return DRMP3_TRUE;
}
static drflac_bool32 codec_flac_seek(void *ud, int off, drflac_seek_origin orig) {
    int oi = (orig == DRFLAC_SEEK_CUR) ? 1 : (orig == DRFLAC_SEEK_END) ? 2 : 0;
    return codec_fp_seek_impl((FILE *)ud, (i64)off, oi) ? DRFLAC_TRUE : DRFLAC_FALSE;
}
static drflac_bool32 codec_flac_tell(void *ud, drflac_int64 *cur) {
    i64 pos = 0;
    if (!codec_fp_tell_impl((FILE *)ud, &pos)) return DRFLAC_FALSE;
    *cur = (drflac_int64)pos;
    return DRFLAC_TRUE;
}

static int codec_wav_init(drwav *w, const char *path, FILE **out_fp) {
    if (out_fp) *out_fp = NULL;
    FILE *fp = codec_fopen_rb(path);
    if (!fp) return 0;
    if (!drwav_init(w, codec_fp_read, codec_wav_seek, codec_wav_tell, fp, NULL)) {
        fclose(fp);
        return 0;
    }
    if (out_fp) *out_fp = fp;
    return 1;
}

static drflac *codec_flac_open(const char *path, FILE **out_fp) {
    if (out_fp) *out_fp = NULL;
    FILE *fp = codec_fopen_rb(path);
    if (!fp) return NULL;
    drflac *f = drflac_open(codec_fp_read, codec_flac_seek, codec_flac_tell, fp, NULL);
    if (!f) {
        fclose(fp);
        return NULL;
    }
    if (out_fp) *out_fp = fp;
    return f;
}

static int codec_mp3_init(drmp3 *m, const char *path, FILE **out_fp) {
    if (out_fp) *out_fp = NULL;
    FILE *fp = codec_fopen_rb(path);
    if (!fp) return 0;
    if (!drmp3_init(m, codec_fp_read, codec_mp3_seek, codec_mp3_tell, NULL, fp, NULL)) {
        fclose(fp);
        return 0;
    }
    if (out_fp) *out_fp = fp;
    return 1;
}

static stb_vorbis *codec_ogg_open(const char *path, int *err) {
    FILE *fp = codec_fopen_rb(path);
    if (!fp) return NULL;
    stb_vorbis *v = stb_vorbis_open_file(fp, 1, err, NULL);
    if (!v) fclose(fp);
    return v;
}

static int probe_pcm_file(const char *path, u64 *out_frames, u32 *out_rate, int *out_is_f32) {
    FILE *fp = codec_fopen_rb(path);
    if (!fp) return 0;
    i64 sz = 0;
    int seek_ok = codec_fp_seek_impl(fp, 0, 2) && codec_fp_tell_impl(fp, &sz);
    fclose(fp);
    if (!seek_ok || sz <= 0) return 0;
    /* Convention: .f32/.pcm32 or filenames containing "f32" -> 48kHz stereo f32; default .pcm/.raw -> 44.1kHz stereo s16le. */
    const char *base = codec_basename(path);
    int is_f32 = (strstr(base, "f32") != NULL || strstr(base, "F32") != NULL);
    u32 rate = is_f32 ? 48000u : 44100u;
    u64 bpf = is_f32 ? 8u : 4u;
    if (out_frames) *out_frames = (u64)sz / bpf;
    if (out_rate) *out_rate = rate;
    if (out_is_f32) *out_is_f32 = is_f32;
    return 1;
}

b32 media_codec_probe(const char *path, u8 fmt, f32 *out_duration_sec, u32 *out_sample_rate) {
    if (out_duration_sec) *out_duration_sec = 0.0f;
    if (out_sample_rate) *out_sample_rate = 0;
    if (!path || !path[0]) return 0;

    if (fmt == CODEC_FMT_WAV) {
        drwav w;
        FILE *fp = NULL;
        if (!codec_wav_init(&w, path, &fp)) return 0;
        u32 rate = w.sampleRate > 0 ? w.sampleRate : 48000u;
        f32 dur = (f32)((f64)w.totalPCMFrameCount / (f64)rate);
        drwav_uninit(&w);
        if (fp) fclose(fp);
        if (out_duration_sec) *out_duration_sec = dur;
        if (out_sample_rate) *out_sample_rate = rate;
        return 1;
    }
    if (fmt == CODEC_FMT_FLAC) {
        FILE *fp = NULL;
        drflac *f = codec_flac_open(path, &fp);
        if (!f) return 0;
        u32 rate = f->sampleRate > 0 ? f->sampleRate : 48000u;
        f32 dur = (f32)((f64)f->totalPCMFrameCount / (f64)rate);
        drflac_close(f);
        if (fp) fclose(fp);
        if (out_duration_sec) *out_duration_sec = dur;
        if (out_sample_rate) *out_sample_rate = rate;
        return 1;
    }
    if (fmt == CODEC_FMT_MP3) {
        drmp3 m;
        FILE *fp = NULL;
        if (!codec_mp3_init(&m, path, &fp)) return 0;
        u32 rate = m.sampleRate > 0 ? m.sampleRate : 44100u;
        u64 frames = drmp3_get_pcm_frame_count(&m);
        f32 dur = (f32)((f64)frames / (f64)rate);
        drmp3_uninit(&m);
        if (fp) fclose(fp);
        if (out_duration_sec) *out_duration_sec = dur;
        if (out_sample_rate) *out_sample_rate = rate;
        return 1;
    }
    if (fmt == CODEC_FMT_OGG) {
        int err = 0;
        stb_vorbis *v = codec_ogg_open(path, &err);
        if (!v) return 0;
        stb_vorbis_info info = stb_vorbis_get_info(v);
        u32 rate = info.sample_rate > 0 ? info.sample_rate : 44100u;
        f32 dur = stb_vorbis_stream_length_in_seconds(v);
        stb_vorbis_close(v);
        if (out_duration_sec) *out_duration_sec = dur;
        if (out_sample_rate) *out_sample_rate = rate;
        return 1;
    }
    if (fmt == CODEC_FMT_PCM) {
        u64 frames = 0;
        u32 rate = 44100u;
        int is_f32 = 0;
        if (!probe_pcm_file(path, &frames, &rate, &is_f32)) return 0;
        if (out_duration_sec) *out_duration_sec = (f32)((f64)frames / (f64)rate);
        if (out_sample_rate) *out_sample_rate = rate;
        return 1;
    }
    return 0;
}

static u16 rd_u16_le(const u8 *p) {
    return (u16)p[0] | ((u16)p[1] << 8);
}

static u32 rd_u32_le(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static u32 rd_u32_be(const u8 *p) {
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

static u64 rd_u64_le(const u8 *p) {
    return (u64)rd_u32_le(p) | ((u64)rd_u32_le(p + 4) << 32);
}

typedef struct {
    u32 sample_rate;
    u32 bitrate_kbps;
    u32 frame_bytes;
    u32 spf;
    int mpeg1;
    int mono;
} Mp3FrameHdr;

static int parse_mp3_hdr(const u8 *b, Mp3FrameHdr *out) {
    if (b[0] != 0xFFu || (b[1] & 0xE0u) != 0xE0u) return 0;
    u32 ver   = (b[1] >> 3) & 3u;
    u32 layer = (b[1] >> 1) & 3u;
    u32 br_i  = (b[2] >> 4) & 15u;
    u32 sr_i  = (b[2] >> 2) & 3u;
    u32 pad   = (b[2] >> 1) & 1u;
    u32 mode  = (b[3] >> 6) & 3u;
    if (ver == 1u || layer == 0u || br_i == 0u || br_i == 15u || sr_i == 3u) return 0;

    static const u16 SR_TBL[4][3] = {
        { 11025, 12000,  8000 }, /* MPEG 2.5 */
        {     0,     0,     0 },
        { 22050, 24000, 16000 }, /* MPEG 2 */
        { 44100, 48000, 32000 }, /* MPEG 1 */
    };
    static const u16 BR_V1_L1[16] = { 0,32,64,96,128,160,192,224,256,288,320,352,384,416,448,0 };
    static const u16 BR_V1_L2[16] = { 0,32,48,56, 64, 80, 96,112,128,160,192,224,256,320,384,0 };
    static const u16 BR_V1_L3[16] = { 0,32,40,48, 56, 64, 80, 96,112,128,160,192,224,256,320,0 };
    static const u16 BR_V2_L1[16] = { 0,32,48,56, 64, 80, 96,112,128,144,160,176,192,224,256,0 };
    static const u16 BR_V2_L23[16]= { 0, 8,16,24, 32, 40, 48, 56, 64, 80, 96,112,128,144,160,0 };

    u32 sr = SR_TBL[ver][sr_i];
    if (sr == 0u) return 0;
    int mpeg1 = (ver == 3u);
    u32 br = 0u;
    if (mpeg1) {
        br = (layer == 3u) ? BR_V1_L1[br_i] : (layer == 2u) ? BR_V1_L2[br_i] : BR_V1_L3[br_i];
    } else {
        br = (layer == 3u) ? BR_V2_L1[br_i] : BR_V2_L23[br_i];
    }
    if (br == 0u) return 0;

    u32 spf = 1152u;
    u32 fsz = 0u;
    if (layer == 3u) {
        spf = 384u;
        fsz = (12u * br * 1000u / sr + pad) * 4u;
    } else if (layer == 2u) {
        spf = 1152u;
        fsz = 144u * br * 1000u / sr + pad;
    } else {
        spf = mpeg1 ? 1152u : 576u;
        fsz = (mpeg1 ? 144u : 72u) * br * 1000u / sr + pad;
    }
    if (fsz < 16u || fsz > 8192u) return 0;
    out->sample_rate = sr;
    out->bitrate_kbps = br;
    out->frame_bytes = fsz;
    out->spf = spf;
    out->mpeg1 = mpeg1;
    out->mono = (mode == 3u);
    return 1;
}

static int probe_wav_buf(const u8 *buf, usize got, f32 *out_dur, u32 *out_rate) {
    if (got < 44u || memcmp(buf, "RIFF", 4) != 0 || memcmp(buf + 8, "WAVE", 4) != 0) return 0;
    u16 fmt_tag = 0;
    u16 block_align = 0;
    u32 rate = 0;
    int have_fmt = 0;
    usize off = 12u;
    static const u8 KS_GUID_TAIL[12] = {
        0x00u, 0x00u, 0x10u, 0x00u, 0x80u, 0x00u, 0x00u, 0xaau, 0x00u, 0x38u, 0x9bu, 0x71u
    };
    while (off + 8u <= got) {
        const u8 *cid = buf + off;
        u32 csz = rd_u32_le(buf + off + 4u);
        off += 8u;
        if (memcmp(cid, "fmt ", 4) == 0 && csz >= 16u && off + 16u <= got) {
            fmt_tag = rd_u16_le(buf + off);
            rate = rd_u32_le(buf + off + 4u);
            block_align = rd_u16_le(buf + off + 12u);
            if (fmt_tag == 0xFFFEu) {
                if (csz >= 40u && off + 40u <= got &&
                    memcmp(buf + off + 28u, KS_GUID_TAIL, sizeof(KS_GUID_TAIL)) == 0) {
                    u32 sub_tag = rd_u32_le(buf + off + 24u);
                    if (sub_tag == 1u || sub_tag == 3u) {
                        fmt_tag = (u16)sub_tag;
                        have_fmt = 1;
                    }
                }
            } else {
                have_fmt = 1;
            }
        } else if (memcmp(cid, "data", 4) == 0) {
            if (have_fmt && (fmt_tag == 1u || fmt_tag == 3u) && rate > 0u && block_align > 0u) {
                *out_dur = (f32)((f64)csz / ((f64)block_align * (f64)rate));
                *out_rate = rate;
                return 1;
            }
            return 0;
        }
        u64 step = (u64)csz + (u64)(csz & 1u);
        if (step > got - off) break;
        off += (usize)step;
    }
    return 0;
}

static int probe_flac_buf(const u8 *buf, usize got, f32 *out_dur, u32 *out_rate) {
    if (got < 42u || memcmp(buf, "fLaC", 4) != 0) return 0;
    u8 btype = buf[4] & 0x7Fu;
    u32 blen = ((u32)buf[5] << 16) | ((u32)buf[6] << 8) | (u32)buf[7];
    if (btype != 0u || blen < 34u) return 0;
    u32 rate = ((u32)buf[18] << 12) | ((u32)buf[19] << 4) | ((u32)buf[20] >> 4);
    u64 total = (((u64)(buf[21] & 0x0Fu)) << 32) |
                ((u64)buf[22] << 24) | ((u64)buf[23] << 16) |
                ((u64)buf[24] << 8)  | (u64)buf[25];
    if (rate == 0u || total == 0u) return 0;
    *out_dur = (f32)((f64)total / (f64)rate);
    *out_rate = rate;
    return 1;
}

static int probe_mp3_fast(FILE *fp, const u8 *buf, usize got, u64 file_size,
                          f32 *out_dur, u32 *out_rate) {
    u64 audio_off = 0;
    /* Skip up to 8 stacked leading ID3v2 tags cleanly. */
    for (int id3_n = 0; id3_n < 8; ++id3_n) {
        u8 hdr_buf[10];
        const u8 *h = NULL;
        if (audio_off + 10u <= got) {
            h = buf + (usize)audio_off;
        } else if (fp && audio_off + 10u <= file_size) {
            if (!codec_fp_seek_impl(fp, (i64)audio_off, 0)) break;
            if (fread(hdr_buf, 1, 10, fp) != 10) break;
            h = hdr_buf;
        } else {
            break;
        }
        if (memcmp(h, "ID3", 3) != 0 ||
            h[3] == 0xFFu || h[4] == 0xFFu ||
            (h[6] & 0x80u) != 0 || (h[7] & 0x80u) != 0 ||
            (h[8] & 0x80u) != 0 || (h[9] & 0x80u) != 0) {
            break;
        }
        u64 tag_sz = ((u64)h[6] << 21) | ((u64)h[7] << 14) | ((u64)h[8] << 7) | (u64)h[9];
        u64 step = 10u + tag_sz + ((h[5] & 0x10u) ? 10u : 0u);
        if (file_size > 0u && step > file_size - audio_off) return 0;
        audio_off += step;
    }

    u8 tail_hdr[16384];
    const u8 *scan = buf;
    usize scan_len = got;
    u64 scan_base = 0;
    if (audio_off < got) {
        scan = buf + (usize)audio_off;
        scan_len = got - (usize)audio_off;
        scan_base = audio_off;
    } else if (fp && audio_off < file_size) {
        if (!codec_fp_seek_impl(fp, (i64)audio_off, 0)) return 0;
        scan_len = fread(tail_hdr, 1, sizeof(tail_hdr), fp);
        scan = tail_hdr;
        scan_base = audio_off;
    } else {
        return 0;
    }
    if (scan_len < 32u) return 0;

    /* Find first valid MPEG frame confirmed by a valid second frame immediately after it. */
    usize first_off = 0;
    Mp3FrameHdr h0;
    int found = 0;
    usize limit = scan_len > 4u ? scan_len - 4u : 0u;
    for (usize i = 0; i < limit; ++i) {
        if (scan[i] != 0xFFu) continue;
        if (!parse_mp3_hdr(scan + i, &h0)) continue;
        if (i + h0.frame_bytes + 4u <= scan_len) {
            Mp3FrameHdr h1;
            if (parse_mp3_hdr(scan + i + h0.frame_bytes, &h1) &&
                h1.sample_rate == h0.sample_rate) {
                first_off = i;
                found = 1;
                break;
            }
        }
    }
    if (!found) return 0;

    /* 1. Exact VBR/LAME Xing or Info tag inside first frame. */
    usize side = h0.mpeg1 ? (h0.mono ? 17u : 32u) : (h0.mono ? 9u : 17u);
    usize xoff = first_off + 4u + side;
    if (xoff + 12u <= first_off + h0.frame_bytes && xoff + 12u <= scan_len) {
        if (memcmp(scan + xoff, "Xing", 4) == 0 || memcmp(scan + xoff, "Info", 4) == 0) {
            u32 flags = rd_u32_be(scan + xoff + 4u);
            if (flags & 1u) {
                u32 frames = rd_u32_be(scan + xoff + 8u);
                if (frames > 0u) {
                    *out_dur = (f32)(((f64)frames * (f64)h0.spf) / (f64)h0.sample_rate);
                    *out_rate = h0.sample_rate;
                    return 1;
                }
            }
        }
    }
    /* 2. Exact VBRI tag inside first frame (Fraunhofer encoder). */
    usize voff = first_off + 4u + 32u;
    if (voff + 18u <= first_off + h0.frame_bytes && voff + 18u <= scan_len &&
        memcmp(scan + voff, "VBRI", 4) == 0) {
        u32 frames = rd_u32_be(scan + voff + 14u);
        if (frames > 0u) {
            *out_dur = (f32)(((f64)frames * (f64)h0.spf) / (f64)h0.sample_rate);
            *out_rate = h0.sample_rate;
            return 1;
        }
    }
    /* 3. Fast O(1) CBR check: verify 4..16 consecutive frames share the same bitrate. */
    usize cur = first_off;
    int valid_frames = 0;
    int is_cbr = 1;
    while (valid_frames < 16 && cur + 4u <= scan_len) {
        Mp3FrameHdr hf;
        if (!parse_mp3_hdr(scan + cur, &hf) || hf.sample_rate != h0.sample_rate) break;
        if (hf.bitrate_kbps != h0.bitrate_kbps) {
            is_cbr = 0;
            break;
        }
        valid_frames++;
        cur += hf.frame_bytes;
    }
    if (is_cbr && valid_frames >= 4 && file_size > scan_base + first_off) {
        u64 audio_bytes = file_size - (scan_base + first_off);
        if (audio_bytes > 128u) audio_bytes -= 128u; /* conservative ID3v1 adjustment */
        *out_dur = (f32)((f64)audio_bytes * 8.0 / ((f64)h0.bitrate_kbps * 1000.0));
        *out_rate = h0.sample_rate;
        return 1;
    }
    return 0;
}

static int probe_ogg_fast(FILE *fp, u8 *buf, usize got, u64 file_size,
                          f32 *out_dur, u32 *out_rate) {
    if (!fp || got < 64u || memcmp(buf, "OggS", 4) != 0) return 0;
    usize segs = (usize)buf[26];
    usize pay = 27u + segs;
    if (pay + 30u > got || memcmp(buf + pay, "\x01vorbis", 7) != 0) return 0;
    u32 rate = rd_u32_le(buf + pay + 12u);
    if (rate == 0u) return 0;

    u64 tail_off = file_size > 65536u ? (file_size - 65536u) : 0u;
    if (tail_off > 0u) {
        if (!codec_fp_seek_impl(fp, (i64)tail_off, 0)) return 0;
        got = fread(buf, 1, 65536u, fp);
    }
    if (got < 27u) return 0;
    for (isize i = (isize)got - 27; i >= 0; --i) {
        if (buf[i] == 'O' && buf[i + 1] == 'g' && buf[i + 2] == 'g' && buf[i + 3] == 'S' &&
            buf[i + 4] == 0u) {
            i64 gran = (i64)rd_u64_le(buf + i + 6);
            if (gran > 0) {
                *out_dur = (f32)((f64)gran / (f64)rate);
                *out_rate = rate;
                return 1;
            }
        }
    }
    return 0;
}

b32 media_codec_probe_fast(const char *path, u8 fmt, u64 file_size,
                           u8 *scratch_64k,
                           f32 *out_duration_sec, u32 *out_sample_rate, u64 *out_hash) {
    if (out_duration_sec) *out_duration_sec = 0.0f;
    if (out_sample_rate) *out_sample_rate = 48000u;
    if (out_hash) *out_hash = 0ULL;
    if (!path || !path[0] || !scratch_64k) return 0;

    FILE *fp = codec_fopen_rb(path);
    if (!fp) return 0;
    if (file_size == 0u) {
        if (codec_fp_seek_impl(fp, 0, 2)) {
            i64 end_pos = 0;
            if (codec_fp_tell_impl(fp, &end_pos) && end_pos > 0) file_size = (u64)end_pos;
            codec_fp_seek_impl(fp, 0, 0);
        }
    }
    usize got = fread(scratch_64k, 1, 65536u, fp);

    /* Exact same FNV-1a 64-bit hash as hash_audio_file_fast(path, file_size). */
    u64 h = fnv1a_bytes(FNV1A_64_OFFSET, &file_size, sizeof(file_size));
    if (got > 0u) h = fnv1a_bytes(h, scratch_64k, got);
    if (out_hash) *out_hash = h ? h : 1ULL;

    f32 dur = 0.0f;
    u32 rate = 48000u;
    int fast_ok = 0;
    if (fmt == CODEC_FMT_PCM) {
        const char *base = codec_basename(path);
        int is_f32 = (strstr(base, "f32") != NULL || strstr(base, "F32") != NULL);
        rate = is_f32 ? 48000u : 44100u;
        u64 bpf = is_f32 ? 8u : 4u;
        dur = (f32)((f64)(file_size / bpf) / (f64)rate);
        fast_ok = 1;
    } else if (fmt == CODEC_FMT_WAV) {
        fast_ok = probe_wav_buf(scratch_64k, got, &dur, &rate);
    } else if (fmt == CODEC_FMT_FLAC) {
        fast_ok = probe_flac_buf(scratch_64k, got, &dur, &rate);
    } else if (fmt == CODEC_FMT_MP3) {
        fast_ok = probe_mp3_fast(fp, scratch_64k, got, file_size, &dur, &rate);
    } else if (fmt == CODEC_FMT_OGG) {
        fast_ok = probe_ogg_fast(fp, scratch_64k, got, file_size, &dur, &rate);
    }
    fclose(fp);

    if (!fast_ok) {
        if (!media_codec_probe(path, fmt, &dur, &rate)) return 0;
    }
    if (out_duration_sec) *out_duration_sec = dur;
    if (out_sample_rate) *out_sample_rate = rate;
    return 1;
}

MediaDecoder *media_codec_open(const char *path, u8 fmt, f32 *out_duration_sec, u32 *out_sample_rate) {
    if (!path || !path[0]) return NULL;
    MediaDecoder *d = (MediaDecoder *)calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->fmt = fmt;

    if (fmt == CODEC_FMT_WAV) {
        if (!codec_wav_init(&d->wav, path, &d->owned_fp)) { free(d); return NULL; }
        if (d->wav.channels == 0u || d->wav.channels > 64u) {
            drwav_uninit(&d->wav);
            if (d->owned_fp) fclose(d->owned_fp);
            free(d);
            return NULL;
        }
        d->src_rate = d->wav.sampleRate > 0 ? d->wav.sampleRate : 48000u;
        d->src_channels = d->wav.channels;
        d->total_src_frames = d->wav.totalPCMFrameCount;
    } else if (fmt == CODEC_FMT_FLAC) {
        d->flac = codec_flac_open(path, &d->owned_fp);
        if (!d->flac) { free(d); return NULL; }
        if (d->flac->channels == 0u || d->flac->channels > 64u) {
            drflac_close(d->flac);
            if (d->owned_fp) fclose(d->owned_fp);
            free(d);
            return NULL;
        }
        d->src_rate = d->flac->sampleRate > 0 ? d->flac->sampleRate : 48000u;
        d->src_channels = d->flac->channels;
        d->total_src_frames = d->flac->totalPCMFrameCount;
    } else if (fmt == CODEC_FMT_MP3) {
        if (!codec_mp3_init(&d->mp3, path, &d->owned_fp)) { free(d); return NULL; }
        if (d->mp3.channels == 0u || d->mp3.channels > 64u) {
            drmp3_uninit(&d->mp3);
            if (d->owned_fp) fclose(d->owned_fp);
            free(d);
            return NULL;
        }
        d->src_rate = d->mp3.sampleRate > 0 ? d->mp3.sampleRate : 44100u;
        d->src_channels = d->mp3.channels;
        d->total_src_frames = drmp3_get_pcm_frame_count(&d->mp3);
    } else if (fmt == CODEC_FMT_OGG) {
        int err = 0;
        d->ogg = codec_ogg_open(path, &err);
        if (!d->ogg) { free(d); return NULL; }
        stb_vorbis_info info = stb_vorbis_get_info(d->ogg);
        if (info.channels <= 0 || info.channels > 64) {
            stb_vorbis_close(d->ogg);
            free(d);
            return NULL;
        }
        d->src_rate = info.sample_rate > 0 ? info.sample_rate : 44100u;
        d->src_channels = (u32)info.channels;
        d->total_src_frames = (u64)stb_vorbis_stream_length_in_samples(d->ogg);
    } else if (fmt == CODEC_FMT_PCM) {
        if (!probe_pcm_file(path, &d->total_src_frames, &d->src_rate, &d->pcm_is_f32)) {
            free(d);
            return NULL;
        }
        d->pcm_fp = codec_fopen_rb(path);
        if (!d->pcm_fp) { free(d); return NULL; }
        d->src_channels = 2u;
    } else {
        free(d);
        return NULL;
    }

    d->duration_sec = d->src_rate > 0 ? (f32)((f64)d->total_src_frames / (f64)d->src_rate) : 0.0f;
    if (out_duration_sec) *out_duration_sec = d->duration_sec;
    if (out_sample_rate) *out_sample_rate = d->src_rate;
    return d;
}

static i32 decode_raw_stereo(MediaDecoder *d, f32 *dst, i32 max_frames) {
    if (max_frames <= 0 || d->eof) return 0;
    f32 tmp[CODEC_SRC_BUF_FRAMES * 8];
    i32 src_ch = (i32)d->src_channels;
    if (src_ch <= 0 || src_ch > 64) {
        d->eof = 1;
        return 0;
    }
    i32 buf_frames = (i32)(sizeof(tmp) / (sizeof(f32) * (size_t)src_ch));
    if (buf_frames <= 0) {
        d->eof = 1;
        return 0;
    }
    if (max_frames > buf_frames) max_frames = buf_frames;

    i32 got = 0;
    if (d->fmt == CODEC_FMT_WAV) {
        got = (i32)drwav_read_pcm_frames_f32(&d->wav, (drwav_uint64)max_frames, tmp);
    } else if (d->fmt == CODEC_FMT_FLAC && d->flac) {
        got = (i32)drflac_read_pcm_frames_f32(d->flac, (drflac_uint64)max_frames, tmp);
    } else if (d->fmt == CODEC_FMT_MP3) {
        got = (i32)drmp3_read_pcm_frames_f32(&d->mp3, (drmp3_uint64)max_frames, tmp);
    } else if (d->fmt == CODEC_FMT_OGG && d->ogg) {
        got = stb_vorbis_get_samples_float_interleaved(d->ogg, src_ch, tmp, max_frames * src_ch);
    } else if (d->fmt == CODEC_FMT_PCM && d->pcm_fp) {
        if (d->pcm_is_f32) {
            got = (i32)fread(dst, 8, (size_t)max_frames, d->pcm_fp);
            d->cur_src_frame += (u64)got;
            if (got == 0) d->eof = 1;
            return got;
        } else {
            i16 s16[CODEC_SRC_BUF_FRAMES * 2];
            got = (i32)fread(s16, 4, (size_t)max_frames, d->pcm_fp);
            for (i32 i = 0; i < got; ++i) {
                dst[i * 2 + 0] = (f32)s16[i * 2 + 0] * (1.0f / 32768.0f);
                dst[i * 2 + 1] = (f32)s16[i * 2 + 1] * (1.0f / 32768.0f);
            }
            d->cur_src_frame += (u64)got;
            if (got == 0) d->eof = 1;
            return got;
        }
    }

    if (got <= 0) {
        d->eof = 1;
        return 0;
    }
    if (src_ch == 1) {
        for (i32 i = 0; i < got; ++i) {
            dst[i * 2 + 0] = tmp[i];
            dst[i * 2 + 1] = tmp[i];
        }
    } else if (src_ch == 2) {
        memcpy(dst, tmp, (size_t)got * 2u * sizeof(f32));
    } else {
        /* ITU-style surround downmix normalized so worst-case correlated signals never clip. */
        const f32 k = 0.70710678f;
        const f32 lfe_k = 0.25f;
        f32 norm = 1.0f;
        if (src_ch == 3 || src_ch == 4) {
            norm = 1.0f / (1.0f + k);
        } else if (src_ch == 5) {
            norm = 1.0f / (1.0f + 2.0f * k);
        } else if (src_ch == 6) {
            norm = 1.0f / (1.0f + 2.0f * k + lfe_k);
        } else {
            norm = 1.0f / (1.0f + 3.0f * k + lfe_k);
        }
        for (i32 i = 0; i < got; ++i) {
            const f32 *s = tmp + (size_t)i * (size_t)src_ch;
            f32 l = s[0];
            f32 r = s[1];
            if (src_ch == 3) {
                /* L, R, C */
                l += k * s[2];
                r += k * s[2];
            } else if (src_ch == 4) {
                /* FL, FR, SL, SR */
                l += k * s[2];
                r += k * s[3];
            } else if (src_ch == 5) {
                /* FL, FR, FC, BL, BR */
                l += k * s[2] + k * s[3];
                r += k * s[2] + k * s[4];
            } else if (src_ch == 6) {
                /* 5.1: FL, FR, FC, LFE, BL, BR */
                f32 c = k * s[2] + lfe_k * s[3];
                l += c + k * s[4];
                r += c + k * s[5];
            } else if (src_ch == 7) {
                /* FL, FR, FC, LFE, BC, SL, SR */
                f32 c = k * s[2] + lfe_k * s[3] + k * s[4];
                l += c + k * s[5];
                r += c + k * s[6];
            } else {
                /* 7.1+: FL, FR, FC, LFE, BL, BR, SL, SR */
                f32 c = k * s[2] + lfe_k * s[3];
                l += c + k * s[4] + k * s[6];
                r += c + k * s[5] + k * s[7];
            }
            l *= norm;
            r *= norm;
            if (l > 1.0f) l = 1.0f;
            else if (l < -1.0f) l = -1.0f;
            if (r > 1.0f) r = 1.0f;
            else if (r < -1.0f) r = -1.0f;
            dst[i * 2 + 0] = l;
            dst[i * 2 + 1] = r;
        }
    }
    d->cur_src_frame += (u64)got;
    return got;
}

b32 media_codec_seek_sec(MediaDecoder *d, f32 pos_sec) {
    if (!d) return 0;
    if (pos_sec < 0.0f) pos_sec = 0.0f;
    if (d->duration_sec > 0.0f && pos_sec > d->duration_sec) pos_sec = d->duration_sec;
    u64 target = (u64)((f64)pos_sec * (f64)d->src_rate);
    if (d->total_src_frames > 0 && target > d->total_src_frames) target = d->total_src_frames;

    b32 ok = 0;
    if (d->fmt == CODEC_FMT_WAV) {
        ok = drwav_seek_to_pcm_frame(&d->wav, target) ? 1 : 0;
    } else if (d->fmt == CODEC_FMT_FLAC && d->flac) {
        ok = drflac_seek_to_pcm_frame(d->flac, target) ? 1 : 0;
    } else if (d->fmt == CODEC_FMT_MP3) {
        ok = drmp3_seek_to_pcm_frame(&d->mp3, target) ? 1 : 0;
    } else if (d->fmt == CODEC_FMT_OGG && d->ogg) {
        u64 vtarget = target > 0xFFFFFFFFULL ? 0xFFFFFFFFULL : target;
        ok = stb_vorbis_seek(d->ogg, (unsigned int)vtarget) ? 1 : 0;
    } else if (d->fmt == CODEC_FMT_PCM && d->pcm_fp) {
        u64 bpf = d->pcm_is_f32 ? 8u : 4u;
        if (target <= (u64)0x7FFFFFFFFFFFFFFFULL / bpf) {
            ok = codec_fp_seek_impl(d->pcm_fp, (i64)(target * bpf), 0) ? 1 : 0;
        }
    }
    if (ok) {
        d->cur_src_frame = target;
        d->src_len = 0;
        d->src_cursor = 0.0;
        d->last_l = 0.0f;
        d->last_r = 0.0f;
        d->eof = 0;
    }
    return ok;
}

i32 media_codec_read_48k_stereo(MediaDecoder *d, f32 *out_stereo, i32 out_frames) {
    if (!d || !out_stereo || out_frames <= 0) return 0;
    if (d->src_rate == CODEC_OUT_RATE) {
        return decode_raw_stereo(d, out_stereo, out_frames);
    }

    f64 step = (f64)d->src_rate / (f64)CODEC_OUT_RATE;
    i32 produced = 0;
    while (produced < out_frames) {
        i32 idx = (i32)d->src_cursor;
        /* Keep at least 2 samples (idx and idx+1) available for seamless interpolation across block boundaries. */
        if (d->src_len == 0) {
            d->src_len = decode_raw_stereo(d, d->src_buf, CODEC_SRC_BUF_FRAMES);
            if (d->src_len <= 0) break;
            d->src_cursor = 0.0;
            idx = 0;
        } else if (idx + 1 >= d->src_len && !d->eof) {
            /* Carry remaining tail frame(s) to the front so interpolation never repeats a sample at chunk seams. */
            i32 keep = (idx < d->src_len) ? (d->src_len - idx) : 0;
            if (keep > 0) {
                memmove(d->src_buf, d->src_buf + (size_t)idx * 2u, (size_t)keep * 2u * sizeof(f32));
                d->src_cursor -= (f64)idx;
            } else {
                d->src_cursor -= (f64)d->src_len;
                if (d->src_cursor < 0.0) d->src_cursor = 0.0;
            }
            i32 got = decode_raw_stereo(d, d->src_buf + (size_t)keep * 2u, CODEC_SRC_BUF_FRAMES - keep);
            d->src_len = keep + got;
            idx = (i32)d->src_cursor;
        }
        if (idx >= d->src_len) break;
        f32 frac = (f32)(d->src_cursor - (f64)idx);
        if (frac < 0.0f) frac = 0.0f;
        f32 l0 = d->src_buf[idx * 2 + 0];
        f32 r0 = d->src_buf[idx * 2 + 1];
        f32 l1 = (idx + 1 < d->src_len) ? d->src_buf[(idx + 1) * 2 + 0] : l0;
        f32 r1 = (idx + 1 < d->src_len) ? d->src_buf[(idx + 1) * 2 + 1] : r0;
        out_stereo[produced * 2 + 0] = l0 + (l1 - l0) * frac;
        out_stereo[produced * 2 + 1] = r0 + (r1 - r0) * frac;
        produced++;
        d->src_cursor += step;
    }
    return produced;
}

f32 media_codec_position_sec(const MediaDecoder *d) {
    if (!d || d->src_rate == 0) return 0.0f;
    f64 buffered = (f64)d->src_len - d->src_cursor;
    if (buffered < 0.0) buffered = 0.0;
    f64 cur = (f64)d->cur_src_frame - buffered;
    if (cur < 0.0) cur = 0.0;
    return (f32)(cur / (f64)d->src_rate);
}

void media_codec_close(MediaDecoder *d) {
    if (!d) return;
    if (d->fmt == CODEC_FMT_WAV) drwav_uninit(&d->wav);
    else if (d->fmt == CODEC_FMT_FLAC && d->flac) drflac_close(d->flac);
    else if (d->fmt == CODEC_FMT_MP3) drmp3_uninit(&d->mp3);
    else if (d->fmt == CODEC_FMT_OGG && d->ogg) stb_vorbis_close(d->ogg);
    else if (d->fmt == CODEC_FMT_PCM && d->pcm_fp) fclose(d->pcm_fp);
    if (d->owned_fp) fclose(d->owned_fp);
    free(d);
}

static f32 stereo_block_rms(const f32 *samples, i32 frames) {
    if (!samples || frames <= 0) return 0.0f;
    double sum = 0.0;
    for (i32 i = 0; i < frames * 2; ++i) {
        double v = (double)samples[i];
        sum += v * v;
    }
    return (f32)sqrt(sum / (double)(frames * 2));
}

static u8 amp_to_u8_curved(f32 norm_amp) {
    if (norm_amp <= 1e-5f) return 0u;
    if (norm_amp >= 1.0f) return 255u;
    /* Punchy power curve (gamma 0.72) preserves dynamic crest contrast on mastered music
     * while keeping quiet intros/outros clearly legible (avoids flat dB-brick compression). */
    f32 curved = powf(norm_amp, 0.72f);
    i32 v = (i32)(curved * 255.0f + 0.5f);
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    return (u8)v;
}

b32 media_codec_find_lead_silence(const char *path, u8 fmt,
                                  f32 rms_thresh, f32 margin_sec, f32 min_silence_sec,
                                  f32 *out_auto_start) {
    if (out_auto_start) *out_auto_start = 0.0f;
    f32 dur = 0.0f;
    u32 sr = 48000u;
    MediaDecoder *d = media_codec_open(path, fmt, &dur, &sr);
    if (!d) return 0;
    if (sr == 0u) sr = 48000u;

    f32 buf[CODEC_SRC_BUF_FRAMES * 2];
    u64 max_frames = (u64)sr * 60u; /* cap prefix probe to 60s */
    u64 seen = 0;
    b32 found = 0;
    while (seen < max_frames) {
        i32 got = decode_raw_stereo(d, buf, CODEC_SRC_BUF_FRAMES);
        if (got <= 0) break;
        if (stereo_block_rms(buf, got) >= rms_thresh) {
            found = 1;
            break;
        }
        seen += (u64)got;
    }
    media_codec_close(d);

    if (found && out_auto_start) {
        f32 lead_sec = (f32)((f64)seen / (f64)sr);
        if (lead_sec > min_silence_sec) {
            f32 trim = lead_sec - margin_sec;
            if (trim > 0.05f && (dur <= 0.0f || trim < dur - 0.25f)) {
                *out_auto_start = trim;
            }
        }
    }
    return 1;
}

b32 media_codec_analyze(const char *path, u8 fmt,
                        u8 *out_peak, u8 *out_rms, u8 *out_freq, i32 bin_count,
                        f32 rms_thresh, f32 margin_sec, f32 min_silence_sec,
                        u8 *out_thresh_u8, f32 *out_auto_start, f32 *out_auto_end) {
    if (out_auto_start) *out_auto_start = 0.0f;
    if (out_auto_end) *out_auto_end = 0.0f;
    if (out_thresh_u8) *out_thresh_u8 = 0u;
    if (out_peak && bin_count > 0) memset(out_peak, 0, (size_t)bin_count);
    if (out_rms  && bin_count > 0) memset(out_rms,  0, (size_t)bin_count);
    if (out_freq && bin_count > 0) memset(out_freq, 128, (size_t)bin_count);

    f32 dur = 0.0f;
    u32 sr = 48000u;
    MediaDecoder *d = media_codec_open(path, fmt, &dur, &sr);
    if (!d) return 0;
    if (sr == 0u) sr = 48000u;

    u64 total_est = d->total_src_frames;
    f32 *bin_peak = NULL;
    f64 *bin_sq   = NULL;
    f64 *bin_low  = NULL;
    f64 *bin_mid  = NULL;
    f64 *bin_high = NULL;
    u64 *bin_n    = NULL;
    if (bin_count > 0 && (out_peak || out_rms || out_freq)) {
        bin_peak = (f32 *)calloc((size_t)bin_count, sizeof(f32));
        bin_sq   = (f64 *)calloc((size_t)bin_count, sizeof(f64));
        bin_low  = (f64 *)calloc((size_t)bin_count, sizeof(f64));
        bin_mid  = (f64 *)calloc((size_t)bin_count, sizeof(f64));
        bin_high = (f64 *)calloc((size_t)bin_count, sizeof(f64));
        bin_n    = (u64 *)calloc((size_t)bin_count, sizeof(u64));
    }

    /* Two cheap 1-pole IIR splitters (280 Hz lowpass & 2600 Hz mid/high split) for Blick-style spectral tinting. */
    const f32 pi2 = 6.283185307f;
    f32 a_low = 1.0f - expf(-pi2 * 280.0f / (f32)sr);
    f32 a_mid = 1.0f - expf(-pi2 * 2600.0f / (f32)sr);
    f32 lp_low = 0.0f;
    f32 lp_mid = 0.0f;

    f32 buf[CODEC_SRC_BUF_FRAMES * 2];
    u64 frame_pos = 0;
    u64 first_audible = 0;
    u64 last_audible = 0;
    b32 any_audible = 0;
    f32 global_peak = 0.0f;

    for (;;) {
        i32 got = decode_raw_stereo(d, buf, CODEC_SRC_BUF_FRAMES);
        if (got <= 0) break;
        f32 block_rms = stereo_block_rms(buf, got);
        if (block_rms >= rms_thresh) {
            if (!any_audible) {
                first_audible = frame_pos;
                any_audible = 1;
            }
            last_audible = frame_pos + (u64)got;
        }
        if (bin_peak && bin_sq && bin_low && bin_mid && bin_high && bin_n && total_est > 0u) {
            for (i32 i = 0; i < got; ++i) {
                u64 fp = frame_pos + (u64)i;
                i32 b = (i32)((fp * (u64)bin_count) / total_est);
                if (b < 0) b = 0;
                if (b >= bin_count) b = bin_count - 1;

                f32 sl = buf[i * 2 + 0];
                f32 sr_s = buf[i * 2 + 1];
                f32 mono = 0.5f * (sl + sr_s);
                f32 absl = fabsf(sl);
                f32 absr = fabsf(sr_s);
                f32 pk = absl > absr ? absl : absr;
                if (pk > bin_peak[b]) bin_peak[b] = pk;
                if (pk > global_peak) global_peak = pk;

                bin_sq[b] += (f64)(mono * mono);
                bin_n[b]++;

                /* 3-band spectral energy decomposition (bass / mid / treble). */
                lp_low += a_low * (mono - lp_low);
                lp_mid += a_mid * (mono - lp_mid);
                f32 band_lo = lp_low;
                f32 band_md = lp_mid - lp_low;
                f32 band_hi = mono - lp_mid;
                bin_low[b]  += (f64)(band_lo * band_lo);
                bin_mid[b]  += (f64)(band_md * band_md);
                bin_high[b] += (f64)(band_hi * band_hi);
            }
        }
        frame_pos += (u64)got;
    }

    f32 actual_dur = (frame_pos > 0u) ? (f32)((f64)frame_pos / (f64)sr) : dur;
    media_codec_close(d);

    f32 norm_ref = global_peak > 0.05f ? global_peak : 1.0f;
    if (out_thresh_u8) *out_thresh_u8 = amp_to_u8_curved(rms_thresh / norm_ref);

    if (bin_peak && bin_sq && bin_low && bin_mid && bin_high && bin_n) {
        for (i32 b = 0; b < bin_count; ++b) {
            f32 pk_n = bin_peak[b] / norm_ref;
            f32 rms_v = (bin_n[b] > 0u) ? (f32)sqrt(bin_sq[b] / (f64)bin_n[b]) : 0.0f;
            /* Scale RMS slightly (~1.35x) so typical music core fills ~65% of peak crest nicely. */
            f32 rms_n = (rms_v * 1.35f) / norm_ref;
            if (rms_n > pk_n) rms_n = pk_n;

            if (out_peak) out_peak[b] = amp_to_u8_curved(pk_n);
            if (out_rms)  out_rms[b]  = amp_to_u8_curved(rms_n);
            if (out_freq) {
                /* Perceptual band weighting so vocals/mids center around 128, bass near 0, treble near 255. */
                f64 le = sqrt(bin_low[b] > 0.0 ? bin_low[b] : 0.0);
                f64 me = sqrt(bin_mid[b] > 0.0 ? bin_mid[b] : 0.0);
                f64 he = sqrt(bin_high[b] > 0.0 ? bin_high[b] : 0.0) * 1.35;
                f64 tot = le + me + he;
                f32 cent = (tot > 1e-9) ? (f32)((0.5 * me + 1.0 * he) / tot) : 0.5f;
                /* Stretch typical music centroid range [0.16 .. 0.68] cleanly across [0 .. 255]. */
                f32 mapped = (cent - 0.16f) / 0.52f;
                if (mapped < 0.0f) mapped = 0.0f;
                if (mapped > 1.0f) mapped = 1.0f;
                out_freq[b] = (u8)(mapped * 255.0f + 0.5f);
            }
        }
    }
    free(bin_peak);
    free(bin_sq);
    free(bin_low);
    free(bin_mid);
    free(bin_high);
    free(bin_n);

    if (any_audible && actual_dur > 0.5f) {
        f32 first_sec = (f32)((f64)first_audible / (f64)sr);
        f32 last_sec = (f32)((f64)last_audible / (f64)sr);
        f32 cs = 0.0f;
        f32 ce = 0.0f;
        if (first_sec > min_silence_sec) {
            f32 trim_s = first_sec - margin_sec;
            if (trim_s > 0.05f && trim_s < actual_dur - 0.35f) cs = trim_s;
        }
        if (actual_dur - last_sec > min_silence_sec) {
            f32 trim_e = last_sec + margin_sec;
            if (trim_e > cs + 0.35f && trim_e < actual_dur - 0.05f) ce = trim_e;
        }
        if (out_auto_start) *out_auto_start = cs;
        if (out_auto_end) *out_auto_end = ce;
    }
    return 1;
}
