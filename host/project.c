#define _XOPEN_SOURCE 700
#include "project.h"
#include "project_store.h"
#include "git.h"
#include "fastc_prof.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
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
    unsigned lines, code_lines, statements;
} MetricCacheEntry;
static MetricCacheEntry metric_cache[METRIC_CACHE_CAP];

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
        ext_eq(dot, ".rs") || ext_eq(dot, ".go") || ext_eq(dot, ".zig") || ext_eq(dot, ".glsl"))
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

/* Single linear pass over a file (bounded at 1 MiB) computing binary flag,
 * total lines, non-blank/non-comment code lines, and C/H statement count. */
static void measure_file(int dir_fd, const char *name, const struct stat *st,
                         unsigned char *out_binary, unsigned *out_lines,
                         unsigned *out_code_lines, unsigned *out_statements)
{
    uint64_t dev = (uint64_t)st->st_dev;
    uint64_t ino = (uint64_t)st->st_ino;
    int64_t msec = (int64_t)st->st_mtim.tv_sec;
    int64_t mnsec = (int64_t)st->st_mtim.tv_nsec;
    uint64_t sz = st->st_size > 0 ? (uint64_t)st->st_size : 0;

    uint32_t slot = metric_hash(dev, ino);
    for (int probe = 0; probe < 16; ++probe) {
        MetricCacheEntry *e = &metric_cache[(slot + (uint32_t)probe) & (METRIC_CACHE_CAP - 1)];
        if (e->valid && e->dev == dev && e->ino == ino) {
            if (e->mtime_sec == msec && e->mtime_nsec == mnsec && e->size == sz) {
                *out_binary = e->is_binary;
                *out_lines = e->lines;
                *out_code_lines = e->code_lines;
                *out_statements = e->statements;
                return;
            }
            break;
        }
    }

    *out_binary = 0;
    *out_lines = 0;
    *out_code_lines = 0;
    *out_statements = 0;

    int fd = openat(dir_fd, name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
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
                scanned = 0;
                break;
            }
        }
        scanned += (size_t)n;
        ended_with_nl = (buf[n - 1] == '\n');

        for (ssize_t i = 0; i < n; ++i) {
            unsigned char c = buf[i];
            if (c == '\n') {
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
        lines++;
        if (line_has_code) code_lines++;
        if (count_stmts && !in_preproc && word_len > 0 && is_stmt_keyword(word, word_len))
            statements++;
    }

    *out_lines = lines;
    *out_code_lines = code_lines;
    *out_statements = statements;

    /* Store in cache (first matching or empty slot, else overwrite primary). */
    MetricCacheEntry *dst = &metric_cache[slot];
    for (int probe = 0; probe < 16; ++probe) {
        MetricCacheEntry *e = &metric_cache[(slot + (uint32_t)probe) & (METRIC_CACHE_CAP - 1)];
        if (!e->valid || (e->dev == dev && e->ino == ino)) { dst = e; break; }
    }
    *dst = (MetricCacheEntry){
        .dev = dev, .ino = ino,
        .mtime_sec = msec, .mtime_nsec = mnsec, .size = sz,
        .valid = 1, .is_binary = *out_binary,
        .lines = lines, .code_lines = code_lines, .statements = statements,
    };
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

typedef struct {
    int node_index;
    int depth;
    unsigned path_offset;
} DirectoryQueueEntry;

#define SCAN_CHILDREN_MAX 4096
#define SCAN_PATH_POOL_MAX (1024 * 1024)

static DirectoryQueueEntry scan_directory_queue[PROJECT_TREE_MAX];
static char scan_directory_paths[SCAN_PATH_POOL_MAX];
static ScanChild scan_children[SCAN_CHILDREN_MAX];

/* Iterative breadth-first scan builds a parent < child tree in next.tree[]
 * and rolls up directory totals in a reverse pass. */
static void scan_tree(void)
{
    fastc_prof_begin("project_scan_tree");
    memset(next.tree, 0, sizeof next.tree);
    memset(next.tree_names, 0, sizeof next.tree_names);
    next.tree_count = 0;
    next.tree_truncated = 0;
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
                uint64_t file_size = scan_children[index].st.st_size > 0
                                     ? (uint64_t)scan_children[index].st.st_size : 0;
                node->bytes = file_size > UINT_MAX ? UINT_MAX : (unsigned)file_size;
                measure_file(directory_fd, scan_children[index].name, &scan_children[index].st,
                             &node->is_binary, &node->lines, &node->code_lines, &node->statements);
            }
        }
        closedir(directory);
    }

    for (int index = next.tree_count - 1; index > 0; --index) {
        int parent_index = next.tree[index].parent;
        if (parent_index >= 0 && parent_index < next.tree_count) {
            next.tree[parent_index].bytes = sat_add_u32(next.tree[parent_index].bytes, next.tree[index].bytes);
            next.tree[parent_index].lines = sat_add_u32(next.tree[parent_index].lines, next.tree[index].lines);
            next.tree[parent_index].code_lines = sat_add_u32(next.tree[parent_index].code_lines, next.tree[index].code_lines);
            next.tree[parent_index].statements = sat_add_u32(next.tree[parent_index].statements, next.tree[index].statements);
        }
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

    /* User global config: $XDG_CONFIG_HOME/managerc/colors.conf or ~/.config/managerc/colors.conf */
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

    /* Project-local override: <project_root>/.managerc_colors */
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
                        next.tree_names_used != current.tree_names_used ||
                        next.hue_rule_count != current.hue_rule_count ||
                        (next.tree_count > 0 && memcmp(next.tree, current.tree, (size_t)next.tree_count * sizeof(ProjectTreeNode)) != 0) ||
                        (next.tree_names_used > 0 && memcmp(next.tree_names, current.tree_names, next.tree_names_used) != 0) ||
                        (next.hue_rule_count > 0 && memcmp(next.hue_rules, current.hue_rules, (size_t)next.hue_rule_count * sizeof(ProjectHueRule)) != 0));
    int source_changed = (current.source_revision == 0 ||
                          next.length != current.length ||
                          strcmp(next.selected, current.selected) != 0 ||
                          (next.length > 0 && memcmp(next.source, current.source, next.length) != 0));
    next.revision = current.revision + 1;
    next.tree_revision = tree_changed ? (current.tree_revision + 1) : current.tree_revision;
    next.source_revision = source_changed ? (current.source_revision + 1) : current.source_revision;
    next.git_revision = git_changed ? (current.git_revision + 1) : current.git_revision;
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
    scan_tree();
    load_hue_rules();
    project_store_load_preferences(next.root, &next.prefs);
    next.prefs_revision = current.prefs_revision + 1;
    applied_git_sequence = 0;
    last_git_stamp = compute_git_stamp(next.root);
    git_service_set_root(next.root);
    next.git_scanning = 1;
    char selected[1024] = "";
    int saved = project_store_load(next.root, selected);
    if (!saved && initial) strcpy(selected, "apps/demo/app.c");
    if (*selected && !read_source(selected)) {
        memset(next.source, 0, sizeof next.source);
        if (saved) strcpy(next.status, "Saved source unavailable");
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
    scan_tree();
    load_hue_rules();
    git_service_apply(&next, &applied_git_sequence);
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
    if (git_stamp != last_git_stamp || (current.git_available && files_changed)) {
        last_git_stamp = git_stamp;
        git_service_request_refresh();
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
    } else if (*current.root && git_service_has_update(applied_git_sequence)) {
        next = current;
        git_service_apply(&next, &applied_git_sequence);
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
    parsed.color_mode = values[1] < 0 ? 0 : (values[1] > 4 ? 4 : values[1]);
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
        persist();
    } else if (!strncmp(command, "prefs ", 6)) {
        ProjectPreferences updated;
        if (!parse_preferences_command(command + 6, &updated))
            return fail("Invalid project preferences");
        next.prefs = updated;
        if (!project_store_save_preferences(next.root, &next.prefs))
            strcpy(next.status, "Could not save project preferences");
    } else if (!strcmp(command, "git-refresh")) {
        git_service_request_refresh();
    } else if (!strcmp(command, "git-sync")) {
        git_service_sync(3000);
        git_service_apply(&next, &applied_git_sequence);
    } else return fail("Unknown project request");
    publish();
    return 1;
}
