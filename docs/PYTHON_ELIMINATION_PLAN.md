# Python elimination campaign

Goal: a Python-free checkout where configure, build, tests, gates, generators,
agent discovery, packaging and release work with Python removed from the PATH.
Keep the Python baseline only as a parity oracle until replacements and seeded
defect checks match; delete each Python file together with all callers.

Status legend: `done`, `next`, `queued`.

## Completed

- [done] `scripts/style_check.py` → native `bin/style_check` (`host/style_lint.h`).
- [done] `scripts/run_tests.py` → `scripts/run_tests.sh` (CTest + JUnit timings).
- [done] `scripts/check_binary_portability.py` → `scripts/portability_check.sh`.
- [done] `scripts/verify_gates.py` → native `bin/fc_gates` + `scripts/check_cross.sh`;
  `make gate` drives the seven gate CTests.
- [done] Build-noise cleanup: test binaries under `<preset>/tests`, duplicate
  `fc_media_clock` folded into `fc_media_opt`, stale preset dirs removed.

## Remaining, ordered

1. [next] **Repetition and reuse tooling:** port `scripts/repetition.py` to
   `bin/repetition` (`scan`, `check`, report format, git delta semantics), port
   `tests/repetition_test.py` to native CTest checks, then port `scripts/reuse.py`
   to a native/shell symbol lookup. Delete all three Python files and update
   Makefile/docs/ManagerC report generators.
2. [queued] **Release orchestration:** port `scripts/release_ci.py` to shell/C
   (Linux/FreeBSD/Win64/WASM packaging, signing, manifest checks, container
   paths). Rehearse against a local temp release dir and the explicit release
   checklist; update the GitHub workflow to call the native runner.
3. [queued] **Generators and human tools:**
   - [done] `gen_i18n.py` → native `bin/gen_i18n`, with `test-musicplayer-i18n`
     checking the checked-in header reproduces byte-for-byte.
   - `gen_musicplayer_icon.py` → native generator or explicitly documented
     interactive-only tool outside build/release.
   - `view_prof.py`, `record_git_demo.py` → native replacements or documented
     interactive-only utilities with no build/release dependency.
   - `agent_pilot.py` + `tests/agent_pilot_test.py` → either native harness test
     or archived and removed from the repository path.
4. [queued] **Integration test shards, in dependency order:**
   - `tests/updater_test.py` → native C updater integration test using existing
     `fc_release`/`fc_update_server`/harness binaries and a native HTTP fixture
     (raw client requests, long 302 redirects, tamper/rollback/quarantine cases).
   - `tests/recovery_test.py` → native C recovery/layout/restart scenarios on a
     shared headless-session helper (same assertions, diagnostics, seeded faults).
   - `tests/multi_plugin_test.py` → native plugin matrix/scenario checks.
   - `tests/project_test.py` → memory-backed ManagerC project fixtures plus
     direct project-service assertions; keep only boundary coverage.
   - `tests/musicplayer_test.py` core/media/tags → direct native service tests
     (playlist/undo/crop/playback/soundfont/i18n) plus a small Host-boundary
     scenario shard; delete each Python shard after assertion parity.
5. [queued] **Python-free acceptance gate:** add a CTest gate that runs
   configure/build/test/release checks with `python`/`python3`/`PYTHON` removed
   from PATH; add parity matrix and seeded-defect evidence; then delete remaining
   `.py` files, `find_package(Python3)`, and all Python CTest/Makefile/CMake/
   workflow references. Verify grep/dependency scans report no runtime Python.

## Acceptance targets

- `grep -R` for `.py`, `python`, `python3` finds only historical docs or explicit
  interactive-only classifications.
- `make test-all`, `make gate`, `make test-platforms` pass with Python absent.
- Native replacements match Python pass/fail decisions, diagnostics and state on
  reference fixtures and reject the seeded defects tracked in the parity matrix.
- No native gate/tool links libc/POSIX outside approved platform layers; style and
  repetition gates stay green.
