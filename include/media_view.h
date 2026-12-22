#ifndef FASTC_MEDIA_VIEW_H
#define FASTC_MEDIA_VIEW_H

#include "base.h"

/*
 * Cross-platform arbitrary-size Media Library + Playlist + Crop + Real-Time Audio API.
 * Zero libc headers — flat POD viewport struct (~96 KiB) mapped read-only in split Guest
 * or shared directly in standalone exports.
 *
 * Host dynamically grows the full track catalog, sorted/filtered index, playlist, shuffle
 * bag, crop database, and undo history with NO fixed limits (supports 100,000+ files).
 * The UI renders O(visible_rows) via windowed viewports (`lib_rows`, `pl_rows`).
 */

enum {
    MEDIA_WINDOW_ROWS     = 128,
    MEDIA_NAME_MAX        = 192,
    MEDIA_PATH_MAX        = 384,
    MEDIA_QUERY_MAX       = 128,
    MEDIA_BROWSE_MAX      = 64,
    MEDIA_WAVE_BINS       = 1024,
    MEDIA_TAG_STR_MAX     = 96,
    MEDIA_TAG_GENRE_MAX   = 48,
    MEDIA_TAG_EXTRA_MAX   = 256,
    MEDIA_CUSTOM_KEY_MAX  = 32,
    MEDIA_CUSTOM_KEYS_CAP = 16,
    MEDIA_COL_COUNT       = 10,
    MEDIA_SF_MAX          = 32,
    MEDIA_SF_NAME_MAX     = 96,
    MEDIA_VIEW_MAP_BYTES  = 512 * 1024,
};

typedef enum {
    MEDIA_BROWSE_DIR       = 0,
    MEDIA_BROWSE_SOUNDFONT = 1,
} MediaBrowseMode;

typedef enum {
    MEDIA_TOAST_INFO = 0,
    MEDIA_TOAST_OK   = 1,
    MEDIA_TOAST_WARN = 2,
    MEDIA_TOAST_ERR  = 3,
    MEDIA_TOAST_SF   = 4,
} MediaToastKind;

typedef enum {
    MEDIA_SF_SRC_SYSTEM     = 0,
    MEDIA_SF_SRC_USER_DIR   = 1,
    MEDIA_SF_SRC_MUSIC_DIR  = 2,
    MEDIA_SF_SRC_USER_ADDED = 3,
} MediaSfSource;

#define MEDIA_SF_OPL3_REF "@opl3"

typedef struct {
    char name[MEDIA_SF_NAME_MAX]; /* clean display stem (e.g. "TimGM6mb") */
    char path[MEDIA_PATH_MAX];    /* canonical path */
    char bank_name[64];           /* INFO/INAM */
    char author[64];              /* INFO/IENG */
    char comment[128];            /* INFO/ICMT (single clean line) */
    u64  file_size;
    u32  preset_count;            /* number of presets from pdta/phdr */
    u16  ver_major;               /* INFO/ifil major version */
    u16  ver_minor;               /* INFO/ifil minor version */
    u8   source;                  /* MediaSfSource */
    u8   missing;                 /* 1 if file is currently not found at expected path */
    u8   is_sf3;                  /* 1 if .sf3 or ifil major >= 3 */
    u8   pad[5];
} MediaSoundFontEntry;

typedef enum {
    MEDIA_FMT_UNKNOWN = 0,
    MEDIA_FMT_WAV     = 1,
    MEDIA_FMT_MP3     = 2,
    MEDIA_FMT_FLAC    = 3,
    MEDIA_FMT_OGG     = 4,
    MEDIA_FMT_PCM     = 5,
    MEDIA_FMT_OPUS    = 6,
    MEDIA_FMT_MP4     = 7,
    MEDIA_FMT_WEBM    = 8,
    MEDIA_FMT_MIDI    = 9,
} MediaFormat;

