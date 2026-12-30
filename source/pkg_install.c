#include "ps3_ntfs_ro.h"
#include "pkg_install.h"
#include "mbedtls/sha1.h"
#include <ctype.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <stdbool.h>

#ifdef __lv2ppu__
#include <sys/file.h>
#include <lv2/sysfs.h>
#include <sys/thread.h>
#include <sys/event_queue.h>
#endif

#ifdef USE_NTFS
#include "ntfs.h"
#endif
#ifdef USE_EXFAT
#include "fatfs/ff.h"
#endif
#ifdef USE_STB_IMAGE
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#endif

#if defined(__lv2ppu__) && defined(__ALTIVEC__)
#include <altivec.h>
#undef vector
#undef pixel
#undef bool
#define bool _Bool
#endif

/* =========================================================================
 * Endian-Safe Big-Endian Readers / Writers
 * ========================================================================= */
static inline uint16_t rd_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}
static inline uint32_t rd_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}
static inline uint64_t rd_be64(const uint8_t *p) {
    return ((uint64_t)rd_be32(p) << 32) | (uint64_t)rd_be32(p + 4);
}
static inline void wr_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)(v);
}
static inline void wr_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)(v);
}
static inline void wr_be64(uint8_t *p, uint64_t v) {
    wr_be32(p, (uint32_t)(v >> 32));
    wr_be32(p + 4, (uint32_t)(v & 0xFFFFFFFFULL));
}

static double pkg_now_sec(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + ((double)tv.tv_usec / 1e6);
}

/* =========================================================================
 * Fast T-Table AES-128 Encryption (for Retail PS3 PKG AES-128-CTR at 60+ MB/s)
 * ========================================================================= */
static const uint8_t AES_SBOX[256] = {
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

static const uint8_t PS3_RETAIL_PKG_KEY[16] = {
    0x2E,0x7B,0x71,0xD7,0xC9,0xC9,0xA1,0x4E,
    0xA3,0x22,0x1F,0x18,0x88,0x28,0xB8,0xF8
};

static uint32_t g_Te0[256], g_Te1[256], g_Te2[256], g_Te3[256];
static uint32_t g_retail_rk[44];
static int      g_aes_ready = 0;

static inline uint8_t gf_xtime(uint8_t x) {
    return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1B : 0));
}

static void fast_aes_init_retail(void) {
    if (g_aes_ready) return;
    for (int i = 0; i < 256; i++) {
        uint8_t s  = AES_SBOX[i];
        uint8_t s2 = gf_xtime(s);
        uint8_t s3 = (uint8_t)(s2 ^ s);
        uint32_t v = ((uint32_t)s2 << 24) | ((uint32_t)s << 16) | ((uint32_t)s << 8) | (uint32_t)s3;
        g_Te0[i] = v;
        g_Te1[i] = (v >> 8)  | (v << 24);
        g_Te2[i] = (v >> 16) | (v << 16);
        g_Te3[i] = (v >> 24) | (v << 8);
    }
    static const uint32_t rcon[10] = {
        0x01000000U,0x02000000U,0x04000000U,0x08000000U,0x10000000U,
        0x20000000U,0x40000000U,0x80000000U,0x1B000000U,0x36000000U
    };
    for (int i = 0; i < 4; i++) g_retail_rk[i] = rd_be32(PS3_RETAIL_PKG_KEY + i * 4);
    for (int i = 0; i < 10; i++) {
        uint32_t t = g_retail_rk[i * 4 + 3];
        t = ((uint32_t)AES_SBOX[(t >> 16) & 0xFF] << 24) |
            ((uint32_t)AES_SBOX[(t >> 8)  & 0xFF] << 16) |
            ((uint32_t)AES_SBOX[ t        & 0xFF] << 8)  |
            ((uint32_t)AES_SBOX[(t >> 24) & 0xFF]);
        t ^= rcon[i];
        g_retail_rk[i * 4 + 4] = g_retail_rk[i * 4 + 0] ^ t;
        g_retail_rk[i * 4 + 5] = g_retail_rk[i * 4 + 1] ^ g_retail_rk[i * 4 + 4];
        g_retail_rk[i * 4 + 6] = g_retail_rk[i * 4 + 2] ^ g_retail_rk[i * 4 + 5];
        g_retail_rk[i * 4 + 7] = g_retail_rk[i * 4 + 3] ^ g_retail_rk[i * 4 + 6];
    }
    g_aes_ready = 1;
}

#define AES_ROUND(a0,a1,a2,a3, b0,b1,b2,b3, rrk) do { \
    b0 = g_Te0[(a0 >> 24) & 0xFF] ^ g_Te1[(a1 >> 16) & 0xFF] ^ g_Te2[(a2 >> 8) & 0xFF] ^ g_Te3[a3 & 0xFF] ^ (rrk)[0]; \
    b1 = g_Te0[(a1 >> 24) & 0xFF] ^ g_Te1[(a2 >> 16) & 0xFF] ^ g_Te2[(a3 >> 8) & 0xFF] ^ g_Te3[a0 & 0xFF] ^ (rrk)[1]; \
    b2 = g_Te0[(a2 >> 24) & 0xFF] ^ g_Te1[(a3 >> 16) & 0xFF] ^ g_Te2[(a0 >> 8) & 0xFF] ^ g_Te3[a1 & 0xFF] ^ (rrk)[2]; \
    b3 = g_Te0[(a3 >> 24) & 0xFF] ^ g_Te1[(a0 >> 16) & 0xFF] ^ g_Te2[(a1 >> 8) & 0xFF] ^ g_Te3[a2 & 0xFF] ^ (rrk)[3]; \
} while (0)

static inline void fast_aes128_encrypt_block(const uint8_t in[16], uint8_t out[16]) {
    const uint32_t *rk = g_retail_rk;
    uint32_t s0 = rd_be32(in + 0)  ^ rk[0];
    uint32_t s1 = rd_be32(in + 4)  ^ rk[1];
    uint32_t s2 = rd_be32(in + 8)  ^ rk[2];
    uint32_t s3 = rd_be32(in + 12) ^ rk[3];
    uint32_t t0, t1, t2, t3;

    AES_ROUND(s0,s1,s2,s3, t0,t1,t2,t3, rk + 4);
    AES_ROUND(t0,t1,t2,t3, s0,s1,s2,s3, rk + 8);
    AES_ROUND(s0,s1,s2,s3, t0,t1,t2,t3, rk + 12);
    AES_ROUND(t0,t1,t2,t3, s0,s1,s2,s3, rk + 16);
    AES_ROUND(s0,s1,s2,s3, t0,t1,t2,t3, rk + 20);
    AES_ROUND(t0,t1,t2,t3, s0,s1,s2,s3, rk + 24);
    AES_ROUND(s0,s1,s2,s3, t0,t1,t2,t3, rk + 28);
    AES_ROUND(t0,t1,t2,t3, s0,s1,s2,s3, rk + 32);
    AES_ROUND(s0,s1,s2,s3, t0,t1,t2,t3, rk + 36);

    const uint32_t *lrk = rk + 40;
    s0 = (((uint32_t)AES_SBOX[(t0 >> 24) & 0xFF] << 24) | ((uint32_t)AES_SBOX[(t1 >> 16) & 0xFF] << 16) |
          ((uint32_t)AES_SBOX[(t2 >> 8)  & 0xFF] << 8)  |  (uint32_t)AES_SBOX[ t3        & 0xFF]) ^ lrk[0];
    s1 = (((uint32_t)AES_SBOX[(t1 >> 24) & 0xFF] << 24) | ((uint32_t)AES_SBOX[(t2 >> 16) & 0xFF] << 16) |
          ((uint32_t)AES_SBOX[(t3 >> 8)  & 0xFF] << 8)  |  (uint32_t)AES_SBOX[ t0        & 0xFF]) ^ lrk[1];
    s2 = (((uint32_t)AES_SBOX[(t2 >> 24) & 0xFF] << 24) | ((uint32_t)AES_SBOX[(t3 >> 16) & 0xFF] << 16) |
          ((uint32_t)AES_SBOX[(t0 >> 8)  & 0xFF] << 8)  |  (uint32_t)AES_SBOX[ t1        & 0xFF]) ^ lrk[2];
    s3 = (((uint32_t)AES_SBOX[(t3 >> 24) & 0xFF] << 24) | ((uint32_t)AES_SBOX[(t0 >> 16) & 0xFF] << 16) |
          ((uint32_t)AES_SBOX[(t1 >> 8)  & 0xFF] << 8)  |  (uint32_t)AES_SBOX[ t2        & 0xFF]) ^ lrk[3];
    wr_be32(out + 0,  s0);
    wr_be32(out + 4,  s1);
    wr_be32(out + 8,  s2);
    wr_be32(out + 12, s3);
}
#undef AES_ROUND

/* =========================================================================
 * Ultra-Fast Precomputed SHA-1 CTR untuk Debug PKG:
 * - Cell PPU AltiVec (VMX-128) 4-way SIMD (4 blok = 64 byte paralel!)
 * - Scalar circular-W unrolled-by-5 fallback untuk sisa blok / host
 * ========================================================================= */
static inline uint32_t sha1_rol32(uint32_t x, unsigned n) {
    return (x << n) | (x >> (32U - n));
}

static uint32_t g_sha1_pad_w[80];
static int      g_sha1_pad_ready = 0;

static void fast_sha1_pad_init(void) {
    if (g_sha1_pad_ready) return;
    memset(g_sha1_pad_w, 0, sizeof(g_sha1_pad_w));
    g_sha1_pad_w[0]  = 0x80000000U;
    g_sha1_pad_w[15] = 512U; /* 64 bytes = 512 bits */
    for (int i = 16; i < 80; i++) {
        g_sha1_pad_w[i] = sha1_rol32(
            g_sha1_pad_w[i - 3] ^ g_sha1_pad_w[i - 8] ^ g_sha1_pad_w[i - 14] ^ g_sha1_pad_w[i - 16], 1);
    }
    g_sha1_pad_ready = 1;
}

typedef struct {
    int      is_retail;
    uint8_t  iv[16];          /* Retail: klicensee/RIV; Debug: digest */
    uint32_t dbg_w[14];       /* Debug W[0..13] konstan */
    uint32_t pre_a, pre_b, pre_c, pre_d, pre_e; /* State SHA-1 setelah ronde 0..13 */
} PkgCipher;

static void pkg_cipher_init(PkgCipher *c, int is_retail, const uint8_t digest[16], const uint8_t riv[16]) {
    memset(c, 0, sizeof(*c));
    c->is_retail = is_retail;
    if (is_retail) {
        fast_aes_init_retail();
        memcpy(c->iv, riv, 16);
    } else {
        fast_sha1_pad_init();
        memcpy(c->iv, digest, 16);
        uint32_t d0 = rd_be32(digest + 0);
        uint32_t d1 = rd_be32(digest + 4);
        uint32_t d2 = rd_be32(digest + 8);
        uint32_t d3 = rd_be32(digest + 12);
        c->dbg_w[0] = d0; c->dbg_w[1] = d1;
        c->dbg_w[2] = d0; c->dbg_w[3] = d1;
        c->dbg_w[4] = d2; c->dbg_w[5] = d3;
        c->dbg_w[6] = d2; c->dbg_w[7] = d3;

        /* Precompute ronde 0..13 SEKALI saja per PKG! */
        uint32_t a = 0x67452301U;
        uint32_t b = 0xEFCDAB89U;
        uint32_t cc = 0x98BADCFEU;
        uint32_t d = 0x10325476U;
        uint32_t e = 0xC3D2E1F0U;
        for (int i = 0; i < 14; i++) {
            uint32_t t = sha1_rol32(a, 5) + ((b & cc) | ((~b) & d)) + e + 0x5A827999U + c->dbg_w[i];
            e = d; d = cc; cc = sha1_rol32(b, 30); b = a; a = t;
        }
        c->pre_a = a; c->pre_b = b; c->pre_c = cc; c->pre_d = d; c->pre_e = e;
    }
}

#define SHA1_W_EXP(w, i) ((w)[(i)&15] = sha1_rol32((w)[((i)-3)&15] ^ (w)[((i)-8)&15] ^ (w)[((i)-14)&15] ^ (w)[(i)&15], 1))
#define SHA1_R0(a,b,c,d,e,wi) do { e += sha1_rol32(a,5) + ((b & c) | ((~b) & d)) + 0x5A827999U + (wi); b = sha1_rol32(b,30); } while (0)
#define SHA1_R1(a,b,c,d,e,wi) do { e += sha1_rol32(a,5) + (b ^ c ^ d) + 0x6ED9EBA1U + (wi); b = sha1_rol32(b,30); } while (0)
#define SHA1_R2(a,b,c,d,e,wi) do { e += sha1_rol32(a,5) + ((b & c) | (b & d) | (c & d)) + 0x8F1BBCDCU + (wi); b = sha1_rol32(b,30); } while (0)
#define SHA1_R3(a,b,c,d,e,wi) do { e += sha1_rol32(a,5) + (b ^ c ^ d) + 0xCA62C1D6U + (wi); b = sha1_rol32(b,30); } while (0)

static inline void fast_sha1_dbg_block(const PkgCipher *c, uint64_t blk, uint32_t out4[4]) {
    uint32_t w[16];
    w[0]  = c->dbg_w[0];  w[1]  = c->dbg_w[1];  w[2]  = c->dbg_w[2];  w[3]  = c->dbg_w[3];
    w[4]  = c->dbg_w[4];  w[5]  = c->dbg_w[5];  w[6]  = c->dbg_w[6];  w[7]  = c->dbg_w[7];
    w[8]  = 0; w[9] = 0; w[10] = 0; w[11] = 0; w[12] = 0; w[13] = 0;
    w[14] = (uint32_t)(blk >> 32);
    w[15] = (uint32_t)(blk & 0xFFFFFFFFU);

    uint32_t a = c->pre_a, b = c->pre_b, cc = c->pre_c, d = c->pre_d, e = c->pre_e;
    /* Ronde 14..19 */
    SHA1_R0(a, b, cc, d, e, w[14]);
    SHA1_R0(e, a, b, cc, d, w[15]);
    SHA1_R0(d, e, a, b, cc, SHA1_W_EXP(w, 16));
    SHA1_R0(cc, d, e, a, b, SHA1_W_EXP(w, 17));
    SHA1_R0(b, cc, d, e, a, SHA1_W_EXP(w, 18));
    SHA1_R0(a, b, cc, d, e, SHA1_W_EXP(w, 19));
    /* Setelah 6 ronde (14..19), rotasi register adalah (e,a,b,cc,d) */
    uint32_t ta = e; e = d; d = cc; cc = b; b = a; a = ta;

    for (int i = 20; i < 40; i += 5) {
        SHA1_R1(a, b, cc, d, e, SHA1_W_EXP(w, i + 0));
        SHA1_R1(e, a, b, cc, d, SHA1_W_EXP(w, i + 1));
        SHA1_R1(d, e, a, b, cc, SHA1_W_EXP(w, i + 2));
        SHA1_R1(cc, d, e, a, b, SHA1_W_EXP(w, i + 3));
        SHA1_R1(b, cc, d, e, a, SHA1_W_EXP(w, i + 4));
    }
    for (int i = 40; i < 60; i += 5) {
        SHA1_R2(a, b, cc, d, e, SHA1_W_EXP(w, i + 0));
        SHA1_R2(e, a, b, cc, d, SHA1_W_EXP(w, i + 1));
        SHA1_R2(d, e, a, b, cc, SHA1_W_EXP(w, i + 2));
        SHA1_R2(cc, d, e, a, b, SHA1_W_EXP(w, i + 3));
        SHA1_R2(b, cc, d, e, a, SHA1_W_EXP(w, i + 4));
    }
    for (int i = 60; i < 80; i += 5) {
        SHA1_R3(a, b, cc, d, e, SHA1_W_EXP(w, i + 0));
        SHA1_R3(e, a, b, cc, d, SHA1_W_EXP(w, i + 1));
        SHA1_R3(d, e, a, b, cc, SHA1_W_EXP(w, i + 2));
        SHA1_R3(cc, d, e, a, b, SHA1_W_EXP(w, i + 3));
        SHA1_R3(b, cc, d, e, a, SHA1_W_EXP(w, i + 4));
    }

    uint32_t h0 = 0x67452301U + a;
    uint32_t h1 = 0xEFCDAB89U + b;
    uint32_t h2 = 0x98BADCFEU + cc;
    uint32_t h3 = 0x10325476U + d;
    uint32_t h4 = 0xC3D2E1F0U + e;

    /* Blok 2: padding konstan 64-byte menggunakan g_sha1_pad_w[0..79] tanpa ekspansi! */
    const uint32_t *pw = g_sha1_pad_w;
    a = h0; b = h1; cc = h2; d = h3; e = h4;
    for (int i = 0; i < 20; i += 5) {
        SHA1_R0(a, b, cc, d, e, pw[i + 0]);
        SHA1_R0(e, a, b, cc, d, pw[i + 1]);
        SHA1_R0(d, e, a, b, cc, pw[i + 2]);
        SHA1_R0(cc, d, e, a, b, pw[i + 3]);
        SHA1_R0(b, cc, d, e, a, pw[i + 4]);
    }
    for (int i = 20; i < 40; i += 5) {
        SHA1_R1(a, b, cc, d, e, pw[i + 0]);
        SHA1_R1(e, a, b, cc, d, pw[i + 1]);
        SHA1_R1(d, e, a, b, cc, pw[i + 2]);
        SHA1_R1(cc, d, e, a, b, pw[i + 3]);
        SHA1_R1(b, cc, d, e, a, pw[i + 4]);
    }
    for (int i = 40; i < 60; i += 5) {
        SHA1_R2(a, b, cc, d, e, pw[i + 0]);
        SHA1_R2(e, a, b, cc, d, pw[i + 1]);
        SHA1_R2(d, e, a, b, cc, pw[i + 2]);
        SHA1_R2(cc, d, e, a, b, pw[i + 3]);
        SHA1_R2(b, cc, d, e, a, pw[i + 4]);
    }
    for (int i = 60; i < 80; i += 5) {
        SHA1_R3(a, b, cc, d, e, pw[i + 0]);
        SHA1_R3(e, a, b, cc, d, pw[i + 1]);
        SHA1_R3(d, e, a, b, cc, pw[i + 2]);
        SHA1_R3(cc, d, e, a, b, pw[i + 3]);
        SHA1_R3(b, cc, d, e, a, pw[i + 4]);
    }

    out4[0] = h0 + a;
    out4[1] = h1 + b;
    out4[2] = h2 + cc;
    out4[3] = h3 + d;
}
#undef SHA1_W_EXP
#undef SHA1_R0
#undef SHA1_R1
#undef SHA1_R2
#undef SHA1_R3

