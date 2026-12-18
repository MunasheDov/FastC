#ifndef FASTC_HOST_CONTROL_VIEW_H
#define FASTC_HOST_CONTROL_VIEW_H

#include "base.h"

/*
 * Read-only Host Control snapshot & action surface exposed to Guest apps and plugins
 * via HostAPI.control (shared memory synced by Host supervisor, zero libc headers).
 */

enum {
    HOST_APP_MAX          = 64,
    HOST_EVENT_MAX        = 64,
    HOST_EVENT_MSG_MAX    = 256,
    HOST_ERR_DETAIL_MAX   = 1024,
    HOST_PREVIEW_PATH_MAX = 256,
};

typedef enum {
    HOST_LOG_INFO  = 0,
    HOST_LOG_WARN  = 1,
    HOST_LOG_ERROR = 2,
} HostLogLevel;

typedef struct {
    char name[64];
    char path[256];
    u8   is_recent;
    u8   is_active;
    u8   has_error;
    u8   pad;
} HostAppEntry;

typedef struct {
    u64  seq;
    f64  time_sec;
    u8   level; /* HostLogLevel */
    u8   pad[3];
    char category[16];
    char message[HOST_EVENT_MSG_MAX];
} HostEventEntry;

typedef struct {
    u32  revision;
    u32  app_count;
    HostAppEntry apps[HOST_APP_MAX];
    char active_app_dir[256];
    char active_app_name[64];
    i32  active_gen;
    i32  guest_alive;
    i32  bounds_enabled;
    i32  host_outdated;
    char last_error_title[96];
    char last_error_detail[HOST_ERR_DETAIL_MAX];
    u32  event_count;
    u32  event_total;
    HostEventEntry events[HOST_EVENT_MAX];
    char preview_app_path[HOST_PREVIEW_PATH_MAX];
    char preview_app_name[64];
    i32  preview_active;
    i32  preview_gen;
    char preview_error[HOST_ERR_DETAIL_MAX];
} HostControlView;

typedef struct {
    const HostControlView *view;
    void (*switch_app)(const char *app_path);
    void (*restart_app)(void);
    void (*launch_window)(const char *app_path);
    void (*open_overlay)(void);
    void (*refresh_apps)(void);
    void (*clear_error)(void);
    void (*preview_load)(const char *app_path);
    void (*preview_unload)(void);
    void (*preview_reload)(void);
    void (*preview_restart)(void);
    i32  (*preview_draw)(void *app, i32 x, i32 y, i32 w, i32 h, i32 focused, i32 hovered);
    i32  (*preview_is_focused)(void);
} HostControlAPI;

#endif /* FASTC_HOST_CONTROL_VIEW_H */
