/* Pure-data Marshal-migratable state for the ControlPad GUI playground.
 * Flat Dependable-C only (no pointers/macros). Tunables live here so they
 * survive hot reloads and are tweakable via eval / dump_state. */

typedef struct {
    /* Accent palette index into the app-side accent table. */
    i32  accent_idx;

    /* Sliders / values */
    float  vol_master;       /* 0..1 master volume (default 0.6) */
    float  tone_freq;        /* Hz 40..2000 (default 440) */
    float  tone_ms;          /* test tone ms 50..1000 (default 250) */
    float  progress;         /* demo progress bar 0..1 (auto-advances) */
    i32  toggles;          /* bitfield: bit0 sound, bit1 grid, bit2 labels */
    i32  clicks;           /* button press counter */
    i32  frames;           /* frames rendered since init */

    /* Text input buffer (ui_textbox writes here) */
    u8  note[64];
    i32  note_len;

    float  font_px;          /* base font (Ctrl+=/-/0 scales) */
    i32  redraw_frames;

    /* Step sequencer (16 steps, monophonic). seq_on[i]=1 plays seq_note[i]
       (MIDI 0..127, 60=C4) at step i. Playback advances every step_dur
       seconds (60/BPM/4 per 16th). -1 pitch = rest even if on. */
    i32  seq_on[16];
    i32  seq_note[16];     /* MIDI note numbers */
    i32  seq_playing;      /* 1 while transporting */
    i32  seq_step;         /* current playhead 0..15 */
    float  seq_timer;        /* seconds accumulator */
    float  seq_bpm;          /* 40..240 (default 120) */
    i32  seq_selected;     /* click-selected step for pitch editing 0..15 */
    i32  initialized;      /* setup defaults applied; no runtime pointers */
} AppState;
