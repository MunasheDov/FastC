#include "base.h"
#include "os.h"
#include "fs_index.h"
#include "line_count.h"
#include "treemap_format.h"
#include "file_ops.h"
#include "preview.h"
#include "image_decode.h"
#include "binary_info.h"

#define CHECK(cond) do { if (!(cond)) { os_stderr_fmt("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static const u8 g_png[] = {
    137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82,
    0, 0, 0, 2, 0, 0, 0, 2, 8, 6, 0, 0, 0, 114, 182, 13,
    36, 0, 0, 0, 18, 73, 68, 65, 84, 120, 156, 99, 248, 207, 192, 240,
    31, 12, 129, 52, 24, 0, 0, 73, 200, 9, 247, 249, 171, 182, 13, 0,
    0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130
};

static u8 g_elf[128];
static u32 g_line_counts[TM_INDEX_MAX_NODES];
static TmLensNode g_lens_nodes[TM_INDEX_MAX_NODES];

static void make_elf(void) {
    MemoryZero(g_elf, sizeof(g_elf));
    g_elf[0] = 0x7f;
    g_elf[1] = 'E';
    g_elf[2] = 'L';
    g_elf[3] = 'F';
    g_elf[4] = 2;
    g_elf[5] = 1;
    g_elf[16] = 2;
    g_elf[18] = 62;
    g_elf[24] = 0x00;
    g_elf[25] = 0x10;
    g_elf[26] = 0x40;
    g_elf[32] = 64;
    g_elf[54] = 56;
    g_elf[56] = 1;
    g_elf[58] = 64;
}

static i32 wait_scan(void) {
    const FileIndexAPI *idx = fs_index_api();
    u64 gen = 0;
    for (i32 spin = 0; spin < 400; ++spin) {
        const FileIndexSnapshot *snap = idx->acquire();
        i32 ready = 0;
        if (snap) {
            ready = (snap->flags & TM_INDEX_FLAG_COMPLETE) &&
                    !(snap->flags & TM_INDEX_FLAG_SCANNING) && snap->node_count > 1;
            gen = snap->generation;
            idx->release(snap);
        }
        if (ready) return 1;
        idx->wait_generation(gen, 10);
    }
    return 0;
}

static i32 wait_op(u64 id, FileOpStatus *out) {
    for (i32 spin = 0; spin < 1000; ++spin) {
        if (file_ops_api()->status(id, out)) {
            if (out->state == TM_FILEOP_STATE_DONE || out->state == TM_FILEOP_STATE_FAILED) return 1;
        }
        os_sleep_ms(2);
    }
    return 0;
}

static i32 git_run(const char *dir, const char *const *args) {
    const char *argv[16];
    i32 n = 0;
    argv[n++] = "git";
    argv[n++] = "-C";
    argv[n++] = dir;
    for (i32 i = 0; args && args[i] && n < 15; ++i) argv[n++] = args[i];
    argv[n] = NULL;
    u8 *buf = NULL;
    usize len = 0;
    i32 code = -1;
    if (!os_exec_capture(NULL, argv, NULL, 5000, 65536, &buf, &len, &code)) {
        os_mem_free(buf);
        return -1;
    }
    os_mem_free(buf);
    return code;
}

static u64 submit_op(i32 kind, const char *src, const char *dst) {
    FileOpRequest req;
    MemoryZeroStruct(&req);
    req.kind = kind;
    if (src) cstr_fmt(req.src, sizeof(req.src), "%s", src);
    if (dst) cstr_fmt(req.dst, sizeof(req.dst), "%s", dst);
    return file_ops_api()->submit(&req);
}

