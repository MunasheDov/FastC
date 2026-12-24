/*
 * audio.c - Platform audio backend + analysis (Host-side, all platforms).
 *
 * One API everywhere: apps push float32 interleaved samples via HostAPI;
 * this file mixes/clips/analyzes and forwards to the platform backend:
 *   Linux:   ALSA dynamically loaded via dlopen("libasound.so.2"), with
 *            float32->s16le fallback, drop-on-close, and throttled reopen.
 *   FreeBSD: OSS (/dev/dsp) 16-bit PCM stereo backend.
 *   Windows: WASAPI shared-mode render client (Win10+ autoconvert fast path
 *            plus Win7/8/8.1 GetMixFormat() fallback with inline resampler
 *            & format/channel converter, and device-invalidation recovery).
 *   WASM:    WebAudio via JS glue expectations (stubbed analysis-only in
 *            native builds; real output requires emscripten glue).
 *   Null:    analysis-only (stats/spectrum/WAV capture still work) — used
 *            automatically with --headless unless FASTC_AUDIO=force.
 *
 * Introspection (agent-facing):
 *   - AudioStats: pushed/dropped/clips/peak/RMS + 32-band log spectrum.
 *   - WAV capture: last ~2s of mixed output ring, dumped by audio_dump_wav.
 *   - audio_tone self-test: known 440Hz blip, spectrum must peak in-band.
 */

#include "host_internal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define AUDIO_RING_FRAMES (HOST_AUDIO_SAMPLE_RATE * 2) /* 2 seconds */

typedef struct {
    int started;
    u32 backend_id;
    /* ring of captured mixed output for WAV dump (interleaved f32) */
    f32 *ring;
    u64 ring_pos;      /* next write frame index */
    u64 frames_pushed;
    u64 frames_dropped;
    u64 xruns;
    u64 clips;
    f32 peak;          /* decaying peak */
    f32 rms;
    f32 spectrum[32];
    u64 spectrum_frame; /* last analysis frame */
} AudioState;

static AudioState g_audio;
static OsMutex *g_audio_mu = NULL;

static i16 audio_f32_to_i16(f32 v) {
    if (!(v >= -1.0f)) {
        return (v < -1.0f) ? (i16)-32767 : (i16)0;
    }
    if (v > 1.0f) return (i16)32767;
    return (i16)(v * 32767.0f);
}

static f32 audio_sanitize_sample(f32 v, u64 *clips) {
    if (!(v >= -1.0f)) {
        if (clips) (*clips)++;
        return (v < -1.0f) ? -1.0f : 0.0f;
    }
    if (v > 1.0f) {
        if (clips) (*clips)++;
        return 1.0f;
    }
    return v;
}

/* ---- Analysis: RMS/peak + 32-band log spectrum over the capture ring ---- */
static void audio_analyze(void) {
    if (!g_audio.ring) return;
    double sum_sq = 0.0;
    double peak = 0.0;
    u64 total = g_audio.frames_pushed;
    u64 avail = total < AUDIO_RING_FRAMES ? total : AUDIO_RING_FRAMES;
    if (avail == 0) {
        g_audio.peak = 0.0f;
        g_audio.rms = 0.0f;
        MemoryZero(g_audio.spectrum, sizeof(g_audio.spectrum));
        return;
    }
    u64 start = g_audio.ring_pos >= avail ? g_audio.ring_pos - avail : 0;
    /* RMS/peak over available window (mono mixdown). */
    for (u64 i = start; i < start + avail; i++) {
        f32 l = g_audio.ring[(i % AUDIO_RING_FRAMES) * HOST_AUDIO_CHANNELS + 0];
        f32 r = g_audio.ring[(i % AUDIO_RING_FRAMES) * HOST_AUDIO_CHANNELS + 1];
        f32 m = 0.5f * (l + r);
        double a = fabs((double)m);
        if (a > peak) peak = a;
        sum_sq += (double)m * (double)m;
    }
    g_audio.peak = (f32)peak;
    g_audio.rms = (f32)sqrt(sum_sq / (double)avail);
    /* Band energies: Goertzel-ish DFT at band centers (32 probes, cheap). */
    for (int b = 0; b < 32; b++) {
        double f = 20.0 * pow(1000.0, (double)b / 31.0); /* 20Hz..20kHz log */
        double w = 2.0 * M_PI * f / (double)HOST_AUDIO_SAMPLE_RATE;
        double re = 0.0, im = 0.0;
        /* Contiguous window (max 4096 frames) — strided sampling would
           break phase coherence. Hann-lite: triangular taper. */
        u64 win = avail > 4096 ? 4096 : avail;
        u64 wstart = start + (avail - win);
        for (u64 k = 0; k < win; k++) {
            u64 i = wstart + k;
            f32 l = g_audio.ring[(i % AUDIO_RING_FRAMES) * HOST_AUDIO_CHANNELS + 0];
            f32 r = g_audio.ring[(i % AUDIO_RING_FRAMES) * HOST_AUDIO_CHANNELS + 1];
            double m = 0.5 * ((double)l + (double)r);
            double taper = win > 1 ? (1.0 - fabs(2.0 * (double)k / (double)(win - 1) - 1.0)) : 1.0;
            double ph = w * (double)k;
            re += m * taper * cos(ph);
            im -= m * taper * sin(ph);
        }
        double mag = sqrt(re * re + im * im);
        double norm = mag / (double)(win > 0 ? win : 1);
        /* Map magnitude to ~0..1 (tame peaks). */
        double e = norm * 2.0;
        if (e > 1.0) e = 1.0;
        g_audio.spectrum[b] = (f32)e;
    }
}

static void audio_capture_push(const f32 *samples, i32 frames, i32 channels) {
    OsMutex *mu = __atomic_load_n(&g_audio_mu, __ATOMIC_ACQUIRE);
    if (!mu || !samples || frames <= 0) return;
    os_mutex_lock(mu);
    if (!g_audio.ring) {
        os_mutex_unlock(mu);
        return;
    }
    for (i32 i = 0; i < frames; i++) {
        f32 l = 0.0f;
        f32 r = 0.0f;
        if (channels >= 1) l = samples[i * channels + 0];
        r = channels >= 2 ? samples[i * channels + 1] : l;
        l = audio_sanitize_sample(l, &g_audio.clips);
        r = audio_sanitize_sample(r, &g_audio.clips);
        u64 pos = g_audio.ring_pos % AUDIO_RING_FRAMES;
        g_audio.ring[pos * HOST_AUDIO_CHANNELS + 0] = l;
        g_audio.ring[pos * HOST_AUDIO_CHANNELS + 1] = r;
        g_audio.ring_pos++;
    }
    g_audio.frames_pushed += (u64)frames;
    os_mutex_unlock(mu);
}

/* ---- Real-time pacing helper when no live audio device is available ---- */
static void audio_pace_realtime(u64 *io_next_ns, i32 frames) {
    if (!io_next_ns || frames <= 0) return;
    u64 chunk_ns = ((u64)frames * 1000000000ULL) / (u64)HOST_AUDIO_SAMPLE_RATE;
    u64 now = os_now_ns();
    u64 next = *io_next_ns;
    if (next == 0ULL || now > next + 200000000ULL) {
        next = now + chunk_ns;
    } else {
        next += chunk_ns;
    }
    if (next > now) {
        u32 ms = (u32)((next - now) / 1000000ULL);
        if (ms > 0u) os_sleep_ms(ms);
    }
    *io_next_ns = next;
}

