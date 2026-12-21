# Native standalone runtime

[CMakeLists.txt](../CMakeLists.txt) compiles `FC_EXPORT_SRCS` once per native platform into `fc_export_host`. Put shared runtime sources there, not in both platform branches. Keep OS and backend selection in the platform targets. WASM has its own entry point and metadata generator; it shares the guest adapter, not the native service table.

[FastCApp.cmake](../cmake/FastCApp.cmake) links each app directly and generates `gen/<app>_meta.c` with state-size, optional `setup` and required `draw` wrappers plus the definition of `g_fastc_app_meta`. Both the generator's output and [main.c](../export/main.c) include [app_meta.h](../export/app_meta.h), the sole declaration of the table layout. Never edit generated C.

## Lifecycle

1. Parse startup arguments. An updated process begins updater boot before instance negotiation; ordinary launches do so afterward. A launch that forwards successfully exits without starting a second window.
2. Initialize the backend and selected services, populate `HostAPI`, and prepare the draw stream and frame arena. `app_init` enters the linked app through [guest_adapter.c](../export/guest_adapter.c), without a separate Guest process.
3. Pump events, handle forwarded requests and poll services. When a step is due, reset the frame arena, call `app_step`, sync the window if minimized or present drawn output otherwise, then commit input. Updater boot confirmation follows the first completed step, not necessarily a presentation.
4. On cleanup, close the instance server, shut down the initialized app, updater, MPRIS (non-Windows), media and audio, and release runtime storage and the backend. Readiness flags protect partial startup paths.

## Optional hook checklist

- Search existing service hooks and callers first. Add the typed field once in `app_meta.h`; match platform guards on initialization and use.
- In `FastCApp.cmake`, wire service selection, declarations, enabled designated initializers and disabled `NULL` values. Link the provider only when selected. Keep direct provider references out of the shared runtime.
- In `main.c`, guard calls by hook availability and readiness. Account for headless startup, idle wakeups, minimized polling, failed initialization and cleanup before dependencies disappear.
- For a guest-visible `HostAPI` change, also follow the [host bounds and guest copy checklist](AGENTS.md).
- Verify enabled and disabled exports on native Unix and Win64. Check first-frame startup, idle redraw, minimize/restore and shutdown; check WASM separately if changing shared adapter code.
