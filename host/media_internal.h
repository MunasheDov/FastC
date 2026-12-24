#ifndef FASTC_HOST_MEDIA_INTERNAL_H
#define FASTC_HOST_MEDIA_INTERNAL_H

#include "media.h"
#include "os.h"
#include "audio/codecs_impl.h"

/* Low-latency audio stream helpers defined in host/audio.c. */
typedef struct AudioStream AudioStream;
extern AudioStream *audio_stream_open(int headless);
extern int          audio_stream_is_headless(const AudioStream *s);
extern void         audio_stream_stop(AudioStream *s);
extern void         audio_stream_prepare(AudioStream *s);
extern void         audio_stream_flush(AudioStream *s);
extern i32          audio_stream_write(AudioStream *s, const f32 *samples, i32 frames);
extern void         audio_stream_close(AudioStream *s);

_Static_assert(sizeof(MediaView) <= MEDIA_VIEW_MAP_BYTES,
               "MediaView must fit inside MEDIA_VIEW_MAP_BYTES");

enum {
    MEDIA_CHUNK_FRAMES   = 1024, /* ~21.3ms at 48kHz: halves lock/IPC churn while keeping seek/pause instant */
    MEDIA_UNDO_MAX_HIST  = 256,
    MEDIA_MAX_SCAN_DEPTH = 32,
};

#define MEDIA_AUTO_RMS_THRESH  0.008f /* ~-42 dBFS silence floor */
#define MEDIA_AUTO_MARGIN_SEC  0.35f  /* keep 0.35s breathing space before/after audio */
#define MEDIA_AUTO_MIN_SILENCE 0.60f  /* trigger auto-crop when lead/trail silence > 0.60s */

#define MEDIA_NORM_TARGET_RMS  0.16f  /* ~-16 dBFS ReplayGain-style target RMS loudness */
#define MEDIA_NORM_GAIN_MIN    0.25f  /* minimum loudness normalization multiplier (-12 dB) */
#define MEDIA_NORM_GAIN_MAX    2.50f  /* maximum loudness normalization multiplier (+8 dB) */
#define MEDIA_NORM_PEAK_CEIL   0.96f  /* peak limiter ceiling so normalized audio never clips */

/* ---- Dynamic Host-side Data Structures (zero fixed track/playlist/crop limits) ---- */

typedef struct {
    u8 peak[MEDIA_WAVE_BINS];
    u8 rms[MEDIA_WAVE_BINS];
    u8 freq[MEDIA_WAVE_BINS];
    u8 thresh_u8;
} TrackWave;

typedef struct {
    char      *name;
    char      *relpath;
    u64        relpath_hash;
    f32        duration_sec;
    u32        sample_rate;
    i64        created_sec;
    i64        modified_sec;
    i64        modified_nsec;
    u64        dev;
    u64        ino;
    u64        file_size;
    u64        content_hash;
    f32        auto_crop_start;
    f32        auto_crop_end;
    TrackWave *wave;          /* lazy-allocated per analyzed track */
    i32        crop_idx;      /* cached index into g_media.crops, or -1 */
    u8         auto_analyzed; /* 0=none, 1=head-only, 2=full wave + head/tail */
    u8         format;
    u8         meta_ready;    /* 1 if duration_sec & content_hash are populated */
    u8         in_playlist;   /* cached membership flag for O(1) viewport publish */
    u8         is_external;   /* 1 if pinned outside music_dir (relpath holds absolute path) */
    u8         missing;       /* 1 if file is currently not found at expected path */
    u16        year;          /* 4-digit tag year or 0 */
    char      *artist;        /* nullable UTF-8 Artist / Author tag */
    char      *album;         /* nullable UTF-8 Album tag */
    char      *title;         /* nullable UTF-8 Title tag */
    char      *genre;         /* nullable UTF-8 Genre tag */
    char      *extra_tags;    /* nullable packed lowercase key=value\x1f... pairs */
} TrackItem;

