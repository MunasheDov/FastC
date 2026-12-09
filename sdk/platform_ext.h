#ifndef PLATFORM_HOST_EXT_H
#define PLATFORM_HOST_EXT_H

#include "base.h"

/*
 * Platform extension registration hooks (called by optional app-specific C files
 * linked into the host binary, keeping platform/ 100% app-agnostic).
 */
extern void *platform_vm_alloc_guarded(usize payload_bytes, usize *out_aligned, usize *out_total);
extern void  platform_vm_protect(void *ptr, usize aligned_bytes, int writable);
extern void  platform_register_extension(const char *name, void *ext_vtable, usize vtable_size,
                                         void *extra_region, usize extra_size);

/* Weak hook implemented by an app's native extension file (if any). */
extern void  platform_init_app_extensions(void);
extern void  platform_shutdown_app_extensions(void);

#endif /* PLATFORM_HOST_EXT_H */
