#include "host_internal.h"
#include "os.h"
#include "plugins.h"
#include "modules.h"
#include "marshal.h"
#include "fastc.h"
#include "project_view.h"

typedef void (*AuxSetupFn)(void *state, const HostAPI *host);
typedef void (*AuxReloadFn)(void *state, const HostAPI *host);
typedef void (*AuxTickFn)(void *state, const HostAPI *host);
typedef void (*AuxCommandFn)(void *state, const HostAPI *host, const char *command);
typedef void (*AuxDrawPaneFn)(void *state, App *app, int x, int y, int w, int h, int hovered, int locked);
typedef i32  (*AuxQueryFn)(void *state, const HostAPI *host, const char *topic, void *dst, u64 cap, u64 *out_size);
typedef void (*AuxBoundRegFn)(void *p, uptr size);

typedef struct {
    int active;
    int slot;
    int generation;
    int bounds;
    unsigned capabilities;
    char name[64];
    char dir[512];
    void *handle;
    int module_fd;
    uptr mod_load;
    uptr mod_lo;
    uptr mod_hi;
    AuxBoundRegFn bound_reg;
    void *state;
    usize state_size;
    char *state_schema;
    AuxSetupFn setup_fn;
    AuxReloadFn reload_fn;
    AuxTickFn tick_fn;
    AuxCommandFn command_fn;
    AuxDrawPaneFn draw_pane_fn;
    AuxQueryFn query_fn;
    int outbox_head;
    int outbox_count;
    char outbox[FASTC_PLUGIN_OUTBOX_CAP][FASTC_PLUGIN_MSG_MAX];
} AuxPluginSlot;

static AuxPluginSlot aux_slots[FASTC_AUX_PLUGINS_MAX];
static const HostAPI *aux_active_host = NULL;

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

int plugins_parse_manifest(const char *app_dir, PluginManifestEntry *out_entries, int max_entries) {
    if (!app_dir || !*app_dir || !out_entries || max_entries <= 0) return 0;
    char manifest_path[1024];
    if (cstr_fmt(manifest_path, sizeof manifest_path, "%s/plugins.conf", app_dir) >= sizeof manifest_path)
        return 0;

    Scratch sc = scratch_begin(NULL, 0);
    enum { MANIFEST_CAP = 16384 };
    char *buffer = scratch_push_array(sc.arena, char, MANIFEST_CAP);
    usize used = 0;
    if (!os_file_read_prefix(manifest_path, buffer, MANIFEST_CAP - 1, &used, NULL)) {
        scratch_end(sc);
        return 0;
    }
    buffer[used] = '\0';

    int entry_count = 0;
    s8 rem = s8_from_parts((const u8 *)buffer, (isize)used);
    while (rem.len > 0 && entry_count < max_entries) {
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
                    if (cstr_eq(out_entries[index].name, name)) {
                        duplicate = 1;
                        break;
                    }
                }
                if (!duplicate) {
                    char joined[512];
                    char probe[640];
                    if (cstr_fmt(joined, sizeof joined, "%s/%s", app_dir, rel_dir) < sizeof joined &&
                        cstr_fmt(probe, sizeof probe, "%s/app.c", joined) < sizeof probe &&
                        os_file_readable(probe)) {
                        cstr_fmt(out_entries[entry_count].name, sizeof out_entries[entry_count].name, "%s", name);
                        cstr_fmt(out_entries[entry_count].dir, sizeof out_entries[entry_count].dir, "%s", joined);
                        entry_count++;
                    } else if (cstr_fmt(probe, sizeof probe, "%s/app.c", rel_dir) < sizeof probe &&
                               os_file_readable(probe)) {
                        cstr_fmt(out_entries[entry_count].name, sizeof out_entries[entry_count].name, "%s", name);
                        cstr_fmt(out_entries[entry_count].dir, sizeof out_entries[entry_count].dir, "%s", rel_dir);
                        entry_count++;
                    }
                }
            }
        }
    }
    scratch_end(sc);
    return entry_count;
}