typedef struct {
    char *relpath;
    u64   content_hash;
    i32   track_id; /* -1 if currently not found in music_dir */
} PlaylistEntry;

typedef struct {
    char *relpath;
    u64   content_hash;
    f32   crop_start_sec;
    f32   crop_end_sec;
    u8    cleared; /* 1 = user explicitly clicked Clear Crop (suppresses auto-crop) */
} CropEntry;

typedef struct {
    char *path;
    u64   content_hash;
    u64   file_size;
} SoundFontUserEntry;

typedef struct {
    char *relpath;
    u64   content_hash;
    char *sf_ref; /* "@opl3" or absolute path to .sf2/.sf3 */
    u64   sf_hash;
    u64   sf_size;
} TrackSoundFontOverride;

typedef struct {
    char name[MEDIA_SF_NAME_MAX];
    char path[MEDIA_PATH_MAX];
    char bank_name[64];
    char author[64];
    char comment[128];
    u64  file_size;
    u64  content_hash;
    u32  preset_count;
    u16  ver_major;
    u16  ver_minor;
    u8   source;   /* MediaSfSource */
    u8   missing;  /* 1 if expected file is currently missing on disk */
    u8   priority; /* higher = preferred for Auto default */
    u8   is_sf3;   /* 1 if .sf3 or ifil major >= 3 */
} SoundFontItem;

enum {
    MEDIA_SNAP_STRUCTURAL = 0, /* playlist/crop edit: keep audio flowing if track unchanged */
    MEDIA_SNAP_PLAYBACK   = 1, /* track switch / play / pause / seek: restore playback state */
};

typedef struct {
    i32            seq_id;
    PlaylistEntry *playlist;
    u32            playlist_count;
    CropEntry     *crops;
    u32            crop_count;
    char         **ext_paths;
    u32            ext_count;
    char                   music_dir[MEDIA_PATH_MAX];
    /* SoundFont default, user-added list, and per-song overrides for unified Ctrl+Z / Ctrl+Y. */
    char                   sf_default_ref[MEDIA_PATH_MAX];
    SoundFontUserEntry    *sf_users;
    u32                    sf_user_count;
    char                 **sf_hidden;
    u32                    sf_hidden_count;
    TrackSoundFontOverride *sf_overrides;
    u32                    sf_override_count;
    /* Full playback state for unified Ctrl+Z / Ctrl+Y. */
    u32            play_source;
    i32            playlist_playing_idx;
    u64            active_hash;
    char           active_relpath[MEDIA_PATH_MAX];
    f32            position_sec;
    b32            has_track;
    b32            paused;
    u8             snap_kind;
} MediaUndoSnap;

enum {
    MEDIA_CMD_BIT_STOP   = 1u << 0,
    MEDIA_CMD_BIT_OPEN   = 1u << 1,
    MEDIA_CMD_BIT_CROP   = 1u << 2,
    MEDIA_CMD_BIT_SEEK   = 1u << 3,
    MEDIA_CMD_BIT_PAUSE  = 1u << 4,
    MEDIA_CMD_BIT_VOLUME = 1u << 5,
};

enum {
    MEDIA_SCAN_FULL         = 0,
    MEDIA_SCAN_VERIFY       = 1,
    MEDIA_SCAN_RESCAN_FORCE = 2,
};

typedef struct {
    u32  mode;
    u32  gen;
    char dir[MEDIA_PATH_MAX];
} MediaScanReq;

typedef struct {
    char full_path[OS_PATH_MAX];
    char relpath[MEDIA_PATH_MAX];
    char soundfont_path[MEDIA_PATH_MAX];
    u64  content_hash;
    u32  gen;
    u8   format;
} MediaAnalyzeReq;

/* ---- Persistent Metadata Cache Types ---- */

typedef struct {
    char *relpath;
    u64   relpath_hash;
    u64   file_size;
    i64   mtime_sec;
    f32   duration_sec;
    u32   sample_rate;
    u64   content_hash;
    u16   year;
    char *artist;
    char *album;
    char *title;
    char *genre;
    char *extra_tags;
} MetaCacheEntry;

