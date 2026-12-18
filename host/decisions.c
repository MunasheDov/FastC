#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "decisions.h"
#include "fastc_prof.h"

#include <ctype.h>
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
    unsigned long long sequence;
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

static pthread_mutex_t decision_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t decision_request_condition = PTHREAD_COND_INITIALIZER;
static pthread_cond_t decision_done_condition = PTHREAD_COND_INITIALIZER;
static pthread_t decision_worker_thread;
static int decision_worker_started = 0;
static int decision_worker_stopping = 0;
static int decision_scanning_active = 0;

static char requested_root[1024];
static int requested_scope = PROJECT_DECISION_SCOPE_LAST_5;
static char requested_checkpoint[48];
static unsigned long long requested_generation = 0;
static unsigned long long completed_generation = 0;
static DecisionSnapshot published_snapshot;

static uint64_t hash_string_64(const char *text, size_t length) {
    uint64_t hash = 14695981039346656037ULL;
    for (size_t index = 0; index < length; ++index) {
        hash ^= (unsigned char)text[index];
        hash *= 1099511628211ULL;
    }
    hash ^= hash >> 30;
    hash *= 0xbf58476d1ce4e5b9ULL;
    hash ^= hash >> 27;
    return hash ? hash : 1ULL;
}

static uint64_t decision_fingerprint(unsigned char category, const char *path,
                                     const char *key) {
    char combined[320];
    int written = snprintf(combined, sizeof combined, "%u|%s|%s",
                           (unsigned)category,
                           path ? path : "",
                           key ? key : "");
    if (written < 0) written = 0;
    if ((size_t)written >= sizeof combined) written = (int)sizeof combined - 1;
    return hash_string_64(combined, (size_t)written);
}

static long long monotonic_milliseconds(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000LL + now.tv_nsec / 1000000LL;
}

static int is_identifier_start(char character) {
    return (character >= 'A' && character <= 'Z') ||
           (character >= 'a' && character <= 'z') ||
           character == '_';
}

static int is_identifier_char(char character) {
    return is_identifier_start(character) || (character >= '0' && character <= '9');
}

static int ascii_starts_with_ci(const char *text, size_t length, const char *prefix) {
    size_t prefix_length = strlen(prefix);
    if (length < prefix_length) return 0;
    for (size_t index = 0; index < prefix_length; ++index) {
        if (tolower((unsigned char)text[index]) != tolower((unsigned char)prefix[index])) return 0;
    }
    return 1;
}

static int contains_ci(const char *haystack, size_t haystack_length, const char *needle) {
    size_t needle_length = strlen(needle);
    if (needle_length == 0 || haystack_length < needle_length) return 0;
    for (size_t index = 0; index + needle_length <= haystack_length; ++index) {
        size_t match = 0;
        while (match < needle_length &&
               tolower((unsigned char)haystack[index + match]) ==
               tolower((unsigned char)needle[match])) {
            match++;
        }
        if (match == needle_length) return 1;
    }
    return 0;
}

static int contains_word(const char *haystack, size_t haystack_length, const char *word) {
    size_t word_length = strlen(word);
    if (word_length == 0 || haystack_length < word_length) return 0;
    for (size_t index = 0; index + word_length <= haystack_length; ++index) {
        if (memcmp(haystack + index, word, word_length) != 0) continue;
        int left_ok = (index == 0) || !is_identifier_char(haystack[index - 1]);
        int right_ok = (index + word_length == haystack_length) ||
                       !is_identifier_char(haystack[index + word_length]);
        if (left_ok && right_ok) return 1;
    }
    return 0;
}

