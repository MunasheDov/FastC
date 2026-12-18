/*
 * guest.c - Host/Guest split: Guest process + Host supervisor.
 *
 * Guest (--guest): activates Host-built modules and steps them with
 * no window/transports. Reads framed IPC on a socketpair, replies with frames.
 * On bounds trap or fatal signal it writes CrashReport (shared memfd) and
 * _exit(75) — never recovers in place.
 *
 * Host (--split): spawns Guest, owns backend/MCP, pumps X11, records
 * input history, forwards commands via cmd_core shims, renders wire mu
 * commands, detects Guest death (EOF/timeout), shows crash overlay,
 * respawns + restores AppState + replays history to the crashpoint.
 */

#include "host_internal.h"
#include "os.h"
#include "marshal.h"
#include "project_view.h"
#include "recorder.h"
#ifdef USE_LIBTCC_JIT
#include "project.h"
#endif
#include "modules.h"
#ifdef USE_LIBTCC_JIT
#include "plugins.h"
#endif
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <sys/mman.h>
#if defined(__linux__)
#include <linux/falloc.h>
#include <ucontext.h>
#endif

enum {
    PROJECT_COMMAND_QUEUE_MAX = 8,
    PROJECT_COMMAND_BUFFER_MAX = 16384,
};

/* The Guest writes staging before its IPC acknowledgement and cannot start
   another step until the Host sends it. The committed copy is never shared. */
typedef struct {
    CrashReport crash;
    int clipboard_pending;
    char clipboard[HOST_CLIPBOARD_MAX];
    RecorderStatus recorder_status;
    int recorder_cmd; /* 0=none, 1=start, 2=stop */
    int recorder_fps;
    char recorder_path[256];
    /* Sidecar to GMSG_STATE_BLOB / GMSG_RESTORE, never in the disk blob. */
    usize undo_bytes;
    _Alignas(16) unsigned char undo[GMSG_MAX_PAYLOAD];
    unsigned project_command_count;
    unsigned project_command_used;
    unsigned project_command_offsets[PROJECT_COMMAND_QUEUE_MAX];
    char project_command_buffer[PROJECT_COMMAND_BUFFER_MAX];
    u64 tick;
    int gen;
    usize bytes;
    _Alignas(16) unsigned char data[GMSG_MAX_PAYLOAD];
} GuestShared;
extern usize undo_save(App *, void *, usize);
extern int undo_load(App *, const void *, usize);

static struct {
    unsigned char *data;
    usize bytes;
} checkpoint_undo;

static void stage_clipboard(const char *text) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh || !text) return;
    usize n = cstr_nlen(text, sizeof(sh->clipboard));
    if (n == sizeof(sh->clipboard)) return;
    memcpy(sh->clipboard, text, n + 1);
    sh->clipboard_pending = 1;
}

static void stage_recorder_start(const char *path, int fps) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh || !path || !path[0]) return;
    usize n = cstr_nlen(path, sizeof(sh->recorder_path));
    if (n >= sizeof(sh->recorder_path)) return;
    memcpy(sh->recorder_path, path, n + 1);
    sh->recorder_fps = fps > 0 ? fps : 30;
    sh->recorder_cmd = 1;
}

static void stage_recorder_stop(void) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh) return;
    sh->recorder_cmd = 2;
}

static RecorderAPI guest_recorder = {
    .status = NULL,
    .start = stage_recorder_start,
    .stop = stage_recorder_stop,
};

_Static_assert(offsetof(ProjectView, tree_count) == PROJECT_META_PAGE_BYTES,
               "ProjectView tree section must begin on a 4096-byte page boundary");
_Static_assert(sizeof(ProjectView) <= PROJECT_VIEW_MAP_BYTES,
               "ProjectView must fit inside PROJECT_VIEW_MAP_BYTES");

enum {
    PROJECT_SWAP_META = 1u,
    PROJECT_SWAP_TREE = 2u,
    PROJECT_META_POOL_SLOTS = 256u,
    PROJECT_TREE_POOL_SLOTS = 32u,
    PROJECT_FD_MARKER = 'P',
};

typedef struct {
    u32 meta_slots;
    u32 tree_slots;
} ProjectPoolsMsg;

typedef struct {
    u32 flags;
    u32 meta_slot;
    u32 tree_slot;
    u32 reserved;
} ProjectSwapMsg;

static int ipc_send_fd(int socket_fd, int file_descriptor) {
    union {
        struct cmsghdr align;
        unsigned char bytes[CMSG_SPACE(sizeof(int))];
    } control = {0};
    char marker = PROJECT_FD_MARKER;
    struct iovec io = { .iov_base = &marker, .iov_len = 1 };
    struct msghdr message = {
        .msg_iov = &io,
        .msg_iovlen = 1,
        .msg_control = control.bytes,
        .msg_controllen = sizeof(control.bytes),
    };
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(header), &file_descriptor, sizeof(int));
    isize sent;
    do sent = sendmsg(socket_fd, &message, MSG_NOSIGNAL);
    while (sent < 0 && errno == EINTR);
    return sent == 1 ? 0 : -1;
}

static int ipc_recv_fd(int socket_fd) {
    union {
        struct cmsghdr align;
        unsigned char bytes[CMSG_SPACE(sizeof(int))];
    } control = {0};
    char marker = 0;
    struct iovec io = { .iov_base = &marker, .iov_len = 1 };
    struct msghdr message = {
        .msg_iov = &io,
        .msg_iovlen = 1,
        .msg_control = control.bytes,
        .msg_controllen = sizeof(control.bytes),
    };
    isize received;
    do received = recvmsg(socket_fd, &message, MSG_CMSG_CLOEXEC);
    while (received < 0 && errno == EINTR);
    if (received != 1) return -1;
    int bad = (marker != PROJECT_FD_MARKER) || (message.msg_flags & (MSG_TRUNC | MSG_CTRUNC));
    int fd = -1;
    for (struct cmsghdr *header = CMSG_FIRSTHDR(&message); header; header = CMSG_NXTHDR(&message, header)) {
        if (header->cmsg_level != SOL_SOCKET || header->cmsg_type != SCM_RIGHTS) {
            bad = 1;
            continue;
        }
        for (usize offset = 0; CMSG_LEN(offset + sizeof(int)) <= header->cmsg_len; offset += sizeof(int)) {
            int candidate;
            memcpy(&candidate, CMSG_DATA(header) + offset, sizeof(int));
            if (fd < 0) fd = candidate;
            else {
                close(candidate);
                bad = 1;
            }
        }
    }
    if (!bad && fd >= 0) return fd;
    if (fd >= 0) close(fd);
    return -1;
}

static unsigned char *guest_view_map = NULL;
static int guest_meta_ro_fd = -1;
static int guest_tree_ro_fd = -1;
static u32 guest_meta_slots = 0;
static u32 guest_tree_slots = 0;
static int accepting_request;

static void defer_project_request(const char *command) {
    GuestShared *shared = (GuestShared *)g_rt.crash_report;
    if (!accepting_request || !shared || !command || !*command) return;
    if (shared->project_command_count >= PROJECT_COMMAND_QUEUE_MAX) return;
    usize available = PROJECT_COMMAND_BUFFER_MAX - shared->project_command_used;
    if (available <= 1) return;
    usize length = cstr_nlen(command, available);
    if (length == 0 || length >= available) return;
    unsigned offset = shared->project_command_used;
    memcpy(shared->project_command_buffer + offset, command, length + 1);
    shared->project_command_offsets[shared->project_command_count++] = offset;
    shared->project_command_used = offset + (unsigned)(length + 1);
}

static ProjectAPI guest_project = { NULL, defer_project_request };

static void install_project_pools(int ipc_fd, const unsigned char *data, u32 length) {
    if (length != sizeof(ProjectPoolsMsg)) _exit(2);
    ProjectPoolsMsg msg;
    memcpy(&msg, data, sizeof(msg));
    int meta_fd = ipc_recv_fd(ipc_fd);
    int tree_fd = ipc_recv_fd(ipc_fd);
    if (meta_fd < 0 || tree_fd < 0 || msg.meta_slots == 0 || msg.tree_slots == 0) _exit(2);
    if (guest_meta_ro_fd >= 0) close(guest_meta_ro_fd);
    if (guest_tree_ro_fd >= 0) close(guest_tree_ro_fd);
    guest_meta_ro_fd = meta_fd;
    guest_tree_ro_fd = tree_fd;
    guest_meta_slots = msg.meta_slots;
    guest_tree_slots = msg.tree_slots;
    if (!guest_view_map) {
        void *reserved = mmap(NULL, PROJECT_VIEW_MAP_BYTES, PROT_READ,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (reserved == MAP_FAILED) _exit(2);
        guest_view_map = (unsigned char *)reserved;
        guest_project.view = (const ProjectView *)guest_view_map;
    }
    g_rt.host_api.project = &guest_project;
}

static void install_project_swap(const unsigned char *data, u32 length) {
    if (length != sizeof(ProjectSwapMsg) || !guest_view_map ||
        guest_meta_ro_fd < 0 || guest_tree_ro_fd < 0) _exit(2);
    ProjectSwapMsg msg;
    memcpy(&msg, data, sizeof(msg));
    if (msg.flags & PROJECT_SWAP_META) {
        if (msg.meta_slot >= guest_meta_slots) _exit(2);
        off_t offset = (off_t)msg.meta_slot * (off_t)PROJECT_META_PAGE_BYTES;
        if (mmap(guest_view_map, PROJECT_META_PAGE_BYTES, PROT_READ,
                 MAP_SHARED | MAP_FIXED, guest_meta_ro_fd, offset) == MAP_FAILED) _exit(2);
    }
    if (msg.flags & PROJECT_SWAP_TREE) {
        if (msg.tree_slot >= guest_tree_slots) _exit(2);
        off_t offset = (off_t)msg.tree_slot * (off_t)PROJECT_TREE_PAGE_BYTES;
        if (mmap(guest_view_map + PROJECT_META_PAGE_BYTES, PROJECT_TREE_PAGE_BYTES, PROT_READ,
                 MAP_SHARED | MAP_FIXED, guest_tree_ro_fd, offset) == MAP_FAILED) _exit(2);
    }
    g_rt.host_api.project = &guest_project;
}

typedef struct {
    int rw_fd;
    int ro_fd;
    unsigned char *rw_map;
    usize slot_bytes;
    unsigned slot_count;
    unsigned *slot_refs;
} PageSlotPool;

#ifdef USE_LIBTCC_JIT
static int page_pool_init(PageSlotPool *pool, const char *name, usize slot_bytes, unsigned slot_count) {
    if (pool->rw_fd >= 0) return 1;
    usize total_bytes = slot_bytes * slot_count;
    int rw_fd = memfd_create(name, MFD_CLOEXEC);
    if (rw_fd < 0 || ftruncate(rw_fd, (off_t)total_bytes) != 0) {
        if (rw_fd >= 0) close(rw_fd);
        return 0;
    }
    char proc_path[64];
    cstr_fmt(proc_path, sizeof proc_path, "/proc/self/fd/%d", rw_fd);
    int ro_fd = open(proc_path, O_RDONLY | O_CLOEXEC);
    if (ro_fd < 0) {
        close(rw_fd);
        return 0;
    }
    void *mapped = mmap(NULL, total_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, rw_fd, 0);
    unsigned *refs = (unsigned *)os_mem_calloc(slot_count, sizeof(unsigned));
    if (mapped == MAP_FAILED || !refs) {
        if (mapped != MAP_FAILED) munmap(mapped, total_bytes);
        os_mem_free(refs);
        close(ro_fd);
        close(rw_fd);
        return 0;
    }
    pool->rw_fd = rw_fd;
    pool->ro_fd = ro_fd;
    pool->rw_map = (unsigned char *)mapped;
    pool->slot_bytes = slot_bytes;
    pool->slot_count = slot_count;
    pool->slot_refs = refs;
    return 1;
}

static void page_pool_shutdown(PageSlotPool *pool) {
    if (pool->rw_map) munmap(pool->rw_map, pool->slot_bytes * pool->slot_count);
    os_mem_free(pool->slot_refs);
    if (pool->ro_fd >= 0) close(pool->ro_fd);
    if (pool->rw_fd >= 0) close(pool->rw_fd);
    pool->rw_fd = -1;
    pool->ro_fd = -1;
    pool->rw_map = NULL;
    pool->slot_refs = NULL;
    pool->slot_count = 0;
}
#else
static void page_pool_shutdown(PageSlotPool *pool) { (void)pool; }
#endif

#ifdef USE_LIBTCC_JIT
static int page_pool_alloc(PageSlotPool *pool, const void *source, usize copy_bytes, unsigned *out_slot) {
    if (!pool || pool->rw_fd < 0 || copy_bytes > pool->slot_bytes) return 0;
    for (unsigned slot = 0; slot < pool->slot_count; ++slot) {
        if (pool->slot_refs[slot] == 0) {
            unsigned char *destination = pool->rw_map + (usize)slot * pool->slot_bytes;
            memcpy(destination, source, copy_bytes);
            if (copy_bytes < pool->slot_bytes) {
                memset(destination + copy_bytes, 0, pool->slot_bytes - copy_bytes);
            }
            pool->slot_refs[slot] = 1;
            *out_slot = slot;
            return 1;
        }
    }
    return 0;
}

static void page_pool_retain(PageSlotPool *pool, unsigned slot) {
    if (pool && pool->slot_refs && slot < pool->slot_count) pool->slot_refs[slot]++;
}
#endif

static void page_pool_release(PageSlotPool *pool, unsigned slot) {
    if (!pool || !pool->slot_refs || slot >= pool->slot_count || pool->slot_refs[slot] == 0) return;
    if (--pool->slot_refs[slot] == 0) {
#if defined(__linux__) && defined(FALLOC_FL_PUNCH_HOLE)
        fallocate(pool->rw_fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE,
                  (off_t)slot * (off_t)pool->slot_bytes, (off_t)pool->slot_bytes);
#endif
    }
}

/* Each ring slot owns a reference, so truncating the input ring and writing
   a branch replaces exactly the corresponding versions. Pin the checkpoint
   independently: its own input can age out while the entire tail still fits. */
typedef struct {
    unsigned refs;
    u64 revision;
    u64 tree_revision;
    unsigned meta_slot;
    unsigned tree_slot;
} ProjectVersion;

static struct {
    PageSlotPool meta_pool;
    PageSlotPool tree_pool;
    unsigned char *host_view_map;
    unsigned host_mapped_meta_slot;
    unsigned host_mapped_tree_slot;
    int host_view_bound;
    ProjectVersion *initial, *checkpoint, *cursor, *latest;
    struct { u64 tick; ProjectVersion *version; } ring[INPUT_HISTORY_MAX];
    int pools_sent;
    int sent;
    u64 sent_revision;
    u64 sent_tree_revision;
    unsigned sent_meta_slot;
    unsigned sent_tree_slot;
} projects = {
    .meta_pool = { .rw_fd = -1, .ro_fd = -1 },
    .tree_pool = { .rw_fd = -1, .ro_fd = -1 },
};

static void host_sync_view_map(const ProjectVersion *version) {
    if (!version || projects.meta_pool.ro_fd < 0 || projects.tree_pool.ro_fd < 0) return;
    if (!projects.host_view_map) {
        void *reserved = mmap(NULL, PROJECT_VIEW_MAP_BYTES, PROT_READ,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (reserved == MAP_FAILED) return;
        projects.host_view_map = (unsigned char *)reserved;
        projects.host_view_bound = 0;
    }
    if (!projects.host_view_bound || projects.host_mapped_meta_slot != version->meta_slot) {
        off_t offset = (off_t)version->meta_slot * (off_t)PROJECT_META_PAGE_BYTES;
        if (mmap(projects.host_view_map, PROJECT_META_PAGE_BYTES, PROT_READ,
                 MAP_SHARED | MAP_FIXED, projects.meta_pool.ro_fd, offset) != MAP_FAILED) {
            projects.host_mapped_meta_slot = version->meta_slot;
        }
    }
    if (!projects.host_view_bound || projects.host_mapped_tree_slot != version->tree_slot) {
        off_t offset = (off_t)version->tree_slot * (off_t)PROJECT_TREE_PAGE_BYTES;
        if (mmap(projects.host_view_map + PROJECT_META_PAGE_BYTES, PROJECT_TREE_PAGE_BYTES, PROT_READ,
                 MAP_SHARED | MAP_FIXED, projects.tree_pool.ro_fd, offset) != MAP_FAILED) {
            projects.host_mapped_tree_slot = version->tree_slot;
        }
    }
    projects.host_view_bound = 1;
}

static void bind_version(ProjectVersion **slot, ProjectVersion *version) {
    if (version) version->refs++;
    if (*slot && !--(*slot)->refs) {
        page_pool_release(&projects.meta_pool, (*slot)->meta_slot);
        page_pool_release(&projects.tree_pool, (*slot)->tree_slot);
        os_mem_free(*slot);
    }
    *slot = version;
    if (slot == &projects.cursor && version) host_sync_view_map(version);
}

const ProjectView *host_project_view(void) {
    if (!projects.cursor) return NULL;
    host_sync_view_map(projects.cursor);
    return projects.host_view_bound ? (const ProjectView *)projects.host_view_map : NULL;
}

int host_project_needs_redraw(void) {
#ifdef USE_LIBTCC_JIT
    if (!projects.initial) return 0;
    const ProjectView *v = project_current();
    return v && (!projects.cursor || projects.cursor->revision != v->revision);
#else
    return 0;
#endif
}

#ifdef USE_LIBTCC_JIT
static ProjectVersion *latest_version(void) {
    const ProjectView *view = project_current();
    if (!view) return NULL;
    if (projects.latest && projects.latest->revision == view->revision) return projects.latest;
    if (projects.cursor && projects.cursor->revision == view->revision) return projects.cursor;
    if (!page_pool_init(&projects.meta_pool, "fastc-project-meta",
                        PROJECT_META_PAGE_BYTES, PROJECT_META_POOL_SLOTS) ||
        !page_pool_init(&projects.tree_pool, "fastc-project-tree",
                        PROJECT_TREE_PAGE_BYTES, PROJECT_TREE_POOL_SLOTS)) {
        return NULL;
    }

    unsigned meta_slot = 0;
    unsigned tree_slot = 0;
    if (!page_pool_alloc(&projects.meta_pool, view, sizeof(ProjectViewMetaLayout), &meta_slot))
        return NULL;

    ProjectVersion *reuse_source = projects.latest ? projects.latest : projects.cursor;
    if (reuse_source && reuse_source->tree_revision == view->tree_revision) {
        tree_slot = reuse_source->tree_slot;
        page_pool_retain(&projects.tree_pool, tree_slot);
    } else {
        const unsigned char *tree_source = (const unsigned char *)view + PROJECT_META_PAGE_BYTES;
        usize tree_copy_bytes = sizeof(ProjectView) - PROJECT_META_PAGE_BYTES;
        if (!page_pool_alloc(&projects.tree_pool, tree_source, tree_copy_bytes, &tree_slot)) {
            page_pool_release(&projects.meta_pool, meta_slot);
            return NULL;
        }
    }

    ProjectVersion *version = (ProjectVersion *)os_mem_alloc(sizeof(*version));
    if (!version) {
        page_pool_release(&projects.meta_pool, meta_slot);
        page_pool_release(&projects.tree_pool, tree_slot);
        return NULL;
    }
    *version = (ProjectVersion){
        .refs = 0,
        .revision = view->revision,
        .tree_revision = view->tree_revision,
        .meta_slot = meta_slot,
        .tree_slot = tree_slot,
    };
    bind_version(&projects.latest, version);
    return version;
}
#endif

static char runner_schema[65537];
static struct {
    char schema[65537];
    u64 tick;
    int gen;
    usize bytes;
    unsigned char *pair, *data, *previous;
    usize capacity;
    int adjacent;
} committed;

static void stage_state(u64 tick) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh || g_rt.app_state_sz > sizeof(sh->data)) _exit(2);
    memcpy(sh->data, g_rt.app_state, g_rt.app_state_sz);
    sh->bytes = g_rt.app_state_sz;
    sh->gen = g_rt.active_gen;
    sh->tick = tick;
}

