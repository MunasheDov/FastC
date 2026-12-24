# FastC working rules

- Start with `git status --short`; inspect existing changes, stage only owned hunks and never fold unrelated work into automatic commits.
- Validate through headless Host/ctl, widget dumps and screenshots. Never open windows on the user's desktop unless explicitly requested.

## Checks and reuse

- **One check command:** run `make check` after edits. It builds the affected targets, runs the style linter, prints repetition advisories, and runs unit tests plus the change-selected native scenarios (`BASE=<commit>` selects the git baseline; default `HEAD`). Before handing off C/H edits run `make test-all` (full suite + gates + repetition advisory + `test_timings.tsv`). `make fastc` and native check builds also run the style linter during the build and fail with `path:line` details on violations.
- **Reuse lookup (before adding a feature or helper):** run `bin/reuse <scope> <terms...>` (for example `bin/reuse apps/musicplayer picker list scroll`; for UI work read [UI.md](docs/UI.md), run `find host/ui -type f`, and `bin/reuse host/ui vlist scroll`). `include/` is always searched; the scope is a directory or a file's parent; the top 10 lexical name matches print as `path:line: signature`. Inspect the closest implementation and a caller, reuse or extend the owner, or explain any mismatch. It misses macros and unusual declarations, so search call sites on a miss.
- **Style rules:** `bin/style_check` (also `make lint` / `gate:style`, and automatically in builds) reports `path:line` violations against a zero baseline. Use project short types (`u8..u64`, `i8..i64`, `f32`/`f64`, `b32`, `usize`, `isize`, `uptr`) — no `size_t`/`uint32_t`/`long`; put a space after commas; one statement per line; keep libc/POSIX/X11/OS dependencies in the platform layer files listed in [docs/AGENTS.md](docs/AGENTS.md).
- **Repetition advisory:** `make check` and `make test-all` run `bin/repetition check . --base "$BASE"` (default `HEAD`; `make repetition` runs only this step). Warnings identify new repeated token runs in changed/new C/H files. Review shared rules or data tables, or explain intentional independence rather than extracting helpers just to lower a score. `bin/repetition scan .` refreshes ManagerC's Repetition lens.
- No recursion. Bound non-event loops statically; cap input-driven work and ensure forward progress. Keep `AppState` pointer-free POD, widget pointers frame-local, and manual edits undoable. Never assume setup runs on reload.
- Release only on an explicit release bump/publish request: follow [releases](README.md#releases) and verify publication with `scripts/release_status.sh --app <app> --wait`. Ordinary pushes do not publish.

## Route by task

- [Agent reference](docs/AGENTS.md): builds, check/reuse stages, headless commands, gates, style and HostAPI checklist.
- [Workflow](docs/WORKFLOW.md): iterate with a persistent Host, inspect and replay. Check [recovery limits](docs/RECOVERY_CONTRACT.md).
- [Documentation index](docs/INDEX.md): applets, releases, architecture and research.
