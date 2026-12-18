#include "decisions.h"
#include "os.h"
#include "scratch.h"
#include "fastc_prof.h"


enum {
    DECISION_CMD_TIMEOUT_MS = 3500,
    DECISION_DIFF_MAX_BYTES = 4 * 1024 * 1024,
    DECISION_LOG_MAX_BYTES = 256 * 1024,
    DECISION_NOTES_MAX_BYTES = 64 * 1024,
    DECISION_COLLECT_MAX = 256,
    DECISION_HUNK_REMOVED_MAX = 64,
};

typedef struct {
    char identifier[64];
    char value[64];
    unsigned line;
} RemovedConstant;

typedef struct {
    char path[128];
    unsigned first_line;
    int added_lines;
    int removed_lines;
    int structural_changes;
    char sample[120];
} SchemaFileSummary;

typedef struct {
    char path[128];
    unsigned first_line;
    int count;
    char first_name[64];
    char first_value[64];
    char first_line_text[160];
    char summary[160];
} AddedCapSummary;

typedef struct {
    ProjectDecision items[DECISION_COLLECT_MAX];
    int count;
    int total_found;
} DecisionCollector;

typedef struct {
    u64 sequence;
    char root[1024];
    int scope;
    char checkpoint[48];
    char head_revision[48];
    int count;
    int total_found;
    ProjectDecision items[PROJECT_DECISIONS_MAX];
    unsigned raw_diff_len;
    unsigned raw_log_len;
    unsigned raw_notes_len;
    int raw_truncated;
    char raw_diff[PROJECT_DECISION_RAW_DIFF_MAX + 1];
    char raw_log[PROJECT_DECISION_RAW_LOG_MAX + 1];
    char raw_notes[PROJECT_DECISION_RAW_NOTES_MAX + 1];
} DecisionSnapshot;

typedef struct {
    char root[1024];
    int scope;
    char checkpoint[48];
    u64 generation;
} DecisionRequest;

static OsMutex *decision_mutex = NULL;
static OsAsyncWorker *decision_worker = NULL;
static char requested_root[1024];
static u64 requested_generation = 0;
static DecisionSnapshot published_snapshot;

static u64 hash_string_64(const char *text, usize length) {
    u64 hash = hash64_bytes(text, (isize)length);
    return hash ? hash : 1ULL;
}

static u64 decision_fingerprint(unsigned char category, const char *path,
                                     const char *key) {
    char combined[320];
    int written = cstr_fmt(combined, sizeof combined, "%u|%s|%s",
                           (unsigned)category,
                           path ? path : "",
                           key ? key : "");
    if (written < 0) written = 0;
    if ((usize)written >= sizeof combined) written = (int)sizeof combined - 1;
    return hash_string_64(combined, (usize)written);
}

static int is_identifier_start(char character) {
    return (character >= 'A' && character <= 'Z') ||
           (character >= 'a' && character <= 'z') ||
           character == '_';
}

static int is_identifier_char(char character) {
    return is_identifier_start(character) || (character >= '0' && character <= '9');
}

static int ascii_starts_with_ci(const char *text, usize length, const char *prefix) {
    usize prefix_length = (usize)cstr_len(prefix);
    if (length < prefix_length) return 0;
    for (usize index = 0; index < prefix_length; ++index) {
        if ((int)ascii_lower((unsigned char)text[index]) != (int)ascii_lower((unsigned char)prefix[index])) return 0;
    }
    return 1;
}

static int contains_ci(const char *haystack, usize haystack_length, const char *needle) {
    usize needle_length = (usize)cstr_len(needle);
    if (needle_length == 0 || haystack_length < needle_length) return 0;
    for (usize index = 0; index + needle_length <= haystack_length; ++index) {
        usize match = 0;
        while (match < needle_length &&
               (int)ascii_lower((unsigned char)haystack[index + match]) ==
               (int)ascii_lower((unsigned char)needle[match])) {
            match++;
        }
        if (match == needle_length) return 1;
    }
    return 0;
}

static int contains_word(const char *haystack, usize haystack_length, const char *word) {
    usize word_length = (usize)cstr_len(word);
    if (word_length == 0 || haystack_length < word_length) return 0;
    for (usize index = 0; index + word_length <= haystack_length; ++index) {
        if (!MemoryMatch(haystack + index, word, word_length)) continue;
        int left_ok = (index == 0) || !is_identifier_char(haystack[index - 1]);
        int right_ok = (index + word_length == haystack_length) ||
                       !is_identifier_char(haystack[index + word_length]);
        if (left_ok && right_ok) return 1;
    }
    return 0;
}

static void trim_copy(const char *source, usize length, char *destination, usize capacity) {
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
        unsigned char byte = (unsigned char)source[index];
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

static int path_ends_with(const char *path, const char *suffix) {
    usize path_length = (usize)cstr_len(path);
    usize suffix_length = (usize)cstr_len(suffix);
    return path_length >= suffix_length &&
           cstr_cmp(path + path_length - suffix_length, suffix) == 0;
}

static int is_doc_or_data_file(const char *path) {
    if (!path || !*path) return 1;
    if (cstr_starts_with(path, "docs/") || cstr_starts_with(path, "assets/")) return 1;
    if (path_ends_with(path, ".md") || path_ends_with(path, ".txt") ||
        path_ends_with(path, ".json") || path_ends_with(path, ".svg") ||
        path_ends_with(path, ".png") || path_ends_with(path, ".ttf") ||
        path_ends_with(path, ".meta") || path_ends_with(path, ".blueprint") ||
        path_ends_with(path, ".lock")) {
        return 1;
    }
    return 0;
}

static int is_test_file(const char *path) {
    if (!path || !*path) return 0;
    if (cstr_starts_with(path, "tests/") || cstr_find(path, "/tests/") != NULL) return 1;
    if (cstr_find(path, "_test.") != NULL || cstr_find(path, "test_") != NULL) return 1;
    return 0;
}

static int is_schema_or_public_file(const char *path) {
    if (!path || !*path) return 0;
    if (cstr_starts_with(path, "include/") && path_ends_with(path, ".h")) return 1;
    if (path_ends_with(path, "app_state.h") || path_ends_with(path, "guest_ipc.h") ||
        path_ends_with(path, "plugin_api.h") || path_ends_with(path, "project_view.h")) {
        return 1;
    }
    return 0;
}

static int is_structural_schema_line(const char *code, usize length) {
    if (length == 0) return 0;
    usize pos = 0;
    while (pos < length && (code[pos] == ' ' || code[pos] == '\t')) pos++;
    if (pos >= length) return 0;
    /* Ignore pure macro defines and enum value lines (handled by Cap detector). */
    if (code[pos] == '#') return 0;
    if (code[pos] == '{' || code[pos] == '}' || code[pos] == ';') return 0;
    if (contains_word(code, length, "enum")) return 0;
    if (mem_find_byte(code + pos, '=', length - pos) != NULL &&
        mem_find_byte(code + pos, '(', length - pos) == NULL) {
        return 0;
    }
    /* Match actual field declarations or function prototypes rather than bare `typedef struct {`. */
    if (contains_word(code, length, "typedef") && mem_find_byte(code + pos, ';', length - pos) == NULL) {
        return 0;
    }
    if (contains_word(code, length, "struct") && mem_find_byte(code + pos, ';', length - pos) == NULL) {
        return 0;
    }
    if (mem_find_byte(code + pos, ';', length - pos) != NULL) {
        return 1;
    }
    return 0;
}

static int is_internal_scratch_cap(const char *name) {
    static const char *const ignored[] = {
        "BUFFER_BYTES", "SCRATCH", "HUNK_", "_TMP_", "NOTE_MAX",
        "PATH_MAX", "NAME_MAX", "LINE_MAX", "CMD_TIMEOUT", "LOG_MAX",
        "NOTES_MAX", "COLLECT_MAX", "FILE_MAX_BYTES",
    };
    usize length = (usize)cstr_len(name);
    for (usize index = 0; index < sizeof(ignored) / sizeof(ignored[0]); ++index) {
        if (contains_ci(name, length, ignored[index])) return 1;
    }
    return 0;
}

static int is_comment_only_line(const char *line, usize length) {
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
            (ascii_starts_with_ci(line + after, length - after, "define") ||
             ascii_starts_with_ci(line + after, length - after, "include") ||
             ascii_starts_with_ci(line + after, length - after, "pragma") ||
             ascii_starts_with_ci(line + after, length - after, "if") ||
             ascii_starts_with_ci(line + after, length - after, "elif") ||
             ascii_starts_with_ci(line + after, length - after, "else") ||
             ascii_starts_with_ci(line + after, length - after, "endif") ||
             ascii_starts_with_ci(line + after, length - after, "undef"))) {
            return 0;
        }
        return 1;
    }
    return 0;
}

