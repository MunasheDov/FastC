# FastC Testing, Verification, CI & Hardening Audit

*Date: 2026-12-19 | Audited at commit `9e5c7e3` | Scope: Build system, CI/CD, 22 test/gate targets, codebase complexity (362k LOC total / 101k hand-written), and production hardening posture.*

---

**Historical snapshot, not current CI status.** The findings, failure rates and recommendations below describe `9e5c7e3`. They are not a fresh verification of the current tree.

**Perf gate follow-up:** A checkout run showed a 16.75 ms maximum but only 2.95 ms steady for `tm_rebuild_layout`. Switching projects during profiling produced a 10.95 ms steady failure: a second cold layout can count as steady. This does not establish the cause of every reported ~15 ms spike. `ctest --preset native -R '^gate:perf$'` / native `bin/fc_gates perf` now seeds the recent project before launching the measured process, verifies a complete 605-node tree (576 varied C files plus the real stb header and directories), then exercises the same toggles, tab and source selection. This isolates layout from checkout growth and Git activity; it does not measure repository switching or Git workloads. The full measured startup remains in the trace. `prof_dump` still reports the overall maximum and enforces 8 ms on the maximum after the first layout, without retries or trimming.

## Executive Summary

FastC already has unusually strong foundations for a C desktop project—split-mode crash isolation, deterministic headless stepping, layout audits, and Ed25519-signed delta updates—but the audit uncovered a sharp **effort-to-assurance mismatch**:

1. **CI compiles far too much, far too often:** A single `ci.yml` push executes **721 compilations** (450 CMake/Ninja C compiles + 271 CTest TCC/`clang`/MinGW/WASM invocations) taking **124–132s**—even for a 3-line README edit (`f625b30`). Within `build/native` alone, **132 of 322 compiles (41.0%) are exact duplicates** (e.g., `host/os_linux.c` is compiled **16×**; all 76 Opus `.c` files are compiled **2×**). Zero compiler caching (`ccache`/`sccache`) and zero CI job parallelism exist.
2. **Test wall time is dominated by overhead, not coverage:** All 9 C unit test binaries combined run in **163 ms**, while the full local suite takes **38.95 s** (`jobs=4`) because `test-musicplayer` takes **29.27 s** (23 sequential Host+Guest spawns, mis-ranked 5th in queue so 3 cores sit idle), `test-updater` wastes **10.0 s of its 10.79 s (93%)** waiting on two intentional 5-second plaintext-vs-TLS timeouts, `gate:cross` re-compiles 24 TUs already built by CI, and **48 of 50** async `clang` processes spawned during CTest are never even inspected.
3. **High flake rate on latency gates, shallow coverage on real failure modes:** `gate:perf` has failed **41 of 126 local runs (32.5%)** due to wall-clock jitter. Meanwhile, **0%** of Windows (`os_win32.c`, `backend_win32_d3d11.c`), X11 (`backend_x11_gl.c`), WASM runtime (`wasm_host.js`), real audio backends (`audio.c`), or MPRIS2 (`mpris_linux.c`) execute in CI. There are **zero** ASan/UBSan/TSan runs, **zero** fuzzers, **zero** code coverage reports, and **zero** automated enforcement of the MISRA / JPL Power-of-10 rules stated in `AGENTS.md`.
4. **Live reliability & hardening bugs caught by this audit:**
   - Standalone shutdown **Use-After-Free** (`export/main.c:545-550` calls `audio_shutdown()` *before* `media_shutdown()`).
   - Unsynchronized data race on `g_audio.ring` (`host/audio.c:54-134`).
   - Production standalone binaries compile **without `NDEBUG`**, leaving **26+ `assert()` calls** in `stb_vorbis.c` / `dr_*.h` able to `SIGABRT` on crafted audio files.
   - Zero OpenSSF compiler/linker hardening flags (`-fstack-protector-strong`, `-D_FORTIFY_SOURCE`, RELRO, Win64 `--nxcompat`/`--dynamicbase`/`--high-entropy-va`).
   - Memory-safety bugs in vendored `tsf.h` (`L1872-1874` OOM heap OOB; `L979` SF3 dangling-pointer UAF), uninitialized `pend_path` unlink in `host/updater.c:1377-1420`, abort-on-OOM / wraparound in `OutBuf` (`host/os.h:151-158`), missing `fsync` on Linux atomic writes, Win32 temp-file PID collisions across threads, and zero multi-instance locking.
5. **Massive third-party bloat & `-w` blind spots:** The repo has **101,127 hand-written LOC** and **251,192 vendored LOC** across 13 third-party libraries—every single one compiled with `-w` (all warnings suppressed), harboring **850+ `assert()`s**, **290+ `malloc`/`realloc` calls**, **1,390+ `stdio` calls**, **4 `alloca()` stack-overflow hazards**, and **60+ `while (1)` loops**. Over half of `third_party/` (**140,283 LOC**, 672 KB compiled at `-O0 -w`) is `third_party/unravel/`—used for just 12 functions on flat POD `AppState` structs. Aggressive replacement of 9 of the 13 libraries with purpose-built FastC-native code (built on `base.h`, `scratch.c`, and `os.h`) eliminates **~183,000 LOC (-73% of `third_party/`)**, shrinks binaries by **~1 MB**, and replaces opaque `-w` code with MISRA-clean, fuzz-tested code. Also, `bin/fastc` does not currently link with `-Wl,--gc-sections`, keeping dead vendored encoders and crypto primitives resident in the binary.

---

## Part I — What We Currently Do (Measured Baseline)

### 1.1 CI & Build Compilation Breakdown

#### Real GitHub Actions Timings (`MunasheDov/FastC`)
| Run / Commit | Trigger | Total Wall | Breakdown |
| :--- | :--- | ---: | :--- |
| `50481139854` (`f625b30`, **3-line README edit**) | `CI` | **132.0s** | `apt` 29s → native build 46s → CTest 26s → win64 24s → wasm32 3s |
| `50479319280` (`7f796e5`, `v0.2.3` release) | `CI` | **124.0s** | `apt` 30s → native build 41s → CTest 24s → win64 23s → wasm32 2s |
| `50479319290` (`7f796e5`, `v0.2.3` release) | `Release Applets` | **128.0s** | discover 5s + (`apt` 36s → TCC cache 2s → build/test/sign/publish 78s) |

On any release push to `main`, `ci.yml` and `release.yml` execute on two separate runners in parallel—installing `apt` packages twice and compiling `fastc`, `fc_release`, `musicplayer`, and `musicplayer.exe` twice from scratch with zero shared build cache.

#### Exact Translation Unit (TU) Counts per CI Run (Warm TinyCC Cache)
| Pipeline Stage | File / Step | TUs Compiled | Redundant / Wasted |
| :--- | :--- | ---: | :--- |
| Native CMake (`build_tests all_apps`) | `.github/workflows/ci.yml:48-51` | **322** | **132 exact duplicates (41.0%)** across 190 unique `.c` files |
| CTest TCC JIT compiles | `tests/*.py`, `scripts/verify_gates.py` | **193** | ManagerC + 8 plugins compiled **103×**; `musicplayer` **23×** |
| CTest async `clang -fsyntax-only` | `host/guest.c:2127,2754` | **50** | **48 of 50 never read or asserted** (`FASTC_NO_CLANG` unset) |
| CTest direct `clang` (`gate:clang`) | `scripts/verify_gates.py:358` | **4** | Checks `apps/managerc/plugins/*`; misses `plugins/*` & other apps |
| CTest `gate:cross` (`-fsyntax-only`) | `scripts/verify_gates.py:445-553` | **24** | **24/24 duplicated** by `win64` + `wasm32` CI steps (and stale list) |
| Win64 CMake (`all_apps`, serial `-flto`) | `.github/workflows/ci.yml:80-85` | **112** | **8 duplicates** (`export/main.c` 5×, `guest_adapter.c` 5×) |
| WASM32 CMake (`all_apps`) | `.github/workflows/ci.yml:87-91` | **16** | **3 duplicates** (`export/guest_adapter.c` 4×) |
| **Total `ci.yml`** | | **721** | **~215+ directly redundant compiles/spawns** |
| **Total `release.yml` (1 app)** | `scripts/release_ci.py:153-181` | **436** | Pulls `build_tests` (**45 unused TUs**) just to run `test-musicplayer` |

#### Top Redundant Compiles Inside `build/native/build.ninja` (132 Total)
| Compiles | File(s) | Why It Happens | Wasted |
| ---: | :--- | :--- | ---: |
| **2×** | `third_party/opus/*.c` (**76 files**) | Compiled once as `fc_opus` (`-O2`) and again as `fc_opus_opt` (`-Os`) (`CMakeLists.txt:270-280`) | **76** |
| **16×** | `host/os_linux.c` | Listed directly as a source in `fastc`, `fc_export_host`, 3 CLI tools, and all 11 C unit tests | **15** |
| **2×** | `host/{media*,audio,backend_x11_gl,input,window_state}.c` (10 files) | Compiled once in `fastc` (`-O2`) and again in `fc_media_opt`/`fc_export_host` (`-Os -DFASTC_STANDALONE`) | **10** |
| **5×** | `export/main.c` + `export/guest_adapter.c` (2 files) | Recompiled per `app_*` target due to `-DFASTC_APP_NAME` macros (`cmake/FastCApp.cmake:174`) | **8** |
| **6×** | `host/ui.c` | Compiled directly in `fastc`, `fc_export_host`, `module-probe`, `ui-test`, `widgets-test`, `sw-render-test` | **5** |
| **3–4×** | `host/{prof,scratch,update_server,ui_widgets,updater}.c` | Listed directly per CLI tool and C unit test instead of a shared static library | **13** |
| **2×** | `third_party/audio/{codecs_impl,container_codecs,midi_decoder}.c` | `fc_thirdparty_codecs` (`-O2`) vs `fc_thirdparty_codecs_opt` (`-Os`) | **3** |
| **2×** | `host/decisions.c`, `host/text_ops.c` | Duplicated between host/kernels and unit tests | **2** |

---

### 1.2 Test Suite & Gate Inventory (22 Targets, 9,670 Test LOC, 1,425 Assertions)

Measurements from `test_timings.tsv` (126 recorded runs; latest run at `jobs=4`: **38.95 s total**):

