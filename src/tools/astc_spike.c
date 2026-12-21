/* ASTC spike measurement tool (1.4.0 gate).
 *
 * Generates a deterministic synthetic corpus, encodes it as BC7
 * (modes 1/3/6/7 with partition search), decodes with the
 * repo CPU reference decoder, then transcodes the BC7-decoded RGBA8
 * to ASTC 4x4 and 6x6 with src/astc.c and measures PSNR/SSIM against
 * the BC7-decoded reference (the current RGBA8 path is exact against
 * that reference), plus encode time.
 *
 * The corpus is synthetic: no real game texture corpus was available.
 * That limit is stated in docs/astc-spike-1.4.0.md and bounds what
 * this measurement can claim.
 *
 * Build (host):
 *   cc -std=c11 -O2 -Iinclude src/tools/astc_spike.c src/astc.c \
 *      src/bcn_cpu_ref.c -lm -o astc_spike
 */
#define _POSIX_C_SOURCE 200809L
#include "../../include/bifrost/astc.h"
#include "../../include/bifrost/bifrost.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define W 256
#define H 256

static uint32_t g_rng;
static uint32_t rnd(void) {
    g_rng = g_rng * 1664525u + 1013904223u;
    return g_rng >> 8;
}
static double rndf(void) { return (rnd() & 0xFFFFFFu) / 16777216.0; }

static uint8_t clamp8(double v) {
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v + 0.5);
}

/* ---------------- corpus generators ---------------- */

static void gen_photo(uint8_t* img) {
    g_rng = 1001;
    double ph[6];
    for (int i = 0; i < 6; i++) ph[i] = rndf() * 6.283;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            double u = x / (double)W, v = y / (double)H;
            double r = 128 + 90 * sin(u * 5 + ph[0]) * cos(v * 4 + ph[1]) +
                       25 * sin((u + v) * 23 + ph[2]);
            double g = 120 + 85 * sin(v * 6 + ph[3]) + 30 * cos(u * 17 + ph[4]);
            double b = 130 + 80 * cos((u - v) * 7 + ph[5]) +
                       20 * sin(u * 31 - v * 13);
            double noise = (rndf() - 0.5) * 14;
            uint8_t* p = img + (y * W + x) * 4;
            p[0] = clamp8(r + noise);
            p[1] = clamp8(g + noise);
            p[2] = clamp8(b + noise);
            p[3] = 255;
        }
    }
}

static void gen_hard_edges(uint8_t* img) {
    g_rng = 2002;
    for (int i = 0; i < W * H; i++) {
        img[i * 4 + 0] = 40; img[i * 4 + 1] = 60;
        img[i * 4 + 2] = 90; img[i * 4 + 3] = 255;
    }
    for (int s = 0; s < 90; s++) {
        int x0 = rnd() % W, y0 = rnd() % H;
        int w = 6 + rnd() % 70, h = 6 + rnd() % 70;
        int circle = rnd() & 1;
        uint8_t col[3] = {(uint8_t)rnd(), (uint8_t)rnd(), (uint8_t)rnd()};
        for (int y = y0; y < y0 + h && y < H; y++) {
            for (int x = x0; x < x0 + w && x < W; x++) {
                if (circle) {
                    double dx = (x - x0 - w / 2.0) / (w / 2.0);
                    double dy = (y - y0 - h / 2.0) / (h / 2.0);
                    if (dx * dx + dy * dy > 1) continue;
                }
                uint8_t* p = img + (y * W + x) * 4;
                p[0] = col[0]; p[1] = col[1]; p[2] = col[2]; p[3] = 255;
            }
        }
    }
}

static void gen_alpha_cutout(uint8_t* img) {
    g_rng = 3003;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            uint8_t* p = img + (y * W + x) * 4;
            /* leaf-like blobs: alpha mask from summed sines threshold */
            double m = sin(x * 0.11) + cos(y * 0.13) + sin((x + y) * 0.05);
            int inside = m > 0.55;
            double vein = 0.5 + 0.5 * sin(x * 0.9 + y * 0.4);
            p[0] = clamp8(30 + 60 * vein + (rndf() - 0.5) * 18);
            p[1] = clamp8(110 + 90 * vein + (rndf() - 0.5) * 18);
            p[2] = clamp8(35 + 40 * (1 - vein));
            p[3] = inside ? 255 : 0;
            if (!inside) { p[0] = 24; p[1] = 40; p[2] = 20; }
        }
    }
}

