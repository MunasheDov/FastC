#include "media_internal.h"
#include "fastc.h"

/* Keep g_media in .bss (zero-initialized on disk; saves ~122 KiB from .data in standalone builds). */
MediaRuntime g_media;

void media_bump_view_rev_ex(b32 allow_wake_minimized) {
    if (!g_media.view) return;
    u32 r = __atomic_load_n(&g_media.view->revision, __ATOMIC_RELAXED) + 1u;
    if (r == 0u) r = 1u;
    __atomic_store_n(&g_media.view->revision, r, __ATOMIC_RELEASE);
    void (*wake)(void) = __atomic_load_n(&g_media.wake_fn, __ATOMIC_ACQUIRE);
    if (wake && (allow_wake_minimized || !__atomic_load_n(&g_media.ui_minimized, __ATOMIC_RELAXED))) {
        wake();
    }
}

void media_bump_view_rev(void) {
    media_bump_view_rev_ex(1);
}

i32 media_default_theme_id(void) {
    return os_prefers_light_theme() ? (i32)UI_THEME_PAPER_LIGHT : (i32)UI_THEME_SLATE_DARK;
}

void media_set_wake_fn(void (*fn)(void)) {
    __atomic_store_n(&g_media.wake_fn, fn, __ATOMIC_RELEASE);
}

void media_sync_os_theme(void) {
    if (!g_media.initialized || !g_media.mu) return;
    i32 want = media_default_theme_id();
    b32 changed = 0;
    os_mutex_lock(g_media.mu);
    if (!g_media.theme_explicit && g_media.theme_id != want) {
        g_media.theme_id = want;
        if (g_media.view) g_media.view->theme_id = want;
        changed = 1;
    }
    os_mutex_unlock(g_media.mu);
    if (changed) media_bump_view_rev();
}

void media_set_toast_locked(u32 kind, const char *text, const char *badge,
                            b32 has_pos, f32 drop_x, f32 drop_y) {
    MediaView *v = g_media.view;
    if (!v || !text || !text[0]) return;
    v->toast_kind = kind;
    v->toast_drop_x = has_pos ? drop_x : -1.0f;
    v->toast_drop_y = has_pos ? drop_y : -1.0f;
    s8_copy_z(s8_from_cstr(text), v->toast_text, sizeof(v->toast_text));
    s8_copy_z(s8_from_cstr(badge ? badge : ""), v->toast_badge, sizeof(v->toast_badge));
    v->toast_seq++;
    if (v->toast_seq == 0u) v->toast_seq = 1u;
}

