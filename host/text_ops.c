/*
 * host/text_ops.c — Native (-O2) pure deterministic C lexer & logical-line indexer.
 * Zero libc dependencies beyond memcmp-free byte loops (safe for native + freestanding WASM).
 */
#include "fastc_text.h"

enum { CC_WS = 1, CC_ALPHA = 2, CC_DIGIT = 4, CC_IDENT = 6 };

static const U8 g_cc[256] = {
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

S32 fastc_lex_c(const char *src, S32 len, U8 *tags, U32 *starts, S32 cap, FastcTokStats *out_stats) {
    FastcTokStats st = {0};
    if (!src || len <= 0 || !tags || !starts || cap <= 0) {
        if (starts && cap >= 0) starts[0] = 0;
        if (out_stats) *out_stats = st;
        return 0;
    }

    S32 sc = 0;
    S32 i = 0;
    int line_start = 1;
    while (i < len) {
        U8 c = (U8)src[i];
        U8 cc = g_cc[c];
        if (cc == CC_WS) {
            S32 begin = i;
            while (i < len) {
                U8 w = (U8)src[i];
                if (w == '\n') line_start = 1;
                if (g_cc[w] != CC_WS) break;
                i++;
            }
            if (sc < cap) { tags[sc] = FASTC_TOK_NONE; starts[sc] = (U32)begin; sc++; }
            continue;
        }
        if (line_start && c == '#') {
            S32 begin = i;
            while (i < len) {
                if (src[i] == '\\' && i + 1 < len && src[i + 1] == '\n') { i += 2; continue; }
                if (src[i] == '\\' && i + 2 < len && src[i + 1] == '\r' && src[i + 2] == '\n') { i += 3; continue; }
                if (src[i] == '\n') break;
                i++;
            }
            if (sc < cap) { tags[sc] = FASTC_TOK_PREPROC; starts[sc] = (U32)begin; sc++; }
            st.preproc++; st.total++;
            line_start = 0;
            continue;
        }
        line_start = 0;

        if (cc == CC_ALPHA) {
            S32 begin = i++;
            while (i < len && (g_cc[(U8)src[i]] & CC_IDENT)) i++;
            if (is_c_keyword(src + begin, i - begin)) {
                if (sc < cap) { tags[sc] = FASTC_TOK_KEYWORD; starts[sc] = (U32)begin; sc++; }
                st.keywords++;
            } else {
                if (sc < cap) { tags[sc] = FASTC_TOK_IDENT; starts[sc] = (U32)begin; sc++; }
                st.idents++;
            }
            st.total++;
            continue;
        }
        if (cc == CC_DIGIT || (c == '.' && i + 1 < len && g_cc[(U8)src[i + 1]] == CC_DIGIT)) {
            S32 begin = i++;
            while (i < len && ((g_cc[(U8)src[i]] & CC_IDENT) || src[i] == '.')) i++;
            if (sc < cap) { tags[sc] = FASTC_TOK_NUMBER; starts[sc] = (U32)begin; sc++; }
            st.numbers++; st.total++;
            continue;
        }
        if (c == '/' && i + 1 < len) {
            if (src[i + 1] == '/') {
                S32 begin = i;
                i += 2;
                while (i < len && src[i] != '\n') i++;
                if (sc < cap) { tags[sc] = FASTC_TOK_COMMENT; starts[sc] = (U32)begin; sc++; }
                st.comments++; st.total++;
                continue;
            }
            if (src[i + 1] == '*') {
                S32 begin = i;
                i += 2;
                while (i + 1 < len && !(src[i] == '*' && src[i + 1] == '/')) i++;
                i = (i + 1 < len) ? (i + 2) : len;
                if (sc < cap) { tags[sc] = FASTC_TOK_COMMENT; starts[sc] = (U32)begin; sc++; }
                st.comments++; st.total++;
                continue;
            }
        }
        if (c == '"' || c == '\'') {
            S32 begin = i++;
            U8 quote = c;
            while (i < len && (U8)src[i] != quote && src[i] != '\n') {
                if (src[i] == '\\' && i + 1 < len) i += 2;
                else i++;
            }
            if (i < len && (U8)src[i] == quote) i++;
            if (sc < cap) { tags[sc] = FASTC_TOK_STRING; starts[sc] = (U32)begin; sc++; }
            st.strings++; st.total++;
            continue;
        }
        if (sc < cap) { tags[sc] = FASTC_TOK_PUNCT; starts[sc] = (U32)i; sc++; }
        st.punct++; st.total++;
        i++;
    }
    starts[sc] = (U32)len;
    if (out_stats) *out_stats = st;
    return sc;
}

S32 fastc_index_lines(const char *src, S32 len, S32 *line_off, S32 *line_cols, U8 *line_ascii,
                      S32 cap, S32 *out_capped) {
    if (out_capped) *out_capped = 0;
    if (!src || len <= 0 || !line_off || !line_cols || !line_ascii || cap <= 0) {
        if (line_off && cap >= 0) line_off[0] = 0;
        return 0;
    }
    const U8 *p = (const U8 *)src;
    S32 lines = 0;
    S32 i = 0;
    while (i < len) {
        if (lines >= cap) {
            if (out_capped) *out_capped = 1;
            break;
        }
        line_off[lines] = i;
        S32 col = 0;
        U8 ascii = 1;
        while (i < len) {
            U8 c = p[i++];
            if (c == '\n') break;
            if (c == '\r' && i < len && p[i] == '\n') { ++i; break; }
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
    line_off[lines] = len;
    return lines;
}

S32 fastc_wrap_prefix(const char *src, const S32 *line_off, const S32 *line_cols,
                      const U8 *line_ascii, S32 nlines, S32 columns, S32 *line_prefix) {
    if (!line_prefix || nlines <= 0) {
        if (line_prefix) line_prefix[0] = 0;
        return 0;
    }
    if (columns < 1) columns = 1;
    S32 total = 0;
    for (S32 i = 0; i < nlines; ++i) {
        line_prefix[i] = total;
        S32 w = line_cols[i];
        S32 r = w > 0 ? (w + columns - 1) / columns : 1;
        if (!line_ascii[i] && w > 70 && src && line_off) {
            S32 pos = line_off[i];
            S32 end = line_off[i + 1];
            S32 col = 0, spaces = 0;
            r = 0;
            while (pos < end || spaces > 0) {
                S32 n = 0, start = col;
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
                        U8 c = (U8)src[pos++];
                        ++n;
                        S32 extra = c >= 240 ? 3 : c >= 224 ? 2 : c >= 192;
                        while (extra-- > 0 && pos < end && ((U8)src[pos] & 192) == 128) {
                            ++n;
                            ++pos;
                        }
                    }
                    ++col;
                    if (!spaces && pos + 1 < end && src[pos] == '\r' && src[pos + 1] == '\n') ++pos;
                }
                if (!spaces && pos < end && src[pos] == '\n') { ++pos; col = 0; }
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
