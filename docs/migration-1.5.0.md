# Migrating to Bifröst 1.5.0 — "Governor & Benchmark"

## Why there is no 1.4.0

1.4.0 was reserved for BC7→ASTC transcoding. The spike measured it
against thresholds fixed before measuring and returned **no-ship**:
ASTC 4x4 saved 75% memory and passed PSNR, but failed SSIM
(mean 0.9660 / worst 0.8643 vs 0.97 / 0.90) and encode time
(178.7 ms/MPix vs a 100 ms budget), and a CPU-only path cannot cover
GPU-only uploads honestly. The version stayed 1.3.0 and the registry
did not change. The next release is therefore 1.5.0; the numbering gap
is the record of that decision, not a missing release.

## What is new

- **Fidelity governor** (registry `governor`, class `variant`): three
  player modes — Stabil, Seimbang, Kualitas — behind an SDK callback.
  Feed frame times or present timestamps; inject thermal/headroom when
  you have it; receive recommendations. Render scale is
  *porter-advised*: the layer cannot change resolution alone and never
  claims to. Approx allowance, AFBC guard, and lazy transient depth
  are *layer-applied* for objects created after a recommendation.
- **Layer present hook**: `vkQueuePresentKHR` is intercepted to feed
  present timestamps when `BIFROST_GOVERNOR=stable|balanced|quality`
  is set. Default is off; behavior without the env var is unchanged.
- **Benchmark protocol**: `bifrost bench-protocol` — three conditions
  (stock, Bifröst honest, Bifröst honest + governor Seimbang), five
  measured runs each, medians, deltas vs stock, and negative results
  (Bifröst slower than stock) reported explicitly. Without measured
  runs it prints `device_unproven` with null medians.
- SDK exports grow from 6 to 12 symbols (six `bifrost_governor_*`
  functions). Telemetry counters grow from 40 to 43
  (`governor_recommendations_issued`, `governor_level_switches`,
  `governor_oscillation_guard_trips`).

## Compatibility

- No feature advertising changes. Governor is opt-in via SDK or env.
- `BifrostGovernorRecommendation` is size-prefixed for ABI growth;
  check `size` before reading newer fields in future versions.
- Ports that ignore the governor see no behavior change.

## Not yet proven

Benchmark medians, thermal behavior, and governor level behavior under
a real game workload on Mali hardware are unmeasured.
`bifrost_bench --governor-test` (device tier, NOT run in host CI)
checks policy traces on the device CPU and prints the protocol plan;
the numbers gate is 3×5 measured workload runs fed to
`bifrost bench-protocol --input`.
