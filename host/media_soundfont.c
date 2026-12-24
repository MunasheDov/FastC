#include "media_internal.h"

b32 media_is_soundfont_filename(const char *name) {
    if (!name || !name[0]) return 0;
    return (media_cstr_ends_with_ci(name, ".sf2") ||
            media_cstr_ends_with_ci(name, ".sf3")) ? 1 : 0;
}

void media_sf_stem_from_path(const char *path, char *out, usize cap) {
    if (!out || cap == 0u) return;
    out[0] = '\0';
    if (!path || !path[0]) return;
    if (cstr_eq(path, MEDIA_SF_OPL3_REF)) {
        s8_copy_z(s8_lit("OPL3 FM"), out, cap);
        return;
    }
    const char *base = media_basename(path);
    usize len = cstr_len(base);
    if (len > 4u && (media_cstr_ends_with_ci(base, ".sf2") ||
                     media_cstr_ends_with_ci(base, ".sf3"))) {
        len -= 4u;
    }
    if (len >= cap) len = cap - 1u;
    MemoryCopy(out, base, len);
    out[len] = '\0';
}

void media_free_sf_user_entries(SoundFontUserEntry *arr, u32 count) {
    if (!arr) return;
    for (u32 i = 0; i < count; ++i) {
        os_mem_free(arr[i].path);
    }
    os_mem_free(arr);
}

void media_free_sf_hidden(char **arr, u32 count) {
    if (!arr) return;
    for (u32 i = 0; i < count; ++i) {
        os_mem_free(arr[i]);
    }
    os_mem_free(arr);
}

b32 media_sf_is_hidden_locked(const char *path) {
    if (!path || !path[0]) return 0;
    for (u32 i = 0; i < g_media.sf_hidden_count; ++i) {
        if (g_media.sf_hidden[i] && media_path_eq(g_media.sf_hidden[i], path)) return 1;
    }
    return 0;
}

void media_sf_add_hidden_locked(const char *path) {
    if (!path || !path[0]) return;
    if (media_sf_is_hidden_locked(path)) return;
    if (g_media.sf_hidden_count == g_media.sf_hidden_cap) {
        u32 next_cap = g_media.sf_hidden_cap ? g_media.sf_hidden_cap * 2u : 16u;
        char **grown = (char **)os_mem_realloc(g_media.sf_hidden, (usize)next_cap * sizeof(*grown));
        if (!grown) return;
        g_media.sf_hidden = grown;
        g_media.sf_hidden_cap = next_cap;
    }
    char *dup = os_strdup(path);
    if (!dup) return;
    g_media.sf_hidden[g_media.sf_hidden_count++] = dup;
}

void media_sf_unhide_locked(const char *path) {
    if (!path || !path[0]) return;
    u32 w = 0u;
    for (u32 i = 0; i < g_media.sf_hidden_count; ++i) {
        if (g_media.sf_hidden[i] && media_path_eq(g_media.sf_hidden[i], path)) {
            os_mem_free(g_media.sf_hidden[i]);
        } else {
            if (w != i) g_media.sf_hidden[w] = g_media.sf_hidden[i];
            w++;
        }
    }
    g_media.sf_hidden_count = w;
}

void media_free_sf_overrides(TrackSoundFontOverride *arr, u32 count) {
    if (!arr) return;
    for (u32 i = 0; i < count; ++i) {
        os_mem_free(arr[i].relpath);
        os_mem_free(arr[i].sf_ref);
    }
    os_mem_free(arr);
}

void media_sf_upsert_user_locked(const char *path, u64 hash, u64 size) {
    if (!path || !path[0]) return;
    for (u32 i = 0; i < g_media.sf_user_count; ++i) {
        if (g_media.sf_users[i].path && media_path_eq(g_media.sf_users[i].path, path)) {
            if (hash != 0ULL) g_media.sf_users[i].content_hash = hash;
            if (size != 0ULL) g_media.sf_users[i].file_size = size;
            return;
        }
    }
    if (g_media.sf_user_count == g_media.sf_user_cap) {
        u32 next_cap = g_media.sf_user_cap ? g_media.sf_user_cap * 2u : 16u;
        SoundFontUserEntry *grown = (SoundFontUserEntry *)os_mem_realloc(
            g_media.sf_users, (usize)next_cap * sizeof(*grown));
        if (!grown) return;
        g_media.sf_users = grown;
        g_media.sf_user_cap = next_cap;
    }
    char *dup_path = os_strdup(path);
    if (!dup_path) return;
    SoundFontUserEntry *e = &g_media.sf_users[g_media.sf_user_count++];
    MemoryZero(e, sizeof(*e));
    e->path = dup_path;
    e->content_hash = hash;
    e->file_size = size;
}

TrackSoundFontOverride *media_sf_find_override_locked(const char *relpath, u64 content_hash) {
    if (relpath && relpath[0]) {
        for (u32 i = 0; i < g_media.sf_override_count; ++i) {
            if (g_media.sf_overrides[i].relpath &&
                media_path_eq(g_media.sf_overrides[i].relpath, relpath)) {
                return &g_media.sf_overrides[i];
            }
        }
    }
    if (content_hash != 0ULL) {
        for (u32 i = 0; i < g_media.sf_override_count; ++i) {
            if (g_media.sf_overrides[i].content_hash == content_hash) {
                /* Only fall back to hash match when the stored relpath is no longer a live distinct track
                 * (rename resilience without aliasing two byte-identical files). */
                const char *stored_rel = g_media.sf_overrides[i].relpath;
                if (stored_rel && stored_rel[0] && relpath && relpath[0] &&
                    !media_path_eq(stored_rel, relpath)) {
                    i32 other_tid = media_resolve_track_id_locked(stored_rel, 0ULL, NULL);
                    if (other_tid >= 0 && (u32)other_tid < g_media.track_count &&
                        !g_media.tracks[other_tid].missing) {
                        continue;
                    }
                }
                return &g_media.sf_overrides[i];
            }
        }
    }
    return NULL;
}

