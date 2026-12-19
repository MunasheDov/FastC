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
#define DR_MP3_IMPLEMENTATION
#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_OGG
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_NO_INTEGER_CONVERSION
#ifndef _WIN32
#define DR_WAV_NO_WCHAR
#define DR_MP3_NO_WCHAR
#define DR_FLAC_NO_WCHAR
#endif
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

static int codec_utf8_to_wide(const char *utf8, wchar_t *out, int cap) {
    if (!utf8 || !out || cap <= 0) return 0;
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out, cap);
    if (n <= 0) {
        out[0] = L'\0';
        return 0;
    }
    return 1;
}
#endif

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
    if (!codec_utf8_to_wide(path, wpath, 4096)) return NULL;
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

#ifdef _WIN32
static size_t codec_fp_read(void *ud, void *out, size_t n) {
    return fread(out, 1, n, (FILE *)ud);
}
static int codec_fp_seek_impl(FILE *fp, int offset, int origin_idx) {
    int whence = (origin_idx == 1) ? SEEK_CUR : (origin_idx == 2) ? SEEK_END : SEEK_SET;
    return _fseeki64(fp, (__int64)offset, whence) == 0 ? 1 : 0;
}
static int codec_fp_tell_impl(FILE *fp, long long *cursor) {
    __int64 pos = _ftelli64(fp);
    if (pos < 0) return 0;
    *cursor = (long long)pos;
    return 1;
}
static drwav_bool32 codec_wav_seek(void *ud, int off, drwav_seek_origin orig) {
    int oi = (orig == DRWAV_SEEK_CUR) ? 1 : (orig == DRWAV_SEEK_END) ? 2 : 0;
    return codec_fp_seek_impl((FILE *)ud, off, oi) ? DRWAV_TRUE : DRWAV_FALSE;
}
static drwav_bool32 codec_wav_tell(void *ud, drwav_int64 *cur) {
    long long pos = 0;
    if (!codec_fp_tell_impl((FILE *)ud, &pos)) return DRWAV_FALSE;
    *cur = (drwav_int64)pos;
    return DRWAV_TRUE;
}
static drmp3_bool32 codec_mp3_seek(void *ud, int off, drmp3_seek_origin orig) {
    int oi = (orig == DRMP3_SEEK_CUR) ? 1 : (orig == DRMP3_SEEK_END) ? 2 : 0;
    return codec_fp_seek_impl((FILE *)ud, off, oi) ? DRMP3_TRUE : DRMP3_FALSE;
}
static drmp3_bool32 codec_mp3_tell(void *ud, drmp3_int64 *cur) {
    long long pos = 0;
    if (!codec_fp_tell_impl((FILE *)ud, &pos)) return DRMP3_FALSE;
    *cur = (drmp3_int64)pos;
    return DRMP3_TRUE;
}
static drflac_bool32 codec_flac_seek(void *ud, int off, drflac_seek_origin orig) {
    int oi = (orig == DRFLAC_SEEK_CUR) ? 1 : (orig == DRFLAC_SEEK_END) ? 2 : 0;
    return codec_fp_seek_impl((FILE *)ud, off, oi) ? DRFLAC_TRUE : DRFLAC_FALSE;
}
static drflac_bool32 codec_flac_tell(void *ud, drflac_int64 *cur) {
    long long pos = 0;
    if (!codec_fp_tell_impl((FILE *)ud, &pos)) return DRFLAC_FALSE;
    *cur = (drflac_int64)pos;
    return DRFLAC_TRUE;
}
#endif

static int codec_wav_init(drwav *w, const char *path, FILE **out_fp) {
    if (out_fp) *out_fp = NULL;
#ifdef _WIN32
    FILE *fp = codec_fopen_rb(path);
    if (!fp) return 0;
    if (!drwav_init(w, codec_fp_read, codec_wav_seek, codec_wav_tell, fp, NULL)) {
        fclose(fp);
        return 0;
    }
    if (out_fp) *out_fp = fp;
    return 1;
#else
    return drwav_init_file(w, path, NULL) ? 1 : 0;
#endif
}

static drflac *codec_flac_open(const char *path, FILE **out_fp) {
    if (out_fp) *out_fp = NULL;
#ifdef _WIN32
    FILE *fp = codec_fopen_rb(path);
    if (!fp) return NULL;
    drflac *f = drflac_open(codec_fp_read, codec_flac_seek, codec_flac_tell, fp, NULL);
    if (!f) {
        fclose(fp);
        return NULL;
    }
    if (out_fp) *out_fp = fp;
    return f;
#else
    return drflac_open_file(path, NULL);
#endif
}

static int codec_mp3_init(drmp3 *m, const char *path, FILE **out_fp) {
    if (out_fp) *out_fp = NULL;
#ifdef _WIN32
    FILE *fp = codec_fopen_rb(path);
    if (!fp) return 0;
    if (!drmp3_init(m, codec_fp_read, codec_mp3_seek, codec_mp3_tell, NULL, fp, NULL)) {
        fclose(fp);
        return 0;
    }
    if (out_fp) *out_fp = fp;
    return 1;
#else
    return drmp3_init_file(m, path, NULL) ? 1 : 0;
#endif
}

