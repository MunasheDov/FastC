#define DRAW_STREAM_OPS
#include "host_internal.h"
#include "os.h"
#include "plugins.h"
#include "modules.h"
#include "fastc.h"
#include "project_view.h"

typedef void (*AuxSetupFn)(void *state, const HostAPI *host);
typedef void (*AuxReloadFn)(void *state, const HostAPI *host);
typedef void (*AuxTickFn)(void *state, const HostAPI *host);
typedef void (*AuxCommandFn)(void *state, const HostAPI *host, const char *command);
typedef void (*AuxDrawPaneFn)(void *state, App *app, int x, int y, int w, int h, int hovered, int locked);
typedef void (*AuxDrawPaneExFn)(void *state, App *app, PluginPaneParams *params);
typedef i32  (*AuxDrawHeaderFn)(void *state, App *app, PluginPaneHeaderParams *params);
typedef i32  (*AuxQueryFn)(void *state, const HostAPI *host, const char *topic, void *dst, u64 cap, u64 *out_size);
typedef i32  (*AuxCallFn)(void *state, const HostAPI *host, u32 op, const void *in, u64 in_size,
                          void *out, u64 out_cap, u64 *out_size);
typedef i32  (*AuxViewerCapsFn)(ViewerCap *out_cap);

typedef struct {
    int active;
    int slot;
    int generation;
    char name[64];
    char dir[512];
    LoadedModule mod;
    AuxSetupFn setup_fn;
    AuxReloadFn reload_fn;
    AuxTickFn tick_fn;
    AuxCommandFn command_fn;
    AuxDrawPaneFn draw_pane_fn;
    AuxDrawPaneExFn draw_pane_ex_fn;
    AuxDrawHeaderFn draw_header_fn;
    AuxQueryFn query_fn;
    AuxCallFn call_fn;
    AuxViewerCapsFn viewer_caps_fn;
    int outbox_head;
    int outbox_count;
    char outbox[FASTC_PLUGIN_OUTBOX_CAP][FASTC_PLUGIN_MSG_MAX];
    const HostAPI *bound_host;
    const void *bound_project_view;
    const void *bound_recorder_status;
    const void *bound_control_view;
    const void *bound_media;
    const void *bound_media_view;
    const void *bound_updater;
    const void *bound_updater_view;
    const void *bound_server_view;
    const void *bound_app;
    int bound_stage_ok;
} AuxPluginSlot;

static AuxPluginSlot *aux_slots = NULL;
static int aux_slots_cap = 0;
static const HostAPI *aux_active_host = NULL;

static int aux_ensure_slot(int slot_id) {
    if (slot_id < 1 || slot_id > FASTC_AUX_PLUGINS_LIMIT) return 0;
    if (slot_id <= aux_slots_cap) return 1;
    int next_cap = aux_slots_cap ? aux_slots_cap * 2 : 16;
    while (next_cap < slot_id) next_cap *= 2;
    if (next_cap > FASTC_AUX_PLUGINS_LIMIT) next_cap = FASTC_AUX_PLUGINS_LIMIT;
    AuxPluginSlot *grown = (AuxPluginSlot *)os_mem_realloc(aux_slots, (usize)next_cap * sizeof(*grown));
    if (!grown) return 0;
    MemoryZero(grown + aux_slots_cap, (usize)(next_cap - aux_slots_cap) * sizeof(*grown));
    for (int i = aux_slots_cap; i < next_cap; ++i) {
        grown[i].mod.fd = -1;
    }
    aux_slots = grown;
    aux_slots_cap = next_cap;
    return 1;
}

static int valid_plugin_name(const char *name) {
    if (!name || !*name) return 0;
    usize length = 0;
    while (name[length]) {
        u8 c = (u8)name[length];
        if (!(ascii_is_alnum(c) || c == '_' || c == '-')) {
            return 0;
        }
        length++;
        if (length >= 32) return 0;
    }
    return !cstr_eq(name, "app");
}

static int valid_relative_plugin_dir(const char *rel) {
    if (!rel || !*rel || rel[0] == '/') return 0;
    const char *cursor = rel;
    while (*cursor) {
        if (cursor[0] == '.' && cursor[1] == '.' &&
            (cursor[2] == '/' || cursor[2] == '\0') &&
            (cursor == rel || cursor[-1] == '/')) {
            return 0;
        }
        cursor++;
    }
    return 1;
}

static s8 next_ws_token(s8 *rest) {
    isize i = 0;
    while (i < rest->len && ascii_is_space(rest->data[i])) i++;
    isize start = i;
    while (i < rest->len && !ascii_is_space(rest->data[i])) i++;
    s8 tok = s8_slice(*rest, start, i);
    *rest = s8_slice(*rest, i, rest->len);
    return tok;
}

