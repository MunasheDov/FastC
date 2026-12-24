#include "media_internal.h"

static u32 g_empty_streak = 0u;

static i32 media_step_track_idx_locked(u32 src, i32 cur, i32 cur_idx, u32 n, int direction, int from_eof) {
    if (n == 0u) return -1;
    if (g_media.shuffle && g_media.shuffle_order && g_media.shuffle_len == n) {
        if (direction >= 0) {
            if (g_media.shuffle_pos + 1u < g_media.shuffle_len) {
                g_media.shuffle_pos++;
                return (i32)g_media.shuffle_order[g_media.shuffle_pos];
            }
            if (g_media.loop_mode == MEDIA_LOOP_ALL || !from_eof) {
                media_rebuild_shuffle_bag_locked(src, cur, 0);
                if (g_media.shuffle_order && g_media.shuffle_pos < g_media.shuffle_len) {
                    return (i32)g_media.shuffle_order[g_media.shuffle_pos];
                }
            }
            return -1;
        }
        if (g_media.shuffle_pos > 0u) g_media.shuffle_pos--;
        else g_media.shuffle_pos = g_media.shuffle_len - 1u;
        return (i32)g_media.shuffle_order[g_media.shuffle_pos];
    }
    if (direction >= 0) {
        if ((u32)(cur_idx + 1) < n) return cur_idx + 1;
        if (g_media.loop_mode == MEDIA_LOOP_ALL || !from_eof) return 0;
        return -1;
    }
    return (cur_idx > 0) ? (cur_idx - 1) : (i32)(n - 1u);
}

void media_apply_crop_cmd_locked(f32 cs, f32 ce, b32 is_auto) {
    g_media.cmd_crop_start = cs;
    g_media.cmd_crop_end = ce;
    g_media.cmd_crop_is_auto = is_auto ? 1 : 0;
    g_media.cmd_mask |= MEDIA_CMD_BIT_CROP;
    if (g_media.view) {
        g_media.view->crop_start_sec = cs;
        g_media.view->crop_end_sec = ce;
        g_media.view->crop_is_auto = is_auto;
    }
    os_cond_signal(g_media.cv);
}

b32 media_queue_open_track_locked(u32 tid, u32 source, i32 pl_idx, f32 start_override) {
    if (tid >= g_media.track_count || g_media.view->audio_output == MEDIA_AUDIO_UNAVAILABLE) return 0;
    TrackItem *t = &g_media.tracks[tid];
    char full_check[OS_PATH_MAX];
    OsStat fst;
    if (!media_format_full_path(g_media.view->music_dir, t->relpath, full_check, sizeof(full_check)) ||
        !os_stat(full_check, &fst) || !fst.exists || !fst.is_file) {
        t->missing = 1u;
        if (g_media.view) {
            cstr_fmt(g_media.view->error_text, sizeof(g_media.view->error_text),
                     "File not found: %s", full_check[0] ? full_check : (t->relpath ? t->relpath : ""));
        }
        return 0;
    }
    if (t->missing) {
        t->missing = 0u;
    }
    media_ensure_track_hash_locked(tid);
    t = &g_media.tracks[tid];
    f32 cs = 0.0f, ce = 0.0f;
    b32 is_auto = 0;
    media_effective_track_duration_locked(tid, &cs, &ce, NULL, &is_auto);
    const CropEntry *ce_entry = media_find_crop_locked(t->relpath, t->content_hash);
    b32 need_head_probe = (!ce_entry && t->auto_analyzed == 0 && start_override <= 0.01f) ? 1 : 0;
    u32 agen = __atomic_add_fetch(&g_media.analyze_gen, 1u, __ATOMIC_ACQ_REL);
    g_media.auto_crop_pending = 0;
    g_media.auto_crop_resume_playing = 0;

    g_media.play_source = source;
    g_media.active_track_id = (i32)tid;
    g_media.playlist_playing_idx = (source == MEDIA_SOURCE_PLAYLIST) ? pl_idx : -1;

    s8_copy_z(s8_from_cstr(full_check), g_media.cmd_full_path, sizeof(g_media.cmd_full_path));
    s8_copy_z(s8_from_cstr(t->relpath), g_media.cmd_relpath, sizeof(g_media.cmd_relpath));
    s8_copy_z(s8_from_cstr(t->name), g_media.cmd_name, sizeof(g_media.cmd_name));
    g_media.cmd_hash = t->content_hash;
    g_media.cmd_fmt = t->format;
    g_media.cmd_soundfont_path[0] = '\0';
    g_media.active_soundfont_path[0] = '\0';
    if (t->format == MEDIA_FMT_MIDI) {
        char sf_eff_path[MEDIA_PATH_MAX];
        char sf_eff_name[MEDIA_SF_NAME_MAX];
        b32 sf_is_ov = 0;
        b32 sf_miss = 0;
        media_sf_resolve_for_track_locked(t->relpath, t->content_hash,
                                          sf_eff_path, sizeof(sf_eff_path),
                                          sf_eff_name, sizeof(sf_eff_name),
                                          &sf_is_ov, &sf_miss, NULL, 0u);
        s8_copy_z(s8_from_cstr(sf_eff_path), g_media.cmd_soundfont_path, sizeof(g_media.cmd_soundfont_path));
        s8_copy_z(s8_from_cstr(sf_eff_path), g_media.active_soundfont_path, sizeof(g_media.active_soundfont_path));
    }
    g_media.cmd_crop_start = cs;
    g_media.cmd_crop_end = ce;
    g_media.cmd_open_start_sec = (start_override >= 0.0f) ? start_override : cs;
    g_media.cmd_probe_auto_head = need_head_probe;
    g_media.cmd_mask &= ~(MEDIA_CMD_BIT_STOP | MEDIA_CMD_BIT_SEEK | MEDIA_CMD_BIT_PAUSE);
    g_media.cmd_mask |= MEDIA_CMD_BIT_OPEN;

    /* Optimistic immediate UI telemetry update (zero-latency visual feedback!). */
    g_media.view->has_track = 1;
    g_media.view->playing = media_audio_ready_locked();
    g_media.view->paused = 0;
    g_media.view->duration_sec = t->duration_sec;
    g_media.view->position_sec = g_media.cmd_open_start_sec;
    g_media.view->crop_start_sec = cs;
    g_media.view->crop_end_sec = ce;
    g_media.view->crop_is_auto = is_auto;
    g_media.view->track_hash = t->content_hash;
    s8_copy_z(s8_from_cstr(t->relpath), g_media.view->track_relpath, sizeof(g_media.view->track_relpath));
    s8_copy_z(s8_from_cstr(t->name), g_media.view->track_name, sizeof(g_media.view->track_name));
    g_media.view->error_text[0] = '\0';

    if (t->auto_analyzed >= 2 && t->wave) {
        g_media.active_norm_gain = media_compute_norm_gain(t->wave);
        MemoryCopy(g_media.view->wave_peak, t->wave->peak, MEDIA_WAVE_BINS);
        MemoryCopy(g_media.view->wave_rms,  t->wave->rms,  MEDIA_WAVE_BINS);
        MemoryCopy(g_media.view->wave_freq, t->wave->freq, MEDIA_WAVE_BINS);
        g_media.view->wave_thresh_u8 = t->wave->thresh_u8;
        g_media.view->wave_track_hash = t->content_hash;
        g_media.view->wave_ready = 1;
    } else {
        g_media.active_norm_gain = 1.0f;
        MemoryZero(g_media.view->wave_peak, MEDIA_WAVE_BINS);
        MemoryZero(g_media.view->wave_rms,  MEDIA_WAVE_BINS);
        MemoryZero(g_media.view->wave_freq, MEDIA_WAVE_BINS);
        g_media.view->wave_thresh_u8 = 0;
        g_media.view->wave_track_hash = t->content_hash;
        g_media.view->wave_ready = 0;
        if (g_media.analyzer) {
            MediaAnalyzeReq areq;
            MemoryZero(&areq, sizeof(areq));
            s8_copy_z(s8_from_cstr(g_media.cmd_full_path), areq.full_path, sizeof(areq.full_path));
            s8_copy_z(s8_from_cstr(t->relpath), areq.relpath, sizeof(areq.relpath));
            s8_copy_z(s8_from_cstr(g_media.cmd_soundfont_path), areq.soundfont_path, sizeof(areq.soundfont_path));
            areq.content_hash = t->content_hash;
            areq.gen = agen;
            areq.format = t->format;
            os_worker_submit(g_media.analyzer, &areq);
        }
    }

    media_publish_view_locked();
    os_cond_signal(g_media.cv);
    return 1;
}

