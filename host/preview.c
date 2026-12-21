#include "preview.h"
#include "os.h"
#include "image_decode.h"
#include "binary_info.h"
#include "treemap_format.h"

/* Asynchronous preview loader: text/binary/image/diff/directory summaries.
 * One coalescing worker; results are published only when their token is still
 * current, so fast hover changes never queue unbounded work. */

enum {
    PV_TEXT_INITIAL = 1024 * 1024,
    PV_BINARY_PREFIX = 256 * 1024,
    PV_DETAIL_CAP = TM_PREVIEW_DETAIL_MAX,
    PV_STRINGS_CAP = TM_PREVIEW_STRINGS_MAX + 1,
    PV_HEX_CAP = TM_PREVIEW_HEX_MAX + 1,
    PV_IMAGE_RING = 8,
};

typedef struct {
    PreviewSnapshot pub;
    char *text;
    char *detail;
    char *strings;
    u32 refs;
    i32 current;
} PrevBuf;

typedef struct {
    u64 token;
    char root[TM_INDEX_PATH_MAX];
    char relpath[512];
    i32 want_diff;
    u64 generation;
} PrevJob;

typedef struct {
    u32 id;
    u8 *rgba;
    i32 w;
    i32 h;
    i32 stride;
} PrevImage;

typedef struct {
    OsMutex *mu;
    OsCond *cond;
    PrevBuf *current;
    OsAsyncWorker *worker;
    char root[TM_INDEX_PATH_MAX];
    i32 root_valid;
    u64 req_token;
    i32 dirty;
    volatile u64 repo_token;
    volatile i32 repo_state;
    char repo_branch[64];
    PrevImage images[PV_IMAGE_RING];
    u32 next_image_id;
    u32 image_head;
} PrevState;

static PrevState g_prev;

static void pv_lock(void) {
    if (g_prev.mu) os_mutex_lock(g_prev.mu);
}

static void pv_unlock(void) {
    if (g_prev.mu) os_mutex_unlock(g_prev.mu);
}

static PrevBuf *pv_alloc(void) {
    PrevBuf *b = (PrevBuf *)os_mem_calloc(1, sizeof(PrevBuf));
    if (!b) return NULL;
    b->detail = (char *)os_mem_calloc(1, PV_DETAIL_CAP + 1);
    b->strings = (char *)os_mem_calloc(1, PV_STRINGS_CAP);
    if (!b->detail || !b->strings) {
        os_mem_free(b->detail);
        os_mem_free(b->strings);
        os_mem_free(b);
        return NULL;
    }
    b->pub.detail = b->detail;
    b->pub.strings = b->strings;
    return b;
}

static void pv_free(PrevBuf *b) {
    if (!b) return;
    os_mem_free(b->text);
    os_mem_free(b->detail);
    os_mem_free(b->strings);
    os_mem_free(b);
}

static void pv_swap_locked(PrevBuf *b) {
    b->current = 1;
    PrevBuf *old = g_prev.current;
    g_prev.current = b;
    if (old) {
        old->current = 0;
        if (old->refs == 0) {
            pv_free(old);
            old = NULL;
        }
    }
    g_prev.dirty = 1;
    if (g_prev.cond) os_cond_broadcast(g_prev.cond);
}

static void pv_publish(PrevBuf *b, u64 token) {
    if (!b) return;
    pv_lock();
    if (g_prev.req_token != token || !g_prev.mu) {
        pv_unlock();
        pv_free(b);
        return;
    }
    pv_swap_locked(b);
    pv_unlock();
}

static const PreviewSnapshot *pv_acquire(void) {
    if (!g_prev.mu) return NULL;
    pv_lock();
    PrevBuf *b = g_prev.current;
    if (b) b->refs++;
    const PreviewSnapshot *pub = b ? &b->pub : NULL;
    pv_unlock();
    return pub;
}

static void pv_release(const PreviewSnapshot *snap) {
    if (!snap || !g_prev.mu) return;
    PrevBuf *b = (PrevBuf *)snap;
    pv_lock();
    if (b->refs > 0) b->refs--;
    if (b->refs == 0 && !b->current) pv_free(b);
    pv_unlock();
}

static i32 pv_path_safe(const char *rel) {
    if (!rel || !rel[0]) return 0;
    if (rel[0] == '/' || rel[0] == '\\') return 0;
    const char *p = rel;
    while (*p) {
        while (*p == '/') p++;
        const char *start = p;
        while (*p && *p != '/') p++;
        usize len = (usize)(p - start);
        if (len == 2 && start[0] == '.' && start[1] == '.') return 0;
    }
    return 1;
}