static stb_vorbis *codec_ogg_open(const char *path, int *err) {
#ifdef _WIN32
    FILE *fp = codec_fopen_rb(path);
    if (!fp) return NULL;
    stb_vorbis *v = stb_vorbis_open_file(fp, 1, err, NULL);
    if (!v) fclose(fp);
    return v;
#else
    return stb_vorbis_open_filename(path, err, NULL);
#endif
}

static int probe_pcm_file(const char *path, u64 *out_frames, u32 *out_rate, int *out_is_f32) {
    FILE *fp = codec_fopen_rb(path);
    if (!fp) return 0;
    fseek(fp, 0, SEEK_END);
    long long sz = (long long)ftell(fp);
    fclose(fp);
    if (sz <= 0) return 0;
    /* Convention: .f32/.pcm32 or filenames containing "f32" -> 48kHz stereo f32; default .pcm/.raw -> 44.1kHz stereo s16le. */
    int is_f32 = (strstr(path, "f32") != NULL || strstr(path, "F32") != NULL);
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

MediaDecoder *media_codec_open(const char *path, u8 fmt, f32 *out_duration_sec, u32 *out_sample_rate) {
    if (!path || !path[0]) return NULL;
    MediaDecoder *d = (MediaDecoder *)calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->fmt = fmt;

    if (fmt == CODEC_FMT_WAV) {
        if (!codec_wav_init(&d->wav, path, &d->owned_fp)) { free(d); return NULL; }
        d->src_rate = d->wav.sampleRate > 0 ? d->wav.sampleRate : 48000u;
        d->src_channels = d->wav.channels > 0 ? d->wav.channels : 2u;
        d->total_src_frames = d->wav.totalPCMFrameCount;
    } else if (fmt == CODEC_FMT_FLAC) {
        d->flac = codec_flac_open(path, &d->owned_fp);
        if (!d->flac) { free(d); return NULL; }
        d->src_rate = d->flac->sampleRate > 0 ? d->flac->sampleRate : 48000u;
        d->src_channels = d->flac->channels > 0 ? d->flac->channels : 2u;
        d->total_src_frames = d->flac->totalPCMFrameCount;
    } else if (fmt == CODEC_FMT_MP3) {
        if (!codec_mp3_init(&d->mp3, path, &d->owned_fp)) { free(d); return NULL; }
        d->src_rate = d->mp3.sampleRate > 0 ? d->mp3.sampleRate : 44100u;
        d->src_channels = d->mp3.channels > 0 ? d->mp3.channels : 2u;
        d->total_src_frames = drmp3_get_pcm_frame_count(&d->mp3);
    } else if (fmt == CODEC_FMT_OGG) {
        int err = 0;
        d->ogg = codec_ogg_open(path, &err);
        if (!d->ogg) { free(d); return NULL; }
        stb_vorbis_info info = stb_vorbis_get_info(d->ogg);
        d->src_rate = info.sample_rate > 0 ? info.sample_rate : 44100u;
        d->src_channels = info.channels > 0 ? (u32)info.channels : 2u;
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
    i32 ch = (i32)(d->src_channels > 0 ? d->src_channels : 2u);
    if (ch > 8) ch = 8;
    if (max_frames > CODEC_SRC_BUF_FRAMES) max_frames = CODEC_SRC_BUF_FRAMES;

    i32 got = 0;
    if (d->fmt == CODEC_FMT_WAV) {
        got = (i32)drwav_read_pcm_frames_f32(&d->wav, (drwav_uint64)max_frames, tmp);
    } else if (d->fmt == CODEC_FMT_FLAC && d->flac) {
        got = (i32)drflac_read_pcm_frames_f32(d->flac, (drflac_uint64)max_frames, tmp);
    } else if (d->fmt == CODEC_FMT_MP3) {
        got = (i32)drmp3_read_pcm_frames_f32(&d->mp3, (drmp3_uint64)max_frames, tmp);
    } else if (d->fmt == CODEC_FMT_OGG && d->ogg) {
        got = stb_vorbis_get_samples_float_interleaved(d->ogg, ch, tmp, max_frames * ch);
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
    if (ch == 1) {
        for (i32 i = 0; i < got; ++i) {
            dst[i * 2 + 0] = tmp[i];
            dst[i * 2 + 1] = tmp[i];
        }
    } else if (ch == 2) {
        memcpy(dst, tmp, (size_t)got * 2u * sizeof(f32));
    } else {
        for (i32 i = 0; i < got; ++i) {
            dst[i * 2 + 0] = tmp[i * ch + 0];
            dst[i * 2 + 1] = tmp[i * ch + 1];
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
        ok = stb_vorbis_seek(d->ogg, (unsigned int)target) ? 1 : 0;
    } else if (d->fmt == CODEC_FMT_PCM && d->pcm_fp) {
        u64 bpf = d->pcm_is_f32 ? 8u : 4u;
        ok = (fseek(d->pcm_fp, (long)(target * bpf), SEEK_SET) == 0);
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
