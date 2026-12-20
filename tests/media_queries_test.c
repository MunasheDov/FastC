#include "media.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)

int main(void) {
    static MediaView v = {
        .music_dir = "music/",
        .sf_count = 7,
        .sf_entries = {
            {.path = "Bass"},
            {.author = "bass"},
            {.bank_name = "bass"},
            {.name = "Bass One"},
            {.name = "BASS Two"},
            {.name = "Brass"},
            {.name = "Piano"},
        },
    };
    i32 idx[MEDIA_SF_MAX];
    CHECK(media_rank_soundfonts(&v, "bass", idx) == 6);
    CHECK(idx[0] == 3 && idx[1] == 4 && idx[2] == 2);
    CHECK(idx[3] == 1 && idx[4] == 0 && idx[5] == 5);
    CHECK(media_rank_soundfonts(&v, "two bass", idx) == 1 && idx[0] == 4);
    v.sf_count = MEDIA_SF_MAX + 1;
    CHECK(media_rank_soundfonts(&v, "", idx) == MEDIA_SF_MAX);
    for (i32 i = 0; i < MEDIA_SF_MAX; ++i) CHECK(idx[i] == i);

    char buf[16];
    CHECK(media_lookup_extra_tag("bad\x1fKey=ab=c\x1fkey=z", "KEY", buf, 4));
    CHECK(buf[0] == 'a' && buf[1] == 'b' && buf[2] == '=' && !buf[3]);
    CHECK(!media_lookup_extra_tag("key=\x1fkey=z", "key", buf, sizeof(buf)) && !buf[0]);
    CHECK(media_lookup_extra_tag("key=x", "key", NULL, 0));
    MediaRow row = {.duration_sec = 20, .crop_start_sec = 5, .relpath = "x"};
    CHECK(!media_row_has_tags(&row) && media_row_effective_dur(&row) == 20);
    row.year = 2000;
    row.has_crop = 1;
    CHECK(media_row_has_tags(&row) && media_row_effective_dur(&row) == 15);
    row.crop_end_sec = 12;
    CHECK(media_row_effective_dur(&row) == 7);
    media_format_expected_path(&v, &row, buf, sizeof(buf));
    CHECK(buf[5] == '/' && buf[6] == 'x' && !buf[7]);
    return 0;
}
