#ifndef FASTC_STYLE_LINT_H
#define FASTC_STYLE_LINT_H

/*
 * Native zero-libc, zero-recursion Chris Wellons style & boundary linter.
 * Mirrors scripts/style_check.py 1:1 so ManagerC's Linter heat map lens and
 * hover tooltips report identical per-file counts and line-level violations
 * at native speed during project metric scans.
 */

#include "base.h"
#include "project_view.h"

static inline b32 style_lint_is_ident_start(u8 c) {
    return ascii_is_alpha(c) || c == '_';
}

static inline b32 style_lint_is_ident_char(u8 c) {
    return ascii_is_alnum(c) || c == '_';
}

static inline b32 style_lint_has_c_ext(const char *rel_path) {
    if (!rel_path || !rel_path[0]) return 0;
    s8 p = s8_from_cstr(rel_path);
    return s8_ends_with(p, s8_lit(".c")) || s8_ends_with(p, s8_lit(".h"));
}

static inline b32 style_lint_is_skip_dir_path(const char *rel_path) {
    if (!rel_path || !rel_path[0]) return 0;
    s8 p = s8_from_cstr(rel_path);
    return s8_starts_with(p, s8_lit("third_party/")) ||
           s8_find(p, s8_lit("/third_party/")) >= 0 ||
           s8_starts_with(p, s8_lit("export/wasm-shim/")) ||
           s8_starts_with(p, s8_lit("build/")) ||
           s8_starts_with(p, s8_lit("bin/"));
}

static inline b32 style_lint_is_c_file(const char *rel_path) {
    if (!style_lint_has_c_ext(rel_path)) return 0;
    return !style_lint_is_skip_dir_path(rel_path);
}

static inline b32 style_lint_is_os_layer_file(const char *rel_path) {
    if (!rel_path) return 0;
    static const char *const OS_FILES[] = {
        "host/os_linux.c",
        "host/os_win32.c",
        "host/backend_x11_gl.c",
        "host/backend_win32_d3d11.c",
        "host/audio.c",
        "export/backend_wasm.c",
        "export/freestanding.c",
        "export/wasm-shim.c",
    };
    for (usize i = 0; i < ArrayCount(OS_FILES); ++i) {
        if (cstr_eq(rel_path, OS_FILES[i])) return 1;
    }
    return 0;
}

static inline b32 style_lint_is_os_test_harness(const char *rel_path) {
    if (!rel_path) return 0;
    static const char *const TEST_FILES[] = {
        "tools/module_probe.c",
        "tests/recovery_fault_test.c",
        "tests/prof_test.c",
    };
    for (usize i = 0; i < ArrayCount(TEST_FILES); ++i) {
        if (cstr_eq(rel_path, TEST_FILES[i])) return 1;
    }
    return 0;
}

static inline u8 style_lint_classify_path(const char *rel_path) {
    if (!style_lint_has_c_ext(rel_path)) return PROJECT_LINT_STATUS_UNCHECKED;
    if (style_lint_is_skip_dir_path(rel_path)) return PROJECT_LINT_STATUS_EXCLUDED;
    if (style_lint_is_os_layer_file(rel_path)) return PROJECT_LINT_STATUS_OS_LAYER;
    if (style_lint_is_os_test_harness(rel_path)) return PROJECT_LINT_STATUS_OS_TEST;
    if (cstr_eq(rel_path, "include/base.h")) return PROJECT_LINT_STATUS_BASE_EXEMPT;
    return PROJECT_LINT_STATUS_CHECKED;
}

static inline b32 style_lint_is_legacy_type(s8 tok) {
    static const char *const LEGACY[] = {
        "S8", "S16", "S32", "S64", "U8", "U16", "U32", "U64", "F32", "F64", "B32",
        "int8_t", "int16_t", "int32_t", "int64_t",
        "uint8_t", "uint16_t", "uint32_t", "uint64_t",
        "size_t", "ssize_t", "ptrdiff_t", "uintptr_t", "intptr_t",
        "int8", "int16", "int32", "int64",
        "uint8", "uint16", "uint32", "uint64",
    };
    for (usize i = 0; i < ArrayCount(LEGACY); ++i) {
        if (s8_eq(tok, s8_from_cstr(LEGACY[i]))) return 1;
    }
    return 0;
}

