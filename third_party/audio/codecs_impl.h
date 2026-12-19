#ifndef FASTC_AUDIO_CODECS_IMPL_H
#define FASTC_AUDIO_CODECS_IMPL_H

#include "base.h"

/*
 * Zero-dependency audio codec wrapper (MP3, FLAC, WAV, OGG Vorbis, raw PCM).
 * Compiled once at -O2 in third_party/audio/codecs_impl.c so host/media.c stays
 * 100% libc-free and sub-second to rebuild.
 */

typedef struct MediaDecoder MediaDecoder;

/* Probe duration and native sample rate without decoding the entire file (where possible).
 * fmt: MediaFormat (1=WAV, 2=MP3, 3=FLAC, 4=OGG, 5=PCM). Returns 1 on success. */
b32           media_codec_probe(const char *path, u8 fmt, f32 *out_duration_sec, u32 *out_sample_rate);

/* Single-open fast header-only probe + 64KiB FNV-1a content hash using a caller-owned
 * >= 65536-byte scratch buffer. Handles WAV, FLAC, MP3 (Xing/Info/VBRI/CBR), OGG, and PCM
 * in O(1) I/O without full-file scans or decoder allocations (falls back to media_codec_probe
 * only for exotic / tagless-VBR files). */
b32           media_codec_probe_fast(const char *path, u8 fmt, u64 file_size,
                                     u8 *scratch_64k,
                                     f32 *out_duration_sec, u32 *out_sample_rate, u64 *out_hash);

/* Open a streaming decoder outputting resampled 48kHz interleaved float32 stereo. */
MediaDecoder *media_codec_open(const char *path, u8 fmt, f32 *out_duration_sec, u32 *out_sample_rate);
b32           media_codec_seek_sec(MediaDecoder *dec, f32 pos_sec);
/* Read up to out_frames of 48kHz stereo float32 samples into out_stereo. Returns frames read (0 = EOF). */
i32           media_codec_read_48k_stereo(MediaDecoder *dec, f32 *out_stereo, i32 out_frames);
f32           media_codec_position_sec(const MediaDecoder *dec);
void          media_codec_close(MediaDecoder *dec);

/* Fast prefix scan (stops at first audible block, capped at 60s) for instant head deadspace trim. */
b32           media_codec_find_lead_silence(const char *path, u8 fmt,
                                            f32 rms_thresh, f32 margin_sec, f32 min_silence_sec,
                                            f32 *out_auto_start);

/* Full native-rate single-pass analysis: Blick-style frequency-tinted Peak + RMS
 * audio strength envelopes [0..255], proportional silence-floor level, plus exact
 * leading/trailing deadspace auto-crop points. */
b32           media_codec_analyze(const char *path, u8 fmt,
                                  u8 *out_peak, u8 *out_rms, u8 *out_freq, i32 bin_count,
                                  f32 rms_thresh, f32 margin_sec, f32 min_silence_sec,
                                  u8 *out_thresh_u8, f32 *out_auto_start, f32 *out_auto_end);

#endif /* FASTC_AUDIO_CODECS_IMPL_H */
