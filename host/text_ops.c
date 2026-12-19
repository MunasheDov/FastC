/*
 * host/text_ops.c — Native (-O2) pure deterministic C lexer & logical-line indexer.
 * Zero libc dependencies beyond memcmp-free byte loops (safe for native + freestanding WASM).
 */
#include "fastc_text.h"

enum { CC_WS = 1, CC_ALPHA = 2, CC_DIGIT = 4, CC_IDENT = 6 };

static const u8 g_cc[256] = {
    [' ']  = CC_WS, ['\t'] = CC_WS, ['\r'] = CC_WS, ['\n'] = CC_WS, ['\f'] = CC_WS, ['\v'] = CC_WS,
    ['0']  = CC_DIGIT, ['1'] = CC_DIGIT, ['2'] = CC_DIGIT, ['3'] = CC_DIGIT, ['4'] = CC_DIGIT,
    ['5']  = CC_DIGIT, ['6'] = CC_DIGIT, ['7'] = CC_DIGIT, ['8'] = CC_DIGIT, ['9'] = CC_DIGIT,
    ['A']  = CC_ALPHA, ['B'] = CC_ALPHA, ['C'] = CC_ALPHA, ['D'] = CC_ALPHA, ['E'] = CC_ALPHA,
    ['F']  = CC_ALPHA, ['G'] = CC_ALPHA, ['H'] = CC_ALPHA, ['I'] = CC_ALPHA, ['J'] = CC_ALPHA,
    ['K']  = CC_ALPHA, ['L'] = CC_ALPHA, ['M'] = CC_ALPHA, ['N'] = CC_ALPHA, ['O'] = CC_ALPHA,
    ['P']  = CC_ALPHA, ['Q'] = CC_ALPHA, ['R'] = CC_ALPHA, ['S'] = CC_ALPHA, ['T'] = CC_ALPHA,
    ['U']  = CC_ALPHA, ['V'] = CC_ALPHA, ['W'] = CC_ALPHA, ['X'] = CC_ALPHA, ['Y'] = CC_ALPHA,
    ['Z']  = CC_ALPHA, ['_'] = CC_ALPHA,
    ['a']  = CC_ALPHA, ['b'] = CC_ALPHA, ['c'] = CC_ALPHA, ['d'] = CC_ALPHA, ['e'] = CC_ALPHA,
    ['f']  = CC_ALPHA, ['g'] = CC_ALPHA, ['h'] = CC_ALPHA, ['i'] = CC_ALPHA, ['j'] = CC_ALPHA,
    ['k']  = CC_ALPHA, ['l'] = CC_ALPHA, ['m'] = CC_ALPHA, ['n'] = CC_ALPHA, ['o'] = CC_ALPHA,
    ['p']  = CC_ALPHA, ['q'] = CC_ALPHA, ['r'] = CC_ALPHA, ['s'] = CC_ALPHA, ['t'] = CC_ALPHA,
    ['u']  = CC_ALPHA, ['v'] = CC_ALPHA, ['w'] = CC_ALPHA, ['x'] = CC_ALPHA, ['y'] = CC_ALPHA,
    ['z']  = CC_ALPHA,
};

static inline int eq_lit(const char *s, const char *lit, int n) {
    for (int i = 0; i < n; ++i)
        if (s[i] != lit[i]) return 0;
    return 1;
}