static inline b32 style_lint_is_libc_call(s8 tok) {
    static const char *const CALLS[] = {
        "strlen", "strnlen", "strcmp", "strncmp", "strcasecmp", "strncasecmp",
        "strcpy", "strncpy", "strcat", "strncat", "strdup", "strndup",
        "strchr", "strrchr", "strstr", "strtok", "strtok_r", "strspn", "strcspn", "strpbrk",
        "memcpy", "memmove", "memset", "memcmp", "memchr",
        "snprintf", "vsnprintf", "sprintf", "vsprintf", "sscanf",
        "printf", "fprintf", "vprintf", "vfprintf", "puts", "fputs", "fputc", "fgets", "fgetc",
        "fopen", "fclose", "fread", "fwrite", "fflush", "setvbuf", "open_memstream", "fmemopen",
        "atoi", "atof", "atol", "strtol", "strtoul", "strtoll", "strtoull", "strtod", "strtof",
        "qsort", "bsearch",
        "malloc", "calloc", "realloc", "free", "exit", "abort",
    };
    for (usize i = 0; i < ArrayCount(CALLS); ++i) {
        if (s8_eq(tok, s8_from_cstr(CALLS[i]))) return 1;
    }
    return 0;
}

static inline b32 style_lint_match_include(s8 raw_line, b32 *out_is_libc, b32 *out_is_posix, s8 *out_hdr) {
    *out_is_libc = 0;
    *out_is_posix = 0;
    if (out_hdr) *out_hdr = s8_from_parts(NULL, 0);

    isize i = 0;
    while (i < raw_line.len && (raw_line.data[i] == ' ' || raw_line.data[i] == '\t')) i++;
    if (i >= raw_line.len || raw_line.data[i] != '#') return 0;
    i++;
    while (i < raw_line.len && (raw_line.data[i] == ' ' || raw_line.data[i] == '\t')) i++;
    if (!s8_starts_with(s8_slice(raw_line, i, raw_line.len), s8_lit("include"))) return 0;
    i += 7;
    while (i < raw_line.len && (raw_line.data[i] == ' ' || raw_line.data[i] == '\t')) i++;
    if (i >= raw_line.len || raw_line.data[i] != '<') return 0;
    i++;
    isize start = i;
    while (i < raw_line.len && raw_line.data[i] != '>' && !ascii_is_space(raw_line.data[i])) i++;
    if (i >= raw_line.len || raw_line.data[i] != '>') return 0;
    s8 hdr = s8_slice(raw_line, start, i);
    if (out_hdr) *out_hdr = hdr;

    if (s8_eq(hdr, s8_lit("stdio.h")) || s8_eq(hdr, s8_lit("stdlib.h")) ||
        s8_eq(hdr, s8_lit("string.h")) || s8_eq(hdr, s8_lit("strings.h")) ||
        s8_eq(hdr, s8_lit("ctype.h"))) {
        *out_is_libc = 1;
        return 1;
    }
    static const char *const POSIX_EXACT[] = {
        "unistd.h", "pthread.h", "dirent.h", "dlfcn.h", "fcntl.h",
        "poll.h", "signal.h", "errno.h", "time.h", "ft2build.h",
    };
    for (usize k = 0; k < ArrayCount(POSIX_EXACT); ++k) {
        if (s8_eq(hdr, s8_from_cstr(POSIX_EXACT[k]))) {
            *out_is_posix = 1;
            return 1;
        }
    }
    if (s8_ends_with(hdr, s8_lit(".h")) &&
        (s8_starts_with(hdr, s8_lit("sys/")) ||
         s8_starts_with(hdr, s8_lit("X11/")) ||
         s8_starts_with(hdr, s8_lit("alsa/")) ||
         s8_starts_with(hdr, s8_lit("GL/")) ||
         s8_starts_with(hdr, s8_lit("freetype/")) ||
         s8_starts_with(hdr, s8_lit("linux/")))) {
        *out_is_posix = 1;
        return 1;
    }
    return 0;
}

