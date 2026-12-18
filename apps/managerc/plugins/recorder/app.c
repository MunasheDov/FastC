#include "fastc.h"
#include "app_state.h"

/* Moldable Video Recorder auxiliary pane plugin.
 * Controls FastC's Host asynchronous WebM framebuffer recorder via HostAPI->recorder.
 */

static const char *const REC_FPS_LABELS[2] = { "30 fps", "60 fps" };
static const int REC_FPS_VALUES[2] = { 30, 60 };

static const char *const REC_PATH_LABELS[4] = {
    "demos/fastc_clip.webm",
    "demos/treemap_git_demo.webm",
    "demos/decisions_demo.webm",
    "demos/clip_01.webm",
};

static void rec_style(UIWidget *w, int width, int height, int pad, mu_Color bg) {
    w->width = width ? ui_px((float)width) : ui_fill();
    w->height = height ? ui_px((float)height) : ui_fill();
    w->gap = 0;
    w->padding = (float)pad;
    w->flags |= UI_DRAW_BACKGROUND;
    w->background = bg;
    w->color = (mu_Color){230, 235, 242, 255};
}

static void rec_format_bytes(u64 bytes, char out[32]) {
    StrBuf sb = sb_from_buf(out, 32);
    if (bytes >= 1024ULL * 1024ULL) {
        u64 mb10 = (bytes * 10ULL) / (1024ULL * 1024ULL);
        sb_u64(&sb, mb10 / 10ULL);
        sb_char(&sb, '.');
        sb_u64(&sb, mb10 % 10ULL);
        sb_cstr(&sb, " MB");
    } else if (bytes >= 1024ULL) {
        u64 kb10 = (bytes * 10ULL) / 1024ULL;
        sb_u64(&sb, kb10 / 10ULL);
        sb_char(&sb, '.');
        sb_u64(&sb, kb10 % 10ULL);
        sb_cstr(&sb, " KB");
    } else {
        sb_u64(&sb, bytes);
        sb_cstr(&sb, " B");
    }
}

void plugin_setup(AppState *state, const HostAPI *host) {
    (void)host;
    if (!state) return;
    state->fps_choice = 0;
    state->path_choice = 0;
    state->preview_fps = 0;
    state->preview_path = 0;
}

