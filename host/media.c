#include "media.h"
#include "os.h"
#include "audio/codecs_impl.h"

/* Low-latency audio stream helpers defined in host/audio.c. */
typedef struct AudioStream AudioStream;
extern AudioStream *audio_stream_open(int headless);
extern void         audio_stream_stop(AudioStream *s);
extern void         audio_stream_prepare(AudioStream *s);
extern void         audio_stream_flush(AudioStream *s);
extern i32          audio_stream_write(AudioStream *s, const f32 *samples, i32 frames);
extern void         audio_stream_close(AudioStream *s);

_Static_assert(sizeof(MediaView) <= MEDIA_VIEW_MAP_BYTES,
               "MediaView must fit inside MEDIA_VIEW_MAP_BYTES");

enum {
    MEDIA_CHUNK_FRAMES = 1024, /* ~21.3ms at 48kHz: halves lock/IPC churn while keeping seek/pause instant */
    MEDIA_UNDO_MAX_HIST = 256,
};

#define MEDIA_AUTO_RMS_THRESH  0.008f /* ~-42 dBFS silence floor */
#define MEDIA_AUTO_MARGIN_SEC  0.35f  /* keep 0.35s breathing space before/after audio */
#define MEDIA_AUTO_MIN_SILENCE 0.60f  /* trigger auto-crop when lead/trail silence > 0.60s */

/* ---- Dynamic Host-side Data Structures (zero fixed track/playlist/crop limits) ---- */

typedef struct {
    u8 peak[MEDIA_WAVE_BINS];
    u8 rms[MEDIA_WAVE_BINS];
    u8 freq[MEDIA_WAVE_BINS];
    u8 thresh_u8;
} TrackWave;

typedef struct {
    char *name;
    char *relpath;
    u64   relpath_hash;
    f32   duration_sec;
    u32   sample_rate;
    i64   created_sec;
    i64   modified_sec;
    u64   file_size;
    u64   content_hash;
    f32   auto_crop_start;
    f32   auto_crop_end;
    TrackWave *wave;     /* lazy-allocated per analyzed track */
    i32   crop_idx;      /* cached index into g_media.crops, or -1 */
    u8    auto_analyzed; /* 0=none, 1=head-only, 2=full wave + head/tail */
    u8    format;
    u8    meta_ready;    /* 1 if duration_sec & content_hash are populated */
    u8    in_playlist;   /* cached membership flag for O(1) viewport publish */
    u8    is_external;   /* 1 if pinned outside music_dir (relpath holds absolute path) */
    u8    missing;       /* 1 if file is currently not found at expected path */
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
    char           music_dir[MEDIA_PATH_MAX];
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
    MEDIA_SCAN_FULL   = 0,
    MEDIA_SCAN_VERIFY = 1,
};

typedef struct {
    u32  mode;
    char dir[MEDIA_PATH_MAX];
} MediaScanReq;

typedef struct {
    char full_path[OS_PATH_MAX];
    char relpath[MEDIA_PATH_MAX];
    u64  content_hash;
    u8   format;
} MediaAnalyzeReq;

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
    OsAsyncWorker *analyzer;
    OsMutex       *mu;
    OsCond        *cv;
    OsThread      *play_thread;
    volatile i32   stopping;
    volatile u32   scan_gen;
    volatile i32   verify_inflight;
    u64            last_verify_ns;
    i64            music_dir_mtime;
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
    PlaylistEntry *playlist;
    u32            playlist_count;
    u32            playlist_cap;
    CropEntry     *crops;
    u32            crop_count;
    u32            crop_cap;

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

    /* Sort/filter/viewport state. */
    u32            sort_col;
    b32            sort_desc;
    char           filter_query[MEDIA_QUERY_MAX];
    u32            lib_offset;
    u32            pl_offset;

    /* Playback state & pending command to audio thread. */
    u32            play_source;
    i32            active_track_id;
    i32            playlist_playing_idx;
    u32            loop_mode;
    b32            shuffle;
    f32            volume;
    f32            font_px;
    b32            muted;
    u32            cmd_mask;
    char           cmd_full_path[OS_PATH_MAX];
    char           cmd_relpath[MEDIA_PATH_MAX];
    char           cmd_name[MEDIA_NAME_MAX];
    u64            cmd_hash;
    u8             cmd_fmt;
    f32            cmd_open_start_sec;
    f32            cmd_seek_sec;
    f32            cmd_crop_start;
    f32            cmd_crop_end;
    b32            cmd_paused;
    b32            cmd_probe_auto_head;
} MediaRuntime;

/* Keep g_media in .bss (zero-initialized on disk; saves ~122 KiB from .data in standalone builds). */
static MediaRuntime g_media;

/* ---- String & Format Helpers (reusing include/base.h s8 helpers) ---- */
static int cstr_ends_with_ci(const char *s, const char *suffix) {
    s8 ss = s8_from_cstr(s);
    s8 sf = s8_from_cstr(suffix);
    if (ss.len < sf.len) return 0;
    return s8_eq_nocase(s8_from_parts(ss.data + (ss.len - sf.len), sf.len), sf);
}

static int cstr_cmp_ci(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b) {
        u8 ca = ascii_lower((u8)*a);
        u8 cb = ascii_lower((u8)*b);
        if (ca != cb) return (int)ca - (int)cb;
        a++;
        b++;
    }
    return (int)ascii_lower((u8)*a) - (int)ascii_lower((u8)*b);
}

static int cstr_contains_ci(const char *hay, const char *needle) {
    if (!needle || !*needle) return 1;
    if (!hay || !*hay) return 0;
    return s8_find_nocase(s8_from_cstr(hay), s8_from_cstr(needle)) >= 0;
}

static b32 media_path_eq(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
#ifdef _WIN32
    while (*a && *b) {
        u8 ca = (u8)*a++;
        u8 cb = (u8)*b++;
        if (ca == '\\') ca = '/';
        if (cb == '\\') cb = '/';
        if (ascii_lower(ca) != ascii_lower(cb)) return 0;
    }
    return *a == '\0' && *b == '\0';
#else
    return cstr_eq(a, b);
#endif
}

#if !defined(_WIN32)
static u64 hash_cstr64(const char *s);
#endif

static u64 media_path_hash(const char *s) {
    if (!s || !s[0]) return 0ULL;
#ifdef _WIN32
    u64 h = FNV1A_64_OFFSET;
    while (*s) {
        u8 c = (u8)*s++;
        if (c == '\\') c = '/';
        c = ascii_lower(c);
        h ^= (u64)c;
        h *= 1099511628211ULL;
    }
    return h ? h : 1ULL;
#else
    return hash_cstr64(s);
#endif
}

static u8 detect_audio_format(const char *name) {
    if (!name || !*name) return MEDIA_FMT_UNKNOWN;
    if (cstr_ends_with_ci(name, ".mp3"))  return MEDIA_FMT_MP3;
    if (cstr_ends_with_ci(name, ".flac")) return MEDIA_FMT_FLAC;
    if (cstr_ends_with_ci(name, ".wav"))  return MEDIA_FMT_WAV;
    if (cstr_ends_with_ci(name, ".ogg"))  return MEDIA_FMT_OGG;
    if (cstr_ends_with_ci(name, ".pcm") || cstr_ends_with_ci(name, ".raw") ||
        cstr_ends_with_ci(name, ".f32"))  return MEDIA_FMT_PCM;
    return MEDIA_FMT_UNKNOWN;
}

static u64 hash_audio_file_fast(const char *path, u64 file_size) {
    u64 h = fnv1a_bytes(FNV1A_64_OFFSET, &file_size, sizeof(file_size));
    enum { HASH_PREFIX_BYTES = 65536 };
    u8 *buf = (u8 *)os_mem_alloc(HASH_PREFIX_BYTES);
    if (buf) {
        usize got = 0;
        if (os_file_read_prefix(path, buf, HASH_PREFIX_BYTES, &got, NULL) && got > 0) {
            h = fnv1a_bytes(h, buf, got);
        }
        os_mem_free(buf);
    }
    return h ? h : 1ULL;
}

static u32 next_rng_u32(void) {
    u32 x = g_media.shuffle_rng;
    if (x == 0u) x = 0x51A7F3C9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_media.shuffle_rng = x;
    return x;
}

static void bump_view_rev(void) {
    if (!g_media.view) return;
    u32 r = __atomic_load_n(&g_media.view->revision, __ATOMIC_RELAXED) + 1u;
    if (r == 0u) r = 1u;
    __atomic_store_n(&g_media.view->revision, r, __ATOMIC_RELEASE);
}

/* ---- Dynamic Free Helpers ---- */
static void free_track_array(TrackItem *arr, u32 count) {
    if (!arr) return;
    for (u32 i = 0; i < count; ++i) {
        os_mem_free(arr[i].name);
        os_mem_free(arr[i].relpath);
        os_mem_free(arr[i].wave);
    }
    os_mem_free(arr);
}

static void free_playlist_entries(PlaylistEntry *arr, u32 count) {
    if (!arr) return;
    for (u32 i = 0; i < count; ++i) os_mem_free(arr[i].relpath);
    os_mem_free(arr);
}

static void free_crop_entries(CropEntry *arr, u32 count) {
    if (!arr) return;
    for (u32 i = 0; i < count; ++i) os_mem_free(arr[i].relpath);
    os_mem_free(arr);
}

static void free_undo_snap(MediaUndoSnap *s) {
    if (!s) return;
    free_playlist_entries(s->playlist, s->playlist_count);
    free_crop_entries(s->crops, s->crop_count);
    for (u32 i = 0; i < s->ext_count; ++i) os_mem_free(s->ext_paths[i]);
    os_mem_free(s->ext_paths);
    MemoryZero(s, sizeof(*s));
}

#if !defined(_WIN32)
static u64 hash_cstr64(const char *s) {
    if (!s || !s[0]) return 0ULL;
    u64 h = fnv1a_bytes(FNV1A_64_OFFSET, s, cstr_len(s));
    return h ? h : 1ULL;
}
#endif

static void free_track_indices_locked(void) {
    os_mem_free(g_media.rel_ht);
    g_media.rel_ht = NULL;
    g_media.rel_ht_mask = 0u;
    os_mem_free(g_media.hash_ht);
    g_media.hash_ht = NULL;
    g_media.hash_ht_mask = 0u;
}

static void rebuild_track_indices_locked(void) {
    free_track_indices_locked();
    u32 n = g_media.track_count;
    if (n == 0u) return;
    u32 cap = 64u;
    while (cap < n * 2u) cap *= 2u;
    i32 *rht = (i32 *)os_mem_alloc((usize)cap * sizeof(i32));
    i32 *hht = (i32 *)os_mem_alloc((usize)cap * sizeof(i32));
    if (!rht || !hht) {
        os_mem_free(rht);
        os_mem_free(hht);
        return;
    }
    for (u32 i = 0; i < cap; ++i) {
        rht[i] = -1;
        hht[i] = -1;
    }
    u32 mask = cap - 1u;
    for (u32 i = 0; i < n; ++i) {
        TrackItem *t = &g_media.tracks[i];
        if (t->relpath_hash == 0ULL && t->relpath) t->relpath_hash = media_path_hash(t->relpath);
        if (t->relpath_hash != 0ULL) {
            u32 slot = (u32)(t->relpath_hash ^ (t->relpath_hash >> 32)) & mask;
            while (rht[slot] >= 0) slot = (slot + 1u) & mask;
            rht[slot] = (i32)i;
        }
        if (t->content_hash != 0ULL) {
            u32 slot = (u32)(t->content_hash ^ (t->content_hash >> 32)) & mask;
            while (hht[slot] >= 0) slot = (slot + 1u) & mask;
            hht[slot] = (i32)i;
        }
    }
    g_media.rel_ht = rht;
    g_media.rel_ht_mask = mask;
    g_media.hash_ht = hht;
    g_media.hash_ht_mask = mask;
}

/* ---- Track Identity Resolution: O(1) Hash Lookup (Exact Name First, Content Hash Fallback) ---- */
static i32 resolve_track_id_locked(const char *relpath, u64 content_hash, char **io_relpath) {
    if (relpath && relpath[0]) {
        if (g_media.rel_ht && g_media.rel_ht_mask > 0u) {
            u64 rh = media_path_hash(relpath);
            u32 mask = g_media.rel_ht_mask;
            u32 slot = (u32)(rh ^ (rh >> 32)) & mask;
            for (u32 probe = 0; probe <= mask; ++probe) {
                i32 idx = g_media.rel_ht[(slot + probe) & mask];
                if (idx < 0) break;
                const TrackItem *t = &g_media.tracks[idx];
                if (t->relpath_hash == rh && t->relpath && media_path_eq(t->relpath, relpath)) {
                    return idx;
                }
            }
        } else {
            for (u32 i = 0; i < g_media.track_count; ++i) {
                if (g_media.tracks[i].relpath && media_path_eq(g_media.tracks[i].relpath, relpath)) {
                    return (i32)i;
                }
            }
        }
    }
    if (content_hash != 0ULL) {
        i32 hit = -1;
        if (g_media.hash_ht && g_media.hash_ht_mask > 0u) {
            u32 mask = g_media.hash_ht_mask;
            u32 slot = (u32)(content_hash ^ (content_hash >> 32)) & mask;
            for (u32 probe = 0; probe <= mask; ++probe) {
                i32 idx = g_media.hash_ht[(slot + probe) & mask];
                if (idx < 0) break;
                if (g_media.tracks[idx].content_hash == content_hash) {
                    hit = idx;
                    break;
                }
            }
        } else {
            for (u32 i = 0; i < g_media.track_count; ++i) {
                if (g_media.tracks[i].content_hash == content_hash) {
                    hit = (i32)i;
                    break;
                }
            }
        }
        if (hit >= 0) {
            /* File was renamed: update stored relpath so future lookups hit exact match. */
            if (io_relpath && g_media.tracks[hit].relpath) {
                char *dup = os_strdup(g_media.tracks[hit].relpath);
                if (dup) {
                    os_mem_free(*io_relpath);
                    *io_relpath = dup;
                }
            }
            return hit;
        }
    }
    return -1;
}

static void sync_track_flags_locked(void) {
    for (u32 i = 0; i < g_media.track_count; ++i) {
        g_media.tracks[i].in_playlist = 0;
        g_media.tracks[i].crop_idx = -1;
    }
    for (u32 i = 0; i < g_media.playlist_count; ++i) {
        i32 tid = g_media.playlist[i].track_id;
        if (tid >= 0 && (u32)tid < g_media.track_count) {
            g_media.tracks[tid].in_playlist = 1;
        }
    }
    for (u32 i = 0; i < g_media.crop_count; ++i) {
        i32 tid = resolve_track_id_locked(g_media.crops[i].relpath, g_media.crops[i].content_hash, NULL);
        if (tid >= 0 && (u32)tid < g_media.track_count) {
            g_media.tracks[tid].crop_idx = (i32)i;
        }
    }
}

static b32 media_path_is_abs(const char *p) {
    if (!p || !p[0]) return 0;
    if (p[0] == '/') return 1;
    if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) &&
        p[1] == ':' && (p[2] == '/' || p[2] == '\\')) return 1;
    return 0;
}

static b32 media_format_full_path(const char *root, const char *relpath, char *out, usize cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    if (!relpath || !relpath[0]) return 0;
    if (media_path_is_abs(relpath)) {
        if ((usize)cstr_len(relpath) >= cap) return 0;
        s8_copy_z(s8_from_cstr(relpath), out, cap);
        return 1;
    }
    if (!root || !root[0]) return 0;
    usize rlen = (usize)cstr_len(root);
    if (root[rlen - 1] == '/') {
        return cstr_fmt(out, cap, "%s%s", root, relpath) < cap;
    }
    return cstr_fmt(out, cap, "%s/%s", root, relpath) < cap;
}

static b32 media_relpath_under_root(const char *root, const char *full, char *out_rel, usize out_cap) {
    if (!root || !root[0] || !full || !full[0] || !out_rel || out_cap == 0) return 0;
    usize rlen = (usize)cstr_len(root);
    while (rlen > 1 && root[rlen - 1] == '/') rlen--;
    if (rlen == 1 && root[0] == '/') {
        if (full[0] != '/' || !full[1]) return 0;
        s8_copy_z(s8_from_cstr(full + 1), out_rel, out_cap);
        return 1;
    }
    usize flen = (usize)cstr_len(full);
    if (flen <= rlen + 1) return 0;
#ifdef _WIN32
    if (full[rlen] != '/' && full[rlen] != '\\') return 0;
    for (usize i = 0; i < rlen; ++i) {
        u8 cr = (u8)root[i];
        u8 cf = (u8)full[i];
        if (cr == '\\') cr = '/';
        if (cf == '\\') cf = '/';
        if (ascii_lower(cr) != ascii_lower(cf)) return 0;
    }
#else
    if (full[rlen] != '/') return 0;
    for (usize i = 0; i < rlen; ++i) {
        if (root[i] != full[i]) return 0;
    }
#endif
    s8_copy_z(s8_from_cstr(full + rlen + 1), out_rel, out_cap);
    return out_rel[0] != '\0';
}

static const char *media_basename(const char *path) {
    if (!path || !path[0]) return "";
    const char *s1 = cstr_find_last_char(path, '/');
    const char *s2 = cstr_find_last_char(path, '\\');
    const char *sl = (s1 && s2) ? (s1 > s2 ? s1 : s2) : (s1 ? s1 : s2);
    return (sl && sl[1]) ? (sl + 1) : path;
}

static void free_ext_paths_locked(void) {
    for (u32 i = 0; i < g_media.ext_count; ++i) os_mem_free(g_media.ext_paths[i]);
    os_mem_free(g_media.ext_paths);
    g_media.ext_paths = NULL;
    g_media.ext_count = 0;
    g_media.ext_cap = 0;
}

static void push_ext_path_locked(const char *abs_path) {
    if (!abs_path || !abs_path[0]) return;
    for (u32 i = 0; i < g_media.ext_count; ++i) {
        if (g_media.ext_paths[i] && media_path_eq(g_media.ext_paths[i], abs_path)) return;
    }
    if (g_media.ext_count == g_media.ext_cap) {
        u32 next_cap = g_media.ext_cap ? g_media.ext_cap * 2u : 16u;
        char **grown = (char **)os_mem_realloc(g_media.ext_paths, (usize)next_cap * sizeof(char *));
        if (!grown) return;
        g_media.ext_paths = grown;
        g_media.ext_cap = next_cap;
    }
    char *dup = os_strdup(abs_path);
    if (dup) g_media.ext_paths[g_media.ext_count++] = dup;
}

static void remove_ext_path_locked(const char *abs_path) {
    if (!abs_path || !abs_path[0]) return;
    u32 w = 0;
    for (u32 i = 0; i < g_media.ext_count; ++i) {
        if (g_media.ext_paths[i] && media_path_eq(g_media.ext_paths[i], abs_path)) {
            os_mem_free(g_media.ext_paths[i]);
        } else {
            if (w != i) g_media.ext_paths[w] = g_media.ext_paths[i];
            w++;
        }
    }
    g_media.ext_count = w;
}

static b32 has_ext_path_locked(const char *abs_path) {
    if (!abs_path || !abs_path[0]) return 0;
    for (u32 i = 0; i < g_media.ext_count; ++i) {
        if (g_media.ext_paths[i] && media_path_eq(g_media.ext_paths[i], abs_path)) return 1;
    }
    return 0;
}

static void rewrite_relpath_refs_locked(const char *old_rel, const char *new_rel, i32 new_tid, b32 new_is_ext) {
    if (!old_rel || !old_rel[0] || !new_rel || !new_rel[0]) return;
    for (u32 i = 0; i < g_media.playlist_count; ++i) {
        if (g_media.playlist[i].relpath && media_path_eq(g_media.playlist[i].relpath, old_rel)) {
            char *dup = os_strdup(new_rel);
            if (dup) {
                os_mem_free(g_media.playlist[i].relpath);
                g_media.playlist[i].relpath = dup;
            }
            if (new_tid >= 0) g_media.playlist[i].track_id = new_tid;
        }
    }
    for (u32 i = 0; i < g_media.crop_count; ++i) {
        if (g_media.crops[i].relpath && media_path_eq(g_media.crops[i].relpath, old_rel)) {
            char *dup = os_strdup(new_rel);
            if (dup) {
                os_mem_free(g_media.crops[i].relpath);
                g_media.crops[i].relpath = dup;
            }
        }
    }
    for (i32 u = 0; u < g_media.undo_count; ++u) {
        MediaUndoSnap *s = &g_media.undo_snaps[u];
        for (u32 i = 0; i < s->playlist_count; ++i) {
            if (s->playlist[i].relpath && media_path_eq(s->playlist[i].relpath, old_rel)) {
                char *dup = os_strdup(new_rel);
                if (dup) {
                    os_mem_free(s->playlist[i].relpath);
                    s->playlist[i].relpath = dup;
                }
                if (new_tid >= 0) s->playlist[i].track_id = new_tid;
            }
        }
        for (u32 i = 0; i < s->crop_count; ++i) {
            if (s->crops[i].relpath && media_path_eq(s->crops[i].relpath, old_rel)) {
                char *dup = os_strdup(new_rel);
                if (dup) {
                    os_mem_free(s->crops[i].relpath);
                    s->crops[i].relpath = dup;
                }
            }
        }
        if (s->active_relpath[0] && media_path_eq(s->active_relpath, old_rel)) {
            s8_copy_z(s8_from_cstr(new_rel), s->active_relpath, sizeof(s->active_relpath));
        }
        u32 ew = 0;
        for (u32 i = 0; i < s->ext_count; ++i) {
            if (s->ext_paths[i] && media_path_eq(s->ext_paths[i], old_rel)) {
                os_mem_free(s->ext_paths[i]);
                if (new_is_ext) {
                    char *dup = os_strdup(new_rel);
                    if (dup) s->ext_paths[ew++] = dup;
                }
            } else {
                if (ew != i) s->ext_paths[ew] = s->ext_paths[i];
                ew++;
            }
        }
        s->ext_count = ew;
    }
}

static b32 media_basename_eq(const char *a, const char *b) {
    if (!a || !b) return 0;
    const char *ba = media_basename(a);
    const char *bb = media_basename(b);
    if (!ba[0] || !bb[0]) return 0;
#ifdef _WIN32
    return cstr_cmp_ci(ba, bb) == 0;
#else
    return cstr_eq(ba, bb);
#endif
}

/* Heal an existing missing TrackItem in-place if a live file matches by content_hash or (basename + size). */
static i32 media_heal_moved_track_locked(const char *rel_or_abs, b32 is_ext, const char *name,
                                         u64 file_size, i64 ctime_sec, i64 mtime_sec,
                                         f32 dur, u32 rate, u64 hash, u8 fmt) {
    if (!rel_or_abs || !rel_or_abs[0]) return -1;
    i32 match = -1;
    if (hash != 0ULL) {
        for (u32 i = 0; i < g_media.track_count; ++i) {
            if (g_media.tracks[i].missing && g_media.tracks[i].content_hash == hash) {
                match = (i32)i;
                break;
            }
        }
    }
    if (match < 0) {
        for (u32 i = 0; i < g_media.track_count; ++i) {
            const TrackItem *t = &g_media.tracks[i];
            if (!t->missing || !t->relpath) continue;
            if (media_basename_eq(t->relpath, rel_or_abs) &&
                (t->file_size == 0ULL || file_size == 0ULL || t->file_size == file_size)) {
                match = (i32)i;
                break;
            }
        }
    }
    if (match < 0) return -1;

    TrackItem *t = &g_media.tracks[match];
    char old_rel[MEDIA_PATH_MAX];
    s8_copy_z(s8_from_cstr(t->relpath ? t->relpath : ""), old_rel, sizeof(old_rel));

    if (t->is_external && old_rel[0]) remove_ext_path_locked(old_rel);
    if (is_ext) push_ext_path_locked(rel_or_abs);

    f32 old_dur = t->duration_sec;
    os_mem_free(t->name);
    os_mem_free(t->relpath);
    t->name = os_strdup(name && name[0] ? name : media_basename(rel_or_abs));
    t->relpath = os_strdup(rel_or_abs);
    t->relpath_hash = media_path_hash(rel_or_abs);
    t->is_external = is_ext ? 1u : 0u;
    t->missing = 0u;
    t->format = fmt;
    t->file_size = file_size;
    t->created_sec = ctime_sec > 0 ? ctime_sec : mtime_sec;
    t->modified_sec = mtime_sec;
    if (dur > 0.0f) {
        g_media.library_total_sec += (f64)(dur - old_dur);
        t->duration_sec = dur;
    }
    if (rate > 0u) t->sample_rate = rate;
    if (hash != 0ULL) t->content_hash = hash;
    t->meta_ready = 1u;

    if (old_rel[0] && !media_path_eq(old_rel, rel_or_abs)) {
        rewrite_relpath_refs_locked(old_rel, rel_or_abs, match, is_ext);
    }
    return match;
}

