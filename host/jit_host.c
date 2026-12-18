#include "host_internal.h"
#include "os.h"
#include "marshal.h"
#include "modules.h"
#ifdef USE_LIBTCC_JIT
#include "plugins.h"
#endif
#include "treemap.h"

/* Weak defaults so apps without native host extensions link with zero extra files */
__attribute__((weak)) void platform_init_app_extensions(void) {}
__attribute__((weak)) void platform_shutdown_app_extensions(void) {}

void jit_settings_restore(const AppSettingsSnapshot *settings) {
    g_rt.committed_settings = *settings;
    g_rt.committed_settings.title[255] = 0;
    MemoryCopy(g_rt.app_title, g_rt.committed_settings.title, sizeof(g_rt.app_title));
    g_rt.app.window.title = g_rt.app_title;
    g_rt.app.window.size = settings->window_size;
    g_rt.app.window.event_driven = settings->event_driven;
    g_rt.app.text.size = settings->font_size;
}

void jit_settings_commit(void) {
    AppSettingsSnapshot settings = {0};
    cstr_fmt(settings.title, sizeof(settings.title), "%s", g_rt.app.window.title ? g_rt.app.window.title : "FastC");
    settings.window_size = g_rt.app.window.size;
    settings.event_driven = g_rt.app.window.event_driven ? 1 : 0;
    settings.font_size = g_rt.app.text.size;
    jit_settings_restore(&settings);
}

/* ---- Timing & Status ---- */
double platform_now_sec(void) {
    return (double)os_now_ns() * 1e-9;
}

u64 platform_now_ns(void) {
    return os_now_ns();
}

void platform_emit_status(const char *line) {
    /* Guest stdout is inherited by the Host (JSON-RPC pipe in direct mode);
       Guests always report status on stderr. */
    usize n = cstr_len(line);
    if (g_rt.mcp_stdio_on || g_rt.is_guest) {
        os_stderr_write(line, n);
        os_stderr_write("\n", 1);
    } else {
        os_stdout_write(line, n);
        os_stdout_write("\n", 1);
    }
    if (g_rt.status_fd >= 0) {
        os_file_write_handle(g_rt.status_fd, line, n);
        os_file_write_handle(g_rt.status_fd, "\n", 1);
    }
}

/* ---- HostAPI Services (Math, RNG, Scoped Persistence, Extensions) ---- */
static float host_math_powf(float x, float y) { return powf(x, y); }
static float host_math_cbrtf(float x)         { return cbrtf(x); }
static float host_math_expf(float x)          { return expf(x); }

static u64 host_rng_seed(void) {
    return os_random_u64();
}

static int sanitize_save_name(const char *name) {
    if (!name || !name[0]) return 0;
    for (const char *p = name; *p; p++) {
        char c = *p;
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return 0;
    }
    if ((char *)cstr_find(name, "..") != NULL) return 0;
    return 1;
}

static i32 host_save_file(const char *name, const void *data, u64 size) {
    if (!sanitize_save_name(name) || (!data && size > 0)) return 0;
    char dir[384], path[512];
    cstr_fmt(dir, sizeof(dir), "%s/.save", g_rt.app_dir);
    os_dir_ensure(dir);
    cstr_fmt(path, sizeof(path), "%s/%s", dir, name);
    return os_file_write_all(path, data, (usize)size) ? 1 : 0;
}

static i32 host_load_file(const char *name, void *buf, u64 cap, u64 *out_size) {
    if (out_size) *out_size = 0;
    if (!sanitize_save_name(name) || !buf || cap == 0) return 0;
    char path[512];
    cstr_fmt(path, sizeof(path), "%s/.save/%s", g_rt.app_dir, name);
    usize got = 0;
    if (!os_file_read_prefix(path, buf, (usize)cap, &got, NULL)) return 0;
    if (out_size) *out_size = (u64)got;
    return 1;
}

/* ---- VM Guard Pages & Extension Registry ---- */
void *platform_vm_alloc_guarded(usize payload_bytes, usize *out_aligned, usize *out_total) {
    return os_vm_alloc_guarded(payload_bytes, out_aligned, out_total);
}

void platform_vm_protect(void *ptr, usize aligned_bytes, int writable) {
    if (!ptr || aligned_bytes == 0) return;
    os_vm_protect(ptr, aligned_bytes, writable ? OS_VM_PROT_RW : OS_VM_PROT_READ);
}

void platform_vm_free_guarded(void *ptr, usize total_bytes) {
    if (ptr && total_bytes > 0) os_vm_release(ptr, total_bytes);
}

void platform_register_extension(const char *name, void *ext_vtable, usize vtable_size,
                                 void *extra_region, usize extra_size) {
    if (!name || g_rt.extension_count >= 16) return;
    HostExtension *e = &g_rt.extensions[g_rt.extension_count++];
    e->name         = name;
    e->vtable       = ext_vtable;
    e->vtable_size  = vtable_size;
    e->extra_region = extra_region;
    e->extra_size   = extra_size;
}

static void *host_get_extension(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < g_rt.extension_count; i++) {
        if (cstr_eq(g_rt.extensions[i].name, name)) return g_rt.extensions[i].vtable;
    }
    return NULL;
}

void jit_host_init_arenas(void) {
    g_rt.frame_arenas[0] = (u8 *)os_vm_alloc_guarded(FRAME_ARENA_SIZE, &g_rt.frame_arena_al, &g_rt.frame_arena_tot);
    g_rt.frame_arenas[1] = (u8 *)os_vm_alloc_guarded(FRAME_ARENA_SIZE, &g_rt.frame_arena_al, &g_rt.frame_arena_tot);
    if (g_rt.frame_arenas[1]) os_vm_protect(g_rt.frame_arenas[1], g_rt.frame_arena_al, OS_VM_PROT_NONE);
    g_rt.frame_arena_idx = 0;
    g_rt.frame_arena = arena_from_buffer(g_rt.frame_arenas[0], FRAME_ARENA_SIZE);
}

