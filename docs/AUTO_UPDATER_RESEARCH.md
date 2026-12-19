# Auto-Updater Research & Architecture (`Milestone 12`)

This document audits the original `/home/munashe/Projects/ManagerC` auto-updater, surveys modern and uncommon software update mechanisms (security/trust, binary delta & chunk protocols, zero-dep HTTPS transport, atomic swap & anti-crash-loop rollback), and recommends a concrete architecture for FastC (`bin/fastc` / ManagerC and standalone exports such as `bin/musicplayer.exe`).

---

## 1. Context: FastC Targets & Constraints

Current FastC shipping artifacts span two distinct size classes:

| Target | Current Size | Runtime / Deps | Update Profile |
| :--- | ---: | :--- | :--- |
| `bin/demo-standalone`, `bin/tetris-standalone` | `140–188 KB` | Single binary, zero external DLLs | Tiny single file; compressed full download is ~65–90 KB |
| `bin/musicplayer.exe` / `bin/musicplayer-standalone` | `432 KB` / `481 KB` | Single binary, built-in OS DLLs only (`d3d11`, `dxgi`, `user32`, `shell32`, `ole32`, `gdi32`) | Small single file; zstd-compressed full download is ~180–220 KB |
| `bin/fastc` (Host + `libtcc` + ManagerC + plugins) | `3.3 MB` (+ optional `.so` plugins) | Host executable + optional sidecar apps/plugins | Medium binary / multi-file bundle where delta/chunk patching pays off (70–95% bandwidth savings) |

Hard engineering constraints across the FastC codebase:
- **Zero recursion** (`AGENTS.md`): all parsers (manifest, JSON, patch application) must be strictly iterative with explicit bounds.
- **No external runtime DLLs** on Windows (`musicplayer.exe` must stay a single self-contained `.exe`) and minimal binary-size / RAM impact (`musicplayer.exe` idles at ~7 MB minimized).
- **OS boundary & lint hygiene** (`make lint` `0/0`): Win32/POSIX headers and libc calls stay strictly inside `host/os_*.c` and `third_party/`; all paths are UTF-8 (converted to UTF-16 `W` APIs at the Win32 boundary).
- **Optional platform service**: follows the `media_*` pattern in `export/main.c` (`FASTC_EXPORT_UPDATER` on Win32 / weak symbols on POSIX), so apps that don't opt in pay **0 KB**.

---

## 2. Audit of Original `/home/munashe/Projects/ManagerC` Auto-Updater

Inspected files:
- `/home/munashe/Projects/ManagerC/src/viewer/updater.cpp` (1,247 lines, adapted from Prospero)
- `/home/munashe/Projects/ManagerC/.github/workflows/release.yml` (184 lines)
- `/home/munashe/Projects/ManagerC/include/os_proc.h` (66 lines)
- Integration sites: `Makefile` (`MC_VERSION`), `src/viewer/viewer_state.h`, `src/viewer/work_pool.h` (`WORK_LANE_UPDATE`), `src/viewer/main.cpp`, `src/viewer/panels.cpp`, `src/viewer/command_palette.cpp`.

### 2.1 How It Worked
1. **Background check** (`WORK_LANE_UPDATE` in `WorkPool`): runs `curl -fsSL` against `https://api.github.com/repos/MunasheDov/ManagerC/releases?per_page=10`, parses the response with an internal C++ `JsonParser`, skips drafts/prereleases, finds the highest `vMAJOR.MINOR.PATCH` newer than `MC_VERSION`, and aggregates release notes across all skipped versions.
2. **Download & progress**: downloads the raw platform binary (`ManagerC.exe` or `ManagerC-linux-x86_64`) and `SHA256SUMS.txt` into `<config_dir>/update/`, dumping HTTP headers via `curl -D download.hdr` to read `Content-Length` and polling `fs::file_size()` every 80 ms on a side thread for progress %.
3. **Verification**: checks magic bytes (`MZ` on Win32, `\x7fELF` on Linux) and verifies SHA-256 (built-in pure-C FIPS 180-4 SHA-256) against `SHA256SUMS.txt`.
4. **Swap & relaunch**:
   - Moves the running executable to `<exe>.old` (`MoveFileExA` on Win32, `fs::rename` on Linux), then **copies bytes** (`copy_file_bytes`) from `<config_dir>/update/<asset>` into `<exe>` (because `<config_dir>` and `<exe>` may be on different filesystems), rolls back `<exe>.old` on copy failure, and `chmod 0755` on Linux.
   - On exit (`viewer_updater_relaunch_if_ready`), spawns a detached shell with a hard-coded sleep:
     - Win32: `cmd.exe /c ping -n 2 127.0.0.1 >nul & start "" "<exe>"`
     - Linux: `/bin/sh -c 'sleep 1; exec "$1"' _ "<exe>"`
   - Deletes `<exe>.old` on the next startup.
