#include "media_internal.h"

enum {
    MEDIA_MAX_SCAN_DIRS = 32768u,
    MEDIA_MAX_DIR_ENTRIES = 65536u,
};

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
    u8  ok;
    u8  missing;
    MediaCodecTags tags;
} MediaProbeDone;

static void media_rescan_internal(b32 force_reprobe);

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
        for (u32 probe = 0u; probe <= mask; ++probe) {
            u32 idx = (slot + probe) & mask;
            if (ht[idx] < 0) {
                ht[idx] = (i32)i;
                break;
            }
        }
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
        for (u32 probe = 0u; probe <= mask; ++probe) {
            u32 pos = (slot + probe) & mask;
            if (vs->ht[pos] < 0) {
                vs->ht[pos] = (i32)idx;
                break;
            }
        }
    }
    return 1;
}

static b32 media_scan_cancelled(u32 my_gen) {
    return (__atomic_load_n(&g_media.scan_gen, __ATOMIC_ACQUIRE) != my_gen) ||
           (__atomic_load_n(&g_media.stopping, __ATOMIC_ACQUIRE) != 0);
}

static void media_scan_clear_busy_if_latest_locked(u32 my_gen) {
    if (!g_media.view) return;
    u32 qgen = __atomic_load_n(&g_media.queued_scan_gen, __ATOMIC_ACQUIRE);
    if ((i32)(qgen - my_gen) <= 0 && !__atomic_load_n(&g_media.stopping, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&g_media.view->scan_busy, 0u, __ATOMIC_RELEASE);
        media_bump_view_rev();
    }
}

static void media_scan_clear_busy_if_latest(u32 my_gen) {
    if (!g_media.view || !g_media.mu) return;
    os_mutex_lock(g_media.mu);
    media_scan_clear_busy_if_latest_locked(my_gen);
    os_mutex_unlock(g_media.mu);
}

static void media_serialize_meta_cache_locked(const char *root, OutBuf *out) {
    if (!root || !root[0] || !out || g_media.track_count == 0u) return;
    out_init(out, (usize)g_media.track_count * 160u + 256u);
    out_fmt(out, "# FastC MediaMeta v2\t");
    media_out_escaped_cstr(out, root);
    out_fmt(out, "\n# fc-meta-v2\n");
    for (u32 i = 0; i < g_media.track_count; ++i) {
        const TrackItem *t = &g_media.tracks[i];
        if (!t->meta_ready || !t->relpath) continue;
        f32 safe_dur = (media_f32_finite(t->duration_sec) && t->duration_sec >= 0.0f &&
                        t->duration_sec <= 86400.0f * 30.0f) ? t->duration_sec : 0.0f;
        out_fmt(out, "%llu\t%lld\t%.3f\t%u\t%016llx\t%u\t",
                t->file_size, t->modified_sec, (f64)safe_dur,
                t->sample_rate, t->content_hash, (u32)t->year);
        media_out_escaped_cstr(out, t->artist ? t->artist : "");
        out_char(out, '\t');
        media_out_escaped_cstr(out, t->album ? t->album : "");
        out_char(out, '\t');
        media_out_escaped_cstr(out, t->title ? t->title : "");
        out_char(out, '\t');
        media_out_escaped_cstr(out, t->genre ? t->genre : "");
        out_char(out, '\t');
        media_out_escaped_cstr(out, t->extra_tags ? t->extra_tags : "");
        out_char(out, '\t');
        media_out_escaped_cstr(out, t->relpath);
        out_char(out, '\n');
    }
}

/* ---- Background Two-Phase Iterative Directory Scanner (zero fixed limits, zero recursion) ----
 * Phase 1 (~2-10ms for 500+ files): Walk directory with inline stat + O(1) persistent metadata
 *   cache match, then IMMEDIATELY publish all tracks to the UI so the user sees & can scroll,
 *   filter, and play tracks instantly.
 * Phase 2 (cache misses only): Single-open O(1) header probe + FNV-1a hash prioritized by the
 *   visible viewport, batch-committed every 32 files / 60ms, then atomically persisted to meta.tsv. */
static u64 media_compute_subdirs_sig(const char *root, char *const *rels, u32 count) {
    if (!root || !root[0] || !rels || count == 0u) return 0ULL;
    enum { SUBDIRS_SIG_CAP = 512 };
    u64 seen[SUBDIRS_SIG_CAP];
    u32 seen_n = 0u;
    u64 sig = FNV1A_64_OFFSET;
    for (u32 i = 0; i < count && seen_n < SUBDIRS_SIG_CAP; ++i) {
        const char *rp = rels[i];
        if (!rp || !rp[0] || media_path_is_abs(rp)) continue;
        const char *sl1 = cstr_find_last_char(rp, '/');
        const char *sl2 = cstr_find_last_char(rp, '\\');
        const char *sl = (sl1 && sl2) ? (sl1 > sl2 ? sl1 : sl2) : (sl1 ? sl1 : sl2);
        if (!sl || sl == rp) continue;
        usize dlen = (usize)(sl - rp);
        u64 dh = fnv1a_bytes(FNV1A_64_OFFSET, rp, dlen);
        b32 dup = 0;
        for (u32 j = 0; j < seen_n; ++j) {
            if (seen[j] == dh) {
                dup = 1;
                break;
            }
        }
        if (dup) continue;
        seen[seen_n++] = dh;
        char sub[OS_PATH_MAX];
        if (dlen >= sizeof(sub)) continue;
        MemoryCopy(sub, rp, dlen);
        sub[dlen] = '\0';
        char full[OS_PATH_MAX];
        if (!media_format_full_path(root, sub, full, sizeof(full))) continue;
        OsStat st;
        if (os_stat(full, &st) && st.exists && st.is_dir) {
            u64 pair[3] = { dh, (u64)st.mtime_sec, (u64)st.mtime_nsec };
            sig = fnv1a_bytes(sig, pair, sizeof(pair));
        } else {
            sig = fnv1a_bytes(sig, &dh, sizeof(dh));
        }
    }
    return sig;
}