/* ---- Populate Windowed Viewport into Shared MediaView (O(visible rows)) ---- */
void media_publish_view_locked(void) {
    MediaView *v = g_media.view;
    if (!v) return;
    v->total_tracks = g_media.track_count;
    v->filtered_tracks = g_media.filtered_count;
    v->library_total_sec = g_media.library_total_sec;
    v->sort_col = g_media.sort_col;
    v->sort_desc = g_media.sort_desc;
    s8_copy_z(s8_from_cstr(g_media.filter_query), v->filter_query, sizeof(v->filter_query));

    u32 lib_missing = 0;
    u32 any_ext = 0;
    for (u32 i = 0; i < g_media.track_count; ++i) {
        if (g_media.tracks[i].missing) lib_missing++;
        if (g_media.tracks[i].is_external) any_ext = 1u;
    }
    v->missing_tracks = lib_missing;
    v->has_external_tracks = any_ext;

    /* Compute total playlist effective (cropped) runtime & missing count.
     * Before the first library scan completes (scan_revision == 0), unbound
     * playlist entries are still loading and must not flash as missing. */
    b32 initial_scan_pending = (v->scan_revision == 0u) ? 1 : 0;
    f64 pl_total = 0.0;
    u32 pl_missing = 0;
    for (u32 i = 0; i < g_media.playlist_count; ++i) {
        i32 tid = g_media.playlist[i].track_id;
        if (tid >= 0 && (u32)tid < g_media.track_count && !g_media.tracks[tid].missing) {
            pl_total += (f64)media_effective_track_duration_locked((u32)tid, NULL, NULL, NULL, NULL);
        } else if (!initial_scan_pending) {
            pl_missing++;
        }
    }
    v->playlist_count = g_media.playlist_count;
    v->playlist_missing = pl_missing;
    v->playlist_total_sec = pl_total;
    v->playlist_playing_idx = g_media.playlist_playing_idx;
    v->lib_playing_idx = media_active_library_filtered_idx_locked();
    v->crop_count = g_media.crop_count;
    v->play_source = g_media.play_source;
    v->loop_mode = g_media.loop_mode;
    v->shuffle = g_media.shuffle;
    v->volume = g_media.volume;
    v->font_px = g_media.font_px > 0.0f ? g_media.font_px : 14.0f;
    v->theme_id = g_media.theme_id;
    s8_copy_z(s8_from_cstr(g_media.lang_code[0] ? g_media.lang_code : "en"), v->lang_code, sizeof(v->lang_code));
    v->normalize = g_media.normalize;
    v->autoplay_on_launch = g_media.autoplay_on_launch;
    v->show_seek_btns = g_media.show_seek_btns;
    v->muted = g_media.muted;
    v->col_mask = g_media.col_mask & MEDIA_COL_ALL_BITS;
    v->col_date_mode = g_media.col_date_mode ? 1 : 0;
    s8_copy_z(s8_from_cstr(g_media.custom_col_key), v->custom_col_key, sizeof(v->custom_col_key));
    for (u32 i = 0u; i < MEDIA_COL_COUNT; ++i) v->col_widths[i] = g_media.col_widths[i];
    v->custom_tag_key_count = g_media.custom_tag_key_count;
    for (u32 i = 0u; i < MEDIA_CUSTOM_KEYS_CAP; ++i) {
        s8_copy_z(s8_from_cstr(g_media.custom_tag_keys[i]), v->custom_tag_keys[i], sizeof(v->custom_tag_keys[i]));
    }
    v->undo_cursor = (g_media.undo_cursor >= 0 && g_media.undo_cursor < g_media.undo_count)
        ? g_media.undo_snaps[g_media.undo_cursor].seq_id : 0;
    v->undo_max = g_media.undo_count > 0 ? g_media.undo_snaps[g_media.undo_count - 1].seq_id : 0;

    /* Clamp and populate library viewport rows. */
    u32 lib_off = g_media.lib_offset;
    if (lib_off > g_media.filtered_count) lib_off = g_media.filtered_count;
    u32 lib_n = Min((u32)MEDIA_WINDOW_ROWS, g_media.filtered_count - lib_off);
    v->lib_offset = lib_off;
    v->lib_count = lib_n;
    for (u32 i = 0; i < lib_n; ++i) {
        u32 tid = g_media.filtered[lib_off + i];
        const TrackItem *t = &g_media.tracks[tid];
        MediaRow *r = &v->lib_rows[i];
        MemoryZero(r, sizeof(*r));
        r->track_id = tid;
        r->playlist_pos = 0;
        s8_copy_z(s8_from_cstr(t->name), r->name, sizeof(r->name));
        s8_copy_z(s8_from_cstr(t->relpath), r->relpath, sizeof(r->relpath));
        r->duration_sec = t->duration_sec;
        r->created_sec = t->created_sec;
        r->modified_sec = t->modified_sec;
        r->file_size = t->file_size;
        r->content_hash = t->content_hash;
        r->format = t->format;
        r->sample_rate = t->sample_rate;
        media_effective_track_duration_locked(tid, &r->crop_start_sec, &r->crop_end_sec, &r->has_crop, NULL);
        r->in_playlist = t->in_playlist;
        r->is_playing = (g_media.play_source == MEDIA_SOURCE_LIBRARY &&
                         g_media.active_track_id == (i32)tid) ? 1u : 0u;
        r->missing = t->missing;
        r->year = t->year;
        r->is_external = t->is_external;
        if (t->artist)     s8_copy_z(s8_from_cstr(t->artist),     r->artist,     sizeof(r->artist));
        if (t->album)      s8_copy_z(s8_from_cstr(t->album),      r->album,      sizeof(r->album));
        if (t->title)      s8_copy_z(s8_from_cstr(t->title),      r->title,      sizeof(r->title));
        if (t->genre)      s8_copy_z(s8_from_cstr(t->genre),      r->genre,      sizeof(r->genre));
        if (t->extra_tags) s8_copy_z(s8_from_cstr(t->extra_tags), r->extra_tags, sizeof(r->extra_tags));
    }

    /* Clamp and populate playlist viewport rows. */
    u32 pl_off = g_media.pl_offset;
    if (pl_off > g_media.playlist_count) pl_off = g_media.playlist_count;
    u32 pl_n = Min((u32)MEDIA_WINDOW_ROWS, g_media.playlist_count - pl_off);
    v->pl_offset = pl_off;
    v->pl_count = pl_n;
    for (u32 i = 0; i < pl_n; ++i) {
        u32 pidx = pl_off + i;
        const PlaylistEntry *pe = &g_media.playlist[pidx];
        MediaRow *r = &v->pl_rows[i];
        MemoryZero(r, sizeof(*r));
        r->playlist_pos = pidx;
        r->content_hash = pe->content_hash;
        s8_copy_z(s8_from_cstr(pe->relpath ? pe->relpath : ""), r->relpath, sizeof(r->relpath));
        if (pe->track_id >= 0 && (u32)pe->track_id < g_media.track_count) {
            const TrackItem *t = &g_media.tracks[pe->track_id];
            r->track_id = (u32)pe->track_id;
            s8_copy_z(s8_from_cstr(t->name), r->name, sizeof(r->name));
            r->duration_sec = t->duration_sec;
            r->created_sec = t->created_sec;
            r->modified_sec = t->modified_sec;
            r->file_size = t->file_size;
            r->format = t->format;
            r->sample_rate = t->sample_rate;
            r->missing = t->missing;
            r->year = t->year;
            r->is_external = t->is_external;
            if (t->artist)     s8_copy_z(s8_from_cstr(t->artist),     r->artist,     sizeof(r->artist));
            if (t->album)      s8_copy_z(s8_from_cstr(t->album),      r->album,      sizeof(r->album));
            if (t->title)      s8_copy_z(s8_from_cstr(t->title),      r->title,      sizeof(r->title));
            if (t->genre)      s8_copy_z(s8_from_cstr(t->genre),      r->genre,      sizeof(r->genre));
            if (t->extra_tags) s8_copy_z(s8_from_cstr(t->extra_tags), r->extra_tags, sizeof(r->extra_tags));
            media_effective_track_duration_locked((u32)pe->track_id, &r->crop_start_sec, &r->crop_end_sec, &r->has_crop, NULL);
        } else {
            r->track_id = 0xFFFFFFFFu;
            r->missing = initial_scan_pending ? 0u : 1u;
            const char *bn = (pe->relpath && pe->relpath[0]) ? media_basename(pe->relpath) : "(missing)";
            s8_copy_z(s8_from_cstr(bn[0] ? bn : "(missing)"), r->name, sizeof(r->name));
        }
        r->in_playlist = 1;
        r->is_playing = (g_media.play_source == MEDIA_SOURCE_PLAYLIST &&
                         g_media.playlist_playing_idx == (i32)pidx) ? 1u : 0u;
    }
    media_sf_publish_view_locked();
    media_bump_view_rev();
}

/* ---- Public Host MediaAPI Dispatchers ---- */
void media_set_app_name(const char *app_name) {
    if (!g_media.initialized || !app_name || !app_name[0]) return;
    char saved_dir[MEDIA_PATH_MAX] = "";
    os_mutex_lock(g_media.mu);
    int changed = !cstr_eq(g_media.app_name, app_name);
    s8_copy_z(s8_from_cstr(app_name), g_media.app_name, sizeof(g_media.app_name));
    int need_load = changed || !g_media.state_loaded;
    if (need_load) {
        media_load_persisted_state_locked(saved_dir, sizeof(saved_dir));
        media_rebind_playlist_ids_locked();
        media_rebuild_filtered_sorted_locked();
        media_init_undo_baseline_locked();
        media_publish_view_locked();
    }
    os_mutex_unlock(g_media.mu);
    if (need_load) {
        char env_dir[MEDIA_PATH_MAX] = "";
        char def_dir[MEDIA_PATH_MAX] = "";
        b32 started_dir = 0;
        if (os_env_get("MUSICPLAYER_DIR", env_dir, sizeof(env_dir)) && env_dir[0]) {
            if (saved_dir[0] && !media_path_eq(saved_dir, env_dir)) {
                os_mutex_lock(g_media.mu);
                media_free_ext_paths_locked();
                g_media.restore_play_pending = 0;
                os_mutex_unlock(g_media.mu);
            }
            media_set_dir(env_dir);
            started_dir = 1;
        } else if (saved_dir[0]) {
            media_set_dir(saved_dir);
            started_dir = 1;
        } else if (os_music_dir(def_dir, sizeof(def_dir)) && def_dir[0]) {
            media_set_dir(def_dir);
            started_dir = 1;
        }
        if (!started_dir) {
            os_mutex_lock(g_media.mu);
            if (g_media.view && g_media.view->scan_revision == 0u) g_media.view->scan_revision = 1u;
            b32 sf_healed = 0;
            media_sf_discover_and_heal_locked(&sf_healed);
            media_publish_view_locked();
            os_mutex_unlock(g_media.mu);
        }
    }
}

