# BC7 to ASTC spike (planned 1.4.0): NO-SHIP

Date: 2026-12-21. Base: main `eee221e` (1.3.0). This spike was the
evidence gate for the planned 1.4.0 "BC7 to ASTC" release: ship only
if transcoding BC7 to ASTC beats the current BC7 to RGBA8 path on
quality, memory, and transcode time. **It does not. 1.4.0 does not
ship; the version stays 1.3.0 and the registry is unchanged.** This
document is the evidence. The spike code (`src/astc.c`,
`include/bifrost/astc.h`, `src/tools/astc_spike.c`) is kept so the
measurement is reproducible and a future attempt starts from data,
not from scratch. It is not linked into the layer, shim, or SDK.

## Thresholds (defined before measuring)

Against the current path (BC7 decoded exactly to RGBA8, class
`exact`, 4 bytes/texel):

- Memory saving vs RGBA8 >= 50%.
- Mean PSNR of ASTC output vs the BC7-decoded reference >= 37 dB,
  worst corpus item >= 30 dB.
- Mean SSIM vs the BC7-decoded reference >= 0.97, worst item >= 0.90.
- Host CPU encode time <= 100 ms/MPix. (The device CPU is slower
  than the host; a host number already over budget means a
  multi-second first-load cost for large textures on device, even
  with the disk cache amortizing repeats.)

## What was built

Pure C11 ASTC LDR encoder/decoder subset (`src/astc.c`):

- Footprints 4x4 and 6x6, single partition, no dual plane.
- CEM 8 (LDR RGB direct) for opaque blocks, CEM 12 (LDR RGBA
  direct) when alpha is present; void-extent for constant blocks
  (exact).
- Spec-faithful integer sequence encoding (trits/quints/bits),
  color/weight unquantization, bilinear weight infill, and decoder
  interpolation rounding, implemented from the Khronos Data Format
  specification. Endpoint pairs are ordered so the blue-contraction
  branch never triggers on encode; the decoder implements it.
- Encoder: PCA endpoint line in RGB(A), candidate weight grids
  (4x4: 4x4 grid range 11 and 3x3 grid range 31; 6x6: 6x6 range 3,
  4x4 range 11, 5x5 range 3, 6x6 range 2), exact decoded SSE per
  candidate, one least-squares endpoint refit.
- Byte-domain contract: input and output are encoded bytes, which
  is what both UNORM and sRGB sampling compare; sRGB EOTF is
  applied by hardware after decode either way.

The decoder accepts exactly this subset and rejects everything
outside it (multi-partition, dual plane, other CEMs, reserved
modes, illegal color ranges, HDR void-extent). Host test
`astc_spike_host` proves: trit/quint pack tables are exact inverses
of spec unpacking (all 243/125 combinations), quantize tables are
true nearest values against the unquantization functions, ISE
roundtrip for every range and count that fits a block, block-mode
encode/decode roundtrip, constant-block exactness, gradient error
bounds, and rejection outside the subset. What host tests cannot
prove is that a real Mali ASTC decoder agrees bit-for-bit; that
needs the device gate, which was not run.

## Corpus and method

Deterministic generated 256x256 textures: photo-like
gradients/noise, hard edges, alpha cutout, normal-map-like,
UI/text-like, noise-photo. **The corpus is synthetic; no real game
corpus was available.** Each item is BC7-encoded with a
multi-mode encoder (modes 1/3/6/7 with full partition search,
judged by decoding with the repo CPU reference), decoded with the
repo CPU BC7 decoder to form the reference (this is exactly what
the current RGBA8 path produces), then transcoded to ASTC 4x4 and
6x6 and decoded with the subset decoder. PSNR/SSIM are measured
against the BC7-decoded reference, so they isolate the loss the
transcode adds on top of BC7. SSIM is windowed 8x8 per channel,
averaged. Encode time is host CPU, encode only, best of 3.
Reproduce with the build command in `src/tools/astc_spike.c`.