/* Collapse any missing external TrackItem whose file now exists live inside music_dir (or another live track). */
static b32 media_dedupe_missing_external_against_live_locked(void) {
    b32 healed = 0;
    u32 w = 0;
    i32 next_active = g_media.active_track_id;
    f64 total_sec = 0.0;

    for (u32 i = 0; i < g_media.track_count; ++i) {
        TrackItem *m = &g_media.tracks[i];
        i32 live_tid = -1;
        if (m->is_external && m->missing && m->relpath) {
            if (m->content_hash != 0ULL) {
                for (u32 j = 0; j < g_media.track_count; ++j) {
                    if (j != i && !g_media.tracks[j].missing &&
                        g_media.tracks[j].content_hash == m->content_hash) {
                        live_tid = (i32)j;
                        break;
                    }
                }
            }
            if (live_tid < 0) {
                for (u32 j = 0; j < g_media.track_count; ++j) {
                    const TrackItem *cand = &g_media.tracks[j];
                    if (j == i || cand->missing || !cand->relpath) continue;
                    if (media_basename_eq(m->relpath, cand->relpath) &&
                        (m->file_size == 0ULL || cand->file_size == 0ULL || m->file_size == cand->file_size)) {
                        live_tid = (i32)j;
                        break;
                    }
                }
            }
        }
        if (live_tid >= 0) {
            const TrackItem *live = &g_media.tracks[live_tid];
            char old_rel[MEDIA_PATH_MAX];
            s8_copy_z(s8_from_cstr(m->relpath), old_rel, sizeof(old_rel));
            remove_ext_path_locked(old_rel);
            rewrite_relpath_refs_locked(old_rel, live->relpath, -1, live->is_external ? 1 : 0);
            os_mem_free(m->name);
            os_mem_free(m->relpath);
            os_mem_free(m->wave);
            if (g_media.active_track_id == (i32)i) next_active = -1;
            healed = 1;
        } else {
            if (g_media.active_track_id == (i32)i) next_active = (i32)w;
            total_sec += (f64)m->duration_sec;
            if (w != i) g_media.tracks[w] = g_media.tracks[i];
            w++;
        }
    }
    if (healed) {
        g_media.track_count = w;
        g_media.active_track_id = next_active;
        g_media.library_total_sec = total_sec;
    }
    return healed;
}

static void ensure_track_hash_locked(u32 tid) {
    if (tid >= g_media.track_count) return;
    TrackItem *t = &g_media.tracks[tid];
    if (t->content_hash != 0ULL || !g_media.view || !t->relpath) return;
    char full[OS_PATH_MAX];
    if (!media_format_full_path(g_media.view->music_dir, t->relpath, full, sizeof(full))) return;
    t->content_hash = hash_audio_file_fast(full, t->file_size);
    if (g_media.hash_ht && g_media.hash_ht_mask > 0u && t->content_hash != 0ULL) {
        u32 mask = g_media.hash_ht_mask;
        u32 slot = (u32)(t->content_hash ^ (t->content_hash >> 32)) & mask;
        while (g_media.hash_ht[slot] >= 0) slot = (slot + 1u) & mask;
        g_media.hash_ht[slot] = (i32)tid;
    }
}

static CropEntry *find_crop_locked(const char *relpath, u64 content_hash) {
    if (relpath && relpath[0]) {
        for (u32 i = 0; i < g_media.crop_count; ++i) {
            if (g_media.crops[i].relpath && media_path_eq(g_media.crops[i].relpath, relpath)) {
                return &g_media.crops[i];
            }
        }
    }
    if (content_hash != 0ULL) {
        for (u32 i = 0; i < g_media.crop_count; ++i) {
            if (g_media.crops[i].content_hash == content_hash) {
                /* Auto-heal crop filename after track rename. */
                if (relpath && relpath[0]) {
                    char *dup = os_strdup(relpath);
                    if (dup) {
                        os_mem_free(g_media.crops[i].relpath);
                        g_media.crops[i].relpath = dup;
                    }
                }
                return &g_media.crops[i];
            }
        }
    }
    return NULL;
}

static f32 effective_track_duration_locked(u32 tid, f32 *out_cs, f32 *out_ce,
                                           u8 *out_has_crop, b32 *out_is_auto) {
    if (out_cs) *out_cs = 0.0f;
    if (out_ce) *out_ce = 0.0f;
    if (out_has_crop) *out_has_crop = 0;
    if (out_is_auto) *out_is_auto = 0;
    if (tid >= g_media.track_count) return 0.0f;
    const TrackItem *t = &g_media.tracks[tid];
    f32 dur = t->duration_sec;
    const CropEntry *c = NULL;
    if (t->crop_idx >= 0 && (u32)t->crop_idx < g_media.crop_count) {
        c = &g_media.crops[t->crop_idx];
    } else if (g_media.crop_count > 0 && t->crop_idx < -1) {
        c = find_crop_locked(t->relpath, t->content_hash);
    }
    f32 raw_cs = 0.0f;
    f32 raw_ce = 0.0f;
    b32 is_auto = 0;
    if (c) {
        if (c->cleared) return dur;
        raw_cs = c->crop_start_sec;
        raw_ce = c->crop_end_sec;
    } else {
        raw_cs = t->auto_crop_start;
        raw_ce = t->auto_crop_end;
        is_auto = 1;
    }
    f32 cs = Clamp(0.0f, raw_cs, Max(0.0f, dur - 0.05f));
    f32 ce = (raw_ce > cs + 0.05f && (dur <= 0.0f || raw_ce < dur - 0.01f))
        ? raw_ce : 0.0f;
    u8 cropped = (cs > 0.01f || ce > 0.0f) ? 1u : 0u;
    if (out_cs) *out_cs = cs;
    if (out_ce) *out_ce = ce;
    if (out_has_crop) *out_has_crop = cropped;
    if (out_is_auto) *out_is_auto = (cropped && is_auto) ? 1 : 0;
    if (!cropped) return dur;
    f32 end = (ce > 0.0f) ? ce : dur;
    return Max(0.0f, end - cs);
}

static b32 rebind_playlist_ids_locked(void) {
    b32 healed = 0;
    for (u32 i = 0; i < g_media.playlist_count; ++i) {
        char *before = g_media.playlist[i].relpath;
        g_media.playlist[i].track_id = resolve_track_id_locked(
            g_media.playlist[i].relpath,
            g_media.playlist[i].content_hash,
            &g_media.playlist[i].relpath);
        if (g_media.playlist[i].relpath != before) healed = 1;
        if (g_media.playlist[i].track_id >= 0 &&
            g_media.tracks[g_media.playlist[i].track_id].content_hash != 0ULL) {
            g_media.playlist[i].content_hash = g_media.tracks[g_media.playlist[i].track_id].content_hash;
        }
    }
    for (u32 i = 0; i < g_media.crop_count; ++i) {
        char *before = g_media.crops[i].relpath;
        i32 tid = resolve_track_id_locked(
            g_media.crops[i].relpath,
            g_media.crops[i].content_hash,
            &g_media.crops[i].relpath);
        if (g_media.crops[i].relpath != before) healed = 1;
        if (tid >= 0) {
            if (g_media.tracks[tid].content_hash != 0ULL) {
                g_media.crops[i].content_hash = g_media.tracks[tid].content_hash;
            }
        }
    }
    sync_track_flags_locked();
    return healed;
}

/* ---- Iterative Heapsort (O(N log N), zero recursion, handles 100,000+ tracks) ---- */
static int track_cmp_locked(u32 ia, u32 ib) {
    const TrackItem *a = &g_media.tracks[ia];
    const TrackItem *b = &g_media.tracks[ib];
    int cmp = 0;
    if (g_media.sort_col == MEDIA_SORT_LENGTH) {
        if (a->duration_sec < b->duration_sec) cmp = -1;
        else if (a->duration_sec > b->duration_sec) cmp = 1;
    } else if (g_media.sort_col == MEDIA_SORT_CREATED) {
        if (a->created_sec < b->created_sec) cmp = -1;
        else if (a->created_sec > b->created_sec) cmp = 1;
    } else if (g_media.sort_col == MEDIA_SORT_MODIFIED) {
        if (a->modified_sec < b->modified_sec) cmp = -1;
        else if (a->modified_sec > b->modified_sec) cmp = 1;
    }
    if (cmp == 0) cmp = cstr_cmp_ci(a->name, b->name);
    return g_media.sort_desc ? -cmp : cmp;
}

static void sift_down_locked(u32 *arr, u32 start, u32 end) {
    u32 root = start;
    while (root * 2u + 1u <= end) {
        u32 child = root * 2u + 1u;
        u32 swap_idx = root;
        if (track_cmp_locked(arr[swap_idx], arr[child]) < 0) swap_idx = child;
        if (child + 1u <= end && track_cmp_locked(arr[swap_idx], arr[child + 1u]) < 0) swap_idx = child + 1u;
        if (swap_idx == root) return;
        u32 tmp = arr[root];
        arr[root] = arr[swap_idx];
        arr[swap_idx] = tmp;
        root = swap_idx;
    }
}

static void rebuild_filtered_sorted_locked(void) {
    if (g_media.track_count > g_media.filtered_cap) {
        u32 next_cap = g_media.filtered_cap ? g_media.filtered_cap * 2u : 256u;
        while (next_cap < g_media.track_count) next_cap *= 2u;
        u32 *nb = (u32 *)os_mem_realloc(g_media.filtered, (usize)next_cap * sizeof(u32));
        if (!nb) return;
        g_media.filtered = nb;
        g_media.filtered_cap = next_cap;
    }
    u32 count = 0;
    const char *q = g_media.filter_query;
    for (u32 i = 0; i < g_media.track_count; ++i) {
        if (!q[0] || cstr_contains_ci(g_media.tracks[i].name, q) ||
            cstr_contains_ci(g_media.tracks[i].relpath, q)) {
            g_media.filtered[count++] = i;
        }
    }
    g_media.filtered_count = count;
    if (count > 1u) {
        for (i64 start = (i64)(count / 2u) - 1; start >= 0; --start) {
            sift_down_locked(g_media.filtered, (u32)start, count - 1u);
        }
        for (u32 end = count - 1u; end > 0u; --end) {
            u32 tmp = g_media.filtered[end];
            g_media.filtered[end] = g_media.filtered[0];
            g_media.filtered[0] = tmp;
            sift_down_locked(g_media.filtered, 0u, end - 1u);
        }
    }
}

static i32 active_library_filtered_idx_locked(void) {
    if (g_media.active_track_id < 0) return -1;
    for (u32 i = 0; i < g_media.filtered_count; ++i) {
        if (g_media.filtered[i] == (u32)g_media.active_track_id) return (i32)i;
    }
    return -1;
}

/* ---- Dynamic No-Repeat Shuffle Bag (supports both Playlist and Library) ----
 * anchor_first=1: places ref_idx at slot 0 (currently playing track; Next visits 1..n-1).
 * anchor_first=0: excludes ref_idx from slot 0 (fresh bag wrap; avoids back-to-back repeat). */
static void rebuild_shuffle_bag_locked(u32 source, i32 ref_idx, b32 anchor_first) {
    u32 n = (source == MEDIA_SOURCE_LIBRARY) ? g_media.filtered_count : g_media.playlist_count;
    os_mem_free(g_media.shuffle_order);
    g_media.shuffle_order = NULL;
    g_media.shuffle_len = 0;
    g_media.shuffle_pos = 0;
    g_media.shuffle_source = source;
    if (n == 0u) return;
    g_media.shuffle_order = (u32 *)os_mem_alloc((usize)n * sizeof(u32));
    if (!g_media.shuffle_order) return;
    for (u32 i = 0; i < n; ++i) g_media.shuffle_order[i] = i;
    for (u32 i = n - 1u; i > 0u; --i) {
        u32 j = next_rng_u32() % (i + 1u);
        u32 tmp = g_media.shuffle_order[i];
        g_media.shuffle_order[i] = g_media.shuffle_order[j];
        g_media.shuffle_order[j] = tmp;
    }
    if (ref_idx >= 0 && (u32)ref_idx < n && n > 1u) {
        if (anchor_first) {
            for (u32 i = 0; i < n; ++i) {
                if (g_media.shuffle_order[i] == (u32)ref_idx) {
                    u32 tmp = g_media.shuffle_order[0];
                    g_media.shuffle_order[0] = g_media.shuffle_order[i];
                    g_media.shuffle_order[i] = tmp;
                    break;
                }
            }
        } else if (g_media.shuffle_order[0] == (u32)ref_idx) {
            u32 tmp = g_media.shuffle_order[0];
            g_media.shuffle_order[0] = g_media.shuffle_order[n - 1u];
            g_media.shuffle_order[n - 1u] = tmp;
        }
    }
    g_media.shuffle_len = n;
    g_media.shuffle_pos = 0;
}

/* ---- Persistent App-Named State File (os_app_data_dir(app_name)/state.ini) ---- */
static void persist_state_locked(void) {
    const char *app = g_media.app_name[0] ? g_media.app_name : "musicplayer";
    char dir[OS_PATH_MAX], path[OS_PATH_MAX];
    if (!os_app_data_dir(app, dir, sizeof(dir))) return;
    if (cstr_fmt(path, sizeof(path), "%s/state.ini", dir) >= sizeof(path)) return;

    OutBuf out;
    out_init(&out, 4096);
    out_fmt(&out, "# Music Player persistent library state (UTF-8)\n");
    if (g_media.view && g_media.view->music_dir[0]) {
        out_fmt(&out, "dir\t%s\n", g_media.view->music_dir);
    }
    for (u32 i = 0; i < g_media.ext_count; ++i) {
        if (g_media.ext_paths[i] && g_media.ext_paths[i][0]) {
            out_fmt(&out, "ext\t%s\n", g_media.ext_paths[i]);
        }
    }
    out_fmt(&out, "opt\t%u\t%d\t%.3f\t%d\t%u\t%d\t%.1f\n",
            g_media.loop_mode, g_media.shuffle ? 1 : 0, (f64)g_media.volume,
            g_media.muted ? 1 : 0, g_media.sort_col, g_media.sort_desc ? 1 : 0,
            (f64)(g_media.font_px > 0.0f ? g_media.font_px : 14.0f));
    for (u32 i = 0; i < g_media.playlist_count; ++i) {
        out_fmt(&out, "pl\t%016llx\t%s\n",
                (u64)g_media.playlist[i].content_hash,
                g_media.playlist[i].relpath ? g_media.playlist[i].relpath : "");
    }
    for (u32 i = 0; i < g_media.crop_count; ++i) {
        if (g_media.crops[i].cleared) {
            out_fmt(&out, "nocrop\t%016llx\t%s\n",
                    (u64)g_media.crops[i].content_hash,
                    g_media.crops[i].relpath ? g_media.crops[i].relpath : "");
        } else {
            out_fmt(&out, "crop\t%016llx\t%.3f\t%.3f\t%s\n",
                    (u64)g_media.crops[i].content_hash,
                    (f64)g_media.crops[i].crop_start_sec,
                    (f64)g_media.crops[i].crop_end_sec,
                    g_media.crops[i].relpath ? g_media.crops[i].relpath : "");
        }
    }
    os_file_write_atomic(path, out.data ? out.data : "", out.len);
    out_free(&out);
}

static u64 parse_hex_u64(s8 tok) {
    u64 v = 0;
    return s8_parse_hex64(tok, &v) ? v : 0ULL;
}

static f32 parse_f32_s8(s8 tok) {
    f64 v = 0.0;
    return s8_parse_f64(tok, &v) ? (f32)v : 0.0f;
}

static void apply_crop_cmd_locked(f32 cs, f32 ce, b32 is_auto) {
    g_media.cmd_crop_start = cs;
    g_media.cmd_crop_end = ce;
    g_media.cmd_mask |= MEDIA_CMD_BIT_CROP;
    if (g_media.view) {
        g_media.view->crop_start_sec = cs;
        g_media.view->crop_end_sec = ce;
        g_media.view->crop_is_auto = is_auto;
    }
    os_cond_signal(g_media.cv);
}

static void push_playlist_entry_locked(const char *relpath, u64 hash, i32 tid) {
    if (!relpath || !relpath[0]) return;
    if (g_media.playlist_count == g_media.playlist_cap) {
        u32 next_cap = g_media.playlist_cap ? g_media.playlist_cap * 2u : 64u;
        PlaylistEntry *grown = (PlaylistEntry *)os_mem_realloc(
            g_media.playlist, (usize)next_cap * sizeof(*grown));
        if (!grown) return;
        g_media.playlist = grown;
        g_media.playlist_cap = next_cap;
    }
    PlaylistEntry *e = &g_media.playlist[g_media.playlist_count++];
    e->relpath = os_strdup(relpath);
    e->content_hash = hash;
    e->track_id = tid;
    if (tid >= 0 && (u32)tid < g_media.track_count) {
        g_media.tracks[tid].in_playlist = 1;
    }
}

static void upsert_crop_entry_locked(const char *relpath, u64 hash, f32 cs, f32 ce, u8 cleared) {
    if (!relpath || !relpath[0]) return;
    CropEntry *ex = find_crop_locked(relpath, hash);
    if (ex) {
        ex->crop_start_sec = cs;
        ex->crop_end_sec = ce;
        ex->cleared = cleared;
        if (hash) ex->content_hash = hash;
        i32 tid = resolve_track_id_locked(ex->relpath, ex->content_hash, NULL);
        if (tid >= 0 && (u32)tid < g_media.track_count) {
            g_media.tracks[tid].crop_idx = (i32)(ex - g_media.crops);
        }
        return;
    }
    if (g_media.crop_count == g_media.crop_cap) {
        u32 next_cap = g_media.crop_cap ? g_media.crop_cap * 2u : 64u;
        CropEntry *grown = (CropEntry *)os_mem_realloc(
            g_media.crops, (usize)next_cap * sizeof(*grown));
        if (!grown) return;
        g_media.crops = grown;
        g_media.crop_cap = next_cap;
    }
    u32 idx = g_media.crop_count++;
    CropEntry *e = &g_media.crops[idx];
    e->relpath = os_strdup(relpath);
    e->content_hash = hash;
    e->crop_start_sec = cs;
    e->crop_end_sec = ce;
    e->cleared = cleared;
    i32 tid = resolve_track_id_locked(relpath, hash, NULL);
    if (tid >= 0 && (u32)tid < g_media.track_count) {
        g_media.tracks[tid].crop_idx = (i32)idx;
    }
}

static void load_persisted_state_locked(char *out_saved_dir, usize saved_dir_cap) {
    if (out_saved_dir && saved_dir_cap > 0) out_saved_dir[0] = '\0';
    const char *app = g_media.app_name[0] ? g_media.app_name : "musicplayer";
    char dir[OS_PATH_MAX], path[OS_PATH_MAX];
    if (!os_app_data_dir(app, dir, sizeof(dir))) return;
    if (cstr_fmt(path, sizeof(path), "%s/state.ini", dir) >= sizeof(path)) return;
    usize bytes = 0;
    u8 *data = os_file_read_alloc(path, MB(16), &bytes);
    if (!data) return;

    free_playlist_entries(g_media.playlist, g_media.playlist_count);
    g_media.playlist = NULL;
    g_media.playlist_count = g_media.playlist_cap = 0;
    free_crop_entries(g_media.crops, g_media.crop_count);
    g_media.crops = NULL;
    g_media.crop_count = g_media.crop_cap = 0;
    free_ext_paths_locked();

    s8 rem = s8_from_parts(data, (isize)bytes);
    while (rem.len > 0) {
        s8_cut_result ln = s8_cut(rem, '\n');
        rem = ln.tail;
        s8 line = ln.head;
        if (line.len > 0 && line.data[line.len - 1] == '\r') line.len--;
        if (line.len == 0 || line.data[0] == '#') continue;
        s8_cut_result c0 = s8_cut(line, '\t');
        if (!c0.ok) continue;
        if (s8_eq(c0.head, s8_lit("dir"))) {
            if (out_saved_dir && saved_dir_cap > 0) s8_copy_z(c0.tail, out_saved_dir, saved_dir_cap);
        } else if (s8_eq(c0.head, s8_lit("ext"))) {
            if (c0.tail.len > 0) {
                char ep[OS_PATH_MAX];
                s8_copy_z(c0.tail, ep, sizeof(ep));
                push_ext_path_locked(ep);
            }
        } else if (s8_eq(c0.head, s8_lit("opt"))) {
            s8 r = c0.tail;
            s8_cut_result t1 = s8_cut(r, '\t');
            s8_cut_result t2 = s8_cut(t1.tail, '\t');
            s8_cut_result t3 = s8_cut(t2.tail, '\t');
            s8_cut_result t4 = s8_cut(t3.tail, '\t');
            s8_cut_result t5 = s8_cut(t4.tail, '\t');
            s8_cut_result t6 = t5.ok ? s8_cut(t5.tail, '\t') : (s8_cut_result){0};
            i64 lm = 0, sh = 0, mt = 0, sc = MEDIA_SORT_CREATED, sd = 1;
            if (s8_parse_i64(t1.head, &lm)) g_media.loop_mode = (u32)Clamp(0, (i32)lm, 2);
            if (s8_parse_i64(t2.head, &sh)) g_media.shuffle = sh ? 1 : 0;
            g_media.volume = Clamp(0.0f, parse_f32_s8(t3.head), 1.0f);
            if (s8_parse_i64(t4.head, &mt)) g_media.muted = mt ? 1 : 0;
            if (t5.ok && s8_parse_i64(t5.head, &sc)) g_media.sort_col = (u32)Clamp(0, (i32)sc, 3);
            if (t6.ok) {
                if (s8_parse_i64(t6.head, &sd)) g_media.sort_desc = sd ? 1 : 0;
                f32 fp = parse_f32_s8(t6.tail);
                if (fp >= 10.0f && fp <= 28.0f) g_media.font_px = fp;
            } else if (t5.ok && s8_parse_i64(t5.tail, &sd)) {
                g_media.sort_desc = sd ? 1 : 0;
            }
        } else if (s8_eq(c0.head, s8_lit("pl"))) {
            s8_cut_result c1 = s8_cut(c0.tail, '\t');
            if (c1.ok && c1.tail.len > 0) {
                char rel[OS_PATH_MAX];
                s8_copy_z(c1.tail, rel, sizeof(rel));
                u64 h = parse_hex_u64(c1.head);
                push_playlist_entry_locked(rel, h, -1);
            }
        } else if (s8_eq(c0.head, s8_lit("crop"))) {
            s8_cut_result c1 = s8_cut(c0.tail, '\t');
            s8_cut_result c2 = s8_cut(c1.tail, '\t');
            s8_cut_result c3 = s8_cut(c2.tail, '\t');
            if (c1.ok && c2.ok && c3.ok && c3.tail.len > 0) {
                char rel[OS_PATH_MAX];
                s8_copy_z(c3.tail, rel, sizeof(rel));
                u64 h = parse_hex_u64(c1.head);
                f32 cs = parse_f32_s8(c2.head);
                f32 ce = parse_f32_s8(c3.head);
                u8 cleared = (cs <= 0.01f && ce <= 0.01f) ? 1u : 0u;
                upsert_crop_entry_locked(rel, h, cs, ce, cleared);
            }
        } else if (s8_eq(c0.head, s8_lit("nocrop"))) {
            s8_cut_result c1 = s8_cut(c0.tail, '\t');
            if (c1.ok && c1.tail.len > 0) {
                char rel[OS_PATH_MAX];
                s8_copy_z(c1.tail, rel, sizeof(rel));
                u64 h = parse_hex_u64(c1.head);
                upsert_crop_entry_locked(rel, h, 0.0f, 0.0f, 1u);
            }
        }
    }
    os_mem_free(data);
    g_media.state_loaded = 1;
}