| Target | Category | LOC | Asserts | Latest Wall | All-Time Fails | Bottleneck / Notes |
| :--- | :--- | ---: | ---: | ---: | ---: | :--- |
| `test-musicplayer` | integration | 2,396 | 357 | **29,270 ms** | **9/60 (15.0%)** | 23 sequential `FastCSession` spawns, 500-MP3 + 260-WAV fixtures, 21 sleep-poll loops, mis-ranked `COST 40` (5th) |
| `test-updater` | integration | 463 | 38 | **10,790 ms** | 1/24 (4.2%) | **10.0 s wasted** in 2× 5s `SRV_HDR_TIMEOUT_MS` timeouts (`updater_test.py:175,181` sending TLS ClientHello to plaintext HTTP) |
| `test-project` | integration | 1,334 | 293 | **8,510 ms** | **18/125 (14.4%)** | 31 TCC compiles + 6 fixed `time.sleep` calls (**1.75 s**); monolithic 0-function file |
| `test-recovery` | integration | 707 | 117 | **5,658 ms** | 1/125 (0.8%) | 23 TCC + 22 wasted async `clang` + 7 fixed sleeps (**0.85 s**); hardcoded `/tmp/prospero-1000/...` (`L21`) |
| `test-plugins` | integration | 850 | 110 | **5,354 ms** | 5/125 (4.0%) | 64 TCC + 14 wasted async `clang` compiles |
| `gate:cross` | gate | (in `verify_gates.py`) | — | **4,584 ms** | 0/20 | Redundant with CI `win64`+`wasm32`; stale Win64 source list (misses `media_soundfont.c`, `window_state.c`, `text_ops.c`) |
| `gate:layout` | gate | (in `verify_gates.py`) | — | **3,854 ms** | 5/125 (4.0%) | 6 serial headless spawns; **excludes `musicplayer`** |
| `gate:style` | gate | 275 | — | **3,275 ms** | 2/125 (1.6%) | Pure-Python regex scan of 6 rules; **0 recursion / bounded-loop checks** |
| `gate:clang` | gate | (in `verify_gates.py`) | — | **1,316 ms** | 6/125 (4.8%) | Checks `demo`, `managerc`, `apps/managerc/plugins/*`; **misses `musicplayer`, `tetris`, `plugins/*`** |
| `gate:stale` | gate | (in `verify_gates.py`) | — | **980 ms** | 3/125 (2.4%) | Frame-1 `DrawStream` hash; excludes `musicplayer`, `tetris`, `controlpad` |
| `gate:perf` (`SERIAL`) | gate | (in `verify_gates.py`) | — | **668 ms** | **41/126 (32.5%)** | Wall-clock Spall thresholds flake constantly; CI scales budgets `2.0×` |
| `gate:contracts` | gate | (in `verify_gates.py`) | — | **58 ms** | 3/125 (2.4%) | `redirects --check` + `.managerc_contracts` validation |
| `test-decisions` | unit (C) | 211 | 39 | **57 ms** | 0/125 | Includes `test_live_repo_scan(".")` (depends on live git history!) |
| `test-modules` | unit (C) | 345 | — | **51 ms** | 0/125 | 6 `module-probe` runs (`memfd`, `-b` bounds, `addr2line`); nested `ctest` in `run_tests.py:34` |
| `test-recovery-c` | unit (C) | 270 | 42 | **48 ms** | 1/125 | Real `GMSG_*` binary IPC fault & corruption rejection |
| `test-sw-render` | unit (C) | 559 | 24 | **21 ms** | 0/20 | Headless pixel-ink test for SDF, scissor, icons, text, light/dark themes |
| `test-ui` | unit (C) | 1,910 | 246 | **13 ms** | 3/125 | Single 1,910-line `main()` |
| `test-prof` | unit (C) | 127 | 19 | **6 ms** | 0/125 | 16-thread Spall tracing + `prof_dump --budget` |
| `test-scratch` | unit (C) | 107 | 18 | **2 ms** | 0/116 | 8-thread TLS arena isolation & poisoning |
| `test-widgets` | unit (C) | 483 | 57 | **2 ms** | 1/20 | All 10 toolkit widgets in `host/ui_widgets.c` |
| `test-treemap` | unit (C) | 164 | 41 | **1 ms** | 0/125 | Squarify + Oklab round-trip |
| `test-render` | unit (C) | 89 | 24 | **1 ms** | 0/125 | `DrawStream` wire codec |

*(Also notable: 5 separate duplicated Python headless `fastc` drivers exist across `verify_gates.py`, `musicplayer_test.py`, `recovery_test.py`, `multi_plugin_test.py`, and `project_test.py`; `tests/updater_test.py:280-282` has a `# 11. Freeze attack test` comment for expired manifests that was never implemented; `musicplayer_test.py:2382` silently skips standalone `bin/musicplayer` if not built.)*

---

### 1.3 Codebase Size, Duplication & Architectural Complexity

| Area | Total LOC | Files | Key Complexity Drivers |
| :--- | ---: | ---: | :--- |
| `host/` | **51,995** | 63 | `os_linux.c` (3,851), `backend_x11_gl.c` (3,602), `guest.c` (3,376), `ui.c` (3,037), `backend_win32_d3d11.c` (2,838), `os_win32.c` (2,445), `project.c` (2,411), `media_state.c` (2,146), `media_scan.c` (2,143), `cmd_core.c` (2,068) |
| `apps/` | **25,439** | 44 | `managerc` (18,547 incl. 4 plugins; `treemap/app.c` 3,290; `views.h` 2,442), `musicplayer` (5,114; `draw()` alone is **2,140 LOC**), `tetris` (1,447) |
| `tests/` | **9,670** | 15 | 4,077 C + 5,593 Python |
| `include/` | **6,119** | 17 | Public ABI, views, `decision_scan.h` (1,620), `base.h` |
| `export/`, `scripts/`, `plugins/`, `tools/` | **7,904** | 41 | `export/` (2,695), `scripts/` (2,250), `plugins/` (1,855), `tools/` (1,104) |
| **Hand-Written Subtotal** | **101,127** | **180** | **16 `OsMutex` handles**, **14+ thread spawns**, **5 IPC surfaces**, **10+ ad-hoc config formats** |
| `third_party/` | **261,193** | **249** | `unravel` (**140,328**; 102,604 compiled incl. 798-LOC `marshal_code_gen_test.c`), `audio` (46,617), `opus` (36,892), `updater` (29,742), `stb` (7,253), `spall.h` (361) |

**Major Structural Duplication:**
- **Backends (`backend_x11_gl.c` vs `backend_win32_d3d11.c` vs `backend_wasm.c`):** Still duplicate `font_tag_scale`, `utf8_next_cp`, `sdf_is_flat_vgrad` (triplicated), tooltip layout/rendering (~70 lines copy-pasted), `render_draw_stream` dispatch, and parallel `stb_truetype` glyph caches.
- **Entrypoints (`host/main.c` vs `export/main.c`):** Duplicate ~100+ lines of frame-pacing/minimized/settle-frames loop, geometry debounce, drop-path forwarding, and verbatim MPRIS callbacks.
- **Guest ABI & Bounds Boilerplate (`host/guest.c:46-560`, `host/jit_host.c:690-758`):** 43 `MC_*` media wire commands + 11 `updater_cmd` slots + `recorder_cmd` + `host_ctrl_cmd` + 10 manual `_bcheck_pad*` guards across 3 files, packed into a monolithic ~32+ MiB `GuestShared` SHM struct (holding two static 16 MiB `GMSG_MAX_PAYLOAD` buffers).
- **Tight I/O + Thread Coupling:** `updater.c` (131 `os_*` I/O calls, 50 mutex calls), `update_server.c` (113 I/O, 64 mutex), `media_scan.c` (81 I/O, 45 mutex), and `media_playback.c` (53 I/O, 63 mutex) interleave pure parsing/state-machine logic with OS calls, making fast deterministic unit testing nearly impossible.
- **10+ Ad-Hoc Persistence Formats:** `state.ini`, `meta.tsv`, `window.conf`, `updater.conf`, `.users.tsv`, `.server.conf`, `.managerc_contracts`, `managerc.ini`, `app.conf`, `plugins.conf`, plus legacy `colors.conf`/`.managerc_colors` (`host/project.c:1626-1643`).

---

### 1.4 Coverage Blind Spots & Live Hardening Bugs Found

#### Subsystem Runtime Coverage Heatmap
| Subsystem | Current Runtime Coverage | Critical Untested Failure Modes |
| :--- | :--- | :--- |
| `os_win32.c`, `backend_win32_d3d11.c` | **0% in CI** (compile-only) | WinHTTP TLS/proxy/redirect, WASAPI hot-swap, D3D11 device-lost, GDI SW renderer, UTF-16 long paths, atomic swap/relaunch |
| `backend_x11_gl.c` | **0%** (headless bypasses X11/GL) | GL 3.3 Core shaders, MIT-SHM `XShmPutImage`, XIM/IME UTF-8 input, XDND drag-drop, `FASTC_SW_RENDER=1` XImage |
| `audio.c` | **Stub counter only** | ALSA/OSS devices, ring-buffer wraparound, resampling, thread safety |
| `mpris_linux.c` | **0%** | Entire D-Bus service & disconnect handling |
| `export/` (`main.c`, WASM) | **~0%** (standalone test skips; WASM compile-only) | Standalone vs supervised parity; actual WASM execution in Node/browser |
| `third_party/audio/` (46k LOC) | **Happy-path only** (1 corrupt `.sf2` test) | Truncated/fuzzed MP3, FLAC, WAV, OGG, Opus, M4A, MP4, WebM, MIDI, SF2/SF3 |
| `updater.c` / `update_server.c` | **Good happy-path** | Partial HTTP reads, slowloris, malformed Range, expired manifest freeze, key rotation (`pubkey2`), concurrent server load, disk-full swap |
| `config_ini.c`, `window_state.c`, `text_ops.c`, `lanes.c`, `handoff.c`, `recorder.c`, `stdio_transport.c` | **Indirect only (0 unit tests)** | Corrupt/truncated config files, disk-full writes, UTF-8 boundary cases, malformed ctl protocol |