typedef enum {
    MEDIA_SORT_NAME     = 0,
    MEDIA_SORT_LENGTH   = 1,
    MEDIA_SORT_CREATED  = 2,
    MEDIA_SORT_MODIFIED = 3,
    MEDIA_SORT_ARTIST   = 4,
    MEDIA_SORT_ALBUM    = 5,
    MEDIA_SORT_TITLE    = 6,
    MEDIA_SORT_GENRE    = 7,
    MEDIA_SORT_YEAR     = 8,
    MEDIA_SORT_CUSTOM   = 9,
    MEDIA_SORT_TAG_NAME = 10,
} MediaSortCol;

/* Persisted Library column bitmask & width slot indices. All columns are hideable. */
enum {
    MEDIA_COL_IDX_PL_LEN   = 0,
    MEDIA_COL_IDX_ARTIST   = 1,
    MEDIA_COL_IDX_ALBUM    = 2,
    MEDIA_COL_IDX_TITLE    = 3,
    MEDIA_COL_IDX_GENRE    = 4,
    MEDIA_COL_IDX_YEAR     = 5,
    MEDIA_COL_IDX_LENGTH   = 6,
    MEDIA_COL_IDX_DATE     = 7,
    MEDIA_COL_IDX_CUSTOM   = 8,
    MEDIA_COL_IDX_TAG_NAME = 9,

    MEDIA_COL_FILENAME   = 1u << 0, /* File name on disk (hideable) */
    MEDIA_COL_NAME       = MEDIA_COL_FILENAME,
    MEDIA_COL_ARTIST     = 1u << MEDIA_COL_IDX_ARTIST,
    MEDIA_COL_ALBUM      = 1u << MEDIA_COL_IDX_ALBUM,
    MEDIA_COL_TITLE      = 1u << MEDIA_COL_IDX_TITLE,
    MEDIA_COL_GENRE      = 1u << MEDIA_COL_IDX_GENRE,
    MEDIA_COL_YEAR       = 1u << MEDIA_COL_IDX_YEAR,
    MEDIA_COL_LENGTH     = 1u << MEDIA_COL_IDX_LENGTH,
    MEDIA_COL_DATE       = 1u << MEDIA_COL_IDX_DATE,
    MEDIA_COL_CUSTOM     = 1u << MEDIA_COL_IDX_CUSTOM,
    MEDIA_COL_TAG_NAME   = 1u << MEDIA_COL_IDX_TAG_NAME, /* Tag-based display Name (Title tag, fallback filename) */
    MEDIA_COL_DEFAULT    = MEDIA_COL_TAG_NAME,
    MEDIA_COL_ALL_BITS   = (1u << MEDIA_COL_COUNT) - 1u,
};

typedef enum {
    MEDIA_LOOP_OFF = 0,
    MEDIA_LOOP_ALL = 1,
    MEDIA_LOOP_ONE = 2,
} MediaLoopMode;

typedef enum {
    MEDIA_SOURCE_NONE     = 0,
    MEDIA_SOURCE_LIBRARY  = 1,
    MEDIA_SOURCE_PLAYLIST = 2,
} MediaPlaySource;

typedef struct {
    u32  track_id;                /* stable index into Host's full track table */
    u32  playlist_pos;            /* index in playlist (for pl_rows), else 0 */
    char name[MEDIA_NAME_MAX];    /* UTF-8 display filename (CJK & Cyrillic safe) */
    char relpath[MEDIA_PATH_MAX]; /* relative path under music_dir */
    f32  duration_sec;            /* full file duration */
    f32  crop_start_sec;          /* user non-destructive start trim (>= 0) */
    f32  crop_end_sec;            /* user non-destructive end trim (<= 0 = full end) */
    i64  created_sec;             /* file creation/birth Unix timestamp */
    i64  modified_sec;            /* file modification Unix timestamp */
    u64  file_size;
    u64  content_hash;            /* fast content hash for rename resilience */
    u8   format;                  /* MediaFormat */
    u8   in_playlist;             /* 1 if currently present in playlist */
    u32  sample_rate;             /* decoded/stream sample rate in Hz, or 0 if unknown */
    u8   is_playing;              /* 1 if this exact row/track is the active playback item */
    u8   has_crop;                /* 1 if non-destructive crop is active on this track */
    u8   missing;                 /* 1 if file is currently not found at expected path */
    u16  year;                    /* parsed 4-digit tag year, or 0 if untagged */
    u8   is_external;             /* 1 if pinned user-added song outside music_dir */
    char artist[MEDIA_TAG_STR_MAX];
    char album[MEDIA_TAG_STR_MAX];
    char title[MEDIA_TAG_STR_MAX];
    char genre[MEDIA_TAG_GENRE_MAX];
    char extra_tags[MEDIA_TAG_EXTRA_MAX]; /* lowercase key=value pairs separated by '\x1f' */
} MediaRow;