/* ================= Platform backends ================= */
#if defined(__linux__) && !defined(FASTC_AUDIO_NULL)
#define AUDIO_BACKEND_LINUX 1
#include <dlfcn.h>
#include <errno.h>

typedef struct _snd_pcm snd_pcm_t;
typedef isize snd_pcm_sframes_t;
typedef usize snd_pcm_uframes_t;

enum {
    FASTC_SND_PCM_STREAM_PLAYBACK = 0,
    FASTC_SND_PCM_ACCESS_RW_INTERLEAVED = 3,
    FASTC_SND_PCM_FORMAT_S16_LE = 2,
    FASTC_SND_PCM_FORMAT_FLOAT_LE = 14,
};

typedef struct {
    int attempted;
    int ok;
    void *lib;
    int (*open)(snd_pcm_t **pcm, const char *name, int stream, int mode);
    int (*close)(snd_pcm_t *pcm);
    int (*set_params)(snd_pcm_t *pcm, int format, int access, unsigned int channels,
                      unsigned int rate, int soft_resample, unsigned int latency);
    snd_pcm_sframes_t (*avail)(snd_pcm_t *pcm);
    int (*recover)(snd_pcm_t *pcm, int err, int silent);
    snd_pcm_sframes_t (*writei)(snd_pcm_t *pcm, const void *buffer, snd_pcm_uframes_t size);
    int (*drop)(snd_pcm_t *pcm);
    int (*prepare)(snd_pcm_t *pcm);
} FastcAlsaApi;

static FastcAlsaApi g_alsa_api;
static snd_pcm_t *g_alsa = NULL;
static int g_alsa_s16 = 0;
static u64 g_alsa_last_reopen_ns = 0ULL;

static int alsa_load_lib(void) {
    if (g_alsa_api.attempted) return g_alsa_api.ok;
    g_alsa_api.attempted = 1;
    void *lib = dlopen("libasound.so.2", RTLD_LAZY);
    if (!lib) return 0;
    g_alsa_api.open       = (int (*)(snd_pcm_t **, const char *, int, int))dlsym(lib, "snd_pcm_open");
    g_alsa_api.close      = (int (*)(snd_pcm_t *))dlsym(lib, "snd_pcm_close");
    g_alsa_api.set_params = (int (*)(snd_pcm_t *, int, int, unsigned int, unsigned int, int, unsigned int))dlsym(lib, "snd_pcm_set_params");
    g_alsa_api.avail      = (snd_pcm_sframes_t (*)(snd_pcm_t *))dlsym(lib, "snd_pcm_avail");
    g_alsa_api.recover    = (int (*)(snd_pcm_t *, int, int))dlsym(lib, "snd_pcm_recover");
    g_alsa_api.writei     = (snd_pcm_sframes_t (*)(snd_pcm_t *, const void *, snd_pcm_uframes_t))dlsym(lib, "snd_pcm_writei");
    g_alsa_api.drop       = (int (*)(snd_pcm_t *))dlsym(lib, "snd_pcm_drop");
    g_alsa_api.prepare    = (int (*)(snd_pcm_t *))dlsym(lib, "snd_pcm_prepare");
    if (!g_alsa_api.open || !g_alsa_api.close || !g_alsa_api.set_params ||
        !g_alsa_api.avail || !g_alsa_api.recover || !g_alsa_api.writei ||
        !g_alsa_api.drop || !g_alsa_api.prepare) {
        dlclose(lib);
        return 0;
    }
    g_alsa_api.lib = lib;
    g_alsa_api.ok = 1;
    return 1;
}

static snd_pcm_t *alsa_open_pcm(unsigned int latency_us, int *out_is_s16) {
    if (out_is_s16) *out_is_s16 = 0;
    if (!alsa_load_lib()) return NULL;
    const char *dev = getenv("FASTC_AUDIO_DEVICE");
    if (!dev || !dev[0]) dev = "default";
    snd_pcm_t *pcm = NULL;
    if (g_alsa_api.open(&pcm, dev, FASTC_SND_PCM_STREAM_PLAYBACK, 0) < 0 || !pcm) return NULL;
    if (g_alsa_api.set_params(pcm, FASTC_SND_PCM_FORMAT_FLOAT_LE,
                              FASTC_SND_PCM_ACCESS_RW_INTERLEAVED,
                              HOST_AUDIO_CHANNELS, HOST_AUDIO_SAMPLE_RATE, 1, latency_us) == 0) {
        if (out_is_s16) *out_is_s16 = 0;
        return pcm;
    }
    /* Fallback to S16_LE for raw hardware devices (e.g. hw:0,0) that reject FLOAT_LE. */
    if (g_alsa_api.set_params(pcm, FASTC_SND_PCM_FORMAT_S16_LE,
                              FASTC_SND_PCM_ACCESS_RW_INTERLEAVED,
                              HOST_AUDIO_CHANNELS, HOST_AUDIO_SAMPLE_RATE, 1, latency_us) == 0) {
        if (out_is_s16) *out_is_s16 = 1;
        return pcm;
    }
    g_alsa_api.close(pcm);
    return NULL;
}

static snd_pcm_sframes_t alsa_write_frames(snd_pcm_t *pcm, int is_s16, const f32 *samples, i32 frames) {
    if (!is_s16) {
        return g_alsa_api.writei(pcm, samples, (snd_pcm_uframes_t)frames);
    }
    i16 tmp[512 * HOST_AUDIO_CHANNELS];
    i32 n = frames > 512 ? 512 : frames;
    for (i32 i = 0; i < n * HOST_AUDIO_CHANNELS; ++i) {
        tmp[i] = audio_f32_to_i16(samples[i]);
    }
    return g_alsa_api.writei(pcm, tmp, (snd_pcm_uframes_t)n);
}

static int alsa_open(void) {
    /* Generous buffering (250ms latency): producer is a 60Hz frame loop with IPC jitter. */
    g_alsa = alsa_open_pcm(250000u, &g_alsa_s16);
    g_alsa_last_reopen_ns = os_now_ns();
    return g_alsa != NULL;
}

static void audio_backend_write(const f32 *samples, i32 frames) {
    if (!g_alsa) {
        u64 now = os_now_ns();
        if (now - g_alsa_last_reopen_ns >= 500000000ULL) {
            g_alsa = alsa_open_pcm(250000u, &g_alsa_s16);
            g_alsa_last_reopen_ns = now;
        }
        if (!g_alsa) {
            g_audio.frames_dropped += (u64)(frames > 0 ? frames : 0);
            return;
        }
    }
    static const f32 silence[512 * 2];
    i32 written = 0;
    int guard = 0;
    while (written < frames && guard++ < 64) {
        snd_pcm_sframes_t avail = g_alsa_api.avail(g_alsa);
        if (avail < 0) {
            g_audio.xruns++;
            if ((int)avail == -ENODEV || g_alsa_api.recover(g_alsa, (int)avail, 0) < 0) {
                g_alsa_api.drop(g_alsa);
                g_alsa_api.close(g_alsa);
                g_alsa = NULL;
                g_alsa_last_reopen_ns = os_now_ns();
                break;
            }
            alsa_write_frames(g_alsa, g_alsa_s16, silence, 512);
            continue;
        }
        if (avail == 0) break; /* full: drop remainder (counted) */
        i32 chunk = frames - written;
        if (chunk > (i32)avail) chunk = (i32)avail;
        snd_pcm_sframes_t w = alsa_write_frames(g_alsa, g_alsa_s16,
                                                samples + (usize)written * HOST_AUDIO_CHANNELS, chunk);
        if (w < 0) {
            if ((int)w == -ENODEV || g_alsa_api.recover(g_alsa, (int)w, 0) < 0) {
                g_alsa_api.drop(g_alsa);
                g_alsa_api.close(g_alsa);
                g_alsa = NULL;
                g_alsa_last_reopen_ns = os_now_ns();
                break;
            }
            continue;
        }
        if (w == 0) break;
        written += (i32)w;
    }
    if (written < frames) g_audio.frames_dropped += (u64)(frames - written);
}

