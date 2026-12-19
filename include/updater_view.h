#ifndef FASTC_UPDATER_VIEW_H
#define FASTC_UPDATER_VIEW_H

#include "base.h"

/*
 * Flat-POD Auto-Updater & Self-Hosted Update Server snapshot and action surface
 * exposed via HostAPI.updater (shared across Host/Guest IPC and standalone exports).
 */

typedef enum {
    UPDATER_IDLE          = 0,
    UPDATER_CHECKING      = 1,
    UPDATER_UP_TO_DATE    = 2,
    UPDATER_AVAILABLE     = 3,
    UPDATER_DOWNLOADING   = 4,
    UPDATER_APPLYING      = 5,
    UPDATER_READY_RESTART = 6,
    UPDATER_ERROR         = 7,
} UpdaterState;

enum {
    UPDATER_SERVER_DEFAULT_PORT = 8080,
    UPDATER_SERVER_MAX_APPS     = 16,
    UPDATER_SERVER_MAX_LOGS     = 32,
    UPDATER_SERVER_MAX_USERS    = 32,
};

typedef struct {
    u32  revision;
    u32  state;              /* UpdaterState */
    b32  auto_check;
    b32  configured;         /* non-zero when a feed URL or fallback URL is configured */
    b32  using_delta;        /* non-zero when a zstd --patch-from delta matches current exe */
    b32  can_write_install;  /* non-zero when current exe dir is writable */
    b32  rolled_back;        /* non-zero if this boot recovered via automatic rollback */
    char app_name[48];
    char current_version[32];
    char available_version[32];
    char rolled_back_from[32];
    char feed_url[256];
    char fallback_url[256];      /* e.g. GitHub Releases signed manifest URL */
    char active_source_url[256]; /* exact URL from the fallback chain that served the manifest */
    char access_token[64];       /* optional per-user revocable key (never sent to GitHub) */
    char notes[512];             /* '|'-separated release note lines */
    char error[192];
    u64  download_bytes;
    u64  download_total;
    u64  delta_size;
    u64  full_size;
    i64  last_check_unix;
} UpdaterView;

typedef struct {
    char app_name[48];
    char version[32];
    u64  seq;
    i64  expires_unix;
    b32  has_win64;
    b32  has_linux64;
    u64  win_wire_size;
    u64  linux_wire_size;
} UpdateServerAppInfo;

typedef struct {
    u64  seq;
    i32  status;
    u32  pad;
    u64  bytes_sent;
    char peer_ip[48];
    char user_name[40];
    char method[8];
    char path[128];
} UpdateServerLogEntry;

typedef struct {
    u32  id;
    b32  revoked;
    b32  up_to_date;         /* 1 if last_version >= published version for last_app */
    u32  check_count;
    u32  download_count;
    u32  pad;
    u64  bytes_transferred;
    i64  last_seen_unix;
    char name[48];
    char token[40];
    char last_app[32];
    char last_version[24];
    char last_ip[48];
} UpdateServerUserInfo;

typedef struct {
    u32  revision;
    b32  running;
    b32  require_token;      /* 1 = private server (403 without active user token) */
    u16  port;
    u16  pad;
    char bind_ip[48];
    char lan_ip[48];
    char root_dir[256];
    char key_path[256];
    char pubkey_hex[72];
    char last_error[192];
    char last_status[192];
    u64  total_requests;
    u64  total_bytes_sent;
    u32  app_count;
    UpdateServerAppInfo  apps[UPDATER_SERVER_MAX_APPS];
    u32  user_count;
    UpdateServerUserInfo users[UPDATER_SERVER_MAX_USERS];
    u32  log_count;
    UpdateServerLogEntry logs[UPDATER_SERVER_MAX_LOGS];
} UpdateServerView;

typedef struct {
    const UpdaterView      *view;
    void (*check_now)(void);
    void (*download)(void);
    void (*cancel)(void);
    void (*apply_and_restart)(void);
    void (*set_feed_url)(const char *url);
    void (*set_auto_check)(b32 enabled);
    void (*set_access_token)(const char *token);
    /* Self-hosted update server controls (populated in Host/ManagerC; NULL in standalone exports). */
    const UpdateServerView *server_view;
    void (*server_start)(u16 port, const char *bind_ip, const char *root_dir);
    void (*server_stop)(void);
    void (*server_refresh)(void);
    void (*server_keygen)(const char *key_path);
    void (*server_publish)(const char *app_name, const char *version, const char *target,
                           const char *bin_path, const char *notes, const char *key_path);
    void (*server_user_add)(const char *name);
    void (*server_user_set_revoked)(const char *name, b32 revoked);
    void (*server_user_rename)(const char *old_name, const char *new_name);
    void (*server_set_require_token)(b32 require_token);
} UpdaterAPI;

#endif /* FASTC_UPDATER_VIEW_H */
