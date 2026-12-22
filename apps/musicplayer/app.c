/*
 * FastC Dogfooding Applet: Zero-Latency Music Player
 *
 * Design: Tufte-inspired high data-ink ratio, custom crisp vector icons,
 * arbitrary-size virtualized library & persistent playlist, non-destructive
 * song cropping, content-hash rename resilience, and unified Ctrl+Z/Y undo.
 */

#include "fastc_widgets.h"
#include "oklab.h"
#include "fastc_keymap.h"
#include "app_state.h"
#include "mp_i18n.h"

#include "mp_presentation.h"
#include "mp_context.h"
#include "mp_overlays.h"
#include "mp_waveform.h"
#include "mp_actions.h"
#include "mp_pickers.h"
#include "mp_palette.h"
#include "mp_updater.h"
#include "mp_soundfonts.h"
#include "mp_help.h"
#include "mp_options.h"

void setup(App *app, AppState *st) {
    mp_i18n_bind(app);
    app->custom_undo = 1;
    app->window.title = "Music Player";
    app->window.size = (Vec2){ 1200.0f, 760.0f };
    app->text.size = 14.0f;

    st->initialized = 1;
    st->split_ratio = 0.62f;
    mp_init_default_col_widths(st->col_widths);
    mp_init_default_col_widths(st->last_col_widths);
    st->col_mask = MEDIA_COL_DEFAULT;
    st->last_col_mask = MEDIA_COL_DEFAULT;
    st->col_profile_idx = MP_PROFILE_MINIMAL;
    st->col_profile_preview = MP_PROFILE_MINIMAL;
    st->col_menu_open = 0;
    st->col_menu_scroll_px = 0.0f;
    st->col_menu_scroll_target = 0.0f;
    st->song_menu_open = 0;
    st->song_menu_just_opened = 0;
    st->song_menu_scroll_px = 0.0f;
    st->song_menu_scroll_target = 0.0f;
    st->details_scroll_px = 0.0f;
    st->details_scroll_target = 0.0f;
    st->col_drag_slot = -1;
    st->sort_col = MEDIA_SORT_CREATED;
    st->sort_desc = 1;
    st->date_mode = 0;
    st->last_date_mode = 0;
    st->paint_last_row = -1;
    st->paint_rm_start = -1;
    st->pl_drag_from = -1;
    st->volume = 0.65f;
    st->muted = 0;
    st->loop_mode = MEDIA_LOOP_OFF;
    st->shuffle = 0;
    st->normalize = 0;
    st->autoplay_on_launch = 0;
    st->last_volume = st->volume;
    st->last_muted = st->muted;
    st->last_loop_mode = st->loop_mode;
    st->last_shuffle = st->shuffle;
    st->last_normalize = st->normalize;
    st->last_autoplay_on_launch = st->autoplay_on_launch;
    st->sf_dd_preview = -1;
    st->sf_def_preview = -1;
    st->sf_picker_return_modal = MODAL_NONE;
    st->sf_picker_set_default = 0;
    st->sf_modal_scroll = 0;
    st->last_play_source = MEDIA_SOURCE_NONE;
    st->last_lib_playing_idx = -1;
    st->last_pl_playing_idx = -1;
    st->modal = MODAL_NONE;
    st->font_idx = MP_FONT_DEFAULT;
    st->font_preview_idx = MP_FONT_DEFAULT;
    st->last_font_idx = MP_FONT_DEFAULT;
    st->theme_idx = UI_THEME_SLATE_DARK;
    st->theme_preview = UI_THEME_SLATE_DARK;
    st->theme_last = UI_THEME_SLATE_DARK;
    st->theme_synced = 0;
    st->lang_idx = 0;
    st->lang_preview_idx = 0;
    st->last_lang_idx = 0;
    st->lang_synced = 0;
    s8_copy_z(s8_lit("Music Player"), st->title_buf, sizeof(st->title_buf));

    if (app->host && app->host->media && app->host->media->set_app_name) {
        app->host->media->set_app_name("musicplayer");
    }
}

#include "mp_columns.h"

#include "mp_frame.h"
#include "mp_library.h"
#include "mp_playlist.h"
#include "mp_transport.h"
#include "mp_frame_end.h"

void draw(App *app, AppState *st) {
    mp_i18n_bind(app);
    app->custom_undo = 1;
    MpFrame frame = {0};
    if (!mp_begin_frame(app, st, &frame)) return;
    mp_draw_library(app, st, &frame);
    mp_draw_playlist(app, st, &frame);
    mp_draw_transport(app, st, &frame);
    mp_finish_frame(app, st, &frame);
}