static void pv_build_dir(PrevBuf *out, const char *abs) {
    out->pub.kind = TM_PREVIEW_KIND_DIR;
    out->pub.state = TM_PREVIEW_STATE_READY;
    OsDir *dir = os_dir_open(abs);
    if (!dir) {
        cstr_fmt(out->detail, PV_DETAIL_CAP, "Cannot open directory.");
        return;
    }
    u64 total = 0;
    u32 files = 0;
    u32 dirs = 0;
    u32 count = 0;
    char names[8][128];
    u64 sizes[8];
    MemoryZero(names, sizeof(names));
    MemoryZero(sizes, sizeof(sizes));
    char name[512];
    OsStat st;
    while (count < 512 && os_dir_next_stat(dir, name, sizeof(name), &st)) {
        count++;
        if (st.is_symlink) continue;
        if (st.is_dir) {
            dirs++;
            continue;
        }
        if (!st.is_file) continue;
        files++;
        total += st.size;
        for (u32 i = 0; i < 8; ++i) {
            if (st.size > sizes[i]) {
                for (u32 j = 7; j > i; --j) {
                    sizes[j] = sizes[j - 1];
                    cstr_fmt(names[j], sizeof(names[j]), "%s", names[j - 1]);
                }
                sizes[i] = st.size;
                cstr_fmt(names[i], sizeof(names[i]), "%s", name);
                break;
            }
        }
    }
    os_dir_close(dir);
    if (count >= 512) out->pub.flags |= TM_PREVIEW_FLAG_TRUNCATED;
    char size_buf[32];
    treemap_fmt_size(total, size_buf, sizeof(size_buf));
    StrBuf sb = sb_from_buf(out->detail, PV_DETAIL_CAP);
    sb_fmt(&sb, "Directory\n%u files, %u folders, %s\n\nLargest files:\n", files, dirs, size_buf);
    for (u32 i = 0; i < 8 && names[i][0]; ++i) {
        char sz[32];
        treemap_fmt_size(sizes[i], sz, sizeof(sz));
        sb_fmt(&sb, "  %-10s %s\n", sz, names[i]);
    }
}

static void pv_build_image(PrevBuf *out, const char *abs, u64 file_size) {
    i32 w = 0;
    i32 h = 0;
    u32 pixels = 0;
    const char *err = "";
    OsStat st;
    if (!os_lstat(abs, &st) || file_size == 0 || file_size > (u64)TM_PREVIEW_IMAGE_MAX_BYTES) {
        cstr_fmt(out->detail, PV_DETAIL_CAP, "Image too large for preview (%llu bytes).",
                 (u64)file_size);
        out->pub.kind = TM_PREVIEW_KIND_MESSAGE;
        out->pub.state = TM_PREVIEW_STATE_READY;
        out->pub.message[0] = '\0';
        return;
    }
    u8 *bytes = (u8 *)os_mem_alloc((usize)file_size);
    if (!bytes) {
        cstr_fmt(out->pub.message, sizeof(out->pub.message), "Out of memory");
        out->pub.state = TM_PREVIEW_STATE_ERROR;
        return;
    }
    usize got = 0;
    if (!os_file_read_range(abs, 0, bytes, (usize)file_size, &got) || got == 0) {
        os_mem_free(bytes);
        cstr_fmt(out->pub.message, sizeof(out->pub.message), "Cannot read image");
        out->pub.state = TM_PREVIEW_STATE_ERROR;
        return;
    }
    u8 *rgba = image_decode_memory(bytes, got, &w, &h, &pixels, &err);
    os_mem_free(bytes);
    if (!rgba) {
        /* Fall back to binary info for corrupt/unsupported images. */
        cstr_fmt(out->detail, PV_DETAIL_CAP, "Image could not be decoded: %s\n", err ? err : "unsupported");
        out->pub.kind = TM_PREVIEW_KIND_MESSAGE;
        out->pub.state = TM_PREVIEW_STATE_READY;
        return;
    }
    u32 image_id = 0;
    pv_lock();
    image_id = ++g_prev.next_image_id;
    if (image_id == 0) image_id = ++g_prev.next_image_id;
    u32 slot = g_prev.image_head % PV_IMAGE_RING;
    g_prev.image_head++;
    os_mem_free(g_prev.images[slot].rgba);
    g_prev.images[slot].id = image_id;
    g_prev.images[slot].rgba = rgba;
    g_prev.images[slot].w = w;
    g_prev.images[slot].h = h;
    g_prev.images[slot].stride = w * 4;
    pv_unlock();
    out->pub.kind = TM_PREVIEW_KIND_IMAGE;
    out->pub.state = TM_PREVIEW_STATE_READY;
    out->pub.flags |= TM_PREVIEW_FLAG_IMAGE;
    out->pub.image_id = image_id;
    out->pub.image_w = (u32)w;
    out->pub.image_h = (u32)h;
    char size_buf[32];
    treemap_fmt_size(file_size, size_buf, sizeof(size_buf));
    cstr_fmt(out->detail, PV_DETAIL_CAP, "Image %d x %d, %u MP, %s\n",
             w, h, (pixels + 500000u) / 1000000u, size_buf);
    (void)TM_PREVIEW_IMAGE_MAX_PIXELS;
}