#### Concrete Reliability & Hardening Bugs Surfaced by This Audit
| Severity | Location | Finding |
| :--- | :--- | :--- |
| **CRITICAL** | `export/main.c:545-550` | **Shutdown UAF:** Calls `audio_shutdown()` (freeing `g_audio.ring`) *before* `media_shutdown()` joins `media_playback_thread`, which still writes to `audio_capture_push()`. (`host/main.c:718-720` has the correct order.) |
| **CRITICAL** | `third_party/audio/tsf.h:1872-1874` | **OOM heap OOB:** Increments `f->voiceNum += 4` *before* checking `TSF_REALLOC` return value; failed realloc leaves `voiceNum` larger than buffer. |
| **HIGH** | `third_party/audio/tsf.h:979` | **SF3 dangling-pointer UAF / double-free:** `tsf_decode_ogg` returns early on decode failure without updating `*pRes` after a prior `realloc`, so callers free a stale pointer. |
| **HIGH** | `CMakeLists.txt` (all release targets) | **Aborting `assert()` in production:** `NDEBUG` is never defined; `stb_vorbis.c` (26 `assert()`s), `dr_wav.h`, `dr_mp3.h`, and `dr_flac.h` can `SIGABRT` standalone apps on malformed media files. |
| **HIGH** | `host/updater.c:1377-1420` | **Uninitialized `pend_path` unlink:** If `updater_state_file()` returns 0, error paths pass uninitialized stack memory to `os_file_remove(pend_path)`. |
| **HIGH** | `host/audio.c:54-134` | **Data race on `g_audio.ring`:** `media_playback_thread` (`audio_capture_push`) and main thread (`audio_analyze`) concurrently access non-atomic ring fields without a lock. |
| **HIGH** | `host/os.h:151-158` | **`OutBuf` overflow & OOM abort:** `o->len + n + 1` has no overflow guard (doubling loop can wrap to 0 and infinite-loop) and `OS_ASSERT` calls `os_abort()` on OOM instead of returning an error. |
| **HIGH** | `host/os_win32.c:758` & `host/os_linux.c:556-576` | **Persistence fragility:** Linux atomic writes omit `fsync(fd)` + `fsync(dir_fd)`; Win32 atomic temp path uses only PID (`%s.tmp.%u`), colliding if two threads persist the same file; `media_state.c:1286` / `update_server.c:861` ignore write failures and can overwrite files with 0 bytes if `out.data == NULL`; **zero multi-instance locking** (`flock`/`CreateMutexW`) lets two open windows clobber `state.ini`/`meta.tsv`/updates. |
| **HIGH** | `export/main.c` + `CMakeLists.txt:241` | **No standalone crash resilience:** `export/main.c` installs no crash handler (`os_install_crash_signals` / `SetUnhandledExceptionFilter` / minidump), strips unwind tables (`-fno-unwind-tables`), and has no crash-loop safe mode or corrupt-state quarantine outside fresh self-updates. |
| **MEDIUM** | `include/base.h:80`, `host/media_state.c:1311,1343`, `host/media_soundfont.c:64,137` | `Clamp()` propagates `NaN` (corrupt `state.ini` volume or decoder sample); unchecked `os_strdup()` NULL returns; `updater.c:294-307` silently drops `updater.conf` if `>= 768` bytes; `alsa_load_lib` (`audio.c:212`) leaks `dlopen` handle on partial `dlsym` failure. |

---

## Part II — SOTA Research Benchmark (Hardened C Verification & Toolchains)

How best-in-class reliability-obsessed systems projects (**SQLite**, **TigerBeetle**, **OpenSSF**, modern C/Zig toolchains) achieve "never fails the user" while keeping CI fast:

1. **Deterministic Simulation Testing (DST) & Fault Injection (SQLite + TigerBeetle VOPR):**
   - Separate a **pure functional core** (parsers, state machines, playlist/sync logic, manifest verification, persistence serializers) from an **imperative shell** (OS files, clocks, sockets, threads).
   - Inject a tiny virtualized OS/VFS/Clock/HTTP interface during tests so one C binary can simulate **disk-full, `EIO`, torn writes, power-loss mid-rename, partial HTTP reads, dropped connections, clock skew, and rapid user click/undo sequences** deterministically with a seed—compressing hours of real-world chaos into milliseconds of reproducible C tests.
2. **Always-On Cheap Invariants vs. Never-Abort Untrusted Input:**
   - **TigerBeetle's rule:** Keep internal program-invariant assertions active in production (or fail-closed with clean recovery), **never** rely on `assert()` to validate untrusted files/network bytes. Untrusted decoders (`stb_vorbis`, `dr_*`, `tsf`, HTTP/INI parsers) must return clean error codes—never `SIGABRT`.
3. **OpenSSF Compiler Hardening Baseline (C11/GNU11):**
   - Compile: `-O2` (or `-Os`), `-Wall -Wextra -Wformat=2 -Werror=format-security -Wimplicit-fallthrough`, `-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3` (or `=2` on older glibc/MinGW), `-fstack-protector-strong`, `-fstack-clash-protection`, `-ftrivial-auto-var-init=zero`, `-fno-delete-null-pointer-checks`, `-fstrict-flex-arrays=3`.
   - Link (Linux/ELF): `-Wl,-z,relro,-z,now -Wl,-z,noexecstack -Wl,--as-needed`.
   - Link (Win64/PE): `-Wl,--nxcompat -Wl,--dynamicbase -Wl,--high-entropy-va -Wl,--tsaware`.
4. **Sanitizers + Multi-Target Fuzzing ("Sanitizers + libFuzzer" Golden Pair):**
   - Compile unit tests and parser harnesses under `-fsanitize=address,undefined -fno-sanitize-recover=all` (ASan+UBSan) and `-fsanitize=thread` (TSan for `media*`/`audio`/`updater`/`update_server`).
   - Use in-process `libFuzzer` (`-fsanitize=fuzzer,address,undefined`) with a checked-in minimized corpus (runs in <2s in CI as a regression gate, and runs deep mutation loops nightly/locally) across every binary/text parser.
5. **Automated MISRA / JPL Power-of-10 & AST Static Analysis:**
   - Enforce structural rules automatically instead of relying on prose in `AGENTS.md`: **fast shift-left** (`tree-sitter` or Python AST/call-graph check for direct/indirect recursion and unbounded `while (1)`/`for (;;)` outside whitelisted event loops) + **`clang-tidy`** (`bugprone-*`, `cert-*`, `clang-analyzer-*`) consuming `build/native/compile_commands.json`.
6. **SOTA Fast CI Toolchains:**
   - **Near-term (staying on CMake+Ninja):** `ccache` (`hendrikmuhs/ccache-action`) or `sccache` + `lld`/`mold` linker + `-flto=auto` + selective `CMAKE_UNITY_BUILD` on large vendored libraries + parallel CI jobs + `paths-ignore` + **Wine64 + Xvfb** runtime testing on `ubuntu-latest` (no pricey Windows runner required).
   - **Hermetic single-toolchain alternative (`zig cc` / `build.zig`):** Bundles Clang/LLVM + MinGW-w64 headers + musl/glibc + WASM32 + built-in content-addressed build cache in one ~50 MB download, eliminating `apt-get` toolchain drift and enabling Linux musl, Win64, FreeBSD, and WASM32 cross-compilation from one compiler.

---

## Part III — Aggressive Third-Party Library Elimination Plan

Every vendored library in `third_party/` is currently compiled with `-w`, bypasses FastC's `base.h` / `scratch.c` / `os.h` architecture, and brings dead encoders, `assert()`-aborts, `stdio` calls, or heap fragmentation. Replacing general-purpose third-party code with **small, purpose-built, hardened FastC-native implementations** shrinks codebase size, cuts compile time, reduces binary size, and brings critical parsers under our full warning, MISRA, ASan/UBSan, and `libFuzzer` discipline.

### 3.1 Complete `third_party/` Inventory & Replacement Matrix