static int has_cap_keyword(const char *identifier) {
    usize length = (usize)cstr_len(identifier);
    if (length < 3) return 0;
    static const char *const keywords[] = {
        "MAX", "CAPACITY", "LIMIT", "TIMEOUT", "BUDGET", "POOL", "SLOTS",
        "DEPTH", "INTERVAL", "DWELL", "QUEUE", "RING", "BYTES", "BUFFER",
        "CHUNK", "WINDOW", "BATCH", "THRESHOLD", "PAGE",
    };
    for (usize index = 0; index < sizeof(keywords) / sizeof(keywords[0]); ++index) {
        if (contains_ci(identifier, length, keywords[index])) return 1;
    }
    /* Match _CAP at end or before underscore so plurals like FILTER_CAPS do not match. */
    if (length >= 4 && ascii_starts_with_ci(identifier + length - 4, 4, "_CAP")) return 1;
    if (contains_ci(identifier, length, "_CAP_")) return 1;
    return 0;
}

static int has_digit(const char *text, usize length) {
    for (usize index = 0; index < length; ++index) {
        if (text[index] >= '0' && text[index] <= '9') return 1;
    }
    return 0;
}

static int is_constant_identifier(const char *name) {
    if (!name || !name[0]) return 0;
    /* Accept UPPER_SNAKE_CASE or PascalCase (starts with uppercase letter). */
    return name[0] >= 'A' && name[0] <= 'Z';
}

