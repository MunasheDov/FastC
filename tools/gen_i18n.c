#include "base.h"
#include "os.h"

/* Native FastC i18n generator: compiles flat UTF-8 locale TSVs into a C header. */

enum {
    I18N_MAX_KEYS = 512,
    I18N_MAX_LOCALES = 16,
    I18N_KEY_CAP = 128,
    I18N_VAL_CAP = 1024,
    I18N_CODE_CAP = 32,
    I18N_NAME_CAP = 128,
    I18N_PATH_CAP = 1024,
    I18N_OUT_CAP = 1024 * 1024,
    I18N_MAX_SPECS = 32,
};

typedef struct {
    char key[I18N_KEY_CAP];
    char val[I18N_VAL_CAP];
} I18nEntry;

typedef struct {
    I18nEntry entries[I18N_MAX_KEYS];
    i32 count;
    char code[I18N_CODE_CAP];
    char name[I18N_NAME_CAP];
} I18nLocale;

typedef struct {
    char **items;
    i32 count, cap;
} I18nList;

static b32 is_upper_key(const char *key) {
    if (!key[0]) return 0;
    for (const char *p = key; *p; p++) {
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_')) return 0;
    }
    return 1;
}

static const char *trim_left(const char *s) {
    while (*s == ' ' || *s == '\t' || *s == '\r') s++;
    return s;
}

static void trim_right_inplace(char *s) {
    usize n = (usize)cstr_len(s);
    while (n > 0u && (s[n - 1u] == ' ' || s[n - 1u] == '\t' || s[n - 1u] == '\r')) s[--n] = '\0';
}

static void unescape_tsv(const char *src, char *dst, usize cap) {
    usize out = 0;
    usize n = (usize)cstr_len(src);
    for (usize i = 0; i < n && out + 1u < cap; i++) {
        if (src[i] == '\\' && i + 1u < n) {
            char nxt = src[i + 1u];
            if (nxt == 'n') {
                dst[out++] = '\n';
                i++;
                continue;
            }
            if (nxt == 't') {
                dst[out++] = '\t';
                i++;
                continue;
            }
            if (nxt == '\\') {
                dst[out++] = '\\';
                i++;
                continue;
            }
        }
        dst[out++] = src[i];
    }
    dst[out] = '\0';
}

static i32 locale_find_key(const I18nLocale *loc, const char *key) {
    for (i32 i = 0; i < loc->count; i++) {
        if (cstr_eq(loc->entries[i].key, key)) return i;
    }
    return -1;
}

static const char *locale_value(const I18nLocale *loc, const char *key) {
    i32 idx = locale_find_key(loc, key);
    return idx >= 0 ? loc->entries[idx].val : NULL;
}

static b32 parse_specs(const char *text, char specs[I18N_MAX_SPECS][32], i32 *count) {
    *count = 0;
    usize n = (usize)cstr_len(text);
    for (usize i = 0; i < n; ) {
        if (text[i] != '%') {
            i++;
            continue;
        }
        if (i + 1u < n && text[i + 1u] == '%') {
            i += 2u;
            continue;
        }
        usize start = i;
        i++;
        while (i < n && (text[i] == '-' || text[i] == '+' || text[i] == '#' || text[i] == '0' ||
                         text[i] == ' ')) i++;
        while (i < n && text[i] >= '0' && text[i] <= '9') i++;
        if (i < n && text[i] == '.') {
            i++;
            while (i < n && text[i] >= '0' && text[i] <= '9') i++;
        }
        if (i + 1u < n && ((text[i] == 'h' && text[i + 1u] == 'h') ||
                           (text[i] == 'l' && text[i + 1u] == 'l'))) {
            i += 2u;
        } else if (i < n && (text[i] == 'h' || text[i] == 'l' || text[i] == 'z' ||
                             text[i] == 't' || text[i] == 'j')) {
            i++;
        }
        if (i < n && cstr_find_char("diuoxXfFeEgGaAcsp", text[i]) && text[i] != '\0') {
            i++;
            if (*count < I18N_MAX_SPECS) {
                usize len = i - start;
                if (len >= 31u) len = 31u;
                MemoryCopy(specs[*count], text + start, len);
                specs[*count][len] = '\0';
                (*count)++;
            }
        } else {
            i = start + 1u;
        }
    }
    return 1;
}

