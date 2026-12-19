#ifndef FASTC_MPRIS_LINUX_H
#define FASTC_MPRIS_LINUX_H

#include "base.h"

typedef struct {
    b32         has_track;
    b32         playing;
    b32         paused;
    b32         can_nav;
    u64         track_hash;
    f64         duration_sec;
    f64         position_sec;
    const char *title;
    const char *artist;
} MprisState;

typedef struct {
    void (*on_play_pause)(void *ctx);
    void (*on_play)(void *ctx);
    void (*on_pause)(void *ctx);
    void (*on_stop)(void *ctx);
    void (*on_next)(void *ctx);
    void (*on_prev)(void *ctx);
    void (*on_raise)(void *ctx);
    void  *ctx;
} MprisCallbacks;

#if defined(__linux__) || defined(__FreeBSD__)
b32  mpris_init(const char *identity, const MprisCallbacks *cb);
void mpris_update(const MprisState *st);
void mpris_poll(void);
void mpris_shutdown(void);
#else
internal inline b32 mpris_init(const char *identity, const MprisCallbacks *cb) {
    (void)identity;
    (void)cb;
    return 0;
}

internal inline void mpris_update(const MprisState *st) {
    (void)st;
}

internal inline void mpris_poll(void) {
}

internal inline void mpris_shutdown(void) {
}
#endif

#endif /* FASTC_MPRIS_LINUX_H */