static void media_run_verify_job(void) {
    if (!g_media.initialized || !g_media.view) {
        __atomic_store_n(&g_media.verify_inflight, 0, __ATOMIC_RELEASE);
        return;
    }
    u32 start_gen = __atomic_load_n(&g_media.scan_gen, __ATOMIC_ACQUIRE);
    u32 start_layout_gen = 0u;

    char root[MEDIA_PATH_MAX] = "";
    char app_name[64] = "";
    b32 prev_dir_missing = 0;
    i64 prev_dir_mtime = 0;
    i64 prev_dir_mtime_nsec = 0;
    u64 prev_subdirs_sig = 0ULL;
    b32 had_pl_missing = 0;
    u32 snap_count = 0;
    char **snap_paths = NULL;
    char **snap_rels = NULL;
    u8 *snap_missing = NULL;
    u8 *snap_fmt = NULL;
    f32 *snap_dur = NULL;
    u64 *snap_size = NULL;
    i64 *snap_mtime = NULL;
    i64 *snap_mtime_nsec = NULL;
    char **missing_pl_abs = NULL;
    u32 missing_pl_abs_count = 0;
    u32 missing_pl_abs_cap = 0;

    os_mutex_lock(g_media.mu);
    if (__atomic_load_n(&g_media.view->scan_busy, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&g_media.stopping, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&g_media.scan_gen, __ATOMIC_ACQUIRE) != start_gen) {
        os_mutex_unlock(g_media.mu);
        __atomic_store_n(&g_media.verify_inflight, 0, __ATOMIC_RELEASE);
        return;
    }
    start_layout_gen = g_media.tracks_layout_gen;
    s8_copy_z(s8_from_cstr(g_media.view->music_dir), root, sizeof(root));
    s8_copy_z(s8_from_cstr(g_media.app_name), app_name, sizeof(app_name));
    prev_dir_missing = g_media.music_dir_missing;
    prev_dir_mtime = g_media.music_dir_mtime;
    prev_dir_mtime_nsec = g_media.music_dir_mtime_nsec;
    prev_subdirs_sig = g_media.subdirs_mtime_sig;
    for (u32 i = 0; i < g_media.playlist_count; ++i) {
        if (g_media.playlist[i].track_id < 0) {
            had_pl_missing = 1;
            const char *pr = g_media.playlist[i].relpath;
            if (pr && media_path_is_abs(pr)) {
                if (missing_pl_abs_count == missing_pl_abs_cap) {
                    u32 ncap = missing_pl_abs_cap ? missing_pl_abs_cap * 2u : 16u;
                    char **grown = (char **)os_mem_realloc(missing_pl_abs, (usize)ncap * sizeof(char *));
                    if (grown) {
                        missing_pl_abs = grown;
                        missing_pl_abs_cap = ncap;
                    }
                }
                if (missing_pl_abs_count < missing_pl_abs_cap) {
                    char *dup = os_strdup(pr);
                    if (dup) missing_pl_abs[missing_pl_abs_count++] = dup;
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
        snap_size = (u64 *)os_mem_alloc((usize)snap_count * sizeof(u64));
        snap_mtime = (i64 *)os_mem_alloc((usize)snap_count * sizeof(i64));
        snap_mtime_nsec = (i64 *)os_mem_alloc((usize)snap_count * sizeof(i64));
        if (snap_paths && snap_rels && snap_missing && snap_fmt && snap_dur &&
            snap_size && snap_mtime && snap_mtime_nsec) {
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
                snap_size[i] = t->file_size;
                snap_mtime[i] = t->modified_sec;
                snap_mtime_nsec[i] = t->modified_nsec;
            }
        } else {
            os_mem_free(snap_paths);
            os_mem_free(snap_rels);
            os_mem_free(snap_missing);
            os_mem_free(snap_fmt);
            os_mem_free(snap_dur);
            os_mem_free(snap_size);
            os_mem_free(snap_mtime);
            os_mem_free(snap_mtime_nsec);
            snap_paths = NULL;
            snap_rels = NULL;
            snap_missing = NULL;
            snap_fmt = NULL;
            snap_dur = NULL;
            snap_size = NULL;
            snap_mtime = NULL;
            snap_mtime_nsec = NULL;
            snap_count = 0;
        }
    }
    os_mutex_unlock(g_media.mu);

    b32 now_dir_missing = 0;
    i64 now_dir_mtime = prev_dir_mtime;
    i64 now_dir_mtime_nsec = prev_dir_mtime_nsec;
    u64 now_subdirs_sig = prev_subdirs_sig;
    if (root[0]) {
        OsStat dst;
        if (!os_stat(root, &dst) || !dst.exists || !dst.is_dir) {
            now_dir_missing = 1;
        } else {
            now_dir_mtime = dst.mtime_sec;
            now_dir_mtime_nsec = dst.mtime_nsec;
            now_subdirs_sig = media_compute_subdirs_sig(root, snap_rels, snap_count);
        }
    }
    b32 dir_ts_changed = (now_dir_mtime != prev_dir_mtime ||
                          now_dir_mtime_nsec != prev_dir_mtime_nsec ||
                          now_subdirs_sig != prev_subdirs_sig) ? 1 : 0;

    u8 *new_missing = snap_count ? (u8 *)os_mem_alloc((usize)snap_count) : NULL;
    u8 *reprobed_flag = NULL;
    f32 *reprobed_dur = NULL;
    u32 *reprobed_rate = NULL;
    u64 *reprobed_hash = NULL;
    u64 *reprobed_size = NULL;
    i64 *reprobed_mtime = NULL;
    i64 *reprobed_mtime_nsec = NULL;
    u64 *reprobed_dev = NULL;
    u64 *reprobed_ino = NULL;
    MediaCodecTags *reprobed_tags = NULL;
    u32 changed = (now_dir_missing != prev_dir_missing) ? 1u : 0u;
    b32 any_missing_now = had_pl_missing;
    u8 *scratch = NULL;

    for (u32 i = 0; i < snap_count && new_missing; ++i) {
        if (__atomic_load_n(&g_media.scan_gen, __ATOMIC_ACQUIRE) != start_gen ||
            __atomic_load_n(&g_media.stopping, __ATOMIC_ACQUIRE)) {
            changed = 0;
            any_missing_now = 0;
            break;
        }
        OsStat fst;
        u8 is_miss = (!snap_paths[i] || !os_stat(snap_paths[i], &fst) || !fst.exists || !fst.is_file) ? 1u : 0u;
        new_missing[i] = is_miss;
        if (is_miss) any_missing_now = 1;
        b32 file_modified = (!is_miss && !snap_missing[i] &&
                             (fst.size != snap_size[i] ||
                              fst.mtime_sec != snap_mtime[i] ||
                              fst.mtime_nsec != snap_mtime_nsec[i])) ? 1 : 0;
        b32 returned_live = (!is_miss && snap_missing[i]) ? 1 : 0;
        if (is_miss != snap_missing[i] || file_modified) {
            changed++;
            if ((file_modified || returned_live) && snap_paths[i]) {
                if (!scratch) scratch = (u8 *)os_mem_alloc(65536u);
                if (!reprobed_flag) {
                    reprobed_flag = (u8 *)os_mem_calloc(snap_count, sizeof(u8));
                    reprobed_dur = (f32 *)os_mem_calloc(snap_count, sizeof(f32));
                    reprobed_rate = (u32 *)os_mem_calloc(snap_count, sizeof(u32));
                    reprobed_hash = (u64 *)os_mem_calloc(snap_count, sizeof(u64));
                    reprobed_size = (u64 *)os_mem_calloc(snap_count, sizeof(u64));
                    reprobed_mtime = (i64 *)os_mem_calloc(snap_count, sizeof(i64));
                    reprobed_mtime_nsec = (i64 *)os_mem_calloc(snap_count, sizeof(i64));
                    reprobed_dev = (u64 *)os_mem_calloc(snap_count, sizeof(u64));
                    reprobed_ino = (u64 *)os_mem_calloc(snap_count, sizeof(u64));
                    reprobed_tags = (MediaCodecTags *)os_mem_calloc(snap_count, sizeof(MediaCodecTags));
                }
                if (reprobed_flag && reprobed_dur && reprobed_rate && reprobed_hash &&
                    reprobed_size && reprobed_mtime && reprobed_mtime_nsec &&
                    reprobed_dev && reprobed_ino && reprobed_tags) {
                    f32 d = 0.0f;
                    u32 sr = 48000u;
                    u64 h = 0ULL;
                    b32 probed_ok = 0;
                    if (scratch) {
                        probed_ok = media_codec_probe_fast(snap_paths[i], snap_fmt[i], fst.size, scratch, &d, &sr, &h, &reprobed_tags[i]);
                    } else {
                        probed_ok = media_codec_probe(snap_paths[i], snap_fmt[i], &d, &sr);
                        if (probed_ok) h = media_hash_audio_file_fast(snap_paths[i], fst.size);
                    }
                    if (!probed_ok) {
                        OsStat recheck;
                        if (!os_stat(snap_paths[i], &recheck) || !recheck.exists || !recheck.is_file) {
                            new_missing[i] = 1u;
                            any_missing_now = 1;
                        }
                    } else {
                        if (!media_f32_finite(d) || d < 0.0f || d > 86400.0f * 30.0f) d = 0.0f;
                        reprobed_flag[i] = 1u;
                        reprobed_dur[i] = d;
                        reprobed_rate[i] = sr;
                        reprobed_hash[i] = h;
                        reprobed_size[i] = fst.size;
                        reprobed_mtime[i] = fst.mtime_sec;
                        reprobed_mtime_nsec[i] = fst.mtime_nsec;
                        reprobed_dev[i] = fst.dev;
                        reprobed_ino[i] = fst.ino;
                    }
                }
            }
        }
    }

    /* Discover files newly moved into music_dir (or returned to a known external path) whenever
     * any track/playlist item is missing OR music_dir / any tracked subfolder timestamp changed. */
    typedef struct {
        char *rel_or_abs;
        char *name;
        b32   is_ext;
        u8    fmt;
        u64   size;
        i64   ctime_sec;
        i64   mtime_sec;
        i64   mtime_nsec;
        u64   dev;
        u64   ino;
        f32   dur;
        u32   rate;
        u64   hash;
        MediaCodecTags tags;
    } DiscoveredFile;

    typedef struct {
        u32   track_idx;
        char *new_rel;
        char *new_name;
    } CaseRenameItem;

    DiscoveredFile *disc = NULL;
    u32 disc_count = 0;
    u32 disc_cap = 0;
    CaseRenameItem *case_renames = NULL;
    u32 case_rename_count = 0;
    u32 case_rename_cap = 0;

    b32 should_walk_root = (root[0] && !now_dir_missing &&
                            (any_missing_now || dir_ts_changed)) ? 1 : 0;
    if (should_walk_root && __atomic_load_n(&g_media.scan_gen, __ATOMIC_ACQUIRE) == start_gen &&
        !__atomic_load_n(&g_media.stopping, __ATOMIC_ACQUIRE)) {
        /* Build fast lookup of currently-present relative paths so we only probe genuinely untracked files. */
        u32 known_cap = 64u;
        u32 want_cap = (snap_count < 0x1FFFFFFFu) ? ((snap_count + 1u) * 2u) : 0x40000000u;
        while (known_cap < want_cap && known_cap < 0x40000000u) known_cap *= 2u;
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
                for (u32 probe = 0u; probe <= kmask; ++probe) {
                    u32 pos = (slot + probe) & kmask;
                    if (kht[pos] < 0) {
                        kht[pos] = (i32)i;
                        break;
                    }
                }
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
            u32 dirs_visited = 0u;
            while (dir_stack && sp > 0u && dirs_visited < MEDIA_MAX_SCAN_DIRS &&
                   __atomic_load_n(&g_media.scan_gen, __ATOMIC_ACQUIRE) == start_gen &&
                   !__atomic_load_n(&g_media.stopping, __ATOMIC_ACQUIRE)) {
                dirs_visited++;
                MediaDirStackItem cur = dir_stack[--sp];
                char *rel_dir = cur.path;
                char full_dir[OS_PATH_MAX];
                if (rel_dir && rel_dir[0]) {
                    if (!media_format_full_path(root, rel_dir, full_dir, sizeof(full_dir))) {
                        os_mem_free(rel_dir);
                        continue;
                    }
                } else {
                    s8_copy_z(s8_from_cstr(root), full_dir, sizeof(full_dir));
                }
                OsDir *d = os_dir_open(full_dir);
                if (d) {
                    char ename[512];
                    OsStat st;
                    u32 dir_entries = 0u;
                    while (dir_entries < MEDIA_MAX_DIR_ENTRIES && os_dir_next_stat(d, ename, sizeof(ename), &st)) {
                        dir_entries++;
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
                        u8 fmt = media_detect_audio_format(ename);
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
                        for (u32 probe = 0u; probe <= kmask; ++probe) {
                            i32 idx = kht[(slot + probe) & kmask];
                            if (idx < 0) break;
                            if (khash[idx] == rh && snap_rels[idx] && media_path_eq(snap_rels[idx], child_rel)) {
                                known = 1;
                                /* Detect case-only renames on case-insensitive filesystems (Windows NTFS). */
                                if (!cstr_eq(snap_rels[idx], child_rel)) {
                                    if (case_rename_count == case_rename_cap) {
                                        u32 ncap = case_rename_cap ? case_rename_cap * 2u : 8u;
                                        CaseRenameItem *grown = (CaseRenameItem *)os_mem_realloc(
                                            case_renames, (usize)ncap * sizeof(*grown));
                                        if (grown) {
                                            case_renames = grown;
                                            case_rename_cap = ncap;
                                        }
                                    }
                                    if (case_rename_count < case_rename_cap) {
                                        case_renames[case_rename_count].track_idx = (u32)idx;
                                        case_renames[case_rename_count].new_rel = os_strdup(child_rel);
                                        case_renames[case_rename_count].new_name = os_strdup(ename);
                                        case_rename_count++;
                                    }
                                }
                                break;
                            }
                        }
                        if (known) continue;

                        char child_full[OS_PATH_MAX];
                        if (!media_format_full_path(root, child_rel, child_full, sizeof(child_full))) continue;
                        if (!scratch) scratch = (u8 *)os_mem_alloc(65536u);
                        f32 dur = 0.0f;
                        u32 rate = 48000u;
                        u64 hash = 0ULL;
                        MediaCodecTags tags;
                        MemoryZero(&tags, sizeof(tags));
                        b32 probed_ok = 0;
                        if (scratch) {
                            probed_ok = media_codec_probe_fast(child_full, fmt, st.size, scratch, &dur, &rate, &hash, &tags);
                        } else {
                            probed_ok = media_codec_probe(child_full, fmt, &dur, &rate);
                            if (probed_ok) hash = media_hash_audio_file_fast(child_full, st.size);
                        }
                        if (!probed_ok) {
                            OsStat recheck;
                            if (!os_stat(child_full, &recheck) || !recheck.exists || !recheck.is_file) continue;
                        }
                        if (!media_f32_finite(dur) || dur < 0.0f || dur > 86400.0f * 30.0f) dur = 0.0f;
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
                        df->mtime_nsec = st.mtime_nsec;
                        df->dev = st.dev;
                        df->ino = st.ino;
                        df->dur = dur;
                        df->rate = rate;
                        df->hash = hash;
                        df->tags = tags;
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
        u8 fmt = media_detect_audio_format(ap);
        if (fmt == MEDIA_FMT_UNKNOWN) continue;
        if (!scratch) scratch = (u8 *)os_mem_alloc(65536u);
        f32 dur = 0.0f;
        u32 rate = 48000u;
        u64 hash = 0ULL;
        MediaCodecTags tags;
        MemoryZero(&tags, sizeof(tags));
        b32 probed_ok = 0;
        if (scratch) {
            probed_ok = media_codec_probe_fast(ap, fmt, fst.size, scratch, &dur, &rate, &hash, &tags);
        } else {
            probed_ok = media_codec_probe(ap, fmt, &dur, &rate);
            if (probed_ok) hash = media_hash_audio_file_fast(ap, fst.size);
        }
        if (!probed_ok) {
            OsStat recheck;
            if (!os_stat(ap, &recheck) || !recheck.exists || !recheck.is_file) continue;
        }
        if (!media_f32_finite(dur) || dur < 0.0f || dur > 86400.0f * 30.0f) dur = 0.0f;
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
        df->mtime_nsec = fst.mtime_nsec;
        df->dev = fst.dev;
        df->ino = fst.ino;
        df->dur = dur;
        df->rate = rate;
        df->hash = hash;
        df->tags = tags;
    }

    os_mem_free(scratch);

    OutBuf verify_cache_out;
    out_init(&verify_cache_out, 0);

    b32 aborted = (__atomic_load_n(&g_media.scan_gen, __ATOMIC_ACQUIRE) != start_gen ||
                   __atomic_load_n(&g_media.stopping, __ATOMIC_ACQUIRE)) ? 1 : 0;
    if (!aborted && (changed > 0u || disc_count > 0u || case_rename_count > 0u || dir_ts_changed)) {
        os_mutex_lock(g_media.mu);
        if (!__atomic_load_n(&g_media.stopping, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&g_media.scan_gen, __ATOMIC_ACQUIRE) == start_gen &&
            g_media.tracks_layout_gen == start_layout_gen &&
            g_media.track_count == snap_count) {
            g_media.music_dir_mtime = now_dir_mtime;
            g_media.music_dir_mtime_nsec = now_dir_mtime_nsec;
            g_media.subdirs_mtime_sig = now_subdirs_sig;
            b32 any_applied = 0;
            b32 structural = 0;
            b32 healed_paths = 0;
            b32 meta_cache_dirty = 0;
            if (new_missing) {
                for (u32 i = 0; i < snap_count; ++i) {
                    TrackItem *t = &g_media.tracks[i];
                    if (t->missing != new_missing[i]) {
                        t->missing = new_missing[i];
                        any_applied = 1;
                    }
                    if (!new_missing[i] && reprobed_flag && reprobed_flag[i]) {
                        u64 old_hash = t->content_hash;
                        f32 old_dur = t->duration_sec;
                        f32 new_dur = (reprobed_dur[i] > 0.0f) ? reprobed_dur[i] : old_dur;
                        if (new_dur != old_dur) {
                            f32 dd = new_dur - old_dur;
                            g_media.library_total_sec += (f64)dd;
                            if (g_media.library_total_sec < 0.0) g_media.library_total_sec = 0.0;
                            t->duration_sec = new_dur;
                            if (dd < -0.1f || dd > 0.1f) t->auto_analyzed = 0u;
                            if (g_media.active_track_id == (i32)i && g_media.view && g_media.view->has_track) {
                                g_media.view->duration_sec = new_dur;
                            }
                        }
                        if (reprobed_rate[i] > 0u) t->sample_rate = reprobed_rate[i];
                        if (reprobed_hash[i] != 0ULL) t->content_hash = reprobed_hash[i];
                        t->file_size = reprobed_size[i];
                        t->modified_sec = reprobed_mtime[i];
                        t->modified_nsec = reprobed_mtime_nsec[i];
                        if (reprobed_dev && reprobed_ino && (reprobed_dev[i] != 0ULL || reprobed_ino[i] != 0ULL)) {
                            t->dev = reprobed_dev[i];
                            t->ino = reprobed_ino[i];
                        }
                        if (reprobed_tags) media_apply_track_tags(t, &reprobed_tags[i]);
                        t->meta_ready = 1u;
                        if (reprobed_hash[i] != 0ULL && reprobed_hash[i] != old_hash) {
                            media_rewrite_track_identity_locked(t->relpath, t->relpath,
                                                                old_hash, reprobed_hash[i],
                                                                (i32)i, t->is_external);
                            healed_paths = 1;
                        }
                        any_applied = 1;
                        structural = 1;
                        meta_cache_dirty = 1;
                    }
                }
            }
            for (u32 c = 0; c < case_rename_count; ++c) {
                u32 idx = case_renames[c].track_idx;
                if (idx >= g_media.track_count || !case_renames[c].new_rel || !case_renames[c].new_rel[0]) continue;
                TrackItem *t = &g_media.tracks[idx];
                char old_rel[MEDIA_PATH_MAX];
                s8_copy_z(s8_from_cstr(t->relpath ? t->relpath : ""), old_rel, sizeof(old_rel));
                char *dup_rel = os_strdup(case_renames[c].new_rel);
                char *dup_name = os_strdup(case_renames[c].new_name ? case_renames[c].new_name
                                                                    : media_basename(case_renames[c].new_rel));
                if (dup_rel) {
                    os_mem_free(t->relpath);
                    t->relpath = dup_rel;
                    t->relpath_hash = media_path_hash(dup_rel);
                }
                if (dup_name) {
                    os_mem_free(t->name);
                    t->name = dup_name;
                }
                media_rewrite_track_identity_locked(old_rel, t->relpath, t->content_hash, t->content_hash,
                                                    (i32)idx, t->is_external);
                any_applied = 1;
                structural = 1;
                healed_paths = 1;
                meta_cache_dirty = 1;
            }
            for (u32 d = 0; d < disc_count; ++d) {
                const DiscoveredFile *df = &disc[d];
                if (!df->rel_or_abs || !df->rel_or_abs[0]) continue;
                i32 existing = media_resolve_track_id_locked(df->rel_or_abs, 0ULL, NULL);
                if (existing >= 0 && (u32)existing < g_media.track_count) {
                    if (g_media.tracks[existing].missing) {
                        g_media.tracks[existing].missing = 0u;
                        any_applied = 1;
                    }
                    continue;
                }
                i32 healed_tid = media_heal_moved_track_locked(
                    df->rel_or_abs, df->is_ext, df->name,
                    df->size, df->ctime_sec, df->mtime_sec, df->mtime_nsec,
                    df->dev, df->ino,
                    df->dur, df->rate, df->hash, df->fmt, &df->tags);
                if (healed_tid >= 0) {
                    any_applied = 1;
                    structural = 1;
                    healed_paths = 1;
                    meta_cache_dirty = 1;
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
                    t->modified_nsec = df->mtime_nsec;
                    t->dev = df->dev;
                    t->ino = df->ino;
                    t->file_size = df->size;
                    t->content_hash = df->hash;
                    t->crop_idx = -1;
                    t->format = df->fmt;
                    media_apply_track_tags(t, &df->tags);
                    t->meta_ready = 1u;
                    t->is_external = df->is_ext ? 1u : 0u;
                    if (df->is_ext) media_push_ext_path_locked(df->rel_or_abs);
                    g_media.library_total_sec += (f64)df->dur;
                    g_media.tracks_layout_gen++;
                    any_applied = 1;
                    structural = 1;
                }
            }
            if (media_dedupe_missing_external_against_live_locked()) {
                g_media.tracks_layout_gen++;
                any_applied = 1;
                structural = 1;
                healed_paths = 1;
            }
            if (structural) {
                media_rebuild_track_indices_locked();
                if (media_rebind_playlist_ids_locked()) healed_paths = 1;
                media_rebuild_custom_tag_keys_locked();
                media_rebuild_filtered_sorted_locked();
                if (g_media.shuffle && g_media.play_source == MEDIA_SOURCE_LIBRARY) {
                    media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, media_active_library_filtered_idx_locked(), 1);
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
                if (healed_paths) media_persist_state_locked();
                media_publish_view_locked();
                if (g_media.view->missing_tracks == 0u && g_media.view->playlist_missing == 0u &&
                    (cstr_starts_with(g_media.view->error_text, "File not found:") ||
                     cstr_starts_with(g_media.view->error_text, "No playable songs"))) {
                    g_media.view->error_text[0] = '\0';
                    media_bump_view_rev();
                }
                if (meta_cache_dirty || disc_count > 0u) {
                    media_serialize_meta_cache_locked(root, &verify_cache_out);
                }
            }
        }
        os_mutex_unlock(g_media.mu);
    }

    /* Check SoundFont presence, size changes & heal relocated SoundFonts if anything changed. */
    if (!aborted &&
        __atomic_load_n(&g_media.scan_gen, __ATOMIC_ACQUIRE) == start_gen &&
        !__atomic_load_n(&g_media.stopping, __ATOMIC_ACQUIRE)) {
        b32 root_dir_changed = (dir_ts_changed || now_dir_missing != prev_dir_missing) ? 1 : 0;
        os_mutex_lock(g_media.mu);
        if (!__atomic_load_n(&g_media.stopping, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&g_media.scan_gen, __ATOMIC_ACQUIRE) == start_gen) {
            b32 sf_dirty = root_dir_changed;
            if (!sf_dirty) {
                for (u32 i = 0; i < g_media.sf_catalog_count; ++i) {
                    OsStat sst;
                    b32 live = (os_stat(g_media.sf_catalog[i].path, &sst) && sst.exists && sst.is_file) ? 1 : 0;
                    if ((live ? 0u : 1u) != g_media.sf_catalog[i].missing ||
                        (live && sst.size != g_media.sf_catalog[i].file_size)) {
                        sf_dirty = 1;
                        break;
                    }
                }
            }
            if (sf_dirty) {
                b32 sf_healed = 0;
                media_sf_discover_and_heal_locked(&sf_healed);
                if (sf_healed) media_persist_state_locked();
                media_hot_reload_active_midi_locked();
                media_publish_view_locked();
            }
        }
        os_mutex_unlock(g_media.mu);
    }

    if (!aborted && !__atomic_load_n(&g_media.stopping, __ATOMIC_ACQUIRE) &&
        !verify_cache_out.oom && verify_cache_out.data && verify_cache_out.len > 0) {
        media_meta_cache_save_text(app_name, verify_cache_out.data, verify_cache_out.len);
    }
    out_free(&verify_cache_out);

    if (case_renames) {
        for (u32 i = 0; i < case_rename_count; ++i) {
            os_mem_free(case_renames[i].new_rel);
            os_mem_free(case_renames[i].new_name);
        }
        os_mem_free(case_renames);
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
    os_mem_free(snap_size);
    os_mem_free(snap_mtime);
    os_mem_free(snap_mtime_nsec);
    os_mem_free(new_missing);
    os_mem_free(reprobed_flag);
    os_mem_free(reprobed_dur);
    os_mem_free(reprobed_rate);
    os_mem_free(reprobed_hash);
    os_mem_free(reprobed_size);
    os_mem_free(reprobed_mtime);
    os_mem_free(reprobed_mtime_nsec);
    os_mem_free(reprobed_dev);
    os_mem_free(reprobed_ino);
    os_mem_free(reprobed_tags);
    __atomic_store_n(&g_media.verify_inflight, 0, __ATOMIC_RELEASE);
}

static void media_try_restore_playback_locked(b32 final_pass) {
    if (!g_media.restore_play_pending || !g_media.view) return;
    if (g_media.view->has_track || g_media.active_track_id >= 0) {
        g_media.restore_play_pending = 0;
        return;
    }

    u32 want_src = g_media.restore_play_source;
    i32 want_pl_idx = g_media.restore_play_pl_idx;
    u64 want_hash = g_media.restore_play_hash;
    const char *want_rel = g_media.restore_play_relpath;

    i32 tid = -1;
    u32 use_src = MEDIA_SOURCE_LIBRARY;
    i32 use_pl_idx = -1;

    if (want_src == MEDIA_SOURCE_PLAYLIST && g_media.playlist_count > 0u) {
        if (want_pl_idx >= 0 && (u32)want_pl_idx < g_media.playlist_count) {
            const PlaylistEntry *pe = &g_media.playlist[want_pl_idx];
            if (pe->track_id >= 0 && (u32)pe->track_id < g_media.track_count &&
                !g_media.tracks[pe->track_id].missing &&
                ((want_rel[0] && pe->relpath && media_path_eq(pe->relpath, want_rel)) ||
                 (want_hash != 0ULL && (pe->content_hash == want_hash ||
                                        g_media.tracks[pe->track_id].content_hash == want_hash)))) {
                tid = pe->track_id;
                use_src = MEDIA_SOURCE_PLAYLIST;
                use_pl_idx = want_pl_idx;
            }
        }
        if (tid < 0) {
            for (u32 i = 0; i < g_media.playlist_count; ++i) {
                const PlaylistEntry *pe = &g_media.playlist[i];
                if (pe->track_id >= 0 && (u32)pe->track_id < g_media.track_count &&
                    !g_media.tracks[pe->track_id].missing &&
                    ((want_rel[0] && pe->relpath && media_path_eq(pe->relpath, want_rel)) ||
                     (want_hash != 0ULL && (pe->content_hash == want_hash ||
                                            g_media.tracks[pe->track_id].content_hash == want_hash)))) {
                    tid = pe->track_id;
                    use_src = MEDIA_SOURCE_PLAYLIST;
                    use_pl_idx = (i32)i;
                    break;
                }
            }
        }
    }

    if (tid < 0) {
        i32 resolved = media_resolve_track_id_locked(want_rel, want_hash, NULL);
        if (resolved >= 0 && (u32)resolved < g_media.track_count && !g_media.tracks[resolved].missing) {
            tid = resolved;
            use_src = MEDIA_SOURCE_LIBRARY;
            use_pl_idx = -1;
        }
    }

    if (tid < 0) {
        if (final_pass) g_media.restore_play_pending = 0;
        return;
    }

    g_media.restore_play_pending = 0;
    f32 cs = 0.0f, ce = 0.0f;
    media_effective_track_duration_locked((u32)tid, &cs, &ce, NULL, NULL);

    char prev_err[sizeof(g_media.view->error_text)];
    s8_copy_z(s8_from_cstr(g_media.view->error_text), prev_err, sizeof(prev_err));
    /* Always start restored track from the beginning (respecting crop_start_sec, never saved scrubber offset). */
    if (media_queue_open_track_locked((u32)tid, use_src, use_pl_idx, -1.0f)) {
        b32 start_paused = g_media.autoplay_on_launch ? 0 : 1;
        if (start_paused) {
            g_media.cmd_paused = 1;
            g_media.cmd_mask |= MEDIA_CMD_BIT_PAUSE;
            g_media.view->paused = 1;
            g_media.view->playing = 0;
        }
        if (g_media.undo_count == 1 && g_media.undo_cursor == 0 && !g_media.undo_snaps[0].has_track) {
            MediaUndoSnap *b = &g_media.undo_snaps[0];
            const TrackItem *t = &g_media.tracks[tid];
            b->play_source = use_src;
            b->playlist_playing_idx = use_pl_idx;
            b->active_hash = t->content_hash;
            s8_copy_z(s8_from_cstr(t->relpath), b->active_relpath, sizeof(b->active_relpath));
            b->position_sec = cs;
            b->has_track = 1;
            b->paused = start_paused;
        }
    } else {
        s8_copy_z(s8_from_cstr(prev_err), g_media.view->error_text, sizeof(g_media.view->error_text));
    }
}

void media_verify_job(const void *raw_req, void *user_ctx) {
    (void)raw_req;
    (void)user_ctx;
    if (!g_media.view) {
        __atomic_store_n(&g_media.verify_inflight, 0, __ATOMIC_RELEASE);
        return;
    }
    media_run_verify_job();
}

void media_scan_job(const void *raw_req, void *user_ctx) {
    (void)user_ctx;
    const MediaScanReq *req = (const MediaScanReq *)raw_req;
    if (!req || !g_media.view) return;
    if (req->mode == MEDIA_SCAN_VERIFY) {
        media_run_verify_job();
        return;
    }

    u32 my_gen = req->gen;
    if (media_scan_cancelled(my_gen)) {
        media_scan_clear_busy_if_latest(my_gen);
        return;
    }

    char root[MEDIA_PATH_MAX];
    s8_copy_z(s8_from_cstr(req->dir), root, sizeof(root));
    usize root_len = cstr_len(root);
    while (root_len > 1u && (root[root_len - 1u] == '/' || root[root_len - 1u] == '\\')) {
        if (root_len == 3u && root[1] == ':') break; /* preserve Windows drive root like C:/ */
        root[--root_len] = '\0';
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
    media_bump_view_rev();

    /* Load persistent metadata cache for this root directory (bypassed on explicit force-rescan
     * so tag edits that preserve mtime/size are guaranteed to refresh). */
    b32 force_reprobe = (req->mode == MEDIA_SCAN_RESCAN_FORCE) ? 1 : 0;
    MetaCache mc;
    MemoryZero(&mc, sizeof(mc));
    if (!force_reprobe) {
        media_meta_cache_load(&mc, app_name, root);
    }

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
            u32 dirs_visited = 0u;
            while (sp > 0 && dirs_visited < MEDIA_MAX_SCAN_DIRS && !media_scan_cancelled(my_gen)) {
                dirs_visited++;
                MediaDirStackItem cur = dir_stack[--sp];
                char *rel_dir = cur.path;
                char full_dir[OS_PATH_MAX];
                if (rel_dir && rel_dir[0]) {
                    if (!media_format_full_path(root, rel_dir, full_dir, sizeof(full_dir))) {
                        os_mem_free(rel_dir);
                        continue;
                    }
                } else {
                    s8_copy_z(s8_from_cstr(root), full_dir, sizeof(full_dir));
                }

                OsDir *d = os_dir_open(full_dir);
                if (d) {
                    char ename[512];
                    OsStat st;
                    u32 dir_entries = 0u;
                    while (dir_entries < MEDIA_MAX_DIR_ENTRIES && os_dir_next_stat(d, ename, sizeof(ename), &st)) {
                        dir_entries++;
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
                        u8 fmt = media_detect_audio_format(ename);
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
                        const MetaCacheEntry *ce = media_meta_cache_find(&mc, child_rel, rhash, st.size, st.mtime_sec);

                        TrackItem *t = &found[found_count++];
                        MemoryZero(t, sizeof(*t));
                        t->name = os_strdup(ename);
                        t->relpath = os_strdup(child_rel);
                        t->relpath_hash = rhash;
                        t->created_sec = st.ctime_sec > 0 ? st.ctime_sec : st.mtime_sec;
                        t->modified_sec = st.mtime_sec;
                        t->modified_nsec = st.mtime_nsec;
                        t->dev = st.dev;
                        t->ino = st.ino;
                        t->file_size = st.size;
                        t->format = fmt;
                        t->crop_idx = -1;
                        if (ce) {
                            t->duration_sec = ce->duration_sec;
                            t->sample_rate = ce->sample_rate;
                            t->content_hash = ce->content_hash;
                            t->year = ce->year;
                            if (ce->artist && ce->artist[0])         t->artist = os_strdup(ce->artist);
                            if (ce->album && ce->album[0])           t->album = os_strdup(ce->album);
                            if (ce->title && ce->title[0])           t->title = os_strdup(ce->title);
                            if (ce->genre && ce->genre[0])           t->genre = os_strdup(ce->genre);
                            if (ce->extra_tags && ce->extra_tags[0]) t->extra_tags = os_strdup(ce->extra_tags);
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
        char under_rel[OS_PATH_MAX];
        if (root[0] && media_relpath_under_root(root, ep, under_rel, sizeof(under_rel))) continue;
        u8 fmt = media_detect_audio_format(ep);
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
            const MetaCacheEntry *ce = media_meta_cache_find(&mc, ep, rhash, est.size, est.mtime_sec);
            t->created_sec = est.ctime_sec > 0 ? est.ctime_sec : est.mtime_sec;
            t->modified_sec = est.mtime_sec;
            t->modified_nsec = est.mtime_nsec;
            t->dev = est.dev;
            t->ino = est.ino;
            t->file_size = est.size;
            t->missing = 0u;
            if (ce) {
                t->duration_sec = ce->duration_sec;
                t->sample_rate = ce->sample_rate;
                t->content_hash = ce->content_hash;
                t->year = ce->year;
                if (ce->artist && ce->artist[0])         t->artist = os_strdup(ce->artist);
                if (ce->album && ce->album[0])           t->album = os_strdup(ce->album);
                if (ce->title && ce->title[0])           t->title = os_strdup(ce->title);
                if (ce->genre && ce->genre[0])           t->genre = os_strdup(ce->genre);
                if (ce->extra_tags && ce->extra_tags[0]) t->extra_tags = os_strdup(ce->extra_tags);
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
    media_meta_cache_free(&mc);

    if (media_scan_cancelled(my_gen)) {
        media_free_track_array(found, found_count);
        media_scan_clear_busy_if_latest(my_gen);
        return;
    }

    /* Install Phase 1 tracks immediately so the UI populates in <10ms! */
    MediaProbeWork *work = NULL;
    u32 work_count = 0;

    os_mutex_lock(g_media.mu);
    if (media_scan_cancelled(my_gen)) {
        media_scan_clear_busy_if_latest_locked(my_gen);
        os_mutex_unlock(g_media.mu);
        media_free_track_array(found, found_count);
        return;
    }
    /* Preserve previously computed metadata/waveforms when rescanning the same root directory. */
    char prev_active_rel[MEDIA_PATH_MAX] = "";
    u64 prev_active_hash = 0ULL;
    if (g_media.active_track_id >= 0 && (u32)g_media.active_track_id < g_media.track_count) {
        const TrackItem *at = &g_media.tracks[g_media.active_track_id];
        if (at->relpath) s8_copy_z(s8_from_cstr(at->relpath), prev_active_rel, sizeof(prev_active_rel));
        prev_active_hash = at->content_hash;
    }
    if (g_media.track_count > 0u && media_path_eq(g_media.view->music_dir, root)) {
        for (u32 i = 0; i < found_count; ++i) {
            TrackItem *nf = &found[i];
            i32 old_tid = media_resolve_track_id_locked(nf->relpath, 0ULL, NULL);
            if (old_tid >= 0 && (u32)old_tid < g_media.track_count) {
                TrackItem *ot = &g_media.tracks[old_tid];
                if (ot->file_size == nf->file_size && ot->modified_sec == nf->modified_sec &&
                    ot->modified_nsec == nf->modified_nsec) {
                    if (!force_reprobe && !nf->meta_ready && ot->meta_ready) {
                        nf->duration_sec = ot->duration_sec;
                        nf->sample_rate = ot->sample_rate;
                        nf->content_hash = ot->content_hash;
                        media_copy_track_tags(nf, ot);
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

    media_free_track_array(g_media.tracks, g_media.track_count);
    g_media.tracks = found;
    g_media.track_count = found_count;
    g_media.track_cap = found_cap;
    g_media.tracks_layout_gen++;
    g_media.library_total_sec = total_sec;
    s8_copy_z(s8_from_cstr(root), g_media.view->music_dir, sizeof(g_media.view->music_dir));
    s8_copy_z(s8_from_cstr(scan_err), g_media.view->error_text, sizeof(g_media.view->error_text));
    g_media.view->scan_revision++;
    __atomic_store_n(&g_media.view->scan_busy, (miss_count > 0u) ? 1u : 0u, __ATOMIC_RELEASE);

    media_rebuild_track_indices_locked();
    if (prev_active_rel[0]) {
        g_media.active_track_id = media_resolve_track_id_locked(prev_active_rel, prev_active_hash, NULL);
    }
    b32 healed = media_rebind_playlist_ids_locked();
    if (healed) media_persist_state_locked();
    media_rebuild_custom_tag_keys_locked();
    media_rebuild_filtered_sorted_locked();
    media_try_restore_playback_locked(miss_count == 0u ? 1 : 0);
    if (g_media.shuffle) {
        if (g_media.play_source == MEDIA_SOURCE_LIBRARY) {
            media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, media_active_library_filtered_idx_locked(), 1);
        } else if (g_media.play_source == MEDIA_SOURCE_PLAYLIST) {
            media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, g_media.playlist_playing_idx, 1);
        }
    }
    if (g_media.undo_count == 0) media_init_undo_baseline_locked();
    else {
        for (i32 u = 0; u < g_media.undo_count; ++u) {
            MediaUndoSnap *s = &g_media.undo_snaps[u];
            for (u32 i = 0; i < s->playlist_count; ++i) {
                s->playlist[i].track_id = media_resolve_track_id_locked(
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

    media_publish_view_locked();
    os_mutex_unlock(g_media.mu);

    /* Phase 2: Fast single-open O(1) header probe for cache misses, committed in smooth batches. */
    if (work && work_count > 0u) {
        u8 *scratch = (u8 *)os_mem_alloc(65536u);
        enum { PROBE_BATCH_MAX = 32 };
        MediaProbeDone batch[PROBE_BATCH_MAX];
        u32 batch_n = 0;
        u64 last_pub_ns = os_now_ns();
        u64 last_resort_ns = last_pub_ns;

        for (u32 i = 0; i < work_count && !media_scan_cancelled(my_gen); ++i) {
            char child_full[OS_PATH_MAX];
            if (!work[i].relpath ||
                !media_format_full_path(root, work[i].relpath, child_full, sizeof(child_full))) {
                continue;
            }
            f32 dur = 0.0f;
            u32 rate = 48000u;
            u64 hash = 0ULL;
            MediaCodecTags tags;
            MemoryZero(&tags, sizeof(tags));
            b32 probed_ok = 0;
            if (scratch) {
                probed_ok = media_codec_probe_fast(child_full, work[i].fmt, work[i].file_size,
                                                   scratch, &dur, &rate, &hash, &tags);
            } else {
                probed_ok = media_codec_probe(child_full, work[i].fmt, &dur, &rate);
                if (probed_ok) hash = media_hash_audio_file_fast(child_full, work[i].file_size);
            }
            u8 vanished = 0u;
            if (!probed_ok) {
                OsStat recheck;
                if (!os_stat(child_full, &recheck) || !recheck.exists || !recheck.is_file) {
                    vanished = 1u;
                }
            }
            if (!media_f32_finite(dur) || dur < 0.0f || dur > 86400.0f * 30.0f) dur = 0.0f;
            batch[batch_n].tid = work[i].tid;
            batch[batch_n].dur = dur;
            batch[batch_n].rate = rate;
            batch[batch_n].hash = hash;
            batch[batch_n].ok = probed_ok ? 1u : 0u;
            batch[batch_n].missing = vanished;
            batch[batch_n].tags = tags;
            batch_n++;

            u64 now = os_now_ns();
            if (batch_n >= PROBE_BATCH_MAX || (now - last_pub_ns) >= 60000000ull || i + 1u == work_count) {
                os_mutex_lock(g_media.mu);
                if (!media_scan_cancelled(my_gen)) {
                    for (u32 b = 0; b < batch_n; ++b) {
                        u32 tid = batch[b].tid;
                        if (tid < g_media.track_count && !g_media.tracks[tid].meta_ready) {
                            if (batch[b].missing) {
                                g_media.tracks[tid].missing = 1u;
                            } else {
                                if (batch[b].ok) {
                                    g_media.tracks[tid].duration_sec = batch[b].dur;
                                    g_media.tracks[tid].sample_rate = batch[b].rate;
                                    g_media.tracks[tid].content_hash = batch[b].hash;
                                    media_apply_track_tags(&g_media.tracks[tid], &batch[b].tags);
                                    g_media.library_total_sec += (f64)batch[b].dur;
                                }
                                g_media.tracks[tid].meta_ready = 1u;
                            }
                        }
                    }
                    b32 need_refilter = (g_media.filter_query[0] != '\0') ||
                                        (g_media.sort_col == MEDIA_SORT_LENGTH) ||
                                        (g_media.sort_col >= MEDIA_SORT_ARTIST);
                    if (need_refilter) {
                        u32 resort_step = (g_media.track_count <= 256u) ? 32u :
                                          (g_media.track_count <= 2048u) ? 256u : 1024u;
                        b32 resort_due = (i + 1u == work_count) ||
                                         ((i + 1u) % resort_step == 0u) ||
                                         ((now - last_resort_ns) >= 250000000ull);
                        if (resort_due) {
                            media_rebuild_filtered_sorted_locked();
                            last_resort_ns = now;
                        }
                    }
                    media_publish_view_locked();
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

    if (media_scan_cancelled(my_gen)) {
        media_scan_clear_busy_if_latest(my_gen);
        return;
    }

    /* Finalize Phase 2: rebuild content-hash index for rename healing, clear scan_busy,
     * and serialize updated persistent metadata cache outside the mutex. */
    OutBuf cache_out;
    out_init(&cache_out, 0);

    os_mutex_lock(g_media.mu);
    if (!media_scan_cancelled(my_gen)) {
        b32 deduped = media_dedupe_missing_external_against_live_locked();
        if (deduped) g_media.tracks_layout_gen++;
        if (work_count > 0u || deduped) {
            media_rebuild_track_indices_locked();
            b32 healed2 = media_rebind_playlist_ids_locked();
            if (healed2 || deduped) media_persist_state_locked();
            media_rebuild_custom_tag_keys_locked();
            if (g_media.filter_query[0] != '\0' || g_media.sort_col == MEDIA_SORT_LENGTH ||
                g_media.sort_col >= MEDIA_SORT_ARTIST || deduped) {
                media_rebuild_filtered_sorted_locked();
            }
            for (i32 u = 0; u < g_media.undo_count; ++u) {
                MediaUndoSnap *s = &g_media.undo_snaps[u];
                for (u32 i = 0; i < s->playlist_count; ++i) {
                    if (s->playlist[i].track_id < 0) {
                        s->playlist[i].track_id = media_resolve_track_id_locked(
                            s->playlist[i].relpath, s->playlist[i].content_hash, &s->playlist[i].relpath);
                    }
                }
            }
        }
        {
            b32 sf_healed = 0;
            media_sf_discover_and_heal_locked(&sf_healed);
            if (sf_healed) media_persist_state_locked();
        }
        media_try_restore_playback_locked(1);
        if (root[0]) {
            OsStat rdst;
            if (os_stat(root, &rdst) && rdst.exists && rdst.is_dir) {
                g_media.music_dir_mtime = rdst.mtime_sec;
                g_media.music_dir_mtime_nsec = rdst.mtime_nsec;
                g_media.music_dir_missing = 0;
                char **rel_list = g_media.track_count
                    ? (char **)os_mem_alloc((usize)g_media.track_count * sizeof(char *)) : NULL;
                if (rel_list) {
                    for (u32 ri = 0; ri < g_media.track_count; ++ri) rel_list[ri] = g_media.tracks[ri].relpath;
                    g_media.subdirs_mtime_sig = media_compute_subdirs_sig(root, rel_list, g_media.track_count);
                    os_mem_free(rel_list);
                } else {
                    g_media.subdirs_mtime_sig = 0ULL;
                }
            }
        }
        __atomic_store_n(&g_media.view->scan_busy, 0u, __ATOMIC_RELEASE);
        media_publish_view_locked();

        if (cache_changed && root[0] && g_media.track_count > 0u) {
            media_serialize_meta_cache_locked(root, &cache_out);
        }
    } else {
        media_scan_clear_busy_if_latest_locked(my_gen);
    }
    os_mutex_unlock(g_media.mu);

    if (!cache_out.oom && cache_out.data && cache_out.len > 0) {
        media_meta_cache_save_text(app_name, cache_out.data, cache_out.len);
    }
    out_free(&cache_out);
}

void media_set_dir_internal(const char *dir_path, b32 record_undo) {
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
    os_mutex_lock(g_media.mu);
    b32 had_prev_dir = (g_media.view->music_dir[0] != '\0') ? 1 : 0;
    b32 dir_changed = (had_prev_dir && !media_path_eq(g_media.view->music_dir, req.dir)) ? 1 : 0;
    if (dir_changed) {
        media_free_ext_paths_locked();
        g_media.restore_play_pending = 0;
    }
    s8_copy_z(s8_from_cstr(req.dir), g_media.view->music_dir, sizeof(g_media.view->music_dir));
    g_media.lib_offset = 0;
    if (!had_prev_dir && g_media.undo_count > 0 && !g_media.undo_snaps[0].music_dir[0]) {
        /* Stamp initial startup folder onto baseline snapshot so undoing the first folder switch restores it. */
        s8_copy_z(s8_from_cstr(req.dir), g_media.undo_snaps[0].music_dir, sizeof(g_media.undo_snaps[0].music_dir));
    }
    if (record_undo && dir_changed) {
        media_record_undo_point_locked(MEDIA_SNAP_STRUCTURAL);
    }
    u32 gen = __atomic_add_fetch(&g_media.scan_gen, 1u, __ATOMIC_ACQ_REL);
    req.gen = gen;
    if (g_media.scanner) {
        __atomic_store_n(&g_media.queued_scan_gen, gen, __ATOMIC_RELEASE);
        __atomic_store_n(&g_media.view->scan_busy, 1u, __ATOMIC_RELEASE);
    }
    media_persist_state_locked();
    media_publish_view_locked();
    if (g_media.scanner) os_worker_submit(g_media.scanner, &req);
    os_mutex_unlock(g_media.mu);
}

void media_set_dir(const char *dir_path) {
    media_set_dir_internal(dir_path, 1);
}

/* Iteratively expand any dropped folders + loose audio files into a flat sorted list of full paths,
 * optionally also collecting .sf2/.sf3 SoundFonts found inside dropped folders. */
static u32 media_collect_dropped_items(const char *const *paths, u32 count,
                                       char ***out_files,
                                       char ***out_sfs, u32 *out_sf_count) {
    *out_files = NULL;
    if (out_sfs) *out_sfs = NULL;
    if (out_sf_count) *out_sf_count = 0u;
    char **files = NULL;
    u32 fcount = 0, fcap = 0;
    char **sfs = NULL;
    u32 scount = 0, scap = 0;

    for (u32 i = 0; i < count; ++i) {
        if (!paths[i] || !paths[i][0]) continue;
        char norm[OS_PATH_MAX], resolved[OS_PATH_MAX];
        media_normalize_input_path(paths[i], norm, sizeof(norm));
        if (!norm[0]) continue;
        OsStat st;
        if (!os_stat(norm, &st) || !st.exists) continue;
        const char *canon = os_path_realpath(norm, resolved, sizeof(resolved)) ? resolved : norm;
        if (st.is_file) {
            if (media_detect_audio_format(canon) == MEDIA_FMT_UNKNOWN) continue;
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
            u32 dirs_visited = 0u;
            while (dir_stack && sp > 0u && dirs_visited < MEDIA_MAX_SCAN_DIRS) {
                dirs_visited++;
                MediaDirStackItem item = dir_stack[--sp];
                char *cur = item.path;
                OsDir *d = os_dir_open(cur);
                if (d) {
                    char ename[512];
                    OsStat cst;
                    u32 dir_entries = 0u;
                    while (dir_entries < MEDIA_MAX_DIR_ENTRIES && os_dir_next_stat(d, ename, sizeof(ename), &cst)) {
                        dir_entries++;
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
                        } else if (cst.is_file && media_detect_audio_format(ename) != MEDIA_FMT_UNKNOWN) {
                            if (fcount == fcap) {
                                u32 ncap = fcap ? fcap * 2u : 64u;
                                char **grown = (char **)os_mem_realloc(files, (usize)ncap * sizeof(char *));
                                if (!grown) break;
                                files = grown;
                                fcap = ncap;
                            }
                            char *dup = os_strdup(child);
                            if (dup) files[fcount++] = dup;
                        } else if (out_sfs && cst.is_file && media_is_soundfont_filename(ename) && scount < 32u) {
                            if (scount == scap) {
                                u32 ncap = scap ? scap * 2u : 8u;
                                char **grown = (char **)os_mem_realloc(sfs, (usize)ncap * sizeof(char *));
                                if (grown) {
                                    sfs = grown;
                                    scap = ncap;
                                }
                            }
                            if (scount < scap) {
                                char *dup = os_strdup(child);
                                if (dup) sfs[scount++] = dup;
                            }
                        }
                    }
                    os_dir_close(d);
                }
                os_mem_free(cur);
            }
            while (dir_stack && sp > 0u) os_mem_free(dir_stack[--sp].path);
            os_mem_free(dir_stack);
            media_visited_free(&visited);

            /* Iterative heapsort of collected files from this folder (O(F log F), preserves 01_, 02_ order). */
            u32 sub_n = fcount - start_idx;
            if (sub_n > 1u) {
                char **base = files + start_idx;
                for (i64 hstart = (i64)(sub_n / 2u) - 1; hstart >= 0; --hstart) {
                    u32 root_i = (u32)hstart;
                    for (u32 depth = 0u; depth < 32u && root_i < sub_n / 2u; ++depth) {
                        u32 child = root_i * 2u + 1u;
                        u32 swap_i = root_i;
                        if (media_cstr_cmp_ci(base[swap_i], base[child]) < 0) swap_i = child;
                        if (child + 1u < sub_n && media_cstr_cmp_ci(base[swap_i], base[child + 1u]) < 0) swap_i = child + 1u;
                        if (swap_i == root_i) break;
                        char *tmp = base[root_i];
                        base[root_i] = base[swap_i];
                        base[swap_i] = tmp;
                        root_i = swap_i;
                    }
                }
                for (u32 hend = sub_n - 1u; hend > 0u; --hend) {
                    char *tmp = base[hend];
                    base[hend] = base[0];
                    base[0] = tmp;
                    u32 root_i = 0u;
                    for (u32 depth = 0u; depth < 32u && root_i < hend / 2u; ++depth) {
                        u32 child = root_i * 2u + 1u;
                        u32 swap_i = root_i;
                        if (media_cstr_cmp_ci(base[swap_i], base[child]) < 0) swap_i = child;
                        if (child + 1u < hend && media_cstr_cmp_ci(base[swap_i], base[child + 1u]) < 0) swap_i = child + 1u;
                        if (swap_i == root_i) break;
                        char *t2 = base[root_i];
                        base[root_i] = base[swap_i];
                        base[swap_i] = t2;
                        root_i = swap_i;
                    }
                }
            }
        }
    }
    *out_files = files;
    if (out_sfs) *out_sfs = sfs;
    if (out_sf_count) *out_sf_count = scount;
    return fcount;
}

void media_drag_hover_clear(void) {
    if (!g_media.initialized || !g_media.view) return;
    os_mutex_lock(g_media.mu);
    if (g_media.view->drag_hover_active) {
        g_media.view->drag_hover_active = 0;
        g_media.view->drag_hover_known = 0;
        g_media.view->drag_hover_capped = 0;
        g_media.view->drag_hover_items = 0u;
        g_media.view->drag_hover_folders = 0u;
        g_media.view->drag_hover_audio = 0u;
        g_media.view->drag_hover_sf = 0u;
        g_media.view->drag_hover_ignored = 0u;
        g_media.view->drag_hover_audio_sample_n = 0u;
        g_media.view->drag_hover_sf_sample_n = 0u;
        g_media.view->drag_hover_first_folder[0] = '\0';
        media_bump_view_rev();
    }
    os_mutex_unlock(g_media.mu);
}

void media_drag_hover_update(const char *const *paths, u32 count,
                             b32 paths_changed, f32 x, f32 y) {
    if (!g_media.initialized || !g_media.view) return;
    if (!paths_changed) {
        os_mutex_lock(g_media.mu);
        g_media.view->drag_hover_active = 1;
        g_media.view->drag_hover_x = x;
        g_media.view->drag_hover_y = y;
        media_bump_view_rev();
        os_mutex_unlock(g_media.mu);
        return;
    }

    b32 known = (paths && count > 0u) ? 1 : 0;
    b32 capped = 0;
    u32 folders = 0u;
    u32 audio = 0u;
    u32 sfs = 0u;
    u32 ignored = 0u;
    u32 audio_sn = 0u;
    u32 sf_sn = 0u;
    char first_folder[96];
    char audio_samples[3][64];
    char sf_samples[2][64];
    first_folder[0] = '\0';
    MemoryZero(audio_samples, sizeof(audio_samples));
    MemoryZero(sf_samples, sizeof(sf_samples));

    if (known) {
        enum {
            HOVER_MAX_DIRS    = 64,
            HOVER_MAX_ENTRIES = 2048,
            HOVER_MAX_DEPTH   = 6,
        };
        const u64 budget_ns = 12ULL * 1000ULL * 1000ULL;
        u64 t0 = os_now_ns();
        u32 total_entries = 0u;
        u32 total_dirs = 0u;

        for (u32 i = 0; i < count; ++i) {
            if (!paths[i] || !paths[i][0]) continue;
            char norm[OS_PATH_MAX], resolved[OS_PATH_MAX];
            media_normalize_input_path(paths[i], norm, sizeof(norm));
            if (!norm[0]) continue;
            OsStat st;
            if (!os_stat(norm, &st) || !st.exists) {
                ignored++;
                continue;
            }
            const char *canon = os_path_realpath(norm, resolved, sizeof(resolved)) ? resolved : norm;
            if (st.is_file) {
                const char *bn = media_basename(canon);
                if (media_is_soundfont_filename(bn)) {
                    sfs++;
                    if (sf_sn < 2u) {
                        media_sf_stem_from_path(canon, sf_samples[sf_sn], sizeof(sf_samples[sf_sn]));
                        if (!sf_samples[sf_sn][0]) {
                            s8_copy_z(s8_from_cstr(bn), sf_samples[sf_sn], sizeof(sf_samples[sf_sn]));
                        }
                        sf_sn++;
                    }
                } else if (media_detect_audio_format(bn) != MEDIA_FMT_UNKNOWN) {
                    audio++;
                    if (audio_sn < 3u) {
                        s8_copy_z(s8_from_cstr(bn), audio_samples[audio_sn], sizeof(audio_samples[audio_sn]));
                        audio_sn++;
                    }
                } else {
                    ignored++;
                }
            } else if (st.is_dir) {
                folders++;
                if (!first_folder[0]) {
                    const char *dn = media_basename(canon);
                    s8_copy_z(s8_from_cstr(dn && dn[0] ? dn : canon), first_folder, sizeof(first_folder));
                }
                if (capped) continue;
                MediaVisitedSet visited = {0};
                media_visited_add(&visited, canon, &st);
                u32 dir_cap = 32u, sp = 0u;
                MediaDirStackItem *dir_stack =
                    (MediaDirStackItem *)os_mem_alloc((usize)dir_cap * sizeof(*dir_stack));
                if (dir_stack) {
                    char *seed = os_strdup(canon);
                    if (seed) {
                        dir_stack[sp].path = seed;
                        dir_stack[sp].depth = 0u;
                        sp++;
                    }
                }
                while (dir_stack && sp > 0u) {
                    if (total_dirs >= HOVER_MAX_DIRS || total_entries >= HOVER_MAX_ENTRIES ||
                        (os_now_ns() - t0) > budget_ns) {
                        capped = 1;
                        break;
                    }
                    total_dirs++;
                    MediaDirStackItem item = dir_stack[--sp];
                    char *cur = item.path;
                    OsDir *d = os_dir_open(cur);
                    if (d) {
                        char ename[512];
                        OsStat cst;
                        while (os_dir_next_stat(d, ename, sizeof(ename), &cst)) {
                            total_entries++;
                            if (total_entries >= HOVER_MAX_ENTRIES || (os_now_ns() - t0) > budget_ns) {
                                capped = 1;
                                break;
                            }
                            if (ename[0] == '.' || !cst.exists) continue;
                            if (cst.is_dir) {
                                if (item.depth >= HOVER_MAX_DEPTH) continue;
                                char child[OS_PATH_MAX];
                                usize clen = (usize)cstr_len(cur);
                                if (clen > 0u && cur[clen - 1u] == '/') {
                                    if (cstr_fmt(child, sizeof(child), "%s%s", cur, ename) >= sizeof(child)) continue;
                                } else {
                                    if (cstr_fmt(child, sizeof(child), "%s/%s", cur, ename) >= sizeof(child)) continue;
                                }
                                if (!media_visited_add(&visited, child, &cst)) continue;
                                if (sp == dir_cap && dir_cap < HOVER_MAX_DIRS) {
                                    u32 ndc = dir_cap * 2u;
                                    MediaDirStackItem *grown = (MediaDirStackItem *)os_mem_realloc(
                                        dir_stack, (usize)ndc * sizeof(*grown));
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
                            } else if (cst.is_file) {
                                if (media_is_soundfont_filename(ename)) {
                                    sfs++;
                                    if (sf_sn < 2u) {
                                        media_sf_stem_from_path(ename, sf_samples[sf_sn], sizeof(sf_samples[sf_sn]));
                                        if (!sf_samples[sf_sn][0]) {
                                            s8_copy_z(s8_from_cstr(ename), sf_samples[sf_sn], sizeof(sf_samples[sf_sn]));
                                        }
                                        sf_sn++;
                                    }
                                } else if (media_detect_audio_format(ename) != MEDIA_FMT_UNKNOWN) {
                                    audio++;
                                    if (audio_sn < 3u) {
                                        s8_copy_z(s8_from_cstr(ename), audio_samples[audio_sn], sizeof(audio_samples[audio_sn]));
                                        audio_sn++;
                                    }
                                } else {
                                    ignored++;
                                }
                            }
                        }
                        os_dir_close(d);
                    }
                    os_mem_free(cur);
                }
                while (dir_stack && sp > 0u) os_mem_free(dir_stack[--sp].path);
                os_mem_free(dir_stack);
                media_visited_free(&visited);
            }
        }
    }

    os_mutex_lock(g_media.mu);
    MediaView *v = g_media.view;
    v->drag_hover_active = 1;
    v->drag_hover_known = known;
    v->drag_hover_capped = capped;
    v->drag_hover_items = count;
    v->drag_hover_x = x;
    v->drag_hover_y = y;
    v->drag_hover_folders = folders;
    v->drag_hover_audio = audio;
    v->drag_hover_sf = sfs;
    v->drag_hover_ignored = ignored;
    v->drag_hover_audio_sample_n = audio_sn;
    v->drag_hover_sf_sample_n = sf_sn;
    s8_copy_z(s8_from_cstr(first_folder), v->drag_hover_first_folder, sizeof(v->drag_hover_first_folder));
    for (u32 k = 0; k < 3u; ++k) {
        s8_copy_z(s8_from_cstr(audio_samples[k]), v->drag_hover_audio_samples[k], sizeof(v->drag_hover_audio_samples[k]));
    }
    for (u32 k = 0; k < 2u; ++k) {
        s8_copy_z(s8_from_cstr(sf_samples[k]), v->drag_hover_sf_samples[k], sizeof(v->drag_hover_sf_samples[k]));
    }
    media_bump_view_rev();
    os_mutex_unlock(g_media.mu);
}

static int media_append_paths_to_playlist(const char *const *paths, u32 count,
                                          int has_pos, f32 drop_x, f32 drop_y,
                                          i32 *out_first_pl_idx) {
    if (out_first_pl_idx) *out_first_pl_idx = -1;

    char cur_root[MEDIA_PATH_MAX] = "";
    os_mutex_lock(g_media.mu);
    if (g_media.view) s8_copy_z(s8_from_cstr(g_media.view->music_dir), cur_root, sizeof(cur_root));
    os_mutex_unlock(g_media.mu);

    char **audio_files = NULL;
    char **dir_sfs = NULL;
    u32 dir_sf_count = 0u;
    u32 acount = media_collect_dropped_items(paths, count, &audio_files, &dir_sfs, &dir_sf_count);
    b32 dir_sf_added = 0;
    if (dir_sf_count > 0u) {
        b32 sf_need_reload = 0;
        os_mutex_lock(g_media.mu);
        dir_sf_added = media_sf_handle_dropped_locked((const char *const *)dir_sfs, dir_sf_count,
                                                      has_pos ? 1 : 0, drop_x, drop_y,
                                                      &sf_need_reload);
        if (dir_sf_added) {
            if (sf_need_reload) media_hot_reload_active_midi_locked();
            if (acount == 0u) media_mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
        }
        os_mutex_unlock(g_media.mu);
        for (u32 si = 0; si < dir_sf_count; ++si) os_mem_free(dir_sfs[si]);
        os_mem_free(dir_sfs);
    }
    if (acount == 0u) {
        os_mem_free(audio_files);
        if (!dir_sf_added) {
            os_mutex_lock(g_media.mu);
            media_set_toast_locked(MEDIA_TOAST_INFO,
                                   "No supported audio or SoundFont files found", "", 0, -1.0f, -1.0f);
            media_publish_view_locked();
            os_mutex_unlock(g_media.mu);
        }
        return dir_sf_added ? 1 : 0;
    }

    u8 *scratch = (u8 *)os_mem_alloc(65536u);
    int mutated = 0;
    char first_rel[MEDIA_PATH_MAX] = "";
    u64 first_hash = 0ULL;
    b32 have_first = 0;
    for (u32 i = 0; i < acount; ++i) {
        const char *full = audio_files[i];
        if (!full || !full[0]) continue;
        OsStat st;
        if (!os_stat(full, &st) || !st.exists || !st.is_file) continue;
        u8 fmt = media_detect_audio_format(full);
        if (fmt == MEDIA_FMT_UNKNOWN) continue;

        char rel_buf[OS_PATH_MAX];
        b32 is_ext = 1;
        if (cur_root[0] && media_relpath_under_root(cur_root, full, rel_buf, sizeof(rel_buf))) {
            is_ext = 0;
        } else {
            s8_copy_z(s8_from_cstr(full), rel_buf, sizeof(rel_buf));
        }

        os_mutex_lock(g_media.mu);
        i32 existing_tid = media_resolve_track_id_locked(rel_buf, 0ULL, NULL);
        if (existing_tid >= 0 && (u32)existing_tid < g_media.track_count) {
            TrackItem *et = &g_media.tracks[existing_tid];
            if (!have_first && et->relpath) {
                s8_copy_z(s8_from_cstr(et->relpath), first_rel, sizeof(first_rel));
                first_hash = et->content_hash;
                have_first = 1;
            }
            if (et->missing) {
                et->missing = 0u;
                mutated++;
            }
            if (!et->in_playlist) {
                media_ensure_track_hash_locked((u32)existing_tid);
                media_push_playlist_entry_locked(et->relpath, et->content_hash, existing_tid);
                mutated++;
            }
            os_mutex_unlock(g_media.mu);
            continue;
        }
        os_mutex_unlock(g_media.mu);

        f32 dur = 0.0f;
        u32 rate = 48000u;
        u64 hash = 0ULL;
        MediaCodecTags tags;
        MemoryZero(&tags, sizeof(tags));
        b32 probed_ok = 0;
        if (scratch) {
            probed_ok = media_codec_probe_fast(full, fmt, st.size, scratch, &dur, &rate, &hash, &tags);
        } else {
            probed_ok = media_codec_probe(full, fmt, &dur, &rate);
            if (probed_ok) hash = media_hash_audio_file_fast(full, st.size);
        }
        if (!probed_ok) {
            OsStat recheck;
            if (!os_stat(full, &recheck) || !recheck.exists || !recheck.is_file) continue;
        }
        if (!media_f32_finite(dur) || dur < 0.0f || dur > 86400.0f * 30.0f) dur = 0.0f;

        os_mutex_lock(g_media.mu);
        i32 tid = media_resolve_track_id_locked(rel_buf, 0ULL, NULL);
        if (tid < 0) {
            tid = media_heal_moved_track_locked(
                rel_buf, is_ext, media_basename(full),
                st.size, st.ctime_sec > 0 ? st.ctime_sec : st.mtime_sec, st.mtime_sec, st.mtime_nsec,
                st.dev, st.ino,
                dur, rate, hash, fmt, &tags);
            if (tid >= 0) {
                mutated++;
                media_rebuild_track_indices_locked();
            }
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
                t->modified_nsec = st.mtime_nsec;
                t->dev = st.dev;
                t->ino = st.ino;
                t->file_size = st.size;
                t->content_hash = hash;
                t->crop_idx = -1;
                t->format = fmt;
                media_apply_track_tags(t, &tags);
                t->meta_ready = 1u;
                t->is_external = is_ext ? 1u : 0u;
                g_media.library_total_sec += (f64)dur;
                /* Later arguments can overlap a folder already processed in this batch. */
                if (g_media.track_count > (g_media.rel_ht_mask + 1u) / 2u) {
                    media_rebuild_track_indices_locked();
                } else {
                    media_index_track_locked((u32)tid);
                }
                if (is_ext) media_push_ext_path_locked(full);
                g_media.tracks_layout_gen++;
                mutated++;
            }
        }
        if (tid >= 0 && (u32)tid < g_media.track_count) {
            const TrackItem *t = &g_media.tracks[tid];
            if (!have_first && t->relpath) {
                s8_copy_z(s8_from_cstr(t->relpath), first_rel, sizeof(first_rel));
                first_hash = t->content_hash;
                have_first = 1;
            }
            if (!t->in_playlist) {
                media_push_playlist_entry_locked(t->relpath, t->content_hash, tid);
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
        media_rebuild_track_indices_locked();
        media_rebind_playlist_ids_locked();
        media_rebuild_custom_tag_keys_locked();
        media_rebuild_filtered_sorted_locked();
        if (g_media.shuffle) {
            if (g_media.play_source == MEDIA_SOURCE_PLAYLIST) {
                media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, g_media.playlist_playing_idx, 1);
            } else if (g_media.play_source == MEDIA_SOURCE_LIBRARY) {
                media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, media_active_library_filtered_idx_locked(), 1);
            }
        }
        g_media.view->scan_revision++;
        media_mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
        os_mutex_unlock(g_media.mu);
    }

    if (have_first && out_first_pl_idx) {
        os_mutex_lock(g_media.mu);
        for (u32 j = 0; j < g_media.playlist_count; ++j) {
            const PlaylistEntry *pe = &g_media.playlist[j];
            b32 rel_match = (first_rel[0] && pe->relpath &&
                             media_path_eq(pe->relpath, first_rel)) ? 1 : 0;
            b32 hash_match = (first_hash != 0ULL && pe->content_hash == first_hash) ? 1 : 0;
            if (rel_match || hash_match) {
                *out_first_pl_idx = (i32)j;
                break;
            }
        }
        os_mutex_unlock(g_media.mu);
    }
    return mutated > 0 ? 1 : 0;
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

    /* Case 0: Check for dropped .sf2/.sf3 SoundFont files (anywhere on window). */
    {
        b32 sf_need_reload = 0;
        os_mutex_lock(g_media.mu);
        b32 sf_dropped = media_sf_handle_dropped_locked(paths, count,
                                                        has_pos ? 1 : 0, drop_x, drop_y,
                                                        &sf_need_reload);
        if (sf_dropped) {
            if (sf_need_reload) media_hot_reload_active_midi_locked();
            media_record_undo_point_locked(MEDIA_SNAP_STRUCTURAL);
            media_persist_state_locked();
            media_publish_view_locked();
        }
        os_mutex_unlock(g_media.mu);
        if (sf_dropped) {
            /* If only SoundFonts were dropped (no folders or audio tracks), we're done. */
            b32 any_non_sf = 0;
            for (u32 i = 0; i < count; ++i) {
                if (!paths[i] || !paths[i][0]) continue;
                char norm[OS_PATH_MAX];
                media_normalize_input_path(paths[i], norm, sizeof(norm));
                if (norm[0] && !media_is_soundfont_filename(norm)) {
                    any_non_sf = 1;
                    break;
                }
            }
            if (!any_non_sf) return 1;
        }
    }

    /* Case 1: Dropped onto Playlist pane -> expand any folders + audio files and append to Playlist. */
    if (on_playlist) {
        return media_append_paths_to_playlist(paths, count, has_pos, drop_x, drop_y, NULL);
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
            char norm[OS_PATH_MAX], resolved[OS_PATH_MAX], under_rel[OS_PATH_MAX];
            media_normalize_input_path(paths[i], norm, sizeof(norm));
            if (!norm[0]) continue;
            OsStat st;
            if (!os_stat(norm, &st) || !st.exists || !st.is_file) continue;
            if (media_detect_audio_format(norm) == MEDIA_FMT_UNKNOWN) continue;
            const char *use_p = os_path_realpath(norm, resolved, sizeof(resolved)) ? resolved : norm;
            if (new_root[0] && media_relpath_under_root(new_root, use_p, under_rel, sizeof(under_rel))) continue;
            media_push_ext_path_locked(use_p);
            pinned_any = 1;
        }
        if (!media_path_eq(cur_root, new_root) || pinned_any) {
            media_record_undo_point_locked(MEDIA_SNAP_STRUCTURAL);
            media_persist_state_locked();
            media_publish_view_locked();
        }
        os_mutex_unlock(g_media.mu);
        if (pinned_any) media_rescan_internal(0);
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
        u8 fmt = media_detect_audio_format(norm);
        if (fmt == MEDIA_FMT_UNKNOWN) continue;
        const char *full = os_path_realpath(norm, resolved, sizeof(resolved)) ? resolved : norm;

        char rel_buf[OS_PATH_MAX];
        b32 is_ext = 1;
        if (cur_root[0] && media_relpath_under_root(cur_root, full, rel_buf, sizeof(rel_buf))) {
            is_ext = 0;
        } else {
            s8_copy_z(s8_from_cstr(full), rel_buf, sizeof(rel_buf));
        }

        /* Quick duplicate check before probing (allow healing if existing track was missing). */
        os_mutex_lock(g_media.mu);
        i32 ex_tid = media_resolve_track_id_locked(rel_buf, 0ULL, NULL);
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
        MediaCodecTags tags;
        MemoryZero(&tags, sizeof(tags));
        b32 probed_ok = 0;
        if (scratch) {
            probed_ok = media_codec_probe_fast(full, fmt, st.size, scratch, &dur, &rate, &hash, &tags);
        } else {
            probed_ok = media_codec_probe(full, fmt, &dur, &rate);
            if (probed_ok) hash = media_hash_audio_file_fast(full, st.size);
        }
        if (!probed_ok) {
            OsStat recheck;
            if (!os_stat(full, &recheck) || !recheck.exists || !recheck.is_file) continue;
        }
        if (!media_f32_finite(dur) || dur < 0.0f || dur > 86400.0f * 30.0f) dur = 0.0f;

        os_mutex_lock(g_media.mu);
        if (media_resolve_track_id_locked(rel_buf, 0ULL, NULL) < 0) {
            i32 healed = media_heal_moved_track_locked(
                rel_buf, is_ext, media_basename(full),
                st.size, st.ctime_sec > 0 ? st.ctime_sec : st.mtime_sec, st.mtime_sec, st.mtime_nsec,
                st.dev, st.ino,
                dur, rate, hash, fmt, &tags);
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
                    t->modified_nsec = st.mtime_nsec;
                    t->dev = st.dev;
                    t->ino = st.ino;
                    t->file_size = st.size;
                    t->content_hash = hash;
                    t->crop_idx = -1;
                    t->format = fmt;
                    media_apply_track_tags(t, &tags);
                    t->meta_ready = 1u;
                    t->is_external = is_ext ? 1u : 0u;
                    g_media.library_total_sec += (f64)dur;
                    if (is_ext) media_push_ext_path_locked(full);
                    g_media.tracks_layout_gen++;
                    added++;
                }
            }
        }
        os_mutex_unlock(g_media.mu);
    }
    os_mem_free(scratch);

    if (added > 0) {
        os_mutex_lock(g_media.mu);
        media_rebuild_track_indices_locked();
        media_rebind_playlist_ids_locked();
        media_rebuild_custom_tag_keys_locked();
        media_rebuild_filtered_sorted_locked();
        if (g_media.shuffle && g_media.play_source == MEDIA_SOURCE_LIBRARY) {
            media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, media_active_library_filtered_idx_locked(), 1);
        }
        media_record_undo_point_locked(MEDIA_SNAP_STRUCTURAL);
        media_persist_state_locked();
        g_media.view->scan_revision++;
        media_publish_view_locked();
        if (g_media.view->missing_tracks == 0u && g_media.view->playlist_missing == 0u &&
            cstr_starts_with(g_media.view->error_text, "File not found:")) {
            g_media.view->error_text[0] = '\0';
            media_bump_view_rev();
        }
        os_mutex_unlock(g_media.mu);
        return 1;
    }
    os_mutex_lock(g_media.mu);
    media_set_toast_locked(MEDIA_TOAST_INFO,
                           "No supported audio or SoundFont files found", "", 0, -1.0f, -1.0f);
    media_publish_view_locked();
    os_mutex_unlock(g_media.mu);
    return 0;
}

int media_handle_file_args(const char *const *paths, u32 count) {
    if (!g_media.initialized || !paths || count == 0u) return 0;
    media_undo_begin_group_quiet();
    i32 first_pl_idx = -1;
    int added = media_append_paths_to_playlist(paths, count, 0, 0.0f, 0.0f, &first_pl_idx);
    if (first_pl_idx >= 0) {
        b32 same_active = 0;
        if (!added) {
            os_mutex_lock(g_media.mu);
            if (g_media.play_source == MEDIA_SOURCE_PLAYLIST &&
                g_media.playlist_playing_idx == first_pl_idx &&
                (u32)first_pl_idx < g_media.playlist_count) {
                i32 tid = g_media.playlist[first_pl_idx].track_id;
                if (tid >= 0 && g_media.active_track_id == tid) same_active = 1;
            }
            os_mutex_unlock(g_media.mu);
        }
        if (!same_active) {
            os_mutex_lock(g_media.mu);
            media_stamp_live_playback_on_current_snap_locked();
            os_mutex_unlock(g_media.mu);
        }
        media_play_playlist_row_ex((u32)first_pl_idx, !same_active);
    } else if (added) {
        os_mutex_lock(g_media.mu);
        media_stamp_live_playback_on_current_snap_locked();
        os_mutex_unlock(g_media.mu);
    }
    media_undo_end_group();
    return first_pl_idx >= 0 ? 1 : 0;
}

static void media_rescan_internal(b32 force_reprobe) {
    if (!g_media.initialized || !g_media.view) return;
    MediaScanReq req;
    MemoryZero(&req, sizeof(req));
    req.mode = force_reprobe ? MEDIA_SCAN_RESCAN_FORCE : MEDIA_SCAN_FULL;
    os_mutex_lock(g_media.mu);
    s8_copy_z(s8_from_cstr(g_media.view->music_dir), req.dir, sizeof(req.dir));
    if (req.dir[0] && g_media.scanner) {
        u32 gen = __atomic_add_fetch(&g_media.scan_gen, 1u, __ATOMIC_ACQ_REL);
        req.gen = gen;
        __atomic_store_n(&g_media.queued_scan_gen, gen, __ATOMIC_RELEASE);
        __atomic_store_n(&g_media.view->scan_busy, 1u, __ATOMIC_RELEASE);
        os_worker_submit(g_media.scanner, &req);
    }
    os_mutex_unlock(g_media.mu);
}

void media_rescan(void) {
    media_rescan_internal(1);
}

void media_browse_files(const char *dir_or_prefix, u32 mode) {
    if (!g_media.initialized || !g_media.view) return;
    b32 sf_mode = (mode == MEDIA_BROWSE_SOUNDFONT) ? 1 : 0;
    char raw[MEDIA_PATH_MAX];
    if (dir_or_prefix && dir_or_prefix[0]) {
        media_normalize_input_path(dir_or_prefix, raw, sizeof(raw));
    } else {
        char music_dir_copy[MEDIA_PATH_MAX];
        os_mutex_lock(g_media.mu);
        s8_copy_z(s8_from_cstr(g_media.view->music_dir), music_dir_copy, sizeof(music_dir_copy));
        os_mutex_unlock(g_media.mu);
        if (music_dir_copy[0]) {
            media_normalize_input_path(music_dir_copy, raw, sizeof(raw));
        } else if (!os_music_dir(raw, sizeof(raw))) {
            s8_copy_z(s8_lit("/"), raw, sizeof(raw));
        }
    }
    if (!raw[0]) s8_copy_z(s8_lit("/"), raw, sizeof(raw));

    char scan_dir[MEDIA_PATH_MAX];
    char out_browse_dir[MEDIA_PATH_MAX];
    char prefix[128];
    prefix[0] = '\0';
    b32 valid = 0;

    OsStat st;
    if (sf_mode && os_stat(raw, &st) && st.exists && st.is_file &&
        media_is_soundfont_filename(raw) && media_codec_probe_soundfont(raw)) {
        valid = 1;
        s8_copy_z(s8_from_cstr(raw), out_browse_dir, sizeof(out_browse_dir));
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
        } else {
            s8_copy_z(s8_lit("."), scan_dir, sizeof(scan_dir));
        }
    } else if (os_stat(raw, &st) && st.exists && st.is_dir) {
        s8_copy_z(s8_from_cstr(raw), scan_dir, sizeof(scan_dir));
        s8_copy_z(s8_from_cstr(raw), out_browse_dir, sizeof(out_browse_dir));
        valid = sf_mode ? 0 : 1;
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
        s8_copy_z(s8_from_cstr(scan_dir), out_browse_dir, sizeof(out_browse_dir));
    }

    char names[MEDIA_BROWSE_MAX][128];
    u8 is_dirs[MEDIA_BROWSE_MAX];
    i32 scores[MEDIA_BROWSE_MAX];
    u32 count = 0;
    u32 item_n = 0;
    OsDir *d = os_dir_open(scan_dir);
    if (d) {
        char ename[512];
        OsStat cst;
        usize plen = (usize)cstr_len(prefix);
        u32 dir_entries = 0u;
        while (dir_entries < MEDIA_MAX_DIR_ENTRIES && os_dir_next_stat(d, ename, sizeof(ename), &cst)) {
            dir_entries++;
            if (ename[0] == '.' || !cst.exists) continue;
            if (cst.is_dir) {
                i32 sc = 0;
                if (plen > 0u) {
                    sc = media_cstr_fuzzy_score(ename, prefix);
                    if (sc < 0) continue;
                }
                if (count < MEDIA_BROWSE_MAX) {
                    s8_copy_z(s8_from_cstr(ename), names[count], sizeof(names[count]));
                    is_dirs[count] = 1u;
                    scores[count] = sc;
                    count++;
                }
            } else if (cst.is_file) {
                if (sf_mode) {
                    if (media_is_soundfont_filename(ename)) {
                        item_n++;
                        i32 sc = 0;
                        if (plen > 0u) {
                            sc = media_cstr_fuzzy_score(ename, prefix);
                            if (sc < 0) continue;
                        }
                        if (count < MEDIA_BROWSE_MAX) {
                            s8_copy_z(s8_from_cstr(ename), names[count], sizeof(names[count]));
                            is_dirs[count] = 0u;
                            scores[count] = sc;
                            count++;
                        }
                    }
                } else if (valid && media_detect_audio_format(ename) != MEDIA_FMT_UNKNOWN) {
                    item_n++;
                }
            }
        }
        os_dir_close(d);
    }

    /* Sort: when fuzzy-filtering by prefix, rank highest score first; otherwise dirs first, alphabetical. */
    b32 has_prefix = (prefix[0] != '\0') ? 1 : 0;
    for (u32 i = 1; i < count; ++i) {
        char key[128];
        u8 kdir = is_dirs[i];
        i32 ksc = scores[i];
        s8_copy_z(s8_from_cstr(names[i]), key, sizeof(key));
        u32 j = i;
        while (j > 0) {
            b32 prev_after = 0;
            if (has_prefix && scores[j - 1] != ksc) {
                prev_after = scores[j - 1] < ksc;
            } else if (is_dirs[j - 1] != kdir) {
                prev_after = is_dirs[j - 1] < kdir;
            } else {
                prev_after = media_cstr_cmp_ci(names[j - 1], key) > 0;
            }
            if (!prev_after) break;
            s8_copy_z(s8_from_cstr(names[j - 1]), names[j], sizeof(names[j]));
            is_dirs[j] = is_dirs[j - 1];
            scores[j] = scores[j - 1];
            j--;
        }
        s8_copy_z(s8_from_cstr(key), names[j], sizeof(names[j]));
        is_dirs[j] = kdir;
        scores[j] = ksc;
    }

    os_mutex_lock(g_media.mu);
    MediaView *v = g_media.view;
    v->browse_mode = mode;
    s8_copy_z(s8_from_cstr(out_browse_dir), v->browse_dir, sizeof(v->browse_dir));
    v->browse_valid = valid;
    v->browse_count = count;
    v->browse_audio_count = item_n;
    for (u32 i = 0; i < count; ++i) {
        s8_copy_z(s8_from_cstr(names[i]), v->browse_entries[i], sizeof(v->browse_entries[i]));
        v->browse_entry_is_dir[i] = is_dirs[i];
    }
    v->browse_revision++;
    media_bump_view_rev();
    os_mutex_unlock(g_media.mu);
}

void media_browse_dir(const char *dir_or_prefix) {
    media_browse_files(dir_or_prefix, MEDIA_BROWSE_DIR);
}

void media_verify_presence(void) {
    if (!g_media.initialized || !g_media.verifier || !g_media.view) return;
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
    os_worker_submit(g_media.verifier, &req);
}

void media_poll_presence(int minimized, int focus_gained) {
    __atomic_store_n(&g_media.ui_minimized, minimized ? 1 : 0, __ATOMIC_RELAXED);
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

    b32 active_was_pruned = 0;

    /* 1. Remove missing entries from Playlist (track_id < 0 or pointing to missing TrackItem). */
    u32 pl_w = 0;
    i32 orig_pl_playing = g_media.playlist_playing_idx;
    i32 next_pl_playing = orig_pl_playing;
    for (u32 i = 0; i < g_media.playlist_count; ++i) {
        i32 tid = g_media.playlist[i].track_id;
        b32 is_miss = (tid < 0 || (u32)tid >= g_media.track_count || g_media.tracks[tid].missing) ? 1 : 0;
        if (is_miss) {
            os_mem_free(g_media.playlist[i].relpath);
            if ((i32)i == orig_pl_playing) next_pl_playing = -1;
            else if (orig_pl_playing >= 0 && (i32)i < orig_pl_playing) next_pl_playing--;
            changed = 1;
        } else {
            if (pl_w != i) g_media.playlist[pl_w] = g_media.playlist[i];
            pl_w++;
        }
    }
    g_media.playlist_count = pl_w;
    g_media.playlist_playing_idx = next_pl_playing;

    /* 2. Remove missing pinned external paths from ext_paths. */
    u32 ext_w = 0;
    for (u32 i = 0; i < g_media.ext_count; ++i) {
        const char *ep = g_media.ext_paths[i];
        i32 tid = ep ? media_resolve_track_id_locked(ep, 0ULL, NULL) : -1;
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
    if (g_media.active_track_id >= 0 && (u32)g_media.active_track_id < g_media.track_count &&
        g_media.tracks[g_media.active_track_id].missing) {
        active_was_pruned = 1;
        if (g_media.undo_group_depth == 0) media_stamp_live_playback_on_current_snap_locked();
    }
    u32 tr_w = 0;
    i32 next_active = -1;
    f64 total_sec = 0.0;
    b32 tracks_compacted = 0;
    for (u32 i = 0; i < g_media.track_count; ++i) {
        if (g_media.tracks[i].missing) {
            os_mem_free(g_media.tracks[i].name);
            os_mem_free(g_media.tracks[i].relpath);
            os_mem_free(g_media.tracks[i].wave);
            media_free_track_tags(&g_media.tracks[i]);
            tracks_compacted = 1;
            changed = 1;
        } else {
            if (g_media.active_track_id == (i32)i) next_active = (i32)tr_w;
            total_sec += (f64)g_media.tracks[i].duration_sec;
            if (tr_w != i) g_media.tracks[tr_w] = g_media.tracks[i];
            tr_w++;
        }
    }
    g_media.track_count = tr_w;
    if (tracks_compacted) g_media.tracks_layout_gen++;
    g_media.active_track_id = next_active;
    g_media.library_total_sec = total_sec;

    u8 snap_kind = MEDIA_SNAP_STRUCTURAL;
    if (active_was_pruned) {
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
    }

    if (changed) {
        __atomic_add_fetch(&g_media.scan_gen, 1u, __ATOMIC_ACQ_REL);
        media_rebuild_track_indices_locked();
        media_rebind_playlist_ids_locked();
        media_rebuild_custom_tag_keys_locked();
        media_rebuild_filtered_sorted_locked();
        if (g_media.shuffle) {
            if (g_media.play_source == MEDIA_SOURCE_LIBRARY) {
                media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, media_active_library_filtered_idx_locked(), 1);
            } else if (g_media.play_source == MEDIA_SOURCE_PLAYLIST) {
                media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, g_media.playlist_playing_idx, 1);
            }
        }
        if (cstr_starts_with(g_media.view->error_text, "File not found:") ||
            cstr_starts_with(g_media.view->error_text, "No playable songs")) {
            g_media.view->error_text[0] = '\0';
        }
        media_mark_mutated_locked(snap_kind);
    } else if (g_media.view->error_text[0]) {
        g_media.view->error_text[0] = '\0';
        media_publish_view_locked();
    }
    os_mutex_unlock(g_media.mu);
}