*(Total external vendored code: **251,192 LOC** across 250 files, excluding FastC's own 8,682-LOC glue in `codecs_impl.c`, `container_codecs.c`, `midi_decoder.c`, and `updater_crypto.c`.)*

| Library | Total LOC (Compiled) | Compiled Size (`-O2` / `-Os`) | API Actually Used | Hazards (`assert` / `malloc` / `stdio` / `while(1)`) | FastC-Native Replacement | Est. Native LOC | Wave / Verdict |
| :--- | :---: | :---: | :--- | :---: | :--- | :---: | :--- |
| **`unravel/`** | 140,283 (102,604) | 672.4 KB (`-O0`) | 12 funcs + 4 types (flat POD schema, wire, migrate) | `0` / `68` / `1,261` / — *(plus hangs on inline comments!)* | `host/schema.c`: flat POD C11 struct parser, offset/size introspector, wire codec, name-matched migrator | ~600–900 | **Wave A — Replace Now** |
| **`stb_image_write.h`** | 1,932 | 33.5 KB (in `fastc`) | **1 call site**: `stbi_write_png` (RGB8) | `9` / `31` / `5` / — *(dead BMP/TGA/HDR/JPG encoders!)* | `host/png_write.c`: zero-malloc RGB8 PNG writer (CRC32 + Adler32 + stored/fixed DEFLATE) | ~180–250 | **Wave A — Replace Now** |
| **`dr_wav.h`** | 8,704 | 64.8 / 44.3 KB | 3 funcs (`init`, `read_f32`, `seek`) | `108` / `9` / `16*` / `5` *(dead WAV/RF64/W64 writer!)* | `host/codec_wav.c`: RIFF/RF64/W64 + PCM 8/16/24/32 + f32/f64 + IMA/MS-ADPCM + a/u-law | ~250–350 | **Wave A — Replace Now** |
| **`spall.h`** | 361 | inline | 8 funcs + 6 packed wire structs | `0` / `0` / `6` / `0` | `host/prof_wire.h`: 6 packed structs + callback buffer emitter (zero `<stdio.h>`) | ~180–220 | **Wave A — Replace Now** |
| **`dr_flac.h`** | 13,096 | 86.2 / 69.3 KB | 3 funcs (`open`, `read_f32`, `seek`) | `166` / `9` / `16*` / `24` *(24.5 KB unrolled Rice macro blob)* | `host/codec_flac.c`: RFC 9639 FIXED/LPC + Rice + channel decorrelation + CRC-8/16 + SEEKTABLE | ~700–1,000 | **Wave B — Replace Medium-Term** |
| **`tsf.h`** | 2,352 | 28.7 / 24.3 KB | 13 funcs (SF2/SF3 synth) | `0` / **`54`** / `4*` / — *(2 live UAF/OOB bugs + strict-aliasing UB)* | `host/midi_sf2.c`: bounded RIFF `pdta`/`sdta` parser + fixed-pool voice/DAHDSR/biquad mixer on `scratch` | ~900–1,300 | **Wave B — Replace Medium-Term** |
| **`dr_mp3.h`** | 5,241 | 46.6 / 31.8 KB | 4 funcs (`init`, `count`, `read_f32`, `seek`) | `45` / `7` / `12*` / `8` *(unused Layer I/II compiled in)* | `host/codec_mp3.c`: Layer III-only (Huffman, bit reservoir, IMDCT, 32-band filterbank, Xing/VBRI) | ~1,400–2,000 | **Wave C — Replace Long-Term** |
| **`stb_vorbis.c`** | 5,720 (**×2!**) | **~122 / ~92 KB** *(compiled twice!)* | Pull (6 funcs) + Push (4 funcs) + `open_memory` (SF3) | `28` / `18` / `15` / `5` + **4 `alloca()`** *(missing `NO_STDIO` in `codecs_impl.c`)* | **Step 1 (Immediate):** dedup to 1 build + `NO_STDIO` + remove `alloca`. **Step 2:** native Vorbis I decoder | ~2,500–3,500 | **Wave A Dedup → Wave C Replace** |
| **`stb_truetype.h`** | 5,321 | Win32 + no-FT Linux | 5–8 funcs (glyph metrics + rasterize) | `56` / `44` / `7` / `4` *(carries unused CFF/pack/SDF)* | `host/ttf_raster.c`: TrueType `cmap`/`hmtx`/`kern`/`loca`/`glyf` + analytical AA scanline rasterizer (or Win32 DirectWrite/GDI `GetGlyphOutlineW`) | ~1,200–2,000 | **Wave C — Replace Long-Term** |
| **`opl.h`** | 2,896 | 23.3 / 17.6 KB | 8 funcs (OPL3 FM synth) | **`0`** / `4` / `13` (unused) / `0` | Strip unused `stdio` bank loaders; keep YMF262 emulator + DOSMid GM bank | — | **Keep / Minimal-Audit** |
| **`monocypher*.c`** | 3,952 | 40.0 KB (`fastc`) / ~15 KB (`--gc-sections`) | **4 funcs**: `key_pair`, `sign`, `check`, `wipe` | **`0` / `0` / `0` / `0`** (audited constant-time C) | Never roll your own Ed25519; add `-Wl,--gc-sections` on `fastc` to drop ~25 KB unused primitives | — | **Keep / Hard Boundary (Crypto)** |
| **`zstddeclib.c`** | 25,546 | 100.7 KB (`-Os`) | 6 funcs (`DCtx` + `refPrefix` delta) | `244*` / `15` / `5` / `8` (already stripped) | Switch `ZSTD_createDCtx` → `ZSTD_initStaticDCtx` on scratch buffer; fuzz with `libFuzzer` | — | **Keep / Hard Boundary (RFC 8878)** |
| **`opus/` (libopus)** | 36,936 | 197.6 / 126.7 KB | 8 funcs (stereo + multistream decode) | `191*` / `40` / `63` / `6` | Drop `celt/entenc.c` if decoder-unused; unify to single `-Os` lib; fuzz with `libFuzzer` | — | **Keep / Hard Boundary (RFC 6716)** |

*\* = guarded off by existing `#define`s (`NO_STDIO` / non-debug) in at least one target.*

### 3.2 Cumulative Impact of Third-Party Elimination

| Milestone | Third-Party LOC Removed | Remaining `third_party/` LOC | Compiled Code Saved | Key Quality & Complexity Wins |
| :--- | ---: | ---: | :---: | :--- |
| **Baseline** | 0 | **251,192** | 0 | 13 `-w` libraries; 49 `-O0` `unravel` files; `stb_vorbis` compiled 2×; `fastc` missing `--gc-sections` |
| **After Wave A** (`unravel`, `stb_image_write`, `dr_wav`, `spall`, `stb_vorbis` dedup, `fastc --gc-sections`) | **-151,280 (-60%)** | **99,912** | **~820 KB** | Deletes 49 `-O0 -w` files + `dependable_c.h` bug + comment-hang workaround + 117 asserts + 1,272 stdio calls + dead JPEG/WAV writers |
| **After Wave B** (`dr_flac`, `tsf`) | **-166,728 (-66%)** | **84,464** | **~930 KB** | Deletes 166 more asserts, 63 more `malloc`s, 24 `while(1)` loops, and `tsf.h`'s OOM/SF3/aliasing hazards |
| **After Wave C** (`dr_mp3`, `stb_vorbis`, `stb_truetype`) | **-183,010 (-73%)** | **68,182** | **~1.1 MB** | Only **4** hardened, high-complexity boundaries remain (`monocypher`, `zstddeclib`, `libopus`, `opl.h`) — zero `stb_*`, zero `dr_*`, zero `unravel`, zero `alloca()` |

### 3.3 Mandatory Engineering Standard for Every Native Replacement

To ensure every replacement is strictly **more reliable** (not just smaller) than the library it replaces:
1. **Built strictly on FastC internals:** Uses `include/base.h` (Wellons types, `Str8`, `Slice`, safe checked arithmetic), `host/scratch.c` arenas (zero `malloc`/`free` in decode/parse paths wherever bounded), and `host/os.h` (zero `<stdio.h>`).
2. **MISRA / JPL Power-of-10 compliant:** Zero recursion, statically bounded loops with forward-progress assertions, zero `-w` suppression (must compile clean under `-Wall -Wextra -Wshadow -Wconversion -Werror=format`), zero `assert()`-aborts on untrusted input.
3. **Differential Oracle Testing BEFORE Deleting the Old Library:** Keep the old library temporarily in a test-only target (`tests/diff_<name>_test.c`) and assert **bit-exact** (for `unravel` schema/migration, `png_write`, `wav`, `flac`, `spall`) or **< -90 dB RMS** (for `tsf`, `mp3`, `vorbis`) agreement across real fixtures + 10,000 randomized inputs before deleting the vendored file.
4. **Fuzz-First Gate:** Every replacement ships with a `libFuzzer` target (`-fsanitize=fuzzer,address,undefined`) run for ≥1M executions locally + checked-in corpus replayed in CI.

### 3.4 Marshal (`unravel`) Bodge Inventory & Protocol Redesign

Replacing `third_party/unravel/` with `host/schema.c` is not just a library swap—it unlocks deleting **every workaround Marshal forced across `apps/`, `plugins/`, `host/`, `include/`, and the IPC/snapshot wire protocol**:

#### A. Every Marshal-Induced Bodge to Delete
| Bodge / Limitation | Exact Root Cause in `unravel/` | Affected Code to Clean Up |
| :--- | :--- | :--- |
| **256-byte inline field/array cap** (and 256-member struct cap) | `marshal_pack_struct.c:246,381` packs `(vector << shift) - 1` into a `uint8` (silently wrapping mod 256); `marshal_parser.c:555` hardcodes `member_buffer[256]` with no bounds check | • `host/jit_host.c:401,441-444` (`schema_field_too_large`)<br>• `apps/tetris/app_state.h:21-24` + `app.c:25-26`: merge `board[256]` + `board_mid[256]` + `board_end[128]` + `CELL()` ternary macro into **`u8 board[640]`**<br>• `host/project_store.c:6-15,94-118`: delete 8-array split (`root0..3[256]`, `selected0..3[256]`) and the dummy `empty` Marshal header-`memcmp` hack<br>• `apps/musicplayer/app_state.h:53-60`: widen `upd_url_buf` (`256 → 1024`, fixes presigned CDN URL truncation) & path buffers (`256 → 512/1024`)<br>• `apps/managerc/app_state.h:2,28-30,63,106-107`: widen `path`, `query`, `decision_note`, `pending_source_path`<br>• Update `tests/recovery_test.py:140-144`, `AGENTS.md:58`, `docs/WORKFLOW.md:53` |
| **Packed-only layout (no C alignment padding) & banned nested POD structs** | Marshal emits packed offsets (`pos += w * vector` duplicated in `cmd_core.c:586` & `fault_report.c:58`), forcing `jit_host.c:819-828` to reject any struct with C alignment padding and banning nested structs | • Delete manual `pad` / `reserved` fields in `apps/managerc/app_state.h:10,103`, `decision_scanner/app_state.h:6`, `hotspots/app_state.h:5`, `plugins/host_control/app_state.h:5`<br>• Replace `apps/managerc/app_state.h`'s **35+ parallel SoA arrays** (`pane_*[15]` ×21, `tab_*[24]` ×6, `closed_tab_*[8]` ×4, `nav_*[32]` ×4) with real nested POD structs (`PaneState panes[15]`, `TabState tabs[24]`, `ClosedTabState closed_tabs[8]`, `NavEntry nav[32]`) |
| **Shadow `FrameInput` header (`host/input_schema.h`)** | 110-line duplicate of all 30 `FrameInput` fields kept solely for `dump input` (`cmd_core.c:1440`), forcing a manual `LAYOUT RULE (Marshal)` + `reserved[1]` tail byte in `include/plugin_api.h:250-288` | • **Delete `host/input_schema.h` completely** (and `input_schema_for_marshal()`); replace `dump input` with either direct `dump_frame_input(OutBuf *, const FrameInput *)` (~30 LOC) or parsing `include/plugin_api.h` directly |
| **Comment-stripping & Wellons type-rewriting preprocessors** | `marshal_parser_from_c_code()` **hangs on inline struct comments** and doesn't understand `u8..u64`/`i8..i64`/`f32`/`b32`, `#define`, or `enum` | • Delete duplicate comment-strippers (`host/jit_host.c:247-288,314-336`) and `translate_wellons_schema_types()` (`L200-244`); let `host/schema.c` parse C11 comments, Wellons types, `enum`s, and `#define` array sizes natively |
| **`dependable_c.h` include & `-Ithird_party/unravel` sprawl** | `include/plugin_api.h:10` includes `dependable_c.h` (broken `#elif ` at `L24`, leaks `<stdint.h>`), pulling `-Ithird_party/unravel` into CMake, `libtcc`, async `clang`, and WASM | • Remove `#include "dependable_c.h"` from `include/plugin_api.h:10`, delete `cmake/UnravelSources.cmake` & `-Ithird_party/unravel` everywhere, delete dead `#include "marshal.h"` in `host/guest.c:17`, and drop `int8..uint64` Marshal compat aliases in `include/base.h:55-63` |
| **`open_memstream` / `FILE *` capture hack for `dump state`** | `marshal_print()` only prints to `FILE *`, forcing `os_capture_file_stream()` (`host/os_linux.c:176-190`, unimplemented on Win32) + double-parse + bytecode VM compile + line-reparse filter just to print one field | • Delete `os_capture_file_stream()` (`host/os.h:95`, `host/os_linux.c:176-190`) and dead `cmd_execute_marshal` (`0x01` packet in `cmd_core.c:9,679,2050`); format directly into `OutBuf` with native per-field filtering (`schema_dump()`) |

#### B. Unified Versioned Schema & Migration Protocol (`host/schema.c`, `FCSC` v1)

Designing versioning and cross-boundary migration in from day one costs only ~200 extra lines over a hot-reload-only codec and gives FastC **one canonical schema & migration engine** across all four boundaries:
1. **Hot-reload & Snapshot/Handoff** (`AppState`, `PluginState`, `GMSG_SNAPSHOT`/`GMSG_RESTORE`, `handoff.c`).
2. **On-disk user config & app state across app versions** (both human-editable INI/KV text configs like `managerc.ini`/`window.conf`/`updater.conf`/`state.ini` AND compact binary state/cache files, with lossless rollback safety).
3. **Plugin ↔ App ↔ Platform boundaries** (versioned `PluginState`, plugin outbox messages, and eventually `HostAPI` view structs like `MediaView`/`ProjectView`/`UpdaterView` — ending lockstep ABI breaks when a plugin, app, or `fastc` host is upgraded independently).
4. **Cross-platform portability** (Linux, Windows, FreeBSD, WASM — strictly explicit little-endian wire encoding with zero C compiler padding leakage).

##### 1. Cached C11 Flat-POD Reflection (`FcSchema`)
- Parse `app_state.h` (or compile-time static `FcFieldDesc[]` tables for platform/config structs) **once** and cache on `LoadedModule` / `committed` (eliminating double-parsing on every snapshot, restore, `dump state`, `diff state`, and `fault`).
- Compute **true C11 natural alignment** (`alignof`/`offsetof`, including nested POD structs and trailing padding) so `sizeof(T)` always matches C11 without manual padding rules.
- Every schema carries `(u64 schema_id, u32 schema_ver, u64 schema_hash)`:
  - `schema_id`: 64-bit FNV-1a of logical name (e.g. `"musicplayer.AppState"`, `"musicplayer.Config"`, `"fastc.WindowState"`, `"fastc.MediaView"`).
  - `schema_ver`: explicit monotonic semantic version (`1, 2, 3, ...`, optional via `/* @schema_version(N) */` or macro, default `1`).
  - `schema_hash`: 64-bit FNV-1a of the canonical field table — enables $O(1)$ exact-match checks.

##### 2. Self-Describing Portable Binary Envelope (`FCSC` v1) + Text Config Projection
```
Header (32 bytes, explicit little-endian):
  magic[4]       = "FCSC"
  wire_ver       = u16 (1)
  flags          = u16 (HAS_SCHEMA_TABLE | PAYLOAD_NATIVE_FAST | HAS_UNKNOWN_TAIL)
  schema_id      = u64
  schema_ver     = u32
  schema_hash    = u64
  crc32          = u32 (CRC32 over header[0..28] + schema table + payload)

Section 1 — Canonical Field Table (always present on disk & cross-version/cross-boundary; optional on same-generation IPC fast-path):
  field_count    = u32 (hard cap FC_SCHEMA_MAX_FIELDS = 1024)
  fields[]       = { u64 path_hash, u16 path_len, u8 path[], u8 type_id, u8 flags,
                     u32 count, u16 elem_size, u32 wire_offset }  // u32 count => NO 256-byte cap!

Section 2 — Payload (packed little-endian canonical bytes, <= FC_SCHEMA_MAX_BYTES; or raw native bytes iff flags & PAYLOAD_NATIVE_FAST && matching schema_hash)
```
- **Same-hash IPC fast path (`GMSG_SNAPSHOT` within same generation / matching plugin ABI):** Single CRC32 check + `memcpy` (zero parsing, zero heap allocs).
- **Cross-version / on-disk / cross-boundary path:** Portable packed little-endian wire layout + embedded field table; unloaded aux plugins (`host/plugins.c:454`) validate cleanly from header bounds + CRC32 without needing a loaded schema pointer.
- **Unified Text Projection (for user-editable configs):** The same `FcSchema` drives `fc_schema_load_ini()` / `fc_schema_save_ini()` (replacing ad-hoc parsers for `window.conf`, `updater.conf`, `.server.conf`, `state.ini`, `project_store.c`, `managerc.ini`) with a header line `# fc_schema=<id> v<schema_ver>` and **unknown-key preservation**.

##### 3. Three-Tier Versioned Migration & Rollback-Safe Upgrades
1. **Tier 1 — Automatic Structural Migration (handles ~95% of changes with zero code):**
   - Matches fields by canonical dotted path (`volume`, `panes[3].scroll`).
   - Handles added fields (explicit default or zero-init), removed fields (safely skipped), reordered fields, array resize (copies `min(old, new)` elements, preserves NUL terminator for UTF-8 strings), nested struct evolution, and numeric widening/narrowing with clamping + `NaN` guards.
2. **Tier 2 — Declarative Rename / Alias Table (`FcFieldAlias`):**
   - `{ "old.path", "new.path" }` (or `/* @rename_from(old_name) */` comment in `app_state.h`) so renaming e.g. `name → filename` or `board_mid → board` preserves user state automatically across hot-reload, app upgrades, and plugin updates.
3. **Tier 3 — Monotonic Versioned Migration Steps (`schema_ver` `v1 → v2 → ... → vN`):**
   - Optional bounded step chain `typedef b32 (*FcMigrateStepFn)(FcDoc *doc, u32 from_ver, u32 to_ver)` for non-trivial semantic changes (unit conversions, splitting/merging fields, legacy format upgrades like `state.ini` v1 → v2).
4. **Rollback-Safe On-Disk Upgrades (pairs with Auto-Updater 2-crash rollback):**
   - Before writing a migrated on-disk config/state file with `new_ver > old_ver`, atomically snapshot `<file>.v<old_ver>.bak` (one backup per prior major schema version).
   - Both text and binary readers tolerate unknown future fields cleanly (and text writers preserve unknown keys), so rolling back `v0.4.0 → v0.3.0` never corrupts or wipes user preferences.
5. **Shrink `GuestShared` SHM (`host/guest.c:76-87`):**
   - Stop statically reserving two 16 MiB `GMSG_MAX_PAYLOAD` buffers (`32+ MiB`) inside `fastc-crash`; size state/undo staging dynamically to actual module `state_size` (typically a few KiB).

---

## Part IV — Layered Improvement Roadmap

### Layer 0 — Immediate Bug & Hardening Fixes *(Effort: 0.5–1 day | Risk: Low | Impact: Critical)*
Fix the live memory-safety, concurrency, and persistence bugs already identified before adding more features:
1. **Fix standalone shutdown UAF:** Swap `media_shutdown()` before `audio_shutdown()` in `export/main.c:545-550` (matching `host/main.c:718-720`).
2. **Fix `g_audio.ring` data race & `dlclose` leak:** Guard `audio_capture_push`/`audio_analyze` with a lightweight spin/mutex or SPSC atomics (`host/audio.c:54-134`); `dlclose(lib)` on partial `dlsym` failure (`host/audio.c:212-215`).
3. **Fix `tsf.h` memory-safety bugs:** Patch `f->voiceNum` pre-increment (`tsf.h:1872-1874`), update `*pRes = res` before error returns in `tsf_decode_ogg` (`tsf.h:979`), and bounds-check `channel` / `newVoiceNum` (`tsf.h:1811,2038`).
4. **Eliminate production `SIGABRT` in third-party decoders:** Define `DRWAV_ASSERT(x)`, `DRMP3_ASSERT(x)`, `DRFLAC_ASSERT(x)`, and `NDEBUG` (or custom non-aborting macro) on `fc_thirdparty_codecs*` so crafted audio files return errors instead of aborting.
5. **Fix `host/updater.c:1377` uninit `pend_path`**, `updater.conf` 768-byte silent truncation, `host/os.h:151-158` `OutBuf` overflow/OOM-abort (return `b32` error instead of `os_abort`), and `NaN`-safe `Clamp` (`include/base.h:80`).
6. **Harden atomic persistence:** Add `fsync(fd)` + directory `fsync()` to Linux `os_file_write_atomic_parts` (`host/os_linux.c:556`), add `GetCurrentThreadId()` + atomic counter to Win32 temp path (`host/os_win32.c:758`), never overwrite files when `out.data == NULL`, and check write return values.
7. **Fix the 10-second timeout waste in `test-updater`:** In `host/update_server.c:1309`, fast-reject non-ASCII/TLS ClientHello byte (`0x16`) with immediate `400`/close instead of stalling 5,000 ms for `\r\n\r\n` — **cuts `test-updater` from 10.8s → ~0.9s** and also hardens the real server against HTTPS-to-HTTP hangs!

---

### Layer 1 — Fast CI, Test Restructure & Third-Party Wave A Quick Wins *(Effort: 2–3 days | Risk: Low | Impact: ~70% Faster CI, -151k Vendored LOC)*
Eliminate redundant compilation, idle CPU cores, and the lowest-risk/highest-bloat vendored libraries:
1. **Deduplicate `native` static libraries in `CMakeLists.txt` (cuts 132 redundant compiles → ~10) + enable `-Wl,--gc-sections` on `bin/fastc`:**
   - Extract `fc_host_core` (`os_linux.c`, `prof.c`, `scratch.c`, `window_state.c`, `config_ini.c`, `updater.c`, `update_server.c`, `decisions.c`) and `fc_host_ui` (`ui.c`, `ui_widgets.c`, `input.c`) linked by `fastc`, CLI tools, and all C unit tests.
   - Collapse `fc_opus`/`fc_opus_opt` and `fc_thirdparty_codecs`/`fc_thirdparty_codecs_opt` to one `-Os` library each (saves **79 compiles** immediately; Opus/codecs already use `-ffunction-sections -fdata-sections`).
   - Pass `FastCAppMeta` struct from a tiny generated/per-app 10-line stub so `export/main.c` and `export/guest_adapter.c` compile **once** per platform instead of 5× (saves **19 compiles** across native/win64/wasm32).
   - Add `-Wl,--gc-sections` to `bin/fastc` (strips ~25 KB unused Monocypher primitives & dead helpers immediately).
2. **Third-Party Wave A Elimination (deletes ~151k LOC / ~820 KB compiled code):**
   - Replace `third_party/stb/stb_image_write.h` (1,932 LOC / 33.5 KB) with `host/png_write.c` (~200 LOC, zero malloc).
   - Replace `third_party/audio/dr_wav.h` (8,704 LOC / 44–65 KB, 108 asserts) with `host/codec_wav.c` (~300 LOC, zero malloc, bounded loops, bit-exact differential test against `dr_wav` before removal).
   - Replace `third_party/spall.h` (361 LOC) with `host/prof_wire.h` (~200 LOC, zero `<stdio.h>`).
   - Deduplicate `stb_vorbis.c` (compiled **twice** today!) into one shared build with `STB_VORBIS_NO_STDIO` and no `alloca()` (~45–60 KB saved immediately).
   - Replace `third_party/unravel/` (**140,283 LOC / 672 KB / 49 `-O0 -w` files**) with `host/schema.c` (~700–1,100 LOC unified versioned `FcSchema` / `FCSC` v1 engine from Section 3.4: true C11 alignment, nested POD structs, `#define`/`enum`/comment support, cached reflection, `OutBuf` dump/diff, portable little-endian binary envelope + INI text projection, 3-tier versioned migration with rename aliases & `.v<old>.bak` rollback safety) — then immediately delete **all Wave A Marshal bodges**: the 256-byte cap (`jit_host.c`), `tetris` 3-way split `board` + `CELL()` macro, `project_store.c` 8-way split + dummy `memcmp`, `musicplayer` 256-byte `upd_url_buf`/path caps, `host/input_schema.h`, `dependable_c.h` + `-Ithird_party/unravel`, `os_capture_file_stream()`, dead `cmd_execute_marshal`, duplicate comment-strippers, and `translate_wellons_schema_types()`.
3. **Add `ccache` + `lld`/`mold` + `-flto=auto` + `UNITY_BUILD` on `fc_opus`:**
   - Wire `hendrikmuhs/ccache-action` + `CMAKE_C_COMPILER_LAUNCHER=ccache` in both `ci.yml` and `release.yml`.
   - Enable `UNITY_BUILD ON` (`UNITY_BUILD_BATCH_SIZE 16`) on `fc_opus` (76 files → 5 batches).
   - Add `-flto=auto` on Win64 links and `-fuse-ld=lld` on Linux.
4. **Parallelize & slim `ci.yml` and `release.yml`:**
   - Split `ci.yml` into 3 parallel jobs (`native-test`, `win64`, `wasm32`) and add `paths-ignore: ['**/*.md', 'docs/**']`.
   - Exclude `gate:cross` from `ci.yml` (`ctest -E '^gate:cross$'`) since `win64` and `wasm32` already perform full compiles (keep `gate:cross` for local `make gate`, and sync its stale TU list).
   - Fix `scripts/release_ci.py:157` so `musicplayer` builds only `fc_release`, `app_musicplayer`, and `fastc`—not `build_tests` (**saves 45+ unused TUs**).
5. **Fix test scheduling, wasted clang spawns, and Python test overhead:**
   - Set `FASTC_NO_CLANG=1` by default in CTest for all tests except `gate:clang` (eliminates **48 wasted `clang` spawns**). Expand `gate:clang` to directly check all `apps/*/app.c` and `plugins/*/app.c` (no Host spawns needed).
   - Split `tests/musicplayer_test.py` (2,396 LOC, 29.3s) into **3–4 focused parallel CTest shards** (`test-musicplayer-core`, `test-musicplayer-media`, `test-musicplayer-tags-sf`) with accurate `COST` weights (cuts critical path from **29.3s → ~9s**).
   - Consolidate the 5 duplicate Python `FastCSession` drivers into `tests/fastc_harness.py`, replace 2.6s of fixed `time.sleep` calls with state-driven polling, fix the hardcoded `/tmp/prospero-1000/...` path in `recovery_test.py:21`, and stop `decisions_test.c` from depending on live git history.

*Expected result after Layer 1:* Local `make test-all` drops from **39s → ~10–12s**; warm `ci.yml` drops from **132s → ~30–40s** (and **0s** on docs-only commits); total CI compiles drop from **721 → ~190** (with ~90% `ccache` hit rate on incremental pushes); `third_party/` shrinks by **60%**!

---

### Layer 2 — Hardened Verification, Sanitizers, Fuzzing & Real Cross-Platform CI *(Effort: 3–5 days | Risk: Low–Med | Impact: Transformational Reliability)*
Close every major blind spot so bugs are caught in CI, never by end users:
1. **Enable OpenSSF Compiler & Linker Hardening Flags:**
   - Linux/FreeBSD (`native` & exports): `-fstack-protector-strong -D_FORTIFY_SOURCE=2 -ftrivial-auto-var-init=zero -fno-delete-null-pointer-checks -Wl,-z,relro,-z,now -Wl,-z,noexecstack`. Keep `-funwind-tables` (or compact `.eh_frame`) on standalone Linux exports for crash traces (~15–25 KB cost).
   - Win64 (`win64` preset): `-fstack-protector-strong -D_FORTIFY_SOURCE=2 -ftrivial-auto-var-init=zero -fno-delete-null-pointer-checks -Wl,--nxcompat -Wl,--dynamicbase -Wl,--high-entropy-va -Wl,--tsaware`.
   - Enable `-Wshadow -Wconversion` (progressively, starting with `host/` and `apps/`).
2. **Add `asan-ubsan` and `tsan` CMake Presets + CI Job:**
   - `cmake --preset asan` (`-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all`): runs all C unit tests + `test-updater` + `test-musicplayer` (headless) on every PR/push. Catches heap/stack OOB, UAF, signed overflow, alignment, and leaks automatically.
   - `cmake --preset tsan` (`-O1 -g -fsanitize=thread`): runs a dedicated multi-threaded stress harness for `media_scan`/`media_playback`/`audio_capture`/`updater`/`update_server`.
3. **Add In-Process `libFuzzer` Harnesses + Checked-In Crash Corpus:**
   - Create `tests/fuzz/` with 6 small (<50-line) `LLVMFuzzerTestOneInput` targets compiled with `-fsanitize=fuzzer,address,undefined`:
     1. `fuzz_audio_probe` (`media_codec_probe_fast` + open/decode 256 frames across MP3/FLAC/WAV/OGG/Opus/M4A/MP4/WebM/MIDI)
     2. `fuzz_soundfont` (`tsf_load_memory` + `midi_sf_probe_info`)
     3. `fuzz_updater_manifest` (`manifest` parser + Ed25519 + `zstd` patch decoder)
     4. `fuzz_http_request` (`update_server` HTTP/Range/auth parser)
     5. `fuzz_drawstream_wire` (`DrawStream` wire decoder)
     6. `fuzz_config_ini` (`config_ini`, `state.ini`, `meta.tsv`, `.users.tsv`)
   - In CI: replay the entire minimized seed + regression corpus under ASan+UBSan in **<2 seconds**; run scheduled/local deep fuzzing to grow the corpus.
4. **Execute Windows & WASM Binaries in CI (End Compile-Only Blindness):**
   - **Win64 in CI:** Run `xvfb-run wine64 bin/musicplayer.exe --headless` / `--version` + a new Windows C unit test (`os_win32` long paths, atomic writes, WinHTTP mock, `FASTC_SW_RENDER=1` GDI pixel-ink check) right inside the `win64` Linux job.
   - **WASM32 in CI:** Run a Node.js harness instantiating `bin/tetris.wasm` with a mocked Canvas2D context (`export/wasm_host.js`), stepping 10 frames and asserting non-zero draw commands and zero traps.
5. **Enforce MISRA / JPL Power-of-10 Automatically & Add Coverage:**
   - Extend `scripts/style_check.py` (or add a tiny `scripts/safety_check.py` using `clang -ast-dump=json` / `tree-sitter`) to **actually enforce**:
     - Zero direct or indirect recursion (call-graph cycle check on hand-written `host/`, `apps/`, `plugins/`, `export/`).
     - Zero unannotated `while (1)` / `for (;;)` loops (require explicit `/* event-loop */` or bounded counter).
     - Zero unchecked `malloc`/`calloc`/`realloc`/`os_strdup` returns.
   - Add `clang-tidy` (`bugprone-*`, `cert-*`, `clang-analyzer-*`) in CI on changed files via `compile_commands.json`, and `llvm-cov` line/branch coverage summary so untested subsystems stay visible.
6. **De-flake `gate:perf` (32.5% → <1%):**
   - Replace wall-clock single-run thresholds with deterministic counters (draw command count, arena peak bytes, layout widget count, `malloc` count per frame) as hard CI gates, and run timing checks with median-of-3 / generous CI headroom only on isolated runners.
7. **Standalone App Hardening (MusicPlayer & Future Exports):**
   - **Single-instance lock** (`flock` on Linux/BSD, `CreateMutexW` on Windows) — or focus-existing-window handoff — so two instances never race on `state.ini`/`meta.tsv`/updates.
   - **Standalone crash handler + safe mode:** Install `os_install_crash_signals` on Linux and `SetUnhandledExceptionFilter` on Windows in `export/main.c` to write a compact crash log (`crash.log`) + increment a crash-boot counter; if 2 consecutive crashes occur within 5s of launch, boot into safe mode (skipping auto-restore/last song and backing up corrupt `state.ini` → `state.ini.corrupt` instead of crash-looping forever).
   - **Implement the missing freeze-attack test** (`tests/updater_test.py:280`) + key rotation (`pubkey2`) + partial HTTP read / Range malformed tests.

---

### Layer 3 — Codebase Simplification & "Functional Core" Refactor *(Effort: 1–3 weeks | Risk: Medium | Impact: -15–25% Hand-Written LOC + Deterministic Simulation Testing)*
Attack the root causes of complexity so there is *less code to break* and *more code testable in microseconds*:
1. **Unify Rendering Backends (`host/backend_common.h`) — saves ~450–600 LOC:**
   - Move `font_tag_scale`, `utf8_next_cp`, `sdf_is_flat_vgrad`, tooltip layout/rendering, `render_draw_stream` dispatch, and the shared `stb_truetype` glyph atlas into `host/backend_common.h`; rename `backend_x11_icons.h` → `backend_icons.h`.
   - Extend `tests/sw_render_test.c` to test the exact shared `render_draw_stream` + tooltip + glyph-cache path used by both Linux and Windows.
2. **Unify Host & Export Main Loops (`host/app_loop.h`) — saves ~250–350 LOC:**
   - Share event pacing, minimized throttling, `window.conf` debounce, drag-drop routing, and MPRIS adapter between `host/main.c` and `export/main.c`. Eliminates drift bugs like the `export/main.c` shutdown UAF we just found!
3. **Functional Core / Imperative Shell + Deterministic Simulation Testing (DST):**
   - Extract pure C modules (zero mutexes, zero OS calls) for:
     - `host/updater_core.c` (manifest parser, version/seq/expiry policy, URL fallback chain, state machine)
     - `host/update_server_http.c` (HTTP request/Range parser, token auth/revocation, `.users.tsv` codec)
     - `host/media_model.c` (library indexing, filter query engine, sort, playlist/crop/undo state machine, relocation healing rules)
   - Write a **single deterministic C simulation test binary** (`tests/sim_test.c`, ~50 ms runtime) with seeded PRNG + injectable VFS/Clock/HTTP faults that hammers 10,000 random sequences of song clicks, crops, file moves/deletes, tag edits, corrupt `state.ini` reads, disk-full writes, updater disconnects, and Undo/Redo—asserting all invariants after every single step!
4. **Unify Config & On-Disk State Persistence onto `host/schema.c` + `host/config_ini.c`:**
   - Migrate `window.conf`, `updater.conf`, `.server.conf`, `state.ini`, `project_store`, and `plugins.conf` onto `FcSchema`-backed text/binary codecs with explicit `schema_ver`, unknown-key preservation, `.v<old>.bak` upgrade backups, and fuzz-tested recovery; delete legacy `colors.conf`/`.managerc_colors` (`host/project.c:1626`).
5. **Table-Driven `HostAPI` Bounds, Versioned Boundary Views & Unified `GuestCmdRing`:**
   - Drive `HostApiBoundsSnap`, `host_api_register_bounds()`, and `_bcheck_pad*` padding from one X-macro (`HOST_API_SERVICES`) in `host/host_internal.h`.
   - Attach `FcSchema` descriptors (`schema_id`, `schema_ver`, `schema_hash`) to plugin/app/platform boundary structs (`PluginState`, plugin outbox payloads, and `MediaView`/`ProjectView`/`UpdaterView`) so exact-hash matches stay zero-copy while mismatched plugin/app/host versions migrate cleanly via `fc_schema_migrate()`.
   - Consolidate the 43 `MC_*` + 11 `updater_cmd` + `recorder_cmd` + `host_ctrl_cmd` fields in `host/guest.c:46-560` into one generic `GuestCmdRing` and allocate the two 16 MiB snapshot buffers on demand instead of pinning 32+ MiB inside `GuestShared`.
6. **Decompose Monolithic App Files, Clean Up Marshal SoA Workarounds & Consolidate Worker Threads:**
   - Refactor `apps/managerc/app_state.h`'s **35+ parallel Marshal SoA arrays** (`pane_*[15]`, `tab_*[24]`, `closed_tab_*[8]`, `nav_*[32]`) into real nested POD structs (`PaneState`, `TabState`, `ClosedTabState`, `NavEntry`), widen truncated paths/notes, and delete manual `pad`/`reserved` fields across all `app_state.h` files and `FrameInput` (`include/plugin_api.h:250-288`).
   - Split `apps/musicplayer/app.c`'s 2,140-LOC `draw()` into focused modules (`mp_library.h`, `mp_playlist.h`, `mp_modals.h`, `mp_scrubber.h`) and hoist reusable split-pane table/list/modal chrome into `include/fastc_widgets.h`.
   - Consolidate the 9 separate `os_worker_create` threads (`host/`) onto 1–2 prioritized worker queues (reusing `host/lanes.c`), reducing thread stacks, mutex count (16 → ~6), and shutdown ordering bugs.
7. **Third-Party Wave B Elimination (`dr_flac.h` + `tsf.h`, deletes another 15,448 LOC / ~105 KB):**
   - Replace `third_party/audio/dr_flac.h` (13,096 LOC / 69–86 KB, 166 asserts, 24 `while(1)`) with `host/codec_flac.c` (~700–1,000 LOC RFC 9639 decoder using `scratch.c`, zero `malloc`, bit-exact differential test against `dr_flac` + `libFuzzer`).
   - Replace `third_party/audio/tsf.h` (2,352 LOC / 24–29 KB, 54 `malloc`s, aliasing UB) with `host/midi_sf2.c` (~900–1,300 LOC bounded SF2/SF3 voice pool + DAHDSR + biquad mixer on `base.h`/`scratch.c`, differential RMS + `libFuzzer`).

---

### Layer 4 — Large Architecture, Wave C Elimination & Toolchain Options *(Long-Term / High-Leverage)*

These are bigger bets worth evaluating once Layers 0–3 are in place:

#### Option A: Third-Party Wave C Elimination (`dr_mp3`, `stb_vorbis`, `stb_truetype` → -16,282 LOC)
- Replace `dr_mp3.h` (~1.4–2.0k LOC Layer-III-only decoder), `stb_vorbis.c` (~2.5–3.5k LOC Vorbis I decoder, removing the last `alloca()` calls in the repo), and `stb_truetype.h` (~1.2–2.0k LOC TrueType rasterizer or native Win32 GDI/DirectWrite glyph rasterization) — each gated by differential oracle tests + `libFuzzer`.
- Harden the **4 permanent kept boundaries** (`monocypher`, `zstddeclib`, `libopus`, `opl.h`): switch `zstddeclib` to `ZSTD_initStaticDCtx()`, strip `opl.h` unused `stdio` helpers, verify `celt/entenc.c` necessity in `libopus`, and keep all 4 continuously fuzzed.
- **End state:** Zero `unravel`, zero `stb_*`, zero `dr_*`, zero `tsf`, zero `spall.h` — `third_party/` cut by **-73%** (251k → 68k LOC) with every audio container, schema, PNG, WAV, FLAC, SF2, MP3, Vorbis, and font path native to FastC.

#### Option B: Toolchain Strategy — Optimized CMake+Ninja vs. `zig cc` vs. Meson
| Option | Build Speed & Caching | Cross-Compile (Linux/Win64/FreeBSD/WASM) | Ecosystem & Agent Ergonomics | Verdict |
| :--- | :--- | :--- | :--- | :--- |
| **1. Keep CMake + Ninja + `ccache` + `lld` + `UNITY_BUILD`** | Very fast warm builds (seconds) | Requires `clang` + `mingw-w64` + `lld` + FreeBSD sysroot separately | Already working; universal; `compile_commands.json` native | **Best near-term (Layer 1)** — 80% of the win with 10% of the churn. |
| **2. CMake + Ninja using `zig cc` as compiler** | Built-in Zig content-addressed cache + fast incremental | **Exceptional:** One ~50 MB download cross-compiles Linux **pinned to `GLIBC 2.17`** (`x86_64-linux-gnu.2.17` — NOT musl, so glibc GPU drivers load!), Win64 (`x86_64-windows-gnu`), Win32 (`x86-windows-gnu`), FreeBSD, and `wasm32-freestanding` identically on any host | Keeps existing `CMakeLists.txt` & CTest intact; **must keep `libtcc`** for runtime hot-reload JIT | **Best medium-term upgrade** — solves GingerBill/Dale Weiler's Linux `GLIBC` pinning problem in one flag without a CentOS 7 chroot (once `libX11`/`libGL`/`libfreetype` are `dlopen`'d). |
| **3. Rewrite in `build.zig` or Meson** | Fast | `build.zig` excels at cross-compile; Meson matches CMake | Introduces a new language/DSL (`build.zig` churns across Zig versions); loses CTest ecosystem | **Not worth the migration cost** unless adopting Zig beyond build scripts. |

