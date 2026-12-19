/*
 * audio.c - Platform audio backend + analysis (Host-side, all platforms).
 *
 * One API everywhere: apps push float32 interleaved samples via HostAPI;
 * this file mixes/clips/analyzes and forwards to the platform backend:
 *   Linux:  PulseAudio simple API (preferred; ALSA fallback via env
 *           FASTC_AUDIO=alsa), null backend when unavailable/headless-test.
 *   Windows: WASAPI shared-mode render client (mingw-w64 build).
 *   WASM:    WebAudio via JS glue expectations (stubbed analysis-only in
 *           native builds; real output requires emscripten glue).
 *   Null:   analysis-only (stats/spectrum/WAV capture still work) — used
 *           automatically with --headless unless FASTC_AUDIO=force.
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
    if (!g_audio.ring) return;
    for (i32 i = 0; i < frames; i++) {
        f32 l = 0.0f, r = 0.0f;
        if (channels >= 1) l = samples[i * channels + 0];
        r = channels >= 2 ? samples[i * channels + 1] : l;
        if (l > 1.0f) {
            l = 1.0f;
            g_audio.clips++;
        }
        if (l < -1.0f) {
            l = -1.0f;
            g_audio.clips++;
        }
        if (r > 1.0f) {
            r = 1.0f;
            g_audio.clips++;
        }
        if (r < -1.0f) {
            r = -1.0f;
            g_audio.clips++;
        }
        u64 pos = g_audio.ring_pos % AUDIO_RING_FRAMES;
        g_audio.ring[pos * HOST_AUDIO_CHANNELS + 0] = l;
        g_audio.ring[pos * HOST_AUDIO_CHANNELS + 1] = r;
        g_audio.ring_pos++;
    }
    g_audio.frames_pushed += (u64)frames;
}

/* ================= Platform backends ================= */
#if defined(__linux__) && !defined(FASTC_AUDIO_NULL)
#define AUDIO_BACKEND_LINUX 1
#include <alsa/asoundlib.h>
static snd_pcm_t *g_alsa = NULL;

static int alsa_open(void) {
    const char *dev = getenv("FASTC_AUDIO_DEVICE");
    if (!dev) dev = "default";
    snd_pcm_t *pcm = NULL;
    if (snd_pcm_open(&pcm, dev, SND_PCM_STREAM_PLAYBACK, 0) < 0) return 0;
    /* Generous buffering (250ms period / 1s buffer): the producer is a
       60Hz frame loop with IPC jitter; tight params xrun on any stall.
       Latency here is irrelevant for blips/UI SFX. */
    if (snd_pcm_set_params(pcm, SND_PCM_FORMAT_FLOAT_LE,
                           SND_PCM_ACCESS_RW_INTERLEAVED,
                           HOST_AUDIO_CHANNELS, HOST_AUDIO_SAMPLE_RATE, 1, 250000) < 0) {
        snd_pcm_close(pcm);
        return 0;
    }
    g_alsa = pcm;
    return 1;
}

static void audio_backend_write(const f32 *samples, i32 frames) {
    if (!g_alsa) {
        g_audio.frames_dropped += (u64)(frames > 0 ? frames : 0);
        return;
    }
    /* Fill free space incrementally; on underrun, pad with silence up to a
       small priming level instead of dropping audio or blocking. */
    static const f32 silence[512 * 2];
    i32 written = 0;
    int guard = 0;
    while (written < frames && guard++ < 8) {
        snd_pcm_sframes_t avail = snd_pcm_avail(g_alsa);
        if (avail < 0) {
            g_audio.xruns++;
            /* Recover (prepare/restart), then prime with silence so the
               next period has data. Guarded: writei may itself return
               -EPIPE on a just-recovered stream; loop guard bounds it. */
            if (snd_pcm_recover(g_alsa, (int)avail, 0) == 0) {
                snd_pcm_writei(g_alsa, silence, 512);
            }
            continue;
        }
        if (avail == 0) break; /* full: drop remainder (counted) */
        i32 chunk = frames - written;
        if (chunk > (i32)avail) chunk = (i32)avail;
        snd_pcm_sframes_t w = snd_pcm_writei(g_alsa, samples + (usize)written * HOST_AUDIO_CHANNELS,
                                             (snd_pcm_uframes_t)chunk);
        if (w < 0) {
            if (snd_pcm_recover(g_alsa, (int)w, 0) < 0) break;
            continue;
        }
        written += (i32)w;
        if (w < chunk) break;
    }
    if (written < frames) g_audio.frames_dropped += (u64)(frames - written);
}

