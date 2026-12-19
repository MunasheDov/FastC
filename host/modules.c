#include "host_internal.h"
#include "os.h"
#include "modules.h"
#include <libtcc.h>
#include <stdarg.h>

#define MODULE_MARKER 'M'

static int sealed(int fd) {
    return os_memfile_is_sealed(fd) ? 1 : 0;
}

typedef struct { char *buf; usize cap; } Diagnostics;

static void diagnostic(void *opaque, const char *text) {
    Diagnostics *d = opaque;
    if (!d->buf || !d->cap) return;
    usize used = (usize)cstr_len(d->buf);
    cstr_fmt(d->buf + used, d->cap - used, "%s%s", used ? "\n" : "", text);
}

static void module_basename(const char *dir, char *out, usize cap) {
    if (!cap) return;
    out[0] = '\0';
    if (!dir || !dir[0]) {
        cstr_fmt(out, cap, "app");
        return;
    }
    usize len = (usize)cstr_len(dir);
    while (len > 1 && dir[len - 1] == '/') len--;
    const char *base = dir;
    for (usize i = 0; i < len; i++) if (dir[i] == '/') base = dir + i + 1;
    usize n = (usize)((dir + len) - base);
    if (n >= cap) n = cap - 1;
    usize w = 0;
    for (usize i = 0; i < n && w + 1 < cap; i++) {
        char c = base[i];
        if (c == '"' || c == '\\' || c < 32 || c > 126) c = '_';
        out[w++] = c;
    }
    out[w] = '\0';
    if (!out[0]) cstr_fmt(out, cap, "app");
}

static int tcc_dir_has_runtime(const char *dir) {
    if (!dir || !dir[0]) return 0;
    char bcheck[OS_PATH_MAX], btexe[OS_PATH_MAX], libtcc1[OS_PATH_MAX];
    i32 n1 = cstr_fmt(bcheck, sizeof(bcheck), "%s/bcheck.o", dir);
    i32 n2 = cstr_fmt(btexe, sizeof(btexe), "%s/bt-exe.o", dir);
    i32 n3 = cstr_fmt(libtcc1, sizeof(libtcc1), "%s/libtcc1.a", dir);
    if (n1 <= 0 || (usize)n1 >= sizeof(bcheck) ||
        n2 <= 0 || (usize)n2 >= sizeof(btexe) ||
        n3 <= 0 || (usize)n3 >= sizeof(libtcc1)) {
        return 0;
    }
    return os_file_readable(bcheck) && os_file_readable(btexe) && os_file_readable(libtcc1);
}

static const char *resolve_tcc_dir(char *env_buf, usize env_cap) {
    if (os_env_get("FASTC_TCC_DIR", env_buf, env_cap) && tcc_dir_has_runtime(env_buf)) {
        return env_buf;
    }
    static const char *const candidates[] = {
        FASTC_TCC_DIR,
        "/usr/lib/tcc",
        "/usr/lib/x86_64-linux-gnu/tcc",
        "/usr/local/lib/tcc",
        NULL
    };
    for (int i = 0; candidates[i]; ++i) {
        if (tcc_dir_has_runtime(candidates[i])) return candidates[i];
    }
    return FASTC_TCC_DIR;
}

