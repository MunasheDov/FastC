#ifndef FASTC_EXPORT_APP_META_H
#define FASTC_EXPORT_APP_META_H

#include "host_internal.h"
#include "updater.h"
#include "treemap_services.h"
#ifndef _WIN32
#include "mpris_linux.h"
#endif

/* Per-app metadata and optional service hooks emitted into gen/<app>_meta.c.
 * Allows export/main.c to be compiled ONCE per platform while apps without
 * media/updater leave those pointers NULL and avoid linking those libraries. */
typedef struct FastCAppMeta {
    const char *app_name;
    const char *app_version;
    const char *update_url;
    const char *update_fallback_url;
    const char *update_token;
    const char *update_pubkey;
    const char *update_pubkey2;
    const char *mpris_identity;
    const u8   *icon_blob;
    usize       icon_blob_len;
    const u8   *i18n_blob;
    usize       i18n_blob_len;
    u32         has_media;
    u32         has_updater;
    i32             (*media_init)(i32 headless);
    void            (*media_shutdown)(void);
    void            (*media_set_wake_fn)(void (*fn)(void));
    void            (*media_sync_os_theme)(void);
    const MediaAPI *(*media_api)(void);
    void            (*media_set_dir)(const char *dir_path);
    i32             (*media_needs_redraw)(void);
    i32             (*media_needs_minimized_sync)(void);
    i32             (*media_handle_dropped_paths)(const char *const *paths, u32 count,
                                                  i32 has_pos, f32 drop_x, f32 drop_y);
    i32             (*media_handle_file_args)(const char *const *paths, u32 count);
    void            (*media_drag_hover_update)(const char *const *paths, u32 count,
                                               b32 paths_changed, f32 x, f32 y);
    void            (*media_drag_hover_clear)(void);
    void            (*media_poll_presence)(i32 minimized, i32 focus_gained);
#ifndef _WIN32
    b32  (*mpris_init)(const char *identity, const MprisCallbacks *cb);
    void (*mpris_poll)(void);
    void (*mpris_update)(const MprisState *st);
    void (*mpris_shutdown)(void);
#endif
    void              (*updater_boot_begin)(const char *app_name, const char *version, i32 argc, char **argv);
    void              (*updater_boot_confirm)(void);
    b32               (*updater_init)(const UpdaterConfig *cfg);
    void              (*updater_shutdown)(void);
    void              (*updater_set_wake_fn)(void (*fn)(void));
    void              (*updater_set_pre_restart_fn)(void (*fn)(void));
    const UpdaterAPI *(*updater_api)(void);
    b32               (*updater_needs_redraw)(void);
    u32                has_treemap;
    void              (*treemap_init)(const char *app_name, i32 headless, i32 stdio_mode,
                                      i32 ctl_enabled, const char *socket_override);
    void              (*treemap_shutdown)(void);
    const TreemapServices *(*treemap_api)(void);
    i32               (*treemap_needs_redraw)(void);
    i32               (*treemap_quit_requested)(void);
    i32               (*treemap_cli)(i32 argc, char **argv);
} FastCAppMeta;

extern const FastCAppMeta g_fastc_app_meta;

#endif
