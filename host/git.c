#include "git.h"
#include "os.h"
#include "fastc_prof.h"


enum {
    GIT_COMMAND_TIMEOUT_MS = 3000,
    GIT_COMMAND_MAX_BYTES = 4 * 1024 * 1024,
    GIT_LOG_COMMIT_LIMIT = 500,
    GIT_INITIAL_TABLE_CAP = 1024,
};

typedef struct {
    u64 path_hash;
    unsigned path_offset;
    unsigned short path_length;
    unsigned char occupied;
    unsigned char status;
    unsigned short commits;
    unsigned short author_index;
    unsigned short lines_added;
    unsigned short lines_deleted;
    unsigned last_commit;
} GitPathEntry;

typedef struct {
    u64 sequence;
    char root[1024];
    int available;
    char branch[64];
    unsigned snapshot_time;
    int author_count;
    char authors[PROJECT_GIT_AUTHORS_MAX][48];
    GitPathEntry *entries;
    unsigned table_capacity;
    unsigned entry_count;
    char *path_pool;
    usize path_pool_used;
    usize path_pool_capacity;
} GitSnapshot;

typedef struct {
    char root[1024];
} GitRootRequest;

typedef struct {
    char root[1024];
    char target[1024];
} GitDiffRequest;

static OsMutex *git_mutex = NULL;
static OsAsyncWorker *git_worker = NULL;
static char requested_root[1024];
static GitSnapshot published_snapshot;

typedef struct {
    u64 sequence;
    char root[1024];
    char target[1024];
    int truncated;
    unsigned length;
    char text[PROJECT_DIFF_MAX + 1];
} GitDiffSnapshot;

static OsMutex *git_diff_mutex = NULL;
static OsAsyncWorker *git_diff_worker = NULL;
static char requested_diff_root[1024];
static char requested_diff_target[1024];
static GitDiffSnapshot published_diff;

static u64 hash_bytes(const char *bytes, usize length) {
    return hash64_bytes(bytes, (isize)length);
}

static void snapshot_free(GitSnapshot *snapshot) {
    if (!snapshot) return;
    os_mem_free(snapshot->entries);
    os_mem_free(snapshot->path_pool);
    MemoryZero(snapshot, sizeof *snapshot);
}

static int snapshot_init_table(GitSnapshot *snapshot, unsigned capacity) {
    snapshot->entries = (GitPathEntry *)os_mem_calloc(capacity, sizeof(GitPathEntry));
    snapshot->path_pool_capacity = 65536;
    snapshot->path_pool = (char *)os_mem_alloc(snapshot->path_pool_capacity);
    if (!snapshot->entries || !snapshot->path_pool) {
        snapshot_free(snapshot);
        return 0;
    }
    snapshot->table_capacity = capacity;
    snapshot->entry_count = 0;
    snapshot->path_pool_used = 0;
    return 1;
}

static int snapshot_grow_table(GitSnapshot *snapshot) {
    OS_ASSERT(snapshot->table_capacity <= (1u << 28), "git snapshot table capacity overflow");
    unsigned new_capacity = snapshot->table_capacity * 2u;
    GitPathEntry *new_entries = (GitPathEntry *)os_mem_calloc(new_capacity, sizeof(GitPathEntry));
    OS_ASSERT(new_entries != NULL, "git snapshot table allocation failed");
    unsigned mask = new_capacity - 1;
    for (unsigned index = 0; index < snapshot->table_capacity; ++index) {
        GitPathEntry *entry = &snapshot->entries[index];
        if (!entry->occupied) continue;
        unsigned slot = (unsigned)(entry->path_hash & mask);
        while (new_entries[slot].occupied) slot = (slot + 1) & mask;
        new_entries[slot] = *entry;
    }
    os_mem_free(snapshot->entries);
    snapshot->entries = new_entries;
    snapshot->table_capacity = new_capacity;
    return 1;
}

static int snapshot_append_path(GitSnapshot *snapshot, const char *path, usize length, unsigned *out_offset) {
    usize needed = snapshot->path_pool_used + length + 1;
    if (needed > snapshot->path_pool_capacity) {
        usize new_capacity = snapshot->path_pool_capacity * 2;
        while (new_capacity < needed) new_capacity *= 2;
        char *grown = (char *)os_mem_realloc(snapshot->path_pool, new_capacity);
        OS_ASSERT(grown != NULL, "git snapshot path pool allocation failed");
        snapshot->path_pool = grown;
        snapshot->path_pool_capacity = new_capacity;
    }
    *out_offset = (unsigned)snapshot->path_pool_used;
    MemoryCopy(snapshot->path_pool + snapshot->path_pool_used, path, length);
    snapshot->path_pool[snapshot->path_pool_used + length] = '\0';
    snapshot->path_pool_used = needed;
    return 1;
}

static GitPathEntry *snapshot_find_or_insert(GitSnapshot *snapshot, const char *path, usize length) {
    if (!snapshot || !snapshot->entries || !path || length == 0 || length >= 1024) return NULL;
    if ((snapshot->entry_count + 1) * 2 >= snapshot->table_capacity) {
        if (!snapshot_grow_table(snapshot)) return NULL;
    }
    u64 path_hash = hash_bytes(path, length);
    unsigned mask = snapshot->table_capacity - 1;
    unsigned slot = (unsigned)(path_hash & mask);
    for (unsigned probe = 0; probe < snapshot->table_capacity; ++probe) {
        GitPathEntry *entry = &snapshot->entries[slot];
        if (!entry->occupied) {
            unsigned path_offset = 0;
            if (!snapshot_append_path(snapshot, path, length, &path_offset)) return NULL;
            entry->occupied = 1;
            entry->path_hash = path_hash;
            entry->path_offset = path_offset;
            entry->path_length = (unsigned short)length;
            snapshot->entry_count++;
            return entry;
        }
        if (entry->path_hash == path_hash &&
            entry->path_length == length &&
            MemoryMatch(snapshot->path_pool + entry->path_offset, path, length)) {
            return entry;
        }
        slot = (slot + 1) & mask;
    }
    return NULL;
}

static const GitPathEntry *snapshot_lookup(const GitSnapshot *snapshot, const char *path, usize length) {
    if (!snapshot || !snapshot->entries || snapshot->table_capacity == 0 || !path || length == 0)
        return NULL;
    u64 path_hash = hash_bytes(path, length);
    unsigned mask = snapshot->table_capacity - 1;
    unsigned slot = (unsigned)(path_hash & mask);
    for (unsigned probe = 0; probe < snapshot->table_capacity; ++probe) {
        const GitPathEntry *entry = &snapshot->entries[slot];
        if (!entry->occupied) return NULL;
        if (entry->path_hash == path_hash &&
            entry->path_length == length &&
            MemoryMatch(snapshot->path_pool + entry->path_offset, path, length)) {
            return entry;
        }
        slot = (slot + 1) & mask;
    }
    return NULL;
}

static unsigned short snapshot_intern_author(GitSnapshot *snapshot, const char *name, usize length) {
    if (!name || length == 0) return 0;
    if (length >= sizeof(snapshot->authors[0])) length = sizeof(snapshot->authors[0]) - 1;
    for (int index = 0; index < snapshot->author_count; ++index) {
        if ((usize)cstr_len(snapshot->authors[index]) == length &&
            MemoryMatch(snapshot->authors[index], name, length)) {
            return (unsigned short)(index + 1);
        }
    }
    if (snapshot->author_count >= PROJECT_GIT_AUTHORS_MAX) return 0;
    int slot = snapshot->author_count++;
    MemoryCopy(snapshot->authors[slot], name, length);
    snapshot->authors[slot][length] = '\0';
    return (unsigned short)(slot + 1);
}

