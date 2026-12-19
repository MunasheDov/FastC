# FastC & MusicPlayer Compatibility Audit

> Audit of `/home/munashe/Projects/FastC_DevTest` covering Windows (`bin/musicplayer.exe`), Linux (`bin/fastc`, `bin/musicplayer`, `bin/fc_*`), FreeBSD readiness, Audio/Media codecs, Auto-Updater & Update Server, Compiler/ABI/Marshal/Runtime, and WASM (`make wasm`). macOS is explicitly out of scope.

## Remediation Status (Completed)

All Critical, High, and Medium items below (excluding macOS, plus two packaging/architecture items noted under Remaining) have been **implemented and verified** (`make test-all` 20/20 PASS, `make lint` 0/0, `bin/musicplayer` + `bin/musicplayer.exe` + `bin/fastc` + `bin/fc_release` + `bin/fc_update_server` + WASM32 `.o` + GCC syntax check + live Linux `FASTC_SW_RENDER=1` & Wine `FASTC_SW_RENDER=1`):

- **Software Rendering Fallbacks (Windows & Linux/FreeBSD):**
  - **Windows (`host/backend_win32_d3d11.c`):** Automatic `HARDWARE` → `WARP` → **pure-CPU GDI `CreateDIBSection` software renderer** (also selectable via `FASTC_SW_RENDER=1`), plus full `DXGI_ERROR_DEVICE_REMOVED`/`DEVICE_RESET` recovery.
  - **Linux/FreeBSD (`host/backend_x11_gl.c`, `host/backend_x11_sdf.h`):** Upgraded to true **OpenGL 3.3 Core** (`#version 330 core`, zero legacy `glBegin`/`glEnd`), non-fatal `XSetErrorHandler`, and automatic fallback to a **pure-CPU X11 `XImage`/`XPutImage` software renderer** (also selectable via `FASTC_SW_RENDER=1`).
