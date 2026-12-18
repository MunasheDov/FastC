#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "config_ini.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    CONFIG_INI_MAX_BYTES = 262144,
};

static const char MANAGERC_INI_TEMPLATE[] =
    "# managerc.ini: settings for ManagerC\n"
    "#\n"
    "# Edit by hand or in the live Options drawer (Ctrl+,). The drawer edits\n"
    "# only the key you change, preserving comments, blank lines, and ordering.\n"
    "# Changes on disk reload live while ManagerC is running.\n"
    "#\n"
    "# Project-local overrides can also be placed in <project_root>/.managerc.ini.\n"
    "\n"
    "[git_diff]\n"
    "# style: intensity | magnitude | diverging\n"
    "# style = intensity\n"
    "# scale: log | linear (relative to the largest modified file)\n"
    "# scale = log\n"
    "# intensity: 0.50 .. 1.50\n"
    "# intensity = 1.00\n"
    "# center_hue: 0 .. 360 degrees (distinct non-gray midpoint)\n"
    "# center_hue = 68.0\n"
    "# center_chroma: 0.05 .. 0.18\n"
    "# center_chroma = 0.115\n"
    "\n"
    "[treemap]\n"
    "# default_metric: lines | code_lines | statements | bytes\n"
    "# default_metric = lines\n"
    "# default_color: file_type | directory | activity_heat | recency | git_diff | coupling\n"
    "# default_color = file_type\n"
    "# chroma_boost: 0.60 .. 1.50\n"
    "# chroma_boost = 1.00\n"
    "# hide_wrappers = false\n"
    "# hide_binaries = false\n"
    "\n"
    "[ui]\n"
    "# font_size: 11.0 .. 20.0\n"
    "# font_size = 14.0\n"
    "# anim_speed: 0.25 .. 3.00\n"
    "# anim_speed = 1.00\n"
    "\n"
    "[colors]\n"
    "# Filetype Oklch hues in degrees (0..360), optional second float for chroma:\n"
    "# .c = 248.0 0.112\n"
    "# .h = 194.0 0.102\n"
    "# .py = 148.0 0.108\n"
    "# .md = 68.0 0.104\n";

void config_options_defaults(ProjectOptions *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->loaded = 1;
    out->git_diff_style = GIT_DIFF_STYLE_INTENSITY;
    out->git_diff_log_scale = 1;
    out->git_diff_intensity = 1.0f;
    out->git_diff_center_hue = 68.0f;
    out->git_diff_center_chroma = 0.115f;
    out->default_metric = 0;
    out->default_color_mode = 0;
    out->hide_wrappers = 0;
    out->hide_binaries = 0;
    out->chroma_boost = 1.0f;
    out->font_size = 14.0f;
    out->anim_speed = 1.0f;
}

static int ensure_parent_dirs(const char *file_path) {
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", file_path);
    char *slash = strrchr(dir, '/');
    if (!slash || slash == dir) return 1;
    *slash = '\0';
    for (char *cursor = dir + 1;; ++cursor) {
        if (*cursor && *cursor != '/') continue;
        char saved = *cursor;
        *cursor = '\0';
        if (mkdir(dir, 0700) != 0 && errno != EEXIST) return 0;
        *cursor = saved;
        if (!saved) break;
    }
    return 1;
}

int config_ini_user_path(char out_path[PATH_MAX], int create_dir) {
    if (!out_path) return 0;
    const char *xdg = getenv("XDG_CONFIG_HOME");
    int ok = 0;
    if (xdg && xdg[0] == '/') {
        ok = snprintf(out_path, PATH_MAX, "%s/managerc/managerc.ini", xdg) < PATH_MAX;
    } else {
        const char *home = getenv("HOME");
        if (home && home[0] == '/') {
            ok = snprintf(out_path, PATH_MAX, "%s/.config/managerc/managerc.ini", home) < PATH_MAX;
        }
    }
    if (!ok) return 0;
    if (create_dir && !ensure_parent_dirs(out_path)) return 0;
    return 1;
}

