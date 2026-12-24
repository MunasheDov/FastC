#ifndef FASTC_HOST_MEDIA_H
#define FASTC_HOST_MEDIA_H

#include "media_view.h"

/* Host-side arbitrary-size media library, playlist, crop store, and real-time audio engine.
 * Shared cleanly between split-mode Host (host/guest.c) and standalone export (export/main.c). */

b32 media_lookup_extra_tag(const char *extra, const char *key, char *out, usize cap);
b32 media_row_has_tags(const MediaRow *r);
f32 media_row_effective_dur(const MediaRow *r);
void media_format_expected_path(const MediaView *v, const MediaRow *row, char *out, usize cap);
i32 media_rank_soundfonts(const MediaView *v, const char *query, i32 sf_vis_idx[MEDIA_SF_MAX]);

int              media_init(int headless);
void             media_shutdown(void);
void             media_set_wake_fn(void (*fn)(void));
void             media_sync_os_theme(void);
const MediaAPI  *media_api(void);
const MediaView *media_view(void);
int              media_shm_ro_fd(void);
int              media_needs_redraw(void);
/* Returns 1 only when minimized-visible metadata (track/playing/paused/nav) changed,
 * ignoring steady 6Hz scrubber position ticks so minimized playback stays at ~0% CPU & flat RAM. */
int              media_needs_minimized_sync(void);

/* Direct Host dispatchers (also invoked by GuestShared command drain in host/guest.c). */
void media_set_app_name(const char *app_name);
void media_set_dir(const char *dir_path);
void media_rescan(void);
void media_set_sort(u32 sort_col, b32 sort_desc);
void media_set_filter(const char *query);
void media_set_lib_window(u32 offset);
void media_set_pl_window(u32 offset);
void media_play_library_row(u32 filtered_idx);
void media_play_playlist_row(u32 pl_idx);
void media_set_paused(b32 paused);
void media_stop(void);
void media_seek(f32 pos_sec);
void media_to_start(void);
void media_to_end(void);
void media_set_loop(u32 loop_mode);
void media_set_shuffle(b32 shuffle);
void media_set_volume(f32 volume, b32 muted);
void media_set_font_px(f32 font_px);
void media_set_theme_id(i32 theme_id);
void media_set_normalize(b32 enabled);
void media_set_autoplay(b32 enabled);
void media_set_show_seek_btns(b32 enabled);
void media_set_lang(const char *code);
void media_set_columns(u32 col_mask, i32 date_mode, const char *custom_col_key);
void media_set_col_width(u32 col_idx, f32 width_px);
void media_undo_begin_group(void);
void media_undo_end_group(void);
void media_playlist_add_lib_row(u32 filtered_idx);
void media_playlist_remove_row(u32 pl_idx);
void media_playlist_move_row(u32 from_idx, u32 to_idx);
void media_playlist_clear(void);
void media_set_crop(f32 crop_start_sec, f32 crop_end_sec, b32 record_undo);
void media_clear_crop(void);
void media_auto_crop(void);
typedef struct {
    i32 seq;
    u32 playlist_count;
    u32 crop_count;
    b32 playback;
    b32 has_track;
    u64 track_hash;
} MediaUndoRow;

typedef struct {
    i32 cursor, count, first, shown;
    MediaUndoRow rows[32];
} MediaUndoListing;

void media_list_undo(MediaUndoListing *out);
void media_sync_undo_cursor(i32 target_cursor);
void media_browse_dir(const char *dir_or_prefix);
void media_browse_files(const char *dir_or_prefix, u32 mode);
void media_soundfont_rescan(void);
void media_soundfont_add(const char *path, b32 apply_to_active, b32 set_as_default);
void media_soundfont_remove(const char *path);
void media_soundfont_set_default(const char *sf_ref);
void media_soundfont_set_track(const char *sf_ref);
void media_remove_external_lib_row(u32 filtered_idx);
void media_open_native_picker(u32 mode, const char *start_dir, b32 apply_to_active, b32 set_as_default);
void media_reveal_path(const char *path);
void media_verify_presence(void);
b32 media_clock_step(u32 frames, b32 reset, u64 *total, b32 *paused, b32 *playing, u64 *position);
void media_poll_presence(int minimized, int focus_gained);
void media_prune_missing(void);
void media_set_playlist_rect(i32 x, i32 y, i32 w, i32 h);
int  media_handle_dropped_paths(const char *const *paths, u32 count,
                                int has_pos, f32 drop_x, f32 drop_y);
int  media_handle_file_args(const char *const *paths, u32 count);
void media_drag_hover_update(const char *const *paths, u32 count,
                             b32 paths_changed, f32 x, f32 y);
void media_drag_hover_clear(void);

#endif /* FASTC_HOST_MEDIA_H */
