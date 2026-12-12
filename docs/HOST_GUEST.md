# FastC Host/Guest Split — Design

Goal: a plugin (Guest) can never kill or deadlock the Host. The agent can
always query status and issue force commands, even while the app is wedged
or dead.

## Processes

- **Host** (`bin/fastc --app <dir>`, default): owns X11 window/GL via
  `backend_x11_gl`, input pumping + prefill/history, MCP-direct
  transports (via `cmd_core`), crash overlay, Guest lifecycle, replay.
  Never executes plugin code.
- **Guest** (`bin/fastc --guest --app <dir>`): owns libtcc JIT, AppState,
  step/eval execution, Marshal migration, clang check. No window/transports.
  Spawned by the Host; communicates over a `socketpair` inherited fd.

Mode selection: `--split` (default ON when built with USE_LIBTCC_JIT? No —
opt-in flag `--split` for safety during rollout; `--no-split` forces the
legacy in-process path). Guest is launched as
`<self> --guest --app <dir> --ipc-fd <N>` reusing argv[0] via /proc/self/exe.

## IPC (socketpair, framed messages)

All messages: `u32 type, u32 len, payload[len]` (len<=16MB).

Host->Guest:
- `MSG_PREFILL` (FrameInput bytes, 208) — one per frame before step.
  Guest also keeps prev internally; Host keeps history ring regardless.
- `MSG_STEP` (empty) — run one prefilled frame, reply MSG_FRAME.
- `MSG_EVAL` (code text) — run eval, reply MSG_REPLY(text).
- `MSG_RELOAD` ({force:u8}) — reply MSG_REPLY(text) with reload result.
- `MSG_DUMP_STATE`, `MSG_DUMP_INPUT`, `MSG_DUMP_LAYOUT`, `MSG_SHUTDOWN`,
  `MSG_PING` — thin wrappers returning MSG_REPLY(text).
- `MSG_STATE_PUSH` (Marshal-serialized AppState bytes) — restore after
  respawn: Guest applies via Marshal transform, then MSG_REPLY.
- `MSG_REPLAY` ({count:u32}) — Guest steps `count` recorded frames from
  history replay buffer supplied by following MSG_PREFILLs? Simpler: Host
  sends each historic FrameInput as MSG_PREFILL+MSG_STEP and discards
  frames until caught up. No special message needed.

Guest->Host:
- `MSG_FRAME` {generated FrameOutput header + serialized mu commands}.
  mu commands: count, then per command {type, rect/font/pos/color/id,
  text_len+bytes for TEXT}. Host replays them into its own render list
  (backend_present walks Host-side commands; Guest mu_Context emits,
  Host renders — draw calls never cross as code).
- `MSG_REPLY` (text) for eval/dump/reload results.
- `MSG_STATUS` (text lines COMPILE_OK/STATIC_CHECK) forwarded verbatim.

Steps are strictly synchronous request/response on the socketpair: Host
sends PREFILL+STEP, waits for FRAME (with poll timeout; timeout = wedged).

## CrashReport (shared memory)

`mmap(MAP_SHARED|MAP_ANONYMOUS)` created by Host before fork/spawn, passed
by inheriting the fd (same trick as ipc fd: pass_fds via fork+exec keeps
fds; mmap survives exec only if MAP_SHARED file-backed — use `memfd_create`
+ `ftruncate`, map in both). Struct:

```c
typedef struct {
  volatile uint32 seq;        /* odd=writing, even=stable; Host ignores odd */
  int32  kind;                /* 1=bounds trap 2=SIGSEGV 3=SIGBUS 4=SIGABRT 5=SIGFPE */
  int32  line; char file[128]; char func[64]; char msg[256];
  char   bt[16][128]; int32 bt_count;
  uint32 gen; uint64 state_bytes;
} CrashReport;
```

Guest installs: `sigaction(SIGSEGV/SIGBUS/SIGABRT/SIGFPE)` + libtcc
backtrace callback writes (plain stores into the mapping, fence via seq
odd/even, no locks/allocs), then `_exit(75)`. Bounds path: `tcc_bt_cb`
fills report and `_exit(75)` *instead of* longjmp rollback — Guest never
recovers in place (per project doc). No crash handler in Host needed beyond
reading the report.

## Host supervision loop

- Spawn Guest; read MSG_STATUS until COMPILE_OK (or timeout -> overlay ERR).
- Each frame: pump X11, prefill, history_push(input), send PREFILL+STEP.
  Poll socket with deadline (e.g. 100ms > normal ~3ms):
  - FRAME received -> render, commit prev.
  - EOF/timeout -> GuestDead: read CrashReport, fill CrashOverlay, emit
    status + push `ERR guest_crash` handling into cmd path (agent sees it
    via next ping/dump or immediate status log), keep window alive showing
    overlay. MCP stays responsive (Host thread never blocked — poll
    timeout bounds each wait).
- On overlay dismiss or `reload` verb: respawn Guest, push last-known-good
  AppState via MSG_STATE_PUSH, replay history from respawn snapshot to
  crashpoint frame-by-frame (frames discarded), then resume live.
  History ring: last 600 FrameInputs (600*208B=125KB) + snapshot index.

## cmd_core in split mode

`cmd_execute_*` in Host must NOT call jit_* directly. Add a transport
indirection: in split mode, Host-side handlers forward to Guest
(MSG_EVAL/MSG_RELOAD/MSG_DUMP_*) and return the guest reply verbatim.
`step` verb: Host-local loop of prefill+MSG_STEP (or one MSG_STEP_BATCH
with N prefills — start simple: loop). `dump input` stays Host-local
(history snapshot). `input *` stays Host-local (queues). Marshal binary
injection forwards bytes to Guest (MSG_STATE_PUSH + transform there).

Implementation: `cmd_core` gains `guest_rpc(packet)->reply` hook; when
`g_rt.split` set, handlers route through it. Keep function signatures.

## Determinism requirements (for replay fidelity)

Guest must not read wall-clock/urandom: `time_ns` comes from Host prefill
(already), `rng_seed` must be seeded once and recorded (Host sends seed in
spawn handshake; Guest derives all randomness from AppState.rng_state
which apps already do for Tetris). Document: apps using host->rng_seed()
per-frame will diverge on replay; acceptable v1 caveat, logged.

## Restore fidelity (v1)

Respawn restores the last periodic serialized snapshot (every 60 frames,
post-step) and replays only the tail since it. Verified: score/pieces
survive kill+restart (36 vs 38 live — one soft-drop cell of replay drift
from live-loop dt jitter interleaving with batch steps; mechanics exact,
sub-frame timing not guaranteed). Full-history replay from fresh state
remains the fallback when no snapshot exists.

## Rollout

1. `--split` flag, default off; legacy path untouched when off.
2. Guest mode + IPC + FRAME round-trip; X11/GL Host rendering from wire cmds.
3. CrashReport + overlay + respawn; no replay yet (fresh state).
4. History ring + STATE_PUSH restore + replay-to-crashpoint.
5. Flip default on after verification; keep `--no-split` escape hatch.