static inline void style_lint_record_detail(StrBuf *detail, int *detail_count, int max_detail,
                                            int *overflow_count, u32 line_no,
                                            const char *rule_tag, s8 snippet) {
    if (!detail) return;
    if (*detail_count >= max_detail) {
        (*overflow_count)++;
        return;
    }
    s8 trimmed = s8_trim(snippet);
    if (trimmed.len > 64) trimmed.len = 64;
    if (*detail_count > 0) sb_char(detail, '\n');
    sb_fmt(detail, "  L%u: %-7s ", line_no, rule_tag);
    sb_s8(detail, trimmed);
    (*detail_count)++;
}

static inline s8 style_lint_leading_ident(s8 s) {
    isize i = 0;
    while (i < s.len && ascii_is_space(s.data[i])) i++;
    isize start = i;
    while (i < s.len && style_lint_is_ident_char(s.data[i])) i++;
    return s8_slice(s, start, i);
}

static inline b32 style_lint_line_exempt_multi_stmt(s8 stripped) {
    s8 w1 = style_lint_leading_ident(stripped);
    if (s8_eq(w1, s8_lit("for")) || s8_eq(w1, s8_lit("typedef")) ||
        s8_eq(w1, s8_lit("case")) || s8_eq(w1, s8_lit("default")) ||
        s8_eq(w1, s8_lit("struct")) || s8_eq(w1, s8_lit("union")) ||
        s8_eq(w1, s8_lit("enum"))) {
        return 1;
    }
    if (s8_eq(w1, s8_lit("static")) || s8_eq(w1, s8_lit("const"))) {
        s8 rest = s8_slice(stripped, (w1.data - stripped.data) + w1.len, stripped.len);
        s8 w2 = style_lint_leading_ident(rest);
        if (s8_eq(w2, s8_lit("const"))) {
            rest = s8_slice(stripped, (w2.data - stripped.data) + w2.len, stripped.len);
            w2 = style_lint_leading_ident(rest);
        }
        if (s8_eq(w2, s8_lit("struct")) || s8_eq(w2, s8_lit("union")) || s8_eq(w2, s8_lit("enum"))) {
            return 1;
        }
    }
    return 0;
}