static void pv_build_text(PrevBuf *out, const char *abs, u64 file_size, const u8 *prefix, u32 prefix_len) {
    (void)abs;
    out->pub.kind = TM_PREVIEW_KIND_TEXT;
    out->pub.state = TM_PREVIEW_STATE_READY;
    u32 take = prefix_len;
    if (prefix_len >= 2 && prefix[0] == '#' && prefix[1] == '!') out->pub.binary_format = TM_BINFMT_SCRIPT;
    out->text = (char *)os_mem_alloc(take + 1);
    if (!out->text) {
        out->pub.state = TM_PREVIEW_STATE_ERROR;
        cstr_fmt(out->pub.message, sizeof(out->pub.message), "Out of memory");
        return;
    }
    MemoryCopy(out->text, prefix, take);
    out->text[take] = '\0';
    out->pub.text = out->text;
    out->pub.text_len = take;
    out->pub.bytes_loaded = take;
    if (file_size > take) out->pub.flags |= TM_PREVIEW_FLAG_TRUNCATED;
    u32 lines = 1;
    for (u32 i = 0; i < take; ++i) {
        if (out->text[i] == '\n') lines++;
    }
    out->pub.line_count = lines;
    char size_buf[32];
    treemap_fmt_size(file_size, size_buf, sizeof(size_buf));
    cstr_fmt(out->detail, PV_DETAIL_CAP, "Text, %s%s\n", size_buf,
             file_size > take ? " (preview truncated)" : "");
}

static i32 pv_looks_binary(const u8 *data, u32 len) {
    u32 check = len < 8192 ? len : 8192;
    u32 control = 0;
    for (u32 i = 0; i < check; ++i) {
        u8 c = data[i];
        if (c == 0) return 1;
        if (c < 32 && c != '\n' && c != '\r' && c != '\t' && c != '\f') control++;
    }
    return check > 0 && control * 10u > check;
}

static i32 pv_is_image_magic(const u8 *d, u32 n) {
    if (n >= 8 && d[0] == 0x89 && d[1] == 'P' && d[2] == 'N' && d[3] == 'G') return 1;
    if (n >= 3 && d[0] == 0xff && d[1] == 0xd8 && d[2] == 0xff) return 1;
    if (n >= 6 && d[0] == 'G' && d[1] == 'I' && d[2] == 'F') return 1;
    if (n >= 2 && d[0] == 'B' && d[1] == 'M') return 1;
    return 0;
}

static i32 pv_is_image_ext(const char *path) {
    const char *dot = cstr_find_last_char(path, '.');
    if (!dot) return 0;
    return cstr_eq_nocase(dot, ".png") || cstr_eq_nocase(dot, ".jpg") ||
           cstr_eq_nocase(dot, ".jpeg") || cstr_eq_nocase(dot, ".bmp") ||
           cstr_eq_nocase(dot, ".gif");
}

