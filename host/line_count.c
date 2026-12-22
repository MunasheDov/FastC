#include "line_count.h"
#include "fs_index.h"
#include "os.h"
#include "style_lint.h"

/* Off-thread lens data for the active file-index snapshot. Mirrors ManagerC's
 * project scanner measurements: content-based binary probe, logical lines,
 * native style lint counts, import coupling, and repetition report rows. */

enum {
    LC_REPORT_MAX = 4 * 1024 * 1024,
    LC_IMPORTS_MAX = TM_LENS_IMPORTS_MAX,
};

typedef struct {
    u64 generation;
} LcReq;

typedef struct {
    u64 hash;
    i32 head;
} LensBucket;

typedef struct {
    i32 node;
    i32 next;
} LensChain;

typedef struct {
    LensBucket *buckets;
    u32 bucket_cap;
    LensChain *chains;
    i32 chain_cap;
    i32 chain_used;
} LensCoupling;

static OsAsyncWorker *g_lc_worker;
static OsMutex *g_lc_mu;
static volatile i32 g_lc_cancel;
static TmLensNode g_lens_work[TM_INDEX_MAX_NODES];
static TmLensNode g_lens_pub[TM_INDEX_MAX_NODES];
static TmLensSummary g_lens_sum_work;
static TmLensSummary g_lens_sum_pub;
static u8 g_lc_scan_buf[TM_LENS_SCAN_CAP];
static u64 g_lc_pub_gen;
static u32 g_lc_pub_count;
static u64 g_lc_rev;
static u64 g_lc_seen_rev;
static u64 g_lc_running_gen;
static u64 g_lc_pending_gen;
static i32 g_lc_ready;

static void lc_lock(void) {
    if (g_lc_mu) os_mutex_lock(g_lc_mu);
}

static void lc_unlock(void) {
    if (g_lc_mu) os_mutex_unlock(g_lc_mu);
}

static u16 lc_sat_u16(u32 v) {
    return v > 65535u ? 65535u : (u16)v;
}

static u32 lc_sat_u32(u32 a, u32 b) {
    return (0xffffffffu - a < b) ? 0xffffffffu : a + b;
}

static u16 lc_sat_add_u16(u16 a, u16 b) {
    u32 sum = (u32)a + (u32)b;
    return sum > 65535u ? 65535u : (u16)sum;
}

static u64 lc_import_hash_lower(const char *text, usize length) {
    if (!text || length == 0) return 0;
    u64 hash = 14695981039346656037ULL;
    for (usize index = 0; index < length; ++index) {
        u8 byte = (u8)text[index];
        if (byte >= 'A' && byte <= 'Z') byte = (u8)(byte - 'A' + 'a');
        hash = (hash ^ byte) * 1099511628211ULL;
    }
    return hash ? hash : 1ULL;
}

static void lc_add_unique_import(u64 hashes[LC_IMPORTS_MAX], u8 *count, u64 hash) {
    if (!hash || !count || *count >= LC_IMPORTS_MAX) return;
    for (u8 index = 0; index < *count; ++index) {
        if (hashes[index] == hash) return;
    }
    hashes[(*count)++] = hash;
}

static void lc_add_path_basename_hash(const char *path, usize length,
                                      u64 hashes[LC_IMPORTS_MAX], u8 *count) {
    while (length > 0 && (path[length - 1] == '/' || path[length - 1] == '\\')) length--;
    if (length == 0) return;
    usize start = length;
    while (start > 0 && path[start - 1] != '/' && path[start - 1] != '\\') start--;
    usize base_length = length - start;
    if (base_length < 2) return;
    lc_add_unique_import(hashes, count, lc_import_hash_lower(path + start, base_length));
}