void media_sf_upsert_override_locked(const char *relpath, u64 content_hash,
                                     const char *sf_ref, u64 sf_hash, u64 sf_size) {
    if ((!relpath || !relpath[0]) && content_hash == 0ULL) return;
    if (!sf_ref || !sf_ref[0]) {
        media_sf_remove_override_locked(relpath, content_hash);
        return;
    }
    TrackSoundFontOverride *ex = media_sf_find_override_locked(relpath, content_hash);
    if (ex) {
        if (relpath && relpath[0] && (!ex->relpath || !media_path_eq(ex->relpath, relpath))) {
            char *dup_rel = os_strdup(relpath);
            if (dup_rel) {
                os_mem_free(ex->relpath);
                ex->relpath = dup_rel;
            }
        }
        if (content_hash != 0ULL) ex->content_hash = content_hash;
        {
            char *dup_ref = os_strdup(sf_ref);
            if (dup_ref) {
                os_mem_free(ex->sf_ref);
                ex->sf_ref = dup_ref;
            }
        }
        ex->sf_hash = sf_hash;
        ex->sf_size = sf_size;
        return;
    }
    if (g_media.sf_override_count == g_media.sf_override_cap) {
        u32 next_cap = g_media.sf_override_cap ? g_media.sf_override_cap * 2u : 16u;
        TrackSoundFontOverride *grown = (TrackSoundFontOverride *)os_mem_realloc(
            g_media.sf_overrides, (usize)next_cap * sizeof(*grown));
        if (!grown) return;
        g_media.sf_overrides = grown;
        g_media.sf_override_cap = next_cap;
    }
    char *dup_rel = os_strdup(relpath ? relpath : "");
    char *dup_ref = os_strdup(sf_ref);
    if (!dup_rel || !dup_ref) {
        os_mem_free(dup_rel);
        os_mem_free(dup_ref);
        return;
    }
    TrackSoundFontOverride *e = &g_media.sf_overrides[g_media.sf_override_count++];
    MemoryZero(e, sizeof(*e));
    e->relpath = dup_rel;
    e->content_hash = content_hash;
    e->sf_ref = dup_ref;
    e->sf_hash = sf_hash;
    e->sf_size = sf_size;
}

void media_sf_remove_override_locked(const char *relpath, u64 content_hash) {
    TrackSoundFontOverride *ex = media_sf_find_override_locked(relpath, content_hash);
    if (!ex) return;
    u32 idx = (u32)(ex - g_media.sf_overrides);
    os_mem_free(g_media.sf_overrides[idx].relpath);
    os_mem_free(g_media.sf_overrides[idx].sf_ref);
    for (u32 i = idx + 1u; i < g_media.sf_override_count; ++i) {
        g_media.sf_overrides[i - 1u] = g_media.sf_overrides[i];
    }
    g_media.sf_override_count--;
}

void media_sf_rewrite_track_identity_locked(const char *old_rel, const char *new_rel,
                                            u64 old_hash, u64 new_hash) {
    if (!old_rel || !old_rel[0]) return;
    const char *dst_rel = (new_rel && new_rel[0]) ? new_rel : old_rel;
    b32 path_changed = !cstr_eq(old_rel, dst_rel) ? 1 : 0;
    b32 hash_changed = (new_hash != 0ULL && new_hash != old_hash) ? 1 : 0;
    if (!path_changed && !hash_changed) return;
    for (u32 i = 0; i < g_media.sf_override_count; ++i) {
        if (g_media.sf_overrides[i].relpath &&
            media_path_eq(g_media.sf_overrides[i].relpath, old_rel)) {
            if (path_changed) {
                char *dup_rel = os_strdup(dst_rel);
                if (dup_rel) {
                    os_mem_free(g_media.sf_overrides[i].relpath);
                    g_media.sf_overrides[i].relpath = dup_rel;
                }
            }
            if (hash_changed) g_media.sf_overrides[i].content_hash = new_hash;
        }
    }
}

void media_sf_rewrite_track_relpath_locked(const char *old_rel, const char *new_rel) {
    media_sf_rewrite_track_identity_locked(old_rel, new_rel, 0ULL, 0ULL);
}

/* ---- Auto-Discovery & Self-Healing ---- */

static u8 media_sf_name_priority(const char *fname, u8 base_prio) {
    u8 p = base_prio;
    if (media_cstr_contains_ci(fname, "default")) {
        if (p < 85u) p = 85u;
    } else if (media_cstr_contains_ci(fname, "fluidr3")) {
        if (p < 78u) p = 78u;
    } else if (media_cstr_contains_ci(fname, "musescore_general")) {
        if (p < 76u) p = 76u;
    } else if (media_cstr_contains_ci(fname, "generaluser")) {
        if (p < 74u) p = 74u;
    } else if (media_cstr_contains_ci(fname, "sgm")) {
        if (p < 72u) p = 72u;
    } else if (media_cstr_contains_ci(fname, "timgm")) {
        if (p < 70u) p = 70u;
    }
    if (media_cstr_ends_with_ci(fname, ".sf2") && p < 98u) {
        p = (u8)(p + 1u);
    }
    return p;
}

static void media_sf_catalog_add_or_merge_locked(const char *raw_path, const char *entry_name,
                                                 u64 file_size, u64 content_hash,
                                                 u8 source, u8 missing, u8 base_prio) {
    if (!raw_path || !raw_path[0]) return;
    char norm[OS_PATH_MAX];
    char resolved[OS_PATH_MAX];
    media_normalize_input_path(raw_path, norm, sizeof(norm));
    if (!norm[0]) return;
    const char *canon = (!missing && os_path_realpath(norm, resolved, sizeof(resolved))) ? resolved : norm;
    if (cstr_len(canon) >= MEDIA_PATH_MAX) return;
    if (source != MEDIA_SF_SRC_USER_ADDED && media_sf_is_hidden_locked(canon)) return;

    u8 prio = media_sf_name_priority(entry_name && entry_name[0] ? entry_name : media_basename(canon), base_prio);

    for (u32 i = 0; i < g_media.sf_catalog_count; ++i) {
        SoundFontItem *it = &g_media.sf_catalog[i];
        if (media_path_eq(it->path, canon)) {
            if (prio > it->priority) it->priority = prio;
            if (!missing && it->missing) {
                it->missing = 0u;
                it->file_size = file_size;
            }
            if (content_hash != 0ULL && it->content_hash == 0ULL) it->content_hash = content_hash;
            if (source == MEDIA_SF_SRC_USER_ADDED) it->source = MEDIA_SF_SRC_USER_ADDED;
            return;
        }
    }

    /* Deduplicate byte-identical SoundFont copies across different discovery directories,
     * but never hide a user-added SoundFont or an actively referenced default/override path. */
    b32 is_active_ref = (source == MEDIA_SF_SRC_USER_ADDED) ||
                        (g_media.sf_default_ref[0] && media_path_eq(g_media.sf_default_ref, canon));
    if (!is_active_ref) {
        for (u32 i = 0; i < g_media.sf_override_count; ++i) {
            if (g_media.sf_overrides[i].sf_ref &&
                media_path_eq(g_media.sf_overrides[i].sf_ref, canon)) {
                is_active_ref = 1;
                break;
            }
        }
    }
    if (!missing && file_size > 0ULL && !is_active_ref) {
        u64 probe_hash = content_hash;
        for (u32 i = 0; i < g_media.sf_catalog_count; ++i) {
            SoundFontItem *it = &g_media.sf_catalog[i];
            if (it->missing || it->file_size != file_size) continue;
            if (probe_hash == 0ULL) {
                probe_hash = media_hash_audio_file_fast(canon, file_size);
                if (probe_hash == 0ULL) break;
            }
            if (it->content_hash == 0ULL) {
                it->content_hash = media_hash_audio_file_fast(it->path, it->file_size);
            }
            if (it->content_hash == probe_hash) {
                if (prio > it->priority) it->priority = prio;
                if (source == MEDIA_SF_SRC_USER_ADDED) it->source = MEDIA_SF_SRC_USER_ADDED;
                return;
            }
        }
        content_hash = probe_hash;
    }

    if (g_media.sf_catalog_count == g_media.sf_catalog_cap) {
        u32 next_cap = g_media.sf_catalog_cap ? g_media.sf_catalog_cap * 2u : 16u;
        SoundFontItem *grown = (SoundFontItem *)os_mem_realloc(
            g_media.sf_catalog, (usize)next_cap * sizeof(*grown));
        if (!grown) return;
        g_media.sf_catalog = grown;
        g_media.sf_catalog_cap = next_cap;
    }

    SoundFontItem *it = &g_media.sf_catalog[g_media.sf_catalog_count++];
    MemoryZero(it, sizeof(*it));
    media_sf_stem_from_path(canon, it->name, sizeof(it->name));
    s8_copy_z(s8_from_cstr(canon), it->path, sizeof(it->path));
    it->file_size = file_size;
    it->content_hash = content_hash;
    it->source = source;
    it->missing = missing;
    it->priority = prio;
}