static i32 pv_git_diff(const char *root, const char *rel, PrevBuf *out) {
    const char *argv[] = { "git", "-C", root, "diff", "HEAD", "--unified=3", "--", rel, NULL };
    char *buf = NULL;
    usize len = 0;
    i32 rc = os_exec_git(root, argv, &buf, &len, TM_PREVIEW_DIFF_MAX, 3000);
    if (rc != 0 || !buf) {
        os_mem_free(buf);
        return 0;
    }
    if (len == 0) {
        os_mem_free(buf);
        return -1;
    }
    out->text = (char *)os_mem_alloc(len + 1);
    if (!out->text) {
        os_mem_free(buf);
        return 0;
    }
    MemoryCopy(out->text, buf, len);
    out->text[len] = '\0';
    os_mem_free(buf);
    out->pub.kind = TM_PREVIEW_KIND_DIFF;
    out->pub.state = TM_PREVIEW_STATE_READY;
    out->pub.text = out->text;
    out->pub.text_len = (u32)len;
    out->pub.bytes_loaded = len;
    if (len >= TM_PREVIEW_DIFF_MAX) out->pub.flags |= TM_PREVIEW_FLAG_TRUNCATED;
    u32 lines = 1;
    for (usize i = 0; i < len; ++i) {
        if (out->text[i] == '\n') lines++;
    }
    out->pub.line_count = lines;
    cstr_fmt(out->detail, PV_DETAIL_CAP, "Git diff against HEAD\n");
    return 1;
}

static void pv_build(PrevBuf *out, const PrevJob *job) {
    if (!job->root[0] || !pv_path_safe(job->relpath)) {
        out->pub.state = TM_PREVIEW_STATE_ERROR;
        cstr_fmt(out->pub.message, sizeof(out->pub.message), "Invalid preview path");
        return;
    }
    char abs[TM_INDEX_PATH_MAX];
    if (cstr_fmt(abs, sizeof(abs), "%s/%s", job->root, job->relpath) >= sizeof(abs)) {
        out->pub.state = TM_PREVIEW_STATE_ERROR;
        cstr_fmt(out->pub.message, sizeof(out->pub.message), "Path too long");
        return;
    }
    OsStat st;
    if (!os_stat(abs, &st)) {
        out->pub.state = TM_PREVIEW_STATE_ERROR;
        cstr_fmt(out->pub.message, sizeof(out->pub.message), "File not found");
        return;
    }
    out->pub.file_bytes = st.size;
    if (st.is_dir) {
        pv_build_dir(out, abs);
        return;
    }
    if (!st.is_file) {
        out->pub.state = TM_PREVIEW_STATE_ERROR;
        cstr_fmt(out->pub.message, sizeof(out->pub.message), "Not a regular file");
        return;
    }

    u8 *prefix = (u8 *)os_mem_alloc(PV_TEXT_INITIAL + 1);
    if (!prefix) {
        out->pub.state = TM_PREVIEW_STATE_ERROR;
        cstr_fmt(out->pub.message, sizeof(out->pub.message), "Out of memory");
        return;
    }
    usize want = st.size < (u64)PV_TEXT_INITIAL ? (usize)st.size : (usize)PV_TEXT_INITIAL;
    usize got = 0;
    if (want > 0 && (!os_file_read_range(abs, 0, prefix, want, &got) || got == 0)) {
        os_mem_free(prefix);
        out->pub.state = TM_PREVIEW_STATE_ERROR;
        cstr_fmt(out->pub.message, sizeof(out->pub.message), "Cannot read file");
        return;
    }

    if (job->want_diff) {
        i32 d = pv_git_diff(job->root, job->relpath, out);
        if (d > 0) {
            os_mem_free(prefix);
            return;
        }
        if (d < 0) out->pub.flags |= TM_PREVIEW_FLAG_UNCHANGED;
    }

    if ((pv_is_image_ext(job->relpath) || pv_is_image_magic(prefix, (u32)got)) && st.size <= (u64)TM_PREVIEW_IMAGE_MAX_BYTES) {
        pv_build_image(out, abs, st.size);
        if (out->pub.state == TM_PREVIEW_STATE_READY && out->pub.kind == TM_PREVIEW_KIND_IMAGE) {
            os_mem_free(prefix);
            return;
        }
        /* image build left a message on failure */
        if (out->pub.kind == TM_PREVIEW_KIND_MESSAGE) {
            os_mem_free(prefix);
            return;
        }
    }

    if (pv_looks_binary(prefix, (u32)got)) {
        u32 bin_len = (u32)(got < PV_BINARY_PREFIX ? got : PV_BINARY_PREFIX);
        char *hex = (char *)os_mem_alloc(PV_HEX_CAP);
        if (hex) {
            out->pub.binary_format = binary_info_analyze(prefix, bin_len, out->detail, PV_DETAIL_CAP,
                                                         hex, PV_HEX_CAP, out->strings, PV_STRINGS_CAP);
            out->text = hex;
            out->pub.text = out->text;
            out->pub.text_len = (u32)cstr_len(hex);
            out->pub.bytes_loaded = got;
            out->pub.kind = TM_PREVIEW_KIND_BINARY;
            out->pub.state = TM_PREVIEW_STATE_READY;
            out->pub.detail = out->detail;
            out->pub.strings = out->strings;
            out->pub.detail_len = (u32)cstr_len(out->detail);
            out->pub.strings_len = (u32)cstr_len(out->strings);
            if (st.size > got) out->pub.flags |= TM_PREVIEW_FLAG_TRUNCATED;
        } else {
            out->pub.state = TM_PREVIEW_STATE_ERROR;
            cstr_fmt(out->pub.message, sizeof(out->pub.message), "Out of memory");
        }
    } else {
        pv_build_text(out, abs, st.size, prefix, (u32)got);
    }
    os_mem_free(prefix);
}

