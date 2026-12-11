LIVE-C PLATFORM — REMEDIES FOR THE FOUR HOT-RELOAD FAILURE MODES
=================================================================
Companion to RELOAD_DISCIPLINE.txt. Each mode: what actually happens in
this codebase, why the literature predicts it, and remedies ordered
cheap->structural. Literature is cited inline; verdicts are per-mode.

Failure modes recap (from code trace):
  A. g_host not rebound in app_reloaded() -> NULL, text measures 0 wide.
  B. mu_init/callbacks not rebound     -> call into freed TCCState.
  C. Mutable state in globals         -> silent reset every reload.
  D. Pointer/string/nested in AppState -> dangling or silent non-migration.

-----------------------------------------------------------------------
MODE A — HOST HANDLE NOT REBOUND (g_host == NULL)
-----------------------------------------------------------------------
What: `global const HostAPI *g_host` cached in app_init; new gen starts
at NULL. Apps guard (!g_host -> 0) so reload reports OK and UI breaks
silently. Sites: apps/demo/app.c:9-15,24,36; tetris app.c:31,91-93,631,644.

Why: This is the classic "stale capability/closure" problem. In
state-transfer terms (see below) the host API is part of the *code*
side, not the data side; caching it in a code-side global that is
recreated per generation is a category error. Keyton & Stirewalt treat
such cross-generation references as the central hazard of dynamic
update.

Remedies:
  A1 (preferred, trivial): Stop caching. Pass host explicitly.
     app_step already receives only (state, arena, ctx, in, prev) — extend
     PluginProcs.step to take `const HostAPI *host`, or stash host once
     in AppState-adjacent host-owned slot. Removes the global entirely.
     Pattern: Lua/Unity-style "host services injected per frame" and
     Erlang's process dictionary avoidance — services are looked up,
     never cached across code swaps.
  A2: If caching must stay, make NULL loud. Replace the `if (!g_host)
     return 0` guard in text callbacks with a bounds trap or a
     `host_missing` flag surfaced in the ctl reply (`OK ... host_bound=0`).
     Rationale: Smalltalk/Objective-C hot-reload tooling (e.g. Injection
     for Xcode) fails loudly on stale bindings because silent NULL
     propagates as plausible-but-wrong layout. Cheap: one branch in
     jit_reload_app after calling reloaded().
  A3: Host-side assert in jit_reload_app: after reloaded(), verify the
     new gen published its host (e.g. require a `host_api()` getter symbol).
     Turns a per-app bug into a reload-time ERR with file:line.

Verdict: A1. The global is an artifact of convenience; per-frame
injection is free (host already passes mu_ctx every frame).

-----------------------------------------------------------------------
MODE B — REGISTERED CALLBACKS INTO FREED CODE (mu_ctx text_width/height)
-----------------------------------------------------------------------
What: mu_Context persists in PlatformRuntime, but text_width/text_height
point into the previous TCCState. Skipping mu_init+rebind = jump into
freed memory on first frame. Caught only because libtcc -b traps or
tcc_setjmp intercepts in reloaded()/jit_safe_step; without -b, hard crash.

Why: This is Hicks & Nettles' "dynamic update" problem exactly: code
pointers stored in long-lived data become dangling when code is swapped.
Idris' Idris[ ] / Ginsburg stack (and Erlang hot code loading) solve it
by making the *runtime* own callback tables and rebind on swap, never
letting migrated data hold raw code pointers. Oberon / Modula-3 dynamic
linking likewise versions the closure table.

Remedies:
  B1 (preferred, structural): Host owns the measurement callbacks.
     microui only needs text_width/text_height; the host already has
     backend_measure_text. Host sets ctx->text_width/height ONCE at
     startup to host functions that dispatch via
     `g_rt.procs.measure_text(...)` if the app wants custom metrics,
     else backend_measure_text. App never touches ctx callbacks.
     This is the Erlang "code server owns the conversion" pattern:
     long-lived data never holds code pointers. Eliminates the whole
     class — demo/tetris drop 4 lines each, and failure becomes
     impossible rather than unlikely.
  B2: Generation-stamped trampolines. If apps must supply callbacks,
     host interposes: ctx->text_width = host_trampoline_w, which checks
     a per-gen function-pointer table (host-owned, updated on reload).
     Stale gen pointer -> trap with "stale callback from gen N" instead
     of wild jump. This is the standard technique in JIT deopt /
     hot-patch runtimes (e.g. Chrome V8 deopt metadata, .NET EnC).
  B3 (minimal): Keep current contract but validate in jit_reload_app:
     after reloaded(), check ctx->text_width/height are non-NULL and
     inside the new TCCState's executable range. Reload fails with
     ERR stale_callback gen=N instead of crashing next frame.

