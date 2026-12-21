#include "base.h"
#include "os.h"
#include "style_lint.h"

/*
 * Native FastC style & boundary checker using host/style_lint.h.
 * Scans the same roots, enforces the shared-UI ownership limits, and prints
 * the summary totals. Rules are locked at zero.
 */

enum {
    SCAN_DIRS_MAX = 1024,
    SCAN_PATH_CAP = 1024,
    SCAN_FILE_CAP = 8 * 1024 * 1024,
    SCAN_REPORT_FILES_MAX = 40,
    SCAN_DETAIL_CAP = 4096,
    SCAN_DETAIL_MAX = 16,
};

static const char *const SCAN_ROOTS[] = {
    "include", "host", "apps", "plugins", "export", "tools", "tests",
};

static const char *const RULE_NAMES[PROJECT_LINT_RULE_COUNT] = {
    "legacy_types", "raw_long", "cramped_comma", "multi_stmt", "libc_calls", "posix_includes",
};

static i32 scan_style_file(const char *path, const char *rel,
                           u32 *totals, usize *reported_files, usize *suppressed_files) {
    usize len = 0;
    u8 *buf = os_file_read_alloc(path, SCAN_FILE_CAP, &len);
    if (!buf) {
        os_stderr_fmt("ERR cannot read %s\n", rel);
        return 1;
    }
    s8 rel_s = s8_from_cstr(rel);
    if (s8_starts_with(rel_s, s8_lit("host/ui/"))) {
        const char *rest = rel + 8;
        if (style_lint_has_c_ext(rel) && cstr_find_char(rest, '/') &&
            s8_ends_with(rel_s, s8_lit(".c"))) {
            os_stderr_fmt("%s: nested source outside shared UI build glob\n", rel);
            os_mem_free(buf);
            return 1;
        }
        usize lines = 0;
        for (usize i = 0; i < len; i++) {
            if (buf[i] == '\n') lines++;
        }
        if (len > 0u && buf[len - 1u] != '\n') lines++;
        if (lines >= 1000u) {
            os_stderr_fmt("%s: keep shared UI owners below 1000 lines\n", rel);
            os_mem_free(buf);
            return 1;
        }
    }
    u16 counts[PROJECT_LINT_RULE_COUNT];
    u8 checked = 0;
    char detail[SCAN_DETAIL_CAP];
    StrBuf dsb = sb_from_buf(detail, sizeof(detail));
    style_lint_scan_buffer(rel, buf, len, counts, &checked, &dsb, SCAN_DETAIL_MAX);
    os_mem_free(buf);
    b32 has_violations = 0;
    for (i32 rule = 0; rule < PROJECT_LINT_RULE_COUNT; rule++) {
        totals[rule] += counts[rule];
        if (counts[rule] > 0u) has_violations = 1;
    }
    if (has_violations) {
        if (*reported_files < SCAN_REPORT_FILES_MAX) {
            os_stderr_fmt("%s:", rel);
            for (i32 rule = 0; rule < PROJECT_LINT_RULE_COUNT; rule++) {
                if (counts[rule] > 0u) os_stderr_fmt(" %s=%u", RULE_NAMES[rule], (u32)counts[rule]);
            }
            os_stderr_fmt("\n");
            if (detail[0]) os_stderr_fmt("%s\n", detail);
            (*reported_files)++;
        } else {
            (*suppressed_files)++;
        }
    }
    return 0;
}

static i32 scan_style_tree(void) {
    usize queue_capacity = (usize)SCAN_DIRS_MAX * (usize)SCAN_PATH_CAP;
    char *queue = (char *)os_mem_alloc(queue_capacity);
    if (!queue) {
        os_stderr_fmt("ERR style scan queue allocation failed\n");
        return 1;
    }
    usize queue_count = 0;
    usize queue_head = 0;
    for (usize root_index = 0; root_index < ArrayCount(SCAN_ROOTS); root_index++) {
        const char *root = SCAN_ROOTS[root_index];
        OsStat st;
        if (!os_stat(root, &st) || !st.is_dir) continue;
        if (queue_count >= SCAN_DIRS_MAX) {
            os_stderr_fmt("ERR style scan directory limit exceeded\n");
            os_mem_free(queue);
            return 1;
        }
        s8_copy_z(s8_from_cstr(root), queue + queue_count * SCAN_PATH_CAP, SCAN_PATH_CAP);
        queue_count++;
    }
    u32 totals[PROJECT_LINT_RULE_COUNT];
    MemoryZero(totals, sizeof(totals));
    usize reported_files = 0;
    usize suppressed_files = 0;
    i32 failed = 0;
    while (queue_head < queue_count && !failed) {
        char current[SCAN_PATH_CAP];
        s8_copy_z(s8_from_cstr(queue + queue_head * SCAN_PATH_CAP), current, sizeof(current));
        queue_head++;
        OsDir *dir = os_dir_open(current);
        if (!dir) continue;
        char name[256];
        OsStat entry;
        while (os_dir_next_stat(dir, name, sizeof(name), &entry)) {
            if (cstr_eq(name, ".") || cstr_eq(name, "..")) continue;
            char rel[SCAN_PATH_CAP];
            if (cstr_fmt(rel, sizeof(rel), "%s/%s", current, name) >= sizeof(rel)) continue;
            s8 rel_s = s8_from_cstr(rel);
            if (s8_starts_with(rel_s, s8_lit("export/wasm-shim"))) continue;
            if (entry.is_dir && !entry.is_symlink) {
                if (queue_count >= SCAN_DIRS_MAX) {
                    os_stderr_fmt("ERR style scan directory limit exceeded\n");
                    failed = 1;
                    break;
                }
                s8_copy_z(rel_s, queue + queue_count * SCAN_PATH_CAP, SCAN_PATH_CAP);
                queue_count++;
            } else if (entry.is_file && style_lint_has_c_ext(rel)) {
                if (scan_style_file(rel, rel, totals, &reported_files, &suppressed_files)) {
                    failed = 1;
                    break;
                }
            }
        }
        os_dir_close(dir);
    }
    os_mem_free(queue);
    if (reported_files > 0u && suppressed_files > 0u) {
        os_stderr_fmt("  (+%u more files)\n", (u32)suppressed_files);
    }
    if (failed) return 1;
    b32 regression = 0;
    for (i32 rule = 0; rule < PROJECT_LINT_RULE_COUNT; rule++) {
        if (totals[rule] > 0u) regression = 1;
    }
    if (regression) {
        os_stderr_fmt("STYLE LINT FAIL:");
        for (i32 rule = 0; rule < PROJECT_LINT_RULE_COUNT; rule++) {
            os_stderr_fmt(" %s=%u/0", RULE_NAMES[rule], totals[rule]);
        }
        os_stderr_fmt("\n");
        for (i32 rule = 0; rule < PROJECT_LINT_RULE_COUNT; rule++) {
            if (totals[rule] > 0u) {
                os_stderr_fmt("  REGRESSION %s: %u > baseline 0\n", RULE_NAMES[rule], totals[rule]);
            }
        }
        return 1;
    }
    os_stdout_fmt("STYLE LINT OK:");
    for (i32 rule = 0; rule < PROJECT_LINT_RULE_COUNT; rule++) {
        os_stdout_fmt(" %s=0/0", RULE_NAMES[rule]);
    }
    os_stdout_fmt("\n");
    return 0;
}

int main(void) {
    return scan_style_tree();
}
