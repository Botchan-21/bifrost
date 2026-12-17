/*
 * Bifröst Clean-Room C11 Reference CPU BC1..BC7 Decoder (`src/bcn_cpu_ref.c`).
 *
 * Serves two critical roles:
 *   1. Runtime `BIFROST_BCN_CPU_FALLBACK` (`BIFROST_BCN_MODE=cpu`) when debugging or running
 *      without GPU compute staging.
 *   2. Golden Reference Oracle for our certification test suite across all 14 BCn formats,
 *      all 14 BC6H HDR modes, and all 8 BC7 BPTC modes.
 */
#include "../include/bifrost/bifrost.h"

#include <math.h>
#include <string.h>

uint32_t bifrost_bcn_block_bytes(VkFormat src_fmt) {
    switch (src_fmt) {
        case VK_FORMAT_BC1_RGB_UNORM_BLOCK:
        case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
        case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
        case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
        case VK_FORMAT_BC4_UNORM_BLOCK:
        case VK_FORMAT_BC4_SNORM_BLOCK:
            return 8U;
        default:
            return 16U;
    }
}

static const uint32_t kWeights2[4]  = { 0, 21, 43, 64 };
static const uint32_t kWeights3[8]  = { 0, 9, 18, 27, 37, 46, 55, 64 };
static const uint32_t kWeights4[16] = { 0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64 };

static const uint32_t kBc7Part2[64] = {
    0xCCCCu, 0x8888u, 0xEEEEu, 0xECC8u, 0xC880u, 0xFEECu, 0xFEC8u, 0xEC80u,
    0xC800u, 0xFFECu, 0xFE80u, 0xE800u, 0xFFE8u, 0xFF00u, 0xFFF0u, 0xF000u,
    0xF710u, 0x008Eu, 0x7100u, 0x08CEu, 0x008Cu, 0x7310u, 0x3100u, 0x8CCEu,
    0x088Cu, 0x3110u, 0x6666u, 0x366Cu, 0x17E8u, 0x0FF0u, 0x718Eu, 0x399Cu,
    0xAAAAu, 0xF0F0u, 0x5A5Au, 0x33CCu, 0x3C3Cu, 0x55AAu, 0x9696u, 0xA55Au,
    0x73CEu, 0x13C8u, 0x324Cu, 0x3BDCu, 0x6996u, 0xC33Cu, 0x9966u, 0x0660u,
    0x0272u, 0x04E4u, 0x4E40u, 0x2720u, 0xC936u, 0x936Cu, 0x39C6u, 0x639Cu,
    0x9336u, 0x9CC6u, 0x817Eu, 0xE718u, 0xCCF0u, 0x0FCCu, 0x7744u, 0xEE22u
};

static const uint32_t kBc7Anchor2[64] = {
    15,15,15,15,15,15,15,15, 15,15,15,15,15,15,15,15,
    15, 2, 8, 2, 2, 8, 8,15,  2, 8, 2, 2, 8, 8, 2, 2,
    15,15, 6, 8, 2, 8,15,15,  2, 8, 2, 2, 2,15,15, 6,
     6, 2, 6, 8,15,15, 2, 2, 15,15,15,15,15, 2, 2,15
};

static const uint32_t kBc7Part3[64] = {
    0xAA685050u, 0x6A5A5040u, 0x5A5A4200u, 0x5450A0A8u,
    0xA5A50000u, 0xA0A05050u, 0x5555A0A0u, 0x5A5A5050u,
    0xAA550000u, 0xAA555500u, 0xAAAA5500u, 0x90909090u,
    0x94949494u, 0xA4A4A4A4u, 0xA9A59450u, 0x2A0A4250u,
    0xA5945040u, 0x0A425054u, 0xA5A5A500u, 0x55A0A0A0u,
    0xA8A85454u, 0x6A6A4040u, 0xA4A45000u, 0x1A1A0500u,
    0x0050A4A4u, 0xAAA59090u, 0x14696914u, 0x69691400u,
    0xA08585A0u, 0xAA821414u, 0x50A4A450u, 0x6A5A0200u,
    0xA9A58000u, 0x5090A0A8u, 0xA8A09050u, 0x24242424u,
    0x00AA5500u, 0x24924924u, 0x24499224u, 0x50A50A50u,
    0x500AA550u, 0xAAAA4444u, 0x66660000u, 0xA5A0A5A0u,
    0x50A050A0u, 0x69286928u, 0x44AAAA44u, 0x66666600u,
    0xAA444444u, 0x54A854A8u, 0x95809580u, 0x96969600u,
    0xA85454A8u, 0x80959580u, 0xAA141414u, 0x96960000u,
    0xAAAA1414u, 0xA05050A0u, 0xA0A5A5A0u, 0x96000000u,
    0x40804080u, 0xA9A8A9A8u, 0xAAAAAA44u, 0x2A4A5254u
};

static const uint32_t kBc7Anchor3a[64] = {
     3,  3, 15, 15,  8,  3, 15, 15,
     8,  8,  6,  6,  6,  5,  3,  3,
     3,  3,  8, 15,  3,  3,  6, 10,
     5,  8,  8,  6,  8,  5, 15, 15,
     8, 15,  3,  5,  6, 10,  8, 15,
    15,  3, 15,  5, 15, 15, 15, 15,
     3, 15,  5,  5,  5,  8,  5, 10,
     5, 10,  8, 13, 15, 12,  3,  3
};

static const uint32_t kBc7Anchor3b[64] = {
    15,  8,  8,  3, 15, 15,  3,  8,
    15, 15, 15, 15, 15, 15, 15,  8,
    15,  8, 15,  3, 15,  8, 15,  8,
     3, 15,  6, 10, 15, 15, 10,  8,
    15,  3, 15, 10, 10,  8,  9, 10,
     6, 15,  8, 15,  3,  6,  6,  8,
    15,  3, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15,  3, 15, 15,  8
};

