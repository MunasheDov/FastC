/* Probes observe state and input after each step. Const is a contract,
 * not a sandbox. Host compiles sealed modules; Guest loads and fires them. */
#include "host_internal.h"
#include "os.h"

ProbeSlot g_probes[PROBE_SLOTS];

typedef b32 (*ProbeEntryFn)(const void *st, Arena *arena, DrawStream *ds, const HostAPI *host,
                            PluginProcs *procs, const FrameInput *in, StrBuf *out);

#ifdef USE_LIBTCC_JIT
#include "modules.h"

static struct {
    void *handle;
    int fd;
} probe_modules[PROBE_SLOTS];

static char *probe_source(ScratchArena *arena, const char *code) {
    usize cap = cstr_len(code) + 1024;
    char *src = scratch_push_array(arena, char, cap);
    if (!src) { return NULL; }
    cstr_fmt(src, cap,
             "#include \"fastc.h\"\n"
             "#include \"app_state.h\"\n"
             "b32 probe_entry(const AppState *st, Arena *arena, DrawStream *ds, const HostAPI *host, "
             "PluginProcs *procs, const FrameInput *in, StrBuf *out) {\n"
             "  (void)arena; (void)ds; (void)host; (void)procs;\n"
             "%s\n"
             "}\n", code);

    return src;
}

int module_compile_probe(const char *code, char *err, usize cap) {
    if (g_rt.is_guest || !code || !*code) {
        cstr_fmt(err, cap, "ERR %s", g_rt.is_guest ? "guest_compile_disabled" : "probe_code_empty");
        return -1;
    }
    Scratch sc = scratch_begin(NULL, 0);
    char *src = probe_source(sc.arena, code);
    if (!src) {
        scratch_end(sc);
        cstr_fmt(err, cap, "ERR probe_oom");
        return -1;
    }
    int fd = module_compile(g_rt.app_dir, src, g_rt.use_bounds, err, cap);
    scratch_end(sc);
    return fd;
}

int probe_install_module(int slot, int max_hits, int fd, char *err, usize cap) {
    void *handle = NULL;
    if (slot < 0 || slot >= PROBE_SLOTS) {
        cstr_fmt(err, cap, "ERR bad_probe_slot slot=%d valid=0..%d", slot, PROBE_SLOTS - 1);
        goto fail;
    }
    handle = module_open(fd, err, cap);
    if (!handle) goto fail;
    const ModuleDescriptor *desc = (const ModuleDescriptor *)os_lib_sym(handle, "fastc_descriptor");
    if (!desc || desc->abi != FASTC_MODULE_ABI || desc->descriptor_size != sizeof(*desc) ||
        desc->state_size != g_rt.guest.app_state_sz ||
        desc->app_size != sizeof(App) || desc->bounds != (unsigned)!!g_rt.use_bounds) {
        cstr_fmt(err, cap, "ERR probe_descriptor_mismatch slot=%d", slot);
        goto fail;
    }
    void *entry = os_lib_sym(handle, "probe_entry");
    if (!entry) {
        cstr_fmt(err, cap, "ERR probe_no_entry slot=%d", slot);
        goto fail;
    }
    probe_clear(slot);
    probe_modules[slot].handle = handle;
    probe_modules[slot].fd = fd;
    ProbeSlot *ps = &g_probes[slot];
    ps->slot = slot;
    ps->max_hits = max_hits;
    ps->entry = entry;
    ps->active = 1;
    return 1;
fail:
    if (handle) os_lib_close(handle);
    if (fd >= 0) os_file_close_handle(fd);
    return 0;
}
#endif

int probe_clear(int slot) {
    if (slot < 0 || slot >= PROBE_SLOTS) return 0;
    ProbeSlot *ps = &g_probes[slot];
#ifdef USE_LIBTCC_JIT
    if (probe_modules[slot].handle) {
        os_lib_close(probe_modules[slot].handle);
        os_file_close_handle(probe_modules[slot].fd);
        probe_modules[slot].handle = NULL;
    }
#endif
    MemoryZero(ps, sizeof(*ps));
    return 1;
}

void probes_shutdown_all(void) {
    for (int i = 0; i < PROBE_SLOTS; i++) probe_clear(i);
}

void probe_fire_all(const FrameInput *in, u64 frame_no) {
    for (int i = 0; i < PROBE_SLOTS; i++) {
        ProbeSlot *ps = &g_probes[i];
        if (!ps->active || !ps->entry) continue;
        if (ps->max_hits > 0 && ps->hits >= ps->max_hits) {
            ps->active = 0;
            continue;
        }

        char out_mem[PROBE_OUT_MAX];
        StrBuf out_sb = sb_from_buf(out_mem, sizeof(out_mem));
        ProbeEntryFn fn = (ProbeEntryFn)ps->entry;

#ifdef USE_LIBTCC_JIT
        if (probe_modules[i].handle && g_rt.use_bounds) {
            typedef void (*RegFn)(void *, usize);
            RegFn reg = (RegFn)os_lib_sym(probe_modules[i].handle, "__bound_new_region");
            if (reg) {
                reg(g_rt.guest.app_state, (usize)g_rt.guest.app_state_sz);
                reg(&g_rt.draw_stream, sizeof(DrawStream));
                reg((void *)&g_rt.host_api, sizeof(HostAPI));
                reg(&g_rt.guest.frame_arena, sizeof(Arena));
                reg(&g_rt.guest.procs, sizeof(PluginProcs));
                reg((void *)in, sizeof(FrameInput));
                reg(&out_sb, sizeof(StrBuf));
                reg(out_mem, sizeof(out_mem));
            }
        }
#endif
        b32 hit = fn(g_rt.guest.app_state, &g_rt.guest.frame_arena, &g_rt.draw_stream, &g_rt.host_api,
                     &g_rt.guest.procs, in, &out_sb);
        if (hit) {
            ps->hits++;
            ps->last_frame = frame_no;
            MemoryZero(ps->last_hit, sizeof(ps->last_hit));
            if (out_sb.len > 0) {
                usize n = out_sb.len < sizeof(ps->last_hit) - 1 ? out_sb.len : sizeof(ps->last_hit) - 1;
                MemoryCopy(ps->last_hit, out_mem, n);
                ps->last_hit[n] = '\0';
            }
            Scratch sc = scratch_begin(NULL, 0);
            char *line = scratch_push_array(sc.arena, char, 4608);
            cstr_fmt(line, 4608, "PROBE_HIT slot=%d frame=%llu hits=%d msg=%s",
                     i, (u64)frame_no, ps->hits, ps->last_hit);
            platform_emit_status(line);
            scratch_end(sc);
            if (ps->max_hits > 0 && ps->hits >= ps->max_hits) ps->active = 0;
        }
    }
}
