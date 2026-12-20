INFOAPP & LIVE-C PLATFORM BENCHMARKS
====================================

### First native scenarios (Linux, native preset)

Five independent `bin/fc_scenarios --group NAME --repeat 6` launches per fixture after building. Setup includes first step and health check; count setup once per process. Timed bodies include final status, not shutdown. Median setup / median and nearest-rank p95 body over 30 trials:

- demo: 90.5 ms / 13.2 and 43.3 ms (26 requests including forced reload).
- musicplayer: 117.7 ms / 168.9 and 212.5 ms (29 requests, font preview and cancel only).

Not a comparison with the entire Python suite. No equivalent Python timing or virtual audio yet.
Machine: Linux x86_64 (4-core VirtualBox VM, DISPLAY=:0.0)
Compilers: Odin (master), tcc 0.9.28rc + libtcc.a, gcc 11.4, clang

1. BUILD & RELOAD TIMINGS (median of 3-5 runs)
----------------------------------------------
Odin single binary (-o:minimal, baseline)          : 5212.5 ms
Odin single binary (-o:none)                       : 3901.9 ms
Odin hot-reload host (make host, -o:none)          : 2877.3 ms
Odin hot-reload app .so (make app, -o:none)        : 1273.7 ms
Odin typecheck only (odin check src/ui)            :  330.8 ms

C + Unravel full clean build (gcc -O0, 115k LOC)   : 6500.6 ms
C + Unravel full clean build (clang -O0, 115k LOC) : 4887.3 ms
C + Unravel full clean build (tcc, 115k LOC)       :  338.2 ms
C app + prebuilt libunravel.a (tcc full link)      :   56.6 ms

Single-file src_c/app.c -> .o (gcc -O0)            :  149.5 ms
Single-file src_c/app.c -> .o (clang -O0)          :  111.5 ms
Single-file src_c/app.c -> .o (tcc, with libc hdr) :    8.9 ms
Single-file src_c/app.c -> .o (tcc, libc-free)     :    4.87 ms

libtcc in-memory JIT (with libc headers)           :    7.7 ms
libtcc in-memory JIT (libc-free, --no-bounds)      :    4.26 ms
libtcc in-memory JIT (libc-free, -b bounds ON)     :    4.79 ms
Unravel Marshal live AppState migration (400->408B):    0.11 ms
Background clang -Wall -Wextra -Wshadow -Wconv     : ~110.0 ms (async, 0 ms reload impact)

2. AGENT / DEV ITERATION WORKFLOW COMPARISON (TCC -b ON)
--------------------------------------------------------
Workflow A: Polling (100 ms stat() loop + plain-text log)
  Test 1 (Edit -> COMPILE_OK)                      :   50.2 ms
  Test 2 (Trap -> Crash -> Fix -> CRASH_REPRO_FIX) :  164.7 ms
  Test 3 (8 screenshots, 4 views x 2 font sizes)   :    N/A (no in-process control)
  Test 4 (Live state inspection via edit+reload)   :   62.3 ms

Workflow B: Option C Unix Domain Socket (/tmp/infoapp.sock + poll() wakeup)
  Test 1 (Edit -> reload RPC -> OK)                :    7.94 ms  (6.3x faster; best 6.39 ms)
  Test 2 (Trap -> Crash -> Fix -> CRASH_REPRO_FIX) :   37.10 ms  (4.4x faster; best 28.53 ms)
  Test 3 (8 screenshots, 4 views x 2 font sizes)   :  131.21 ms  (16.40 ms/frame, 1280x800 PPM)
  Test 4a (dump state via Marshal marshal_print)   :    0.28 ms  (222x faster, zero edits)
  Test 4b (dump layout microui rects/text/clips)   :    0.10 ms  (zero edits)

Workflow C: Reusable Plugin Platform + Portable UDP (127.0.0.1) + On-the-Fly C eval
  bin/fastc --app apps/demo (on-the-fly eval):    1.36 ms  (compile + bounds-checked run)
  Test 1 (Edit -> UDP reload -> OK)                :   11.76 ms  (best 7.53 ms, -b bounds ON)
  Test 2 (Trap -> Crash -> Fix -> CRASH_REPRO_FIX) :   52.03 ms  (best 43.16 ms)
  Test 3 (C eval 8-frame headless layout audit)    :   17.25 ms  (1078 mu cmds audited, 2.15 ms/frame)
  Test 4a (UDP dump state via Marshal)             :    0.15 ms  (zero edits)
  Test 4b (UDP dump layout rects/text/clips)       :    0.07 ms  (70 microseconds, zero edits)

3. CODEBASE & BINARY SIZES
--------------------------
Odin app code (master: src/*.odin, src/ui/*.odin)  :   2644 LOC
Odin vendor deps (microui + karl2d)                :  71599 LOC

C app + platform code (exp/unravel-c src_c/)       :   4046 LOC
  - UI + state + api (app.c, app_state.h, api.h)   :   1566 LOC
  - Hardware collectors (sysinfo.c)                :    649 LOC
  - Freestanding base layer (base.h)               :    342 LOC
  - Host + JIT + VM + Marshal + Popup + Socket     :   1454 LOC
C vendor deps (microui + stb_truetype)             :   7820 LOC
C vendor deps (Unravel Marshal compiled files)     : 104789 LOC

Binary sizes: infoapp_jit=2.1M, infoapp_tcc=1.7M, infoapp_gcc=1.6M, infoapp_clang=1.6M