static void gen_normal_map(uint8_t* img) {
    g_rng = 4004;
    static double height[W * H];
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            height[y * W + x] = sin(x * 0.21) * cos(y * 0.17) +
                                0.5 * sin(x * 0.53 + y * 0.31) +
                                (rndf() - 0.5) * 0.22;
        }
    }
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            int xm = x > 0 ? x - 1 : x, xp = x < W - 1 ? x + 1 : x;
            int ym = y > 0 ? y - 1 : y, yp = y < H - 1 ? y + 1 : y;
            double dx = (height[y * W + xp] - height[y * W + xm]) * 1.6;
            double dy = (height[yp * W + x] - height[ym * W + x]) * 1.6;
            double inv = 1.0 / sqrt(dx * dx + dy * dy + 1);
            uint8_t* p = img + (y * W + x) * 4;
            p[0] = clamp8((-dx * inv * 0.5 + 0.5) * 255);
            p[1] = clamp8((-dy * inv * 0.5 + 0.5) * 255);
            p[2] = clamp8((inv * 0.5 + 0.5) * 255);
            p[3] = 255;
        }
    }
}

static void gen_ui_text(uint8_t* img) {
    g_rng = 5005;
    for (int i = 0; i < W * H; i++) {
        img[i * 4 + 0] = 238; img[i * 4 + 1] = 240;
        img[i * 4 + 2] = 244; img[i * 4 + 3] = 255;
    }
    /* glyph-like bars in text rows plus a colored header band */
    for (int y = 0; y < 28; y++) {
        for (int x = 0; x < W; x++) {
            uint8_t* p = img + (y * W + x) * 4;
            p[0] = 32; p[1] = 84; p[2] = 160;
        }
    }
    for (int row = 0; row < 12; row++) {
        int y0 = 44 + row * 17;
        int x = 12;
        while (x < W - 20) {
            int gw = 3 + rnd() % 6;
            int gh = 7 + rnd() % 5;
            uint8_t shade = (uint8_t)(20 + rnd() % 60);
            for (int y = y0; y < y0 + gh && y < H; y++) {
                for (int xx = x; xx < x + gw && xx < W; xx++) {
                    if ((xx == x || xx == x + gw - 1) && (rnd() & 3) == 0) continue;
                    uint8_t* p = img + (y * W + xx) * 4;
                    p[0] = shade; p[1] = shade; p[2] = shade + 8;
                }
            }
            x += gw + 2 + (rnd() % 7 == 0 ? 9 : 0);
        }
    }
}

static void gen_noise_photo(uint8_t* img) {
    g_rng = 6006;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            double u = x / (double)W, v = y / (double)H;
            uint8_t* p = img + (y * W + x) * 4;
            p[0] = clamp8(120 + 70 * sin(u * 9 + v * 3) + (rndf() - 0.5) * 56);
            p[1] = clamp8(115 + 65 * cos(v * 8 - u * 2) + (rndf() - 0.5) * 56);
            p[2] = clamp8(125 + 60 * sin((u - v) * 11) + (rndf() - 0.5) * 56);
            p[3] = 255;
        }
    }
}

/* ---------------- BC7 mode-6 encoder (corpus only) ---------------- */

static const uint32_t kBc7Weights4[16] = {
    0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64
};

static void put_bits128(uint8_t block[16], uint32_t pos, uint32_t count,
                        uint32_t v) {
    for (uint32_t i = 0; i < count; i++) {
        if ((v >> i) & 1u) {
            uint32_t p = pos + i;
            block[p >> 3] |= (uint8_t)(1u << (p & 7u));
        }
    }
}

