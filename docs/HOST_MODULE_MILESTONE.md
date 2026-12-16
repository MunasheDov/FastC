# Next milestone: Host-compiled single-plugin Guest

## Sequence
1. Keep the tested recovery work as a separate checkpoint.
2. Prove shared-module generation and separate-process loading before changing the production loader: libtcc relocations, sealed memfd transfer (SCM_RIGHTS), dlopen, dependencies, diagnostics, bounds instrumentation, and reload latency.
3. Move source compilation/schema validation out of the Guest. Candidate compilation failure must leave the previous module running.
4. Load candidates without invoking application lifecycle; validate descriptor and complete migration before transactional activation. Account explicitly for ELF constructors (dlopen itself may execute code).
5. Keep current control/frame transport, App API, and renderer initially. Do not combine this with microui removal.

Two processes means two persistent runtime processes; transient compiler workers are permitted. The Host must not execute candidate code merely to discover metadata. Bounds instrumentation/ABI compatibility must be proven, not silently disabled. Treat loader behavior and compiler failures as explicit boundaries, not security guarantees.

## Subsequent milestones
Host-owned committed state/settings and offline inspection; multi-plugin descriptors/publications/commands; measured syscall restrictions and security hardening. Preserve the proposal in HOT_RELOAD_ARCHITECTURE.md while documenting corrections separately.

## Onboarding alongside the transition
See WORKFLOW.md. Implement protocol `usage [topic]`, a concise feature-tour plugin, and executable smoke tests. Keep the minimal demo minimal. Help describes current behavior, not the target architecture. All public surfaces should support progressive discovery rather than requiring agents to load the entire codebase.

## Initial probe results
`tools/module_probe.c` / `make test-modules` compile a TCC_OUTPUT_DLL into a sealed memfd and load it only in a forked child. The uninstrumented module loads and updates caller-owned state successfully. With `-b`, dlopen fails: `undefined symbol: __bound_ptr_indir4`. The bounds runtime is not automatically linked/exported into this standalone loader. This is a dependency-integration blocker, not proof that bounded shared modules are impossible.

Follow-up: explicitly linking bcheck.o and bt-exe.o into the module, exporting a fail-stop tcc_backtrace bridge from the runner, and loading libatomic resolves the missing symbols. Both ordinary and bounds-enabled tick execution pass. A runtime-indexed stack-array overflow terminates the child with the expected exit 75. Directly linking bcheck.o into the system-linked runner failed (non-PIE relocations and unwind metadata); module-side TCC linkage works.

Production migration remains paused at the full gate. The probe does not yet implement exec isolation, SCM_RIGHTS transfer, generation switching, descriptor rejection, or latency measurements. The fault bridge intentionally reports only a generic failure, not source-level backtraces; caller-owned region registration and false-negative bounds cases still need testing. Do not mistake the successful instrumented load for the full milestone.

## Gate
If libtcc cannot generate/load suitable modules with required instrumentation, report the concrete failure and choose an explicit alternative (e.g. clang modules) before replacing the working JIT path. Keep proof artifacts isolated from production until this gate passes.
