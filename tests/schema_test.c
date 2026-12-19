#include "schema.h"

#include <stddef.h>

/* Real compiled AppState definitions from apps/ for exact C11 sizeof/offsetof checks */
#define AppState DemoAppState
#include "../apps/demo/app_state.h"
#undef AppState

#define AppState TetrisAppState
#include "../apps/tetris/app_state.h"
#undef AppState

#define AppState MusicAppState
#include "../apps/musicplayer/app_state.h"
#undef AppState

#define AppState ManagerAppState
#include "../apps/managerc/app_state.h"
#undef AppState

/* Tricky alignment + nested POD structs + large arrays */
typedef struct {
    u8  a;
    u64 b;
    u8  c;
} TestInner;

typedef struct {
    i32 scroll;
    u8  flags;
    f64 zoom;
    char title[40];
} TestPane;

typedef struct {
    u8       tag;
    TestInner inner;
    u8       pad_check;
    f64      big_val;
    TestPane panes[15];
    u8       board[640];
    char     url[1024];
    i32      big[512];
    u8       tail;
} TestComplex;

/* Migration test structs: v1 -> v2 -> v3 */
typedef struct {
    i32  score;
    i32  old_lives;
    f32  volume;
    char name[16];
    i32  items[4];
} TestMigV1;

typedef struct {
    i64  score;
    i32  lives;
    f64  volume;
    char name[8];
    i32  items[6];
    u32  added_field;
} TestMigV2;

typedef struct {
    u32  added_field;
    i64  score;
    i32  lives_doubled;
    f64  gain;
    char name[32];
    i32  items[3];
    b32  migrated_v3;
} TestMigV3;

static i32 g_tests_passed = 0;

static void check_fail(const char *expr, i32 line) {
    os_stderr_fmt("FAIL tests/schema_test.c:%d: %s\n", line, expr);
    os_exit_immediate(1);
}

#define CHECK(expr) do { \
    if (!(expr)) check_fail(#expr, __LINE__); \
} while (0)

static void verify_app_header(const char *path, usize c_sizeof, u32 min_fields) {
    usize len = 0;
    u8 *src = os_file_read_alloc(path, 256u * 1024u, &len);
    CHECK(src != NULL && len > 0);
    FcSchema s;
    char err[256];
    b32 ok = fc_schema_parse_c((const char *)src, len, NULL, &s, err, sizeof(err));
    if (!ok) {
        os_stderr_fmt("parse failed for %s: %s\n", path, err);
    }
    CHECK(ok);
    if ((usize)s.struct_size != c_sizeof) {
        os_stderr_fmt("size mismatch for %s: schema=%u c=%zu\n", path, s.struct_size, c_sizeof);
    }
    CHECK((usize)s.struct_size == c_sizeof);
    CHECK(s.field_count >= min_fields);
    fc_schema_free(&s);
    os_mem_free(src);
}

static void test_real_app_states(void) {
    verify_app_header("apps/demo/app_state.h", sizeof(DemoAppState), 2u);
    verify_app_header("apps/tetris/app_state.h", sizeof(TetrisAppState), 40u);
    verify_app_header("apps/musicplayer/app_state.h", sizeof(MusicAppState), 80u);
    verify_app_header("apps/managerc/app_state.h", sizeof(ManagerAppState), 100u);

    /* Spot-check exact offsets inside MusicAppState and ManagerAppState */
    usize len = 0;
    u8 *src = os_file_read_alloc("apps/musicplayer/app_state.h", 256u * 1024u, &len);
    CHECK(src != NULL);
    FcSchema s;
    char err[256];
    CHECK(fc_schema_parse_c((const char *)src, len, "AppState", &s, err, sizeof(err)));
    const FcField *f_split = fc_schema_find_field(&s, "split_ratio");
    CHECK(f_split && f_split->offset == (u32)offsetof(MusicAppState, split_ratio));
    const FcField *f_url = fc_schema_find_field(&s, "upd_url_buf");
    CHECK(f_url && f_url->offset == (u32)offsetof(MusicAppState, upd_url_buf) && f_url->count == 1024u);
    const FcField *f_cols = fc_schema_find_field(&s, "col_widths");
    CHECK(f_cols && f_cols->offset == (u32)offsetof(MusicAppState, col_widths) && f_cols->count == 10u);
    const FcField *f_sf = fc_schema_find_field(&s, "sf_modal_scroll");
    CHECK(f_sf && f_sf->offset == (u32)offsetof(MusicAppState, sf_modal_scroll));
    fc_schema_free(&s);
    os_mem_free(src);

    src = os_file_read_alloc("apps/managerc/app_state.h", 256u * 1024u, &len);
    CHECK(src != NULL);
    CHECK(fc_schema_parse_c((const char *)src, len, "AppState", &s, err, sizeof(err)));
    const FcField *f_rev = fc_schema_find_field(&s, "open_revision");
    CHECK(f_rev && f_rev->offset == (u32)offsetof(ManagerAppState, open_revision));
    const FcField *f_tab = fc_schema_find_field(&s, "tab_path_hash");
    CHECK(f_tab && f_tab->offset == (u32)offsetof(ManagerAppState, tab_path_hash) && f_tab->count == 24u);
    const FcField *f_cp = fc_schema_find_field(&s, "closed_tab_pane");
    CHECK(f_cp && f_cp->offset == (u32)offsetof(ManagerAppState, closed_tab_pane) && f_cp->count == 8u);
    fc_schema_free(&s);
    os_mem_free(src);

    g_tests_passed++;
}