static void pv_worker_job(const void *raw, void *user_ctx) {
    (void)user_ctx;
    PrevJob job;
    MemoryCopy(&job, raw, sizeof(job));
    PrevBuf *out = pv_alloc();
    if (!out) return;
    out->pub.token = job.token;
    out->pub.generation = job.generation;
    out->pub.state = TM_PREVIEW_STATE_LOADING;
    cstr_fmt(out->pub.path, sizeof(out->pub.path), "%s", job.relpath);
    pv_build(out, &job);
    pv_publish(out, job.token);
}

static void pv_publish_loading(const char *relpath, u64 token, u64 generation) {
    PrevBuf *b = pv_alloc();
    if (!b) return;
    b->pub.token = token;
    b->pub.generation = generation;
    b->pub.state = TM_PREVIEW_STATE_LOADING;
    b->pub.kind = TM_PREVIEW_KIND_NONE;
    cstr_fmt(b->pub.path, sizeof(b->pub.path), "%s", relpath ? relpath : "");
    pv_lock();
    if (g_prev.req_token == token) pv_swap_locked(b);
    else pv_free(b);
    pv_unlock();
}

static void pv_request(const char *relpath, i32 want_diff, u64 generation) {
    if (!g_prev.worker) return;
    PrevJob job;
    MemoryZeroStruct(&job);
    pv_lock();
    job.token = ++g_prev.req_token;
    cstr_fmt(job.root, sizeof(job.root), "%s", g_prev.root);
    cstr_fmt(job.relpath, sizeof(job.relpath), "%s", relpath ? relpath : "");
    job.want_diff = want_diff != 0;
    job.generation = generation;
    pv_unlock();
    pv_publish_loading(job.relpath, job.token, generation);
    os_worker_submit(g_prev.worker, &job);
}

static void pv_cancel(void) {
    pv_lock();
    g_prev.req_token++;
    PrevBuf *b = pv_alloc();
    if (b) {
        b->pub.state = TM_PREVIEW_STATE_IDLE;
        b->pub.kind = TM_PREVIEW_KIND_NONE;
        b->pub.token = g_prev.req_token;
        pv_swap_locked(b);
    }
    pv_unlock();
}

static void pv_repo_probe_thread(void *arg) {
    char root[TM_INDEX_PATH_MAX];
    u64 token = (u64)(uptr)arg;
    pv_lock();
    cstr_fmt(root, sizeof(root), "%s", g_prev.root);
    pv_unlock();
    if (!root[0]) return;
    const char *argv[] = { "git", "-C", root, "rev-parse", "--is-inside-work-tree", "--abbrev-ref", "HEAD", NULL };
    char *buf = NULL;
    usize len = 0;
    i32 rc = os_exec_git(root, argv, &buf, &len, 4096, 2500);
    i32 state = 0;
    char branch[64];
    branch[0] = '\0';
    if (rc == 0 && buf && len >= 5 && MemoryMatch(buf, "true", 4)) {
        state = 1;
        const char *nl = cstr_find_char(buf, '\n');
        if (nl) {
            nl++;
            const char *e = nl;
            while (*e && *e != '\n' && *e != '\r') e++;
            usize blen = (usize)(e - nl);
            if (blen >= sizeof(branch)) blen = sizeof(branch) - 1;
            MemoryCopy(branch, nl, blen);
            branch[blen] = '\0';
        }
    }
    os_mem_free(buf);
    pv_lock();
    if (g_prev.repo_token == token) {
        g_prev.repo_state = state;
        cstr_fmt(g_prev.repo_branch, sizeof(g_prev.repo_branch), "%s", branch);
        g_prev.dirty = 1;
    }
    pv_unlock();
}

