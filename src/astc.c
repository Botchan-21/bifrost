/* Bifröst ASTC LDR subset codec. See include/bifrost/astc.h.
 *
 * Implemented from the Khronos Data Format specification, ASTC
 * chapter: physical block layout, block-mode table, integer sequence
 * encoding (trit/quint packing), endpoint/weight unquantization,
 * weight infill, LDR endpoint modes 8 and 12, void-extent blocks.
 * Pure C11, no allocation, no globals mutated after load.
 */
#include "../include/bifrost/astc.h"

#include <math.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Integer sequence encoding ranges                                    */
/* ------------------------------------------------------------------ */

typedef struct {
    uint16_t max;    /* largest value, range is 0..max */
    uint8_t trits;   /* 0 or 1 */
    uint8_t quints;  /* 0 or 1 */
    uint8_t bits;    /* plain bits per value */
} IseRange;

static const IseRange kRanges[] = {
    {1, 0, 0, 1},   {2, 1, 0, 0},   {3, 0, 0, 2},   {4, 0, 1, 0},
    {5, 1, 0, 1},   {7, 0, 0, 3},   {9, 0, 1, 1},   {11, 1, 0, 2},
    {15, 0, 0, 4},  {19, 0, 1, 2},  {23, 1, 0, 3},  {31, 0, 0, 5},
    {39, 0, 1, 3},  {47, 1, 0, 4},  {63, 0, 0, 6},  {79, 0, 1, 4},
    {95, 1, 0, 5},  {127, 0, 0, 7}, {159, 0, 1, 5}, {191, 1, 0, 6},
    {255, 0, 0, 8},
};
#define NUM_RANGES (sizeof(kRanges) / sizeof(kRanges[0]))

static const IseRange* range_for_max(uint32_t max) {
    for (size_t i = 0; i < NUM_RANGES; i++) {
        if (kRanges[i].max == max) return &kRanges[i];
    }
    return NULL;
}

static uint32_t ise_bits_range(uint32_t count, const IseRange* r) {
    uint32_t bits = count * r->bits;
    if (r->trits) bits += (count * 8u + 4u) / 5u;
    if (r->quints) bits += (count * 7u + 2u) / 3u;
    return bits;
}

uint32_t bifrost_astc_ise_bits(uint32_t count, uint32_t range_max) {
    const IseRange* r = range_for_max(range_max);
    return r ? ise_bits_range(count, r) : 0;
}