static inline int is_c_keyword(const char *s, int n) {
    if (n < 2 || n > 14) return 0;
    switch (n) {
        case 2:
            if (s[0] == 'i') return s[1] == 'f';
            if (s[0] == 'd') return s[1] == 'o';
            return 0;
        case 3:
            if (s[0] == 'i') return s[1] == 'n' && s[2] == 't';
            if (s[0] == 'f') return s[1] == 'o' && s[2] == 'r';
            return 0;
        case 4:
            switch (s[0]) {
                case 'a': return eq_lit(s, "auto", 4);
                case 'c': return eq_lit(s, "case", 4) || eq_lit(s, "char", 4);
                case 'e': return eq_lit(s, "else", 4) || eq_lit(s, "enum", 4);
                case 'g': return eq_lit(s, "goto", 4);
                case 'l': return eq_lit(s, "long", 4);
                case 'v': return eq_lit(s, "void", 4);
                case 'N': return eq_lit(s, "NULL", 4);
                case 't': return eq_lit(s, "true", 4);
                default: return 0;
            }
        case 5:
            switch (s[0]) {
                case 'b': return eq_lit(s, "break", 5);
                case 'c': return eq_lit(s, "const", 5);
                case 'f': return eq_lit(s, "float", 5) || eq_lit(s, "false", 5);
                case 's': return eq_lit(s, "short", 5);
                case 'u': return eq_lit(s, "union", 5);
                case 'w': return eq_lit(s, "while", 5);
                case '_': return eq_lit(s, "_Bool", 5);
                default: return 0;
            }
        case 6:
            switch (s[0]) {
                case 'd': return eq_lit(s, "double", 6);
                case 'e': return eq_lit(s, "extern", 6);
                case 'i': return eq_lit(s, "inline", 6);
                case 'r': return eq_lit(s, "return", 6);
                case 's': return eq_lit(s, "signed", 6) || eq_lit(s, "sizeof", 6) ||
                                 eq_lit(s, "static", 6) || eq_lit(s, "struct", 6) ||
                                 eq_lit(s, "switch", 6);
                default: return 0;
            }
        case 7:
            switch (s[0]) {
                case 'd': return eq_lit(s, "default", 7);
                case 't': return eq_lit(s, "typedef", 7);
                case '_': return eq_lit(s, "_Atomic", 7);
                default: return 0;
            }
        case 8:
            switch (s[0]) {
                case 'c': return eq_lit(s, "continue", 8);
                case 'r': return eq_lit(s, "register", 8) || eq_lit(s, "restrict", 8);
                case 'u': return eq_lit(s, "unsigned", 8);
                case 'v': return eq_lit(s, "volatile", 8);
                case '_': return eq_lit(s, "_Alignas", 8) || eq_lit(s, "_Alignof", 8) ||
                                 eq_lit(s, "_Complex", 8) || eq_lit(s, "_Generic", 8);
                default: return 0;
            }
        case 9:  return s[0] == '_' && eq_lit(s, "_Noreturn", 9);
        case 13: return s[0] == '_' && eq_lit(s, "_Thread_local", 13);
        case 14: return s[0] == '_' && eq_lit(s, "_Static_assert", 14);
        default: return 0;
    }
}

