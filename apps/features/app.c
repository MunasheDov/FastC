/* Feature tour: persistent data, settings, layout, widgets, input and audio.
 * Discover tooling with `usage`, `usage dump`, `usage input`, `usage eval`.
 * Widgets are frame-scoped. Only AppState is Marshal-migrated on reload.
 */
#include "fastc.h"
#include "app_state.h"

void setup(App *app, AppState *state) {
    app->window.title = "FastC feature tour";
    app->window.size = (Vec2){800, 600};
    app->text.size = 18;
    state->gain = 0.5f;
    state->enabled = 1;
}

static void preview(App *app, DrawRect bounds, void *data) {
    AppState *state = data;
    float width = ((float)bounds.w - 16) * 0.5f;
    /* Gain morphs the corners and the thickness of the matching outline. */
    for (int i = 0; i < 2; ++i) {
        AppRect *r = app_rect(app, (float)bounds.x + (width+16)*(float)i, (float)bounds.y, width, (float)bounds.h, (DrawColor){49, 205, 205, 255});
        if (!r) break;
        r->colors[1] = (DrawColor){104, 99, 255, 255};
        r->colors[2] = (DrawColor){246, 93, 151, 255};
        r->colors[3] = (DrawColor){255, 185, 88, 255};
        r->radii[0] = r->radii[2] = 8 + 44*state->gain;
        r->radii[1] = r->radii[3] = 8;
        if (i) r->border = 2 + 10*state->gain;
    }
}

void draw(App *app, AppState *state) {
    UIWidget *root = ui_column(app, "root");
    root->width = ui_fill();
    root->padding = 12;
    ui_begin(app, root);
    ui_label(app, "title", "FastC feature tour");
    ui_label(app, "input", "Pointer %.0f, %.0f | dt %.3f",
             app->input.mouse_x, app->input.mouse_y, app->input.dt);
    UIWidget *row = ui_row(app, "actions");
    ui_begin(app, row);
    ui_push_size(app, ui_px(160), ui_px(32));
    if (ui_signal(app, ui_button(app, "count", "Clicks: %d", state->clicks)).pressed) {
        undo_push(app, &state->clicks, sizeof(state->clicks));
        state->clicks++;
    }
    if (ui_signal(app, ui_button(app, "tone", "Play tone")).pressed && state->enabled)
        app->host->audio_tone(440, 120, state->gain);
    ui_pop_size(app);
    ui_end(app);
    ui_checkbox(app, "enabled", &state->enabled, "Enable audio");
    UIWidget *gain = ui_slider(app, "gain", &state->gain, 0, 1);
    gain->width = ui_percent(0.75f);
    ui_textbox(app, "note", state->note, sizeof(state->note));
    ui_progress(app, "level", state->gain);
    ui_label(app, "help", "Inspect: dump state / dump settings / dump layout text");
    UIWidget *panel = ui_row(app, "preview");
    panel->width = ui_percent(0.75f);
    panel->height = ui_px(112);
    panel->custom_draw = preview;
    panel->draw_data = state;
    ui_end(app);
}
