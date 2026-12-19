#ifndef FASTC_PROF_WIRE_H
#define FASTC_PROF_WIRE_H

/*
 * FastC-native Spall v3 binary wire format & callback buffer emitter.
 * Zero <stdio.h>, zero <string.h>, zero <stdint.h> — uses base.h primitives.
 */

#include "base.h"
#include <stdbool.h>

#if !defined(_MSC_VER) || defined(__clang__)
#define SPALL_NOINSTRUMENT __attribute__((no_instrument_function))
#define SPALL_FORCEINLINE  __attribute__((always_inline))
#else
#define SPALL_NOINSTRUMENT
#define SPALL_FORCEINLINE  __forceinline
#endif

#define SPALL_FN static inline SPALL_NOINSTRUMENT

enum {
    SPALL_MAGIC_V3 = 0x0BADF00Du,
    SPALL_VER_V3   = 3u,
};

#pragma pack(push, 1)

typedef struct SpallHeader {
    u64 magic_header;
    u64 version;
    f64 timestamp_unit;
    u64 must_be_0;
} SpallHeader;

typedef enum {
    SpallEventType_Invalid             = 0,
    SpallEventType_Custom_Data         = 1,
    SpallEventType_StreamOver          = 2,
    SpallEventType_Begin               = 3,
    SpallEventType_End                 = 4,
    SpallEventType_Instant             = 5,
    SpallEventType_Overwrite_Timestamp = 6,
    SpallEventType_Pad_Skip            = 7,
    SpallEventType_NameProcess         = 8,
    SpallEventType_NameThread          = 9,
} SpallEventType;

typedef struct SpallBufferHeader {
    u32 size;
    u32 tid;
    u32 pid;
    u64 first_ts;
} SpallBufferHeader;

typedef struct SpallBeginEvent {
    u8  type;
    u64 when;
    u8  name_length;
    u8  args_length;
} SpallBeginEvent;

typedef struct SpallBeginEventMax {
    SpallBeginEvent event;
    char name_bytes[255];
    char args_bytes[255];
} SpallBeginEventMax;

typedef struct SpallEndEvent {
    u8  type;
    u64 when;
} SpallEndEvent;

typedef struct SpallPadSkipEvent {
    u8  type;
    u32 size;
} SpallPadSkipEvent;

typedef struct SpallNameContainerEvent {
    u8 type;
    u8 name_length;
} SpallNameContainerEvent;

typedef struct SpallNameContainerEventMax {
    SpallNameContainerEvent event;
    char name_bytes[255];
} SpallNameContainerEventMax;

#pragma pack(pop)

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__TINYC__)
_Static_assert(sizeof(SpallHeader) == 32, "SpallHeader wire size");
_Static_assert(sizeof(SpallBufferHeader) == 20, "SpallBufferHeader wire size");
_Static_assert(sizeof(SpallBeginEvent) == 11, "SpallBeginEvent wire size");
_Static_assert(sizeof(SpallEndEvent) == 9, "SpallEndEvent wire size");
_Static_assert(sizeof(SpallPadSkipEvent) == 5, "SpallPadSkipEvent wire size");
_Static_assert(sizeof(SpallNameContainerEvent) == 2, "SpallNameContainerEvent wire size");
#endif

typedef struct SpallProfile SpallProfile;

/* Callbacks invoked from profiling paths must be marked SPALL_NOINSTRUMENT. */
typedef bool (*SpallWriteCallback)(SpallProfile *self, const void *data, usize length);
typedef bool (*SpallFlushCallback)(SpallProfile *self);
typedef void (*SpallCloseCallback)(SpallProfile *self);

struct SpallProfile {
    f64                timestamp_unit;
    SpallWriteCallback write;
    SpallFlushCallback flush;
    SpallCloseCallback close;
    void              *data;
};

typedef struct SpallBuffer {
    void *data;
    usize length;
    u32   tid;
    u32   pid;
    usize head;
    u64   first_ts;
} SpallBuffer;

