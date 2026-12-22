#include "preview.h"
#include "os.h"
#include "fs_index.h"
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
    volatile i32 repo_pending;
    i32 repo_probed;
    char repo_branch[64];
    char git_scope[TM_INDEX_PATH_MAX];
    u64 last_repo_poll_ms;
    PrevImage images[PV_IMAGE_RING];
    u32 next_image_id;
    u32 image_head;
} PrevState;

static PrevState g_prev;

enum {
    PV_GIT_TABLE_CAP = 8192,
    PV_GIT_ENTRY_MAX = 4096,
    PV_GIT_PATHS_MAX = 512 * 1024,
    PV_GIT_PATH_MAX = 1024,
};

typedef struct {
    u64 hash;
    u32 path_off;
    u16 path_len;
    u8 status;
    u8 used;
    u32 added;
    u32 deleted;
    u32 commits;
    u32 last_commit;
} PvGitEntry;

static PvGitEntry g_git_tab[PV_GIT_TABLE_CAP];
static char g_git_paths[PV_GIT_PATHS_MAX];
static u32 g_git_paths_used;
static TmGitSummary g_git_sum;
static u64 g_git_revision;
static u32 g_git_entry_count;
static u64 g_git_fingerprint;

static void pv_lock(void);
static void pv_unlock(void);

static u64 git_hash_path(const char *path, u32 len) {
    u64 h = FNV1A_64_OFFSET;
    for (u32 i = 0; i < len; ++i) {
        h ^= (u64)(u8)path[i];
        h *= FNV1A_64_PRIME;
    }
    return h ? h : 1ULL;
}

static i32 git_table_find(PvGitEntry *tab, const char *paths, u32 used,
                          const char *path, u32 len, u32 *out_slot) {
    if (!tab || !path || len == 0 || len > 65535u) return 0;
    u64 h = git_hash_path(path, len);
    u32 slot = (u32)(h & (PV_GIT_TABLE_CAP - 1));
    for (u32 probe = 0; probe < PV_GIT_TABLE_CAP; ++probe) {
        u32 at = (slot + probe) & (PV_GIT_TABLE_CAP - 1);
        PvGitEntry *e = &tab[at];
        if (!e->used) {
            if (out_slot) *out_slot = at;
            return 0;
        }
        if (e->hash == h && e->path_len == (u16)len &&
            e->path_off + len <= used && MemoryMatch(paths + e->path_off, path, len)) {
            if (out_slot) *out_slot = at;
            return 1;
        }
    }
    return 0;
}

static i32 git_table_put(PvGitEntry *tab, char *paths, u32 *used, u32 *count,
                         const char *path, u32 len, u8 status, u32 added, u32 deleted,
                         TmGitSummary *sum) {
    u32 slot = 0;
    i32 found = git_table_find(tab, paths, *used, path, len, &slot);
    if (found) {
        PvGitEntry *e = &tab[slot];
        if (status != 0) {
            u8 old = e->status;
            e->status = status;
            if (sum && old != status) {
                if (old == TM_GIT_MODIFIED) sum->modified--;
                else if (old == TM_GIT_ADDED) sum->added--;
                else if (old == TM_GIT_UNTRACKED) sum->untracked--;
                else if (old == TM_GIT_CONFLICT) sum->conflict--;
                if (status == TM_GIT_MODIFIED) sum->modified++;
                else if (status == TM_GIT_ADDED) sum->added++;
                else if (status == TM_GIT_UNTRACKED) sum->untracked++;
                else if (status == TM_GIT_CONFLICT) sum->conflict++;
            }
        }
        if (added > e->added) e->added = added;
        if (deleted > e->deleted) e->deleted = deleted;
        if (sum && added + deleted > sum->max_diff) sum->max_diff = added + deleted;
        return 0;
    }
    if (*count >= PV_GIT_ENTRY_MAX || *used + len + 1u > PV_GIT_PATHS_MAX) {
        if (sum) sum->truncated = 1u;
        return 0;
    }
    PvGitEntry *e = &tab[slot];
    e->hash = git_hash_path(path, len);
    e->path_off = *used;
    e->path_len = (u16)len;
    e->status = status;
    e->used = 1;
    e->added = added;
    e->deleted = deleted;
    MemoryCopy(paths + *used, path, len);
    paths[*used + len] = '\0';
    *used += len + 1u;
    (*count)++;
    if (sum) {
        if (status == TM_GIT_MODIFIED) sum->modified++;
        else if (status == TM_GIT_ADDED) sum->added++;
        else if (status == TM_GIT_UNTRACKED) sum->untracked++;
        else if (status == TM_GIT_CONFLICT) sum->conflict++;
        if (added + deleted > sum->max_diff) sum->max_diff = added + deleted;
    }
    return 1;
}

