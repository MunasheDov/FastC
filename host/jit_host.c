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

/* ---- Crash / Compile-Error Diagnostics ---- */
typedef struct {
    void *pc;
    char  file[256];
    int   line;
    char  func[128];
    char  msg[128];
} BtFrame;

static jmp_buf g_tcc_jmp;
static BtFrame g_bt_frames[MAX_BT_FRAMES];
static int     g_bt_count = 0;
static char    g_bt_msg[128];
/* JIT compile diagnostics (declared early: reflection probe reuses them). */
static char    g_jit_err_buf[4096];
static usize  g_jit_err_len = 0;
#ifdef USE_LIBTCC_JIT
static void tcc_err_cb(void *opaque, const char *msg);
#endif

/* Guest crash-report backtrace snapshot (host/guest.c CrashReport). */
int guest_bt_snapshot(char out[][128], int max) {
    int n = 0;
    for (int i = 0; i < g_bt_count && i < MAX_BT_FRAMES && n < max; i++) {
        BtFrame *fr = &g_bt_frames[i];
        if (fr->file[0] && fr->line > 0)
            cstr_fmt(out[n], 128, "#%d %.64s() at %.120s:%d", i, fr->func[0] ? fr->func : "?", fr->file, fr->line);
        else
            cstr_fmt(out[n], 128, "#%d %.100s (%p)", i, fr->func[0] ? fr->func : "jit_frame", fr->pc);
        n++;
    }
    return n;
}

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