static int run_git_command(const char *const arguments[],
                           char **out_buffer, usize *out_length,
                           usize max_bytes, int timeout_milliseconds) {
    static const char *const git_env[] = {
        "GIT_TERMINAL_PROMPT=0",
        "GIT_ASKPASS=/bin/false",
        NULL
    };
    u8 *buf = NULL;
    i32 exit_code = -1;
    if (!os_exec_capture(NULL, arguments, git_env,
                         (u32)(timeout_milliseconds > 0 ? timeout_milliseconds : 1000),
                         max_bytes, &buf, out_length, &exit_code)) {
        *out_buffer = NULL;
        *out_length = 0;
        return -1;
    }
    *out_buffer = (char *)buf;
    return (int)exit_code;
}

static unsigned char status_priority(unsigned char status) {
    switch (status) {
        case PROJECT_GIT_CONFLICT:  return 4;
        case PROJECT_GIT_MODIFIED:  return 3;
        case PROJECT_GIT_ADDED:     return 2;
        case PROJECT_GIT_UNTRACKED: return 1;
        default:                    return 0;
    }
}

static unsigned char classify_porcelain_status(char index_code, char worktree_code) {
    if (index_code == 'U' || worktree_code == 'U' ||
        (index_code == 'A' && worktree_code == 'A') ||
        (index_code == 'D' && worktree_code == 'D'))
        return PROJECT_GIT_CONFLICT;
    if (index_code == '?' && worktree_code == '?')
        return PROJECT_GIT_UNTRACKED;
    if (index_code == '!' && worktree_code == '!')
        return PROJECT_GIT_NONE;
    if (index_code == 'A' && worktree_code == ' ')
        return PROJECT_GIT_ADDED;
    if (index_code != ' ' || worktree_code != ' ')
        return PROJECT_GIT_MODIFIED;
    return PROJECT_GIT_NONE;
}

static const char *strip_repo_prefix(const char *path, usize *length,
                                     const char *prefix, usize prefix_length) {
    if (prefix_length == 0) return path;
    if (*length <= prefix_length || !MemoryMatch(path, prefix, prefix_length)) return NULL;
    *length -= prefix_length;
    return path + prefix_length;
}

static void parse_status_output(GitSnapshot *snapshot, const char *data, usize length,
                                const char *prefix, usize prefix_length) {
    usize cursor = 0;
    while (cursor < length) {
        usize record_start = cursor;
        while (cursor < length && data[cursor] != '\0') cursor++;
        usize record_length = cursor - record_start;
        if (cursor < length) cursor++;
        if (record_length < 4 || data[record_start + 2] != ' ') continue;

        char index_code = data[record_start];
        char worktree_code = data[record_start + 1];
        const char *raw_path = data + record_start + 3;
        usize raw_length = record_length - 3;

        /* Rename and copy entries carry a second NUL-terminated source path. */
        if (index_code == 'R' || index_code == 'C' || worktree_code == 'R' || worktree_code == 'C') {
            while (cursor < length && data[cursor] != '\0') cursor++;
            if (cursor < length) cursor++;
        }

        unsigned char status = classify_porcelain_status(index_code, worktree_code);
        if (status == PROJECT_GIT_NONE) continue;

        usize rel_length = raw_length;
        const char *rel_path = strip_repo_prefix(raw_path, &rel_length, prefix, prefix_length);
        if (!rel_path || rel_length == 0) continue;

        GitPathEntry *entry = snapshot_find_or_insert(snapshot, rel_path, rel_length);
        if (entry && status_priority(status) > status_priority(entry->status)) {
            entry->status = status;
        }
    }
}

static void parse_log_output(GitSnapshot *snapshot, const char *data, usize length,
                             const char *prefix, usize prefix_length) {
    unsigned current_timestamp = 0;
    unsigned short current_author = 0;
    usize cursor = 0;

    while (cursor < length) {
        usize token_start = cursor;
        while (cursor < length && data[cursor] != '\0') cursor++;
        usize token_length = cursor - token_start;
        if (cursor < length) cursor++;

        while (token_length > 0 && (data[token_start] == '\n' || data[token_start] == '\r')) {
            token_start++;
            token_length--;
        }
        if (token_length == 0) continue;

        if (data[token_start] == '\x1e') {
            const char *header = data + token_start + 1;
            usize header_length = token_length - 1;
            const char *tab = (const char *)mem_find_byte(header, '\t', header_length);
            u64 parsed_time = cstr_parse_u64_prefix(header, 10, NULL);
            current_timestamp = parsed_time > 0xffffffffULL ? 0xffffffffu : (unsigned)parsed_time;
            if (tab) {
                const char *author = tab + 1;
                usize author_length = (usize)((header + header_length) - author);
                current_author = snapshot_intern_author(snapshot, author, author_length);
            } else {
                current_author = 0;
            }
            continue;
        }

        usize rel_length = token_length;
        const char *rel_path = strip_repo_prefix(data + token_start, &rel_length, prefix, prefix_length);
        if (!rel_path || rel_length == 0) continue;

        GitPathEntry *entry = snapshot_find_or_insert(snapshot, rel_path, rel_length);
        if (!entry) continue;
        if (entry->commits < 65535u) entry->commits++;
        if (entry->last_commit == 0 || current_timestamp > entry->last_commit) {
            entry->last_commit = current_timestamp;
            if (current_author != 0) entry->author_index = current_author;
        }
    }
}

static void parse_numstat_output(GitSnapshot *snapshot, const char *output, usize length,
                                 const char *prefix, usize prefix_length) {
    usize pos = 0;
    while (pos < length) {
        const char *record = output + pos;
        const char *nul = (const char *)mem_find_byte(record, '\0', length - pos);
        usize rec_len = nul ? (usize)(nul - record) : (length - pos);
        pos = nul ? (usize)(nul - output) + 1 : length;
        if (rec_len < 4) continue;

        const char *tab1 = (const char *)mem_find_byte(record, '\t', rec_len);
        if (!tab1) continue;
        const char *tab2 = (const char *)mem_find_byte(tab1 + 1, '\t', rec_len - (usize)(tab1 + 1 - record));
        if (!tab2) continue;

        u64 added = 0, deleted = 0;
        if (record[0] != '-') added = cstr_parse_u64_prefix(record, 10, NULL);
        if (tab1[1] != '-') deleted = cstr_parse_u64_prefix(tab1 + 1, 10, NULL);

        const char *path = tab2 + 1;
        usize path_len = rec_len - (usize)(path - record);
        /* Rename format under -z: "<add>\t<del>\t\0<old>\0<new>\0". */
        if (path_len == 0) {
            if (pos >= length) break;
            const char *old_nul = (const char *)mem_find_byte(output + pos, '\0', length - pos);
            pos = old_nul ? (usize)(old_nul - output) + 1 : length;
            if (pos >= length) break;
            const char *new_path = output + pos;
            const char *new_nul = (const char *)mem_find_byte(new_path, '\0', length - pos);
            path = new_path;
            path_len = new_nul ? (usize)(new_nul - new_path) : (length - pos);
            pos = new_nul ? (usize)(new_nul - output) + 1 : length;
        }

        if (prefix_length > 0) {
            if (path_len <= prefix_length || !MemoryMatch(path, prefix, prefix_length)) continue;
            path += prefix_length;
            path_len -= prefix_length;
        }
        if (path_len == 0) continue;

        GitPathEntry *entry = snapshot_find_or_insert(snapshot, path, path_len);
        if (!entry) continue;
        unsigned sum_add = (unsigned)entry->lines_added + (unsigned)(added > 65535ul ? 65535ul : added);
        unsigned sum_del = (unsigned)entry->lines_deleted + (unsigned)(deleted > 65535ul ? 65535ul : deleted);
        entry->lines_added = sum_add > 65535u ? 65535u : (unsigned short)sum_add;
        entry->lines_deleted = sum_del > 65535u ? 65535u : (unsigned short)sum_del;
    }
}

