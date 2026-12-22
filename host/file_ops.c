#include "file_ops.h"
#include "os.h"
#include "fs_index.h"

/* Asynchronous move/rename/trash/delete/mkdir/launch with a persisted undo
 * journal. One worker executes operations in order; callers poll status. */

enum {
    FO_UNDO_MAX = 32,
    FO_SLOT_MAX = 16,
    FO_QUEUE_MAX = 32,
    FO_JOURNAL_MAGIC = 0x464f504a, /* "FOPJ" */
    FO_JOURNAL_VERSION = 1,
    FO_COPY_CHUNK = 1024 * 1024,
};

typedef struct {
    char from[TM_INDEX_PATH_MAX];
    char to[TM_INDEX_PATH_MAX];
} FoUndoRec;

typedef struct {
    u32 magic;
    u32 version;
    u64 next_id;
    u32 undo_count;
    u32 redo_count;
    FoUndoRec undo[FO_UNDO_MAX];
    FoUndoRec redo[FO_UNDO_MAX];
} FoJournal;

typedef struct {
    u64 id;
    FileOpRequest req;
} FoJob;

typedef struct {
    u64 id;
    FileOpStatus status;
} FoSlot;

typedef struct {
    OsMutex *mu;
    OsCond *cond;
    OsThread *thread;
    volatile i32 stop;
    i32 ready;
    char dir[OS_PATH_MAX];
    char root[TM_INDEX_PATH_MAX];
    i32 root_valid;
    FoJournal journal;
    u64 next_id;
    FoJob queue[FO_QUEUE_MAX];
    u32 q_head;
    u32 q_count;
    FoSlot slots[FO_SLOT_MAX];
    u32 slot_head;
    u64 latest_id;
    u64 revision;
    i32 dirty;
} OpsState;

static OpsState g_ops;

static void fo_lock(void) {
    if (g_ops.mu) os_mutex_lock(g_ops.mu);
}

static void fo_unlock(void) {
    if (g_ops.mu) os_mutex_unlock(g_ops.mu);
}

static void fo_journal_path(char *out, usize cap) {
    cstr_fmt(out, cap, "%s/undo.bin", g_ops.dir);
}

static void fo_journal_save_locked(void) {
    if (!g_ops.ready || !g_ops.dir[0]) return;
    char path[OS_PATH_MAX];
    fo_journal_path(path, sizeof(path));
    g_ops.journal.magic = FO_JOURNAL_MAGIC;
    g_ops.journal.version = FO_JOURNAL_VERSION;
    g_ops.journal.next_id = g_ops.next_id;
    os_file_write_atomic(path, &g_ops.journal, sizeof(g_ops.journal));
}

static void fo_journal_load(void) {
    char path[OS_PATH_MAX];
    MemoryZeroStruct(&g_ops.journal);
    fo_journal_path(path, sizeof(path));
    FoJournal loaded;
    usize len = 0;
    if (os_file_read(path, &loaded, sizeof(loaded), &len) && len == sizeof(loaded) &&
        loaded.magic == FO_JOURNAL_MAGIC && loaded.version == FO_JOURNAL_VERSION &&
        loaded.undo_count <= FO_UNDO_MAX && loaded.redo_count <= FO_UNDO_MAX) {
        g_ops.journal = loaded;
        g_ops.next_id = loaded.next_id;
    }
    if (g_ops.next_id == 0) g_ops.next_id = (os_now_ns() & 0x7fffffffULL) + 1;
}

static i32 fo_dir_of(const char *path, char *out, usize cap) {
    const char *slash = cstr_find_last_char(path, '/');
    if (!slash) {
        if (cap < 2) return 0;
        out[0] = '.';
        out[1] = '\0';
        return 1;
    }
    usize len = (usize)(slash - path);
    if (len == 0) len = 1;
    if (len + 1 > cap) return 0;
    MemoryCopy(out, path, len);
    out[len] = '\0';
    return 1;
}

static const char *fo_base_of(const char *path) {
    const char *slash = cstr_find_last_char(path, '/');
    return slash ? slash + 1 : path;
}

static i32 fo_has_dotdot(const char *rel) {
    const char *p = rel;
    while (*p) {
        while (*p == '/') p++;
        const char *start = p;
        while (*p && *p != '/') p++;
        usize len = (usize)(p - start);
        if (len == 2 && start[0] == '.' && start[1] == '.') return 1;
    }
    return 0;
}

