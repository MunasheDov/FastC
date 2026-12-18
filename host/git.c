#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "git.h"
#include "fastc_prof.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum {
    GIT_COMMAND_TIMEOUT_MS = 3000,
    GIT_COMMAND_MAX_BYTES = 4 * 1024 * 1024,
    GIT_LOG_COMMIT_LIMIT = 500,
    GIT_INITIAL_TABLE_CAP = 1024,
    GIT_MAX_TABLE_CAP = 65536,
};

typedef struct {
    uint64_t path_hash;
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
    unsigned long long sequence;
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
    size_t path_pool_used;
    size_t path_pool_capacity;
} GitSnapshot;

static pthread_mutex_t git_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t git_request_condition = PTHREAD_COND_INITIALIZER;
static pthread_cond_t git_done_condition = PTHREAD_COND_INITIALIZER;

static pthread_t git_worker_thread;
static int git_worker_started = 0;
static int git_worker_stopping = 0;

static char requested_root[1024];
static unsigned long long requested_generation = 0;
static unsigned long long completed_generation = 0;
static int git_scanning_active = 0;

static GitSnapshot published_snapshot;

typedef struct {
    unsigned long long sequence;
    char root[1024];
    char target[1024];
    int truncated;
    unsigned length;
    char text[PROJECT_DIFF_MAX + 1];
} GitDiffSnapshot;

static pthread_mutex_t git_diff_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t git_diff_request_condition = PTHREAD_COND_INITIALIZER;
static pthread_cond_t git_diff_done_condition = PTHREAD_COND_INITIALIZER;
static pthread_t git_diff_thread;
static int git_diff_started = 0;
static int git_diff_stopping = 0;
static int git_diff_scanning_active = 0;
static char requested_diff_root[1024];
static char requested_diff_target[1024];
static unsigned long long requested_diff_generation = 0;
static unsigned long long completed_diff_generation = 0;
static GitDiffSnapshot published_diff;

static uint64_t hash_bytes(const char *bytes, size_t length) {
    uint64_t hash = 14695981039346656037ULL;
    for (size_t index = 0; index < length; ++index) {
        hash ^= (unsigned char)bytes[index];
        hash *= 1099511628211ULL;
    }
    hash ^= hash >> 30;
    hash *= 0xbf58476d1ce4e5b9ULL;
    hash ^= hash >> 27;
    return hash;
}

static long long monotonic_milliseconds(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000LL + now.tv_nsec / 1000000LL;
}

static void snapshot_free(GitSnapshot *snapshot) {
    if (!snapshot) return;
    free(snapshot->entries);
    free(snapshot->path_pool);
    memset(snapshot, 0, sizeof *snapshot);
}

static int snapshot_init_table(GitSnapshot *snapshot, unsigned capacity) {
    snapshot->entries = (GitPathEntry *)calloc(capacity, sizeof(GitPathEntry));
    snapshot->path_pool_capacity = 65536;
    snapshot->path_pool = (char *)malloc(snapshot->path_pool_capacity);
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
    unsigned new_capacity = snapshot->table_capacity * 2;
    if (new_capacity > GIT_MAX_TABLE_CAP) return 0;
    GitPathEntry *new_entries = (GitPathEntry *)calloc(new_capacity, sizeof(GitPathEntry));
    if (!new_entries) return 0;
    unsigned mask = new_capacity - 1;
    for (unsigned index = 0; index < snapshot->table_capacity; ++index) {
        GitPathEntry *entry = &snapshot->entries[index];
        if (!entry->occupied) continue;
        unsigned slot = (unsigned)(entry->path_hash & mask);
        while (new_entries[slot].occupied) slot = (slot + 1) & mask;
        new_entries[slot] = *entry;
    }
    free(snapshot->entries);
    snapshot->entries = new_entries;
    snapshot->table_capacity = new_capacity;
    return 1;
}

static int snapshot_append_path(GitSnapshot *snapshot, const char *path, size_t length, unsigned *out_offset) {
    size_t needed = snapshot->path_pool_used + length + 1;
    if (needed > snapshot->path_pool_capacity) {
        size_t new_capacity = snapshot->path_pool_capacity * 2;
        while (new_capacity < needed) new_capacity *= 2;
        if (new_capacity > 8 * 1024 * 1024) return 0;
        char *grown = (char *)realloc(snapshot->path_pool, new_capacity);
        if (!grown) return 0;
        snapshot->path_pool = grown;
        snapshot->path_pool_capacity = new_capacity;
    }
    *out_offset = (unsigned)snapshot->path_pool_used;
    memcpy(snapshot->path_pool + snapshot->path_pool_used, path, length);
    snapshot->path_pool[snapshot->path_pool_used + length] = '\0';
    snapshot->path_pool_used = needed;
    return 1;
}

