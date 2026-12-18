/* ControlPad: persistent data plus keyed declarative widgets. */
#include "fastc.h"
#include "app_state.h"

void setup(App *app, AppState *st) {
    app->window.title = "FastC ControlPad";
    app->window.size = (Vec2){960, 760};
    if (!st->initialized) {
        /* Existing migrated state has a font size; retain its controls/riff. */
        if (st->font_px <= 0) {
            st->font_px = 18;
            st->vol_master = 0.6f;
            st->tone_freq = 440;
            st->tone_ms = 250;
            st->toggles = 3;
            st->seq_bpm = 120;
            const i32 notes[16] = {60, 60, 64, 60, 67, 64, 60, 60, 62, 60, 64, 60, 69, 67, 64, 72};
            for (i32 i = 0; i < 16; i++) { st->seq_on[i] = !(i & 1) || i == 15; st->seq_note[i] = notes[i]; }
        }
        st->initialized = 1;
    }
    app->text.size = st->font_px;
}

internal UIWidget *pad_row(App *app, const char *key) {
    UIWidget *w = ui_row(app, key);
    if (w) {
        w->width = ui_fill();
        w->height = ui_px(34);
        w->gap = 6;
    }
    ui_begin(app, w);
    return w;
}

internal void pad_slider(App *app, const char *key, const char *name, f32 *value, f32 lo, f32 hi) {
    pad_row(app, key);
    UIWidget *label = ui_label(app, "label", "%s: %.2f", name, *value);
    if (label) label->width = ui_px(210);
    UIWidget *slider = ui_slider(app, "value", value, lo, hi);
    if (slider) slider->width = ui_fill();
    ui_end(app);
}

static f32 midi_note_hz(i32 note) {
    static const f32 semitone[12] = {
        1.0000000f, 1.0594631f, 1.1224620f, 1.1892071f,
        1.2599210f, 1.3348399f, 1.4142136f, 1.4983071f,
        1.5874011f, 1.6817928f, 1.7817974f, 1.8877486f,
    };
    i32 diff = note - 69;
    i32 oct = diff >= 0 ? diff / 12 : (diff - 11) / 12;
    i32 rem = diff - oct * 12;
    f32 hz = 440.0f * semitone[rem];
    while (oct > 0) {
        hz *= 2.0f;
        oct--;
    }
    while (oct < 0) {
        hz *= 0.5f;
        oct++;
    }
    return hz;
}

