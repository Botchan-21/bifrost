---
name: bifrost
description: Build, probe, verify, and stage Bifröst — a zero-root 16KB-aligned Android ARM64 Vulkan-on-Vulkan compatibility and performance bridge (`libVkLayer_bifrost.so` + `libvkshim.so`) for ARM Mali / Valhall GPUs (Helio G99 / Mali-G57 MC2). Activate when porting PC or console games to Android Mali devices, resolving missing BC1-BC7 textures, fixing missing Vulkan 1.2/1.3 extensions (`synchronization2`, `copy_commands2`, `fillModeNonSolid`, `dualSrcBlend`), restoring Mali AFBC bandwidth compression, or patching Valhall SPIR-V shaders.
---

# `bifrost` — AI Agent Skill Playbook

`Bifröst` bridges desktop/console Vulkan workloads onto stock ARM Mali Android Vulkan drivers **without root and without unstable community `kbase` kernel driver replacements**.

## Core CLI Commands

Always pass `--json` when invoking `bifrost` from an automated agent workflow:

```bash
# 1. Compile 16 KB page-aligned arm64-v8a binaries (libVkLayer_bifrost.so + libvkshim.so)
node bin/bifrost.mjs build --json

# 2. Probe live Mali GPU capabilities (Stock vs Bifröst before/after comparison)
node bin/bifrost.mjs probe --json

# 3. Run 6-stage live hardware GPU selftest (BC1->ETC2, BC3->ETC2_EAC, BC7+XXH3 cache, AFBC, SPIR-V)
node bin/bifrost.mjs selftest --json

# 4. Stage 16 KB binaries into an Android APK jniLibs folder with tuning profile hints
node bin/bifrost.mjs stage-apk /path/to/app/src/main/jniLibs --mode both --profile helio-g99-balanced --json

# 5. Inspect tuning profiles (helio-g99-balanced | helio-g99-performance | mali-strict-compat)
node bin/bifrost.mjs profile list --json
```

## Two Non-Root Integration Modes for Android Game Ports

### Mode A — Direct `libvkshim.so` Loader (Recommended for `portify` SDL3 PAL, Unity, Godot, Emulators, Android 9–17)
Android 17 ignores APK-bundled `libvulkan.so`. Bundle `libvkshim.so` in `jniLibs/arm64-v8a/` (`useLegacyPackaging = false` / `STORED` 16 KB zip-aligned) and point your engine's Vulkan loader to `libvkshim.so` before creating `VkInstance`:

```c
setenv("SDL_HINT_VULKAN_LIBRARY", "libvkshim.so", 1);
setenv("BIFROST_CACHE_DIR", app_internal_files_dir_cache, 1); /* Avoids /sdcard FUSE stalls! */
setenv("BIFROST_BCN_MODE", "hybrid", 1);                      /* BC1-5 -> ETC2/EAC 1:1, BC6/7 -> RGBA8 */
setenv("BIFROST_AFBC_GUARD", "1", 1);                         /* Restores Mali lossless AFBC */
```

### Mode B — Official Android Vulkan Layer (`libVkLayer_bifrost.so`)
Bundle `libVkLayer_bifrost.so` in `jniLibs/arm64-v8a/` and enable `"VK_LAYER_BIFROST_mali_bridge"` inside `VkInstanceCreateInfo::ppEnabledLayerNames` (or enable externally during ADB testing via `adb shell settings put global enable_gpu_debug_layers 1`).

## Pairing with `portify` and `android-native-doctor`

1. After `bifrost build` or `bifrost stage-apk`, run `android-native-doctor audit-elf` (or `audit-apk`) to deterministically verify 16 KB ELF alignment, zero `DT_RUNPATH`, zero `DT_TEXTREL`, and Android NDK dependency closure.
2. During `portify verify --lane adb`, set `BIFROST_TELEMETRY_PATH=<filesDir>/bifrost-telemetry.json` to inspect exact runtime counters (`bcn_vram_saved_bytes`, `afbc_format_list_injected`, `bcn_disk_cache_hits`, `spirv_barriers_injected`).
