#ifndef FASTC_IMAGE_DECODE_H
#define FASTC_IMAGE_DECODE_H

#include "base.h"

/* Decodes a bounded in-memory image to RGBA8. Returns os_mem_alloc'd pixels
 * (caller frees with os_mem_free) or NULL with *out_err set. */
u8 *image_decode_memory(const u8 *data, usize len, i32 *out_w, i32 *out_h,
                        u32 *out_pixels, const char **out_err);

#endif