static inline uint32_t rd32_le(const uint8_t* p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static inline uint32_t get_bits128(const uint32_t w[4], uint32_t pos, uint32_t cnt) {
    if (cnt == 0) return 0;
    uint32_t wi = pos >> 5U;
    uint32_t bi = pos & 31U;
    uint32_t mask = (cnt == 32U) ? 0xFFFFFFFFU : ((1U << cnt) - 1U);
    uint32_t v = w[wi] >> bi;
    if (bi + cnt > 32U && wi < 3U) {
        v |= w[wi + 1U] << (32U - bi);
    }
    return v & mask;
}

static inline uint32_t get_bit128(const uint32_t w[4], uint32_t pos) {
    return (w[pos >> 5U] >> (pos & 31U)) & 1U;
}

static inline int32_t sext_u32(uint32_t v, uint32_t bits) {
    uint32_t sb = 1U << (bits - 1U);
    return (int32_t)((v ^ sb) - sb);
}

static float fp16_to_fp32(uint16_t h) {
    uint32_t sign = (uint32_t)(h & 0x8000U) << 16U;
    uint32_t exp  = (h >> 10U) & 0x1FU;
    uint32_t mant = h & 0x03FFU;
    uint32_t fbits;
    if (exp == 0) {
        if (mant == 0) {
            fbits = sign;
        } else {
            exp = 1;
            while ((mant & 0x0400U) == 0) {
                mant <<= 1U;
                exp--;
            }
            mant &= 0x03FFU;
            fbits = sign | ((exp + (127U - 15U)) << 23U) | (mant << 13U);
        }
    } else if (exp == 31U) {
        fbits = sign | 0x7F800000U | (mant << 13U);
    } else {
        fbits = sign | ((exp + (127U - 15U)) << 23U) | (mant << 13U);
    }
    float out;
    memcpy(&out, &fbits, sizeof(out));
    return out;
}

uint32_t bifrost_pack_rgb9e5_from_fp16(uint16_t r_h, uint16_t g_h, uint16_t b_h) {
    float r = fp16_to_fp32(r_h);
    float g = fp16_to_fp32(g_h);
    float b = fp16_to_fp32(b_h);
    if (!(r > 0.0f)) r = 0.0f; else if (r > 65408.0f) r = 65408.0f;
    if (!(g > 0.0f)) g = 0.0f; else if (g > 65408.0f) g = 65408.0f;
    if (!(b > 0.0f)) b = 0.0f; else if (b > 65408.0f) b = 65408.0f;

    float max_c = r;
    if (g > max_c) max_c = g;
    if (b > max_c) max_c = b;
    if (max_c < 1.52587890625e-5f) return 0U;

    int exp_shared = (int)floorf(log2f(max_c));
    if (exp_shared < -16) exp_shared = -16;
    exp_shared = exp_shared + 1 + 15;

    float denom = ldexpf(1.0f, exp_shared - 15 - 9);
    int max_m = (int)floorf(max_c / denom + 0.5f);
    if (max_m == 512) {
        denom *= 2.0f;
        exp_shared += 1;
    }

    int rm = (int)floorf(r / denom + 0.5f);
    int gm = (int)floorf(g / denom + 0.5f);
    int bm = (int)floorf(b / denom + 0.5f);
    if (rm < 0) rm = 0; else if (rm > 511) rm = 511;
    if (gm < 0) gm = 0; else if (gm > 511) gm = 511;
    if (bm < 0) bm = 0; else if (bm > 511) bm = 511;

    return ((uint32_t)(exp_shared & 31) << 27U) | ((uint32_t)bm << 18U) | ((uint32_t)gm << 9U) | (uint32_t)rm;
}

static void expand565_rgb(uint32_t c, uint32_t out_rgb[3]) {
    uint32_t r5 = (c >> 11U) & 31U;
    uint32_t g6 = (c >> 5U) & 63U;
    uint32_t b5 = c & 31U;
    out_rgb[0] = (r5 << 3U) | (r5 >> 2U);
    out_rgb[1] = (g6 << 2U) | (g6 >> 4U);
    out_rgb[2] = (b5 << 3U) | (b5 >> 2U);
}

static void decode_bc123_rgba8(VkFormat fmt, const uint8_t* block, uint32_t out_rgba[16]) {
    bool is_bc2 = (fmt == VK_FORMAT_BC2_UNORM_BLOCK || fmt == VK_FORMAT_BC2_SRGB_BLOCK);
    bool is_bc3 = (fmt == VK_FORMAT_BC3_UNORM_BLOCK || fmt == VK_FORMAT_BC3_SRGB_BLOCK);
    bool is_punch = (fmt == VK_FORMAT_BC1_RGBA_UNORM_BLOCK || fmt == VK_FORMAT_BC1_RGBA_SRGB_BLOCK);
    bool is_16b = is_bc2 || is_bc3;

    uint32_t aw0 = is_16b ? rd32_le(block + 0) : 0U;
    uint32_t aw1 = is_16b ? rd32_le(block + 4) : 0U;
    uint32_t cw0 = rd32_le(block + (is_16b ? 8 : 0));
    uint32_t cw1 = rd32_le(block + (is_16b ? 12 : 4));

    uint32_t c0 = cw0 & 0xFFFFU;
    uint32_t c1 = (cw0 >> 16U) & 0xFFFFU;
    bool three_col = (!is_16b) && (c0 <= c1);

    uint32_t pal[4][4];
    expand565_rgb(c0, pal[0]); pal[0][3] = 255U;
    expand565_rgb(c1, pal[1]); pal[1][3] = 255U;
    if (!three_col) {
        for (int c = 0; c < 3; c++) {
            pal[2][c] = (pal[0][c] * 2U + pal[1][c] + 1U) / 3U;
            pal[3][c] = (pal[0][c] + pal[1][c] * 2U + 1U) / 3U;
        }
        pal[2][3] = 255U;
        pal[3][3] = 255U;
    } else {
        for (int c = 0; c < 3; c++) {
            pal[2][c] = (pal[0][c] + pal[1][c]) / 2U;
            pal[3][c] = 0U;
        }
        pal[2][3] = 255U;
        pal[3][3] = is_punch ? 0U : 255U;
    }

    uint32_t apal[8] = {0};
    if (is_bc3) {
        uint32_t a0 = aw0 & 0xFFU;
        uint32_t a1 = (aw0 >> 8U) & 0xFFU;
        apal[0] = a0; apal[1] = a1;
        if (a0 > a1) {
            for (uint32_t k = 1; k <= 6; k++) apal[k + 1] = ((7U - k) * a0 + k * a1 + 3U) / 7U;
        } else {
            for (uint32_t k = 1; k <= 4; k++) apal[k + 1] = ((5U - k) * a0 + k * a1 + 2U) / 5U;
            apal[6] = 0U; apal[7] = 255U;
        }
    }

    for (uint32_t p = 0; p < 16; p++) {
        uint32_t ci = (cw1 >> (p * 2U)) & 3U;
        uint32_t r = pal[ci][0], g = pal[ci][1], b = pal[ci][2], a = pal[ci][3];
        if (is_bc2) {
            uint32_t w = (p < 8U) ? aw0 : aw1;
            uint32_t a4 = (w >> ((p & 7U) * 4U)) & 0xFU;
            a = (a4 << 4U) | a4;
        } else if (is_bc3) {
            uint32_t bit_off = p * 3U;
            uint32_t bits_lo = aw0 >> 16U;
            uint32_t idx3;
            if (bit_off <= 13U) idx3 = (bits_lo >> bit_off) & 7U;
            else if (bit_off < 16U) idx3 = ((bits_lo >> bit_off) | (aw1 << (16U - bit_off))) & 7U;
            else idx3 = (aw1 >> (bit_off - 16U)) & 7U;
            a = apal[idx3];
        }
        out_rgba[p] = r | (g << 8U) | (b << 16U) | (a << 24U);
    }
}

static void decode_bc4_chan(const uint8_t blk8[8], bool is_snorm, uint8_t out_chan[16]) {
    uint32_t w0 = rd32_le(blk8);
    uint32_t w1 = rd32_le(blk8 + 4);
    uint8_t pal[8];
    if (!is_snorm) {
        int r0 = (int)(w0 & 0xFFU);
        int r1 = (int)((w0 >> 8U) & 0xFFU);
        pal[0] = (uint8_t)r0;
        pal[1] = (uint8_t)r1;
        if (r0 > r1) {
            for (int k = 1; k <= 6; k++) pal[k + 1] = (uint8_t)(((7 - k) * r0 + k * r1 + 3) / 7);
        } else {
            for (int k = 1; k <= 4; k++) pal[k + 1] = (uint8_t)(((5 - k) * r0 + k * r1 + 2) / 5);
            pal[6] = 0; pal[7] = 255;
        }
    } else {
        int s0_raw = (int)(int8_t)(w0 & 0xFFU);
        int s1_raw = (int)(int8_t)((w0 >> 8U) & 0xFFU);
        int s0 = (s0_raw < -127) ? -127 : s0_raw;
        int s1 = (s1_raw < -127) ? -127 : s1_raw;
        pal[0] = (uint8_t)(int8_t)s0;
        pal[1] = (uint8_t)(int8_t)s1;
        if (s0_raw > s1_raw) {
            for (int k = 1; k <= 6; k++) {
                int num = (7 - k) * s0 + k * s1;
                int q = (num >= 0) ? ((num + 3) / 7) : ((num - 3) / 7);
                if (q < -127) q = -127; else if (q > 127) q = 127;
                pal[k + 1] = (uint8_t)(int8_t)q;
            }
        } else {
            for (int k = 1; k <= 4; k++) {
                int num = (5 - k) * s0 + k * s1;
                int q = (num >= 0) ? ((num + 2) / 5) : ((num - 2) / 5);
                if (q < -127) q = -127; else if (q > 127) q = 127;
                pal[k + 1] = (uint8_t)(int8_t)q;
            }
            pal[6] = (uint8_t)(int8_t)(-127);
            pal[7] = 127U;
        }
    }

    uint32_t bits_lo = w0 >> 16U;
    for (uint32_t p = 0; p < 16; p++) {
        uint32_t bit_off = p * 3U;
        uint32_t idx3;
        if (bit_off <= 13U) idx3 = (bits_lo >> bit_off) & 7U;
        else if (bit_off < 16U) idx3 = ((bits_lo >> bit_off) | (w1 << (16U - bit_off))) & 7U;
        else idx3 = (w1 >> (bit_off - 16U)) & 7U;
        out_chan[p] = pal[idx3];
    }
}

static int32_t bc6h_unquant(int32_t x, uint32_t bits, bool is_signed) {
    if (!is_signed) {
        if (bits >= 15U) return x;
        if (x <= 0) return 0;
        if (x >= (int32_t)((1U << bits) - 1U)) return 65535;
        return ((x << 15) + 0x4000) >> (bits - 1U);
    } else {
        if (bits >= 16U) return x;
        bool neg = (x < 0);
        int32_t mag = neg ? -x : x;
        int32_t unq;
        if (mag == 0) unq = 0;
        else if (mag >= (int32_t)((1U << (bits - 1U)) - 1U)) unq = 32767;
        else unq = ((mag << 15) + 0x4000) >> (bits - 2U);
        return neg ? -unq : unq;
    }
}

static uint16_t bc6h_finish_h16(int32_t c, bool is_signed) {
    if (!is_signed) {
        if (c < 0) c = 0;
        return (uint16_t)(((c * 31) >> 6) & 0x7FFF);
    } else {
        if (c < 0) {
            uint16_t mag = (uint16_t)((((-c) * 31) >> 5) & 0x7FFF);
            return (mag == 0U) ? 0U : (uint16_t)(mag | 0x8000U);
        }
        return (uint16_t)(((c * 31) >> 5) & 0x7FFF);
    }
}

void bifrost_cpu_decode_bc6h_block_fp16(const uint8_t block[16], bool is_signed, uint16_t out_rgba16f[16 * 4]) {
    uint32_t blk[4] = { rd32_le(block), rd32_le(block + 4), rd32_le(block + 8), rd32_le(block + 12) };
    uint32_t m2 = blk[0] & 3U;
    uint32_t m5 = blk[0] & 31U;

    bool two_sub = true, transformed = true, valid = true;
    uint32_t base_bits = 10U;
    uint32_t db[3] = { 5U, 5U, 5U };
    uint32_t rw[3] = {0}, rx[3] = {0}, ry[3] = {0}, rz[3] = {0};

    if (m2 == 0U) {
        base_bits = 10U; db[0] = db[1] = db[2] = 5U;
        rw[0] = get_bits128(blk, 5, 10); rw[1] = get_bits128(blk, 15, 10); rw[2] = get_bits128(blk, 25, 10);
        rx[0] = get_bits128(blk, 35, 5); rx[1] = get_bits128(blk, 45, 5);  rx[2] = get_bits128(blk, 55, 5);
        ry[0] = get_bits128(blk, 65, 5);
        ry[1] = get_bits128(blk, 41, 4) | (get_bit128(blk, 2) << 4);
        ry[2] = get_bits128(blk, 61, 4) | (get_bit128(blk, 3) << 4);
        rz[0] = get_bits128(blk, 71, 5);
        rz[1] = get_bits128(blk, 51, 4) | (get_bit128(blk, 40) << 4);
        rz[2] = get_bit128(blk, 50) | (get_bit128(blk, 60) << 1) | (get_bit128(blk, 70) << 2) |
                (get_bit128(blk, 76) << 3) | (get_bit128(blk, 4) << 4);
    } else if (m2 == 1U) {
        base_bits = 7U; db[0] = db[1] = db[2] = 6U;
        rw[0] = get_bits128(blk, 5, 7); rw[1] = get_bits128(blk, 15, 7); rw[2] = get_bits128(blk, 25, 7);
        rx[0] = get_bits128(blk, 35, 6); rx[1] = get_bits128(blk, 45, 6); rx[2] = get_bits128(blk, 55, 6);
        ry[0] = get_bits128(blk, 65, 6);
        ry[1] = get_bits128(blk, 41, 4) | (get_bit128(blk, 24) << 4) | (get_bit128(blk, 2) << 5);
        ry[2] = get_bits128(blk, 61, 4) | (get_bit128(blk, 14) << 4) | (get_bit128(blk, 22) << 5);
        rz[0] = get_bits128(blk, 71, 6);
        rz[1] = get_bits128(blk, 51, 4) | (get_bit128(blk, 3) << 4) | (get_bit128(blk, 4) << 5);
        rz[2] = get_bit128(blk, 12) | (get_bit128(blk, 13) << 1) | (get_bit128(blk, 23) << 2) |
                (get_bit128(blk, 32) << 3) | (get_bit128(blk, 34) << 4) | (get_bit128(blk, 33) << 5);
    } else if (m5 == 0x02U) {
        base_bits = 11U; db[0] = 5U; db[1] = 4U; db[2] = 4U;
        rw[0] = get_bits128(blk, 5, 10) | (get_bit128(blk, 40) << 10);
        rw[1] = get_bits128(blk, 15, 10) | (get_bit128(blk, 49) << 10);
        rw[2] = get_bits128(blk, 25, 10) | (get_bit128(blk, 59) << 10);
        rx[0] = get_bits128(blk, 35, 5); rx[1] = get_bits128(blk, 45, 4); rx[2] = get_bits128(blk, 55, 4);
        ry[0] = get_bits128(blk, 65, 5); ry[1] = get_bits128(blk, 41, 4); ry[2] = get_bits128(blk, 61, 4);
        rz[0] = get_bits128(blk, 71, 5); rz[1] = get_bits128(blk, 51, 4);
        rz[2] = get_bit128(blk, 50) | (get_bit128(blk, 60) << 1) | (get_bit128(blk, 70) << 2) | (get_bit128(blk, 76) << 3);
    } else if (m5 == 0x06U) {
        base_bits = 11U; db[0] = 4U; db[1] = 5U; db[2] = 4U;
        rw[0] = get_bits128(blk, 5, 10) | (get_bit128(blk, 39) << 10);
        rw[1] = get_bits128(blk, 15, 10) | (get_bit128(blk, 50) << 10);
        rw[2] = get_bits128(blk, 25, 10) | (get_bit128(blk, 59) << 10);
        rx[0] = get_bits128(blk, 35, 4); rx[1] = get_bits128(blk, 45, 5); rx[2] = get_bits128(blk, 55, 4);
        ry[0] = get_bits128(blk, 65, 4);
        ry[1] = get_bits128(blk, 41, 4) | (get_bit128(blk, 75) << 4);
        ry[2] = get_bits128(blk, 61, 4);
        rz[0] = get_bits128(blk, 71, 4);
        rz[1] = get_bits128(blk, 51, 4) | (get_bit128(blk, 40) << 4);
        rz[2] = get_bit128(blk, 69) | (get_bit128(blk, 60) << 1) | (get_bit128(blk, 70) << 2) | (get_bit128(blk, 76) << 3);
    } else if (m5 == 0x0AU) {
        base_bits = 11U; db[0] = 4U; db[1] = 4U; db[2] = 5U;
        rw[0] = get_bits128(blk, 5, 10) | (get_bit128(blk, 39) << 10);
        rw[1] = get_bits128(blk, 15, 10) | (get_bit128(blk, 49) << 10);
        rw[2] = get_bits128(blk, 25, 10) | (get_bit128(blk, 60) << 10);
        rx[0] = get_bits128(blk, 35, 4); rx[1] = get_bits128(blk, 45, 4); rx[2] = get_bits128(blk, 55, 5);
        ry[0] = get_bits128(blk, 65, 4); ry[1] = get_bits128(blk, 41, 4);
        ry[2] = get_bits128(blk, 61, 4) | (get_bit128(blk, 40) << 4);
        rz[0] = get_bits128(blk, 71, 4); rz[1] = get_bits128(blk, 51, 4);
        rz[2] = get_bit128(blk, 50) | (get_bit128(blk, 69) << 1) | (get_bit128(blk, 70) << 2) |
                (get_bit128(blk, 76) << 3) | (get_bit128(blk, 75) << 4);
    } else if (m5 == 0x0EU) {
        base_bits = 9U; db[0] = db[1] = db[2] = 5U;
        rw[0] = get_bits128(blk, 5, 9); rw[1] = get_bits128(blk, 15, 9); rw[2] = get_bits128(blk, 25, 9);
        rx[0] = get_bits128(blk, 35, 5); rx[1] = get_bits128(blk, 45, 5); rx[2] = get_bits128(blk, 55, 5);
        ry[0] = get_bits128(blk, 65, 5);
        ry[1] = get_bits128(blk, 41, 4) | (get_bit128(blk, 24) << 4);
        ry[2] = get_bits128(blk, 61, 4) | (get_bit128(blk, 14) << 4);
        rz[0] = get_bits128(blk, 71, 5);
        rz[1] = get_bits128(blk, 51, 4) | (get_bit128(blk, 40) << 4);
        rz[2] = get_bit128(blk, 50) | (get_bit128(blk, 60) << 1) | (get_bit128(blk, 70) << 2) |
                (get_bit128(blk, 76) << 3) | (get_bit128(blk, 34) << 4);
    } else if (m5 == 0x12U) {
        base_bits = 8U; db[0] = 6U; db[1] = 5U; db[2] = 5U;
        rw[0] = get_bits128(blk, 5, 8); rw[1] = get_bits128(blk, 15, 8); rw[2] = get_bits128(blk, 25, 8);
        rx[0] = get_bits128(blk, 35, 6); rx[1] = get_bits128(blk, 45, 5); rx[2] = get_bits128(blk, 55, 5);
        ry[0] = get_bits128(blk, 65, 6);
        ry[1] = get_bits128(blk, 41, 4) | (get_bit128(blk, 24) << 4);
        ry[2] = get_bits128(blk, 61, 4) | (get_bit128(blk, 14) << 4);
        rz[0] = get_bits128(blk, 71, 6);
        rz[1] = get_bits128(blk, 51, 4) | (get_bit128(blk, 13) << 4);
        rz[2] = get_bit128(blk, 50) | (get_bit128(blk, 60) << 1) | (get_bit128(blk, 23) << 2) |
                (get_bit128(blk, 33) << 3) | (get_bit128(blk, 34) << 4);
    } else if (m5 == 0x16U) {
        base_bits = 8U; db[0] = 5U; db[1] = 6U; db[2] = 5U;
        rw[0] = get_bits128(blk, 5, 8); rw[1] = get_bits128(blk, 15, 8); rw[2] = get_bits128(blk, 25, 8);
        rx[0] = get_bits128(blk, 35, 5); rx[1] = get_bits128(blk, 45, 6); rx[2] = get_bits128(blk, 55, 5);
        ry[0] = get_bits128(blk, 65, 5);
        ry[1] = get_bits128(blk, 41, 4) | (get_bit128(blk, 24) << 4) | (get_bit128(blk, 23) << 5);
        ry[2] = get_bits128(blk, 61, 4) | (get_bit128(blk, 14) << 4);
        rz[0] = get_bits128(blk, 71, 5);
        rz[1] = get_bits128(blk, 51, 4) | (get_bit128(blk, 40) << 4) | (get_bit128(blk, 33) << 5);
        rz[2] = get_bit128(blk, 13) | (get_bit128(blk, 60) << 1) | (get_bit128(blk, 70) << 2) |
                (get_bit128(blk, 76) << 3) | (get_bit128(blk, 34) << 4);
    } else if (m5 == 0x1AU) {
        base_bits = 8U; db[0] = 5U; db[1] = 5U; db[2] = 6U;
        rw[0] = get_bits128(blk, 5, 8); rw[1] = get_bits128(blk, 15, 8); rw[2] = get_bits128(blk, 25, 8);
        rx[0] = get_bits128(blk, 35, 5); rx[1] = get_bits128(blk, 45, 5); rx[2] = get_bits128(blk, 55, 6);
        ry[0] = get_bits128(blk, 65, 5);
        ry[1] = get_bits128(blk, 41, 4) | (get_bit128(blk, 24) << 4);
        ry[2] = get_bits128(blk, 61, 4) | (get_bit128(blk, 14) << 4) | (get_bit128(blk, 23) << 5);
        rz[0] = get_bits128(blk, 71, 5);
        rz[1] = get_bits128(blk, 51, 4) | (get_bit128(blk, 40) << 4);
        rz[2] = get_bit128(blk, 50) | (get_bit128(blk, 13) << 1) | (get_bit128(blk, 70) << 2) |
                (get_bit128(blk, 76) << 3) | (get_bit128(blk, 34) << 4) | (get_bit128(blk, 33) << 5);
    } else if (m5 == 0x1EU) {
        base_bits = 6U; transformed = false;
        rw[0] = get_bits128(blk, 5, 6); rw[1] = get_bits128(blk, 15, 6); rw[2] = get_bits128(blk, 25, 6);
        rx[0] = get_bits128(blk, 35, 6); rx[1] = get_bits128(blk, 45, 6); rx[2] = get_bits128(blk, 55, 6);
        ry[0] = get_bits128(blk, 65, 6);
        ry[1] = get_bits128(blk, 41, 4) | (get_bit128(blk, 24) << 4) | (get_bit128(blk, 21) << 5);
        ry[2] = get_bits128(blk, 61, 4) | (get_bit128(blk, 14) << 4) | (get_bit128(blk, 22) << 5);
        rz[0] = get_bits128(blk, 71, 6);
        rz[1] = get_bits128(blk, 51, 4) | (get_bit128(blk, 11) << 4) | (get_bit128(blk, 31) << 5);
        rz[2] = get_bit128(blk, 12) | (get_bit128(blk, 13) << 1) | (get_bit128(blk, 23) << 2) |
                (get_bit128(blk, 32) << 3) | (get_bit128(blk, 34) << 4) | (get_bit128(blk, 33) << 5);
    } else if (m5 == 0x03U) {
        two_sub = false; transformed = false; base_bits = 10U;
        rw[0] = get_bits128(blk, 5, 10); rw[1] = get_bits128(blk, 15, 10); rw[2] = get_bits128(blk, 25, 10);
        rx[0] = get_bits128(blk, 35, 10); rx[1] = get_bits128(blk, 45, 10); rx[2] = get_bits128(blk, 55, 10);
    } else if (m5 == 0x07U) {
        two_sub = false; base_bits = 11U; db[0] = db[1] = db[2] = 9U;
        rw[0] = get_bits128(blk, 5, 10) | (get_bit128(blk, 44) << 10);
        rw[1] = get_bits128(blk, 15, 10) | (get_bit128(blk, 54) << 10);
        rw[2] = get_bits128(blk, 25, 10) | (get_bit128(blk, 64) << 10);
        rx[0] = get_bits128(blk, 35, 9); rx[1] = get_bits128(blk, 45, 9); rx[2] = get_bits128(blk, 55, 9);
    } else if (m5 == 0x0BU) {
        two_sub = false; base_bits = 12U; db[0] = db[1] = db[2] = 8U;
        rw[0] = get_bits128(blk, 5, 10) | (get_bit128(blk, 44) << 10) | (get_bit128(blk, 43) << 11);
        rw[1] = get_bits128(blk, 15, 10) | (get_bit128(blk, 54) << 10) | (get_bit128(blk, 53) << 11);
        rw[2] = get_bits128(blk, 25, 10) | (get_bit128(blk, 64) << 10) | (get_bit128(blk, 63) << 11);
        rx[0] = get_bits128(blk, 35, 8); rx[1] = get_bits128(blk, 45, 8); rx[2] = get_bits128(blk, 55, 8);
    } else if (m5 == 0x0FU) {
        two_sub = false; base_bits = 16U; db[0] = db[1] = db[2] = 4U;
        uint32_t r_hi = (get_bit128(blk, 44) << 10) | (get_bit128(blk, 43) << 11) | (get_bit128(blk, 42) << 12) |
                        (get_bit128(blk, 41) << 13) | (get_bit128(blk, 40) << 14) | (get_bit128(blk, 39) << 15);
        uint32_t g_hi = (get_bit128(blk, 54) << 10) | (get_bit128(blk, 53) << 11) | (get_bit128(blk, 52) << 12) |
                        (get_bit128(blk, 51) << 13) | (get_bit128(blk, 50) << 14) | (get_bit128(blk, 49) << 15);
        uint32_t b_hi = (get_bit128(blk, 64) << 10) | (get_bit128(blk, 63) << 11) | (get_bit128(blk, 62) << 12) |
                        (get_bit128(blk, 61) << 13) | (get_bit128(blk, 60) << 14) | (get_bit128(blk, 59) << 15);
        rw[0] = get_bits128(blk, 5, 10) | r_hi;
        rw[1] = get_bits128(blk, 15, 10) | g_hi;
        rw[2] = get_bits128(blk, 25, 10) | b_hi;
        rx[0] = get_bits128(blk, 35, 4); rx[1] = get_bits128(blk, 45, 4); rx[2] = get_bits128(blk, 55, 4);
    } else {
        valid = false;
    }

    if (!valid) {
        for (int p = 0; p < 16; p++) {
            out_rgba16f[p * 4 + 0] = 0;
            out_rgba16f[p * 4 + 1] = 0;
            out_rgba16f[p * 4 + 2] = 0;
            out_rgba16f[p * 4 + 3] = 0x3C00U;
        }
        return;
    }

    int32_t ep[4][3] = {{0}};
    int32_t mask_base = (int32_t)((1U << base_bits) - 1U);
    for (int c = 0; c < 3; c++) {
        ep[0][c] = is_signed ? sext_u32(rw[c], base_bits) : (int32_t)rw[c];
        if (transformed) {
            ep[1][c] = (ep[0][c] + sext_u32(rx[c], db[c])) & mask_base;
            if (is_signed) ep[1][c] = sext_u32((uint32_t)ep[1][c], base_bits);
            if (two_sub) {
                ep[2][c] = (ep[0][c] + sext_u32(ry[c], db[c])) & mask_base;
                ep[3][c] = (ep[0][c] + sext_u32(rz[c], db[c])) & mask_base;
                if (is_signed) {
                    ep[2][c] = sext_u32((uint32_t)ep[2][c], base_bits);
                    ep[3][c] = sext_u32((uint32_t)ep[3][c], base_bits);
                }
            }
        } else {
            ep[1][c] = is_signed ? sext_u32(rx[c], base_bits) : (int32_t)rx[c];
            if (two_sub) {
                ep[2][c] = is_signed ? sext_u32(ry[c], base_bits) : (int32_t)ry[c];
                ep[3][c] = is_signed ? sext_u32(rz[c], base_bits) : (int32_t)rz[c];
            }
        }
        ep[0][c] = bc6h_unquant(ep[0][c], base_bits, is_signed);
        ep[1][c] = bc6h_unquant(ep[1][c], base_bits, is_signed);
        if (two_sub) {
            ep[2][c] = bc6h_unquant(ep[2][c], base_bits, is_signed);
            ep[3][c] = bc6h_unquant(ep[3][c], base_bits, is_signed);
        }
    }

    uint32_t part = two_sub ? get_bits128(blk, 77, 5) : 0U;
    uint32_t anchor = two_sub ? kBc7Anchor2[part] : 99U;
    uint32_t pos = two_sub ? 82U : 65U;
    uint32_t ibits = two_sub ? 3U : 4U;

    for (uint32_t p = 0; p < 16U; p++) {
        uint32_t nb = (p == 0U || p == anchor) ? (ibits - 1U) : ibits;
        uint32_t idx = get_bits128(blk, pos, nb);
        pos += nb;

        int32_t w = (int32_t)(two_sub ? kWeights3[idx & 7U] : kWeights4[idx & 15U]);
        int sub = (two_sub && (((kBc7Part2[part] >> p) & 1U) != 0U)) ? 1 : 0;
        for (int c = 0; c < 3; c++) {
            int32_t interp = ((64 - w) * ep[sub * 2 + 0][c] + w * ep[sub * 2 + 1][c] + 32) >> 6;
            out_rgba16f[p * 4U + (uint32_t)c] = bc6h_finish_h16(interp, is_signed);
        }
        out_rgba16f[p * 4U + 3U] = 0x3C00U;
    }
}

static void decode_bc7_rgba8(const uint8_t block[16], uint32_t out_rgba[16]) {
    uint32_t blk[4] = { rd32_le(block), rd32_le(block + 4), rd32_le(block + 8), rd32_le(block + 12) };
    int mode = -1;
    for (int m = 0; m < 8; m++) {
        if ((blk[0] & (1U << (uint32_t)m)) != 0U) { mode = m; break; }
    }
    if (mode < 0) {
        memset(out_rgba, 0, 16 * sizeof(uint32_t));
        return;
    }

    static const uint32_t kSubsets[8]  = { 3, 2, 3, 2, 1, 1, 1, 2 };
    static const uint32_t kPartBits[8] = { 4, 6, 6, 6, 0, 0, 0, 6 };
    static const uint32_t kRotBits[8]  = { 0, 0, 0, 0, 2, 2, 0, 0 };
    static const uint32_t kIselBits[8] = { 0, 0, 0, 0, 1, 0, 0, 0 };
    static const uint32_t kColBits[8]  = { 4, 6, 5, 7, 5, 7, 7, 5 };
    static const uint32_t kAlpBits[8]  = { 0, 0, 0, 0, 6, 8, 7, 5 };
    static const uint32_t kEPBits[8]   = { 1, 0, 0, 1, 0, 0, 1, 1 };
    static const uint32_t kSPBits[8]   = { 0, 1, 0, 0, 0, 0, 0, 0 };
    static const uint32_t kIdxBits[8]  = { 3, 3, 2, 2, 2, 2, 4, 2 };
    static const uint32_t kIdx2Bits[8] = { 0, 0, 0, 0, 3, 2, 0, 0 };

    uint32_t pos = (uint32_t)(mode + 1);
    uint32_t subsets = kSubsets[mode];
    uint32_t part = get_bits128(blk, pos, kPartBits[mode]) & 63U; pos += kPartBits[mode];
    uint32_t rot  = get_bits128(blk, pos, kRotBits[mode]);        pos += kRotBits[mode];
    uint32_t isel = get_bits128(blk, pos, kIselBits[mode]);       pos += kIselBits[mode];

    uint32_t ep[6][4] = {{0}};
    uint32_t ep_count = subsets * 2U;
    uint32_t cb = kColBits[mode], ab = kAlpBits[mode];

    for (uint32_t c = 0; c < 3U; c++) {
        for (uint32_t e = 0; e < ep_count; e++) {
            ep[e][c] = get_bits128(blk, pos, cb); pos += cb;
        }
    }
    if (ab > 0U) {
        for (uint32_t e = 0; e < ep_count; e++) {
            ep[e][3] = get_bits128(blk, pos, ab); pos += ab;
        }
    } else {
        for (uint32_t e = 0; e < ep_count; e++) ep[e][3] = 255U;
    }

    uint32_t tcb = cb, tab = ab;
    if (kEPBits[mode]) {
        tcb++; if (ab > 0U) tab++;
        for (uint32_t e = 0; e < ep_count; e++) {
            uint32_t pb = get_bits128(blk, pos, 1); pos += 1;
            for (int c = 0; c < 3; c++) ep[e][c] = (ep[e][c] << 1U) | pb;
            if (ab > 0U) ep[e][3] = (ep[e][3] << 1U) | pb;
        }
    } else if (kSPBits[mode]) {
        tcb++;
        for (uint32_t s = 0; s < subsets; s++) {
            uint32_t pb = get_bits128(blk, pos, 1); pos += 1;
            for (int c = 0; c < 3; c++) {
                ep[s * 2U + 0U][c] = (ep[s * 2U + 0U][c] << 1U) | pb;
                ep[s * 2U + 1U][c] = (ep[s * 2U + 1U][c] << 1U) | pb;
            }
        }
    }

    for (uint32_t e = 0; e < ep_count; e++) {
        for (int c = 0; c < 3; c++) {
            ep[e][c] = (ep[e][c] << (8U - tcb)) | (ep[e][c] >> (2U * tcb - 8U));
        }
        if (ab > 0U) {
            ep[e][3] = (ep[e][3] << (8U - tab)) | (ep[e][3] >> (2U * tab - 8U));
        }
    }

    uint32_t ib1 = kIdxBits[mode], ib2 = kIdx2Bits[mode];
    uint32_t idx1[16] = {0}, idx2[16] = {0};
    for (uint32_t i = 0; i < 16U; i++) {
        bool anc = (i == 0U) ||
                   (subsets == 2U && i == kBc7Anchor2[part]) ||
                   (subsets == 3U && (i == kBc7Anchor3a[part] || i == kBc7Anchor3b[part]));
        uint32_t nb = anc ? (ib1 - 1U) : ib1;
        idx1[i] = get_bits128(blk, pos, nb); pos += nb;
    }
    if (ib2 > 0U) {
        for (uint32_t i = 0; i < 16U; i++) {
            uint32_t nb = (i == 0U) ? (ib2 - 1U) : ib2;
            idx2[i] = get_bits128(blk, pos, nb); pos += nb;
        }
    }

    for (uint32_t p = 0; p < 16U; p++) {
        uint32_t sub = 0U;
        if (subsets == 2U) sub = (kBc7Part2[part] >> p) & 1U;
        else if (subsets == 3U) sub = (kBc7Part3[part] >> (p * 2U)) & 3U;

        uint32_t c_idx = (isel && ib2) ? idx2[p] : idx1[p];
        uint32_t a_idx = ib2 ? (isel ? idx1[p] : idx2[p]) : idx1[p];
        uint32_t c_b   = (isel && ib2) ? ib2 : ib1;
        uint32_t a_b   = ib2 ? (isel ? ib1 : ib2) : ib1;

        uint32_t wc = (c_b == 2U) ? kWeights2[c_idx] : ((c_b == 3U) ? kWeights3[c_idx] : kWeights4[c_idx]);
        uint32_t wa = (a_b == 2U) ? kWeights2[a_idx] : ((a_b == 3U) ? kWeights3[a_idx] : kWeights4[a_idx]);

        uint32_t rgba[4];
        for (int c = 0; c < 3; c++) {
            rgba[c] = ((64U - wc) * ep[sub * 2U][c] + wc * ep[sub * 2U + 1U][c] + 32U) >> 6U;
        }
        rgba[3] = ((64U - wa) * ep[sub * 2U][3] + wa * ep[sub * 2U + 1U][3] + 32U) >> 6U;

        if (rot >= 1U && rot <= 3U) {
            uint32_t t = rgba[3];
            rgba[3] = rgba[rot - 1U];
            rgba[rot - 1U] = t;
        }
        out_rgba[p] = (rgba[0] & 0xFFU) | ((rgba[1] & 0xFFU) << 8U) | ((rgba[2] & 0xFFU) << 16U) | ((rgba[3] & 0xFFU) << 24U);
    }
}

void bifrost_cpu_decode_bcn_block_rgba8(VkFormat fmt, const uint8_t* block, uint32_t out_rgba8[16]) {
    if (fmt >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && fmt <= VK_FORMAT_BC3_SRGB_BLOCK) {
        decode_bc123_rgba8(fmt, block, out_rgba8);
    } else if (fmt == VK_FORMAT_BC4_UNORM_BLOCK || fmt == VK_FORMAT_BC4_SNORM_BLOCK) {
        bool snorm = (fmt == VK_FORMAT_BC4_SNORM_BLOCK);
        uint8_t r[16];
        decode_bc4_chan(block, snorm, r);
        uint32_t a = snorm ? 127U : 255U;
        for (int p = 0; p < 16; p++) out_rgba8[p] = (uint32_t)r[p] | (a << 24U);
    } else if (fmt == VK_FORMAT_BC5_UNORM_BLOCK || fmt == VK_FORMAT_BC5_SNORM_BLOCK) {
        bool snorm = (fmt == VK_FORMAT_BC5_SNORM_BLOCK);
        uint8_t r[16], g[16];
        decode_bc4_chan(block, snorm, r);
        decode_bc4_chan(block + 8, snorm, g);
        uint32_t a = snorm ? 127U : 255U;
        for (int p = 0; p < 16; p++) out_rgba8[p] = (uint32_t)r[p] | ((uint32_t)g[p] << 8U) | (a << 24U);
    } else if (fmt == VK_FORMAT_BC6H_UFLOAT_BLOCK || fmt == VK_FORMAT_BC6H_SFLOAT_BLOCK) {
        uint16_t h16[64];
        bifrost_cpu_decode_bc6h_block_fp16(block, fmt == VK_FORMAT_BC6H_SFLOAT_BLOCK, h16);
        for (int p = 0; p < 16; p++) {
            uint32_t c8[3];
            for (int c = 0; c < 3; c++) {
                float f = fp16_to_fp32(h16[p * 4 + c]);
                if (!(f > 0.0f)) f = 0.0f; else if (f > 1.0f) f = 1.0f;
                c8[c] = (uint32_t)(f * 255.0f + 0.5f);
            }
            out_rgba8[p] = c8[0] | (c8[1] << 8U) | (c8[2] << 16U) | 0xFF000000U;
        }
    } else {
        decode_bc7_rgba8(block, out_rgba8);
    }
}

void bifrost_cpu_decode_bcn_region(
    VkFormat orig_fmt,
    VkFormat target_fmt,
    const uint8_t* src_bytes,
    uint32_t width,
    uint32_t height,
    uint32_t slices,
    uint32_t row_length_texels,
    uint32_t image_height_texels,
    uint8_t* dst_bytes) {
    uint32_t bx_cnt = (width + 3U) / 4U;
    uint32_t by_cnt = (height + 3U) / 4U;
    uint32_t row_blks = (row_length_texels > 0U) ? ((row_length_texels + 3U) / 4U) : bx_cnt;
    uint32_t slice_rows = (image_height_texels > 0U) ? ((image_height_texels + 3U) / 4U) : by_cnt;
    uint32_t slice_blks = row_blks * slice_rows;
    uint32_t blk_bytes = bifrost_bcn_block_bytes(orig_fmt);

    bool is_bc6 = (orig_fmt == VK_FORMAT_BC6H_UFLOAT_BLOCK || orig_fmt == VK_FORMAT_BC6H_SFLOAT_BLOCK);
    bool is_signed_bc6 = (orig_fmt == VK_FORMAT_BC6H_SFLOAT_BLOCK);

    for (uint32_t s = 0; s < slices; s++) {
        size_t slice_px_off = (size_t)s * (size_t)width * (size_t)height;
        for (uint32_t by = 0; by < by_cnt; by++) {
            for (uint32_t bx = 0; bx < bx_cnt; bx++) {
                const uint8_t* blk_ptr = src_bytes + ((size_t)s * slice_blks + (size_t)by * row_blks + bx) * blk_bytes;
                if (is_bc6 && target_fmt == VK_FORMAT_R16G16B16A16_SFLOAT) {
                    uint16_t h16[64];
                    bifrost_cpu_decode_bc6h_block_fp16(blk_ptr, is_signed_bc6, h16);
                    for (uint32_t py = 0; py < 4U; py++) {
                        uint32_t gy = by * 4U + py;
                        if (gy >= height) continue;
                        for (uint32_t px = 0; px < 4U; px++) {
                            uint32_t gx = bx * 4U + px;
                            if (gx >= width) continue;
                            memcpy(dst_bytes + (slice_px_off + (size_t)gy * width + gx) * 8ULL,
                                   &h16[(py * 4U + px) * 4U], 8);
                        }
                    }
                } else if (is_bc6 && target_fmt == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32) {
                    uint16_t h16[64];
                    bifrost_cpu_decode_bc6h_block_fp16(blk_ptr, is_signed_bc6, h16);
                    uint32_t* dst32 = (uint32_t*)dst_bytes;
                    for (uint32_t py = 0; py < 4U; py++) {
                        uint32_t gy = by * 4U + py;
                        if (gy >= height) continue;
                        for (uint32_t px = 0; px < 4U; px++) {
                            uint32_t gx = bx * 4U + px;
                            if (gx >= width) continue;
                            uint32_t p = (py * 4U + px) * 4U;
                            dst32[slice_px_off + (size_t)gy * width + gx] =
                                bifrost_pack_rgb9e5_from_fp16(h16[p], h16[p + 1], h16[p + 2]);
                        }
                    }
                } else {
                    uint32_t rgba[16];
                    bifrost_cpu_decode_bcn_block_rgba8(orig_fmt, blk_ptr, rgba);
                    uint32_t* dst32 = (uint32_t*)dst_bytes;
                    for (uint32_t py = 0; py < 4U; py++) {
                        uint32_t gy = by * 4U + py;
                        if (gy >= height) continue;
                        for (uint32_t px = 0; px < 4U; px++) {
                            uint32_t gx = bx * 4U + px;
                            if (gx >= width) continue;
                            dst32[slice_px_off + (size_t)gy * width + gx] = rgba[py * 4U + px];
                        }
                    }
                }
            }
        }
    }
}
