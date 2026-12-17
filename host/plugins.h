#ifndef FASTC_PLUGINS_H
#define FASTC_PLUGINS_H

#include <stddef.h>
#include <stdio.h>
#include "plugin_api.h"

enum {
    FASTC_AUX_PLUGINS_MAX = 7,
    FASTC_PLUGIN_OUTBOX_CAP = 16,
    FASTC_PLUGIN_MSG_MAX = 256,
};

typedef struct {
    char name[64];
    char dir[512];
} PluginManifestEntry;

/* Host-side: parse optional <app_dir>/plugins.conf (lines: "plugin <name> <rel_dir>"). */
int plugins_parse_manifest(const char *app_dir, PluginManifestEntry *out_entries, int max_entries);

/* Guest-side lifecycle & runtime API. */
int  plugins_activate_slot(int slot, const char *name, const char *dir, int fd,
                           const char *schema, int is_reload, const HostAPI *host,
                           int *out_gen, size_t *out_state_bytes, int *out_migrated,
                           char *err, size_t cap);
void plugins_tick_all(const HostAPI *host);
void plugins_shutdown_all(void);
void plugins_format_list(FILE *out);
int  plugins_find_module_address(uintptr_t address, uintptr_t *out_load_base);

/* HostAPI callbacks exposed to primary and auxiliary plugins. */
S32 plugins_api_count(void);
S32 plugins_api_state_copy(const char *name, void *dst, U64 cap, U64 *out_size);
S32 plugins_api_send(const char *name, const char *command);
S32 plugins_api_publish(const char *sender_name, const char *message);
S32 plugins_api_poll_outbox(const char *name, char *dst, U64 cap);

#endif /* FASTC_PLUGINS_H */
