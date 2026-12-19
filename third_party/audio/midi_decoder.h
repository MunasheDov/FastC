#ifndef FASTC_AUDIO_MIDI_DECODER_H
#define FASTC_AUDIO_MIDI_DECODER_H

#include "codecs_impl.h"
#include <stdio.h>

typedef struct MidiDecoder MidiDecoder;

/* Fast probe: parses MThd + MTrk chunks (SMF Type 0 & Type 1) for exact duration (including
 * tempo map FF 51 03 and ~0.8s release tail) and MIDI meta tags (FF 03 title, FF 02 copyright,
 * FF 01 comment, FF 04 instrument). Returns 1 on valid SMF. out_tags may be NULL. */
b32          midi_probe_fast(const u8 *buf, usize got, FILE *fp, u64 file_size,
                             f32 *out_duration_sec, u32 *out_sample_rate,
                             MediaCodecTags *out_tags);

MidiDecoder *midi_decoder_open(const char *path, f32 *out_duration_sec, u32 *out_sample_rate);
/* Open a MIDI decoder using an optional SF2/SF3 soundfont_path (NULL/"" = built-in OPL3 FM).
 * If soundfont_path fails to load, falls back cleanly to OPL3 FM (*out_used_sf2 = 0). */
MidiDecoder *midi_decoder_open_ex(const char *path, const char *soundfont_path,
                                  f32 *out_duration_sec, u32 *out_sample_rate,
                                  b32 *out_used_sf2);
b32          midi_decoder_seek_sec(MidiDecoder *dec, f32 pos_sec);
i32          midi_decoder_read_48k_stereo(MidiDecoder *dec, f32 *out_stereo, i32 out_frames);
f32          midi_decoder_position_sec(const MidiDecoder *dec);
void         midi_decoder_close(MidiDecoder *dec);

/* Fast RIFF/sfbk header check (12 bytes) without decoding sample data. */
b32          midi_soundfont_probe_valid(const char *path);
/* O(1) bounded SF2/SF3 INFO & pdta/phdr metadata probe (zero sample reading). */
b32          midi_soundfont_probe_info(const char *path, MediaSoundFontInfo *out);
/* Release any cached decoded SoundFont sample buffer (keeps non-MIDI RAM at zero). */
void         midi_soundfont_clear_cache(void);

#endif /* FASTC_AUDIO_MIDI_DECODER_H */
