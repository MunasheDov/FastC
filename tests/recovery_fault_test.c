/* Direct IPC fault-injection test against real `bin/fastc --guest`:
 * 1. Direct inspection of GuestSnapshotHeader.prev_input in GMSG_STATE_BLOB.
 * 2. Fail-closed rejection of malformed GMSG_RESTORE payloads (truncated, bad
 *    magic, bad version, NaN settings, corrupt FCSC v1 body) without corrupting
 *    live Guest state. */
#define _GNU_SOURCE
#include "os.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <libtcc.h>
#include <math.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fastc.h"
#include "guest_ipc.h"
#include "modules.h"
#include "schema.h"

#define MODULE_SEALS (F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL)

static void tcc_err(void *opaque, const char *msg) {
    (void)opaque;
    os_stderr_fmt("tcc: %s\n", msg);
}

static int write_all(int fd, const void *buf, usize n) {
    const unsigned char *p = buf;
    while (n > 0) {
        isize r = send(fd, p, n, MSG_NOSIGNAL);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        p += r;
        n -= (usize)r;
    }
    return 0;
}

static int read_all(int fd, void *buf, usize n) {
    unsigned char *p = buf;
    while (n > 0) {
        isize r = recv(fd, p, n, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        p += r;
        n -= (usize)r;
    }
    return 0;
}

static int send_msg(int fd, u32 type, const void *data, u32 len) {
    u32 hdr[2] = { type, len };
    if (write_all(fd, hdr, sizeof(hdr)) < 0) return -1;
    if (len && write_all(fd, data, len) < 0) return -1;
    return 0;
}

static int recv_msg(int fd, u32 *type, unsigned char **out, u32 *len) {
    u32 hdr[2];
    if (read_all(fd, hdr, sizeof(hdr)) < 0) return -1;
    *type = hdr[0];
    *len = hdr[1];
    unsigned char *buf = os_mem_alloc((usize)hdr[1] + 1);
    if (!buf) return -1;
    if (hdr[1] && read_all(fd, buf, hdr[1]) < 0) {
        os_mem_free(buf);
        return -1;
    }
    buf[hdr[1]] = 0;
    *out = buf;
    return 0;
}

static int send_sealed_fd(int sock, int fd) {
    union { struct cmsghdr align; unsigned char bytes[CMSG_SPACE(sizeof(int))]; } ctrl = {0};
    char marker = 'M';
    struct iovec io = { &marker, 1 };
    struct msghdr msg = { .msg_iov = &io, .msg_iovlen = 1,
                          .msg_control = ctrl.bytes, .msg_controllen = sizeof(ctrl.bytes) };
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(fd));
    MemoryCopy(CMSG_DATA(c), &fd, sizeof(fd));
    return sendmsg(sock, &msg, MSG_NOSIGNAL) == 1 ? 0 : -1;
}

static int compile_demo_module(void) {
    TCCState *s = tcc_new();
    assert(s);
    tcc_set_error_func(s, NULL, tcc_err);
    tcc_set_options(s, "-g -fPIC");
    assert(tcc_set_output_type(s, TCC_OUTPUT_DLL) == 0);
    assert(tcc_add_include_path(s, "apps/demo") == 0);
    assert(tcc_add_include_path(s, "include") == 0);
    assert(tcc_add_include_path(s, "third_party/stb") == 0);
    char src[1024];
    cstr_fmt(src, sizeof(src), "#include <app.c>\n"
             "typedef struct { unsigned abi,descriptor_size,state_size,app_size,bounds,capabilities; char name[64]; } ModuleDescriptor;\n"
             "const ModuleDescriptor fastc_descriptor = {%d,(unsigned)sizeof(ModuleDescriptor),(unsigned)sizeof(AppState),(unsigned)sizeof(App),0,0,\"demo\"};\n", FASTC_MODULE_ABI);
    assert(tcc_compile_string(s, src) == 0);
    int fd = memfd_create("fault-test-mod", MFD_ALLOW_SEALING | MFD_CLOEXEC);
    assert(fd >= 0);
    char path[64];
    cstr_fmt(path, sizeof(path), "/proc/self/fd/%d", fd);
    assert(tcc_output_file(s, path) == 0);
    assert(fcntl(fd, F_ADD_SEALS, MODULE_SEALS) == 0);
    tcc_delete(s);
    return fd;
}

static void expect_restore_err(int sock, const void *payload, u32 len, const char *prefix) {
    assert(send_msg(sock, GMSG_RESTORE, payload, len) == 0);
    u32 t = 0, l = 0;
    unsigned char *pl = NULL;
    assert(recv_msg(sock, &t, &pl, &l) == 0);
    assert(t == GMSG_REPLY && cstr_starts_with((const char *)pl, prefix));
    os_mem_free(pl);
}

