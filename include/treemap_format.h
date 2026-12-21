#ifndef FASTC_TREEMAP_FORMAT_H
#define FASTC_TREEMAP_FORMAT_H

#include "base.h"

/* Human-readable byte size for treemap tiles and preview summaries. */
static inline void treemap_fmt_size(u64 bytes, char *out, u32 cap) {
    if (!out || cap == 0) return;
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        cstr_fmt(out, cap, "%llu.%02llu GB",
                 (u64)(bytes / (1024ULL * 1024ULL * 1024ULL)),
                 (u64)((bytes / (1024ULL * 1024ULL * 10ULL)) % 100ULL));
    } else if (bytes >= 1024ULL * 1024ULL) {
        cstr_fmt(out, cap, "%llu.%02llu MB",
                 (u64)(bytes / (1024ULL * 1024ULL)),
                 (u64)((bytes / (1024ULL * 10ULL)) % 100ULL));
    } else if (bytes >= 1024ULL) {
        cstr_fmt(out, cap, "%llu.%01llu KB",
                 (u64)(bytes / 1024ULL),
                 (u64)((bytes / 102ULL) % 10ULL));
    } else {
        cstr_fmt(out, cap, "%llu B", bytes);
    }
}

#endif
