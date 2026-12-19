#ifndef FASTC_AUDIO_CONTAINER_CODECS_H
#define FASTC_AUDIO_CONTAINER_CODECS_H
#include "codecs_impl.h"
#include <stdio.h>

enum {
    CONTAINER_FMT_OPUS = 6,
    CONTAINER_FMT_MP4  = 7, /* .m4a and .mp4 audio track */
    CONTAINER_FMT_WEBM = 8, /* .webm, .weba, .mka audio track */
};

typedef struct ContainerDecoder ContainerDecoder;

/* Returns 1 if an Ogg stream's first page starts with "OpusHead". */
b32               container_ogg_is_opus(const u8 *buf, usize got);

/* Fast O(1)/bounded header probe + tag extraction (100% pure C, ZERO external libs needed!).
 * Works identically on Linux, Windows, FreeBSD, and Wine. out_tags may be NULL. */
b32               container_probe_fast(const char *path, u8 fmt, FILE *fp,
                                       const u8 *buf, usize got, u64 file_size,
                                       f32 *out_duration_sec, u32 *out_sample_rate,
                                       MediaCodecTags *out_tags);

ContainerDecoder *container_decoder_open(const char *path, u8 fmt,
                                         f32 *out_duration_sec, u32 *out_sample_rate);
b32               container_decoder_seek_sec(ContainerDecoder *dec, f32 pos_sec);
i32               container_decoder_read_48k_stereo(ContainerDecoder *dec,
                                                    f32 *out_stereo, i32 out_frames);
f32               container_decoder_position_sec(const ContainerDecoder *dec);
void              container_decoder_close(ContainerDecoder *dec);

#endif /* FASTC_AUDIO_CONTAINER_CODECS_H */
