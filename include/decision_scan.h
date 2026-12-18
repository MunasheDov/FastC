#ifndef FASTC_DECISION_SCAN_H
#define FASTC_DECISION_SCAN_H

/*
 * Shared pure, zero-libc architectural decision scanner core.
 *
 * Included by both Host (`host/decisions.c`) and the hot-reloadable
 * `apps/managerc/plugins/decision_scanner/app.c` plugin so heuristic rules,
 * fingerprints, and ranking stay in lockstep with zero duplication.
 *
 * Caller provides all working buffers (`DecisionCollector`, `VendorDepSummary[]`)
 * and an optional disk-lookup callback for vendor README descriptions.
 */

#include "base.h"
#include "project_view.h"

enum {
    DECISION_COLLECT_MAX       = 256,
    DECISION_HUNK_REMOVED_MAX  = 64,
    DECISION_VENDOR_DEPS_MAX   = 32,
    DECISION_MANIFEST_DEPS_MAX = 32,
};

typedef struct {
    char     identifier[64];
    char     value[64];
    unsigned line;
} DecisionRemovedConstant;

typedef struct {
    char     path[128];
    unsigned first_line;
    int      added_lines;
    int      removed_lines;
    int      structural_changes;
    char     sample[120];
} DecisionSchemaSummary;

typedef struct {
    char     path[128];
    unsigned first_line;
    int      count;
    char     first_name[64];
    char     first_value[64];
    char     first_line_text[160];
    char     summary[160];
} DecisionAddedCapSummary;

typedef struct {
    ProjectDecision items[DECISION_COLLECT_MAX];
    int             count;
    int             total_found;
} DecisionCollector;

typedef struct {
    char     dep_root[128];
    char     first_path[128];
    int      added_files;
    int      removed_files;
    unsigned added_lines;
    unsigned removed_lines;
    u64      added_bytes;
    u64      removed_bytes;
    int      has_readme_desc;
    char     description[160];
} DecisionVendorDepSummary;

typedef struct {
    char     token[64];
    unsigned line;
} DecisionManifestDepToken;

typedef void (*DecisionVendorDescFn)(void *ctx, const char *dep_root, char out[160]);

internal u64 dscan_hash_64(const char *text, usize length) {
    u64 hash = hash64_bytes(text, (isize)length);
    return hash ? hash : 1ULL;
}

internal u64 dscan_fingerprint(unsigned char category, const char *path, const char *key) {
    char combined[320];
    usize written = cstr_fmt(combined, sizeof combined, "%u|%s|%s",
                             (unsigned)category,
                             path ? path : "",
                             key ? key : "");
    if (written >= sizeof combined) written = sizeof combined - 1;
    return dscan_hash_64(combined, written);
}

internal int dscan_is_id_start(char character) {
    return (character >= 'A' && character <= 'Z') ||
           (character >= 'a' && character <= 'z') ||
           character == '_';
}

internal int dscan_is_id_char(char character) {
    return dscan_is_id_start(character) || (character >= '0' && character <= '9');
}

internal int dscan_starts_with_ci(const char *text, usize length, const char *prefix) {
    usize prefix_length = (usize)cstr_len(prefix);
    if (length < prefix_length) return 0;
    for (usize index = 0; index < prefix_length; ++index) {
        if ((int)ascii_lower((u8)text[index]) != (int)ascii_lower((u8)prefix[index])) return 0;
    }
    return 1;
}

internal int dscan_contains_ci(const char *haystack, usize haystack_length, const char *needle) {
    usize needle_length = (usize)cstr_len(needle);
    if (needle_length == 0 || haystack_length < needle_length) return 0;
    u8 first = ascii_lower((u8)needle[0]);
    usize limit = haystack_length - needle_length;
    for (usize index = 0; index <= limit; ++index) {
        if (ascii_lower((u8)haystack[index]) != first) continue;
        usize match = 1;
        while (match < needle_length &&
               ascii_lower((u8)haystack[index + match]) == ascii_lower((u8)needle[match])) {
            match++;
        }
        if (match == needle_length) return 1;
    }
    return 0;
}

internal int dscan_contains_word(const char *haystack, usize haystack_length, const char *word) {
    usize word_length = (usize)cstr_len(word);
    if (word_length == 0 || haystack_length < word_length) return 0;
    char first = word[0];
    usize limit = haystack_length - word_length;
    for (usize index = 0; index <= limit; ++index) {
        if (haystack[index] != first) continue;
        if (index > 0 && dscan_is_id_char(haystack[index - 1])) continue;
        if (index + word_length < haystack_length && dscan_is_id_char(haystack[index + word_length])) continue;
        usize match = 1;
        while (match < word_length && haystack[index + match] == word[match]) match++;
        if (match == word_length) return 1;
    }
    return 0;
}

internal void dscan_trim_copy(const char *source, usize length, char *destination, usize capacity) {
    if (!destination || capacity == 0) return;
    while (length > 0 && (*source == ' ' || *source == '\t' || *source == '\r' || *source == '\n')) {
        source++;
        length--;
    }
    while (length > 0 && (source[length - 1] == ' ' || source[length - 1] == '\t' ||
                          source[length - 1] == '\r' || source[length - 1] == '\n')) {
        length--;
    }
    usize out = 0;
    int last_space = 0;
    for (usize index = 0; index < length && out + 1 < capacity; ++index) {
        u8 byte = (u8)source[index];
        if (byte == '\t' || byte == '\r' || byte == '\n') byte = ' ';
        if (byte < 32 || byte == 127) continue;
        if (byte == ' ') {
            if (last_space) continue;
            last_space = 1;
        } else {
            last_space = 0;
        }
        destination[out++] = (char)byte;
    }
    if (out > 0 && destination[out - 1] == ' ') out--;
    destination[out] = '\0';
}

internal int dscan_path_ends_with(const char *path, const char *suffix) {
    usize path_length = (usize)cstr_len(path);
    usize suffix_length = (usize)cstr_len(suffix);
    return path_length >= suffix_length &&
           cstr_cmp(path + path_length - suffix_length, suffix) == 0;
}

internal int dscan_is_doc_or_data_file(const char *path) {
    if (!path || !*path) return 1;
    if (cstr_starts_with(path, "docs/") || cstr_starts_with(path, "assets/")) return 1;
    if (dscan_path_ends_with(path, ".md") || dscan_path_ends_with(path, ".txt") ||
        dscan_path_ends_with(path, ".json") || dscan_path_ends_with(path, ".svg") ||
        dscan_path_ends_with(path, ".png") || dscan_path_ends_with(path, ".ttf") ||
        dscan_path_ends_with(path, ".meta") || dscan_path_ends_with(path, ".blueprint") ||
        dscan_path_ends_with(path, ".lock")) {
        return 1;
    }
    return 0;
}

internal int dscan_is_test_file(const char *path) {
    if (!path || !*path) return 0;
    if (cstr_starts_with(path, "tests/") || cstr_find(path, "/tests/") != NULL) return 1;
    if (cstr_find(path, "_test.") != NULL || cstr_find(path, "test_") != NULL) return 1;
    return 0;
}

internal int dscan_is_schema_or_public_file(const char *path) {
    if (!path || !*path) return 0;
    if (cstr_starts_with(path, "include/") && dscan_path_ends_with(path, ".h")) return 1;
    if (dscan_path_ends_with(path, "app_state.h") || dscan_path_ends_with(path, "guest_ipc.h") ||
        dscan_path_ends_with(path, "plugin_api.h") || dscan_path_ends_with(path, "project_view.h")) {
        return 1;
    }
    return 0;
}

internal int dscan_is_structural_schema_line(const char *code, usize length) {
    if (length == 0) return 0;
    usize pos = 0;
    while (pos < length && (code[pos] == ' ' || code[pos] == '\t')) pos++;
    if (pos >= length) return 0;
    if (code[pos] == '#') return 0;
    if (code[pos] == '{' || code[pos] == '}' || code[pos] == ';') return 0;
    if (dscan_contains_word(code, length, "enum")) return 0;
    if (mem_find_byte(code + pos, '=', length - pos) != NULL &&
        mem_find_byte(code + pos, '(', length - pos) == NULL) {
        return 0;
    }
    if (dscan_contains_word(code, length, "typedef") && mem_find_byte(code + pos, ';', length - pos) == NULL) {
        return 0;
    }
    if (dscan_contains_word(code, length, "struct") && mem_find_byte(code + pos, ';', length - pos) == NULL) {
        return 0;
    }
    if (mem_find_byte(code + pos, ';', length - pos) != NULL) {
        return 1;
    }
    return 0;
}

internal int dscan_is_internal_scratch_cap(const char *name) {
    static const char *const ignored[] = {
        "BUFFER_BYTES", "SCRATCH", "HUNK_", "_TMP_", "NOTE_MAX",
        "PATH_MAX", "NAME_MAX", "LINE_MAX", "CMD_TIMEOUT", "LOG_MAX",
        "NOTES_MAX", "COLLECT_MAX", "FILE_MAX_BYTES",
    };
    usize length = (usize)cstr_len(name);
    for (usize index = 0; index < sizeof(ignored) / sizeof(ignored[0]); ++index) {
        if (dscan_contains_ci(name, length, ignored[index])) return 1;
    }
    return 0;
}

