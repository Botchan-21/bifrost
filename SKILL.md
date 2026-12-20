---
name: bifrost
description: Build, probe, verify, and stage Bifröst (v1.3.0) — a zero-root 16KB-aligned Android ARM64 Vulkan-on-Vulkan compatibility and Valhall performance bridge (`libVkLayer_bifrost.so` + `libvkshim.so` + `libbifrost_sdk.so`) for ARM Mali GPUs (Helio G99 / Mali-G57 MC2). Activate when porting PC or console games to Android Mali devices, resolving missing BC1-BC7 (including signed BC4/5 normal maps, 14-mode BC6H HDR, and 3-subset BC7) textures, translating Vulkan 1.2/1.3 extensions (`synchronization2` / `vkQueueSubmit2`, `copy_commands2`), emulating `VK_KHR_timeline_semaphore` (variant class: host state machine + binary shadow semaphores + waiter thread), `VK_KHR_dynamic_rendering` (synthesized render pass/framebuffer cache) and `VK_EXT_extended_dynamic_state` (EDS1 variant pipelines) when the driver lacks them, classifying every feature honestly in the capability registry (stub features are not advertised by default since 1.1.0; `BIFROST_SPOOF=compat` restores 1.0.0 advertise-and-strip), restoring Mali AFBC & LAZILY_ALLOCATED Tile-SRAM bandwidth, rewriting swapchain blits into RenderPasses, or patching Valhall SPIR-V shaders.
---

# `bifrost` (`v1.3.0`) — AI Agent Skill Playbook

`Bifröst` bridges desktop/console Vulkan workloads onto stock ARM Mali Android Vulkan drivers **without root and without unstable community `kbase` kernel driver replacements**.

## Core CLI Commands

Always pass `--json` when invoking `bifrost` from an automated agent workflow:

```bash
# 1. Compile 16 KB page-aligned arm64-v8a binaries (libVkLayer_bifrost.so + libvkshim.so)
node bin/bifrost.mjs build --json

# 2. Probe live Mali GPU capabilities (Stock vs Bifröst before/after comparison)
node bin/bifrost.mjs probe --json

# 3. Run 10-stage / 19-gate live hardware GPU certification suite (hybrid + rgba8 + cpu modes)
node bin/bifrost.mjs selftest --json

# 4. Stage 16 KB binaries into an Android APK jniLibs folder with tuning profile hints
node bin/bifrost.mjs stage-apk /path/to/app/src/main/jniLibs --mode both --profile helio-g99-balanced --json

# 5. Inspect tuning profiles (helio-g99-balanced | helio-g99-performance | mali-strict-compat | mali-compat-legacy)
node bin/bifrost.mjs profile list --json

# 6. Capability registry + porter/player report (same classes as the C SDK)
node bin/bifrost.mjs registry --json
node bin/bifrost.mjs report --profile helio-g99-balanced --json
```

## Two Non-Root Integration Modes for Android Game Ports

### Mode A — Direct `libvkshim.so` Loader (Recommended for `portify` SDL3 PAL, Unity, Godot, DXVK, Emulators, Android 9–17)
Android 17 ignores APK-bundled `libvulkan.so`. `libvkshim.so` exports the full 251 Vulkan 1.0–1.3 + WSI + Android Hardware Buffer symbol surface. Bundle `libvkshim.so` in `jniLibs/arm64-v8a/` (`useLegacyPackaging = false` / `STORED` 16 KB zip-aligned) and point your engine's Vulkan loader to `libvkshim.so` before creating `VkInstance`:

```c
setenv("SDL_HINT_VULKAN_LIBRARY", "libvkshim.so", 1);
setenv("BIFROST_CACHE_DIR", app_internal_files_dir_cache, 1); /* Avoids /sdcard FUSE stalls! */
setenv("BIFROST_BCN_MODE", "hybrid", 1);                      /* BC1-5 -> ETC2/EAC 1:1, BC6H -> RGB9E5/RGBA16F, BC7 -> RGBA8 */
setenv("BIFROST_AFBC_GUARD", "1", 1);                         /* Restores Mali lossless AFBC */
setenv("BIFROST_LAZY_DEPTH", "1", 1);                         /* Remaps transient depth/MSAA to LAZILY_ALLOCATED Tile SRAM */
setenv("BIFROST_FIFO_FIX", "1", 1);                           /* Clamped 3-image FIFO + RenderPass swapchain blitter */
```

### Mode B — Official Android Vulkan Layer (`libVkLayer_bifrost.so`)
Bundle `libVkLayer_bifrost.so` in `jniLibs/arm64-v8a/` and enable `"VK_LAYER_BIFROST_mali_bridge"` inside `VkInstanceCreateInfo::ppEnabledLayerNames` (or enable externally during ADB testing via `adb shell settings put global enable_gpu_debug_layers 1`).

## Pairing with `portify` and `android-native-doctor`

1. After `bifrost build` or `bifrost stage-apk`, run `android-native-doctor audit-elf` (or `audit-apk`) to deterministically verify 16 KB ELF alignment, strict version-script symbol exports, zero `DT_RUNPATH`, zero `DT_TEXTREL`, and Android NDK dependency closure.
2. During `portify verify --lane adb`, set `BIFROST_TELEMETRY_PATH=<filesDir>/bifrost-telemetry.json` to inspect all 35 atomic runtime counters (`bcn_vram_saved_bytes`, `bcn_blocks_decoded_hdr`, `transient_lazy_depth_bound`, `swapchain_blits_rewritten_rp`, `spirv_tainted_highp_preserved`).
