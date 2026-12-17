/*
 * Self-contained ARMv8 NEON-accelerated XXH3-compatible 64-bit content hash for Bifröst (v1.0.0).
 * Uses canonical 192-byte XXH3 secret, 8-stripe 512-bit NEON UMLAL accumulation on aarch64,
 * and portable C11 scalar fallback on non-NEON hosts.
 */
#ifndef BIFROST_XXH3_H_
#define BIFROST_XXH3_H_

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__ARM_NEON) || defined(__aarch64__)
#include <arm_neon.h>
#define BIFROST_HAS_NEON 1
#else
#define BIFROST_HAS_NEON 0
#endif

static const uint8_t kBifrostXxh3Secret[192] = {
    0xb8, 0xfe, 0x6c, 0x39, 0x23, 0xa4, 0x4b, 0xbe, 0x7c, 0x01, 0x81, 0x2c, 0xf7, 0x21, 0xad, 0x1c,
    0xde, 0xd4, 0x6d, 0xe9, 0x83, 0x90, 0x97, 0xdb, 0x72, 0x40, 0xa4, 0xa4, 0xb7, 0xb3, 0x67, 0x1f,
    0xcb, 0x79, 0xe6, 0x4e, 0xcc, 0xc0, 0xe5, 0x78, 0x82, 0x5a, 0xd0, 0x7d, 0xcc, 0xff, 0x72, 0x21,
    0xb8, 0x08, 0x46, 0x74, 0xf7, 0x43, 0x24, 0x8e, 0xe0, 0x35, 0x90, 0xe6, 0x81, 0x3a, 0x26, 0x4c,
    0x3c, 0x28, 0x52, 0xbb, 0x91, 0xc3, 0x00, 0xcb, 0x88, 0xd0, 0x65, 0x8b, 0x1b, 0x53, 0x2e, 0xa3,
    0x71, 0x64, 0x48, 0x97, 0xa2, 0x0d, 0xf9, 0x4e, 0x38, 0x19, 0xef, 0x46, 0xa9, 0xde, 0xac, 0xd8,
    0xa8, 0xfa, 0x76, 0x3f, 0xe3, 0x9c, 0x34, 0x3f, 0xf9, 0xdc, 0xbb, 0xc7, 0xc7, 0x0b, 0x4f, 0x1d,
    0x8a, 0x51, 0xe0, 0x4b, 0xcd, 0xb4, 0x59, 0x31, 0xc8, 0x9f, 0x7e, 0xc9, 0xd9, 0x78, 0x73, 0x64,
    0xea, 0xc5, 0xac, 0x83, 0x34, 0xd3, 0xeb, 0xc3, 0xc5, 0x81, 0xa0, 0xff, 0xfa, 0x13, 0x63, 0xeb,
    0x17, 0x0d, 0xdd, 0x51, 0xb7, 0xf0, 0xda, 0x49, 0xd3, 0x16, 0x55, 0x26, 0x29, 0xd4, 0x68, 0x9e,
    0x2b, 0x16, 0xbe, 0x58, 0x7d, 0x47, 0xa1, 0xfc, 0x8f, 0xf8, 0xb8, 0xd1, 0x7a, 0xd0, 0x31, 0xce,
    0x45, 0xcb, 0x3a, 0x8f, 0x95, 0x16, 0x04, 0x28, 0xaf, 0xd7, 0xfb, 0xca, 0xbb, 0x4b, 0x40, 0x7e
};

static inline uint64_t bifrost_rotl64(uint64_t x, int r) {
    return (x << r) | (x >> (64 - r));
}