static void bc7_encode_mode6(const uint8_t px[16][4], uint8_t block[16]) {
    memset(block, 0, 16);
    /* PCA endpoints in RGBA */
    double mean[4] = {0, 0, 0, 0};
    for (int i = 0; i < 16; i++)
        for (int c = 0; c < 4; c++) mean[c] += px[i][c];
    for (int c = 0; c < 4; c++) mean[c] /= 16;
    double cov[4][4] = {{0}};
    for (int i = 0; i < 16; i++) {
        double d[4];
        for (int c = 0; c < 4; c++) d[c] = px[i][c] - mean[c];
        for (int a = 0; a < 4; a++)
            for (int b = 0; b < 4; b++) cov[a][b] += d[a] * d[b];
    }
    double axis[4] = {1, 0, 0, 0};
    for (int iter = 0; iter < 16; iter++) {
        double next[4] = {0, 0, 0, 0};
        for (int a = 0; a < 4; a++)
            for (int b = 0; b < 4; b++) next[a] += cov[a][b] * axis[b];
        double len = sqrt(next[0] * next[0] + next[1] * next[1] +
                          next[2] * next[2] + next[3] * next[3]);
        if (len < 1e-9) break;
        for (int c = 0; c < 4; c++) axis[c] = next[c] / len;
    }
    double tmin = 1e30, tmax = -1e30;
    double ts[16];
    for (int i = 0; i < 16; i++) {
        double t = 0;
        for (int c = 0; c < 4; c++) t += (px[i][c] - mean[c]) * axis[c];
        ts[i] = t;
        if (t < tmin) tmin = t;
        if (t > tmax) tmax = t;
    }
    uint32_t ep[2][4];
    for (int c = 0; c < 4; c++) {
        ep[0][c] = clamp8(mean[c] + axis[c] * tmin);
        ep[1][c] = clamp8(mean[c] + axis[c] * tmax);
    }
    uint32_t pos = 0;
    put_bits128(block, pos, 7, 1u << 6); /* mode 6 */
    pos += 7;
    for (int c = 0; c < 4; c++) {
        for (int e = 0; e < 2; e++) {
            put_bits128(block, pos, 7, ep[e][c] >> 1);
            pos += 7;
        }
    }
    for (int e = 0; e < 2; e++) {
        /* p-bit is shared across channels; choose from red channel */
        put_bits128(block, pos, 1, ep[e][0] & 1u);
        pos += 1;
    }
    /* Effective endpoints after p-bit: (v7<<1)|p per channel. */
    uint32_t eff[2][4];
    for (int e = 0; e < 2; e++)
        for (int c = 0; c < 4; c++)
            eff[e][c] = (ep[e][c] & ~1u) | (ep[e][0] & 1u);
    for (int i = 0; i < 16; i++) {
        double t = (tmax > tmin) ? (ts[i] - tmin) / (tmax - tmin) : 0;
        int best = 0;
        double best_err = 1e30;
        for (int idx = 0; idx < 16; idx++) {
            double w = kBc7Weights4[idx] / 64.0;
            double err = 0;
            for (int c = 0; c < 4; c++) {
                double v = eff[0][c] * (1 - w) + eff[1][c] * w;
                double d = v - px[i][c];
                err += d * d;
            }
            (void)t;
            if (err < best_err) { best_err = err; best = idx; }
        }
        if (i == 0) {
            put_bits128(block, pos, 3, (uint32_t)(best & 7));
            pos += 3;
        } else {
            put_bits128(block, pos, 4, (uint32_t)best);
            pos += 4;
        }
    }
}


/* Two-subset BC7 modes for a realistic corpus: real BC7 encoders use
 * partitions, and a single-subset-only corpus would flatter the ASTC
 * single-partition transcoder. Partition/anchor tables are the BC7
 * specification constants (same tables as src/bcn_cpu_ref.c). */
