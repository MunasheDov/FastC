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
├── tools/                   # CLI utilities (fc_release, fc_update_server, prof_dump)
├── plugins/                 # Shared ManagerC/Host plugins (applet_preview, update_server, recorder, host_control)
├── apps/                    # Applets & examples (each configured declaratively via app.conf)
│   ├── musicplayer/         #   Zero-latency desktop audio player (release = true)
│   ├── managerc/            #   Project browser, codebase treemap & decision review IDE
│   ├── tetris/              #   Standalone/WASM Tetris applet
│   └── demo|controlpad|features/
├── tests/                   # C unit tests, pixel-ink checks, headless UI & updater suites
├── scripts/                 # Style linter, verification gates, timing runner & release orchestrator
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
make test-all                     # Build + run all suites in parallel (logs test_timings.tsv)
ctest --preset native --no-tests=error -j$(nproc)  # Run via CTest directly (-L unit|integration|gate, -R <name>)
make lint                         # C style & platform-boundary static checker
make gate                         # Layout, visual-effect, perf budget, clang & cross-target gates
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

### Local releases

GitHub hosts source and release assets; ordinary pushes do not build or publish. Only on an explicit release request, bump the app manifest version, commit, verify locally (`make test-all`), and push that exact commit to main. Confirm the remote default branch points to HEAD and the new version tag is unused. Check that `gh` is installed and authenticated and the original updater signing key is available locally. Never commit the key or silently replace it.

Local build and packaging rehearsal (no publication):

```sh
python3 scripts/release_ci.py --publish --app musicplayer --repo MunasheDov/FastC --dry-run
```

For publication replace `--dry-run` with `--key /path/to/original-signing.key` and supply `--primary-url` if configured. The local script builds Linux and Windows, runs app tests, packages archives, and publishes `<app>-v<version>` and the signed `<app>-latest` update channel. Verify the tag points to the tested commit, downloads and updater manifest. GitHub supplies source archives from the tag.

See [docs/AUTO_UPDATER_GUIDE.md](docs/AUTO_UPDATER_GUIDE.md) for self-hosting and key management details, and [agent reference](docs/AGENTS.md) for the headless inspection and verification workflow.
