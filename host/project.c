#define _XOPEN_SOURCE 700
#include "project.h"
#include "config_ini.h"
#include "project_store.h"
#include "git.h"
#include "decisions.h"
#include "lanes.h"
#include "fastc_prof.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Build changes off to the side so unsuccessful requests keep the last view. */
static ProjectView current, next;
static long long deadline;
static int poll_error;
static unsigned long long applied_git_sequence;
static unsigned long long applied_diff_sequence;
static unsigned long long applied_decision_sequence;
static unsigned long long applied_history_sequence;
static ProjectDecisionStore decision_store;
static uint64_t last_git_stamp;

static uint64_t compute_git_stamp(const char *root)
{
    if (!root || !*root) return 0;
    static const char *const probes[3] = { ".git", ".git/HEAD", ".git/index" };
    uint64_t stamp = 14695981039346656037ULL;
    for (int index = 0; index < 3; ++index) {
        char probe_path[2048];
        if (snprintf(probe_path, sizeof probe_path, "%s/%s", root, probes[index]) >= (int)sizeof probe_path)
            continue;
        struct stat entry_stat;
        if (stat(probe_path, &entry_stat) == 0) {
            uint64_t values[3] = {
                (uint64_t)entry_stat.st_mtim.tv_sec,
                (uint64_t)entry_stat.st_mtim.tv_nsec,
                (uint64_t)entry_stat.st_size,
            };
            for (int field = 0; field < 3; ++field) {
                stamp = (stamp ^ values[field]) * 1099511628211ULL;
            }
        }
    }
    return stamp;
}

/* Open-addressed file metrics cache keyed by (dev, ino) so refresh polls
 * skip unchanged files on large repositories. */
#define METRIC_CACHE_CAP 32768
typedef struct {
    uint64_t dev, ino;
    int64_t mtime_sec, mtime_nsec;
    uint64_t size;
    unsigned char valid;
    unsigned char is_binary;
    unsigned char import_count;
    unsigned lines, code_lines, statements;
    uint64_t import_hashes[PROJECT_FILE_IMPORTS_MAX];
} MetricCacheEntry;
static MetricCacheEntry metric_cache[METRIC_CACHE_CAP];

static uint64_t import_hash_lower(const char *text, size_t length)
{
    if (!text || length == 0) return 0;
    uint64_t hash = 14695981039346656037ULL;
    for (size_t index = 0; index < length; ++index) {
        unsigned char byte = (unsigned char)text[index];
        if (byte >= 'A' && byte <= 'Z') byte = (unsigned char)(byte - 'A' + 'a');
        hash = (hash ^ byte) * 1099511628211ULL;
    }
    return hash ? hash : 1ULL;
}

static void add_unique_import_hash(uint64_t hashes[PROJECT_FILE_IMPORTS_MAX],
                                   unsigned char *count, uint64_t hash)
{
    if (!hash || !count || *count >= PROJECT_FILE_IMPORTS_MAX) return;
    for (unsigned char index = 0; index < *count; ++index) {
        if (hashes[index] == hash) return;
    }
    hashes[(*count)++] = hash;
}

static void add_path_basename_hash(const char *path, size_t length,
                                   uint64_t hashes[PROJECT_FILE_IMPORTS_MAX],
                                   unsigned char *count)
{
    while (length > 0 && (path[length - 1] == '/' || path[length - 1] == '\\')) length--;
    if (length == 0) return;
    size_t start = length;
    while (start > 0 && path[start - 1] != '/' && path[start - 1] != '\\') start--;
    size_t base_length = length - start;
    if (base_length < 2) return;
    add_unique_import_hash(hashes, count, import_hash_lower(path + start, base_length));
}

static void extract_line_imports(const char *line, int line_length, int lang,
                                 uint64_t hashes[PROJECT_FILE_IMPORTS_MAX],
                                 unsigned char *count)
{
    if (!line || line_length <= 0 || !count || *count >= PROJECT_FILE_IMPORTS_MAX) return;
    int pos = 0;
    while (pos < line_length && (line[pos] == ' ' || line[pos] == '\t')) pos++;
    if (pos >= line_length) return;
    const char *text = line + pos;
    int remaining = line_length - pos;

    if (text[0] == '#') {
        int cursor = 1;
        while (cursor < remaining && (text[cursor] == ' ' || text[cursor] == '\t')) cursor++;
        if (remaining - cursor >= 8 && !memcmp(text + cursor, "include", 7) &&
            (text[cursor + 7] == ' ' || text[cursor + 7] == '\t' ||
             text[cursor + 7] == '"' || text[cursor + 7] == '<')) {
            cursor += 7;
            while (cursor < remaining && (text[cursor] == ' ' || text[cursor] == '\t')) cursor++;
            if (cursor < remaining && (text[cursor] == '"' || text[cursor] == '<')) {
                char close_char = text[cursor] == '"' ? '"' : '>';
                cursor++;
                int start = cursor;
                while (cursor < remaining && text[cursor] != close_char) cursor++;
                if (cursor > start && cursor < remaining) {
                    add_path_basename_hash(text + start, (size_t)(cursor - start), hashes, count);
                }
            }
        }
        return;
    }

    if (remaining >= 7 && !memcmp(text, "using", 5) &&
        (text[5] == ' ' || text[5] == '\t')) {
        int cursor = 5;
        while (cursor < remaining && (text[cursor] == ' ' || text[cursor] == '\t')) cursor++;
        if (remaining - cursor >= 7 && !memcmp(text + cursor, "static", 6) &&
            (text[6 + cursor] == ' ' || text[6 + cursor] == '\t')) {
            cursor += 6;
            while (cursor < remaining && (text[cursor] == ' ' || text[cursor] == '\t')) cursor++;
        }
        int semi = cursor;
        int equal_pos = -1;
        while (semi < remaining && text[semi] != ';') {
            if (text[semi] == '=' && equal_pos < 0) equal_pos = semi;
            semi++;
        }
        if (semi < remaining) {
            if (equal_pos >= 0) {
                cursor = equal_pos + 1;
                while (cursor < semi && (text[cursor] == ' ' || text[cursor] == '\t')) cursor++;
            }
            int end = semi;
            while (end > cursor && (text[end - 1] == ' ' || text[end - 1] == '\t')) end--;
            int last_dot = end;
            while (last_dot > cursor && text[last_dot - 1] != '.') last_dot--;
            if (end - last_dot >= 2) {
                add_unique_import_hash(hashes, count,
                                       import_hash_lower(text + last_dot, (size_t)(end - last_dot)));
            }
        }
        return;
    }

    if (remaining >= 6 && !memcmp(text, "from", 4) &&
        (text[4] == ' ' || text[4] == '\t')) {
        int cursor = 4;
        while (cursor < remaining && (text[cursor] == ' ' || text[cursor] == '\t' || text[cursor] == '.'))
            cursor++;
        int module_start = cursor;
        while (cursor < remaining && text[cursor] != ' ' && text[cursor] != '\t') cursor++;
        int module_end = cursor;
        int last_dot = module_end;
        while (last_dot > module_start && text[last_dot - 1] != '.') last_dot--;
        if (module_end - last_dot >= 2) {
            add_unique_import_hash(hashes, count,
                                   import_hash_lower(text + last_dot, (size_t)(module_end - last_dot)));
        }
        while (cursor < remaining && (text[cursor] == ' ' || text[cursor] == '\t')) cursor++;
        if (remaining - cursor >= 7 && !memcmp(text + cursor, "import", 6) &&
            (text[cursor + 6] == ' ' || text[cursor + 6] == '\t')) {
            cursor += 6;
            while (cursor < remaining && (text[cursor] == ' ' || text[cursor] == '\t' || text[cursor] == '('))
                cursor++;
            int sym_start = cursor;
            while (cursor < remaining &&
                   ((text[cursor] >= 'a' && text[cursor] <= 'z') ||
                    (text[cursor] >= 'A' && text[cursor] <= 'Z') ||
                    (text[cursor] >= '0' && text[cursor] <= '9') ||
                    text[cursor] == '_')) {
                cursor++;
            }
            if (cursor - sym_start >= 2) {
                add_unique_import_hash(hashes, count,
                                       import_hash_lower(text + sym_start, (size_t)(cursor - sym_start)));
            }
        }
        return;
    }

    if (remaining >= 8 && !memcmp(text, "import", 6) &&
        (text[6] == ' ' || text[6] == '\t')) {
        const char *from_pos = strstr(text + 6, " from ");
        if (from_pos) {
            const char *quote = from_pos + 6;
            while (*quote == ' ' || *quote == '\t') quote++;
            if (*quote == '\'' || *quote == '"') {
                char close_char = *quote++;
                const char *end = strchr(quote, close_char);
                if (end && end > quote) {
                    add_path_basename_hash(quote, (size_t)(end - quote), hashes, count);
                }
            }
            return;
        }
        int cursor = 6;
        while (cursor < remaining && (text[cursor] == ' ' || text[cursor] == '\t')) cursor++;
        if (cursor < remaining && (text[cursor] == '"' || text[cursor] == '\'')) {
            char close_char = text[cursor++];
            int start = cursor;
            while (cursor < remaining && text[cursor] != close_char) cursor++;
            if (cursor > start && cursor < remaining) {
                add_path_basename_hash(text + start, (size_t)(cursor - start), hashes, count);
            }
            return;
        }
        int start = cursor;
        while (cursor < remaining && text[cursor] != ' ' && text[cursor] != '\t' &&
               text[cursor] != ',' && text[cursor] != ';') {
            cursor++;
        }
        int last_dot = cursor;
        while (last_dot > start && text[last_dot - 1] != '.') last_dot--;
        if (cursor - last_dot >= 2) {
            add_unique_import_hash(hashes, count,
                                   import_hash_lower(text + last_dot, (size_t)(cursor - last_dot)));
        }
        return;
    }

    if (lang == 2 && remaining >= 10) {
        const char *call = strstr(text, "require(");
        if (!call) call = strstr(text, "@import(");
        if (call) {
            const char *quote = call + 8;
            while (*quote == ' ' || *quote == '\t') quote++;
            if (*quote == '\'' || *quote == '"') {
                char close_char = *quote++;
                const char *end = strchr(quote, close_char);
                if (end && end > quote) {
                    add_path_basename_hash(quote, (size_t)(end - quote), hashes, count);
                }
            }
        }
    }
}

static uint32_t metric_hash(uint64_t dev, uint64_t ino)
{
    uint64_t h = (dev * 0x9e3779b97f4a7c15ULL) ^ (ino * 0xbf58476d1ce4e5b9ULL);
    h ^= h >> 30;
    h *= 0xbf58476d1ce4e5b9ULL;
    h ^= h >> 27;
    return (uint32_t)(h & (METRIC_CACHE_CAP - 1));
}

static int ext_eq(const char *ext, const char *lit)
{
    if (!ext) return 0;
    while (*ext && *lit) {
        char a = *ext++, b = *lit++;
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (a != b) return 0;
    }
    return *ext == 0 && *lit == 0;
}