static const uint32_t kPart2[64] = {
    0xCCCCu, 0x8888u, 0xEEEEu, 0xECC8u, 0xC880u, 0xFEECu, 0xFEC8u, 0xEC80u,
    0xC800u, 0xFFECu, 0xFE80u, 0xE800u, 0xFFE8u, 0xFF00u, 0xFFF0u, 0xF000u,
    0xF710u, 0x008Eu, 0x7100u, 0x08CEu, 0x008Cu, 0x7310u, 0x3100u, 0x8CCEu,
    0x088Cu, 0x3110u, 0x6666u, 0x366Cu, 0x17E8u, 0x0FF0u, 0x718Eu, 0x399Cu,
    0xAAAAu, 0xF0F0u, 0x5A5Au, 0x33CCu, 0x3C3Cu, 0x55AAu, 0x9696u, 0xA55Au,
    0x73CEu, 0x13C8u, 0x324Cu, 0x3BDCu, 0x6996u, 0xC33Cu, 0x9966u, 0x0660u,
    0x0272u, 0x04E4u, 0x4E40u, 0x2720u, 0xC936u, 0x936Cu, 0x39C6u, 0x639Cu,
    0x9336u, 0x9CC6u, 0x817Eu, 0xE718u, 0xCCF0u, 0x0FCCu, 0x7744u, 0xEE22u
};
static const uint32_t kAnchor2[64] = {
    15,15,15,15,15,15,15,15, 15,15,15,15,15,15,15,15,
    15, 2, 8, 2, 2, 8, 8,15,  2, 8, 2, 2, 8, 8, 2, 2,
    15,15, 6, 8, 2, 8,15,15,  2, 8, 2, 2, 2,15,15,  6,
     6, 2, 6, 8,15,15, 2, 2, 15,15,15,15,15, 2, 2,15
};
static const uint32_t kWeights2_[4] = {0, 21, 43, 64};
static const uint32_t kWeights3_[8] = {0, 9, 18, 27, 37, 46, 55, 64};

/* PCA endpoint line for a subset of texels (mask bit i set). */
static void subset_line(const uint8_t px[16][4], uint32_t mask, int channels,
                        double ep[2][4]) {
    double mean[4] = {0, 0, 0, 0};
    int cnt = 0;
    for (int i = 0; i < 16; i++) if (mask & (1u << i)) {
        cnt++;
        for (int c = 0; c < channels; c++) mean[c] += px[i][c];
    }
    if (cnt == 0) {
        for (int c = 0; c < 4; c++) ep[0][c] = ep[1][c] = (c == 3 ? 255 : 0);
        return;
    }
    for (int c = 0; c < channels; c++) mean[c] /= cnt;
    double cov[4][4] = {{0}};
    for (int i = 0; i < 16; i++) if (mask & (1u << i)) {
        double d[4] = {0, 0, 0, 0};
        for (int c = 0; c < channels; c++) d[c] = px[i][c] - mean[c];
        for (int a = 0; a < channels; a++)
            for (int b = 0; b < channels; b++) cov[a][b] += d[a] * d[b];
    }
    double axis[4] = {1, 0, 0, 0};
    for (int iter = 0; iter < 12; iter++) {
        double next[4] = {0, 0, 0, 0};
        for (int a = 0; a < channels; a++)
            for (int b = 0; b < channels; b++) next[a] += cov[a][b] * axis[b];
        double len = 0;
        for (int c = 0; c < channels; c++) len += next[c] * next[c];
        len = sqrt(len);
        if (len < 1e-9) break;
        for (int c = 0; c < 4; c++) axis[c] = next[c] / len;
    }
    double tmin = 1e30, tmax = -1e30;
    for (int i = 0; i < 16; i++) if (mask & (1u << i)) {
        double t = 0;
        for (int c = 0; c < channels; c++) t += (px[i][c] - mean[c]) * axis[c];
        if (t < tmin) tmin = t;
        if (t > tmax) tmax = t;
    }
    for (int c = 0; c < 4; c++) {
        double m = c < channels ? mean[c] : 255.0;
        double a = c < channels ? axis[c] : 0.0;
        ep[0][c] = m + a * tmin;
        ep[1][c] = m + a * tmax;
    }
}

/* Expand a stored endpoint component the way the decoder does. */
static uint32_t bc7_expand(uint32_t stored, uint32_t pbit, uint32_t bits,
                           int has_pbit) {
    uint32_t v = has_pbit ? ((stored << 1) | pbit) : stored;
    uint32_t tcb = bits + (has_pbit ? 1u : 0u);
    return (v << (8u - tcb)) | (v >> (2u * tcb - 8u));
}

