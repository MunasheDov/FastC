#ifndef INFOAPP_API_H
#define INFOAPP_API_H

#include "base.h"
#include "dependable_c.h"
#include "microui.h"
#include "app_state.h"

#define CPU_HISTORY_LEN  150
#define MAX_CORES        256
#define MAX_CACHES       8
#define MAX_STORAGE      16
#define MAX_MOUNTS       32
#define MAX_GPUS         8
#define MAX_IFACES       16
#define MAX_FLAGS        256

#define FONT_BOLD_TAG    ((mu_Font)(usize)1)

typedef struct {
    float x;
    float y;
} Vec2;

typedef struct {
    int32 level;
    char  type[32];
    char  size[32];
} CpuCache;

typedef struct {
    uint64 idle;
    uint64 total;
} CpuTick;

typedef struct {
    char     model_name[128];
    char     vendor_id[64];
    char     architecture[32];
    int32    physical_cores;
    int32    logical_cores;
    double   base_mhz;
    double   max_mhz;
    double   avg_mhz;
    double   temp_celsius;
    int32    has_temp;
    char     temp_hwmon_path[128];

    CpuCache caches[MAX_CACHES];
    int32    cache_count;

    char     flags_raw[2048];
    char     *all_flags[MAX_FLAGS];
    int32    flag_count;
    char     simd_summary[256];
    char     crypto_summary[256];
    char     virt_summary[128];

    double   total_usage_pct;
    double   per_core_mhz[MAX_CORES];
    double   per_core_usage[MAX_CORES];

    int32    history_head;
    float    total_history[CPU_HISTORY_LEN];
    float    per_core_history[MAX_CORES][CPU_HISTORY_LEN];

    int32    has_latched_peak;
    double   window_peak_total;
    double   display_peak_total;
    double   per_core_window_peak[MAX_CORES];
    double   per_core_display_peak[MAX_CORES];

    CpuTick  prev_total_tick;
    CpuTick  prev_core_ticks[MAX_CORES];
    int32    has_prev_ticks;
} CpuInfo;

typedef struct {
    uint64 total_bytes;
    uint64 used_bytes;
    uint64 available_bytes;
    uint64 cached_bytes;
    uint64 buffers_bytes;
    uint64 swap_total;
    uint64 swap_used;
} RamInfo;

typedef struct {
    char vendor[128];
    char name[128];
    char version[64];
    char bios_vendor[128];
    char bios_version[64];
    char bios_date[64];
    char chassis_type[64];
} MotherboardInfo;

typedef struct {
    char   name[64];
    char   model[128];
    uint64 size_bytes;
    char   kind[32];
} StorageDevice;

typedef struct {
    char   device[128];
    char   mount_point[128];
    char   fs_type[32];
    uint64 total_bytes;
    uint64 used_bytes;
    uint64 free_bytes;
} MountInfo;

typedef struct {
    char   card_name[32];
    char   vendor[64];
    char   device_id[32];
    char   driver[64];
    uint64 vram_bytes;
    int32  has_vram;
} GpuInfo;

typedef struct {
    char   name[64];
    char   operstate[32];
    char   mac_address[32];
    int32  speed_mbps;
    int32  is_wireless;
    char   driver[64];
    uint64 rx_bytes;
    uint64 tx_bytes;
    double rx_bytes_per_s;
    double tx_bytes_per_s;
    int32  has_prev_stats;
} NetInterface;

typedef struct {
    char   distro_name[128];
    char   kernel_release[128];
    char   kernel_version[128];
    char   architecture[32];
    char   hostname[128];
    double uptime_seconds;
} OsInfo;

typedef struct {
    void            *marshal_handle; /* MarshalHandleHeader* storing schema + serialized static snapshot */
    usize           marshal_bytes;
    char            summary_line[512];
    CpuInfo         cpu;
    RamInfo         ram;
    MotherboardInfo motherboard;
    StorageDevice   storage[MAX_STORAGE];
    int32           storage_count;
    MountInfo       mounts[MAX_MOUNTS];
    int32           mount_count;
    GpuInfo         gpus[MAX_GPUS];
    int32           gpu_count;
    NetInterface    interfaces[MAX_IFACES];
    int32           iface_count;
    OsInfo          os;
} SystemInfo;

/* Host callbacks provided to the reloadable/JIT app module. */
typedef struct {
    float (*measure_text)(int32 is_bold, float font_px, const char *text, int32 len);
    void  (*set_clipboard)(const char *text);
    void  (*collect_static)(SystemInfo *info);
    void  (*poll_cpu_fast)(SystemInfo *info);
    void  (*poll_live)(SystemInfo *info, double dt_seconds);
    void  (*free_sysinfo)(SystemInfo *info);
    float (*math_powf)(float x, float y);
    float (*math_cbrtf)(float x);
    float (*math_expf)(float x);
} HostAPI;

typedef struct {
    int32 screen_w;
    int32 screen_h;
    float dt;
    Vec2  mouse_pos;
    int32 nav_back;
    int32 nav_forward;
    int32 font_inc;
    int32 font_dec;
    int32 font_reset;
    float wheel_x;
    float wheel_y;
    int32 ctrl_held;
    int32 has_events;
    int32 resized;
} FrameInput;

typedef struct {
    int32       did_draw;
    int32       want_hand_cursor;
    float       font_px;
    const char  *tooltip_text;
    float       copy_toast_timer;
    Vec2        copy_toast_pos;
} FrameOutput;

typedef struct {
    U64         (*state_size)(void);
    void        (*init)(AppState *state, SystemInfo *info, mu_Context *ctx, const HostAPI *host);
    void        (*reloaded)(AppState *state, SystemInfo *info, mu_Context *ctx, const HostAPI *host);
    FrameOutput (*step)(AppState *state, SystemInfo *info, Arena *frame_arena, mu_Context *ctx, FrameInput input);
    void        (*shutdown)(AppState *state, SystemInfo *info);
} AppProcs;

#endif /* INFOAPP_API_H */