static u8 git_status_from_xy(u8 x, u8 y) {
    if (x == '?' && y == '?') return TM_GIT_UNTRACKED;
    if (x == 'U' || y == 'U' || (x == 'A' && y == 'A') || (x == 'D' && y == 'D')) return TM_GIT_CONFLICT;
    if (x == 'A' || y == 'A') return TM_GIT_ADDED;
    return TM_GIT_MODIFIED;
}

static u32 git_rel_under_prefix(const char *prefix, const char *path, u32 len,
                                const char **out) {
    if (out) *out = path;
    if (!prefix || !prefix[0]) return len;
    usize plen = (usize)cstr_len(prefix);
    if (plen == 0 || plen > (usize)len) return 0;
    if (!MemoryMatch(path, prefix, plen)) return 0;
    if (out) *out = path + plen;
    return len - (u32)plen;
}

static u32 git_app_rel_path(const char *scope, const char *prefix, const char *path, u32 len,
                            char *out, usize cap) {
    const char *rel = path;
    u32 rlen = git_rel_under_prefix(prefix, path, len, &rel);
    if (rlen == 0 || !out || cap < 2) return 0;
    if (!scope || !scope[0]) {
        if ((usize)rlen + 1 > cap) return 0;
        MemoryCopy(out, rel, rlen);
        out[rlen] = '\0';
        return rlen;
    }
    usize slen = (usize)cstr_len(scope);
    if (slen + 1 + (usize)rlen + 1 > cap) return 0;
    MemoryCopy(out, scope, slen);
    out[slen] = '/';
    MemoryCopy(out + slen + 1, rel, rlen);
    out[slen + 1 + rlen] = '\0';
    return (u32)(slen + 1 + rlen);
}

static u64 pv_git_fingerprint(const PvGitEntry *tab, const char *paths, u32 used, u32 count,
                              const TmGitSummary *sum) {
    u64 h = FNV1A_64_OFFSET;
    h = fnv1a_bytes(h, &count, sizeof(count));
    if (sum) {
        h = fnv1a_bytes(h, &sum->modified, sizeof(sum->modified));
        h = fnv1a_bytes(h, &sum->added, sizeof(sum->added));
        h = fnv1a_bytes(h, &sum->untracked, sizeof(sum->untracked));
        h = fnv1a_bytes(h, &sum->conflict, sizeof(sum->conflict));
        h = fnv1a_bytes(h, &sum->max_diff, sizeof(sum->max_diff));
        h = fnv1a_bytes(h, &sum->max_commits, sizeof(sum->max_commits));
        h = fnv1a_bytes(h, &sum->truncated, sizeof(sum->truncated));
    }
    for (u32 i = 0; i < PV_GIT_TABLE_CAP; ++i) {
        const PvGitEntry *e = &tab[i];
        if (!e->used) continue;
        h = fnv1a_bytes(h, &e->hash, sizeof(e->hash));
        h = fnv1a_bytes(h, &e->status, sizeof(e->status));
        h = fnv1a_bytes(h, &e->added, sizeof(e->added));
        h = fnv1a_bytes(h, &e->deleted, sizeof(e->deleted));
        h = fnv1a_bytes(h, &e->commits, sizeof(e->commits));
        h = fnv1a_bytes(h, &e->last_commit, sizeof(e->last_commit));
        if (e->path_off + e->path_len <= used) {
            h = fnv1a_bytes(h, paths + e->path_off, e->path_len);
        }
    }
    return h ? h : 1ULL;
}