Verdict: B1 if the SDK can change, B3 as a stopgap. Per-app discipline
("remember to rebind") does not scale to multiple app authors; the host
rebinding once is strictly better. Note the demo/tetris duplication of
init/reloaded callback setup is itself evidence the split is wrong.

-----------------------------------------------------------------------
MODE C — MUTABLE STATE HIDDEN IN GLOBALS (silent reset)
-----------------------------------------------------------------------
What: Any `global`/`static` mutable survives 0-2 reloads then resets to
its initializer when the TCCState slot is evicted (store_new_slot
tcc_delete). Reload reports OK state_migrated=1; only `dump state`
reveals the loss. Demo/tetris keep only g_font_px + tables in globals
today, but nothing stops an author adding a cache/accumulator there.

Why: This is *the* textbook state-transfer problem. Hicks & Nettles
(SW Updates, 2005) and the Erlang thesis (Armstrong) converge: dynamic
update requires distinguishing "state" (must migrate) from "code"
(replaced). Smalltalk images and Lisp "pour folle" traditions cheat by
making everything persistent (the image IS the state); C has no image,
so the discipline must be explicit. Fleury's Arena/Temp pattern in
include/base.h already encodes "transient vs persistent allocation" —
globals bypass that taxonomy entirely.

Remedies:
  C1 (preferred): Lint, don't trust. Add a reload-time scan (or clang
     -Wglobal-reload-risk in the existing bg_clang check) that flags
     non-`const` file-scope variables in app.c. `const` tables (TETRO_
     MASKS, KICKS_*, PIECE_COLORS) are fine and idiomatic; mutable
     globals are the bug. Report as STATIC_CHECK warnings=MUTABLE_GLOBAL.
     This follows the "make illegal states unrepresentable / detectable"
     line from the Dependable C philosophy already in include/: restrict
     the language subset so migration is total.
  C2: Provide a blessed escape hatch: a host-owned `AppScratch` region
     (like extensions' extra_region) for caches that legitimately want
     to survive, explicitly *not* migrated. Authors who put caches in
     globals get a warning pointing them there. Pattern: Unity's
     [NonSerialized] vs [SerializeField] distinction — the type system
     says which bucket state is in.
  C3: Document+template: move demo's g_font_px into AppState (it already
     mirrors st->font_px every frame — the global is pure redundancy).
     Tetris does the same. If the canonical examples stop modelling the
     anti-pattern, most authors won't invent it.

Verdict: C1+C3. You cannot migrate what you cannot see; a 20-line
clang-Tidy-style check in the existing async checker makes mode C
visible at the ~110 ms STATIC_CHECK step the agent already reads.

-----------------------------------------------------------------------
MODE D — NON-PURE-DATA IN AppState (dangling / silent non-migration)
-----------------------------------------------------------------------
What: Pointers/strings/nested structs in AppState. Two sub-cases:
 (i) size-changing edit migrates: pointer bytes copied, old buffer
     freed -> dangling (crash on next use -> rollback path B).
 (ii) migration fails (jit_migrate_state_marshal returns 0): host
      silently keeps old buffer and calls NEW reloaded() on it;
      state_migrated=0 is the only signal. New code reads at new
      offsets -> garbage -> usually -b trap -> rollback.
Marshal itself supports allocations/pointer-number/text types in its
serialized form (MARSHAL_TYPE_POINTER_NUMBER/TEXT), but this host uses
the C-code *parser* path (marshal_parser_from_c_code on the struct
text), which only handles flat field lists robustly. That mismatch —
rich library, narrow host usage — is the root cause.

Why: This is database schema evolution + C object layout, well studied.
The "expand-contract" / parallel-schema pattern (Fowler) and Protobuf's
field-numbering exist precisely because positional struct migration is
fragile. Unravel/Marshal already *is* a schema-evolution engine; the
host is using it in its most fragile mode (parse C text, positional
fields, fail-silent).