void plugin_draw_pane(AppState *state, App *app, i32 x, i32 y, i32 w, i32 h, i32 hovered, i32 locked) {
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    (void)hovered;
    if (!state || !app) return;

    const RecorderAPI *rec = (app->host && app->host->recorder) ? app->host->recorder : NULL;
    const RecorderStatus *rs = (rec && rec->status) ? rec->status : NULL;
    int is_rec = (rs && rs->active);

    mu_Color panel_bg = (mu_Color){22, 26, 33, 255};
    mu_Color well_bg  = (mu_Color){14, 17, 22, 255};
    mu_Color edge_bg  = (mu_Color){46, 54, 68, 255};
    mu_Color rec_bg   = (mu_Color){132, 46, 54, 255};
    mu_Color muted_fg = (mu_Color){148, 160, 178, 255};
    mu_Color dim_fg   = (mu_Color){98, 109, 126, 255};
    mu_Color light_fg = (mu_Color){230, 235, 242, 255};

    UIWidget *root = ui_column(app, "rec_root");
    rec_style(root, 0, 0, 12, panel_bg);
    root->gap = 10;
    ui_begin(app, root);

    /* 1. Action row: Record / Stop + FPS selector. */
    UIWidget *controls = ui_row(app, "rec_ctrl");
    rec_style(controls, 0, 28, 0, panel_bg);
    controls->flags &= ~(u32)UI_DRAW_BACKGROUND;
    controls->gap = 8;
    ui_begin(app, controls);

    UIWidget *toggle_btn = ui_button(app, "rec_toggle",
                                     is_rec ? "\xe2\x96\xa0  Stop Recording" : "\xe2\x97\x8f  Start Recording");
    rec_style(toggle_btn, 148, 26, 8, is_rec ? rec_bg : (mu_Color){44, 96, 166, 255});
    toggle_btn->flags |= UI_RAISED | UI_BOLD;
    toggle_btn->border = is_rec ? (mu_Color){218, 114, 124, 255} : (mu_Color){94, 152, 224, 255};
    toggle_btn->tooltip = is_rec ? "Stop recording and finalize WebM file"
                                 : "Start recording the live OpenGL window to WebM";
    if (locked || !rec) toggle_btn->flags |= UI_DISABLED;

    i32 live_fps = Clamp(0, state->fps_choice, 1);
    UIWidget *fps_dd = ui_dropdown(app, "rec_fps", &state->fps_choice, &live_fps, REC_FPS_LABELS, 2);
    rec_style(fps_dd, 84, 26, 6, edge_bg);
    fps_dd->tooltip = "Target WebM frame rate";
    if (locked || is_rec) fps_dd->flags |= UI_DISABLED;
    state->preview_fps = Clamp(0, live_fps, 1);

    ui_end(app);

    /* 2. Output file path preset row. */
    UIWidget *path_row = ui_row(app, "rec_path_row");
    rec_style(path_row, 0, 26, 0, panel_bg);
    path_row->flags &= ~(u32)UI_DRAW_BACKGROUND;
    path_row->gap = 8;
    ui_begin(app, path_row);

    UIWidget *plbl = ui_label(app, "rec_plbl", "Output");
    plbl->width = ui_px(52);
    plbl->height = ui_px(24);
    plbl->padding = 4;
    plbl->color = muted_fg;

    i32 live_path = Clamp(0, state->path_choice, 3);
    UIWidget *path_dd = ui_dropdown(app, "rec_path", &state->path_choice, &live_path, REC_PATH_LABELS, 4);
    rec_style(path_dd, 0, 24, 6, edge_bg);
    path_dd->tooltip = "Output WebM path (relative to workspace)";
    if (locked || is_rec) path_dd->flags |= UI_DISABLED;
    state->preview_path = Clamp(0, live_path, 3);

    ui_end(app);

    if (!locked && rec && ui_clicked(app, toggle_btn)) {
        if (is_rec) {
            if (rec->stop) rec->stop();
        } else {
            int chosen_fps = REC_FPS_VALUES[Clamp(0, state->fps_choice, 1)];
            const char *chosen_path = REC_PATH_LABELS[Clamp(0, state->path_choice, 3)];
            if (rec->start) rec->start(chosen_path, chosen_fps);
        }
    }

    /* 3. Quantitative telemetry well (Tufte tabular readout). */
    UIWidget *well = ui_column(app, "rec_well");
    rec_style(well, 0, rs && rs->last_error[0] ? 168 : 144, 10, well_bg);
    well->border = (mu_Color){40, 48, 60, 255};
    well->gap = 4;
    ui_begin(app, well);

    if (!rs) {
        UIWidget *unavail = ui_label(app, "rec_na", "Recorder service unavailable in this Host");
        unavail->width = ui_fill();
        unavail->height = ui_px(20);
        unavail->flags |= UI_ELLIPSIS;
        unavail->color = muted_fg;
    } else {
        unsigned ms = rs->elapsed_ms;
        unsigned secs = ms / 1000u;
        unsigned mins = secs / 60u;
        unsigned rem_s = secs % 60u;
        unsigned tenths = (ms % 1000u) / 100u;

        UIWidget *st_line = ui_label(app, "rec_st",
                                     is_rec ? "\xe2\x97\x8f  RECORDING   %02u:%02u.%u"
                                            : "Status: Idle  \xc2\xb7  last clip %02u:%02u.%u",
                                     mins, rem_s, tenths);
        st_line->width = ui_fill();
        st_line->height = ui_px(22);
        st_line->flags |= UI_BOLD | UI_ELLIPSIS;
        st_line->color = is_rec ? (mu_Color){248, 142, 146, 255} : light_fg;

        char size_str[32];
        rec_format_bytes(rs->bytes_written, size_str);
        UIWidget *fr_line = ui_label(app, "rec_fr",
                                     "Frames:  %u captured \xc2\xb7 %u dropped \xc2\xb7 %s",
                                     rs->frames_captured, rs->frames_dropped, size_str);
        fr_line->width = ui_fill();
        fr_line->height = ui_px(20);
        fr_line->flags |= UI_MONO | UI_ELLIPSIS;
        fr_line->color = muted_fg;

        UIWidget *dim_line = ui_label(app, "rec_dim",
                                      "Format:  %dx%d @ %d fps",
                                      rs->width, rs->height, rs->fps);
        dim_line->width = ui_fill();
        dim_line->height = ui_px(20);
        dim_line->flags |= UI_MONO | UI_ELLIPSIS;
        dim_line->color = muted_fg;

        UIWidget *enc_line = ui_label(app, "rec_enc",
                                      "Encoder: %s",
                                      rs->encoder[0] ? rs->encoder : "auto (ffmpeg / gst-vp9)");
        enc_line->width = ui_fill();
        enc_line->height = ui_px(20);
        enc_line->flags |= UI_MONO | UI_ELLIPSIS;
        enc_line->color = muted_fg;

        UIWidget *out_line = ui_label(app, "rec_out",
                                      "File:    %s",
                                      rs->output_path[0] ? rs->output_path : REC_PATH_LABELS[state->preview_path]);
        out_line->width = ui_fill();
        out_line->height = ui_px(20);
        out_line->flags |= UI_MONO | UI_ELLIPSIS;
        out_line->color = dim_fg;

        if (rs->last_error[0]) {
            UIWidget *err_line = ui_label(app, "rec_err", "Error: %s", rs->last_error);
            err_line->width = ui_fill();
            err_line->height = ui_px(20);
            err_line->color = (mu_Color){246, 152, 148, 255};
            err_line->flags |= UI_ELLIPSIS;
        }
    }
    ui_end(app);

    /* 4. Concise workflow hints. */
    UIWidget *hint1 = ui_label(app, "rec_h1",
                               "Tip: Ctrl+Shift+D runs the edit/commit showcase while recording.");
    hint1->width = ui_fill();
    hint1->height = ui_px(20);
    hint1->flags |= UI_ELLIPSIS;
    hint1->color = dim_fg;

    UIWidget *hint2 = ui_label(app, "rec_h2",
                               "CLI: fastc ctl \"record start demos/clip.webm 30\" / \"record stop\"");
    hint2->width = ui_fill();
    hint2->height = ui_px(20);
    hint2->flags |= UI_MONO | UI_ELLIPSIS;
    hint2->color = dim_fg;

    ui_end(app);
}