static int commit_stage(u64 tick, int new_schema) {
    const GuestShared *sh = (const GuestShared *)g_rt.crash_report;
    if (!sh || sh->tick != tick || sh->gen != g_rt.active_gen || !sh->bytes ||
        sh->bytes > sizeof(sh->data) || (!new_schema && sh->bytes != committed.bytes)) return 0;
    /* Rotate buffers rather than copy a second time. A new activation or
       recovery starts a baseline, not an adjacent simulation step. */
    if (sh->bytes > committed.capacity) {
        unsigned char *pair = os_mem_alloc(2 * sh->bytes);
        if (!pair) return 0;
        os_mem_free(committed.pair);
        committed.pair = pair;
        committed.data = pair;
        committed.previous = pair + sh->bytes;
        committed.capacity = sh->bytes;
    }
    committed.adjacent = !new_schema && tick == committed.tick + 1;
    unsigned char *tmp = committed.previous;
    committed.previous = committed.data;
    committed.data = tmp;
    if (new_schema) s8_copy_z(s8_from_cstr(runner_schema), committed.schema, sizeof committed.schema);
    committed.tick = tick;
    committed.gen = sh->gen;
    committed.bytes = sh->bytes;
    memcpy(committed.data, sh->data, committed.bytes);
    return 1;
}

const unsigned char *host_previous_state(void) {
    return committed.adjacent ? committed.previous : NULL;
}

int host_committed_view(const char **schema, const void **state, usize *bytes, u64 *tick, int *gen) {
    if (!committed.bytes) return 0;
    *schema = committed.schema;
    *state = committed.data;
    *bytes = committed.bytes;
    *tick = committed.tick;
    *gen = committed.gen;
    return 1;
}