static void audio_backend_close(void) {
    if (g_alsa) {
        g_alsa_api.drop(g_alsa);
        g_alsa_api.close(g_alsa);
        g_alsa = NULL;
    }
}
#elif defined(__FreeBSD__) && !defined(FASTC_AUDIO_NULL)
#define AUDIO_BACKEND_OSS 1
#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/soundcard.h>
#include <unistd.h>

static int g_oss_fd = -1;
static u64 g_oss_last_reopen_ns = 0ULL;

static int oss_open_fd(void) {
    const char *dev = getenv("FASTC_AUDIO_DEVICE");
    if (!dev || !dev[0]) dev = "/dev/dsp";
    int fd = open(dev, O_WRONLY);
    if (fd < 0) return -1;
    int fmt = AFMT_S16_LE;
    int ch = HOST_AUDIO_CHANNELS;
    int rate = HOST_AUDIO_SAMPLE_RATE;
    if (ioctl(fd, SNDCTL_DSP_SETFMT, &fmt) < 0 || fmt != AFMT_S16_LE ||
        ioctl(fd, SNDCTL_DSP_CHANNELS, &ch) < 0 || ch != HOST_AUDIO_CHANNELS ||
        ioctl(fd, SNDCTL_DSP_SPEED, &rate) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static i32 oss_write_f32(int fd, const f32 *samples, i32 frames) {
    i16 tmp[512 * HOST_AUDIO_CHANNELS];
    i32 written = 0;
    u32 eintr_count = 0u;
    u32 guard = 0u;
    while (written < frames && guard++ < 64u) {
        i32 n = frames - written;
        if (n > 512) n = 512;
        const f32 *src = samples + (usize)written * HOST_AUDIO_CHANNELS;
        for (i32 i = 0; i < n * HOST_AUDIO_CHANNELS; ++i) {
            tmp[i] = audio_f32_to_i16(src[i]);
        }
        usize bytes = (usize)n * HOST_AUDIO_CHANNELS * sizeof(i16);
        isize w = write(fd, tmp, bytes);
        if (w <= 0) {
            if (w < 0 && errno == EINTR && eintr_count < 64u) {
                eintr_count++;
                continue;
            }
            return -1;
        }
        eintr_count = 0u;
        i32 wf = (i32)((usize)w / (HOST_AUDIO_CHANNELS * sizeof(i16)));
        if (wf <= 0) break;
        written += wf;
    }
    return written;
}

static int oss_open(void) {
    g_oss_fd = oss_open_fd();
    g_oss_last_reopen_ns = os_now_ns();
    return g_oss_fd >= 0;
}

static void audio_backend_write(const f32 *samples, i32 frames) {
    if (g_oss_fd < 0) {
        u64 now = os_now_ns();
        if (now - g_oss_last_reopen_ns >= 500000000ULL) {
            g_oss_fd = oss_open_fd();
            g_oss_last_reopen_ns = now;
        }
        if (g_oss_fd < 0) {
            g_audio.frames_dropped += (u64)(frames > 0 ? frames : 0);
            return;
        }
    }
    i32 w = oss_write_f32(g_oss_fd, samples, frames);
    if (w < 0) {
        close(g_oss_fd);
        g_oss_fd = -1;
        g_oss_last_reopen_ns = os_now_ns();
        g_audio.frames_dropped += (u64)(frames > 0 ? frames : 0);
    } else if (w < frames) {
        g_audio.frames_dropped += (u64)(frames - w);
    }
}

static void audio_backend_close(void) {
    if (g_oss_fd >= 0) {
        close(g_oss_fd);
        g_oss_fd = -1;
    }
}
#elif defined(_WIN32)
#define AUDIO_BACKEND_WASAPI 1
#ifndef COBJMACROS
#define COBJMACROS
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>

#ifndef AUDCLNT_STREAMFLAGS_EVENTCALLBACK
#define AUDCLNT_STREAMFLAGS_EVENTCALLBACK 0x00040000u
#endif
#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000u
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000u
#endif
#ifndef AUDCLNT_E_DEVICE_INVALIDATED
#define AUDCLNT_E_DEVICE_INVALIDATED ((HRESULT)0x88890004L)
#endif

static const GUID FASTC_CLSID_MMDeviceEnumerator = {
    0xbcde0395u, 0xe52fu, 0x467cu, {0x8eu, 0x3du, 0xc4u, 0x57u, 0x92u, 0x91u, 0x69u, 0x2eu}
};
static const GUID FASTC_IID_IMMDeviceEnumerator = {
    0xa95664d2u, 0x9614u, 0x4f35u, {0xa7u, 0x46u, 0xdeu, 0x8du, 0xb6u, 0x36u, 0x17u, 0xe6u}
};
static const GUID FASTC_IID_IAudioClient = {
    0x1cb9ad4cu, 0xdbfau, 0x4c32u, {0xb1u, 0x78u, 0xc2u, 0xf5u, 0x68u, 0xa7u, 0x03u, 0xb2u}
};
static const GUID FASTC_IID_IAudioRenderClient = {
    0xf294acfcU, 0x3146u, 0x4483u, {0xa7u, 0xbfu, 0xadu, 0xdcu, 0xa7u, 0xc2u, 0x60u, 0xe2u}
};
static const GUID FASTC_SUBTYPE_IEEE_FLOAT = {
    0x00000003u, 0x0000u, 0x0010u, {0x80u, 0x00u, 0x00u, 0xaau, 0x00u, 0x38u, 0x9bu, 0x71u}
};
static const GUID FASTC_SUBTYPE_PCM = {
    0x00000001u, 0x0000u, 0x0010u, {0x80u, 0x00u, 0x00u, 0xaau, 0x00u, 0x38u, 0x9bu, 0x71u}
};

typedef struct {
    IAudioClient       *client;
    IAudioRenderClient *render;
    HANDLE              event;
    u32                 buf_frames;
    u32                 mix_rate;
    u32                 mix_channels;
    u16                 mix_bits;
    int                 mix_is_float;
    int                 com_init;
    int                 started;
    f64                 resamp_cursor;
} WasapiDev;

static WasapiDev g_wasapi;
static u64 g_wasapi_last_reopen_ns = 0ULL;

static int wasapi_utf8_to_wide_long(const char *utf8, wchar_t *out, int cap) {
    if (!utf8 || !out || cap <= 0) return 0;
    wchar_t tmp[4096];
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, tmp, 4096);
    if (n <= 0) {
        out[0] = L'\0';
        return 0;
    }
    usize len = (usize)(n - 1);
    int already_ext = (len >= 4 && tmp[0] == L'\\' && tmp[1] == L'\\' &&
                       (tmp[2] == L'?' || tmp[2] == L'.') && tmp[3] == L'\\');
    if (len >= 248 && !already_ext) {
        for (usize i = 0; i < len; ++i) {
            if (tmp[i] == L'/') tmp[i] = L'\\';
        }
        int is_unc = (len >= 2 && tmp[0] == L'\\' && tmp[1] == L'\\');
        const wchar_t *prefix = is_unc ? L"\\\\?\\UNC\\" : L"\\\\?\\";
        usize plen = is_unc ? 8u : 4u;
        const wchar_t *src = is_unc ? (tmp + 2) : tmp;
        usize slen = is_unc ? (len - 2u) : len;
        if (plen + slen + 1u > (usize)cap) return 0;
        memcpy(out, prefix, plen * sizeof(wchar_t));
        memcpy(out + plen, src, (slen + 1u) * sizeof(wchar_t));
        return 1;
    }
    if (len + 1u > (usize)cap) return 0;
    memcpy(out, tmp, (len + 1u) * sizeof(wchar_t));
    return 1;
}

static int wasapi_parse_mix_format(const WAVEFORMATEX *wf, u32 *out_rate, u32 *out_ch,
                                   u16 *out_bits, int *out_is_float) {
    if (!wf || wf->nSamplesPerSec == 0 || wf->nChannels == 0) return 0;
    int is_float = 0;
    if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        is_float = 1;
    } else if (wf->wFormatTag == WAVE_FORMAT_PCM) {
        is_float = 0;
    } else if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
               wf->cbSize >= (sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))) {
        const WAVEFORMATEXTENSIBLE *wfe = (const WAVEFORMATEXTENSIBLE *)wf;
        if (memcmp(&wfe->SubFormat, &FASTC_SUBTYPE_IEEE_FLOAT, sizeof(GUID)) == 0) {
            is_float = 1;
        } else if (memcmp(&wfe->SubFormat, &FASTC_SUBTYPE_PCM, sizeof(GUID)) == 0) {
            is_float = 0;
        } else {
            return 0;
        }
    } else {
        return 0;
    }
    u16 bits = wf->wBitsPerSample;
    if (is_float && bits != 32) return 0;
    if (!is_float && bits != 16 && bits != 24 && bits != 32) return 0;
    if (wf->nChannels > 8) return 0;
    *out_rate = (u32)wf->nSamplesPerSec;
    *out_ch = (u32)wf->nChannels;
    *out_bits = bits;
    *out_is_float = is_float;
    return 1;
}

