/* User-owned persistent data; Marshal schema/ABI adapters are host-generated.
 * Window settings, font configuration, and UI runtime live in the host context.
 */
typedef struct {
    int32 counter;
    int32 step_size;
} AppState;
