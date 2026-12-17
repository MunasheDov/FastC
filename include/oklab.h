#ifndef FASTC_OKLAB_H
#define FASTC_OKLAB_H

/* Pure, self-contained Björn Ottosson Oklab / Oklch color math.
 * Zero libm dependency (safe in split-mode TCC Guests and freestanding WASM). */

#include "base.h"
#include "draw_stream.h"

typedef struct {
    F32 L, a, b;
} Oklab;

static inline U32 oklab__f2u(F32 x) {
    union { F32 f; U32 u; } v;
    v.f = x;
    return v.u;
}

static inline F32 oklab__u2f(U32 u) {
    union { F32 f; U32 u; } v;
    v.u = u;
    return v.f;
}

static inline F32 oklab__cbrtf(F32 x) {
    if (x == 0.0f) return 0.0f;
    F32 sign = x < 0.0f ? -1.0f : 1.0f;
    F32 ax = x < 0.0f ? -x : x;
    U32 u = oklab__f2u(ax);
    F32 y = oklab__u2f(u / 3u + 0x2a514067u);
    /* 3 Newton-Raphson iterations -> < 1e-7 relative error. */
    y = (2.0f * y + ax / (y * y)) * (1.0f / 3.0f);
    y = (2.0f * y + ax / (y * y)) * (1.0f / 3.0f);
    y = (2.0f * y + ax / (y * y)) * (1.0f / 3.0f);
    return sign * y;
}

/* Accurate log2f on x > 0 using IEEE-754 mantissa decomposition + minimax poly. */
static inline F32 oklab__log2f(F32 x) {
    if (x <= 0.0f) return -126.0f;
    U32 u = oklab__f2u(x);
    S32 e = (S32)((u >> 23) & 0xffu) - 127;
    F32 m = oklab__u2f((u & 0x007fffffu) | 0x3f800000u); /* [1, 2) */
    if (m > 1.41421356f) { m *= 0.5f; e++; }             /* [0.707, 1.414] */
    F32 f = (m - 1.0f) / (m + 1.0f);
    F32 f2 = f * f;
    /* ln(m) = 2 * f * (1 + f^2/3 + f^4/5 + f^6/7) */
    F32 ln_m = 2.0f * f * (1.0f + f2 * (0.33333334f + f2 * (0.20000000f + f2 * 0.14285715f)));
    return (F32)e + ln_m * 1.44269504f;
}

/* Accurate exp2f via integer/fractional split + degree-5 minimax poly on [0, 1). */
static inline F32 oklab__exp2f(F32 x) {
    if (x < -126.0f) return 0.0f;
    if (x >  127.0f) x = 127.0f;
    S32 i = (S32)x;
    if ((F32)i > x) i--;
    F32 f = x - (F32)i; /* [0, 1) */
    F32 p = 1.0f + f * (0.69314718f + f * (0.24022651f + f * (0.05550411f +
            f * (0.00961813f + f * 0.00133336f))));
    U32 scale = (U32)(i + 127) << 23;
    return p * oklab__u2f(scale);
}

static inline F32 oklab__powf(F32 base, F32 exp) {
    if (base <= 0.0f) return 0.0f;
    return oklab__exp2f(exp * oklab__log2f(base));
}

static inline void oklab__sincos(F32 rad, F32 *out_sin, F32 *out_cos) {
    const F32 PI = 3.14159265358979323846f;
    const F32 TWO_PI = 6.28318530717958647692f;
    const F32 HALF_PI = 1.57079632679489661923f;
    /* Range reduce to [-PI, PI]. */
    S32 turns = (S32)(rad / TWO_PI);
    rad -= (F32)turns * TWO_PI;
    while (rad >  PI) rad -= TWO_PI;
    while (rad < -PI) rad += TWO_PI;
    /* Reduce cosine/sine to [-PI/2, PI/2] for high accuracy. */
    F32 s_rad = rad;
    if (s_rad >  HALF_PI) s_rad =  PI - s_rad;
    if (s_rad < -HALF_PI) s_rad = -PI - s_rad;
    F32 s2 = s_rad * s_rad;
    *out_sin = s_rad * (1.0f + s2 * (-0.16666667f + s2 * (0.00833333f + s2 * -0.00019841f)));

    F32 c_rad = rad + HALF_PI;
    if (c_rad >  PI) c_rad -= TWO_PI;
    if (c_rad >  HALF_PI) c_rad =  PI - c_rad;
    if (c_rad < -HALF_PI) c_rad = -PI - c_rad;
    F32 c2 = c_rad * c_rad;
    *out_cos = c_rad * (1.0f + c2 * (-0.16666667f + c2 * (0.00833333f + c2 * -0.00019841f)));
}