#if defined(__lv2ppu__) && defined(__ALTIVEC__)
/* 4-Way AltiVec (VMX-128) SIMD SHA-1 CTR: dekripsi 4 blok (64 byte) sekaligus di 128-bit vector register! */
static inline __vector unsigned int v_splat32(uint32_t x) {
    __vector unsigned int v = { x, x, x, x };
    return v;
}

#define VMX_W_EXP(w, i) ((w)[(i)&15] = vec_rl(vec_xor(vec_xor((w)[((i)-3)&15], (w)[((i)-8)&15]), vec_xor((w)[((i)-14)&15], (w)[(i)&15])), v1))
#define VMX_R0(a,b,c,d,e,wi) do { e = vec_add(vec_add(e, vec_rl(a, v5)), vec_add(vec_sel(d, c, b), vec_add(vk0, (wi)))); b = vec_rl(b, v30); } while (0)
#define VMX_R1(a,b,c,d,e,wi) do { e = vec_add(vec_add(e, vec_rl(a, v5)), vec_add(vec_xor(vec_xor(b, c), d), vec_add(vk1, (wi)))); b = vec_rl(b, v30); } while (0)
#define VMX_R2(a,b,c,d,e,wi) do { e = vec_add(vec_add(e, vec_rl(a, v5)), vec_add(vec_sel(vec_and(b, c), vec_or(b, c), d), vec_add(vk2, (wi)))); b = vec_rl(b, v30); } while (0)
#define VMX_R3(a,b,c,d,e,wi) do { e = vec_add(vec_add(e, vec_rl(a, v5)), vec_add(vec_xor(vec_xor(b, c), d), vec_add(vk3, (wi)))); b = vec_rl(b, v30); } while (0)

static inline void fast_sha1_dbg_xor4_vmx(const PkgCipher *c, uint64_t blk, uint8_t *dst64) {
    const __vector unsigned int v1  = v_splat32(1U);
    const __vector unsigned int v5  = v_splat32(5U);
    const __vector unsigned int v30 = v_splat32(30U);
    const __vector unsigned int vk0 = v_splat32(0x5A827999U);
    const __vector unsigned int vk1 = v_splat32(0x6ED9EBA1U);
    const __vector unsigned int vk2 = v_splat32(0x8F1BBCDCU);
    const __vector unsigned int vk3 = v_splat32(0xCA62C1D6U);

    uint64_t b0 = blk, b1 = blk + 1ULL, b2 = blk + 2ULL, b3 = blk + 3ULL;
    __vector unsigned int w[16];
    w[0]  = v_splat32(c->dbg_w[0]);  w[1]  = v_splat32(c->dbg_w[1]);
    w[2]  = v_splat32(c->dbg_w[2]);  w[3]  = v_splat32(c->dbg_w[3]);
    w[4]  = v_splat32(c->dbg_w[4]);  w[5]  = v_splat32(c->dbg_w[5]);
    w[6]  = v_splat32(c->dbg_w[6]);  w[7]  = v_splat32(c->dbg_w[7]);
    w[8]  = v_splat32(0U); w[9]  = v_splat32(0U); w[10] = v_splat32(0U);
    w[11] = v_splat32(0U); w[12] = v_splat32(0U); w[13] = v_splat32(0U);
    w[14] = (__vector unsigned int){ (uint32_t)(b0 >> 32), (uint32_t)(b1 >> 32), (uint32_t)(b2 >> 32), (uint32_t)(b3 >> 32) };
    w[15] = (__vector unsigned int){ (uint32_t)b0, (uint32_t)b1, (uint32_t)b2, (uint32_t)b3 };

    __vector unsigned int a  = v_splat32(c->pre_a);
    __vector unsigned int b  = v_splat32(c->pre_b);
    __vector unsigned int cc = v_splat32(c->pre_c);
    __vector unsigned int d  = v_splat32(c->pre_d);
    __vector unsigned int e  = v_splat32(c->pre_e);

    VMX_R0(a, b, cc, d, e, w[14]);
    VMX_R0(e, a, b, cc, d, w[15]);
    VMX_R0(d, e, a, b, cc, VMX_W_EXP(w, 16));
    VMX_R0(cc, d, e, a, b, VMX_W_EXP(w, 17));
    VMX_R0(b, cc, d, e, a, VMX_W_EXP(w, 18));
    VMX_R0(a, b, cc, d, e, VMX_W_EXP(w, 19));
    { __vector unsigned int ta = e; e = d; d = cc; cc = b; b = a; a = ta; }

    for (int i = 20; i < 40; i += 5) {
        VMX_R1(a, b, cc, d, e, VMX_W_EXP(w, i + 0));
        VMX_R1(e, a, b, cc, d, VMX_W_EXP(w, i + 1));
        VMX_R1(d, e, a, b, cc, VMX_W_EXP(w, i + 2));
        VMX_R1(cc, d, e, a, b, VMX_W_EXP(w, i + 3));
        VMX_R1(b, cc, d, e, a, VMX_W_EXP(w, i + 4));
    }
    for (int i = 40; i < 60; i += 5) {
        VMX_R2(a, b, cc, d, e, VMX_W_EXP(w, i + 0));
        VMX_R2(e, a, b, cc, d, VMX_W_EXP(w, i + 1));
        VMX_R2(d, e, a, b, cc, VMX_W_EXP(w, i + 2));
        VMX_R2(cc, d, e, a, b, VMX_W_EXP(w, i + 3));
        VMX_R2(b, cc, d, e, a, VMX_W_EXP(w, i + 4));
    }
    for (int i = 60; i < 80; i += 5) {
        VMX_R3(a, b, cc, d, e, VMX_W_EXP(w, i + 0));
        VMX_R3(e, a, b, cc, d, VMX_W_EXP(w, i + 1));
        VMX_R3(d, e, a, b, cc, VMX_W_EXP(w, i + 2));
        VMX_R3(cc, d, e, a, b, VMX_W_EXP(w, i + 3));
        VMX_R3(b, cc, d, e, a, VMX_W_EXP(w, i + 4));
    }

    __vector unsigned int h0 = vec_add(v_splat32(0x67452301U), a);
    __vector unsigned int h1 = vec_add(v_splat32(0xEFCDAB89U), b);
    __vector unsigned int h2 = vec_add(v_splat32(0x98BADCFEU), cc);
    __vector unsigned int h3 = vec_add(v_splat32(0x10325476U), d);
    __vector unsigned int h4 = vec_add(v_splat32(0xC3D2E1F0U), e);

    const uint32_t *pw = g_sha1_pad_w;
    a = h0; b = h1; cc = h2; d = h3; e = h4;
    for (int i = 0; i < 20; i += 5) {
        VMX_R0(a, b, cc, d, e, v_splat32(pw[i + 0]));
        VMX_R0(e, a, b, cc, d, v_splat32(pw[i + 1]));
        VMX_R0(d, e, a, b, cc, v_splat32(pw[i + 2]));
        VMX_R0(cc, d, e, a, b, v_splat32(pw[i + 3]));
        VMX_R0(b, cc, d, e, a, v_splat32(pw[i + 4]));
    }
    for (int i = 20; i < 40; i += 5) {
        VMX_R1(a, b, cc, d, e, v_splat32(pw[i + 0]));
        VMX_R1(e, a, b, cc, d, v_splat32(pw[i + 1]));
        VMX_R1(d, e, a, b, cc, v_splat32(pw[i + 2]));
        VMX_R1(cc, d, e, a, b, v_splat32(pw[i + 3]));
        VMX_R1(b, cc, d, e, a, v_splat32(pw[i + 4]));
    }
    for (int i = 40; i < 60; i += 5) {
        VMX_R2(a, b, cc, d, e, v_splat32(pw[i + 0]));
        VMX_R2(e, a, b, cc, d, v_splat32(pw[i + 1]));
        VMX_R2(d, e, a, b, cc, v_splat32(pw[i + 2]));
        VMX_R2(cc, d, e, a, b, v_splat32(pw[i + 3]));
        VMX_R2(b, cc, d, e, a, v_splat32(pw[i + 4]));
    }
    for (int i = 60; i < 80; i += 5) {
        VMX_R3(a, b, cc, d, e, v_splat32(pw[i + 0]));
        VMX_R3(e, a, b, cc, d, v_splat32(pw[i + 1]));
        VMX_R3(d, e, a, b, cc, v_splat32(pw[i + 2]));
        VMX_R3(cc, d, e, a, b, v_splat32(pw[i + 3]));
        VMX_R3(b, cc, d, e, a, v_splat32(pw[i + 4]));
    }

    __vector unsigned int r0 = vec_add(h0, a);
    __vector unsigned int r1 = vec_add(h1, b);
    __vector unsigned int r2 = vec_add(h2, cc);
    __vector unsigned int r3 = vec_add(h3, d);

    /* 4x4 transpose ke 4 keystream 16-byte big-endian native PPU */
    __vector unsigned int t0 = vec_mergeh(r0, r2);
    __vector unsigned int t1 = vec_mergeh(r1, r3);
    __vector unsigned int t2 = vec_mergel(r0, r2);
    __vector unsigned int t3 = vec_mergel(r1, r3);
    __vector unsigned int k0 = vec_mergeh(t0, t1);
    __vector unsigned int k1 = vec_mergel(t0, t1);
    __vector unsigned int k2 = vec_mergeh(t2, t3);
    __vector unsigned int k3 = vec_mergel(t2, t3);

    if (((uintptr_t)dst64 & 15U) == 0U) {
        __vector unsigned int *vbuf = (__vector unsigned int *)dst64;
        vbuf[0] = vec_xor(vbuf[0], k0);
        vbuf[1] = vec_xor(vbuf[1], k1);
        vbuf[2] = vec_xor(vbuf[2], k2);
        vbuf[3] = vec_xor(vbuf[3], k3);
    } else {
        __vector unsigned int ks[4] __attribute__((aligned(16)));
        ks[0] = k0; ks[1] = k1; ks[2] = k2; ks[3] = k3;
        const uint8_t *kp = (const uint8_t *)ks;
        for (size_t i = 0; i < 64U; i++) dst64[i] ^= kp[i];
    }
}
#undef VMX_W_EXP
#undef VMX_R0
#undef VMX_R1
#undef VMX_R2
#undef VMX_R3
#endif

static inline void ctr128_add_u64(const uint8_t base[16], uint64_t add, uint8_t out[16]) {
    uint64_t hi = rd_be64(base);
    uint64_t lo = rd_be64(base + 8);
    uint64_t nlo = lo + add;
    if (nlo < lo) hi++;
    wr_be64(out, hi);
    wr_be64(out + 8, nlo);
}

/* Decrypt/encrypt buffer in-place at byte offset `rel_off` relative to PKG data_offset */
static void pkg_cipher_xor(const PkgCipher *c, uint64_t rel_off, uint8_t *buf, size_t len) {
    if (len == 0) return;
    uint64_t blk = rel_off >> 4;
    size_t   rem_in_blk = (size_t)(rel_off & 15ULL);
    size_t   pos = 0;

    if (c->is_retail) {
        uint8_t ctr[16], ks[16];
        ctr128_add_u64(c->iv, blk, ctr);
        if (rem_in_blk == 0 && (((uintptr_t)buf & 7U) == 0U)) {
            while (pos + 16U <= len) {
                fast_aes128_encrypt_block(ctr, ks);
                uint64_t *b64 = (uint64_t *)(buf + pos);
                const uint64_t *k64 = (const uint64_t *)ks;
                b64[0] ^= k64[0];
                b64[1] ^= k64[1];
                pos += 16U;
                for (int b = 15; b >= 0; b--) {
                    if (++ctr[b] != 0) break;
                }
            }
        }
        while (pos < len) {
            fast_aes128_encrypt_block(ctr, ks);
            size_t avail = 16 - rem_in_blk;
            size_t take  = (len - pos < avail) ? (len - pos) : avail;
            for (size_t k = 0; k < take; k++) buf[pos + k] ^= ks[rem_in_blk + k];
            pos += take;
            rem_in_blk = 0;
            for (int b = 15; b >= 0; b--) {
                if (++ctr[b] != 0) break;
            }
        }
    } else {
        uint32_t out4[4];
        uint8_t  ks[16];
        if (rem_in_blk == 0) {
#if defined(__lv2ppu__) && defined(__ALTIVEC__)
            while (pos + 64U <= len) {
                fast_sha1_dbg_xor4_vmx(c, blk, buf + pos);
                pos += 64U;
                blk += 4ULL;
            }
#endif
            while (pos + 16U <= len) {
                fast_sha1_dbg_block(c, blk, out4);
                wr_be32(ks + 0,  out4[0]);
                wr_be32(ks + 4,  out4[1]);
                wr_be32(ks + 8,  out4[2]);
                wr_be32(ks + 12, out4[3]);
                uint64_t *b64 = (uint64_t *)(buf + pos);
                const uint64_t *k64 = (const uint64_t *)ks;
                b64[0] ^= k64[0];
                b64[1] ^= k64[1];
                pos += 16U;
                blk++;
            }
        }
        while (pos < len) {
            fast_sha1_dbg_block(c, blk, out4);
            wr_be32(ks + 0,  out4[0]);
            wr_be32(ks + 4,  out4[1]);
            wr_be32(ks + 8,  out4[2]);
            wr_be32(ks + 12, out4[3]);
            size_t avail = 16 - rem_in_blk;
            size_t take  = (len - pos < avail) ? (len - pos) : avail;
            for (size_t k = 0; k < take; k++) buf[pos + k] ^= ks[rem_in_blk + k];
            pos += take;
            rem_in_blk = 0;
            blk++;
        }
    }
}

/* =========================================================================
 * Direct File I/O (FAT32 USB + NTFS USB + HDD0 + Host POSIX)
 * ========================================================================= */
typedef struct {
    int use_ntfs;
    int use_exfat;
    int use_ntfsro;
    int fd;
    NtfsRoFile *ro;
#ifdef USE_EXFAT
    FIL *ff;
#endif
} PkgFile;

#ifdef USE_NTFS
static int pkg_is_ntfs(const char *path) {
    if (!path || ntfsro_is_path(path)) return 0;
    const char *p = (path[0] == '/') ? (path + 1) : path;
    return (strncasecmp(p, "ntfs", 4) == 0 || strncasecmp(p, "ext", 3) == 0) && strchr(p, ':') != NULL;
}
static void pkg_ntfs_norm(const char *in, char *out, size_t out_len) {
    const char *p = (in[0] == '/') ? (in + 1) : in;
    snprintf(out, out_len, "%s", p);
}
#endif

static int pf_open_read(PkgFile *pf, const char *path) {
    memset(pf, 0, sizeof(*pf));
    pf->fd = -1;
    if (ntfsro_is_path(path)) {
        pf->ro = ntfsro_open(path);
        if (!pf->ro) return -1;
        pf->use_ntfsro = 1;
        return 0;
    }
#ifdef USE_EXFAT
    if (fs_is_exfat_path(path)) {
        char fpath[MAX_PATH_LEN];
        if (fs_exfat_resolve_path(path, fpath, sizeof(fpath)) != 0) return -1;
        pf->ff = (FIL *)malloc(sizeof(FIL));
        if (!pf->ff) return -1;
        if (f_open(pf->ff, fpath, FA_READ) != FR_OK) {
            free(pf->ff); pf->ff = NULL; return -1;
        }
        pf->use_exfat = 1;
        return 0;
    }
#endif
#ifdef USE_NTFS
    if (pkg_is_ntfs(path)) {
        char np[MAX_PATH_LEN]; pkg_ntfs_norm(path, np, sizeof(np));
        pf->use_ntfs = 1;
        pf->fd = ps3ntfs_open(np, O_RDONLY, 0);
        return (pf->fd >= 0) ? 0 : -1;
    }
#endif
#ifdef __lv2ppu__
    s32 fd = -1;
    if (sysLv2FsOpen(path, SYS_O_RDONLY, &fd, 0, NULL, 0) != 0) return -1;
    pf->fd = (int)fd;
    return 0;
#else
    pf->fd = open(path, O_RDONLY);
    return (pf->fd >= 0) ? 0 : -1;
#endif
}

