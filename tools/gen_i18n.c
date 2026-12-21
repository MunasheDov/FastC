#include "base.h"
#include "os.h"

/* Native i18n generator: UTF-8 CSV matrix -> packed FCI1 binary catalog + enum-only IDs header. */

enum {
    I18N_MAX_KEYS = 512,
    I18N_MAX_LOCALES = 16,
    I18N_MAX_COLS = I18N_MAX_LOCALES + 1,
    I18N_MAX_ROWS = I18N_MAX_KEYS + 32,
    I18N_FIELD_CAP = 1024,
    I18N_PATH_CAP = 1024,
    I18N_BIN_CAP = 1024 * 1024,
    I18N_IDS_CAP = 64 * 1024,
    I18N_MAX_SPECS = 32,
};

typedef struct {
    char fields[I18N_MAX_COLS][I18N_FIELD_CAP];
    i32 count;
} I18nRow;

typedef struct {
    char key[128];
    char values[I18N_MAX_LOCALES][I18N_FIELD_CAP];
} I18nEntry;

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

static b32 is_upper_key(const char *key) {
    if (!key[0]) return 0;
    for (const char *p = key; *p; p++) {
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_')) return 0;
    }
    return 1;
}

static b32 is_lang_code(const char *code) {
    if (!code[0] || (usize)cstr_len(code) >= 16u) return 0;
    for (const char *p = code; *p; p++) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
              (*p >= '0' && *p <= '9') || *p == '_' || *p == '-')) return 0;
    }
    return 1;
}

static b32 parse_csv(const char *path, I18nRow *rows, i32 *row_count) {
    usize len = 0;
    u8 *data = os_file_read_alloc(path, 4u * 1024u * 1024u, &len);
    if (!data) {
        os_stderr_fmt("ERR cannot read %s\n", path);
        return 0;
    }
    const char *p = (const char *)data;
    const char *end = p + len;
    if (len >= 3u && (u8)p[0] == 0xefu && (u8)p[1] == 0xbbu && (u8)p[2] == 0xbfu) p += 3;
    i32 count = 0;
    while (p < end && count < I18N_MAX_ROWS) {
        I18nRow *row = &rows[count];
        MemoryZeroStruct(row);
        while (p < end) {
            char field[I18N_FIELD_CAP];
            usize flen = 0;
            b32 quoted = *p == '"';
            if (quoted) p++;
            while (p < end) {
                char c = *p;
                if (quoted) {
                    if (c == '"') {
                        if (p + 1 < end && p[1] == '"') {
                            if (flen + 1u < sizeof(field)) field[flen++] = '"';
                            p += 2u;
                            continue;
                        }
                        p++;
                        break;
                    }
                    if (flen + 1u < sizeof(field)) field[flen++] = c;
                    p++;
                } else {
                    if (c == ',' || c == '\n' || c == '\r') break;
                    if (flen + 1u < sizeof(field)) field[flen++] = c;
                    p++;
                }
            }
            field[flen] = '\0';
            if (row->count < I18N_MAX_COLS) {
                s8_copy_z(s8_from_cstr(field), row->fields[row->count], I18N_FIELD_CAP);
                row->count++;
            }
            if (p < end && *p == ',') {
                p++;
                continue;
            }
            if (p < end && *p == '\r') p++;
            if (p < end && *p == '\n') p++;
            break;
        }
        b32 all_empty = 1;
        for (i32 i = 0; i < row->count; i++) {
            if (row->fields[i][0]) {
                all_empty = 0;
                break;
            }
        }
        if (!all_empty) {
            const char *first = trim_left(row->fields[0]);
            if (first[0] != '#') {
                trim_right_inplace(row->fields[0]);
                count++;
            }
        }
        if (p >= end) break;
    }
    os_mem_free(data);
    *row_count = count;
    return 1;
}

static i32 extract_specs(const char *text, char specs[I18N_MAX_SPECS][32]) {
    i32 count = 0;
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
            if (count < I18N_MAX_SPECS) {
                usize slen = i - start;
                if (slen >= 31u) slen = 31u;
                MemoryCopy(specs[count], text + start, slen);
                specs[count][slen] = '\0';
                count++;
            }
        } else {
            i = start + 1u;
        }
    }
    return count;
}