static void scan_git_repository(const char *root, GitSnapshot *snapshot) {
    fastc_prof_begin("git_scan_repo");
    MemoryZero(snapshot, sizeof *snapshot);
    cstr_fmt(snapshot->root, sizeof snapshot->root, "%s", root);
    i64 wall_now = os_wall_unix_sec();
    snapshot->snapshot_time = wall_now > 0 ? (unsigned)wall_now : 0;

    char *output = NULL;
    usize output_length = 0;
    const char *rev_args[] = {
        "git", "--no-optional-locks", "-C", root,
        "rev-parse", "--show-toplevel", "--show-prefix", NULL
    };
    int exit_code = run_git_command(rev_args, &output, &output_length, 8192, GIT_COMMAND_TIMEOUT_MS);
    if (exit_code != 0 || !output || output_length == 0) {
        os_mem_free(output);
        fastc_prof_end();
        return;
    }

    char prefix[1024] = "";
    const char *first_newline = cstr_find_char(output, '\n');
    if (first_newline) {
        const char *prefix_start = first_newline + 1;
        const char *second_newline = cstr_find_char(prefix_start, '\n');
        usize prefix_len = second_newline ? (usize)(second_newline - prefix_start) : (usize)cstr_len(prefix_start);
        if (prefix_len < sizeof prefix) {
            MemoryCopy(prefix, prefix_start, prefix_len);
            prefix[prefix_len] = '\0';
        }
    }
    os_mem_free(output);

    if (!snapshot_init_table(snapshot, GIT_INITIAL_TABLE_CAP)) {
        fastc_prof_end();
        return;
    }
    snapshot->available = 1;

    /* Read branch name (works for unborn HEAD too) or short commit hash when detached. */
    const char *branch_args[] = {
        "git", "--no-optional-locks", "-C", root,
        "symbolic-ref", "--short", "HEAD", NULL
    };
    if (run_git_command(branch_args, &output, &output_length, 512, GIT_COMMAND_TIMEOUT_MS) == 0 &&
        output && output_length > 0) {
        while (output_length > 0 && (output[output_length - 1] == '\n' || output[output_length - 1] == '\r'))
            output[--output_length] = '\0';
        cstr_fmt(snapshot->branch, sizeof snapshot->branch, "%s", output);
    }
    os_mem_free(output);
    output = NULL;

    if (!snapshot->branch[0]) {
        const char *head_args[] = {
            "git", "--no-optional-locks", "-C", root,
            "rev-parse", "--short", "HEAD", NULL
        };
        if (run_git_command(head_args, &output, &output_length, 512, GIT_COMMAND_TIMEOUT_MS) == 0 &&
            output && output_length > 0) {
            while (output_length > 0 && (output[output_length - 1] == '\n' || output[output_length - 1] == '\r'))
                output[--output_length] = '\0';
            cstr_fmt(snapshot->branch, sizeof snapshot->branch, "detached@%s", output);
        } else {
            cstr_fmt(snapshot->branch, sizeof snapshot->branch, "unborn");
        }
        os_mem_free(output);
        output = NULL;
    }

    usize prefix_length = (usize)cstr_len(prefix);

    fastc_prof_begin("git_status_cmd");
    const char *status_args[] = {
        "git", "--no-optional-locks", "-C", root,
        "status", "--porcelain=v1", "-z", "-uall", "--", ".", NULL
    };
    if (run_git_command(status_args, &output, &output_length,
                        GIT_COMMAND_MAX_BYTES, GIT_COMMAND_TIMEOUT_MS) == 0 && output) {
        parse_status_output(snapshot, output, output_length, prefix, prefix_length);
    }
    os_mem_free(output);
    output = NULL;
    fastc_prof_end();

    if (snapshot->entry_count > 0) {
        fastc_prof_begin("git_numstat_cmd");
        const char *numstat_args[] = {
            "git", "--no-optional-locks", "-C", root,
            "diff", "--numstat", "-z", "HEAD", "--", ".", NULL
        };
        int ns_rc = run_git_command(numstat_args, &output, &output_length,
                                    GIT_COMMAND_MAX_BYTES, GIT_COMMAND_TIMEOUT_MS);
        if (ns_rc == 0 && output) {
            parse_numstat_output(snapshot, output, output_length, prefix, prefix_length);
        } else {
            os_mem_free(output);
            output = NULL;
            const char *cached_args[] = {
                "git", "--no-optional-locks", "-C", root,
                "diff", "--numstat", "--cached", "-z", "--", ".", NULL
            };
            if (run_git_command(cached_args, &output, &output_length,
                                GIT_COMMAND_MAX_BYTES, GIT_COMMAND_TIMEOUT_MS) == 0 && output) {
                parse_numstat_output(snapshot, output, output_length, prefix, prefix_length);
            }
        }
        os_mem_free(output);
        output = NULL;
        fastc_prof_end();
    }

    fastc_prof_begin("git_log_cmd");
    char limit_text[16];
    cstr_fmt(limit_text, sizeof limit_text, "%d", GIT_LOG_COMMIT_LIMIT);
    const char *log_args[] = {
        "git", "--no-optional-locks", "-C", root,
        "log", "-n", limit_text, "--no-renames",
        "--format=\x1e%ct\t%aN", "--name-only", "-z", "--", ".", NULL
    };
    if (run_git_command(log_args, &output, &output_length,
                        GIT_COMMAND_MAX_BYTES, GIT_COMMAND_TIMEOUT_MS) == 0 && output) {
        parse_log_output(snapshot, output, output_length, prefix, prefix_length);
    }
    os_mem_free(output);
    fastc_prof_end();

    fastc_prof_end();
}

static void git_worker_job(const void *raw_req, void *user_ctx) {
    (void)user_ctx;
    const GitRootRequest *req = (const GitRootRequest *)raw_req;
    GitSnapshot built = {0};
    if (req && req->root[0]) scan_git_repository(req->root, &built);

    os_mutex_lock(git_mutex);
    u64 next_sequence = published_snapshot.sequence + 1;
    if (req && s8_eq(s8_from_cstr(req->root), s8_from_cstr(requested_root))) {
        snapshot_free(&published_snapshot);
        published_snapshot = built;
        published_snapshot.sequence = next_sequence;
    } else {
        snapshot_free(&built);
    }
    os_mutex_unlock(git_mutex);
}

static void ensure_git_worker_started(void) {
    if (!git_mutex) git_mutex = os_mutex_create();
    if (!git_worker) {
        git_worker = os_worker_create("GitWorker", sizeof(GitRootRequest), git_worker_job, NULL);
        if (git_worker) os_atexit(git_service_shutdown);
    }
}

void git_service_set_root(const char *root) {
    ensure_git_worker_started();
    GitRootRequest req = {0};
    s8_copy_z(s8_from_cstr(root ? root : ""), req.root, sizeof(req.root));
    os_mutex_lock(git_mutex);
    s8_copy_z(s8_from_cstr(req.root), requested_root, sizeof(requested_root));
    os_mutex_unlock(git_mutex);
    os_worker_submit(git_worker, &req);
}

void git_service_request_refresh(void) {
    if (!git_mutex) return;
    GitRootRequest req = {0};
    os_mutex_lock(git_mutex);
    s8_copy_z(s8_from_cstr(requested_root), req.root, sizeof(req.root));
    os_mutex_unlock(git_mutex);
    if (req.root[0]) {
        ensure_git_worker_started();
        os_worker_submit(git_worker, &req);
    }
}

