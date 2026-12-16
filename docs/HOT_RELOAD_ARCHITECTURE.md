# Architecture Design Document: Hot-Reloading, Crash-Recoverable Plugin Platform

## 1. Executive Summary & Design Goals

This document specifies a **two-process (Host + Guest) C development platform** designed for rapid iteration, deterministic crash recovery, and high-efficiency introspection by both AI agents and human developers.

### Core Objectives
* **Rock-Solid Host Isolation:** Guest plugin code is treated as untrusted and expected to crash, hang, or misbehave. Faults must never take down the Host or corrupt Host-owned state.
* **Sub-Second Iteration:** Individual plugins (~500–1,000 lines of C) compile and hot-reload in milliseconds without restarting the session or losing state.
* **Zero-Guesswork Introspection:** Full runtime state, diffs, and fault context are queryable over a compact text control interface (`stdio` / UDP) without inserting `printf`s or grepping across a monolith.
* **Process Token Efficiency:** Optimize for *process* token efficiency (fewer debugging turns, unambiguous diagnostics, deterministic replay, and single-file plugin context) rather than terse syntax.

### Architectural Influences
* **Eskil Steenberg (*Architecting LARGE software projects*):**
  * **Two-Struct ("Washing Machine") Contract:** Every plugin exposes a read-only **State** struct ("what I can tell you") and a **Command** schema ("what I need to know").
  * **Self-Describing Descriptors:** Plugins declare their metadata/schemas (e.g., via Marshal) so generic tooling and agents can inspect and drive them without hardcoded domain knowledge.
  * **Headless Core & Black-Box Tooling:** All inputs and state transitions pass through an authoritative core, enabling external recorders, replayers, and fault injectors.
