#include "media_internal.h"

/* Immutable metadata, fresh caller-owned results for every operation. */
static const TrackItem tracks[] = {
    {.name="t1_starlight.mp3", .artist="Alice Composer", .title="Starlight", .album="Midnight Echoes", .year=2023, .genre="Rock", .extra_tags="mood=Chill\037composer=Johann Bach"},
    {.name="t2_sunrise.mp3", .artist="Bob Artist", .title="Sunrise", .album="Dawn", .year=2021, .genre="Ambient", .extra_tags="mood=Focus"},
    {.name="t3_sakamoto.flac", .artist="坂本龍一", .title="Merry", .album="Thousand Knives", .year=1978, .genre="Electronic", .extra_tags="mood=Chill\037label=Alfa"},
    {.name="t4_warm.wav", .artist="Charlie Wave", .title="Warm Tape", .album="Studio Sessions", .genre="Jazz", .year=2019},
    {.name="t5_untagged.wav"},
};

typedef struct {
    const char *query;
    const char *order; /* one-based track IDs */
    u32 column;
    b32 desc;
} Case;

static const Case cases[] = {
    {"author:alice", "1", MEDIA_SORT_ARTIST, 0},
    {"genre:rock", "1", MEDIA_SORT_ARTIST, 0},
    {"year:2020-2024", "12", MEDIA_SORT_ARTIST, 0},
    {"mood:chill", "13", MEDIA_SORT_ARTIST, 0},
    {"坂本龍一", "3", MEDIA_SORT_ARTIST, 0},
    {"missing:artist", "5", MEDIA_SORT_ARTIST, 0},
    {"-artist:bob mood:chill", "13", MEDIA_SORT_ARTIST, 0},
    {"-artist:alice mood:chill", "3", MEDIA_SORT_ARTIST, 0},
    {"strl", "1", MEDIA_SORT_ARTIST, 0},
    {"author:alc", "1", MEDIA_SORT_ARTIST, 0},
    {"skmt", "3", MEDIA_SORT_ARTIST, 0},
    {"album:\"Midnight Echoes\"", "1", MEDIA_SORT_ARTIST, 0},
    {"year:2050", "", MEDIA_SORT_ARTIST, 0},
    {"", "12435", MEDIA_SORT_ARTIST, 0},
    {"", "34215", MEDIA_SORT_ARTIST, 1},
    {"", "34215", MEDIA_SORT_YEAR, 0},
    {"", "12435", MEDIA_SORT_YEAR, 1},
    {"", "13245", MEDIA_SORT_CUSTOM, 0},
};

int main(int argc, char **argv) {
    enum { N = sizeof(tracks) / sizeof(tracks[0]), CASES = sizeof(cases) / sizeof(cases[0]) };
    i32 runs = argc == 2 && cstr_eq(argv[1], "--bench") ? 10000 : 1;
    u64 begin = os_now_ns();
    for (i32 run = 0; run < runs; run++) {
        for (i32 i = 0; i < CASES; i++) {
            const Case *c = &cases[(i + run) % CASES];
            MediaLibraryQuery lib = {tracks, N, c->column, c->desc, "mood"};
            u32 ids[N] = {0};
            u32 count = media_library_query(&lib, c->query, ids, N);
            char actual[N + 1] = {0};
            if (count > N) return 1;
            for (u32 j = 0; j < count; j++) actual[j] = (char)('1' + ids[j]);
            if (!cstr_eq(actual, c->order)) {
                os_stderr_fmt("filter=%s col=%u desc=%d expected=%s actual=%s\n", c->query, c->column, c->desc, c->order, actual);
                return 1;
            }
        }
    }
    os_stderr_fmt("library: cases=%d runs=%d ns_per_matrix=%llu\n", CASES, runs, (os_now_ns() - begin) / (u64)runs);
    return 0;
}