int git_service_has_update(u64 applied_sequence) {
    if (!git_mutex) return 0;
    os_mutex_lock(git_mutex);
    int updated = (published_snapshot.sequence != applied_sequence &&
                   published_snapshot.root[0] != '\0' &&
                   s8_eq(s8_from_cstr(published_snapshot.root), s8_from_cstr(requested_root)));
    os_mutex_unlock(git_mutex);
    return updated;
}

static usize build_node_relative_path(const ProjectView *view, int node_index,
                                       char output[1024]) {
    int chain[PROJECT_TREE_DEPTH_MAX + 2];
    int depth = 0;
    int current = node_index;
    while (current > 0 && current < view->tree_count && depth < PROJECT_TREE_DEPTH_MAX + 2) {
        chain[depth++] = current;
        int parent = view->tree[current].parent;
        if (parent < 0 || parent >= current) break;
        current = parent;
    }
    usize length = 0;
    for (int index = depth - 1; index >= 0; --index) {
        const ProjectTreeNode *node = &view->tree[chain[index]];
        if (node->name_off >= PROJECT_TREE_NAMES_MAX) return 0;
        const char *name = view->tree_names + node->name_off;
        usize name_length = node->name_len;
        if (length > 0) {
            if (length + 1 >= 1024) return 0;
            output[length++] = '/';
        }
        if (length + name_length >= 1024) return 0;
        MemoryCopy(output + length, name, name_length);
        length += name_length;
    }
    output[length] = '\0';
    return length;
}

void git_service_apply(ProjectView *view, u64 *applied_sequence) {
    if (!view) return;
    fastc_prof_begin("git_service_apply");

    for (int index = 0; index < view->tree_count; ++index) {
        view->tree[index].git_status = PROJECT_GIT_NONE;
        view->tree[index].git_commits = 0;
        view->tree[index].git_author_index = 0;
        view->tree[index].git_dirty_files = 0;
        view->tree[index].git_last_commit = 0;
        view->tree[index].git_lines_added = 0;
        view->tree[index].git_lines_deleted = 0;
    }
    view->git_available = 0;
    view->git_branch[0] = '\0';
    view->git_now = 0;
    view->git_max_commits = 0;
    view->git_max_diff_lines = 0;
    view->git_oldest_commit = 0;
    view->git_newest_commit = 0;
    view->git_modified_files = 0;
    view->git_added_files = 0;
    view->git_untracked_files = 0;
    view->git_conflict_files = 0;
    view->git_author_count = 0;
    MemoryZero(view->git_authors, sizeof view->git_authors);

    if (!git_mutex) {
        view->git_scanning = 0;
        fastc_prof_end();
        return;
    }
    os_mutex_lock(git_mutex);
    view->git_scanning = os_worker_busy(git_worker) ? 1 : 0;
    if (published_snapshot.root[0] && !cstr_cmp(published_snapshot.root, view->root)) {
        if (applied_sequence) *applied_sequence = published_snapshot.sequence;
        view->git_available = published_snapshot.available;
        if (published_snapshot.available) {
            cstr_fmt(view->git_branch, sizeof view->git_branch, "%s", published_snapshot.branch);
            view->git_now = published_snapshot.snapshot_time;
            view->git_author_count = published_snapshot.author_count;
            if (view->git_author_count > 0) {
                MemoryCopy(view->git_authors, published_snapshot.authors,
                       (usize)view->git_author_count * sizeof(view->git_authors[0]));
            }

            unsigned max_modified_diff = 0;
            unsigned max_any_diff = 0;
            for (int index = 1; index < view->tree_count; ++index) {
                ProjectTreeNode *node = &view->tree[index];
                if (node->is_dir) continue;
                char relative_path[1024];
                usize path_length = build_node_relative_path(view, index, relative_path);
                if (path_length == 0) continue;
                const GitPathEntry *entry = snapshot_lookup(&published_snapshot, relative_path, path_length);
                if (!entry) continue;

                node->git_status = entry->status;
                node->git_commits = entry->commits;
                node->git_author_index = entry->author_index;
                node->git_last_commit = entry->last_commit;
                node->git_lines_added = entry->lines_added;
                node->git_lines_deleted = entry->lines_deleted;
                if (entry->status == PROJECT_GIT_UNTRACKED &&
                    node->git_lines_added == 0 && node->git_lines_deleted == 0 && node->lines > 0) {
                    node->git_lines_added = node->lines > 65535u ? 65535u : (unsigned short)node->lines;
                }
                if (entry->status != PROJECT_GIT_NONE) {
                    node->git_dirty_files = 1;
                    unsigned diff_total = (unsigned)node->git_lines_added + (unsigned)node->git_lines_deleted;
                    if (entry->status == PROJECT_GIT_MODIFIED && diff_total > max_modified_diff)
                        max_modified_diff = diff_total;
                    if (diff_total > max_any_diff) max_any_diff = diff_total;
                }

                if (entry->commits > view->git_max_commits) view->git_max_commits = entry->commits;
                if (entry->last_commit > 0) {
                    if (view->git_oldest_commit == 0 || entry->last_commit < view->git_oldest_commit)
                        view->git_oldest_commit = entry->last_commit;
                    if (entry->last_commit > view->git_newest_commit)
                        view->git_newest_commit = entry->last_commit;
                }
                if (entry->status == PROJECT_GIT_MODIFIED) view->git_modified_files++;
                else if (entry->status == PROJECT_GIT_ADDED) view->git_added_files++;
                else if (entry->status == PROJECT_GIT_UNTRACKED) view->git_untracked_files++;
                else if (entry->status == PROJECT_GIT_CONFLICT) view->git_conflict_files++;
            }
            view->git_max_diff_lines = max_modified_diff > 0 ? max_modified_diff : max_any_diff;

            /* Roll up directory git metadata bottom-up (parent < child invariant). */
            for (int index = view->tree_count - 1; index > 0; --index) {
                ProjectTreeNode *child = &view->tree[index];
                int parent_index = child->parent;
                if (parent_index < 0 || parent_index >= view->tree_count) continue;
                ProjectTreeNode *parent = &view->tree[parent_index];
                if (status_priority(child->git_status) > status_priority(parent->git_status))
                    parent->git_status = child->git_status;
                unsigned dirty_sum = (unsigned)parent->git_dirty_files + (unsigned)child->git_dirty_files;
                parent->git_dirty_files = dirty_sum > 65535u ? 65535u : (unsigned short)dirty_sum;
                unsigned commit_sum = (unsigned)parent->git_commits + (unsigned)child->git_commits;
                parent->git_commits = commit_sum > 65535u ? 65535u : (unsigned short)commit_sum;
                unsigned add_sum = (unsigned)parent->git_lines_added + (unsigned)child->git_lines_added;
                parent->git_lines_added = add_sum > 65535u ? 65535u : (unsigned short)add_sum;
                unsigned del_sum = (unsigned)parent->git_lines_deleted + (unsigned)child->git_lines_deleted;
                parent->git_lines_deleted = del_sum > 65535u ? 65535u : (unsigned short)del_sum;
                if (child->git_last_commit > parent->git_last_commit) {
                    parent->git_last_commit = child->git_last_commit;
                    if (child->git_author_index != 0) parent->git_author_index = child->git_author_index;
                }
            }
        }
    }
    os_mutex_unlock(git_mutex);
    fastc_prof_end();
}

int git_service_sync(int timeout_milliseconds) {
    if (!git_worker) return 1;
    return os_worker_wait_timeout(git_worker, (u32)(timeout_milliseconds > 0 ? timeout_milliseconds : 1)) ? 1 : 0;
}