static void media_sf_scan_dir_locked(const char *dir_path, u8 source, u8 base_prio) {
    if (!dir_path || !dir_path[0]) return;
    OsDir *d = os_dir_open(dir_path);
    if (!d) return;
    char ename[512];
    OsStat st;
    u32 entries = 0u;
    while (entries < 16384u && os_dir_next_stat(d, ename, sizeof(ename), &st)) {
        entries++;
        if (ename[0] == '.' || !st.exists || !st.is_file) continue;
        if (!media_is_soundfont_filename(ename)) continue;
        char full[OS_PATH_MAX];
        usize dlen = cstr_len(dir_path);
        if (dlen > 0u && dir_path[dlen - 1u] == '/') {
            if (cstr_fmt(full, sizeof(full), "%s%s", dir_path, ename) >= sizeof(full)) continue;
        } else {
            if (cstr_fmt(full, sizeof(full), "%s/%s", dir_path, ename) >= sizeof(full)) continue;
        }
        if (!media_codec_probe_soundfont(full)) continue;
        media_sf_catalog_add_or_merge_locked(full, ename, st.size, 0ULL, source, 0u, base_prio);
    }
    os_dir_close(d);
}

static void media_sf_rewrite_sf_refs_locked(const char *old_path, const char *new_path,
                                            u64 new_hash, u64 new_size) {
    if (!old_path || !old_path[0] || !new_path || !new_path[0]) return;
    if (g_media.sf_default_ref[0] && media_path_eq(g_media.sf_default_ref, old_path)) {
        s8_copy_z(s8_from_cstr(new_path), g_media.sf_default_ref, sizeof(g_media.sf_default_ref));
    }
    for (u32 i = 0; i < g_media.sf_override_count; ++i) {
        if (g_media.sf_overrides[i].sf_ref &&
            media_path_eq(g_media.sf_overrides[i].sf_ref, old_path)) {
            char *dup_ref = os_strdup(new_path);
            if (dup_ref) {
                os_mem_free(g_media.sf_overrides[i].sf_ref);
                g_media.sf_overrides[i].sf_ref = dup_ref;
            }
            if (new_hash != 0ULL) g_media.sf_overrides[i].sf_hash = new_hash;
            if (new_size != 0ULL) g_media.sf_overrides[i].sf_size = new_size;
        }
    }
    /* Keep Undo/Redo snapshots in sync with renamed/relocated SoundFonts so Ctrl+Z/Y never restores dead paths. */
    for (i32 u = 0; u < g_media.undo_count; ++u) {
        MediaUndoSnap *s = &g_media.undo_snaps[u];
        if (s->sf_default_ref[0] && media_path_eq(s->sf_default_ref, old_path)) {
            s8_copy_z(s8_from_cstr(new_path), s->sf_default_ref, sizeof(s->sf_default_ref));
        }
        for (u32 i = 0; i < s->sf_user_count; ++i) {
            if (s->sf_users[i].path && media_path_eq(s->sf_users[i].path, old_path)) {
                char *dup_p = os_strdup(new_path);
                if (dup_p) {
                    os_mem_free(s->sf_users[i].path);
                    s->sf_users[i].path = dup_p;
                }
                if (new_hash != 0ULL) s->sf_users[i].content_hash = new_hash;
                if (new_size != 0ULL) s->sf_users[i].file_size = new_size;
            }
        }
        for (u32 i = 0; i < s->sf_hidden_count; ++i) {
            if (s->sf_hidden[i] && media_path_eq(s->sf_hidden[i], old_path)) {
                char *dup_p = os_strdup(new_path);
                if (dup_p) {
                    os_mem_free(s->sf_hidden[i]);
                    s->sf_hidden[i] = dup_p;
                }
            }
        }
        for (u32 i = 0; i < s->sf_override_count; ++i) {
            if (s->sf_overrides[i].sf_ref && media_path_eq(s->sf_overrides[i].sf_ref, old_path)) {
                char *dup_ref = os_strdup(new_path);
                if (dup_ref) {
                    os_mem_free(s->sf_overrides[i].sf_ref);
                    s->sf_overrides[i].sf_ref = dup_ref;
                }
                if (new_hash != 0ULL) s->sf_overrides[i].sf_hash = new_hash;
                if (new_size != 0ULL) s->sf_overrides[i].sf_size = new_size;
            }
        }
    }
}

static i32 media_sf_find_heal_candidate_locked(const char *missing_path, u64 want_hash, u64 want_size) {
    if (want_hash != 0ULL) {
        for (u32 i = 0; i < g_media.sf_catalog_count; ++i) {
            SoundFontItem *it = &g_media.sf_catalog[i];
            if (it->missing) continue;
            if (it->content_hash == 0ULL) {
                it->content_hash = media_hash_audio_file_fast(it->path, it->file_size);
            }
            if (it->content_hash == want_hash) return (i32)i;
        }
    }
    if (missing_path && missing_path[0] && want_size > 0ULL) {
        for (u32 i = 0; i < g_media.sf_catalog_count; ++i) {
            SoundFontItem *it = &g_media.sf_catalog[i];
            if (it->missing) continue;
            if (it->file_size == want_size && media_basename_eq(it->path, missing_path)) {
                return (i32)i;
            }
        }
    }
    /* Do NOT match by basename alone when neither content_hash nor file_size is known,
     * so unmounted drives never silently rewrite user overrides to a different SoundFont. */
    return -1;
}