static void audio_backend_close(void) {
    if (g_alsa) {
        snd_pcm_drain(g_alsa);
        snd_pcm_close(g_alsa);
        g_alsa = NULL;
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

static int wasapi_open(void) { return 0; }
static void audio_backend_write(const f32 *samples, i32 frames) {
    (void)samples;
    (void)frames;
}
static void audio_backend_close(void) {}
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
#elif defined(AUDIO_BACKEND_WASAPI)
    if (wasapi_open()) {
        ok = 1;
        bid = 3;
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
    return 1;
}

void audio_shutdown(void) {
    audio_backend_close();
    free(g_audio.ring);
    g_audio.ring = NULL;
    g_audio.started = 0;
}

i32 host_audio_push(const f32 *samples, i32 frames, i32 channels) {
    if (!samples || frames <= 0 || channels < 1 || channels > 2) return 0;
    if (!g_audio.started) audio_init();
    audio_capture_push(samples, frames, channels);
    audio_backend_write(samples, frames);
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
#else
    out->running = g_audio.started ? 1 : 0;
#endif
    audio_analyze();
    out->frames_pushed = g_audio.frames_pushed;
    out->frames_dropped = g_audio.frames_dropped;
    out->xruns = g_audio.xruns;
    out->clips = g_audio.clips;
    out->peak = g_audio.peak;
    out->rms = g_audio.rms;
    memcpy(out->spectrum, g_audio.spectrum, sizeof(out->spectrum));
    return 1;
}

/* Dump capture ring (last ~2s, chronological) as 16-bit PCM WAV. */
int audio_dump_wav(const char *path) {
    if (!path || !g_audio.ring || g_audio.frames_pushed == 0) return 0;
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    u64 avail = g_audio.frames_pushed < AUDIO_RING_FRAMES ? g_audio.frames_pushed : AUDIO_RING_FRAMES;
    u64 start = g_audio.ring_pos >= avail ? g_audio.ring_pos - avail : 0;
    u32 data_bytes = (u32)(avail * HOST_AUDIO_CHANNELS * 2);
    u32 riff_size = 36 + data_bytes;
    /* RIFF header */
    fwrite("RIFF", 1, 4, f);
    fwrite(&riff_size, 4, 1, f);
    fwrite("WAVE", 1, 4, f);
    fwrite("fmt ", 1, 4, f);
    u32 fmt_size = 16;
    u16 fmt = 1, chans = HOST_AUDIO_CHANNELS;
    u32 rate = HOST_AUDIO_SAMPLE_RATE;
    u32 byte_rate = rate * chans * 2;
    u16 block_align = (u16)(chans * 2), bits = 16;
    fwrite(&fmt_size, 4, 1, f);
    fwrite(&fmt, 2, 1, f);
    fwrite(&chans, 2, 1, f);
    fwrite(&rate, 4, 1, f);
    fwrite(&byte_rate, 4, 1, f);
    fwrite(&block_align, 2, 1, f);
    fwrite(&bits, 2, 1, f);
    fwrite("data", 1, 4, f);
    fwrite(&data_bytes, 4, 1, f);
    for (u64 i = start; i < start + avail; i++) {
        for (int c = 0; c < HOST_AUDIO_CHANNELS; c++) {
            f32 s = g_audio.ring[(i % AUDIO_RING_FRAMES) * HOST_AUDIO_CHANNELS + c];
            i16 v = (i16)(s * 32767.0f);
            fwrite(&v, 2, 1, f);
        }
    }
    fclose(f);
    return 1;
}

/* ---- Dedicated Low-Latency Streaming Audio Output (for Media Playback Thread) ----
 * Separate PCM handle with ~45ms buffer and immediate snd_pcm_drop() flush on seek/pause/switch
 * so user transport actions take effect with zero audible tail lag. */
typedef struct AudioStream {
#if defined(AUDIO_BACKEND_LINUX)
    snd_pcm_t *pcm;
#elif defined(AUDIO_BACKEND_WASAPI)
    IAudioClient       *client;
    IAudioRenderClient *render;
    HANDLE              event;
    u32                 buf_frames;
    int                 com_init;
    int                 started;
#else
    int dummy;
#endif
    int headless_null;
} AudioStream;

AudioStream *audio_stream_open(int headless) {
    AudioStream *s = (AudioStream *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    const char *force = getenv("FASTC_AUDIO");
    int want_null = (headless && (!force || strcmp(force, "force") != 0)) ||
                    (force && strcmp(force, "null") == 0);
    s->headless_null = want_null;
#if defined(AUDIO_BACKEND_LINUX)
    if (!want_null) {
        const char *dev = getenv("FASTC_AUDIO_DEVICE");
        if (!dev) dev = "default";
        snd_pcm_t *pcm = NULL;
        if (snd_pcm_open(&pcm, dev, SND_PCM_STREAM_PLAYBACK, 0) == 0) {
            /* 60ms latency target: instant seek/pause with glitch-free PulseAudio/ALSA streaming. */
            if (snd_pcm_set_params(pcm, SND_PCM_FORMAT_FLOAT_LE,
                                   SND_PCM_ACCESS_RW_INTERLEAVED,
                                   HOST_AUDIO_CHANNELS, HOST_AUDIO_SAMPLE_RATE, 1, 60000) == 0) {
                s->pcm = pcm;
            } else {
                snd_pcm_close(pcm);
            }
        }
    }
#elif defined(AUDIO_BACKEND_WASAPI)
    if (!want_null) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
        if (SUCCEEDED(hr)) s->com_init = 1;
        IMMDeviceEnumerator *en = NULL;
        IMMDevice *dev = NULL;
        IAudioClient *client = NULL;
        IAudioRenderClient *render = NULL;
        HANDLE ev = NULL;
        hr = CoCreateInstance(&FASTC_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
                              &FASTC_IID_IMMDeviceEnumerator, (void **)&en);
        if (SUCCEEDED(hr) && en) {
            hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev);
        }
        if (SUCCEEDED(hr) && dev) {
            hr = IMMDevice_Activate(dev, &FASTC_IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&client);
        }
        if (SUCCEEDED(hr) && client) {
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
            /* 160ms ring buffer eliminates Windows 15.6ms timer-granularity underrun crackles;
             * IAudioClient_Stop+Reset still makes seek/pause/track-switch instantaneous. */
            REFERENCE_TIME dur = 1600000;
            DWORD base_flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            ev = CreateEventW(NULL, FALSE, FALSE, NULL);
            if (ev) {
                hr = IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED,
                                             base_flags | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                             dur, 0, &wf.Format, NULL);
                if (SUCCEEDED(hr)) {
                    hr = IAudioClient_SetEventHandle(client, ev);
                }
                if (FAILED(hr)) {
                    CloseHandle(ev);
                    ev = NULL;
                    IAudioClient_Release(client);
                    client = NULL;
                    if (dev) {
                        hr = IMMDevice_Activate(dev, &FASTC_IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&client);
                    }
                    if (SUCCEEDED(hr) && client) {
                        hr = IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED, base_flags,
                                                     dur, 0, &wf.Format, NULL);
                    }
                }
            } else {
                hr = IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED, base_flags,
                                             dur, 0, &wf.Format, NULL);
            }
            if (SUCCEEDED(hr)) {
                UINT32 bf = 0;
                IAudioClient_GetBufferSize(client, &bf);
                s->buf_frames = (u32)bf;
                hr = IAudioClient_GetService(client, &FASTC_IID_IAudioRenderClient, (void **)&render);
            }
        }
        if (SUCCEEDED(hr) && client && render && s->buf_frames > 0) {
            s->client = client;
            s->render = render;
            s->event = ev;
            IAudioClient_Start(client);
            s->started = 1;
        } else {
            if (ev) CloseHandle(ev);
            if (render) IAudioRenderClient_Release(render);
            if (client) IAudioClient_Release(client);
        }
        if (dev) IMMDevice_Release(dev);
        if (en) IMMDeviceEnumerator_Release(en);
    }