/* Forward declaration for undo restore. */
static b32 queue_open_track_locked(u32 tid, u32 source, i32 pl_idx, f32 start_override);

/* ---- Dynamic Undo Stack (synced with AppState.media_undo_cursor) ---- */
static void stamp_live_playback_on_current_snap_locked(void) {
    if (g_media.undo_cursor < 0 || g_media.undo_cursor >= g_media.undo_count || !g_media.view) return;
    MediaUndoSnap *cur = &g_media.undo_snaps[g_media.undo_cursor];
    if (g_media.eof_advanced && g_media.view->has_track &&
        g_media.active_track_id >= 0 && (u32)g_media.active_track_id < g_media.track_count) {
        const TrackItem *t = &g_media.tracks[g_media.active_track_id];
        cur->play_source = g_media.play_source;
        cur->playlist_playing_idx = g_media.playlist_playing_idx;
        cur->active_hash = t->content_hash;
        s8_copy_z(s8_from_cstr(t->relpath), cur->active_relpath, sizeof(cur->active_relpath));
        cur->position_sec = g_media.view->position_sec;
        cur->has_track = 1;
        cur->paused = g_media.view->paused;
        g_media.eof_advanced = 0;
        return;
    }
    if (cur->has_track && g_media.view->has_track && cur->active_hash == g_media.view->track_hash) {
        cur->position_sec = g_media.view->position_sec;
    }
}

static void capture_undo_snap_locked(MediaUndoSnap *dst, u8 snap_kind) {
    MemoryZero(dst, sizeof(*dst));
    if (g_media.playlist_count > 0) {
        dst->playlist = (PlaylistEntry *)os_mem_calloc(g_media.playlist_count, sizeof(PlaylistEntry));
        if (dst->playlist) {
            dst->playlist_count = g_media.playlist_count;
            for (u32 i = 0; i < g_media.playlist_count; ++i) {
                dst->playlist[i].relpath = os_strdup(g_media.playlist[i].relpath);
                dst->playlist[i].content_hash = g_media.playlist[i].content_hash;
                dst->playlist[i].track_id = g_media.playlist[i].track_id;
            }
        }
    }
    if (g_media.crop_count > 0) {
        dst->crops = (CropEntry *)os_mem_calloc(g_media.crop_count, sizeof(CropEntry));
        if (dst->crops) {
            dst->crop_count = g_media.crop_count;
            for (u32 i = 0; i < g_media.crop_count; ++i) {
                dst->crops[i].relpath = os_strdup(g_media.crops[i].relpath);
                dst->crops[i].content_hash = g_media.crops[i].content_hash;
                dst->crops[i].crop_start_sec = g_media.crops[i].crop_start_sec;
                dst->crops[i].crop_end_sec = g_media.crops[i].crop_end_sec;
                dst->crops[i].cleared = g_media.crops[i].cleared;
            }
        }
    }
    if (g_media.ext_count > 0) {
        dst->ext_paths = (char **)os_mem_calloc(g_media.ext_count, sizeof(char *));
        if (dst->ext_paths) {
            dst->ext_count = g_media.ext_count;
            for (u32 i = 0; i < g_media.ext_count; ++i) {
                dst->ext_paths[i] = os_strdup(g_media.ext_paths[i]);
            }
        }
    }
    if (g_media.view && g_media.view->music_dir[0]) {
        s8_copy_z(s8_from_cstr(g_media.view->music_dir), dst->music_dir, sizeof(dst->music_dir));
    }
    dst->play_source = g_media.play_source;
    dst->playlist_playing_idx = g_media.playlist_playing_idx;
    dst->has_track = g_media.view ? g_media.view->has_track : 0;
    dst->paused = g_media.view ? g_media.view->paused : 0;
    dst->position_sec = g_media.view ? g_media.view->position_sec : 0.0f;
    dst->snap_kind = snap_kind;
    if (dst->has_track && g_media.active_track_id >= 0 && (u32)g_media.active_track_id < g_media.track_count) {
        const TrackItem *t = &g_media.tracks[g_media.active_track_id];
        dst->active_hash = t->content_hash;
        s8_copy_z(s8_from_cstr(t->relpath), dst->active_relpath, sizeof(dst->active_relpath));
    }
}

static void record_undo_point_locked(u8 snap_kind) {
    /* Truncate any redo tail above undo_cursor. */
    i32 next_seq = (g_media.undo_cursor >= 0 && g_media.undo_cursor < g_media.undo_count)
        ? (g_media.undo_snaps[g_media.undo_cursor].seq_id + 1) : 0;
    for (i32 i = g_media.undo_cursor + 1; i < g_media.undo_count; ++i) {
        free_undo_snap(&g_media.undo_snaps[i]);
    }
    g_media.undo_count = g_media.undo_cursor + 1;
    if (g_media.undo_count >= MEDIA_UNDO_MAX_HIST) {
        free_undo_snap(&g_media.undo_snaps[0]);
        MemoryMove(&g_media.undo_snaps[0], &g_media.undo_snaps[1],
                   (usize)(MEDIA_UNDO_MAX_HIST - 1) * sizeof(MediaUndoSnap));
        MemoryZero(&g_media.undo_snaps[MEDIA_UNDO_MAX_HIST - 1], sizeof(MediaUndoSnap));
        g_media.undo_count = MEDIA_UNDO_MAX_HIST - 1;
        g_media.undo_cursor = g_media.undo_count - 1;
    }
    capture_undo_snap_locked(&g_media.undo_snaps[g_media.undo_count], snap_kind);
    g_media.undo_snaps[g_media.undo_count].seq_id = next_seq;
    g_media.undo_cursor = g_media.undo_count;
    g_media.undo_count++;
    g_media.eof_advanced = 0;
}

static void init_undo_baseline_locked(void) {
    for (i32 i = 0; i < g_media.undo_count; ++i) free_undo_snap(&g_media.undo_snaps[i]);
    g_media.undo_count = 0;
    g_media.undo_cursor = -1;
    record_undo_point_locked(MEDIA_SNAP_STRUCTURAL);
}

static void restore_undo_snap_locked(i32 idx) {
    if (idx < 0 || idx >= g_media.undo_count) return;
    i32 old_cursor = g_media.undo_cursor;
    b32 step_was_playback = 0;
    if (idx < old_cursor) {
        for (i32 k = idx + 1; k <= old_cursor && k < g_media.undo_count; ++k) {
            if (g_media.undo_snaps[k].snap_kind == MEDIA_SNAP_PLAYBACK) step_was_playback = 1;
        }
    } else if (idx > old_cursor) {
        for (i32 k = old_cursor + 1; k <= idx && k < g_media.undo_count; ++k) {
            if (g_media.undo_snaps[k].snap_kind == MEDIA_SNAP_PLAYBACK) step_was_playback = 1;
        }
    }
    i32 prev_tid = g_media.active_track_id;
    b32 prev_has = g_media.view ? g_media.view->has_track : 0;
    b32 prev_paused = g_media.view ? g_media.view->paused : 0;

    const MediaUndoSnap *s = &g_media.undo_snaps[idx];
    free_playlist_entries(g_media.playlist, g_media.playlist_count);
    g_media.playlist = NULL;
    g_media.playlist_count = g_media.playlist_cap = 0;
    for (u32 i = 0; i < s->playlist_count; ++i) {
        push_playlist_entry_locked(s->playlist[i].relpath, s->playlist[i].content_hash, s->playlist[i].track_id);
    }
    free_crop_entries(g_media.crops, g_media.crop_count);
    g_media.crops = NULL;
    g_media.crop_count = g_media.crop_cap = 0;
    for (u32 i = 0; i < s->crop_count; ++i) {
        upsert_crop_entry_locked(s->crops[i].relpath, s->crops[i].content_hash,
                                 s->crops[i].crop_start_sec, s->crops[i].crop_end_sec,
                                 s->crops[i].cleared);
    }
    free_ext_paths_locked();
    for (u32 i = 0; i < s->ext_count; ++i) {
        if (s->ext_paths[i] && s->ext_paths[i][0]) push_ext_path_locked(s->ext_paths[i]);
    }

    b32 dir_changed = (s->music_dir[0] && g_media.view && !media_path_eq(g_media.view->music_dir, s->music_dir)) ? 1 : 0;
    if (dir_changed) {
        s8_copy_z(s8_from_cstr(s->music_dir), g_media.view->music_dir, sizeof(g_media.view->music_dir));
        g_media.lib_offset = 0;
        __atomic_add_fetch(&g_media.scan_gen, 1u, __ATOMIC_ACQ_REL);
    } else {
        /* Reconcile external tracks in g_media.tracks with the restored ext_paths list. */
        b32 tracks_changed = 0;
        u32 tw = 0;
        i32 next_active = g_media.active_track_id;
        f64 total_sec = 0.0;
        for (u32 i = 0; i < g_media.track_count; ++i) {
            TrackItem *t = &g_media.tracks[i];
            if (t->is_external && !has_ext_path_locked(t->relpath)) {
                os_mem_free(t->name);
                os_mem_free(t->relpath);
                os_mem_free(t->wave);
                if (g_media.active_track_id == (i32)i) next_active = -1;
                tracks_changed = 1;
            } else {
                if (g_media.active_track_id == (i32)i) next_active = (i32)tw;
                total_sec += (f64)t->duration_sec;
                if (tw != i) g_media.tracks[tw] = g_media.tracks[i];
                tw++;
            }
        }
        g_media.track_count = tw;
        g_media.active_track_id = next_active;
        g_media.library_total_sec = total_sec;

        for (u32 i = 0; i < g_media.ext_count; ++i) {
            const char *ep = g_media.ext_paths[i];
            if (!ep || !ep[0]) continue;
            if (resolve_track_id_locked(ep, 0ULL, NULL) >= 0) continue;
            u8 fmt = detect_audio_format(ep);
            if (fmt == MEDIA_FMT_UNKNOWN) continue;
            if (g_media.track_count == g_media.track_cap) {
                u32 next_cap = g_media.track_cap ? g_media.track_cap * 2u : 64u;
                TrackItem *grown = (TrackItem *)os_mem_realloc(g_media.tracks, (usize)next_cap * sizeof(*grown));
                if (!grown) break;
                g_media.tracks = grown;
                g_media.track_cap = next_cap;
            }
            OsStat est;
            b32 present = (os_stat(ep, &est) && est.exists && est.is_file) ? 1 : 0;
            TrackItem *t = &g_media.tracks[g_media.track_count++];
            MemoryZero(t, sizeof(*t));
            t->name = os_strdup(media_basename(ep));
            t->relpath = os_strdup(ep);
            t->relpath_hash = media_path_hash(ep);
            t->format = fmt;
            t->crop_idx = -1;
            t->is_external = 1u;
            t->meta_ready = 1u;
            if (present) {
                f32 d = 0.0f;
                u32 sr = 48000u;
                media_codec_probe(ep, fmt, &d, &sr);
                t->duration_sec = d;
                t->sample_rate = sr;
                t->file_size = est.size;
                t->created_sec = est.ctime_sec > 0 ? est.ctime_sec : est.mtime_sec;
                t->modified_sec = est.mtime_sec;
                t->content_hash = hash_audio_file_fast(ep, est.size);
                g_media.library_total_sec += (f64)d;
            } else {
                t->missing = 1u;
                t->sample_rate = 48000u;
            }
            tracks_changed = 1;
        }
        if (tracks_changed) {
            rebuild_track_indices_locked();
            rebuild_filtered_sorted_locked();
        }
    }
    g_media.undo_cursor = idx;
    g_media.eof_advanced = 0;
    rebind_playlist_ids_locked();

    /* Restore playback state seamlessly when the same track stays active, or reopen when changed. */
    if (!s->has_track) {
        if (prev_has || g_media.active_track_id >= 0) {
            g_media.play_source = MEDIA_SOURCE_NONE;
            g_media.active_track_id = -1;
            g_media.playlist_playing_idx = -1;
            g_media.cmd_mask = MEDIA_CMD_BIT_STOP;
            if (g_media.view) {
                g_media.view->has_track = 0;
                g_media.view->playing = 0;
                g_media.view->paused = 0;
                g_media.view->position_sec = 0.0f;
            }
            os_cond_signal(g_media.cv);
        }
    } else {
        i32 tid = resolve_track_id_locked(s->active_relpath, s->active_hash, NULL);
        u32 use_src = s->play_source;
        i32 use_pl_idx = s->playlist_playing_idx;
        if (use_src == MEDIA_SOURCE_PLAYLIST) {
            if (use_pl_idx < 0 || (u32)use_pl_idx >= g_media.playlist_count ||
                g_media.playlist[use_pl_idx].track_id != tid) {
                use_pl_idx = -1;
                for (u32 p = 0; p < g_media.playlist_count; ++p) {
                    if (g_media.playlist[p].track_id == tid) {
                        use_pl_idx = (i32)p;
                        break;
                    }
                }
                if (use_pl_idx < 0) use_src = MEDIA_SOURCE_LIBRARY;
            }
        } else {
            use_pl_idx = -1;
            if (use_src == MEDIA_SOURCE_NONE && tid >= 0) use_src = MEDIA_SOURCE_LIBRARY;
        }

        if (tid >= 0 && (u32)tid < g_media.track_count) {
            if (prev_has && prev_tid == tid) {
                /* Same track: update context & crop without restarting audio. */
                g_media.play_source = use_src;
                g_media.playlist_playing_idx = use_pl_idx;
                f32 cs = 0.0f, ce = 0.0f;
                b32 is_auto = 0;
                effective_track_duration_locked((u32)tid, &cs, &ce, NULL, &is_auto);
                apply_crop_cmd_locked(cs, ce, is_auto);
                if (step_was_playback && g_media.view) {
                    f32 dur = g_media.view->duration_sec > 0.0f
                            ? g_media.view->duration_sec : g_media.tracks[tid].duration_sec;
                    f32 eff_end = (ce > cs + 0.05f) ? ce : dur;
                    f32 clamped = Clamp(cs, s->position_sec, Max(cs, eff_end));
                    f32 diff = clamped - g_media.view->position_sec;
                    if (diff < 0.0f) diff = -diff;
                    if (diff > 0.05f) {
                        g_media.cmd_seek_sec = clamped;
                        g_media.cmd_mask |= MEDIA_CMD_BIT_SEEK;
                        g_media.view->position_sec = clamped;
                    }
                    if (s->paused != prev_paused) {
                        g_media.cmd_paused = s->paused ? 1 : 0;
                        g_media.cmd_mask |= MEDIA_CMD_BIT_PAUSE;
                        g_media.view->paused = g_media.cmd_paused;
                        g_media.view->playing = g_media.cmd_paused ? 0 : 1;
                    }
                    os_cond_signal(g_media.cv);
                } else if (s->paused != prev_paused && g_media.view) {
                    g_media.cmd_paused = s->paused ? 1 : 0;
                    g_media.cmd_mask |= MEDIA_CMD_BIT_PAUSE;
                    g_media.view->paused = g_media.cmd_paused;
                    g_media.view->playing = g_media.cmd_paused ? 0 : 1;
                    os_cond_signal(g_media.cv);
                }
            } else {
                queue_open_track_locked((u32)tid, use_src, use_pl_idx, s->position_sec);
                if (s->paused && g_media.view) {
                    g_media.cmd_paused = 1;
                    g_media.cmd_mask |= MEDIA_CMD_BIT_PAUSE;
                    g_media.view->paused = 1;
                    g_media.view->playing = 0;
                    os_cond_signal(g_media.cv);
                }
            }
        }
    }

    if (g_media.play_source == MEDIA_SOURCE_LIBRARY) {
        rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, active_library_filtered_idx_locked(), 1);
    } else {
        rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, g_media.playlist_playing_idx, 1);
    }
    persist_state_locked();
    if (dir_changed && g_media.scanner) {
        MediaScanReq sreq;
        MemoryZero(&sreq, sizeof(sreq));
        sreq.mode = MEDIA_SCAN_FULL;
        s8_copy_z(s8_from_cstr(s->music_dir), sreq.dir, sizeof(sreq.dir));
        os_worker_submit(g_media.scanner, &sreq);
    }
}

/* ---- Populate Windowed Viewport into Shared MediaView (O(visible rows)) ---- */
static void publish_view_locked(void) {
    MediaView *v = g_media.view;
    if (!v) return;
    v->total_tracks = g_media.track_count;
    v->filtered_tracks = g_media.filtered_count;
    v->library_total_sec = g_media.library_total_sec;
    v->sort_col = g_media.sort_col;
    v->sort_desc = g_media.sort_desc;
    s8_copy_z(s8_from_cstr(g_media.filter_query), v->filter_query, sizeof(v->filter_query));

    u32 lib_missing = 0;
    for (u32 i = 0; i < g_media.track_count; ++i) {
        if (g_media.tracks[i].missing) lib_missing++;
    }
    v->missing_tracks = lib_missing;

    /* Compute total playlist effective (cropped) runtime & missing count. */
    f64 pl_total = 0.0;
    u32 pl_missing = 0;
    for (u32 i = 0; i < g_media.playlist_count; ++i) {
        i32 tid = g_media.playlist[i].track_id;
        if (tid >= 0 && (u32)tid < g_media.track_count && !g_media.tracks[tid].missing) {
            pl_total += (f64)effective_track_duration_locked((u32)tid, NULL, NULL, NULL, NULL);
        } else {
            pl_missing++;
        }
    }
    v->playlist_count = g_media.playlist_count;
    v->playlist_missing = pl_missing;
    v->playlist_total_sec = pl_total;
    v->playlist_playing_idx = g_media.playlist_playing_idx;
    v->lib_playing_idx = active_library_filtered_idx_locked();
    v->crop_count = g_media.crop_count;
    v->play_source = g_media.play_source;
    v->loop_mode = g_media.loop_mode;
    v->shuffle = g_media.shuffle;
    v->volume = g_media.volume;
    v->font_px = g_media.font_px > 0.0f ? g_media.font_px : 14.0f;
    v->muted = g_media.muted;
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
        effective_track_duration_locked(tid, &r->crop_start_sec, &r->crop_end_sec, &r->has_crop, NULL);
        r->in_playlist = t->in_playlist;
        r->is_playing = (g_media.play_source == MEDIA_SOURCE_LIBRARY &&
                         g_media.active_track_id == (i32)tid) ? 1u : 0u;
        r->missing = t->missing;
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
            r->missing = t->missing;
            effective_track_duration_locked((u32)pe->track_id, &r->crop_start_sec, &r->crop_end_sec, &r->has_crop, NULL);
        } else {
            r->track_id = 0xFFFFFFFFu;
            r->missing = 1u;
            const char *sl = pe->relpath ? cstr_find_last_char(pe->relpath, '/') : NULL;
            const char *bn = (sl && sl[1]) ? (sl + 1) : (pe->relpath ? pe->relpath : "(missing)");
            s8_copy_z(s8_from_cstr(bn), r->name, sizeof(r->name));
        }
        r->in_playlist = 1;
        r->is_playing = (g_media.play_source == MEDIA_SOURCE_PLAYLIST &&
                         g_media.playlist_playing_idx == (i32)pidx) ? 1u : 0u;
    }
    bump_view_rev();
}

static b32 queue_open_track_locked(u32 tid, u32 source, i32 pl_idx, f32 start_override) {
    if (tid >= g_media.track_count) return 0;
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
    ensure_track_hash_locked(tid);
    t = &g_media.tracks[tid];
    f32 cs = 0.0f, ce = 0.0f;
    b32 is_auto = 0;
    effective_track_duration_locked(tid, &cs, &ce, NULL, &is_auto);
    const CropEntry *ce_entry = find_crop_locked(t->relpath, t->content_hash);
    b32 need_head_probe = (!ce_entry && t->auto_analyzed == 0 && start_override < 0.0f) ? 1 : 0;

    g_media.play_source = source;
    g_media.active_track_id = (i32)tid;
    g_media.playlist_playing_idx = (source == MEDIA_SOURCE_PLAYLIST) ? pl_idx : -1;

    s8_copy_z(s8_from_cstr(full_check), g_media.cmd_full_path, sizeof(g_media.cmd_full_path));
    s8_copy_z(s8_from_cstr(t->relpath), g_media.cmd_relpath, sizeof(g_media.cmd_relpath));
    s8_copy_z(s8_from_cstr(t->name), g_media.cmd_name, sizeof(g_media.cmd_name));
    g_media.cmd_hash = t->content_hash;
    g_media.cmd_fmt = t->format;
    g_media.cmd_crop_start = cs;
    g_media.cmd_crop_end = ce;
    g_media.cmd_open_start_sec = (start_override >= 0.0f) ? start_override : cs;
    g_media.cmd_probe_auto_head = need_head_probe;
    g_media.cmd_mask &= ~(MEDIA_CMD_BIT_STOP | MEDIA_CMD_BIT_SEEK | MEDIA_CMD_BIT_PAUSE);
    g_media.cmd_mask |= MEDIA_CMD_BIT_OPEN;

    /* Optimistic immediate UI telemetry update (zero-latency visual feedback!). */
    g_media.view->has_track = 1;
    g_media.view->playing = 1;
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
        MemoryCopy(g_media.view->wave_peak, t->wave->peak, MEDIA_WAVE_BINS);
        MemoryCopy(g_media.view->wave_rms,  t->wave->rms,  MEDIA_WAVE_BINS);
        MemoryCopy(g_media.view->wave_freq, t->wave->freq, MEDIA_WAVE_BINS);
        g_media.view->wave_thresh_u8 = t->wave->thresh_u8;
        g_media.view->wave_track_hash = t->content_hash;
        g_media.view->wave_ready = 1;
    } else {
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
            areq.content_hash = t->content_hash;
            areq.format = t->format;
            os_worker_submit(g_media.analyzer, &areq);
        }
    }

    publish_view_locked();
    os_cond_signal(g_media.cv);
    return 1;
}