static b32 specs_equal(const char *a_text, const char *b_text) {
    char a[I18N_MAX_SPECS][32], b[I18N_MAX_SPECS][32];
    i32 ac = 0, bc = 0;
    parse_specs(a_text, a, &ac);
    parse_specs(b_text, b, &bc);
    if (ac != bc) return 0;
    for (i32 i = 0; i < ac; i++) {
        if (!cstr_eq(a[i], b[i])) return 0;
    }
    return 1;
}

static b32 parse_locale_file(const char *path, const char *default_code, I18nLocale *loc) {
    MemoryZeroStruct(loc);
    s8_copy_z(s8_from_cstr(default_code), loc->code, sizeof(loc->code));
    s8_copy_z(s8_from_cstr(default_code), loc->name, sizeof(loc->name));
    usize len = 0;
    u8 *data = os_file_read_alloc(path, 4u * 1024u * 1024u, &len);
    if (!data) {
        os_stderr_fmt("ERR cannot read locale file %s\n", path);
        return 0;
    }
    const char *p = (const char *)data;
    const char *end = p + len;
    i32 lineno = 0;
    while (p < end) {
        const char *nl = p;
        while (nl < end && *nl != '\n') nl++;
        lineno++;
        usize raw_len = (usize)(nl - p);
        char raw[4096];
        if (raw_len >= sizeof(raw)) raw_len = sizeof(raw) - 1u;
        MemoryCopy(raw, p, raw_len);
        raw[raw_len] = '\0';
        p = nl < end ? nl + 1 : end;
        const char *trimmed = trim_left(raw);
        if (!trimmed[0] || trimmed[0] == '#') continue;
        if (!cstr_find_char(trimmed, '\t')) {
            os_stderr_fmt("ERR %s:%d: expected TAB-separated 'key\\tvalue'\n", path, lineno);
            os_mem_free(data);
            return 0;
        }
        const char *tab = cstr_find_char(trimmed, '\t');
        usize key_len = (usize)(tab - trimmed);
        char key[I18N_KEY_CAP];
        if (key_len >= sizeof(key)) key_len = sizeof(key) - 1u;
        MemoryCopy(key, trimmed, key_len);
        key[key_len] = '\0';
        trim_right_inplace(key);
        const char *val_raw = tab + 1;
        if (cstr_eq(key, "@lang_code")) {
            char tmp[I18N_CODE_CAP];
            s8_copy_z(s8_from_cstr(trim_left(val_raw)), tmp, sizeof(tmp));
            trim_right_inplace(tmp);
            s8_copy_z(s8_from_cstr(tmp), loc->code, sizeof(loc->code));
        } else if (cstr_eq(key, "@lang_name")) {
            char tmp[I18N_NAME_CAP];
            s8_copy_z(s8_from_cstr(trim_left(val_raw)), tmp, sizeof(tmp));
            trim_right_inplace(tmp);
            s8_copy_z(s8_from_cstr(tmp), loc->name, sizeof(loc->name));
        } else {
            if (!is_upper_key(key)) {
                os_stderr_fmt("ERR %s:%d: invalid key '%s' (must be [A-Z0-9_]+)\n", path, lineno, key);
                os_mem_free(data);
                return 0;
            }
            if (locale_find_key(loc, key) >= 0) {
                os_stderr_fmt("ERR %s:%d: duplicate key '%s'\n", path, lineno, key);
                os_mem_free(data);
                return 0;
            }
            if (loc->count >= I18N_MAX_KEYS) {
                os_stderr_fmt("ERR too many keys in %s\n", path);
                os_mem_free(data);
                return 0;
            }
            I18nEntry *entry = &loc->entries[loc->count++];
            s8_copy_z(s8_from_cstr(key), entry->key, sizeof(entry->key));
            unescape_tsv(val_raw, entry->val, sizeof(entry->val));
        }
    }
    os_mem_free(data);
    return 1;
}