void media_sf_discover_and_heal_locked(b32 *out_healed) {
    if (out_healed) *out_healed = 0;
    g_media.sf_catalog_count = 0u;

    /* 1. Explicit FASTC_SOUNDFONT env var (file or dir) takes top priority. */
    char env_sf[OS_PATH_MAX];
    if (os_env_get("FASTC_SOUNDFONT", env_sf, sizeof(env_sf)) && env_sf[0]) {
        char norm[OS_PATH_MAX];
        media_normalize_input_path(env_sf, norm, sizeof(norm));
        OsStat st;
        if (norm[0] && os_stat(norm, &st) && st.exists) {
            if (st.is_dir) {
                media_sf_scan_dir_locked(norm, MEDIA_SF_SRC_USER_DIR, 90u);
            } else if (st.is_file && media_is_soundfont_filename(norm) &&
                       media_codec_probe_soundfont(norm)) {
                media_sf_catalog_add_or_merge_locked(norm, media_basename(norm),
                                                     st.size, 0ULL, MEDIA_SF_SRC_USER_DIR, 0u, 96u);
            }
        }
    }

    /* 2. Active music_dir (users often drop .sf2/.sf3 alongside their MIDI library). */
    if (g_media.view && g_media.view->music_dir[0]) {
        media_sf_scan_dir_locked(g_media.view->music_dir, MEDIA_SF_SRC_MUSIC_DIR, 45u);
    }

    /* 3. App-private soundfonts dir (<app_data_dir>/soundfonts). */
    const char *app = g_media.app_name[0] ? g_media.app_name : "musicplayer";
    char app_dir[OS_PATH_MAX];
    if (os_app_data_dir(app, app_dir, sizeof(app_dir))) {
        char sf_app_dir[OS_PATH_MAX];
        if (cstr_fmt(sf_app_dir, sizeof(sf_app_dir), "%s/soundfonts", app_dir) < sizeof(sf_app_dir)) {
            media_sf_scan_dir_locked(sf_app_dir, MEDIA_SF_SRC_USER_DIR, 55u);
        }
    }

    /* 4. Standard OS & user SoundFont directories (skippable in deterministic tests). */
    char no_sys[16];
    b32 skip_sys = (os_env_get("FASTC_SOUNDFONT_NO_SYSTEM", no_sys, sizeof(no_sys)) &&
                    no_sys[0] && no_sys[0] != '0') ? 1 : 0;
    if (!skip_sys) {
#ifdef _WIN32
        char env_buf[OS_PATH_MAX];
        char cand[OS_PATH_MAX];
        if (os_env_get("USERPROFILE", env_buf, sizeof(env_buf)) && env_buf[0]) {
            char norm_home[OS_PATH_MAX];
            media_normalize_input_path(env_buf, norm_home, sizeof(norm_home));
            static const char *const WIN_USER_SUBS[] = {
                "Documents/SoundFonts",
                "Documents/MuseScore4/SoundFonts",
                "Documents/MuseScore3/SoundFonts",
                "Music/SoundFonts",
            };
            for (usize i = 0; i < ArrayCount(WIN_USER_SUBS); ++i) {
                if (cstr_fmt(cand, sizeof(cand), "%s/%s", norm_home, WIN_USER_SUBS[i]) < sizeof(cand)) {
                    media_sf_scan_dir_locked(cand, MEDIA_SF_SRC_USER_DIR, 50u);
                }
            }
        }
        if (os_env_get("ProgramData", env_buf, sizeof(env_buf)) && env_buf[0]) {
            char norm_pd[OS_PATH_MAX];
            media_normalize_input_path(env_buf, norm_pd, sizeof(norm_pd));
            static const char *const WIN_PD_SUBS[] = {
                "SoundFonts",
                "CoolSoft/VirtualMIDISynth",
            };
            for (usize i = 0; i < ArrayCount(WIN_PD_SUBS); ++i) {
                if (cstr_fmt(cand, sizeof(cand), "%s/%s", norm_pd, WIN_PD_SUBS[i]) < sizeof(cand)) {
                    media_sf_scan_dir_locked(cand, MEDIA_SF_SRC_SYSTEM, 40u);
                }
            }
        }
        if (os_env_get("ProgramFiles", env_buf, sizeof(env_buf)) && env_buf[0]) {
            char norm_pf[OS_PATH_MAX];
            media_normalize_input_path(env_buf, norm_pf, sizeof(norm_pf));
            static const char *const WIN_PF_SUBS[] = {
                "MuseScore 4/sound",
                "MuseScore 3/sound",
            };
            for (usize i = 0; i < ArrayCount(WIN_PF_SUBS); ++i) {
                if (cstr_fmt(cand, sizeof(cand), "%s/%s", norm_pf, WIN_PF_SUBS[i]) < sizeof(cand)) {
                    media_sf_scan_dir_locked(cand, MEDIA_SF_SRC_SYSTEM, 40u);
                }
            }
        }
#else
        static const char *const POSIX_SYS_DIRS[] = {
            "/usr/share/sounds/sf2",
            "/usr/share/sounds/sf3",
            "/usr/share/soundfonts",
            "/usr/local/share/sounds/sf2",
            "/usr/local/share/soundfonts",
        };
        for (usize i = 0; i < ArrayCount(POSIX_SYS_DIRS); ++i) {
            media_sf_scan_dir_locked(POSIX_SYS_DIRS[i], MEDIA_SF_SRC_SYSTEM, 40u);
        }
        char home[OS_PATH_MAX];
        if (os_env_get("HOME", home, sizeof(home)) && home[0]) {
            char cand[OS_PATH_MAX];
            static const char *const POSIX_USER_SUBS[] = {
                ".local/share/soundfonts",
                ".soundfonts",
                "Documents/SoundFonts",
                "Documents/MuseScore4/SoundFonts",
                "Documents/MuseScore3/SoundFonts",
                "Music/SoundFonts",
            };
            for (usize i = 0; i < ArrayCount(POSIX_USER_SUBS); ++i) {
                if (cstr_fmt(cand, sizeof(cand), "%s/%s", home, POSIX_USER_SUBS[i]) < sizeof(cand)) {
                    media_sf_scan_dir_locked(cand, MEDIA_SF_SRC_USER_DIR, 50u);
                }
            }
        }
#endif
    }

    /* 5. Reconcile user-added SoundFonts: verify presence, refresh hash, or self-heal relocations. */
    b32 healed = 0;
    for (u32 i = 0; i < g_media.sf_user_count; ++i) {
        SoundFontUserEntry *u = &g_media.sf_users[i];
        if (!u->path || !u->path[0]) continue;
        OsStat st;
        if (os_stat(u->path, &st) && st.exists && st.is_file && media_codec_probe_soundfont(u->path)) {
            if (u->content_hash == 0ULL) {
                u->content_hash = media_hash_audio_file_fast(u->path, st.size);
            }
            u->file_size = st.size;
            media_sf_catalog_add_or_merge_locked(u->path, media_basename(u->path),
                                                 st.size, u->content_hash,
                                                 MEDIA_SF_SRC_USER_ADDED, 0u, 60u);
        } else {
            i32 cand_idx = media_sf_find_heal_candidate_locked(u->path, u->content_hash, u->file_size);
            if (cand_idx >= 0) {
                SoundFontItem *hit = &g_media.sf_catalog[cand_idx];
                char old_p[MEDIA_PATH_MAX];
                s8_copy_z(s8_from_cstr(u->path), old_p, sizeof(old_p));
                {
                    char *dup_path = os_strdup(hit->path);
                    if (dup_path) {
                        os_mem_free(u->path);
                        u->path = dup_path;
                    }
                }
                u->file_size = hit->file_size;
                if (hit->content_hash != 0ULL) u->content_hash = hit->content_hash;
                hit->source = MEDIA_SF_SRC_USER_ADDED;
                if (hit->priority < 61u) hit->priority = 61u;
                media_sf_rewrite_sf_refs_locked(old_p, hit->path, u->content_hash, u->file_size);
                healed = 1;
            } else {
                media_sf_catalog_add_or_merge_locked(u->path, media_basename(u->path),
                                                     u->file_size, u->content_hash,
                                                     MEDIA_SF_SRC_USER_ADDED, 1u, 1u);
            }
        }
    }

    /* 6. Heal sf_default_ref and per-song overrides if their referenced path moved. */
    if (g_media.sf_default_ref[0] && !cstr_eq(g_media.sf_default_ref, MEDIA_SF_OPL3_REF)) {
        OsStat st;
        if (!os_stat(g_media.sf_default_ref, &st) || !st.exists || !st.is_file) {
            u64 def_hash = 0ULL;
            u64 def_size = 0ULL;
            for (u32 i = 0; i < g_media.sf_user_count; ++i) {
                if (g_media.sf_users[i].path && media_path_eq(g_media.sf_users[i].path, g_media.sf_default_ref)) {
                    def_hash = g_media.sf_users[i].content_hash;
                    def_size = g_media.sf_users[i].file_size;
                    break;
                }
            }
            i32 cand = media_sf_find_heal_candidate_locked(g_media.sf_default_ref, def_hash, def_size);
            if (cand >= 0) {
                const SoundFontItem *hit = &g_media.sf_catalog[cand];
                char old_def[MEDIA_PATH_MAX];
                s8_copy_z(s8_from_cstr(g_media.sf_default_ref), old_def, sizeof(old_def));
                media_sf_rewrite_sf_refs_locked(old_def, hit->path, hit->content_hash, hit->file_size);
                healed = 1;
            }
        }
    }
    for (u32 i = 0; i < g_media.sf_override_count; ++i) {
        TrackSoundFontOverride *ov = &g_media.sf_overrides[i];
        if (!ov->sf_ref || !ov->sf_ref[0] || cstr_eq(ov->sf_ref, MEDIA_SF_OPL3_REF)) continue;
        OsStat st;
        if (!os_stat(ov->sf_ref, &st) || !st.exists || !st.is_file) {
            i32 cand = media_sf_find_heal_candidate_locked(ov->sf_ref, ov->sf_hash, ov->sf_size);
            if (cand >= 0) {
                SoundFontItem *hit = &g_media.sf_catalog[cand];
                char old_ref[MEDIA_PATH_MAX];
                s8_copy_z(s8_from_cstr(ov->sf_ref), old_ref, sizeof(old_ref));
                media_sf_rewrite_sf_refs_locked(old_ref, hit->path, hit->content_hash, hit->file_size);
                healed = 1;
            }
        } else if (ov->sf_hash == 0ULL) {
            ov->sf_hash = media_hash_audio_file_fast(ov->sf_ref, st.size);
            ov->sf_size = st.size;
        }
    }

    /* 7. Pick highest-priority live SoundFont for Auto mode. */
    g_media.sf_auto_path[0] = '\0';
    s8_copy_z(s8_lit("OPL3 FM"), g_media.sf_auto_name, sizeof(g_media.sf_auto_name));
    i32 best_idx = -1;
    for (u32 i = 0; i < g_media.sf_catalog_count; ++i) {
        const SoundFontItem *it = &g_media.sf_catalog[i];
        if (it->missing) continue;
        if (best_idx < 0 ||
            it->priority > g_media.sf_catalog[best_idx].priority ||
            (it->priority == g_media.sf_catalog[best_idx].priority &&
             media_cstr_cmp_ci(it->name, g_media.sf_catalog[best_idx].name) < 0)) {
            best_idx = (i32)i;
        }
    }
    if (best_idx >= 0) {
        s8_copy_z(s8_from_cstr(g_media.sf_catalog[best_idx].path),
                  g_media.sf_auto_path, sizeof(g_media.sf_auto_path));
        s8_copy_z(s8_from_cstr(g_media.sf_catalog[best_idx].name),
                  g_media.sf_auto_name, sizeof(g_media.sf_auto_name));
    }

    /* 8. Sort catalog cleanly: live entries alphabetically by name, missing entries last. */
    for (u32 i = 1u; i < g_media.sf_catalog_count; ++i) {
        SoundFontItem key = g_media.sf_catalog[i];
        u32 j = i;
        while (j > 0u) {
            const SoundFontItem *prev = &g_media.sf_catalog[j - 1u];
            b32 prev_after = 0;
            if (prev->missing != key.missing) {
                prev_after = prev->missing > key.missing;
            } else {
                int cmp = media_cstr_cmp_ci(prev->name, key.name);
                if (cmp != 0) prev_after = cmp > 0;
                else prev_after = media_cstr_cmp_ci(prev->path, key.path) > 0;
            }
            if (!prev_after) break;
            g_media.sf_catalog[j] = g_media.sf_catalog[j - 1u];
            j--;
        }
        g_media.sf_catalog[j] = key;
    }

    /* 9. Populate O(1) SF2/SF3 INFO metadata for live catalog entries. */
    for (u32 i = 0; i < g_media.sf_catalog_count; ++i) {
        SoundFontItem *it = &g_media.sf_catalog[i];
        if (it->missing) continue;
        MediaSoundFontInfo info;
        if (media_codec_probe_soundfont_info(it->path, &info)) {
            s8_copy_z(s8_from_cstr(info.bank_name), it->bank_name, sizeof(it->bank_name));
            s8_copy_z(s8_from_cstr(info.author), it->author, sizeof(it->author));
            s8_copy_z(s8_from_cstr(info.comment), it->comment, sizeof(it->comment));
            it->preset_count = info.preset_count;
            it->ver_major = info.ver_major;
            it->ver_minor = info.ver_minor;
            it->is_sf3 = info.is_sf3 ? 1u : 0u;
        }
    }

    if (out_healed) *out_healed = healed;
}

