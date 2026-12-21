# FastC agent reference

[Task index](INDEX.md) · [Interactive workflow](WORKFLOW.md) · [Required UI discovery and tests](UI.md)

FastC runs editable C apps (`apps/<name>/app.c` + `app_state.h`) inside an isolated split-mode Guest supervised by the Host (`bin/fastc`). Bounds traps and fatal signals kill only the Guest; the Host stays alive and emits symbolized diagnostics (file, line, memory/signal analysis, 5-line code snippet, and module call stack).

**Before implementing a feature or adding a helper**, search the live symbol index: `bin/reuse apps/musicplayer picker list scroll` (replace scope and capability words; shared `include/` is always searched). Inspect the closest implementation and a caller. Reuse or extend the owner when behavior matches; if not, explain the difference briefly. Name new helpers for their operation, not their first caller. This lexical lookup misses macros and unusual declarations; also search call sites on a miss. See [Checking, lint and reuse stages](#checking-lint-and-reuse-stages) for all check stages and invocations.

## 1. Build & Test (CMake + Ninja + CTest; thin `Makefile` shim)

- [Standalone lifecycle and hook checklist](STANDALONE_RUNTIME.md). `make test-musicplayer` refreshes export and fixtures. For focused runs after building: `ctest --preset native --no-tests=error -R '^test-musicplayer-media$'` or `bin/fc_scenarios --id musicplayer.import`.
- `dump undo` inspects [media snapshot identities and grouping](../apps/musicplayer/README.md). Never validate by opening windows on the user's desktop without explicit permission.
- `make smoke-win APP=musicplayer` builds and probes startup and single-instance forwarding in a disposable Wine prefix. Use prefix storage, not a LOCALAPPDATA override; convert Unix paths via `winepath -w` in that prefix (typically `Z:\\...`).
- Only when requested: `make install-local APP=musicplayer` replaces the executable, icon and desktop entry under `~/.local` via same-directory renames; use `PREFIX` to stage elsewhere. It does not migrate or remove state.
```bash
make fastc                          # build host (runs style_lint; violations fail with path:line)
make check                          # build + style lint + repetition advisory + units + change-selected scenarios
make test                           # units + all native scenarios (no integration/gates)
make test-all                       # full parallel suite + gates + repetition advisory + test_timings.tsv
make test-platforms                 # rebuild/check Linux + Win64 MusicPlayer exports + portability checks
cmake --preset native && cmake --build build/native --target build_tests && ctest --preset native --no-tests=error -j$(nproc)  # direct CTest run
make export APP=musicplayer         # Linux/FreeBSD standalone -> bin/musicplayer
make export-win APP=musicplayer     # Win64 standalone -> bin/musicplayer.exe
make wasm APP=tetris                # Freestanding WASM32 -> bin/tetris.wasm
```
- **Adding a new source file:** Add it once in `CMakeLists.txt` (shared `FC_*_SRCS` / library target) — it automatically propagates to `fastc`, standalone exports, Win64, and tests.
- **Adding a new applet:** Create `apps/<name>/app.c`, `app_state.h`, and `app.conf` (`release = true|false`, `targets`, `services`, `version`). CMake auto-discovers `apps/*/app.conf`. `release = true` is eligibility only; follow the [release checklist](../README.md#releases) on explicit request.

### Checking, lint and reuse stages

Normally use only `make check` while editing and `make test-all` before handoff: `make check` builds affected targets, runs the style linter via the `style_lint` build dependency, prints repetition advisories, and runs unit tests plus change-selected native scenarios. `make fastc` and `make build-tests` also run `style_lint` during the build. `BASE=<commit>` overrides the git baseline for both change selection and repetition (default `HEAD`; set it to the starting commit after committing work).

| Stage | Command | What it reports / how to use it |
| :--- | :--- | :--- |
| Reuse discovery | `bin/reuse <scope> <terms...>` | Lexical name search returning up to 10 `path:line: signature` matches from `include/` plus the scope. Scope is a directory, or a file (its parent directory). Terms split on non-alphanumerics, case-insensitive, up to 16 terms; no match prints a hint and succeeds. Use before adding helpers/UI; inspect the closest implementation and a caller, then extend the owner or explain why it differs. Misses macros and unusual declarations, so search call sites too. |
| Style lint | `bin/style_check`, `make lint`, `gate:style`, automatic in builds | Hard-failing, zero-baseline scan of C/H files under `include`, `host`, `apps`, `plugins`, `export`, `tools`, and `tests` (skips `third_party/`, `export/wasm-shim/`, `build/`, `bin/`; enforces the `<1000` line and flat source rules for `host/ui/`). Rules: `legacy_types`, `raw_long`, `cramped_comma`, `multi_stmt`, `libc_calls`, `posix_includes`. Failures print `path: rule=count...` plus up to 16 `Lnn: tag snippet` detail lines per file (first 40 files), then `STYLE LINT FAIL`; exit 1. `host/style_lint.h` is shared with ManagerC's Linter lens. |
| Repetition advisory | `bin/repetition check . --base REV` (`make repetition BASE=<rev>`) | Advisory (exit 0) scan of changed/new C/H files for new repeated token runs (at least 36 tokens, exact or renamed). Prints up to 20 `path:line: warning: new exact\|renamed repetition (N tokens) with peer:line` lines plus a summary. Review shared rules/data tables or explain intentional independence; do not extract helpers only to lower the count. Runs in `make check` and `make test-all`. `bin/repetition scan .` refreshes the ignored `.fastc-repetition.tsv` snapshot for ManagerC's Color → Repetition lens and `project repetition <path>`. |
| Test / gate tiers | `make check`, `make test`, `make test-all`, `make test-platforms`, `make gate` | `make check`: units + change-selected native scenarios, conservative path selection, prints the selection reason; docs/unit-only changes run all units; demo or musicplayer changes run that scenario group; shared files, deletions, mixed groups, or unknown base run all scenarios. `make test`: units + all native scenarios. `make test-all`: `scripts/run_tests.sh` builds `build_tests`, runs all CTest tests (units, scenarios, integration, gates), logs wall times to `test_timings.tsv`, and prints the repetition advisory. `make test-platforms`: rebuilds Linux/Win64 MusicPlayer exports and runs `scripts/portability_check.sh` (ELF `DT_NEEDED`/glibc ceiling, Win64 PE imports/`.rsrc`/hardening). `make gate`: seven gate CTests. |
| Individual gates | `ctest --preset native -R '^gate:(layout\|stale\|contracts\|perf\|clang\|style\|cross)$'`; `bin/fc_gates <layout\|stale\|perf\|clang\|contracts>`; `scripts/check_cross.sh` | `gate:layout` headless `audit layout` (`demo`, `features`, `controlpad`, `tetris`, `managerc` sizes); `gate:stale` frame-1 `dump layout hash`; `gate:perf` Spall latency budgets via `bin/prof_dump --budget`; `gate:clang` async warnings plus `clang -fsyntax-only` checks; `gate:contracts` `bin/fastc redirects --check` and `.managerc_contracts`; `gate:style` `bin/style_check`; `gate:cross` read-only Win64/WASM32/`wasm_host.js` syntax checks (skips missing tools). Use individual gates only for focused diagnosis. |

## 2. Drive an app headlessly over stdio (fast, deterministic, scripted)
Send newline-separated commands (or `;`-batched on one line) and finish with `host_stop`. Each command reply ends with `END`:
```bash
printf "step 1\ndump layout text\nhost_stop\n" | ./bin/fastc --app apps/demo --headless --no-watch --stdio 2>/dev/null
```
Notes:
- Stdio transport is enabled by default (`--no-stdio` disables it); pass `--headless --no-watch` for scripted inspection/testing.
- To interrogate an already-open windowed instance, run `./bin/fastc ctl [--pid <pid>] "<cmd>"` (connects to `~/.local/state/fastc/ctl.sock`).
- To read ManagerC decision feedback (human redirects, explain questions, and locked `.managerc_contracts`) for any repo, run `./bin/fastc redirects [repo_path]` (or `./bin/fastc ctl "project redirects"` against a live window). Pass `--check` to exit non-zero if unresolved redirects or questions exist.
- Keep stderr (`2>&1` or a log file) only if you need `COMPILE_OK`/`GUEST_CRASH` status lines; all command replies go to stdout.
- To keep one Host alive across edits, run `./bin/fastc --app apps/<name> --headless --no-watch` in a background process (or pipe), edit `app.c`, then send `reload` (which recompiles and respawns if the Guest died) instead of restarting the Host.
- Standalone applets with a treemap service also expose `bin/treemap ctl <cmd>`, `bin/treemap query --root <dir> <cmd>`, and `bin/treemap --headless --stdio`; see [apps/treemap/README.md](../apps/treemap/README.md) for the JSON command set and socket override `FASTC_TREEMAP_CTL_SOCK`.

## 3. Core commands
| Command | Purpose |
| :--- | :--- |
| `step <N> [dt_ms]` | Run `N` deterministic frames (default `16.67` ms). On crash, returns `ERR runtime_crash` with full symbolized report (subsequent `step` while dead returns a 1-line `ERR guest_dead`). |
| `dump layout widgets` | Print interactive widget keys, exact hitboxes (`x y w h`), centers (`cx cy`), and labels. Prefer this over `dump layout text` for clicking. |
| `dump layout text` | Print rendered text labels with `x y` pixel coords. |
| `dump layout hash` | Print deterministic 64-bit FNV-1a hash of the live `DrawStream` (for stale-frame / visual-effect checks). |
| `audit layout` | Check duplicate sibling keys, out-of-viewport widgets/text, and unoccluded overlapping text labels. |
| `input click-widget <key\|label>` | Resolve a live interactive widget's current center by key or label and queue a left click (immune to layout shifts; fires on next `step 1`). |
| `input click <x> <y>` | Queue left mouse click at explicit pixel coords (fires on next `step 1`). |
| `input key <name>` | Queue key tap (`a-z`, `0-9`, `enter`, `esc`, `tab`, `space`, `left`/`right`/`up`/`down`, `ctrl`, `shift`). |
| `fault` | Print the active fault report (symbolized `file:line`, `analysis`, `trigger`, 5-line `code`, `bt`, `next`). Not needed if `step` just printed `ERR runtime_crash`. |
| `inspect state` | Read Host's last committed `AppState` even after Guest death (no Guest IPC). |
| `dump state [field]` | Print live `AppState` fields (requires live Guest). |
| `diff state` | Show fields changed between the last two committed ticks. |
| `reload` | Recompile `app.c`/`app_state.h` and migrate state (or respawn & replay if Guest crashed). |
| `guest_restart` | Respawn Guest from latest snapshot and replay recorded inputs. |
| `status` | Liveness, `gen`, `committed_tick`, `overlay`, `host_outdated`, `hint=fault`. |
| `host_restart` | State-preserving `execv` restart of `bin/fastc` (preserves `AppState`, settings, and undo history). |
| `host_stop` | Graceful shutdown. |
| `help` / `help <cmd>` | Discover any other command (`timeline`, `probe`, `warnings`, `project`). |

## 4. Fast debug loop (minimal tokens)
1. Discover widget keys once: `step 1; dump layout widgets`.
2. Trigger the action by key: `input click-widget increment; step 1` (repeat as needed — tracks moving layouts automatically).
3. On crash, read `ERR runtime_crash` directly (no need to also call `fault`):
   - `loc=file:line` and `code:` (`>`) pinpoint the exact crashing line.
   - `analysis:` decodes bounds region/size/overshoot/`AppState` field or signal `si_code`/NULL offset.
   - `bt:` lists the symbolized module call stack (`#0 callee -> #1 caller`).
4. Fix the root cause in `apps/<name>/app.c` (and `app_state.h` if needed; `AppState` is parsed by FastC's native C11 flat-POD schema engine `host/schema.c` / `FCSC` v1: pointer-free POD structs, nested POD structs, `#define`/`enum` array bounds, comments, no 256-byte field limit, and optional `@schema_version(N)` / `@rename_from(old)` annotations).
5. Re-run the exact failing input sequence to verify no crash and expected `dump state` output.

## 5. Guest rules & verification
- Apps define flat POD `AppState` in `app_state.h`, plus optional `setup(App *, AppState *)` and required `draw(App *, AppState *)` in `app.c` (`#include "fastc.h"`).
- **No recursion & bounded loops (MISRA C / JPL Power-of-10):**
  - Recursion is banned; always write tree/graph/layout traversals iteratively with explicit bounded stacks and limits.
  - Every non-event-loop `while`/`for` loop must have a statically verifiable upper bound (no unbounded `while (1)` / `for (;;)` or loops whose iteration count depends solely on untrusted file/network/user input without an explicit constant cap and strict forward-progress check).
- `ui_clicked` fires on press. Use `undo_push(app, ptr, size)` before mutating `AppState`.
- `make test-modules` tests `apps/demo` across two generations with a fixed click at `(50, 70)` on `+ Increment` (keep the `+ Increment` button covering `(50, 70)`).
- Verification stages and gates are described in [Checking, lint and reuse stages](#checking-lint-and-reuse-stages). `make check` is the normal local check; `make test-all` is the full handoff check (integration, gates and `test_timings.tsv`; repetition advisory included). For MusicPlayer tests, use `ctest --preset native --no-tests=error -R '^test-musicplayer-'` after building `build_tests`.
- Deeper docs (only if needed): `docs/WORKFLOW.md`, `docs/RECOVERY_CONTRACT.md`, `include/fastc.h`.

### C Style, Portability & HostAPI Checklist
- **Style rules (`bin/style_check`, `host/style_lint.h`):**
  - `bin/style_check` is run automatically by `make fastc`/`make check`/`make test-all`; `make lint` and `gate:style` run it directly. ManagerC's Linter lens shares the same `host/style_lint.h` rules.
  - Use Wellons short types (`u8..u64`, `i8..i64`, `f32`/`f64`, `b32`, `usize`, `isize`, `uptr`) — NO `size_t`/`ssize_t`/`uint32_t`/`long`.
  - Put a space after `,` in code (no `foo(a,b)`).
  - One statement per line outside `for (...)` headers (no `{ a(); b(); }`).
  - Keep libc headers/calls and POSIX/X11/OS headers quarantined inside OS/backend layer files (`host/os_linux.c`, `host/os_win32.c`, `host/backend_x11_gl.c`, `host/backend_win32_d3d11.c`, `host/audio.c`, `export/backend_wasm.c`, `export/freestanding.c`, `export/wasm-shim.c`).
- **Adding a new `HostAPI` service:** Register its pointers in `host_api_register_bounds()` + `HostApiBoundsSnap` (`host/jit_host.c` / `host/host_internal.h`), pad guest copies with `_bcheck_pad_*` guards (`host/guest.c`), and wire it in `export/main.c`.
- **Software rendering test mode:** Set `FASTC_SW_RENDER=1` to force pure-CPU software rendering on both Linux/FreeBSD (`XImage`) and Windows (`CreateDIBSection` GDI, works in Wine).
- Before handing off C/H edits, run `make test-all` (use `BASE=<starting-commit>` with `make check`/`make test-all` after commits) and review the repetition advisory output.

## Interactive sessions

`make fastc`; launch `tools/run-host.sh apps/demo` or `bin/fastc --app apps/demo --stdio`. Keep a persistent Host for app iteration; restart for platform changes, not guest edits. A controller holds ordinary stdin open. Replies use stdout; diagnostics stderr. EOF stops input, not the GUI; `host_stop` ends the session. There is no FIFO ownership/reopening, MCP, or UDP transport.

## Guest code
Use fastc.h and app_state.h. AppState is flat pointer-free C11 POD data. Export optional setup(App *, AppState *) and draw(App *, AppState *). No manual ABI size/version exports, globals for fonts, or microui initialization. Recursion is banned: always use iterative traversals with explicit bounded limits. UI helpers accept App * and return frame-scoped widget pointers. Host settings are separate from AppState. Setup is not rerun on hot reload. Check `include/fastc.h` for current limits. For UI and data display, follow Edward Tufte's *The Visual Display of Quantitative Information* (high data-ink ratio, minimal chrome/chartjunk, proportional visual encodings, direct labeling, and restrained purposeful color), and ensure dropdowns always preview live on hover.

## Inspect and iterate
- `reload [force]`: compile/migrate without restarting Host.
- `warnings`: clang diagnostics.
- `dump state`, `dump settings`, `dump input`: inspect before guessing.
- `dump layout text`: geometry before screenshot; `screenshot <absolute-path.png>` captures via the app.
- `input click 50 70; step 1; dump state`: ordered operations. Commands are plain text, replies END-terminated. Use semicolons for batching; `probe set` bodies contain C semicolons and are exempt.
- `usage probe`: Host-compiled observers; put each `probe set` on its own line and reinstall after reload.
- `guest_restart`: recovery; `status`: liveness and attempted/committed progress; `fault`: symbolized location, memory/signal analysis, source snippet, and module call stack for active crashes.

All transport commands funnel through host/cmd_core.c. Never duplicate dispatch in adapters. Commands and protocol help must stay synchronized. Unknown commands should provide discovery hints.
See [recovery limits](RECOVERY_CONTRACT.md). Process isolation is not a sandbox; replay cannot undo external effects.