void jit_record_and_emit_crash(int failed_gen, int rolled_back_gen) {
    CrashOverlay *ov = &g_rt.overlay;
    MemoryZero(ov, sizeof(*ov));
    ov->active = 1;
    ov->is_runtime_crash = 1;
    ov->failed_gen = failed_gen;
    ov->kept_gen = rolled_back_gen;
    ov->tick = g_rt.history_total;
    cstr_fmt(ov->title, sizeof(ov->title), "CAUGHT TRAP   (gen %d  ->  rolled back to gen %d)", failed_gen, rolled_back_gen);

    const char *fault_msg = g_bt_msg[0] ? g_bt_msg : "Runtime exception";
    if (fault_msg[0] == '^') {
        const char *end = (char *)cstr_find_char(fault_msg + 1, '^');
        if (end && end[1]) fault_msg = end + 1;
    }
    cstr_fmt(ov->kind, sizeof(ov->kind), "%s", cstr_starts_with(fault_msg, "BCHECK:") ? "bounds" : "runtime");
    const char *hit_file = NULL;
    int hit_line = 0;
    const char *hit_func = NULL;

    for (int i = 0; i < g_bt_count && i < MAX_BT_FRAMES; i++) {
        BtFrame *fr = &g_bt_frames[i];
        if (!hit_file && fr->file[0] && fr->line > 0) {
            hit_file = fr->file;
            hit_line = fr->line;
            hit_func = fr->func[0] ? fr->func : "?";
        }
        if (fr->file[0] && fr->line > 0) {
            cstr_fmt(ov->bt_lines[ov->bt_count++], sizeof(ov->bt_lines[0]), "#%d  %.64s()  at %.120s:%d  (%p)", i, fr->func[0] ? fr->func : "?", fr->file, fr->line, fr->pc);
        } else {
            char sym_name[168];
            u64 off = 0;
            if (os_symbol_from_addr(fr->pc, sym_name, sizeof(sym_name), &off)) {
                cstr_fmt(ov->bt_lines[ov->bt_count++], sizeof(ov->bt_lines[0]), "#%d  %.160s+0x%llx  (%p)", i, sym_name, off, fr->pc);
            } else {
                cstr_fmt(ov->bt_lines[ov->bt_count++], sizeof(ov->bt_lines[0]), "#%d  %.160s  (%p)", i, fr->func[0] ? fr->func : "jit_frame", fr->pc);
            }
        }
    }

    if (hit_func) cstr_fmt(ov->func, sizeof(ov->func), "%s", hit_func);
    cstr_fmt(ov->raw_msg, sizeof(ov->raw_msg), "%s", fault_msg);
    if (hit_file && hit_line > 0) {
        cstr_fmt(ov->summary, sizeof(ov->summary), "%.240s in %.48s() at %.80s:%d", fault_msg, hit_func, hit_file, hit_line);
        jit_load_source_snippet(ov, hit_file, hit_line);
    } else {
        cstr_fmt(ov->summary, sizeof(ov->summary), "%.360s", fault_msg);
    }

    OutBuf outs[2];
    out_init_fd(&outs[0], 2);
    out_init_fd(&outs[1], g_rt.status_fd);
    for (int o = 0; o < 2; o++) {
        if (outs[o].fd < 0) continue;
        out_fmt(&outs[o], "RUNTIME_CRASH gen=%d rolled_back_to=%d loc=%s:%d func=%s msg=%s\n",
                failed_gen, rolled_back_gen,
                hit_file ? hit_file : "?", hit_line,
                hit_func ? hit_func : "?", fault_msg);
        for (int k = 0; k < ov->snippet_count; k++) {
            if (ov->snippet_line_no[k] == hit_line) {
                out_fmt(&outs[o], "  src: %s\n", ov->snippet[k]);
                break;
            }
        }
        for (int i = 0; i < ov->bt_count; i++) {
            out_fmt(&outs[o], "  %s\n", ov->bt_lines[i]);
        }
    }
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

static int tcc_size_probe(u64 *out_size, char *err, usize ecap) {
#ifdef USE_LIBTCC_JIT
    TCCState *s = tcc_new();
    if (!s) {
        cstr_fmt(err, ecap, "probe_tcc_new_failed");
        return 0;
    }
    tcc_set_error_func(s, NULL, tcc_err_cb);
    tcc_set_output_type(s, TCC_OUTPUT_MEMORY);
    tcc_add_include_path(s, "third_party/unravel");
    tcc_add_include_path(s, "third_party/stb");
    tcc_add_include_path(s, "include");
    tcc_add_include_path(s, g_rt.app_dir);
    const char *src =
        "#include \"plugin_api.h\"\n"
        "#include \"app_state.h\"\n"
        "unsigned long probe_state_size(void) { return (unsigned long)sizeof(AppState); }\n";
    if (tcc_compile_string(s, src) == -1 || tcc_relocate(s) < 0) {
        cstr_fmt(err, ecap, "probe_compile_failed: %s", g_jit_err_buf);
        tcc_delete(s);
        return 0;
    }
    typedef u64 (*SizeFn)(void);
    SizeFn fn = (SizeFn)tcc_get_symbol(s, "probe_state_size");
    if (!fn) {
        cstr_fmt(err, ecap, "probe_no_symbol");
        tcc_delete(s);
        return 0;
    }
    *out_size = (u64)fn();
    tcc_delete(s);
    return 1;
#else
    (void)out_size;
    cstr_fmt(err, ecap, "probe_requires_jit");
    return 0;
#endif
}

/* Full contract check for the current app. Returns 1 + fills err on failure. */
int jit_validate_app_contract(char *err, usize ecap) {
    if (g_rt.is_guest) {
        cstr_fmt(err, ecap, "guest compilation disabled");
        return 0;
    }
    if (!schema_text_is_valid(g_rt.app_state_path, err, ecap)) return 0;
    u64 c_size = 0;
    if (!tcc_size_probe(&c_size, err, ecap)) return 0;
    /* Marshal packed size from schema text (same parse as migration). */
    char *schema = jit_read_schema_for_marshal(g_rt.app_state_path);
    if (!schema) {
        cstr_fmt(err, ecap, "schema_unreadable");
        return 0;
    }
    MarshalHandleHeader *to = marshal_parser_from_c_code(schema, 0, TRUE);
    if (!to) {
        cstr_fmt(err, ecap, "schema_parse_failed");
        os_mem_free(schema);
        return 0;
    }
    /* Packed size: walk members via marshal layout sizeof helper. */
    /* marshal_parser_from_c_code packs; total = transform of zero buffer size
       is not exposed directly, so compute from the schema words instead. */
    unsigned int packed = 0;
    {
        static const struct { const char *name; unsigned int sz; } kinds[] = {
            {"int8", 1},{"uint8", 1},{"int16", 2},{"uint16", 2},{"int32", 4},{"uint32", 4},
            {"int64", 8},{"uint64", 8},{"float", 4},{"double", 8},{"char", 1},{"short", 2},{"long", 8},
            {"int", 4},{"uint", 4},{"unsigned", 4},{"signed", 4},{"bool", 1},{"boolean", 1},
            {"real32", 4},{"real64", 8},{"bound8", 1},{"bound16", 2},{"bound32", 4},{"bound64", 8},
            {NULL, 0}
        };
        const char *open = cstr_find_char(schema, '{');
        const char *close = open ? cstr_find_char(open, '}') : NULL;
        if (open && close) {
            s8 rem = s8_from_parts((const u8 *)(open + 1), (isize)(close - (open + 1)));
            while (rem.len > 0) {
                isize sep = 0;
                while (sep < rem.len && rem.data[sep] != ';' && rem.data[sep] != '\n') sep++;
                s8 stmt = s8_slice(rem, 0, sep);
                rem = (sep < rem.len) ? s8_slice(rem, sep + 1, rem.len) : s8_from_parts(NULL, 0);
                unsigned int count = 1;
                s8_cut_result br = s8_cut(stmt, '[');
                if (br.ok) {
                    i64 n_el = 0;
                    s8_cut_result br_end = s8_cut(br.tail, ']');
                    if (s8_parse_i64(br_end.head, &n_el) && n_el > 0) count = (unsigned int)n_el;
                    stmt = br.head;
                }
                s8 cur = stmt;
                s8 w1 = s8_next_word(&cur);
                s8 w2 = s8_next_word(&cur);
                if (w1.len == 0) continue;
                char ty[64], ty2[64];
                s8_copy_z(w1, ty, sizeof ty);
                s8_copy_z(w2, ty2, sizeof ty2);
                unsigned int sz = 0;
                for (int k = 0; kinds[k].name; k++) {
                    if (cstr_eq(ty, kinds[k].name)) {
                        sz = kinds[k].sz;
                        break;
                    }
                }
                if (sz == 0 && w2.len > 0) {
                    if (cstr_eq(ty2, "int")) sz = 4;
                    else if (cstr_eq(ty2, "short")) sz = 2;
                    else if (cstr_eq(ty2, "long")) sz = 8;
                    else if (cstr_eq(ty2, "char")) sz = 1;
                }
                packed += sz * count;
            }
        }
    }
    marshal_handle_free(to);
    os_mem_free(schema);
    if ((u64)packed != c_size) {
        cstr_fmt(err, ecap, "schema_layout_mismatch packed=%u c_sizeof=%llu (padding corrupts Marshal migration; reorder fields)", packed, (u64)c_size);
        return 0;
    }
    return 1;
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
                     g_rt.split_mode ? (host_supervisor_alive() ? 1 : 0) : 1, __ATOMIC_RELAXED);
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

/* ---- libtcc In-Memory JIT Compiler (Auto-GC of old TCCStates) ---- */
#ifdef USE_LIBTCC_JIT
typedef void (*TccBoundNewRegionFn)(void *p, usize size);

typedef struct {
    int                 gen;
    TCCState           *state;
    TccBoundNewRegionFn bound_reg;
} JitSlot;

/* Active, rollback, and an uncommitted candidate. Failed migration must not evict rollback code. */
static JitSlot g_slots[3] = { {0, NULL, NULL}, {0, NULL, NULL}, {0, NULL, NULL} };
static int     g_next_gen = 0;

static void *guest_module;
static int guest_module_fd = -1;
static TccBoundNewRegionFn guest_bound_reg;

static JitSlot *find_slot(int gen) {
    if (gen <= 0) return NULL;
    for (int i = 0; i < 3; i++) {
        if (g_slots[i].gen == gen && g_slots[i].state) return &g_slots[i];
    }
    return NULL;
}

static void store_new_slot(int gen, TCCState *s, TccBoundNewRegionFn reg) {
    int target = 0;
    for (int i = 0; i < 3; i++) {
        if (!g_slots[i].state ||
            (g_slots[i].gen != g_rt.active_gen && g_slots[i].gen != g_rt.prev_gen)) {
            target = i;
            break;
        }
    }
    if (g_slots[target].state) {
        tcc_delete(g_slots[target].state);
    }
    g_slots[target].gen       = gen;
    g_slots[target].state     = s;
    g_slots[target].bound_reg = reg;
}

const char *jit_last_error(void) { return g_jit_err_buf; }
int jit_total_gens(void) { return g_next_gen; }

static int tcc_bt_cb(void *udata, void *pc, const char *file, int line, const char *func, const char *msg) {
    (void)udata;
    /* Guest mode: bounds traps are fatal by design. Record the full
       backtrace into CrashReport, then exit(75) so the Host supervises,
       shows the overlay, and replays after a fix — never recover in place. */
    if (g_rt.is_guest) {
        if (msg && msg[0]) cstr_fmt(g_bt_msg, sizeof(g_bt_msg), "%s", msg);
        if (g_bt_count < MAX_BT_FRAMES) {
            BtFrame *fr = &g_bt_frames[g_bt_count++];
            fr->pc = pc;
            cstr_fmt(fr->file, sizeof(fr->file), "%s", file ? file : "");
            fr->line = line;
            cstr_fmt(fr->func, sizeof(fr->func), "%s", func ? func : "");
            cstr_fmt(fr->msg, sizeof(fr->msg), "%s", msg ? msg : "");
        }
        crash_report_write_bounds(file, line, func, msg && msg[0] ? msg : g_bt_msg);
        os_exit_immediate(GUEST_EXIT_CRASH);
    }
    if (g_bt_msg[0] && cstr_starts_with(g_bt_msg, "BCHECK:") && msg && cstr_starts_with(msg, "RUNTIME ERROR")) {
        return 0;
    }
    if (msg && msg[0] && !g_bt_msg[0]) {
        cstr_fmt(g_bt_msg, sizeof(g_bt_msg), "%s", msg);
    }
    if (g_bt_count < MAX_BT_FRAMES) {
        BtFrame *fr = &g_bt_frames[g_bt_count++];
        fr->pc = pc;
        cstr_fmt(fr->file, sizeof(fr->file), "%s", file ? file : "");
        fr->line = line;
        cstr_fmt(fr->func, sizeof(fr->func), "%s", func ? func : "");
        cstr_fmt(fr->msg, sizeof(fr->msg), "%s", msg ? msg : "");
    }
    return g_bt_count < MAX_BT_FRAMES ? 1 : 0;
}

/* Explicit-sret call into a plugin step: libtcc -b memmove-checks the
   callee's "return out" copy against registered regions. A plain
   `*outp = step(...)` lets the host compiler materialize an UNREGISTERED
   stack temp as the sret destination (traps: "invalid pointer ... in
   memmove dest"). Passing dest explicitly (&g_rt.step_out_scratch,
   registered) avoids it. */
typedef void (*StepSretFn)(FrameOutput *dest, void *state, Arena *arena,
                           DrawStream *ds, FrameInput input, InputPrev prev);

/* Intentional SysV sret spelling of PluginProcs.step (see StepSretFn note). */
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wcast-function-type"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-function-type"
#endif
static void call_step_sret(FrameOutput *dest, void *state, Arena *arena,
                           DrawStream *ds, FrameInput input, InputPrev prev,
                           void *step_fn) {
    ((StepSretFn)step_fn)(dest, state, arena, ds, input, prev);
}
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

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
    if (ds)                   reg(ds, sizeof(DrawStream));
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
    /* Persistent step scratch (by-value FrameInput in / FrameOutput sret out):
       libtcc -b memmove-checks these copies; stack locals trap spuriously. */
    reg(&g_rt.step_in_scratch, sizeof(FrameInput));
    reg(&g_rt.step_out_scratch, sizeof(FrameOutput));
    if (g_rt.frame_arenas[0]) reg(g_rt.frame_arenas[0], FRAME_ARENA_SIZE);
    if (g_rt.frame_arenas[1]) reg(g_rt.frame_arenas[1], FRAME_ARENA_SIZE);
}

