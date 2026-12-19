# FastC

FastC is a fault-isolated C11 desktop application host, hot-reload runtime, widget toolkit, and standalone single-binary exporter targeting Linux, FreeBSD, Windows x64, and freestanding WebAssembly.

## Repository Layout

```text
├── CMakeLists.txt           # Modular CMake + Ninja + CTest build (native, win64, wasm32)
├── CMakePresets.json        # Preset definitions (native, native-cc, win64, wasm32)
├── Makefile                 # Thin convenience wrapper over CMake & CTest presets
├── cmake/                   # Cross-toolchains, app.conf discovery, CTest suite registration
├── include/                 # Public C11 headers (App, UI, Widgets, Media, Updater, Base)
├── host/                    # Supervised runtime, X11/D3D11/CPU renderers, media & updater services
├── export/                  # Zero-dependency standalone & freestanding WASM32 entrypoints
├── third_party/             # Vendored C libraries (audio codecs, OPL3, Monocypher, zstd, stb, Unravel)
├── tools/                   # CLI utilities (fc_release, fc_update_server, prof_dump)
├── plugins/                 # Shared ManagerC/Host plugins (applet_preview, update_server, recorder, host_control)
├── apps/                    # Applets & examples (each configured declaratively via app.conf)
│   ├── musicplayer/         #   Zero-latency desktop audio player (release = true)
│   ├── managerc/            #   Project browser, codebase treemap & decision review IDE
│   ├── tetris/              #   Standalone/WASM Tetris applet
│   └── demo|controlpad|features/
├── tests/                   # C unit tests, pixel-ink checks, headless UI & updater suites
├── scripts/                 # Style linter, verification gates, timing runner & release orchestrator
└── .github/workflows/       # CI (ci.yml) & automatic per-applet releases (release.yml)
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
make test-all                     # Build + run all 22 suites in parallel (logs test_timings.tsv)
ctest --preset native -j$(nproc)  # Run via CTest directly (-L unit|integration|gate, -R <name>)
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

### Automated Per-Applet GitHub Releases
- Pushing a `version =` bump in any `apps/<name>/app.conf` with `release = true` (or pushing tag `<name>-v<version>`, or triggering **Release Applets** manually) automatically builds, tests, signs, and publishes:
  1. An immutable release `<name>-v<version>` with downloadable binaries and manifest.
  2. A rolling channel release `<name>-latest` serving `<name>-manifest.txt`, `.zst` payloads, and `zstd --patch-from` deltas at a permanent, collision-free URL:
     `https://github.com/<owner>/<repo>/releases/download/<name>-latest/<name>-manifest.txt`
- **GitHub Actions Secrets (optional):**
  - `FC_UPDATE_SIGNING_KEY`: contents of `~/.config/fastc/update_signing.key` (from `./bin/fc_release keygen`) to enable Ed25519-signed delta releases.
  - `FC_UPDATE_PRIMARY_URL`: optional self-hosted primary manifest URL (GitHub automatically becomes `UPDATE_FALLBACK_URL`).

See [docs/AUTO_UPDATER_GUIDE.md](docs/AUTO_UPDATER_GUIDE.md) for self-hosting and key management details, and [AGENTS.md](AGENTS.md) for the headless inspection and verification workflow.