i32 fastc_lex_c(const char *src, i32 len, u8 *tags, u32 *starts, i32 cap, FastcTokStats *out_stats) {
    FastcTokStats st = {0};
    if (!src || len <= 0 || !tags || !starts || cap <= 0) {
        if (starts && cap > 0) starts[0] = 0;
        if (out_stats) *out_stats = st;
        return 0;
    }

    i32 sc = 0;
    i32 i = 0;
    int line_start = 1;
    while (i < len) {
        u8 c = (u8)src[i];
        u8 cc = g_cc[c];
        if (cc == CC_WS) {
            i32 begin = i;
            while (i < len) {
                u8 w = (u8)src[i];
                if (w == '\n') line_start = 1;
                if (g_cc[w] != CC_WS) break;
                i++;
            }
            if (sc < cap) {
                tags[sc] = FASTC_TOK_NONE;
                starts[sc] = (u32)begin;
                sc++;
            }
            continue;
        }
        if (line_start && c == '#') {
            i32 begin = i;
            while (i < len) {
                if (src[i] == '\\' && i + 1 < len && src[i + 1] == '\n') {
                    i += 2;
                    continue;
                }
                if (src[i] == '\\' && i + 2 < len && src[i + 1] == '\r' && src[i + 2] == '\n') {
                    i += 3;
                    continue;
                }
                if (src[i] == '\n') break;
                i++;
            }
            if (sc < cap) {
                tags[sc] = FASTC_TOK_PREPROC;
                starts[sc] = (u32)begin;
                sc++;
            }
            st.preproc++;
            st.total++;
            line_start = 0;
            continue;
        }
        line_start = 0;

        if (cc == CC_ALPHA) {
            i32 begin = i++;
            while (i < len && (g_cc[(u8)src[i]] & CC_IDENT)) i++;
            if (is_c_keyword(src + begin, i - begin)) {
                if (sc < cap) {
                    tags[sc] = FASTC_TOK_KEYWORD;
                    starts[sc] = (u32)begin;
                    sc++;
                }
                st.keywords++;
            } else {
                if (sc < cap) {
                    tags[sc] = FASTC_TOK_IDENT;
                    starts[sc] = (u32)begin;
                    sc++;
                }
                st.idents++;
            }
            st.total++;
            continue;
        }
        if (cc == CC_DIGIT || (c == '.' && i + 1 < len && g_cc[(u8)src[i + 1]] == CC_DIGIT)) {
            i32 begin = i++;
            while (i < len && ((g_cc[(u8)src[i]] & CC_IDENT) || src[i] == '.')) i++;
            if (sc < cap) {
                tags[sc] = FASTC_TOK_NUMBER;
                starts[sc] = (u32)begin;
                sc++;
            }
            st.numbers++;
            st.total++;
            continue;
        }
        if (c == '/' && i + 1 < len) {
            if (src[i + 1] == '/') {
                i32 begin = i;
                i += 2;
                while (i < len && src[i] != '\n') i++;
                if (sc < cap) {
                    tags[sc] = FASTC_TOK_COMMENT;
                    starts[sc] = (u32)begin;
                    sc++;
                }
                st.comments++;
                st.total++;
                continue;
            }
            if (src[i + 1] == '*') {
                i32 begin = i;
                i += 2;
                while (i + 1 < len && !(src[i] == '*' && src[i + 1] == '/')) i++;
                i = (i + 1 < len) ? (i + 2) : len;
                if (sc < cap) {
                    tags[sc] = FASTC_TOK_COMMENT;
                    starts[sc] = (u32)begin;
                    sc++;
                }
                st.comments++;
                st.total++;
                continue;
            }
        }
        if (c == '"' || c == '\'') {
            i32 begin = i++;
            u8 quote = c;
            while (i < len && (u8)src[i] != quote && src[i] != '\n') {
                if (src[i] == '\\' && i + 1 < len) i += 2;
                else i++;
            }
            if (i < len && (u8)src[i] == quote) i++;
            if (sc < cap) {
                tags[sc] = FASTC_TOK_STRING;
                starts[sc] = (u32)begin;
                sc++;
            }
            st.strings++;
            st.total++;
            continue;
        }
        if (sc < cap) {
            tags[sc] = FASTC_TOK_PUNCT;
            starts[sc] = (u32)i;
            sc++;
        }
        st.punct++;
        st.total++;
        i++;
    }
    if (sc <= cap) starts[sc] = (u32)len;
    if (out_stats) *out_stats = st;
    return sc;
}

i32 fastc_index_lines(const char *src, i32 len, i32 *line_off, i32 *line_cols, u8 *line_ascii,
                      i32 cap, i32 *out_capped) {
    if (out_capped) *out_capped = 0;
    if (!src || len <= 0 || !line_off || !line_cols || !line_ascii || cap <= 0) {
        if (line_off && cap > 0) line_off[0] = 0;
        return 0;
    }
    const u8 *p = (const u8 *)src;
    i32 lines = 0;
    i32 i = 0;
    while (i < len) {
        if (lines >= cap) {
            if (out_capped) *out_capped = 1;
            break;
        }
        line_off[lines] = i;
        i32 col = 0;
        u8 ascii = 1;
        while (i < len) {
            u8 c = p[i++];
            if (c == '\n') break;
            if (c == '\r' && i < len && p[i] == '\n') {
                ++i;
                break;
            }
            if (c == '\t') col += 4 - (col & 3);
            else if (c < 0x80) ++col;
            else {
                ascii = 0;
                if ((c & 0xc0) != 0x80) ++col;
            }
        }
        line_cols[lines] = col;
        line_ascii[lines] = ascii;
        ++lines;
    }
    if (lines <= cap) line_off[lines] = len;
    return lines;
}