static int classify_lang(const char *name)
{
    /* 0 = plain text, 1 = C/H (statements + C comments), 2 = C-like comments, 3 = # comments */
    const char *dot = strrchr(name, '.');
    if (!dot) {
        if (!strcmp(name, "Makefile") || !strcmp(name, "makefile") || !strcmp(name, "GNUmakefile"))
            return 3;
        return 0;
    }
    if (ext_eq(dot, ".c") || ext_eq(dot, ".h") || ext_eq(dot, ".cc") ||
        ext_eq(dot, ".cpp") || ext_eq(dot, ".cxx") || ext_eq(dot, ".hpp"))
        return 1;
    if (ext_eq(dot, ".js") || ext_eq(dot, ".ts") || ext_eq(dot, ".java") ||
        ext_eq(dot, ".cs") || ext_eq(dot, ".rs") || ext_eq(dot, ".go") ||
        ext_eq(dot, ".zig") || ext_eq(dot, ".glsl"))
        return 2;
    if (ext_eq(dot, ".py") || ext_eq(dot, ".sh") || ext_eq(dot, ".mk") ||
        ext_eq(dot, ".toml") || ext_eq(dot, ".yaml") || ext_eq(dot, ".yml") || ext_eq(dot, ".cmake"))
        return 3;
    return 0;
}