void jit_host_shutdown_arenas(void) {
    if (g_rt.frame_arenas[0]) os_vm_release(g_rt.frame_arenas[0], g_rt.frame_arena_tot);
    if (g_rt.frame_arenas[1]) os_vm_release(g_rt.frame_arenas[1], g_rt.frame_arena_tot);
    g_rt.frame_arenas[0] = g_rt.frame_arenas[1] = NULL;
}

void jit_host_swap_arena(void) {
    int prev_idx = g_rt.frame_arena_idx;
    g_rt.frame_arena_idx ^= 1;
    os_vm_protect(g_rt.frame_arenas[g_rt.frame_arena_idx], g_rt.frame_arena_al, OS_VM_PROT_RW);
    os_vm_protect(g_rt.frame_arenas[prev_idx],             g_rt.frame_arena_al, OS_VM_PROT_NONE);
    g_rt.frame_arena = arena_from_buffer(g_rt.frame_arenas[g_rt.frame_arena_idx], FRAME_ARENA_SIZE);
}

void jit_host_init_host_api(void) {
    MemoryZero(&g_rt.host_api, sizeof(g_rt.host_api));
    g_rt.host_api.api_version    = PLATFORM_PLUGIN_API_VERSION;
    g_rt.host_api.struct_size    = (u32)sizeof(HostAPI);
    g_rt.host_api.measure_text   = backend_measure_text;
    g_rt.host_api.set_clipboard  = backend_set_clipboard;
    g_rt.host_api.math_powf      = host_math_powf;
    g_rt.host_api.math_cbrtf     = host_math_cbrtf;
    g_rt.host_api.math_expf      = host_math_expf;
    g_rt.host_api.get_extension  = host_get_extension;
    g_rt.host_api.upload_texture = backend_upload_texture;
    g_rt.host_api.rng_seed       = host_rng_seed;
    g_rt.host_api.save_file      = host_save_file;
    g_rt.host_api.load_file      = host_load_file;
    g_rt.host_api.audio_push     = host_audio_push;
    g_rt.host_api.audio_tone     = host_audio_tone;
    g_rt.host_api.audio_stats    = host_audio_stats;
#ifdef USE_LIBTCC_JIT
    g_rt.host_api.plugin_count   = plugins_api_count;
    g_rt.host_api.plugin_state_copy = plugins_api_state_copy;
    g_rt.host_api.plugin_send    = plugins_api_send;
    g_rt.host_api.plugin_publish = plugins_api_publish;
    g_rt.host_api.plugin_poll_outbox = plugins_api_poll_outbox;
    g_rt.host_api.plugin_info    = plugins_api_info;
    g_rt.host_api.plugin_draw_pane = plugins_api_draw_pane;
    g_rt.host_api.plugin_query   = plugins_api_query;
#endif
    audio_init();
}

/* ---- Source Snippet & Compile-Error Diagnostics ---- */

void jit_load_source_snippet(CrashOverlay *ov, const char *file, int target_line) {
    ov->src_file[0] = '\0';
    ov->src_line = 0;
    ov->snippet_count = 0;
    if (!file || !file[0] || target_line <= 0) return;

    char resolved[512];
    const char *open_path = file;
    usize file_len = 0;
    u8 *buf = os_file_read_alloc(open_path, 4 * 1024 * 1024, &file_len);
    if (!buf && file[0] != '/' && g_rt.app_dir[0]) {
        cstr_fmt(resolved, sizeof(resolved), "%s/%s", g_rt.app_dir, file);
        buf = os_file_read_alloc(resolved, 4 * 1024 * 1024, &file_len);
        if (buf) open_path = resolved;
    }
    cstr_fmt(ov->src_file, sizeof(ov->src_file), "%s", open_path);
    ov->src_line = target_line;
    if (!buf) return;
    int start_ln = target_line > 2 ? target_line - 2 : 1;
    int end_ln   = target_line + 2;
    s8 rem = s8_from_parts(buf, (isize)file_len);
    int cur = 0;
    while (rem.len > 0) {
        s8_cut_result ln = s8_cut(rem, '\n');
        rem = ln.tail;
        cur++;
        if (cur >= start_ln && cur <= end_ln && ov->snippet_count < MAX_SNIPPET_LINES) {
            s8 line_s = ln.head;
            while (line_s.len > 0 && (line_s.data[line_s.len - 1] == '\r' || line_s.data[line_s.len - 1] == '\n'))
                line_s.len--;
            char clean[256];
            usize w = 0;
            for (isize i = 0; i < line_s.len && w + 1 < sizeof(clean); i++) {
                if (line_s.data[i] == '\t') {
                    for (int t = 0; t < 4 && w + 1 < sizeof(clean); t++) clean[w++] = ' ';
                } else {
                    clean[w++] = (char)line_s.data[i];
                }
            }
            clean[w] = '\0';
            cstr_fmt(ov->snippet[ov->snippet_count], sizeof(ov->snippet[0]), "%s", clean);
            ov->snippet_line_no[ov->snippet_count] = cur;
            ov->snippet_count++;
        }
        if (cur > end_ln) break;
    }
    os_mem_free(buf);
}