int plugins_parse_manifest_alloc(const char *app_dir, PluginManifestEntry **out_entries) {
    if (out_entries) *out_entries = NULL;
    if (!app_dir || !*app_dir || !out_entries) return 0;
    char manifest_path[1024];
    if (cstr_fmt(manifest_path, sizeof manifest_path, "%s/plugins.conf", app_dir) >= sizeof manifest_path)
        return 0;

    usize used = 0;
    u8 *buffer = os_file_read_alloc(manifest_path, MB(4), &used);
    if (!buffer) return 0;

    PluginManifestEntry *entries = NULL;
    int entry_count = 0;
    int entry_cap = 0;
    s8 rem = s8_from_parts(buffer, (isize)used);
    while (rem.len > 0) {
        s8_cut_result ln = s8_cut(rem, '\n');
        rem = ln.tail;
        s8 line = s8_cut(ln.head, '#').head;

        s8 tok_kw = next_ws_token(&line);
        s8 tok_name = next_ws_token(&line);
        s8 tok_dir = next_ws_token(&line);
        if (tok_kw.len > 0 && tok_name.len > 0 && tok_dir.len > 0 &&
            s8_eq(tok_kw, s8_lit("plugin"))) {
            char name[64];
            char rel_dir[384];
            s8_copy_z(tok_name, name, sizeof name);
            s8_copy_z(tok_dir, rel_dir, sizeof rel_dir);
            if (valid_plugin_name(name) && valid_relative_plugin_dir(rel_dir)) {
                int duplicate = 0;
                for (int index = 0; index < entry_count; ++index) {
                    if (cstr_eq(entries[index].name, name)) {
                        duplicate = 1;
                        break;
                    }
                }
                if (!duplicate && entry_count < FASTC_AUX_PLUGINS_LIMIT) {
                    char joined[512];
                    char probe[640];
                    const char *resolved_dir = NULL;
                    if (cstr_fmt(joined, sizeof joined, "%s/%s", app_dir, rel_dir) < sizeof joined &&
                        cstr_fmt(probe, sizeof probe, "%s/app.c", joined) < sizeof probe &&
                        os_file_readable(probe)) {
                        resolved_dir = joined;
                    } else if (cstr_fmt(probe, sizeof probe, "%s/app.c", rel_dir) < sizeof probe &&
                               os_file_readable(probe)) {
                        resolved_dir = rel_dir;
                    } else if (cstr_fmt(joined, sizeof joined, "%s/../../%s", app_dir, rel_dir) < sizeof joined &&
                               cstr_fmt(probe, sizeof probe, "%s/app.c", joined) < sizeof probe &&
                               os_file_readable(probe)) {
                        resolved_dir = joined;
                    }
                    if (resolved_dir) {
                        if (entry_count == entry_cap) {
                            int next_cap = entry_cap ? entry_cap * 2 : 16;
                            if (next_cap > FASTC_AUX_PLUGINS_LIMIT) next_cap = FASTC_AUX_PLUGINS_LIMIT;
                            PluginManifestEntry *grown = (PluginManifestEntry *)os_mem_realloc(
                                entries, (usize)next_cap * sizeof(*grown));
                            if (!grown) break;
                            entries = grown;
                            entry_cap = next_cap;
                        }
                        MemoryZero(&entries[entry_count], sizeof(entries[entry_count]));
                        cstr_fmt(entries[entry_count].name, sizeof entries[entry_count].name, "%s", name);
                        cstr_fmt(entries[entry_count].dir, sizeof entries[entry_count].dir, "%s", resolved_dir);
                        entry_count++;
                    }
                }
            }
        }
    }
    os_mem_free(buffer);
    *out_entries = entries;
    return entry_count;
}

static AuxPluginSlot *find_slot_by_name(const char *name) {
    if (!name || !*name) return NULL;
    for (int index = 0; index < aux_slots_cap; ++index) {
        if (aux_slots[index].active && cstr_eq(aux_slots[index].name, name)) {
            return &aux_slots[index];
        }
    }
    return NULL;
}

int plugins_activate_slot(int slot_id, const char *name, const char *dir, int fd,
                          const char *schema, int is_reload, const HostAPI *host,
                          int *out_gen, usize *out_state_bytes, int *out_migrated,
                          char *err, usize cap) {
    if (err && cap) err[0] = '\0';
    if (out_migrated) *out_migrated = 0;
    if (slot_id < 1 || slot_id > FASTC_AUX_PLUGINS_LIMIT || !name || !*name || !schema || !*schema) {
        cstr_fmt(err, cap, "invalid aux plugin slot or schema");
        if (fd >= 0) os_file_close_handle(fd);
        return 0;
    }
    if (!aux_ensure_slot(slot_id)) {
        cstr_fmt(err, cap, "cannot allocate aux plugin slot %d", slot_id);
        if (fd >= 0) os_file_close_handle(fd);
        return 0;
    }
    AuxPluginSlot *slot = &aux_slots[slot_id - 1];
    aux_active_host = host;

    int migrated = 0;
    LoadedModule staged;
    const LoadedModule *prev = (is_reload && slot->active) ? &slot->mod : NULL;
    if (!loaded_module_prepare(&staged, fd, schema, prev, 1, &migrated, err, cap)) {
        return 0;
    }

    AuxSetupFn setup_fn     = (AuxSetupFn)os_lib_sym(staged.handle, "plugin_setup");
    AuxReloadFn reload_fn   = (AuxReloadFn)os_lib_sym(staged.handle, "plugin_on_reload");
    AuxTickFn tick_fn       = (AuxTickFn)os_lib_sym(staged.handle, "plugin_tick");
    AuxCommandFn command_fn = (AuxCommandFn)os_lib_sym(staged.handle, "plugin_command");
    AuxDrawPaneFn draw_fn       = (AuxDrawPaneFn)os_lib_sym(staged.handle, "plugin_draw_pane");
    AuxDrawPaneExFn draw_ex_fn  = (AuxDrawPaneExFn)os_lib_sym(staged.handle, "plugin_draw_pane_ex");
    AuxDrawHeaderFn hdr_fn      = (AuxDrawHeaderFn)os_lib_sym(staged.handle, "plugin_draw_header");
    AuxQueryFn query_fn         = (AuxQueryFn)os_lib_sym(staged.handle, "plugin_query");
    AuxCallFn call_fn           = (AuxCallFn)os_lib_sym(staged.handle, "plugin_call");
    AuxViewerCapsFn vcaps_fn    = (AuxViewerCapsFn)os_lib_sym(staged.handle, "plugin_viewer_caps");

    LoadedModule old_mod = slot->mod;
    int was_active = slot->active;

    slot->active = 1;
    slot->slot = slot_id;
    slot->generation = was_active ? (slot->generation + 1) : 1;
    staged.capabilities |= (setup_fn ? MODULE_CAP_SETUP : 0u) |
                           (reload_fn ? MODULE_CAP_ON_RELOAD : 0u);
    slot->mod = staged;
    cstr_fmt(slot->name, sizeof slot->name, "%s", name);
    cstr_fmt(slot->dir, sizeof slot->dir, "%s", dir ? dir : "");
    slot->setup_fn = setup_fn;
    slot->reload_fn = reload_fn;
    slot->tick_fn = tick_fn;
    slot->command_fn = command_fn;
    slot->draw_pane_fn = draw_fn;
    slot->draw_pane_ex_fn = draw_ex_fn;
    slot->draw_header_fn = hdr_fn;
    slot->query_fn = query_fn;
    slot->call_fn = call_fn;
    slot->viewer_caps_fn = vcaps_fn;
    slot->bound_host = NULL;
    slot->bound_project_view = NULL;
    slot->bound_recorder_status = NULL;
    slot->bound_control_view = NULL;
    slot->bound_media = NULL;
    slot->bound_media_view = NULL;
    slot->bound_updater = NULL;
    slot->bound_updater_view = NULL;
    slot->bound_server_view = NULL;
    slot->bound_app = NULL;
    slot->bound_stage_ok = 0;
    if (!was_active) {
        slot->outbox_head = 0;
        slot->outbox_count = 0;
    }

    loaded_module_register_host_bounds(&slot->mod, host);
    undo_bind_slot(&g_rt.guest.app, slot_id, slot->mod.state, slot->mod.state_size);
    if (!is_reload || !was_active) {
        if (slot->setup_fn) slot->setup_fn(slot->mod.state, host);
    } else if (slot->reload_fn) {
        slot->reload_fn(slot->mod.state, host);
    }

    if (was_active) loaded_module_release(&old_mod);
    if (out_gen) *out_gen = slot->generation;
    if (out_state_bytes) *out_state_bytes = slot->mod.state_size;
    if (out_migrated) *out_migrated = migrated;
    return 1;
}

