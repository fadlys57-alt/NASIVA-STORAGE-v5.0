#include "mbedtls/aes.h"
#include "mbedtls/sha1.h"
#include "mbedtls/md.h"
#include <string.h>

/* =========================================================================
 * FIPS-197 AES-128 (ECB + CBC, Endian-Safe)
 * ========================================================================= */
static const uint8_t SBOX[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static const uint8_t RSBOX[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};

static const uint8_t RCON[11] = { 0x00,0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36 };

static inline uint8_t xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }
static inline uint8_t gmul(uint8_t a, uint8_t b) {
    uint8_t p = 0;
    for (int i = 0; i < 8; i++) {
        if (b & 1) p ^= a;
        a = xtime(a);
        b >>= 1;
    }
    return p;
}

void mbedtls_aes_init(mbedtls_aes_context *ctx) { memset(ctx, 0, sizeof(*ctx)); }
void mbedtls_aes_free(mbedtls_aes_context *ctx) { memset(ctx, 0, sizeof(*ctx)); }

static void aes_expand_key(mbedtls_aes_context *ctx, const unsigned char *key, unsigned int keybits) {
    int nk = (int)(keybits / 32);
    ctx->nr = nk + 6;
    uint8_t *rk = (uint8_t *)ctx->rk;
    memcpy(rk, key, (size_t)(nk * 4));
    int total = (ctx->nr + 1) * 16;
    int i = nk;
    while (i * 4 < total) {
        uint8_t t[4];
        memcpy(t, rk + (i - 1) * 4, 4);
        if (i % nk == 0) {
            uint8_t tmp = t[0];
            t[0] = SBOX[t[1]] ^ RCON[i / nk];
            t[1] = SBOX[t[2]];
            t[2] = SBOX[t[3]];
            t[3] = SBOX[tmp];
        } else if (nk > 6 && (i % nk) == 4) {
            for (int k = 0; k < 4; k++) t[k] = SBOX[t[k]];
        }
        for (int k = 0; k < 4; k++) rk[i * 4 + k] = rk[(i - nk) * 4 + k] ^ t[k];
        i++;
    }
}

int mbedtls_aes_setkey_enc(mbedtls_aes_context *ctx, const unsigned char *key, unsigned int keybits) {
    aes_expand_key(ctx, key, keybits);
    return 0;
}

int mbedtls_aes_setkey_dec(mbedtls_aes_context *ctx, const unsigned char *key, unsigned int keybits) {
    aes_expand_key(ctx, key, keybits);
    return 0;
}

static void add_round_key(uint8_t s[16], const uint8_t *rk) {
    for (int i = 0; i < 16; i++) s[i] ^= rk[i];
}

int mbedtls_aes_crypt_ecb(mbedtls_aes_context *ctx, int mode, const unsigned char input[16], unsigned char output[16]) {
    uint8_t s[16], t[16];
    const uint8_t *rk = (const uint8_t *)ctx->rk;
    memcpy(s, input, 16);

    if (mode == MBEDTLS_AES_ENCRYPT) {
        add_round_key(s, rk);
        for (int r = 1; r <= ctx->nr; r++) {
            for (int i = 0; i < 16; i++) s[i] = SBOX[s[i]];
            /* ShiftRows */
            t[0]=s[0];  t[1]=s[5];  t[2]=s[10]; t[3]=s[15];
            t[4]=s[4];  t[5]=s[9];  t[6]=s[14]; t[7]=s[3];
            t[8]=s[8];  t[9]=s[13]; t[10]=s[2]; t[11]=s[7];
            t[12]=s[12];t[13]=s[1]; t[14]=s[6]; t[15]=s[11];
            if (r < ctx->nr) {
                for (int c = 0; c < 4; c++) {
                    int idx = c * 4;
                    uint8_t a0=t[idx], a1=t[idx+1], a2=t[idx+2], a3=t[idx+3];
                    s[idx]   = gmul(a0,2)^gmul(a1,3)^a2^a3;
                    s[idx+1] = a0^gmul(a1,2)^gmul(a2,3)^a3;
                    s[idx+2] = a0^a1^gmul(a2,2)^gmul(a3,3);
                    s[idx+3] = gmul(a0,3)^a1^a2^gmul(a3,2);
                }
            } else {
                memcpy(s, t, 16);
            }
            add_round_key(s, rk + r * 16);
        }
    } else {
        add_round_key(s, rk + ctx->nr * 16);
        for (int r = ctx->nr - 1; r >= 0; r--) {
            /* InvShiftRows */
            t[0]=s[0];  t[1]=s[13]; t[2]=s[10]; t[3]=s[7];
            t[4]=s[4];  t[5]=s[1];  t[6]=s[14]; t[7]=s[11];
            t[8]=s[8];  t[9]=s[5];  t[10]=s[2]; t[11]=s[15];
            t[12]=s[12];t[13]=s[9]; t[14]=s[6]; t[15]=s[3];
            for (int i = 0; i < 16; i++) s[i] = RSBOX[t[i]];
            add_round_key(s, rk + r * 16);
            if (r > 0) {
                memcpy(t, s, 16);
                for (int c = 0; c < 4; c++) {
                    int idx = c * 4;
                    uint8_t a0=t[idx], a1=t[idx+1], a2=t[idx+2], a3=t[idx+3];
                    s[idx]   = gmul(a0,14)^gmul(a1,11)^gmul(a2,13)^gmul(a3,9);
                    s[idx+1] = gmul(a0,9)^gmul(a1,14)^gmul(a2,11)^gmul(a3,13);
                    s[idx+2] = gmul(a0,13)^gmul(a1,9)^gmul(a2,14)^gmul(a3,11);
                    s[idx+3] = gmul(a0,11)^gmul(a1,13)^gmul(a2,9)^gmul(a3,14);
                }
            }
        }
    }
    memcpy(output, s, 16);
    return 0;
}