void jit_populate_compile_error(int failed_gen, int kept_gen, const char *err_text) {
    CrashOverlay *ov = &g_rt.overlay;
    MemoryZero(ov, sizeof(*ov));
    ov->active = 1;
    ov->is_runtime_crash = 0;
    ov->failed_gen = failed_gen;
    ov->kept_gen = kept_gen;
    cstr_fmt(ov->kind, sizeof(ov->kind), "compile");
    cstr_fmt(ov->title, sizeof(ov->title), "COMPILE DIAGNOSTIC   (gen %d  ->  kept gen %d)", failed_gen, kept_gen);

    const char *p = err_text ? err_text : "Unknown compile error";
    char first_file[256] = "";
    int first_line = 0;
    while (*p && ov->bt_count < MAX_BT_FRAMES) {
        const char *nl = (char *)cstr_find_char(p, '\n');
        usize n = nl ? (usize)(nl - p) : (usize)cstr_len(p);
        if (n > 0) {
            if (n >= sizeof(ov->bt_lines[0])) n = sizeof(ov->bt_lines[0]) - 1;
            MemoryCopy(ov->bt_lines[ov->bt_count], p, n);
            ov->bt_lines[ov->bt_count][n] = '\0';
            if (first_line == 0) {
                const char *c1 = (char *)cstr_find_char(ov->bt_lines[ov->bt_count], ':');
                if (c1 && c1 > ov->bt_lines[ov->bt_count]) {
                    int ln = (int)cstr_parse_i64_prefix(c1 + 1, NULL);
                    if (ln > 0 && (char *)cstr_find(ov->bt_lines[ov->bt_count], "error:")) {
                        usize fn = (usize)(c1 - ov->bt_lines[ov->bt_count]);
                        if (fn >= sizeof(first_file)) fn = sizeof(first_file) - 1;
                        MemoryCopy(first_file, ov->bt_lines[ov->bt_count], fn);
                        first_file[fn] = '\0';
                        first_line = ln;
                        cstr_fmt(ov->summary, sizeof(ov->summary), "%s", ov->bt_lines[ov->bt_count]);
                    }
                }
            }
            ov->bt_count++;
        }
        if (!nl) break;
        p = nl + 1;
    }
    if (!ov->summary[0] && ov->bt_count > 0) {
        cstr_fmt(ov->summary, sizeof(ov->summary), "%s", ov->bt_lines[0]);
    }
    if (first_line > 0) jit_load_source_snippet(ov, first_file, first_line);
}

static char *translate_wellons_schema_types(const char *src) {
    static const struct { const char *from; const char *to; } map[] = {
        {"i8", "int8"}, {"i16", "int16"}, {"i32", "int32"}, {"i64", "int64"},
        {"u8", "uint8"}, {"u16", "uint16"}, {"u32", "uint32"}, {"u64", "uint64"},
        {"f32", "float"}, {"f64", "double"}, {"b32", "int32"}, {"byte", "uint8"},
        {NULL, NULL}
    };
    usize len = (usize)cstr_len(src);
    char *out = (char *)os_mem_alloc(len * 2 + 16);
    if (!out) return NULL;
    usize op = 0;
    for (usize i = 0; i < len;) {
        unsigned char c = (unsigned char)src[i];
        int is_id_start = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        if (is_id_start) {
            usize j = i + 1;
            while (j < len) {
                unsigned char d = (unsigned char)src[j];
                if ((d >= 'a' && d <= 'z') || (d >= 'A' && d <= 'Z') || (d >= '0' && d <= '9') || d == '_') j++;
                else break;
            }
            usize tlen = j - i;
            const char *rep = NULL;
            for (int k = 0; map[k].from; k++) {
                if ((usize)cstr_len(map[k].from) == tlen && MemoryMatch(src + i, map[k].from, tlen)) {
                    rep = map[k].to;
                    break;
                }
            }
            if (rep) {
                usize rlen = (usize)cstr_len(rep);
                MemoryCopy(out + op, rep, rlen);
                op += rlen;
            } else {
                MemoryCopy(out + op, src + i, tlen);
                op += tlen;
            }
            i = j;
        } else {
            out[op++] = src[i++];
        }
    }
    out[op] = '\0';
    return out;
}

/* ---- Unravel / Marshal AppState Live Schema Migration ---- */
char *jit_read_schema_for_marshal(const char *path) {
    usize got = 0;
    char *b = (char *)os_file_read_alloc(path, 256 * 1024, &got);
    if (!b || got == 0) {
        os_mem_free(b);
        return NULL;
    }
    /* Strip C comments so marshal_parser_from_c_code() never hangs on inline struct comments */
    for (usize i = 0; i < got; i++) {
        if (b[i] == '/' && i + 1 < got && b[i + 1] == '*') {
            b[i] = ' ';
            b[i + 1] = ' ';
            i += 2;
            while (i < got) {
                if (b[i] == '*' && i + 1 < got && b[i + 1] == '/') {
                    b[i] = ' ';
                    b[i + 1] = ' ';
                    i++;
                    break;
                }
                if (b[i] != '\n') b[i] = ' ';
                i++;
            }
        } else if (b[i] == '/' && i + 1 < got && b[i + 1] == '/') {
            while (i < got && b[i] != '\n') {
                b[i] = ' ';
                i++;
            }
        }
    }
    char *s = (char *)cstr_find(b, "typedef struct");
    if (s) {
        s += 8;
        MemoryMove(b, s, (usize)cstr_len(s) + 1);
    }
    char *translated = translate_wellons_schema_types(b);
    if (translated) {
        os_mem_free(b);
        return translated;
    }
    return b;
}

/* ---- Reflection checks: Dependable-C / Marshal contract (compile-time) ----
 * Two layers, both cheap enough for the ~3ms reload budget:
 *  1. Schema-text rules on app_state.h (the raw file, pre-comment-strip):
 *     no pointers, no #define, no nested user structs, flat known types only.
 *  2. tcc size probe: compile a TU that includes plugin_api+app_state and
 *     returns sizeof(AppState); compare against Marshal's packed layout
 *     size. Mismatch (padding) means mem->mem migration would corrupt —
 *     reject before any JIT'd step runs. */