static void trim_copy(const char *source, size_t length, char *destination, size_t capacity) {
    if (!destination || capacity == 0) return;
    while (length > 0 && (*source == ' ' || *source == '\t' || *source == '\r' || *source == '\n')) {
        source++;
        length--;
    }
    while (length > 0 && (source[length - 1] == ' ' || source[length - 1] == '\t' ||
                          source[length - 1] == '\r' || source[length - 1] == '\n')) {
        length--;
    }
    size_t out = 0;
    int last_space = 0;
    for (size_t index = 0; index < length && out + 1 < capacity; ++index) {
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
    size_t path_length = strlen(path);
    size_t suffix_length = strlen(suffix);
    return path_length >= suffix_length &&
           strcmp(path + path_length - suffix_length, suffix) == 0;
}

static int is_doc_or_data_file(const char *path) {
    if (!path || !*path) return 1;
    if (!strncmp(path, "docs/", 5) || !strncmp(path, "assets/", 7)) return 1;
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
    if (!strncmp(path, "tests/", 6) || strstr(path, "/tests/") != NULL) return 1;
    if (strstr(path, "_test.") != NULL || strstr(path, "test_") != NULL) return 1;
    return 0;
}

static int is_schema_or_public_file(const char *path) {
    if (!path || !*path) return 0;
    if (!strncmp(path, "include/", 8) && path_ends_with(path, ".h")) return 1;
    if (path_ends_with(path, "app_state.h") || path_ends_with(path, "guest_ipc.h") ||
        path_ends_with(path, "plugin_api.h") || path_ends_with(path, "project_view.h")) {
        return 1;
    }
    return 0;
}

static int is_structural_schema_line(const char *code, size_t length) {
    if (length == 0) return 0;
    size_t pos = 0;
    while (pos < length && (code[pos] == ' ' || code[pos] == '\t')) pos++;
    if (pos >= length) return 0;
    /* Ignore pure macro defines and enum value lines (handled by Cap detector). */
    if (code[pos] == '#') return 0;
    if (code[pos] == '{' || code[pos] == '}' || code[pos] == ';') return 0;
    if (contains_word(code, length, "enum")) return 0;
    if (memchr(code + pos, '=', length - pos) != NULL &&
        memchr(code + pos, '(', length - pos) == NULL) {
        return 0;
    }
    /* Match actual field declarations or function prototypes rather than bare `typedef struct {`. */
    if (contains_word(code, length, "typedef") && memchr(code + pos, ';', length - pos) == NULL) {
        return 0;
    }
    if (contains_word(code, length, "struct") && memchr(code + pos, ';', length - pos) == NULL) {
        return 0;
    }
    if (memchr(code + pos, ';', length - pos) != NULL) {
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
    size_t length = strlen(name);
    for (size_t index = 0; index < sizeof(ignored) / sizeof(ignored[0]); ++index) {
        if (contains_ci(name, length, ignored[index])) return 1;
    }
    return 0;
}

static int is_comment_only_line(const char *line, size_t length) {
    size_t index = 0;
    while (index < length && (line[index] == ' ' || line[index] == '\t')) index++;
    if (index >= length) return 1;
    if (length - index >= 2 && line[index] == '/' &&
        (line[index + 1] == '/' || line[index + 1] == '*')) {
        return 1;
    }
    if (line[index] == '*') return 1;
    if (line[index] == '#') {
        size_t after = index + 1;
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
    size_t length = strlen(identifier);
    if (length < 3) return 0;
    static const char *const keywords[] = {
        "MAX", "CAPACITY", "LIMIT", "TIMEOUT", "BUDGET", "POOL", "SLOTS",
        "DEPTH", "INTERVAL", "DWELL", "QUEUE", "RING", "BYTES", "BUFFER",
        "CHUNK", "WINDOW", "BATCH", "THRESHOLD", "PAGE",
    };
    for (size_t index = 0; index < sizeof(keywords) / sizeof(keywords[0]); ++index) {
        if (contains_ci(identifier, length, keywords[index])) return 1;
    }
    /* Match _CAP at end or before underscore so plurals like FILTER_CAPS do not match. */
    if (length >= 4 && ascii_starts_with_ci(identifier + length - 4, 4, "_CAP")) return 1;
    if (contains_ci(identifier, length, "_CAP_")) return 1;
    return 0;
}

static int has_digit(const char *text, size_t length) {
    for (size_t index = 0; index < length; ++index) {
        if (text[index] >= '0' && text[index] <= '9') return 1;
    }
    return 0;
}

static int is_constant_identifier(const char *name) {
    if (!name || !name[0]) return 0;
    /* Accept UPPER_SNAKE_CASE or PascalCase (starts with uppercase letter). */
    return name[0] >= 'A' && name[0] <= 'Z';
}

static int is_pure_numeric_expr(const char *text, size_t length) {
    int saw_digit = 0;
    for (size_t index = 0; index < length; ++index) {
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
                !isdigit((unsigned char)text[index - 1]) &&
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
    return strcmp(value, "0") == 0 || strcmp(value, "0.0") == 0 ||
           strcmp(value, "0.0f") == 0 || strcmp(value, "0u") == 0 ||
           strcmp(value, "1") == 0 || strcmp(value, "1.0f") == 0 ||
           strcmp(value, "-1") == 0;
}

/* Parse `#define NAME VALUE` or constant/enum `NAME = VALUE` where NAME is a cap/limit/timeout. */
static int extract_cap_constant(const char *line, size_t length,
                                char out_name[64], char out_value[64]) {
    size_t pos = 0;
    while (pos < length && (line[pos] == ' ' || line[pos] == '\t')) pos++;
    if (pos >= length) return 0;

    if (line[pos] == '#') {
        pos++;
        while (pos < length && (line[pos] == ' ' || line[pos] == '\t')) pos++;
        if (length - pos < 7 || memcmp(line + pos, "define", 6) != 0 ||
            (line[pos + 6] != ' ' && line[pos + 6] != '\t')) {
            return 0;
        }
        pos += 6;
        while (pos < length && (line[pos] == ' ' || line[pos] == '\t')) pos++;
        size_t name_start = pos;
        if (pos >= length || !is_identifier_start(line[pos])) return 0;
        while (pos < length && is_identifier_char(line[pos])) pos++;
        size_t name_length = pos - name_start;
        if (name_length < 3 || name_length >= 64) return 0;
        if (pos < length && line[pos] == '(') return 0;
        while (pos < length && (line[pos] == ' ' || line[pos] == '\t')) pos++;
        if (pos >= length) return 0;

        char name_buffer[64];
        memcpy(name_buffer, line + name_start, name_length);
        name_buffer[name_length] = '\0';
        if (!has_cap_keyword(name_buffer)) return 0;

        size_t value_end = length;
        for (size_t scan = pos; scan + 1 < value_end; ++scan) {
            if (line[scan] == '/' && (line[scan + 1] == '/' || line[scan + 1] == '*')) {
                value_end = scan;
                break;
            }
        }
        if (!has_digit(line + pos, value_end - pos)) return 0;
        memcpy(out_name, name_buffer, name_length + 1);
        trim_copy(line + pos, value_end - pos, out_value, 64);
        return out_value[0] != '\0';
    }

    /* Enum or const declaration: `[static] [const|readonly] [type] NAME = CONSTANT_EXPR` */
    const char *equals = NULL;
    for (size_t scan = pos; scan < length; ++scan) {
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

    size_t lhs_end = (size_t)(equals - line);
    while (lhs_end > pos && (line[lhs_end - 1] == ' ' || line[lhs_end - 1] == '\t')) lhs_end--;
    size_t name_end = lhs_end;
    while (lhs_end > pos && is_identifier_char(line[lhs_end - 1])) lhs_end--;
    size_t name_length = name_end - lhs_end;
    if (name_length < 3 || name_length >= 64) return 0;
    if (lhs_end > pos && (line[lhs_end - 1] == '.' || line[lhs_end - 1] == '>')) return 0;

    char name_buffer[64];
    memcpy(name_buffer, line + lhs_end, name_length);
    name_buffer[name_length] = '\0';
    if (!has_cap_keyword(name_buffer)) return 0;

    int declared_const = contains_word(line + pos, lhs_end - pos, "const") ||
                         contains_word(line + pos, lhs_end - pos, "constexpr") ||
                         contains_word(line + pos, lhs_end - pos, "readonly") ||
                         contains_word(line + pos, lhs_end - pos, "enum");
    if (!declared_const && !is_constant_identifier(name_buffer)) return 0;

    size_t value_start = (size_t)(equals - line) + 1;
    size_t value_end = length;
    for (size_t scan = value_start; scan < value_end; ++scan) {
        if (line[scan] == ';' || line[scan] == ',' || line[scan] == '}' ||
            (line[scan] == '/' && scan + 1 < value_end &&
             (line[scan + 1] == '/' || line[scan + 1] == '*'))) {
            value_end = scan;
            break;
        }
    }
    if (value_end <= value_start || !is_pure_numeric_expr(line + value_start, value_end - value_start)) return 0;
    memcpy(out_name, name_buffer, name_length + 1);
    trim_copy(line + value_start, value_end - value_start, out_value, 64);
    return out_value[0] != '\0';
}

static void collector_add(DecisionCollector *collector,
                          unsigned char category, unsigned char severity,
                          const char *path, unsigned line,
                          const char *key, const char *title, const char *detail) {
    if (!collector || !title || !*title) return;
    uint64_t fingerprint = decision_fingerprint(category, path, key ? key : title);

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
    memset(item, 0, sizeof *item);
    item->fingerprint = fingerprint;
    item->line = line;
    item->category = category;
    item->severity = severity;
    item->status = PROJECT_DECISION_PENDING;
    snprintf(item->path, sizeof item->path, "%s", path ? path : "");
    snprintf(item->title, sizeof item->title, "%s", title);
    snprintf(item->detail, sizeof item->detail, "%s", detail ? detail : "");
}

static int parse_hunk_new_line(const char *line, size_t length, unsigned *out_line) {
    const char *plus = memchr(line, '+', length);
    if (!plus) return 0;
    size_t offset = (size_t)(plus - line) + 1;
    if (offset >= length || !isdigit((unsigned char)line[offset])) return 0;
    unsigned value = 0;
    while (offset < length && isdigit((unsigned char)line[offset])) {
        if (value < 100000000u) value = value * 10u + (unsigned)(line[offset] - '0');
        offset++;
    }
    *out_line = value;
    return 1;
}

static int is_assertion_line(const char *line, size_t length) {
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

static int has_capacity_overflow_guard(const char *line, size_t length) {
    int has_comparison = (memchr(line, '>', length) != NULL || memchr(line, '<', length) != NULL);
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
    int has_limit = (strstr(line, "_MAX") != NULL) ||
                    (strstr(line, "_LIMIT") != NULL) ||
                    (strstr(line, "MAX_") != NULL);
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

static void strip_string_literals(const char *source, size_t length,
                                  char *destination, size_t capacity) {
    if (!destination || capacity == 0) return;
    size_t out = 0;
    int in_quote = 0;
    int escaped = 0;
    for (size_t index = 0; index < length && out + 1 < capacity; ++index) {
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

static int detect_footprint_symbol(const char *raw_line, size_t raw_length,
                                   const char *code_line, size_t code_length,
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
    for (size_t index = 0; index < sizeof(patterns) / sizeof(patterns[0]); ++index) {
        if (patterns[index].match_in_strings && (looks_like_table_row || looks_like_ui_string)) continue;
        const char *haystack = patterns[index].match_in_strings ? raw_line : code_line;
        size_t haystack_length = patterns[index].match_in_strings ? raw_length : code_length;
        int matched = patterns[index].whole_word
                    ? contains_word(haystack, haystack_length, patterns[index].needle)
                    : (strstr(haystack, patterns[index].needle) != NULL);
        if (!matched) continue;
        snprintf(out_key, 48, "%s", patterns[index].key);
        snprintf(out_label, 80, "%s", patterns[index].label);
        return 1;
    }
    return 0;
}

static void flush_schema_summary(DecisionCollector *collector, SchemaFileSummary *summary) {
    if (!summary || !summary->path[0]) return;
    if (summary->structural_changes <= 0) {
        memset(summary, 0, sizeof *summary);
        return;
    }

    char title[96];
    snprintf(title, sizeof title, "ABI/state layout changed (+%d / -%d)",
             summary->added_lines, summary->removed_lines);
    collector_add(collector, PROJECT_DECISION_SCHEMA, PROJECT_DECISION_SEVERITY_HIGH,
                  summary->path, summary->first_line ? summary->first_line : 1u,
                  "schema_file", title,
                  summary->sample[0] ? summary->sample : summary->path);
    memset(summary, 0, sizeof *summary);
}

static void record_added_cap(AddedCapSummary *summary, const char *path, unsigned line,
                             const char *name, const char *value, const char *raw_line) {
    if (!summary) return;
    if (summary->count == 0) {
        snprintf(summary->path, sizeof summary->path, "%s", path ? path : "");
        summary->first_line = line;
        snprintf(summary->first_name, sizeof summary->first_name, "%s", name);
        snprintf(summary->first_value, sizeof summary->first_value, "%s", value);
        snprintf(summary->first_line_text, sizeof summary->first_line_text, "%s", raw_line);
        snprintf(summary->summary, sizeof summary->summary, "%s=%s", name, value);
    } else {
        size_t used = strlen(summary->summary);
        if (used + 4 < sizeof summary->summary) {
            snprintf(summary->summary + used, sizeof summary->summary - used,
                     ", %s=%s", name, value);
        }
    }
    summary->count++;
}

static void flush_added_caps(DecisionCollector *collector, AddedCapSummary *summary) {
    if (!summary || summary->count <= 0 || !summary->path[0]) return;
    if (summary->count == 1) {
        char title[96];
        snprintf(title, sizeof title, "Hard limit added: %s = %s",
                 summary->first_name, summary->first_value);
        collector_add(collector, PROJECT_DECISION_CAP, PROJECT_DECISION_SEVERITY_MEDIUM,
                      summary->path, summary->first_line ? summary->first_line : 1u,
                      summary->first_name, title, summary->first_line_text);
    } else {
        char title[96];
        snprintf(title, sizeof title, "%d limits added (%s, ...)",
                 summary->count, summary->first_name);
        collector_add(collector, PROJECT_DECISION_CAP, PROJECT_DECISION_SEVERITY_MEDIUM,
                      summary->path, summary->first_line ? summary->first_line : 1u,
                      "caps_grouped", title, summary->summary);
    }
    memset(summary, 0, sizeof *summary);
}

static void parse_commit_trailers(const char *messages, size_t length, DecisionCollector *collector) {
    if (!messages || length == 0) return;
    static const char *const prefixes[] = {
        "Decision:", "Tradeoff:", "Assumption:", "Alternative:",
    };
    size_t pos = 0;
    unsigned index_counter = 0;
    while (pos < length) {
        size_t end = pos;
        while (end < length && messages[end] != '\n') end++;
        const char *line = messages + pos;
        size_t line_length = end - pos;
        while (line_length > 0 && (*line == ' ' || *line == '\t')) {
            line++;
            line_length--;
        }
        for (size_t kind = 0; kind < sizeof(prefixes) / sizeof(prefixes[0]); ++kind) {
            if (!ascii_starts_with_ci(line, line_length, prefixes[kind])) continue;
            size_t prefix_length = strlen(prefixes[kind]);
            char body[160];
            trim_copy(line + prefix_length, line_length - prefix_length, body, sizeof body);
            if (!body[0]) break;
            char title[96];
            snprintf(title, sizeof title, "%s %s", prefixes[kind], body);
            char key[80];
            snprintf(key, sizeof key, "trailer_%s_%s", prefixes[kind], body);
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
static void parse_agent_notes(const char *notes, size_t length, DecisionCollector *collector) {
    if (!notes || length == 0) return;
    size_t pos = 0;
    unsigned line_number = 0;
    while (pos < length) {
        size_t end = pos;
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
            char *bar = strchr(cursor, '|');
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
            trim_copy(fields[0], strlen(fields[0]), first_clean, sizeof first_clean);
            if (!strcasecmp(first_clean, "cap")) category = PROJECT_DECISION_CAP;
            else if (!strcasecmp(first_clean, "fallback")) category = PROJECT_DECISION_FALLBACK;
            else if (!strcasecmp(first_clean, "footprint")) category = PROJECT_DECISION_FOOTPRINT;
            else if (!strcasecmp(first_clean, "schema")) category = PROJECT_DECISION_SCHEMA;
            else if (!strcasecmp(first_clean, "test")) category = PROJECT_DECISION_TEST;
            else if (!strcasecmp(first_clean, "note") || !strcasecmp(first_clean, "decision")) category = PROJECT_DECISION_NOTE;
            else if (!strcasecmp(first_clean, "dep") || !strcasecmp(first_clean, "lib")) category = PROJECT_DECISION_DEP;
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
            trim_copy(fields[path_field], strlen(fields[path_field]), loc, sizeof loc);
            char *colon = strrchr(loc, ':');
            if (colon && isdigit((unsigned char)colon[1])) {
                *colon = '\0';
                target_line = (unsigned)strtoul(colon + 1, NULL, 10);
            }
            if (loc[0]) snprintf(path, sizeof path, "%s", loc);
        }
        if (title_field >= 0 && fields[title_field]) {
            trim_copy(fields[title_field], strlen(fields[title_field]), title, sizeof title);
        }
        if (detail_field >= 0 && fields[detail_field]) {
            trim_copy(fields[detail_field], strlen(fields[detail_field]), detail, sizeof detail);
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
    int path_order = strcmp(left->path, right->path);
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
    unsigned long long added_bytes;
    unsigned long long removed_bytes;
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
    for (size_t index = 0; index < sizeof(prefixes) / sizeof(prefixes[0]); ++index) {
        size_t prefix_len = strlen(prefixes[index]);
        if (strncmp(path, prefixes[index], prefix_len) != 0) continue;
        const char *rest = path + prefix_len;
        if (!*rest) return 0;
        const char *slash = strchr(rest, '/');
        size_t root_len = slash ? (size_t)(slash - path) : strlen(path);
        if (root_len == 0 || root_len >= 128) return 0;
        memcpy(out_root, path, root_len);
        out_root[root_len] = '\0';
        return 1;
    }
    return 0;
}

static int is_dep_manifest_file(const char *path) {
    if (!path || !*path) return 0;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if (!strcmp(base, "Makefile") || !strcmp(base, "CMakeLists.txt") ||
        !strcmp(base, "meson.build") || !strcmp(base, "package.json") ||
        !strcmp(base, "Cargo.toml") || !strcmp(base, "go.mod") ||
        !strcmp(base, "pyproject.toml") || !strcmp(base, "requirements.txt") ||
        !strcmp(path, "Packages/manifest.json") || path_ends_with(base, ".csproj")) {
        return 1;
    }
    return 0;
}

static int is_readme_path(const char *path) {
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    return ascii_starts_with_ci(base, strlen(base), "readme");
}

static int is_useful_description_line(const char *text) {
    size_t length = strlen(text);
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
    for (size_t index = 0; index < length; ++index) {
        if (isalpha((unsigned char)text[index])) letters++;
    }
    return letters >= 10;
}

static void extract_sentence_from_line(const char *raw, size_t raw_length,
                                       char out[160]) {
    out[0] = '\0';
    size_t pos = 0;
    while (pos < raw_length && (raw[pos] == ' ' || raw[pos] == '\t' ||
                                raw[pos] == '/' || raw[pos] == '*' ||
                                raw[pos] == '#' || raw[pos] == '>')) {
        pos++;
    }
    size_t end = raw_length;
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
    size_t len = strlen(cleaned);
    for (size_t index = 24; index + 1 < len; ++index) {
        if (cleaned[index] == '.' && cleaned[index + 1] == ' ') {
            cleaned[index + 1] = '\0';
            break;
        }
    }
    snprintf(out, 160, "%s", cleaned);
}

static void read_vendor_readme_sentence(const char *repo_root, const char *dep_root,
                                        char out[160]) {
    out[0] = '\0';
    if (!repo_root || !*repo_root || !dep_root || !*dep_root) return;
    static const char *const candidates[] = {
        "README.md", "readme.md", "README.txt", "README", "Readme.md",
    };
    char path[PATH_MAX];
    char buffer[4096];
    int fd = -1;
    for (size_t index = 0; index < sizeof(candidates) / sizeof(candidates[0]); ++index) {
        if (snprintf(path, sizeof path, "%s/%s/%s", repo_root, dep_root, candidates[index]) >= PATH_MAX)
            continue;
        fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) break;
    }
    if (fd < 0) {
        /* Single-file library (e.g. third_party/spall.h): inspect top comment block. */
        if (snprintf(path, sizeof path, "%s/%s", repo_root, dep_root) >= PATH_MAX) return;
        struct stat st;
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return;
        fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) return;
    }
    size_t total = 0;
    while (total + 1 < sizeof buffer) {
        ssize_t count = read(fd, buffer + total, sizeof buffer - 1 - total);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        total += (size_t)count;
    }
    close(fd);
    buffer[total] = '\0';

    size_t pos = 0;
    int scanned_lines = 0;
    while (pos < total && scanned_lines < 48) {
        size_t end = pos;
        while (end < total && buffer[end] != '\n') end++;
        extract_sentence_from_line(buffer + pos, end - pos, out);
        if (out[0]) return;
        pos = (end < total) ? end + 1 : total;
        scanned_lines++;
    }
}

static void format_dep_stats(unsigned lines, unsigned long long bytes, char out[48]) {
    char lines_str[24];
    char bytes_str[24];
    if (lines >= 1000u) {
        snprintf(lines_str, sizeof lines_str, "%.1fk ln", (double)lines / 1000.0);
    } else {
        snprintf(lines_str, sizeof lines_str, "%u ln", lines);
    }
    if (bytes >= 1024ULL * 1024ULL) {
        snprintf(bytes_str, sizeof bytes_str, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        snprintf(bytes_str, sizeof bytes_str, "%.1f KB", (double)bytes / 1024.0);
    } else {
        snprintf(bytes_str, sizeof bytes_str, "%llu B", bytes);
    }
    snprintf(out, 48, "%s, %s", lines_str, bytes_str);
}

static VendorDepSummary *find_or_add_vendor_dep(VendorDepSummary deps[DECISION_VENDOR_DEPS_MAX],
                                                int *count, const char *dep_root,
                                                const char *first_path) {
    for (int index = 0; index < *count; ++index) {
        if (strcmp(deps[index].dep_root, dep_root) == 0) return &deps[index];
    }
    if (*count >= DECISION_VENDOR_DEPS_MAX) return NULL;
    VendorDepSummary *entry = &deps[(*count)++];
    memset(entry, 0, sizeof *entry);
    snprintf(entry->dep_root, sizeof entry->dep_root, "%s", dep_root);
    snprintf(entry->first_path, sizeof entry->first_path, "%s", first_path);
    return entry;
}

static void add_manifest_dep_token(ManifestDepToken list[DECISION_MANIFEST_DEPS_MAX],
                                   int *count, const char *token, unsigned line) {
    if (!token || !*token || *count >= DECISION_MANIFEST_DEPS_MAX) return;
    for (int index = 0; index < *count; ++index) {
        if (strcmp(list[index].token, token) == 0) return;
    }
    snprintf(list[*count].token, sizeof list[*count].token, "%s", token);
    list[*count].line = line;
    (*count)++;
}

static void collect_manifest_tokens(const char *path, const char *line, size_t length,
                                    unsigned line_number,
                                    ManifestDepToken list[DECISION_MANIFEST_DEPS_MAX],
                                    int *count) {
    if (is_comment_only_line(line, length)) return;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;

    if (!strcmp(base, "Makefile") || !strcmp(base, "CMakeLists.txt") || !strcmp(base, "meson.build")) {
        /* Scan for -l<lib> linker flags and find_package(<Pkg>). */
        for (size_t index = 0; index + 2 < length; ++index) {
            if (line[index] == '-' && line[index + 1] == 'l' &&
                (index == 0 || line[index - 1] == ' ' || line[index - 1] == '\t' || line[index - 1] == '=') &&
                is_identifier_start(line[index + 2])) {
                size_t start = index;
                size_t end = index + 2;
                while (end < length && (is_identifier_char(line[end]) || line[end] == '-' || line[end] == '+')) end++;
                char token[64];
                size_t tlen = end - start;
                if (tlen >= 3 && tlen < sizeof token) {
                    memcpy(token, line + start, tlen);
                    token[tlen] = '\0';
                    add_manifest_dep_token(list, count, token, line_number);
                }
                index = end;
            }
        }
        const char *fp = strstr(line, "find_package(");
        if (fp) {
            const char *p = fp + 13;
            while (*p == ' ' || *p == '\t') p++;
            const char *start = p;
            while (*p && (is_identifier_char(*p) || *p == '-' || *p == '.')) p++;
            size_t tlen = (size_t)(p - start);
            if (tlen >= 2 && tlen < 64) {
                char token[64];
                memcpy(token, start, tlen);
                token[tlen] = '\0';
                add_manifest_dep_token(list, count, token, line_number);
            }
        }
        return;
    }

    if (!strcmp(base, "package.json") || !strcmp(path, "Packages/manifest.json")) {
        /* Match `"package-name": "version"` entries. */
        size_t pos = 0;
        while (pos < length && (line[pos] == ' ' || line[pos] == '\t')) pos++;
        if (pos < length && line[pos] == '"') {
            size_t start = pos + 1;
            size_t end = start;
            while (end < length && line[end] != '"') end++;
            size_t tlen = end - start;
            if (tlen >= 2 && tlen < 64 && end + 1 < length && line[end + 1] == ':') {
                const char *after = line + end + 2;
                size_t rem = length - (end + 2);
                while (rem > 0 && (*after == ' ' || *after == '\t')) { after++; rem--; }
                if (rem >= 3 && after[0] == '"' &&
                    (isdigit((unsigned char)after[1]) || after[1] == '^' || after[1] == '~' ||
                     after[1] == '>' || after[1] == '*' || !strncmp(after + 1, "file:", 5) ||
                     !strncmp(after + 1, "git", 3))) {
                    char token[64];
                    memcpy(token, line + start, tlen);
                    token[tlen] = '\0';
                    add_manifest_dep_token(list, count, token, line_number);
                }
            }
        }
        return;
    }

    if (!strcmp(base, "requirements.txt") || !strcmp(base, "Cargo.toml")) {
        size_t pos = 0;
        while (pos < length && (line[pos] == ' ' || line[pos] == '\t')) pos++;
        if (pos < length && is_identifier_start(line[pos])) {
            size_t start = pos;
            while (pos < length && (is_identifier_char(line[pos]) || line[pos] == '-' || line[pos] == '.')) pos++;
            size_t tlen = pos - start;
            if (tlen >= 2 && tlen < 64 && pos < length &&
                (line[pos] == '=' || line[pos] == '>' || line[pos] == '<' || line[pos] == ' ')) {
                char token[64];
                memcpy(token, line + start, tlen);
                token[tlen] = '\0';
                if (strcmp(token, "name") && strcmp(token, "version") && strcmp(token, "edition")) {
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
            if (strcmp(added[index].token, removed[r].token) == 0) { also_removed = 1; break; }
        }
        if (also_removed) continue;
        char title[96];
        char key[80];
        snprintf(title, sizeof title, "Dependency added: %s", added[index].token);
        snprintf(key, sizeof key, "dep_add_%s", added[index].token);
        collector_add(collector, PROJECT_DECISION_DEP, PROJECT_DECISION_SEVERITY_HIGH,
                      path, added[index].line ? added[index].line : 1u, key, title, path);
    }
    for (int index = 0; index < removed_count; ++index) {
        int also_added = 0;
        for (int a = 0; a < added_count; ++a) {
            if (strcmp(removed[index].token, added[a].token) == 0) { also_added = 1; break; }
        }
        if (also_added) continue;
        char title[96];
        char key[80];
        snprintf(title, sizeof title, "Dependency removed: %s", removed[index].token);
        snprintf(key, sizeof key, "dep_rem_%s", removed[index].token);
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
                snprintf(dep->description, sizeof dep->description, "%s", disk_desc);
            }
        }

        char stats[48];
        if (is_added) format_dep_stats(dep->added_lines, dep->added_bytes, stats);
        else format_dep_stats(dep->removed_lines, dep->removed_bytes, stats);

        char title[96];
        snprintf(title, sizeof title, "Dependency %s: %s (%s)",
                 is_added ? "added" : "removed", dep->dep_root, stats);
        char detail[160];
        if (dep->description[0]) {
            snprintf(detail, sizeof detail, "%s", dep->description);
        } else {
            snprintf(detail, sizeof detail, "%d %s %s (%s)",
                     is_added ? dep->added_files : dep->removed_files,
                     (is_added ? dep->added_files : dep->removed_files) == 1 ? "file" : "files",
                     is_added ? "added" : "removed", stats);
        }
        char key[144];
        snprintf(key, sizeof key, "vendor_%s_%s", is_added ? "add" : "rem", dep->dep_root);
        collector_add(collector, PROJECT_DECISION_DEP, PROJECT_DECISION_SEVERITY_HIGH,
                      dep->first_path[0] ? dep->first_path : dep->dep_root, 1u,
                      key, title, detail);
    }
}

static int decision_scan_diff_at(const char *repo_root,
                                 const char *diff_text, size_t diff_length,
                                 const char *commit_messages, size_t commit_messages_length,
                                 const char *agent_notes, size_t agent_notes_length,
                                 ProjectDecision *out_decisions, int max_decisions,
                                 int *out_total_found) {
    if (out_total_found) *out_total_found = 0;
    if (!out_decisions || max_decisions <= 0) return 0;

    DecisionCollector *collector = (DecisionCollector *)calloc(1, sizeof(DecisionCollector));
    if (!collector) return 0;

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
    memset(&schema_summary, 0, sizeof schema_summary);
    AddedCapSummary cap_summary;
    memset(&cap_summary, 0, sizeof cap_summary);

    VendorDepSummary *vendor_deps = (VendorDepSummary *)calloc(DECISION_VENDOR_DEPS_MAX, sizeof(VendorDepSummary));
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

    size_t pos = 0;
    while (diff_text && pos < diff_length) {
        size_t end = pos;
        while (end < diff_length && diff_text[end] != '\n') end++;
        const char *line = diff_text + pos;
        size_t length = end - pos;
        if (length > 0 && line[length - 1] == '\r') length--;
        pos = (end < diff_length) ? end + 1 : diff_length;

        if (length >= 11 && memcmp(line, "diff --git ", 11) == 0) {
            if (hunk_removed_assertions > hunk_added_assertions && current_path[0]) {
                char title[96];
                snprintf(title, sizeof title, "Test assertions removed (-%d / +%d)",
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

        if (length >= 6 && memcmp(line, "--- a/", 6) == 0) {
            size_t path_length = length - 6;
            if (path_length >= sizeof old_path) path_length = sizeof old_path - 1;
            memcpy(old_path, line + 6, path_length);
            old_path[path_length] = '\0';
            file_is_new = 0;
            continue;
        }

        if (length >= 13 && memcmp(line, "--- /dev/null", 13) == 0) {
            old_path[0] = '\0';
            file_is_new = 1;
            continue;
        }

        if (length >= 6 && memcmp(line, "+++ b/", 6) == 0) {
            size_t path_length = length - 6;
            if (path_length >= sizeof current_path) path_length = sizeof current_path - 1;
            memcpy(current_path, line + 6, path_length);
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
                memset(&schema_summary, 0, sizeof schema_summary);
                snprintf(schema_summary.path, sizeof schema_summary.path, "%s", current_path);
            }
            continue;
        }

        if (length >= 4 && memcmp(line, "+++ ", 4) == 0) {
            file_is_deleted = (length >= 13 && memcmp(line, "+++ /dev/null", 13) == 0);
            if (file_is_deleted && old_path[0]) {
                snprintf(current_path, sizeof current_path, "%s", old_path);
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
                snprintf(title, sizeof title, "Test assertions removed (-%d / +%d)",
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
            size_t vlen = length - 1;
            if (vprefix == '+' && !(length >= 3 && line[1] == '+' && line[2] == '+')) {
                active_vendor_dep->added_lines++;
                active_vendor_dep->added_bytes += (unsigned long long)(vlen + 1);
                if (!active_vendor_dep->has_readme_desc &&
                    (file_is_readme || !active_vendor_dep->description[0])) {
                    char candidate[160];
                    extract_sentence_from_line(vbody, vlen, candidate);
                    if (candidate[0]) {
                        snprintf(active_vendor_dep->description, sizeof active_vendor_dep->description,
                                 "%s", candidate);
                        if (file_is_readme) active_vendor_dep->has_readme_desc = 1;
                    }
                }
            } else if (vprefix == '-' && !(length >= 3 && line[1] == '-' && line[2] == '-')) {
                active_vendor_dep->removed_lines++;
                active_vendor_dep->removed_bytes += (unsigned long long)(vlen + 1);
                if (!active_vendor_dep->has_readme_desc &&
                    (file_is_readme || !active_vendor_dep->description[0])) {
                    char candidate[160];
                    extract_sentence_from_line(vbody, vlen, candidate);
                    if (candidate[0]) {
                        snprintf(active_vendor_dep->description, sizeof active_vendor_dep->description,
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
        size_t body_length = length - 1;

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
                    snprintf(slot->identifier, sizeof slot->identifier, "%s", name);
                    snprintf(slot->value, sizeof slot->value, "%s", value);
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
                    snprintf(schema_summary.sample, sizeof schema_summary.sample, "%s", trimmed);
                }
            }
        }

        if (file_is_test && is_assertion_line(body, body_length)) {
            hunk_added_assertions++;
        }

        char code_only[160];
        strip_string_literals(trimmed, strlen(trimmed), code_only, sizeof code_only);
        size_t code_length = strlen(code_only);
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
                   (contains_word(trimmed, strlen(trimmed), "HACK") ||
                    contains_word(trimmed, strlen(trimmed), "FIXME") ||
                    contains_word(trimmed, strlen(trimmed), "XXX"))) {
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
                if (strcmp(hunk_removed[index].identifier, cap_name) == 0) {
                    previous_value = hunk_removed[index].value;
                    break;
                }
            }
            char title[96];
            char detail[160];
            if (previous_value && strcmp(previous_value, cap_value) != 0) {
                snprintf(title, sizeof title, "Limit changed: %s", cap_name);
                snprintf(detail, sizeof detail, "%s -> %s", previous_value, cap_value);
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
            if (detect_footprint_symbol(trimmed, strlen(trimmed), code_only, code_length,
                                        fp_key, fp_label)) {
                unsigned char severity = (!strcmp(fp_key, "popen") || !strcmp(fp_key, "system") ||
                                          !strcmp(fp_key, "tmp_path"))
                                       ? PROJECT_DECISION_SEVERITY_HIGH
                                       : PROJECT_DECISION_SEVERITY_INFO;
                collector_add(collector, PROJECT_DECISION_FOOTPRINT, severity,
                              current_path, line_number, fp_key, fp_label, trimmed);
            }
        }
    }

    if (hunk_removed_assertions > hunk_added_assertions && current_path[0]) {
        char title[96];
        snprintf(title, sizeof title, "Test assertions removed (-%d / +%d)",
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
        free(vendor_deps);
    }

    sort_decisions(collector->items, collector->count);
    int copy_count = collector->count < max_decisions ? collector->count : max_decisions;
    if (copy_count > 0) {
        memcpy(out_decisions, collector->items, (size_t)copy_count * sizeof(ProjectDecision));
    }
    if (out_total_found) *out_total_found = collector->total_found;
    free(collector);
    return copy_count;
}

int decision_scan_diff(const char *diff_text, size_t diff_length,
                       const char *commit_messages, size_t commit_messages_length,
                       const char *agent_notes, size_t agent_notes_length,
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
                    snprintf(item->note, sizeof item->note, "%s", store->entries[entry_index].note);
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
                           char **out_buffer, size_t *out_length,
                           size_t max_bytes, int timeout_ms) {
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
        int dev_null = open("/dev/null", O_RDWR);
        if (dev_null >= 0) {
            dup2(dev_null, STDIN_FILENO);
            dup2(dev_null, STDERR_FILENO);
            close(dev_null);
        }
        dup2(pipe_fds[1], STDOUT_FILENO);
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        setenv("GIT_TERMINAL_PROMPT", "0", 1);
        setenv("GIT_OPTIONAL_LOCKS", "0", 1);
        if (root && *root && chdir(root) != 0) _exit(127);
        execvp("git", argv);
        _exit(127);
    }

    close(pipe_fds[1]);
    int flags = fcntl(pipe_fds[0], F_GETFL, 0);
    if (flags >= 0) fcntl(pipe_fds[0], F_SETFL, flags | O_NONBLOCK);

    size_t capacity = 8192;
    size_t used = 0;
    char *buffer = (char *)malloc(capacity);
    if (!buffer) {
        close(pipe_fds[0]);
        kill(child_pid, SIGKILL);
        waitpid(child_pid, NULL, 0);
        return -1;
    }

    long long deadline = monotonic_milliseconds() + timeout_ms;
    int eof = 0;
    int timed_out = 0;
    int truncated = 0;

    while (!eof && !timed_out) {
        long long remaining = deadline - monotonic_milliseconds();
        if (remaining <= 0) {
            timed_out = 1;
            break;
        }
        struct pollfd descriptor = { .fd = pipe_fds[0], .events = POLLIN };
        int ready = poll(&descriptor, 1, (int)(remaining > 200 ? 200 : remaining));
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ready == 0) continue;

        for (;;) {
            if (used + 4096 + 1 > capacity) {
                if (capacity >= max_bytes) {
                    truncated = 1;
                    eof = 1;
                    break;
                }
                size_t next_capacity = capacity * 2;
                if (next_capacity > max_bytes) next_capacity = max_bytes;
                char *grown = (char *)realloc(buffer, next_capacity + 1);
                if (!grown) {
                    eof = 1;
                    break;
                }
                buffer = grown;
                capacity = next_capacity;
            }
            size_t space = capacity - used;
            if (space == 0) {
                truncated = 1;
                eof = 1;
                break;
            }
            ssize_t count = read(pipe_fds[0], buffer + used, space);
            if (count > 0) {
                used += (size_t)count;
            } else if (count == 0) {
                eof = 1;
                break;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            } else if (errno == EINTR) {
                continue;
            } else {
                eof = 1;
                break;
            }
        }
    }

    close(pipe_fds[0]);
    if (timed_out || truncated) {
        kill(child_pid, SIGKILL);
    }

    int status = 0;
    while (waitpid(child_pid, &status, 0) < 0 && errno == EINTR) {}
    buffer[used] = '\0';

    if (timed_out) {
        free(buffer);
        return -1;
    }
    if (!truncated && (!WIFEXITED(status) || WEXITSTATUS(status) != 0)) {
        free(buffer);
        return -1;
    }

    *out_buffer = buffer;
    *out_length = used;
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
    size_t length = 0;
    if (run_git_command(root, argv, &output, &length, 256, 1500) != 0) return 0;
    if (out_short) trim_copy(output, length, out_short, 48);
    free(output);
    return !out_short || out_short[0] != '\0';
}

static void read_agent_notes_file(const char *root, char **out_buffer, size_t *out_length) {
    *out_buffer = NULL;
    *out_length = 0;
    if (!root || !*root) return;
    char path[PATH_MAX];
    if (snprintf(path, sizeof path, "%s/.managerc_decisions", root) >= PATH_MAX) return;
    int file_descriptor = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (file_descriptor < 0) return;
    struct stat file_stat;
    if (fstat(file_descriptor, &file_stat) != 0 || !S_ISREG(file_stat.st_mode) ||
        file_stat.st_size <= 0 || file_stat.st_size > DECISION_NOTES_MAX_BYTES) {
        close(file_descriptor);
        return;
    }
    size_t bytes = (size_t)file_stat.st_size;
    char *buffer = (char *)malloc(bytes + 1);
    if (!buffer) {
        close(file_descriptor);
        return;
    }
    size_t total = 0;
    while (total < bytes) {
        ssize_t count = read(file_descriptor, buffer + total, bytes - total);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        total += (size_t)count;
    }
    close(file_descriptor);
    buffer[total] = '\0';
    *out_buffer = buffer;
    *out_length = total;
}

static void run_decision_scan(const char *root, int scope, const char *checkpoint,
                              DecisionSnapshot *out_snapshot) {
    fastc_prof_begin("decision_scan");
    memset(out_snapshot, 0, sizeof *out_snapshot);
    snprintf(out_snapshot->root, sizeof out_snapshot->root, "%s", root ? root : "");
    out_snapshot->scope = scope;
    snprintf(out_snapshot->checkpoint, sizeof out_snapshot->checkpoint, "%s",
             checkpoint ? checkpoint : "");

    char *notes_buffer = NULL;
    size_t notes_length = 0;
    read_agent_notes_file(root, &notes_buffer, &notes_length);

    int has_head = git_verify_revision(root, "HEAD", out_snapshot->head_revision);
    char *diff_buffer = NULL;
    size_t diff_length = 0;
    char *log_buffer = NULL;
    size_t log_length = 0;

    if (has_head) {
        char base_revision[64] = "";
        int use_show_head = 0;
        int effective_scope = scope;

        if (effective_scope == PROJECT_DECISION_SCOPE_CHECKPOINT) {
            if (checkpoint && *checkpoint && git_verify_revision(root, checkpoint, NULL)) {
                snprintf(base_revision, sizeof base_revision, "%s", checkpoint);
            } else {
                effective_scope = PROJECT_DECISION_SCOPE_LAST_5;
            }
        }

        if (effective_scope == PROJECT_DECISION_SCOPE_WORKING) {
            snprintf(base_revision, sizeof base_revision, "HEAD");
        } else if (effective_scope == PROJECT_DECISION_SCOPE_LAST_COMMIT) {
            if (git_verify_revision(root, "HEAD~1", NULL)) {
                snprintf(base_revision, sizeof base_revision, "HEAD~1");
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
            size_t rev_length = 0;
            if (run_git_command(root, rev_argv, &rev_output, &rev_length, 1024, 1500) == 0 &&
                rev_length > 0) {
                int line_count = 0;
                char last_sha[64] = "";
                size_t scan = 0;
                while (scan < rev_length) {
                    size_t line_end = scan;
                    while (line_end < rev_length && rev_output[line_end] != '\n') line_end++;
                    char line_sha[64];
                    trim_copy(rev_output + scan, line_end - scan, line_sha, sizeof line_sha);
                    if (line_sha[0]) {
                        snprintf(last_sha, sizeof last_sha, "%s", line_sha);
                        line_count++;
                    }
                    scan = (line_end < rev_length) ? line_end + 1 : rev_length;
                }
                if (line_count <= 1) use_show_head = 1;
                else snprintf(base_revision, sizeof base_revision, "%s", last_sha);
                free(rev_output);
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
            snprintf(range, sizeof range, "%s..HEAD", base_revision);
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
        size_t copy_len = diff_length;
        if (copy_len > PROJECT_DECISION_RAW_DIFF_MAX) {
            copy_len = PROJECT_DECISION_RAW_DIFF_MAX;
            out_snapshot->raw_truncated = 1;
        }
        memcpy(out_snapshot->raw_diff, diff_buffer, copy_len);
        out_snapshot->raw_diff[copy_len] = '\0';
        out_snapshot->raw_diff_len = (unsigned)copy_len;
    }
    if (log_buffer && log_length > 0) {
        size_t copy_len = log_length;
        if (copy_len > PROJECT_DECISION_RAW_LOG_MAX) {
            copy_len = PROJECT_DECISION_RAW_LOG_MAX;
            out_snapshot->raw_truncated = 1;
        }
        memcpy(out_snapshot->raw_log, log_buffer, copy_len);
        out_snapshot->raw_log[copy_len] = '\0';
        out_snapshot->raw_log_len = (unsigned)copy_len;
    }
    if (notes_buffer && notes_length > 0) {
        size_t copy_len = notes_length;
        if (copy_len > PROJECT_DECISION_RAW_NOTES_MAX) {
            copy_len = PROJECT_DECISION_RAW_NOTES_MAX;
            out_snapshot->raw_truncated = 1;
        }
        memcpy(out_snapshot->raw_notes, notes_buffer, copy_len);
        out_snapshot->raw_notes[copy_len] = '\0';
        out_snapshot->raw_notes_len = (unsigned)copy_len;
    }

    out_snapshot->count = decision_scan_diff_at(root, diff_buffer, diff_length,
                                                log_buffer, log_length,
                                                notes_buffer, notes_length,
                                                out_snapshot->items, PROJECT_DECISIONS_MAX,
                                                &out_snapshot->total_found);
    free(diff_buffer);
    free(log_buffer);
    free(notes_buffer);
    fastc_prof_end();
}

static void *decision_worker_main(void *argument) {
    (void)argument;
    fastc_prof_thread_name("decision_worker");
    unsigned long long last_generation = 0;

    pthread_mutex_lock(&decision_mutex);
    for (;;) {
        while (!decision_worker_stopping && requested_generation == last_generation) {
            pthread_cond_wait(&decision_request_condition, &decision_mutex);
        }
        if (decision_worker_stopping) break;

        unsigned long long target_generation = requested_generation;
        char root_copy[1024];
        int scope_copy = requested_scope;
        char checkpoint_copy[48];
        memcpy(root_copy, requested_root, sizeof root_copy);
        memcpy(checkpoint_copy, requested_checkpoint, sizeof checkpoint_copy);
        decision_scanning_active = 1;
        pthread_mutex_unlock(&decision_mutex);

        DecisionSnapshot *local_snapshot = (DecisionSnapshot *)calloc(1, sizeof(DecisionSnapshot));
        if (local_snapshot) {
            if (root_copy[0]) {
                run_decision_scan(root_copy, scope_copy, checkpoint_copy, local_snapshot);
            }
        }

        pthread_mutex_lock(&decision_mutex);
        if (local_snapshot) {
            local_snapshot->sequence = target_generation;
            published_snapshot = *local_snapshot;
            free(local_snapshot);
        }
        last_generation = target_generation;
        completed_generation = target_generation;
        if (requested_generation == target_generation) {
            decision_scanning_active = 0;
        }
        pthread_cond_broadcast(&decision_done_condition);
    }
    pthread_mutex_unlock(&decision_mutex);
    fastc_prof_flush();
    return NULL;
}

static int decision_atexit_registered = 0;

static void ensure_decision_worker_started(void) {
    if (decision_worker_started) return;
    decision_worker_stopping = 0;
    if (pthread_create(&decision_worker_thread, NULL, decision_worker_main, NULL) == 0) {
        decision_worker_started = 1;
        if (!decision_atexit_registered) {
            decision_atexit_registered = 1;
            atexit(decision_service_shutdown);
        }
    }
}

void decision_service_set_root(const char *root, int scope, const char *checkpoint) {
    pthread_mutex_lock(&decision_mutex);
    ensure_decision_worker_started();
    snprintf(requested_root, sizeof requested_root, "%s", root ? root : "");
    requested_scope = (scope >= 0 && scope < PROJECT_DECISION_SCOPE_COUNT)
                    ? scope : PROJECT_DECISION_SCOPE_LAST_5;
    snprintf(requested_checkpoint, sizeof requested_checkpoint, "%s",
             checkpoint ? checkpoint : "");
    requested_generation++;
    decision_scanning_active = 1;
    pthread_cond_signal(&decision_request_condition);
    pthread_mutex_unlock(&decision_mutex);
}

void decision_service_request_refresh(int scope, const char *checkpoint) {
    pthread_mutex_lock(&decision_mutex);
    if (!requested_root[0]) {
        pthread_mutex_unlock(&decision_mutex);
        return;
    }
    ensure_decision_worker_started();
    requested_scope = (scope >= 0 && scope < PROJECT_DECISION_SCOPE_COUNT)
                    ? scope : PROJECT_DECISION_SCOPE_LAST_5;
    snprintf(requested_checkpoint, sizeof requested_checkpoint, "%s",
             checkpoint ? checkpoint : "");
    requested_generation++;
    decision_scanning_active = 1;
    pthread_cond_signal(&decision_request_condition);
    pthread_mutex_unlock(&decision_mutex);
}

int decision_service_has_update(unsigned long long applied_sequence) {
    pthread_mutex_lock(&decision_mutex);
    int updated = (published_snapshot.sequence > applied_sequence);
    pthread_mutex_unlock(&decision_mutex);
    return updated;
}

void decision_service_apply(ProjectView *view, const ProjectDecisionStore *store,
                            unsigned long long *applied_sequence) {
    if (!view) return;
    pthread_mutex_lock(&decision_mutex);
    view->decision_scanning = decision_scanning_active;
    if (published_snapshot.sequence == 0 ||
        strcmp(published_snapshot.root, view->root) != 0) {
        pthread_mutex_unlock(&decision_mutex);
        return;
    }
    unsigned long long sequence = published_snapshot.sequence;
    view->decision_scope = published_snapshot.scope;
    view->decision_count = published_snapshot.count;
    view->decision_total_found = published_snapshot.total_found;
    snprintf(view->decision_head, sizeof view->decision_head, "%s",
             published_snapshot.head_revision);
    if (store && store->checkpoint[0]) {
        snprintf(view->decision_checkpoint, sizeof view->decision_checkpoint, "%s",
                 store->checkpoint);
    } else {
        view->decision_checkpoint[0] = '\0';
    }
    if (published_snapshot.count > 0) {
        memcpy(view->decisions, published_snapshot.items,
               (size_t)published_snapshot.count * sizeof(ProjectDecision));
    }
    if (published_snapshot.count < PROJECT_DECISIONS_MAX) {
        memset(&view->decisions[published_snapshot.count], 0,
               (size_t)(PROJECT_DECISIONS_MAX - published_snapshot.count) * sizeof(ProjectDecision));
    }
    view->decision_raw_diff_len = published_snapshot.raw_diff_len;
    view->decision_raw_log_len = published_snapshot.raw_log_len;
    view->decision_raw_notes_len = published_snapshot.raw_notes_len;
    view->decision_raw_truncated = published_snapshot.raw_truncated;
    if (published_snapshot.raw_diff_len > 0) {
        memcpy(view->decision_raw_diff, published_snapshot.raw_diff,
               (size_t)published_snapshot.raw_diff_len + 1);
    } else {
        view->decision_raw_diff[0] = '\0';
    }
    if (published_snapshot.raw_log_len > 0) {
        memcpy(view->decision_raw_log, published_snapshot.raw_log,
               (size_t)published_snapshot.raw_log_len + 1);
    } else {
        view->decision_raw_log[0] = '\0';
    }
    if (published_snapshot.raw_notes_len > 0) {
        memcpy(view->decision_raw_notes, published_snapshot.raw_notes,
               (size_t)published_snapshot.raw_notes_len + 1);
    } else {
        view->decision_raw_notes[0] = '\0';
    }
    pthread_mutex_unlock(&decision_mutex);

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
    pthread_mutex_lock(&decision_mutex);
    if (!decision_worker_started) {
        pthread_mutex_unlock(&decision_mutex);
        return 1;
    }
    unsigned long long target = requested_generation;
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += timeout_milliseconds / 1000;
    deadline.tv_nsec += (long)(timeout_milliseconds % 1000) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec += 1;
        deadline.tv_nsec -= 1000000000L;
    }
    while (completed_generation < target) {
        int result = pthread_cond_timedwait(&decision_done_condition, &decision_mutex, &deadline);
        if (result == ETIMEDOUT) break;
    }
    int done = (completed_generation >= target);
    pthread_mutex_unlock(&decision_mutex);
    return done;
}

void decision_service_shutdown(void) {
    pthread_mutex_lock(&decision_mutex);
    if (!decision_worker_started) {
        pthread_mutex_unlock(&decision_mutex);
        return;
    }
    decision_worker_stopping = 1;
    pthread_cond_signal(&decision_request_condition);
    pthread_mutex_unlock(&decision_mutex);
    pthread_join(decision_worker_thread, NULL);
    pthread_mutex_lock(&decision_mutex);
    decision_worker_started = 0;
    decision_worker_stopping = 0;
    pthread_mutex_unlock(&decision_mutex);
}