static void pv_set_root(const char *root) {
    u64 token = 0;
    pv_lock();
    cstr_fmt(g_prev.root, sizeof(g_prev.root), "%s", root ? root : "");
    g_prev.root_valid = g_prev.root[0] != '\0';
    token = ++g_prev.repo_token;
    __atomic_store_n(&g_prev.repo_token, token, __ATOMIC_RELAXED);
    g_prev.repo_state = 0;
    g_prev.repo_branch[0] = '\0';
    g_prev.req_token++;
    g_prev.dirty = 1;
    pv_unlock();
    if (root && root[0]) os_thread_spawn_detached(pv_repo_probe_thread, (void *)(uptr)token);
}

static const u8 *pv_image_pixels(u32 id, i32 *out_w, i32 *out_h, i32 *out_stride) {
    const u8 *pixels = NULL;
    if (id == 0 || !g_prev.mu) return NULL;
    pv_lock();
    for (u32 i = 0; i < PV_IMAGE_RING; ++i) {
        if (g_prev.images[i].id == id && g_prev.images[i].rgba) {
            pixels = g_prev.images[i].rgba;
            if (out_w) *out_w = g_prev.images[i].w;
            if (out_h) *out_h = g_prev.images[i].h;
            if (out_stride) *out_stride = g_prev.images[i].stride;
            break;
        }
    }
    pv_unlock();
    return pixels;
}

static i32 pv_needs_redraw(void) {
    i32 dirty = 0;
    if (!g_prev.mu) return 0;
    pv_lock();
    dirty = g_prev.dirty;
    g_prev.dirty = 0;
    pv_unlock();
    return dirty;
}

static i32 pv_repo_state(char *branch, u32 branch_cap) {
    i32 state = 0;
    if (branch && branch_cap) branch[0] = '\0';
    if (!g_prev.mu) return 0;
    pv_lock();
    state = g_prev.repo_state;
    if (branch && branch_cap) cstr_fmt(branch, branch_cap, "%s", g_prev.repo_branch);
    pv_unlock();
    return state;
}

static void pv_request_syntax(u32 first_line, u32 line_count) {
    (void)first_line;
    (void)line_count;
}

static PreviewAPI g_preview_api = {
    .api_version = 1u,
    .struct_size = (u32)sizeof(PreviewAPI),
    .acquire = pv_acquire,
    .release = pv_release,
    .request = pv_request,
    .cancel = pv_cancel,
    .set_root = pv_set_root,
    .image_pixels = pv_image_pixels,
    .needs_redraw = pv_needs_redraw,
    .repo_state = pv_repo_state,
    .request_syntax = pv_request_syntax,
};

const PreviewAPI *preview_api(void) {
    return &g_preview_api;
}

void preview_init(void) {
    if (g_prev.mu) return;
    MemoryZeroStruct(&g_prev);
    g_prev.mu = os_mutex_create();
    g_prev.cond = os_cond_create();
    if (!g_prev.mu || !g_prev.cond) return;
    g_prev.worker = os_worker_create("treemap-preview", sizeof(PrevJob), pv_worker_job, NULL);
    if (!g_prev.worker) return;
    PrevBuf *b = pv_alloc();
    if (b) {
        b->pub.state = TM_PREVIEW_STATE_IDLE;
        b->pub.kind = TM_PREVIEW_KIND_NONE;
        pv_lock();
        pv_swap_locked(b);
        g_prev.dirty = 0;
        pv_unlock();
    }
}

void preview_shutdown(void) {
    if (!g_prev.mu) return;
    if (g_prev.worker) {
        os_worker_destroy(g_prev.worker);
        g_prev.worker = NULL;
    }
    pv_lock();
    g_prev.req_token++;
    PrevBuf *cur = g_prev.current;
    g_prev.current = NULL;
    if (cur) {
        cur->current = 0;
        if (cur->refs == 0) pv_free(cur);
    }
    for (u32 i = 0; i < PV_IMAGE_RING; ++i) {
        os_mem_free(g_prev.images[i].rgba);
        g_prev.images[i].rgba = NULL;
    }
    pv_unlock();
    if (g_prev.mu) os_mutex_destroy(g_prev.mu);
    if (g_prev.cond) os_cond_destroy(g_prev.cond);
    g_prev.mu = NULL;
    g_prev.cond = NULL;
}

void preview_set_root(const char *root) {
    pv_set_root(root);
}

void preview_request(const char *relpath, i32 want_diff, u64 root_generation) {
    pv_request(relpath, want_diff, root_generation);
}

void preview_cancel(void) {
    pv_cancel();
}

i32 preview_needs_redraw(void) {
    return pv_needs_redraw();
}
