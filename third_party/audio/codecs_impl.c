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
#include "dr_wav.h"
#include "dr_mp3.h"
#include "dr_flac.h"
#define int64  stbv_internal_int64
#define uint64 stbv_internal_uint64
#include "stb_vorbis.c"
#undef int64
#undef uint64

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    int         pcm_is_f32;

    /* Source-rate stereo float buffer for linear resampling to 48kHz. */
    f32  src_buf[CODEC_SRC_BUF_FRAMES * 2];
    i32  src_len;     /* valid stereo frames in src_buf */
    f64  src_cursor;  /* fractional index into src_buf */
    f32  last_l;
    f32  last_r;
    int  eof;
};

static int probe_pcm_file(const char *path, u64 *out_frames, u32 *out_rate, int *out_is_f32) {
    FILE *fp = fopen(path, "rb");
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
        if (!drwav_init_file(&w, path, NULL)) return 0;
        u32 rate = w.sampleRate > 0 ? w.sampleRate : 48000u;
        f32 dur = (f32)((f64)w.totalPCMFrameCount / (f64)rate);
        drwav_uninit(&w);
        if (out_duration_sec) *out_duration_sec = dur;
        if (out_sample_rate) *out_sample_rate = rate;
        return 1;
    }
    if (fmt == CODEC_FMT_FLAC) {
        drflac *f = drflac_open_file(path, NULL);
        if (!f) return 0;
        u32 rate = f->sampleRate > 0 ? f->sampleRate : 48000u;
        f32 dur = (f32)((f64)f->totalPCMFrameCount / (f64)rate);
        drflac_close(f);
        if (out_duration_sec) *out_duration_sec = dur;
        if (out_sample_rate) *out_sample_rate = rate;
        return 1;
    }
    if (fmt == CODEC_FMT_MP3) {
        drmp3 m;
        if (!drmp3_init_file(&m, path, NULL)) return 0;
        u32 rate = m.sampleRate > 0 ? m.sampleRate : 44100u;
        u64 frames = drmp3_get_pcm_frame_count(&m);
        f32 dur = (f32)((f64)frames / (f64)rate);
        drmp3_uninit(&m);
        if (out_duration_sec) *out_duration_sec = dur;
        if (out_sample_rate) *out_sample_rate = rate;
        return 1;
    }
    if (fmt == CODEC_FMT_OGG) {
        int err = 0;
        stb_vorbis *v = stb_vorbis_open_filename(path, &err, NULL);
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
        if (!drwav_init_file(&d->wav, path, NULL)) { free(d); return NULL; }
        d->src_rate = d->wav.sampleRate > 0 ? d->wav.sampleRate : 48000u;
        d->src_channels = d->wav.channels > 0 ? d->wav.channels : 2u;
        d->total_src_frames = d->wav.totalPCMFrameCount;
    } else if (fmt == CODEC_FMT_FLAC) {
        d->flac = drflac_open_file(path, NULL);
        if (!d->flac) { free(d); return NULL; }
        d->src_rate = d->flac->sampleRate > 0 ? d->flac->sampleRate : 48000u;
        d->src_channels = d->flac->channels > 0 ? d->flac->channels : 2u;
        d->total_src_frames = d->flac->totalPCMFrameCount;
    } else if (fmt == CODEC_FMT_MP3) {
        if (!drmp3_init_file(&d->mp3, path, NULL)) { free(d); return NULL; }
        d->src_rate = d->mp3.sampleRate > 0 ? d->mp3.sampleRate : 44100u;
        d->src_channels = d->mp3.channels > 0 ? d->mp3.channels : 2u;
        d->total_src_frames = drmp3_get_pcm_frame_count(&d->mp3);
    } else if (fmt == CODEC_FMT_OGG) {
        int err = 0;
        d->ogg = stb_vorbis_open_filename(path, &err, NULL);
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
        d->pcm_fp = fopen(path, "rb");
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
        if (idx >= d->src_len) {
            if (d->src_len > 0) {
                d->last_l = d->src_buf[(d->src_len - 1) * 2 + 0];
                d->last_r = d->src_buf[(d->src_len - 1) * 2 + 1];
            }
            d->src_cursor -= (f64)d->src_len;
            d->src_len = decode_raw_stereo(d, d->src_buf, CODEC_SRC_BUF_FRAMES);
            if (d->src_len <= 0) break;
            idx = (i32)d->src_cursor;
        }
        f32 frac = (f32)(d->src_cursor - (f64)idx);
        f32 l0 = (idx == 0 && d->src_cursor < 0.0) ? d->last_l : d->src_buf[idx * 2 + 0];
        f32 r0 = (idx == 0 && d->src_cursor < 0.0) ? d->last_r : d->src_buf[idx * 2 + 1];
        f32 l1, r1;
        if (idx + 1 < d->src_len) {
            l1 = d->src_buf[(idx + 1) * 2 + 0];
            r1 = d->src_buf[(idx + 1) * 2 + 1];
        } else {
            l1 = l0;
            r1 = r0;
        }
        if (frac < 0.0f) frac = 0.0f;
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
    free(d);
}