void media_set_playlist_rect(i32 x, i32 y, i32 w, i32 h) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_media.pl_rect_x = x;
    g_media.pl_rect_y = y;
    g_media.pl_rect_w = w;
    g_media.pl_rect_h = h;
    os_mutex_unlock(g_media.mu);
}

void media_set_sort(u32 sort_col, b32 sort_desc) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_media.sort_col = Min(sort_col, (u32)MEDIA_SORT_TAG_NAME);
    g_media.sort_desc = sort_desc ? 1 : 0;
    media_rebuild_filtered_sorted_locked();
    if (g_media.shuffle && g_media.play_source == MEDIA_SOURCE_LIBRARY) {
        media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, media_active_library_filtered_idx_locked(), 1);
    }
    media_persist_state_locked();
    media_publish_view_locked();
    os_mutex_unlock(g_media.mu);
}

void media_set_filter(const char *query) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    s8_copy_z(s8_from_cstr(query ? query : ""), g_media.filter_query, sizeof(g_media.filter_query));
    g_media.lib_offset = 0;
    media_rebuild_filtered_sorted_locked();
    if (g_media.shuffle && g_media.play_source == MEDIA_SOURCE_LIBRARY) {
        media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, media_active_library_filtered_idx_locked(), 1);
    }
    media_publish_view_locked();
    os_mutex_unlock(g_media.mu);
}

void media_set_lib_window(u32 offset) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (g_media.lib_offset != offset) {
        g_media.lib_offset = offset;
        media_publish_view_locked();
    }
    os_mutex_unlock(g_media.mu);
}

void media_set_pl_window(u32 offset) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (g_media.pl_offset != offset) {
        g_media.pl_offset = offset;
        media_publish_view_locked();
    }
    os_mutex_unlock(g_media.mu);
}

void media_set_font_px(f32 font_px) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_media.font_px = Clamp(10.0f, font_px, 28.0f);
    if (g_media.view) g_media.view->font_px = g_media.font_px;
    media_persist_state_locked();
    os_mutex_unlock(g_media.mu);
    media_bump_view_rev();
}

void media_set_theme_id(i32 theme_id) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_media.theme_id = Clamp(0, theme_id, 64);
    g_media.theme_explicit = 1;
    if (g_media.view) g_media.view->theme_id = g_media.theme_id;
    media_persist_state_locked();
    os_mutex_unlock(g_media.mu);
    media_bump_view_rev();
}

void media_set_lang(const char *code) {
    if (!g_media.initialized) return;
    char clean[16];
    media_sanitize_lang(code, clean);
    os_mutex_lock(g_media.mu);
    if (!g_media.lang_explicit || !cstr_eq(g_media.lang_code, clean)) {
        s8_copy_z(s8_from_cstr(clean), g_media.lang_code, sizeof(g_media.lang_code));
        g_media.lang_explicit = 1;
        if (g_media.view) {
            s8_copy_z(s8_from_cstr(g_media.lang_code), g_media.view->lang_code, sizeof(g_media.view->lang_code));
        }
        media_persist_state_locked();
        os_mutex_unlock(g_media.mu);
        media_bump_view_rev();
        return;
    }
    os_mutex_unlock(g_media.mu);
}

void media_set_normalize(b32 enabled) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_media.normalize = enabled ? 1 : 0;
    if (g_media.view) g_media.view->normalize = g_media.normalize;
    if (g_media.normalize && g_media.active_track_id >= 0 &&
        (u32)g_media.active_track_id < g_media.track_count) {
        g_media.active_norm_gain = media_compute_norm_gain(g_media.tracks[g_media.active_track_id].wave);
    } else {
        g_media.active_norm_gain = 1.0f;
    }
    g_media.cmd_mask |= MEDIA_CMD_BIT_VOLUME;
    media_persist_state_locked();
    os_cond_signal(g_media.cv);
    os_mutex_unlock(g_media.mu);
    media_bump_view_rev();
}

void media_set_autoplay(b32 enabled) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_media.autoplay_on_launch = enabled ? 1 : 0;
    if (g_media.view) g_media.view->autoplay_on_launch = g_media.autoplay_on_launch;
    media_persist_state_locked();
    os_mutex_unlock(g_media.mu);
    media_bump_view_rev();
}

void media_set_show_seek_btns(b32 enabled) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_media.show_seek_btns = enabled ? 1 : 0;
    if (g_media.view) g_media.view->show_seek_btns = g_media.show_seek_btns;
    media_persist_state_locked();
    os_mutex_unlock(g_media.mu);
    media_bump_view_rev();
}

void media_set_columns(u32 col_mask, i32 date_mode, const char *custom_col_key) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    u32 next_mask = col_mask & MEDIA_COL_ALL_BITS;
    i32 next_dm = date_mode ? 1 : 0;
    char next_key[MEDIA_CUSTOM_KEY_MAX];
    s8_copy_z(s8_from_cstr(custom_col_key ? custom_col_key : ""), next_key, sizeof(next_key));
    b32 key_changed = !cstr_eq(g_media.custom_col_key, next_key);
    g_media.col_mask = next_mask;
    g_media.col_date_mode = next_dm;
    s8_copy_z(s8_from_cstr(next_key), g_media.custom_col_key, sizeof(g_media.custom_col_key));
    if (key_changed && g_media.sort_col == MEDIA_SORT_CUSTOM) {
        media_rebuild_filtered_sorted_locked();
    }
    media_persist_state_locked();
    media_publish_view_locked();
    os_mutex_unlock(g_media.mu);
}

void media_set_col_width(u32 col_idx, f32 width_px) {
    if (!g_media.initialized || col_idx >= MEDIA_COL_COUNT) return;
    f32 clamped = Clamp(40.0f, width_px, 420.0f);
    os_mutex_lock(g_media.mu);
    g_media.col_widths[col_idx] = clamped;
    if (g_media.view) g_media.view->col_widths[col_idx] = clamped;
    media_persist_state_locked();
    os_mutex_unlock(g_media.mu);
    media_bump_view_rev();
}

static void media_undo_begin_group_ex(b32 stamp_live) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (g_media.undo_group_depth == 0) {
        if (stamp_live) media_stamp_live_playback_on_current_snap_locked();
        g_media.undo_group_dirty = 0;
        g_media.undo_group_snap_kind = MEDIA_SNAP_STRUCTURAL;
        g_media.group_removed_playing_idx = -1;
        g_media.group_removed_was_paused = 0;
    }
    g_media.undo_group_depth++;
    os_mutex_unlock(g_media.mu);
}

