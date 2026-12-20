#include "config_ini.h"
#include "os.h"
#include "scratch.h"

#include <math.h>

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
    "# default_metric: code_lines | bytes\n"
    "# default_metric = code_lines\n"
    "# default_color: file_type | directory | activity_heat | recency | git_diff | coupling | linter | repetition\n"
    "# default_color = file_type\n"
    "# chroma_boost: 0.60 .. 1.50\n"
    "# chroma_boost = 1.00\n"
    "# hide_wrappers = false\n"
    "# hide_binaries = false\n"
    "\n"
    "[ui]\n"
    "# theme: slate_dark | paper_light | midnight | high_contrast\n"
    "# theme = slate_dark\n"
    "# font_size: 11.0 .. 20.0\n"
    "# font_size = 14.0\n"
    "# anim_speed: 0.25 .. 3.00\n"
    "# anim_speed = 1.00\n"
    "# panel_chrome: classic | oklab_tint | essence_frame\n"
    "# panel_chrome = oklab_tint\n"
    "\n"
    "[colors]\n"
    "# Filetype Oklch hues in degrees (0..360), optional second float for chroma:\n"
    "# .c = 248.0 0.112\n"
    "# .h = 194.0 0.102\n"
    "# .py = 148.0 0.108\n"
    "# .md = 68.0 0.104\n"
    "\n"
    "[viewers]\n"
    "# Preferred default viewer scheme per extension (overrides ViewerCap priority):\n"
    "# .spall = spall\n"
    "# .md = source\n";

void config_options_defaults(ProjectOptions *out) {
    if (!out) return;
    MemoryZero(out, sizeof(*out));
    out->loaded = 1;
    out->git_diff_style = GIT_DIFF_STYLE_INTENSITY;
    out->git_diff_log_scale = 1;
    out->git_diff_intensity = 1.0f;
    out->git_diff_center_hue = 68.0f;
    out->git_diff_center_chroma = 0.115f;
    out->default_metric = 1;
    out->default_color_mode = 0;
    out->hide_wrappers = 0;
    out->hide_binaries = 0;
    out->chroma_boost = 1.0f;
    out->font_size = 14.0f;
    out->anim_speed = 1.0f;
    out->panel_chrome_style = PANEL_CHROME_OKLAB_TINT;
    out->theme_id = 0;
}

int config_ini_user_path(char out_path[PATH_MAX], int create_dir) {
    if (!out_path) return 0;
    char cfg_dir[OS_PATH_MAX];
    if (!os_config_dir(cfg_dir, sizeof(cfg_dir))) return 0;
    StrBuf sb = sb_from_buf(out_path, PATH_MAX);
    sb_cstr(&sb, cfg_dir);
    sb_cstr(&sb, "/managerc/managerc.ini");
    if (sb.len == 0 || sb.len + 1 >= sb.cap) return 0;
    if (create_dir && !os_dir_ensure_parent(out_path)) return 0;
    return 1;
}

static void record_diag(char *diag, usize diag_cap, const char *path, int lineno, s8 msg) {
    if (!diag || diag_cap == 0 || diag[0] != '\0') return;
    s8_cut_result base = s8_cut_last(s8_from_cstr(path), '/');
    StrBuf sb = sb_from_buf(diag, diag_cap);
    sb_s8(&sb, base.ok ? base.tail : base.head);
    sb_char(&sb, ':');
    sb_s64(&sb, lineno);
    sb_cstr(&sb, ": ");
    sb_s8(&sb, msg);
}

static void record_unknown_key(char *diag, usize diag_cap, const char *path, int lineno,
                               s8 key, const char *section_name) {
    char msg[128];
    StrBuf sb = sb_from_buf(msg, sizeof(msg));
    sb_cstr(&sb, "unknown key '");
    sb_s8(&sb, key);
    sb_cstr(&sb, "' in [");
    sb_cstr(&sb, section_name);
    sb_char(&sb, ']');
    record_diag(diag, diag_cap, path, lineno, sb_s8_view(&sb));
}

