#pragma once
#include "base.h"

/* Stereo signed 16-bit little-endian. Caller owns all bytes. */
enum { PCM_LIMIT = 48000 * 10 };
static inline b32 fixture_pcm(u8 *dst, usize cap, u32 lead, u32 tone, u32 tail, f64 hz, u32 rate) {
    u64 frames = (u64)lead + tone + tail;
    if (!dst || !rate || frames > PCM_LIMIT || frames * 4 > cap || !(hz >= 0 && hz <= rate * 0.5)) return 0;
    for (u32 i = 0; i < PCM_LIMIT && i < frames; i++) {
        i32 v = 0;
        if (i >= lead && i - lead < tone) {
            f64 phase = 6.283185307179586 * hz * (i - lead) / rate;
            v = (i32)(9000 * __builtin_sin(phase));
        }
        dst[i * 4] = (u8)v;
        dst[i * 4 + 1] = (u8)((u16)v >> 8);
        dst[i * 4 + 2] = (u8)v;
        dst[i * 4 + 3] = (u8)((u16)v >> 8);
    }
    return 1;
}
