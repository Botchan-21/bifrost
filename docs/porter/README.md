# Porter guide

Three integration paths, one capability registry:

| Path | What you ship | When |
|---|---|---|
| A. Layer in APK | `libVkLayer_bifrost.so` in `jniLibs/arm64-v8a`, enable `VK_LAYER_BIFROST_mali_bridge` | Standard Vulkan loader apps |
| B. Shim | `libvkshim.so`, point your loader at it (`SDL_HINT_VULKAN_LIBRARY=libvkshim.so`) | Emulators/wrappers that load the driver themselves |
| C. Query-only SDK | `libbifrost_sdk.so` + `bifrost_sdk.h` | You only want to know what can be trusted, then choose your own path |

Android's loader only searches an app's own native library directory for
layers in non-debuggable apps, so there is no global install: Bifröst works
for ports and emulators that embed it. That limit is stated, not hidden.

## Ask before you write code

```c
#include "bifrost/bifrost_sdk.h"
BifrostInitInfo info = { sizeof(info), BIFROST_SDK_ABI_VERSION, NULL, NULL };
BifrostHandle h;
bifrost_init(&info, &h);
BifrostFeatureInfo f = { sizeof(f), NULL, BIFROST_EMU_IMPOSSIBLE, 0, NULL };
bifrost_query_feature(h, "timeline_semaphore", &f);
/* f.cls is the effective class on this device; f.note says the compromise */
```

Classes: `native` (driver), `exact`, `variant` (same contract, other
mechanism), `approx` (measurable loss), `stub` (compat mode only, behavior
dropped), `impossible` (refused honestly). The CLI gives the same answer:
`bifrost registry`, `bifrost report --profile <name> --json`.

## Policy and profiles

Profiles are schema-v1 JSON (`profiles/schema/profile.schema.json`): mode
(stable/balanced/quality), env, `requires[]` with the worst class you accept
per feature, and a `tested` label (null = untested, never a default).
`bifrost_set_policy` rejects a profile whose requirements exceed the device
instead of letting it fail later as a black screen.

Environment: `BIFROST_SPOOF=honest|compat|off` (default honest; `1` =
compat), `BIFROST_ALLOW_APPROX=bcn,dualsrc,fp16|all|none`,
`BIFROST_BCN_MODE=hybrid|rgba8|cpu|off`, `BIFROST_CACHE_DIR`,
`BIFROST_TELEMETRY_PATH`.

## Packaging

- AAR: `sdk/android/` Gradle module, Prefab package `bifrost` with modules
  `bifrost_sdk`, `VkLayer_bifrost`, `vkshim`; arm64-v8a only, 16 KB aligned.
  CMake consumers: `find_package(bifrost REQUIRED CONFIG)` then link
  `bifrost::bifrost_sdk`.
- Manual staging: `bifrost stage-apk <jniLibs> --mode both|layer|shim|sdk
  --profile <name>` also writes `bifrost-profile.json` next to `jniLibs`.

Migration from 1.0.0: see `docs/migration-1.1.0.md`. Migration from 1.1.0:
see `docs/migration-1.2.0.md`. Migration from 1.2.0: see
`docs/migration-1.3.0.md`.

## Timeline semaphores (1.2.0, variant)

`VK_KHR_timeline_semaphore` is emulated when the driver lacks it: exact
monotonic counter/host wait/host signal semantics, queue waits via binary
shadow semaphores, queue signals applied by a waiter thread after an
internal fence retires. Costs: one waiter thread per device and pooled
shadow objects; GPU signals become host-visible at fence retirement, not
at the GPU completion instant. Import/export is not emulated, and the
device gate passed on Mali-G57 MC2 (2026-12-21, 1.5.1) — that device
is native, so it proves native passthrough plus the finite-timeout
polling workaround for its stock driver (which returns
`VK_ERROR_DEVICE_LOST` instead of `VK_TIMEOUT` on expiry); emulation
on a non-native driver remains device-unproven.

## Dynamic rendering + extended dynamic state (1.3.0, variant)

`VK_KHR_dynamic_rendering` and `VK_EXT_extended_dynamic_state` (EDS1) are
emulated when the driver lacks them. Begin/end rendering becomes a
synthesized classic render pass + framebuffer from a bounded pin-aware
cache (128 render passes, 256 framebuffers); EDS1 `vkCmdSet*` state is
captured per command buffer and baked into variant pipelines (bounded at
32 per pipeline). Costs: extra render-pass/framebuffer objects, variant
pipeline creation on first use of a state combination, and possible
tile-flush behavior differences versus native dynamic rendering
(registry risk: `tile_flush`, `state_rewrite`, `extra_memory`). Limits:
at most 8 color attachments; a separate stencil attachment whose format
differs from depth is dropped; depth resolve is not representable in a
classic render pass; EDS2 states are not emulated. The device gate
passed on Mali-G57 MC2 (2026-12-21, 1.5.1): dynamic vs classic
readback identical, EDS state changes and suspend/resume verified.
Native drivers pass through untouched, per feature.

## Governor + benchmark (1.5.0, variant)

The fidelity governor is a policy callback, not a resolution changer:
the layer cannot change a game's render scale by itself, and Bifröst
does not claim it can. Three player modes — **Stabil** (steady 30 fps
budget, scale floor 0.50x), **Seimbang** (60 fps adaptive, floor
0.60x), **Kualitas** (60 fps, floor 0.80x, tolerates more overload
before stepping down) — feed frame times or present timestamps through
the SDK (`bifrost_governor_feed_frame`/`_feed_present`), optionally
inject thermal/headroom signals, and receive recommendations via
callback or poll. Each recommendation separates *porter-advised* render
scale (you apply it) from *layer-applied* toggles (approx allowance,
AFBC guard, lazy transient depth for objects created after the change).
Hysteresis, cooldowns, an oscillation guard, and a switch rate limit
keep the level from flapping; thermal caps apply immediately.
`BIFROST_GOVERNOR=stable|balanced|quality` enables the layer-side
instance fed by intercepted presents (default off).

Benchmarks follow `bifrost bench-protocol`: three conditions (stock,
Bifröst honest, Bifröst honest + governor Seimbang), five measured runs
each, medians, deltas vs stock, and negative results reported as
first-class output. Without measured device runs the protocol reports
`device_unproven` with null medians — it never estimates. Governor
benchmark medians and thermal behavior on real Mali hardware have not
been measured yet: host-proven policy, device-unproven numbers.