static int is_ident_char(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

static int is_stmt_keyword(const char *w, int n)
{
    if (n == 2) return !memcmp(w, "if", 2) || !memcmp(w, "do", 2);
    if (n == 3) return !memcmp(w, "for", 3);
    if (n == 4) return !memcmp(w, "case", 4);
    if (n == 5) return !memcmp(w, "while", 5);
    if (n == 6) return !memcmp(w, "switch", 6);
    return 0;
}

static const MetricCacheEntry *metric_cache_find(uint64_t dev, uint64_t ino,
                                                 int64_t mtime_sec, int64_t mtime_nsec,
                                                 uint64_t size)
{
    uint32_t slot = metric_hash(dev, ino);
    for (int probe = 0; probe < 16; ++probe) {
        const MetricCacheEntry *entry = &metric_cache[(slot + (uint32_t)probe) & (METRIC_CACHE_CAP - 1)];
        if (entry->valid && entry->dev == dev && entry->ino == ino) {
            if (entry->mtime_sec == mtime_sec && entry->mtime_nsec == mtime_nsec && entry->size == size) {
                return entry;
            }
            return NULL;
        }
    }
    return NULL;
}

static int metric_cache_lookup(uint64_t dev, uint64_t ino,
                               int64_t mtime_sec, int64_t mtime_nsec, uint64_t size,
                               unsigned char *out_binary, unsigned *out_lines,
                               unsigned *out_code_lines, unsigned *out_statements)
{
    const MetricCacheEntry *entry = metric_cache_find(dev, ino, mtime_sec, mtime_nsec, size);
    if (!entry) return 0;
    *out_binary = entry->is_binary;
    *out_lines = entry->lines;
    *out_code_lines = entry->code_lines;
    *out_statements = entry->statements;
    return 1;
}

static void metric_cache_store(uint64_t dev, uint64_t ino,
                               int64_t mtime_sec, int64_t mtime_nsec, uint64_t size,
                               unsigned char is_binary, unsigned lines,
                               unsigned code_lines, unsigned statements,
                               unsigned char import_count,
                               const uint64_t import_hashes[PROJECT_FILE_IMPORTS_MAX])
{
    uint32_t slot = metric_hash(dev, ino);
    MetricCacheEntry *destination = &metric_cache[slot];
    for (int probe = 0; probe < 16; ++probe) {
        MetricCacheEntry *entry = &metric_cache[(slot + (uint32_t)probe) & (METRIC_CACHE_CAP - 1)];
        if (!entry->valid || (entry->dev == dev && entry->ino == ino)) {
            destination = entry;
            break;
        }
    }
    if (import_count > PROJECT_FILE_IMPORTS_MAX) import_count = PROJECT_FILE_IMPORTS_MAX;
    *destination = (MetricCacheEntry){
        .dev = dev,
        .ino = ino,
        .mtime_sec = mtime_sec,
        .mtime_nsec = mtime_nsec,
        .size = size,
        .valid = 1,
        .is_binary = is_binary,
        .import_count = import_count,
        .lines = lines,
        .code_lines = code_lines,
        .statements = statements,
    };
    if (import_hashes && import_count > 0) {
        memcpy(destination->import_hashes, import_hashes, import_count * sizeof(uint64_t));
    }
}

/* Reentrant single linear pass over an open file descriptor (bounded at 1 MiB)
 * computing binary flag, lines, non-blank/non-comment code lines, C statements,
 * and normalized import/include target hashes. */
static void measure_file_fd(int fd, const char *name,
                            unsigned char *out_binary, unsigned *out_lines,
                            unsigned *out_code_lines, unsigned *out_statements,
                            unsigned char *out_import_count,
                            uint64_t out_import_hashes[PROJECT_FILE_IMPORTS_MAX])
{
    *out_binary = 0;
    *out_lines = 0;
    *out_code_lines = 0;
    *out_statements = 0;
    *out_import_count = 0;
    if (fd < 0) return;

    int lang = classify_lang(name);
    int c_comments = (lang == 1 || lang == 2);
    int hash_comments = (lang == 3);
    int count_stmts = (lang == 1);

    unsigned lines = 0, code_lines = 0, statements = 0;
    int in_block_comment = 0, in_line_comment = 0, in_preproc = 0;
    int in_string = 0, escape = 0, line_has_code = 0, line_start = 1;
    int prev_slash = 0, prev_star = 0, prev_backslash = 0;
    int for_pending = 0, for_paren_depth = 0;
    char word[16];
    int word_len = 0;
    char line_buffer[256];
    int line_buffer_length = 0;
    size_t scanned = 0;
    int ended_with_nl = 1;
    unsigned char buf[8192];
    enum { SCAN_CAP = 1024 * 1024 };

    while (scanned < SCAN_CAP) {
        size_t want = sizeof buf;
        if (scanned + want > SCAN_CAP) want = SCAN_CAP - scanned;
        ssize_t n = read(fd, buf, want);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;

        if (scanned < 4096) {
            size_t check = (size_t)n;
            if (scanned + check > 4096) check = 4096 - scanned;
            if (memchr(buf, 0, check)) {
                *out_binary = 1;
                lines = code_lines = statements = 0;
                *out_import_count = 0;
                scanned = 0;
                break;
            }
        }
        scanned += (size_t)n;
        ended_with_nl = (buf[n - 1] == '\n');

        for (ssize_t i = 0; i < n; ++i) {
            unsigned char c = buf[i];
            if (c == '\n') {
                if (line_buffer_length > 0 && *out_import_count < PROJECT_FILE_IMPORTS_MAX) {
                    line_buffer[line_buffer_length] = '\0';
                    extract_line_imports(line_buffer, line_buffer_length, lang,
                                         out_import_hashes, out_import_count);
                }
                line_buffer_length = 0;
                lines++;
                if (line_has_code) code_lines++;
                if (count_stmts && word_len > 0) {
                    if (is_stmt_keyword(word, word_len)) {
                        statements++;
                        if (word_len == 3 && !memcmp(word, "for", 3)) for_pending = 1;
                    }
                    word_len = 0;
                }
                line_has_code = 0;
                in_line_comment = 0;
                if (!prev_backslash) in_preproc = 0;
                in_string = 0;
                escape = 0;
                prev_slash = 0;
                prev_star = 0;
                prev_backslash = 0;
                line_start = 1;
                continue;
            }
            if (c == '\r') continue;

            if (!in_block_comment && !in_line_comment && line_buffer_length < (int)sizeof line_buffer - 1) {
                line_buffer[line_buffer_length++] = (char)c;
            }

            if (in_line_comment) continue;
            if (in_block_comment) {
                if (prev_star && c == '/') {
                    in_block_comment = 0;
                    prev_star = 0;
                } else {
                    prev_star = (c == '*');
                }
                continue;
            }
            if (in_string) {
                line_has_code = 1;
                if (escape) {
                    escape = 0;
                } else if (c == '\\') {
                    escape = 1;
                } else if (c == (unsigned char)in_string) {
                    in_string = 0;
                }
                prev_backslash = (c == '\\');
                continue;
            }
            if (c_comments && prev_slash) {
                prev_slash = 0;
                if (c == '/') {
                    in_line_comment = 1;
                    word_len = 0;
                    continue;
                }
                if (c == '*') {
                    in_block_comment = 1;
                    prev_star = 0;
                    word_len = 0;
                    continue;
                }
                line_has_code = 1;
            }

            if (c == ' ' || c == '\t' || c == '\f' || c == '\v') {
                if (count_stmts && !in_preproc && word_len > 0) {
                    if (is_stmt_keyword(word, word_len)) {
                        statements++;
                        if (word_len == 3 && !memcmp(word, "for", 3)) for_pending = 1;
                    }
                    word_len = 0;
                }
                prev_backslash = 0;
                continue;
            }

            if (line_start) {
                line_start = 0;
                if (hash_comments && c == '#') {
                    in_line_comment = 1;
                    continue;
                }
                if (count_stmts && c == '#') {
                    in_preproc = 1;
                    line_has_code = 1;
                    prev_backslash = 0;
                    continue;
                }
            }

            if (hash_comments && c == '#') {
                in_line_comment = 1;
                continue;
            }
            if (c_comments && c == '/') {
                if (count_stmts && !in_preproc && word_len > 0) {
                    if (is_stmt_keyword(word, word_len)) {
                        statements++;
                        if (word_len == 3 && !memcmp(word, "for", 3)) for_pending = 1;
                    }
                    word_len = 0;
                }
                prev_slash = 1;
                prev_backslash = 0;
                continue;
            }

            line_has_code = 1;
            if (c == '"' || c == '\'') {
                if (count_stmts && !in_preproc && word_len > 0) {
                    if (is_stmt_keyword(word, word_len)) {
                        statements++;
                        if (word_len == 3 && !memcmp(word, "for", 3)) for_pending = 1;
                    }
                    word_len = 0;
                }
                in_string = c;
                escape = 0;
                prev_backslash = 0;
                continue;
            }

            if (count_stmts && !in_preproc) {
                if (is_ident_char(c)) {
                    if (word_len < (int)sizeof word) word[word_len++] = (char)c;
                    else word_len = (int)sizeof word;
                } else {
                    if (word_len > 0) {
                        if (is_stmt_keyword(word, word_len)) {
                            statements++;
                            if (word_len == 3 && !memcmp(word, "for", 3)) for_pending = 1;
                        }
                        word_len = 0;
                    }
                    if (c == '(') {
                        if (for_pending) { for_paren_depth = 1; for_pending = 0; }
                        else if (for_paren_depth > 0) for_paren_depth++;
                    } else if (c == ')') {
                        if (for_paren_depth > 0) for_paren_depth--;
                    } else if (c == ';') {
                        for_pending = 0;
                        if (for_paren_depth == 0) statements++;
                    } else {
                        for_pending = 0;
                    }
                }
            }
            prev_backslash = (c == '\\');
        }
    }
    close(fd);

    if (!*out_binary && scanned > 0 && !ended_with_nl) {
        if (line_buffer_length > 0 && *out_import_count < PROJECT_FILE_IMPORTS_MAX) {
            line_buffer[line_buffer_length] = '\0';
            extract_line_imports(line_buffer, line_buffer_length, lang,
                                 out_import_hashes, out_import_count);
        }
        lines++;
        if (line_has_code) code_lines++;
        if (count_stmts && !in_preproc && word_len > 0 && is_stmt_keyword(word, word_len))
            statements++;
    }

    *out_lines = lines;
    *out_code_lines = code_lines;
    *out_statements = statements;
}

typedef struct {
    int node_index;
    unsigned path_offset;
    unsigned name_offset;
    uint64_t dev;
    uint64_t ino;
    int64_t mtime_sec;
    int64_t mtime_nsec;
    uint64_t size;
    unsigned char is_binary;
    unsigned char import_count;
    unsigned lines;
    unsigned code_lines;
    unsigned statements;
    uint64_t import_hashes[PROJECT_FILE_IMPORTS_MAX];
} MetricWorkItem;

typedef struct {
    unsigned long long generation;
    char root[1024];
    int count;
    MetricWorkItem *items;
    char *path_pool;
    size_t path_pool_used;
    size_t path_pool_capacity;
} MetricBatch;

static pthread_mutex_t metric_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t metric_request_condition = PTHREAD_COND_INITIALIZER;
static pthread_cond_t metric_done_condition = PTHREAD_COND_INITIALIZER;
static pthread_t metric_coordinator_thread;
static LanePool *metric_lane_pool = NULL;
static int metric_worker_started = 0;
static int metric_worker_stopping = 0;
static int metric_worker_busy = 0;
static unsigned long long metric_requested_generation = 0;
static unsigned long long metric_completed_generation = 0;
static unsigned long long applied_metric_generation = 0;
static MetricBatch *queued_metric_batch = NULL;
static MetricBatch *completed_metric_batch = NULL;

static void metric_batch_free(MetricBatch *batch)
{
    if (!batch) return;
    free(batch->items);
    free(batch->path_pool);
    free(batch);
}

static MetricBatch *metric_batch_create(const char *root, unsigned long long generation)
{
    MetricBatch *batch = (MetricBatch *)calloc(1, sizeof(*batch));
    if (!batch) return NULL;
    batch->generation = generation;
    snprintf(batch->root, sizeof batch->root, "%s", root ? root : "");
    batch->items = (MetricWorkItem *)malloc(sizeof(MetricWorkItem) * PROJECT_TREE_MAX);
    batch->path_pool_capacity = 256 * 1024;
    batch->path_pool = (char *)malloc(batch->path_pool_capacity);
    if (!batch->items || !batch->path_pool) {
        metric_batch_free(batch);
        return NULL;
    }
    return batch;
}

static int metric_batch_add(MetricBatch *batch, int node_index,
                            const char *directory_path, size_t directory_path_length,
                            const char *name, size_t name_length, const struct stat *entry_stat)
{
    if (!batch || batch->count >= PROJECT_TREE_MAX) return 0;
    size_t full_length = directory_path_length + 1 + name_length;
    size_t needed = batch->path_pool_used + full_length + 1;
    if (needed > batch->path_pool_capacity) {
        size_t new_capacity = batch->path_pool_capacity * 2;
        while (new_capacity < needed) new_capacity *= 2;
        if (new_capacity > 8 * 1024 * 1024) return 0;
        char *grown = (char *)realloc(batch->path_pool, new_capacity);
        if (!grown) return 0;
        batch->path_pool = grown;
        batch->path_pool_capacity = new_capacity;
    }
    unsigned path_offset = (unsigned)batch->path_pool_used;
    memcpy(batch->path_pool + path_offset, directory_path, directory_path_length);
    batch->path_pool[path_offset + directory_path_length] = '/';
    memcpy(batch->path_pool + path_offset + directory_path_length + 1, name, name_length + 1);
    batch->path_pool_used = needed;

    batch->items[batch->count++] = (MetricWorkItem){
        .node_index = node_index,
        .path_offset = path_offset,
        .name_offset = path_offset + (unsigned)(directory_path_length + 1),
        .dev = (uint64_t)entry_stat->st_dev,
        .ino = (uint64_t)entry_stat->st_ino,
        .mtime_sec = (int64_t)entry_stat->st_mtim.tv_sec,
        .mtime_nsec = (int64_t)entry_stat->st_mtim.tv_nsec,
        .size = entry_stat->st_size > 0 ? (uint64_t)entry_stat->st_size : 0,
    };
    return 1;
}

static void metric_lane_task(void *user_data)
{
    MetricBatch *batch = (MetricBatch *)user_data;
    LaneRange range = lane_range((size_t)batch->count);
    fastc_prof_begin("metric_lane_measure");
    for (size_t index = range.first; index < range.one_past_last; ++index) {
        MetricWorkItem *item = &batch->items[index];
        const char *full_path = batch->path_pool + item->path_offset;
        const char *file_name = batch->path_pool + item->name_offset;
        int fd = open(full_path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0) {
            measure_file_fd(fd, file_name,
                            &item->is_binary, &item->lines,
                            &item->code_lines, &item->statements,
                            &item->import_count, item->import_hashes);
        }
    }
    fastc_prof_end();
    lane_sync();
}

static void *metric_coordinator_main(void *argument)
{
    (void)argument;
    fastc_prof_thread_name("MetricScan0");
    pthread_mutex_lock(&metric_mutex);
    for (;;) {
        while (!metric_worker_stopping && !queued_metric_batch) {
            pthread_cond_wait(&metric_request_condition, &metric_mutex);
        }
        if (metric_worker_stopping) break;
        MetricBatch *batch = queued_metric_batch;
        queued_metric_batch = NULL;
        metric_worker_busy = 1;
        pthread_mutex_unlock(&metric_mutex);

        fastc_prof_begin("metric_spmd_batch");
        lane_pool_run(metric_lane_pool, metric_lane_task, batch);
        fastc_prof_end();

        pthread_mutex_lock(&metric_mutex);
        metric_batch_free(completed_metric_batch);
        completed_metric_batch = batch;
        metric_completed_generation = batch->generation;
        if (!queued_metric_batch) {
            metric_worker_busy = 0;
            pthread_cond_broadcast(&metric_done_condition);
        }
    }
    metric_worker_busy = 0;
    pthread_cond_broadcast(&metric_done_condition);
    pthread_mutex_unlock(&metric_mutex);
    fastc_prof_flush();
    return NULL;
}

static void metric_worker_shutdown(void)
{
    pthread_mutex_lock(&metric_mutex);
    if (!metric_worker_started) {
        metric_batch_free(queued_metric_batch);
        metric_batch_free(completed_metric_batch);
        queued_metric_batch = NULL;
        completed_metric_batch = NULL;
        pthread_mutex_unlock(&metric_mutex);
        return;
    }
    metric_worker_stopping = 1;
    pthread_cond_broadcast(&metric_request_condition);
    pthread_mutex_unlock(&metric_mutex);

    pthread_join(metric_coordinator_thread, NULL);

    pthread_mutex_lock(&metric_mutex);
    metric_worker_started = 0;
    metric_batch_free(queued_metric_batch);
    metric_batch_free(completed_metric_batch);
    queued_metric_batch = NULL;
    completed_metric_batch = NULL;
    lane_pool_destroy(metric_lane_pool);
    metric_lane_pool = NULL;
    pthread_mutex_unlock(&metric_mutex);
}

static void metric_worker_dispatch(MetricBatch *batch)
{
    pthread_mutex_lock(&metric_mutex);
    if (!metric_worker_started) {
        metric_worker_stopping = 0;
        metric_lane_pool = lane_pool_create(0);
        if (pthread_create(&metric_coordinator_thread, NULL, metric_coordinator_main, NULL) == 0) {
            metric_worker_started = 1;
            atexit(metric_worker_shutdown);
        }
    }
    if (!metric_worker_started) {
        pthread_mutex_unlock(&metric_mutex);
        metric_lane_task(batch);
        pthread_mutex_lock(&metric_mutex);
        metric_batch_free(completed_metric_batch);
        completed_metric_batch = batch;
        metric_completed_generation = batch->generation;
        metric_worker_busy = 0;
        pthread_mutex_unlock(&metric_mutex);
        return;
    }
    metric_batch_free(queued_metric_batch);
    queued_metric_batch = batch;
    metric_requested_generation = batch->generation;
    metric_worker_busy = 1;
    pthread_cond_signal(&metric_request_condition);
    pthread_mutex_unlock(&metric_mutex);
}

static int metric_worker_has_update(void)
{
    pthread_mutex_lock(&metric_mutex);
    int ready = (completed_metric_batch != NULL &&
                 completed_metric_batch->generation != applied_metric_generation);
    pthread_mutex_unlock(&metric_mutex);
    return ready;
}

static int metric_worker_is_scanning(void)
{
    pthread_mutex_lock(&metric_mutex);
    int scanning = metric_worker_busy || queued_metric_batch != NULL;
    pthread_mutex_unlock(&metric_mutex);
    return scanning;
}

static int metric_worker_sync(int timeout_milliseconds)
{
    pthread_mutex_lock(&metric_mutex);
    if (!metric_worker_started) {
        pthread_mutex_unlock(&metric_mutex);
        return 1;
    }
    struct timespec wait_until;
    clock_gettime(CLOCK_REALTIME, &wait_until);
    long long add_ns = (long long)timeout_milliseconds * 1000000LL;
    wait_until.tv_sec += add_ns / 1000000000LL;
    wait_until.tv_nsec += add_ns % 1000000000LL;
    if (wait_until.tv_nsec >= 1000000000LL) {
        wait_until.tv_sec += 1;
        wait_until.tv_nsec -= 1000000000LL;
    }
    while (!metric_worker_stopping &&
           (metric_worker_busy || queued_metric_batch != NULL ||
            metric_completed_generation < metric_requested_generation)) {
        if (pthread_cond_timedwait(&metric_done_condition, &metric_mutex, &wait_until) == ETIMEDOUT)
            break;
    }
    int finished = (!metric_worker_busy && queued_metric_batch == NULL);
    pthread_mutex_unlock(&metric_mutex);
    return finished;
}

typedef struct {
    char name[256];
    int is_dir;
    struct stat st;
} ScanChild;

static int compare_scan_children(const void *a, const void *b)
{
    const ScanChild *l = (const ScanChild *)a;
    const ScanChild *r = (const ScanChild *)b;
    if (l->is_dir != r->is_dir) return r->is_dir - l->is_dir;
    return strcmp(l->name, r->name);
}

static unsigned sat_add_u32(unsigned a, unsigned b)
{
    return (UINT_MAX - a < b) ? UINT_MAX : a + b;
}

static unsigned short sat_add_u16(unsigned short a, unsigned short b)
{
    unsigned sum = (unsigned)a + (unsigned)b;
    return sum > 65535u ? (unsigned short)65535u : (unsigned short)sum;
}

typedef struct {
    int node_index;
    int depth;
    unsigned path_offset;
} DirectoryQueueEntry;

typedef struct {
    uint64_t dev;
    uint64_t ino;
    int64_t mtime_sec;
    int64_t mtime_nsec;
    uint64_t size;
    unsigned char valid;
} TreeNodeMetricKey;

#define SCAN_CHILDREN_MAX 4096
#define SCAN_PATH_POOL_MAX (1024 * 1024)
#define COUPLING_TABLE_CAP 65536
#define COUPLING_CHAIN_CAP (PROJECT_TREE_MAX * 2)

typedef struct {
    uint64_t hash;
    uint32_t generation;
    int head_chain;
} CouplingBucket;

typedef struct {
    int node_index;
    int next_chain;
} CouplingChainEntry;

static DirectoryQueueEntry scan_directory_queue[PROJECT_TREE_MAX];
static char scan_directory_paths[SCAN_PATH_POOL_MAX];
static ScanChild scan_children[SCAN_CHILDREN_MAX];
static TreeNodeMetricKey tree_node_keys[PROJECT_TREE_MAX];
static CouplingBucket coupling_table[COUPLING_TABLE_CAP];
static CouplingChainEntry coupling_chains[COUPLING_CHAIN_CAP];
static uint32_t coupling_table_generation = 0;

static void coupling_table_insert(uint64_t hash, int node_index, int *chain_used)
{
    if (!hash || *chain_used >= COUPLING_CHAIN_CAP) return;
    uint32_t mask = COUPLING_TABLE_CAP - 1;
    uint32_t slot = (uint32_t)((hash ^ (hash >> 32)) & mask);
    for (int probe = 0; probe < 32; ++probe) {
        CouplingBucket *bucket = &coupling_table[(slot + (uint32_t)probe) & mask];
        if (bucket->generation != coupling_table_generation) {
            int entry_index = (*chain_used)++;
            coupling_chains[entry_index] = (CouplingChainEntry){
                .node_index = node_index,
                .next_chain = -1,
            };
            bucket->hash = hash;
            bucket->generation = coupling_table_generation;
            bucket->head_chain = entry_index;
            return;
        }
        if (bucket->hash == hash) {
            int entry_index = (*chain_used)++;
            coupling_chains[entry_index] = (CouplingChainEntry){
                .node_index = node_index,
                .next_chain = bucket->head_chain,
            };
            bucket->head_chain = entry_index;
            return;
        }
    }
}

static int coupling_table_lookup(const ProjectView *view, uint64_t hash, int caller_index)
{
    if (!hash) return -1;
    uint32_t mask = COUPLING_TABLE_CAP - 1;
    uint32_t slot = (uint32_t)((hash ^ (hash >> 32)) & mask);
    int caller_parent = view->tree[caller_index].parent;
    for (int probe = 0; probe < 32; ++probe) {
        const CouplingBucket *bucket = &coupling_table[(slot + (uint32_t)probe) & mask];
        if (bucket->generation != coupling_table_generation) return -1;
        if (bucket->hash != hash) continue;
        int fallback = -1;
        int steps = 0;
        for (int chain = bucket->head_chain; chain >= 0 && steps < 16; chain = coupling_chains[chain].next_chain, ++steps) {
            int candidate = coupling_chains[chain].node_index;
            if (candidate == caller_index) continue;
            if (view->tree[candidate].parent == caller_parent) return candidate;
            if (fallback < 0) fallback = candidate;
        }
        return fallback;
    }
    return -1;
}

static void compute_tree_coupling(ProjectView *view)
{
    if (!view || view->tree_count <= 0) return;
    fastc_prof_begin("project_coupling");
    view->max_fan_in = 0;
    view->max_fan_out = 0;
    for (int index = 0; index < view->tree_count; ++index) {
        view->tree[index].fan_in = 0;
        view->tree[index].fan_out = 0;
    }

    if (++coupling_table_generation == 0) {
        memset(coupling_table, 0, sizeof coupling_table);
        coupling_table_generation = 1;
    }
    int chain_used = 0;

    for (int index = 1; index < view->tree_count; ++index) {
        const ProjectTreeNode *node = &view->tree[index];
        if (node->is_dir || node->name_len == 0) continue;
        const char *name = view->tree_names + node->name_off;
        size_t name_length = node->name_len;
        coupling_table_insert(import_hash_lower(name, name_length), index, &chain_used);
        size_t dot_pos = name_length;
        while (dot_pos > 0 && name[dot_pos - 1] != '.') dot_pos--;
        if (dot_pos >= 3) {
            coupling_table_insert(import_hash_lower(name, dot_pos - 1), index, &chain_used);
        }
    }

    for (int index = 1; index < view->tree_count; ++index) {
        ProjectTreeNode *node = &view->tree[index];
        if (node->is_dir || !tree_node_keys[index].valid) continue;
        const TreeNodeMetricKey *key = &tree_node_keys[index];
        const MetricCacheEntry *cached = metric_cache_find(key->dev, key->ino,
                                                           key->mtime_sec, key->mtime_nsec,
                                                           key->size);
        if (!cached || cached->import_count == 0) continue;
        int resolved[PROJECT_FILE_IMPORTS_MAX];
        int resolved_count = 0;
        for (unsigned char imp = 0; imp < cached->import_count; ++imp) {
            int target = coupling_table_lookup(view, cached->import_hashes[imp], index);
            if (target <= 0 || target >= view->tree_count) continue;
            int duplicate = 0;
            for (int r = 0; r < resolved_count; ++r) {
                if (resolved[r] == target) { duplicate = 1; break; }
            }
            if (duplicate) continue;
            resolved[resolved_count++] = target;
            node->fan_out = sat_add_u16(node->fan_out, 1);
            view->tree[target].fan_in = sat_add_u16(view->tree[target].fan_in, 1);
        }
    }

    for (int index = 1; index < view->tree_count; ++index) {
        if (view->tree[index].is_dir) continue;
        if (view->tree[index].fan_in > view->max_fan_in) view->max_fan_in = view->tree[index].fan_in;
        if (view->tree[index].fan_out > view->max_fan_out) view->max_fan_out = view->tree[index].fan_out;
    }
    fastc_prof_end();
}

static void load_persisted_metrics(const char *root)
{
    if (!root || !*root) return;
    fastc_prof_begin("project_load_metrics_cache");
    ProjectMetricRecord *records = (ProjectMetricRecord *)malloc(sizeof(ProjectMetricRecord) * PROJECT_TREE_MAX);
    if (!records) { fastc_prof_end(); return; }
    int count = project_store_load_metrics(root, records, PROJECT_TREE_MAX);
    for (int index = 0; index < count; ++index) {
        const ProjectMetricRecord *record = &records[index];
        metric_cache_store(record->dev, record->ino, record->mtime_sec, record->mtime_nsec,
                           record->size, record->is_binary, record->lines, record->code_lines,
                           record->statements, record->import_count, record->import_hashes);
    }
    free(records);
    fastc_prof_end();
}

static void save_persisted_metrics(const char *root, const ProjectView *view)
{
    if (!root || !*root || !view || view->tree_count <= 1) return;
    fastc_prof_begin("project_save_metrics_cache");
    ProjectMetricRecord *records = (ProjectMetricRecord *)malloc(sizeof(ProjectMetricRecord) * (size_t)view->tree_count);
    if (!records) { fastc_prof_end(); return; }
    int count = 0;
    for (int index = 1; index < view->tree_count; ++index) {
        if (view->tree[index].is_dir || !tree_node_keys[index].valid) continue;
        const TreeNodeMetricKey *key = &tree_node_keys[index];
        const MetricCacheEntry *cached = metric_cache_find(key->dev, key->ino,
                                                           key->mtime_sec, key->mtime_nsec,
                                                           key->size);
        if (!cached) continue;
        ProjectMetricRecord *record = &records[count++];
        record->dev = cached->dev;
        record->ino = cached->ino;
        record->mtime_sec = cached->mtime_sec;
        record->mtime_nsec = cached->mtime_nsec;
        record->size = cached->size;
        record->is_binary = cached->is_binary;
        record->import_count = cached->import_count;
        record->lines = cached->lines;
        record->code_lines = cached->code_lines;
        record->statements = cached->statements;
        if (cached->import_count > 0) {
            memcpy(record->import_hashes, cached->import_hashes,
                   cached->import_count * sizeof(uint64_t));
        }
    }
    if (count > 0) {
        project_store_save_metrics(root, records, count);
    }
    free(records);
    fastc_prof_end();
}

static void aggregate_tree_directories(ProjectView *view)
{
    for (int index = 0; index < view->tree_count; ++index) {
        if (view->tree[index].is_dir) {
            view->tree[index].bytes = 0;
            view->tree[index].lines = 0;
            view->tree[index].code_lines = 0;
            view->tree[index].statements = 0;
            view->tree[index].fan_in = 0;
            view->tree[index].fan_out = 0;
        }
    }
    for (int index = view->tree_count - 1; index > 0; --index) {
        int parent_index = view->tree[index].parent;
        if (parent_index >= 0 && parent_index < view->tree_count) {
            view->tree[parent_index].bytes = sat_add_u32(view->tree[parent_index].bytes, view->tree[index].bytes);
            view->tree[parent_index].lines = sat_add_u32(view->tree[parent_index].lines, view->tree[index].lines);
            view->tree[parent_index].code_lines = sat_add_u32(view->tree[parent_index].code_lines, view->tree[index].code_lines);
            view->tree[parent_index].statements = sat_add_u32(view->tree[parent_index].statements, view->tree[index].statements);
            view->tree[parent_index].fan_in = sat_add_u16(view->tree[parent_index].fan_in, view->tree[index].fan_in);
            view->tree[parent_index].fan_out = sat_add_u16(view->tree[parent_index].fan_out, view->tree[index].fan_out);
        }
    }
}

static unsigned long long next_tree_scan_generation = 0;

static int apply_completed_metrics(ProjectView *view)
{
    pthread_mutex_lock(&metric_mutex);
    MetricBatch *batch = completed_metric_batch;
    if (!batch || batch->generation == applied_metric_generation) {
        pthread_mutex_unlock(&metric_mutex);
        return 0;
    }
    completed_metric_batch = NULL;
    applied_metric_generation = batch->generation;
    int still_scanning = metric_worker_busy || queued_metric_batch != NULL;
    pthread_mutex_unlock(&metric_mutex);

    fastc_prof_begin("project_apply_metrics");
    for (int index = 0; index < batch->count; ++index) {
        const MetricWorkItem *item = &batch->items[index];
        metric_cache_store(item->dev, item->ino, item->mtime_sec, item->mtime_nsec, item->size,
                           item->is_binary, item->lines, item->code_lines, item->statements,
                           item->import_count, item->import_hashes);
    }

    int applied_to_view = 0;
    if (view && !strcmp(view->root, batch->root)) {
        for (int index = 0; index < batch->count; ++index) {
            const MetricWorkItem *item = &batch->items[index];
            if (item->node_index > 0 && item->node_index < view->tree_count &&
                !view->tree[item->node_index].is_dir) {
                ProjectTreeNode *node = &view->tree[item->node_index];
                node->is_binary = item->is_binary;
                node->lines = item->lines;
                node->code_lines = item->code_lines;
                node->statements = item->statements;
            }
        }
        compute_tree_coupling(view);
        aggregate_tree_directories(view);
        view->tree_scanning = still_scanning;
        if (!still_scanning && batch->count > 0) {
            save_persisted_metrics(view->root, view);
        }
        applied_to_view = 1;
    }
    metric_batch_free(batch);
    fastc_prof_end();
    return applied_to_view;
}

/* Two-phase iterative BFS tree scan: Phase 1 stats all nodes and populates
 * cached metrics immediately; Phase 2 fans >32 uncached files across SPMD lanes. */
static void scan_tree(int allow_async_dispatch)
{
    fastc_prof_begin("project_scan_tree");
    memset(next.tree, 0, sizeof next.tree);
    memset(next.tree_names, 0, sizeof next.tree_names);
    memset(tree_node_keys, 0, sizeof tree_node_keys);
    next.tree_count = 0;
    next.tree_truncated = 0;
    next.tree_scanning = 0;
    next.tree_names_used = 1;
    if (!*next.root) { fastc_prof_end(); return; }

    next.tree[0] = (ProjectTreeNode){
        .parent = -1,
        .first_child = -1,
        .next_sibling = -1,
        .name_off = 0,
        .name_len = 0,
        .is_dir = 1,
    };
    next.tree_count = 1;

    MetricBatch *pending_batch = NULL;
    unsigned long long scan_generation = ++next_tree_scan_generation;

    int queue_head = 0;
    int queue_tail = 0;
    unsigned path_pool_used = 0;
    size_t root_length = strlen(next.root);
    if (root_length + 1 > SCAN_PATH_POOL_MAX) {
        fastc_prof_end();
        return;
    }
    memcpy(scan_directory_paths, next.root, root_length + 1);
    path_pool_used = (unsigned)(root_length + 1);
    scan_directory_queue[queue_tail++] = (DirectoryQueueEntry){
        .node_index = 0,
        .depth = 0,
        .path_offset = 0,
    };

    while (queue_head < queue_tail) {
        DirectoryQueueEntry work = scan_directory_queue[queue_head++];
        const char *directory_path = scan_directory_paths + work.path_offset;

        if (work.depth >= PROJECT_TREE_DEPTH_MAX) {
            next.tree_truncated = 1;
            continue;
        }

        DIR *directory = opendir(directory_path);
        if (!directory) continue;
        int directory_fd = dirfd(directory);
        int child_count = 0;

        for (;;) {
            struct dirent *entry = readdir(directory);
            if (!entry) break;
            const char *name = entry->d_name;
            if (!strcmp(name, ".") || !strcmp(name, "..") || strlen(name) >= 256) continue;
            struct stat entry_stat;
            if (fstatat(directory_fd, name, &entry_stat, AT_SYMLINK_NOFOLLOW)) continue;
            int is_directory = S_ISDIR(entry_stat.st_mode) != 0;
            int is_regular = S_ISREG(entry_stat.st_mode) != 0;
            if (!is_directory && !is_regular) continue;
            if (is_directory && name[0] == '.') continue;
            if (child_count == SCAN_CHILDREN_MAX) {
                next.tree_truncated = 1;
                break;
            }
            strcpy(scan_children[child_count].name, name);
            scan_children[child_count].is_dir = is_directory;
            scan_children[child_count].st = entry_stat;
            child_count++;
        }

        qsort(scan_children, (size_t)child_count, sizeof scan_children[0], compare_scan_children);

        int previous_sibling = -1;
        size_t directory_path_length = strlen(directory_path);
        for (int index = 0; index < child_count; ++index) {
            size_t name_length = strlen(scan_children[index].name);
            if (next.tree_count >= PROJECT_TREE_MAX ||
                next.tree_names_used + name_length + 1 > PROJECT_TREE_NAMES_MAX) {
                next.tree_truncated = 1;
                break;
            }
            int node_index = next.tree_count++;
            unsigned name_offset = next.tree_names_used;
            memcpy(next.tree_names + name_offset, scan_children[index].name, name_length + 1);
            next.tree_names_used += (unsigned)(name_length + 1);

            ProjectTreeNode *node = &next.tree[node_index];
            node->parent = work.node_index;
            node->first_child = -1;
            node->next_sibling = -1;
            node->name_off = name_offset;
            node->name_len = (unsigned short)name_length;
            node->is_dir = (unsigned char)scan_children[index].is_dir;

            if (previous_sibling < 0) next.tree[work.node_index].first_child = node_index;
            else next.tree[previous_sibling].next_sibling = node_index;
            previous_sibling = node_index;

            if (scan_children[index].is_dir) {
                size_t child_path_length = directory_path_length + 1 + name_length;
                if (queue_tail < PROJECT_TREE_MAX &&
                    path_pool_used + child_path_length + 1 <= SCAN_PATH_POOL_MAX) {
                    unsigned child_path_offset = path_pool_used;
                    memcpy(scan_directory_paths + child_path_offset, directory_path, directory_path_length);
                    scan_directory_paths[child_path_offset + directory_path_length] = '/';
                    memcpy(scan_directory_paths + child_path_offset + directory_path_length + 1,
                           scan_children[index].name, name_length + 1);
                    path_pool_used += (unsigned)(child_path_length + 1);
                    scan_directory_queue[queue_tail++] = (DirectoryQueueEntry){
                        .node_index = node_index,
                        .depth = work.depth + 1,
                        .path_offset = child_path_offset,
                    };
                } else {
                    next.tree_truncated = 1;
                }
            } else {
                const struct stat *file_stat = &scan_children[index].st;
                uint64_t file_size = file_stat->st_size > 0 ? (uint64_t)file_stat->st_size : 0;
                node->bytes = file_size > UINT_MAX ? UINT_MAX : (unsigned)file_size;
                tree_node_keys[node_index] = (TreeNodeMetricKey){
                    .dev = (uint64_t)file_stat->st_dev,
                    .ino = (uint64_t)file_stat->st_ino,
                    .mtime_sec = (int64_t)file_stat->st_mtim.tv_sec,
                    .mtime_nsec = (int64_t)file_stat->st_mtim.tv_nsec,
                    .size = file_size,
                    .valid = 1,
                };
                if (!metric_cache_lookup((uint64_t)file_stat->st_dev, (uint64_t)file_stat->st_ino,
                                         (int64_t)file_stat->st_mtim.tv_sec,
                                         (int64_t)file_stat->st_mtim.tv_nsec, file_size,
                                         &node->is_binary, &node->lines,
                                         &node->code_lines, &node->statements)) {
                    if (!pending_batch) pending_batch = metric_batch_create(next.root, scan_generation);
                    if (pending_batch) {
                        metric_batch_add(pending_batch, node_index,
                                         directory_path, directory_path_length,
                                         scan_children[index].name, name_length, file_stat);
                    }
                }
            }
        }
        closedir(directory);
    }

    int measured_inline = 0;
    if (pending_batch && pending_batch->count > 0) {
        if (pending_batch->count <= 32) {
            for (int index = 0; index < pending_batch->count; ++index) {
                MetricWorkItem *item = &pending_batch->items[index];
                const char *full_path = pending_batch->path_pool + item->path_offset;
                const char *file_name = pending_batch->path_pool + item->name_offset;
                int fd = open(full_path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
                if (fd >= 0) {
                    measure_file_fd(fd, file_name,
                                    &item->is_binary, &item->lines,
                                    &item->code_lines, &item->statements,
                                    &item->import_count, item->import_hashes);
                }
                metric_cache_store(item->dev, item->ino, item->mtime_sec, item->mtime_nsec, item->size,
                                   item->is_binary, item->lines, item->code_lines, item->statements,
                                   item->import_count, item->import_hashes);
                ProjectTreeNode *node = &next.tree[item->node_index];
                node->is_binary = item->is_binary;
                node->lines = item->lines;
                node->code_lines = item->code_lines;
                node->statements = item->statements;
            }
            measured_inline = 1;
            metric_batch_free(pending_batch);
        } else if (allow_async_dispatch) {
            next.tree_scanning = 1;
            metric_worker_dispatch(pending_batch);
        } else {
            next.tree_scanning = 1;
            metric_batch_free(pending_batch);
        }
    } else {
        metric_batch_free(pending_batch);
    }

    compute_tree_coupling(&next);
    aggregate_tree_directories(&next);
    if (measured_inline) {
        save_persisted_metrics(next.root, &next);
    }
    fastc_prof_end();
}

static float wrap_hue_deg(float deg)
{
    if (!(deg == deg) || deg > 1e6f || deg < -1e6f) return 0.0f;
    while (deg < 0.0f) deg += 360.0f;
    while (deg >= 360.0f) deg -= 360.0f;
    return deg;
}

static void hue_rule_set(const char *raw_key, float hue_deg, float chroma)
{
    if (!raw_key || !*raw_key) return;
    char key[24];
    size_t len = 0;
    while (raw_key[len] && len + 1 < sizeof key) {
        unsigned char c = (unsigned char)raw_key[len];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        key[len++] = (char)c;
    }
    key[len] = '\0';
    if (!len) return;
    hue_deg = wrap_hue_deg(hue_deg);
    if (!(chroma == chroma) || chroma < 0.0f) chroma = 0.0f;
    if (chroma > 0.30f) chroma = 0.30f;

    for (int i = 0; i < next.hue_rule_count; ++i) {
        if (!strcmp(next.hue_rules[i].ext, key)) {
            next.hue_rules[i].hue_deg = hue_deg;
            next.hue_rules[i].chroma = chroma;
            return;
        }
    }
    if (next.hue_rule_count >= PROJECT_HUE_RULES_MAX) return;
    ProjectHueRule *r = &next.hue_rules[next.hue_rule_count++];
    memcpy(r->ext, key, len + 1);
    r->hue_deg = hue_deg;
    r->chroma = chroma;
}

/* Parse simple `key = hue_deg [chroma]` lines (# comments, blank lines ignored). */
static void load_hue_config_file(const char *path)
{
    if (!path || !*path) return;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return;
    struct stat st;
    char buf[8192];
    size_t total = 0;
    int ok = !fstat(fd, &st) && S_ISREG(st.st_mode);
    while (ok && total + 1 < sizeof buf) {
        ssize_t n = read(fd, buf + total, sizeof buf - 1 - total);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        total += (size_t)n;
    }
    close(fd);
    if (!ok || total == 0) return;
    buf[total] = '\0';

    const char *p = buf;
    while (*p) {
        const char *line_end = strchr(p, '\n');
        size_t llen = line_end ? (size_t)(line_end - p) : strlen(p);
        char line[256];
        size_t copy = llen < sizeof line - 1 ? llen : sizeof line - 1;
        memcpy(line, p, copy);
        line[copy] = '\0';
        p = line_end ? line_end + 1 : p + llen;

        char *hash = strchr(line, '#');
        if (hash) *hash = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = line;
        while (*k == ' ' || *k == '\t' || *k == '\r') k++;
        size_t klen = strlen(k);
        while (klen > 0 && (k[klen - 1] == ' ' || k[klen - 1] == '\t' || k[klen - 1] == '\r'))
            k[--klen] = '\0';
        if (!klen) continue;

        float deg = 0.0f, chroma = 0.0f;
        int parsed = sscanf(eq + 1, " %f %f", &deg, &chroma);
        if (parsed >= 1) hue_rule_set(k, deg, parsed >= 2 ? chroma : 0.0f);
    }
}

static void load_hue_rules(void)
{
    memset(next.hue_rules, 0, sizeof next.hue_rules);
    next.hue_rule_count = 0;

    /* Built-in Oklch hue defaults (degrees). Overridable via config files. */
    hue_rule_set(".c",        248.0f, 0.112f);
    hue_rule_set(".cc",       248.0f, 0.112f);
    hue_rule_set(".cpp",      248.0f, 0.112f);
    hue_rule_set(".cxx",      248.0f, 0.112f);
    hue_rule_set(".h",        194.0f, 0.102f);
    hue_rule_set(".hpp",      194.0f, 0.102f);
    hue_rule_set(".py",       148.0f, 0.108f);
    hue_rule_set(".sh",       148.0f, 0.108f);
    hue_rule_set(".mk",       148.0f, 0.108f);
    hue_rule_set("makefile",  148.0f, 0.108f);
    hue_rule_set(".md",        68.0f, 0.104f);
    hue_rule_set(".txt",       68.0f, 0.104f);
    hue_rule_set(".json",     306.0f, 0.105f);
    hue_rule_set(".toml",     306.0f, 0.105f);
    hue_rule_set(".yaml",     306.0f, 0.105f);
    hue_rule_set(".yml",      306.0f, 0.105f);
    hue_rule_set(".rs",        32.0f, 0.112f);
    hue_rule_set(".go",       216.0f, 0.108f);
    hue_rule_set(".js",        92.0f, 0.105f);
    hue_rule_set(".ts",       232.0f, 0.110f);

    /* User global config: legacy colors.conf, then managerc.ini + project .managerc.ini. */
    char cfg_path[2048];
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg == '/') {
        if (snprintf(cfg_path, sizeof cfg_path, "%s/managerc/colors.conf", xdg) < (int)sizeof cfg_path)
            load_hue_config_file(cfg_path);
    } else {
        const char *home = getenv("HOME");
        if (home && *home == '/') {
            if (snprintf(cfg_path, sizeof cfg_path, "%s/.config/managerc/colors.conf", home) < (int)sizeof cfg_path)
                load_hue_config_file(cfg_path);
        }
    }

    config_ini_load_all(next.root, &next.options,
                        next.hue_rules, &next.hue_rule_count,
                        next.options_path, sizeof next.options_path,
                        next.options_diag, sizeof next.options_diag);

    /* Project-local legacy override: <project_root>/.managerc_colors */
    if (*next.root) {
        if (snprintf(cfg_path, sizeof cfg_path, "%s/.managerc_colors", next.root) < (int)sizeof cfg_path)
            load_hue_config_file(cfg_path);
    }
}

static int fail(const char *message)
{
    snprintf(current.status, sizeof current.status, "%s", message);
    ++current.revision;
    return 0;
}

static void publish(void)
{
    fastc_prof_begin("project_publish");
    int git_changed = (current.git_revision == 0 ||
                       next.git_available != current.git_available ||
                       next.git_scanning != current.git_scanning ||
                       next.git_max_commits != current.git_max_commits ||
                       next.git_max_diff_lines != current.git_max_diff_lines ||
                       next.git_oldest_commit != current.git_oldest_commit ||
                       next.git_newest_commit != current.git_newest_commit ||
                       next.git_modified_files != current.git_modified_files ||
                       next.git_added_files != current.git_added_files ||
                       next.git_untracked_files != current.git_untracked_files ||
                       next.git_conflict_files != current.git_conflict_files ||
                       next.git_author_count != current.git_author_count ||
                       strcmp(next.git_branch, current.git_branch) != 0);
    int tree_changed = (current.tree_revision == 0 ||
                        git_changed ||
                        next.tree_count != current.tree_count ||
                        next.tree_truncated != current.tree_truncated ||
                        next.tree_scanning != current.tree_scanning ||
                        next.tree_names_used != current.tree_names_used ||
                        next.hue_rule_count != current.hue_rule_count ||
                        next.max_fan_in != current.max_fan_in ||
                        next.max_fan_out != current.max_fan_out ||
                        (next.tree_count > 0 && memcmp(next.tree, current.tree, (size_t)next.tree_count * sizeof(ProjectTreeNode)) != 0) ||
                        (next.tree_names_used > 0 && memcmp(next.tree_names, current.tree_names, next.tree_names_used) != 0) ||
                        (next.hue_rule_count > 0 && memcmp(next.hue_rules, current.hue_rules, (size_t)next.hue_rule_count * sizeof(ProjectHueRule)) != 0));
    int source_changed = (current.source_revision == 0 ||
                          next.length != current.length ||
                          strcmp(next.selected, current.selected) != 0 ||
                          (next.length > 0 && memcmp(next.source, current.source, next.length) != 0));
    int diff_changed = (current.diff_revision == 0 ||
                        next.diff_scanning != current.diff_scanning ||
                        next.diff_truncated != current.diff_truncated ||
                        next.diff_length != current.diff_length ||
                        strcmp(next.diff_target, current.diff_target) != 0 ||
                        (next.diff_length > 0 && memcmp(next.diff_text, current.diff_text, next.diff_length) != 0));
    int decision_changed = (current.decision_revision == 0 ||
                            next.decision_scanning != current.decision_scanning ||
                            next.decision_scope != current.decision_scope ||
                            next.decision_count != current.decision_count ||
                            next.decision_total_found != current.decision_total_found ||
                            next.decision_pending_count != current.decision_pending_count ||
                            next.decision_rejected_count != current.decision_rejected_count ||
                            next.decision_explain_count != current.decision_explain_count ||
                            next.decision_locked_count != current.decision_locked_count ||
                            next.decision_accepted_count != current.decision_accepted_count ||
                            strcmp(next.decision_checkpoint, current.decision_checkpoint) != 0 ||
                            strcmp(next.decision_head, current.decision_head) != 0 ||
                            next.decision_raw_diff_len != current.decision_raw_diff_len ||
                            next.decision_raw_log_len != current.decision_raw_log_len ||
                            next.decision_raw_notes_len != current.decision_raw_notes_len ||
                            next.decision_raw_truncated != current.decision_raw_truncated ||
                            (next.decision_count > 0 &&
                             memcmp(next.decisions, current.decisions,
                                    (size_t)next.decision_count * sizeof(ProjectDecision)) != 0));
    int options_changed = (current.options_revision == 0 ||
                           memcmp(&next.options, &current.options, sizeof(next.options)) != 0 ||
                           strcmp(next.options_path, current.options_path) != 0 ||
                           strcmp(next.options_diag, current.options_diag) != 0);
    int history_changed = (current.history_revision == 0 ||
                           next.history_available != current.history_available ||
                           next.history_scanning != current.history_scanning ||
                           next.history_total_commits != current.history_total_commits ||
                           next.history_count != current.history_count ||
                           next.history_series_count != current.history_series_count ||
                           (next.history_count > 0 && memcmp(next.history_points, current.history_points,
                                                             (size_t)next.history_count * sizeof(ProjectHistoryPoint)) != 0));
    next.revision = current.revision + 1;
    next.tree_revision = tree_changed ? (current.tree_revision + 1) : current.tree_revision;
    next.source_revision = source_changed ? (current.source_revision + 1) : current.source_revision;
    next.options_revision = options_changed ? (current.options_revision + 1) : current.options_revision;
    next.git_revision = git_changed ? (current.git_revision + 1) : current.git_revision;
    next.diff_revision = diff_changed ? (current.diff_revision + 1) : current.diff_revision;
    next.decision_revision = decision_changed ? (current.decision_revision + 1) : current.decision_revision;
    next.history_revision = history_changed ? (current.history_revision + 1) : current.history_revision;
    current = next;
    fastc_prof_end();
}

/* Resolve again on refresh: a path component may have become a symlink. */
static int resolve(const char *relative, char path[2048], char normalized[1024])
{
    if (!*next.root || *relative == '/' || strlen(relative) >= 1024) return 0;
    snprintf(path, 2048, "%s/%s", next.root, relative);
    char *full = realpath(path, NULL);
    if (!full) return 0;
    size_t n = strlen(next.root);
    int ok = !strncmp(full, next.root, n) &&
             (n == 1 || !full[n] || full[n] == '/');
    if (ok) {
        const char *suffix = full + n;
        if (*suffix == '/') ++suffix;
        ok = strlen(suffix) < 1024;
        if (ok) {
            strcpy(path, full);
            memset(normalized, 0, 1024);
            strcpy(normalized, suffix);
        }
    }
    free(full);
    return ok;
}

static int compare_entries(const void *a, const void *b)
{
    const __typeof__(next.entries[0]) *left = a, *right = b;
    if (left->directory != right->directory)
        return right->directory - left->directory;
    return strcmp(left->name, right->name);
}

static int browse(const char *relative)
{
    char path[2048], directory[1024];
    if (!resolve(relative, path, directory)) return 0;
    DIR *dir = opendir(path);
    if (!dir) return 0;
    memcpy(next.directory, directory, sizeof directory);
    memset(next.entries, 0, sizeof next.entries);
    next.entry_count = 0;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) break;
        const char *name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..") || strlen(name) >= 256) continue;
        struct stat st;
        if (fstatat(dirfd(dir), name, &st, AT_SYMLINK_NOFOLLOW) ||
            (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode))) continue;
        if (next.entry_count == 512) {
            strcpy(next.status, "Directory limited to 512 entries");
            errno = 0;
            break;
        }
        int i = next.entry_count++;
        strcpy(next.entries[i].name, name);
        next.entries[i].directory = S_ISDIR(st.st_mode) != 0;
    }
    int ok = !errno;
    closedir(dir);
    qsort(next.entries, next.entry_count, sizeof next.entries[0], compare_entries);
    return ok;
}