void media_undo_begin_group(void) {
    media_undo_begin_group_ex(1);
}

void media_undo_begin_group_quiet(void) {
    media_undo_begin_group_ex(0);
}

void media_undo_end_group(void) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (g_media.undo_group_depth > 0) {
        g_media.undo_group_depth--;
        if (g_media.undo_group_depth == 0) {
            if (g_media.group_removed_playing_idx >= 0) {
                u8 sk = media_resolve_removed_playing_locked(g_media.group_removed_playing_idx,
                                                       g_media.group_removed_was_paused);
                if (sk == MEDIA_SNAP_PLAYBACK) g_media.undo_group_snap_kind = MEDIA_SNAP_PLAYBACK;
                g_media.group_removed_playing_idx = -1;
                g_media.group_removed_was_paused = 0;
            }
            if (g_media.undo_group_dirty) {
                media_record_undo_point_locked(g_media.undo_group_snap_kind);
                media_persist_state_locked();
                media_publish_view_locked();
                g_media.undo_group_dirty = 0;
                g_media.undo_group_snap_kind = MEDIA_SNAP_STRUCTURAL;
            }
        }
    }
    os_mutex_unlock(g_media.mu);
}

void media_playlist_add_lib_row(u32 filtered_idx) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (filtered_idx < g_media.filtered_count) {
        u32 tid = g_media.filtered[filtered_idx];
        /* Avoid duplicate adds during a single paint drag stroke (O(1) cached membership) and reject missing tracks. */
        if (!g_media.tracks[tid].missing && !g_media.tracks[tid].in_playlist) {
            media_ensure_track_hash_locked(tid);
            const TrackItem *t = &g_media.tracks[tid];
            u32 new_pl_idx = g_media.playlist_count;
            media_push_playlist_entry_locked(t->relpath, t->content_hash, (i32)tid);
            /* If the currently playing Library track is added to Playlist, shift context seamlessly. */
            if (g_media.play_source == MEDIA_SOURCE_LIBRARY &&
                g_media.active_track_id == (i32)tid &&
                g_media.view && g_media.view->has_track) {
                g_media.play_source = MEDIA_SOURCE_PLAYLIST;
                g_media.playlist_playing_idx = (i32)new_pl_idx;
                if (g_media.shuffle) {
                    media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, g_media.playlist_playing_idx, 1);
                }
            } else if (g_media.shuffle && g_media.play_source == MEDIA_SOURCE_PLAYLIST) {
                media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, g_media.playlist_playing_idx, 1);
            }
            media_mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
        }
    }
    os_mutex_unlock(g_media.mu);
}

void media_playlist_remove_row(u32 pl_idx) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (pl_idx < g_media.playlist_count) {
        b32 removed_was_playing = (g_media.play_source == MEDIA_SOURCE_PLAYLIST &&
                                   g_media.playlist_playing_idx == (i32)pl_idx);
        b32 was_paused = (g_media.view && g_media.view->paused) ? 1 : 0;
        if (removed_was_playing && g_media.undo_group_depth == 0) {
            media_stamp_live_playback_on_current_snap_locked();
        }
        os_mem_free(g_media.playlist[pl_idx].relpath);
        for (u32 i = pl_idx + 1u; i < g_media.playlist_count; ++i) {
            g_media.playlist[i - 1u] = g_media.playlist[i];
        }
        g_media.playlist_count--;
        media_sync_track_flags_locked();
        if (removed_was_playing) {
            g_media.playlist_playing_idx = -1;
            if (g_media.undo_group_depth > 0) {
                g_media.group_removed_playing_idx = (i32)pl_idx;
                g_media.group_removed_was_paused = was_paused;
                media_mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
            } else {
                u8 sk = media_resolve_removed_playing_locked((i32)pl_idx, was_paused);
                media_mark_mutated_locked(sk);
            }
        } else {
            if (g_media.playlist_playing_idx > (i32)pl_idx) g_media.playlist_playing_idx--;
            if (g_media.undo_group_depth > 0 && g_media.group_removed_playing_idx > (i32)pl_idx) {
                g_media.group_removed_playing_idx--;
            }
            if (g_media.shuffle && g_media.play_source == MEDIA_SOURCE_PLAYLIST) {
                media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, g_media.playlist_playing_idx, 1);
            }
            media_mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
        }
    }
    os_mutex_unlock(g_media.mu);
}

void media_playlist_move_row(u32 from_idx, u32 to_idx) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (from_idx < g_media.playlist_count && to_idx < g_media.playlist_count && from_idx != to_idx) {
        PlaylistEntry moved = g_media.playlist[from_idx];
        if (from_idx < to_idx) {
            for (u32 i = from_idx; i < to_idx; ++i) g_media.playlist[i] = g_media.playlist[i + 1u];
        } else {
            for (u32 i = from_idx; i > to_idx; --i) g_media.playlist[i] = g_media.playlist[i - 1u];
        }
        g_media.playlist[to_idx] = moved;
        if (g_media.playlist_playing_idx == (i32)from_idx) g_media.playlist_playing_idx = (i32)to_idx;
        else if (from_idx < to_idx && g_media.playlist_playing_idx > (i32)from_idx &&
                 g_media.playlist_playing_idx <= (i32)to_idx) g_media.playlist_playing_idx--;
        else if (from_idx > to_idx && g_media.playlist_playing_idx >= (i32)to_idx &&
                 g_media.playlist_playing_idx < (i32)from_idx) g_media.playlist_playing_idx++;
        if (g_media.shuffle && g_media.shuffle_source == MEDIA_SOURCE_PLAYLIST && g_media.shuffle_order) {
            for (u32 k = 0; k < g_media.shuffle_len; ++k) {
                u32 idx = g_media.shuffle_order[k];
                if (idx == from_idx) g_media.shuffle_order[k] = to_idx;
                else if (from_idx < to_idx && idx > from_idx && idx <= to_idx) g_media.shuffle_order[k] = idx - 1u;
                else if (from_idx > to_idx && idx >= to_idx && idx < from_idx) g_media.shuffle_order[k] = idx + 1u;
            }
        }
        media_mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
    }
    os_mutex_unlock(g_media.mu);
}