typedef struct {
    MetaCacheEntry *entries;
    u32             count;
    u32             cap;
    i32            *ht;
    u32             ht_mask;
} MetaCache;

/* ---- Iterative Directory Traversal Helpers ---- */

typedef struct {
    char *path;
    u32   depth;
} MediaDirStackItem;

typedef struct {
    u64   dev;
    u64   ino;
    u64   hash;
    char *canon;
} MediaVisitedDir;

typedef struct {
    MediaVisitedDir *items;
    u32              count;
    u32              cap;
    i32             *ht;
    u32              ht_mask;
} MediaVisitedSet;

/* ---- Shared Host Runtime State (single definition in host/media.c) ---- */

typedef struct {
    int            initialized;
    int            headless;
    i32            shm_rw_fd;
    i32            shm_ro_fd;
    MediaView     *view;
    u32            last_seen_rev;
    u64            last_min_sig;
    char           app_name[64];

    OsAsyncWorker *scanner;
    OsAsyncWorker *verifier;
    OsAsyncWorker *analyzer;
    OsAsyncWorker *picker_worker;
    OsMutex       *mu;
    OsCond        *cv;
    OsThread      *play_thread;
    volatile i32   stopping;
    volatile u32   scan_gen;
    volatile u32   queued_scan_gen;
    volatile u32   analyze_gen;
    volatile i32   verify_inflight;
    u32            tracks_layout_gen;
    u64            last_verify_ns;
    i64            music_dir_mtime;
    i64            music_dir_mtime_nsec;
    u64            subdirs_mtime_sig;
    b32            music_dir_missing;
    i32            pl_rect_x;
    i32            pl_rect_y;
    i32            pl_rect_w;
    i32            pl_rect_h;

    /* Dynamic music library (arbitrary count) + O(1) open-addressing lookup tables. */
    TrackItem     *tracks;
    u32            track_count;
    u32            track_cap;
    char         **ext_paths;
    u32            ext_count;
    u32            ext_cap;
    i32           *rel_ht;
    u32            rel_ht_mask;
    i32           *hash_ht;
    u32            hash_ht_mask;
    u32           *filtered;
    u32            filtered_count;
    u32            filtered_cap;
    f64            library_total_sec;

    /* Dynamic persistent playlist & non-destructive crops (arbitrary count). */
    PlaylistEntry          *playlist;
    u32                     playlist_count;
    u32                     playlist_cap;
    CropEntry              *crops;
    u32                     crop_count;
    u32                     crop_cap;

    /* MIDI SoundFont catalog (auto-discovered + user-added), global default & per-song overrides. */
    SoundFontItem          *sf_catalog;
    u32                     sf_catalog_count;
    u32                     sf_catalog_cap;
    SoundFontUserEntry     *sf_users;
    u32                     sf_user_count;
    u32                     sf_user_cap;
    char                  **sf_hidden;
    u32                     sf_hidden_count;
    u32                     sf_hidden_cap;
    TrackSoundFontOverride *sf_overrides;
    u32                     sf_override_count;
    u32                     sf_override_cap;
    char                    sf_default_ref[MEDIA_PATH_MAX];
    char                    sf_auto_path[MEDIA_PATH_MAX];
    char                    sf_auto_name[MEDIA_SF_NAME_MAX];
    char                    active_soundfont_path[MEDIA_PATH_MAX];

    /* Dynamic no-repeat Fisher-Yates shuffle bag (arbitrary playlist size). */
    u32           *shuffle_order;
    u32            shuffle_len;
    u32            shuffle_pos;
    u32            shuffle_source;
    u32            shuffle_rng;

    /* Dynamic undo/redo snapshots (arbitrary playlist/crop/playback count). */
    MediaUndoSnap  undo_snaps[MEDIA_UNDO_MAX_HIST];
    i32            undo_count;
    i32            undo_cursor;
    int            undo_group_depth;
    int            undo_group_dirty;
    u8             undo_group_snap_kind;
    i32            group_removed_playing_idx;
    b32            group_removed_was_paused;
    b32            eof_advanced;
    int            state_loaded;
    b32            state_load_failed;

    /* Sort/filter/viewport & persisted column state. */
    u32            sort_col;
    b32            sort_desc;
    char           filter_query[MEDIA_QUERY_MAX];
    u32            lib_offset;
    u32            pl_offset;
    u32            col_mask;
    i32            col_date_mode;
    char           custom_col_key[MEDIA_CUSTOM_KEY_MAX];
    f32            col_widths[MEDIA_COL_COUNT];
    u32            custom_tag_key_count;
    char           custom_tag_keys[MEDIA_CUSTOM_KEYS_CAP][MEDIA_CUSTOM_KEY_MAX];

    /* Playback state & pending command to audio thread. */
    u32            play_source;
    i32            active_track_id;
    i32            playlist_playing_idx;
    u32            loop_mode;
    b32            shuffle;
    f32            volume;
    f32            font_px;
    i32            theme_id;
    b32            theme_explicit;
    char           lang_code[16];
    b32            lang_explicit;
    volatile i32   ui_minimized;
    void         (*wake_fn)(void);
    b32            normalize;
    b32            autoplay_on_launch;
    b32            show_seek_btns;
    f32            active_norm_gain;
    b32            muted;
    u32            cmd_mask;
    b32 virtual_clock;
    b32 clock_idle;
    OsCond *clock_done;
    u32 clock_credit;
    u64 clock_frames;
    char           cmd_full_path[OS_PATH_MAX];
    char           cmd_relpath[MEDIA_PATH_MAX];
    char           cmd_name[MEDIA_NAME_MAX];
    char           cmd_soundfont_path[MEDIA_PATH_MAX];
    u64            cmd_hash;
    u8             cmd_fmt;
    f32            cmd_open_start_sec;
    f32            cmd_seek_sec;
    f32            cmd_crop_start;
    f32            cmd_crop_end;
    b32            cmd_crop_is_auto;
    b32            cmd_paused;
    b32            cmd_probe_auto_head;
    b32            auto_crop_pending;
    b32            auto_crop_resume_playing;

    /* Pending playback restore loaded from state.ini (resolved once library scan completes). */
    b32            restore_play_pending;
    u32            restore_play_source;
    i32            restore_play_pl_idx;
    u64            restore_play_hash;
    char           restore_play_relpath[MEDIA_PATH_MAX];
} MediaRuntime;