/* ================= CrashReport writer (Guest side, async-signal-safe-ish) ================= */
static void crash_begin_write(void) {
    CrashReport *cr = g_rt.crash_report;
    if (!cr) return;
    __atomic_fetch_add(&cr->seq, 1, __ATOMIC_SEQ_CST);
}
static void crash_end_write(void) {
    CrashReport *cr = g_rt.crash_report;
    if (!cr) return;
    __atomic_fetch_add(&cr->seq, 1, __ATOMIC_SEQ_CST);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

static void crash_copy_str(char *dst, usize cap, const char *src) {
    if (!dst || cap == 0) return;
    usize i = 0;
    if (src) for (; src[i] && i + 1 < cap; i++) dst[i] = src[i];
    dst[i] = '\0';
}

static void crash_populate_regions(CrashReport *cr) {
    cr->gen         = (u32)g_rt.active_gen;
    cr->tick        = g_rt.committed_tick + 1;
    cr->state_addr  = (u64)(uptr)g_rt.app_state;
    cr->state_bytes = (u64)g_rt.app_state_sz;
    cr->app_addr    = (u64)(uptr)&g_rt.app;
    cr->app_bytes   = (u64)sizeof(g_rt.app);
    cr->arena_addr  = (u64)(uptr)g_rt.frame_arena.base;
    cr->arena_bytes = (u64)g_rt.frame_arena.cap;
}

void crash_report_write_bounds_ex(const char *file, int line, const char *func, const char *msg,
                                  u64 fault_addr, u64 access_size,
                                  u64 region_lo, u64 region_hi,
                                  const CrashFrame *frames, int frame_count) {
    CrashReport *cr = g_rt.crash_report;
    if (!cr) return;
    crash_begin_write();
    cr->kind = 1;
    cr->sig = 0;
    cr->si_code = 0;
    cr->line = line;
    crash_copy_str(cr->file, sizeof(cr->file), file);
    crash_copy_str(cr->func, sizeof(cr->func), func);
    crash_copy_str(cr->msg, sizeof(cr->msg), msg);
    cr->fault_addr  = fault_addr;
    cr->access_size = access_size;
    cr->region_lo   = region_lo;
    cr->region_hi   = region_hi;
    crash_populate_regions(cr);
    cr->frame_count = 0;
    if (frames && frame_count > 0) {
        int n = frame_count < CRASH_BT_MAX ? frame_count : CRASH_BT_MAX;
        memcpy(cr->frames, frames, (usize)n * sizeof(CrashFrame));
        cr->frame_count = n;
    }
    extern int guest_bt_snapshot(char out[][128], int max);
    cr->bt_count = guest_bt_snapshot(cr->bt, CRASH_BT_MAX);
    cr->magic = CRASH_REPORT_MAGIC;
    crash_end_write();
}

void crash_report_write_bounds(const char *file, int line, const char *func, const char *msg) {
    crash_report_write_bounds_ex(file, line, func, msg, 0, 0, 0, 0, NULL, 0);
}

static const char *signal_name_safe(int sig) {
    switch (sig) {
        case SIGSEGV: return "SIGSEGV (segmentation fault)";
        case SIGBUS:  return "SIGBUS (bus error)";
        case SIGABRT: return "SIGABRT (aborted)";
        case SIGFPE:  return "SIGFPE (arithmetic exception)";
        case SIGILL:  return "SIGILL (illegal instruction or bounds trap)";
        default:      return "fatal signal";
    }
}

static void record_signal_frame(CrashFrame *cf, uptr pc, uptr mod_load,
                                uptr mod_lo, uptr mod_hi) {
    cf->raw_pc = (u64)pc;
    cf->func[0] = '\0';
    cf->file[0] = '\0';
    cf->line = 0;
    if (mod_hi > mod_lo && pc >= mod_lo && pc < mod_hi) {
        cf->is_module = 1;
        cf->module_offset = (u64)(pc - mod_load);
    } else {
        cf->is_module = 0;
        cf->module_offset = 0;
    }
}

static void guest_fatal_sigaction(int sig, siginfo_t *si, void *uctx) {
    CrashReport *cr = g_rt.crash_report;
    if (cr) {
        uptr mod_load = g_rt.guest_mod_load;
        uptr mod_lo   = g_rt.guest_mod_lo;
        uptr mod_hi   = g_rt.guest_mod_hi;
        uptr rip = 0, rbp = 0;
#if defined(__linux__) && defined(__x86_64__)
        if (uctx) {
            const ucontext_t *uc = (const ucontext_t *)uctx;
            rip = (uptr)uc->uc_mcontext.gregs[REG_RIP];
            rbp = (uptr)uc->uc_mcontext.gregs[REG_RBP];
        }
#else
        (void)uctx;
#endif
        crash_begin_write();
        cr->kind = (sig == SIGBUS) ? 3 : (sig == SIGABRT) ? 4 : (sig == SIGFPE) ? 5 : (sig == SIGILL) ? 6 : 2;
        cr->sig = sig;
        cr->si_code = si ? si->si_code : 0;
        cr->line = 0;
        crash_copy_str(cr->file, sizeof(cr->file), g_rt.app_c_path);
        crash_copy_str(cr->func, sizeof(cr->func), "signal");
        crash_copy_str(cr->msg, sizeof(cr->msg), signal_name_safe(sig));
        cr->fault_addr = si ? (u64)(uptr)si->si_addr : 0;
        cr->access_size = 0;
        cr->region_lo = 0;
        cr->region_hi = 0;
        crash_populate_regions(cr);
        cr->frame_count = 0;
        cr->bt_count = 0;
        if (rip) {
            record_signal_frame(&cr->frames[0], rip, mod_load, mod_lo, mod_hi);
            cr->frame_count = 1;
        }
        cr->magic = CRASH_REPORT_MAGIC;
        /* Commit frame 0 BEFORE walking callers in case RBP is corrupt. */
        crash_end_write();

        void **frame = (void **)rbp;
        for (int i = 0; frame && i < CRASH_BT_MAX - 1 && cr->frame_count < CRASH_BT_MAX; i++) {
            uptr faddr = (uptr)frame;
            if (faddr < 4096 || (faddr & (sizeof(void *) - 1)) != 0) break;
            uptr next = (uptr)frame[0];
            uptr ret  = (uptr)frame[1];
            if (ret > 1) {
                crash_begin_write();
                record_signal_frame(&cr->frames[cr->frame_count], ret - 1, mod_load, mod_lo, mod_hi);
                cr->frame_count++;
                crash_end_write();
            }
            if (!next || (next & (sizeof(void *) - 1)) != 0) break;
            uptr step = next - faddr;
            if (step < 2 * sizeof(void *) || step > 65536) break;
            frame = (void **)next;
        }
    }
    fastc_prof_emergency_flush();
    _exit(GUEST_EXIT_CRASH);
}

void crash_report_write_signal(int sig) { guest_fatal_sigaction(sig, NULL, NULL); }

static unsigned char g_guest_altstack[32768];

void guest_install_crash_handlers(void) {
    stack_t ss;
    ss.ss_sp = g_guest_altstack;
    ss.ss_size = sizeof(g_guest_altstack);
    ss.ss_flags = 0;
    sigaltstack(&ss, NULL);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = guest_fatal_sigaction;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
}

/* ================= IPC framing ================= */
static int ipc_write_all(int fd, const void *buf, usize len) {
    const unsigned char *p = (const unsigned char *)buf;
    while (len > 0) {
        isize n = send(fd, p, len, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        p += (usize)n;
        len -= (usize)n;
    }
    return 0;
}

static int ipc_read_all(int fd, void *buf, usize len) {
    unsigned char *p = (unsigned char *)buf;
    while (len > 0) {
        isize n = read(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1; /* EOF */
        p += (usize)n;
        len -= (usize)n;
    }
    return 0;
}

static int ipc_send(int fd, u32 type, const void *payload, u32 len) {
    u32 hdr[2];
    hdr[0] = type;
    hdr[1] = len;
    if (ipc_write_all(fd, hdr, sizeof(hdr)) < 0) return -1;
    if (len > 0 && ipc_write_all(fd, payload, len) < 0) return -1;
    return 0;
}

static int ipc_recv(int fd, u32 *type_out, unsigned char **payload_out, u32 *len_out) {
    u32 hdr[2];
    if (ipc_read_all(fd, hdr, sizeof(hdr)) < 0) return -1;
    if (hdr[1] > GMSG_MAX_PAYLOAD) return -1;
    unsigned char *buf = NULL;
    if (hdr[1] > 0) {
        buf = (unsigned char *)os_mem_alloc((usize)hdr[1] + 1);
        if (!buf) return -1;
        if (ipc_read_all(fd, buf, hdr[1]) < 0) {
            os_mem_free(buf);
            return -1;
        }
    }
    if (buf) buf[hdr[1]] = 0;
    *type_out = hdr[0];
    *payload_out = buf;
    *len_out = hdr[1];
    return 0;
}

/* ================= DrawStream command serialization ================= */
static int wire_cmd_pack(WireCmd *w, const DrawCmd *cmd, const DrawStream *ds) {
    memset(w, 0, sizeof(*w));
    w->type = cmd->type;
    switch (cmd->type) {
        case DRAW_CMD_CLIP:
            w->u.rect.x = cmd->u.clip.rect.x;
            w->u.rect.y = cmd->u.clip.rect.y;
            w->u.rect.w = cmd->u.clip.rect.w;
            w->u.rect.h = cmd->u.clip.rect.h;
            w->u.rect.rgba = 0;
            return 1;
        case DRAW_CMD_RECT:
            w->u.rect.x = cmd->u.rect.rect.x;
            w->u.rect.y = cmd->u.rect.rect.y;
            w->u.rect.w = cmd->u.rect.rect.w;
            w->u.rect.h = cmd->u.rect.rect.h;
            w->u.rect.rgba = ((u32)cmd->u.rect.color.r | ((u32)cmd->u.rect.color.g << 8) |
                              ((u32)cmd->u.rect.color.b << 16) | ((u32)cmd->u.rect.color.a << 24));
            return 1;
        case DRAW_CMD_TEXT:
            (void)ds;
            w->u.text.font_tag = cmd->u.text.font_tag;
            w->u.text.x = cmd->u.text.pos.x;
            w->u.text.y = cmd->u.text.pos.y;
            w->u.text.rgba = ((u32)cmd->u.text.color.r | ((u32)cmd->u.text.color.g << 8) |
                              ((u32)cmd->u.text.color.b << 16) | ((u32)cmd->u.text.color.a << 24));
            w->u.text.str_len = cmd->u.text.text_len;
            return 1;
        case DRAW_CMD_SDF: {
            const mu_SDFRect *r = &cmd->u.sdf.rect;
            w->u.sdf.x = r->x;
            w->u.sdf.y = r->y;
            w->u.sdf.w = r->w;
            w->u.sdf.h = r->h;
            for (int i = 0; i < 4; ++i) {
                mu_Color c = r->colors[i];
                w->u.sdf.rgba[i] = c.r | ((u32)c.g << 8) | ((u32)c.b << 16) | ((u32)c.a << 24);
                w->u.sdf.radii[i] = r->radii[i];
            }
            w->u.sdf.border = r->border;
            w->u.sdf.softness = r->softness;
            return 1;
        }
        case DRAW_CMD_ICON:
            w->u.icon.x = cmd->u.icon.rect.x;
            w->u.icon.y = cmd->u.icon.rect.y;
            w->u.icon.w = cmd->u.icon.rect.w;
            w->u.icon.h = cmd->u.icon.rect.h;
            w->u.icon.icon_id = cmd->u.icon.id;
            w->u.icon.rgba = ((u32)cmd->u.icon.color.r | ((u32)cmd->u.icon.color.g << 8) |
                              ((u32)cmd->u.icon.color.b << 16) | ((u32)cmd->u.icon.color.a << 24));
            return 1;
        default: return 0;
    }
}

/* Serialize Guest DrawStream commands + FrameOutput into a FRAME payload. */
static int build_frame_payload(const FrameOutput *out, unsigned char **out_buf, u32 *out_len) {
    usize cap = sizeof(FrameWireHeader) + 64 * 1024;
    unsigned char *buf = (unsigned char *)os_mem_alloc(cap);
    if (!buf) return -1;

    FrameWireHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    pthread_mutex_lock(&g_rt.clang_mu);
    hdr.clang_done = g_rt.clang_done;
    hdr.clang_gen = g_rt.clang_gen;
    hdr.clang_warns = g_rt.clang_warns;
    hdr.clang_errs = g_rt.clang_errs;
    pthread_mutex_unlock(&g_rt.clang_mu);
    hdr.did_draw = out->did_draw;
    hdr.want_continuous_redraw = out->want_continuous_redraw;
    hdr.want_hand_cursor = out->want_hand_cursor;
    hdr.font_px = out->font_px;
    hdr.window_width = out->window_size.x;
    hdr.window_height = out->window_size.y;
    hdr.copy_toast_timer = out->copy_toast_timer;
    hdr.copy_toast_x = out->copy_toast_pos.x;
    hdr.copy_toast_y = out->copy_toast_pos.y;
    hdr.title_len = out->window_title ? (u32)(usize)cstr_len(out->window_title) + 1 : 0;
    hdr.tooltip_len = out->tooltip_text ? (u32)(usize)cstr_len(out->tooltip_text) + 1 : 0;

    usize initial = sizeof(hdr) + (usize)hdr.title_len + hdr.tooltip_len;
    if (initial > cap) {
        unsigned char *grown = os_mem_realloc(buf, initial);
        if (!grown) {
            os_mem_free(buf);
            return -1;
        }
        buf = grown;
        cap = initial;
    }
    usize off = sizeof(hdr);
    if (hdr.title_len) {
        memcpy(buf + off, out->window_title, hdr.title_len);
        off += hdr.title_len;
    }
    if (hdr.tooltip_len) {
        memcpy(buf + off, out->tooltip_text, hdr.tooltip_len);
        off += hdr.tooltip_len;
    }

    const DrawStream *ds = &g_rt.draw_stream;
    u32 ncmd = 0;
    for (u32 i = 0; i < ds->cmd_count; ++i) {
        const DrawCmd *cmd = &ds->cmds[i];
        WireCmd w;
        if (!wire_cmd_pack(&w, cmd, ds)) continue;
        const char *str = (cmd->type == DRAW_CMD_TEXT) ? draw_stream_text_str(ds, cmd) : NULL;
        usize text_bytes = (cmd->type == DRAW_CMD_TEXT) ? ((usize)cmd->u.text.text_len + 1u) : 0u;
        usize needed = off + sizeof(WireCmd) + text_bytes;
        if (needed > cap) {
            usize ncap = cap * 2;
            while (ncap < needed) ncap *= 2;
            unsigned char *nb = (unsigned char *)os_mem_realloc(buf, ncap);
            if (!nb) {
                os_mem_free(buf);
                return -1;
            }
            buf = nb;
            cap = ncap;
        }
        memcpy(buf + off, &w, sizeof(w));
        off += sizeof(w);
        if (text_bytes) {
            if (cmd->u.text.text_len > 0) memcpy(buf + off, str, cmd->u.text.text_len);
            buf[off + cmd->u.text.text_len] = '\0';
            off += text_bytes;
        }
        ncmd++;
    }

    hdr.cmd_count = ncmd;
    memcpy(buf, &hdr, sizeof(hdr));
    *out_buf = buf;
    *out_len = (u32)off;
    return 0;
}

/* ================= Guest main loop ================= */
static void send_status(int fd, const char *line) {
    ipc_send(fd, GMSG_STATUS, line, (u32)(usize)cstr_len(line));
}

int guest_run(int ipc_fd, int crash_fd, const char *app_dir) {
    g_rt.is_guest = 1;
    g_rt.guest_ipc_fd = ipc_fd;
    {
        const char *prof_env = getenv("FASTC_PROF_PATH");
        if (prof_env && *prof_env) fastc_prof_attach(prof_env, "fastc_guest", "Guest");
    }
    cstr_fmt(g_rt.app_dir, sizeof(g_rt.app_dir), "%s", app_dir);
    cstr_fmt(g_rt.app_c_path, sizeof(g_rt.app_c_path), "%s/app.c", app_dir);
    cstr_fmt(g_rt.app_state_path, sizeof(g_rt.app_state_path), "%s/app_state.h", app_dir);
    g_rt.use_bounds = 1;
    g_rt.win_w = 1280;
    g_rt.win_h = 800;
    /* Load the same font metrics as the windowed Host, without creating GL.
       Otherwise layout uses the fallback width while Host draws real glyphs. */
    g_rt.headless = 1;
    if (!backend_init(1, g_rt.win_w, g_rt.win_h)) return 1;
    g_rt.status_path = "/tmp/fastc-guest.log";
    g_rt.status_fp = fopen(g_rt.status_path, "w");
    memset(&g_rt.prev_input, 0, sizeof(g_rt.prev_input));
    g_rt.has_prev_input = 0;

    /* CrashReport mapping */
    if (crash_fd >= 0) {
        void *m = mmap(NULL, sizeof(GuestShared), PROT_READ | PROT_WRITE, MAP_SHARED, crash_fd, 0);
        if (m != MAP_FAILED) g_rt.crash_report = (CrashReport *)m;
    }
    guest_install_crash_handlers();

    pthread_mutex_init(&g_rt.clang_mu, NULL);
    platform_init_app_extensions();
    jit_host_init_arenas();
    jit_host_init_host_api();
    g_rt.host_api.set_clipboard = stage_clipboard;
    if (g_rt.crash_report) {
        guest_recorder.status = &((GuestShared *)g_rt.crash_report)->recorder_status;
        g_rt.host_api.recorder = &guest_recorder;
    }
    /* Guest audio is forwarded to the Host (which owns the device):
       replace local tone/push with IPC-emitting shims. */
    {
        extern i32 guest_audio_tone_fwd(f32 freq, i32 ms, f32 vol);
        extern i32 guest_audio_push_fwd(const f32 *s, i32 frames, i32 ch);
        g_rt.host_api.audio_tone = guest_audio_tone_fwd;
        g_rt.host_api.audio_push = guest_audio_push_fwd;
    }
    /* Guest never trusts HostAPI file paths from Host; saves stay Guest-local
       under app_dir/.save via host_api (same code as in-process mode). */

#ifdef USE_LIBTCC_JIT
    u32 first_type, first_len;
    unsigned char *schema = NULL;
    if (ipc_recv(ipc_fd, &first_type, &schema, &first_len) < 0) _exit(2);
    if (first_type == GMSG_PROJECT_POOLS) {
        install_project_pools(ipc_fd, schema, first_len);
        os_mem_free(schema);
        if (ipc_recv(ipc_fd, &first_type, &schema, &first_len) < 0) _exit(2);
    }
    if (first_type == GMSG_PROJECT) {
        install_project_swap(schema, first_len);
        os_mem_free(schema);
        if (ipc_recv(ipc_fd, &first_type, &schema, &first_len) < 0) _exit(2);
    }
    if (first_type != GMSG_MODULE || !first_len) _exit(2);
    int module_fd = module_receive(ipc_fd);
    char err[1024] = "module receive failed", status[1152];
    if (module_fd < 0 || !jit_activate_module(module_fd, (char *)schema, 1, err, sizeof(err))) {
        cstr_fmt(status, sizeof(status), "ERR guest_activation_failed: %s", err);
        send_status(ipc_fd, status);
        _exit(2);
    }
    os_mem_free(schema);
    stage_state(0);
    cstr_fmt(status, sizeof(status), "COMPILE_OK gen=%d state_bytes=%llu headless=1 guest=1", g_rt.active_gen, (u64)g_rt.app_state_sz);
    send_status(ipc_fd, status);
    platform_emit_status(status);
#else
    send_status(ipc_fd, "ERR modules_disabled");
    return 2;
#endif

    FrameInput cur;
    memset(&cur, 0, sizeof(cur));
    int have_cur = 0;

    for (;;) {
        u32 type = 0, len = 0;
        unsigned char *payload = NULL;
        if (ipc_recv(ipc_fd, &type, &payload, &len) < 0) break; /* Host gone */

        switch (type) {
            case GMSG_PROJECT_POOLS:
                install_project_pools(ipc_fd, payload, len);
                break;
            case GMSG_PROJECT:
                if (!g_rt.host_api.project) _exit(2);
                install_project_swap(payload, len);
                break;
            case GMSG_PREFILL: {
                if (len >= sizeof(FrameInput)) {
                    memcpy(&cur, payload, sizeof(FrameInput));
                    have_cur = 1;
                }
                break;
            }
            case GMSG_STEP: {
                if (!have_cur) {
                    FrameInput z;
                    memset(&z, 0, sizeof(z));
                    cur = z;
                    have_cur = 1;
                }
                InputPrev prev = g_rt.has_prev_input ? (InputPrev)&g_rt.prev_input : NULL;
                int crashed = 0;
                if (getenv("FASTC_GUEST_DEBUG")) fprintf(stderr, "[guest] step in\n");
                if (g_rt.host_api.project) {
                    GuestShared *shared = (GuestShared *)g_rt.crash_report;
                    shared->project_command_count = 0;
                    shared->project_command_used = 0;
                    accepting_request = 1;
                }
                ((GuestShared *)g_rt.crash_report)->clipboard_pending = 0;
                ((GuestShared *)g_rt.crash_report)->recorder_cmd = 0;
                fastc_prof_begin("guest_step");
#ifdef USE_LIBTCC_JIT
                plugins_tick_all(&g_rt.host_api);
#endif
                FrameOutput out = jit_safe_step(cur, prev, &crashed);
                fastc_prof_end();
                accepting_request = 0;
                if (getenv("FASTC_GUEST_DEBUG")) fprintf(stderr, "[guest] step done crashed=%d did_draw=%d\n", crashed, out.did_draw);
                /* Never publish a commit for a trapped/rolled-back step. */
                if (crashed) {
                    fastc_prof_emergency_flush();
                    _exit(GUEST_EXIT_CRASH);
                }
                probe_fire_all(&cur, prev, g_rt.committed_tick + 1);
                unsigned char *fb = NULL;
                u32 flen = 0;
                if (getenv("FASTC_GUEST_DEBUG")) fprintf(stderr, "[guest] building frame\n");
                fastc_prof_begin("build_frame_payload");
                int build_rc = build_frame_payload(&out, &fb, &flen);
                fastc_prof_end();
                if (build_rc == 0) {
                    if (getenv("FASTC_GUEST_DEBUG")) fprintf(stderr, "[guest] frame built len=%u sending\n", flen);
                    stage_state(g_rt.committed_tick + 1);
                    ipc_send(ipc_fd, GMSG_FRAME, fb, flen);
                    if (getenv("FASTC_GUEST_DEBUG")) fprintf(stderr, "[guest] frame sent\n");
                    os_mem_free(fb);
                } else {
                    ipc_send(ipc_fd, GMSG_FRAME, NULL, 0);
                }
                input_commit_frame(&cur);
                g_rt.committed_tick++;
                break;
            }
#ifdef USE_LIBTCC_JIT
            case GMSG_AUX_PLUGIN: {
                int fd = module_receive(ipc_fd);
                if (fd < 0) _exit(2);
                char line[1200];
                err[0] = 0;
                if (!payload || len <= sizeof(AuxPluginMsgHeader)) {
                    close(fd);
                    cstr_fmt(line, sizeof(line), "ERR invalid_aux_plugin_msg\n");
                } else {
                    AuxPluginMsgHeader hdr;
                    memcpy(&hdr, payload, sizeof(hdr));
                    hdr.name[sizeof(hdr.name) - 1] = '\0';
                    hdr.dir[sizeof(hdr.dir) - 1] = '\0';
                    const char *schema_text = (const char *)(payload + sizeof(hdr));
                    int gen = 0, migrated = 0;
                    usize bytes = 0;
                    if (plugins_activate_slot(hdr.slot, hdr.name, hdr.dir, fd, schema_text,
                                              hdr.is_reload, &g_rt.host_api,
                                              &gen, &bytes, &migrated, err, sizeof(err))) {
                        if (hdr.is_reload) fastc_invalidate_ui_cache(&g_rt.app);
                        cstr_fmt(line, sizeof(line), "OK plugin=%s slot=%d gen=%d state_migrated=%d state_bytes=%zu\n", hdr.name, hdr.slot, gen, migrated, bytes);
                    } else {
                        cstr_fmt(line, sizeof(line), "ERR aux_activation_failed plugin=%s %s\n", hdr.name, err);
                    }
                }
                ipc_send(ipc_fd, GMSG_REPLY, line, (u32)(usize)cstr_len(line));
                break;
            }
            case GMSG_AUX_UNLOAD: {
                char line[128];
                if (!payload || len != sizeof(i32)) {
                    cstr_fmt(line, sizeof(line), "ERR invalid_aux_unload_msg\n");
                } else {
                    i32 slot = 0;
                    memcpy(&slot, payload, sizeof(slot));
                    if (plugins_unload_slot((int)slot)) {
                        fastc_invalidate_ui_cache(&g_rt.app);
                        cstr_fmt(line, sizeof(line), "OK unloaded slot=%d\n", (int)slot);
                    } else {
                        cstr_fmt(line, sizeof(line), "ERR aux_slot_not_active slot=%d\n", (int)slot);
                    }
                }
                ipc_send(ipc_fd, GMSG_REPLY, line, (u32)(usize)cstr_len(line));
                break;
            }
            case GMSG_MODULE:
            case GMSG_PROBE_MODULE: {
                int fd = module_receive(ipc_fd);
                if (fd < 0) _exit(2);
                char line[1200];
                err[0] = 0;
                if (type == GMSG_MODULE) {
                    u64 start = platform_now_ns();
                    if (jit_activate_module(fd, (char *)payload, 0, err, sizeof(err))) {
                        stage_state(g_rt.committed_tick);
                        undo_load(&g_rt.app, NULL, 0);
                        /* Probe code embeds the previous AppState layout. */
                        for (int i = 0; i < PROBE_SLOTS; i++) probe_clear(i);
                        cstr_fmt(line, sizeof(line), "OK gen=%d cached=0 bounds=%d state_migrated=1 migrate_ms=%.2f state_bytes=%llu repro_fixed=0\n", g_rt.active_gen, g_rt.use_bounds, (platform_now_ns()-start)/1e6, (u64)g_rt.app_state_sz);
                    } else cstr_fmt(line, sizeof(line), "ERR activation_failed kept_gen=%d %s\n", g_rt.active_gen, err);
                } else {
                    i32 args[2];
                    if (len != sizeof(args)) {
                        close(fd);
                        _exit(2);
                    }
                    memcpy(args, payload, sizeof(args));
                    if (probe_install_module(args[0], args[1], fd, err, sizeof(err)))
                        cstr_fmt(line, sizeof(line), "OK probe_set slot=%d max_hits=%d\n", args[0], args[1]);
                    else cstr_fmt(line, sizeof(line), "ERR probe_install_failed %s\n", err);
                }
                ipc_send(ipc_fd, GMSG_REPLY, line, (u32)(usize)cstr_len(line));
                break;
            }
#endif
            case GMSG_EVAL:
            case GMSG_RELOAD:
            case GMSG_GENERIC: {
                const char *cmd = payload ? (char *)payload : "";
                cmd += strspn(cmd, " \t");
                if (type != GMSG_GENERIC || !*cmd || strpbrk(cmd, "\r\n") ||
                    cstr_starts_with(cmd, "eval") || cstr_starts_with(cmd, "reload") ||
                    cstr_starts_with(cmd, "probe set")) {
                    const char msg[] = "ERR guest_compile_disabled\n";
                    ipc_send(ipc_fd, GMSG_REPLY, msg, sizeof(msg)-1);
                    break;
                }
                char *rbuf = NULL;
                usize rlen = 0;
                FILE *mf = open_memstream(&rbuf, &rlen);
                if (mf) {
                    if (payload) payload[len < 60000 ? len : 60000] = '\0';
                    FrameInput *ein = &cur;
                    InputPrev prev = g_rt.has_prev_input ? (InputPrev)&g_rt.prev_input : NULL;
                    cmd_execute_packet((const char *)payload, len, ein, prev, mf);
                    fclose(mf);
                    ipc_send(ipc_fd, GMSG_REPLY, rbuf ? rbuf : "", (u32)(usize)cstr_len(rbuf ? rbuf : ""));
                    os_mem_free(rbuf);
                }
                break;
            }
            case GMSG_RESTORE:
            case GMSG_STATE_PUSH: {
                int restored = 0;
                GuestSnapshotHeader snapshot;
                unsigned char *state_payload = payload;
                u32 state_len = len;
                if (type == GMSG_RESTORE) {
                    if (len <= sizeof(snapshot)) {
                        ipc_send(ipc_fd, GMSG_REPLY, "ERR invalid_snapshot\n", 21);
                        break;
                    }
                    memcpy(&snapshot, payload, sizeof(snapshot));
                    if (snapshot.magic != GUEST_SNAPSHOT_MAGIC ||
                        snapshot.version != GUEST_SNAPSHOT_VERSION ||
                        snapshot.has_prev_input > 1 ||
                        snapshot.prev_input.text_len > HOST_TEXT_INPUT_MAX ||
                        !memchr(snapshot.settings.title, 0, sizeof(snapshot.settings.title)) ||
                        !isfinite(snapshot.settings.font_size) ||
                        !isfinite(snapshot.settings.window_size.x) ||
                        !isfinite(snapshot.settings.window_size.y)) {
                        ipc_send(ipc_fd, GMSG_REPLY, "ERR invalid_snapshot\n", 21);
                        break;
                    }
                    state_payload += sizeof(snapshot);
                    state_len -= sizeof(snapshot);
                }
                /* Marshal-serialized AppState (mem layout): transform into live buffer. */
                if (payload && len > 0) {
                    char *schema = input_schema_for_marshal();
                    (void)schema;
                    /* Payload IS the serialized handle; migrate serialized->memory. */
                    MarshalHandleHeader mh;
                    if (marshal_handle_create_static(&mh, state_payload, state_len, MARSHAL_VL_VERIFY)) {
                        MarshalHandleHeader *to = marshal_parser_from_c_code(g_rt.state_schema, 0, TRUE);
                        void *cache = to ? marshal_transform_create(&mh, to, FALSE, TRUE) : NULL;
                        if (cache && marshal_transform(cache, &mh, to, NULL, (u8 *)g_rt.app_state)) {
                            restored = 1;
                        }
                        if (cache) marshal_transform_destroy(cache);
                        if (to) marshal_handle_free(to);
                    }
                    os_mem_free(schema);
                    /* Rebind text callbacks and reset UI caches before restoring
                       the checkpoint undo sidecar (reloaded clears UI/undo). */
                    if (restored && g_rt.procs.reloaded) g_rt.procs.reloaded(g_rt.app_state, &g_rt.draw_stream, &g_rt.host_api);
                    if (restored && type == GMSG_RESTORE) {
                        GuestShared *sh = (GuestShared *)g_rt.crash_report;
                        usize n = sh->undo_bytes;
                        restored = n <= sizeof(sh->undo) && undo_load(&g_rt.app, n ? sh->undo : NULL, n);
                    }
                    if (restored && type == GMSG_RESTORE) {
                        jit_settings_restore(&snapshot.settings);
                        g_rt.prev_input = snapshot.prev_input;
                        g_rt.has_prev_input = (int)snapshot.has_prev_input;
                        g_rt.committed_tick = snapshot.committed_tick;
                        have_cur = 0;
                    }
                }
                if (restored) stage_state(g_rt.committed_tick);
                const char *result = restored ? "OK state_pushed\n" : "ERR state_restore_failed\n";
                ipc_send(ipc_fd, GMSG_REPLY, result, (u32)(usize)cstr_len(result));
                break;
            }
            case GMSG_SNAPSHOT: {
                /* Serialize live AppState (memory layout -> Marshal handle). */
                MarshalHandleHeader *from = marshal_parser_from_c_code(g_rt.state_schema, 0, TRUE);
                MarshalHandleHeader *to = from ? marshal_parser_from_c_code(g_rt.state_schema, 0, FALSE) : NULL;
                int ok = 0;
                if (from && to) {
                    void *cache = marshal_transform_create(from, to, TRUE, FALSE);
                    if (cache && marshal_transform(cache, from, to, (u8 *)g_rt.app_state, NULL)) {
                        usize need = marshal_handle_write_buffer_size(to);
                        unsigned char *blob = (unsigned char *)os_mem_alloc(need + sizeof(GuestSnapshotHeader));
                        GuestShared *sh = (GuestShared *)g_rt.crash_report;
                        usize n = undo_save(&g_rt.app, NULL, 0);
                        if (blob && n <= sizeof(sh->undo) &&
                            (!n || undo_save(&g_rt.app, sh->undo, n) == n)) {
                            sh->undo_bytes = n;
                            GuestSnapshotHeader snapshot;
                            memset(&snapshot, 0, sizeof(snapshot));
                            snapshot.magic = GUEST_SNAPSHOT_MAGIC;
                            snapshot.version = GUEST_SNAPSHOT_VERSION;
                            snapshot.committed_tick = g_rt.committed_tick;
                            snapshot.has_prev_input = g_rt.has_prev_input;
                            snapshot.prev_input = g_rt.prev_input;
                            snapshot.settings = g_rt.committed_settings;
                            memcpy(blob, &snapshot, sizeof(snapshot));
                            marshal_handle_write_buffer(to, blob + sizeof(snapshot));
                            ipc_send(ipc_fd, GMSG_STATE_BLOB, blob, (u32)(need + sizeof(GuestSnapshotHeader)));
                            ok = 1;
                        }
                        os_mem_free(blob);
                    }
                    if (cache) marshal_transform_destroy(cache);
                }
                if (from) marshal_handle_free(from);
                if (to) marshal_handle_free(to);
                if (!ok) ipc_send(ipc_fd, GMSG_STATE_BLOB, NULL, 0);
                break;
            }
            case GMSG_SHUTDOWN:
                os_mem_free(payload);
                goto shutdown_guest;
            default:
                break;
        }
        os_mem_free(payload);
    }
shutdown_guest:
    if (g_rt.procs.shutdown) g_rt.procs.shutdown(g_rt.app_state);
#ifdef USE_LIBTCC_JIT
    plugins_shutdown_all();
#endif
    fastc_shutdown(&g_rt.app);
#ifdef USE_LIBTCC_JIT
    jit_close_module();
#endif
    fastc_prof_shutdown();
    _exit(0);
    return 0;
}

/* ================= Host supervisor =================
 * Owns: Guest lifecycle, IPC step loop, wire->mu replay for rendering is
 * done by backend_present via Host mu_Context rebuilt from wire commands.
 * (Guest already built commands with its own mu_Context; Host re-emits
 * equivalent draw calls by pushing commands into its command list through
 * the mu_* draw API equivalents — see host_supervisor_step rendering.) */
static char g_self_exe[512];
static unsigned char *g_wire_buf = NULL;
static u32 g_wire_len = 0;
static int g_step_timeout_ms = 2000; /* generous: first-frame JIT+layout cold start */

static int ipc_send_timeout(int fd, u32 type, const void *payload, u32 len, int timeout_ms) {
    u32 hdr[2] = {type, len};
    const unsigned char *parts[2] = {(const unsigned char *)hdr, payload};
    usize sizes[2] = {sizeof(hdr), len};
    u64 deadline = platform_now_ns() + (u64)timeout_ms * 1000000;
    for (int i = 0; i < 2; i++) {
        while (sizes[i]) {
            u64 now = platform_now_ns();
            if (now >= deadline) return -1;
            struct pollfd f = {fd, POLLOUT, 0};
            int r = poll(&f, 1, (int)((deadline-now+999999)/1000000));
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) return -1;
            isize n = send(fd, parts[i], sizes[i], MSG_DONTWAIT | MSG_NOSIGNAL);
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (n <= 0) return -1;
            parts[i] += n;
            sizes[i] -= (usize)n;
        }
    }
    return 0;
}

static int send_project(ProjectVersion *version) {
    if (!version) return 0;
    if (!projects.pools_sent) {
        ProjectPoolsMsg pools_msg = {
            .meta_slots = projects.meta_pool.slot_count,
            .tree_slots = projects.tree_pool.slot_count,
        };
        if (ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_PROJECT_POOLS,
                             &pools_msg, sizeof(pools_msg), g_step_timeout_ms) < 0 ||
            ipc_send_fd(g_rt.guest_ipc_fd, projects.meta_pool.ro_fd) < 0 ||
            ipc_send_fd(g_rt.guest_ipc_fd, projects.tree_pool.ro_fd) < 0) {
            return -1;
        }
        projects.pools_sent = 1;
    }

    u32 flags = 0;
    if (!projects.sent || projects.sent_revision != version->revision ||
        projects.sent_meta_slot != version->meta_slot) {
        flags |= PROJECT_SWAP_META;
    }
    if (!projects.sent || projects.sent_tree_revision != version->tree_revision ||
        projects.sent_tree_slot != version->tree_slot) {
        flags |= PROJECT_SWAP_TREE;
    }
    if (flags == 0) return 0;

    fastc_prof_begin("send_project");
    ProjectSwapMsg swap_msg = {
        .flags = flags,
        .meta_slot = version->meta_slot,
        .tree_slot = version->tree_slot,
        .reserved = 0,
    };
    int rc = ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_PROJECT, &swap_msg,
                              sizeof(swap_msg), g_step_timeout_ms);
    fastc_prof_end();
    if (rc < 0) return -1;
    projects.sent = 1;
    projects.sent_revision = version->revision;
    projects.sent_tree_revision = version->tree_revision;
    projects.sent_meta_slot = version->meta_slot;
    projects.sent_tree_slot = version->tree_slot;
    return 0;
}