5. **Testability hooks**: `MANAGERC_FAKE_VERSION`, `MANAGERC_UPDATE_URL`, and `MC_NO_UPDATE_CHECK` environment variables allow deterministic offline testing.
6. **Release CI (`.github/workflows/release.yml`)**: builds Linux + MinGW Win64, smoke-tests Win64 natively on `windows-latest`, runs `sha256sum ManagerC* > SHA256SUMS.txt`, and publishes to GitHub Releases.

### 2.2 What Worked Well (Keep)
- **Non-blocking UX flow**: async check on startup (with `no-update-check` opt-out), quiet banner/button when an update is available, aggregated multi-version changelog notes, user-triggered download with progress + cancel, and explicit restart-to-apply.
- **Zero static TLS/OpenSSL bloat**: avoided bundling OpenSSL/libcurl statically into the binary.
- **Deterministic test overrides**: fake version + local URL env overrides made update logic testable without hitting live GitHub.
- **Built-in SHA-256 & magic validation**: zero external hashing dependencies.

### 2.3 Concrete Security, Reliability & Portability Weaknesses (Fix in FastC)

| # | Area | Weakness in Original `updater.cpp` | Impact / Risk |
| :-: | :--- | :--- | :--- |
| 1 | **Trust / Signatures** | No cryptographic signature at all. Relies solely on TLS + an unsigned `SHA256SUMS.txt` hosted on the exact same GitHub Release — and **silently skips SHA-256 verification** if `SHA256SUMS.txt` fails to fetch (`if (have_sums)`). | Compromised GitHub token/release, CDN tamper, or corporate MITM yields arbitrary code execution. No protection against **rollback** (serving an older vulnerable version), **freeze** (replaying stale metadata forever), or **mix-and-match** attacks. |
| 2 | **Transport / PATH hijack** | Shells out to unqualified `"curl"` via `PATH` (`os_proc_run`). | On Windows, a `curl.exe` placed in the app dir or `PATH` hijacks execution; minimal Linux containers/distros may lack `curl`; no native HTTP Range batching or WinINet/WinHTTP proxy/auth integration; repeated process spawns. |
| 3 | **ANSI Win32 APIs** | Uses `GetModuleFileNameA`, `MoveFileExA`, `CreateProcessA`. | Breaks completely when installed under non-ASCII/CJK/Cyrillic Windows user paths (FastC mandates UTF-8↔UTF-16 `W` APIs everywhere). |
| 4 | **Non-atomic install** | Downloads to `<config_dir>/update/` then runs `copy_file_bytes()` into the install directory after moving `<exe>` to `<exe>.old`. | Power loss, disk-full, or Windows Defender locking the file mid-copy leaves a half-written/corrupt executable instead of a same-filesystem atomic rename. |
| 5 | **Fragile relaunch & injection** | Win32 runs `cmd.exe /c ping -n 2 127.0.0.1 >nul & start "" "<exe>"`; Linux runs `/bin/sh -c 'sleep 1; exec "$1"'`. | Command injection if `<exe>` contains `&`, `^`, `%`, or `"` on Windows; relies on `cmd.exe`; arbitrary 1-second sleep races on slow machines and delays fast machines instead of direct `execv` (Linux) or direct `CreateProcessW` (Windows). |
| 6 | **No crash-loop rollback** | Immediately deletes `<exe>.old` on next startup before verifying the new binary actually initialized cleanly; no bad-version quarantine. | A broken release that crashes during startup bricks the user's installation permanently (or loops forever). |
| 7 | **Recursive parser** | `JsonParser::parse_value()` is recursive (`depth <= 64`). | Violates FastC's strict no-recursion invariant. |
| 8 | **Full-binary downloads only** | Always downloads the full uncompressed executable on every release. | Fine for <500 KB apps (though still ~2× larger than compressed), but wasteful for 3–20 MB host binaries or multi-file bundles. |
| 9 | **GitHub API rate limits** | Unauthenticated `api.github.com` is capped at **60 requests/hour per IP** (shared NAT/office IPs hit 403 easily). | Static release manifest URLs (`releases/latest/download/manifest.txt` or a CDN) have no 60/hr API limit and work on any static HTTP host. |