static int valid_diff_relative_path(const char *path) {
    if (!path || !*path) return 1;
    if (path[0] == '/') return 0;
    const char *cursor = path;
    while (*cursor) {
        if (cursor[0] == '.' && cursor[1] == '.' &&
            (cursor[2] == '/' || cursor[2] == '\0') &&
            (cursor == path || cursor[-1] == '/')) {
            return 0;
        }
        cursor++;
    }
    return 1;
}

static void synthesize_untracked_diff(const char *root, const char *relative_path,
                                      GitDiffSnapshot *output) {
    char full_path[2048];
    StrBuf psb = sb_from_buf(full_path, sizeof(full_path));
    sb_cstr(&psb, root);
    sb_char(&psb, '/');
    sb_cstr(&psb, relative_path);
    if (psb.len + 1 >= psb.cap) return;

    char *raw = (char *)os_mem_alloc(PROJECT_DIFF_MAX);
    if (!raw) return;
    usize raw_length = 0;
    b32 file_truncated = 0;
    if (!os_file_read_prefix(full_path, raw, PROJECT_DIFF_MAX, &raw_length, &file_truncated)) {
        os_mem_free(raw);
        return;
    }

    usize binary_probe = raw_length < 4096 ? raw_length : 4096;
    if (binary_probe > 0 && mem_find_byte(raw, 0, binary_probe) != NULL) {
        int written = cstr_fmt(output->text, sizeof output->text,
                               "diff --git a/%s b/%s\nnew binary file (untracked)\n",
                               relative_path, relative_path);
        output->length = written > 0 ? (unsigned)written : 0;
        os_mem_free(raw);
        return;
    }

    unsigned line_count = 0;
    for (usize index = 0; index < raw_length; ++index) {
        if (raw[index] == '\n') line_count++;
    }
    if (raw_length > 0 && raw[raw_length - 1] != '\n') line_count++;

    usize used = 0;
    int header_len = cstr_fmt(output->text, sizeof output->text,
                              "diff --git a/%s b/%s\nnew file (untracked)\n--- /dev/null\n+++ b/%s\n@@ -0,0 +1,%u @@\n",
                              relative_path, relative_path, relative_path, line_count);
    if (header_len < 0 || (usize)header_len >= PROJECT_DIFF_MAX) {
        os_mem_free(raw);
        return;
    }
    used = (usize)header_len;

    usize cursor = 0;
    while (cursor < raw_length) {
        usize line_start = cursor;
        while (cursor < raw_length && raw[cursor] != '\n') cursor++;
        usize line_length = cursor - line_start;
        int has_newline = (cursor < raw_length && raw[cursor] == '\n');
        if (has_newline) cursor++;
        if (used + 1 + line_length + 1 >= PROJECT_DIFF_MAX) {
            output->truncated = 1;
            break;
        }
        output->text[used++] = '+';
        if (line_length > 0) {
            MemoryCopy(output->text + used, raw + line_start, line_length);
            used += line_length;
        }
        output->text[used++] = '\n';
    }
    if (file_truncated) output->truncated = 1;
    output->text[used] = '\0';
    output->length = (unsigned)used;
    os_mem_free(raw);
}

static void fetch_git_diff(const char *root, const char *relative_path, GitDiffSnapshot *output) {
    fastc_prof_begin("git_fetch_diff");
    MemoryZero(output, sizeof *output);
    cstr_fmt(output->root, sizeof output->root, "%s", root ? root : "");
    cstr_fmt(output->target, sizeof output->target, "%s", relative_path ? relative_path : "");
    if (!root || !*root || !valid_diff_relative_path(relative_path)) {
        fastc_prof_end();
        return;
    }

    char *buffer = NULL;
    usize length = 0;
    const char *path_arg = (relative_path && *relative_path) ? relative_path : ".";
    const char *head_diff_args[] = {
        "git", "--no-optional-locks", "-C", root,
        "diff", "HEAD", "--no-color", "--unified=3", "--", path_arg, NULL
    };
    int exit_code = run_git_command(head_diff_args, &buffer, &length,
                                    PROJECT_DIFF_MAX + 1, GIT_COMMAND_TIMEOUT_MS);
    if (exit_code != 0) {
        os_mem_free(buffer);
        buffer = NULL;
        length = 0;
        const char *work_diff_args[] = {
            "git", "--no-optional-locks", "-C", root,
            "diff", "--no-color", "--unified=3", "--", path_arg, NULL
        };
        exit_code = run_git_command(work_diff_args, &buffer, &length,
                                    PROJECT_DIFF_MAX + 1, GIT_COMMAND_TIMEOUT_MS);
        if ((exit_code != 0 || length == 0)) {
            os_mem_free(buffer);
            buffer = NULL;
            length = 0;
            const char *cached_diff_args[] = {
                "git", "--no-optional-locks", "-C", root,
                "diff", "--cached", "--no-color", "--unified=3", "--", path_arg, NULL
            };
            exit_code = run_git_command(cached_diff_args, &buffer, &length,
                                        PROJECT_DIFF_MAX + 1, GIT_COMMAND_TIMEOUT_MS);
        }
    }

    if (buffer && length > 0) {
        if (length >= PROJECT_DIFF_MAX) {
            output->truncated = 1;
            length = PROJECT_DIFF_MAX;
            while (length > 0 && buffer[length - 1] != '\n') length--;
        }
        MemoryCopy(output->text, buffer, length);
        output->text[length] = '\0';
        output->length = (unsigned)length;
        os_mem_free(buffer);
        fastc_prof_end();
        return;
    }
    os_mem_free(buffer);

    if (relative_path && *relative_path) {
        char *ls_buffer = NULL;
        usize ls_length = 0;
        const char *ls_args[] = {
            "git", "--no-optional-locks", "-C", root,
            "ls-files", "--error-unmatch", "--", relative_path, NULL
        };
        int tracked = run_git_command(ls_args, &ls_buffer, &ls_length, 512, GIT_COMMAND_TIMEOUT_MS);
        os_mem_free(ls_buffer);
        if (tracked != 0) {
            synthesize_untracked_diff(root, relative_path, output);
        }
    }
    fastc_prof_end();
}

static void git_diff_worker_job(const void *raw_req, void *user_ctx) {
    (void)user_ctx;
    const GitDiffRequest *req = (const GitDiffRequest *)raw_req;
    GitDiffSnapshot *built = (GitDiffSnapshot *)os_mem_calloc(1, sizeof(*built));
    if (built && req && req->root[0]) {
        fetch_git_diff(req->root, req->target, built);
    }

    os_mutex_lock(git_diff_mutex);
    u64 next_sequence = published_diff.sequence + 1;
    if (built && req &&
        s8_eq(s8_from_cstr(req->root), s8_from_cstr(requested_diff_root)) &&
        s8_eq(s8_from_cstr(req->target), s8_from_cstr(requested_diff_target))) {
        published_diff = *built;
        published_diff.sequence = next_sequence;
    }
    os_mem_free(built);
    os_mutex_unlock(git_diff_mutex);
}

static void ensure_diff_worker_started(void) {
    if (!git_diff_mutex) git_diff_mutex = os_mutex_create();
    if (!git_diff_worker) {
        git_diff_worker = os_worker_create("GitDiffWorker", sizeof(GitDiffRequest), git_diff_worker_job, NULL);
    }
}

void git_service_request_diff(const char *root, const char *relative_path) {
    ensure_diff_worker_started();
    GitDiffRequest req = {0};
    s8_copy_z(s8_from_cstr(root ? root : ""), req.root, sizeof(req.root));
    s8_copy_z(s8_from_cstr(relative_path ? relative_path : ""), req.target, sizeof(req.target));
    os_mutex_lock(git_diff_mutex);
    s8_copy_z(s8_from_cstr(req.root), requested_diff_root, sizeof(requested_diff_root));
    s8_copy_z(s8_from_cstr(req.target), requested_diff_target, sizeof(requested_diff_target));
    os_mutex_unlock(git_diff_mutex);
    os_worker_submit(git_diff_worker, &req);
}