int main(void) {
    int sv[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    int mfd = memfd_create("fault-test-shared", 0);
    assert(mfd >= 0 && ftruncate(mfd, 40 * 1024 * 1024) == 0);
    int mod_fd = compile_demo_module();

    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        close(sv[0]);
        close(mod_fd);
        char fda[32], mfda[32];
        cstr_fmt(fda, sizeof(fda), "%d", sv[1]);
        cstr_fmt(mfda, sizeof(mfda), "%d", mfd);
        execl("./bin/fastc", "./bin/fastc", "--guest", "--app", "apps/demo",
              "--ipc-fd", fda, "--crash-fd", mfda, (char *)NULL);
        _exit(127);
    }
    close(sv[1]);

    const char *schema = "typedef struct { int32 counter; int32 step_size; } AppState;";
    assert(send_msg(sv[0], GMSG_MODULE, schema, (u32)(usize)cstr_len(schema)) == 0);
    assert(send_sealed_fd(sv[0], mod_fd) == 0);
    close(mod_fd);

    u32 t = 0, l = 0;
    unsigned char *pl = NULL;
    assert(recv_msg(sv[0], &t, &pl, &l) == 0);
    assert(t == GMSG_STATUS && (!cstr_starts_with((char *)pl, "COMPILE_OK gen=1")) == 0);
    os_mem_free(pl);

    /* Step one frame with distinctive input state and verify snapshot prev_input. */
    FrameInput in = {0};
    in.screen_w = 800;
    in.screen_h = 600;
    in.dt = 0.025f;
    in.mouse_x = 123.5f;
    in.mouse_y = 45.25f;
    in.keys_held['k' >> 5] |= (1u << ('k' & 31));
    assert(send_msg(sv[0], GMSG_PREFILL, &in, (u32)sizeof(in)) == 0);
    assert(send_msg(sv[0], GMSG_STEP, NULL, 0) == 0);
    assert(recv_msg(sv[0], &t, &pl, &l) == 0);
    assert(t == GMSG_FRAME);
    os_mem_free(pl);

    assert(send_msg(sv[0], GMSG_SNAPSHOT, NULL, 0) == 0);
    unsigned char *snap = NULL;
    u32 snap_len = 0;
    assert(recv_msg(sv[0], &t, &snap, &snap_len) == 0);
    assert(t == GMSG_STATE_BLOB && snap_len > sizeof(GuestSnapshotHeader));

    GuestSnapshotHeader hdr;
    MemoryCopy(&hdr, snap, sizeof(hdr));
    assert(hdr.magic == GUEST_SNAPSHOT_MAGIC);
    assert(hdr.version == GUEST_SNAPSHOT_VERSION);
    assert(hdr.committed_tick == 1);
    assert(hdr.has_prev_input == 1);
    assert(hdr.prev_input.mouse_x == 123.5f && hdr.prev_input.mouse_y == 45.25f);
    assert(hdr.prev_input.dt == 0.025f);
    assert((hdr.prev_input.keys_held['k' >> 5] & (1u << ('k' & 31))) != 0);
    assert(cstr_eq(hdr.settings.title, "Counter"));
    /* Verify primary AppState payload is a valid self-describing FCSC v1 blob. */
    assert(hdr.app_state_len >= FC_WIRE_HEADER_BYTES);
    FcWireHeader fc_hdr;
    assert(fc_schema_validate_blob(snap + sizeof(GuestSnapshotHeader), hdr.app_state_len, &fc_hdr, NULL, 0));
    assert(fc_hdr.magic[0] == 'F' && fc_hdr.magic[1] == 'C' && fc_hdr.magic[2] == 'S' && fc_hdr.magic[3] == 'C');
    assert(fc_hdr.wire_ver == FC_WIRE_VER);
    assert((fc_hdr.flags & FC_WIRE_HAS_TABLE) != 0);

    /* Fault injection: malformed GMSG_RESTORE payloads must fail closed. */
    unsigned char tiny[16] = {0};
    expect_restore_err(sv[0], tiny, sizeof(tiny), "ERR invalid_snapshot");

    unsigned char *bad = os_mem_alloc(snap_len);
    assert(bad);
    MemoryCopy(bad, snap, snap_len);
    GuestSnapshotHeader hbad = hdr;
    hbad.magic ^= 1u;
    MemoryCopy(bad, &hbad, sizeof(hbad));
    expect_restore_err(sv[0], bad, snap_len, "ERR invalid_snapshot");

    hbad = hdr;
    hbad.version = 99u;
    MemoryCopy(bad, &hbad, sizeof(hbad));
    expect_restore_err(sv[0], bad, snap_len, "ERR invalid_snapshot");

    hbad = hdr;
    hbad.settings.window_size.x = NAN;
    MemoryCopy(bad, &hbad, sizeof(hbad));
    expect_restore_err(sv[0], bad, snap_len, "ERR invalid_snapshot");

    MemoryCopy(bad, snap, snap_len);
    for (usize i = sizeof(GuestSnapshotHeader); i < snap_len; i++) bad[i] = 0xFF;
    expect_restore_err(sv[0], bad, snap_len, "ERR state_restore_failed");

    /* Single-bit CRC32 flip in FCSC payload must fail closed. */
    MemoryCopy(bad, snap, snap_len);
    bad[snap_len - 1] ^= 0x01;
    expect_restore_err(sv[0], bad, snap_len, "ERR state_restore_failed");

    /* Corrupt FCSC wire_ver with valid CRC32 must fail closed. */
    MemoryCopy(bad, snap, snap_len);
    {
        u8 *fc = bad + sizeof(GuestSnapshotHeader);
        fc[4] = 99u;
        fc[5] = 0u;
        u32 crc = fc_crc32(fc, 28);
        /* Recompute CRC over header[0..28] + payload[32..len] */
        usize flen = hdr.app_state_len;
        u8 *tmp = os_mem_alloc(flen - 4u);
        assert(tmp);
        MemoryCopy(tmp, fc, 28);
        MemoryCopy(tmp + 28, fc + FC_WIRE_HEADER_BYTES, flen - FC_WIRE_HEADER_BYTES);
        crc = fc_crc32(tmp, flen - 4u);
        os_mem_free(tmp);
        fc[28] = (u8)(crc & 0xFFu);
        fc[29] = (u8)((crc >> 8) & 0xFFu);
        fc[30] = (u8)((crc >> 16) & 0xFFu);
        fc[31] = (u8)((crc >> 24) & 0xFFu);
    }
    expect_restore_err(sv[0], bad, snap_len, "ERR state_restore_failed");

    /* Truncated FCSC header must fail closed. */
    MemoryCopy(bad, snap, snap_len);
    hbad = hdr;
    hbad.app_state_len = 12u;
    MemoryCopy(bad, &hbad, sizeof(hbad));
    expect_restore_err(sv[0], bad, (u32)sizeof(GuestSnapshotHeader) + 12u, "ERR state_restore_failed");

    /* v2 envelope checks: aux_plugin_count / aux_section_len / app_state_len mismatches must fail closed. */
    MemoryCopy(bad, snap, snap_len);
    hbad = hdr;
    hbad.app_state_len += 4u;
    MemoryCopy(bad, &hbad, sizeof(hbad));
    expect_restore_err(sv[0], bad, snap_len, "ERR invalid_snapshot");

    MemoryCopy(bad, snap, snap_len);
    hbad = hdr;
    hbad.aux_plugin_count = 1u;
    hbad.aux_section_len = 0u;
    MemoryCopy(bad, &hbad, sizeof(hbad));
    expect_restore_err(sv[0], bad, snap_len, "ERR invalid_snapshot");

    /* Appending a corrupt aux plugin entry after valid primary AppState must reject atomically. */
    {
        AuxPluginStateEntryHeader fake_aux;
        MemoryZero(&fake_aux, sizeof(fake_aux));
        cstr_fmt(fake_aux.name, sizeof(fake_aux.name), "bogus_plugin");
        fake_aux.data_len = 8u;
        u32 aux_total = (u32)sizeof(fake_aux) + 8u;
        unsigned char *bad_aux = os_mem_alloc(snap_len + aux_total);
        assert(bad_aux);
        MemoryCopy(bad_aux, snap, snap_len);
        hbad = hdr;
        hbad.aux_plugin_count = 1u;
        hbad.aux_section_len = aux_total;
        MemoryCopy(bad_aux, &hbad, sizeof(hbad));
        MemoryCopy(bad_aux + snap_len, &fake_aux, sizeof(fake_aux));
        for (usize k = 0; k < 8u; ++k) bad_aux[snap_len + sizeof(fake_aux) + k] = 0xFF;
        expect_restore_err(sv[0], bad_aux, snap_len + aux_total, "ERR state_restore_failed");
        os_mem_free(bad_aux);
    }

    /* Live Guest state must remain intact after rejected restores. */
    const char *dump_cmd = "dump state";
    assert(send_msg(sv[0], GMSG_GENERIC, dump_cmd, (u32)(usize)cstr_len(dump_cmd)) == 0);
    assert(recv_msg(sv[0], &t, &pl, &l) == 0);
    assert(t == GMSG_REPLY && (char *)cstr_find((char *)pl, "counter = 0") && (char *)cstr_find((char *)pl, "step_size = 1"));
    os_mem_free(pl);

    assert(send_msg(sv[0], GMSG_SHUTDOWN, NULL, 0) == 0);
    int st = 0;
    assert(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    os_mem_free(bad);
    os_mem_free(snap);
    close(sv[0]);
    close(mfd);
    os_stdout_fmt("recovery fault-injection: PASS\n");
    return 0;
}
