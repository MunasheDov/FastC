#ifndef HOST_GUEST_IPC_H
#define HOST_GUEST_IPC_H

/*
 * Host<->Guest IPC protocol (socketpair, framed messages).
 * Frame: { u32 type; u32 len; u8 payload[len] } len<=16MB, little-endian host.
 * See docs/HOST_GUEST.md. Message ids are append-only.
 */

#include "plugin_api.h"

enum {
    GMSG_PREFILL     = 1,  /* Host->Guest: FrameInput bytes (sizeof), then STEP */
    GMSG_STEP        = 2,  /* Host->Guest: run one prefilled frame */
    GMSG_EVAL        = 3,  /* retired: rejected */
    GMSG_RELOAD      = 4,  /* retired: rejected */
    GMSG_GENERIC     = 5,  /* Host->Guest: ctl line text -> GMSG_REPLY */
    GMSG_STATE_PUSH  = 6,  /* Host->Guest: Marshal-serialized AppState bytes */
    GMSG_SHUTDOWN    = 7,  /* Host->Guest: exit cleanly */
    GMSG_SNAPSHOT    = 8,  /* Host->Guest: serialize AppState -> GMSG_STATE_BLOB */
    GMSG_AUDIO       = 9,  /* Guest->Host: {float freq; int32 ms; float vol; int32 frames; float samples[]} tone blip or raw push */
    GMSG_RESTORE     = 10, /* Host->Guest: GuestSnapshotHeader + serialized AppState */
    GMSG_MODULE      = 11, /* normalized schema, then module_send marker + fd */
    GMSG_PROBE_MODULE = 12, /* int32[2] slot, max_hits, then marker + fd */
    GMSG_PROJECT     = 13, /* Host->Guest: ProjectView on revision change */
    GMSG_FRAME       = 64, /* Guest->Host: FrameWire (below) */
    GMSG_REPLY       = 65, /* Guest->Host: text reply */
    GMSG_STATUS      = 66, /* Guest->Host: status line (COMPILE_OK etc.) */
    GMSG_STATE_BLOB  = 68, /* Guest->Host: Marshal-serialized AppState bytes */
};

#define GMSG_MAX_PAYLOAD (16u * 1024u * 1024u)

/* Pointer-free desired settings, serialized alongside each AppState snapshot. */
typedef struct {
    char title[256];
    F32 font_size;
    Vec2 window_size;
} AppSettingsSnapshot;

/* Internal recovery envelope; no pointers or public App ABI changes. */
#define GUEST_SNAPSHOT_MAGIC 0x47534e50u
#define GUEST_SNAPSHOT_VERSION 1u
typedef struct {
    U32 magic;
    U32 version;
    U64 committed_tick;
    U32 has_prev_input;
    U32 reserved;
    FrameInput prev_input;
    AppSettingsSnapshot settings;
} GuestSnapshotHeader;

/* FrameOutput as sent on the wire: pointers become (len,bytes) inline. */
typedef struct {
    S32  did_draw;
    S32  want_continuous_redraw;
    S32  want_hand_cursor;
    F32  font_px;
    F32  window_width;
    F32  window_height;
    F32  copy_toast_timer;
    F32  copy_toast_x;
    F32  copy_toast_y;
    U32  title_len;                 /* bytes follow header in payload order below */
    U32  tooltip_len;
    U32  cmd_count;
    U32  reserved;
    S32  clang_done;                /* diagnostic badge snapshot */
    S32  clang_gen;
    S32  clang_warns;
    S32  clang_errs;
} FrameWireHeader;
/* Payload after header: title bytes, tooltip bytes, then cmd_count WireCmds. */

typedef struct {
    S32 type; /* MU_COMMAND_* */
    union {
        struct { S32 x, y, w, h; U32 rgba; } rect;          /* CLIP + RECT */
        struct { S32 font_tag; S32 x, y; U32 rgba; U32 str_len; } text;
        struct { S32 x, y, w, h; S32 icon_id; U32 rgba; } icon;
        struct {
            F32 x, y, w, h;
            U32 rgba[4]; /* TL, TR, BR, BL */
            F32 radii[4];
            F32 border, softness;
        } sdf;
    } u;
} WireCmd;

/* CrashReport: memfd shared between Host (reader) and Guest (writer). */
#define CRASH_BT_MAX 16
typedef struct {
    volatile uint32 seq;       /* odd=writing, even=stable */
    int32  kind;               /* 1 bounds, 2 SIGSEGV, 3 SIGBUS, 4 SIGABRT, 5 SIGFPE */
    int32  line;
    char   file[128];
    char   func[64];
    char   msg[256];
    char   bt[CRASH_BT_MAX][128];
    int32  bt_count;
    uint32 gen;
    uint64 state_bytes;
    uint32 magic;              /* 0x43... 'CRSH' set by Guest on first write */
} CrashReport;

#define CRASH_REPORT_MAGIC 0x43525348u /* 'CRSH' */
#define GUEST_EXIT_CRASH 75

/* Input history (Host-side ring for replay-to-crashpoint). */
#define INPUT_HISTORY_MAX 1200

#endif /* HOST_GUEST_IPC_H */