static int read_source(const char *relative)
{
    char path[2048], selected[1024];
    if (!resolve(relative, path, selected)) return 0;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return 0;
    struct stat st;
    int ok = !fstat(fd, &st) && S_ISREG(st.st_mode);
    memset(next.source, 0, sizeof next.source);
    size_t length = 0;
    while (ok && length < sizeof next.source) {
        ssize_t n = read(fd, next.source + length, sizeof next.source - length);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            ok = n == 0;
            break;
        }
        length += n;
    }
    close(fd);
    if (!ok || memchr(next.source, 0, length)) return 0;
    if (length > PROJECT_SOURCE_MAX) {
        length = PROJECT_SOURCE_MAX;
        next.source[length] = 0;
        strcpy(next.status, "Source truncated to 256 KiB");
    }
    next.length = length;
    memcpy(next.selected, selected, sizeof selected);
    return 1;
}

static void persist(void)
{
    fastc_prof_begin("project_persist");
    if (!project_store_save(next.root, next.selected))
        strcpy(next.status, "Could not save project state");
    memset(next.recent, 0, sizeof next.recent);
    next.recent_count = project_store_recent(next.recent);
    fastc_prof_end();
}

static int open_project(const char *path, int initial)
{
    char *root = realpath(path, NULL);
    if (!root || strlen(root) >= sizeof next.root) {
        free(root);
        return 0;
    }
    memset(&next, 0, sizeof next);
    strcpy(next.root, root);
    free(root);
    if (!browse("")) return 0;
    load_persisted_metrics(next.root);
    scan_tree(1);
    load_hue_rules();
    project_store_load_preferences(next.root, &next.prefs);
    next.prefs_revision = current.prefs_revision + 1;
    project_store_load_decisions(next.root, &decision_store);
    next.decision_scope = decision_store.scope;
    snprintf(next.decision_checkpoint, sizeof next.decision_checkpoint, "%s",
             decision_store.checkpoint);
    applied_git_sequence = 0;
    applied_diff_sequence = 0;
    applied_decision_sequence = 0;
    applied_history_sequence = 0;
    last_git_stamp = compute_git_stamp(next.root);
    git_service_set_root(next.root);
    next.git_scanning = 1;
    decision_service_set_root(next.root, decision_store.scope, decision_store.checkpoint);
    next.decision_scanning = 1;
    char selected[1024] = "";
    int saved = project_store_load(next.root, selected);
    if (!saved && initial) strcpy(selected, "apps/demo/app.c");
    if (*selected && !read_source(selected)) {
        memset(next.source, 0, sizeof next.source);
        if (saved) strcpy(next.status, "Saved source unavailable");
    }
    if (last_git_stamp != 0) {
        git_service_request_diff(next.root, next.selected);
        next.diff_scanning = 1;
    }
    persist();
    publish();
    poll_error = 0;
    return 1;
}