static void test_complex_nested_alignment_and_large_arrays(void) {
    static const char *src =
        "#ifndef TEST_COMPLEX_H\n"
        "#define TEST_COMPLEX_H\n"
        "#pragma once\n"
        "#include \"ignored.h\"\n"
        "#define BOARD_W 20\n"
        "#define BOARD_H 32\n"
        "#define BOARD_CAP (BOARD_W * BOARD_H) /* 640 */\n"
        "#define URL_CAP (1 << 10) // 1024\n"
        "enum { PANE_BASE = 10, PANE_COUNT = PANE_BASE + 5, BIG_CAP = 512 };\n"
        "/* @schema_version(7) */\n"
        "typedef struct {\n"
        "    u8  a; /* inline comment */\n"
        "    u64 b;\n"
        "    u8  c;\n"
        "} TestInner;\n"
        "typedef struct {\n"
        "    i32  scroll;\n"
        "    u8   flags;\n"
        "    f64  zoom;\n"
        "    char title[40];\n"
        "} TestPane;\n"
        "typedef struct {\n"
        "    u8        tag;\n"
        "    TestInner inner;\n"
        "    u8        pad_check;\n"
        "    f64       big_val;\n"
        "    TestPane  panes[PANE_COUNT];\n"
        "    u8        board[BOARD_CAP];\n"
        "    char      url[URL_CAP];\n"
        "    i32       big[BIG_CAP];\n"
        "    u8        tail;\n"
        "} TestComplex;\n"
        "#endif\n";

    FcSchema s;
    char err[256];
    b32 ok = fc_schema_parse_c(src, (usize)cstr_len(src), NULL, &s, err, sizeof(err));
    if (!ok) os_stderr_fmt("complex parse err: %s\n", err);
    CHECK(ok);
    CHECK(s.schema_ver == 7u);
    CHECK(s.struct_size == (u32)sizeof(TestComplex));
    CHECK(s.struct_align == 8u);

    const FcField *f;
    f = fc_schema_find_field(&s, "tag");
    CHECK(f && f->offset == (u32)offsetof(TestComplex, tag));
    f = fc_schema_find_field(&s, "inner.a");
    CHECK(f && f->offset == (u32)offsetof(TestComplex, inner.a));
    f = fc_schema_find_field(&s, "inner.b");
    CHECK(f && f->offset == (u32)offsetof(TestComplex, inner.b));
    f = fc_schema_find_field(&s, "inner.c");
    CHECK(f && f->offset == (u32)offsetof(TestComplex, inner.c));
    f = fc_schema_find_field(&s, "pad_check");
    CHECK(f && f->offset == (u32)offsetof(TestComplex, pad_check));
    f = fc_schema_find_field(&s, "big_val");
    CHECK(f && f->offset == (u32)offsetof(TestComplex, big_val));
    f = fc_schema_find_field(&s, "panes[0].scroll");
    CHECK(f && f->offset == (u32)offsetof(TestComplex, panes[0].scroll));
    f = fc_schema_find_field(&s, "panes[14].zoom");
    CHECK(f && f->offset == (u32)offsetof(TestComplex, panes[14].zoom));
    f = fc_schema_find_field(&s, "panes[14].title");
    CHECK(f && f->offset == (u32)offsetof(TestComplex, panes[14].title) && f->count == 40u);
    f = fc_schema_find_field(&s, "board");
    CHECK(f && f->offset == (u32)offsetof(TestComplex, board) && f->count == 640u);
    f = fc_schema_find_field(&s, "url");
    CHECK(f && f->offset == (u32)offsetof(TestComplex, url) && f->count == 1024u);
    f = fc_schema_find_field(&s, "big");
    CHECK(f && f->offset == (u32)offsetof(TestComplex, big) && f->count == 512u);
    f = fc_schema_find_field(&s, "tail");
    CHECK(f && f->offset == (u32)offsetof(TestComplex, tail));

    /* Full wire pack + unpack round-trip with large arrays */
    TestComplex *a = (TestComplex *)os_mem_calloc(1, sizeof(TestComplex));
    TestComplex *b = (TestComplex *)os_mem_calloc(1, sizeof(TestComplex));
    CHECK(a && b);
    a->tag = 0x5Au;
    a->inner.a = 1u;
    a->inner.b = 0x0102030405060708ULL;
    a->inner.c = 250u;
    a->pad_check = 77u;
    a->big_val = 3.141592653589793;
    for (u32 i = 0; i < 15u; i++) {
        a->panes[i].scroll = (i32)(i * 100u + 7u);
        a->panes[i].flags = (u8)(i & 0xFFu);
        a->panes[i].zoom = 1.0 + (f64)i * 0.25;
        cstr_fmt(a->panes[i].title, sizeof(a->panes[i].title), "pane-%u", i);
    }
    for (u32 i = 0; i < 640u; i++) a->board[i] = (u8)((i * 37u) & 0xFFu);
    cstr_fmt(a->url, sizeof(a->url), "https://example.com/stream?id=42&token=abcdef");
    for (u32 i = 0; i < 512u; i++) a->big[i] = -1000 + (i32)i * 13;
    a->tail = 0xEEu;

    OutBuf blob;
    out_init(&blob, 4096);
    CHECK(fc_schema_pack(&s, a, sizeof(*a), &blob));
    CHECK(blob.len > FC_WIRE_HEADER_BYTES + 640u + 1024u + 2048u);

    /* Unloaded aux-plugin validation (dst_schema == NULL) */
    FcWireHeader hdr;
    CHECK(fc_schema_validate_blob((const u8 *)blob.data, blob.len, &hdr, err, sizeof(err)));
    CHECK(hdr.wire_ver == FC_WIRE_VER);
    CHECK(hdr.schema_ver == 7u);
    CHECK(hdr.schema_hash == s.schema_hash);
    CHECK(fc_schema_unpack(NULL, (const u8 *)blob.data, blob.len, NULL, 0, NULL, err, sizeof(err)));

    /* Full round-trip unpack */
    CHECK(fc_schema_unpack(&s, (const u8 *)blob.data, blob.len, b, sizeof(*b), NULL, err, sizeof(err)));
    CHECK(b->tag == a->tag);
    CHECK(b->inner.a == a->inner.a && b->inner.b == a->inner.b && b->inner.c == a->inner.c);
    CHECK(b->pad_check == a->pad_check && b->big_val == a->big_val && b->tail == a->tail);
    CHECK(b->panes[14].scroll == a->panes[14].scroll);
    CHECK(b->panes[14].zoom == a->panes[14].zoom);
    CHECK(cstr_eq(b->panes[14].title, a->panes[14].title));
    CHECK(MemoryMatch(b->board, a->board, sizeof(a->board)));
    CHECK(cstr_eq(b->url, a->url));
    CHECK(MemoryMatch(b->big, a->big, sizeof(a->big)));

    /* CRC32 bit-flip rejection */
    u8 *corrupt = (u8 *)os_mem_alloc(blob.len);
    CHECK(corrupt != NULL);
    MemoryCopy(corrupt, blob.data, blob.len);
    corrupt[blob.len - 1] ^= 0x01u;
    CHECK(!fc_schema_validate_blob(corrupt, blob.len, NULL, err, sizeof(err)));
    CHECK(cstr_find(err, "crc") != NULL);

    /* Bad magic rejection */
    MemoryCopy(corrupt, blob.data, blob.len);
    corrupt[0] = 'X';
    CHECK(!fc_schema_validate_blob(corrupt, blob.len, NULL, err, sizeof(err)));
    CHECK(cstr_find(err, "magic") != NULL);

    /* Truncation rejection */
    CHECK(!fc_schema_validate_blob((const u8 *)blob.data, 16, NULL, err, sizeof(err)));
    CHECK(!fc_schema_validate_blob((const u8 *)blob.data, blob.len - 5, NULL, err, sizeof(err)));

    /* Bad wire version rejection */
    MemoryCopy(corrupt, blob.data, blob.len);
    corrupt[4] = 99u;
    CHECK(!fc_schema_validate_blob(corrupt, blob.len, NULL, err, sizeof(err)));

    os_mem_free(corrupt);
    out_free(&blob);
    os_mem_free(a);
    os_mem_free(b);
    fc_schema_free(&s);

    g_tests_passed++;
}