* **Chris Wellons (NullProgram — *Pull, Don't Push*):** Strict single-writer ownership. A plugin only ever writes to its own memory, eliminating write-write races and cross-plugin corruption.
* **Casey Muratori (*Designing and Evaluating Reusable Components*):** Pull-based flow control. Plugins poll their own inboxes rather than registering callbacks, keeping execution order explicit and debuggable.

---

## 2. Two-Process System Topology

The system consists of exactly **two OS processes** to balance hard crash isolation with low-latency plugin execution.

```text
+-------------------------------------------------------------------+
|  HOST PROCESS (Trusted Kernel / Watcher)                          |
|  - Owns OS resources (Window, Audio, Network, Filesystem)         |
|  - Owns Shared Memory (AppState, Descriptors, PlatformIO)         |
|  - Runs Compiler (libtcc / clang) & Schema Migration              |
|  - Owns Input Log & Periodic Snapshots (Deterministic Replay)     |
|  - Exposes Agent Control Surface (stdio / UDP)                    |
+-------------------------------+-----------------------------------+
                                |
       Control Pipe / Futex     |     Shared Memory (mmap / FileMapping)
       + Sealed Code FD / DLL   |     (Page-Aligned Plugin Slices)
                                v
+-------------------------------------------------------------------+
|  GUEST PROCESS (Sandboxed Plugin Runner)                          |
|  - Thin (~200 LOC) execution loop; zero OS/filesystem privileges  |
|  - Loads Host-compiled plugin modules                             |
|  - Executes enabled plugins in manifest order                     |
|  - Routes Outbox -> Inbox commands between ticks                  |
+-------------------------------------------------------------------+
```

### Sandboxing Strategy
Because the Guest never performs OS I/O directly (all I/O flows through Host-owned shared memory), it can be tightly locked down immediately after startup:
* **Linux:** `seccomp-BPF` allowlist restricting the Guest to minimal syscalls (`read`, `write`, `futex`, `exit`, `sigreturn`, and `dlopen` on Host-supplied sealed memory file descriptors). Any forbidden syscall terminates the Guest with `SIGSYS`.
* **Windows:** Restricted Token / AppContainer (no filesystem or registry writes) + Job Object (CPU/RAM caps, no child processes, kill-on-Host-close) + `SetProcessMitigationPolicy` (e.g., `ProcessSystemCallDisablePolicy`).

---

## 3. Host-Side Compilation & Hot-Reloading

Compilation runs strictly in the **Host** process rather than JIT-ing inside the Guest.

### Benefits
* **Safe Failure:** Syntax or compiler errors fail inside the Host, returning concise diagnostics to the agent while the Guest continues running the last good build.
* **No `PROT_WRITE | PROT_EXEC` in Guest:** The Guest never needs executable-writable memory pages or read access to the source tree.
* **Pre-Load Gatekeeping:** The Host validates the compiled module's descriptor, checks invariants (e.g., no mutable globals), and runs fail-closed Marshal state migration *before* handing it to the Guest.
* **Swappable Backends:** Use `libtcc` (`TCC_OUTPUT_DLL`) for sub-10ms dev reloads, or swap in `clang`/`msvc` for optimized or sanitizer builds without changing the Guest runner.

### Loading Mechanics
* **Linux (Zero Disk I/O):** Host compiles into an anonymous RAM file via `memfd_create`, seals it read-only (`F_SEAL_WRITE`), and passes the fd to the Guest over a Unix domain socket (`SCM_RIGHTS`). The Guest calls `dlopen("/proc/self/fd/N", RTLD_NOW)`.
* **Windows:** Host compiles to a versioned `.dll` (e.g., `physics_0042.dll`) in a read-only staging directory; the Guest calls `LoadLibrary`. Versioning avoids Windows file-locking on active DLLs, and the Host cleans up old versions after unload.

---

## 4. Shared Memory Layout & Strict Isolation

The Host allocates a single shared-memory region divided into **page-aligned slices**.

```text
+-------------------------------------------------------------------+
| Page 0: Shared Header                                             |
|   tick, dt_us, manifest_version, active_plugin_id, fault_record   |
|   PlatformIO (in, cfg, out)                                       |
+-------------------------------------------------------------------+
| Read-Only Descriptor Arena (PROT_READ, append-only)               |
|   Flat PluginEntry[] manifest + Marshal schema blobs              |
|   (Uses integer handles & byte offsets—zero raw pointers)         |
+-------------------------------------------------------------------+
| [Guard Page: PROT_NONE]                                           |
+-------------------------------------------------------------------+
| Plugin 0 Slice: State (POD) | Outbox | Inbox (Read-Only to P0)    |
+-------------------------------------------------------------------+
| [Guard Page: PROT_NONE]                                           |
+-------------------------------------------------------------------+
| Plugin 1 Slice: State (POD) | Outbox | Inbox (Read-Only to P1)    |
+-------------------------------------------------------------------+
```

### Key Isolation Guarantees
* **Guard Pages:** Unmapped/no-access pages between plugin slices catch buffer overruns immediately before they corrupt neighboring plugins.
* **Active-Slot Protection:** During Plugin $i$'s tick, the Guest runner can keep all *other* plugin slices `PROT_NONE` (or `PAGE_NOACCESS`), making it physically impossible for Plugin $i$ to dereference into another plugin's memory.
* **Zero Cross-Plugin Pointers:** No raw pointers are ever stored in `AppState`, `StateOut`, or command payloads. Everything crossing a tick or plugin boundary is a `PluginHandle` (slot index + generation) or byte offset.

---

## 5. Plugin Discovery & Inter-Plugin Communication

The application is composed declaratively from a flat Host-managed manifest of ~1,000-line plugins (e.g., `input_map.c`, `physics.c`, `ai.c`, `render_ui.c`), any of which can be toggled or reloaded on the fly.

### 5.1 Discovery via Manifest
1. Plugins query the read-only Descriptor Arena by name (`"physics"`) or capability tag (`"audio_sink"`) to obtain a `PluginHandle`.
2. The Host increments `header->manifest_version` whenever any plugin is loaded, unloaded, toggled, or reloaded.
3. At the start of a tick, a plugin checks `if (cached_version != header->manifest_version)` and re-resolves its handles—eliminating per-tick string lookups while adapting instantly to live reloads.

### 5.2 Reading State: Copy-Out (Option B — Zero Cross-Plugin Pointers)
To observe another plugin's continuous `StateOut`, a plugin **never receives a pointer** to the other plugin's page. Instead, it requests a validated copy into a stack-local struct:

```c
// Plugin A reads Plugin B's StateOut via copy-out
WasherState w = {0};
if (host_read_state(washer_handle, WASHER_SCHEMA_HASH, &w, sizeof(w))) {
    // Safe local copy; Plugin B's memory remains PROT_NONE during A's tick
    draw_temp(w.current_temp);
}
```

* If the target plugin is **disabled** or **unloaded**, `host_read_state` returns `false`.
* If the target plugin **reloaded with an incompatible struct layout**, the `schema_hash` mismatch returns `false` and logs a diagnostic to the Host instead of reading garbage bytes.

### 5.3 Sending Commands: Outbox → Inbox (Single-Writer Pull)
For discrete or many-to-one commands, plugins write only to their **own** outbox. Between ticks, the Guest runner routes outbox messages into each target's read-only inbox.

```c
// 1. Sender (Plugin A) appends to its own outbox
WasherCmd cmd = { .mode = MODE_RINSE, .target_temp = 40 };
outbox_push(a_outbox, washer_handle, CMD_SET_CYCLE, &cmd, sizeof(cmd));

// 2. Between ticks: Runner routes all outboxes -> target inboxes, resets outboxes

// 3. Receiver (Washer) pulls from its read-only inbox during its own tick
CmdView msg;
while (inbox_next(washer_inbox, &msg)) {
    if (msg.type == CMD_SET_CYCLE) {
        const WasherCmd *c = (const WasherCmd *)msg.data;
        washer_state->mode = c->mode;
        washer_state->target_temp = c->target_temp;
    }
}
```

* **Attribution:** Every command header records `(sender_id, target_id, cmd_type, byte_len)`, giving agents a complete audit trail of what triggered a state change.
* **Dead-Lettering:** Commands sent to a disabled plugin are safely dropped and optionally logged by the Host.

---

## 6. Fault Lifecycle, Recovery & Deterministic Replay

The Host manages the Guest through a three-state machine:

1. **`RUNNING`:** Host feeds deterministic ticks (`tick`, `dt_us`) and recorded `PlatformIO` inputs to the Guest. Before calling `plugin[i].tick()`, the Guest writes `header->active_plugin_id = i`.
2. **`FAULTED` (Frozen):** Triggered by a signal (`SIGSEGV`, `SIGFPE`, `SIGSYS`), assertion, or **Host watchdog timeout** (catching infinite loops).
   * The Guest process dies or is killed by the Host.
   * Because the Host owns the shared memory, **all `AppState` survives intact**.
   * The Host reads `header->active_plugin_id` and fault metadata, freezes the tick clock, and notifies the agent.
3. **`RECOVERED`:** The agent inspects the frozen state, edits the offending plugin's `.c` file, and issues `reload`.
   * The Host compiles the plugin, spawns a fresh Guest mapped to the shared memory (or restores the last clean snapshot), migrates the plugin's state if its schema changed, and **replays the recorded input log** up to `fault_tick` to verify the fix.

### Handling Delayed Crashes
Because bugs often corrupt state ticks *before* a crash manifests (e.g., bad index at tick 412, segfault at tick 430), the Host takes periodic `AppState` snapshots alongside the deterministic input log. The agent can `rewind` to earlier ticks and run `diff` to binary-search the exact tick where the invariant first broke.

---

## 7. Host–Agent Control Surface (`stdio` / UDP)

The agent communicates exclusively with the Host using a compact, token-efficient text protocol:

| Command | Description |
|---|---|
| `status` | Returns lifecycle state (`RUNNING` \| `FAULTED` \| `COMPILE_ERROR`), current `tick`, `active_plugin_id`, fault reason, and short backtrace. |
| `inspect <plugin> [path]` | Pretty-prints a plugin's `State` or `Inbox` from Host shared memory using its Marshal schema—no Guest execution required. |
| `diff <plugin>` | Shows only the fields in `<plugin>`'s state that changed between `tick - 1` and `tick`. |
| `send <plugin> <cmd> <fields>` | Injects a synthetic Marshal command directly into `<plugin>`'s inbox for isolated testing (even with other plugins toggled off). |
| `toggle <plugin> <on\|off>` | Enables or disables a plugin in the manifest and increments `manifest_version`. |
| `reload <plugin>` | Recompiles `<plugin>` on the Host, migrates state, and hot-swaps it into the Guest. |
| `rewind <tick>` / `step [n]` | Restores the nearest snapshot and deterministically replays recorded inputs to `<tick>` or advances `n` ticks. |
