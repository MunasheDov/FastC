# Testing speedup plan

Status: in progress. Last updated 2026-12-21 after the direct metadata fixtures,
tiered local verification, native style checker and parallel gate workers.

## Already landed

- **Direct library queries:** `bin/library-test` runs 18 filter/sort cases against
  production `host/media_queries.c` logic on immutable rows (~10 µs/matrix).
- **Direct metadata parsing:** `bin/metadata-test` parses MP3 (ID3v2.3/v2.4 +
  ID3v1), FLAC Vorbis, Ogg Vorbis and WAV INFO memory fixtures, all truncated
  prefixes and null inputs (~5 µs/matrix). Registered as a unit CTest.
- **Tiered local checks:** `make check` (build + style lint + repetition
  advisory + all units + change-selected native scenarios, with selection
  reason), `make test` (all units + all native scenarios), `make test-all`
  (integration + gates + repetition advisory + timings), and
  `make test-platforms` (Linux/Win64 export rebuild + portability checks).
- **Native style gate:** `bin/style_check` enforces the style/boundary rules via
  `host/style_lint.h` and prints `path:line` details; `make lint`, `gate:style`,
  and native builds (`style_lint`) run it (~0.18 s versus the retired ~3.6 s
  Python scan).
- **Parallel gate workers:** layout, cross-target and clang gates distribute
  independent worker processes across available cores; cross was ~5.5 s and is
  ~1.9 s standalone.
- **Build directory cleanup:** test binaries now emit under `<preset>/tests`
  instead of littering source-root `build/`; stale duplicate preset outputs
  (`build/scenarios`, unused cross dirs) are disposable and can be removed.
  The duplicated `fc_media_clock` target was folded into `fc_media_opt` by
  making the media virtual-clock fields/functions unconditional.
- **Native portability gate:** `scripts/portability_check.sh` validates ELF DT_NEEDED /
  glibc ceiling and Win64 PE imports/`.rsrc`/hardening; `make test-platforms`
  and release packaging use it instead of the retired Python script.

## Remaining work, ordered by ROI

1. **Heavy Python integration shards (~45 s CPU, ~15 s wall floor):**
   - `test-musicplayer-tags` (~15 s; splitting into more Python shards was
     tried and regressed wall time due scan/process overhead): real-file
     scan/tag refresh/rename, SoundFont routing and i18n UI coverage. Add
     direct metadata/live-refresh and SoundFont resolution fixtures, keeping
     real-file coverage in a small boundary shard.
   - `test-musicplayer-media` (~8–10 s): direct playlist, queue, undo/redo,
     crop and playback-service tests using synthetic tracks and the virtual
     clock; replace UI re-tests already covered by those services.
   - `test-musicplayer-core` (~8–10 s): in-process app simulation with reusable
     named baselines/state snapshots for layout, input, undo and settings.
   - `test-project` (~8–10 s): memory-backed ManagerC project fixtures and
     direct project-service assertions (revisions, scans, scanner batching).
   - Keep Python shards as the parity oracle until replacement assertions are
     mapped in a parity matrix and seeded defects fail the native replacement.

2. **Native verification gates and runner:**
   - Port `native gate tools` orchestration and remaining gates
     (`layout`, `stale`, `contracts`, `perf`, `clang`, `cross`) into native
     C/CMake or thin C helpers; keep `gate:perf` isolated on idle cores.
   - `scripts/run_tests.sh` now drives CTest directly for `test-all` with
     JUnit-derived `test_timings.tsv`; follow with median/p95 and per-target
     CPU data in the timing log.

3. **Affected-test selection beyond `make check`:**
   - Extend conservative path ownership and dependency inputs to integration
     shards and gates (CMake/compiler inputs, JIT headers, manifests, generated
     files, deletions/renames, stale dependency data).
   - Run the selector in report-only mode beside the exhaustive suite, replay
     historical regressions and seeded faults, compare misses, and broaden on
     mismatch before making it the default. Track median/p95 and miss counts.

4. **Python-free acceptance:**
   - Complete the parity matrix, add the Python-unavailable configure/build/test
     gate, port remaining generators and scripts needed by release paths, then
     delete Python callers and tests according to
     [NATIVE_TEST_PLAN.md](NATIVE_TEST_PLAN.md) stages 1–6.
