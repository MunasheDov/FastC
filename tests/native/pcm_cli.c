#include "pcm.h"
#include <stdio.h>
#include <stdlib.h>

static b32 self_test(void) {
    u8 out[24];
    const u8 expected[] = {0, 0, 0, 0, 0, 0, 0, 0, 40, 35, 40, 35,
                           0, 0, 0, 0, 216, 220, 216, 220, 0, 0, 0, 0};
    if (!fixture_pcm(out, sizeof out, 1, 4, 1, 12000, 48000)) return 0;
    for (u32 i = 0; i < sizeof out; i++) {
        if (out[i] != expected[i]) return 0;
    }
    return !fixture_pcm(out, 3, 0, 1, 0, 1, 48000) &&
           !fixture_pcm(out, sizeof out, ~0u, 1, 0, 1, 48000) &&
           !fixture_pcm(out, sizeof out, 0, 1, 0, 1, 0);
}

int main(int argc, char **argv) {
    if (argc == 1) return !self_test();
    if (argc != 6) return 2;
    u32 args[4];
    char *end;
    for (i32 i = 0; i < 4; i++) {
        u64 value = strtoul(argv[i + 1], &end, 10);
        if (value > PCM_LIMIT || end == argv[i + 1] || *end) return 2;
        args[i] = (u32)value;
    }
    f64 hz = strtod(argv[5], &end);
    if (end == argv[5] || *end) return 2;
    static u8 pcm[PCM_LIMIT * 4];
    if (!fixture_pcm(pcm, sizeof pcm, args[0], args[1], args[2], hz, args[3])) return 2;
    usize size = 4 * (args[0] + args[1] + args[2]);
    return fwrite(pcm, 1, size, stdout) != size || fflush(stdout) != 0;
}