void media_playlist_clear(void) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (g_media.playlist_count > 0u) {
        media_free_playlist_entries(g_media.playlist, g_media.playlist_count);
        g_media.playlist = NULL;
        g_media.playlist_count = g_media.playlist_cap = 0;
        g_media.playlist_playing_idx = -1;
        g_media.pl_offset = 0;
        media_sync_track_flags_locked();
        if (g_media.play_source == MEDIA_SOURCE_PLAYLIST) {
            if (g_media.active_track_id >= 0 && (u32)g_media.active_track_id < g_media.track_count &&
                g_media.view && g_media.view->has_track) {
                /* Seamlessly keep playing the exact same song at the exact same position in Library. */
                g_media.play_source = MEDIA_SOURCE_LIBRARY;
                if (g_media.shuffle) {
                    media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, media_active_library_filtered_idx_locked(), 1);
                }
            } else {
                g_media.play_source = MEDIA_SOURCE_NONE;
                media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, -1, 0);
            }
        }
        media_mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
    }
    os_mutex_unlock(g_media.mu);
}

/* Copy only scalar metadata; formatting must not hold the playback lock. */
void media_list_undo(MediaUndoListing *out) {
    MemoryZero(out, sizeof(*out));
    out->cursor = -1;
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    out->count = g_media.undo_count;
    out->cursor = g_media.undo_cursor;
    i32 cap = (i32)(sizeof(out->rows) / sizeof(out->rows[0]));
    out->first = out->cursor - cap / 2;
    if (out->first + cap > out->count) out->first = out->count - cap;
    if (out->first < 0) out->first = 0;
    for (i32 i = 0; i < cap && out->first + i < out->count; ++i) {
        const MediaUndoSnap *snap = &g_media.undo_snaps[out->first + i];
        MediaUndoRow *row = &out->rows[i];
        row->seq = snap->seq_id;
        row->playlist_count = snap->playlist_count;
        row->crop_count = snap->crop_count;
        row->playback = snap->snap_kind == MEDIA_SNAP_PLAYBACK;
        row->has_track = snap->has_track;
        row->track_hash = snap->active_hash;
        out->shown++;
    }
    os_mutex_unlock(g_media.mu);
}

void media_sync_undo_cursor(i32 target_cursor) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    i32 cur_seq = (g_media.undo_cursor >= 0 && g_media.undo_cursor < g_media.undo_count)
        ? g_media.undo_snaps[g_media.undo_cursor].seq_id : -1;
    if (target_cursor != cur_seq && g_media.undo_count > 0) {
        i32 match_idx = -1;
        i32 best_le_idx = -1;
        i32 best_le_seq = -1;
        for (i32 i = 0; i < g_media.undo_count; ++i) {
            i32 sid = g_media.undo_snaps[i].seq_id;
            if (sid == target_cursor) {
                match_idx = i;
                break;
            }
            if (sid <= target_cursor && (best_le_idx < 0 || sid >= best_le_seq)) {
                best_le_idx = i;
                best_le_seq = sid;
            }
        }
        if (match_idx < 0) {
            if (best_le_idx >= 0) match_idx = best_le_idx;
            else match_idx = 0; /* ring-buffer evicted earlier snapshots; clamp to oldest retained */
        }
        if (match_idx >= 0 && match_idx != g_media.undo_cursor) {
            media_restore_undo_snap_locked(match_idx);
            media_publish_view_locked();
        }
    }
    os_mutex_unlock(g_media.mu);
}

typedef struct {
    u32  mode;
    b32  apply_to_active;
    b32  set_as_default;
    char start_dir[MEDIA_PATH_MAX];
} MediaPickerReq;

static void media_picker_job(const void *raw_req, void *user_ctx) {
    (void)user_ctx;
    const MediaPickerReq *req = (const MediaPickerReq *)raw_req;
    if (!req || !g_media.initialized || !g_media.view) return;

    char picked[OS_PATH_MAX];
    picked[0] = '\0';
    OsPickResult r = OS_PICK_UNAVAILABLE;
    if (req->mode == MEDIA_BROWSE_SOUNDFONT) {
        r = os_pick_file_dialog("Add SoundFont (.sf2 / .sf3)", req->start_dir,
                                "SoundFonts (*.sf2;*.sf3)", "*.sf2;*.sf3",
                                picked, sizeof(picked));
    } else {
        r = os_pick_folder_dialog("Open Music Folder", req->start_dir,
                                  picked, sizeof(picked));
    }

    os_mutex_lock(g_media.mu);
    if (g_media.view) g_media.view->native_picker_busy = 0;
    os_mutex_unlock(g_media.mu);

    if (__atomic_load_n(&g_media.stopping, __ATOMIC_ACQUIRE)) return;

    if (r == OS_PICK_SELECTED && picked[0]) {
        if (req->mode == MEDIA_BROWSE_SOUNDFONT) {
            media_soundfont_add(picked, req->apply_to_active, req->set_as_default);
        } else {
            media_set_dir_internal(picked, 1);
            os_mutex_lock(g_media.mu);
            char msg[160];
            cstr_fmt(msg, sizeof(msg), "Folder opened: %s", media_basename(picked));
            media_set_toast_locked(MEDIA_TOAST_OK, msg, "", 0, -1.0f, -1.0f);
            media_publish_view_locked();
            os_mutex_unlock(g_media.mu);
        }
    } else if (r == OS_PICK_UNAVAILABLE) {
        os_mutex_lock(g_media.mu);
        if (g_media.view) {
            g_media.view->picker_fallback_mode = req->mode;
            g_media.view->picker_fallback_apply = req->apply_to_active ? 1 : 0;
            g_media.view->picker_fallback_default = req->set_as_default ? 1 : 0;
            g_media.view->picker_fallback_seq++;
            if (g_media.view->picker_fallback_seq == 0u) g_media.view->picker_fallback_seq = 1u;
            media_bump_view_rev();
        }
        os_mutex_unlock(g_media.mu);
    } else {
        os_mutex_lock(g_media.mu);
        media_bump_view_rev();
        os_mutex_unlock(g_media.mu);
    }
}

void media_open_native_picker(u32 mode, const char *start_dir, b32 apply_to_active, b32 set_as_default) {
    if (!g_media.initialized || !g_media.view) return;
    if (g_media.headless || !g_media.picker_worker) {
        os_mutex_lock(g_media.mu);
        g_media.view->picker_fallback_mode = mode;
        g_media.view->picker_fallback_apply = apply_to_active ? 1 : 0;
        g_media.view->picker_fallback_default = set_as_default ? 1 : 0;
        g_media.view->picker_fallback_seq++;
        if (g_media.view->picker_fallback_seq == 0u) g_media.view->picker_fallback_seq = 1u;
        media_bump_view_rev();
        os_mutex_unlock(g_media.mu);
        return;
    }
    os_mutex_lock(g_media.mu);
    if (g_media.view->native_picker_busy) {
        os_mutex_unlock(g_media.mu);
        return;
    }
    g_media.view->native_picker_busy = 1;
    MediaPickerReq req;
    MemoryZero(&req, sizeof(req));
    req.mode = mode;
    req.apply_to_active = apply_to_active ? 1 : 0;
    req.set_as_default = set_as_default ? 1 : 0;
    if (start_dir && start_dir[0]) {
        s8_copy_z(s8_from_cstr(start_dir), req.start_dir, sizeof(req.start_dir));
    } else if (g_media.view->music_dir[0]) {
        s8_copy_z(s8_from_cstr(g_media.view->music_dir), req.start_dir, sizeof(req.start_dir));
    }
    media_bump_view_rev();
    os_mutex_unlock(g_media.mu);
    os_worker_submit(g_media.picker_worker, &req);
}

