# Migrating from Bifröst 1.0.0 to 1.1.0

## What breaks

In 1.0.0 these were advertised `VK_TRUE` and then sanitized/stripped:
`fillModeNonSolid` (forced FILL), `depthClamp` (forced off), `logicOp`
(forced off), `VK_EXT_robustness2`, `VK_EXT_depth_clip_enable`,
`VK_EXT_custom_border_color` (stripped at `vkCreateDevice`).

In 1.1.0's default honest mode they are **not advertised**. A game that
hard-requires one will now refuse to create a device instead of running with
silently dropped behavior. That is the point: the failure is visible and
attributable, and the registry tells you the class before you ship.

## Options, in order of preference

1. **Read the registry and adapt.** Query the SDK or `bifrost registry`;
   disable the effect that needs a stub/impossible feature.
2. **Allow approximations explicitly** where they are acceptable:
   `BIFROST_ALLOW_APPROX=bcn,dualsrc,fp16`.
3. **Legacy behavior, explicitly:** `BIFROST_SPOOF=compat` (or `1`, or the
   `mali-compat-legacy` profile) restores 1.0.0 advertise-and-strip exactly.
   Stub counters in telemetry show how often the dropped behavior is hit.

Explicitly requesting timeline semaphore, dynamic rendering, or extended
dynamic state on a driver without them now returns
`VK_ERROR_FEATURE_NOT_PRESENT` in honest mode. Those arrive in 1.2.0/1.3.0
with device proof, not by advertising them early.