#### Option C: Pre-Baked Hermetic CI Container (`ghcr.io/munashedov/fastc-ci`)
- Currently `Install toolchain & dependencies` (`apt-get`) burns **29–42s on every CI run** and **36s on every Release run** (30% of total CI time!) and can break whenever Ubuntu updates packages.
- Publishing a tiny Dockerfile (rebuilt weekly or on Dockerfile change) with `clang`, `lld`, `mingw-w64`, `tinycc-mob`, `cmake`, `ninja`, `ccache`, `wine64`, `xvfb`, `node`, `ffmpeg`, `zstd`, and `fonts-dejavu-core` drops CI setup time from **~35s → ~3s** and pins exact compiler versions across CI and releases.

#### Option D: Process-Isolated Media Probe/Decode Worker (or In-Process Safe-Mode Watchdog) for Standalone Apps
- Supervised `fastc` already never dies when a Guest faults—standalone `musicplayer.exe` does not have that shield yet.
- Two tiers of protection toward "never fails the user":
  - **Tier 1 (Low complexity, Layer 2):** In-process crash handler + crash-loop safe mode + corrupt-file quarantine list (`bad_files.tsv`) so if a pathological file ever crashes `musicplayer.exe`, relaunching immediately skips/quarantines that file instead of looping.
  - **Tier 2 (Maximum hardening, optional):** Spawn a tiny self-re-exec helper (`musicplayer.exe --probe-worker`) for background Phase-2 scanning / waveform analysis, isolating all 83k LOC of third-party codecs/Opus/SoundFont parsing from the UI process—so even an unpatched 0-day bug in `dr_flac`/`stb_vorbis`/`tsf` cannot crash the user's player.