static void advance_track_locked(int direction, int from_eof) {
    u32 src = g_media.play_source;
    if (from_eof && g_media.loop_mode == MEDIA_LOOP_ONE && g_media.active_track_id >= 0) {
        if (src == MEDIA_SOURCE_PLAYLIST && g_media.playlist_playing_idx >= 0 &&
            (u32)g_media.playlist_playing_idx < g_media.playlist_count) {
            i32 tid = g_media.playlist[g_media.playlist_playing_idx].track_id;
            if (tid >= 0) {
                queue_open_track_locked((u32)tid, MEDIA_SOURCE_PLAYLIST, g_media.playlist_playing_idx, -1.0f);
            }
        } else if ((u32)g_media.active_track_id < g_media.track_count) {
            queue_open_track_locked((u32)g_media.active_track_id, src, g_media.playlist_playing_idx, -1.0f);
        }
        return;
    }

    if (src != MEDIA_SOURCE_PLAYLIST && src != MEDIA_SOURCE_LIBRARY) return;
    u32 n = (src == MEDIA_SOURCE_PLAYLIST) ? g_media.playlist_count : g_media.filtered_count;
    if (n == 0u) return;

    i32 cur = (src == MEDIA_SOURCE_PLAYLIST) ? g_media.playlist_playing_idx : active_library_filtered_idx_locked();
    i32 next_idx = -1;
    if (g_media.shuffle) {
        if (g_media.shuffle_source != src || g_media.shuffle_len != n || !g_media.shuffle_order ||
            (cur >= 0 && (g_media.shuffle_pos >= g_media.shuffle_len ||
                          g_media.shuffle_order[g_media.shuffle_pos] != (u32)cur))) {
            rebuild_shuffle_bag_locked(src, cur, 1);
        }
        if (direction >= 0) {
            g_media.shuffle_pos++;
            if (g_media.shuffle_pos >= g_media.shuffle_len) {
                if (g_media.loop_mode == MEDIA_LOOP_ALL || !from_eof) {
                    rebuild_shuffle_bag_locked(src, cur, 0);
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
                if (queue_open_track_locked((u32)tid, MEDIA_SOURCE_PLAYLIST, next_idx, -1.0f)) {
                    if (any_missing) publish_view_locked();
                    return;
                }
            }
            any_missing = 1;
            next_idx = (direction >= 0)
                ? (i32)(((u32)next_idx + 1u) % n)
                : (i32)(((u32)next_idx + n - 1u) % n);
        }
        if (any_missing && g_media.view) {
            cstr_fmt(g_media.view->error_text, sizeof(g_media.view->error_text),
                     "No playable songs found (playlist files missing on disk)");
            publish_view_locked();
        }
    } else if (next_idx >= 0 && (u32)next_idx < g_media.filtered_count) {
        b32 any_missing = 0;
        for (u32 tries = 0; tries < n && next_idx >= 0; ++tries) {
            u32 tid = g_media.filtered[next_idx];
            if (tid < g_media.track_count && !g_media.tracks[tid].missing) {
                if (queue_open_track_locked(tid, MEDIA_SOURCE_LIBRARY, -1, -1.0f)) {
                    if (any_missing) publish_view_locked();
                    return;
                }
            }
            any_missing = 1;
            next_idx = (direction >= 0)
                ? (i32)(((u32)next_idx + 1u) % n)
                : (i32)(((u32)next_idx + n - 1u) % n);
        }
        if (any_missing && g_media.view) {
            cstr_fmt(g_media.view->error_text, sizeof(g_media.view->error_text),
                     "No playable songs found (library files missing on disk)");
            publish_view_locked();
        }
    }
}

/* ---- Persistent Metadata Cache (os_app_data_dir(app)/meta.tsv) ---- */
typedef struct {
    char *relpath;
    u64   relpath_hash;
    u64   file_size;
    i64   mtime_sec;
    f32   duration_sec;
    u32   sample_rate;
    u64   content_hash;
} MetaCacheEntry;

typedef struct {
    MetaCacheEntry *entries;
    u32             count;
    u32             cap;
    i32            *ht;
    u32             ht_mask;
} MetaCache;

static void meta_cache_free(MetaCache *mc) {
    if (!mc) return;
    for (u32 i = 0; i < mc->count; ++i) os_mem_free(mc->entries[i].relpath);
    os_mem_free(mc->entries);
    os_mem_free(mc->ht);
    MemoryZero(mc, sizeof(*mc));
}

static void meta_cache_rebuild_ht(MetaCache *mc) {
    os_mem_free(mc->ht);
    mc->ht = NULL;
    mc->ht_mask = 0u;
    if (mc->count == 0u) return;
    u32 cap = 64u;
    while (cap < mc->count * 2u) cap *= 2u;
    i32 *ht = (i32 *)os_mem_alloc((usize)cap * sizeof(i32));
    if (!ht) return;
    for (u32 i = 0; i < cap; ++i) ht[i] = -1;
    u32 mask = cap - 1u;
    for (u32 i = 0; i < mc->count; ++i) {
        u64 h = mc->entries[i].relpath_hash;
        u32 slot = (u32)(h ^ (h >> 32)) & mask;
        while (ht[slot] >= 0) slot = (slot + 1u) & mask;
        ht[slot] = (i32)i;
    }
    mc->ht = ht;
    mc->ht_mask = mask;
}

static void meta_cache_push(MetaCache *mc, const char *relpath, u64 size, i64 mtime,
                            f32 dur, u32 rate, u64 hash) {
    if (!relpath || !relpath[0]) return;
    if (mc->count == mc->cap) {
        u32 ncap = mc->cap ? mc->cap * 2u : 256u;
        MetaCacheEntry *grown = (MetaCacheEntry *)os_mem_realloc(mc->entries, (usize)ncap * sizeof(*grown));
        if (!grown) return;
        mc->entries = grown;
        mc->cap = ncap;
    }
    MetaCacheEntry *e = &mc->entries[mc->count++];
    e->relpath = os_strdup(relpath);
    e->relpath_hash = media_path_hash(relpath);
    e->file_size = size;
    e->mtime_sec = mtime;
    e->duration_sec = dur;
    e->sample_rate = rate > 0u ? rate : 48000u;
    e->content_hash = hash;
}

static const MetaCacheEntry *meta_cache_find(const MetaCache *mc, const char *relpath, u64 rh,
                                             u64 file_size, i64 mtime_sec) {
    if (!mc || !mc->ht || mc->ht_mask == 0u || !relpath) return NULL;
    u32 mask = mc->ht_mask;
    u32 slot = (u32)(rh ^ (rh >> 32)) & mask;
    for (u32 probe = 0; probe <= mask; ++probe) {
        i32 idx = mc->ht[(slot + probe) & mask];
        if (idx < 0) return NULL;
        const MetaCacheEntry *e = &mc->entries[idx];
        if (e->relpath_hash == rh && e->file_size == file_size && e->mtime_sec == mtime_sec &&
            e->relpath && media_path_eq(e->relpath, relpath)) {
            return e;
        }
    }
    return NULL;
}

static void meta_cache_load(MetaCache *mc, const char *app_name, const char *root) {
    MemoryZero(mc, sizeof(*mc));
    if (!root || !root[0]) return;
    const char *app = (app_name && app_name[0]) ? app_name : "musicplayer";
    char dir[OS_PATH_MAX];
    char path[OS_PATH_MAX];
    if (!os_app_data_dir(app, dir, sizeof(dir))) return;
    if (cstr_fmt(path, sizeof(path), "%s/meta.tsv", dir) >= sizeof(path)) return;
    usize bytes = 0;
    u8 *data = os_file_read_alloc(path, MB(32), &bytes);
    if (!data) return;

    s8 rem = s8_from_parts(data, (isize)bytes);
    s8_cut_result hdr = s8_cut(rem, '\n');
    rem = hdr.tail;
    s8 hline = hdr.head;
    if (hline.len > 0 && hline.data[hline.len - 1] == '\r') hline.len--;
    s8_cut_result hc = s8_cut(hline, '\t');
    char hdr_root[OS_PATH_MAX];
    if (hc.ok && s8_eq(hc.head, s8_lit("# FastC MediaMeta v1")) &&
        hc.tail.len < (isize)sizeof(hdr_root) &&
        (s8_copy_z(hc.tail, hdr_root, sizeof(hdr_root)), media_path_eq(hdr_root, root))) {
        while (rem.len > 0) {
            s8_cut_result ln = s8_cut(rem, '\n');
            rem = ln.tail;
            s8 line = ln.head;
            if (line.len > 0 && line.data[line.len - 1] == '\r') line.len--;
            if (line.len == 0 || line.data[0] == '#') continue;
            s8_cut_result c0 = s8_cut(line, '\t');
            s8_cut_result c1 = s8_cut(c0.tail, '\t');
            s8_cut_result c2 = s8_cut(c1.tail, '\t');
            s8_cut_result c3 = s8_cut(c2.tail, '\t');
            s8_cut_result c4 = s8_cut(c3.tail, '\t');
            if (!c0.ok || !c1.ok || !c2.ok || !c3.ok || !c4.ok || c4.tail.len == 0) continue;
            i64 fsz = 0;
            i64 mtime = 0;
            i64 rate = 48000;
            if (!s8_parse_i64(c0.head, &fsz) || !s8_parse_i64(c1.head, &mtime)) continue;
            f32 dur = parse_f32_s8(c2.head);
            s8_parse_i64(c3.head, &rate);
            u64 chash = parse_hex_u64(c4.head);
            char rel[OS_PATH_MAX];
            s8_copy_z(c4.tail, rel, sizeof(rel));
            meta_cache_push(mc, rel, (u64)fsz, mtime, dur, (u32)(rate > 0 ? rate : 48000), chash);
        }
        meta_cache_rebuild_ht(mc);
    }
    os_mem_free(data);
}

static void meta_cache_save_text(const char *app_name, const char *data, usize len) {
    if (!data || len == 0) return;
    const char *app = (app_name && app_name[0]) ? app_name : "musicplayer";
    char dir[OS_PATH_MAX];
    char path[OS_PATH_MAX];
    if (!os_app_data_dir(app, dir, sizeof(dir))) return;
    if (cstr_fmt(path, sizeof(path), "%s/meta.tsv", dir) >= sizeof(path)) return;
    os_file_write_atomic(path, data, len);
}

typedef struct {
    u32 tid;
    u8  fmt;
    u64 file_size;
    char *relpath;
} MediaProbeWork;

typedef struct {
    u32 tid;
    f32 dur;
    u32 rate;
    u64 hash;
} MediaProbeDone;

enum { MEDIA_MAX_SCAN_DEPTH = 32 };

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
    u32 count;
    u32 cap;
    i32 *ht;
    u32 ht_mask;
} MediaVisitedSet;

static void media_visited_free(MediaVisitedSet *vs) {
    if (!vs) return;
    for (u32 i = 0; i < vs->count; ++i) os_mem_free(vs->items[i].canon);
    os_mem_free(vs->items);
    os_mem_free(vs->ht);
    MemoryZero(vs, sizeof(*vs));
}

static void media_visited_rehash(MediaVisitedSet *vs, u32 new_ht_cap) {
    i32 *ht = (i32 *)os_mem_alloc((usize)new_ht_cap * sizeof(i32));
    if (!ht) return;
    for (u32 i = 0; i < new_ht_cap; ++i) ht[i] = -1;
    u32 mask = new_ht_cap - 1u;
    for (u32 i = 0; i < vs->count; ++i) {
        u64 h = vs->items[i].hash;
        u32 slot = (u32)(h ^ (h >> 32)) & mask;
        while (ht[slot] >= 0) slot = (slot + 1u) & mask;
        ht[slot] = (i32)i;
    }
    os_mem_free(vs->ht);
    vs->ht = ht;
    vs->ht_mask = mask;
}

static b32 media_visited_add(MediaVisitedSet *vs, const char *full_path, const OsStat *st) {
    if (!vs || !full_path || !full_path[0]) return 0;
    b32 has_id = (st && (st->dev != 0ULL || st->ino != 0ULL)) ? 1 : 0;
    char resolved[OS_PATH_MAX];
    const char *canon = NULL;
    u64 h = 0ULL;
    if (has_id) {
        u64 pair[2] = { st->dev, st->ino };
        h = fnv1a_bytes(FNV1A_64_OFFSET, pair, sizeof(pair));
    } else {
        canon = os_path_realpath(full_path, resolved, sizeof(resolved)) ? resolved : full_path;
        h = media_path_hash(canon);
    }
    if (h == 0ULL) h = 1ULL;
    if (vs->ht && vs->ht_mask > 0u) {
        u32 mask = vs->ht_mask;
        u32 slot = (u32)(h ^ (h >> 32)) & mask;
        for (u32 probe = 0; probe <= mask; ++probe) {
            i32 idx = vs->ht[(slot + probe) & mask];
            if (idx < 0) break;
            const MediaVisitedDir *e = &vs->items[idx];
            if (e->hash != h) continue;
            if (has_id) {
                if (e->dev == st->dev && e->ino == st->ino) return 0;
            } else if (e->canon && media_path_eq(e->canon, canon)) {
                return 0;
            }
        }
    }
    if (vs->count == vs->cap) {
        u32 ncap = vs->cap ? vs->cap * 2u : 64u;
        MediaVisitedDir *grown = (MediaVisitedDir *)os_mem_realloc(vs->items, (usize)ncap * sizeof(*grown));
        if (!grown) return 0;
        vs->items = grown;
        vs->cap = ncap;
    }
    if (!vs->ht || (vs->count + 1u) * 2u > vs->ht_mask + 1u) {
        u32 nht = (vs->ht_mask > 0u) ? ((vs->ht_mask + 1u) * 2u) : 128u;
        media_visited_rehash(vs, nht);
    }
    char *dup = NULL;
    if (!has_id) {
        dup = os_strdup(canon);
        if (!dup) return 0;
    }
    u32 idx = vs->count++;
    vs->items[idx].dev = has_id ? st->dev : 0ULL;
    vs->items[idx].ino = has_id ? st->ino : 0ULL;
    vs->items[idx].hash = h;
    vs->items[idx].canon = dup;
    if (vs->ht && vs->ht_mask > 0u) {
        u32 mask = vs->ht_mask;
        u32 slot = (u32)(h ^ (h >> 32)) & mask;
        while (vs->ht[slot] >= 0) slot = (slot + 1u) & mask;
        vs->ht[slot] = (i32)idx;
    }
    return 1;
}

static b32 media_scan_cancelled(u32 my_gen) {
    return (__atomic_load_n(&g_media.scan_gen, __ATOMIC_ACQUIRE) != my_gen) ||
           (__atomic_load_n(&g_media.stopping, __ATOMIC_ACQUIRE) != 0);
}

/* ---- Background Two-Phase Iterative Directory Scanner (zero fixed limits, zero recursion) ----
 * Phase 1 (~2-10ms for 500+ files): Walk directory with inline stat + O(1) persistent metadata
 *   cache match, then IMMEDIATELY publish all tracks to the UI so the user sees & can scroll,
 *   filter, and play tracks instantly.
 * Phase 2 (cache misses only): Single-open O(1) header probe + FNV-1a hash prioritized by the
 *   visible viewport, batch-committed every 32 files / 60ms, then atomically persisted to meta.tsv. */
static void media_run_verify_job(void) {
    if (!g_media.initialized || !g_media.view) {
        __atomic_store_n(&g_media.verify_inflight, 0, __ATOMIC_RELEASE);
        return;
    }
    u32 start_gen = __atomic_load_n(&g_media.scan_gen, __ATOMIC_ACQUIRE);

    char root[MEDIA_PATH_MAX] = "";
    b32 prev_dir_missing = 0;
    i64 prev_dir_mtime = 0;
    b32 had_pl_missing = 0;
    u32 snap_count = 0;
    char **snap_paths = NULL;
    char **snap_rels = NULL;
    u8 *snap_missing = NULL;
    u8 *snap_fmt = NULL;
    f32 *snap_dur = NULL;
    char **missing_pl_abs = NULL;
    u32 missing_pl_abs_count = 0;

    os_mutex_lock(g_media.mu);
    if (g_media.view->scan_busy || __atomic_load_n(&g_media.scan_gen, __ATOMIC_ACQUIRE) != start_gen) {
        os_mutex_unlock(g_media.mu);
        __atomic_store_n(&g_media.verify_inflight, 0, __ATOMIC_RELEASE);
        return;
    }
    s8_copy_z(s8_from_cstr(g_media.view->music_dir), root, sizeof(root));
    prev_dir_missing = g_media.music_dir_missing;
    prev_dir_mtime = g_media.music_dir_mtime;
    for (u32 i = 0; i < g_media.playlist_count; ++i) {
        if (g_media.playlist[i].track_id < 0) {
            had_pl_missing = 1;
            const char *pr = g_media.playlist[i].relpath;
            if (pr && media_path_is_abs(pr)) {
                char **grown = (char **)os_mem_realloc(missing_pl_abs, (usize)(missing_pl_abs_count + 1u) * sizeof(char *));
                if (grown) {
                    missing_pl_abs = grown;
                    missing_pl_abs[missing_pl_abs_count++] = os_strdup(pr);
                }
            }
        }
    }
    snap_count = g_media.track_count;
    if (snap_count > 0u) {
        snap_paths = (char **)os_mem_alloc((usize)snap_count * sizeof(char *));
        snap_rels = (char **)os_mem_alloc((usize)snap_count * sizeof(char *));
        snap_missing = (u8 *)os_mem_alloc((usize)snap_count);
        snap_fmt = (u8 *)os_mem_alloc((usize)snap_count);
        snap_dur = (f32 *)os_mem_alloc((usize)snap_count * sizeof(f32));
        if (snap_paths && snap_rels && snap_missing && snap_fmt && snap_dur) {
            for (u32 i = 0; i < snap_count; ++i) {
                const TrackItem *t = &g_media.tracks[i];
                char full[OS_PATH_MAX];
                if (media_format_full_path(root, t->relpath, full, sizeof(full))) {
                    snap_paths[i] = os_strdup(full);
                } else {
                    snap_paths[i] = NULL;
                }
                snap_rels[i] = t->relpath ? os_strdup(t->relpath) : NULL;
                snap_missing[i] = t->missing;
                snap_fmt[i] = t->format;
                snap_dur[i] = t->duration_sec;
            }
        } else {
            os_mem_free(snap_paths);
            os_mem_free(snap_rels);
            os_mem_free(snap_missing);
            os_mem_free(snap_fmt);
            os_mem_free(snap_dur);
            snap_paths = NULL;
            snap_rels = NULL;
            snap_missing = NULL;
            snap_fmt = NULL;
            snap_dur = NULL;
            snap_count = 0;
        }
    }
    os_mutex_unlock(g_media.mu);

    b32 now_dir_missing = 0;
    i64 now_dir_mtime = prev_dir_mtime;
    if (root[0]) {
        OsStat dst;
        if (!os_stat(root, &dst) || !dst.exists || !dst.is_dir) {
            now_dir_missing = 1;
        } else {
            now_dir_mtime = dst.mtime_sec;
        }
    }

    u8 *new_missing = snap_count ? (u8 *)os_mem_alloc((usize)snap_count) : NULL;
    f32 *reprobed_dur = NULL;
    u32 *reprobed_rate = NULL;
    u64 *reprobed_hash = NULL;
    u64 *reprobed_size = NULL;
    u32 changed = (now_dir_missing != prev_dir_missing) ? 1u : 0u;
    b32 any_missing_now = had_pl_missing;
    u8 *scratch = NULL;

    for (u32 i = 0; i < snap_count && new_missing; ++i) {
        if (__atomic_load_n(&g_media.scan_gen, __ATOMIC_ACQUIRE) != start_gen || g_media.stopping) {
            changed = 0;
            any_missing_now = 0;
            break;
        }
        OsStat fst;
        u8 is_miss = (!snap_paths[i] || !os_stat(snap_paths[i], &fst) || !fst.exists || !fst.is_file) ? 1u : 0u;
        new_missing[i] = is_miss;
        if (is_miss) any_missing_now = 1;
        if (is_miss != snap_missing[i]) {
            changed++;
            if (!is_miss && snap_dur[i] <= 0.0f && snap_paths[i]) {
                if (!scratch) scratch = (u8 *)os_mem_alloc(65536u);
                if (!reprobed_dur) {
                    reprobed_dur = (f32 *)os_mem_calloc(snap_count, sizeof(f32));
                    reprobed_rate = (u32 *)os_mem_calloc(snap_count, sizeof(u32));
                    reprobed_hash = (u64 *)os_mem_calloc(snap_count, sizeof(u64));
                    reprobed_size = (u64 *)os_mem_calloc(snap_count, sizeof(u64));
                }
                if (reprobed_dur && reprobed_rate && reprobed_hash && reprobed_size) {
                    f32 d = 0.0f;
                    u32 sr = 48000u;
                    u64 h = 0ULL;
                    if (scratch) media_codec_probe_fast(snap_paths[i], snap_fmt[i], fst.size, scratch, &d, &sr, &h);
                    else media_codec_probe(snap_paths[i], snap_fmt[i], &d, &sr);
                    reprobed_dur[i] = d;
                    reprobed_rate[i] = sr;
                    reprobed_hash[i] = h;
                    reprobed_size[i] = fst.size;
                }
            }
        }
    }

    /* Discover files newly moved into music_dir (or returned to a known external path) whenever
     * any track/playlist item is missing OR music_dir's directory timestamp changed. */
    typedef struct {
        char *rel_or_abs;
        char *name;
        b32   is_ext;
        u8    fmt;
        u64   size;
        i64   ctime_sec;
        i64   mtime_sec;
        f32   dur;
        u32   rate;
        u64   hash;
    } DiscoveredFile;

    DiscoveredFile *disc = NULL;
    u32 disc_count = 0;
    u32 disc_cap = 0;

    b32 should_walk_root = (root[0] && !now_dir_missing &&
                            (any_missing_now || now_dir_mtime != prev_dir_mtime)) ? 1 : 0;
    if (should_walk_root && __atomic_load_n(&g_media.scan_gen, __ATOMIC_ACQUIRE) == start_gen && !g_media.stopping) {
        /* Build fast lookup of currently-present relative paths so we only probe genuinely untracked files. */
        u32 known_cap = 64u;
        while (known_cap < (snap_count + 1u) * 2u) known_cap *= 2u;
        i32 *kht = (i32 *)os_mem_alloc((usize)known_cap * sizeof(i32));
        u64 *khash = snap_count ? (u64 *)os_mem_calloc(snap_count, sizeof(u64)) : NULL;
        if (kht) {
            for (u32 i = 0; i < known_cap; ++i) kht[i] = -1;
            u32 kmask = known_cap - 1u;
            for (u32 i = 0; i < snap_count; ++i) {
                if (new_missing && new_missing[i]) continue;
                if (!snap_rels || !snap_rels[i]) continue;
                u64 h = media_path_hash(snap_rels[i]);
                khash[i] = h;
                u32 slot = (u32)(h ^ (h >> 32)) & kmask;
                while (kht[slot] >= 0) slot = (slot + 1u) & kmask;
                kht[slot] = (i32)i;
            }
            MediaVisitedSet visited = {0};
            OsStat root_st;
            if (os_stat(root, &root_st) && root_st.exists && root_st.is_dir) {
                media_visited_add(&visited, root, &root_st);
            }
            u32 dir_cap = 64u, sp = 0u;
            MediaDirStackItem *dir_stack = (MediaDirStackItem *)os_mem_alloc((usize)dir_cap * sizeof(*dir_stack));
            if (dir_stack) {
                char *seed = os_strdup("");
                if (seed) {
                    dir_stack[sp].path = seed;
                    dir_stack[sp].depth = 0u;
                    sp++;
                }
            }
            while (dir_stack && sp > 0u &&
                   __atomic_load_n(&g_media.scan_gen, __ATOMIC_ACQUIRE) == start_gen && !g_media.stopping) {
                MediaDirStackItem cur = dir_stack[--sp];
                char *rel_dir = cur.path;
                char full_dir[OS_PATH_MAX];
                if (rel_dir && rel_dir[0]) cstr_fmt(full_dir, sizeof(full_dir), "%s/%s", root, rel_dir);
                else s8_copy_z(s8_from_cstr(root), full_dir, sizeof(full_dir));
                OsDir *d = os_dir_open(full_dir);
                if (d) {
                    char ename[512];
                    OsStat st;
                    while (os_dir_next_stat(d, ename, sizeof(ename), &st)) {
                        if (ename[0] == '.' || !st.exists) continue;
                        if (st.is_dir) {
                            if (cur.depth >= MEDIA_MAX_SCAN_DEPTH) continue;
                            char child_rel[OS_PATH_MAX];
                            if (rel_dir && rel_dir[0]) {
                                if (cstr_fmt(child_rel, sizeof(child_rel), "%s/%s", rel_dir, ename) >= sizeof(child_rel)) continue;
                            } else {
                                if (cstr_fmt(child_rel, sizeof(child_rel), "%s", ename) >= sizeof(child_rel)) continue;
                            }
                            char child_full[OS_PATH_MAX];
                            if (!media_format_full_path(root, child_rel, child_full, sizeof(child_full))) continue;
                            if (!media_visited_add(&visited, child_full, &st)) continue;
                            if (sp == dir_cap) {
                                u32 ndc = dir_cap * 2u;
                                MediaDirStackItem *grown = (MediaDirStackItem *)os_mem_realloc(dir_stack, (usize)ndc * sizeof(*grown));
                                if (grown) {
                                    dir_stack = grown;
                                    dir_cap = ndc;
                                }
                            }
                            if (sp < dir_cap) {
                                char *dup = os_strdup(child_rel);
                                if (dup) {
                                    dir_stack[sp].path = dup;
                                    dir_stack[sp].depth = cur.depth + 1u;
                                    sp++;
                                }
                            }
                            continue;
                        }
                        if (!st.is_file) continue;
                        u8 fmt = detect_audio_format(ename);
                        if (fmt == MEDIA_FMT_UNKNOWN) continue;
                        char child_rel[OS_PATH_MAX];
                        if (rel_dir && rel_dir[0]) {
                            if (cstr_fmt(child_rel, sizeof(child_rel), "%s/%s", rel_dir, ename) >= sizeof(child_rel)) continue;
                        } else {
                            if (cstr_fmt(child_rel, sizeof(child_rel), "%s", ename) >= sizeof(child_rel)) continue;
                        }
                        u64 rh = media_path_hash(child_rel);
                        b32 known = 0;
                        u32 slot = (u32)(rh ^ (rh >> 32)) & kmask;
                        while (kht[slot] >= 0) {
                            i32 idx = kht[slot];
                            if (khash[idx] == rh && snap_rels[idx] && media_path_eq(snap_rels[idx], child_rel)) {
                                known = 1;
                                break;
                            }
                            slot = (slot + 1u) & kmask;
                        }
                        if (known) continue;

                        char child_full[OS_PATH_MAX];
                        if (!media_format_full_path(root, child_rel, child_full, sizeof(child_full))) continue;
                        if (!scratch) scratch = (u8 *)os_mem_alloc(65536u);
                        f32 dur = 0.0f;
                        u32 rate = 48000u;
                        u64 hash = 0ULL;
                        if (scratch) media_codec_probe_fast(child_full, fmt, st.size, scratch, &dur, &rate, &hash);
                        else {
                            media_codec_probe(child_full, fmt, &dur, &rate);
                            hash = hash_audio_file_fast(child_full, st.size);
                        }
                        if (disc_count == disc_cap) {
                            u32 ncap = disc_cap ? disc_cap * 2u : 16u;
                            DiscoveredFile *grown = (DiscoveredFile *)os_mem_realloc(disc, (usize)ncap * sizeof(*grown));
                            if (!grown) break;
                            disc = grown;
                            disc_cap = ncap;
                        }
                        DiscoveredFile *df = &disc[disc_count++];
                        df->rel_or_abs = os_strdup(child_rel);
                        df->name = os_strdup(ename);
                        df->is_ext = 0;
                        df->fmt = fmt;
                        df->size = st.size;
                        df->ctime_sec = st.ctime_sec > 0 ? st.ctime_sec : st.mtime_sec;
                        df->mtime_sec = st.mtime_sec;
                        df->dur = dur;
                        df->rate = rate;
                        df->hash = hash;
                    }
                    os_dir_close(d);
                }
                os_mem_free(rel_dir);
            }
            while (dir_stack && sp > 0u) os_mem_free(dir_stack[--sp].path);
            os_mem_free(dir_stack);
            media_visited_free(&visited);
        }
        os_mem_free(kht);
        os_mem_free(khash);
    }

    /* Also check if any unlinked missing absolute-path Playlist entry reappeared on disk. */
    for (u32 i = 0; i < missing_pl_abs_count; ++i) {
        const char *ap = missing_pl_abs[i];
        if (!ap || !ap[0]) continue;
        OsStat fst;
        if (!os_stat(ap, &fst) || !fst.exists || !fst.is_file) continue;
        u8 fmt = detect_audio_format(ap);
        if (fmt == MEDIA_FMT_UNKNOWN) continue;
        if (!scratch) scratch = (u8 *)os_mem_alloc(65536u);
        f32 dur = 0.0f;
        u32 rate = 48000u;
        u64 hash = 0ULL;
        if (scratch) media_codec_probe_fast(ap, fmt, fst.size, scratch, &dur, &rate, &hash);
        else {
            media_codec_probe(ap, fmt, &dur, &rate);
            hash = hash_audio_file_fast(ap, fst.size);
        }
        if (disc_count == disc_cap) {
            u32 ncap = disc_cap ? disc_cap * 2u : 16u;
            DiscoveredFile *grown = (DiscoveredFile *)os_mem_realloc(disc, (usize)ncap * sizeof(*grown));
            if (!grown) break;
            disc = grown;
            disc_cap = ncap;
        }
        DiscoveredFile *df = &disc[disc_count++];
        df->rel_or_abs = os_strdup(ap);
        df->name = os_strdup(media_basename(ap));
        df->is_ext = 1;
        df->fmt = fmt;
        df->size = fst.size;
        df->ctime_sec = fst.ctime_sec > 0 ? fst.ctime_sec : fst.mtime_sec;
        df->mtime_sec = fst.mtime_sec;
        df->dur = dur;
        df->rate = rate;
        df->hash = hash;
    }

    os_mem_free(scratch);

    if (changed > 0u || disc_count > 0u || now_dir_mtime != prev_dir_mtime) {
        os_mutex_lock(g_media.mu);
        if (__atomic_load_n(&g_media.scan_gen, __ATOMIC_ACQUIRE) == start_gen &&
            g_media.track_count == snap_count) {
            g_media.music_dir_mtime = now_dir_mtime;
            b32 any_applied = 0;
            b32 structural = 0;
            b32 healed_paths = 0;
            if (new_missing) {
                for (u32 i = 0; i < snap_count; ++i) {
                    if (g_media.tracks[i].missing != new_missing[i]) {
                        g_media.tracks[i].missing = new_missing[i];
                        any_applied = 1;
                        if (!new_missing[i] && reprobed_dur && reprobed_dur[i] > 0.0f && g_media.tracks[i].duration_sec <= 0.0f) {
                            g_media.tracks[i].duration_sec = reprobed_dur[i];
                            g_media.tracks[i].sample_rate = reprobed_rate[i];
                            g_media.tracks[i].content_hash = reprobed_hash[i];
                            g_media.tracks[i].file_size = reprobed_size[i];
                            g_media.tracks[i].meta_ready = 1u;
                            g_media.library_total_sec += (f64)reprobed_dur[i];
                        }
                    }
                }
            }
            for (u32 d = 0; d < disc_count; ++d) {
                const DiscoveredFile *df = &disc[d];
                if (!df->rel_or_abs || !df->rel_or_abs[0]) continue;
                i32 existing = resolve_track_id_locked(df->rel_or_abs, 0ULL, NULL);
                if (existing >= 0 && (u32)existing < g_media.track_count) {
                    if (g_media.tracks[existing].missing) {
                        g_media.tracks[existing].missing = 0u;
                        any_applied = 1;
                    }
                    continue;
                }
                i32 healed_tid = media_heal_moved_track_locked(
                    df->rel_or_abs, df->is_ext, df->name,
                    df->size, df->ctime_sec, df->mtime_sec,
                    df->dur, df->rate, df->hash, df->fmt);
                if (healed_tid >= 0) {
                    any_applied = 1;
                    structural = 1;
                    healed_paths = 1;
                    continue;
                }
                /* Brand-new file in music_dir (or restored playlist file): add to tracks. */
                if (g_media.track_count == g_media.track_cap) {
                    u32 next_cap = g_media.track_cap ? g_media.track_cap * 2u : 64u;
                    TrackItem *grown = (TrackItem *)os_mem_realloc(g_media.tracks, (usize)next_cap * sizeof(*grown));
                    if (grown) {
                        g_media.tracks = grown;
                        g_media.track_cap = next_cap;
                    }
                }
                if (g_media.track_count < g_media.track_cap) {
                    TrackItem *t = &g_media.tracks[g_media.track_count++];
                    MemoryZero(t, sizeof(*t));
                    t->name = os_strdup(df->name ? df->name : media_basename(df->rel_or_abs));
                    t->relpath = os_strdup(df->rel_or_abs);
                    t->relpath_hash = media_path_hash(df->rel_or_abs);
                    t->duration_sec = df->dur;
                    t->sample_rate = df->rate;
                    t->created_sec = df->ctime_sec;
                    t->modified_sec = df->mtime_sec;
                    t->file_size = df->size;
                    t->content_hash = df->hash;
                    t->crop_idx = -1;
                    t->format = df->fmt;
                    t->meta_ready = 1u;
                    t->is_external = df->is_ext ? 1u : 0u;
                    if (df->is_ext) push_ext_path_locked(df->rel_or_abs);
                    g_media.library_total_sec += (f64)df->dur;
                    any_applied = 1;
                    structural = 1;
                }
            }
            if (media_dedupe_missing_external_against_live_locked()) {
                any_applied = 1;
                structural = 1;
                healed_paths = 1;
            }
            if (structural) {
                rebuild_track_indices_locked();
                if (rebind_playlist_ids_locked()) healed_paths = 1;
                rebuild_filtered_sorted_locked();
                if (g_media.shuffle && g_media.play_source == MEDIA_SOURCE_LIBRARY) {
                    rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, active_library_filtered_idx_locked(), 1);
                }
            }
            if (g_media.music_dir_missing != now_dir_missing) {
                g_media.music_dir_missing = now_dir_missing;
                any_applied = 1;
                if (now_dir_missing) {
                    cstr_fmt(g_media.view->error_text, sizeof(g_media.view->error_text),
                             "Music directory not found: %s", root);
                } else if (cstr_starts_with(g_media.view->error_text, "Music directory not found:")) {
                    g_media.view->error_text[0] = '\0';
                }
            }
            if (any_applied) {
                if (healed_paths) persist_state_locked();
                publish_view_locked();
                if (g_media.view->missing_tracks == 0u && g_media.view->playlist_missing == 0u &&
                    (cstr_starts_with(g_media.view->error_text, "File not found:") ||
                     cstr_starts_with(g_media.view->error_text, "No playable songs"))) {
                    g_media.view->error_text[0] = '\0';
                    bump_view_rev();
                }
            }
        }
        os_mutex_unlock(g_media.mu);
    }

    if (snap_paths) {
        for (u32 i = 0; i < snap_count; ++i) os_mem_free(snap_paths[i]);
        os_mem_free(snap_paths);
    }
    if (snap_rels) {
        for (u32 i = 0; i < snap_count; ++i) os_mem_free(snap_rels[i]);
        os_mem_free(snap_rels);
    }
    if (missing_pl_abs) {
        for (u32 i = 0; i < missing_pl_abs_count; ++i) os_mem_free(missing_pl_abs[i]);
        os_mem_free(missing_pl_abs);
    }
    if (disc) {
        for (u32 i = 0; i < disc_count; ++i) {
            os_mem_free(disc[i].rel_or_abs);
            os_mem_free(disc[i].name);
        }
        os_mem_free(disc);
    }
    os_mem_free(snap_missing);
    os_mem_free(snap_fmt);
    os_mem_free(snap_dur);
    os_mem_free(new_missing);
    os_mem_free(reprobed_dur);
    os_mem_free(reprobed_rate);
    os_mem_free(reprobed_hash);
    os_mem_free(reprobed_size);
    __atomic_store_n(&g_media.verify_inflight, 0, __ATOMIC_RELEASE);
}

