#ifndef FASTC_WIDGET_HELPERS_H
#define FASTC_WIDGET_HELPERS_H

#include "fastc_widgets.h"

/* --- Internal Helpers --- */

static inline u64 uiw_hash_key(const char *s) {
    u64 h = 14695981039346656037ULL;
    if (!s) return h;
    for (const u8 *p = (const u8 *)s; *p; p++) {
        h ^= (u64)(*p);
        h *= 1099511628211ULL;
    }
    return h;
}

static inline void uiw_subkey(char *dst, usize cap, const char *base, const char *suffix) {
    StrBuf sb = sb_from_buf(dst, (u64)cap);
    sb_cstr(&sb, (base && base[0]) ? base : "w");
    sb_cstr(&sb, suffix ? suffix : "");
}

static inline void uiw_subkey_idx(char *dst, usize cap, const char *base, const char *suffix, i32 idx) {
    StrBuf sb = sb_from_buf(dst, (u64)cap);
    sb_cstr(&sb, (base && base[0]) ? base : "w");
    sb_cstr(&sb, suffix ? suffix : "");
    sb_s64(&sb, (i64)idx);
}

static inline b32 uiw_rect_contains(DrawRect r, f32 x, f32 y) {
    return x >= (f32)r.x && x < (f32)(r.x + r.w) &&
           y >= (f32)r.y && y < (f32)(r.y + r.h);
}

static inline void uiw_clear_key_down(App *app, i32 key) {
    if (!app || key <= 0 || key >= 128) return;
    app->input.keys_went_down[key >> 5] &= ~(1u << (key & 31));
}

UIWidget *uiw_modal_scrim(void);

#endif