Remedies (in priority order):
  D1 (do first, 5 lines): Fail loud, never fail silent.
     In jit_reload_app, if state_changed/size-differ and migration
     returns 0, treat as ERR migration_failed and roll back to prev gen
     entirely (procs + state + schema), reporting the Marshal parse
     error. Silent keep-old-buffer + new-code is strictly worse than
     either success or rollback: it invents a hybrid state no author
     designed. This is the "atomic schema change" principle from
     online DB migration (gh-ost / expand-contract step 1).
  D2: Validate the schema statically. Extend the bg clang check (or a
     pre-reload parse) to reject AppState containing `*`, `char*`,
     nested struct types not in an allowlist, or `#define`d sizes,
     with ERR schema_unsupported before any JIT runs. Fails at edit
     time (~110 ms async check already exists) instead of at runtime.
     Equivalent to Protobuf's protoc validation step.
  D3 (structural, if rich state is ever wanted): Use Marshal's native
     allocation model instead of the C-text parser — i.e. serialize the
     root allocation with typed allocations and pointer-number/text
     references (IDs, not addresses), then materialize. This is what
     Unravel was built for (see marshal.h allocation docs) and what
     Erlang does with its external term format on code swap. Larger
     change; only worth it if apps legitimately need variable-length
     strings/lists in state. Until then, fixed arrays (board[220],
     queue[14]) are the right idiom and D2 enforces it.
  D4: Field-name migration already helps (Marshal matches by name via
     transform headers); document "rename = delete+zero, reorder =
     free, resize array = append-zero" so authors use it as designed
     instead of discovering offsets empirically.

Verdict: D1 immediately (correctness), D2 next (usability), D3 only if
a real app needs heap-shaped state. The current fail-silent branch is
the single worst line in the reload path.

-----------------------------------------------------------------------
CROSS-CUTTING / ARCHITECTURE
-----------------------------------------------------------------------
1. The pattern across A-D: host owns longevity, apps own logic.
   Host-owned mu_ctx, HostAPI table, frame arenas, extensions — the host
   already gets this right for arenas (double-buffered mprotect) and the
   extension registry (vtable+extra_region, explicitly size-bounded).
   A-D are all cases where a long-lived host structure holds an
   app-generation pointer/value (host ptr in app global, code ptr in
   ctx, state ptr assumed stable). Remedies A1/B1 move those bindings
   host-side, matching the extension pattern the codebase already trusts.

2. Fail-silent -> fail-loud, uniformly. A (guard returns 0), C (OK
   reply), D(ii) (keep old buffer) all share "reload says OK, program
   is wrong." The platform's strength is its plain-text, agent-readable
   replies (OK gen=.. state_migrated=.. repro_fixed=..). Extend that
   vocabulary: host_bound=, callbacks_bound=, migrate_err=, and make
   any of them 0 an ERR. Agents (and humans) can then grep one reply
   line instead of screenshotting a broken window.

3. Keep two generations, but evict deterministically. The 2-slot window
   makes mode C nondeterministic (survives reload N, dies at N+2).
   Either pin prev gen until reload succeeds (already done) and evict
   the *old* prev at that point (already done via store_new_slot) —
   which is correct — but mode C's danger is that eviction timing is
   invisible. C1's lint removes the ambiguity.

4. Roles of the pieces going forward:
     - Dependable C subset (base.h types, no libc in apps): keep. It is
       what makes schema parse total. Enforce it (C1/D2) rather than
       documenting it.
     - Marshal: keep, but use it for what it's for (D1/D2 now, D3 if
       heap state is needed). The C-text parser is a bootstrap, not the
       destination.
     - libtcc -b + tcc_setjmp rollback + repro replay: keep. This is
       genuinely good — rare in JIT hot-reload systems. Modes A/C/D are
       where agents fall *around* it (no trap fires), so close those
       gaps with validation rather than more trapping.
     - SIGSEGV gap: add a sigaction handler that longjmps into the same
       rollback path (with dladdr backtrace already in place). Closes
       the "not -b-instrumented" hole noted in RELOAD_DISCIPLINE.txt §3.

PRIORITY SUMMARY
----------------
  P0  D1 fail-loud migration (correctness, ~5 lines)
  P0  B3/D2 validate callbacks + schema at reload/static-check time
  P1  B1 host-owned measure callbacks; A1 per-frame host injection
  P1  C1 mutable-global lint in existing clang checker
  P2  SIGSEGV -> rollback handler; D3 native Marshal allocations if needed

Expected effect: modes A and C become either impossible (A1/B1) or
visible in the next STATIC_CHECK/reload reply (C1/D2) instead of in a
screenshot 3 reloads later; mode B's crash becomes a reload ERR;
mode D's silent corruption becomes an atomic rollback. None of this
costs the ~12 ms loop — all checks are host-side, parse-time (0.1 ms)
or async (110 ms, off the critical path).
