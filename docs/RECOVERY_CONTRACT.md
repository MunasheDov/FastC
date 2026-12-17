# Tick recovery contract

This describes the current single-app runtime, not the proposed multi-plugin sandbox.

## Progress and commit
- `history_total` counts attempted split-mode ticks, including the faulting input.
- `committed_tick` advances only after the Host receives a structurally valid complete frame. Guest probes run before frame publication.
- `inspect [state]` reads the Host's private committed AppState and schema without contacting the Guest. The Guest stages complete bytes in shared memory before acknowledgement. The Host publishes on setup, successful reload, validated frame, or complete recovery, never on partial replay. This is not a dump of fault-time writes.
- Snapshots contain Marshal AppState, pointer-free owned settings, committed tick, and previous-input state, paired with an in-memory undo-history sidecar (separate from disk blobs) that is restored on `guest_restart`/`rewind`/`replay` and cleared on hot reload. Guest process death does not preserve its private allocations.
- Fault-time writes are not a clean recovery baseline. Restore the latest valid snapshot and replay the required recorded inputs, or start from setup only when complete history is available.

## Recovery outcomes
`guest_restart` succeeds only after restoration and every required replay frame succeeds. Partial replay never emits `GUEST_REPLAY_DONE`. Missing history, invalid/failed restore, failed spawn, protocol failure/timeout, or a reproduced crash terminates the replacement Guest and leaves a failure overlay.

Status/replies expose attempted/committed progress plus `recovery_error_stage` and `recovery_error_tick`. Stages include `history_gap`, `restore`, `spawn`, `replay`, and `reproduced_crash`. Comms-thread fields are individually atomic, not a coherent transaction across every field.

Replay drains inline status/audio messages using the same frame receiver as normal execution, but discards audio playback. Audio forwarding return values remain deterministic. IPC deadlines cover partial reads/writes, not only initial readiness.

## In-process mode
Bounds-trapped execution restores pre-step state/settings or rolls back to the retained generation. There is no unprotected retry of the failing tick. Snapshot allocation failure prevents execution. This mode is not OS-isolated and cannot safely recover from every native fault.

## Limits
- Eval and other external mutations are not a complete replay event log. Mutations after the last snapshot may not be reproducible; do not equate frame-input replay with complete deterministic application recovery.
- Filesystem/network writes and other external effects are not rolled back or generally deduplicated. Only replay audio is suppressed here.
- UI interaction caches are reconstructed rather than serialized; cross-snapshot drag/focus equivalence is not guaranteed.
- Initialization runs in a replacement Guest before snapshot restoration. Setup must not be assumed side-effect-free.
- Settings and state commits do not turn arbitrary native execution into a security sandbox.

## Verification
Run `make test-recovery`, `make test-project`, `make test-ui`, and `make test-render`.

Recovery integration tests cover exact snapshot/tail state and settings, split-mode undo checkpoint/restore/replay and reload reset, symbolized split bounds/SIGFPE/SIGSEGV fault reports across generations (`fault` + `ERR runtime_crash` snippets, region/field analysis, and multi-frame module backtraces), history-ring exhaustion (`history_gap`), malformed `GMSG_RESTORE` IPC rejection, direct `GuestSnapshotHeader.prev_input` snapshot inspection, audio-producing replay, keyboard edges and held state, deterministic fault reproduction, and no-split rollback after partial writes. UI tests also pass ASan/UBSan.