---

## 3. Survey of Modern & Uncommon Update Mechanisms

### 3.1 Update Frameworks & Trust Models

| System | Key Ideas | Fit for FastC |
| :--- | :--- | :--- |
| **Sparkle** (macOS) / **WinSparkle** | Appcast XML feed signed with **EdDSA (Ed25519)**; supports binary deltas (bsdiff) + fallback to full download; simple offline signing CLI (`sign_update`). | **High inspiration**: simple static feed + Ed25519 signature + optional delta with clean full fallback. Skip XML/Objective-C baggage. |
| **Velopack** (modern Squirrel successor) | Cross-platform desktop updater; stages new version in versioned directories, supports delta packages (`bsdiff`/`zstd`), silent background download, applies on exit/restart, zero-elevated per-user installs. | **High inspiration** for UX & atomic staging, though Velopack's C#/Rust stub exe + Squirrel directory layout is heavier than single-file portable exes like `musicplayer.exe`. |
| **TUF (The Update Framework)** | Formal security model defending against: (1) **Arbitrary package** (offline root + role keys), (2) **Rollback** (monotonic version/epoch + local state), (3) **Freeze** (signed `expires` timestamp), (4) **Mix-and-match** (snapshot binds all target hashes together), (5) **Endless data** (signed exact byte length before download). | **Adopt "TUF-lite"**: keep the exact threat defenses (Ed25519 signature, `expires_unix`, monotonic `seq`/`version`, exact `size` + `sha256` bound in one signed manifest, plus key-id + backup rotation key in the binary) in ~200 lines of C rather than TUF's 4-JSON-file hierarchy. |
| **Minisign / Ed25519 via Monocypher 4.0.3+** | Single-file public-domain/BSD C crypto (`monocypher.c` + `monocypher-ed25519.c`, ~15 KB compiled). Ed25519 public key is 32 bytes, signature is 64 bytes, verification is <0.2 ms. *(Important: use Monocypher **4.0.3+**, which fixes a 2024/2025 Ed25519 scalar timing issue.)* | **Ideal cryptographic core** for FastC: zero external deps, ~12–18 KB code size, provides Ed25519 + SHA-512/BLAKE2b in portable C99, lives cleanly in `third_party/` (outside strict host lint). |

> **Note on Windows Authenticode vs. Embedded Ed25519:**
> Authenticode (EV/OV code signing certificate) satisfies Windows SmartScreen on *first* download, which is orthogonal to the in-app updater's trust model (and costs $200–$500/yr + HSM). Embedded **Ed25519** in the updater binary costs $0, protects both Linux and Windows identically, cannot be bypassed by a rogue CA, and pairs cleanly with Authenticode if a cert is ever added later.

---

### 3.2 Binary Delta & Content-Defined Chunking (CDC) Protocols

A key insight for FastC is distinguishing **two deployment regimes**:
- **Small single-file apps (`140 KB – 500 KB`, e.g., `musicplayer.exe`)**: zstd-compressing the binary alone drops a `432 KB` `.exe` to **~185 KB** (under 150 ms on any broadband connection). Complexity spent on heavy delta engines buys at most ~100–150 KB per update.
- **Medium/large binaries or bundles (`3 MB – 50 MB`, e.g., `bin/fastc` + plugins + assets)**: small code edits shift function addresses and relocations across the whole executable, so naive diffs balloon unless the algorithm handles shifted code or chunks.