int git_service_has_diff_update(u64 applied_diff_sequence) {
    if (!git_diff_mutex) return 0;
    os_mutex_lock(git_diff_mutex);
    int updated = (published_diff.sequence != applied_diff_sequence &&
                   published_diff.root[0] != '\0' &&
                   s8_eq(s8_from_cstr(published_diff.root), s8_from_cstr(requested_diff_root)));
    os_mutex_unlock(git_diff_mutex);
    return updated;
}

void git_service_apply_diff(ProjectView *view, u64 *applied_diff_sequence) {
    if (!view) return;
    if (!git_diff_mutex) {
        view->diff_scanning = 0;
        view->diff_target[0] = '\0';
        view->diff_truncated = 0;
        view->diff_length = 0;
        view->diff_text[0] = '\0';
        return;
    }
    os_mutex_lock(git_diff_mutex);
    view->diff_scanning = os_worker_busy(git_diff_worker) ? 1 : 0;
    if (published_diff.root[0] && s8_eq(s8_from_cstr(published_diff.root), s8_from_cstr(view->root))) {
        if (applied_diff_sequence) *applied_diff_sequence = published_diff.sequence;
        s8_copy_z(s8_from_cstr(published_diff.target), view->diff_target, sizeof(view->diff_target));
        view->diff_truncated = published_diff.truncated;
        view->diff_length = published_diff.length;
        if (published_diff.length > 0) {
            MemoryCopy(view->diff_text, published_diff.text, published_diff.length + 1);
        } else {
            view->diff_text[0] = '\0';
        }
    } else {
        view->diff_target[0] = '\0';
        view->diff_truncated = 0;
        view->diff_length = 0;
        view->diff_text[0] = '\0';
    }
    os_mutex_unlock(git_diff_mutex);
}

int git_service_sync_diff(int timeout_milliseconds) {
    if (!git_diff_worker) return 1;
    return os_worker_wait_timeout(git_diff_worker, (u32)(timeout_milliseconds > 0 ? timeout_milliseconds : 1)) ? 1 : 0;
}

/* ---- On-demand background commit-size history worker ---- */

enum {
    GIT_HISTORY_MAX_BYTES   = 8 * 1024 * 1024,
    GIT_HISTORY_TIMEOUT_MS  = 5000,
    GIT_HISTORY_BUCKET_CAP  = 64,
};

typedef struct {
    u64 sequence;
    char root[1024];
    int available;
    int total_commits;
    int point_count;
    int series_count;
    ProjectHistoryPoint points[PROJECT_HISTORY_MAX];
    ProjectHistorySeries series[PROJECT_HISTORY_SERIES_MAX];
} GitHistorySnapshot;

typedef struct {
    char name[48];
    unsigned char is_dep;
    i64 current_lines;
    unsigned max_lines;
    unsigned samples[PROJECT_HISTORY_MAX];
} HistoryBucket;

static OsMutex *git_history_mutex = NULL;
static OsAsyncWorker *git_history_worker = NULL;
static char requested_history_root[1024];
static GitHistorySnapshot *published_history = NULL;

static int is_standard_dep_dir(const char *seg, usize len) {
    static const char *const DEP_DIRS[] = {
        "third_party", "vendor", "deps", "external", "extern", "submodules", "node_modules"
    };
    s8 seg_s = s8_from_parts(seg, (isize)len);
    for (usize i = 0; i < sizeof(DEP_DIRS) / sizeof(DEP_DIRS[0]); ++i) {
        if (s8_eq_nocase(seg_s, s8_from_cstr(DEP_DIRS[i]))) return 1;
    }
    return 0;
}

static void classify_history_bucket(const char *relpath, char out_name[48], unsigned char *out_is_dep) {
    const char *slash1 = cstr_find_char(relpath, '/');
    if (!slash1) {
        cstr_fmt(out_name, 48, "(root)");
        *out_is_dep = 0;
        return;
    }
    usize seg1_len = (usize)(slash1 - relpath);
    if (is_standard_dep_dir(relpath, seg1_len)) {
        *out_is_dep = 1;
        const char *rest = slash1 + 1;
        const char *slash2 = cstr_find_char(rest, '/');
        usize total_len = slash2 ? (usize)(slash2 - relpath) : (usize)cstr_len(relpath);
        if (total_len >= 48) total_len = 47;
        MemoryCopy(out_name, relpath, total_len);
        out_name[total_len] = '\0';
        return;
    }
    *out_is_dep = 0;
    usize copy_len = seg1_len < 47 ? seg1_len : 47;
    MemoryCopy(out_name, relpath, copy_len);
    out_name[copy_len] = '\0';
}

static int find_or_add_history_bucket(HistoryBucket *buckets, int *bucket_count,
                                      const char *name, unsigned char is_dep) {
    for (int i = 0; i < *bucket_count; ++i) {
        if (buckets[i].is_dep == is_dep && cstr_cmp(buckets[i].name, name) == 0)
            return i;
    }
    if (*bucket_count < GIT_HISTORY_BUCKET_CAP - 2) {
        int idx = (*bucket_count)++;
        MemoryZero(&buckets[idx], sizeof(buckets[idx]));
        cstr_fmt(buckets[idx].name, sizeof(buckets[idx].name), "%s", name);
        buckets[idx].is_dep = is_dep;
        return idx;
    }
    const char *fallback = is_dep ? "other deps" : "other";
    for (int i = 0; i < *bucket_count; ++i) {
        if (buckets[i].is_dep == is_dep && cstr_cmp(buckets[i].name, fallback) == 0)
            return i;
    }
    if (*bucket_count < GIT_HISTORY_BUCKET_CAP) {
        int idx = (*bucket_count)++;
        MemoryZero(&buckets[idx], sizeof(buckets[idx]));
        cstr_fmt(buckets[idx].name, sizeof(buckets[idx].name), "%s", fallback);
        buckets[idx].is_dep = is_dep;
        return idx;
    }
    return *bucket_count - 1;
}