static void lc_extract_line_imports(const char *line, i32 line_length, i32 lang,
                                    u64 hashes[LC_IMPORTS_MAX], u8 *count) {
    if (!line || line_length <= 0 || !count || *count >= LC_IMPORTS_MAX) return;
    i32 pos = 0;
    while (pos < line_length && (line[pos] == ' ' || line[pos] == '\t')) pos++;
    if (pos >= line_length) return;
    const char *text = line + pos;
    i32 remaining = line_length - pos;

    if (text[0] == '#') {
        i32 cursor = 1;
        while (cursor < remaining && (text[cursor] == ' ' || text[cursor] == '\t')) cursor++;
        if (remaining - cursor >= 8 && MemoryMatch(text + cursor, "include", 7) &&
            (text[cursor + 7] == ' ' || text[cursor + 7] == '\t' ||
             text[cursor + 7] == '"' || text[cursor + 7] == '<')) {
            cursor += 7;
            while (cursor < remaining && (text[cursor] == ' ' || text[cursor] == '\t')) cursor++;
            if (cursor < remaining && (text[cursor] == '"' || text[cursor] == '<')) {
                char close_char = text[cursor] == '"' ? '"' : '>';
                cursor++;
                i32 start = cursor;
                while (cursor < remaining && text[cursor] != close_char) cursor++;
                if (cursor > start && cursor < remaining) {
                    lc_add_path_basename_hash(text + start, (usize)(cursor - start), hashes, count);
                }
            }
        }
        return;
    }

    if (remaining >= 7 && MemoryMatch(text, "using", 5) &&
        (text[5] == ' ' || text[5] == '\t')) {
        i32 cursor = 5;
        while (cursor < remaining && (text[cursor] == ' ' || text[cursor] == '\t')) cursor++;
        if (remaining - cursor >= 7 && MemoryMatch(text + cursor, "static", 6) &&
            (text[6 + cursor] == ' ' || text[6 + cursor] == '\t')) {
            cursor += 6;
            while (cursor < remaining && (text[cursor] == ' ' || text[cursor] == '\t')) cursor++;
        }
        i32 semi = cursor;
        i32 equal_pos = -1;
        while (semi < remaining && text[semi] != ';') {
            if (text[semi] == '=' && equal_pos < 0) equal_pos = semi;
            semi++;
        }
        if (semi < remaining) {
            if (equal_pos >= 0) {
                cursor = equal_pos + 1;
                while (cursor < semi && (text[cursor] == ' ' || text[cursor] == '\t')) cursor++;
            }
            i32 end = semi;
            while (end > cursor && (text[end - 1] == ' ' || text[end - 1] == '\t')) end--;
            i32 last_dot = end;
            while (last_dot > cursor && text[last_dot - 1] != '.') last_dot--;
            if (end - last_dot >= 2) {
                lc_add_unique_import(hashes, count,
                                     lc_import_hash_lower(text + last_dot, (usize)(end - last_dot)));
            }
        }
        return;
    }

    if (remaining >= 6 && MemoryMatch(text, "from", 4) &&
        (text[4] == ' ' || text[4] == '\t')) {
        i32 cursor = 4;
        while (cursor < remaining && (text[cursor] == ' ' || text[cursor] == '\t' || text[cursor] == '.'))
            cursor++;
        i32 module_start = cursor;
        while (cursor < remaining && text[cursor] != ' ' && text[cursor] != '\t') cursor++;
        i32 module_end = cursor;
        i32 last_dot = module_end;
        while (last_dot > module_start && text[last_dot - 1] != '.') last_dot--;
        if (module_end - last_dot >= 2) {
            lc_add_unique_import(hashes, count,
                                 lc_import_hash_lower(text + last_dot, (usize)(module_end - last_dot)));
        }
        while (cursor < remaining && (text[cursor] == ' ' || text[cursor] == '\t')) cursor++;
        if (remaining - cursor >= 7 && MemoryMatch(text + cursor, "import", 6) &&
            (text[cursor + 6] == ' ' || text[cursor + 6] == '\t')) {
            cursor += 6;
            while (cursor < remaining && (text[cursor] == ' ' || text[cursor] == '\t' || text[cursor] == '('))
                cursor++;
            i32 sym_start = cursor;
            while (cursor < remaining &&
                   ((text[cursor] >= 'a' && text[cursor] <= 'z') ||
                    (text[cursor] >= 'A' && text[cursor] <= 'Z') ||
                    (text[cursor] >= '0' && text[cursor] <= '9') ||
                    text[cursor] == '_')) {
                cursor++;
            }
            if (cursor - sym_start >= 2) {
                lc_add_unique_import(hashes, count,
                                     lc_import_hash_lower(text + sym_start, (usize)(cursor - sym_start)));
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
                    lc_add_path_basename_hash(quote, (usize)(end - quote), hashes, count);
                }
            }
            return;
        }
        i32 cursor = 6;
        while (cursor < remaining && (text[cursor] == ' ' || text[cursor] == '\t')) cursor++;
        if (cursor < remaining && (text[cursor] == '"' || text[cursor] == '\'')) {
            char close_char = text[cursor++];
            i32 start = cursor;
            while (cursor < remaining && text[cursor] != close_char) cursor++;
            if (cursor > start && cursor < remaining) {
                lc_add_path_basename_hash(text + start, (usize)(cursor - start), hashes, count);
            }
            return;
        }
        i32 start = cursor;
        while (cursor < remaining && text[cursor] != ' ' && text[cursor] != '\t' &&
               text[cursor] != ',' && text[cursor] != ';') {
            cursor++;
        }
        i32 last_dot = cursor;
        while (last_dot > start && text[last_dot - 1] != '.') last_dot--;
        if (cursor - last_dot >= 2) {
            lc_add_unique_import(hashes, count,
                                 lc_import_hash_lower(text + last_dot, (usize)(cursor - last_dot)));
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
                    lc_add_path_basename_hash(quote, (usize)(end - quote), hashes, count);
                }
            }
        }
    }
}

