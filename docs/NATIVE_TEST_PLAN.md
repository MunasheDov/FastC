# FastC verification roadmap

First slice implemented: [commands](WORKFLOW.md#native-scenarios-posix) and [measurements](BENCHMARKS.md). Counter and font preview/cancel run with explicit cleanup, not snapshot restoration. Remaining checklist items describe the full requirements, including broader controls, parity and virtual media time. Keep CMake, Ninja, CTest and the split Host/Guest. Goal: adding unrelated coverage must not lengthen the ordinary edit loop. Measure end-to-end cost and coverage, not just harness CPU time. The Alien Legacy reference is `tests/test_harness.h`, `src/platform/host_main.cpp` and `docs/VERIFICATION_WORKFLOW.md` on the mounted project. Borrow its warm scenarios, named snapshots and virtual clock; no dependency on that checkout, game data or C++.

## 1. Native scenarios

Deliver each milestone independently. Don't wait for a general scripting framework or a CI rewrite.

### A. Establish a control and a first vertical slice

- [ ] Record revision, toolchain, jobs, cold/warm setup, fixture generation, launches, frames, requests, waiting, wall and CPU time for the existing demo gate and Music Player scenarios in `tests/musicplayer_test.py`. Use fixed inputs and repeated trials (median/p95, same machine); separate profiler overhead. Save results alongside the methodology in `docs/BENCHMARKS.md`.
- [ ] Add `tests/native/runner.c`, `test_api.h` and `scenarios/demo.c`. Build with the system C compiler via `cmake/FastCTests.cmake`. Start with statically registered C functions in a dedicated test executable, no dynamic loader or new public app ABI. Keep one CTest invocation per fixture group; support `--list`, exact scenario ID, fixture group and seed. Reject duplicate IDs and empty selections. Make Python unnecessary to configure/build this slice and ordinary apps, but fail explicitly if the full suite is requested without required tooling.
- [ ] First exercise the existing headless split Host with a bounded C process/pipe adapter and existing `host/cmd_core.c` protocol. No duplicate command parser in the Host. Test code runs outside the interactive Host. Use isolated temp config, deterministic viewport, explicit step and clock, deadlines, bounded output, graceful cleanup and mandatory child reaping. Test compile failure, stale generation, unknown widget, timeout and Guest death. Never accept a previous generation as success.
- [ ] Expose typed click/press/release, hover, drag, key, text, wheel, step, layout and state expectations. Resolve widget keys at action time; prefer semantic state and visible text to pixel goldens. Demo: increment, assert value and label, undo, redo, reload, verify survival. Print scenario, fixture, generation, seed, tick, file:line, action and expected/actual at first divergence. Emit a minimal replay command and machine-readable timings. Deliberately break an expectation to test diagnostics.

### B. Reuse sessions without leaking state

- [ ] Separate cold process tests, fresh Guest tests and warm resettable fixtures. Establish fresh-run equivalence first. Keep compiler, fonts and immutable fixtures warm; restore only owned mutable state. Never snapshot live pointers, device handles, threads or external effects. Follow `docs/RECOVERY_CONTRACT.md`.
- [ ] Implement named baselines keyed by app/source generation, schema, viewport, service/config and fixture versions. At a committed tick quiesce workers or refuse restore. Reset UI trees/focus/drag, undo, input, pending commands, service state, deterministic RNG and clocks. Reconstruct mutable Guest statics via fresh Guest where necessary. Invalidate on edits; use cold fallback with reported reason if reset isn't complete. Never reuse live user sessions.
- [ ] Run each scenario fresh, twice warm, reversed and shuffled by recorded seed. Compare meaningful outputs, check no outstanding workers or files, and test intentional contamination. If pipe traffic dominates, first batch existing commands; then evaluate a test-only typed operation buffer executed through normal Host controls, retaining Guest isolation. Keep direct pure C tests for algorithms. Consider libtcc scenario reload only after measuring rebuild cost.

### C. Make media deterministic and inexpensive

- [ ] Start with Music Player options preview/Esc/commit/undo, then tag filtering and playback pause/seek/EOF. Use `host/media_queries.c` directly for table-driven edge cases. Supply synthetic rows through a test service for UI tests. Generate PCM once in C, share immutable samples and isolate mutable metadata. Use per-case temp directories where real files matter; implement an in-memory file adapter only if measurements justify it.
- [ ] Give test playback a virtual sample clock at the existing media/audio boundary. Advance the same state transitions as production, including fractional sample remainder, pause, end, loop and queue events. No device, wall sleeps or independent clock in simulated mode. Bound wait-until by simulated steps and wall timeout. Retain separate real decoder, filesystem, worker, restart and release tests. Never infer real audio correctness from a simulated clock.
- [ ] Compare C and Python against the same fixtures and seeded defects. Map each original assertion to replacement coverage; test both positive and negative invariants. Require identical decisions and meaningful state on reference runs, and both suites to reject seeded regressions. Investigate differences before removing any test. Benchmark at least 30 warm runs and five cold runs; target <500 ms for a focused warm player group and ≥2× throughput over equivalent Python scenarios. If missed, report breakdown before expanding.

### D. Consolidate tooling from proven use

- [ ] Extract only repeatedly used process, fixture, timing, path and report operations into a small C tool library built on project strings/arenas and OS wrappers. No Python or libtcc bootstrap requirement for native tests. Migrate remaining scenarios in batches: layout, ManagerC, plugins, recovery, updater. Track skips, retained external dependencies and parity evidence. Update agent instructions and `docs/WORKFLOW.md` after commands ship. Keep the full baseline until parity is demonstrated; generators and release scripts are separate migration decisions.

## 2. Test tiers

- [ ] Register component, resource class, timeout, fixture, affected inputs and expected duration once in CMake/CTest. `make check`: all tiny native tests plus affected warm scenarios (target <2 s incremental). `make test`: ordinary native regression. `make test-all`: existing exhaustive local checks, no result cache. `make test-platforms`: actual builds and portability checks. Separate opt-in soak/stress. Preserve existing aliases and show what each run omitted.
- [ ] Always rebuild selected targets. Start with conservative path ownership plus compiler dependencies, JIT headers, app manifests, generated inputs, deletions, renames and untracked files. Unknown input, missing merge base or stale dependency data means broad selection. Print why each group ran. No empty green selections, no missing tool reported as pass. Isolate performance checks from parallel contention.
- [ ] Run selector in report-only mode alongside exhaustive local checks first. Replay historical regressions and seed faults across components. Require no missed known failures before making selection the default. Keep exhaustive pre-release checks, compare misses and automatically broaden on mismatch. Track median and p95 feedback and aggregate runner seconds. Never cache non-hermetic results.

## 3. Toolchain footprint

Keep local application builds independent of unrelated cross-target toolchains. Measure cold and warm local build times and install size before experimenting with portable SDKs. Reserve hosted builds for release tags and manual rehearsals. Use the [release checklist](../README.md#releases) on explicit request.
