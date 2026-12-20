/* Minimal context-based guest app.
 * See docs/GUEST_API_PLAN.md. No globals, callbacks, or ABI boilerplate.
 * The host owns UI storage; widget pointers are only used within this frame.
 */
#include "fastc.h"
#include "app_state.h"

void setup(App *app, AppState *state) {
    app->window.title = "Counter";
    app->text.size = 18.0f;
    state->step_size = 1;
}

void draw(App *app, AppState *state) {
    /* Keep the original experiment: counter changes font and button size.
       Unlike FrameOutput.font_px, this setting applies before layout. */
    app->text.size = Max(8.0f, 18.0f + (float)state->counter);
    const int button_width = Max(40, 120 + state->counter);

    UIWidget *main = ui_column(app, "main");
    main->width = ui_fill();
    ui_begin(app, main);

    ui_label(app, "title", "Live-C Platform Demo");
    ui_label(app, "count", "Counter: %d   (step=%d)",
             state->counter, state->step_size);

    UIWidget *actions = ui_row(app, "actions");
    ui_begin(app, actions);

    /* Scoped defaults apply to widgets built here, not the row itself. */
    ui_push_size(app, ui_px((f32)button_width), ui_px(32));

    if (ui_signal(app, ui_button(app, "increment", "+ Increment")).pressed) {
        undo_push(app, &state->counter, sizeof(state->counter));
        state->counter += state->step_size;
    }
    if (ui_signal(app, ui_button(app, "decrement", "- Decrement")).pressed) {
        undo_push(app, &state->counter, sizeof(state->counter));
        state->counter -= state->step_size;
    }
    if (ui_signal(app, ui_button(app, "reset", "Reset")).pressed && state->counter != 0) {
        undo_push(app, &state->counter, sizeof(state->counter));
        state->counter = 0;
    }

    ui_pop_size(app);

    ui_end(app); /* actions */
    ui_end(app); /* main */
}