static void refresh(void)
{
    fastc_prof_begin("project_refresh");
    next = current;
    memset(next.status, 0, sizeof next.status);
    int error = 0;
    if (!browse(current.directory)) {
        next.entry_count = 0;
        memset(next.entries, 0, sizeof next.entries);
        error = 1;
        strcpy(next.status, "Directory unavailable");
    }
    int allow_async = !metric_worker_is_scanning();
    scan_tree(allow_async);
    if (!allow_async) next.tree_scanning = 1;
    load_hue_rules();
    git_service_apply(&next, &applied_git_sequence);
    git_service_apply_diff(&next, &applied_diff_sequence);
    git_service_apply_history(&next, &applied_history_sequence);
    decision_service_apply(&next, &decision_store, &applied_decision_sequence);
    if (*current.selected && !read_source(current.selected)) {
        next.length = 0;
        memset(next.source, 0, sizeof next.source);
        error = 1;
        strcpy(next.status, "Selected source unavailable");
    }
    uint64_t git_stamp = compute_git_stamp(next.root);
    int files_changed = (next.tree_count != current.tree_count ||
                         next.tree_names_used != current.tree_names_used ||
                         next.length != current.length ||
                         (next.tree_count > 0 && memcmp(next.tree, current.tree, (size_t)next.tree_count * sizeof(ProjectTreeNode)) != 0));
    int git_stamp_changed = (git_stamp != last_git_stamp);
    if (git_stamp_changed || (current.git_available && files_changed)) {
        last_git_stamp = git_stamp;
        git_service_request_refresh();
        decision_service_request_refresh(decision_store.scope, decision_store.checkpoint);
        next.decision_scanning = 1;
        if (current.git_available || git_stamp != 0) {
            git_service_request_diff(next.root, *current.diff_target ? current.diff_target : next.selected);
            next.diff_scanning = 1;
            if (current.history_available && git_stamp_changed) {
                git_service_request_history(next.root);
                next.history_scanning = 1;
            }
        }
    }
    /* Keep request diagnostics until the underlying view changes. */
    if (!error && !poll_error && !*next.status) {
        memcpy(next.status, current.status, sizeof next.status);
        if (!memcmp(&next, &current, sizeof next)) { fastc_prof_end(); return; }
        memset(next.status, 0, sizeof next.status);
    }
    poll_error = error;
    if (memcmp(&next, &current, sizeof next)) publish();
    fastc_prof_end();
}

