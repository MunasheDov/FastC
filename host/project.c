#include "project.h"
#include "os.h"
#include "scratch.h"
#include "config_ini.h"
#include "project_store.h"
#include "git.h"
#include "decisions.h"
#include "lanes.h"
#include "style_lint.h"
#include "fastc_prof.h"

/* Build changes off to the side so unsuccessful requests keep the last view. */
static ProjectView current, next;
static i64 deadline;
static int poll_error;
static u64 applied_git_sequence;
static u64 applied_diff_sequence;
static u64 applied_decision_sequence;
static u64 applied_history_sequence;
static ProjectDecisionStore decision_store;
enum { DECISION_TX_RING_MAX = 64 };
typedef struct {
    i32 valid;
    i32 tx_id;
    ProjectDecisionStore store;
} DecisionTxSnap;
static DecisionTxSnap decision_tx_ring[DECISION_TX_RING_MAX];
static int decision_tx_head;
static u64 last_git_stamp;

static void decision_tx_reset(void)
{
    MemoryZero(decision_tx_ring, sizeof decision_tx_ring);
    decision_tx_head = 0;
    decision_tx_ring[0].valid = 1;
    decision_tx_ring[0].tx_id = 0;
    decision_tx_ring[0].store = decision_store;
    decision_tx_head = 1;
    next.decision_tx = 0;
}

static void decision_tx_record(i32 tx_id)
{
    int slot = -1;
    for (int i = 0; i < DECISION_TX_RING_MAX; ++i) {
        if (decision_tx_ring[i].valid && decision_tx_ring[i].tx_id == tx_id) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        slot = decision_tx_head % DECISION_TX_RING_MAX;
        decision_tx_head++;
    }
    decision_tx_ring[slot].valid = 1;
    decision_tx_ring[slot].tx_id = tx_id;
    decision_tx_ring[slot].store = decision_store;
    next.decision_tx = tx_id;
}

static int decision_tx_restore(i32 tx_id)
{
    int slot = -1;
    for (int i = 0; i < DECISION_TX_RING_MAX; ++i) {
        if (decision_tx_ring[i].valid && decision_tx_ring[i].tx_id == tx_id) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return 0;
    int prev_scope = decision_store.scope;
    int cp_changed = !cstr_eq(decision_store.checkpoint, decision_tx_ring[slot].store.checkpoint);
    decision_store = decision_tx_ring[slot].store;
    next.decision_scope = decision_store.scope;
    cstr_fmt(next.decision_checkpoint, sizeof next.decision_checkpoint, "%s", decision_store.checkpoint);
    next.decision_tx = tx_id;
    if (!project_store_save_decisions(next.root, &decision_store)) {
        s8_copy_z(s8_lit("Could not save decision triage"), next.status, sizeof next.status);
    }
    decision_apply_triage_store(next.decisions, next.decision_count, &decision_store,
                                &next.decision_pending_count,
                                &next.decision_accepted_count,
                                &next.decision_locked_count,
                                &next.decision_rejected_count,
                                &next.decision_explain_count);
    project_store_save_redirects(next.root, next.decisions, next.decision_count);
    if (prev_scope != decision_store.scope || cp_changed) {
        next.decision_scanning = 1;
        decision_service_request_refresh(decision_store.scope, decision_store.checkpoint);
    }
    return 1;
}

static u64 compute_git_stamp(const char *root)
{
    if (!root || !*root) return 0;
    static const char *const probes[3] = { ".git", ".git/HEAD", ".git/index" };
    u64 stamp = 14695981039346656037ULL;
    for (int index = 0; index < 3; ++index) {
        char probe_path[2048];
        if (cstr_fmt(probe_path, sizeof probe_path, "%s/%s", root, probes[index]) >= sizeof probe_path)
            continue;
        OsStat entry_stat;
        if (os_stat(probe_path, &entry_stat)) {
            u64 values[3] = {
                (u64)entry_stat.mtime_sec,
                (u64)entry_stat.mtime_nsec,
                entry_stat.size,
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
    u64 dev, ino;
    i64 mtime_sec, mtime_nsec;
    u64 size;
    unsigned char valid;
    unsigned char is_binary;
    unsigned char import_count;
    unsigned char lint_checked;
    unsigned lines, code_lines, statements;
    u16 lint_counts[PROJECT_LINT_RULE_COUNT];
    u64 import_hashes[PROJECT_FILE_IMPORTS_MAX];
} MetricCacheEntry;
static MetricCacheEntry metric_cache[METRIC_CACHE_CAP];

static u64 import_hash_lower(const char *text, usize length)
{
    if (!text || length == 0) return 0;
    u64 hash = 14695981039346656037ULL;
    for (usize index = 0; index < length; ++index) {
        unsigned char byte = (unsigned char)text[index];
        if (byte >= 'A' && byte <= 'Z') byte = (unsigned char)(byte - 'A' + 'a');
        hash = (hash ^ byte) * 1099511628211ULL;
    }
    return hash ? hash : 1ULL;
}

static void add_unique_import_hash(u64 hashes[PROJECT_FILE_IMPORTS_MAX],
                                   unsigned char *count, u64 hash)
{
    if (!hash || !count || *count >= PROJECT_FILE_IMPORTS_MAX) return;
    for (unsigned char index = 0; index < *count; ++index) {
        if (hashes[index] == hash) return;
    }
    hashes[(*count)++] = hash;
}

static void add_path_basename_hash(const char *path, usize length,
                                   u64 hashes[PROJECT_FILE_IMPORTS_MAX],
                                   unsigned char *count)
{
    while (length > 0 && (path[length - 1] == '/' || path[length - 1] == '\\')) length--;
    if (length == 0) return;
    usize start = length;
    while (start > 0 && path[start - 1] != '/' && path[start - 1] != '\\') start--;
    usize base_length = length - start;
    if (base_length < 2) return;
    add_unique_import_hash(hashes, count, import_hash_lower(path + start, base_length));
}

static void extract_line_imports(const char *line, int line_length, int lang,
                                 u64 hashes[PROJECT_FILE_IMPORTS_MAX],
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
        if (remaining - cursor >= 8 && MemoryMatch(text + cursor, "include", 7) &&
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
                    add_path_basename_hash(text + start, (usize)(cursor - start), hashes, count);
                }
            }
        }
        return;
    }

    if (remaining >= 7 && MemoryMatch(text, "using", 5) &&
        (text[5] == ' ' || text[5] == '\t')) {
        int cursor = 5;
        while (cursor < remaining && (text[cursor] == ' ' || text[cursor] == '\t')) cursor++;
        if (remaining - cursor >= 7 && MemoryMatch(text + cursor, "static", 6) &&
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
                                       import_hash_lower(text + last_dot, (usize)(end - last_dot)));
            }
        }
        return;
    }

    if (remaining >= 6 && MemoryMatch(text, "from", 4) &&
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
                                   import_hash_lower(text + last_dot, (usize)(module_end - last_dot)));
        }
        while (cursor < remaining && (text[cursor] == ' ' || text[cursor] == '\t')) cursor++;
        if (remaining - cursor >= 7 && MemoryMatch(text + cursor, "import", 6) &&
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
                                       import_hash_lower(text + sym_start, (usize)(cursor - sym_start)));
            }
        }
        return;
    }

    if (remaining >= 8 && MemoryMatch(text, "import", 6) &&
        (text[6] == ' ' || text[6] == '\t')) {
        const char *from_pos = cstr_find(text + 6, " from ");
        if (from_pos) {
            const char *quote = from_pos + 6;
            while (*quote == ' ' || *quote == '\t') quote++;
            if (*quote == '\'' || *quote == '"') {
                char close_char = *quote++;
                const char *end = cstr_find_char(quote, close_char);
                if (end && end > quote) {
                    add_path_basename_hash(quote, (usize)(end - quote), hashes, count);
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
                add_path_basename_hash(text + start, (usize)(cursor - start), hashes, count);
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
                                   import_hash_lower(text + last_dot, (usize)(cursor - last_dot)));
        }
        return;
    }

    if (lang == 2 && remaining >= 10) {
        const char *call = cstr_find(text, "require(");
        if (!call) call = cstr_find(text, "@import(");
        if (call) {
            const char *quote = call + 8;
            while (*quote == ' ' || *quote == '\t') quote++;
            if (*quote == '\'' || *quote == '"') {
                char close_char = *quote++;
                const char *end = cstr_find_char(quote, close_char);
                if (end && end > quote) {
                    add_path_basename_hash(quote, (usize)(end - quote), hashes, count);
                }
            }
        }
    }
}