static b32 media_sf_ref_is_live_file_locked(const char *path) {
    if (!path || !path[0] || cstr_eq(path, MEDIA_SF_OPL3_REF)) return 0;
    for (u32 i = 0; i < g_media.sf_catalog_count; ++i) {
        if (media_path_eq(g_media.sf_catalog[i].path, path)) {
            return g_media.sf_catalog[i].missing ? 0 : 1;
        }
    }
    OsStat st;
    return (os_stat(path, &st) && st.exists && st.is_file && media_codec_probe_soundfont(path)) ? 1 : 0;
}

static void media_sf_resolve_global_locked(char *out_path, usize path_cap,
                                           char *out_name, usize name_cap,
                                           b32 *out_missing) {
    if (out_path && path_cap > 0u) out_path[0] = '\0';
    if (out_name && name_cap > 0u) s8_copy_z(s8_lit("OPL3 FM"), out_name, name_cap);
    if (out_missing) *out_missing = 0;

    if (cstr_eq(g_media.sf_default_ref, MEDIA_SF_OPL3_REF)) {
        return;
    }
    if (g_media.sf_default_ref[0]) {
        if (media_sf_ref_is_live_file_locked(g_media.sf_default_ref)) {
            if (out_path) s8_copy_z(s8_from_cstr(g_media.sf_default_ref), out_path, path_cap);
            if (out_name) media_sf_stem_from_path(g_media.sf_default_ref, out_name, name_cap);
            return;
        }
        if (out_missing) *out_missing = 1;
    }
    if (g_media.sf_auto_path[0]) {
        if (out_path) s8_copy_z(s8_from_cstr(g_media.sf_auto_path), out_path, path_cap);
        if (out_name) s8_copy_z(s8_from_cstr(g_media.sf_auto_name), out_name, name_cap);
    }
}