static void wasapi_dev_close(WasapiDev *w, int uninit_com) {
    if (!w) return;
    if (w->client) IAudioClient_Stop(w->client);
    if (w->render) {
        IAudioRenderClient_Release(w->render);
        w->render = NULL;
    }
    if (w->client) {
        IAudioClient_Release(w->client);
        w->client = NULL;
    }
    if (w->event) {
        CloseHandle(w->event);
        w->event = NULL;
    }
    w->buf_frames = 0;
    w->started = 0;
    w->resamp_cursor = 0.0;
    if (uninit_com && w->com_init) {
        CoUninitialize();
        w->com_init = 0;
    }
}

static HRESULT wasapi_try_init_format(IMMDevice *dev, IAudioClient **io_client,
                                      const WAVEFORMATEX *wf, REFERENCE_TIME dur,
                                      DWORD base_flags, int try_event,
                                      HANDLE *out_ev, u32 *out_buf_frames,
                                      IAudioRenderClient **out_render) {
    *out_ev = NULL;
    *out_buf_frames = 0;
    *out_render = NULL;
    IAudioClient *client = *io_client;
    if (!client) {
        HRESULT hr = IMMDevice_Activate(dev, &FASTC_IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&client);
        if (FAILED(hr) || !client) return FAILED(hr) ? hr : E_FAIL;
        *io_client = client;
    }
    HRESULT hr = E_FAIL;
    HANDLE ev = NULL;
    if (try_event) {
        ev = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (ev) {
            hr = IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED,
                                         base_flags | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                         dur, 0, wf, NULL);
            if (SUCCEEDED(hr)) {
                hr = IAudioClient_SetEventHandle(client, ev);
            }
            if (FAILED(hr)) {
                CloseHandle(ev);
                ev = NULL;
                IAudioClient_Release(client);
                client = NULL;
                *io_client = NULL;
                hr = IMMDevice_Activate(dev, &FASTC_IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&client);
                if (FAILED(hr) || !client) return FAILED(hr) ? hr : E_FAIL;
                *io_client = client;
            }
        }
    }
    if (!ev) {
        hr = IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED, base_flags,
                                     dur, 0, wf, NULL);
    }
    if (FAILED(hr)) {
        if (ev) CloseHandle(ev);
        return hr;
    }
    UINT32 bf = 0;
    hr = IAudioClient_GetBufferSize(client, &bf);
    if (FAILED(hr) || bf == 0) {
        if (ev) CloseHandle(ev);
        return FAILED(hr) ? hr : E_FAIL;
    }
    IAudioRenderClient *render = NULL;
    hr = IAudioClient_GetService(client, &FASTC_IID_IAudioRenderClient, (void **)&render);
    if (FAILED(hr) || !render) {
        if (ev) CloseHandle(ev);
        return FAILED(hr) ? hr : E_FAIL;
    }
    *out_ev = ev;
    *out_buf_frames = (u32)bf;
    *out_render = render;
    return S_OK;
}

