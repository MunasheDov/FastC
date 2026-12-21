# FastC working rules

- Start with `git status --short`; inspect existing changes, stage only owned hunks and never fold unrelated work into automatic commits.
- Validate through headless Host/ctl, widget dumps and screenshots. Never open windows on the user's desktop unless explicitly requested.

- Before adding features or helpers, run `python3 scripts/reuse.py <scope> <terms...>`. Inspect the closest implementation and a caller. Reuse or extend the owner; explain any mismatch. Search call sites on a miss.
- **Before any UI work**, read [UI.md](docs/UI.md), run `find host/ui -type f` and `python3 scripts/reuse.py host/ui vlist scroll` (replace terms), then inspect the implementation and a caller. Use restrained, directly labeled visuals and live dropdown previews with cancel rollback.
- No recursion. Bound non-event loops statically; cap input-driven work and ensure forward progress. Use project types, one statement per line, and keep libc/OS dependencies in platform layers.
- Keep `AppState` pointer-free POD, widget pointers frame-local, and manual edits undoable. Never assume setup runs on reload.
- Run relevant tests and `make test-all` for code changes. Before handing off C/H edits run `make repetition` and review new pairs.

- Release only on an explicit release bump/publish request: follow [releases](README.md#releases). Ordinary pushes do not publish.

## Route by task

- [Agent reference](docs/AGENTS.md): builds, exports, headless commands, gates, style and HostAPI checklist.
- [Workflow](docs/WORKFLOW.md): iterate with a persistent Host, inspect and replay. Check [recovery limits](docs/RECOVERY_CONTRACT.md).
- [Documentation index](docs/INDEX.md): applets, releases, architecture and research.