/* Encode one two-subset mode (1, 3 or 7) for a partition. */
static void bc7_encode_2sub(const uint8_t px[16][4], int mode, uint32_t part,
                            uint8_t block[16]) {
    /* mode params: color bits, alpha bits, endpoint p-bit, shared
     * p-bit, index bits */
    static const struct { int cb, ab, ep, sp, ib; } kModes[8] = {
        {4,0,1,0,3},{6,0,0,1,3},{5,0,0,0,2},{7,0,1,0,2},
        {5,6,0,0,2},{7,8,0,0,2},{7,7,1,0,4},{5,5,1,0,2},
    };
    int cb = kModes[mode].cb, ab = kModes[mode].ab;
    int epb = kModes[mode].ep, spb = kModes[mode].sp, ib = kModes[mode].ib;
    int channels = ab ? 4 : 3;
    memset(block, 0, 16);
    uint32_t mask1 = kPart2[part];
    double line[2][2][4];
    subset_line(px, ~mask1 & 0xFFFFu, channels, line[0]);
    subset_line(px, mask1, channels, line[1]);

    /* Quantize endpoints: brute force p-bit choices. */
    uint32_t stored[4][4]; /* [endpoint][channel] */
    uint32_t pbits[4] = {0, 0, 0, 0};
    for (int sub = 0; sub < 2; sub++) {
        double best = 1e30;
        uint32_t best_stored[2][4] = {{0}};
        uint32_t best_p[2] = {0, 0};
        int p_options = epb ? 4 : 2;
        for (int po = 0; po < p_options; po++) {
            uint32_t p[2];
            if (epb) { p[0] = po & 1u; p[1] = (po >> 1) & 1u; }
            else { p[0] = p[1] = (uint32_t)po; }
            double err = 0;
            uint32_t st[2][4] = {{0}};
            for (int e = 0; e < 2; e++) {
                for (int c = 0; c < channels; c++) {
                    uint32_t bits = c < 3 ? (uint32_t)cb : (uint32_t)ab;
                    double target = line[sub][e][c];
                    double be = 1e30;
                    uint32_t bs = 0;
                    for (uint32_t sv = 0; sv < (1u << bits); sv++) {
                        double v = bc7_expand(sv, p[e], bits, epb || spb);
                        double d = v - target;
                        if (d * d < be) { be = d * d; bs = sv; }
                    }
                    st[e][c] = bs;
                    err += be;
                }
            }
            if (err < best) {
                best = err;
                memcpy(best_stored, st, sizeof(st));
                best_p[0] = p[0]; best_p[1] = p[1];
            }
        }
        for (int e = 0; e < 2; e++) {
            for (int c = 0; c < 4; c++) stored[sub * 2 + e][c] = best_stored[e][c];
            pbits[sub * 2 + e] = best_p[e];
        }
    }
    uint32_t eff[4][4];
    for (int e = 0; e < 4; e++) {
        for (int c = 0; c < 4; c++) {
            uint32_t bits = c < 3 ? (uint32_t)cb : (uint32_t)ab;
            eff[e][c] = (c < channels)
                ? bc7_expand(stored[e][c], pbits[e], bits, epb || spb)
                : 255u;
        }
    }

    uint32_t pos = 0;
    put_bits128(block, pos, (uint32_t)(mode + 1), 1u << mode);
    pos += (uint32_t)(mode + 1);
    put_bits128(block, pos, 6, part);
    pos += 6;
    for (int c = 0; c < 3; c++)
        for (int e = 0; e < 4; e++) {
            put_bits128(block, pos, (uint32_t)cb, stored[e][c]);
            pos += (uint32_t)cb;
        }
    if (ab) {
        for (int e = 0; e < 4; e++) {
            put_bits128(block, pos, (uint32_t)ab, stored[e][3]);
            pos += (uint32_t)ab;
        }
    }
    if (epb) {
        for (int e = 0; e < 4; e++) put_bits128(block, pos++, 1, pbits[e]);
    } else if (spb) {
        for (int sub = 0; sub < 2; sub++)
            put_bits128(block, pos++, 1, pbits[sub * 2]);
    }
    const uint32_t* weights = ib == 2 ? kWeights2_ : kWeights3_;
    for (int i = 0; i < 16; i++) {
        int sub = (mask1 >> i) & 1u;
        int anchor = (i == 0) || ((uint32_t)i == kAnchor2[part]);
        int max_idx = anchor ? (1 << (ib - 1)) : (1 << ib);
        int best = 0;
        double best_err = 1e30;
        for (int idx = 0; idx < max_idx; idx++) {
            double w = weights[idx] / 64.0;
            double err = 0;
            for (int c = 0; c < channels; c++) {
                double v = eff[sub * 2][c] * (1 - w) + eff[sub * 2 + 1][c] * w;
                double d = v - px[i][c];
                err += d * d;
            }
            if (err < best_err) { best_err = err; best = idx; }
        }
        put_bits128(block, pos, (uint32_t)(anchor ? ib - 1 : ib),
                    (uint32_t)best);
        pos += (uint32_t)(anchor ? ib - 1 : ib);
    }
}

