# Host-compiled single-plugin Guest

Default Linux split mode now uses the Host compiler and sealed module transfer for apps and probes. The Guest validates descriptors and migrates state before replacing the active module. Compile errors retain the active generation. Reload rebuilds even without `force` and clears probes. Eval remains exclusive to `--no-split`. Production split bounds and fatal signal reports (SIGSEGV, SIGFPE, SIGBUS, SIGABRT) now retain generation-indexed sealed module FDs on the Host and symbolize module-relative call stacks externally via bounded `addr2line` (`fork`/`exec`/`poll`, no shell), enriching faults with source snippets, region/AppState-field analysis, and triggering input context (`fault` command and `ERR runtime_crash`). This is crash isolation, not a sandbox.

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

The probe now execs a fresh runner, transfers sealed module FDs via SCM_RIGHTS over SOCK_SEQPACKET, validates seals and a data ABI version, registers caller-owned state with each module's bounds runtime, activates two generations while retaining state, and rejects an incompatible third generation while continuing the active one. make test-modules passes both instrumented and uninstrumented sequences plus expected bounds-fault exit 75.

Production migration remains paused at the full gate. The probe now reports a generation and module-relative call site over the runner socket. The compiler process retains the accepted fixture's sealed FD and uses GNU addr2line to verify function and source line for both a stack-array violation and a one-past-end read of registered caller-owned state. Both must terminate with exit 75 after candidate rejection. This is a Linux x86-64 TCC frame-pointer experiment, not a general unwinder: it assumes intact frames and exported symbols, and is not a signal handler. Production needs generation-indexed artifact retention and a safe fallback for missing or corrupt frames. The probe validates descriptor ABI, descriptor size and state size, and tests syntax-error, incompatible-ABI, incompatible-state-size and unresolved-symbol candidates without losing the active generation. It reports compile/seal and load/validation timings separately: observed tiny instrumented fixtures were roughly 1.5–7.7 ms compilation and 0.06–0.16 ms loading in one local run, not a statistical performance guarantee. Complete schema/descriptor validation and false-negative bounds cases remain. The probe is not a security sandbox; dlopen constructors execute in the runner. UDP is out of scope: ordinary stdio remains the only public control transport.

## Real guest checkpoint
`make test-modules` also compiles the actual demo source twice, transfers the sealed modules to the exec runner, and checks setup, retained title/state, clicks and emitted counter text across reload with and without bounds. This headless fixture uses fixed font metrics and the demo schema, not the production HostAPI or Marshal migration. Adjacent stack allocations triggered a bounds fault during testing; separately aligned static storage passed. Investigate region boundaries before generalizing to arbitrary allocations.

## Gate
If libtcc cannot generate/load suitable modules with required instrumentation, report the concrete failure and choose an explicit alternative (e.g. clang modules) before replacing the working JIT path. Keep proof artifacts isolated from production until this gate passes.
