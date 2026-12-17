#ifndef FASTC_MODULES_H
#define FASTC_MODULES_H

#include <stddef.h>

#define FASTC_MODULE_ABI 1
typedef struct ModuleDescriptor {
    unsigned abi, state_size, app_size, bounds;
} ModuleDescriptor;

/* Host: emit a sealed DLL without loading it. NULL source selects app.c. */
int module_compile(const char *app_dir, const char *probe_source, int bounds,
                   char *err, size_t cap);
/* Transfer one marker byte AFTER the control message. Sender retains fd. */
int module_send(int socket, int fd);
int module_receive(int socket);
/* Guest only. Keep fd open until after dlclose. */
void *module_open(int fd, char *err, size_t cap);

#endif
