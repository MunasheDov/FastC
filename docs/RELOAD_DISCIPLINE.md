LIVE-C PLATFORM — HOT-RELOAD DISCIPLINE / AGENT GOTCHAS
========================================================
Notes from tracing host/jit_host.c + ctl_server.c against
apps/tetris (branch app/tetris) and apps/demo (current tree).
Companion to AGENTS.txt and BENCHMARKS.txt.

1. HOW RELOAD ACTUALLY WORKS
----------------------------
jit_reload_app() (host/jit_host.c):
  - jit_compile_app() builds a FRESH TCCState (tcc_new -> tcc_add_file ->
    tcc_relocate). Two TCCStates are kept resident: active gen + prev gen
    (rollback slot). Older slots are tcc_delete()'d.
  - If app_state.h changed (mtime) or sizeof(AppState) differs, the
    known-good state is snapshotted, then Marshal-migrated
    (jit_migrate_state_marshal): both `typedef struct` schemas are parsed,
    the new buffer is memset to 0, matching fields are transformed across.
    New fields start at 0. If ONLY app.c changed, the old state buffer is
    reused in place — no copy, no migration.
  - Bounds (-b) are re-registered for the new gen: app_state, mu_ctx,
    host_api, frame arena, extension vtables.
  - procs.reloaded(state, &mu_ctx, &host_api) is called under tcc_setjmp.
    app_init() runs exactly ONCE, at process start (host/main.c).

So mutable state must live in AppState, and app_reloaded() is where all
rebinding happens:

    void app_reloaded(void *raw, mu_Context *ctx, const HostAPI *host) {
        AppState *st = (AppState *)raw;
        g_host = host;                        /* new gen's global */
        mu_init(ctx);                         /* zero microui state */
        ctx->text_width  = tetris_text_w;     /* re-point callbacks */
        ctx->text_height = tetris_text_h;
        if (st->font_px <= 0.0f) st->font_px = 16.0f;  /* migration fixup */
    }

2. THE FOUR FAILURE MODES (what the agent sees)
-----------------------------------------------
A. Forgot to rebind g_host in app_reloaded()
   New gen's g_host == NULL. tetris_text_w guards (!g_host -> return 0),
   so all text measures width 0: layout collapses, `dump layout` shows
   zero-width rects, screenshot looks broken. Nothing crashes;
   `ctl reload` still replies OK ... state_migrated=1. Soft/confusing;
   diagnose with dump layout / dump state.

B. Forgot mu_init / callback rebind in app_reloaded()
   mu_Context is host-owned and persists across reloads, but its
   text_width/text_height function pointers still point into the OLD
   (freed) TCCState. First post-reload frame calls into dead code ->
   libtcc -b trap, caught by tcc_setjmp in app_reloaded/jit_safe_step.
   Host emits to UDP reply + log + in-window overlay:
     ERR runtime_crash gen=N rolled_back_to=M loc=file:line msg=...
   with source snippet and #0..#15 backtrace, restores prev procs +
   prev state backup, re-calls the OLD gen's reloaded(), and keeps
   running. It also saves the crashing frame (state + input) as a
   repro: after the fix, the next successful reload replays it against
   the new code and reports repro_fixed=1 before declaring OK.

C. Mutable state kept in globals instead of AppState  <-- most insidious
   No crash. The new gen's globals start at their initializers, so the
   value silently resets on every reload while `ctl reload` reports
   OK state_migrated=1. Only a `dump state` sanity check reveals it.
   (Previous gen's globals remain addressable for ~2 reloads until its
   TCCState slot is evicted, making some variants nondeterministic.)

D. Pointer / string / nested field inside AppState
   Small edits (same size) skip migration entirely — buffer reused,
   looks fine. Size-changing edits either:
     - migrate: raw pointer bytes are copied; the old buffer is freed,
       so the pointer dangles. Crash on next use -> caught as in (B), or
     - fail to migrate: jit_migrate_state_marshal returns 0 and the host
       SILENTLY keeps the old buffer, then calls the NEW reloaded() on
       it. state_migrated=0 is the only signal. New code reads fields
       at new offsets -> garbage -> usually a -b bounds trap -> rollback.
   Marshal's parser handles flat Dependable-C fields; comments must be
   style-agnostic (host strips /* */ and // before parsing).

3. COVERAGE GAP
---------------
Fault catching covers libtcc -b bounds traps (tcc_setjmp + backtrace
callback) and frame-arena dangling pointers (mprotect PROT_NONE on the
inactive 4 MB arena). There is NO SIGSEGV handler in host/ (only
SIGINT/SIGTERM). A wild dereference that is not -b-instrumented — e.g.
through a cached raw pointer held in a global, or in host-compiled
extension code — can still take the whole host down. "Reload never
wedges the host" holds for instrumented accesses only.

4. AGENT WORKFLOW COSTS (BENCHMARKS.txt, Workflow C: UDP platform)
------------------------------------------------------------------
  Edit -> bin/fastc ctl reload -> OK           : ~11.8 ms median (7.5 best)
  Trap -> crash -> fix -> REPRO_FIXED  : ~52.0 ms median (43.2 best)
  dump state (live Marshal print)      : ~0.15 ms
  dump layout text|rects               : ~0.07 ms
  eval '<C>' (bounds-checked, live)    : ~1.4 ms
  8-frame headless layout audit (eval) : ~17.3 ms
  (Underlying: libtcc JIT ~4.3-4.8 ms, Marshal migrate ~0.11 ms,
   reload RPC sync ~3 ms; 100 ms file-watch path: edit->COMPILE_OK
   ~50 ms, trap->fix ~165 ms.)

TAKEAWAY
--------
Crash bugs cost ~50 ms and arrive with file:line + snippet + backtrace,
then auto-verify via repro replay. The expensive mistakes are the
silent ones: globals-as-state (C) and failed migration with
state_migrated=0 (D). Rule of thumb for an agent: after any reload
that touches app_state.h, check state_migrated=1 in the reply, then
`dump state` once before trusting the frame. That ~12 ms loop is
~100-400x faster than the Odin baseline (app DLL ~1.27 s, full
binary ~5.2 s) — the reload rules are the price of admission.
