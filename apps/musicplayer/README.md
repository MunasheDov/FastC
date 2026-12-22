# Music Player

A fast, lightweight desktop music player for Windows and Linux.

![Music Player](../../docs/screenshots/musicplayer.png)

## Source map

`app.c` initializes state and orchestrates one frame. Its private headers compile together for both live editing and standalone builds; they are not independently loaded plugins. Keep declarations before callers. `mp_frame.h` prepares the stack-local frame and handles input; `mp_library.h`, `mp_playlist.h`, `mp_transport.h`, then `mp_frame_end.h` consume it in order. Finalize scrubber visuals after transport actions.

- `mp_presentation.h`, `mp_columns.h`: labels, formatting, column profiles, menus and tooltips.
- `mp_context.h`: song right-click menu, track details modal, and detail formatting.
- `mp_actions.h`, `mp_palette.h`: shortcuts, command dispatch and search UI.
- `mp_overlays.h`, `mp_waveform.h`: custom rendering and drag feedback.
- `mp_pickers.h`, `mp_soundfonts.h`: browsing and MIDI selection. Native [media queries](../../host/media_queries.c) own ranking, extra-tag lookup and row calculations via `MediaAPI`.
- `mp_help.h`, `mp_options.h`, `mp_updater.h`: dialogs. Keep UI state here; external operations belong to services.

Consider a standalone waveform analysis plugin only if it needs independent caching or reload. The current drawing code depends on frame-local data and does not warrant its own plugin lifecycle.

## Media undo

`mp_presentation.h` records a media action by pushing the old `AppState.media_undo_cursor` and advancing it once. Pair one such advance with one Host snapshot, not one per row in a gesture. In [media.c](../../host/media.c), groups nest: the outermost end records one snapshot for a dirty group and none for an unchanged group. A playback change promotes the group to playback. Crossing a playback step restores transport state; structural edits can keep an unchanged track playing.

`mp_frame.h` sends a cursor restored by Ctrl+Z/Y to `sync_undo_cursor` and picks up Host-originated advances. `MediaView.undo_cursor` and `undo_max` are **sequence numbers**, not array indices. [media_state.c](../../host/media_state.c) starts at sequence zero, evicts old snapshots without renumbering, and discards redo on a new edit, reusing the next sequence. Sync prefers an exact match, then the greatest retained sequence no higher than requested. With no such match, a nonpositive request selects the oldest snapshot; a positive request leaves history unchanged.

Use `dump undo` ([cmd_core.c](../../host/cmd_core.c)) to inspect up to 32 committed Host snapshots around the current entry without changing playback. `cursor` is the zero-based retained index; compare `seq` with `dump state media_undo_cursor`. `count` includes redo, and `first` and `shown` describe the returned window. Each row lists the step kind, playlist and crop counts, track presence and saved track hash. Empty history reports `cursor=-1 seq=-1`.

## Download