void draw(App *app, AppState *st) {
    FrameInput *in = &app->input;
    const DrawColor accents[5] = {{70, 130, 245, 255}, {46, 205, 140, 255}, {240, 170, 60, 255}, {230, 80, 120, 255}, {170, 110, 240, 255}};
    st->frames++;
    f32 font_px = st->font_px;
    if (in->font_inc) font_px = Clamp(12, font_px + 2, 26);
    if (in->font_dec) font_px = Clamp(12, font_px - 2, 26);
    if (in->font_reset) font_px = 18;
    if (font_px != st->font_px) {
        undo_push(app, &st->font_px, sizeof(st->font_px));
        st->font_px = font_px;
    }
    app->text.size = st->font_px;
    st->accent_idx = Clamp(0, st->accent_idx, 4);
    st->seq_selected = Clamp(0, st->seq_selected, 15);
    st->seq_bpm = Clamp(40, st->seq_bpm, 240);
    st->progress += Clamp(0, in->dt, 0.25f) * 0.125f;
    if (st->progress >= 1) st->progress -= 1;
    if (st->seq_playing) {
        f32 duration = 15.0f / st->seq_bpm;
        /* Bound old transport state too (legacy Play set timer to 1e9). */
        st->seq_timer = Clamp(0, st->seq_timer, duration) + Clamp(0, in->dt, 0.25f);
        while (st->seq_timer >= duration) {
            st->seq_timer -= duration;
            st->seq_step = (st->seq_step + 1) & 15;
            i32 note = st->seq_note[st->seq_step];
            if (st->seq_on[st->seq_step] && note >= 0 && (st->toggles & 1) && app->host && app->host->audio_tone) {
                f32 hz = midi_note_hz(note);
                app->host->audio_tone(hz, Max(30, (i32)(duration * 900)), st->vol_master);
            }
        }
    }
    UIWidget *root = ui_column(app, "pad");
    if (root) {
        root->width = ui_fill();
        root->height = ui_fill();
        root->padding = 14;
        root->gap = 8;
    }
    ui_begin(app, root);
    ui_label(app, "title", "CONTROL PAD");
    pad_row(app, "accents");
    for (i32 i = 0; i < 5; i++) {
        char key[3] = {'a', (char)('0'+i), 0};
        UIWidget *swatch = ui_button(app, key, "%s%d", st->accent_idx == i ? "* " : "", i + 1);
        if (swatch) {
            swatch->width = ui_fill();
            swatch->background = accents[i];
        }
        if (ui_signal(app, swatch).pressed) {
            if (st->accent_idx != i) undo_push(app, &st->accent_idx, sizeof(st->accent_idx));
            st->accent_idx = i;
            st->clicks++;
        }
    }
    ui_end(app);
    ui_label(app, "stats", "Frames %d   Clicks %d   Accent %d   Toggles %d", st->frames, st->clicks, st->accent_idx, st->toggles);
    pad_slider(app, "volume", "Volume", &st->vol_master, 0, 1);
    pad_slider(app, "frequency", "Tone Hz", &st->tone_freq, 40, 2000);
    pad_slider(app, "duration", "Tone ms", &st->tone_ms, 50, 1000);
    pad_row(app, "toggles");
    const char *names[3] = {"sound", "grid", "labels"};
    for (i32 i = 0; i < 3; i++) {
        b32 value = (st->toggles >> i) & 1;
        UIWidget *check = ui_checkbox(app, names[i], &value, names[i]);
        if (check) check->width = ui_fill();
        if (ui_signal(app, check).changed) {
            undo_push(app, &st->toggles, sizeof(st->toggles));
            st->toggles = (st->toggles & ~(1 << i)) | (value << i);
            st->clicks++;
        }
    }
    ui_end(app);
    st->note[63] = 0;
    ui_textbox(app, "note", (char *)st->note, sizeof(st->note));
    st->note_len = (i32)cstring8_length((char *)st->note);
    pad_row(app, "actions");
    if (ui_signal(app, ui_button(app, "tone", "Play tone")).pressed) {
        st->clicks++;
        if ((st->toggles & 1) && app->host && app->host->audio_tone) app->host->audio_tone(st->tone_freq, (i32)st->tone_ms, st->vol_master);
    }
    if (ui_signal(app, ui_button(app, "accent", "Accent++")).pressed) {
        undo_push(app, &st->accent_idx, sizeof(st->accent_idx));
        st->accent_idx = (st->accent_idx + 1) % 5;
        st->clicks++;
    }
    if (ui_signal(app, ui_button(app, "reset", "Reset note")).pressed) {
        if (st->note_len) {
            undo_push(app, st->note, sizeof(st->note));
            MemoryZero(st->note, sizeof(st->note));
            st->note_len = 0;
        }
        st->clicks++;
    }
    ui_end(app);
    ui_progress(app, "progress", st->progress);
    ui_label(app, "sequencer", "SEQUENCER - click a step to toggle/select");
    pad_row(app, "steps");
    for (i32 i = 0; i < 16; i++) {
        char key[3] = {'s', (char)('A'+i), 0};
        UIWidget *step = ui_button(app, key, "%s%d", st->seq_selected == i ? "*" : "", i + 1);
        if (step) {
            step->width = ui_fill();
            step->background = st->seq_playing && st->seq_step == i ? draw_color(235, 242, 255, 255) : st->seq_on[i] ? accents[st->accent_idx] : draw_color(38, 44, 60, 255);
        }
        if (ui_signal(app, step).pressed) {
            undo_push(app, &st->seq_on[i], sizeof(st->seq_on[i]));
            undo_push(app, &st->seq_selected, sizeof(st->seq_selected));
            st->seq_on[i] = !st->seq_on[i];
            st->seq_selected = i;
            st->clicks++;
        }
    }
    ui_end(app);
    pad_slider(app, "bpm", "BPM", &st->seq_bpm, 40, 240);
    pad_row(app, "transport");
    if (ui_signal(app, ui_button(app, "play", "%s", st->seq_playing ? "Stop" : "Play")).pressed) {
        st->seq_playing = !st->seq_playing;
        if (st->seq_playing) {
            st->seq_step = 15;
            st->seq_timer = 15.0f / st->seq_bpm;
        }
        st->clicks++;
    }
    i32 *pitch = &st->seq_note[st->seq_selected];
    if (ui_signal(app, ui_button(app, "minus", "Pitch -")).pressed) {
        if (*pitch > 0) {
            undo_push(app, pitch, sizeof(*pitch));
            (*pitch)--;
        }
        st->clicks++;
    }
    ui_label(app, "pitch", "%d", *pitch);
    if (ui_signal(app, ui_button(app, "plus", "Pitch +")).pressed) {
        if (*pitch < 127) {
            undo_push(app, pitch, sizeof(*pitch));
            (*pitch)++;
        }
        st->clicks++;
    }
    ui_end(app);
    ui_end(app);
}
