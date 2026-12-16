/* Isolated feasibility gate: never loads candidate code in the compiler process. */
#define _GNU_SOURCE
#include <libtcc.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <string.h>

static void diagnostic(void *p, const char *s) { (void)p; fprintf(stderr,"compiler: %s\n",s); }
int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--usage")) {
        puts("module_probe [--bounds]: compile a shared module into sealed memfd; load only in child.\nExperimental feasibility gate, not the production Guest loader."); return 0;
    }
    int bounds=argc>1 && !strcmp(argv[1],"--bounds");
    int fd=memfd_create("fastc-probe",MFD_ALLOW_SEALING);
    if(fd<0){perror("memfd_create");return 1;}
    char path[64]; snprintf(path,sizeof(path),"/proc/self/fd/%d",fd);
    TCCState *s=tcc_new(); if(!s)return 1;
    tcc_set_error_func(s,NULL,diagnostic);
    tcc_set_options(s,bounds?"-b -fPIC":"-fPIC");
    tcc_set_output_type(s,TCC_OUTPUT_DLL);
    const char *src="const unsigned module_version=1; int tick(int *state){return ++*state;}\n";
    if(tcc_compile_string(s,src)<0 || tcc_output_file(s,path)<0){tcc_delete(s);close(fd);return 2;}
    tcc_delete(s);
    if(fcntl(fd,F_ADD_SEALS,F_SEAL_WRITE|F_SEAL_GROW|F_SEAL_SHRINK|F_SEAL_SEAL)<0){perror("seal");return 3;}
    pid_t child=fork();
    if(child==0){
        void *h=dlopen(path,RTLD_NOW|RTLD_LOCAL);
        if(!h){fprintf(stderr,"loader: %s\n",dlerror());_exit(4);}
        const unsigned *v=dlsym(h,"module_version"); int (*tick)(int*)=dlsym(h,"tick");
        int state=40;
        if(!v||*v!=1||!tick||tick(&state)!=41||tick(&state)!=42)_exit(5);
        dlclose(h);_exit(0);
    }
    if(child<0){perror("fork");return 6;}
    int status;waitpid(child,&status,0);close(fd);
    if(!WIFEXITED(status)){fprintf(stderr,"runner signal=%d\n",WTERMSIG(status));return 7;}
    printf("module probe bounds=%d exit=%d\n",bounds,WEXITSTATUS(status));
    return WEXITSTATUS(status);
}