int module_compile(const char *app_dir, const char *probe_source, int bounds,
                   char *err, usize cap) {
    Diagnostics d = {err, cap};
    if (err && cap) *err = 0;
    char mod_name[64];
    module_basename(probe_source ? "probe" : app_dir, mod_name, sizeof(mod_name));
    const char *body = probe_source ? probe_source : "#include <app.c>";
    usize src_cap = (usize)cstr_len(body) + 512;
    Scratch sc = scratch_begin(NULL, 0);
    char *source = scratch_push_array(sc.arena, char, src_cap);
    if (!source) {
        scratch_end(sc);
        diagnostic(&d, "Cannot allocate module source");
        return -1;
    }
    cstr_fmt(source, src_cap, "%s\n\n"
             "typedef struct { unsigned abi,descriptor_size,state_size,app_size,bounds,capabilities; char name[64]; } ModuleDescriptor;\n"
             "const ModuleDescriptor fastc_descriptor = {%d,(unsigned)sizeof(ModuleDescriptor),(unsigned)sizeof(AppState),(unsigned)sizeof(App),%d,%u,\"%s\"};\n",
             body, FASTC_MODULE_ABI, !!bounds,
             bounds ? MODULE_CAP_BOUNDS : 0u, mod_name);
    TCCState *s = tcc_new();
    if (!s) {
        scratch_end(sc);
        diagnostic(&d, "Cannot initialize libtcc");
        return -1;
    }
    char tcc_env_dir[OS_PATH_MAX];
    const char *tcc_dir = resolve_tcc_dir(tcc_env_dir, sizeof(tcc_env_dir));
    tcc_set_lib_path(s, tcc_dir);
    tcc_set_error_func(s, &d, diagnostic);
    tcc_set_options(s, bounds ? "-g -b -fPIC" : "-g -fPIC");
    int ok = tcc_set_output_type(s, TCC_OUTPUT_DLL) == 0 &&
             tcc_add_include_path(s, app_dir) == 0 &&
             tcc_add_include_path(s, "include") == 0 &&
             tcc_add_include_path(s, "third_party/unravel") == 0 &&
             tcc_add_include_path(s, "third_party/stb") == 0 &&
             tcc_compile_string(s, source) == 0;
    scratch_end(sc);
    if (ok && bounds) {
        char bcheck_path[OS_PATH_MAX], btexe_path[OS_PATH_MAX];
        i32 n1 = cstr_fmt(bcheck_path, sizeof(bcheck_path), "%s/bcheck.o", tcc_dir);
        i32 n2 = cstr_fmt(btexe_path, sizeof(btexe_path), "%s/bt-exe.o", tcc_dir);
        if (n1 <= 0 || (usize)n1 >= sizeof(bcheck_path) ||
            n2 <= 0 || (usize)n2 >= sizeof(btexe_path)) {
            diagnostic(&d, "FASTC_TCC_DIR path too long");
            ok = 0;
        } else {
            ok = tcc_add_file(s, bcheck_path) == 0 &&
                 tcc_add_file(s, btexe_path) == 0;
        }
    }

    int fd = -1;
    if (ok) {
        fd = (int)os_memfile_create("fastc-module");
        if (fd < 0) diagnostic(&d, "Cannot create sealed module memfile");
        else {
            char path[64];
            os_memfile_path(fd, path, sizeof(path));
            ok = tcc_output_file(s, path) == 0;
            if (ok && !os_memfile_seal(fd)) {
                diagnostic(&d, "Cannot seal module memfile");
                ok = 0;
            }
            if (!ok) {
                os_file_close_handle(fd);
                fd = -1;
            }
        }
    }
    tcc_delete(s);
    if (fd < 0 && err && cap && !*err) diagnostic(&d, "Module compilation failed");
    return fd;
}

int module_send(int socket, int fd) {
    return os_fd_send(socket, fd, (u8)MODULE_MARKER) ? 0 : -1;
}

int module_receive(int socket) {
    int fd = (int)os_fd_recv(socket, (u8)MODULE_MARKER);
    if (fd >= 0 && sealed(fd)) return fd;
    if (fd >= 0) os_file_close_handle(fd);
    return -1;
}

void *module_open(int fd, char *err, usize cap) {
    return os_lib_open_fd(fd, err, cap);
}

int module_bounds(void *handle, uptr *load_base, uptr *lo, uptr *hi) {
    return os_lib_bounds(handle, load_base, lo, hi) ? 1 : 0;
}

/* ---- Host-side sealed module artifact table + external symbolizer ---- */
#define MODULE_ARTIFACT_MAX 8
static struct {
    int gen;
    int fd;
} g_artifacts[MODULE_ARTIFACT_MAX];
static int g_artifact_count = 0;