int schema_text_is_valid(const char *path, char *err, usize ecap) {
    OsStat st;
    if (!os_stat(path, &st) || !st.is_file) {
        cstr_fmt(err, ecap, "schema_unreadable: %s", path);
        return 0;
    }
    if (st.size == 0 || st.size > 65536) {
        cstr_fmt(err, ecap, "schema_size");
        return 0;
    }
    usize got = 0;
    char *b = (char *)os_file_read_alloc(path, 65536, &got);
    if (!b) {
        cstr_fmt(err, ecap, "schema_oom");
        return 0;
    }
    /* Comments stripped copy for the pointer scan (pointers in comments OK). */
    char *clean = os_strdup(b);
    if (clean) {
        for (usize i = 0; clean[i]; i++) {
            if (clean[i] == '/' && clean[i + 1] == '*') {
                clean[i] = ' ';
                clean[i + 1] = ' ';
                i += 2;
                while (clean[i]) {
                    if (clean[i] == '*' && clean[i + 1] == '/') {
                        clean[i] = ' ';
                        clean[i + 1] = ' ';
                        i++;
                        break;
                    }
                    if (clean[i] != '\n') clean[i] = ' ';
                    i++;
                }
            } else if (clean[i] == '/' && clean[i + 1] == '/') {
                while (clean[i] && clean[i] != '\n') clean[i++] = ' ';
            }
        }
    }
    const char *scan = clean ? clean : b;
    int ok = 1;
    /* #define inside the header makes sizes non-reproducible for Marshal. */
    if ((char *)cstr_find(scan, "#define") || (char *)cstr_find(scan, "#include")) {
        cstr_fmt(err, ecap, "schema_has_preprocessor (no #define/#include in app_state.h)");
        ok = 0;
    }
    /* A '*' outside comments means a pointer member. */
    if (ok) {
        if ((char *)cstr_find_char(scan, '*')) {
            cstr_fmt(err, ecap, "schema_has_pointer (AppState must be flat Dependable-C data)");
            ok = 0;
        }
    }
    /* Exactly one struct typedef; member types from the flat allowlist. */
    if (ok) {
        static const char *allowed[] = {
            "int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64",
            "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64",
            "f32", "f64", "b32", "byte",
            "float", "double", "int", "uint", "char", "short", "long", "unsigned", "signed",
            "bool", "boolean", "real32", "real64", "bound8", "bound16", "bound32", "bound64", NULL
        };
        char *body = (char *)cstr_find(scan, "typedef struct");
        if (!body) {
            cstr_fmt(err, ecap, "schema_no_typedef");
            ok = 0;
        }
        else {
            char *open = (char *)cstr_find_char(body, '{');
            char *close = open ? (char *)cstr_find_char(open, '}') : NULL;
            if (!open || !close) {
                cstr_fmt(err, ecap, "schema_unbalanced");
                ok = 0;
            }
            else {
                /* Nested struct/union/enum keywords inside the body are out. */
                char saved = *close;
                *close = '\0';
                const char *nested_kw[] = { "struct ", "union ", "enum ", NULL };
                for (int k = 0; nested_kw[k] && ok; k++) {
                    if ((char *)cstr_find(open, nested_kw[k])) {
                        cstr_fmt(err, ecap, "schema_nested_type (keyword: %s)", nested_kw[k]);
                        ok = 0;
                    }
                }
                /* Member type words must be allowlisted. */
                if (ok) {
                    s8 rem = s8_from_cstr(open + 1);
                    while (rem.len > 0 && ok) {
                        s8_cut_result stmt_cut = s8_cut(rem, ';');
                        rem = stmt_cut.tail;
                        s8 line_s = stmt_cut.head;
                        while (line_s.len > 0 && (ascii_is_space(line_s.data[0]) || line_s.data[0] == '{')) {
                            line_s.data++;
                            line_s.len--;
                        }
                        if (line_s.len == 0) continue;
                        s8 cur = line_s;
                        s8 word_s = s8_next_word(&cur);
                        if (word_s.len == 0) continue;
                        char word[64];
                        s8_copy_z(word_s, word, sizeof word);
                        if (cstr_eq(word, "{")) continue;
                        /* Same order as allowed[]. Marshal stores inline bytes - 1 in uint8. */
                        static const unsigned widths[] = {
                            1, 2, 4, 8, 1, 2, 4, 8,
                            1, 2, 4, 8, 1, 2, 4, 8,
                            4, 8, 4, 1,
                            4, 8, 4, 4, 1, 2, 8, 4, 4, 1, 1, 4, 8, 1, 2, 4, 8
                        };
                        int a = 0;
                        while (allowed[a] && !cstr_eq(word, allowed[a])) a++;
                        if (!allowed[a]) {
                            cstr_fmt(err, ecap, "schema_bad_type '%s' (Dependable-C flat types only)", word);
                            ok = 0;
                        } else if (s8_find(line_s, s8_lit("[")) >= 0) {
                            /* Expect: <type> <ident> [ <u64> ] (no commas, no trailing junk). */
                            s8 rest_arr = s8_trim(cur);
                            isize id_len = 0;
                            while (id_len < rest_arr.len &&
                                   (ascii_is_alnum(rest_arr.data[id_len]) || rest_arr.data[id_len] == '_')) {
                                id_len++;
                            }
                            char name[128] = "";
                            s8_copy_z(s8_slice(rest_arr, 0, id_len), name, sizeof name);
                            s8 after_id = s8_trim(s8_slice(rest_arr, id_len, rest_arr.len));
                            b32 arr_ok = 0;
                            u64 count = 0;
                            if (id_len > 0 && after_id.len > 0 && after_id.data[0] == '[' &&
                                s8_find(line_s, s8_lit(",")) < 0) {
                                s8_cut_result br = s8_cut(s8_slice(after_id, 1, after_id.len), ']');
                                if (br.ok && s8_trim(br.tail).len == 0) {
                                    i64 parsed = 0;
                                    if (s8_parse_i64(br.head, &parsed) && parsed > 0) {
                                        count = (u64)parsed;
                                        arr_ok = 1;
                                    }
                                }
                            }
                            if (!arr_ok) {
                                cstr_fmt(err, ecap, "schema_invalid_array (one fixed array per declaration)");
                                ok = 0;
                            } else if (count > 256 / widths[a]) {
                                cstr_fmt(err, ecap, "schema_field_too_large %s (Marshal limit 256 bytes, max %u elements)", name, 256 / widths[a]);
                                ok = 0;
                            }
                        }
                    }
                }
                *close = saved;
            }
        }
    }
    os_mem_free(clean);
    os_mem_free(b);
    return ok;
}