static u32 metric_hash(u64 dev, u64 ino)
{
    u64 h = (dev * 0x9e3779b97f4a7c15ULL) ^ (ino * 0xbf58476d1ce4e5b9ULL);
    h ^= h >> 30;
    h *= 0xbf58476d1ce4e5b9ULL;
    h ^= h >> 27;
    return (u32)(h & (METRIC_CACHE_CAP - 1));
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
    const char *dot = cstr_find_last_char(name, '.');
    if (!dot) {
        if (!cstr_cmp(name, "Makefile") || !cstr_cmp(name, "makefile") || !cstr_cmp(name, "GNUmakefile"))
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
    if (n == 2) return MemoryMatch(w, "if", 2) || MemoryMatch(w, "do", 2);
    if (n == 3) return MemoryMatch(w, "for", 3);
    if (n == 4) return MemoryMatch(w, "case", 4);
    if (n == 5) return MemoryMatch(w, "while", 5);
    if (n == 6) return MemoryMatch(w, "switch", 6);
    return 0;
}

static const MetricCacheEntry *metric_cache_find(u64 dev, u64 ino,
                                                 i64 mtime_sec, i64 mtime_nsec,
                                                 u64 size)
{
    u32 slot = metric_hash(dev, ino);
    for (int probe = 0; probe < 16; ++probe) {
        const MetricCacheEntry *entry = &metric_cache[(slot + (u32)probe) & (METRIC_CACHE_CAP - 1)];
        if (entry->valid && entry->dev == dev && entry->ino == ino) {
            if (entry->mtime_sec == mtime_sec && entry->mtime_nsec == mtime_nsec && entry->size == size) {
                return entry;
            }
            return NULL;
        }
    }
    return NULL;
}

static inline u8 sat_u8_from_u16(u16 v)
{
    return v > 255u ? 255u : (u8)v;
}

static inline u8 sat_add_u8(u8 a, u8 b)
{
    unsigned s = (unsigned)a + (unsigned)b;
    return s > 255u ? 255u : (u8)s;
}

static int metric_cache_lookup(u64 dev, u64 ino,
                               i64 mtime_sec, i64 mtime_nsec, u64 size,
                               unsigned char *out_binary, unsigned *out_lines,
                               unsigned *out_code_lines, unsigned *out_statements,
                               unsigned char *out_lint_checked,
                               unsigned char out_lint_counts[PROJECT_LINT_RULE_COUNT])
{
    const MetricCacheEntry *entry = metric_cache_find(dev, ino, mtime_sec, mtime_nsec, size);
    if (!entry) return 0;
    *out_binary = entry->is_binary;
    *out_lines = entry->lines;
    *out_code_lines = entry->code_lines;
    *out_statements = entry->statements;
    if (out_lint_checked) *out_lint_checked = entry->lint_checked;
    if (out_lint_counts) {
        for (int r = 0; r < PROJECT_LINT_RULE_COUNT; ++r) {
            out_lint_counts[r] = sat_u8_from_u16(entry->lint_counts[r]);
        }
    }
    return 1;
}

static void metric_cache_store(u64 dev, u64 ino,
                               i64 mtime_sec, i64 mtime_nsec, u64 size,
                               unsigned char is_binary, unsigned lines,
                               unsigned code_lines, unsigned statements,
                               unsigned char import_count,
                               const u64 import_hashes[PROJECT_FILE_IMPORTS_MAX],
                               unsigned char lint_checked,
                               const u16 lint_counts[PROJECT_LINT_RULE_COUNT])
{
    u32 slot = metric_hash(dev, ino);
    MetricCacheEntry *destination = &metric_cache[slot];
    for (int probe = 0; probe < 16; ++probe) {
        MetricCacheEntry *entry = &metric_cache[(slot + (u32)probe) & (METRIC_CACHE_CAP - 1)];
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
        .lint_checked = lint_checked,
        .lines = lines,
        .code_lines = code_lines,
        .statements = statements,
    };
    if (lint_counts) {
        MemoryCopy(destination->lint_counts, lint_counts, sizeof(destination->lint_counts));
    }
    if (import_hashes && import_count > 0) {
        MemoryCopy(destination->import_hashes, import_hashes, import_count * sizeof(u64));
    }
}

/* Reentrant single linear pass over an open file descriptor (bounded at 1 MiB)
 * computing binary flag, lines, non-blank/non-comment code lines, C statements,
 * normalized import/include target hashes, and native style/boundary lint counts. */
static void measure_file_path(const char *full_path, const char *rel_path, const char *name, u64 file_size,
                              unsigned char *out_binary, unsigned *out_lines,
                              unsigned *out_code_lines, unsigned *out_statements,
                              unsigned char *out_import_count,
                              u64 out_import_hashes[PROJECT_FILE_IMPORTS_MAX],
                              unsigned char *out_lint_checked,
                              u16 out_lint_counts[PROJECT_LINT_RULE_COUNT])
{
    *out_binary = 0;
    *out_lines = 0;
    *out_code_lines = 0;
    *out_statements = 0;
    *out_import_count = 0;
    if (out_lint_checked) *out_lint_checked = 0;
    if (out_lint_counts) MemoryZero(out_lint_counts, sizeof(u16) * PROJECT_LINT_RULE_COUNT);
    if (!full_path || !full_path[0]) return;

    enum { SCAN_CAP = 1024 * 1024 };
    usize read_cap = file_size > 0 && file_size < (u64)SCAN_CAP ? (usize)file_size : (usize)SCAN_CAP;
    if (read_cap == 0) {
        if (out_lint_checked && rel_path) *out_lint_checked = style_lint_classify_path(rel_path);
        return;
    }
    Scratch sc = scratch_begin(NULL, 0);
    u8 *file_buf = scratch_push_array(sc.arena, u8, read_cap);
    usize file_len = 0;
    if (!os_file_read_prefix(full_path, file_buf, read_cap, &file_len, NULL) || file_len == 0) {
        scratch_end(sc);
        return;
    }

    usize probe_len = file_len < 4096 ? file_len : 4096;
    if (mem_find_byte(file_buf, 0, probe_len)) {
        *out_binary = 1;
        scratch_end(sc);
        return;
    }

    if (out_lint_counts && rel_path) {
        style_lint_scan_buffer(rel_path, file_buf, file_len, out_lint_counts, out_lint_checked, NULL, 0);
    }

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
    usize scanned = file_len;
    int ended_with_nl = (file_buf[file_len - 1] == '\n');
    const unsigned char *buf = file_buf;
    isize n = (isize)file_len;
    {
        for (isize i = 0; i < n; ++i) {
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
                        if (word_len == 3 && MemoryMatch(word, "for", 3)) for_pending = 1;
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
                        if (word_len == 3 && MemoryMatch(word, "for", 3)) for_pending = 1;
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
                        if (word_len == 3 && MemoryMatch(word, "for", 3)) for_pending = 1;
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
                        if (word_len == 3 && MemoryMatch(word, "for", 3)) for_pending = 1;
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
                            if (word_len == 3 && MemoryMatch(word, "for", 3)) for_pending = 1;
                        }
                        word_len = 0;
                    }
                    if (c == '(') {
                        if (for_pending) {
                            for_paren_depth = 1;
                            for_pending = 0;
                        }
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
    scratch_end(sc);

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
    u64 dev;
    u64 ino;
    i64 mtime_sec;
    i64 mtime_nsec;
    u64 size;
    unsigned char is_binary;
    unsigned char import_count;
    unsigned char lint_checked;
    unsigned lines;
    unsigned code_lines;
    unsigned statements;
    u16 lint_counts[PROJECT_LINT_RULE_COUNT];
    u64 import_hashes[PROJECT_FILE_IMPORTS_MAX];
} MetricWorkItem;

typedef struct {
    u64 generation;
    char root[1024];
    int count;
    MetricWorkItem *items;
    char *path_pool;
    usize path_pool_used;
    usize path_pool_capacity;
} MetricBatch;

static OsMutex *metric_mutex = NULL;
static OsAsyncWorker *metric_worker = NULL;
static LanePool *metric_lane_pool = NULL;
static u64 applied_metric_generation = 0;
static MetricBatch *queued_metric_batch = NULL;
static MetricBatch *completed_metric_batch = NULL;

static void metric_batch_free(MetricBatch *batch)
{
    if (!batch) return;
    os_mem_free(batch->items);
    os_mem_free(batch->path_pool);
    os_mem_free(batch);
}

static MetricBatch *metric_batch_create(const char *root, u64 generation)
{
    MetricBatch *batch = (MetricBatch *)os_mem_calloc(1, sizeof(*batch));
    if (!batch) return NULL;
    batch->generation = generation;
    s8_copy_z(s8_from_cstr(root ? root : ""), batch->root, sizeof batch->root);
    batch->items = (MetricWorkItem *)os_mem_alloc(sizeof(MetricWorkItem) * PROJECT_TREE_MAX);
    batch->path_pool_capacity = 256 * 1024;
    batch->path_pool = (char *)os_mem_alloc(batch->path_pool_capacity);
    if (!batch->items || !batch->path_pool) {
        metric_batch_free(batch);
        return NULL;
    }
    return batch;
}

static int metric_batch_add(MetricBatch *batch, int node_index,
                            const char *directory_path, usize directory_path_length,
                            const char *name, usize name_length, const OsStat *entry_stat)
{
    if (!batch || batch->count >= PROJECT_TREE_MAX) return 0;
    usize full_length = directory_path_length + 1 + name_length;
    usize needed = batch->path_pool_used + full_length + 1;
    if (needed > batch->path_pool_capacity) {
        usize new_capacity = batch->path_pool_capacity * 2;
        while (new_capacity < needed) new_capacity *= 2;
        if (new_capacity > 8 * 1024 * 1024) return 0;
        char *grown = (char *)os_mem_realloc(batch->path_pool, new_capacity);
        if (!grown) return 0;
        batch->path_pool = grown;
        batch->path_pool_capacity = new_capacity;
    }
    unsigned path_offset = (unsigned)batch->path_pool_used;
    MemoryCopy(batch->path_pool + path_offset, directory_path, directory_path_length);
    batch->path_pool[path_offset + directory_path_length] = '/';
    MemoryCopy(batch->path_pool + path_offset + directory_path_length + 1, name, name_length + 1);
    batch->path_pool_used = needed;

    batch->items[batch->count++] = (MetricWorkItem){
        .node_index = node_index,
        .path_offset = path_offset,
        .name_offset = path_offset + (unsigned)(directory_path_length + 1),
        .dev = entry_stat->dev,
        .ino = entry_stat->ino,
        .mtime_sec = entry_stat->mtime_sec,
        .mtime_nsec = entry_stat->mtime_nsec,
        .size = entry_stat->size,
    };
    return 1;
}

static const char *relative_path_from_root(const char *root, const char *full_path)
{
    if (!full_path) return "";
    if (!root || !root[0]) return full_path;
    usize rlen = (usize)cstr_len(root);
    if (cstr_starts_with(full_path, root) && full_path[rlen] == '/') {
        return full_path + rlen + 1;
    }
    return full_path;
}

static void metric_lane_task(void *user_data)
{
    MetricBatch *batch = (MetricBatch *)user_data;
    LaneRange range = lane_range((usize)batch->count);
    fastc_prof_begin("metric_lane_measure");
    for (usize index = range.first; index < range.one_past_last; ++index) {
        MetricWorkItem *item = &batch->items[index];
        const char *full_path = batch->path_pool + item->path_offset;
        const char *rel_path = relative_path_from_root(batch->root, full_path);
        const char *file_name = batch->path_pool + item->name_offset;
        measure_file_path(full_path, rel_path, file_name, item->size,
                          &item->is_binary, &item->lines,
                          &item->code_lines, &item->statements,
                          &item->import_count, item->import_hashes,
                          &item->lint_checked, item->lint_counts);
    }
    fastc_prof_end();
    lane_sync();
}

static void metric_worker_job(const void *raw_req, void *user_ctx)
{
    (void)raw_req;
    (void)user_ctx;
    os_mutex_lock(metric_mutex);
    MetricBatch *batch = queued_metric_batch;
    queued_metric_batch = NULL;
    os_mutex_unlock(metric_mutex);
    if (!batch) return;

    fastc_prof_begin("metric_spmd_batch");
    lane_pool_run(metric_lane_pool, metric_lane_task, batch);
    fastc_prof_end();

    os_mutex_lock(metric_mutex);
    metric_batch_free(completed_metric_batch);
    completed_metric_batch = batch;
    os_mutex_unlock(metric_mutex);
}

static void metric_worker_shutdown(void)
{
    if (metric_worker) {
        os_worker_destroy(metric_worker);
        metric_worker = NULL;
    }
    if (metric_mutex) {
        os_mutex_lock(metric_mutex);
        metric_batch_free(queued_metric_batch);
        metric_batch_free(completed_metric_batch);
        queued_metric_batch = NULL;
        completed_metric_batch = NULL;
        os_mutex_unlock(metric_mutex);
        os_mutex_destroy(metric_mutex);
        metric_mutex = NULL;
    }
    lane_pool_destroy(metric_lane_pool);
    metric_lane_pool = NULL;
}

static void metric_worker_dispatch(MetricBatch *batch)
{
    if (!metric_mutex) metric_mutex = os_mutex_create();
    if (!metric_lane_pool) metric_lane_pool = lane_pool_create(0);
    if (!metric_worker) {
        metric_worker = os_worker_create("MetricScan0", 0, metric_worker_job, NULL);
        if (metric_worker) os_atexit(metric_worker_shutdown);
    }
    if (!metric_worker) {
        metric_lane_task(batch);
        os_mutex_lock(metric_mutex);
        metric_batch_free(completed_metric_batch);
        completed_metric_batch = batch;
        os_mutex_unlock(metric_mutex);
        return;
    }
    os_mutex_lock(metric_mutex);
    metric_batch_free(queued_metric_batch);
    queued_metric_batch = batch;
    os_mutex_unlock(metric_mutex);
    os_worker_submit(metric_worker, NULL);
}

static int metric_worker_has_update(void)
{
    if (!metric_mutex) return 0;
    os_mutex_lock(metric_mutex);
    int ready = (completed_metric_batch != NULL &&
                 completed_metric_batch->generation != applied_metric_generation);
    os_mutex_unlock(metric_mutex);
    return ready;
}

static int metric_worker_is_scanning(void)
{
    if (!metric_mutex) return 0;
    os_mutex_lock(metric_mutex);
    int has_queued = queued_metric_batch != NULL;
    os_mutex_unlock(metric_mutex);
    return has_queued || (os_worker_busy(metric_worker) ? 1 : 0);
}

static int metric_worker_sync(int timeout_milliseconds)
{
    if (!metric_worker) return 1;
    return os_worker_wait_timeout(metric_worker, (u32)(timeout_milliseconds > 0 ? timeout_milliseconds : 1)) ? 1 : 0;
}

typedef struct {
    char name[256];
    int is_dir;
    OsStat st;
} ScanChild;

static int scan_child_less(const ScanChild *l, const ScanChild *r)
{
    if (l->is_dir != r->is_dir) return l->is_dir > r->is_dir;
    return cstr_cmp(l->name, r->name) < 0;
}

static void sort_scan_children(ScanChild *arr, int count)
{
    for (int i = 1; i < count; ++i) {
        ScanChild key = arr[i];
        int j = i - 1;
        while (j >= 0 && scan_child_less(&key, &arr[j])) {
            arr[j + 1] = arr[j];
            j--;
        }
        arr[j + 1] = key;
    }
}

static unsigned sat_add_u32(unsigned a, unsigned b)
{
    return (0xffffffffu - a < b) ? 0xffffffffu : a + b;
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
    u64 dev;
    u64 ino;
    i64 mtime_sec;
    i64 mtime_nsec;
    u64 size;
    unsigned char valid;
} TreeNodeMetricKey;

#define SCAN_CHILDREN_MAX 4096
#define SCAN_PATH_POOL_MAX (1024 * 1024)

typedef struct {
    u64 hash;
    int head_chain;
} CouplingBucket;

typedef struct {
    int node_index;
    int next_chain;
} CouplingChainEntry;

typedef struct {
    CouplingBucket *buckets;
    u32 bucket_cap;
    CouplingChainEntry *chains;
    int chain_cap;
    int chain_used;
} CouplingTable;

static DirectoryQueueEntry scan_directory_queue[PROJECT_TREE_MAX];
static char scan_directory_paths[SCAN_PATH_POOL_MAX];
static ScanChild scan_children[SCAN_CHILDREN_MAX];
static TreeNodeMetricKey tree_node_keys[PROJECT_TREE_MAX];

static void coupling_table_insert(CouplingTable *tbl, u64 hash, int node_index)
{
    if (!hash) return;
    OS_ASSERT(tbl->chain_used < tbl->chain_cap, "coupling chain overflow");
    u32 mask = tbl->bucket_cap - 1u;
    u32 slot = (u32)((hash ^ (hash >> 32)) & mask);
    for (u32 probe = 0; probe < tbl->bucket_cap; ++probe) {
        CouplingBucket *bucket = &tbl->buckets[(slot + probe) & mask];
        if (bucket->hash == 0) {
            int entry_index = tbl->chain_used++;
            tbl->chains[entry_index] = (CouplingChainEntry){
                .node_index = node_index,
                .next_chain = -1,
            };
            bucket->hash = hash;
            bucket->head_chain = entry_index;
            return;
        }
        if (bucket->hash == hash) {
            int entry_index = tbl->chain_used++;
            tbl->chains[entry_index] = (CouplingChainEntry){
                .node_index = node_index,
                .next_chain = bucket->head_chain,
            };
            bucket->head_chain = entry_index;
            return;
        }
    }
    OS_ASSERT(0, "coupling hash table full");
}

static int coupling_table_lookup(const CouplingTable *tbl, const ProjectView *view, u64 hash, int caller_index)
{
    if (!hash) return -1;
    u32 mask = tbl->bucket_cap - 1u;
    u32 slot = (u32)((hash ^ (hash >> 32)) & mask);
    int caller_parent = view->tree[caller_index].parent;
    for (u32 probe = 0; probe < tbl->bucket_cap; ++probe) {
        const CouplingBucket *bucket = &tbl->buckets[(slot + probe) & mask];
        if (bucket->hash == 0) return -1;
        if (bucket->hash != hash) continue;
        int fallback = -1;
        for (int chain = bucket->head_chain; chain >= 0; chain = tbl->chains[chain].next_chain) {
            int candidate = tbl->chains[chain].node_index;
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

    int chain_cap = Max(2, view->tree_count * 2);
    u32 bucket_cap = 256u;
    while (bucket_cap < (u32)chain_cap * 2u) bucket_cap *= 2u;

    Scratch sc = scratch_begin(NULL, 0);
    CouplingTable tbl = {
        .buckets = scratch_push_array_zero(sc.arena, CouplingBucket, bucket_cap),
        .bucket_cap = bucket_cap,
        .chains = scratch_push_array_zero(sc.arena, CouplingChainEntry, (usize)chain_cap),
        .chain_cap = chain_cap,
        .chain_used = 0,
    };
    OS_ASSERT(tbl.buckets && tbl.chains, "coupling table scratch allocation failed");

    for (int index = 1; index < view->tree_count; ++index) {
        const ProjectTreeNode *node = &view->tree[index];
        if (node->is_dir || node->name_len == 0) continue;
        const char *name = view->tree_names + node->name_off;
        usize name_length = node->name_len;
        coupling_table_insert(&tbl, import_hash_lower(name, name_length), index);
        usize dot_pos = name_length;
        while (dot_pos > 0 && name[dot_pos - 1] != '.') dot_pos--;
        if (dot_pos >= 3) {
            coupling_table_insert(&tbl, import_hash_lower(name, dot_pos - 1), index);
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
            int target = coupling_table_lookup(&tbl, view, cached->import_hashes[imp], index);
            if (target <= 0 || target >= view->tree_count) continue;
            int duplicate = 0;
            for (int r = 0; r < resolved_count; ++r) {
                if (resolved[r] == target) {
                    duplicate = 1;
                    break;
                }
            }
            if (duplicate) continue;
            resolved[resolved_count++] = target;
            node->fan_out = sat_add_u16(node->fan_out, 1);
            view->tree[target].fan_in = sat_add_u16(view->tree[target].fan_in, 1);
        }
    }
    scratch_end(sc);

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
    Scratch sc = scratch_begin(NULL, 0);
    ProjectMetricRecord *records = scratch_push_array(sc.arena, ProjectMetricRecord, PROJECT_TREE_MAX);
    if (!records) {
        scratch_end(sc);
        fastc_prof_end();
        return;
    }
    int count = project_store_load_metrics(root, records, PROJECT_TREE_MAX);
    for (int index = 0; index < count; ++index) {
        const ProjectMetricRecord *record = &records[index];
        metric_cache_store(record->dev, record->ino, record->mtime_sec, record->mtime_nsec,
                           record->size, record->is_binary, record->lines, record->code_lines,
                           record->statements, record->import_count, record->import_hashes,
                           record->lint_checked, record->lint_counts);
    }
    scratch_end(sc);
    fastc_prof_end();
}

static void save_persisted_metrics(const char *root, const ProjectView *view)
{
    if (!root || !*root || !view || view->tree_count <= 1) return;
    fastc_prof_begin("project_save_metrics_cache");
    Scratch sc = scratch_begin(NULL, 0);
    ProjectMetricRecord *records = scratch_push_array(sc.arena, ProjectMetricRecord, (usize)view->tree_count);
    if (!records) {
        scratch_end(sc);
        fastc_prof_end();
        return;
    }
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
        record->lint_checked = cached->lint_checked;
        record->lines = cached->lines;
        record->code_lines = cached->code_lines;
        record->statements = cached->statements;
        MemoryCopy(record->lint_counts, cached->lint_counts, sizeof(record->lint_counts));
        if (cached->import_count > 0) {
            MemoryCopy(record->import_hashes, cached->import_hashes,
                   cached->import_count * sizeof(u64));
        }
    }
    if (count > 0) {
        project_store_save_metrics(root, records, count);
    }
    scratch_end(sc);
    fastc_prof_end();
}

int project_tree_lookup(const ProjectView *view, s8 path)
{
    int index = 0;
    for (int depth = 0; depth < PROJECT_TREE_DEPTH_MAX; ++depth) {
        s8_cut_result part = s8_cut(path, '/');
        index = view->tree[index].first_child;
        while (index >= 0) {
            const ProjectTreeNode *node = &view->tree[index];
            if (s8_eq(part.head, s8_from_parts(view->tree_names + node->name_off, node->name_len))) break;
            index = node->next_sibling;
        }
        if (index < 0 || !part.ok) return index;
        path = part.tail;
    }
    return -1;
}

#define REPEAT_REPORT ".fastc-repetition.tsv"

/* Coverage is a union over matches, not just the displayed peer. Reject the
   entire snapshot on a stale or missing row until the user reruns scan. */
static b32 parse_repetition(ProjectView *view, const OsStat *report, s8 rest)
{
    while (rest.len) {
        s8_cut_result line = s8_cut(rest, '\n');
        if (!line.ok) return 0;
        rest = line.tail;
        s8 field[7];
        for (int i = 0; i < 7; ++i) {
            s8_cut_result col = s8_cut(line.head, '\t');
            if (col.ok != (i < 6)) return 0;
            field[i] = col.head;
            line.head = col.tail;
        }
        int index = project_tree_lookup(view, field[0]);
        if (index <= 0) return 0;
        ProjectTreeNode *node = &view->tree[index];
        const TreeNodeMetricKey *key = &tree_node_keys[index];
        if (!key->valid || node->repeat_kind || key->mtime_sec > report->mtime_sec ||
            (key->mtime_sec == report->mtime_sec && key->mtime_nsec > report->mtime_nsec)) return 0;

        i64 total, tokens, start, other;
        if (!s8_parse_i64(field[1], &total) || total < 0 || total > 0xffffffffu ||
            !s8_parse_i64(field[2], &tokens) || tokens < 0 || tokens > total ||
            !s8_parse_i64(field[4], &start) || start < 0 || start > 0xffffffffu ||
            !s8_parse_i64(field[5], &other) || other < 0 || other > 0xffffffffu) return 0;
        unsigned kind = s8_eq(field[6], s8_lit("none")) ? 1 :
                        s8_eq(field[6], s8_lit("exact")) ? 2 :
                        s8_eq(field[6], s8_lit("renamed")) ? 3 :
                        s8_eq(field[6], s8_lit("partial")) ? 4 : 0;
        if (!kind) return 0;
        if (tokens) {
            int peer = project_tree_lookup(view, field[3]);
            if (kind == 1 || !start || !other || peer <= 0 || view->tree[peer].is_dir) return 0;
            node->repeat_peer = peer;
        } else if ((kind != 1 && kind != 4) || start || other || !s8_eq(field[3], s8_lit("-"))) {
            return 0;
        }
        node->repeat_kind = kind;
        node->repeat_total = (unsigned)total;
        node->repeat_tokens = (unsigned)tokens;
        node->repeat_line = (unsigned)start;
        node->repeat_peer_line = (unsigned)other;
    }
    for (int i = 1; i < view->tree_count; ++i) {
        int peer = view->tree[i].repeat_peer;
        if (peer >= 0 && !view->tree[peer].repeat_tokens) return 0;
    }
    return 1;
}

static void load_repetition(ProjectView *view)
{
    char path[OS_PATH_MAX];
    static char buf[4 * 1024 * 1024];
    OsStat report;
    usize len = 0;
    if (cstr_fmt(path, sizeof path, "%s/" REPEAT_REPORT, view->root) >= sizeof path ||
        !os_lstat(path, &report) || !report.is_file || report.size > sizeof buf ||
        !os_file_read_prefix(path, buf, sizeof buf, &len, NULL) || len != report.size) return;
    if (!parse_repetition(view, &report, s8_from_parts(buf, (isize)len))) {
        for (int i = 1; i < view->tree_count; ++i) {
            ProjectTreeNode *node = &view->tree[i];
            node->repeat_kind = 0;
            node->repeat_total = 0;
            node->repeat_tokens = 0;
            node->repeat_line = 0;
            node->repeat_peer_line = 0;
            node->repeat_peer = -1;
        }
    }
}

static void aggregate_tree_directories(ProjectView *view)
{
    view->lint_max_file = 0;
    view->lint_total_violations = 0;
    view->lint_files_with_issues = 0;
    MemoryZero(view->lint_rule_totals, sizeof view->lint_rule_totals);

    for (int index = 0; index < view->tree_count; ++index) {
        ProjectTreeNode *node = &view->tree[index];
        if (node->is_dir) {
            node->bytes = 0;
            node->lines = 0;
            node->code_lines = 0;
            node->statements = 0;
            node->repeat_kind = 0;
            node->repeat_total = 0;
            node->repeat_tokens = 0;
            node->fan_in = 0;
            node->fan_out = 0;
            node->lint_checked = 0;
            node->lint_total = 0;
            MemoryZero(node->lint_counts, sizeof node->lint_counts);
        } else {
            u32 sum = 0;
            for (int r = 0; r < PROJECT_LINT_RULE_COUNT; ++r) {
                sum += node->lint_counts[r];
                view->lint_rule_totals[r] = sat_add_u32(view->lint_rule_totals[r], node->lint_counts[r]);
            }
            node->lint_total = sum > 65535u ? 65535u : (u16)sum;
            if (sum > 0) {
                view->lint_files_with_issues++;
                view->lint_total_violations = sat_add_u32(view->lint_total_violations, sum);
                if (sum > view->lint_max_file) view->lint_max_file = sum;
            }
        }
    }
    for (int index = view->tree_count - 1; index > 0; --index) {
        int parent_index = view->tree[index].parent;
        if (parent_index >= 0 && parent_index < view->tree_count) {
            ProjectTreeNode *p = &view->tree[parent_index];
            const ProjectTreeNode *c = &view->tree[index];
            p->bytes = sat_add_u32(p->bytes, c->bytes);
            p->lines = sat_add_u32(p->lines, c->lines);
            p->code_lines = sat_add_u32(p->code_lines, c->code_lines);
            p->statements = sat_add_u32(p->statements, c->statements);
            p->repeat_total = sat_add_u32(p->repeat_total, c->repeat_total);
            p->repeat_tokens = sat_add_u32(p->repeat_tokens, c->repeat_tokens);
            p->repeat_kind = Max(p->repeat_kind, c->repeat_kind);
            p->fan_in = sat_add_u16(p->fan_in, c->fan_in);
            p->fan_out = sat_add_u16(p->fan_out, c->fan_out);
            if (c->lint_checked == PROJECT_LINT_STATUS_CHECKED ||
                c->lint_checked == PROJECT_LINT_STATUS_OS_LAYER ||
                c->lint_checked == PROJECT_LINT_STATUS_BASE_EXEMPT ||
                c->lint_checked == PROJECT_LINT_STATUS_OS_TEST) {
                p->lint_checked = PROJECT_LINT_STATUS_CHECKED;
            } else if (c->lint_checked == PROJECT_LINT_STATUS_EXCLUDED &&
                       p->lint_checked == PROJECT_LINT_STATUS_UNCHECKED) {
                p->lint_checked = PROJECT_LINT_STATUS_EXCLUDED;
            }
            p->lint_total = sat_add_u16(p->lint_total, c->lint_total);
            for (int r = 0; r < PROJECT_LINT_RULE_COUNT; ++r) {
                p->lint_counts[r] = sat_add_u8(p->lint_counts[r], c->lint_counts[r]);
            }
        }
    }
}

static u64 next_tree_scan_generation = 0;

static int apply_completed_metrics(ProjectView *view)
{
    if (!metric_mutex) return 0;
    os_mutex_lock(metric_mutex);
    MetricBatch *batch = completed_metric_batch;
    if (!batch || batch->generation == applied_metric_generation) {
        os_mutex_unlock(metric_mutex);
        return 0;
    }
    completed_metric_batch = NULL;
    applied_metric_generation = batch->generation;
    int has_queued = queued_metric_batch != NULL;
    os_mutex_unlock(metric_mutex);
    int still_scanning = has_queued || (os_worker_busy(metric_worker) ? 1 : 0);

    fastc_prof_begin("project_apply_metrics");
    for (int index = 0; index < batch->count; ++index) {
        const MetricWorkItem *item = &batch->items[index];
        metric_cache_store(item->dev, item->ino, item->mtime_sec, item->mtime_nsec, item->size,
                           item->is_binary, item->lines, item->code_lines, item->statements,
                           item->import_count, item->import_hashes,
                           item->lint_checked, item->lint_counts);
    }

    int applied_to_view = 0;
    if (view && !cstr_cmp(view->root, batch->root)) {
        for (int index = 0; index < batch->count; ++index) {
            const MetricWorkItem *item = &batch->items[index];
            if (item->node_index > 0 && item->node_index < view->tree_count &&
                !view->tree[item->node_index].is_dir) {
                ProjectTreeNode *node = &view->tree[item->node_index];
                node->is_binary = item->is_binary;
                node->lines = item->lines;
                node->code_lines = item->code_lines;
                node->statements = item->statements;
                node->lint_checked = item->lint_checked;
                for (int r = 0; r < PROJECT_LINT_RULE_COUNT; ++r) {
                    node->lint_counts[r] = sat_u8_from_u16(item->lint_counts[r]);
                }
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
    MemoryZero(next.tree, sizeof next.tree);
    MemoryZero(next.tree_names, sizeof next.tree_names);
    MemoryZero(tree_node_keys, sizeof tree_node_keys);
    next.tree_count = 0;
    next.tree_truncated = 0;
    next.tree_scanning = 0;
    next.tree_names_used = 1;
    if (!*next.root) {
        fastc_prof_end();
        return;
    }

    next.tree[0] = (ProjectTreeNode){
        .parent = -1,
        .repeat_peer = -1,
        .first_child = -1,
        .next_sibling = -1,
        .name_off = 0,
        .name_len = 0,
        .is_dir = 1,
    };
    next.tree_count = 1;

    MetricBatch *pending_batch = NULL;
    u64 scan_generation = ++next_tree_scan_generation;

    int queue_head = 0;
    int queue_tail = 0;
    unsigned path_pool_used = 0;
    usize root_length = (usize)cstr_len(next.root);
    if (root_length + 1 > SCAN_PATH_POOL_MAX) {
        fastc_prof_end();
        return;
    }
    MemoryCopy(scan_directory_paths, next.root, root_length + 1);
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

        OsDir *directory = os_dir_open(directory_path);
        if (!directory) continue;
        int child_count = 0;
        char entry_name[256];
        char child_full[OS_PATH_MAX];

        while (os_dir_next(directory, entry_name, sizeof(entry_name), NULL)) {
            if (cstr_eq(entry_name, ".") || cstr_eq(entry_name, "..")) continue;
            if (cstr_fmt(child_full, sizeof(child_full), "%s/%s", directory_path, entry_name) >= sizeof(child_full))
                continue;
            OsStat entry_stat;
            if (!os_lstat(child_full, &entry_stat)) continue;
            int is_directory = entry_stat.is_dir != 0;
            int is_regular = entry_stat.is_file != 0;
            if (!is_directory && !is_regular) continue;
            if (!work.node_index && cstr_eq(entry_name, REPEAT_REPORT)) continue;
            if (is_directory && entry_name[0] == '.') continue;
            if (child_count == SCAN_CHILDREN_MAX) {
                next.tree_truncated = 1;
                break;
            }
            s8_copy_z(s8_from_cstr(entry_name), scan_children[child_count].name, sizeof(scan_children[child_count].name));
            scan_children[child_count].is_dir = is_directory;
            scan_children[child_count].st = entry_stat;
            child_count++;
        }
        os_dir_close(directory);

        sort_scan_children(scan_children, child_count);

        int previous_sibling = -1;
        usize directory_path_length = (usize)cstr_len(directory_path);
        for (int index = 0; index < child_count; ++index) {
            usize name_length = (usize)cstr_len(scan_children[index].name);
            if (next.tree_count >= PROJECT_TREE_MAX ||
                next.tree_names_used + name_length + 1 > PROJECT_TREE_NAMES_MAX) {
                next.tree_truncated = 1;
                break;
            }
            int node_index = next.tree_count++;
            unsigned name_offset = next.tree_names_used;
            MemoryCopy(next.tree_names + name_offset, scan_children[index].name, name_length + 1);
            next.tree_names_used += (unsigned)(name_length + 1);

            ProjectTreeNode *node = &next.tree[node_index];
            node->parent = work.node_index;
            node->repeat_peer = -1;
            node->first_child = -1;
            node->next_sibling = -1;
            node->name_off = name_offset;
            node->name_len = (unsigned short)name_length;
            node->is_dir = (unsigned char)scan_children[index].is_dir;

            if (previous_sibling < 0) next.tree[work.node_index].first_child = node_index;
            else next.tree[previous_sibling].next_sibling = node_index;
            previous_sibling = node_index;

            if (scan_children[index].is_dir) {
                usize child_path_length = directory_path_length + 1 + name_length;
                if (queue_tail < PROJECT_TREE_MAX &&
                    path_pool_used + child_path_length + 1 <= SCAN_PATH_POOL_MAX) {
                    unsigned child_path_offset = path_pool_used;
                    MemoryCopy(scan_directory_paths + child_path_offset, directory_path, directory_path_length);
                    scan_directory_paths[child_path_offset + directory_path_length] = '/';
                    MemoryCopy(scan_directory_paths + child_path_offset + directory_path_length + 1,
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
                const OsStat *file_stat = &scan_children[index].st;
                u64 file_size = file_stat->size;
                node->bytes = file_size > 0xffffffffULL ? 0xffffffffu : (unsigned)file_size;
                tree_node_keys[node_index] = (TreeNodeMetricKey){
                    .dev = file_stat->dev,
                    .ino = file_stat->ino,
                    .mtime_sec = file_stat->mtime_sec,
                    .mtime_nsec = file_stat->mtime_nsec,
                    .size = file_size,
                    .valid = 1,
                };
                if (!metric_cache_lookup(file_stat->dev, file_stat->ino,
                                         file_stat->mtime_sec,
                                         file_stat->mtime_nsec, file_size,
                                         &node->is_binary, &node->lines,
                                         &node->code_lines, &node->statements,
                                         &node->lint_checked, node->lint_counts)) {
                    if (!pending_batch) pending_batch = metric_batch_create(next.root, scan_generation);
                    if (pending_batch) {
                        metric_batch_add(pending_batch, node_index,
                                         directory_path, directory_path_length,
                                         scan_children[index].name, name_length, file_stat);
                    }
                }
            }
        }
    }

    int measured_inline = 0;
    if (pending_batch && pending_batch->count > 0) {
        if (pending_batch->count <= 32) {
            for (int index = 0; index < pending_batch->count; ++index) {
                MetricWorkItem *item = &pending_batch->items[index];
                const char *full_path = pending_batch->path_pool + item->path_offset;
                const char *rel_path = relative_path_from_root(pending_batch->root, full_path);
                const char *file_name = pending_batch->path_pool + item->name_offset;
                measure_file_path(full_path, rel_path, file_name, item->size,
                                  &item->is_binary, &item->lines,
                                  &item->code_lines, &item->statements,
                                  &item->import_count, item->import_hashes,
                                  &item->lint_checked, item->lint_counts);
                metric_cache_store(item->dev, item->ino, item->mtime_sec, item->mtime_nsec, item->size,
                                   item->is_binary, item->lines, item->code_lines, item->statements,
                                   item->import_count, item->import_hashes,
                                   item->lint_checked, item->lint_counts);
                ProjectTreeNode *node = &next.tree[item->node_index];
                node->is_binary = item->is_binary;
                node->lines = item->lines;
                node->code_lines = item->code_lines;
                node->statements = item->statements;
                node->lint_checked = item->lint_checked;
                for (int r = 0; r < PROJECT_LINT_RULE_COUNT; ++r) {
                    node->lint_counts[r] = sat_u8_from_u16(item->lint_counts[r]);
                }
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
    load_repetition(&next);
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
    usize len = 0;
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
        if (!cstr_cmp(next.hue_rules[i].ext, key)) {
            next.hue_rules[i].hue_deg = hue_deg;
            next.hue_rules[i].chroma = chroma;
            return;
        }
    }
    if (next.hue_rule_count >= PROJECT_HUE_RULES_MAX) return;
    ProjectHueRule *r = &next.hue_rules[next.hue_rule_count++];
    MemoryCopy(r->ext, key, len + 1);
    r->hue_deg = hue_deg;
    r->chroma = chroma;
}

/* Parse simple `key = hue_deg [chroma]` lines (# comments, blank lines ignored). */
static void load_hue_config_file(const char *path)
{
    if (!path || !*path) return;
    char buf[8192];
    usize total = 0;
    if (!os_file_read_prefix(path, buf, sizeof(buf) - 1, &total, NULL) || total == 0) return;
    buf[total] = '\0';

    s8 rest = s8_from_parts(buf, (isize)total);
    while (rest.len > 0) {
        s8_cut_result line_cut = s8_cut(rest, '\n');
        s8 line = line_cut.head;
        rest = line_cut.tail;
        s8_cut_result no_cmt = s8_cut(line, '#');
        s8_cut_result kv = s8_cut(no_cmt.head, '=');
        if (!kv.ok) continue;
        s8 k = s8_trim(kv.head);
        if (k.len <= 0) continue;
        char kbuf[64];
        s8_copy_z(k, kbuf, sizeof(kbuf));
        s8 v = s8_trim(kv.tail);
        s8_cut_result sp = s8_cut(v, ' ');
        if (!sp.ok) sp = s8_cut(v, '\t');
        f64 deg = 0.0, chroma = 0.0;
        if (s8_parse_f64(s8_trim(sp.head), &deg)) {
            s8 tail = s8_trim(sp.tail);
            b32 has_c = tail.len > 0 && s8_parse_f64(tail, &chroma);
            hue_rule_set(kbuf, (float)deg, has_c ? (float)chroma : 0.0f);
        }
    }
}

static void load_hue_rules(void)
{
    MemoryZero(next.hue_rules, sizeof next.hue_rules);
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
    char cfg_dir[OS_PATH_MAX];
    char cfg_path[OS_PATH_MAX];
    if (os_config_dir(cfg_dir, sizeof(cfg_dir))) {
        if (cstr_fmt(cfg_path, sizeof cfg_path, "%s/managerc/colors.conf", cfg_dir) < sizeof cfg_path)
            load_hue_config_file(cfg_path);
    }

    config_ini_load_all(next.root, &next.options,
                        next.hue_rules, &next.hue_rule_count,
                        next.options_path, sizeof next.options_path,
                        next.options_diag, sizeof next.options_diag);

    /* Project-local legacy override: <project_root>/.managerc_colors */
    if (*next.root) {
        if (cstr_fmt(cfg_path, sizeof cfg_path, "%s/.managerc_colors", next.root) < sizeof cfg_path)
            load_hue_config_file(cfg_path);
    }
}

static int fail(const char *message)
{
    cstr_fmt(current.status, sizeof current.status, "%s", message);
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
                       cstr_cmp(next.git_branch, current.git_branch) != 0);
    int tree_changed = (current.tree_revision == 0 ||
                        git_changed ||
                        next.tree_count != current.tree_count ||
                        next.tree_truncated != current.tree_truncated ||
                        next.tree_scanning != current.tree_scanning ||
                        next.tree_names_used != current.tree_names_used ||
                        next.hue_rule_count != current.hue_rule_count ||
                        next.max_fan_in != current.max_fan_in ||
                        next.max_fan_out != current.max_fan_out ||
                        (next.tree_count > 0 && !MemoryMatch(next.tree, current.tree, (usize)next.tree_count * sizeof(ProjectTreeNode))) ||
                        (next.tree_names_used > 0 && !MemoryMatch(next.tree_names, current.tree_names, next.tree_names_used)) ||
                        (next.hue_rule_count > 0 && !MemoryMatch(next.hue_rules, current.hue_rules, (usize)next.hue_rule_count * sizeof(ProjectHueRule))));
    int source_changed = (current.source_revision == 0 ||
                          next.length != current.length ||
                          cstr_cmp(next.selected, current.selected) != 0 ||
                          (next.length > 0 && !MemoryMatch(next.source, current.source, next.length)));
    int diff_changed = (current.diff_revision == 0 ||
                        next.diff_scanning != current.diff_scanning ||
                        next.diff_truncated != current.diff_truncated ||
                        next.diff_length != current.diff_length ||
                        cstr_cmp(next.diff_target, current.diff_target) != 0 ||
                        (next.diff_length > 0 && !MemoryMatch(next.diff_text, current.diff_text, next.diff_length)));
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
                            cstr_cmp(next.decision_checkpoint, current.decision_checkpoint) != 0 ||
                            cstr_cmp(next.decision_head, current.decision_head) != 0 ||
                            next.decision_raw_diff_len != current.decision_raw_diff_len ||
                            next.decision_raw_log_len != current.decision_raw_log_len ||
                            next.decision_raw_notes_len != current.decision_raw_notes_len ||
                            next.decision_raw_truncated != current.decision_raw_truncated ||
                            (next.decision_count > 0 &&
                             !MemoryMatch(next.decisions, current.decisions, (usize)next.decision_count * sizeof(ProjectDecision))));
    int options_changed = (current.options_revision == 0 ||
                           !MemoryMatch(&next.options, &current.options, sizeof(next.options)) ||
                           cstr_cmp(next.options_path, current.options_path) != 0 ||
                           cstr_cmp(next.options_diag, current.options_diag) != 0);
    int history_changed = (current.history_revision == 0 ||
                           next.history_available != current.history_available ||
                           next.history_scanning != current.history_scanning ||
                           next.history_total_commits != current.history_total_commits ||
                           next.history_count != current.history_count ||
                           next.history_series_count != current.history_series_count ||
                           (next.history_count > 0 && !MemoryMatch(next.history_points, current.history_points, (usize)next.history_count * sizeof(ProjectHistoryPoint))));
    int lint_changed = (current.lint_revision == 0 ||
                        next.lint_detail_len != current.lint_detail_len ||
                        cstr_cmp(next.lint_target, current.lint_target) != 0 ||
                        (next.lint_detail_len > 0 && !MemoryMatch(next.lint_detail, current.lint_detail, next.lint_detail_len)));
    next.revision = current.revision + 1;
    next.tree_revision = tree_changed ? (current.tree_revision + 1) : current.tree_revision;
    next.source_revision = source_changed ? (current.source_revision + 1) : current.source_revision;
    next.options_revision = options_changed ? (current.options_revision + 1) : current.options_revision;
    next.git_revision = git_changed ? (current.git_revision + 1) : current.git_revision;
    next.diff_revision = diff_changed ? (current.diff_revision + 1) : current.diff_revision;
    next.decision_revision = decision_changed ? (current.decision_revision + 1) : current.decision_revision;
    next.history_revision = history_changed ? (current.history_revision + 1) : current.history_revision;
    next.lint_revision = lint_changed ? (current.lint_revision + 1) : current.lint_revision;
    current = next;
    fastc_prof_end();
}

/* Resolve again on refresh: a path component may have become a symlink. */
static int resolve(const char *relative, char path[2048], char normalized[1024])
{
    if (!*next.root || *relative == '/' || cstr_len(relative) >= 1024) return 0;
    cstr_fmt(path, 2048, "%s/%s", next.root, relative);
    char full[OS_PATH_MAX];
    if (!os_path_realpath(path, full, sizeof(full))) return 0;
    usize n = (usize)cstr_len(next.root);
    int ok = cstr_starts_with(full, next.root) &&
             (n == 1 || !full[n] || full[n] == '/');
    if (ok) {
        const char *suffix = full + n;
        if (*suffix == '/') ++suffix;
        ok = cstr_len(suffix) < 1024 && cstr_len(full) < 2048;
        if (ok) {
            s8_copy_z(s8_from_cstr(full), path, 2048);
            MemoryZero(normalized, 1024);
            s8_copy_z(s8_from_cstr(suffix), normalized, 1024);
        }
    }
    return ok;
}

static void sort_entries(void)
{
    for (int i = 1; i < next.entry_count; ++i) {
        __typeof__(next.entries[0]) key = next.entries[i];
        int j = i - 1;
        while (j >= 0 &&
               (key.directory != next.entries[j].directory
                    ? key.directory > next.entries[j].directory
                    : cstr_cmp(key.name, next.entries[j].name) < 0)) {
            next.entries[j + 1] = next.entries[j];
            j--;
        }
        next.entries[j + 1] = key;
    }
}

static int browse(const char *relative)
{
    char path[2048], directory[1024];
    if (!resolve(relative, path, directory)) return 0;
    OsDir *dir = os_dir_open(path);
    if (!dir) return 0;
    MemoryCopy(next.directory, directory, sizeof directory);
    MemoryZero(next.entries, sizeof next.entries);
    next.entry_count = 0;
    char name[256];
    char entry_full[OS_PATH_MAX];
    while (os_dir_next(dir, name, sizeof(name), NULL)) {
        if (cstr_eq(name, ".") || cstr_eq(name, "..")) continue;
        if (!directory[0] && cstr_eq(name, REPEAT_REPORT)) continue;
        if (cstr_fmt(entry_full, sizeof(entry_full), "%s/%s", path, name) >= sizeof(entry_full)) continue;
        OsStat st;
        if (!os_lstat(entry_full, &st) || (!st.is_file && !st.is_dir)) continue;
        if (next.entry_count == 512) {
            s8_copy_z(s8_lit("Directory limited to 512 entries"), next.status, sizeof(next.status));
            break;
        }
        int i = next.entry_count++;
        s8_copy_z(s8_from_cstr(name), next.entries[i].name, sizeof(next.entries[i].name));
        next.entries[i].directory = st.is_dir ? 1 : 0;
    }
    os_dir_close(dir);
    sort_entries();
    return 1;
}

static int read_source(const char *relative)
{
    char path[2048], selected[1024];
    if (!resolve(relative, path, selected)) return 0;
    MemoryZero(next.source, sizeof next.source);
    usize length = 0;
    b32 truncated = 0;
    if (!os_file_read_prefix(path, next.source, PROJECT_SOURCE_MAX, &length, &truncated)) return 0;
    if (mem_find_byte(next.source, 0, length)) return 0;
    if (truncated) {
        next.source[PROJECT_SOURCE_MAX] = 0;
        s8_copy_z(s8_lit("Source truncated to 256 KiB"), next.status, sizeof(next.status));
    }
    next.length = length;
    MemoryCopy(next.selected, selected, sizeof selected);
    return 1;
}

static void persist(void)
{
    fastc_prof_begin("project_persist");
    if (!project_store_save(next.root, next.selected))
        s8_copy_z(s8_lit("Could not save project state"), next.status, sizeof(next.status));
    MemoryZero(next.recent, sizeof next.recent);
    next.recent_count = project_store_recent(next.recent);
    fastc_prof_end();
}

static int open_project(const char *path, int initial)
{
    char root[OS_PATH_MAX];
    if (!os_path_realpath(path, root, sizeof(root)) || (usize)cstr_len(root) >= sizeof next.root) {
        return 0;
    }
    MemoryZero(&next, sizeof next);
    s8_copy_z(s8_from_cstr(root), next.root, sizeof(next.root));
    if (!browse("")) return 0;
    load_persisted_metrics(next.root);
    scan_tree(1);
    load_hue_rules();
    project_store_load_preferences(next.root, &next.prefs);
    next.prefs_revision = current.prefs_revision + 1;
    project_store_load_decisions(next.root, &decision_store);
    decision_tx_reset();
    next.decision_scope = decision_store.scope;
    cstr_fmt(next.decision_checkpoint, sizeof next.decision_checkpoint, "%s",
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
    if (!saved && initial) s8_copy_z(s8_lit("apps/demo/app.c"), selected, sizeof selected);
    if (*selected && !read_source(selected)) {
        MemoryZero(next.source, sizeof next.source);
        if (saved) s8_copy_z(s8_lit("Saved source unavailable"), next.status, sizeof next.status);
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
    MemoryZero(next.status, sizeof next.status);
    int error = 0;
    if (!browse(current.directory)) {
        next.entry_count = 0;
        MemoryZero(next.entries, sizeof next.entries);
        error = 1;
        s8_copy_z(s8_lit("Directory unavailable"), next.status, sizeof next.status);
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
        MemoryZero(next.source, sizeof next.source);
        error = 1;
        s8_copy_z(s8_lit("Selected source unavailable"), next.status, sizeof next.status);
    }
    u64 git_stamp = compute_git_stamp(next.root);
    int files_changed = (next.tree_count != current.tree_count ||
                         next.tree_names_used != current.tree_names_used ||
                         next.length != current.length ||
                         (next.tree_count > 0 && !MemoryMatch(next.tree, current.tree, (usize)next.tree_count * sizeof(ProjectTreeNode))));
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
        MemoryCopy(next.status, current.status, sizeof next.status);
        if (!(!MemoryMatch(&next, &current, sizeof next))) {
            fastc_prof_end();
            return;
        }
        MemoryZero(next.status, sizeof next.status);
    }
    poll_error = error;
    if ((!MemoryMatch(&next, &current, sizeof next))) publish();
    fastc_prof_end();
}

static inline u64 poll_mix64(u64 h, u64 v)
{
    return (h ^ v) * 1099511628211ULL;
}

static u64 hash_stat_path(u64 h, const char *path)
{
    if (!path || !path[0]) return h;
    OsStat st;
    if (!os_stat(path, &st) || !st.exists) return poll_mix64(h, 0ULL);
    h = poll_mix64(h, st.ino);
    h = poll_mix64(h, st.size);
    h = poll_mix64(h, (u64)st.mtime_sec);
    h = poll_mix64(h, (u64)st.mtime_nsec);
    return h;
}

static u64 compute_fast_poll_stamp(void)
{
    u64 h = 14695981039346656037ULL;
    h = hash_stat_path(h, current.root);
    char buf[2048];
    if (current.directory[0] &&
        cstr_fmt(buf, sizeof(buf), "%s/%s", current.root, current.directory) < sizeof(buf)) {
        h = hash_stat_path(h, buf);
    }
    if (current.selected[0] &&
        cstr_fmt(buf, sizeof(buf), "%s/%s", current.root, current.selected) < sizeof(buf)) {
        h = hash_stat_path(h, buf);
    }
    h = poll_mix64(h, compute_git_stamp(current.root));
    return h;
}

static u64 last_fast_poll_stamp = 0;
static i64 full_refresh_deadline = 0;

const ProjectView *project_current(void)
{
    i64 ms = os_now_ms();
    if (!current.revision) {
        char paths[8][1024];
        if ((project_store_recent(paths) <= 0 || !open_project(paths[0], 0)) &&
            !open_project(".", 1)) fail("Cannot open working directory");
        last_fast_poll_stamp = compute_fast_poll_stamp();
        full_refresh_deadline = ms + 2000;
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
        if ((!MemoryMatch(&next, &current, sizeof next))) publish();
        return &current;
    } else if (ms < deadline) return &current;
    else if (*current.root) {
        u64 fast_stamp = compute_fast_poll_stamp();
        if (fast_stamp != last_fast_poll_stamp || ms >= full_refresh_deadline) {
            refresh();
            last_fast_poll_stamp = compute_fast_poll_stamp();
            full_refresh_deadline = ms + 2000;
        }
    }
    deadline = ms + 200;
    return &current;
}

/* Keep the first eight matches in lexical order, independent of readdir order. */
static void complete(const char *query)
{
    next.open_result = 0;
    next.suggestion_count = 0;
    MemoryZero(next.suggestions, sizeof next.suggestions);
    MemoryZero(next.query, sizeof next.query);
    if (cstr_fmt(next.query, sizeof next.query, "%s", query) >= sizeof next.query) return;

    const char *slash = cstr_find_last_char(query, '/');
    const char *prefix = slash ? slash + 1 : query;
    int base = (int)(prefix - query);
    char parent[256] = ".";
    if (base) cstr_fmt(parent, sizeof parent, "%.*s", base, query);
    char full[OS_PATH_MAX];
    if (!os_path_realpath(parent, full, sizeof(full))) return;
    OsDir *dir = os_dir_open(full);
    if (dir) {
        char name[256];
        char probe[OS_PATH_MAX];
        while (os_dir_next(dir, name, sizeof(name), NULL)) {
            if (!cstr_starts_with(name, prefix) || cstr_eq(name, ".") || cstr_eq(name, "..")) continue;
            if (cstr_fmt(probe, sizeof(probe), "%s%s%s", full, full[1] ? "/" : "", name) >= sizeof(probe)) continue;
            OsStat st;
            if (!os_stat(probe, &st) || !st.is_dir) continue;
            char path[1024];
            if (cstr_fmt(path, sizeof path, "%s/", probe) >= sizeof path) continue;
            int i = 0;
            while (i < next.suggestion_count && cstr_cmp(next.suggestions[i], path) < 0) ++i;
            if (i == 8) continue;
            if (next.suggestion_count < 8) ++next.suggestion_count;
            for (int j = next.suggestion_count - 1; j > i; --j)
                s8_copy_z(s8_from_cstr(next.suggestions[j - 1]), next.suggestions[j], sizeof(next.suggestions[j]));
            s8_copy_z(s8_from_cstr(path), next.suggestions[i], sizeof(next.suggestions[i]));
        }
        os_dir_close(dir);
    }
}

static int parse_preferences_command(const char *arguments, ProjectPreferences *preferences)
{
    ProjectPreferences parsed = {0};
    const char *cursor = arguments;
    int values[4];
    for (int index = 0; index < 4; ++index) {
        while (*cursor == ' ') cursor++;
        if (!*cursor) return 0;
        const char *end = NULL;
        i64 number = cstr_parse_i64_prefix(cursor, &end);
        if (end == cursor || (*end != ' ' && *end != '\t' && *end != '\0')) return 0;
        values[index] = (int)number;
        cursor = end;
    }
    parsed.loaded = 1;
    parsed.metric = values[0] < 0 ? 0 : (values[0] > 3 ? 3 : values[0]);
    parsed.color_mode = values[1] < 0 ? 0 : (values[1] > 7 ? 7 : values[1]);
    parsed.hide_wrappers = values[2] != 0;
    parsed.hide_binaries = values[3] != 0;

    while (*cursor == ' ') cursor++;
    while (*cursor == '\t') {
        cursor++;
        const char *segment_end = cstr_find_char(cursor, '\t');
        usize segment_length = segment_end ? (usize)(segment_end - cursor) : (usize)cstr_len(cursor);
        if (segment_length > 0 && segment_length < PROJECT_HIDDEN_PATH_MAX &&
            parsed.hidden_count < PROJECT_HIDDEN_MAX) {
            char candidate[PROJECT_HIDDEN_PATH_MAX];
            MemoryCopy(candidate, cursor, segment_length);
            candidate[segment_length] = '\0';
            if (candidate[0] != '/') {
                MemoryCopy(parsed.hidden_paths[parsed.hidden_count++], candidate, segment_length + 1);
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
    if (!cstr_cmp(action_token, "accept")) {
        *out_status = PROJECT_DECISION_ACCEPTED;
        return 1;
    }
    if (!cstr_cmp(action_token, "lock")) {
        *out_status = PROJECT_DECISION_LOCKED;
        return 1;
    }
    if (!cstr_cmp(action_token, "reject")) {
        *out_status = PROJECT_DECISION_REJECTED;
        return 1;
    }
    if (!cstr_cmp(action_token, "explain")) {
        *out_status = PROJECT_DECISION_EXPLAIN;
        return 1;
    }
    if (!cstr_cmp(action_token, "reset")) {
        *out_status = PROJECT_DECISION_PENDING;
        return 1;
    }
    return 0;
}

static void apply_single_triage_entry(u64 fingerprint,
                                      unsigned char new_status, const char *note)
{
    int slot = -1;
    for (int index = 0; index < decision_store.entry_count; ++index) {
        if (decision_store.entries[index].fingerprint == (u64)fingerprint) {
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
        MemoryZero(&decision_store.entries[slot], sizeof decision_store.entries[slot]);
        decision_store.entries[slot].fingerprint = (u64)fingerprint;
    }

    decision_store.entries[slot].status = new_status;
    if ((note && *note) || new_status == PROJECT_DECISION_PENDING) {
        cstr_fmt(decision_store.entries[slot].note, sizeof decision_store.entries[slot].note,
                 "%s", new_status == PROJECT_DECISION_PENDING ? "" : note);
    }

    if (new_status == PROJECT_DECISION_LOCKED) {
        for (int index = 0; index < next.decision_count; ++index) {
            if (next.decisions[index].fingerprint == fingerprint) {
                ProjectDecision copy = next.decisions[index];
                copy.status = PROJECT_DECISION_LOCKED;
                cstr_fmt(copy.note, sizeof copy.note, "%s", decision_store.entries[slot].note);
                if (!project_store_append_contract(next.root, &copy)) {
                    s8_copy_z(s8_lit("Could not write .managerc_contracts"), next.status, sizeof next.status);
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
        s8_copy_z(s8_lit("Could not save decision triage"), next.status, sizeof next.status);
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
    const char *after_hash = NULL;
    u64 fingerprint = cstr_parse_u64_prefix(arguments, 16, &after_hash);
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
    const char *note_tab = cstr_find_char(cursor, '\t');
    const char *note = note_tab ? note_tab + 1 : "";
    const char *list_end = note_tab ? note_tab : (cursor + (usize)cstr_len(cursor));

    int updated = 0;
    while (cursor < list_end && updated < PROJECT_DECISIONS_MAX) {
        while (cursor < list_end && (*cursor == ',' || *cursor == ' ')) cursor++;
        if (cursor >= list_end) break;
        const char *after = NULL;
        u64 fingerprint = cstr_parse_u64_prefix(cursor, 16, &after);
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
    if (cstr_starts_with(command, "open ") || cstr_eq(command, "open")) {
        if (command[4] && open_project(command + 5, 0)) {
            current.open_result = 1;
            return 1;
        }
        current.open_result = -1;
        return fail("Cannot open project directory");
    }
    next = current;
    MemoryZero(next.status, sizeof next.status);
    if (cstr_starts_with(command, "complete ") || cstr_eq(command, "complete")) {
        complete(command[8] ? command + 9 : "");
    } else if (cstr_starts_with(command, "cd ")) {
        if (!browse(command + 3)) return fail("Cannot browse directory within project");
    } else if (cstr_starts_with(command, "select ")) {
        if (!read_source(command + 7)) return fail("Cannot read text file within project");
        if (next.git_available) {
            git_service_request_diff(next.root, next.selected);
            next.diff_scanning = 1;
        }
        persist();
    } else if (cstr_starts_with(command, "lint ")) {
        const char *raw_target = command + 5;
        char path[2048], normalized[1024] = "";
        if (!*raw_target || !resolve(raw_target, path, normalized))
            return fail("Cannot lint path outside project");
        cstr_fmt(next.lint_target, sizeof next.lint_target, "%s", normalized);
        next.lint_detail[0] = '\0';
        next.lint_detail_len = 0;
        usize file_len = 0;
        u8 *buf = os_file_read_alloc(path, 1024 * 1024, &file_len);
        if (buf) {
            u16 counts[PROJECT_LINT_RULE_COUNT];
            u8 checked = 0;
            StrBuf dsb = sb_from_buf(next.lint_detail, sizeof next.lint_detail);
            style_lint_scan_buffer(normalized, buf, file_len, counts, &checked, &dsb, 10);
            next.lint_detail_len = (unsigned)dsb.len;
            os_mem_free(buf);
        }
    } else if (cstr_eq(command, "diff") || cstr_starts_with(command, "diff ")) {
        const char *raw_target = command[4] ? command + 5 : "";
        char path[2048], normalized[1024] = "";
        if (*raw_target && !resolve(raw_target, path, normalized))
            return fail("Cannot diff path outside project");
        git_service_request_diff(next.root, normalized);
        cstr_fmt(next.diff_target, sizeof next.diff_target, "%s", normalized);
        next.diff_scanning = 1;
    } else if (cstr_eq(command, "diff-sync")) {
        git_service_sync_diff(3000);
        git_service_apply_diff(&next, &applied_diff_sequence);
    } else if (cstr_eq(command, "history")) {
        if (*next.root) {
            git_service_request_history(next.root);
            next.history_scanning = 1;
        }
    } else if (cstr_eq(command, "history-sync")) {
        if (*next.root && !next.history_available && !next.history_scanning) {
            git_service_request_history(next.root);
        }
        git_service_sync_history(5000);
        git_service_apply_history(&next, &applied_history_sequence);
    } else if (cstr_starts_with(command, "prefs ")) {
        ProjectPreferences updated;
        if (!parse_preferences_command(command + 6, &updated))
            return fail("Invalid project preferences");
        next.prefs = updated;
        if (!project_store_save_preferences(next.root, &next.prefs))
            s8_copy_z(s8_lit("Could not save project preferences"), next.status, sizeof next.status);
    } else if (cstr_starts_with(command, "opt ")) {
        s8 rest_opt = s8_trim(s8_from_cstr(command + 4));
        s8_cut_result c1 = s8_cut(rest_opt, ' ');
        s8_cut_result c2 = s8_cut(s8_trim(c1.tail), ' ');
        if (!c1.ok || !c2.ok || c1.head.len <= 0 || c2.head.len <= 0)
            return fail("Invalid opt command (expected: opt <section> <key> <value>)");
        s8 raw_val = s8_trim(c2.tail);
        if (raw_val.len <= 0) return fail("Missing opt value");
        char sec[64], key[64], val[128];
        s8_copy_z(c1.head, sec, sizeof sec);
        s8_copy_z(c2.head, key, sizeof key);
        s8_copy_z(raw_val, val, sizeof val);
        char ini_path[OS_PATH_MAX];
        if (!config_ini_user_path(ini_path, 1) || !config_ini_set_key(ini_path, sec, key, val))
            return fail("Could not write managerc.ini");
        load_hue_rules();
    } else if (cstr_eq(command, "opt-reset")) {
        char ini_path[OS_PATH_MAX];
        if (!config_ini_user_path(ini_path, 1) || !config_ini_reset_file(ini_path))
            return fail("Could not reset managerc.ini");
        load_hue_rules();
    } else if (cstr_eq(command, "git-refresh")) {
        git_service_request_refresh();
    } else if (cstr_eq(command, "git-sync")) {
        git_service_sync(3000);
        git_service_apply(&next, &applied_git_sequence);
    } else if (cstr_eq(command, "tree-sync")) {
        metric_worker_sync(5000);
        apply_completed_metrics(&next);
    } else if (cstr_starts_with(command, "decision-scope ")) {
        const char *end = NULL;
        i64 scope = cstr_parse_i64_prefix(command + 15, &end);
        if (end == command + 15 || scope < 0 || scope >= PROJECT_DECISION_SCOPE_COUNT)
            return fail("Invalid decision scope");
        decision_tx_record(current.decision_tx);
        decision_store.scope = (int)scope;
        decision_store.loaded = 1;
        project_store_save_decisions(next.root, &decision_store);
        next.decision_scope = (int)scope;
        next.decision_scanning = 1;
        decision_service_request_refresh(decision_store.scope, decision_store.checkpoint);
    } else if (cstr_starts_with(command, "decision-preview ")) {
        const char *end = NULL;
        i64 scope = cstr_parse_i64_prefix(command + 17, &end);
        if (end == command + 17 || scope < 0 || scope >= PROJECT_DECISION_SCOPE_COUNT)
            return fail("Invalid decision scope");
        next.decision_scope = (int)scope;
        next.decision_scanning = 1;
        decision_service_request_refresh((int)scope, decision_store.checkpoint);
    } else if (!cstr_cmp(command, "decision-refresh")) {
        next.decision_scanning = 1;
        decision_service_request_refresh(decision_store.scope, decision_store.checkpoint);
    } else if (!cstr_cmp(command, "decision-sync")) {
        decision_service_sync(3500);
        decision_service_apply(&next, &decision_store, &applied_decision_sequence);
        project_store_save_redirects(next.root, next.decisions, next.decision_count);
    } else if (!cstr_cmp(command, "decision-checkpoint")) {
        if (!next.decision_head[0]) return fail("No Git HEAD for checkpoint");
        decision_tx_record(current.decision_tx);
        cstr_fmt(decision_store.checkpoint, sizeof decision_store.checkpoint, "%s", next.decision_head);
        cstr_fmt(next.decision_checkpoint, sizeof next.decision_checkpoint, "%s", next.decision_head);
        decision_store.loaded = 1;
        project_store_save_decisions(next.root, &decision_store);
        if (decision_store.scope == PROJECT_DECISION_SCOPE_CHECKPOINT) {
            next.decision_scanning = 1;
            decision_service_request_refresh(decision_store.scope, decision_store.checkpoint);
        }
    } else if (cstr_starts_with(command, "decision-triage ")) {
        decision_tx_record(current.decision_tx);
        if (!update_decision_triage(command + 16))
            return fail("Invalid decision triage command");
    } else if (cstr_starts_with(command, "decision-triage-batch ")) {
        decision_tx_record(current.decision_tx);
        if (!update_decision_triage_batch(command + 22))
            return fail("Invalid decision batch triage command");
    } else if (cstr_starts_with(command, "decision-snap ")) {
        const char *end = NULL;
        i64 tx_id = cstr_parse_i64_prefix(command + 14, &end);
        if (end == command + 14 || tx_id < 0 || tx_id > 1000000000LL)
            return fail("Invalid decision-snap tx id");
        decision_tx_record((i32)tx_id);
    } else if (cstr_starts_with(command, "decision-goto ")) {
        const char *end = NULL;
        i64 tx_id = cstr_parse_i64_prefix(command + 14, &end);
        if (end == command + 14 || tx_id < 0 || tx_id > 1000000000LL)
            return fail("Invalid decision-goto tx id");
        if (!decision_tx_restore((i32)tx_id))
            return fail("Decision transaction not found");
    } else return fail("Unknown project request");
    publish();
    return 1;
}