static int pf_open_write(PkgFile *pf, const char *path) {
    memset(pf, 0, sizeof(*pf));
    pf->fd = -1;
#ifdef USE_EXFAT
    if (fs_is_exfat_path(path)) {
        char fpath[MAX_PATH_LEN];
        if (fs_exfat_resolve_path(path, fpath, sizeof(fpath)) != 0) return -1;
        pf->ff = (FIL *)malloc(sizeof(FIL));
        if (!pf->ff) return -1;
        if (f_open(pf->ff, fpath, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) {
            free(pf->ff); pf->ff = NULL; return -1;
        }
        pf->use_exfat = 1;
        return 0;
    }
#endif
#ifdef USE_NTFS
    if (pkg_is_ntfs(path)) {
        char np[MAX_PATH_LEN]; pkg_ntfs_norm(path, np, sizeof(np));
        pf->use_ntfs = 1;
        pf->fd = ps3ntfs_open(np, O_WRONLY | O_CREAT | O_TRUNC, 0);
        return (pf->fd >= 0) ? 0 : -1;
    }
#endif
#ifdef __lv2ppu__
    s32 fd = -1;
    if (sysLv2FsOpen(path, SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC, &fd, 0777, NULL, 0) != 0) return -1;
    pf->fd = (int)fd;
    return 0;
#else
    pf->fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    return (pf->fd >= 0) ? 0 : -1;
#endif
}

static int pf_seek(PkgFile *pf, uint64_t offset) {
    if (pf->use_ntfsro && pf->ro) {
        return ntfsro_seek(pf->ro, offset);
    }
#ifdef USE_EXFAT
    if (pf->use_exfat && pf->ff) {
        return (f_lseek(pf->ff, (FSIZE_t)offset) == FR_OK) ? 0 : -1;
    }
#endif
#ifdef USE_NTFS
    if (pf->use_ntfs) {
        return (ps3ntfs_seek64(pf->fd, (s64)offset, SEEK_SET) >= 0) ? 0 : -1;
    }
#endif
#ifdef __lv2ppu__
    u64 pos = 0;
    return (sysLv2FsLSeek64((s32)pf->fd, (s64)offset, SEEK_SET, &pos) == 0) ? 0 : -1;
#else
    return (lseek(pf->fd, (off_t)offset, SEEK_SET) >= 0) ? 0 : -1;
#endif
}

static ssize_t pf_read_exact(PkgFile *pf, uint8_t *buf, size_t len) {
    size_t done = 0;
    while (done < len) {
        ssize_t n = 0;
        if (pf->use_ntfsro && pf->ro) {
            n = (ssize_t)ntfsro_read(pf->ro, buf + done, len - done);
        } else
#ifdef USE_EXFAT
        if (pf->use_exfat && pf->ff) {
            UINT br = 0;
            if (f_read(pf->ff, buf + done, (UINT)(len - done), &br) != FR_OK) return -1;
            n = (ssize_t)br;
        } else
#endif
#ifdef USE_NTFS
        if (pf->use_ntfs) n = ps3ntfs_read(pf->fd, (char *)(buf + done), len - done);
        else
#endif
        {
#ifdef __lv2ppu__
            u64 nr = 0;
            if (sysLv2FsRead((s32)pf->fd, buf + done, (u64)(len - done), &nr) != 0) return -1;
            n = (ssize_t)nr;
#else
            n = read(pf->fd, buf + done, len - done);
#endif
        }
        if (n <= 0) break;
        done += (size_t)n;
    }
    return (ssize_t)done;
}

static int pf_write_all(PkgFile *pf, const uint8_t *buf, size_t len) {
    size_t done = 0;
    while (done < len) {
        ssize_t n = 0;
#ifdef USE_EXFAT
        if (pf->use_exfat && pf->ff) {
            UINT bw = 0;
            if (f_write(pf->ff, buf + done, (UINT)(len - done), &bw) != FR_OK) return -1;
            n = (ssize_t)bw;
        } else
#endif
#ifdef USE_NTFS
        if (pf->use_ntfs) n = ps3ntfs_write(pf->fd, (const char *)(buf + done), len - done);
        else
#endif
        {
#ifdef __lv2ppu__
            u64 nw = 0;
            if (sysLv2FsWrite((s32)pf->fd, buf + done, (u64)(len - done), &nw) != 0) return -1;
            n = (ssize_t)nw;
#else
            n = write(pf->fd, buf + done, len - done);
#endif
        }
        if (n <= 0) return -1;
        done += (size_t)n;
    }
    return 0;
}

static void pf_close(PkgFile *pf) {
    if (pf->use_ntfsro && pf->ro) {
        ntfsro_close(pf->ro);
        pf->ro = NULL;
        pf->use_ntfsro = 0;
        return;
    }
#ifdef USE_EXFAT
    if (pf->use_exfat && pf->ff) {
        f_close(pf->ff);
        free(pf->ff);
        pf->ff = NULL;
        pf->use_exfat = 0;
        return;
    }
#endif
    if (pf->fd < 0) return;
#ifdef USE_NTFS
    if (pf->use_ntfs) { ps3ntfs_close(pf->fd); pf->fd = -1; return; }
#endif
#ifdef __lv2ppu__
    sysLv2FsClose((s32)pf->fd);
#else
    close(pf->fd);
#endif
    pf->fd = -1;
}

/* =========================================================================
 * Destination Path Resolver (handles normal game/TID and ../dev_hdd0/...)
 * ========================================================================= */
static void resolve_pkg_dest_path(const char *hdd_root, const char *title_id,
                                  uint32_t content_type, const char *raw_name,
                                  char *out, size_t out_len) {
    /* Normalize backslashes and leading slashes */
    char clean[512];
    size_t j = 0;
    for (size_t i = 0; raw_name[i] && j + 1 < sizeof(clean); i++) {
        char c = (raw_name[i] == '\\') ? '/' : raw_name[i];
        clean[j++] = c;
    }
    clean[j] = '\0';

    /* Case 1: Path-traversal PKG targeting dev_hdd0 directly (e.g. "../dev_hdd0/...", "../../game/...") */
    const char *p = clean;
    int had_dotdot = 0;
    while (strncmp(p, "../", 3) == 0 || strncmp(p, "./", 2) == 0 || *p == '/') {
        if (strncmp(p, "../", 3) == 0) { p += 3; had_dotdot = 1; }
        else if (strncmp(p, "./", 2) == 0) p += 2;
        else p++;
    }
    if (strncasecmp(p, "dev_hdd0/", 9) == 0) {
        const char *rel = p + 9;
        size_t hl = strlen(hdd_root);
        snprintf(out, out_len, (hl > 0 && hdd_root[hl - 1] == '/') ? "%s%s" : "%s/%s", hdd_root, rel);
        return;
    }
    /* Cegah /dev_hdd0/game/game/<TID> pada custom/Theme PKG yang memakai ../game/<TID>/... */
    if (had_dotdot &&
        (strncasecmp(p, "game/", 5) == 0 || strncasecmp(p, "exdata/", 7) == 0 ||
         strncasecmp(p, "PS3ISO/", 7) == 0 || strncasecmp(p, "GAMES/", 6) == 0 ||
         strncasecmp(p, "GAMEZ/", 6) == 0 || strncasecmp(p, "packages/", 9) == 0 ||
         strncasecmp(p, "home/", 5) == 0 || strncasecmp(p, "theme/", 6) == 0)) {
        size_t hl = strlen(hdd_root);
        snprintf(out, out_len, (hl > 0 && hdd_root[hl - 1] == '/') ? "%s%s" : "%s/%s", hdd_root, p);
        return;
    }

    /* Case 2: Base directory universal sesuai tabel resmi ContentType PS3 */
    const char *segs[32];
    int seg_cnt = 0;
    char tmp[MAX_PATH_LEN];
    if (content_type == 9U) {
        snprintf(tmp, sizeof(tmp), "theme/%s", clean);
    } else if (content_type == 0x0AU) {
        snprintf(tmp, sizeof(tmp), "widget/%s", clean);
    } else if (content_type == 0x0BU) {
        snprintf(tmp, sizeof(tmp), "exdata/%s", clean);
    } else if (content_type == 0x0CU) {
        snprintf(tmp, sizeof(tmp), "vsh/modules/%s", clean);
    } else if (content_type == 0x0DU) {
        snprintf(tmp, sizeof(tmp), "home/00000001/psn_avatar/%s", clean);
    } else {
        snprintf(tmp, sizeof(tmp), "game/%s/%s", title_id, clean);
    }

    char *tok = tmp;
    while (*tok) {
        while (*tok == '/') tok++;
        if (!*tok) break;
        char *end = tok;
        while (*end && *end != '/') end++;
        if (*end) *end++ = '\0';
        if (strcmp(tok, ".") == 0) {
            /* skip */
        } else if (strcmp(tok, "..") == 0) {
            if (seg_cnt > 0) seg_cnt--;
        } else if (seg_cnt < 32) {
            segs[seg_cnt++] = tok;
        }
        tok = end;
    }

    size_t hl = strlen(hdd_root);
    size_t pos = (size_t)snprintf(out, out_len, "%s", hdd_root);
    while (pos > 1 && out[pos - 1] == '/') out[--pos] = '\0';
    for (int i = 0; i < seg_cnt && pos + 2 < out_len; i++) {
        pos += (size_t)snprintf(out + pos, out_len - pos, "/%s", segs[i]);
    }
    (void)hl;
}

static void ensure_parent_dir(const char *file_path, char *last_dir, size_t last_len) {
    char par[MAX_PATH_LEN];
    snprintf(par, sizeof(par), "%s", file_path);
    char *sl = strrchr(par, '/');
    if (sl && sl != par) {
        *sl = '\0';
        if (strcmp(par, last_dir) != 0) {
            fs_mkdir_p(par);
            snprintf(last_dir, last_len, "%s", par);
        }
    }
}

/* Mirror file lisensi (.rap/.rif/.edat) dari /dev_hdd0/exdata/ ke semua profil /dev_hdd0/home/000000XX/exdata/
 * agar lisensi PSN/DLC (ContentType 0x0B atau ../exdata/) langsung terbaca oleh semua user PS3! */
static void pkg_mirror_exdata_to_homes(const char *hdd_root, const char *src_path, const char *rel_name) {
    if (!hdd_root || !src_path || !rel_name || !rel_name[0]) return;
    if (strcmp(hdd_root, "/dev_hdd0") != 0) return;
    size_t flen = 0;
    unsigned char *buf = fs_read_small_file(src_path, 4 * 1024 * 1024, &flen);
    if (!buf || flen == 0) { free(buf); return; }

    FileEntry *homes = (FileEntry *)calloc(32, sizeof(FileEntry));
    if (homes) {
        int hcnt = fs_list_dir("/dev_hdd0/home", homes, 32);
        for (int i = 0; i < hcnt; i++) {
            if (!homes[i].is_dir) continue;
            if (strlen(homes[i].name) != 8) continue;
            int all_hex = 1;
            for (int c = 0; c < 8; c++) {
                if (!isxdigit((unsigned char)homes[i].name[c])) { all_hex = 0; break; }
            }
            if (!all_hex) continue;
            char dst[MAX_PATH_LEN], ld[MAX_PATH_LEN] = "";
            snprintf(dst, sizeof(dst), "/dev_hdd0/home/%s/exdata/%s", homes[i].name, rel_name);
            ensure_parent_dir(dst, ld, sizeof(ld));
            PkgFile mf;
            if (pf_open_write(&mf, dst) == 0) {
                pf_write_all(&mf, buf, flen);
                pf_close(&mf);
            }
        }
        free(homes);
    }
    free(buf);
}

/* =========================================================================
 * Micro-PKG Builder (~2–35 KB Debug PKG for 1-second XMB icon registration)
 * ========================================================================= */
static void dbg_crypt_buf(const uint8_t digest16[16], uint64_t start_blk, uint8_t *buf, size_t len) {
    uint8_t key[64];
    memset(key, 0, sizeof(key));
    memcpy(key + 0x00, digest16 + 0, 8);
    memcpy(key + 0x08, digest16 + 0, 8);
    memcpy(key + 0x10, digest16 + 8, 8);
    memcpy(key + 0x18, digest16 + 8, 8);

    uint64_t blk = start_blk;
    size_t off = 0;
    uint8_t sha[20];
    while (off < len) {
        wr_be64(key + 0x38, blk);
        mbedtls_sha1_ret(key, 64, sha);
        size_t take = (len - off > 16U) ? 16U : (len - off);
        for (size_t i = 0; i < take; i++) {
            buf[off + i] ^= sha[i];
        }
        off += take;
        blk++;
    }
}

/* =========================================================================
 * Auto-Watermark PARAM.SFO (" [NS]") & PIC1.PNG (wm_overlay.png 1920x1080)
 * ========================================================================= */
static inline uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static inline uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

/* Baca CATEGORY, APP_VER, dan VERSION dari buffer PARAM.SFO di RAM */
static int pkg_sfo_parse_meta_buf(const uint8_t *buf, size_t len,
                                  char *cat_out, size_t cat_sz,
                                  char *appver_out, size_t appver_sz,
                                  char *ver_out, size_t ver_sz) {
    if (cat_out && cat_sz > 0) cat_out[0] = '\0';
    if (appver_out && appver_sz > 0) appver_out[0] = '\0';
    if (ver_out && ver_sz > 0) ver_out[0] = '\0';
    if (!buf || len < 20) return -1;
    if (buf[0] != 0x00 || buf[1] != 'P' || buf[2] != 'S' || buf[3] != 'F') return -1;
    uint32_t key_tbl  = rd_le32(buf + 8);
    uint32_t data_tbl = rd_le32(buf + 12);
    uint32_t entries  = rd_le32(buf + 16);
    if (entries > 256 || (size_t)20 + (size_t)entries * 16 > len) return -1;
    for (uint32_t i = 0; i < entries; i++) {
        const uint8_t *ent = buf + 20 + i * 16;
        uint16_t koff = rd_le16(ent + 0);
        uint16_t dfmt = rd_le16(ent + 2);
        uint32_t dmax = rd_le32(ent + 8);
        uint32_t doff = rd_le32(ent + 12);
        if (dfmt != 0x0204U || (size_t)key_tbl + koff >= len || (size_t)data_tbl + doff + dmax > len) continue;
        const char *kname = (const char *)(buf + key_tbl + koff);
        const char *val   = (const char *)(buf + data_tbl + doff);
        if (strcmp(kname, "CATEGORY") == 0 && cat_out && cat_sz > 0) {
            snprintf(cat_out, cat_sz, "%.*s", (int)(dmax < cat_sz ? dmax : cat_sz - 1), val);
        } else if (strcmp(kname, "APP_VER") == 0 && appver_out && appver_sz > 0) {
            snprintf(appver_out, appver_sz, "%.*s", (int)(dmax < appver_sz ? dmax : appver_sz - 1), val);
        } else if (strcmp(kname, "VERSION") == 0 && ver_out && ver_sz > 0) {
            snprintf(ver_out, ver_sz, "%.*s", (int)(dmax < ver_sz ? dmax : ver_sz - 1), val);
        }
    }
    return 0;
}

/* Proteksi universal Sony VSH: jangan pernah menimpa PARAM.SFO patch (mis. APP_VER 01.03)
 * dengan PARAM.SFO DLC berversi lebih rendah (mis. 01.00 / tanpa APP_VER) atau menimpa HG dengan GD! */
static int pkg_should_keep_existing_sfo(const char *dst_path, const uint8_t *new_buf, size_t new_len) {
    if (!dst_path || !new_buf || new_len < 20 || !fs_path_exists(dst_path)) return 0;
    size_t old_len = 0;
    uint8_t *old_buf = fs_read_small_file(dst_path, 128 * 1024, &old_len);
    if (!old_buf || old_len < 20) { free(old_buf); return 0; }

    char old_cat[16], old_av[16], old_ver[16];
    char new_cat[16], new_av[16], new_ver[16];
    int ok1 = pkg_sfo_parse_meta_buf(old_buf, old_len, old_cat, sizeof(old_cat), old_av, sizeof(old_av), old_ver, sizeof(old_ver));
    int ok2 = pkg_sfo_parse_meta_buf(new_buf, new_len, new_cat, sizeof(new_cat), new_av, sizeof(new_av), new_ver, sizeof(new_ver));
    free(old_buf);
    if (ok1 != 0 || ok2 != 0) return 0;

    /* 1) Jangan pernah ubah game utama XMB (HG) menjadi GameData (GD) karena DLC di folder yang sama */
    if (strcasecmp(old_cat, "HG") == 0 && strcasecmp(new_cat, "GD") == 0) return 1;

    /* 2) Pada kategori sama (mis. GD patch 01.03 vs GD DLC 01.00), pertahankan APP_VER/VERSION yang lebih tinggi */
    if (strcasecmp(old_cat, new_cat) == 0) {
        if (old_av[0] != '\0') {
            if (new_av[0] == '\0' || strcmp(old_av, new_av) > 0) return 1;
            if (strcmp(old_av, new_av) < 0) return 0;
        }
        if (old_ver[0] != '\0' && (new_ver[0] == '\0' || strcmp(old_ver, new_ver) > 0)) return 1;
    }
    return 0;
}

static int pkg_watermark_param_sfo(const char *sfo_path, const char *tag) {
    if (!sfo_path || !tag || !tag[0]) return -1;
    size_t sfo_len = 0;
    uint8_t *buf = fs_read_small_file(sfo_path, 128 * 1024, &sfo_len);
    if (!buf || sfo_len < 20) { free(buf); return -1; }
    if (buf[0] != 0x00 || buf[1] != 'P' || buf[2] != 'S' || buf[3] != 'F') {
        free(buf); return -1;
    }

    uint32_t key_tbl  = rd_le32(buf + 8);
    uint32_t data_tbl = rd_le32(buf + 12);
    uint32_t entries  = rd_le32(buf + 16);
    if (entries > 256 || (size_t)20 + (size_t)entries * 16 > sfo_len) {
        free(buf); return -1;
    }

    int modified = 0;
    for (uint32_t i = 0; i < entries; i++) {
        uint8_t *ent = buf + 20 + i * 16;
        uint16_t koff   = rd_le16(ent + 0);
        uint16_t dfmt   = rd_le16(ent + 2);
        uint32_t dmax   = rd_le32(ent + 8);
        uint32_t doff   = rd_le32(ent + 12);

        if ((size_t)key_tbl + koff >= sfo_len) continue;
        const char *kname = (const char *)(buf + key_tbl + koff);
        int is_title_key = (strcmp(kname, "TITLE") == 0) ||
                           (strncmp(kname, "TITLE_", 6) == 0 && kname[6] >= '0' && kname[6] <= '9');
        if (!is_title_key) continue;
        if (dfmt != 0x0204U || dmax < 8 || (size_t)data_tbl + doff + dmax > sfo_len) continue;

        char *val = (char *)(buf + data_tbl + doff);
        char cur[256];
        size_t clen = 0;
        while (clen < dmax - 1 && clen + 1 < sizeof(cur) && val[clen] != '\0') {
            cur[clen] = val[clen];
            clen++;
        }
        cur[clen] = '\0';
        while (clen > 0 && (cur[clen - 1] == ' ' || cur[clen - 1] == '\r' || cur[clen - 1] == '\n')) {
            cur[--clen] = '\0';
        }
        /* Hindari duplikasi jika key bahasa ini sudah ada [NS], lanjut cek key bahasa lain */
        if (strstr(cur, "[NS]") != NULL || strstr(cur, "[ns]") != NULL) {
            continue;
        }
        size_t tlen = strlen(tag);
        size_t max_base = (dmax - 1 > tlen) ? (dmax - 1 - tlen) : 0;
        if (clen > max_base) clen = max_base;
        cur[clen] = '\0';

        char updated[256];
        snprintf(updated, sizeof(updated), "%s%s", cur, tag);
        size_t ulen = strlen(updated);
        if (ulen >= dmax) ulen = dmax - 1;

        memset(val, 0, dmax);
        memcpy(val, updated, ulen);
        val[ulen] = '\0';
        wr_le32(ent + 4, (uint32_t)(ulen + 1)); /* data_len termasuk null terminator */
        modified = 1;
    }

    int rc = 0;
    if (modified) {
        PkgFile pf;
        if (pf_open_write(&pf, sfo_path) == 0) {
            rc = pf_write_all(&pf, buf, sfo_len);
            pf_close(&pf);
        } else {
            rc = -1;
        }
    }
    free(buf);
    return rc;
}

static int pkg_composite_one_pic1(const char *pic_path, const unsigned char *ov, int ow, int oh) {
#ifdef USE_STB_IMAGE
    size_t bg_sz = 0;
    unsigned char *bg_raw = fs_read_small_file(pic_path, 8 * 1024 * 1024, &bg_sz);
    if (!bg_raw || bg_sz < 64) { free(bg_raw); return -1; }
    int bw = 0, bh = 0, bc = 0;
    unsigned char *bg = stbi_load_from_memory(bg_raw, (int)bg_sz, &bw, &bh, &bc, 4);
    free(bg_raw);
    if (!bg || bw <= 0 || bh <= 0) { if (bg) stbi_image_free(bg); return -1; }

    for (int y = 0; y < bh; y++) {
        int oy = (bh == oh) ? y : (int)(((int64_t)y * oh) / bh);
        const unsigned char *ov_row = ov + ((size_t)oy * (size_t)ow * 4U);
        unsigned char *bg_row       = bg + ((size_t)y  * (size_t)bw * 4U);
        for (int x = 0; x < bw; x++) {
            int ox = (bw == ow) ? x : (int)(((int64_t)x * ow) / bw);
            const unsigned char *s = ov_row + (size_t)ox * 4U;
            unsigned int a = s[3];
            if (a == 0U) continue; /* Fast skip ~84% area tengah transparan! */
            unsigned char *d = bg_row + (size_t)x * 4U;
            if (a == 255U) {
                d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255;
            } else {
                unsigned int ia = 255U - a;
                d[0] = (unsigned char)((s[0] * a + d[0] * ia + 127U) / 255U);
                d[1] = (unsigned char)((s[1] * a + d[1] * ia + 127U) / 255U);
                d[2] = (unsigned char)((s[2] * a + d[2] * ia + 127U) / 255U);
                d[3] = 255;
            }
        }
    }

    stbi_write_png_compression_level = 4;
    int ok = stbi_write_png(pic_path, bw, bh, 4, bg, bw * 4);
    stbi_image_free(bg);
    return ok ? 0 : -1;
#else
    (void)pic_path; (void)ov; (void)ow; (void)oh;
    return 0;
#endif
}

static int pkg_watermark_pic1(const char *game_dir) {
#ifdef USE_STB_IMAGE
    if (!game_dir || !game_dir[0]) return -1;

    const char *ov_paths[2] = {
        "/dev_hdd0/game/NASIVA001/USRDIR/wm_overlay.png",
        "wm_overlay.png"
    };
    const char *ov_path = NULL;
    for (int i = 0; i < 2; i++) {
        if (fs_path_exists(ov_paths[i])) { ov_path = ov_paths[i]; break; }
    }
    if (!ov_path) return 0;

    size_t ov_sz = 0;
    unsigned char *ov_raw = fs_read_small_file(ov_path, 4 * 1024 * 1024, &ov_sz);
    if (!ov_raw || ov_sz < 64) { free(ov_raw); return -1; }

    /* Kumpulkan semua file PIC1.PNG dan PIC1_00.PNG..PIC1_19.PNG di folder game */
    FileEntry *ents = (FileEntry *)calloc(64, sizeof(FileEntry));
    int ecnt = ents ? fs_list_dir(game_dir, ents, 64) : 0;
    int pic_found = 0;

    int ow = 0, oh = 0, oc = 0;
    unsigned char *ov = NULL;
    for (int i = 0; i < ecnt; i++) {
        if (ents[i].is_dir) continue;
        const char *nm = ents[i].name;
        size_t nl = strlen(nm);
        if (nl < 8) continue;
        if (strncasecmp(nm, "PIC1", 4) != 0) continue;
        if (strcasecmp(nm + nl - 4, ".PNG") != 0) continue;
        /* Cocokkan PIC1.PNG atau PIC1_XX.PNG (multi-bahasa seperti Sonic 4) */
        if (!(nm[4] == '.' || nm[4] == '_')) continue;

        if (!ov) {
            ov = stbi_load_from_memory(ov_raw, (int)ov_sz, &ow, &oh, &oc, 4);
            if (!ov || ow <= 0 || oh <= 0) break;
        }
        char ppath[MAX_PATH_LEN];
        snprintf(ppath, sizeof(ppath), "%s/%s", game_dir, nm);
        pkg_composite_one_pic1(ppath, ov, ow, oh);
        pic_found++;
    }
    free(ents);
    if (ov) stbi_image_free(ov);

    /* Jika game sama sekali tidak punya PIC1*.PNG (mis. Sonic 4 Ep 1), salin wm_overlay.png sebagai PIC1.PNG */
    if (pic_found == 0) {
        char ppath[MAX_PATH_LEN];
        snprintf(ppath, sizeof(ppath), "%s/PIC1.PNG", game_dir);
        PkgFile pf;
        if (pf_open_write(&pf, ppath) == 0) {
            pf_write_all(&pf, ov_raw, ov_sz);
            pf_close(&pf);
        }
    }
    free(ov_raw);
    return 0;
#else
    (void)game_dir;
    return 0;
#endif
}

static uint16_t pkg_sfo_ver_to_bcd(const char *ver_str) {
    if (!ver_str || !ver_str[0]) return 0x0100U;
    int maj = 0, min = 0;
    const char *dot = strchr(ver_str, '.');
    if (dot) {
        maj = atoi(ver_str);
        min = atoi(dot + 1);
    } else {
        maj = atoi(ver_str);
    }
    if (maj < 0) maj = 0;
    if (maj > 99) maj = 99;
    if (min < 0) min = 0;
    if (min > 99) min = 99;
    return (uint16_t)((((maj / 10) & 0xF) << 12) | (((maj % 10) & 0xF) << 8) |
                      (((min / 10) & 0xF) << 4)  | ((min % 10) & 0xF));
}

static int pkg_build_micro_pkg_ex(const char *content_id, const char *install_dir,
                                  const char *game_dir, const char *out_pkg_path,
                                  uint32_t content_type) {
    if (!content_id || !content_id[0] || !game_dir || !out_pkg_path) return -1;

    char sfo_path[MAX_PATH_LEN], icon_path[MAX_PATH_LEN], lic_path[MAX_PATH_LEN];
    snprintf(sfo_path,  sizeof(sfo_path),  "%s/PARAM.SFO", game_dir);
    snprintf(icon_path, sizeof(icon_path), "%s/ICON0.PNG", game_dir);
    snprintf(lic_path,  sizeof(lic_path),  "%s/LICDIR/LIC.EDAT", game_dir);

    size_t sfo_len = 0, icon_len = 0, lic_len = 0;
    unsigned char *sfo_buf = fs_read_small_file(sfo_path, 128 * 1024, &sfo_len);
    if (!sfo_buf || sfo_len < 32) { free(sfo_buf); return -1; }
    unsigned char *icon_buf = fs_read_small_file(icon_path, 256 * 1024, &icon_len);
    /* PENTING untuk CFW2OFW (PES Gembox/Bitbox/Potato Patch):
     * Sertakan LICDIR/LIC.EDAT (~65 KB) agar XMB installer tidak menghapus lisensi dan mencegah error 80010006! */
    unsigned char *lic_buf  = fs_read_small_file(lic_path,  512 * 1024, &lic_len);

    int item_cnt = 0;
    const char    *names[4];
    unsigned char *datas[4];
    size_t         lens[4];
    uint32_t       flags[4];

    names[item_cnt] = "PARAM.SFO"; datas[item_cnt] = sfo_buf;  lens[item_cnt] = sfo_len;  flags[item_cnt] = 0x80000003U; item_cnt++;
    if (icon_buf && icon_len > 0) {
        names[item_cnt] = "ICON0.PNG"; datas[item_cnt] = icon_buf; lens[item_cnt] = icon_len; flags[item_cnt] = 0x80000003U; item_cnt++;
    }
    if (lic_buf && lic_len > 0) {
        names[item_cnt] = "LICDIR";          datas[item_cnt] = NULL;    lens[item_cnt] = 0;       flags[item_cnt] = 0x80000004U; item_cnt++;
        names[item_cnt] = "LICDIR/LIC.EDAT"; datas[item_cnt] = lic_buf; lens[item_cnt] = lic_len; flags[item_cnt] = 0x80000003U; item_cnt++;
    }

    /* Align each entry & payload to 16 bytes inside data section */
    uint32_t table_sz = (uint32_t)item_cnt * 32U;
    uint32_t cur_off = table_sz;
    uint32_t name_off[4], name_sz[4], data_off[4];
    for (int i = 0; i < item_cnt; i++) {
        name_off[i] = cur_off;
        name_sz[i]  = (uint32_t)strlen(names[i]);
        cur_off = (cur_off + name_sz[i] + 15U) & ~15U;
    }
    uint32_t desc_len = cur_off;
    for (int i = 0; i < item_cnt; i++) {
        data_off[i] = cur_off;
        if (lens[i] > 0) cur_off = (cur_off + (uint32_t)lens[i] + 15U) & ~15U;
    }
    uint32_t enc_data_sz = cur_off;

    /* Cek apakah perlu TLV Tag 0x0A (InstallDirectory resmi PS3: 40 byte = 8 byte 0x00 + string 32 byte, mis. BLJM61357_DATAPACK) */
    int need_idir_tag = 0;
    uint32_t idir_val_sz = 0;
    if (install_dir && install_dir[0]) {
        char cid_tid[16] = "";
        if (strlen(content_id) >= 16 && content_id[6] == '-') {
            memcpy(cid_tid, content_id + 7, 9);
            cid_tid[9] = '\0';
        }
        if (strcasecmp(install_dir, cid_tid) != 0) {
            size_t ilen = strlen(install_dir);
            if (ilen >= 4 && ilen <= 31) {
                need_idir_tag = 1;
                idir_val_sz = 40U; /* 8 (tag+len) + 40 (8 zero + 32 str) = 48 byte (0x30, 16-byte aligned!) */
            }
        }
    }
    const uint32_t meta_cnt   = need_idir_tag ? 6U : 5U;
    const uint32_t meta_sz    = 0x40U + (need_idir_tag ? (8U + idir_val_sz) : 0U);
    const uint32_t data_start = 0xC0U + meta_sz + 0x40U;
    const uint32_t total_sz   = data_start + enc_data_sz + 0x60U;

    uint8_t *pkg = (uint8_t *)calloc(1, total_sz);
    if (!pkg) { free(sfo_buf); free(icon_buf); free(lic_buf); return -1; }

    /* 1) Populate Header (0x00..0x7F) dengan contentID/QADigest/KLicensee masih nol untuk QA_Digest */
    pkg[0] = 0x7F; pkg[1] = 'P'; pkg[2] = 'K'; pkg[3] = 'G';
    wr_be32(pkg + 0x04, 0x00000001U);  /* PS3 Debug PKG */
    wr_be32(pkg + 0x08, 0x000000C0U);  /* pkgInfoOff */
    wr_be32(pkg + 0x0C, meta_cnt);     /* meta count = 5 atau 6 (+InstallDirectory) */
    wr_be32(pkg + 0x10, meta_sz + 0x40U); /* headSize/pkgInfoSize = data_start - 0xC0 (0x80 utk 5 tag, 0xB0 utk 6 tag + Tag 0x0A) */
    wr_be32(pkg + 0x14, (uint32_t)item_cnt);
    wr_be64(pkg + 0x18, (uint64_t)total_sz);
    wr_be64(pkg + 0x20, (uint64_t)data_start);
    wr_be64(pkg + 0x28, (uint64_t)enc_data_sz);

    /* 2) Populate plaintext data section (item table + names + file payloads) */
    uint8_t *dsec = pkg + data_start;
    for (int i = 0; i < item_cnt; i++) {
        uint8_t *ent = dsec + i * 32;
        wr_be32(ent + 0x00, name_off[i]);
        wr_be32(ent + 0x04, name_sz[i]);
        wr_be64(ent + 0x08, (uint64_t)data_off[i]);
        wr_be64(ent + 0x10, (uint64_t)lens[i]);
        wr_be32(ent + 0x18, flags[i]);
        memcpy(dsec + name_off[i], names[i], name_sz[i]);
        if (datas[i] && lens[i] > 0) memcpy(dsec + data_off[i], datas[i], lens[i]);
    }

    /* 3) Hitung QA_Digest sesuai pkg.py: SHA1(file_datas + header_0x80 + file_desc_table) */
    mbedtls_sha1_context qa_ctx;
    mbedtls_sha1_init(&qa_ctx);
    mbedtls_sha1_starts_ret(&qa_ctx);
    for (int i = 0; i < item_cnt; i++) {
        if (datas[i] && lens[i] > 0) mbedtls_sha1_update_ret(&qa_ctx, datas[i], lens[i]);
    }
    mbedtls_sha1_update_ret(&qa_ctx, pkg, 0x80U);
    mbedtls_sha1_update_ret(&qa_ctx, dsec, desc_len);
    uint8_t qa_sha[20];
    mbedtls_sha1_finish_ret(&qa_ctx, qa_sha);
    mbedtls_sha1_free(&qa_ctx);

    /* 4) Isi ContentID (0x30), QADigest (0x60), dan KLicensee (0x70 = crypt(QA, 0xFFFFFFFFFFFFFFFF, zeros)) */
    snprintf((char *)(pkg + 0x30), 37, "%.36s", content_id);
    memcpy(pkg + 0x60, qa_sha, 16);
    memset(pkg + 0x70, 0, 16);
    dbg_crypt_buf(pkg + 0x60, 0xFFFFFFFFFFFFFFFFULL, pkg + 0x70, 16);

    /* Deteksi APP_VER dari PARAM.SFO utk DiscGamePatch (CFW2OFW 2PATCH seperti BLES00228 v01.03):
     * Jika GameData memiliki APP_VER > 01.00 atau USRDIR/EBOOT.BIN, set Tag 0x03 = 0x10 (Patch+NotOverWrite)
     * dan Tag 0x05 packageVersion = BCD(APP_VER) agar VSH mendaftarkan Version 1.03 (bukan '-') di Game Data Utility! */
    char sfo_cat[16] = "", sfo_av[16] = "", sfo_ver[16] = "";
    pkg_sfo_parse_meta_buf(sfo_buf, sfo_len, sfo_cat, sizeof(sfo_cat), sfo_av, sizeof(sfo_av), sfo_ver, sizeof(sfo_ver));
    uint16_t pkg_ver_bcd = pkg_sfo_ver_to_bcd(sfo_av[0] ? sfo_av : sfo_ver);
    uint32_t pkg_type_flags = 0x00U; /* 0x00 = NotOverWrite utk GameExec & GameData biasa agar USRDIR aman */
    if (content_type == 4U) {
        char eboot_chk[MAX_PATH_LEN];
        snprintf(eboot_chk, sizeof(eboot_chk), "%s/USRDIR/EBOOT.BIN", game_dir);
        int has_patch_ver = (sfo_av[0] && strcmp(sfo_av, "01.00") > 0) || fs_path_exists(eboot_chk);
        if (has_patch_ver) {
            pkg_type_flags = 0x10U; /* 0x10 = DiscGamePatch + NotOverWrite (daftarkan Version 1.xx di XMB tanpa hapus USRDIR!) */
        }
    }

    /* 5) Populate MetaHeader (0xC0..0xFF, 0x40 bytes) */
    uint8_t *meta = pkg + 0xC0;
    wr_be32(meta + 0x00, 1U);
    wr_be32(meta + 0x04, 4U);
    wr_be32(meta + 0x08, 3U);          /* drmType = 3 (Free) */
    wr_be32(meta + 0x0C, 2U);
    wr_be32(meta + 0x10, 4U);
    wr_be32(meta + 0x14, content_type);/* 5=GameExec (HG -> ikon XMB), 4=GameData (GD -> Data Pack/Patch) */
    wr_be32(meta + 0x18, 3U);
    wr_be32(meta + 0x1C, 4U);
    wr_be32(meta + 0x20, pkg_type_flags);
    wr_be32(meta + 0x24, 4U);
    wr_be32(meta + 0x28, 8U);
    wr_be16(meta + 0x2C, 0U);          /* secondaryVersion */
    wr_be16(meta + 0x2E, 0U);
    wr_be32(meta + 0x30, enc_data_sz); /* dataSize */
    wr_be32(meta + 0x34, 5U);
    wr_be32(meta + 0x38, 4U);
    wr_be16(meta + 0x3C, 0x1061U);     /* packagedBy */
    wr_be16(meta + 0x3E, pkg_ver_bcd); /* packageVersion BCD (mis. 0x0103 utk v01.03) */

    if (need_idir_tag) {
        wr_be32(meta + 0x40, 10U);          /* Tag 0x0A = InstallDirectory resmi PS3 */
        wr_be32(meta + 0x44, idir_val_sz);  /* 40 byte: 8 byte nol (reserved) + 32 byte string */
        memset(meta + 0x48, 0, idir_val_sz);
        memcpy(meta + 0x48 + 8, install_dir, strlen(install_dir));
    }

    /* 6) Hitung headerSHA (0x80..0x8F) & metaBlockSHA (0xC0+meta_sz) serta padding terenkripsi */
    uint8_t *meta_sha_ptr = pkg + 0xC0U + meta_sz;
    uint8_t h_sha[20], m_sha[20];
    mbedtls_sha1_ret(pkg,  0x80U,   h_sha);
    mbedtls_sha1_ret(meta, meta_sz, m_sha);
    memcpy(pkg + 0x80,  h_sha + 3, 16);
    memcpy(meta_sha_ptr, m_sha + 3, 16);

    uint8_t m_pad[0x30], h_pad[0x30];
    memset(m_pad, 0, sizeof(m_pad));
    dbg_crypt_buf(meta_sha_ptr, 0ULL, m_pad, sizeof(m_pad));
    memcpy(h_pad, m_pad, sizeof(h_pad));
    dbg_crypt_buf(pkg + 0x80,  0ULL, h_pad, sizeof(h_pad));
    memcpy(pkg + 0x90,        h_pad, sizeof(h_pad));
    memcpy(meta_sha_ptr + 16, m_pad, sizeof(m_pad));

    /* 7) Enkripsi data section (0x140..) dengan Debug SHA-1 CTR */
    PkgCipher c;
    pkg_cipher_init(&c, 0, pkg + 0x60, pkg + 0x70);
    pkg_cipher_xor(&c, 0, dsec, enc_data_sz);

    char last_d[MAX_PATH_LEN] = "";
    ensure_parent_dir(out_pkg_path, last_d, sizeof(last_d));

    PkgFile pf;
    int rc = -1;
    if (pf_open_write(&pf, out_pkg_path) == 0) {
        rc = pf_write_all(&pf, pkg, total_sz);
        pf_close(&pf);
    }

    free(pkg);
    free(sfo_buf);
    free(icon_buf);
    free(lic_buf);
    return rc;
}

int pkg_build_micro_pkg(const char *content_id, const char *game_dir, const char *out_pkg_path) {
    return pkg_build_micro_pkg_ex(content_id, NULL, game_dir, out_pkg_path, 5U);
}

/* Baca ContentType (Tag 0x02) & InstallDirectory (Tag 0x0A/0x0E prioritas utama, fallback Tag 0x06)
 * dari MetaHeader PKG. Jangan berhenti di Tag 0x06 agar Tag 0x0A/0x0E (override InstallDirectory) selalu terbaca! */
static int pkg_read_meta_info(PkgFile *pf, uint32_t pkg_info_off, uint32_t meta_count,
                              uint64_t data_off, char *out_dir, size_t out_len,
                              uint32_t *content_type_out) {
    if (content_type_out) *content_type_out = 5U;
    if (out_dir && out_len > 0) out_dir[0] = '\0';
    if (!pf || meta_count == 0 || meta_count > 32) return -1;
    if (pkg_info_off < 0x80U || (uint64_t)pkg_info_off >= data_off) return -1;
    uint64_t avail = data_off - (uint64_t)pkg_info_off;
    if (avail < 16ULL) return -1;
    size_t rlen = (avail > 2048ULL) ? 2048U : (size_t)avail;
    uint8_t mbuf[2048];
    if (pf_seek(pf, (uint64_t)pkg_info_off) != 0) return -1;
    ssize_t nr = pf_read_exact(pf, mbuf, rlen);
    if (nr < 16) return -1;

    char tag6_dir[64] = "";
    char idir_ovr[64] = "";
    size_t pos = 0;
    for (uint32_t i = 0; i < meta_count && pos + 8U <= (size_t)nr; i++) {
        uint32_t mtype = rd_be32(mbuf + pos);
        uint32_t msize = rd_be32(mbuf + pos + 4);
        pos += 8U;
        if (msize > (size_t)nr - pos) break;
        if (mtype == 2U && msize == 4U && content_type_out) {
            *content_type_out = rd_be32(mbuf + pos);
        } else if ((mtype == 6U || mtype == 10U || mtype == 14U) && msize >= 4U && msize <= 64U) {
            /* Tag 0x0A resmi PS3 diawali 8 byte 0x00 sebelum nama folder ASCII (mis. NPSM20926 / BLJM61357_DATAPACK)! */
            size_t soff = 0;
            while (soff < msize && mbuf[pos + soff] == 0) soff++;
            char cand[64];
            size_t clen = 0;
            while (soff + clen < msize && clen + 1 < sizeof(cand) && mbuf[pos + soff + clen] != 0) {
                cand[clen] = (char)mbuf[pos + soff + clen];
                clen++;
            }
            cand[clen] = '\0';
            int valid = (clen >= 4 && clen <= 48);
            for (size_t c = 0; c < clen && valid; c++) {
                unsigned char ch = (unsigned char)cand[c];
                if (!(isalnum(ch) || ch == '_' || ch == '-')) valid = 0;
            }
            if (valid) {
                if (mtype == 10U || mtype == 14U) {
                    snprintf(idir_ovr, sizeof(idir_ovr), "%s", cand);
                } else if (!tag6_dir[0]) {
                    snprintf(tag6_dir, sizeof(tag6_dir), "%s", cand);
                }
            }
        }
        pos += msize;
    }

    const char *chosen = idir_ovr[0] ? idir_ovr : tag6_dir;
    if (chosen[0] && out_dir && out_len > 0) {
        snprintf(out_dir, out_len, "%s", chosen);
        return 0;
    }
    return -1;
}

/* =========================================================================
 * Main Direct Streaming PKG Queue Installer
 * ========================================================================= */
typedef struct {
    uint32_t name_off;
    uint32_t name_sz;
    uint64_t data_off;
    uint64_t data_sz;
    uint32_t type;
} PkgItem;

static int read_pkg_header_size(const char *path, uint64_t *data_sz_out, uint32_t *item_cnt_out) {
    PkgFile pf;
    if (pf_open_read(&pf, path) != 0) return -1;
    uint8_t hdr[0xC0];
    ssize_t nr = pf_read_exact(&pf, hdr, sizeof(hdr));
    pf_close(&pf);
    if (nr < (ssize_t)sizeof(hdr)) return -1;
    if (hdr[0] != 0x7F || hdr[1] != 'P' || hdr[2] != 'K' || hdr[3] != 'G') return -1;
    if (item_cnt_out) *item_cnt_out = rd_be32(hdr + 0x14);
    if (data_sz_out)  *data_sz_out  = rd_be64(hdr + 0x28);
    return 0;
}

#define PKG_RING_SLOTS 6
#define PKG_CHUNK_SIZE (2 * 1024 * 1024) /* 6 x 2 MB = 12 MB ring buffer: 3-stage zero-copy DMA pipeline USB Read || AltiVec Decrypt || HDD0 Write */

#ifdef __lv2ppu__
#define PKG_WR_CMD_WRITE 1ULL
#define PKG_WR_CMD_EXIT  2ULL
#define PKG_RD_CMD_FILE  1ULL
#define PKG_RD_CMD_EXIT  2ULL
#define PKG_DEC_CMD_DATA 1ULL
#define PKG_DEC_CMD_EOF  2ULL

typedef struct {
    PkgFile           *volatile f_out;
    uint8_t           *buf[PKG_RING_SLOTS];
    uint64_t           slot_rel[PKG_RING_SLOTS];
    sys_event_queue_t  q_write;
    sys_event_port_t   p_write;
    sys_event_queue_t  q_free;
    sys_event_port_t   p_free;
    volatile int       err;
} PkgAsyncWriteCtx;

typedef struct {
    PkgFile           *volatile f_in;
    PkgAsyncWriteCtx  *wctx;
    size_t             buf_sz;
    uint64_t           start_rel;
    uint64_t           start_abs;
    uint64_t           total_bytes;
    uint64_t           bytes_read;
    sys_event_queue_t  q_job;
    sys_event_port_t   p_job;
    sys_event_queue_t  q_dec;
    sys_event_port_t   p_dec;
    volatile int       cancel;
    volatile int       err;
} PkgAsyncReadCtx;

/* =========================================================================
 * Helper Thread Dekripsi Paralel (Memanfaatkan SMT 2-Thread Cell PPU!)
 * Membelah buffer >= 64KB menjadi 2 bagian agar 2 hardware thread PPU mendekripsi paralel.
 * ========================================================================= */
typedef struct {
    sys_event_queue_t q_req;
    sys_event_queue_t q_done;
    sys_event_port_t  p_req;
    sys_event_port_t  p_done;
    const PkgCipher  *cipher;
    uint64_t          rel_off;
    uint8_t          *buf;
    size_t            len;
    int               ready;
} PkgCryptoWorker;

static void pkg_crypto_thread(void *arg) {
    PkgCryptoWorker *cw = (PkgCryptoWorker *)arg;
    sys_event_t ev;
    while (1) {
        if (sysEventQueueReceive(cw->q_req, &ev, 0) != 0) break;
        if (ev.data_1 == 0) break; /* Quit */
        pkg_cipher_xor(cw->cipher, cw->rel_off, cw->buf, cw->len);
        sysEventPortSend(cw->p_done, 1, 0, 0);
    }
    sysThreadExit(0);
}

static void pkg_cipher_xor_mt(PkgCryptoWorker *cw, const PkgCipher *c, uint64_t rel_off, uint8_t *buf, size_t len) {
    if (!cw || !cw->ready || len < (64U * 1024U)) {
        pkg_cipher_xor(c, rel_off, buf, len);
        return;
    }
    size_t half = (len >> 1) & ~(size_t)15U;
    cw->cipher  = c;
    cw->rel_off = rel_off + (uint64_t)half;
    cw->buf     = buf + half;
    cw->len     = len - half;
    __sync_synchronize();
    sysEventPortSend(cw->p_req, 1, 0, 0);
    pkg_cipher_xor(c, rel_off, buf, half);
    sys_event_t dev;
    sysEventQueueReceive(cw->q_done, &dev, 0);
}

static void pkg_writer_thread(void *arg) {
    PkgAsyncWriteCtx *ctx = (PkgAsyncWriteCtx *)arg;
    sys_event_t ev;
    for (;;) {
        if (sysEventQueueReceive(ctx->q_write, &ev, 0) != 0) break;
        if (ev.data_1 == PKG_WR_CMD_EXIT) break;
        if (ev.data_1 == PKG_WR_CMD_WRITE) {
            int slot = (int)ev.data_2;
            size_t len = (size_t)ev.data_3;
            if (!ctx->err && ctx->f_out && len > 0) {
                if (pf_write_all(ctx->f_out, ctx->buf[slot], len) != 0) {
                    ctx->err = -4;
                }
            }
            sysEventPortSend(ctx->p_free, (u64)slot, 0, 0);
        }
    }
    sysThreadExit(0);
}

static void pkg_reader_thread(void *arg) {
    PkgAsyncReadCtx *rctx = (PkgAsyncReadCtx *)arg;
    sys_event_t jev;
    for (;;) {
        if (sysEventQueueReceive(rctx->q_job, &jev, 0) != 0) break;
        if (jev.data_1 == PKG_RD_CMD_EXIT) break;
        if (jev.data_1 == PKG_RD_CMD_FILE) {
            uint64_t rem = rctx->total_bytes;
            uint64_t cur_rel = rctx->start_rel;
            uint64_t cur_abs = rctx->start_abs;
            rctx->bytes_read = 0;
            rctx->err = 0;
            while (rem > 0 && !rctx->cancel && !rctx->wctx->err) {
                sys_event_t fev;
                if (sysEventQueueReceive(rctx->wctx->q_free, &fev, 0) != 0) {
                    rctx->err = -3;
                    break;
                }
                int slot = (int)fev.data_1;
                if (rctx->cancel || rctx->wctx->err) {
                    sysEventPortSend(rctx->wctx->p_free, (u64)slot, 0, 0);
                    break;
                }
                size_t want = (rem > (uint64_t)rctx->buf_sz) ? rctx->buf_sz : (size_t)rem;
                /* KUNCI ZERO-COPY DMA 21+ MB/s:
                 * Offset file di dalam .PKG sering tidak kelipatan 512/4096 byte.
                 * Baca awalan kecil (16..4080 byte) di chunk pertama supaya semua chunk 2 MB
                 * berikutnya 100% sejajar klaster 4 KB & sektor 512 B (zero malloc/memcpy di NTFS-RO!). */
                uint64_t misalign = cur_abs & 4095ULL;
                if (misalign != 0 && rem > 4096ULL) {
                    size_t prefix = (size_t)(4096ULL - misalign);
                    if (prefix < want) want = prefix;
                } else if (want > 4096U && (want & 511U) != 0) {
                    /* Potong ekor < 512 byte ke iterasi terakhir agar badan besar tetap zero-copy DMA */
                    want &= ~(size_t)511U;
                }
                ssize_t nr = pf_read_exact(rctx->f_in, rctx->wctx->buf[slot], want);
                if (nr <= 0) {
                    sysEventPortSend(rctx->wctx->p_free, (u64)slot, 0, 0);
                    rctx->err = -2;
                    break;
                }
                rctx->wctx->slot_rel[slot] = cur_rel;
                cur_rel          += (uint64_t)nr;
                cur_abs          += (uint64_t)nr;
                rem              -= (uint64_t)nr;
                rctx->bytes_read += (uint64_t)nr;
                sysEventPortSend(rctx->p_dec, PKG_DEC_CMD_DATA, (u64)slot, (u64)nr);
            }
            sysEventPortSend(rctx->p_dec, PKG_DEC_CMD_EOF, (u64)(rctx->err ? 1ULL : 0ULL), 0);
        }
    }
    sysThreadExit(0);
}
#endif

static void pkg_clean_game_name(const char *raw_name, const char *hdd_root, const char *title_id,
                                char *out, size_t out_len) {
    /* 1) Utamakan judul resmi dari PARAM.SFO jika sudah terekstrak */
    if (hdd_root && title_id && title_id[0]) {
        char sfo_p[MAX_PATH_LEN], ttl[128] = "", tid[16] = "", cat[8] = "";
        snprintf(sfo_p, sizeof(sfo_p), "%s/game/%s/PARAM.SFO", hdd_root, title_id);
        if (fs_read_param_sfo(sfo_p, ttl, sizeof(ttl), tid, sizeof(tid), cat, sizeof(cat)) == 0 && ttl[0]) {
            /* Ganti newline pada judul SFO (mis. "Sonic\nRacing") menjadi spasi */
            size_t j = 0;
            for (size_t i = 0; ttl[i] && j + 1 < out_len; i++) {
                char c = (ttl[i] == '\n' || ttl[i] == '\r') ? ' ' : ttl[i];
                if (c == ' ' && j > 0 && out[j - 1] == ' ') continue;
                out[j++] = c;
            }
            out[j] = '\0';
            if (out[0]) return;
        }
    }
    /* 2) Fallback: bersihkan ekstensi .pkg dan akhiran Part1/Part 1/_Part1 */
    snprintf(out, out_len, "%s", raw_name ? raw_name : "");
    size_t len = strlen(out);
    if (len > 4 && strcasecmp(out + len - 4, ".pkg") == 0) {
        out[len - 4] = '\0';
        len -= 4;
    }
    /* Potong akhiran seperti " Part1", " Part 01", "_Part2", "-part3", "(Part 1)" */
    for (size_t i = len; i > 0; i--) {
        if (i + 4 <= len && strncasecmp(out + i - 1, "part", 4) == 0) {
            size_t cut = i - 1;
            while (cut > 0 && (out[cut - 1] == ' ' || out[cut - 1] == '_' || out[cut - 1] == '-' || out[cut - 1] == '(' || out[cut - 1] == '[')) {
                cut--;
            }
            if (cut >= 3) {
                out[cut] = '\0';
            }
            break;
        }
    }
}

static void pkg_extract_base_group(const char *raw_name, char *out, size_t out_len, int *has_part_out) {
    if (has_part_out) *has_part_out = 0;
    snprintf(out, out_len, "%s", raw_name ? raw_name : "");
    size_t len = strlen(out);
    if (len > 4 && strcasecmp(out + len - 4, ".pkg") == 0) {
        out[len - 4] = '\0';
        len -= 4;
    }
    for (size_t i = 0; i + 4 < len; i++) {
        if (strncasecmp(out + i, "part", 4) == 0) {
            int sep_ok = (i == 0 || out[i - 1] == ' ' || out[i - 1] == '_' || out[i - 1] == '-' ||
                          out[i - 1] == '(' || out[i - 1] == '[');
            size_t j = i + 4;
            while (j < len && (out[j] == ' ' || out[j] == '_' || out[j] == '-')) j++;
            if (sep_ok && j < len && out[j] >= '0' && out[j] <= '9') {
                size_t cut = i;
                while (cut > 0 && (out[cut - 1] == ' ' || out[cut - 1] == '_' || out[cut - 1] == '-' ||
                                   out[cut - 1] == '(' || out[cut - 1] == '[')) {
                    cut--;
                }
                if (cut >= 3) {
                    out[cut] = '\0';
                    if (has_part_out) *has_part_out = 1;
                }
                break;
            }
        }
    }
}

static void pkg_summary_add_or_merge(PkgInstallSummary *sum, const PkgInstallResultItem *res, const char *hdd_root) {
    if (!sum || !res) return;
    char base_grp[128] = "";
    int has_part = 0;
    pkg_extract_base_group(res->name, base_grp, sizeof(base_grp), &has_part);

    int idx = -1;
    int matched_by_group = 0;
    /* 1) Cocokkan berdasarkan Title ID yang sama */
    if (res->title_id[0]) {
        for (int i = 0; i < sum->count; i++) {
            if (sum->items[i].title_id[0] && strcasecmp(sum->items[i].title_id, res->title_id) == 0) {
                idx = i;
                break;
            }
        }
    }
    /* 2) Jika multi-part CFW2OFW (mis. GEMBOX PATCH SUMMER 27 PART1..PART8 REV1) beda Title ID,
     *    gabungkan tetap jadi 1 game berdasarkan nama dasar file! */
    if (idx < 0 && has_part && base_grp[0]) {
        for (int i = 0; i < sum->count; i++) {
            if (sum->items[i].base_group[0] && strcasecmp(sum->items[i].base_group, base_grp) == 0) {
                idx = i;
                matched_by_group = 1;
                break;
            }
        }
    }

    if (idx >= 0) {
        PkgInstallResultItem *dst = &sum->items[idx];
        dst->size_bytes  += res->size_bytes;
        dst->elapsed_sec += res->elapsed_sec;
        dst->parts_count += 1;
        if (matched_by_group) dst->multi_tid = 1;
        if (!res->ok) {
            dst->ok = 0;
            if (!dst->err_msg[0] && res->err_msg[0]) {
                snprintf(dst->err_msg, sizeof(dst->err_msg), "%s", res->err_msg);
            }
        }
        if (dst->multi_tid && dst->base_group[0]) {
            snprintf(dst->name, sizeof(dst->name), "%s", dst->base_group);
        } else {
            pkg_clean_game_name(dst->name, hdd_root, dst->title_id, dst->name, sizeof(dst->name));
        }
    } else if (sum->count < MAX_PKG_QUEUE) {
        PkgInstallResultItem item = *res;
        item.parts_count = 1;
        item.multi_tid   = 0;
        snprintf(item.base_group, sizeof(item.base_group), "%s", has_part ? base_grp : "");
        if (has_part && base_grp[0]) {
            /* Untuk file standalone REV (mis. PART8 REV2.pkg tunggal), simpan nama file bersih tanpa .pkg dulu;
             * jika nanti ada part lain bergabung, multi_tid akan menampilkan base_group (GEMBOX PATCH SUMMER 27). */
            pkg_clean_game_name(res->name, hdd_root, res->title_id, item.name, sizeof(item.name));
        } else {
            pkg_clean_game_name(res->name, hdd_root, res->title_id, item.name, sizeof(item.name));
        }
        sum->items[sum->count++] = item;
    }
    sum->ok_count = 0;
    sum->fail_count = 0;
    for (int i = 0; i < sum->count; i++) {
        if (sum->items[i].ok) sum->ok_count++;
        else                  sum->fail_count++;
    }
}

int pkg_install_queue_direct(const char pkg_paths[][MAX_PATH_LEN],
                             const char pkg_names[][256],
                             int pkg_count,
                             const char *hdd_root,
                             PkgProgressCallback on_progress,
                             PkgCancelCallback check_cancel,
                             void *userdata,
                             PkgInstallSummary *summary_out) {
    if (!pkg_paths || !pkg_names || pkg_count <= 0 || !hdd_root) return -1;
    if (pkg_count > MAX_PKG_QUEUE) pkg_count = MAX_PKG_QUEUE;
    if (summary_out) memset(summary_out, 0, sizeof(*summary_out));

    /* Pre-scan total data bytes & file count across all PKGs for weighted ETA (anti-melenceng di ribuan file kecil!) */
    uint64_t pkg_sizes[MAX_PKG_QUEUE];
    uint64_t queue_total = 0;
    uint64_t queue_total_items = 0;
    uint64_t queue_done_items  = 0;
    const double PER_FILE_WORK = 384.0 * 1024.0; /* ~18-20ms overhead open/create/close per file di HDD0 PS3 */
    for (int i = 0; i < pkg_count; i++) {
        pkg_sizes[i] = 0;
        uint32_t icnt = 0;
        if (read_pkg_header_size(pkg_paths[i], &pkg_sizes[i], &icnt) == 0) {
            queue_total       += pkg_sizes[i];
            queue_total_items += (uint64_t)icnt;
        }
    }

    size_t buf_sz = PKG_CHUNK_SIZE;
    uint8_t *ring[PKG_RING_SLOTS];
    memset(ring, 0, sizeof(ring));
    int ring_ok = 1;
    for (int r = 0; r < PKG_RING_SLOTS; r++) {
        ring[r] = (uint8_t *)memalign(64, buf_sz);
        if (!ring[r]) { ring_ok = 0; break; }
    }
    if (!ring_ok) {
        for (int r = 0; r < PKG_RING_SLOTS; r++) { free(ring[r]); ring[r] = NULL; }
        buf_sz = 1024 * 1024;
        ring_ok = 1;
        for (int r = 0; r < PKG_RING_SLOTS; r++) {
            ring[r] = (uint8_t *)memalign(64, buf_sz);
            if (!ring[r]) { ring_ok = 0; break; }
        }
    }
    if (!ring_ok) {
        for (int r = 0; r < PKG_RING_SLOTS; r++) { free(ring[r]); ring[r] = NULL; }
        buf_sz = 256 * 1024;
        ring[0] = (uint8_t *)memalign(64, buf_sz);
        if (!ring[0]) return -1;
    }
    uint8_t *io_buf = ring[0];

#ifdef __lv2ppu__
    PkgAsyncWriteCtx wctx;
    memset(&wctx, 0, sizeof(wctx));
    sys_ppu_thread_t wtid = 0;
    PkgAsyncReadCtx rctx;
    memset(&rctx, 0, sizeof(rctx));
    sys_ppu_thread_t rtid = 0;
    int reader_ready = 0;
    PkgCryptoWorker cwork;
    memset(&cwork, 0, sizeof(cwork));
    sys_ppu_thread_t cthr = 0;
    {
        sys_event_queue_attr_t cattr_r = { SYS_EVENT_QUEUE_FIFO, SYS_EVENT_QUEUE_PPU, "PkgCrR" };
        sys_event_queue_attr_t cattr_d = { SYS_EVENT_QUEUE_FIFO, SYS_EVENT_QUEUE_PPU, "PkgCrD" };
        if (sysEventQueueCreate(&cwork.q_req,  &cattr_r, SYS_EVENT_QUEUE_KEY_LOCAL, 4) == 0 &&
            sysEventQueueCreate(&cwork.q_done, &cattr_d, SYS_EVENT_QUEUE_KEY_LOCAL, 4) == 0 &&
            sysEventPortCreate(&cwork.p_req,  SYS_EVENT_PORT_LOCAL, SYS_EVENT_PORT_NO_NAME) == 0 &&
            sysEventPortCreate(&cwork.p_done, SYS_EVENT_PORT_LOCAL, SYS_EVENT_PORT_NO_NAME) == 0 &&
            sysEventPortConnectLocal(cwork.p_req,  cwork.q_req)  == 0 &&
            sysEventPortConnectLocal(cwork.p_done, cwork.q_done) == 0 &&
            sysThreadCreate(&cthr, pkg_crypto_thread, &cwork, 950, 0x10000, THREAD_JOINABLE, "pkg_cry") == 0) {
            cwork.ready = 1;
        }
    }
    int async_ready = 0;
    if (ring_ok) {
        for (int r = 0; r < PKG_RING_SLOTS; r++) wctx.buf[r] = ring[r];
        sys_event_queue_attr_t qattr_w = { SYS_EVENT_QUEUE_FIFO, SYS_EVENT_QUEUE_PPU, "PkgWrQ" };
        sys_event_queue_attr_t qattr_f = { SYS_EVENT_QUEUE_FIFO, SYS_EVENT_QUEUE_PPU, "PkgFrQ" };
        if (sysEventQueueCreate(&wctx.q_write, &qattr_w, SYS_EVENT_QUEUE_KEY_LOCAL, PKG_RING_SLOTS + 4) == 0) {
            if (sysEventQueueCreate(&wctx.q_free, &qattr_f, SYS_EVENT_QUEUE_KEY_LOCAL, PKG_RING_SLOTS + 4) == 0) {
                if (sysEventPortCreate(&wctx.p_write, SYS_EVENT_PORT_LOCAL, SYS_EVENT_PORT_NO_NAME) == 0 &&
                    sysEventPortCreate(&wctx.p_free,  SYS_EVENT_PORT_LOCAL, SYS_EVENT_PORT_NO_NAME) == 0 &&
                    sysEventPortConnectLocal(wctx.p_write, wctx.q_write) == 0 &&
                    sysEventPortConnectLocal(wctx.p_free,  wctx.q_free)  == 0 &&
                    sysThreadCreate(&wtid, pkg_writer_thread, &wctx, 980, 256 * 1024, THREAD_JOINABLE, "nasiva_pkw") == 0) {
                    for (int r = 0; r < PKG_RING_SLOTS; r++) {
                        sysEventPortSend(wctx.p_free, (u64)r, 0, 0);
                    }
                    async_ready = 1;
                    rctx.wctx   = &wctx;
                    rctx.buf_sz = buf_sz;
                    sys_event_queue_attr_t qattr_rj = { SYS_EVENT_QUEUE_FIFO, SYS_EVENT_QUEUE_PPU, "PkgRdJ" };
                    sys_event_queue_attr_t qattr_dc = { SYS_EVENT_QUEUE_FIFO, SYS_EVENT_QUEUE_PPU, "PkgDcQ" };
                    if (sysEventQueueCreate(&rctx.q_job, &qattr_rj, SYS_EVENT_QUEUE_KEY_LOCAL, 4) == 0 &&
                        sysEventQueueCreate(&rctx.q_dec, &qattr_dc, SYS_EVENT_QUEUE_KEY_LOCAL, PKG_RING_SLOTS + 4) == 0 &&
                        sysEventPortCreate(&rctx.p_job, SYS_EVENT_PORT_LOCAL, SYS_EVENT_PORT_NO_NAME) == 0 &&
                        sysEventPortCreate(&rctx.p_dec, SYS_EVENT_PORT_LOCAL, SYS_EVENT_PORT_NO_NAME) == 0 &&
                        sysEventPortConnectLocal(rctx.p_job, rctx.q_job) == 0 &&
                        sysEventPortConnectLocal(rctx.p_dec, rctx.q_dec) == 0 &&
                        sysThreadCreate(&rtid, pkg_reader_thread, &rctx, 970, 256 * 1024, THREAD_JOINABLE, "nasiva_pkr") == 0) {
                        reader_ready = 1;
                    }
                } else {
                    sysEventPortDestroy(wctx.p_write);
                    sysEventPortDestroy(wctx.p_free);
                    sysEventQueueDestroy(wctx.q_free, 0);
                    sysEventQueueDestroy(wctx.q_write, 0);
                }
            } else {
                sysEventQueueDestroy(wctx.q_write, 0);
            }
        }
    }
#endif

    PkgInstallProgress prog;
    memset(&prog, 0, sizeof(prog));
    prog.pkg_total   = pkg_count;
    prog.queue_total = queue_total;

    double   batch_start    = pkg_now_sec();
    double   last_ui_time   = 0.0;
    double   last_spd_time  = batch_start;
    uint64_t last_spd_bytes = 0;
    double   last_spd_work  = 0.0;
    double   ema_bps        = 0.0;
    double   ema_work_bps   = 0.0;
    int      overall_cancel = 0;

    /* Track unique Title IDs that extracted a PARAM.SFO for 1s micro-PKG XMB registration */
    char micro_tids[MAX_PKG_QUEUE][64];
    char micro_cids[MAX_PKG_QUEUE][40];
    int  micro_cnt = 0;

    for (int pi = 0; pi < pkg_count; pi++) {
        double pkg_start = pkg_now_sec();
        PkgInstallResultItem res;
        memset(&res, 0, sizeof(res));
        snprintf(res.name, sizeof(res.name), "%.250s", pkg_names[pi]);
        res.size_bytes = pkg_sizes[pi];

        prog.pkg_index  = pi + 1;
        prog.pkg_copied = 0;
        prog.pkg_size   = pkg_sizes[pi];
        snprintf(prog.pkg_name, sizeof(prog.pkg_name), "%.250s", pkg_names[pi]);
        if (pi + 1 < pkg_count) snprintf(prog.next_pkg_name, sizeof(prog.next_pkg_name), "%.250s", pkg_names[pi + 1]);
        else                    prog.next_pkg_name[0] = '\0';
        snprintf(prog.cur_entry, sizeof(prog.cur_entry), "Membaca header PKG...");
        {
            double el0 = pkg_now_sec() - batch_start;
            prog.elapsed_seconds = (el0 > 0.0) ? (uint32_t)el0 : 0U;
        }
        if (on_progress) on_progress(&prog, userdata);
        last_ui_time = pkg_now_sec();

        PkgFile pf;
        if (pf_open_read(&pf, pkg_paths[pi]) != 0) {
            snprintf(res.err_msg, sizeof(res.err_msg), "Gagal buka file PKG");
            if (summary_out) {
                double pel = pkg_now_sec() - pkg_start;
                res.elapsed_sec = (pel > 0.0) ? (uint32_t)(pel + 0.5) : 0U;
                pkg_summary_add_or_merge(summary_out, &res, hdd_root);
            }
            continue;
        }

        uint8_t hdr[0xC0];
        if (pf_read_exact(&pf, hdr, sizeof(hdr)) < (ssize_t)sizeof(hdr) ||
            hdr[0] != 0x7F || hdr[1] != 'P' || hdr[2] != 'K' || hdr[3] != 'G') {
            pf_close(&pf);
            snprintf(res.err_msg, sizeof(res.err_msg), "Header PKG tidak valid");
            if (summary_out) {
                double pel = pkg_now_sec() - pkg_start;
                res.elapsed_sec = (pel > 0.0) ? (uint32_t)(pel + 0.5) : 0U;
                pkg_summary_add_or_merge(summary_out, &res, hdd_root);
            }
            continue;
        }

        uint16_t rev          = rd_be16(hdr + 0x04);
        int      is_retail    = (rev & 0x8000U) ? 1 : 0;
        uint32_t pkg_info_off = rd_be32(hdr + 0x08);
        uint32_t meta_count   = rd_be32(hdr + 0x0C);
        uint32_t item_count   = rd_be32(hdr + 0x14);
        uint64_t data_off     = rd_be64(hdr + 0x20);
        uint64_t data_sz      = rd_be64(hdr + 0x28);

        char content_id[40];
        memcpy(content_id, hdr + 0x30, 36);
        content_id[36] = '\0';

        char title_id[64] = "";
        uint32_t pkg_content_type = 5U;
        /* Prioritas #1: InstallDirectory (Tag 10/14 > Tag 6) & ContentType (Tag 2) dari MetaHeader PKG */
        if (pkg_read_meta_info(&pf, pkg_info_off, meta_count, data_off, title_id, sizeof(title_id), &pkg_content_type) != 0) {
            if (strlen(content_id) >= 16 && content_id[6] == '-') {
                memcpy(title_id, content_id + 7, 9);
                title_id[9] = '\0';
            } else if (!extract_ps3_title_id(content_id, title_id)) {
                snprintf(title_id, sizeof(title_id), "PKG%05d", pi + 1);
            }
        }
        snprintf(res.title_id, sizeof(res.title_id), "%s", title_id);

        if (item_count == 0 || item_count > 262144 || data_sz == 0) {
            pf_close(&pf);
            snprintf(res.err_msg, sizeof(res.err_msg), "Isi PKG kosong / rusak");
            if (summary_out) {
                double pel = pkg_now_sec() - pkg_start;
                res.elapsed_sec = (pel > 0.0) ? (uint32_t)(pel + 0.5) : 0U;
                pkg_summary_add_or_merge(summary_out, &res, hdd_root);
            }
            continue;
        }

        PkgCipher cipher;
        pkg_cipher_init(&cipher, is_retail, hdr + 0x60, hdr + 0x70);

        /* Read & decrypt item table */
        size_t tbl_bytes = (size_t)item_count * 32U;
        uint8_t *tbl_raw = (uint8_t *)malloc(tbl_bytes);
        PkgItem *items   = (PkgItem *)malloc((size_t)item_count * sizeof(PkgItem));
        if (!tbl_raw || !items) {
            free(tbl_raw); free(items); pf_close(&pf);
            snprintf(res.err_msg, sizeof(res.err_msg), "Memori tidak cukup");
            if (summary_out) {
                double pel = pkg_now_sec() - pkg_start;
                res.elapsed_sec = (pel > 0.0) ? (uint32_t)(pel + 0.5) : 0U;
                pkg_summary_add_or_merge(summary_out, &res, hdd_root);
            }
            continue;
        }

        if (pf_seek(&pf, data_off) != 0 || pf_read_exact(&pf, tbl_raw, tbl_bytes) < (ssize_t)tbl_bytes) {
            free(tbl_raw); free(items); pf_close(&pf);
            snprintf(res.err_msg, sizeof(res.err_msg), "Gagal baca tabel PKG");
            if (summary_out) {
                double pel = pkg_now_sec() - pkg_start;
                res.elapsed_sec = (pel > 0.0) ? (uint32_t)(pel + 0.5) : 0U;
                pkg_summary_add_or_merge(summary_out, &res, hdd_root);
            }
            continue;
        }
        pkg_cipher_xor(&cipher, 0, tbl_raw, tbl_bytes);

        uint64_t exact_pkg_payload = 0;
        for (uint32_t k = 0; k < item_count; k++) {
            const uint8_t *e = tbl_raw + k * 32U;
            items[k].name_off = rd_be32(e + 0x00);
            items[k].name_sz  = rd_be32(e + 0x04);
            items[k].data_off = rd_be64(e + 0x08);
            items[k].data_sz  = rd_be64(e + 0x10);
            items[k].type     = rd_be32(e + 0x18);
            if ((items[k].type & 0xFFU) != 4U) exact_pkg_payload += items[k].data_sz;
        }
        free(tbl_raw);

        if (exact_pkg_payload > 0) {
            if (prog.queue_total >= prog.pkg_size) {
                prog.queue_total = (prog.queue_total - prog.pkg_size) + exact_pkg_payload;
            }
            prog.pkg_size  = exact_pkg_payload;
            res.size_bytes = exact_pkg_payload;
        }

        /* Pre-load & dekripsi seluruh Name Table SEKALI ke RAM agar tidak seek bolak-balik
         * ke awal file PKG pada setiap file kecil (10x lebih cepat untuk ribuan file audio/asset)! */
        uint64_t name_min = UINT64_MAX, name_max = 0;
        for (uint32_t k = 0; k < item_count; k++) {
            queue_done_items++;
            if (items[k].name_sz == 0 || items[k].name_sz >= 511) continue;
            uint64_t no = (uint64_t)items[k].name_off;
            uint64_t ne = no + (uint64_t)items[k].name_sz;
            if (no < name_min) name_min = no;
            if (ne > name_max) name_max = ne;
        }
        uint8_t *name_tbl = NULL;
        uint64_t name_tbl_off = 0;
        size_t   name_tbl_sz  = 0;
        if (name_min < name_max && (name_max - name_min) <= (8ULL * 1024ULL * 1024ULL)) {
            name_tbl_off = name_min;
            name_tbl_sz  = (size_t)(name_max - name_min);
            name_tbl = (uint8_t *)malloc(name_tbl_sz);
            if (name_tbl) {
                if (pf_seek(&pf, data_off + name_tbl_off) == 0 &&
                    pf_read_exact(&pf, name_tbl, name_tbl_sz) == (ssize_t)name_tbl_sz) {
                    pkg_cipher_xor(&cipher, name_tbl_off, name_tbl, name_tbl_sz);
                } else {
                    free(name_tbl);
                    name_tbl = NULL;
                }
            }
        }

        int pkg_ok = 1;
        int extracted_sfo = 0;
        char last_dir[MAX_PATH_LEN] = "";
        uint64_t pf_pos = UINT64_MAX;

        for (uint32_t k = 0; k < item_count; k++) {
            if (items[k].name_sz == 0 || items[k].name_sz >= 511) continue;

            uint8_t nbuf[512];
            if (name_tbl && (uint64_t)items[k].name_off >= name_tbl_off &&
                ((uint64_t)items[k].name_off - name_tbl_off) + items[k].name_sz <= name_tbl_sz) {
                memcpy(nbuf, name_tbl + ((uint64_t)items[k].name_off - name_tbl_off), items[k].name_sz);
            } else {
                if (pf_seek(&pf, data_off + (uint64_t)items[k].name_off) != 0 ||
                    pf_read_exact(&pf, nbuf, items[k].name_sz) < (ssize_t)items[k].name_sz) {
                    snprintf(res.err_msg, sizeof(res.err_msg), "Gagal baca nama file di PKG");
                    pkg_ok = 0; break;
                }
                pf_pos = data_off + (uint64_t)items[k].name_off + (uint64_t)items[k].name_sz;
                pkg_cipher_xor(&cipher, (uint64_t)items[k].name_off, nbuf, items[k].name_sz);
            }
            nbuf[items[k].name_sz] = '\0';
            const char *entry_name = (const char *)nbuf;

            char dst_path[MAX_PATH_LEN];
            resolve_pkg_dest_path(hdd_root, title_id, pkg_content_type, entry_name, dst_path, sizeof(dst_path));

            /* Catat folder /dev_hdd0/game/<REAL_TID>/ yang benar-benar menerima PARAM.SFO
             * (penting untuk hybrid/custom PKG yang mengekstrak ke beberapa folder sekaligus via ../game/...) */
            if (micro_cnt < MAX_PKG_QUEUE) {
                const char *gp = strstr(dst_path, "/game/");
                if (gp) {
                    const char *fn = gp + 6;
                    const char *sl = strchr(fn, '/');
                    if (sl && strcasecmp(sl + 1, "PARAM.SFO") == 0) {
                        size_t fl = (size_t)(sl - fn);
                        if (fl >= 4 && fl < 63) {
                            char real_tid[64];
                            memcpy(real_tid, fn, fl);
                            real_tid[fl] = '\0';
                            int rdup = 0;
                            for (int rm = 0; rm < micro_cnt; rm++) {
                                if (strcasecmp(micro_tids[rm], real_tid) == 0) { rdup = 1; break; }
                            }
                            if (!rdup) {
                                snprintf(micro_tids[micro_cnt], sizeof(micro_tids[micro_cnt]), "%s", real_tid);
                                if (fl == 9) {
                                    snprintf(micro_cids[micro_cnt], sizeof(micro_cids[micro_cnt]),
                                             "EP0000-%s_00-0000000000000000", real_tid);
                                } else {
                                    snprintf(micro_cids[micro_cnt], sizeof(micro_cids[micro_cnt]), "%s", content_id);
                                }
                                micro_cnt++;
                            }
                        }
                    }
                }
            }

            uint32_t ft = items[k].type & 0xFFU;
            if (ft == 4U || ft == 0x12U) {
                /* Directory */
                fs_mkdir_p(dst_path);
                continue;
            }

            /* File */
            ensure_parent_dir(dst_path, last_dir, sizeof(last_dir));
            snprintf(prog.cur_entry, sizeof(prog.cur_entry), "%.250s", entry_name);

            int is_param_sfo = (strcasecmp(entry_name, "PARAM.SFO") == 0);
            if (!is_param_sfo) {
                size_t dl = strlen(dst_path);
                if (dl >= 10 && strcasecmp(dst_path + dl - 10, "/PARAM.SFO") == 0) is_param_sfo = 1;
            }
            if (is_param_sfo) {
                extracted_sfo = 1;
                /* Proteksi universal anti-downgrade PARAM.SFO (Patch 01.03 vs DLC 01.00, seperti Rock Band & CFW2OFW) */
                if (fs_path_exists(dst_path) && items[k].data_sz >= 20 && items[k].data_sz <= (128ULL * 1024ULL)) {
                    size_t ssz = (size_t)items[k].data_sz;
                    uint8_t *sbuf = (uint8_t *)malloc(ssz);
                    if (sbuf) {
                        int rd_ok = 0;
                        if (pf_pos == data_off + items[k].data_off || pf_seek(&pf, data_off + items[k].data_off) == 0) {
                            if (pf_read_exact(&pf, sbuf, ssz) == (ssize_t)ssz) {
                                pf_pos = data_off + items[k].data_off + (uint64_t)ssz;
                                pkg_cipher_xor(&cipher, items[k].data_off, sbuf, ssz);
                                rd_ok = 1;
                            }
                        }
                        if (rd_ok) {
                            if (!pkg_should_keep_existing_sfo(dst_path, sbuf, ssz)) {
                                PkgFile sf;
                                if (pf_open_write(&sf, dst_path) == 0) {
                                    pf_write_all(&sf, sbuf, ssz);
                                    pf_close(&sf);
                                }
                            }
                            prog.pkg_copied   += (uint64_t)ssz;
                            prog.queue_copied += (uint64_t)ssz;
                            free(sbuf);
                            continue;
                        }
                        free(sbuf);
                    }
                }
            }

            PkgFile out_f;
            if (pf_open_write(&out_f, dst_path) != 0) {
                snprintf(res.err_msg, sizeof(res.err_msg), "Gagal buat file di HDD0");
                pkg_ok = 0; break;
            }

            uint64_t rem = items[k].data_sz;
            uint64_t cur_rel = items[k].data_off;
            if (rem > 0 && pf_pos != data_off + cur_rel) {
                if (pf_seek(&pf, data_off + cur_rel) != 0) {
                    pf_close(&out_f);
                    snprintf(res.err_msg, sizeof(res.err_msg), "Gagal seek data PKG");
                    pkg_ok = 0; break;
                }
                pf_pos = data_off + cur_rel;
            }

#ifdef __lv2ppu__
            /* File kecil <= 256 KB ditulis langsung sinkron;
             * file besar pakai 3-stage parallel pipeline: USB Reader || AltiVec Decrypt || HDD0 Writer! */
            int use_async = (async_ready && items[k].data_sz > (256ULL * 1024ULL)) ? 1 : 0;
            int use_pipe3 = (use_async && reader_ready) ? 1 : 0;
            int pipe3_eof = 0;
            if (use_async) {
                wctx.err   = 0;
                wctx.f_out = &out_f;
                __sync_synchronize();
            }
            if (use_pipe3) {
                rctx.f_in        = &pf;
                rctx.start_rel   = cur_rel;
                rctx.start_abs   = data_off + cur_rel;
                rctx.total_bytes = rem;
                rctx.bytes_read  = 0;
                rctx.cancel      = 0;
                rctx.err         = 0;
                __sync_synchronize();
                sysEventPortSend(rctx.p_job, PKG_RD_CMD_FILE, 0, 0);
            }
#endif
            while (rem > 0) {
                size_t want = (rem > (uint64_t)buf_sz) ? buf_sz : (size_t)rem;
                ssize_t nr = 0;
#ifdef __lv2ppu__
                if (use_pipe3) {
                    sys_event_t dev;
                    if (sysEventQueueReceive(rctx.q_dec, &dev, 0) != 0) {
                        snprintf(res.err_msg, sizeof(res.err_msg), "Error antrean pipeline baca");
                        pkg_ok = 0; break;
                    }
                    if (dev.data_1 == PKG_DEC_CMD_EOF) {
                        pipe3_eof = 1;
                        if (dev.data_2 != 0 && pkg_ok) {
                            snprintf(res.err_msg, sizeof(res.err_msg), "Gagal baca USB saat ekstrak PKG");
                            pkg_ok = 0;
                        }
                        break;
                    }
                    int slot = (int)dev.data_2;
                    nr = (ssize_t)dev.data_3;
                    if (wctx.err) {
                        sysEventPortSend(wctx.p_free, (u64)slot, 0, 0);
                        rctx.cancel = 1;
                        snprintf(res.err_msg, sizeof(res.err_msg), "HDD0 penuh / gagal tulis");
                        pkg_ok = 0; break;
                    }
                    pkg_cipher_xor_mt(&cwork, &cipher, wctx.slot_rel[slot], wctx.buf[slot], (size_t)nr);
                    sysEventPortSend(wctx.p_write, PKG_WR_CMD_WRITE, (u64)slot, (u64)nr);
                } else if (use_async) {
                    sys_event_t fev;
                    if (sysEventQueueReceive(wctx.q_free, &fev, 0) != 0) {
                        snprintf(res.err_msg, sizeof(res.err_msg), "Error antrean tulis async");
                        pkg_ok = 0; break;
                    }
                    int slot = (int)fev.data_1;
                    if (wctx.err) {
                        sysEventPortSend(wctx.p_free, (u64)slot, 0, 0);
                        snprintf(res.err_msg, sizeof(res.err_msg), "HDD0 penuh / gagal tulis");
                        pkg_ok = 0; break;
                    }
                    nr = pf_read_exact(&pf, wctx.buf[slot], want);
                    if (nr <= 0) {
                        sysEventPortSend(wctx.p_free, (u64)slot, 0, 0);
                        snprintf(res.err_msg, sizeof(res.err_msg), "Gagal baca USB saat ekstrak PKG");
                        pkg_ok = 0; break;
                    }
                    pkg_cipher_xor_mt(&cwork, &cipher, cur_rel, wctx.buf[slot], (size_t)nr);
                    sysEventPortSend(wctx.p_write, PKG_WR_CMD_WRITE, (u64)slot, (u64)nr);
                } else
#endif
                {
                    nr = pf_read_exact(&pf, io_buf, want);
                    if (nr <= 0) {
                        snprintf(res.err_msg, sizeof(res.err_msg), "Gagal baca USB saat ekstrak PKG");
                        pkg_ok = 0; break;
                    }
#ifdef __lv2ppu__
                    pkg_cipher_xor_mt(&cwork, &cipher, cur_rel, io_buf, (size_t)nr);
#else
                    pkg_cipher_xor(&cipher, cur_rel, io_buf, (size_t)nr);
#endif
                    if (pf_write_all(&out_f, io_buf, (size_t)nr) != 0) {
                        snprintf(res.err_msg, sizeof(res.err_msg), "HDD0 penuh / gagal tulis");
                        pkg_ok = 0; break;
                    }
                }
                cur_rel           += (uint64_t)nr;
                pf_pos            += (uint64_t)nr;
                rem               -= (uint64_t)nr;
                prog.pkg_copied   += (uint64_t)nr;
                prog.queue_copied += (uint64_t)nr;

                double now = pkg_now_sec();
                if ((now - last_ui_time) >= 0.65) {
                    double elapsed = now - batch_start;
                    if (elapsed < 0.05) elapsed = 0.05;
                    double avg_bps = (double)prog.queue_copied / elapsed;
                    double w_done  = (double)prog.queue_copied + (double)queue_done_items * PER_FILE_WORK;
                    double w_total = (double)prog.queue_total  + (double)queue_total_items * PER_FILE_WORK;
                    double w_avg   = w_done / elapsed;
                    double dt = now - last_spd_time;
                    if (dt >= 0.25) {
                        double inst_bps = (double)(prog.queue_copied - last_spd_bytes) / dt;
                        double inst_w   = (w_done - last_spd_work) / dt;
                        ema_bps      = (ema_bps > 1.0)      ? (0.65 * inst_bps + 0.35 * ema_bps)      : inst_bps;
                        ema_work_bps = (ema_work_bps > 1.0) ? (0.35 * inst_w   + 0.65 * ema_work_bps) : inst_w;
                        last_spd_time  = now;
                        last_spd_bytes = prog.queue_copied;
                        last_spd_work  = w_done;
                    }
                    double disp_bps = (ema_bps > 1.0) ? ema_bps : avg_bps;
                    prog.speed_mbps = disp_bps / (1024.0 * 1024.0);
                    prog.elapsed_seconds = (uint32_t)elapsed;
                    double eta_rate = (ema_work_bps > 1.0) ? (0.35 * ema_work_bps + 0.65 * w_avg) : w_avg;
                    if (eta_rate > 1.0 && w_total > w_done) {
                        prog.eta_seconds = (uint32_t)((w_total - w_done) / eta_rate);
                    } else {
                        prog.eta_seconds = 0;
                    }
                    if (check_cancel) {
                        double p0 = pkg_now_sec();
                        int canc = check_cancel(userdata);
                        double p1 = pkg_now_sec();
                        if ((p1 - p0) > 0.4) {
                            double pd = p1 - p0;
                            batch_start   += pd;
                            pkg_start     += pd;
                            last_spd_time += pd;
                            now            = p1;
                        }
                        if (canc) {
                            prog.cancelled = 1;
                            overall_cancel = 1;
                            pkg_ok = 0;
                            snprintf(res.err_msg, sizeof(res.err_msg), "Dibatalkan pengguna");
#ifdef __lv2ppu__
                            if (use_pipe3) rctx.cancel = 1;
#endif
                            break;
                        }
                    }
                    if (on_progress) on_progress(&prog, userdata);
                    last_ui_time = now;
                }
            }

#ifdef __lv2ppu__
            /* Drain reader thread sampai PKG_DEC_CMD_EOF agar pf 100% bebas sebelum lanjut */
            if (use_pipe3) {
                if (!pipe3_eof) {
                    rctx.cancel = 1;
                    __sync_synchronize();
                    for (;;) {
                        sys_event_t dev;
                        if (sysEventQueueReceive(rctx.q_dec, &dev, 0) != 0) break;
                        if (dev.data_1 == PKG_DEC_CMD_EOF) { pipe3_eof = 1; break; }
                        int slot = (int)dev.data_2;
                        sysEventPortSend(wctx.p_free, (u64)slot, 0, 0);
                    }
                }
                pf_pos = data_off + items[k].data_off + rctx.bytes_read;
                rctx.f_in = NULL;
            }
            /* Drain SEMUA slot sebelum menutup out_f agar tidak ada race condition! */
            if (use_async) {
                int held[PKG_RING_SLOTS];
                int hcnt = 0;
                for (int d = 0; d < PKG_RING_SLOTS; d++) {
                    sys_event_t fev;
                    if (sysEventQueueReceive(wctx.q_free, &fev, 0) == 0) {
                        held[hcnt++] = (int)fev.data_1;
                    }
                }
                for (int d = 0; d < hcnt; d++) {
                    sysEventPortSend(wctx.p_free, (u64)held[d], 0, 0);
                }
                __sync_synchronize();
                if (wctx.err && pkg_ok) {
                    snprintf(res.err_msg, sizeof(res.err_msg), "HDD0 penuh / gagal tulis");
                    pkg_ok = 0;
                }
                wctx.f_out = NULL;
            }
#endif
            pf_close(&out_f);
            if (pkg_ok && (pkg_content_type == 0x0BU || strncasecmp(dst_path, "/dev_hdd0/exdata/", 17) == 0)) {
                const char *bn = strrchr(dst_path, '/');
                if (bn && bn[1]) pkg_mirror_exdata_to_homes(hdd_root, dst_path, bn + 1);
            }
            if (!pkg_ok) {
                if (overall_cancel) fs_delete_recursive(dst_path);
                break;
            }
        }

        free(name_tbl);
        free(items);
        pf_close(&pf);

        res.ok = pkg_ok;
        {
            double pel = pkg_now_sec() - pkg_start;
            res.elapsed_sec = (pel > 0.5) ? (uint32_t)(pel + 0.5) : 1U;
        }
        if (summary_out) {
            pkg_summary_add_or_merge(summary_out, &res, hdd_root);
        }

        if (pkg_ok && title_id[0] && (pkg_content_type < 9U || pkg_content_type > 0x0DU) && micro_cnt < MAX_PKG_QUEUE) { (void)extracted_sfo;
            int dup_idx = -1;
            for (int m = 0; m < micro_cnt; m++) {
                if (strcasecmp(micro_tids[m], title_id) == 0) { dup_idx = m; break; }
            }
            if (dup_idx < 0) {
                snprintf(micro_tids[micro_cnt], sizeof(micro_tids[micro_cnt]), "%s", title_id);
                snprintf(micro_cids[micro_cnt], sizeof(micro_cids[micro_cnt]), "%s", content_id);
                micro_cnt++;
            } else if (strlen(content_id) >= 16 && content_id[6] == '-' &&
                       strlen(title_id) == 9 && strncasecmp(content_id + 7, title_id, 9) == 0) {
                /* Utamakan ContentID resmi milik folder ini (mis. PART7 1DGCAT-NPSM20926_00-... dibanding PART1 GEMBOX666) */
                snprintf(micro_cids[dup_idx], sizeof(micro_cids[dup_idx]), "%s", content_id);
            }
        }

        if (overall_cancel) break;
    }

    /* Build tiny (~35-77 KB) micro-PKGs & trigger webMAN MOD sequential auto-install on return to XMB */
    int micro_queued = 0;
    if (!overall_cancel && strcmp(hdd_root, "/dev_hdd0") == 0 && micro_cnt > 0) {
        /* CFW2OFW Auto-Pairing (PES Gembox/Bitbox/Potato Patch, dll.):
         * Jika user menginstal launcher NPxx##### (mis. NPEB02252 / PART7) tanpa menginstal ulang
         * PART1-6 (BLES02252), otomatis deteksi folder pasangan GD (BLES/BLUS/BCES/BCUS/BLJM/...)
         * di /dev_hdd0/game/ lalu daftarkan juga ke metadata_db_hdd agar tidak error 80010006! */
        static const char *const CFW2OFW_PREFIXES[] = {
            "BLES", "BLUS", "BCES", "BCUS", "BLJM", "BCJM",
            "BLAS", "BCAS", "BLKS", "BCKS", "BLJS", "BCJS"
        };
        int orig_micro_cnt = micro_cnt;
        for (int m = 0; m < orig_micro_cnt && micro_cnt < MAX_PKG_QUEUE; m++) {
            const char *tid = micro_tids[m];
            if (strlen(tid) == 9 &&
                (tid[0] == 'N' || tid[0] == 'n') &&
                (tid[1] == 'P' || tid[1] == 'p') &&
                isdigit((unsigned char)tid[4]) && isdigit((unsigned char)tid[5]) &&
                isdigit((unsigned char)tid[6]) && isdigit((unsigned char)tid[7]) &&
                isdigit((unsigned char)tid[8])) {
                const char *serial5 = tid + 4;
                for (size_t k = 0; k < sizeof(CFW2OFW_PREFIXES) / sizeof(CFW2OFW_PREFIXES[0]); k++) {
                    if (micro_cnt >= MAX_PKG_QUEUE) break;
                    char sib_tid[16];
                    snprintf(sib_tid, sizeof(sib_tid), "%s%s", CFW2OFW_PREFIXES[k], serial5);
                    int already = 0;
                    for (int j = 0; j < micro_cnt; j++) {
                        if (strcasecmp(micro_tids[j], sib_tid) == 0) { already = 1; break; }
                    }
                    if (already) continue;
                    char sib_sfo[MAX_PATH_LEN];
                    snprintf(sib_sfo, sizeof(sib_sfo), "%s/game/%s/PARAM.SFO", hdd_root, sib_tid);
                    if (!fs_path_exists(sib_sfo)) continue;
                    char sttl[128] = "", stid[16] = "", scat[8] = "";
                    if (fs_read_param_sfo(sib_sfo, sttl, sizeof(sttl), stid, sizeof(stid), scat, sizeof(scat)) == 0 &&
                        strcasecmp(scat, "GD") == 0) {
                        snprintf(micro_tids[micro_cnt], sizeof(micro_tids[micro_cnt]), "%s", sib_tid);
                        snprintf(micro_cids[micro_cnt], sizeof(micro_cids[micro_cnt]),
                                 "EP0000-%s_00-0000000000000000", sib_tid);
                        micro_cnt++;
                    }
                }
            }
        }

        int has_wmm = (fs_path_exists("/dev_hdd0/plugins/webftp_server.sprx") ||
                       fs_path_exists("/dev_hdd0/webftp_server.sprx") ||
                       fs_path_exists("/dev_hdd0/tmp/wm_config.bin") ||
                       fs_path_exists("/dev_hdd0/tmp/wmconfig.bin"));

        for (int m = 0; m < micro_cnt; m++) {
            char gdir[MAX_PATH_LEN], sfo_p[MAX_PATH_LEN];
            snprintf(gdir, sizeof(gdir), "%s/game/%s", hdd_root, micro_tids[m]);
            snprintf(sfo_p, sizeof(sfo_p), "%s/PARAM.SFO", gdir);
            if (!fs_path_exists(sfo_p)) continue;

            char ttl[128] = "", tid[16] = "", cat[8] = "";
            int is_gd = 0;
            if (fs_read_param_sfo(sfo_p, ttl, sizeof(ttl), tid, sizeof(tid), cat, sizeof(cat)) == 0) {
                if (strcasecmp(cat, "GD") == 0) is_gd = 1;
            }
            if (!is_gd) {
                snprintf(prog.cur_entry, sizeof(prog.cur_entry), "Memasang watermark [NS] & PIC1 (%s)...", micro_tids[m]);
                if (on_progress) on_progress(&prog, userdata);
                pkg_watermark_param_sfo(sfo_p, " [NS]");
                pkg_watermark_pic1(gdir);
            } else {
                snprintf(prog.cur_entry, sizeof(prog.cur_entry), "Mendaftarkan GameData/Patch (%s)...", micro_tids[m]);
                if (on_progress) on_progress(&prog, userdata);
            }

            char mpath[MAX_PATH_LEN], mname[96];
            snprintf(mname, sizeof(mname), "micro_%s.pkg", micro_tids[m]);
            snprintf(mpath, sizeof(mpath), "/dev_hdd0/tmp/nasiva_micro/%s", mname);
            /* HG -> contentType=5 (GameExec, muncul di XMB + simpan LIC.EDAT);
             * GD -> contentType=4 (GameData, terdaftar di Game Data Utility + InstallDirectory tag 6 bila >9 huruf!) */
            char eff_cid[40];
            snprintf(eff_cid, sizeof(eff_cid), "%s", micro_cids[m]);
            if (strlen(micro_tids[m]) == 9 &&
                (strlen(eff_cid) < 16 || eff_cid[6] != '-' || strncasecmp(eff_cid + 7, micro_tids[m], 9) != 0)) {
                snprintf(eff_cid, sizeof(eff_cid), "EP0000-%s_00-0000000000000000", micro_tids[m]);
            }
            if (pkg_build_micro_pkg_ex(eff_cid, micro_tids[m], gdir, mpath, is_gd ? 4U : 5U) == 0) {
                if (!has_wmm) {
                    char qerr[128] = "";
                    if (fs_queue_pkg_for_xmb(mpath, mname, NULL, NULL, NULL, qerr, sizeof(qerr)) == 0) {
                        micro_queued++;
                    }
                } else {
                    micro_queued++;
                }
            }
        }

        /* Kumpulkan SEMUA micro_*.pkg di /dev_hdd0/tmp/nasiva_micro/ (termasuk dari batch sebelumnya!)
         * lalu tulis /dev_hdd0/onxmb.bat:
         * - Hapus onxmb.bat langsung di awal dengan /delete.ps3 agar tidak pernah loop saat PS3 restart
         * - Setelah tiap /install.ps3 + wait 6, hapus micro_*.pkg-nya agar tidak menumpuk di Package Manager
         * - Di akhir hapus folder /dev_hdd0/tmp/nasiva_micro secara menyeluruh */
        if (has_wmm && micro_queued > 0) {
            FileEntry *ment = (FileEntry *)calloc(64, sizeof(FileEntry));
            int mcnt = ment ? fs_list_dir("/dev_hdd0/tmp/nasiva_micro", ment, 64) : 0;
            const size_t bat_cap = 16384;
            char *bat_buf = (char *)malloc(bat_cap);
            if (bat_buf) {
                size_t bat_len = (size_t)snprintf(bat_buf, bat_cap,
                                                  "wait 3\n/delete.ps3/dev_hdd0/onxmb.bat\n");
                int bat_items = 0;
                /* Urutkan 2 pass: pass 0 = NP/GameExec (ikon XMB utama) dulu, pass 1 = non-NP/GameData (BLJM/BLES/DATAPACK) */
                for (int pass = 0; pass < 2; pass++) {
                    for (int i = 0; i < mcnt; i++) {
                        if (ment[i].is_dir) continue;
                        size_t nl = strlen(ment[i].name);
                        if (nl < 5 || strcasecmp(ment[i].name + nl - 4, ".pkg") != 0) continue;
                        int is_np = (strncasecmp(ment[i].name, "micro_NP", 8) == 0);
                        if ((pass == 0 && !is_np) || (pass == 1 && is_np)) continue;
                        int w = snprintf(bat_buf + bat_len, bat_cap - bat_len,
                                         "/install.ps3/dev_hdd0/tmp/nasiva_micro/%s\n"
                                         "wait 7\n"
                                         "/delete.ps3/dev_hdd0/tmp/nasiva_micro/%s\n",
                                         ment[i].name, ment[i].name);
                        if (w > 0 && bat_len + (size_t)w < bat_cap - 128) {
                            bat_len += (size_t)w;
                            bat_items++;
                        }
                    }
                }
                if (bat_items > 0) {
                    micro_queued = bat_items;
                    int w = snprintf(bat_buf + bat_len, bat_cap - bat_len,
                                     "/delete.ps3/dev_hdd0/tmp/nasiva_micro\n"
                                     "/delete.ps3/dev_hdd0/onxmb.bat\n\n");
                    if (w > 0 && bat_len + (size_t)w < bat_cap) {
                        bat_len += (size_t)w;
                        PkgFile bf;
                        if (pf_open_write(&bf, "/dev_hdd0/onxmb.bat") == 0) {
                            pf_write_all(&bf, (const uint8_t *)bat_buf, bat_len);
                            pf_close(&bf);
                        }
                    }
                }
                free(bat_buf);
            }
            free(ment);
        }
    }

    double tot_el = pkg_now_sec() - batch_start;
    if (tot_el < 0.05) tot_el = 0.05;
    if (summary_out) {
        summary_out->total_bytes  = prog.queue_copied;
        summary_out->total_sec    = (uint32_t)(tot_el + 0.5);
        summary_out->avg_mbps     = ((double)prog.queue_copied / tot_el) / (1024.0 * 1024.0);
        summary_out->micro_queued = micro_queued;
    }

#ifdef __lv2ppu__
    if (cwork.ready) {
        u64 cret = 0;
        sysEventPortSend(cwork.p_req, 0, 0, 0);
        sysThreadJoin(cthr, &cret);
        sysEventPortDestroy(cwork.p_req);
        sysEventPortDestroy(cwork.p_done);
        sysEventQueueDestroy(cwork.q_req, 0);
        sysEventQueueDestroy(cwork.q_done, 0);
    }
    if (reader_ready) {
        u64 rret = 0;
        sysEventPortSend(rctx.p_job, PKG_RD_CMD_EXIT, 0, 0);
        sysThreadJoin(rtid, &rret);
        sysEventPortDestroy(rctx.p_job);
        sysEventPortDestroy(rctx.p_dec);
        sysEventQueueDestroy(rctx.q_job, 0);
        sysEventQueueDestroy(rctx.q_dec, 0);
    }
    if (async_ready) {
        sysEventPortSend(wctx.p_write, PKG_WR_CMD_EXIT, 0, 0);
        u64 retval = 0;
        sysThreadJoin(wtid, &retval);
        sysEventPortDestroy(wctx.p_write);
        sysEventPortDestroy(wctx.p_free);
        sysEventQueueDestroy(wctx.q_free, 0);
        sysEventQueueDestroy(wctx.q_write, 0);
    }
#endif
    for (int r = 0; r < PKG_RING_SLOTS; r++) free(ring[r]);
    return overall_cancel ? 1 : 0;
}