static void media_scan_job(const void *raw_req, void *user_ctx) {
    (void)user_ctx;
    const MediaScanReq *req = (const MediaScanReq *)raw_req;
    if (!req || !g_media.view) return;
    if (req->mode == MEDIA_SCAN_VERIFY) {
        media_run_verify_job();
        return;
    }

    u32 my_gen = __atomic_load_n(&g_media.scan_gen, __ATOMIC_ACQUIRE);

    char root[MEDIA_PATH_MAX];
    s8_copy_z(s8_from_cstr(req->dir), root, sizeof(root));
    while (root[0] && root[1] && root[cstr_len(root) - 1] == '/') {
        root[cstr_len(root) - 1] = '\0';
    }

    char app_name[64];
    char **ext_snap = NULL;
    u32 ext_snap_count = 0;
    os_mutex_lock(g_media.mu);
    s8_copy_z(s8_from_cstr(g_media.app_name), app_name, sizeof(app_name));
    if (g_media.ext_count > 0u) {
        ext_snap = (char **)os_mem_alloc((usize)g_media.ext_count * sizeof(char *));
        if (ext_snap) {
            for (u32 i = 0; i < g_media.ext_count; ++i) {
                if (g_media.ext_paths[i] && g_media.ext_paths[i][0]) {
                    ext_snap[ext_snap_count++] = os_strdup(g_media.ext_paths[i]);
                }
            }
        }
    }
    os_mutex_unlock(g_media.mu);

    __atomic_store_n(&g_media.view->scan_busy, 1u, __ATOMIC_RELEASE);
    bump_view_rev();

    /* Load persistent metadata cache for this root directory (zero lock contention). */
    MetaCache mc;
    meta_cache_load(&mc, app_name, root);

    /* Phase 1: Fast iterative directory walk (inline stat, zero file opens). */
    TrackItem *found = NULL;
    u32 found_count = 0;
    u32 found_cap = 0;
    u32 miss_count = 0;
    f64 total_sec = 0.0;

    MediaDirStackItem *dir_stack = NULL;
    u32 sp = 0;
    u32 dir_cap = 0;
    char scan_err[256] = "";

    if (root[0]) {
        OsStat root_st;
        if (!os_stat(root, &root_st) || !root_st.is_dir) {
            cstr_fmt(scan_err, sizeof(scan_err), "Music directory does not exist: %s", root);
        } else {
            MediaVisitedSet visited = {0};
            media_visited_add(&visited, root, &root_st);
            dir_cap = 64;
            dir_stack = (MediaDirStackItem *)os_mem_alloc((usize)dir_cap * sizeof(*dir_stack));
            if (dir_stack) {
                char *seed = os_strdup("");
                if (seed) {
                    dir_stack[sp].path = seed;
                    dir_stack[sp].depth = 0u;
                    sp++;
                }
            }
            while (sp > 0 && !media_scan_cancelled(my_gen)) {
                MediaDirStackItem cur = dir_stack[--sp];
                char *rel_dir = cur.path;
                char full_dir[OS_PATH_MAX];
                if (rel_dir && rel_dir[0]) cstr_fmt(full_dir, sizeof(full_dir), "%s/%s", root, rel_dir);
                else s8_copy_z(s8_from_cstr(root), full_dir, sizeof(full_dir));

                OsDir *d = os_dir_open(full_dir);
                if (d) {
                    char ename[512];
                    OsStat st;
                    while (os_dir_next_stat(d, ename, sizeof(ename), &st)) {
                        if (ename[0] == '.' || !st.exists) continue;
                        if (st.is_dir) {
                            if (cur.depth >= MEDIA_MAX_SCAN_DEPTH) continue;
                            char child_rel[OS_PATH_MAX];
                            if (rel_dir && rel_dir[0]) {
                                if (cstr_fmt(child_rel, sizeof(child_rel), "%s/%s", rel_dir, ename) >= sizeof(child_rel)) continue;
                            } else {
                                if (cstr_fmt(child_rel, sizeof(child_rel), "%s", ename) >= sizeof(child_rel)) continue;
                            }
                            char child_full[OS_PATH_MAX];
                            if (!media_format_full_path(root, child_rel, child_full, sizeof(child_full))) continue;
                            if (!media_visited_add(&visited, child_full, &st)) continue;
                            if (sp == dir_cap) {
                                u32 next_dc = dir_cap * 2u;
                                MediaDirStackItem *grown = (MediaDirStackItem *)os_mem_realloc(dir_stack, (usize)next_dc * sizeof(*grown));
                                if (grown) {
                                    dir_stack = grown;
                                    dir_cap = next_dc;
                                }
                            }
                            if (sp < dir_cap) {
                                char *dup = os_strdup(child_rel);
                                if (dup) {
                                    dir_stack[sp].path = dup;
                                    dir_stack[sp].depth = cur.depth + 1u;
                                    sp++;
                                }
                            }
                            continue;
                        }
                        if (!st.is_file) continue;
                        u8 fmt = detect_audio_format(ename);
                        if (fmt == MEDIA_FMT_UNKNOWN) continue;

                        char child_rel[OS_PATH_MAX];
                        if (rel_dir && rel_dir[0]) {
                            if (cstr_fmt(child_rel, sizeof(child_rel), "%s/%s", rel_dir, ename) >= sizeof(child_rel)) continue;
                        } else {
                            if (cstr_fmt(child_rel, sizeof(child_rel), "%s", ename) >= sizeof(child_rel)) continue;
                        }

                        if (found_count == found_cap) {
                            u32 next_cap = found_cap ? found_cap * 2u : 256u;
                            TrackItem *grown = (TrackItem *)os_mem_realloc(found, (usize)next_cap * sizeof(*grown));
                            if (!grown) break;
                            found = grown;
                            found_cap = next_cap;
                        }
                        u64 rhash = media_path_hash(child_rel);
                        const MetaCacheEntry *ce = meta_cache_find(&mc, child_rel, rhash, st.size, st.mtime_sec);

                        TrackItem *t = &found[found_count++];
                        MemoryZero(t, sizeof(*t));
                        t->name = os_strdup(ename);
                        t->relpath = os_strdup(child_rel);
                        t->relpath_hash = rhash;
                        t->created_sec = st.ctime_sec > 0 ? st.ctime_sec : st.mtime_sec;
                        t->modified_sec = st.mtime_sec;
                        t->file_size = st.size;
                        t->format = fmt;
                        t->crop_idx = -1;
                        if (ce) {
                            t->duration_sec = ce->duration_sec;
                            t->sample_rate = ce->sample_rate;
                            t->content_hash = ce->content_hash;
                            t->meta_ready = 1u;
                            total_sec += (f64)ce->duration_sec;
                        } else {
                            t->sample_rate = 48000u;
                            t->meta_ready = 0u;
                            miss_count++;
                        }
                    }
                    os_dir_close(d);
                }
                os_mem_free(rel_dir);
            }
            while (sp > 0) os_mem_free(dir_stack[--sp].path);
            os_mem_free(dir_stack);
            media_visited_free(&visited);
        }
    }
    /* Append pinned external tracks (dropped files outside root); keep missing ones visibly flagged. */
    for (u32 i = 0; i < ext_snap_count && !media_scan_cancelled(my_gen); ++i) {
        const char *ep = ext_snap[i];
        if (!ep || !ep[0]) continue;
        char under_rel[MEDIA_PATH_MAX];
        if (root[0] && media_relpath_under_root(root, ep, under_rel, sizeof(under_rel))) continue;
        u8 fmt = detect_audio_format(ep);
        if (fmt == MEDIA_FMT_UNKNOWN) continue;
        OsStat est;
        b32 present = (os_stat(ep, &est) && est.exists && est.is_file) ? 1 : 0;
        u64 rhash = media_path_hash(ep);
        b32 dup = 0;
        for (u32 j = 0; j < found_count; ++j) {
            if (found[j].relpath_hash == rhash && found[j].relpath && media_path_eq(found[j].relpath, ep)) {
                dup = 1;
                break;
            }
        }
        if (dup) continue;
        if (found_count == found_cap) {
            u32 next_cap = found_cap ? found_cap * 2u : 256u;
            TrackItem *grown = (TrackItem *)os_mem_realloc(found, (usize)next_cap * sizeof(*grown));
            if (!grown) break;
            found = grown;
            found_cap = next_cap;
        }
        TrackItem *t = &found[found_count++];
        MemoryZero(t, sizeof(*t));
        t->name = os_strdup(media_basename(ep));
        t->relpath = os_strdup(ep);
        t->relpath_hash = rhash;
        t->format = fmt;
        t->crop_idx = -1;
        t->is_external = 1u;
        if (present) {
            const MetaCacheEntry *ce = meta_cache_find(&mc, ep, rhash, est.size, est.mtime_sec);
            t->created_sec = est.ctime_sec > 0 ? est.ctime_sec : est.mtime_sec;
            t->modified_sec = est.mtime_sec;
            t->file_size = est.size;
            t->missing = 0u;
            if (ce) {
                t->duration_sec = ce->duration_sec;
                t->sample_rate = ce->sample_rate;
                t->content_hash = ce->content_hash;
                t->meta_ready = 1u;
                total_sec += (f64)ce->duration_sec;
            } else {
                t->sample_rate = 48000u;
                t->meta_ready = 0u;
                miss_count++;
            }
        } else {
            t->missing = 1u;
            t->meta_ready = 1u;
            t->sample_rate = 48000u;
            /* Recover cached hash/size from meta.tsv if known so moved-into-music_dir auto-heal matches by hash. */
            for (u32 mci = 0; mci < mc.count; ++mci) {
                if (mc.entries[mci].relpath_hash == rhash && mc.entries[mci].relpath &&
                    media_path_eq(mc.entries[mci].relpath, ep)) {
                    t->content_hash = mc.entries[mci].content_hash;
                    t->file_size = mc.entries[mci].file_size;
                    break;
                }
            }
        }
    }
    for (u32 i = 0; i < ext_snap_count; ++i) os_mem_free(ext_snap[i]);
    os_mem_free(ext_snap);

    b32 cache_changed = (mc.count != found_count) ? 1 : 0;
    meta_cache_free(&mc);

    if (media_scan_cancelled(my_gen)) {
        free_track_array(found, found_count);
        return;
    }

    /* Install Phase 1 tracks immediately so the UI populates in <10ms! */
    MediaProbeWork *work = NULL;
    u32 work_count = 0;

    os_mutex_lock(g_media.mu);
    if (media_scan_cancelled(my_gen)) {
        os_mutex_unlock(g_media.mu);
        free_track_array(found, found_count);
        return;
    }
    /* Preserve previously computed metadata/waveforms when rescanning the same root directory. */
    if (g_media.track_count > 0u && media_path_eq(g_media.view->music_dir, root)) {
        for (u32 i = 0; i < found_count; ++i) {
            TrackItem *nf = &found[i];
            i32 old_tid = resolve_track_id_locked(nf->relpath, 0ULL, NULL);
            if (old_tid >= 0 && (u32)old_tid < g_media.track_count) {
                TrackItem *ot = &g_media.tracks[old_tid];
                if (ot->file_size == nf->file_size && ot->modified_sec == nf->modified_sec) {
                    if (!nf->meta_ready && ot->meta_ready) {
                        nf->duration_sec = ot->duration_sec;
                        nf->sample_rate = ot->sample_rate;
                        nf->content_hash = ot->content_hash;
                        nf->meta_ready = 1u;
                        total_sec += (f64)ot->duration_sec;
                        if (miss_count > 0u) miss_count--;
                    }
                    if (ot->auto_analyzed > 0) {
                        nf->auto_crop_start = ot->auto_crop_start;
                        nf->auto_crop_end = ot->auto_crop_end;
                        nf->auto_analyzed = ot->auto_analyzed;
                        nf->wave = ot->wave;
                        ot->wave = NULL;
                    }
                }
            }
        }
    }

    free_track_array(g_media.tracks, g_media.track_count);
    g_media.tracks = found;
    g_media.track_count = found_count;
    g_media.track_cap = found_cap;
    g_media.library_total_sec = total_sec;
    s8_copy_z(s8_from_cstr(root), g_media.view->music_dir, sizeof(g_media.view->music_dir));
    s8_copy_z(s8_from_cstr(scan_err), g_media.view->error_text, sizeof(g_media.view->error_text));
    g_media.view->scan_revision++;
    g_media.view->scan_busy = (miss_count > 0u) ? 1u : 0u;

    rebuild_track_indices_locked();
    b32 healed = rebind_playlist_ids_locked();
    if (healed) persist_state_locked();
    rebuild_filtered_sorted_locked();
    if (g_media.shuffle) {
        if (g_media.play_source == MEDIA_SOURCE_LIBRARY) {
            rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, active_library_filtered_idx_locked(), 1);
        } else if (g_media.play_source == MEDIA_SOURCE_PLAYLIST) {
            rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, g_media.playlist_playing_idx, 1);
        }
    }
    if (g_media.undo_count == 0) init_undo_baseline_locked();
    else {
        for (i32 u = 0; u < g_media.undo_count; ++u) {
            MediaUndoSnap *s = &g_media.undo_snaps[u];
            for (u32 i = 0; i < s->playlist_count; ++i) {
                s->playlist[i].track_id = resolve_track_id_locked(
                    s->playlist[i].relpath, s->playlist[i].content_hash, &s->playlist[i].relpath);
            }
        }
    }

    /* Build viewport-prioritized Phase 2 probe queue while holding the lock. */
    if (miss_count > 0u) {
        work = (MediaProbeWork *)os_mem_alloc((usize)miss_count * sizeof(*work));
        if (work) {
            u8 *queued = (u8 *)os_mem_calloc(g_media.track_count ? g_media.track_count : 1u, 1u);
            if (queued) {
                u32 v_start = Min(g_media.lib_offset, g_media.filtered_count);
                u32 v_end = Min(v_start + 64u, g_media.filtered_count);
                for (u32 f = v_start; f < v_end && work_count < miss_count; ++f) {
                    u32 tid = g_media.filtered[f];
                    if (!g_media.tracks[tid].meta_ready && !queued[tid]) {
                        queued[tid] = 1u;
                        work[work_count].tid = tid;
                        work[work_count].fmt = g_media.tracks[tid].format;
                        work[work_count].file_size = g_media.tracks[tid].file_size;
                        work[work_count].relpath = os_strdup(g_media.tracks[tid].relpath);
                        work_count++;
                    }
                }
                for (u32 f = 0; f < g_media.filtered_count && work_count < miss_count; ++f) {
                    u32 tid = g_media.filtered[f];
                    if (!g_media.tracks[tid].meta_ready && !queued[tid]) {
                        queued[tid] = 1u;
                        work[work_count].tid = tid;
                        work[work_count].fmt = g_media.tracks[tid].format;
                        work[work_count].file_size = g_media.tracks[tid].file_size;
                        work[work_count].relpath = os_strdup(g_media.tracks[tid].relpath);
                        work_count++;
                    }
                }
                for (u32 tid = 0; tid < g_media.track_count && work_count < miss_count; ++tid) {
                    if (!g_media.tracks[tid].meta_ready && !queued[tid]) {
                        queued[tid] = 1u;
                        work[work_count].tid = tid;
                        work[work_count].fmt = g_media.tracks[tid].format;
                        work[work_count].file_size = g_media.tracks[tid].file_size;
                        work[work_count].relpath = os_strdup(g_media.tracks[tid].relpath);
                        work_count++;
                    }
                }
                os_mem_free(queued);
            }
        }
    }

    publish_view_locked();
    os_mutex_unlock(g_media.mu);

    /* Phase 2: Fast single-open O(1) header probe for cache misses, committed in smooth batches. */
    if (work && work_count > 0u) {
        u8 *scratch = (u8 *)os_mem_alloc(65536u);
        enum { PROBE_BATCH_MAX = 32 };
        MediaProbeDone batch[PROBE_BATCH_MAX];
        u32 batch_n = 0;
        u64 last_pub_ns = os_now_ns();

        for (u32 i = 0; i < work_count && !media_scan_cancelled(my_gen); ++i) {
            char child_full[OS_PATH_MAX];
            if (!work[i].relpath ||
                !media_format_full_path(root, work[i].relpath, child_full, sizeof(child_full))) {
                continue;
            }
            f32 dur = 0.0f;
            u32 rate = 48000u;
            u64 hash = 0ULL;
            if (scratch) {
                media_codec_probe_fast(child_full, work[i].fmt, work[i].file_size,
                                       scratch, &dur, &rate, &hash);
            } else {
                media_codec_probe(child_full, work[i].fmt, &dur, &rate);
                hash = hash_audio_file_fast(child_full, work[i].file_size);
            }
            batch[batch_n].tid = work[i].tid;
            batch[batch_n].dur = dur;
            batch[batch_n].rate = rate;
            batch[batch_n].hash = hash;
            batch_n++;

            u64 now = os_now_ns();
            if (batch_n >= PROBE_BATCH_MAX || (now - last_pub_ns) >= 60000000ull || i + 1u == work_count) {
                os_mutex_lock(g_media.mu);
                if (!media_scan_cancelled(my_gen)) {
                    for (u32 b = 0; b < batch_n; ++b) {
                        u32 tid = batch[b].tid;
                        if (tid < g_media.track_count && !g_media.tracks[tid].meta_ready) {
                            g_media.tracks[tid].duration_sec = batch[b].dur;
                            g_media.tracks[tid].sample_rate = batch[b].rate;
                            g_media.tracks[tid].content_hash = batch[b].hash;
                            g_media.tracks[tid].meta_ready = 1u;
                            g_media.library_total_sec += (f64)batch[b].dur;
                        }
                    }
                    if (g_media.sort_col == MEDIA_SORT_LENGTH) {
                        rebuild_filtered_sorted_locked();
                    }
                    publish_view_locked();
                }
                os_mutex_unlock(g_media.mu);
                batch_n = 0;
                last_pub_ns = now;
            }
        }
        os_mem_free(scratch);
        cache_changed = 1;
    }
    if (work) {
        for (u32 i = 0; i < work_count; ++i) os_mem_free(work[i].relpath);
        os_mem_free(work);
    }

    if (media_scan_cancelled(my_gen)) return;

    /* Finalize Phase 2: rebuild content-hash index for rename healing, clear scan_busy,
     * and serialize updated persistent metadata cache outside the mutex. */
    OutBuf cache_out;
    out_init(&cache_out, 0);

    os_mutex_lock(g_media.mu);
    if (!media_scan_cancelled(my_gen)) {
        b32 deduped = media_dedupe_missing_external_against_live_locked();
        if (work_count > 0u || deduped) {
            rebuild_track_indices_locked();
            b32 healed2 = rebind_playlist_ids_locked();
            if (healed2 || deduped) persist_state_locked();
            if (g_media.sort_col == MEDIA_SORT_LENGTH || deduped) {
                rebuild_filtered_sorted_locked();
            }
            for (i32 u = 0; u < g_media.undo_count; ++u) {
                MediaUndoSnap *s = &g_media.undo_snaps[u];
                for (u32 i = 0; i < s->playlist_count; ++i) {
                    if (s->playlist[i].track_id < 0) {
                        s->playlist[i].track_id = resolve_track_id_locked(
                            s->playlist[i].relpath, s->playlist[i].content_hash, &s->playlist[i].relpath);
                    }
                }
            }
        }
        if (root[0]) {
            OsStat rdst;
            if (os_stat(root, &rdst) && rdst.exists && rdst.is_dir) {
                g_media.music_dir_mtime = rdst.mtime_sec;
                g_media.music_dir_missing = 0;
            }
        }
        g_media.view->scan_busy = 0u;
        publish_view_locked();

        if (cache_changed && root[0] && g_media.track_count > 0u) {
            out_init(&cache_out, (usize)g_media.track_count * 96u + 256u);
            out_fmt(&cache_out, "# FastC MediaMeta v1\t%s\n", root);
            for (u32 i = 0; i < g_media.track_count; ++i) {
                const TrackItem *t = &g_media.tracks[i];
                if (!t->meta_ready || !t->relpath) continue;
                out_fmt(&cache_out, "%llu\t%lld\t%.3f\t%u\t%016llx\t%s\n",
                        t->file_size, t->modified_sec, (f64)t->duration_sec,
                        t->sample_rate, t->content_hash, t->relpath);
            }
        }
    }
    os_mutex_unlock(g_media.mu);

    if (cache_out.data && cache_out.len > 0) {
        meta_cache_save_text(app_name, cache_out.data, cache_out.len);
    }
    out_free(&cache_out);
}

