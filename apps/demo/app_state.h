/* Pure-data Marshal-migratable state for the tiny Demo plugin */

typedef struct {
    int32  counter;
    int32  step_size;
    float  font_px;
    int32  accent_idx;
    int32  redraw_frames;
} AppState;