static int ipc_read_deadline(int fd, void *dst, usize size, u64 deadline) {
    unsigned char *p = dst;
    while (size) {
        u64 now = platform_now_ns();
        if (now >= deadline) return -1;
        int ms = (int)((deadline - now + 999999) / 1000000);
        struct pollfd f = {fd, POLLIN, 0};
        int r = poll(&f, 1, ms);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        isize n = recv(fd, p, size, MSG_DONTWAIT);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (n <= 0) return -1;
        p += n;
        size -= (usize)n;
    }
    return 0;
}

static int ipc_recv_timeout(int fd, u32 *type_out, unsigned char **payload_out, u32 *len_out, int timeout_ms) {
    u64 deadline = platform_now_ns() + (u64)timeout_ms * 1000000;
    u32 hdr[2];
    *payload_out = NULL;
    if (ipc_read_deadline(fd, hdr, sizeof(hdr), deadline) < 0 || hdr[1] > GMSG_MAX_PAYLOAD) return -1;
    unsigned char *buf = os_mem_alloc((usize)hdr[1] + 1);
    if (!buf) return -1;
    if (ipc_read_deadline(fd, buf, hdr[1], deadline) < 0) {
        os_mem_free(buf);
        return -1;
    }
    buf[hdr[1]] = 0;
    *type_out = hdr[0];
    *len_out = hdr[1];
    *payload_out = buf;
    return 0;
}

/* Validate completely before exposing strings or issuing renderer commands. */
static int validate_frame(const unsigned char *p, u32 len) {
    if (!p || len < sizeof(FrameWireHeader)) return 0;
    FrameWireHeader h;
    memcpy(&h, p, sizeof(h));
    if (h.cmd_count > DRAW_STREAM_MAX_CMDS) return 0;
    usize off = sizeof(h), text_used = 0;
    u32 lengths[2] = {h.title_len, h.tooltip_len};
    for (int i = 0; i < 2; i++) {
        usize n = lengths[i];
        if (n > len - off || (n && p[off+n-1] != 0)) return 0;
        off += n;
    }
    if (!isfinite(h.font_px) || !isfinite(h.window_width) || !isfinite(h.window_height)) return 0;
    for (u32 i = 0; i < h.cmd_count; i++) {
        WireCmd w;
        if (sizeof(w) > len - off) return 0;
        memcpy(&w, p + off, sizeof(w));
        off += sizeof(w);
        switch (w.type) {
            case DRAW_CMD_CLIP:
            case DRAW_CMD_RECT:
            case DRAW_CMD_ICON:
                break;
            case DRAW_CMD_SDF:
                if (!isfinite(w.u.sdf.x) || !isfinite(w.u.sdf.y) ||
                    !isfinite(w.u.sdf.w) || w.u.sdf.w <= 0 ||
                    !isfinite(w.u.sdf.h) || w.u.sdf.h <= 0 ||
                    !isfinite(w.u.sdf.border) || w.u.sdf.border < 0 ||
                    !isfinite(w.u.sdf.softness) || w.u.sdf.softness < 0) return 0;
                for (int j = 0; j < 4; ++j)
                    if (!isfinite(w.u.sdf.radii[j]) || w.u.sdf.radii[j] < 0) return 0;
                break;
            case DRAW_CMD_TEXT:
                if (w.u.text.str_len >= len - off || p[off+w.u.text.str_len] != 0) return 0;
                text_used += (usize)w.u.text.str_len + 1u;
                if (text_used > DRAW_STREAM_MAX_TEXT) return 0;
                off += (usize)w.u.text.str_len + 1;
                break;
            default: return 0;
        }
    }
    return off == len;
}

/* Inline effects are drained in both paths. Replay suppresses audio only:
   filesystem/network effects are not a deterministic replay guarantee. */
static int wait_frame(unsigned char **payload, u32 *len, int replay) {
    u64 deadline = platform_now_ns() + (u64)g_step_timeout_ms * 1000000;
    for (;;) {
        u64 now = platform_now_ns();
        if (now >= deadline) return -1;
        u32 t, l;
        unsigned char *pl = NULL;
        if (ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l,
                             (int)((deadline-now+999999)/1000000)) < 0) return -1;
        if (t == GMSG_FRAME) {
            if (!validate_frame(pl, l)) {
                os_mem_free(pl);
                return -1;
            }
            *payload = pl;
            *len = l;
            return 0;
        }
        if (t == GMSG_STATUS) platform_emit_status((char *)pl);
        else if (t == GMSG_AUDIO) {
            struct { f32 freq; i32 ms; f32 vol; i32 frames; i32 channels; } ah;
            if (l < sizeof(ah)) {
                os_mem_free(pl);
                return -1;
            }
            memcpy(&ah, pl, sizeof(ah));
            if (!replay) {
                if (ah.freq < 0 && ah.frames > 0 && ah.channels >= 1 && ah.channels <= 2 &&
                    (usize)ah.frames <= (l-sizeof(ah))/sizeof(f32)/(usize)ah.channels)
                    host_audio_push((f32 *)(pl+sizeof(ah)), ah.frames, ah.channels);
                else if (ah.freq > 0) host_audio_tone(ah.freq, ah.ms, ah.vol);
            }
        } else {
            os_mem_free(pl);
            return -1;
        }
        os_mem_free(pl);
    }
}

static const char *crash_kind_name(int kind) {
    switch (kind) {
        case 1:  return "bounds";
        case 2:  return "SIGSEGV";
        case 3:  return "SIGBUS";
        case 4:  return "SIGABRT";
        case 5:  return "SIGFPE";
        case 6:  return "SIGILL";
        default: return "exit";
    }
}

static void describe_appstate_field(const char *schema, u64 state_bytes, i64 off,
                                    char *out, usize cap) {
    if (!out || !cap) return;
    out[0] = '\0';
    if (!schema || !schema[0] || state_bytes == 0) return;
    MarshalHandleHeader *h = marshal_parser_from_c_code((char *)schema, 0, TRUE);
    if (!h) return;
    usize offset = 0, total = 0;
    uint count = 0;
    MarshalStructMembersHandle mh;
    marshal_struct_iterator(h, &offset, NULL, NULL, &total, NULL, &count, &mh);
    if (count == 0 || total != (usize)state_bytes) {
        marshal_handle_free(h);
        return;
    }
    MarshalStructMember *fields = (MarshalStructMember *)os_mem_calloc(count, sizeof(*fields));
    if (!fields) {
        marshal_handle_free(h);
        return;
    }
    marshal_struct_members(mh, fields, count, 0);

    usize pos = 0;
    const MarshalStructMember *picked = NULL;
    usize picked_lo = 0, picked_hi = 0, picked_elem = 0;
    const char *label = "field";
    for (uint i = 0; i < count; i++) {
        usize w = marshal_type_sizeof(h, fields[i].type);
        if (!w || !fields[i].vector || fields[i].vector > ((usize)state_bytes - pos) / w) {
            picked = NULL;
            break;
        }
        usize lo = pos;
        usize hi = pos + w * fields[i].vector;
        if (off >= (i64)lo && off < (i64)hi) {
            picked = &fields[i];
            picked_lo = lo;
            picked_hi = hi;
            picked_elem = w;
            label = "field";
            break;
        }
        if (off < 0 && i == 0) {
            picked = &fields[i];
            picked_lo = lo;
            picked_hi = hi;
            picked_elem = w;
            label = "first_field";
            break;
        }
        if (off >= (i64)state_bytes && i + 1 == count) {
            picked = &fields[i];
            picked_lo = lo;
            picked_hi = hi;
            picked_elem = w;
            label = "last_field";
        }
        pos = hi;
    }
    if (picked) {
        if (picked->vector > 1) {
            if (cstr_eq(label, "field") && picked_elem > 0) {
                usize idx = (usize)(off - (i64)picked_lo) / picked_elem;
                cstr_fmt(out, cap, "%s=%s[%zu/%u] @%zu..%zu", label, picked->name, idx, (unsigned)picked->vector, picked_lo, picked_hi);
            } else {
                cstr_fmt(out, cap, "%s=%s[%u] @%zu..%zu", label, picked->name, (unsigned)picked->vector, picked_lo, picked_hi);
            }
        } else {
            cstr_fmt(out, cap, "%s=%s @%zu..%zu", label, picked->name, picked_lo, picked_hi);
        }
    }
    os_mem_free(fields);
    marshal_handle_free(h);
}

static const char *match_known_region(const CrashReport *cr, u64 lo, u64 hi,
                                      u64 *base_out, u64 *size_out) {
    struct { const char *name; u64 addr; u64 sz; } known[3] = {
        { "AppState",   cr->state_addr, cr->state_bytes },
        { "App",        cr->app_addr,   cr->app_bytes   },
        { "FrameArena", cr->arena_addr, cr->arena_bytes },
    };
    for (int i = 0; i < 3; i++) {
        if (!known[i].addr || !known[i].sz) continue;
        u64 klo = known[i].addr, khi = klo + known[i].sz - 1;
        if (lo >= klo && hi <= khi) {
            if (base_out) *base_out = klo;
            if (size_out) *size_out = known[i].sz;
            return known[i].name;
        }
    }
    return NULL;
}

static const char *describe_si_code(int sig, int code) {
    if (sig == SIGSEGV) {
        if (code == SEGV_MAPERR) return "unmapped address (SEGV_MAPERR)";
        if (code == SEGV_ACCERR) return "permission denied (SEGV_ACCERR)";
    } else if (sig == SIGFPE) {
        if (code == FPE_INTDIV) return "integer divide by zero (FPE_INTDIV)";
        if (code == FPE_INTOVF) return "integer overflow (FPE_INTOVF)";
        if (code == FPE_FLTDIV) return "floating-point divide by zero (FPE_FLTDIV)";
    } else if (sig == SIGBUS) {
        if (code == BUS_ADRALN) return "misaligned access (BUS_ADRALN)";
        if (code == BUS_ADRERR) return "invalid physical address (BUS_ADRERR)";
    } else if (sig == SIGILL) {
        if (code == ILL_ILLOPN) return "illegal operand or sanitizer trap (ILL_ILLOPN)";
        if (code == ILL_ILLOPC) return "illegal opcode or sanitizer trap (ILL_ILLOPC)";
    }
    return NULL;
}

static void format_fault_analysis(const CrashReport *cr, char *out, usize cap) {
    if (!out || !cap) return;
    out[0] = '\0';
    if (!cr || cr->magic != CRASH_REPORT_MAGIC) return;

    if (cr->kind == 1) {
        if (cr->region_lo && cr->region_hi >= cr->region_lo) {
            u64 reg_size = cr->region_hi - cr->region_lo + 1;
            u64 kbase = 0, ksize = 0;
            const char *rname = match_known_region(cr, cr->region_lo, cr->region_hi, &kbase, &ksize);
            if (!rname) rname = "local/other";
            i64 off = (i64)(cr->fault_addr - cr->region_lo);
            char oob[96] = "";
            if (cr->fault_addr > cr->region_hi) {
                u64 past = cr->fault_addr - (cr->region_hi + 1);
                cstr_fmt(oob, sizeof(oob), "+%lluB past end", (u64)past);
            } else if (cr->fault_addr < cr->region_lo) {
                u64 before = cr->region_lo - cr->fault_addr;
                cstr_fmt(oob, sizeof(oob), "-%lluB before start", (u64)before);
            } else if (cr->access_size > 0 && cr->fault_addr + cr->access_size - 1 > cr->region_hi) {
                u64 past = (cr->fault_addr + cr->access_size - 1) - cr->region_hi;
                cstr_fmt(oob, sizeof(oob), "straddles end by %lluB", (u64)past);
            }
            char fhint[128] = "";
            if (cstr_eq(rname, "AppState")) {
                describe_appstate_field(runner_schema, cr->state_bytes,
                                        (i64)(cr->fault_addr - cr->state_addr), fhint, sizeof(fhint));
            }
            if (fhint[0] && oob[0])
                cstr_fmt(out, cap, "region=%s (%lluB) access=%lluB offset=%+lld (%s; %s)", rname, (u64)reg_size, (u64)cr->access_size, (i64)off, oob, fhint);
            else if (oob[0])
                cstr_fmt(out, cap, "region=%s (%lluB) access=%lluB offset=%+lld (%s)", rname, (u64)reg_size, (u64)cr->access_size, (i64)off, oob);
            else
                cstr_fmt(out, cap, "region=%s (%lluB) access=%lluB offset=%+lld", rname, (u64)reg_size, (u64)cr->access_size, (i64)off);
        } else if (cr->fault_addr < 4096) {
            cstr_fmt(out, cap, "invalid/NULL pointer 0x%llx (access=%lluB)", (u64)cr->fault_addr, (u64)cr->access_size);
        } else {
            cstr_fmt(out, cap, "invalid pointer 0x%llx (access=%lluB)", (u64)cr->fault_addr, (u64)cr->access_size);
        }
        return;
    }

    const char *reason = describe_si_code(cr->sig, cr->si_code);
    char addr_desc[160] = "";
    if (cr->kind == 2 || cr->kind == 3) {
        if (cr->fault_addr == 0) {
            cstr_fmt(addr_desc, sizeof(addr_desc), "addr=0x0 (NULL dereference)");
        } else if (cr->fault_addr == (u64)-2) {
            cstr_fmt(addr_desc, sizeof(addr_desc), "addr=0xfffffffffffffffe (TCC bounds INVALID_POINTER on out-of-bounds access)");
        } else if (cr->fault_addr < 4096) {
            cstr_fmt(addr_desc, sizeof(addr_desc), "addr=0x%llx (NULL+%llu struct/array offset)", (u64)cr->fault_addr, (u64)cr->fault_addr);
        } else {
            const char *near = NULL;
            i64 rel = 0;
            u64 rsz = 0;
            struct { const char *name; u64 addr; u64 sz; } known[3] = {
                { "AppState",   cr->state_addr, cr->state_bytes },
                { "App",        cr->app_addr,   cr->app_bytes   },
                { "FrameArena", cr->arena_addr, cr->arena_bytes },
            };
            for (int i = 0; i < 3; i++) {
                if (!known[i].addr || !known[i].sz) continue;
                i64 d = (i64)(cr->fault_addr - known[i].addr);
                if (d >= -(i64)MB(1) && d <= (i64)(known[i].sz + MB(1))) {
                    near = known[i].name;
                    rel = d;
                    rsz = known[i].sz;
                    break;
                }
            }
            if (near) {
                cstr_fmt(addr_desc, sizeof(addr_desc), "addr=0x%llx (%s%+lld, region=%lluB)", (u64)cr->fault_addr, near, (i64)rel, (u64)rsz);
            } else {
                cstr_fmt(addr_desc, sizeof(addr_desc), "addr=0x%llx", (u64)cr->fault_addr);
            }
        }
    }
    if (reason && addr_desc[0]) cstr_fmt(out, cap, "%s; %s", reason, addr_desc);
    else if (reason) cstr_fmt(out, cap, "%s", reason);
    else if (addr_desc[0]) cstr_fmt(out, cap, "%s", addr_desc);
}

