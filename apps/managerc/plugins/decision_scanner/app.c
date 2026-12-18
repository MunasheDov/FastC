#include "fastc.h"
#include "project_view.h"
#include "app_state.h"

/* Hot-reloadable Decision Scanner auxiliary plugin.
 *
 * Reads revision-bound raw diff/log/notes from ProjectView (zero OS/filesystem
 * calls), runs pure-C heuristic detectors, merges Host triage status/notes, and
 * serves live ProjectDecision cards via `plugin_query("decisions", ...)`.
 * Edit any heuristic rule here and run `reload plugin decision_scanner` to see
 * updated cards in ManagerC's Decision Inbox with zero Host restart.
 */

enum {
    SCAN_COLLECT_MAX = 192,
    SCAN_REMOVED_CONST_MAX = 64,
    SCAN_VENDOR_DEPS_MAX = 24,
    SCAN_MANIFEST_DEPS_MAX = 32,
};

typedef struct {
    char identifier[64];
    char value[64];
    unsigned line;
} ScanRemovedConst;

typedef struct {
    char path[128];
    unsigned first_line;
    int added_lines;
    int removed_lines;
    int structural_changes;
    char sample[120];
} ScanSchemaSummary;

typedef struct {
    char path[128];
    unsigned first_line;
    int count;
    char first_name[64];
    char first_value[64];
    char first_line_text[160];
    char summary[160];
} ScanAddedCapSummary;

typedef struct {
    char dep_root[128];
    char first_path[128];
    int added_files;
    int removed_files;
    int added_lines;
    int removed_lines;
    unsigned added_bytes;
    unsigned removed_bytes;
    int has_readme_desc;
    char desc[160];
} ScanVendorDep;

typedef struct {
    char token[64];
    unsigned line;
} ScanManifestDep;

typedef struct {
    ProjectDecision items[SCAN_COLLECT_MAX];
    int count;
    int total_found;
} ScanCollector;

static ScanCollector g_collector;
static ProjectDecision g_scanned_items[PROJECT_DECISIONS_MAX];
static int g_scanned_count = 0;
static int g_scanned_total = 0;
static u64 g_cached_revision = 0;

/* --- Pure C string/char helpers (no libc headers required) --- */

static u64 sc_strlen(const char *s) {
    if (!s) return 0;
    u64 n = 0;
    while (s[n]) n++;
    return n;
}

static int sc_strcmp(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (int)(u8)*a - (int)(u8)*b;
}

static int sc_strncmp(const char *a, const char *b, u64 n) {
    for (u64 i = 0; i < n; ++i) {
        if (a[i] != b[i] || !a[i]) return (int)(u8)a[i] - (int)(u8)b[i];
    }
    return 0;
}