static void test_parser_rejections_and_types(void) {
    static const struct {
        const char *code;
        const char *want_substr;
    } bad_cases[] = {
        { "typedef struct { i32 *p; } Bad;", "pointer" },
        { "typedef struct { union { i32 a; f32 b; } u; } Bad;", "union" },
        { "struct Node { i32 x; struct Node next; };", "recursive" },
        { "typedef struct { i32 a[0]; } Bad;", "array_size" },
        { "typedef struct { i32 a[-4]; } Bad;", "array_size" },
        { "typedef struct { i32 a[20000000]; } Bad;", "array_size" },
        { "typedef struct { UnknownType x; } Bad;", "bad_type" },
        { "typedef struct { i32 x; /* unterminated", "unterminated_comment" },
        { "typedef struct { } Empty;", "empty_struct" },
        { "typedef struct { i32 bits : 4; } Bf;", "bitfield" },
        { "typedef struct { unsigned long x; } Bad;", "ambiguous" },
        { "typedef struct { i32 a, b; } Bad;", "multi_decl" },
        { "typedef struct { i32 dup; i32 dup; } Bad;", "duplicate_field" },
        { "typedef struct { i32 (*fn)(i32); } Bad;", "pointer" },
    };

    for (usize i = 0; i < ArrayCount(bad_cases); i++) {
        FcSchema s;
        char err[256];
        b32 ok = fc_schema_parse_c(bad_cases[i].code, (usize)cstr_len(bad_cases[i].code),
                                   NULL, &s, err, sizeof(err));
        CHECK(!ok);
        if (cstr_find(err, bad_cases[i].want_substr) == NULL) {
            os_stderr_fmt("case %zu: expected '%s' in err '%s'\n", i, bad_cases[i].want_substr, err);
        }
        CHECK(cstr_find(err, bad_cases[i].want_substr) != NULL);
    }

    /* Legacy Marshal, Wellons, and standard C type aliases */
    static const char *aliases_src =
        "typedef struct {\n"
        "    uint8  a;\n"
        "    int16  b;\n"
        "    uint32 c;\n"
        "    int64  d;\n"
        "    real32 e;\n"
        "    real64 f;\n"
        "    byte   g;\n"
        "    bool   h;\n"
        "    _Bool  i;\n"
        "    unsigned short j;\n"
        "    signed char k;\n"
        "    unsigned long long l;\n"
        "} AliasStruct;\n";
    FcSchema as;
    char err[256];
    CHECK(fc_schema_parse_c(aliases_src, (usize)cstr_len(aliases_src), NULL, &as, err, sizeof(err)));
    CHECK(as.field_count == 12u);
    fc_schema_free(&as);

    g_tests_passed++;
}