static GitPathEntry *snapshot_find_or_insert(GitSnapshot *snapshot, const char *path, size_t length) {
    if (!snapshot || !snapshot->entries || !path || length == 0 || length >= 1024) return NULL;
    if ((snapshot->entry_count + 1) * 2 >= snapshot->table_capacity) {
        if (!snapshot_grow_table(snapshot)) return NULL;
    }
    uint64_t path_hash = hash_bytes(path, length);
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
            !memcmp(snapshot->path_pool + entry->path_offset, path, length)) {
            return entry;
        }
        slot = (slot + 1) & mask;
    }
    return NULL;
}

static const GitPathEntry *snapshot_lookup(const GitSnapshot *snapshot, const char *path, size_t length) {
    if (!snapshot || !snapshot->entries || snapshot->table_capacity == 0 || !path || length == 0)
        return NULL;
    uint64_t path_hash = hash_bytes(path, length);
    unsigned mask = snapshot->table_capacity - 1;
    unsigned slot = (unsigned)(path_hash & mask);
    for (unsigned probe = 0; probe < snapshot->table_capacity; ++probe) {
        const GitPathEntry *entry = &snapshot->entries[slot];
        if (!entry->occupied) return NULL;
        if (entry->path_hash == path_hash &&
            entry->path_length == length &&
            !memcmp(snapshot->path_pool + entry->path_offset, path, length)) {
            return entry;
        }
        slot = (slot + 1) & mask;
    }
    return NULL;
}

static unsigned short snapshot_intern_author(GitSnapshot *snapshot, const char *name, size_t length) {
    if (!name || length == 0) return 0;
    if (length >= sizeof(snapshot->authors[0])) length = sizeof(snapshot->authors[0]) - 1;
    for (int index = 0; index < snapshot->author_count; ++index) {
        if (strlen(snapshot->authors[index]) == length &&
            !memcmp(snapshot->authors[index], name, length)) {
            return (unsigned short)(index + 1);
        }
    }
    if (snapshot->author_count >= PROJECT_GIT_AUTHORS_MAX) return 0;
    int slot = snapshot->author_count++;
    memcpy(snapshot->authors[slot], name, length);
    snapshot->authors[slot][length] = '\0';
    return (unsigned short)(slot + 1);
}

static int run_git_command(const char *const arguments[],
                           char **out_buffer, size_t *out_length,
                           size_t max_bytes, int timeout_milliseconds) {
    *out_buffer = NULL;
    *out_length = 0;

    int pipe_fds[2];
    if (pipe2(pipe_fds, O_CLOEXEC) != 0) return -1;

    pid_t child_pid = fork();
    if (child_pid < 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        return -1;
    }

    if (child_pid == 0) {
        int devnull_fd = open("/dev/null", O_RDWR);
        if (devnull_fd >= 0) {
            dup2(devnull_fd, STDIN_FILENO);
            dup2(devnull_fd, STDERR_FILENO);
            if (devnull_fd > STDERR_FILENO) close(devnull_fd);
        }
        dup2(pipe_fds[1], STDOUT_FILENO);
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        setenv("GIT_TERMINAL_PROMPT", "0", 1);
        setenv("GIT_ASKPASS", "/bin/false", 1);
        execvp("git", (char *const *)arguments);
        _exit(127);
    }

    close(pipe_fds[1]);
    int flags = fcntl(pipe_fds[0], F_GETFL, 0);
    if (flags >= 0) fcntl(pipe_fds[0], F_SETFL, flags | O_NONBLOCK);

    size_t capacity = max_bytes < 4096 ? max_bytes : 4096;
    if (capacity < 64) capacity = 64;
    char *buffer = (char *)malloc(capacity);
    size_t used = 0;
    int timed_out = 0;
    int truncated = 0;
    long long deadline = monotonic_milliseconds() + timeout_milliseconds;

    if (!buffer) {
        close(pipe_fds[0]);
        kill(child_pid, SIGKILL);
        waitpid(child_pid, NULL, 0);
        return -1;
    }

    for (;;) {
        long long remaining = deadline - monotonic_milliseconds();
        if (remaining <= 0) {
            timed_out = 1;
            break;
        }
        struct pollfd poll_item = { .fd = pipe_fds[0], .events = POLLIN };
        int ready = poll(&poll_item, 1, (int)remaining);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ready == 0) {
            timed_out = 1;
            break;
        }
        for (;;) {
            if (used + 1 >= capacity) {
                if (capacity >= max_bytes) {
                    truncated = 1;
                    break;
                }
                size_t next_capacity = capacity * 2;
                if (next_capacity > max_bytes) next_capacity = max_bytes;
                char *grown = (char *)realloc(buffer, next_capacity);
                if (!grown) {
                    truncated = 1;
                    break;
                }
                buffer = grown;
                capacity = next_capacity;
            }
            size_t room = capacity - used - 1;
            ssize_t count = read(pipe_fds[0], buffer + used, room);
            if (count > 0) {
                used += (size_t)count;
                continue;
            }
            if (count == 0) goto read_done;
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            goto read_done;
        }
        if (truncated) break;
    }