| Mechanism | How It Works | Typical Patch Size (Native Exe) | Client Decoder Size (Code) | Client RAM | Server / CI Requirement | Best Use Case |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Full zstd-compressed binary** | Single `.zst` blob verified by SHA-256 after decompression. | 40–50% of raw exe (~185 KB for `musicplayer.exe`, ~1.3 MB for `fastc`) | ~25–35 KB (`zstd` decompressor only) or 0 KB (raw) | ~1–2 MB | Static file host / GitHub Releases | **Baseline for all apps**; already optimal for `<1 MB` standalone apps |
| **`zstd --patch-from` (Zstd dictionary delta)** | Uses the installed old binary as a raw zstd prefix dictionary (`ZSTD_DCtx_refPrefix`). **Exact same decoder** as full `.zst`! | 8–22% of raw exe (competitive with `bsdiff` at `-19 --long`) | **+0 KB** over zstd decompressor! | `~old_size + window` (~4–8 MB) | CI generates `prev -> cur` patch for last $K$ releases (e.g., $K=3$–$5$), fallback to full `.zst` | **Highest leverage / lowest complexity** delta for FastC: one tiny decoder handles both full `.zst` and delta `.zstpatch` |
| **`bsdiff` / `bspatch` (+ zstd)** | Suffix-array match + byte-wise `new - old` subtraction + entropy coding. | 6–15% of raw exe | ~3 KB (`bspatch`) + compressor | `old + new` | CI builds $K$ patches; diffing takes `~17× old_size` RAM on CI (fine on GitHub Actions) | Classic small-patch option; slightly smaller than `zstd --patch-from` on code shifts |
| **`HDiffPatch` (`hpatchz`)** | Modern streaming diff/patch engine supporting single files and directory trees with pluggable zstd/zlib/lzma. | 5–13% of raw exe | ~20–40 KB (`hpatchz` C library) | Bounded / streaming (`<1 MB`) | CI builds $K$ patches | Strong when patching entire multi-file directories or very large binaries under tight RAM |
| **`xdelta3` / VCDIFF (RFC 3284)** | Windowed LZ77/copy-add instructions. | 12–25% of raw exe | ~25 KB | Bounded window | CI builds $K$ patches | Portable standard, but generally beaten in ratio by `zstd --patch-from` and `HDiffPatch` |
| **Chromium `Courgette` / `Zucchini`** | Disassembles PE/ELF, normalizes branch/relocation tables before diffing, re-assembles on client. | **2–6% of raw exe** (best possible on PE/ELF) | Hundreds of KB (C++, arch/format-specific) | Moderate–High | Complex build toolchain | Overkill unless shipping 100 MB+ browser binaries daily |
| **`zsync` (HTTP Range + rolling checksum)** | Client downloads `.zsync` block-hash map, scans local exe with rolling checksum, issues HTTP `Range:` requests for missing blocks. | 25–55% on raw exe (poorer on compiled code due to fixed blocks + shifted relocations; good on uncompressed archives/assets) | ~15 KB | Low | Static HTTP server supporting `Range:` (no N×M patch matrix!) | Large assets/ISOs where clients are on arbitrary old versions |
| **`FastCDC` + `casync` / `desync` (CDC + HTTP Range or CAS)** | Splits binary/bundle into content-defined chunks (FastCDC rolling hash, ~4–16 KB avg) indexed by SHA-256; client reuses local chunks and fetches only missing chunks via HTTP `Range:` against one packed blob or content-addressed chunk files. | 15–35% on native code (relocation shifts dirty nearby chunks); **1–5%** on multi-file bundles/assets | ~15–25 KB (FastCDC is ~80 lines of C!) | Very low (streaming) | **Stateless static CDN / single packed file**: serves *any* historical version with zero N×M patch matrix | **Uncommon gem** for multi-file bundles, large assets, or version fleets without CI patch matrices (note: GitHub Releases redirects to Azure Blob Storage which supports `Range:` requests, though per-chunk files don't map cleanly to GitHub Releases' flat asset list—a single packed chunk blob + `.index` file with coalesced HTTP `Range:` does!) |

#### Key Quantitative Takeaway for FastC
- **Single-file standalone apps (`<1 MB`, e.g., `musicplayer.exe`):** `zstd`-compressed full download is ~185 KB; adding `zstd --patch-from` (which uses the **exact same decoder** — zero extra client code!) shrinks minor releases to ~25–60 KB while falling back cleanly to the full `.zst` if the user skipped >5 releases.
- **Large host/multi-file bundles (`bin/fastc` + plugins + future assets):** `zstd --patch-from` handles `prev-K -> latest` cleanly for GitHub Releases; if FastC later ships large multi-file asset bundles or hosts on a static CDN/R2/S3, a **single-blob FastCDC + coalesced HTTP `Range:`** layer (where the manifest/index lists `(offset, len, sha256)` of each chunk inside the release blob) works over plain HTTP without an N×M patch matrix and requires only ~250 lines of client C!