static int wasapi_dev_open(WasapiDev *w, REFERENCE_TIME dur, int set_thread_prio) {
    if (!w) return 0;
    if (set_thread_prio) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    if (!w->com_init) {
        HRESULT chr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
        if (SUCCEEDED(chr)) w->com_init = 1;
    }
    IMMDeviceEnumerator *en = NULL;
    IMMDevice *dev = NULL;
    IAudioClient *client = NULL;
    IAudioRenderClient *render = NULL;
    HANDLE ev = NULL;
    u32 buf_frames = 0;
    u32 mix_rate = HOST_AUDIO_SAMPLE_RATE;
    u32 mix_ch = HOST_AUDIO_CHANNELS;
    u16 mix_bits = 32;
    int mix_is_float = 1;

    HRESULT hr = CoCreateInstance(&FASTC_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
                                  &FASTC_IID_IMMDeviceEnumerator, (void **)&en);
    if (SUCCEEDED(hr) && en) {
        hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev);
    }
    if (SUCCEEDED(hr) && dev) {
        WAVEFORMATEXTENSIBLE wf;
        memset(&wf, 0, sizeof(wf));
        wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        wf.Format.nChannels = HOST_AUDIO_CHANNELS;
        wf.Format.nSamplesPerSec = HOST_AUDIO_SAMPLE_RATE;
        wf.Format.wBitsPerSample = 32;
        wf.Format.nBlockAlign = (WORD)(wf.Format.nChannels * (wf.Format.wBitsPerSample / 8));
        wf.Format.nAvgBytesPerSec = wf.Format.nSamplesPerSec * wf.Format.nBlockAlign;
        wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        wf.Samples.wValidBitsPerSample = 32;
        wf.dwChannelMask = 3u; /* SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT */
        wf.SubFormat = FASTC_SUBTYPE_IEEE_FLOAT;

        /* Fast Win10+ path: let WASAPI resample/convert to device mix format. */
        DWORD base_flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        hr = wasapi_try_init_format(dev, &client, &wf.Format, dur, base_flags, 1,
                                    &ev, &buf_frames, &render);

        /* Win7/8/8.1 fallback (or AUDCLNT_E_UNSUPPORTED_FORMAT): use native mix format. */
        if (FAILED(hr)) {
            if (client) {
                IAudioClient_Release(client);
                client = NULL;
            }
            hr = IMMDevice_Activate(dev, &FASTC_IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&client);
            if (SUCCEEDED(hr) && client) {
                WAVEFORMATEX *mix_wf = NULL;
                hr = IAudioClient_GetMixFormat(client, &mix_wf);
                if (SUCCEEDED(hr) && mix_wf) {
                    if (wasapi_parse_mix_format(mix_wf, &mix_rate, &mix_ch, &mix_bits, &mix_is_float)) {
                        hr = wasapi_try_init_format(dev, &client, mix_wf, dur, 0, 1,
                                                    &ev, &buf_frames, &render);
                    } else {
                        hr = E_FAIL;
                    }
                    CoTaskMemFree(mix_wf);
                }
            }
        }
    }

    if (SUCCEEDED(hr) && client && render && buf_frames > 0) {
        w->client = client;
        w->render = render;
        w->event = ev;
        w->buf_frames = buf_frames;
        w->mix_rate = mix_rate;
        w->mix_channels = mix_ch;
        w->mix_bits = mix_bits;
        w->mix_is_float = mix_is_float;
        w->resamp_cursor = 0.0;
        if (SUCCEEDED(IAudioClient_Start(client))) {
            w->started = 1;
        }
    } else {
        if (ev) CloseHandle(ev);
        if (render) IAudioRenderClient_Release(render);
        if (client) IAudioClient_Release(client);
    }
    if (dev) IMMDevice_Release(dev);
    if (en) IMMDeviceEnumerator_Release(en);
    return w->client != NULL;
}

static void wasapi_write_sample(BYTE *p, u16 bits, int is_float, f32 v) {
    v = audio_sanitize_sample(v, NULL);
    if (is_float) {
        memcpy(p, &v, 4);
    } else if (bits == 16) {
        i16 s = (i16)(v * 32767.0f);
        memcpy(p, &s, 2);
    } else if (bits == 24) {
        i32 s = (i32)(v * 8388607.0f);
        p[0] = (BYTE)(s & 0xFF);
        p[1] = (BYTE)((s >> 8) & 0xFF);
        p[2] = (BYTE)((s >> 16) & 0xFF);
    } else {
        i32 s = (i32)((double)v * 2147483647.0);
        memcpy(p, &s, 4);
    }
}

static void wasapi_encode_frame(BYTE *dst, u32 ch, u16 bits, int is_float, f32 l, f32 r) {
    u32 bps = (u32)(bits / 8);
    if (ch == 1) {
        wasapi_write_sample(dst, bits, is_float, 0.5f * (l + r));
        return;
    }
    wasapi_write_sample(dst, bits, is_float, l);
    wasapi_write_sample(dst + bps, bits, is_float, r);
    for (u32 c = 2; c < ch; ++c) {
        wasapi_write_sample(dst + (usize)c * bps, bits, is_float, 0.0f);
    }
}

static i32 wasapi_dev_write(WasapiDev *w, const f32 *samples, i32 frames, int allow_wait,
                            u64 *io_last_reopen_ns, int headless_null, u64 *io_pace_next_ns,
                            REFERENCE_TIME reopen_dur) {
    if (!w || !samples || frames <= 0) return 0;
    if (!w->client || !w->render || w->buf_frames == 0) {
        u64 now = os_now_ns();
        if (io_last_reopen_ns && now - *io_last_reopen_ns >= 500000000ULL) {
            wasapi_dev_open(w, reopen_dur, 0);
            *io_last_reopen_ns = now;
        }
        if (!w->client || !w->render || w->buf_frames == 0) {
            if (!headless_null) audio_pace_realtime(io_pace_next_ns, frames);
            return -1;
        }
    }
    if (!w->started) {
        HRESULT hr = IAudioClient_Start(w->client);
        if (FAILED(hr)) {
            wasapi_dev_close(w, 0);
            if (!wasapi_dev_open(w, reopen_dur, 0)) {
                if (io_last_reopen_ns) *io_last_reopen_ns = os_now_ns();
                if (!headless_null) audio_pace_realtime(io_pace_next_ns, frames);
                return -1;
            }
        } else {
            w->started = 1;
        }
    }

    int fast_f32 = (w->mix_rate == HOST_AUDIO_SAMPLE_RATE &&
                    w->mix_channels == HOST_AUDIO_CHANNELS &&
                    w->mix_is_float && w->mix_bits == 32);
    f64 step = (w->mix_rate > 0u) ? ((f64)HOST_AUDIO_SAMPLE_RATE / (f64)w->mix_rate) : 1.0;
    u32 bytes_per_frame = w->mix_channels * (u32)(w->mix_bits / 8);

    i32 consumed = 0;
    int guard = 0;
    u64 full_since_ns = 0ull;
    int dev_lost = 0;
    while (consumed < frames && guard++ < 512) {
        UINT32 pad = 0;
        HRESULT hr = IAudioClient_GetCurrentPadding(w->client, &pad);
        if (FAILED(hr)) {
            dev_lost = 1;
            break;
        }
        u32 avail = (w->buf_frames > pad) ? (w->buf_frames - pad) : 0u;
        if (avail == 0u) {
            if (!allow_wait) break;
            u64 now_wait = os_now_ns();
            if (full_since_ns == 0ull) {
                full_since_ns = now_wait;
            } else if (now_wait > full_since_ns && now_wait - full_since_ns >= 1500000000ull) {
                dev_lost = 1;
                break;
            }
            if (w->event) WaitForSingleObject(w->event, 100);
            else Sleep(8);
            continue;
        }
        full_since_ns = 0ull;
        i32 src_rem = frames - consumed;
        u32 want = 0;
        if (fast_f32) {
            want = (u32)src_rem < avail ? (u32)src_rem : avail;
        } else {
            f64 avail_src = (f64)src_rem - w->resamp_cursor;
            if (avail_src <= 0.0) {
                consumed = frames;
                w->resamp_cursor = 0.0;
                break;
            }
            u32 est = (u32)(avail_src / step);
            if (est == 0u) est = 1u;
            want = est < avail ? est : avail;
        }
        BYTE *dst = NULL;
        hr = IAudioRenderClient_GetBuffer(w->render, want, &dst);
        if (FAILED(hr) || !dst) {
            dev_lost = 1;
            break;
        }
        u32 produced = 0;
        if (fast_f32) {
            memcpy(dst, samples + (usize)consumed * HOST_AUDIO_CHANNELS,
                   (usize)want * HOST_AUDIO_CHANNELS * sizeof(f32));
            produced = want;
            consumed += (i32)want;
        } else {
            const f32 *src = samples + (usize)consumed * HOST_AUDIO_CHANNELS;
            while (produced < want) {
                i32 idx = (i32)w->resamp_cursor;
                if (idx >= src_rem) break;
                f32 frac = (f32)(w->resamp_cursor - (f64)idx);
                if (frac < 0.0f) frac = 0.0f;
                f32 l0 = src[idx * 2 + 0];
                f32 r0 = src[idx * 2 + 1];
                f32 l1 = (idx + 1 < src_rem) ? src[(idx + 1) * 2 + 0] : l0;
                f32 r1 = (idx + 1 < src_rem) ? src[(idx + 1) * 2 + 1] : r0;
                f32 l = l0 + (l1 - l0) * frac;
                f32 r = r0 + (r1 - r0) * frac;
                wasapi_encode_frame(dst + (usize)produced * bytes_per_frame,
                                    w->mix_channels, w->mix_bits, w->mix_is_float, l, r);
                produced++;
                w->resamp_cursor += step;
            }
            i32 adv = (i32)w->resamp_cursor;
            if (adv > src_rem) adv = src_rem;
            consumed += adv;
            w->resamp_cursor -= (f64)adv;
            if (w->resamp_cursor < 0.0) w->resamp_cursor = 0.0;
        }
        hr = IAudioRenderClient_ReleaseBuffer(w->render, produced, 0);
        if (FAILED(hr)) {
            dev_lost = 1;
            break;
        }
    }

    if (dev_lost) {
        g_audio.xruns++;
        wasapi_dev_close(w, 0);
        /* One immediate reopen handles seamless hot-swap / BT A2DP<->SCO switch;
         * if all endpoints are gone, throttle retries to 500ms and report offline. */
        if (!wasapi_dev_open(w, reopen_dur, 0)) {
            if (io_last_reopen_ns) *io_last_reopen_ns = os_now_ns();
            if (!headless_null) audio_pace_realtime(io_pace_next_ns, frames - consumed);
            return -1;
        }
        return consumed;
    }
    return consumed;
}

