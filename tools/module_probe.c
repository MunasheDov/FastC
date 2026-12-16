/* Module feasibility gate. The compiler process never loads candidate code. */
#define _GNU_SOURCE
#include <libtcc.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <string.h>
#include <assert.h>
#include <time.h>
#include <sys/time.h>

typedef struct { unsigned abi, descriptor_size, state_size; } ModuleDescriptor;
static double milliseconds(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t);
    return t.tv_sec*1000.0+t.tv_nsec/1000000.0;
}

void tcc_backtrace(const char *format, ...) {
    (void)format;
    const char message[]="module bounds fault\n";
    write(2,message,sizeof(message)-1);
    _exit(75);
}
static void diagnostic(void *p,const char *s){(void)p;fprintf(stderr,"compiler: %s\n",s);}
static int transfer(int sock,int fd,int generation) {
    char control[CMSG_SPACE(sizeof(int))]={0};
    struct iovec io={&generation,sizeof(generation)};
    struct msghdr msg={0};msg.msg_iov=&io;msg.msg_iovlen=1;
    msg.msg_control=control;msg.msg_controllen=sizeof(control);
    struct cmsghdr *c=CMSG_FIRSTHDR(&msg);c->cmsg_level=SOL_SOCKET;c->cmsg_type=SCM_RIGHTS;c->cmsg_len=CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c),&fd,sizeof(fd));
    return sendmsg(sock,&msg,MSG_NOSIGNAL)==sizeof(generation)?0:-1;
}
static int receive(int sock,int *generation) {
    char control[CMSG_SPACE(sizeof(int))]={0};
    struct iovec io={generation,sizeof(*generation)};
    struct msghdr msg={0};msg.msg_iov=&io;msg.msg_iovlen=1;msg.msg_control=control;msg.msg_controllen=sizeof(control);
    if(recvmsg(sock,&msg,MSG_CMSG_CLOEXEC)!=sizeof(*generation))return -1;
    struct cmsghdr *c=CMSG_FIRSTHDR(&msg);
    if(msg.msg_flags&(MSG_TRUNC|MSG_CTRUNC)||!c||c->cmsg_level!=SOL_SOCKET||c->cmsg_type!=SCM_RIGHTS||c->cmsg_len!=CMSG_LEN(sizeof(int)))return -1;
    int fd;memcpy(&fd,CMSG_DATA(c),sizeof(fd));return fd;
}
static int runner(int sock,int bounds) {
    void *active=NULL; int active_fd=-1,(*tick)(int*)=NULL; int state=40;
    for(int i=0;i<5;i++) {
        int generation,fd=receive(sock,&generation);if(fd<0)return 10;
        int seals=fcntl(fd,F_GET_SEALS),required=F_SEAL_WRITE|F_SEAL_GROW|F_SEAL_SHRINK|F_SEAL_SEAL;
        if((seals&required)!=required)return 11;
        char path[64];snprintf(path,sizeof(path),"/proc/self/fd/%d",fd);
        double start=milliseconds();
        void *candidate=dlopen(path,RTLD_NOW|RTLD_LOCAL);
        if(!candidate)fprintf(stderr,"candidate rejected: %s\n",dlerror());
        const ModuleDescriptor *desc=candidate?dlsym(candidate,"module_descriptor"):NULL;
        int (*next)(int*)=candidate?dlsym(candidate,"tick"):NULL;
        int valid=desc&&desc->abi==1&&desc->descriptor_size==sizeof(*desc)&&desc->state_size==sizeof(state)&&next;
        fprintf(stderr,"candidate=%d load_validate_ms=%.3f accepted=%d\n",generation,milliseconds()-start,valid);
        if(valid){
            if(bounds){
                void (*reg)(void*,unsigned long)=dlsym(candidate,"__bound_new_region");
                if(!reg)return 13;
                reg(&state,sizeof(state));
            }
            if(active)dlclose(active);
            if(active_fd>=0)close(active_fd);
            active=candidate;active_fd=fd;tick=next;
        } else {if(candidate)dlclose(candidate);close(fd);}
        if(!tick)return 14;
        int reply[3]={generation,valid,tick(&state)};
        if(send(sock,reply,sizeof(reply),MSG_NOSIGNAL)!=sizeof(reply))return 15;
    }
    if(getenv("FASTC_PROBE_FAULT")){
        int (*fault)(int)=dlsym(active,"fault");if(!fault)return 16;
        fault(10);return 17;
    }
    dlclose(active);close(active_fd);return 0;
}
static int compile_module(int bounds,int version,int increment) {
    int fd=memfd_create("fastc-module",MFD_ALLOW_SEALING|MFD_CLOEXEC);if(fd<0)return -1;
    char path[64],src[512];snprintf(path,sizeof(path),"/proc/self/fd/%d",fd);
    snprintf(src,sizeof(src),"struct Descriptor {unsigned abi,descriptor_size,state_size;}; const struct Descriptor module_descriptor={%d,sizeof(struct Descriptor),%u}; int tick(int *state){return *state += %d;} int fault(int index){int values[2]={1,2};return values[index];}\n",version,increment==4?999u:(unsigned)sizeof(int),increment);
    if(increment==5)snprintf(src,sizeof(src),"extern int missing_module_dependency(void); int tick(int *s){return missing_module_dependency();}");
    if(increment==6)snprintf(src,sizeof(src),"int deliberately_invalid( {");
    TCCState *s=tcc_new();if(!s){close(fd);return -1;}
    tcc_set_error_func(s,NULL,diagnostic);tcc_set_options(s,bounds?"-b -fPIC":"-fPIC");tcc_set_output_type(s,TCC_OUTPUT_DLL);
    const char *runtime=getenv("FASTC_BOUNDS_OBJECT"),*bt=getenv("FASTC_BACKTRACE_OBJECT");
    int ok=tcc_compile_string(s,src)==0;
    if(bounds)ok=ok&&runtime&&bt&&tcc_add_file(s,runtime)==0&&tcc_add_file(s,bt)==0;
    ok=ok&&tcc_output_file(s,path)==0;tcc_delete(s);
    if(!ok||fcntl(fd,F_ADD_SEALS,F_SEAL_WRITE|F_SEAL_GROW|F_SEAL_SHRINK|F_SEAL_SEAL)<0){close(fd);return -1;}
    return fd;
}
int main(int argc,char **argv) {
    if(argc==4&&!strcmp(argv[1],"--runner"))return runner(atoi(argv[2]),atoi(argv[3]));
    if(argc>1&&!strcmp(argv[1],"--usage")){puts("module-probe [--bounds]: sealed modules over SCM_RIGHTS to exec runner; generation/ABI rejection tests.\nBounds requires FASTC_BOUNDS_OBJECT and FASTC_BACKTRACE_OBJECT. FASTC_PROBE_FAULT=1 tests fail-stop exit 75.");return 0;}
    int bounds=argc>1&&!strcmp(argv[1],"--bounds"),sv[2];
    if(socketpair(AF_UNIX,SOCK_SEQPACKET,0,sv))return 1;
    pid_t child=fork();if(child<0)return 2;
    if(!child){close(sv[0]);char fd[32];snprintf(fd,sizeof(fd),"%d",sv[1]);execl("/proc/self/exe","module-probe","--runner",fd,bounds?"1":"0",NULL);_exit(127);}
    close(sv[1]);int expected[]={41,43,45,47,49};
    struct timeval timeout={5,0};
    setsockopt(sv[0],SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout));
    setsockopt(sv[0],SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout));
    for(int i=0;i<5;i++){
        if(i==2)assert(compile_module(bounds,1,6)<0); /* compiler error leaves runner untouched */
        double start=milliseconds();
        int fd=compile_module(bounds,i==2?99:1,i+1);if(fd<0){kill(child,9);waitpid(child,NULL,0);return 3;}
        fprintf(stderr,"candidate=%d compile_seal_ms=%.3f\n",i,milliseconds()-start);
        assert(transfer(sv[0],fd,i)==0);close(fd);
        int reply[3];assert(recv(sv[0],reply,sizeof(reply),0)==sizeof(reply));
        assert(reply[0]==i&&reply[1]==(i<2)&&reply[2]==expected[i]);
    }
    close(sv[0]);int status;waitpid(child,&status,0);
    if(!WIFEXITED(status))return 4;
    printf("module exec/SCM_RIGHTS/reload/reject bounds=%d exit=%d\n",bounds,WEXITSTATUS(status));
    return WEXITSTATUS(status);
}