SPALL_FN u8 spall__clamp_u8_len(i32 len) {
    if (len <= 0) return 0u;
    if (len >= 255) return 255u;
    return (u8)len;
}

SPALL_FN SPALL_FORCEINLINE bool spall__buffer_flush(SpallProfile *ctx, SpallBuffer *wb, u64 ts) {
    if (!ctx || !wb || !wb->data || !ctx->write || !ctx->flush) return false;
    if (wb->head < sizeof(SpallBufferHeader) || wb->head > wb->length) return false;
    usize payload = wb->head - sizeof(SpallBufferHeader);
    if (payload > 0xFFFFFFFFu) return false;

    if (ts > wb->first_ts) wb->first_ts = ts;

    SpallBufferHeader hdr;
    hdr.size = (u32)payload;
    hdr.tid = wb->tid;
    hdr.pid = wb->pid;
    hdr.first_ts = wb->first_ts;
    MemoryCopy(wb->data, &hdr, sizeof(hdr));

    if (!ctx->write(ctx, wb->data, wb->head)) return false;
    if (!ctx->flush(ctx)) return false;
    wb->head = sizeof(SpallBufferHeader);
    return true;
}

SPALL_FN bool spall_buffer_flush(SpallProfile *ctx, SpallBuffer *wb) {
    return spall__buffer_flush(ctx, wb, 0u);
}

SPALL_FN bool spall_buffer_quit(SpallProfile *ctx, SpallBuffer *wb) {
    return spall_buffer_flush(ctx, wb);
}

SPALL_FN usize spall_build_header(void *buffer, usize rem_size, f64 timestamp_unit) {
    usize header_size = sizeof(SpallHeader);
    if (!buffer || header_size > rem_size) return 0u;

    SpallHeader *header = (SpallHeader *)buffer;
    header->magic_header = (u64)SPALL_MAGIC_V3;
    header->version = (u64)SPALL_VER_V3;
    header->timestamp_unit = timestamp_unit;
    header->must_be_0 = 0u;
    return header_size;
}

SPALL_FN SPALL_FORCEINLINE usize spall_build_begin(void *buffer, usize rem_size,
                                                   const char *name, i32 name_len,
                                                   const char *args, i32 args_len,
                                                   u64 when) {
    u8 trunc_name_len = name ? spall__clamp_u8_len(name_len) : 0u;
    u8 trunc_args_len = args ? spall__clamp_u8_len(args_len) : 0u;
    usize ev_size = sizeof(SpallBeginEvent) + (usize)trunc_name_len + (usize)trunc_args_len;
    if (!buffer || ev_size > rem_size) return 0u;

    SpallBeginEventMax *ev = (SpallBeginEventMax *)buffer;
    ev->event.type = (u8)SpallEventType_Begin;
    ev->event.when = when;
    ev->event.name_length = trunc_name_len;
    ev->event.args_length = trunc_args_len;
    if (trunc_name_len > 0u) MemoryCopy(ev->name_bytes, name, (u64)trunc_name_len);
    if (trunc_args_len > 0u) MemoryCopy(ev->name_bytes + trunc_name_len, args, (u64)trunc_args_len);
    return ev_size;
}

SPALL_FN SPALL_FORCEINLINE usize spall_build_end(void *buffer, usize rem_size, u64 when) {
    usize ev_size = sizeof(SpallEndEvent);
    if (!buffer || ev_size > rem_size) return 0u;

    SpallEndEvent *ev = (SpallEndEvent *)buffer;
    ev->type = (u8)SpallEventType_End;
    ev->when = when;
    return ev_size;
}

SPALL_FN SPALL_FORCEINLINE usize spall_build_name(void *buffer, usize rem_size,
                                                  const char *name, i32 name_len,
                                                  SpallEventType type) {
    u8 trunc_name_len = name ? spall__clamp_u8_len(name_len) : 0u;
    usize ev_size = sizeof(SpallNameContainerEvent) + (usize)trunc_name_len;
    if (!buffer || ev_size > rem_size) return 0u;

    SpallNameContainerEventMax *ev = (SpallNameContainerEventMax *)buffer;
    ev->event.type = (u8)type;
    ev->event.name_length = trunc_name_len;
    if (trunc_name_len > 0u) MemoryCopy(ev->name_bytes, name, (u64)trunc_name_len);
    return ev_size;
}