void media_reveal_path(const char *path) {
    if (!g_media.initialized || !g_media.view || !path || !path[0]) return;
    if (g_media.headless) return;
    char rel[MEDIA_PATH_MAX];
    char root[MEDIA_PATH_MAX];
    s8_copy_z(s8_from_cstr(path), rel, sizeof(rel));
    os_mutex_lock(g_media.mu);
    s8_copy_z(s8_from_cstr(g_media.view->music_dir), root, sizeof(root));
    os_mutex_unlock(g_media.mu);
    char full[OS_PATH_MAX];
    if (!media_format_full_path(root, rel, full, sizeof(full))) return;
    (void)os_reveal_file(full);
}

void media_remove_external_lib_row(u32 filtered_idx) {
    if (!g_media.initialized || !g_media.view) return;
    os_mutex_lock(g_media.mu);
    if (filtered_idx >= g_media.filtered_count) {
        os_mutex_unlock(g_media.mu);
        return;
    }
    u32 tid = g_media.filtered[filtered_idx];
    if (tid >= g_media.track_count) {
        os_mutex_unlock(g_media.mu);
        return;
    }
    TrackItem *t = &g_media.tracks[tid];
    /* Strictly refuse removing folder-backed music_dir songs; only user-added external songs! */
    if (!t->is_external) {
        os_mutex_unlock(g_media.mu);
        return;
    }

    char removed_name[MEDIA_NAME_MAX];
    char removed_rel[OS_PATH_MAX];
    s8_copy_z(s8_from_cstr(t->name ? t->name : ""), removed_name, sizeof(removed_name));
    s8_copy_z(s8_from_cstr(t->relpath ? t->relpath : ""), removed_rel, sizeof(removed_rel));
    f32 removed_dur = t->duration_sec;

    u8 snap_kind = MEDIA_SNAP_STRUCTURAL;
    if (g_media.active_track_id == (i32)tid && g_media.undo_group_depth == 0) {
        media_stamp_live_playback_on_current_snap_locked();
    }

    media_remove_ext_path_locked(removed_rel);

    /* Remove any playlist references to this removed external track. */
    u32 pw = 0u;
    i32 orig_pl_playing = g_media.playlist_playing_idx;
    i32 next_pl_playing = orig_pl_playing;
    for (u32 i = 0u; i < g_media.playlist_count; ++i) {
        b32 match = (g_media.playlist[i].track_id == (i32)tid) ||
                    (g_media.playlist[i].relpath && removed_rel[0] &&
                     media_path_eq(g_media.playlist[i].relpath, removed_rel));
        if (match) {
            os_mem_free(g_media.playlist[i].relpath);
            if ((i32)i == orig_pl_playing) next_pl_playing = -1;
            else if (orig_pl_playing >= 0 && (i32)i < orig_pl_playing) next_pl_playing--;
        } else {
            if (pw != i) g_media.playlist[pw] = g_media.playlist[i];
            pw++;
        }
    }
    g_media.playlist_count = pw;
    g_media.playlist_playing_idx = next_pl_playing;

    if (g_media.active_track_id == (i32)tid) {
        snap_kind = MEDIA_SNAP_PLAYBACK;
        g_media.active_track_id = -1;
        g_media.play_source = MEDIA_SOURCE_NONE;
        g_media.playlist_playing_idx = -1;
        g_media.cmd_mask = MEDIA_CMD_BIT_STOP;
        g_media.view->has_track = 0;
        g_media.view->playing = 0;
        g_media.view->paused = 0;
        g_media.view->position_sec = 0.0f;
        g_media.view->duration_sec = 0.0f;
        g_media.view->wave_ready = 0;
        g_media.view->track_hash = 0ULL;
        g_media.view->track_relpath[0] = '\0';
        g_media.view->track_name[0] = '\0';
        os_cond_signal(g_media.cv);
    } else if (g_media.active_track_id > (i32)tid) {
        g_media.active_track_id--;
    }

    os_mem_free(t->name);
    os_mem_free(t->relpath);
    os_mem_free(t->wave);
    media_free_track_tags(t);
    for (u32 i = tid + 1u; i < g_media.track_count; ++i) {
        g_media.tracks[i - 1u] = g_media.tracks[i];
    }
    g_media.track_count--;
    g_media.tracks_layout_gen++;
    g_media.library_total_sec -= (f64)removed_dur;
    if (g_media.library_total_sec < 0.0) g_media.library_total_sec = 0.0;

    media_rebuild_track_indices_locked();
    media_rebind_playlist_ids_locked();
    media_rebuild_custom_tag_keys_locked();
    media_rebuild_filtered_sorted_locked();

    char msg[160];
    cstr_fmt(msg, sizeof(msg), "Removed added song: %s  (Ctrl+Z to undo)",
             removed_name[0] ? removed_name : "track");
    media_set_toast_locked(MEDIA_TOAST_INFO, msg, "", 0, -1.0f, -1.0f);
    media_mark_mutated_locked(snap_kind);
    os_mutex_unlock(g_media.mu);
}