const ProjectView *project_current(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    long long ms = now.tv_sec * 1000LL + now.tv_nsec / 1000000;
    if (!current.revision) {
        char paths[8][1024];
        if ((project_store_recent(paths) <= 0 || !open_project(paths[0], 0)) &&
            !open_project(".", 1)) fail("Cannot open working directory");
    } else if (*current.root && (metric_worker_has_update() ||
                                 git_service_has_update(applied_git_sequence) ||
                                 git_service_has_diff_update(applied_diff_sequence) ||
                                 git_service_has_history_update(applied_history_sequence) ||
                                 decision_service_has_update(applied_decision_sequence))) {
        next = current;
        apply_completed_metrics(&next);
        if (git_service_has_update(applied_git_sequence)) {
            git_service_apply(&next, &applied_git_sequence);
        }
        if (git_service_has_diff_update(applied_diff_sequence)) {
            git_service_apply_diff(&next, &applied_diff_sequence);
        }
        if (git_service_has_history_update(applied_history_sequence)) {
            git_service_apply_history(&next, &applied_history_sequence);
        }
        if (decision_service_has_update(applied_decision_sequence)) {
            decision_service_apply(&next, &decision_store, &applied_decision_sequence);
            project_store_save_redirects(next.root, next.decisions, next.decision_count);
        }
        if (memcmp(&next, &current, sizeof next)) publish();
        return &current;
    } else if (ms < deadline) return &current;
    else if (*current.root) refresh();
    deadline = ms + (current.tree_count >= 512 ? 2000 : 200);
    return &current;
}