static void fetch_git_history(const char *root, GitHistorySnapshot *snap) {
    fastc_prof_begin("git_history_fetch");
    MemoryZero(snap, sizeof(*snap));
    cstr_fmt(snap->root, sizeof snap->root, "%s", root ? root : "");
    if (!root || !root[0]) {
        fastc_prof_end();
        return;
    }

    char *output = NULL;
    usize output_length = 0;
    const char *prefix_args[] = {
        "git", "--no-optional-locks", "-C", root,
        "rev-parse", "--show-prefix", NULL
    };
    char prefix[512] = "";
    if (run_git_command(prefix_args, &output, &output_length, 4096, 1000) != 0) {
        os_mem_free(output);
        fastc_prof_end();
        return;
    }
    if (output) {
        while (output_length > 0 && (output[output_length - 1] == '\n' || output[output_length - 1] == '\r'))
            output[--output_length] = '\0';
        cstr_fmt(prefix, sizeof prefix, "%s", output);
        os_mem_free(output);
        output = NULL;
    }
    usize prefix_len = (usize)cstr_len(prefix);

    const char *log_args[] = {
        "git", "--no-optional-locks", "-C", root,
        "log", "--first-parent", "-m", "--reverse",
        "--numstat", "-z", "--no-renames",
        "--format=\x1e%h\t%ct\t%s\x1f", "--", ".", NULL
    };
    if (run_git_command(log_args, &output, &output_length,
                        GIT_HISTORY_MAX_BYTES, GIT_HISTORY_TIMEOUT_MS) != 0 || !output) {
        os_mem_free(output);
        fastc_prof_end();
        return;
    }

    int total_commits = 0;
    for (usize i = 0; i < output_length; ++i) {
        if (output[i] == '\x1e') total_commits++;
    }
    if (total_commits <= 0) {
        os_mem_free(output);
        snap->available = 1;
        fastc_prof_end();
        return;
    }

    HistoryBucket *buckets = (HistoryBucket *)os_mem_calloc(GIT_HISTORY_BUCKET_CAP, sizeof(HistoryBucket));
    if (!buckets) {
        os_mem_free(output);
        fastc_prof_end();
        return;
    }
    int bucket_count = 0;
    int target_points = total_commits <= PROJECT_HISTORY_MAX ? total_commits : PROJECT_HISTORY_MAX;

    int commit_idx = -1;
    int last_slot = -1;
    usize pos = 0;
    while (pos < output_length) {
        while (pos < output_length && output[pos] != '\x1e') pos++;
        if (pos >= output_length) break;
        pos++; /* skip \x1e */
        commit_idx++;
        int slot = (total_commits <= PROJECT_HISTORY_MAX)
                   ? commit_idx
                   : (int)(((u64)commit_idx * (u64)(target_points - 1)) /
                           (u64)(total_commits - 1));
        if (slot >= PROJECT_HISTORY_MAX) slot = PROJECT_HISTORY_MAX - 1;

        usize hdr_end = pos;
        while (hdr_end < output_length && output[hdr_end] != '\x1f') hdr_end++;

        char hash[12] = "";
        char subj[64] = "";
        unsigned ts = 0;
        const char *hstart = output + pos;
        usize hlen = hdr_end - pos;
        const char *t1 = (const char *)mem_find_byte(hstart, '\t', hlen);
        if (t1) {
            usize hl = (usize)(t1 - hstart);
            if (hl >= sizeof(hash)) hl = sizeof(hash) - 1;
            MemoryCopy(hash, hstart, hl);
            hash[hl] = '\0';
            const char *t2 = (const char *)mem_find_byte(t1 + 1, '\t', (usize)((hstart + hlen) - (t1 + 1)));
            if (t2) {
                ts = (unsigned)cstr_parse_u64_prefix(t1 + 1, 10, NULL);
                usize raw_sl = (usize)((hstart + hlen) - (t2 + 1));
                int subj_trunc = raw_sl >= sizeof(subj);
                usize sl = subj_trunc ? (sizeof(subj) - 4) : raw_sl;
                for (usize k = 0; k < sl; ++k) {
                    char ch = t2[1 + k];
                    subj[k] = (ch == '\r' || ch == '\n' || ch == '\t') ? ' ' : ch;
                }
                if (subj_trunc) {
                    while (sl > 0 && ((unsigned char)subj[sl - 1] & 0xc0) == 0x80) sl--;
                    if (sl > 0 && ((unsigned char)subj[sl - 1] & 0x80) != 0) sl--;
                    subj[sl++] = '\xe2';
                    subj[sl++] = '\x80';
                    subj[sl++] = '\xa6';
                }
                subj[sl] = '\0';
            }
        }
        pos = (hdr_end < output_length) ? hdr_end + 1 : output_length;
        while (pos < output_length && (output[pos] == '\0' || output[pos] == '\n' || output[pos] == '\r'))
            pos++;

        unsigned commit_added = 0;
        unsigned commit_deleted = 0;
        while (pos < output_length && output[pos] != '\x1e') {
            while (pos < output_length && (output[pos] == '\n' || output[pos] == '\r' || output[pos] == '\0')) {
                if (output[pos] == '\x1e') break;
                pos++;
            }
            if (pos >= output_length || output[pos] == '\x1e') break;
            usize rec_start = pos;
            while (pos < output_length && output[pos] != '\0' && output[pos] != '\x1e') pos++;
            usize rec_len = pos - rec_start;
            if (pos < output_length && output[pos] == '\0') pos++;
            if (rec_len == 0) continue;

            const char *rec = output + rec_start;
            const char *tab1 = (const char *)mem_find_byte(rec, '\t', rec_len);
            if (!tab1) continue;
            const char *tab2 = (const char *)mem_find_byte(tab1 + 1, '\t', rec_len - (usize)(tab1 + 1 - rec));
            if (!tab2) continue;
            if (rec[0] == '-' || tab1[1] == '-') continue; /* binary file */

            i64 add_n = cstr_parse_i64_prefix(rec, NULL);
            i64 del_n = cstr_parse_i64_prefix(tab1 + 1, NULL);
            if (add_n < 0) add_n = 0;
            if (del_n < 0) del_n = 0;

            const char *path = tab2 + 1;
            usize path_len = rec_len - (usize)(path - rec);
            if (path_len == 0) continue;
            if (prefix_len > 0) {
                if (path_len <= prefix_len || !MemoryMatch(path, prefix, prefix_len)) continue;
                path += prefix_len;
                path_len -= prefix_len;
            }
            char rel[1024];
            usize cp = path_len < sizeof(rel) - 1 ? path_len : sizeof(rel) - 1;
            MemoryCopy(rel, path, cp);
            rel[cp] = '\0';

            char bname[48];
            unsigned char is_dep = 0;
            classify_history_bucket(rel, bname, &is_dep);
            int bi = find_or_add_history_bucket(buckets, &bucket_count, bname, is_dep);
            buckets[bi].current_lines += (add_n - del_n);

            commit_added += (unsigned)(add_n > 100000000LL ? 100000000LL : add_n);
            commit_deleted += (unsigned)(del_n > 100000000LL ? 100000000LL : del_n);
        }

        unsigned own_sum = 0;
        unsigned dep_sum = 0;
        for (int b = 0; b < bucket_count; ++b) {
            unsigned v = buckets[b].current_lines > 0 ? (unsigned)buckets[b].current_lines : 0u;
            if (last_slot >= 0 && slot > last_slot + 1) {
                unsigned prev_v = buckets[b].samples[last_slot];
                for (int fill = last_slot + 1; fill < slot; ++fill) {
                    buckets[b].samples[fill] = prev_v;
                }
            }
            buckets[b].samples[slot] = v;
            if (v > buckets[b].max_lines) buckets[b].max_lines = v;
            if (buckets[b].is_dep) dep_sum += v;
            else own_sum += v;
        }
        if (last_slot >= 0 && slot > last_slot + 1) {
            for (int fill = last_slot + 1; fill < slot; ++fill) {
                snap->points[fill] = snap->points[last_slot];
                snap->points[fill].added_lines = 0;
                snap->points[fill].deleted_lines = 0;
            }
        }
        ProjectHistoryPoint *pt = &snap->points[slot];
        if (slot != last_slot) {
            pt->added_lines = commit_added;
            pt->deleted_lines = commit_deleted;
        } else {
            pt->added_lines += commit_added;
            pt->deleted_lines += commit_deleted;
        }
        pt->timestamp = ts;
        pt->own_lines = own_sum;
        pt->dep_lines = dep_sum;
        pt->total_lines = own_sum + dep_sum;
        cstr_fmt(pt->hash, sizeof(pt->hash), "%s", hash);
        cstr_fmt(pt->subject, sizeof(pt->subject), "%s", subj);
        last_slot = slot;
    }

    int final_points = last_slot + 1;
    if (final_points > PROJECT_HISTORY_MAX) final_points = PROJECT_HISTORY_MAX;

    /* Order active directories (current_lines > 0) first by current size, then
       historical deleted directories by peak size (iterative selection sort, N <= 64). */
    int order[GIT_HISTORY_BUCKET_CAP];
    for (int i = 0; i < bucket_count; ++i) order[i] = i;
    for (int i = 0; i < bucket_count; ++i) {
        int best = i;
        for (int j = i + 1; j < bucket_count; ++j) {
            const HistoryBucket *bj = &buckets[order[j]];
            const HistoryBucket *bb = &buckets[order[best]];
            unsigned j_cur = final_points > 0 ? bj->samples[final_points - 1] : 0u;
            unsigned b_cur = final_points > 0 ? bb->samples[final_points - 1] : 0u;
            int j_live = j_cur > 0u;
            int b_live = b_cur > 0u;
            int better = 0;
            if (j_live != b_live) better = j_live > b_live;
            else if (j_live) better = (j_cur > b_cur) || (j_cur == b_cur && bj->max_lines > bb->max_lines);
            else better = bj->max_lines > bb->max_lines;
            if (better) best = j;
        }
        int tmp = order[i];
        order[i] = order[best];
        order[best] = tmp;
    }

    /* Emit up to PROJECT_HISTORY_SERIES_MAX series; fold any overflow into other / other deps. */
    int keep = bucket_count <= PROJECT_HISTORY_SERIES_MAX ? bucket_count : (PROJECT_HISTORY_SERIES_MAX - 2);
    int emitted = 0;
    for (int i = 0; i < keep; ++i) {
        const HistoryBucket *src = &buckets[order[i]];
        if (src->max_lines == 0) continue;
        ProjectHistorySeries *dst = &snap->series[emitted++];
        cstr_fmt(dst->name, sizeof(dst->name), "%s", src->name);
        dst->is_dep = src->is_dep;
        dst->max_lines = src->max_lines;
        dst->current_lines = final_points > 0 ? src->samples[final_points - 1] : 0u;
        for (int p = 0; p < final_points; ++p) dst->lines[p] = src->samples[p];
    }
    if (keep < bucket_count) {
        for (int dep_flag = 0; dep_flag <= 1; ++dep_flag) {
            int any = 0;
            ProjectHistorySeries agg;
            MemoryZero(&agg, sizeof(agg));
            cstr_fmt(agg.name, sizeof(agg.name), "%s", dep_flag ? "other deps" : "other");
            agg.is_dep = (unsigned char)dep_flag;
            for (int i = keep; i < bucket_count; ++i) {
                const HistoryBucket *src = &buckets[order[i]];
                if (src->is_dep != dep_flag || src->max_lines == 0) continue;
                any = 1;
                for (int p = 0; p < final_points; ++p) {
                    agg.lines[p] += src->samples[p];
                    if (agg.lines[p] > agg.max_lines) agg.max_lines = agg.lines[p];
                }
            }
            if (any && emitted < PROJECT_HISTORY_SERIES_MAX) {
                agg.current_lines = final_points > 0 ? agg.lines[final_points - 1] : 0u;
                snap->series[emitted++] = agg;
            }
        }
    }

    snap->available = 1;
    snap->total_commits = total_commits;
    snap->point_count = final_points;
    snap->series_count = emitted;

    os_mem_free(buckets);
    os_mem_free(output);
    fastc_prof_end();
}