static b32 list_push(I18nList *list, const char *text) {
    if (list->count >= list->cap) {
        i32 next = list->cap ? list->cap * 2 : 16;
        char **grown = (char **)os_mem_realloc(list->items, (usize)next * sizeof(char *));
        if (!grown) return 0;
        list->items = grown;
        list->cap = next;
    }
    usize len = (usize)cstr_len(text);
    char *copy = (char *)os_mem_alloc(len + 1u);
    if (!copy) return 0;
    MemoryCopy(copy, text, len + 1u);
    list->items[list->count++] = copy;
    return 1;
}

static i32 string_compare(const void *a, const void *b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    while (*sa && *sa == *sb) {
        sa++;
        sb++;
    }
    return (u8)*sa < (u8)*sb ? -1 : ((u8)*sa > (u8)*sb ? 1 : 0);
}

static void locale_list_sort(I18nList *list) {
    for (i32 i = 1; i < list->count; i++) {
        char *key = list->items[i];
        i32 j = i;
        while (j > 0 && string_compare(&key, &list->items[j - 1]) < 0) {
            list->items[j] = list->items[j - 1];
            j--;
        }
        list->items[j] = key;
    }
}

static void c_escape_sb(StrBuf *sb, const char *s) {
    sb_char(sb, '"');
    for (const u8 *p = (const u8 *)s; *p; p++) {
        u8 b = *p;
        if (b == '"') sb_cstr(sb, "\\\"");
        else if (b == '\\') sb_cstr(sb, "\\\\");
        else if (b == '\n') sb_cstr(sb, "\\n");
        else if (b == '\t') sb_cstr(sb, "\\t");
        else if (b >= 0x20u && b <= 0x7eu) sb_char(sb, (char)b);
        else {
            char oct[4];
            oct[0] = '\\';
            oct[1] = (char)('0' + (b / 64u));
            oct[2] = (char)('0' + ((b / 8u) % 8u));
            oct[3] = (char)('0' + (b % 8u));
            sb_s8(sb, s8_from_parts(oct, 4));
        }
    }
    sb_char(sb, '"');
}

static void safe_code(const char *code, char *out, usize cap) {
    usize n = 0;
    for (const char *p = code; *p && n + 1u < cap; p++) {
        char c = *p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') {
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
            out[n++] = c;
        } else {
            out[n++] = '_';
        }
    }
    out[n] = '\0';
}