static b32 specs_equal(const char *a, const char *b) {
    char as[I18N_MAX_SPECS][32], bs[I18N_MAX_SPECS][32];
    i32 ac = extract_specs(a, as);
    i32 bc = extract_specs(b, bs);
    if (ac != bc) return 0;
    for (i32 i = 0; i < ac; i++) {
        if (!cstr_eq(as[i], bs[i])) return 0;
    }
    return 1;
}

static void put_u32(u8 *dst, u32 value) {
    dst[0] = (u8)(value & 0xffu);
    dst[1] = (u8)((value >> 8) & 0xffu);
    dst[2] = (u8)((value >> 16) & 0xffu);
    dst[3] = (u8)((value >> 24) & 0xffu);
}

static b32 write_or_check(const char *path, const u8 *data, usize len, b32 check_only) {
    if (check_only) {
        usize old_len = 0;
        u8 *old = os_file_read_alloc(path, len + 1024u, &old_len);
        b32 same = old && old_len == len && MemoryMatch(old, data, len);
        os_mem_free(old);
        if (!same) {
            os_stderr_fmt("ERR generated file out of date: %s\n", path);
            return 0;
        }
        return 1;
    }
    usize old_len = 0;
    u8 *old = os_file_read_alloc(path, len + 1024u, &old_len);
    b32 same = old && old_len == len && MemoryMatch(old, data, len);
    os_mem_free(old);
    if (same) return 1;
    if (!os_file_write_all(path, data, len)) {
        os_stderr_fmt("ERR cannot write %s\n", path);
        return 0;
    }
    os_stdout_fmt("wrote %s\n", path);
    return 1;
}