static void pv_git_build_snapshot(const char *git_cwd, const char *scope, u64 token,
                                  const char *prefix) {
    PvGitEntry *tab = (PvGitEntry *)os_mem_calloc(PV_GIT_TABLE_CAP, sizeof(PvGitEntry));
    char *paths = (char *)os_mem_calloc(1, PV_GIT_PATHS_MAX);
    if (!tab || !paths) {
        os_mem_free(tab);
        os_mem_free(paths);
        return;
    }
    u32 used = 0;
    u32 count = 0;
    TmGitSummary sum;
    MemoryZeroStruct(&sum);

    const char *st_argv[] = { "git", "-C", git_cwd, "status", "--porcelain=v1", "-z", NULL };
    char *st_buf = NULL;
    usize st_len = 0;
    if (os_exec_git(git_cwd, st_argv, &st_buf, &st_len, 2u * 1024u * 1024u, 4000) == 0 && st_buf) {
        usize pos = 0;
        while (pos < st_len) {
            const char *rec = st_buf + pos;
            usize rec_len = 0;
            while (pos + rec_len < st_len && rec[rec_len] != '\0') rec_len++;
            pos += rec_len + 1;
            if (rec_len >= 4 && rec[2] == ' ') {
                u8 x = (u8)rec[0];
                u8 y = (u8)rec[1];
                const char *path = rec + 3;
                u32 plen = (u32)(rec_len - 3);
                char app_path[PV_GIT_PATH_MAX + TM_INDEX_PATH_MAX + 4];
                u32 aplen = git_app_rel_path(scope, prefix, path, plen, app_path, sizeof(app_path));
                if (aplen > 0) {
                    u8 st = git_status_from_xy(x, y);
                    git_table_put(tab, paths, &used, &count, app_path, aplen, st, 0, 0, &sum);
                }
                if (x == 'R' || x == 'C' || y == 'R' || y == 'C') {
                    if (pos < st_len) {
                        usize old_len = 0;
                        while (pos + old_len < st_len && st_buf[pos + old_len] != '\0') old_len++;
                        pos += old_len + 1;
                    }
                }
            }
        }
    }
    os_mem_free(st_buf);

    const char *ns_argv[] = { "git", "-C", git_cwd, "diff", "--numstat", "HEAD", "--", NULL };
    char *ns_buf = NULL;
    usize ns_len = 0;
    if (os_exec_git(git_cwd, ns_argv, &ns_buf, &ns_len, 4u * 1024u * 1024u, 4000) == 0 && ns_buf) {
        const char *p = ns_buf;
        const char *end = ns_buf + ns_len;
        while (p < end) {
            const char *line = p;
            while (p < end && *p != '\n') p++;
            usize len = (usize)(p - line);
            if (p < end) p++;
            if (len < 5) continue;
            const char *q = line;
            u32 added = 0, deleted = 0;
            if (*q >= '0' && *q <= '9') {
                const char *e = NULL;
                added = (u32)cstr_parse_u64_prefix(q, 10, &e);
                q = e;
            } else if (*q == '-') {
                q++;
            } else {
                continue;
            }
            if (q >= line + len || *q != '\t') continue;
            q++;
            if (q < line + len && *q >= '0' && *q <= '9') {
                const char *e = NULL;
                deleted = (u32)cstr_parse_u64_prefix(q, 10, &e);
                q = e;
            } else if (q < line + len && *q == '-') {
                q++;
            } else {
                continue;
            }
            if (q >= line + len || *q != '\t') continue;
            q++;
            const char *path = q;
            const char *line_end = line + len;
            while (line_end > path && (line_end[-1] == '\r')) line_end--;
            u32 plen = (u32)(line_end - path);
            if (plen == 0) continue;
            const char *arrow = NULL;
            for (u32 i = 0; i + 4 <= plen; ++i) {
                if (path[i] == '=' && path[i + 1] == '>' && path[i + 2] == ' ') {
                    arrow = path + i + 3;
                    break;
                }
            }
            if (arrow) {
                plen = (u32)(line_end - arrow);
                path = arrow;
            }
            char app_path[PV_GIT_PATH_MAX + TM_INDEX_PATH_MAX + 4];
            u32 aplen = git_app_rel_path(scope, prefix, path, plen, app_path, sizeof(app_path));
            if (aplen == 0) continue;
            git_table_put(tab, paths, &used, &count, app_path, aplen, 0, added, deleted, &sum);
        }
    }
    os_mem_free(ns_buf);

    const char *log_argv[] = { "git", "-C", git_cwd, "log", "--format=@%ct", "--name-only",
                               "-n", "500", "--", NULL };
    char *log_buf = NULL;
    usize log_len = 0;
    if (os_exec_git(git_cwd, log_argv, &log_buf, &log_len, 4u * 1024u * 1024u, 5000) == 0 && log_buf) {
        const char *p = log_buf;
        const char *end = log_buf + log_len;
        u32 stamp = 0;
        while (p < end) {
            const char *line = p;
            while (p < end && *p != '\n') p++;
            usize len = (usize)(p - line);
            if (p < end) p++;
            while (len > 0 && line[len - 1] == '\r') len--;
            if (len == 0) continue;
            if (line[0] == '@') {
                const char *e = NULL;
                stamp = (u32)cstr_parse_u64_prefix(line + 1, 10, &e);
                continue;
            }
            if (len > 1024 || stamp == 0) continue;
            char app_path[PV_GIT_PATH_MAX + TM_INDEX_PATH_MAX + 4];
            u32 rlen = git_app_rel_path(scope, prefix, line, (u32)len, app_path, sizeof(app_path));
            if (rlen == 0) continue;
            u32 slot = 0;
            if (!git_table_find(tab, paths, used, app_path, rlen, &slot)) {
                git_table_put(tab, paths, &used, &count, app_path, rlen, 0, 0, 0, &sum);
                if (!git_table_find(tab, paths, used, app_path, rlen, &slot)) continue;
            }
            PvGitEntry *e = &tab[slot];
            if (e->commits < 65535u) e->commits++;
            if (e->last_commit == 0) e->last_commit = stamp;
            if (e->commits > sum.max_commits) sum.max_commits = e->commits;
        }
    }
    os_mem_free(log_buf);
    sum.now = (u32)os_wall_unix_sec();
    u64 fp = pv_git_fingerprint(tab, paths, used, count, &sum);
    i32 changed = 0;
    pv_lock();
    if (__atomic_load_n(&g_prev.repo_token, __ATOMIC_RELAXED) == token &&
        (g_git_entry_count != count || g_git_fingerprint != fp)) {
        MemoryCopy(g_git_tab, tab, sizeof(g_git_tab));
        MemoryCopy(g_git_paths, paths, used ? used : 1);
        g_git_paths_used = used;
        g_git_entry_count = count;
        g_git_fingerprint = fp;
        g_git_sum = sum;
        g_git_revision++;
        if (g_git_revision == 0) g_git_revision = 1;
        g_prev.dirty = 1;
        changed = 1;
    } else if (__atomic_load_n(&g_prev.repo_token, __ATOMIC_RELAXED) == token) {
        g_git_sum.now = sum.now;
    }
    pv_unlock();
    os_mem_free(tab);
    os_mem_free(paths);
    if (changed && fs_index_api()->request_rescan) {
        fs_index_api()->request_rescan();
    }
}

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