Grab the latest standalone executable from [GitHub Releases](https://github.com/MunasheDov/FastC/releases) (`musicplayer.exe` for Windows, `musicplayer` for Linux). No installer or extra files are required.

Once installed, the player can update itself from the version readout in the bottom bar or through the Command Palette (`Ctrl+P`).

## What You Can Do

- **Supported formats:** WAV, FLAC, MP3, Ogg Vorbis, Opus, MIDI (`.mid`), WebM, and MP4/M4A.
- **Drag and drop:** Drop a folder onto the Library to switch your music directory, or drop folders and songs onto the Playlist to queue them directly. Dropping individual songs onto the Library pins them alongside your current folder without moving files; you can remove pinned songs later with `×` or `Delete` (your files on disk are never touched). Non-audio files in dropped folders are skipped automatically.
- **Single-window handoff:** Double-clicking a song or passing files/folders on the command line while Music Player is already open hands them to that window, queues them in the Playlist, plays the first one and brings the window forward (undoable with `Ctrl+Z`). Use `--new-instance` to force a separate window.
- **Fast playlist editing:** Drag across the transfer arrows (`→`) or remove buttons (`×`) to add or remove multiple tracks in one stroke. Drag rows inside the Playlist to reorder them.
- **Non-destructive track trims:** Hover the scrubber to reveal the waveform and drag the start or end handles to skip intros and outros without modifying the audio file. You can also press `I` and `O` during playback to set the trim points, use the scroll wheel over a handle, or hold `Shift` for fine adjustments.
- **Tag search and columns:** Press `/` or `Ctrl+F` to filter by filename or tag queries such as `artist:`, `album:`, `title:`, `genre:`, `year:2000-2009`, `missing:artist`, or `-term` to exclude matches. Right-click any column header to show, hide, or resize columns, or switch column profiles from the top bar. Right-click any song in the Library or Playlist to reveal it in your file manager or view its full details (values are selectable and copyable); menus and details follow your font size and scroll when they overflow.
- **MIDI SoundFonts:** MIDI tracks play out of the box and also support custom `.sf2` and `.sf3` SoundFonts. Drop a SoundFont anywhere onto the window to add it, or use the SoundFont picker in the bottom bar while a MIDI track is loaded to choose a SoundFont for that song or set a global default. Press `Ctrl+F` inside the SoundFonts window to search, or remove any SoundFont from the list with `×` or `Delete`.
- **Automatic cleanup and undo:** If songs are moved or deleted on disk, missing entries are flagged and automatically heal if moved back into your music folder. Almost every change—playlist edits, folder switches, trims, column changes, and removals—can be undone and redone with `Ctrl+Z` and `Ctrl+Y`.

## Keyboard Shortcuts

Press `F1` or `?` at any time in the app to open the Quick Guide.

| Shortcut | Action |
| :--- | :--- |
| `Space` / `K` | Play or pause |
| `Left` / `Right` | Seek 5 seconds (`J` / `L` for 10 seconds) |
| `Shift+P` / `Shift+N` | Previous or next track |
| `Up` / `Down` | Volume (`M` to mute) |
| `I` / `O` | Set trim start or end point |
| `R` / `S` | Cycle repeat mode / toggle shuffle |
| `/` or `Ctrl+F` | Search songs (or SoundFonts when that window is open) |
| `Ctrl+O` | Open music folder |
| `Ctrl+P` | Command Palette (all actions and settings) |
| `Ctrl+Z` / `Ctrl+Y` | Undo or redo |
| `F1` / `?` | Toggle Quick Guide |

## Build from Source

```bash
# Linux standalone -> bin/musicplayer
make export APP=musicplayer

# Windows x64 standalone -> bin/musicplayer.exe
make export-win APP=musicplayer

# Run inside the FastC host
./bin/fastc --app apps/musicplayer
```

## Localization and assets

`locales.csv` is the spreadsheet-friendly translation matrix (first row is
`key,<locale>...`, second row `@lang_name`). `bin/gen_i18n --csv
apps/musicplayer/locales.csv --bin apps/musicplayer/mp_i18n.fcbin --ids
apps/musicplayer/mp_i18n_ids.h --prefix Mp` regenerates the packed FCI1 catalog
and the enum-only ID header; add `--check` to verify they are up to date (CTest
`test-musicplayer-i18n` does this). `mp_i18n.h` is the handwritten thin lookup
wrapper over `include/fc_i18n.h`; it reads bytes through the HostAPI asset
service, so app source contains no generated string tables.

`icon.ico` is the canonical Windows resource icon (`icon.rc` embeds it).
`icon_rgba.bin` is the packed ICN1 ARGB blob for X11/FreeBSD. Both are
generated by `bin/gen_musicplayer_icon` (`--check` verifies them; CTest
`test-musicplayer-icon` does this). Standalone
exports embed these binary files with generated `.S` `.incbin` shims and the
handwritten `include/fc_icon.h` decoder; the editable Guest reads
`mp_i18n.fcbin` from the app directory through HostAPI `asset_get`.
