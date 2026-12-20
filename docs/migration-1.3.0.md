# Migrating from Bifröst 1.2.0 to 1.3.0

## What changed

`VK_KHR_dynamic_rendering` and `VK_EXT_extended_dynamic_state` move from
registry class `impossible` to `variant`. On drivers without native
support (stock Vulkan 1.1 Mali), Bifröst now advertises both extensions
and the `dynamicRendering` / `extendedDynamicState` features in honest
and compat modes, and emulates them:

- `vkCmdBeginRendering` is translated to a synthesized classic
  `VkRenderPass` + `VkFramebuffer` from a bounded, pin-aware cache
  (128 render passes, 256 framebuffers). Attachment formats and samples
  come from tracked image/view creation; load/store ops, clear values,
  color resolve attachments, `viewMask` (multiview render pass), and
  `layerCount` are carried over. Suspend/resume maps to forced STORE on
  suspend and forced LOAD on resume. Secondary command buffers use
  `VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS`; inheritance rendering
  info is tracked so pipeline variants in a secondary resolve against a
  compatible synthesized render pass.
- Graphics pipelines created with `VkPipelineRenderingCreateInfo` and no
  render pass are created against a synthesized compatible render pass
  (same attachment formats and samples; load/store/layout are not part
  of render-pass compatibility). The create info is deep-cloned so
  variants can be built later; the pipeline cache argument is not used
  for tracked pipelines.
- EDS1 `vkCmdSet*` state (cull mode, front face, primitive topology,
  viewport/scissor-with-count, vertex-input binding stride, depth
  test/write/compare, depth bounds test, stencil test/op) is captured
  per command buffer. Pipelines that declared those states dynamic get
  variant pipelines with the effective state baked in, created on demand
  in a bounded per-pipeline cache (32 variants; least-recently-used
  unbound variants are evicted, and if all are bound the cache exceeds
  the bound rather than destroying a bound pipeline). Binding a pipeline
  or changing EDS state while one is bound binds the matching variant.
- Drivers with native support are untouched, per feature: a driver with
  native dynamic rendering but no EDS (or the reverse) only gets the
  missing half emulated.

Requesting dynamic rendering or extended dynamic state in honest mode no
longer fails `vkCreateDevice` with `VK_ERROR_FEATURE_NOT_PRESENT`.

## Costs and limits, stated plainly

- Extra render-pass/framebuffer objects and variant pipeline creation on
  first use of each state combination (registry risk: `tile_flush`,
  `state_rewrite`, `extra_memory`). Telemetry counters
  `dynamic_rendering_translations`, `dynamic_renderpasses_synthesized`,
  `dynamic_framebuffer_cache_hits`/`_misses`, and
  `eds_variant_pipelines_created` show how often the paths run
  (40 counters total).
- At most 8 color attachments are emulated; more are truncated with an
  error log.
- A separate stencil attachment whose format differs from the depth
  attachment is dropped: classic render passes have one depth/stencil
  attachment. Same-format depth+stencil is folded into one attachment.
- Depth/stencil resolve is not representable in a classic render pass
  (it needs render pass 2); the MSAA depth attachment is stored instead
  and the resolve view is not written. Color resolve is supported.
- Attachment samples for views of untracked images (for example
  swapchain images) default to 1.
- EDS2 states (rasterizer discard, depth bias enable, logic op, patch
  control points, primitive restart) are not emulated and not
  advertised.
- Variant pipelines are destroyed with the application pipeline;
  destroying a pipeline still bound in a pending command buffer is as
  invalid as in native Vulkan.
- **Device gate not yet run:** host tests prove the descriptor/cache/key
  core and the translation logic against a fake driver; the
  dynamic-rendering subset in the device test tier
  (`bifrost_bench --dynamic-rendering-test`) has not been run on real
  Mali hardware yet, and tile-flush/bandwidth behavior versus native
  dynamic rendering is unmeasured. Treat 1.3.0 dynamic rendering/EDS
  support as host-proven, device-unproven until that gate passes on a
  physical device.

## Profiles

No profile schema change. Profiles may now declare
`{"id": "dynamic_rendering", "max_class": "variant"}` and
`{"id": "extended_dynamic_state", "max_class": "variant"}` in
`requires[]`; bundled profiles do not require them yet.
