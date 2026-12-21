#pragma once
#include "base.h"
#include "os.h"

typedef struct {
    u8 *data;
    usize len;
    usize cap;
} MpBuf;

void mp_buf_free(MpBuf *b);
b32 mp_buf_reserve(MpBuf *b, usize need);
void mp_buf_put(MpBuf *b, const void *data, usize len);
void mp_buf_cstr(MpBuf *b, const char *s);
void mp_buf_u8(MpBuf *b, u8 v);
void mp_buf_u16_le(MpBuf *b, u16 v);
void mp_buf_u32_le(MpBuf *b, u32 v);
void mp_buf_u32_be(MpBuf *b, u32 v);
void mp_buf_u64_le(MpBuf *b, u64 v);
void mp_buf_u64_be(MpBuf *b, u64 v);
void mp_buf_f64_be(MpBuf *b, f64 v);
void mp_buf_id3v23(MpBuf *b, const char *fid, const void *payload, usize len);
void mp_buf_id3v24(MpBuf *b, const char *fid, const void *payload, usize len);

b32 mp_fx_write_pcm(const char *path, f64 dur_sec, f64 freq, u32 rate, f64 lead, f64 trail);
b32 mp_fx_write_wav(const char *path, f64 dur_sec, f64 freq);
b32 mp_fx_write_wav_padded(const char *path, f64 lead, f64 tone, f64 trail, f64 freq);
b32 mp_fx_write_tagged_wav(const char *path, f64 dur_sec, const char *const *pairs, i32 pair_count);
b32 mp_fx_write_tagged_mp3(const char *path, i32 version, const MpBuf *body);
b32 mp_fx_write_tagged_flac(const char *path, const char *const *comments, i32 count);
b32 mp_fx_write_test_midi(const char *path, const char *title);
b32 mp_fx_write_ogg_opus(const char *path, const char *artist, const char *mood,
                         i32 samples_48k, i32 big_art_bytes);
b32 mp_fx_write_mp4(const char *path, const char *artist, const char *title, b32 include_video);
b32 mp_fx_write_webm(const char *path, const char *artist, const char *title, b32 include_duration);
b32 mp_fx_write_minimal_sf2(const char *path, const char *bank_name, f64 freq_hz);
b32 mp_fx_write_tiny_8k_wav(const char *path);
b32 mp_fx_write_edge_padded_wav(const char *path);
