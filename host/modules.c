#include "host_internal.h"
#include "modules.h"
#include <libtcc.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <sys/socket.h>

#define MODULE_SEALS (F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL)
#define MODULE_MARKER 'M'

static int sealed(int fd) {
    int flags = fcntl(fd, F_GET_SEALS);
    return flags >= 0 && (flags & MODULE_SEALS) == MODULE_SEALS;
}

typedef struct { char *buf; size_t cap; } Diagnostics;

static void diagnostic(void *opaque, const char *text) {
    Diagnostics *d = opaque;
    if (!d->buf || !d->cap) return;
    size_t used = strlen(d->buf);
    snprintf(d->buf + used, d->cap - used, "%s%s", used ? "\n" : "", text);
}

int module_compile(const char *app_dir, const char *probe_source, int bounds,
                   char *err, size_t cap) {
    Diagnostics d = {err, cap};
    if (err && cap) *err = 0;
    char *source = NULL;
    if (asprintf(&source, "%s\n\n"
                 "typedef struct { unsigned abi,state_size,app_size,bounds; } ModuleDescriptor;\n"
                 "const ModuleDescriptor fastc_descriptor = {%d,sizeof(AppState),sizeof(App),%d};\n",
                 probe_source ? probe_source : "#include <app.c>", FASTC_MODULE_ABI, !!bounds) < 0) {
        diagnostic(&d, "Cannot allocate module source");
        return -1;
    }
    TCCState *s = tcc_new();
    if (!s) {
        free(source);
        diagnostic(&d, "Cannot initialize libtcc");
        return -1;
    }
    tcc_set_error_func(s, &d, diagnostic);
    tcc_set_options(s, bounds ? "-b -fPIC" : "-fPIC");
    int ok = tcc_set_output_type(s, TCC_OUTPUT_DLL) == 0 &&
             tcc_add_include_path(s, app_dir) == 0 &&
             tcc_add_include_path(s, "include") == 0 &&
             tcc_add_include_path(s, "third_party/unravel") == 0 &&
             tcc_add_include_path(s, "third_party/microui") == 0 &&
             tcc_add_include_path(s, "third_party/stb") == 0 &&
             tcc_compile_string(s, source) == 0;
    free(source);
    if (ok && bounds)
        ok = tcc_add_file(s, FASTC_TCC_DIR "/bcheck.o") == 0 &&
             tcc_add_file(s, FASTC_TCC_DIR "/bt-exe.o") == 0;

    int fd = -1;
    if (ok) {
        fd = memfd_create("fastc-module", MFD_ALLOW_SEALING | MFD_CLOEXEC);
        if (fd < 0) diagnostic(&d, strerror(errno));
        else {
            char path[64];
            snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
            ok = tcc_output_file(s, path) == 0;
            if (ok && fcntl(fd, F_ADD_SEALS, MODULE_SEALS) < 0) {
                diagnostic(&d, strerror(errno));
                ok = 0;
            }
            if (!ok) { close(fd); fd = -1; }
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
    ssize_t n;
    do n = sendmsg(socket, &msg, MSG_NOSIGNAL); while (n < 0 && errno == EINTR);
    return n == 1 ? 0 : -1;
}

int module_receive(int socket) {
    Control control = {0};
    char marker;
    struct iovec io = {&marker, 1};
    struct msghdr msg = {.msg_iov = &io, .msg_iovlen = 1,
                         .msg_control = control.bytes, .msg_controllen = sizeof(control.bytes)};
    ssize_t n;
    do n = recvmsg(socket, &msg, MSG_CMSG_CLOEXEC); while (n < 0 && errno == EINTR);
    if (n != 1) return -1;
    int bad = marker != MODULE_MARKER || (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC));
    int fd = -1;
    /* Padding can fit a second fd. Close all installed rights even on truncation. */
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) {
            bad = 1;
            continue;
        }
        for (size_t i = 0; CMSG_LEN(i + sizeof(int)) <= c->cmsg_len; i += sizeof(int)) {
            int received;
            memcpy(&received, CMSG_DATA(c) + i, sizeof(received));
            if (fd < 0) fd = received;
            else { close(received); bad = 1; }
        }
    }
    if (!bad && fd >= 0 && sealed(fd)) return fd;
    if (fd >= 0) close(fd);
    errno = EPROTO;
    return -1;
}

void *module_open(int fd, char *err, size_t cap) {
    if (!sealed(fd)) {
        if (err && cap) snprintf(err, cap, "Invalid or unsealed module");
        return NULL;
    }
    char path[64];
    snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
    void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (err && cap) snprintf(err, cap, "%s", handle ? "" : dlerror());
    return handle;
}

/* Exported by the executable for bcheck.o. This is not a signal handler. */
void tcc_backtrace(const char *format, ...) {
    char message[512];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    const char *func = "bounds";
    /* TCC emits frame pointers; skip the checked runtime's own frames. */
    void **frame = __builtin_frame_address(0);
    for (int i = 0; frame && i < 12; ++i) {
        Dl_info info;
        if (dladdr((char *)frame[1] - 1, &info) && info.dli_sname &&
            strncmp(info.dli_sname, "__bound_", 8)) {
            func = info.dli_sname;
            break;
        }
        unsigned long step = (unsigned long)frame[0] - (unsigned long)frame;
        if (step < 2 * sizeof(void *) || step > 65536) break;
        frame = frame[0];
    }
    crash_report_write_bounds(g_rt.app_c_path, 0, func, message);
    _exit(GUEST_EXIT_CRASH);
}