/* Scan one C/H file buffer in a single linear pass (bounded, zero allocation). */
static inline void style_lint_scan_buffer(const char *rel_path, const u8 *buf, usize len,
                                          u16 out_counts[PROJECT_LINT_RULE_COUNT],
                                          u8 *out_checked,
                                          StrBuf *detail, int max_detail) {
    for (int r = 0; r < PROJECT_LINT_RULE_COUNT; ++r) out_counts[r] = 0;
    u8 status = style_lint_classify_path(rel_path);
    if (out_checked) *out_checked = status;
    if (status == PROJECT_LINT_STATUS_UNCHECKED || status == PROJECT_LINT_STATUS_EXCLUDED) return;
    if (!buf || len == 0) return;

    b32 is_base = (status == PROJECT_LINT_STATUS_BASE_EXEMPT);
    b32 is_os = (status == PROJECT_LINT_STATUS_OS_LAYER);
    b32 is_os_test = (status == PROJECT_LINT_STATUS_OS_TEST);

    int detail_count = 0;
    int overflow_count = 0;
    b32 in_block_comment = 0;
    u32 line_no = 1;
    usize pos = 0;

    u8 clean_line[2048];

    while (pos < len) {
        usize line_start = pos;
        while (pos < len && buf[pos] != '\n') pos++;
        usize raw_len = pos - line_start;
        if (pos < len && buf[pos] == '\n') pos++;
        if (raw_len > 0 && buf[line_start + raw_len - 1] == '\r') raw_len--;

        s8 raw_line = s8_from_parts(buf + line_start, (isize)raw_len);
        usize clen = raw_len < sizeof(clean_line) ? raw_len : sizeof(clean_line);

        /* Strip comments & string/char literal bodies into clean_line while tracking multi-line comments. */
        b32 in_line_comment = 0;
        u8 in_quote = 0;
        for (usize i = 0; i < raw_len; ++i) {
            u8 c = buf[line_start + i];
            u8 next_c = (i + 1 < raw_len) ? buf[line_start + i + 1] : 0;
            u8 out_c = ' ';
            if (in_block_comment) {
                if (c == '*' && next_c == '/') {
                    if (i < clen) clean_line[i] = ' ';
                    if (i + 1 < clen) clean_line[i + 1] = ' ';
                    in_block_comment = 0;
                    i++;
                    continue;
                }
            } else if (in_line_comment) {
                out_c = ' ';
            } else if (in_quote) {
                if (c == '\\' && i + 1 < raw_len) {
                    if (i < clen) clean_line[i] = ' ';
                    if (i + 1 < clen) clean_line[i + 1] = ' ';
                    i++;
                    continue;
                }
                if (c == in_quote) {
                    out_c = c;
                    in_quote = 0;
                }
            } else {
                if (c == '/' && next_c == '*') {
                    if (i < clen) clean_line[i] = ' ';
                    if (i + 1 < clen) clean_line[i + 1] = ' ';
                    in_block_comment = 1;
                    i++;
                    continue;
                }
                if (c == '/' && next_c == '/') {
                    in_line_comment = 1;
                    out_c = ' ';
                } else if (c == '"' || c == '\'') {
                    in_quote = c;
                    out_c = c;
                } else {
                    out_c = c;
                }
            }
            if (i < clen) clean_line[i] = out_c;
        }

        s8 cline = s8_from_parts(clean_line, (isize)clen);
        s8 stripped = s8_trim(cline);
        if (stripped.len == 0) {
            line_no++;
            continue;
        }

        /* 1. Include boundary checks on raw line. */
        if (!is_os) {
            b32 is_libc_inc = 0, is_posix_inc = 0;
            s8 hdr = {0};
            if (style_lint_match_include(raw_line, &is_libc_inc, &is_posix_inc, &hdr)) {
                if (is_libc_inc) {
                    if (out_counts[PROJECT_LINT_LIBC_CALLS] < 65535u) out_counts[PROJECT_LINT_LIBC_CALLS]++;
                    style_lint_record_detail(detail, &detail_count, max_detail, &overflow_count,
                                             line_no, "libc", raw_line);
                }
                if (is_posix_inc && !is_os_test) {
                    if (out_counts[PROJECT_LINT_POSIX_INCLUDES] < 65535u) out_counts[PROJECT_LINT_POSIX_INCLUDES]++;
                    style_lint_record_detail(detail, &detail_count, max_detail, &overflow_count,
                                             line_no, "posix", raw_line);
                }
            }
        }

        /* Skip preprocessor lines for code-body checks. */
        if (stripped.data[0] == '#') {
            line_no++;
            continue;
        }

        /* 2, 3, 6: Identifier scan (legacy_types, raw_long, libc_calls). */
        b32 saw_raw_long = 0;
        for (isize i = 0; i < cline.len; ) {
            if (style_lint_is_ident_start(cline.data[i])) {
                isize start = i;
                while (i < cline.len && style_lint_is_ident_char(cline.data[i])) i++;
                s8 tok = s8_slice(cline, start, i);
                if (!is_base) {
                    if (style_lint_is_legacy_type(tok)) {
                        if (out_counts[PROJECT_LINT_LEGACY_TYPES] < 65535u) out_counts[PROJECT_LINT_LEGACY_TYPES]++;
                        style_lint_record_detail(detail, &detail_count, max_detail, &overflow_count,
                                                 line_no, "type", tok);
                    } else if (!saw_raw_long && s8_eq(tok, s8_lit("long"))) {
                        saw_raw_long = 1;
                        if (out_counts[PROJECT_LINT_RAW_LONG] < 65535u) out_counts[PROJECT_LINT_RAW_LONG]++;
                        style_lint_record_detail(detail, &detail_count, max_detail, &overflow_count,
                                                 line_no, "long", raw_line);
                    }
                }
                if (!is_os && style_lint_is_libc_call(tok)) {
                    isize k = i;
                    while (k < cline.len && (cline.data[k] == ' ' || cline.data[k] == '\t')) k++;
                    if (k < cline.len && cline.data[k] == '(') {
                        if (out_counts[PROJECT_LINT_LIBC_CALLS] < 65535u) out_counts[PROJECT_LINT_LIBC_CALLS]++;
                        style_lint_record_detail(detail, &detail_count, max_detail, &overflow_count,
                                                 line_no, "libc", tok);
                    }
                }
            } else {
                i++;
            }
        }

        /* 4. Cramped comma (`a,b` with no space after comma). */
        for (isize i = 0; i + 1 < cline.len; ++i) {
            if (cline.data[i] == ',') {
                u8 nx = cline.data[i + 1];
                if (ascii_is_alnum(nx) || nx == '_' || nx == '"' || nx == '\'' ||
                    nx == '&' || nx == '*' || nx == '(') {
                    if (out_counts[PROJECT_LINT_CRAMPED_COMMA] < 65535u) out_counts[PROJECT_LINT_CRAMPED_COMMA]++;
                    style_lint_record_detail(detail, &detail_count, max_detail, &overflow_count,
                                             line_no, "comma", raw_line);
                    break;
                }
            }
        }

        /* 5. Multiple statements on one line (outside for(...) headers and struct/enum/case lines). */
        if (!style_lint_line_exempt_multi_stmt(stripped)) {
            b32 in_for_hdr = 0;
            int for_depth = 0;
            int semi_after_code = 0;
            b32 saw_first_semi = 0;
            b32 saw_code_after_semi = 0;
            for (isize i = 0; i < cline.len; ++i) {
                u8 c = cline.data[i];
                if (!in_for_hdr && c == 'f' && i + 3 <= cline.len &&
                    MemoryMatch(cline.data + i, "for", 3) &&
                    (i == 0 || !style_lint_is_ident_char(cline.data[i - 1])) &&
                    (i + 3 == cline.len || !style_lint_is_ident_char(cline.data[i + 3]))) {
                    isize k = i + 3;
                    while (k < cline.len && (cline.data[k] == ' ' || cline.data[k] == '\t')) k++;
                    if (k < cline.len && cline.data[k] == '(') {
                        in_for_hdr = 1;
                        for_depth = 1;
                        i = k;
                        continue;
                    }
                }
                if (in_for_hdr) {
                    if (c == '(') for_depth++;
                    else if (c == ')') {
                        for_depth--;
                        if (for_depth <= 0) in_for_hdr = 0;
                    }
                    continue;
                }
                if (c == ';') {
                    if (saw_first_semi && saw_code_after_semi) {
                        semi_after_code = 1;
                        break;
                    }
                    saw_first_semi = 1;
                    saw_code_after_semi = 0;
                } else if (saw_first_semi && !saw_code_after_semi) {
                    if (ascii_is_alpha(c) || c == '_' || c == '*' || c == '(') {
                        saw_code_after_semi = 1;
                    } else if (!ascii_is_space(c)) {
                        saw_first_semi = 0;
                    }
                }
            }
            if (semi_after_code) {
                if (out_counts[PROJECT_LINT_MULTI_STMT] < 65535u) out_counts[PROJECT_LINT_MULTI_STMT]++;
                style_lint_record_detail(detail, &detail_count, max_detail, &overflow_count,
                                         line_no, "multi", raw_line);
            }
        }

        line_no++;
    }

    if (detail && overflow_count > 0) {
        sb_fmt(detail, "\n  (+%d more violations)", overflow_count);
    }
}

#endif /* FASTC_STYLE_LINT_H */