int plugins_unload_slot(int slot_id) {
    if (slot_id < 1 || slot_id > aux_slots_cap) return 0;
    AuxPluginSlot *slot = &aux_slots[slot_id - 1];
    if (!slot->active) return 0;
    undo_bind_slot(&g_rt.guest.app, slot_id, NULL, 0);
    loaded_module_release(&slot->mod);
    MemoryZero(slot, sizeof *slot);
    slot->mod.fd = -1;
    return 1;
}

void plugins_rebind_undo(void) {
    for (int index = 0; index < aux_slots_cap; ++index) {
        AuxPluginSlot *slot = &aux_slots[index];
        if (slot->active && slot->mod.state && slot->mod.state_size > 0) {
            undo_bind_slot(&g_rt.guest.app, index + 1, slot->mod.state, slot->mod.state_size);
        }
    }
}

void plugins_tick_all(const HostAPI *host) {
    aux_active_host = host;
    for (int index = 0; index < aux_slots_cap; ++index) {
        AuxPluginSlot *slot = &aux_slots[index];
        if (!slot->active || !slot->tick_fn) continue;
        loaded_module_register_host_bounds(&slot->mod, host);
        slot->tick_fn(slot->mod.state, host);
    }
}

void plugins_shutdown_all(void) {
    preview_applet_unload();
    for (int index = 0; index < aux_slots_cap; ++index) {
        plugins_unload_slot(index + 1);
    }
    os_mem_free(aux_slots);
    aux_slots = NULL;
    aux_slots_cap = 0;
}

int plugins_find_module_address(uptr address, uptr *out_load_base) {
    if (preview_applet_find_address(address, out_load_base)) return 1;
    for (int index = 0; index < aux_slots_cap; ++index) {
        const AuxPluginSlot *slot = &aux_slots[index];
        if (slot->active && slot->mod.mod_lo < slot->mod.mod_hi &&
            address >= slot->mod.mod_lo && address < slot->mod.mod_hi) {
            if (out_load_base) *out_load_base = slot->mod.mod_load;
            return 1;
        }
    }
    return 0;
}

int plugins_serialize_states(u8 **out_buf, u32 *out_len, u32 *out_count) {
    if (out_buf) *out_buf = NULL;
    if (out_len) *out_len = 0;
    if (out_count) *out_count = 0;
    if (!out_buf || !out_len || !out_count) return 0;

    u8 *buf = NULL;
    usize used = 0;
    usize cap = 0;
    u32 count = 0;

    for (int index = 0; index < aux_slots_cap; ++index) {
        const AuxPluginSlot *slot = &aux_slots[index];
        if (!slot->active || !slot->mod.state || !slot->mod.schema || !slot->name[0]) continue;

        u8 *packed = NULL;
        usize need = 0;
        int ok = jit_marshal_pack_alloc(slot->mod.schema, slot->mod.state, GMSG_MAX_PAYLOAD, &packed, &need);
        if (ok) {
            usize entry_bytes = sizeof(AuxPluginStateEntryHeader) + need;
            if (entry_bytes > GMSG_MAX_PAYLOAD - used) {
                ok = 0;
            } else {
                if (used + entry_bytes > cap) {
                    usize next_cap = cap ? cap * 2 : 4096;
                    while (next_cap < used + entry_bytes) next_cap *= 2;
                    if (next_cap > GMSG_MAX_PAYLOAD) next_cap = used + entry_bytes;
                    u8 *nb = (u8 *)os_mem_realloc(buf, next_cap);
                    if (!nb) ok = 0;
                    else {
                        buf = nb;
                        cap = next_cap;
                    }
                }
                if (ok) {
                    AuxPluginStateEntryHeader hdr;
                    MemoryZero(&hdr, sizeof(hdr));
                    s8_copy_z(s8_from_cstr(slot->name), hdr.name, sizeof(hdr.name));
                    hdr.data_len = (u32)need;
                    MemoryCopy(buf + used, &hdr, sizeof(hdr));
                    MemoryCopy(buf + used + sizeof(hdr), packed, need);
                    used += entry_bytes;
                    count++;
                }
            }
        }
        os_mem_free(packed);
        if (!ok) {
            os_mem_free(buf);
            return 0;
        }
    }

    *out_buf = buf;
    *out_len = (u32)used;
    *out_count = count;
    return 1;
}

void plugins_discard_restore_states(AuxPluginStagedRestore *staged) {
    if (!staged) return;
    if (staged->states) {
        for (int index = 0; index < staged->count; ++index) {
            os_mem_free(staged->states[index]);
        }
        os_mem_free(staged->states);
    }
    os_mem_free(staged->sizes);
    MemoryZero(staged, sizeof(*staged));
}