internal int dscan_is_comment_only_line(const char *line, usize length) {
    usize index = 0;
    while (index < length && (line[index] == ' ' || line[index] == '\t')) index++;
    if (index >= length) return 1;
    if (length - index >= 2 && line[index] == '/' &&
        (line[index + 1] == '/' || line[index + 1] == '*')) {
        return 1;
    }
    if (line[index] == '*') return 1;
    if (line[index] == '#') {
        usize after = index + 1;
        while (after < length && (line[after] == ' ' || line[after] == '\t')) after++;
        if (after < length &&
            (dscan_starts_with_ci(line + after, length - after, "define") ||
             dscan_starts_with_ci(line + after, length - after, "include") ||
             dscan_starts_with_ci(line + after, length - after, "pragma") ||
             dscan_starts_with_ci(line + after, length - after, "if") ||
             dscan_starts_with_ci(line + after, length - after, "elif") ||
             dscan_starts_with_ci(line + after, length - after, "else") ||
             dscan_starts_with_ci(line + after, length - after, "endif") ||
             dscan_starts_with_ci(line + after, length - after, "undef"))) {
            return 0;
        }
        return 1;
    }
    return 0;
}

internal int dscan_has_cap_keyword(const char *identifier) {
    usize length = (usize)cstr_len(identifier);
    if (length < 3) return 0;
    static const char *const keywords[] = {
        "MAX", "CAPACITY", "LIMIT", "TIMEOUT", "BUDGET", "POOL", "SLOTS",
        "DEPTH", "INTERVAL", "DWELL", "QUEUE", "RING", "BYTES", "BUFFER",
        "CHUNK", "WINDOW", "BATCH", "THRESHOLD", "PAGE",
    };
    for (usize index = 0; index < sizeof(keywords) / sizeof(keywords[0]); ++index) {
        if (dscan_contains_ci(identifier, length, keywords[index])) return 1;
    }
    if (length >= 4 && dscan_starts_with_ci(identifier + length - 4, 4, "_CAP")) return 1;
    if (dscan_contains_ci(identifier, length, "_CAP_")) return 1;
    return 0;
}

internal int dscan_has_digit(const char *text, usize length) {
    for (usize index = 0; index < length; ++index) {
        if (text[index] >= '0' && text[index] <= '9') return 1;
    }
    return 0;
}

internal int dscan_is_constant_identifier(const char *name) {
    if (!name || !name[0]) return 0;
    return name[0] >= 'A' && name[0] <= 'Z';
}

internal int dscan_is_pure_numeric_expr(const char *text, usize length) {
    int saw_digit = 0;
    for (usize index = 0; index < length; ++index) {
        u8 byte = (u8)text[index];
        if (byte >= '0' && byte <= '9') {
            saw_digit = 1;
            continue;
        }
        if (byte == ' ' || byte == '\t' || byte == '+' || byte == '-' ||
            byte == '*' || byte == '/' || byte == '(' || byte == ')' ||
            byte == '<' || byte == '>' || byte == '|' || byte == '&' ||
            byte == '.' || byte == '_') {
            continue;
        }
        if ((byte >= 'A' && byte <= 'Z') ||
            byte == 'u' || byte == 'l' || byte == 'f' || byte == 'x' ||
            (byte >= 'a' && byte <= 'f')) {
            if (byte >= 'a' && byte <= 'z' && index > 0 &&
                !(text[index - 1] >= '0' && text[index - 1] <= '9') &&
                text[index - 1] != 'x' && text[index - 1] != 'X' &&
                !(text[index - 1] >= 'a' && text[index - 1] <= 'f') &&
                !(text[index - 1] >= 'A' && text[index - 1] <= 'F')) {
                return 0;
            }
            if (byte >= 'A' && byte <= 'Z' && index + 1 < length && text[index + 1] >= 'a' && text[index + 1] <= 'z') {
                return 0;
            }
            continue;
        }
        return 0;
    }
    return saw_digit;
}

internal int dscan_is_trivial_zero_or_one(const char *value) {
    return cstr_cmp(value, "0") == 0 || cstr_cmp(value, "0.0") == 0 ||
           cstr_cmp(value, "0.0f") == 0 || cstr_cmp(value, "0u") == 0 ||
           cstr_cmp(value, "1") == 0 || cstr_cmp(value, "1.0f") == 0 ||
           cstr_cmp(value, "-1") == 0;
}

internal int dscan_extract_cap_constant(const char *line, usize length,
                                        char out_name[64], char out_value[64]) {
    usize pos = 0;
    while (pos < length && (line[pos] == ' ' || line[pos] == '\t')) pos++;
    if (pos >= length) return 0;

    if (line[pos] == '#') {
        pos++;
        while (pos < length && (line[pos] == ' ' || line[pos] == '\t')) pos++;
        if (length - pos < 7 || !MemoryMatch(line + pos, "define", 6) ||
            (line[pos + 6] != ' ' && line[pos + 6] != '\t')) {
            return 0;
        }
        pos += 6;
        while (pos < length && (line[pos] == ' ' || line[pos] == '\t')) pos++;
        usize name_start = pos;
        if (pos >= length || !dscan_is_id_start(line[pos])) return 0;
        while (pos < length && dscan_is_id_char(line[pos])) pos++;
        usize name_length = pos - name_start;
        if (name_length < 3 || name_length >= 64) return 0;
        if (pos < length && line[pos] == '(') return 0;
        while (pos < length && (line[pos] == ' ' || line[pos] == '\t')) pos++;
        if (pos >= length) return 0;

        char name_buffer[64];
        MemoryCopy(name_buffer, line + name_start, name_length);
        name_buffer[name_length] = '\0';
        if (!dscan_has_cap_keyword(name_buffer)) return 0;

        usize value_end = length;
        for (usize scan = pos; scan + 1 < value_end; ++scan) {
            if (line[scan] == '/' && (line[scan + 1] == '/' || line[scan + 1] == '*')) {
                value_end = scan;
                break;
            }
        }
        if (!dscan_has_digit(line + pos, value_end - pos)) return 0;
        MemoryCopy(out_name, name_buffer, name_length + 1);
        dscan_trim_copy(line + pos, value_end - pos, out_value, 64);
        return out_value[0] != '\0';
    }

    const char *equals = NULL;
    for (usize scan = pos; scan < length; ++scan) {
        if (line[scan] == '/' && scan + 1 < length &&
            (line[scan + 1] == '/' || line[scan + 1] == '*')) {
            break;
        }
        if (line[scan] == '=') {
            if ((scan > pos && (line[scan - 1] == '!' || line[scan - 1] == '<' ||
                                line[scan - 1] == '>' || line[scan - 1] == '=')) ||
                (scan + 1 < length && line[scan + 1] == '=')) {
                continue;
            }
            equals = line + scan;
            break;
        }
    }
    if (!equals) return 0;

    usize lhs_end = (usize)(equals - line);
    while (lhs_end > pos && (line[lhs_end - 1] == ' ' || line[lhs_end - 1] == '\t')) lhs_end--;
    usize name_end = lhs_end;
    while (lhs_end > pos && dscan_is_id_char(line[lhs_end - 1])) lhs_end--;
    usize name_length = name_end - lhs_end;
    if (name_length < 3 || name_length >= 64) return 0;
    if (lhs_end > pos && (line[lhs_end - 1] == '.' || line[lhs_end - 1] == '>')) return 0;

    usize value_start = (usize)(equals - line) + 1;
    usize value_end = length;
    for (usize scan = value_start; scan < value_end; ++scan) {
        if (line[scan] == ';' || line[scan] == ',' || line[scan] == '}' ||
            (line[scan] == '/' && scan + 1 < value_end &&
             (line[scan + 1] == '/' || line[scan + 1] == '*'))) {
            value_end = scan;
            break;
        }
    }
    if (value_end <= value_start || !dscan_is_pure_numeric_expr(line + value_start, value_end - value_start)) return 0;

    char name_buffer[64];
    MemoryCopy(name_buffer, line + lhs_end, name_length);
    name_buffer[name_length] = '\0';
    int declared_const = dscan_is_constant_identifier(name_buffer);
    if (!declared_const) {
        if (lhs_end <= pos) return 0;
        declared_const = dscan_contains_word(line + pos, lhs_end - pos, "const") ||
                         dscan_contains_word(line + pos, lhs_end - pos, "constexpr") ||
                         dscan_contains_word(line + pos, lhs_end - pos, "readonly") ||
                         dscan_contains_word(line + pos, lhs_end - pos, "enum");
        if (!declared_const) return 0;
    }
    if (!dscan_has_cap_keyword(name_buffer)) return 0;
    MemoryCopy(out_name, name_buffer, name_length + 1);
    dscan_trim_copy(line + value_start, value_end - value_start, out_value, 64);
    return out_value[0] != '\0';
}

internal void dscan_collector_add(DecisionCollector *collector,
                                  unsigned char category, unsigned char severity,
                                  const char *path, unsigned line,
                                  const char *key, const char *title, const char *detail) {
    if (!collector || !title || !*title) return;
    u64 fingerprint = dscan_fingerprint(category, path, key ? key : title);

    for (int index = 0; index < collector->count; ++index) {
        if (collector->items[index].fingerprint == fingerprint) {
            if (severity > collector->items[index].severity) {
                collector->items[index].severity = severity;
            }
            return;
        }
    }

    collector->total_found++;
    if (collector->count >= DECISION_COLLECT_MAX) return;

    ProjectDecision *item = &collector->items[collector->count++];
    MemoryZero(item, sizeof *item);
    item->fingerprint = fingerprint;
    item->line = line;
    item->category = category;
    item->severity = severity;
    item->status = PROJECT_DECISION_PENDING;
    cstr_fmt(item->path, sizeof item->path, "%s", path ? path : "");
    cstr_fmt(item->title, sizeof item->title, "%s", title);
    cstr_fmt(item->detail, sizeof item->detail, "%s", detail ? detail : "");
}

