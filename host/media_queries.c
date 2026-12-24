#include "media.h"

b32 media_lookup_extra_tag(const char *extra, const char *key, char *out, usize cap) {
    if (out && cap > 0u) out[0] = '\0';
    if (!extra || !extra[0] || !key || !key[0]) return 0;
    usize klen = (usize)cstr_len(key);
    const char *p = extra;
    while (*p) {
        const char *sep = cstr_find_char(p, '\x1f');
        const char *end = sep ? sep : (p + cstr_len(p));
        const char *eq = cstr_find_char(p, '=');
        if (eq && eq < end && (usize)(eq - p) == klen) {
            b32 match = 1;
            for (usize i = 0u; i < klen; ++i) {
                if (ascii_lower((u8)p[i]) != ascii_lower((u8)key[i])) {
                    match = 0;
                    break;
                }
            }
            if (match) {
                const char *vs = eq + 1;
                usize vlen = (usize)(end - vs);
                if (out && cap > 0u) {
                    usize copy = (vlen < cap - 1u) ? vlen : (cap - 1u);
                    if (copy > 0u) MemoryCopy(out, vs, copy);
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

b32 media_row_has_tags(const MediaRow *r) {
    if (!r) return 0;
    return (r->artist[0] || r->album[0] || r->title[0] || r->genre[0] ||
            r->year > 0u || r->extra_tags[0]) ? 1 : 0;
}

f32 media_row_effective_dur(const MediaRow *r) {
    if (!r) return 0.0f;
    f32 dur = r->duration_sec;
    if (!r->has_crop) return dur;
    f32 end = (r->crop_end_sec > r->crop_start_sec + 0.05f) ? r->crop_end_sec : dur;
    return Max(0.0f, end - r->crop_start_sec);
}

void media_format_expected_path(const MediaView *v, const MediaRow *row, char *out, usize cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!row || !row->relpath[0]) return;
    const char *rp = row->relpath;
    b32 is_abs = (rp[0] == '/') ||
                 (rp[0] == '\\' && rp[1] == '\\') ||
                 (((rp[0] >= 'A' && rp[0] <= 'Z') || (rp[0] >= 'a' && rp[0] <= 'z')) &&
                  rp[1] == ':' && (rp[2] == '/' || rp[2] == '\\'));
    if (is_abs || !v || !v->music_dir[0]) {
        s8_copy_z(s8_from_cstr(rp), out, cap);
    } else {
        usize mlen = (usize)cstr_len(v->music_dir);
        if (mlen > 0u && (v->music_dir[mlen - 1] == '/' || v->music_dir[mlen - 1] == '\\')) {
            cstr_fmt(out, cap, "%s%s", v->music_dir, rp);
        } else {
            cstr_fmt(out, cap, "%s/%s", v->music_dir, rp);
        }
    }
}

internal b32 media_is_word_sep(u8 c) {
    return (c == ' ' || c == '_' || c == '-' || c == '/' || c == '\\' ||
            c == '.' || c == '(' || c == '[' || c == ':') ? 1 : 0;
}

internal i32 media_fuzzy_single_score(const char *hay, const char *needle, usize nlen) {
    if (!needle || nlen == 0u) return 1000;
    if (!hay || !hay[0]) return -1;
    usize hlen = (usize)cstr_len(hay);
    if (nlen > hlen) return -1;
    for (usize i = 0; i + nlen <= hlen; ++i) {
        usize k = 0u;
        while (k < nlen && ascii_lower((u8)hay[i + k]) == ascii_lower((u8)needle[k])) k++;
        if (k == nlen) {
            i32 sc = 1200;
            if (i == 0u) sc += 200;
            else if (media_is_word_sep((u8)hay[i - 1u])) sc += 120;
            return sc - (i32)Min(i, (usize)200u);
        }
    }
    i32 best = -1;
    u32 attempts = 0u;
    for (usize start = 0; start < hlen; ++start) {
        if (ascii_lower((u8)hay[start]) != ascii_lower((u8)needle[0])) continue;
        if (start > 0u && !media_is_word_sep((u8)hay[start - 1u]) &&
            !(hay[start] >= 'A' && hay[start] <= 'Z' && hay[start - 1u] >= 'a' && hay[start - 1u] <= 'z') &&
            best >= 0) {
            continue;
        }
        if (++attempts > 64u) break;
        usize hi = start;
        usize ni = 0u;
        usize prev = start;
        i32 sc = 500;
        i32 streak = 0;
        usize b_hits = 0u;
        while (hi < hlen && ni < nlen) {
            if (ascii_lower((u8)hay[hi]) == ascii_lower((u8)needle[ni])) {
                b32 bnd = (hi == 0u || media_is_word_sep((u8)hay[hi - 1u]) ||
                           (hay[hi] >= 'A' && hay[hi] <= 'Z' && hay[hi - 1u] >= 'a' && hay[hi - 1u] <= 'z')) ? 1 : 0;
                if (bnd) {
                    b_hits++;
                    sc += 24;
                }
                if (ni > 0u) {
                    if (hi == prev + 1u) {
                        streak++;
                        sc += 14 + (streak < 6 ? streak * 4 : 24);
                    } else {
                        streak = 0;
                        usize gap = hi - prev - 1u;
                        sc -= (gap < 20u) ? (i32)(gap * 2u) : 40;
                    }
                }
                prev = hi;
                ni++;
            }
            hi++;
        }
        if (ni < nlen) break;
        usize span = prev - start + 1u;
        b32 ok = (nlen <= 2u)
            ? ((span <= 24u || b_hits >= 1u) ? 1 : 0)
            : ((span <= nlen * 4u + 8u || b_hits * 2u >= nlen) ? 1 : 0);
        if (!ok) continue;
        sc -= (i32)Min(span, (usize)200u);
        if (sc < 1) sc = 1;
        if (sc > best) best = sc;
    }
    return best;
}

internal i32 media_fuzzy_score(const char *hay, const char *query) {
    if (!query || !query[0]) return 1000;
    if (!hay || !hay[0]) return -1;
    usize qlen = (usize)cstr_len(query);
    i32 direct = media_fuzzy_single_score(hay, query, qlen);
    if (direct >= 0) return direct + 40;
    b32 has_space = 0;
    for (usize i = 0; i < qlen; ++i) {
        if (query[i] == ' ') {
            has_space = 1;
            break;
        }
    }
    if (!has_space) return -1;
    i32 sum = 0;
    i32 words = 0;
    usize p = 0u;
    while (p < qlen && words < 8) {
        while (p < qlen && query[p] == ' ') p++;
        if (p >= qlen) break;
        usize ws = p;
        while (p < qlen && query[p] != ' ') p++;
        i32 s = media_fuzzy_single_score(hay, query + ws, p - ws);
        if (s < 0) return -1;
        sum += s;
        words++;
    }
    return words > 0 ? (sum / words) : -1;
}

i32 media_rank_soundfonts(const MediaView *v, const char *query, i32 sf_vis_idx[MEDIA_SF_MAX]) {
    if (!v || !sf_vis_idx) return 0;
    i32 sf_vis_sc[MEDIA_SF_MAX];
    i32 sf_vis_n = 0;
    b32 sf_has_q = (query && query[0] != '\0') ? 1 : 0;
    for (u32 i = 0; i < v->sf_count && i < MEDIA_SF_MAX; ++i) {
        const MediaSoundFontEntry *e = &v->sf_entries[i];
        i32 best_sc = 0;
        if (sf_has_q) {
            i32 s_name = media_fuzzy_score(e->name, query);
            i32 s_bank = media_fuzzy_score(e->bank_name, query);
            i32 s_auth = media_fuzzy_score(e->author, query);
            i32 s_path = media_fuzzy_score(e->path, query);
            best_sc = -1;
            if (s_name >= 0 && s_name + 100 > best_sc) best_sc = s_name + 100;
            if (s_bank >= 0 && s_bank + 60 > best_sc) best_sc = s_bank + 60;
            if (s_auth >= 0 && s_auth + 40 > best_sc) best_sc = s_auth + 40;
            if (s_path >= 0 && s_path > best_sc) best_sc = s_path;
            if (best_sc < 0) continue;
        }
        i32 pos = sf_vis_n++;
        if (sf_has_q) {
            while (pos > 0 && sf_vis_sc[pos - 1] < best_sc) {
                sf_vis_sc[pos] = sf_vis_sc[pos - 1];
                sf_vis_idx[pos] = sf_vis_idx[pos - 1];
                pos--;
            }
        }
        sf_vis_sc[pos] = best_sc;
        sf_vis_idx[pos] = (i32)i;
    }

    return sf_vis_n;
}
