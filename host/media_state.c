#include "media_internal.h"

/* ---- String & Format Helpers (reusing include/base.h s8 helpers) ---- */
int media_cstr_ends_with_ci(const char *s, const char *suffix) {
    s8 ss = s8_from_cstr(s);
    s8 sf = s8_from_cstr(suffix);
    if (ss.len < sf.len) return 0;
    return s8_eq_nocase(s8_from_parts(ss.data + (ss.len - sf.len), sf.len), sf);
}

int media_cstr_cmp_ci(const char *a, const char *b) {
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

int media_cstr_contains_ci(const char *hay, const char *needle) {
    if (!needle || !*needle) return 1;
    if (!hay || !*hay) return 0;
    return s8_find_nocase(s8_from_cstr(hay), s8_from_cstr(needle)) >= 0;
}

b32 media_path_eq(const char *a, const char *b) {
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

u64 media_path_hash(const char *s) {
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

u8 media_detect_audio_format(const char *name) {
    if (!name || !*name) return MEDIA_FMT_UNKNOWN;
    if (media_cstr_ends_with_ci(name, ".mp3"))  return MEDIA_FMT_MP3;
    if (media_cstr_ends_with_ci(name, ".flac")) return MEDIA_FMT_FLAC;
    if (media_cstr_ends_with_ci(name, ".wav"))  return MEDIA_FMT_WAV;
    if (media_cstr_ends_with_ci(name, ".ogg"))  return MEDIA_FMT_OGG;
    if (media_cstr_ends_with_ci(name, ".pcm") || media_cstr_ends_with_ci(name, ".raw") ||
        media_cstr_ends_with_ci(name, ".f32"))  return MEDIA_FMT_PCM;
    return MEDIA_FMT_UNKNOWN;
}

u64 media_hash_audio_file_fast(const char *path, u64 file_size) {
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

u32 media_next_rng_u32(void) {
    u32 x = g_media.shuffle_rng;
    if (x == 0u) x = 0x51A7F3C9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_media.shuffle_rng = x;
    return x;
}

/* ---- Dynamic Free Helpers ---- */
void media_free_track_array(TrackItem *arr, u32 count) {
    if (!arr) return;
    for (u32 i = 0; i < count; ++i) {
        os_mem_free(arr[i].name);
        os_mem_free(arr[i].relpath);
        os_mem_free(arr[i].wave);
    }
    os_mem_free(arr);
}

void media_free_playlist_entries(PlaylistEntry *arr, u32 count) {
    if (!arr) return;
    for (u32 i = 0; i < count; ++i) os_mem_free(arr[i].relpath);
    os_mem_free(arr);
}

void media_free_crop_entries(CropEntry *arr, u32 count) {
    if (!arr) return;
    for (u32 i = 0; i < count; ++i) os_mem_free(arr[i].relpath);
    os_mem_free(arr);
}

void media_free_undo_snap(MediaUndoSnap *s) {
    if (!s) return;
    media_free_playlist_entries(s->playlist, s->playlist_count);
    media_free_crop_entries(s->crops, s->crop_count);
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

void media_free_track_indices_locked(void) {
    os_mem_free(g_media.rel_ht);
    g_media.rel_ht = NULL;
    g_media.rel_ht_mask = 0u;
    os_mem_free(g_media.hash_ht);
    g_media.hash_ht = NULL;
    g_media.hash_ht_mask = 0u;
}

void media_rebuild_track_indices_locked(void) {
    media_free_track_indices_locked();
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
i32 media_resolve_track_id_locked(const char *relpath, u64 content_hash, char **io_relpath) {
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

void media_sync_track_flags_locked(void) {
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
        i32 tid = media_resolve_track_id_locked(g_media.crops[i].relpath, g_media.crops[i].content_hash, NULL);
        if (tid >= 0 && (u32)tid < g_media.track_count) {
            g_media.tracks[tid].crop_idx = (i32)i;
        }
    }
}

b32 media_path_is_abs(const char *p) {
    if (!p || !p[0]) return 0;
    if (p[0] == '/') return 1;
    if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) &&
        p[1] == ':' && (p[2] == '/' || p[2] == '\\')) return 1;
    return 0;
}

b32 media_format_full_path(const char *root, const char *relpath, char *out, usize cap) {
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

b32 media_relpath_under_root(const char *root, const char *full, char *out_rel, usize out_cap) {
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

const char *media_basename(const char *path) {
    if (!path || !path[0]) return "";
    const char *s1 = cstr_find_last_char(path, '/');
    const char *s2 = cstr_find_last_char(path, '\\');
    const char *sl = (s1 && s2) ? (s1 > s2 ? s1 : s2) : (s1 ? s1 : s2);
    return (sl && sl[1]) ? (sl + 1) : path;
}

void media_free_ext_paths_locked(void) {
    for (u32 i = 0; i < g_media.ext_count; ++i) os_mem_free(g_media.ext_paths[i]);
    os_mem_free(g_media.ext_paths);
    g_media.ext_paths = NULL;
    g_media.ext_count = 0;
    g_media.ext_cap = 0;
}

void media_push_ext_path_locked(const char *abs_path) {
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

void media_remove_ext_path_locked(const char *abs_path) {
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

b32 media_has_ext_path_locked(const char *abs_path) {
    if (!abs_path || !abs_path[0]) return 0;
    for (u32 i = 0; i < g_media.ext_count; ++i) {
        if (g_media.ext_paths[i] && media_path_eq(g_media.ext_paths[i], abs_path)) return 1;
    }
    return 0;
}

void media_rewrite_relpath_refs_locked(const char *old_rel, const char *new_rel, i32 new_tid, b32 new_is_ext) {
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

b32 media_basename_eq(const char *a, const char *b) {
    if (!a || !b) return 0;
    const char *ba = media_basename(a);
    const char *bb = media_basename(b);
    if (!ba[0] || !bb[0]) return 0;
#ifdef _WIN32
    return media_cstr_cmp_ci(ba, bb) == 0;
#else
    return cstr_eq(ba, bb);
#endif
}

/* Heal an existing missing TrackItem in-place if a live file matches by content_hash or (basename + size). */
i32 media_heal_moved_track_locked(const char *rel_or_abs, b32 is_ext, const char *name,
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

    if (t->is_external && old_rel[0]) media_remove_ext_path_locked(old_rel);
    if (is_ext) media_push_ext_path_locked(rel_or_abs);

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
        media_rewrite_relpath_refs_locked(old_rel, rel_or_abs, match, is_ext);
    }
    return match;
}

/* Collapse any missing external TrackItem whose file now exists live inside music_dir (or another live track). */
b32 media_dedupe_missing_external_against_live_locked(void) {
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
            media_remove_ext_path_locked(old_rel);
            media_rewrite_relpath_refs_locked(old_rel, live->relpath, -1, live->is_external ? 1 : 0);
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

void media_ensure_track_hash_locked(u32 tid) {
    if (tid >= g_media.track_count) return;
    TrackItem *t = &g_media.tracks[tid];
    if (t->content_hash != 0ULL || !g_media.view || !t->relpath) return;
    char full[OS_PATH_MAX];
    if (!media_format_full_path(g_media.view->music_dir, t->relpath, full, sizeof(full))) return;
    t->content_hash = media_hash_audio_file_fast(full, t->file_size);
    if (g_media.hash_ht && g_media.hash_ht_mask > 0u && t->content_hash != 0ULL) {
        u32 mask = g_media.hash_ht_mask;
        u32 slot = (u32)(t->content_hash ^ (t->content_hash >> 32)) & mask;
        while (g_media.hash_ht[slot] >= 0) slot = (slot + 1u) & mask;
        g_media.hash_ht[slot] = (i32)tid;
    }
}

CropEntry *media_find_crop_locked(const char *relpath, u64 content_hash) {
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

f32 media_effective_track_duration_locked(u32 tid, f32 *out_cs, f32 *out_ce,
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
        c = media_find_crop_locked(t->relpath, t->content_hash);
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

b32 media_rebind_playlist_ids_locked(void) {
    b32 healed = 0;
    for (u32 i = 0; i < g_media.playlist_count; ++i) {
        char *before = g_media.playlist[i].relpath;
        g_media.playlist[i].track_id = media_resolve_track_id_locked(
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
        i32 tid = media_resolve_track_id_locked(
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
    media_sync_track_flags_locked();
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
    if (cmp == 0) cmp = media_cstr_cmp_ci(a->name, b->name);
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

void media_rebuild_filtered_sorted_locked(void) {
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
        if (!q[0] || media_cstr_contains_ci(g_media.tracks[i].name, q) ||
            media_cstr_contains_ci(g_media.tracks[i].relpath, q)) {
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

i32 media_active_library_filtered_idx_locked(void) {
    if (g_media.active_track_id < 0) return -1;
    for (u32 i = 0; i < g_media.filtered_count; ++i) {
        if (g_media.filtered[i] == (u32)g_media.active_track_id) return (i32)i;
    }
    return -1;
}

/* ---- Dynamic No-Repeat Shuffle Bag (supports both Playlist and Library) ----
 * anchor_first=1: places ref_idx at slot 0 (currently playing track; Next visits 1..n-1).
 * anchor_first=0: excludes ref_idx from slot 0 (fresh bag wrap; avoids back-to-back repeat). */
void media_rebuild_shuffle_bag_locked(u32 source, i32 ref_idx, b32 anchor_first) {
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
        u32 j = media_next_rng_u32() % (i + 1u);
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
void media_persist_state_locked(void) {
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
    out_fmt(&out, "opt\t%u\t%d\t%.3f\t%d\t%u\t%d\t%.1f\t%d\t%d\n",
            g_media.loop_mode, g_media.shuffle ? 1 : 0, (f64)g_media.volume,
            g_media.muted ? 1 : 0, g_media.sort_col, g_media.sort_desc ? 1 : 0,
            (f64)(g_media.font_px > 0.0f ? g_media.font_px : 14.0f),
            g_media.theme_id, g_media.normalize ? 1 : 0);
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

u64 media_parse_hex_u64(s8 tok) {
    u64 v = 0;
    return s8_parse_hex64(tok, &v) ? v : 0ULL;
}

f32 media_parse_f32_s8(s8 tok) {
    f64 v = 0.0;
    return s8_parse_f64(tok, &v) ? (f32)v : 0.0f;
}

void media_push_playlist_entry_locked(const char *relpath, u64 hash, i32 tid) {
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

void media_upsert_crop_entry_locked(const char *relpath, u64 hash, f32 cs, f32 ce, u8 cleared) {
    if (!relpath || !relpath[0]) return;
    CropEntry *ex = media_find_crop_locked(relpath, hash);
    if (ex) {
        ex->crop_start_sec = cs;
        ex->crop_end_sec = ce;
        ex->cleared = cleared;
        if (hash) ex->content_hash = hash;
        i32 tid = media_resolve_track_id_locked(ex->relpath, ex->content_hash, NULL);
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
    i32 tid = media_resolve_track_id_locked(relpath, hash, NULL);
    if (tid >= 0 && (u32)tid < g_media.track_count) {
        g_media.tracks[tid].crop_idx = (i32)idx;
    }
}

void media_load_persisted_state_locked(char *out_saved_dir, usize saved_dir_cap) {
    if (out_saved_dir && saved_dir_cap > 0) out_saved_dir[0] = '\0';
    const char *app = g_media.app_name[0] ? g_media.app_name : "musicplayer";
    char dir[OS_PATH_MAX], path[OS_PATH_MAX];
    if (!os_app_data_dir(app, dir, sizeof(dir))) return;
    if (cstr_fmt(path, sizeof(path), "%s/state.ini", dir) >= sizeof(path)) return;
    usize bytes = 0;
    u8 *data = os_file_read_alloc(path, MB(16), &bytes);
    if (!data) return;

    media_free_playlist_entries(g_media.playlist, g_media.playlist_count);
    g_media.playlist = NULL;
    g_media.playlist_count = g_media.playlist_cap = 0;
    media_free_crop_entries(g_media.crops, g_media.crop_count);
    g_media.crops = NULL;
    g_media.crop_count = g_media.crop_cap = 0;
    media_free_ext_paths_locked();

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
                media_push_ext_path_locked(ep);
            }
        } else if (s8_eq(c0.head, s8_lit("opt"))) {
            s8 r = c0.tail;
            s8_cut_result t1 = s8_cut(r, '\t');
            s8_cut_result t2 = s8_cut(t1.tail, '\t');
            s8_cut_result t3 = s8_cut(t2.tail, '\t');
            s8_cut_result t4 = s8_cut(t3.tail, '\t');
            s8_cut_result t5 = s8_cut(t4.tail, '\t');
            s8_cut_result t6 = t5.ok ? s8_cut(t5.tail, '\t') : (s8_cut_result){0};
            s8_cut_result t7 = t6.ok ? s8_cut(t6.tail, '\t') : (s8_cut_result){0};
            s8_cut_result t8 = t7.ok ? s8_cut(t7.tail, '\t') : (s8_cut_result){0};
            i64 lm = 0, sh = 0, mt = 0, sc = MEDIA_SORT_CREATED, sd = 1, th = 0, nm = 0;
            if (s8_parse_i64(t1.head, &lm)) g_media.loop_mode = (u32)Clamp(0, (i32)lm, 2);
            if (s8_parse_i64(t2.head, &sh)) g_media.shuffle = sh ? 1 : 0;
            g_media.volume = Clamp(0.0f, media_parse_f32_s8(t3.head), 1.0f);
            if (s8_parse_i64(t4.head, &mt)) g_media.muted = mt ? 1 : 0;
            if (t5.ok && s8_parse_i64(t5.head, &sc)) g_media.sort_col = (u32)Clamp(0, (i32)sc, 3);
            if (t6.ok) {
                if (s8_parse_i64(t6.head, &sd)) g_media.sort_desc = sd ? 1 : 0;
                if (t7.ok) {
                    f32 fp = media_parse_f32_s8(t7.head);
                    if (fp >= 10.0f && fp <= 28.0f) g_media.font_px = fp;
                    if (t8.ok) {
                        if (s8_parse_i64(t8.head, &th)) g_media.theme_id = Clamp(0, (i32)th, 64);
                        if (s8_parse_i64(t8.tail, &nm)) g_media.normalize = nm ? 1 : 0;
                    } else if (s8_parse_i64(t7.tail, &th)) {
                        g_media.theme_id = Clamp(0, (i32)th, 64);
                    }
                } else {
                    f32 fp = media_parse_f32_s8(t6.tail);
                    if (fp >= 10.0f && fp <= 28.0f) g_media.font_px = fp;
                }
            } else if (t5.ok && s8_parse_i64(t5.tail, &sd)) {
                g_media.sort_desc = sd ? 1 : 0;
            }
        } else if (s8_eq(c0.head, s8_lit("pl"))) {
            s8_cut_result c1 = s8_cut(c0.tail, '\t');
            if (c1.ok && c1.tail.len > 0) {
                char rel[OS_PATH_MAX];
                s8_copy_z(c1.tail, rel, sizeof(rel));
                u64 h = media_parse_hex_u64(c1.head);
                media_push_playlist_entry_locked(rel, h, -1);
            }
        } else if (s8_eq(c0.head, s8_lit("crop"))) {
            s8_cut_result c1 = s8_cut(c0.tail, '\t');
            s8_cut_result c2 = s8_cut(c1.tail, '\t');
            s8_cut_result c3 = s8_cut(c2.tail, '\t');
            if (c1.ok && c2.ok && c3.ok && c3.tail.len > 0) {
                char rel[OS_PATH_MAX];
                s8_copy_z(c3.tail, rel, sizeof(rel));
                u64 h = media_parse_hex_u64(c1.head);
                f32 cs = media_parse_f32_s8(c2.head);
                f32 ce = media_parse_f32_s8(c3.head);
                u8 cleared = (cs <= 0.01f && ce <= 0.01f) ? 1u : 0u;
                media_upsert_crop_entry_locked(rel, h, cs, ce, cleared);
            }
        } else if (s8_eq(c0.head, s8_lit("nocrop"))) {
            s8_cut_result c1 = s8_cut(c0.tail, '\t');
            if (c1.ok && c1.tail.len > 0) {
                char rel[OS_PATH_MAX];
                s8_copy_z(c1.tail, rel, sizeof(rel));
                u64 h = media_parse_hex_u64(c1.head);
                media_upsert_crop_entry_locked(rel, h, 0.0f, 0.0f, 1u);
            }
        }
    }
    os_mem_free(data);
    g_media.state_loaded = 1;
}

/* ---- Dynamic Undo Stack (synced with AppState.media_undo_cursor) ---- */
void media_stamp_live_playback_on_current_snap_locked(void) {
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

void media_record_undo_point_locked(u8 snap_kind) {
    /* Truncate any redo tail above undo_cursor. */
    i32 next_seq = (g_media.undo_cursor >= 0 && g_media.undo_cursor < g_media.undo_count)
        ? (g_media.undo_snaps[g_media.undo_cursor].seq_id + 1) : 0;
    for (i32 i = g_media.undo_cursor + 1; i < g_media.undo_count; ++i) {
        media_free_undo_snap(&g_media.undo_snaps[i]);
    }
    g_media.undo_count = g_media.undo_cursor + 1;
    if (g_media.undo_count >= MEDIA_UNDO_MAX_HIST) {
        media_free_undo_snap(&g_media.undo_snaps[0]);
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

void media_init_undo_baseline_locked(void) {
    for (i32 i = 0; i < g_media.undo_count; ++i) media_free_undo_snap(&g_media.undo_snaps[i]);
    g_media.undo_count = 0;
    g_media.undo_cursor = -1;
    media_record_undo_point_locked(MEDIA_SNAP_STRUCTURAL);
}

void media_restore_undo_snap_locked(i32 idx) {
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
    media_free_playlist_entries(g_media.playlist, g_media.playlist_count);
    g_media.playlist = NULL;
    g_media.playlist_count = g_media.playlist_cap = 0;
    for (u32 i = 0; i < s->playlist_count; ++i) {
        media_push_playlist_entry_locked(s->playlist[i].relpath, s->playlist[i].content_hash, s->playlist[i].track_id);
    }
    media_free_crop_entries(g_media.crops, g_media.crop_count);
    g_media.crops = NULL;
    g_media.crop_count = g_media.crop_cap = 0;
    for (u32 i = 0; i < s->crop_count; ++i) {
        media_upsert_crop_entry_locked(s->crops[i].relpath, s->crops[i].content_hash,
                                 s->crops[i].crop_start_sec, s->crops[i].crop_end_sec,
                                 s->crops[i].cleared);
    }
    media_free_ext_paths_locked();
    for (u32 i = 0; i < s->ext_count; ++i) {
        if (s->ext_paths[i] && s->ext_paths[i][0]) media_push_ext_path_locked(s->ext_paths[i]);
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
            if (t->is_external && !media_has_ext_path_locked(t->relpath)) {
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
            if (media_resolve_track_id_locked(ep, 0ULL, NULL) >= 0) continue;
            u8 fmt = media_detect_audio_format(ep);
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
                t->content_hash = media_hash_audio_file_fast(ep, est.size);
                g_media.library_total_sec += (f64)d;
            } else {
                t->missing = 1u;
                t->sample_rate = 48000u;
            }
            tracks_changed = 1;
        }
        if (tracks_changed) {
            media_rebuild_track_indices_locked();
            media_rebuild_filtered_sorted_locked();
        }
    }
    g_media.undo_cursor = idx;
    g_media.eof_advanced = 0;
    media_rebind_playlist_ids_locked();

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
        i32 tid = media_resolve_track_id_locked(s->active_relpath, s->active_hash, NULL);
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
                media_effective_track_duration_locked((u32)tid, &cs, &ce, NULL, &is_auto);
                media_apply_crop_cmd_locked(cs, ce, is_auto);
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
                media_queue_open_track_locked((u32)tid, use_src, use_pl_idx, s->position_sec);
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
        media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_LIBRARY, media_active_library_filtered_idx_locked(), 1);
    } else {
        media_rebuild_shuffle_bag_locked(MEDIA_SOURCE_PLAYLIST, g_media.playlist_playing_idx, 1);
    }
    media_persist_state_locked();
    if (dir_changed && g_media.scanner) {
        MediaScanReq sreq;
        MemoryZero(&sreq, sizeof(sreq));
        sreq.mode = MEDIA_SCAN_FULL;
        s8_copy_z(s8_from_cstr(s->music_dir), sreq.dir, sizeof(sreq.dir));
        os_worker_submit(g_media.scanner, &sreq);
    }
}

void media_meta_cache_free(MetaCache *mc) {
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

const MetaCacheEntry *media_meta_cache_find(const MetaCache *mc, const char *relpath, u64 rh,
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

void media_meta_cache_load(MetaCache *mc, const char *app_name, const char *root) {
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
            f32 dur = media_parse_f32_s8(c2.head);
            s8_parse_i64(c3.head, &rate);
            u64 chash = media_parse_hex_u64(c4.head);
            char rel[OS_PATH_MAX];
            s8_copy_z(c4.tail, rel, sizeof(rel));
            meta_cache_push(mc, rel, (u64)fsz, mtime, dur, (u32)(rate > 0 ? rate : 48000), chash);
        }
        meta_cache_rebuild_ht(mc);
    }
    os_mem_free(data);
}

void media_meta_cache_save_text(const char *app_name, const char *data, usize len) {
    if (!data || len == 0) return;
    const char *app = (app_name && app_name[0]) ? app_name : "musicplayer";
    char dir[OS_PATH_MAX];
    char path[OS_PATH_MAX];
    if (!os_app_data_dir(app, dir, sizeof(dir))) return;
    if (cstr_fmt(path, sizeof(path), "%s/meta.tsv", dir) >= sizeof(path)) return;
    os_file_write_atomic(path, data, len);
}

void media_normalize_input_path(const char *src, char *dst, usize cap) {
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

b32 media_playlist_has_track_locked(i32 tid, const char *rel) {
    for (u32 i = 0; i < g_media.playlist_count; ++i) {
        if (tid >= 0 && g_media.playlist[i].track_id == tid) return 1;
        if (rel && rel[0] && g_media.playlist[i].relpath && media_path_eq(g_media.playlist[i].relpath, rel)) return 1;
    }
    return 0;
}

void media_mark_mutated_locked(u8 snap_kind) {
    if (g_media.undo_group_depth > 0) {
        g_media.undo_group_dirty = 1;
        if (snap_kind == MEDIA_SNAP_PLAYBACK) g_media.undo_group_snap_kind = MEDIA_SNAP_PLAYBACK;
        media_publish_view_locked();
    } else {
        media_record_undo_point_locked(snap_kind);
        media_persist_state_locked();
        media_publish_view_locked();
    }
}