internal int dscan_parse_hunk_new_line(const char *line, usize length, unsigned *out_line) {
    const char *plus = (const char *)mem_find_byte(line, '+', length);
    if (!plus) return 0;
    usize offset = (usize)(plus - line) + 1;
    if (offset >= length || !(line[offset] >= '0' && line[offset] <= '9')) return 0;
    unsigned value = 0;
    while (offset < length && ascii_is_digit((u8)line[offset])) {
        if (value < 100000000u) value = value * 10u + (unsigned)(line[offset] - '0');
        offset++;
    }
    *out_line = value;
    return 1;
}

internal int dscan_is_assertion_line(const char *line, usize length) {
    if (dscan_is_comment_only_line(line, length)) return 0;
    return dscan_contains_word(line, length, "assert") ||
           dscan_contains_ci(line, length, "assertEqual") ||
           dscan_contains_ci(line, length, "assertTrue") ||
           dscan_contains_ci(line, length, "assertFalse") ||
           dscan_contains_ci(line, length, "assertIn") ||
           dscan_contains_ci(line, length, "assertNot") ||
           dscan_contains_word(line, length, "CHECK") ||
           dscan_contains_word(line, length, "TEST_CHECK") ||
           dscan_contains_ci(line, length, "EXPECT_");
}

internal int dscan_has_capacity_overflow_guard(const char *line, usize length) {
    if (length < 10) return 0;
    if (mem_find_byte(line, '>', length) == NULL && mem_find_byte(line, '<', length) == NULL) return 0;
    s8 s = s8_from_parts(line, (isize)length);
    if (s8_find(s, s8_lit("_MAX")) < 0 &&
        s8_find(s, s8_lit("_LIMIT")) < 0 &&
        s8_find(s, s8_lit("MAX_")) < 0) {
        return 0;
    }
    int has_drop = dscan_contains_word(line, length, "return") ||
                   dscan_contains_word(line, length, "break") ||
                   dscan_contains_word(line, length, "continue");
    if (!has_drop) return 0;
    if (dscan_contains_ci(line, length, "snprintf") ||
        dscan_contains_ci(line, length, "PATH_MAX") ||
        dscan_contains_word(line, length, "sizeof") ||
        dscan_contains_word(line, length, "capacity") ||
        dscan_contains_ci(line, length, "_cap") ||
        dscan_contains_ci(line, length, "buffer") ||
        dscan_contains_ci(line, length, "buf")) {
        return 0;
    }
    if (dscan_contains_ci(line, length, "return -1") ||
        dscan_contains_ci(line, length, "return 0") ||
        dscan_contains_ci(line, length, "return NULL") ||
        dscan_contains_ci(line, length, "fail(") ||
        dscan_contains_ci(line, length, "fprintf") ||
        dscan_contains_ci(line, length, "ERR ")) {
        return 0;
    }
    return 1;
}

#define DSCAN_BIT(ch) (1ULL << ((u8)(ch) & 63u))

internal void dscan_strip_string_literals(const char *source, usize length,
                                          char *destination, usize capacity,
                                          u64 *out_raw_mask, u64 *out_code_mask) {
    if (!destination || capacity == 0) return;
    u64 raw_mask = 0;
    u64 code_mask = 0;
    usize out = 0;
    int in_quote = 0;
    int escaped = 0;
    for (usize index = 0; index < length && out + 1 < capacity; ++index) {
        char character = source[index];
        u64 bit = DSCAN_BIT(character);
        raw_mask |= bit;
        if (in_quote) {
            if (escaped) {
                escaped = 0;
            } else if (character == '\\') {
                escaped = 1;
            } else if (character == in_quote) {
                in_quote = 0;
                destination[out++] = ' ';
            }
            continue;
        }
        if (character == '"' || character == '\'') {
            in_quote = character;
            destination[out++] = ' ';
            continue;
        }
        code_mask |= bit;
        destination[out++] = character;
    }
    destination[out] = '\0';
    if (out_raw_mask) *out_raw_mask = raw_mask;
    if (out_code_mask) *out_code_mask = code_mask;
}

internal int dscan_detect_footprint(const char *raw_line, usize raw_length,
                                    const char *code_line, usize code_length,
                                    u64 raw_mask, u64 code_mask,
                                    char out_key[48], char out_label[80]) {
    struct FootprintPattern {
        const char *needle;
        isize       needle_len;
        u64         need_mask;
        int         whole_word;
        int         match_in_strings;
        const char *key;
        const char *label;
    };
    static const struct FootprintPattern patterns[] = {
        { "execvp",              6,  DSCAN_BIT('x') | DSCAN_BIT('v'), 1, 0, "execvp",           "Subprocess execution via execvp()" },
        { "popen",               5,  DSCAN_BIT('p') | DSCAN_BIT('o'), 1, 0, "popen",            "Shell subprocess via popen()" },
        { "system(",             7,  DSCAN_BIT('y') | DSCAN_BIT('('), 0, 0, "system",           "Shell execution via system()" },
        { "getenv(",             7,  DSCAN_BIT('v') | DSCAN_BIT('('), 0, 0, "getenv",           "Environment variable dependency via getenv()" },
        { "XDG_STATE_HOME",      14, DSCAN_BIT('X') | DSCAN_BIT('H'), 0, 1, "xdg_state",        "Persistent state file under XDG_STATE_HOME" },
        { "XDG_CONFIG_HOME",     15, DSCAN_BIT('X') | DSCAN_BIT('G'), 0, 1, "xdg_config",       "User config file under XDG_CONFIG_HOME" },
        { "/tmp/",               5,  DSCAN_BIT('/') | DSCAN_BIT('m'), 0, 1, "tmp_path",         "Temporary path under /tmp/" },
        { ".managerc_",          10, DSCAN_BIT('.') | DSCAN_BIT('g'), 0, 1, "managerc_dotfile", "Project-local .managerc_* file" },
        { "plugins.conf",        12, DSCAN_BIT('.') | DSCAN_BIT('g'), 0, 1, "plugins_conf",     "Plugin manifest file (plugins.conf)" },
        { "mkstemp(",            8,  DSCAN_BIT('k') | DSCAN_BIT('('), 0, 0, "mkstemp",          "Atomic disk file write via mkstemp()" },
        { "MOUSE_BUTTON_RIGHT",  18, DSCAN_BIT('M') | DSCAN_BIT('G'), 0, 0, "mouse_right",      "Right-click behavior added" },
        { "MOUSE_BUTTON_MIDDLE", 19, DSCAN_BIT('M') | DSCAN_BIT('D'), 0, 0, "mouse_middle",     "Middle-click behavior added" },
        { "app_set_clipboard",   17, DSCAN_BIT('b') | DSCAN_BIT('_'), 1, 0, "clipboard",        "Clipboard write added" },
        { "PlayerPrefs.",        12, DSCAN_BIT('P') | DSCAN_BIT('.'), 0, 0, "player_prefs",     "Persistent PlayerPrefs setting access" },
        { "File.Write",          10, DSCAN_BIT('W') | DSCAN_BIT('.'), 0, 0, "file_write",       "Disk file write via File.Write*" },
        { "persistentDataPath",  18, DSCAN_BIT('D') | DSCAN_BIT('P'), 0, 0, "persistent_data",  "Persistent data directory access" },
        { "UnityWebRequest",     15, DSCAN_BIT('U') | DSCAN_BIT('Q'), 0, 0, "web_request",      "Network request via UnityWebRequest" },
        { "HttpClient",          10, DSCAN_BIT('H') | DSCAN_BIT('C'), 1, 0, "http_client",      "Network request via HttpClient" },
    };
    int has_quote = (raw_mask & DSCAN_BIT('"')) != 0;
    int ui_checked = -1;
    for (usize index = 0; index < sizeof(patterns) / sizeof(patterns[0]); ++index) {
        const struct FootprintPattern *pat = &patterns[index];
        if (pat->match_in_strings && !has_quote) continue;
        u64 mask = pat->match_in_strings ? raw_mask : code_mask;
        if ((mask & pat->need_mask) != pat->need_mask) continue;
        const char *haystack = pat->match_in_strings ? raw_line : code_line;
        usize haystack_length = pat->match_in_strings ? raw_length : code_length;
        if ((isize)haystack_length < pat->needle_len) continue;
        int matched = pat->whole_word
                    ? dscan_contains_word(haystack, haystack_length, pat->needle)
                    : (s8_find(s8_from_parts(haystack, (isize)haystack_length),
                               s8_from_parts(pat->needle, pat->needle_len)) >= 0);
        if (!matched) continue;
        if (pat->match_in_strings) {
            if (ui_checked < 0) {
                int looks_like_table_row = (raw_length >= 3 && raw_line[0] == '{' &&
                                            (raw_line[1] == '"' || (raw_line[1] == ' ' && raw_line[2] == '"')));
                int looks_like_ui_string = (raw_length >= 1 && raw_line[0] == '"') ||
                                           dscan_contains_ci(code_line, code_length, "tooltip") ||
                                           dscan_contains_ci(code_line, code_length, "fprintf(") ||
                                           dscan_contains_ci(code_line, code_length, "printf(") ||
                                           dscan_contains_ci(code_line, code_length, "msg =") ||
                                           dscan_contains_ci(code_line, code_length, "strcpy(next.status");
                ui_checked = (looks_like_table_row || looks_like_ui_string) ? 1 : 0;
            }
            if (ui_checked) continue;
        }
        cstr_fmt(out_key, 48, "%s", pat->key);
        cstr_fmt(out_label, 80, "%s", pat->label);
        return 1;
    }
    return 0;
}

