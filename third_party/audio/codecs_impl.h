#ifndef FASTC_AUDIO_CODECS_IMPL_H
#define FASTC_AUDIO_CODECS_IMPL_H

#include "base.h"

/*
 * Zero-dependency audio codec wrapper (MP3, FLAC, WAV, OGG Vorbis, raw PCM).
 * Compiled once at -O2 in third_party/audio/codecs_impl.c so host/media.c stays
 * 100% libc-free and sub-second to rebuild.
 */

typedef struct MediaDecoder MediaDecoder;

enum {
    MEDIA_CODEC_TAG_STR_MAX   = 96,
    MEDIA_CODEC_TAG_GENRE_MAX = 48,
    MEDIA_CODEC_TAG_EXTRA_MAX = 256,
};

typedef struct {
    char artist[MEDIA_CODEC_TAG_STR_MAX];
    char album[MEDIA_CODEC_TAG_STR_MAX];
    char title[MEDIA_CODEC_TAG_STR_MAX];
    char genre[MEDIA_CODEC_TAG_GENRE_MAX];
    char extra_tags[MEDIA_CODEC_TAG_EXTRA_MAX]; /* packed lowercase key=value pairs separated by '\x1f' */
    u16  year;
} MediaCodecTags;

/* Probe duration and native sample rate without decoding the entire file (where possible).
 * fmt: MediaFormat (1=WAV, 2=MP3, 3=FLAC, 4=OGG, 5=PCM). Returns 1 on success. */
b32           media_codec_probe(const char *path, u8 fmt, f32 *out_duration_sec, u32 *out_sample_rate);

/* Complete in-memory MP3/FLAC/WAV/Vorbis input. No file fallback. */
void media_codec_tags_memory(u8 fmt, const u8 *data, usize size, MediaCodecTags *out);

/* Single-open fast header-only probe + 64KiB FNV-1a content hash + audio tag extraction
 * using a caller-owned >= 65536-byte scratch buffer. Handles WAV (LIST/INFO + id3),
 * FLAC (VORBIS_COMMENT), MP3 (ID3v2.2/2.3/2.4 + ID3v1), OGG (Vorbis comments), and PCM
 * in O(1) I/O without full-file scans or decoder allocations. out_tags may be NULL. */
b32           media_codec_probe_fast(const char *path, u8 fmt, u64 file_size,
                                     u8 *scratch_64k,
                                     f32 *out_duration_sec, u32 *out_sample_rate, u64 *out_hash,
                                     MediaCodecTags *out_tags);

/* Open a streaming decoder outputting resampled 48kHz interleaved float32 stereo. */
MediaDecoder *media_codec_open(const char *path, u8 fmt, f32 *out_duration_sec, u32 *out_sample_rate);
/* Extended open supporting optional MIDI SF2/SF3 soundfont_path (NULL/"" = OPL3 FM). */
MediaDecoder *media_codec_open_ex(const char *path, u8 fmt, const char *soundfont_path,
                                  f32 *out_duration_sec, u32 *out_sample_rate,
                                  b32 *out_used_sf2);
b32           media_codec_seek_sec(MediaDecoder *dec, f32 pos_sec);
/* Read up to out_frames of 48kHz stereo float32 samples into out_stereo. Returns frames read (0 = EOF). */
i32           media_codec_read_48k_stereo(MediaDecoder *dec, f32 *out_stereo, i32 out_frames);
f32           media_codec_position_sec(const MediaDecoder *dec);
void          media_codec_close(MediaDecoder *dec);

typedef struct {
    char bank_name[64]; /* INFO/INAM */
    char author[64];    /* INFO/IENG */
    char comment[128];  /* INFO/ICMT (single clean line, whitespace trimmed) */
    char copyright[64]; /* INFO/ICOP */
    u16  ver_major;     /* INFO/ifil major version */
    u16  ver_minor;     /* INFO/ifil minor version */
    u32  preset_count;  /* pdta/phdr size / 38 - 1 (O(1), zero sample reading) */
    b32  is_sf3;        /* 1 if .sf3 extension or ifil major >= 3 */
} MediaSoundFontInfo;

/* SoundFont header validation, O(1) INFO/pdta probe & cache release (keeps non-MIDI memory flat). */
b32           media_codec_probe_soundfont(const char *path);
b32           media_codec_probe_soundfont_info(const char *path, MediaSoundFontInfo *out);
void          media_codec_clear_soundfont_cache(void);

/* Fast prefix scan (stops at first audible block, capped at 60s) for instant head deadspace trim. */
b32           media_codec_find_lead_silence(const char *path, u8 fmt,
                                            f32 rms_thresh, f32 margin_sec, f32 min_silence_sec,
                                            f32 *out_auto_start);
/* Same prefix scan running directly on an already-open decoder (zero second file open / zero
 * double process spawn). Caller must seek the decoder after this call before playing. */
b32           media_codec_find_lead_silence_on(MediaDecoder *dec,
                                               f32 rms_thresh, f32 margin_sec, f32 min_silence_sec,
                                               f32 *out_auto_start);

/* Full native-rate single-pass analysis: Blick-style frequency-tinted Peak + RMS
 * audio strength envelopes [0..255], proportional silence-floor level, plus exact
 * leading/trailing deadspace auto-crop points. */
b32           media_codec_analyze(const char *path, u8 fmt,
                                  u8 *out_peak, u8 *out_rms, u8 *out_freq, i32 bin_count,
                                  f32 rms_thresh, f32 margin_sec, f32 min_silence_sec,
                                  u8 *out_thresh_u8, f32 *out_auto_start, f32 *out_auto_end);
/* Cancellable variant: aborts early and returns 0 when *cancel_gen != expected_gen. */
b32           media_codec_analyze_ex(const char *path, u8 fmt,
                                     u8 *out_peak, u8 *out_rms, u8 *out_freq, i32 bin_count,
                                     f32 rms_thresh, f32 margin_sec, f32 min_silence_sec,
                                     u8 *out_thresh_u8, f32 *out_auto_start, f32 *out_auto_end,
                                     const volatile u32 *cancel_gen, u32 expected_gen);
/* Same with optional MIDI SF2/SF3 soundfont_path. */
b32           media_codec_analyze_ex2(const char *path, u8 fmt, const char *soundfont_path,
                                      u8 *out_peak, u8 *out_rms, u8 *out_freq, i32 bin_count,
                                      f32 rms_thresh, f32 margin_sec, f32 min_silence_sec,
                                      u8 *out_thresh_u8, f32 *out_auto_start, f32 *out_auto_end,
                                      const volatile u32 *cancel_gen, u32 expected_gen);

#endif /* FASTC_AUDIO_CODECS_IMPL_H */