static void format_trigger_context(u64 tick, char *out, usize cap) {
    if (!out || !cap) return;
    out[0] = '\0';
    if (g_rt.history_len <= 0 || g_rt.history_total == 0) {
        if (tick) cstr_fmt(out, cap, "tick=%llu", (u64)tick);
        return;
    }
    int last = (g_rt.history_head + INPUT_HISTORY_MAX - 1) % INPUT_HISTORY_MAX;
    const FrameInput *in = &g_rt.history_ring[last];
    u64 t = tick ? tick : g_rt.history_total;
    int pos = cstr_fmt(out, cap, "tick=%llu dt=%.1fms", (u64)t, (double)in->dt * 1000.0);
    int any = 0;
    if (in->mouse_went_down || in->mouse_went_up || in->mouse_held) {
        pos += cstr_fmt(out + pos, pos < (int)cap ? cap - (usize)pos : 0, " mouse=(%.0f,%.0f) down=0x%x held=0x%x", (double)in->mouse_x, (double)in->mouse_y, (unsigned)in->mouse_went_down, (unsigned)in->mouse_held);
        any = 1;
    }
    if (in->wheel_x != 0.0f || in->wheel_y != 0.0f) {
        pos += cstr_fmt(out + pos, pos < (int)cap ? cap - (usize)pos : 0, " wheel=(%.1f,%.1f)", (double)in->wheel_x, (double)in->wheel_y);
        any = 1;
    }
    char keys[48] = "";
    usize kw = 0;
    for (int k = 1; k < 128 && kw + 4 < sizeof(keys); k++) {
        if (!platform_key_mask_get(in->keys_went_down, k)) continue;
        if (kw) keys[kw++] = ',';
        if (k >= 33 && k <= 126) keys[kw++] = (char)k;
        else kw += (usize)cstr_fmt(keys + kw, sizeof(keys) - kw, "#%d", k);
    }
    if (kw) {
        keys[kw] = '\0';
        pos += cstr_fmt(out + pos, pos < (int)cap ? cap - (usize)pos : 0, " keys_down=%s", keys);
        any = 1;
    }
    if (in->text_len > 0) {
        u32 n = in->text_len < 24 ? in->text_len : 24;
        pos += cstr_fmt(out + pos, pos < (int)cap ? cap - (usize)pos : 0, " text=\"%.*s\"", (int)n, (const char *)in->text);
        any = 1;
    }
    if (in->resized) {
        pos += cstr_fmt(out + pos, pos < (int)cap ? cap - (usize)pos : 0, " resized=%dx%d", in->screen_w, in->screen_h);
        any = 1;
    }
    if (!any) {
        cstr_fmt(out + pos, pos < (int)cap ? cap - (usize)pos : 0, " input=none");
    }
}

void host_format_fault_report(FILE *out, const char *header_line) {
    CrashOverlay *ov = &g_rt.overlay;
    ov->reported = 1;
    if (header_line && header_line[0]) fprintf(out, "%s\n", header_line);
    if (ov->raw_msg[0]) fprintf(out, "  msg: %s\n", ov->raw_msg);
    else if (ov->summary[0]) fprintf(out, "  msg: %s\n", ov->summary);
    if (ov->analysis[0]) fprintf(out, "  analysis: %s\n", ov->analysis);
    if (ov->trigger[0]) fprintf(out, "  trigger: %s\n", ov->trigger);
    if (ov->snippet_count > 0) {
        fprintf(out, "  code:\n");
        for (int i = 0; i < ov->snippet_count; i++) {
            int ln = ov->snippet_line_no[i];
            fprintf(out, "  %s %4d | %s\n",
                    ln == ov->src_line ? ">" : " ", ln, ov->snippet[i]);
        }
    }
    if (ov->bt_count > 0) {
        fprintf(out, "  bt:\n");
        int limit = ov->bt_count < 8 ? ov->bt_count : 8;
        for (int i = 0; i < limit; i++) {
            fprintf(out, "    %s\n", ov->bt_lines[i]);
        }
    }
    if (ov->is_runtime_crash) {
        if (ov->src_file[0] && ov->src_line > 0)
            fprintf(out, "  next: inspect state | diff state | edit %s:%d then reload\n",
                    ov->src_file, ov->src_line);
        else
            fprintf(out, "  next: inspect state | diff state | edit %s then reload\n",
                    g_rt.app_c_path[0] ? g_rt.app_c_path : "app.c");
    }
}

static void fill_overlay_from_report(const CrashReport *cr, int status) {
    CrashOverlay *ov = &g_rt.overlay;
    memset(ov, 0, sizeof(*ov));
    ov->active = 1;
    ov->is_runtime_crash = 1;
    ov->failed_gen = (cr && cr->gen) ? (int)cr->gen : g_rt.active_gen;
    ov->kept_gen = g_rt.active_gen;
    ov->tick = (cr && cr->tick) ? cr->tick : g_rt.history_total;
    cstr_fmt(ov->kind, sizeof(ov->kind), "%s", (cr && cr->magic == CRASH_REPORT_MAGIC) ? crash_kind_name(cr->kind) : "exit");
    cstr_fmt(ov->title, sizeof(ov->title), "GUEST CRASH (exit %d) — host alive", status);

    const char *best_file = (cr && cr->file[0]) ? cr->file : g_rt.app_c_path;
    const char *best_func = (cr && cr->func[0]) ? cr->func : "?";
    int best_line = (cr && cr->line > 0) ? cr->line : 0;

    if (cr && cr->magic == CRASH_REPORT_MAGIC) {
        int fc = cr->frame_count;
        if (fc > CRASH_BT_MAX) fc = CRASH_BT_MAX;
#ifdef USE_LIBTCC_JIT
        u64 mod_offs[CRASH_BT_MAX];
        int mod_idx[CRASH_BT_MAX];
        int mod_count = 0;
        ModuleLocation locs[CRASH_BT_MAX];
        memset(locs, 0, sizeof(locs));
        for (int i = 0; i < fc; i++) {
            if (cr->frames[i].is_module && cr->frames[i].module_offset != 0) {
                mod_offs[mod_count] = cr->frames[i].module_offset;
                mod_idx[mod_count]  = i;
                mod_count++;
            }
        }
        ModuleLocation sym_by_frame[CRASH_BT_MAX];
        memset(sym_by_frame, 0, sizeof(sym_by_frame));
        if (mod_count > 0) {
            int gen_for_sym = cr->gen ? (int)cr->gen : g_rt.active_gen;
            module_symbolize(gen_for_sym, mod_offs, mod_count, locs);
            for (int m = 0; m < mod_count; m++) {
                sym_by_frame[mod_idx[m]] = locs[m];
            }
        }
#endif
        int have_primary = 0;
        int saw_module = 0;
        for (int i = 0; i < fc && ov->bt_count < MAX_BT_FRAMES; i++) {
            const CrashFrame *cf = &cr->frames[i];
            /* Stop once the call stack leaves the guest module into Host/Guest harness frames. */
            if (saw_module && !cf->is_module) break;
            if (cf->is_module) saw_module = 1;
            const char *fn = cf->func[0] ? cf->func : "?";
            const char *fl = cf->file[0] ? cf->file : "";
            int ln = cf->line;
#ifdef USE_LIBTCC_JIT
            if (sym_by_frame[i].func[0]) fn = sym_by_frame[i].func;
            if (sym_by_frame[i].file[0] && sym_by_frame[i].line > 0) {
                fl = sym_by_frame[i].file;
                ln = sym_by_frame[i].line;
            }
#endif
            if (!have_primary && cf->is_module && (ln > 0 || (fn[0] && cstr_cmp(fn, "?") != 0))) {
                if (fl[0] && ln > 0) {
                    best_file = fl;
                    best_line = ln;
                }
                if (fn[0] && cstr_cmp(fn, "?") != 0) best_func = fn;
                have_primary = 1;
            }
            if (cf->is_module) {
                if (fl[0] && ln > 0)
                    cstr_fmt(ov->bt_lines[ov->bt_count++], sizeof(ov->bt_lines[0]), "#%d %.64s() at %.120s:%d (mod+0x%llx)", i, fn, fl, ln, (u64)cf->module_offset);
                else
                    cstr_fmt(ov->bt_lines[ov->bt_count++], sizeof(ov->bt_lines[0]), "#%d %.64s() (mod+0x%llx)", i, fn, (u64)cf->module_offset);
            } else {
                if (fl[0] && ln > 0)
                    cstr_fmt(ov->bt_lines[ov->bt_count++], sizeof(ov->bt_lines[0]), "#%d %.64s() at %.120s:%d (0x%llx)", i, fn, fl, ln, (u64)cf->raw_pc);
                else if (fn[0] && cstr_cmp(fn, "?") != 0)
                    cstr_fmt(ov->bt_lines[ov->bt_count++], sizeof(ov->bt_lines[0]), "#%d %.120s (0x%llx)", i, fn, (u64)cf->raw_pc);
                else
                    cstr_fmt(ov->bt_lines[ov->bt_count++], sizeof(ov->bt_lines[0]), "#%d 0x%llx", i, (u64)cf->raw_pc);
            }
        }
        if (ov->bt_count == 0) {
            for (int i = 0; i < cr->bt_count && i < CRASH_BT_MAX && ov->bt_count < MAX_BT_FRAMES; i++) {
                cstr_fmt(ov->bt_lines[ov->bt_count++], sizeof(ov->bt_lines[0]), "%s", cr->bt[i]);
            }
        }

        cstr_fmt(ov->func, sizeof(ov->func), "%s", best_func);
        if (best_file[0] && best_line > 0) {
            jit_load_source_snippet(ov, best_file, best_line);
        } else {
            cstr_fmt(ov->src_file, sizeof(ov->src_file), "%s", best_file);
            ov->src_line = best_line;
        }
        format_fault_analysis(cr, ov->analysis, sizeof(ov->analysis));
        format_trigger_context(ov->tick, ov->trigger, sizeof(ov->trigger));

        const char *msg = cr->msg[0] ? cr->msg : crash_kind_name(cr->kind);
        cstr_fmt(ov->raw_msg, sizeof(ov->raw_msg), "%s", msg);
        if (ov->src_line > 0)
            cstr_fmt(ov->summary, sizeof(ov->summary), "%.220s in %.48s() at %.90s:%d", msg, ov->func, ov->src_file, ov->src_line);
        else
            cstr_fmt(ov->summary, sizeof(ov->summary), "%.220s in %.48s() at %.90s", msg, ov->func, ov->src_file);
    } else {
        cstr_fmt(ov->summary, sizeof(ov->summary), "Guest exited (status %d) — no crash report", status);
        format_trigger_context(ov->tick, ov->trigger, sizeof(ov->trigger));
    }

    char line[768];
    if (ov->analysis[0]) {
        cstr_fmt(line, sizeof(line), "GUEST_CRASH gen=%d kind=%s tick=%llu loc=%s:%d func=%s analysis=\"%s\" msg=%s", ov->failed_gen, ov->kind, (u64)ov->tick, ov->src_file[0] ? ov->src_file : "?", ov->src_line, ov->func[0] ? ov->func : "?", ov->analysis, (cr && cr->msg[0]) ? cr->msg : ov->summary);
    } else {
        cstr_fmt(line, sizeof(line), "GUEST_CRASH gen=%d kind=%s tick=%llu loc=%s:%d func=%s msg=%s", ov->failed_gen, ov->kind, (u64)ov->tick, ov->src_file[0] ? ov->src_file : "?", ov->src_line, ov->func[0] ? ov->func : "?", (cr && cr->msg[0]) ? cr->msg : ov->summary);
    }
    platform_emit_status(line);
}

#ifdef USE_LIBTCC_JIT
static PluginManifestEntry host_manifest[FASTC_AUX_PLUGINS_MAX];
static int host_manifest_count = 0;

static int compile_plugin_dir(const char *plugin_dir, char **schema, char *err, usize cap) {
    char state_path[1024];
    if (cstr_fmt(state_path, sizeof state_path, "%s/app_state.h", plugin_dir) >= (int)sizeof state_path) {
        cstr_fmt(err, cap, "plugin path too long");
        return -1;
    }
    if (!schema_text_is_valid(state_path, err, cap)) return -1;
    *schema = jit_read_schema_for_marshal(state_path);
    if (!*schema || !**schema || (usize)cstr_len(*schema) >= sizeof(runner_schema)) {
        cstr_fmt(err, cap, "missing or invalid AppState schema in %s", state_path);
        os_mem_free(*schema);
        *schema = NULL;
        return -1;
    }
    int fd = module_compile(plugin_dir, NULL, g_rt.use_bounds, err, cap);
    if (fd < 0) {
        os_mem_free(*schema);
        *schema = NULL;
    }
    return fd;
}

static int send_candidate(int sock, u32 type, const void *data, u32 len, int fd);

static int send_aux_plugin_slot(int sock, int slot, const PluginManifestEntry *entry,
                                int is_reload, char *reply_buf, usize reply_cap,
                                char *err, usize err_cap) {
    char *schema = NULL;
    int fd = compile_plugin_dir(entry->dir, &schema, err, err_cap);
    if (fd < 0) return -1;

    usize schema_len = (usize)cstr_len(schema) + 1;
    usize total = sizeof(AuxPluginMsgHeader) + schema_len;
    unsigned char *packet = (unsigned char *)os_mem_alloc(total);
    if (!packet) {
        os_mem_free(schema);
        close(fd);
        cstr_fmt(err, err_cap, "out of memory sending aux plugin");
        return -1;
    }
    AuxPluginMsgHeader hdr;
    memset(&hdr, 0, sizeof hdr);
    hdr.slot = slot;
    hdr.is_reload = is_reload;
    cstr_fmt(hdr.name, sizeof hdr.name, "%s", entry->name);
    cstr_fmt(hdr.dir, sizeof hdr.dir, "%s", entry->dir);
    memcpy(packet, &hdr, sizeof hdr);
    memcpy(packet + sizeof hdr, schema, schema_len);
    os_mem_free(schema);

    int sent = send_candidate(sock, GMSG_AUX_PLUGIN, packet, (u32)total, fd);
    os_mem_free(packet);
    close(fd);
    if (sent < 0) {
        cstr_fmt(err, err_cap, "failed sending aux plugin %s", entry->name);
        return -1;
    }

    u32 t = 0, l = 0;
    unsigned char *pl = NULL;
    if (ipc_recv_timeout(sock, &t, &pl, &l, 5000) < 0 || t != GMSG_REPLY || !pl) {
        os_mem_free(pl);
        cstr_fmt(err, err_cap, "no reply loading aux plugin %s", entry->name);
        return -1;
    }
    if (reply_buf && reply_cap > 0) {
        usize copy = l < reply_cap - 1 ? l : reply_cap - 1;
        memcpy(reply_buf, pl, copy);
        reply_buf[copy] = '\0';
    }
    int ok = (!cstr_starts_with((const char *)pl, "OK ")) == 0;
    if (!ok) cstr_fmt(err, err_cap, "%.*s", (int)(l < 512 ? l : 512), (const char *)pl);
    os_mem_free(pl);
    return ok ? 0 : -1;
}

static int load_manifest_plugins(int sock) {
    memset(host_manifest, 0, sizeof host_manifest);
    host_manifest_count = plugins_parse_manifest(g_rt.app_dir, host_manifest, FASTC_AUX_PLUGINS_MAX);
    for (int index = 0; index < host_manifest_count; ++index) {
        if (!host_manifest[index].name[0]) continue;
        char err[1024] = "";
        char reply[512] = "";
        if (send_aux_plugin_slot(sock, index + 1, &host_manifest[index], 0,
                                 reply, sizeof reply, err, sizeof err) < 0) {
            platform_emit_status(err);
            return -1;
        }
    }
    return 0;
}

static int valid_dynamic_plugin_name(const char *name) {
    if (!name || !*name || cstr_eq(name, "app")) return 0;
    usize length = 0;
    while (name[length]) {
        unsigned char c = (unsigned char)name[length];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-')) return 0;
        if (++length >= 32) return 0;
    }
    return 1;
}

static int compile_app_module(char **schema, char *err, usize cap) {
    if (!schema_text_is_valid(g_rt.app_state_path, err, cap)) return -1;
    *schema = jit_read_schema_for_marshal(g_rt.app_state_path);
    if (!*schema || !**schema || (usize)cstr_len(*schema) >= sizeof(runner_schema)) {
        cstr_fmt(err, cap, "missing or invalid AppState schema");
        os_mem_free(*schema);
        *schema = NULL;
        return -1;
    }
    int fd = module_compile(g_rt.app_dir, NULL, g_rt.use_bounds, err, cap);
    if (fd < 0) {
        os_mem_free(*schema);
        *schema = NULL;
    }
    return fd;
}

/* The marker is separate from the frame so read() never consumes SCM_RIGHTS.
   Caller owns fd and either retains it for symbolization or closes it. */
static int send_candidate(int sock, u32 type, const void *data, u32 len, int fd) {
    int rc = ipc_send_timeout(sock, type, data, len, 2000);
    if (rc == 0) rc = module_send(sock, fd);
    if (rc < 0) shutdown(sock, SHUT_RDWR);
    return rc;
}

static int spawn_guest(void) {
    projects.pools_sent = 0;
    projects.sent = 0;
    if (!projects.initial) {
        char manager[PATH_MAX], app[PATH_MAX];
        if (realpath("apps/managerc", manager) && realpath(g_rt.app_dir, app) && cstr_eq(manager, app)) {
            bind_version(&projects.initial, latest_version());
            if (!projects.initial) return -1;
        }
    }
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) return -1;
    char err[4096] = "", *schema;
    int fd = compile_app_module(&schema, err, sizeof(err));
    if (fd < 0) {
        platform_emit_status(err);
        close(sv[0]);
        close(sv[1]);
        return -1;
    }
    int mfd = memfd_create("fastc-crash", 0);
    if (mfd < 0 || ftruncate(mfd, sizeof(GuestShared)) < 0) {
        if (mfd >= 0) close(mfd);
        os_mem_free(schema);
        close(fd);
        close(sv[0]);
        close(sv[1]);
        return -1;
    }
    s8_copy_z(s8_from_cstr(schema), runner_schema, sizeof runner_schema);
    pid_t pid = fork();
    if (pid < 0) {
        os_mem_free(schema);
        close(fd);
        close(sv[0]);
        close(sv[1]);
        if (mfd >= 0) close(mfd);
        return -1;
    }
    if (pid == 0) {
        close(fd);
        close(sv[0]);
        /* Child: keep sv[1] + mfd, close everything else inherited. */
        char fdarg[32], mfdarg[32];
        cstr_fmt(fdarg, sizeof(fdarg), "%d", sv[1]);
        cstr_fmt(mfdarg, sizeof(mfdarg), "%d", mfd);
        /* Ensure fds survive exec. */
        int fl = fcntl(sv[1], F_GETFD);
        if (fl >= 0) fcntl(sv[1], F_SETFD, fl & ~FD_CLOEXEC);
        if (mfd >= 0) {
            fl = fcntl(mfd, F_GETFD);
            if (fl >= 0) fcntl(mfd, F_SETFD, fl & ~FD_CLOEXEC);
        }
        execl(g_self_exe, g_self_exe, "--guest", "--app", g_rt.app_dir,
              "--ipc-fd", fdarg, "--crash-fd", mfdarg, (char *)NULL);
        _exit(127);
    }
    close(sv[1]);
    g_rt.guest_pid = pid;
    g_rt.guest_ipc_fd = sv[0];
    g_rt.guest_memfd = mfd;
    g_rt.guest_dead = 0;
    if (mfd >= 0) {
        void *m = mmap(NULL, sizeof(GuestShared), PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
        if (m != MAP_FAILED) {
            g_rt.crash_report = (CrashReport *)m;

        }
    }
    if (send_project(projects.initial) < 0) {
        os_mem_free(schema);
        close(fd);
        return -1;
    }
    int sent = send_candidate(sv[0], GMSG_MODULE, schema, (u32)(usize)cstr_len(schema), fd);
    os_mem_free(schema);
    if (sent < 0) {
        close(fd);
        return -1;
    }
    /* Drain initial STATUS lines (COMPILE_OK / ERR) with a short deadline. */
    struct pollfd pfd; pfd.fd = sv[0]; pfd.events = POLLIN; pfd.revents = 0;
    while (poll(&pfd, 1, 2000) > 0 && (pfd.revents & POLLIN)) {
        u32 t = 0, l = 0;
        unsigned char *pl = NULL;
        if (ipc_recv_timeout(sv[0], &t, &pl, &l, 2000) < 0) {
            close(fd);
            return -1;
        }
        if (t == GMSG_STATUS && pl) {
            pl[l < 60000 ? l : 60000] = 0;
            platform_emit_status((const char *)pl);
            if (cstr_starts_with((const char *)pl, "COMPILE_OK gen=")) {
                const char *eg = NULL;
                i64 parsed_gen = cstr_parse_i64_prefix((const char *)pl + 15, &eg);
                if (eg && eg != (const char *)pl + 15) {
                    g_rt.active_gen = (int)parsed_gen;
                    module_artifact_retain(g_rt.active_gen, fd);
                    os_mem_free(pl);
                    if (load_manifest_plugins(sv[0]) < 0) return -1;
                    jit_start_bg_clang(g_rt.active_gen);
                    return 0;
                }
            }
            if ((char *)cstr_find((const char *)pl, "ERR ")) {
                os_mem_free(pl);
                close(fd);
                return -1;
            }
        }
        os_mem_free(pl);
        pfd.revents = 0;
    }
    close(fd);
    return -1;
}