static i32 fo_path_inside_root(const char *abs) {
    if (!g_ops.root_valid || !g_ops.root[0]) return 0;
    usize rlen = (usize)cstr_len(g_ops.root);
    if (!cstr_starts_with(abs, g_ops.root)) return 0;
    if (abs[rlen] == '\0') return 1;
    return abs[rlen] == '/';
}

static i32 fo_path_known(const char *abs) {
    if (fo_path_inside_root(abs)) return 1;
    if (!g_ops.dir[0]) return 0;
    char trash[OS_PATH_MAX];
    if (cstr_fmt(trash, sizeof(trash), "%s/trash/", g_ops.dir) >= (i32)sizeof(trash)) return 0;
    return cstr_starts_with(abs, trash);
}

/* Resolve a root-relative path, validating that its existing parent directory
 * resolves inside the root (symlinked parents cannot escape). The final
 * component is not followed so symlinks themselves can be operated on. */
static i32 fo_resolve(const char *rel, char *out, usize cap) {
    if (!g_ops.root_valid || !rel || !rel[0]) return 0;
    if (rel[0] == '/' || rel[0] == '\\') return 0;
    if (fo_has_dotdot(rel)) return 0;
    const char *base = fo_base_of(rel);
    if (!base || !base[0] || cstr_eq(base, ".") || cstr_eq(base, "..")) return 0;
    char parent_rel[TM_INDEX_PATH_MAX];
    usize plen = (usize)(base - rel);
    if (plen > 0 && rel[plen - 1] == '/') plen--;
    if (plen == 0) {
        if (!fo_path_inside_root(g_ops.root)) return 0;
        if (cstr_fmt(out, cap, "%s/%s", g_ops.root, base) >= cap) return 0;
        return 1;
    }
    if (plen >= sizeof(parent_rel)) return 0;
    MemoryCopy(parent_rel, rel, plen);
    parent_rel[plen] = '\0';
    char joined[TM_INDEX_PATH_MAX];
    if (cstr_fmt(joined, sizeof(joined), "%s/%s", g_ops.root, parent_rel) >= sizeof(joined)) return 0;
    char resolved[TM_INDEX_PATH_MAX];
    if (!os_path_realpath(joined, resolved, sizeof(resolved))) return 0;
    if (!fo_path_inside_root(resolved)) return 0;
    if (cstr_fmt(out, cap, "%s/%s", resolved, base) >= cap) return 0;
    return 1;
}

static i32 fo_copy_file(const char *src, const char *dst, u64 *progress) {
    OsStat st;
    if (!os_lstat(src, &st) || !st.is_file || st.is_symlink) return 0;
    u8 *buf = (u8 *)os_mem_alloc(FO_COPY_CHUNK);
    if (!buf) return 0;
    i32 out = os_file_open_append(dst, 1);
    if (out < 0) {
        os_mem_free(buf);
        return 0;
    }
    u64 offset = 0;
    i32 ok = 1;
    while (offset < st.size) {
        usize want = (usize)Min((u64)FO_COPY_CHUNK, st.size - offset);
        usize got = 0;
        if (!os_file_read_range(src, offset, buf, want, &got) || got == 0) {
            ok = 0;
            break;
        }
        if (!os_file_write_handle(out, buf, got)) {
            ok = 0;
            break;
        }
        offset += got;
        if (progress) *progress += got;
    }
    os_file_close_handle(out);
    os_mem_free(buf);
    if (!ok) {
        os_file_remove(dst);
        return 0;
    }
    if (st.mtime_sec > 0) os_file_set_time(dst, st.mtime_sec, st.mtime_nsec);
    return 1;
}

typedef struct {
    char src[TM_INDEX_PATH_MAX];
    char dst[TM_INDEX_PATH_MAX];
} FoCopyFrame;