static inline uint64_t bifrost_read64_le(const uint8_t* p) {
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline uint32_t bifrost_read32_le(const uint8_t* p) {
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline uint64_t bifrost_xxh3_avalanche(uint64_t h) {
    h ^= h >> 37;
    h *= 0x165667919E3779F9ULL;
    h ^= h >> 32;
    return h;
}

static inline uint64_t bifrost_xxh64_avalanche(uint64_t h) {
    h ^= h >> 33;
    h *= 14029467366897019727ULL;
    h ^= h >> 29;
    h *= 1609587929392839161ULL;
    h ^= h >> 32;
    return h;
}

static inline void bifrost_mul128(uint64_t lhs, uint64_t rhs, uint64_t* out_lo, uint64_t* out_hi) {
#if defined(__SIZEOF_INT128__)
    __uint128_t prod = (__uint128_t)lhs * (__uint128_t)rhs;
    *out_lo = (uint64_t)prod;
    *out_hi = (uint64_t)(prod >> 64);
#else
    uint64_t lo_lo = (lhs & 0xFFFFFFFFULL) * (rhs & 0xFFFFFFFFULL);
    uint64_t hi_lo = (lhs >> 32) * (rhs & 0xFFFFFFFFULL);
    uint64_t lo_hi = (lhs & 0xFFFFFFFFULL) * (rhs >> 32);
    uint64_t hi_hi = (lhs >> 32) * (rhs >> 32);
    uint64_t cross = (lo_lo >> 32) + (hi_lo & 0xFFFFFFFFULL) + lo_hi;
    *out_hi = (hi_lo >> 32) + (cross >> 32) + hi_hi;
    *out_lo = (cross << 32) | (lo_lo & 0xFFFFFFFFULL);
#endif
}

static inline uint64_t bifrost_xxh3_mul128_fold64(uint64_t lhs, uint64_t rhs) {
    uint64_t lo, hi;
    bifrost_mul128(lhs, rhs, &lo, &hi);
    return lo ^ hi;
}

static inline uint64_t bifrost_xxh3_mix16B(const uint8_t* input, const uint8_t* secret, uint64_t seed) {
    uint64_t lo = bifrost_read64_le(input);
    uint64_t hi = bifrost_read64_le(input + 8);
    return bifrost_xxh3_mul128_fold64(
        lo ^ (bifrost_read64_le(secret) + seed),
        hi ^ (bifrost_read64_le(secret + 8) - seed));
}

static inline uint64_t bifrost_xxh3_len_0to16(const uint8_t* p, size_t len, const uint8_t* secret, uint64_t seed) {
    if (len > 8) {
        uint64_t bitflipl = (bifrost_read64_le(secret + 24) ^ bifrost_read64_le(secret + 32)) + seed;
        uint64_t bitfliph = (bifrost_read64_le(secret + 40) ^ bifrost_read64_le(secret + 48)) - seed;
        uint64_t in_lo = bifrost_read64_le(p);
        uint64_t in_hi = bifrost_read64_le(p + len - 8);
        uint64_t acc = (uint64_t)len + __builtin_bswap64(in_lo) + in_hi +
                       bifrost_xxh3_mul128_fold64(in_lo ^ bitflipl, in_hi ^ bitfliph);
        return bifrost_xxh3_avalanche(acc);
    }
    if (len >= 4) {
        seed ^= (uint64_t)__builtin_bswap32((uint32_t)seed) << 32;
        uint64_t in1 = bifrost_read32_le(p);
        uint64_t in2 = bifrost_read32_le(p + len - 4);
        uint64_t bitflip = (bifrost_read64_le(secret + 8) ^ bifrost_read64_le(secret + 16)) - seed;
        uint64_t keyed = (in2 + (in1 << 32)) ^ bitflip;
        uint64_t r = len + ((keyed ^ (keyed >> 49) ^ (keyed >> 24)) * 0x9FB21C651E98DF25ULL);
        r ^= (r >> 35) + (uint64_t)len;
        r *= 0x9FB21C651E98DF25ULL;
        return r ^ (r >> 28);
    }
    if (len > 0) {
        uint32_t c1 = p[0], c2 = p[len >> 1], c3 = p[len - 1];
        uint32_t combined = (c1 << 16) | (c2 << 24) | c3 | ((uint32_t)len << 8);
        uint64_t bitflip = (uint64_t)(bifrost_read32_le(secret) ^ bifrost_read32_le(secret + 4)) + seed;
        return bifrost_xxh64_avalanche((uint64_t)combined ^ bitflip);
    }
    return bifrost_xxh64_avalanche(seed ^ bifrost_read64_le(secret + 56) ^ bifrost_read64_le(secret + 64));
}

static inline uint64_t bifrost_xxh3_len_17to128(const uint8_t* p, size_t len, const uint8_t* secret, uint64_t seed) {
    uint64_t acc = (uint64_t)len * 11400714785074694791ULL;
    if (len > 32) {
        if (len > 64) {
            if (len > 96) {
                acc += bifrost_xxh3_mix16B(p + 48, secret + 96, seed);
                acc += bifrost_xxh3_mix16B(p + len - 64, secret + 112, seed);
            }
            acc += bifrost_xxh3_mix16B(p + 32, secret + 64, seed);
            acc += bifrost_xxh3_mix16B(p + len - 48, secret + 80, seed);
        }
        acc += bifrost_xxh3_mix16B(p + 16, secret + 32, seed);
        acc += bifrost_xxh3_mix16B(p + len - 32, secret + 48, seed);
    }
    acc += bifrost_xxh3_mix16B(p, secret, seed);
    acc += bifrost_xxh3_mix16B(p + len - 16, secret + 16, seed);
    return bifrost_xxh3_avalanche(acc);
}

static inline uint64_t bifrost_xxh3_len_129to240(const uint8_t* p, size_t len, const uint8_t* secret, uint64_t seed) {
    uint64_t acc = (uint64_t)len * 11400714785074694791ULL;
    size_t nb_rounds = len / 16;
    for (size_t i = 0; i < 8; i++) {
        acc += bifrost_xxh3_mix16B(p + 16 * i, secret + 16 * i, seed);
    }
    acc = bifrost_xxh3_avalanche(acc);
    for (size_t i = 8; i < nb_rounds; i++) {
        acc += bifrost_xxh3_mix16B(p + 16 * i, secret + 16 * (i - 8) + 3, seed);
    }
    acc += bifrost_xxh3_mix16B(p + len - 16, secret + 136 - 17, seed);
    return bifrost_xxh3_avalanche(acc);
}

static inline void bifrost_xxh3_acc_512(uint64_t* restrict acc, const uint8_t* restrict stripe, const uint8_t* restrict secret) {
#if BIFROST_HAS_NEON
    for (size_t i = 0; i < 4; i++) {
        uint64x2_t acc_vec  = vld1q_u64(acc + 2 * i);
        uint64x2_t data_vec = vreinterpretq_u64_u8(vld1q_u8(stripe + 16 * i));
        uint64x2_t key_vec  = vreinterpretq_u64_u8(vld1q_u8(secret + 16 * i));
        uint64x2_t data_key = veorq_u64(data_vec, key_vec);
        uint32x2_t lo       = vmovn_u64(data_key);
        uint32x2_t hi       = vshrn_n_u64(data_key, 32);
        uint64x2_t swapped  = vreinterpretq_u64_u32(vrev64q_u32(vreinterpretq_u32_u64(data_vec)));
        acc_vec = vaddq_u64(acc_vec, swapped);
        acc_vec = vmlal_u32(acc_vec, lo, hi);
        vst1q_u64(acc + 2 * i, acc_vec);
    }
#else
    for (size_t i = 0; i < 8; i++) {
        uint64_t dval = bifrost_read64_le(stripe + 8 * i);
        uint64_t dkey = dval ^ bifrost_read64_le(secret + 8 * i);
        acc[i ^ 1] += dval;
        acc[i] += (dkey & 0xFFFFFFFFULL) * (dkey >> 32);
    }
#endif
}

static inline void bifrost_xxh3_scramble(uint64_t* restrict acc, const uint8_t* restrict secret) {
#if BIFROST_HAS_NEON
    const uint32x2_t prime = vdup_n_u32(2654435761U);
    for (size_t i = 0; i < 4; i++) {
        uint64x2_t acc_vec = vld1q_u64(acc + 2 * i);
        uint64x2_t shifted = vshrq_n_u64(acc_vec, 47);
        uint64x2_t data_vec = veorq_u64(acc_vec, shifted);
        uint64x2_t key_vec  = vreinterpretq_u64_u8(vld1q_u8(secret + 16 * i));
        uint64x2_t data_key = veorq_u64(data_vec, key_vec);
        uint32x2_t lo = vmovn_u64(data_key);
        uint32x2_t hi = vshrn_n_u64(data_key, 32);
        uint64x2_t prod_hi = vmull_u32(hi, prime);
        uint64x2_t prod_lo = vmull_u32(lo, prime);
        acc_vec = vaddq_u64(prod_lo, vshlq_n_u64(prod_hi, 32));
        vst1q_u64(acc + 2 * i, acc_vec);
    }
#else
    for (size_t i = 0; i < 8; i++) {
        uint64_t x = acc[i];
        x ^= (x >> 47);
        x ^= bifrost_read64_le(secret + 8 * i);
        x *= 2654435761ULL;
        acc[i] = x;
    }
#endif
}

static inline uint64_t bifrost_xxh3_merge_accs(const uint64_t* acc, const uint8_t* secret, uint64_t start) {
    uint64_t r = start;
    for (size_t i = 0; i < 4; i++) {
        r += bifrost_xxh3_mul128_fold64(
            acc[2 * i] ^ bifrost_read64_le(secret + 16 * i),
            acc[2 * i + 1] ^ bifrost_read64_le(secret + 16 * i + 8));
    }
    return bifrost_xxh3_avalanche(r);
}

static inline uint64_t bifrost_xxh3_64(const void* data, size_t len, uint64_t seed) {
    const uint8_t* p = (const uint8_t*)data;
    if (len <= 16) return bifrost_xxh3_len_0to16(p, len, kBifrostXxh3Secret, seed);
    if (len <= 128) return bifrost_xxh3_len_17to128(p, len, kBifrostXxh3Secret, seed);
    if (len <= 240) return bifrost_xxh3_len_129to240(p, len, kBifrostXxh3Secret, seed);

    uint8_t custom_secret[192];
    const uint8_t* secret = kBifrostXxh3Secret;
    if (seed != 0) {
        for (size_t i = 0; i < 12; i++) {
            uint64_t lo = bifrost_read64_le(kBifrostXxh3Secret + 16 * i) + seed;
            uint64_t hi = bifrost_read64_le(kBifrostXxh3Secret + 16 * i + 8) - seed;
            memcpy(custom_secret + 16 * i, &lo, 8);
            memcpy(custom_secret + 16 * i + 8, &hi, 8);
        }
        secret = custom_secret;
    }

    uint64_t acc[8] = {
        3266489917ULL,
        11400714785074694791ULL,
        14029467366897019727ULL,
        1609587929392839161ULL,
        9650029242287828579ULL,
        2246822519ULL,
        2870177450012600261ULL,
        2654435761ULL
    };

    const size_t stripes_per_block = (192 - 64) / 8; /* 16 stripes = 1024 bytes/block */
    const size_t block_len = 64 * stripes_per_block;
    const size_t nb_blocks = (len - 1) / block_len;

    for (size_t n = 0; n < nb_blocks; n++) {
        for (size_t s = 0; s < stripes_per_block; s++) {
            bifrost_xxh3_acc_512(acc, p + n * block_len + s * 64, secret + s * 8);
        }
        bifrost_xxh3_scramble(acc, secret + 192 - 64);
    }

    const size_t nb_stripes = ((len - 1) - (block_len * nb_blocks)) / 64;
    for (size_t s = 0; s < nb_stripes; s++) {
        bifrost_xxh3_acc_512(acc, p + nb_blocks * block_len + s * 64, secret + s * 8);
    }
    bifrost_xxh3_acc_512(acc, p + len - 64, secret + 192 - 64 - 7);

    return bifrost_xxh3_merge_accs(acc, secret + 11, (uint64_t)len * 11400714785074694791ULL);
}

static inline uint64_t bifrost_hash64(const void* data, size_t len, uint64_t seed) {
    return bifrost_xxh3_64(data, len, seed);
}

#endif /* BIFROST_XXH3_H_ */