int plugins_stage_restore_states(const u8 *data, u32 data_len, u32 count,
                                 AuxPluginStagedRestore *out_staged) {
    if (!out_staged) return 0;
    MemoryZero(out_staged, sizeof(*out_staged));
    if (count == 0) return data_len == 0 ? 1 : 0;
    if (count > FASTC_AUX_PLUGINS_LIMIT || !data || data_len == 0) return 0;

    int stage_cap = aux_slots_cap > 0 ? aux_slots_cap : 1;
    out_staged->states = (void **)os_mem_calloc((usize)stage_cap, sizeof(void *));
    out_staged->sizes = (usize *)os_mem_calloc((usize)stage_cap, sizeof(usize));
    if (!out_staged->states || !out_staged->sizes) {
        plugins_discard_restore_states(out_staged);
        return 0;
    }
    out_staged->count = stage_cap;

    char (*seen_names)[64] = (char (*)[64])os_mem_calloc((usize)count, sizeof(*seen_names));
    if (!seen_names) {
        plugins_discard_restore_states(out_staged);
        return 0;
    }
    u32 seen_count = 0;
    usize off = 0;

    for (u32 i = 0; i < count; ++i) {
        if (off + sizeof(AuxPluginStateEntryHeader) > (usize)data_len) goto fail;
        AuxPluginStateEntryHeader hdr;
        MemoryCopy(&hdr, data + off, sizeof(hdr));
        off += sizeof(hdr);

        if (hdr.reserved != 0 ||
            !mem_find_byte(hdr.name, 0, sizeof(hdr.name)) ||
            hdr.name[0] == '\0' ||
            hdr.data_len == 0 ||
            hdr.data_len > (u32)((usize)data_len - off)) {
            goto fail;
        }
        for (u32 s = 0; s < seen_count; ++s) {
            if (cstr_eq(seen_names[s], hdr.name)) goto fail;
        }
        s8_copy_z(s8_from_cstr(hdr.name), seen_names[seen_count++], sizeof(seen_names[0]));

        const u8 *blob = data + off;
        off += hdr.data_len;

        AuxPluginSlot *slot = find_slot_by_name(hdr.name);
        if (slot && slot->mod.state && slot->mod.schema &&
            slot->slot >= 1 && slot->slot <= out_staged->count) {
            int idx = slot->slot - 1;
            void *buf = os_mem_calloc(1, slot->mod.state_size);
            if (!buf) goto fail;
            if (jit_marshal_unpack(slot->mod.schema, blob, hdr.data_len, buf, 1) != 1) {
                os_mem_free(buf);
                goto fail;
            }
            out_staged->states[idx] = buf;
            out_staged->sizes[idx] = slot->mod.state_size;
        } else if (jit_marshal_unpack(NULL, blob, hdr.data_len, NULL, 1) != 1) {
            goto fail;
        }
    }

    os_mem_free(seen_names);
    if (off != (usize)data_len) {
        plugins_discard_restore_states(out_staged);
        return 0;
    }
    return 1;

fail:
    os_mem_free(seen_names);
    plugins_discard_restore_states(out_staged);
    return 0;
}

void plugins_commit_restore_states(AuxPluginStagedRestore *staged, const HostAPI *host) {
    if (!staged) return;
    int limit = Min(staged->count, aux_slots_cap);
    for (int index = 0; index < limit; ++index) {
        if (staged->states && staged->states[index]) {
            AuxPluginSlot *slot = &aux_slots[index];
            if (slot->active && slot->mod.state && slot->mod.state_size == staged->sizes[index]) {
                MemoryCopy(slot->mod.state, staged->states[index], staged->sizes[index]);
                loaded_module_register_host_bounds(&slot->mod, host);
            }
            os_mem_free(staged->states[index]);
            staged->states[index] = NULL;
            staged->sizes[index] = 0;
        }
    }
    plugins_discard_restore_states(staged);
}

static void append_cap_flag(StrBuf *sb, const char *flag) {
    if (sb->len > 0) sb_char(sb, ',');
    sb_cstr(sb, flag);
}

void plugins_format_list(StrBuf *out) {
    if (!out) return;
    int total = 1;
    for (int index = 0; index < aux_slots_cap; ++index) {
        if (aux_slots[index].active) total++;
    }
    char caps_buf[64];
    StrBuf caps = sb_from_buf(caps_buf, sizeof caps_buf);
    if (g_rt.guest.plugin_caps & MODULE_CAP_SETUP) append_cap_flag(&caps, "setup");
    if (g_rt.guest.plugin_caps & MODULE_CAP_ON_RELOAD) append_cap_flag(&caps, "on_reload");
    if (g_rt.use_bounds || (g_rt.guest.plugin_caps & MODULE_CAP_BOUNDS)) append_cap_flag(&caps, "bounds");
    sb_fmt(out, "OK plugins=%d\nPLUGIN slot=0 name=%s abi=%d gen=%d state_bytes=%llu bounds=%d caps=%s app=%s\n",
           total,
           g_rt.guest.plugin_name[0] ? g_rt.guest.plugin_name : "app",
           FASTC_MODULE_ABI, g_rt.active_gen,
           (u64)g_rt.guest.app_state_sz, g_rt.use_bounds,
           caps.len > 0 ? sb_cstr_out(&caps) : "none", g_rt.app_dir);

    for (int index = 0; index < aux_slots_cap; ++index) {
        const AuxPluginSlot *slot = &aux_slots[index];
        if (!slot->active) continue;
        char acaps_buf[96];
        StrBuf acaps = sb_from_buf(acaps_buf, sizeof acaps_buf);
        if (slot->setup_fn) append_cap_flag(&acaps, "setup");
        if (slot->reload_fn) append_cap_flag(&acaps, "on_reload");
        if (slot->tick_fn) append_cap_flag(&acaps, "tick");
        if (slot->command_fn) append_cap_flag(&acaps, "command");
        if (slot->call_fn) append_cap_flag(&acaps, "call");
        if (slot->draw_pane_fn || slot->draw_pane_ex_fn) append_cap_flag(&acaps, "draw_pane");
        if (slot->draw_header_fn) append_cap_flag(&acaps, "draw_header");
        if (slot->query_fn) append_cap_flag(&acaps, "query");
        if (slot->mod.bounds) append_cap_flag(&acaps, "bounds");
        sb_fmt(out, "PLUGIN slot=%d name=%s abi=%d gen=%d state_bytes=%zu bounds=%d caps=%s app=%s\n",
               slot->slot, slot->name, FASTC_MODULE_ABI, slot->generation,
               slot->mod.state_size, slot->mod.bounds,
               acaps.len > 0 ? sb_cstr_out(&acaps) : "none", slot->dir);
    }
    sb_cstr(out, "END\n");
}