#else
static int spawn_guest(void) { return -1; }
#endif

int host_supervisor_init(const char *self_exe, const char *app_dir) {
    (void)app_dir;
    cstr_fmt(g_self_exe, sizeof(g_self_exe), "%s", self_exe);
    g_rt.split_mode = 1;
    draw_stream_init(&g_rt.draw_stream);
    if (spawn_guest() < 0) return -1;
    if (!commit_stage(0, 1)) return -1;
    bind_version(&projects.cursor, projects.initial);
    return 0;
}

int host_supervisor_alive(void) {
    return !g_rt.guest_dead && g_rt.guest_pid > 0;
}

void host_supervisor_note_frame(const FrameInput *in) {
    if (!in) return;
#ifdef USE_LIBTCC_JIT
    if (projects.initial) {
        int slot = g_rt.history_head;
        projects.ring[slot].tick = g_rt.history_total + 1;
        bind_version(&projects.ring[slot].version, latest_version());
    }
#endif
    g_rt.history_ring[g_rt.history_head] = *in;
    g_rt.history_head = (g_rt.history_head + 1) % INPUT_HISTORY_MAX;
    if (g_rt.history_len < INPUT_HISTORY_MAX) g_rt.history_len++;
    g_rt.history_total++;
}

/* Replay wire commands verbatim into Host DrawStream.
   backend_present() then renders Host DrawStream directly. */
static void replay_wire_commands(const unsigned char *payload, u32 payload_len) {
    if (!payload || payload_len < sizeof(FrameWireHeader)) return;
    const FrameWireHeader *hdr = (const FrameWireHeader *)payload;
    usize strings_len = (usize)hdr->title_len + hdr->tooltip_len;
    if (strings_len > payload_len - sizeof(FrameWireHeader)) return;
    const unsigned char *p = payload + sizeof(FrameWireHeader) + strings_len;
    const unsigned char *end = payload + payload_len;
    DrawStream *ds = &g_rt.draw_stream;
    draw_stream_reset(ds);
    for (u32 i = 0; i < hdr->cmd_count && (usize)(end - p) >= sizeof(WireCmd); i++) {
        /* Inline strings need not leave the next record aligned. */
        WireCmd record;
        memcpy(&record, p, sizeof(record));
        const WireCmd *w = &record;
        p += sizeof(WireCmd);
        switch (w->type) {
            case DRAW_CMD_CLIP:
                draw_stream_clip_raw(ds, mu_rect(w->u.rect.x, w->u.rect.y, w->u.rect.w, w->u.rect.h));
                break;
            case DRAW_CMD_SDF: {
                mu_SDFRect r;
                r.x = w->u.sdf.x;
                r.y = w->u.sdf.y;
                r.w = w->u.sdf.w;
                r.h = w->u.sdf.h;
                for (int j = 0; j < 4; ++j) {
                    u32 c = w->u.sdf.rgba[j];
                    r.colors[j] = mu_color(c & 255, (c >> 8) & 255, (c >> 16) & 255, c >> 24);
                    r.radii[j] = w->u.sdf.radii[j];
                }
                r.border = w->u.sdf.border;
                r.softness = w->u.sdf.softness;
                draw_stream_sdf_raw(ds, r);
                break;
            }
            case DRAW_CMD_RECT: {
                mu_Color c = mu_color(w->u.rect.rgba & 0xFF, (w->u.rect.rgba >> 8) & 0xFF,
                                      (w->u.rect.rgba >> 16) & 0xFF, (w->u.rect.rgba >> 24) & 0xFF);
                draw_stream_rect_raw(ds, mu_rect(w->u.rect.x, w->u.rect.y, w->u.rect.w, w->u.rect.h), c);
                break;
            }
            case DRAW_CMD_TEXT: {
                u32 sl = w->u.text.str_len;
                if (sl >= (u32)(end - p) || p[sl] != '\0') return;
                mu_Color c = mu_color(w->u.text.rgba & 0xFF, (w->u.text.rgba >> 8) & 0xFF,
                                      (w->u.text.rgba >> 16) & 0xFF, (w->u.text.rgba >> 24) & 0xFF);
                draw_stream_text_raw(ds, w->u.text.font_tag, mu_vec2(w->u.text.x, w->u.text.y),
                                     c, (const char *)p, (i32)sl);
                p += (usize)sl + 1;
                break;
            }
            case DRAW_CMD_ICON: {
                mu_Color c = mu_color(w->u.icon.rgba & 0xFF, (w->u.icon.rgba >> 8) & 0xFF,
                                      (w->u.icon.rgba >> 16) & 0xFF, (w->u.icon.rgba >> 24) & 0xFF);
                draw_stream_icon_raw(ds, w->u.icon.icon_id,
                                     mu_rect(w->u.icon.x, w->u.icon.y, w->u.icon.w, w->u.icon.h), c);
                break;
            }
            default: break;
        }
    }
}

static int read_crash_status(void) {
    int status = 0;
    pid_t r = waitpid(g_rt.guest_pid, &status, WNOHANG);
    if (r == g_rt.guest_pid) return status;
    return -1;
}

static void host_capture_snapshot(void) {
    fastc_prof_begin("host_capture_snapshot");
    if (ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_SNAPSHOT, NULL, 0, 1000) < 0) {
        fastc_prof_end();
        return;
    }
    u32 t = 0, l = 0;
    unsigned char *pl = NULL;
    if (ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l, 2000) < 0 || t != GMSG_STATE_BLOB) {
        os_mem_free(pl);
        fastc_prof_end();
        return;
    }
    if (l <= sizeof(GuestSnapshotHeader)) {
        os_mem_free(pl);
        fastc_prof_end();
        return;
    }
    GuestSnapshotHeader snapshot;
    memcpy(&snapshot, pl, sizeof(snapshot));
    if (snapshot.magic != GUEST_SNAPSHOT_MAGIC || snapshot.version != GUEST_SNAPSHOT_VERSION ||
        snapshot.committed_tick != g_rt.committed_tick) {
        os_mem_free(pl);
        fastc_prof_end();
        return;
    }
    const GuestShared *sh = (const GuestShared *)g_rt.crash_report;
    usize n = sh->undo_bytes;
    if (n > sizeof(sh->undo)) {
        os_mem_free(pl);
        fastc_prof_end();
        return;
    }
    unsigned char *history = n ? os_mem_alloc(n) : NULL;
    if (n && !history) {
        os_mem_free(pl);
        fastc_prof_end();
        return;
    }
    if (n) memcpy(history, sh->undo, n);
    os_mem_free(checkpoint_undo.data);
    checkpoint_undo.data = history;
    checkpoint_undo.bytes = n;
    os_mem_free(g_rt.state_snapshot);
    g_rt.state_snapshot = pl;
    g_rt.state_snapshot_len = l;
    g_rt.state_snapshot_frame = g_rt.committed_tick;
    bind_version(&projects.checkpoint, projects.cursor);
    g_rt.frames_since_snapshot = 0;
    fastc_prof_end();
}

int host_supervisor_step(const FrameInput *in, InputPrev prev, FrameOutput *out, int *crashed) {
    (void)prev;
    if (crashed) *crashed = 0;
    memset(out, 0, sizeof(*out));
    if (!host_supervisor_alive()) {
        if (crashed) *crashed = 1;
        return -1;
    }

    int slot = g_rt.history_head;
    host_supervisor_note_frame(in);
    ProjectVersion *version = projects.ring[slot].version;
    if (projects.initial && (!version || send_project(version) < 0)) goto dead;
    if (g_rt.crash_report) {
        GuestShared *sh = (GuestShared *)g_rt.crash_report;
        recorder_get_status(&sh->recorder_status);
    }
    /* Snapshot cadence is evaluated AFTER the step below (post-state), so
       snapshot_frame == history_total exactly at capture; tail replay then
       starts strictly after the snapshot frame. */
    if (ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_PREFILL, in, (u32)sizeof(*in), g_step_timeout_ms) < 0 ||
        ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_STEP, NULL, 0, g_step_timeout_ms) < 0) {
        goto dead;
    }
    {
        u32 l = 0;
        unsigned char *pl = NULL;
        fastc_prof_begin("ipc_wait_frame");
        int wrc = wait_frame(&pl, &l, 0);
        fastc_prof_end();
        if (wrc < 0) goto dead;
        if (!commit_stage(g_rt.history_total, 0)) {
            os_mem_free(pl);
            goto dead;
        }
        const GuestShared *stage = (const GuestShared *)g_rt.crash_report;
        if (stage->clipboard_pending && memchr(stage->clipboard, 0, sizeof(stage->clipboard)))
            backend_set_clipboard(stage->clipboard);
        if (stage->recorder_cmd == 1 && memchr(stage->recorder_path, 0, sizeof(stage->recorder_path))) {
            recorder_start(stage->recorder_path, stage->recorder_fps, g_rt.win_w, g_rt.win_h);
            g_rt.force_redraw = 1;
        } else if (stage->recorder_cmd == 2) {
            recorder_stop();
            g_rt.force_redraw = 1;
        }
        os_mem_free(g_wire_buf);
        g_wire_buf = pl;
        g_wire_len = l;
        if (l >= sizeof(FrameWireHeader)) {
            const FrameWireHeader *h = (const FrameWireHeader *)pl;
            out->did_draw = h->did_draw;
            out->want_continuous_redraw = h->want_continuous_redraw;
            out->want_hand_cursor = h->want_hand_cursor;
            out->font_px = h->font_px;
            out->window_size.x = h->window_width;
            out->window_size.y = h->window_height;
            out->copy_toast_timer = h->copy_toast_timer;
            out->copy_toast_pos.x = h->copy_toast_x;
            out->copy_toast_pos.y = h->copy_toast_y;
            /* Strings: point into wire buffer (valid until next step/recv). */
            const char *sp = (const char *)pl + sizeof(FrameWireHeader);
            out->window_title = h->title_len ? sp : "";
            sp += h->title_len;
            out->tooltip_text = h->tooltip_len ? sp : "";
            cstr_fmt(g_rt.last_tooltip, sizeof(g_rt.last_tooltip), "%s", out->tooltip_text);
            fastc_prof_begin("replay_wire_commands");
            replay_wire_commands(pl, l);
            fastc_prof_end();
        }
        g_rt.committed_tick = g_rt.history_total;
#ifdef USE_LIBTCC_JIT
        if (version) {
            bind_version(&projects.cursor, version);
            /* Only a successful live commit consumes queued commands.
               Replay never dispatches, and every step resets the queue. */
            const GuestShared *shared = (const GuestShared *)g_rt.crash_report;
            unsigned command_count = shared->project_command_count;
            unsigned command_used = shared->project_command_used;
            if (command_count > PROJECT_COMMAND_QUEUE_MAX) command_count = PROJECT_COMMAND_QUEUE_MAX;
            if (command_used > PROJECT_COMMAND_BUFFER_MAX) command_used = PROJECT_COMMAND_BUFFER_MAX;
            if (command_count > 0 && command_used > 0) {
                unsigned offsets[PROJECT_COMMAND_QUEUE_MAX];
                char buffer[PROJECT_COMMAND_BUFFER_MAX];
                memcpy(offsets, shared->project_command_offsets, command_count * sizeof(offsets[0]));
                memcpy(buffer, shared->project_command_buffer, command_used);
                for (unsigned index = 0; index < command_count; ++index) {
                    unsigned offset = offsets[index];
                    if (offset >= command_used) continue;
                    usize limit = command_used - offset;
                    const char *command = buffer + offset;
                    if (*command && memchr(command, 0, limit)) {
                        fastc_prof_begin("project_request");
                        project_request(command);
                        fastc_prof_end();
                    }
                }
            }
        }
#endif
        /* Post-step snapshot cadence: state now includes frame `in`. */
        u64 snap_every = 60;
        const char *env_snap = getenv("FASTC_SNAPSHOT_INTERVAL");
        if (env_snap && atoi(env_snap) > 0) snap_every = (u64)atoi(env_snap);
        if (g_rt.frames_since_snapshot++ >= snap_every || !g_rt.state_snapshot) host_capture_snapshot();
        return 0;
    }
dead: {
        int status = read_crash_status();
        if (status < 0) {
            /* Could be wedged (alive, no reply) or just slow to be reaped.
               Give it a grace window, then SIGKILL so the report path runs. */
            int reaped = 0;
            for (int i = 0; i < 20 && !reaped; i++) {
                usleep(10000);
                int st = read_crash_status();
                if (st >= 0) {
                    reaped = 1;
                    status = st;
                }
            }
            if (!reaped) {
                kill(g_rt.guest_pid, SIGKILL);
                int st2 = 0;
                if (waitpid(g_rt.guest_pid, &st2, 0) == g_rt.guest_pid) status = st2;
                else status = 9;
            }
        }
        g_rt.guest_pid = 0;
        g_rt.guest_dead = 1;
        CrashReport empty;
        memset(&empty, 0, sizeof(empty));
        const CrashReport *cr = g_rt.crash_report ? g_rt.crash_report : &empty;
        /* Wait briefly for seq to settle even. */
        for (int i = 0; i < 50 && g_rt.crash_report && (g_rt.crash_report->seq & 1u); i++) usleep(200);
        fill_overlay_from_report(cr, status);
        if (crashed) *crashed = 1;
        g_rt.guest_respawn_pending = 1;
        if (g_rt.guest_ipc_fd >= 0) {
            close(g_rt.guest_ipc_fd);
            g_rt.guest_ipc_fd = -1;
        }
        return -1;
    }
}

int host_supervisor_rpc(const char *packet, char *reply, usize cap) {
    if (!host_supervisor_alive()) {
        cstr_fmt(reply, cap, "ERR guest_unavailable (dead or wedged; see overlay/log)\n");
        return 0;
    }
    packet += strspn(packet, " \t");
    if (cstr_starts_with(packet, "eval")) {
        cstr_fmt(reply, cap, "ERR eval_disabled_in_split\n");
        return 1;
    }
    int reload = cstr_eq(packet, "reload") || cstr_eq(packet, "reload force");
    int sent;
    int pending_fd = -1;
    char candidate_schema[sizeof(runner_schema)];
#ifdef USE_LIBTCC_JIT
    char err[4096] = "";
    if (cstr_starts_with(packet, "reload plugin ")) {
        char pname[64] = "";
        s8 cur = s8_from_cstr(packet + 14);
        s8 w = s8_next_word(&cur);
        if (w.len <= 0) {
            cstr_fmt(reply, cap, "ERR bad_args cmd=reload_plugin\n");
            return 1;
        }
        s8_copy_z(w, pname, sizeof pname);
        int found = -1;
        for (int index = 0; index < FASTC_AUX_PLUGINS_MAX; ++index) {
            if (host_manifest[index].name[0] && cstr_eq(host_manifest[index].name, pname)) {
                found = index;
                break;
            }
        }
        if (found < 0) {
            cstr_fmt(reply, cap, "ERR unknown_plugin name=%s\n", pname);
            return 1;
        }
        if (send_aux_plugin_slot(g_rt.guest_ipc_fd, found + 1, &host_manifest[found], 1,
                                 reply, cap, err, sizeof err) < 0) {
            cstr_fmt(reply, cap, "ERR plugin_reload_failed plugin=%s %s\n", pname, err);
        }
        return 1;
    }
    if (cstr_starts_with(packet, "plugin load ")) {
        char pname[64] = "";
        char raw_dir[512] = "";
        s8 cur = s8_from_cstr(packet + 12);
        s8 w_name = s8_next_word(&cur);
        s8 w_dir = s8_next_word(&cur);
        s8_copy_z(w_name, pname, sizeof pname);
        s8_copy_z(w_dir, raw_dir, sizeof raw_dir);
        if (w_name.len <= 0 || w_dir.len <= 0 || !valid_dynamic_plugin_name(pname)) {
            cstr_fmt(reply, cap, "ERR bad_args cmd=plugin_load usage=\"plugin load <name> <dir>\"\n");
            return 1;
        }
        char resolved_dir[512];
        if (raw_dir[0] == '/') {
            cstr_fmt(resolved_dir, sizeof resolved_dir, "%s", raw_dir);
        } else {
            char probe[1024];
            cstr_fmt(probe, sizeof probe, "%s/%s/app.c", g_rt.app_dir, raw_dir);
            if (access(probe, R_OK) == 0) {
                cstr_fmt(resolved_dir, sizeof resolved_dir, "%s/%s", g_rt.app_dir, raw_dir);
            } else {
                cstr_fmt(resolved_dir, sizeof resolved_dir, "%s", raw_dir);
            }
        }
        int slot_index = -1;
        int is_reload = 0;
        for (int index = 0; index < FASTC_AUX_PLUGINS_MAX; ++index) {
            if (host_manifest[index].name[0] && cstr_eq(host_manifest[index].name, pname)) {
                slot_index = index;
                is_reload = 1;
                break;
            }
        }
        if (slot_index < 0) {
            for (int index = 0; index < FASTC_AUX_PLUGINS_MAX; ++index) {
                if (!host_manifest[index].name[0]) {
                    slot_index = index;
                    break;
                }
            }
        }
        if (slot_index < 0) {
            cstr_fmt(reply, cap, "ERR no_free_plugin_slots max=%d\n", FASTC_AUX_PLUGINS_MAX);
            return 1;
        }
        PluginManifestEntry candidate;
        memset(&candidate, 0, sizeof candidate);
        cstr_fmt(candidate.name, sizeof candidate.name, "%s", pname);
        cstr_fmt(candidate.dir, sizeof candidate.dir, "%s", resolved_dir);
        if (send_aux_plugin_slot(g_rt.guest_ipc_fd, slot_index + 1, &candidate, is_reload,
                                 reply, cap, err, sizeof err) < 0) {
            cstr_fmt(reply, cap, "ERR plugin_load_failed plugin=%s %s\n", pname, err);
            return 1;
        }
        host_manifest[slot_index] = candidate;
        if (slot_index + 1 > host_manifest_count) host_manifest_count = slot_index + 1;
        return 1;
    }
    if (cstr_starts_with(packet, "plugin unload ")) {
        char pname[64] = "";
        s8 cur = s8_from_cstr(packet + 14);
        s8 w = s8_next_word(&cur);
        if (w.len <= 0) {
            cstr_fmt(reply, cap, "ERR bad_args cmd=plugin_unload\n");
            return 1;
        }
        s8_copy_z(w, pname, sizeof pname);
        int found = -1;
        for (int index = 0; index < FASTC_AUX_PLUGINS_MAX; ++index) {
            if (host_manifest[index].name[0] && cstr_eq(host_manifest[index].name, pname)) {
                found = index;
                break;
            }
        }
        if (found < 0) {
            cstr_fmt(reply, cap, "ERR unknown_plugin name=%s\n", pname);
            return 1;
        }
        i32 slot_id = (i32)(found + 1);
        if (ipc_send(g_rt.guest_ipc_fd, GMSG_AUX_UNLOAD, &slot_id, sizeof(slot_id)) < 0) {
            cstr_fmt(reply, cap, "ERR guest_unavailable\n");
            return 1;
        }
        u32 t = 0, l = 0;
        unsigned char *pl = NULL;
        if (ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l, 3000) < 0 || t != GMSG_REPLY || !pl) {
            os_mem_free(pl);
            cstr_fmt(reply, cap, "ERR guest_unavailable\n");
            return 1;
        }
        usize copy = l < cap - 1 ? l : cap - 1;
        memcpy(reply, pl, copy);
        reply[copy] = '\0';
        int ok = (!cstr_starts_with((const char *)pl, "OK ")) == 0;
        os_mem_free(pl);
        if (ok) {
            memset(&host_manifest[found], 0, sizeof host_manifest[found]);
        }
        return 1;
    }
    if (reload) {
        char *schema;
        int fd = compile_app_module(&schema, err, sizeof(err));
        if (fd < 0) {
            cstr_fmt(reply, cap, "ERR compile_error kept_gen=%d %s\n", g_rt.active_gen, err);
            return 1;
        }
        s8_copy_z(s8_from_cstr(schema), candidate_schema, sizeof candidate_schema);
        sent = send_candidate(g_rt.guest_ipc_fd, GMSG_MODULE, schema, (u32)(usize)cstr_len(schema), fd);
        os_mem_free(schema);
        if (sent == 0) pending_fd = fd;
        else close(fd);
    } else if (cstr_starts_with(packet, "probe set ")) {
        const char *code = packet + 10;
        i32 args[2];
        for (int i = 0; i < 2; i++) {
            char *end;
            errno = 0;
            i64 n = strtol(code, &end, 10);
            if (errno || code == end || (*end != ' ' && *end != '\t') ||
                n < INT_MIN || n > INT_MAX || (!i && (n < 0 || n >= PROBE_SLOTS))) {
                cstr_fmt(reply, cap, "ERR bad_args cmd=probe_set\n");
                return 1;
            }
            args[i] = (i32)n;
            code = end + strspn(end, " \t");
        }
        int fd = module_compile_probe(code, err, sizeof(err));
        if (fd < 0) {
            cstr_fmt(reply, cap, "ERR probe_compile_failed %s\n", err);
            return 1;
        }
        sent = send_candidate(g_rt.guest_ipc_fd, GMSG_PROBE_MODULE, args, sizeof(args), fd);
        close(fd);
    } else