/* ---- Background Blick-Style Audio Strength & Deadspace Auto-Crop Analyzer ---- */
static void media_analyze_job(const void *raw_req, void *user_ctx) {
    (void)user_ctx;
    const MediaAnalyzeReq *req = (const MediaAnalyzeReq *)raw_req;
    if (!req || !req->full_path[0]) return;

    TrackWave w;
    MemoryZero(&w, sizeof(w));
    f32 auto_cs = 0.0f;
    f32 auto_ce = 0.0f;
    if (!media_codec_analyze(req->full_path, req->format,
                             w.peak, w.rms, w.freq, MEDIA_WAVE_BINS,
                             MEDIA_AUTO_RMS_THRESH, MEDIA_AUTO_MARGIN_SEC,
                             MEDIA_AUTO_MIN_SILENCE, &w.thresh_u8, &auto_cs, &auto_ce)) {
        return;
    }

    os_mutex_lock(g_media.mu);
    i32 tid = resolve_track_id_locked(req->relpath, req->content_hash, NULL);
    if (tid >= 0 && (u32)tid < g_media.track_count) {
        TrackItem *t = &g_media.tracks[tid];
        t->auto_crop_start = auto_cs;
        t->auto_crop_end = auto_ce;
        t->auto_analyzed = 2;
        if (!t->wave) t->wave = (TrackWave *)os_mem_alloc(sizeof(TrackWave));
        if (t->wave) *t->wave = w;

        if (g_media.active_track_id == tid && g_media.view) {
            MemoryCopy(g_media.view->wave_peak, w.peak, MEDIA_WAVE_BINS);
            MemoryCopy(g_media.view->wave_rms,  w.rms,  MEDIA_WAVE_BINS);
            MemoryCopy(g_media.view->wave_freq, w.freq, MEDIA_WAVE_BINS);
            g_media.view->wave_thresh_u8 = w.thresh_u8;
            g_media.view->wave_track_hash = t->content_hash;
            g_media.view->wave_ready = 1;

            /* Only apply automatic crop if user has neither manually cropped nor cleared crop. */
            if (!find_crop_locked(t->relpath, t->content_hash)) {
                f32 cs = 0.0f, ce = 0.0f;
                b32 is_auto = 0;
                effective_track_duration_locked((u32)tid, &cs, &ce, NULL, &is_auto);
                apply_crop_cmd_locked(cs, ce, is_auto);
            }
        }
        publish_view_locked();
    }
    os_mutex_unlock(g_media.mu);
}

/* ---- Dedicated Low-Latency Streaming Audio Playback Thread ---- */
/* Perceptual cubic volume curve (v^3, matching PipeWire/PulseAudio/CoreAudio):
 * 100% = 0 dB, 70% = -9.3 dB, 50% = -18.1 dB, 35% = -27.3 dB, 10% = -60 dB, 0% = silence. */
static f32 media_volume_to_gain(f32 vol, b32 muted) {
    if (muted) return 0.0f;
    f32 v = Clamp(0.0f, vol, 1.0f);
    return v * v * v;
}

static void media_playback_thread(void *arg) {
    (void)arg;
    AudioStream *stream = audio_stream_open(g_media.headless);
    MediaDecoder *dec = NULL;
    f32 chunk[MEDIA_CHUNK_FRAMES * 2];

    b32 is_playing = 0;
    b32 is_paused = 0;
    f32 cur_dur = 0.0f;
    f32 crop_start = 0.0f;
    f32 crop_end = 0.0f;
    f32 vol = 0.65f;
    b32 muted = 0;
    f32 cur_gain = media_volume_to_gain(vol, muted);
    u64 last_pos_bump_ns = 0;
    i32 fade_in_pos = 0;
    i32 fade_in_len = 0;

    for (;;) {
        os_mutex_lock(g_media.mu);
        while (!g_media.stopping && g_media.cmd_mask == 0u && (!is_playing || is_paused || !dec)) {
            os_cond_wait(g_media.cv, g_media.mu);
        }
        if (g_media.stopping) {
            os_mutex_unlock(g_media.mu);
            break;
        }
        u32 mask = g_media.cmd_mask;
        g_media.cmd_mask = 0u;
        char open_full[OS_PATH_MAX];
        char open_rel[MEDIA_PATH_MAX];
        char open_name[MEDIA_NAME_MAX];
        u64 open_hash = 0;
        u8 open_fmt = MEDIA_FMT_UNKNOWN;
        f32 arg_open_start = 0.0f, arg_seek = 0.0f, arg_cs = 0.0f, arg_ce = 0.0f;
        b32 arg_paused = 0;
        b32 arg_probe_head = 0;
        if (mask & MEDIA_CMD_BIT_OPEN) {
            s8_copy_z(s8_from_cstr(g_media.cmd_full_path), open_full, sizeof(open_full));
            s8_copy_z(s8_from_cstr(g_media.cmd_relpath), open_rel, sizeof(open_rel));
            s8_copy_z(s8_from_cstr(g_media.cmd_name), open_name, sizeof(open_name));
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
        }
        if (mask & MEDIA_CMD_BIT_SEEK) arg_seek = g_media.cmd_seek_sec;
        if (mask & MEDIA_CMD_BIT_PAUSE) arg_paused = g_media.cmd_paused;
        vol = g_media.volume;
        muted = g_media.muted;
        os_mutex_unlock(g_media.mu);

        if (mask & MEDIA_CMD_BIT_STOP) {
            audio_stream_stop(stream);
            if (dec) {
                media_codec_close(dec);
                dec = NULL;
            }
            is_playing = 0;
            is_paused = 0;
            os_mutex_lock(g_media.mu);
            g_media.view->has_track = 0;
            g_media.view->playing = 0;
            g_media.view->paused = 0;
            g_media.view->position_sec = 0.0f;
            os_mutex_unlock(g_media.mu);
            bump_view_rev();
        }
        if (mask & MEDIA_CMD_BIT_OPEN) {
            /* Stop stream BEFORE open+seek so PulseAudio stays silent & corked while
             * decoding/seeking to crop_start, then prepare + fade-in cleanly. */
            audio_stream_stop(stream);
            if (dec) {
                media_codec_close(dec);
                dec = NULL;
            }
            f32 dur = 0.0f;
            u32 sr = 48000u;
            dec = media_codec_open(open_full, open_fmt, &dur, &sr);
            if (!dec) {
                is_playing = 0;
                is_paused = 0;
                cur_dur = 0.0f;
                OsStat fst;
                b32 file_gone = (!os_stat(open_full, &fst) || !fst.exists || !fst.is_file) ? 1 : 0;
                os_mutex_lock(g_media.mu);
                g_media.view->has_track = 0;
                g_media.view->playing = 0;
                g_media.view->paused = 0;
                if (file_gone) {
                    i32 tid = resolve_track_id_locked(open_rel, open_hash, NULL);
                    if (tid >= 0 && (u32)tid < g_media.track_count) {
                        g_media.tracks[tid].missing = 1u;
                    }
                    cstr_fmt(g_media.view->error_text, sizeof(g_media.view->error_text),
                             "File not found: %s", open_full);
                } else {
                    cstr_fmt(g_media.view->error_text, sizeof(g_media.view->error_text),
                             "Cannot decode audio file: %s", open_rel);
                }
                publish_view_locked();
                os_mutex_unlock(g_media.mu);
            } else {
                cur_dur = dur;
                b32 probed_auto = 0;
                if (arg_probe_head && arg_cs <= 0.01f) {
                    f32 head_trim = 0.0f;
                    if (media_codec_find_lead_silence(open_full, open_fmt,
                                                      MEDIA_AUTO_RMS_THRESH, MEDIA_AUTO_MARGIN_SEC,
                                                      MEDIA_AUTO_MIN_SILENCE, &head_trim) &&
                        head_trim > 0.01f) {
                        arg_cs = head_trim;
                        arg_open_start = head_trim;
                        probed_auto = 1;
                    }
                }
                crop_start = Clamp(0.0f, arg_cs, Max(0.0f, cur_dur - 0.05f));
                crop_end = (arg_ce > crop_start + 0.05f && arg_ce <= cur_dur) ? arg_ce : 0.0f;
                f32 eff_end = (crop_end > 0.0f) ? crop_end : cur_dur;
                f32 start_pos = Clamp(crop_start, arg_open_start, eff_end);
                if (start_pos > 0.001f) media_codec_seek_sec(dec, start_pos);
                b32 open_paused = ((mask & MEDIA_CMD_BIT_PAUSE) && arg_paused) ? 1 : 0;
                if (!open_paused) {
                    audio_stream_prepare(stream);
                    fade_in_pos = 0;
                    fade_in_len = 288; /* 6ms smooth ramp at 48kHz (zero click on mid-song crop) */
                }
                is_playing = 1;
                is_paused = open_paused;
                os_mutex_lock(g_media.mu);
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
                g_media.view->position_sec = start_pos;
                g_media.view->crop_start_sec = crop_start;
                g_media.view->crop_end_sec = crop_end;
                if (probed_auto) g_media.view->crop_is_auto = 1;
                g_media.view->track_hash = open_hash;
                s8_copy_z(s8_from_cstr(open_rel), g_media.view->track_relpath, sizeof(g_media.view->track_relpath));
                s8_copy_z(s8_from_cstr(open_name), g_media.view->track_name, sizeof(g_media.view->track_name));
                g_media.view->error_text[0] = '\0';
                os_mutex_unlock(g_media.mu);
                bump_view_rev();
            }
        }
        if ((mask & MEDIA_CMD_BIT_CROP) && !(mask & MEDIA_CMD_BIT_OPEN)) {
            crop_start = Clamp(0.0f, arg_cs, Max(0.0f, cur_dur - 0.05f));
            crop_end = (arg_ce > crop_start + 0.05f && arg_ce <= cur_dur) ? arg_ce : 0.0f;
            if (dec) {
                f32 pos = media_codec_position_sec(dec);
                f32 eff_end = (crop_end > crop_start + 0.05f) ? crop_end : cur_dur;
                if (pos < crop_start || pos > eff_end) {
                    f32 next_pos = Clamp(crop_start, pos, eff_end);
                    audio_stream_stop(stream);
                    media_codec_seek_sec(dec, next_pos);
                    if (is_playing && !is_paused) {
                        audio_stream_prepare(stream);
                        fade_in_pos = 0;
                        fade_in_len = 288;
                    }
                    pos = next_pos;
                }
                os_mutex_lock(g_media.mu);
                g_media.view->position_sec = pos;
                g_media.view->crop_start_sec = crop_start;
                g_media.view->crop_end_sec = crop_end;
                os_mutex_unlock(g_media.mu);
                bump_view_rev();
            }
        }
        if ((mask & MEDIA_CMD_BIT_SEEK) && dec) {
            f32 eff_end = (crop_end > crop_start + 0.05f) ? crop_end : cur_dur;
            f32 clamped = Clamp(crop_start, arg_seek, eff_end);
            audio_stream_stop(stream);
            media_codec_seek_sec(dec, clamped);
            if (is_playing && !is_paused) {
                audio_stream_prepare(stream);
                fade_in_pos = 0;
                fade_in_len = 288;
            }
            os_mutex_lock(g_media.mu);
            g_media.view->position_sec = clamped;
            os_mutex_unlock(g_media.mu);
            bump_view_rev();
        }
        if ((mask & MEDIA_CMD_BIT_PAUSE) && !(mask & MEDIA_CMD_BIT_OPEN)) {
            b32 was_paused = is_paused;
            is_paused = arg_paused ? 1 : 0;
            if (is_paused) {
                audio_stream_stop(stream);
            } else if (was_paused && dec && is_playing) {
                audio_stream_prepare(stream);
                fade_in_pos = 0;
                fade_in_len = 192;
            }
            os_mutex_lock(g_media.mu);
            g_media.view->paused = is_paused;
            g_media.view->playing = (dec != NULL && is_playing && !is_paused) ? 1 : 0;
            os_mutex_unlock(g_media.mu);
            bump_view_rev();
        }
        if (mask & MEDIA_CMD_BIT_VOLUME) {
            os_mutex_lock(g_media.mu);
            g_media.view->volume = vol;
            g_media.view->muted = muted;
            os_mutex_unlock(g_media.mu);
            bump_view_rev();
        }

        if (dec && is_playing && !is_paused) {
            i32 got = media_codec_read_48k_stereo(dec, chunk, MEDIA_CHUNK_FRAMES);
            f32 pos = media_codec_position_sec(dec);
            f32 eff_end = (crop_end > crop_start + 0.05f) ? crop_end : cur_dur;
            int hit_end = (got <= 0) || (eff_end > 0.0f && pos >= eff_end - 0.005f);

            if (got > 0) {
                f32 target_gain = media_volume_to_gain(vol, muted);
                for (i32 i = 0; i < got; ++i) {
                    f32 dg = target_gain - cur_gain;
                    if (dg > 1e-5f || dg < -1e-5f) cur_gain += dg * 0.006f;
                    else cur_gain = target_gain;
                    f32 env = cur_gain;
                    if (fade_in_pos < fade_in_len) {
                        env *= (f32)(fade_in_pos + 1) / (f32)fade_in_len;
                        fade_in_pos++;
                    }
                    chunk[i * 2 + 0] = Clamp(-1.0f, chunk[i * 2 + 0] * env, 1.0f);
                    chunk[i * 2 + 1] = Clamp(-1.0f, chunk[i * 2 + 1] * env, 1.0f);
                }
                audio_stream_write(stream, chunk, got);
                if (g_media.headless) os_sleep_ms(5);
            }

            os_mutex_lock(g_media.mu);
            /* Do not clobber a freshly queued open/seek/stop/crop with a pre-command position. */
            if (!(g_media.cmd_mask & (MEDIA_CMD_BIT_OPEN | MEDIA_CMD_BIT_SEEK |
                                      MEDIA_CMD_BIT_STOP | MEDIA_CMD_BIT_CROP))) {
                g_media.view->position_sec = hit_end ? eff_end : pos;
                if (hit_end) {
                    is_playing = 0;
                    g_media.view->playing = 0;
                    advance_track_locked(+1, 1);
                    g_media.eof_advanced = 1;
                }
            }
            os_mutex_unlock(g_media.mu);
            /* Structural changes (track end) wake UI immediately; steady playhead ticks pace at ~6 Hz
             * so untouched playback doesn't burn 60-144 FPS OpenGL/DWM CPU. */
            u64 now_ns = os_now_ns();
            if (hit_end || (now_ns - last_pos_bump_ns) >= 160000000ull) {
                last_pos_bump_ns = now_ns;
                bump_view_rev();
            }
        }
    }

    if (dec) media_codec_close(dec);
    audio_stream_close(stream);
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
        load_persisted_state_locked(saved_dir, sizeof(saved_dir));
        rebind_playlist_ids_locked();
        rebuild_filtered_sorted_locked();
        init_undo_baseline_locked();
        publish_view_locked();
    }
    os_mutex_unlock(g_media.mu);
    if (need_load) {
        char env_dir[MEDIA_PATH_MAX] = "";
        char def_dir[MEDIA_PATH_MAX] = "";
        if (os_env_get("MUSICPLAYER_DIR", env_dir, sizeof(env_dir)) && env_dir[0]) {
            if (saved_dir[0] && !cstr_eq(saved_dir, env_dir)) {
                os_mutex_lock(g_media.mu);
                free_ext_paths_locked();
                os_mutex_unlock(g_media.mu);
            }
            media_set_dir(env_dir);
        } else if (saved_dir[0]) {
            media_set_dir(saved_dir);
        } else if (os_music_dir(def_dir, sizeof(def_dir)) && def_dir[0]) {
            media_set_dir(def_dir);
        }
    }
}

