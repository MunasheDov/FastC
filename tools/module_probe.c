/* Module feasibility gate. The compiler process never loads candidate code. */
#define _GNU_SOURCE
#include "os.h"
#include <libtcc.h>
#define DRAW_STREAM_OPS
#include "fastc.h"
#include "../apps/demo/app_state.h"
extern void fastc_register_bounds(App *, void (*)(void *, usize));
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <assert.h>
#include <time.h>
#include <sys/time.h>

typedef struct { unsigned abi, descriptor_size, state_size; } ModuleDescriptor;
static double milliseconds(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec*1000.0+t.tv_nsec/1000000.0;
}

/* Bounds callback, not a signal handler. Capture module-relative location
 * before exiting; Host can symbolize without executing module code. */
static int fault_socket = -1;
static unsigned active_generation;
typedef struct { unsigned magic, generation; u64 offset; } FaultRecord;
void tcc_backtrace(const char *format, ...) {
    (void)format;
    void *pc;
    Dl_info info={0};
    FaultRecord fault={0x4641554c, active_generation, 0};
    /* TCC x86-64 uses frame pointers. Skip bounds-runtime frames. */
    void **frame=__builtin_frame_address(0);
    for(int i=0; frame && i<12; i++) {
        pc=(char *)frame[1]-1;
        if(dladdr(pc, &info) && info.dli_sname) {
            if((!cstr_starts_with(info.dli_sname, "__bound_"))!=0) {
                fault.offset=(u64)pc-(u64)info.dli_fbase;
                break;
            }
        }
        if((u64)frame[0]-(u64)frame>65536)break;
        frame=frame[0];
    }
    if(fault_socket>=0)send(fault_socket, &fault, sizeof(fault), MSG_NOSIGNAL);
    os_stderr_fmt("EVENT FAULT generation=%u module_offset=0x%llx kind=bounds\n", fault.generation, fault.offset);
    _exit(75);
}
static void diagnostic(void *p, const char *s) {
    (void)p;
    os_stderr_fmt("compiler: %s\n", s);
}
static int transfer(int sock, int fd, int generation) {
    char control[CMSG_SPACE(sizeof(int))]={0};
    struct iovec io={&generation, sizeof(generation)};
    struct msghdr msg={0};msg.msg_iov=&io;msg.msg_iovlen=1;
    msg.msg_control=control;
    msg.msg_controllen=sizeof(control);
    struct cmsghdr *c=CMSG_FIRSTHDR(&msg);c->cmsg_level=SOL_SOCKET;c->cmsg_type=SCM_RIGHTS;c->cmsg_len=CMSG_LEN(sizeof(int));
    MemoryCopy(CMSG_DATA(c), &fd, sizeof(fd));
    return sendmsg(sock, &msg, MSG_NOSIGNAL)==sizeof(generation)?0:-1;
}
static int receive(int sock, int *generation) {
    char control[CMSG_SPACE(sizeof(int))]={0};
    struct iovec io={generation, sizeof(*generation)};
    struct msghdr msg={0};msg.msg_iov=&io;msg.msg_iovlen=1;msg.msg_control=control;msg.msg_controllen=sizeof(control);
    if(recvmsg(sock, &msg, MSG_CMSG_CLOEXEC)!=sizeof(*generation))return -1;
    struct cmsghdr *c=CMSG_FIRSTHDR(&msg);
    if(msg.msg_flags&(MSG_TRUNC|MSG_CTRUNC)||!c||c->cmsg_level!=SOL_SOCKET||c->cmsg_type!=SCM_RIGHTS||c->cmsg_len!=CMSG_LEN(sizeof(int)))return -1;
    int fd;
    MemoryCopy(&fd, CMSG_DATA(c), sizeof(fd));
    return fd;
}
/* Run real guest callbacks and the native UI encoder, without a display. */
static int demo_runner(int sock, int bounds) {
    static DrawStream ds;
    static App app __attribute__((aligned(64)));
    static AppState state __attribute__((aligned(64)));
    draw_stream_init(&ds);
    fastc_init(&app, &ds, NULL);
    void *active = NULL;
    int active_fd = -1;
    char title[64] = {0};
    for (int gen = 0; gen < 2; ++gen) {
        int id, fd = receive(sock, &id);
        if (fd < 0 || id != gen || fcntl(fd, F_GET_SEALS) !=
            (F_SEAL_WRITE|F_SEAL_SEAL|F_SEAL_GROW|F_SEAL_SHRINK)) return 21;
        char path[64];
        cstr_fmt(path, sizeof(path), "/proc/self/fd/%d", fd);
        void *module = dlopen(path, RTLD_NOW|RTLD_LOCAL);
        if (!module) {
            os_stderr_fmt("%s\n", dlerror());
            return 22;
        }
        const ModuleDescriptor *desc = dlsym(module, "module_descriptor");
        void (*setup)(App *, AppState *) = dlsym(module, "setup");
        void (*draw)(App *, AppState *) = dlsym(module, "draw");
        if (!desc || desc->abi != 1 || desc->descriptor_size != sizeof(*desc) ||
            desc->state_size != sizeof(state) || !draw || !setup) return 23;
        active_generation = gen;
        if (bounds) {
            void (*reg)(void *, usize) = dlsym(module, "__bound_new_region");
            if (!reg) return 24;
            reg(&app, sizeof(app));
            reg(&state, sizeof(state));
            fastc_register_bounds(&app, reg);
        }
        if (!active) {
            setup(&app, &state);
            if (!app.window.title || cstr_cmp(app.window.title, "Counter")) return 25;
            cstr_fmt(title, sizeof(title), "%s", app.window.title);
            app.window.title = title;
        } else {
            fastc_reset_ui(&app);
            dlclose(active);
            close(active_fd);
        }
        active = module;
        active_fd = fd;
        FrameInput in = {.screen_w=800, .screen_h=600, .mouse_x=50, .mouse_y=70};
        for (int frame = 0; frame < 3; ++frame) {
            in.mouse_went_down = in.mouse_went_up = frame == 1 ? 1u << MOUSE_BUTTON_LEFT : 0;
            fastc_begin(&app, &in, NULL);
            draw(&app, &state);
            FrameOutput out = fastc_end(&app);
            if (!out.did_draw || cstr_cmp(out.window_title, "Counter")) return 26;
        }
        char expected[32];
        cstr_fmt(expected, sizeof(expected), "Counter: %d ", gen + 1);
        int found = 0;
        for (u32 ci = 0; ci < ds.cmd_count; ++ci)
            if (ds.cmds[ci].type == DRAW_CMD_TEXT && (char *)cstr_find(draw_stream_text_str(&ds, &ds.cmds[ci]), expected)) found = 1;
        if (!found || state.counter != gen + 1 || state.step_size != 1) {
            os_stderr_fmt(
                "demo_runner: gen=%d expected counter=%d step_size=1 text=\"%s\" after click at (%.0f,%.0f), got counter=%d step_size=%d text_found=%d (ensure + Increment covers (50,70))\n",
                gen, gen + 1, expected, (double)in.mouse_x, (double)in.mouse_y,
                state.counter, state.step_size, found);
            return 27;
        }
        if (send(sock, &state.counter, sizeof(state.counter), MSG_NOSIGNAL) != sizeof(state.counter)) return 28;
    }
    fastc_shutdown(&app);
    draw_stream_free(&ds);
    dlclose(active);
    close(active_fd);
    return 0;
}
static int runner(int sock, int bounds) {
    fault_socket=sock;
    char env_buf[128];
    if (os_env_get("FASTC_PROBE_DEMO", env_buf, sizeof env_buf)) return demo_runner(sock, bounds);
    void *active=NULL;
    int active_fd=-1, (*tick)(int*)=NULL;
    int state=40;
    for(int i=0;i<5;i++) {
        int generation, fd=receive(sock, &generation);
        if(fd<0)return 10;
        int seals=fcntl(fd, F_GET_SEALS), required=F_SEAL_WRITE|F_SEAL_GROW|F_SEAL_SHRINK|F_SEAL_SEAL;
        if(seals<0 || (seals&required)!=required)return 11;
        char path[64];
        cstr_fmt(path, sizeof(path), "/proc/self/fd/%d", fd);
        double start=milliseconds();
        void *candidate=dlopen(path, RTLD_NOW|RTLD_LOCAL);
        if (!candidate) os_stderr_fmt("candidate rejected: %s\n", dlerror());
        const ModuleDescriptor *desc=candidate?dlsym(candidate, "module_descriptor"):NULL;
        int (*next)(int*)=candidate?dlsym(candidate, "tick"):NULL;
        int valid=desc&&desc->abi==1&&desc->descriptor_size==sizeof(*desc)&&desc->state_size==sizeof(state)&&next;
        os_stderr_fmt("candidate=%d load_validate_ms=%.3f accepted=%d\n", generation, milliseconds()-start, valid);
        if(valid){
            if(bounds){
                void (*reg)(void*, u64)=dlsym(candidate, "__bound_new_region");
                if(!reg)return 13;
                reg(&state, sizeof(state));
            }
            if(active)dlclose(active);
            if(active_fd>=0)close(active_fd);
            active=candidate;
            active_fd=fd;
            tick=next;
            active_generation=(unsigned)generation;
        } else {
            if(candidate)dlclose(candidate);
            close(fd);
        }
        if(!tick)return 14;
        int reply[3]={generation, valid, tick(&state)};
        if(send(sock, reply, sizeof(reply), MSG_NOSIGNAL)!=sizeof(reply))return 15;
    }
    if (os_env_get("FASTC_PROBE_FAULT", env_buf, sizeof env_buf)) {
        int (*fault)(int)=dlsym(active, "fault");
        if(!fault)return 16;
        if (cstr_eq(env_buf, "state")) {
            int (*read_state)(int *, int)=dlsym(active, "state_fault");
            if (!read_state || read_state(&state, 0)!=49) return 18;
            read_state(&state, 1);
        } else fault(10);
        return 17;
    }
    dlclose(active);
    close(active_fd);
    return 0;
}
static int compile_module(int bounds, int version, int increment) {
    int fd=memfd_create("fastc-module", MFD_ALLOW_SEALING|MFD_CLOEXEC);
    if(fd<0)return -1;
    char path[64], src[512];
    cstr_fmt(path, sizeof(path), "/proc/self/fd/%d", fd);
    cstr_fmt(src, sizeof(src), "struct Descriptor {unsigned abi,descriptor_size,state_size;}; const struct Descriptor module_descriptor={%d,sizeof(struct Descriptor),%u}; int tick(int *state){return *state += %d;} \n#line 10 \"fixture.c\"\nint fault(int index){int values[2]={1,2};return values[index];}\nint state_fault(int *p,int index){return p[index];}\n", version, increment==4?999u:(unsigned)sizeof(int), increment);
    if(increment==5)cstr_fmt(src, sizeof(src), "extern int missing_module_dependency(void); int tick(int *s){return missing_module_dependency();}");
    if(increment==6)cstr_fmt(src, sizeof(src), "int deliberately_invalid( {");
    TCCState *s = tcc_new();
    if (!s) {
        close(fd);
        return -1;
    }
    tcc_set_error_func(s, NULL, diagnostic);
    tcc_set_options(s, bounds?"-b -fPIC":"-fPIC");
    tcc_set_output_type(s, TCC_OUTPUT_DLL);
    char runtime_buf[512], bt_buf[512], demo_buf[32];
    const char *runtime = os_env_get("FASTC_BOUNDS_OBJECT", runtime_buf, sizeof runtime_buf) ? runtime_buf : NULL;
    const char *bt = os_env_get("FASTC_BACKTRACE_OBJECT", bt_buf, sizeof bt_buf) ? bt_buf : NULL;
    if (os_env_get("FASTC_PROBE_DEMO", demo_buf, sizeof demo_buf)) {
        tcc_add_include_path(s, "include");
        tcc_add_include_path(s, "third_party/unravel");
        tcc_add_include_path(s, "apps/demo");
        cstr_fmt(src, sizeof(src), "#include \"app.c\"\nstruct Descriptor {unsigned abi,descriptor_size,state_size;}; const struct Descriptor module_descriptor={1,sizeof(struct Descriptor),sizeof(AppState)};\n");
    }
    int ok=tcc_compile_string(s, src)==0;
    if(bounds)ok=ok&&runtime&&bt&&tcc_add_file(s, runtime)==0&&tcc_add_file(s, bt)==0;
    ok=ok&&tcc_output_file(s, path)==0;
    tcc_delete(s);
    if(!ok||fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE|F_SEAL_GROW|F_SEAL_SHRINK|F_SEAL_SEAL)<0) {
        close(fd);
        return -1;
    }
    return fd;
}
int main(int argc, char **argv) {
    if (argc == 4 && cstr_eq(argv[1], "--runner")) {
        return runner((int)cstr_parse_i64_prefix(argv[2], NULL), (int)cstr_parse_i64_prefix(argv[3], NULL));
    }
    if (argc > 1 && cstr_eq(argv[1], "--usage")) {
        os_stdout_fmt("module-probe [--bounds]: sealed modules over SCM_RIGHTS to exec runner; generation/ABI rejection tests.\nBounds requires FASTC_BOUNDS_OBJECT and FASTC_BACKTRACE_OBJECT. FASTC_PROBE_FAULT=stack|state tests fail-stop exit 75. FASTC_PROBE_DEMO=1 runs two generations of apps/demo headlessly.\n");
        return 0;
    }
    int bounds=argc>1&&cstr_eq(argv[1], "--bounds"), sv[2];
    if(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv))return 1;
    pid_t child=fork();
    if(child<0)return 2;
    if(!child) {
        close(sv[0]);
        char fd[32];
        cstr_fmt(fd, sizeof(fd), "%d", sv[1]);
        execl("/proc/self/exe", "module-probe", "--runner", fd, bounds?"1":"0", NULL);
        _exit(127);
    }
    close(sv[1]);
    int expected[]={41, 43, 45, 47, 49};
    struct timeval timeout={5, 0};
    setsockopt(sv[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(sv[0], SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    int active_fd=-1;
    char demo_flag[32], fault_flag[64];
    if (os_env_get("FASTC_PROBE_DEMO", demo_flag, sizeof demo_flag)) {
        for (int i=0; i<2; ++i) {
            int fd=compile_module(bounds, 1, 0), count=0;
            if (fd<0 || transfer(sv[0], fd, i)<0) return 29;
            close(fd);
            if (recv(sv[0], &count, sizeof(count), 0)!=sizeof(count) || count!=i+1) {
                int status = 0;
                waitpid(child, &status, 0);
                if (WIFEXITED(status))
                    os_stderr_fmt("demo failed generation=%d exit=%d\n", i, WEXITSTATUS(status));
                else if (WIFSIGNALED(status))
                    os_stderr_fmt("demo failed generation=%d signal=%d\n", i, WTERMSIG(status));
                else
                    os_stderr_fmt("demo failed generation=%d status=%d\n", i, status);
                return 30;
            }
            os_stdout_fmt("demo generation=%d counter=%d bounds=%d\n", i, count, bounds);
        }
        close(sv[0]);
        int status;
        return waitpid(child, &status, 0)==child && status==0 ? 0 : 31;
    }
    for(int i=0;i<5;i++){
        if(i==2)assert(compile_module(bounds, 1, 6)<0); /* compiler error leaves runner untouched */
        double start=milliseconds();
        int fd = compile_module(bounds, i == 2 ? 99 : 1, i + 1);
        if (fd < 0) {
            kill(child, 9);
            waitpid(child, NULL, 0);
            return 3;
        }
        os_stderr_fmt("candidate=%d compile_seal_ms=%.3f\n", i, milliseconds()-start);
        assert(transfer(sv[0], fd, i)==0);
        if(i==1)active_fd=fd;
        else close(fd);
        int reply[3];
        assert(recv(sv[0], reply, sizeof(reply), 0)==sizeof(reply));
        assert(reply[0]==i&&reply[1]==(i<2)&&reply[2]==expected[i]);
    }
    if (bounds && os_env_get("FASTC_PROBE_FAULT", fault_flag, sizeof fault_flag)) {
        FaultRecord fault={0};
        assert(recv(sv[0], &fault, sizeof(fault), 0)==sizeof(fault));
        assert(fault.magic==0x4641554c&&fault.generation==1&&fault.offset!=0);
        char fd_path[64], off_hex[32];
        cstr_fmt(fd_path, sizeof(fd_path), "/proc/%llu/fd/%d", os_pid(), active_fd);
        cstr_fmt(off_hex, sizeof(off_hex), "0x%llx", fault.offset);
        const char *argv_a2l[] = { "addr2line", "-f", "-e", fd_path, off_hex, NULL };
        u8 *out_buf = NULL;
        usize out_len = 0;
        i32 code = -1;
        if (!os_exec_capture(NULL, argv_a2l, NULL, 2000, 16384, &out_buf, &out_len, &code) || code != 0 || !out_buf) {
            os_mem_free(out_buf);
            return 19;
        }
        s8 rem = s8_from_parts(out_buf, (isize)out_len);
        s8_cut_result l1 = s8_cut(rem, '\n');
        s8_cut_result l2 = s8_cut(l1.tail, '\n');
        if (!l1.ok || l2.head.len == 0) {
            os_mem_free(out_buf);
            return 19;
        }
        char function[128], source[512];
        s8_copy_z(l1.head, function, sizeof function);
        s8_copy_z(l2.head, source, sizeof source);
        os_mem_free(out_buf);
        int state_case = cstr_eq(fault_flag, "state");
        os_stderr_fmt("Host symbolized: %s\n%s\n", function, source);
        if (!cstr_eq(function, state_case ? "state_fault" : "fault") ||
            !cstr_find(source, state_case ? "fixture.c:11" : "fixture.c:10")) return 20;
        os_stdout_fmt("Host received fault: generation=%u offset=0x%llx\n", fault.generation, fault.offset);
    }
    close(active_fd);
    close(sv[0]);
    int status;
    waitpid(child, &status, 0);
    if(!WIFEXITED(status))return 4;
    os_stdout_fmt("module exec/SCM_RIGHTS/reload/reject bounds=%d exit=%d\n", bounds, WEXITSTATUS(status));
    return WEXITSTATUS(status);
}