#endif
    {
        sent = ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_GENERIC, packet, (u32)(usize)cstr_len(packet), 2000);
    }
    if (sent < 0) {
        if (pending_fd >= 0) close(pending_fd);
        cstr_fmt(reply, cap, "ERR guest_unavailable (send failed)\n");
        return 0;
    }
    u32 t = 0, l = 0;
    unsigned char *pl = NULL;
    if (ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l, 5000) < 0 || t != GMSG_REPLY) {
        if (pending_fd >= 0) close(pending_fd);
        os_mem_free(pl);
        cstr_fmt(reply, cap, "ERR guest_unavailable (no reply; wedged?)\n");
        return 0;
    }
    int reload_ok = 0;
    if (reload && cstr_starts_with((const char *)pl, "OK gen=")) {
        const char *eg = NULL;
        i64 parsed_gen = cstr_parse_i64_prefix((const char *)pl + 7, &eg);
        if (eg && eg != (const char *)pl + 7) {
            g_rt.active_gen = (int)parsed_gen;
            reload_ok = 1;
        }
    }
    if (reload_ok) {
#ifdef USE_LIBTCC_JIT
        if (pending_fd >= 0) {
            module_artifact_retain(g_rt.active_gen, pending_fd);
            pending_fd = -1;
        }
#endif
        /* Never fall back to the previous module's checkpoint if capture fails. */
        os_mem_free(g_rt.state_snapshot);
        g_rt.state_snapshot = NULL;
        g_rt.state_snapshot_len = 0;
        os_mem_free(checkpoint_undo.data);
        memset(&checkpoint_undo, 0, sizeof(checkpoint_undo));
        s8_copy_z(s8_from_cstr(candidate_schema), runner_schema, sizeof runner_schema);
        if (!commit_stage(g_rt.committed_tick, 1)) {
            os_mem_free(pl);
            cstr_fmt(reply, cap, "ERR invalid_state_stage\n");
            shutdown(g_rt.guest_ipc_fd, SHUT_RDWR);
            return 0;
        }
#ifdef USE_LIBTCC_JIT
        jit_start_bg_clang(g_rt.active_gen);
#endif
        host_capture_snapshot();
    }
    if (pending_fd >= 0) close(pending_fd);
    usize n = l < cap - 1 ? l : cap - 1;
    memcpy(reply, pl, n);
    reply[n] = '\0';
    os_mem_free(pl);
    return 1;
}

static int recovery_failed(const char *stage, u64 tick) {
    cstr_fmt(g_rt.recovery_error_stage, sizeof(g_rt.recovery_error_stage), "%s", stage);
    g_rt.recovery_error_tick = tick;
    int status = 0;
    if (g_rt.guest_pid > 0) {
        if (waitpid(g_rt.guest_pid, &status, WNOHANG) == 0) {
            kill(g_rt.guest_pid, SIGKILL);
            while (waitpid(g_rt.guest_pid, &status, 0) < 0 && errno == EINTR) {}
        }
        g_rt.guest_pid = 0;
    }
    if (g_rt.guest_ipc_fd >= 0) {
        close(g_rt.guest_ipc_fd);
        g_rt.guest_ipc_fd = -1;
    }
    g_rt.guest_dead = 1;
    g_rt.guest_respawn_pending = 1;
    CrashReport empty = {0};
    fill_overlay_from_report(g_rt.crash_report ? g_rt.crash_report : &empty, status);
    char line[256];
    cstr_fmt(line, sizeof(line), "GUEST_RECOVERY_FAILED stage=%s tick=%llu committed=%llu", stage, (u64)tick, (u64)g_rt.committed_tick);
    platform_emit_status(line);
    cstr_fmt(g_rt.overlay.title, sizeof(g_rt.overlay.title), "GUEST RECOVERY FAILED");
    if (cstr_cmp(stage, "reproduced_crash") != 0 || !g_rt.overlay.src_line)
        cstr_fmt(g_rt.overlay.summary, sizeof(g_rt.overlay.summary), "%s", line);
    return -1;
}

static int replay_range(u64 base, u64 target, int restore);

int host_timeline_seek(u64 target) {
    int restore = target < g_rt.committed_tick;
    u64 base = restore ? g_rt.state_snapshot_frame : g_rt.committed_tick;
    if (!host_supervisor_alive() || !g_rt.state_snapshot || target < base ||
        target > g_rt.history_total || g_rt.history_total - base > (u64)g_rt.history_len) return -1;
    g_rt.timeline_paused = 1;
    if (target == g_rt.committed_tick) return 0;
    if (replay_range(base, target, restore) < 0) {
        g_rt.timeline_paused = 0;
        return -1;
    }
    int index = (g_rt.history_head + INPUT_HISTORY_MAX - 1 - (int)(g_rt.history_total-target)) % INPUT_HISTORY_MAX;
    g_rt.prev_input = g_rt.history_ring[index];
    g_rt.has_prev_input = 1;
    return 0;
}

int host_supervisor_respawn_with_replay(void) {
    u64 base = g_rt.state_snapshot ? g_rt.state_snapshot_frame : 0;
    u64 target = projects.initial && g_rt.timeline_paused ? g_rt.committed_tick : g_rt.history_total;
    g_rt.recovery_error_stage[0] = 0;
    g_rt.recovery_error_tick = 0;
    if (base > target || target - base > (u64)g_rt.history_len)
        return recovery_failed("history_gap", base + 1);
    if (g_rt.guest_pid > 0) {
        int st;
        if (waitpid(g_rt.guest_pid, &st, WNOHANG) == 0) {
            kill(g_rt.guest_pid, SIGKILL);
            while (waitpid(g_rt.guest_pid, &st, 0) < 0 && errno == EINTR) {}
        }
        g_rt.guest_pid = 0;
    }
    if (g_rt.guest_ipc_fd >= 0) {
        close(g_rt.guest_ipc_fd);
        g_rt.guest_ipc_fd = -1;
    }
    if (g_rt.crash_report) {
        munmap(g_rt.crash_report, sizeof(GuestShared));
        g_rt.crash_report = NULL;
    }
    if (g_rt.guest_memfd >= 0) {
        close(g_rt.guest_memfd);
        g_rt.guest_memfd = -1;
    }
    if (spawn_guest() < 0) return recovery_failed("spawn", base);
    return replay_range(base, target, 1);
}

static int replay_range(u64 base, u64 target, int restore) {
    ProjectVersion *version = !restore ? projects.cursor : base ? projects.checkpoint : projects.initial;
    if (projects.initial && !version) return recovery_failed("project_history_gap", base);
    if (send_project(version) < 0) return recovery_failed("project_transfer", base);
    if (restore && g_rt.state_snapshot) {
        GuestSnapshotHeader snapshot;
        if (g_rt.state_snapshot_len <= sizeof(snapshot) || g_rt.state_snapshot_len > GMSG_MAX_PAYLOAD)
            return recovery_failed("restore", base);
        memcpy(&snapshot, g_rt.state_snapshot, sizeof(snapshot));
        GuestShared *sh = (GuestShared *)g_rt.crash_report;
        sh->undo_bytes = checkpoint_undo.bytes;
        if (checkpoint_undo.bytes) memcpy(sh->undo, checkpoint_undo.data, checkpoint_undo.bytes);
        if (snapshot.committed_tick != base ||
            ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_RESTORE, g_rt.state_snapshot,
                             (u32)g_rt.state_snapshot_len, 2000) < 0)
            return recovery_failed("restore", base);
        u32 t = 0, l = 0;
        unsigned char *pl = NULL;
        int ok = ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l, 2000) == 0 &&
                 t == GMSG_REPLY && l == (usize)cstr_len("OK state_pushed\n") &&
                 memcmp(pl, "OK state_pushed\n", l) == 0;
        os_mem_free(pl);
        if (!ok) return recovery_failed("restore", base);
        char line[256];
        cstr_fmt(line, sizeof(line), "GUEST_RESTORED snapshot_frame=%llu tail=%llu", (u64)base, (u64)(target-base));
        platform_emit_status(line);
    } else if (restore) platform_emit_status("GUEST_RESTORE none (replaying full history from fresh state)");

    int n = (int)(target - base);
    int start = (g_rt.history_head - (int)(g_rt.history_total - base) + INPUT_HISTORY_MAX) % INPUT_HISTORY_MAX;
    /* Do not publish intermediate replay progress. */
    for (int i = 0; i < n; i++) {
        u64 tick = base + (u64)i + 1;
        int slot = (start+i) % INPUT_HISTORY_MAX;
        FrameInput *hin = &g_rt.history_ring[slot];
        if (projects.initial) {
            version = projects.ring[slot].version;
            if (!version || projects.ring[slot].tick != tick)
                return recovery_failed("project_history_gap", tick);
            if (send_project(version) < 0) return recovery_failed("project_transfer", tick);
        }
        unsigned char *pl = NULL;
        u32 l = 0;
        if (ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_PREFILL, hin, sizeof(*hin), g_step_timeout_ms) < 0 ||
            ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_STEP, NULL, 0, g_step_timeout_ms) < 0 ||
            wait_frame(&pl, &l, 1) < 0) {
            os_mem_free(pl);
            const char *stage = g_rt.crash_report && g_rt.crash_report->magic == CRASH_REPORT_MAGIC
                                  ? "reproduced_crash" : "replay";
            return recovery_failed(stage, tick);
        }
        os_mem_free(pl);
    }
    if (!commit_stage(target, 1)) return recovery_failed("state_stage", target);
    bind_version(&projects.cursor, version);
    g_rt.committed_tick = target;
    g_rt.guest_respawn_pending = 0;
    platform_emit_status("GUEST_REPLAY_DONE");
    return 0;
}

/* Emergency Guest termination from the frame loop: SIGTERM, grace, SIGKILL.
   Marks the Guest dead and raises the crash overlay WITHOUT a CrashReport
   (operator-initiated). Returns 1 if a guest was killed. */
int host_supervisor_kill_guest(int grace_ms) {
    if (g_rt.guest_pid <= 0) return 0;
    kill(g_rt.guest_pid, SIGTERM);
    int st = 0;
    int reaped = 0;
    for (int waited = 0; waited < grace_ms && !reaped; waited += 10) {
        usleep(10000);
        if (waitpid(g_rt.guest_pid, &st, WNOHANG) == g_rt.guest_pid) reaped = 1;
    }
    if (!reaped) {
        kill(g_rt.guest_pid, SIGKILL);
        waitpid(g_rt.guest_pid, &st, 0);
    }
    if (g_rt.guest_ipc_fd >= 0) {
        close(g_rt.guest_ipc_fd);
        g_rt.guest_ipc_fd = -1;
    }
    CrashOverlay *ov = &g_rt.overlay;
    memset(ov, 0, sizeof(*ov));
    ov->active = 1;
    ov->is_runtime_crash = 1;
    ov->failed_gen = g_rt.active_gen;
    ov->kept_gen = g_rt.active_gen;
    cstr_fmt(ov->title, sizeof(ov->title), "GUEST KILLED (operator)");
    cstr_fmt(ov->summary, sizeof(ov->summary), "Guest terminated via guest_kill; use reload to respawn");
    g_rt.guest_pid = 0;
    g_rt.guest_dead = 1;
    g_rt.guest_respawn_pending = 1;
    platform_emit_status("GUEST_KILLED");
    return 1;
}

void host_supervisor_shutdown(void) {
    if (g_rt.guest_ipc_fd >= 0) {
        ipc_send(g_rt.guest_ipc_fd, GMSG_SHUTDOWN, NULL, 0);
        close(g_rt.guest_ipc_fd);
        g_rt.guest_ipc_fd = -1;
    }
    if (g_rt.guest_pid > 0) {
        int st = 0;
        pid_t r = 0;
        for (int i = 0; i < 50; ++i) {
            r = waitpid(g_rt.guest_pid, &st, WNOHANG);
            if (r != 0) break;
            usleep(1000);
        }
        if (r == 0) {
            kill(g_rt.guest_pid, SIGTERM);
            waitpid(g_rt.guest_pid, &st, 0);
        }
        g_rt.guest_pid = 0;
    }
    bind_version(&projects.initial, NULL);
    bind_version(&projects.checkpoint, NULL);
    bind_version(&projects.cursor, NULL);
    bind_version(&projects.latest, NULL);
    for (int i = 0; i < INPUT_HISTORY_MAX; ++i) bind_version(&projects.ring[i].version, NULL);
    if (projects.host_view_map) {
        munmap(projects.host_view_map, PROJECT_VIEW_MAP_BYTES);
        projects.host_view_map = NULL;
        projects.host_view_bound = 0;
    }
    page_pool_shutdown(&projects.meta_pool);
    page_pool_shutdown(&projects.tree_pool);
    projects.pools_sent = 0;
    projects.sent = 0;
    os_mem_free(g_wire_buf);
    g_wire_buf = NULL;
#ifdef USE_LIBTCC_JIT
    module_artifact_clear();
#endif
}


static void reset_session_input(void) {
    /* Clear the contiguous input fields, including pending backend events. */
    memset((unsigned char *)&g_rt + offsetof(PlatformRuntime, mouse_pos), 0,
           offsetof(PlatformRuntime, start_time_ns) - offsetof(PlatformRuntime, mouse_pos));
    g_rt.start_time_ns = platform_now_ns();
    memset(&g_rt.step_in_scratch, 0, sizeof(g_rt.step_in_scratch));
    memset(&g_rt.step_out_scratch, 0, sizeof(g_rt.step_out_scratch));
    g_rt.history_head = g_rt.history_len = 0;
    g_rt.history_total = g_rt.committed_tick = 0;
    g_rt.timeline_paused = 0;
    g_rt.force_redraw = 1;
}

int host_switch_app(const char *canonical_path) {
    if (!canonical_path || !*canonical_path || (usize)cstr_len(canonical_path) >= sizeof(g_rt.app_dir) ||
        !g_self_exe[0] || g_rt.is_guest) return 0;
    char dir[sizeof(g_rt.app_dir)];
    s8_copy_z(s8_from_cstr(canonical_path), dir, sizeof dir);
    host_supervisor_shutdown();
    g_wire_len = 0;
    probes_shutdown_all();
    reset_session_input();
    os_mem_free(committed.pair);
    memset(&committed, 0, sizeof(committed));
    runner_schema[0] = 0;
    os_mem_free(checkpoint_undo.data);
    memset(&checkpoint_undo, 0, sizeof(checkpoint_undo));
    os_mem_free(g_rt.state_snapshot);
    g_rt.state_snapshot = NULL;
    g_rt.state_snapshot_len = 0;
    g_rt.state_snapshot_frame = g_rt.frames_since_snapshot = 0;
    g_rt.active_gen = 0;
    g_rt.has_crash_repro = g_rt.has_repro_prev_input = 0;
    memset(&g_rt.overlay, 0, sizeof(g_rt.overlay));
    draw_stream_reset(&g_rt.draw_stream);
    s8_copy_z(s8_from_cstr(dir), g_rt.app_dir, sizeof g_rt.app_dir);
    cstr_fmt(g_rt.app_c_path, sizeof(g_rt.app_c_path), "%s/app.c", dir);
    cstr_fmt(g_rt.app_state_path, sizeof(g_rt.app_state_path), "%s/app_state.h", dir);
    g_rt.app_mtim = g_rt.state_mtim = (struct timespec){0};
    return host_supervisor_respawn_with_replay() == 0;
}