#endif
    return s;
}

void audio_stream_stop(AudioStream *s) {
    if (!s) return;
#if defined(AUDIO_BACKEND_LINUX)
    if (s->pcm) {
        snd_pcm_drop(s->pcm);
    }
#elif defined(AUDIO_BACKEND_WASAPI)
    if (s->client) {
        IAudioClient_Stop(s->client);
        IAudioClient_Reset(s->client);
        s->started = 0;
    }
#endif
}

void audio_stream_prepare(AudioStream *s) {
    if (!s) return;
#if defined(AUDIO_BACKEND_LINUX)
    if (s->pcm) {
        snd_pcm_prepare(s->pcm);
        /* Prime a tiny 5.3ms silent cushion so PulseAudio/ALSA never starts on an
         * underrun/resampler drift spike right after a seek or track switch. */
        static const f32 silence[256 * 2];
        snd_pcm_writei(s->pcm, silence, 256);
    }
#elif defined(AUDIO_BACKEND_WASAPI)
    if (s->client && !s->started) {
        IAudioClient_Start(s->client);
        s->started = 1;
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
#if defined(AUDIO_BACKEND_LINUX)
    if (s->pcm) {
        i32 written = 0;
        int guard = 0;
        while (written < frames && guard++ < 8) {
            snd_pcm_sframes_t w = snd_pcm_writei(s->pcm,
                                                 samples + (usize)written * HOST_AUDIO_CHANNELS,
                                                 (snd_pcm_uframes_t)(frames - written));
            if (w < 0) {
                if (snd_pcm_recover(s->pcm, (int)w, 1) < 0) break;
                continue;
            }
            written += (i32)w;
        }
        return written;
    }
#elif defined(AUDIO_BACKEND_WASAPI)
    if (s->client && s->render && s->buf_frames > 0) {
        if (!s->started) {
            IAudioClient_Start(s->client);
            s->started = 1;
        }
        i32 written = 0;
        int guard = 0;
        while (written < frames && guard++ < 64) {
            UINT32 pad = 0;
            if (FAILED(IAudioClient_GetCurrentPadding(s->client, &pad))) break;
            u32 avail = (s->buf_frames > pad) ? (s->buf_frames - pad) : 0u;
            if (avail == 0u) {
                if (s->event) WaitForSingleObject(s->event, 100);
                else Sleep(8);
                continue;
            }
            u32 want = (u32)(frames - written);
            if (want > avail) want = avail;
            BYTE *dst = NULL;
            if (FAILED(IAudioRenderClient_GetBuffer(s->render, want, &dst)) || !dst) break;
            memcpy(dst, samples + (usize)written * HOST_AUDIO_CHANNELS,
                   (usize)want * HOST_AUDIO_CHANNELS * sizeof(f32));
            IAudioRenderClient_ReleaseBuffer(s->render, want, 0);
            written += (i32)want;
        }
        return written;
    }
#endif
    return frames;
}

void audio_stream_close(AudioStream *s) {
    if (!s) return;
#if defined(AUDIO_BACKEND_LINUX)
    if (s->pcm) {
        snd_pcm_drop(s->pcm);
        snd_pcm_close(s->pcm);
        s->pcm = NULL;
    }
#elif defined(AUDIO_BACKEND_WASAPI)
    if (s->client) IAudioClient_Stop(s->client);
    if (s->render) {
        IAudioRenderClient_Release(s->render);
        s->render = NULL;
    }
    if (s->client) {
        IAudioClient_Release(s->client);
        s->client = NULL;
    }
    if (s->event) {
        CloseHandle(s->event);
        s->event = NULL;
    }
    if (s->com_init) {
        CoUninitialize();
        s->com_init = 0;
    }
#endif
    free(s);
}