/* Keep the first eight matches in lexical order, independent of readdir order. */
static void complete(const char *query)
{
    next.open_result = 0;
    next.suggestion_count = 0;
    memset(next.suggestions, 0, sizeof next.suggestions);
    memset(next.query, 0, sizeof next.query);
    if (snprintf(next.query, sizeof next.query, "%s", query) >= (int)sizeof next.query) return;

    const char *slash = strrchr(query, '/');
    const char *prefix = slash ? slash + 1 : query;
    int base = (int)(prefix - query);
    int length = (int)strlen(prefix);
    char parent[256] = ".";
    if (base) snprintf(parent, sizeof parent, "%.*s", base, query);
    char *full = realpath(parent, NULL);
    if (!full) return;
    DIR *dir = opendir(full);
    if (dir) {
        struct dirent *entry;
        while ((entry = readdir(dir))) {
            const char *name = entry->d_name;
            if (strncmp(name, prefix, length) || !strcmp(name, ".") || !strcmp(name, "..")) continue;
            struct stat st;
            if (fstatat(dirfd(dir), name, &st, 0) || !S_ISDIR(st.st_mode)) continue;
            char path[1024];
            int n = snprintf(path, sizeof path, "%s%s%s/", full, full[1] ? "/" : "", name);
            if (n < 0 || n >= (int)sizeof path) continue;
            int i = 0;
            while (i < next.suggestion_count && strcmp(next.suggestions[i], path) < 0) ++i;
            if (i == 8) continue;
            if (next.suggestion_count < 8) ++next.suggestion_count;
            for (int j = next.suggestion_count - 1; j > i; --j)
                strcpy(next.suggestions[j], next.suggestions[j - 1]);
            strcpy(next.suggestions[i], path);
        }
        closedir(dir);
    }
    free(full);
}

static int parse_preferences_command(const char *arguments, ProjectPreferences *preferences)
{
    ProjectPreferences parsed = {0};
    const char *cursor = arguments;
    int values[4];
    for (int index = 0; index < 4; ++index) {
        while (*cursor == ' ') cursor++;
        if (!*cursor) return 0;
        char *end = NULL;
        errno = 0;
        long number = strtol(cursor, &end, 10);
        if (errno || end == cursor || (*end != ' ' && *end != '\t' && *end != '\0')) return 0;
        values[index] = (int)number;
        cursor = end;
    }
    parsed.loaded = 1;
    parsed.metric = values[0] < 0 ? 0 : (values[0] > 3 ? 3 : values[0]);
    parsed.color_mode = values[1] < 0 ? 0 : (values[1] > 5 ? 5 : values[1]);
    parsed.hide_wrappers = values[2] != 0;
    parsed.hide_binaries = values[3] != 0;

    while (*cursor == ' ') cursor++;
    while (*cursor == '\t') {
        cursor++;
        const char *segment_end = strchr(cursor, '\t');
        size_t segment_length = segment_end ? (size_t)(segment_end - cursor) : strlen(cursor);
        if (segment_length > 0 && segment_length < PROJECT_HIDDEN_PATH_MAX &&
            parsed.hidden_count < PROJECT_HIDDEN_MAX) {
            char candidate[PROJECT_HIDDEN_PATH_MAX];
            memcpy(candidate, cursor, segment_length);
            candidate[segment_length] = '\0';
            if (candidate[0] != '/') {
                memcpy(parsed.hidden_paths[parsed.hidden_count++], candidate, segment_length + 1);
            }
        }
        if (!segment_end) break;
        cursor = segment_end;
    }

    *preferences = parsed;
    return 1;
}

static int parse_triage_action(const char *action_token, unsigned char *out_status)
{
    if (!strcmp(action_token, "accept")) { *out_status = PROJECT_DECISION_ACCEPTED; return 1; }
    if (!strcmp(action_token, "lock")) { *out_status = PROJECT_DECISION_LOCKED; return 1; }
    if (!strcmp(action_token, "reject")) { *out_status = PROJECT_DECISION_REJECTED; return 1; }
    if (!strcmp(action_token, "explain")) { *out_status = PROJECT_DECISION_EXPLAIN; return 1; }
    if (!strcmp(action_token, "reset")) { *out_status = PROJECT_DECISION_PENDING; return 1; }
    return 0;
}

