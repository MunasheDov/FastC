#ifndef FASTC_MODULES_H
#define FASTC_MODULES_H

#include <stddef.h>
#include <stdint.h>

#define FASTC_MODULE_ABI 1
typedef struct ModuleDescriptor {
    unsigned abi, state_size, app_size, bounds;
} ModuleDescriptor;

typedef struct ModuleLocation {
    char func[64];
    char file[256];
    int  line;
} ModuleLocation;

/* Host: emit a sealed DLL without loading it. NULL source selects app.c. */
int module_compile(const char *app_dir, const char *probe_source, int bounds,
                   char *err, size_t cap);
/* Host: retain sealed module FDs by generation for external symbolization. */
void module_artifact_retain(int gen, int fd);
void module_artifact_clear(void);
int  module_artifact_fd(int gen);
/* Host: symbolize module-relative offsets via addr2line (no shell, bounded). */
int  module_symbolize(int gen, const uint64_t *offsets, int count, ModuleLocation *out);
/* Transfer one marker byte AFTER the control message. Sender retains fd. */
int module_send(int socket, int fd);
int module_receive(int socket);
/* Guest only. Keep fd open until after dlclose. */
void *module_open(int fd, char *err, size_t cap);
int   module_bounds(void *handle, uintptr_t *load_base, uintptr_t *lo, uintptr_t *hi);

#endif
