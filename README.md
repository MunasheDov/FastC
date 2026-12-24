# FastC

FastC is a fault-isolated C11 desktop application host, hot-reload runtime, widget toolkit, and standalone single-binary exporter targeting Linux, FreeBSD, Windows x64, and freestanding WebAssembly.

[Documentation index](docs/INDEX.md) · [Development workflow](docs/WORKFLOW.md) · [UI guide](docs/UI.md)

## Applets

Each applet lives under `apps/<name>/` with its own declarative `app.conf` manifest and documentation.

### [Music Player](apps/musicplayer/README.md)

Fast, lightweight desktop audio player with built-in WAV, FLAC, MP3, Ogg Vorbis, Opus, MIDI (with `.sf2`/`.sf3` SoundFont support), WebM, and M4A playback, drag-and-drop library/playlist management, non-destructive track trims, structured tag search, customizable columns, live-preview themes, in-app Quick Guide (`F1`/`?`), and built-in auto-updates.

- **[Download Latest Release](https://github.com/MunasheDov/FastC/releases)** (`musicplayer.exe` for Windows x64, `musicplayer` for Linux x64) · **[Features & Shortcuts →](apps/musicplayer/README.md)**

[![Music Player](docs/screenshots/musicplayer.png)](apps/musicplayer/README.md)

### Other Applets

| Applet | Directory | Targets | Description |
| :--- | :--- | :--- | :--- |
| **Music Player** | [`apps/musicplayer/`](apps/musicplayer/README.md) | Linux x64, Windows x64 | Zero-dependency desktop audio player (`release = true`) |
| **Treemap** | [`apps/treemap/`](apps/treemap/README.md) | Linux x64, Windows x64 | Fast disk treemap with previews, file operations, and agent control (`release = true`) |
| **ManagerC** | [`apps/managerc/`](apps/managerc/) | FastC Host | Project browser, codebase treemap, decision review IDE & self-hosted update server plugin |
| **Tetris** | [`apps/tetris/`](apps/tetris/) | Linux x64, Windows x64, WASM32 | Standalone & freestanding WebAssembly Tetris applet |
| **Examples** | [`apps/demo/`](apps/demo/), [`apps/controlpad/`](apps/controlpad/), [`apps/features/`](apps/features/) | FastC Host, Standalone | Minimal widget, hot-reload, and fault-recovery showcase applets |

## Repository Layout

```text
├── CMakeLists.txt           # Modular CMake + Ninja + CTest build (native, win64, wasm32)
├── CMakePresets.json        # Preset definitions (native, native-cc, win64, wasm32)
├── Makefile                 # Thin convenience wrapper over CMake & CTest presets
├── cmake/                   # Cross-toolchains, app.conf discovery, CTest suite registration
├── include/                 # Public C11 headers (App, UI, Widgets, Media, Updater, Base)
├── host/                    # Supervised runtime, X11/D3D11/CPU renderers, media & updater services
│   └── ui/                  # UI core and reusable widgets
├── export/                  # Zero-dependency standalone & freestanding WASM32 entrypoints
├── third_party/             # Vendored C libraries (audio codecs, libopus, OPL3, TSF, Monocypher, zstd, stb)
├── tools/                   # Native CLI utilities (fc_release, fc_update_server, fc_gates, gen_i18n, gen_musicplayer_icon, prof_dump, repetition, reuse, style_check)
├── plugins/                 # Shared ManagerC/Host plugins (applet_preview, update_server, recorder, host_control)
├── apps/                    # Applets & examples (each configured declaratively via app.conf)
│   ├── musicplayer/         #   Zero-latency desktop audio player (release = true)
│   ├── managerc/            #   Project browser, codebase treemap & decision review IDE
│   ├── tetris/              #   Standalone/WASM Tetris applet
│   └── demo|controlpad|features/
├── tests/                   # C unit tests, pixel-ink checks, headless UI & updater suites
├── scripts/                 # Check wrappers, portability checks, timing runner & release orchestrator
```

## Quick Start

### Prerequisites (Linux / Ubuntu)
```bash
sudo apt-get install clang lld cmake ninja-build pkg-config \
  libx11-dev libgl-dev libfreetype-dev mingw-w64 tcc libtcc-dev zstd
```

### Build & Run
```bash
# Build supervised host (bin/fastc) and CLI tools
cmake --preset native
cmake --build build/native --target fastc prof_dump fc_release fc_update_server -j$(nproc)

# Run an applet inside the hot-reloading host
./bin/fastc --app apps/musicplayer

# Export standalone zero-dependency binaries
make export APP=musicplayer       # -> bin/musicplayer
make export-win APP=musicplayer   # -> bin/musicplayer.exe (zero external DLLs)
make wasm APP=tetris              # -> bin/tetris.wasm
```

### Testing & Gates
```bash
make check                        # Build + style lint + repetition advisory + units + change-selected scenarios
make test                         # All units + all native scenarios
make test-all                     # Build + run all suites in parallel (logs test_timings.tsv, includes gates)
make test-platforms               # Rebuild and verify Linux + Win64 MusicPlayer exports + portability
ctest --preset native --no-tests=error -j$(nproc)  # Run via CTest directly (-L unit|integration|gate, -R <name>)
make lint                         # Direct C style & platform-boundary check (also run by make fastc/check)
make gate                         # Direct layout, stale, contracts, perf, clang, style & cross gates
```

## Adding & Releasing Applets

Each applet under `apps/<name>/` declares its metadata in `app.conf`:

```ini
name        = Music Player
category    = app
version     = 0.2.0
release     = true                 # Opt-in to automated GitHub Releases
targets     = linux-x64, win-x64   # Any subset of: linux-x64, win-x64, wasm, host
services    = media, updater       # Optional host services linked into standalone builds
test        = test-musicplayer     # Optional CTest target gated before publishing
description = Fast, zero-dependency desktop audio player
```

### Releases

Ordinary pushes do not run CI. Only on an explicit release request, bump Music Player's manifest version, commit, run `make test-all`, push main, then push the matching unused `musicplayer-v<version>` tag at that commit. **That tag publishes.** Actions → Music Player release → Run workflow is an unsigned packaging rehearsal only.

The [release job](.github/workflows/release.yml) needs the original `FC_UPDATE_SIGNING_KEY` secret, optional `FC_UPDATE_PRIMARY_URL`, and writable Actions contents permission. It verifies the previous signed channel and patch bases, builds single-executable Linux (glibc 2.17 ceiling) and Windows archives, and updates `musicplayer-latest`. After pushing the tag, run the zero-auth status watcher & post-publish verifier to confirm workflow completion, downloads, manifest sequence, and delta entries:

```sh
scripts/release_status.sh --app musicplayer --wait
```

(Uses GitHub's public REST API without requiring `gh auth login`; automatically uses `GH_TOKEN` or `gh auth token` when available.) Never replace the signing key to unblock a release.

Local build and packaging rehearsal (no publication):

```sh
scripts/release_ci.sh --publish --app musicplayer --repo MunasheDov/FastC --dry-run
```

Without `--dry-run`, the script publishes through `gh` (found on `PATH` or at `~/.local/bin/gh`), which must be authenticated with `gh auth login`.

See [docs/AUTO_UPDATER_GUIDE.md](docs/AUTO_UPDATER_GUIDE.md) for self-hosting and key management details, and [agent reference](docs/AGENTS.md) for the headless inspection and verification workflow.