void jit_register_bounds(int gen, void *state, u64 sz, DrawStream *ds, const HostAPI *host, Arena *arena) {
    if (g_rt.is_guest) {
        register_jit_bounds_state(guest_bound_reg, state, sz, ds, host, arena);
        return;
    }
    JitSlot *sl = find_slot(gen);
    if (!sl) return;
    register_jit_bounds_state(sl->bound_reg, state, sz, ds, host, arena);
}

void bind_probe_host_symbols(TCCState *s);

static void bind_host_ui_symbols(TCCState *s) {
    #define SYM(fn) tcc_add_symbol(s, #fn, (const void *)(fn))
    SYM(ui_px);
    SYM(ui_fill);
    SYM(ui_percent);
    SYM(ui_text_size);
    SYM(ui_children_size);
    SYM(ui_column);
    SYM(ui_row);
    SYM(ui_button);
    SYM(ui_label);
    SYM(ui_checkbox);
    SYM(app_rect);
    SYM(app_text);
    SYM(undo_push);
    SYM(undo_commit);
    SYM(ui_slider);
    SYM(ui_textbox);
    SYM(ui_dropdown);
    SYM(ui_dropdown_section);
    SYM(ui_tooltip);
    SYM(ui_set_tooltip);
    SYM(ui_focus);
    SYM(ui_progress);
    SYM(ui_begin);
    SYM(ui_end);
    SYM(ui_push_size);
    SYM(ui_pop_size);
    SYM(ui_signal);
    SYM(ui_clicked);
    SYM(ui_handle);
    SYM(ui_handle_alive);
    SYM(ui_pointer_in_floating);
    SYM(prof_begin);
    SYM(prof_end);
    SYM(fastc_lex_c);
    SYM(fastc_index_lines);
    SYM(fastc_wrap_prefix);
    SYM(fastc_fuzzy_score);
    SYM(fastc_fuzzy_rank_pool);
    SYM(fastc_build_relpaths);
    SYM(fastc_sort_u32_pairs);
    SYM(fastc_sort_pool_strings);
    SYM(fastc_treemap_layout_tree);
    #undef SYM
}

