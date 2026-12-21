#ifndef FASTC_APP_STORE_API_H
#define FASTC_APP_STORE_API_H

#include "base.h"

/* Small atomic per-app state blobs. Names are whitelisted file stems in the
 * app's data directory; payloads are capped at TM_APP_STORE_MAX. */

enum {
    TM_APP_STORE_MAX = 1024 * 1024,
    TM_APP_STORE_NAME_MAX = 64,
};

typedef struct {
    u32 api_version;
    u32 struct_size;
    /* Returns 1 when a stored blob was loaded; out_len is the byte count. */
    i32 (*load)(const char *name, void *dst, usize cap, usize *out_len);
    i32 (*save)(const char *name, const void *data, usize len);
    i32 (*remove)(const char *name);
    const char *(*dir)(void);
} AppStoreAPI;

#endif