static void release_aux_module(void *handle, int fd) {
    if (handle) os_lib_close(handle);
    if (fd >= 0) os_file_close_handle(fd);
}

static void register_aux_bounds(const AuxPluginSlot *slot, const HostAPI *host) {
    if (!slot || !slot->bound_reg) return;
    if (slot->state && slot->state_size > 0) slot->bound_reg(slot->state, slot->state_size);
    if (host) {
        slot->bound_reg((void *)host, sizeof(*host));
        if (host->project) {
            slot->bound_reg((void *)host->project, sizeof(*host->project));
            if (host->project->view) {
                slot->bound_reg((void *)host->project->view, sizeof(*host->project->view));
            }
        }
        if (host->recorder) {
            slot->bound_reg((void *)host->recorder, sizeof(*host->recorder));
            if (host->recorder->status) {
                slot->bound_reg((void *)host->recorder->status, sizeof(*host->recorder->status));
            }
        }
    }
}

static AuxPluginSlot *find_slot_by_name(const char *name) {
    if (!name || !*name) return NULL;
    for (int index = 0; index < FASTC_AUX_PLUGINS_MAX; ++index) {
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
    if (slot_id < 1 || slot_id > FASTC_AUX_PLUGINS_MAX || !name || !*name || !schema || !*schema) {
        cstr_fmt(err, cap, "invalid aux plugin slot or schema");
        if (fd >= 0) os_file_close_handle(fd);
        return 0;
    }
    AuxPluginSlot *slot = &aux_slots[slot_id - 1];
    aux_active_host = host;

    void *handle = module_open(fd, err, cap);
    if (!handle) {
        os_file_close_handle(fd);
        return 0;
    }
    const ModuleDescriptor *desc = (const ModuleDescriptor *)os_lib_sym(handle, "fastc_descriptor");
    if (!desc || desc->abi != FASTC_MODULE_ABI || desc->descriptor_size != sizeof(*desc) ||
        !desc->state_size || desc->bounds > 1) {
        cstr_fmt(err, cap, "invalid fastc_descriptor in aux plugin %s", name);
        release_aux_module(handle, fd);
        return 0;
    }
    AuxBoundRegFn bound_reg = desc->bounds ? (AuxBoundRegFn)os_lib_sym(handle, "__bound_new_region") : NULL;
    if (desc->bounds && !bound_reg) {
        cstr_fmt(err, cap, "aux plugin %s missing __bound_new_region", name);
        release_aux_module(handle, fd);
        return 0;
    }

    char *schema_copy = os_strdup(schema);
    MarshalHandleHeader *layout = schema_copy ? marshal_parser_from_c_code(schema_copy, 0, TRUE) : NULL;
    usize offset = 0, bytes = 0;
    if (layout) {
        marshal_struct_iterator(layout, &offset, NULL, NULL, &bytes, NULL, NULL, NULL);
        marshal_handle_free(layout);
    }
    if (bytes != desc->state_size) {
        cstr_fmt(err, cap, "aux plugin %s AppState mismatch: Marshal=%zu module=%u",
                 name, bytes, desc->state_size);
        os_mem_free(schema_copy);
        release_aux_module(handle, fd);
        return 0;
    }

    void *new_state = os_mem_calloc(1, bytes);
    if (!new_state) {
        cstr_fmt(err, cap, "aux plugin %s state allocation failed", name);
        os_mem_free(schema_copy);
        release_aux_module(handle, fd);
        return 0;
    }

    int migrated = 0;
    if (is_reload && slot->active && slot->state && slot->state_schema) {
        if (bytes == slot->state_size && cstr_eq(schema_copy, slot->state_schema)) {
            MemoryCopy(new_state, slot->state, bytes);
            migrated = 1;
        } else if (jit_migrate_state_marshal(slot->state_schema, slot->state,
                                             schema_copy, new_state, bytes, NULL)) {
            migrated = 1;
        } else {
            cstr_fmt(err, cap, "aux plugin %s AppState migration failed", name);
            os_mem_free(new_state);
            os_mem_free(schema_copy);
            release_aux_module(handle, fd);
            return 0;
        }
    }

    AuxSetupFn setup_fn     = (AuxSetupFn)os_lib_sym(handle, "plugin_setup");
    AuxReloadFn reload_fn   = (AuxReloadFn)os_lib_sym(handle, "plugin_on_reload");
    AuxTickFn tick_fn       = (AuxTickFn)os_lib_sym(handle, "plugin_tick");
    AuxCommandFn command_fn = (AuxCommandFn)os_lib_sym(handle, "plugin_command");
    AuxDrawPaneFn draw_fn   = (AuxDrawPaneFn)os_lib_sym(handle, "plugin_draw_pane");
    AuxQueryFn query_fn     = (AuxQueryFn)os_lib_sym(handle, "plugin_query");

    void *old_handle = slot->handle;
    int old_fd = slot->module_fd;
    void *old_state = slot->state;
    char *old_schema = slot->state_schema;
    int was_active = slot->active;

    slot->active = 1;
    slot->slot = slot_id;
    slot->generation = was_active ? (slot->generation + 1) : 1;
    slot->bounds = (int)desc->bounds;
    slot->capabilities = desc->capabilities |
                         (setup_fn ? MODULE_CAP_SETUP : 0u) |
                         (reload_fn ? MODULE_CAP_ON_RELOAD : 0u);
    cstr_fmt(slot->name, sizeof slot->name, "%s", name);
    cstr_fmt(slot->dir, sizeof slot->dir, "%s", dir ? dir : "");
    slot->handle = handle;
    slot->module_fd = fd;
    slot->bound_reg = bound_reg;
    slot->state = new_state;
    slot->state_size = bytes;
    slot->state_schema = schema_copy;
    slot->setup_fn = setup_fn;
    slot->reload_fn = reload_fn;
    slot->tick_fn = tick_fn;
    slot->command_fn = command_fn;
    slot->draw_pane_fn = draw_fn;
    slot->query_fn = query_fn;
    module_bounds(handle, &slot->mod_load, &slot->mod_lo, &slot->mod_hi);
    if (!was_active) {
        slot->outbox_head = 0;
        slot->outbox_count = 0;
    }

    register_aux_bounds(slot, host);
    if (!is_reload || !was_active) {
        if (slot->setup_fn) slot->setup_fn(slot->state, host);
    } else if (slot->reload_fn) {
        slot->reload_fn(slot->state, host);
    }

    if (was_active) {
        release_aux_module(old_handle, old_fd);
        os_mem_free(old_state);
        os_mem_free(old_schema);
    }
    if (out_gen) *out_gen = slot->generation;
    if (out_state_bytes) *out_state_bytes = bytes;
    if (out_migrated) *out_migrated = migrated;
    return 1;
}

int plugins_unload_slot(int slot_id) {
    if (slot_id < 1 || slot_id > FASTC_AUX_PLUGINS_MAX) return 0;
    AuxPluginSlot *slot = &aux_slots[slot_id - 1];
    if (!slot->active) return 0;
    release_aux_module(slot->handle, slot->module_fd);
    os_mem_free(slot->state);
    os_mem_free(slot->state_schema);
    MemoryZero(slot, sizeof *slot);
    slot->module_fd = -1;
    return 1;
}

void plugins_tick_all(const HostAPI *host) {
    aux_active_host = host;
    for (int index = 0; index < FASTC_AUX_PLUGINS_MAX; ++index) {
        AuxPluginSlot *slot = &aux_slots[index];
        if (!slot->active || !slot->tick_fn) continue;
        register_aux_bounds(slot, host);
        slot->tick_fn(slot->state, host);
    }
}

void plugins_shutdown_all(void) {
    for (int index = 0; index < FASTC_AUX_PLUGINS_MAX; ++index) {
        AuxPluginSlot *slot = &aux_slots[index];
        if (!slot->active) continue;
        release_aux_module(slot->handle, slot->module_fd);
        os_mem_free(slot->state);
        os_mem_free(slot->state_schema);
        MemoryZero(slot, sizeof *slot);
        slot->module_fd = -1;
    }
}

int plugins_find_module_address(uptr address, uptr *out_load_base) {
    for (int index = 0; index < FASTC_AUX_PLUGINS_MAX; ++index) {
        const AuxPluginSlot *slot = &aux_slots[index];
        if (slot->active && slot->mod_lo < slot->mod_hi &&
            address >= slot->mod_lo && address < slot->mod_hi) {
            if (out_load_base) *out_load_base = slot->mod_load;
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

    for (int index = 0; index < FASTC_AUX_PLUGINS_MAX; ++index) {
        const AuxPluginSlot *slot = &aux_slots[index];
        if (!slot->active || !slot->state || !slot->state_schema || !slot->name[0]) continue;

        MarshalHandleHeader *from = marshal_parser_from_c_code(slot->state_schema, 0, TRUE);
        MarshalHandleHeader *to = from ? marshal_parser_from_c_code(slot->state_schema, 0, FALSE) : NULL;
        void *cache = (from && to) ? marshal_transform_create(from, to, TRUE, FALSE) : NULL;
        int ok = cache && marshal_transform(cache, from, to, (u8 *)slot->state, NULL);
        if (ok) {
            usize need = marshal_handle_write_buffer_size(to);
            usize entry_bytes = sizeof(AuxPluginStateEntryHeader) + need;
            if (need == 0 || need > GMSG_MAX_PAYLOAD || entry_bytes > GMSG_MAX_PAYLOAD - used) {
                ok = 0;
            } else {
                if (used + entry_bytes > cap) {
                    usize next_cap = cap ? cap * 2 : 4096;
                    while (next_cap < used + entry_bytes) next_cap *= 2;
                    if (next_cap > GMSG_MAX_PAYLOAD) next_cap = used + entry_bytes;
                    u8 *nb = (u8 *)os_mem_realloc(buf, next_cap);
                    if (!nb) {
                        ok = 0;
                    } else {
                        buf = nb;
                        cap = next_cap;
                    }
                }
                if (ok) {
                    AuxPluginStateEntryHeader hdr;
                    MemoryZero(&hdr, sizeof(hdr));
                    s8_copy_z(s8_from_cstr(slot->name), hdr.name, sizeof(hdr.name));
                    hdr.data_len = (u32)need;
                    hdr.reserved = 0;
                    MemoryCopy(buf + used, &hdr, sizeof(hdr));
                    marshal_handle_write_buffer(to, buf + used + sizeof(hdr));
                    used += entry_bytes;
                    count++;
                }
            }
        }
        if (cache) marshal_transform_destroy(cache);
        if (from) marshal_handle_free(from);
        if (to) marshal_handle_free(to);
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
    for (int index = 0; index < FASTC_AUX_PLUGINS_MAX; ++index) {
        os_mem_free(staged->states[index]);
        staged->states[index] = NULL;
        staged->sizes[index] = 0;
    }
}

int plugins_stage_restore_states(const u8 *data, u32 data_len, u32 count,
                                 AuxPluginStagedRestore *out_staged) {
    if (!out_staged) return 0;
    MemoryZero(out_staged, sizeof(*out_staged));
    if (count == 0) return data_len == 0 ? 1 : 0;
    if (count > FASTC_AUX_PLUGINS_MAX || !data || data_len == 0) return 0;

    char seen_names[FASTC_AUX_PLUGINS_MAX][64];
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

        MarshalHandleHeader mh;
        if (!marshal_handle_create_static(&mh, (u8 *)blob, hdr.data_len, MARSHAL_VL_VERIFY)) {
            goto fail;
        }
        usize struct_off = 0, struct_bytes = 0;
        if (!marshal_struct_iterator(&mh, &struct_off, NULL, NULL, &struct_bytes, NULL, NULL, NULL) ||
            struct_bytes == 0) {
            goto fail;
        }

        AuxPluginSlot *slot = find_slot_by_name(hdr.name);
        if (slot && slot->state && slot->state_schema &&
            slot->slot >= 1 && slot->slot <= FASTC_AUX_PLUGINS_MAX) {
            int idx = slot->slot - 1;
            void *buf = os_mem_calloc(1, slot->state_size);
            if (!buf) goto fail;
            MarshalHandleHeader *to = marshal_parser_from_c_code(slot->state_schema, 0, TRUE);
            void *cache = to ? marshal_transform_create(&mh, to, FALSE, TRUE) : NULL;
            int ok = cache && marshal_transform(cache, &mh, to, NULL, (u8 *)buf);
            if (cache) marshal_transform_destroy(cache);
            if (to) marshal_handle_free(to);
            if (!ok) {
                os_mem_free(buf);
                goto fail;
            }
            out_staged->states[idx] = buf;
            out_staged->sizes[idx] = slot->state_size;
        }
    }

    if (off != (usize)data_len) goto fail;
    return 1;

fail:
    plugins_discard_restore_states(out_staged);
    return 0;
}

void plugins_commit_restore_states(AuxPluginStagedRestore *staged, const HostAPI *host) {
    if (!staged) return;
    for (int index = 0; index < FASTC_AUX_PLUGINS_MAX; ++index) {
        if (staged->states[index]) {
            AuxPluginSlot *slot = &aux_slots[index];
            if (slot->active && slot->state && slot->state_size == staged->sizes[index]) {
                MemoryCopy(slot->state, staged->states[index], staged->sizes[index]);
                register_aux_bounds(slot, host);
            }
            os_mem_free(staged->states[index]);
            staged->states[index] = NULL;
            staged->sizes[index] = 0;
        }
    }
}

static void append_cap_flag(StrBuf *sb, const char *flag) {
    if (sb->len > 0) sb_char(sb, ',');
    sb_cstr(sb, flag);
}

void plugins_format_list(StrBuf *out) {
    if (!out) return;
    int total = 1;
    for (int index = 0; index < FASTC_AUX_PLUGINS_MAX; ++index) {
        if (aux_slots[index].active) total++;
    }
    char caps_buf[64];
    StrBuf caps = sb_from_buf(caps_buf, sizeof caps_buf);
    if (g_rt.plugin_caps & MODULE_CAP_SETUP) append_cap_flag(&caps, "setup");
    if (g_rt.plugin_caps & MODULE_CAP_ON_RELOAD) append_cap_flag(&caps, "on_reload");
    if (g_rt.use_bounds || (g_rt.plugin_caps & MODULE_CAP_BOUNDS)) append_cap_flag(&caps, "bounds");
    sb_fmt(out, "OK plugins=%d\nPLUGIN slot=0 name=%s abi=%d gen=%d state_bytes=%llu bounds=%d caps=%s app=%s\n",
           total,
           g_rt.plugin_name[0] ? g_rt.plugin_name : "app",
           FASTC_MODULE_ABI, g_rt.active_gen,
           (u64)g_rt.app_state_sz, g_rt.use_bounds,
           caps.len > 0 ? sb_cstr_out(&caps) : "none", g_rt.app_dir);

    for (int index = 0; index < FASTC_AUX_PLUGINS_MAX; ++index) {
        const AuxPluginSlot *slot = &aux_slots[index];
        if (!slot->active) continue;
        char acaps_buf[96];
        StrBuf acaps = sb_from_buf(acaps_buf, sizeof acaps_buf);
        if (slot->setup_fn) append_cap_flag(&acaps, "setup");
        if (slot->reload_fn) append_cap_flag(&acaps, "on_reload");
        if (slot->tick_fn) append_cap_flag(&acaps, "tick");
        if (slot->command_fn) append_cap_flag(&acaps, "command");
        if (slot->draw_pane_fn) append_cap_flag(&acaps, "draw_pane");
        if (slot->query_fn) append_cap_flag(&acaps, "query");
        if (slot->bounds) append_cap_flag(&acaps, "bounds");
        sb_fmt(out, "PLUGIN slot=%d name=%s abi=%d gen=%d state_bytes=%zu bounds=%d caps=%s app=%s\n",
               slot->slot, slot->name, FASTC_MODULE_ABI, slot->generation,
               slot->state_size, slot->bounds,
               acaps.len > 0 ? sb_cstr_out(&acaps) : "none", slot->dir);
    }
    sb_cstr(out, "END\n");
}

i32 plugins_api_count(void) {
    i32 count = 1;
    for (int index = 0; index < FASTC_AUX_PLUGINS_MAX; ++index) {
        if (aux_slots[index].active) count++;
    }
    return count;
}

i32 plugins_api_state_copy(const char *name, void *dst, u64 cap, u64 *out_size) {
    if (out_size) *out_size = 0;
    const AuxPluginSlot *slot = find_slot_by_name(name);
    if (!slot || !slot->state) return 0;
    if (out_size) *out_size = (u64)slot->state_size;
    if (!dst || cap < (u64)slot->state_size) return 0;
    MemoryCopy(dst, slot->state, slot->state_size);
    return 1;
}

i32 plugins_api_send(const char *name, const char *command) {
    AuxPluginSlot *slot = find_slot_by_name(name);
    if (!slot || !slot->command_fn || !command) return 0;
    char bounded[FASTC_PLUGIN_MSG_MAX];
    cstr_fmt(bounded, sizeof bounded, "%s", command);
    register_aux_bounds(slot, aux_active_host);
    if (slot->bound_reg) slot->bound_reg(bounded, sizeof bounded);
    slot->command_fn(slot->state, aux_active_host, bounded);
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
    if (index < 0 || index >= FASTC_AUX_PLUGINS_MAX) return 0;
    const AuxPluginSlot *slot = &aux_slots[index];
    if (!slot->active) return 0;
    if (name_dst && name_cap > 0) {
        cstr_fmt(name_dst, (usize)name_cap, "%s", slot->name);
    }
    if (out_has_draw) *out_has_draw = slot->draw_pane_fn != NULL;
    return 1;
}

i32 plugins_api_draw_pane(const char *name, void *app_ptr, i32 x, i32 y, i32 w, i32 h, i32 hovered, i32 locked) {
    AuxPluginSlot *slot = find_slot_by_name(name);
    if (!slot || !slot->draw_pane_fn || !app_ptr) return 0;
    App *app = (App *)app_ptr;
    register_aux_bounds(slot, aux_active_host);
    if (slot->bound_reg) slot->bound_reg(app, sizeof(*app));
    slot->draw_pane_fn(slot->state, app, x, y, w, h, hovered, locked);
    return 1;
}

i32 plugins_api_query(const char *name, const char *topic, void *dst, u64 cap, u64 *out_size) {
    if (out_size) *out_size = 0;
    AuxPluginSlot *slot = find_slot_by_name(name);
    if (!slot || !slot->query_fn || !topic) return 0;
    char bounded_topic[64];
    cstr_fmt(bounded_topic, sizeof bounded_topic, "%s", topic);
    register_aux_bounds(slot, aux_active_host);
    if (slot->bound_reg) {
        slot->bound_reg(bounded_topic, sizeof bounded_topic);
        if (dst && cap > 0) slot->bound_reg(dst, (uptr)cap);
        if (out_size) slot->bound_reg(out_size, sizeof(*out_size));
    }
    return slot->query_fn(slot->state, aux_active_host, bounded_topic, dst, cap, out_size);
}