void media_hot_reload_active_midi_locked(void) {
    if (!g_media.view || !g_media.view->has_track) return;
    if (g_media.active_track_id < 0 || (u32)g_media.active_track_id >= g_media.track_count) return;
    TrackItem *t = &g_media.tracks[g_media.active_track_id];
    if (t->format != MEDIA_FMT_MIDI) return;

    char next_sf[MEDIA_PATH_MAX];
    char next_name[MEDIA_SF_NAME_MAX];
    b32 sf_is_ov = 0;
    b32 sf_miss = 0;
    media_sf_resolve_for_track_locked(t->relpath, t->content_hash,
                                      next_sf, sizeof(next_sf),
                                      next_name, sizeof(next_name),
                                      &sf_is_ov, &sf_miss, NULL, 0u);
    if (media_path_eq(next_sf, g_media.active_soundfont_path)) {
        return;
    }

    /* Hot-swap SoundFont at the exact current playback position, preserving paused state. */
    f32 keep_pos = g_media.view->position_sec;
    b32 keep_paused = g_media.view->paused;
    t->auto_analyzed = 0;
    os_mem_free(t->wave);
    t->wave = NULL;
    if (media_queue_open_track_locked((u32)g_media.active_track_id, g_media.play_source,
                                      g_media.playlist_playing_idx, keep_pos)) {
        if (keep_paused) {
            g_media.cmd_paused = 1;
            g_media.cmd_mask |= MEDIA_CMD_BIT_PAUSE;
            g_media.view->paused = 1;
            g_media.view->playing = 0;
            os_cond_signal(g_media.cv);
        }
    }
}

void media_advance_track_locked(int direction, int from_eof) {
    if (g_media.view->audio_output == MEDIA_AUDIO_UNAVAILABLE) return;
    u32 src = g_media.play_source;
    if (from_eof && g_media.loop_mode == MEDIA_LOOP_ONE && g_media.active_track_id >= 0) {
        if (src == MEDIA_SOURCE_PLAYLIST && g_media.playlist_playing_idx >= 0 &&
            (u32)g_media.playlist_playing_idx < g_media.playlist_count) {
            i32 tid = g_media.playlist[g_media.playlist_playing_idx].track_id;
            if (tid >= 0) {
                media_queue_open_track_locked((u32)tid, MEDIA_SOURCE_PLAYLIST, g_media.playlist_playing_idx, -1.0f);
            }
        } else if ((u32)g_media.active_track_id < g_media.track_count) {
            media_queue_open_track_locked((u32)g_media.active_track_id, src, g_media.playlist_playing_idx, -1.0f);
        }
        return;
    }

    if (src != MEDIA_SOURCE_PLAYLIST && src != MEDIA_SOURCE_LIBRARY) return;
    u32 n = (src == MEDIA_SOURCE_PLAYLIST) ? g_media.playlist_count : g_media.filtered_count;
    if (n == 0u) return;

    i32 cur = (src == MEDIA_SOURCE_PLAYLIST) ? g_media.playlist_playing_idx : media_active_library_filtered_idx_locked();
    i32 next_idx = -1;
    if (g_media.shuffle) {
        if (g_media.shuffle_source != src || g_media.shuffle_len != n || !g_media.shuffle_order ||
            (cur >= 0 && (g_media.shuffle_pos >= g_media.shuffle_len ||
                          g_media.shuffle_order[g_media.shuffle_pos] != (u32)cur))) {
            media_rebuild_shuffle_bag_locked(src, cur, 1);
        }
        if (direction >= 0) {
            g_media.shuffle_pos++;
            if (g_media.shuffle_pos >= g_media.shuffle_len) {
                if (g_media.loop_mode == MEDIA_LOOP_ALL || !from_eof) {
                    media_rebuild_shuffle_bag_locked(src, cur, 0);
                } else {
                    return;
                }
            }
            if (g_media.shuffle_order && g_media.shuffle_pos < g_media.shuffle_len) {
                next_idx = (i32)g_media.shuffle_order[g_media.shuffle_pos];
            }
        } else {
            if (g_media.shuffle_pos > 0u) g_media.shuffle_pos--;
            else if (g_media.shuffle_len > 0u) g_media.shuffle_pos = g_media.shuffle_len - 1u;
            if (g_media.shuffle_order && g_media.shuffle_pos < g_media.shuffle_len) {
                next_idx = (i32)g_media.shuffle_order[g_media.shuffle_pos];
            }
        }
    } else {
        if (cur < 0) cur = 0;
        if (direction >= 0) {
            if ((u32)(cur + 1) < n) next_idx = cur + 1;
            else if (g_media.loop_mode == MEDIA_LOOP_ALL || !from_eof) next_idx = 0;
            else return;
        } else {
            if (cur > 0) next_idx = cur - 1;
            else next_idx = (i32)(n - 1u);
        }
    }

    if (src == MEDIA_SOURCE_PLAYLIST) {
        /* Skip any missing files cleanly (bounded by n). */
        b32 any_missing = 0;
        for (u32 tries = 0; tries < n && next_idx >= 0; ++tries) {
            i32 tid = g_media.playlist[next_idx].track_id;
            if (tid >= 0 && (u32)tid < g_media.track_count && !g_media.tracks[tid].missing) {
                if (media_queue_open_track_locked((u32)tid, MEDIA_SOURCE_PLAYLIST, next_idx, -1.0f)) {
                    if (any_missing) media_publish_view_locked();
                    return;
                }
            }
            any_missing = 1;
            next_idx = media_step_track_idx_locked(src, cur, next_idx, n, direction, from_eof);
        }
        if (any_missing && g_media.view && !(from_eof && g_media.loop_mode == MEDIA_LOOP_OFF)) {
            cstr_fmt(g_media.view->error_text, sizeof(g_media.view->error_text),
                     "No playable songs found (playlist files missing on disk)");
            media_publish_view_locked();
        }
    } else if (next_idx >= 0 && (u32)next_idx < g_media.filtered_count) {
        b32 any_missing = 0;
        for (u32 tries = 0; tries < n && next_idx >= 0; ++tries) {
            u32 tid = g_media.filtered[next_idx];
            if (tid < g_media.track_count && !g_media.tracks[tid].missing) {
                if (media_queue_open_track_locked(tid, MEDIA_SOURCE_LIBRARY, -1, -1.0f)) {
                    if (any_missing) media_publish_view_locked();
                    return;
                }
            }
            any_missing = 1;
            next_idx = media_step_track_idx_locked(src, cur, next_idx, n, direction, from_eof);
        }
        if (any_missing && g_media.view && !(from_eof && g_media.loop_mode == MEDIA_LOOP_OFF)) {
            cstr_fmt(g_media.view->error_text, sizeof(g_media.view->error_text),
                     "No playable songs found (library files missing on disk)");
            media_publish_view_locked();
        }
    }
}