read_done:
    close(pipe_fds[0]);
    if (timed_out || truncated) kill(child_pid, SIGKILL);
    int wait_status = 0;
    while (waitpid(child_pid, &wait_status, 0) < 0 && errno == EINTR) {}

    if (timed_out) {
        free(buffer);
        return -1;
    }
    buffer[used] = '\0';
    *out_buffer = buffer;
    *out_length = used;
    if (WIFEXITED(wait_status)) return WEXITSTATUS(wait_status);
    return -1;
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

static const char *strip_repo_prefix(const char *path, size_t *length,
                                     const char *prefix, size_t prefix_length) {
    if (prefix_length == 0) return path;
    if (*length <= prefix_length || memcmp(path, prefix, prefix_length) != 0) return NULL;
    *length -= prefix_length;
    return path + prefix_length;
}

static void parse_status_output(GitSnapshot *snapshot, const char *data, size_t length,
                                const char *prefix, size_t prefix_length) {
    size_t cursor = 0;
    while (cursor < length) {
        size_t record_start = cursor;
        while (cursor < length && data[cursor] != '\0') cursor++;
        size_t record_length = cursor - record_start;
        if (cursor < length) cursor++;
        if (record_length < 4 || data[record_start + 2] != ' ') continue;

        char index_code = data[record_start];
        char worktree_code = data[record_start + 1];
        const char *raw_path = data + record_start + 3;
        size_t raw_length = record_length - 3;

        /* Rename and copy entries carry a second NUL-terminated source path. */
        if (index_code == 'R' || index_code == 'C' || worktree_code == 'R' || worktree_code == 'C') {
            while (cursor < length && data[cursor] != '\0') cursor++;
            if (cursor < length) cursor++;
        }

        unsigned char status = classify_porcelain_status(index_code, worktree_code);
        if (status == PROJECT_GIT_NONE) continue;

        size_t rel_length = raw_length;
        const char *rel_path = strip_repo_prefix(raw_path, &rel_length, prefix, prefix_length);
        if (!rel_path || rel_length == 0) continue;

        GitPathEntry *entry = snapshot_find_or_insert(snapshot, rel_path, rel_length);
        if (entry && status_priority(status) > status_priority(entry->status)) {
            entry->status = status;
        }
    }
}