static char sc_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int sc_is_space(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static int sc_is_digit(char c) {
    return c >= '0' && c <= '9';
}

static int sc_is_upper(char c) {
    return c >= 'A' && c <= 'Z';
}

static int sc_is_id_start(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int sc_is_id_char(char c) {
    return sc_is_id_start(c) || sc_is_digit(c);
}

static const char *sc_strstr_n(const char *hay, u64 hay_len, const char *needle) {
    char first = needle[0];
    if (!first) return hay;
    u64 nlen = 1;
    while (needle[nlen]) nlen++;
    if (nlen > hay_len) return 0;
    u64 limit = hay_len - nlen;
    for (u64 i = 0; i <= limit; ++i) {
        if (hay[i] != first) continue;
        u64 j = 1;
        while (j < nlen && hay[i + j] == needle[j]) j++;
        if (j == nlen) return hay + i;
    }
    return 0;
}

static const char *sc_strcasestr_n(const char *hay, u64 hay_len, const char *needle) {
    char first = sc_lower(needle[0]);
    if (!first) return hay;
    u64 nlen = 1;
    while (needle[nlen]) nlen++;
    if (nlen > hay_len) return 0;
    u64 limit = hay_len - nlen;
    for (u64 i = 0; i <= limit; ++i) {
        if (sc_lower(hay[i]) != first) continue;
        u64 j = 1;
        while (j < nlen && sc_lower(hay[i + j]) == sc_lower(needle[j])) j++;
        if (j == nlen) return hay + i;
    }
    return 0;
}

static int sc_contains_word(const char *hay, u64 hay_len, const char *word) {
    char first = word[0];
    if (!first) return 0;
    u64 wlen = 1;
    while (word[wlen]) wlen++;
    if (wlen > hay_len) return 0;
    u64 limit = hay_len - wlen;
    for (u64 i = 0; i <= limit; ++i) {
        if (hay[i] != first) continue;
        if (i > 0 && sc_is_id_char(hay[i - 1])) continue;
        if (i + wlen < hay_len && sc_is_id_char(hay[i + wlen])) continue;
        u64 j = 1;
        while (j < wlen && hay[i + j] == word[j]) j++;
        if (j == wlen) return 1;
    }
    return 0;
}

static void sc_copy(char *dst, u64 cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    u64 i = 0;
    while (src[i] && i + 1 < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static void sc_trim_copy(const char *src, u64 len, char *dst, u64 cap) {
    if (!dst || cap == 0) return;
    u64 s = 0;
    while (s < len && sc_is_space(src[s])) s++;
    u64 e = len;
    while (e > s && sc_is_space(src[e - 1])) e--;
    u64 out = 0;
    for (u64 i = s; i < e && out + 1 < cap; ++i) {
        char c = src[i];
        dst[out++] = (c == '\t' || c == '\r' || c == '\n') ? ' ' : c;
    }
    dst[out] = '\0';
}

static int sc_ends_with(const char *s, const char *suffix) {
    u64 slen = sc_strlen(s);
    u64 nlen = sc_strlen(suffix);
    if (nlen > slen) return 0;
    return sc_strcmp(s + (slen - nlen), suffix) == 0;
}

static u64 sc_hash64(const char *data, u64 len) {
    u64 h = 14695981039346656037ULL;
    for (u64 i = 0; i < len; ++i) {
        h ^= (u8)data[i];
        h *= 1099511628211ULL;
    }
    h ^= h >> 30;
    h *= 0xbf58476d1ce4e5b9ULL;
    h ^= h >> 27;
    return h ? h : 1ULL;
}

static u64 sc_fingerprint(u8 category, const char *path, const char *key) {
    char combined[320];
    StrBuf sb = sb_from_buf(combined, sizeof combined);
    sb_u64(&sb, (u64)category);
    sb_char(&sb, '|');
    sb_cstr(&sb, path ? path : "");
    sb_char(&sb, '|');
    sb_cstr(&sb, key ? key : "");
    return sc_hash64(combined, sb.len);
}

static void sc_strip_strings(const char *line, u64 len, char *out, u64 cap) {
    u64 w = 0;
    int in_dq = 0, in_sq = 0, esc = 0;
    for (u64 i = 0; i < len && w + 1 < cap; ++i) {
        char c = line[i];
        if (esc) {
            esc = 0;
            out[w++] = ' ';
            continue;
        }
        if (in_dq) {
            if (c == '\\') esc = 1;
            else if (c == '"') in_dq = 0;
            out[w++] = ' ';
            continue;
        }
        if (in_sq) {
            if (c == '\\') esc = 1;
            else if (c == '\'') in_sq = 0;
            out[w++] = ' ';
            continue;
        }
        if (c == '"') {
            in_dq = 1;
            out[w++] = ' ';
            continue;
        }
        if (c == '\'') {
            in_sq = 1;
            out[w++] = ' ';
            continue;
        }
        if (c == '/' && i + 1 < len && line[i + 1] == '/') break;
        out[w++] = c;
    }
    out[w] = '\0';
}

static int sc_is_comment_line(const char *line, u64 len) {
    u64 i = 0;
    while (i < len && (line[i] == ' ' || line[i] == '\t')) i++;
    if (i >= len) return 1;
    if (line[i] == '/' && i + 1 < len && (line[i + 1] == '/' || line[i + 1] == '*')) return 1;
    if (line[i] == '*') return 1;
    if (line[i] == '#' && !(i + 7 < len && sc_strncmp(line + i, "#define", 7) == 0)) return 1;
    return 0;
}

static int sc_is_schema_path(const char *path) {
    if (!path || !*path) return 0;
    if (sc_strncmp(path, "include/", 8) == 0 && sc_ends_with(path, ".h")) return 1;
    if (sc_ends_with(path, "app_state.h") || sc_ends_with(path, "guest_ipc.h") ||
        sc_ends_with(path, "plugin_api.h") || sc_ends_with(path, "project_view.h")) {
        return 1;
    }
    return 0;
}

static int sc_is_code_path(const char *path) {
    return sc_ends_with(path, ".c") || sc_ends_with(path, ".h") ||
           sc_ends_with(path, ".cc") || sc_ends_with(path, ".cpp") ||
           sc_ends_with(path, ".hpp") || sc_ends_with(path, ".py") ||
           sc_ends_with(path, ".rs") || sc_ends_with(path, ".go") ||
           sc_ends_with(path, ".js") || sc_ends_with(path, ".ts");
}

static int sc_is_test_path(const char *path) {
    u64 len = sc_strlen(path);
    return sc_strcasestr_n(path, len, "test") != 0 || sc_strcasestr_n(path, len, "spec") != 0;
}

static int sc_is_manifest_path(const char *path) {
    const char *base = path;
    for (const char *p = path; *p; ++p) if (*p == '/') base = p + 1;
    return !sc_strcmp(base, "Makefile") || !sc_strcmp(base, "CMakeLists.txt") ||
           !sc_strcmp(base, "meson.build") || !sc_strcmp(base, "package.json") ||
           !sc_strcmp(base, "Cargo.toml") || !sc_strcmp(base, "go.mod") ||
           !sc_strcmp(base, "pyproject.toml") || !sc_strcmp(base, "requirements.txt") ||
           !sc_strcmp(path, "Packages/manifest.json") || sc_ends_with(base, ".csproj");
}

static int sc_is_readme_path(const char *path) {
    const char *base = path;
    for (const char *p = path; *p; ++p) if (*p == '/') base = p + 1;
    static const char tag[7] = "readme";
    for (int i = 0; i < 6; ++i) {
        if (!base[i] || sc_lower(base[i]) != tag[i]) return 0;
    }
    return 1;
}

static int sc_is_useful_description(const char *text) {
    u64 length = sc_strlen(text);
    if (length < 12) return 0;
    if (text[0] == '!' || text[0] == '[' || text[0] == '`' || text[0] == '=' ||
        text[0] == '-' || text[0] == '<' || text[0] == '#' || text[0] == '{' ||
        text[0] == '}') {
        return 0;
    }
    if (sc_strcasestr_n(text, length, "copyright") ||
        sc_strcasestr_n(text, length, "permission is hereby") ||
        sc_strcasestr_n(text, length, "spdx-license") ||
        sc_strcasestr_n(text, length, "all rights reserved") ||
        sc_strcasestr_n(text, length, "http://") ||
        sc_strcasestr_n(text, length, "https://") ||
        sc_strcasestr_n(text, length, "#include") ||
        sc_strcasestr_n(text, length, "#ifndef") ||
        sc_strcasestr_n(text, length, "#define") ||
        sc_strcasestr_n(text, length, "pragma once")) {
        return 0;
    }
    int letters = 0;
    for (u64 i = 0; i < length; ++i) {
        char c = text[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) letters++;
    }
    return letters >= 10;
}

static void sc_extract_sentence(const char *raw, u64 raw_len, char out[160]) {
    out[0] = '\0';
    u64 pos = 0;
    while (pos < raw_len && (raw[pos] == ' ' || raw[pos] == '\t' ||
                             raw[pos] == '/' || raw[pos] == '*' ||
                             raw[pos] == '#' || raw[pos] == '>')) {
        pos++;
    }
    u64 end = raw_len;
    while (end > pos && (raw[end - 1] == ' ' || raw[end - 1] == '\t' ||
                         raw[end - 1] == '*' || raw[end - 1] == '/' ||
                         raw[end - 1] == '\r' || raw[end - 1] == '\n')) {
        end--;
    }
    if (end <= pos) return;
    char cleaned[160];
    sc_trim_copy(raw + pos, end - pos, cleaned, sizeof cleaned);
    if (!sc_is_useful_description(cleaned)) return;
    u64 len = sc_strlen(cleaned);
    for (u64 i = 24; i + 1 < len; ++i) {
        if ((cleaned[i] == '.' || cleaned[i] == '!' || cleaned[i] == '?') &&
            cleaned[i + 1] == ' ') {
            cleaned[i + 1] = '\0';
            break;
        }
    }
    sc_copy(out, 160, cleaned);
}

static int sc_extract_vendor_root(const char *path, char *out_root, u64 cap) {
    static const char *const prefixes[] = {
        "third_party/", "vendor/", "external/", "deps/", "extern/", "submodules/"
    };
    for (int i = 0; i < 6; ++i) {
        u64 plen = sc_strlen(prefixes[i]);
        if (sc_strncmp(path, prefixes[i], plen) == 0) {
            const char *rest = path + plen;
            if (!*rest) return 0;
            const char *slash = rest;
            while (*slash && *slash != '/') slash++;
            u64 seg = (u64)(slash - rest);
            if (seg == 0) return 0;
            StrBuf sb = sb_from_buf(out_root, cap);
            sb_cstr(&sb, prefixes[i]);
            for (u64 k = 0; k < seg; ++k) sb_char(&sb, rest[k]);
            return 1;
        }
    }
    return 0;
}

static int sc_is_pure_const_expr(const char *val) {
    if (!val || !*val) return 0;
    int has_digit = 0;
    for (const char *p = val; *p; ++p) {
        char c = *p;
        if (sc_is_digit(c)) {
            has_digit = 1;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '(' || c == ')' || c == '+' || c == '-' ||
            c == '*' || c == '/' || c == '<' || c == '>' || c == '|' || c == '&' ||
            c == '~' || c == 'x' || c == 'X' || c == 'u' || c == 'U' || c == 'l' ||
            c == 'L' || c == '.' || c == 'f' || c == 'F') continue;
        if ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) continue;
        if (sc_is_upper(c) || c == '_') continue;
        return 0;
    }
    return has_digit;
}

static int sc_is_trivial_val(const char *val) {
    return !sc_strcmp(val, "0") || !sc_strcmp(val, "1") || !sc_strcmp(val, "-1") ||
           !sc_strcmp(val, "0u") || !sc_strcmp(val, "1u") || !sc_strcmp(val, "0U") ||
           !sc_strcmp(val, "1U") || !sc_strcmp(val, "0.0f") || !sc_strcmp(val, "1.0f");
}

static int sc_looks_like_cap_name(const char *name) {
    u64 len = sc_strlen(name);
    if (len < 3) return 0;
    if (!sc_is_upper(name[0])) return 0;
    int has_cap_word = 0;
    if (sc_strcasestr_n(name, len, "max") || sc_strcasestr_n(name, len, "limit") ||
        sc_strcasestr_n(name, len, "timeout") || sc_strcasestr_n(name, len, "budget") ||
        sc_strcasestr_n(name, len, "capacity") || sc_strcasestr_n(name, len, "depth") ||
        sc_strcasestr_n(name, len, "bytes") || sc_strcasestr_n(name, len, "pages") ||
        sc_strcasestr_n(name, len, "slots") || sc_strcasestr_n(name, len, "pool") ||
        sc_strcasestr_n(name, len, "quota") || sc_strcasestr_n(name, len, "retry") ||
        sc_strcasestr_n(name, len, "retries") || sc_strcasestr_n(name, len, "window")) {
        has_cap_word = 1;
    }
    if (!has_cap_word && (sc_ends_with(name, "_CAP") || sc_strstr_n(name, len, "_CAP_") != 0)) {
        has_cap_word = 1;
    }
    return has_cap_word;
}

static int sc_extract_const(const char *line, u64 len, char *out_name, u64 name_cap,
                            char *out_val, u64 val_cap) {
    u64 pos = 0;
    while (pos < len && (line[pos] == ' ' || line[pos] == '\t')) pos++;
    if (pos >= len) return 0;

    /* Fast reject: only lines starting with #define, const/constexpr, or an uppercase identifier can define a cap. */
    if (line[pos] != '#' && !sc_is_upper(line[pos]) &&
        !(line[pos] == 'c' && pos + 5 < len && sc_strncmp(line + pos, "const", 5) == 0) &&
        !(line[pos] == 's' && pos + 6 < len && sc_strncmp(line + pos, "static", 6) == 0)) {
        return 0;
    }
    if (pos + 7 < len && sc_strncmp(line + pos, "#define", 7) == 0 && sc_is_space(line[pos + 7])) {
        pos += 7;
        while (pos < len && (line[pos] == ' ' || line[pos] == '\t')) pos++;
        u64 ns = pos;
        while (pos < len && sc_is_id_char(line[pos])) pos++;
        u64 nlen = pos - ns;
        if (nlen < 3 || nlen >= name_cap) return 0;
        if (pos < len && line[pos] == '(') return 0; /* function-like macro */
        while (pos < len && (line[pos] == ' ' || line[pos] == '\t')) pos++;
        if (pos >= len) return 0;
        u64 ve = len;
        for (u64 k = pos; k + 1 < ve; ++k) {
            if (line[k] == '/' && (line[k + 1] == '/' || line[k + 1] == '*')) {
                ve = k;
                break;
            }
        }
        sc_trim_copy(line + pos, ve - pos, out_val, val_cap);
        if (!sc_is_pure_const_expr(out_val)) return 0;
        for (u64 k = 0; k < nlen; ++k) out_name[k] = line[ns + k];
        out_name[nlen] = '\0';
        return sc_looks_like_cap_name(out_name) && !sc_is_trivial_val(out_val);
    }

    /* const / enum constant: `NAME = VALUE,` or `const T NAME = VALUE;` */
    int has_eq = 0;
    u64 eq = 0;
    for (u64 i = pos; i < len; ++i) {
        if (line[i] == '=' && (i + 1 >= len || line[i + 1] != '=') &&
            (i == 0 || (line[i - 1] != '!' && line[i - 1] != '<' && line[i - 1] != '>'))) {
            has_eq = 1;
            eq = i;
            break;
        }
    }
    if (!has_eq) return 0;
    int is_decl_const = (sc_contains_word(line + pos, eq - pos, "const") ||
                         sc_contains_word(line + pos, eq - pos, "constexpr"));
    u64 end_id = eq;
    while (end_id > pos && (line[end_id - 1] == ' ' || line[end_id - 1] == '\t')) end_id--;
    u64 start_id = end_id;
    while (start_id > pos && sc_is_id_char(line[start_id - 1])) start_id--;
    u64 nlen = end_id - start_id;
    if (nlen < 3 || nlen >= name_cap) return 0;
    if (!is_decl_const && start_id != pos) return 0; /* require pure enum line or const decl */

    u64 vs = eq + 1;
    u64 ve = len;
    for (u64 k = vs; k < ve; ++k) {
        if (line[k] == ',' || line[k] == ';' ||
            (line[k] == '/' && k + 1 < ve && (line[k + 1] == '/' || line[k + 1] == '*'))) {
            ve = k;
            break;
        }
    }
    sc_trim_copy(line + vs, ve - vs, out_val, val_cap);
    if (!sc_is_pure_const_expr(out_val)) return 0;
    for (u64 k = 0; k < nlen; ++k) out_name[k] = line[start_id + k];
    out_name[nlen] = '\0';
    return sc_looks_like_cap_name(out_name) && !sc_is_trivial_val(out_val);
}

/* --- Collector helpers --- */

static void collector_add(ScanCollector *col, u8 category, u8 severity,
                          const char *path, unsigned line, const char *key,
                          const char *title, const char *detail) {
    u64 fp = sc_fingerprint(category, path, key);
    for (int i = 0; i < col->count; ++i) {
        if (col->items[i].fingerprint == fp) return;
    }
    col->total_found++;
    if (col->count >= SCAN_COLLECT_MAX) return;
    ProjectDecision *item = &col->items[col->count++];
    for (u64 b = 0; b < sizeof(*item); ++b) ((u8 *)item)[b] = 0;
    item->fingerprint = fp;
    item->line = line;
    item->category = category;
    item->severity = severity;
    item->status = PROJECT_DECISION_PENDING;
    sc_copy(item->path, sizeof item->path, path ? path : "");
    sc_copy(item->title, sizeof item->title, title ? title : "");
    sc_copy(item->detail, sizeof item->detail, detail ? detail : "");
}

static void flush_schema_summary(ScanCollector *col, const ScanSchemaSummary *s) {
    if (!s || !s->path[0] || s->structural_changes <= 0) return;
    char title[96];
    StrBuf sb = sb_from_buf(title, sizeof title);
    sb_cstr(&sb, "ABI/state layout changed (+");
    sb_u64(&sb, (u64)s->added_lines);
    sb_cstr(&sb, " / -");
    sb_u64(&sb, (u64)s->removed_lines);
    sb_char(&sb, ')');
    collector_add(col, PROJECT_DECISION_SCHEMA, PROJECT_DECISION_SEVERITY_HIGH,
                  s->path, s->first_line ? s->first_line : 1u, "schema_file",
                  title, s->sample[0] ? s->sample : s->path);
}

static void flush_added_caps(ScanCollector *col, const ScanAddedCapSummary *caps) {
    if (!caps || !caps->path[0] || caps->count <= 0) return;
    char title[96];
    char key[80];
    if (caps->count == 1) {
        StrBuf t = sb_from_buf(title, sizeof title);
        sb_cstr(&t, "Hard limit added: ");
        sb_cstr(&t, caps->first_name);
        sb_cstr(&t, " = ");
        sb_cstr(&t, caps->first_value);
        collector_add(col, PROJECT_DECISION_CAP, PROJECT_DECISION_SEVERITY_MEDIUM,
                      caps->path, caps->first_line ? caps->first_line : 1u, caps->first_name,
                      title, caps->first_line_text);
    } else {
        StrBuf t = sb_from_buf(title, sizeof title);
        sb_u64(&t, (u64)caps->count);
        sb_cstr(&t, " limits added (");
        sb_cstr(&t, caps->first_name);
        sb_cstr(&t, ", ...)");
        collector_add(col, PROJECT_DECISION_CAP, PROJECT_DECISION_SEVERITY_MEDIUM,
                      caps->path, caps->first_line ? caps->first_line : 1u, "caps_grouped",
                      title, caps->summary);
    }
}

static void add_manifest_tok(ScanManifestDep list[SCAN_MANIFEST_DEPS_MAX], int *count,
                             const char *tok, unsigned line) {
    if (!tok || !*tok || *count >= SCAN_MANIFEST_DEPS_MAX) return;
    for (int i = 0; i < *count; ++i) {
        if (sc_strcmp(list[i].token, tok) == 0) return;
    }
    sc_copy(list[*count].token, sizeof list[*count].token, tok);
    list[*count].line = line;
    (*count)++;
}

static void collect_manifest_line(const char *path, const char *line, u64 len, unsigned line_no,
                                  ScanManifestDep list[SCAN_MANIFEST_DEPS_MAX], int *count) {
    if (sc_is_comment_line(line, len)) return;
    const char *base = path;
    for (const char *p = path; *p; ++p) if (*p == '/') base = p + 1;
    if (!sc_strcmp(base, "Makefile") || !sc_strcmp(base, "CMakeLists.txt") || !sc_strcmp(base, "meson.build")) {
        for (u64 i = 0; i + 2 < len; ++i) {
            if (line[i] == '-' && line[i + 1] == 'l' &&
                (i == 0 || line[i - 1] == ' ' || line[i - 1] == '\t' || line[i - 1] == '=') &&
                sc_is_id_start(line[i + 2])) {
                u64 e = i + 2;
                while (e < len && (sc_is_id_char(line[e]) || line[e] == '-' || line[e] == '+')) e++;
                char tok[64];
                u64 tl = e - i;
                if (tl >= 3 && tl < sizeof tok) {
                    for (u64 k = 0; k < tl; ++k) tok[k] = line[i + k];
                    tok[tl] = '\0';
                    add_manifest_tok(list, count, tok, line_no);
                }
                i = e;
            }
        }
        const char *fp = sc_strstr_n(line, len, "find_package(");
        if (fp) {
            const char *p = fp + 13;
            while (*p == ' ' || *p == '\t') p++;
            const char *s = p;
            while (*p && (sc_is_id_char(*p) || *p == '-' || *p == '.')) p++;
            u64 tl = (u64)(p - s);
            if (tl >= 2 && tl < 64) {
                char tok[64];
                for (u64 k = 0; k < tl; ++k) tok[k] = s[k];
                tok[tl] = '\0';
                add_manifest_tok(list, count, tok, line_no);
            }
        }
        return;
    }
    if (!sc_strcmp(base, "package.json") || !sc_strcmp(path, "Packages/manifest.json")) {
        u64 p = 0;
        while (p < len && (line[p] == ' ' || line[p] == '\t')) p++;
        if (p < len && line[p] == '"') {
            u64 s = p + 1, e = s;
            while (e < len && line[e] != '"') e++;
            u64 tl = e - s;
            if (tl >= 2 && tl < 64 && e + 1 < len && line[e + 1] == ':') {
                u64 a = e + 2;
                while (a < len && (line[a] == ' ' || line[a] == '\t')) a++;
                if (a + 2 < len && line[a] == '"' &&
                    (sc_is_digit(line[a + 1]) || line[a + 1] == '^' || line[a + 1] == '~' ||
                     line[a + 1] == '>' || line[a + 1] == '*' ||
                     (a + 6 < len && sc_strncmp(line + a + 1, "file:", 5) == 0) ||
                     (a + 4 < len && sc_strncmp(line + a + 1, "git", 3) == 0))) {
                    char tok[64];
                    for (u64 k = 0; k < tl; ++k) tok[k] = line[s + k];
                    tok[tl] = '\0';
                    add_manifest_tok(list, count, tok, line_no);
                }
            }
        }
        return;
    }
    if (!sc_strcmp(base, "requirements.txt") || !sc_strcmp(base, "Cargo.toml")) {
        u64 p = 0;
        while (p < len && (line[p] == ' ' || line[p] == '\t')) p++;
        if (p < len && sc_is_id_start(line[p])) {
            u64 s = p;
            while (p < len && (sc_is_id_char(line[p]) || line[p] == '-' || line[p] == '.')) p++;
            u64 tl = p - s;
            if (tl >= 2 && tl < 64 && p < len &&
                (line[p] == '=' || line[p] == '>' || line[p] == '<' || line[p] == ' ')) {
                char tok[64];
                for (u64 k = 0; k < tl; ++k) tok[k] = line[s + k];
                tok[tl] = '\0';
                if (sc_strcmp(tok, "name") && sc_strcmp(tok, "version") && sc_strcmp(tok, "edition")) {
                    add_manifest_tok(list, count, tok, line_no);
                }
            }
        }
    }
}

static void flush_manifest_deps(ScanCollector *col, const char *path,
                                ScanManifestDep added[SCAN_MANIFEST_DEPS_MAX], int added_count,
                                ScanManifestDep removed[SCAN_MANIFEST_DEPS_MAX], int removed_count) {
    if (!path || !*path) return;
    for (int i = 0; i < added_count; ++i) {
        int both = 0;
        for (int r = 0; r < removed_count; ++r) {
            if (sc_strcmp(added[i].token, removed[r].token) == 0) {
                both = 1;
                break;
            }
        }
        if (both) continue;
        char title[96], key[80];
        StrBuf t = sb_from_buf(title, sizeof title);
        sb_cstr(&t, "Dependency added: ");
        sb_cstr(&t, added[i].token);
        StrBuf k = sb_from_buf(key, sizeof key);
        sb_cstr(&k, "dep_add_");
        sb_cstr(&k, added[i].token);
        collector_add(col, PROJECT_DECISION_DEP, PROJECT_DECISION_SEVERITY_HIGH,
                      path, added[i].line ? added[i].line : 1u, key, title, path);
    }
    for (int i = 0; i < removed_count; ++i) {
        int both = 0;
        for (int a = 0; a < added_count; ++a) {
            if (sc_strcmp(removed[i].token, added[a].token) == 0) {
                both = 1;
                break;
            }
        }
        if (both) continue;
        char title[96], key[80];
        StrBuf t = sb_from_buf(title, sizeof title);
        sb_cstr(&t, "Dependency removed: ");
        sb_cstr(&t, removed[i].token);
        StrBuf k = sb_from_buf(key, sizeof key);
        sb_cstr(&k, "dep_rem_");
        sb_cstr(&k, removed[i].token);
        collector_add(col, PROJECT_DECISION_DEP, PROJECT_DECISION_SEVERITY_HIGH,
                      path, removed[i].line ? removed[i].line : 1u, key, title, path);
    }
}

static void format_dep_stats(int lines, unsigned bytes, char *dst, u64 cap) {
    StrBuf sb = sb_from_buf(dst, cap);
    if (lines >= 1000) {
        sb_u64(&sb, (u64)(lines / 1000));
        sb_char(&sb, '.');
        sb_u64(&sb, (u64)((lines % 1000) / 100));
        sb_cstr(&sb, "k ln, ");
    } else {
        sb_u64(&sb, (u64)Max(0, lines));
        sb_cstr(&sb, " ln, ");
    }
    if (bytes >= 1024u * 1024u) {
        sb_u64(&sb, bytes / (1024u * 1024u));
        sb_char(&sb, '.');
        sb_u64(&sb, ((bytes % (1024u * 1024u)) * 10u) / (1024u * 1024u));
        sb_cstr(&sb, " MB");
    } else if (bytes >= 1024u) {
        sb_u64(&sb, bytes / 1024u);
        sb_char(&sb, '.');
        sb_u64(&sb, ((bytes % 1024u) * 10u) / 1024u);
        sb_cstr(&sb, " KB");
    } else {
        sb_u64(&sb, bytes);
        sb_cstr(&sb, " B");
    }
}

static void scan_notes_or_log(ScanCollector *col, const char *buf, u64 len, const char *source_path, int parse_pipe_notes) {
    if (!buf || len == 0) return;
    static const char *const prefixes[] = {
        "Decision:", "Assumption:", "Tradeoff:", "Workaround:", "Caveat:", "Constraint:"
    };
    u64 pos = 0;
    unsigned line_no = 1;
    while (pos < len) {
        u64 end = pos;
        while (end < len && buf[end] != '\n') end++;
        char trimmed[256];
        sc_trim_copy(buf + pos, end - pos, trimmed, sizeof trimmed);
        if (trimmed[0] && trimmed[0] != '#') {
            int handled = 0;
            if (parse_pipe_notes) {
                char *bars[4];
                int bar_count = 0;
                bars[bar_count++] = trimmed;
                for (char *p = trimmed; *p && bar_count < 4; ++p) {
                    if (*p == '|') {
                        *p = '\0';
                        bars[bar_count++] = p + 1;
                    }
                }
                if (bar_count >= 2) {
                    u8 category = PROJECT_DECISION_NOTE;
                    char path[128];
                    sc_copy(path, sizeof path, source_path);
                    unsigned target_line = line_no;
                    char title[96] = "";
                    char detail[160] = "";
                    int path_i = -1, title_i = 0, detail_i = 1;
                    if (bar_count >= 3) {
                        char first[32];
                        sc_trim_copy(bars[0], sc_strlen(bars[0]), first, sizeof first);
                        for (char *q = first; *q; ++q) *q = sc_lower(*q);
                        if (!sc_strcmp(first, "cap")) category = PROJECT_DECISION_CAP;
                        else if (!sc_strcmp(first, "fallback")) category = PROJECT_DECISION_FALLBACK;
                        else if (!sc_strcmp(first, "footprint")) category = PROJECT_DECISION_FOOTPRINT;
                        else if (!sc_strcmp(first, "schema")) category = PROJECT_DECISION_SCHEMA;
                        else if (!sc_strcmp(first, "test")) category = PROJECT_DECISION_TEST;
                        else if (!sc_strcmp(first, "dep") || !sc_strcmp(first, "lib")) category = PROJECT_DECISION_DEP;
                        else if (!sc_strcmp(first, "note") || !sc_strcmp(first, "decision")) category = PROJECT_DECISION_NOTE;
                        else {
                            path_i = 0;
                            title_i = 1;
                            detail_i = 2;
                        }
                        if (path_i < 0) {
                            path_i = 1;
                            title_i = 2;
                            detail_i = bar_count >= 4 ? 3 : -1;
                        }
                    }
                    if (path_i >= 0) {
                        char loc[128];
                        sc_trim_copy(bars[path_i], sc_strlen(bars[path_i]), loc, sizeof loc);
                        char *colon = 0;
                        for (char *q = loc; *q; ++q) if (*q == ':') colon = q;
                        if (colon && sc_is_digit(colon[1])) {
                            *colon = '\0';
                            unsigned v = 0;
                            for (char *q = colon + 1; sc_is_digit(*q); ++q) v = v * 10u + (unsigned)(*q - '0');
                            target_line = v;
                        }
                        if (loc[0]) sc_copy(path, sizeof path, loc);
                    }
                    sc_trim_copy(bars[title_i], sc_strlen(bars[title_i]), title, sizeof title);
                    if (detail_i >= 0) sc_trim_copy(bars[detail_i], sc_strlen(bars[detail_i]), detail, sizeof detail);
                    if (title[0]) {
                        collector_add(col, category, PROJECT_DECISION_SEVERITY_MEDIUM,
                                      path, target_line, title, title, detail);
                        handled = 1;
                    }
                }
            }
            if (!handled) {
                for (int p = 0; p < 6; ++p) {
                    u64 plen = sc_strlen(prefixes[p]);
                    if (sc_strncmp(trimmed, prefixes[p], plen) == 0) {
                        const char *body = trimmed + plen;
                        while (*body == ' ' || *body == '\t') body++;
                        char title[96], key[80];
                        StrBuf t = sb_from_buf(title, sizeof title);
                        sb_cstr(&t, prefixes[p]);
                        sb_char(&t, ' ');
                        sb_cstr(&t, body);
                        StrBuf k = sb_from_buf(key, sizeof key);
                        sb_cstr(&k, "trailer_");
                        sb_cstr(&k, prefixes[p]);
                        sb_char(&k, '_');
                        sb_cstr(&k, body);
                        collector_add(col, PROJECT_DECISION_NOTE, PROJECT_DECISION_SEVERITY_MEDIUM,
                                      source_path, line_no, key, title, body);
                        break;
                    }
                }
            }
        }
        pos = (end < len) ? end + 1 : len;
        line_no++;
    }
}

static void scan_diff_buffer(ScanCollector *col, const char *diff, u64 diff_len) {
    if (!diff || diff_len == 0) return;
    char current_path[128] = "";
    unsigned new_line = 0;
    int file_is_new = 0;
    int file_is_deleted = 0;
    int file_is_code = 0;
    int file_is_schema = 0;
    int file_is_test = 0;
    int file_is_manifest = 0;
    int file_is_readme = 0;
    int vendor_file_lines = 0;
    ScanRemovedConst removed_consts[SCAN_REMOVED_CONST_MAX];
    int removed_const_count = 0;
    ScanSchemaSummary schema;
    for (u64 b = 0; b < sizeof schema; ++b) ((u8 *)&schema)[b] = 0;
    ScanAddedCapSummary added_caps;
    for (u64 b = 0; b < sizeof added_caps; ++b) ((u8 *)&added_caps)[b] = 0;
    ScanManifestDep man_add[SCAN_MANIFEST_DEPS_MAX];
    ScanManifestDep man_rem[SCAN_MANIFEST_DEPS_MAX];
    int man_add_count = 0, man_rem_count = 0;
    ScanVendorDep vendor_deps[SCAN_VENDOR_DEPS_MAX];
    int vendor_count = 0;
    int current_vendor = -1;

    u64 pos = 0;
    while (pos < diff_len) {
        u64 end = pos;
        while (end < diff_len && diff[end] != '\n') end++;
        const char *line = diff + pos;
        u64 len = end - pos;
        if (len > 0 && line[len - 1] == '\r') len--;
        pos = (end < diff_len) ? end + 1 : diff_len;

        if (len >= 11 && sc_strncmp(line, "diff --git ", 11) == 0) {
            flush_schema_summary(col, &schema);
            flush_added_caps(col, &added_caps);
            flush_manifest_deps(col, current_path, man_add, man_add_count, man_rem, man_rem_count);
            for (u64 b = 0; b < sizeof schema; ++b) ((u8 *)&schema)[b] = 0;
            for (u64 b = 0; b < sizeof added_caps; ++b) ((u8 *)&added_caps)[b] = 0;
            man_add_count = 0;
            man_rem_count = 0;
            removed_const_count = 0;
            current_path[0] = '\0';
            new_line = 0;
            file_is_new = 0;
            file_is_deleted = 0;
            file_is_code = 0;
            file_is_schema = 0;
            file_is_test = 0;
            file_is_manifest = 0;
            file_is_readme = 0;
            vendor_file_lines = 0;
            current_vendor = -1;
            const char *bpos = sc_strstr_n(line, len, " b/");
            if (bpos) {
                u64 blen = (u64)((line + len) - (bpos + 3));
                if (blen >= sizeof current_path) blen = sizeof current_path - 1;
                for (u64 k = 0; k < blen; ++k) current_path[k] = bpos[3 + k];
                current_path[blen] = '\0';
                file_is_code = sc_is_code_path(current_path);
                file_is_schema = sc_is_schema_path(current_path);
                file_is_test = sc_is_test_path(current_path);
                file_is_manifest = sc_is_manifest_path(current_path);
                file_is_readme = sc_is_readme_path(current_path);
                char vroot[128];
                if (sc_extract_vendor_root(current_path, vroot, sizeof vroot)) {
                    for (int vi = 0; vi < vendor_count; ++vi) {
                        if (sc_strcmp(vendor_deps[vi].dep_root, vroot) == 0) {
                            current_vendor = vi;
                            break;
                        }
                    }
                    if (current_vendor < 0 && vendor_count < SCAN_VENDOR_DEPS_MAX) {
                        current_vendor = vendor_count++;
                        for (u64 b = 0; b < sizeof(ScanVendorDep); ++b) ((u8 *)&vendor_deps[current_vendor])[b] = 0;
                        sc_copy(vendor_deps[current_vendor].dep_root, sizeof vendor_deps[current_vendor].dep_root, vroot);
                        sc_copy(vendor_deps[current_vendor].first_path, sizeof vendor_deps[current_vendor].first_path, current_path);
                    }
                }
            }
            continue;
        }
        if (len >= 13 && sc_strncmp(line, "new file mode", 13) == 0) {
            file_is_new = 1;
            if (current_vendor >= 0) vendor_deps[current_vendor].added_files++;
            continue;
        }
        if (len >= 17 && sc_strncmp(line, "deleted file mode", 17) == 0) {
            file_is_deleted = 1;
            if (current_vendor >= 0) vendor_deps[current_vendor].removed_files++;
            continue;
        }
        if (len >= 3 && sc_strncmp(line, "@@ ", 3) == 0) {
            const char *plus = sc_strstr_n(line, len, "+");
            if (plus) {
                unsigned v = 0;
                const char *p = plus + 1;
                while (p < line + len && sc_is_digit(*p)) {
                    v = v * 10u + (unsigned)(*p - '0');
                    p++;
                }
                new_line = v;
            }
            removed_const_count = 0;
            continue;
        }
        if (len >= 3 && (sc_strncmp(line, "+++", 3) == 0 || sc_strncmp(line, "---", 3) == 0)) continue;
        if (!current_path[0] || len == 0) continue;

        char prefix = line[0];
        const char *content = line + 1;
        u64 clen = len - 1;

        if (current_vendor >= 0) {
            ScanVendorDep *dep = &vendor_deps[current_vendor];
            if (prefix == '+') {
                dep->added_lines++;
                dep->added_bytes += (unsigned)(clen + 1);
            } else if (prefix == '-') {
                dep->removed_lines++;
                dep->removed_bytes += (unsigned)(clen + 1);
            }
            if ((prefix == '+' || prefix == '-') && vendor_file_lines < 48) {
                vendor_file_lines++;
                if (file_is_readme && !dep->has_readme_desc) {
                    char sentence[160];
                    sc_extract_sentence(content, clen, sentence);
                    if (sentence[0]) {
                        sc_copy(dep->desc, sizeof dep->desc, sentence);
                        dep->has_readme_desc = 1;
                    }
                } else if (!dep->desc[0] && sc_is_comment_line(content, clen)) {
                    char sentence[160];
                    sc_extract_sentence(content, clen, sentence);
                    if (sentence[0]) {
                        sc_copy(dep->desc, sizeof dep->desc, sentence);
                    }
                }
            }
            if (prefix == ' ' || prefix == '+') new_line++;
            continue;
        }

        if (file_is_manifest) {
            if (prefix == '+') {
                collect_manifest_line(current_path, content, clen, new_line, man_add, &man_add_count);
                new_line++;
            } else if (prefix == '-') {
                collect_manifest_line(current_path, content, clen, new_line, man_rem, &man_rem_count);
            } else if (prefix == ' ') {
                new_line++;
            }
            continue;
        }

        if (!file_is_code) {
            if (prefix == ' ' || prefix == '+') new_line++;
            continue;
        }
        if (prefix == ' ') {
            new_line++;
            continue;
        }

        int cur_is_schema = file_is_schema;
        int cur_is_test = file_is_test;
        char trimmed[160];
        trimmed[0] = '\0';
        int trimmed_ready = 0;
#define ENSURE_TRIMMED() do { if (!trimmed_ready) { sc_trim_copy(content, clen, trimmed, sizeof trimmed); trimmed_ready = 1; } } while (0)

        if (prefix == '-') {
            if (!sc_is_comment_line(content, clen)) {
                char cname[64], cval[64];
                if (sc_extract_const(content, clen, cname, sizeof cname, cval, sizeof cval) &&
                    removed_const_count < SCAN_REMOVED_CONST_MAX) {
                    sc_copy(removed_consts[removed_const_count].identifier, 64, cname);
                    sc_copy(removed_consts[removed_const_count].value, 64, cval);
                    removed_consts[removed_const_count].line = new_line;
                    removed_const_count++;
                }
                if (cur_is_schema) {
                    schema.removed_lines++;
                    if (sc_strstr_n(content, clen, "struct") || sc_strstr_n(content, clen, "enum") ||
                        sc_strstr_n(content, clen, "typedef") || sc_strstr_n(content, clen, ";")) {
                        if (!schema.path[0]) {
                            ENSURE_TRIMMED();
                            sc_copy(schema.path, sizeof schema.path, current_path);
                            schema.first_line = new_line ? new_line : 1u;
                            sc_copy(schema.sample, sizeof schema.sample, trimmed);
                        }
                        schema.structural_changes++;
                    }
                }
                if (cur_is_test &&
                    (sc_strstr_n(content, clen, "assert(") || sc_strstr_n(content, clen, "ASSERT") ||
                     sc_strstr_n(content, clen, "assert ") || sc_strstr_n(content, clen, "EXPECT_"))) {
                    ENSURE_TRIMMED();
                    collector_add(col, PROJECT_DECISION_TEST, PROJECT_DECISION_SEVERITY_HIGH,
                                  current_path, new_line ? new_line : 1u, "removed_assert",
                                  "Assertion removed from test", trimmed);
                }
            }
            continue;
        }

        if (prefix == '+') {
            unsigned cur_line = new_line ? new_line : 1u;
            new_line++;
            if (sc_is_comment_line(content, clen)) continue;

            /* 1. Cap added/changed */
            char cname[64], cval[64];
            if (sc_extract_const(content, clen, cname, sizeof cname, cval, sizeof cval)) {
                int matched_old = -1;
                for (int r = 0; r < removed_const_count; ++r) {
                    if (sc_strcmp(removed_consts[r].identifier, cname) == 0) {
                        matched_old = r;
                        break;
                    }
                }
                if (matched_old >= 0) {
                    if (sc_strcmp(removed_consts[matched_old].value, cval) != 0) {
                        char title[96], detail[160];
                        StrBuf t = sb_from_buf(title, sizeof title);
                        sb_cstr(&t, "Limit changed: ");
                        sb_cstr(&t, cname);
                        StrBuf d = sb_from_buf(detail, sizeof detail);
                        sb_cstr(&d, removed_consts[matched_old].value);
                        sb_cstr(&d, " -> ");
                        sb_cstr(&d, cval);
                        collector_add(col, PROJECT_DECISION_CAP, PROJECT_DECISION_SEVERITY_HIGH,
                                      current_path, cur_line, cname, title, detail);
                    }
                } else {
                    if (!added_caps.path[0]) {
                        ENSURE_TRIMMED();
                        sc_copy(added_caps.path, sizeof added_caps.path, current_path);
                        added_caps.first_line = cur_line;
                        sc_copy(added_caps.first_name, sizeof added_caps.first_name, cname);
                        sc_copy(added_caps.first_value, sizeof added_caps.first_value, cval);
                        sc_copy(added_caps.first_line_text, sizeof added_caps.first_line_text, trimmed);
                        StrBuf s = sb_from_buf(added_caps.summary, sizeof added_caps.summary);
                        sb_cstr(&s, cname);
                        sb_char(&s, '=');
                        sb_cstr(&s, cval);
                    } else if (added_caps.count < 4) {
                        u64 slen = sc_strlen(added_caps.summary);
                        if (slen + 4 < sizeof added_caps.summary) {
                            StrBuf s = sb_from_buf(added_caps.summary + slen, sizeof added_caps.summary - slen);
                            sb_cstr(&s, ", ");
                            sb_cstr(&s, cname);
                            sb_char(&s, '=');
                            sb_cstr(&s, cval);
                        }
                    }
                    added_caps.count++;
                }
            }

            /* 2. Schema / ABI header changes */
            if (cur_is_schema) {
                schema.added_lines++;
                if (sc_strstr_n(content, clen, "struct") || sc_strstr_n(content, clen, "enum") ||
                    sc_strstr_n(content, clen, "typedef") || sc_strstr_n(content, clen, "(*") ||
                    sc_strstr_n(content, clen, ";")) {
                    if (!schema.path[0]) {
                        ENSURE_TRIMMED();
                        sc_copy(schema.path, sizeof schema.path, current_path);
                        schema.first_line = cur_line;
                        sc_copy(schema.sample, sizeof schema.sample, trimmed);
                    }
                    schema.structural_changes++;
                }
            }

            /* 3. Fallback / silent capacity truncation & 4. Footprint & 5. Test skip */
            int may_fallback = (sc_strstr_n(content, clen, "return") != 0);
            int may_fp = (sc_strstr_n(content, clen, "(") != 0 || sc_strstr_n(content, clen, "no_sanitize") != 0);
            if (!may_fallback && !may_fp && !cur_is_test) continue;

            char code_only[256];
            sc_strip_strings(content, clen, code_only, sizeof code_only);
            u64 colen = sc_strlen(code_only);
            if (may_fallback && sc_strstr_n(code_only, colen, "return") &&
                (sc_strstr_n(code_only, colen, "_MAX") || sc_strstr_n(code_only, colen, "_LIMIT") ||
                 sc_strstr_n(code_only, colen, "MAX_")) &&
                !sc_strstr_n(code_only, colen, "snprintf") &&
                !sc_strstr_n(code_only, colen, "PATH_MAX") &&
                !sc_strstr_n(code_only, colen, "sizeof") &&
                (sc_strstr_n(code_only, colen, ">=") || sc_strstr_n(code_only, colen, ">"))) {
                ENSURE_TRIMMED();
                collector_add(col, PROJECT_DECISION_FALLBACK, PROJECT_DECISION_SEVERITY_MEDIUM,
                              current_path, cur_line, "capacity_drop",
                              "Silent drop/truncation on capacity guard", trimmed);
            }

            /* 4. Footprint (OS/process/network/sanitizer) */
            if (may_fp && !sc_strstr_n(content, clen, "fprintf(") && !sc_strstr_n(content, clen, "printf(") &&
                !sc_strstr_n(content, clen, "snprintf(")) {
                const char *fp_title = 0;
                const char *fp_key = 0;
                if (sc_contains_word(code_only, colen, "popen") || sc_contains_word(code_only, colen, "system")) {
                    fp_title = "Shell subprocess invocation added";
                    fp_key = "fp_shell";
                } else if (sc_contains_word(code_only, colen, "socket") || sc_contains_word(code_only, colen, "connect")) {
                    fp_title = "Network/IPC socket call added";
                    fp_key = "fp_socket";
                } else if (sc_contains_word(code_only, colen, "dlopen") || sc_contains_word(code_only, colen, "dlsym")) {
                    fp_title = "Dynamic module loading added";
                    fp_key = "fp_dlopen";
                } else if (sc_strstr_n(code_only, colen, "no_sanitize")) {
                    fp_title = "Sanitizer instrumentation suppressed";
                    fp_key = "fp_nosan";
                }
                if (fp_title) {
                    ENSURE_TRIMMED();
                    if (trimmed[0] != '{') {
                        collector_add(col, PROJECT_DECISION_FOOTPRINT, PROJECT_DECISION_SEVERITY_HIGH,
                                      current_path, cur_line, fp_key, fp_title, trimmed);
                    }
                }
            }

            /* 5. Test skip / disable */
            if (cur_is_test &&
                (sc_strstr_n(code_only, colen, "skip(") || sc_strstr_n(code_only, colen, "pytest.skip") ||
                 sc_strstr_n(code_only, colen, "DISABLED_"))) {
                ENSURE_TRIMMED();
                collector_add(col, PROJECT_DECISION_TEST, PROJECT_DECISION_SEVERITY_HIGH,
                              current_path, cur_line, "check_suppressed", "Test skipped or disabled", trimmed);
            }
        }
#undef ENSURE_TRIMMED
    }

    flush_schema_summary(col, &schema);
    flush_added_caps(col, &added_caps);
    flush_manifest_deps(col, current_path, man_add, man_add_count, man_rem, man_rem_count);

    for (int i = 0; i < vendor_count; ++i) {
        const ScanVendorDep *dep = &vendor_deps[i];
        int is_added = (dep->added_files > 0 && dep->added_lines >= dep->removed_lines);
        int is_removed = (dep->removed_files > 0 && dep->added_files == 0);
        if (!is_added && !is_removed) continue;
        char stats[48], title[96], detail[160], key[144];
        int lines = is_added ? dep->added_lines : dep->removed_lines;
        unsigned bytes = is_added ? dep->added_bytes : dep->removed_bytes;
        int files = is_added ? dep->added_files : dep->removed_files;
        format_dep_stats(lines, bytes, stats, sizeof stats);
        StrBuf t = sb_from_buf(title, sizeof title);
        sb_cstr(&t, is_added ? "Dependency added: " : "Dependency removed: ");
        sb_cstr(&t, dep->dep_root);
        sb_cstr(&t, " (");
        sb_cstr(&t, stats);
        sb_char(&t, ')');
        if (dep->desc[0]) {
            sc_copy(detail, sizeof detail, dep->desc);
        } else {
            StrBuf d = sb_from_buf(detail, sizeof detail);
            sb_u64(&d, (u64)Max(0, files));
            sb_cstr(&d, files == 1 ? " file " : " files ");
            sb_cstr(&d, is_added ? "added (" : "removed (");
            sb_cstr(&d, stats);
            sb_char(&d, ')');
        }
        StrBuf k = sb_from_buf(key, sizeof key);
        sb_cstr(&k, is_added ? "vendor_add_" : "vendor_rem_");
        sb_cstr(&k, dep->dep_root);
        collector_add(col, PROJECT_DECISION_DEP, PROJECT_DECISION_SEVERITY_HIGH,
                      dep->first_path[0] ? dep->first_path : dep->dep_root, 1u, key, title, detail);
    }
    (void)file_is_new;
    (void)file_is_deleted;
}

static int decision_priority_key(const ProjectDecision *item) {
    int status_weight = 300;
    if (item->status == PROJECT_DECISION_ACCEPTED) status_weight = 0;
    else if (item->status == PROJECT_DECISION_REJECTED) status_weight = 240;
    else if (item->status == PROJECT_DECISION_EXPLAIN) status_weight = 230;
    else if (item->status == PROJECT_DECISION_LOCKED) status_weight = 100;
    int category_weight = 10;
    if (item->category == PROJECT_DECISION_DEP) category_weight = 34;
    else if (item->category == PROJECT_DECISION_TEST) category_weight = 30;
    else if (item->category == PROJECT_DECISION_SCHEMA) category_weight = 25;
    else if (item->category == PROJECT_DECISION_NOTE) category_weight = 22;
    else if (item->category == PROJECT_DECISION_CAP) category_weight = 18;
    else if (item->category == PROJECT_DECISION_FALLBACK) category_weight = 14;
    return status_weight + (int)item->severity * 40 + category_weight;
}

static int decision_rank(const ProjectDecision *a, const ProjectDecision *b) {
    int pa = decision_priority_key(a);
    int pb = decision_priority_key(b);
    if (pa != pb) return (pa > pb) ? -1 : 1;
    int cmp = sc_strcmp(a->path, b->path);
    if (cmp != 0) return cmp;
    if (a->line != b->line) return (a->line < b->line) ? -1 : 1;
    return (a->fingerprint < b->fingerprint) ? -1 : 1;
}

static void run_plugin_scan(AppState *state, const ProjectView *view) {
    g_collector.count = 0;
    g_collector.total_found = 0;
    if (!view) {
        g_scanned_count = 0;
        g_scanned_total = 0;
        return;
    }

    scan_diff_buffer(&g_collector, view->decision_raw_diff, (u64)view->decision_raw_diff_len);
    scan_notes_or_log(&g_collector, view->decision_raw_log, (u64)view->decision_raw_log_len, "git-log", 0);
    scan_notes_or_log(&g_collector, view->decision_raw_notes, (u64)view->decision_raw_notes_len, ".managerc_decisions", 1);

    /* Carry over Host-enriched details (e.g., README descriptions read from disk for DEP)
     * and merge any truncated tail items when raw diff exceeded 128 KiB. */
    for (int i = 0; i < view->decision_count && i < PROJECT_DECISIONS_MAX; ++i) {
        const ProjectDecision *host_item = &view->decisions[i];
        int found = -1;
        for (int j = 0; j < g_collector.count; ++j) {
            if (g_collector.items[j].fingerprint == host_item->fingerprint) {
                found = j;
                break;
            }
        }
        if (found >= 0) {
            g_collector.items[found].status = host_item->status;
            sc_copy(g_collector.items[found].note, sizeof g_collector.items[found].note, host_item->note);
            if (host_item->category == PROJECT_DECISION_DEP &&
                sc_strlen(host_item->detail) > sc_strlen(g_collector.items[found].detail)) {
                sc_copy(g_collector.items[found].detail, sizeof g_collector.items[found].detail, host_item->detail);
            }
        } else if (view->decision_raw_truncated && g_collector.count < SCAN_COLLECT_MAX) {
            g_collector.items[g_collector.count++] = *host_item;
            g_collector.total_found++;
        }
    }

    /* Iterative insertion sort by priority. */
    for (int i = 1; i < g_collector.count; ++i) {
        ProjectDecision cur = g_collector.items[i];
        int j = i - 1;
        while (j >= 0 && decision_rank(&cur, &g_collector.items[j]) < 0) {
            g_collector.items[j + 1] = g_collector.items[j];
            j--;
        }
        g_collector.items[j + 1] = cur;
    }

    int out_count = Min(g_collector.count, PROJECT_DECISIONS_MAX);
    for (int i = 0; i < out_count; ++i) g_scanned_items[i] = g_collector.items[i];
    g_scanned_count = out_count;
    g_scanned_total = g_collector.total_found;
    g_cached_revision = view->decision_revision;

    if (state) {
        state->scanned_rev = view->decision_revision;
        state->count = g_scanned_count;
        state->total_found = g_scanned_total;
        state->scan_generation++;
    }
}

void plugin_setup(AppState *state, const HostAPI *host) {
    g_cached_revision = 0;
    g_scanned_count = 0;
    g_scanned_total = 0;
    if (host && host->project && host->project->view) {
        run_plugin_scan(state, host->project->view);
    }
}

void plugin_on_reload(AppState *state, const HostAPI *host) {
    if (state) state->scanned_rev = 0;
    g_cached_revision = 0;
    if (host && host->project && host->project->view) {
        run_plugin_scan(state, host->project->view);
    }
}

void plugin_tick(AppState *state, const HostAPI *host) {
    if (!host || !host->project || !host->project->view) return;
    const ProjectView *view = host->project->view;
    if (g_cached_revision != view->decision_revision ||
        (state && state->scanned_rev != view->decision_revision)) {
        run_plugin_scan(state, view);
    }
}

i32 plugin_query(AppState *state, const HostAPI *host, const char *topic,
                 void *dst, u64 cap, u64 *out_size) {
    if (out_size) *out_size = 0;
    if (!topic) return 0;
    const ProjectView *view = (host && host->project) ? host->project->view : 0;
    if (view && (g_cached_revision != view->decision_revision ||
                 (state && state->scanned_rev != view->decision_revision))) {
        run_plugin_scan(state, view);
    }

    if (sc_strcmp(topic, "decisions") == 0) {
        if (!dst || cap < sizeof(ProjectDecision)) {
            if (out_size) *out_size = (u64)g_scanned_count * sizeof(ProjectDecision);
            return g_scanned_count > 0 ? 1 : 0;
        }
        int max_items = (int)(cap / sizeof(ProjectDecision));
        int copy_count = Min(g_scanned_count, max_items);
        ProjectDecision *out = (ProjectDecision *)dst;
        for (int i = 0; i < copy_count; ++i) out[i] = g_scanned_items[i];
        if (out_size) *out_size = (u64)copy_count * sizeof(ProjectDecision);
        return 1;
    }

    if (sc_strcmp(topic, "meta") == 0) {
        if (dst && cap >= 3u * sizeof(i32)) {
            i32 *out = (i32 *)dst;
            out[0] = g_scanned_count;
            out[1] = g_scanned_total;
            out[2] = state ? state->scan_generation : 0;
            if (out_size) *out_size = 3u * sizeof(i32);
            return 1;
        }
        return 0;
    }

    return 0;
}
