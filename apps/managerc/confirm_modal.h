#ifndef MANAGERC_CONFIRM_MODAL_H
#define MANAGERC_CONFIRM_MODAL_H

/* Confirmation dialog for irreversible actions (Standing Design Invariant:
 * every user action is either undoable via Ctrl+Z/Ctrl+Y or gated by a
 * clear confirmation modal). */

static void confirm_modal_open(AppState *st, int action_id) {
    if (!st) return;
    st->confirm_action = action_id;
    st->modal = MODAL_CONFIRM;
}

static void confirm_modal_draw(App *app, AppState *st, const ProjectAPI *api) {
    if (!st || st->modal != MODAL_CONFIRM) return;
    const UITheme *t = ui_theme();

    const char *title = "Confirm action";
    const char *body = "This action cannot be undone with Ctrl+Z. Continue?";
    const char *confirm_lbl = "Confirm";
    int is_danger = 1;

    if (st->confirm_action == CONFIRM_ACTION_RESET_INI) {
        title = "Reset managerc.ini to defaults?";
        body = "This overwrites ~/.config/managerc/managerc.ini on disk and cannot be undone with Ctrl+Z.";
        confirm_lbl = "Reset file";
        is_danger = 1;
    }

    int sw = Max(320, app->input.screen_w);
    int sh = Max(240, app->input.screen_h);
    int width = Clamp(280, sw - 40, 440);
    int height = 132;

    floating(app, ui_column(app, "confirm_shade"), sw, sh, 0, (DrawColor){0, 3, 9, 174});
    UIWidget *frame = ui_column(app, "confirm_frame");
    floating(app, frame, width, height, 1, t->popup_border);
    frame->flags |= UI_SHADOW;
    frame->radius = 5.0f;
    frame->border = t->popup_border;
    ui_begin(app, frame);

    UIWidget *box = ui_column(app, "confirm_box");
    style(box, 0, 0, 14, t->panel_bg);
    box->radius = 4.0f;
    box->gap = 8;
    ui_begin(app, box);

    UIWidget *tlbl = ui_label(app, "confirm_title", "%s", title);
    tlbl->width = ui_fill();
    tlbl->height = ui_px(22);
    tlbl->padding = 0;
    tlbl->flags |= UI_BOLD | UI_ELLIPSIS;
    tlbl->color = t->text;

    UIWidget *blbl = ui_label(app, "confirm_body", "%s", body);
    blbl->width = ui_fill();
    blbl->height = ui_px(36);
    blbl->padding = 0;
    blbl->flags |= UI_ELLIPSIS;
    blbl->color = t->text_muted;

    UIWidget *brow = ui_row(app, "confirm_btns");
    brow->width = ui_fill();
    brow->height = ui_px(26);
    brow->gap = 8;
    ui_begin(app, brow);

    UIWidget *sp = ui_label(app, "confirm_sp", "");
    sp->width = ui_fill();

    UIWidget *cancel_btn = ui_button(app, "confirm_cancel", "Cancel  Esc");
    int cancelled = btn_secondary(app, cancel_btn, 98, 0);

    UIWidget *ok_btn = ui_button(app, "confirm_ok", "%s", confirm_lbl);
    int confirmed = btn_role(app, ok_btn, is_danger ? UI_ROLE_DANGER : UI_ROLE_PRIMARY, 96, 0);

    ui_end(app);
    ui_end(app);
    ui_end(app);

    if (cancelled || key_went_down(&app->input, KEY_ESCAPE)) {
        st->modal = MODAL_NONE;
        st->confirm_action = CONFIRM_ACTION_NONE;
        return;
    }

    if (confirmed || key_went_down(&app->input, KEY_ENTER)) {
        int act = st->confirm_action;
        st->modal = MODAL_NONE;
        st->confirm_action = CONFIRM_ACTION_NONE;
        if (act == CONFIRM_ACTION_RESET_INI && api && api->request) {
            api->request("opt-reset");
            g_settings_dirty_mask = 0;
            g_opt_ui.hue_slider_init = 0;
        }
    }
}

#endif /* MANAGERC_CONFIRM_MODAL_H */