static char *read_file_text(const char *path, size_t *out_len) {
    if (out_len) *out_len = 0;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        st.st_size > CONFIG_INI_MAX_BYTES) {
        close(fd);
        return NULL;
    }
    size_t cap = (size_t)st.st_size;
    char *buf = (char *)malloc(cap + 1);
    if (!buf) {
        close(fd);
        return NULL;
    }
    size_t used = 0;
    while (used < cap) {
        ssize_t n = read(fd, buf + used, cap - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(fd);
    buf[used] = '\0';
    if (out_len) *out_len = used;
    return buf;
}

static int write_file_atomic(const char *path, const char *data, size_t len) {
    if (!ensure_parent_dirs(path)) return 0;
    char temp[PATH_MAX + 16];
    int n = snprintf(temp, sizeof(temp), "%s.tmp.XXXXXX", path);
    if (n < 0 || (size_t)n >= sizeof(temp)) return 0;
    int fd = mkstemp(temp);
    if (fd < 0) return 0;
    size_t off = 0;
    int ok = 1;
    while (off < len) {
        ssize_t written = write(fd, data + off, len - off);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) { ok = 0; break; }
        off += (size_t)written;
    }
    if (close(fd) != 0) ok = 0;
    if (!ok || rename(temp, path) != 0) {
        unlink(temp);
        return 0;
    }
    return 1;
}

static void record_diag(char *diag, size_t diag_cap, const char *path, int lineno, const char *msg) {
    if (!diag || diag_cap == 0 || diag[0] != '\0') return;
    const char *base = strrchr(path, '/');
    snprintf(diag, diag_cap, "%s:%d: %s", base ? base + 1 : path, lineno, msg);
}