/* ---- Background Blick-Style Audio Strength & Deadspace Auto-Crop Analyzer ---- */
void media_analyze_job(const void *raw_req, void *user_ctx) {
    (void)user_ctx;
    const MediaAnalyzeReq *req = (const MediaAnalyzeReq *)raw_req;
    if (!req || !req->full_path[0]) return;

    TrackWave w;
    MemoryZero(&w, sizeof(w));
    f32 auto_cs = 0.0f;
    f32 auto_ce = 0.0f;
    b32 ok = media_codec_analyze_ex2(req->full_path, req->format, req->soundfont_path,
                                     w.peak, w.rms, w.freq, MEDIA_WAVE_BINS,
                                     MEDIA_AUTO_RMS_THRESH, MEDIA_AUTO_MARGIN_SEC,
                                     MEDIA_AUTO_MIN_SILENCE, &w.thresh_u8, &auto_cs, &auto_ce,
                                     &g_media.analyze_gen, req->gen);
    if (!ok) {
        /* If an explicit Auto-Crop paused playback while analyzing and failed/cancelled,
         * resume cleanly so playback is never stranded paused. */
        os_mutex_lock(g_media.mu);
        if (!__atomic_load_n(&g_media.stopping, __ATOMIC_ACQUIRE) &&
            g_media.auto_crop_pending &&
            __atomic_load_n(&g_media.analyze_gen, __ATOMIC_ACQUIRE) == req->gen) {
            b32 resume = g_media.auto_crop_resume_playing;
            g_media.auto_crop_pending = 0;
            g_media.auto_crop_resume_playing = 0;
            if (resume && g_media.view && g_media.view->has_track) {
                media_queue_pause_locked(0);
                media_publish_view_locked();
            }
        }
        os_mutex_unlock(g_media.mu);
        return;
    }

    os_mutex_lock(g_media.mu);
    if (__atomic_load_n(&g_media.stopping, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&g_media.analyze_gen, __ATOMIC_ACQUIRE) != req->gen) {
        os_mutex_unlock(g_media.mu);
        return;
    }
    i32 tid = media_resolve_track_id_locked(req->relpath, req->content_hash, NULL);
    if (tid >= 0 && (u32)tid < g_media.track_count) {
        TrackItem *t = &g_media.tracks[tid];
        t->auto_crop_start = auto_cs;
        t->auto_crop_end = auto_ce;
        t->auto_analyzed = 2;
        if (!t->wave) t->wave = (TrackWave *)os_mem_alloc(sizeof(TrackWave));
        if (t->wave) *t->wave = w;

        if (g_media.active_track_id == tid && g_media.view) {
            g_media.active_norm_gain = media_compute_norm_gain(t->wave);
            g_media.cmd_mask |= MEDIA_CMD_BIT_VOLUME;
            os_cond_signal(g_media.cv);
            MemoryCopy(g_media.view->wave_peak, w.peak, MEDIA_WAVE_BINS);
            MemoryCopy(g_media.view->wave_rms,  w.rms,  MEDIA_WAVE_BINS);
            MemoryCopy(g_media.view->wave_freq, w.freq, MEDIA_WAVE_BINS);
            g_media.view->wave_thresh_u8 = w.thresh_u8;
            g_media.view->wave_track_hash = t->content_hash;
            g_media.view->wave_ready = 1;

            b32 was_explicit_auto = g_media.auto_crop_pending;
            b32 resume_after = g_media.auto_crop_resume_playing;
            g_media.auto_crop_pending = 0;
            g_media.auto_crop_resume_playing = 0;

            /* Only apply automatic crop if user has neither manually cropped nor cleared crop. */
            if (!media_find_crop_locked(t->relpath, t->content_hash)) {
                f32 cs = 0.0f, ce = 0.0f;
                b32 is_auto = 0;
                media_effective_track_duration_locked((u32)tid, &cs, &ce, NULL, &is_auto);
                /* Explicit Auto-Crop uses exact clamp (is_auto=0 on cmd); background analysis
                 * uses tolerance-guarded auto update so active playback never stutters. */
                media_apply_crop_cmd_locked(cs, ce, is_auto);
                if (was_explicit_auto) {
                    g_media.cmd_crop_is_auto = 0;
                }
            }
            if (was_explicit_auto && resume_after && g_media.view->has_track) {
                media_queue_pause_locked(0);
            }
        }
        media_publish_view_locked();
    }
    os_mutex_unlock(g_media.mu);
}

/* ---- ReplayGain-Style Smooth Loudness Normalization (zero libc math) ---- */
static f64 media_sqrt_f64(f64 x) {
    if (x <= 0.0) return 0.0;
    f64 r = (x > 1.0) ? x : 1.0;
    for (int i = 0; i < 12; ++i) {
        r = 0.5 * (r + x / r);
    }
    return r;
}

/* Invert amp_to_u8_curved (norm^0.72) using exponent 1 + 1/4 + 1/8 + 1/64 = 1.390625
 * (matches 1/0.72 = 1.388889 within <0.2% with zero libm dependency). */
static f32 media_wave_u8_to_lin(u8 v) {
    if (v == 0u) return 0.0f;
    if (v >= 255u) return 1.0f;
    f64 x = (f64)v * (1.0 / 255.0);
    f64 s1 = media_sqrt_f64(x);  /* x^(1/2)  */
    f64 s2 = media_sqrt_f64(s1); /* x^(1/4)  */
    f64 s3 = media_sqrt_f64(s2); /* x^(1/8)  */
    f64 s4 = media_sqrt_f64(s3); /* x^(1/16) */
    f64 s5 = media_sqrt_f64(s4); /* x^(1/32) */
    f64 s6 = media_sqrt_f64(s5); /* x^(1/64) */
    return (f32)(x * s2 * s3 * s6);
}

f32 media_compute_norm_gain(const TrackWave *w) {
    if (!w) return 1.0f;
    f32 est_peak = 1.0f;
    if (w->thresh_u8 > 8u) {
        f32 thresh_norm = media_wave_u8_to_lin(w->thresh_u8);
        if (thresh_norm > 1e-4f) {
            est_peak = clamp_f32(0.05f, MEDIA_AUTO_RMS_THRESH / thresh_norm, 1.0f);
        }
    }

    u8 max_peak_u8 = 0u;
    f64 rms_sq_sum = 0.0;
    u32 active_bins = 0u;
    u8 gate_u8 = w->thresh_u8 > 2u ? w->thresh_u8 : 2u;
    for (u32 b = 0u; b < MEDIA_WAVE_BINS; ++b) {
        if (w->peak[b] > max_peak_u8) max_peak_u8 = w->peak[b];
        if (w->rms[b] > gate_u8) {
            f32 rms_lin = (media_wave_u8_to_lin(w->rms[b]) * (1.0f / 1.35f)) * est_peak;
            rms_sq_sum += (f64)rms_lin * (f64)rms_lin;
            active_bins++;
        }
    }
    if (active_bins == 0u || max_peak_u8 == 0u) return 1.0f;

    f32 track_rms = (f32)media_sqrt_f64(rms_sq_sum / (f64)active_bins);
    f32 max_peak = media_wave_u8_to_lin(max_peak_u8) * est_peak;
    if (track_rms < 1e-4f || max_peak < 1e-4f) return 1.0f;

    f32 gain = clamp_f32(MEDIA_NORM_GAIN_MIN, MEDIA_NORM_TARGET_RMS / track_rms, MEDIA_NORM_GAIN_MAX);
    if (gain * max_peak > MEDIA_NORM_PEAK_CEIL) {
        gain = MEDIA_NORM_PEAK_CEIL / max_peak;
    }
    return gain;
}

/* ---- Dedicated Low-Latency Streaming Audio Playback Thread ---- */
/* Perceptual cubic volume curve (v^3, matching PipeWire/PulseAudio/CoreAudio):
 * 100% = 0 dB, 70% = -9.3 dB, 50% = -18.1 dB, 35% = -27.3 dB, 10% = -60 dB, 0% = silence. */
static f32 media_volume_to_gain(f32 vol, b32 muted) {
    if (muted) return 0.0f;
    f32 v = clamp_f32(0.0f, vol, 1.0f);
    return v * v * v;
}

/* Terminal for this playback worker. Keep the diagnostic across rescans and track changes. */
void media_audio_failed_locked(const char *stage) {
    MediaView *v = g_media.view;
    if (v->audio_output == MEDIA_AUDIO_UNAVAILABLE) return;
    v->audio_output = MEDIA_AUDIO_UNAVAILABLE;
    v->playing = 0;
    v->paused = v->has_track;
    g_media.cmd_mask = 0;
    g_media.auto_crop_resume_playing = 0;
    os_stderr_fmt("media: %s (%s)\n", MEDIA_AUDIO_UNAVAILABLE_TEXT, stage);
    media_bump_view_rev();
}