static i32 fo_copy_path(const char *src, const char *dst, u64 *progress, u32 *items) {
    OsStat st;
    if (!os_lstat(src, &st)) return 0;
    if (st.is_symlink) {
        char target[TM_INDEX_PATH_MAX];
        if (!os_symlink_read(src, target, sizeof(target))) return 0;
        if (!os_symlink_create(target, dst)) return 0;
        if (items) (*items)++;
        return 1;
    }
    if (st.is_file) {
        if (!fo_copy_file(src, dst, progress)) return 0;
        if (items) (*items)++;
        return 1;
    }
    if (!st.is_dir) return 0;
    FoCopyFrame *stack = (FoCopyFrame *)os_mem_alloc(sizeof(FoCopyFrame) * (TM_INDEX_DEPTH_MAX + 4));
    if (!stack) return 0;
    u32 sp = 0;
    if (cstr_len(src) >= TM_INDEX_PATH_MAX || cstr_len(dst) >= TM_INDEX_PATH_MAX) {
        os_mem_free(stack);
        return 0;
    }
    if (!os_dir_ensure(dst)) {
        os_mem_free(stack);
        return 0;
    }
    cstr_fmt(stack[sp].src, sizeof(stack[sp].src), "%s", src);
    cstr_fmt(stack[sp].dst, sizeof(stack[sp].dst), "%s", dst);
    sp++;
    i32 ok = 1;
    u32 visited = 0;
    while (sp > 0 && ok) {
        if (++visited > TM_INDEX_MAX_NODES) {
            ok = 0;
            break;
        }
        FoCopyFrame frame = stack[--sp];
        OsDir *dir = os_dir_open(frame.src);
        if (!dir) {
            ok = 0;
            break;
        }
        char name[512];
        OsStat entry;
        while (os_dir_next_stat(dir, name, sizeof(name), &entry)) {
            char csrc[TM_INDEX_PATH_MAX];
            char cdst[TM_INDEX_PATH_MAX];
            if (cstr_fmt(csrc, sizeof(csrc), "%s/%s", frame.src, name) >= sizeof(csrc) ||
                cstr_fmt(cdst, sizeof(cdst), "%s/%s", frame.dst, name) >= sizeof(cdst)) {
                ok = 0;
                break;
            }
            if (entry.is_symlink) {
                char target[TM_INDEX_PATH_MAX];
                if (!os_symlink_read(csrc, target, sizeof(target)) || !os_symlink_create(target, cdst)) {
                    ok = 0;
                    break;
                }
                if (items) (*items)++;
            } else if (entry.is_dir) {
                if (!os_dir_ensure(cdst)) {
                    ok = 0;
                    break;
                }
                if (sp >= TM_INDEX_DEPTH_MAX + 2) {
                    ok = 0;
                    break;
                }
                cstr_fmt(stack[sp].src, sizeof(stack[sp].src), "%s", csrc);
                cstr_fmt(stack[sp].dst, sizeof(stack[sp].dst), "%s", cdst);
                sp++;
                if (items) (*items)++;
            } else if (entry.is_file) {
                if (!fo_copy_file(csrc, cdst, progress)) {
                    ok = 0;
                    break;
                }
                if (items) (*items)++;
            }
        }
        os_dir_close(dir);
    }
    os_mem_free(stack);
    if (!ok) os_dir_remove_tree(dst);
    return ok;
}

static i32 fo_remove_path(const char *path) {
    OsStat st;
    if (!os_lstat(path, &st)) return !os_file_exists(path);
    if (st.is_dir && !st.is_symlink) return os_dir_remove_tree(path) ? 1 : 0;
    return os_file_remove(path);
}

static i32 fo_move_noreplace(const char *src, const char *dst, u64 *bytes, u32 *items) {
    if (os_file_exists(dst)) return 0;
    if (os_file_rename_noreplace(src, dst)) {
        OsStat st;
        if (os_lstat(src, &st)) {
            if (bytes && st.is_file && !st.is_symlink) *bytes += st.size;
            if (items) (*items)++;
        }
        return 1;
    }
    if (os_file_exists(dst)) return 0;
    OsStat st;
    if (!os_lstat(src, &st)) return 0;
    if (bytes && st.is_file && !st.is_symlink) *bytes += st.size;
    if (!fo_copy_path(src, dst, bytes, items)) return 0;
    if (!fo_remove_path(src)) {
        /* Keep the copy; report failure so the journal is not written. */
        return 0;
    }
    return 1;
}