internal void dscan_flush_schema_summary(DecisionCollector *collector, DecisionSchemaSummary *summary) {
    if (!summary || !summary->path[0]) return;
    if (summary->structural_changes <= 0) {
        MemoryZero(summary, sizeof *summary);
        return;
    }
    char title[96];
    cstr_fmt(title, sizeof title, "ABI/state layout changed (+%d / -%d)",
             summary->added_lines, summary->removed_lines);
    dscan_collector_add(collector, PROJECT_DECISION_SCHEMA, PROJECT_DECISION_SEVERITY_HIGH,
                        summary->path, summary->first_line ? summary->first_line : 1u,
                        "schema_file", title,
                        summary->sample[0] ? summary->sample : summary->path);
    MemoryZero(summary, sizeof *summary);
}

internal void dscan_record_added_cap(DecisionAddedCapSummary *summary, const char *path, unsigned line,
                                     const char *name, const char *value, const char *raw_line) {
    if (!summary) return;
    if (summary->count == 0) {
        cstr_fmt(summary->path, sizeof summary->path, "%s", path ? path : "");
        summary->first_line = line;
        cstr_fmt(summary->first_name, sizeof summary->first_name, "%s", name);
        cstr_fmt(summary->first_value, sizeof summary->first_value, "%s", value);
        cstr_fmt(summary->first_line_text, sizeof summary->first_line_text, "%s", raw_line);
        cstr_fmt(summary->summary, sizeof summary->summary, "%s=%s", name, value);
    } else {
        usize used = (usize)cstr_len(summary->summary);
        if (used + 4 < sizeof summary->summary) {
            cstr_fmt(summary->summary + used, sizeof summary->summary - used,
                     ", %s=%s", name, value);
        }
    }
    summary->count++;
}

internal void dscan_flush_added_caps(DecisionCollector *collector, DecisionAddedCapSummary *summary) {
    if (!summary || summary->count <= 0 || !summary->path[0]) return;
    if (summary->count == 1) {
        char title[96];
        cstr_fmt(title, sizeof title, "Hard limit added: %s = %s",
                 summary->first_name, summary->first_value);
        dscan_collector_add(collector, PROJECT_DECISION_CAP, PROJECT_DECISION_SEVERITY_MEDIUM,
                            summary->path, summary->first_line ? summary->first_line : 1u,
                            summary->first_name, title, summary->first_line_text);
    } else {
        char title[96];
        cstr_fmt(title, sizeof title, "%d limits added (%s, ...)",
                 summary->count, summary->first_name);
        dscan_collector_add(collector, PROJECT_DECISION_CAP, PROJECT_DECISION_SEVERITY_MEDIUM,
                            summary->path, summary->first_line ? summary->first_line : 1u,
                            "caps_grouped", title, summary->summary);
    }
    MemoryZero(summary, sizeof *summary);
}

internal void dscan_parse_commit_trailers(const char *messages, usize length, DecisionCollector *collector) {
    if (!messages || length == 0) return;
    static const char *const prefixes[] = {
        "Decision:", "Tradeoff:", "Assumption:", "Alternative:",
    };
    usize pos = 0;
    unsigned index_counter = 0;
    while (pos < length) {
        usize end = pos;
        while (end < length && messages[end] != '\n') end++;
        const char *line = messages + pos;
        usize line_length = end - pos;
        while (line_length > 0 && (*line == ' ' || *line == '\t')) {
            line++;
            line_length--;
        }
        for (usize kind = 0; kind < sizeof(prefixes) / sizeof(prefixes[0]); ++kind) {
            if (!dscan_starts_with_ci(line, line_length, prefixes[kind])) continue;
            usize prefix_length = (usize)cstr_len(prefixes[kind]);
            char body[160];
            dscan_trim_copy(line + prefix_length, line_length - prefix_length, body, sizeof body);
            if (!body[0]) break;
            char title[96];
            cstr_fmt(title, sizeof title, "%s %s", prefixes[kind], body);
            char key[80];
            cstr_fmt(key, sizeof key, "trailer_%s_%s", prefixes[kind], body);
            dscan_collector_add(collector, PROJECT_DECISION_NOTE, PROJECT_DECISION_SEVERITY_MEDIUM,
                                "git-log", ++index_counter, key, title, body);
            break;
        }
        pos = (end < length) ? end + 1 : length;
    }
}

internal void dscan_parse_agent_notes(const char *notes, usize length, DecisionCollector *collector) {
    if (!notes || length == 0) return;
    usize pos = 0;
    unsigned line_number = 0;
    while (pos < length) {
        usize end = pos;
        while (end < length && notes[end] != '\n') end++;
        line_number++;
        char raw[384];
        dscan_trim_copy(notes + pos, end - pos, raw, sizeof raw);
        pos = (end < length) ? end + 1 : length;
        if (!raw[0] || raw[0] == '#') continue;

        char *fields[4] = {0};
        int field_count = 0;
        char *cursor = raw;
        while (cursor && field_count < 4) {
            fields[field_count++] = cursor;
            char *bar = (char *)cstr_find_char(cursor, '|');
            if (!bar) break;
            *bar = '\0';
            cursor = bar + 1;
        }

        unsigned char category = PROJECT_DECISION_NOTE;
        char path[128] = ".managerc_decisions";
        unsigned target_line = line_number;
        char title[96] = "";
        char detail[160] = "";

        int path_field = -1;
        int title_field = -1;
        int detail_field = -1;
        if (field_count >= 3) {
            char first_clean[32];
            dscan_trim_copy(fields[0], (usize)cstr_len(fields[0]), first_clean, sizeof first_clean);
            if (cstr_eq_nocase(first_clean, "cap")) category = PROJECT_DECISION_CAP;
            else if (cstr_eq_nocase(first_clean, "fallback")) category = PROJECT_DECISION_FALLBACK;
            else if (cstr_eq_nocase(first_clean, "footprint")) category = PROJECT_DECISION_FOOTPRINT;
            else if (cstr_eq_nocase(first_clean, "schema")) category = PROJECT_DECISION_SCHEMA;
            else if (cstr_eq_nocase(first_clean, "test")) category = PROJECT_DECISION_TEST;
            else if (cstr_eq_nocase(first_clean, "note") || cstr_eq_nocase(first_clean, "decision")) category = PROJECT_DECISION_NOTE;
            else if (cstr_eq_nocase(first_clean, "dep") || cstr_eq_nocase(first_clean, "lib")) category = PROJECT_DECISION_DEP;
            else {
                path_field = 0;
                title_field = 1;
                detail_field = 2;
            }
            if (path_field < 0) {
                path_field = 1;
                title_field = 2;
                detail_field = field_count >= 4 ? 3 : -1;
            }
        } else if (field_count == 2) {
            title_field = 0;
            detail_field = 1;
        } else {
            title_field = 0;
        }

        if (path_field >= 0 && fields[path_field]) {
            char loc[128];
            dscan_trim_copy(fields[path_field], (usize)cstr_len(fields[path_field]), loc, sizeof loc);
            char *colon = (char *)cstr_find_last_char(loc, ':');
            if (colon && colon[1] >= '0' && colon[1] <= '9') {
                *colon = '\0';
                target_line = (unsigned)cstr_parse_u64_prefix(colon + 1, 10, NULL);
            }
            if (loc[0]) cstr_fmt(path, sizeof path, "%s", loc);
        }
        if (title_field >= 0 && fields[title_field]) {
            dscan_trim_copy(fields[title_field], (usize)cstr_len(fields[title_field]), title, sizeof title);
        }
        if (detail_field >= 0 && fields[detail_field]) {
            dscan_trim_copy(fields[detail_field], (usize)cstr_len(fields[detail_field]), detail, sizeof detail);
        }
        if (!title[0]) continue;
        dscan_collector_add(collector, category, PROJECT_DECISION_SEVERITY_MEDIUM,
                            path, target_line, title, title, detail);
    }
}

internal int dscan_priority_key(const ProjectDecision *item) {
    int status_weight = 0;
    if (item->status == PROJECT_DECISION_PENDING) status_weight = 350;
    else if (item->status == PROJECT_DECISION_REJECTED) status_weight = 260;
    else if (item->status == PROJECT_DECISION_EXPLAIN) status_weight = 230;
    else if (item->status == PROJECT_DECISION_LOCKED) status_weight = 100;
    int category_weight = 0;
    if (item->category == PROJECT_DECISION_DEP) category_weight = 34;
    else if (item->category == PROJECT_DECISION_TEST) category_weight = 30;
    else if (item->category == PROJECT_DECISION_SCHEMA) category_weight = 25;
    else if (item->category == PROJECT_DECISION_NOTE) category_weight = 22;
    else if (item->category == PROJECT_DECISION_CAP) category_weight = 18;
    else if (item->category == PROJECT_DECISION_FALLBACK) category_weight = 14;
    else category_weight = 10;
    return status_weight + (int)item->severity * 40 + category_weight;
}

internal int dscan_comes_before(const ProjectDecision *left, const ProjectDecision *right) {
    int left_priority = dscan_priority_key(left);
    int right_priority = dscan_priority_key(right);
    if (left_priority != right_priority) return left_priority > right_priority;
    int path_order = cstr_cmp(left->path, right->path);
    if (path_order != 0) return path_order < 0;
    if (left->line != right->line) return left->line < right->line;
    return left->fingerprint < right->fingerprint;
}

