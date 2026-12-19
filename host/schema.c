#include "schema.h"

/* ============================================================================
 * Primitive Type Metadata, IEEE-754 Bit Helpers & Endianness
 * ============================================================================ */

enum {
    FC_MAX_CONSTS        = FC_SCHEMA_MAX_DEFINES + 256,
    FC_MAX_STRUCT_FIELDS = 256,
    FC_MAX_EXPR_STACK    = 32,
    FC_MAX_EXPR_TOKENS   = 128,
    FC_MAX_PARSE_STEPS   = 1000000,
    FC_MAX_INI_LINES     = 16384,
};

u32 fc_type_size(FcTypeId t) {
    switch (t) {
        case FC_TYPE_U8:
        case FC_TYPE_I8:
        case FC_TYPE_CHAR:
        case FC_TYPE_BOOL: return 1u;
        case FC_TYPE_U16:
        case FC_TYPE_I16:  return 2u;
        case FC_TYPE_U32:
        case FC_TYPE_I32:
        case FC_TYPE_F32:
        case FC_TYPE_B32:  return 4u;
        case FC_TYPE_U64:
        case FC_TYPE_I64:
        case FC_TYPE_F64:  return 8u;
        default:           return 0u;
    }
}

u32 fc_type_align(FcTypeId t) {
    return fc_type_size(t);
}

const char *fc_type_name(FcTypeId t) {
    switch (t) {
        case FC_TYPE_U8:   return "u8";
        case FC_TYPE_U16:  return "u16";
        case FC_TYPE_U32:  return "u32";
        case FC_TYPE_U64:  return "u64";
        case FC_TYPE_I8:   return "i8";
        case FC_TYPE_I16:  return "i16";
        case FC_TYPE_I32:  return "i32";
        case FC_TYPE_I64:  return "i64";
        case FC_TYPE_F32:  return "f32";
        case FC_TYPE_F64:  return "f64";
        case FC_TYPE_B32:  return "b32";
        case FC_TYPE_CHAR: return "char";
        case FC_TYPE_BOOL: return "bool";
        default:           return "none";
    }
}

b32 fc_type_is_valid(FcTypeId t) {
    return (i32)t >= (i32)FC_TYPE_U8 && (i32)t <= (i32)FC_TYPE_BOOL;
}

internal b32 fc_type_is_unsigned(FcTypeId t) {
    return t == FC_TYPE_U8 || t == FC_TYPE_U16 || t == FC_TYPE_U32 ||
           t == FC_TYPE_U64 || t == FC_TYPE_BOOL;
}

internal b32 fc_type_is_float(FcTypeId t) {
    return t == FC_TYPE_F32 || t == FC_TYPE_F64;
}

internal b32 fc_f32_is_finite(f32 v) {
    u32 bits = 0;
    MemoryCopy(&bits, &v, sizeof(bits));
    return ((bits >> 23) & 0xFFu) != 0xFFu;
}

internal b32 fc_f64_is_finite(f64 v) {
    u64 bits = 0;
    MemoryCopy(&bits, &v, sizeof(bits));
    return ((bits >> 52) & 0x7FFu) != 0x7FFu;
}

internal b32 fc_f64_is_nan(f64 v) {
    u64 bits = 0;
    MemoryCopy(&bits, &v, sizeof(bits));
    return (((bits >> 52) & 0x7FFu) == 0x7FFu) && ((bits & 0x000FFFFFFFFFFFFFULL) != 0ULL);
}

internal u16 fc_read_le16(const u8 *p) {
    return (u16)((u16)p[0] | ((u16)p[1] << 8));
}

