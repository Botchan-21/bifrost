# Changelog

## 1.5.1 — device-gate fixes (unreleased)

First device gate on real Mali hardware (Infinix X678B, MT6789,
Mali-G57 MC2, Android 14, Vulkan 1.1.177) ran 2026-12-21: probe and
governor passed; selftest, timeline, and dynamic-rendering gates
failed. Root causes and fixes:

- **Vendored header sType rotation:** nine `VkStructureType` values in
  `include/vulkan/vulkan_core.h` (timeline semaphore + dynamic
  rendering blocks) were rotated versus the Khronos spec. Layer and
  harness shared the wrong macros, so host tests passed while the
  driver misread every struct. Values corrected; host regression test
  pins all 92 vendored sTypes to spec literals.
- **Native timeline finite-timeout workaround:** the stock Mali-G57
  driver returns `VK_ERROR_DEVICE_LOST` instead of `VK_TIMEOUT` when a
  native timeline wait with timeout > 0 expires unmet (verified
  bypassing Bifröst). Finite host waits now poll with timeout-0 waits
  to the deadline, preserving semantics.
- **Dynamic-rendering harness winding:** the fullscreen triangle is
  clockwise in Vulkan framebuffer coordinates; the harness declared
  CCW front with back culling, so the classic golden pass culled it
  (the dynamic pass only appeared to work via the EDS front-cull
  second draw). Harness now declares clockwise front and prints
  pixel-diff diagnostics.
- **EDS setter outside rendering segfault:** resolving an EDS variant
  for a dynamic-rendering pipeline outside rendering built a pipeline
  with neither render pass nor rendering info. Variant resolution is
  now deferred until bind inside rendering.
- **Selftest blitter env:** direct `bifrost_bench --selftest` now
  defaults `BIFROST_SWAPCHAIN_BLIT_RP=on` (as the CLI already did) so
  stage 9c certifies the RenderPass blitter instead of silently
  falling back to a native blit.

Rerun on the same device: all five gates pass (probe, selftest 10/10,
timeline, dynamic rendering with 0 differing pixels, governor policy
traces). Honest limits: this device has native timeline semaphores,
so the timeline gate proves native passthrough + the timeout
workaround, not emulation on a non-native driver; governor benchmark
medians and thermal behavior remain `device_unproven` until measured
workload runs exist.

## 1.5.0 — "Governor & Benchmark" (unreleased)

### Added

- Fidelity governor, registry class `variant`: three player modes
  (Stabil / Seimbang / Kualitas) behind an SDK callback
  (`bifrost_governor_*`, SDK exports 6 -> 12). Deterministic policy core
  (`src/governor.c`): frame-time ring buffer with p50/p95/p99,
  hysteresis dead band, cooldowns, oscillation guard, switch rate
  limit, injectable thermal/headroom caps. Render scale is
  porter-advised only — the layer cannot change resolution alone;
  approx/AFBC/lazy-transient toggles are layer-applied for newly
  created objects. Layer present hook via intercepted
  `vkQueuePresentKHR`, opt-in with `BIFROST_GOVERNOR=stable|balanced|quality`
  (default off).
- Benchmark protocol CLI `bifrost bench-protocol`: three conditions
  (stock, Bifröst honest, Bifröst honest + governor Seimbang) x five
  measured runs, medians, deltas vs stock, negative results reported
  explicitly. Without measured device runs it reports
  `device_unproven` with null medians; it never estimates numbers.
  Schema: `profiles/schema/benchmark-report.schema.json`.
- Telemetry counters `governor_recommendations_issued`,
  `governor_level_switches`, `governor_oscillation_guard_trips`
  (43 total). Device harness `bifrost_bench --governor-test`.
  **Not run yet:** benchmark medians and thermal behavior on real Mali
  hardware remain unproven; host results do not claim them.

### Note on numbering

- There is no 1.4.0 release. It was reserved for BC7->ASTC; the spike
  returned no-ship against pre-stated SSIM/encode-time thresholds, so
  the version stayed 1.3.0. See `docs/migration-1.5.0.md`.

## 1.3.0 — "Dynamic Rendering" (unreleased)

### Added

- `VK_KHR_dynamic_rendering` emulation, registry class `variant` (was
  `impossible`): `vkCmdBeginRendering`/`vkCmdEndRendering` translated to a
  synthesized classic render pass + framebuffer from a bounded, pin-aware
  cache (`src/dynamic.c`, `src/dynamic_layer.c`), carrying attachment
  formats/samples, load/store/clear values, resolve attachments, viewMask
  (multiview), layerCount, and suspend/resume (forced STORE/LOAD).
  Pipelines created with `VkPipelineRenderingCreateInfo` are created
  against a synthesized compatible render pass.
- `VK_EXT_extended_dynamic_state` (EDS1) emulation, registry class
  `variant` (was `impossible`): `vkCmdSet*` state captured per command
  buffer and baked into bounded per-pipeline variant pipelines (32 per
  pipeline, LRU eviction of unbound variants), including
  viewport/scissor-with-count and vertex-input binding strides.