static void fo_set_status_locked(u64 id, u32 kind, u32 state, i32 err, const char *msg) {
    FoSlot *slot = NULL;
    for (u32 i = 0; i < FO_SLOT_MAX; ++i) {
        if (g_ops.slots[i].id == id && id != 0) {
            slot = &g_ops.slots[i];
            break;
        }
    }
    if (!slot) {
        slot = &g_ops.slots[g_ops.slot_head % FO_SLOT_MAX];
        g_ops.slot_head++;
        MemoryZeroStruct(slot);
        slot->id = id;
        slot->status.id = id;
        slot->status.kind = kind;
    }
    slot->status.state = state;
    slot->status.error_code = err;
    if (msg) cstr_fmt(slot->status.message, sizeof(slot->status.message), "%s", msg);
    slot->status.can_undo = (i32)g_ops.journal.undo_count;
    slot->status.can_redo = (i32)g_ops.journal.redo_count;
}

static void fo_push_undo_locked(const char *from, const char *to) {
    if (g_ops.journal.undo_count >= FO_UNDO_MAX) {
        MemoryMove(&g_ops.journal.undo[0], &g_ops.journal.undo[1],
                   sizeof(FoUndoRec) * (FO_UNDO_MAX - 1));
        g_ops.journal.undo_count = FO_UNDO_MAX - 1;
    }
    FoUndoRec *rec = &g_ops.journal.undo[g_ops.journal.undo_count++];
    cstr_fmt(rec->from, sizeof(rec->from), "%s", from);
    cstr_fmt(rec->to, sizeof(rec->to), "%s", to);
    g_ops.journal.redo_count = 0;
}