/* Largest endpoint range whose encoding fits `remaining_bits`. */
static const IseRange* color_range_for(uint32_t num_values, uint32_t remaining_bits) {
    for (size_t i = NUM_RANGES; i-- > 0;) {
        if (ise_bits_range(num_values, &kRanges[i]) <= remaining_bits) {
            return &kRanges[i];
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* 128-bit block bit access                                            */
/* ------------------------------------------------------------------ */

static uint32_t get_bits(const uint8_t block[16], uint32_t pos, uint32_t count) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t p = pos + i;
        v |= (uint32_t)((block[p >> 3] >> (p & 7u)) & 1u) << i;
    }
    return v;
}

static void put_bits(uint8_t block[16], uint32_t pos, uint32_t count, uint32_t v) {
    for (uint32_t i = 0; i < count; i++) {
        uint32_t p = pos + i;
        if ((v >> i) & 1u) block[p >> 3] |= (uint8_t)(1u << (p & 7u));
    }
}

/* Weight stream grows downward from bit 127: stream bit k is block
 * bit 127-k. Endpoint stream grows upward from bit 17. */
static void put_stream_bit(uint8_t block[16], bool downward, uint32_t base,
                           uint32_t k, uint32_t bit) {
    if (!bit) return;
    uint32_t p = downward ? (127u - k) : (base + k);
    block[p >> 3] |= (uint8_t)(1u << (p & 7u));
}

static uint32_t get_stream_bit(const uint8_t block[16], bool downward,
                               uint32_t base, uint32_t k) {
    uint32_t p = downward ? (127u - k) : (base + k);
    return (block[p >> 3] >> (p & 7u)) & 1u;
}

/* ------------------------------------------------------------------ */
/* Trit/quint packing                                                  */
/*                                                                     */
/* The packed T/Q byte is not a plain base-3/base-5 number; the spec  */
/* defines decoding by bit manipulation. These tables are the exact   */
/* inverse: index is t0 + 3*t1 + 9*t2 + 27*t3 + 81*t4 (resp. quints), */
/* value is a packed byte that spec decoding maps back to those       */
/* trits/quints. Verified exhaustively in the host test.               */
/* ------------------------------------------------------------------ */

static const uint8_t kTritPack[243] = {
    0,1,2,4,5,6,8,9,10,16,17,18,20,21,22,24,
    25,26,3,7,11,19,23,27,12,13,14,32,33,34,36,37,
    38,40,41,42,48,49,50,52,53,54,56,57,58,35,39,43,
    51,55,59,44,45,46,64,65,66,68,69,70,72,73,74,80,
    81,82,84,85,86,88,89,90,67,71,75,83,87,91,76,77,
    78,128,129,130,132,133,134,136,137,138,144,145,146,148,149,150,
    152,153,154,131,135,139,147,151,155,140,141,142,160,161,162,164,
    165,166,168,169,170,176,177,178,180,181,182,184,185,186,163,167,
    171,179,183,187,172,173,174,192,193,194,196,197,198,200,201,202,
    208,209,210,212,213,214,216,217,218,195,199,203,211,215,219,204,
    205,206,96,97,98,100,101,102,104,105,106,112,113,114,116,117,
    118,120,121,122,99,103,107,115,119,123,108,109,110,224,225,226,
    228,229,230,232,233,234,240,241,242,244,245,246,248,249,250,227,
    231,235,243,247,251,236,237,238,28,29,30,60,61,62,92,93,
    94,156,157,158,188,189,190,220,221,222,31,63,95,159,191,223,
    124,125,126,
};
static const uint8_t kQuintPack[125] = {
    0,1,2,3,4,8,9,10,11,12,16,17,18,19,20,24,
    25,26,27,28,5,13,21,29,6,32,33,34,35,36,40,41,
    42,43,44,48,49,50,51,52,56,57,58,59,60,37,45,53,
    61,14,64,65,66,67,68,72,73,74,75,76,80,81,82,83,
    84,88,89,90,91,92,69,77,85,93,22,96,97,98,99,100,
    104,105,106,107,108,112,113,114,115,116,120,121,122,123,124,101,
    109,117,125,30,102,103,70,71,38,110,111,78,79,46,118,119,
    86,87,54,126,127,94,95,62,39,47,55,63,7,
};

/* Spec trit unpacking of the 8 packed bits T. */
static void unpack_trits(uint32_t T, uint32_t t[5]) {
    uint32_t C;
    if (((T >> 2) & 7u) == 7u) {
        C = (((T >> 5) & 7u) << 2) | (T & 3u);
        t[4] = t[3] = 2;
    } else {
        C = T & 31u;
        if (((T >> 5) & 3u) == 3u) {
            t[4] = 2;
            t[3] = (T >> 7) & 1u;
        } else {
            t[4] = (T >> 7) & 1u;
            t[3] = (T >> 5) & 3u;
        }
    }
    if ((C & 3u) == 3u) {
        t[2] = 2;
        t[1] = (C >> 4) & 1u;
        t[0] = (((C >> 3) & 1u) << 1) | (((C >> 2) & 1u) & ~((C >> 3) & 1u));
    } else if (((C >> 2) & 3u) == 3u) {
        t[2] = 2;
        t[1] = 2;
        t[0] = C & 3u;
    } else {
        t[2] = (C >> 4) & 1u;
        t[1] = (C >> 2) & 3u;
        t[0] = (((C >> 1) & 1u) << 1) | ((C & 1u) & ~((C >> 1) & 1u));
    }
}

/* Spec quint unpacking of the 7 packed bits Q. */
static void unpack_quints(uint32_t Q, uint32_t q[3]) {
    if (((Q >> 1) & 3u) == 3u && ((Q >> 5) & 3u) == 0u) {
        q[2] = ((Q & 1u) << 2) | ((((Q >> 4) & 1u) & ~(Q & 1u)) << 1) |
               (((Q >> 3) & 1u) & ~(Q & 1u));
        q[1] = q[0] = 4;
        return;
    }
    uint32_t C;
    if (((Q >> 1) & 3u) == 3u) {
        q[2] = 4;
        C = (((Q >> 3) & 3u) << 3) | (((~(Q >> 5)) & 3u) << 1) | (Q & 1u);
    } else {
        q[2] = (Q >> 5) & 3u;
        C = Q & 31u;
    }
    if ((C & 7u) == 5u) {
        q[1] = 4;
        q[0] = (C >> 3) & 3u;
    } else {
        q[1] = (C >> 3) & 3u;
        q[0] = C & 7u;
    }
}

/* Interleave counts of packed T/Q bits after each value's plain bits,
 * from the spec packing diagrams. */
static const uint8_t kTritInterleave[5] = {2, 2, 1, 2, 1};
static const uint8_t kQuintInterleave[3] = {3, 2, 2};

/* Encode `count` values (each <= range max) into a stream. Only the
 * first ise_bits bits are written; a truncated final group treats
 * missing values as zero, per spec. */
static void ise_encode(uint8_t block[16], bool downward, uint32_t base,
                       const uint16_t* values, uint32_t count,
                       const IseRange* r) {
    uint32_t total = ise_bits_range(count, r);
    uint32_t k = 0;
    uint32_t group = r->trits ? 5u : (r->quints ? 3u : 1u);
    for (uint32_t start = 0; start < count; start += group) {
        uint32_t packed = 0;
        if (r->trits) {
            uint32_t idx = 0, mul = 1;
            for (uint32_t i = 0; i < 5; i++) {
                uint32_t v = (start + i < count) ? values[start + i] : 0;
                idx += (r->bits ? (v >> r->bits) : v) * mul;
                mul *= 3u;
            }
            packed = kTritPack[idx];
        } else if (r->quints) {
            uint32_t idx = 0, mul = 1;
            for (uint32_t i = 0; i < 3; i++) {
                uint32_t v = (start + i < count) ? values[start + i] : 0;
                idx += (r->bits ? (v >> r->bits) : v) * mul;
                mul *= 5u;
            }
            packed = kQuintPack[idx];
        }
        uint32_t packed_pos = 0;
        for (uint32_t i = 0; i < group; i++) {
            uint32_t v = (start + i < count) ? values[start + i] : 0;
            uint32_t m = r->bits ? (v & ((1u << r->bits) - 1u)) : 0;
            for (uint32_t b = 0; b < r->bits && k < total; b++, k++) {
                put_stream_bit(block, downward, base, k, (m >> b) & 1u);
            }
            if (r->trits || r->quints) {
                uint32_t n = r->trits ? kTritInterleave[i] : kQuintInterleave[i];
                for (uint32_t b = 0; b < n && k < total; b++, k++) {
                    put_stream_bit(block, downward, base, k,
                                   (packed >> (packed_pos + b)) & 1u);
                }
                packed_pos += n;
            }
        }
    }
}

static void ise_decode(const uint8_t block[16], bool downward, uint32_t base,
                       uint16_t* values, uint32_t count, const IseRange* r) {
    uint32_t total = ise_bits_range(count, r);
    uint32_t k = 0;
    uint32_t group = r->trits ? 5u : (r->quints ? 3u : 1u);
    for (uint32_t start = 0; start < count; start += group) {
        uint32_t mvals[5] = {0, 0, 0, 0, 0};
        uint32_t packed = 0, packed_pos = 0;
        for (uint32_t i = 0; i < group; i++) {
            for (uint32_t b = 0; b < r->bits; b++, k++) {
                if (k < total) {
                    mvals[i] |= get_stream_bit(block, downward, base, k) << b;
                }
            }
            if (r->trits || r->quints) {
                uint32_t n = r->trits ? kTritInterleave[i] : kQuintInterleave[i];
                for (uint32_t b = 0; b < n; b++, k++) {
                    if (k < total) {
                        packed |= get_stream_bit(block, downward, base, k)
                                  << (packed_pos + b);
                    }
                }
                packed_pos += n;
            }
        }
        uint32_t tq[5] = {0, 0, 0, 0, 0};
        if (r->trits) unpack_trits(packed, tq);
        if (r->quints) unpack_quints(packed, tq);
        for (uint32_t i = 0; i < group && start + i < count; i++) {
            values[start + i] = (uint16_t)((tq[i] << r->bits) | mvals[i]);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Unquantization (spec tables). The low bit of the plain-bits part   */
/* is the most significant bit of the unquantized value; ordering of  */
/* stored values is deliberately scrambled.                           */
/* ------------------------------------------------------------------ */

/* B-pattern construction: x holds the plain bits above the low bit.
 * Patterns are the spec's 9-bit (color) / 7-bit (weight) strings. */
static uint32_t color_b_pattern(const IseRange* r, uint32_t m) {
    uint32_t x = m >> 1;
    if (r->trits) {
        switch (r->max) {
            case 5: return 0;
            case 11: return (x << 8) | (x << 4) | (x << 2) | (x << 1);
            case 23: return (x << 7) | (x << 2) | x;
            case 47: return (x << 6) | x;
            case 95: return (x << 5) | (x >> 2);
            case 191: return (x << 4) | (x >> 4);
            default: return 0;
        }
    }
    switch (r->max) {
        case 9: return 0;
        case 19: return (x << 8) | (x << 3) | (x << 2);
        case 39: return (x << 7) | (x << 1) | (x >> 1);
        case 79: return (x << 6) | (x >> 1);
        case 159: return (x << 5) | (x >> 3);
        default: return 0;
    }
}

static uint32_t color_c_value(const IseRange* r) {
    if (r->trits) {
        switch (r->max) {
            case 5: return 204;
            case 11: return 93;
            case 23: return 44;
            case 47: return 22;
            case 95: return 11;
            case 191: return 5;
            default: return 0;
        }
    }
    switch (r->max) {
        case 9: return 113;
        case 19: return 54;
        case 39: return 26;
        case 79: return 13;
        case 159: return 6;
        default: return 0;
    }
}

/* Stored endpoint value -> 0..255. */
static uint32_t unquant_color(uint32_t v, const IseRange* r) {
    if (!r->trits && !r->quints) {
        /* Bit replication from the most significant bit. */
        if (r->bits >= 8) return v & 0xFFu;
        uint32_t out = 0;
        int filled = 0;
        while (filled < 8) {
            out = (out << r->bits) | v;
            filled += r->bits;
        }
        return (out >> (filled - 8)) & 0xFFu;
    }
    uint32_t m = r->bits ? (v & ((1u << r->bits) - 1u)) : 0;
    uint32_t d = r->bits ? (v >> r->bits) : v;
    uint32_t a = (m & 1u) ? 0x1FFu : 0u;
    uint32_t t = d * color_c_value(r) + color_b_pattern(r, m);
    t ^= a;
    return ((a & 0x80u) | (t >> 2)) & 0xFFu;
}

/* Stored weight value -> 0..64. */
static uint32_t unquant_weight(uint32_t v, const IseRange* r) {
    uint32_t t;
    if (!r->trits && !r->quints) {
        if (r->bits >= 5) {
            t = v & 31u;
            t = (t << 1) | (t >> 4); /* 5-bit replication to 0..63 */
        } else if (r->bits == 0) {
            t = 0;
        } else {
            uint32_t out = 0;
            int filled = 0;
            while (filled < 6) {
                out = (out << r->bits) | v;
                filled += r->bits;
            }
            t = (out >> (filled - 6)) & 63u;
        }
    } else if (r->max == 2) {
        static const uint8_t kT[3] = {0, 32, 63};
        t = kT[v];
    } else if (r->max == 4) {
        static const uint8_t kQ[5] = {0, 16, 32, 47, 63};
        t = kQ[v];
    } else {
        uint32_t m = r->bits ? (v & ((1u << r->bits) - 1u)) : 0;
        uint32_t d = r->bits ? (v >> r->bits) : v;
        uint32_t x = m >> 1;
        uint32_t b = 0, c = 0;
        if (r->trits) {
            switch (r->max) {
                case 5: c = 50; break;
                case 11: c = 23; b = (x << 6) | (x << 2) | x; break;
                case 23: c = 11; b = (x << 5) | x; break;
                default: break;
            }
        } else {
            switch (r->max) {
                case 9: c = 28; break;
                case 19: c = 13; b = (x << 6) | (x << 1); break;
                default: break;
            }
        }
        uint32_t a = (m & 1u) ? 0x7Fu : 0u;
        t = d * c + b;
        t ^= a;
        t = (a & 0x20u) | (t >> 2);
    }
    if (t > 32u) t += 1u; /* expand 0..63 to 0..64 */
    return t;
}

#include "astc_tables.h"
};

static uint32_t quantize_nearest(uint32_t target, const IseRange* r, bool weight) {
    size_t idx = (size_t)(r - kRanges);
    if (weight) return kWeightQuant[idx][target > 64 ? 64 : target];
    return kColorQuant[idx][target > 255 ? 255 : target];
}

/* ------------------------------------------------------------------ */
/* Block mode (weight grid + weight range)                             */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t gw, gh;   /* weight grid dimensions */
    uint32_t wmax;     /* weight range maximum */
    bool dual_plane;
    bool valid;
    bool void_extent;
} BlockMode;

/* Weight range from (P, rho): spec weight-range table. */
static uint32_t weight_max_for(uint32_t p, uint32_t rho) {
    static const int8_t kTable[2][8] = {
        {-1, -1, 1, 2, 3, 4, 5, 7},
        {-1, -1, 9, 11, 15, 19, 23, 31},
    };
    int v = kTable[p & 1u][rho & 7u];
    return v < 0 ? 0 : (uint32_t)v;
}

static bool rho_for_weight_max(uint32_t wmax, uint32_t* p, uint32_t* rho) {
    for (uint32_t pp = 0; pp < 2; pp++) {
        for (uint32_t rr = 2; rr < 8; rr++) {
            if (weight_max_for(pp, rr) == wmax) {
                *p = pp;
                *rho = rr;
                return true;
            }
        }
    }
    return false;
}

static BlockMode decode_block_mode(uint32_t mode) {
    BlockMode bm;
    memset(&bm, 0, sizeof(bm));
    if ((mode & 0x1FFu) == 0x1FCu) {
        bm.void_extent = true;
        bm.valid = true;
        return bm;
    }
    uint32_t a = (mode >> 5) & 3u;
    uint32_t b = (mode >> 7) & 3u;
    uint32_t rho, p = (mode >> 9) & 1u;
    bm.dual_plane = ((mode >> 10) & 1u) != 0;
    if ((mode & 3u) != 0) {
        /* rho[2..1] in bits [1..0], rho[0] in bit 4 */
        rho = ((mode & 3u) << 1) | ((mode >> 4) & 1u);
        switch ((mode >> 2) & 3u) {
            case 0: bm.gw = b + 4; bm.gh = a + 2; break;
            case 1: bm.gw = b + 8; bm.gh = a + 2; break;
            case 2: bm.gw = a + 2; bm.gh = b + 8; break;
            default:
                if ((mode >> 8) & 1u) {
                    bm.gw = ((mode >> 7) & 1u) + 2;
                    bm.gh = a + 2;
                } else {
                    bm.gw = a + 2;
                    bm.gh = ((mode >> 7) & 1u) + 6;
                }
                break;
        }
    } else {
        /* rho[2..1] in bits [3..2], rho[0] in bit 4 */
        rho = (((mode >> 2) & 3u) << 1) | ((mode >> 4) & 1u);
        uint32_t hi = (mode >> 5) & 0xFu;
        if ((hi & 0xCu) == 0) {
            if ((mode & 0xFu) == 0) return bm; /* reserved */
            bm.gw = 12;
            bm.gh = a + 2;
        } else if ((hi & 0xCu) == 4u) {
            bm.gw = a + 2;
            bm.gh = 12;
        } else if (hi == 0xCu) {
            bm.gw = 6;
            bm.gh = 10;
        } else if (hi == 0xDu) {
            bm.gw = 10;
            bm.gh = 6;
        } else { /* (hi & 0xC) == 8: A6_B6, P=0, no dual plane */
            bm.gw = a + 6;
            bm.gh = ((mode >> 9) & 3u) + 6;
            p = 0;
            bm.dual_plane = false;
        }
    }
    bm.wmax = weight_max_for(p, rho);
    if (bm.wmax == 0) return bm;
    bm.valid = true;
    return bm;
}

/* Encode grid+range into the 11-bit block mode. Only the shapes the
 * encoder uses; returns false for anything else. */
static bool encode_block_mode(uint32_t gw, uint32_t gh, uint32_t wmax,
                              uint32_t* out_mode) {
    uint32_t p, rho;
    if (!rho_for_weight_max(wmax, &p, &rho)) return false;
    uint32_t mode = 0;
    if (gw >= 6 && gw <= 9 && gh >= 6 && gh <= 9) {
        /* A6_B6: P and dual-plane are not available. */
        if (p != 0) return false;
        mode = ((gh - 6) << 9) | (2u << 7) | ((gw - 6) << 5) |
               ((rho & 1u) << 4) | ((rho >> 1) << 2);
    } else if (gw >= 4 && gw <= 7 && gh >= 2 && gh <= 5) {
        mode = (p << 9) | ((gw - 4) << 7) | ((gh - 2) << 5) |
               ((rho & 1u) << 4) | (0u << 2) | (rho >> 1);
    } else if (gw >= 2 && gw <= 3 && gh >= 2 && gh <= 5) {
        mode = (p << 9) | (1u << 8) | ((gw - 2) << 7) | ((gh - 2) << 5) |
               ((rho & 1u) << 4) | (3u << 2) | (rho >> 1);
    } else if (gw >= 2 && gw <= 5 && gh >= 6 && gh <= 7) {
        mode = (p << 9) | ((gh - 6) << 7) | ((gw - 2) << 5) |
               ((rho & 1u) << 4) | (3u << 2) | (rho >> 1);
    } else {
        return false;
    }
    /* Self-check against the decoder table. */
    BlockMode bm = decode_block_mode(mode);
    if (!bm.valid || bm.dual_plane || bm.gw != gw || bm.gh != gh ||
        bm.wmax != wmax) {
        return false;
    }
    *out_mode = mode;
    return true;
}

/* ------------------------------------------------------------------ */
/* Decoder (subset)                                                    */
/* ------------------------------------------------------------------ */

/* Effective 0..64 weight per texel after bilinear infill. */
static void infill_weights(const uint32_t* grid, uint32_t gw, uint32_t gh,
                           uint32_t bw, uint32_t bh, uint32_t* out) {
    uint32_t ds = (1024u + bw / 2u) / (bw - 1u);
    uint32_t dt = (1024u + bh / 2u) / (bh - 1u);
    for (uint32_t y = 0; y < bh; y++) {
        for (uint32_t x = 0; x < bw; x++) {
            uint32_t gs = (ds * x * (gw - 1u) + 32u) >> 6;
            uint32_t gt = (dt * y * (gh - 1u) + 32u) >> 6;
            uint32_t js = gs >> 4, fs = gs & 15u;
            uint32_t jt = gt >> 4, ft = gt & 15u;
            /* Spec indexes the grid linearly; at the far edge js/gt
             * reach gw-1/gh-1 with fs/ft == 0, so the out-of-row
             * corners carry zero weight. Callers pad the grid. */
            uint32_t p00 = grid[jt * gw + js];
            uint32_t p01 = grid[jt * gw + js + 1];
            uint32_t p10 = grid[(jt + 1) * gw + js];
            uint32_t p11 = grid[(jt + 1) * gw + js + 1];
            uint32_t w11 = (fs * ft + 8u) >> 4;
            uint32_t w10 = ft - w11;
            uint32_t w01 = fs - w11;
            uint32_t w00 = 16u - fs - ft + w11;
            out[y * bw + x] =
                (p00 * w00 + p01 * w01 + p10 * w10 + p11 * w11 + 8u) >> 4;
        }
    }
}

static void blue_contract(uint32_t e[4]) {
    e[0] = (e[0] + e[2]) >> 1;
    e[1] = (e[1] + e[2]) >> 1;
}

bool bifrost_astc_decode_block(const uint8_t block[16], uint32_t bw, uint32_t bh,
                               uint8_t* rgba) {
    if (!block || !rgba || bw < 4 || bh < 4 || bw > 12 || bh > 12) return false;
    BlockMode bm = decode_block_mode(get_bits(block, 0, 11));
    if (!bm.valid) return false;
    if (bm.void_extent) {
        if (get_bits(block, 9, 1) != 0) return false; /* HDR: outside subset */
        if (get_bits(block, 10, 2) != 3u) return false;
        uint32_t c[4];
        for (int i = 0; i < 4; i++) {
            c[i] = get_bits(block, 64u + 16u * (uint32_t)i, 16) >> 8;
        }
        for (uint32_t i = 0; i < bw * bh; i++) {
            rgba[i * 4 + 0] = (uint8_t)c[0];
            rgba[i * 4 + 1] = (uint8_t)c[1];
            rgba[i * 4 + 2] = (uint8_t)c[2];
            rgba[i * 4 + 3] = (uint8_t)c[3];
        }
        return true;
    }
    if (bm.dual_plane) return false;
    if (bm.gw > bw || bm.gh > bh || bm.gw < 2 || bm.gh < 2) return false;
    if (get_bits(block, 11, 2) != 0) return false; /* single partition only */
    uint32_t cem = get_bits(block, 13, 4);
    if (cem != 8 && cem != 12) return false;
    uint32_t num_values = (cem == 8) ? 6u : 8u;
    const IseRange* wrange = range_for_max(bm.wmax);
    uint32_t num_weights = bm.gw * bm.gh;
    if (num_weights > 64) return false;
    uint32_t weight_bits = ise_bits_range(num_weights, wrange);
    if (weight_bits < 24 || weight_bits > 96) return false;
    uint32_t remaining = 128u - 17u - weight_bits;
    /* Illegal encoding: color range would fall below 0..5. */
    if (remaining < (13u * num_values + 4u) / 5u) return false;
    const IseRange* crange = color_range_for(num_values, remaining);
    if (!crange) return false;

    uint16_t cvals[8];
    ise_decode(block, false, 17, cvals, num_values, crange);
    uint32_t v[8];
    for (uint32_t i = 0; i < num_values; i++) v[i] = unquant_color(cvals[i], crange);

    uint32_t e0[4], e1[4];
    uint32_t s0 = v[0] + v[2] + v[4];
    uint32_t s1 = v[1] + v[3] + v[5];
    if (s1 >= s0) {
        e0[0] = v[0]; e0[1] = v[2]; e0[2] = v[4];
        e1[0] = v[1]; e1[1] = v[3]; e1[2] = v[5];
        e0[3] = (cem == 12) ? v[6] : 255u;
        e1[3] = (cem == 12) ? v[7] : 255u;
    } else {
        e0[0] = v[1]; e0[1] = v[3]; e0[2] = v[5];
        e1[0] = v[0]; e1[1] = v[2]; e1[2] = v[4];
        e0[3] = (cem == 12) ? v[7] : 255u;
        e1[3] = (cem == 12) ? v[6] : 255u;
        blue_contract(e0);
        blue_contract(e1);
    }

    uint16_t wvals[64];
    ise_decode(block, true, 0, wvals, num_weights, wrange);
    uint32_t grid[64 + 16];
    memset(grid, 0, sizeof(grid));
    for (uint32_t i = 0; i < num_weights; i++) {
        grid[i] = unquant_weight(wvals[i], wrange);
    }
    uint32_t eff[144];
    infill_weights(grid, bm.gw, bm.gh, bw, bh, eff);

    for (uint32_t i = 0; i < bw * bh; i++) {
        uint32_t w = eff[i];
        for (int c = 0; c < 4; c++) {
            uint32_t c0 = (e0[c] << 8) | e0[c];
            uint32_t c1 = (e1[c] << 8) | e1[c];
            uint32_t out16 = (c0 * (64u - w) + c1 * w + 32u) / 64u;
            rgba[i * 4 + c] = (uint8_t)(out16 >> 8);
        }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Encoder                                                             */
/*                                                                     */
/* Per block: PCA endpoint line in RGB(A), a small set of weight-grid  */
/* shapes/ranges, endpoint refinement by least squares against the    */
/* quantized weights, exact decoded-SSE evaluation for every          */
/* candidate. Constant blocks use void-extent (exact).                */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t gw, gh, wmax;
} Candidate;

static const Candidate kCandidates4x4[] = {
    {4, 4, 11}, {3, 3, 31},
};
static const Candidate kCandidates6x6[] = {
    {6, 6, 3}, {4, 4, 11}, {5, 5, 3}, {6, 6, 2},
};

typedef struct {
    float e0[4], e1[4]; /* endpoint line, 0..255 */
} EndpointLine;

/* Principal axis of the texel colors (channels = 3 or 4). */
static EndpointLine pca_line(const uint8_t* rgba, uint32_t n, int channels) {
    float mean[4] = {0, 0, 0, 0};
    for (uint32_t i = 0; i < n; i++) {
        for (int c = 0; c < channels; c++) mean[c] += rgba[i * 4 + c];
    }
    for (int c = 0; c < channels; c++) mean[c] /= n;
    float cov[4][4] = {{0}};
    for (uint32_t i = 0; i < n; i++) {
        float d[4];
        for (int c = 0; c < 4; c++) {
            d[c] = (c < channels) ? rgba[i * 4 + c] - mean[c] : 0.0;
        }
        for (int a = 0; a < channels; a++) {
            for (int b = 0; b < channels; b++) cov[a][b] += d[a] * d[b];
        }
    }
    float axis[4] = {1, 0, 0, 0};
    /* Seed with the largest-variance channel to avoid a degenerate
     * start when the block varies in one channel only. */
    int seed = 0;
    for (int c = 1; c < channels; c++) {
        if (cov[c][c] > cov[seed][seed]) seed = c;
    }
    axis[0] = axis[1] = axis[2] = axis[3] = 0;
    axis[seed] = 1.0;
    for (int iter = 0; iter < 10; iter++) {
        float next[4] = {0, 0, 0, 0};
        for (int a = 0; a < channels; a++) {
            for (int b = 0; b < channels; b++) next[a] += cov[a][b] * axis[b];
        }
        float len = 0;
        for (int c = 0; c < channels; c++) len += next[c] * next[c];
        len = sqrtf(len);
        if (len < 1e-9) break;
        for (int c = 0; c < 4; c++) axis[c] = next[c] / len;
    }
    float tmin = 1e30, tmax = -1e30;
    for (uint32_t i = 0; i < n; i++) {
        float t = 0;
        for (int c = 0; c < channels; c++) {
            t += (rgba[i * 4 + c] - mean[c]) * axis[c];
        }
        if (t < tmin) tmin = t;
        if (t > tmax) tmax = t;
    }
    EndpointLine line;
    for (int c = 0; c < 4; c++) {
        float m = (c < channels) ? mean[c] : 255.0;
        float a = (c < channels) ? axis[c] : 0.0;
        line.e0[c] = m + a * tmin;
        line.e1[c] = m + a * tmax;
    }
    return line;
}

static float clamp255(float v) {
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

/* Evaluate one candidate exactly as the decoder would produce it.
 * Fills quantized endpoint values and grid weights; returns SSE. */
static float eval_candidate(const uint8_t* rgba, uint32_t bw, uint32_t bh,
                             int channels, EndpointLine line,
                             const Candidate* cand,
                             uint16_t* out_cvals, uint16_t* out_wvals,
                             const IseRange** out_crange) {
    uint32_t n = bw * bh;
    uint32_t num_values = (channels == 3) ? 6u : 8u;
    const IseRange* wrange = range_for_max(cand->wmax);
    uint32_t weight_bits = ise_bits_range(cand->gw * cand->gh, wrange);
    const IseRange* crange = color_range_for(num_values, 128u - 17u - weight_bits);
    *out_crange = crange;
    if (!crange) return 1e30;

    /* Infill coefficients: effective weight of each texel as a linear
     * combination of grid weights is handled by evaluating infill on
     * unit grids once per candidate shape. For grid == footprint the
     * mapping is the identity. We instead assign grid weights from
     * the texels nearest each grid point, then refine endpoints
     * against the true infilled weights. */
    float best_sse = 1e30;
    uint16_t best_cvals[8] = {0};
    uint16_t best_wvals[64] = {0};

    for (int refine = 0; refine < 2; refine++) {
        /* Order endpoints so decoder takes the direct (non-blue-
         * contract) branch: sum(e1) >= sum(e0) over RGB. */
        float s0 = line.e0[0] + line.e0[1] + line.e0[2];
        float s1 = line.e1[0] + line.e1[1] + line.e1[2];
        if (s1 < s0) {
            for (int c = 0; c < 4; c++) {
                float tmp = line.e0[c];
                line.e0[c] = line.e1[c];
                line.e1[c] = tmp;
            }
        }
        /* Quantize endpoints. */
        uint32_t qe0[4], qe1[4];
        uint16_t cvals[8];
        for (int c = 0; c < channels; c++) {
            uint32_t t0 = (uint32_t)(clamp255(line.e0[c]) + 0.5);
            uint32_t t1 = (uint32_t)(clamp255(line.e1[c]) + 0.5);
            cvals[c * 2 + 0] = (uint16_t)quantize_nearest(t0, crange, false);
            cvals[c * 2 + 1] = (uint16_t)quantize_nearest(t1, crange, false);
            qe0[c] = kColorUnquant[crange - kRanges][cvals[c * 2 + 0]];
            qe1[c] = kColorUnquant[crange - kRanges][cvals[c * 2 + 1]];
        }
        if (channels == 3) {
            qe0[3] = qe1[3] = 255;
        }
        /* If quantization flipped the sum order, swap stored pairs
         * (weights are assigned after, against qe0/qe1). */
        if (qe1[0] + qe1[1] + qe1[2] < qe0[0] + qe0[1] + qe0[2]) {
            for (int c = 0; c < channels; c++) {
                uint16_t tmp = cvals[c * 2];
                cvals[c * 2] = cvals[c * 2 + 1];
                cvals[c * 2 + 1] = tmp;
                uint32_t t = qe0[c];
                qe0[c] = qe1[c];
                qe1[c] = t;
            }
        }

        /* Assign grid weights: project the texel nearest each grid
         * point onto the endpoint line. */
        float dir[4];
        float dir_len2 = 0;
        for (int c = 0; c < channels; c++) {
            dir[c] = (float)qe1[c] - (float)qe0[c];
            dir_len2 += dir[c] * dir[c];
        }
        uint16_t wvals[64];
        uint32_t grid[64 + 16];
        memset(grid, 0, sizeof(grid));
        for (uint32_t gy = 0; gy < cand->gh; gy++) {
            for (uint32_t gx = 0; gx < cand->gw; gx++) {
                uint32_t tx = (cand->gw == 1) ? 0
                    : (gx * (bw - 1) + (cand->gw - 1) / 2) / (cand->gw - 1);
                uint32_t ty = (cand->gh == 1) ? 0
                    : (gy * (bh - 1) + (cand->gh - 1) / 2) / (cand->gh - 1);
                const uint8_t* px = rgba + (ty * bw + tx) * 4;
                float t = 0;
                if (dir_len2 > 1e-9) {
                    for (int c = 0; c < channels; c++) {
                        t += (px[c] - (float)qe0[c]) * dir[c];
                    }
                    t /= dir_len2;
                }
                uint32_t target;
                if (t <= 0) target = 0;
                else if (t >= 1) target = 64;
                else target = (uint32_t)(t * 64.0 + 0.5);
                uint32_t wv = quantize_nearest(target, wrange, true);
                wvals[gy * cand->gw + gx] = (uint16_t)wv;
                grid[gy * cand->gw + gx] = kWeightUnquant[wrange - kRanges][wv];
            }
        }
        uint32_t eff[36];
        if (cand->gw == bw && cand->gh == bh) {
            memcpy(eff, grid, n * sizeof(uint32_t));
        } else {
            infill_weights(grid, cand->gw, cand->gh, bw, bh, eff);
        }

        /* Exact SSE through decoder interpolation. */
        float sse = 0;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t w = eff[i];
            for (int c = 0; c < channels; c++) {
                uint32_t c0 = (qe0[c] << 8) | qe0[c];
                uint32_t c1 = (qe1[c] << 8) | qe1[c];
                uint32_t out = ((c0 * (64u - w) + c1 * w + 32u) / 64u) >> 8;
                int err = (int)out - (int)rgba[i * 4 + c];
                sse += (float)(err * err);
            }
        }
        if (sse < best_sse) {
            best_sse = sse;
            memcpy(best_cvals, cvals, sizeof(best_cvals));
            memcpy(best_wvals, wvals, sizeof(best_wvals));
        }

        /* Least-squares endpoint refit given effective weights:
         * color ~= e0*(1-t) + e1*t with t = eff/64. */
        float s_tt = 0, s_t = 0, s_1mt = 0, s_1mt2 = 0, s_t1mt = 0;
        float rhs0[4] = {0, 0, 0, 0}, rhs1[4] = {0, 0, 0, 0};
        for (uint32_t i = 0; i < n; i++) {
            float t = eff[i] / 64.0;
            s_tt += t * t;
            s_t += t;
            s_1mt += 1.0 - t;
            s_1mt2 += (1.0 - t) * (1.0 - t);
            s_t1mt += t * (1.0 - t);
            for (int c = 0; c < channels; c++) {
                rhs0[c] += (1.0 - t) * rgba[i * 4 + c];
                rhs1[c] += t * rgba[i * 4 + c];
            }
        }
        float det = s_1mt2 * s_tt - s_t1mt * s_t1mt;
        if (det < 1e-9) break;
        EndpointLine next = line;
        for (int c = 0; c < channels; c++) {
            next.e0[c] = (rhs0[c] * s_tt - rhs1[c] * s_t1mt) / det;
            next.e1[c] = (rhs1[c] * s_1mt2 - rhs0[c] * s_t1mt) / det;
        }
        (void)s_t;
        (void)s_1mt;
        line = next;
    }
    memcpy(out_cvals, best_cvals, sizeof(best_cvals));
    memcpy(out_wvals, best_wvals, sizeof(best_wvals));
    return best_sse;
}

bool bifrost_astc_encode_block(const uint8_t* rgba, uint32_t bw, uint32_t bh,
                               uint8_t out_block[16]) {
    if (!rgba || !out_block) return false;
    if (!((bw == 4 && bh == 4) || (bw == 6 && bh == 6))) return false;
    uint32_t n = bw * bh;
    memset(out_block, 0, 16);

    bool constant = true, alpha_opaque = true;
    for (uint32_t i = 0; i < n; i++) {
        if (memcmp(rgba + i * 4, rgba, 4) != 0) constant = false;
        if (rgba[i * 4 + 3] != 255) alpha_opaque = false;
    }
    if (constant) {
        /* Void-extent, LDR, extent ignored (all coordinates 1s). */
        put_bits(out_block, 0, 9, 0x1FCu);
        put_bits(out_block, 9, 1, 0); /* LDR */
        put_bits(out_block, 10, 2, 3u);
        for (uint32_t p = 12; p < 64; p++) put_bits(out_block, p, 1, 1u);
        for (int c = 0; c < 4; c++) {
            uint32_t v16 = ((uint32_t)rgba[c] << 8) | rgba[c];
            put_bits(out_block, 64u + 16u * (uint32_t)c, 16, v16);
        }
        return true;
    }

    int channels = alpha_opaque ? 3 : 4;
    EndpointLine line = pca_line(rgba, n, channels);
    const Candidate* cands = (bw == 4) ? kCandidates4x4 : kCandidates6x6;
    size_t num_cands = (bw == 4) ? sizeof(kCandidates4x4) / sizeof(Candidate)
                                 : sizeof(kCandidates6x6) / sizeof(Candidate);
    float best_sse = 1e30;
    const Candidate* best = NULL;
    uint16_t best_cvals[8] = {0};
    uint16_t best_wvals[64] = {0};
    const IseRange* best_crange = NULL;
    for (size_t i = 0; i < num_cands; i++) {
        uint16_t cvals[8] = {0}, wvals[64] = {0};
        const IseRange* crange = NULL;
        float sse = eval_candidate(rgba, bw, bh, channels, line, &cands[i],
                                    cvals, wvals, &crange);
        if (sse < best_sse) {
            best_sse = sse;
            best = &cands[i];
            memcpy(best_cvals, cvals, sizeof(best_cvals));
            memcpy(best_wvals, wvals, sizeof(best_wvals));
            best_crange = crange;
        }
    }
    if (!best || !best_crange) return false;

    uint32_t mode;
    if (!encode_block_mode(best->gw, best->gh, best->wmax, &mode)) return false;
    put_bits(out_block, 0, 11, mode);
    put_bits(out_block, 11, 2, 0); /* one partition */
    put_bits(out_block, 13, 4, channels == 3 ? 8u : 12u);
    ise_encode(out_block, false, 17, best_cvals, channels == 3 ? 6u : 8u,
               best_crange);
    ise_encode(out_block, true, 0, best_wvals, best->gw * best->gh,
               range_for_max(best->wmax));
    return true;
}
