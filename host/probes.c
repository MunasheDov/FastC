/*
 * probes.c - Read-only observer code upload ("debugger traps").
 *
 * A probe is a small C function uploaded by the agent:
 *   B32 probe_entry(AppState *st, Arena *arena, mu_Context *ctx,
 *                   const HostAPI *host, FrameInput *in, InputPrev prev,
 *                   StrBuf *out)
 * compiled once via libtcc -b (same seam as eval), fired after every
 * app_step. Returning nonzero records a hit: `out` text + frame number
 * are kept per slot and echoed to the status log. max_hits>0 auto-disables
 * the slot at the budget.
 *
 * READ-ONLY is a contract, not a sandbox: st/in are mutable pointers (as
 * with eval). The discipline is: probes observe (prev/cur deltas, state
 * pretty-print helpers) and report; they must not mutate AppState. Mutating
 * probes are possible but undefined behaviour for the workflow — the
 * deterministic replay story depends on probes being pure observers.
 */

#include "host_internal.h"
#include <dlfcn.h>

ProbeSlot g_probes[PROBE_SLOTS];

typedef B32 (*ProbeEntryFn)(void *st, Arena *arena, mu_Context *ctx, const HostAPI *host,
                            PluginProcs *procs, FrameInput *in, InputPrev prev, StrBuf *out);

/* bind_probe_mu_symbols is defined in jit_host.c (JIT builds only). */

int probe_set(int slot, const char *code, int max_hits, char *err, size_t ecap) {
    if (slot < 0 || slot >= PROBE_SLOTS) {
        snprintf(err, ecap, "ERR bad_probe_slot slot=%d valid=0..%d", slot, PROBE_SLOTS - 1);
        return 0;
    }
    if (!code || !code[0]) {
        snprintf(err, ecap, "ERR probe_code_empty");
        return 0;
    }
    probe_clear(slot);

#ifdef USE_LIBTCC_JIT
    TCCState *s = tcc_new();
    if (!s) { snprintf(err, ecap, "ERR probe_tcc_new_failed"); return 0; }
    /* Reuse eval error capture: jit_host's tcc_err_cb is static; probe
       compile errors surface via tcc_set_error_func default (stderr) plus
       our own capture below through a local callback is not available, so
       rely on return codes + last-error globals from jit_compile path. */
    tcc_set_options(s, g_rt.use_bounds ? "-b -bt 8" : "-g -bt 8");
    tcc_set_output_type(s, TCC_OUTPUT_MEMORY);
    tcc_add_include_path(s, "third_party/unravel");
    tcc_add_include_path(s, "third_party/microui");
    tcc_add_include_path(s, "third_party/stb");
    tcc_add_include_path(s, "include");
    tcc_add_include_path(s, g_rt.app_dir);
    tcc_set_lib_path(s, "/home/munashe/.local/lib/tcc");
    {
        extern void bind_probe_mu_symbols(TCCState *s);
        bind_probe_mu_symbols(s);
    }

    size_t cap = strlen(code) + 1024;
    char *src = (char *)malloc(cap);
    if (!src) { tcc_delete(s); snprintf(err, ecap, "ERR probe_oom"); return 0; }
    snprintf(src, cap,
             "#include \"plugin_api.h\"\n"
             "#include \"app_state.h\"\n"
             "B32 probe_entry(AppState *st, Arena *arena, mu_Context *ctx, const HostAPI *host, "
             "PluginProcs *procs, FrameInput *in, InputPrev prev, StrBuf *out) {\n"
             "  (void)arena; (void)ctx; (void)host; (void)procs;\n"
             "%s\n"
             "}\n", code);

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
    if (ps->tcc_state) {
#ifdef USE_LIBTCC_JIT
        tcc_delete((TCCState *)ps->tcc_state);
#endif
    }
    memset(ps, 0, sizeof(*ps));
    return 1;
}

void probes_shutdown_all(void) {
    for (int i = 0; i < PROBE_SLOTS; i++) probe_clear(i);
}

void probe_fire_all(const FrameInput *in, InputPrev prev, U64 frame_no) {
    FrameInput *min = (FrameInput *)in; /* probes receive mutable view (contract: read-only) */
    for (int i = 0; i < PROBE_SLOTS; i++) {
        ProbeSlot *ps = &g_probes[i];
        if (!ps->active || !ps->entry) continue;
        if (ps->max_hits > 0 && ps->hits >= ps->max_hits) { ps->active = 0; continue; }

        char out_mem[PROBE_OUT_MAX];
        StrBuf out_sb = sb_from_buf(out_mem, sizeof(out_mem));
        ProbeEntryFn fn = (ProbeEntryFn)ps->entry;

        /* Bounds regions for this probe's TCCState (mirrors eval seam). */
#ifdef USE_LIBTCC_JIT
        {
            typedef void (*RegFn)(void *, size_t);
            RegFn reg = (RegFn)tcc_get_symbol((TCCState *)ps->tcc_state, "__bound_new_region");
            if (reg && g_rt.use_bounds) {
                reg(g_rt.app_state, (size_t)g_rt.app_state_sz);
                reg(&g_rt.mu_ctx, sizeof(mu_Context));
                reg((void *)&g_rt.host_api, sizeof(HostAPI));
                reg(&g_rt.frame_arena, sizeof(Arena));
                reg(&g_rt.procs, sizeof(PluginProcs));
                reg(min, sizeof(FrameInput));
                if (prev) reg((void *)prev, sizeof(FrameInput));
                reg(&out_sb, sizeof(StrBuf));
                reg(out_mem, sizeof(out_mem));
            }
        }
#endif
        B32 hit = 0;
        /* Guest mode: traps exit via crash callback (fatal by design). */
        hit = fn(g_rt.app_state, &g_rt.frame_arena, &g_rt.mu_ctx, &g_rt.host_api,
                 &g_rt.procs, min, prev, &out_sb);
        if (hit) {
            ps->hits++;
            ps->last_frame = frame_no;
            memset(ps->last_hit, 0, sizeof(ps->last_hit));
            if (out_sb.len > 0) {
                size_t n = out_sb.len < sizeof(ps->last_hit) - 1 ? out_sb.len : sizeof(ps->last_hit) - 1;
                memcpy(ps->last_hit, out_mem, n);
                ps->last_hit[n] = '\0';
            }
            char line[4608];
            snprintf(line, sizeof(line), "PROBE_HIT slot=%d frame=%llu hits=%d msg=%s",
                     i, (unsigned long long)frame_no, ps->hits, ps->last_hit);
            platform_emit_status(line);
            if (ps->max_hits > 0 && ps->hits >= ps->max_hits) ps->active = 0;
        }
    }
}
