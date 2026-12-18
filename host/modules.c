#include "host_internal.h"
#include "os.h"
#include "modules.h"
#include <libtcc.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/socket.h>
#include <sys/wait.h>

#define MODULE_SEALS (F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL)
#define MODULE_MARKER 'M'

static int sealed(int fd) {
    int flags = fcntl(fd, F_GET_SEALS);
    return flags >= 0 && (flags & MODULE_SEALS) == MODULE_SEALS;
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

int module_compile(const char *app_dir, const char *probe_source, int bounds,
                   char *err, usize cap) {
    Diagnostics d = {err, cap};
    if (err && cap) *err = 0;
    char mod_name[64];
    module_basename(probe_source ? "probe" : app_dir, mod_name, sizeof(mod_name));
    char *source = NULL;
    if (asprintf(&source, "%s\n\n"
                 "typedef struct { unsigned abi,descriptor_size,state_size,app_size,bounds,capabilities; char name[64]; } ModuleDescriptor;\n"
                 "const ModuleDescriptor fastc_descriptor = {%d,(unsigned)sizeof(ModuleDescriptor),(unsigned)sizeof(AppState),(unsigned)sizeof(App),%d,%u,\"%s\"};\n",
                 probe_source ? probe_source : "#include <app.c>", FASTC_MODULE_ABI, !!bounds,
                 bounds ? MODULE_CAP_BOUNDS : 0u, mod_name) < 0) {
        diagnostic(&d, "Cannot allocate module source");
        return -1;
    }
    TCCState *s = tcc_new();
    if (!s) {
        os_mem_free(source);
        diagnostic(&d, "Cannot initialize libtcc");
        return -1;
    }
    tcc_set_error_func(s, &d, diagnostic);
    tcc_set_options(s, bounds ? "-g -b -fPIC" : "-g -fPIC");
    int ok = tcc_set_output_type(s, TCC_OUTPUT_DLL) == 0 &&
             tcc_add_include_path(s, app_dir) == 0 &&
             tcc_add_include_path(s, "include") == 0 &&
             tcc_add_include_path(s, "third_party/unravel") == 0 &&
             tcc_add_include_path(s, "third_party/stb") == 0 &&
             tcc_compile_string(s, source) == 0;
    os_mem_free(source);
    if (ok && bounds)
        ok = tcc_add_file(s, FASTC_TCC_DIR "/bcheck.o") == 0 &&
             tcc_add_file(s, FASTC_TCC_DIR "/bt-exe.o") == 0;

    int fd = -1;
    if (ok) {
        fd = memfd_create("fastc-module", MFD_ALLOW_SEALING | MFD_CLOEXEC);
        if (fd < 0) diagnostic(&d, strerror(errno));
        else {
            char path[64];
            cstr_fmt(path, sizeof(path), "/proc/self/fd/%d", fd);
            ok = tcc_output_file(s, path) == 0;
            if (ok && fcntl(fd, F_ADD_SEALS, MODULE_SEALS) < 0) {
                diagnostic(&d, strerror(errno));
                ok = 0;
            }
            if (!ok) {
                close(fd);
                fd = -1;
            }
        }
    }
    tcc_delete(s);
    if (fd < 0 && err && cap && !*err) diagnostic(&d, "Module compilation failed");
    return fd;
}

typedef union {
    struct cmsghdr align;
    unsigned char bytes[CMSG_SPACE(sizeof(int))];
} Control;

int module_send(int socket, int fd) {
    Control control = {0};
    char marker = MODULE_MARKER;
    struct iovec io = {&marker, 1};
    struct msghdr msg = {.msg_iov = &io, .msg_iovlen = 1,
                         .msg_control = control.bytes, .msg_controllen = sizeof(control.bytes)};
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(fd));
    memcpy(CMSG_DATA(c), &fd, sizeof(fd));
    isize n;
    do n = sendmsg(socket, &msg, MSG_NOSIGNAL);
    while (n < 0 && errno == EINTR);
    return n == 1 ? 0 : -1;
}

int module_receive(int socket) {
    Control control = {0};
    char marker;
    struct iovec io = {&marker, 1};
    struct msghdr msg = {.msg_iov = &io, .msg_iovlen = 1,
                         .msg_control = control.bytes, .msg_controllen = sizeof(control.bytes)};
    isize n;
    do n = recvmsg(socket, &msg, MSG_CMSG_CLOEXEC);
    while (n < 0 && errno == EINTR);
    if (n != 1) return -1;
    int bad = marker != MODULE_MARKER || (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC));
    int fd = -1;
    /* Padding can fit a second fd. Close all installed rights even on truncation. */
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) {
            bad = 1;
            continue;
        }
        for (usize i = 0; CMSG_LEN(i + sizeof(int)) <= c->cmsg_len; i += sizeof(int)) {
            int received;
            memcpy(&received, CMSG_DATA(c) + i, sizeof(received));
            if (fd < 0) fd = received;
            else {
                close(received);
                bad = 1;
            }
        }
    }
    if (!bad && fd >= 0 && sealed(fd)) return fd;
    if (fd >= 0) close(fd);
    errno = EPROTO;
    return -1;
}