/* Probe compilation binds the same host symbols (host/probes.c). */
void bind_probe_host_symbols(TCCState *s) { bind_host_ui_symbols(s); }

static void tcc_err_cb(void *opaque, const char *msg) {
    (void)opaque;
    if (g_jit_err_len + 2 < sizeof(g_jit_err_buf)) {
        if (g_jit_err_len > 0) g_jit_err_buf[g_jit_err_len++] = '\n';
        usize n = (usize)cstr_len(msg);
        usize avail = sizeof(g_jit_err_buf) - 1 - g_jit_err_len;
        if (n > avail) n = avail;
        MemoryCopy(g_jit_err_buf + g_jit_err_len, msg, n);
        g_jit_err_len += n;
        g_jit_err_buf[g_jit_err_len] = '\0';
    }
}

/* Native bridges keep runtime ownership out of app-authored state. */
static void fastc_keep_title(void) {
    jit_settings_commit();
}
static void fastc_plugin_init(void *state, DrawStream *ds, const HostAPI *host) {
    draw_stream_reset(ds);
    fastc_init(&g_rt.app, ds, host);
    undo_bind(&g_rt.app, state, g_rt.app_state_sz);
    jit_register_bounds(g_rt.active_gen, state, g_rt.app_state_sz, ds, host, &g_rt.frame_arena);
    if (g_rt.procs.setup) g_rt.procs.setup(&g_rt.app, state);
    fastc_keep_title();
}
static void fastc_plugin_reload(void *state, DrawStream *ds, const HostAPI *host) {
    (void)state;
    if (!g_rt.app.ui) fastc_init(&g_rt.app, ds, host);
    draw_stream_reset(ds);
    fastc_reset_ui(&g_rt.app);
    undo_bind(&g_rt.app, state, g_rt.app_state_sz);
    jit_register_bounds(g_rt.active_gen, state, g_rt.app_state_sz, ds, host, &g_rt.frame_arena);
}
static FrameOutput fastc_plugin_step(void *state, Arena *arena, DrawStream *ds,
                                    FrameInput input, InputPrev prev) {
    (void)ds;
    (void)prev;
    fastc_begin(&g_rt.app, &input, arena);
    g_rt.procs.draw(&g_rt.app, state);
    FrameOutput out = fastc_end(&g_rt.app);
    jit_settings_commit();
    out.window_title = g_rt.app_title;
    return out;
}
static void fastc_plugin_shutdown(void *state) {
    (void)state;
    fastc_shutdown(&g_rt.app);
}

