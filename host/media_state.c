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
    if (media_cstr_ends_with_ci(name, ".ogg") || media_cstr_ends_with_ci(name, ".oga")) return MEDIA_FMT_OGG;
    if (media_cstr_ends_with_ci(name, ".opus")) return MEDIA_FMT_OPUS;
    if (media_cstr_ends_with_ci(name, ".m4a") || media_cstr_ends_with_ci(name, ".mp4")) return MEDIA_FMT_MP4;
    if (media_cstr_ends_with_ci(name, ".webm") || media_cstr_ends_with_ci(name, ".weba") ||
        media_cstr_ends_with_ci(name, ".mka"))  return MEDIA_FMT_WEBM;
    if (media_cstr_ends_with_ci(name, ".mid") || media_cstr_ends_with_ci(name, ".midi")) return MEDIA_FMT_MIDI;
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

/* ---- Tag & Column Helpers ---- */
void media_free_track_tags(TrackItem *t) {
    if (!t) return;
    os_mem_free(t->artist);
    os_mem_free(t->album);
    os_mem_free(t->title);
    os_mem_free(t->genre);
    os_mem_free(t->extra_tags);
    t->artist = NULL;
    t->album = NULL;
    t->title = NULL;
    t->genre = NULL;
    t->extra_tags = NULL;
    t->year = 0u;
}

void media_apply_track_tags(TrackItem *t, const MediaCodecTags *tags) {
    if (!t) return;
    media_free_track_tags(t);
    if (!tags) return;
    if (tags->artist[0])     t->artist     = os_strdup(tags->artist);
    if (tags->album[0])      t->album      = os_strdup(tags->album);
    if (tags->title[0])      t->title      = os_strdup(tags->title);
    if (tags->genre[0])      t->genre      = os_strdup(tags->genre);
    if (tags->extra_tags[0]) t->extra_tags = os_strdup(tags->extra_tags);
    t->year = tags->year;
}

void media_copy_track_tags(TrackItem *dst, const TrackItem *src) {
    if (!dst) return;
    media_free_track_tags(dst);
    if (!src) return;
    if (src->artist && src->artist[0])         dst->artist     = os_strdup(src->artist);
    if (src->album && src->album[0])           dst->album      = os_strdup(src->album);
    if (src->title && src->title[0])           dst->title      = os_strdup(src->title);
    if (src->genre && src->genre[0])           dst->genre      = os_strdup(src->genre);
    if (src->extra_tags && src->extra_tags[0]) dst->extra_tags = os_strdup(src->extra_tags);
    dst->year = src->year;
}

b32 media_extra_tag_lookup(const char *extra_tags, const char *key, char *out, usize cap) {
    if (out && cap > 0u) out[0] = '\0';
    if (!extra_tags || !extra_tags[0] || !key || !key[0]) return 0;
    usize klen = (usize)cstr_len(key);
    const char *p = extra_tags;
    while (*p) {
        const char *sep = cstr_find_char(p, '\x1f');
        const char *end = sep ? sep : (p + cstr_len(p));
        const char *eq = cstr_find_char(p, '=');
        if (eq && eq < end && (usize)(eq - p) == klen) {
            b32 eq_ci = 1;
            for (usize i = 0u; i < klen; ++i) {
                if (ascii_lower((u8)p[i]) != ascii_lower((u8)key[i])) {
                    eq_ci = 0;
                    break;
                }
            }
            if (eq_ci) {
                const char *vstart = eq + 1;
                usize vlen = (usize)(end - vstart);
                if (out && cap > 0u) {
                    usize copy = (vlen < cap - 1u) ? vlen : (cap - 1u);
                    if (copy > 0u) MemoryCopy(out, vstart, copy);
                    out[copy] = '\0';
                }
                return vlen > 0u ? 1 : 0;
            }
        }
        if (!sep) break;
        p = sep + 1;
    }
    return 0;
}

void media_rebuild_custom_tag_keys_locked(void) {
    typedef struct {
        char key[MEDIA_CUSTOM_KEY_MAX];
        u32  count;
    } KeyCount;
    enum { KEY_TALLY_MAX = 64 };
    KeyCount tally[KEY_TALLY_MAX];
    u32 nkeys = 0u;

    for (u32 i = 0u; i < g_media.track_count; ++i) {
        const char *ex = g_media.tracks[i].extra_tags;
        if (!ex || !ex[0]) continue;
        const char *p = ex;
        while (*p) {
            const char *sep = cstr_find_char(p, '\x1f');
            const char *end = sep ? sep : (p + cstr_len(p));
            const char *eq = cstr_find_char(p, '=');
            if (eq && eq > p && eq < end) {
                usize klen = (usize)(eq - p);
                if (klen > 0u && klen < MEDIA_CUSTOM_KEY_MAX) {
                    char kbuf[MEDIA_CUSTOM_KEY_MAX];
                    MemoryCopy(kbuf, p, klen);
                    kbuf[klen] = '\0';
                    i32 hit = -1;
                    for (u32 k = 0u; k < nkeys; ++k) {
                        if (cstr_eq(tally[k].key, kbuf)) {
                            hit = (i32)k;
                            break;
                        }
                    }
                    if (hit >= 0) {
                        tally[hit].count++;
                    } else if (nkeys < KEY_TALLY_MAX) {
                        s8_copy_z(s8_from_cstr(kbuf), tally[nkeys].key, sizeof(tally[nkeys].key));
                        tally[nkeys].count = 1u;
                        nkeys++;
                    }
                }
            }
            if (!sep) break;
            p = sep + 1;
        }
    }

    /* Insertion-sort keys by frequency desc, then alphabetical asc. */
    for (u32 i = 1u; i < nkeys; ++i) {
        KeyCount cur = tally[i];
        u32 j = i;
        while (j > 0u &&
               (tally[j - 1u].count < cur.count ||
                (tally[j - 1u].count == cur.count && media_cstr_cmp_ci(tally[j - 1u].key, cur.key) > 0))) {
            tally[j] = tally[j - 1u];
            j--;
        }
        tally[j] = cur;
    }

    u32 out_n = Min(nkeys, (u32)MEDIA_CUSTOM_KEYS_CAP);
    g_media.custom_tag_key_count = out_n;
    for (u32 i = 0u; i < out_n; ++i) {
        s8_copy_z(s8_from_cstr(tally[i].key), g_media.custom_tag_keys[i], sizeof(g_media.custom_tag_keys[i]));
    }
    for (u32 i = out_n; i < (u32)MEDIA_CUSTOM_KEYS_CAP; ++i) {
        g_media.custom_tag_keys[i][0] = '\0';
    }
}

void media_init_default_columns_locked(void) {
    g_media.col_mask = MEDIA_COL_DEFAULT;
    g_media.col_date_mode = 0;
    g_media.custom_col_key[0] = '\0';
    g_media.col_widths[MEDIA_COL_IDX_PL_LEN] = 64.0f;
    g_media.col_widths[MEDIA_COL_IDX_ARTIST] = 136.0f;
    g_media.col_widths[MEDIA_COL_IDX_ALBUM]  = 144.0f;
    g_media.col_widths[MEDIA_COL_IDX_TITLE]  = 160.0f;
    g_media.col_widths[MEDIA_COL_IDX_GENRE]  = 96.0f;
    g_media.col_widths[MEDIA_COL_IDX_YEAR]   = 56.0f;
    g_media.col_widths[MEDIA_COL_IDX_LENGTH] = 70.0f;
    g_media.col_widths[MEDIA_COL_IDX_DATE]     = 114.0f;
    g_media.col_widths[MEDIA_COL_IDX_CUSTOM]   = 110.0f;
    g_media.col_widths[MEDIA_COL_IDX_TAG_NAME] = 160.0f;
}