static b32 mig_v1_to_v2(FcDoc *doc, void *ctx) {
    i32 *calls = (i32 *)ctx;
    (*calls)++;
    CHECK(fc_doc_rename(doc, "old_lives", "lives"));
    /* Set default added_field in v2 */
    return fc_doc_set_i64(doc, "added_field", FC_TYPE_U32, 99);
}

static b32 mig_v2_to_v3(FcDoc *doc, void *ctx) {
    i32 *calls = (i32 *)ctx;
    (*calls)++;
    i64 lives = 0;
    if (fc_doc_get_i64(doc, "lives", &lives)) {
        CHECK(fc_doc_set_i64(doc, "lives_doubled", FC_TYPE_I32, lives * 2));
    }
    CHECK(fc_doc_set_i64(doc, "migrated_v3", FC_TYPE_B32, 1));
    return 1;
}

static void test_tier123_migration_and_nan_guard(void) {
    static const char *src_v1 =
        "/* @schema_version(1) */\n"
        "typedef struct {\n"
        "    i32  score;\n"
        "    i32  old_lives;\n"
        "    f32  volume;\n"
        "    char name[16];\n"
        "    i32  items[4];\n"
        "} MigState;\n";
    static const char *src_v2 =
        "/* @schema_version(2) */\n"
        "typedef struct {\n"
        "    i64  score;\n"
        "    /* @rename_from(old_lives) */\n"
        "    i32  lives;\n"
        "    f64  volume;\n"
        "    char name[8];\n"
        "    i32  items[6];\n"
        "    u32  added_field;\n"
        "} MigState;\n";
    static const char *src_v3 =
        "/* @schema_version(3) */\n"
        "typedef struct {\n"
        "    u32  added_field;\n"
        "    i64  score;\n"
        "    i32  lives_doubled;\n"
        "    f64  gain; /* @rename_from(volume) */\n"
        "    char name[32];\n"
        "    i32  items[3];\n"
        "    b32  migrated_v3;\n"
        "} MigState;\n";

    FcSchema s1, s2, s3;
    char err[256];
    CHECK(fc_schema_parse_c(src_v1, (usize)cstr_len(src_v1), NULL, &s1, err, sizeof(err)));
    CHECK(fc_schema_parse_c(src_v2, (usize)cstr_len(src_v2), NULL, &s2, err, sizeof(err)));
    CHECK(fc_schema_parse_c(src_v3, (usize)cstr_len(src_v3), NULL, &s3, err, sizeof(err)));
    CHECK(s1.struct_size == (u32)sizeof(TestMigV1));
    CHECK(s2.struct_size == (u32)sizeof(TestMigV2));
    CHECK(s3.struct_size == (u32)sizeof(TestMigV3));

    TestMigV1 v1;
    MemoryZeroStruct(&v1);
    v1.score = 12345;
    v1.old_lives = 3;
    v1.volume = 0.75f;
    cstr_fmt(v1.name, sizeof(v1.name), "ABCDEFGHIJKL");
    v1.items[0] = 10;
    v1.items[1] = 20;
    v1.items[2] = 30;
    v1.items[3] = 40;

    /* Tier 1 + Tier 2 in-memory v1 -> v2 (NUL-safe char truncation 16->8, int widen, array grow) */
    TestMigV2 v2;
    CHECK(fc_schema_migrate_mem(&s1, &v1, sizeof(v1), &s2, &v2, sizeof(v2), NULL));
    CHECK(v2.score == 12345);
    CHECK(v2.lives == 3);
    CHECK(v2.volume > 0.74 && v2.volume < 0.76);
    CHECK(cstr_eq(v2.name, "ABCDEFG"));
    CHECK(v2.items[0] == 10 && v2.items[3] == 40 && v2.items[4] == 0 && v2.items[5] == 0);
    CHECK(v2.added_field == 0u);

    /* Wire pack v1 -> unpack v3 with Tier 2 aliases + Tier 3 hook chain v1->v2->v3 */
    OutBuf blob;
    out_init(&blob, 512);
    CHECK(fc_schema_pack(&s1, &v1, sizeof(v1), &blob));

    i32 hook_calls = 0;
    FcFieldAlias aliases[] = {
        { "old_lives", "lives" },
    };
    FcMigrateStep steps[] = {
        { 1u, 2u, mig_v1_to_v2, &hook_calls },
        { 2u, 3u, mig_v2_to_v3, &hook_calls },
    };
    FcMigrateOpts opts;
    MemoryZeroStruct(&opts);
    opts.aliases = aliases;
    opts.alias_count = 1u;
    opts.steps = steps;
    opts.step_count = 2u;

    /* Wait: old_lives should be renamed to lives in v2->v3 hook or alias; test explicit alias */
    TestMigV3 v3;
    CHECK(fc_schema_unpack(&s3, (const u8 *)blob.data, blob.len, &v3, sizeof(v3), &opts, err, sizeof(err)));
    CHECK(hook_calls == 2);
    CHECK(v3.score == 12345);
    CHECK(v3.lives_doubled == 6);
    CHECK(v3.added_field == 99u);
    CHECK(v3.gain > 0.74 && v3.gain < 0.76);
    CHECK(cstr_eq(v3.name, "ABCDEFGHIJKL"));
    CHECK(v3.items[0] == 10 && v3.items[2] == 30);
    CHECK(v3.migrated_v3 == 1);
    out_free(&blob);

    /* NaN guard: reject_non_finite_floats = 1 rejects NaN; 0 converts NaN cleanly to 0.0 */
    u32 nan_bits = 0x7FC00000u;
    MemoryCopy(&v1.volume, &nan_bits, 4);
    CHECK(fc_schema_has_non_finite(&s1, &v1, sizeof(v1)));

    FcMigrateOpts strict_opts;
    MemoryZeroStruct(&strict_opts);
    strict_opts.reject_non_finite_floats = 1;
    CHECK(!fc_schema_migrate_mem(&s1, &v1, sizeof(v1), &s2, &v2, sizeof(v2), &strict_opts));

    CHECK(fc_schema_migrate_mem(&s1, &v1, sizeof(v1), &s2, &v2, sizeof(v2), NULL));
    CHECK(v2.volume == 0.0);

    /* Also verify pack/unpack strict NaN rejection on exact fast path */
    out_init(&blob, 512);
    CHECK(fc_schema_pack(&s1, &v1, sizeof(v1), &blob));
    TestMigV1 v1_out;
    CHECK(!fc_schema_unpack(&s1, (const u8 *)blob.data, blob.len, &v1_out, sizeof(v1_out), &strict_opts, err, sizeof(err)));
    CHECK(cstr_find(err, "non_finite") != NULL);
    out_free(&blob);

    fc_schema_free(&s1);
    fc_schema_free(&s2);
    fc_schema_free(&s3);

    g_tests_passed++;
}