void module_artifact_retain(int gen, int fd) {
    if (fd < 0) return;
    if (gen <= 0) {
        os_file_close_handle(fd);
        return;
    }
    for (int i = 0; i < g_artifact_count; i++) {
        if (g_artifacts[i].gen == gen) {
            if (g_artifacts[i].fd >= 0 && g_artifacts[i].fd != fd) os_file_close_handle(g_artifacts[i].fd);
            g_artifacts[i].fd = fd;
            return;
        }
    }
    if (g_artifact_count == MODULE_ARTIFACT_MAX) {
        if (g_artifacts[0].fd >= 0) os_file_close_handle(g_artifacts[0].fd);
        MemoryMove(&g_artifacts[0], &g_artifacts[1], (MODULE_ARTIFACT_MAX - 1) * sizeof(g_artifacts[0]));
        g_artifact_count--;
    }
    g_artifacts[g_artifact_count].gen = gen;
    g_artifacts[g_artifact_count].fd  = fd;
    g_artifact_count++;
}

void module_artifact_clear(void) {
    for (int i = 0; i < g_artifact_count; i++) {
        if (g_artifacts[i].fd >= 0) os_file_close_handle(g_artifacts[i].fd);
    }
    g_artifact_count = 0;
}

int module_artifact_fd(int gen) {
    for (int i = g_artifact_count - 1; i >= 0; i--) {
        if (g_artifacts[i].gen == gen) return g_artifacts[i].fd;
    }
    return -1;
}

static int parse_addr2line_pair(const char **cursor, ModuleLocation *loc) {
    const char *p = *cursor;
    if (!p || !*p) return 0;
    const char *nl1 = cstr_find_char(p, '\n');
    if (!nl1) return 0;
    const char *line2 = nl1 + 1;
    const char *nl2 = cstr_find_char(line2, '\n');
    usize flen = (usize)(nl1 - p);
    while (flen > 0 && p[flen - 1] == '\r') flen--;
    usize slen = nl2 ? (usize)(nl2 - line2) : (usize)cstr_len(line2);
    while (slen > 0 && line2[slen - 1] == '\r') slen--;
    *cursor = nl2 ? (nl2 + 1) : (line2 + slen);

    if (flen > 0 && !(flen == 2 && p[0] == '?' && p[1] == '?')) {
        usize n = flen < sizeof(loc->func) - 1 ? flen : sizeof(loc->func) - 1;
        MemoryCopy(loc->func, p, n);
        loc->func[n] = '\0';
    }
    /* Strip trailing " (discriminator N)" emitted by GNU binutils. */
    char src[320];
    usize sc = slen < sizeof(src) - 1 ? slen : sizeof(src) - 1;
    MemoryCopy(src, line2, sc);
    src[sc] = '\0';
    char *disc = (char *)cstr_find(src, " (discriminator ");
    if (disc) *disc = '\0';
    char *colon = (char *)cstr_find_last_char(src, ':');
    if (!colon || colon == src) return 1;
    int ln = (int)cstr_parse_i64_prefix(colon + 1, NULL);
    *colon = '\0';
    if (ln > 0 && cstr_cmp(src, "??") != 0) {
        cstr_fmt(loc->file, sizeof(loc->file), "%s", src);
        loc->line = ln;
    }
    return 1;
}

int module_symbolize(int gen, const u64 *offsets, int count, ModuleLocation *out) {
    if (!offsets || !out || count <= 0) return 0;
    if (count > CRASH_BT_MAX) count = CRASH_BT_MAX;
    MemoryZero(out, (usize)count * sizeof(*out));
    int mod_fd = module_artifact_fd(gen);
    if (mod_fd < 0) return 0;

    u8 *output = NULL;
    usize output_len = 0;
    if (!os_exec_addr2line_fd(mod_fd, offsets, count, &output, &output_len) || !output) {
        os_mem_free(output);
        return 0;
    }

    const char *cur = (const char *)output;
    int resolved = 0;
    for (int i = 0; i < count; i++) {
        if (!parse_addr2line_pair(&cur, &out[i])) break;
        if (out[i].line > 0 || out[i].func[0]) resolved++;
    }
    os_mem_free(output);
    return resolved;
}