int host_resume_blob(const void *data, usize len) {
    GuestSnapshotHeader header;
    if (!data || len <= sizeof(header) || len > GMSG_MAX_PAYLOAD ||
        !host_supervisor_alive() || g_rt.history_total || g_rt.committed_tick) return 0;
    memcpy(&header, data, sizeof(header));
    if (header.magic != GUEST_SNAPSHOT_MAGIC || header.version != GUEST_SNAPSHOT_VERSION) return 0;
    unsigned char *copy = os_mem_alloc(len);
    if (!copy) return 0;
    header.committed_tick = header.has_prev_input = 0;
    memset(&header.prev_input, 0, sizeof(header.prev_input));
    memcpy(copy, &header, sizeof(header));
    memcpy(copy + sizeof(header), (const unsigned char *)data + sizeof(header), len - sizeof(header));

    /* Keep the original baseline available for recovery if restore fails. */
    unsigned char *old = g_rt.state_snapshot;
    usize old_len = g_rt.state_snapshot_len;
    usize old_undo_bytes = checkpoint_undo.bytes;
    checkpoint_undo.bytes = 0;
    g_rt.state_snapshot = copy;
    g_rt.state_snapshot_len = len;
    if (replay_range(0, 0, 1) < 0) {
        checkpoint_undo.bytes = old_undo_bytes;
        g_rt.state_snapshot = old;
        g_rt.state_snapshot_len = old_len;
        os_mem_free(copy);
        /* A rejected disk save must not strand an otherwise usable app. */
        if (host_supervisor_respawn_with_replay() == 0)
            memset(&g_rt.overlay, 0, sizeof(g_rt.overlay));
        return 0;
    }
    os_mem_free(old);
    reset_session_input();
    g_rt.state_snapshot_frame = g_rt.frames_since_snapshot = 0;
    /* Capture the current schema and any changes made by reloaded(). */
    host_capture_snapshot();
    return 1;
}

int host_save_blob(void) {
    if (!committed.bytes || committed.tick != g_rt.committed_tick) return 0;
    if ((!g_rt.state_snapshot || g_rt.state_snapshot_frame != committed.tick) && host_supervisor_alive())
        host_capture_snapshot();
    return g_rt.state_snapshot && g_rt.state_snapshot_len > sizeof(GuestSnapshotHeader) &&
           g_rt.state_snapshot_frame == committed.tick;
}

#define HOST_HANDOFF_MAGIC   0x4643484FU /* "FCHO" */
#define HOST_HANDOFF_VERSION 2u

typedef struct {
    u32  magic;
    u32  version;
    i32  win_x;
    i32  win_y;
    i32  win_w;
    i32  win_h;
    i32  win_has_pos;
    i32  win_maximized;
    u32  snapshot_len;
    u32  undo_len;
    char app_dir[256];
} HostHandoffHeader;

void host_window_clamp(WindowGeometry *geom, int work_x, int work_y, int work_w, int work_h) {
    if (!geom) return;
    if (work_w < HOST_WIN_MIN_W) work_w = HOST_WIN_MIN_W;
    if (work_h < HOST_WIN_MIN_H) work_h = HOST_WIN_MIN_H;
    if (geom->w < HOST_WIN_MIN_W) geom->w = HOST_WIN_MIN_W;
    if (geom->h < HOST_WIN_MIN_H) geom->h = HOST_WIN_MIN_H;
    if (geom->w > work_w) geom->w = work_w;
    if (geom->h > work_h) geom->h = work_h;
    if (geom->has_pos) {
        int max_x = work_x + work_w - geom->w;
        int max_y = work_y + work_h - geom->h;
        if (max_x < work_x) max_x = work_x;
        if (max_y < work_y) max_y = work_y;
        if (geom->x > max_x) geom->x = max_x;
        if (geom->y > max_y) geom->y = max_y;
        if (geom->x < work_x) geom->x = work_x;
        if (geom->y < work_y) geom->y = work_y;
    }
    geom->maximized &= 3;
}

static int window_state_path(char out_path[PATH_MAX], int create_dir) {
    const char *base = getenv("XDG_STATE_HOME");
    int fallback = !base || *base != '/';
    if (fallback) base = getenv("HOME");
    if (!base || *base != '/') return 0;
    char dir[PATH_MAX];
    int len = cstr_fmt(dir, sizeof(dir), "%s%s/fastc", base, fallback ? "/.local/state" : "");
    if (len <= 0 || len >= PATH_MAX - 32) return 0;
    if (create_dir) {
        for (char *cursor = dir + 1;; ++cursor) {
            if (*cursor && *cursor != '/') continue;
            char saved = *cursor;
            *cursor = '\0';
            if (mkdir(dir, 0700) != 0 && errno != EEXIST) return 0;
            *cursor = saved;
            if (!saved) break;
        }
    }
    return cstr_fmt(out_path, PATH_MAX, "%s/window.conf", dir) < PATH_MAX;
}

int host_window_state_load(WindowGeometry *out) {
    if (!out) return 0;
    char path[PATH_MAX];
    if (!window_state_path(path, 0)) return 0;
    FILE *file = fopen(path, "r");
    if (!file) return 0;
    WindowGeometry parsed;
    memset(&parsed, 0, sizeof(parsed));
    int have_w = 0, have_h = 0;
    char line[128];
    while (fgets(line, sizeof(line), file)) {
        s8_cut_result kv = s8_cut(s8_from_cstr(line), '=');
        if (!kv.ok) continue;
        s8 k = s8_trim(kv.head);
        i64 val64 = 0;
        if (k.len <= 0 || !s8_parse_i64(kv.tail, &val64)) continue;
        char key[32];
        s8_copy_z(k, key, sizeof key);
        int val = (int)val64;
        if (cstr_eq(key, "x")) parsed.x = val;
        else if (cstr_eq(key, "y")) parsed.y = val;
        else if (cstr_eq(key, "w")) {
            parsed.w = val;
            have_w = 1;
        }
        else if (cstr_eq(key, "h")) {
            parsed.h = val;
            have_h = 1;
        }
        else if (cstr_eq(key, "has_pos")) parsed.has_pos = val ? 1 : 0;
        else if (cstr_eq(key, "maximized")) parsed.maximized = val & 3;
    }
    fclose(file);
    if (!have_w || !have_h || parsed.w < 100 || parsed.h < 100 ||
        parsed.w > 65535 || parsed.h > 65535) return 0;
    *out = parsed;
    return 1;
}

int host_window_state_save(const WindowGeometry *geom) {
    if (!geom || geom->w < HOST_WIN_MIN_W || geom->h < HOST_WIN_MIN_H) return 0;
    char path[PATH_MAX];
    if (!window_state_path(path, 1)) return 0;
    char temp_path[PATH_MAX + 16];
    int temp_len = cstr_fmt(temp_path, sizeof(temp_path), "%s.tmp.XXXXXX", path);
    if (temp_len < 0 || (usize)temp_len >= sizeof(temp_path)) return 0;
    int fd = mkstemp(temp_path);
    if (fd < 0) return 0;
    FILE *file = fdopen(fd, "w");
    if (!file) {
        close(fd);
        unlink(temp_path);
        return 0;
    }
    int ok = fprintf(file, "x=%d\ny=%d\nw=%d\nh=%d\nhas_pos=%d\nmaximized=%d\n",
                     (int)geom->x, (int)geom->y, (int)geom->w, (int)geom->h,
                     geom->has_pos ? 1 : 0, (int)(geom->maximized & 3)) > 0 &&
             fflush(file) == 0;
    if (fclose(file) != 0) ok = 0;
    if (!ok || rename(temp_path, path) != 0) {
        unlink(temp_path);
        return 0;
    }
    return 1;
}

static int handoff_header_valid(const HostHandoffHeader *header) {
    if (!header) return 0;
    if (header->magic != HOST_HANDOFF_MAGIC || header->version != HOST_HANDOFF_VERSION) return 0;
    if (!memchr(header->app_dir, 0, sizeof(header->app_dir))) return 0;
    if (header->win_w < HOST_WIN_MIN_W || header->win_w > 65535 ||
        header->win_h < HOST_WIN_MIN_H || header->win_h > 65535) return 0;
    if (header->snapshot_len > GMSG_MAX_PAYLOAD) return 0;
    if (header->undo_len > sizeof(((GuestShared *)0)->undo)) return 0;
    if (header->snapshot_len > 0 && header->snapshot_len <= sizeof(GuestSnapshotHeader)) return 0;
    return 1;
}

int host_handoff_peek(const char *path, WindowGeometry *out_geom,
                      char *out_app_dir, usize app_dir_cap) {
    if (!path || !path[0]) return 0;
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    HostHandoffHeader header;
    int valid = fread(&header, sizeof(header), 1, file) == 1 && handoff_header_valid(&header);
    fclose(file);
    if (!valid) {
        unlink(path);
        return 0;
    }
    if (out_geom) {
        out_geom->x = header.win_x;
        out_geom->y = header.win_y;
        out_geom->w = header.win_w;
        out_geom->h = header.win_h;
        out_geom->has_pos = header.win_has_pos ? 1 : 0;
        out_geom->maximized = header.win_maximized & 3;
    }
    if (out_app_dir && app_dir_cap > 0 && header.app_dir[0])
        cstr_fmt(out_app_dir, app_dir_cap, "%s", header.app_dir);
    return 1;
}

int host_handoff_save(const char *path, const WindowGeometry *geom) {
    if (!path || !path[0]) return 0;
    if (g_rt.split_mode && host_supervisor_alive()) host_capture_snapshot();

    HostHandoffHeader header;
    memset(&header, 0, sizeof(header));
    header.magic = HOST_HANDOFF_MAGIC;
    header.version = HOST_HANDOFF_VERSION;
    header.win_x = geom ? geom->x : 0;
    header.win_y = geom ? geom->y : 0;
    header.win_w = (geom && geom->w >= HOST_WIN_MIN_W) ? geom->w : 1280;
    header.win_h = (geom && geom->h >= HOST_WIN_MIN_H) ? geom->h : 800;
    header.win_has_pos = (geom && geom->has_pos) ? 1 : 0;
    header.win_maximized = geom ? (geom->maximized & 3) : 0;
    cstr_fmt(header.app_dir, sizeof(header.app_dir), "%s", g_rt.app_dir);

    const unsigned char *snapshot_data = NULL;
    const unsigned char *undo_data = NULL;
    if (g_rt.state_snapshot &&
        g_rt.state_snapshot_len > sizeof(GuestSnapshotHeader) &&
        g_rt.state_snapshot_len <= GMSG_MAX_PAYLOAD) {
        header.snapshot_len = (u32)g_rt.state_snapshot_len;
        snapshot_data = g_rt.state_snapshot;
        if (checkpoint_undo.data && checkpoint_undo.bytes > 0 &&
            checkpoint_undo.bytes <= sizeof(((GuestShared *)0)->undo)) {
            header.undo_len = (u32)checkpoint_undo.bytes;
            undo_data = checkpoint_undo.data;
        }
    }

    char temp_path[1024];
    int temp_len = cstr_fmt(temp_path, sizeof(temp_path), "%s.tmp.XXXXXX", path);
    if (temp_len < 0 || (usize)temp_len >= sizeof(temp_path)) return 0;
    int fd = mkstemp(temp_path);
    if (fd < 0) return 0;
    FILE *file = fdopen(fd, "wb");
    if (!file) {
        close(fd);
        unlink(temp_path);
        return 0;
    }
    int ok = fwrite(&header, sizeof(header), 1, file) == 1 &&
             (!header.snapshot_len || fwrite(snapshot_data, 1, header.snapshot_len, file) == header.snapshot_len) &&
             (!header.undo_len || fwrite(undo_data, 1, header.undo_len, file) == header.undo_len) &&
             fflush(file) == 0;
    if (fclose(file) != 0) ok = 0;
    if (!ok || rename(temp_path, path) != 0) {
        unlink(temp_path);
        return 0;
    }
    return 1;
}

int host_handoff_restore(const char *path) {
    if (!path || !path[0]) return 0;
    FILE *file = fopen(path, "rb");
    unlink(path);
    if (!file) return 0;

    HostHandoffHeader header;
    if (fread(&header, sizeof(header), 1, file) != 1 || !handoff_header_valid(&header)) {
        fclose(file);
        return 0;
    }
    if (header.snapshot_len == 0) {
        fclose(file);
        return 1;
    }
    if (!g_rt.split_mode || !host_supervisor_alive() || g_rt.history_total || g_rt.committed_tick) {
        fclose(file);
        return 0;
    }

    unsigned char *snapshot_bytes = (unsigned char *)os_mem_alloc(header.snapshot_len);
    unsigned char *undo_bytes = header.undo_len ? (unsigned char *)os_mem_alloc(header.undo_len) : NULL;
    if (!snapshot_bytes || (header.undo_len && !undo_bytes)) {
        os_mem_free(snapshot_bytes);
        os_mem_free(undo_bytes);
        fclose(file);
        return 0;
    }
    int read_ok = fread(snapshot_bytes, 1, header.snapshot_len, file) == header.snapshot_len &&
                  (!header.undo_len || fread(undo_bytes, 1, header.undo_len, file) == header.undo_len) &&
                  fgetc(file) == EOF && !ferror(file);
    fclose(file);
    if (!read_ok) {
        os_mem_free(snapshot_bytes);
        os_mem_free(undo_bytes);
        return 0;
    }

    GuestSnapshotHeader guest_header;
    memcpy(&guest_header, snapshot_bytes, sizeof(guest_header));
    if (guest_header.magic != GUEST_SNAPSHOT_MAGIC || guest_header.version != GUEST_SNAPSHOT_VERSION) {
        os_mem_free(snapshot_bytes);
        os_mem_free(undo_bytes);
        return 0;
    }
    guest_header.committed_tick = 0;
    guest_header.has_prev_input = 0;
    memset(&guest_header.prev_input, 0, sizeof(guest_header.prev_input));
    memcpy(snapshot_bytes, &guest_header, sizeof(guest_header));

    unsigned char *old_snapshot = g_rt.state_snapshot;
    usize old_snapshot_len = g_rt.state_snapshot_len;
    unsigned char *old_undo = checkpoint_undo.data;
    usize old_undo_bytes = checkpoint_undo.bytes;

    g_rt.state_snapshot = snapshot_bytes;
    g_rt.state_snapshot_len = header.snapshot_len;
    checkpoint_undo.data = undo_bytes;
    checkpoint_undo.bytes = header.undo_len;

    if (replay_range(0, 0, 1) < 0) {
        g_rt.state_snapshot = old_snapshot;
        g_rt.state_snapshot_len = old_snapshot_len;
        checkpoint_undo.data = old_undo;
        checkpoint_undo.bytes = old_undo_bytes;
        os_mem_free(snapshot_bytes);
        os_mem_free(undo_bytes);
        if (host_supervisor_respawn_with_replay() == 0)
            memset(&g_rt.overlay, 0, sizeof(g_rt.overlay));
        return 0;
    }

    os_mem_free(old_snapshot);
    os_mem_free(old_undo);
    reset_session_input();
    g_rt.state_snapshot_frame = g_rt.frames_since_snapshot = 0;
    host_capture_snapshot();
    platform_emit_status("HOST_HANDOFF_RESTORED");
    return 1;
}

void host_poll_binary_update(double now_sec) {
    if (!g_rt.exe_path[0] || g_rt.exe_ino == 0) return;
    struct stat current;
    if (stat(g_rt.exe_path, &current) != 0) {
        g_rt.exe_change_seen_sec = 0.0;
        return;
    }
    int changed = (current.st_dev != g_rt.exe_dev ||
                   current.st_ino != g_rt.exe_ino ||
                   current.st_size != g_rt.exe_size ||
                   !platform_timespec_eq(current.st_mtim, g_rt.exe_mtim));
    if (!changed) {
        g_rt.exe_change_seen_sec = 0.0;
        return;
    }
    if (g_rt.host_outdated) return;

    int pending_matches = g_rt.exe_change_seen_sec > 0.0 &&
                          current.st_ino == g_rt.exe_pending_ino &&
                          current.st_size == g_rt.exe_pending_size &&
                          platform_timespec_eq(current.st_mtim, g_rt.exe_pending_mtim);
    if (!pending_matches) {
        g_rt.exe_pending_ino = current.st_ino;
        g_rt.exe_pending_size = current.st_size;
        g_rt.exe_pending_mtim = current.st_mtim;
        g_rt.exe_change_seen_sec = now_sec;
        return;
    }
    if (now_sec - g_rt.exe_change_seen_sec >= 0.25 &&
        current.st_size > 0 && access(g_rt.exe_path, X_OK) == 0) {
        g_rt.host_outdated = 1;
        __atomic_store_n(&g_rt.snap_host_outdated, 1, __ATOMIC_RELAXED);
        g_rt.force_redraw = 1;
        char status_line[1100];
        cstr_fmt(status_line, sizeof(status_line), "HOST_OUTDATED path=%s", g_rt.exe_path);
        platform_emit_status(status_line);
        fprintf(stderr, "[host] binary updated on disk: %s\n", g_rt.exe_path);
    }
}

/* ================= Guest audio forwarding (IPC to Host) ================= */
/* Wire payload: {float freq; int32 ms; float vol; int32 frames; int32 channels;
   float samples[frames*channels]} — freq<0 means raw push (no tone gen). */
int guest_audio_tone_fwd(f32 freq, i32 ms, f32 vol) {
    struct { f32 freq; i32 ms; f32 vol; i32 frames; i32 channels; } hdr;
    hdr.freq = freq;
    hdr.ms = ms;
    hdr.vol = vol;
    hdr.frames = 0;
    hdr.channels = 0;
    if (ipc_send(g_rt.guest_ipc_fd, GMSG_AUDIO, &hdr, (u32)sizeof(hdr)) < 0) return 0;
    return ms > 0 ? (i32)((double)ms * 0.001 * HOST_AUDIO_SAMPLE_RATE) : 0;
}

int guest_audio_push_fwd(const f32 *s, i32 frames, i32 ch) {
    if (!s || frames <= 0) return 0;
    struct { f32 freq; i32 ms; f32 vol; i32 frames; i32 channels; } hdr;
    hdr.freq = -1.0f;
    hdr.ms = 0;
    hdr.vol = 0.0f;
    hdr.frames = frames;
    hdr.channels = ch;
    usize bytes = (usize)frames * (usize)ch * sizeof(f32);
    unsigned char *buf = (unsigned char *)os_mem_alloc(sizeof(hdr) + bytes);
    if (!buf) return 0;
    memcpy(buf, &hdr, sizeof(hdr));
    memcpy(buf + sizeof(hdr), s, bytes);
    int ok = ipc_send(g_rt.guest_ipc_fd, GMSG_AUDIO, buf, (u32)(sizeof(hdr) + bytes)) == 0;
    os_mem_free(buf);
    return ok ? frames : 0;
}