int main(int argc, char **argv) {
    const char *locales_dir = NULL;
    const char *out_path = NULL;
    const char *prefix = "Mp";
    b32 check_only = 0;
    for (i32 i = 1; i < argc; i++) {
        if (cstr_eq(argv[i], "--locales-dir") && i + 1 < argc) locales_dir = argv[++i];
        else if (cstr_eq(argv[i], "--out") && i + 1 < argc) out_path = argv[++i];
        else if (cstr_eq(argv[i], "--prefix") && i + 1 < argc) prefix = argv[++i];
        else if (cstr_eq(argv[i], "--check")) check_only = 1;
        else {
            os_stderr_fmt("ERR unknown argument: %s\n", argv[i]);
            return 2;
        }
    }
    if (!locales_dir || !out_path) {
        os_stderr_fmt("usage: gen_i18n --locales-dir DIR --out FILE [--prefix Mp] [--check]\n");
        return 2;
    }
    char en_path[I18N_PATH_CAP];
    cstr_fmt(en_path, sizeof(en_path), "%s/en.tsv", locales_dir);
    I18nLocale *locales = (I18nLocale *)os_mem_alloc(sizeof(I18nLocale) * I18N_MAX_LOCALES);
    if (!locales) return 1;
    i32 locale_count = 0;
    if (!parse_locale_file(en_path, "en", &locales[locale_count])) {
        os_mem_free(locales);
        return 1;
    }
    I18nLocale *en = &locales[locale_count++];
    I18nList files;
    MemoryZeroStruct(&files);
    OsDir *dir = os_dir_open(locales_dir);
    if (!dir) {
        os_stderr_fmt("ERR cannot open locales dir %s\n", locales_dir);
        os_mem_free(locales);
        return 1;
    }
    char name[256];
    OsStat st;
    while (os_dir_next_stat(dir, name, sizeof(name), &st)) {
        if (!st.is_file || !s8_ends_with(s8_from_cstr(name), s8_lit(".tsv"))) continue;
        if (cstr_eq(name, "en.tsv")) continue;
        if (!list_push(&files, name)) break;
    }
    os_dir_close(dir);
    locale_list_sort(&files);
    for (i32 fi = 0; fi < files.count; fi++) {
        if (locale_count >= I18N_MAX_LOCALES) break;
        char path[I18N_PATH_CAP];
        cstr_fmt(path, sizeof(path), "%s/%s", locales_dir, files.items[fi]);
        char code[I18N_CODE_CAP];
        usize nlen = (usize)cstr_len(files.items[fi]);
        usize stem = nlen > 4u ? nlen - 4u : nlen;
        if (stem >= sizeof(code)) stem = sizeof(code) - 1u;
        MemoryCopy(code, files.items[fi], stem);
        code[stem] = '\0';
        I18nLocale *loc = &locales[locale_count];
        if (!parse_locale_file(path, code, loc)) {
            for (i32 k = 0; k < files.count; k++) os_mem_free(files.items[k]);
            os_mem_free(files.items);
            os_mem_free(locales);
            return 1;
        }
        for (i32 k = 0; k < loc->count; k++) {
            const char *en_val = locale_value(en, loc->entries[k].key);
            if (!en_val) {
                os_stderr_fmt("warning: %s: unknown key '%s' (not in en.tsv)\n",
                              files.items[fi], loc->entries[k].key);
                continue;
            }
            if (!specs_equal(en_val, loc->entries[k].val)) {
                os_stderr_fmt("ERR %s: format specifier mismatch for '%s'\n",
                              files.items[fi], loc->entries[k].key);
                for (i32 k2 = 0; k2 < files.count; k2++) os_mem_free(files.items[k2]);
                os_mem_free(files.items);
                os_mem_free(locales);
                return 1;
            }
        }
        locale_count++;
    }
    for (i32 k = 0; k < files.count; k++) os_mem_free(files.items[k]);
    os_mem_free(files.items);
    char up[64], lo[64], cap[64];
    usize plen = (usize)cstr_len(prefix);
    if (plen == 0u) {
        s8_copy_z(s8_lit("FC"), up, sizeof(up));
        s8_copy_z(s8_lit("fc"), lo, sizeof(lo));
        s8_copy_z(s8_lit("Fc"), cap, sizeof(cap));
    } else {
        if (plen >= sizeof(up)) plen = sizeof(up) - 1u;
        for (usize i = 0; i < plen; i++) {
            char c = prefix[i];
            up[i] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
            lo[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
            cap[i] = c;
        }
        up[plen] = lo[plen] = cap[plen] = '\0';
        if (cap[0] >= 'a' && cap[0] <= 'z') cap[0] = (char)(cap[0] - 'a' + 'A');
    }
    char *out_buf = (char *)os_mem_alloc(I18N_OUT_CAP);
    if (!out_buf) {
        os_mem_free(locales);
        return 1;
    }
    StrBuf sb = sb_from_buf(out_buf, I18N_OUT_CAP);
    sb_fmt(&sb, "/* Auto-generated by bin/gen_i18n from %s TSVs -- DO NOT EDIT. */\n", locales_dir);
    sb_fmt(&sb, "#ifndef %s_I18N_GEN_H\n#define %s_I18N_GEN_H\n\n", up, up);
    sb_cstr(&sb, "typedef enum {\n");
    for (i32 k = 0; k < en->count; k++) {
        sb_fmt(&sb, "    %s_STR_%s,\n", up, en->entries[k].key);
    }
    sb_fmt(&sb, "    %s_STR_COUNT\n} %sStrId;\n\n", up, cap);
    sb_fmt(&sb, "#define %s_LOCALE_COUNT %d\n\n", up, locale_count);
    for (i32 li = 0; li < locale_count; li++) {
        char safe[I18N_CODE_CAP];
        safe_code(locales[li].code, safe, sizeof(safe));
        sb_fmt(&sb, "static const char *const k_%s_i18n_%s[%s_STR_COUNT] = {\n", lo, safe, up);
        for (i32 k = 0; k < en->count; k++) {
            const char *val = locale_value(&locales[li], en->entries[k].key);
            sb_fmt(&sb, "    [%s_STR_%s] = ", up, en->entries[k].key);
            if (val) c_escape_sb(&sb, val);
            else sb_cstr(&sb, "NULL");
            sb_cstr(&sb, ",\n");
        }
        sb_cstr(&sb, "};\n\n");
    }
    sb_cstr(&sb, "typedef struct {\n    const char *code;\n    const char *native_name;\n    const char *const *strings;\n");
    sb_fmt(&sb, "} %sLocaleDef;\n\n", cap);
    sb_fmt(&sb, "static const %sLocaleDef %s_LOCALES[%s_LOCALE_COUNT] = {\n", cap, up, up);
    for (i32 li = 0; li < locale_count; li++) {
        char safe[I18N_CODE_CAP];
        safe_code(locales[li].code, safe, sizeof(safe));
        sb_cstr(&sb, "    { ");
        c_escape_sb(&sb, locales[li].code);
        sb_cstr(&sb, ", ");
        c_escape_sb(&sb, locales[li].name);
        sb_fmt(&sb, ", k_%s_i18n_%s },\n", lo, safe);
    }
    sb_cstr(&sb, "};\n\n");
    sb_fmt(&sb, "static const char *const %s_LOCALE_NAMES[%s_LOCALE_COUNT] = {\n", up, up);
    for (i32 li = 0; li < locale_count; li++) {
        sb_cstr(&sb, "    ");
        c_escape_sb(&sb, locales[li].name);
        sb_cstr(&sb, ",\n");
    }
    sb_cstr(&sb, "};\n\n");
    sb_fmt(&sb, "static inline const char *%s_tr(i32 lang_idx, %sStrId id) {\n", lo, cap);
    sb_fmt(&sb, "    if (id < 0 || id >= %s_STR_COUNT) return \"\";\n", up);
    sb_fmt(&sb, "    i32 li = (lang_idx >= 0 && lang_idx < %s_LOCALE_COUNT) ? lang_idx : 0;\n", up);
    sb_fmt(&sb, "    const char *s = %s_LOCALES[li].strings[id];\n", up);
    sb_fmt(&sb, "    return (s && s[0]) ? s : %s_LOCALES[0].strings[id];\n}\n\n", up);
    sb_fmt(&sb, "static inline i32 %s_lang_index_by_code(const char *code) {\n", lo);
    sb_cstr(&sb, "    if (!code || !code[0]) return 0;\n");
    sb_fmt(&sb, "    for (i32 i = 0; i < %s_LOCALE_COUNT; ++i) {\n", up);
    sb_fmt(&sb, "        if (s8_eq(s8_from_cstr(%s_LOCALES[i].code), s8_from_cstr(code))) return i;\n", up);
    sb_cstr(&sb, "    }\n    return 0;\n}\n\n");
    sb_fmt(&sb, "#endif /* %s_I18N_GEN_H */\n", up);
    b32 ok = 1;
    if (check_only) {
        usize old_len = 0;
        u8 *old = os_file_read_alloc(out_path, I18N_OUT_CAP, &old_len);
        if (!old || old_len != sb.len || !MemoryMatch(old, out_buf, sb.len)) {
            os_stderr_fmt("ERR i18n header out of date: %s\n", out_path);
            ok = 0;
        }
        os_mem_free(old);
    } else {
        usize old_len = 0;
        u8 *old = os_file_read_alloc(out_path, I18N_OUT_CAP, &old_len);
        b32 same = old && old_len == sb.len && MemoryMatch(old, out_buf, sb.len);
        os_mem_free(old);
        if (!same) ok = os_file_write_all(out_path, out_buf, sb.len);
        if (ok && !same) os_stdout_fmt("wrote %s\n", out_path);
    }
    os_mem_free(out_buf);
    os_mem_free(locales);
    return ok ? 0 : 1;
}