i32 plugins_api_count(void) {
    i32 count = 1;
    for (int index = 0; index < aux_slots_cap; ++index) {
        if (aux_slots[index].active) count++;
    }
    return count;
}

i32 plugins_api_state_copy(const char *name, void *dst, u64 cap, u64 *out_size) {
    if (out_size) *out_size = 0;
    const AuxPluginSlot *slot = find_slot_by_name(name);
    if (!slot || !slot->mod.state) return 0;
    if (out_size) *out_size = (u64)slot->mod.state_size;
    if (!dst || cap < (u64)slot->mod.state_size) return 0;
    MemoryCopy(dst, slot->mod.state, slot->mod.state_size);
    return 1;
}

typedef struct {
    char send_buf[FASTC_PLUGIN_MSG_MAX];
    char query_topic[64];
    u64  query_out_size;
    PluginPaneParams pane_params;
    PluginPaneHeaderParams header_params;
    ViewerCap viewer_cap;
    u8   call_in_stage[65536];
    u8   query_stage[131072];
} PluginApiStage;

static PluginApiStage g_plugin_stage;

static void register_plugin_stage_bounds(AuxPluginSlot *slot) {
    const void *pv = (aux_active_host && aux_active_host->project) ? (const void *)aux_active_host->project->view : NULL;
    const void *rs = (aux_active_host && aux_active_host->recorder) ? (const void *)aux_active_host->recorder->status : NULL;
    const void *cv = (aux_active_host && aux_active_host->control) ? (const void *)aux_active_host->control->view : NULL;
    const void *md = aux_active_host ? (const void *)aux_active_host->media : NULL;
    const void *mv = (aux_active_host && aux_active_host->media) ? (const void *)aux_active_host->media->view : NULL;
    const void *up = aux_active_host ? (const void *)aux_active_host->updater : NULL;
    const void *uv = (aux_active_host && aux_active_host->updater) ? (const void *)aux_active_host->updater->view : NULL;
    const void *sv = (aux_active_host && aux_active_host->updater) ? (const void *)aux_active_host->updater->server_view : NULL;
    if (slot->bound_host != aux_active_host ||
        slot->bound_project_view != pv ||
        slot->bound_recorder_status != rs ||
        slot->bound_control_view != cv ||
        slot->bound_media != md ||
        slot->bound_media_view != mv ||
        slot->bound_updater != up ||
        slot->bound_updater_view != uv ||
        slot->bound_server_view != sv) {
        loaded_module_register_host_bounds(&slot->mod, aux_active_host);
        slot->bound_host = aux_active_host;
        slot->bound_project_view = pv;
        slot->bound_recorder_status = rs;
        slot->bound_control_view = cv;
        slot->bound_media = md;
        slot->bound_media_view = mv;
        slot->bound_updater = up;
        slot->bound_updater_view = uv;
        slot->bound_server_view = sv;
    }
    if (!slot->bound_stage_ok && slot->mod.bound_reg) {
        slot->mod.bound_reg(&g_plugin_stage, sizeof g_plugin_stage);
        slot->bound_stage_ok = 1;
    }
}

i32 plugins_api_send(const char *name, const char *command) {
    AuxPluginSlot *slot = find_slot_by_name(name);
    if (!slot || !slot->command_fn || !command) return 0;
    cstr_fmt(g_plugin_stage.send_buf, sizeof g_plugin_stage.send_buf, "%s", command);
    register_plugin_stage_bounds(slot);
    slot->command_fn(slot->mod.state, aux_active_host, g_plugin_stage.send_buf);
    return 1;
}

i32 plugins_api_publish(const char *sender_name, const char *message) {
    AuxPluginSlot *slot = find_slot_by_name(sender_name);
    if (!slot || !message) return 0;
    int write_index;
    if (slot->outbox_count < FASTC_PLUGIN_OUTBOX_CAP) {
        write_index = (slot->outbox_head + slot->outbox_count) % FASTC_PLUGIN_OUTBOX_CAP;
        slot->outbox_count++;
    } else {
        write_index = slot->outbox_head;
        slot->outbox_head = (slot->outbox_head + 1) % FASTC_PLUGIN_OUTBOX_CAP;
    }
    cstr_fmt(slot->outbox[write_index], FASTC_PLUGIN_MSG_MAX, "%s", message);
    return 1;
}

i32 plugins_api_poll_outbox(const char *name, char *dst, u64 cap) {
    AuxPluginSlot *slot = find_slot_by_name(name);
    if (!slot || slot->outbox_count <= 0 || !dst || cap == 0) return 0;
    cstr_fmt(dst, (usize)cap, "%s", slot->outbox[slot->outbox_head]);
    slot->outbox_head = (slot->outbox_head + 1) % FASTC_PLUGIN_OUTBOX_CAP;
    slot->outbox_count--;
    return 1;
}

i32 plugins_api_info(i32 index, char *name_dst, u64 name_cap, i32 *out_has_draw) {
    if (name_dst && name_cap > 0) name_dst[0] = '\0';
    if (out_has_draw) *out_has_draw = 0;
    if (index < 0) return 0;
    i32 seen = 0;
    for (int i = 0; i < aux_slots_cap; ++i) {
        const AuxPluginSlot *slot = &aux_slots[i];
        if (!slot->active) continue;
        if (seen == index) {
            if (name_dst && name_cap > 0) {
                cstr_fmt(name_dst, (usize)name_cap, "%s", slot->name);
            }
            if (out_has_draw) *out_has_draw = (slot->draw_pane_fn != NULL || slot->draw_pane_ex_fn != NULL);
            return 1;
        }
        seen++;
    }
    return 0;
}