i32 fastc_wrap_prefix(const char *src, const i32 *line_off, const i32 *line_cols,
                      const u8 *line_ascii, i32 nlines, i32 columns, i32 *line_prefix) {
    if (!line_prefix || nlines <= 0) {
        if (line_prefix) line_prefix[0] = 0;
        return 0;
    }
    if (columns < 1) columns = 1;
    i32 total = 0;
    for (i32 i = 0; i < nlines; ++i) {
        line_prefix[i] = total;
        i32 w = line_cols[i];
        i32 r = w > 0 ? (w + columns - 1) / columns : 1;
        if (!line_ascii[i] && w > 70 && src && line_off) {
            i32 pos = line_off[i];
            i32 end = line_off[i + 1];
            i32 col = 0, spaces = 0;
            r = 0;
            while (pos < end || spaces > 0) {
                i32 n = 0, start = col;
                while (col - start < columns && n < 280 && (pos < end || spaces > 0)) {
                    if (!spaces && pos + 1 < end && src[pos] == '\r' && src[pos + 1] == '\n') ++pos;
                    if (!spaces && src[pos] == '\n') break;
                    if (!spaces && src[pos] == '\t') {
                        spaces = 4 - (col & 3);
                        ++pos;
                    }
                    if (spaces) {
                        --spaces;
                        ++n;
                    } else {
                        u8 c = (u8)src[pos++];
                        ++n;
                        i32 extra = c >= 240 ? 3 : c >= 224 ? 2 : c >= 192;
                        while (extra-- > 0 && pos < end && ((u8)src[pos] & 192) == 128) {
                            ++n;
                            ++pos;
                        }
                    }
                    ++col;
                    if (!spaces && pos + 1 < end && src[pos] == '\r' && src[pos + 1] == '\n') ++pos;
                }
                if (!spaces && pos < end && src[pos] == '\n') {
                    ++pos;
                    col = 0;
                }
                ++r;
                if (col == start && pos < end && !spaces) { ++pos; } /* forward progress guard */
            }
            if (!r) r = 1;
        }
        total += r;
    }
    line_prefix[nlines] = total;
    return total;
}

/* ascii_lower provided by base.h */

static i32 is_word_separator(u8 byte) {
    return byte == '/' || byte == '_' || byte == '-' || byte == '.' ||
           byte == ' ' || byte == ':' || byte == '\\';
}

static i32 score_subsequence(const char *query, i32 query_length,
                             const char *candidate, i32 candidate_length,
                             i32 start_offset, i32 basename_offset) {
    i32 query_index = 0;
    while (query_index < query_length && query[query_index] == ' ') query_index++;
    if (query_index >= query_length) return 1000 - candidate_length;

    i32 score = 1000;
    i32 previous_match = -1;
    i32 streak = 0;
    i32 candidate_index = start_offset;

    while (query_index < query_length) {
        u8 raw_query = (u8)query[query_index];
        if (raw_query == ' ') {
            query_index++;
            streak = 0;
            continue;
        }
        u8 target = ascii_lower(raw_query);
        i32 found = -1;
        while (candidate_index < candidate_length) {
            if (ascii_lower((u8)candidate[candidate_index]) == target) {
                found = candidate_index;
                break;
            }
            candidate_index++;
        }
        if (found < 0) return -1;

        if (previous_match >= 0 && found == previous_match + 1) {
            streak++;
            score += 14 + (streak < 6 ? streak * 4 : 24);
        } else {
            streak = 0;
            if (previous_match >= 0) {
                i32 gap = found - previous_match - 1;
                score -= gap < 20 ? gap * 2 : 40;
            }
        }

        if (found == 0 || is_word_separator((u8)candidate[found - 1])) {
            score += 24;
        } else if (candidate[found] >= 'A' && candidate[found] <= 'Z' &&
                   candidate[found - 1] >= 'a' && candidate[found - 1] <= 'z') {
            score += 18;
        }
        if (found >= basename_offset) score += 12;
        if ((u8)candidate[found] == raw_query) score += 4;

        previous_match = found;
        candidate_index = found + 1;
        query_index++;
    }

    score -= candidate_length;
    return score < 0 ? 0 : score;
}

i32 fastc_fuzzy_score(const char *query, i32 query_length,
                      const char *candidate, i32 candidate_length) {
    if (!candidate || candidate_length <= 0) return -1;
    if (!query || query_length <= 0) return 1000 - candidate_length > 0 ? 1000 - candidate_length : 0;

    i32 basename_offset = 0;
    for (i32 index = candidate_length - 1; index >= 0; --index) {
        if (candidate[index] == '/') {
            basename_offset = index + 1;
            break;
        }
    }

    i32 full_score = score_subsequence(query, query_length, candidate, candidate_length, 0, basename_offset);
    if (full_score < 0) return -1;
    if (basename_offset > 0 && basename_offset < candidate_length) {
        i32 base_score = score_subsequence(query, query_length, candidate, candidate_length,
                                           basename_offset, basename_offset);
        if (base_score > full_score) full_score = base_score + 16;
    }
    return full_score;
}