int jit_migrate_state_marshal(const char *old_schema, const void *old_state,
                              const char *new_schema, void *new_state, u64 new_size,
                              double *out_ms) {
    double t0 = platform_now_sec();
    MemoryZero(new_state, (usize)new_size);
    if (!old_schema || !new_schema || !old_state) return 0;

    MarshalHandleHeader *from = marshal_parser_from_c_code((char *)old_schema, 0, TRUE);
    MarshalHandleHeader *to   = marshal_parser_from_c_code((char *)new_schema, 0, TRUE);
    if (!from || !to) {
        if (from) marshal_handle_free(from);
        if (to)   marshal_handle_free(to);
        return 0;
    }

    int ok = 0;
    void *cache = marshal_transform_create(from, to, TRUE, TRUE);
    if (cache) {
        ok = marshal_transform(cache, from, to, (u8 *)old_state, (u8 *)new_state) ? 1 : 0;
        marshal_transform_destroy(cache);
    }
    marshal_handle_free(from);
    marshal_handle_free(to);
    if (out_ms) *out_ms = (platform_now_sec() - t0) * 1000.0;
    return ok;
}

static MarshalHandleHeader *marshal_transform_to_wire(const char *schema, const void *state) {
    if (!schema || !state) return NULL;
    MarshalHandleHeader *from = marshal_parser_from_c_code((char *)schema, 0, TRUE);
    MarshalHandleHeader *to   = from ? marshal_parser_from_c_code((char *)schema, 0, FALSE) : NULL;
    void *cache = (from && to) ? marshal_transform_create(from, to, TRUE, FALSE) : NULL;
    int ok = cache && marshal_transform(cache, from, to, (u8 *)state, NULL);
    if (cache) marshal_transform_destroy(cache);
    if (from) marshal_handle_free(from);
    if (!ok) {
        if (to) marshal_handle_free(to);
        return NULL;
    }
    return to;
}

usize jit_marshal_pack_into(const char *schema, const void *state, u8 *dst, usize cap) {
    if (!dst || cap == 0) return 0;
    MarshalHandleHeader *wire = marshal_transform_to_wire(schema, state);
    if (!wire) return 0;
    usize need = marshal_handle_write_buffer_size(wire);
    if (need > 0 && need <= cap) marshal_handle_write_buffer(wire, dst);
    else need = 0;
    marshal_handle_free(wire);
    return need;
}

int jit_marshal_pack_alloc(const char *schema, const void *state, usize max_bytes,
                           u8 **out_blob, usize *out_len) {
    if (out_blob) *out_blob = NULL;
    if (out_len) *out_len = 0;
    if (!out_blob || !out_len) return 0;
    MarshalHandleHeader *wire = marshal_transform_to_wire(schema, state);
    if (!wire) return 0;
    usize need = marshal_handle_write_buffer_size(wire);
    int ok = 0;
    if (need > 0 && (max_bytes == 0 || need <= max_bytes)) {
        u8 *buf = (u8 *)os_mem_alloc(need);
        if (buf) {
            marshal_handle_write_buffer(wire, buf);
            *out_blob = buf;
            *out_len = need;
            ok = 1;
        }
    }
    marshal_handle_free(wire);
    return ok;
}

int jit_marshal_unpack(const char *schema, const void *blob, usize blob_len,
                       void *out_state, int require_nonempty_struct) {
    if (!blob || blob_len == 0) return 0;
    MarshalHandleHeader mh;
    if (!marshal_handle_create_static(&mh, (u8 *)blob, blob_len, MARSHAL_VL_VERIFY)) return 0;
    if (require_nonempty_struct) {
        usize struct_off = 0, struct_bytes = 0;
        if (!marshal_struct_iterator(&mh, &struct_off, NULL, NULL, &struct_bytes, NULL, NULL, NULL) ||
            struct_bytes == 0) {
            return 0;
        }
    }
    if (!out_state) return 1;
    if (!schema) return -1;
    MarshalHandleHeader *to = marshal_parser_from_c_code((char *)schema, 0, TRUE);
    void *cache = to ? marshal_transform_create(&mh, to, FALSE, TRUE) : NULL;
    int ok = cache && marshal_transform(cache, &mh, to, NULL, (u8 *)out_state);
    if (cache) marshal_transform_destroy(cache);
    if (to) marshal_handle_free(to);
    return ok ? 1 : -1;
}

/* Publish the comms-readable status snapshot. Called by the frame loop;
   the MCP reader thread answers status/ping from these atomics even when
   the loop is wedged inside app_step. */
void host_publish_status_snapshot(void) {
    int phase = g_rt.guest_dead ? 2 : (g_rt.overlay.active ? 3 : 0);
    __atomic_store_n(&g_rt.snap_phase, phase, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt.snap_gen, g_rt.active_gen, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt.snap_overlay, g_rt.overlay.active, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt.snap_guest_alive,
                     host_supervisor_alive() ? 1 : 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt.snap_host_outdated, g_rt.host_outdated, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt.snap_frame, g_rt.history_total, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt.snap_committed_tick, g_rt.committed_tick, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt.snap_recovery_error_tick, g_rt.recovery_error_tick, __ATOMIC_RELAXED);
    for (usize i = 0; i < sizeof(g_rt.snap_recovery_error_stage); i++)
        __atomic_store_n(&g_rt.snap_recovery_error_stage[i], g_rt.recovery_error_stage[i], __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt.snap_phase_since_ns, platform_now_ns(), __ATOMIC_RELAXED);
}

/* ---- FrameInput Prefill (single snapshot path for live/step/replay) ---- */
static int input_mask_nonzero(const u32 mask[4]) {
    return (mask[0] | mask[1] | mask[2] | mask[3]) != 0;
}

static void input_clear_pending(void) {
    MemoryZero(g_rt.pending_keys_down, sizeof(g_rt.pending_keys_down));
    MemoryZero(g_rt.pending_keys_up, sizeof(g_rt.pending_keys_up));
    MemoryZero(g_rt.pending_keys_repeat, sizeof(g_rt.pending_keys_repeat));
    g_rt.pending_mouse_down = 0;
    g_rt.pending_mouse_up = 0;
    g_rt.pending_nav_back = 0;
    g_rt.pending_nav_forward = 0;
    g_rt.pending_font_inc = 0;
    g_rt.pending_font_dec = 0;
    g_rt.pending_font_reset = 0;
    g_rt.pending_resized = 0;
    g_rt.pending_wheel_x = 0.0f;
    g_rt.pending_wheel_y = 0.0f;
    MemoryZero(g_rt.pending_text, sizeof(g_rt.pending_text));
    g_rt.pending_text_len = 0;
}