static float clamp_f(float lo, float v, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int parse_bool_val(const char *val, int *out) {
    if (!strcasecmp(val, "true") || !strcasecmp(val, "yes") || !strcasecmp(val, "on") || !strcmp(val, "1")) {
        *out = 1;
        return 1;
    }
    if (!strcasecmp(val, "false") || !strcasecmp(val, "no") || !strcasecmp(val, "off") || !strcmp(val, "0")) {
        *out = 0;
        return 1;
    }
    return 0;
}

static int parse_float_val(const char *val, float *out) {
    char *end = NULL;
    float v = strtof(val, &end);
    if (!end || end == val) return 0;
    while (*end == ' ' || *end == '\t') end++;
    if (*end != '\0' || !isfinite(v)) return 0;
    *out = v;
    return 1;
}

static void hue_upsert(ProjectHueRule *rules, int *count, const char *raw_key, float hue_deg, float chroma) {
    if (!rules || !count || !raw_key || !raw_key[0]) return;
    char key[24];
    size_t klen = 0;
    for (size_t i = 0; raw_key[i] && klen + 1 < sizeof(key); ++i) {
        unsigned char ch = (unsigned char)raw_key[i];
        if (ch >= 'A' && ch <= 'Z') ch = (unsigned char)(ch - 'A' + 'a');
        key[klen++] = (char)ch;
    }
    key[klen] = '\0';
    if (klen == 0) return;
    while (hue_deg < 0.0f) hue_deg += 360.0f;
    while (hue_deg >= 360.0f) hue_deg -= 360.0f;
    if (chroma < 0.0f) chroma = 0.0f;
    if (chroma > 0.30f) chroma = 0.30f;

    for (int i = 0; i < *count; ++i) {
        if (strcmp(rules[i].ext, key) == 0) {
            rules[i].hue_deg = hue_deg;
            if (chroma > 0.0f) rules[i].chroma = chroma;
            return;
        }
    }
    if (*count >= PROJECT_HUE_RULES_MAX) return;
    ProjectHueRule *r = &rules[(*count)++];
    memset(r, 0, sizeof(*r));
    memcpy(r->ext, key, klen + 1);
    r->hue_deg = hue_deg;
    r->chroma = chroma;
}

/* Strip trailing inline comment starting at whitespace + '#' + (whitespace|EOL),
   matching Prospero's rule so values like '#ff99ff' stay intact. */
static size_t value_span_end(const char *line, size_t start, size_t line_len) {
    int in_quotes = 0;
    size_t end = line_len;
    for (size_t i = start; i < line_len; ++i) {
        char c = line[i];
        if (c == '"' && (i == start || line[i - 1] != '\\')) {
            in_quotes = !in_quotes;
        } else if (!in_quotes && c == '#' && i > start &&
                   (line[i - 1] == ' ' || line[i - 1] == '\t') &&
                   (i + 1 == line_len || line[i + 1] == ' ' || line[i + 1] == '\t')) {
            end = i;
            break;
        }
    }
    while (end > start && (line[end - 1] == ' ' || line[end - 1] == '\t')) end--;
    return end;
}

static void apply_ini_kv(const char *path, int lineno,
                         const char *section, const char *key, const char *val,
                         ProjectOptions *options,
                         ProjectHueRule *hue_rules, int *hue_count,
                         char *diag, size_t diag_cap) {
    if (!strcmp(section, "git_diff")) {
        if (!strcmp(key, "style")) {
            if (!strcasecmp(val, "intensity")) options->git_diff_style = GIT_DIFF_STYLE_INTENSITY;
            else if (!strcasecmp(val, "magnitude")) options->git_diff_style = GIT_DIFF_STYLE_MAGNITUDE;
            else if (!strcasecmp(val, "diverging")) options->git_diff_style = GIT_DIFF_STYLE_DIVERGING;
            else record_diag(diag, diag_cap, path, lineno, "invalid git_diff.style (use intensity|magnitude|diverging)");
        } else if (!strcmp(key, "scale")) {
            if (!strcasecmp(val, "log")) options->git_diff_log_scale = 1;
            else if (!strcasecmp(val, "linear")) options->git_diff_log_scale = 0;
            else record_diag(diag, diag_cap, path, lineno, "invalid git_diff.scale (use log|linear)");
        } else if (!strcmp(key, "intensity")) {
            float v = 0.0f;
            if (parse_float_val(val, &v)) options->git_diff_intensity = clamp_f(0.50f, v, 1.50f);
            else record_diag(diag, diag_cap, path, lineno, "invalid git_diff.intensity");
        } else if (!strcmp(key, "center_hue")) {
            float v = 0.0f;
            if (parse_float_val(val, &v)) {
                while (v < 0.0f) v += 360.0f;
                while (v >= 360.0f) v -= 360.0f;
                options->git_diff_center_hue = v;
            } else {
                record_diag(diag, diag_cap, path, lineno, "invalid git_diff.center_hue");
            }
        } else if (!strcmp(key, "center_chroma")) {
            float v = 0.0f;
            if (parse_float_val(val, &v)) options->git_diff_center_chroma = clamp_f(0.05f, v, 0.18f);
            else record_diag(diag, diag_cap, path, lineno, "invalid git_diff.center_chroma");
        } else {
            char msg[96];
            snprintf(msg, sizeof msg, "unknown key '%s' in [git_diff]", key);
            record_diag(diag, diag_cap, path, lineno, msg);
        }
    } else if (!strcmp(section, "treemap")) {
        if (!strcmp(key, "default_metric")) {
            if (!strcasecmp(val, "lines")) options->default_metric = 0;
            else if (!strcasecmp(val, "code_lines")) options->default_metric = 1;
            else if (!strcasecmp(val, "statements")) options->default_metric = 2;
            else if (!strcasecmp(val, "bytes")) options->default_metric = 3;
            else record_diag(diag, diag_cap, path, lineno, "invalid treemap.default_metric");
        } else if (!strcmp(key, "default_color")) {
            if (!strcasecmp(val, "file_type")) options->default_color_mode = 0;
            else if (!strcasecmp(val, "directory")) options->default_color_mode = 1;
            else if (!strcasecmp(val, "activity_heat")) options->default_color_mode = 2;
            else if (!strcasecmp(val, "recency")) options->default_color_mode = 3;
            else if (!strcasecmp(val, "git_diff")) options->default_color_mode = 4;
            else if (!strcasecmp(val, "coupling")) options->default_color_mode = 5;
            else record_diag(diag, diag_cap, path, lineno, "invalid treemap.default_color");
        } else if (!strcmp(key, "chroma_boost")) {
            float v = 0.0f;
            if (parse_float_val(val, &v)) options->chroma_boost = clamp_f(0.60f, v, 1.50f);
            else record_diag(diag, diag_cap, path, lineno, "invalid treemap.chroma_boost");
        } else if (!strcmp(key, "hide_wrappers")) {
            int b = 0;
            if (parse_bool_val(val, &b)) options->hide_wrappers = b;
            else record_diag(diag, diag_cap, path, lineno, "invalid treemap.hide_wrappers");
        } else if (!strcmp(key, "hide_binaries")) {
            int b = 0;
            if (parse_bool_val(val, &b)) options->hide_binaries = b;
            else record_diag(diag, diag_cap, path, lineno, "invalid treemap.hide_binaries");
        } else {
            char msg[96];
            snprintf(msg, sizeof msg, "unknown key '%s' in [treemap]", key);
            record_diag(diag, diag_cap, path, lineno, msg);
        }
    } else if (!strcmp(section, "ui")) {
        if (!strcmp(key, "font_size")) {
            float v = 0.0f;
            if (parse_float_val(val, &v)) options->font_size = clamp_f(11.0f, v, 20.0f);
            else record_diag(diag, diag_cap, path, lineno, "invalid ui.font_size");
        } else if (!strcmp(key, "anim_speed")) {
            float v = 0.0f;
            if (parse_float_val(val, &v)) options->anim_speed = clamp_f(0.25f, v, 3.00f);
            else record_diag(diag, diag_cap, path, lineno, "invalid ui.anim_speed");
        } else {
            char msg[96];
            snprintf(msg, sizeof msg, "unknown key '%s' in [ui]", key);
            record_diag(diag, diag_cap, path, lineno, msg);
        }
    } else if (!strcmp(section, "colors")) {
        float deg = 0.0f, chroma = 0.0f;
        int parsed = sscanf(val, "%f %f", &deg, &chroma);
        if (parsed >= 1 && isfinite(deg) && (parsed < 2 || isfinite(chroma))) {
            hue_upsert(hue_rules, hue_count, key, deg, parsed >= 2 ? chroma : 0.0f);
        } else {
            record_diag(diag, diag_cap, path, lineno, "invalid color hue (expected degrees [chroma])");
        }
    } else {
        record_diag(diag, diag_cap, path, lineno, "unknown INI section");
    }
}

static int load_single_ini(const char *path,
                           ProjectOptions *options,
                           ProjectHueRule *hue_rules, int *hue_count,
                           char *diag, size_t diag_cap) {
    size_t len = 0;
    char *text = read_file_text(path, &len);
    if (!text) return 0;

    char section[64] = "";
    size_t pos = (len >= 3 && (unsigned char)text[0] == 0xEF &&
                  (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) ? 3 : 0;
    int lineno = 0;

    while (pos < len) {
        lineno++;
        size_t line_start = pos;
        while (pos < len && text[pos] != '\n') pos++;
        size_t line_end = pos;
        if (pos < len && text[pos] == '\n') pos++;
        if (line_end > line_start && text[line_end - 1] == '\r') line_end--;

        const char *line = text + line_start;
        size_t l = line_end - line_start;
        size_t p = 0;
        while (p < l && (line[p] == ' ' || line[p] == '\t')) p++;
        if (p == l || line[p] == '#' || line[p] == ';') continue;

        if (line[p] == '[') {
            size_t close = p + 1;
            while (close < l && line[close] != ']') close++;
            if (close == l || close == p + 1) {
                record_diag(diag, diag_cap, path, lineno, "malformed section header");
                section[0] = '\0';
                continue;
            }
            size_t sb = p + 1, se = close;
            while (sb < se && (line[sb] == ' ' || line[sb] == '\t')) sb++;
            while (se > sb && (line[se - 1] == ' ' || line[se - 1] == '\t')) se--;
            size_t slen = se - sb;
            if (slen >= sizeof(section)) slen = sizeof(section) - 1;
            for (size_t i = 0; i < slen; ++i) {
                unsigned char c = (unsigned char)line[sb + i];
                section[i] = (char)((c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c);
            }
            section[slen] = '\0';
            continue;
        }

        size_t eq = p;
        while (eq < l && line[eq] != '=') eq++;
        if (eq == l) {
            record_diag(diag, diag_cap, path, lineno, "expected key = value");
            continue;
        }
        size_t kb = p, ke = eq;
        while (ke > kb && (line[ke - 1] == ' ' || line[ke - 1] == '\t')) ke--;
        size_t vb = eq + 1;
        while (vb < l && (line[vb] == ' ' || line[vb] == '\t')) vb++;
        size_t ve = value_span_end(line, vb, l);

        if (ve >= vb + 2 && line[vb] == '"' && line[ve - 1] == '"') {
            vb++;
            ve--;
        }
        if (ke <= kb || !section[0]) {
            record_diag(diag, diag_cap, path, lineno, !section[0] ? "key outside section" : "empty key");
            continue;
        }
        char key[64], val[256];
        size_t klen = ke - kb;
        if (klen >= sizeof(key)) klen = sizeof(key) - 1;
        for (size_t i = 0; i < klen; ++i) {
            unsigned char c = (unsigned char)line[kb + i];
            key[i] = (char)((c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c);
        }
        key[klen] = '\0';

        size_t vlen = ve - vb;
        if (vlen >= sizeof(val)) vlen = sizeof(val) - 1;
        memcpy(val, line + vb, vlen);
        val[vlen] = '\0';

        apply_ini_kv(path, lineno, section, key, val, options, hue_rules, hue_count, diag, diag_cap);
    }

    free(text);
    return 1;
}

int config_ini_load_all(const char *project_root,
                        ProjectOptions *options,
                        ProjectHueRule *hue_rules, int *hue_rule_count,
                        char *out_path, size_t out_path_cap,
                        char *out_diag, size_t out_diag_cap) {
    config_options_defaults(options);
    if (out_diag && out_diag_cap > 0) out_diag[0] = '\0';

    char user_path[PATH_MAX];
    int have_user = config_ini_user_path(user_path, 0);
    if (out_path && out_path_cap > 0) {
        snprintf(out_path, out_path_cap, "%s", have_user ? user_path : "");
    }

    int loaded_any = 0;
    if (have_user) {
        if (load_single_ini(user_path, options, hue_rules, hue_rule_count, out_diag, out_diag_cap)) {
            loaded_any = 1;
        }
    }
    if (project_root && project_root[0]) {
        char local_path[PATH_MAX];
        if (snprintf(local_path, sizeof(local_path), "%s/.managerc.ini", project_root) < (int)sizeof(local_path)) {
            if (load_single_ini(local_path, options, hue_rules, hue_rule_count, out_diag, out_diag_cap)) {
                loaded_any = 1;
            }
        }
    }
    options->loaded = loaded_any ? 2 : 1;
    return 1;
}

/* Prospero-inspired in-place INI editor: splices only the value span of an
   existing key (or uncomments its template line), preserving every comment,
   blank line, and untouched key byte-for-byte. */
int config_ini_set_key(const char *file_path,
                       const char *section,
                       const char *key,
                       const char *value) {
    if (!file_path || !file_path[0] || !section || !section[0] || !key || !key[0] || !value)
        return 0;

    size_t len = 0;
    char *text = read_file_text(file_path, &len);
    if (!text) {
        len = strlen(MANAGERC_INI_TEMPLATE);
        text = (char *)malloc(len + 1);
        if (!text) return 0;
        memcpy(text, MANAGERC_INI_TEMPLATE, len + 1);
    }

    char cur_sec[64] = "";
    int found_section = 0;
    size_t section_insert_pos = len;

    int found_active = 0;
    size_t active_val_beg = 0, active_val_end = 0;

    int found_commented = 0;
    size_t comm_line_beg = 0, comm_val_end = 0;

    size_t pos = 0;
    while (pos < len) {
        size_t line_start = pos;
        while (pos < len && text[pos] != '\n') pos++;
        size_t line_end = pos;
        size_t next_pos = (pos < len && text[pos] == '\n') ? pos + 1 : pos;
        size_t content_end = (line_end > line_start && text[line_end - 1] == '\r') ? line_end - 1 : line_end;

        const char *line = text + line_start;
        size_t l = content_end - line_start;
        size_t p = 0;
        while (p < l && (line[p] == ' ' || line[p] == '\t')) p++;

        if (p < l && line[p] == '[') {
            size_t close = p + 1;
            while (close < l && line[close] != ']') close++;
            if (close < l && close > p + 1) {
                size_t sb = p + 1, se = close;
                while (sb < se && (line[sb] == ' ' || line[sb] == '\t')) sb++;
                while (se > sb && (line[se - 1] == ' ' || line[se - 1] == '\t')) se--;
                size_t slen = se - sb;
                if (slen >= sizeof(cur_sec)) slen = sizeof(cur_sec) - 1;
                memcpy(cur_sec, line + sb, slen);
                cur_sec[slen] = '\0';
                if (strcasecmp(cur_sec, section) == 0) {
                    found_section = 1;
                    section_insert_pos = next_pos;
                }
            }
            pos = next_pos;
            continue;
        }

        if (strcasecmp(cur_sec, section) == 0) {
            if (p < l && line[p] != '#' && line[p] != ';') {
                section_insert_pos = next_pos;
                size_t eq = p;
                while (eq < l && line[eq] != '=') eq++;
                if (eq < l) {
                    size_t ke = eq;
                    while (ke > p && (line[ke - 1] == ' ' || line[ke - 1] == '\t')) ke--;
                    if (ke - p == strlen(key) && strncasecmp(line + p, key, ke - p) == 0) {
                        size_t vb = eq + 1;
                        while (vb < l && (line[vb] == ' ' || line[vb] == '\t')) vb++;
                        size_t ve = value_span_end(line, vb, l);
                        found_active = 1;
                        active_val_beg = line_start + vb;
                        active_val_end = line_start + ve;
                    }
                }
            } else if (p < l && line[p] == '#' && !found_active && !found_commented) {
                /* Check for commented template key: "# key = default" */
                size_t cp = p + 1;
                while (cp < l && (line[cp] == ' ' || line[cp] == '\t')) cp++;
                size_t eq = cp;
                while (eq < l && line[eq] != '=') eq++;
                if (eq < l) {
                    size_t ke = eq;
                    while (ke > cp && (line[ke - 1] == ' ' || line[ke - 1] == '\t')) ke--;
                    if (ke - cp == strlen(key) && strncasecmp(line + cp, key, ke - cp) == 0) {
                        size_t vb = eq + 1;
                        while (vb < l && (line[vb] == ' ' || line[vb] == '\t')) vb++;
                        size_t ve = value_span_end(line, vb, l);
                        found_commented = 1;
                        comm_line_beg = line_start;
                        comm_val_end = line_start + ve;
                    }
                }
                section_insert_pos = next_pos;
            }
        }
        pos = next_pos;
    }

    size_t val_len = strlen(value);
    size_t out_cap = len + strlen(section) + strlen(key) + val_len + 64;
    char *out = (char *)malloc(out_cap);
    if (!out) {
        free(text);
        return 0;
    }
    size_t out_len = 0;

    if (found_active) {
        memcpy(out + out_len, text, active_val_beg);
        out_len += active_val_beg;
        memcpy(out + out_len, value, val_len);
        out_len += val_len;
        memcpy(out + out_len, text + active_val_end, len - active_val_end);
        out_len += len - active_val_end;
    } else if (found_commented) {
        memcpy(out + out_len, text, comm_line_beg);
        out_len += comm_line_beg;
        out_len += (size_t)snprintf(out + out_len, out_cap - out_len, "%s = %s", key, value);
        memcpy(out + out_len, text + comm_val_end, len - comm_val_end);
        out_len += len - comm_val_end;
    } else if (found_section) {
        memcpy(out + out_len, text, section_insert_pos);
        out_len += section_insert_pos;
        if (out_len > 0 && out[out_len - 1] != '\n') out[out_len++] = '\n';
        out_len += (size_t)snprintf(out + out_len, out_cap - out_len, "%s = %s\n", key, value);
        memcpy(out + out_len, text + section_insert_pos, len - section_insert_pos);
        out_len += len - section_insert_pos;
    } else {
        memcpy(out + out_len, text, len);
        out_len += len;
        if (out_len > 0 && out[out_len - 1] != '\n') out[out_len++] = '\n';
        out_len += (size_t)snprintf(out + out_len, out_cap - out_len, "\n[%s]\n%s = %s\n", section, key, value);
    }

    free(text);
    int ok = write_file_atomic(file_path, out, out_len);
    free(out);
    return ok;
}

int config_ini_reset_file(const char *file_path) {
    if (!file_path || !file_path[0]) return 0;
    return write_file_atomic(file_path, MANAGERC_INI_TEMPLATE, strlen(MANAGERC_INI_TEMPLATE));
}