/* A request finishes only after all pending control messages and samples settle. */
b32 media_clock_step(u32 frames, b32 reset, u64 *total, b32 *paused, b32 *playing, u64 *position) {
    if (!g_media.virtual_clock || !g_media.mu || !g_media.clock_done) return 0;
    os_mutex_lock(g_media.mu);
    g_media.clock_credit = frames;
    g_media.clock_idle = 0;
    os_cond_signal(g_media.cv);
    u64 deadline = os_now_ns() + 2000000000ull;
    for (i32 i = 0; i < 2000 && os_now_ns() < deadline; i++) {
        if (g_media.stopping || g_media.view->audio_output == MEDIA_AUDIO_UNAVAILABLE) break;
        if (g_media.clock_idle && !g_media.cmd_mask) {
            if (reset) g_media.clock_frames = 0;
            *total = g_media.clock_frames;
            *position = (u64)(g_media.view->position_sec * 48000.0 + 0.5);
            *paused = g_media.view->paused;
            *playing = g_media.view->playing;
            os_mutex_unlock(g_media.mu);
            return 1;
        }
        u64 now = os_now_ns();
        if (now >= deadline) break;
        u32 ms = (u32)((deadline - now + 999999) / 1000000);
        if (!os_cond_wait_ms(g_media.clock_done, g_media.mu, ms)) break;
    }
    g_media.clock_credit = 0;
    os_mutex_unlock(g_media.mu);
    return 0;
}