typedef struct {
    u32  revision;
    u32  scan_revision;
    u32  scan_busy;
    char music_dir[MEDIA_PATH_MAX];
    char error_text[256];

    /* Library stats & windowed viewport (arbitrary total size, O(1) UI render). */
    u32  total_tracks;
    u32  filtered_tracks;
    u32  missing_tracks;
    u32  playlist_missing;
    f64  library_total_sec;
    u32  sort_col;
    b32  sort_desc;
    char filter_query[MEDIA_QUERY_MAX];
    u32  lib_offset;
    u32  lib_count;

    /* Playlist stats & windowed viewport (arbitrary size, persisted across restarts). */
    u32  playlist_count;
    f64  playlist_total_sec; /* sum of effective (cropped) durations */
    u32  pl_offset;
    u32  pl_count;
    i32  playlist_playing_idx; /* -1 if not playing from playlist */
    i32  lib_playing_idx;      /* filtered index in library of active track, or -1 */
    u32  crop_count;

    /* Live streaming playback state (updated at ~10ms audio chunk cadence). */
    u32  play_source;      /* MediaPlaySource */
    b32  has_track;
    b32  playing;
    b32  paused;
    b32  muted;
    u32  loop_mode;        /* MediaLoopMode */
    b32  shuffle;
    f32  volume;           /* 0.0 .. 1.0 */
    f32  font_px;          /* persisted UI font size in px (default 14.0) */
    f32  position_sec;     /* current playback position in full file */
    f32  duration_sec;     /* full file duration */
    f32  crop_start_sec;   /* active start trim */
    f32  crop_end_sec;     /* active end trim (<= 0 = full duration) */
    b32  crop_is_auto;     /* 1 if active crop came from automatic deadspace trim */
    b32  wave_ready;       /* 1 if wave_* arrays hold the active track's strength graph */
    u8   wave_thresh_u8;   /* proportional silence floor level on wave_peak/wave_rms scale */
    u8   wave_pad[7];
    u64  wave_track_hash;
    u8   wave_peak[MEDIA_WAVE_BINS]; /* outer peak transient silhouette [0..255] */
    u8   wave_rms[MEDIA_WAVE_BINS];  /* inner RMS energy core [0..255] */
    u8   wave_freq[MEDIA_WAVE_BINS]; /* Blick-style spectral balance: 0=bass, 128=mid, 255=treble */
    u64  track_hash;
    char track_relpath[MEDIA_PATH_MAX];
    char track_name[MEDIA_NAME_MAX];

    /* Unified Undo/Redo cursor synced with AppState.media_undo_cursor. */
    i32  undo_cursor;
    i32  undo_max;

    /* Folder browser snapshot for the Open Music Folder modal (cross-platform). */
    u32  browse_revision;
    b32  browse_valid;
    u32  browse_count;
    u32  browse_audio_count;
    char browse_dir[MEDIA_PATH_MAX];
    char browse_entries[MEDIA_BROWSE_MAX][128];

    MediaRow lib_rows[MEDIA_WINDOW_ROWS];
    MediaRow pl_rows[MEDIA_WINDOW_ROWS];

    i32  theme_id;
    b32  normalize;
    b32  autoplay_on_launch;
    b32  show_seek_btns;

    /* Discovered extended/custom tag keys across the library (sorted by frequency). */
    u32  custom_tag_key_count;
    char custom_tag_keys[MEDIA_CUSTOM_KEYS_CAP][MEDIA_CUSTOM_KEY_MAX];

    /* Persisted user column settings (visibility bitmask, date mode, custom column, widths). */
    u32  col_mask;
    i32  col_date_mode; /* 0 = Added, 1 = Modified */
    char custom_col_key[MEDIA_CUSTOM_KEY_MAX];
    f32  col_widths[MEDIA_COL_COUNT];

    /* Extended file browser metadata (supports folder picker & SoundFont file picker). */
    u32  browse_mode; /* MediaBrowseMode */
    u32  track_format; /* MediaFormat of active track, or MEDIA_FMT_UNKNOWN */
    u8   browse_entry_is_dir[MEDIA_BROWSE_MAX];

    /* MIDI SoundFont discovery, global default ("" = Auto, "@opl3" = OPL3 FM, or path),
     * and active track per-song override state. */
    u32  sf_count;
    b32  track_sf_is_override;
    b32  track_sf_missing;
    u32  sf_pad;
    char sf_default_ref[MEDIA_PATH_MAX];
    char sf_auto_path[MEDIA_PATH_MAX];
    char sf_auto_name[MEDIA_SF_NAME_MAX];
    char sf_global_resolved_name[MEDIA_SF_NAME_MAX];
    char track_sf_override_ref[MEDIA_PATH_MAX];
    char track_sf_effective_path[MEDIA_PATH_MAX];
    char track_sf_effective_name[MEDIA_SF_NAME_MAX];
    MediaSoundFontEntry sf_entries[MEDIA_SF_MAX];

    /* Host-originated transient toast & SoundFont drop animation feedback. */
    u32  toast_seq;
    u32  toast_kind;               /* MediaToastKind */
    f32  toast_drop_x;             /* logical px drop x, or -1.0f if not from drag-drop */
    f32  toast_drop_y;             /* logical px drop y, or -1.0f if not from drag-drop */
    char toast_text[160];
    char toast_badge[64];

    /* Non-blocking native OS picker fallback signal (triggers built-in modal when unavailable/headless). */
    u32  picker_fallback_seq;
    u32  picker_fallback_mode;     /* MediaBrowseMode */
    b32  picker_fallback_apply;    /* apply_to_active for SoundFont */
    b32  picker_fallback_default;  /* set_as_default for SoundFont */
    b32  native_picker_busy;
    u32  has_external_tracks;      /* 1 if any user-added external song exists in Library */

    /* Live OS drag-hover preview state (updated on DragEnter/DragOver/DragLeave & XDND). */
    b32  drag_hover_active;        /* 1 while dragging OS files/folders over window */
    b32  drag_hover_known;         /* 1 if OS provided file paths during hover */
    b32  drag_hover_capped;        /* 1 if folder preview hit safety cap (display "N+") */
    u32  drag_hover_items;         /* top-level dragged item count */
    f32  drag_hover_x;             /* logical cursor x */
    f32  drag_hover_y;             /* logical cursor y */
    u32  drag_hover_folders;       /* top-level folders */
    u32  drag_hover_audio;         /* supported audio files (direct + inside folders) */
    u32  drag_hover_sf;            /* .sf2/.sf3 SoundFonts (direct + inside folders) */
    u32  drag_hover_ignored;       /* non-audio / non-SoundFont files that will be skipped */
    u32  drag_hover_audio_sample_n;
    u32  drag_hover_sf_sample_n;
    char drag_hover_first_folder[96];
    char drag_hover_audio_samples[3][64];
    char drag_hover_sf_samples[2][64];
    char lang_code[16];
    u32 audio_output; /* MediaAudioOutput; independent of scan/decoder errors */
} MediaView;