static MediaAPI g_media_api = {
    .view = NULL,
    .set_app_name = media_set_app_name,
    .set_dir = media_set_dir,
    .rescan = media_rescan,
    .set_sort = media_set_sort,
    .set_filter = media_set_filter,
    .set_lib_window = media_set_lib_window,
    .set_pl_window = media_set_pl_window,
    .play_library_row = media_play_library_row,
    .play_playlist_row = media_play_playlist_row,
    .set_paused = media_set_paused,
    .stop = media_stop,
    .seek = media_seek,
    .to_start = media_to_start,
    .to_end = media_to_end,
    .set_loop = media_set_loop,
    .set_shuffle = media_set_shuffle,
    .set_volume = media_set_volume,
    .set_font_px = media_set_font_px,
    .undo_begin_group = media_undo_begin_group,
    .undo_end_group = media_undo_end_group,
    .playlist_add_lib_row = media_playlist_add_lib_row,
    .playlist_remove_row = media_playlist_remove_row,
    .playlist_move_row = media_playlist_move_row,
    .playlist_clear = media_playlist_clear,
    .set_crop = media_set_crop,
    .clear_crop = media_clear_crop,
    .auto_crop = media_auto_crop,
    .sync_undo_cursor = media_sync_undo_cursor,
    .browse_dir = media_browse_dir,
    .verify_presence = media_verify_presence,
    .prune_missing = media_prune_missing,
    .set_playlist_rect = media_set_playlist_rect,
    .set_theme_id = media_set_theme_id,
    .set_normalize = media_set_normalize,
    .set_autoplay = media_set_autoplay,
    .set_show_seek_btns = media_set_show_seek_btns,
    .set_columns = media_set_columns,
    .set_col_width = media_set_col_width,
    .browse_files = media_browse_files,
    .soundfont_rescan = media_soundfont_rescan,
    .soundfont_add = media_soundfont_add,
    .soundfont_remove = media_soundfont_remove,
    .soundfont_set_default = media_soundfont_set_default,
    .soundfont_set_track = media_soundfont_set_track,
    .remove_external_lib_row = media_remove_external_lib_row,
    .open_native_picker = media_open_native_picker,
    .reveal_path = media_reveal_path,
    .lookup_extra_tag = media_lookup_extra_tag,
    .row_has_tags = media_row_has_tags,
    .row_effective_dur = media_row_effective_dur,
    .format_expected_path = media_format_expected_path,
    .rank_soundfonts = media_rank_soundfonts,
    .set_lang = media_set_lang,
};

int media_init(int headless) {
    if (g_media.initialized) return 1;
    MemoryZero(&g_media, sizeof(g_media));
    g_media.shm_rw_fd = -1;
    g_media.shm_ro_fd = -1;
    g_media.headless = headless ? 1 : 0;
    char mode[8];
    g_media.virtual_clock = headless && os_env_get("FASTC_TEST_CLOCK", mode, sizeof mode) && cstr_eq(mode, "1");
    g_media.volume = 0.65f;
    g_media.font_px = 14.0f;
    g_media.theme_id = media_default_theme_id();
    g_media.theme_explicit = 0;
    os_default_lang(g_media.lang_code, sizeof(g_media.lang_code));
    g_media.lang_explicit = 0;
    g_media.normalize = 0;
    g_media.autoplay_on_launch = 0;
    g_media.show_seek_btns = 0;
    g_media.active_norm_gain = 1.0f;
    g_media.muted = 0;
    g_media.stopping = 0;
    g_media.sort_col = MEDIA_SORT_CREATED;
    g_media.sort_desc = 1;
    media_init_default_columns_locked();
    g_media.active_track_id = -1;
    g_media.playlist_playing_idx = -1;
    g_media.group_removed_playing_idx = -1;
    g_media.eof_advanced = 0;
    u64 seed_ns = os_now_ns();
    u32 seed = (u32)(seed_ns ^ (seed_ns >> 32)) ^ 0x51A7F3C9u;
    g_media.shuffle_rng = seed ? seed : 0x51A7F3C9u;
    s8_copy_z(s8_lit("musicplayer"), g_media.app_name, sizeof(g_media.app_name));

    g_media.shm_rw_fd = os_shm_create("fastc-media", MEDIA_VIEW_MAP_BYTES, 0);
    if (g_media.shm_rw_fd < 0) return 0;
    g_media.shm_ro_fd = os_shm_open_readonly(g_media.shm_rw_fd);
    if (g_media.shm_ro_fd < 0) {
        os_fd_close(g_media.shm_rw_fd);
        g_media.shm_rw_fd = -1;
        return 0;
    }
    g_media.view = (MediaView *)os_shm_map(g_media.shm_rw_fd, MEDIA_VIEW_MAP_BYTES, 1);
    if (!g_media.view) {
        os_fd_close(g_media.shm_ro_fd);
        os_fd_close(g_media.shm_rw_fd);
        g_media.shm_ro_fd = g_media.shm_rw_fd = -1;
        return 0;
    }
    MemoryZero(g_media.view, sizeof(MediaView));
    g_media.view->revision = 1;
    g_media.view->volume = g_media.volume;
    g_media.view->font_px = g_media.font_px;
    g_media.view->theme_id = g_media.theme_id;
    s8_copy_z(s8_from_cstr(g_media.lang_code), g_media.view->lang_code, sizeof(g_media.view->lang_code));
    g_media.view->normalize = g_media.normalize;
    g_media.view->autoplay_on_launch = g_media.autoplay_on_launch;
    g_media.view->show_seek_btns = g_media.show_seek_btns;
    g_media.view->col_mask = g_media.col_mask;
    g_media.view->col_date_mode = g_media.col_date_mode;
    for (u32 i = 0u; i < MEDIA_COL_COUNT; ++i) g_media.view->col_widths[i] = g_media.col_widths[i];
    g_media_api.view = g_media.view;

    g_media.mu = os_mutex_create();
    g_media.cv = os_cond_create();
    if (g_media.virtual_clock) g_media.clock_done = os_cond_create();
    g_media.scanner = os_worker_create("MediaScan", sizeof(MediaScanReq), media_scan_job, NULL);
    g_media.verifier = os_worker_create("MediaVerify", sizeof(MediaScanReq), media_verify_job, NULL);
    g_media.analyzer = os_worker_create("MediaAnalyze", sizeof(MediaAnalyzeReq), media_analyze_job, NULL);
    if (!g_media.mu || !g_media.cv || (g_media.virtual_clock && !g_media.clock_done) ||
        !g_media.scanner || !g_media.verifier || !g_media.analyzer) {
        if (g_media.verifier) {
            os_worker_destroy(g_media.verifier);
            g_media.verifier = NULL;
        }
        if (g_media.scanner) {
            os_worker_destroy(g_media.scanner);
            g_media.scanner = NULL;
        }
        if (g_media.analyzer) {
            os_worker_destroy(g_media.analyzer);
            g_media.analyzer = NULL;
        }
        if (g_media.clock_done) {
            os_cond_destroy(g_media.clock_done);
            g_media.clock_done = NULL;
        }
        if (g_media.cv) {
            os_cond_destroy(g_media.cv);
            g_media.cv = NULL;
        }
        if (g_media.mu) {
            os_mutex_destroy(g_media.mu);
            g_media.mu = NULL;
        }
        os_shm_unmap(g_media.view, MEDIA_VIEW_MAP_BYTES);
        g_media.view = NULL;
        os_fd_close(g_media.shm_ro_fd);
        os_fd_close(g_media.shm_rw_fd);
        g_media.shm_ro_fd = g_media.shm_rw_fd = -1;
        g_media_api.view = NULL;
        return 0;
    }
    if (!g_media.headless) {
        g_media.picker_worker = os_worker_create("MediaPicker", sizeof(MediaPickerReq), media_picker_job, NULL);
    }
    g_media.play_thread = os_thread_spawn(media_playback_thread, NULL);
    if (!g_media.play_thread) media_audio_failed_locked("thread creation");
    g_media.initialized = 1;
    g_media.state_loaded = 0;
    return 1;
}