static void media_normalize_input_path(const char *src, char *dst, usize cap) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src || !src[0]) return;
    while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') src++;
    usize len = (usize)cstr_len(src);
    while (len > 0 && (src[len - 1] == ' ' || src[len - 1] == '\t' ||
                       src[len - 1] == '\r' || src[len - 1] == '\n')) len--;
    if (len >= 2 && ((src[0] == '"' && src[len - 1] == '"') ||
                     (src[0] == '\'' && src[len - 1] == '\''))) {
        src++;
        len -= 2;
    }
    usize out = 0;
    for (usize i = 0; i < len && out + 1 < cap; ++i) {
        char c = src[i];
        dst[out++] = (c == '\\') ? '/' : c;
    }
    dst[out] = '\0';
    while (out > 1 && dst[out - 1] == '/') {
        if (out == 3 && dst[1] == ':') break; /* preserve Windows drive root like C:/ */
        dst[--out] = '\0';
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

static void media_set_dir_internal(const char *dir_path, b32 record_undo) {
    if (!g_media.initialized || !dir_path || !dir_path[0]) return;
    char norm[OS_PATH_MAX];
    media_normalize_input_path(dir_path, norm, sizeof(norm));
    if (!norm[0]) return;
    char resolved[OS_PATH_MAX];
    const char *use_dir = norm;
    if (os_path_realpath(norm, resolved, sizeof(resolved))) use_dir = resolved;
    MediaScanReq req;
    MemoryZero(&req, sizeof(req));
    req.mode = MEDIA_SCAN_FULL;
    s8_copy_z(s8_from_cstr(use_dir), req.dir, sizeof(req.dir));
    __atomic_add_fetch(&g_media.scan_gen, 1u, __ATOMIC_ACQ_REL);
    os_mutex_lock(g_media.mu);
    b32 had_prev_dir = (g_media.view->music_dir[0] != '\0') ? 1 : 0;
    b32 dir_changed = (had_prev_dir && !media_path_eq(g_media.view->music_dir, req.dir)) ? 1 : 0;
    if (dir_changed) {
        free_ext_paths_locked();
    }
    s8_copy_z(s8_from_cstr(req.dir), g_media.view->music_dir, sizeof(g_media.view->music_dir));
    g_media.lib_offset = 0;
    if (!had_prev_dir && g_media.undo_count > 0 && !g_media.undo_snaps[0].music_dir[0]) {
        /* Stamp initial startup folder onto baseline snapshot so undoing the first folder switch restores it. */
        s8_copy_z(s8_from_cstr(req.dir), g_media.undo_snaps[0].music_dir, sizeof(g_media.undo_snaps[0].music_dir));
    }
    if (record_undo && dir_changed) {
        record_undo_point_locked(MEDIA_SNAP_STRUCTURAL);
    }
    persist_state_locked();
    publish_view_locked();
    os_mutex_unlock(g_media.mu);
    os_worker_submit(g_media.scanner, &req);
}

void media_set_dir(const char *dir_path) {
    media_set_dir_internal(dir_path, 1);
}

/* Iteratively expand any dropped folders + loose audio files into a flat sorted list of full paths. */
static u32 media_collect_dropped_audio(const char *const *paths, u32 count, char ***out_files) {
    *out_files = NULL;
    char **files = NULL;
    u32 fcount = 0, fcap = 0;

    for (u32 i = 0; i < count; ++i) {
        if (!paths[i] || !paths[i][0]) continue;
        char norm[OS_PATH_MAX], resolved[OS_PATH_MAX];
        media_normalize_input_path(paths[i], norm, sizeof(norm));
        if (!norm[0]) continue;
        OsStat st;
        if (!os_stat(norm, &st) || !st.exists) continue;
        const char *canon = os_path_realpath(norm, resolved, sizeof(resolved)) ? resolved : norm;
        if (st.is_file) {
            if (detect_audio_format(canon) == MEDIA_FMT_UNKNOWN) continue;
            if (fcount == fcap) {
                u32 ncap = fcap ? fcap * 2u : 32u;
                char **grown = (char **)os_mem_realloc(files, (usize)ncap * sizeof(char *));
                if (!grown) break;
                files = grown;
                fcap = ncap;
            }
            files[fcount++] = os_strdup(canon);
        } else if (st.is_dir) {
            u32 start_idx = fcount;
            MediaVisitedSet visited = {0};
            media_visited_add(&visited, canon, &st);
            u32 dir_cap = 64u, sp = 0u;
            MediaDirStackItem *dir_stack = (MediaDirStackItem *)os_mem_alloc((usize)dir_cap * sizeof(*dir_stack));
            if (dir_stack) {
                char *seed = os_strdup(canon);
                if (seed) {
                    dir_stack[sp].path = seed;
                    dir_stack[sp].depth = 0u;
                    sp++;
                }
            }
            while (dir_stack && sp > 0u) {
                MediaDirStackItem item = dir_stack[--sp];
                char *cur = item.path;
                OsDir *d = os_dir_open(cur);
                if (d) {
                    char ename[512];
                    OsStat cst;
                    while (os_dir_next_stat(d, ename, sizeof(ename), &cst)) {
                        if (ename[0] == '.' || !cst.exists) continue;
                        char child[OS_PATH_MAX];
                        usize clen = (usize)cstr_len(cur);
                        if (clen > 0 && cur[clen - 1] == '/') {
                            if (cstr_fmt(child, sizeof(child), "%s%s", cur, ename) >= sizeof(child)) continue;
                        } else {
                            if (cstr_fmt(child, sizeof(child), "%s/%s", cur, ename) >= sizeof(child)) continue;
                        }
                        if (cst.is_dir) {
                            if (item.depth >= MEDIA_MAX_SCAN_DEPTH) continue;
                            if (!media_visited_add(&visited, child, &cst)) continue;
                            if (sp == dir_cap) {
                                u32 ndc = dir_cap * 2u;
                                MediaDirStackItem *grown = (MediaDirStackItem *)os_mem_realloc(dir_stack, (usize)ndc * sizeof(*grown));
                                if (grown) {
                                    dir_stack = grown;
                                    dir_cap = ndc;
                                }
                            }
                            if (sp < dir_cap) {
                                char *dup = os_strdup(child);
                                if (dup) {
                                    dir_stack[sp].path = dup;
                                    dir_stack[sp].depth = item.depth + 1u;
                                    sp++;
                                }
                            }
                        } else if (cst.is_file && detect_audio_format(ename) != MEDIA_FMT_UNKNOWN) {
                            if (fcount == fcap) {
                                u32 ncap = fcap ? fcap * 2u : 64u;
                                char **grown = (char **)os_mem_realloc(files, (usize)ncap * sizeof(char *));
                                if (!grown) break;
                                files = grown;
                                fcap = ncap;
                            }
                            char *dup = os_strdup(child);
                            if (dup) files[fcount++] = dup;
                        }
                    }
                    os_dir_close(d);
                }
                os_mem_free(cur);
            }
            while (dir_stack && sp > 0u) os_mem_free(dir_stack[--sp].path);
            os_mem_free(dir_stack);
            media_visited_free(&visited);

            /* Sort collected files from this folder alphabetically (preserves 01_, 02_ track order). */
            for (u32 a = start_idx + 1u; a < fcount; ++a) {
                char *key = files[a];
                u32 b = a;
                while (b > start_idx && cstr_cmp_ci(files[b - 1u], key) > 0) {
                    files[b] = files[b - 1u];
                    b--;
                }
                files[b] = key;
            }
        }
    }
    *out_files = files;
    return fcount;
}

static b32 playlist_has_track_locked(i32 tid, const char *rel) {
    for (u32 i = 0; i < g_media.playlist_count; ++i) {
        if (tid >= 0 && g_media.playlist[i].track_id == tid) return 1;
        if (rel && rel[0] && g_media.playlist[i].relpath && media_path_eq(g_media.playlist[i].relpath, rel)) return 1;
    }
    return 0;
}

int media_handle_dropped_paths(const char *const *paths, u32 count,
                               int has_pos, f32 drop_x, f32 drop_y) {
    if (!g_media.initialized || !paths || count == 0) return 0;

    b32 on_playlist = 0;
    char cur_root[MEDIA_PATH_MAX] = "";
    os_mutex_lock(g_media.mu);
    if (g_media.view) s8_copy_z(s8_from_cstr(g_media.view->music_dir), cur_root, sizeof(cur_root));
    if (has_pos && g_media.pl_rect_w > 0 && g_media.pl_rect_h > 0 &&
        drop_x >= (f32)g_media.pl_rect_x && drop_x < (f32)(g_media.pl_rect_x + g_media.pl_rect_w) &&
        drop_y >= (f32)g_media.pl_rect_y && drop_y < (f32)(g_media.pl_rect_y + g_media.pl_rect_h)) {
        on_playlist = 1;
    }
    os_mutex_unlock(g_media.mu);

    /* Case 1: Dropped onto Playlist pane -> expand any folders + audio files and append to Playlist! */
    if (on_playlist) {
        char **audio_files = NULL;
        u32 acount = media_collect_dropped_audio(paths, count, &audio_files);
        if (acount == 0u) {
            os_mem_free(audio_files);
            return 0;
        }
        u8 *scratch = (u8 *)os_mem_alloc(65536u);
        int mutated = 0;
        for (u32 i = 0; i < acount; ++i) {
            const char *full = audio_files[i];
            if (!full || !full[0]) continue;
            OsStat st;
            if (!os_stat(full, &st) || !st.exists || !st.is_file) continue;
            u8 fmt = detect_audio_format(full);
            if (fmt == MEDIA_FMT_UNKNOWN) continue;

            char rel_buf[MEDIA_PATH_MAX];
            b32 is_ext = 1;
            if (cur_root[0] && media_relpath_under_root(cur_root, full, rel_buf, sizeof(rel_buf))) {
                is_ext = 0;
            } else {
                s8_copy_z(s8_from_cstr(full), rel_buf, sizeof(rel_buf));
            }

            os_mutex_lock(g_media.mu);
            i32 existing_tid = resolve_track_id_locked(rel_buf, 0ULL, NULL);
            if (existing_tid >= 0 && (u32)existing_tid < g_media.track_count) {
                TrackItem *et = &g_media.tracks[existing_tid];
                if (et->missing) {
                    et->missing = 0u;
                    mutated++;
                }
                if (!playlist_has_track_locked(existing_tid, et->relpath)) {
                    ensure_track_hash_locked((u32)existing_tid);
                    push_playlist_entry_locked(et->relpath, et->content_hash, existing_tid);
                    mutated++;
                }
                os_mutex_unlock(g_media.mu);
                continue;
            }
            os_mutex_unlock(g_media.mu);

            f32 dur = 0.0f;
            u32 rate = 48000u;
            u64 hash = 0ULL;
            if (scratch) {
                media_codec_probe_fast(full, fmt, st.size, scratch, &dur, &rate, &hash);
            } else {
                media_codec_probe(full, fmt, &dur, &rate);
                hash = hash_audio_file_fast(full, st.size);
            }

            os_mutex_lock(g_media.mu);
            i32 tid = resolve_track_id_locked(rel_buf, 0ULL, NULL);
            if (tid < 0) {
                tid = media_heal_moved_track_locked(
                    rel_buf, is_ext, media_basename(full),
                    st.size, st.ctime_sec > 0 ? st.ctime_sec : st.mtime_sec, st.mtime_sec,
                    dur, rate, hash, fmt);
                if (tid >= 0) mutated++;
            }
            if (tid < 0) {
                if (g_media.track_count == g_media.track_cap) {
                    u32 next_cap = g_media.track_cap ? g_media.track_cap * 2u : 64u;
                    TrackItem *grown = (TrackItem *)os_mem_realloc(g_media.tracks, (usize)next_cap * sizeof(*grown));
                    if (grown) {
                        g_media.tracks = grown;
                        g_media.track_cap = next_cap;
                    }
                }
                if (g_media.track_count < g_media.track_cap) {
                    tid = (i32)g_media.track_count;
                    TrackItem *t = &g_media.tracks[g_media.track_count++];
                    MemoryZero(t, sizeof(*t));
                    t->name = os_strdup(media_basename(full));
                    t->relpath = os_strdup(rel_buf);
                    t->relpath_hash = media_path_hash(rel_buf);
                    t->duration_sec = dur;
                    t->sample_rate = rate;
                    t->created_sec = st.ctime_sec > 0 ? st.ctime_sec : st.mtime_sec;
                    t->modified_sec = st.mtime_sec;
                    t->file_size = st.size;
                    t->content_hash = hash;
                    t->crop_idx = -1;
                    t->format = fmt;
                    t->meta_ready = 1u;
                    t->is_external = is_ext ? 1u : 0u;
                    g_media.library_total_sec += (f64)dur;
                    if (is_ext) push_ext_path_locked(full);
                    mutated++;
                }
            }
            if (tid >= 0 && (u32)tid < g_media.track_count) {
                const TrackItem *t = &g_media.tracks[tid];
                if (!playlist_has_track_locked(tid, t->relpath)) {
                    push_playlist_entry_locked(t->relpath, t->content_hash, tid);
                    mutated++;
                }
            }
            os_mutex_unlock(g_media.mu);
        }
        os_mem_free(scratch);
        for (u32 i = 0; i < acount; ++i) os_mem_free(audio_files[i]);
        os_mem_free(audio_files);

        if (mutated > 0) {
            os_mutex_lock(g_media.mu);
            rebuild_track_indices_locked();
            rebind_playlist_ids_locked();
            rebuild_filtered_sorted_locked();
            if (g_media.shuffle) {
                if (g_media.play_source == MEDIA_SOURCE_PLAYLIST) {
                    rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, g_media.playlist_playing_idx, 1);
                } else if (g_media.play_source == MEDIA_SOURCE_LIBRARY) {
                    rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, active_library_filtered_idx_locked(), 1);
                }
            }
            record_undo_point_locked(MEDIA_SNAP_STRUCTURAL);
            persist_state_locked();
            g_media.view->scan_revision++;
            publish_view_locked();
            os_mutex_unlock(g_media.mu);
            return 1;
        }
        return 0;
    }

    /* Case 2: Dropped onto Library (or outside Playlist) — folder switches music_dir; files add to Library. */
    char first_dir[OS_PATH_MAX] = "";
    for (u32 i = 0; i < count; ++i) {
        if (!paths[i] || !paths[i][0]) continue;
        char norm[OS_PATH_MAX];
        media_normalize_input_path(paths[i], norm, sizeof(norm));
        if (!norm[0]) continue;
        OsStat st;
        if (os_stat(norm, &st) && st.exists && st.is_dir) {
            s8_copy_z(s8_from_cstr(norm), first_dir, sizeof(first_dir));
            break;
        }
    }
    if (first_dir[0]) {
        media_set_dir_internal(first_dir, 0);
        char new_root[MEDIA_PATH_MAX] = "";
        os_mutex_lock(g_media.mu);
        s8_copy_z(s8_from_cstr(g_media.view->music_dir), new_root, sizeof(new_root));
        b32 pinned_any = 0;
        for (u32 i = 0; i < count; ++i) {
            if (!paths[i] || !paths[i][0]) continue;
            char norm[OS_PATH_MAX], resolved[OS_PATH_MAX], under_rel[MEDIA_PATH_MAX];
            media_normalize_input_path(paths[i], norm, sizeof(norm));
            if (!norm[0]) continue;
            OsStat st;
            if (!os_stat(norm, &st) || !st.exists || !st.is_file) continue;
            if (detect_audio_format(norm) == MEDIA_FMT_UNKNOWN) continue;
            const char *use_p = os_path_realpath(norm, resolved, sizeof(resolved)) ? resolved : norm;
            if (new_root[0] && media_relpath_under_root(new_root, use_p, under_rel, sizeof(under_rel))) continue;
            push_ext_path_locked(use_p);
            pinned_any = 1;
        }
        if (!media_path_eq(cur_root, new_root) || pinned_any) {
            record_undo_point_locked(MEDIA_SNAP_STRUCTURAL);
            persist_state_locked();
            publish_view_locked();
        }
        os_mutex_unlock(g_media.mu);
        if (pinned_any) media_rescan();
        return 1;
    }

    /* Audio file(s) dropped onto Library — probe fast off-mutex, auto-heal missing or append to listing. */
    u8 *scratch = (u8 *)os_mem_alloc(65536u);
    int added = 0;
    for (u32 i = 0; i < count; ++i) {
        if (!paths[i] || !paths[i][0]) continue;
        char norm[OS_PATH_MAX], resolved[OS_PATH_MAX];
        media_normalize_input_path(paths[i], norm, sizeof(norm));
        if (!norm[0]) continue;
        OsStat st;
        if (!os_stat(norm, &st) || !st.exists || !st.is_file) continue;
        u8 fmt = detect_audio_format(norm);
        if (fmt == MEDIA_FMT_UNKNOWN) continue;
        const char *full = os_path_realpath(norm, resolved, sizeof(resolved)) ? resolved : norm;

        char rel_buf[MEDIA_PATH_MAX];
        b32 is_ext = 1;
        if (cur_root[0] && media_relpath_under_root(cur_root, full, rel_buf, sizeof(rel_buf))) {
            is_ext = 0;
        } else {
            s8_copy_z(s8_from_cstr(full), rel_buf, sizeof(rel_buf));
        }

        /* Quick duplicate check before probing (allow healing if existing track was missing). */
        os_mutex_lock(g_media.mu);
        i32 ex_tid = resolve_track_id_locked(rel_buf, 0ULL, NULL);
        b32 exists_live = (ex_tid >= 0 && (u32)ex_tid < g_media.track_count && !g_media.tracks[ex_tid].missing) ? 1 : 0;
        if (ex_tid >= 0 && (u32)ex_tid < g_media.track_count && g_media.tracks[ex_tid].missing) {
            g_media.tracks[ex_tid].missing = 0u;
            added++;
            exists_live = 1;
        }
        os_mutex_unlock(g_media.mu);
        if (exists_live) continue;

        f32 dur = 0.0f;
        u32 rate = 48000u;
        u64 hash = 0ULL;
        if (scratch) {
            media_codec_probe_fast(full, fmt, st.size, scratch, &dur, &rate, &hash);
        } else {
            media_codec_probe(full, fmt, &dur, &rate);
            hash = hash_audio_file_fast(full, st.size);
        }

        os_mutex_lock(g_media.mu);
        if (resolve_track_id_locked(rel_buf, 0ULL, NULL) < 0) {
            i32 healed = media_heal_moved_track_locked(
                rel_buf, is_ext, media_basename(full),
                st.size, st.ctime_sec > 0 ? st.ctime_sec : st.mtime_sec, st.mtime_sec,
                dur, rate, hash, fmt);
            if (healed >= 0) {
                added++;
            } else {
                if (g_media.track_count == g_media.track_cap) {
                    u32 next_cap = g_media.track_cap ? g_media.track_cap * 2u : 64u;
                    TrackItem *grown = (TrackItem *)os_mem_realloc(g_media.tracks, (usize)next_cap * sizeof(*grown));
                    if (grown) {
                        g_media.tracks = grown;
                        g_media.track_cap = next_cap;
                    }
                }
                if (g_media.track_count < g_media.track_cap) {
                    TrackItem *t = &g_media.tracks[g_media.track_count++];
                    MemoryZero(t, sizeof(*t));
                    t->name = os_strdup(media_basename(full));
                    t->relpath = os_strdup(rel_buf);
                    t->relpath_hash = media_path_hash(rel_buf);
                    t->duration_sec = dur;
                    t->sample_rate = rate;
                    t->created_sec = st.ctime_sec > 0 ? st.ctime_sec : st.mtime_sec;
                    t->modified_sec = st.mtime_sec;
                    t->file_size = st.size;
                    t->content_hash = hash;
                    t->crop_idx = -1;
                    t->format = fmt;
                    t->meta_ready = 1u;
                    t->is_external = is_ext ? 1u : 0u;
                    g_media.library_total_sec += (f64)dur;
                    if (is_ext) push_ext_path_locked(full);
                    added++;
                }
            }
        }
        os_mutex_unlock(g_media.mu);
    }
    os_mem_free(scratch);

    if (added > 0) {
        os_mutex_lock(g_media.mu);
        rebuild_track_indices_locked();
        rebind_playlist_ids_locked();
        rebuild_filtered_sorted_locked();
        if (g_media.shuffle && g_media.play_source == MEDIA_SOURCE_LIBRARY) {
            rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, active_library_filtered_idx_locked(), 1);
        }
        record_undo_point_locked(MEDIA_SNAP_STRUCTURAL);
        persist_state_locked();
        g_media.view->scan_revision++;
        publish_view_locked();
        if (g_media.view->missing_tracks == 0u && g_media.view->playlist_missing == 0u &&
            cstr_starts_with(g_media.view->error_text, "File not found:")) {
            g_media.view->error_text[0] = '\0';
            bump_view_rev();
        }
        os_mutex_unlock(g_media.mu);
        return 1;
    }
    return 0;
}

void media_rescan(void) {
    if (!g_media.initialized || !g_media.view) return;
    MediaScanReq req;
    MemoryZero(&req, sizeof(req));
    __atomic_add_fetch(&g_media.scan_gen, 1u, __ATOMIC_ACQ_REL);
    os_mutex_lock(g_media.mu);
    s8_copy_z(s8_from_cstr(g_media.view->music_dir), req.dir, sizeof(req.dir));
    os_mutex_unlock(g_media.mu);
    if (req.dir[0]) os_worker_submit(g_media.scanner, &req);
}

void media_set_sort(u32 sort_col, b32 sort_desc) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_media.sort_col = Min(sort_col, 3u);
    g_media.sort_desc = sort_desc ? 1 : 0;
    rebuild_filtered_sorted_locked();
    if (g_media.shuffle && g_media.play_source == MEDIA_SOURCE_LIBRARY) {
        rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, active_library_filtered_idx_locked(), 1);
    }
    persist_state_locked();
    publish_view_locked();
    os_mutex_unlock(g_media.mu);
}

void media_set_filter(const char *query) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    s8_copy_z(s8_from_cstr(query ? query : ""), g_media.filter_query, sizeof(g_media.filter_query));
    g_media.lib_offset = 0;
    rebuild_filtered_sorted_locked();
    if (g_media.shuffle && g_media.play_source == MEDIA_SOURCE_LIBRARY) {
        rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, active_library_filtered_idx_locked(), 1);
    }
    publish_view_locked();
    os_mutex_unlock(g_media.mu);
}

void media_set_lib_window(u32 offset) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (g_media.lib_offset != offset) {
        g_media.lib_offset = offset;
        publish_view_locked();
    }
    os_mutex_unlock(g_media.mu);
}

void media_set_pl_window(u32 offset) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (g_media.pl_offset != offset) {
        g_media.pl_offset = offset;
        publish_view_locked();
    }
    os_mutex_unlock(g_media.mu);
}

static void mark_mutated_locked(u8 snap_kind) {
    if (g_media.undo_group_depth > 0) {
        g_media.undo_group_dirty = 1;
        if (snap_kind == MEDIA_SNAP_PLAYBACK) g_media.undo_group_snap_kind = MEDIA_SNAP_PLAYBACK;
        publish_view_locked();
    } else {
        record_undo_point_locked(snap_kind);
        persist_state_locked();
        publish_view_locked();
    }
}

static u8 resolve_removed_playing_locked(i32 removed_idx, b32 was_paused) {
    if (g_media.play_source != MEDIA_SOURCE_PLAYLIST) return MEDIA_SNAP_STRUCTURAL;
    if (g_media.playlist_count > 0u) {
        i32 next_idx = -1;
        if (g_media.shuffle) {
            rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, -1, 0);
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
                queue_open_track_locked((u32)tid, MEDIA_SOURCE_PLAYLIST, next_idx, -1.0f);
                if (was_paused && g_media.view) {
                    g_media.cmd_paused = 1;
                    g_media.cmd_mask |= MEDIA_CMD_BIT_PAUSE;
                    g_media.view->paused = 1;
                    g_media.view->playing = 0;
                }
                if (g_media.shuffle) {
                    rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, next_idx, 1);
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
            rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, active_library_filtered_idx_locked(), 1);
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
    if (filtered_idx < g_media.filtered_count) {
        u32 tid = g_media.filtered[filtered_idx];
        if (queue_open_track_locked(tid, MEDIA_SOURCE_LIBRARY, -1, -1.0f)) {
            if (g_media.undo_group_depth == 0) stamp_live_playback_on_current_snap_locked();
            if (g_media.shuffle) {
                rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, (i32)filtered_idx, 1);
            }
            mark_mutated_locked(MEDIA_SNAP_PLAYBACK);
        } else {
            publish_view_locked();
        }
    }
    os_mutex_unlock(g_media.mu);
}

void media_play_playlist_row(u32 pl_idx) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (pl_idx < g_media.playlist_count) {
        i32 tid = g_media.playlist[pl_idx].track_id;
        if (tid >= 0 && (u32)tid < g_media.track_count) {
            if (queue_open_track_locked((u32)tid, MEDIA_SOURCE_PLAYLIST, (i32)pl_idx, -1.0f)) {
                if (g_media.undo_group_depth == 0) stamp_live_playback_on_current_snap_locked();
                if (g_media.shuffle) {
                    rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, (i32)pl_idx, 1);
                }
                mark_mutated_locked(MEDIA_SNAP_PLAYBACK);
            } else {
                publish_view_locked();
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
            publish_view_locked();
        }
    }
    os_mutex_unlock(g_media.mu);
}

void media_set_paused(b32 paused) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (g_media.view && g_media.view->has_track) {
        if (g_media.undo_group_depth == 0) stamp_live_playback_on_current_snap_locked();
        g_media.cmd_paused = paused ? 1 : 0;
        g_media.cmd_mask |= MEDIA_CMD_BIT_PAUSE;
        /* Optimistic immediate UI update. */
        g_media.view->paused = g_media.cmd_paused;
        g_media.view->playing = (g_media.view->has_track && !g_media.cmd_paused) ? 1 : 0;
        os_cond_signal(g_media.cv);
        mark_mutated_locked(MEDIA_SNAP_PLAYBACK);
    }
    os_mutex_unlock(g_media.mu);
}

void media_stop(void) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (g_media.undo_group_depth == 0) stamp_live_playback_on_current_snap_locked();
    g_media.play_source = MEDIA_SOURCE_NONE;
    g_media.active_track_id = -1;
    g_media.playlist_playing_idx = -1;
    g_media.cmd_mask = MEDIA_CMD_BIT_STOP;
    g_media.view->has_track = 0;
    g_media.view->playing = 0;
    g_media.view->paused = 0;
    g_media.view->position_sec = 0.0f;
    os_cond_signal(g_media.cv);
    mark_mutated_locked(MEDIA_SNAP_PLAYBACK);
    os_mutex_unlock(g_media.mu);
}

void media_seek(f32 pos_sec) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (g_media.view && g_media.view->has_track) {
        if (g_media.undo_group_depth == 0) stamp_live_playback_on_current_snap_locked();
        f32 cs = g_media.view->crop_start_sec;
        f32 ce = (g_media.view->crop_end_sec > cs + 0.05f) ? g_media.view->crop_end_sec : g_media.view->duration_sec;
        f32 clamped = Clamp(cs, pos_sec, Max(cs, ce));
        g_media.cmd_seek_sec = clamped;
        g_media.cmd_mask |= MEDIA_CMD_BIT_SEEK;
        g_media.view->position_sec = clamped;
        os_cond_signal(g_media.cv);
        mark_mutated_locked(MEDIA_SNAP_PLAYBACK);
    }
    os_mutex_unlock(g_media.mu);
}