void media_sf_resolve_for_track_locked(const char *relpath, u64 content_hash,
                                       char *out_path, usize path_cap,
                                       char *out_name, usize name_cap,
                                       b32 *out_is_override, b32 *out_missing,
                                       char *out_override_ref, usize ov_cap) {
    if (out_path && path_cap > 0u) out_path[0] = '\0';
    if (out_name && name_cap > 0u) s8_copy_z(s8_lit("OPL3 FM"), out_name, name_cap);
    if (out_is_override) *out_is_override = 0;
    if (out_missing) *out_missing = 0;
    if (out_override_ref && ov_cap > 0u) out_override_ref[0] = '\0';

    TrackSoundFontOverride *ov = media_sf_find_override_locked(relpath, content_hash);
    if (ov && ov->sf_ref && ov->sf_ref[0]) {
        if (out_is_override) *out_is_override = 1;
        if (out_override_ref) s8_copy_z(s8_from_cstr(ov->sf_ref), out_override_ref, ov_cap);
        if (cstr_eq(ov->sf_ref, MEDIA_SF_OPL3_REF)) {
            return;
        }
        if (media_sf_ref_is_live_file_locked(ov->sf_ref)) {
            if (out_path) s8_copy_z(s8_from_cstr(ov->sf_ref), out_path, path_cap);
            if (out_name) media_sf_stem_from_path(ov->sf_ref, out_name, name_cap);
            return;
        }
        /* Per-song SoundFont missing: gracefully fall back to Global Default / OPL3. */
        b32 gmiss = 0;
        media_sf_resolve_global_locked(out_path, path_cap, out_name, name_cap, &gmiss);
        if (out_missing) *out_missing = 1;
        return;
    }

    media_sf_resolve_global_locked(out_path, path_cap, out_name, name_cap, out_missing);
}

void media_sf_publish_view_locked(void) {
    MediaView *v = g_media.view;
    if (!v) return;

    u32 n = Min(g_media.sf_catalog_count, (u32)MEDIA_SF_MAX);
    v->sf_count = n;
    for (u32 i = 0; i < n; ++i) {
        const SoundFontItem *src = &g_media.sf_catalog[i];
        MediaSoundFontEntry *dst = &v->sf_entries[i];
        MemoryZero(dst, sizeof(*dst));
        s8_copy_z(s8_from_cstr(src->name), dst->name, sizeof(dst->name));
        s8_copy_z(s8_from_cstr(src->path), dst->path, sizeof(dst->path));
        s8_copy_z(s8_from_cstr(src->bank_name), dst->bank_name, sizeof(dst->bank_name));
        s8_copy_z(s8_from_cstr(src->author), dst->author, sizeof(dst->author));
        s8_copy_z(s8_from_cstr(src->comment), dst->comment, sizeof(dst->comment));
        dst->file_size = src->file_size;
        dst->preset_count = src->preset_count;
        dst->ver_major = src->ver_major;
        dst->ver_minor = src->ver_minor;
        dst->source = src->source;
        dst->missing = src->missing;
        dst->is_sf3 = src->is_sf3;
    }

    s8_copy_z(s8_from_cstr(g_media.sf_default_ref), v->sf_default_ref, sizeof(v->sf_default_ref));
    s8_copy_z(s8_from_cstr(g_media.sf_auto_path), v->sf_auto_path, sizeof(v->sf_auto_path));
    s8_copy_z(s8_from_cstr(g_media.sf_auto_name), v->sf_auto_name, sizeof(v->sf_auto_name));

    char gpath[MEDIA_PATH_MAX];
    char gname[MEDIA_SF_NAME_MAX];
    b32 gmiss = 0;
    media_sf_resolve_global_locked(gpath, sizeof(gpath), gname, sizeof(gname), &gmiss);
    s8_copy_z(s8_from_cstr(gname), v->sf_global_resolved_name, sizeof(v->sf_global_resolved_name));

    if (g_media.active_track_id >= 0 && (u32)g_media.active_track_id < g_media.track_count) {
        const TrackItem *t = &g_media.tracks[g_media.active_track_id];
        v->track_format = t->format;
        if (t->format == MEDIA_FMT_MIDI) {
            media_sf_resolve_for_track_locked(t->relpath, t->content_hash,
                                              v->track_sf_effective_path, sizeof(v->track_sf_effective_path),
                                              v->track_sf_effective_name, sizeof(v->track_sf_effective_name),
                                              &v->track_sf_is_override, &v->track_sf_missing,
                                              v->track_sf_override_ref, sizeof(v->track_sf_override_ref));
        } else {
            v->track_sf_is_override = 0;
            v->track_sf_missing = 0;
            v->track_sf_override_ref[0] = '\0';
            v->track_sf_effective_path[0] = '\0';
            v->track_sf_effective_name[0] = '\0';
        }
    } else {
        v->track_format = MEDIA_FMT_UNKNOWN;
        v->track_sf_is_override = 0;
        v->track_sf_missing = 0;
        v->track_sf_override_ref[0] = '\0';
        v->track_sf_effective_path[0] = '\0';
        v->track_sf_effective_name[0] = '\0';
    }
}

/* ---- Public SoundFont Actions ---- */

void media_soundfont_rescan(void) {
    if (!g_media.initialized || !g_media.view) return;
    os_mutex_lock(g_media.mu);
    b32 healed = 0;
    media_sf_discover_and_heal_locked(&healed);
    if (healed) {
        media_persist_state_locked();
        media_hot_reload_active_midi_locked();
    }
    media_publish_view_locked();
    os_mutex_unlock(g_media.mu);
}