static void test_dump_diff_describe_offset(void) {
    static const char *src =
        "typedef struct {\n"
        "    i32  counter;\n"
        "    f32  ratio;\n"
        "    char label[16];\n"
        "    i32  arr[4];\n"
        "} InspectState;\n";
    typedef struct {
        i32  counter;
        f32  ratio;
        char label[16];
        i32  arr[4];
    } InspectState;

    FcSchema s;
    char err[256];
    CHECK(fc_schema_parse_c(src, (usize)cstr_len(src), NULL, &s, err, sizeof(err)));

    InspectState a;
    InspectState b;
    MemoryZeroStruct(&a);
    MemoryZeroStruct(&b);
    a.counter = 10;
    a.ratio = 1.5f;
    cstr_fmt(a.label, sizeof(a.label), "alpha");
    a.arr[2] = 7;

    b = a;
    b.counter = 25;
    b.arr[2] = 42;
    cstr_fmt(b.label, sizeof(b.label), "beta");

    OutBuf out;
    out_init(&out, 512);
    fc_schema_dump(&s, &a, sizeof(a), NULL, &out);
    CHECK(cstr_find(out.data, "counter = 10") != NULL);
    CHECK(cstr_find(out.data, "label = \"alpha\"") != NULL);
    CHECK(cstr_find(out.data, "arr[4] = [0, 0, 7, 0]") != NULL);
    out_free(&out);

    out_init(&out, 512);
    fc_schema_dump(&s, &a, sizeof(a), "ratio", &out);
    CHECK(cstr_find(out.data, "ratio = 1.5") != NULL);
    CHECK(cstr_find(out.data, "counter") == NULL);
    out_free(&out);

    out_init(&out, 512);
    fc_schema_diff(&s, &a, &b, sizeof(b), &out);
    CHECK(cstr_find(out.data, "counter: 10 -> 25") != NULL);
    CHECK(cstr_find(out.data, "label: \"alpha\" -> \"beta\"") != NULL);
    CHECK(cstr_find(out.data, "arr[2]: 7 -> 42") != NULL);
    CHECK(cstr_find(out.data, "ratio") == NULL);
    out_free(&out);

    char name[64];
    usize foff = 0;
    usize fsz = 0;
    CHECK(fc_schema_describe_offset(&s, offsetof(InspectState, arr) + 8, name, sizeof(name), &foff, &fsz));
    CHECK(cstr_eq(name, "arr"));
    CHECK(foff == offsetof(InspectState, arr));
    CHECK(fsz == 16u);
    CHECK(!fc_schema_describe_offset(&s, sizeof(InspectState) + 4, name, sizeof(name), &foff, &fsz));

    fc_schema_free(&s);
    g_tests_passed++;
}