i32 fastc_fuzzy_rank_pool(const char *query, i32 query_length,
                          const char *pool, const u32 *offsets, const u16 *lengths, i32 count,
                          i32 *out_indices, i32 *out_scores, i32 max_results) {
    if (!pool || !offsets || !lengths || !out_indices || !out_scores || count <= 0 || max_results <= 0)
        return 0;
    i32 found = 0;
    for (i32 index = 1; index < count; ++index) {
        u16 path_length = lengths[index];
        if (path_length == 0) continue;
        const char *candidate = pool + offsets[index];
        i32 score = fastc_fuzzy_score(query, query_length, candidate, (i32)path_length);
        if (score < 0) continue;
        if (found == max_results && score <= out_scores[found - 1]) continue;

        i32 insert_at = found < max_results ? found : found - 1;
        while (insert_at > 0 && score > out_scores[insert_at - 1]) {
            out_scores[insert_at] = out_scores[insert_at - 1];
            out_indices[insert_at] = out_indices[insert_at - 1];
            insert_at--;
        }
        out_scores[insert_at] = score;
        out_indices[insert_at] = index;
        if (found < max_results) found++;
    }
    return found;
}

i32 fastc_build_relpaths(const i32 *parents, const u32 *name_offsets, const u16 *name_lengths,
                         const char *names_pool, u32 names_cap, i32 count,
                         u32 *out_offsets, u16 *out_lengths, char *out_pool, u32 out_cap) {
    if (!parents || !name_offsets || !name_lengths || !names_pool ||
        !out_offsets || !out_lengths || !out_pool || count <= 0 || out_cap == 0)
        return 0;
    out_offsets[0] = 0;
    out_lengths[0] = 0;
    out_pool[0] = '\0';
    u32 used = 1;
    for (i32 index = 1; index < count; ++index) {
        u32 name_off = name_offsets[index];
        u32 name_len = name_lengths[index];
        if (name_off >= names_cap || name_len > names_cap - name_off) {
            out_offsets[index] = 0;
            out_lengths[index] = 0;
            continue;
        }
        i32 parent = parents[index];
        u32 parent_len = (parent > 0 && parent < index) ? out_lengths[parent] : 0;
        u32 need = parent_len + (parent_len ? 1u : 0u) + name_len;
        if (need >= 65535u || used + need + 1u > out_cap) {
            out_offsets[index] = 0;
            out_lengths[index] = 0;
            continue;
        }
        u32 offset = used;
        if (parent_len > 0) {
            u32 parent_off = out_offsets[parent];
            for (u32 k = 0; k < parent_len; ++k) out_pool[offset + k] = out_pool[parent_off + k];
            out_pool[offset + parent_len] = '/';
            for (u32 k = 0; k < name_len; ++k) out_pool[offset + parent_len + 1u + k] = names_pool[name_off + k];
        } else {
            for (u32 k = 0; k < name_len; ++k) out_pool[offset + k] = names_pool[name_off + k];
        }
        out_pool[offset + need] = '\0';
        out_offsets[index] = offset;
        out_lengths[index] = (u16)need;
        used += need + 1u;
    }
    return count;
}

static i32 compare_u32_pair(i32 left_index, u32 left_key, i32 right_index, u32 right_key, i32 descending) {
    if (left_key != right_key) {
        i32 cmp = left_key < right_key ? -1 : 1;
        return descending ? -cmp : cmp;
    }
    return left_index < right_index ? -1 : (left_index > right_index ? 1 : 0);
}

