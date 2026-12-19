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
b32          midi_decoder_seek_sec(MidiDecoder *dec, f32 pos_sec);
i32          midi_decoder_read_48k_stereo(MidiDecoder *dec, f32 *out_stereo, i32 out_frames);
f32          midi_decoder_position_sec(const MidiDecoder *dec);
void         midi_decoder_close(MidiDecoder *dec);

#endif /* FASTC_AUDIO_MIDI_DECODER_H */