---

## Part V — Binary Portability (Linux GLIBC, 32-bit, Windows XP) & Release Packaging

### 5.1 Where FastC Stands vs. GingerBill & Dale Weiler's Linux Binary Compatibility Thesis

- **What FastC already gets right (aligned with Dale Weiler's "static non-system + dynamic system"):**
  - Zero containers, Flatpak, AppImage, or XDG Desktop Portal shims.
  - All non-system libraries (Opus, zstd, Monocypher, codecs, native WAV/schema/PNG/UI) are statically linked with `-Wl,--gc-sections`.
  - Optional system libraries (`libasound.so.2`, `libfontconfig.so.1`, `libXext.so.6`, `libcurl.so.4`, `libdbus-1.so.3`, `libfaad`) are already loaded dynamically via `dlopen()`.
  - `bin/musicplayer`'s `DT_NEEDED` list is already down to just **5** shared libraries: `libX11.so.6`, `libGL.so.1`, `libm.so.6`, `libfreetype.so.6`, `libc.so.6`.
- **Where FastC currently fails (the exact problem GingerBill calls out):**
  - `objdump -T bin/musicplayer` (built on Ubuntu 22.04) binds to **`GLIBC_2.34`** (`__libc_start_main`, `pthread_create`, `pthread_join`, `pthread_once`, `dlopen`, `dlsym`, `dlclose`), **`GLIBC_2.33`** (`stat`, `fstat`, `fstatat`), **`GLIBC_2.29`** (`exp`, `exp2`, `log`, `pow`), **`GLIBC_2.28`** (`statx`), and **`GLIBC_2.27`** (`memfd_create`, `powf`, `expf`, `exp2f`). GitHub Actions `ubuntu-24.04` binds even higher.
  - **Result:** Today's Linux release binary refuses to start on Debian 11 (`glibc 2.31`), Ubuntu 20.04 (`2.31`), RHEL/Rocky/Alma 8 (`2.28`), CentOS 7 (`2.17`), or older distros—even though **zero** of those symbols actually require glibc > 2.17 (`statx`/`memfd_create` already have syscall/fallback paths in `host/os_linux.c`).
- **Why `musl` does NOT solve this for GUI apps:** GingerBill and Dale Weiler are right—statically linking `musl` breaks `dlopen()` of the host's glibc-linked GPU drivers (`libGL.so.1` / Mesa / NVIDIA), making it unusable for hardware-accelerated desktop apps.
- **Recommended FastC solution (zero Zig dependency, zero CentOS-7 yum/chroot maintenance):**
  1. **`dlopen()` the last 3 desktop libraries** (`libX11.so.6`, `libGL.so.1`, `libfreetype.so.6` — FastC already has `stb_truetype` and pure-CPU `SwCanvas` software fallbacks!). Also invoke `statx`/`memfd_create` via raw `syscall(SYS_...)` in `host/os_linux.c` so glibc 2.27/2.28 wrappers are never bound. This reduces `bin/musicplayer`'s `DT_NEEDED` to **only `libc.so.6` + `libm.so.6`** (plus `libpthread`/`libdl` on glibc < 2.34), and lets it launch in software mode even on minimal machines without `libGL.so.1` or `libfreetype.so.6`.
  2. **Build Linux releases inside `quay.io/pypa/manylinux2014_x86_64` (`GLIBC 2.17`, 2013):** Maintained by PyPA with modern GCC + CMake already pre-installed (no compiling GCC/LLVM from source, no Zig dependency). Because X11/GL/FreeType are `dlopen`'d, the container only needs read-only header mounts from the GitHub runner host—no CentOS 7 `yum` packages required.
  3. **Add a hard CI ELF gate (`objdump -T` / `readelf -V`):** Fail CI/release if any Linux release binary requires `GLIBC > 2.17` or unexpected `DT_NEEDED` entries.

### 5.2 32-Bit Target Readiness (`i686` Linux & `win-x86` Windows)

- **Effort: Low (~1–2 days) for standalone apps (`musicplayer`); Medium (~3–4 days) for split-Host `fastc`.**
- **Already clean:** `include/base.h` handles 32-bit `usize`/`uptr`; all wire/shared structs (`FrameInput`, `MediaView`, `UpdaterView`, `ProjectView`, `FcWireHeader`, `prof_wire.h`) are fixed-width POD; all 50 Win32 `GetProcAddress` typedefs already carry `WINAPI`/`CALLBACK`; `zstddeclib` already caps `windowLogMax` to `25` (32 MB) on 32-bit; standalone `musicplayer` uses <6 MiB VA.
- **Exact gaps to close:**
  1. Add `win-x86` and `linux-x86` target tags in `CMakeLists.txt`, `cmake/FastCApp.cmake`, `host/updater.c`, `host/update_server.c`, and `tools/fc_release.c` (prevents 32-bit clients from self-updating to 64-bit binaries).
  2. Omit `-Wl,--high-entropy-va` (64-bit PE only) on `win-x86`; add `cmake/toolchain-mingw32.cmake` (`i686-w64-mingw32-gcc` or `zig cc -target x86-windows-gnu`).
  3. Define `-D_FILE_OFFSET_BITS=64` on 32-bit Linux (prevents 2 GiB `off_t` file cap in `os_linux.c` & codecs).
  4. For 32-bit Linux split-Host `fastc`: reduce `SCRATCH_DEFAULT_RESERVE` (64 MiB → 8–16 MiB) and `GuestShared` SHM on 32-bit, add `__i386__` (`REG_EIP`/`REG_EBP`) crash-signal extraction in `host/os_linux.c:2438`, and link `-latomic` / `-march=i686`.

### 5.3 Legacy Windows Readiness (Vista SP2 & Windows XP SP3 / NT 5.1)

- **Windows 7 SP1 (`0x0601`):** Already supported today.
- **Windows Vista SP2 (`0x0600`):** Trivial (~1 hour) once `d3d11.dll` is loaded dynamically.
- **Windows XP SP3 (`0x0501`):** **Moderate (~3–5 days) for a full offline / LAN-updating `musicplayer.exe`:**
  - *Already XP-friendly:* `musicplayer.exe` already links **`msvcrt.dll`** (not UCRT), already has a pure-CPU **GDI `CreateDIBSection` software renderer**, and already dynamically loads/falls back for `SHGetKnownFolderPath`, `dwmapi.dll`, `ITaskbarList3`, DPI APIs, and `FindFirstFileExW`.
  - *Exact 6 XP blockers:*
    1. **Dynamic `d3d11.dll`:** Remove static `-ld3d11 -ldxgi`, `LoadLibraryW(L"d3d11.dll")`, and fall through to our existing GDI software renderer (~3h; also improves resilience on Vista & broken Win7 GPUs!).
    2. **Sync primitives (`host/os_win32.c`):** Replace Vista+ `SRWLOCK` / `CONDITION_VARIABLE` with `CRITICAL_SECTION` + Win32 Event emulation under `#if _WIN32_WINNT < 0x0600` (~0.5–1d).
    3. **MinGW `InitOnceExecuteOnce`:** Currently pulled in by MinGW's `posix`-threads `libgcc`; build the XP target with `win32`-threads MinGW-w64 (`i686-w64-mingw32-gcc-win32`, subsystem `5.1`, `_WIN32_WINNT=0x0501`).
    4. **`SetProcessDPIAware`:** Resolve via `GetProcAddress` in `host/backend_win32_d3d11.c:2567` (5 min).
    5. **Audio (`WASAPI` is Vista+):** Add a clean **`waveOut` (`winmm.dll`)** fallback (~1–2d; works Win95 → Win11).
    6. **Networking / TLS realism:** Add `ws2_32` fallback for `inet_ntop`/`inet_pton` (~2h). Note that **XP's `winhttp.dll` only supports TLS 1.0**, whereas GitHub Releases mandates TLS 1.2+. Recommended: support Ed25519-signed plain-HTTP LAN updates (still tamper-proof!) or manual downloads on XP rather than bundling a 300 KB third-party TLS stack + CA root store.

### 5.4 Release Packaging & Artifact Naming Options

Because the auto-updater (`musicplayer-manifest.txt`) is decoupled from manual downloads (it fetches `.zst`/`.zpatch` and swaps directly into whatever filename the user is running), release naming is purely a human-UX decision:
- **Option 1 (Recommended — Versioned Triplet Archives Wrapping Clean Binaries):** Publish `musicplayer-0.2.5-win-x64.zip` (extracts clean **`musicplayer.exe`**) and `musicplayer-0.2.5-linux-x64.tar.gz` (extracts clean **`musicplayer`** with `+x` executable bit preserved!). Scales cleanly to `win-x86`, `win-x86-xp`, `linux-arm64`, `freebsd-x64`.
- **Option 2 (Platform-Tagged Raw Executables):** Publish `musicplayer-win-x64.exe` and `musicplayer-linux-x64` (no version in filename; version in OS tooltip + `--version` + in-app badge). Zero unzip step, but keeps `-win-x64` suffix and loses `+x` on Linux downloads.
- **Option 3 (Split Human Page vs. OTA Channel — Pairable with Option 1):** Keep only the 2–4 clean user archives on the tagged `musicplayer-vX.Y.Z` release page, and store `.zst`/`.zpatch`/`manifest.txt` updater files exclusively on the rolling `musicplayer-latest` channel release so the human download page stays spotless.

---

## Part VI — Prioritized Execution Matrix

| Layer | Work Package | Effort | CI / Test Speedup | Reliability / Hardening Gain | Complexity / LOC Impact |
| :--- | :--- | :---: | :---: | :---: | :---: |
| **L0** | Fix live bugs (shutdown UAF, `tsf.h`, `updater.c`, `OutBuf`, `g_audio.ring`, `NDEBUG`, `fsync`, `test-updater` 10s timeout) | 0.5–1d | `-10s` on `test-updater` | **Critical** (fixes real crashes & data-loss bugs) | Neutral |
| **L1** | Deduplicate CMake libs + `--gc-sections` on `fastc` + `ccache` + parallel CI + `FASTC_NO_CLANG=1` + shard `test-musicplayer` + **Wave A elimination & Marshal bodge cleanup** (`unravel` → `host/schema.c` + tagged snapshot envelope + delete 256B cap/`input_schema.h`/`dependable_c.h`/`os_capture_file_stream`/`tetris` & `project_store` splits; plus `stb_image_write`, `dr_wav`, `spall`, `stb_vorbis` dedup) | 2–3d | **-70% CI wall time, -60% local test time** | **Very High** (kills 49 `-O0 -w` files, 117 asserts, 256B cap, comment-hang bug, double-parse VM snapshots, timeout/flake pressure) | **-151,000 LOC** vendored + `-400 LOC` bodges (~820 KB saved) |
| **L2** | OpenSSF flags + ASan/UBSan/TSan CI + 6 `libFuzzer` harnesses + Wine64/WASM CI tests + MISRA checker + standalone safe mode + single-instance lock | 3–5d | `+15–20s` parallel sanitizer job | **Transformational** (catches entire bug classes before release) | `+1,000 LOC` tests/checks |
| **L3** | `backend_common.h` + `app_loop.h` + Functional Core + DST simulator + unified `config_ini` + `HostAPI` X-macro + split `musicplayer/app.c` + **Wave B elimination** (`dr_flac`, `tsf`) | 1–3w | Replaces slow E2E with ms C sim tests | **Very High** (exhaustive fault injection, zero-malloc FLAC/SF2, -166 asserts) | **-2.5k hand-written & -15.4k vendored LOC** |
| **L4** | **Wave C elimination** (`dr_mp3`, `stb_vorbis`, `stb_truetype`) + pre-baked CI container (`ghcr.io`) + evaluate `zig cc` + optional isolated probe worker | Multi-week | `-35s` CI setup, hermetic cross-builds | **Maximum** (zero `stb_*`/`dr_*`/`alloca()`, only 4 audited kept boundaries) | **-16.3k vendored LOC** (total **-73% `third_party/`**) |