static i32 lc_ext_eq(const char *ext, const char *lit) {
    if (!ext) return 0;
    while (*ext && *lit) {
        char a = *ext++;
        char b = *lit++;
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (a != b) return 0;
    }
    return *ext == 0 && *lit == 0;
}

static i32 lc_classify_lang(const char *name) {
    const char *dot = cstr_find_last_char(name, '.');
    if (!dot) {
        if (!cstr_cmp(name, "Makefile") || !cstr_cmp(name, "makefile") ||
            !cstr_cmp(name, "GNUmakefile")) return 3;
        return 0;
    }
    if (lc_ext_eq(dot, ".c") || lc_ext_eq(dot, ".h") || lc_ext_eq(dot, ".cc") ||
        lc_ext_eq(dot, ".cpp") || lc_ext_eq(dot, ".cxx") || lc_ext_eq(dot, ".hpp")) return 1;
    if (lc_ext_eq(dot, ".js") || lc_ext_eq(dot, ".ts") || lc_ext_eq(dot, ".java") ||
        lc_ext_eq(dot, ".cs") || lc_ext_eq(dot, ".rs") || lc_ext_eq(dot, ".go") ||
        lc_ext_eq(dot, ".zig") || lc_ext_eq(dot, ".glsl")) return 2;
    if (lc_ext_eq(dot, ".py") || lc_ext_eq(dot, ".sh") || lc_ext_eq(dot, ".mk") ||
        lc_ext_eq(dot, ".toml") || lc_ext_eq(dot, ".yaml") || lc_ext_eq(dot, ".yml") ||
        lc_ext_eq(dot, ".cmake")) return 3;
    return 0;
}