int main(int argc, char **argv) {
    const char *csv_path = NULL;
    const char *bin_path = NULL;
    const char *ids_path = NULL;
    const char *prefix = "Mp";
    b32 check_only = 0;
    for (i32 i = 1; i < argc; i++) {
        if (cstr_eq(argv[i], "--csv") && i + 1 < argc) csv_path = argv[++i];
        else if (cstr_eq(argv[i], "--bin") && i + 1 < argc) bin_path = argv[++i];
        else if (cstr_eq(argv[i], "--ids") && i + 1 < argc) ids_path = argv[++i];
        else if (cstr_eq(argv[i], "--prefix") && i + 1 < argc) prefix = argv[++i];
        else if (cstr_eq(argv[i], "--check")) check_only = 1;
        else {
            os_stderr_fmt("ERR unknown argument: %s\n", argv[i]);
            return 2;
        }
    }
    if (!csv_path || !bin_path || !ids_path) {
        os_stderr_fmt("usage: gen_i18n --csv FILE --bin FILE --ids FILE [--prefix Mp] [--check]\n");
        return 2;
    }
    I18nRow *rows = (I18nRow *)os_mem_alloc(sizeof(I18nRow) * I18N_MAX_ROWS);
    I18nEntry *entries = (I18nEntry *)os_mem_alloc(sizeof(I18nEntry) * I18N_MAX_KEYS);
    if (!rows || !entries) {
        os_mem_free(rows);
        os_mem_free(entries);
        return 1;
    }
    i32 row_count = 0;
    if (!parse_csv(csv_path, rows, &row_count) || row_count < 2) {
        os_mem_free(rows);
        os_mem_free(entries);
        return 1;
    }
    I18nRow *header = &rows[0];
    if (header->count < 2 || !cstr_eq(trim_left(header->fields[0]), "key")) {
        os_stderr_fmt("ERR %s: first row must be 'key,<locale>...'\n", csv_path);
        os_mem_free(rows);
        os_mem_free(entries);
        return 1;
    }
    i32 locale_count = header->count - 1;
    if (locale_count > I18N_MAX_LOCALES) {
        os_stderr_fmt("ERR too many locale columns\n");
        os_mem_free(rows);
        os_mem_free(entries);
        return 1;
    }
    char codes[I18N_MAX_LOCALES][32];
    char names[I18N_MAX_LOCALES][128];
    for (i32 li = 0; li < locale_count; li++) {
        char code_buf[32];
        const char *code = trim_left(header->fields[li + 1]);
        s8_copy_z(s8_from_cstr(code), code_buf, sizeof(code_buf));
        trim_right_inplace(code_buf);
        code = code_buf;
        if (!is_lang_code(code)) {
            os_stderr_fmt("ERR invalid locale code '%s'\n", code);
            os_mem_free(rows);
            os_mem_free(entries);
            return 1;
        }
        s8_copy_z(s8_from_cstr(code), codes[li], sizeof(codes[li]));
        s8_copy_z(s8_from_cstr(code), names[li], sizeof(names[li]));
    }
    i32 key_count = 0;
    for (i32 ri = 1; ri < row_count; ri++) {
        I18nRow *row = &rows[ri];
        const char *key = trim_left(row->fields[0]);
        if (key[0] == '@') {
            if (cstr_eq(key, "@lang_name")) {
                for (i32 li = 0; li < locale_count; li++) {
                    const char *nm = li + 1 < row->count ? trim_left(row->fields[li + 1]) : "";
                    char nm_buf[128];
                    s8_copy_z(s8_from_cstr(nm), nm_buf, sizeof(nm_buf));
                    trim_right_inplace(nm_buf);
                    s8_copy_z(s8_from_cstr(nm_buf), names[li], sizeof(names[li]));
                }
            }
            continue;
        }
        for (i32 prev = 0; prev < key_count; prev++) {
            if (cstr_eq(entries[prev].key, key)) {
                os_stderr_fmt("ERR %s: duplicate key '%s'\n", csv_path, key);
                os_mem_free(rows);
                os_mem_free(entries);
                return 1;
            }
        }
        if (!is_upper_key(key) || key_count >= I18N_MAX_KEYS) {
            os_stderr_fmt("ERR %s: invalid key '%s'\n", csv_path, key);
            os_mem_free(rows);
            os_mem_free(entries);
            return 1;
        }
        I18nEntry *entry = &entries[key_count++];
        MemoryZeroStruct(entry);
        s8_copy_z(s8_from_cstr(key), entry->key, sizeof(entry->key));
        for (i32 li = 0; li < locale_count; li++) {
            const char *raw = li + 1 < row->count ? row->fields[li + 1] : "";
            unescape_tsv(raw, entry->values[li], sizeof(entry->values[li]));
        }
    }
    if (key_count == 0) {
        os_stderr_fmt("ERR %s: no keys found\n", csv_path);
        os_mem_free(rows);
        os_mem_free(entries);
        return 1;
    }
    for (i32 ki = 0; ki < key_count; ki++) {
        const char *en = entries[ki].values[0];
        for (i32 li = 1; li < locale_count; li++) {
            const char *tr = entries[ki].values[li];
            if (!tr[0]) continue;
            if (!specs_equal(en, tr)) {
                os_stderr_fmt("ERR %s: format specifier mismatch for '%s' (%s)\n",
                              csv_path, entries[ki].key, codes[li]);
                os_mem_free(rows);
                os_mem_free(entries);
                return 1;
            }
        }
    }
    // Build the enum-only IDs header.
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
    u8 *ids_buf = (u8 *)os_mem_alloc(I18N_IDS_CAP);
    if (!ids_buf) {
        os_mem_free(rows);
        os_mem_free(entries);
        return 1;
    }
    StrBuf ids = sb_from_buf((char *)ids_buf, I18N_IDS_CAP);
    sb_fmt(&ids, "/* Auto-generated by bin/gen_i18n from %s -- DO NOT EDIT. */\n", csv_path);
    sb_fmt(&ids, "#ifndef %s_I18N_IDS_H\n#define %s_I18N_IDS_H\n\ntypedef enum {\n", up, up);
    for (i32 ki = 0; ki < key_count; ki++) {
        sb_fmt(&ids, "    %s_STR_%s,\n", up, entries[ki].key);
    }
    sb_fmt(&ids, "    %s_STR_COUNT\n} %sStrId;\n\n#endif /* %s_I18N_IDS_H */\n", up, cap, up);
    // Build the packed binary catalog.
    u32 header_size = 16u;
    u32 total_tables = header_size + (u32)locale_count * 12u + (u32)locale_count * (u32)key_count * 4u;
    u8 *bin_buf = (u8 *)os_mem_alloc(I18N_BIN_CAP);
    if (!bin_buf) {
        os_mem_free(ids_buf);
        os_mem_free(rows);
        os_mem_free(entries);
        return 1;
    }
    MemoryZero(bin_buf, I18N_BIN_CAP);
    u32 strings_off = total_tables;
    u32 pool_len = 1u;
    bin_buf[strings_off] = 0u;
    u32 code_off[I18N_MAX_LOCALES], name_off[I18N_MAX_LOCALES];
    for (i32 li = 0; li < locale_count; li++) {
        code_off[li] = strings_off + pool_len;
        usize clen = (usize)cstr_len(codes[li]);
        if (strings_off + pool_len + clen + 1u >= I18N_BIN_CAP) {
            os_stderr_fmt("ERR binary catalog too large\n");
            os_mem_free(bin_buf);
            os_mem_free(ids_buf);
            os_mem_free(rows);
            os_mem_free(entries);
            return 1;
        }
        MemoryCopy(bin_buf + strings_off + pool_len, codes[li], clen + 1u);
        pool_len += (u32)clen + 1u;
        name_off[li] = strings_off + pool_len;
        usize nlen = (usize)cstr_len(names[li]);
        if (strings_off + pool_len + nlen + 1u >= I18N_BIN_CAP) {
            os_stderr_fmt("ERR binary catalog too large\n");
            os_mem_free(bin_buf);
            os_mem_free(ids_buf);
            os_mem_free(rows);
            os_mem_free(entries);
            return 1;
        }
        MemoryCopy(bin_buf + strings_off + pool_len, names[li], nlen + 1u);
        pool_len += (u32)nlen + 1u;
    }
    u32 table_off[I18N_MAX_LOCALES];
    for (i32 li = 0; li < locale_count; li++) {
        table_off[li] = header_size + (u32)locale_count * 12u + (u32)li * (u32)key_count * 4u;
        for (i32 ki = 0; ki < key_count; ki++) {
            const char *text = entries[ki].values[li];
            u32 off = 0u;
            if (text[0]) {
                usize tlen = (usize)cstr_len(text);
                if (strings_off + pool_len + tlen + 1u >= I18N_BIN_CAP) {
                    os_stderr_fmt("ERR binary catalog too large\n");
                    os_mem_free(bin_buf);
                    os_mem_free(ids_buf);
                    os_mem_free(rows);
                    os_mem_free(entries);
                    return 1;
                }
                off = strings_off + pool_len;
                MemoryCopy(bin_buf + off, text, tlen + 1u);
                pool_len += (u32)tlen + 1u;
            }
            put_u32(bin_buf + table_off[li] + (u32)ki * 4u, off);
        }
    }
    put_u32(bin_buf, 0x31494346u);
    put_u32(bin_buf + 4, 1u);
    put_u32(bin_buf + 8, (u32)key_count);
    put_u32(bin_buf + 12, (u32)locale_count);
    for (i32 li = 0; li < locale_count; li++) {
        u8 *desc = bin_buf + header_size + (u32)li * 12u;
        put_u32(desc, code_off[li]);
        put_u32(desc + 4, name_off[li]);
        put_u32(desc + 8, table_off[li]);
    }
    u32 bin_len = strings_off + pool_len;
    b32 ok = write_or_check(ids_path, ids_buf, (usize)ids.len, check_only) &&
             write_or_check(bin_path, bin_buf, (usize)bin_len, check_only);
    os_mem_free(bin_buf);
    os_mem_free(ids_buf);
    os_mem_free(rows);
    os_mem_free(entries);
    return ok ? 0 : 1;
}