static const char *strip_tcc_prefix(const char *msg) {
    if (!msg) return "";
    if (msg[0] == '^') {
        const char *end = (char *)cstr_find_char(msg + 1, '^');
        if (end && end[1]) return end + 1;
    }
    return msg;
}

static void parse_bcheck_details(const char *msg, u64 *fault_addr, u64 *access_size,
                                 u64 *region_lo, u64 *region_hi) {
    *fault_addr = *access_size = *region_lo = *region_hi = 0;
    if (!msg) return;
    const char *p = cstr_find(msg, "0x");
    if (p) {
        const char *end = NULL;
        *fault_addr = cstr_parse_u64_prefix(p, 16, &end);
        p = end;
    }
    const char *sz = cstr_find(msg, "(size ");
    if (sz) *access_size = cstr_parse_u64_prefix(sz + 6, 10, NULL);
    const char *reg = cstr_find(msg, "region (0x");
    if (!reg) reg = cstr_find(msg, "(0x");
    if (reg) {
        const char *lo_s = cstr_find(reg, "0x");
        if (lo_s) {
            const char *end = NULL;
            *region_lo = cstr_parse_u64_prefix(lo_s, 16, &end);
            if (end && end[0] == '.' && end[1] == '.') {
                *region_hi = cstr_parse_u64_prefix(end + 2, 16, NULL);
            }
        }
    }
}

/* Exported by the executable for bcheck.o. This is not a signal handler. */
void tcc_backtrace(const char *format, ...) {
    char raw[512];
    va_list args;
    va_start(args, format);
    cstr_vfmt(raw, sizeof(raw), format, args);
    va_end(args);
    const char *clean = strip_tcc_prefix(raw);

    u64 fault_addr = 0, access_size = 0, region_lo = 0, region_hi = 0;
    parse_bcheck_details(clean, &fault_addr, &access_size, &region_lo, &region_hi);

    CrashFrame frames[CRASH_BT_MAX];
    MemoryZero(frames, sizeof(frames));
    int frame_count = 0;
    char primary_func[128] = "bounds";
    int have_primary = 0;

    /* TCC emits frame pointers; skip the checked runtime's own frames. */
    void **frame = __builtin_frame_address(0);
    uptr mod_load = g_rt.guest.mod_load;
    uptr mod_lo   = g_rt.guest.mod_lo;
    uptr mod_hi   = g_rt.guest.mod_hi;
    for (int i = 0; frame && i < 32 && frame_count < CRASH_BT_MAX; ++i) {
        uptr ret = (uptr)frame[1];
        if (ret > 0) {
            uptr pc = ret - 1;
            char sname_buf[128];
            sname_buf[0] = '\0';
            b32 have_dl = os_symbol_from_addr((void *)pc, sname_buf, sizeof(sname_buf), NULL);
            const char *sname = (have_dl && sname_buf[0]) ? sname_buf : NULL;
            int is_runtime = sname && (cstr_starts_with(sname, "__bound_") || cstr_eq(sname, "tcc_backtrace"));
            if (!is_runtime) {
                int in_mod = (mod_hi > mod_lo && pc >= mod_lo && pc < mod_hi);
                CrashFrame *cf = &frames[frame_count++];
                cf->raw_pc = (u64)pc;
                cf->is_module = in_mod;
                if (in_mod) cf->module_offset = (u64)(pc - mod_load);
                if (sname) cstr_fmt(cf->func, sizeof(cf->func), "%s", sname);
                if (!have_primary && (in_mod || sname)) {
                    cstr_fmt(primary_func, sizeof(primary_func), "%s", sname ? sname : "bounds");
                    have_primary = 1;
                }
            }
        }
        uptr next = (uptr)frame[0];
        if (!next || (next & (sizeof(void *) - 1)) != 0) break;
        uptr step = next - (uptr)frame;
        if (step < 2 * sizeof(void *) || step > 65536) break;
        frame = (void **)next;
    }
    crash_report_write_bounds_ex(g_rt.app_c_path, 0, primary_func, clean,
                                 fault_addr, access_size, region_lo, region_hi,
                                 frames, frame_count);
    os_exit_immediate(GUEST_EXIT_CRASH);
}