---

### 3.3 Zero-Dependency HTTPS Transport (Windows & Linux)

| Platform | Option | Binary Size Cost | External Deps | System Proxy & CA Store | HTTP `Range:` & Progress | Notes |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Windows** | **`WinHTTP` (`winhttp.dll`, loaded dynamically via `LoadLibraryW` or `-lwinhttp`)** | **~4–6 KB** | **None** (built into every Windows since Vista) | Native Schannel TLS 1.2/1.3, Windows root CAs, WPAD/WinHTTP auto-proxy | Native streaming (`WinHttpReadData`), exact progress, `Range:` headers, clean cancel (`WinHttpCloseHandle`) | **Clear winner on Windows.** Zero `PATH` hijack risk, zero console flashes, full UTF-16, unloads cleanly when idle. |
| **Windows** | Shelling out to `curl.exe` | ~2 KB | Relies on `C:\Windows\System32\curl.exe` (Win10 1803+) | System/Schannel | Awkward (file-size polling, header dump) | Must use absolute `%SystemRoot%\System32\curl.exe` to avoid hijack; still worse than WinHTTP in every metric. |
| **Linux** | **Dynamic `dlopen("libcurl.so.4")` (with absolute-path `/usr/bin/curl` fallback)** | **~5–7 KB** | **Zero link-time deps** (gracefully tries `libcurl.so.4` → `/usr/bin/curl`) | Uses distro's patched TLS/OpenSSL/GnuTLS + system CAs + `HTTPS_PROXY` | Full streaming callbacks, progress, cancel, HTTP `Range:` via `libcurl`; clean fallback via `/usr/bin/curl` argv | **Clear winner on Linux.** Avoids statically linking ~2 MB OpenSSL and avoids ABI lock-in across distros while staying tiny and immune to `PATH` hijacking. |
| **Both** | Bundled `mbedTLS` / `BearSSL` | +120–300 KB | None (static) | Must bundle & rotate Mozilla CA bundle (+200 KB!) | Custom HTTP/1.1 client | Doubles `musicplayer.exe` size and creates a CA-root maintenance burden; unnecessary when WinHTTP and distro libcurl already exist. |

---

### 3.4 Atomic Replacement, Relaunch & Anti-Crash-Loop Rollback

#### Platform File-Swap Mechanics
1. **Stage in the exact same directory as the running executable** (never `<config_dir>`):
   - Write verified new binary to `<exe>.new.<pid>` (creating/flushing with `fsync` / `FlushFileBuffers`, setting `0755` on Linux).
   - If the install directory is not writable (e.g., `/usr/local/bin` or `C:\Program Files`), detect via a write-probe *before* downloading and report a clean `"Installed in read-only directory — download manually or run elevated"` state rather than failing mid-swap.
2. **Linux atomic swap + seamless relaunch:**
   - `link(<exe>, <exe>.old)` (or `rename(<exe>, <exe>.old)` after staging, better: keep a backup hardlink/rename `<exe>` → `<exe>.old` only if needed, then **`rename(<exe>.new, <exe>)`** — POSIX guarantees `rename()` atomically replaces the directory entry while the running process keeps executing from its open unlinked inode!).
   - To make rollback possible even if power drops:
     1. Write `<exe>.new` and `fsync` it + `fsync` parent dir.
     2. Create `<exe>.old` (hardlink `link(<exe>, <exe>.old)` on Linux — zero-copy, keeps `<exe>` intact at every instant!).
     3. Atomically `rename(<exe>.new, <exe>)` + `fsync` parent dir.
   - **Relaunch:** On Linux, FastC **already has** `os_exec_replace()` + `host/handoff.c`! No `/bin/sh -c 'sleep 1'` needed at all: directly `execv(<exe>, argv)` replaces the process in-place in <5 ms (preserving PID, terminal, and optionally `FastC` window geometry/state handoff!).
