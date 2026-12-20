#ifndef HOST_GUEST_IPC_H
#define HOST_GUEST_IPC_H

/*
 * Host<->Guest IPC protocol (socketpair, framed messages).
 * Frame: { u32 type; u32 len; u8 payload[len] } len<=16MB, little-endian host.
 * See docs/HOST_GUEST.md. Message ids are append-only.
 */

#include "plugin_api.h"

enum {
    GMSG_PREFILL      = 1,  /* Host->Guest: FrameInput bytes (sizeof), then STEP */
    GMSG_STEP         = 2,  /* Host->Guest: run one prefilled frame */
    GMSG_GENERIC      = 5,  /* Host->Guest: ctl line text -> GMSG_REPLY */
    GMSG_SHUTDOWN     = 7,  /* Host->Guest: exit cleanly */
    GMSG_SNAPSHOT     = 8,  /* Host->Guest: serialize AppState -> GMSG_STATE_BLOB */
    GMSG_AUDIO        = 9,  /* Guest->Host: {float freq; int32 ms; float vol; int32 frames; float samples[]} tone blip or raw push */
    GMSG_RESTORE      = 10, /* Host->Guest: GuestSnapshotHeader + serialized AppState */
    GMSG_MODULE       = 11, /* normalized schema, then module_send marker + fd */
    GMSG_PROBE_MODULE = 12, /* int32[2] slot, max_hits, then marker + fd */
    GMSG_PROJECT      = 13, /* Host->Guest: ProjectSwapMsg (zero-copy page slot swap) */
    GMSG_PROJECT_POOLS = 14, /* Host->Guest: ProjectPoolsMsg + 2 O_RDONLY memfd FDs via SCM_RIGHTS */
    GMSG_AUX_PLUGIN   = 15, /* Host->Guest: AuxPluginMsgHeader + schema, then module_send marker + fd */
    GMSG_AUX_UNLOAD   = 16, /* Host->Guest: int32 slot (1..FASTC_AUX_PLUGINS_LIMIT) */
    GMSG_PREVIEW_MODULE = 17, /* Host->Guest: PreviewModuleMsgHeader + schema, then module_send marker + fd */
    GMSG_PREVIEW_UNLOAD = 18, /* Host->Guest: unload active embedded preview applet */
    GMSG_MEDIA_SHM      = 19, /* Host->Guest: O_RDONLY MediaView memfd via SCM_RIGHTS */
    GMSG_FRAME        = 64, /* Guest->Host: FrameWire (below) */
    GMSG_REPLY        = 65, /* Guest->Host: text reply */
    GMSG_STATUS       = 66, /* Guest->Host: status line (COMPILE_OK etc.) */
    GMSG_STATE_BLOB   = 68, /* Guest->Host: Marshal-serialized AppState bytes */
};

#define GMSG_MAX_PAYLOAD (16u * 1024u * 1024u)

typedef struct {
    i32 slot;
    i32 is_reload;
    char name[64];
    char dir[512];
} AuxPluginMsgHeader;

typedef struct {
    i32 is_reload;
    i32 reserved;
    char dir[512];
} PreviewModuleMsgHeader;

/* Pointer-free desired settings, serialized alongside each AppState snapshot. */
typedef struct {
    char title[256];
    f32 font_size;
    Vec2 window_size;
    b32 event_driven;
} AppSettingsSnapshot;

/* Pointer-free transient UI state (open dropdown, keyboard highlight, scroll, focus),
 * identified by stable UITree key paths so handles survive Guest/Host restarts and hot-reloads. */
typedef struct {
    char dropdown_path[256];
    i32  dropdown_kbd;
    i32  dropdown_scroll;
    i32  dropdown_rect[4]; /* trigger rect (x, y, w, h) for frame-1 popup placement */
    char focus_path[256];
} UIStateSnapshot;

/* Header for each serialized auxiliary plugin AppState appended after primary AppState. */
typedef struct {
    char name[64];
    u32  data_len;
    u32  reserved;
} AuxPluginStateEntryHeader;