static i32 fo_execute(FileOpRequest *req, u64 id, char *err, usize err_cap, i64 *out_pid) {
    err[0] = '\0';
    if (!g_ops.root_valid) {
        cstr_fmt(err, err_cap, "no root open");
        return 0;
    }
    char src[TM_INDEX_PATH_MAX];
    char dst[TM_INDEX_PATH_MAX];
    char base[512];

    switch (req->kind) {
        case TM_FILEOP_MOVE: {
            if (!fo_resolve(req->src, src, sizeof(src))) {
                cstr_fmt(err, err_cap, "invalid source path");
                return 0;
            }
            if (!req->dst[0] || cstr_eq(req->dst, ".")) {
                fo_lock();
                cstr_fmt(dst, sizeof(dst), "%s", g_ops.root);
                fo_unlock();
            } else if (!fo_resolve(req->dst, dst, sizeof(dst))) {
                cstr_fmt(err, err_cap, "invalid destination path");
                return 0;
            }
            OsStat dst_st;
            if (!os_stat(dst, &dst_st) || !dst_st.is_dir) {
                cstr_fmt(err, err_cap, "destination is not a directory");
                return 0;
            }
            cstr_fmt(base, sizeof(base), "%s", fo_base_of(src));
            char final_path[TM_INDEX_PATH_MAX];
            if (cstr_fmt(final_path, sizeof(final_path), "%s/%s", dst, base) >= sizeof(final_path)) {
                cstr_fmt(err, err_cap, "destination path too long");
                return 0;
            }
            if (cstr_eq(src, final_path)) {
                cstr_fmt(err, err_cap, "source and destination are the same");
                return 0;
            }
            if (cstr_starts_with(final_path, src) && final_path[cstr_len(src)] == '/') {
                cstr_fmt(err, err_cap, "cannot move a directory into itself");
                return 0;
            }
            if (os_file_exists(final_path)) {
                cstr_fmt(err, err_cap, "destination already exists");
                return 0;
            }
            if (!fo_move_noreplace(src, final_path, NULL, NULL)) {
                cstr_fmt(err, err_cap, "move failed");
                return 0;
            }
            fo_lock();
            fo_push_undo_locked(src, final_path);
            fo_unlock();
            return 1;
        }
        case TM_FILEOP_RENAME: {
            if (!fo_resolve(req->src, src, sizeof(src))) {
                cstr_fmt(err, err_cap, "invalid source path");
                return 0;
            }
            if (!req->dst[0] || cstr_find(req->dst, "/") || cstr_find(req->dst, "\\") ||
                cstr_eq(req->dst, ".") || cstr_eq(req->dst, "..")) {
                cstr_fmt(err, err_cap, "invalid new name");
                return 0;
            }
            char parent[TM_INDEX_PATH_MAX];
            if (!fo_dir_of(src, parent, sizeof(parent))) {
                cstr_fmt(err, err_cap, "invalid source parent");
                return 0;
            }
            if (cstr_fmt(dst, sizeof(dst), "%s/%s", parent, req->dst) >= sizeof(dst)) {
                cstr_fmt(err, err_cap, "destination path too long");
                return 0;
            }
            if (cstr_eq(src, dst)) {
                cstr_fmt(err, err_cap, "name unchanged");
                return 0;
            }
            if (os_file_exists(dst)) {
                cstr_fmt(err, err_cap, "destination already exists");
                return 0;
            }
            if (!fo_move_noreplace(src, dst, NULL, NULL)) {
                cstr_fmt(err, err_cap, "rename failed");
                return 0;
            }
            fo_lock();
            fo_push_undo_locked(src, dst);
            fo_unlock();
            return 1;
        }
        case TM_FILEOP_TRASH: {
            if (!fo_resolve(req->src, src, sizeof(src))) {
                cstr_fmt(err, err_cap, "invalid source path");
                return 0;
            }
            cstr_fmt(base, sizeof(base), "%s", fo_base_of(src));
            char trash_dir[OS_PATH_MAX];
            if (cstr_fmt(trash_dir, sizeof(trash_dir), "%s/trash/%llu",
                         g_ops.dir, (u64)id) >= sizeof(trash_dir) ||
                !os_dir_ensure(trash_dir)) {
                cstr_fmt(err, err_cap, "cannot create trash entry");
                return 0;
            }
            if (cstr_fmt(dst, sizeof(dst), "%s/%s", trash_dir, base) >= sizeof(dst)) {
                cstr_fmt(err, err_cap, "trash path too long");
                return 0;
            }
            if (!fo_move_noreplace(src, dst, NULL, NULL)) {
                cstr_fmt(err, err_cap, "move to trash failed");
                return 0;
            }
            fo_lock();
            fo_push_undo_locked(src, dst);
            fo_unlock();
            return 1;
        }
        case TM_FILEOP_DELETE_PERMANENT: {
            if (!fo_resolve(req->src, src, sizeof(src))) {
                cstr_fmt(err, err_cap, "invalid source path");
                return 0;
            }
            if (!os_file_exists(src)) {
                cstr_fmt(err, err_cap, "path does not exist");
                return 0;
            }
            if (!fo_remove_path(src)) {
                cstr_fmt(err, err_cap, "delete failed");
                return 0;
            }
            return 1;
        }
        case TM_FILEOP_MKDIR: {
            if (!fo_resolve(req->src, src, sizeof(src))) {
                cstr_fmt(err, err_cap, "invalid directory path");
                return 0;
            }
            if (os_file_exists(src)) {
                cstr_fmt(err, err_cap, "destination already exists");
                return 0;
            }
            if (!os_file_mkdir(src)) {
                cstr_fmt(err, err_cap, "mkdir failed");
                return 0;
            }
            return 1;
        }
        case TM_FILEOP_LAUNCH: {
            if (!fo_resolve(req->src, src, sizeof(src))) {
                cstr_fmt(err, err_cap, "invalid executable path");
                return 0;
            }
            OsStat st;
            if (!os_stat(src, &st) || !st.is_file) {
                cstr_fmt(err, err_cap, "not a regular file");
                return 0;
            }
            if (!os_file_executable(src)) {
                cstr_fmt(err, err_cap, "file is not executable");
                return 0;
            }
            char parent[TM_INDEX_PATH_MAX];
            if (!fo_dir_of(src, parent, sizeof(parent))) {
                cstr_fmt(err, err_cap, "invalid executable directory");
                return 0;
            }
            const char *argv[2] = { src, NULL };
            char spawn_err[160];
            i64 pid = os_spawn_detached_cwd(src, parent, argv, spawn_err, sizeof(spawn_err));
            if (pid < 0) {
                cstr_fmt(err, err_cap, "%s", spawn_err[0] ? spawn_err : "launch failed");
                return 0;
            }
            if (out_pid) *out_pid = pid;
            return 1;
        }
        case TM_FILEOP_UNDO: {
            fo_lock();
            if (g_ops.journal.undo_count == 0) {
                fo_unlock();
                cstr_fmt(err, err_cap, "nothing to undo");
                return 0;
            }
            FoUndoRec rec = g_ops.journal.undo[g_ops.journal.undo_count - 1];
            fo_unlock();
            if (!fo_path_known(rec.to) || !fo_path_inside_root(rec.from)) {
                cstr_fmt(err, err_cap, "undo path outside root");
                return 0;
            }
            if (os_file_exists(rec.from)) {
                cstr_fmt(err, err_cap, "original path is occupied");
                return 0;
            }
            OsStat parent_st;
            char parent[TM_INDEX_PATH_MAX];
            if (!fo_dir_of(rec.from, parent, sizeof(parent)) || !os_stat(parent, &parent_st) ||
                !parent_st.is_dir) {
                cstr_fmt(err, err_cap, "original parent missing");
                return 0;
            }
            if (!fo_move_noreplace(rec.to, rec.from, NULL, NULL)) {
                cstr_fmt(err, err_cap, "undo move failed");
                return 0;
            }
            fo_lock();
            g_ops.journal.undo_count--;
            if (g_ops.journal.redo_count < FO_UNDO_MAX) {
                g_ops.journal.redo[g_ops.journal.redo_count++] = rec;
            }
            fo_unlock();
            return 1;
        }
        case TM_FILEOP_REDO: {
            fo_lock();
            if (g_ops.journal.redo_count == 0) {
                fo_unlock();
                cstr_fmt(err, err_cap, "nothing to redo");
                return 0;
            }
            FoUndoRec rec = g_ops.journal.redo[g_ops.journal.redo_count - 1];
            fo_unlock();
            if (!fo_path_inside_root(rec.from) || !fo_path_known(rec.to)) {
                cstr_fmt(err, err_cap, "redo path outside root");
                return 0;
            }
            if (os_file_exists(rec.to)) {
                cstr_fmt(err, err_cap, "destination is occupied");
                return 0;
            }
            char parent[TM_INDEX_PATH_MAX];
            if (!fo_dir_of(rec.to, parent, sizeof(parent)) || !os_dir_ensure(parent)) {
                cstr_fmt(err, err_cap, "redo destination unavailable");
                return 0;
            }
            if (!fo_move_noreplace(rec.from, rec.to, NULL, NULL)) {
                cstr_fmt(err, err_cap, "redo move failed");
                return 0;
            }
            fo_lock();
            g_ops.journal.redo_count--;
            if (g_ops.journal.undo_count < FO_UNDO_MAX) {
                g_ops.journal.undo[g_ops.journal.undo_count++] = rec;
            }
            fo_unlock();
            return 1;
        }
        case TM_FILEOP_EMPTY_TRASH: {
            char trash_dir[OS_PATH_MAX];
            if (cstr_fmt(trash_dir, sizeof(trash_dir), "%s/trash", g_ops.dir) >= sizeof(trash_dir)) {
                cstr_fmt(err, err_cap, "trash path too long");
                return 0;
            }
            if (os_file_exists(trash_dir) && !os_dir_remove_tree(trash_dir)) {
                cstr_fmt(err, err_cap, "empty trash failed");
                return 0;
            }
            fo_lock();
            /* Undo entries pointing into the trash can no longer be restored. */
            u32 keep = 0;
            for (u32 i = 0; i < g_ops.journal.undo_count; ++i) {
                if (!cstr_starts_with(g_ops.journal.undo[i].to, trash_dir)) {
                    g_ops.journal.undo[keep++] = g_ops.journal.undo[i];
                }
            }
            g_ops.journal.undo_count = keep;
            fo_unlock();
            return 1;
        }
        default:
            cstr_fmt(err, err_cap, "unknown operation");
            return 0;
    }
}