static void parse_log_output(GitSnapshot *snapshot, const char *data, size_t length,
                             const char *prefix, size_t prefix_length) {
    unsigned current_timestamp = 0;
    unsigned short current_author = 0;
    size_t cursor = 0;

    while (cursor < length) {
        size_t token_start = cursor;
        while (cursor < length && data[cursor] != '\0') cursor++;
        size_t token_length = cursor - token_start;
        if (cursor < length) cursor++;

        while (token_length > 0 && (data[token_start] == '\n' || data[token_start] == '\r')) {
            token_start++;
            token_length--;
        }
        if (token_length == 0) continue;

        if (data[token_start] == '\x1e') {
            const char *header = data + token_start + 1;
            size_t header_length = token_length - 1;
            const char *tab = (const char *)memchr(header, '\t', header_length);
            unsigned long parsed_time = strtoul(header, NULL, 10);
            current_timestamp = parsed_time > UINT_MAX ? UINT_MAX : (unsigned)parsed_time;
            if (tab) {
                const char *author = tab + 1;
                size_t author_length = (size_t)((header + header_length) - author);
                current_author = snapshot_intern_author(snapshot, author, author_length);
            } else {
                current_author = 0;
            }
            continue;
        }

        size_t rel_length = token_length;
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

static void parse_numstat_output(GitSnapshot *snapshot, const char *output, size_t length,
                                 const char *prefix, size_t prefix_length) {
    size_t pos = 0;
    while (pos < length) {
        const char *record = output + pos;
        const char *nul = (const char *)memchr(record, '\0', length - pos);
        size_t rec_len = nul ? (size_t)(nul - record) : (length - pos);
        pos = nul ? (size_t)(nul - output) + 1 : length;
        if (rec_len < 4) continue;

        const char *tab1 = (const char *)memchr(record, '\t', rec_len);
        if (!tab1) continue;
        const char *tab2 = (const char *)memchr(tab1 + 1, '\t', rec_len - (size_t)(tab1 + 1 - record));
        if (!tab2) continue;

        unsigned long added = 0, deleted = 0;
        if (record[0] != '-') added = strtoul(record, NULL, 10);
        if (tab1[1] != '-') deleted = strtoul(tab1 + 1, NULL, 10);

        const char *path = tab2 + 1;
        size_t path_len = rec_len - (size_t)(path - record);
        /* Rename format under -z: "<add>\t<del>\t\0<old>\0<new>\0". */
        if (path_len == 0) {
            if (pos >= length) break;
            const char *old_nul = (const char *)memchr(output + pos, '\0', length - pos);
            pos = old_nul ? (size_t)(old_nul - output) + 1 : length;
            if (pos >= length) break;
            const char *new_path = output + pos;
            const char *new_nul = (const char *)memchr(new_path, '\0', length - pos);
            path = new_path;
            path_len = new_nul ? (size_t)(new_nul - new_path) : (length - pos);
            pos = new_nul ? (size_t)(new_nul - output) + 1 : length;
        }

        if (prefix_length > 0) {
            if (path_len <= prefix_length || memcmp(path, prefix, prefix_length) != 0) continue;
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
    memset(snapshot, 0, sizeof *snapshot);
    snprintf(snapshot->root, sizeof snapshot->root, "%s", root);
    time_t wall_now = time(NULL);
    snapshot->snapshot_time = wall_now > 0 ? (unsigned)wall_now : 0;

    char *output = NULL;
    size_t output_length = 0;
    const char *rev_args[] = {
        "git", "--no-optional-locks", "-C", root,
        "rev-parse", "--show-toplevel", "--show-prefix", NULL
    };
    int exit_code = run_git_command(rev_args, &output, &output_length, 8192, GIT_COMMAND_TIMEOUT_MS);
    if (exit_code != 0 || !output || output_length == 0) {
        free(output);
        fastc_prof_end();
        return;
    }

    char prefix[1024] = "";
    char *first_newline = strchr(output, '\n');
    if (first_newline) {
        char *prefix_start = first_newline + 1;
        char *second_newline = strchr(prefix_start, '\n');
        size_t prefix_len = second_newline ? (size_t)(second_newline - prefix_start) : strlen(prefix_start);
        if (prefix_len < sizeof prefix) {
            memcpy(prefix, prefix_start, prefix_len);
            prefix[prefix_len] = '\0';
        }
    }
    free(output);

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
        snprintf(snapshot->branch, sizeof snapshot->branch, "%s", output);
    }
    free(output);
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
            snprintf(snapshot->branch, sizeof snapshot->branch, "detached@%s", output);
        } else {
            snprintf(snapshot->branch, sizeof snapshot->branch, "unborn");
        }
        free(output);
        output = NULL;
    }

    size_t prefix_length = strlen(prefix);

    fastc_prof_begin("git_status_cmd");
    const char *status_args[] = {
        "git", "--no-optional-locks", "-C", root,
        "status", "--porcelain=v1", "-z", "-uall", "--", ".", NULL
    };
    if (run_git_command(status_args, &output, &output_length,
                        GIT_COMMAND_MAX_BYTES, GIT_COMMAND_TIMEOUT_MS) == 0 && output) {
        parse_status_output(snapshot, output, output_length, prefix, prefix_length);
    }
    free(output);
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
            free(output);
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
        free(output);
        output = NULL;
        fastc_prof_end();
    }

    fastc_prof_begin("git_log_cmd");
    char limit_text[16];
    snprintf(limit_text, sizeof limit_text, "%d", GIT_LOG_COMMIT_LIMIT);
    const char *log_args[] = {
        "git", "--no-optional-locks", "-C", root,
        "log", "-n", limit_text, "--no-renames",
        "--format=\x1e%ct\t%aN", "--name-only", "-z", "--", ".", NULL
    };
    if (run_git_command(log_args, &output, &output_length,
                        GIT_COMMAND_MAX_BYTES, GIT_COMMAND_TIMEOUT_MS) == 0 && output) {
        parse_log_output(snapshot, output, output_length, prefix, prefix_length);
    }
    free(output);
    fastc_prof_end();

    fastc_prof_end();
}

