/* Probes observe state and input after each step. Const is a contract,
 * not a sandbox. Split Guests load modules; only no-split uses local TCC. */
#include "host_internal.h"
#include <dlfcn.h>

ProbeSlot g_probes[PROBE_SLOTS];

typedef b32 (*ProbeEntryFn)(const void *st, Arena *arena, DrawStream *ds, const HostAPI *host,
                            PluginProcs *procs, const FrameInput *in, InputPrev prev, StrBuf *out);

#ifdef USE_LIBTCC_JIT
#include "modules.h"

static struct {
    void *handle;
    int fd;
} probe_modules[PROBE_SLOTS];

static char *probe_source(const char *code) {
    usize cap = strlen(code) + 1024;
    char *src = (char *)malloc(cap);
    if (!src) { return NULL; }
    snprintf(src, cap,
             "#include \"fastc.h\"\n"
             "#include \"app_state.h\"\n"
             "b32 probe_entry(const AppState *st, Arena *arena, DrawStream *ds, const HostAPI *host, "
             "PluginProcs *procs, const FrameInput *in, InputPrev prev, StrBuf *out) {\n"
             "  (void)arena; (void)ds; (void)host; (void)procs;\n"
             "%s\n"
             "}\n", code);

    return src;
}

int module_compile_probe(const char *code, char *err, usize cap) {
    if (g_rt.is_guest || !code || !*code) {
        snprintf(err, cap, "ERR %s", g_rt.is_guest ? "guest_compile_disabled" : "probe_code_empty");
        return -1;
    }
    char *src = probe_source(code);
    if (!src) {
        snprintf(err, cap, "ERR probe_oom");
        return -1;
    }
    int fd = module_compile(g_rt.app_dir, src, g_rt.use_bounds, err, cap);
    free(src);
    return fd;
}