extern MediaRuntime g_media;

/* ---- host/media.c ---- */
void media_bump_view_rev_ex(b32 allow_wake_minimized);
void media_bump_view_rev(void);
i32  media_default_theme_id(void);
void media_queue_pause_locked(b32 paused);
void media_audio_failed_locked(const char *stage);

static inline b32 media_audio_ready_locked(void) {
    u32 output = g_media.view->audio_output;
    return output == MEDIA_AUDIO_REAL || output == MEDIA_AUDIO_HEADLESS;
}

static inline b32 media_f32_finite(f32 x) {
    u32 bits = 0u;
    MemoryCopy(&bits, &x, sizeof(bits));
    return (bits & 0x7F800000u) != 0x7F800000u ? 1 : 0;
}

static inline b32 media_f64_finite(f64 x) {
    u64 bits = 0ULL;
    MemoryCopy(&bits, &x, sizeof(bits));
    return (bits & 0x7FF0000000000000ULL) != 0x7FF0000000000000ULL ? 1 : 0;
}
void media_publish_view_locked(void);
void media_set_toast_locked(u32 kind, const char *text, const char *badge,
                            b32 has_pos, f32 drop_x, f32 drop_y);
void media_set_theme_id(i32 theme_id);
void media_set_lang(const char *code);
void media_set_normalize(b32 enabled);