static void apply_single_triage_entry(unsigned long long fingerprint,
                                      unsigned char new_status, const char *note)
{
    int slot = -1;
    for (int index = 0; index < decision_store.entry_count; ++index) {
        if (decision_store.entries[index].fingerprint == (uint64_t)fingerprint) {
            slot = index;
            break;
        }
    }
    if (slot < 0) {
        if (decision_store.entry_count < PROJECT_DECISION_TRIAGE_MAX) {
            slot = decision_store.entry_count++;
        } else {
            slot = 0;
            for (int index = 0; index < decision_store.entry_count; ++index) {
                if (decision_store.entries[index].status == PROJECT_DECISION_ACCEPTED) {
                    slot = index;
                    break;
                }
            }
        }
        memset(&decision_store.entries[slot], 0, sizeof decision_store.entries[slot]);
        decision_store.entries[slot].fingerprint = (uint64_t)fingerprint;
    }

    decision_store.entries[slot].status = new_status;
    if ((note && *note) || new_status == PROJECT_DECISION_PENDING) {
        snprintf(decision_store.entries[slot].note, sizeof decision_store.entries[slot].note,
                 "%s", new_status == PROJECT_DECISION_PENDING ? "" : note);
    }

    if (new_status == PROJECT_DECISION_LOCKED) {
        for (int index = 0; index < next.decision_count; ++index) {
            if (next.decisions[index].fingerprint == fingerprint) {
                ProjectDecision copy = next.decisions[index];
                copy.status = PROJECT_DECISION_LOCKED;
                snprintf(copy.note, sizeof copy.note, "%s", decision_store.entries[slot].note);
                if (!project_store_append_contract(next.root, &copy)) {
                    strcpy(next.status, "Could not write .managerc_contracts");
                }
                break;
            }
        }
    }
}

static void finish_decision_triage_update(void)
{
    decision_store.loaded = 1;
    if (!project_store_save_decisions(next.root, &decision_store)) {
        strcpy(next.status, "Could not save decision triage");
    }
    decision_apply_triage_store(next.decisions, next.decision_count, &decision_store,
                                &next.decision_pending_count,
                                &next.decision_accepted_count,
                                &next.decision_locked_count,
                                &next.decision_rejected_count,
                                &next.decision_explain_count);
    project_store_save_redirects(next.root, next.decisions, next.decision_count);
}

static int update_decision_triage(const char *arguments)
{
    if (!arguments || !*arguments) return 0;
    char *after_hash = NULL;
    unsigned long long fingerprint = strtoull(arguments, &after_hash, 16);
    if (!fingerprint || !after_hash || (*after_hash != ' ' && *after_hash != '\t')) return 0;
    const char *cursor = after_hash;
    while (*cursor == ' ' || *cursor == '\t') cursor++;

    char action_token[24];
    int token_len = 0;
    while (*cursor && *cursor != ' ' && *cursor != '\t' && token_len < (int)sizeof action_token - 1) {
        action_token[token_len++] = *cursor++;
    }
    action_token[token_len] = '\0';
    while (*cursor == ' ' || *cursor == '\t') cursor++;

    unsigned char new_status = PROJECT_DECISION_PENDING;
    if (!parse_triage_action(action_token, &new_status)) return 0;

    apply_single_triage_entry(fingerprint, new_status, cursor);
    finish_decision_triage_update();
    return 1;
}

/* Format: <accept|lock|reject|explain|reset> <fp1>,<fp2>,...[\t<note>] */
static int update_decision_triage_batch(const char *arguments)
{
    if (!arguments || !*arguments) return 0;
    const char *cursor = arguments;
    while (*cursor == ' ') cursor++;
    char action_token[24];
    int token_len = 0;
    while (*cursor && *cursor != ' ' && *cursor != '\t' && token_len < (int)sizeof action_token - 1) {
        action_token[token_len++] = *cursor++;
    }
    action_token[token_len] = '\0';
    unsigned char new_status = PROJECT_DECISION_PENDING;
    if (!parse_triage_action(action_token, &new_status)) return 0;

    while (*cursor == ' ') cursor++;
    const char *note_tab = strchr(cursor, '\t');
    const char *note = note_tab ? note_tab + 1 : "";
    const char *list_end = note_tab ? note_tab : (cursor + strlen(cursor));

    int updated = 0;
    while (cursor < list_end && updated < PROJECT_DECISIONS_MAX) {
        while (cursor < list_end && (*cursor == ',' || *cursor == ' ')) cursor++;
        if (cursor >= list_end) break;
        char *after = NULL;
        unsigned long long fingerprint = strtoull(cursor, &after, 16);
        if (!fingerprint || !after || after == cursor) break;
        apply_single_triage_entry(fingerprint, new_status, note);
        updated++;
        cursor = after;
    }
    if (updated <= 0) return 0;
    finish_decision_triage_update();
    return 1;
}

int project_request(const char *command)
{
    if (!current.revision) project_current();
    if (!command) return fail("Missing project request");
    if (!strncmp(command, "open ", 5) || !strcmp(command, "open")) {
        if (command[4] && open_project(command + 5, 0)) {
            current.open_result = 1;
            return 1;
        }
        current.open_result = -1;
        return fail("Cannot open project directory");
    }
    next = current;
    memset(next.status, 0, sizeof next.status);
    if (!strncmp(command, "complete ", 9) || !strcmp(command, "complete")) {
        complete(command[8] ? command + 9 : "");
    } else if (!strncmp(command, "cd ", 3)) {
        if (!browse(command + 3)) return fail("Cannot browse directory within project");
    } else if (!strncmp(command, "select ", 7)) {
        if (!read_source(command + 7)) return fail("Cannot read text file within project");
        if (next.git_available) {
            git_service_request_diff(next.root, next.selected);
            next.diff_scanning = 1;
        }
        persist();
    } else if (!strcmp(command, "diff") || !strncmp(command, "diff ", 5)) {
        const char *raw_target = command[4] ? command + 5 : "";
        char path[2048], normalized[1024] = "";
        if (*raw_target && !resolve(raw_target, path, normalized))
            return fail("Cannot diff path outside project");
        git_service_request_diff(next.root, normalized);
        snprintf(next.diff_target, sizeof next.diff_target, "%s", normalized);
        next.diff_scanning = 1;
    } else if (!strcmp(command, "diff-sync")) {
        git_service_sync_diff(3000);
        git_service_apply_diff(&next, &applied_diff_sequence);
    } else if (!strcmp(command, "history")) {
        if (*next.root) {
            git_service_request_history(next.root);
            next.history_scanning = 1;
        }
    } else if (!strcmp(command, "history-sync")) {
        if (*next.root && !next.history_available && !next.history_scanning) {
            git_service_request_history(next.root);
        }
        git_service_sync_history(5000);
        git_service_apply_history(&next, &applied_history_sequence);
    } else if (!strncmp(command, "prefs ", 6)) {
        ProjectPreferences updated;
        if (!parse_preferences_command(command + 6, &updated))
            return fail("Invalid project preferences");
        next.prefs = updated;
        if (!project_store_save_preferences(next.root, &next.prefs))
            strcpy(next.status, "Could not save project preferences");
    } else if (!strncmp(command, "opt ", 4)) {
        char sec[64] = "", key[64] = "", val[128] = "";
        int consumed = 0;
        if (sscanf(command + 4, "%63s %63s %n", sec, key, &consumed) < 2 || consumed <= 0)
            return fail("Invalid opt command (expected: opt <section> <key> <value>)");
        const char *raw_val = command + 4 + consumed;
        while (*raw_val == ' ' || *raw_val == '\t') raw_val++;
        if (!*raw_val) return fail("Missing opt value");
        snprintf(val, sizeof val, "%s", raw_val);
        char ini_path[PATH_MAX];
        if (!config_ini_user_path(ini_path, 1) || !config_ini_set_key(ini_path, sec, key, val))
            return fail("Could not write managerc.ini");
        load_hue_rules();
    } else if (!strcmp(command, "opt-reset")) {
        char ini_path[PATH_MAX];
        if (!config_ini_user_path(ini_path, 1) || !config_ini_reset_file(ini_path))
            return fail("Could not reset managerc.ini");
        load_hue_rules();
    } else if (!strcmp(command, "git-refresh")) {
        git_service_request_refresh();
    } else if (!strcmp(command, "git-sync")) {
        git_service_sync(3000);
        git_service_apply(&next, &applied_git_sequence);
    } else if (!strcmp(command, "tree-sync")) {
        metric_worker_sync(5000);
        apply_completed_metrics(&next);
    } else if (!strncmp(command, "decision-scope ", 15)) {
        char *end = NULL;
        errno = 0;
        long scope = strtol(command + 15, &end, 10);
        if (errno || end == command + 15 || scope < 0 || scope >= PROJECT_DECISION_SCOPE_COUNT)
            return fail("Invalid decision scope");
        decision_store.scope = (int)scope;
        decision_store.loaded = 1;
        project_store_save_decisions(next.root, &decision_store);
        next.decision_scope = (int)scope;
        next.decision_scanning = 1;
        decision_service_request_refresh(decision_store.scope, decision_store.checkpoint);
    } else if (!strncmp(command, "decision-preview ", 17)) {
        char *end = NULL;
        errno = 0;
        long scope = strtol(command + 17, &end, 10);
        if (errno || end == command + 17 || scope < 0 || scope >= PROJECT_DECISION_SCOPE_COUNT)
            return fail("Invalid decision scope");
        next.decision_scope = (int)scope;
        next.decision_scanning = 1;
        decision_service_request_refresh((int)scope, decision_store.checkpoint);
    } else if (!strcmp(command, "decision-refresh")) {
        next.decision_scanning = 1;
        decision_service_request_refresh(decision_store.scope, decision_store.checkpoint);
    } else if (!strcmp(command, "decision-sync")) {
        decision_service_sync(3500);
        decision_service_apply(&next, &decision_store, &applied_decision_sequence);
        project_store_save_redirects(next.root, next.decisions, next.decision_count);
    } else if (!strcmp(command, "decision-checkpoint")) {
        if (!next.decision_head[0]) return fail("No Git HEAD for checkpoint");
        snprintf(decision_store.checkpoint, sizeof decision_store.checkpoint, "%s", next.decision_head);
        snprintf(next.decision_checkpoint, sizeof next.decision_checkpoint, "%s", next.decision_head);
        decision_store.loaded = 1;
        project_store_save_decisions(next.root, &decision_store);
        if (decision_store.scope == PROJECT_DECISION_SCOPE_CHECKPOINT) {
            next.decision_scanning = 1;
            decision_service_request_refresh(decision_store.scope, decision_store.checkpoint);
        }
    } else if (!strncmp(command, "decision-triage ", 16)) {
        if (!update_decision_triage(command + 16))
            return fail("Invalid decision triage command");
    } else if (!strncmp(command, "decision-triage-batch ", 22)) {
        if (!update_decision_triage_batch(command + 22))
            return fail("Invalid decision batch triage command");
    } else return fail("Unknown project request");
    publish();
    return 1;
}