static void *git_worker_main(void *argument) {
    (void)argument;
    fastc_prof_thread_name("GitWorker");
    pthread_mutex_lock(&git_mutex);
    for (;;) {
        while (!git_worker_stopping && completed_generation == requested_generation) {
            pthread_cond_wait(&git_request_condition, &git_mutex);
        }
        if (git_worker_stopping) break;

        unsigned long long target_generation = requested_generation;
        char root_copy[1024];
        memcpy(root_copy, requested_root, sizeof root_copy);
        git_scanning_active = 1;
        pthread_mutex_unlock(&git_mutex);

        GitSnapshot built = {0};
        if (root_copy[0]) scan_git_repository(root_copy, &built);

        pthread_mutex_lock(&git_mutex);
        unsigned long long next_sequence = published_snapshot.sequence + 1;
        if (!strcmp(root_copy, requested_root)) {
            snapshot_free(&published_snapshot);
            published_snapshot = built;
            published_snapshot.sequence = next_sequence;
        } else {
            snapshot_free(&built);
        }
        completed_generation = target_generation;
        if (completed_generation == requested_generation) {
            git_scanning_active = 0;
            pthread_cond_broadcast(&git_done_condition);
        }
    }
    git_scanning_active = 0;
    pthread_cond_broadcast(&git_done_condition);
    pthread_mutex_unlock(&git_mutex);
    fastc_prof_flush();
    return NULL;
}

static void ensure_worker_started_locked(void) {
    if (git_worker_started) return;
    git_worker_stopping = 0;
    if (pthread_create(&git_worker_thread, NULL, git_worker_main, NULL) == 0) {
        git_worker_started = 1;
        atexit(git_service_shutdown);
    }
}

void git_service_set_root(const char *root) {
    pthread_mutex_lock(&git_mutex);
    ensure_worker_started_locked();
    snprintf(requested_root, sizeof requested_root, "%s", root ? root : "");
    requested_generation++;
    git_scanning_active = requested_root[0] != '\0';
    pthread_cond_signal(&git_request_condition);
    pthread_mutex_unlock(&git_mutex);
}

void git_service_request_refresh(void) {
    pthread_mutex_lock(&git_mutex);
    if (requested_root[0]) {
        ensure_worker_started_locked();
        requested_generation++;
        git_scanning_active = 1;
        pthread_cond_signal(&git_request_condition);
    }
    pthread_mutex_unlock(&git_mutex);
}

int git_service_has_update(unsigned long long applied_sequence) {
    pthread_mutex_lock(&git_mutex);
    int updated = (published_snapshot.sequence != applied_sequence &&
                   published_snapshot.root[0] != '\0' &&
                   !strcmp(published_snapshot.root, requested_root));
    pthread_mutex_unlock(&git_mutex);
    return updated;
}

static size_t build_node_relative_path(const ProjectView *view, int node_index,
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
    size_t length = 0;
    for (int index = depth - 1; index >= 0; --index) {
        const ProjectTreeNode *node = &view->tree[chain[index]];
        if (node->name_off >= PROJECT_TREE_NAMES_MAX) return 0;
        const char *name = view->tree_names + node->name_off;
        size_t name_length = node->name_len;
        if (length > 0) {
            if (length + 1 >= 1024) return 0;
            output[length++] = '/';
        }
        if (length + name_length >= 1024) return 0;
        memcpy(output + length, name, name_length);
        length += name_length;
    }
    output[length] = '\0';
    return length;
}