3. **Windows rename-running-`.exe` swap + safe relaunch:**
   - Windows forbids overwriting or deleting a mapped running `.exe`, **but explicitly permits renaming a running `.exe`** within the same NTFS/FAT volume (`MoveFileExW` without delete!).
   - Sequence:
     1. Write verified bytes to `<exe>.new`, `FlushFileBuffers`, close handle.
     2. Delete any stale `<exe>.old` (`DeleteFileW`).
     3. `MoveFileExW(<exe>, <exe>.old, MOVEFILE_REPLACE_EXISTING)` (succeeds while running!).
     4. `MoveFileExW(<exe>.new, <exe>, MOVEFILE_REPLACE_EXISTING)` (atomic NTFS metadata swap!). If step 4 fails, immediately `MoveFileExW(<exe>.old, <exe>, MOVEFILE_REPLACE_EXISTING)` to restore.
   - **Relaunch (zero `cmd.exe`, zero shell injection):**
     - Spawn the **new** `<exe>` directly via `CreateProcessW(exe_w, cmdline_w, ...)` passing `--updated-from-pid <old_pid>` (and original user flags), then immediately exit the old process.
     - On startup, the new process sees `--updated-from-pid <old_pid>`, calls `OpenProcess(SYNCHRONIZE, ...)` + `WaitForSingleObject(h, 5000)` until the old process has exited and released its image lock, then cleanly deletes `<exe>.old` (falling back to `MoveFileExW(<exe>.old, NULL, MOVEFILE_DELAY_UNTIL_REBOOT)` only if AV still holds a transient handle).

#### Anti-Crash-Loop Health Check & Automatic Rollback
To ensure a bad release can never brick a user's installation:
1. **Before swap**, write a tiny state marker `<state_dir>/<app>/update_pending.txt`:
   ```
   from_version=0.4.0
   to_version=0.4.1
   attempts=0
   ```
2. **On startup**, before heavy initialization, `updater_boot_begin()` checks `update_pending.txt`:
   - If present and `attempts >= 2` (meaning the new version crashed twice before reaching healthy steady state!), **automatically roll back**:
     - Swap `<exe>.old` back into `<exe>`, record `bad_version=0.4.1` in `<state_dir>/<app>/update_quarantine.txt` so the updater will **not** re-download `0.4.1` (it waits for `> 0.4.1`), remove `update_pending.txt`, and relaunch `<exe>`.
   - Otherwise increment `attempts` (`0 -> 1`, `1 -> 2`) and save atomically.
3. **Once healthy** (e.g., after the UI has successfully completed its first rendered frame + audio/backend init without crashing — `updater_boot_confirm()`):
   - Delete `update_pending.txt` and remove `<exe>.old` (now that the new version is proven healthy!).

---

## 4. Recommended Architecture for FastC (`Milestone 13`)

### 4.1 High-Level Design

```
┌──────────────────────────────────────────────────────────────────────┐
│  App Layer (apps/managerc, apps/musicplayer, future exported apps)   │
│  - Reads flat POD UpdateView via HostAPI->updater (non-blocking)     │
│  - Renders Tufte-style subtle status pill / modal / Command Palette  │
│  - Triggers: check / download / cancel / apply_and_restart           │
└───────────────────────────────┬──────────────────────────────────────┘
                                │ flat POD ABI (include/fastc.h)
┌───────────────────────────────▼──────────────────────────────────────┐
│  Optional Host Service: host/updater.h + host/updater.c              │
│  - Background OsThread state machine (IDLE/CHECKING/AVAIL/DL/READY)  │
│  - Iterative signed manifest parser (flat key=value, zero recursion) │
│  - TUF-lite verifier: Ed25519 (Monocypher 4.0.3+) + SHA-256 +        │
│    expires_unix + monotonic seq/SemVer + exact byte size             │
│  - Payload decoder: raw / .zst / zstd --patch-from delta             │
│    (optional Phase 2: FastCDC + coalesced HTTP Range for bundles)    │
│  - Same-dir staging + atomic swap + boot healthcheck & rollback      │
└───────────────────────────────┬──────────────────────────────────────┘
                                │ os_http_* + os_process_* (host/os.h)
┌───────────────────────────────▼──────────────────────────────────────┐
│  OS Boundary (host/os_win32.c & host/os_linux.c)                     │
│  - Win32: WinHTTP (dynamic LoadLibraryW) + MoveFileExW +             │
│           CreateProcessW(--updated-from-pid) + WaitForSingleObject   │
│  - Linux: dlopen("libcurl.so.4") w/ /usr/bin/curl fallback +         │
│           hardlink/rename + os_exec_replace (execv)                  │
└──────────────────────────────────────────────────────────────────────┘
```

### 4.2 Signed Flat Manifest Format (Zero Recursion, Static-Host Friendly)