/* Best of mode 6 and the two-subset modes, judged by decoding with
 * the repo CPU reference and comparing to the original block. */
static void bc7_encode_best(const uint8_t px[16][4], uint8_t block[16]) {
    int opaque = 1;
    for (int i = 0; i < 16; i++) if (px[i][3] != 255) opaque = 0;
    uint8_t best_block[16] = {0};
    double best_err = 1e30;
    int modes[3];
    int n_modes;
    if (opaque) { modes[0] = 6; modes[1] = 1; modes[2] = 3; n_modes = 3; }
    else { modes[0] = 6; modes[1] = 7; n_modes = 2; }
    for (int mi = 0; mi < n_modes; mi++) {
        int mode = modes[mi];
        uint32_t parts = (mode == 6) ? 1u : 64u;
        for (uint32_t part = 0; part < parts; part++) {
            uint8_t cand[16];
            if (mode == 6) bc7_encode_mode6(px, cand);
            else bc7_encode_2sub(px, mode, part, cand);
            uint32_t out[16];
            bifrost_cpu_decode_bcn_block_rgba8(
                VK_FORMAT_BC7_UNORM_BLOCK, cand, out);
            double err = 0;
            for (int i = 0; i < 16; i++) {
                for (int c = 0; c < 4; c++) {
                    int d = (int)((out[i] >> (c * 8)) & 0xFFu) - px[i][c];
                    err += (double)(d * d);
                }
            }
            if (err < best_err) {
                best_err = err;
                memcpy(best_block, cand, 16);
            }
        }
    }
    memcpy(block, best_block, 16);
}

/* ---------------- metrics ---------------- */

static double psnr(const uint8_t* a, const uint8_t* b, int channels) {
    double sse = 0;
    long cnt = 0;
    for (int i = 0; i < W * H; i++) {
        for (int c = 0; c < channels; c++) {
            int e = (int)a[i * 4 + c] - (int)b[i * 4 + c];
            sse += (double)(e * e);
            cnt++;
        }
    }
    if (sse == 0) return 99.0;
    return 10.0 * log10(255.0 * 255.0 / (sse / cnt));
}