static int wasapi_open(void) {
    /* 250ms buffer for HostAPI push/tone (non-blocking 60Hz producer). */
    int ok = wasapi_dev_open(&g_wasapi, 2500000, 0);
    g_wasapi_last_reopen_ns = os_now_ns();
    return ok;
}

static void audio_backend_write(const f32 *samples, i32 frames) {
    i32 w = wasapi_dev_write(&g_wasapi, samples, frames, 0,
                             &g_wasapi_last_reopen_ns, 1, NULL, 2500000);
    if (w < 0) g_audio.frames_dropped += (u64)(frames > 0 ? frames : 0);
    else if (w < frames) g_audio.frames_dropped += (u64)(frames - w);
}

static void audio_backend_close(void) {
    wasapi_dev_close(&g_wasapi, 1);
}
#elif defined(__wasm32__)
#define AUDIO_BACKEND_WASM 1
/* WebAudio requires emscripten JS glue (AudioContext + ScriptProcessor/
   AudioWorklet). Native clang --target=wasm32 builds analysis-only; the
   real output path is provided by the wasm shell's JS (see docs). */
static int wasm_open(void) { return 0; }
static void audio_backend_write(const f32 *s, i32 f) {
    (void)s;
    (void)f;
}
static void audio_backend_close(void) {}
#else
#define AUDIO_BACKEND_NULL 1
static void audio_backend_write(const f32 *s, i32 frames) {
    (void)s;
    g_audio.frames_dropped += (u64)(frames > 0 ? frames : 0);
}
static void audio_backend_close(void) {}
#endif

/* ================= Lifecycle + HostAPI ================= */
int audio_init(void) {
    if (g_audio.started) return 1;
    memset(&g_audio, 0, sizeof(g_audio));
    g_audio.ring = (f32 *)calloc((usize)AUDIO_RING_FRAMES * HOST_AUDIO_CHANNELS, sizeof(f32));
    if (!g_audio.ring) return 0;
    OsMutex *mu = os_mutex_create();
    if (!mu) {
        free(g_audio.ring);
        g_audio.ring = NULL;
        return 0;
    }

    int ok = 0;
    u32 bid = 5; /* null */
    const char *force = getenv("FASTC_AUDIO");
#if defined(AUDIO_BACKEND_LINUX)
    if (!force || strcmp(force, "alsa") == 0) {
        if (alsa_open()) {
            ok = 1;
            bid = 1;
        }
    }
    if (!ok && (!force || strcmp(force, "null") != 0)) {
        /* PulseAudio fallback is intentionally NOT linked in v1: ALSA
           default route covers PipeWire/Pulse systems. Documented. */
    }
#elif defined(AUDIO_BACKEND_OSS)
    if (!force || strcmp(force, "oss") == 0) {
        if (oss_open()) {
            ok = 1;
            bid = 2;
        }
    }
#elif defined(AUDIO_BACKEND_WASAPI)
    if ((!force || strcmp(force, "wasapi") == 0 || strcmp(force, "force") == 0) &&
        (!force || strcmp(force, "null") != 0)) {
        if (wasapi_open()) {
            ok = 1;
            bid = 3;
        }
    }
#elif defined(AUDIO_BACKEND_WASM)
    if (wasm_open()) {
        ok = 1;
        bid = 4;
    }
#endif
    (void)force;
    g_audio.backend_id = ok ? bid : 5;
    g_audio.started = 1;
    __atomic_store_n(&g_audio_mu, mu, __ATOMIC_RELEASE);
    return 1;
}

void audio_shutdown(void) {
    OsMutex *mu = __atomic_exchange_n(&g_audio_mu, NULL, __ATOMIC_ACQ_REL);
    if (mu) os_mutex_lock(mu);
    audio_backend_close();
    free(g_audio.ring);
    g_audio.ring = NULL;
    g_audio.started = 0;
    if (mu) {
        os_mutex_unlock(mu);
        os_mutex_destroy(mu);
    }
}

i32 host_audio_push(const f32 *samples, i32 frames, i32 channels) {
    if (!samples || frames <= 0 || channels < 1 || channels > 2) return 0;
    if (!g_audio.started) audio_init();
    audio_capture_push(samples, frames, channels);
    f32 clean[512 * HOST_AUDIO_CHANNELS];
    i32 off = 0;
    while (off < frames) {
        i32 n = frames - off;
        if (n > 512) n = 512;
        for (i32 i = 0; i < n; ++i) {
            f32 l = samples[(off + i) * channels + 0];
            f32 r = channels >= 2 ? samples[(off + i) * channels + 1] : l;
            clean[i * HOST_AUDIO_CHANNELS + 0] = audio_sanitize_sample(l, NULL);
            clean[i * HOST_AUDIO_CHANNELS + 1] = audio_sanitize_sample(r, NULL);
        }
        audio_backend_write(clean, n);
        off += n;
    }
    return frames;
}