- Telemetry counters `dynamic_rendering_translations`,
  `dynamic_renderpasses_synthesized`, `dynamic_framebuffer_cache_hits`,
  `dynamic_framebuffer_cache_misses`, `eds_variant_pipelines_created`
  (40 total).
- Device test tier gains a dynamic-rendering subset (dynamic vs classic
  render pass readback comparison, EDS state changes, suspend/resume).
  **Not run yet:** the device gate on real Mali hardware remains
  unproven; host results do not claim it.

### Changed

- Requesting dynamic rendering or extended dynamic state in honest mode
  no longer fails `vkCreateDevice`. Limits are stated in
  `docs/migration-1.3.0.md` (8 color attachments, separate stencil
  attachment with a different format than depth dropped, depth resolve
  not representable in a classic render pass, EDS2 not emulated).

## 1.2.0 — "Timeline" (unreleased)

### Added

- `VK_KHR_timeline_semaphore` emulation, registry class `variant` (was
  `impossible`): exact monotonic counter, host wait-any/all with timeout,
  host signal, and counter query on a pure C11 state machine
  (`src/timeline.c`); queue-submit waits translated to pooled binary
  shadow semaphores signaled by a per-device waiter thread, queue-submit
  signals applied after an internal fence retires
  (`src/timeline_layer.c`). Advertised honestly in honest/compat modes;
  native timeline drivers pass through untouched. Telemetry counters
  `timeline_waits_emulated`, `timeline_signals_emulated`,
  `timeline_submit_translations` (35 total).
- Device test tier gains a timeline subset (host signal/wait, GPU signal
  via submit, wait-any/all, timeout). **Not run yet:** the device gate on
  real Mali hardware remains unproven; host results do not claim it.

### Changed

- Requesting timeline semaphores in honest mode no longer fails
  `vkCreateDevice`; dynamic rendering and extended dynamic state remain
  `impossible` until 1.3.0. See `docs/migration-1.2.0.md` for costs and
  limits (waiter thread, fence-retirement signal visibility, no
  import/export).

## 1.1.0 — "Honest Core" (unreleased)

Versioning: first digit only for a direction change or a new technique,
middle digit for updates like this, last digit for patches; each digit 0–100.

### Breaking: honest feature advertising by default

Features that 1.0.0 advertised as `VK_TRUE` but only stubbed —
`fillModeNonSolid`, `depthClamp`, `logicOp`, `VK_EXT_robustness2`,
`VK_EXT_depth_clip_enable`, `VK_EXT_custom_border_color` — are **no longer
advertised** in the default honest mode. Games that refuse to start without
them need the legacy behavior explicitly:

```bash
BIFROST_SPOOF=compat   # exact 1.0.0 advertise-and-strip behavior
# or use the mali-compat-legacy profile
```

`BIFROST_SPOOF=1` is accepted as an alias for `compat` throughout 1.x.
Explicitly requesting an impossible feature (timeline semaphore, dynamic
rendering, extended dynamic state) that the driver does not provide now
fails `vkCreateDevice` with `VK_ERROR_FEATURE_NOT_PRESENT` in honest mode
instead of being stripped silently.

### Added

- Capability registry (`src/registry.c`): every feature classified
  native/exact/variant/approx/stub/impossible, with telemetry counter and
  test per entry; README table generated from it (`bifrost docs --check`).
- `BIFROST_ALLOW_APPROX=bcn,dualsrc,fp16|all|none` policy for approximated
  features; stub sanitization counters (`depthclamp_sanitized`,
  `robustness2_stubbed`, `custom_border_stubbed`, `depth_clip_stubbed`,
  `format_feature_flags2_populated`; 32 counters total).
- Device report + profile schema v1 (`profiles/schema/`), zero-dependency
  validators, `bifrost report` porter/player summaries, probe micro-tests in
  child processes (crash/timeout recorded, not fatal).
- Public C SDK (`sdk/include/bifrost/bifrost_sdk.h`, `libbifrost_sdk.so`):
  query/enumerate/policy/report with ABI versioning; examples for query-only,
  shim-wrapper, and offscreen triangle paths.
- AAR with Prefab modules (`sdk/android/`, arm64-v8a only, 16 KB aligned)
  and `bifrost stage-apk --mode sdk` with profile manifest staging.
- Host/device test tiers and CI workflow files. Device gates remain a
  physical-hardware release gate, never claimed from host CI.
- NOTICE, THIRD_PARTY.md clean-room policy, CONTRIBUTING with DCO.

### Not in 1.1.0

Timeline semaphore emulation (1.2.0), dynamic rendering (1.3.0), BC7→ASTC
(1.4.0), governor/benchmark (1.5.0), `bifrost-profiles` and
`bifrost-manager` repositories. Those features report class `impossible`
until they land with device proof.

## 1.0.0

Initial Gold Master: layer + shim, BCn GPU transcoding, sync2/copy2
translation, AFBC/TBDR optimization, SPIR-V patcher, 27 telemetry counters.