/* ---- host/media_state.c ---- */
int  media_cstr_ends_with_ci(const char *s, const char *suffix);
int  media_cstr_cmp_ci(const char *a, const char *b);
int  media_cstr_contains_ci(const char *hay, const char *needle);
i32  media_cstr_fuzzy_score(const char *hay, const char *needle);
b32  media_path_eq(const char *a, const char *b);
u64  media_path_hash(const char *s);
b32  media_path_is_abs(const char *p);
b32  media_format_full_path(const char *root, const char *relpath, char *out, usize cap);
b32  media_relpath_under_root(const char *root, const char *full, char *out_rel, usize out_cap);
const char *media_basename(const char *path);
b32  media_basename_eq(const char *a, const char *b);
void media_normalize_input_path(const char *src, char *dst, usize cap);
u8   media_detect_audio_format(const char *name);
u64  media_hash_audio_file_fast(const char *path, u64 file_size);
u32  media_next_rng_u32(void);
u64  media_parse_hex_u64(s8 tok);
f32  media_parse_f32_s8(s8 tok);

void media_free_track_tags(TrackItem *t);
void media_apply_track_tags(TrackItem *t, const MediaCodecTags *tags);
void media_copy_track_tags(TrackItem *dst, const TrackItem *src);
b32  media_extra_tag_lookup(const char *extra_tags, const char *key, char *out, usize cap);
void media_rebuild_custom_tag_keys_locked(void);
void media_init_default_columns_locked(void);
void media_free_track_array(TrackItem *arr, u32 count);
void media_free_playlist_entries(PlaylistEntry *arr, u32 count);
void media_free_crop_entries(CropEntry *arr, u32 count);
void media_free_undo_snap(MediaUndoSnap *s);
void media_free_track_indices_locked(void);
void media_rebuild_track_indices_locked(void);
void media_index_track_locked(u32 id);
i32  media_resolve_track_id_locked(const char *relpath, u64 content_hash, char **io_relpath);
void media_sync_track_flags_locked(void);
void media_free_ext_paths_locked(void);
void media_push_ext_path_locked(const char *abs_path);
void media_remove_ext_path_locked(const char *abs_path);
b32  media_has_ext_path_locked(const char *abs_path);
void media_rewrite_relpath_refs_locked(const char *old_rel, const char *new_rel,
                                       i32 new_tid, b32 new_is_ext);
void media_rewrite_track_identity_locked(const char *old_rel, const char *new_rel,
                                         u64 old_hash, u64 new_hash,
                                         i32 new_tid, b32 new_is_ext);
i32  media_heal_moved_track_locked(const char *rel_or_abs, b32 is_ext, const char *name,
                                   u64 file_size, i64 ctime_sec, i64 mtime_sec, i64 mtime_nsec,
                                   u64 dev, u64 ino,
                                   f32 dur, u32 rate, u64 hash, u8 fmt,
                                   const MediaCodecTags *tags);
b32  media_dedupe_missing_external_against_live_locked(void);
void media_ensure_track_hash_locked(u32 tid);
CropEntry *media_find_crop_locked(const char *relpath, u64 content_hash);
f32  media_effective_track_duration_locked(u32 tid, f32 *out_cs, f32 *out_ce,
                                           u8 *out_has_crop, b32 *out_is_auto);
b32  media_rebind_playlist_ids_locked(void);
typedef struct {
    const TrackItem *tracks;
    u32 count, column;
    b32 descending;
    const char *custom_key;
} MediaLibraryQuery;
/* Writes matching track IDs into caller storage, without touching service state. */
u32 media_library_query(const MediaLibraryQuery *lib, const char *filter, u32 *ids, u32 capacity);
void media_rebuild_filtered_sorted_locked(void);
i32  media_active_library_filtered_idx_locked(void);
void media_rebuild_shuffle_bag_locked(u32 source, i32 ref_idx, b32 anchor_first);
void media_push_playlist_entry_locked(const char *relpath, u64 hash, i32 tid);
void media_upsert_crop_entry_locked(const char *relpath, u64 hash, f32 cs, f32 ce, u8 cleared);
b32  media_playlist_has_track_locked(i32 tid, const char *rel);