void input_append_text(FrameInput *in, const char *txt, int tlen) {
    if (!in || !txt || tlen <= 0) return;
    u32 room = (u32)HOST_TEXT_INPUT_MAX - Min(in->text_len, (u32)HOST_TEXT_INPUT_MAX);
    u32 n = Min((u32)tlen, room);
    if (n == 0) return;
    MemoryCopy(in->text + in->text_len, txt, n);
    in->text_len += n;
    if (in->text_len < (u32)HOST_TEXT_INPUT_MAX) in->text[in->text_len] = '\0';
    in->has_events = 1;
}

void input_prefill_frame(FrameInput *in, float dt) {
    if (!in) return;
    FrameInput *prev = g_rt.has_prev_input ? &g_rt.prev_input : NULL;

    in->struct_size = (u32)sizeof(FrameInput);
    in->screen_w = g_rt.win_w;
    in->screen_h = g_rt.win_h;
    in->dt = dt;
    in->time_ns = platform_now_ns() - g_rt.start_time_ns;
    in->mouse_x = g_rt.mouse_pos.x;
    in->mouse_y = g_rt.mouse_pos.y;
    in->mouse_dx = prev ? (in->mouse_x - prev->mouse_x) : 0.0f;
    in->mouse_dy = prev ? (in->mouse_y - prev->mouse_y) : 0.0f;

    /* Merge queued ctl/backend-edge events, then consume them exactly once. */
    for (int i = 0; i < 4; i++) {
        in->keys_went_down[i] |= g_rt.pending_keys_down[i];
        in->keys_went_up[i] |= g_rt.pending_keys_up[i];
        in->keys_repeat[i] |= g_rt.pending_keys_repeat[i];
    }
    in->mouse_went_down |= g_rt.pending_mouse_down;
    in->mouse_went_up |= g_rt.pending_mouse_up;
    if (g_rt.pending_nav_back) in->nav_back = 1;
    if (g_rt.pending_nav_forward) in->nav_forward = 1;
    if (g_rt.pending_font_inc) in->font_inc = 1;
    if (g_rt.pending_font_dec) in->font_dec = 1;
    if (g_rt.pending_font_reset) in->font_reset = 1;
    if (g_rt.pending_resized) in->resized = 1;
    in->wheel_x += g_rt.pending_wheel_x;
    in->wheel_y += g_rt.pending_wheel_y;
    if (g_rt.pending_text_len > 0) {
        input_append_text(in, (const char *)g_rt.pending_text, (int)g_rt.pending_text_len);
    }
    input_clear_pending();

    MemoryCopy(in->keys_held, g_rt.held_keys, sizeof(in->keys_held));
    in->mouse_held = g_rt.held_mouse;
    in->modifiers = 0;
    if (platform_key_mask_get(in->keys_held, KEY_SHIFT)) in->modifiers |= MODIFIER_SHIFT;
    if (platform_key_mask_get(in->keys_held, KEY_CTRL))  in->modifiers |= MODIFIER_CTRL;
    if (platform_key_mask_get(in->keys_held, KEY_ALT))   in->modifiers |= MODIFIER_ALT;

    if (input_mask_nonzero(in->keys_went_down) || input_mask_nonzero(in->keys_went_up) ||
        input_mask_nonzero(in->keys_repeat) || in->mouse_went_down || in->mouse_went_up ||
        in->wheel_x != 0.0f || in->wheel_y != 0.0f || in->text_len > 0 ||
        in->nav_back || in->nav_forward || in->font_inc || in->font_dec || in->font_reset ||
        in->resized ||
        in->mouse_dx != 0.0f || in->mouse_dy != 0.0f) {
        in->has_events = 1;
    }
    if (g_rt.force_redraw) in->has_events = 1;
}

void input_commit_frame(const FrameInput *in) {
    if (!in) return;
    g_rt.prev_input = *in;
    g_rt.has_prev_input = 1;
}

char *input_schema_for_marshal(void) {
    return input_schema_render();
}

/* ---- Background Clang Static Checker ---- */
static OsAsyncWorker *g_bg_clang_worker = NULL;

static void bg_clang_worker(const void *raw_req, void *user_ctx) {
    (void)user_ctx;
    int gen = *(const int *)raw_req;
    char inc_app[512];
    cstr_fmt(inc_app, sizeof(inc_app), "-I%s", g_rt.app_dir);
    const char *argv[] = {
        "clang", "-fsyntax-only", "-Wall", "-Wextra", "-Wshadow", "-Wconversion", "-Werror=format",
        "-Ithird_party/unravel", "-Ithird_party/stb", "-Iinclude", inc_app, g_rt.app_c_path, NULL
    };
    u8 *out_buf = NULL;
    usize out_len = 0;
    i32 exit_code = 0;
    if (!os_exec_capture_merged(NULL, argv, NULL, 15000, 64 * 1024, &out_buf, &out_len, &exit_code)) {
        return;
    }
    int warns = 0, errs = 0;
    char sample[2048];
    StrBuf sb = sb_from_buf(sample, sizeof(sample));
    s8 rem = s8_from_parts(out_buf, (isize)out_len);
    while (rem.len > 0) {
        s8_cut_result ln = s8_cut(rem, '\n');
        rem = ln.tail;
        b32 is_warn = s8_find(ln.head, s8_lit("warning:")) >= 0;
        b32 is_err  = s8_find(ln.head, s8_lit("error:")) >= 0;
        if (is_warn) warns++;
        if (is_err)  errs++;
        if ((is_warn || is_err) && sb.len + 2 < sb.cap) {
            sb_s8(&sb, ln.head);
            sb_char(&sb, '\n');
        }
    }
    os_mem_free(out_buf);

    if (g_rt.clang_mu) os_mutex_lock(g_rt.clang_mu);
    if (gen >= g_rt.clang_gen) {
        g_rt.clang_gen   = gen;
        g_rt.clang_warns = warns;
        g_rt.clang_errs  = errs;
        g_rt.clang_done  = 1;
        cstr_fmt(g_rt.clang_sample, sizeof(g_rt.clang_sample), "%s", sample);
        g_rt.clang_dirty_redraw = 1;
    }
    if (g_rt.clang_mu) os_mutex_unlock(g_rt.clang_mu);

    char msg[128];
    cstr_fmt(msg, sizeof(msg), "STATIC_CHECK gen=%d warnings=%d errors=%d", gen, warns, errs);
    platform_emit_status(msg);
    if (sample[0] && g_rt.status_fd >= 0) {
        os_file_write_handle(g_rt.status_fd, sample, cstr_len(sample));
    }
}