void media_playback_thread(void *arg) {
    (void)arg;
    AudioStream *stream = audio_stream_open(g_media.headless);
    b32 audio_offline = stream ? 0 : 1;
    u64 next_open_retry_ns = os_now_ns() + 1000000000ull;
    os_mutex_lock(g_media.mu);
    if (stream) {
        g_media.view->audio_output = audio_stream_is_headless(stream) ? MEDIA_AUDIO_HEADLESS : MEDIA_AUDIO_REAL;
        media_bump_view_rev();
    } else {
        media_audio_failed_locked("open");
    }
    os_mutex_unlock(g_media.mu);
    MediaDecoder *dec = NULL;
    f32 chunk[MEDIA_CHUNK_FRAMES * 2];

    b32 is_playing = 0;
    b32 is_paused = 0;
    f32 cur_dur = 0.0f;
    f32 crop_start = 0.0f;
    f32 crop_end = 0.0f;
    f32 vol = 0.65f;
    b32 muted = 0;
    b32 normalize = 0;
    f32 norm_gain = 1.0f;
    f32 cur_gain = media_volume_to_gain(vol, muted);
    u64 last_pos_bump_ns = 0;
    u64 track_decoded_frames = 0u;
    i32 fade_in_pos = 0;
    i32 fade_in_len = 0;

    for (;;) {
        if (!stream && !__atomic_load_n(&g_media.stopping, __ATOMIC_ACQUIRE) &&
            os_now_ns() >= next_open_retry_ns) {
            stream = audio_stream_open(g_media.headless);
            next_open_retry_ns = os_now_ns() + 1000000000ull;
            if (stream) {
                audio_offline = 0;
                os_mutex_lock(g_media.mu);
                g_media.view->audio_output = audio_stream_is_headless(stream) ? MEDIA_AUDIO_HEADLESS : MEDIA_AUDIO_REAL;
                os_mutex_unlock(g_media.mu);
                media_bump_view_rev();
            }
        }
        os_mutex_lock(g_media.mu);
        i32 limit = MEDIA_CHUNK_FRAMES;
        while (!g_media.stopping && !g_media.cmd_mask) {
            b32 ready = stream && is_playing && !is_paused && dec;
            if (g_media.virtual_clock) {
                if (ready && g_media.clock_credit) break;
                g_media.clock_credit = 0;
                g_media.clock_idle = 1;
                os_cond_signal(g_media.clock_done);
            } else if (ready) {
                break;
            }
            if (!stream) {
                os_cond_wait_ms(g_media.cv, g_media.mu, 1000u);
                break;
            }
            os_cond_wait(g_media.cv, g_media.mu);
        }
        if (g_media.stopping) {
            os_mutex_unlock(g_media.mu);
            break;
        }
        if (!g_media.cmd_mask && !(stream && is_playing && !is_paused && dec)) {
            os_mutex_unlock(g_media.mu);
            continue;
        }
        if (g_media.virtual_clock) {
            g_media.clock_idle = 0;
            limit = Min(limit, (i32)g_media.clock_credit);
        }
        u32 mask = g_media.cmd_mask;
        g_media.cmd_mask = 0u;
        char open_full[OS_PATH_MAX];
        char open_rel[MEDIA_PATH_MAX];
        char open_name[MEDIA_NAME_MAX];
        char open_sf[MEDIA_PATH_MAX];
        open_sf[0] = '\0';
        u64 open_hash = 0;
        u8 open_fmt = MEDIA_FMT_UNKNOWN;
        f32 arg_open_start = 0.0f, arg_seek = 0.0f, arg_cs = 0.0f, arg_ce = 0.0f;
        b32 arg_paused = 0;
        b32 arg_probe_head = 0;
        b32 arg_crop_is_auto = 0;
        if (mask & MEDIA_CMD_BIT_OPEN) {
            s8_copy_z(s8_from_cstr(g_media.cmd_full_path), open_full, sizeof(open_full));
            s8_copy_z(s8_from_cstr(g_media.cmd_relpath), open_rel, sizeof(open_rel));
            s8_copy_z(s8_from_cstr(g_media.cmd_name), open_name, sizeof(open_name));
            s8_copy_z(s8_from_cstr(g_media.cmd_soundfont_path), open_sf, sizeof(open_sf));
            open_hash = g_media.cmd_hash;
            open_fmt = g_media.cmd_fmt;
            arg_open_start = g_media.cmd_open_start_sec;
            arg_cs = g_media.cmd_crop_start;
            arg_ce = g_media.cmd_crop_end;
            arg_probe_head = g_media.cmd_probe_auto_head;
        }
        if (mask & MEDIA_CMD_BIT_CROP) {
            arg_cs = g_media.cmd_crop_start;
            arg_ce = g_media.cmd_crop_end;
            arg_crop_is_auto = g_media.cmd_crop_is_auto;
        }
        if (mask & MEDIA_CMD_BIT_SEEK) arg_seek = g_media.cmd_seek_sec;
        if (mask & MEDIA_CMD_BIT_PAUSE) arg_paused = g_media.cmd_paused;
        vol = g_media.volume;
        muted = g_media.muted;
        normalize = g_media.normalize;
        norm_gain = normalize ? g_media.active_norm_gain : 1.0f;
        os_mutex_unlock(g_media.mu);

        if (mask & MEDIA_CMD_BIT_STOP) {
            if (stream) audio_stream_stop(stream);
            if (dec) {
                media_codec_close(dec);
                dec = NULL;
            }
            media_codec_clear_soundfont_cache();
            is_playing = 0;
            is_paused = 0;
            norm_gain = 1.0f;
            track_decoded_frames = 0u;
            b32 superseded = 0;
            os_mutex_lock(g_media.mu);
            superseded = (g_media.cmd_mask & (MEDIA_CMD_BIT_OPEN | MEDIA_CMD_BIT_STOP)) != 0u;
            if (!superseded) {
                g_media.active_norm_gain = 1.0f;
                g_media.active_soundfont_path[0] = '\0';
                g_media.view->has_track = 0;
                g_media.view->playing = 0;
                g_media.view->paused = 0;
                g_media.view->position_sec = 0.0f;
                g_media.view->track_format = MEDIA_FMT_UNKNOWN;
            }
            os_mutex_unlock(g_media.mu);
            if (!superseded) media_bump_view_rev();
        }
        if (mask & MEDIA_CMD_BIT_OPEN) {
            /* Stop stream BEFORE open+seek so PulseAudio stays silent & corked while
             * decoding/seeking to crop_start, then prepare + fade-in cleanly. */
            if (stream) audio_stream_stop(stream);
            if (dec) {
                media_codec_close(dec);
                dec = NULL;
            }
            track_decoded_frames = 0u;
            if (open_fmt != MEDIA_FMT_MIDI || !open_sf[0]) {
                media_codec_clear_soundfont_cache();
            }
            f32 dur = 0.0f;
            u32 sr = 48000u;
            b32 used_sf2 = 0;
            dec = media_codec_open_ex(open_full, open_fmt, open_sf, &dur, &sr, &used_sf2);
            if (!dec) {
                is_playing = 0;
                is_paused = 0;
                cur_dur = 0.0f;
                norm_gain = 1.0f;
                OsStat fst;
                b32 file_gone = (!os_stat(open_full, &fst) || !fst.exists || !fst.is_file) ? 1 : 0;
                os_mutex_lock(g_media.mu);
                b32 superseded = (g_media.cmd_mask & (MEDIA_CMD_BIT_OPEN | MEDIA_CMD_BIT_STOP)) != 0u;
                if (file_gone) {
                    i32 tid = media_resolve_track_id_locked(open_rel, open_hash, NULL);
                    if (tid >= 0 && (u32)tid < g_media.track_count) {
                        g_media.tracks[tid].missing = 1u;
                    }
                }
                if (!superseded) {
                    g_media.active_norm_gain = 1.0f;
                    g_media.view->has_track = 0;
                    g_media.view->playing = 0;
                    g_media.view->paused = 0;
                    if (file_gone) {
                        cstr_fmt(g_media.view->error_text, sizeof(g_media.view->error_text),
                                 "File not found: %s", open_full);
                    } else {
                        cstr_fmt(g_media.view->error_text, sizeof(g_media.view->error_text),
                                 "Cannot decode audio file: %s", open_rel);
                    }
                    media_publish_view_locked();
                }
                os_mutex_unlock(g_media.mu);
            } else {
                cur_dur = dur;
                b32 probed_auto = 0;
                b32 ran_head_probe = 0;
                if (arg_probe_head && arg_cs <= 0.01f) {
                    f32 head_trim = 0.0f;
                    ran_head_probe = 1;
                    /* Probe directly on the open decoder while stream is stopped (zero double-open,
                     * zero audio output during head auto-crop). */
                    if (media_codec_find_lead_silence_on(dec,
                                                         MEDIA_AUTO_RMS_THRESH, MEDIA_AUTO_MARGIN_SEC,
                                                         MEDIA_AUTO_MIN_SILENCE, &head_trim) &&
                        head_trim > 0.01f) {
                        arg_cs = head_trim;
                        arg_open_start = head_trim;
                        probed_auto = 1;
                    }
                }
                crop_start = clamp_f32(0.0f, arg_cs, Max(0.0f, cur_dur - 0.05f));
                crop_end = (arg_ce > crop_start + 0.05f && arg_ce <= cur_dur) ? arg_ce : 0.0f;
                f32 eff_end = (crop_end > 0.0f) ? crop_end : cur_dur;
                f32 start_pos = clamp_f32(crop_start, arg_open_start, eff_end);
                if (start_pos > 0.001f || ran_head_probe) {
                    media_codec_seek_sec(dec, start_pos);
                }
                b32 open_paused = ((mask & MEDIA_CMD_BIT_PAUSE) && arg_paused) ? 1 : 0;
                if (!open_paused) {
                    audio_stream_prepare(stream);
                    fade_in_pos = 0;
                    fade_in_len = 288; /* 6ms smooth ramp at 48kHz (zero click on mid-song crop) */
                }
                is_playing = 1;
                is_paused = open_paused;
                os_mutex_lock(g_media.mu);
                /* Do not clobber MediaView if a newer OPEN or STOP was queued while decoding header. */
                b32 superseded = (g_media.cmd_mask & (MEDIA_CMD_BIT_OPEN | MEDIA_CMD_BIT_STOP)) != 0u;
                if (!superseded) {
                    if (probed_auto && g_media.active_track_id >= 0 &&
                        (u32)g_media.active_track_id < g_media.track_count &&
                        g_media.tracks[g_media.active_track_id].content_hash == open_hash &&
                        g_media.tracks[g_media.active_track_id].auto_analyzed == 0) {
                        g_media.tracks[g_media.active_track_id].auto_crop_start = crop_start;
                        g_media.tracks[g_media.active_track_id].auto_analyzed = 1;
                    }
                    g_media.view->has_track = 1;
                    g_media.view->playing = open_paused ? 0 : 1;
                    g_media.view->paused = open_paused;
                    g_media.view->duration_sec = cur_dur;
                    if (!(g_media.cmd_mask & MEDIA_CMD_BIT_SEEK)) {
                        g_media.view->position_sec = start_pos;
                    }
                    if (!(g_media.cmd_mask & MEDIA_CMD_BIT_CROP)) {
                        g_media.view->crop_start_sec = crop_start;
                        g_media.view->crop_end_sec = crop_end;
                        if (probed_auto) g_media.view->crop_is_auto = 1;
                    }
                    g_media.view->track_hash = open_hash;
                    s8_copy_z(s8_from_cstr(open_rel), g_media.view->track_relpath, sizeof(g_media.view->track_relpath));
                    s8_copy_z(s8_from_cstr(open_name), g_media.view->track_name, sizeof(g_media.view->track_name));
                    if (open_fmt == MEDIA_FMT_MIDI && open_sf[0] && !used_sf2) {
                        s8_copy_z(s8_lit("SoundFont failed to load (using OPL3 FM fallback)"),
                                  g_media.view->error_text, sizeof(g_media.view->error_text));
                    } else {
                        g_media.view->error_text[0] = '\0';
                    }
                }
                os_mutex_unlock(g_media.mu);
                if (!superseded) {
                    media_bump_view_rev();
                } else {
                    audio_stream_stop(stream);
                    continue;
                }
            }
        }
        if ((mask & MEDIA_CMD_BIT_CROP) && !(mask & MEDIA_CMD_BIT_OPEN)) {
            crop_start = clamp_f32(0.0f, arg_cs, Max(0.0f, cur_dur - 0.05f));
            crop_end = (arg_ce > crop_start + 0.05f && arg_ce <= cur_dur) ? arg_ce : 0.0f;
            if (dec) {
                f32 pos = media_codec_position_sec(dec);
                f32 eff_end = (crop_end > crop_start + 0.05f) ? crop_end : cur_dur;
                /* Background auto-crop arrival tolerates small codec seek-granularity jitter so
                 * already-playing audio never stutters on an identical or near-identical head trim. */
                f32 head_tol = arg_crop_is_auto ? 0.12f : 0.0f;
                f32 tail_tol = arg_crop_is_auto ? 0.05f : 0.0f;
                b32 out_of_bounds = (pos + head_tol < crop_start) || (pos > eff_end + tail_tol);
                if (out_of_bounds) {
                    f32 next_pos = clamp_f32(crop_start, pos, eff_end);
                    audio_stream_stop(stream);
                    media_codec_seek_sec(dec, next_pos);
                    if (is_playing && !is_paused && !((mask & MEDIA_CMD_BIT_PAUSE) && arg_paused)) {
                        audio_stream_prepare(stream);
                        fade_in_pos = 0;
                        fade_in_len = 288;
                    }
                    pos = next_pos;
                }
                os_mutex_lock(g_media.mu);
                if (!(g_media.cmd_mask & (MEDIA_CMD_BIT_OPEN | MEDIA_CMD_BIT_STOP | MEDIA_CMD_BIT_CROP))) {
                    if (!(g_media.cmd_mask & MEDIA_CMD_BIT_SEEK)) {
                        g_media.view->position_sec = pos;
                    }
                    g_media.view->crop_start_sec = crop_start;
                    g_media.view->crop_end_sec = crop_end;
                }
                os_mutex_unlock(g_media.mu);
                media_bump_view_rev();
            }
        }
        if ((mask & MEDIA_CMD_BIT_SEEK) && dec) {
            f32 eff_end = (crop_end > crop_start + 0.05f) ? crop_end : cur_dur;
            f32 clamped = clamp_f32(crop_start, arg_seek, eff_end);
            audio_stream_stop(stream);
            media_codec_seek_sec(dec, clamped);
            if (is_playing && !is_paused) {
                audio_stream_prepare(stream);
                fade_in_pos = 0;
                fade_in_len = 288;
            }
            os_mutex_lock(g_media.mu);
            if (!(g_media.cmd_mask & (MEDIA_CMD_BIT_OPEN | MEDIA_CMD_BIT_STOP | MEDIA_CMD_BIT_SEEK))) {
                g_media.view->position_sec = clamped;
            }
            os_mutex_unlock(g_media.mu);
            media_bump_view_rev();
        }
        if ((mask & MEDIA_CMD_BIT_PAUSE) && !(mask & MEDIA_CMD_BIT_OPEN)) {
            b32 was_paused = is_paused;
            is_paused = arg_paused ? 1 : 0;
            if (is_paused) {
                if (stream) audio_stream_stop(stream);
            } else if (was_paused && dec && is_playing && stream) {
                audio_stream_prepare(stream);
                fade_in_pos = 0;
                fade_in_len = 192;
            }
            b32 superseded = 0;
            os_mutex_lock(g_media.mu);
            superseded = (g_media.cmd_mask & (MEDIA_CMD_BIT_OPEN | MEDIA_CMD_BIT_STOP | MEDIA_CMD_BIT_PAUSE)) != 0u;
            if (!superseded) {
                g_media.view->paused = is_paused;
                g_media.view->playing = (dec != NULL && is_playing && !is_paused) ? 1 : 0;
            }
            os_mutex_unlock(g_media.mu);
            if (!superseded) media_bump_view_rev();
        }
        if (mask & MEDIA_CMD_BIT_VOLUME) {
            b32 superseded = 0;
            os_mutex_lock(g_media.mu);
            superseded = (g_media.cmd_mask & MEDIA_CMD_BIT_VOLUME) != 0u;
            if (!superseded) {
                g_media.view->volume = vol;
                g_media.view->muted = muted;
            }
            os_mutex_unlock(g_media.mu);
            if (!superseded) media_bump_view_rev();
        }

        if (stream && limit && dec && is_playing && !is_paused) {
            f32 pos_before = media_codec_position_sec(dec);
            i32 got = media_codec_read_48k_stereo(dec, chunk, limit);
            f32 pos = media_codec_position_sec(dec);
            f32 eff_end = (crop_end > crop_start + 0.05f) ? crop_end : cur_dur;
            int hit_end = (got <= 0) || (eff_end > 0.0f && pos >= eff_end - 0.005f);

            if (got > 0) {
                /* Never bleed audio past crop_end: trim final chunk to exact boundary + smooth fade-out. */
                if (hit_end && eff_end > 0.0f && pos_before < eff_end) {
                    i32 allow = (i32)((eff_end - pos_before) * 48000.0f + 0.5f);
                    if (allow < 0) allow = 0;
                    if (allow < got) got = allow;
                } else if (hit_end && eff_end > 0.0f && pos_before >= eff_end) {
                    got = 0;
                }
                f32 target_gain = media_volume_to_gain(vol, muted) * norm_gain;
                i32 fade_out_len = (hit_end && got > 0) ? Min(got, 288) : 0;
                for (i32 i = 0; i < got; ++i) {
                    f32 dg = target_gain - cur_gain;
                    if (dg > 1e-5f || dg < -1e-5f) cur_gain += dg * 0.006f;
                    else cur_gain = target_gain;
                    f32 env = cur_gain;
                    if (fade_in_pos < fade_in_len) {
                        env *= (f32)(fade_in_pos + 1) / (f32)fade_in_len;
                        fade_in_pos++;
                    }
                    if (fade_out_len > 0 && i >= got - fade_out_len) {
                        env *= (f32)(got - i) / (f32)fade_out_len;
                    }
                    f32 ol = chunk[i * 2 + 0] * env;
                    f32 or_s = chunk[i * 2 + 1] * env;
                    if (!(ol >= -1e6f && ol <= 1e6f)) ol = 0.0f;
                    if (!(or_s >= -1e6f && or_s <= 1e6f)) or_s = 0.0f;
                    chunk[i * 2 + 0] = clamp_f32(-1.0f, ol, 1.0f);
                    chunk[i * 2 + 1] = clamp_f32(-1.0f, or_s, 1.0f);
                }
                if (got > 0) {
                    track_decoded_frames += (u64)got;
                    i32 wr = audio_stream_write(stream, chunk, got);
                    if (wr < 0) {
                        if (!audio_offline) {
                            audio_offline = 1;
                            os_mutex_lock(g_media.mu);
                            g_media.view->audio_output = MEDIA_AUDIO_UNAVAILABLE;
                            os_stderr_fmt("media: %s (write)\n", MEDIA_AUDIO_UNAVAILABLE_TEXT);
                            os_mutex_unlock(g_media.mu);
                            media_bump_view_rev();
                        }
                    } else if (audio_offline) {
                        audio_offline = 0;
                        os_mutex_lock(g_media.mu);
                        g_media.view->audio_output = audio_stream_is_headless(stream) ? MEDIA_AUDIO_HEADLESS : MEDIA_AUDIO_REAL;
                        os_mutex_unlock(g_media.mu);
                        media_bump_view_rev();
                    }
                }
            }

            b32 close_empty_dec = 0;
            os_mutex_lock(g_media.mu);
            if (g_media.virtual_clock) {
                u32 consumed = got > 0 ? (u32)got : 0;
                g_media.clock_frames += consumed;
                g_media.clock_credit -= Min(consumed, g_media.clock_credit);
                if (!consumed) g_media.clock_credit = 0;
            }
            if (track_decoded_frames > 0u) {
                g_empty_streak = 0u;
            }
            /* Do not clobber a freshly queued open/seek/stop/crop with a pre-command position. */
            if (!(g_media.cmd_mask & (MEDIA_CMD_BIT_OPEN | MEDIA_CMD_BIT_SEEK |
                                      MEDIA_CMD_BIT_STOP | MEDIA_CMD_BIT_CROP))) {
                g_media.view->position_sec = hit_end ? eff_end : pos;
                if (hit_end) {
                    is_playing = 0;
                    g_media.view->playing = 0;
                    if (track_decoded_frames == 0u) {
                        g_empty_streak++;
                        u32 active_count = (g_media.play_source == MEDIA_SOURCE_PLAYLIST)
                            ? g_media.playlist_count
                            : (g_media.play_source == MEDIA_SOURCE_LIBRARY)
                            ? g_media.filtered_count : 1u;
                        u32 streak_cap = Min(Max(1u, active_count), 16u);
                        if (g_media.loop_mode == MEDIA_LOOP_ONE || g_empty_streak >= streak_cap) {
                            is_paused = 0;
                            g_media.view->paused = 0;
                            close_empty_dec = 1;
                            cstr_fmt(g_media.view->error_text, sizeof(g_media.view->error_text),
                                     "Stopped: audio file contains no playable samples");
                        } else {
                            media_advance_track_locked(+1, 1);
                            g_media.eof_advanced = 1;
                        }
                    } else {
                        g_empty_streak = 0u;
                        media_advance_track_locked(+1, 1);
                        g_media.eof_advanced = 1;
                        media_persist_state_locked();
                    }
                }
            }
            os_mutex_unlock(g_media.mu);
            if (close_empty_dec && dec) {
                media_codec_close(dec);
                dec = NULL;
            }
            /* Structural changes (track end) wake UI immediately; steady playhead ticks pace at ~6 Hz
             * so untouched playback doesn't burn 60-144 FPS OpenGL/DWM CPU. */
            u64 now_ns = os_now_ns();
            if (hit_end || (now_ns - last_pos_bump_ns) >= 160000000ull) {
                last_pos_bump_ns = now_ns;
                media_bump_view_rev_ex(hit_end ? 1 : 0);
            }
        }
    }

    if (dec) media_codec_close(dec);
    if (stream) audio_stream_close(stream);
}