static void register_plugin_app_bounds(AuxPluginSlot *slot, void *app_ptr) {
    if (slot->bound_app != app_ptr && slot->mod.bound_reg) {
        slot->mod.bound_reg(app_ptr, sizeof(App));
        slot->bound_app = app_ptr;
    }
}

i32 plugins_api_draw_pane(const char *name, void *app_ptr, i32 x, i32 y, i32 w, i32 h, i32 hovered, i32 locked) {
    AuxPluginSlot *slot = find_slot_by_name(name);
    if (!slot || (!slot->draw_pane_fn && !slot->draw_pane_ex_fn) || !app_ptr) return 0;
    App *app = (App *)app_ptr;
    register_plugin_stage_bounds(slot);
    register_plugin_app_bounds(slot, app_ptr);
    if (slot->draw_pane_fn) {
        slot->draw_pane_fn(slot->mod.state, app, x, y, w, h, hovered, locked);
    } else {
        g_plugin_stage.pane_params = (PluginPaneParams){
            .x = x, .y = y, .w = w, .h = h,
            .instance_id = 0, .hovered = hovered, .locked = locked,
            .is_primary = 1, .can_interact = !locked, .want_redraw = 0,
        };
        slot->draw_pane_ex_fn(slot->mod.state, app, &g_plugin_stage.pane_params);
    }
    return 1;
}

i32 plugins_api_draw_pane_ex(const char *name, void *app_ptr, PluginPaneParams *params) {
    AuxPluginSlot *slot = find_slot_by_name(name);
    if (!slot || (!slot->draw_pane_ex_fn && !slot->draw_pane_fn) || !app_ptr || !params) return 0;
    App *app = (App *)app_ptr;
    register_plugin_stage_bounds(slot);
    register_plugin_app_bounds(slot, app_ptr);
    if (slot->draw_pane_ex_fn) {
        g_plugin_stage.pane_params = *params;
        g_plugin_stage.pane_params.want_redraw = 0;
        slot->draw_pane_ex_fn(slot->mod.state, app, &g_plugin_stage.pane_params);
        *params = g_plugin_stage.pane_params;
    } else {
        params->want_redraw = 0;
        slot->draw_pane_fn(slot->mod.state, app, params->x, params->y, params->w, params->h,
                           params->hovered, params->locked);
    }
    return 1;
}

i32 plugins_api_draw_header(const char *name, void *app_ptr, PluginPaneHeaderParams *params) {
    AuxPluginSlot *slot = find_slot_by_name(name);
    if (!slot || !slot->draw_header_fn || !app_ptr || !params) return 0;
    App *app = (App *)app_ptr;
    register_plugin_stage_bounds(slot);
    register_plugin_app_bounds(slot, app_ptr);
    g_plugin_stage.header_params = *params;
    i32 handled = slot->draw_header_fn(slot->mod.state, app, &g_plugin_stage.header_params);
    *params = g_plugin_stage.header_params;
    return handled;
}

i32 plugins_api_viewer_caps(const char *name, ViewerCap *out_cap) {
    if (!name || !out_cap) return 0;
    AuxPluginSlot *slot = find_slot_by_name(name);
    if (!slot || !slot->viewer_caps_fn) return 0;
    register_plugin_stage_bounds(slot);
    MemoryZero(&g_plugin_stage.viewer_cap, sizeof g_plugin_stage.viewer_cap);
    i32 ok = slot->viewer_caps_fn(&g_plugin_stage.viewer_cap);
    if (!ok) return 0;
    *out_cap = g_plugin_stage.viewer_cap;
    return 1;
}

i32 plugins_api_call(const char *name, u32 op, const void *in, u64 in_size,
                     void *out, u64 out_cap, u64 *out_size) {
    if (out_size) *out_size = 0;
    AuxPluginSlot *slot = find_slot_by_name(name);
    if (!slot || !slot->call_fn) return 0;
    g_plugin_stage.query_out_size = 0;
    register_plugin_stage_bounds(slot);

    const void *target_in = in;
    if (in && in_size > 0) {
        if (in_size <= sizeof(g_plugin_stage.call_in_stage)) {
            MemoryCopy(g_plugin_stage.call_in_stage, in, (usize)in_size);
            target_in = g_plugin_stage.call_in_stage;
        } else if (slot->mod.bound_reg) {
            slot->mod.bound_reg((void *)in, (uptr)in_size);
        }
    }
    int use_stage = (out != NULL && out_cap > 0 && out_cap <= sizeof(g_plugin_stage.query_stage));
    void *target_out = use_stage ? (void *)g_plugin_stage.query_stage : out;
    if (!use_stage && out && out_cap > 0 && slot->mod.bound_reg) {
        slot->mod.bound_reg(out, (uptr)out_cap);
    }
    i32 ok = slot->call_fn(slot->mod.state, aux_active_host, op, target_in, in_size,
                           target_out, out_cap, &g_plugin_stage.query_out_size);
    if (ok && use_stage) {
        u64 copy_n = g_plugin_stage.query_out_size > 0 ? Min(g_plugin_stage.query_out_size, out_cap) : out_cap;
        if (copy_n > 0) MemoryCopy(out, g_plugin_stage.query_stage, (usize)copy_n);
    }
    if (out_size) *out_size = g_plugin_stage.query_out_size;
    return ok;
}