Instead of parsing sprawling GitHub API JSON recursively (and hitting GitHub's 60 req/hr unauthenticated API rate limit), publish a single tiny static file **`manifest.txt`** alongside release artifacts (e.g. `https://github.com/<owner>/<repo>/releases/latest/download/manifest.txt` or any static CDN URL):

```ini
# Signed payload begins below the signature header (exact bytes signed with Ed25519)
sig_v1=<base64-ed25519-signature-of-body-below>
key_id=1
---
app=musicplayer
channel=stable
version=0.5.0
seq=12
issued_unix=1766000000
expires_unix=1773776000
min_version=0.1.0
notes_url=https://github.com/MunasheDov/FastC/releases/tag/v0.5.0
notes=Fast phased library scan|Fixed minimized RAM leak|Drag-and-drop folders & tracks

[target.win-x64]
url=https://github.com/MunasheDov/FastC/releases/download/v0.5.0/musicplayer-win-x64.exe.zst
raw_size=442368
raw_sha256=e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855
wire_size=189440
wire_sha256=8f434346648f6b96df89dda901c5176b10a6d83961dd3c1ac88b59b2dc327aa4
encoding=zstd

[delta.win-x64.0.4.0]
url=https://github.com/MunasheDov/FastC/releases/download/v0.5.0/musicplayer-win-x64-0.4.0-to-0.5.0.zpatch
from_sha256=2c26b46b68ffc68ff99b453c1d30413413422d706483bfa0f98a5e886266e7ae
wire_size=34816
wire_sha256=4b227777d4dd1fc61c6f884f48641d02b4d121d3fd328cb08b5531fcacdabf8a
encoding=zstd-patch
```

**Why this format wins:**
1. **Zero recursion & trivial parser**: ~120 lines of iterative `s8_cut` parsing (identical style to `host/handoff.c`).
2. **Exact-byte signature**: Ed25519 signs the exact UTF-8 bytes after `---\n` — no JSON canonicalization ambiguity.
3. **Full TUF-lite guarantees in one 1 KB file**:
   - **Authenticity**: verified against hardcoded 32-byte Ed25519 public key(s) (`key_id=1`, plus optional `key_id=2` standby rotation key compiled into the binary).
   - **Rollback protection**: monotonic `seq` persisted in `<state_dir>/<app>/update_state.txt` — refuses any manifest with `seq < last_seen_seq` or `version <= current_version`.
   - **Freeze protection**: rejects manifests where `os_wall_unix_sec() > expires_unix` (e.g., 90-day rolling validity window refreshed on release/CI).
   - **Mix-and-match & endless-data protection**: exact `wire_size`, `wire_sha256`, `raw_size`, and `raw_sha256` are all inside the same signed manifest; HTTP download aborts immediately if bytes exceed `wire_size`.
   - **Automatic delta + fallback**: if a `[delta.<platform>.<current_ver>]` section exists and `from_sha256` matches the currently running executable on disk, download & apply the tiny `zstd --patch-from` delta and verify `raw_sha256`; if the delta fails for any reason (or the user is >$K$ versions behind), seamlessly fall back to `[target.<platform>]` full `.zst`.
4. **Offline signing tool (`tools/fc_sign.c`)**: small ~150-line host tool built with the same Monocypher library to generate keypairs (`keygen`), sign `manifest.txt` (`sign`), and verify (`verify`) locally or in GitHub Actions (with private signing key in a GitHub Actions Secret or offline hardware/USB key).

### 4.3 Estimated Footprint Impact on `bin/musicplayer.exe`

| Component | Est. Code Size Added | Runtime RAM (Idle) | External DLLs Added |
| :--- | ---: | ---: | :--- |
| Monocypher 4.0.3+ (Ed25519 + SHA-512) + SHA-256 | ~14 KB | 0 KB | 0 |
| `zstd` minimal decompressor only (`ZSTD_LEGACY_SUPPORT=0`, no compressor) | ~32–42 KB | 0 KB (allocated only during apply) | 0 |
| `os_http` (`WinHTTP` dynamic / `libcurl` `dlopen`) | ~6 KB | 0 KB (DLL unloaded when idle) | 0 (WinHTTP is built-in) |
| `host/updater.c` state machine, manifest parser, swap & rollback | ~10 KB | <4 KB (`UpdateView` POD) | 0 |
| **Total (with zstd + `zstd --patch-from` deltas)** | **~62–72 KB** (`432 KB` → `~500 KB`) | **<4 KB idle** | **0** |
| *Alternative (without zstd — raw binary download only)* | *~30 KB* (`432 KB` → `~462 KB`) | *<4 KB idle* | *0* |

### 4.4 Optional Phase 2 Extension: `FastCDC` + Coalesced HTTP `Range:` for Large Multi-File Bundles
When/if `bin/fastc` or a future large app ships multi-megabyte assets or plugin packs (5–100+ MB) where maintaining `prev-K` patch files in CI becomes cumbersome:
- Add an `encoding=fastcdc-range` target type referencing a signed `.cdci` chunk index (`(offset, length, sha256)[]`) over a single uncompressed or per-chunk-compressed release blob.
- Client chunks its local files with FastCDC (~80 lines of C), builds a hash set of locally available chunks, coalesces adjacent missing chunks into batched HTTP `Range: bytes=a-b,c-d` requests (capped at e.g. 64 ranges/request), verifies every chunk + final `raw_sha256`, and atomically swaps.
- Because the manifest format already dispatches on `encoding=`, Phase 2 slots in with **zero breaking changes** to the trust model, UI, or swap/rollback engine.

---

## 5. Open Design Decisions (Align Before Milestone 13)

Before implementing Milestone 13, please confirm your preferences on these 5 decisions:

1. **Compression & Delta Strategy for Phase 1:**
   - **Option A (Recommended):** Include minimal `zstd` decompressor (~35–42 KB) so **both** compressed full downloads (`.zst`) and **`zstd --patch-from` binary deltas** (`.zpatch`) work out of the box from one tiny decoder, with automatic fallback to full `.zst` and clean extensibility to `FastCDC`+HTTP Range later.
   - **Option B (Ultra-minimal size):** Skip `zstd` in standalone `<1 MB` apps (raw binary download only, +30 KB total) and enable `zstd`/deltas only on larger targets like `bin/fastc`.
   - **Option C (CDC-first):** Go straight to `FastCDC` + HTTP `Range:` chunk syncing in Phase 1 (eliminates CI delta matrices, slightly larger patches on small compiled exes due to relocation shifts).

2. **Release Hosting / Feed Source:**
   - **Option A (Recommended):** Static signed `manifest.txt` URL (works on GitHub Releases `releases/latest/download/manifest.txt`, Cloudflare R2, S3, or any plain HTTPS server — zero 60 req/hr GitHub API limit), with `FASTC_UPDATE_URL` & `FASTC_FAKE_VERSION` env overrides for local testing.
   - **Option B:** Query GitHub Releases JSON API directly (like original ManagerC) and verify a signed `manifest.txt` asset attached to the release.

3. **Update Check Cadence & UX:**
   - **Option A (Recommended):** Opt-in/non-intrusive background check on launch (rate-limited to at most once every 24h, disabled via `--no-update-check` / `FASTC_NO_UPDATE_CHECK=1` or user setting); shows a subtle Tufte-style status badge (`v0.5.0 available`) + Command Palette `"Check for Updates"`; **user clicks to download & restart** (never auto-restarts mid-session).
   - **Option B:** Background silent download once an update is detected, prompting only `"Restart to apply v0.5.0"`.
   - **Option C:** Manual check only (Command Palette / menu item, zero network traffic on startup unless triggered).

4. **First Implementation Target:**
   - **Option A (Recommended):** Build the shared platform service (`host/updater.c` + `os_http` + `tools/fc_sign.c`) and wire it into **both** `apps/musicplayer` (exported standalone `musicplayer.exe` + Linux) and `apps/managerc` (`bin/fastc`), plus an end-to-end local HTTP server test suite (`make test-updater`) exercising full download, delta patch, tampered-signature rejection, rollback-attack rejection, and simulated crash-loop auto-rollback.
   - **Option B:** Wire into `apps/musicplayer` standalone first, then ManagerC in a follow-up commit.

5. **Signing Key Handling:**
   - **Option A (Recommended):** Embed 2 compiled-in 32-byte Ed25519 public keys (primary + cold standby for rotation) per app (`APP_UPDATE_PUBKEY`), provide `tools/fc_sign` for generating keys and signing releases locally or in CI, and allow a debug/test-only override (`FASTC_UPDATE_TEST_PUBKEY`) only in non-release/test builds (or never in release binaries!).