static void media_sf_set_track_ref_internal_locked(const char *sf_ref) {
    if (g_media.active_track_id < 0 || (u32)g_media.active_track_id >= g_media.track_count) return;
    TrackItem *t = &g_media.tracks[g_media.active_track_id];
    if (t->format != MEDIA_FMT_MIDI) return;
    media_ensure_track_hash_locked((u32)g_media.active_track_id);
    t = &g_media.tracks[g_media.active_track_id];

    char gpath[MEDIA_PATH_MAX];
    char gname[MEDIA_SF_NAME_MAX];
    b32 gmiss = 0;
    media_sf_resolve_global_locked(gpath, sizeof(gpath), gname, sizeof(gname), &gmiss);

    if (!sf_ref || !sf_ref[0]) {
        media_sf_remove_override_locked(t->relpath, t->content_hash);
    } else if (cstr_eq(sf_ref, MEDIA_SF_OPL3_REF)) {
        if (g_media.sf_default_ref[0] && cstr_eq(g_media.sf_default_ref, MEDIA_SF_OPL3_REF)) {
            media_sf_remove_override_locked(t->relpath, t->content_hash);
        } else {
            media_sf_upsert_override_locked(t->relpath, t->content_hash, MEDIA_SF_OPL3_REF, 0ULL, 0ULL);
        }
    } else {
        char norm[OS_PATH_MAX];
        char resolved[OS_PATH_MAX];
        media_normalize_input_path(sf_ref, norm, sizeof(norm));
        const char *use_p = os_path_realpath(norm, resolved, sizeof(resolved)) ? resolved : norm;
        if (g_media.sf_default_ref[0] && gpath[0] && media_path_eq(use_p, gpath)) {
            media_sf_remove_override_locked(t->relpath, t->content_hash);
            return;
        }
        u64 sf_hash = 0ULL;
        u64 sf_size = 0ULL;
        OsStat st;
        if (os_stat(use_p, &st) && st.exists && st.is_file) {
            sf_size = st.size;
            sf_hash = media_hash_audio_file_fast(use_p, st.size);
        }
        media_sf_upsert_override_locked(t->relpath, t->content_hash, use_p, sf_hash, sf_size);
    }
}

void media_soundfont_add(const char *path, b32 apply_to_active, b32 set_as_default) {
    if (!g_media.initialized || !g_media.view || !path || !path[0]) return;
    char norm[OS_PATH_MAX];
    char resolved[OS_PATH_MAX];
    media_normalize_input_path(path, norm, sizeof(norm));
    if (!norm[0]) return;
    OsStat st;
    if (!os_stat(norm, &st) || !st.exists || !st.is_file ||
        !media_is_soundfont_filename(norm) || !media_codec_probe_soundfont(norm)) {
        os_mutex_lock(g_media.mu);
        cstr_fmt(g_media.view->error_text, sizeof(g_media.view->error_text),
                 "Invalid SoundFont file (expected .sf2 or .sf3): %s", norm);
        media_publish_view_locked();
        os_mutex_unlock(g_media.mu);
        return;
    }
    const char *use_p = os_path_realpath(norm, resolved, sizeof(resolved)) ? resolved : norm;
    if (cstr_len(use_p) >= MEDIA_PATH_MAX) {
        os_mutex_lock(g_media.mu);
        cstr_fmt(g_media.view->error_text, sizeof(g_media.view->error_text),
                 "SoundFont path too long (max %u chars): %s",
                 (u32)(MEDIA_PATH_MAX - 1u), media_basename(use_p));
        media_publish_view_locked();
        os_mutex_unlock(g_media.mu);
        return;
    }
    u64 hash = media_hash_audio_file_fast(use_p, st.size);

    os_mutex_lock(g_media.mu);
    media_sf_unhide_locked(norm);
    media_sf_unhide_locked(use_p);
    media_sf_upsert_user_locked(use_p, hash, st.size);
    b32 healed = 0;
    media_sf_discover_and_heal_locked(&healed);
    if (set_as_default) {
        s8_copy_z(s8_from_cstr(use_p), g_media.sf_default_ref, sizeof(g_media.sf_default_ref));
    }
    if (apply_to_active && g_media.active_track_id >= 0 &&
        (u32)g_media.active_track_id < g_media.track_count &&
        g_media.tracks[g_media.active_track_id].format == MEDIA_FMT_MIDI) {
        if (set_as_default) {
            TrackItem *t = &g_media.tracks[g_media.active_track_id];
            media_sf_remove_override_locked(t->relpath, t->content_hash);
        } else {
            media_sf_set_track_ref_internal_locked(use_p);
        }
    }
    if (cstr_starts_with(g_media.view->error_text, "Invalid SoundFont") ||
        cstr_starts_with(g_media.view->error_text, "SoundFont not found:")) {
        g_media.view->error_text[0] = '\0';
    }
    {
        char stem[MEDIA_SF_NAME_MAX];
        char msg[160];
        media_sf_stem_from_path(use_p, stem, sizeof(stem));
        cstr_fmt(msg, sizeof(msg), "SoundFont added: %s", stem[0] ? stem : media_basename(use_p));
        media_set_toast_locked(MEDIA_TOAST_SF, msg, stem, 0, -1.0f, -1.0f);
    }
    media_hot_reload_active_midi_locked();
    media_mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
    os_mutex_unlock(g_media.mu);
}

void media_soundfont_remove(const char *path) {
    if (!g_media.initialized || !g_media.view || !path || !path[0]) return;
    char norm[OS_PATH_MAX];
    char resolved[OS_PATH_MAX];
    media_normalize_input_path(path, norm, sizeof(norm));
    if (!norm[0]) return;
    const char *use_p = os_path_realpath(norm, resolved, sizeof(resolved)) ? resolved : norm;

    os_mutex_lock(g_media.mu);
    b32 changed = 0;
    b32 was_in_catalog = 0;
    for (u32 i = 0; i < g_media.sf_catalog_count; ++i) {
        if (media_path_eq(g_media.sf_catalog[i].path, use_p)) {
            was_in_catalog = 1;
            break;
        }
    }
    u32 w = 0u;
    for (u32 i = 0; i < g_media.sf_user_count; ++i) {
        if (g_media.sf_users[i].path && media_path_eq(g_media.sf_users[i].path, use_p)) {
            os_mem_free(g_media.sf_users[i].path);
            changed = 1;
        } else {
            if (w != i) g_media.sf_users[w] = g_media.sf_users[i];
            w++;
        }
    }
    g_media.sf_user_count = w;

    /* Also hide auto-discovered copies of this path (system/user/music_dir) so Remove always removes it. */
    if (was_in_catalog && !media_sf_is_hidden_locked(use_p)) {
        media_sf_add_hidden_locked(use_p);
        changed = 1;
    }

    if (g_media.sf_default_ref[0] && media_path_eq(g_media.sf_default_ref, use_p)) {
        g_media.sf_default_ref[0] = '\0';
        changed = 1;
    }
    u32 ow = 0u;
    for (u32 i = 0; i < g_media.sf_override_count; ++i) {
        if (g_media.sf_overrides[i].sf_ref && media_path_eq(g_media.sf_overrides[i].sf_ref, use_p)) {
            os_mem_free(g_media.sf_overrides[i].relpath);
            os_mem_free(g_media.sf_overrides[i].sf_ref);
            changed = 1;
        } else {
            if (ow != i) g_media.sf_overrides[ow] = g_media.sf_overrides[i];
            ow++;
        }
    }
    g_media.sf_override_count = ow;

    if (changed) {
        char stem[MEDIA_SF_NAME_MAX];
        char msg[160];
        media_sf_stem_from_path(use_p, stem, sizeof(stem));
        cstr_fmt(msg, sizeof(msg), "Removed SoundFont: %s  (Ctrl+Z to undo)",
                 stem[0] ? stem : media_basename(use_p));
        media_set_toast_locked(MEDIA_TOAST_INFO, msg, "", 0, -1.0f, -1.0f);
        b32 healed = 0;
        media_sf_discover_and_heal_locked(&healed);
        media_hot_reload_active_midi_locked();
        media_mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
    }
    os_mutex_unlock(g_media.mu);
}