static int is_pure_numeric_expr(const char *text, usize length) {
    int saw_digit = 0;
    for (usize index = 0; index < length; ++index) {
        unsigned char byte = (unsigned char)text[index];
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
        /* Allow numeric suffixes (u, U, l, L, f, F, x, X) and uppercase constant names. */
        if ((byte >= 'A' && byte <= 'Z') ||
            byte == 'u' || byte == 'l' || byte == 'f' || byte == 'x' ||
            (byte >= 'a' && byte <= 'f')) {
            /* Reject function calls like Max(1, last) or lowercase runtime identifiers. */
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

static int is_trivial_zero_or_one(const char *value) {
    return cstr_cmp(value, "0") == 0 || cstr_cmp(value, "0.0") == 0 ||
           cstr_cmp(value, "0.0f") == 0 || cstr_cmp(value, "0u") == 0 ||
           cstr_cmp(value, "1") == 0 || cstr_cmp(value, "1.0f") == 0 ||
           cstr_cmp(value, "-1") == 0;
}

/* Parse `#define NAME VALUE` or constant/enum `NAME = VALUE` where NAME is a cap/limit/timeout. */
static int extract_cap_constant(const char *line, usize length,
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
        if (pos >= length || !is_identifier_start(line[pos])) return 0;
        while (pos < length && is_identifier_char(line[pos])) pos++;
        usize name_length = pos - name_start;
        if (name_length < 3 || name_length >= 64) return 0;
        if (pos < length && line[pos] == '(') return 0;
        while (pos < length && (line[pos] == ' ' || line[pos] == '\t')) pos++;
        if (pos >= length) return 0;

        char name_buffer[64];
        MemoryCopy(name_buffer, line + name_start, name_length);
        name_buffer[name_length] = '\0';
        if (!has_cap_keyword(name_buffer)) return 0;

        usize value_end = length;
        for (usize scan = pos; scan + 1 < value_end; ++scan) {
            if (line[scan] == '/' && (line[scan + 1] == '/' || line[scan + 1] == '*')) {
                value_end = scan;
                break;
            }
        }
        if (!has_digit(line + pos, value_end - pos)) return 0;
        MemoryCopy(out_name, name_buffer, name_length + 1);
        trim_copy(line + pos, value_end - pos, out_value, 64);
        return out_value[0] != '\0';
    }

    /* Enum or const declaration: `[static] [const|readonly] [type] NAME = CONSTANT_EXPR` */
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
    while (lhs_end > pos && is_identifier_char(line[lhs_end - 1])) lhs_end--;
    usize name_length = name_end - lhs_end;
    if (name_length < 3 || name_length >= 64) return 0;
    if (lhs_end > pos && (line[lhs_end - 1] == '.' || line[lhs_end - 1] == '>')) return 0;

    char name_buffer[64];
    MemoryCopy(name_buffer, line + lhs_end, name_length);
    name_buffer[name_length] = '\0';
    if (!has_cap_keyword(name_buffer)) return 0;

    int declared_const = contains_word(line + pos, lhs_end - pos, "const") ||
                         contains_word(line + pos, lhs_end - pos, "constexpr") ||
                         contains_word(line + pos, lhs_end - pos, "readonly") ||
                         contains_word(line + pos, lhs_end - pos, "enum");
    if (!declared_const && !is_constant_identifier(name_buffer)) return 0;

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
    if (value_end <= value_start || !is_pure_numeric_expr(line + value_start, value_end - value_start)) return 0;
    MemoryCopy(out_name, name_buffer, name_length + 1);
    trim_copy(line + value_start, value_end - value_start, out_value, 64);
    return out_value[0] != '\0';
}

static void collector_add(DecisionCollector *collector,
                          unsigned char category, unsigned char severity,
                          const char *path, unsigned line,
                          const char *key, const char *title, const char *detail) {
    if (!collector || !title || !*title) return;
    u64 fingerprint = decision_fingerprint(category, path, key ? key : title);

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

static int parse_hunk_new_line(const char *line, usize length, unsigned *out_line) {
    const char *plus = mem_find_byte(line, '+', length);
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

static int is_assertion_line(const char *line, usize length) {
    if (is_comment_only_line(line, length)) return 0;
    return contains_word(line, length, "assert") ||
           contains_ci(line, length, "assertEqual") ||
           contains_ci(line, length, "assertTrue") ||
           contains_ci(line, length, "assertFalse") ||
           contains_ci(line, length, "assertIn") ||
           contains_ci(line, length, "assertNot") ||
           contains_word(line, length, "CHECK") ||
           contains_word(line, length, "TEST_CHECK") ||
           contains_ci(line, length, "EXPECT_");
}

static int has_capacity_overflow_guard(const char *line, usize length) {
    int has_comparison = (mem_find_byte(line, '>', length) != NULL || mem_find_byte(line, '<', length) != NULL);
    if (!has_comparison) return 0;
    /* Ignore standard safe C string/path/buffer bounds hygiene. */
    if (contains_ci(line, length, "snprintf") ||
        contains_ci(line, length, "PATH_MAX") ||
        contains_word(line, length, "sizeof") ||
        contains_word(line, length, "capacity") ||
        contains_ci(line, length, "_cap") ||
        contains_ci(line, length, "buffer") ||
        contains_ci(line, length, "buf")) {
        return 0;
    }
    int has_limit = (cstr_find(line, "_MAX") != NULL) ||
                    (cstr_find(line, "_LIMIT") != NULL) ||
                    (cstr_find(line, "MAX_") != NULL);
    if (!has_limit) return 0;
    int has_drop = contains_word(line, length, "return") ||
                   contains_word(line, length, "break") ||
                   contains_word(line, length, "continue");
    if (!has_drop) return 0;
    /* Ignore explicit error returns or diagnostics — focus on silent drops. */
    if (contains_ci(line, length, "return -1") ||
        contains_ci(line, length, "return 0") ||
        contains_ci(line, length, "return NULL") ||
        contains_ci(line, length, "fail(") ||
        contains_ci(line, length, "fprintf") ||
        contains_ci(line, length, "ERR ")) {
        return 0;
    }
    return 1;
}

static void strip_string_literals(const char *source, usize length,
                                  char *destination, usize capacity) {
    if (!destination || capacity == 0) return;
    usize out = 0;
    int in_quote = 0;
    int escaped = 0;
    for (usize index = 0; index < length && out + 1 < capacity; ++index) {
        char character = source[index];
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
        destination[out++] = character;
    }
    destination[out] = '\0';
}

static int detect_footprint_symbol(const char *raw_line, usize raw_length,
                                   const char *code_line, usize code_length,
                                   char out_key[48], char out_label[80]) {
    struct FootprintPattern {
        const char *needle;
        int whole_word;
        int match_in_strings;
        const char *key;
        const char *label;
    };
    static const struct FootprintPattern patterns[] = {
        { "execvp", 1, 0, "execvp", "Subprocess execution via execvp()" },
        { "popen", 1, 0, "popen", "Shell subprocess via popen()" },
        { "system(", 0, 0, "system", "Shell execution via system()" },
        { "getenv(", 0, 0, "getenv", "Environment variable dependency via getenv()" },
        { "XDG_STATE_HOME", 0, 1, "xdg_state", "Persistent state file under XDG_STATE_HOME" },
        { "XDG_CONFIG_HOME", 0, 1, "xdg_config", "User config file under XDG_CONFIG_HOME" },
        { "/tmp/", 0, 1, "tmp_path", "Temporary path under /tmp/" },
        { ".managerc_", 0, 1, "managerc_dotfile", "Project-local .managerc_* file" },
        { "plugins.conf", 0, 1, "plugins_conf", "Plugin manifest file (plugins.conf)" },
        { "mkstemp(", 0, 0, "mkstemp", "Atomic disk file write via mkstemp()" },
        { "MOUSE_BUTTON_RIGHT", 0, 0, "mouse_right", "Right-click behavior added" },
        { "MOUSE_BUTTON_MIDDLE", 0, 0, "mouse_middle", "Middle-click behavior added" },
        { "app_set_clipboard", 1, 0, "clipboard", "Clipboard write added" },
        { "PlayerPrefs.", 0, 0, "player_prefs", "Persistent PlayerPrefs setting access" },
        { "File.Write", 0, 0, "file_write", "Disk file write via File.Write*" },
        { "persistentDataPath", 0, 0, "persistent_data", "Persistent data directory access" },
        { "UnityWebRequest", 0, 0, "web_request", "Network request via UnityWebRequest" },
        { "HttpClient", 1, 0, "http_client", "Network request via HttpClient" },
    };
    int looks_like_table_row = (raw_length >= 3 && raw_line[0] == '{' &&
                                (raw_line[1] == '"' || (raw_line[1] == ' ' && raw_line[2] == '"')));
    int looks_like_ui_string = (raw_length >= 1 && raw_line[0] == '"') ||
                               contains_ci(code_line, code_length, "tooltip") ||
                               contains_ci(code_line, code_length, "fprintf(") ||
                               contains_ci(code_line, code_length, "printf(") ||
                               contains_ci(code_line, code_length, "msg =") ||
                               contains_ci(code_line, code_length, "strcpy(next.status");
    for (usize index = 0; index < sizeof(patterns) / sizeof(patterns[0]); ++index) {
        if (patterns[index].match_in_strings && (looks_like_table_row || looks_like_ui_string)) continue;
        const char *haystack = patterns[index].match_in_strings ? raw_line : code_line;
        usize haystack_length = patterns[index].match_in_strings ? raw_length : code_length;
        int matched = patterns[index].whole_word
                    ? contains_word(haystack, haystack_length, patterns[index].needle)
                    : (cstr_find(haystack, patterns[index].needle) != NULL);
        if (!matched) continue;
        cstr_fmt(out_key, 48, "%s", patterns[index].key);
        cstr_fmt(out_label, 80, "%s", patterns[index].label);
        return 1;
    }
    return 0;
}

static void flush_schema_summary(DecisionCollector *collector, SchemaFileSummary *summary) {
    if (!summary || !summary->path[0]) return;
    if (summary->structural_changes <= 0) {
        MemoryZero(summary, sizeof *summary);
        return;
    }

    char title[96];
    cstr_fmt(title, sizeof title, "ABI/state layout changed (+%d / -%d)",
             summary->added_lines, summary->removed_lines);
    collector_add(collector, PROJECT_DECISION_SCHEMA, PROJECT_DECISION_SEVERITY_HIGH,
                  summary->path, summary->first_line ? summary->first_line : 1u,
                  "schema_file", title,
                  summary->sample[0] ? summary->sample : summary->path);
    MemoryZero(summary, sizeof *summary);
}

static void record_added_cap(AddedCapSummary *summary, const char *path, unsigned line,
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

static void flush_added_caps(DecisionCollector *collector, AddedCapSummary *summary) {
    if (!summary || summary->count <= 0 || !summary->path[0]) return;
    if (summary->count == 1) {
        char title[96];
        cstr_fmt(title, sizeof title, "Hard limit added: %s = %s",
                 summary->first_name, summary->first_value);
        collector_add(collector, PROJECT_DECISION_CAP, PROJECT_DECISION_SEVERITY_MEDIUM,
                      summary->path, summary->first_line ? summary->first_line : 1u,
                      summary->first_name, title, summary->first_line_text);
    } else {
        char title[96];
        cstr_fmt(title, sizeof title, "%d limits added (%s, ...)",
                 summary->count, summary->first_name);
        collector_add(collector, PROJECT_DECISION_CAP, PROJECT_DECISION_SEVERITY_MEDIUM,
                      summary->path, summary->first_line ? summary->first_line : 1u,
                      "caps_grouped", title, summary->summary);
    }
    MemoryZero(summary, sizeof *summary);
}

static void parse_commit_trailers(const char *messages, usize length, DecisionCollector *collector) {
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
            if (!ascii_starts_with_ci(line, line_length, prefixes[kind])) continue;
            usize prefix_length = (usize)cstr_len(prefixes[kind]);
            char body[160];
            trim_copy(line + prefix_length, line_length - prefix_length, body, sizeof body);
            if (!body[0]) break;
            char title[96];
            cstr_fmt(title, sizeof title, "%s %s", prefixes[kind], body);
            char key[80];
            cstr_fmt(key, sizeof key, "trailer_%s_%s", prefixes[kind], body);
            collector_add(collector, PROJECT_DECISION_NOTE, PROJECT_DECISION_SEVERITY_MEDIUM,
                          "git-log", ++index_counter, key, title, body);
            break;
        }
        pos = (end < length) ? end + 1 : length;
    }
}

/* Format per line in .managerc_decisions:
 *   category | path:line | title | detail
 * or simply:
 *   path:line | title | detail */
static void parse_agent_notes(const char *notes, usize length, DecisionCollector *collector) {
    if (!notes || length == 0) return;
    usize pos = 0;
    unsigned line_number = 0;
    while (pos < length) {
        usize end = pos;
        while (end < length && notes[end] != '\n') end++;
        line_number++;
        char raw[384];
        trim_copy(notes + pos, end - pos, raw, sizeof raw);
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
            trim_copy(fields[0], (usize)cstr_len(fields[0]), first_clean, sizeof first_clean);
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
            trim_copy(fields[path_field], (usize)cstr_len(fields[path_field]), loc, sizeof loc);
            char *colon = (char *)cstr_find_last_char(loc, ':');
            if (colon && colon[1] >= '0' && colon[1] <= '9') {
                *colon = '\0';
                target_line = (unsigned)cstr_parse_u64_prefix(colon + 1, 10, NULL);
            }
            if (loc[0]) cstr_fmt(path, sizeof path, "%s", loc);
        }
        if (title_field >= 0 && fields[title_field]) {
            trim_copy(fields[title_field], (usize)cstr_len(fields[title_field]), title, sizeof title);
        }
        if (detail_field >= 0 && fields[detail_field]) {
            trim_copy(fields[detail_field], (usize)cstr_len(fields[detail_field]), detail, sizeof detail);
        }
        if (!title[0]) continue;
        collector_add(collector, category, PROJECT_DECISION_SEVERITY_MEDIUM,
                      path, target_line, title, title, detail);
    }
}

static int decision_priority_key(const ProjectDecision *item) {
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

static int decision_comes_before(const ProjectDecision *left, const ProjectDecision *right) {
    int left_priority = decision_priority_key(left);
    int right_priority = decision_priority_key(right);
    if (left_priority != right_priority) return left_priority > right_priority;
    int path_order = cstr_cmp(left->path, right->path);
    if (path_order != 0) return path_order < 0;
    if (left->line != right->line) return left->line < right->line;
    return left->fingerprint < right->fingerprint;
}

/* Iterative insertion sort over bounded collector/inbox arrays (<= 256 elements). */
static void sort_decisions(ProjectDecision *items, int count) {
    for (int index = 1; index < count; ++index) {
        ProjectDecision value = items[index];
        int slot = index - 1;
        while (slot >= 0 && decision_comes_before(&value, &items[slot])) {
            items[slot + 1] = items[slot];
            slot--;
        }
        items[slot + 1] = value;
    }
}

enum {
    DECISION_VENDOR_DEPS_MAX = 32,
    DECISION_MANIFEST_DEPS_MAX = 32,
};

typedef struct {
    char dep_root[128];
    char first_path[128];
    int added_files;
    int removed_files;
    unsigned added_lines;
    unsigned removed_lines;
    u64 added_bytes;
    u64 removed_bytes;
    int has_readme_desc;
    char description[160];
} VendorDepSummary;

typedef struct {
    char token[64];
    unsigned line;
} ManifestDepToken;

static int extract_vendor_dep_root(const char *path, char out_root[128]) {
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

static int is_dep_manifest_file(const char *path) {
    if (!path || !*path) return 0;
    const char *base = cstr_find_last_char(path, '/');
    base = base ? base + 1 : path;
    if (!cstr_cmp(base, "Makefile") || !cstr_cmp(base, "CMakeLists.txt") ||
        !cstr_cmp(base, "meson.build") || !cstr_cmp(base, "package.json") ||
        !cstr_cmp(base, "Cargo.toml") || !cstr_cmp(base, "go.mod") ||
        !cstr_cmp(base, "pyproject.toml") || !cstr_cmp(base, "requirements.txt") ||
        !cstr_cmp(path, "Packages/manifest.json") || path_ends_with(base, ".csproj")) {
        return 1;
    }
    return 0;
}

static int is_readme_path(const char *path) {
    const char *base = cstr_find_last_char(path, '/');
    base = base ? base + 1 : path;
    return ascii_starts_with_ci(base, (usize)cstr_len(base), "readme");
}

static int is_useful_description_line(const char *text) {
    usize length = (usize)cstr_len(text);
    if (length < 12) return 0;
    /* Skip URLs, markdown badges/links/fences, license boilerplate, and raw code. */
    if (text[0] == '!' || text[0] == '[' || text[0] == '`' || text[0] == '=' ||
        text[0] == '-' || text[0] == '<' || text[0] == '#' || text[0] == '{' ||
        text[0] == '}') {
        return 0;
    }
    if (contains_ci(text, length, "copyright") ||
        contains_ci(text, length, "permission is hereby") ||
        contains_ci(text, length, "spdx-license") ||
        contains_ci(text, length, "all rights reserved") ||
        contains_ci(text, length, "http://") ||
        contains_ci(text, length, "https://") ||
        contains_ci(text, length, "#include") ||
        contains_ci(text, length, "#ifndef") ||
        contains_ci(text, length, "#define") ||
        contains_ci(text, length, "pragma once")) {
        return 0;
    }
    int letters = 0;
    for (usize index = 0; index < length; ++index) {
        u8 ch = (u8)text[index];
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')) letters++;
    }
    return letters >= 10;
}

static void extract_sentence_from_line(const char *raw, usize raw_length,
                                       char out[160]) {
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
    trim_copy(raw + pos, end - pos, cleaned, sizeof cleaned);
    if (!is_useful_description_line(cleaned)) return;
    /* Cap at the end of the first sentence if a period + space appears after 24 chars. */
    usize len = (usize)cstr_len(cleaned);
    for (usize index = 24; index + 1 < len; ++index) {
        if (cleaned[index] == '.' && cleaned[index + 1] == ' ') {
            cleaned[index + 1] = '\0';
            break;
        }
    }
    cstr_fmt(out, 160, "%s", cleaned);
}

static void read_vendor_readme_sentence(const char *repo_root, const char *dep_root,
                                        char out[160]) {
    out[0] = '\0';
    if (!repo_root || !*repo_root || !dep_root || !*dep_root) return;
    static const char *const candidates[] = {
        "README.md", "readme.md", "README.txt", "README", "Readme.md",
    };
    char path[OS_PATH_MAX];
    char buffer[4096];
    usize total = 0;
    b32 loaded = 0;
    for (usize index = 0; index < sizeof(candidates) / sizeof(candidates[0]); ++index) {
        StrBuf psb = sb_from_buf(path, sizeof(path));
        sb_cstr(&psb, repo_root);
        sb_char(&psb, '/');
        sb_cstr(&psb, dep_root);
        sb_char(&psb, '/');
        sb_cstr(&psb, candidates[index]);
        if (psb.len + 1 >= psb.cap) continue;
        if (os_file_read_prefix(path, buffer, sizeof(buffer) - 1, &total, NULL)) {
            loaded = 1;
            break;
        }
    }
    if (!loaded) {
        /* Single-file library (e.g. third_party/spall.h): inspect top comment block. */
        StrBuf psb = sb_from_buf(path, sizeof(path));
        sb_cstr(&psb, repo_root);
        sb_char(&psb, '/');
        sb_cstr(&psb, dep_root);
        if (psb.len + 1 >= psb.cap) return;
        if (!os_file_read_prefix(path, buffer, sizeof(buffer) - 1, &total, NULL)) return;
    }
    buffer[total] = '\0';

    usize pos = 0;
    int scanned_lines = 0;
    while (pos < total && scanned_lines < 48) {
        usize end = pos;
        while (end < total && buffer[end] != '\n') end++;
        extract_sentence_from_line(buffer + pos, end - pos, out);
        if (out[0]) return;
        pos = (end < total) ? end + 1 : total;
        scanned_lines++;
    }
}

static void format_dep_stats(unsigned lines, u64 bytes, char out[48]) {
    char lines_str[24];
    char bytes_str[24];
    if (lines >= 1000u) {
        cstr_fmt(lines_str, sizeof lines_str, "%.1fk ln", (double)lines / 1000.0);
    } else {
        cstr_fmt(lines_str, sizeof lines_str, "%u ln", lines);
    }
    if (bytes >= 1024ULL * 1024ULL) {
        cstr_fmt(bytes_str, sizeof bytes_str, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        cstr_fmt(bytes_str, sizeof bytes_str, "%.1f KB", (double)bytes / 1024.0);
    } else {
        cstr_fmt(bytes_str, sizeof bytes_str, "%llu B", bytes);
    }
    cstr_fmt(out, 48, "%s, %s", lines_str, bytes_str);
}

static VendorDepSummary *find_or_add_vendor_dep(VendorDepSummary deps[DECISION_VENDOR_DEPS_MAX],
                                                int *count, const char *dep_root,
                                                const char *first_path) {
    for (int index = 0; index < *count; ++index) {
        if (cstr_cmp(deps[index].dep_root, dep_root) == 0) return &deps[index];
    }
    if (*count >= DECISION_VENDOR_DEPS_MAX) return NULL;
    VendorDepSummary *entry = &deps[(*count)++];
    MemoryZero(entry, sizeof *entry);
    cstr_fmt(entry->dep_root, sizeof entry->dep_root, "%s", dep_root);
    cstr_fmt(entry->first_path, sizeof entry->first_path, "%s", first_path);
    return entry;
}

static void add_manifest_dep_token(ManifestDepToken list[DECISION_MANIFEST_DEPS_MAX],
                                   int *count, const char *token, unsigned line) {
    if (!token || !*token || *count >= DECISION_MANIFEST_DEPS_MAX) return;
    for (int index = 0; index < *count; ++index) {
        if (cstr_cmp(list[index].token, token) == 0) return;
    }
    cstr_fmt(list[*count].token, sizeof list[*count].token, "%s", token);
    list[*count].line = line;
    (*count)++;
}

static void collect_manifest_tokens(const char *path, const char *line, usize length,
                                    unsigned line_number,
                                    ManifestDepToken list[DECISION_MANIFEST_DEPS_MAX],
                                    int *count) {
    if (is_comment_only_line(line, length)) return;
    const char *base = cstr_find_last_char(path, '/');
    base = base ? base + 1 : path;

    if (!cstr_cmp(base, "Makefile") || !cstr_cmp(base, "CMakeLists.txt") || !cstr_cmp(base, "meson.build")) {
        /* Scan for -l<lib> linker flags and find_package(<Pkg>). */
        for (usize index = 0; index + 2 < length; ++index) {
            if (line[index] == '-' && line[index + 1] == 'l' &&
                (index == 0 || line[index - 1] == ' ' || line[index - 1] == '\t' || line[index - 1] == '=') &&
                is_identifier_start(line[index + 2])) {
                usize start = index;
                usize end = index + 2;
                while (end < length && (is_identifier_char(line[end]) || line[end] == '-' || line[end] == '+')) end++;
                char token[64];
                usize tlen = end - start;
                if (tlen >= 3 && tlen < sizeof token) {
                    MemoryCopy(token, line + start, tlen);
                    token[tlen] = '\0';
                    add_manifest_dep_token(list, count, token, line_number);
                }
                index = end;
            }
        }
        const char *fp = cstr_find(line, "find_package(");
        if (fp) {
            const char *p = fp + 13;
            while (*p == ' ' || *p == '\t') p++;
            const char *start = p;
            while (*p && (is_identifier_char(*p) || *p == '-' || *p == '.')) p++;
            usize tlen = (usize)(p - start);
            if (tlen >= 2 && tlen < 64) {
                char token[64];
                MemoryCopy(token, start, tlen);
                token[tlen] = '\0';
                add_manifest_dep_token(list, count, token, line_number);
            }
        }
        return;
    }

    if (!cstr_cmp(base, "package.json") || !cstr_cmp(path, "Packages/manifest.json")) {
        /* Match `"package-name": "version"` entries. */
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
                    add_manifest_dep_token(list, count, token, line_number);
                }
            }
        }
        return;
    }

    if (!cstr_cmp(base, "requirements.txt") || !cstr_cmp(base, "Cargo.toml")) {
        usize pos = 0;
        while (pos < length && (line[pos] == ' ' || line[pos] == '\t')) pos++;
        if (pos < length && is_identifier_start(line[pos])) {
            usize start = pos;
            while (pos < length && (is_identifier_char(line[pos]) || line[pos] == '-' || line[pos] == '.')) pos++;
            usize tlen = pos - start;
            if (tlen >= 2 && tlen < 64 && pos < length &&
                (line[pos] == '=' || line[pos] == '>' || line[pos] == '<' || line[pos] == ' ')) {
                char token[64];
                MemoryCopy(token, line + start, tlen);
                token[tlen] = '\0';
                if (cstr_cmp(token, "name") && cstr_cmp(token, "version") && cstr_cmp(token, "edition")) {
                    add_manifest_dep_token(list, count, token, line_number);
                }
            }
        }
    }
}

static void flush_manifest_deps(DecisionCollector *collector, const char *path,
                                ManifestDepToken added[DECISION_MANIFEST_DEPS_MAX], int added_count,
                                ManifestDepToken removed[DECISION_MANIFEST_DEPS_MAX], int removed_count) {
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
        collector_add(collector, PROJECT_DECISION_DEP, PROJECT_DECISION_SEVERITY_HIGH,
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
        collector_add(collector, PROJECT_DECISION_DEP, PROJECT_DECISION_SEVERITY_HIGH,
                      path, removed[index].line ? removed[index].line : 1u, key, title, path);
    }
}

static void flush_vendor_deps(DecisionCollector *collector, const char *repo_root,
                              VendorDepSummary deps[DECISION_VENDOR_DEPS_MAX], int count) {
    for (int index = 0; index < count; ++index) {
        VendorDepSummary *dep = &deps[index];
        int is_added = (dep->added_files > 0 && dep->added_lines >= dep->removed_lines);
        int is_removed = (dep->removed_files > 0 && dep->added_files == 0);
        if (!is_added && !is_removed) continue;

        if (is_added && !dep->has_readme_desc && repo_root && *repo_root) {
            char disk_desc[160];
            read_vendor_readme_sentence(repo_root, dep->dep_root, disk_desc);
            if (disk_desc[0]) {
                cstr_fmt(dep->description, sizeof dep->description, "%s", disk_desc);
            }
        }

        char stats[48];
        if (is_added) format_dep_stats(dep->added_lines, dep->added_bytes, stats);
        else format_dep_stats(dep->removed_lines, dep->removed_bytes, stats);

        char title[96];
        cstr_fmt(title, sizeof title, "Dependency %s: %s (%s)",
                 is_added ? "added" : "removed", dep->dep_root, stats);
        char detail[160];
        if (dep->description[0]) {
            cstr_fmt(detail, sizeof detail, "%s", dep->description);
        } else {
            cstr_fmt(detail, sizeof detail, "%d %s %s (%s)",
                     is_added ? dep->added_files : dep->removed_files,
                     (is_added ? dep->added_files : dep->removed_files) == 1 ? "file" : "files",
                     is_added ? "added" : "removed", stats);
        }
        char key[144];
        cstr_fmt(key, sizeof key, "vendor_%s_%s", is_added ? "add" : "rem", dep->dep_root);
        collector_add(collector, PROJECT_DECISION_DEP, PROJECT_DECISION_SEVERITY_HIGH,
                      dep->first_path[0] ? dep->first_path : dep->dep_root, 1u,
                      key, title, detail);
    }
}

static int decision_scan_diff_at(const char *repo_root,
                                 const char *diff_text, usize diff_length,
                                 const char *commit_messages, usize commit_messages_length,
                                 const char *agent_notes, usize agent_notes_length,
                                 ProjectDecision *out_decisions, int max_decisions,
                                 int *out_total_found) {
    if (out_total_found) *out_total_found = 0;
    if (!out_decisions || max_decisions <= 0) return 0;

    Scratch sc = scratch_begin(NULL, 0);
    DecisionCollector *collector = scratch_push_array_zero(sc.arena, DecisionCollector, 1);
    if (!collector) {
        scratch_end(sc);
        return 0;
    }

    parse_agent_notes(agent_notes, agent_notes_length, collector);
    parse_commit_trailers(commit_messages, commit_messages_length, collector);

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
    VendorDepSummary *active_vendor_dep = NULL;

    SchemaFileSummary schema_summary;
    MemoryZero(&schema_summary, sizeof schema_summary);
    AddedCapSummary cap_summary;
    MemoryZero(&cap_summary, sizeof cap_summary);

    VendorDepSummary *vendor_deps = scratch_push_array_zero(sc.arena, VendorDepSummary, DECISION_VENDOR_DEPS_MAX);
    int vendor_dep_count = 0;
    ManifestDepToken manifest_added[DECISION_MANIFEST_DEPS_MAX];
    ManifestDepToken manifest_removed[DECISION_MANIFEST_DEPS_MAX];
    int manifest_added_count = 0;
    int manifest_removed_count = 0;

    RemovedConstant hunk_removed[DECISION_HUNK_REMOVED_MAX];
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

        if (length >= 11 && MemoryMatch(line, "diff --git ", 11)) {
            if (hunk_removed_assertions > hunk_added_assertions && current_path[0]) {
                char title[96];
                cstr_fmt(title, sizeof title, "Test assertions removed (-%d / +%d)",
                         hunk_removed_assertions, hunk_added_assertions);
                collector_add(collector, PROJECT_DECISION_TEST, PROJECT_DECISION_SEVERITY_HIGH,
                              current_path, hunk_removed_assert_line ? hunk_removed_assert_line : 1u,
                              "removed_assert", title, hunk_removed_assert_sample);
            }
            flush_schema_summary(collector, &schema_summary);
            flush_added_caps(collector, &cap_summary);
            if (file_is_manifest && current_path[0]) {
                flush_manifest_deps(collector, current_path,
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

        if (length >= 6 && MemoryMatch(line, "--- a/", 6)) {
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

        if (length >= 6 && MemoryMatch(line, "+++ b/", 6)) {
            usize path_length = length - 6;
            if (path_length >= sizeof current_path) path_length = sizeof current_path - 1;
            MemoryCopy(current_path, line + 6, path_length);
            current_path[path_length] = '\0';
            file_is_deleted = 0;
            file_is_readme = is_readme_path(current_path);
            file_is_manifest = is_dep_manifest_file(current_path);

            char dep_root[128];
            if (vendor_deps && extract_vendor_dep_root(current_path, dep_root)) {
                active_vendor_dep = find_or_add_vendor_dep(vendor_deps, &vendor_dep_count,
                                                           dep_root, current_path);
                if (active_vendor_dep && file_is_new) active_vendor_dep->added_files++;
                /* Summarize vendored code as one DEP card rather than scanning internal library lines. */
                skip_file = 1;
                continue;
            }

            skip_file = file_is_manifest ? 0 : is_doc_or_data_file(current_path);
            file_is_test = is_test_file(current_path);
            file_is_schema = is_schema_or_public_file(current_path);
            if (file_is_schema) {
                MemoryZero(&schema_summary, sizeof schema_summary);
                cstr_fmt(schema_summary.path, sizeof schema_summary.path, "%s", current_path);
            }
            continue;
        }

        if (length >= 4 && MemoryMatch(line, "+++ ", 4)) {
            file_is_deleted = (length >= 13 && MemoryMatch(line, "+++ /dev/null", 13));
            if (file_is_deleted && old_path[0]) {
                cstr_fmt(current_path, sizeof current_path, "%s", old_path);
                file_is_readme = is_readme_path(current_path);
                char dep_root[128];
                if (vendor_deps && extract_vendor_dep_root(current_path, dep_root)) {
                    active_vendor_dep = find_or_add_vendor_dep(vendor_deps, &vendor_dep_count,
                                                               dep_root, current_path);
                    if (active_vendor_dep) active_vendor_dep->removed_files++;
                }
            } else {
                current_path[0] = '\0';
            }
            skip_file = 1;
            continue;
        }

        if (length >= 2 && line[0] == '@' && line[1] == '@') {
            if (hunk_removed_assertions > hunk_added_assertions && current_path[0]) {
                char title[96];
                cstr_fmt(title, sizeof title, "Test assertions removed (-%d / +%d)",
                         hunk_removed_assertions, hunk_added_assertions);
                collector_add(collector, PROJECT_DECISION_TEST, PROJECT_DECISION_SEVERITY_HIGH,
                              current_path, hunk_removed_assert_line ? hunk_removed_assert_line : 1u,
                              "removed_assert", title, hunk_removed_assert_sample);
            }
            hunk_removed_count = 0;
            hunk_removed_assertions = 0;
            hunk_added_assertions = 0;
            hunk_removed_assert_line = 0;
            hunk_removed_assert_sample[0] = '\0';
            parse_hunk_new_line(line, length, &current_line);
            continue;
        }

        /* Track line count, byte size, and README/header description for vendored dependencies. */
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
                    extract_sentence_from_line(vbody, vlen, candidate);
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
                    extract_sentence_from_line(vbody, vlen, candidate);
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
                collect_manifest_tokens(current_path, body, body_length,
                                        current_line > 0 ? current_line : 1u,
                                        manifest_removed, &manifest_removed_count);
                continue;
            }
            if (file_is_schema && !is_comment_only_line(body, body_length)) {
                schema_summary.removed_lines++;
                if (is_structural_schema_line(body, body_length)) {
                    schema_summary.structural_changes++;
                }
            }
            if (hunk_removed_count < DECISION_HUNK_REMOVED_MAX && !is_comment_only_line(body, body_length)) {
                char name[64];
                char value[64];
                if (extract_cap_constant(body, body_length, name, value)) {
                    RemovedConstant *slot = &hunk_removed[hunk_removed_count++];
                    cstr_fmt(slot->identifier, sizeof slot->identifier, "%s", name);
                    cstr_fmt(slot->value, sizeof slot->value, "%s", value);
                    slot->line = current_line;
                }
            }
            if (file_is_test && is_assertion_line(body, body_length)) {
                hunk_removed_assertions++;
                if (!hunk_removed_assert_sample[0]) {
                    hunk_removed_assert_line = current_line;
                    trim_copy(body, body_length, hunk_removed_assert_sample, sizeof hunk_removed_assert_sample);
                }
            }
            continue;
        }

        if (prefix != '+') continue;
        if (length >= 3 && line[1] == '+' && line[2] == '+') continue;

        unsigned line_number = current_line > 0 ? current_line : 1u;
        current_line++;

        if (file_is_manifest) {
            collect_manifest_tokens(current_path, body, body_length, line_number,
                                    manifest_added, &manifest_added_count);
            continue;
        }

        char trimmed[160];
        trim_copy(body, body_length, trimmed, sizeof trimmed);
        if (!trimmed[0]) continue;

        if (file_is_schema && !is_comment_only_line(body, body_length)) {
            schema_summary.added_lines++;
            if (is_structural_schema_line(body, body_length)) {
                schema_summary.structural_changes++;
                if (!schema_summary.first_line) schema_summary.first_line = line_number;
                if (!schema_summary.sample[0]) {
                    cstr_fmt(schema_summary.sample, sizeof schema_summary.sample, "%s", trimmed);
                }
            }
        }

        if (file_is_test && is_assertion_line(body, body_length)) {
            hunk_added_assertions++;
        }

        char code_only[160];
        strip_string_literals(trimmed, (usize)cstr_len(trimmed), code_only, sizeof code_only);
        usize code_length = (usize)cstr_len(code_only);
        int comment_line = is_comment_only_line(body, body_length);

        /* 1. Suppressed warnings, skipped tests, or deferred work markers. */
        if (contains_ci(code_only, code_length, "no_sanitize") ||
            contains_ci(code_only, code_length, "diagnostic ignored") ||
            contains_ci(code_only, code_length, "unittest.skip") ||
            contains_ci(code_only, code_length, "pytest.mark.skip")) {
            collector_add(collector, PROJECT_DECISION_TEST, PROJECT_DECISION_SEVERITY_HIGH,
                          current_path, line_number, "check_suppressed",
                          "Check or warning suppressed", trimmed);
        } else if (comment_line &&
                   (contains_word(trimmed, (usize)cstr_len(trimmed), "HACK") ||
                    contains_word(trimmed, (usize)cstr_len(trimmed), "FIXME") ||
                    contains_word(trimmed, (usize)cstr_len(trimmed), "XXX"))) {
            collector_add(collector, PROJECT_DECISION_TEST, PROJECT_DECISION_SEVERITY_MEDIUM,
                          current_path, line_number, trimmed,
                          "Temporary workaround marker added", trimmed);
        }

        if (comment_line) continue;

        /* 2. New or changed hard caps, limits, timeouts, and buffer sizes. */
        char cap_name[64];
        char cap_value[64];
        if (!file_is_test && extract_cap_constant(body, body_length, cap_name, cap_value)) {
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
                collector_add(collector, PROJECT_DECISION_CAP, PROJECT_DECISION_SEVERITY_HIGH,
                              current_path, line_number, cap_name, title, detail);
            } else if (!previous_value && !is_trivial_zero_or_one(cap_value) &&
                       (file_is_schema || !is_internal_scratch_cap(cap_name))) {
                record_added_cap(&cap_summary, current_path, line_number,
                                 cap_name, cap_value, trimmed);
            }
        }

        /* 3. Silent overflow drops or broad exception swallowing. */
        if (!file_is_test) {
            if (has_capacity_overflow_guard(code_only, code_length)) {
                collector_add(collector, PROJECT_DECISION_FALLBACK, PROJECT_DECISION_SEVERITY_MEDIUM,
                              current_path, line_number, "capacity_drop",
                              "Silent drop/truncation on capacity guard", trimmed);
            } else if (contains_ci(code_only, code_length, "except:") ||
                       contains_ci(code_only, code_length, "except Exception") ||
                       contains_ci(code_only, code_length, "catch (Exception") ||
                       contains_ci(code_only, code_length, "catch (System.Exception") ||
                       contains_ci(code_only, code_length, "catch {")) {
                collector_add(collector, PROJECT_DECISION_FALLBACK, PROJECT_DECISION_SEVERITY_HIGH,
                              current_path, line_number, "broad_catch",
                              "Broad exception handler added", trimmed);
            }
        }

        /* 4. External footprint: files, subprocesses, env vars, bindings. */
        if (!file_is_test) {
            char fp_key[48];
            char fp_label[80];
            if (detect_footprint_symbol(trimmed, (usize)cstr_len(trimmed), code_only, code_length,
                                        fp_key, fp_label)) {
                unsigned char severity = (!cstr_cmp(fp_key, "popen") || !cstr_cmp(fp_key, "system") ||
                                          !cstr_cmp(fp_key, "tmp_path"))
                                       ? PROJECT_DECISION_SEVERITY_HIGH
                                       : PROJECT_DECISION_SEVERITY_INFO;
                collector_add(collector, PROJECT_DECISION_FOOTPRINT, severity,
                              current_path, line_number, fp_key, fp_label, trimmed);
            }
        }
    }

    if (hunk_removed_assertions > hunk_added_assertions && current_path[0]) {
        char title[96];
        cstr_fmt(title, sizeof title, "Test assertions removed (-%d / +%d)",
                 hunk_removed_assertions, hunk_added_assertions);
        collector_add(collector, PROJECT_DECISION_TEST, PROJECT_DECISION_SEVERITY_HIGH,
                      current_path, hunk_removed_assert_line ? hunk_removed_assert_line : 1u,
                      "removed_assert", title, hunk_removed_assert_sample);
    }
    flush_schema_summary(collector, &schema_summary);
    flush_added_caps(collector, &cap_summary);
    if (file_is_manifest && current_path[0]) {
        flush_manifest_deps(collector, current_path,
                            manifest_added, manifest_added_count,
                            manifest_removed, manifest_removed_count);
    }
    if (vendor_deps) {
        flush_vendor_deps(collector, repo_root, vendor_deps, vendor_dep_count);
    }

    sort_decisions(collector->items, collector->count);
    int copy_count = collector->count < max_decisions ? collector->count : max_decisions;
    if (copy_count > 0) {
        MemoryCopy(out_decisions, collector->items, (usize)copy_count * sizeof(ProjectDecision));
    }
    if (out_total_found) *out_total_found = collector->total_found;
    scratch_end(sc);
    return copy_count;
}

int decision_scan_diff(const char *diff_text, usize diff_length,
                       const char *commit_messages, usize commit_messages_length,
                       const char *agent_notes, usize agent_notes_length,
                       ProjectDecision *out_decisions, int max_decisions,
                       int *out_total_found) {
    return decision_scan_diff_at(NULL, diff_text, diff_length,
                                 commit_messages, commit_messages_length,
                                 agent_notes, agent_notes_length,
                                 out_decisions, max_decisions, out_total_found);
}

void decision_apply_triage_store(ProjectDecision *decisions, int count,
                                 const ProjectDecisionStore *store,
                                 int *out_pending, int *out_accepted,
                                 int *out_locked, int *out_rejected,
                                 int *out_explain) {
    int pending = 0;
    int accepted = 0;
    int locked = 0;
    int rejected = 0;
    int explain = 0;
    for (int index = 0; index < count; ++index) {
        ProjectDecision *item = &decisions[index];
        item->status = PROJECT_DECISION_PENDING;
        item->note[0] = '\0';
        if (store) {
            for (int entry_index = 0; entry_index < store->entry_count; ++entry_index) {
                if (store->entries[entry_index].fingerprint == item->fingerprint) {
                    item->status = store->entries[entry_index].status;
                    cstr_fmt(item->note, sizeof item->note, "%s", store->entries[entry_index].note);
                    break;
                }
            }
        }
        if (item->status == PROJECT_DECISION_ACCEPTED) accepted++;
        else if (item->status == PROJECT_DECISION_LOCKED) locked++;
        else if (item->status == PROJECT_DECISION_REJECTED) rejected++;
        else if (item->status == PROJECT_DECISION_EXPLAIN) explain++;
        else pending++;
    }
    sort_decisions(decisions, count);
    if (out_pending) *out_pending = pending;
    if (out_accepted) *out_accepted = accepted;
    if (out_locked) *out_locked = locked;
    if (out_rejected) *out_rejected = rejected;
    if (out_explain) *out_explain = explain;
}

static int run_git_command(const char *root, char *const argv[],
                           char **out_buffer, usize *out_length,
                           usize max_bytes, int timeout_ms) {
    static const char *const git_env[] = {
        "GIT_TERMINAL_PROMPT=0",
        "GIT_OPTIONAL_LOCKS=0",
        NULL
    };
    u8 *buf = NULL;
    usize len = 0;
    i32 exit_code = -1;
    if (!os_exec_capture(root, (const char *const *)argv, git_env,
                         (u32)(timeout_ms > 0 ? timeout_ms : 1000),
                         max_bytes, &buf, &len, &exit_code)) {
        *out_buffer = NULL;
        *out_length = 0;
        return -1;
    }
    if (exit_code != 0) {
        os_mem_free(buf);
        *out_buffer = NULL;
        *out_length = 0;
        return -1;
    }
    *out_buffer = (char *)buf;
    *out_length = len;
    return 0;
}

static int git_verify_revision(const char *root, const char *revision, char out_short[48]) {
    if (out_short) out_short[0] = '\0';
    if (!root || !*root || !revision || !*revision) return 0;
    char *argv[] = {
        "git", "--no-optional-locks", "rev-parse", "--verify", "--short=12",
        (char *)revision, NULL
    };
    char *output = NULL;
    usize length = 0;
    if (run_git_command(root, argv, &output, &length, 256, 1500) != 0) return 0;
    if (out_short) trim_copy(output, length, out_short, 48);
    os_mem_free(output);
    return !out_short || out_short[0] != '\0';
}

static void read_agent_notes_file(const char *root, char **out_buffer, usize *out_length) {
    *out_buffer = NULL;
    *out_length = 0;
    if (!root || !*root) return;
    char path[OS_PATH_MAX];
    StrBuf psb = sb_from_buf(path, sizeof(path));
    sb_cstr(&psb, root);
    sb_cstr(&psb, "/.managerc_decisions");
    if (psb.len + 1 >= psb.cap) return;
    usize total = 0;
    u8 *buffer = os_file_read_alloc(path, DECISION_NOTES_MAX_BYTES, &total);
    if (!buffer || total == 0) {
        os_mem_free(buffer);
        return;
    }
    *out_buffer = (char *)buffer;
    *out_length = total;
}

static void run_decision_scan(const char *root, int scope, const char *checkpoint,
                              DecisionSnapshot *out_snapshot) {
    fastc_prof_begin("decision_scan");
    MemoryZero(out_snapshot, sizeof *out_snapshot);
    cstr_fmt(out_snapshot->root, sizeof out_snapshot->root, "%s", root ? root : "");
    out_snapshot->scope = scope;
    cstr_fmt(out_snapshot->checkpoint, sizeof out_snapshot->checkpoint, "%s",
             checkpoint ? checkpoint : "");

    char *notes_buffer = NULL;
    usize notes_length = 0;
    read_agent_notes_file(root, &notes_buffer, &notes_length);

    int has_head = git_verify_revision(root, "HEAD", out_snapshot->head_revision);
    char *diff_buffer = NULL;
    usize diff_length = 0;
    char *log_buffer = NULL;
    usize log_length = 0;

    if (has_head) {
        char base_revision[64] = "";
        int use_show_head = 0;
        int effective_scope = scope;

        if (effective_scope == PROJECT_DECISION_SCOPE_CHECKPOINT) {
            if (checkpoint && *checkpoint && git_verify_revision(root, checkpoint, NULL)) {
                cstr_fmt(base_revision, sizeof base_revision, "%s", checkpoint);
            } else {
                effective_scope = PROJECT_DECISION_SCOPE_LAST_5;
            }
        }

        if (effective_scope == PROJECT_DECISION_SCOPE_WORKING) {
            cstr_fmt(base_revision, sizeof base_revision, "HEAD");
        } else if (effective_scope == PROJECT_DECISION_SCOPE_LAST_COMMIT) {
            if (git_verify_revision(root, "HEAD~1", NULL)) {
                cstr_fmt(base_revision, sizeof base_revision, "HEAD~1");
            } else {
                use_show_head = 1;
            }
            char *log_argv[] = {
                "git", "--no-optional-locks", "log", "-n", "1", "--format=%B", NULL
            };
            run_git_command(root, log_argv, &log_buffer, &log_length,
                            DECISION_LOG_MAX_BYTES, 2000);
        } else if (effective_scope == PROJECT_DECISION_SCOPE_LAST_5) {
            char *rev_argv[] = {
                "git", "--no-optional-locks", "rev-list", "--first-parent", "--max-count=6", "HEAD", NULL
            };
            char *rev_output = NULL;
            usize rev_length = 0;
            if (run_git_command(root, rev_argv, &rev_output, &rev_length, 1024, 1500) == 0 &&
                rev_length > 0) {
                int line_count = 0;
                char last_sha[64] = "";
                usize scan = 0;
                while (scan < rev_length) {
                    usize line_end = scan;
                    while (line_end < rev_length && rev_output[line_end] != '\n') line_end++;
                    char line_sha[64];
                    trim_copy(rev_output + scan, line_end - scan, line_sha, sizeof line_sha);
                    if (line_sha[0]) {
                        cstr_fmt(last_sha, sizeof last_sha, "%s", line_sha);
                        line_count++;
                    }
                    scan = (line_end < rev_length) ? line_end + 1 : rev_length;
                }
                if (line_count <= 1) use_show_head = 1;
                else cstr_fmt(base_revision, sizeof base_revision, "%s", last_sha);
                os_mem_free(rev_output);
            } else {
                use_show_head = 1;
            }
            char *log_argv[] = {
                "git", "--no-optional-locks", "log", "-n", "5", "--format=%B", NULL
            };
            run_git_command(root, log_argv, &log_buffer, &log_length,
                            DECISION_LOG_MAX_BYTES, 2000);
        } else if (effective_scope == PROJECT_DECISION_SCOPE_CHECKPOINT && base_revision[0]) {
            char range[112];
            cstr_fmt(range, sizeof range, "%s..HEAD", base_revision);
            char *log_argv[] = {
                "git", "--no-optional-locks", "log", "-n", "32", "--format=%B", range, NULL
            };
            run_git_command(root, log_argv, &log_buffer, &log_length,
                            DECISION_LOG_MAX_BYTES, 2000);
        }

        if (use_show_head) {
            char *show_argv[] = {
                "git", "--no-optional-locks", "show", "--no-ext-diff", "--no-color",
                "--format=", "-U1", "HEAD", NULL
            };
            run_git_command(root, show_argv, &diff_buffer, &diff_length,
                            DECISION_DIFF_MAX_BYTES, DECISION_CMD_TIMEOUT_MS);
        } else if (base_revision[0]) {
            char *diff_argv[] = {
                "git", "--no-optional-locks", "diff", "--no-ext-diff", "--no-color",
                "-U1", base_revision, NULL
            };
            run_git_command(root, diff_argv, &diff_buffer, &diff_length,
                            DECISION_DIFF_MAX_BYTES, DECISION_CMD_TIMEOUT_MS);
        }
    }

    if (diff_buffer && diff_length > 0) {
        usize copy_len = diff_length;
        if (copy_len > PROJECT_DECISION_RAW_DIFF_MAX) {
            copy_len = PROJECT_DECISION_RAW_DIFF_MAX;
            out_snapshot->raw_truncated = 1;
        }
        MemoryCopy(out_snapshot->raw_diff, diff_buffer, copy_len);
        out_snapshot->raw_diff[copy_len] = '\0';
        out_snapshot->raw_diff_len = (unsigned)copy_len;
    }
    if (log_buffer && log_length > 0) {
        usize copy_len = log_length;
        if (copy_len > PROJECT_DECISION_RAW_LOG_MAX) {
            copy_len = PROJECT_DECISION_RAW_LOG_MAX;
            out_snapshot->raw_truncated = 1;
        }
        MemoryCopy(out_snapshot->raw_log, log_buffer, copy_len);
        out_snapshot->raw_log[copy_len] = '\0';
        out_snapshot->raw_log_len = (unsigned)copy_len;
    }
    if (notes_buffer && notes_length > 0) {
        usize copy_len = notes_length;
        if (copy_len > PROJECT_DECISION_RAW_NOTES_MAX) {
            copy_len = PROJECT_DECISION_RAW_NOTES_MAX;
            out_snapshot->raw_truncated = 1;
        }
        MemoryCopy(out_snapshot->raw_notes, notes_buffer, copy_len);
        out_snapshot->raw_notes[copy_len] = '\0';
        out_snapshot->raw_notes_len = (unsigned)copy_len;
    }

    out_snapshot->count = decision_scan_diff_at(root, diff_buffer, diff_length,
                                                log_buffer, log_length,
                                                notes_buffer, notes_length,
                                                out_snapshot->items, PROJECT_DECISIONS_MAX,
                                                &out_snapshot->total_found);
    os_mem_free(diff_buffer);
    os_mem_free(log_buffer);
    os_mem_free(notes_buffer);
    fastc_prof_end();
}

static void decision_worker_job(const void *raw_req, void *user_ctx) {
    (void)user_ctx;
    const DecisionRequest *req = (const DecisionRequest *)raw_req;
    Scratch sc = scratch_begin(NULL, 0);
    DecisionSnapshot *local_snapshot = scratch_push_array_zero(sc.arena, DecisionSnapshot, 1);
    if (local_snapshot && req && req->root[0]) {
        run_decision_scan(req->root, req->scope, req->checkpoint, local_snapshot);
    }

    os_mutex_lock(decision_mutex);
    if (local_snapshot && req) {
        local_snapshot->sequence = req->generation;
        published_snapshot = *local_snapshot;
    }
    os_mutex_unlock(decision_mutex);
    scratch_end(sc);
}

static int decision_atexit_registered = 0;

static void ensure_decision_worker_started(void) {
    if (!decision_mutex) decision_mutex = os_mutex_create();
    if (!decision_worker) {
        decision_worker = os_worker_create("decision_worker", sizeof(DecisionRequest), decision_worker_job, NULL);
        if (decision_worker && !decision_atexit_registered) {
            decision_atexit_registered = 1;
            os_atexit(decision_service_shutdown);
        }
    }
}

void decision_service_set_root(const char *root, int scope, const char *checkpoint) {
    ensure_decision_worker_started();
    DecisionRequest req = {0};
    s8_copy_z(s8_from_cstr(root ? root : ""), req.root, sizeof(req.root));
    req.scope = (scope >= 0 && scope < PROJECT_DECISION_SCOPE_COUNT)
        ? scope : PROJECT_DECISION_SCOPE_LAST_5;
    s8_copy_z(s8_from_cstr(checkpoint ? checkpoint : ""), req.checkpoint, sizeof(req.checkpoint));
    os_mutex_lock(decision_mutex);
    s8_copy_z(s8_from_cstr(req.root), requested_root, sizeof(requested_root));
    req.generation = ++requested_generation;
    os_mutex_unlock(decision_mutex);
    os_worker_submit(decision_worker, &req);
}

void decision_service_request_refresh(int scope, const char *checkpoint) {
    if (!decision_mutex) return;
    DecisionRequest req = {0};
    os_mutex_lock(decision_mutex);
    if (!requested_root[0]) {
        os_mutex_unlock(decision_mutex);
        return;
    }
    s8_copy_z(s8_from_cstr(requested_root), req.root, sizeof(req.root));
    req.scope = (scope >= 0 && scope < PROJECT_DECISION_SCOPE_COUNT)
        ? scope : PROJECT_DECISION_SCOPE_LAST_5;
    s8_copy_z(s8_from_cstr(checkpoint ? checkpoint : ""), req.checkpoint, sizeof(req.checkpoint));
    req.generation = ++requested_generation;
    os_mutex_unlock(decision_mutex);
    ensure_decision_worker_started();
    os_worker_submit(decision_worker, &req);
}

int decision_service_has_update(u64 applied_sequence) {
    if (!decision_mutex) return 0;
    os_mutex_lock(decision_mutex);
    int updated = (published_snapshot.sequence > applied_sequence);
    os_mutex_unlock(decision_mutex);
    return updated;
}

void decision_service_apply(ProjectView *view, const ProjectDecisionStore *store,
                            u64 *applied_sequence) {
    if (!view) return;
    if (!decision_mutex) {
        view->decision_scanning = 0;
        return;
    }
    os_mutex_lock(decision_mutex);
    view->decision_scanning = os_worker_busy(decision_worker) ? 1 : 0;
    if (published_snapshot.sequence == 0 ||
        !s8_eq(s8_from_cstr(published_snapshot.root), s8_from_cstr(view->root))) {
        os_mutex_unlock(decision_mutex);
        return;
    }
    u64 sequence = published_snapshot.sequence;
    view->decision_scope = published_snapshot.scope;
    view->decision_count = published_snapshot.count;
    view->decision_total_found = published_snapshot.total_found;
    s8_copy_z(s8_from_cstr(published_snapshot.head_revision),
              view->decision_head, sizeof view->decision_head);
    if (store && store->checkpoint[0]) {
        s8_copy_z(s8_from_cstr(store->checkpoint),
                  view->decision_checkpoint, sizeof view->decision_checkpoint);
    } else {
        view->decision_checkpoint[0] = '\0';
    }
    if (published_snapshot.count > 0) {
        MemoryCopy(view->decisions, published_snapshot.items,
                   (usize)published_snapshot.count * sizeof(ProjectDecision));
    }
    if (published_snapshot.count < PROJECT_DECISIONS_MAX) {
        MemoryZero(&view->decisions[published_snapshot.count],
                   (usize)(PROJECT_DECISIONS_MAX - published_snapshot.count) * sizeof(ProjectDecision));
    }
    view->decision_raw_diff_len = published_snapshot.raw_diff_len;
    view->decision_raw_log_len = published_snapshot.raw_log_len;
    view->decision_raw_notes_len = published_snapshot.raw_notes_len;
    view->decision_raw_truncated = published_snapshot.raw_truncated;
    if (published_snapshot.raw_diff_len > 0) {
        MemoryCopy(view->decision_raw_diff, published_snapshot.raw_diff,
                   (usize)published_snapshot.raw_diff_len + 1);
    } else {
        view->decision_raw_diff[0] = '\0';
    }
    if (published_snapshot.raw_log_len > 0) {
        MemoryCopy(view->decision_raw_log, published_snapshot.raw_log,
                   (usize)published_snapshot.raw_log_len + 1);
    } else {
        view->decision_raw_log[0] = '\0';
    }
    if (published_snapshot.raw_notes_len > 0) {
        MemoryCopy(view->decision_raw_notes, published_snapshot.raw_notes,
                   (usize)published_snapshot.raw_notes_len + 1);
    } else {
        view->decision_raw_notes[0] = '\0';
    }
    os_mutex_unlock(decision_mutex);

    decision_apply_triage_store(view->decisions, view->decision_count, store,
                                &view->decision_pending_count,
                                &view->decision_accepted_count,
                                &view->decision_locked_count,
                                &view->decision_rejected_count,
                                &view->decision_explain_count);
    if (applied_sequence && sequence > *applied_sequence) {
        *applied_sequence = sequence;
    }
}

int decision_service_sync(int timeout_milliseconds) {
    if (!decision_worker) return 1;
    return os_worker_wait_timeout(decision_worker, (u32)(timeout_milliseconds > 0 ? timeout_milliseconds : 1)) ? 1 : 0;
}

void decision_service_shutdown(void) {
    if (decision_worker) {
        os_worker_destroy(decision_worker);
        decision_worker = NULL;
    }
    if (decision_mutex) {
        os_mutex_destroy(decision_mutex);
        decision_mutex = NULL;
    }
}