void media_out_escaped_s8(OutBuf *out, s8 s);
void media_out_escaped_cstr(OutBuf *out, const char *s);
usize media_unescape_s8(s8 src, char *dst, usize cap);
void media_sanitize_lang(const char *code, char out[16]);
void media_persist_state_locked(void);
void media_load_persisted_state_locked(char *out_saved_dir, usize saved_dir_cap);
void media_stamp_live_playback_on_current_snap_locked(void);
void media_undo_begin_group_quiet(void);
void media_play_playlist_row_ex(u32 pl_idx, b32 record_undo);
void media_record_undo_point_locked(u8 snap_kind);
void media_init_undo_baseline_locked(void);
void media_mark_mutated_locked(u8 snap_kind);
void media_restore_undo_snap_locked(i32 idx);

void media_meta_cache_free(MetaCache *mc);
const MetaCacheEntry *media_meta_cache_find(const MetaCache *mc, const char *relpath, u64 rh,
                                            u64 file_size, i64 mtime_sec);
void media_meta_cache_load(MetaCache *mc, const char *app_name, const char *root);
void media_meta_cache_save_text(const char *app_name, const char *data, usize len);

/* ---- host/media_scan.c ---- */
void media_scan_job(const void *raw_req, void *user_ctx);
void media_verify_job(const void *raw_req, void *user_ctx);
void media_set_dir_internal(const char *dir_path, b32 record_undo);

/* ---- host/media_playback.c ---- */
f32  media_compute_norm_gain(const TrackWave *w);
void media_apply_crop_cmd_locked(f32 cs, f32 ce, b32 is_auto);
b32  media_queue_open_track_locked(u32 tid, u32 source, i32 pl_idx, f32 start_override);
void media_hot_reload_active_midi_locked(void);
void media_advance_track_locked(int direction, int from_eof);
u8   media_resolve_removed_playing_locked(i32 removed_idx, b32 was_paused);
void media_analyze_job(const void *raw_req, void *user_ctx);
void media_playback_thread(void *arg);

/* ---- host/media_soundfont.c ---- */
b32  media_is_soundfont_filename(const char *name);
void media_sf_stem_from_path(const char *path, char *out, usize cap);
void media_free_sf_user_entries(SoundFontUserEntry *arr, u32 count);
void media_free_sf_hidden(char **arr, u32 count);
void media_free_sf_overrides(TrackSoundFontOverride *arr, u32 count);
void media_sf_upsert_user_locked(const char *path, u64 hash, u64 size);
b32  media_sf_is_hidden_locked(const char *path);
void media_sf_add_hidden_locked(const char *path);
void media_sf_unhide_locked(const char *path);
void media_sf_upsert_override_locked(const char *relpath, u64 content_hash,
                                     const char *sf_ref, u64 sf_hash, u64 sf_size);
void media_sf_remove_override_locked(const char *relpath, u64 content_hash);
TrackSoundFontOverride *media_sf_find_override_locked(const char *relpath, u64 content_hash);
void media_sf_rewrite_track_relpath_locked(const char *old_rel, const char *new_rel);
void media_sf_rewrite_track_identity_locked(const char *old_rel, const char *new_rel,
                                            u64 old_hash, u64 new_hash);
void media_sf_discover_and_heal_locked(b32 *out_healed);
void media_sf_resolve_for_track_locked(const char *relpath, u64 content_hash,
                                       char *out_path, usize path_cap,
                                       char *out_name, usize name_cap,
                                       b32 *out_is_override, b32 *out_missing,
                                       char *out_override_ref, usize ov_cap);
void media_sf_publish_view_locked(void);
b32  media_sf_handle_dropped_locked(const char *const *paths, u32 count,
                                    b32 has_pos, f32 drop_x, f32 drop_y,
                                    b32 *out_need_reload);

#endif /* FASTC_HOST_MEDIA_INTERNAL_H */