static float clamp_f(float lo, float v, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int parse_bool_val(s8 val, int *out) {
    if (s8_eq_nocase(val, s8_lit("true")) || s8_eq_nocase(val, s8_lit("yes")) ||
        s8_eq_nocase(val, s8_lit("on")) || s8_eq(val, s8_lit("1"))) {
        *out = 1;
        return 1;
    }
    if (s8_eq_nocase(val, s8_lit("false")) || s8_eq_nocase(val, s8_lit("no")) ||
        s8_eq_nocase(val, s8_lit("off")) || s8_eq(val, s8_lit("0"))) {
        *out = 0;
        return 1;
    }
    return 0;
}

static int parse_float_val(s8 val, float *out) {
    f64 d = 0.0;
    if (!s8_parse_f64(val, &d) || !isfinite(d)) return 0;
    *out = (float)d;
    return 1;
}

static void hue_upsert(ProjectHueRule *rules, int *count, s8 raw_key, float hue_deg, float chroma) {
    if (!rules || !count || raw_key.len <= 0) return;
    char key[24];
    usize klen = s8_copy_lower_z(raw_key, key, sizeof(key));
    if (klen == 0) return;
    s8 key_s = s8_from_parts((const u8 *)key, (isize)klen);
    while (hue_deg < 0.0f) hue_deg += 360.0f;
    while (hue_deg >= 360.0f) hue_deg -= 360.0f;
    if (chroma < 0.0f) chroma = 0.0f;
    if (chroma > 0.30f) chroma = 0.30f;

    for (int i = 0; i < *count; ++i) {
        if (s8_eq(s8_from_cstr(rules[i].ext), key_s)) {
            rules[i].hue_deg = hue_deg;
            if (chroma > 0.0f) rules[i].chroma = chroma;
            return;
        }
    }
    if (*count >= PROJECT_HUE_RULES_MAX) return;
    ProjectHueRule *r = &rules[(*count)++];
    MemoryZero(r, sizeof(*r));
    MemoryCopy(r->ext, key, klen + 1);
    r->hue_deg = hue_deg;
    r->chroma = chroma;
}

/* Strip trailing inline comment starting at whitespace + '#' + (whitespace|EOL),
   matching Prospero's rule so values like '#ff99ff' stay intact. */
static usize value_span_end(const char *line, usize start, usize line_len) {
    int in_quotes = 0;
    usize end = line_len;
    for (usize i = start; i < line_len; ++i) {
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
                         s8 section, s8 key, s8 val,
                         ProjectOptions *options,
                         ProjectHueRule *hue_rules, int *hue_count,
                         char *diag, usize diag_cap) {
    if (s8_eq(section, s8_lit("git_diff"))) {
        if (s8_eq(key, s8_lit("style"))) {
            if (s8_eq_nocase(val, s8_lit("intensity"))) options->git_diff_style = GIT_DIFF_STYLE_INTENSITY;
            else if (s8_eq_nocase(val, s8_lit("magnitude"))) options->git_diff_style = GIT_DIFF_STYLE_MAGNITUDE;
            else if (s8_eq_nocase(val, s8_lit("diverging"))) options->git_diff_style = GIT_DIFF_STYLE_DIVERGING;
            else record_diag(diag, diag_cap, path, lineno, s8_lit("invalid git_diff.style (use intensity|magnitude|diverging)"));
        } else if (s8_eq(key, s8_lit("scale"))) {
            if (s8_eq_nocase(val, s8_lit("log"))) options->git_diff_log_scale = 1;
            else if (s8_eq_nocase(val, s8_lit("linear"))) options->git_diff_log_scale = 0;
            else record_diag(diag, diag_cap, path, lineno, s8_lit("invalid git_diff.scale (use log|linear)"));
        } else if (s8_eq(key, s8_lit("intensity"))) {
            float v = 0.0f;
            if (parse_float_val(val, &v)) options->git_diff_intensity = clamp_f(0.50f, v, 1.50f);
            else record_diag(diag, diag_cap, path, lineno, s8_lit("invalid git_diff.intensity"));
        } else if (s8_eq(key, s8_lit("center_hue"))) {
            float v = 0.0f;
            if (parse_float_val(val, &v)) {
                while (v < 0.0f) v += 360.0f;
                while (v >= 360.0f) v -= 360.0f;
                options->git_diff_center_hue = v;
            } else {
                record_diag(diag, diag_cap, path, lineno, s8_lit("invalid git_diff.center_hue"));
            }
        } else if (s8_eq(key, s8_lit("center_chroma"))) {
            float v = 0.0f;
            if (parse_float_val(val, &v)) options->git_diff_center_chroma = clamp_f(0.05f, v, 0.18f);
            else record_diag(diag, diag_cap, path, lineno, s8_lit("invalid git_diff.center_chroma"));
        } else {
            record_unknown_key(diag, diag_cap, path, lineno, key, "git_diff");
        }
    } else if (s8_eq(section, s8_lit("treemap"))) {
        if (s8_eq(key, s8_lit("default_metric"))) {
            if (s8_eq_nocase(val, s8_lit("lines"))) options->default_metric = 0;
            else if (s8_eq_nocase(val, s8_lit("code_lines"))) options->default_metric = 1;
            else if (s8_eq_nocase(val, s8_lit("statements"))) options->default_metric = 2;
            else if (s8_eq_nocase(val, s8_lit("bytes"))) options->default_metric = 3;
            else record_diag(diag, diag_cap, path, lineno, s8_lit("invalid treemap.default_metric"));
        } else if (s8_eq(key, s8_lit("default_color"))) {
            if (s8_eq_nocase(val, s8_lit("file_type"))) options->default_color_mode = 0;
            else if (s8_eq_nocase(val, s8_lit("directory"))) options->default_color_mode = 1;
            else if (s8_eq_nocase(val, s8_lit("activity_heat"))) options->default_color_mode = 2;
            else if (s8_eq_nocase(val, s8_lit("recency"))) options->default_color_mode = 3;
            else if (s8_eq_nocase(val, s8_lit("git_diff"))) options->default_color_mode = 4;
            else if (s8_eq_nocase(val, s8_lit("coupling"))) options->default_color_mode = 5;
            else if (s8_eq_nocase(val, s8_lit("linter"))) options->default_color_mode = 6;
            else if (s8_eq_nocase(val, s8_lit("repetition"))) options->default_color_mode = 7;
            else record_diag(diag, diag_cap, path, lineno, s8_lit("invalid treemap.default_color"));
        } else if (s8_eq(key, s8_lit("chroma_boost"))) {
            float v = 0.0f;
            if (parse_float_val(val, &v)) options->chroma_boost = clamp_f(0.60f, v, 1.50f);
            else record_diag(diag, diag_cap, path, lineno, s8_lit("invalid treemap.chroma_boost"));
        } else if (s8_eq(key, s8_lit("hide_wrappers"))) {
            int b = 0;
            if (parse_bool_val(val, &b)) options->hide_wrappers = b;
            else record_diag(diag, diag_cap, path, lineno, s8_lit("invalid treemap.hide_wrappers"));
        } else if (s8_eq(key, s8_lit("hide_binaries"))) {
            int b = 0;
            if (parse_bool_val(val, &b)) options->hide_binaries = b;
            else record_diag(diag, diag_cap, path, lineno, s8_lit("invalid treemap.hide_binaries"));
        } else {
            record_unknown_key(diag, diag_cap, path, lineno, key, "treemap");
        }
    } else if (s8_eq(section, s8_lit("ui"))) {
        if (s8_eq(key, s8_lit("font_size"))) {
            float v = 0.0f;
            if (parse_float_val(val, &v)) options->font_size = clamp_f(11.0f, v, 20.0f);
            else record_diag(diag, diag_cap, path, lineno, s8_lit("invalid ui.font_size"));
        } else if (s8_eq(key, s8_lit("anim_speed"))) {
            float v = 0.0f;
            if (parse_float_val(val, &v)) options->anim_speed = clamp_f(0.25f, v, 3.00f);
            else record_diag(diag, diag_cap, path, lineno, s8_lit("invalid ui.anim_speed"));
        } else if (s8_eq(key, s8_lit("panel_chrome"))) {
            if (s8_eq_nocase(val, s8_lit("classic"))) options->panel_chrome_style = PANEL_CHROME_CLASSIC;
            else if (s8_eq_nocase(val, s8_lit("oklab_tint"))) options->panel_chrome_style = PANEL_CHROME_OKLAB_TINT;
            else if (s8_eq_nocase(val, s8_lit("essence_frame"))) options->panel_chrome_style = PANEL_CHROME_ESSENCE_FRAME;
            else record_diag(diag, diag_cap, path, lineno, s8_lit("invalid ui.panel_chrome (use classic|oklab_tint|essence_frame)"));
        } else if (s8_eq(key, s8_lit("theme"))) {
            if (s8_eq_nocase(val, s8_lit("slate_dark")) || s8_eq_nocase(val, s8_lit("dark"))) options->theme_id = 0;
            else if (s8_eq_nocase(val, s8_lit("paper_light")) || s8_eq_nocase(val, s8_lit("light"))) options->theme_id = 1;
            else if (s8_eq_nocase(val, s8_lit("midnight"))) options->theme_id = 2;
            else if (s8_eq_nocase(val, s8_lit("high_contrast"))) options->theme_id = 3;
            else record_diag(diag, diag_cap, path, lineno, s8_lit("invalid ui.theme (use slate_dark|paper_light|midnight|high_contrast)"));
        } else {
            record_unknown_key(diag, diag_cap, path, lineno, key, "ui");
        }
    } else if (s8_eq(section, s8_lit("colors"))) {
        s8 trimmed = s8_trim(val);
        s8_cut_result split = s8_cut(trimmed, ' ');
        if (!split.ok) split = s8_cut(trimmed, '\t');
        float deg = 0.0f;
        float chroma = 0.0f;
        s8 first = s8_trim(split.head);
        s8 second = s8_trim(split.tail);
        if (parse_float_val(first, &deg) && (second.len == 0 || parse_float_val(second, &chroma))) {
            hue_upsert(hue_rules, hue_count, key, deg, second.len > 0 ? chroma : 0.0f);
        } else {
            record_diag(diag, diag_cap, path, lineno, s8_lit("invalid color hue (expected degrees [chroma])"));
        }
    } else if (s8_eq(section, s8_lit("viewers"))) {
        char ext_buf[24];
        char sch_buf[32];
        usize elen = s8_copy_lower_z(key, ext_buf, sizeof(ext_buf));
        usize slen = s8_copy_lower_z(s8_trim(val), sch_buf, sizeof(sch_buf));
        if (elen > 0 && slen > 0) {
            int found = 0;
            for (int i = 0; i < options->viewer_rule_count; ++i) {
                if (s8_eq(s8_from_cstr(options->viewer_rules[i].ext), s8_from_parts((const u8 *)ext_buf, (isize)elen))) {
                    MemoryCopy(options->viewer_rules[i].scheme, sch_buf, slen + 1);
                    found = 1;
                    break;
                }
            }
            if (!found && options->viewer_rule_count < PROJECT_VIEWER_RULES_MAX) {
                ProjectViewerRule *vr = &options->viewer_rules[options->viewer_rule_count++];
                MemoryZero(vr, sizeof(*vr));
                MemoryCopy(vr->ext, ext_buf, elen + 1);
                MemoryCopy(vr->scheme, sch_buf, slen + 1);
            }
        } else {
            record_diag(diag, diag_cap, path, lineno, s8_lit("invalid [viewers] mapping (expected .ext = scheme)"));
        }
    } else {
        record_diag(diag, diag_cap, path, lineno, s8_lit("unknown INI section"));
    }
}

static int load_single_ini(const char *path,
                           ProjectOptions *options,
                           ProjectHueRule *hue_rules, int *hue_count,
                           char *diag, usize diag_cap) {
    usize len = 0;
    char *text = (char *)os_file_read_alloc(path, CONFIG_INI_MAX_BYTES, &len);
    if (!text) return 0;

    char section_buf[64] = "";
    s8 section = s8_from_parts((const u8 *)section_buf, 0);
    usize pos = (len >= 3 && (u8)text[0] == 0xEF &&
                 (u8)text[1] == 0xBB && (u8)text[2] == 0xBF) ? 3 : 0;
    int lineno = 0;

    while (pos < len) {
        lineno++;
        usize line_start = pos;
        while (pos < len && text[pos] != '\n') pos++;
        usize line_end = pos;
        if (pos < len && text[pos] == '\n') pos++;
        if (line_end > line_start && text[line_end - 1] == '\r') line_end--;

        const char *line = text + line_start;
        usize l = line_end - line_start;
        usize p = 0;
        while (p < l && (line[p] == ' ' || line[p] == '\t')) p++;
        if (p == l || line[p] == '#' || line[p] == ';') continue;

        if (line[p] == '[') {
            usize close = p + 1;
            while (close < l && line[close] != ']') close++;
            if (close == l || close == p + 1) {
                record_diag(diag, diag_cap, path, lineno, s8_lit("malformed section header"));
                section_buf[0] = '\0';
                section = s8_from_parts((const u8 *)section_buf, 0);
                continue;
            }
            s8 raw_sec = s8_trim(s8_from_parts((const u8 *)(line + p + 1), (isize)(close - (p + 1))));
            usize slen = s8_copy_lower_z(raw_sec, section_buf, sizeof(section_buf));
            section = s8_from_parts((const u8 *)section_buf, (isize)slen);
            continue;
        }

        usize eq = p;
        while (eq < l && line[eq] != '=') eq++;
        if (eq == l) {
            record_diag(diag, diag_cap, path, lineno, s8_lit("expected key = value"));
            continue;
        }
        s8 raw_key = s8_trim(s8_from_parts((const u8 *)(line + p), (isize)(eq - p)));
        usize vb = eq + 1;
        while (vb < l && (line[vb] == ' ' || line[vb] == '\t')) vb++;
        usize ve = value_span_end(line, vb, l);
        if (ve >= vb + 2 && line[vb] == '"' && line[ve - 1] == '"') {
            vb++;
            ve--;
        }
        if (raw_key.len <= 0 || section.len <= 0) {
            record_diag(diag, diag_cap, path, lineno,
                        section.len <= 0 ? s8_lit("key outside section") : s8_lit("empty key"));
            continue;
        }
        char key_buf[64];
        usize klen = s8_copy_lower_z(raw_key, key_buf, sizeof(key_buf));
        s8 key = s8_from_parts((const u8 *)key_buf, (isize)klen);
        s8 val = s8_from_parts((const u8 *)(line + vb), (isize)(ve - vb));
        apply_ini_kv(path, lineno, section, key, val, options, hue_rules, hue_count, diag, diag_cap);
    }

    os_mem_free(text);
    return 1;
}

int config_ini_load_all(const char *project_root,
                        ProjectOptions *options,
                        ProjectHueRule *hue_rules, int *hue_rule_count,
                        char *out_path, usize out_path_cap,
                        char *out_diag, usize out_diag_cap) {
    config_options_defaults(options);
    if (out_diag && out_diag_cap > 0) out_diag[0] = '\0';

    char user_path[PATH_MAX];
    int have_user = config_ini_user_path(user_path, 0);
    if (out_path && out_path_cap > 0) {
        s8_copy_z(have_user ? s8_from_cstr(user_path) : s8_lit(""), out_path, out_path_cap);
    }

    int loaded_any = 0;
    if (have_user) {
        if (load_single_ini(user_path, options, hue_rules, hue_rule_count, out_diag, out_diag_cap)) {
            loaded_any = 1;
        }
    }
    if (project_root && project_root[0]) {
        char local_path[PATH_MAX];
        StrBuf lsb = sb_from_buf(local_path, sizeof(local_path));
        sb_cstr(&lsb, project_root);
        sb_cstr(&lsb, "/.managerc.ini");
        if (lsb.len + 1 < lsb.cap) {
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

    s8 target_sec = s8_from_cstr(section);
    s8 target_key = s8_from_cstr(key);
    s8 target_val = s8_from_cstr(value);

    Scratch sc = scratch_begin(NULL, 0);
    usize len = 0;
    char *file_text = (char *)os_file_read_alloc(file_path, CONFIG_INI_MAX_BYTES, &len);
    const char *text = file_text;
    if (!text) {
        len = (usize)(sizeof(MANAGERC_INI_TEMPLATE) - 1);
        text = MANAGERC_INI_TEMPLATE;
    }

    s8 cur_sec = s8_lit("");
    int found_section = 0;
    usize section_insert_pos = len;

    int found_active = 0;
    usize active_val_beg = 0, active_val_end = 0;

    int found_commented = 0;
    usize comm_line_beg = 0, comm_val_end = 0;

    usize pos = 0;
    while (pos < len) {
        usize line_start = pos;
        while (pos < len && text[pos] != '\n') pos++;
        usize line_end = pos;
        usize next_pos = (pos < len && text[pos] == '\n') ? pos + 1 : pos;
        usize content_end = (line_end > line_start && text[line_end - 1] == '\r') ? line_end - 1 : line_end;

        const char *line = text + line_start;
        usize l = content_end - line_start;
        usize p = 0;
        while (p < l && (line[p] == ' ' || line[p] == '\t')) p++;

        if (p < l && line[p] == '[') {
            usize close = p + 1;
            while (close < l && line[close] != ']') close++;
            if (close < l && close > p + 1) {
                cur_sec = s8_trim(s8_from_parts((const u8 *)(line + p + 1), (isize)(close - (p + 1))));
                if (s8_eq_nocase(cur_sec, target_sec)) {
                    found_section = 1;
                    section_insert_pos = next_pos;
                }
            }
            pos = next_pos;
            continue;
        }

        if (s8_eq_nocase(cur_sec, target_sec)) {
            if (p < l && line[p] != '#' && line[p] != ';') {
                section_insert_pos = next_pos;
                usize eq = p;
                while (eq < l && line[eq] != '=') eq++;
                if (eq < l) {
                    s8 k = s8_trim(s8_from_parts((const u8 *)(line + p), (isize)(eq - p)));
                    if (s8_eq_nocase(k, target_key)) {
                        usize vb = eq + 1;
                        while (vb < l && (line[vb] == ' ' || line[vb] == '\t')) vb++;
                        usize ve = value_span_end(line, vb, l);
                        found_active = 1;
                        active_val_beg = line_start + vb;
                        active_val_end = line_start + ve;
                    }
                }
            } else if (p < l && line[p] == '#' && !found_active && !found_commented) {
                /* Check for commented template key: "# key = default" */
                usize cp = p + 1;
                while (cp < l && (line[cp] == ' ' || line[cp] == '\t')) cp++;
                usize eq = cp;
                while (eq < l && line[eq] != '=') eq++;
                if (eq < l) {
                    s8 k = s8_trim(s8_from_parts((const u8 *)(line + cp), (isize)(eq - cp)));
                    if (s8_eq_nocase(k, target_key)) {
                        usize vb = eq + 1;
                        while (vb < l && (line[vb] == ' ' || line[vb] == '\t')) vb++;
                        usize ve = value_span_end(line, vb, l);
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

    usize out_cap = len + (usize)target_sec.len + (usize)target_key.len + (usize)target_val.len + 64;
    char *out = scratch_push_array(sc.arena, char, out_cap);
    if (!out) {
        os_mem_free(file_text);
        scratch_end(sc);
        return 0;
    }
    StrBuf ob = sb_from_buf(out, out_cap);

    if (found_active) {
        sb_s8(&ob, s8_from_parts((const u8 *)text, (isize)active_val_beg));
        sb_s8(&ob, target_val);
        sb_s8(&ob, s8_from_parts((const u8 *)(text + active_val_end), (isize)(len - active_val_end)));
    } else if (found_commented) {
        sb_s8(&ob, s8_from_parts((const u8 *)text, (isize)comm_line_beg));
        sb_s8(&ob, target_key);
        sb_cstr(&ob, " = ");
        sb_s8(&ob, target_val);
        sb_s8(&ob, s8_from_parts((const u8 *)(text + comm_val_end), (isize)(len - comm_val_end)));
    } else if (found_section) {
        sb_s8(&ob, s8_from_parts((const u8 *)text, (isize)section_insert_pos));
        if (ob.len > 0 && out[ob.len - 1] != '\n') sb_char(&ob, '\n');
        sb_s8(&ob, target_key);
        sb_cstr(&ob, " = ");
        sb_s8(&ob, target_val);
        sb_char(&ob, '\n');
        sb_s8(&ob, s8_from_parts((const u8 *)(text + section_insert_pos), (isize)(len - section_insert_pos)));
    } else {
        sb_s8(&ob, s8_from_parts((const u8 *)text, (isize)len));
        if (ob.len > 0 && out[ob.len - 1] != '\n') sb_char(&ob, '\n');
        sb_cstr(&ob, "\n[");
        sb_s8(&ob, target_sec);
        sb_cstr(&ob, "]\n");
        sb_s8(&ob, target_key);
        sb_cstr(&ob, " = ");
        sb_s8(&ob, target_val);
        sb_char(&ob, '\n');
    }

    os_mem_free(file_text);
    int ok = os_file_write_atomic(file_path, out, (usize)ob.len);
    scratch_end(sc);
    return ok;
}

int config_ini_reset_file(const char *file_path) {
    if (!file_path || !file_path[0]) return 0;
    return os_file_write_atomic(file_path, MANAGERC_INI_TEMPLATE, sizeof(MANAGERC_INI_TEMPLATE) - 1);
}