static void test_ini_roundtrip_unknown_preservation_and_backup(void) {
    static const char *src_v2 =
        "/* @schema_version(2) */\n"
        "typedef struct {\n"
        "    i32  volume;\n"
        "    f64  scale;\n"
        "    char theme[32];\n"
        "    i32  cols[3];\n"
        "} IniState;\n";
    typedef struct {
        i32  volume;
        f64  scale;
        char theme[32];
        i32  cols[3];
    } IniState;

    FcSchema s;
    char err[256];
    CHECK(fc_schema_parse_c(src_v2, (usize)cstr_len(src_v2), NULL, &s, err, sizeof(err)));

    IniState st;
    MemoryZeroStruct(&st);
    st.volume = 80;
    st.scale = 1.25e-6;
    cstr_fmt(st.theme, sizeof(st.theme), "gruvbox dark");
    st.cols[0] = 10;
    st.cols[1] = 20;
    st.cols[2] = 30;

    const char *existing =
        "# fc_schema=IniState v3\n"
        "volume = 50\n"
        "future_flag = enabled\n"
        "future_ratio = 2.75\n";

    OutBuf ini;
    out_init(&ini, 512);
    CHECK(fc_schema_save_ini(&s, &st, sizeof(st), existing, &ini));
    CHECK(cstr_find(ini.data, "# fc_schema=IniState v2") != NULL);
    CHECK(cstr_find(ini.data, "future_flag = enabled") != NULL);
    CHECK(cstr_find(ini.data, "future_ratio = 2.75") != NULL);

    IniState loaded;
    MemoryZeroStruct(&loaded);
    u32 loaded_ver = 0u;
    CHECK(fc_schema_load_ini(&s, ini.data, ini.len, &loaded, sizeof(loaded), &loaded_ver, NULL));
    CHECK(loaded_ver == 2u);
    CHECK(loaded.volume == 80);
    CHECK(loaded.scale > 1.24e-6 && loaded.scale < 1.26e-6);
    CHECK(cstr_eq(loaded.theme, "gruvbox dark"));
    CHECK(loaded.cols[0] == 10 && loaded.cols[1] == 20 && loaded.cols[2] == 30);

    /* Versioned backup test */
    const char *tmp_path = "/tmp/fastc_schema_test_cfg.ini";
    const char *bak_path = "/tmp/fastc_schema_test_cfg.ini.v2.bak";
    os_file_remove(tmp_path);
    os_file_remove(bak_path);
    CHECK(os_file_write_atomic(tmp_path, ini.data, ini.len));
    CHECK(fc_schema_backup_versioned(tmp_path, 2u));
    CHECK(os_file_exists(bak_path));

    /* Calling again preserves original backup (does not overwrite) */
    const char *new_txt = "# modified\n";
    CHECK(os_file_write_atomic(tmp_path, new_txt, (usize)cstr_len(new_txt)));
    CHECK(fc_schema_backup_versioned(tmp_path, 2u));
    usize bak_len = 0;
    u8 *bak_data = os_file_read_alloc(bak_path, 65536u, &bak_len);
    CHECK(bak_data != NULL && bak_len == ini.len);
    CHECK(MemoryMatch(bak_data, ini.data, ini.len));
    os_mem_free(bak_data);

    os_file_remove(tmp_path);
    os_file_remove(bak_path);
    out_free(&ini);
    fc_schema_free(&s);

    g_tests_passed++;
}