void *module_open(int fd, char *err, usize cap) {
    if (!sealed(fd)) {
        if (err && cap) cstr_fmt(err, cap, "Invalid or unsealed module");
        return NULL;
    }
    char path[64];
    cstr_fmt(path, sizeof(path), "/proc/self/fd/%d", fd);
    void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (err && cap) cstr_fmt(err, cap, "%s", handle ? "" : dlerror());
    return handle;
}

typedef struct {
    uptr load_base;
    uptr lo;
    uptr hi;
    int       found;
} ModuleSpan;

static int module_phdr_cb(struct dl_phdr_info *info, usize size, void *data) {
    (void)size;
    ModuleSpan *span = (ModuleSpan *)data;
    if ((uptr)info->dlpi_addr != span->load_base) return 0;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD || ph->p_memsz == 0) continue;
        uptr seg_lo = (uptr)info->dlpi_addr + (uptr)ph->p_vaddr;
        uptr seg_hi = seg_lo + (uptr)ph->p_memsz;
        if (!span->found || seg_lo < span->lo) span->lo = seg_lo;
        if (!span->found || seg_hi > span->hi) span->hi = seg_hi;
        span->found = 1;
    }
    return span->found;
}

int module_bounds(void *handle, uptr *load_base, uptr *lo, uptr *hi) {
    if (load_base) *load_base = 0;
    if (lo) *lo = 0;
    if (hi) *hi = 0;
    if (!handle) return 0;
    struct link_map *lm = NULL;
    if (dlinfo(handle, RTLD_DI_LINKMAP, &lm) != 0 || !lm) return 0;
    ModuleSpan span = { .load_base = (uptr)lm->l_addr };
    dl_iterate_phdr(module_phdr_cb, &span);
    if (!span.found) return 0;
    if (load_base) *load_base = span.load_base;
    if (lo) *lo = span.lo;
    if (hi) *hi = span.hi;
    return 1;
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
        close(fd);
        return;
    }
    for (int i = 0; i < g_artifact_count; i++) {
        if (g_artifacts[i].gen == gen) {
            if (g_artifacts[i].fd >= 0 && g_artifacts[i].fd != fd) close(g_artifacts[i].fd);
            g_artifacts[i].fd = fd;
            return;
        }
    }
    if (g_artifact_count == MODULE_ARTIFACT_MAX) {
        if (g_artifacts[0].fd >= 0) close(g_artifacts[0].fd);
        memmove(&g_artifacts[0], &g_artifacts[1], (MODULE_ARTIFACT_MAX - 1) * sizeof(g_artifacts[0]));
        g_artifact_count--;
    }
    g_artifacts[g_artifact_count].gen = gen;
    g_artifacts[g_artifact_count].fd  = fd;
    g_artifact_count++;
}

void module_artifact_clear(void) {
    for (int i = 0; i < g_artifact_count; i++) {
        if (g_artifacts[i].fd >= 0) close(g_artifacts[i].fd);
    }
    g_artifact_count = 0;
}

int module_artifact_fd(int gen) {
    for (int i = g_artifact_count - 1; i >= 0; i--) {
        if (g_artifacts[i].gen == gen) return g_artifacts[i].fd;
    }
    return -1;
}

static usize read_pipe_bounded(int fd, char *buf, usize cap, int timeout_ms) {
    usize used = 0;
    u64 deadline = platform_now_ns() + (u64)timeout_ms * 1000000ULL;
    while (used + 1 < cap) {
        u64 now = platform_now_ns();
        if (now >= deadline) break;
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int wait_ms = (int)((deadline - now + 999999ULL) / 1000000ULL);
        int rc = poll(&pfd, 1, wait_ms);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc == 0) break;
        isize n = read(fd, buf + used, cap - 1 - used);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        used += (usize)n;
    }
    buf[used] = '\0';
    return used;
}