void git_service_apply(ProjectView *view, unsigned long long *applied_sequence) {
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
    memset(view->git_authors, 0, sizeof view->git_authors);

    pthread_mutex_lock(&git_mutex);
    view->git_scanning = git_scanning_active;
    if (published_snapshot.root[0] && !strcmp(published_snapshot.root, view->root)) {
        if (applied_sequence) *applied_sequence = published_snapshot.sequence;
        view->git_available = published_snapshot.available;
        if (published_snapshot.available) {
            snprintf(view->git_branch, sizeof view->git_branch, "%s", published_snapshot.branch);
            view->git_now = published_snapshot.snapshot_time;
            view->git_author_count = published_snapshot.author_count;
            if (view->git_author_count > 0) {
                memcpy(view->git_authors, published_snapshot.authors,
                       (size_t)view->git_author_count * sizeof(view->git_authors[0]));
            }

            unsigned max_modified_diff = 0;
            unsigned max_any_diff = 0;
            for (int index = 1; index < view->tree_count; ++index) {
                ProjectTreeNode *node = &view->tree[index];
                if (node->is_dir) continue;
                char relative_path[1024];
                size_t path_length = build_node_relative_path(view, index, relative_path);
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
    pthread_mutex_unlock(&git_mutex);
    fastc_prof_end();
}

int git_service_sync(int timeout_milliseconds) {
    pthread_mutex_lock(&git_mutex);
    if (!git_worker_started) {
        pthread_mutex_unlock(&git_mutex);
        return 1;
    }
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    long long add_ns = (long long)timeout_milliseconds * 1000000LL;
    deadline.tv_sec += add_ns / 1000000000LL;
    deadline.tv_nsec += add_ns % 1000000000LL;
    if (deadline.tv_nsec >= 1000000000LL) {
        deadline.tv_sec += 1;
        deadline.tv_nsec -= 1000000000LL;
    }
    while (!git_worker_stopping && completed_generation < requested_generation) {
        int rc = pthread_cond_timedwait(&git_done_condition, &git_mutex, &deadline);
        if (rc == ETIMEDOUT) break;
    }
    int done = (completed_generation >= requested_generation);
    pthread_mutex_unlock(&git_mutex);
    return done;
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
    if (snprintf(full_path, sizeof full_path, "%s/%s", root, relative_path) >= (int)sizeof full_path)
        return;
    int fd = open(full_path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return;
    struct stat file_stat;
    if (fstat(fd, &file_stat) != 0 || !S_ISREG(file_stat.st_mode)) {
        close(fd);
        return;
    }

    char *raw = (char *)malloc(PROJECT_DIFF_MAX);
    if (!raw) {
        close(fd);
        return;
    }
    size_t raw_length = 0;
    int file_truncated = 0;
    while (raw_length < PROJECT_DIFF_MAX) {
        ssize_t count = read(fd, raw + raw_length, PROJECT_DIFF_MAX - raw_length);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        raw_length += (size_t)count;
    }
    if (raw_length == PROJECT_DIFF_MAX) {
        char probe_byte = 0;
        if (read(fd, &probe_byte, 1) > 0) file_truncated = 1;
    }
    close(fd);

    size_t binary_probe = raw_length < 4096 ? raw_length : 4096;
    if (binary_probe > 0 && memchr(raw, 0, binary_probe) != NULL) {
        int written = snprintf(output->text, sizeof output->text,
                               "diff --git a/%s b/%s\nnew binary file (untracked)\n",
                               relative_path, relative_path);
        output->length = written > 0 ? (unsigned)written : 0;
        free(raw);
        return;
    }

    unsigned line_count = 0;
    for (size_t index = 0; index < raw_length; ++index) {
        if (raw[index] == '\n') line_count++;
    }
    if (raw_length > 0 && raw[raw_length - 1] != '\n') line_count++;

    size_t used = 0;
    int header_len = snprintf(output->text, sizeof output->text,
                              "diff --git a/%s b/%s\nnew file (untracked)\n--- /dev/null\n+++ b/%s\n@@ -0,0 +1,%u @@\n",
                              relative_path, relative_path, relative_path, line_count);
    if (header_len < 0 || (size_t)header_len >= PROJECT_DIFF_MAX) {
        free(raw);
        return;
    }
    used = (size_t)header_len;

    size_t cursor = 0;
    while (cursor < raw_length) {
        size_t line_start = cursor;
        while (cursor < raw_length && raw[cursor] != '\n') cursor++;
        size_t line_length = cursor - line_start;
        int has_newline = (cursor < raw_length && raw[cursor] == '\n');
        if (has_newline) cursor++;
        if (used + 1 + line_length + 1 >= PROJECT_DIFF_MAX) {
            output->truncated = 1;
            break;
        }
        output->text[used++] = '+';
        if (line_length > 0) {
            memcpy(output->text + used, raw + line_start, line_length);
            used += line_length;
        }
        output->text[used++] = '\n';
    }
    if (file_truncated) output->truncated = 1;
    output->text[used] = '\0';
    output->length = (unsigned)used;
    free(raw);
}

static void fetch_git_diff(const char *root, const char *relative_path, GitDiffSnapshot *output) {
    fastc_prof_begin("git_fetch_diff");
    memset(output, 0, sizeof *output);
    snprintf(output->root, sizeof output->root, "%s", root ? root : "");
    snprintf(output->target, sizeof output->target, "%s", relative_path ? relative_path : "");
    if (!root || !*root || !valid_diff_relative_path(relative_path)) {
        fastc_prof_end();
        return;
    }

    char *buffer = NULL;
    size_t length = 0;
    const char *path_arg = (relative_path && *relative_path) ? relative_path : ".";
    const char *head_diff_args[] = {
        "git", "--no-optional-locks", "-C", root,
        "diff", "HEAD", "--no-color", "--unified=3", "--", path_arg, NULL
    };
    int exit_code = run_git_command(head_diff_args, &buffer, &length,
                                    PROJECT_DIFF_MAX + 1, GIT_COMMAND_TIMEOUT_MS);
    if (exit_code != 0) {
        free(buffer);
        buffer = NULL;
        length = 0;
        const char *work_diff_args[] = {
            "git", "--no-optional-locks", "-C", root,
            "diff", "--no-color", "--unified=3", "--", path_arg, NULL
        };
        exit_code = run_git_command(work_diff_args, &buffer, &length,
                                    PROJECT_DIFF_MAX + 1, GIT_COMMAND_TIMEOUT_MS);
        if ((exit_code != 0 || length == 0)) {
            free(buffer);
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
        memcpy(output->text, buffer, length);
        output->text[length] = '\0';
        output->length = (unsigned)length;
        free(buffer);
        fastc_prof_end();
        return;
    }
    free(buffer);

    if (relative_path && *relative_path) {
        char *ls_buffer = NULL;
        size_t ls_length = 0;
        const char *ls_args[] = {
            "git", "--no-optional-locks", "-C", root,
            "ls-files", "--error-unmatch", "--", relative_path, NULL
        };
        int tracked = run_git_command(ls_args, &ls_buffer, &ls_length, 512, GIT_COMMAND_TIMEOUT_MS);
        free(ls_buffer);
        if (tracked != 0) {
            synthesize_untracked_diff(root, relative_path, output);
        }
    }
    fastc_prof_end();
}

static void *git_diff_worker_main(void *argument) {
    (void)argument;
    fastc_prof_thread_name("GitDiffWorker");
    pthread_mutex_lock(&git_diff_mutex);
    for (;;) {
        while (!git_diff_stopping && completed_diff_generation == requested_diff_generation) {
            pthread_cond_wait(&git_diff_request_condition, &git_diff_mutex);
        }
        if (git_diff_stopping) break;

        unsigned long long target_generation = requested_diff_generation;
        char root_copy[1024];
        char target_copy[1024];
        memcpy(root_copy, requested_diff_root, sizeof root_copy);
        memcpy(target_copy, requested_diff_target, sizeof target_copy);
        git_diff_scanning_active = 1;
        pthread_mutex_unlock(&git_diff_mutex);

        GitDiffSnapshot *built = (GitDiffSnapshot *)calloc(1, sizeof(*built));
        if (built && root_copy[0]) {
            fetch_git_diff(root_copy, target_copy, built);
        }

        pthread_mutex_lock(&git_diff_mutex);
        unsigned long long next_sequence = published_diff.sequence + 1;
        if (built && !strcmp(root_copy, requested_diff_root) &&
            !strcmp(target_copy, requested_diff_target)) {
            published_diff = *built;
            published_diff.sequence = next_sequence;
        }
        free(built);
        completed_diff_generation = target_generation;
        if (completed_diff_generation == requested_diff_generation) {
            git_diff_scanning_active = 0;
            pthread_cond_broadcast(&git_diff_done_condition);
        }
    }
    git_diff_scanning_active = 0;
    pthread_cond_broadcast(&git_diff_done_condition);
    pthread_mutex_unlock(&git_diff_mutex);
    fastc_prof_flush();
    return NULL;
}

static void ensure_diff_worker_started_locked(void) {
    if (git_diff_started) return;
    git_diff_stopping = 0;
    if (pthread_create(&git_diff_thread, NULL, git_diff_worker_main, NULL) == 0) {
        git_diff_started = 1;
    }
}

void git_service_request_diff(const char *root, const char *relative_path) {
    pthread_mutex_lock(&git_diff_mutex);
    ensure_diff_worker_started_locked();
    snprintf(requested_diff_root, sizeof requested_diff_root, "%s", root ? root : "");
    snprintf(requested_diff_target, sizeof requested_diff_target, "%s", relative_path ? relative_path : "");
    requested_diff_generation++;
    git_diff_scanning_active = requested_diff_root[0] != '\0';
    pthread_cond_signal(&git_diff_request_condition);
    pthread_mutex_unlock(&git_diff_mutex);
}

int git_service_has_diff_update(unsigned long long applied_diff_sequence) {
    pthread_mutex_lock(&git_diff_mutex);
    int updated = (published_diff.sequence != applied_diff_sequence &&
                   published_diff.root[0] != '\0' &&
                   !strcmp(published_diff.root, requested_diff_root));
    pthread_mutex_unlock(&git_diff_mutex);
    return updated;
}

void git_service_apply_diff(ProjectView *view, unsigned long long *applied_diff_sequence) {
    if (!view) return;
    pthread_mutex_lock(&git_diff_mutex);
    view->diff_scanning = git_diff_scanning_active;
    if (published_diff.root[0] && !strcmp(published_diff.root, view->root)) {
        if (applied_diff_sequence) *applied_diff_sequence = published_diff.sequence;
        snprintf(view->diff_target, sizeof view->diff_target, "%s", published_diff.target);
        view->diff_truncated = published_diff.truncated;
        view->diff_length = published_diff.length;
        if (published_diff.length > 0) {
            memcpy(view->diff_text, published_diff.text, published_diff.length + 1);
        } else {
            view->diff_text[0] = '\0';
        }
    } else {
        view->diff_target[0] = '\0';
        view->diff_truncated = 0;
        view->diff_length = 0;
        view->diff_text[0] = '\0';
    }
    pthread_mutex_unlock(&git_diff_mutex);
}

int git_service_sync_diff(int timeout_milliseconds) {
    pthread_mutex_lock(&git_diff_mutex);
    if (!git_diff_started) {
        pthread_mutex_unlock(&git_diff_mutex);
        return 1;
    }
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    long long add_ns = (long long)timeout_milliseconds * 1000000LL;
    deadline.tv_sec += add_ns / 1000000000LL;
    deadline.tv_nsec += add_ns % 1000000000LL;
    if (deadline.tv_nsec >= 1000000000LL) {
        deadline.tv_sec += 1;
        deadline.tv_nsec -= 1000000000LL;
    }
    while (!git_diff_stopping && completed_diff_generation < requested_diff_generation) {
        int rc = pthread_cond_timedwait(&git_diff_done_condition, &git_diff_mutex, &deadline);
        if (rc == ETIMEDOUT) break;
    }
    int done = (completed_diff_generation >= requested_diff_generation);
    pthread_mutex_unlock(&git_diff_mutex);
    return done;
}

void git_service_shutdown(void) {
    pthread_mutex_lock(&git_mutex);
    if (git_worker_started) {
        git_worker_stopping = 1;
        pthread_cond_broadcast(&git_request_condition);
        pthread_mutex_unlock(&git_mutex);
        pthread_join(git_worker_thread, NULL);
        pthread_mutex_lock(&git_mutex);
        git_worker_started = 0;
    }
    snapshot_free(&published_snapshot);
    pthread_mutex_unlock(&git_mutex);

    pthread_mutex_lock(&git_diff_mutex);
    if (git_diff_started) {
        git_diff_stopping = 1;
        pthread_cond_broadcast(&git_diff_request_condition);
        pthread_mutex_unlock(&git_diff_mutex);
        pthread_join(git_diff_thread, NULL);
        pthread_mutex_lock(&git_diff_mutex);
        git_diff_started = 0;
    }
    memset(&published_diff, 0, sizeof published_diff);
    pthread_mutex_unlock(&git_diff_mutex);
}
