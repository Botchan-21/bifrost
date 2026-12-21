# AGENTS.md — Bifröst (`bifrost` v1.5.1)

`Bifröst` is a zero-root Android `arm64-v8a` Vulkan-on-Vulkan compatibility and Valhall performance bridge (`libVkLayer_bifrost.so`, `libvkshim.so` & public SDK `libbifrost_sdk.so`) paired with a zero-dependency Node.js (`>=20`) CLI and AI Agent Skill.

## Engineering Rules for Agents
- Read [`SKILL.md`](SKILL.md) for CLI contracts and APK integration workflows.
- Read [`REFERENCES.md`](REFERENCES.md) for the exact graphics engineering rationale behind every module.
- **Strict Android NDK Binary & Export Hygiene:** Native `.so` libraries MUST remain pure C11 (`libc.so`, `libm.so`, `libdl.so` only; `liblog.so` via `dlopen`), 16 KB ELF page-aligned (`p_align >= 0x4000` and congruent), linked with their version scripts (`src/vk_layer.map` and `src/vkshim.map` so zero non-Vulkan symbols leak), with **zero** host/Termux `DT_RUNPATH`, **zero** `DT_TEXTREL`, and **zero** `statx` imports.
- **Timeline & Handle Safety:** Never introduce fixed-size handle arrays or mutate in-flight descriptors/buffers before their submission fence retires. Always preserve and restore application compute/graphics pipeline, descriptor, and push-constant state after internal dispatches or RenderPass blits.
- **Valhall Hardware Discipline:** All GLSL compute shaders under `shaders/` must keep workgroup sizes as multiples of **16 threads** (`local_size_x = 4, local_size_y = 4` = 1 Valhall warp), stay `<= 32` Valhall work registers, and target `--target-env vulkan1.1` so stock Vulkan 1.1 Mali drivers (e.g., Helio G99 `r32p0` `1.1.177`) compile them natively.
- **Honesty contract:** every advertised/emulated/stubbed feature has one entry in `src/registry.c` with class, telemetry counter, and test_id. Stub features are never advertised in honest mode. Run `node bin/bifrost.mjs docs` after registry changes.
- Always verify changes with:
  1. `npm run shaders` (header must stay deterministic)
  2. `npm run build`
  3. `npm test` (host tier, no GPU)
  4. `npm run test:device` (Mali hardware gate; never claim it from host results)
