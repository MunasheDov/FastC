#ifndef FASTC_UPDATER_CRYPTO_H
#define FASTC_UPDATER_CRYPTO_H

#include "base.h"

typedef struct {
    u32 state[8];
    u64 bit_len;
    u8  buf[64];
    u32 buf_len;
} FcSha256;

void  fc_sha256_init(FcSha256 *ctx);
void  fc_sha256_update(FcSha256 *ctx, const u8 *data, usize len);
void  fc_sha256_final(FcSha256 *ctx, u8 out[32]);
void  fc_sha256_bytes(const u8 *data, usize len, u8 out[32]);

void  fc_hex_encode(const u8 *src, usize len, char *dst_hex); /* writes 2*len + 1 bytes */
b32   fc_hex_decode(const char *hex, usize hex_len, u8 *dst, usize dst_len);

/* Ed25519 (Monocypher 4.0.3+) */
void  fc_ed25519_keypair(u8 secret_key[64], u8 public_key[32], const u8 seed[32]);
void  fc_ed25519_sign(u8 signature[64], const u8 secret_key[64], const u8 *msg, usize msg_len);
b32   fc_ed25519_verify(const u8 signature[64], const u8 public_key[32],
                        const u8 *msg, usize msg_len);

/*
 * Zstd single-shot decompression (handles both full .zst when prefix_dict == NULL
 * and `zstd --patch-from` binary deltas when prefix_dict != NULL).
 * Enforces exact max output cap (`dst_cap`) so malicious frames cannot OOM.
 */
b32   fc_zstd_decompress(const u8 *src, usize src_len,
                         const u8 *prefix_dict, usize prefix_len,
                         u8 *dst, usize dst_cap, usize *out_len);

#endif /* FASTC_UPDATER_CRYPTO_H */