typedef enum {
    MEDIA_AUDIO_PENDING,
    MEDIA_AUDIO_REAL,
    MEDIA_AUDIO_HEADLESS,
    MEDIA_AUDIO_UNAVAILABLE
} MediaAudioOutput;

#define MEDIA_AUDIO_UNAVAILABLE_TEXT "Audio output unavailable"

typedef struct {
    const MediaView *view;
    /* Library directory, sorting, filtering, and viewport scrolling. */
    void (*set_app_name)(const char *app_name);
    void (*set_dir)(const char *dir_path);
    void (*rescan)(void);
    void (*set_sort)(u32 sort_col, b32 sort_desc);
    void (*set_filter)(const char *query);
    void (*set_lib_window)(u32 offset);
    void (*set_pl_window)(u32 offset);

    /* Playback & transport (low-latency, immediate flush). */
    void (*play_library_row)(u32 filtered_idx);
    void (*play_playlist_row)(u32 pl_idx);
    void (*set_paused)(b32 paused);
    void (*stop)(void);
    void (*seek)(f32 pos_sec);
    void (*to_start)(void);
    void (*to_end)(void);
    void (*set_loop)(u32 loop_mode);
    void (*set_shuffle)(b32 shuffle);
    void (*set_volume)(f32 volume, b32 muted);
    void (*set_font_px)(f32 font_px);

    /* Playlist editing (arbitrary size, grouped undo strokes, persisted automatically). */
    void (*undo_begin_group)(void);
    void (*undo_end_group)(void);
    void (*playlist_add_lib_row)(u32 filtered_idx);
    void (*playlist_remove_row)(u32 pl_idx);
    void (*playlist_move_row)(u32 from_idx, u32 to_idx);
    void (*playlist_clear)(void);

    /* Non-destructive crop editing (persisted by name + content hash). */
    void (*set_crop)(f32 crop_start_sec, f32 crop_end_sec, b32 record_undo);
    void (*clear_crop)(void);
    void (*auto_crop)(void);

    /* Sync Host dynamic undo stack to AppState's unified Ctrl+Z / Ctrl+Y cursor. */
    void (*sync_undo_cursor)(i32 target_cursor);

    /* Browse filesystem subdirectories for the Open Music Folder modal. */
    void (*browse_dir)(const char *dir_or_prefix);

    /* Detect & clean up songs that are no longer present at their expected paths. */
    void (*verify_presence)(void);
    void (*prune_missing)(void);

    /* Report live Playlist pane rect (logical px) for pane-aware OS drag-and-drop. */
    void (*set_playlist_rect)(i32 x, i32 y, i32 w, i32 h);

    /* Persisted UI theme index, loudness normalization, auto-play on launch, and seek buttons toggles. */
    void (*set_theme_id)(i32 theme_id);
    void (*set_normalize)(b32 enabled);
    void (*set_autoplay)(b32 enabled);
    void (*set_show_seek_btns)(b32 enabled);

    /* Persisted library column visibility, date mode, custom tag column, and column widths. */
    void (*set_columns)(u32 col_mask, i32 date_mode, const char *custom_col_key);
    void (*set_col_width)(u32 col_idx, f32 width_px);

    /* Extended filesystem browser (folders or .sf2/.sf3 SoundFont files) & MIDI SoundFont API. */
    void (*browse_files)(const char *dir_or_prefix, u32 mode);
    void (*soundfont_rescan)(void);
    void (*soundfont_add)(const char *path, b32 apply_to_active, b32 set_as_default);
    void (*soundfont_remove)(const char *path);
    void (*soundfont_set_default)(const char *sf_ref);
    void (*soundfont_set_track)(const char *sf_ref);

    /* Remove a user-added (pinned external) song from Library (undoable, never deletes file). */
    void (*remove_external_lib_row)(u32 filtered_idx);
    /* Open native OS folder/SoundFont picker off-thread; signals built-in fallback if unavailable. */
    void (*open_native_picker)(u32 mode, const char *start_dir, b32 apply_to_active, b32 set_as_default);
    /* Reveal an audio file in the OS file manager (path is absolute or relative to music_dir). */
    void (*reveal_path)(const char *path);
    /* Persisted UI language code (e.g., "en", "ja"). */
    void (*set_lang)(const char *code);

    /* Pure queries run locally over the caller’s snapshot, without IPC. */
    b32 (*lookup_extra_tag)(const char *extra, const char *key, char *out, usize cap);
    b32 (*row_has_tags)(const MediaRow *r);
    f32 (*row_effective_dur)(const MediaRow *r);
    void (*format_expected_path)(const MediaView *v, const MediaRow *row, char *out, usize cap);
    i32 (*rank_soundfonts)(const MediaView *v, const char *query, i32 sf_vis_idx[MEDIA_SF_MAX]);
} MediaAPI;

#endif /* FASTC_MEDIA_VIEW_H */