i32 host_audio_tone(f32 freq_hz, i32 duration_ms, f32 volume) {
    if (!g_audio.started) audio_init();
    if (freq_hz <= 0.0f || duration_ms <= 0) return 0;
    if (volume < 0.0f) volume = 0.0f;
    if (volume > 1.0f) volume = 1.0f;
    i32 frames = (i32)((double)duration_ms * 0.001 * HOST_AUDIO_SAMPLE_RATE);
    if (frames <= 0) return 0;
    if (frames > HOST_AUDIO_SAMPLE_RATE * 2) frames = HOST_AUDIO_SAMPLE_RATE * 2;
    f32 *buf = (f32 *)malloc((usize)frames * HOST_AUDIO_CHANNELS * sizeof(f32));
    if (!buf) return 0;
    double phase = 0.0;
    double step = 2.0 * M_PI * (double)freq_hz / (double)HOST_AUDIO_SAMPLE_RATE;
    i32 fade = frames / 10;
    if (fade < 1) fade = 1;
    for (i32 i = 0; i < frames; i++) {
        double env = 1.0;
        if (i < fade) env = (double)i / (double)fade;
        else if (i > frames - fade) env = (double)(frames - i) / (double)fade;
        f32 s = (f32)(sin(phase) * (double)volume * env);
        buf[i * HOST_AUDIO_CHANNELS + 0] = s;
        if (HOST_AUDIO_CHANNELS > 1) buf[i * HOST_AUDIO_CHANNELS + 1] = s;
        phase += step;
    }
    i32 pushed = host_audio_push(buf, frames, HOST_AUDIO_CHANNELS);
    free(buf);
    return pushed;
}

i32 host_audio_stats(AudioStats *out) {
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    out->struct_size = (u32)sizeof(AudioStats);
    out->sample_rate = HOST_AUDIO_SAMPLE_RATE;
    out->channels = HOST_AUDIO_CHANNELS;
    out->backend_id = g_audio.backend_id;
#if defined(AUDIO_BACKEND_LINUX)
    out->running = g_alsa ? 1 : 0;
#elif defined(AUDIO_BACKEND_OSS)
    out->running = g_oss_fd >= 0 ? 1 : 0;
#elif defined(AUDIO_BACKEND_WASAPI)
    out->running = g_wasapi.client ? 1 : 0;
#else
    out->running = g_audio.started ? 1 : 0;
#endif
    OsMutex *mu = __atomic_load_n(&g_audio_mu, __ATOMIC_ACQUIRE);
    if (mu) os_mutex_lock(mu);
    audio_analyze();
    out->frames_pushed = g_audio.frames_pushed;
    out->frames_dropped = g_audio.frames_dropped;
    out->xruns = g_audio.xruns;
    out->clips = g_audio.clips;
    out->peak = g_audio.peak;
    out->rms = g_audio.rms;
    memcpy(out->spectrum, g_audio.spectrum, sizeof(out->spectrum));
    if (mu) os_mutex_unlock(mu);
    return 1;
}

/* Dump capture ring (last ~2s, chronological) as 16-bit PCM WAV. */
int audio_dump_wav(const char *path) {
    if (!path) return 0;
    OsMutex *mu = __atomic_load_n(&g_audio_mu, __ATOMIC_ACQUIRE);
    if (!mu) return 0;
    os_mutex_lock(mu);
    if (!g_audio.ring || g_audio.frames_pushed == 0) {
        os_mutex_unlock(mu);
        return 0;
    }
    u64 avail = g_audio.frames_pushed < AUDIO_RING_FRAMES ? g_audio.frames_pushed : AUDIO_RING_FRAMES;
    u64 start = g_audio.ring_pos >= avail ? g_audio.ring_pos - avail : 0;
    usize snap_floats = (usize)avail * HOST_AUDIO_CHANNELS;
    f32 *snap = (f32 *)malloc(snap_floats * sizeof(f32));
    if (!snap) {
        os_mutex_unlock(mu);
        return 0;
    }
    for (u64 i = 0; i < avail; i++) {
        u64 pos = (start + i) % AUDIO_RING_FRAMES;
        for (int c = 0; c < HOST_AUDIO_CHANNELS; c++) {
            snap[i * HOST_AUDIO_CHANNELS + c] = g_audio.ring[pos * HOST_AUDIO_CHANNELS + c];
        }
    }
    os_mutex_unlock(mu);
#ifdef _WIN32
    wchar_t wpath[4096];
    if (!wasapi_utf8_to_wide_long(path, wpath, 4096)) {
        free(snap);
        return 0;
    }
    FILE *f = _wfopen(wpath, L"wb");
#else
    FILE *f = fopen(path, "wb");
#endif
    if (!f) {
        free(snap);
        return 0;
    }
    u32 data_bytes = (u32)(avail * HOST_AUDIO_CHANNELS * 2);
    u32 riff_size = 36 + data_bytes;
    u32 fmt_size = 16;
    u16 fmt = 1;
    u16 chans = HOST_AUDIO_CHANNELS;
    u32 rate = HOST_AUDIO_SAMPLE_RATE;
    u32 byte_rate = rate * chans * 2;
    u16 block_align = (u16)(chans * 2);
    u16 bits = 16;
    int ok = 1;
    /* RIFF header */
    if (fwrite("RIFF", 1, 4, f) != 4 ||
        fwrite(&riff_size, 4, 1, f) != 1 ||
        fwrite("WAVE", 1, 4, f) != 4 ||
        fwrite("fmt ", 1, 4, f) != 4 ||
        fwrite(&fmt_size, 4, 1, f) != 1 ||
        fwrite(&fmt, 2, 1, f) != 1 ||
        fwrite(&chans, 2, 1, f) != 1 ||
        fwrite(&rate, 4, 1, f) != 1 ||
        fwrite(&byte_rate, 4, 1, f) != 1 ||
        fwrite(&block_align, 2, 1, f) != 1 ||
        fwrite(&bits, 2, 1, f) != 1 ||
        fwrite("data", 1, 4, f) != 4 ||
        fwrite(&data_bytes, 4, 1, f) != 1) {
        ok = 0;
    }
    i16 pcm_buf[1024 * HOST_AUDIO_CHANNELS];
    u64 written = 0;
    while (ok && written < avail) {
        u64 chunk = avail - written;
        if (chunk > 1024u) chunk = 1024u;
        for (u64 i = 0; i < chunk * HOST_AUDIO_CHANNELS; i++) {
            pcm_buf[i] = audio_f32_to_i16(snap[written * HOST_AUDIO_CHANNELS + i]);
        }
        usize samples = (usize)(chunk * HOST_AUDIO_CHANNELS);
        if (fwrite(pcm_buf, sizeof(i16), samples, f) != samples) {
            ok = 0;
            break;
        }
        written += chunk;
    }
    if (fclose(f) != 0) ok = 0;
    free(snap);
    return ok;
}

/* ---- Dedicated Low-Latency Streaming Audio Output (for Media Playback Thread) ----
 * Separate PCM handle with ~45ms buffer and immediate snd_pcm_drop() flush on seek/pause/switch
 * so user transport actions take effect with zero audible tail lag. */
typedef struct AudioStream {
#if defined(AUDIO_BACKEND_LINUX)
    snd_pcm_t *pcm;
    int        is_s16;
    u64        last_reopen_ns;
#elif defined(AUDIO_BACKEND_OSS)
    int        fd;
    u64        last_reopen_ns;
#elif defined(AUDIO_BACKEND_WASAPI)
    WasapiDev  wasapi;
    u64        last_reopen_ns;
#else
    int dummy;
#endif
    u64 pace_next_ns;
    int headless_null;
#ifndef FASTC_STANDALONE
    int unpaced;
#endif
} AudioStream;