u8 media_resolve_removed_playing_locked(i32 removed_idx, b32 was_paused) {
    if (g_media.play_source != MEDIA_SOURCE_PLAYLIST) return MEDIA_SNAP_STRUCTURAL;
    if (g_media.playlist_count > 0u) {
        i32 next_idx = -1;
        if (g_media.shuffle) {
            media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, -1, 0);
            if (g_media.shuffle_order && g_media.shuffle_len > 0u) {
                next_idx = (i32)g_media.shuffle_order[0];
            }
        } else {
            next_idx = (removed_idx >= 0 && (u32)removed_idx < g_media.playlist_count)
                     ? removed_idx : 0;
        }
        for (u32 tries = 0; tries < g_media.playlist_count && next_idx >= 0; ++tries) {
            i32 tid = g_media.playlist[next_idx].track_id;
            if (tid >= 0 && (u32)tid < g_media.track_count) {
                media_queue_open_track_locked((u32)tid, MEDIA_SOURCE_PLAYLIST, next_idx, -1.0f);
                if (was_paused && g_media.view) {
                    g_media.cmd_paused = 1;
                    g_media.cmd_mask |= MEDIA_CMD_BIT_PAUSE;
                    g_media.view->paused = 1;
                    g_media.view->playing = 0;
                }
                if (g_media.shuffle) {
                    media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, next_idx, 1);
                }
                return MEDIA_SNAP_PLAYBACK;
            }
            next_idx = (i32)(((u32)next_idx + 1u) % g_media.playlist_count);
        }
    }
    /* No playable tracks left in playlist: keep playing active song seamlessly in Library. */
    if (g_media.active_track_id >= 0 && (u32)g_media.active_track_id < g_media.track_count &&
        g_media.view && g_media.view->has_track) {
        g_media.play_source = MEDIA_SOURCE_LIBRARY;
        g_media.playlist_playing_idx = -1;
        if (g_media.shuffle) {
            media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, media_active_library_filtered_idx_locked(), 1);
        }
    } else {
        g_media.play_source = MEDIA_SOURCE_NONE;
        g_media.playlist_playing_idx = -1;
    }
    return MEDIA_SNAP_STRUCTURAL;
}

