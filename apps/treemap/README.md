# Treemap

Fast standalone disk treemap with previews, file management, and an agent control interface. Built as a single executable for Linux x64 and Windows x64 (`linux-x64`, `win-x64`).

- **Treemap:** squarified layout over a background directory index (up to 250k entries, 64 levels deep), bounded and coalesced scanning, no filesystem I/O on the draw thread. Toolbar dropdowns for Color lens and Tile area metric are live-preview widgets: hover or arrow through options to preview the treemap, Enter/click commits, Esc reverts. Tile area metrics are Bytes, File count, and Line count; the background lens scan matches ManagerC's project scanner (1 MiB per-file read, first-4-KiB NUL binary probe, line counts, native style lint, import coupling, and `.fastc-repetition.tsv`), bounded to 65,536 files and 128 MiB total read, and tiles fall back to equal placeholder weights with a `counting lines...` readout until the scan publishes. The Options modal (gear / Ctrl+,) exposes theme, lens, metric, preview panel, animation speed, and trash management; F1 opens the shortcut sheet.
- **Navigation:** click a file tile to open the viewer; click a folder header (or double-click the folder wrapper area) to zoom into that folder; use mouse Back / Alt+Left / Esc to return. The chevron **Up** button beside the path (or `Alt+Up`, or palette `Go to parent folder`) leaves a zoom level, and at the root opens its physical parent folder (disabled at a filesystem root). Clicking a child file inside a folder opens the file, matching the original treemap. Breadcrumbs and Back/Forward history preserve zoom. Folder wrappers use depth-tinted body/header/border colors, rank-based hues in the Directory lens, and headers labelled with their metric (or dirty count in the Git diff lens); file tiles show ellipsized names and metric/percentage or `+add / -del` Git labels.
- **Preview (optional):** `Preview` toggles a right-hand panel. Hover a tile for a moment or select it with the keyboard to preview. Clicking inside the panel expands it full-window; Back returns to the treemap.
- **Preview kinds:** text with C-family syntax highlighting (more languages can be added as lexer providers), Git diff against `HEAD` when the Git diff lens is active, images (PNG/JPEG/BMP/GIF; decoded off-thread), executable/binary summaries (ELF, PE, scripts) with hex and strings, and directory summaries.
- **Search:** `/` or `Ctrl+F` opens find over visible tiles. Enter with one match opens it; Enter with several matches opens the command palette pre-filled with the search so it can be refined. `Ctrl+P`/`Ctrl+K` opens Quick Open / command mode (`>` prefix lists commands such as lens switches, rename, move, trash, undo/redo, rescan, empty trash).
- **Launch and recents:** on launch the app opens the last folder you used — including the folder you zoomed into — or the current working directory if it has never opened one before (`--root <folder>` or a positional folder overrides this). If neither can be opened it shows a start screen listing pinned and recent folders; pin/unpin the current root from the toolbar, context menu, or palette. The toolbar pin button highlights and shows a `Pinned`/`Unpinned` toast; pinned and recent folders also appear in the command palette (`Pinned folder: ...`, `Recent folder: ...`), and relative pins from the context menu resolve to absolute paths so they open from any root. The start screen path box is prefilled with the current working directory; **Open** opens it (or the typed path), and **Browse...** picks a folder. Toolbar/crumb/`Ctrl+O`/palette **Open folder** uses the native system folder dialog when one is available (Windows file dialog; `zenity`, `kdialog` or `yad` on Linux); otherwise it opens the built-in folder browser with a `..` parent button, path box, live scrollable subfolder list (arrows, Page Up/Down, Home/End, Tab or click to enter, wheel), folder/file counts, and Cancel/Open folder actions. Paths accept absolute, current-root-relative, or `~/` forms; Ctrl+U clears the field. State is stored under the app state directory (`treemap/settings.bin`).
- **File operations:** context menu (right click a tile) for Rename, Move to folder, Move to Trash, Delete permanently, Preview, Run executable (for executable files), and folder pinning. Moves/renames never overwrite. Delete defaults to an app-managed trash with persisted undo/redo; permanent deletion requires explicit confirmation. `Ctrl+Z` / `Ctrl+Y` undo/redo the most recent action: view/setting edits (lens, metric, theme, preview panel, hidden paths, options, text edits) or file operations, whichever happened last. Mouse Back and Forward only navigate viewer/zoom history and never undo settings.
- **Executables:** double-click an executable in the preview (or use Run) to launch it detached in its own session with its folder as working directory. Single clicks never launch.
- **Animation:** layout changes fade/shrink deleted tiles and grow new tiles, with bounded work (512 animated tiles max); disable or tune speed with `anim_speed_pct` in the persisted settings or the palette's animation toggle.
- **Lenses:** All eight ManagerC lenses are color-matched to the original plugin: File type (built-in Oklch hue defaults for source/document/config extensions, stable-hue fallback, content-binary luminance), Directory (rank and sub-depth hues with original base lightness/chroma), Activity heat and Recency (original 65-bucket ramps and Git commit/age calculations), Git diff (original status palette, added/untracked magnitude colors and diff style options), Coupling (import graph fan-in/fan-out `score = in*2 + out` on the original coupling ramp), Linter (native `style_check` rule counts with unchecked/clean/excluded/OS-layer/accepted status colors and lint ramp), and Repetition (validated root `.fastc-repetition.tsv` rows on the coupling ramp). Folder wrappers carry the original Directory, Git-dirty, Linter, and Repetition tints; labels show the original lens sublabels (`N dirty`, `tokens/total`, `N lint`, `isolated` / `in · out`, commits/age, `+add / -del`). The index mirrors the original tree filtering: hidden directories (leading `.`), symlinks, and the root `.fastc-repetition.tsv` are excluded, and children are sorted directories-first alphabetically.
- **Git lens:** Git diff stays selectable everywhere. Inside a repository, working-tree status and `git diff --numstat` feed per-file modified/added/untracked/conflict colors, folder dirty badges, `+add / -del` labels, and the readout/git status bar. Outside a repository (or without `git`) a notice bar is shown and Git lenses render neutral. Options (and the palette) include diff style (Intensity/Magnitude/Diverging), log-scale magnitude, intensity, mid hue, mid chroma, and chroma boost.
- **Hidden paths and wrappers:** `Folders` and `Bins` checkboxes in the toolbar match the original treemap toggles (flat file tiles; the `Bins` checkbox hides content-detected binaries and executable files — executable bit on Linux or `.exe`/`.bat`/`.cmd`/`.com` on Windows — in the Bytes metric, while non-Bytes metrics always exclude content-detected binaries; text executables such as scripts keep their line counts in Line count mode). `H` hides the hovered or selected file/folder and `Shift+H` hides its parent folder; the right-click menu adds `Hide <name> (H)` and `Hide folder <name>` for files. A `Hidden (N)` toolbar button toggles a popover listing hidden paths as chips (folder/file colored, with names and `×`; wheel-scrolls when there are more than ten) with `Show all`. The palette mirrors the original Filter commands: `Filter: Hide Current File`, `Filter: Hide Current Folder` (hides the zoomed folder and returns to its parent), `Filter: Show All Hidden Items`, and one `Filter: Unhide <name>` entry per hidden path. Hiding and unhiding are undoable with `Ctrl+Z` / `Ctrl+Y`; hidden paths and Folders/Bins state persist per root. A bottom readout bar shows hovered path/metric/percentage/Git detail, total file count and size, and a `git:<branch>` clean/dirty summary.