int probe_install_module(int slot, int max_hits, int fd, char *err, usize cap) {
    void *handle = NULL;
#ifndef USE_LIBTCC_JIT
    (void)max_hits;
#endif
    if (slot < 0 || slot >= PROBE_SLOTS) {
        snprintf(err, cap, "ERR bad_probe_slot slot=%d valid=0..%d", slot, PROBE_SLOTS - 1);
        goto fail;
    }
    handle = module_open(fd, err, cap);
    if (!handle) goto fail;
    const ModuleDescriptor *desc = dlsym(handle, "fastc_descriptor");
    if (!desc || desc->abi != FASTC_MODULE_ABI || desc->descriptor_size != sizeof(*desc) ||
        desc->state_size != g_rt.app_state_sz ||
        desc->app_size != sizeof(App) || desc->bounds != (unsigned)!!g_rt.use_bounds) {
        snprintf(err, cap, "ERR probe_descriptor_mismatch slot=%d", slot);
        goto fail;
    }
    void *entry = dlsym(handle, "probe_entry");
    if (!entry) {
        snprintf(err, cap, "ERR probe_no_entry slot=%d", slot);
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
    if (handle) dlclose(handle);
    if (fd >= 0) close(fd);
    return 0;
}
#endif

int probe_set(int slot, const char *code, int max_hits, char *err, usize ecap) {
#ifndef USE_LIBTCC_JIT
    (void)max_hits;
#endif
    if (slot < 0 || slot >= PROBE_SLOTS) {
        snprintf(err, ecap, "ERR bad_probe_slot slot=%d valid=0..%d", slot, PROBE_SLOTS - 1);
        return 0;
    }
    if (g_rt.is_guest) {
        snprintf(err, ecap, "ERR guest_compile_disabled");
        return 0;
    }
    if (!code || !code[0]) {
        snprintf(err, ecap, "ERR probe_code_empty");
        return 0;
    }
    probe_clear(slot);

#ifdef USE_LIBTCC_JIT
    TCCState *s = tcc_new();
    if (!s) {
        snprintf(err, ecap, "ERR probe_tcc_new_failed");
        return 0;
    }
    /* Reuse eval error capture: jit_host's tcc_err_cb is static; probe
       compile errors surface via tcc_set_error_func default (stderr) plus
       our own capture below through a local callback is not available, so
       rely on return codes + last-error globals from jit_compile path. */
    tcc_set_options(s, g_rt.use_bounds ? "-b -bt 8" : "-g -bt 8");
    tcc_set_output_type(s, TCC_OUTPUT_MEMORY);
    tcc_add_include_path(s, "third_party/unravel");
    tcc_add_include_path(s, "third_party/stb");
    tcc_add_include_path(s, "include");
    tcc_add_include_path(s, g_rt.app_dir);
    tcc_set_lib_path(s, "/home/munashe/.local/lib/tcc");
    {
        extern void bind_probe_host_symbols(TCCState *s);
        bind_probe_host_symbols(s);
    }

    char *src = probe_source(code);
    if (!src) {
        tcc_delete(s);
        snprintf(err, ecap, "ERR probe_oom");
        return 0;
    }
    if (tcc_compile_string(s, src) == -1 || tcc_relocate(s) < 0) {
        snprintf(err, ecap, "ERR probe_compile_failed slot=%d (see log for tcc diagnostics)", slot);
        fprintf(stderr, "PROBE_COMPILE_FAIL slot=%d code=%s\n", slot, code);
        free(src);
        tcc_delete(s);
        return 0;
    }
    free(src);
    void *entry = (void *)tcc_get_symbol(s, "probe_entry");
    if (!entry) {
        snprintf(err, ecap, "ERR probe_no_entry slot=%d", slot);
        tcc_delete(s);
        return 0;
    }

    ProbeSlot *ps = &g_probes[slot];
    memset(ps, 0, sizeof(*ps));
    ps->active = 1;
    ps->slot = slot;
    ps->max_hits = max_hits;
    snprintf(ps->src, sizeof(ps->src), "%s", code);
    ps->tcc_state = s;
    ps->entry = entry;
    return 1;
#else
    (void)code;
    snprintf(err, ecap, "ERR probes_require_jit");
    return 0;
#endif
}

int probe_clear(int slot) {
    if (slot < 0 || slot >= PROBE_SLOTS) return 0;
    ProbeSlot *ps = &g_probes[slot];
#ifdef USE_LIBTCC_JIT
    if (probe_modules[slot].handle) {
        dlclose(probe_modules[slot].handle);
        close(probe_modules[slot].fd);
        probe_modules[slot].handle = NULL;
    }
    if (ps->tcc_state) tcc_delete((TCCState *)ps->tcc_state);
#endif
    memset(ps, 0, sizeof(*ps));
    return 1;
}

void probes_shutdown_all(void) {
    for (int i = 0; i < PROBE_SLOTS; i++) probe_clear(i);
}

void probe_fire_all(const FrameInput *in, InputPrev prev, u64 frame_no) {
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

        /* Bounds regions for this probe (mirrors eval seam). */
#ifdef USE_LIBTCC_JIT
        {
            typedef void (*RegFn)(void *, usize);
            RegFn reg = probe_modules[i].handle
                ? (RegFn)dlsym(probe_modules[i].handle, "__bound_new_region")
                : (RegFn)tcc_get_symbol((TCCState *)ps->tcc_state, "__bound_new_region");
            if (reg && g_rt.use_bounds) {
                reg(g_rt.app_state, (usize)g_rt.app_state_sz);
                reg(&g_rt.draw_stream, sizeof(DrawStream));
                reg((void *)&g_rt.host_api, sizeof(HostAPI));
                reg(&g_rt.frame_arena, sizeof(Arena));
                reg(&g_rt.procs, sizeof(PluginProcs));
                reg((void *)in, sizeof(FrameInput));
                if (prev) reg((void *)prev, sizeof(FrameInput));
                reg(&out_sb, sizeof(StrBuf));
                reg(out_mem, sizeof(out_mem));
            }
        }
#endif
        b32 hit = 0;
        /* Guest mode: traps exit via crash callback (fatal by design). */
        hit = fn(g_rt.app_state, &g_rt.frame_arena, &g_rt.draw_stream, &g_rt.host_api,
                 &g_rt.procs, in, prev, &out_sb);
        if (hit) {
            ps->hits++;
            ps->last_frame = frame_no;
            memset(ps->last_hit, 0, sizeof(ps->last_hit));
            if (out_sb.len > 0) {
                usize n = out_sb.len < sizeof(ps->last_hit) - 1 ? out_sb.len : sizeof(ps->last_hit) - 1;
                memcpy(ps->last_hit, out_mem, n);
                ps->last_hit[n] = '\0';
            }
            char line[4608];
            snprintf(line, sizeof(line), "PROBE_HIT slot=%d frame=%llu hits=%d msg=%s",
                     i, (u64)frame_no, ps->hits, ps->last_hit);
            platform_emit_status(line);
            if (ps->max_hits > 0 && ps->hits >= ps->max_hits) ps->active = 0;
        }
    }
}
