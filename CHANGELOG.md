# Changelog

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
