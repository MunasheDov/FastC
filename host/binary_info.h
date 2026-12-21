#ifndef FASTC_BINARY_INFO_H
#define FASTC_BINARY_INFO_H

#include "base.h"

enum {
    TM_BINFMT_NONE = 0,
    TM_BINFMT_ELF = 1,
    TM_BINFMT_PE = 2,
    TM_BINFMT_SCRIPT = 3,
    TM_BINFMT_OTHER = 4,
};

/* Bounds-checked, non-executing summary of a binary prefix. `data` is a
 * bounded prefix of the file (not the whole file); all offsets are validated. */
u32 binary_info_analyze(const u8 *data, u32 len, char *detail, u32 detail_cap,
                        char *hex, u32 hex_cap, char *strings, u32 strings_cap);

#endif