internal void dscan_sort_decisions(ProjectDecision *items, int count) {
    for (int index = 1; index < count; ++index) {
        ProjectDecision value = items[index];
        int slot = index - 1;
        while (slot >= 0 && dscan_comes_before(&value, &items[slot])) {
            items[slot + 1] = items[slot];
            slot--;
        }
        items[slot + 1] = value;
    }
}

internal int dscan_extract_vendor_dep_root(const char *path, char out_root[128]) {
    static const char *const prefixes[] = {
        "third_party/", "vendor/", "deps/", "external/", "extern/", "submodules/",
    };
    if (!path || !*path) return 0;
    for (usize index = 0; index < sizeof(prefixes) / sizeof(prefixes[0]); ++index) {
        usize prefix_len = (usize)cstr_len(prefixes[index]);
        if (!cstr_starts_with(path, prefixes[index])) continue;
        const char *rest = path + prefix_len;
        if (!*rest) return 0;
        const char *slash = cstr_find_char(rest, '/');
        usize root_len = slash ? (usize)(slash - path) : (usize)cstr_len(path);
        if (root_len == 0 || root_len >= 128) return 0;
        MemoryCopy(out_root, path, root_len);
        out_root[root_len] = '\0';
        return 1;
    }
    return 0;
}

internal int dscan_is_dep_manifest_file(const char *path) {
    if (!path || !*path) return 0;
    const char *base = cstr_find_last_char(path, '/');
    base = base ? base + 1 : path;
    if (!cstr_cmp(base, "Makefile") || !cstr_cmp(base, "CMakeLists.txt") ||
        !cstr_cmp(base, "meson.build") || !cstr_cmp(base, "package.json") ||
        !cstr_cmp(base, "Cargo.toml") || !cstr_cmp(base, "go.mod") ||
        !cstr_cmp(base, "pyproject.toml") || !cstr_cmp(base, "requirements.txt") ||
        !cstr_cmp(path, "Packages/manifest.json") || dscan_path_ends_with(base, ".csproj")) {
        return 1;
    }
    return 0;
}

internal int dscan_is_readme_path(const char *path) {
    const char *base = cstr_find_last_char(path, '/');
    base = base ? base + 1 : path;
    return dscan_starts_with_ci(base, (usize)cstr_len(base), "readme");
}

internal int dscan_is_useful_description_line(const char *text) {
    usize length = (usize)cstr_len(text);
    if (length < 12) return 0;
    if (text[0] == '!' || text[0] == '[' || text[0] == '`' || text[0] == '=' ||
        text[0] == '-' || text[0] == '<' || text[0] == '#' || text[0] == '{' ||
        text[0] == '}') {
        return 0;
    }
    if (dscan_contains_ci(text, length, "copyright") ||
        dscan_contains_ci(text, length, "permission is hereby") ||
        dscan_contains_ci(text, length, "spdx-license") ||
        dscan_contains_ci(text, length, "all rights reserved") ||
        dscan_contains_ci(text, length, "http://") ||
        dscan_contains_ci(text, length, "https://") ||
        dscan_contains_ci(text, length, "#include") ||
        dscan_contains_ci(text, length, "#ifndef") ||
        dscan_contains_ci(text, length, "#define") ||
        dscan_contains_ci(text, length, "pragma once")) {
        return 0;
    }
    int letters = 0;
    for (usize index = 0; index < length; ++index) {
        u8 ch = (u8)text[index];
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')) letters++;
    }
    return letters >= 10;
}

internal void dscan_extract_sentence(const char *raw, usize raw_length, char out[160]) {
    out[0] = '\0';
    usize pos = 0;
    while (pos < raw_length && (raw[pos] == ' ' || raw[pos] == '\t' ||
                                raw[pos] == '/' || raw[pos] == '*' ||
                                raw[pos] == '#' || raw[pos] == '>')) {
        pos++;
    }
    usize end = raw_length;
    while (end > pos && (raw[end - 1] == ' ' || raw[end - 1] == '\t' ||
                         raw[end - 1] == '*' || raw[end - 1] == '/' ||
                         raw[end - 1] == '\r' || raw[end - 1] == '\n')) {
        end--;
    }
    if (end <= pos) return;
    char cleaned[160];
    dscan_trim_copy(raw + pos, end - pos, cleaned, sizeof cleaned);
    if (!dscan_is_useful_description_line(cleaned)) return;
    usize len = (usize)cstr_len(cleaned);
    for (usize index = 24; index + 1 < len; ++index) {
        if (cleaned[index] == '.' && cleaned[index + 1] == ' ') {
            cleaned[index + 1] = '\0';
            break;
        }
    }
    cstr_fmt(out, 160, "%s", cleaned);
}