static void fo_audit_append(const FileOpRequest *req, i32 ok, const char *msg) {
    if (!g_ops.dir[0] || !req) return;
    char path[OS_PATH_MAX];
    if (cstr_fmt(path, sizeof(path), "%s/audit.log", g_ops.dir) >= (i32)sizeof(path)) return;
    OsStat st;
    if (os_stat(path, &st) && st.size > 1024u * 1024u) {
        char old[OS_PATH_MAX];
        if (cstr_fmt(old, sizeof(old), "%s/audit.old.log", g_ops.dir) < (i32)sizeof(old)) {
            os_file_remove(old);
            os_file_rename(path, old);
        }
    }
    i32 h = os_file_open_append(path, 0);
    if (h < 0) return;
    char line[1200];
    cstr_fmt(line, sizeof(line), "%lld kind=%d ok=%d src=%s dst=%s msg=%s\n",
             (i64)os_wall_unix_sec(), req->kind, ok, req->src, req->dst, msg ? msg : "");
    os_file_write_handle(h, line, (usize)cstr_len(line));
    os_file_close_handle(h);
}

static void fo_worker_thread(void *arg) {
    (void)arg;
    u8 *unused = NULL;
    (void)unused;
    for (;;) {
        FoJob job;
        MemoryZeroStruct(&job);
        fo_lock();
        while (g_ops.q_count == 0 && !g_ops.stop) {
            if (g_ops.cond) os_cond_wait(g_ops.cond, g_ops.mu);
            else break;
        }
        if (g_ops.stop && g_ops.q_count == 0) {
            fo_unlock();
            break;
        }
        if (g_ops.q_count == 0) {
            fo_unlock();
            continue;
        }
        job = g_ops.queue[g_ops.q_head];
        g_ops.q_head = (g_ops.q_head + 1) % FO_QUEUE_MAX;
        g_ops.q_count--;
        fo_unlock();

        char err[192];
        err[0] = '\0';
        i64 pid = 0;
        u64 start_ns = os_now_ns();
        i32 ok = fo_execute(&job.req, job.id, err, sizeof(err), &pid);
        (void)start_ns;
        fo_lock();
        u32 kind = ok ? (u32)job.req.kind : (u32)job.req.kind;
        fo_set_status_locked(job.id, kind, ok ? TM_FILEOP_STATE_DONE : TM_FILEOP_STATE_FAILED,
                             ok ? 0 : 3, ok ? "" : err);
        for (u32 i = 0; i < FO_SLOT_MAX; ++i) {
            if (g_ops.slots[i].id == job.id) {
                g_ops.slots[i].status.pid = pid > 1 ? pid : 0;
                break;
            }
        }
        if (ok) {
            fo_journal_save_locked();
            if (job.req.kind != TM_FILEOP_LAUNCH) g_ops.revision++;
        }
        fo_audit_append(&job.req, ok, ok ? "" : err);
        g_ops.dirty = 1;
        if (g_ops.cond) os_cond_broadcast(g_ops.cond);
        fo_unlock();
        if (ok && job.req.kind != TM_FILEOP_LAUNCH) {
            fs_index_api()->request_rescan();
        }
    }
}