static i32 pv_current_locked(u64 token, u64 generation) {
    return token == g_prev.req_token && (!generation || generation == fs_index_api()->generation());
}

static void pv_publish(PrevBuf *b, u64 token) {
    if (!b) return;
    pv_lock();
    if (!g_prev.mu || !pv_current_locked(token, b->pub.generation)) {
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
    if (b && !pv_current_locked(b->pub.token, b->pub.generation)) b = NULL;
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
    char scope[TM_INDEX_PATH_MAX];
    scope[0] = '\0';
    if (g_prev.mu) {
        pv_lock();
        cstr_fmt(scope, sizeof(scope), "%s", g_prev.git_scope);
        pv_unlock();
    }
    char cwd[TM_INDEX_PATH_MAX * 2 + 2];
    const char *path = rel;
    cstr_fmt(cwd, sizeof(cwd), "%s", root);
    if (scope[0]) {
        usize slen = (usize)cstr_len(scope);
        if (rel && (usize)cstr_len(rel) > slen && MemoryMatch(rel, scope, slen) && rel[slen] == '/') {
            cstr_fmt(cwd, sizeof(cwd), "%s/%s", root, scope);
            path = rel + slen + 1;
        }
    }
    const char *argv[] = { "git", "-C", cwd, "diff", "HEAD", "--unified=3", "--", path, NULL };
    char *buf = NULL;
    usize len = 0;
    i32 rc = os_exec_git(cwd, argv, &buf, &len, TM_PREVIEW_DIFF_MAX, 3000);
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
    pv_lock();
    i32 current = pv_current_locked(job.token, job.generation);
    pv_unlock();
    if (!current) return;
    PrevBuf *out = pv_alloc();
    if (!out) return;
    out->pub.token = job.token;
    out->pub.generation = job.generation;
    out->pub.state = TM_PREVIEW_STATE_LOADING;
    cstr_fmt(out->pub.path, sizeof(out->pub.path), "%s", job.relpath);
    pv_build(out, &job);
    pv_publish(out, job.token);
}

static void pv_request(const char *relpath, i32 want_diff, u64 generation) {
    if (!g_prev.worker) return;
    PrevJob job;
    MemoryZeroStruct(&job);
    pv_lock();
    if (generation && generation != fs_index_api()->generation()) {
        pv_unlock();
        return;
    }
    job.token = ++g_prev.req_token;
    cstr_fmt(job.root, sizeof(job.root), "%s", g_prev.root);
    cstr_fmt(job.relpath, sizeof(job.relpath), "%s", relpath ? relpath : "");
    job.want_diff = want_diff != 0;
    job.generation = generation;
    PrevBuf *b = pv_alloc();
    if (b) {
        b->pub.token = job.token;
        b->pub.generation = generation;
        b->pub.state = TM_PREVIEW_STATE_LOADING;
        cstr_fmt(b->pub.path, sizeof(b->pub.path), "%s", job.relpath);
        pv_swap_locked(b);
    }
    /* Submit in token order so an older request cannot displace a newer one. */
    os_worker_submit(g_prev.worker, &job);
    pv_unlock();
}

static void pv_cancel_locked(void) {
    g_prev.req_token++;
    PrevBuf *b = pv_alloc();
    if (b) {
        b->pub.state = TM_PREVIEW_STATE_IDLE;
        b->pub.kind = TM_PREVIEW_KIND_NONE;
        b->pub.token = g_prev.req_token;
        pv_swap_locked(b);
    }
}

static void pv_cancel(void) {
    pv_lock();
    pv_cancel_locked();
    pv_unlock();
}

static void pv_repo_probe_thread(void *arg) {
    char root[TM_INDEX_PATH_MAX];
    char scope[TM_INDEX_PATH_MAX];
    char git_cwd[TM_INDEX_PATH_MAX * 2 + 2];
    u64 token = (u64)(uptr)arg;
    pv_lock();
    cstr_fmt(root, sizeof(root), "%s", g_prev.root);
    cstr_fmt(scope, sizeof(scope), "%s", g_prev.git_scope);
    pv_unlock();
    if (!root[0]) return;
    if (scope[0]) cstr_fmt(git_cwd, sizeof(git_cwd), "%s/%s", root, scope);
    else cstr_fmt(git_cwd, sizeof(git_cwd), "%s", root);
    const char *argv[] = { "git", "-C", git_cwd, "rev-parse", "--is-inside-work-tree",
                           "--abbrev-ref", "HEAD", "--show-prefix", NULL };
    char *buf = NULL;
    usize len = 0;
    i32 rc = os_exec_git(git_cwd, argv, &buf, &len, 4096, 5000);
    i32 state = 0;
    char branch[64];
    char prefix[256];
    branch[0] = '\0';
    prefix[0] = '\0';
    if (rc == 0 && buf && len > 0) {
        const char *p = buf;
        const char *end = buf + len;
        i32 found = 0;
        while (p < end) {
            const char *line = p;
            while (p < end && *p != '\n') p++;
            usize ll = (usize)(p - line);
            if (p < end) p++;
            while (ll > 0 && line[ll - 1] == '\r') ll--;
            if (ll == 4 && MemoryMatch(line, "true", 4)) {
                found = 1;
                break;
            }
        }
        if (found) {
            state = 1;
            if (p < end) {
                const char *line = p;
                while (p < end && *p != '\n') p++;
                usize ll = (usize)(p - line);
                if (p < end) p++;
                while (ll > 0 && line[ll - 1] == '\r') ll--;
                if (ll >= sizeof(branch)) ll = sizeof(branch) - 1;
                MemoryCopy(branch, line, ll);
                branch[ll] = '\0';
            }
            if (p < end) {
                const char *line = p;
                while (p < end && *p != '\n') p++;
                usize ll = (usize)(p - line);
                while (ll > 0 && line[ll - 1] == '\r') ll--;
                if (ll >= sizeof(prefix)) ll = sizeof(prefix) - 1;
                MemoryCopy(prefix, line, ll);
                prefix[ll] = '\0';
            }
        }
    }
    os_mem_free(buf);
    i32 state_changed = 0;
    i32 first_probe = 0;
    pv_lock();
    i32 current = (g_prev.repo_token == token) ? 1 : 0;
    if (current) {
        first_probe = !g_prev.repo_probed;
        g_prev.repo_probed = 1;
        if (g_prev.repo_state != state) {
            g_prev.repo_state = state;
            state_changed = 1;
        }
        if (!cstr_eq(g_prev.repo_branch, branch)) {
            cstr_fmt(g_prev.repo_branch, sizeof(g_prev.repo_branch), "%s", branch);
            state_changed = 1;
        }
        if (state_changed || first_probe) g_prev.dirty = 1;
    }
    pv_unlock();
    if (!current) return;
    if (state) {
        pv_git_build_snapshot(git_cwd, scope, token, prefix);
        pv_lock();
        if (g_prev.repo_token == token) g_prev.repo_pending = 0;
        pv_unlock();
    } else {
        pv_lock();
        if (g_prev.repo_token == token) {
            i32 changed = state_changed || first_probe || g_prev.repo_state != 0 ||
                          g_git_entry_count != 0 || g_git_paths_used != 0 ||
                          g_git_fingerprint != 0 || g_prev.repo_branch[0] != '\0';
            g_prev.repo_state = 0;
            g_prev.repo_branch[0] = '\0';
            MemoryZero(g_git_tab, sizeof(g_git_tab));
            g_git_paths_used = 0;
            g_git_entry_count = 0;
            g_git_fingerprint = 0;
            MemoryZeroStruct(&g_git_sum);
            if (changed) {
                g_git_revision++;
                if (g_git_revision == 0) g_git_revision = 1;
                g_prev.dirty = 1;
            }
            g_prev.repo_probed = 1;
            g_prev.repo_pending = 0;
        }
        pv_unlock();
    }
}

static void pv_set_git_scope(const char *rel_scope) {
    if (!g_prev.mu) return;
    char scope[TM_INDEX_PATH_MAX];
    scope[0] = '\0';
    if (rel_scope && rel_scope[0]) {
        while (*rel_scope == '/') rel_scope++;
        usize len = (usize)cstr_len(rel_scope);
        while (len > 0 && rel_scope[len - 1] == '/') len--;
        if (len > 0 && !(len == 1 && rel_scope[0] == '.') && len < sizeof(scope)) {
            MemoryCopy(scope, rel_scope, len);
            scope[len] = '\0';
        }
    }
    u64 token = 0;
    i32 have_root = 0;
    pv_lock();
    if (cstr_eq(g_prev.git_scope, scope)) {
        pv_unlock();
        return;
    }
    cstr_fmt(g_prev.git_scope, sizeof(g_prev.git_scope), "%s", scope);
    token = ++g_prev.repo_token;
    __atomic_store_n(&g_prev.repo_token, token, __ATOMIC_RELAXED);
    g_prev.repo_state = 0;
    g_prev.repo_branch[0] = '\0';
    g_prev.repo_probed = 0;
    have_root = (g_prev.root_valid && g_prev.root[0]) ? 1 : 0;
    g_prev.repo_pending = have_root;
    MemoryZero(g_git_tab, sizeof(g_git_tab));
    g_git_paths_used = 0;
    g_git_entry_count = 0;
    g_git_fingerprint = 0;
    MemoryZeroStruct(&g_git_sum);
    g_git_revision++;
    if (g_git_revision == 0) g_git_revision = 1;
    g_prev.dirty = 1;
    g_prev.last_repo_poll_ms = os_now_ms();
    pv_unlock();
    if (have_root && !os_thread_spawn_detached(pv_repo_probe_thread, (void *)(uptr)token)) {
        pv_lock();
        if (g_prev.repo_token == token) g_prev.repo_pending = 0;
        pv_unlock();
    }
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
    g_prev.git_scope[0] = '\0';
    g_prev.repo_probed = 0;
    g_prev.repo_pending = (root && root[0]) ? 1 : 0;
    g_prev.last_repo_poll_ms = os_now_ms();
    MemoryZero(g_git_tab, sizeof(g_git_tab));
    g_git_paths_used = 0;
    g_git_entry_count = 0;
    g_git_fingerprint = 0;
    MemoryZeroStruct(&g_git_sum);
    g_git_revision++;
    if (g_git_revision == 0) g_git_revision = 1;
    pv_cancel_locked();
    g_prev.dirty = 1;
    pv_unlock();
    if (root && root[0] && !os_thread_spawn_detached(pv_repo_probe_thread, (void *)(uptr)token)) {
        pv_lock();
        if (g_prev.repo_token == token) g_prev.repo_pending = 0;
        pv_unlock();
    }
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

static i32 pv_repo_busy(void) {
    i32 busy = 0;
    if (!g_prev.mu) return 0;
    pv_lock();
    busy = g_prev.repo_pending != 0 ? 1 : 0;
    pv_unlock();
    return busy;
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

static i32 pv_git_file(const char *relpath, TmGitFileInfo *out) {
    if (out) MemoryZeroStruct(out);
    if (!g_prev.mu) return 0;
    pv_lock();
    i32 repo = g_prev.repo_state;
    if (repo && out && relpath) {
        u32 len = (u32)cstr_len(relpath);
        u32 slot = 0;
        if (g_git_entry_count > 0 && git_table_find(g_git_tab, g_git_paths, g_git_paths_used,
                                                     relpath, len, &slot)) {
            const PvGitEntry *e = &g_git_tab[slot];
            out->status = e->status;
            out->added = e->added;
            out->deleted = e->deleted;
            out->commits = e->commits;
            out->last_commit = e->last_commit;
        }
    }
    pv_unlock();
    return repo;
}

static i32 pv_git_summary(TmGitSummary *out) {
    if (out) MemoryZeroStruct(out);
    if (!g_prev.mu) return 0;
    pv_lock();
    if (out) *out = g_git_sum;
    i32 repo = g_prev.repo_state;
    pv_unlock();
    return repo;
}

static u64 pv_git_revision(void) {
    u64 rev = 0;
    if (!g_prev.mu) return 0;
    pv_lock();
    rev = g_git_revision;
    pv_unlock();
    return rev;
}

static void pv_git_refresh(void) {
    if (!g_prev.mu) return;
    char root[TM_INDEX_PATH_MAX];
    u64 token = 0;
    pv_lock();
    if (!g_prev.root_valid || !g_prev.root[0]) {
        pv_unlock();
        return;
    }
    cstr_fmt(root, sizeof(root), "%s", g_prev.root);
    token = ++g_prev.repo_token;
    __atomic_store_n(&g_prev.repo_token, token, __ATOMIC_RELAXED);
    g_prev.repo_pending = 1;
    g_prev.last_repo_poll_ms = os_now_ms();
    pv_unlock();
    if (!os_thread_spawn_detached(pv_repo_probe_thread, (void *)(uptr)(u64)token)) {
        pv_lock();
        if (g_prev.repo_token == token) g_prev.repo_pending = 0;
        pv_unlock();
    }
}

static void pv_poll(void) {
    if (!g_prev.mu) return;
    u64 now = (u64)os_now_ms();
    u64 token = 0;
    i32 spawn = 0;
    pv_lock();
    if (g_prev.root_valid && g_prev.root[0] && !g_prev.repo_pending) {
        u64 interval = g_prev.repo_state ? 1200u : 4000u;
        if (g_prev.last_repo_poll_ms == 0 || now - g_prev.last_repo_poll_ms >= interval) {
            token = ++g_prev.repo_token;
            __atomic_store_n(&g_prev.repo_token, token, __ATOMIC_RELAXED);
            g_prev.repo_pending = 1;
            g_prev.last_repo_poll_ms = now;
            spawn = 1;
        }
    }
    pv_unlock();
    if (spawn && !os_thread_spawn_detached(pv_repo_probe_thread, (void *)(uptr)(u64)token)) {
        pv_lock();
        if (g_prev.repo_token == token) g_prev.repo_pending = 0;
        pv_unlock();
    }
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
    .repo_busy = pv_repo_busy,
    .git_file = pv_git_file,
    .git_summary = pv_git_summary,
    .git_revision = pv_git_revision,
    .git_refresh = pv_git_refresh,
    .set_git_scope = pv_set_git_scope,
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

i32 preview_repo_busy(void) {
    return pv_repo_busy();
}

void preview_poll(void) {
    pv_poll();
}
