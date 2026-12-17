# AGENTS.md — Bifröst (`bifrost`)

`Bifröst` is a zero-root Android `arm64-v8a` Vulkan-on-Vulkan compatibility and Valhall performance bridge (`libVkLayer_bifrost.so` & `libvkshim.so`) paired with a zero-dependency Node.js (`>=20`) CLI and AI Agent Skill.

## Engineering Rules for Agents
- Read [`SKILL.md`](SKILL.md) for CLI contracts and APK integration workflows.
- Read [`REFERENCES.md`](REFERENCES.md) for the exact graphics engineering rationale behind every module.
- **Strict Android NDK Binary Hygiene:** Native `.so` libraries MUST remain pure C11 (`libc.so`, `libm.so`, `libdl.so` only; `liblog.so` via `dlopen`), 16 KB ELF page-aligned (`p_align >= 0x4000` and congruent), with **zero** host/Termux `DT_RUNPATH`, **zero** `DT_TEXTREL`, and **zero** `statx` imports.
- **Valhall Hardware Discipline:** All GLSL compute shaders under `shaders/` must keep workgroup sizes as multiples of **16 threads** (`local_size_x = 4, local_size_y = 4` = 1 Valhall warp) and target `--target-env vulkan1.1` so stock Vulkan 1.1 Mali drivers (e.g., Helio G99 `r32p0` `1.1.177`) compile them natively.
- Always verify changes with:
  1. `npm run shaders`
  2. `npm run build`
  3. `npm run selftest`
  4. `npm test`