int mbedtls_aes_crypt_cbc(mbedtls_aes_context *ctx, int mode, size_t length, unsigned char iv[16],
                          const unsigned char *input, unsigned char *output) {
    uint8_t tmp[16];
    while (length >= 16) {
        if (mode == MBEDTLS_AES_ENCRYPT) {
            for (int i = 0; i < 16; i++) tmp[i] = input[i] ^ iv[i];
            mbedtls_aes_crypt_ecb(ctx, MBEDTLS_AES_ENCRYPT, tmp, output);
            memcpy(iv, output, 16);
        } else {
            memcpy(tmp, input, 16);
            mbedtls_aes_crypt_ecb(ctx, MBEDTLS_AES_DECRYPT, input, output);
            for (int i = 0; i < 16; i++) output[i] ^= iv[i];
            memcpy(iv, tmp, 16);
        }
        input  += 16;
        output += 16;
        length -= 16;
    }
    return 0;
}

/* =========================================================================
 * RFC-3174 SHA-1 & RFC-2104 HMAC-SHA1 (Endian-Safe)
 * ========================================================================= */
static inline uint32_t rol32(uint32_t v, int b) { return (v << b) | (v >> (32 - b)); }

static void sha1_transform(uint32_t state[5], const uint8_t block[64]) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i*4] << 24) | ((uint32_t)block[i*4+1] << 16) |
               ((uint32_t)block[i*4+2] << 8) | (uint32_t)block[i*4+3];
    }
    for (int i = 16; i < 80; i++) w[i] = rol32(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);

    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20)      { f = (b & c) | ((~b) & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d;            k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else             { f = b ^ c ^ d;            k = 0xCA62C1D6; }
        uint32_t temp = rol32(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol32(b, 30); b = a; a = temp;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d; state[4] += e;
}

void mbedtls_sha1_init(mbedtls_sha1_context *ctx) { memset(ctx, 0, sizeof(*ctx)); }
void mbedtls_sha1_free(mbedtls_sha1_context *ctx) { memset(ctx, 0, sizeof(*ctx)); }

int mbedtls_sha1_starts_ret(mbedtls_sha1_context *ctx) {
    ctx->state[0] = 0x67452301;
    ctx->state[1] = 0xEFCDAB89;
    ctx->state[2] = 0x98BADCFE;
    ctx->state[3] = 0x10325476;
    ctx->state[4] = 0xC3D2E1F0;
    ctx->count = 0;
    return 0;
}

int mbedtls_sha1_update_ret(mbedtls_sha1_context *ctx, const unsigned char *input, size_t ilen) {
    if (!ilen) return 0;
    size_t left = (size_t)(ctx->count & 63);
    size_t fill = 64 - left;
    ctx->count += ilen;

    if (left && ilen >= fill) {
        memcpy(ctx->buffer + left, input, fill);
        sha1_transform(ctx->state, ctx->buffer);
        input += fill;
        ilen  -= fill;
        left   = 0;
    }
    while (ilen >= 64) {
        sha1_transform(ctx->state, input);
        input += 64;
        ilen  -= 64;
    }
    if (ilen > 0) memcpy(ctx->buffer + left, input, ilen);
    return 0;
}

int mbedtls_sha1_finish_ret(mbedtls_sha1_context *ctx, unsigned char output[20]) {
    uint64_t bits = ctx->count * 8;
    uint8_t pad = 0x80;
    mbedtls_sha1_update_ret(ctx, &pad, 1);
    pad = 0x00;
    while ((ctx->count & 63) != 56) mbedtls_sha1_update_ret(ctx, &pad, 1);
    uint8_t len_be[8];
    for (int i = 0; i < 8; i++) len_be[i] = (uint8_t)(bits >> (56 - i * 8));
    mbedtls_sha1_update_ret(ctx, len_be, 8);

    for (int i = 0; i < 5; i++) {
        output[i*4+0] = (uint8_t)(ctx->state[i] >> 24);
        output[i*4+1] = (uint8_t)(ctx->state[i] >> 16);
        output[i*4+2] = (uint8_t)(ctx->state[i] >> 8);
        output[i*4+3] = (uint8_t)(ctx->state[i]);
    }
    return 0;
}

int mbedtls_sha1_ret(const unsigned char *input, size_t ilen, unsigned char output[20]) {
    mbedtls_sha1_context ctx;
    mbedtls_sha1_starts_ret(&ctx);
    mbedtls_sha1_update_ret(&ctx, input, ilen);
    mbedtls_sha1_finish_ret(&ctx, output);
    return 0;
}

static const mbedtls_md_info_t g_sha1_info = { MBEDTLS_MD_SHA1 };
const mbedtls_md_info_t *mbedtls_md_info_from_type(mbedtls_md_type_t md_type) {
    return (md_type == MBEDTLS_MD_SHA1) ? &g_sha1_info : NULL;
}

void mbedtls_md_init(mbedtls_md_context_t *ctx) { memset(ctx, 0, sizeof(*ctx)); }
void mbedtls_md_free(mbedtls_md_context_t *ctx) { memset(ctx, 0, sizeof(*ctx)); }
int  mbedtls_md_setup(mbedtls_md_context_t *ctx, const mbedtls_md_info_t *md_info, int hmac) {
    (void)md_info;
    ctx->is_hmac = hmac;
    return 0;
}

int mbedtls_md_hmac_starts(mbedtls_md_context_t *ctx, const unsigned char *key, size_t keylen) {
    uint8_t kbuf[64];
    memset(kbuf, 0, 64);
    if (keylen > 64) {
        mbedtls_sha1_ret(key, keylen, kbuf);
    } else if (keylen > 0) {
        memcpy(kbuf, key, keylen);
    }
    uint8_t ipad[64];
    for (int i = 0; i < 64; i++) {
        ipad[i]      = kbuf[i] ^ 0x36;
        ctx->opad[i] = kbuf[i] ^ 0x5C;
    }
    mbedtls_sha1_starts_ret(&ctx->sha);
    mbedtls_sha1_update_ret(&ctx->sha, ipad, 64);
    return 0;
}

int mbedtls_md_hmac_update(mbedtls_md_context_t *ctx, const unsigned char *input, size_t ilen) {
    if (!input || !ilen) return 0;
    return mbedtls_sha1_update_ret(&ctx->sha, input, ilen);
}

int mbedtls_md_hmac_finish(mbedtls_md_context_t *ctx, unsigned char *output) {
    uint8_t inner[20];
    mbedtls_sha1_finish_ret(&ctx->sha, inner);
    mbedtls_sha1_context outer;
    mbedtls_sha1_starts_ret(&outer);
    mbedtls_sha1_update_ret(&outer, ctx->opad, 64);
    mbedtls_sha1_update_ret(&outer, inner, 20);
    mbedtls_sha1_finish_ret(&outer, output);
    return 0;
}

int mbedtls_md_hmac(const mbedtls_md_info_t *md_info, const unsigned char *key, size_t keylen,
                    const unsigned char *input, size_t ilen, unsigned char *output) {
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    mbedtls_md_setup(&ctx, md_info, 1);
    mbedtls_md_hmac_starts(&ctx, key, keylen);
    mbedtls_md_hmac_update(&ctx, input, ilen);
    mbedtls_md_hmac_finish(&ctx, output);
    mbedtls_md_free(&ctx);
    return 0;
}