void jit_start_bg_clang(int gen) {
    if (g_rt.is_guest) return;
    if (g_rt.clang_mu) os_mutex_lock(g_rt.clang_mu);
    g_rt.clang_gen  = gen;
    g_rt.clang_done = 0;
    if (g_rt.clang_mu) os_mutex_unlock(g_rt.clang_mu);
    if (!g_bg_clang_worker) {
        g_bg_clang_worker = os_worker_create("bg_clang", sizeof(int), bg_clang_worker, NULL);
    }
    if (g_bg_clang_worker) {
        os_worker_submit(g_bg_clang_worker, &gen);
    }
}

static void jit_stop_bg_clang(void) {
    if (g_bg_clang_worker) {
        os_worker_destroy(g_bg_clang_worker);
        g_bg_clang_worker = NULL;
    }
}

/* ---- Guest Module Activation & Direct App Entry ---- */
#ifdef USE_LIBTCC_JIT
typedef void (*TccBoundNewRegionFn)(void *p, usize size);

static int g_next_gen = 0;
static void *guest_module;
static int guest_module_fd = -1;
static TccBoundNewRegionFn guest_bound_reg;

/* UIStorage is opaque: the UI implementation registers its own allocation. */
extern void fastc_register_bounds(App *app, void (*reg)(void *, usize));

static void register_jit_bounds_state(TccBoundNewRegionFn reg, void *app_state, u64 app_state_sz,
                                      DrawStream *ds, const HostAPI *host_api, Arena *frame_arena) {
    if (!g_rt.use_bounds || !reg) return;
    if (app_state && app_state_sz > 0) reg(app_state, (usize)app_state_sz);
    for (int i = 0; i < g_rt.extension_count; i++) {
        if (g_rt.extensions[i].vtable && g_rt.extensions[i].vtable_size > 0)
            reg(g_rt.extensions[i].vtable, (usize)g_rt.extensions[i].vtable_size);
        if (g_rt.extensions[i].extra_region && g_rt.extensions[i].extra_size > 0)
            reg(g_rt.extensions[i].extra_region, (usize)g_rt.extensions[i].extra_size);
    }
    fastc_register_bounds(&g_rt.app, reg);
    reg(&g_rt.app, sizeof(g_rt.app));
    reg(g_rt.app_title, sizeof(g_rt.app_title));
    if (ds)       reg(ds, sizeof(DrawStream));
    if (host_api) reg((void *)host_api, sizeof(HostAPI));
    if (host_api && host_api->project) {
        reg((void *)host_api->project, sizeof(ProjectAPI));
        if (host_api->project->view) reg((void *)host_api->project->view, sizeof(ProjectView));
    }
    if (host_api && host_api->recorder) {
        reg((void *)host_api->recorder, sizeof(RecorderAPI));
        if (host_api->recorder->status) reg((void *)host_api->recorder->status, sizeof(RecorderStatus));
    }
    if (frame_arena)          reg(frame_arena, sizeof(Arena));
    if (g_rt.frame_arenas[0]) reg(g_rt.frame_arenas[0], FRAME_ARENA_SIZE);
    if (g_rt.frame_arenas[1]) reg(g_rt.frame_arenas[1], FRAME_ARENA_SIZE);
}

void jit_register_bounds(void *state, u64 sz, DrawStream *ds, const HostAPI *host, Arena *arena) {
    register_jit_bounds_state(guest_bound_reg, state, sz, ds, host, arena);
}

static void jit_guest_init(void *state, DrawStream *ds, const HostAPI *host) {
    draw_stream_reset(ds);
    fastc_init(&g_rt.app, ds, host);
    undo_bind(&g_rt.app, state, g_rt.app_state_sz);
    jit_register_bounds(state, g_rt.app_state_sz, ds, host, &g_rt.frame_arena);
    if (g_rt.procs.setup) g_rt.procs.setup(&g_rt.app, state);
    jit_settings_commit();
}

void jit_guest_reloaded(void) {
    if (!g_rt.app.ui) fastc_init(&g_rt.app, &g_rt.draw_stream, &g_rt.host_api);
    draw_stream_reset(&g_rt.draw_stream);
    fastc_reset_ui(&g_rt.app);
    undo_bind(&g_rt.app, g_rt.app_state, g_rt.app_state_sz);
    jit_register_bounds(g_rt.app_state, g_rt.app_state_sz, &g_rt.draw_stream, &g_rt.host_api, &g_rt.frame_arena);
}

FrameOutput jit_guest_step(const FrameInput *in, int *out_crashed) {
    FrameOutput out;
    MemoryZero(&out, sizeof(out));
    if (out_crashed) *out_crashed = 0;
    if (!guest_module || !g_rt.procs.draw || !in) {
        if (out_crashed) *out_crashed = 1;
        return out;
    }
    jit_host_swap_arena();
    FrameInput copy = *in;
    fastc_begin(&g_rt.app, &copy, &g_rt.frame_arena);
    g_rt.procs.draw(&g_rt.app, g_rt.app_state);
    out = fastc_end(&g_rt.app);
    jit_settings_commit();
    out.window_title = g_rt.app_title;
    return out;
}