static i32 wait_preview_ready(const PreviewAPI *pv, const char *path, u32 *out_kind) {
    for (i32 spin = 0; spin < 1000; ++spin) {
        const PreviewSnapshot *snap = pv->acquire();
        if (snap) {
            u32 state = snap->state;
            i32 ready = state == TM_PREVIEW_STATE_READY && cstr_eq(snap->path, path);
            if (ready && out_kind) *out_kind = snap->kind;
            pv->release(snap);
            if (ready) return 1;
            if (state == TM_PREVIEW_STATE_ERROR) return 0;
        }
        os_sleep_ms(3);
    }
    return 0;
}

int main(void) {
    /* Size formatting: exact hundredths and high units for huge pseudo-files. */
    {
        char fsz[32];
        treemap_fmt_size(0, fsz, sizeof(fsz));
        CHECK(cstr_eq(fsz, "0 B"));
        treemap_fmt_size(1024ULL, fsz, sizeof(fsz));
        CHECK(cstr_eq(fsz, "1.0 KB"));
        treemap_fmt_size(1024ULL * 1024ULL, fsz, sizeof(fsz));
        CHECK(cstr_eq(fsz, "1.00 MB"));
        treemap_fmt_size(1610612736ULL, fsz, sizeof(fsz));
        CHECK(cstr_eq(fsz, "1.50 GB"));
        treemap_fmt_size(140737471590400ULL, fsz, sizeof(fsz));
        CHECK(cstr_eq(fsz, "128.00 TB"));
        treemap_fmt_size(0xffffffffffffffffULL, fsz, sizeof(fsz));
        CHECK(cstr_eq(fsz, "16.00 EB"));
    }

    char root[OS_PATH_MAX];
    if (!os_temp_dir_create("tm-svc-test", root, sizeof(root))) {
        os_stderr_fmt("FAIL cannot create temp dir\n");
        return 1;
    }
    char sub[OS_PATH_MAX];
    char path[OS_PATH_MAX];
    cstr_fmt(sub, sizeof(sub), "%s/sub", root);
    CHECK(os_dir_ensure(sub) != 0);
    cstr_fmt(path, sizeof(path), "%s/a.txt", root);
    CHECK(os_file_write_all(path, "hello world\nsecond line\n", 24));
    cstr_fmt(path, sizeof(path), "%s/sub/blob.bin", root);
    u8 zeros[4096];
    MemoryZero(zeros, sizeof(zeros));
    CHECK(os_file_write_all(path, zeros, sizeof(zeros)));
    cstr_fmt(path, sizeof(path), "%s/pixel.png", root);
    CHECK(os_file_write_all(path, g_png, sizeof(g_png)));
    make_elf();
    cstr_fmt(path, sizeof(path), "%s/prog.elf", root);
    CHECK(os_file_write_all(path, g_elf, sizeof(g_elf)));
    cstr_fmt(path, sizeof(path), "%s/tool.sh", root);
    CHECK(os_file_write_all(path, "#!/bin/sh\necho hi\n", 18));
    CHECK(os_file_make_executable(path) != 0);

    char app[64];
    cstr_fmt(app, sizeof(app), "tmtest-%llu", (u64)os_pid());
    fs_index_init(app);
    line_count_init();
    file_ops_init(app);
    preview_init();
    const char *ops_dir = file_ops_dir();
    char trash_dir[OS_PATH_MAX];
    cstr_fmt(trash_dir, sizeof(trash_dir), "%s", ops_dir);

    CHECK(fs_index_api()->set_root(root) != 0);
    CHECK(wait_scan() != 0);
    const FileIndexSnapshot *snap = fs_index_api()->acquire();
    CHECK(snap != NULL);
    CHECK(snap->node_count == 7);
    CHECK(snap->total_bytes == 24 + 4096 + sizeof(g_png) + sizeof(g_elf) + 18);
    u32 tool_node = 0;
    CHECK(fs_index_lookup(snap, "tool.sh", &tool_node) != 0);
    CHECK((snap->nodes[tool_node].flags & TM_NODE_EXECUTABLE) != 0);
    u32 txt_node = 0;
    CHECK(fs_index_lookup(snap, "a.txt", &txt_node) != 0);
    CHECK((snap->nodes[txt_node].flags & TM_NODE_EXECUTABLE) == 0);
    u32 node = 0;
    CHECK(fs_index_lookup(snap, "sub/blob.bin", &node) != 0);
    CHECK(snap->nodes[node].bytes == 4096);
    u32 blob_parent = snap->nodes[node].parent;
    CHECK(snap->nodes[blob_parent].bytes == 4096);
    CHECK(fs_index_lookup(snap, "missing", &node) == 0);
    char rel[256];
    CHECK(fs_index_node_path(snap, node, rel, sizeof(rel)) >= 0);
    u32 blob_node = 0;
    CHECK(fs_index_lookup(snap, "sub/blob.bin", &blob_node) != 0);
    CHECK(fs_index_node_path(snap, blob_node, rel, sizeof(rel)) > 0);
    CHECK(cstr_eq(rel, "sub/blob.bin"));

    /* Image decoder bounds and pixel output */
    i32 iw = 0;
    i32 ih = 0;
    u32 pix = 0;
    const char *ierr = "";
    u8 *rgba = image_decode_memory(g_png, sizeof(g_png), &iw, &ih, &pix, &ierr);
    CHECK(rgba != NULL);
    CHECK(iw == 2 && ih == 2 && pix == 4);
    CHECK(rgba[0] == 255 && rgba[1] == 0 && rgba[2] == 0 && rgba[3] == 255);
    os_mem_free(rgba);
    CHECK(image_decode_memory((const u8 *)"not an image", 12, &iw, &ih, &pix, &ierr) == NULL);
    fs_index_api()->release(snap);

    /* Line counter: text files count logical lines, binary files yield zero;
     * text executables keep their line counts and results are generation-bound. */
    const LineCountAPI *lc = line_count_api();
    CHECK(lc && lc->request && lc->copy);
    lc->request();
    u64 lgen = 0;
    u32 lcount = 0;
    i32 lrun = 0;
    for (i32 spin = 0; spin < 2000; ++spin) {
        lgen = 0;
        if (lc->copy(g_line_counts, TM_INDEX_MAX_NODES, &lgen, &lcount, &lrun) &&
            lgen == fs_index_api()->generation()) break;
        lc->request();
        os_sleep_ms(2);
    }
    CHECK(lgen == fs_index_api()->generation());
    CHECK(g_line_counts[txt_node] == 2);
    CHECK(g_line_counts[tool_node] == 2);
    u32 bin_node = 0;
    u32 png_node = 0;
    u32 elf_node = 0;
    snap = fs_index_api()->acquire();
    CHECK(snap != NULL);
    CHECK(fs_index_lookup(snap, "sub/blob.bin", &bin_node) != 0);
    CHECK(fs_index_lookup(snap, "pixel.png", &png_node) != 0);
    CHECK(fs_index_lookup(snap, "prog.elf", &elf_node) != 0);
    fs_index_api()->release(snap);
    CHECK(g_line_counts[bin_node] == 0);
    CHECK(g_line_counts[png_node] == 0);
    CHECK(g_line_counts[elf_node] == 0);

    /* Preview service: text, ELF binary, image, missing file */
    const PreviewAPI *pv = preview_api();
    pv->set_root(root);
    u32 kind = 0;
    pv->request("a.txt", 0, fs_index_api()->generation());
    CHECK(wait_preview_ready(pv, "a.txt", &kind) != 0);
    CHECK(kind == TM_PREVIEW_KIND_TEXT);
    const PreviewSnapshot *ps = pv->acquire();
    CHECK(ps && ps->text && ps->text_len >= 10);
    CHECK(MemoryMatch(ps->text, "hello world", 11));
    CHECK(ps->line_count == 3);
    pv->release(ps);

    pv->request("prog.elf", 0, fs_index_api()->generation());
    CHECK(wait_preview_ready(pv, "prog.elf", &kind) != 0);
    CHECK(kind == TM_PREVIEW_KIND_BINARY);
    ps = pv->acquire();
    CHECK(ps && ps->binary_format == TM_BINFMT_ELF);
    CHECK(ps->detail && cstr_find(ps->detail, "ELF") != NULL);
    CHECK(ps->text && cstr_find(ps->text, "7f 45 4c 46") != NULL);
    pv->release(ps);

    pv->request("pixel.png", 0, fs_index_api()->generation());
    CHECK(wait_preview_ready(pv, "pixel.png", &kind) != 0);
    CHECK(kind == TM_PREVIEW_KIND_IMAGE);
    ps = pv->acquire();
    CHECK(ps && ps->image_w == 2 && ps->image_h == 2 && ps->image_id != 0);
    i32 gw = 0;
    i32 gh = 0;
    i32 gs = 0;
    const u8 *gp = pv->image_pixels(ps->image_id, &gw, &gh, &gs);
    CHECK(gp != NULL && gw == 2 && gh == 2 && gs == 8);
    pv->release(ps);

    pv->request("missing.txt", 0, fs_index_api()->generation());
    for (i32 spin = 0; spin < 200; ++spin) {
        ps = pv->acquire();
        if (ps && ps->state == TM_PREVIEW_STATE_ERROR) {
            pv->release(ps);
            break;
        }
        if (ps) pv->release(ps);
        os_sleep_ms(3);
    }
    ps = pv->acquire();
    CHECK(ps && ps->state == TM_PREVIEW_STATE_ERROR);
    pv->release(ps);

    /* File operations: mkdir, rename conflict, move, trash, undo, redo */
    file_ops_set_root(fs_index_current_root());
    FileOpStatus st;
    MemoryZeroStruct(&st);
    u64 id = submit_op(TM_FILEOP_MKDIR, "dest", NULL);
    CHECK(id != 0 && wait_op(id, &st) && st.state == TM_FILEOP_STATE_DONE);
    id = submit_op(TM_FILEOP_RENAME, "a.txt", "a2.txt");
    CHECK(id != 0 && wait_op(id, &st) && st.state == TM_FILEOP_STATE_DONE);
    cstr_fmt(path, sizeof(path), "%s/a2.txt", root);
    CHECK(os_file_exists(path));
    id = submit_op(TM_FILEOP_RENAME, "a2.txt", "pixel.png");
    CHECK(id != 0 && wait_op(id, &st) && st.state == TM_FILEOP_STATE_FAILED);
    id = submit_op(TM_FILEOP_MOVE, "a2.txt", "dest");
    CHECK(id != 0 && wait_op(id, &st) && st.state == TM_FILEOP_STATE_DONE);
    cstr_fmt(path, sizeof(path), "%s/dest/a2.txt", root);
    CHECK(os_file_exists(path));
    id = file_ops_api()->undo();
    CHECK(id != 0 && wait_op(id, &st) && st.state == TM_FILEOP_STATE_DONE);
    cstr_fmt(path, sizeof(path), "%s/a2.txt", root);
    CHECK(os_file_exists(path));
    id = submit_op(TM_FILEOP_TRASH, "a2.txt", NULL);
    CHECK(id != 0 && wait_op(id, &st) && st.state == TM_FILEOP_STATE_DONE);
    cstr_fmt(path, sizeof(path), "%s/a2.txt", root);
    CHECK(!os_file_exists(path));
    id = file_ops_api()->undo();
    CHECK(id != 0 && wait_op(id, &st) && st.state == TM_FILEOP_STATE_DONE);
    CHECK(os_file_exists(path));
    id = file_ops_api()->redo();
    CHECK(id != 0 && wait_op(id, &st) && st.state == TM_FILEOP_STATE_DONE);
    CHECK(!os_file_exists(path));
    id = file_ops_api()->undo();
    CHECK(id != 0 && wait_op(id, &st) && st.state == TM_FILEOP_STATE_DONE);
    CHECK(os_file_exists(path));
    id = submit_op(TM_FILEOP_MKDIR, "a2.txt", NULL);
    CHECK(id != 0 && wait_op(id, &st) && st.state == TM_FILEOP_STATE_FAILED);
    id = submit_op(TM_FILEOP_EMPTY_TRASH, NULL, NULL);
    CHECK(id != 0 && wait_op(id, &st) && st.state == TM_FILEOP_STATE_DONE);

    /* Journal persistence file exists and root containment rejects escape. */
    id = submit_op(TM_FILEOP_MKDIR, "../escape", NULL);
    CHECK(id != 0 && wait_op(id, &st) && st.state == TM_FILEOP_STATE_FAILED);

    /* Git detection and summary paths work at the repo root and inside a subdir. */
    char git_root[OS_PATH_MAX];
    if (!os_temp_dir_create("tm-svc-git", git_root, sizeof(git_root))) return 1;
    char git_src[OS_PATH_MAX];
    cstr_fmt(git_src, sizeof(git_src), "%s/src", git_root);
    CHECK(os_dir_ensure(git_src) != 0);
    cstr_fmt(path, sizeof(path), "%s/root.txt", git_root);
    CHECK(os_file_write_all(path, "a\nb\n", 4));
    cstr_fmt(path, sizeof(path), "%s/a.txt", git_src);
    CHECK(os_file_write_all(path, "x\ny\n", 4));
    const char *g_init[] = { "init", "-q", NULL };
    const char *g_email[] = { "config", "user.email", "tm@example.invalid", NULL };
    const char *g_name[] = { "config", "user.name", "Treemap Test", NULL };
    const char *g_add[] = { "add", ".", NULL };
    const char *g_commit[] = { "commit", "-q", "-m", "init", NULL };
    CHECK(git_run(git_root, g_init) == 0);
    CHECK(git_run(git_root, g_email) == 0);
    CHECK(git_run(git_root, g_name) == 0);
    CHECK(git_run(git_root, g_add) == 0);
    CHECK(git_run(git_root, g_commit) == 0);
    cstr_fmt(path, sizeof(path), "%s/root.txt", git_root);
    CHECK(os_file_write_all(path, "a\nb\nc\n", 6));
    cstr_fmt(path, sizeof(path), "%s/a.txt", git_src);
    CHECK(os_file_write_all(path, "x\ny\nz\n", 6));
    pv->set_root(git_root);
    for (i32 spin = 0; spin < 400 && preview_repo_busy(); ++spin) os_sleep_ms(5);
    CHECK(!preview_repo_busy());
    char gbranch[64];
    CHECK(pv->repo_state(gbranch, sizeof(gbranch)) == 1);
    CHECK(gbranch[0] != '\0');
    TmGitSummary gsum;
    MemoryZeroStruct(&gsum);
    CHECK(pv->git_summary(&gsum) == 1);
    CHECK(gsum.modified == 2);
    CHECK(gsum.max_diff == 1);
    pv->set_root(git_src);
    for (i32 spin = 0; spin < 400 && preview_repo_busy(); ++spin) os_sleep_ms(5);
    CHECK(!preview_repo_busy());
    CHECK(pv->repo_state(gbranch, sizeof(gbranch)) == 1);
    MemoryZeroStruct(&gsum);
    CHECK(pv->git_summary(&gsum) == 1);
    CHECK(gsum.modified == 1);
    CHECK(gsum.max_diff == 1);

    /* Scope probing: root stays the parent, Git paths map back to root-relative keys. */
    pv->set_root(git_root);
    for (i32 spin = 0; spin < 400 && preview_repo_busy(); ++spin) os_sleep_ms(5);
    CHECK(pv->set_git_scope != NULL);
    pv->set_git_scope("src");
    for (i32 spin = 0; spin < 400 && preview_repo_busy(); ++spin) os_sleep_ms(5);
    CHECK(!preview_repo_busy());
    CHECK(pv->repo_state(gbranch, sizeof(gbranch)) == 1);
    MemoryZeroStruct(&gsum);
    CHECK(pv->git_summary(&gsum) == 1);
    CHECK(gsum.modified == 1);
    CHECK(gsum.max_diff == 1);
    TmGitFileInfo gfi;
    MemoryZeroStruct(&gfi);
    CHECK(pv->git_file("src/a.txt", &gfi) == 1);
    CHECK(gfi.status == TM_GIT_MODIFIED);
    MemoryZeroStruct(&gfi);
    CHECK(pv->git_file("root.txt", &gfi) == 1);
    CHECK(gfi.status == TM_GIT_NONE);
    pv->set_git_scope("");
    for (i32 spin = 0; spin < 400 && preview_repo_busy(); ++spin) os_sleep_ms(5);
    CHECK(!preview_repo_busy());
    MemoryZeroStruct(&gsum);
    CHECK(pv->git_summary(&gsum) == 1);
    CHECK(gsum.modified == 2);
    os_dir_remove_tree(git_root);

    /* Lens scan: content-based binary probe, lint, coupling, repetition report,
     * and original index filtering (hidden dirs, report file). */
    char lens_root[OS_PATH_MAX];
    if (!os_temp_dir_create("tm-svc-lens", lens_root, sizeof(lens_root))) return 1;
    char hidden_dir[OS_PATH_MAX];
    cstr_fmt(hidden_dir, sizeof(hidden_dir), "%s/.hidden", lens_root);
    CHECK(os_dir_ensure(hidden_dir) != 0);
    cstr_fmt(path, sizeof(path), "%s/secret.txt", hidden_dir);
    CHECK(os_file_write_all(path, "hidden\n", 7));
    cstr_fmt(path, sizeof(path), "%s/plain.dat", lens_root);
    u8 nul_data[4] = { 'a', 0, 'b', '\n' };
    CHECK(os_file_write_all(path, nul_data, sizeof(nul_data)));
    cstr_fmt(path, sizeof(path), "%s/fake.png", lens_root);
    CHECK(os_file_write_all(path, "hello\n", 6));
    cstr_fmt(path, sizeof(path), "%s/a.c", lens_root);
    const char *ac_src = "#include \"b.h\"\n"
                         "int main(void) { return 0; }\n"
                         "long long x;\n"
                         "int y = 1, z = 2;\n";
    CHECK(os_file_write_all(path, ac_src, (usize)cstr_len(ac_src)));
    cstr_fmt(path, sizeof(path), "%s/b.h", lens_root);
    CHECK(os_file_write_all(path, "int b;\n", 7));
    cstr_fmt(path, sizeof(path), "%s/notes.c", lens_root);
    const char *notes_src = "// only a comment\n\n/* block */\n";
    CHECK(os_file_write_all(path, notes_src, (usize)cstr_len(notes_src)));
    char report_path[OS_PATH_MAX];
    cstr_fmt(report_path, sizeof(report_path), "%s/.fastc-repetition.tsv", lens_root);
    const char *report_src = "a.c\t100\t20\tb.h\t5\t7\texact\n"
                             "b.h\t100\t20\ta.c\t7\t5\texact\n";
    CHECK(os_file_write_all(report_path, report_src, (usize)cstr_len(report_src)));
    CHECK(fs_index_api()->set_root(lens_root) != 0);
    CHECK(wait_scan() != 0);
    const FileIndexSnapshot *lsnap = fs_index_api()->acquire();
    CHECK(lsnap != NULL);
    u32 n_plain = 0, n_fake = 0, n_ac = 0, n_bh = 0, n_notes = 0;
    CHECK(fs_index_lookup(lsnap, "plain.dat", &n_plain) != 0);
    CHECK(fs_index_lookup(lsnap, "fake.png", &n_fake) != 0);
    CHECK(fs_index_lookup(lsnap, "a.c", &n_ac) != 0);
    CHECK(fs_index_lookup(lsnap, "b.h", &n_bh) != 0);
    CHECK(fs_index_lookup(lsnap, "notes.c", &n_notes) != 0);
    u32 absent = 0;
    u32 secret = 0;
    CHECK(fs_index_lookup(lsnap, ".hidden/secret.txt", &secret) != 0);
    CHECK(fs_index_lookup(lsnap, ".fastc-repetition.tsv", &absent) == 0);
    fs_index_api()->release(lsnap);
    lc->request();
    u64 lens_gen = 0;
    TmLensSummary lens_sum;
    MemoryZeroStruct(&lens_sum);
    for (i32 spin = 0; spin < 2000; ++spin) {
        lens_gen = 0;
        i32 lens_run = 0;
        if (lc->copy_lens(g_lens_nodes, TM_INDEX_MAX_NODES, &lens_sum, &lens_gen, &lens_run) &&
            lens_gen == fs_index_api()->generation()) break;
        lc->request();
        os_sleep_ms(2);
    }
    CHECK(lens_gen == fs_index_api()->generation());
    CHECK(g_lens_nodes[n_plain].binary == 1);
    CHECK(g_lens_nodes[n_plain].lines == 0);
    CHECK(g_lens_nodes[n_fake].binary == 0);
    CHECK(g_lens_nodes[n_fake].lines == 1);
    CHECK(g_lens_nodes[n_fake].lint_checked == 0);
    CHECK(g_lens_nodes[n_ac].binary == 0);
    CHECK(g_lens_nodes[n_ac].lines == 4);
    CHECK(g_lens_nodes[n_ac].code_lines == 4);
    CHECK(g_lens_nodes[n_ac].lint_checked == 1);
    CHECK(g_lens_nodes[n_ac].lint_total > 0);
    CHECK(g_lens_nodes[n_ac].fan_out == 1);
    CHECK(g_lens_nodes[n_bh].fan_in == 1);
    CHECK(g_lens_nodes[n_ac].repeat_kind == 2);
    CHECK(g_lens_nodes[n_ac].repeat_total == 100);
    CHECK(g_lens_nodes[n_ac].repeat_tokens == 20);
    CHECK(g_lens_nodes[n_ac].repeat_peer == n_bh);
    CHECK(g_lens_nodes[n_notes].lines == 3);
    CHECK(g_lens_nodes[n_notes].code_lines == 0);
    CHECK(g_lens_nodes[0].fan_in == 1);
    CHECK(g_lens_nodes[0].fan_out == 1);
    CHECK(g_lens_nodes[0].lint_total == g_lens_nodes[n_ac].lint_total);
    CHECK(g_lens_nodes[0].lines == g_lens_nodes[n_plain].lines + g_lens_nodes[n_fake].lines +
                                       g_lens_nodes[n_ac].lines + g_lens_nodes[n_bh].lines +
                                       g_lens_nodes[n_notes].lines + g_lens_nodes[secret].lines);
    CHECK(g_lens_nodes[0].code_lines == g_lens_nodes[n_fake].code_lines +
                                            g_lens_nodes[n_ac].code_lines +
                                            g_lens_nodes[n_bh].code_lines + g_lens_nodes[secret].code_lines);
    CHECK(lens_sum.max_fan_in >= 1);
    CHECK(lens_sum.max_fan_out >= 1);
    CHECK(lens_sum.lint_max_file >= g_lens_nodes[n_ac].lint_total);
    os_dir_remove_tree(lens_root);

    preview_shutdown();
    file_ops_shutdown();
    line_count_shutdown();
    fs_index_shutdown();
    if (trash_dir[0]) os_dir_remove_tree(trash_dir);
    os_dir_remove_tree(root);
    os_stdout_write("treemap services test OK\n", 25);
    return 0;
}