internal void dscan_format_dep_stats(unsigned lines, u64 bytes, char out[48]) {
    char lines_str[24];
    char bytes_str[24];
    if (lines >= 1000u) {
        cstr_fmt(lines_str, sizeof lines_str, "%.1fk ln", (f64)lines / 1000.0);
    } else {
        cstr_fmt(lines_str, sizeof lines_str, "%u ln", lines);
    }
    if (bytes >= 1024ULL * 1024ULL) {
        cstr_fmt(bytes_str, sizeof bytes_str, "%.1f MB", (f64)bytes / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        cstr_fmt(bytes_str, sizeof bytes_str, "%.1f KB", (f64)bytes / 1024.0);
    } else {
        cstr_fmt(bytes_str, sizeof bytes_str, "%llu B", bytes);
    }
    cstr_fmt(out, 48, "%s, %s", lines_str, bytes_str);
}

internal DecisionVendorDepSummary *dscan_find_or_add_vendor_dep(
    DecisionVendorDepSummary deps[DECISION_VENDOR_DEPS_MAX], int *count,
    const char *dep_root, const char *first_path) {
    for (int index = 0; index < *count; ++index) {
        if (cstr_cmp(deps[index].dep_root, dep_root) == 0) return &deps[index];
    }
    if (*count >= DECISION_VENDOR_DEPS_MAX) return NULL;
    DecisionVendorDepSummary *entry = &deps[(*count)++];
    MemoryZero(entry, sizeof *entry);
    cstr_fmt(entry->dep_root, sizeof entry->dep_root, "%s", dep_root);
    cstr_fmt(entry->first_path, sizeof entry->first_path, "%s", first_path);
    return entry;
}

internal void dscan_add_manifest_token(DecisionManifestDepToken list[DECISION_MANIFEST_DEPS_MAX],
                                       int *count, const char *token, unsigned line) {
    if (!token || !*token || *count >= DECISION_MANIFEST_DEPS_MAX) return;
    for (int index = 0; index < *count; ++index) {
        if (cstr_cmp(list[index].token, token) == 0) return;
    }
    cstr_fmt(list[*count].token, sizeof list[*count].token, "%s", token);
    list[*count].line = line;
    (*count)++;
}

internal void dscan_collect_manifest_tokens(const char *path, const char *line, usize length,
                                            unsigned line_number,
                                            DecisionManifestDepToken list[DECISION_MANIFEST_DEPS_MAX],
                                            int *count) {
    if (dscan_is_comment_only_line(line, length)) return;
    const char *base = cstr_find_last_char(path, '/');
    base = base ? base + 1 : path;

    if (!cstr_cmp(base, "Makefile") || !cstr_cmp(base, "CMakeLists.txt") || !cstr_cmp(base, "meson.build")) {
        for (usize index = 0; index + 2 < length; ++index) {
            if (line[index] == '-' && line[index + 1] == 'l' &&
                (index == 0 || line[index - 1] == ' ' || line[index - 1] == '\t' || line[index - 1] == '=') &&
                dscan_is_id_start(line[index + 2])) {
                usize start = index;
                usize end = index + 2;
                while (end < length && (dscan_is_id_char(line[end]) || line[end] == '-' || line[end] == '+')) end++;
                char token[64];
                usize tlen = end - start;
                if (tlen >= 3 && tlen < sizeof token) {
                    MemoryCopy(token, line + start, tlen);
                    token[tlen] = '\0';
                    dscan_add_manifest_token(list, count, token, line_number);
                }
                index = end;
            }
        }
        isize fp_off = s8_find(s8_from_parts(line, (isize)length), s8_lit("find_package("));
        if (fp_off >= 0) {
            usize p = (usize)fp_off + 13;
            while (p < length && (line[p] == ' ' || line[p] == '\t')) p++;
            usize start = p;
            while (p < length && (dscan_is_id_char(line[p]) || line[p] == '-' || line[p] == '.')) p++;
            usize tlen = p - start;
            if (tlen >= 2 && tlen < 64) {
                char token[64];
                MemoryCopy(token, line + start, tlen);
                token[tlen] = '\0';
                dscan_add_manifest_token(list, count, token, line_number);
            }
        }
        return;
    }

    if (!cstr_cmp(base, "package.json") || !cstr_cmp(path, "Packages/manifest.json")) {
        usize pos = 0;
        while (pos < length && (line[pos] == ' ' || line[pos] == '\t')) pos++;
        if (pos < length && line[pos] == '"') {
            usize start = pos + 1;
            usize end = start;
            while (end < length && line[end] != '"') end++;
            usize tlen = end - start;
            if (tlen >= 2 && tlen < 64 && end + 1 < length && line[end + 1] == ':') {
                const char *after = line + end + 2;
                usize rem = length - (end + 2);
                while (rem > 0 && (*after == ' ' || *after == '\t')) {
                    after++;
                    rem--;
                }
                if (rem >= 3 && after[0] == '"' &&
                    (ascii_is_digit((u8)after[1]) || after[1] == '^' || after[1] == '~' ||
                     after[1] == '>' || after[1] == '*' || cstr_starts_with(after + 1, "file:") ||
                     cstr_starts_with(after + 1, "git"))) {
                    char token[64];
                    MemoryCopy(token, line + start, tlen);
                    token[tlen] = '\0';
                    dscan_add_manifest_token(list, count, token, line_number);
                }
            }
        }
        return;
    }

    if (!cstr_cmp(base, "requirements.txt") || !cstr_cmp(base, "Cargo.toml")) {
        usize pos = 0;
        while (pos < length && (line[pos] == ' ' || line[pos] == '\t')) pos++;
        if (pos < length && dscan_is_id_start(line[pos])) {
            usize start = pos;
            while (pos < length && (dscan_is_id_char(line[pos]) || line[pos] == '-' || line[pos] == '.')) pos++;
            usize tlen = pos - start;
            if (tlen >= 2 && tlen < 64 && pos < length &&
                (line[pos] == '=' || line[pos] == '>' || line[pos] == '<' || line[pos] == ' ')) {
                char token[64];
                MemoryCopy(token, line + start, tlen);
                token[tlen] = '\0';
                if (cstr_cmp(token, "name") && cstr_cmp(token, "version") && cstr_cmp(token, "edition")) {
                    dscan_add_manifest_token(list, count, token, line_number);
                }
            }
        }
    }
}

internal void dscan_flush_manifest_deps(DecisionCollector *collector, const char *path,
                                        DecisionManifestDepToken added[DECISION_MANIFEST_DEPS_MAX], int added_count,
                                        DecisionManifestDepToken removed[DECISION_MANIFEST_DEPS_MAX], int removed_count) {
    if (!path || !*path) return;
    for (int index = 0; index < added_count; ++index) {
        int also_removed = 0;
        for (int r = 0; r < removed_count; ++r) {
            if (cstr_cmp(added[index].token, removed[r].token) == 0) {
                also_removed = 1;
                break;
            }
        }
        if (also_removed) continue;
        char title[96];
        char key[80];
        cstr_fmt(title, sizeof title, "Dependency added: %s", added[index].token);
        cstr_fmt(key, sizeof key, "dep_add_%s", added[index].token);
        dscan_collector_add(collector, PROJECT_DECISION_DEP, PROJECT_DECISION_SEVERITY_HIGH,
                            path, added[index].line ? added[index].line : 1u, key, title, path);
    }
    for (int index = 0; index < removed_count; ++index) {
        int also_added = 0;
        for (int a = 0; a < added_count; ++a) {
            if (cstr_cmp(removed[index].token, added[a].token) == 0) {
                also_added = 1;
                break;
            }
        }
        if (also_added) continue;
        char title[96];
        char key[80];
        cstr_fmt(title, sizeof title, "Dependency removed: %s", removed[index].token);
        cstr_fmt(key, sizeof key, "dep_rem_%s", removed[index].token);
        dscan_collector_add(collector, PROJECT_DECISION_DEP, PROJECT_DECISION_SEVERITY_HIGH,
                            path, removed[index].line ? removed[index].line : 1u, key, title, path);
    }
}

internal void dscan_flush_vendor_deps(DecisionCollector *collector,
                                      DecisionVendorDescFn desc_fn, void *desc_ctx,
                                      DecisionVendorDepSummary deps[DECISION_VENDOR_DEPS_MAX], int count) {
    for (int index = 0; index < count; ++index) {
        DecisionVendorDepSummary *dep = &deps[index];
        int is_added = (dep->added_files > 0 && dep->added_lines >= dep->removed_lines);
        int is_removed = (dep->removed_files > 0 && dep->added_files == 0);
        if (!is_added && !is_removed) continue;

        if (is_added && !dep->has_readme_desc && desc_fn) {
            char disk_desc[160];
            disk_desc[0] = '\0';
            desc_fn(desc_ctx, dep->dep_root, disk_desc);
            if (disk_desc[0]) {
                cstr_fmt(dep->description, sizeof dep->description, "%s", disk_desc);
            }
        }

        char stats[48];
        if (is_added) dscan_format_dep_stats(dep->added_lines, dep->added_bytes, stats);
        else dscan_format_dep_stats(dep->removed_lines, dep->removed_bytes, stats);

        char title[96];
        cstr_fmt(title, sizeof title, "Dependency %s: %s (%s)",
                 is_added ? "added" : "removed", dep->dep_root, stats);
        char detail[160];
        if (dep->description[0]) {
            cstr_fmt(detail, sizeof detail, "%s", dep->description);
        } else {
            int fcount = is_added ? dep->added_files : dep->removed_files;
            cstr_fmt(detail, sizeof detail, "%d %s %s (%s)",
                     fcount, fcount == 1 ? "file" : "files",
                     is_added ? "added" : "removed", stats);
        }
        char key[144];
        cstr_fmt(key, sizeof key, "vendor_%s_%s", is_added ? "add" : "rem", dep->dep_root);
        dscan_collector_add(collector, PROJECT_DECISION_DEP, PROJECT_DECISION_SEVERITY_HIGH,
                            dep->first_path[0] ? dep->first_path : dep->dep_root, 1u,
                            key, title, detail);
    }
}

/* Pure end-to-end decision scan over raw diff + git log + .managerc_decisions buffers. */
internal void dscan_run(DecisionCollector *collector,
                        DecisionVendorDepSummary *vendor_deps,
                        const char *diff_text, usize diff_length,
                        const char *commit_messages, usize commit_messages_length,
                        const char *agent_notes, usize agent_notes_length,
                        DecisionVendorDescFn desc_fn, void *desc_ctx) {
    if (!collector) return;
    collector->count = 0;
    collector->total_found = 0;

    dscan_parse_agent_notes(agent_notes, agent_notes_length, collector);
    dscan_parse_commit_trailers(commit_messages, commit_messages_length, collector);

    char current_path[128] = "";
    char old_path[128] = "";
    int skip_file = 1;
    int file_is_test = 0;
    int file_is_schema = 0;
    int file_is_manifest = 0;
    int file_is_new = 0;
    int file_is_deleted = 0;
    int file_is_readme = 0;
    unsigned current_line = 0;
    DecisionVendorDepSummary *active_vendor_dep = NULL;

    DecisionSchemaSummary schema_summary;
    MemoryZero(&schema_summary, sizeof schema_summary);
    DecisionAddedCapSummary cap_summary;
    MemoryZero(&cap_summary, sizeof cap_summary);

    int vendor_dep_count = 0;
    DecisionManifestDepToken manifest_added[DECISION_MANIFEST_DEPS_MAX];
    DecisionManifestDepToken manifest_removed[DECISION_MANIFEST_DEPS_MAX];
    int manifest_added_count = 0;
    int manifest_removed_count = 0;

    DecisionRemovedConstant hunk_removed[DECISION_HUNK_REMOVED_MAX];
    int hunk_removed_count = 0;
    int hunk_removed_assertions = 0;
    int hunk_added_assertions = 0;
    unsigned hunk_removed_assert_line = 0;
    char hunk_removed_assert_sample[160] = "";

    usize pos = 0;
    while (diff_text && pos < diff_length) {
        usize end = pos;
        while (end < diff_length && diff_text[end] != '\n') end++;
        const char *line = diff_text + pos;
        usize length = end - pos;
        if (length > 0 && line[length - 1] == '\r') length--;
        pos = (end < diff_length) ? end + 1 : diff_length;

        if (length == 0) continue;
        char c0 = line[0];

        if (c0 == 'd' && length >= 11 && MemoryMatch(line, "diff --git ", 11)) {
            if (hunk_removed_assertions > hunk_added_assertions && current_path[0]) {
                char title[96];
                cstr_fmt(title, sizeof title, "Test assertions removed (-%d / +%d)",
                         hunk_removed_assertions, hunk_added_assertions);
                dscan_collector_add(collector, PROJECT_DECISION_TEST, PROJECT_DECISION_SEVERITY_HIGH,
                                    current_path, hunk_removed_assert_line ? hunk_removed_assert_line : 1u,
                                    "removed_assert", title, hunk_removed_assert_sample);
            }
            dscan_flush_schema_summary(collector, &schema_summary);
            dscan_flush_added_caps(collector, &cap_summary);
            if (file_is_manifest && current_path[0]) {
                dscan_flush_manifest_deps(collector, current_path,
                                          manifest_added, manifest_added_count,
                                          manifest_removed, manifest_removed_count);
            }
            manifest_added_count = 0;
            manifest_removed_count = 0;
            hunk_removed_count = 0;
            hunk_removed_assertions = 0;
            hunk_added_assertions = 0;
            hunk_removed_assert_line = 0;
            hunk_removed_assert_sample[0] = '\0';
            current_path[0] = '\0';
            old_path[0] = '\0';
            skip_file = 1;
            file_is_test = 0;
            file_is_schema = 0;
            file_is_manifest = 0;
            file_is_new = 0;
            file_is_deleted = 0;
            file_is_readme = 0;
            active_vendor_dep = NULL;
            current_line = 0;
            continue;
        }

        if (c0 == '-' && length >= 6 && line[1] == '-' && line[2] == '-') {
            if (MemoryMatch(line, "--- a/", 6)) {
                usize path_length = length - 6;
                if (path_length >= sizeof old_path) path_length = sizeof old_path - 1;
                MemoryCopy(old_path, line + 6, path_length);
                old_path[path_length] = '\0';
                file_is_new = 0;
                continue;
            }
            if (length >= 13 && MemoryMatch(line, "--- /dev/null", 13)) {
                old_path[0] = '\0';
                file_is_new = 1;
                continue;
            }
        }

        if (c0 == '+' && length >= 4 && line[1] == '+' && line[2] == '+') {
            if (length >= 6 && MemoryMatch(line, "+++ b/", 6)) {
                usize path_length = length - 6;
                if (path_length >= sizeof current_path) path_length = sizeof current_path - 1;
                MemoryCopy(current_path, line + 6, path_length);
                current_path[path_length] = '\0';
                file_is_deleted = 0;
                file_is_readme = dscan_is_readme_path(current_path);
                file_is_manifest = dscan_is_dep_manifest_file(current_path);

                char dep_root[128];
                if (vendor_deps && dscan_extract_vendor_dep_root(current_path, dep_root)) {
                    active_vendor_dep = dscan_find_or_add_vendor_dep(vendor_deps, &vendor_dep_count,
                                                                     dep_root, current_path);
                    if (active_vendor_dep && file_is_new) active_vendor_dep->added_files++;
                    skip_file = 1;
                    continue;
                }

                skip_file = file_is_manifest ? 0 : dscan_is_doc_or_data_file(current_path);
                file_is_test = dscan_is_test_file(current_path);
                file_is_schema = dscan_is_schema_or_public_file(current_path);
                if (file_is_schema) {
                    MemoryZero(&schema_summary, sizeof schema_summary);
                    cstr_fmt(schema_summary.path, sizeof schema_summary.path, "%s", current_path);
                }
                continue;
            }
            if (line[3] == ' ') {
                file_is_deleted = (length >= 13 && MemoryMatch(line, "+++ /dev/null", 13));
                if (file_is_deleted && old_path[0]) {
                    cstr_fmt(current_path, sizeof current_path, "%s", old_path);
                    file_is_readme = dscan_is_readme_path(current_path);
                    char dep_root[128];
                    if (vendor_deps && dscan_extract_vendor_dep_root(current_path, dep_root)) {
                        active_vendor_dep = dscan_find_or_add_vendor_dep(vendor_deps, &vendor_dep_count,
                                                                         dep_root, current_path);
                        if (active_vendor_dep) active_vendor_dep->removed_files++;
                    }
                } else {
                    current_path[0] = '\0';
                }
                skip_file = 1;
                continue;
            }
        }

        if (c0 == '@' && length >= 2 && line[1] == '@') {
            if (hunk_removed_assertions > hunk_added_assertions && current_path[0]) {
                char title[96];
                cstr_fmt(title, sizeof title, "Test assertions removed (-%d / +%d)",
                         hunk_removed_assertions, hunk_added_assertions);
                dscan_collector_add(collector, PROJECT_DECISION_TEST, PROJECT_DECISION_SEVERITY_HIGH,
                                    current_path, hunk_removed_assert_line ? hunk_removed_assert_line : 1u,
                                    "removed_assert", title, hunk_removed_assert_sample);
            }
            hunk_removed_count = 0;
            hunk_removed_assertions = 0;
            hunk_added_assertions = 0;
            hunk_removed_assert_line = 0;
            hunk_removed_assert_sample[0] = '\0';
            dscan_parse_hunk_new_line(line, length, &current_line);
            continue;
        }

        if (active_vendor_dep && length > 0) {
            char vprefix = line[0];
            const char *vbody = line + 1;
            usize vlen = length - 1;
            if (vprefix == '+' && !(length >= 3 && line[1] == '+' && line[2] == '+')) {
                active_vendor_dep->added_lines++;
                active_vendor_dep->added_bytes += (u64)(vlen + 1);
                if (!active_vendor_dep->has_readme_desc &&
                    (file_is_readme || !active_vendor_dep->description[0])) {
                    char candidate[160];
                    dscan_extract_sentence(vbody, vlen, candidate);
                    if (candidate[0]) {
                        cstr_fmt(active_vendor_dep->description, sizeof active_vendor_dep->description,
                                 "%s", candidate);
                        if (file_is_readme) active_vendor_dep->has_readme_desc = 1;
                    }
                }
            } else if (vprefix == '-' && !(length >= 3 && line[1] == '-' && line[2] == '-')) {
                active_vendor_dep->removed_lines++;
                active_vendor_dep->removed_bytes += (u64)(vlen + 1);
                if (!active_vendor_dep->has_readme_desc &&
                    (file_is_readme || !active_vendor_dep->description[0])) {
                    char candidate[160];
                    dscan_extract_sentence(vbody, vlen, candidate);
                    if (candidate[0]) {
                        cstr_fmt(active_vendor_dep->description, sizeof active_vendor_dep->description,
                                 "%s", candidate);
                        if (file_is_readme) active_vendor_dep->has_readme_desc = 1;
                    }
                }
            }
            continue;
        }

        if (skip_file || !current_path[0] || length == 0) continue;

        char prefix = line[0];
        const char *body = line + 1;
        usize body_length = length - 1;

        if (prefix == ' ') {
            current_line++;
            continue;
        }

        if (prefix == '-') {
            if (length >= 3 && line[1] == '-' && line[2] == '-') continue;
            if (file_is_manifest) {
                dscan_collect_manifest_tokens(current_path, body, body_length,
                                              current_line > 0 ? current_line : 1u,
                                              manifest_removed, &manifest_removed_count);
                continue;
            }
            int neg_comment = dscan_is_comment_only_line(body, body_length);
            if (neg_comment) continue;
            if (file_is_schema) {
                schema_summary.removed_lines++;
                if (dscan_is_structural_schema_line(body, body_length)) {
                    schema_summary.structural_changes++;
                }
            }
            if (hunk_removed_count < DECISION_HUNK_REMOVED_MAX &&
                (mem_find_byte(body, '=', body_length) != NULL ||
                 mem_find_byte(body, '#', body_length) != NULL)) {
                char name[64];
                char value[64];
                if (dscan_extract_cap_constant(body, body_length, name, value)) {
                    DecisionRemovedConstant *slot = &hunk_removed[hunk_removed_count++];
                    cstr_fmt(slot->identifier, sizeof slot->identifier, "%s", name);
                    cstr_fmt(slot->value, sizeof slot->value, "%s", value);
                    slot->line = current_line;
                }
            }
            if (file_is_test && dscan_is_assertion_line(body, body_length)) {
                hunk_removed_assertions++;
                if (!hunk_removed_assert_sample[0]) {
                    hunk_removed_assert_line = current_line;
                    dscan_trim_copy(body, body_length, hunk_removed_assert_sample, sizeof hunk_removed_assert_sample);
                }
            }
            continue;
        }

        if (prefix != '+') continue;
        if (length >= 3 && line[1] == '+' && line[2] == '+') continue;

        unsigned line_number = current_line > 0 ? current_line : 1u;
        current_line++;

        if (file_is_manifest) {
            dscan_collect_manifest_tokens(current_path, body, body_length, line_number,
                                          manifest_added, &manifest_added_count);
            continue;
        }

        usize non_ws = 0;
        while (non_ws < body_length && (body[non_ws] == ' ' || body[non_ws] == '\t')) non_ws++;
        if (non_ws >= body_length) continue;

        int comment_line = dscan_is_comment_only_line(body + non_ws, body_length - non_ws);

        char trimmed[160];
        usize trimmed_len = 0;
        int trimmed_ready = 0;
#define DSCAN_ENSURE_TRIMMED() do { if (!trimmed_ready) { dscan_trim_copy(body + non_ws, body_length - non_ws, trimmed, sizeof trimmed); trimmed_len = (usize)cstr_len(trimmed); trimmed_ready = 1; } } while (0)

        if (comment_line) {
            u64 cmask = 0;
            const char *cp = body + non_ws;
            usize clen = body_length - non_ws;
            for (usize ci = 0; ci < clen; ++ci) cmask |= DSCAN_BIT(cp[ci]);
            if ((cmask & (DSCAN_BIT('z') | DSCAN_BIT('Z') | DSCAN_BIT('k') | DSCAN_BIT('K') |
                          DSCAN_BIT('g') | DSCAN_BIT('G') | DSCAN_BIT('X'))) == 0) {
                continue;
            }
            DSCAN_ENSURE_TRIMMED();
            if (dscan_contains_ci(trimmed, trimmed_len, "no_sanitize") ||
                dscan_contains_ci(trimmed, trimmed_len, "diagnostic ignored") ||
                dscan_contains_ci(trimmed, trimmed_len, "unittest.skip") ||
                dscan_contains_ci(trimmed, trimmed_len, "pytest.mark.skip")) {
                dscan_collector_add(collector, PROJECT_DECISION_TEST, PROJECT_DECISION_SEVERITY_HIGH,
                                    current_path, line_number, "check_suppressed",
                                    "Check or warning suppressed", trimmed);
            } else if (((cmask & (DSCAN_BIT('K') | DSCAN_BIT('X'))) != 0) &&
                       (dscan_contains_word(trimmed, trimmed_len, "HACK") ||
                        dscan_contains_word(trimmed, trimmed_len, "FIXME") ||
                        dscan_contains_word(trimmed, trimmed_len, "XXX"))) {
                dscan_collector_add(collector, PROJECT_DECISION_TEST, PROJECT_DECISION_SEVERITY_MEDIUM,
                                    current_path, line_number, trimmed,
                                    "Temporary workaround marker added", trimmed);
            }
            continue;
        }

        if (file_is_schema) {
            schema_summary.added_lines++;
            if (dscan_is_structural_schema_line(body + non_ws, body_length - non_ws)) {
                schema_summary.structural_changes++;
                if (!schema_summary.first_line) schema_summary.first_line = line_number;
                if (!schema_summary.sample[0]) {
                    DSCAN_ENSURE_TRIMMED();
                    cstr_fmt(schema_summary.sample, sizeof schema_summary.sample, "%s", trimmed);
                }
            }
        }

        if (file_is_test && dscan_is_assertion_line(body + non_ws, body_length - non_ws)) {
            hunk_added_assertions++;
        }

        /* Single-pass bitmask; only strip string literals if the line actually has quotes. */
        const char *bptr = body + non_ws;
        usize blen = body_length - non_ws;
        u64 raw_mask = 0;
        for (usize bi = 0; bi < blen; ++bi) raw_mask |= DSCAN_BIT(bptr[bi]);

        char code_only_buf[160];
        const char *code_only = bptr;
        usize code_length = blen;
        u64 code_mask = raw_mask;
        if ((raw_mask & (DSCAN_BIT('"') | DSCAN_BIT('\''))) != 0) {
            dscan_strip_string_literals(bptr, blen, code_only_buf, sizeof code_only_buf, NULL, &code_mask);
            code_only = code_only_buf;
            code_length = (usize)cstr_len(code_only_buf);
        }

        if ((((code_mask & (DSCAN_BIT('z') | DSCAN_BIT('Z'))) != 0) &&
             ((code_mask & DSCAN_BIT('_')) != 0) &&
             dscan_contains_ci(code_only, code_length, "no_sanitize")) ||
            (((code_mask & DSCAN_BIT(' ')) != 0) &&
             ((code_mask & (DSCAN_BIT('g') | DSCAN_BIT('G'))) != 0) &&
             ((code_mask & (DSCAN_BIT('d') | DSCAN_BIT('D'))) != 0) &&
             ((code_mask & (DSCAN_BIT('o') | DSCAN_BIT('O'))) != 0) &&
             dscan_contains_ci(code_only, code_length, "diagnostic ignored")) ||
            (((code_mask & DSCAN_BIT('.')) != 0) &&
             ((code_mask & (DSCAN_BIT('k') | DSCAN_BIT('K'))) != 0) &&
             (dscan_contains_ci(code_only, code_length, "unittest.skip") ||
              dscan_contains_ci(code_only, code_length, "pytest.mark.skip")))) {
            DSCAN_ENSURE_TRIMMED();
            dscan_collector_add(collector, PROJECT_DECISION_TEST, PROJECT_DECISION_SEVERITY_HIGH,
                                current_path, line_number, "check_suppressed",
                                "Check or warning suppressed", trimmed);
        }

        if (file_is_test) continue;

        char cap_name[64];
        char cap_value[64];
        if (((code_mask & (DSCAN_BIT('=') | DSCAN_BIT('#'))) != 0) &&
            dscan_extract_cap_constant(body + non_ws, body_length - non_ws, cap_name, cap_value)) {
            const char *previous_value = NULL;
            for (int index = 0; index < hunk_removed_count; ++index) {
                if (cstr_cmp(hunk_removed[index].identifier, cap_name) == 0) {
                    previous_value = hunk_removed[index].value;
                    break;
                }
            }
            char title[96];
            char detail[160];
            if (previous_value && cstr_cmp(previous_value, cap_value) != 0) {
                cstr_fmt(title, sizeof title, "Limit changed: %s", cap_name);
                cstr_fmt(detail, sizeof detail, "%s -> %s", previous_value, cap_value);
                dscan_collector_add(collector, PROJECT_DECISION_CAP, PROJECT_DECISION_SEVERITY_HIGH,
                                    current_path, line_number, cap_name, title, detail);
            } else if (!previous_value && !dscan_is_trivial_zero_or_one(cap_value) &&
                       (file_is_schema || !dscan_is_internal_scratch_cap(cap_name))) {
                DSCAN_ENSURE_TRIMMED();
                dscan_record_added_cap(&cap_summary, current_path, line_number,
                                       cap_name, cap_value, trimmed);
            }
        }

        if (((code_mask & (DSCAN_BIT('>') | DSCAN_BIT('<'))) != 0) &&
            ((code_mask & DSCAN_BIT('_')) != 0) &&
            dscan_has_capacity_overflow_guard(code_only, code_length)) {
            DSCAN_ENSURE_TRIMMED();
            dscan_collector_add(collector, PROJECT_DECISION_FALLBACK, PROJECT_DECISION_SEVERITY_MEDIUM,
                                current_path, line_number, "capacity_drop",
                                "Silent drop/truncation on capacity guard", trimmed);
        } else if ((((code_mask & (DSCAN_BIT('x') | DSCAN_BIT('X'))) != 0) &&
                    ((code_mask & (DSCAN_BIT('c') | DSCAN_BIT('C'))) != 0) &&
                    (dscan_contains_ci(code_only, code_length, "except:") ||
                     dscan_contains_ci(code_only, code_length, "except Exception") ||
                     dscan_contains_ci(code_only, code_length, "catch (Exception") ||
                     dscan_contains_ci(code_only, code_length, "catch (System.Exception"))) ||
                   (((code_mask & DSCAN_BIT('{')) != 0) &&
                    ((code_mask & DSCAN_BIT(' ')) != 0) &&
                    ((code_mask & (DSCAN_BIT('c') | DSCAN_BIT('C'))) != 0) &&
                    ((code_mask & (DSCAN_BIT('h') | DSCAN_BIT('H'))) != 0) &&
                    dscan_contains_ci(code_only, code_length, "catch {"))) {
            DSCAN_ENSURE_TRIMMED();
            dscan_collector_add(collector, PROJECT_DECISION_FALLBACK, PROJECT_DECISION_SEVERITY_HIGH,
                                current_path, line_number, "broad_catch",
                                "Broad exception handler added", trimmed);
        }

        /* Fast exit before footprint pattern table unless at least one pattern's pair matches. */
        if (((code_mask & (DSCAN_BIT('x') | DSCAN_BIT('v'))) == (DSCAN_BIT('x') | DSCAN_BIT('v'))) ||
            ((code_mask & (DSCAN_BIT('p') | DSCAN_BIT('o') | DSCAN_BIT('e'))) == (DSCAN_BIT('p') | DSCAN_BIT('o') | DSCAN_BIT('e'))) ||
            ((code_mask & DSCAN_BIT('(')) != 0 && (code_mask & (DSCAN_BIT('y') | DSCAN_BIT('v') | DSCAN_BIT('k'))) != 0) ||
            ((raw_mask & DSCAN_BIT('"')) != 0 && (raw_mask & (DSCAN_BIT('X') | DSCAN_BIT('/') | DSCAN_BIT('.'))) != 0) ||
            ((code_mask & (DSCAN_BIT('M') | DSCAN_BIT('_'))) == (DSCAN_BIT('M') | DSCAN_BIT('_'))) ||
            ((code_mask & (DSCAN_BIT('b') | DSCAN_BIT('_'))) == (DSCAN_BIT('b') | DSCAN_BIT('_'))) ||
            ((code_mask & DSCAN_BIT('.')) != 0 && (code_mask & (DSCAN_BIT('P') | DSCAN_BIT('W'))) != 0) ||
            ((code_mask & (DSCAN_BIT('D') | DSCAN_BIT('P'))) == (DSCAN_BIT('D') | DSCAN_BIT('P'))) ||
            ((code_mask & (DSCAN_BIT('U') | DSCAN_BIT('Q'))) == (DSCAN_BIT('U') | DSCAN_BIT('Q'))) ||
            ((code_mask & (DSCAN_BIT('H') | DSCAN_BIT('C'))) == (DSCAN_BIT('H') | DSCAN_BIT('C')))) {
            char fp_key[48];
            char fp_label[80];
            if (dscan_detect_footprint(bptr, blen, code_only, code_length,
                                       raw_mask, code_mask, fp_key, fp_label)) {
                DSCAN_ENSURE_TRIMMED();
                unsigned char severity = (!cstr_cmp(fp_key, "popen") || !cstr_cmp(fp_key, "system") ||
                                          !cstr_cmp(fp_key, "tmp_path"))
                                       ? PROJECT_DECISION_SEVERITY_HIGH
                                       : PROJECT_DECISION_SEVERITY_INFO;
                dscan_collector_add(collector, PROJECT_DECISION_FOOTPRINT, severity,
                                    current_path, line_number, fp_key, fp_label, trimmed);
            }
        }
#undef DSCAN_ENSURE_TRIMMED
    }

    if (hunk_removed_assertions > hunk_added_assertions && current_path[0]) {
        char title[96];
        cstr_fmt(title, sizeof title, "Test assertions removed (-%d / +%d)",
                 hunk_removed_assertions, hunk_added_assertions);
        dscan_collector_add(collector, PROJECT_DECISION_TEST, PROJECT_DECISION_SEVERITY_HIGH,
                            current_path, hunk_removed_assert_line ? hunk_removed_assert_line : 1u,
                            "removed_assert", title, hunk_removed_assert_sample);
    }
    dscan_flush_schema_summary(collector, &schema_summary);
    dscan_flush_added_caps(collector, &cap_summary);
    if (file_is_manifest && current_path[0]) {
        dscan_flush_manifest_deps(collector, current_path,
                                  manifest_added, manifest_added_count,
                                  manifest_removed, manifest_removed_count);
    }
    if (vendor_deps) {
        dscan_flush_vendor_deps(collector, desc_fn, desc_ctx, vendor_deps, vendor_dep_count);
    }

    dscan_sort_decisions(collector->items, collector->count);
}

#endif /* FASTC_DECISION_SCAN_H */