i32 plugins_api_query(const char *name, const char *topic, void *dst, u64 cap, u64 *out_size) {
    if (out_size) *out_size = 0;
    AuxPluginSlot *slot = find_slot_by_name(name);
    if (!slot || !slot->query_fn || !topic) return 0;
    cstr_fmt(g_plugin_stage.query_topic, sizeof g_plugin_stage.query_topic, "%s", topic);
    g_plugin_stage.query_out_size = 0;
    register_plugin_stage_bounds(slot);
    int use_stage = (dst != NULL && cap > 0 && cap <= sizeof(g_plugin_stage.query_stage));
    void *target_dst = use_stage ? (void *)g_plugin_stage.query_stage : dst;
    if (!use_stage && dst && cap > 0 && slot->mod.bound_reg) {
        slot->mod.bound_reg(dst, (uptr)cap);
    }
    i32 ok = slot->query_fn(slot->mod.state, aux_active_host, g_plugin_stage.query_topic,
                            target_dst, cap, &g_plugin_stage.query_out_size);
    if (ok && use_stage) {
        u64 copy_n = g_plugin_stage.query_out_size > 0 ? Min(g_plugin_stage.query_out_size, cap) : cap;
        if (copy_n > 0) MemoryCopy(dst, g_plugin_stage.query_stage, (usize)copy_n);
    }
    if (out_size) *out_size = g_plugin_stage.query_out_size;
    return ok;
}

/* ---- Live Embedded Applet Preview Engine (Guest-side) ----
 * Compiles & runs any standard FastC applet (setup/draw + app_state.h) inside an
 * isolated App + UIStorage + DrawStream and composites its DrawStream cleanly
 * into any docked or floating viewer panel via ui_blit_draw_stream(). */
typedef struct {
    int          active;
    int          generation;
    char         dir[512];
    LoadedModule mod;
    PluginProcs  procs;
    App          app;
    DrawStream   ds;
    HostAPI      host_copy;
    Arena        frame_arena;
    u8          *arena_mem;
    usize        arena_cap;
    int          app_ready;
    int          bounds_ready;
    int          focused;
} PreviewApplet;

static PreviewApplet g_preview;

extern void fastc_register_bounds(App *app, void (*reg)(void *, usize));

static void preview_register_bounds(PreviewApplet *pv) {
    if (!pv || !pv->mod.bounds || !pv->mod.bound_reg) return;
    ModuleBoundRegFn reg = pv->mod.bound_reg;
    loaded_module_register_host_bounds(&pv->mod, &pv->host_copy);
    fastc_register_bounds(&pv->app, reg);
    reg(&pv->app, sizeof(pv->app));
    if (pv->app.window.title) {
        reg((void *)pv->app.window.title, cstr_len(pv->app.window.title) + 1);
    }
    reg(&pv->ds, sizeof(pv->ds));
    reg(&pv->frame_arena, sizeof(pv->frame_arena));
    if (pv->arena_mem && pv->arena_cap > 0) reg(pv->arena_mem, pv->arena_cap);
    pv->bounds_ready = 1;
}

int preview_applet_activate(const char *dir, int fd, const char *schema, int is_reload,
                            const HostAPI *host, int *out_gen, char *err, usize cap) {
    if (err && cap > 0) err[0] = '\0';
    if (!dir || !*dir || !schema || !*schema) {
        cstr_fmt(err, cap, "missing preview applet directory or AppState schema");
        if (fd >= 0) os_file_close_handle(fd);
        return 0;
    }
    LoadedModule staged;
    const LoadedModule *prev = (is_reload && g_preview.active && cstr_eq(g_preview.dir, dir))
        ? &g_preview.mod : NULL;
    int migrated = 0;
    if (!loaded_module_prepare(&staged, fd, schema, prev, 1, &migrated, err, cap)) {
        return 0;
    }

    PluginProcs procs;
    MemoryZero(&procs, sizeof(procs));
    procs.setup     = (void (*)(App *, void *))os_lib_sym(staged.handle, "setup");
    procs.on_reload = (void (*)(App *, void *))os_lib_sym(staged.handle, "on_reload");
    procs.draw      = (void (*)(App *, void *))os_lib_sym(staged.handle, "draw");
    if (!procs.draw) {
        cstr_fmt(err, cap, "embedded applet '%s' does not export required symbol 'draw(App *, AppState *)'", dir);
        loaded_module_release(&staged);
        return 0;
    }

    if (!g_preview.arena_mem) {
        g_preview.arena_cap = 2u * 1024u * 1024u;
        g_preview.arena_mem = (u8 *)os_mem_alloc(g_preview.arena_cap);
        if (!g_preview.arena_mem) {
            cstr_fmt(err, cap, "failed to allocate 2 MiB frame arena for preview applet");
            loaded_module_release(&staged);
            return 0;
        }
    }

    LoadedModule old_mod = g_preview.mod;
    int was_active = g_preview.active;
    int same_dir = was_active && cstr_eq(g_preview.dir, dir);

    if (host) {
        g_preview.host_copy = *host;
        /* Isolate embedded applet from parent project/host-control/aux-plugin mutations. */
        g_preview.host_copy.project = NULL;
        g_preview.host_copy.control = NULL;
        g_preview.host_copy.recorder = NULL;
    } else {
        MemoryZero(&g_preview.host_copy, sizeof(g_preview.host_copy));
    }

    if (!g_preview.app_ready) {
        draw_stream_init(&g_preview.ds);
        fastc_init(&g_preview.app, &g_preview.ds, &g_preview.host_copy);
        g_preview.app_ready = 1;
    } else if (!same_dir || !is_reload) {
        fastc_reset_ui(&g_preview.app);
        undo_load(&g_preview.app, NULL, 0);
        g_preview.app.host = &g_preview.host_copy;
        g_preview.app.text.size = 14.0f;
        g_preview.app.window.event_driven = 0;
    }

    g_preview.active = 1;
    g_preview.generation = (same_dir && is_reload) ? (g_preview.generation + 1) : 1;
    s8_copy_z(s8_from_cstr(dir), g_preview.dir, sizeof(g_preview.dir));
    g_preview.mod = staged;
    g_preview.procs = procs;
    g_preview.bounds_ready = 0;
    preview_register_bounds(&g_preview);

    undo_bind(&g_preview.app, g_preview.mod.state, g_preview.mod.state_size);
    if (!same_dir || !is_reload) {
        if (g_preview.procs.setup) g_preview.procs.setup(&g_preview.app, g_preview.mod.state);
    } else if (g_preview.procs.on_reload) {
        g_preview.procs.on_reload(&g_preview.app, g_preview.mod.state);
    }

    if (was_active) loaded_module_release(&old_mod);
    if (out_gen) *out_gen = g_preview.generation;
    return 1;
}