/* ---- Dynamic Free Helpers ---- */
void media_free_track_array(TrackItem *arr, u32 count) {
    if (!arr) return;
    for (u32 i = 0; i < count; ++i) {
        os_mem_free(arr[i].name);
        os_mem_free(arr[i].relpath);
        os_mem_free(arr[i].wave);
        media_free_track_tags(&arr[i]);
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
    media_free_sf_user_entries(s->sf_users, s->sf_user_count);
    media_free_sf_hidden(s->sf_hidden, s->sf_hidden_count);
    media_free_sf_overrides(s->sf_overrides, s->sf_override_count);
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
    if (n == 0u || n >= 0x20000000u) return;
    u32 cap = 64u;
    while (cap < n * 2u && cap < 0x40000000u) cap *= 2u;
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
    g_media.rel_ht = rht;
    g_media.rel_ht_mask = cap - 1u;
    g_media.hash_ht = hht;
    g_media.hash_ht_mask = cap - 1u;
    for (u32 i = 0; i < n; ++i) media_index_track_locked(i);
}

static void insert_track_slot(i32 *table, u32 mask, u64 hash, u32 id) {
    if (!hash) return;
    u32 slot = (u32)(hash ^ (hash >> 32)) & mask;
    for (u32 probe = 0; probe <= mask; ++probe) {
        if (table[slot] < 0) {
            table[slot] = (i32)id;
            return;
        }
        slot = (slot + 1u) & mask;
    }
}

void media_index_track_locked(u32 id) {
    TrackItem *t = &g_media.tracks[id];
    if (!t->relpath_hash && t->relpath) t->relpath_hash = media_path_hash(t->relpath);
    insert_track_slot(g_media.rel_ht, g_media.rel_ht_mask, t->relpath_hash, id);
    insert_track_slot(g_media.hash_ht, g_media.hash_ht_mask, t->content_hash, id);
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
    if (p[0] == '\\' && p[1] == '\\') return 1; /* UNC path */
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
    if (root[rlen - 1] == '/' || root[rlen - 1] == '\\') {
        return cstr_fmt(out, cap, "%s%s", root, relpath) < cap;
    }
    return cstr_fmt(out, cap, "%s/%s", root, relpath) < cap;
}

b32 media_relpath_under_root(const char *root, const char *full, char *out_rel, usize out_cap) {
    if (!root || !root[0] || !full || !full[0] || !out_rel || out_cap == 0) return 0;
    usize rlen = (usize)cstr_len(root);
    while (rlen > 1 && (root[rlen - 1] == '/' || root[rlen - 1] == '\\')) {
        if (rlen == 3 && root[1] == ':') break; /* preserve Windows drive root like C:/ */
        rlen--;
    }
    if (rlen == 1 && (root[0] == '/' || root[0] == '\\')) {
        if ((full[0] != '/' && full[0] != '\\') || !full[1]) return 0;
        s8_copy_z(s8_from_cstr(full + 1), out_rel, out_cap);
        return 1;
    }
    usize flen = (usize)cstr_len(full);
    b32 root_has_sep = (rlen == 3 && root[1] == ':' && (root[2] == '/' || root[2] == '\\'));
    usize cmp_len = rlen;
    if (root_has_sep) {
        if (flen <= rlen) return 0;
    } else {
        if (flen <= rlen + 1) return 0;
        if (full[rlen] != '/' && full[rlen] != '\\') return 0;
    }
#ifdef _WIN32
    for (usize i = 0; i < cmp_len; ++i) {
        u8 cr = (u8)root[i];
        u8 cf = (u8)full[i];
        if (cr == '\\') cr = '/';
        if (cf == '\\') cf = '/';
        if (ascii_lower(cr) != ascii_lower(cf)) return 0;
    }
#else
    for (usize i = 0; i < cmp_len; ++i) {
        u8 cr = (u8)root[i];
        u8 cf = (u8)full[i];
        if (cr == '\\') cr = '/';
        if (cf == '\\') cf = '/';
        if (cr != cf) return 0;
    }
#endif
    const char *rel_start = root_has_sep ? (full + rlen) : (full + rlen + 1);
    s8_copy_z(s8_from_cstr(rel_start), out_rel, out_cap);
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

void media_rewrite_track_identity_locked(const char *old_rel, const char *new_rel,
                                         u64 old_hash, u64 new_hash,
                                         i32 new_tid, b32 new_is_ext) {
    if (!old_rel || !old_rel[0]) return;
    const char *dst_rel = (new_rel && new_rel[0]) ? new_rel : old_rel;
    b32 path_changed = !cstr_eq(old_rel, dst_rel) ? 1 : 0;
    b32 hash_changed = (new_hash != 0ULL && new_hash != old_hash) ? 1 : 0;
    if (!path_changed && !hash_changed) return;

    for (u32 i = 0; i < g_media.playlist_count; ++i) {
        if (g_media.playlist[i].relpath && media_path_eq(g_media.playlist[i].relpath, old_rel)) {
            if (path_changed) {
                char *dup = os_strdup(dst_rel);
                if (dup) {
                    os_mem_free(g_media.playlist[i].relpath);
                    g_media.playlist[i].relpath = dup;
                }
            }
            if (hash_changed) g_media.playlist[i].content_hash = new_hash;
            if (new_tid >= 0) g_media.playlist[i].track_id = new_tid;
        }
    }
    for (u32 i = 0; i < g_media.crop_count; ++i) {
        if (g_media.crops[i].relpath && media_path_eq(g_media.crops[i].relpath, old_rel)) {
            if (path_changed) {
                char *dup = os_strdup(dst_rel);
                if (dup) {
                    os_mem_free(g_media.crops[i].relpath);
                    g_media.crops[i].relpath = dup;
                }
            }
            if (hash_changed) g_media.crops[i].content_hash = new_hash;
        }
    }
    media_sf_rewrite_track_identity_locked(old_rel, dst_rel, old_hash, new_hash);

    if (g_media.view && g_media.view->has_track) {
        b32 is_active = ((new_tid >= 0 && g_media.active_track_id == new_tid) ||
                         (g_media.view->track_relpath[0] &&
                          media_path_eq(g_media.view->track_relpath, old_rel))) ? 1 : 0;
        if (is_active) {
            if (path_changed) {
                s8_copy_z(s8_from_cstr(dst_rel), g_media.view->track_relpath, sizeof(g_media.view->track_relpath));
                const char *bn = media_basename(dst_rel);
                s8_copy_z(s8_from_cstr(bn && bn[0] ? bn : dst_rel),
                          g_media.view->track_name, sizeof(g_media.view->track_name));
            }
            if (hash_changed) {
                g_media.view->track_hash = new_hash;
                if (g_media.view->wave_ready && g_media.view->wave_track_hash == old_hash) {
                    g_media.view->wave_track_hash = new_hash;
                }
            }
        }
    }

    for (i32 u = 0; u < g_media.undo_count; ++u) {
        MediaUndoSnap *s = &g_media.undo_snaps[u];
        for (u32 i = 0; i < s->playlist_count; ++i) {
            if (s->playlist[i].relpath && media_path_eq(s->playlist[i].relpath, old_rel)) {
                if (path_changed) {
                    char *dup = os_strdup(dst_rel);
                    if (dup) {
                        os_mem_free(s->playlist[i].relpath);
                        s->playlist[i].relpath = dup;
                    }
                }
                if (hash_changed) s->playlist[i].content_hash = new_hash;
                if (new_tid >= 0) s->playlist[i].track_id = new_tid;
            }
        }
        for (u32 i = 0; i < s->crop_count; ++i) {
            if (s->crops[i].relpath && media_path_eq(s->crops[i].relpath, old_rel)) {
                if (path_changed) {
                    char *dup = os_strdup(dst_rel);
                    if (dup) {
                        os_mem_free(s->crops[i].relpath);
                        s->crops[i].relpath = dup;
                    }
                }
                if (hash_changed) s->crops[i].content_hash = new_hash;
            }
        }
        for (u32 i = 0; i < s->sf_override_count; ++i) {
            if (s->sf_overrides[i].relpath && media_path_eq(s->sf_overrides[i].relpath, old_rel)) {
                if (path_changed) {
                    char *dup = os_strdup(dst_rel);
                    if (dup) {
                        os_mem_free(s->sf_overrides[i].relpath);
                        s->sf_overrides[i].relpath = dup;
                    }
                }
                if (hash_changed) s->sf_overrides[i].content_hash = new_hash;
            }
        }
        if (s->active_relpath[0] && media_path_eq(s->active_relpath, old_rel)) {
            if (path_changed) {
                s8_copy_z(s8_from_cstr(dst_rel), s->active_relpath, sizeof(s->active_relpath));
            }
            if (hash_changed) s->active_hash = new_hash;
        }
        if (path_changed) {
            u32 ew = 0;
            for (u32 i = 0; i < s->ext_count; ++i) {
                if (s->ext_paths[i] && media_path_eq(s->ext_paths[i], old_rel)) {
                    os_mem_free(s->ext_paths[i]);
                    if (new_is_ext) {
                        char *dup = os_strdup(dst_rel);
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
}

void media_rewrite_relpath_refs_locked(const char *old_rel, const char *new_rel, i32 new_tid, b32 new_is_ext) {
    media_rewrite_track_identity_locked(old_rel, new_rel, 0ULL, 0ULL, new_tid, new_is_ext);
}

static b32 media_same_parent_dir(const char *a, const char *b) {
    if (!a || !b) return 0;
    const char *sa1 = cstr_find_last_char(a, '/');
    const char *sa2 = cstr_find_last_char(a, '\\');
    const char *sa = (sa1 && sa2) ? (sa1 > sa2 ? sa1 : sa2) : (sa1 ? sa1 : sa2);
    const char *sb1 = cstr_find_last_char(b, '/');
    const char *sb2 = cstr_find_last_char(b, '\\');
    const char *sb = (sb1 && sb2) ? (sb1 > sb2 ? sb1 : sb2) : (sb1 ? sb1 : sb2);
    usize la = sa ? (usize)(sa - a) : 0u;
    usize lb = sb ? (usize)(sb - b) : 0u;
    if (la != lb) return 0;
    if (la == 0u) return 1;
    for (usize i = 0; i < la; ++i) {
        u8 ca = (u8)a[i];
        u8 cb = (u8)b[i];
        if (ca == '\\') ca = '/';
        if (cb == '\\') cb = '/';
#ifdef _WIN32
        if (ascii_lower(ca) != ascii_lower(cb)) return 0;
#else
        if (ca != cb) return 0;
#endif
    }
    return 1;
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

/* Heal an existing missing TrackItem in-place if a live file matches by:
 *   0) exact (dev, ino) (survives simultaneous rename + in-place tag edits on POSIX)
 *   1) exact content_hash (survives rename & move across directories)
 *   2) same basename + compatible size (survives move without rename)
 *   3) unique missing track with same format + exact file_size (before Phase 2 hashed it)
 *   4) unique missing track in same parent dir with same format + duration within 0.15s +
 *      size delta <= 256 KiB (survives atomic tag-editor write+rename that alters hash/size) */
i32 media_heal_moved_track_locked(const char *rel_or_abs, b32 is_ext, const char *name,
                                  u64 file_size, i64 ctime_sec, i64 mtime_sec, i64 mtime_nsec,
                                  u64 dev, u64 ino,
                                  f32 dur, u32 rate, u64 hash, u8 fmt,
                                  const MediaCodecTags *tags) {
    if (!rel_or_abs || !rel_or_abs[0]) return -1;
    i32 match = -1;
    if (dev != 0ULL || ino != 0ULL) {
        for (u32 i = 0; i < g_media.track_count; ++i) {
            const TrackItem *t = &g_media.tracks[i];
            if (t->missing && (t->dev != 0ULL || t->ino != 0ULL) &&
                t->dev == dev && t->ino == ino) {
                match = (i32)i;
                break;
            }
        }
    }
    if (match < 0 && hash != 0ULL) {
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
    if (match < 0 && file_size > 0ULL) {
        i32 cand = -1;
        u32 hits = 0u;
        for (u32 i = 0; i < g_media.track_count; ++i) {
            const TrackItem *t = &g_media.tracks[i];
            if (!t->missing || t->format != fmt || t->file_size != file_size) continue;
            if (dur > 0.1f && t->duration_sec > 0.1f) {
                f32 dd = t->duration_sec - dur;
                if (dd < -0.15f || dd > 0.15f) continue;
            }
            cand = (i32)i;
            hits++;
        }
        if (hits == 1u) match = cand;
    }
    if (match < 0 && dur > 0.1f && file_size > 0ULL) {
        i32 cand = -1;
        u32 hits = 0u;
        for (u32 i = 0; i < g_media.track_count; ++i) {
            const TrackItem *t = &g_media.tracks[i];
            if (!t->missing || !t->relpath || t->format != fmt) continue;
            if (!media_same_parent_dir(t->relpath, rel_or_abs)) continue;
            if (t->duration_sec <= 0.1f) continue;
            f32 dd = t->duration_sec - dur;
            if (dd < -0.15f || dd > 0.15f) continue;
            u64 sdiff = (t->file_size >= file_size) ? (t->file_size - file_size) : (file_size - t->file_size);
            if (sdiff > 262144ULL) continue;
            cand = (i32)i;
            hits++;
        }
        if (hits == 1u) match = cand;
    }
    if (match < 0) return -1;

    TrackItem *t = &g_media.tracks[match];
    char old_rel[MEDIA_PATH_MAX];
    s8_copy_z(s8_from_cstr(t->relpath ? t->relpath : ""), old_rel, sizeof(old_rel));
    u64 old_hash = t->content_hash;

    if (t->is_external && old_rel[0]) media_remove_ext_path_locked(old_rel);
    if (is_ext) media_push_ext_path_locked(rel_or_abs);

    f32 old_dur = t->duration_sec;
    char *dup_name = os_strdup(name && name[0] ? name : media_basename(rel_or_abs));
    char *dup_rel = os_strdup(rel_or_abs);
    if (dup_name) {
        os_mem_free(t->name);
        t->name = dup_name;
    }
    if (dup_rel) {
        os_mem_free(t->relpath);
        t->relpath = dup_rel;
    }
    t->relpath_hash = media_path_hash(rel_or_abs);
    t->is_external = is_ext ? 1u : 0u;
    t->missing = 0u;
    t->format = fmt;
    t->file_size = file_size;
    t->created_sec = ctime_sec > 0 ? ctime_sec : mtime_sec;
    t->modified_sec = mtime_sec;
    t->modified_nsec = mtime_nsec;
    if (dev != 0ULL || ino != 0ULL) {
        t->dev = dev;
        t->ino = ino;
    }
    if (dur > 0.0f) {
        g_media.library_total_sec += (f64)(dur - old_dur);
        if (g_media.library_total_sec < 0.0) g_media.library_total_sec = 0.0;
        t->duration_sec = dur;
        if (g_media.active_track_id == match && g_media.view && g_media.view->has_track) {
            g_media.view->duration_sec = dur;
        }
    }
    if (rate > 0u) t->sample_rate = rate;
    if (hash != 0ULL) t->content_hash = hash;
    if (tags) media_apply_track_tags(t, tags);
    t->meta_ready = 1u;

    media_rewrite_track_identity_locked(old_rel, rel_or_abs, old_hash, t->content_hash, match, is_ext);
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
            media_free_track_tags(m);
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
        for (u32 probe = 0u; probe <= mask; ++probe) {
            u32 idx = (slot + probe) & mask;
            if (g_media.hash_ht[idx] < 0) {
                g_media.hash_ht[idx] = (i32)tid;
                break;
            }
        }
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
    if (!media_f32_finite(dur) || dur <= 0.0f) return 0.0f;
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
        raw_cs = media_f32_finite(c->crop_start_sec) ? c->crop_start_sec : 0.0f;
        raw_ce = media_f32_finite(c->crop_end_sec) ? c->crop_end_sec : 0.0f;
    } else {
        raw_cs = media_f32_finite(t->auto_crop_start) ? t->auto_crop_start : 0.0f;
        raw_ce = media_f32_finite(t->auto_crop_end) ? t->auto_crop_end : 0.0f;
        is_auto = 1;
    }
    f32 cs = clamp_f32(0.0f, raw_cs, Max(0.0f, dur - 0.05f));
    f32 ce = (raw_ce > cs + 0.05f && raw_ce < dur - 0.01f) ? raw_ce : 0.0f;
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
            u64 nh = g_media.tracks[g_media.playlist[i].track_id].content_hash;
            if (g_media.playlist[i].content_hash != 0ULL && g_media.playlist[i].content_hash != nh) healed = 1;
            g_media.playlist[i].content_hash = nh;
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
                u64 nh = g_media.tracks[tid].content_hash;
                if (g_media.crops[i].content_hash != 0ULL && g_media.crops[i].content_hash != nh) healed = 1;
                g_media.crops[i].content_hash = nh;
            }
        }
    }
    media_sync_track_flags_locked();
    return healed;
}

/* ---- Tag-Aware Filter Query Matcher ----
 * Supports whitespace-separated AND terms, "quoted phrases", -negation,
 * standard field prefixes (artist:/author:/a:, album:, title:, genre:, year:YYYY[-YYYY],
 * name:/file:, missing:<field>), and arbitrary extended/custom <key>:<value> queries.
 * Plain terms (no prefix) match filename, relpath, all 5 standard tags, and custom tags. */
static b32 filter_year_matches(u16 year, const char *val) {
    if (!val || !val[0]) return year == 0u;
    if (year == 0u) return 0;
    s8 sv = s8_from_cstr(val);
    if (sv.len >= 2 && sv.data[0] == '>' && sv.data[1] == '=') {
        i64 lo = 0;
        return s8_parse_i64(s8_from_parts(sv.data + 2, sv.len - 2), &lo) && (i64)year >= lo;
    }
    if (sv.len >= 2 && sv.data[0] == '<' && sv.data[1] == '=') {
        i64 hi = 0;
        return s8_parse_i64(s8_from_parts(sv.data + 2, sv.len - 2), &hi) && (i64)year <= hi;
    }
    s8_cut_result rng = s8_cut(sv, '-');
    if (rng.ok) {
        i64 lo = 0;
        i64 hi = 9999;
        b32 has_lo = (rng.head.len > 0) ? s8_parse_i64(rng.head, &lo) : 1;
        b32 has_hi = (rng.tail.len > 0) ? s8_parse_i64(rng.tail, &hi) : 1;
        if (has_lo && has_hi) return (i64)year >= lo && (i64)year <= hi;
    }
    i64 exact = 0;
    if (s8_parse_i64(sv, &exact)) return (i64)year == exact;
    char ybuf[12];
    cstr_fmt(ybuf, sizeof(ybuf), "%u", (u32)year);
    return media_cstr_contains_ci(ybuf, val) ? 1 : 0;
}

static b32 filter_field_is_empty(const TrackItem *t, const char *field) {
    if (!field || !field[0]) return 0;
    if (media_cstr_cmp_ci(field, "artist") == 0 || media_cstr_cmp_ci(field, "author") == 0 ||
        media_cstr_cmp_ci(field, "a") == 0) {
        return (!t->artist || !t->artist[0]) ? 1 : 0;
    }
    if (media_cstr_cmp_ci(field, "album") == 0) return (!t->album || !t->album[0]) ? 1 : 0;
    if (media_cstr_cmp_ci(field, "title") == 0) return (!t->title || !t->title[0]) ? 1 : 0;
    if (media_cstr_cmp_ci(field, "genre") == 0) return (!t->genre || !t->genre[0]) ? 1 : 0;
    if (media_cstr_cmp_ci(field, "year") == 0)  return (t->year == 0u) ? 1 : 0;
    if (media_cstr_cmp_ci(field, "tags") == 0) {
        return ((!t->artist || !t->artist[0]) && (!t->album || !t->album[0]) &&
                (!t->title || !t->title[0]) && (!t->genre || !t->genre[0]) &&
                t->year == 0u && (!t->extra_tags || !t->extra_tags[0])) ? 1 : 0;
    }
    return !media_extra_tag_lookup(t->extra_tags, field, NULL, 0u);
}

static b32 media_is_word_sep(u8 c) {
    return (c == ' ' || c == '_' || c == '-' || c == '/' || c == '\\' ||
            c == '.' || c == '(' || c == '[' || c == ':' || c == '\x1f') ? 1 : 0;
}

/* Word-boundary-aware fuzzy match score (>= 0 on match, -1 on miss).
 * Exact substring always matches with highest score (>= 1000).
 * Fuzzy subsequence matches when compact or acronym/word-boundary aligned so 500-song
 * libraries stay crisp without random scattered-letter noise. */
i32 media_cstr_fuzzy_score(const char *hay, const char *needle) {
    if (!needle || !needle[0]) return 1000;
    if (!hay || !hay[0]) return -1;
    usize hlen = (usize)cstr_len(hay);
    usize nlen = (usize)cstr_len(needle);
    if (nlen > hlen) return -1;

    /* 1. Fast exact case-insensitive substring check (always top-ranked). */
    for (usize i = 0; i + nlen <= hlen; ++i) {
        usize k = 0u;
        while (k < nlen && ascii_lower((u8)hay[i + k]) == ascii_lower((u8)needle[k])) k++;
        if (k == nlen) {
            i32 sc = 1200;
            if (i == 0u) sc += 200;
            else if (media_is_word_sep((u8)hay[i - 1u])) sc += 120;
            i32 pen = (i < 200u) ? (i32)i : 200;
            return sc - pen;
        }
    }

    /* 2. Fuzzy subsequence scan (prefer word starts, camelCase, and tight spans; capped to avoid O(H^2)). */
    i32 best_score = -1;
    u32 attempts = 0u;
    for (usize start = 0; start < hlen; ++start) {
        if (ascii_lower((u8)hay[start]) != ascii_lower((u8)needle[0])) continue;
        if (start > 0u && !media_is_word_sep((u8)hay[start - 1u]) &&
            !(hay[start] >= 'A' && hay[start] <= 'Z' && hay[start - 1u] >= 'a' && hay[start - 1u] <= 'z') &&
            best_score >= 0) {
            continue;
        }
        if (++attempts > 64u) break;
        usize hi = start;
        usize ni = 0u;
        usize prev = start;
        i32 score = 500;
        i32 streak = 0;
        usize b_hits = 0u;
        while (hi < hlen && ni < nlen) {
            if (ascii_lower((u8)hay[hi]) == ascii_lower((u8)needle[ni])) {
                b32 is_bnd = (hi == 0u || media_is_word_sep((u8)hay[hi - 1u]) ||
                              (hay[hi] >= 'A' && hay[hi] <= 'Z' && hay[hi - 1u] >= 'a' && hay[hi - 1u] <= 'z')) ? 1 : 0;
                if (is_bnd) {
                    b_hits++;
                    score += 24;
                }
                if (ni > 0u) {
                    if (hi == prev + 1u) {
                        streak++;
                        score += 14 + (streak < 6 ? streak * 4 : 24);
                    } else {
                        streak = 0;
                        usize gap = hi - prev - 1u;
                        score -= (gap < 20u) ? (i32)(gap * 2u) : 40;
                    }
                }
                prev = hi;
                ni++;
            }
            hi++;
        }
        if (ni < nlen) break;
        usize span = prev - start + 1u;
        b32 quality_ok = (nlen <= 2u)
            ? ((span <= 24u || b_hits >= 1u) ? 1 : 0)
            : ((span <= nlen * 4u + 8u || b_hits * 2u >= nlen) ? 1 : 0);
        if (!quality_ok) continue;
        score -= (i32)Min(span, (usize)200u);
        if (score < 1) score = 1;
        if (score > best_score) best_score = score;
    }
    return best_score;
}

static b32 filter_field_matches(const char *field, const char *val, b32 allow_fuzzy) {
    if (!field || !field[0]) return 0;
    if (!val || !val[0]) return 1;
    if (!allow_fuzzy) return media_cstr_contains_ci(field, val) ? 1 : 0;
    return media_cstr_fuzzy_score(field, val) >= 0 ? 1 : 0;
}

static b32 filter_term_matches(const TrackItem *t, const char *key, b32 has_key,
                               const char *val, b32 empty_quoted, b32 allow_fuzzy) {
    if (has_key) {
        if (media_cstr_cmp_ci(key, "missing") == 0 || media_cstr_cmp_ci(key, "no") == 0) {
            return filter_field_is_empty(t, val);
        }
        if (empty_quoted) {
            return filter_field_is_empty(t, key);
        }
        if (!val[0]) return 1;
        if (media_cstr_cmp_ci(key, "artist") == 0 || media_cstr_cmp_ci(key, "author") == 0 ||
            media_cstr_cmp_ci(key, "a") == 0) {
            return filter_field_matches(t->artist, val, allow_fuzzy);
        }
        if (media_cstr_cmp_ci(key, "album") == 0) {
            return filter_field_matches(t->album, val, allow_fuzzy);
        }
        if (media_cstr_cmp_ci(key, "title") == 0) {
            return filter_field_matches(t->title, val, allow_fuzzy);
        }
        if (media_cstr_cmp_ci(key, "genre") == 0) {
            return filter_field_matches(t->genre, val, allow_fuzzy);
        }
        if (media_cstr_cmp_ci(key, "year") == 0) {
            return filter_year_matches(t->year, val);
        }
        if (media_cstr_cmp_ci(key, "name") == 0 || media_cstr_cmp_ci(key, "file") == 0) {
            return (filter_field_matches(t->name, val, allow_fuzzy) ||
                    filter_field_matches(t->relpath, val, allow_fuzzy)) ? 1 : 0;
        }
        /* Arbitrary extended/custom tag key lookup (e.g., mood:chill, composer:bach, bpm:120). */
        char ex_val[MEDIA_TAG_STR_MAX];
        if (!media_extra_tag_lookup(t->extra_tags, key, ex_val, sizeof(ex_val))) return 0;
        if (val[0] == '*' && val[1] == '\0') return ex_val[0] != '\0';
        return filter_field_matches(ex_val, val, allow_fuzzy);
    }
    if (!val[0]) return 1;
    if (filter_field_matches(t->name, val, allow_fuzzy)) return 1;
    if (filter_field_matches(t->relpath, val, allow_fuzzy)) return 1;
    if (filter_field_matches(t->artist, val, allow_fuzzy)) return 1;
    if (filter_field_matches(t->album, val, allow_fuzzy)) return 1;
    if (filter_field_matches(t->title, val, allow_fuzzy)) return 1;
    if (filter_field_matches(t->genre, val, allow_fuzzy)) return 1;
    if (t->year > 0u) {
        char ybuf[12];
        cstr_fmt(ybuf, sizeof(ybuf), "%u", (u32)t->year);
        if (media_cstr_contains_ci(ybuf, val)) return 1;
    }
    if (filter_field_matches(t->extra_tags, val, allow_fuzzy)) return 1;
    return 0;
}

static b32 media_track_matches_filter(const TrackItem *t, const char *q) {
    if (!q || !q[0]) return 1;
    const char *p = q;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        b32 neg = 0;
        if (*p == '-' && p[1] && p[1] != ' ' && p[1] != '\t') {
            neg = 1;
            p++;
        }
        char key[32];
        char val[128];
        key[0] = '\0';
        val[0] = '\0';
        b32 has_key = 0;
        b32 empty_quoted = 0;

        /* Check for field: prefix before quotes or spaces. */
        const char *scan = p;
        while (*scan && *scan != ' ' && *scan != '\t' && *scan != ':' &&
               *scan != '"' && *scan != '\'') {
            scan++;
        }
        if (*scan == ':' && scan > p && (usize)(scan - p) < sizeof(key)) {
            usize kl = (usize)(scan - p);
            MemoryCopy(key, p, kl);
            key[kl] = '\0';
            has_key = 1;
            p = scan + 1;
        }
        b32 is_quoted = 0;
        if (*p == '"' || *p == '\'') {
            is_quoted = 1;
            char qch = *p++;
            usize vw = 0u;
            while (*p && *p != qch) {
                if (*p == '\\' && (p[1] == qch || p[1] == '\\')) {
                    p++;
                }
                if (vw + 1u < sizeof(val)) {
                    val[vw++] = *p;
                }
                p++;
            }
            val[vw] = '\0';
            b32 closed = (*p == qch) ? 1 : 0;
            if (closed) p++;
            if (vw == 0u && closed) empty_quoted = 1;
        } else {
            usize vw = 0u;
            while (*p && *p != ' ' && *p != '\t') {
                if (vw + 1u < sizeof(val)) {
                    val[vw++] = *p;
                }
                p++;
            }
            val[vw] = '\0';
        }
        b32 allow_fuzzy = (!neg && !is_quoted) ? 1 : 0;
        b32 hit = filter_term_matches(t, key, has_key, val, empty_quoted, allow_fuzzy);
        if (neg) hit = !hit;
        if (!hit) return 0;
    }
    return 1;
}

/* ---- Iterative Heapsort (O(N log N), zero recursion, handles 100,000+ tracks) ---- */
static int track_cmp_tag_str(const char *sa, const char *sb, b32 desc) {
    b32 ea = (!sa || !sa[0]) ? 1 : 0;
    b32 eb = (!sb || !sb[0]) ? 1 : 0;
    /* Keep untagged tracks pinned at the bottom in both ascending and descending sort. */
    if (ea != eb) return ea ? 1 : -1;
    if (ea && eb) return 0;
    int c = media_cstr_cmp_ci(sa, sb);
    return desc ? -c : c;
}

static int track_cmp(const MediaLibraryQuery *lib, u32 ia, u32 ib) {
    const TrackItem *a = &lib->tracks[ia];
    const TrackItem *b = &lib->tracks[ib];
    u32 sc = lib->column;
    b32 desc = lib->descending;

    if (sc == MEDIA_SORT_ARTIST) {
        int c = track_cmp_tag_str(a->artist, b->artist, desc);
        if (c != 0) return c;
        c = track_cmp_tag_str(a->album, b->album, 0);
        if (c != 0) return c;
        return media_cstr_cmp_ci(a->name, b->name);
    }
    if (sc == MEDIA_SORT_ALBUM) {
        int c = track_cmp_tag_str(a->album, b->album, desc);
        if (c != 0) return c;
        return media_cstr_cmp_ci(a->name, b->name);
    }
    if (sc == MEDIA_SORT_TITLE) {
        int c = track_cmp_tag_str(a->title, b->title, desc);
        if (c != 0) return c;
        return media_cstr_cmp_ci(a->name, b->name);
    }
    if (sc == MEDIA_SORT_GENRE) {
        int c = track_cmp_tag_str(a->genre, b->genre, desc);
        if (c != 0) return c;
        return media_cstr_cmp_ci(a->name, b->name);
    }
    if (sc == MEDIA_SORT_YEAR) {
        b32 ea = (a->year == 0u) ? 1 : 0;
        b32 eb = (b->year == 0u) ? 1 : 0;
        if (ea != eb) return ea ? 1 : -1;
        if (!ea && a->year != b->year) {
            int c = (a->year < b->year) ? -1 : 1;
            return desc ? -c : c;
        }
        return media_cstr_cmp_ci(a->name, b->name);
    }
    if (sc == MEDIA_SORT_CUSTOM) {
        char va[MEDIA_TAG_STR_MAX];
        char vb[MEDIA_TAG_STR_MAX];
        media_extra_tag_lookup(a->extra_tags, lib->custom_key, va, sizeof(va));
        media_extra_tag_lookup(b->extra_tags, lib->custom_key, vb, sizeof(vb));
        int c = track_cmp_tag_str(va, vb, desc);
        if (c != 0) return c;
        return media_cstr_cmp_ci(a->name, b->name);
    }

    int cmp = 0;
    if (sc == MEDIA_SORT_TAG_NAME) {
        const char *na = (a->title && a->title[0]) ? a->title : a->name;
        const char *nb = (b->title && b->title[0]) ? b->title : b->name;
        cmp = media_cstr_cmp_ci(na, nb);
    } else if (sc == MEDIA_SORT_LENGTH) {
        if (a->duration_sec < b->duration_sec) cmp = -1;
        else if (a->duration_sec > b->duration_sec) cmp = 1;
    } else if (sc == MEDIA_SORT_CREATED) {
        if (a->created_sec < b->created_sec) cmp = -1;
        else if (a->created_sec > b->created_sec) cmp = 1;
    } else if (sc == MEDIA_SORT_MODIFIED) {
        if (a->modified_sec < b->modified_sec) cmp = -1;
        else if (a->modified_sec > b->modified_sec) cmp = 1;
    }
    if (cmp == 0) cmp = media_cstr_cmp_ci(a->name, b->name);
    return desc ? -cmp : cmp;
}

static void sift_down(const MediaLibraryQuery *lib, u32 *arr, u32 start, u32 end) {
    u32 root = start;
    for (u32 depth = 0; depth < 32 && root < (end + 1u) / 2u; ++depth) {
        u32 child = root * 2u + 1u;
        u32 swap_idx = root;
        if (track_cmp(lib, arr[swap_idx], arr[child]) < 0) swap_idx = child;
        if (child + 1u <= end && track_cmp(lib, arr[swap_idx], arr[child + 1u]) < 0) swap_idx = child + 1u;
        if (swap_idx == root) return;
        u32 tmp = arr[root];
        arr[root] = arr[swap_idx];
        arr[swap_idx] = tmp;
        root = swap_idx;
    }
}

u32 media_library_query(const MediaLibraryQuery *lib, const char *q, u32 *ids, u32 capacity) {
    if (capacity < lib->count) return 0;
    u32 count = 0;
    for (u32 i = 0; i < lib->count; ++i) {
        if (media_track_matches_filter(&lib->tracks[i], q)) {
            ids[count++] = i;
        }
    }
    if (count > 1u) {
        for (i64 start = (i64)(count / 2u) - 1; start >= 0; --start) {
            sift_down(lib, ids, (u32)start, count - 1u);
        }
        for (u32 end = count - 1u; end > 0u; --end) {
            u32 tmp = ids[end];
            ids[end] = ids[0];
            ids[0] = tmp;
            sift_down(lib, ids, 0u, end - 1u);
        }
    }
    return count;
}

void media_rebuild_filtered_sorted_locked(void) {
    if (g_media.track_count > g_media.filtered_cap) {
        u32 next_cap = g_media.filtered_cap ? g_media.filtered_cap * 2u : 256u;
        while (next_cap < g_media.track_count && next_cap < 0x40000000u) next_cap *= 2u;
        if (next_cap < g_media.track_count) return;
        u32 *nb = (u32 *)os_mem_realloc(g_media.filtered, (usize)next_cap * sizeof(u32));
        if (!nb) return;
        g_media.filtered = nb;
        g_media.filtered_cap = next_cap;
    }
    MediaLibraryQuery lib = {g_media.tracks, g_media.track_count, g_media.sort_col,
                             g_media.sort_desc, g_media.custom_col_key};
    g_media.filtered_count = media_library_query(&lib, g_media.filter_query, g_media.filtered, g_media.filtered_cap);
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

/* ---- TSV/INI Escaping Helpers (preserve UTF-8; escape \, \t, \n, \r) ---- */
void media_out_escaped_s8(OutBuf *out, s8 s) {
    if (!out || out->oom || s.len <= 0 || !s.data) return;
    isize run = 0;
    for (isize i = 0; i < s.len; ++i) {
        u8 ch = s.data[i];
        const char *esc = NULL;
        if (ch == '\\') esc = "\\\\";
        else if (ch == '\t') esc = "\\t";
        else if (ch == '\n') esc = "\\n";
        else if (ch == '\r') esc = "\\r";
        if (esc) {
            if (i > run) out_bytes(out, (const char *)(s.data + run), (usize)(i - run));
            out_bytes(out, esc, 2u);
            run = i + 1;
        }
    }
    if (s.len > run) out_bytes(out, (const char *)(s.data + run), (usize)(s.len - run));
}

void media_out_escaped_cstr(OutBuf *out, const char *s) {
    if (!s || !s[0]) return;
    media_out_escaped_s8(out, s8_from_cstr(s));
}

usize media_unescape_s8(s8 src, char *dst, usize cap) {
    if (!dst || cap == 0u) return 0u;
    usize w = 0u;
    for (isize i = 0; i < src.len && w + 1u < cap; ++i) {
        u8 ch = src.data[i];
        if (ch == '\\' && i + 1 < src.len) {
            u8 nx = src.data[i + 1];
            if (nx == '\\') {
                dst[w++] = '\\';
                i++;
                continue;
            }
            if (nx == 't') {
                dst[w++] = '\t';
                i++;
                continue;
            }
            if (nx == 'n') {
                dst[w++] = '\n';
                i++;
                continue;
            }
            if (nx == 'r') {
                dst[w++] = '\r';
                i++;
                continue;
            }
        }
        dst[w++] = (char)ch;
    }
    dst[w] = '\0';
    return w;
}

void media_sanitize_lang(const char *code, char out[16]) {
    u32 n = 0u;
    if (code) {
        for (u32 i = 0u; code[i] && n + 1u < 16u; ++i) {
            u8 ch = (u8)code[i];
            if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                (ch >= '0' && ch <= '9') || ch == '-' || ch == '_') {
                out[n++] = (char)ascii_lower(ch);
            }
        }
    }
    out[n] = '\0';
    if (n == 0u) s8_copy_z(s8_lit("en"), out, 16u);
}

/* ---- Persistent App-Named State File (os_app_data_dir(app_name)/state.ini) ---- */
void media_persist_state_locked(void) {
    if (g_media.state_load_failed) return;
    const char *app = g_media.app_name[0] ? g_media.app_name : "musicplayer";
    char dir[OS_PATH_MAX], path[OS_PATH_MAX];
    if (!os_app_data_dir(app, dir, sizeof(dir))) return;
    if (cstr_fmt(path, sizeof(path), "%s/state.ini", dir) >= sizeof(path)) return;

    OutBuf out;
    out_init(&out, 4096);
    out_fmt(&out, "# fc-state-v2\n");
    if (g_media.view && g_media.view->music_dir[0]) {
        out_fmt(&out, "dir\t");
        media_out_escaped_cstr(&out, g_media.view->music_dir);
        out_fmt(&out, "\n");
    }
    for (u32 i = 0; i < g_media.ext_count; ++i) {
        if (g_media.ext_paths[i] && g_media.ext_paths[i][0]) {
            out_fmt(&out, "ext\t");
            media_out_escaped_cstr(&out, g_media.ext_paths[i]);
            out_fmt(&out, "\n");
        }
    }
    out_fmt(&out, "opt\t%u\t%d\t%.3f\t%d\t%u\t%d\t%.1f\t%d\t%d\n",
            g_media.loop_mode, g_media.shuffle ? 1 : 0, (f64)g_media.volume,
            g_media.muted ? 1 : 0, g_media.sort_col, g_media.sort_desc ? 1 : 0,
            (f64)(g_media.font_px > 0.0f ? g_media.font_px : 14.0f),
            g_media.theme_explicit ? g_media.theme_id : 0, g_media.normalize ? 1 : 0);
    out_fmt(&out, "cols\t%u\t%d\t",
            g_media.col_mask & MEDIA_COL_ALL_BITS,
            g_media.col_date_mode ? 1 : 0);
    media_out_escaped_cstr(&out, g_media.custom_col_key);
    out_fmt(&out, "\n");
    out_fmt(&out, "autoplay\t%d\n", g_media.autoplay_on_launch ? 1 : 0);
    out_fmt(&out, "seek_btns\t%d\n", g_media.show_seek_btns ? 1 : 0);
    if (g_media.theme_explicit) {
        out_fmt(&out, "theme\t%d\n", g_media.theme_id);
    }
    if (g_media.lang_explicit && g_media.lang_code[0]) {
        out_fmt(&out, "lang\t%s\n", g_media.lang_code);
    }
    out_fmt(&out, "colw");
    for (u32 i = 0u; i < MEDIA_COL_COUNT; ++i) {
        out_fmt(&out, "\t%.1f", (f64)g_media.col_widths[i]);
    }
    out_fmt(&out, "\n");
    for (u32 i = 0; i < g_media.playlist_count; ++i) {
        out_fmt(&out, "pl\t%016llx\t", (u64)g_media.playlist[i].content_hash);
        media_out_escaped_cstr(&out, g_media.playlist[i].relpath ? g_media.playlist[i].relpath : "");
        out_fmt(&out, "\n");
    }
    for (u32 i = 0; i < g_media.crop_count; ++i) {
        if (g_media.crops[i].cleared) {
            out_fmt(&out, "nocrop\t%016llx\t", (u64)g_media.crops[i].content_hash);
            media_out_escaped_cstr(&out, g_media.crops[i].relpath ? g_media.crops[i].relpath : "");
            out_fmt(&out, "\n");
        } else {
            out_fmt(&out, "crop\t%016llx\t%.3f\t%.3f\t",
                    (u64)g_media.crops[i].content_hash,
                    (f64)g_media.crops[i].crop_start_sec,
                    (f64)g_media.crops[i].crop_end_sec);
            media_out_escaped_cstr(&out, g_media.crops[i].relpath ? g_media.crops[i].relpath : "");
            out_fmt(&out, "\n");
        }
    }
    if (g_media.sf_default_ref[0]) {
        out_fmt(&out, "sf_def\t");
        media_out_escaped_cstr(&out, g_media.sf_default_ref);
        out_fmt(&out, "\n");
    }
    for (u32 i = 0; i < g_media.sf_user_count; ++i) {
        if (g_media.sf_users[i].path && g_media.sf_users[i].path[0]) {
            out_fmt(&out, "sf\t%016llx\t%llu\t",
                    (u64)g_media.sf_users[i].content_hash,
                    (u64)g_media.sf_users[i].file_size);
            media_out_escaped_cstr(&out, g_media.sf_users[i].path);
            out_fmt(&out, "\n");
        }
    }
    for (u32 i = 0; i < g_media.sf_hidden_count; ++i) {
        if (g_media.sf_hidden[i] && g_media.sf_hidden[i][0]) {
            out_fmt(&out, "sfhide\t");
            media_out_escaped_cstr(&out, g_media.sf_hidden[i]);
            out_fmt(&out, "\n");
        }
    }
    for (u32 i = 0; i < g_media.sf_override_count; ++i) {
        if (g_media.sf_overrides[i].sf_ref && g_media.sf_overrides[i].sf_ref[0]) {
            out_fmt(&out, "sft\t%016llx\t%016llx\t%llu\t",
                    (u64)g_media.sf_overrides[i].content_hash,
                    (u64)g_media.sf_overrides[i].sf_hash,
                    (u64)g_media.sf_overrides[i].sf_size);
            media_out_escaped_cstr(&out, g_media.sf_overrides[i].sf_ref);
            out_fmt(&out, "\t");
            media_out_escaped_cstr(&out, g_media.sf_overrides[i].relpath ? g_media.sf_overrides[i].relpath : "");
            out_fmt(&out, "\n");
        }
    }
    if (g_media.view && g_media.view->has_track &&
        g_media.active_track_id >= 0 && (u32)g_media.active_track_id < g_media.track_count) {
        const TrackItem *t = &g_media.tracks[g_media.active_track_id];
        if (t->relpath && t->relpath[0]) {
            out_fmt(&out, "play\t%u\t%d\t%016llx\t0.000\t",
                    g_media.play_source,
                    g_media.playlist_playing_idx,
                    (u64)t->content_hash);
            media_out_escaped_cstr(&out, t->relpath);
            out_fmt(&out, "\n");
        }
    } else if (g_media.restore_play_pending && g_media.restore_play_relpath[0]) {
        out_fmt(&out, "play\t%u\t%d\t%016llx\t0.000\t",
                g_media.restore_play_source,
                g_media.restore_play_pl_idx,
                (u64)g_media.restore_play_hash);
        media_out_escaped_cstr(&out, g_media.restore_play_relpath);
        out_fmt(&out, "\n");
    }
    if (!out.oom && out.data && out.len > 0) {
        if (!os_file_write_atomic(path, out.data, out.len)) {
            os_stderr_fmt("media: failed to save state to %s\n", path);
        }
    } else if (out.oom) {
        os_stderr_fmt("media: out of memory serializing state to %s\n", path);
    }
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
    char *dup = os_strdup(relpath);
    if (!dup) return;
    PlaylistEntry *e = &g_media.playlist[g_media.playlist_count++];
    e->relpath = dup;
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
    char *dup = os_strdup(relpath);
    if (!dup) return;
    u32 idx = g_media.crop_count++;
    CropEntry *e = &g_media.crops[idx];
    e->relpath = dup;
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
    u8 *data = os_file_read_alloc(path, MB(64), &bytes);
    if (!data) {
        if (os_file_exists(path)) {
            g_media.state_load_failed = 1;
            os_stderr_fmt("media: failed to read existing state %s (refusing to overwrite)\n", path);
        }
        return;
    }
    g_media.state_load_failed = 0;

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
    g_media.sf_default_ref[0] = '\0';
    media_free_ext_paths_locked();
    g_media.restore_play_pending = 0;
    g_media.restore_play_source = MEDIA_SOURCE_NONE;
    g_media.restore_play_pl_idx = -1;
    g_media.restore_play_hash = 0ULL;
    g_media.restore_play_relpath[0] = '\0';

    b32 saw_theme_line = 0;
    b32 saw_opt_theme = 0;
    i32 opt_theme_val = 0;
    b32 escaped_v2 = 0;
    s8 rem = s8_from_parts(data, (isize)bytes);
    while (rem.len > 0) {
        s8_cut_result ln = s8_cut(rem, '\n');
        rem = ln.tail;
        s8 line = ln.head;
        if (line.len > 0 && line.data[line.len - 1] == '\r') line.len--;
        if (line.len == 0) continue;
        if (line.data[0] == '#') {
            if (s8_eq(line, s8_lit("# fc-state-v2"))) escaped_v2 = 1;
            continue;
        }
        s8_cut_result c0 = s8_cut(line, '\t');
        if (!c0.ok) continue;
        if (s8_eq(c0.head, s8_lit("dir"))) {
            if (out_saved_dir && saved_dir_cap > 0) {
                if (escaped_v2) media_unescape_s8(c0.tail, out_saved_dir, saved_dir_cap);
                else s8_copy_z(c0.tail, out_saved_dir, saved_dir_cap);
            }
        } else if (s8_eq(c0.head, s8_lit("ext"))) {
            if (c0.tail.len > 0) {
                char ep[OS_PATH_MAX];
                if (escaped_v2) media_unescape_s8(c0.tail, ep, sizeof(ep));
                else s8_copy_z(c0.tail, ep, sizeof(ep));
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
            f64 vol_d = 0.0;
            if (s8_parse_i64(t1.head, &lm)) g_media.loop_mode = (u32)Clamp(0, (i32)lm, 2);
            if (s8_parse_i64(t2.head, &sh)) g_media.shuffle = sh ? 1 : 0;
            if (s8_parse_f64(t3.head, &vol_d) && media_f64_finite(vol_d)) {
                g_media.volume = clamp_f32(0.0f, (f32)vol_d, 1.0f);
            }
            if (s8_parse_i64(t4.head, &mt)) g_media.muted = mt ? 1 : 0;
            if (t5.ok && s8_parse_i64(t5.head, &sc)) g_media.sort_col = (u32)Clamp(0, (i32)sc, (i32)MEDIA_SORT_TAG_NAME);
            if (t6.ok) {
                if (s8_parse_i64(t6.head, &sd)) g_media.sort_desc = sd ? 1 : 0;
                if (t7.ok) {
                    f32 fp = media_parse_f32_s8(t7.head);
                    if (media_f32_finite(fp) && fp >= 10.0f && fp <= 28.0f) g_media.font_px = fp;
                    if (t8.ok) {
                        if (s8_parse_i64(t8.head, &th)) {
                            saw_opt_theme = 1;
                            opt_theme_val = Clamp(0, (i32)th, 64);
                        }
                        if (s8_parse_i64(t8.tail, &nm)) g_media.normalize = nm ? 1 : 0;
                    } else if (s8_parse_i64(t7.tail, &th)) {
                        saw_opt_theme = 1;
                        opt_theme_val = Clamp(0, (i32)th, 64);
                    }
                } else {
                    f32 fp = media_parse_f32_s8(t6.tail);
                    if (media_f32_finite(fp) && fp >= 10.0f && fp <= 28.0f) g_media.font_px = fp;
                }
            } else if (t5.ok && s8_parse_i64(t5.tail, &sd)) {
                g_media.sort_desc = sd ? 1 : 0;
            }
        } else if (s8_eq(c0.head, s8_lit("cols"))) {
            s8_cut_result c1 = s8_cut(c0.tail, '\t');
            s8_cut_result c2 = c1.ok ? s8_cut(c1.tail, '\t') : (s8_cut_result){0};
            i64 cm = MEDIA_COL_DEFAULT;
            i64 dm = 0;
            if (s8_parse_i64(c1.ok ? c1.head : c0.tail, &cm)) {
                g_media.col_mask = ((u32)cm) & MEDIA_COL_ALL_BITS;
            }
            if (c1.ok) {
                if (s8_parse_i64(c2.ok ? c2.head : c1.tail, &dm)) {
                    g_media.col_date_mode = dm ? 1 : 0;
                }
                if (c2.ok) {
                    if (escaped_v2) media_unescape_s8(c2.tail, g_media.custom_col_key, sizeof(g_media.custom_col_key));
                    else s8_copy_z(c2.tail, g_media.custom_col_key, sizeof(g_media.custom_col_key));
                }
            }
        } else if (s8_eq(c0.head, s8_lit("autoplay"))) {
            i64 ap = 0;
            if (s8_parse_i64(c0.tail, &ap)) {
                g_media.autoplay_on_launch = ap ? 1 : 0;
            }
        } else if (s8_eq(c0.head, s8_lit("seek_btns"))) {
            i64 sbv = 0;
            if (s8_parse_i64(c0.tail, &sbv)) {
                g_media.show_seek_btns = sbv ? 1 : 0;
            }
        } else if (s8_eq(c0.head, s8_lit("theme"))) {
            i64 th = 0;
            if (s8_parse_i64(c0.tail, &th)) {
                g_media.theme_id = Clamp(0, (i32)th, 64);
                g_media.theme_explicit = 1;
                saw_theme_line = 1;
            }
        } else if (s8_eq(c0.head, s8_lit("lang"))) {
            if (c0.tail.len > 0) {
                char raw_lang[16];
                s8_copy_z(c0.tail, raw_lang, sizeof(raw_lang));
                media_sanitize_lang(raw_lang, g_media.lang_code);
                g_media.lang_explicit = 1;
            }
        } else if (s8_eq(c0.head, s8_lit("colw"))) {
            s8 rem_w = c0.tail;
            for (u32 i = 0u; i < MEDIA_COL_COUNT && rem_w.len > 0; ++i) {
                s8_cut_result cw = s8_cut(rem_w, '\t');
                f32 wv = media_parse_f32_s8(cw.ok ? cw.head : rem_w);
                if (media_f32_finite(wv) && wv >= 40.0f && wv <= 420.0f) g_media.col_widths[i] = wv;
                if (!cw.ok) break;
                rem_w = cw.tail;
            }
        } else if (s8_eq(c0.head, s8_lit("pl"))) {
            s8_cut_result c1 = s8_cut(c0.tail, '\t');
            if (c1.ok && c1.tail.len > 0) {
                char rel[OS_PATH_MAX];
                if (escaped_v2) media_unescape_s8(c1.tail, rel, sizeof(rel));
                else s8_copy_z(c1.tail, rel, sizeof(rel));
                u64 h = media_parse_hex_u64(c1.head);
                media_push_playlist_entry_locked(rel, h, -1);
            }
        } else if (s8_eq(c0.head, s8_lit("crop"))) {
            s8_cut_result c1 = s8_cut(c0.tail, '\t');
            s8_cut_result c2 = s8_cut(c1.tail, '\t');
            s8_cut_result c3 = s8_cut(c2.tail, '\t');
            if (c1.ok && c2.ok && c3.ok && c3.tail.len > 0) {
                char rel[OS_PATH_MAX];
                if (escaped_v2) media_unescape_s8(c3.tail, rel, sizeof(rel));
                else s8_copy_z(c3.tail, rel, sizeof(rel));
                u64 h = media_parse_hex_u64(c1.head);
                f32 cs = media_parse_f32_s8(c2.head);
                f32 ce = media_parse_f32_s8(c3.head);
                if (media_f32_finite(cs) && media_f32_finite(ce)) {
                    if (cs < 0.0f) cs = 0.0f;
                    if (ce < 0.0f) ce = 0.0f;
                    u8 cleared = (cs <= 0.01f && ce <= 0.01f) ? 1u : 0u;
                    media_upsert_crop_entry_locked(rel, h, cs, ce, cleared);
                }
            }
        } else if (s8_eq(c0.head, s8_lit("nocrop"))) {
            s8_cut_result c1 = s8_cut(c0.tail, '\t');
            if (c1.ok && c1.tail.len > 0) {
                char rel[OS_PATH_MAX];
                if (escaped_v2) media_unescape_s8(c1.tail, rel, sizeof(rel));
                else s8_copy_z(c1.tail, rel, sizeof(rel));
                u64 h = media_parse_hex_u64(c1.head);
                media_upsert_crop_entry_locked(rel, h, 0.0f, 0.0f, 1u);
            }
        } else if (s8_eq(c0.head, s8_lit("sf_def"))) {
            if (c0.tail.len > 0) {
                if (escaped_v2) media_unescape_s8(c0.tail, g_media.sf_default_ref, sizeof(g_media.sf_default_ref));
                else s8_copy_z(c0.tail, g_media.sf_default_ref, sizeof(g_media.sf_default_ref));
            }
        } else if (s8_eq(c0.head, s8_lit("sf"))) {
            s8_cut_result c1 = s8_cut(c0.tail, '\t');
            s8_cut_result c2 = c1.ok ? s8_cut(c1.tail, '\t') : (s8_cut_result){0};
            if (c1.ok && c2.ok && c2.tail.len > 0) {
                u64 h = media_parse_hex_u64(c1.head);
                u64 sz = 0ULL;
                i64 sz_i = 0;
                if (s8_parse_i64(c2.head, &sz_i) && sz_i > 0) sz = (u64)sz_i;
                char pbuf[OS_PATH_MAX];
                if (escaped_v2) media_unescape_s8(c2.tail, pbuf, sizeof(pbuf));
                else s8_copy_z(c2.tail, pbuf, sizeof(pbuf));
                if (pbuf[0]) media_sf_upsert_user_locked(pbuf, h, sz);
            }
        } else if (s8_eq(c0.head, s8_lit("sfhide"))) {
            if (c0.tail.len > 0) {
                char pbuf[OS_PATH_MAX];
                if (escaped_v2) media_unescape_s8(c0.tail, pbuf, sizeof(pbuf));
                else s8_copy_z(c0.tail, pbuf, sizeof(pbuf));
                if (pbuf[0]) media_sf_add_hidden_locked(pbuf);
            }
        } else if (s8_eq(c0.head, s8_lit("sft"))) {
            s8_cut_result c1 = s8_cut(c0.tail, '\t');
            s8_cut_result c2 = c1.ok ? s8_cut(c1.tail, '\t') : (s8_cut_result){0};
            s8_cut_result c3 = c2.ok ? s8_cut(c2.tail, '\t') : (s8_cut_result){0};
            s8_cut_result c4 = c3.ok ? s8_cut(c3.tail, '\t') : (s8_cut_result){0};
            if (c1.ok && c2.ok && c3.ok && c4.ok && c4.head.len > 0) {
                u64 thash = media_parse_hex_u64(c1.head);
                u64 sfh = media_parse_hex_u64(c2.head);
                u64 sfsz = 0ULL;
                i64 sfsz_i = 0;
                if (s8_parse_i64(c3.head, &sfsz_i) && sfsz_i > 0) sfsz = (u64)sfsz_i;
                char sfref[MEDIA_PATH_MAX];
                char rel[MEDIA_PATH_MAX];
                if (escaped_v2) {
                    media_unescape_s8(c4.head, sfref, sizeof(sfref));
                    media_unescape_s8(c4.tail, rel, sizeof(rel));
                } else {
                    s8_copy_z(c4.head, sfref, sizeof(sfref));
                    s8_copy_z(c4.tail, rel, sizeof(rel));
                }
                if (sfref[0] && (rel[0] || thash != 0ULL)) {
                    media_sf_upsert_override_locked(rel, thash, sfref, sfh, sfsz);
                }
            }
        } else if (s8_eq(c0.head, s8_lit("play"))) {
            s8_cut_result c1 = s8_cut(c0.tail, '\t');
            s8_cut_result c2 = c1.ok ? s8_cut(c1.tail, '\t') : (s8_cut_result){0};
            s8_cut_result c3 = c2.ok ? s8_cut(c2.tail, '\t') : (s8_cut_result){0};
            s8_cut_result c4 = c3.ok ? s8_cut(c3.tail, '\t') : (s8_cut_result){0};
            if (c1.ok && c2.ok && c3.ok && c4.ok && c4.tail.len > 0) {
                i64 src = MEDIA_SOURCE_LIBRARY;
                i64 pidx = -1;
                if (s8_parse_i64(c1.head, &src) && s8_parse_i64(c2.head, &pidx)) {
                    u32 usrc = (src == MEDIA_SOURCE_PLAYLIST) ? (u32)MEDIA_SOURCE_PLAYLIST : (u32)MEDIA_SOURCE_LIBRARY;
                    g_media.restore_play_source = usrc;
                    g_media.restore_play_pl_idx = (usrc == MEDIA_SOURCE_PLAYLIST && pidx >= 0) ? (i32)pidx : -1;
                    g_media.restore_play_hash = media_parse_hex_u64(c3.head);
                    /* Deliberately do not restore scrubber offset: always start at beginning. */
                    if (escaped_v2) media_unescape_s8(c4.tail, g_media.restore_play_relpath, sizeof(g_media.restore_play_relpath));
                    else s8_copy_z(c4.tail, g_media.restore_play_relpath, sizeof(g_media.restore_play_relpath));
                    g_media.restore_play_pending = g_media.restore_play_relpath[0] ? 1 : 0;
                }
            }
        }
    }
    os_mem_free(data);
    if (!saw_theme_line) {
        if (saw_opt_theme && opt_theme_val > 0) {
            g_media.theme_id = opt_theme_val;
            g_media.theme_explicit = 1;
        } else {
            g_media.theme_id = media_default_theme_id();
            g_media.theme_explicit = 0;
        }
    }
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
    s8_copy_z(s8_from_cstr(g_media.sf_default_ref), dst->sf_default_ref, sizeof(dst->sf_default_ref));
    if (g_media.sf_user_count > 0u) {
        dst->sf_users = (SoundFontUserEntry *)os_mem_calloc(g_media.sf_user_count, sizeof(SoundFontUserEntry));
        if (dst->sf_users) {
            dst->sf_user_count = g_media.sf_user_count;
            for (u32 i = 0; i < g_media.sf_user_count; ++i) {
                dst->sf_users[i].path = os_strdup(g_media.sf_users[i].path);
                dst->sf_users[i].content_hash = g_media.sf_users[i].content_hash;
                dst->sf_users[i].file_size = g_media.sf_users[i].file_size;
            }
        }
    }
    if (g_media.sf_hidden_count > 0u) {
        dst->sf_hidden = (char **)os_mem_calloc(g_media.sf_hidden_count, sizeof(char *));
        if (dst->sf_hidden) {
            dst->sf_hidden_count = g_media.sf_hidden_count;
            for (u32 i = 0; i < g_media.sf_hidden_count; ++i) {
                dst->sf_hidden[i] = os_strdup(g_media.sf_hidden[i]);
            }
        }
    }
    if (g_media.sf_override_count > 0u) {
        dst->sf_overrides = (TrackSoundFontOverride *)os_mem_calloc(
            g_media.sf_override_count, sizeof(TrackSoundFontOverride));
        if (dst->sf_overrides) {
            dst->sf_override_count = g_media.sf_override_count;
            for (u32 i = 0; i < g_media.sf_override_count; ++i) {
                dst->sf_overrides[i].relpath = os_strdup(g_media.sf_overrides[i].relpath);
                dst->sf_overrides[i].content_hash = g_media.sf_overrides[i].content_hash;
                dst->sf_overrides[i].sf_ref = os_strdup(g_media.sf_overrides[i].sf_ref);
                dst->sf_overrides[i].sf_hash = g_media.sf_overrides[i].sf_hash;
                dst->sf_overrides[i].sf_size = g_media.sf_overrides[i].sf_size;
            }
        }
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
    s8_copy_z(s8_from_cstr(s->sf_default_ref), g_media.sf_default_ref, sizeof(g_media.sf_default_ref));
    media_free_sf_user_entries(g_media.sf_users, g_media.sf_user_count);
    g_media.sf_users = NULL;
    g_media.sf_user_count = g_media.sf_user_cap = 0;
    media_free_sf_hidden(g_media.sf_hidden, g_media.sf_hidden_count);
    g_media.sf_hidden = NULL;
    g_media.sf_hidden_count = g_media.sf_hidden_cap = 0;
    for (u32 i = 0; i < s->sf_user_count; ++i) {
        if (s->sf_users[i].path && s->sf_users[i].path[0]) {
            media_sf_upsert_user_locked(s->sf_users[i].path,
                                        s->sf_users[i].content_hash,
                                        s->sf_users[i].file_size);
        }
    }
    media_free_sf_hidden(g_media.sf_hidden, g_media.sf_hidden_count);
    g_media.sf_hidden = NULL;
    g_media.sf_hidden_count = g_media.sf_hidden_cap = 0;
    for (u32 i = 0; i < s->sf_hidden_count; ++i) {
        if (s->sf_hidden[i] && s->sf_hidden[i][0]) {
            media_sf_add_hidden_locked(s->sf_hidden[i]);
        }
    }
    media_free_sf_overrides(g_media.sf_overrides, g_media.sf_override_count);
    g_media.sf_overrides = NULL;
    g_media.sf_override_count = g_media.sf_override_cap = 0;
    for (u32 i = 0; i < s->sf_override_count; ++i) {
        if (s->sf_overrides[i].sf_ref && s->sf_overrides[i].sf_ref[0]) {
            media_sf_upsert_override_locked(s->sf_overrides[i].relpath,
                                            s->sf_overrides[i].content_hash,
                                            s->sf_overrides[i].sf_ref,
                                            s->sf_overrides[i].sf_hash,
                                            s->sf_overrides[i].sf_size);
        }
    }
    {
        b32 sf_healed = 0;
        media_sf_discover_and_heal_locked(&sf_healed);
    }
    media_free_ext_paths_locked();
    g_media.restore_play_pending = 0;
    g_media.restore_play_source = MEDIA_SOURCE_NONE;
    g_media.restore_play_pl_idx = -1;
    g_media.restore_play_hash = 0ULL;
    g_media.restore_play_relpath[0] = '\0';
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
                media_free_track_tags(t);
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
        if (tracks_changed) {
            /* Rebuild rel_ht immediately after compaction BEFORE calling media_resolve_track_id_locked(). */
            media_rebuild_track_indices_locked();
        }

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
                u64 h = 0ULL;
                MediaCodecTags tags;
                MemoryZero(&tags, sizeof(tags));
                u8 *sc = (u8 *)os_mem_alloc(65536u);
                if (sc) {
                    media_codec_probe_fast(ep, fmt, est.size, sc, &d, &sr, &h, &tags);
                    os_mem_free(sc);
                } else {
                    media_codec_probe(ep, fmt, &d, &sr);
                    h = media_hash_audio_file_fast(ep, est.size);
                }
                if (!media_f32_finite(d) || d < 0.0f || d > 86400.0f * 30.0f) d = 0.0f;
                t->duration_sec = d;
                t->sample_rate = sr;
                t->file_size = est.size;
                t->created_sec = est.ctime_sec > 0 ? est.ctime_sec : est.mtime_sec;
                t->modified_sec = est.mtime_sec;
                t->modified_nsec = est.mtime_nsec;
                t->dev = est.dev;
                t->ino = est.ino;
                t->content_hash = h;
                media_apply_track_tags(t, &tags);
                g_media.library_total_sec += (f64)d;
            } else {
                t->missing = 1u;
                t->sample_rate = 48000u;
            }
            tracks_changed = 1;
        }
        if (tracks_changed) {
            g_media.tracks_layout_gen++;
            media_rebuild_track_indices_locked();
            media_rebuild_custom_tag_keys_locked();
            media_rebuild_filtered_sorted_locked();
        }
    }
    g_media.undo_cursor = idx;
    g_media.eof_advanced = 0;
    media_rebind_playlist_ids_locked();

    /* Restore playback state seamlessly when the same track stays active, or reopen when changed. */
    if (dir_changed) {
        /* Folder switch undo: stop old folder's playback and defer restore until new scan completes. */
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
        if (s->has_track && s->active_relpath[0]) {
            g_media.restore_play_pending = 1;
            g_media.restore_play_source = s->play_source;
            g_media.restore_play_pl_idx = s->playlist_playing_idx;
            g_media.restore_play_hash = s->active_hash;
            s8_copy_z(s8_from_cstr(s->active_relpath),
                      g_media.restore_play_relpath, sizeof(g_media.restore_play_relpath));
        }
    } else if (!s->has_track) {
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
                /* Same track: update context & crop without restarting audio (unless MIDI SoundFont changed). */
                g_media.play_source = use_src;
                g_media.playlist_playing_idx = use_pl_idx;
                f32 cs = 0.0f, ce = 0.0f;
                b32 is_auto = 0;
                media_effective_track_duration_locked((u32)tid, &cs, &ce, NULL, &is_auto);
                media_apply_crop_cmd_locked(cs, ce, is_auto);
                media_hot_reload_active_midi_locked();
                if (step_was_playback && g_media.view) {
                    f32 dur = g_media.view->duration_sec > 0.0f
                            ? g_media.view->duration_sec : g_media.tracks[tid].duration_sec;
                    f32 eff_end = (ce > cs + 0.05f) ? ce : dur;
                    f32 clamped = clamp_f32(cs, s->position_sec, Max(cs, eff_end));
                    f32 diff = clamped - g_media.view->position_sec;
                    if (diff < 0.0f) diff = -diff;
                    if (diff > 0.05f) {
                        g_media.cmd_seek_sec = clamped;
                        g_media.cmd_mask |= MEDIA_CMD_BIT_SEEK;
                        g_media.view->position_sec = clamped;
                    }
                    if (s->paused != prev_paused) {
                        media_queue_pause_locked(s->paused);
                    }
                    os_cond_signal(g_media.cv);
                } else if (s->paused != prev_paused && g_media.view) {
                    media_queue_pause_locked(s->paused);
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
        } else {
            /* Unresolvable track in current folder: stop active playback cleanly instead of leaving old track playing. */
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
        u32 gen = __atomic_add_fetch(&g_media.scan_gen, 1u, __ATOMIC_ACQ_REL);
        sreq.gen = gen;
        __atomic_store_n(&g_media.queued_scan_gen, gen, __ATOMIC_RELEASE);
        if (g_media.view) __atomic_store_n(&g_media.view->scan_busy, 1u, __ATOMIC_RELEASE);
        os_worker_submit(g_media.scanner, &sreq);
    }
}

void media_meta_cache_free(MetaCache *mc) {
    if (!mc) return;
    for (u32 i = 0; i < mc->count; ++i) {
        os_mem_free(mc->entries[i].relpath);
        os_mem_free(mc->entries[i].artist);
        os_mem_free(mc->entries[i].album);
        os_mem_free(mc->entries[i].title);
        os_mem_free(mc->entries[i].genre);
        os_mem_free(mc->entries[i].extra_tags);
    }
    os_mem_free(mc->entries);
    os_mem_free(mc->ht);
    MemoryZero(mc, sizeof(*mc));
}

static void meta_cache_rebuild_ht(MetaCache *mc) {
    os_mem_free(mc->ht);
    mc->ht = NULL;
    mc->ht_mask = 0u;
    if (mc->count == 0u || mc->count >= 0x20000000u) return;
    u32 cap = 64u;
    while (cap < mc->count * 2u && cap < 0x40000000u) cap *= 2u;
    i32 *ht = (i32 *)os_mem_alloc((usize)cap * sizeof(i32));
    if (!ht) return;
    for (u32 i = 0; i < cap; ++i) ht[i] = -1;
    u32 mask = cap - 1u;
    for (u32 i = 0; i < mc->count; ++i) {
        u64 h = mc->entries[i].relpath_hash;
        u32 slot = (u32)(h ^ (h >> 32)) & mask;
        for (u32 probe = 0u; probe <= mask; ++probe) {
            u32 idx = (slot + probe) & mask;
            if (ht[idx] < 0) {
                ht[idx] = (i32)i;
                break;
            }
        }
    }
    mc->ht = ht;
    mc->ht_mask = mask;
}

static void meta_cache_push(MetaCache *mc, const char *relpath, u64 size, i64 mtime,
                            f32 dur, u32 rate, u64 hash, u16 year,
                            s8 artist, s8 album, s8 title, s8 genre, s8 extra_tags) {
    if (!relpath || !relpath[0]) return;
    if (mc->count == mc->cap) {
        u32 ncap = mc->cap ? mc->cap * 2u : 256u;
        MetaCacheEntry *grown = (MetaCacheEntry *)os_mem_realloc(mc->entries, (usize)ncap * sizeof(*grown));
        if (!grown) return;
        mc->entries = grown;
        mc->cap = ncap;
    }
    MetaCacheEntry *e = &mc->entries[mc->count++];
    MemoryZero(e, sizeof(*e));
    e->relpath = os_strdup(relpath);
    e->relpath_hash = media_path_hash(relpath);
    e->file_size = size;
    e->mtime_sec = mtime;
    e->duration_sec = dur;
    e->sample_rate = rate > 0u ? rate : 48000u;
    e->content_hash = hash;
    e->year = year;
    char tb[MEDIA_TAG_EXTRA_MAX];
    if (artist.len > 0) {
        s8_copy_z(artist, tb, sizeof(tb));
        e->artist = os_strdup(tb);
    }
    if (album.len > 0) {
        s8_copy_z(album, tb, sizeof(tb));
        e->album = os_strdup(tb);
    }
    if (title.len > 0) {
        s8_copy_z(title, tb, sizeof(tb));
        e->title = os_strdup(tb);
    }
    if (genre.len > 0) {
        s8_copy_z(genre, tb, sizeof(tb));
        e->genre = os_strdup(tb);
    }
    if (extra_tags.len > 0) {
        s8_copy_z(extra_tags, tb, sizeof(tb));
        e->extra_tags = os_strdup(tb);
    }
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
    u8 *data = os_file_read_alloc(path, MB(64), &bytes);
    if (!data) return;

    s8 rem = s8_from_parts(data, (isize)bytes);
    s8_cut_result hdr = s8_cut(rem, '\n');
    rem = hdr.tail;
    s8 hline = hdr.head;
    if (hline.len > 0 && hline.data[hline.len - 1] == '\r') hline.len--;
    s8_cut_result hc = s8_cut(hline, '\t');
    b32 escaped_v2 = 0;
    if (rem.len > 0) {
        s8_cut_result l2 = s8_cut(rem, '\n');
        s8 line2 = l2.head;
        if (line2.len > 0 && line2.data[line2.len - 1] == '\r') line2.len--;
        if (s8_eq(line2, s8_lit("# fc-meta-v2"))) {
            escaped_v2 = 1;
            rem = l2.tail;
        }
    }
    char hdr_root[OS_PATH_MAX];
    if (hc.ok && s8_eq(hc.head, s8_lit("# FastC MediaMeta v2")) &&
        hc.tail.len < (isize)(escaped_v2 ? 2u * sizeof(hdr_root) : sizeof(hdr_root)) &&
        ((escaped_v2 ? media_unescape_s8(hc.tail, hdr_root, sizeof(hdr_root))
                     : (s8_copy_z(hc.tail, hdr_root, sizeof(hdr_root)), 0u)),
         media_path_eq(hdr_root, root))) {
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
            s8_cut_result c5 = s8_cut(c4.tail, '\t');
            s8_cut_result c6 = s8_cut(c5.tail, '\t');
            s8_cut_result c7 = s8_cut(c6.tail, '\t');
            s8_cut_result c8 = s8_cut(c7.tail, '\t');
            s8_cut_result c9 = s8_cut(c8.tail, '\t');
            s8_cut_result c10 = s8_cut(c9.tail, '\t');
            if (!c0.ok || !c1.ok || !c2.ok || !c3.ok || !c4.ok ||
                !c5.ok || !c6.ok || !c7.ok || !c8.ok || !c9.ok || !c10.ok ||
                c10.tail.len == 0) continue;
            i64 fsz = 0;
            i64 mtime = 0;
            i64 rate = 48000;
            i64 yr = 0;
            if (!s8_parse_i64(c0.head, &fsz) || fsz < 0 || !s8_parse_i64(c1.head, &mtime)) continue;
            f32 dur = media_parse_f32_s8(c2.head);
            if (!media_f32_finite(dur) || dur < 0.0f || dur > 86400.0f * 30.0f) dur = 0.0f;
            s8_parse_i64(c3.head, &rate);
            u64 chash = media_parse_hex_u64(c4.head);
            s8_parse_i64(c5.head, &yr);
            char rel[OS_PATH_MAX];
            if (escaped_v2) {
                char u_art[MEDIA_TAG_EXTRA_MAX];
                char u_alb[MEDIA_TAG_EXTRA_MAX];
                char u_ttl[MEDIA_TAG_EXTRA_MAX];
                char u_gnr[MEDIA_TAG_EXTRA_MAX];
                char u_ext[MEDIA_TAG_EXTRA_MAX];
                usize la = media_unescape_s8(c6.head, u_art, sizeof(u_art));
                usize lb = media_unescape_s8(c7.head, u_alb, sizeof(u_alb));
                usize lt = media_unescape_s8(c8.head, u_ttl, sizeof(u_ttl));
                usize lg = media_unescape_s8(c9.head, u_gnr, sizeof(u_gnr));
                usize le = media_unescape_s8(c10.head, u_ext, sizeof(u_ext));
                media_unescape_s8(c10.tail, rel, sizeof(rel));
                meta_cache_push(mc, rel, (u64)fsz, mtime, dur, (u32)(rate > 0 ? rate : 48000), chash,
                                (u16)((yr >= 0 && yr <= 9999) ? yr : 0),
                                s8_from_parts((u8 *)u_art, (isize)la),
                                s8_from_parts((u8 *)u_alb, (isize)lb),
                                s8_from_parts((u8 *)u_ttl, (isize)lt),
                                s8_from_parts((u8 *)u_gnr, (isize)lg),
                                s8_from_parts((u8 *)u_ext, (isize)le));
            } else {
                s8_copy_z(c10.tail, rel, sizeof(rel));
                meta_cache_push(mc, rel, (u64)fsz, mtime, dur, (u32)(rate > 0 ? rate : 48000), chash,
                                (u16)((yr >= 0 && yr <= 9999) ? yr : 0),
                                c6.head, c7.head, c8.head, c9.head, c10.head);
            }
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
    if (!os_file_write_atomic(path, data, len)) {
        os_stderr_fmt("media: failed to save metadata cache to %s\n", path);
    }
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

