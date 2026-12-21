#include "media_internal.h"

/* Small byte-exact containers, not files or mocked parser results. */
static const u8 mp3[] = "ID3\003\0\0\0\0\0\036"
    "TCON\0\0\0\005\0\0\0(17)"
    "TYER\0\0\0\005\0\0\0" "2023";
static const u8 modern[] = "ID3\004\0\0\0\0\0\025TDRC\0\0\0\013\0\0\0032021-06-15";
static const u8 flac[] = "fLaC\204\0\0\055\0\0\0\0\002\0\0\0"
    "\023\0\0\0ARTIST=坂本龍一\012\0\0\0MOOD=Chill";
static const u8 wav[] = "RIFF\030\0\0\0WAVELIST\020\0\0\0INFOIGNR\004\0\0\0Jazz";
/* One Ogg page with one 42-byte Vorbis comment packet, vendor "FixtureVendor". */
static const u8 ogg[] =
    "OggS\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000"
    "\000\000\000\000\000\000\001"
    "\052\003vorbis\015\000\000\000FixtureVendor\001\000\000\000"
    "\012\000\000\000ARTIST=Bob";
_Static_assert(sizeof ogg - 1 == 70, "ogg fixture length");

#define REQUIRE(expr) do { if (!(expr)) { os_stderr_fmt("metadata:%d %s\n", __LINE__, #expr); return 1; } } while (0)

static i32 check_prefixes(u8 fmt, const u8 *data, usize size) {
    MediaCodecTags tags;
    for (usize n = 0; n < size; n++) {
        media_codec_tags_memory(fmt, data, n, &tags);
        if (tags.artist[0] || tags.title[0] || tags.extra_tags[0]) {
            os_stderr_fmt("metadata: prefix %u leaked tags\n", (u32)n);
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    i32 runs = argc == 2 && cstr_eq(argv[1], "--bench") ? 10000 : 1;
    u8 v1[128];
    MemoryZero(v1, sizeof v1);
    MemoryCopy(v1, "TAG", 3);
    MemoryCopy(v1 + 3, "Memory Title", 12);
    MemoryCopy(v1 + 33, "Memory Artist", 13);
    MemoryCopy(v1 + 63, "Memory Album", 12);
    MemoryCopy(v1 + 93, "2024", 4);
    v1[127] = 17;
    u64 start = os_now_ns();
    MediaCodecTags tags;
    for (i32 i = 0; i < runs; i++) {
        media_codec_tags_memory(MEDIA_FMT_MP3, mp3, sizeof mp3 - 1, &tags);
        REQUIRE(tags.year == 2023 && cstr_eq(tags.genre, "Rock"));
        media_codec_tags_memory(MEDIA_FMT_MP3, modern, sizeof modern - 1, &tags);
        REQUIRE(tags.year == 2021 && !tags.genre[0]);
        media_codec_tags_memory(MEDIA_FMT_MP3, v1, sizeof v1, &tags);
        REQUIRE(cstr_eq(tags.title, "Memory Title") && cstr_eq(tags.artist, "Memory Artist") &&
                tags.year == 2024 && cstr_eq(tags.genre, "Rock"));
        media_codec_tags_memory(MEDIA_FMT_FLAC, flac, sizeof flac - 1, &tags);
        REQUIRE(cstr_eq(tags.artist, "坂本龍一") && cstr_eq(tags.extra_tags, "mood=Chill"));
        media_codec_tags_memory(MEDIA_FMT_OGG, ogg, sizeof ogg - 1, &tags);
        REQUIRE(cstr_eq(tags.artist, "Bob") && !tags.title[0]);
        media_codec_tags_memory(MEDIA_FMT_WAV, wav, sizeof wav - 1, &tags);
        REQUIRE(cstr_eq(tags.genre, "Jazz") && !tags.artist[0]);
        REQUIRE(!check_prefixes(MEDIA_FMT_FLAC, flac, sizeof flac - 1));
        REQUIRE(!check_prefixes(MEDIA_FMT_OGG, ogg, sizeof ogg - 1));
        tags.year = 99;
        media_codec_tags_memory(MEDIA_FMT_MP3, NULL, 0, &tags);
        REQUIRE(tags.year == 0 && !tags.artist[0] && !tags.title[0]);
        media_codec_tags_memory(MEDIA_FMT_MP3, mp3, sizeof mp3 - 1, NULL);
    }
    os_stderr_fmt("metadata: ns_per_matrix=%llu\n", (os_now_ns() - start) / (u64)runs);
    return 0;
}