static inline F32 oklab__srgb_to_lin(F32 c) {
    if (c <= 0.04045f) return c * (1.0f / 12.92f);
    return oklab__powf((c + 0.055f) * (1.0f / 1.055f), 2.4f);
}

static inline F32 oklab__lin_to_srgb(F32 c) {
    if (c <= 0.0f) return 0.0f;
    if (c >= 1.0f) return 1.0f;
    if (c <= 0.0031308f) return 12.92f * c;
    return 1.055f * oklab__powf(c, 1.0f / 2.4f) - 0.055f;
}

static inline U8 oklab__to_u8(F32 v) {
    F32 s = oklab__lin_to_srgb(v) * 255.0f + 0.5f;
    if (s < 0.0f) return 0;
    if (s > 255.0f) return 255;
    return (U8)s;
}

static inline Oklab oklab_from_srgb(mu_Color c) {
    F32 lr = oklab__srgb_to_lin((F32)c.r * (1.0f / 255.0f));
    F32 lg = oklab__srgb_to_lin((F32)c.g * (1.0f / 255.0f));
    F32 lb = oklab__srgb_to_lin((F32)c.b * (1.0f / 255.0f));
    F32 l = oklab__cbrtf(0.4122214708f * lr + 0.5363325363f * lg + 0.0514459929f * lb);
    F32 m = oklab__cbrtf(0.2119034982f * lr + 0.6806995451f * lg + 0.1073969566f * lb);
    F32 s = oklab__cbrtf(0.0883024619f * lr + 0.2817188376f * lg + 0.6299787005f * lb);
    return (Oklab){
        .L = 0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s,
        .a = 1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s,
        .b = 0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s,
    };
}

static inline mu_Color oklab_to_srgb(Oklab lab, U8 alpha) {
    F32 l_ = lab.L + 0.3963377774f * lab.a + 0.2158037573f * lab.b;
    F32 m_ = lab.L - 0.1055613458f * lab.a - 0.0638541728f * lab.b;
    F32 s_ = lab.L - 0.0894841775f * lab.a - 1.2914855480f * lab.b;
    F32 l = l_ * l_ * l_;
    F32 m = m_ * m_ * m_;
    F32 s = s_ * s_ * s_;
    F32 lr = +4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s;
    F32 lg = -1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s;
    F32 lb = -0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s;
    return (mu_Color){ oklab__to_u8(lr), oklab__to_u8(lg), oklab__to_u8(lb), alpha };
}

static inline mu_Color oklab_lerp(mu_Color c0, mu_Color c1, F32 t) {
    if (t <= 0.0f) return c0;
    if (t >= 1.0f) return c1;
    Oklab a = oklab_from_srgb(c0);
    Oklab b = oklab_from_srgb(c1);
    Oklab m = {
        .L = a.L + (b.L - a.L) * t,
        .a = a.a + (b.a - a.a) * t,
        .b = a.b + (b.b - a.b) * t,
    };
    U8 alpha = (U8)((F32)c0.a + ((F32)c1.a - (F32)c0.a) * t + 0.5f);
    return oklab_to_srgb(m, alpha);
}

static inline mu_Color oklab_adjust(mu_Color c, F32 delta_L, F32 chroma_scale) {
    Oklab lab = oklab_from_srgb(c);
    lab.L = Clamp(0.0f, lab.L + delta_L, 1.0f);
    lab.a *= chroma_scale;
    lab.b *= chroma_scale;
    return oklab_to_srgb(lab, c.a);
}

static inline Oklab oklab_from_lch(F32 L, F32 C, F32 hue_rad) {
    F32 sh = 0.0f, ch = 1.0f;
    oklab__sincos(hue_rad, &sh, &ch);
    return (Oklab){ .L = L, .a = C * ch, .b = C * sh };
}

static inline mu_Color oklch_to_srgb(F32 L, F32 C, F32 hue_rad, U8 alpha) {
    return oklab_to_srgb(oklab_from_lch(L, C, hue_rad), alpha);
}

#endif /* FASTC_OKLAB_H */