internal u32 fc_read_le32(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

internal u64 fc_read_le64(const u8 *p) {
    return (u64)fc_read_le32(p) | ((u64)fc_read_le32(p + 4) << 32);
}

internal void fc_write_le16(u8 *p, u16 v) {
    p[0] = (u8)(v & 0xFFu);
    p[1] = (u8)((v >> 8) & 0xFFu);
}

internal void fc_write_le32(u8 *p, u32 v) {
    p[0] = (u8)(v & 0xFFu);
    p[1] = (u8)((v >> 8) & 0xFFu);
    p[2] = (u8)((v >> 16) & 0xFFu);
    p[3] = (u8)((v >> 24) & 0xFFu);
}

internal void fc_write_le64(u8 *p, u64 v) {
    fc_write_le32(p, (u32)(v & 0xFFFFFFFFu));
    fc_write_le32(p + 4, (u32)(v >> 32));
}

internal void fc_out_le16(OutBuf *out, u16 v) {
    u8 b[2];
    fc_write_le16(b, v);
    out_bytes(out, b, 2);
}

internal void fc_out_le32(OutBuf *out, u32 v) {
    u8 b[4];
    fc_write_le32(b, v);
    out_bytes(out, b, 4);
}

internal u32 fc_align_up_u32(u32 v, u32 align, b32 *ok) {
    if (align <= 1u) return v;
    u32 rem = v % align;
    if (rem == 0u) return v;
    u32 pad = align - rem;
    if (v > (u32)FC_SCHEMA_MAX_BYTES - pad) {
        *ok = 0;
        return v;
    }
    return v + pad;
}

internal void fc_set_err(char *err, usize err_cap, const char *msg) {
    if (!err || err_cap == 0) return;
    cstr_fmt(err, err_cap, "%s", msg ? msg : "schema_error");
}

internal u32 fc_crc32_update(u32 crc, const void *data, usize len) {
    static const u32 tbl[16] = {
        0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
        0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
        0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
        0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
    };
    const u8 *p = (const u8 *)data;
    for (usize i = 0; i < len; i++) {
        crc ^= (u32)p[i];
        crc = (crc >> 4) ^ tbl[crc & 0x0Fu];
        crc = (crc >> 4) ^ tbl[crc & 0x0Fu];
    }
    return crc;
}

u32 fc_crc32(const void *data, usize len) {
    if (!data && len > 0) return 0u;
    return ~fc_crc32_update(0xFFFFFFFFu, data, len);
}

/* ============================================================================
 * Portable Element Encoding / Decoding (Host <-> Canonical Little-Endian)
 * ============================================================================ */

internal void fc_encode_elem_le(FcTypeId t, const u8 *host_src, u8 *le_dst) {
    switch (t) {
        case FC_TYPE_U8:
        case FC_TYPE_I8:
        case FC_TYPE_CHAR:
        case FC_TYPE_BOOL:
            le_dst[0] = host_src[0];
            break;
        case FC_TYPE_U16:
        case FC_TYPE_I16: {
            u16 v = 0;
            MemoryCopy(&v, host_src, 2);
            fc_write_le16(le_dst, v);
            break;
        }
        case FC_TYPE_U32:
        case FC_TYPE_I32:
        case FC_TYPE_F32:
        case FC_TYPE_B32: {
            u32 v = 0;
            MemoryCopy(&v, host_src, 4);
            fc_write_le32(le_dst, v);
            break;
        }
        case FC_TYPE_U64:
        case FC_TYPE_I64:
        case FC_TYPE_F64: {
            u64 v = 0;
            MemoryCopy(&v, host_src, 8);
            fc_write_le64(le_dst, v);
            break;
        }
        default:
            break;
    }
}

internal void fc_decode_elem_le(FcTypeId t, const u8 *le_src, u8 *host_dst) {
    switch (t) {
        case FC_TYPE_U8:
        case FC_TYPE_I8:
        case FC_TYPE_CHAR:
        case FC_TYPE_BOOL:
            host_dst[0] = le_src[0];
            break;
        case FC_TYPE_U16:
        case FC_TYPE_I16: {
            u16 v = fc_read_le16(le_src);
            MemoryCopy(host_dst, &v, 2);
            break;
        }
        case FC_TYPE_U32:
        case FC_TYPE_I32:
        case FC_TYPE_F32:
        case FC_TYPE_B32: {
            u32 v = fc_read_le32(le_src);
            MemoryCopy(host_dst, &v, 4);
            break;
        }
        case FC_TYPE_U64:
        case FC_TYPE_I64:
        case FC_TYPE_F64: {
            u64 v = fc_read_le64(le_src);
            MemoryCopy(host_dst, &v, 8);
            break;
        }
        default:
            break;
    }
}

typedef struct {
    b32 is_float;
    b32 is_unsigned;
    u64 u_val;
    i64 i_val;
    f64 f_val;
} FcScalar;

internal FcScalar fc_read_scalar_le(FcTypeId t, const u8 *le_src) {
    FcScalar r;
    MemoryZeroStruct(&r);
    switch (t) {
        case FC_TYPE_U8:
        case FC_TYPE_BOOL:
            r.is_unsigned = 1;
            r.u_val = (u64)le_src[0];
            break;
        case FC_TYPE_CHAR:
        case FC_TYPE_I8:
            r.i_val = (i64)(i8)le_src[0];
            break;
        case FC_TYPE_U16:
            r.is_unsigned = 1;
            r.u_val = (u64)fc_read_le16(le_src);
            break;
        case FC_TYPE_I16:
            r.i_val = (i64)(i16)fc_read_le16(le_src);
            break;
        case FC_TYPE_U32:
            r.is_unsigned = 1;
            r.u_val = (u64)fc_read_le32(le_src);
            break;
        case FC_TYPE_I32:
        case FC_TYPE_B32:
            r.i_val = (i64)(i32)fc_read_le32(le_src);
            break;
        case FC_TYPE_U64:
            r.is_unsigned = 1;
            r.u_val = fc_read_le64(le_src);
            break;
        case FC_TYPE_I64:
            r.i_val = (i64)fc_read_le64(le_src);
            break;
        case FC_TYPE_F32: {
            u32 bits = fc_read_le32(le_src);
            f32 fv = 0.0f;
            MemoryCopy(&fv, &bits, 4);
            r.is_float = 1;
            r.f_val = (f64)fv;
            break;
        }
        case FC_TYPE_F64: {
            u64 bits = fc_read_le64(le_src);
            f64 dv = 0.0;
            MemoryCopy(&dv, &bits, 8);
            r.is_float = 1;
            r.f_val = dv;
            break;
        }
        default:
            break;
    }
    return r;
}

internal u64 fc_scalar_to_u64(FcScalar v, u64 max_val) {
    if (v.is_float) {
        if (fc_f64_is_nan(v.f_val) || v.f_val <= 0.0) return 0ULL;
        if (!fc_f64_is_finite(v.f_val)) return max_val;
        if (v.f_val >= (f64)max_val) return max_val;
        return (u64)v.f_val;
    }
    if (v.is_unsigned) {
        return v.u_val > max_val ? max_val : v.u_val;
    }
    if (v.i_val <= 0) return 0ULL;
    u64 u = (u64)v.i_val;
    return u > max_val ? max_val : u;
}

internal i64 fc_scalar_to_i64(FcScalar v, i64 min_val, i64 max_val) {
    if (v.is_float) {
        if (fc_f64_is_nan(v.f_val)) return 0;
        if (!fc_f64_is_finite(v.f_val)) return v.f_val > 0.0 ? max_val : min_val;
        if (v.f_val <= (f64)min_val) return min_val;
        if (v.f_val >= (f64)max_val) return max_val;
        return (i64)v.f_val;
    }
    if (v.is_unsigned) {
        if (max_val < 0) return max_val;
        if (v.u_val >= (u64)max_val) return max_val;
        return (i64)v.u_val;
    }
    if (v.i_val < min_val) return min_val;
    if (v.i_val > max_val) return max_val;
    return v.i_val;
}

internal f64 fc_scalar_to_f64(FcScalar v) {
    if (v.is_float) {
        if (fc_f64_is_nan(v.f_val)) return 0.0;
        return v.f_val;
    }
    if (v.is_unsigned) return (f64)v.u_val;
    return (f64)v.i_val;
}

internal void fc_write_scalar_le(FcTypeId t, FcScalar v, u8 *le_dst) {
    switch (t) {
        case FC_TYPE_U8:
            le_dst[0] = (u8)fc_scalar_to_u64(v, 255ULL);
            break;
        case FC_TYPE_BOOL: {
            b32 nz = 0;
            if (v.is_float) nz = (!fc_f64_is_nan(v.f_val) && v.f_val != 0.0);
            else if (v.is_unsigned) nz = (v.u_val != 0ULL);
            else nz = (v.i_val != 0);
            le_dst[0] = nz ? 1u : 0u;
            break;
        }
        case FC_TYPE_I8:
        case FC_TYPE_CHAR:
            le_dst[0] = (u8)(i8)fc_scalar_to_i64(v, -128, 127);
            break;
        case FC_TYPE_U16:
            fc_write_le16(le_dst, (u16)fc_scalar_to_u64(v, 65535ULL));
            break;
        case FC_TYPE_I16:
            fc_write_le16(le_dst, (u16)(i16)fc_scalar_to_i64(v, -32768, 32767));
            break;
        case FC_TYPE_U32:
            fc_write_le32(le_dst, (u32)fc_scalar_to_u64(v, 4294967295ULL));
            break;
        case FC_TYPE_I32:
        case FC_TYPE_B32:
            fc_write_le32(le_dst, (u32)(i32)fc_scalar_to_i64(v, (-2147483647 - 1), 2147483647));
            break;
        case FC_TYPE_U64:
            fc_write_le64(le_dst, fc_scalar_to_u64(v, 18446744073709551615ULL));
            break;
        case FC_TYPE_I64:
            fc_write_le64(le_dst, (u64)fc_scalar_to_i64(v, (-9223372036854775807LL - 1LL), 9223372036854775807LL));
            break;
        case FC_TYPE_F32: {
            f64 d = fc_scalar_to_f64(v);
            f32 f = (f32)d;
            if (!fc_f32_is_finite(f) && fc_f64_is_finite(d)) {
                f = d > 0.0 ? 3.402823466e+38f : -3.402823466e+38f;
            }
            u32 bits = 0;
            MemoryCopy(&bits, &f, 4);
            fc_write_le32(le_dst, bits);
            break;
        }
        case FC_TYPE_F64: {
            f64 d = fc_scalar_to_f64(v);
            u64 bits = 0;
            MemoryCopy(&bits, &d, 8);
            fc_write_le64(le_dst, bits);
            break;
        }
        default:
            break;
    }
}

internal b32 fc_convert_field_le_to_host(FcTypeId src_type, u32 src_count, const u8 *src_le,
                                         FcTypeId dst_type, u32 dst_count, u8 *dst_host,
                                         b32 reject_non_finite) {
    u32 dst_es = fc_type_size(dst_type);
    u32 src_es = fc_type_size(src_type);
    if (dst_es == 0u || src_es == 0u || dst_count == 0u) return 0;
    MemoryZero(dst_host, (u64)dst_count * (u64)dst_es);

    if ((src_type == FC_TYPE_CHAR && dst_type == FC_TYPE_CHAR) ||
        (src_type == FC_TYPE_CHAR && dst_type == FC_TYPE_U8) ||
        (src_type == FC_TYPE_U8 && dst_type == FC_TYPE_CHAR)) {
        u32 n = Min(src_count, dst_count);
        if (dst_type == FC_TYPE_CHAR && src_count > dst_count) {
            if (dst_count > 1u) MemoryCopy(dst_host, src_le, (u64)(dst_count - 1u));
            dst_host[dst_count - 1u] = 0;
        } else {
            if (n > 0u) MemoryCopy(dst_host, src_le, (u64)n);
            if (dst_type == FC_TYPE_CHAR && src_count == dst_count) {
                /* Keep NUL termination safe if source had no NUL? Only force if source truncated. */
            }
        }
        return 1;
    }

    if (src_type == dst_type) {
        u32 n = Min(src_count, dst_count);
        for (u32 i = 0; i < n; i++) {
            const u8 *sp = src_le + (usize)i * (usize)src_es;
            u8 *dp = dst_host + (usize)i * (usize)dst_es;
            if (reject_non_finite) {
                if (src_type == FC_TYPE_F32) {
                    u32 bits = fc_read_le32(sp);
                    f32 fv = 0.0f;
                    MemoryCopy(&fv, &bits, 4);
                    if (!fc_f32_is_finite(fv)) return 0;
                } else if (src_type == FC_TYPE_F64) {
                    u64 bits = fc_read_le64(sp);
                    f64 dv = 0.0;
                    MemoryCopy(&dv, &bits, 8);
                    if (!fc_f64_is_finite(dv)) return 0;
                }
            }
            fc_decode_elem_le(dst_type, sp, dp);
        }
        return 1;
    }

    u32 n = Min(src_count, dst_count);
    for (u32 i = 0; i < n; i++) {
        const u8 *sp = src_le + (usize)i * (usize)src_es;
        u8 *dp = dst_host + (usize)i * (usize)dst_es;
        FcScalar sc = fc_read_scalar_le(src_type, sp);
        if (reject_non_finite && sc.is_float && !fc_f64_is_finite(sc.f_val)) {
            return 0;
        }
        u8 tmp[8];
        MemoryZero(tmp, sizeof(tmp));
        fc_write_scalar_le(dst_type, sc, tmp);
        fc_decode_elem_le(dst_type, tmp, dp);
    }
    return 1;
}

/* ============================================================================
 * Portable Float Formatting & Parsing (Zero stdio / Zero math.h)
 * ============================================================================ */

internal void fc_fmt_f64_exact(f64 v, b32 is_f32, char *out, usize cap) {
    StrBuf sb = sb_from_buf(out, (u64)cap);
    if (cap == 0) return;
    if (fc_f64_is_nan(v)) {
        sb_cstr(&sb, "nan");
        return;
    }
    if (!fc_f64_is_finite(v)) {
        sb_cstr(&sb, v < 0.0 ? "-inf" : "inf");
        return;
    }
    if (v == 0.0) {
        sb_cstr(&sb, "0");
        return;
    }
    if (v < 0.0) {
        sb_char(&sb, '-');
        v = -v;
    }

    i32 max_sig = is_f32 ? 8 : 15;
    if (v >= 1e-4 && v < 1e9) {
        i32 exp10 = 0;
        f64 tmp = v;
        for (i32 k = 0; k < 16 && tmp >= 10.0; k++) {
            tmp /= 10.0;
            exp10++;
        }
        for (i32 k = 0; k < 16 && tmp < 1.0; k++) {
            tmp *= 10.0;
            exp10--;
        }
        i32 dec = max_sig - exp10 - 1;
        if (dec < 0) dec = 0;
        if (dec > 12) dec = 12;
        u64 scale = 1ULL;
        for (i32 k = 0; k < dec; k++) scale *= 10ULL;
        u64 whole = (u64)v;
        f64 frac_f = v - (f64)whole;
        u64 frac = (u64)(frac_f * (f64)scale + 0.5);
        if (frac >= scale) {
            frac -= scale;
            whole += 1ULL;
        }
        sb_u64(&sb, whole);
        if (dec > 0 && frac > 0ULL) {
            char fbuf[24];
            StrBuf fb = sb_from_buf(fbuf, sizeof(fbuf));
            sb_u64_pad(&fb, frac, dec, '0');
            while (fb.len > 0 && fb.buf[fb.len - 1] == '0') fb.len--;
            if (fb.len > 0) {
                fb.buf[fb.len] = 0;
                sb_char(&sb, '.');
                sb_s8(&sb, sb_s8_view(&fb));
            }
        }
        return;
    }

    i32 exp10 = 0;
    static const f64 p10_pos[9] = { 1e1, 1e2, 1e4, 1e8, 1e16, 1e32, 1e64, 1e128, 1e256 };
    static const f64 p10_neg[9] = { 1e-1, 1e-2, 1e-4, 1e-8, 1e-16, 1e-32, 1e-64, 1e-128, 1e-256 };
    if (v >= 10.0) {
        for (i32 k = 8; k >= 0; k--) {
            if (v >= p10_pos[k]) {
                v *= p10_neg[k];
                exp10 += (1 << k);
            }
        }
    } else if (v < 1.0) {
        for (i32 k = 8; k >= 0; k--) {
            if (v < p10_neg[k]) {
                v *= p10_pos[k];
                exp10 -= (1 << k);
            }
        }
        if (v < 1.0) {
            v *= 10.0;
            exp10--;
        }
    }
    if (v >= 10.0) {
        v /= 10.0;
        exp10++;
    }
    i32 dec = max_sig - 1;
    u64 scale = 1ULL;
    for (i32 k = 0; k < dec; k++) scale *= 10ULL;
    u64 mant = (u64)(v * (f64)scale + 0.5);
    if (mant >= scale * 10ULL) {
        mant /= 10ULL;
        exp10++;
    }
    u64 lead = mant / scale;
    u64 frac = mant % scale;
    sb_u64(&sb, lead);
    if (frac > 0ULL) {
        char fbuf[24];
        StrBuf fb = sb_from_buf(fbuf, sizeof(fbuf));
        sb_u64_pad(&fb, frac, dec, '0');
        while (fb.len > 0 && fb.buf[fb.len - 1] == '0') fb.len--;
        if (fb.len > 0) {
            fb.buf[fb.len] = 0;
            sb_char(&sb, '.');
            sb_s8(&sb, sb_s8_view(&fb));
        }
    }
    sb_char(&sb, 'e');
    if (exp10 >= 0) {
        sb_char(&sb, '+');
        sb_u64(&sb, (u64)exp10);
    } else {
        sb_char(&sb, '-');
        sb_u64(&sb, (u64)(-exp10));
    }
}

internal b32 fc_parse_f64_s8(s8 s, f64 *out) {
    s = s8_trim(s);
    if (s.len <= 0) return 0;
    if (s8_eq_nocase(s, s8_lit("nan")) || s8_eq_nocase(s, s8_lit("+nan")) || s8_eq_nocase(s, s8_lit("-nan"))) {
        if (out) {
            u64 nan_bits = 0x7FF8000000000000ULL;
            MemoryCopy(out, &nan_bits, 8);
        }
        return 1;
    }
    if (s8_eq_nocase(s, s8_lit("inf")) || s8_eq_nocase(s, s8_lit("+inf"))) {
        if (out) {
            u64 inf_bits = 0x7FF0000000000000ULL;
            MemoryCopy(out, &inf_bits, 8);
        }
        return 1;
    }
    if (s8_eq_nocase(s, s8_lit("-inf"))) {
        if (out) {
            u64 ninf_bits = 0xFFF0000000000000ULL;
            MemoryCopy(out, &ninf_bits, 8);
        }
        return 1;
    }

    isize i = 0;
    b32 neg = 0;
    if (s.data[i] == '-') {
        neg = 1;
        i++;
    } else if (s.data[i] == '+') {
        i++;
    }
    b32 any = 0;
    f64 val = 0.0;
    for (; i < s.len && s.data[i] >= '0' && s.data[i] <= '9'; i++) {
        val = val * 10.0 + (f64)(s.data[i] - '0');
        any = 1;
    }
    if (i < s.len && s.data[i] == '.') {
        i++;
        f64 frac = 0.1;
        for (; i < s.len && s.data[i] >= '0' && s.data[i] <= '9'; i++) {
            val += (f64)(s.data[i] - '0') * frac;
            frac *= 0.1;
            any = 1;
        }
    }
    if (!any) return 0;
    if (i < s.len && (s.data[i] == 'e' || s.data[i] == 'E')) {
        i++;
        b32 eneg = 0;
        if (i < s.len && s.data[i] == '-') {
            eneg = 1;
            i++;
        } else if (i < s.len && s.data[i] == '+') {
            i++;
        }
        if (i >= s.len || s.data[i] < '0' || s.data[i] > '9') return 0;
        i32 exp_val = 0;
        for (; i < s.len && s.data[i] >= '0' && s.data[i] <= '9'; i++) {
            if (exp_val < 400) exp_val = exp_val * 10 + (i32)(s.data[i] - '0');
        }
        f64 p10 = 1.0;
        f64 b10 = 10.0;
        i32 e = exp_val > 308 ? 308 : exp_val;
        for (i32 k = 0; k < 12 && e > 0; k++) {
            if (e & 1) p10 *= b10;
            b10 *= b10;
            e >>= 1;
        }
        if (exp_val > 308) {
            if (eneg) {
                val = 0.0;
            } else {
                u64 inf_bits = 0x7FF0000000000000ULL;
                MemoryCopy(&val, &inf_bits, 8);
            }
        } else {
            val = eneg ? (val / p10) : (val * p10);
        }
    }
    if (i != s.len) return 0;
    if (out) *out = neg ? -val : val;
    return 1;
}

internal b32 fc_parse_u64_s8(s8 s, u64 *out) {
    s = s8_trim(s);
    if (s.len <= 0) return 0;
    isize i = 0;
    u64 base = 10ULL;
    if (s.data[0] == '+') {
        i++;
        if (i >= s.len) return 0;
    }
    if (i + 2 <= s.len && s.data[i] == '0' && (s.data[i + 1] == 'x' || s.data[i + 1] == 'X')) {
        base = 16ULL;
        i += 2;
        if (i >= s.len) return 0;
    }
    u64 acc = 0ULL;
    for (; i < s.len; i++) {
        u8 ch = s.data[i];
        u64 d = 0ULL;
        if (ch >= '0' && ch <= '9') d = (u64)(ch - '0');
        else if (base == 16ULL && ch >= 'a' && ch <= 'f') d = (u64)(ch - 'a' + 10);
        else if (base == 16ULL && ch >= 'A' && ch <= 'F') d = (u64)(ch - 'A' + 10);
        else return 0;
        if (acc > (18446744073709551615ULL - d) / base) return 0;
        acc = acc * base + d;
    }
    if (out) *out = acc;
    return 1;
}

/* ============================================================================
 * C11 Flat-POD Parser (Zero Recursion, Exact Natural Alignment)
 * ============================================================================ */

typedef struct {
    char name[64];
    i64  value;
} FcConstEntry;

typedef struct {
    char     name[64];
    char     rename_from[FC_SCHEMA_MAX_PATH];
    FcTypeId prim_type;
    i32      struct_idx;
    u32      count;
    u32      elem_size;
    u32      elem_align;
    u32      offset;
} FcMemberDef;

typedef struct {
    char         tag_name[64];
    char         typedef_name[64];
    b32          is_complete;
    b32          is_inline_anon;
    u32          struct_size;
    u32          struct_align;
    u32          member_count;
    FcMemberDef *members;
} FcStructDef;

typedef struct {
    const char  *src;
    usize        len;
    usize        pos;
    u32          schema_ver;
    char         pending_rename[FC_SCHEMA_MAX_PATH];
    b32          has_pending_rename;
    b32          has_error;
    char        *err;
    usize        err_cap;
    FcConstEntry consts[FC_MAX_CONSTS];
    u32          const_count;
    FcStructDef *structs;
    u32          struct_count;
} FcParser;

typedef enum {
    FC_TOK_EOF = 0,
    FC_TOK_IDENT,
    FC_TOK_INT,
    FC_TOK_PUNCT,
} FcTokKind;

typedef struct {
    FcTokKind kind;
    char      text[128];
    i64       int_val;
    usize     start;
    usize     end;
} FcTok;

internal b32 fc_is_id_start(u8 c) {
    return ascii_is_alpha(c) || c == '_';
}

internal b32 fc_is_id_char(u8 c) {
    return ascii_is_alnum(c) || c == '_';
}

internal void fc_parser_fail(FcParser *p, const char *msg) {
    if (!p->has_error) {
        p->has_error = 1;
        fc_set_err(p->err, p->err_cap, msg);
    }
}

internal void fc_parser_add_const(FcParser *p, const char *name, i64 val) {
    if (!name || !name[0]) return;
    for (u32 i = 0; i < p->const_count; i++) {
        if (cstr_eq(p->consts[i].name, name)) {
            p->consts[i].value = val;
            return;
        }
    }
    if (p->const_count < (u32)FC_MAX_CONSTS) {
        s8_copy_z(s8_from_cstr(name), p->consts[p->const_count].name, sizeof(p->consts[0].name));
        p->consts[p->const_count].value = val;
        p->const_count++;
    }
}

internal b32 fc_parser_lookup_const(const FcParser *p, const char *name, i64 *out_val) {
    for (u32 i = 0; i < p->const_count; i++) {
        if (cstr_eq(p->consts[i].name, name)) {
            if (out_val) *out_val = p->consts[i].value;
            return 1;
        }
    }
    return 0;
}

internal void fc_parse_comment_annotation(FcParser *p, const char *txt, usize n,
                                          char *out_inline_rename, usize rename_cap) {
    s8 s = s8_from_parts(txt, (isize)n);
    isize ver_pos = s8_find(s, s8_lit("@schema_version("));
    if (ver_pos >= 0) {
        s8 after = s8_slice(s, ver_pos + 16, s.len);
        s8_cut_result cr = s8_cut(after, ')');
        if (cr.ok) {
            i64 ver = 0;
            if (s8_parse_i64(cr.head, &ver) && ver >= 1 && ver <= 0x7FFFFFFFLL) {
                p->schema_ver = (u32)ver;
            } else {
                fc_parser_fail(p, "schema_invalid_version: @schema_version requires positive integer");
            }
        }
    }
    isize ren_pos = s8_find(s, s8_lit("@rename_from("));
    if (ren_pos >= 0) {
        s8 after = s8_slice(s, ren_pos + 13, s.len);
        s8_cut_result cr = s8_cut(after, ')');
        if (cr.ok) {
            s8 name = s8_trim(cr.head);
            if (name.len > 0 && name.len < (isize)FC_SCHEMA_MAX_PATH) {
                if (out_inline_rename && rename_cap > 0) {
                    s8_copy_z(name, out_inline_rename, rename_cap);
                } else {
                    s8_copy_z(name, p->pending_rename, sizeof(p->pending_rename));
                    p->has_pending_rename = 1;
                }
            } else {
                fc_parser_fail(p, "schema_invalid_rename: empty or oversized @rename_from");
            }
        }
    }
}

internal i32 fc_expr_prec(i32 op) {
    if (op == 'p' || op == 'm' || op == '~') return 7;
    if (op == '*' || op == '/' || op == '%') return 6;
    if (op == '+' || op == '-') return 5;
    if (op == '<' || op == '>') return 4;
    if (op == '&') return 3;
    if (op == '^') return 2;
    if (op == '|') return 1;
    return 0;
}

internal b32 fc_expr_apply_op(i32 op, i64 *vals, u32 *vn) {
    if (op == 'p' || op == 'm' || op == '~') {
        if (*vn < 1u) return 0;
        i64 a = vals[--(*vn)];
        if (op == 'm') a = (i64)(0ULL - (u64)a);
        else if (op == '~') a = ~a;
        vals[(*vn)++] = a;
        return 1;
    }
    if (*vn < 2u) return 0;
    i64 b = vals[--(*vn)];
    i64 a = vals[--(*vn)];
    if (op == '+') {
        vals[(*vn)++] = (i64)((u64)a + (u64)b);
    } else if (op == '-') {
        vals[(*vn)++] = (i64)((u64)a - (u64)b);
    } else if (op == '*') {
        vals[(*vn)++] = (i64)((u64)a * (u64)b);
    } else if (op == '/') {
        if (b == 0 || (a == (-9223372036854775807LL - 1LL) && b == -1)) return 0;
        vals[(*vn)++] = a / b;
    } else if (op == '%') {
        if (b == 0 || (a == (-9223372036854775807LL - 1LL) && b == -1)) return 0;
        vals[(*vn)++] = a % b;
    } else if (op == '<') {
        if (b < 0 || b >= 63) return 0;
        vals[(*vn)++] = (i64)((u64)a << (u32)b);
    } else if (op == '>') {
        if (b < 0 || b >= 63) return 0;
        vals[(*vn)++] = a >> (u32)b;
    } else if (op == '&') {
        vals[(*vn)++] = a & b;
    } else if (op == '^') {
        vals[(*vn)++] = a ^ b;
    } else if (op == '|') {
        vals[(*vn)++] = a | b;
    } else {
        return 0;
    }
    return 1;
}

/* Iterative shunting-yard integer constant expression evaluator (zero recursion). */
internal b32 fc_eval_expr(FcParser *p, const char *expr, usize expr_len, i64 *out_val) {
    typedef struct {
        i32 kind; /* 0 = val, 1 = op */
        i64 val;
        i32 op;   /* '(',')','+','-','*','/','%','~','<'(<<),'>'(>>),'&','^','|','p'(u+),'m'(u-) */
    } ExprTok;

    ExprTok toks[FC_MAX_EXPR_TOKENS];
    u32 ntok = 0;
    usize i = 0;
    b32 expect_operand = 1;

    for (u32 step = 0; step < (u32)expr_len + 1u && i < expr_len; step++) {
        u8 c = (u8)expr[i];
        if (ascii_is_space(c)) {
            i++;
            continue;
        }
        if (c == '/' && i + 1 < expr_len && expr[i + 1] == '*') {
            i += 2;
            b32 closed = 0;
            for (; i + 1 < expr_len; i++) {
                if (expr[i] == '*' && expr[i + 1] == '/') {
                    i += 2;
                    closed = 1;
                    break;
                }
            }
            if (!closed) return 0;
            continue;
        }
        if (c == '/' && i + 1 < expr_len && expr[i + 1] == '/') {
            break;
        }
        if (ntok >= (u32)FC_MAX_EXPR_TOKENS) return 0;

        if (c == '\'') {
            if (i + 3 <= expr_len && expr[i + 2] == '\'') {
                toks[ntok].kind = 0;
                toks[ntok].val = (i64)(u8)expr[i + 1];
                ntok++;
                i += 3;
                expect_operand = 0;
                continue;
            }
            return 0;
        }

        if (ascii_is_digit(c)) {
            usize start = i;
            u64 base = 10ULL;
            if (c == '0' && i + 1 < expr_len && (expr[i + 1] == 'x' || expr[i + 1] == 'X')) {
                base = 16ULL;
                i += 2;
            } else if (c == '0' && i + 1 < expr_len && (expr[i + 1] == 'b' || expr[i + 1] == 'B')) {
                base = 2ULL;
                i += 2;
            } else if (c == '0' && i + 1 < expr_len && expr[i + 1] >= '0' && expr[i + 1] <= '7') {
                base = 8ULL;
                i += 1;
            }
            u64 acc = 0ULL;
            b32 got_digit = (base == 8ULL);
            for (; i < expr_len; i++) {
                u8 dch = (u8)expr[i];
                u64 d = 0ULL;
                if (dch >= '0' && dch <= '9') d = (u64)(dch - '0');
                else if (dch >= 'a' && dch <= 'f') d = (u64)(dch - 'a' + 10);
                else if (dch >= 'A' && dch <= 'F') d = (u64)(dch - 'A' + 10);
                else break;
                if (d >= base) return 0;
                if (acc > (9223372036854775807ULL - d) / base) return 0;
                acc = acc * base + d;
                got_digit = 1;
            }
            if (!got_digit && i == start) return 0;
            for (; i < expr_len && (expr[i] == 'u' || expr[i] == 'U' || expr[i] == 'l' || expr[i] == 'L'); i++) {
            }
            toks[ntok].kind = 0;
            toks[ntok].val = (i64)acc;
            ntok++;
            expect_operand = 0;
            continue;
        }

        if (fc_is_id_start(c)) {
            usize start = i;
            for (i++; i < expr_len && fc_is_id_char((u8)expr[i]); i++) {
            }
            char name[64];
            s8_copy_z(s8_from_parts(expr + start, (isize)(i - start)), name, sizeof(name));
            i64 cv = 0;
            if (!fc_parser_lookup_const(p, name, &cv)) return 0;
            toks[ntok].kind = 0;
            toks[ntok].val = cv;
            ntok++;
            expect_operand = 0;
            continue;
        }

        if (c == '(') {
            toks[ntok].kind = 1;
            toks[ntok].op = '(';
            ntok++;
            i++;
            expect_operand = 1;
            continue;
        }
        if (c == ')') {
            toks[ntok].kind = 1;
            toks[ntok].op = ')';
            ntok++;
            i++;
            expect_operand = 0;
            continue;
        }
        if (c == '<' && i + 1 < expr_len && expr[i + 1] == '<') {
            toks[ntok].kind = 1;
            toks[ntok].op = '<';
            ntok++;
            i += 2;
            expect_operand = 1;
            continue;
        }
        if (c == '>' && i + 1 < expr_len && expr[i + 1] == '>') {
            toks[ntok].kind = 1;
            toks[ntok].op = '>';
            ntok++;
            i += 2;
            expect_operand = 1;
            continue;
        }
        if (c == '+' || c == '-' || c == '~') {
            toks[ntok].kind = 1;
            if (expect_operand) {
                toks[ntok].op = (c == '+') ? 'p' : ((c == '-') ? 'm' : '~');
            } else {
                if (c == '~') return 0;
                toks[ntok].op = (i32)c;
            }
            ntok++;
            i++;
            expect_operand = 1;
            continue;
        }
        if (c == '*' || c == '/' || c == '%' || c == '&' || c == '^' || c == '|') {
            if (expect_operand) return 0;
            toks[ntok].kind = 1;
            toks[ntok].op = (i32)c;
            ntok++;
            i++;
            expect_operand = 1;
            continue;
        }
        return 0;
    }

    if (ntok == 0 || expect_operand) return 0;

    i64 vals[FC_MAX_EXPR_STACK];
    i32 ops[FC_MAX_EXPR_STACK];
    u32 vn = 0;
    u32 on = 0;

    for (u32 ti = 0; ti < ntok; ti++) {
        if (toks[ti].kind == 0) {
            if (vn >= (u32)FC_MAX_EXPR_STACK) return 0;
            vals[vn++] = toks[ti].val;
            continue;
        }
        i32 op = toks[ti].op;
        if (op == '(') {
            if (on >= (u32)FC_MAX_EXPR_STACK) return 0;
            ops[on++] = op;
            continue;
        }
        if (op == ')') {
            b32 matched = 0;
            for (u32 step = 0; step < (u32)FC_MAX_EXPR_STACK && on > 0; step++) {
                i32 top = ops[--on];
                if (top == '(') {
                    matched = 1;
                    break;
                }
                if (!fc_expr_apply_op(top, vals, &vn)) return 0;
            }
            if (!matched) return 0;
            continue;
        }

        i32 prec_cur = fc_expr_prec(op);
        b32 right_assoc = (op == 'p' || op == 'm' || op == '~');

        for (u32 step = 0; step < (u32)FC_MAX_EXPR_STACK && on > 0; step++) {
            i32 top = ops[on - 1];
            if (top == '(') break;
            i32 prec_top = fc_expr_prec(top);
            if (prec_top > prec_cur || (prec_top == prec_cur && !right_assoc)) {
                on--;
                if (!fc_expr_apply_op(top, vals, &vn)) return 0;
            } else {
                break;
            }
        }
        if (on >= (u32)FC_MAX_EXPR_STACK) return 0;
        ops[on++] = op;
    }

    for (u32 step = 0; step < (u32)FC_MAX_EXPR_STACK && on > 0; step++) {
        i32 top = ops[--on];
        if (top == '(') return 0;
        if (!fc_expr_apply_op(top, vals, &vn)) return 0;
    }

    if (vn != 1u || on != 0u) return 0;
    if (out_val) *out_val = vals[0];
    return 1;
}

internal void fc_parser_handle_directive(FcParser *p) {
    /* p->pos points at '#' */
    p->pos++;
    usize start = p->pos;
    for (usize step = 0; step < p->len + 1u && p->pos < p->len; step++) {
        if (p->src[p->pos] == '\\' && p->pos + 1 < p->len && p->src[p->pos + 1] == '\n') {
            p->pos += 2;
            continue;
        }
        if (p->src[p->pos] == '\n') {
            p->pos++;
            break;
        }
        p->pos++;
    }
    usize end = p->pos;
    s8 line = s8_trim(s8_from_parts(p->src + start, (isize)(end - start)));
    if (line.len == 0) return;

    s8 rest = line;
    s8 dir = s8_next_word(&rest);
    if (!s8_eq(dir, s8_lit("define"))) return;

    rest = s8_trim(rest);
    if (rest.len == 0 || !fc_is_id_start(rest.data[0])) return;
    isize nlen = 1;
    for (; nlen < rest.len && fc_is_id_char(rest.data[nlen]); nlen++) {
    }
    /* Ignore function-like macros #define FOO(x) ... */
    if (nlen < rest.len && rest.data[nlen] == '(') return;
    char name[64];
    s8_copy_z(s8_slice(rest, 0, nlen), name, sizeof(name));
    s8 body = s8_trim(s8_slice(rest, nlen, rest.len));
    if (body.len == 0) return;

    i64 val = 0;
    if (fc_eval_expr(p, (const char *)body.data, (usize)body.len, &val)) {
        fc_parser_add_const(p, name, val);
    }
}

internal void fc_parser_skip_ws_comments(FcParser *p, b32 stop_at_newline,
                                         char *inline_rename, usize rename_cap) {
    for (usize step = 0; step < p->len + 1u && p->pos < p->len; step++) {
        u8 c = (u8)p->src[p->pos];
        if (stop_at_newline && c == '\n') return;
        if (ascii_is_space(c)) {
            p->pos++;
            continue;
        }
        if (c == '/' && p->pos + 1 < p->len && p->src[p->pos + 1] == '*') {
            usize cstart = p->pos + 2;
            p->pos += 2;
            b32 closed = 0;
            for (; p->pos + 1 < p->len; p->pos++) {
                if (p->src[p->pos] == '*' && p->src[p->pos + 1] == '/') {
                    fc_parse_comment_annotation(p, p->src + cstart, p->pos - cstart,
                                                inline_rename, rename_cap);
                    p->pos += 2;
                    closed = 1;
                    break;
                }
            }
            if (!closed) {
                p->pos = p->len;
                fc_parser_fail(p, "schema_unterminated_comment");
                return;
            }
            continue;
        }
        if (c == '/' && p->pos + 1 < p->len && p->src[p->pos + 1] == '/') {
            usize cstart = p->pos + 2;
            p->pos += 2;
            for (; p->pos < p->len && p->src[p->pos] != '\n'; p->pos++) {
            }
            fc_parse_comment_annotation(p, p->src + cstart, p->pos - cstart,
                                        inline_rename, rename_cap);
            continue;
        }
        if (!stop_at_newline && c == '#') {
            fc_parser_handle_directive(p);
            continue;
        }
        return;
    }
}

internal b32 fc_parser_next_tok(FcParser *p, FcTok *out) {
    MemoryZeroStruct(out);
    fc_parser_skip_ws_comments(p, 0, NULL, 0);
    if (p->has_error || p->pos >= p->len) {
        out->kind = FC_TOK_EOF;
        return 0;
    }
    out->start = p->pos;
    u8 c = (u8)p->src[p->pos];
    if (fc_is_id_start(c)) {
        p->pos++;
        for (; p->pos < p->len && fc_is_id_char((u8)p->src[p->pos]); p->pos++) {
        }
        out->end = p->pos;
        out->kind = FC_TOK_IDENT;
        s8_copy_z(s8_from_parts(p->src + out->start, (isize)(out->end - out->start)),
                  out->text, sizeof(out->text));
        return 1;
    }
    if (ascii_is_digit(c)) {
        p->pos++;
        for (; p->pos < p->len && (fc_is_id_char((u8)p->src[p->pos])); p->pos++) {
        }
        out->end = p->pos;
        out->kind = FC_TOK_INT;
        s8_copy_z(s8_from_parts(p->src + out->start, (isize)(out->end - out->start)),
                  out->text, sizeof(out->text));
        i64 v = 0;
        if (!fc_eval_expr(p, out->text, (usize)cstr_len(out->text), &v)) {
            fc_parser_fail(p, "schema_invalid_integer");
            return 0;
        }
        out->int_val = v;
        return 1;
    }
    out->kind = FC_TOK_PUNCT;
    out->text[0] = (char)c;
    out->text[1] = '\0';
    p->pos++;
    out->end = p->pos;
    return 1;
}

internal FcTypeId fc_lookup_prim_name(const char *s) {
    if (cstr_eq(s, "u8") || cstr_eq(s, "uint8") || cstr_eq(s, "uint8_t") || cstr_eq(s, "byte")) return FC_TYPE_U8;
    if (cstr_eq(s, "u16") || cstr_eq(s, "uint16") || cstr_eq(s, "uint16_t")) return FC_TYPE_U16;
    if (cstr_eq(s, "u32") || cstr_eq(s, "uint32") || cstr_eq(s, "uint32_t") || cstr_eq(s, "uint")) return FC_TYPE_U32;
    if (cstr_eq(s, "u64") || cstr_eq(s, "uint64") || cstr_eq(s, "uint64_t")) return FC_TYPE_U64;
    if (cstr_eq(s, "i8") || cstr_eq(s, "int8") || cstr_eq(s, "int8_t")) return FC_TYPE_I8;
    if (cstr_eq(s, "i16") || cstr_eq(s, "int16") || cstr_eq(s, "int16_t")) return FC_TYPE_I16;
    if (cstr_eq(s, "i32") || cstr_eq(s, "int32") || cstr_eq(s, "int32_t")) return FC_TYPE_I32;
    if (cstr_eq(s, "i64") || cstr_eq(s, "int64") || cstr_eq(s, "int64_t")) return FC_TYPE_I64;
    if (cstr_eq(s, "f32") || cstr_eq(s, "real32") || cstr_eq(s, "float")) return FC_TYPE_F32;
    if (cstr_eq(s, "f64") || cstr_eq(s, "real64") || cstr_eq(s, "double")) return FC_TYPE_F64;
    if (cstr_eq(s, "b32")) return FC_TYPE_B32;
    if (cstr_eq(s, "char")) return FC_TYPE_CHAR;
    if (cstr_eq(s, "bool") || cstr_eq(s, "_Bool") || cstr_eq(s, "boolean")) return FC_TYPE_BOOL;
    return FC_TYPE_NONE;
}

internal i32 fc_find_struct_by_name(const FcParser *p, const char *name, b32 match_tag_only) {
    for (i32 i = (i32)p->struct_count - 1; i >= 0; i--) {
        if (match_tag_only) {
            if (p->structs[i].tag_name[0] && cstr_eq(p->structs[i].tag_name, name)) return i;
        } else {
            if ((p->structs[i].typedef_name[0] && cstr_eq(p->structs[i].typedef_name, name)) ||
                (p->structs[i].tag_name[0] && cstr_eq(p->structs[i].tag_name, name))) {
                return i;
            }
        }
    }
    return -1;
}

internal i32 fc_parser_new_struct(FcParser *p, const char *tag_name, b32 is_inline_anon) {
    if (p->struct_count >= (u32)FC_SCHEMA_MAX_STRUCTS) {
        fc_parser_fail(p, "schema_too_many_structs");
        return -1;
    }
    u32 idx = p->struct_count++;
    FcStructDef *sd = &p->structs[idx];
    MemoryZeroStruct(sd);
    sd->members = (FcMemberDef *)os_mem_calloc((usize)FC_MAX_STRUCT_FIELDS, sizeof(FcMemberDef));
    if (!sd->members) {
        fc_parser_fail(p, "schema_oom");
        return -1;
    }
    if (tag_name && tag_name[0]) {
        s8_copy_z(s8_from_cstr(tag_name), sd->tag_name, sizeof(sd->tag_name));
    }
    sd->is_inline_anon = is_inline_anon;
    sd->struct_align = 1u;
    return (i32)idx;
}

internal b32 fc_parser_finalize_struct(FcParser *p, i32 sidx) {
    FcStructDef *sd = &p->structs[sidx];
    if (sd->member_count == 0u) {
        fc_parser_fail(p, "schema_empty_struct");
        return 0;
    }
    u32 off = 0u;
    u32 max_align = 1u;
    b32 ok = 1;
    for (u32 i = 0; i < sd->member_count; i++) {
        FcMemberDef *m = &sd->members[i];
        if (m->elem_align > max_align) max_align = m->elem_align;
        off = fc_align_up_u32(off, m->elem_align, &ok);
        if (!ok) {
            fc_parser_fail(p, "schema_size_overflow");
            return 0;
        }
        m->offset = off;
        if (m->elem_size == 0u || m->count == 0u || m->count > (u32)FC_SCHEMA_MAX_BYTES / m->elem_size) {
            fc_parser_fail(p, "schema_size_overflow");
            return 0;
        }
        u32 bytes = m->elem_size * m->count;
        if (off > (u32)FC_SCHEMA_MAX_BYTES - bytes) {
            fc_parser_fail(p, "schema_size_overflow");
            return 0;
        }
        off += bytes;
    }
    u32 total = fc_align_up_u32(off, max_align, &ok);
    if (!ok || total == 0u) {
        fc_parser_fail(p, "schema_size_overflow");
        return 0;
    }
    sd->struct_align = max_align;
    sd->struct_size = total;
    sd->is_complete = 1;
    return 1;
}

internal b32 fc_parser_parse_array_dims(FcParser *p, FcTok *cur, u32 *out_count) {
    u64 count = 1ULL;
    for (u32 dim = 0; dim < 8u; dim++) {
        if (!(cur->kind == FC_TOK_PUNCT && cur->text[0] == '[')) break;
        usize expr_start = p->pos;
        usize depth = 1;
        b32 found_close = 0;
        usize expr_end = expr_start;
        for (usize step = 0; step < p->len + 1u && p->pos < p->len; step++) {
            char ch = p->src[p->pos];
            if (ch == '[') {
                depth++;
                p->pos++;
            } else if (ch == ']') {
                depth--;
                if (depth == 0) {
                    expr_end = p->pos;
                    p->pos++;
                    found_close = 1;
                    break;
                }
                p->pos++;
            } else if (ch == '/' && p->pos + 1 < p->len && p->src[p->pos + 1] == '*') {
                p->pos += 2;
                b32 closed = 0;
                for (; p->pos + 1 < p->len; p->pos++) {
                    if (p->src[p->pos] == '*' && p->src[p->pos + 1] == '/') {
                        p->pos += 2;
                        closed = 1;
                        break;
                    }
                }
                if (!closed) {
                    fc_parser_fail(p, "schema_unterminated_comment");
                    return 0;
                }
            } else if (ch == '/' && p->pos + 1 < p->len && p->src[p->pos + 1] == '/') {
                for (; p->pos < p->len && p->src[p->pos] != '\n'; p->pos++) {
                }
            } else {
                p->pos++;
            }
        }
        if (!found_close) {
            fc_parser_fail(p, "schema_invalid_array_size: missing ']'");
            return 0;
        }
        s8 dim_expr = s8_trim(s8_from_parts(p->src + expr_start, (isize)(expr_end - expr_start)));
        i64 dim_val = 0;
        if (dim_expr.len == 0 || !fc_eval_expr(p, (const char *)dim_expr.data, (usize)dim_expr.len, &dim_val) || dim_val <= 0) {
            fc_parser_fail(p, "schema_invalid_array_size: array bound must be positive constant expression");
            return 0;
        }
        if ((u64)dim_val > (u64)FC_SCHEMA_MAX_BYTES / count) {
            fc_parser_fail(p, "schema_invalid_array_size: array size overflow");
            return 0;
        }
        count *= (u64)dim_val;
        fc_parser_next_tok(p, cur);
    }
    if (count == 0ULL || count > (u64)FC_SCHEMA_MAX_BYTES) {
        fc_parser_fail(p, "schema_invalid_array_size: array size out of bounds");
        return 0;
    }
    *out_count = (u32)count;
    return 1;
}

internal b32 fc_parser_skip_enum(FcParser *p, b32 has_typedef) {
    FcTok tok;
    if (!fc_parser_next_tok(p, &tok)) {
        fc_parser_fail(p, "schema_bad_enum");
        return 0;
    }
    if (tok.kind == FC_TOK_IDENT) {
        if (!fc_parser_next_tok(p, &tok)) {
            fc_parser_fail(p, "schema_bad_enum");
            return 0;
        }
    }
    if (!(tok.kind == FC_TOK_PUNCT && tok.text[0] == '{')) {
        /* Forward declaration or enum typedef alias: skip to ';' */
        for (u32 step = 0; step < 64u && tok.kind != FC_TOK_EOF; step++) {
            if (tok.kind == FC_TOK_PUNCT && tok.text[0] == ';') return 1;
            fc_parser_next_tok(p, &tok);
        }
        fc_parser_fail(p, "schema_bad_enum");
        return 0;
    }
    i64 next_val = 0;
    for (u32 step = 0; step < 512u; step++) {
        if (!fc_parser_next_tok(p, &tok)) {
            fc_parser_fail(p, "schema_bad_enum: unterminated enum");
            return 0;
        }
        if (tok.kind == FC_TOK_PUNCT && tok.text[0] == '}') break;
        if (tok.kind != FC_TOK_IDENT) {
            fc_parser_fail(p, "schema_bad_enum: expected enumerator identifier");
            return 0;
        }
        char ename[64];
        s8_copy_z(s8_from_cstr(tok.text), ename, sizeof(ename));
        if (!fc_parser_next_tok(p, &tok)) {
            fc_parser_fail(p, "schema_bad_enum");
            return 0;
        }
        if (tok.kind == FC_TOK_PUNCT && tok.text[0] == '=') {
            usize es = p->pos;
            usize ee = es;
            for (usize k = 0; k < p->len + 1u && p->pos < p->len; k++) {
                char ch = p->src[p->pos];
                if (ch == ',' || ch == '}') {
                    ee = p->pos;
                    break;
                }
                if (ch == '/' && p->pos + 1 < p->len && p->src[p->pos + 1] == '*') {
                    p->pos += 2;
                    for (; p->pos + 1 < p->len; p->pos++) {
                        if (p->src[p->pos] == '*' && p->src[p->pos + 1] == '/') {
                            p->pos += 2;
                            break;
                        }
                    }
                    continue;
                }
                if (ch == '/' && p->pos + 1 < p->len && p->src[p->pos + 1] == '/') {
                    for (; p->pos < p->len && p->src[p->pos] != '\n'; p->pos++) {
                    }
                    continue;
                }
                p->pos++;
            }
            s8 ev_s = s8_trim(s8_from_parts(p->src + es, (isize)(ee - es)));
            i64 ev = 0;
            if (!fc_eval_expr(p, (const char *)ev_s.data, (usize)ev_s.len, &ev)) {
                fc_parser_fail(p, "schema_bad_enum: invalid enumerator expression");
                return 0;
            }
            next_val = ev;
            if (!fc_parser_next_tok(p, &tok)) {
                fc_parser_fail(p, "schema_bad_enum");
                return 0;
            }
        }
        fc_parser_add_const(p, ename, next_val);
        next_val++;
        if (tok.kind == FC_TOK_PUNCT && tok.text[0] == '}') break;
        if (!(tok.kind == FC_TOK_PUNCT && tok.text[0] == ',')) {
            fc_parser_fail(p, "schema_bad_enum: expected ',' or '}'");
            return 0;
        }
    }
    (void)has_typedef;
    for (u32 step = 0; step < 8u; step++) {
        if (!fc_parser_next_tok(p, &tok)) {
            fc_parser_fail(p, "schema_bad_enum: expected ';'");
            return 0;
        }
        if (tok.kind == FC_TOK_PUNCT && tok.text[0] == ';') return 1;
    }
    fc_parser_fail(p, "schema_bad_enum: expected ';'");
    return 0;
}

internal b32 fc_parser_add_member(FcParser *p, i32 sidx, const char *name,
                                  const char *rename_from,
                                  FcTypeId prim_type, i32 ref_struct_idx,
                                  u32 count) {
    FcStructDef *sd = &p->structs[sidx];
    if (sd->member_count >= (u32)FC_MAX_STRUCT_FIELDS) {
        fc_parser_fail(p, "schema_too_many_struct_members");
        return 0;
    }
    FcMemberDef *m = &sd->members[sd->member_count++];
    MemoryZeroStruct(m);
    s8_copy_z(s8_from_cstr(name), m->name, sizeof(m->name));
    if (rename_from && rename_from[0]) {
        s8_copy_z(s8_from_cstr(rename_from), m->rename_from, sizeof(m->rename_from));
    }
    m->prim_type = prim_type;
    m->struct_idx = ref_struct_idx;
    m->count = count;
    if (ref_struct_idx >= 0) {
        const FcStructDef *ref = &p->structs[ref_struct_idx];
        m->elem_size = ref->struct_size;
        m->elem_align = ref->struct_align;
    } else {
        m->elem_size = fc_type_size(prim_type);
        m->elem_align = fc_type_align(prim_type);
    }
    if (m->elem_size == 0u || m->count == 0u || m->count > (u32)FC_SCHEMA_MAX_BYTES / m->elem_size) {
        fc_parser_fail(p, "schema_size_overflow");
        return 0;
    }
    return 1;
}

internal b32 fc_parse_c_spec_type(FcParser *p, FcTok *tok, FcTypeId *out_type) {
    b32 saw_signed = 0;
    b32 saw_unsigned = 0;
    b32 saw_short = 0;
    i32 long_count = 0;
    b32 saw_int = 0;
    b32 saw_char = 0;
    for (u32 k = 0; k < 6u; k++) {
        if (tok->kind != FC_TOK_IDENT) break;
        if (cstr_eq(tok->text, "signed")) {
            saw_signed = 1;
        } else if (cstr_eq(tok->text, "unsigned")) {
            saw_unsigned = 1;
        } else if (cstr_eq(tok->text, "short")) {
            saw_short = 1;
        } else if (cstr_eq(tok->text, "long")) {
            long_count++;
        } else if (cstr_eq(tok->text, "int")) {
            saw_int = 1;
        } else if (cstr_eq(tok->text, "char")) {
            saw_char = 1;
        } else {
            break;
        }
        fc_parser_next_tok(p, tok);
    }
    if (saw_signed && saw_unsigned) {
        fc_parser_fail(p, "schema_bad_type: conflicting signed/unsigned");
        return 0;
    }
    if (saw_char) {
        if (saw_short || long_count > 0 || saw_int) {
            fc_parser_fail(p, "schema_bad_type: invalid char qualifier");
            return 0;
        }
        if (saw_signed) *out_type = FC_TYPE_I8;
        else if (saw_unsigned) *out_type = FC_TYPE_U8;
        else *out_type = FC_TYPE_CHAR;
        return 1;
    }
    if (saw_short) {
        if (long_count > 0) {
            fc_parser_fail(p, "schema_bad_type: invalid short/long combination");
            return 0;
        }
        *out_type = saw_unsigned ? FC_TYPE_U16 : FC_TYPE_I16;
        return 1;
    }
    if (long_count == 2) {
        *out_type = saw_unsigned ? FC_TYPE_U64 : FC_TYPE_I64;
        return 1;
    }
    if (long_count == 1) {
        fc_parser_fail(p, "schema_bad_type: ambiguous type 'long' (use i32/i64 or long long)");
        return 0;
    }
    if (long_count > 2) {
        fc_parser_fail(p, "schema_bad_type: invalid long qualifier");
        return 0;
    }
    *out_type = saw_unsigned ? FC_TYPE_U32 : FC_TYPE_I32;
    return 1;
}

typedef struct {
    i32  struct_idx;
    b32  is_typedef;
    b32  is_inline_member;
} FcParseFrame;

internal b32 fc_parser_finish_inline_member(FcParser *p, i32 parent_idx, i32 child_idx,
                                            const char *rename_from) {
    FcTok tok;
    if (!fc_parser_next_tok(p, &tok)) {
        fc_parser_fail(p, "schema_unterminated_inline_struct");
        return 0;
    }
    if (tok.kind == FC_TOK_PUNCT && tok.text[0] == '*') {
        fc_parser_fail(p, "schema_has_pointer: pointers are not allowed in flat POD schemas");
        return 0;
    }
    if (tok.kind != FC_TOK_IDENT) {
        fc_parser_fail(p, "schema_expected_member_name");
        return 0;
    }
    char mname[64];
    s8_copy_z(s8_from_cstr(tok.text), mname, sizeof(mname));
    if (!fc_parser_next_tok(p, &tok)) {
        fc_parser_fail(p, "schema_expected_semicolon");
        return 0;
    }
    u32 count = 1u;
    if (tok.kind == FC_TOK_PUNCT && tok.text[0] == '[') {
        if (!fc_parser_parse_array_dims(p, &tok, &count)) return 0;
    }
    if (tok.kind == FC_TOK_PUNCT && tok.text[0] == ',') {
        fc_parser_fail(p, "schema_multi_decl: one field declaration per statement");
        return 0;
    }
    if (!(tok.kind == FC_TOK_PUNCT && tok.text[0] == ';')) {
        fc_parser_fail(p, "schema_expected_semicolon");
        return 0;
    }
    char eff_rename[FC_SCHEMA_MAX_PATH];
    MemoryZero(eff_rename, sizeof(eff_rename));
    if (rename_from && rename_from[0]) {
        s8_copy_z(s8_from_cstr(rename_from), eff_rename, sizeof(eff_rename));
    }
    fc_parser_skip_ws_comments(p, 1, eff_rename, sizeof(eff_rename));
    return fc_parser_add_member(p, parent_idx, mname, eff_rename, FC_TYPE_NONE, child_idx, count);
}

internal b32 fc_parser_parse_all(FcParser *p) {
    FcParseFrame stack[FC_SCHEMA_MAX_DEPTH];
    u32 depth = 0u;

    for (u32 step = 0; step < (u32)FC_MAX_PARSE_STEPS; step++) {
        if (p->has_error) return 0;
        FcTok tok;
        if (!fc_parser_next_tok(p, &tok)) {
            if (p->has_error) return 0;
            if (depth != 0u) {
                fc_parser_fail(p, "schema_unbalanced: unclosed struct brace");
                return 0;
            }
            return 1;
        }

        if (depth == 0u) {
            if (tok.kind == FC_TOK_PUNCT && tok.text[0] == ';') continue;
            if (tok.kind == FC_TOK_IDENT && cstr_eq(tok.text, "enum")) {
                if (!fc_parser_skip_enum(p, 0)) return 0;
                continue;
            }
            if (tok.kind == FC_TOK_IDENT && cstr_eq(tok.text, "union")) {
                fc_parser_fail(p, "schema_has_union: unions are not allowed in flat POD schemas");
                return 0;
            }
            b32 is_typedef = 0;
            if (tok.kind == FC_TOK_IDENT && cstr_eq(tok.text, "typedef")) {
                is_typedef = 1;
                if (!fc_parser_next_tok(p, &tok)) {
                    fc_parser_fail(p, "schema_bad_typedef");
                    return 0;
                }
                if (tok.kind == FC_TOK_IDENT && cstr_eq(tok.text, "enum")) {
                    if (!fc_parser_skip_enum(p, 1)) return 0;
                    continue;
                }
                if (tok.kind == FC_TOK_IDENT && cstr_eq(tok.text, "union")) {
                    fc_parser_fail(p, "schema_has_union: unions are not allowed in flat POD schemas");
                    return 0;
                }
            }
            if (tok.kind == FC_TOK_IDENT && cstr_eq(tok.text, "struct")) {
                char tag[64];
                tag[0] = '\0';
                if (!fc_parser_next_tok(p, &tok)) {
                    fc_parser_fail(p, "schema_bad_struct");
                    return 0;
                }
                if (tok.kind == FC_TOK_IDENT) {
                    s8_copy_z(s8_from_cstr(tok.text), tag, sizeof(tag));
                    if (!fc_parser_next_tok(p, &tok)) {
                        fc_parser_fail(p, "schema_bad_struct");
                        return 0;
                    }
                }
                if (tok.kind == FC_TOK_PUNCT && tok.text[0] == '{') {
                    i32 sidx = fc_parser_new_struct(p, tag, 0);
                    if (sidx < 0) return 0;
                    if (depth >= (u32)FC_SCHEMA_MAX_DEPTH) {
                        fc_parser_fail(p, "schema_max_depth_exceeded");
                        return 0;
                    }
                    stack[depth].struct_idx = sidx;
                    stack[depth].is_typedef = is_typedef;
                    stack[depth].is_inline_member = 0;
                    depth++;
                    p->has_pending_rename = 0;
                    p->pending_rename[0] = '\0';
                    continue;
                }
                /* Forward struct declaration or typedef alias */
                for (u32 skip = 0; skip < 16u; skip++) {
                    if (tok.kind == FC_TOK_PUNCT && tok.text[0] == ';') break;
                    if (!fc_parser_next_tok(p, &tok)) {
                        fc_parser_fail(p, "schema_bad_struct");
                        return 0;
                    }
                }
                continue;
            }
            if (tok.kind == FC_TOK_PUNCT && tok.text[0] == '*') {
                fc_parser_fail(p, "schema_has_pointer: pointers are not allowed in flat POD schemas");
                return 0;
            }
            /* Skip unknown top-level declarations (e.g. typedef u32 Foo;) safely up to ';' */
            if (is_typedef) {
                for (u32 skip = 0; skip < 64u; skip++) {
                    if (tok.kind == FC_TOK_PUNCT && tok.text[0] == ';') break;
                    if (tok.kind == FC_TOK_PUNCT && tok.text[0] == '*') {
                        fc_parser_fail(p, "schema_has_pointer: pointers are not allowed in flat POD schemas");
                        return 0;
                    }
                    if (!fc_parser_next_tok(p, &tok)) break;
                }
                continue;
            }
            fc_parser_fail(p, "schema_unexpected_token");
            return 0;
        }

        /* Inside a struct body */
        i32 cur_sidx = stack[depth - 1u].struct_idx;
        if (tok.kind == FC_TOK_PUNCT && tok.text[0] == '}') {
            if (!fc_parser_finalize_struct(p, cur_sidx)) return 0;
            FcParseFrame closed = stack[--depth];
            if (closed.is_inline_member) {
                char saved_rename[FC_SCHEMA_MAX_PATH];
                saved_rename[0] = '\0';
                if (p->has_pending_rename) {
                    s8_copy_z(s8_from_cstr(p->pending_rename), saved_rename, sizeof(saved_rename));
                    p->has_pending_rename = 0;
                    p->pending_rename[0] = '\0';
                }
                if (!fc_parser_finish_inline_member(p, stack[depth - 1u].struct_idx, closed.struct_idx, saved_rename)) {
                    return 0;
                }
                continue;
            }
            if (closed.is_typedef) {
                if (!fc_parser_next_tok(p, &tok)) {
                    fc_parser_fail(p, "schema_expected_typedef_name");
                    return 0;
                }
                if (tok.kind == FC_TOK_PUNCT && tok.text[0] == '*') {
                    fc_parser_fail(p, "schema_has_pointer: pointer typedefs are not allowed");
                    return 0;
                }
                if (tok.kind != FC_TOK_IDENT) {
                    fc_parser_fail(p, "schema_expected_typedef_name");
                    return 0;
                }
                s8_copy_z(s8_from_cstr(tok.text), p->structs[closed.struct_idx].typedef_name,
                          sizeof(p->structs[closed.struct_idx].typedef_name));
                if (!fc_parser_next_tok(p, &tok) || !(tok.kind == FC_TOK_PUNCT && tok.text[0] == ';')) {
                    if (tok.kind == FC_TOK_PUNCT && tok.text[0] == '*') {
                        fc_parser_fail(p, "schema_has_pointer: pointer typedefs are not allowed");
                    } else {
                        fc_parser_fail(p, "schema_expected_semicolon");
                    }
                    return 0;
                }
            } else {
                if (!fc_parser_next_tok(p, &tok) || !(tok.kind == FC_TOK_PUNCT && tok.text[0] == ';')) {
                    fc_parser_fail(p, "schema_expected_semicolon");
                    return 0;
                }
            }
            continue;
        }

        char mem_rename[FC_SCHEMA_MAX_PATH];
        mem_rename[0] = '\0';
        if (p->has_pending_rename) {
            s8_copy_z(s8_from_cstr(p->pending_rename), mem_rename, sizeof(mem_rename));
            p->has_pending_rename = 0;
            p->pending_rename[0] = '\0';
        }

        /* Skip optional const qualifier */
        if (tok.kind == FC_TOK_IDENT && cstr_eq(tok.text, "const")) {
            if (!fc_parser_next_tok(p, &tok)) {
                fc_parser_fail(p, "schema_unexpected_eof");
                return 0;
            }
        }

        if (tok.kind == FC_TOK_IDENT && cstr_eq(tok.text, "union")) {
            fc_parser_fail(p, "schema_has_union: unions are not allowed in flat POD schemas");
            return 0;
        }
        if (tok.kind == FC_TOK_IDENT && cstr_eq(tok.text, "enum")) {
            fc_parser_fail(p, "schema_nested_enum: inline enums inside struct body are not allowed");
            return 0;
        }

        FcTypeId prim_type = FC_TYPE_NONE;
        i32 ref_sidx = -1;

        if (tok.kind == FC_TOK_IDENT && cstr_eq(tok.text, "struct")) {
            char stag[64];
            stag[0] = '\0';
            if (!fc_parser_next_tok(p, &tok)) {
                fc_parser_fail(p, "schema_bad_struct_member");
                return 0;
            }
            if (tok.kind == FC_TOK_IDENT) {
                s8_copy_z(s8_from_cstr(tok.text), stag, sizeof(stag));
                if (!fc_parser_next_tok(p, &tok)) {
                    fc_parser_fail(p, "schema_bad_struct_member");
                    return 0;
                }
            }
            if (tok.kind == FC_TOK_PUNCT && tok.text[0] == '{') {
                if (depth >= (u32)FC_SCHEMA_MAX_DEPTH) {
                    fc_parser_fail(p, "schema_max_depth_exceeded");
                    return 0;
                }
                i32 child = fc_parser_new_struct(p, stag, 1);
                if (child < 0) return 0;
                if (mem_rename[0]) {
                    s8_copy_z(s8_from_cstr(mem_rename), p->pending_rename, sizeof(p->pending_rename));
                    p->has_pending_rename = 1;
                }
                stack[depth].struct_idx = child;
                stack[depth].is_typedef = 0;
                stack[depth].is_inline_member = 1;
                depth++;
                continue;
            }
            if (!stag[0]) {
                fc_parser_fail(p, "schema_bad_struct_member");
                return 0;
            }
            ref_sidx = fc_find_struct_by_name(p, stag, 1);
            if (ref_sidx < 0) {
                /* Check if tag matches an open struct? It IS in p->structs! */
                char msg[128];
                cstr_fmt(msg, sizeof(msg), "schema_unknown_struct '%s'", stag);
                fc_parser_fail(p, msg);
                return 0;
            }
            if (!p->structs[ref_sidx].is_complete) {
                fc_parser_fail(p, "schema_recursive_struct: self-referential struct is not allowed");
                return 0;
            }
        } else if (tok.kind == FC_TOK_IDENT &&
                   (cstr_eq(tok.text, "signed") || cstr_eq(tok.text, "unsigned") ||
                    cstr_eq(tok.text, "short") || cstr_eq(tok.text, "long") ||
                    cstr_eq(tok.text, "int") || cstr_eq(tok.text, "char"))) {
            if (!fc_parse_c_spec_type(p, &tok, &prim_type)) return 0;
        } else if (tok.kind == FC_TOK_IDENT) {
            prim_type = fc_lookup_prim_name(tok.text);
            if (prim_type == FC_TYPE_NONE) {
                ref_sidx = fc_find_struct_by_name(p, tok.text, 0);
                if (ref_sidx < 0) {
                    char msg[160];
                    cstr_fmt(msg, sizeof(msg), "schema_bad_type '%s' (unknown flat POD type)", tok.text);
                    fc_parser_fail(p, msg);
                    return 0;
                }
                if (!p->structs[ref_sidx].is_complete) {
                    fc_parser_fail(p, "schema_recursive_struct: self-referential struct is not allowed");
                    return 0;
                }
            }
            if (!fc_parser_next_tok(p, &tok)) {
                fc_parser_fail(p, "schema_expected_member_name");
                return 0;
            }
        } else {
            fc_parser_fail(p, "schema_unexpected_token_in_struct");
            return 0;
        }

        if (tok.kind == FC_TOK_PUNCT && tok.text[0] == '*') {
            fc_parser_fail(p, "schema_has_pointer: pointers are not allowed in flat POD schemas");
            return 0;
        }
        if (tok.kind == FC_TOK_PUNCT && tok.text[0] == '(') {
            fc_parser_fail(p, "schema_has_func_ptr: function pointers are not allowed in flat POD schemas");
            return 0;
        }
        if (tok.kind != FC_TOK_IDENT) {
            fc_parser_fail(p, "schema_expected_member_name");
            return 0;
        }
        char mname[64];
        s8_copy_z(s8_from_cstr(tok.text), mname, sizeof(mname));
        if (!fc_parser_next_tok(p, &tok)) {
            fc_parser_fail(p, "schema_expected_semicolon");
            return 0;
        }
        if (tok.kind == FC_TOK_PUNCT && tok.text[0] == ':') {
            fc_parser_fail(p, "schema_has_bitfield: bitfields are not allowed in flat POD schemas");
            return 0;
        }
        if (tok.kind == FC_TOK_PUNCT && tok.text[0] == '(') {
            fc_parser_fail(p, "schema_has_func_ptr: function pointers are not allowed in flat POD schemas");
            return 0;
        }
        u32 count = 1u;
        if (tok.kind == FC_TOK_PUNCT && tok.text[0] == '[') {
            if (!fc_parser_parse_array_dims(p, &tok, &count)) return 0;
        }
        if (tok.kind == FC_TOK_PUNCT && tok.text[0] == ',') {
            fc_parser_fail(p, "schema_multi_decl: one field declaration per statement");
            return 0;
        }
        if (!(tok.kind == FC_TOK_PUNCT && tok.text[0] == ';')) {
            fc_parser_fail(p, "schema_expected_semicolon");
            return 0;
        }
        fc_parser_skip_ws_comments(p, 1, mem_rename, sizeof(mem_rename));
        if (!fc_parser_add_member(p, cur_sidx, mname, mem_rename, prim_type, ref_sidx, count)) {
            return 0;
        }
    }

    fc_parser_fail(p, "schema_parse_limit_exceeded");
    return 0;
}

typedef struct {
    i32  struct_idx;
    u32  member_idx;
    u32  arr_idx;
    u32  base_off;
    char prefix[FC_SCHEMA_MAX_PATH];
} FcFlattenFrame;

internal b32 fc_build_path(const char *prefix, const char *name, b32 with_idx, u32 idx,
                           char *out, usize cap) {
    usize n = 0;
    if (with_idx) {
        if (prefix && prefix[0]) {
            n = cstr_fmt(out, cap, "%s.%s[%u]", prefix, name, idx);
        } else {
            n = cstr_fmt(out, cap, "%s[%u]", name, idx);
        }
    } else {
        if (prefix && prefix[0]) {
            n = cstr_fmt(out, cap, "%s.%s", prefix, name);
        } else {
            n = cstr_fmt(out, cap, "%s", name);
        }
    }
    return n > 0 && n < cap;
}

internal u64 fc_compute_schema_hash(const FcSchema *s) {
    u64 h = FNV1A_64_OFFSET;
    h = fnv1a_bytes(h, &s->schema_id, sizeof(s->schema_id));
    h = fnv1a_bytes(h, &s->field_count, sizeof(s->field_count));
    for (u32 i = 0; i < s->field_count; i++) {
        const FcField *f = &s->fields[i];
        u32 t = (u32)f->type;
        h = fnv1a_cstr(h, f->path);
        h = fnv1a_bytes(h, &t, sizeof(t));
        h = fnv1a_bytes(h, &f->count, sizeof(f->count));
        h = fnv1a_bytes(h, &f->offset, sizeof(f->offset));
        h = fnv1a_bytes(h, &f->wire_offset, sizeof(f->wire_offset));
    }
    return h;
}

internal b32 fc_flatten_root(FcParser *p, i32 root_idx, FcSchema *out) {
    const FcStructDef *root = &p->structs[root_idx];
    if (root->typedef_name[0]) {
        s8_copy_z(s8_from_cstr(root->typedef_name), out->name, sizeof(out->name));
    } else if (root->tag_name[0]) {
        s8_copy_z(s8_from_cstr(root->tag_name), out->name, sizeof(out->name));
    } else {
        s8_copy_z(s8_lit("AppState"), out->name, sizeof(out->name));
    }
    out->schema_id = fnv1a_cstr(FNV1A_64_OFFSET, out->name);
    out->schema_ver = p->schema_ver;
    out->struct_size = root->struct_size;
    out->struct_align = root->struct_align;

    FcField *tmp_fields = (FcField *)os_mem_calloc((usize)FC_SCHEMA_MAX_FIELDS, sizeof(FcField));
    if (!tmp_fields) {
        fc_parser_fail(p, "schema_oom");
        return 0;
    }

    FcFlattenFrame stack[FC_SCHEMA_MAX_DEPTH];
    u32 depth = 0u;
    MemoryZeroStruct(&stack[0]);
    stack[0].struct_idx = root_idx;
    stack[0].member_idx = 0u;
    stack[0].arr_idx = 0u;
    stack[0].base_off = 0u;
    depth = 1u;

    u32 fcount = 0u;
    u32 wire_off = 0u;

    for (u32 step = 0; step < (u32)FC_SCHEMA_MAX_FIELDS * 4u + 16u && depth > 0u; step++) {
        FcFlattenFrame *fr = &stack[depth - 1u];
        const FcStructDef *sd = &p->structs[fr->struct_idx];
        if (fr->member_idx >= sd->member_count) {
            depth--;
            continue;
        }
        const FcMemberDef *m = &sd->members[fr->member_idx];
        if (m->struct_idx >= 0) {
            if (fr->arr_idx >= m->count) {
                fr->member_idx++;
                fr->arr_idx = 0u;
                continue;
            }
            if (depth >= (u32)FC_SCHEMA_MAX_DEPTH) {
                os_mem_free(tmp_fields);
                fc_parser_fail(p, "schema_max_depth_exceeded");
                return 0;
            }
            u32 sub_idx = fr->arr_idx++;
            FcFlattenFrame *nf = &stack[depth++];
            MemoryZeroStruct(nf);
            nf->struct_idx = m->struct_idx;
            nf->base_off = fr->base_off + m->offset + sub_idx * m->elem_size;
            if (!fc_build_path(fr->prefix, m->name, m->count > 1u, sub_idx,
                               nf->prefix, sizeof(nf->prefix))) {
                os_mem_free(tmp_fields);
                fc_parser_fail(p, "schema_path_too_long");
                return 0;
            }
            continue;
        }

        if (fcount >= (u32)FC_SCHEMA_MAX_FIELDS) {
            os_mem_free(tmp_fields);
            fc_parser_fail(p, "schema_too_many_fields");
            return 0;
        }
        FcField *df = &tmp_fields[fcount];
        MemoryZeroStruct(df);
        if (!fc_build_path(fr->prefix, m->name, 0, 0u, df->path, sizeof(df->path))) {
            os_mem_free(tmp_fields);
            fc_parser_fail(p, "schema_path_too_long");
            return 0;
        }
        df->path_hash = fnv1a_cstr(FNV1A_64_OFFSET, df->path);
        for (u32 prev = 0; prev < fcount; prev++) {
            if (tmp_fields[prev].path_hash == df->path_hash && cstr_eq(tmp_fields[prev].path, df->path)) {
                os_mem_free(tmp_fields);
                fc_parser_fail(p, "schema_duplicate_field");
                return 0;
            }
        }
        if (m->rename_from[0]) {
            if (cstr_find_char(m->rename_from, '.') != NULL || !fr->prefix[0]) {
                s8_copy_z(s8_from_cstr(m->rename_from), df->alias_from, sizeof(df->alias_from));
            } else {
                cstr_fmt(df->alias_from, sizeof(df->alias_from), "%s.%s", fr->prefix, m->rename_from);
            }
            df->alias_hash = fnv1a_cstr(FNV1A_64_OFFSET, df->alias_from);
        }
        df->type = m->prim_type;
        df->count = m->count;
        df->elem_size = m->elem_size;
        df->offset = fr->base_off + m->offset;
        df->byte_size = m->elem_size * m->count;
        if (wire_off > (u32)FC_SCHEMA_MAX_BYTES - df->byte_size) {
            os_mem_free(tmp_fields);
            fc_parser_fail(p, "schema_size_overflow");
            return 0;
        }
        df->wire_offset = wire_off;
        wire_off += df->byte_size;
        fcount++;
        fr->member_idx++;
        fr->arr_idx = 0u;
    }

    if (depth != 0u || fcount == 0u) {
        os_mem_free(tmp_fields);
        fc_parser_fail(p, depth != 0u ? "schema_flatten_limit_exceeded" : "schema_empty_struct");
        return 0;
    }

    FcField *exact = (FcField *)os_mem_calloc((usize)fcount, sizeof(FcField));
    if (!exact) {
        os_mem_free(tmp_fields);
        fc_parser_fail(p, "schema_oom");
        return 0;
    }
    MemoryCopy(exact, tmp_fields, (u64)fcount * sizeof(FcField));
    os_mem_free(tmp_fields);

    out->fields = exact;
    out->field_count = fcount;
    out->wire_payload_bytes = wire_off;
    out->schema_hash = fc_compute_schema_hash(out);
    return 1;
}

b32 fc_schema_parse_c(const char *src, usize src_len,
                      const char *root_struct_or_null,
                      FcSchema *out, char *err, usize err_cap) {
    if (out) MemoryZeroStruct(out);
    if (err && err_cap > 0) err[0] = '\0';
    if (!src || src_len == 0 || !out) {
        fc_set_err(err, err_cap, "schema_empty_input");
        return 0;
    }
    if (src_len > 1024u * 1024u) {
        fc_set_err(err, err_cap, "schema_source_too_large");
        return 0;
    }

    FcParser *p = (FcParser *)os_mem_calloc(1, sizeof(FcParser));
    if (!p) {
        fc_set_err(err, err_cap, "schema_oom");
        return 0;
    }
    p->structs = (FcStructDef *)os_mem_calloc((usize)FC_SCHEMA_MAX_STRUCTS, sizeof(FcStructDef));
    if (!p->structs) {
        os_mem_free(p);
        fc_set_err(err, err_cap, "schema_oom");
        return 0;
    }
    p->src = src;
    p->len = src_len;
    p->schema_ver = 1u;
    p->err = err;
    p->err_cap = err_cap;

    b32 ok = fc_parser_parse_all(p);
    if (ok) {
        if (p->struct_count == 0u) {
            fc_parser_fail(p, "schema_no_typedef");
            ok = 0;
        } else {
            i32 root_idx = -1;
            if (root_struct_or_null && root_struct_or_null[0]) {
                root_idx = fc_find_struct_by_name(p, root_struct_or_null, 0);
                if (root_idx < 0) {
                    fc_parser_fail(p, "schema_root_struct_not_found");
                    ok = 0;
                }
            } else {
                root_idx = fc_find_struct_by_name(p, "AppState", 0);
                if (root_idx < 0) {
                    for (i32 i = (i32)p->struct_count - 1; i >= 0; i--) {
                        if (!p->structs[i].is_inline_anon) {
                            root_idx = i;
                            break;
                        }
                    }
                }
                if (root_idx < 0) root_idx = (i32)p->struct_count - 1;
            }
            if (ok && root_idx >= 0) {
                ok = fc_flatten_root(p, root_idx, out);
            }
        }
    }

    for (u32 i = 0; i < p->struct_count; i++) {
        os_mem_free(p->structs[i].members);
    }
    os_mem_free(p->structs);
    os_mem_free(p);
    if (!ok) fc_schema_free(out);
    return ok;
}

void fc_schema_free(FcSchema *s) {
    if (!s) return;
    os_mem_free(s->fields);
    MemoryZeroStruct(s);
}

const FcField *fc_schema_find_field(const FcSchema *s, const char *path) {
    if (!s || !s->fields || !path || !path[0]) return NULL;
    u64 h = fnv1a_cstr(FNV1A_64_OFFSET, path);
    for (u32 i = 0; i < s->field_count; i++) {
        if (s->fields[i].path_hash == h && cstr_eq(s->fields[i].path, path)) {
            return &s->fields[i];
        }
    }
    return NULL;
}

/* ============================================================================
 * Inspection, Dump, Diff & Fault Lookup
 * ============================================================================ */

internal void fc_out_escaped_cstr(OutBuf *out, const u8 *p, u32 max_len) {
    out_char(out, '"');
    u32 n = 0;
    for (; n < max_len && p[n] != 0; n++) {
    }
    for (u32 i = 0; i < n; i++) {
        u8 c = p[i];
        if (c == '\\') out_cstr(out, "\\\\");
        else if (c == '"') out_cstr(out, "\\\"");
        else if (c == '\n') out_cstr(out, "\\n");
        else if (c == '\r') out_cstr(out, "\\r");
        else if (c == '\t') out_cstr(out, "\\t");
        else if (c < 0x20u || c == 0x7Fu) out_fmt(out, "\\x%02x", (u32)c);
        else out_char(out, (char)c);
    }
    out_char(out, '"');
}

internal void fc_out_host_elem(OutBuf *out, FcTypeId t, const u8 *p) {
    switch (t) {
        case FC_TYPE_U8:   out_fmt(out, "%u", (u32)p[0]); break;
        case FC_TYPE_BOOL: out_cstr(out, p[0] ? "true" : "false"); break;
        case FC_TYPE_I8:   out_fmt(out, "%d", (i32)(i8)p[0]); break;
        case FC_TYPE_CHAR: out_fmt(out, "%d", (i32)(i8)p[0]); break;
        case FC_TYPE_U16: {
            u16 v = 0;
            MemoryCopy(&v, p, 2);
            out_fmt(out, "%u", (u32)v);
            break;
        }
        case FC_TYPE_I16: {
            i16 v = 0;
            MemoryCopy(&v, p, 2);
            out_fmt(out, "%d", (i32)v);
            break;
        }
        case FC_TYPE_U32: {
            u32 v = 0;
            MemoryCopy(&v, p, 4);
            out_fmt(out, "%u", v);
            break;
        }
        case FC_TYPE_I32:
        case FC_TYPE_B32: {
            i32 v = 0;
            MemoryCopy(&v, p, 4);
            out_fmt(out, "%d", v);
            break;
        }
        case FC_TYPE_U64: {
            u64 v = 0;
            MemoryCopy(&v, p, 8);
            out_fmt(out, "%llu", v);
            break;
        }
        case FC_TYPE_I64: {
            i64 v = 0;
            MemoryCopy(&v, p, 8);
            out_fmt(out, "%lld", v);
            break;
        }
        case FC_TYPE_F32: {
            f32 v = 0.0f;
            MemoryCopy(&v, p, 4);
            char fb[64];
            fc_fmt_f64_exact((f64)v, 1, fb, sizeof(fb));
            out_cstr(out, fb);
            break;
        }
        case FC_TYPE_F64: {
            f64 v = 0.0;
            MemoryCopy(&v, p, 8);
            char fb[64];
            fc_fmt_f64_exact(v, 0, fb, sizeof(fb));
            out_cstr(out, fb);
            break;
        }
        default:
            out_cstr(out, "?");
            break;
    }
}

void fc_schema_dump(const FcSchema *s, const void *state, usize state_bytes,
                    const char *filter_or_null, OutBuf *out) {
    if (!s || !s->fields || !state || !out || state_bytes < (usize)s->struct_size) return;
    const u8 *base = (const u8 *)state;
    b32 has_filter = (filter_or_null && filter_or_null[0] != '\0');

    for (u32 i = 0; i < s->field_count; i++) {
        const FcField *f = &s->fields[i];
        if (has_filter && cstr_find(f->path, filter_or_null) == NULL) continue;
        const u8 *p = base + f->offset;
        if (f->type == FC_TYPE_CHAR && f->count > 1u) {
            out_fmt(out, "%s = ", f->path);
            fc_out_escaped_cstr(out, p, f->count);
            out_char(out, '\n');
        } else if (f->count == 1u) {
            out_fmt(out, "%s = ", f->path);
            fc_out_host_elem(out, f->type, p);
            out_char(out, '\n');
        } else {
            out_fmt(out, "%s[%u] = [", f->path, f->count);
            if (f->count <= 64u) {
                for (u32 j = 0; j < f->count; j++) {
                    if (j > 0u) out_cstr(out, ", ");
                    fc_out_host_elem(out, f->type, p + (usize)j * (usize)f->elem_size);
                }
            } else {
                for (u32 j = 0; j < 16u; j++) {
                    if (j > 0u) out_cstr(out, ", ");
                    fc_out_host_elem(out, f->type, p + (usize)j * (usize)f->elem_size);
                }
                out_fmt(out, ", ... (%u total) ..., ", f->count);
                for (u32 j = f->count - 4u; j < f->count; j++) {
                    if (j > f->count - 4u) out_cstr(out, ", ");
                    fc_out_host_elem(out, f->type, p + (usize)j * (usize)f->elem_size);
                }
            }
            out_cstr(out, "]\n");
        }
    }
}

void fc_schema_diff(const FcSchema *s, const void *prev, const void *cur,
                    usize state_bytes, OutBuf *out) {
    if (!s || !s->fields || !prev || !cur || !out || state_bytes < (usize)s->struct_size) return;
    const u8 *a = (const u8 *)prev;
    const u8 *b = (const u8 *)cur;
    for (u32 i = 0; i < s->field_count; i++) {
        const FcField *f = &s->fields[i];
        const u8 *pa = a + f->offset;
        const u8 *pb = b + f->offset;
        if (MemoryMatch(pa, pb, f->byte_size)) continue;
        if (f->type == FC_TYPE_CHAR && f->count > 1u) {
            out_fmt(out, "%s: ", f->path);
            fc_out_escaped_cstr(out, pa, f->count);
            out_cstr(out, " -> ");
            fc_out_escaped_cstr(out, pb, f->count);
            out_char(out, '\n');
        } else if (f->count == 1u) {
            out_fmt(out, "%s: ", f->path);
            fc_out_host_elem(out, f->type, pa);
            out_cstr(out, " -> ");
            fc_out_host_elem(out, f->type, pb);
            out_char(out, '\n');
        } else {
            for (u32 j = 0; j < f->count; j++) {
                const u8 *ea = pa + (usize)j * (usize)f->elem_size;
                const u8 *eb = pb + (usize)j * (usize)f->elem_size;
                if (MemoryMatch(ea, eb, f->elem_size)) continue;
                out_fmt(out, "%s[%u]: ", f->path, j);
                fc_out_host_elem(out, f->type, ea);
                out_cstr(out, " -> ");
                fc_out_host_elem(out, f->type, eb);
                out_char(out, '\n');
            }
        }
    }
}

b32 fc_schema_describe_offset(const FcSchema *s, usize offset,
                              char *name_out, usize name_cap,
                              usize *field_off_out, usize *field_size_out) {
    if (!s || !s->fields || offset >= (usize)s->struct_size) return 0;
    for (u32 i = 0; i < s->field_count; i++) {
        const FcField *f = &s->fields[i];
        usize lo = (usize)f->offset;
        usize hi = lo + (usize)f->byte_size;
        if (offset >= lo && offset < hi) {
            if (name_out && name_cap > 0) {
                s8_copy_z(s8_from_cstr(f->path), name_out, name_cap);
            }
            if (field_off_out) *field_off_out = lo;
            if (field_size_out) *field_size_out = (usize)f->byte_size;
            return 1;
        }
    }
    return 0;
}

b32 fc_schema_has_non_finite(const FcSchema *s, const void *state, usize state_bytes) {
    if (!s || !s->fields || !state || state_bytes < (usize)s->struct_size) return 0;
    const u8 *base = (const u8 *)state;
    for (u32 i = 0; i < s->field_count; i++) {
        const FcField *f = &s->fields[i];
        if (!fc_type_is_float(f->type)) continue;
        const u8 *p = base + f->offset;
        if (f->type == FC_TYPE_F32) {
            for (u32 j = 0; j < f->count; j++) {
                f32 v = 0.0f;
                MemoryCopy(&v, p + (usize)j * 4u, 4);
                if (!fc_f32_is_finite(v)) return 1;
            }
        } else {
            for (u32 j = 0; j < f->count; j++) {
                f64 v = 0.0;
                MemoryCopy(&v, p + (usize)j * 8u, 8);
                if (!fc_f64_is_finite(v)) return 1;
            }
        }
    }
    return 0;
}

/* ============================================================================
 * Intermediate Migration Document (FcDoc)
 * ============================================================================ */

void fc_doc_free(FcDoc *doc) {
    if (!doc) return;
    if (doc->fields) {
        for (u32 i = 0; i < doc->field_count; i++) {
            os_mem_free(doc->fields[i].data);
        }
        os_mem_free(doc->fields);
    }
    MemoryZeroStruct(doc);
}

internal b32 fc_doc_reserve(FcDoc *doc, u32 need) {
    if (need <= doc->field_cap) return 1;
    u32 cap = doc->field_cap ? doc->field_cap : 16u;
    for (u32 step = 0; step < 16u && cap < need; step++) {
        if (cap >= (u32)FC_SCHEMA_MAX_FIELDS) {
            cap = (u32)FC_SCHEMA_MAX_FIELDS;
            break;
        }
        cap *= 2u;
    }
    if (cap < need) return 0;
    FcDocField *grown = (FcDocField *)os_mem_realloc(doc->fields, (usize)cap * sizeof(FcDocField));
    if (!grown) return 0;
    doc->fields = grown;
    doc->field_cap = cap;
    return 1;
}

internal FcDocField *fc_doc_upsert_raw(FcDoc *doc, const char *path, FcTypeId type,
                                       u32 count, const u8 *le_data_or_null) {
    if (!doc || !path || !path[0] || !fc_type_is_valid(type) || count == 0u) return NULL;
    u32 es = fc_type_size(type);
    if (es == 0u || count > (u32)FC_SCHEMA_MAX_BYTES / es) return NULL;
    u32 bytes = es * count;
    u64 h = fnv1a_cstr(FNV1A_64_OFFSET, path);
    for (u32 i = 0; i < doc->field_count; i++) {
        if (doc->fields[i].path_hash == h && cstr_eq(doc->fields[i].path, path)) {
            u8 *nb = (u8 *)os_mem_calloc(1, bytes);
            if (!nb) return NULL;
            if (le_data_or_null) MemoryCopy(nb, le_data_or_null, bytes);
            os_mem_free(doc->fields[i].data);
            doc->fields[i].type = type;
            doc->fields[i].count = count;
            doc->fields[i].elem_size = es;
            doc->fields[i].byte_size = bytes;
            doc->fields[i].data = nb;
            return &doc->fields[i];
        }
    }
    if (doc->field_count >= (u32)FC_SCHEMA_MAX_FIELDS) return NULL;
    if (!fc_doc_reserve(doc, doc->field_count + 1u)) return NULL;
    u8 *buf = (u8 *)os_mem_calloc(1, bytes);
    if (!buf) return NULL;
    if (le_data_or_null) MemoryCopy(buf, le_data_or_null, bytes);
    FcDocField *df = &doc->fields[doc->field_count++];
    MemoryZeroStruct(df);
    s8_copy_z(s8_from_cstr(path), df->path, sizeof(df->path));
    df->path_hash = h;
    df->type = type;
    df->count = count;
    df->elem_size = es;
    df->byte_size = bytes;
    df->data = buf;
    return df;
}

FcDocField *fc_doc_find(FcDoc *doc, const char *path) {
    if (!doc || !doc->fields || !path || !path[0]) return NULL;
    u64 h = fnv1a_cstr(FNV1A_64_OFFSET, path);
    for (u32 i = 0; i < doc->field_count; i++) {
        if (doc->fields[i].path_hash == h && cstr_eq(doc->fields[i].path, path)) {
            return &doc->fields[i];
        }
    }
    return NULL;
}

internal const FcDocField *fc_doc_find_const(const FcDoc *doc, const char *path) {
    if (!doc || !doc->fields || !path || !path[0]) return NULL;
    u64 h = fnv1a_cstr(FNV1A_64_OFFSET, path);
    for (u32 i = 0; i < doc->field_count; i++) {
        if (doc->fields[i].path_hash == h && cstr_eq(doc->fields[i].path, path)) {
            return &doc->fields[i];
        }
    }
    return NULL;
}

b32 fc_doc_rename(FcDoc *doc, const char *old_path, const char *new_path) {
    if (!doc || !old_path || !new_path || !new_path[0]) return 0;
    if (cstr_len(new_path) >= (isize)FC_SCHEMA_MAX_PATH) return 0;
    FcDocField *f = fc_doc_find(doc, old_path);
    if (!f) return 0;
    s8_copy_z(s8_from_cstr(new_path), f->path, sizeof(f->path));
    f->path_hash = fnv1a_cstr(FNV1A_64_OFFSET, f->path);
    return 1;
}

b32 fc_doc_get_i64(const FcDoc *doc, const char *path, i64 *out_value) {
    const FcDocField *f = fc_doc_find_const(doc, path);
    if (!f || !f->data || f->count == 0u) return 0;
    if (f->type == FC_TYPE_CHAR && f->count > 1u) {
        s8 s = s8_from_parts(f->data, (isize)cstr_nlen((const char *)f->data, f->count));
        return s8_parse_i64(s, out_value);
    }
    FcScalar sc = fc_read_scalar_le(f->type, f->data);
    if (out_value) *out_value = fc_scalar_to_i64(sc, (-9223372036854775807LL - 1LL), 9223372036854775807LL);
    return 1;
}

b32 fc_doc_set_i64(FcDoc *doc, const char *path, FcTypeId type, i64 value) {
    if (!fc_type_is_valid(type)) return 0;
    FcScalar sc;
    MemoryZeroStruct(&sc);
    sc.i_val = value;
    u8 tmp[8];
    MemoryZero(tmp, sizeof(tmp));
    fc_write_scalar_le(type, sc, tmp);
    return fc_doc_upsert_raw(doc, path, type, 1u, tmp) != NULL;
}

b32 fc_doc_get_f64(const FcDoc *doc, const char *path, f64 *out_value) {
    const FcDocField *f = fc_doc_find_const(doc, path);
    if (!f || !f->data || f->count == 0u) return 0;
    if (f->type == FC_TYPE_CHAR && f->count > 1u) {
        s8 s = s8_from_parts(f->data, (isize)cstr_nlen((const char *)f->data, f->count));
        return fc_parse_f64_s8(s, out_value);
    }
    FcScalar sc = fc_read_scalar_le(f->type, f->data);
    if (out_value) *out_value = fc_scalar_to_f64(sc);
    return 1;
}

b32 fc_doc_set_f64(FcDoc *doc, const char *path, FcTypeId type, f64 value) {
    if (!fc_type_is_valid(type)) return 0;
    FcScalar sc;
    MemoryZeroStruct(&sc);
    sc.is_float = 1;
    sc.f_val = value;
    u8 tmp[8];
    MemoryZero(tmp, sizeof(tmp));
    fc_write_scalar_le(type, sc, tmp);
    return fc_doc_upsert_raw(doc, path, type, 1u, tmp) != NULL;
}

b32 fc_doc_get_cstr(const FcDoc *doc, const char *path, char *out, usize cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    const FcDocField *f = fc_doc_find_const(doc, path);
    if (!f || !f->data || f->count == 0u) return 0;
    if (f->type == FC_TYPE_CHAR || f->type == FC_TYPE_U8) {
        usize n = cstr_nlen((const char *)f->data, f->count);
        if (n >= cap) n = cap - 1u;
        if (n > 0u) MemoryCopy(out, f->data, n);
        out[n] = '\0';
        return 1;
    }
    return 0;
}

b32 fc_doc_set_cstr(FcDoc *doc, const char *path, u32 max_count, const char *str) {
    if (!str || max_count == 0u) return 0;
    FcDocField *f = fc_doc_upsert_raw(doc, path, FC_TYPE_CHAR, max_count, NULL);
    if (!f) return 0;
    usize n = (usize)cstr_len(str);
    if (n >= (usize)max_count) n = (usize)max_count - 1u;
    if (n > 0u) MemoryCopy(f->data, str, n);
    f->data[n] = 0;
    return 1;
}

internal b32 fc_doc_run_steps(FcDoc *doc, u32 src_ver, u32 dst_ver,
                              const FcMigrateOpts *opts, char *err, usize err_cap) {
    if (!opts || !opts->steps || opts->step_count == 0u || src_ver >= dst_ver) return 1;
    u32 cur = src_ver;
    for (u32 iter = 0; iter < (u32)FC_SCHEMA_MAX_MIGRATE_STEPS && cur < dst_ver; iter++) {
        i32 best = -1;
        u32 best_to = 0xFFFFFFFFu;
        for (u32 i = 0; i < opts->step_count; i++) {
            const FcMigrateStep *st = &opts->steps[i];
            if (st->fn && st->from_ver == cur && st->to_ver > cur && st->to_ver <= dst_ver) {
                if (st->to_ver < best_to) {
                    best_to = st->to_ver;
                    best = (i32)i;
                }
            }
        }
        if (best < 0) break;
        const FcMigrateStep *chosen = &opts->steps[best];
        if (!chosen->fn(doc, chosen->user_ctx)) {
            fc_set_err(err, err_cap, "schema_migrate_hook_failed");
            return 0;
        }
        cur = chosen->to_ver;
        doc->schema_ver = cur;
    }
    return 1;
}

internal const FcDocField *fc_doc_match_for_field(const FcDoc *doc, const FcField *df,
                                                  const FcMigrateOpts *opts) {
    /* 1. Exact path match */
    const FcDocField *src = fc_doc_find_const(doc, df->path);
    if (src) return src;
    /* 2. @rename_from annotation match */
    if (df->alias_from[0]) {
        src = fc_doc_find_const(doc, df->alias_from);
        if (src) return src;
    }
    /* 3. Explicit alias table match */
    if (opts && opts->aliases && opts->alias_count > 0u) {
        for (u32 i = 0; i < opts->alias_count; i++) {
            const FcFieldAlias *al = &opts->aliases[i];
            if (al->new_path && al->old_path && cstr_eq(al->new_path, df->path)) {
                src = fc_doc_find_const(doc, al->old_path);
                if (src) return src;
            }
        }
    }
    return NULL;
}

internal b32 fc_doc_apply_to_state(const FcDoc *doc, const FcSchema *dst_schema,
                                   void *dst_state, usize dst_bytes,
                                   const FcMigrateOpts *opts, b32 zero_first,
                                   char *err, usize err_cap) {
    if (dst_bytes < (usize)dst_schema->struct_size) {
        fc_set_err(err, err_cap, "schema_dst_too_small");
        return 0;
    }
    if (zero_first) {
        MemoryZero(dst_state, (u64)dst_schema->struct_size);
    }
    u8 *dst_base = (u8 *)dst_state;
    b32 reject_nf = (opts && opts->reject_non_finite_floats);
    for (u32 i = 0; i < dst_schema->field_count; i++) {
        const FcField *df = &dst_schema->fields[i];
        const FcDocField *sf = fc_doc_match_for_field(doc, df, opts);
        if (!sf) continue;
        if (!fc_convert_field_le_to_host(sf->type, sf->count, sf->data,
                                         df->type, df->count, dst_base + df->offset,
                                         reject_nf)) {
            fc_set_err(err, err_cap, "schema_field_convert_failed");
            return 0;
        }
    }
    return 1;
}

/* ============================================================================
 * Portable FCSC v1 Binary Codec & Validation
 * ============================================================================ */

b32 fc_schema_pack(const FcSchema *s, const void *state, usize state_bytes, OutBuf *out) {
    if (!s || !s->fields || s->field_count == 0u || !state || !out || state_bytes < (usize)s->struct_size) {
        return 0;
    }
    OutBuf body;
    out_init(&body, (usize)s->wire_payload_bytes + (usize)s->field_count * 32u + 64u);
    if (body.oom) {
        out_free(&body);
        return 0;
    }

    /* Field table */
    fc_out_le32(&body, s->field_count);
    fc_out_le32(&body, s->wire_payload_bytes);
    for (u32 i = 0; i < s->field_count; i++) {
        const FcField *f = &s->fields[i];
        usize plen = (usize)cstr_len(f->path);
        if (plen == 0 || plen >= (usize)FC_SCHEMA_MAX_PATH) {
            out_free(&body);
            return 0;
        }
        fc_out_le16(&body, (u16)plen);
        u8 tb = (u8)f->type;
        u8 res = 0u;
        out_bytes(&body, &tb, 1);
        out_bytes(&body, &res, 1);
        fc_out_le32(&body, f->count);
        fc_out_le32(&body, f->wire_offset);
        out_bytes(&body, f->path, plen);
    }

    /* Canonical little-endian payload */
    const u8 *src = (const u8 *)state;
    u8 elem_buf[8];
    for (u32 i = 0; i < s->field_count; i++) {
        const FcField *f = &s->fields[i];
        const u8 *fp = src + f->offset;
        if (f->elem_size == 1u) {
            out_bytes(&body, fp, (usize)f->byte_size);
        } else {
            for (u32 j = 0; j < f->count; j++) {
                fc_encode_elem_le(f->type, fp + (usize)j * (usize)f->elem_size, elem_buf);
                out_bytes(&body, elem_buf, (usize)f->elem_size);
            }
        }
    }

    if (body.oom) {
        out_free(&body);
        return 0;
    }

    u8 hdr[FC_WIRE_HEADER_BYTES];
    hdr[0] = (u8)FC_WIRE_MAGIC_0;
    hdr[1] = (u8)FC_WIRE_MAGIC_1;
    hdr[2] = (u8)FC_WIRE_MAGIC_2;
    hdr[3] = (u8)FC_WIRE_MAGIC_3;
    fc_write_le16(hdr + 4, (u16)FC_WIRE_VER);
    fc_write_le16(hdr + 6, (u16)FC_WIRE_HAS_TABLE);
    fc_write_le64(hdr + 8, s->schema_id);
    fc_write_le32(hdr + 16, s->schema_ver);
    fc_write_le64(hdr + 20, s->schema_hash);
    u32 crc = 0xFFFFFFFFu;
    crc = fc_crc32_update(crc, hdr, 28);
    crc = fc_crc32_update(crc, body.data, body.len);
    crc = ~crc;
    fc_write_le32(hdr + 28, crc);

    out_bytes(out, hdr, FC_WIRE_HEADER_BYTES);
    out_bytes(out, body.data, body.len);
    out_free(&body);
    return !out->oom;
}

internal void fc_decode_wire_header(const u8 *blob, FcWireHeader *h) {
    h->magic[0] = blob[0];
    h->magic[1] = blob[1];
    h->magic[2] = blob[2];
    h->magic[3] = blob[3];
    h->wire_ver = fc_read_le16(blob + 4);
    h->flags = fc_read_le16(blob + 6);
    h->schema_id = fc_read_le64(blob + 8);
    h->schema_ver = fc_read_le32(blob + 16);
    h->schema_hash = fc_read_le64(blob + 20);
    h->crc32 = fc_read_le32(blob + 28);
}

internal b32 fc_parse_wire_table(const u8 *blob, usize blob_len,
                                 usize *out_payload_off, u32 *out_payload_bytes,
                                 FcDoc *doc_or_null, char *err, usize err_cap) {
    usize pos = FC_WIRE_HEADER_BYTES;
    if (pos + 8u > blob_len) {
        fc_set_err(err, err_cap, "wire_truncated_table_header");
        return 0;
    }
    u32 field_count = fc_read_le32(blob + pos);
    pos += 4u;
    u32 payload_bytes = fc_read_le32(blob + pos);
    pos += 4u;
    if (field_count == 0u || field_count > (u32)FC_SCHEMA_MAX_FIELDS) {
        fc_set_err(err, err_cap, "wire_invalid_field_count");
        return 0;
    }
    if (payload_bytes > (u32)FC_SCHEMA_MAX_BYTES) {
        fc_set_err(err, err_cap, "wire_payload_too_large");
        return 0;
    }

    /* First pass: locate end of field table and validate every entry */
    usize scan = pos;
    for (u32 i = 0; i < field_count; i++) {
        if (scan + 12u > blob_len) {
            fc_set_err(err, err_cap, "wire_truncated_field_entry");
            return 0;
        }
        u16 plen = fc_read_le16(blob + scan);
        FcTypeId ftype = (FcTypeId)blob[scan + 2];
        u8 res = blob[scan + 3];
        u32 fcount = fc_read_le32(blob + scan + 4);
        u32 woff = fc_read_le32(blob + scan + 8);
        scan += 12u;
        if (res != 0u || plen == 0u || plen >= (u16)FC_SCHEMA_MAX_PATH || !fc_type_is_valid(ftype) || fcount == 0u) {
            fc_set_err(err, err_cap, "wire_corrupt_field_entry");
            return 0;
        }
        if (scan + (usize)plen > blob_len) {
            fc_set_err(err, err_cap, "wire_truncated_field_name");
            return 0;
        }
        for (u16 c = 0; c < plen; c++) {
            u8 ch = blob[scan + c];
            if (ch < 0x20u || ch > 0x7Eu) {
                fc_set_err(err, err_cap, "wire_invalid_field_name");
                return 0;
            }
        }
        u32 es = fc_type_size(ftype);
        if (fcount > (u32)FC_SCHEMA_MAX_BYTES / es) {
            fc_set_err(err, err_cap, "wire_field_size_overflow");
            return 0;
        }
        u32 fbytes = es * fcount;
        if (woff > payload_bytes || fbytes > payload_bytes - woff) {
            fc_set_err(err, err_cap, "wire_field_out_of_payload");
            return 0;
        }
        scan += (usize)plen;
    }

    if (scan + (usize)payload_bytes != blob_len) {
        fc_set_err(err, err_cap, "wire_length_mismatch");
        return 0;
    }

    if (doc_or_null) {
        usize pscan = pos;
        const u8 *payload = blob + scan;
        for (u32 i = 0; i < field_count; i++) {
            u16 plen = fc_read_le16(blob + pscan);
            FcTypeId ftype = (FcTypeId)blob[pscan + 2];
            u32 fcount = fc_read_le32(blob + pscan + 4);
            u32 woff = fc_read_le32(blob + pscan + 8);
            pscan += 12u;
            char fname[FC_SCHEMA_MAX_PATH];
            MemoryCopy(fname, blob + pscan, plen);
            fname[plen] = '\0';
            pscan += (usize)plen;
            if (!fc_doc_upsert_raw(doc_or_null, fname, ftype, fcount, payload + woff)) {
                fc_set_err(err, err_cap, "wire_doc_oom");
                return 0;
            }
        }
    }

    if (out_payload_off) *out_payload_off = scan;
    if (out_payload_bytes) *out_payload_bytes = payload_bytes;
    return 1;
}

b32 fc_schema_validate_blob(const u8 *blob, usize blob_len,
                            FcWireHeader *hdr_out, char *err, usize err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    if (!blob || blob_len < (usize)FC_WIRE_HEADER_BYTES) {
        fc_set_err(err, err_cap, "wire_truncated_header");
        return 0;
    }
    if (blob_len > (usize)FC_SCHEMA_MAX_BYTES + 1024u * 1024u) {
        fc_set_err(err, err_cap, "wire_blob_too_large");
        return 0;
    }
    FcWireHeader hdr;
    fc_decode_wire_header(blob, &hdr);
    if (hdr.magic[0] != (u8)FC_WIRE_MAGIC_0 || hdr.magic[1] != (u8)FC_WIRE_MAGIC_1 ||
        hdr.magic[2] != (u8)FC_WIRE_MAGIC_2 || hdr.magic[3] != (u8)FC_WIRE_MAGIC_3) {
        fc_set_err(err, err_cap, "wire_bad_magic");
        return 0;
    }
    if (hdr.wire_ver != (u16)FC_WIRE_VER) {
        fc_set_err(err, err_cap, "wire_bad_version");
        return 0;
    }
    u32 crc = 0xFFFFFFFFu;
    crc = fc_crc32_update(crc, blob, 28);
    crc = fc_crc32_update(crc, blob + FC_WIRE_HEADER_BYTES, blob_len - (usize)FC_WIRE_HEADER_BYTES);
    crc = ~crc;
    if (crc != hdr.crc32) {
        fc_set_err(err, err_cap, "wire_crc_mismatch");
        return 0;
    }
    if (hdr.flags & (u16)FC_WIRE_HAS_TABLE) {
        if (!fc_parse_wire_table(blob, blob_len, NULL, NULL, NULL, err, err_cap)) {
            return 0;
        }
    }
    if (hdr_out) *hdr_out = hdr;
    return 1;
}

b32 fc_schema_unpack(const FcSchema *dst_schema, const u8 *blob, usize blob_len,
                     void *dst_state, usize dst_bytes,
                     const FcMigrateOpts *opts_or_null,
                     char *err, usize err_cap) {
    FcWireHeader hdr;
    if (!fc_schema_validate_blob(blob, blob_len, &hdr, err, err_cap)) {
        return 0;
    }
    if (!dst_schema || !dst_state) {
        return 1;
    }
    if (!dst_schema->fields || dst_bytes < (usize)dst_schema->struct_size) {
        fc_set_err(err, err_cap, "wire_dst_too_small");
        return 0;
    }

    b32 has_table = (hdr.flags & (u16)FC_WIRE_HAS_TABLE) != 0;
    b32 has_hooks = (opts_or_null && opts_or_null->step_count > 0u && hdr.schema_ver < dst_schema->schema_ver);

    /* Fast path: exact matching schema hash & version and no migration hooks */
    if (hdr.schema_hash == dst_schema->schema_hash && hdr.schema_ver == dst_schema->schema_ver && !has_hooks) {
        usize payload_off = (usize)FC_WIRE_HEADER_BYTES;
        u32 payload_bytes = (u32)(blob_len - payload_off);
        if (has_table) {
            if (!fc_parse_wire_table(blob, blob_len, &payload_off, &payload_bytes, NULL, err, err_cap)) {
                return 0;
            }
        }
        if (payload_bytes != dst_schema->wire_payload_bytes) {
            fc_set_err(err, err_cap, "wire_payload_size_mismatch");
            return 0;
        }
        MemoryZero(dst_state, (u64)dst_schema->struct_size);
        const u8 *payload = blob + payload_off;
        u8 *dst = (u8 *)dst_state;
        b32 reject_nf = (opts_or_null && opts_or_null->reject_non_finite_floats);
        for (u32 i = 0; i < dst_schema->field_count; i++) {
            const FcField *f = &dst_schema->fields[i];
            const u8 *sp = payload + f->wire_offset;
            u8 *dp = dst + f->offset;
            if (f->elem_size == 1u) {
                MemoryCopy(dp, sp, (u64)f->byte_size);
            } else {
                for (u32 j = 0; j < f->count; j++) {
                    fc_decode_elem_le(f->type, sp + (usize)j * (usize)f->elem_size,
                                      dp + (usize)j * (usize)f->elem_size);
                }
                if (reject_nf && fc_type_is_float(f->type)) {
                    for (u32 j = 0; j < f->count; j++) {
                        if (f->type == FC_TYPE_F32) {
                            f32 fv = 0.0f;
                            MemoryCopy(&fv, dp + (usize)j * 4u, 4);
                            if (!fc_f32_is_finite(fv)) {
                                fc_set_err(err, err_cap, "wire_non_finite_float");
                                return 0;
                            }
                        } else {
                            f64 dv = 0.0;
                            MemoryCopy(&dv, dp + (usize)j * 8u, 8);
                            if (!fc_f64_is_finite(dv)) {
                                fc_set_err(err, err_cap, "wire_non_finite_float");
                                return 0;
                            }
                        }
                    }
                }
            }
        }
        return 1;
    }

    if (!has_table) {
        fc_set_err(err, err_cap, "wire_schema_mismatch_without_table");
        return 0;
    }

    FcDoc doc;
    MemoryZeroStruct(&doc);
    doc.schema_id = hdr.schema_id;
    doc.schema_ver = hdr.schema_ver;
    if (!fc_parse_wire_table(blob, blob_len, NULL, NULL, &doc, err, err_cap)) {
        fc_doc_free(&doc);
        return 0;
    }
    b32 ok = fc_doc_run_steps(&doc, hdr.schema_ver, dst_schema->schema_ver, opts_or_null, err, err_cap);
    if (ok) {
        ok = fc_doc_apply_to_state(&doc, dst_schema, dst_state, dst_bytes, opts_or_null, 1, err, err_cap);
    }
    fc_doc_free(&doc);
    return ok;
}

/* ============================================================================
 * Direct In-Memory Hot-Reload Migration
 * ============================================================================ */

b32 fc_schema_migrate_mem(const FcSchema *src_schema, const void *src_state, usize src_bytes,
                          const FcSchema *dst_schema, void *dst_state, usize dst_bytes,
                          const FcMigrateOpts *opts_or_null) {
    if (!src_schema || !src_schema->fields || !src_state || src_bytes < (usize)src_schema->struct_size) return 0;
    if (!dst_schema || !dst_schema->fields || !dst_state || dst_bytes < (usize)dst_schema->struct_size) return 0;

    b32 has_hooks = (opts_or_null && opts_or_null->step_count > 0u && src_schema->schema_ver < dst_schema->schema_ver);
    if (src_schema->schema_hash == dst_schema->schema_hash && src_schema->schema_ver == dst_schema->schema_ver && !has_hooks) {
        if (opts_or_null && opts_or_null->reject_non_finite_floats &&
            fc_schema_has_non_finite(src_schema, src_state, src_bytes)) {
            return 0;
        }
        MemoryCopy(dst_state, src_state, (u64)dst_schema->struct_size);
        return 1;
    }

    const u8 *src_base = (const u8 *)src_state;
    if (has_hooks) {
        FcDoc doc;
        MemoryZeroStruct(&doc);
        doc.schema_id = src_schema->schema_id;
        doc.schema_ver = src_schema->schema_ver;
        for (u32 i = 0; i < src_schema->field_count; i++) {
            const FcField *sf = &src_schema->fields[i];
            u8 *tmp = (u8 *)os_mem_alloc(sf->byte_size);
            if (!tmp) {
                fc_doc_free(&doc);
                return 0;
            }
            const u8 *sp = src_base + sf->offset;
            if (sf->elem_size == 1u) {
                MemoryCopy(tmp, sp, (u64)sf->byte_size);
            } else {
                for (u32 j = 0; j < sf->count; j++) {
                    fc_encode_elem_le(sf->type, sp + (usize)j * (usize)sf->elem_size,
                                      tmp + (usize)j * (usize)sf->elem_size);
                }
            }
            FcDocField *added = fc_doc_upsert_raw(&doc, sf->path, sf->type, sf->count, tmp);
            os_mem_free(tmp);
            if (!added) {
                fc_doc_free(&doc);
                return 0;
            }
        }
        b32 ok = fc_doc_run_steps(&doc, src_schema->schema_ver, dst_schema->schema_ver, opts_or_null, NULL, 0);
        if (ok) {
            ok = fc_doc_apply_to_state(&doc, dst_schema, dst_state, dst_bytes, opts_or_null, 1, NULL, 0);
        }
        fc_doc_free(&doc);
        return ok;
    }

    /* Zero-doc direct field-to-field migration (Tier 1 + Tier 2) */
    MemoryZero(dst_state, (u64)dst_schema->struct_size);
    u8 *dst_base = (u8 *)dst_state;
    b32 reject_nf = (opts_or_null && opts_or_null->reject_non_finite_floats);
    u8 le_buf[8];

    for (u32 i = 0; i < dst_schema->field_count; i++) {
        const FcField *df = &dst_schema->fields[i];
        const FcField *sf = fc_schema_find_field(src_schema, df->path);
        if (!sf && df->alias_from[0]) {
            sf = fc_schema_find_field(src_schema, df->alias_from);
        }
        if (!sf && opts_or_null && opts_or_null->aliases) {
            for (u32 a = 0; a < opts_or_null->alias_count; a++) {
                const FcFieldAlias *al = &opts_or_null->aliases[a];
                if (al->new_path && al->old_path && cstr_eq(al->new_path, df->path)) {
                    sf = fc_schema_find_field(src_schema, al->old_path);
                    if (sf) break;
                }
            }
        }
        if (!sf) continue;

        const u8 *sp = src_base + sf->offset;
        u8 *dp = dst_base + df->offset;
        if (sf->type == df->type) {
            if (df->type == FC_TYPE_CHAR && sf->count > df->count) {
                if (df->count > 1u) MemoryCopy(dp, sp, (u64)(df->count - 1u));
                dp[df->count - 1u] = 0;
            } else {
                u32 n = Min(sf->count, df->count);
                MemoryCopy(dp, sp, (u64)n * (u64)df->elem_size);
                if (reject_nf && fc_type_is_float(df->type)) {
                    for (u32 j = 0; j < n; j++) {
                        if (df->type == FC_TYPE_F32) {
                            f32 fv = 0.0f;
                            MemoryCopy(&fv, dp + (usize)j * 4u, 4);
                            if (!fc_f32_is_finite(fv)) return 0;
                        } else {
                            f64 dv = 0.0;
                            MemoryCopy(&dv, dp + (usize)j * 8u, 8);
                            if (!fc_f64_is_finite(dv)) return 0;
                        }
                    }
                }
            }
        } else if ((sf->type == FC_TYPE_CHAR && df->type == FC_TYPE_U8) ||
                   (sf->type == FC_TYPE_U8 && df->type == FC_TYPE_CHAR)) {
            if (!fc_convert_field_le_to_host(sf->type, sf->count, sp, df->type, df->count, dp, reject_nf)) {
                return 0;
            }
        } else {
            u32 n = Min(sf->count, df->count);
            for (u32 j = 0; j < n; j++) {
                fc_encode_elem_le(sf->type, sp + (usize)j * (usize)sf->elem_size, le_buf);
                if (!fc_convert_field_le_to_host(sf->type, 1u, le_buf, df->type, 1u,
                                                 dp + (usize)j * (usize)df->elem_size, reject_nf)) {
                    return 0;
                }
            }
        }
    }
    return 1;
}

/* ============================================================================
 * Unified INI Text Projection & Rollback-Safe Versioned Backup
 * ============================================================================ */

internal void fc_ini_write_string_val(OutBuf *out, const u8 *p, u32 max_len) {
    u32 n = 0;
    for (; n < max_len && p[n] != 0; n++) {
    }
    b32 need_quote = 0;
    if (n > 0u && (p[0] == ' ' || p[0] == '\t' || p[n - 1u] == ' ' || p[n - 1u] == '\t')) {
        need_quote = 1;
    }
    for (u32 i = 0; i < n; i++) {
        u8 c = p[i];
        if (c == '"' || c == '\\' || c == '\n' || c == '\r' || c == '\t' || c < 0x20u || c == 0x7Fu) {
            need_quote = 1;
            break;
        }
    }
    if (!need_quote) {
        out_bytes(out, p, (usize)n);
        return;
    }
    out_char(out, '"');
    for (u32 i = 0; i < n; i++) {
        u8 c = p[i];
        if (c == '\\') out_cstr(out, "\\\\");
        else if (c == '"') out_cstr(out, "\\\"");
        else if (c == '\n') out_cstr(out, "\\n");
        else if (c == '\r') out_cstr(out, "\\r");
        else if (c == '\t') out_cstr(out, "\\t");
        else if (c < 0x20u || c == 0x7Fu) out_fmt(out, "\\x%02x", (u32)c);
        else out_char(out, (char)c);
    }
    out_char(out, '"');
}

internal u32 fc_ini_unescape(s8 raw, u8 *dst, u32 dst_cap) {
    if (dst_cap == 0u) return 0u;
    s8 s = s8_trim(raw);
    b32 quoted = (s.len >= 2 && s.data[0] == '"' && s.data[s.len - 1] == '"');
    if (quoted) s = s8_slice(s, 1, s.len - 1);
    u32 out_n = 0u;
    for (isize i = 0; i < s.len && out_n < dst_cap - 1u; i++) {
        u8 c = s.data[i];
        if (quoted && c == '\\' && i + 1 < s.len) {
            u8 nx = s.data[++i];
            if (nx == 'n') dst[out_n++] = '\n';
            else if (nx == 'r') dst[out_n++] = '\r';
            else if (nx == 't') dst[out_n++] = '\t';
            else if (nx == '\\') dst[out_n++] = '\\';
            else if (nx == '"') dst[out_n++] = '"';
            else if (nx == 'x' && i + 2 < s.len) {
                u64 hex_v = 0ULL;
                if (s8_parse_hex64(s8_slice(s, i + 1, i + 3), &hex_v)) {
                    dst[out_n++] = (u8)hex_v;
                    i += 2;
                } else {
                    dst[out_n++] = nx;
                }
            } else {
                dst[out_n++] = nx;
            }
        } else {
            dst[out_n++] = c;
        }
    }
    dst[out_n] = 0;
    return out_n;
}

internal b32 fc_ini_parse_elem_le(FcTypeId t, s8 tok, u8 *le_dst, b32 reject_nf) {
    tok = s8_trim(tok);
    if (tok.len == 0) return 0;
    FcScalar sc;
    MemoryZeroStruct(&sc);
    if (t == FC_TYPE_BOOL) {
        if (s8_eq_nocase(tok, s8_lit("true")) || s8_eq(tok, s8_lit("1")) || s8_eq_nocase(tok, s8_lit("yes"))) {
            le_dst[0] = 1u;
            return 1;
        }
        if (s8_eq_nocase(tok, s8_lit("false")) || s8_eq(tok, s8_lit("0")) || s8_eq_nocase(tok, s8_lit("no"))) {
            le_dst[0] = 0u;
            return 1;
        }
        return 0;
    }
    if (fc_type_is_float(t)) {
        f64 dv = 0.0;
        if (!fc_parse_f64_s8(tok, &dv)) return 0;
        if (reject_nf && !fc_f64_is_finite(dv)) return 0;
        sc.is_float = 1;
        sc.f_val = dv;
        fc_write_scalar_le(t, sc, le_dst);
        return 1;
    }
    if (fc_type_is_unsigned(t)) {
        u64 uv = 0ULL;
        if (!fc_parse_u64_s8(tok, &uv)) return 0;
        sc.is_unsigned = 1;
        sc.u_val = uv;
        fc_write_scalar_le(t, sc, le_dst);
        return 1;
    }
    i64 iv = 0;
    if (!s8_parse_i64(tok, &iv)) return 0;
    sc.i_val = iv;
    fc_write_scalar_le(t, sc, le_dst);
    return 1;
}

b32 fc_schema_save_ini(const FcSchema *s, const void *state, usize state_bytes,
                       const char *existing_text_or_null, OutBuf *out) {
    if (!s || !s->fields || !state || !out || state_bytes < (usize)s->struct_size) return 0;
    const u8 *base = (const u8 *)state;

    out_fmt(out, "# fc_schema=%s v%u\n", s->name, s->schema_ver);
    for (u32 i = 0; i < s->field_count; i++) {
        const FcField *f = &s->fields[i];
        const u8 *p = base + f->offset;
        out_fmt(out, "%s = ", f->path);
        if (f->type == FC_TYPE_CHAR && f->count > 1u) {
            fc_ini_write_string_val(out, p, f->count);
        } else if (f->count == 1u) {
            fc_out_host_elem(out, f->type, p);
        } else {
            for (u32 j = 0; j < f->count; j++) {
                if (j > 0u) out_cstr(out, ", ");
                fc_out_host_elem(out, f->type, p + (usize)j * (usize)f->elem_size);
            }
        }
        out_char(out, '\n');
    }

    if (existing_text_or_null && existing_text_or_null[0]) {
        s8 rem = s8_from_cstr(existing_text_or_null);
        for (u32 ln = 0; ln < (u32)FC_MAX_INI_LINES && rem.len > 0; ln++) {
            s8_cut_result cr = s8_cut(rem, '\n');
            rem = cr.tail;
            s8 line = s8_trim(cr.head);
            if (line.len == 0 || line.data[0] == '#' || line.data[0] == ';' || line.data[0] == '[') {
                continue;
            }
            s8_cut_result kv = s8_cut(line, '=');
            if (!kv.ok) continue;
            s8 key = s8_trim(kv.head);
            if (key.len == 0 || key.len >= (isize)FC_SCHEMA_MAX_PATH) continue;
            char kbuf[FC_SCHEMA_MAX_PATH];
            s8_copy_z(key, kbuf, sizeof(kbuf));
            if (!fc_schema_find_field(s, kbuf)) {
                out_bytes(out, line.data, (usize)line.len);
                out_char(out, '\n');
            }
        }
    }
    return !out->oom;
}

internal const FcField *fc_schema_find_by_alias(const FcSchema *s, const char *key,
                                                const FcMigrateOpts *opts) {
    for (u32 i = 0; i < s->field_count; i++) {
        if (s->fields[i].alias_from[0] && cstr_eq(s->fields[i].alias_from, key)) {
            return &s->fields[i];
        }
    }
    if (opts && opts->aliases) {
        for (u32 a = 0; a < opts->alias_count; a++) {
            const FcFieldAlias *al = &opts->aliases[a];
            if (al->old_path && al->new_path && cstr_eq(al->old_path, key)) {
                return fc_schema_find_field(s, al->new_path);
            }
        }
    }
    return NULL;
}

internal b32 fc_ini_parse_value_into_doc(FcDoc *doc, const char *key, s8 val_s,
                                         const FcField *hint_field, b32 reject_nf) {
    if (!hint_field) {
        u32 cap = (u32)val_s.len + 1u;
        if (cap > 4096u) cap = 4096u;
        u8 *buf = (u8 *)os_mem_calloc(1, cap);
        if (!buf) return 0;
        fc_ini_unescape(val_s, buf, cap);
        FcDocField *added = fc_doc_upsert_raw(doc, key, FC_TYPE_CHAR, cap, buf);
        os_mem_free(buf);
        return added != NULL;
    }

    if (hint_field->type == FC_TYPE_CHAR && hint_field->count > 1u) {
        u8 *buf = (u8 *)os_mem_calloc(1, hint_field->count);
        if (!buf) return 0;
        fc_ini_unescape(val_s, buf, hint_field->count);
        FcDocField *added = fc_doc_upsert_raw(doc, key, FC_TYPE_CHAR, hint_field->count, buf);
        os_mem_free(buf);
        return added != NULL;
    }

    if (hint_field->count == 1u) {
        u8 tmp[8];
        MemoryZero(tmp, sizeof(tmp));
        if (!fc_ini_parse_elem_le(hint_field->type, val_s, tmp, reject_nf)) return 0;
        return fc_doc_upsert_raw(doc, key, hint_field->type, 1u, tmp) != NULL;
    }

    u8 *arr = (u8 *)os_mem_calloc(1, hint_field->byte_size);
    if (!arr) return 0;
    s8 rem = val_s;
    u32 idx = 0u;
    for (; idx < hint_field->count && rem.len > 0; idx++) {
        s8_cut_result cr = s8_cut(rem, ',');
        s8 item = s8_trim(cr.head);
        rem = cr.tail;
        if (item.len == 0) {
            if (!cr.ok) break;
            continue;
        }
        if (!fc_ini_parse_elem_le(hint_field->type, item,
                                  arr + (usize)idx * (usize)hint_field->elem_size, reject_nf)) {
            os_mem_free(arr);
            return 0;
        }
        if (!cr.ok) {
            idx++;
            break;
        }
    }
    FcDocField *added = fc_doc_upsert_raw(doc, key, hint_field->type,
                                          idx > 0u ? idx : 1u, arr);
    os_mem_free(arr);
    return added != NULL;
}

b32 fc_schema_load_ini(const FcSchema *s, const char *text, usize text_len,
                       void *dst_state, usize dst_bytes,
                       u32 *out_loaded_ver, const FcMigrateOpts *opts_or_null) {
    if (!s || !s->fields || !text || !dst_state || dst_bytes < (usize)s->struct_size) return 0;
    u32 loaded_ver = 1u;
    b32 reject_nf = (opts_or_null && opts_or_null->reject_non_finite_floats);
    FcDoc doc;
    MemoryZeroStruct(&doc);
    doc.schema_id = s->schema_id;

    s8 rem = s8_from_parts(text, (isize)text_len);
    for (u32 ln = 0; ln < (u32)FC_MAX_INI_LINES && rem.len > 0; ln++) {
        s8_cut_result cr = s8_cut(rem, '\n');
        rem = cr.tail;
        s8 line = s8_trim(cr.head);
        if (line.len == 0) continue;
        if (line.data[0] == '#') {
            isize vpos = s8_find(line, s8_lit("fc_schema="));
            if (vpos >= 0) {
                s8 after = s8_slice(line, vpos + 10, line.len);
                s8_cut_result sp = s8_cut(after, ' ');
                if (sp.ok) {
                    s8 ver_s = s8_trim(sp.tail);
                    if (ver_s.len > 1 && ver_s.data[0] == 'v') {
                        i64 v = 0;
                        if (s8_parse_i64(s8_slice(ver_s, 1, ver_s.len), &v) && v >= 1 && v <= 0x7FFFFFFFLL) {
                            loaded_ver = (u32)v;
                        }
                    }
                }
            }
            continue;
        }
        if (line.data[0] == ';' || line.data[0] == '[') continue;
        s8_cut_result kv = s8_cut(line, '=');
        if (!kv.ok) continue;
        s8 key = s8_trim(kv.head);
        s8 val = s8_trim(kv.tail);
        if (key.len == 0 || key.len >= (isize)FC_SCHEMA_MAX_PATH) continue;
        char kbuf[FC_SCHEMA_MAX_PATH];
        s8_copy_z(key, kbuf, sizeof(kbuf));

        const FcField *hint = fc_schema_find_field(s, kbuf);
        if (!hint) hint = fc_schema_find_by_alias(s, kbuf, opts_or_null);
        if (!hint && !(opts_or_null && opts_or_null->step_count > 0u && loaded_ver < s->schema_ver)) {
            continue; /* Skip unknown future keys cleanly on downgrade */
        }
        if (!fc_ini_parse_value_into_doc(&doc, kbuf, val, hint, reject_nf)) {
            fc_doc_free(&doc);
            return 0;
        }
    }

    doc.schema_ver = loaded_ver;
    b32 ok = fc_doc_run_steps(&doc, loaded_ver, s->schema_ver, opts_or_null, NULL, 0);
    if (ok) {
        /* zero_first=0 so fields missing from INI preserve caller defaults */
        ok = fc_doc_apply_to_state(&doc, s, dst_state, dst_bytes, opts_or_null, 0, NULL, 0);
    }
    fc_doc_free(&doc);
    if (ok && out_loaded_ver) *out_loaded_ver = loaded_ver;
    return ok;
}

b32 fc_schema_backup_versioned(const char *file_path, u32 old_ver) {
    if (!file_path || !file_path[0]) return 0;
    char bak_path[OS_PATH_MAX];
    usize need = cstr_fmt(bak_path, sizeof(bak_path), "%s.v%u.bak", file_path, old_ver);
    if (need == 0 || need >= sizeof(bak_path)) return 0;
    if (os_file_exists(bak_path)) return 1;
    usize len = 0;
    u8 *data = os_file_read_alloc(file_path, FC_SCHEMA_MAX_BYTES, &len);
    if (!data) return 0;
    b32 ok = os_file_write_atomic(bak_path, data, len);
    os_mem_free(data);
    return ok;
}