void media_to_start(void) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    b32 acted = 0;
    f32 cs = g_media.view->crop_start_sec;
    if (g_media.view->position_sec <= cs + 2.0f &&
        ((g_media.play_source == MEDIA_SOURCE_PLAYLIST && g_media.playlist_count > 1u) ||
         (g_media.play_source == MEDIA_SOURCE_LIBRARY && g_media.filtered_count > 1u))) {
        if (g_media.undo_group_depth == 0) stamp_live_playback_on_current_snap_locked();
        advance_track_locked(-1, 0);
        acted = 1;
    } else if (g_media.view->has_track) {
        if (g_media.undo_group_depth == 0) stamp_live_playback_on_current_snap_locked();
        g_media.cmd_seek_sec = cs;
        g_media.cmd_mask |= MEDIA_CMD_BIT_SEEK;
        g_media.view->position_sec = cs;
        os_cond_signal(g_media.cv);
        acted = 1;
    }
    if (acted) mark_mutated_locked(MEDIA_SNAP_PLAYBACK);
    os_mutex_unlock(g_media.mu);
}

void media_to_end(void) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    b32 acted = 0;
    if ((g_media.play_source == MEDIA_SOURCE_PLAYLIST && g_media.playlist_count > 0u) ||
        (g_media.play_source == MEDIA_SOURCE_LIBRARY && g_media.filtered_count > 0u)) {
        if (g_media.undo_group_depth == 0) stamp_live_playback_on_current_snap_locked();
        advance_track_locked(+1, 0);
        acted = 1;
    } else if (g_media.view->has_track) {
        if (g_media.undo_group_depth == 0) stamp_live_playback_on_current_snap_locked();
        f32 ce = (g_media.view->crop_end_sec > g_media.view->crop_start_sec + 0.05f)
            ? g_media.view->crop_end_sec : g_media.view->duration_sec;
        f32 near_end = Max(g_media.view->crop_start_sec, ce - 0.1f);
        g_media.cmd_seek_sec = near_end;
        g_media.cmd_mask |= MEDIA_CMD_BIT_SEEK;
        g_media.view->position_sec = near_end;
        os_cond_signal(g_media.cv);
        acted = 1;
    }
    if (acted) mark_mutated_locked(MEDIA_SNAP_PLAYBACK);
    os_mutex_unlock(g_media.mu);
}

void media_set_loop(u32 loop_mode) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_media.loop_mode = Min(loop_mode, 2u);
    persist_state_locked();
    publish_view_locked();
    os_mutex_unlock(g_media.mu);
}

void media_set_shuffle(b32 shuffle) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_media.shuffle = shuffle ? 1 : 0;
    if (g_media.shuffle) {
        if (g_media.play_source == MEDIA_SOURCE_LIBRARY) {
            rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, active_library_filtered_idx_locked(), 1);
        } else {
            rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, g_media.playlist_playing_idx, 1);
        }
    }
    persist_state_locked();
    publish_view_locked();
    os_mutex_unlock(g_media.mu);
}

void media_set_volume(f32 volume, b32 muted) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_media.volume = Clamp(0.0f, volume, 1.0f);
    g_media.muted = muted ? 1 : 0;
    g_media.cmd_mask |= MEDIA_CMD_BIT_VOLUME;
    g_media.view->volume = g_media.volume;
    g_media.view->muted = g_media.muted;
    persist_state_locked();
    os_cond_signal(g_media.cv);
    os_mutex_unlock(g_media.mu);
    bump_view_rev();
}

void media_set_font_px(f32 font_px) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    g_media.font_px = Clamp(10.0f, font_px, 28.0f);
    if (g_media.view) g_media.view->font_px = g_media.font_px;
    persist_state_locked();
    os_mutex_unlock(g_media.mu);
    bump_view_rev();
}

void media_undo_begin_group(void) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (g_media.undo_group_depth == 0) {
        stamp_live_playback_on_current_snap_locked();
        g_media.undo_group_dirty = 0;
        g_media.undo_group_snap_kind = MEDIA_SNAP_STRUCTURAL;
        g_media.group_removed_playing_idx = -1;
        g_media.group_removed_was_paused = 0;
    }
    g_media.undo_group_depth++;
    os_mutex_unlock(g_media.mu);
}

void media_undo_end_group(void) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (g_media.undo_group_depth > 0) {
        g_media.undo_group_depth--;
        if (g_media.undo_group_depth == 0) {
            if (g_media.group_removed_playing_idx >= 0) {
                u8 sk = resolve_removed_playing_locked(g_media.group_removed_playing_idx,
                                                       g_media.group_removed_was_paused);
                if (sk == MEDIA_SNAP_PLAYBACK) g_media.undo_group_snap_kind = MEDIA_SNAP_PLAYBACK;
                g_media.group_removed_playing_idx = -1;
                g_media.group_removed_was_paused = 0;
            }
            if (g_media.undo_group_dirty) {
                record_undo_point_locked(g_media.undo_group_snap_kind);
                persist_state_locked();
                publish_view_locked();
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
        /* Avoid duplicate adds during a single paint drag stroke (O(1) cached membership). */
        if (!g_media.tracks[tid].in_playlist) {
            ensure_track_hash_locked(tid);
            const TrackItem *t = &g_media.tracks[tid];
            u32 new_pl_idx = g_media.playlist_count;
            push_playlist_entry_locked(t->relpath, t->content_hash, (i32)tid);
            /* If the currently playing Library track is added to Playlist, shift context seamlessly. */
            if (g_media.play_source == MEDIA_SOURCE_LIBRARY &&
                g_media.active_track_id == (i32)tid &&
                g_media.view && g_media.view->has_track) {
                g_media.play_source = MEDIA_SOURCE_PLAYLIST;
                g_media.playlist_playing_idx = (i32)new_pl_idx;
                if (g_media.shuffle) {
                    rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, g_media.playlist_playing_idx, 1);
                }
            } else if (g_media.shuffle && g_media.play_source == MEDIA_SOURCE_PLAYLIST) {
                rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, g_media.playlist_playing_idx, 1);
            }
            mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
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
            stamp_live_playback_on_current_snap_locked();
        }
        os_mem_free(g_media.playlist[pl_idx].relpath);
        for (u32 i = pl_idx + 1u; i < g_media.playlist_count; ++i) {
            g_media.playlist[i - 1u] = g_media.playlist[i];
        }
        g_media.playlist_count--;
        sync_track_flags_locked();
        if (removed_was_playing) {
            g_media.playlist_playing_idx = -1;
            if (g_media.undo_group_depth > 0) {
                g_media.group_removed_playing_idx = (i32)pl_idx;
                g_media.group_removed_was_paused = was_paused;
                mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
            } else {
                u8 sk = resolve_removed_playing_locked((i32)pl_idx, was_paused);
                mark_mutated_locked(sk);
            }
        } else {
            if (g_media.playlist_playing_idx > (i32)pl_idx) g_media.playlist_playing_idx--;
            if (g_media.undo_group_depth > 0 && g_media.group_removed_playing_idx > (i32)pl_idx) {
                g_media.group_removed_playing_idx--;
            }
            if (g_media.shuffle && g_media.play_source == MEDIA_SOURCE_PLAYLIST) {
                rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, g_media.playlist_playing_idx, 1);
            }
            mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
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
        mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
    }
    os_mutex_unlock(g_media.mu);
}

void media_playlist_clear(void) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (g_media.playlist_count > 0u) {
        free_playlist_entries(g_media.playlist, g_media.playlist_count);
        g_media.playlist = NULL;
        g_media.playlist_count = g_media.playlist_cap = 0;
        g_media.playlist_playing_idx = -1;
        g_media.pl_offset = 0;
        sync_track_flags_locked();
        if (g_media.play_source == MEDIA_SOURCE_PLAYLIST) {
            if (g_media.active_track_id >= 0 && (u32)g_media.active_track_id < g_media.track_count &&
                g_media.view && g_media.view->has_track) {
                /* Seamlessly keep playing the exact same song at the exact same position in Library. */
                g_media.play_source = MEDIA_SOURCE_LIBRARY;
                if (g_media.shuffle) {
                    rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, active_library_filtered_idx_locked(), 1);
                }
            } else {
                g_media.play_source = MEDIA_SOURCE_NONE;
                rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, -1, 0);
            }
        }
        mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
    }
    os_mutex_unlock(g_media.mu);
}

void media_set_crop(f32 crop_start_sec, f32 crop_end_sec, b32 record_undo) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (g_media.active_track_id >= 0 && (u32)g_media.active_track_id < g_media.track_count) {
        const TrackItem *t = &g_media.tracks[g_media.active_track_id];
        f32 dur = g_media.view->duration_sec > 0.0f ? g_media.view->duration_sec : t->duration_sec;
        f32 cs = Clamp(0.0f, crop_start_sec, Max(0.0f, dur - 0.1f));
        f32 ce = (crop_end_sec > cs + 0.1f && crop_end_sec < dur - 0.02f) ? crop_end_sec : 0.0f;
        u8 cleared = (cs <= 0.01f && ce <= 0.01f) ? 1u : 0u;
        upsert_crop_entry_locked(t->relpath, t->content_hash, cs, ce, cleared);
        apply_crop_cmd_locked(cs, ce, 0);
        if (record_undo) mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
        else publish_view_locked();
    }
    os_mutex_unlock(g_media.mu);
}

void media_clear_crop(void) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    if (g_media.active_track_id >= 0 && (u32)g_media.active_track_id < g_media.track_count) {
        const TrackItem *t = &g_media.tracks[g_media.active_track_id];
        /* Record explicit cleared override so auto-crop deadspace does NOT re-apply. */
        upsert_crop_entry_locked(t->relpath, t->content_hash, 0.0f, 0.0f, 1u);
        apply_crop_cmd_locked(0.0f, 0.0f, 0);
        mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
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
                sync_track_flags_locked();
                break;
            }
        }
        if (t->auto_analyzed < 2 && g_media.analyzer && g_media.view) {
            MediaAnalyzeReq areq;
            MemoryZero(&areq, sizeof(areq));
            if (media_format_full_path(g_media.view->music_dir, t->relpath,
                                       areq.full_path, sizeof(areq.full_path))) {
                s8_copy_z(s8_from_cstr(t->relpath), areq.relpath, sizeof(areq.relpath));
                areq.content_hash = t->content_hash;
                areq.format = t->format;
                os_worker_submit(g_media.analyzer, &areq);
            }
        }
        f32 cs = 0.0f, ce = 0.0f;
        b32 is_auto = 0;
        effective_track_duration_locked(tid, &cs, &ce, NULL, &is_auto);
        apply_crop_cmd_locked(cs, ce, is_auto);
        mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
    }
    os_mutex_unlock(g_media.mu);
}

void media_sync_undo_cursor(i32 target_cursor) {
    if (!g_media.initialized) return;
    os_mutex_lock(g_media.mu);
    i32 cur_seq = (g_media.undo_cursor >= 0 && g_media.undo_cursor < g_media.undo_count)
        ? g_media.undo_snaps[g_media.undo_cursor].seq_id : -1;
    if (target_cursor != cur_seq) {
        for (i32 i = 0; i < g_media.undo_count; ++i) {
            if (g_media.undo_snaps[i].seq_id == target_cursor) {
                restore_undo_snap_locked(i);
                publish_view_locked();
                break;
            }
        }
    }
    os_mutex_unlock(g_media.mu);
}

void media_browse_dir(const char *dir_or_prefix) {
    if (!g_media.initialized || !g_media.view) return;
    char raw[MEDIA_PATH_MAX];
    if (dir_or_prefix && dir_or_prefix[0]) {
        media_normalize_input_path(dir_or_prefix, raw, sizeof(raw));
    } else if (g_media.view->music_dir[0]) {
        media_normalize_input_path(g_media.view->music_dir, raw, sizeof(raw));
    } else if (!os_music_dir(raw, sizeof(raw))) {
        s8_copy_z(s8_lit("/"), raw, sizeof(raw));
    }
    if (!raw[0]) s8_copy_z(s8_lit("/"), raw, sizeof(raw));

    char scan_dir[MEDIA_PATH_MAX];
    char prefix[128];
    prefix[0] = '\0';
    b32 valid_dir = 0;

    OsStat st;
    if (os_stat(raw, &st) && st.exists && st.is_dir) {
        s8_copy_z(s8_from_cstr(raw), scan_dir, sizeof(scan_dir));
        valid_dir = 1;
    } else {
        /* Split into parent dir + partial filename prefix for live completion. */
        const char *sl = cstr_find_last_char(raw, '/');
        if (sl) {
            usize dlen = (usize)(sl - raw);
            if (dlen == 0) {
                s8_copy_z(s8_lit("/"), scan_dir, sizeof(scan_dir));
            } else if (dlen == 2 && raw[1] == ':') {
                scan_dir[0] = raw[0];
                scan_dir[1] = ':';
                scan_dir[2] = '/';
                scan_dir[3] = '\0';
            } else {
                if (dlen >= sizeof(scan_dir)) dlen = sizeof(scan_dir) - 1;
                MemoryCopy(scan_dir, raw, dlen);
                scan_dir[dlen] = '\0';
            }
            s8_copy_z(s8_from_cstr(sl + 1), prefix, sizeof(prefix));
        } else {
            s8_copy_z(s8_lit("."), scan_dir, sizeof(scan_dir));
            s8_copy_z(s8_from_cstr(raw), prefix, sizeof(prefix));
        }
    }

    char names[MEDIA_BROWSE_MAX][128];
    u32 count = 0;
    u32 audio_n = 0;
    OsDir *d = os_dir_open(scan_dir);
    if (d) {
        char ename[512];
        OsStat cst;
        usize plen = (usize)cstr_len(prefix);
        while (os_dir_next_stat(d, ename, sizeof(ename), &cst)) {
            if (ename[0] == '.' || !cst.exists) continue;
            if (cst.is_dir) {
                if (plen > 0) {
                    b32 match = 1;
                    for (usize k = 0; k < plen; ++k) {
                        if (ascii_lower((u8)ename[k]) != ascii_lower((u8)prefix[k])) {
                            match = 0;
                            break;
                        }
                    }
                    if (!match) continue;
                }
                if (count < MEDIA_BROWSE_MAX) {
                    s8_copy_z(s8_from_cstr(ename), names[count], sizeof(names[count]));
                    count++;
                }
            } else if (cst.is_file && valid_dir && detect_audio_format(ename) != MEDIA_FMT_UNKNOWN) {
                audio_n++;
            }
        }
        os_dir_close(d);
    }

    /* Insertion sort up to 64 folder names case-insensitively. */
    for (u32 i = 1; i < count; ++i) {
        char key[128];
        s8_copy_z(s8_from_cstr(names[i]), key, sizeof(key));
        u32 j = i;
        while (j > 0 && cstr_cmp_ci(names[j - 1], key) > 0) {
            s8_copy_z(s8_from_cstr(names[j - 1]), names[j], sizeof(names[j]));
            j--;
        }
        s8_copy_z(s8_from_cstr(key), names[j], sizeof(names[j]));
    }

    os_mutex_lock(g_media.mu);
    MediaView *v = g_media.view;
    s8_copy_z(s8_from_cstr(scan_dir), v->browse_dir, sizeof(v->browse_dir));
    v->browse_valid = valid_dir;
    v->browse_count = count;
    v->browse_audio_count = audio_n;
    for (u32 i = 0; i < count; ++i) {
        s8_copy_z(s8_from_cstr(names[i]), v->browse_entries[i], sizeof(v->browse_entries[i]));
    }
    v->browse_revision++;
    bump_view_rev();
    os_mutex_unlock(g_media.mu);
}

void media_verify_presence(void) {
    if (!g_media.initialized || !g_media.scanner || !g_media.view) return;
    if (__atomic_load_n(&g_media.view->scan_busy, __ATOMIC_ACQUIRE)) return;
    i32 expected = 0;
    if (!__atomic_compare_exchange_n(&g_media.verify_inflight, &expected, 1, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        return;
    }
    g_media.last_verify_ns = os_now_ns();
    MediaScanReq req;
    MemoryZero(&req, sizeof(req));
    req.mode = MEDIA_SCAN_VERIFY;
    os_worker_submit(g_media.scanner, &req);
}

void media_poll_presence(int minimized, int focus_gained) {
    if (!g_media.initialized || g_media.headless || minimized || !g_media.view) return;
    if (__atomic_load_n(&g_media.view->scan_busy, __ATOMIC_ACQUIRE)) return;
    if (__atomic_load_n(&g_media.verify_inflight, __ATOMIC_ACQUIRE)) return;
    u64 now = os_now_ns();
    u64 elapsed = (now >= g_media.last_verify_ns) ? (now - g_media.last_verify_ns) : 0ull;
    u64 interval = focus_gained ? 300000000ull : 2000000000ull; /* 0.3s on focus gain, 2.0s periodic */
    if (g_media.last_verify_ns == 0ull || elapsed >= interval) {
        media_verify_presence();
    }
}

void media_prune_missing(void) {
    if (!g_media.initialized || !g_media.view) return;
    os_mutex_lock(g_media.mu);
    b32 changed = 0;

    /* 1. Remove missing entries from Playlist (track_id < 0 or pointing to missing TrackItem). */
    u32 pl_w = 0;
    for (u32 i = 0; i < g_media.playlist_count; ++i) {
        i32 tid = g_media.playlist[i].track_id;
        b32 is_miss = (tid < 0 || (u32)tid >= g_media.track_count || g_media.tracks[tid].missing) ? 1 : 0;
        if (is_miss) {
            os_mem_free(g_media.playlist[i].relpath);
            if (g_media.playlist_playing_idx == (i32)i) g_media.playlist_playing_idx = -1;
            else if (g_media.playlist_playing_idx > (i32)i) g_media.playlist_playing_idx--;
            changed = 1;
        } else {
            if (pl_w != i) g_media.playlist[pl_w] = g_media.playlist[i];
            pl_w++;
        }
    }
    g_media.playlist_count = pl_w;

    /* 2. Remove missing pinned external paths from ext_paths. */
    u32 ext_w = 0;
    for (u32 i = 0; i < g_media.ext_count; ++i) {
        const char *ep = g_media.ext_paths[i];
        i32 tid = ep ? resolve_track_id_locked(ep, 0ULL, NULL) : -1;
        b32 is_miss = (tid >= 0 && (u32)tid < g_media.track_count && g_media.tracks[tid].missing) ? 1 : 0;
        if (!is_miss && ep) {
            OsStat st;
            if (!os_stat(ep, &st) || !st.exists || !st.is_file) is_miss = 1;
        }
        if (is_miss) {
            os_mem_free(g_media.ext_paths[i]);
            changed = 1;
        } else {
            if (ext_w != i) g_media.ext_paths[ext_w] = g_media.ext_paths[i];
            ext_w++;
        }
    }
    g_media.ext_count = ext_w;

    /* 3. Compact missing tracks out of g_media.tracks (remapping active_track_id). */
    u32 tr_w = 0;
    i32 next_active = -1;
    f64 total_sec = 0.0;
    for (u32 i = 0; i < g_media.track_count; ++i) {
        if (g_media.tracks[i].missing) {
            os_mem_free(g_media.tracks[i].name);
            os_mem_free(g_media.tracks[i].relpath);
            os_mem_free(g_media.tracks[i].wave);
            changed = 1;
        } else {
            if (g_media.active_track_id == (i32)i) next_active = (i32)tr_w;
            total_sec += (f64)g_media.tracks[i].duration_sec;
            if (tr_w != i) g_media.tracks[tr_w] = g_media.tracks[i];
            tr_w++;
        }
    }
    g_media.track_count = tr_w;
    g_media.active_track_id = next_active;
    g_media.library_total_sec = total_sec;

    if (changed) {
        __atomic_add_fetch(&g_media.scan_gen, 1u, __ATOMIC_ACQ_REL);
        rebuild_track_indices_locked();
        rebind_playlist_ids_locked();
        rebuild_filtered_sorted_locked();
        if (g_media.shuffle) {
            if (g_media.play_source == MEDIA_SOURCE_LIBRARY) {
                rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, active_library_filtered_idx_locked(), 1);
            } else if (g_media.play_source == MEDIA_SOURCE_PLAYLIST) {
                rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, g_media.playlist_playing_idx, 1);
            }
        }
        if (cstr_starts_with(g_media.view->error_text, "File not found:") ||
            cstr_starts_with(g_media.view->error_text, "No playable songs")) {
            g_media.view->error_text[0] = '\0';
        }
        mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
    } else if (g_media.view->error_text[0]) {
        g_media.view->error_text[0] = '\0';
        publish_view_locked();
    }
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
};

int media_init(int headless) {
    if (g_media.initialized) return 1;
    MemoryZero(&g_media, sizeof(g_media));
    g_media.shm_rw_fd = -1;
    g_media.shm_ro_fd = -1;
    g_media.headless = headless ? 1 : 0;
    g_media.volume = 0.65f;
    g_media.font_px = 14.0f;
    g_media.muted = 0;
    g_media.stopping = 0;
    g_media.sort_col = MEDIA_SORT_CREATED;
    g_media.sort_desc = 1;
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
    g_media_api.view = g_media.view;

    g_media.mu = os_mutex_create();
    g_media.cv = os_cond_create();
    g_media.scanner = os_worker_create("MediaScan", sizeof(MediaScanReq), media_scan_job, NULL);
    g_media.analyzer = os_worker_create("MediaAnalyze", sizeof(MediaAnalyzeReq), media_analyze_job, NULL);
    g_media.play_thread = os_thread_spawn(media_playback_thread, NULL);
    g_media.initialized = 1;
    g_media.state_loaded = 0;
    return 1;
}

void media_shutdown(void) {
    if (!g_media.initialized) return;
    __atomic_store_n(&g_media.stopping, 1, __ATOMIC_RELEASE);
    if (g_media.scanner) {
        os_worker_destroy(g_media.scanner);
        g_media.scanner = NULL;
    }
    if (g_media.analyzer) {
        os_worker_destroy(g_media.analyzer);
        g_media.analyzer = NULL;
    }
    os_mutex_lock(g_media.mu);
    g_media.stopping = 1;
    os_cond_broadcast(g_media.cv);
    os_mutex_unlock(g_media.mu);
    if (g_media.play_thread) {
        os_thread_join(g_media.play_thread);
        g_media.play_thread = NULL;
    }
    for (i32 i = 0; i < g_media.undo_count; ++i) free_undo_snap(&g_media.undo_snaps[i]);
    g_media.undo_count = 0;
    free_track_indices_locked();
    free_ext_paths_locked();
    free_track_array(g_media.tracks, g_media.track_count);
    g_media.tracks = NULL;
    g_media.track_count = g_media.track_cap = 0;
    os_mem_free(g_media.filtered);
    g_media.filtered = NULL;
    g_media.filtered_count = g_media.filtered_cap = 0;
    free_playlist_entries(g_media.playlist, g_media.playlist_count);
    g_media.playlist = NULL;
    g_media.playlist_count = g_media.playlist_cap = 0;
    free_crop_entries(g_media.crops, g_media.crop_count);
    g_media.crops = NULL;
    g_media.crop_count = g_media.crop_cap = 0;
    free_ext_paths_locked();
    os_mem_free(g_media.shuffle_order);
    g_media.shuffle_order = NULL;
    g_media.shuffle_len = 0;

    if (g_media.cv) {
        os_cond_destroy(g_media.cv);
        g_media.cv = NULL;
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
    if (!g_media.initialized || !g_media.view) return 0;
    const MediaView *v = g_media.view;
    u64 sig = FNV1A_64_OFFSET;
    u32 flags = (v->has_track ? 1u : 0u)
              | (v->playing ? 2u : 0u)
              | (v->paused ? 4u : 0u)
              | (v->playlist_count > 0u ? 8u : 0u)
              | (v->filtered_tracks > 0u ? 16u : 0u);
    u64 th = v->track_hash;
    sig = fnv1a_bytes(sig, &flags, sizeof(flags));
    sig = fnv1a_bytes(sig, &th, sizeof(th));
    if (sig != g_media.last_min_sig) {
        g_media.last_min_sig = sig;
        return 1;
    }
    return 0;
}