void jit_guest_shutdown(void) {
    fastc_shutdown(&g_rt.app);
}

static void release_module(void *handle, int fd) {
    if (handle) os_lib_close(handle);
    if (fd >= 0) os_file_close_handle(fd);
}

void jit_close_module(void) {
    if (!guest_module) return;
    g_rt.procs = (PluginProcs){0};
    g_rt.guest_mod_load = g_rt.guest_mod_lo = g_rt.guest_mod_hi = 0;
    guest_bound_reg = NULL;
    release_module(guest_module, guest_module_fd);
    guest_module = NULL;
    guest_module_fd = -1;
}

int jit_activate_module(int fd, const char *schema, int initial, char *err, usize cap) {
    void *handle = NULL, *state = NULL;
    char *copy = NULL;
    if (!err) cap = 0;
    if (cap) err[0] = 0;
    if (!g_rt.is_guest || !!initial != !guest_module || !schema || !*schema) {
        cstr_fmt(err, cap, "invalid module activation or missing schema");
        goto fail;
    }
    handle = module_open(fd, err, cap);
    if (!handle) goto fail;
    const ModuleDescriptor *desc = (const ModuleDescriptor *)os_lib_sym(handle, "fastc_descriptor");
    if (!desc || desc->abi != FASTC_MODULE_ABI || desc->descriptor_size != sizeof(*desc) ||
        desc->app_size != sizeof(App) || !desc->state_size || desc->bounds > 1) {
        cstr_fmt(err, cap, "invalid fastc_descriptor or incompatible module ABI");
        goto fail;
    }
    PluginProcs next = {
        .setup     = (void (*)(App *, void *))os_lib_sym(handle, "setup"),
        .on_reload = (void (*)(App *, void *))os_lib_sym(handle, "on_reload"),
        .draw      = (void (*)(App *, void *))os_lib_sym(handle, "draw"),
    };
    TccBoundNewRegionFn reg = desc->bounds ? (TccBoundNewRegionFn)os_lib_sym(handle, "__bound_new_region") : NULL;
    if (!next.draw || (desc->bounds && !reg)) {
        cstr_fmt(err, cap, "module missing %s", !next.draw ? "draw" : "__bound_new_region");
        goto fail;
    }

    copy = os_strdup(schema);
    MarshalHandleHeader *layout = copy ? marshal_parser_from_c_code(copy, 0, TRUE) : NULL;
    usize offset = 0, bytes = 0;
    if (layout) {
        marshal_struct_iterator(layout, &offset, NULL, NULL, &bytes, NULL, NULL, NULL);
        marshal_handle_free(layout);
    }
    if (bytes != desc->state_size) {
        cstr_fmt(err, cap, "AppState schema mismatch: Marshal=%zu module=%u", bytes, desc->state_size);
        goto fail;
    }
    state = os_mem_calloc(1, bytes);
    if (!state) {
        cstr_fmt(err, cap, "AppState allocation failed");
        goto fail;
    }
    if (!initial) {
        if (bytes == g_rt.app_state_sz && cstr_eq(copy, g_rt.state_schema))
            MemoryCopy(state, g_rt.app_state, bytes);
        else if (!jit_migrate_state_marshal(g_rt.state_schema, g_rt.app_state, copy, state, bytes, NULL)) {
            cstr_fmt(err, cap, "AppState migration failed");
            goto fail;
        }
    }

    /* Only publish after all fallible work. Guest callback faults are fatal. */
    void *old_handle = guest_module, *old_state = g_rt.app_state;
    int old_fd = guest_module_fd;
    char *old_schema = g_rt.state_schema;
    guest_module = handle;
    guest_module_fd = fd;
    guest_bound_reg = reg;
    module_bounds(handle, &g_rt.guest_mod_load, &g_rt.guest_mod_lo, &g_rt.guest_mod_hi);
    cstr_fmt(g_rt.plugin_name, sizeof(g_rt.plugin_name), "%.*s", (int)sizeof(g_rt.plugin_name) - 1, desc->name);
    g_rt.plugin_caps = desc->capabilities |
                       (next.setup ? MODULE_CAP_SETUP : 0u) |
                       (next.on_reload ? MODULE_CAP_ON_RELOAD : 0u);
    g_rt.use_bounds = desc->bounds;
    g_rt.procs = next;
    g_rt.active_gen = ++g_next_gen;
    g_rt.app_state = state;
    g_rt.app_state_sz = bytes;
    g_rt.state_schema = copy;
    if (initial) {
        jit_guest_init(state, &g_rt.draw_stream, &g_rt.host_api);
    } else {
        UIStateSnapshot saved_ui;
        fastc_ui_state_save(&g_rt.app, &saved_ui);
        jit_guest_reloaded();
        fastc_ui_state_restore(&g_rt.app, &saved_ui);
        if (next.on_reload) {
            next.on_reload(&g_rt.app, state);
            jit_settings_commit();
        }
    }
    release_module(old_handle, old_fd);
    os_mem_free(old_state);
    os_mem_free(old_schema);
    return 1;

fail:
    os_mem_free(copy);
    os_mem_free(state);
    release_module(handle, fd);
    return 0;
}

void jit_shutdown_all(void) {
    jit_stop_bg_clang();
}
#else
void jit_register_bounds(void *state, u64 sz, DrawStream *ds, const HostAPI *host, Arena *arena) {
    (void)state;
    (void)sz;
    (void)ds;
    (void)host;
    (void)arena;
}
void jit_guest_reloaded(void) {}
FrameOutput jit_guest_step(const FrameInput *in, int *out_crashed) {
    (void)in;
    if (out_crashed) *out_crashed = 1;
    FrameOutput out;
    MemoryZero(&out, sizeof(out));
    return out;
}
void jit_guest_shutdown(void) { fastc_shutdown(&g_rt.app); }
void jit_shutdown_all(void) { jit_stop_bg_clang(); }
#endif /* USE_LIBTCC_JIT */
