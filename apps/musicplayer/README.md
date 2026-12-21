# Music Player

A fast, lightweight desktop music player for Windows and Linux.

![Music Player](../../docs/screenshots/musicplayer.png)

## Source map

`app.c` initializes state and orchestrates one frame. Its private headers compile together for both live editing and standalone builds; they are not independently loaded plugins. Keep declarations before callers. `mp_frame.h` prepares the stack-local frame and handles input; `mp_library.h`, `mp_playlist.h`, `mp_transport.h`, then `mp_frame_end.h` consume it in order. Finalize scrubber visuals after transport actions.

- `mp_presentation.h`, `mp_columns.h`: labels, formatting, column profiles, menus and tooltips.
- `mp_actions.h`, `mp_palette.h`: shortcuts, command dispatch and search UI.
- `mp_overlays.h`, `mp_waveform.h`: custom rendering and drag feedback.
- `mp_pickers.h`, `mp_soundfonts.h`: browsing and MIDI selection. Native [media queries](../../host/media_queries.c) own ranking, extra-tag lookup and row calculations via `MediaAPI`.
- `mp_help.h`, `mp_options.h`, `mp_updater.h`: dialogs. Keep UI state here; external operations belong to services.

Consider a standalone waveform analysis plugin only if it needs independent caching or reload. The current drawing code depends on frame-local data and does not warrant its own plugin lifecycle.

## Download

Grab the latest standalone executable from [GitHub Releases](https://github.com/MunasheDov/FastC/releases) (`musicplayer.exe` for Windows, `musicplayer` for Linux). No installer or extra files are required.

Once installed, the player can update itself from the version readout in the bottom bar or through the Command Palette (`Ctrl+P`).

## What You Can Do

- **Supported formats:** WAV, FLAC, MP3, Ogg Vorbis, Opus, MIDI (`.mid`), WebM, and MP4/M4A.
- **Drag and drop:** Drop a folder onto the Library to switch your music directory, or drop folders and songs onto the Playlist to queue them directly. Dropping individual songs onto the Library pins them alongside your current folder without moving files; you can remove pinned songs later with `×` or `Delete` (your files on disk are never touched). Non-audio files in dropped folders are skipped automatically.
- **Single-window handoff:** Double-clicking a song or passing files/folders on the command line while Music Player is already open hands them to that window, queues them in the Playlist, plays the first one and brings the window forward (undoable with `Ctrl+Z`). Use `--new-instance` to force a separate window.
- **Fast playlist editing:** Drag across the transfer arrows (`→`) or remove buttons (`×`) to add or remove multiple tracks in one stroke. Drag rows inside the Playlist to reorder them.
- **Non-destructive track trims:** Hover the scrubber to reveal the waveform and drag the start or end handles to skip intros and outros without modifying the audio file. You can also press `I` and `O` during playback to set the trim points, use the scroll wheel over a handle, or hold `Shift` for fine adjustments.
- **Tag search and columns:** Press `/` or `Ctrl+F` to filter by filename or tag queries such as `artist:`, `album:`, `title:`, `genre:`, `year:2000-2009`, `missing:artist`, or `-term` to exclude matches. Right-click any column header to show, hide, or resize columns, or switch column profiles from the top bar.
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