static u64 fo_submit(const FileOpRequest *req) {
    if (!g_ops.ready || !req) return 0;
    if (req->kind < TM_FILEOP_MOVE || req->kind > TM_FILEOP_EMPTY_TRASH) return 0;
    u64 id = 0;
    fo_lock();
    if (g_ops.q_count >= FO_QUEUE_MAX) {
        fo_unlock();
        return 0;
    }
    id = ++g_ops.next_id;
    if (id == 0) id = ++g_ops.next_id;
    FoJob *job = &g_ops.queue[(g_ops.q_head + g_ops.q_count) % FO_QUEUE_MAX];
    MemoryZeroStruct(job);
    job->id = id;
    job->req = *req;
    g_ops.q_count++;
    g_ops.latest_id = id;
    fo_set_status_locked(id, (u32)req->kind, TM_FILEOP_STATE_RUNNING, 0, "");
    if (g_ops.cond) os_cond_broadcast(g_ops.cond);
    fo_unlock();
    return id;
}

static i32 fo_status(u64 id, FileOpStatus *out) {
    if (!g_ops.ready || !out || id == 0) return 0;
    i32 found = 0;
    fo_lock();
    for (u32 i = 0; i < FO_SLOT_MAX; ++i) {
        if (g_ops.slots[i].id == id) {
            *out = g_ops.slots[i].status;
            out->can_undo = (i32)g_ops.journal.undo_count;
            out->can_redo = (i32)g_ops.journal.redo_count;
            found = 1;
            break;
        }
    }
    fo_unlock();
    return found;
}

static u64 fo_latest_id(void) {
    u64 id = 0;
    fo_lock();
    id = g_ops.latest_id;
    fo_unlock();
    return id;
}

