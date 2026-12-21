#ifndef FC_I18N_H
#define FC_I18N_H

/* Handwritten thin lookup over the packed binary FCI1 locale catalog. */
#include "base.h"

#define FC_I18N_MAGIC 0x31494346u
#define FC_I18N_VERSION 1u
#define FC_I18N_HEADER_SIZE 16u
#define FC_I18N_DESC_SIZE 12u

typedef struct {
    const u8 *data;
    u32 size;
    u32 key_count;
    u32 locale_count;
} FcI18n;

static inline u32 fc_i18n_load_u32(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static inline b32 fc_i18n_string_bounds_ok(const u8 *data, u32 size, u32 off) {
    if (off == 0u) return 1;
    if (off >= size) return 0;
    for (u32 i = off; i < size; i++) {
        if (data[i] == 0u) return 1;
    }
    return 0;
}

static inline b32 fc_i18n_open(const void *blob, usize size, FcI18n *out) {
    if (!out) return 0;
    MemoryZeroStruct(out);
    if (!blob || size < FC_I18N_HEADER_SIZE || size > 0xffffffffu) return 0;
    const u8 *data = (const u8 *)blob;
    if (fc_i18n_load_u32(data) != FC_I18N_MAGIC ||
        fc_i18n_load_u32(data + 4) != FC_I18N_VERSION) return 0;
    u32 keys = fc_i18n_load_u32(data + 8);
    u32 locales = fc_i18n_load_u32(data + 12);
    if (keys == 0u || locales == 0u) return 0;
    u64 desc_end = (u64)FC_I18N_HEADER_SIZE + (u64)locales * FC_I18N_DESC_SIZE;
    if (desc_end > size) return 0;
    u32 usize32 = (u32)size;
    for (u32 li = 0; li < locales; li++) {
        const u8 *desc = data + FC_I18N_HEADER_SIZE + li * FC_I18N_DESC_SIZE;
        u32 code_off = fc_i18n_load_u32(desc);
        u32 name_off = fc_i18n_load_u32(desc + 4);
        u32 table_off = fc_i18n_load_u32(desc + 8);
        if (!fc_i18n_string_bounds_ok(data, usize32, code_off) ||
            !fc_i18n_string_bounds_ok(data, usize32, name_off)) return 0;
        u64 table_end = (u64)table_off + (u64)keys * 4u;
        if (table_off < FC_I18N_HEADER_SIZE || table_end > size) return 0;
        for (u32 ki = 0; ki < keys; ki++) {
            u32 str_off = fc_i18n_load_u32(data + table_off + ki * 4u);
            if (!fc_i18n_string_bounds_ok(data, usize32, str_off)) return 0;
        }
    }
    out->data = data;
    out->size = usize32;
    out->key_count = keys;
    out->locale_count = locales;
    return 1;
}

static inline u32 fc_i18n_locale_count(const FcI18n *i18n) {
    return i18n ? i18n->locale_count : 0u;
}

static inline const char *fc_i18n_locale_code(const FcI18n *i18n, i32 idx) {
    if (!i18n || idx < 0 || (u32)idx >= i18n->locale_count) return "";
    const u8 *desc = i18n->data + FC_I18N_HEADER_SIZE + (u32)idx * FC_I18N_DESC_SIZE;
    u32 off = fc_i18n_load_u32(desc);
    return off ? (const char *)(i18n->data + off) : "";
}

static inline const char *fc_i18n_locale_name(const FcI18n *i18n, i32 idx) {
    if (!i18n || idx < 0 || (u32)idx >= i18n->locale_count) return "";
    const u8 *desc = i18n->data + FC_I18N_HEADER_SIZE + (u32)idx * FC_I18N_DESC_SIZE;
    u32 off = fc_i18n_load_u32(desc + 4);
    return off ? (const char *)(i18n->data + off) : "";
}

static inline const char *fc_i18n_str(const FcI18n *i18n, i32 lang_idx, u32 key_id) {
    if (!i18n || key_id >= i18n->key_count) return "";
    u32 li = (lang_idx >= 0 && (u32)lang_idx < i18n->locale_count) ? (u32)lang_idx : 0u;
    for (u32 attempt = 0; attempt < 2u; attempt++) {
        u32 use = attempt == 0u ? li : 0u;
        const u8 *desc = i18n->data + FC_I18N_HEADER_SIZE + use * FC_I18N_DESC_SIZE;
        u32 table_off = fc_i18n_load_u32(desc + 8);
        u32 off = fc_i18n_load_u32(i18n->data + table_off + key_id * 4u);
        if (off != 0u) return (const char *)(i18n->data + off);
        if (use == 0u) break;
    }
    return "";
}

static inline i32 fc_i18n_lang_index_by_code(const FcI18n *i18n, const char *code) {
    if (!i18n || !code || !code[0]) return 0;
    for (u32 i = 0; i < i18n->locale_count; i++) {
        if (s8_eq(s8_from_cstr(fc_i18n_locale_code(i18n, (i32)i)), s8_from_cstr(code))) return (i32)i;
    }
    return 0;
}

#endif