/* Windowed SSIM, 8x8 non-overlapping windows, per channel averaged. */
static double ssim(const uint8_t* a, const uint8_t* b, int channels) {
    const double c1 = (0.01 * 255) * (0.01 * 255);
    const double c2 = (0.03 * 255) * (0.03 * 255);
    double total = 0;
    long windows = 0;
    for (int c = 0; c < channels; c++) {
        for (int wy = 0; wy < H; wy += 8) {
            for (int wx = 0; wx < W; wx += 8) {
                double ma = 0, mb = 0;
                for (int y = 0; y < 8; y++)
                    for (int x = 0; x < 8; x++) {
                        ma += a[((wy + y) * W + wx + x) * 4 + c];
                        mb += b[((wy + y) * W + wx + x) * 4 + c];
                    }
                ma /= 64; mb /= 64;
                double va = 0, vb = 0, cov = 0;
                for (int y = 0; y < 8; y++)
                    for (int x = 0; x < 8; x++) {
                        double da = a[((wy + y) * W + wx + x) * 4 + c] - ma;
                        double db = b[((wy + y) * W + wx + x) * 4 + c] - mb;
                        va += da * da; vb += db * db; cov += da * db;
                    }
                va /= 63; vb /= 63; cov /= 63;
                total += ((2 * ma * mb + c1) * (2 * cov + c2)) /
                         ((ma * ma + mb * mb + c1) * (va + vb + c2));
                windows++;
            }
        }
    }
    return total / windows;
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

int main(void) {
    static uint8_t orig[W * H * 4], ref[W * H * 4];
    static uint8_t astc4[W * H * 4], astc6[W * H * 4];
    struct {
        const char* name;
        void (*gen)(uint8_t*);
    } corpus[] = {
        {"photo", gen_photo},
        {"hard-edges", gen_hard_edges},
        {"alpha-cutout", gen_alpha_cutout},
        {"normal-map", gen_normal_map},
        {"ui-text", gen_ui_text},
        {"noise-photo", gen_noise_photo},
    };
    int n_items = (int)(sizeof(corpus) / sizeof(corpus[0]));
    printf("| item | BC7 PSNR vs orig | ASTC4 PSNR vs BC7dec | ASTC4 SSIM | "
           "ASTC6 PSNR vs BC7dec | ASTC6 SSIM |\n");
    printf("|---|---|---|---|---|---|\n");
    double sum_p4 = 0, sum_s4 = 0, sum_p6 = 0, sum_s6 = 0;
    double worst_p4 = 99, worst_s4 = 1, worst_p6 = 99, worst_s6 = 1;
    double encode_ms4 = 0, encode_ms6 = 0;
    const char* cache_dir = getenv("ASTC_SPIKE_CACHE");
    for (int item = 0; item < n_items; item++) {
        char cache_path[512];
        int cache_hit = 0;
        if (cache_dir) {
            snprintf(cache_path, sizeof(cache_path), "%s/%s.bin",
                     cache_dir, corpus[item].name);
            FILE* f = fopen(cache_path, "rb");
            if (f) {
                cache_hit = fread(orig, 1, sizeof(orig), f) == sizeof(orig) &&
                            fread(ref, 1, sizeof(ref), f) == sizeof(ref);
                fclose(f);
            }
        }
        if (!cache_hit) {
        corpus[item].gen(orig);
        /* BC7 encode + repo CPU decode = reference (RGBA8 path) */
        for (int by = 0; by < H / 4; by++) {
            for (int bx = 0; bx < W / 4; bx++) {
                uint8_t px[16][4];
                for (int y = 0; y < 4; y++)
                    for (int x = 0; x < 4; x++)
                        memcpy(px[y * 4 + x],
                               orig + ((by * 4 + y) * W + bx * 4 + x) * 4, 4);
                uint8_t block[16];
                bc7_encode_best(px, block);
                uint32_t out[16];
                bifrost_cpu_decode_bcn_block_rgba8(
                    VK_FORMAT_BC7_UNORM_BLOCK, block, out);
                for (int y = 0; y < 4; y++)
                    for (int x = 0; x < 4; x++) {
                        uint32_t v = out[y * 4 + x];
                        uint8_t* p = ref + ((by * 4 + y) * W + bx * 4 + x) * 4;
                        p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF;
                        p[2] = (v >> 16) & 0xFF; p[3] = (v >> 24) & 0xFF;
                    }
            }
        }
        if (cache_dir) {
            FILE* f = fopen(cache_path, "wb");
            if (f) {
                fwrite(orig, 1, sizeof(orig), f);
                fwrite(ref, 1, sizeof(ref), f);
                fclose(f);
            }
        }
        }
        /* ASTC 4x4 transcode from reference, timed (best of 3) */
        double best4 = 1e30, best6 = 1e30;
        static uint8_t blocks4[(H / 4) * (W / 4)][16];
        for (int rep = 0; rep < 3; rep++) {
            double t0 = now_ms();
            for (int by = 0; by < H / 4; by++) {
                for (int bx = 0; bx < W / 4; bx++) {
                    uint8_t px[16 * 4];
                    for (int y = 0; y < 4; y++)
                        memcpy(px + y * 16,
                               ref + ((by * 4 + y) * W + bx * 4) * 4, 16);
                    bifrost_astc_encode_block(px, 4, 4,
                                              blocks4[by * (W / 4) + bx]);
                }
            }
            double dt = now_ms() - t0;
            if (dt < best4) best4 = dt;
        }
        for (int by = 0; by < H / 4; by++) {
            for (int bx = 0; bx < W / 4; bx++) {
                uint8_t dec[16 * 4];
                bifrost_astc_decode_block(blocks4[by * (W / 4) + bx], 4, 4, dec);
                for (int y = 0; y < 4; y++)
                    memcpy(astc4 + ((by * 4 + y) * W + bx * 4) * 4,
                           dec + y * 16, 16);
            }
        }
        static uint8_t blocks6[((H + 5) / 6) * ((W + 5) / 6)][16];
        for (int rep = 0; rep < 3; rep++) {
            double t0 = now_ms();
            for (int by = 0; by < H; by += 6) {
                for (int bx = 0; bx < W; bx += 6) {
                    uint8_t px[36 * 4];
                    for (int y = 0; y < 6; y++) {
                        int sy = by + y < H ? by + y : H - 1;
                        for (int x = 0; x < 6; x++) {
                            int sx = bx + x < W ? bx + x : W - 1;
                            memcpy(px + (y * 6 + x) * 4,
                                   ref + (sy * W + sx) * 4, 4);
                        }
                    }
                    bifrost_astc_encode_block(
                        px, 6, 6,
                        blocks6[(by / 6) * ((W + 5) / 6) + bx / 6]);
                }
            }
            double dt = now_ms() - t0;
            if (dt < best6) best6 = dt;
        }
        for (int by = 0; by < H; by += 6) {
            for (int bx = 0; bx < W; bx += 6) {
                uint8_t dec[36 * 4];
                bifrost_astc_decode_block(
                    blocks6[(by / 6) * ((W + 5) / 6) + bx / 6], 6, 6, dec);
                for (int y = 0; y < 6 && by + y < H; y++) {
                    int cw = bx + 6 <= W ? 6 : W - bx;
                    memcpy(astc6 + ((by + y) * W + bx) * 4,
                           dec + y * 24, (size_t)cw * 4);
                }
            }
        }
        encode_ms4 += best4;
        encode_ms6 += best6;
        double p_bc7 = psnr(orig, ref, 4);
        double p4 = psnr(ref, astc4, 4), s4 = ssim(ref, astc4, 4);
        double p6 = psnr(ref, astc6, 4), s6 = ssim(ref, astc6, 4);
        printf("| %s | %.2f | %.2f | %.4f | %.2f | %.4f |\n",
               corpus[item].name, p_bc7, p4, s4, p6, s6);
        sum_p4 += p4; sum_s4 += s4; sum_p6 += p6; sum_s6 += s6;
        if (p4 < worst_p4) worst_p4 = p4;
        if (s4 < worst_s4) worst_s4 = s4;
        if (p6 < worst_p6) worst_p6 = p6;
        if (s6 < worst_s6) worst_s6 = s6;
    }
    double mpix = (double)n_items * W * H / 1e6;
    printf("\nmean ASTC4 PSNR %.2f worst %.2f, mean SSIM %.4f worst %.4f\n",
           sum_p4 / n_items, worst_p4, sum_s4 / n_items, worst_s4);
    printf("mean ASTC6 PSNR %.2f worst %.2f, mean SSIM %.4f worst %.4f\n",
           sum_p6 / n_items, worst_p6, sum_s6 / n_items, worst_s6);
    printf("encode ASTC4 %.1f ms/MPix, ASTC6 %.1f ms/MPix (host CPU, "
           "encode only, best of 3)\n",
           encode_ms4 / mpix, encode_ms6 / mpix);
    printf("bytes per 256x256: RGBA8 %d, BC7 %d, ASTC4 %d, ASTC6 %d\n",
           W * H * 4, W * H, W * H, ((W + 5) / 6) * ((H + 5) / 6) * 16);
    return 0;
}