static u64 fo_journal_op(i32 kind) {
    FileOpRequest req;
    MemoryZeroStruct(&req);
    req.kind = kind;
    return fo_submit(&req);
}

static u64 fo_undo(void) {
    return fo_journal_op(TM_FILEOP_UNDO);
}

static u64 fo_redo(void) {
    return fo_journal_op(TM_FILEOP_REDO);
}

static i32 fo_can_undo(void) {
    i32 n = 0;
    fo_lock();
    n = (i32)g_ops.journal.undo_count;
    fo_unlock();
    return n;
}

static i32 fo_can_redo(void) {
    i32 n = 0;
    fo_lock();
    n = (i32)g_ops.journal.redo_count;
    fo_unlock();
    return n;
}

static i32 fo_available(void) {
    return g_ops.ready;
}

static u64 fo_revision(void) {
    u64 rev = 0;
    fo_lock();
    rev = g_ops.revision;
    fo_unlock();
    return rev;
}

static FileOpsAPI g_file_ops_api = {
    .api_version = 1u,
    .struct_size = (u32)sizeof(FileOpsAPI),
    .submit = fo_submit,
    .status = fo_status,
    .latest_id = fo_latest_id,
    .undo = fo_undo,
    .redo = fo_redo,
    .can_undo = fo_can_undo,
    .can_redo = fo_can_redo,
    .available = fo_available,
    .revision = fo_revision,
};

const FileOpsAPI *file_ops_api(void) {
    return &g_file_ops_api;
}

void file_ops_set_root(const char *root) {
    if (!g_ops.ready) return;
    fo_lock();
    if (root && root[0]) {
        cstr_fmt(g_ops.root, sizeof(g_ops.root), "%s", root);
        g_ops.root_valid = 1;
    } else {
        g_ops.root[0] = '\0';
        g_ops.root_valid = 0;
    }
    fo_unlock();
}

i32 file_ops_can_launch(const char *relpath) {
    if (!g_ops.ready || !g_ops.root_valid || !relpath) return 0;
    char src[TM_INDEX_PATH_MAX];
    fo_lock();
    i32 ok = fo_resolve(relpath, src, sizeof(src));
    fo_unlock();
    if (!ok) return 0;
    OsStat st;
    if (!os_stat(src, &st) || !st.is_file) return 0;
    return os_file_executable(src) ? 1 : 0;
}

void file_ops_init(const char *app_name) {
    if (g_ops.ready) return;
    MemoryZeroStruct(&g_ops);
    g_ops.mu = os_mutex_create();
    g_ops.cond = os_cond_create();
    if (!g_ops.mu || !g_ops.cond) return;
    if (!app_name || !app_name[0] || !os_app_data_dir(app_name, g_ops.dir, sizeof(g_ops.dir))) {
        os_mutex_destroy(g_ops.mu);
        os_cond_destroy(g_ops.cond);
        MemoryZeroStruct(&g_ops);
        return;
    }
    fo_journal_load();
    g_ops.ready = 1;
    g_ops.thread = os_thread_spawn(fo_worker_thread, NULL);
    if (!g_ops.thread) {
        g_ops.ready = 0;
        os_mutex_destroy(g_ops.mu);
        os_cond_destroy(g_ops.cond);
        MemoryZeroStruct(&g_ops);
    }
}

void file_ops_shutdown(void) {
    if (!g_ops.ready) return;
    fo_lock();
    g_ops.stop = 1;
    if (g_ops.cond) os_cond_broadcast(g_ops.cond);
    fo_unlock();
    if (g_ops.thread) os_thread_join(g_ops.thread);
    fo_lock();
    fo_journal_save_locked();
    fo_unlock();
    g_ops.ready = 0;
    if (g_ops.mu) os_mutex_destroy(g_ops.mu);
    if (g_ops.cond) os_cond_destroy(g_ops.cond);
    MemoryZeroStruct(&g_ops);
}

i32 file_ops_needs_redraw(void) {
    i32 dirty = 0;
    fo_lock();
    dirty = g_ops.dirty;
    g_ops.dirty = 0;
    fo_unlock();
    return dirty;
}

const char *file_ops_dir(void) {
    return g_ops.dir;
}