int audio_stream_is_headless(const AudioStream *s) {
    return s && s->headless_null;
}

AudioStream *audio_stream_open(int headless) {
    const char *fail = getenv("FASTC_TEST_NO_AUDIO");
    if (fail && strcmp(fail, "1") == 0) return NULL;
    AudioStream *s = (AudioStream *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    const char *force = getenv("FASTC_AUDIO");
    int want_null = (headless && (!force || strcmp(force, "force") != 0)) ||
                    (force && strcmp(force, "null") == 0);
#ifndef FASTC_STANDALONE
    const char *clock_mode = getenv("FASTC_TEST_CLOCK");
    s->unpaced = headless && clock_mode && !strcmp(clock_mode, "1");
    if (s->unpaced) want_null = 1;
#endif
    s->headless_null = want_null;
#if defined(AUDIO_BACKEND_LINUX)
    if (!want_null) {
        /* 60ms latency target: instant seek/pause with glitch-free PulseAudio/ALSA streaming. */
        s->pcm = alsa_open_pcm(60000u, &s->is_s16);
        s->last_reopen_ns = os_now_ns();
    }
#elif defined(AUDIO_BACKEND_OSS)
    s->fd = -1;
    if (!want_null) {
        s->fd = oss_open_fd();
        s->last_reopen_ns = os_now_ns();
    }
#elif defined(AUDIO_BACKEND_WASAPI)
    if (!want_null) {
        /* 160ms ring buffer eliminates Windows 15.6ms timer-granularity underrun crackles;
         * IAudioClient_Stop+Reset still makes seek/pause/track-switch instantaneous. */
        wasapi_dev_open(&s->wasapi, 1600000, 1);
        s->last_reopen_ns = os_now_ns();
    }
#endif
    if (want_null) return s;
#if defined(AUDIO_BACKEND_LINUX)
    if (s->pcm) return s;
#elif defined(AUDIO_BACKEND_OSS)
    if (s->fd >= 0) return s;
#elif defined(AUDIO_BACKEND_WASAPI)
    if (s->wasapi.client) return s;
    wasapi_dev_close(&s->wasapi, 1);
#endif
    free(s);
    return NULL;
}

void audio_stream_stop(AudioStream *s) {
    if (!s) return;
    s->pace_next_ns = 0ULL;
#if defined(AUDIO_BACKEND_LINUX)
    if (s->pcm) {
        g_alsa_api.drop(s->pcm);
    }
#elif defined(AUDIO_BACKEND_OSS)
    if (s->fd >= 0) {
        ioctl(s->fd, SNDCTL_DSP_RESET, 0);
    }
#elif defined(AUDIO_BACKEND_WASAPI)
    if (s->wasapi.client) {
        IAudioClient_Stop(s->wasapi.client);
        IAudioClient_Reset(s->wasapi.client);
        s->wasapi.started = 0;
        s->wasapi.resamp_cursor = 0.0;
    }
#endif
}

void audio_stream_prepare(AudioStream *s) {
    if (!s) return;
    s->pace_next_ns = 0ULL;
#if defined(AUDIO_BACKEND_LINUX)
    if (s->pcm) {
        g_alsa_api.prepare(s->pcm);
        /* Prime a tiny 5.3ms silent cushion so PulseAudio/ALSA never starts on an
         * underrun/resampler drift spike right after a seek or track switch. */
        static const f32 silence[256 * 2];
        alsa_write_frames(s->pcm, s->is_s16, silence, 256);
    }
#elif defined(AUDIO_BACKEND_WASAPI)
    if (s->wasapi.client && !s->wasapi.started) {
        s->wasapi.started = SUCCEEDED(IAudioClient_Start(s->wasapi.client));
    }
#endif
}

void audio_stream_flush(AudioStream *s) {
    audio_stream_stop(s);
    audio_stream_prepare(s);
}

i32 audio_stream_write(AudioStream *s, const f32 *samples, i32 frames) {
    if (!s || !samples || frames <= 0) return 0;
    audio_capture_push(samples, frames, HOST_AUDIO_CHANNELS);
    if (s->headless_null) {
#ifndef FASTC_STANDALONE
        if (s->unpaced) return frames;
#endif
        audio_pace_realtime(&s->pace_next_ns, frames);
        return frames;
    }
#if defined(AUDIO_BACKEND_LINUX)
    if (!s->pcm) {
        u64 now = os_now_ns();
        if (now - s->last_reopen_ns >= 500000000ULL) {
            s->pcm = alsa_open_pcm(60000u, &s->is_s16);
            s->last_reopen_ns = now;
        }
        if (!s->pcm) {
            audio_pace_realtime(&s->pace_next_ns, frames);
            return -1;
        }
    }
    i32 written = 0;
    int guard = 0;
    while (written < frames && guard++ < 64) {
        snd_pcm_sframes_t w = alsa_write_frames(s->pcm, s->is_s16,
                                                samples + (usize)written * HOST_AUDIO_CHANNELS,
                                                frames - written);
        if (w < 0) {
            if ((int)w == -ENODEV || g_alsa_api.recover(s->pcm, (int)w, 1) < 0) {
                g_alsa_api.drop(s->pcm);
                g_alsa_api.close(s->pcm);
                s->pcm = NULL;
                s->last_reopen_ns = os_now_ns();
                break;
            }
            continue;
        }
        if (w == 0) break;
        written += (i32)w;
    }
    if (!s->pcm) {
        audio_pace_realtime(&s->pace_next_ns, frames - written);
        return -1;
    }
    return written;
#elif defined(AUDIO_BACKEND_OSS)
    if (s->fd < 0) {
        u64 now = os_now_ns();
        if (now - s->last_reopen_ns >= 500000000ULL) {
            s->fd = oss_open_fd();
            s->last_reopen_ns = now;
        }
        if (s->fd < 0) {
            audio_pace_realtime(&s->pace_next_ns, frames);
            return -1;
        }
    }
    i32 w = oss_write_f32(s->fd, samples, frames);
    if (w < 0) {
        close(s->fd);
        s->fd = -1;
        s->last_reopen_ns = os_now_ns();
        audio_pace_realtime(&s->pace_next_ns, frames);
        return -1;
    }
    return w;
#elif defined(AUDIO_BACKEND_WASAPI)
    return wasapi_dev_write(&s->wasapi, samples, frames, 1,
                            &s->last_reopen_ns, 0, &s->pace_next_ns, 1600000);
#else
    audio_pace_realtime(&s->pace_next_ns, frames);
    return -1;
#endif
}

void audio_stream_close(AudioStream *s) {
    if (!s) return;
#if defined(AUDIO_BACKEND_LINUX)
    if (s->pcm) {
        g_alsa_api.drop(s->pcm);
        g_alsa_api.close(s->pcm);
        s->pcm = NULL;
    }
#elif defined(AUDIO_BACKEND_OSS)
    if (s->fd >= 0) {
        close(s->fd);
        s->fd = -1;
    }
#elif defined(AUDIO_BACKEND_WASAPI)
    wasapi_dev_close(&s->wasapi, 1);
#endif
    free(s);
}