static void test_clamping_inline_struct_multidim_and_extreme_ini(void) {
    /* Inline anonymous struct + multi-dim array */
    static const char *inline_src =
        "typedef struct {\n"
        "    u8 tag;\n"
        "    struct {\n"
        "        u8  x;\n"
        "        u64 y;\n"
        "    } pos;\n"
        "    u8 grid[4][8];\n"
        "} InlineState;\n";
    typedef struct {
        u8 tag;
        struct {
            u8  x;
            u64 y;
        } pos;
        u8 grid[4][8];
    } InlineState;

    FcSchema is;
    char err[256];
    CHECK(fc_schema_parse_c(inline_src, (usize)cstr_len(inline_src), NULL, &is, err, sizeof(err)));
    CHECK(is.struct_size == (u32)sizeof(InlineState));
    const FcField *fx = fc_schema_find_field(&is, "pos.x");
    const FcField *fy = fc_schema_find_field(&is, "pos.y");
    const FcField *fg = fc_schema_find_field(&is, "grid");
    CHECK(fx && fx->offset == (u32)offsetof(InlineState, pos.x));
    CHECK(fy && fy->offset == (u32)offsetof(InlineState, pos.y));
    CHECK(fg && fg->offset == (u32)offsetof(InlineState, grid) && fg->count == 32u);
    fc_schema_free(&is);

    /* Numeric clamping: negative -> u8 (0), >255 -> u8 (255), +/-Inf -> i32 min/max */
    static const char *clamp_src_a =
        "typedef struct { i32 neg; i32 hi; f64 pinf; f64 ninf; } ClampA;\n";
    static const char *clamp_src_b =
        "typedef struct { u8 neg; u8 hi; i32 pinf; i32 ninf; } ClampB;\n";
    typedef struct { i32 neg; i32 hi; f64 pinf; f64 ninf; } ClampA;
    typedef struct { u8 neg; u8 hi; i32 pinf; i32 ninf; } ClampB;
    FcSchema ca;
    FcSchema cb;
    CHECK(fc_schema_parse_c(clamp_src_a, (usize)cstr_len(clamp_src_a), NULL, &ca, err, sizeof(err)));
    CHECK(fc_schema_parse_c(clamp_src_b, (usize)cstr_len(clamp_src_b), NULL, &cb, err, sizeof(err)));
    ClampA sa;
    sa.neg = -50;
    sa.hi = 1000;
    u64 pinf_bits = 0x7FF0000000000000ULL;
    u64 ninf_bits = 0xFFF0000000000000ULL;
    MemoryCopy(&sa.pinf, &pinf_bits, 8);
    MemoryCopy(&sa.ninf, &ninf_bits, 8);
    ClampB sb;
    CHECK(fc_schema_migrate_mem(&ca, &sa, sizeof(sa), &cb, &sb, sizeof(sb), NULL));
    CHECK(sb.neg == 0u);
    CHECK(sb.hi == 255u);
    CHECK(sb.pinf == 2147483647);
    CHECK(sb.ninf == (-2147483647 - 1));
    fc_schema_free(&ca);
    fc_schema_free(&cb);

    /* Extreme f64 INI round-trip + @rename_from upgrade + default preservation */
    static const char *ini_v2_src =
        "/* @schema_version(2) */\n"
        "typedef struct {\n"
        "    f64 huge_val;\n"
        "    f64 tiny_val;\n"
        "    /* @rename_from(old_mode) */\n"
        "    i32 mode;\n"
        "    i32 kept_default;\n"
        "} ExtIni;\n";
    typedef struct {
        f64 huge_val;
        f64 tiny_val;
        i32 mode;
        i32 kept_default;
    } ExtIni;
    FcSchema es;
    CHECK(fc_schema_parse_c(ini_v2_src, (usize)cstr_len(ini_v2_src), NULL, &es, err, sizeof(err)));

    ExtIni orig;
    orig.huge_val = 1.25e20;
    orig.tiny_val = -3.5e-20;
    orig.mode = 5;
    orig.kept_default = 777;
    OutBuf saved;
    out_init(&saved, 256);
    CHECK(fc_schema_save_ini(&es, &orig, sizeof(orig), NULL, &saved));
    ExtIni got;
    MemoryZeroStruct(&got);
    CHECK(fc_schema_load_ini(&es, saved.data, saved.len, &got, sizeof(got), NULL, NULL));
    CHECK(got.huge_val > 1.249e20 && got.huge_val < 1.251e20);
    CHECK(got.tiny_val < -3.499e-20 && got.tiny_val > -3.501e-20);
    CHECK(got.mode == 5);
    out_free(&saved);

    const char *v1_ini = "# fc_schema=ExtIni v1\nold_mode = 12\n";
    ExtIni upg;
    MemoryZeroStruct(&upg);
    upg.kept_default = 4242;
    u32 lver = 0u;
    CHECK(fc_schema_load_ini(&es, v1_ini, (usize)cstr_len(v1_ini), &upg, sizeof(upg), &lver, NULL));
    CHECK(lver == 1u);
    CHECK(upg.mode == 12);
    CHECK(upg.kept_default == 4242);

    fc_schema_free(&es);
    g_tests_passed++;
}

int main(void) {
    test_real_app_states();
    test_complex_nested_alignment_and_large_arrays();
    test_parser_rejections_and_types();
    test_tier123_migration_and_nan_guard();
    test_dump_diff_describe_offset();
    test_ini_roundtrip_unknown_preservation_and_backup();
    test_clamping_inline_struct_multidim_and_extreme_ini();
    os_stdout_fmt("schema_test: ALL %d test groups passed!\n", g_tests_passed);
    return 0;
}
