/*
 * Self-contained fast 64-bit content hash (XXH64-compatible avalanche constants)
 * for Bifröst persistent texture & SPIR-V disk caches.
 */
#ifndef BIFROST_XXH3_H_
#define BIFROST_XXH3_H_

#include <stddef.h>
#include <stdint.h>

static inline uint64_t bifrost_rotl64(uint64_t x, int r) {
    return (x << r) | (x >> (64 - r));
}

static inline uint64_t bifrost_read64_le(const uint8_t* p) {
    return ((uint64_t)p[0]) |
           ((uint64_t)p[1] << 8) |
           ((uint64_t)p[2] << 16) |
           ((uint64_t)p[3] << 24) |
           ((uint64_t)p[4] << 32) |
           ((uint64_t)p[5] << 40) |
           ((uint64_t)p[6] << 48) |
           ((uint64_t)p[7] << 56);
}

static inline uint32_t bifrost_read32_le(const uint8_t* p) {
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline uint64_t bifrost_xxh64_round(uint64_t acc, uint64_t input) {
    const uint64_t PRIME64_2 = 14029467366897019727ULL;
    const uint64_t PRIME64_1 = 11400714785074694791ULL;
    acc += input * PRIME64_2;
    acc = bifrost_rotl64(acc, 31);
    acc *= PRIME64_1;
    return acc;
}

static inline uint64_t bifrost_xxh64_merge(uint64_t acc, uint64_t val) {
    const uint64_t PRIME64_1 = 11400714785074694791ULL;
    const uint64_t PRIME64_4 = 9650029242287828579ULL;
    val = bifrost_xxh64_round(0, val);
    acc ^= val;
    acc = acc * PRIME64_1 + PRIME64_4;
    return acc;
}

static inline uint64_t bifrost_hash64(const void* data, size_t len, uint64_t seed) {
    const uint64_t P1 = 11400714785074694791ULL;
    const uint64_t P2 = 14029467366897019727ULL;
    const uint64_t P3 = 1609587929392839161ULL;
    const uint64_t P4 = 9650029242287828579ULL;
    const uint64_t P5 = 2870177450012600261ULL;

    const uint8_t* p = (const uint8_t*)data;
    const uint8_t* const end = p + len;
    uint64_t h64;

    if (len >= 32) {
        const uint8_t* const limit = end - 32;
        uint64_t v1 = seed + P1 + P2;
        uint64_t v2 = seed + P2;
        uint64_t v3 = seed + 0;
        uint64_t v4 = seed - P1;
        do {
            v1 = bifrost_xxh64_round(v1, bifrost_read64_le(p));      p += 8;
            v2 = bifrost_xxh64_round(v2, bifrost_read64_le(p));      p += 8;
            v3 = bifrost_xxh64_round(v3, bifrost_read64_le(p));      p += 8;
            v4 = bifrost_xxh64_round(v4, bifrost_read64_le(p));      p += 8;
        } while (p <= limit);

        h64 = bifrost_rotl64(v1, 1) + bifrost_rotl64(v2, 7) +
              bifrost_rotl64(v3, 12) + bifrost_rotl64(v4, 18);
        h64 = bifrost_xxh64_merge(h64, v1);
        h64 = bifrost_xxh64_merge(h64, v2);
        h64 = bifrost_xxh64_merge(h64, v3);
        h64 = bifrost_xxh64_merge(h64, v4);
    } else {
        h64 = seed + P5;
    }

    h64 += (uint64_t)len;

    while (p + 8 <= end) {
        uint64_t k1 = bifrost_xxh64_round(0, bifrost_read64_le(p));
        h64 ^= k1;
        h64 = bifrost_rotl64(h64, 27) * P1 + P4;
        p += 8;
    }
    if (p + 4 <= end) {
        h64 ^= (uint64_t)(bifrost_read32_le(p)) * P1;
        h64 = bifrost_rotl64(h64, 23) * P2 + P3;
        p += 4;
    }
    while (p < end) {
        h64 ^= ((uint64_t)(*p)) * P5;
        h64 = bifrost_rotl64(h64, 11) * P1;
        p++;
    }

    h64 ^= h64 >> 33;
    h64 *= P2;
    h64 ^= h64 >> 29;
    h64 *= P3;
    h64 ^= h64 >> 32;
    return h64;
}

#endif /* BIFROST_XXH3_H_ */
