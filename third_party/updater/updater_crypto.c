/*
 * third_party/updater/updater_crypto.c
 *
 * Thin wrapper around:
 *   - Monocypher 4.0.3 (monocypher.c + monocypher-ed25519.c)
 *   - Pure-C FIPS 180-4 SHA-256
 *   - Zstandard single-file decompressor (zstddeclib.c)
 */

#include "updater_crypto.h"

#define ZSTD_STATIC_LINKING_ONLY 1
#include "monocypher.h"
#include "monocypher-ed25519.h"
#include "zstd.h"

/* --- FIPS 180-4 SHA-256 --- */
static const u32 fc_sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static inline u32 fc_rotr32(u32 x, u32 n) { return (x >> n) | (x << (32u - n)); }

static void fc_sha256_block(FcSha256 *ctx, const u8 blk[64]) {
    u32 w[64];
    for (u32 i = 0; i < 16; ++i) {
        w[i] = ((u32)blk[i * 4 + 0] << 24) |
               ((u32)blk[i * 4 + 1] << 16) |
               ((u32)blk[i * 4 + 2] << 8)  |
               ((u32)blk[i * 4 + 3]);
    }
    for (u32 i = 16; i < 64; ++i) {
        u32 s0 = fc_rotr32(w[i - 15], 7) ^ fc_rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        u32 s1 = fc_rotr32(w[i - 2], 17) ^ fc_rotr32(w[i - 2], 19)  ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    u32 a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    u32 e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (u32 i = 0; i < 64; ++i) {
        u32 S1 = fc_rotr32(e, 6) ^ fc_rotr32(e, 11) ^ fc_rotr32(e, 25);
        u32 ch = (e & f) ^ ((~e) & g);
        u32 t1 = h + S1 + ch + fc_sha256_k[i] + w[i];
        u32 S0 = fc_rotr32(a, 2) ^ fc_rotr32(a, 13) ^ fc_rotr32(a, 22);
        u32 maj = (a & b) ^ (a & c) ^ (b & c);
        u32 t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

void fc_sha256_init(FcSha256 *ctx) {
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
    ctx->bit_len = 0;
    ctx->buf_len = 0;
}

void fc_sha256_update(FcSha256 *ctx, const u8 *data, usize len) {
    if (!ctx || !data || len == 0) return;
    ctx->bit_len += (u64)len * 8u;
    usize off = 0;
    if (ctx->buf_len > 0) {
        u32 need = 64u - ctx->buf_len;
        if (len < need) {
            MemoryCopy(ctx->buf + ctx->buf_len, data, len);
            ctx->buf_len += (u32)len;
            return;
        }
        MemoryCopy(ctx->buf + ctx->buf_len, data, need);
        fc_sha256_block(ctx, ctx->buf);
        ctx->buf_len = 0;
        off += need;
    }
    while (off + 64u <= len) {
        fc_sha256_block(ctx, data + off);
        off += 64u;
    }
    if (off < len) {
        ctx->buf_len = (u32)(len - off);
        MemoryCopy(ctx->buf, data + off, ctx->buf_len);
    }
}

void fc_sha256_final(FcSha256 *ctx, u8 out[32]) {
    u32 i = ctx->buf_len;
    ctx->buf[i++] = 0x80u;
    if (i > 56u) {
        while (i < 64u) ctx->buf[i++] = 0;
        fc_sha256_block(ctx, ctx->buf);
        i = 0;
    }
    while (i < 56u) ctx->buf[i++] = 0;
    u64 bl = ctx->bit_len;
    for (u32 j = 0; j < 8u; ++j) {
        ctx->buf[63u - j] = (u8)(bl & 0xffu);
        bl >>= 8;
    }
    fc_sha256_block(ctx, ctx->buf);
    for (u32 j = 0; j < 8u; ++j) {
        out[j * 4 + 0] = (u8)(ctx->state[j] >> 24);
        out[j * 4 + 1] = (u8)(ctx->state[j] >> 16);
        out[j * 4 + 2] = (u8)(ctx->state[j] >> 8);
        out[j * 4 + 3] = (u8)(ctx->state[j]);
    }
}

void fc_sha256_bytes(const u8 *data, usize len, u8 out[32]) {
    FcSha256 ctx;
    fc_sha256_init(&ctx);
    fc_sha256_update(&ctx, data, len);
    fc_sha256_final(&ctx, out);
}

void fc_hex_encode(const u8 *src, usize len, char *dst_hex) {
    static const char lut[16] = "0123456789abcdef";
    for (usize i = 0; i < len; ++i) {
        dst_hex[i * 2 + 0] = lut[(src[i] >> 4) & 0xfu];
        dst_hex[i * 2 + 1] = lut[src[i] & 0xfu];
    }
    dst_hex[len * 2] = '\0';
}

static i32 fc_hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

b32 fc_hex_decode(const char *hex, usize hex_len, u8 *dst, usize dst_len) {
    if (!hex || !dst || hex_len != dst_len * 2u) return 0;
    for (usize i = 0; i < dst_len; ++i) {
        i32 hi = fc_hex_nibble(hex[i * 2 + 0]);
        i32 lo = fc_hex_nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return 0;
        dst[i] = (u8)((hi << 4) | lo);
    }
    return 1;
}

/* --- Ed25519 (Monocypher 4.0.3) --- */
void fc_ed25519_keypair(u8 secret_key[64], u8 public_key[32], const u8 seed[32]) {
    u8 seed_copy[32];
    MemoryCopy(seed_copy, seed, 32);
    crypto_ed25519_key_pair(secret_key, public_key, seed_copy);
    crypto_wipe(seed_copy, sizeof(seed_copy));
}

void fc_ed25519_sign(u8 signature[64], const u8 secret_key[64], const u8 *msg, usize msg_len) {
    crypto_ed25519_sign(signature, secret_key, msg, msg_len);
}

b32 fc_ed25519_verify(const u8 signature[64], const u8 public_key[32],
                      const u8 *msg, usize msg_len) {
    return crypto_ed25519_check(signature, public_key, msg, msg_len) == 0 ? 1 : 0;
}

/* --- Zstd single-shot decompression (supports both full .zst and --patch-from) --- */
b32 fc_zstd_decompress(const u8 *src, usize src_len,
                       const u8 *prefix_dict, usize prefix_len,
                       u8 *dst, usize dst_cap, usize *out_len) {
    if (out_len) *out_len = 0;
    if (!src || src_len == 0 || !dst || dst_cap == 0) return 0;

    ZSTD_DCtx *dctx = ZSTD_createDCtx();
    if (!dctx) return 0;

    /* Allow up to 128 MB window on 64-bit targets (32 MB on 32-bit) for --patch-from deltas. */
    i32 max_wlog = (sizeof(usize) <= 4) ? 25 : 27;
    usize r = ZSTD_DCtx_setParameter(dctx, ZSTD_d_windowLogMax, max_wlog);
    if (ZSTD_isError(r)) {
        ZSTD_freeDCtx(dctx);
        return 0;
    }

    if (prefix_dict && prefix_len > 0) {
        r = ZSTD_DCtx_refPrefix(dctx, prefix_dict, prefix_len);
        if (ZSTD_isError(r)) {
            ZSTD_freeDCtx(dctx);
            return 0;
        }
    }

    usize res = ZSTD_decompressDCtx(dctx, dst, dst_cap, src, src_len);
    ZSTD_freeDCtx(dctx);
    if (ZSTD_isError(res) || res > dst_cap) return 0;
    if (out_len) *out_len = (usize)res;
    return 1;
}