static int parse_addr2line_pair(const char **cursor, ModuleLocation *loc) {
    const char *p = *cursor;
    if (!p || !*p) return 0;
    const char *nl1 = (char *)cstr_find_char(p, '\n');
    if (!nl1) return 0;
    const char *line2 = nl1 + 1;
    const char *nl2 = (char *)cstr_find_char(line2, '\n');
    usize flen = (usize)(nl1 - p);
    while (flen > 0 && p[flen - 1] == '\r') flen--;
    usize slen = nl2 ? (usize)(nl2 - line2) : (usize)cstr_len(line2);
    while (slen > 0 && line2[slen - 1] == '\r') slen--;
    *cursor = nl2 ? (nl2 + 1) : (line2 + slen);

    if (flen > 0 && !(flen == 2 && p[0] == '?' && p[1] == '?')) {
        usize n = flen < sizeof(loc->func) - 1 ? flen : sizeof(loc->func) - 1;
        memcpy(loc->func, p, n);
        loc->func[n] = '\0';
    }
    /* Strip trailing " (discriminator N)" emitted by GNU binutils. */
    char src[320];
    usize sc = slen < sizeof(src) - 1 ? slen : sizeof(src) - 1;
    memcpy(src, line2, sc);
    src[sc] = '\0';
    char *disc = (char *)cstr_find(src, " (discriminator ");
    if (disc) *disc = '\0';
    char *colon = (char *)cstr_find_last_char(src, ':');
    if (!colon || colon == src) return 1;
    int ln = atoi(colon + 1);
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
    memset(out, 0, (usize)count * sizeof(*out));
    int mod_fd = module_artifact_fd(gen);
    if (mod_fd < 0) return 0;

    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) < 0) return 0;

    char hex_args[CRASH_BT_MAX][24];
    for (int i = 0; i < count; i++) {
        cstr_fmt(hex_args[i], sizeof(hex_args[i]), "0x%llx", (u64)offsets[i]);
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return 0;
    }
    if (pid == 0) {
        close(pipefd[0]);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        dup2(pipefd[1], STDOUT_FILENO);
        if (pipefd[1] > 2) close(pipefd[1]);
        /* dup() creates an inheritable fd (FD_CLOEXEC cleared) for addr2line. */
        int sym_fd = dup(mod_fd);
        if (sym_fd < 0) _exit(127);
        char fd_path[64];
        cstr_fmt(fd_path, sizeof(fd_path), "/proc/self/fd/%d", sym_fd);
        char *argv[5 + CRASH_BT_MAX];
        int argc = 0;
        argv[argc++] = "addr2line";
        argv[argc++] = "-f";
        argv[argc++] = "-e";
        argv[argc++] = fd_path;
        for (int i = 0; i < count; i++) argv[argc++] = hex_args[i];
        argv[argc] = NULL;
        execvp("addr2line", argv);
        _exit(127);
    }

    close(pipefd[1]);
    char output[16384];
    usize n = read_pipe_bounded(pipefd[0], output, sizeof(output), 500);
    close(pipefd[0]);

    int status = 0;
    pid_t waited = waitpid(pid, &status, WNOHANG);
    if (waited == 0) {
        kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    } else if (waited < 0) {
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    }
    if (!n || !WIFEXITED(status) || WEXITSTATUS(status) != 0) return 0;

    const char *cur = output;
    int resolved = 0;
    for (int i = 0; i < count; i++) {
        if (!parse_addr2line_pair(&cur, &out[i])) break;
        if (out[i].line > 0 || out[i].func[0]) resolved++;
    }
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
    const char *p = (char *)cstr_find(msg, "0x");
    if (p) {
        char *end = NULL;
        *fault_addr = (u64)strtoull(p, &end, 16);
        p = end;
    }
    const char *sz = (char *)cstr_find(msg, "(size ");
    if (sz) *access_size = (u64)strtoull(sz + 6, NULL, 10);
    const char *reg = (char *)cstr_find(msg, "region (0x");
    if (!reg) reg = (char *)cstr_find(msg, "(0x");
    if (reg) {
        const char *lo_s = (char *)cstr_find(reg, "0x");
        if (lo_s) {
            char *end = NULL;
            *region_lo = (u64)strtoull(lo_s, &end, 16);
            if (end && end[0] == '.' && end[1] == '.') {
                *region_hi = (u64)strtoull(end + 2, NULL, 16);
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
    memset(frames, 0, sizeof(frames));
    int frame_count = 0;
    const char *primary_func = "bounds";
    int have_primary = 0;

    /* TCC emits frame pointers; skip the checked runtime's own frames. */
    void **frame = __builtin_frame_address(0);
    uptr mod_load = g_rt.guest_mod_load;
    uptr mod_lo   = g_rt.guest_mod_lo;
    uptr mod_hi   = g_rt.guest_mod_hi;
    for (int i = 0; frame && i < 32 && frame_count < CRASH_BT_MAX; ++i) {
        uptr ret = (uptr)frame[1];
        if (ret > 0) {
            uptr pc = ret - 1;
            Dl_info info = {0};
            int have_dl = dladdr((void *)pc, &info) != 0;
            const char *sname = (have_dl && info.dli_sname) ? info.dli_sname : NULL;
            int is_runtime = sname && (cstr_starts_with(sname, "__bound_") || cstr_eq(sname, "tcc_backtrace"));
            if (!is_runtime) {
                int in_mod = (mod_hi > mod_lo && pc >= mod_lo && pc < mod_hi);
                CrashFrame *cf = &frames[frame_count++];
                cf->raw_pc = (u64)pc;
                cf->is_module = in_mod;
                if (in_mod) cf->module_offset = (u64)(pc - mod_load);
                if (sname) cstr_fmt(cf->func, sizeof(cf->func), "%s", sname);
                if (!have_primary && (in_mod || sname)) {
                    primary_func = sname ? sname : "bounds";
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
    _exit(GUEST_EXIT_CRASH);
}
