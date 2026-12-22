#ifndef FASTC_TREEMAP_FORMAT_H
#define FASTC_TREEMAP_FORMAT_H

#include "base.h"

/* Human-readable byte size for treemap tiles and preview summaries. */
static inline void treemap_fmt_size(u64 bytes, char *out, u32 cap) {
    if (!out || cap == 0) return;
    static const struct {
        u64 unit;
        u32 decimals;
        const char *name;
    } units[] = {
        { 1024ULL * 1024ULL * 1024ULL * 1024ULL * 1024ULL * 1024ULL, 2u, "EB" },
        { 1024ULL * 1024ULL * 1024ULL * 1024ULL * 1024ULL, 2u, "PB" },
        { 1024ULL * 1024ULL * 1024ULL * 1024ULL, 2u, "TB" },
        { 1024ULL * 1024ULL * 1024ULL, 2u, "GB" },
        { 1024ULL * 1024ULL, 2u, "MB" },
        { 1024ULL, 1u, "KB" },
    };
    for (usize i = 0; i < ArrayCount(units); ++i) {
        if (bytes < units[i].unit) continue;
        u64 whole = bytes / units[i].unit;
        u64 rem = bytes % units[i].unit;
        u32 scale = units[i].decimals == 1u ? 10u : 100u;
        u32 frac = (u32)(((f64)rem * (f64)scale) / (f64)units[i].unit + 0.5);
        if (frac >= scale) {
            whole++;
            frac = 0;
        }
        if (units[i].decimals == 1u) {
            cstr_fmt(out, cap, "%llu.%01u %s", (u64)whole, frac, units[i].name);
        } else {
            cstr_fmt(out, cap, "%llu.%02u %s", (u64)whole, frac, units[i].name);
        }
        return;
    }
    cstr_fmt(out, cap, "%llu B", (u64)bytes);
}

#endif