## Build and run

```sh
make export APP=treemap          # -> bin/treemap
make export-win APP=treemap      # -> bin/treemap.exe
./bin/treemap [--root <folder>]  # opens the UI; a positional folder works too
```

`--headless --stdio` runs without opening a window and serves the same newline/JSON command loop on stdin/stdout. `--no-ctl` disables the local socket; `--ctl-socket <path>` overrides its location (default `<state>/treemap/ctl.sock`).

## Agent control

Requests are one text line each; responses are one JSON object per line. The local socket is user-only (`0600`). Read queries are answered directly from the in-memory index without touching the filesystem. Mutations run on the file-ops worker, are journaled/undoable, and trigger a rescan when complete.

```sh
./bin/treemap ctl status
./bin/treemap ctl sizes src --limit 20 --sort bytes
./bin/treemap ctl top --files --limit 10
./bin/treemap ctl stat path/to/file
./bin/treemap ctl search config --limit 25
./bin/treemap ctl stats --under src
./bin/treemap ctl open src/main.c
./bin/treemap ctl move old.txt archive
./bin/treemap ctl delete build/out.log     # moves to trash; add --permanent for permanent delete
./bin/treemap ctl undo
./bin/treemap ctl quit
```

One-shot queries without a running UI (scans the root, answers, exits):