/* Internal recovery envelope; no pointers or public App ABI changes. */
#define GUEST_SNAPSHOT_MAGIC 0x47534e50u
#define GUEST_SNAPSHOT_VERSION 2u
typedef struct {
    u32 magic;
    u32 version;
    u64 committed_tick;
    u32 has_prev_input;
    u32 app_state_len;    /* exact byte length of primary AppState Marshal blob */
    u32 aux_plugin_count; /* count of AuxPluginStateEntryHeader + blob entries */
    u32 aux_section_len;  /* exact total byte length of the aux plugin section */
    FrameInput prev_input;
    AppSettingsSnapshot settings;
    UIStateSnapshot ui;
} GuestSnapshotHeader;

/* FrameOutput as sent on the wire: pointers become (len,bytes) inline. */
typedef struct {
    i32  did_draw;
    i32  want_continuous_redraw;
    i32  want_hand_cursor;
    i32  cursor_kind;
    i32  theme_id;
    i32  tooltip_theme_id;
    f32  font_px;
    f32  window_width;
    f32  window_height;
    u32  title_len;                 /* bytes follow header in payload order below */
    u32  tooltip_len;
    u32  cmd_count;
    u32  media_flags;
    i32  clang_done;                /* diagnostic badge snapshot */
    i32  clang_gen;
    i32  clang_warns;
    i32  clang_errs;
    i32  ime_active;
    i32  ime_x;
    i32  ime_y;
    i32  ime_h;
} FrameWireHeader;
/* Payload after header: title bytes, tooltip bytes, then cmd_count WireCmds. */

typedef struct {
    i32 type; /* DRAW_CMD_* */
    union {
        struct { i32 x, y, w, h; u32 rgba; } rect;          /* CLIP + RECT */
        struct { i32 font_tag; f32 font_px; i32 x, y; u32 rgba; u32 str_len; } text;
        struct { i32 x, y, w, h; i32 icon_id; u32 rgba; } icon;
        struct {
            f32 x, y, w, h;
            u32 rgba[4]; /* TL, TR, BR, BL */
            f32 radii[4];
            f32 border, softness;
        } sdf;
    } u;
} WireCmd;

/* CrashReport: memfd shared between Host (reader) and Guest (writer). */
#define CRASH_BT_MAX 16
typedef struct {
    u64 module_offset;      /* PC - module_load_base when is_module != 0 */
    u64 raw_pc;             /* raw guest PC for fallback display */
    char   func[64];           /* best-effort dli_sname (bounds) or empty (signal) */
    char   file[128];          /* filled if known locally */
    i32  line;               /* filled if known locally */
    i32  is_module;          /* 1 = inside active guest module */
} CrashFrame;

typedef struct {
    volatile u32 seq;       /* odd=writing, even=stable */
    i32  kind;               /* 1 bounds, 2 SIGSEGV, 3 SIGBUS, 4 SIGABRT, 5 SIGFPE */
    i32  sig;                /* raw signal number (0 for bounds) */
    i32  si_code;            /* siginfo si_code (e.g. SEGV_MAPERR, FPE_INTDIV) */
    i32  line;
    char   file[256];
    char   func[64];
    char   msg[384];
    CrashFrame frames[CRASH_BT_MAX];
    i32  frame_count;
    char   bt[CRASH_BT_MAX][128];
    i32  bt_count;
    u32 gen;
    u64 tick;               /* Guest in-progress tick (committed_tick + 1) */
    u64 fault_addr;         /* si_addr for signals, or parsed BCHECK pointer */
    u64 access_size;        /* parsed BCHECK access size (0 if unknown) */
    u64 region_lo;          /* parsed BCHECK region start (0 if unknown) */
    u64 region_hi;          /* parsed BCHECK region end (0 if unknown) */
    u64 state_addr;         /* Guest &AppState */
    u64 state_bytes;        /* sizeof(AppState) */
    u64 app_addr;           /* Guest &App */
    u64 app_bytes;          /* sizeof(App) */
    u64 arena_addr;         /* Guest frame_arena.base */
    u64 arena_bytes;        /* Guest frame_arena.cap */
    u32 magic;              /* 0x43... 'CRSH' set by Guest on first write */
} CrashReport;

#define CRASH_REPORT_MAGIC 0x43525348u /* 'CRSH' */
#define GUEST_EXIT_CRASH 75

/* Input history (Host-side ring for replay-to-crashpoint). */
#define INPUT_HISTORY_MAX 1200

#endif /* HOST_GUEST_IPC_H */