void media_play_library_row(u32 filtered_idx) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_empty_streak = 0u;
    g_media.restore_play_pending = 0;
    if (filtered_idx < g_media.filtered_count) {
        u32 tid = g_media.filtered[filtered_idx];
        if (g_media.undo_group_depth == 0) media_stamp_live_playback_on_current_snap_locked();
        if (media_queue_open_track_locked(tid, MEDIA_SOURCE_LIBRARY, -1, -1.0f)) {
            if (g_media.shuffle) {
                media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, (i32)filtered_idx, 1);
            }
            media_mark_mutated_locked(MEDIA_SNAP_PLAYBACK);
        } else {
            media_publish_view_locked();
        }
    }
    os_mutex_unlock(g_media.mu);
}

void media_play_playlist_row_ex(u32 pl_idx, b32 record_undo) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_empty_streak = 0u;
    g_media.restore_play_pending = 0;
    if (pl_idx < g_media.playlist_count) {
        i32 tid = g_media.playlist[pl_idx].track_id;
        if (tid >= 0 && (u32)tid < g_media.track_count) {
            if (record_undo && g_media.undo_group_depth == 0) {
                media_stamp_live_playback_on_current_snap_locked();
            }
            if (media_queue_open_track_locked((u32)tid, MEDIA_SOURCE_PLAYLIST, (i32)pl_idx, -1.0f)) {
                if (g_media.shuffle) {
                    media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, (i32)pl_idx, 1);
                }
                if (record_undo) {
                    media_mark_mutated_locked(MEDIA_SNAP_PLAYBACK);
                } else {
                    media_persist_state_locked();
                    media_publish_view_locked();
                }
            } else {
                media_publish_view_locked();
            }
        } else {
            const char *rp = g_media.playlist[pl_idx].relpath;
            char full[OS_PATH_MAX];
            if (g_media.view) {
                if (media_format_full_path(g_media.view->music_dir, rp, full, sizeof(full))) {
                    cstr_fmt(g_media.view->error_text, sizeof(g_media.view->error_text),
                             "File not found: %s", full);
                } else {
                    cstr_fmt(g_media.view->error_text, sizeof(g_media.view->error_text),
                             "File not found: %s", rp ? rp : "(unknown)");
                }
            }
            media_publish_view_locked();
        }
    }
    os_mutex_unlock(g_media.mu);
}

void media_play_playlist_row(u32 pl_idx) {
    media_play_playlist_row_ex(pl_idx, 1);
}

void media_queue_pause_locked(b32 paused) {
    if (g_media.view->audio_output == MEDIA_AUDIO_UNAVAILABLE) return;
    g_media.cmd_paused = paused ? 1 : 0;
    g_media.cmd_mask |= MEDIA_CMD_BIT_PAUSE;
    g_media.view->paused = g_media.cmd_paused;
    g_media.view->playing = media_audio_ready_locked() && !g_media.cmd_paused;
    os_cond_signal(g_media.cv);
}

void media_set_paused(b32 paused) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (g_media.view && g_media.view->has_track) {
        g_media.auto_crop_pending = 0;
        g_media.auto_crop_resume_playing = 0;
        if (g_media.undo_group_depth == 0) media_stamp_live_playback_on_current_snap_locked();
        media_queue_pause_locked(paused);
        media_mark_mutated_locked(MEDIA_SNAP_PLAYBACK);
    }
    os_mutex_unlock(g_media.mu);
}

void media_stop(void) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_empty_streak = 0u;
    g_media.restore_play_pending = 0;
    __atomic_add_fetch(&g_media.analyze_gen, 1u, __ATOMIC_ACQ_REL);
    g_media.auto_crop_pending = 0;
    g_media.auto_crop_resume_playing = 0;
    if (g_media.undo_group_depth == 0) media_stamp_live_playback_on_current_snap_locked();
    g_media.play_source = MEDIA_SOURCE_NONE;
    g_media.active_track_id = -1;
    g_media.playlist_playing_idx = -1;
    g_media.cmd_mask = MEDIA_CMD_BIT_STOP;
    g_media.view->has_track = 0;
    g_media.view->playing = 0;
    g_media.view->paused = 0;
    g_media.view->position_sec = 0.0f;
    os_cond_signal(g_media.cv);
    media_mark_mutated_locked(MEDIA_SNAP_PLAYBACK);
    os_mutex_unlock(g_media.mu);
}

void media_seek(f32 pos_sec) {
    if (!g_media.initialized || !media_f32_finite(pos_sec)) return;
    os_mutex_lock(g_media.mu);
    if (g_media.view && g_media.view->has_track) {
        g_empty_streak = 0u;
        if (g_media.undo_group_depth == 0) media_stamp_live_playback_on_current_snap_locked();
        f32 cs = g_media.view->crop_start_sec;
        f32 ce = (g_media.view->crop_end_sec > cs + 0.05f) ? g_media.view->crop_end_sec : g_media.view->duration_sec;
        f32 clamped = clamp_f32(cs, pos_sec, Max(cs, ce));
        g_media.cmd_seek_sec = clamped;
        g_media.cmd_mask |= MEDIA_CMD_BIT_SEEK;
        g_media.view->position_sec = clamped;
        os_cond_signal(g_media.cv);
        media_mark_mutated_locked(MEDIA_SNAP_PLAYBACK);
    }
    os_mutex_unlock(g_media.mu);
}

void media_to_start(void) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_empty_streak = 0u;
    b32 acted = 0;
    f32 cs = g_media.view->crop_start_sec;
    if (g_media.view->position_sec <= cs + 2.0f &&
        ((g_media.play_source == MEDIA_SOURCE_PLAYLIST && g_media.playlist_count > 1u) ||
         (g_media.play_source == MEDIA_SOURCE_LIBRARY && g_media.filtered_count > 1u))) {
        if (g_media.undo_group_depth == 0) media_stamp_live_playback_on_current_snap_locked();
        media_advance_track_locked(-1, 0);
        acted = 1;
    } else if (g_media.view->has_track) {
        if (g_media.undo_group_depth == 0) media_stamp_live_playback_on_current_snap_locked();
        g_media.cmd_seek_sec = cs;
        g_media.cmd_mask |= MEDIA_CMD_BIT_SEEK;
        g_media.view->position_sec = cs;
        os_cond_signal(g_media.cv);
        acted = 1;
    }
    if (acted) media_mark_mutated_locked(MEDIA_SNAP_PLAYBACK);
    os_mutex_unlock(g_media.mu);
}