```sh
./bin/treemap query --root . top --files --limit 10
./bin/treemap query --root . sizes src --limit 20
./bin/treemap query --root . stats
```

`treemap ctl` honours `FASTC_TREEMAP_CTL_SOCK` to target a non-default socket. UI commands (`open`, `zoom`, `selection`, `lens`, `metric bytes|files|lines`, `preview on|off|<path>`, `root <dir>`, `pin`, `unpin`, `show`, `back`, and synthetic input `hover <x> <y>`, `click <x> <y>`, `rclick <x> <y>`, `mouseback`, `mouseforward`, `type <text>`, `key <name>` with `ctrl+`/`shift+`/`alt+` prefixes such as `ctrl+z`) are queued or injected through the same input pipeline as real input; host queries (`status`, `sizes`, `children`, `top`, `stat`, `search`, `stats`, `read`, `op`, `rescan`) are served immediately. Mutating commands: `move <src> <dst-dir>`, `rename <path> <new-name>`, `delete [--permanent] <path>`, `mkdir <path>`, `launch <path>`, `undo`, `redo`, `empty-trash`.

Response fields always include `ok`, and query responses include `root`, `generation`, `scanning`, and `truncated`. Status responses also include `line_ready`, `line_running`, `tile_count`, `pinned`, `fav_count`, `recent_count`, and `ui_git_repo` for the current metric, layout, folder lists and app-side Git state. Results are capped (default 25, maximum 1000 items, 256 KiB per response); use `--offset`/`--limit` for paging. Paths are relative to the open root and are checked to remain inside it; symlinks are operated on as links.

## Limits and notes

- Index caps: 250,000 nodes, 12 MiB of names, depth 64, 8,192 children per directory. Exceeding a cap sets `truncated` and shows it in control responses; scanning never blocks the UI. The built-in folder browser scans up to 4,096 entries per folder and lists up to 128 matching subfolders; hidden names starting with `.` are skipped.
- Preview text is capped at 1 MiB (truncated notice shown), diffs at 1 MiB, images at 64 MiB / 40 MP / 16,384 px, binary sample 256 KiB, hex 64 KiB, strings 32 KiB.
- Direct changes to the open root are detected by a bounded 300 ms stamp check and rescanned automatically; deeper external changes are picked up by Rescan (toolbar, `r`, palette, `treemap ctl rescan`). File operations performed through the app or agent rescan automatically. Mutations are also appended to `<state>/treemap/audit.log` (rotated at 1 MiB).
- Git diff preview is read-only (`git diff HEAD`); staging/editing is out of scope. Git detection also works in one-shot `query --root DIR status`, from subdirectories of a repository, and while zoomed into a nested repository inside the open root (Git's repo-relative paths are mapped onto the open root, and the current zoom folder is persisted as the next launch directory). Working-tree changes are polled off-thread while a repository is open (bounded periodic `git status`/diff/log refresh, plus a rescan when the snapshot changes), so Git lenses and lens metrics update live without pressing Rescan.
- Inside a Git repository, Activity heat and Recency use per-file commit counts and last-commit ages from a bounded `git log` sample; outside a repository they render flat. Coupling, Linter, and Repetition use the lens scan above and match the original lens palettes/wrappers; Repetition stays neutral (sunken) until a valid `.fastc-repetition.tsv` report exists.
- `release = true` in `app.conf` makes the app eligible for the release workflow (`treemap-v<version>` tag); publishing only happens on an explicit release request.