void preview_applet_unload(void) {
    if (g_preview.active) {
        loaded_module_release(&g_preview.mod);
        g_preview.active = 0;
        g_preview.generation = 0;
        g_preview.dir[0] = '\0';
        MemoryZero(&g_preview.procs, sizeof(g_preview.procs));
    }
    if (g_preview.app_ready) {
        fastc_shutdown(&g_preview.app);
        draw_stream_free(&g_preview.ds);
        g_preview.app_ready = 0;
    }
    os_mem_free(g_preview.arena_mem);
    g_preview.arena_mem = NULL;
    g_preview.arena_cap = 0;
    g_preview.bounds_ready = 0;
    g_preview.focused = 0;
}

i32 preview_applet_is_focused(void) {
    return (g_preview.active && g_preview.focused) ? 1 : 0;
}

int preview_applet_find_address(uptr address, uptr *out_load_base) {
    if (g_preview.active && g_preview.mod.mod_lo < g_preview.mod.mod_hi &&
        address >= g_preview.mod.mod_lo && address < g_preview.mod.mod_hi) {
        if (out_load_base) *out_load_base = g_preview.mod.mod_load;
        return 1;
    }
    return 0;
}

static void preview_blit_custom_draw(App *parent_app, DrawRect bounds, void *data) {
    (void)data;
    if (!g_preview.active || !g_preview.app_ready) return;
    ui_blit_draw_stream(parent_app, bounds, &g_preview.ds);
}

i32 preview_applet_draw(void *parent_app_ptr, i32 x, i32 y, i32 w, i32 h, i32 focused, i32 hovered) {
    if (!parent_app_ptr || !g_preview.active || !g_preview.app_ready || !g_preview.procs.draw) return 0;
    if (w <= 4 || h <= 4) return 0;
    App *parent_app = (App *)parent_app_ptr;

    FrameInput sub_in = parent_app->input;
    sub_in.screen_w = w;
    sub_in.screen_h = h;
    sub_in.mouse_x = parent_app->input.mouse_x - (f32)x;
    sub_in.mouse_y = parent_app->input.mouse_y - (f32)y;
    if (!hovered && !mouse_button_is_held(&parent_app->input, MOUSE_BUTTON_LEFT)) {
        sub_in.mouse_x = -10000.0f;
        sub_in.mouse_y = -10000.0f;
        sub_in.mouse_held = 0;
        sub_in.mouse_went_down = 0;
        sub_in.mouse_went_up = 0;
        sub_in.wheel_x = 0.0f;
        sub_in.wheel_y = 0.0f;
    }
    g_preview.focused = focused ? 1 : 0;
    if (!focused) {
        MemoryZero(sub_in.keys_held, sizeof(sub_in.keys_held));
        MemoryZero(sub_in.keys_went_down, sizeof(sub_in.keys_went_down));
        MemoryZero(sub_in.keys_went_up, sizeof(sub_in.keys_went_up));
        MemoryZero(sub_in.keys_repeat, sizeof(sub_in.keys_repeat));
        sub_in.modifiers = 0;
        sub_in.text_len = 0;
        sub_in.nav_back = 0;
        sub_in.nav_forward = 0;
        sub_in.font_inc = 0;
        sub_in.font_dec = 0;
        sub_in.font_reset = 0;
    } else if (sub_in.modifiers & MODIFIER_CTRL) {
        /* Preserve parent tab/palette-escape shortcuts (Ctrl+W/T/Tab, Ctrl+Shift+P) while
         * letting Ctrl+P, Ctrl+F, Ctrl+O, Ctrl+Z, Ctrl+Y pass directly to the focused applet. */
        static const i32 reserved_ctrl[] = { 'w', 't', KEY_TAB };
        for (u32 ri = 0; ri < ArrayCount(reserved_ctrl); ++ri) {
            i32 k = reserved_ctrl[ri];
            u32 mask = ~(1u << (k & 31));
            sub_in.keys_held[k >> 5] &= mask;
            sub_in.keys_went_down[k >> 5] &= mask;
            sub_in.keys_went_up[k >> 5] &= mask;
            sub_in.keys_repeat[k >> 5] &= mask;
        }
        if (sub_in.modifiers & MODIFIER_SHIFT) {
            i32 k = 'p';
            u32 mask = ~(1u << (k & 31));
            sub_in.keys_held[k >> 5] &= mask;
            sub_in.keys_went_down[k >> 5] &= mask;
            sub_in.keys_went_up[k >> 5] &= mask;
            sub_in.keys_repeat[k >> 5] &= mask;
        }
    }

    if (!g_preview.bounds_ready) preview_register_bounds(&g_preview);
    g_preview.frame_arena = arena_from_buffer(g_preview.arena_mem, g_preview.arena_cap);
    draw_stream_reset(&g_preview.ds);
    undo_bind(&g_preview.app, g_preview.mod.state, g_preview.mod.state_size);
    fastc_begin(&g_preview.app, &sub_in, &g_preview.frame_arena);
    g_preview.procs.draw(&g_preview.app, g_preview.mod.state);
    FrameOutput sub_out = fastc_end(&g_preview.app);

    if (hovered || mouse_button_is_held(&parent_app->input, MOUSE_BUTTON_LEFT)) {
        ui_set_cursor(parent_app, sub_out.cursor_kind);
    }
    if (hovered && sub_out.tooltip_text && sub_out.tooltip_text[0]) {
        ui_forward_tooltip(parent_app, sub_out.tooltip_text);
    }

    UIWidget *surface = ui_column(parent_app, "preview_surface");
    surface->width = ui_fill();
    surface->height = ui_fill();
    ui_custom_draw(parent_app, surface, preview_blit_custom_draw, NULL, 0);
    return sub_out.want_continuous_redraw ? 1 : 0;
}