SPALL_FN void spall_quit(SpallProfile *ctx) {
    if (!ctx) return;
    if (ctx->close) ctx->close(ctx);
    MemoryZero(ctx, sizeof(*ctx));
}

SPALL_FN bool spall_init_callbacks(f64 timestamp_unit,
                                   SpallWriteCallback write,
                                   SpallFlushCallback flush,
                                   SpallCloseCallback close,
                                   void *userdata,
                                   SpallProfile *ctx) {
    if (!ctx || !write || !flush || timestamp_unit < 0.0) return false;

    MemoryZero(ctx, sizeof(*ctx));
    ctx->timestamp_unit = timestamp_unit;
    ctx->data = userdata;
    ctx->write = write;
    ctx->flush = flush;
    ctx->close = close;

    SpallHeader header;
    usize len = spall_build_header(&header, sizeof(header), timestamp_unit);
    if (len == 0u || !ctx->write(ctx, &header, len)) {
        spall_quit(ctx);
        return false;
    }
    return true;
}

SPALL_FN bool spall_buffer_init(SpallProfile *ctx, SpallBuffer *wb) {
    (void)ctx;
    if (!wb || !wb->data) return false;
    if (wb->length < sizeof(SpallBufferHeader) + sizeof(SpallBeginEventMax)) return false;
    wb->head = sizeof(SpallBufferHeader);
    return true;
}

SPALL_FN SPALL_FORCEINLINE bool spall_buffer_begin_args(SpallProfile *ctx, SpallBuffer *wb,
                                                        const char *name, i32 name_len,
                                                        const char *args, i32 args_len,
                                                        u64 when) {
    if (!wb || !wb->data) return false;
    if (wb->head + sizeof(SpallBeginEventMax) > wb->length) {
        if (!spall__buffer_flush(ctx, wb, when)) return false;
    }
    wb->head += spall_build_begin((u8 *)wb->data + wb->head, wb->length - wb->head,
                                  name, name_len, args, args_len, when);
    return true;
}

SPALL_FN bool spall_buffer_begin(SpallProfile *ctx, SpallBuffer *wb,
                                 const char *name, i32 name_len, u64 when) {
    return spall_buffer_begin_args(ctx, wb, name, name_len, "", 0, when);
}

SPALL_FN bool spall_buffer_end(SpallProfile *ctx, SpallBuffer *wb, u64 when) {
    if (!wb || !wb->data) return false;
    if (wb->head + sizeof(SpallEndEvent) > wb->length) {
        if (!spall__buffer_flush(ctx, wb, when)) return false;
    }
    wb->head += spall_build_end((u8 *)wb->data + wb->head, wb->length - wb->head, when);
    return true;
}

SPALL_FN bool spall_buffer_name_thread(SpallProfile *ctx, SpallBuffer *wb,
                                       const char *name, i32 name_len) {
    if (!wb || !wb->data) return false;
    if (wb->head + sizeof(SpallNameContainerEventMax) > wb->length) {
        if (!spall__buffer_flush(ctx, wb, 0u)) return false;
    }
    wb->head += spall_build_name((u8 *)wb->data + wb->head, wb->length - wb->head,
                                 name, name_len, SpallEventType_NameThread);
    return true;
}

SPALL_FN bool spall_buffer_name_process(SpallProfile *ctx, SpallBuffer *wb,
                                        const char *name, i32 name_len) {
    if (!wb || !wb->data) return false;
    if (wb->head + sizeof(SpallNameContainerEventMax) > wb->length) {
        if (!spall__buffer_flush(ctx, wb, 0u)) return false;
    }
    wb->head += spall_build_name((u8 *)wb->data + wb->head, wb->length - wb->head,
                                 name, name_len, SpallEventType_NameProcess);
    return true;
}

#endif /* FASTC_PROF_WIRE_H */