static i32 lc_is_ident_char(u8 c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

static void lc_measure_buffer(const u8 *buf, usize file_len, const char *rel_path, const char *name,
                              TmLensNode *out, u64 out_imports[LC_IMPORTS_MAX], u8 *out_import_count) {
    out->binary = 0;
    out->lines = 0;
    out->lint_total = 0;
    out->lint_checked = 0;
    out_import_count[0] = 0;
    if (!buf || file_len == 0) {
        out->lint_checked = style_lint_classify_path(rel_path);
        return;
    }
    usize probe_len = file_len < 4096 ? file_len : 4096;
    for (usize i = 0; i < probe_len; ++i) {
        if (buf[i] == 0) {
            out->binary = 1;
            return;
        }
    }

    u16 lint_counts[PROJECT_LINT_RULE_COUNT];
    style_lint_scan_buffer(rel_path, buf, file_len, lint_counts, &out->lint_checked, NULL, 0);
    u32 lint_sum = 0;
    for (i32 r = 0; r < PROJECT_LINT_RULE_COUNT; ++r) lint_sum += lint_counts[r];
    out->lint_total = lc_sat_u16(lint_sum);

    i32 lang = lc_classify_lang(name);
    i32 c_comments = (lang == 1 || lang == 2);
    i32 hash_comments = (lang == 3);
    i32 count_stmts = (lang == 1);

    u32 lines = 0;
    u32 code_lines = 0;
    i32 in_block_comment = 0;
    i32 in_line_comment = 0;
    i32 in_preproc = 0;
    i32 in_string = 0;
    i32 escape = 0;
    i32 line_has_code = 0;
    i32 line_start = 1;
    i32 prev_slash = 0;
    i32 prev_star = 0;
    i32 prev_backslash = 0;
    char word[16];
    i32 word_len = 0;
    char line_buffer[256];
    i32 line_buffer_length = 0;
    i32 ended_with_nl = buf[file_len - 1] == '\n';

    for (usize i = 0; i < file_len; ++i) {
        u8 c = buf[i];
        if (c == '\n') {
            if (line_buffer_length > 0 && *out_import_count < LC_IMPORTS_MAX) {
                line_buffer[line_buffer_length] = '\0';
                lc_extract_line_imports(line_buffer, line_buffer_length, lang,
                                        out_imports, out_import_count);
            }
            line_buffer_length = 0;
            lines++;
            if (line_has_code) code_lines++;
            if (count_stmts && word_len > 0) word_len = 0;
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
        if (!in_block_comment && !in_line_comment && line_buffer_length < (i32)sizeof(line_buffer) - 1) {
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
            if (escape) escape = 0;
            else if (c == '\\') escape = 1;
            else if (c == (u8)in_string) in_string = 0;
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
            if (count_stmts && !in_preproc && word_len > 0) word_len = 0;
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
            if (count_stmts && !in_preproc && word_len > 0) word_len = 0;
            prev_slash = 1;
            prev_backslash = 0;
            continue;
        }
        line_has_code = 1;
        if (c == '"' || c == '\'') {
            if (count_stmts && !in_preproc && word_len > 0) word_len = 0;
            in_string = c;
            escape = 0;
            prev_backslash = 0;
            continue;
        }
        if (count_stmts && !in_preproc) {
            if (lc_is_ident_char(c)) {
                if (word_len < (i32)sizeof(word)) word[word_len++] = (char)c;
                else word_len = (i32)sizeof(word);
            } else if (word_len > 0) {
                word_len = 0;
            }
        }
        prev_backslash = (c == '\\');
    }
    if (!ended_with_nl && file_len > 0) {
        if (line_buffer_length > 0 && *out_import_count < LC_IMPORTS_MAX) {
            line_buffer[line_buffer_length] = '\0';
            lc_extract_line_imports(line_buffer, line_buffer_length, lang,
                                    out_imports, out_import_count);
        }
        lines++;
        if (line_has_code) code_lines++;
    }
    out->lines = lines;
    out->code_lines = code_lines;
}

static void lc_coupling_insert(LensCoupling *tbl, u64 hash, i32 node_index) {
    if (!hash || !tbl || !tbl->buckets || !tbl->chains) return;
    if (tbl->chain_used >= tbl->chain_cap) return;
    u32 mask = tbl->bucket_cap - 1u;
    u32 slot = (u32)((hash ^ (hash >> 32)) & mask);
    for (u32 probe = 0; probe < tbl->bucket_cap; ++probe) {
        LensBucket *bucket = &tbl->buckets[(slot + probe) & mask];
        if (bucket->hash == 0) {
            i32 entry = tbl->chain_used++;
            tbl->chains[entry].node = node_index;
            tbl->chains[entry].next = -1;
            bucket->hash = hash;
            bucket->head = entry;
            return;
        }
        if (bucket->hash == hash) {
            i32 entry = tbl->chain_used++;
            tbl->chains[entry].node = node_index;
            tbl->chains[entry].next = bucket->head;
            bucket->head = entry;
            return;
        }
    }
}

static i32 lc_coupling_lookup(const LensCoupling *tbl, const FileIndexSnapshot *snap,
                              u64 hash, i32 caller_index) {
    if (!hash || !tbl || !tbl->buckets || !tbl->chains) return -1;
    u32 mask = tbl->bucket_cap - 1u;
    u32 slot = (u32)((hash ^ (hash >> 32)) & mask);
    u32 caller_parent = snap->nodes[caller_index].parent;
    for (u32 probe = 0; probe < tbl->bucket_cap; ++probe) {
        const LensBucket *bucket = &tbl->buckets[(slot + probe) & mask];
        if (bucket->hash == 0) return -1;
        if (bucket->hash != hash) continue;
        i32 fallback = -1;
        for (i32 chain = bucket->head; chain >= 0; chain = tbl->chains[chain].next) {
            i32 candidate = tbl->chains[chain].node;
            if (candidate == caller_index) continue;
            if (snap->nodes[candidate].parent == caller_parent) return candidate;
            if (fallback < 0) fallback = candidate;
        }
        return fallback;
    }
    return -1;
}

static i32 lc_build_coupling(const FileIndexSnapshot *snap, u32 count, LensCoupling *tbl,
                             u32 cap_files) {
    MemoryZeroStruct(tbl);
    i32 chain_cap = (i32)cap_files * 2 + 2;
    u32 bucket_cap = 256u;
    while (bucket_cap < (u32)chain_cap * 2u) bucket_cap *= 2u;
    tbl->buckets = (LensBucket *)os_mem_calloc(bucket_cap, sizeof(LensBucket));
    tbl->chains = (LensChain *)os_mem_calloc((usize)chain_cap, sizeof(LensChain));
    if (!tbl->buckets || !tbl->chains) {
        os_mem_free(tbl->buckets);
        os_mem_free(tbl->chains);
        MemoryZeroStruct(tbl);
        return 0;
    }
    tbl->bucket_cap = bucket_cap;
    tbl->chain_cap = chain_cap;
    u32 seen = 0;
    for (u32 i = 1; i < count && seen < cap_files; ++i) {
        const FileIndexNode *n = &snap->nodes[i];
        if (n->flags & (TM_NODE_DIR | TM_NODE_SYMLINK)) continue;
        if (n->name_len == 0 || n->name_off + n->name_len > snap->names_used) continue;
        const char *name = snap->names + n->name_off;
        usize name_len = (usize)n->name_len;
        seen++;
        lc_coupling_insert(tbl, lc_import_hash_lower(name, name_len), (i32)i);
        usize dot_pos = name_len;
        while (dot_pos > 0 && name[dot_pos - 1] != '.') dot_pos--;
        if (dot_pos >= 3) {
            lc_coupling_insert(tbl, lc_import_hash_lower(name, dot_pos - 1), (i32)i);
        }
    }
    return 1;
}

static i32 lc_lookup_report_node(const FileIndexSnapshot *snap, const char *path, usize len, u32 *out) {
    if (!path || len == 0 || len >= TM_INDEX_PATH_MAX) return 0;
    char buf[TM_INDEX_PATH_MAX];
    MemoryCopy(buf, path, len);
    buf[len] = '\0';
    return fs_index_lookup(snap, buf, out);
}

static void lc_clear_repetition(u32 count) {
    for (u32 i = 0; i < count; ++i) {
        g_lens_work[i].repeat_kind = 0;
        g_lens_work[i].repeat_total = 0;
        g_lens_work[i].repeat_tokens = 0;
        g_lens_work[i].repeat_peer = TM_LENS_REPEAT_PEER_NONE;
    }
}

static void lc_load_repetition(const FileIndexSnapshot *snap, u32 count) {
    char path[OS_PATH_MAX];
    cstr_fmt(path, sizeof(path), "%s/.fastc-repetition.tsv", snap->root);
    OsStat report;
    if (!os_lstat(path, &report) || !report.is_file || report.size > LC_REPORT_MAX) return;
    u8 *buf = (u8 *)os_mem_alloc((usize)report.size + 1);
    if (!buf) return;
    usize len = 0;
    if (!os_file_read_prefix(path, buf, (usize)report.size, &len, NULL) || len != report.size) {
        os_mem_free(buf);
        return;
    }
    buf[len] = '\0';
    s8 rest = s8_from_parts(buf, (isize)len);
    i32 ok = 1;
    while (rest.len > 0) {
        s8_cut_result line = s8_cut(rest, '\n');
        if (!line.ok) {
            ok = 0;
            break;
        }
        rest = line.tail;
        s8 field[7];
        for (i32 i = 0; i < 7; ++i) {
            s8_cut_result col = s8_cut(line.head, '\t');
            if (col.ok != (i < 6)) {
                ok = 0;
                break;
            }
            field[i] = col.head;
            line.head = col.tail;
        }
        if (!ok) break;
        u32 node = 0;
        if (!lc_lookup_report_node(snap, (const char *)field[0].data, (usize)field[0].len, &node) || node == 0 ||
            node >= count) {
            ok = 0;
            break;
        }
        if (snap->nodes[node].mtime_sec > (u64)report.mtime_sec) {
            ok = 0;
            break;
        }
        i64 total = 0, tokens = 0, start = 0, other = 0;
        if (!s8_parse_i64(field[1], &total) || total < 0 || total > 0xffffffffll ||
            !s8_parse_i64(field[2], &tokens) || tokens < 0 || tokens > total ||
            !s8_parse_i64(field[4], &start) || start < 0 || start > 0xffffffffll ||
            !s8_parse_i64(field[5], &other) || other < 0 || other > 0xffffffffll) {
            ok = 0;
            break;
        }
        u32 kind = s8_eq(field[6], s8_lit("none")) ? 1 :
                   s8_eq(field[6], s8_lit("exact")) ? 2 :
                   s8_eq(field[6], s8_lit("renamed")) ? 3 :
                   s8_eq(field[6], s8_lit("partial")) ? 4 : 0;
        if (!kind) {
            ok = 0;
            break;
        }
        TmLensNode *ln = &g_lens_work[node];
        if (ln->repeat_kind) {
            ok = 0;
            break;
        }
        u32 peer_node = TM_LENS_REPEAT_PEER_NONE;
        if (tokens) {
            u32 peer = 0;
            if (kind == 1 || !start || !other ||
                !lc_lookup_report_node(snap, (const char *)field[3].data, (usize)field[3].len, &peer) ||
                peer == 0 || (snap->nodes[peer].flags & TM_NODE_DIR)) {
                ok = 0;
                break;
            }
            peer_node = peer;
        } else if ((kind != 1 && kind != 4) || start || other ||
                   !s8_eq(field[3], s8_lit("-"))) {
            ok = 0;
            break;
        }
        ln->repeat_kind = (u8)kind;
        ln->repeat_total = (u32)total;
        ln->repeat_tokens = (u32)tokens;
        ln->repeat_peer = peer_node;
        ln->repeat_line = (u32)start;
        ln->repeat_peer_line = (u32)other;
    }
    if (ok) {
        for (u32 i = 1; i < count; ++i) {
            if (g_lens_work[i].repeat_peer != TM_LENS_REPEAT_PEER_NONE &&
                g_lens_work[i].repeat_peer < count &&
                g_lens_work[g_lens_work[i].repeat_peer].repeat_tokens == 0) {
                ok = 0;
                break;
            }
        }
    }
    if (!ok) lc_clear_repetition(count);
    os_mem_free(buf);
}

static void lc_job(const void *raw_req, void *user_ctx) {
    (void)user_ctx;
    const LcReq *req = (const LcReq *)raw_req;
    if (!req) return;
    u64 want = req->generation;
    const FileIndexSnapshot *snap = fs_index_api()->acquire();
    u64 gen = snap ? snap->generation : 0;
    lc_lock();
    if (g_lc_pending_gen == want) g_lc_pending_gen = 0;
    if (want != gen) {
        lc_unlock();
        if (snap) fs_index_api()->release(snap);
        return;
    }
    g_lc_running_gen = gen;
    lc_unlock();

    u32 count = snap->node_count;
    if (count > TM_INDEX_MAX_NODES) count = TM_INDEX_MAX_NODES;
    for (u32 i = 0; i < count; ++i) {
        MemoryZeroStruct(&g_lens_work[i]);
        g_lens_work[i].repeat_peer = TM_LENS_REPEAT_PEER_NONE;
    }
    MemoryZeroStruct(&g_lens_sum_work);
    u32 cap_files = count < (u32)TM_LINE_MAX_FILES ? count : (u32)TM_LINE_MAX_FILES;
    LensCoupling coupling;
    i32 coupling_ready = lc_build_coupling(snap, count, &coupling, cap_files);
    u64 budget = TM_LINE_TOTAL_BYTES;
    u32 files = 0;
    i32 aborted = 0;
    /* Source-like files are measured first so code-line folder rules stay
     * accurate even in very large trees; the second pass covers other text. */
    for (i32 pass = 0; pass < 2 && !aborted; ++pass) {
        for (u32 i = 1; i < count; ++i) {
            if ((i & 31u) == 0u) {
                if (__atomic_load_n(&g_lc_cancel, __ATOMIC_RELAXED)) {
                    aborted = 1;
                    break;
                }
                if (fs_index_api()->generation() != gen) {
                    aborted = 1;
                    break;
                }
            }
            const FileIndexNode *node = &snap->nodes[i];
            if (node->flags & (TM_NODE_DIR | TM_NODE_SYMLINK)) continue;
            char name[256];
            u32 nlen = node->name_len < sizeof(name) - 1 ? node->name_len : (u32)sizeof(name) - 1;
            if (node->name_off + nlen <= snap->names_used) {
                MemoryCopy(name, snap->names + node->name_off, nlen);
            }
            name[nlen] = '\0';
            i32 source_like = lc_classify_lang(name) != 0;
            if ((pass == 0) != (source_like != 0)) continue;
            if (files >= (u32)TM_LINE_MAX_FILES || budget == 0) continue;
            files++;
            char rel[TM_INDEX_PATH_MAX];
            if (!fs_index_node_path(snap, i, rel, sizeof(rel))) continue;
            u64 file_size = node->bytes;
            if (file_size == 0) {
                g_lens_work[i].lint_checked = style_lint_classify_path(rel);
                continue;
            }
            u64 read_cap = file_size < (u64)TM_LENS_SCAN_CAP ? file_size : (u64)TM_LENS_SCAN_CAP;
            u64 probe_len = read_cap < 4096u ? read_cap : 4096u;
            if (probe_len > budget) continue;
            char full[OS_PATH_MAX];
            usize rlen = (usize)cstr_len(snap->root);
            if (rlen > 0 && snap->root[rlen - 1] == '/') cstr_fmt(full, sizeof(full), "%s%s", snap->root, rel);
            else cstr_fmt(full, sizeof(full), "%s/%s", snap->root, rel);
            usize got = 0;
            if (!os_file_read_prefix(full, g_lc_scan_buf, (usize)probe_len, &got, NULL) || got == 0) continue;
            budget -= got;
            i32 is_binary = 0;
            for (usize p = 0; p < got; ++p) {
                if (g_lc_scan_buf[p] == 0) {
                    is_binary = 1;
                    break;
                }
            }
            if (is_binary) {
                g_lens_work[i].binary = 1;
                continue;
            }
            if (read_cap > got && budget > 0) {
                u64 rest = read_cap - got;
                if (rest > budget) rest = budget;
                usize got_rest = 0;
                if (os_file_read_range(full, (u64)got, g_lc_scan_buf + got, (usize)rest, &got_rest) &&
                    got_rest > 0) {
                    got += got_rest;
                    budget -= got_rest;
                }
            }
            u64 imports[LC_IMPORTS_MAX];
            u8 import_count = 0;
            lc_measure_buffer(g_lc_scan_buf, got, rel, name, &g_lens_work[i], imports, &import_count);
            if (coupling_ready && import_count > 0) {
                u32 resolved[LC_IMPORTS_MAX];
                u32 resolved_count = 0;
                for (u8 imp = 0; imp < import_count; ++imp) {
                    i32 target = lc_coupling_lookup(&coupling, snap, imports[imp], (i32)i);
                    if (target <= 0 || target >= (i32)count) continue;
                    i32 duplicate = 0;
                    for (u32 r = 0; r < resolved_count; ++r) {
                        if (resolved[r] == (u32)target) {
                            duplicate = 1;
                            break;
                        }
                    }
                    if (duplicate) continue;
                    if (resolved_count < LC_IMPORTS_MAX) resolved[resolved_count++] = (u32)target;
                    g_lens_work[i].fan_out = lc_sat_add_u16(g_lens_work[i].fan_out, 1);
                    g_lens_work[(u32)target].fan_in =
                        lc_sat_add_u16(g_lens_work[(u32)target].fan_in, 1);
                }
            }
        }
    }
    if (coupling_ready) {
        os_mem_free(coupling.buckets);
        os_mem_free(coupling.chains);
    }
    if (!aborted && __atomic_load_n(&g_lc_cancel, __ATOMIC_RELAXED) == 0 &&
        fs_index_api()->generation() == gen) {
        lc_load_repetition(snap, count);
    }

    for (u32 i = 1; i < count; ++i) {
        const FileIndexNode *n = &snap->nodes[i];
        if (n->flags & TM_NODE_DIR) continue;
        if (g_lens_work[i].fan_in > g_lens_sum_work.max_fan_in)
            g_lens_sum_work.max_fan_in = g_lens_work[i].fan_in;
        if (g_lens_work[i].fan_out > g_lens_sum_work.max_fan_out)
            g_lens_sum_work.max_fan_out = g_lens_work[i].fan_out;
        if (g_lens_work[i].lint_total > g_lens_sum_work.lint_max_file)
            g_lens_sum_work.lint_max_file = g_lens_work[i].lint_total;
    }
    for (u32 i = 0; i < count; ++i) {
        if (snap->nodes[i].flags & TM_NODE_DIR) {
            g_lens_work[i].lint_total = 0;
            g_lens_work[i].lint_checked = 0;
            g_lens_work[i].fan_in = 0;
            g_lens_work[i].fan_out = 0;
            g_lens_work[i].repeat_kind = 0;
            g_lens_work[i].repeat_total = 0;
            g_lens_work[i].repeat_tokens = 0;
        }
    }
    for (u32 i = count; i > 1; --i) {
        u32 idx = i - 1;
        u32 parent = snap->nodes[idx].parent;
        if (parent == 0xffffffffu || parent >= count) continue;
        TmLensNode *p = &g_lens_work[parent];
        const TmLensNode *c = &g_lens_work[idx];
        p->repeat_total = lc_sat_u32(p->repeat_total, c->repeat_total);
        p->repeat_tokens = lc_sat_u32(p->repeat_tokens, c->repeat_tokens);
        p->lines = lc_sat_u32(p->lines, c->lines);
        p->code_lines = lc_sat_u32(p->code_lines, c->code_lines);
        if (c->repeat_kind > p->repeat_kind) p->repeat_kind = c->repeat_kind;
        p->fan_in = lc_sat_add_u16(p->fan_in, c->fan_in);
        p->fan_out = lc_sat_add_u16(p->fan_out, c->fan_out);
        if (c->lint_checked == PROJECT_LINT_STATUS_CHECKED ||
            c->lint_checked == PROJECT_LINT_STATUS_OS_LAYER ||
            c->lint_checked == PROJECT_LINT_STATUS_BASE_EXEMPT ||
            c->lint_checked == PROJECT_LINT_STATUS_OS_TEST) {
            p->lint_checked = PROJECT_LINT_STATUS_CHECKED;
        } else if (c->lint_checked == PROJECT_LINT_STATUS_EXCLUDED &&
                   p->lint_checked == PROJECT_LINT_STATUS_UNCHECKED) {
            p->lint_checked = PROJECT_LINT_STATUS_EXCLUDED;
        }
        p->lint_total = lc_sat_add_u16(p->lint_total, c->lint_total);
    }
    fs_index_api()->release(snap);

    lc_lock();
    if (g_lc_running_gen == gen) g_lc_running_gen = 0;
    if (g_lc_pending_gen == want) g_lc_pending_gen = 0;
    if (!aborted && !__atomic_load_n(&g_lc_cancel, __ATOMIC_RELAXED) &&
        fs_index_api()->generation() == gen) {
        MemoryCopy(g_lens_pub, g_lens_work, (usize)count * sizeof(TmLensNode));
        g_lens_sum_pub = g_lens_sum_work;
        g_lc_pub_gen = gen;
        g_lc_pub_count = count;
        g_lc_rev++;
    }
    lc_unlock();
}

static void lc_request(void) {
    if (!g_lc_ready || !g_lc_worker) return;
    /* Keep the coalescing worker's pending slot in sync with pending_gen. */
    lc_lock();
    u64 gen = fs_index_api()->generation();
    if (gen && gen != g_lc_running_gen && gen != g_lc_pub_gen && gen != g_lc_pending_gen) {
        LcReq req = { .generation = gen };
        g_lc_pending_gen = gen;
        os_worker_submit(g_lc_worker, &req);
    }
    lc_unlock();
}

static u64 lc_revision(void) {
    u64 rev = 0;
    lc_lock();
    rev = g_lc_rev;
    lc_unlock();
    return rev;
}

static i32 lc_running(void) {
    i32 run = 0;
    lc_lock();
    run = (g_lc_running_gen != 0 || g_lc_pending_gen != 0) ? 1 : 0;
    lc_unlock();
    return run;
}

/* Node indices belong to a single snapshot, including during a rescan. */
static i32 lc_current_locked(void) {
    return g_lc_pub_gen != 0 && g_lc_pub_gen == fs_index_api()->generation();
}

static i32 lc_copy(u32 *out, u32 cap, u64 *out_generation, u32 *out_count, i32 *out_running) {
    i32 ok = 0;
    u64 gen = 0;
    u32 count = 0;
    i32 run = 0;
    lc_lock();
    run = (g_lc_running_gen != 0 || g_lc_pending_gen != 0) ? 1 : 0;
    if (lc_current_locked()) {
        gen = g_lc_pub_gen;
        count = g_lc_pub_count;
        if (out && cap > 0) {
            u32 n = count < cap ? count : cap;
            for (u32 i = 0; i < n; ++i) out[i] = g_lens_pub[i].lines;
        }
        g_lc_seen_rev = g_lc_rev;
        ok = 1;
    }
    lc_unlock();
    if (out_generation) *out_generation = gen;
    if (out_count) *out_count = count;
    if (out_running) *out_running = run;
    return ok;
}

static i32 lc_copy_lens(TmLensNode *out, u32 cap, TmLensSummary *out_summary,
                        u64 *out_generation, i32 *out_running) {
    i32 ok = 0;
    u64 gen = 0;
    i32 run = 0;
    lc_lock();
    run = (g_lc_running_gen != 0 || g_lc_pending_gen != 0) ? 1 : 0;
    if (lc_current_locked()) {
        gen = g_lc_pub_gen;
        if (out && cap > 0) {
            u32 n = g_lc_pub_count < cap ? g_lc_pub_count : cap;
            MemoryCopy(out, g_lens_pub, (usize)n * sizeof(TmLensNode));
        }
        if (out_summary) *out_summary = g_lens_sum_pub;
        g_lc_seen_rev = g_lc_rev;
        ok = 1;
    }
    lc_unlock();
    if (out_generation) *out_generation = gen;
    if (out_running) *out_running = run;
    return ok;
}

static i32 lc_get_lens(u32 node, TmLensNode *out) {
    if (!out) return 0;
    i32 ok = 0;
    lc_lock();
    if (lc_current_locked() && node < g_lc_pub_count) {
        *out = g_lens_pub[node];
        ok = 1;
    }
    lc_unlock();
    return ok;
}

static i32 lc_needs_redraw(void) {
    i32 dirty = 0;
    lc_lock();
    if ((g_lc_rev != g_lc_seen_rev && lc_current_locked()) || g_lc_running_gen != 0 || g_lc_pending_gen != 0) dirty = 1;
    lc_unlock();
    return dirty;
}

static LineCountAPI g_line_count_api = {
    .api_version = 1u,
    .struct_size = (u32)sizeof(LineCountAPI),
    .request = lc_request,
    .revision = lc_revision,
    .copy = lc_copy,
    .copy_lens = lc_copy_lens,
    .get_lens = lc_get_lens,
    .running = lc_running,
};

const LineCountAPI *line_count_api(void) {
    return &g_line_count_api;
}

i32 line_count_needs_redraw(void) {
    return g_lc_ready ? lc_needs_redraw() : 0;
}

void line_count_init(void) {
    if (g_lc_ready) return;
    MemoryZero(g_lens_work, sizeof(g_lens_work));
    MemoryZero(g_lens_pub, sizeof(g_lens_pub));
    MemoryZeroStruct(&g_lens_sum_work);
    MemoryZeroStruct(&g_lens_sum_pub);
    g_lc_mu = os_mutex_create();
    g_lc_pub_gen = 0;
    g_lc_pub_count = 0;
    g_lc_rev = 0;
    g_lc_seen_rev = 0;
    g_lc_running_gen = 0;
    g_lc_pending_gen = 0;
    __atomic_store_n(&g_lc_cancel, 0, __ATOMIC_RELAXED);
    g_lc_worker = os_worker_create("TreemapLines", sizeof(LcReq), lc_job, NULL);
    g_lc_ready = 1;
}

void line_count_shutdown(void) {
    if (!g_lc_ready) return;
    g_lc_ready = 0;
    __atomic_store_n(&g_lc_cancel, 1, __ATOMIC_RELAXED);
    if (g_lc_worker) {
        os_worker_destroy(g_lc_worker);
        g_lc_worker = NULL;
    }
    if (g_lc_mu) {
        os_mutex_destroy(g_lc_mu);
        g_lc_mu = NULL;
    }
    g_lc_pub_gen = 0;
    g_lc_pub_count = 0;
    g_lc_running_gen = 0;
    g_lc_pending_gen = 0;
}