void media_to_end(void) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_empty_streak = 0u;
    b32 acted = 0;
    if ((g_media.play_source == MEDIA_SOURCE_PLAYLIST && g_media.playlist_count > 0u) ||
        (g_media.play_source == MEDIA_SOURCE_LIBRARY && g_media.filtered_count > 0u)) {
        if (g_media.undo_group_depth == 0) media_stamp_live_playback_on_current_snap_locked();
        media_advance_track_locked(+1, 0);
        acted = 1;
    } else if (g_media.view->has_track) {
        if (g_media.undo_group_depth == 0) media_stamp_live_playback_on_current_snap_locked();
        f32 ce = (g_media.view->crop_end_sec > g_media.view->crop_start_sec + 0.05f)
            ? g_media.view->crop_end_sec : g_media.view->duration_sec;
        f32 near_end = Max(g_media.view->crop_start_sec, ce - 0.1f);
        g_media.cmd_seek_sec = near_end;
        g_media.cmd_mask |= MEDIA_CMD_BIT_SEEK;
        g_media.view->position_sec = near_end;
        os_cond_signal(g_media.cv);
        acted = 1;
    }
    if (acted) media_mark_mutated_locked(MEDIA_SNAP_PLAYBACK);
    os_mutex_unlock(g_media.mu);
}

void media_set_loop(u32 loop_mode) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_media.loop_mode = Min(loop_mode, 2u);
    media_persist_state_locked();
    media_publish_view_locked();
    os_mutex_unlock(g_media.mu);
}

void media_set_shuffle(b32 shuffle) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_media.shuffle = shuffle ? 1 : 0;
    if (g_media.shuffle) {
        if (g_media.play_source == MEDIA_SOURCE_LIBRARY) {
            media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, media_active_library_filtered_idx_locked(), 1);
        } else {
            media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, g_media.playlist_playing_idx, 1);
        }
    }
    media_persist_state_locked();
    media_publish_view_locked();
    os_mutex_unlock(g_media.mu);
}

void media_set_volume(f32 volume, b32 muted) {
    if (!g_media.initialized || !media_f32_finite(volume)) return;
    os_mutex_lock(g_media.mu);
    g_media.volume = clamp_f32(0.0f, volume, 1.0f);
    g_media.muted = muted ? 1 : 0;
    g_media.cmd_mask |= MEDIA_CMD_BIT_VOLUME;
    g_media.view->volume = g_media.volume;
    g_media.view->muted = g_media.muted;
    media_persist_state_locked();
    os_cond_signal(g_media.cv);
    os_mutex_unlock(g_media.mu);
    media_bump_view_rev();
}

void media_set_crop(f32 crop_start_sec, f32 crop_end_sec, b32 record_undo) {
    if (!g_media.initialized) return;
    if (!media_f32_finite(crop_start_sec) || !media_f32_finite(crop_end_sec)) return;
    os_mutex_lock(g_media.mu);
    if (g_media.active_track_id >= 0 && (u32)g_media.active_track_id < g_media.track_count) {
        g_media.auto_crop_pending = 0;
        g_media.auto_crop_resume_playing = 0;
        const TrackItem *t = &g_media.tracks[g_media.active_track_id];
        f32 vdur = (media_f32_finite(g_media.view->duration_sec) && g_media.view->duration_sec > 0.0f)
            ? g_media.view->duration_sec : 0.0f;
        f32 tdur = (media_f32_finite(t->duration_sec) && t->duration_sec > 0.0f)
            ? t->duration_sec : 0.0f;
        f32 dur = vdur > 0.0f ? vdur : tdur;
        f32 cs = clamp_f32(0.0f, crop_start_sec, Max(0.0f, dur - 0.1f));
        f32 ce = (crop_end_sec > cs + 0.1f && crop_end_sec < dur - 0.02f) ? crop_end_sec : 0.0f;
        if (record_undo) {
            u8 cleared = (cs <= 0.01f && ce <= 0.01f) ? 1u : 0u;
            media_upsert_crop_entry_locked(t->relpath, t->content_hash, cs, ce, cleared);
            media_apply_crop_cmd_locked(cs, ce, 0);
            media_mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
        } else {
            media_apply_crop_cmd_locked(cs, ce, 0);
            media_publish_view_locked();
        }
    }
    os_mutex_unlock(g_media.mu);
}

void media_clear_crop(void) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (g_media.active_track_id >= 0 && (u32)g_media.active_track_id < g_media.track_count) {
        g_media.auto_crop_pending = 0;
        g_media.auto_crop_resume_playing = 0;
        const TrackItem *t = &g_media.tracks[g_media.active_track_id];
        /* Record explicit cleared override so auto-crop deadspace does NOT re-apply. */
        media_upsert_crop_entry_locked(t->relpath, t->content_hash, 0.0f, 0.0f, 1u);
        media_apply_crop_cmd_locked(0.0f, 0.0f, 0);
        media_mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
    }
    os_mutex_unlock(g_media.mu);
}

void media_auto_crop(void) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (g_media.active_track_id >= 0 && (u32)g_media.active_track_id < g_media.track_count) {
        u32 tid = (u32)g_media.active_track_id;
        const TrackItem *t = &g_media.tracks[tid];
        /* Remove any manual or explicit nocrop override so automatic deadspace crop applies. */
        for (u32 i = 0; i < g_media.crop_count; ++i) {
            if ((g_media.crops[i].relpath && media_path_eq(g_media.crops[i].relpath, t->relpath)) ||
                (t->content_hash && g_media.crops[i].content_hash == t->content_hash)) {
                os_mem_free(g_media.crops[i].relpath);
                for (u32 j = i + 1u; j < g_media.crop_count; ++j) g_media.crops[j - 1u] = g_media.crops[j];
                g_media.crop_count--;
                media_sync_track_flags_locked();
                break;
            }
        }
        if (t->auto_analyzed < 2 && g_media.analyzer && g_media.view) {
            MediaAnalyzeReq areq;
            MemoryZero(&areq, sizeof(areq));
            if (media_format_full_path(g_media.view->music_dir, t->relpath,
                                       areq.full_path, sizeof(areq.full_path))) {
                u32 agen = __atomic_add_fetch(&g_media.analyze_gen, 1u, __ATOMIC_ACQ_REL);
                s8_copy_z(s8_from_cstr(t->relpath), areq.relpath, sizeof(areq.relpath));
                if (t->format == MEDIA_FMT_MIDI) {
                    char sf_eff_path[MEDIA_PATH_MAX];
                    char sf_eff_name[MEDIA_SF_NAME_MAX];
                    b32 sf_is_ov = 0;
                    b32 sf_miss = 0;
                    media_sf_resolve_for_track_locked(t->relpath, t->content_hash,
                                                      sf_eff_path, sizeof(sf_eff_path),
                                                      sf_eff_name, sizeof(sf_eff_name),
                                                      &sf_is_ov, &sf_miss, NULL, 0u);
                    s8_copy_z(s8_from_cstr(sf_eff_path), areq.soundfont_path, sizeof(areq.soundfont_path));
                }
                areq.content_hash = t->content_hash;
                areq.gen = agen;
                areq.format = t->format;
                /* Silence audio while auto-crop analyzes so zero cropped deadspace leaks to speakers. */
                g_media.auto_crop_pending = 1;
                g_media.auto_crop_resume_playing = (g_media.view->playing && !g_media.view->paused) ? 1 : 0;
                if (g_media.auto_crop_resume_playing) {
                    g_media.cmd_paused = 1;
                    g_media.cmd_mask |= MEDIA_CMD_BIT_PAUSE;
                    os_cond_signal(g_media.cv);
                }
                os_worker_submit(g_media.analyzer, &areq);
            }
            media_mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
        } else {
            f32 cs = 0.0f, ce = 0.0f;
            b32 is_auto = 0;
            media_effective_track_duration_locked(tid, &cs, &ce, NULL, &is_auto);
            media_apply_crop_cmd_locked(cs, ce, is_auto);
            g_media.cmd_crop_is_auto = 0;
            media_mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
        }
    }
    os_mutex_unlock(g_media.mu);
}