void fastc_sort_u32_pairs(i32 *indices, const u32 *keys, i32 count, i32 descending) {
    if (!indices || !keys || count <= 1) return;
    for (i32 start = count / 2 - 1; start >= 0; --start) {
        i32 root = start;
        while (root * 2 + 1 < count) {
            i32 child = root * 2 + 1;
            i32 swap_index = root;
            if (compare_u32_pair(indices[swap_index], keys[indices[swap_index]],
                                 indices[child], keys[indices[child]], descending) < 0) {
                swap_index = child;
            }
            if (child + 1 < count &&
                compare_u32_pair(indices[swap_index], keys[indices[swap_index]],
                                 indices[child + 1], keys[indices[child + 1]], descending) < 0) {
                swap_index = child + 1;
            }
            if (swap_index == root) break;
            i32 temp = indices[root];
            indices[root] = indices[swap_index];
            indices[swap_index] = temp;
            root = swap_index;
        }
    }
    for (i32 end = count - 1; end > 0; --end) {
        i32 temp = indices[end];
        indices[end] = indices[0];
        indices[0] = temp;
        i32 root = 0;
        while (root * 2 + 1 < end) {
            i32 child = root * 2 + 1;
            i32 swap_index = root;
            if (compare_u32_pair(indices[swap_index], keys[indices[swap_index]],
                                 indices[child], keys[indices[child]], descending) < 0) {
                swap_index = child;
            }
            if (child + 1 < end &&
                compare_u32_pair(indices[swap_index], keys[indices[swap_index]],
                                 indices[child + 1], keys[indices[child + 1]], descending) < 0) {
                swap_index = child + 1;
            }
            if (swap_index == root) break;
            i32 swap_temp = indices[root];
            indices[root] = indices[swap_index];
            indices[swap_index] = swap_temp;
            root = swap_index;
        }
    }
}

static i32 compare_pool_string(i32 left_index, i32 right_index, const char *pool,
                               const u32 *offsets, i32 offset_count, i32 descending) {
    const char *left_text = (left_index >= 0 && left_index < offset_count) ? (pool + offsets[left_index]) : "";
    const char *right_text = (right_index >= 0 && right_index < offset_count) ? (pool + offsets[right_index]) : "";
    while (*left_text && *left_text == *right_text) {
        left_text++;
        right_text++;
    }
    i32 cmp = (i32)(u8)*left_text - (i32)(u8)*right_text;
    if (cmp != 0) return descending ? -cmp : cmp;
    return left_index < right_index ? -1 : (left_index > right_index ? 1 : 0);
}

void fastc_sort_pool_strings(i32 *indices, i32 count, const char *pool, const u32 *offsets,
                             i32 offset_count, i32 descending) {
    if (!indices || !pool || !offsets || count <= 1 || offset_count <= 0) return;
    for (i32 start = count / 2 - 1; start >= 0; --start) {
        i32 root = start;
        while (root * 2 + 1 < count) {
            i32 child = root * 2 + 1;
            i32 swap_index = root;
            if (compare_pool_string(indices[swap_index], indices[child],
                                    pool, offsets, offset_count, descending) < 0) {
                swap_index = child;
            }
            if (child + 1 < count &&
                compare_pool_string(indices[swap_index], indices[child + 1],
                                    pool, offsets, offset_count, descending) < 0) {
                swap_index = child + 1;
            }
            if (swap_index == root) break;
            i32 temp = indices[root];
            indices[root] = indices[swap_index];
            indices[swap_index] = temp;
            root = swap_index;
        }
    }
    for (i32 end = count - 1; end > 0; --end) {
        i32 temp = indices[end];
        indices[end] = indices[0];
        indices[0] = temp;
        i32 root = 0;
        while (root * 2 + 1 < end) {
            i32 child = root * 2 + 1;
            i32 swap_index = root;
            if (compare_pool_string(indices[swap_index], indices[child],
                                    pool, offsets, offset_count, descending) < 0) {
                swap_index = child;
            }
            if (child + 1 < end &&
                compare_pool_string(indices[swap_index], indices[child + 1],
                                    pool, offsets, offset_count, descending) < 0) {
                swap_index = child + 1;
            }
            if (swap_index == root) break;
            i32 swap_temp = indices[root];
            indices[root] = indices[swap_index];
            indices[swap_index] = swap_temp;
            root = swap_index;
        }
    }
}

void fastc_mem_copy(void *dst, const void *src, u64 size) {
    if (!dst || !src || size == 0) return;
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    for (u64 i = 0; i < size; ++i) d[i] = s[i];
}

void fastc_mem_zero(void *dst, u64 size) {
    if (!dst || size == 0) return;
    u8 *d = (u8 *)dst;
    for (u64 i = 0; i < size; ++i) d[i] = 0;
}
