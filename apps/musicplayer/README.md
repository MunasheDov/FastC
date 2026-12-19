# Music Player

Fast, single-binary desktop audio player built on FastC with zero external runtime dependencies.

![Music Player](../../docs/screenshots/musicplayer.png)

## Download

Pre-built standalone binaries are published automatically on [GitHub Releases](https://github.com/MunasheDov/FastC/releases):

- **Windows x64:** `musicplayer.exe` (~800 KB single executable, zero external DLLs, D3D11 + CPU software rendering fallback)
- **Linux x64:** `musicplayer` (~930 KB single executable, OpenGL 3.3 + CPU software rendering fallback, ALSA/PipeWire + MPRIS2 media keys)

Existing installations update automatically via Ed25519-signed `zstd --patch-from` binary deltas (`Ctrl+P` → **Check for Updates / Settings**, or click the `v0.x.y` readout in the transport bar).

## Highlights

- **Built-in codecs (zero external DLLs):** WAV, FLAC, MP3, Ogg Vorbis, **Opus** (`.opus`, `.oga`, WebM `A_OPUS`, multichannel downmix via built-in Xiph `libopus`), OPL3 FM MIDI (`.mid`), WebM/Matroska, and MP4/M4A.
- **Fast two-phase directory scanning:** Instant UI listing backed by a persistent metadata cache (`meta.tsv`), live missing-file detection, and automatic relocation self-healing.
- **Dual-pane Library & Playlist:** Drag a folder onto the Library pane to switch directories, or drop folders/files onto the Playlist pane to queue them directly. Paint-add or paint-remove tracks by dragging across the transfer gutters (`→` / `×`).
- **Non-destructive per-track trim crops:** Drag the start/end handles on the scrubber (or mouse-wheel over them; hold `Shift` for fine precision) to skip intros/outros without touching the audio file.
- **Tag search & customizable columns:** Filter by filename or structured queries (`artist:`, `album:`, `title:`, `genre:`, `year:2000-2009`, `missing:artist`, `-negate`, or custom tag keys). Right-click any column header to show, hide, or resize any column, or switch column profiles live.
- **Restrained Tufte UI:** 4 live-preview themes, live-preview font scaling (`11 px`–`22 px`), full `Ctrl+Z` / `Ctrl+Y` undo/redo, and optional auto-play on launch (`Ctrl+P`).

## Keyboard Shortcuts

| Shortcut | Action |
| :--- | :--- |
| `Space` / `K` | Play / Pause |
| `Left` / `Right` | Seek `-5s` / `+5s` (`J` / `L` for `-10s` / `+10s`) |
| `Shift+P` / `Shift+N` | Previous / Next track |
| `R` / `S` / `M` | Cycle Repeat / Toggle Shuffle / Mute |
| `/` or `Ctrl+F` | Focus track filter |
| `Ctrl+O` | Open music folder |
| `Ctrl+P` | Command Palette (auto-play on launch, auto-crop, updates, sort, profiles) |
| `Ctrl+Z` / `Ctrl+Y` | Undo / Redo (playlist edits, crops, folder switches, column changes) |

## Build from Source

```bash
# Linux standalone -> bin/musicplayer
make export APP=musicplayer

# Windows x64 standalone -> bin/musicplayer.exe (requires mingw-w64)
make export-win APP=musicplayer

# Run inside the hot-reloading FastC host
./bin/fastc --app apps/musicplayer
```
