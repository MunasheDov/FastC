#include "pcm.h"
#include "os.h"

static b32 parse_u32_arg(const char *text, u32 *out) {
    if (!text || !text[0] || (usize)cstr_len(text) > 10) return 0;
    const char *end = NULL;
    u64 value = cstr_parse_u64_prefix(text, 10, &end);
    if (!end || end == text || *end || value > PCM_LIMIT) return 0;
    *out = (u32)value;
    return 1;
}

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
    for (i32 i = 0; i < 4; i++) {
        if (!parse_u32_arg(argv[i + 1], &args[i])) return 2;
    }
    const char *end = NULL;
    f64 hz = cstr_parse_f64_prefix(argv[5], &end);
    if (!end || end == argv[5] || *end) return 2;
    static u8 pcm[PCM_LIMIT * 4];
    if (!fixture_pcm(pcm, sizeof pcm, args[0], args[1], args[2], hz, args[3])) return 2;
    usize size = 4 * (args[0] + args[1] + args[2]);
    os_stdout_write((const char *)pcm, size);
    return 0;
}