static u64 guest_state_size(void) { return g_rt.app_state_sz; }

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
        .state_size = guest_state_size, .init = fastc_plugin_init,
        .reloaded = fastc_plugin_reload, .step = fastc_plugin_step,
        .shutdown = fastc_plugin_shutdown, .draw = (void (*)(App *, void *))os_lib_sym(handle, "draw"),
        .setup = (void (*)(App *, void *))os_lib_sym(handle, "setup"),
        .on_reload = (void (*)(App *, void *))os_lib_sym(handle, "on_reload")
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
    if (initial) next.init(state, &g_rt.draw_stream, &g_rt.host_api);
    else {
        UIStateSnapshot saved_ui;
        fastc_ui_state_save(&g_rt.app, &saved_ui);
        next.reloaded(state, &g_rt.draw_stream, &g_rt.host_api);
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

int jit_compile_app(PluginProcs *procs, double *out_ms) {
    double t0 = platform_now_sec();
    g_jit_err_buf[0] = '\0';
    g_jit_err_len = 0;

    /* Reflection contract check BEFORE compiling the app: bad schemas fail
       here with a precise message instead of trapping mid-step. */
    {
        char verr[512] = "";
        if (!jit_validate_app_contract(verr, sizeof(verr))) {
            cstr_fmt(g_jit_err_buf, sizeof(g_jit_err_buf), "CONTRACT: %s", verr);
            g_jit_err_len = (int)(usize)cstr_len(g_jit_err_buf);
            if (out_ms) *out_ms = (platform_now_sec() - t0) * 1000.0;
            return 0;
        }
    }

    TCCState *s = tcc_new();
    if (!s) return 0;

    tcc_set_error_func(s, NULL, tcc_err_cb);
    tcc_set_options(s, g_rt.use_bounds ? "-b -bt 16" : "-g -bt 16");
    tcc_set_backtrace_func(s, NULL, tcc_bt_cb);
    tcc_set_output_type(s, TCC_OUTPUT_MEMORY);
    tcc_add_include_path(s, "third_party/unravel");
    tcc_add_include_path(s, "third_party/stb");
    tcc_add_include_path(s, "include");
    tcc_add_include_path(s, g_rt.app_dir);
    tcc_set_lib_path(s, "/home/munashe/.local/lib/tcc");
    bind_host_ui_symbols(s);

    if (tcc_add_file(s, g_rt.app_c_path) == -1 ||
        tcc_compile_string(s, "#include \"plugin_api.h\"\n#include \"app_state.h\"\n"
                              "u64 fastc_generated_state_size(void) { return sizeof(AppState); }\n") == -1 ||
        tcc_relocate(s) < 0) {
        if (out_ms) *out_ms = (platform_now_sec() - t0) * 1000.0;
        tcc_delete(s);
        return 0;
    }

    MemoryZero(procs, sizeof(*procs));
    procs->api_version = tcc_get_symbol(s, "app_api_version");
    procs->state_size  = tcc_get_symbol(s, "app_state_size");
    procs->init        = tcc_get_symbol(s, "app_init");
    procs->reloaded    = tcc_get_symbol(s, "app_reloaded");
    procs->step        = tcc_get_symbol(s, "app_step");
    procs->shutdown    = tcc_get_symbol(s, "app_shutdown");

    procs->draw = tcc_get_symbol(s, "draw");
    procs->setup = tcc_get_symbol(s, "setup");
    procs->on_reload = tcc_get_symbol(s, "on_reload");
    if (procs->draw && !procs->step) {
        procs->state_size = tcc_get_symbol(s, "fastc_generated_state_size");
        procs->init = fastc_plugin_init;
        procs->reloaded = fastc_plugin_reload;
        procs->step = fastc_plugin_step;
        procs->shutdown = fastc_plugin_shutdown;
    }
    if (!procs->state_size || !procs->init || !procs->reloaded || !procs->step || !procs->shutdown) {
        tcc_delete(s);
        return 0;
    }
    if (procs->api_version && procs->api_version() != PLATFORM_PLUGIN_API_VERSION) {
        cstr_fmt(g_jit_err_buf, sizeof(g_jit_err_buf), "plugin api_version mismatch (%u != %u)", procs->api_version(), PLATFORM_PLUGIN_API_VERSION);
        tcc_delete(s);
        return 0;
    }

    g_next_gen++;
    TccBoundNewRegionFn reg = (TccBoundNewRegionFn)tcc_get_symbol(s, "__bound_new_region");
    store_new_slot(g_next_gen, s, reg);
    if (out_ms) *out_ms = (platform_now_sec() - t0) * 1000.0;
    return 1;
}

static AppSettingsSnapshot g_prev_settings;

static void rollback_to_prev(void) {
    if (!g_rt.prev_procs.step || !g_rt.prev_state_backup || g_rt.prev_gen == g_rt.active_gen) return;
    g_rt.procs = g_rt.prev_procs;
    g_rt.active_gen = g_rt.prev_gen;
    os_mem_free(g_rt.app_state);
    g_rt.app_state = g_rt.prev_state_backup;
    g_rt.prev_state_backup = NULL;
    g_rt.app_state_sz = g_rt.prev_state_sz;
    os_mem_free(g_rt.state_schema);
    g_rt.state_schema = g_rt.prev_state_schema;
    g_rt.prev_state_schema = NULL;
    jit_settings_restore(&g_prev_settings);
    jit_register_bounds(g_rt.active_gen, g_rt.app_state, g_rt.app_state_sz,
                        &g_rt.draw_stream, &g_rt.host_api, &g_rt.frame_arena);
    /* Recovery restores data only: never invoke unprotected plugin callbacks. */
}

int jit_reload_app(int force, int *out_cached, int *out_crashed, int *out_repro_fixed,
                   int *out_migrated, double *out_compile_ms, double *out_migrate_ms) {
    if (out_cached)      *out_cached = 0;
    if (out_crashed)     *out_crashed = 0;
    if (out_repro_fixed) *out_repro_fixed = 0;
    if (out_migrated)    *out_migrated = 0;
    if (out_compile_ms)  *out_compile_ms = 0.0;
    if (out_migrate_ms)  *out_migrate_ms = 0.0;

    OsFileStamp st_app, st_state;
    int have_app   = os_file_stamp(g_rt.app_c_path, &st_app);
    int have_state = os_file_stamp(g_rt.app_state_path, &st_state);
    int app_changed   = have_app   && !os_file_stamp_eq(st_app, g_rt.app_mtim);
    int state_changed = have_state && !os_file_stamp_eq(st_state, g_rt.state_mtim);

    if (!force && !app_changed && !state_changed && !g_rt.has_crash_repro) {
        if (out_cached) *out_cached = 1;
        return 1;
    }
    if (have_app)   g_rt.app_mtim   = st_app;
    if (have_state) g_rt.state_mtim = st_state;

    PluginProcs next_procs;
    double compile_ms = 0.0;
    if (!jit_compile_app(&next_procs, &compile_ms)) {
        jit_populate_compile_error(g_next_gen + 1, g_rt.active_gen, g_jit_err_buf);
        g_rt.force_redraw = 1;
        return 0;
    }
    if (out_compile_ms) *out_compile_ms = compile_ms;

    int migrated = 0;
    double migrate_ms = 0.0;
    u64 next_sz = next_procs.state_size();
    char *next_schema = jit_read_schema_for_marshal(g_rt.app_state_path);
    void *next_state = NULL;
    int schema_changed = !next_schema || !g_rt.state_schema ||
                         cstr_cmp(next_schema, g_rt.state_schema) != 0;
    if (schema_changed || next_sz != g_rt.app_state_sz) {
        next_state = next_sz ? os_mem_calloc(1, (usize)next_sz) : NULL;
        if (!next_state || !next_schema ||
            !jit_migrate_state_marshal(g_rt.state_schema, g_rt.app_state,
                                      next_schema, next_state, next_sz, &migrate_ms)) {
            os_mem_free(next_state);
            os_mem_free(next_schema);
            cstr_fmt(g_jit_err_buf, sizeof(g_jit_err_buf), "MIGRATION: candidate rejected; active state unchanged");
            jit_populate_compile_error(g_next_gen, g_rt.active_gen, g_jit_err_buf);
            g_rt.force_redraw = 1;
            return 0;
        }
        migrated = 1;
    }
    /* Do not publish a candidate without a complete rollback snapshot. */
    void *backup = os_mem_alloc((usize)g_rt.app_state_sz);
    char *backup_schema = g_rt.state_schema ? os_strdup(g_rt.state_schema) : NULL;
    if (!backup || (g_rt.state_schema && !backup_schema)) {
        os_mem_free(backup);
        os_mem_free(backup_schema);
        if (migrated) os_mem_free(next_state);
        os_mem_free(next_schema);
        cstr_fmt(g_jit_err_buf, sizeof(g_jit_err_buf), "rollback snapshot allocation failed");
        jit_populate_compile_error(g_next_gen, g_rt.active_gen, g_jit_err_buf);
        return 0;
    }
    MemoryCopy(backup, g_rt.app_state, (usize)g_rt.app_state_sz);
    g_prev_settings = g_rt.committed_settings;
    g_rt.prev_procs = g_rt.procs;
    g_rt.prev_gen   = g_rt.active_gen;
    os_mem_free(g_rt.prev_state_backup);
    g_rt.prev_state_backup = backup;
    g_rt.prev_state_sz = g_rt.app_state_sz;
    os_mem_free(g_rt.prev_state_schema);
    g_rt.prev_state_schema = backup_schema;

    if (migrated) {
        os_mem_free(g_rt.app_state);
        os_mem_free(g_rt.state_schema);
        g_rt.app_state = next_state;
        g_rt.app_state_sz = next_sz;
        g_rt.state_schema = next_schema;
    } else {
        os_mem_free(next_schema);
    }
    if (out_migrated)   *out_migrated = migrated;
    if (out_migrate_ms) *out_migrate_ms = migrate_ms;

    g_rt.procs = next_procs;
    g_rt.active_gen = g_next_gen;
    jit_register_bounds(g_rt.active_gen, g_rt.app_state, g_rt.app_state_sz,
                        &g_rt.draw_stream, &g_rt.host_api, &g_rt.frame_arena);
    jit_start_bg_clang(g_rt.active_gen);

    JitSlot *sl = find_slot(g_rt.active_gen);
    g_bt_count = 0;
    g_bt_msg[0] = '\0';
    AppSettingsSnapshot reload_settings = g_rt.committed_settings;
    void *volatile test_state = NULL;
    int crashed = 0, repro_fixed = 0;
    if (sl && tcc_setjmp(sl->state, g_tcc_jmp, NULL) == 0) {
        UIStateSnapshot saved_ui;
        fastc_ui_state_save(&g_rt.app, &saved_ui);
        g_rt.procs.reloaded(g_rt.app_state, &g_rt.draw_stream, &g_rt.host_api);
        fastc_ui_state_restore(&g_rt.app, &saved_ui);
        if (g_rt.procs.on_reload) {
            g_rt.procs.on_reload(&g_rt.app, g_rt.app_state);
            jit_settings_commit();
        }
        if (g_rt.has_crash_repro && g_rt.repro_state) {
            test_state = os_mem_calloc(1, (usize)g_rt.app_state_sz);
            if (!test_state) {
                cstr_fmt(g_bt_msg, sizeof(g_bt_msg), "replay allocation failed");
                longjmp(g_tcc_jmp, 1);
            }
            if (g_rt.repro_state_sz == g_rt.app_state_sz &&
                (!g_rt.repro_schema || !g_rt.state_schema || cstr_eq(g_rt.repro_schema, g_rt.state_schema))) {
                MemoryCopy(test_state, g_rt.repro_state, (usize)g_rt.app_state_sz);
            } else {
                if (!jit_migrate_state_marshal(g_rt.repro_schema, g_rt.repro_state, g_rt.state_schema,
                                               test_state, g_rt.app_state_sz, NULL)) {
                    cstr_fmt(g_bt_msg, sizeof(g_bt_msg), "replay migration failed");
                    longjmp(g_tcc_jmp, 1);
                }
            }
            jit_register_bounds(g_rt.active_gen, test_state, g_rt.app_state_sz, NULL, NULL, NULL);
            g_rt.step_in_scratch = g_rt.repro_input;
            MemoryZero(&g_rt.step_out_scratch, sizeof(g_rt.step_out_scratch));
            call_step_sret(&g_rt.step_out_scratch, test_state, &g_rt.frame_arena,
                           &g_rt.draw_stream, g_rt.step_in_scratch,
                           g_rt.has_repro_prev_input ? (InputPrev)&g_rt.repro_prev_input : NULL,
                           (void *)g_rt.procs.step);
            os_mem_free(test_state);
            test_state = NULL;
            g_rt.has_crash_repro = 0;
            repro_fixed = 1;
            g_rt.overlay.active = 0;
        } else {
            g_rt.overlay.active = 0;
            g_rt.force_redraw = 1;
        }
    } else {
        crashed = 1;
        os_mem_free(test_state);
        jit_settings_restore(&reload_settings);
        jit_record_and_emit_crash(g_rt.active_gen, g_rt.prev_gen);
        rollback_to_prev();
        g_rt.force_redraw = 1;
    }

    if (out_crashed)     *out_crashed = crashed;
    if (out_repro_fixed) *out_repro_fixed = repro_fixed;

    if (!crashed) {
        char line[256];
        cstr_fmt(line, sizeof(line), "COMPILE_OK gen=%d compile_ms=%.2f bounds=%d state_migrated=%d migrate_ms=%.2f state_bytes=%llu repro_fixed=%d", g_rt.active_gen, compile_ms, g_rt.use_bounds, migrated, migrate_ms, (u64)g_rt.app_state_sz, repro_fixed);
        platform_emit_status(line);
    }
    return 1;
}

FrameOutput jit_safe_step(FrameInput in, InputPrev prev, int *out_crashed) {
    if (out_crashed) *out_crashed = 0;
    g_rt.step_in_scratch = in;
    FrameOutput *outp = &g_rt.step_out_scratch;
    MemoryZero(outp, sizeof(*outp));

    if (g_rt.is_guest) {
        if (!guest_module) {
            if (out_crashed) *out_crashed = 1;
            return *outp;
        }
        jit_host_swap_arena();
        *outp = fastc_plugin_step(g_rt.app_state, &g_rt.frame_arena, &g_rt.draw_stream, in, prev);
        return *outp;
    }

    AppSettingsSnapshot pre_settings = g_rt.committed_settings;
    if (g_rt.app_state_sz > g_rt.pre_step_cap || !g_rt.pre_step_state) {
        void *backup = os_mem_realloc(g_rt.pre_step_state, (usize)g_rt.app_state_sz);
        if (!backup) {
            if (out_crashed) *out_crashed = 1;
            cstr_fmt(g_rt.recovery_error_stage, sizeof(g_rt.recovery_error_stage), "step_snapshot");
            g_rt.recovery_error_tick = g_rt.history_total;
            return *outp;
        }
        g_rt.pre_step_state = backup;
        g_rt.pre_step_cap = g_rt.app_state_sz;
    }
    MemoryCopy(g_rt.pre_step_state, g_rt.app_state, (usize)g_rt.app_state_sz);
    jit_host_swap_arena();

    JitSlot *sl = find_slot(g_rt.active_gen);
    g_bt_count = 0;
    g_bt_msg[0] = '\0';
    if (sl && tcc_setjmp(sl->state, g_tcc_jmp, NULL) == 0) {
        call_step_sret(outp, g_rt.app_state, &g_rt.frame_arena, &g_rt.draw_stream, g_rt.step_in_scratch, prev,
                       (void *)g_rt.procs.step);
        cstr_fmt(g_rt.last_tooltip, sizeof(g_rt.last_tooltip), "%s", outp->tooltip_text ? outp->tooltip_text : "");
    } else {
        jit_settings_restore(&pre_settings);
        if (out_crashed) *out_crashed = 1;
        /* Transfer the captured bytes: preserving the fault needs no allocation. */
        os_mem_free(g_rt.repro_state);
        g_rt.repro_state = g_rt.pre_step_state;
        g_rt.pre_step_state = NULL;
        g_rt.pre_step_cap = 0;
        g_rt.repro_state_sz = g_rt.app_state_sz;
        os_mem_free(g_rt.repro_schema);
        g_rt.repro_schema = g_rt.state_schema ? os_strdup(g_rt.state_schema) : NULL;
        g_rt.repro_input = in;
        g_rt.repro_prev_input = prev ? *prev : in;
        g_rt.has_repro_prev_input = prev ? 1 : 0;
        g_rt.has_crash_repro = 1;
        MemoryCopy(g_rt.app_state, g_rt.repro_state, (usize)g_rt.app_state_sz);
        int failed_gen = g_rt.active_gen;
        rollback_to_prev();
        jit_record_and_emit_crash(failed_gen, g_rt.active_gen);
        MemoryZero(outp, sizeof(*outp));
        g_rt.force_redraw = 1;
    }
    return *outp;
}

typedef void (*EvalEntryFn)(void *st, Arena *arena, DrawStream *ds, const HostAPI *host,
                            PluginProcs *procs, FrameInput *in, InputPrev prev, StrBuf *out, App *app);

void jit_eval_c_snippet(const char *snippet, OutBuf *reply, FrameInput *in, InputPrev prev) {
    if (g_rt.is_guest) {
        out_fmt(reply, "ERR guest compilation disabled\nEND\n");
        return;
    }
    double t0 = platform_now_sec();
    g_jit_err_buf[0] = '\0';
    g_jit_err_len = 0;

    TCCState *s = tcc_new();
    if (!s) {
        out_fmt(reply, "ERR eval_tcc_new_failed\n");
        return;
    }

    tcc_set_error_func(s, NULL, tcc_err_cb);
    tcc_set_options(s, g_rt.use_bounds ? "-b -bt 8" : "-g -bt 8");
    tcc_set_backtrace_func(s, NULL, tcc_bt_cb);
    tcc_set_output_type(s, TCC_OUTPUT_MEMORY);
    tcc_add_include_path(s, "third_party/unravel");
    tcc_add_include_path(s, "third_party/stb");
    tcc_add_include_path(s, "include");
    tcc_add_include_path(s, g_rt.app_dir);
    tcc_set_lib_path(s, "/home/munashe/.local/lib/tcc");
    bind_host_ui_symbols(s);

    Scratch sc = scratch_begin(NULL, 0);
    s8 src = scratch_fmt(sc.arena,
             "#include \"fastc.h\"\n"
             "#include \"app_state.h\"\n"
             "void eval_entry(AppState *st, Arena *arena, DrawStream *ds, const HostAPI *host, "
             "PluginProcs *procs, FrameInput *in, InputPrev prev, StrBuf *out, App *app) {\n"
             "  (void)st; (void)arena; (void)ds; (void)host; (void)procs; (void)in; (void)prev; (void)out;\n"
             "%s\n"
             "}\n", snippet);

    if (tcc_compile_string(s, (const char *)src.data) == -1 || tcc_relocate(s) < 0) {
        double ms = (platform_now_sec() - t0) * 1000.0;
        out_fmt(reply, "ERR eval_compile_error eval_ms=%.2f\n%s\nEND\n", ms, g_jit_err_buf);
        scratch_end(sc);
        tcc_delete(s);
        return;
    }

    EvalEntryFn entry = (EvalEntryFn)tcc_get_symbol(s, "eval_entry");
    if (!entry) {
        out_fmt(reply, "ERR eval_no_entry\n");
        scratch_end(sc);
        tcc_delete(s);
        return;
    }

    enum { EVAL_OUT_CAP = 8192 };
    char *out_mem = scratch_push_array(sc.arena, char, EVAL_OUT_CAP);
    StrBuf out_sb = sb_from_buf(out_mem, EVAL_OUT_CAP);
    TccBoundNewRegionFn reg = (TccBoundNewRegionFn)tcc_get_symbol(s, "__bound_new_region");
    if (reg) {
        register_jit_bounds_state(reg, g_rt.app_state, g_rt.app_state_sz,
                                  &g_rt.draw_stream, &g_rt.host_api, &g_rt.frame_arena);
        reg(&g_rt.procs, sizeof(PluginProcs));
        reg(in, sizeof(FrameInput));
        if (prev) reg((void *)prev, sizeof(FrameInput));
        reg(&out_sb, sizeof(StrBuf));
        reg(out_mem, EVAL_OUT_CAP);
    }

    g_bt_count = 0;
    g_bt_msg[0] = '\0';
    if (tcc_setjmp(s, g_tcc_jmp, NULL) == 0) {
        entry(g_rt.app_state, &g_rt.frame_arena, &g_rt.draw_stream, &g_rt.host_api, &g_rt.procs, in, prev, &out_sb, &g_rt.app);
        jit_settings_commit();
        double ms = (platform_now_sec() - t0) * 1000.0;
        out_fmt(reply, "OK eval_ms=%.2f\n", ms);
        if (out_sb.len > 0) {
            out_bytes(reply, out_sb.buf, (usize)out_sb.len);
            if (out_sb.buf[out_sb.len - 1] != '\n') out_char(reply, '\n');
        }
        out_fmt(reply, "END\n");
    } else {
        double ms = (platform_now_sec() - t0) * 1000.0;
        jit_settings_restore(&g_rt.committed_settings);
        out_fmt(reply, "ERR eval_trap eval_ms=%.2f msg=%s\n", ms, g_bt_msg[0] ? g_bt_msg : "trap");
        for (int i = 0; i < g_bt_count; i++) {
            out_fmt(reply, "  #%d %s() at %s:%d\n", i, g_bt_frames[i].func, g_bt_frames[i].file, g_bt_frames[i].line);
        }
        out_fmt(reply, "END\n");
    }
    scratch_end(sc);
    tcc_delete(s);
}

void jit_shutdown_all(void) {
    jit_stop_bg_clang();
    for (int i = 0; i < 3; i++) {
        if (g_slots[i].state) {
            tcc_delete(g_slots[i].state);
            g_slots[i].state = NULL;
            g_slots[i].gen = 0;
        }
    }
}
#endif /* USE_LIBTCC_JIT */

#ifndef USE_LIBTCC_JIT
/* Export builds (no libtcc): stubs so cmd_core links without the JIT. */
int jit_compile_app(PluginProcs *procs, double *out_ms) {
    (void)procs;
    (void)out_ms;
    cstr_fmt(g_jit_err_buf, sizeof(g_jit_err_buf), "jit_disabled (export build)");
    return 0;
}
int jit_reload_app(int force, int *out_cached, int *out_crashed, int *out_repro_fixed,
                   int *out_migrated, double *out_compile_ms, double *out_migrate_ms) {
    (void)force;
    (void)out_cached;
    (void)out_crashed;
    (void)out_repro_fixed;
    (void)out_migrated;
    (void)out_compile_ms;
    (void)out_migrate_ms;
    return 0;
}
FrameOutput jit_safe_step(FrameInput in, InputPrev prev, int *out_crashed) {
    (void)in;
    (void)prev;
    if (out_crashed) *out_crashed = 1;
    FrameOutput out;
    MemoryZero(&out, sizeof(out));
    return out;
}
void jit_eval_c_snippet(const char *snippet, OutBuf *reply, FrameInput *in, InputPrev prev) {
    (void)snippet;
    (void)in;
    (void)prev;
    out_fmt(reply, "ERR jit_disabled (export build)\nEND\n");
}
void jit_shutdown_all(void) { jit_stop_bg_clang(); }
#endif /* !USE_LIBTCC_JIT */