void media_shutdown(void) {
    if (!g_media.initialized) return;
    __atomic_store_n(&g_media.stopping, 1, __ATOMIC_RELEASE);
    __atomic_add_fetch(&g_media.analyze_gen, 1u, __ATOMIC_ACQ_REL);
    __atomic_add_fetch(&g_media.scan_gen, 1u, __ATOMIC_ACQ_REL);
    /* 1. Stop and join play_thread FIRST before destroying analyzer/scanner workers. */
    if (g_media.mu && g_media.cv) {
        os_mutex_lock(g_media.mu);
        g_media.stopping = 1;
        os_cond_broadcast(g_media.cv);
        if (g_media.clock_done) os_cond_broadcast(g_media.clock_done);
        os_mutex_unlock(g_media.mu);
    }
    if (g_media.play_thread) {
        os_thread_join(g_media.play_thread);
        g_media.play_thread = NULL;
    }
    /* 2. Destroy picker_worker BEFORE scanner/verifier/analyzer (picker completion submits to scanner). */
    if (g_media.picker_worker) {
        os_worker_destroy(g_media.picker_worker);
        g_media.picker_worker = NULL;
    }
    if (g_media.verifier) {
        os_worker_destroy(g_media.verifier);
        g_media.verifier = NULL;
    }
    if (g_media.scanner) {
        os_worker_destroy(g_media.scanner);
        g_media.scanner = NULL;
    }
    if (g_media.analyzer) {
        os_worker_destroy(g_media.analyzer);
        g_media.analyzer = NULL;
    }
    if (g_media.app_name[0] && (g_media.state_loaded || g_media.track_count > 0u ||
                                (g_media.view && g_media.view->music_dir[0]))) {
        os_mutex_lock(g_media.mu);
        media_persist_state_locked();
        os_mutex_unlock(g_media.mu);
    }
    for (i32 i = 0; i < g_media.undo_count; ++i) media_free_undo_snap(&g_media.undo_snaps[i]);
    g_media.undo_count = 0;
    media_free_track_indices_locked();
    media_free_ext_paths_locked();
    media_free_track_array(g_media.tracks, g_media.track_count);
    g_media.tracks = NULL;
    g_media.track_count = g_media.track_cap = 0;
    os_mem_free(g_media.filtered);
    g_media.filtered = NULL;
    g_media.filtered_count = g_media.filtered_cap = 0;
    media_free_playlist_entries(g_media.playlist, g_media.playlist_count);
    g_media.playlist = NULL;
    g_media.playlist_count = g_media.playlist_cap = 0;
    media_free_crop_entries(g_media.crops, g_media.crop_count);
    g_media.crops = NULL;
    g_media.crop_count = g_media.crop_cap = 0;
    media_free_sf_user_entries(g_media.sf_users, g_media.sf_user_count);
    g_media.sf_users = NULL;
    g_media.sf_user_count = g_media.sf_user_cap = 0;
    media_free_sf_hidden(g_media.sf_hidden, g_media.sf_hidden_count);
    g_media.sf_hidden = NULL;
    g_media.sf_hidden_count = g_media.sf_hidden_cap = 0;
    media_free_sf_overrides(g_media.sf_overrides, g_media.sf_override_count);
    g_media.sf_overrides = NULL;
    g_media.sf_override_count = g_media.sf_override_cap = 0;
    os_mem_free(g_media.sf_catalog);
    g_media.sf_catalog = NULL;
    g_media.sf_catalog_count = g_media.sf_catalog_cap = 0;
    media_codec_clear_soundfont_cache();
    os_mem_free(g_media.shuffle_order);
    g_media.shuffle_order = NULL;
    g_media.shuffle_len = 0;

    if (g_media.cv) {
        os_cond_destroy(g_media.cv);
        g_media.cv = NULL;
    }
    if (g_media.clock_done) {
        os_cond_destroy(g_media.clock_done);
        g_media.clock_done = NULL;
    }
    if (g_media.mu) {
        os_mutex_destroy(g_media.mu);
        g_media.mu = NULL;
    }
    if (g_media.view) {
        os_shm_unmap(g_media.view, MEDIA_VIEW_MAP_BYTES);
        g_media.view = NULL;
    }
    if (g_media.shm_ro_fd >= 0) {
        os_fd_close(g_media.shm_ro_fd);
        g_media.shm_ro_fd = -1;
    }
    if (g_media.shm_rw_fd >= 0) {
        os_fd_close(g_media.shm_rw_fd);
        g_media.shm_rw_fd = -1;
    }
    g_media_api.view = NULL;
    g_media.initialized = 0;
}

const MediaAPI *media_api(void) {
    return g_media.initialized ? &g_media_api : NULL;
}

const MediaView *media_view(void) {
    return g_media.initialized ? g_media.view : NULL;
}

int media_shm_ro_fd(void) {
    return g_media.initialized ? g_media.shm_ro_fd : -1;
}

int media_needs_redraw(void) {
    if (!g_media.initialized || !g_media.view) return 0;
    u32 r = __atomic_load_n(&g_media.view->revision, __ATOMIC_ACQUIRE);
    if (r != g_media.last_seen_rev) {
        g_media.last_seen_rev = r;
        return 1;
    }
    return 0;
}

int media_needs_minimized_sync(void) {
    if (!g_media.initialized || !g_media.view || !g_media.mu) return 0;
    os_mutex_lock(g_media.mu);
    const MediaView *v = g_media.view;
    u32 flags = (v->has_track ? 1u : 0u)
              | (v->playing ? 2u : 0u)
              | (v->paused ? 4u : 0u)
              | (v->playlist_count > 0u ? 8u : 0u)
              | (v->filtered_tracks > 0u ? 16u : 0u);
    u64 th = v->track_hash;
    os_mutex_unlock(g_media.mu);
    u64 sig = FNV1A_64_OFFSET;
    sig = fnv1a_bytes(sig, &flags, sizeof(flags));
    sig = fnv1a_bytes(sig, &th, sizeof(th));
    if (sig != g_media.last_min_sig) {
        g_media.last_min_sig = sig;
        return 1;
    }
    return 0;
}