## Results

| item | BC7 PSNR vs orig | ASTC4 PSNR vs BC7dec | ASTC4 SSIM | ASTC6 PSNR vs BC7dec | ASTC6 SSIM |
|---|---|---|---|---|---|
| photo | 44.47 | 44.50 | 0.9842 | 38.35 | 0.9368 |
| hard-edges | 42.19 | 37.69 | 0.9956 | 33.22 | 0.9804 |
| alpha-cutout | 36.56 | 35.91 | 0.9883 | 30.84 | 0.9594 |
| normal-map | 31.35 | 31.64 | 0.9635 | 27.06 | 0.8914 |
| ui-text | 33.80 | 55.13 | 0.9998 | 42.17 | 0.9994 |
| noise-photo | 30.57 | 31.06 | 0.8643 | 28.99 | 0.7727 |

- ASTC 4x4: mean PSNR 39.32 dB (pass), worst 31.06 dB (pass);
  mean SSIM 0.9660 (**fail**, threshold 0.97), worst 0.8643
  (**fail**, threshold 0.90).
- ASTC 6x6: mean PSNR 33.44 dB (fail), worst 27.06 dB (fail);
  mean SSIM 0.9234 (fail), worst 0.7727 (fail).
- Memory per 256x256: RGBA8 262144 B, BC7 65536 B, ASTC 4x4
  65536 B (75% saving, pass), ASTC 6x6 29584 B (88.9% saving,
  pass).
- Encode time host CPU: ASTC 4x4 178.7 ms/MPix (**fail**,
  budget 100), ASTC 6x6 255.7 ms/MPix (fail). A stripped
  single-candidate/no-refit variant reaches ~114 ms/MPix including
  decode in the loop, but at lower quality (mean SSIM 0.9653,
  worst 0.8612), so speed and quality cannot both be met by this
  subset.

## Why it fails, and the integration blocker

Quality: a single partition has one endpoint line per block. BC7
source blocks routinely carry two subsets (two lines), and the
transcode cannot represent both. The loss concentrates exactly
where BC7 itself is weakest (noise-photo, normal-map), which is
where a porter can least afford more loss. Fixing this needs
2-partition encoding (procedural partition patterns, seed search)
and/or dual-plane weights — a substantially larger encoder.

Time: even the quality configuration is 1.8x over the host budget,
and the device CPU is slower. First-load transcode of an 8 MPix
texture would take seconds on device; the disk cache only helps
repeat loads.

Integration: the current transcode chooses the target format at
image creation, before the upload path is known. A CPU encoder can
only run when the staging source is host-visible and mapped at
record time. For GPU-only or non-host-visible uploads there is no
fallback once the image exists as ASTC — the copy would have
nowhere correct to land. The ETC2/EAC path avoids this by
transcoding in a GPU compute shader. An ASTC path that is correct
for all uploads needs the same: a GPU ASTC encoder shader, which
cannot be host-verified at all and would ship entirely on device
evidence that does not exist yet. Shipping a CPU-only path that
silently breaks a class of uploads would violate the honesty
contract this project is built on.

## Verdict and what would change it

**No-ship.** No version bump, no registry change, no layer
integration, no device harness (there is nothing integrated to
measure on device). The `bc7_decode` registry entry stays `exact`
via RGBA8.

A future attempt would need, before re-measuring against the same
thresholds:

1. A 2-partition (and possibly dual-plane) encoder subset, to
   close the SSIM gap on two-subset BC7 blocks.
2. A GPU compute encoder shader for upload-path completeness,
   with the CPU encoder as the host-verifiable reference and a
   device gate comparing sampled readback — or a proof that the
   CPU path can cover every upload shape the layer intercepts.
3. A real game texture corpus, or at least BC7 blocks captured
   from real content, replacing the synthetic corpus.
4. Device timing on Mali hardware for whichever encode path ships.

Until then, BC7 to RGBA8 remains the honest trade: exact pixels,
4 bytes/texel.