static void git_history_worker_job(const void *raw_req, void *user_ctx) {
    (void)user_ctx;
    const GitRootRequest *req = (const GitRootRequest *)raw_req;
    GitHistorySnapshot *built = (GitHistorySnapshot *)os_mem_calloc(1, sizeof(*built));
    if (built && req && req->root[0]) {
        fetch_git_history(req->root, built);
    }

    os_mutex_lock(git_history_mutex);
    u64 next_seq = (published_history ? published_history->sequence : 0ULL) + 1ULL;
    if (built && req && s8_eq(s8_from_cstr(req->root), s8_from_cstr(requested_history_root))) {
        built->sequence = next_seq;
        os_mem_free(published_history);
        published_history = built;
        built = NULL;
    }
    os_mem_free(built);
    os_mutex_unlock(git_history_mutex);
}

static void ensure_history_worker_started(void) {
    if (!git_history_mutex) git_history_mutex = os_mutex_create();
    if (!git_history_worker) {
        git_history_worker = os_worker_create("GitHistWorker", sizeof(GitRootRequest), git_history_worker_job, NULL);
    }
}

void git_service_request_history(const char *root) {
    ensure_history_worker_started();
    GitRootRequest req = {0};
    s8_copy_z(s8_from_cstr(root ? root : ""), req.root, sizeof(req.root));
    os_mutex_lock(git_history_mutex);
    s8_copy_z(s8_from_cstr(req.root), requested_history_root, sizeof(requested_history_root));
    os_mutex_unlock(git_history_mutex);
    os_worker_submit(git_history_worker, &req);
}

int git_service_has_history_update(u64 applied_history_sequence) {
    if (!git_history_mutex) return 0;
    os_mutex_lock(git_history_mutex);
    int updated = (published_history != NULL &&
                   published_history->sequence != applied_history_sequence &&
                   published_history->root[0] != '\0' &&
                   s8_eq(s8_from_cstr(published_history->root), s8_from_cstr(requested_history_root)));
    os_mutex_unlock(git_history_mutex);
    return updated;
}

void git_service_apply_history(ProjectView *view, u64 *applied_history_sequence) {
    if (!view) return;
    if (!git_history_mutex) {
        view->history_scanning = 0;
        view->history_available = 0;
        view->history_total_commits = 0;
        view->history_count = 0;
        view->history_series_count = 0;
        return;
    }
    os_mutex_lock(git_history_mutex);
    view->history_scanning = os_worker_busy(git_history_worker) ? 1 : 0;
    if (published_history && published_history->root[0] &&
        s8_eq(s8_from_cstr(published_history->root), s8_from_cstr(view->root))) {
        if (applied_history_sequence) *applied_history_sequence = published_history->sequence;
        view->history_available = published_history->available;
        view->history_total_commits = published_history->total_commits;
        view->history_count = published_history->point_count;
        view->history_series_count = published_history->series_count;
        if (published_history->point_count > 0) {
            MemoryCopy(view->history_points, published_history->points,
                       (usize)published_history->point_count * sizeof(view->history_points[0]));
        }
        if (published_history->series_count > 0) {
            MemoryCopy(view->history_series, published_history->series,
                       (usize)published_history->series_count * sizeof(view->history_series[0]));
        }
    } else {
        view->history_available = 0;
        view->history_total_commits = 0;
        view->history_count = 0;
        view->history_series_count = 0;
    }
    os_mutex_unlock(git_history_mutex);
}

int git_service_sync_history(int timeout_milliseconds) {
    if (!git_history_worker) return 1;
    return os_worker_wait_timeout(git_history_worker, (u32)(timeout_milliseconds > 0 ? timeout_milliseconds : 1)) ? 1 : 0;
}

void git_service_shutdown(void) {
    if (git_worker) {
        os_worker_destroy(git_worker);
        git_worker = NULL;
    }
    if (git_mutex) {
        os_mutex_lock(git_mutex);
        snapshot_free(&published_snapshot);
        os_mutex_unlock(git_mutex);
        os_mutex_destroy(git_mutex);
        git_mutex = NULL;
    }

    if (git_diff_worker) {
        os_worker_destroy(git_diff_worker);
        git_diff_worker = NULL;
    }
    if (git_diff_mutex) {
        os_mutex_lock(git_diff_mutex);
        MemoryZero(&published_diff, sizeof published_diff);
        os_mutex_unlock(git_diff_mutex);
        os_mutex_destroy(git_diff_mutex);
        git_diff_mutex = NULL;
    }

    if (git_history_worker) {
        os_worker_destroy(git_history_worker);
        git_history_worker = NULL;
    }
    if (git_history_mutex) {
        os_mutex_lock(git_history_mutex);
        os_mem_free(published_history);
        published_history = NULL;
        os_mutex_unlock(git_history_mutex);
        os_mutex_destroy(git_history_mutex);
        git_history_mutex = NULL;
    }
}