void media_soundfont_set_default(const char *sf_ref) {
    if (!g_media.initialized || !g_media.view) return;
    char next_ref[MEDIA_PATH_MAX];
    next_ref[0] = '\0';
    if (sf_ref && sf_ref[0]) {
        if (cstr_eq(sf_ref, MEDIA_SF_OPL3_REF)) {
            s8_copy_z(s8_lit(MEDIA_SF_OPL3_REF), next_ref, sizeof(next_ref));
        } else {
            char norm[OS_PATH_MAX];
            char resolved[OS_PATH_MAX];
            media_normalize_input_path(sf_ref, norm, sizeof(norm));
            const char *use_p = os_path_realpath(norm, resolved, sizeof(resolved)) ? resolved : norm;
            s8_copy_z(s8_from_cstr(use_p), next_ref, sizeof(next_ref));
        }
    }

    os_mutex_lock(g_media.mu);
    if (!cstr_eq(g_media.sf_default_ref, next_ref)) {
        s8_copy_z(s8_from_cstr(next_ref), g_media.sf_default_ref, sizeof(g_media.sf_default_ref));
        /* If the active MIDI track had an override pointing to this exact new global default,
         * drop the now-redundant override so it cleanly inherits Default without duplicating. */
        if (g_media.active_track_id >= 0 && (u32)g_media.active_track_id < g_media.track_count &&
            g_media.tracks[g_media.active_track_id].format == MEDIA_FMT_MIDI) {
            TrackItem *t = &g_media.tracks[g_media.active_track_id];
            TrackSoundFontOverride *ov = media_sf_find_override_locked(t->relpath, t->content_hash);
            if (ov && ov->sf_ref && ov->sf_ref[0]) {
                char gpath[MEDIA_PATH_MAX];
                char gname[MEDIA_SF_NAME_MAX];
                b32 gmiss = 0;
                media_sf_resolve_global_locked(gpath, sizeof(gpath), gname, sizeof(gname), &gmiss);
                b32 same_opl3 = (!gpath[0] && cstr_eq(ov->sf_ref, MEDIA_SF_OPL3_REF)) ? 1 : 0;
                b32 same_file = (gpath[0] && media_path_eq(ov->sf_ref, gpath)) ? 1 : 0;
                if (same_opl3 || same_file) {
                    media_sf_remove_override_locked(t->relpath, t->content_hash);
                }
            }
        }
        media_hot_reload_active_midi_locked();
        media_mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
    }
    os_mutex_unlock(g_media.mu);
}

void media_soundfont_set_track(const char *sf_ref) {
    if (!g_media.initialized || !g_media.view) return;
    os_mutex_lock(g_media.mu);
    if (g_media.active_track_id >= 0 && (u32)g_media.active_track_id < g_media.track_count &&
        g_media.tracks[g_media.active_track_id].format == MEDIA_FMT_MIDI) {
        media_sf_set_track_ref_internal_locked(sf_ref);
        media_hot_reload_active_midi_locked();
        media_mark_mutated_locked(MEDIA_SNAP_STRUCTURAL);
    }
    os_mutex_unlock(g_media.mu);
}

b32 media_sf_handle_dropped_locked(const char *const *paths, u32 count,
                                   b32 has_pos, f32 drop_x, f32 drop_y,
                                   b32 *out_need_reload) {
    if (out_need_reload) *out_need_reload = 0;
    if (!paths || count == 0u) return 0;
    char first_sf[MEDIA_PATH_MAX];
    char first_bad[MEDIA_SF_NAME_MAX];
    first_sf[0] = '\0';
    first_bad[0] = '\0';
    u32 added = 0u;
    u32 invalid = 0u;
    for (u32 i = 0; i < count; ++i) {
        if (!paths[i] || !paths[i][0]) continue;
        char norm[OS_PATH_MAX];
        char resolved[OS_PATH_MAX];
        media_normalize_input_path(paths[i], norm, sizeof(norm));
        if (!norm[0] || !media_is_soundfont_filename(norm)) continue;
        OsStat st;
        if (!os_stat(norm, &st) || !st.exists || !st.is_file) continue;
        if (!media_codec_probe_soundfont(norm)) {
            if (!first_bad[0]) s8_copy_z(s8_from_cstr(media_basename(norm)), first_bad, sizeof(first_bad));
            invalid++;
            continue;
        }
        const char *use_p = os_path_realpath(norm, resolved, sizeof(resolved)) ? resolved : norm;
        if (cstr_len(use_p) >= MEDIA_PATH_MAX) continue;
        u64 hash = media_hash_audio_file_fast(use_p, st.size);
        media_sf_unhide_locked(norm);
        media_sf_unhide_locked(use_p);
        media_sf_upsert_user_locked(use_p, hash, st.size);
        if (!first_sf[0]) {
            s8_copy_z(s8_from_cstr(use_p), first_sf, sizeof(first_sf));
        }
        added++;
    }
    if (added == 0u) {
        if (invalid > 0u) {
            char msg[160];
            cstr_fmt(msg, sizeof(msg), "Invalid SoundFont file: %s", first_bad[0] ? first_bad : ".sf2/.sf3");
            media_set_toast_locked(MEDIA_TOAST_ERR, msg, "", 0, -1.0f, -1.0f);
            media_publish_view_locked();
        }
        return 0;
    }
    b32 healed = 0;
    media_sf_discover_and_heal_locked(&healed);
    b32 applied_active = 0;
    if (g_media.active_track_id >= 0 && (u32)g_media.active_track_id < g_media.track_count &&
        g_media.tracks[g_media.active_track_id].format == MEDIA_FMT_MIDI) {
        media_sf_set_track_ref_internal_locked(first_sf);
        if (out_need_reload) *out_need_reload = 1;
        applied_active = 1;
    } else {
        s8_copy_z(s8_from_cstr(first_sf), g_media.sf_default_ref, sizeof(g_media.sf_default_ref));
    }
    {
        char stem[MEDIA_SF_NAME_MAX];
        char msg[160];
        media_sf_stem_from_path(first_sf, stem, sizeof(stem));
        if (added == 1u) {
            cstr_fmt(msg, sizeof(msg), applied_active ? "SoundFont added & active: %s"
                                                      : "SoundFont added as default: %s",
                     stem[0] ? stem : media_basename(first_sf));
        } else {
            cstr_fmt(msg, sizeof(msg), "Added %u SoundFonts (%s...)", added,
                     stem[0] ? stem : media_basename(first_sf));
        }
        media_set_toast_locked(MEDIA_TOAST_SF, msg, stem, has_pos, drop_x, drop_y);
    }
    return 1;
}
