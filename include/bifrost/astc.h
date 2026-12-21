/* Bifröst ASTC LDR subset codec (1.4.0 spike).
 *
 * A deliberately small, spec-faithful subset of ASTC LDR sufficient to
 * transcode BC7-decoded RGBA8 blocks:
 *   - footprints 4x4 and 6x6 texels (128-bit blocks)
 *   - single partition, no dual plane
 *   - color endpoint modes 8 (LDR RGB direct, alpha = 255) and
 *     12 (LDR RGBA direct), plus void-extent constant blocks
 *   - weight grids up to the footprint, integer-sequence-encoded weights
 *     and endpoints exactly as the Khronos Data Format specification
 *     defines (trit/quint/bit ranges, endpoint and weight
 *     unquantization, bilinear weight infill)
 *
 * The decoder accepts exactly this subset and rejects everything else,
 * so host tests prove the encoder emits blocks a conforming ASTC
 * decoder reads back as intended. It is not a general ASTC decoder.
 *
 * Byte-domain contract: input and output are 8-bit encoded values.
 * For sRGB formats the ASTC interpolation happens on the encoded
 * bytes before the sRGB EOTF, exactly like BC7 sRGB decoding, so
 * transcoding BC7_SRGB -> ASTC_SRGB in byte domain is correct.
 * UNORM is the same byte domain without conversion.
 */
#ifndef BIFROST_ASTC_H
#define BIFROST_ASTC_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bits an integer sequence of `count` values in range 0..range_max
 * occupies. range_max must be one of the ASTC ranges
 * (1,2,3,4,5,7,9,11,15,19,23,31,39,47,63,79,95,127,159,191,255). */
uint32_t bifrost_astc_ise_bits(uint32_t count, uint32_t range_max);

/* Encode one block. `rgba` is tightly packed bw*bh RGBA8 texels.
 * bw/bh must be 4 or 6. Returns false for unsupported footprints. */
bool bifrost_astc_encode_block(const uint8_t* rgba, uint32_t bw, uint32_t bh,
                               uint8_t out_block[16]);

/* Decode one block of the subset above into tightly packed RGBA8.
 * Returns false (writing nothing) for blocks outside the subset:
 * multi-partition, dual-plane, other endpoint modes, reserved block
 * modes, weight grids larger than the footprint. */
bool bifrost_astc_decode_block(const uint8_t block[16], uint32_t bw, uint32_t bh,
                               uint8_t* rgba);

#ifdef __cplusplus
}
#endif

#endif /* BIFROST_ASTC_H */