- **Core UB & Runtime Safety:** Fixed `base_mem_zero`/`base_mem_copy` strict-aliasing UB, Win64 `%ld` LLP64 varargs, float-to-`u64` & `INT64_MIN` UB, `fmt_utc_date(i64)`, `text_ops.c` `cap == 0` OOB write, `MARSHAL_LITTLE_ENDIAN` auto-detection + 7 latent Marshal LE/BE bugs, `export/main.c` 4 MiB frame arena & Win32 UTF-8 `CommandLineToArgvW`, `bg_clang_worker` `exit_code == 127` detection, `plugins.c` `sizeof(App)` ABI check & `bcheck` cache, `handoff.c` `offsetof`, `ui.c` `undo.targets` leak & >4 KiB clipboard, per-user log/spall paths, `FASTC_TCC_DIR` fallback, and safe `startup_paths`.
- **Audio, Codecs & Media:** Fixed >8ch WAV stack overflow, 5.1/7.1 downmix, Win64 >2 GiB PCM seek, Win32 `\\?\` codec paths, stacked ID3v2, `WAVE_FORMAT_EXTENSIBLE`, 100% CPU no-device busy-spin pacing (Win + Linux/FreeBSD), WASAPI hot-swap/BT recovery & Win7/8.1 `GetMixFormat` software converter, Windows `HostAPI` `audio_push`/`audio_tone`, dynamic `dlopen("libasound.so.2")` (zero link-time `-lasound`), FreeBSD OSS `/dev/dsp` backend, symlink cycle protection in all 3 directory walks, Windows case-insensitive path matching, and `OS_PATH_MAX` `state.ini` paths.
- **OS Layers, Input, Fonts & FreeBSD:** Fixed Win32 `\\?\` long paths, `MoveFileExW`/`DeleteFileW` Defender/OneDrive retry backoff, `FOLDERID_Music`, OneDrive reparse tags, WinHTTP TLS 1.2/Win7 proxy/407/manual redirects/`effective_url`/`Date:`/token-strip, dynamic `ws2_32.dll` dual-stack TCP, embedded `RT_MANIFEST` (`longPathAware` + PerMonitorV2 + Win7-11 GUIDs) + PE subsystem `6.1` + Win64 SEH unwind tables; Linux/FreeBSD `memfd_create`/`dlopen` temp-file fallback, symlink-friendly user reads, PATH `curl` with `-K -` stdin headers, dual-stack IPv6 TCP + `getifaddrs` LAN IP, `aarch64`/`riscv64`/`__FreeBSD__` crash context & `sysctl` `os_exe_path`, X11 `XIM`/`XIC` + `Xutf8LookupString` UTF-8/IME typing, non-US keyboard shortcuts, `dlopen("libfontconfig.so.1")` + multi-distro/FreeBSD fonts + 5×7 emergency fallback, `XdndPosition` signed `i16`, `INCR` clipboard paste, and `Makefile` FreeBSD/GCC/overridable `TCC_PREFIX` support.
- **Updater, Server & WASM:** Blocked `X-FC-Token` on HTTPS→HTTP auto-downgrade and cross-host redirects, added PATH `zstd` lookup, multi-arch + `freebsd-x64`/`freebsd-arm64` targets, 4-worker HTTP server pool + 5s slowloris header deadline, mutex-serialized 256-user `.users.tsv` store, constant-time token compare, semver prerelease ordering, clock-skew hints, hardlink→copy `.old` fallback, and repaired `export/freestanding.c`, `export/wasm-shim.c`, `export/backend_wasm.c`, `export/wasm_main.c`, and `export/wasm_host.js` (0 warnings on `wasm32`, `node --check` PASS).
- **Remaining / External Items:**
  1. **Native pure Wayland (no XWayland)** — requires a dedicated Wayland/EGL client backend (`wl_surface`/`xdg_shell`).
  2. **Older Linux glibc floor (`GLIBC_2.34`)** — depends on the host build environment's glibc; build release artifacts inside an older glibc container (e.g., Ubuntu 20.04 / manylinux / Zig `cc --target=x86_64-linux-gnu.2.28`) when distributing Linux binaries to legacy distros.
  3. **WASM final `.wasm` linking** — `wasm-ld` (`lld`) is not currently installed on this build machine; all 9 WASM32 object TUs compile cleanly with 0 warnings and exact symbol match against `export/wasm_host.js`.

---

## 1. Executive Risk Matrix (Pre-Fix Audit Baseline)

| Target Environment | Current Status | Primary Failure Modes |
| :--- | :--- | :--- |
| **Windows 10 / 11 (x64)** | **Works, fragile on edge cases** | No audio hot-swap/BT recovery; no D3D11 `DEVICE_REMOVED` recovery; 100% CPU spin if no audio device; non-ASCII CLI/`--dir` paths corrupted (ANSI `main`); `MAX_PATH` (260-char) limit; no Defender/OneDrive retry on atomic file replace; `-fno-unwind-tables` breaks x64 SEH; Win64 `%ld` varargs UB in `sb_vfmt`. |
| **Windows 7 / 8 / 8.1 / Server 2012** | **Fails at launch / no audio** | WASAPI `AUTOCONVERTPCM` fails unconditionally (Win10-only); `d3dcompiler_47.dll` missing on clean Win7 SP1 causes silent exit (`-mwindows`); TLS 1.2 disabled by default in WinHTTP; Win7 `DEFAULT_PROXY` ignores IE/PAC/WPAD. |
| **Linux — Modern Debian/Ubuntu x86_64 (X11/XWayland)** | **Works, input/edge gaps** | X11 drops **all** non-ASCII typing, accented chars, dead keys, and CJK IME; non-US keyboard shortcuts break; `O_NOFOLLOW` rejects symlinked configs/`~/Music`; 100% CPU spin if ALSA fails; `memfd_create` fails under `vm.memfd_noexec=1/2` or SELinux `execmem`. |
| **Linux — Older Distros / Non-Debian / Minimal / Alpine** | **Refuses to launch or broken UI** | Hard `GLIBC_2.34` floor (fails on Ubuntu 20.04, Debian 11, RHEL 8, Alpine/musl); hardcoded Debian font paths (blank text on Fedora/Arch/NixOS); hardcoded `/usr/bin/curl`, `/usr/bin/zstd`, `$(HOME)/.local` `libtcc`; hard dynamic link to `libX11`, `libGL`, `libfreetype`, `libasound`, `libbsd`/`libmd`. |
| **Linux — Pure Wayland (no XWayland)** | **Refuses to launch** | X11/GLX only (`XOpenDisplay(NULL)` fails). |
| **Linux — Older GPUs / VMs / WSL2 / ARM SBCs** | **Fails or misbehaves** | Legacy `glXCreateContext` + hard OpenGL 3.3+ Compatibility Profile check rejects Core-only, GL < 3.3, and GLES-only GPUs; ARM64 builds get blank crash traces and download `linux-x64` updates. |
| **WASM (`make wasm`)** | **Does not compile / crashes at runtime** | `freestanding.c` & `wasm-shim.c` fail to compile (`usize`/`i64` undeclared); `wasm_host.js` throws `ReferenceError: F32Array`, leaks Canvas2D clip stack, passes raw `e.keyCode` as `KEY_*`, and sends zero text input. |
| **macOS / FreeBSD** | **Unimplemented** | No OS, graphics (Cocoa/Metal), or audio (CoreAudio/OSS) backend; `os_linux.c` uses Linux-only `memfd_create`, `/proc/self/*`, `dl_iterate_phdr`, `pipe2`, `accept4`, `MSG_NOSIGNAL`; updater rejects Mach-O and non-`win-x64`/`linux-x64` targets. |

---

## 2. Critical Failure Modes (Crash, Hang, Silent Break, Security Leak, or 100% CPU)

### C1. Strict-aliasing UB in freestanding `base_mem_zero` / `base_mem_copy`
- **Where:** `include/base.h:92-116`, `Makefile:18,43,253`
- **Failure:** Both helpers cast arbitrary `void *` pointers to `u64 *` when 8-byte aligned under `-O2` / `-Os -flto` without `-fno-strict-aliasing`. This is C11 UB for structs containing `i32`/`f32`/`char` fields; optimizers can legally reorder or drop writes across `MemoryCopy`/`MemoryZero`.
- **Fix:** Use `__builtin_memcpy` / `__builtin_memset` (or standard `memcpy`/`memset` on hosted builds) or compile with `-fno-strict-aliasing`.

### C2. `sb_vfmt` `%ld`/`%lu`/`%lx` varargs corruption on Win64 (LLP64)
- **Where:** `include/base.h:1012-1022,1071,1127-1128`
- **Failure:** Single-`l` (`len_mod == 1`) pops `isize`/`usize` (64-bit) instead of `long`/`unsigned long` (32-bit on Windows x64), reading garbage upper bits and misaligning subsequent varargs.
- **Fix:** Separate `len_mod == 1` (`long`/`unsigned long`) from `len_mod == 3` (`isize`/`usize`).

### C3. 100% CPU busy-spin & runaway track fast-forward when audio fails or device is missing (Windows & Linux)
- **Where:** `host/audio.c:517-527,577-621`, `host/media.c:3180-3195`
- **Failure:** When no audio device exists at startup (or WASAPI/ALSA init fails), `audio_stream_open()` still returns non-NULL with `client == NULL` / `pcm == NULL`, and `audio_stream_write()` returns `frames` immediately without pacing. Playback decodes and blasts through the entire playlist at 100% CPU in seconds.
- **Fix:** Sleep/pace to wall-clock (`frames / 48000.0`) or pause with an explicit `"No audio output device"` status when the stream has no live backend handle.

### C4. Zero WASAPI audio device hot-swap / Bluetooth A2DP↔SCO recovery (Windows)
- **Where:** `host/audio.c:593-619`, `host/media.c:3180`
- **Failure:** Unplugging headphones/USB DAC, waking from sleep, or switching a Bluetooth headset between A2DP and Hands-Free SCO returns `AUDCLNT_E_DEVICE_INVALIDATED`. `audio_stream_write()` breaks out without reopening the default endpoint, causing permanent silence or fast-forward spin until restart.
- **Fix:** Detect `AUDCLNT_E_DEVICE_INVALIDATED` (and `IMMNotificationClient::OnDefaultDeviceChanged`), tear down and reopen the WASAPI stream cleanly (with backoff if all devices are removed).

### C5. No D3D11 `DXGI_ERROR_DEVICE_REMOVED` / `DEVICE_RESET` recovery (Windows)
- **Where:** `host/backend_win32_d3d11.c:735-743,2185`
- **Failure:** `IDXGISwapChain_Present()` ignores its `HRESULT` and `d3d_ensure_size()` ignores `ResizeBuffers` failures. GPU driver updates, TDR resets, sleep/hibernate resume, eGPU unplug, or RDP reconnect leave the window permanently black or frozen.
- **Fix:** Check `Present()` / `ResizeBuffers()` for `DXGI_ERROR_DEVICE_REMOVED` / `DXGI_ERROR_DEVICE_RESET`, release all device resources, recreate the D3D11 device/swapchain/pipelines, and invalidate the glyph atlas.

### C6. WASAPI `AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | SRC_DEFAULT_QUALITY` breaks Windows 7 / 8 / 8.1
- **Where:** `host/audio.c:484,487-509`
- **Failure:** Those flags were introduced in Windows 10. The fallback retry drops `EVENTCALLBACK` but keeps `base_flags`, causing 100% WASAPI init failure on Win7/8/8.1/Server 2012 R2.
- **Fix:** Retry `IAudioClient_Initialize` without `AUTOCONVERTPCM`/`SRC_DEFAULT_QUALITY` using `GetMixFormat()` and resampling in software if the endpoint format differs from 48 kHz f32 stereo.

### C7. ANSI `main(argc, argv)` corrupts non-ASCII CLI / `--dir` paths & self-update relaunch args (Windows)
- **Where:** `export/main.c:164-189`, `host/updater.c:340-358`
- **Failure:** MinGW's `main()` receives ANSI codepage (`CP_ACP`) strings from `msvcrt.dll`, which FastC then passes to `MultiByteToWideChar(CP_UTF8, ...)`. Any non-ASCII username, `--dir` path, or drag-and-drop argument breaks on Windows systems without Beta UTF-8 enabled.
- **Fix:** Parse `CommandLineToArgvW(GetCommandLineW(), &argc)` on `_WIN32` and convert each argument via `WideCharToMultiByte(CP_UTF8, ...)`.

### C8. `HostAPI` `audio_push` / `audio_tone` completely stubbed on Windows
- **Where:** `host/audio.c:239-244,353-357`
- **Failure:** `wasapi_open()` is a stub returning `0`, so apps using `audio_push`/`audio_tone` (e.g., `tetris`, games) are completely silent on Windows while `host_audio_stats()` misreports `running = 1` / `backend_id = 5` (null).
- **Fix:** Route `host_audio_*` through the working WASAPI stream implementation already in `host/audio.c:414+`.

### C9. X11 backend drops ALL non-ASCII typing, accented characters, dead keys, and CJK IME (Linux)
- **Where:** `host/backend_x11_gl.c:2316-2319`
- **Failure:** Uses `XLookupString()` (Latin-1 only, no `XIM`/`XIC`) and explicitly rejects `txt[0] >= 127`. Accented European characters (`é`, `ü`, `ñ`, `ß`), Cyrillic, Greek, emoji, dead-key composition, and CJK IME input are silently discarded in every textbox (file paths, search, URLs).
- **Fix:** Initialize `XOpenIM`/`XCreateIC` and switch `KeyPress` text input to `Xutf8LookupString()`, removing the `< 127` byte filter.

### C10. `GLIBC_2.34` floor & hard desktop/audio dynamic links (Linux distribution)
- **Where:** `Makefile:6,121,154,166,242` (verified via `ldd` and `objdump -T` on `bin/musicplayer`, `bin/fastc`, `bin/fc_update_server`)
- **Failure:** Binaries built on modern Debian/Ubuntu require `GLIBC_2.34` (`pthread_*`, `dlopen`, `stat` merged into libc), refusing to start on Ubuntu 20.04 (2.31), Debian 11 (2.31), RHEL 8 (2.28), CentOS 7 (2.17), and Alpine/Void (musl). `bin/musicplayer` also hard-links `libX11`, `libGL`, `libfreetype`, `libasound`, `libpng16`, `libbrotlidec`, `libbsd`, `libmd`, and `-Wl,--no-as-needed -latomic`.
- **Fix:** Build release binaries in an older glibc container (e.g. manylinux / Ubuntu 20.04 or Zig `cc --target=x86_64-linux-gnu.2.28`), drop `-Wl,--no-as-needed`, and `dlopen` optional audio/X11 libs (or link `-Wl,--as-needed`).

### C11. Pure Wayland & OpenGL 3.3 Compatibility Profile hard requirements (Linux)
- **Where:** `host/backend_x11_gl.c:1620-1624,1672`, `host/backend_x11_sdf.h:13,32,91-98`
- **Failure:** Fails completely when `XWayland` is absent (`XOpenDisplay(NULL) == NULL`). Uses legacy `glXCreateContext` and aborts if OpenGL `< 3.3` compatibility profile — failing on Core-only contexts, older Intel/VMware/VirtualBox/WSL2/llvmpipe drivers, and GLES-only ARM SBCs.
- **Fix:** Create a GL 3.3 Core context via `glXCreateContextAttribsARB` (replacing fixed-function calls with the existing shader path), and add a Wayland/EGL (or SDL/GLFW-style minimal Wayland) backend for native Wayland.

### C12. Hard dependency on executable `memfd_create` + `dlopen("/proc/self/fd/%d")` (Linux)
- **Where:** `host/os_linux.c:1327-1358,1775-1784`, `host/modules.c:86`, `host/guest.c:559,1965`, `host/media.c:4546`
- **Failure:** Fails on Linux 6.3+ systems with `vm.memfd_noexec=1` or `2`, `noexec` tmpfs/shmem, SELinux `execmem` policies, AppArmor confinement, or hardened containers.
- **Fix:** Detect `EACCES`/`EPERM` on `memfd_create`/executable `dlopen` and fall back to an executable temp file in `$XDG_RUNTIME_DIR` or `$XDG_CACHE_HOME` (unlinked after load).

### C13. Automatic HTTPS → HTTP downgrade leaks `X-FC-Token` in plaintext (Updater)
- **Where:** `host/updater.c:744-764,807-810,871`, `host/os_linux.c:2404`, `host/os_win32.c:1258`
- **Failure:** `append_url_list()` unconditionally adds an `http://` fallback whenever an `https://` feed URL is configured; if HTTPS fails (MITM, cert error, outage), `run_check_job()` sends `X-FC-Token` in cleartext over HTTP. Additionally, neither libcurl nor WinHTTP strips `X-FC-Token` on cross-host HTTP redirects, and `url_is_third_party_git()` is case-sensitive and misses `api.github.com/`, `release-assets.githubusercontent.com/`, `codeberg.org/`, and `bitbucket.org/`.
- **Fix:** Never auto-downgrade `https://` to `http://` when an access token is present, refuse to send `X-FC-Token` over non-loopback `http://` unless explicitly configured as an HTTP URL, and strip `X-FC-Token` on cross-origin redirects.

### C14. `make wasm` fails to compile & WASM runtime crashes immediately
- **Where:** `export/freestanding.c:16+`, `export/wasm-shim.c:27+`, `export/wasm_host.js:41,44,60-61`
- **Failure:** `freestanding.c` and `wasm-shim.c` fail `clang --target=wasm32` with 20+ errors (`usize`/`isize`/`i64`/`u64` undeclared). Even after fixing compilation, `wasm_host.js:44` throws `ReferenceError: F32Array is not defined` (typo for `Float32Array`), `wasm_js_clip` leaks `ctx2d.save()` permanently without `restore()`, and raw DOM `e.keyCode` is passed as FastC `KEY_*` with zero `fastc_inject_text` support.
- **Fix:** Align types with `export/wasm-shim/*.h`, fix `Float32Array`, balance `ctx2d.save()`/`restore()`, map `KeyboardEvent.key`/`code` to `KEY_*` + `fastc_inject_text`, and fix `realloc` (4 KiB cap), `sprintf` (dropped `va_list`), and `qsort` (32 B cap).

### C15. macOS / FreeBSD completely unsupported
- **Where:** `host/os_linux.c:16,1033,1175,1328,1391,1421,1619,1668,2051,2331`, `host/backend_x11_gl.c`, `host/audio.c:134-136`, `host/updater.c:84-90,720-727`, `Makefile:6,121,242`
- **Failure:** No macOS/BSD OS abstraction (`link.h`, `dl_iterate_phdr`, `memfd_create`, `/proc/self/*`, `pipe2`, `accept4`, `SOCK_CLOEXEC`, `MSG_NOSIGNAL`, `libcurl.so.4`), no Cocoa/Metal graphics, no CoreAudio/OSS audio, Linux-only linker flags, and updater rejects Mach-O magic and non-`win-x64`/`linux-x64` targets.
- **Fix:** Introduce `host/os_macos.c` (or split POSIX vs Linux), add Cocoa/Metal + CoreAudio backends, and generalize updater platform tags/binary magic.

---

## 3. High-Severity Compatibility Gaps

### Windows (`bin/musicplayer.exe`)
1. **Missing `d3dcompiler_47.dll` silent exit on clean Win7 SP1 / Server 2012** (`host/backend_win32_d3d11.c:765-768,2064-2065`): Shaders are compiled at runtime via `d3dcompiler_47.dll` instead of precompiled SM 4.0 DXBC bytecode, and `-mwindows` hides failure with no `MessageBoxW`.
2. **No WARP fallback if `HARDWARE` device succeeds but `d3d_init_pipelines()` fails** (`host/backend_win32_d3d11.c:2042-2065`): Broken or feature-level-limited GPU drivers crash out instead of retrying `D3D_DRIVER_TYPE_WARP`.
3. **No `GetMixFormat` / `IsFormatSupported` WASAPI fallback** (`host/audio.c:469-510`): Breaks non-48 kHz, mono, 5.1/7.1, BT SCO, and exclusive-mode (`AUDCLNT_E_DEVICE_IN_USE`) devices.
4. **`MAX_PATH` (260-char) limit across all file/dir APIs and codecs** (`host/os_win32.c:297+`, `third_party/audio/codecs_impl.c:98-103`, `apps/musicplayer/icon.rc`): No `\\?\` extended-length path prefix and no `<longPathAware>true</longPathAware>` XML manifest. Deep music folders (common with Japanese/classical album paths) silently fail to scan or play.
5. **Zero retry/backoff on `MoveFileExW` / `DeleteFileW`** (`host/os_win32.c:474,918,940`, `host/updater.c:1248-1261`): Windows Defender real-time scans, Search Indexer, or OneDrive transient read handles cause atomic config saves and self-updates to fail with `ERROR_SHARING_VIOLATION` / `ERROR_ACCESS_DENIED`.
6. **32-bit `long` `fseek`/`ftell` overflow on > 2 GiB raw PCM files** (`third_party/audio/codecs_impl.c:221-222,732`): On Win64 LLP64, `long` is 32 bits; use `_fseeki64`/`_ftelli64` (via `codec_fp_seek_impl`/`codec_fp_tell_impl`).
7. **WinHTTP proxy auth & blocking cancellation** (`host/os_win32.c:1208-1211,1258-1304`, `host/updater.c:1017`): No HTTP 407 proxy credentials; Win7 `WINHTTP_ACCESS_TYPE_DEFAULT_PROXY` ignores IE/PAC/WPAD settings; synchronous `WinHttpSendRequest`/`WinHttpReceiveResponse` ignores `cancel_flag` for up to 60 seconds.
8. **`-fno-asynchronous-unwind-tables -fno-unwind-tables` violates Windows x64 ABI** (`Makefile:88,253,286`): Strips `.pdata`/`.xdata` unwind metadata required by Win64 SEH, Windows Error Reporting, debuggers, and antivirus stack walks.
9. **`os_tcp_*` are unimplemented stubs on Windows** (`host/os_win32.c:1342-1384`): The self-hosted Update Server cannot listen/serve on Windows (`os_tcp_listen` always returns `NULL`).

### Linux (`bin/fastc` & `bin/musicplayer`)
10. **Hardcoded Debian/Ubuntu font paths & no `fontconfig`** (`host/backend_x11_gl.c:415-442,481-494`): Breaks on Fedora, Arch, openSUSE, and NixOS; relative `assets/fonts/` fails when `bin/musicplayer` is launched from outside the repo; total miss renders **blank text** silently; `FT_FALLBACK_MAX=4` leaves only 3 system fallback slots.
11. **Hardcoded `$(HOME)/.local` `libtcc` & `FASTC_TCC_DIR` paths** (`Makefile:26,28,121,154,159-166`, `host/modules.c:4,81-82`): Breaks `-b` bounds checking and compilation in CI, containers, systemd services, or distro-packaged `libtcc`.
12. **Hardcoded `../` project root assumption (`os_chdir`)** (`host/main.c:38-70`): Breaks FHS `/usr/bin/fastc`, Flatpak, and AppImage layouts.
13. **Hardcoded `/usr/bin/curl`, `/usr/bin/zstd`, and `dlopen("libcurl.so.4")`** (`host/os_linux.c:2331,2470`, `host/update_server.c:292`): Fails on NixOS, Guix, Alpine, FreeBSD, macOS, and minimal containers (update server silently falls back to uncompressed `raw` binaries with zero deltas).
14. **Unchecked `glXGetProcAddressARB` VSync & no `XSetErrorHandler`** (`host/backend_x11_gl.c:1683-1700`): Unhandled X errors (`BadDrawable`/`BadMatch`) abort the process immediately on XWayland/NVIDIA/PRIME edge cases.
15. **ALSA-only audio backend** (`host/audio.c:136,282-285`): Fails silently on minimal PulseAudio/PipeWire installs lacking `alsa-plugins-pulseaudio` / `pipewire-alsa` on `"default"`.
16. **`x86_64`-only crash handler & hardcoded `"linux-x64"` updater tag** (`host/os_linux.c:2051-2059`, `host/updater.c:84-90`, `host/update_server.c:203,395`, `tools/fc_release.c:6,38`): Linux ARM64/RISC-V builds get empty crash backtraces and download incompatible `linux-x64` update binaries.
17. **`O_NOFOLLOW` on all file reads breaks symlinks everywhere** (`host/os_linux.c:470,496,523,2208`, `host/media.c:268`, `host/config_ini.c:318,437`): Breaks NixOS/Home Manager/GNU Stow configs and symlinked/git-annex `~/Music` libraries.
18. **`os_file_hardlink` fails on FAT32/exFAT/NFS/SSHFS/FUSE & return value ignored** (`host/os_linux.c:2194`, `host/updater.c:1264`): Silently drops `.old` rollback backup during self-update on non-POSIX filesystems.
19. **World-shared `/tmp/fastc.log`, `/tmp/fastc-guest.log`, `/tmp/fastc_last_run.spall` without `O_NOFOLLOW`** (`host/main.c:84,673,693`, `host/guest.c:1469`, `host/prof.c:110`, `host/os_linux.c:599`): Multi-user `EACCES` collisions and `/tmp` symlink clobber vulnerability.
20. **X11 keyboard shortcuts break on non-US keyboard layouts** (`host/backend_x11_gl.c:2283,2296-2298`): `XLookupKeysym(&ev.xkey, 0)` breaks `Ctrl+0`/`=`/`+`/`-` on AZERTY/QWERTZ and breaks `Ctrl+C`/`Ctrl+V`/`Ctrl+Z` on Cyrillic/Greek layouts.

### Media, Codecs & Filesystem
21. **Stack buffer overflow on WAV files with > 8 channels** (`third_party/audio/codecs_impl.c:660-667`): Allocates `f32 tmp[CODEC_SRC_BUF_FRAMES * 8]` and clamps local `ch = 8`, but calls `drwav_read_pcm_frames_f32(&d->wav, max_frames, tmp)` which writes `max_frames * d->wav.channels` floats into `tmp`. Any 10+ channel or crafted WAV overflows the stack.
22. **Symlink / junction cycles cause exponential or infinite directory walks** (`host/media.c:2144-2176,2480-2515,3344-3372`, `host/os_linux.c:666,686`, `host/os_win32.c:545`): `os_dir_next_stat` follows symlinks without tracking visited `(dev, ino)` or enforcing a max depth (and doesn't populate `dev`/`ino` on Windows or Linux `statx` path). Also `os_strdup(child_rel) == NULL` under OOM re-scans `root` repeatedly (`media.c:2152`).

### Auto-Updater & Update Server
23. **Single-threaded blocking HTTP server vulnerable to stalls & slowloris** (`host/update_server.c:1092-1101,1242,1256,1289-1302,1408`): Handles one TCP client at a time with 3 s per-`recv` and 10 s per-64 KiB `send` timeouts; a single stalled connection blocks all other users and hangs `update_server_stop()`.
24. **IPv6 unsupported in TCP server & LAN IP discovery; IPv6 peer IPs truncated** (`host/os_linux.c:2548-2622,2681-2703`, `host/update_server.c:1292`, `include/updater_view.h:70,89`): Hardcoded `AF_INET` and `connect(8.8.8.8:53)`; `peer_ip[32]` / `last_ip[32]` truncate 45-char IPv6 addresses.
25. **Hard `UPDATER_SERVER_MAX_USERS=32` erases users #33+ on save & unlocked `.users.tsv` RMW race** (`include/updater_view.h:26`, `host/update_server.c:670,798-909,1166,1279`): Loading >32 users truncates silently and the next download telemetry save permanently wipes users #33+ from disk; admin mutations race outside `g_srv.mu` with request telemetry saves.

### Compiler, ABI, Marshal & Runtime Safety
26. **Float/signed-integer UB in `sb_vfmt`, `sb_f64`, `cstr_parse_i64_prefix`, `s8_parse_i64`** (`include/base.h:483-487,698-701,913-928,1187-1197`): `sb_vfmt` computes `(u64)(val * 1e9 + 0.5)` up to `1e24 > UINT64_MAX` (float-to-`u64` UB); `sb_f64` lacks NaN/Inf/decimals bounds; `s8_parse_i64` falsely rejects valid `INT64_MIN`; `cstr_parse_i64_prefix` triggers signed negation UB on `INT64_MIN`.
27. **`MARSHAL_LITTLE_ENDIAN` never defined + latent bug in big-endian path** (`third_party/unravel/marshal_internal.h:19`, `third_party/unravel/marshal_pack_struct.c:312-335`): Because `MARSHAL_LITTLE_ENDIAN` is undefined in `Makefile`, Marshal always compiles big-endian paths, where `marshal_pack_struct.c:332` mistakenly passes `(uint8 *)range` instead of `default_value`.
28. **Clang/GCC/ELF-only extensions & flags block GCC/MSVC** (`Makefile:3-4,18,121,154`, `include/base.h:14-24`, `host/ui.c:9-10`, `export/main.c:97-105`, `host/modules.c:285`): `-fsanitize=object-size` (Clang-only), `__attribute__((weak))`, `__atomic_*`, `__builtin_frame_address(0)`.
29. **Missing `clang` binary falsely reports `clang: clean`** (`host/os_linux.c:1063-1064,1148`, `host/jit_host.c:586-627`): `bg_clang_worker()` never checks `exit_code == 127` when `execvp("clang", ...)` fails, reporting `0 warnings / 0 errors`.
30. **Standalone export frame arena is 32× smaller than supervised Host** (`export/main.c:251` — `128 KiB` vs `host/host_internal.h:17` — `4 MiB`): Apps running fine under `bin/fastc` silently get `NULL` from `arena_push()` when exported standalone.
31. **`host/text_ops.c` OOB sentinel write when `cap == 0` (or caller allocates `cap` instead of `cap + 1`)** (`host/text_ops.c:105,245,254,286`, `include/fastc_text.h:35-37`): Writes `starts[0] = 0` / `line_off[0] = 0` when `cap == 0`, and writes index `cap` (undocumented `+1` requirement).

---

## 4. Medium & Low-Severity Issues

### Windows
| Issue | Location | Fix |
| :--- | :--- | :--- |
| PE subsystem `5.2` + missing `RT_MANIFEST` (no `longPathAware`, DPI/ComCtl declarations) | `apps/musicplayer/icon.rc`, `Makefile:253,286` | Embed `RT_MANIFEST` with `longPathAware` & Win10/11 compatibility GUIDs; set subsystem `6.1`/`10.0`. |
| WinHTTP TLS 1.2 disabled by default on Win7/8/8.1 | `host/os_win32.c:1225-1230` | Set `WINHTTP_OPTION_SECURE_PROTOCOLS` (`TLS1_2` \| `TLS1_3` fallback). |
| Primary-monitor-only sizing ignores taskbar `rcWork` & negative monitor coords | `host/backend_win32_d3d11.c:1978-1998` | Use `MonitorFromPoint`/`GetMonitorInfoW` `rcWork`. |
| Missing `DXGI_MWA_NO_ALT_ENTER`; Win8.1 skips `FLIP_SEQUENTIAL` | `host/backend_win32_d3d11.c:2034,2046-2054` | Call `MakeWindowAssociation(..., DXGI_MWA_NO_ALT_ENTER)`. |
| Stuck mouse/keys on `WM_CAPTURECHANGED` / `WM_KILLFOCUS` | `host/backend_win32_d3d11.c:1803-1899` | Clear held mouse/key bitmasks on focus/capture loss. |
| No Win32 IME candidate window positioning | `host/backend_win32_d3d11.c:1900-1918` | Handle `WM_IME_STARTCOMPOSITION` + `ImmSetCompositionWindow`. |
| Title truncation mid-UTF-8 codepoint at 255 bytes | `host/backend_win32_d3d11.c:1407-1414` | Back up to UTF-8 lead byte before terminating. |
| `os_music_dir()` hardcodes `%USERPROFILE%/Music` (breaks redirected/non-English Music folders) | `host/os_win32.c:336-345` | Use `SHGetKnownFolderPath(FOLDERID_Music, ...)`. |
| OneDrive cloud files (`FILE_ATTRIBUTE_REPARSE_POINT`) misclassified as symlinks | `host/os_win32.c:374,545` | Check reparse tag (`IO_REPARSE_TAG_SYMLINK` / `IO_REPARSE_TAG_MOUNT_POINT`). |
| `WinHttpCrackUrl` fixed `path_w[2048]` & header line truncation at 255 B | `host/os_win32.c:1183-1250` | Widen buffers or handle `ERROR_INSUFFICIENT_BUFFER`. |
| `audio_dump_wav` uses ANSI `fopen` | `host/audio.c:372` | Use `_wfopen` on `_WIN32`. |
| `-mwindows` hides `--help`/fatal startup errors; `icon.rc` VERSIONINFO hardcoded `1.0.0.0` | `Makefile:253`, `apps/musicplayer/icon.rc` | Show `MessageBoxW` on fatal init error; sync version from build var. |

### Linux
| Issue | Location | Fix |
| :--- | :--- | :--- |
| Single-monitor startup-only HiDPI & XWayland fractional scaling blur | `host/backend_x11_gl.c:1510-1544` | Track per-monitor DPI / RandR changes. |
| `XdndPosition` unsigned 16-bit coord truncation on negative-coord multi-monitor setups | `host/backend_x11_gl.c:2166-2167` | Cast to signed `i16` before converting. |
| No `INCR` clipboard paste (large pastes > ~256 KiB silently fail) | `host/backend_x11_gl.c:1992-2010` | Implement X11 `INCR` property streaming. |
| ALSA hardcoded `FLOAT_LE`/48 kHz (fails on `hw:0,0`), `snd_pcm_drain` hang on USB DAC unplug | `host/audio.c:196,282-285` | Use `snd_pcm_drop` on teardown; allow `S16_LE` fallback. |
| `os_dir_next` ignores `DT_UNKNOWN` (breaks XFS `ftype=0`, NFS, FUSE) | `host/os_linux.c:645` | Fall back to `fstatat` when `d_type == DT_UNKNOWN`. |
| Unix socket `sun_path` 108-byte limit; `os_system_scroll_lines` ignores `$XDG_CONFIG_HOME` | `host/os_linux.c:1617,2154` | Check length cleanly / respect `XDG_CONFIG_HOME`. |
| `LC_NUMERIC` vulnerability in X11 event-log `snprintf("%6.1fs")` | `host/backend_x11_gl.c:1265` | Replace with locale-independent `cstr_fmt()`. |
| `addr2line` hardcoded on PATH; `Makefile` hardcodes `CC = clang` + silent `pkg-config` fail | `host/os_linux.c:1499`, `Makefile:3,6` | Make `CC ?=` overridable; fail explicitly if `pkg-config` misses required libs. |

### Media & Codecs
| Issue | Location | Fix |
| :--- | :--- | :--- |
| Windows case-sensitivity mismatch in `media.c` (`resolve_track_id_locked`, `meta_cache_*`, `rename_relpath`) + `media_basename` only checks `'/'` | `host/media.c:389,505,558-589,1881,1907,2191` | Use case-folded path compare/hash on `_WIN32`; handle `'\\'`. |
| `state.ini` truncates paths to `MEDIA_PATH_MAX` (384 B) vs `OS_PATH_MAX` (4096 B) | `include/media_view.h:18`, `host/media.c:1123-1172` | Store full `OS_PATH_MAX` paths in backend state; display truncated only in UI view. |
| 5.1 / 7.1 surround drops center (dialogue), LFE, and rear channels | `third_party/audio/codecs_impl.c:704-709` | Standard stereo downmix (`FL + 0.707*C + 0.707*SL`, etc.). |
| > 2 GiB / > 4 GiB seeking limits (`dr_*` 32-bit `int` seek cb, RF64 `u32 csz`, `stb_vorbis_seek` `u32`) | `third_party/audio/codecs_impl.c:142-162,390,729` | Document or guard > 2 GiB seeks; clamp `stb_vorbis_seek` target. |
| Unsupported common audio formats (`.m4a`/`.aac`/`.opus`/`.aiff`/`.wma`/`.wv`) | `host/media.c:251-260` | Document supported formats or add decoders. |
| Stacked ID3v2 (`if` instead of `while`); identical > 64 KiB cover art `content_hash` collision; `WAVE_FORMAT_EXTENSIBLE` (`0xFFFE`) falls back; `strstr(path, "f32")` matches parent dirs; missing waveform when `total_est == 0`; linear resampling aliasing | `third_party/audio/codecs_impl.c:226,398,430-437,504-525,577-585,745-788,927` | Change `if` to `while`; include mid/tail bytes in `content_hash`; check only basename/extension for `f32`; handle `0xFFFE`. |

### Updater & Server
| Issue | Location | Fix |
| :--- | :--- | :--- |
| Relative URL resolution ignores HTTP redirects (`effective_url`) & slices inside `?query=...` | `host/updater.c:510-550,911`, `host/os_linux.c:2439`, `host/os_win32.c:1258` | Capture `CURLINFO_EFFECTIVE_URL` / `WINHTTP_OPTION_URL` and strip `?`/`#` before joining. |
| Clock skew breaks `expires_unix` without hint & backward jump stalls auto-check indefinitely | `host/updater.c:683-687,1410-1411` | Treat `now < last_check_unix` as elapsed; report suspected clock skew via HTTP `Date:`. |
| Linux `/usr/bin/curl` fallback exposes `X-FC-Token` on `/proc/<pid>/cmdline`, ignores `cancel_flag`/progress, caps 4 headers / 255 B | `host/os_linux.c:2465-2534` | Pass headers via curl `-K -` stdin config; wire cancel/progress or prefer libcurl. |
| `feed_url[256]` / `ManifestArtifact.url[256]` truncate presigned CDN URLs; `notes[512]` truncates long notes | `include/updater_view.h:41-45`, `apps/musicplayer/app_state.h:59-60` | Widen URL buffers to `1024` bytes. |
| `download_and_decode_artifact` holds compressed + raw binaries simultaneously (up to 256 MiB); `SRV_MAX_DELTAS=3` picks arbitrary dir order; semver ignores `-prerelease`; non-constant-time token compare; concurrent relaunch increments `attempts` | `host/updater.c:115-123,460,1055`, `host/update_server.c:480,1170` | Stream-decompress to disk; sort delta archive by semver/mtime; constant-time token comparison. |

### Runtime, Marshal, Plugins & WASM
| Issue | Location | Fix |
| :--- | :--- | :--- |
| `schema_text_is_valid()` hardcodes `long` = 8 B and mis-sizes multi-word types (`unsigned char`) | `host/jit_host.c:353-413`, `third_party/unravel/marshal_parser.c:214,248` | Disallow `long`/`signed`/`unsigned` (matching `style_check.py`) or parse full specifiers. |
| Aux plugins skip `sizeof(App)` ABI check (`require_app_size = 0`); `bcheck` registration cache misses `media`/`updater` remaps and leaks transient caller bounds | `host/plugins.c:217,572-590,727-757,791-800` | Pass `require_app_size = 1`; cache all view pointers; register preview `App`/title. |
| Raw native-endian binary handoff/snapshot blobs & null-pointer `offsetof` UB | `host/handoff.c:120`, `host/guest.c:1556` | Use standard `offsetof()`; validate `struct_size` on `GMSG_PREFILL`. |
| Doc/code drift & hard caps: `UI_TEXT_BYTES` is 256 KiB abort (not 64 KiB truncate); `1024` widgets abort; `4095` B clipboard; `64` browse entries; `16` server apps; `16 MiB` IPC ceiling; `fastc_reset_ui()` leaks `undo.targets` | `include/fastc.h:87-89`, `host/ui.c:14-18,1308,2154-2170`, `include/media_view.h:20`, `include/updater_view.h:24`, `host/guest_ipc.h:35` | Free `undo.targets` in `fastc_reset_ui()`; align docs; raise or dynamically grow real-user caps. |
| Deep `libtcc` ABI/backtrace-format coupling; `Makefile` `ls \| grep` over filename containing space (`marshal_pack_enum_orderd .c`); `fmt_utc_date(u32)` Year-2106 wrap; `ZSTD_d_windowLogMax = 27` (128 MiB) on 32-bit | `host/modules.c:231-316`, `Makefile:9`, `include/base.h:1302`, `third_party/updater/updater_crypto.c:202` | Explicit file list in `Makefile`; `i64` in `fmt_utc_date`; pin `libtcc` version. |
| `backend_wasm.c` lacks `DRAW_CMD_SDF` styling, `DRAW_CMD_ICON`, font sizes, `cursor_kind`, `tooltip_text` | `export/backend_wasm.c:56-111`, `export/wasm_host.js:28-35` | Forward font/cursor/tooltip fields and implement Canvas2D rounded-rect SDF/icon drawing. |

---

## 5. Verified Strengths (Already Solid)

- **Zero third-party DLL dependencies on Windows:** `bin/musicplayer.exe` imports strictly core system DLLs (`d3d11`, `GDI32`, `KERNEL32`, `msvcrt`, `ole32`, `SHELL32`, `USER32`) — no MSVC runtime or MinGW `libgcc`/`libwinpthread` DLLs needed.
- **No x86 inline assembly or SIMD intrinsics:** Zero `rdtsc`, SSE/AVX intrinsics, or architecture-locked assembly in `host/`, `export/`, or `tools/`.
- **Clean COM apartment separation:** Win32 UI thread uses STA and the audio playback thread initializes MTA independently — no COM apartment conflict.
- **Custom formatting & float parsing (`cstr_fmt`, `cstr_parse_f64_prefix`):** Immune to MSVCRT `%llu` quirks and `LC_NUMERIC` decimal-comma corruption (except one `snprintf` in `backend_x11_gl.c:1265`).
- **Safe Windows relaunch & install-dir checks:** Self-update uses `os_exe_path` (immune to relative `argv[0]` / Explorer launches), quotes `CreateProcessW` args cleanly, and pre-checks read-only install directories.
- **Null-safe app degradation:** `apps/musicplayer/app.c` and `apps/managerc/app.c` null-check `host->media`, `host->updater`, and `host->project` and syntax-check cleanly for `wasm32`.

---

## 6. Recommended Fix Roadmap

### Tier 1 — Immediate Safety & Stability (Current Win10/11 + Modern Linux Users)
1. Fix `base_mem_zero` / `base_mem_copy` strict-aliasing UB (`include/base.h`) and `sb_vfmt` `%ld` Win64 LLP64 + float-to-`u64` UB (`include/base.h`).
2. Fix >8-channel WAV stack buffer overflow (`codecs_impl.c:660-667`) and `text_ops.c` `cap == 0` OOB write (`host/text_ops.c`).
3. Fix 100% CPU busy-spin when no audio device exists (Windows & Linux) + add WASAPI device hot-swap (`AUDCLNT_E_DEVICE_INVALIDATED`) and D3D11 `DEVICE_REMOVED` recovery.
4. Fix `X-FC-Token` leak on HTTPS→HTTP auto-downgrade & cross-host redirects (`host/updater.c`, `os_linux.c`, `os_win32.c`), plus `.users.tsv` mutex/32-user truncation bug (`host/update_server.c`).
5. Fix Windows ANSI `main` (`CommandLineToArgvW`), add `MoveFileExW` retry backoff for Defender/OneDrive, and remove `-fno-unwind-tables` on Win64.
6. Fix symlink cycle detection in `host/media.c` and `export/main.c` 128 KiB → 4 MiB frame arena mismatch.

### Tier 2 — Real-World Compatibility & Internationalization
1. X11 UTF-8/IME input (`Xutf8LookupString` + `XIM`/`XIC`) and non-US keyboard shortcuts; Win32 IME caret positioning.
2. Windows `MAX_PATH` (`\\?\` + `RT_MANIFEST` `<longPathAware>`) and `SHGetKnownFolderPath(FOLDERID_Music)` + case-insensitive Windows path keys in `host/media.c`.
3. Linux `fontconfig` lookup + `O_NOFOLLOW` symlink fix for configs/`~/Music` + `memfd_create` temp-file fallback + per-user `/tmp` paths.
4. Search `PATH` for `zstd`/`curl`, define `-DMARSHAL_LITTLE_ENDIAN` (+ fix `marshal_pack_struct.c:332`), and check `exit_code == 127` in `bg_clang_worker()`.
5. Non-blocking/pooled HTTP update server with total header deadline + IPv6 support.

### Tier 3 — Broader OS / Distro / Hardware Reach
1. Lower Linux release `GLIBC` floor (build against glibc ≤ 2.28 / `dlopen` optional desktop/audio libs) and switch X11 GL to Core 3.3 via `glXCreateContextAttribsARB`.
2. Windows 7 / 8.1 support: precompile D3D11 SM 4.0 shaders (eliminate `d3dcompiler_47.dll`), drop Win10-only WASAPI flags with `GetMixFormat` fallback, enable WinHTTP TLS 1.2.
3. ARM64 Linux crash context + updater platform tag (`linux-arm64`) + `os_tcp_*` on Windows.

### Tier 4 — New Platforms & Targets
1. Repair `make wasm` (`freestanding.c`, `wasm-shim.c`, `wasm_host.js` `Float32Array`/clip/keys/text).
2. Native Wayland/EGL backend on Linux.
3. macOS / FreeBSD support (`os_macos.c`, Cocoa/Metal, CoreAudio, Mach-O updater verification).
