#ifndef FASTC_PLUGINS_H
#define FASTC_PLUGINS_H

#include "base.h"
#include "plugin_api.h"

enum {
    FASTC_AUX_PLUGINS_LIMIT = 4096,
    FASTC_PLUGIN_OUTBOX_CAP = 16,
    FASTC_PLUGIN_MSG_MAX = 256,
};

typedef struct {
    char name[64];
    char dir[512];
} PluginManifestEntry;

typedef struct {
    void **states;
    usize *sizes;
    int count;
} AuxPluginStagedRestore;

/* Host-side: parse optional <app_dir>/plugins.conf (lines: "plugin <name> <rel_dir>").
 * Dynamically allocates *out_entries (caller frees with os_mem_free). Returns entry count. */
int plugins_parse_manifest_alloc(const char *app_dir, PluginManifestEntry **out_entries);

/* Guest-side lifecycle & runtime API. */
int  plugins_activate_slot(int slot, const char *name, const char *dir, int fd,
                           const char *schema, int is_reload, const HostAPI *host,
                           int *out_gen, usize *out_state_bytes, int *out_migrated,
                           char *err, usize cap);
int  plugins_unload_slot(int slot);
void plugins_rebind_undo(void);
void plugins_tick_all(const HostAPI *host);
void plugins_shutdown_all(void);
void plugins_format_list(StrBuf *out);
int  plugins_find_module_address(uptr address, uptr *out_load_base);
int  plugins_serialize_states(u8 **out_buf, u32 *out_len, u32 *out_count);
int  plugins_stage_restore_states(const u8 *data, u32 data_len, u32 count,
                                  AuxPluginStagedRestore *out_staged);
void plugins_commit_restore_states(AuxPluginStagedRestore *staged, const HostAPI *host);
void plugins_discard_restore_states(AuxPluginStagedRestore *staged);

/* HostAPI callbacks exposed to primary and auxiliary plugins. */
i32 plugins_api_count(void);
i32 plugins_api_state_copy(const char *name, void *dst, u64 cap, u64 *out_size);
i32 plugins_api_send(const char *name, const char *command);
i32 plugins_api_publish(const char *sender_name, const char *message);
i32 plugins_api_poll_outbox(const char *name, char *dst, u64 cap);
i32 plugins_api_info(i32 index, char *name_dst, u64 name_cap, i32 *out_has_draw);
i32 plugins_api_draw_pane(const char *name, void *app, i32 x, i32 y, i32 w, i32 h, i32 hovered, i32 locked);
i32 plugins_api_query(const char *name, const char *topic, void *dst, u64 cap, u64 *out_size);
i32 plugins_api_call(const char *name, u32 op, const void *in, u64 in_size,
                     void *out, u64 out_cap, u64 *out_size);
i32 plugins_api_draw_pane_ex(const char *name, void *app, PluginPaneParams *params);
i32 plugins_api_draw_header(const char *name, void *app, PluginPaneHeaderParams *params);
i32 plugins_api_viewer_caps(const char *name, ViewerCap *out_cap);

/* Live embedded applet preview runtime (Guest-side). */
int  preview_applet_activate(const char *dir, int fd, const char *schema, int is_reload,
                             const HostAPI *host, int *out_gen, char *err, usize cap);
void preview_applet_unload(void);
i32  preview_applet_draw(void *parent_app, i32 x, i32 y, i32 w, i32 h, i32 focused, i32 hovered);
i32  preview_applet_is_focused(void);
int  preview_applet_find_address(uptr address, uptr *out_load_base);

#endif /* FASTC_PLUGINS_H */
