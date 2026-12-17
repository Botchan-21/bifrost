# Reference Repositories & Architectural Attribution — Bifröst

`Bifröst` synthesizes battle-tested Vulkan-on-Vulkan interception, GPU block-texture transcoding, SPIR-V binary mutation, and ARM Mali Valhall hardware best practices from open-source graphics projects and our sister repositories ([`Botchan-21/portify`](https://github.com/Botchan-21/portify) & [`Botchan-21/android-native-doctor`](https://github.com/Botchan-21/android-native-doctor)).

> **Clean-Room & License Notice:** All C11 runtime code, self-contained ABI headers, and Valhall Warp-16 GLSL compute shaders in `Bifröst` are clean-room implementations authored under the MIT License, informed by public Khronos specifications (Vulkan 1.3, SPIR-V 1.3, Khronos Data Format Specification v1.3 for BCn/ETC2/EAC) and the architectural patterns attributed below.

---

## 1. Vulkan-on-Vulkan Interception & GPU BCn Transcoding

### [`leegao/bionic-vulkan-wrapper`](https://github.com/leegao/bionic-vulkan-wrapper) & [`leegao/bcn_layer`](https://github.com/leegao/bcn_layer)
- **What we learned:**
  - Decompressing desktop `BC1–BC7` textures to raw `RGBA8` inflates VRAM and memory bandwidth by **4× to 8×**, causing severe L2 texture-cache thrashing and OOM crashes on 4 GB–6 GB Mali devices.
  - Transcoding `BC1–BC5` directly into native mobile hardware compressed formats (`ETC2` / `EAC`) preserves 4 bpp / 8 bpp compressed memory footprints in VRAM, while aggressive Mali shader compiler optimizations (`OpSelect` / composite constants) require explicit SPIR-V optimization barriers.
- **How it is applied in `Bifröst`:**
  - `src/bcn_transcode.c` + `shaders/bc1_to_etc2.comp`, `bc3_to_etc2_eac.comp`, `bc45_to_eac.comp` perform **1:1 GPU compute transcoding** (`8 B -> 8 B` for BC1/BC4, `16 B -> 16 B` for BC2/BC3/BC5 — **0% VRAM bloat**) directly into staging SSBOs copied via `vkCmdCopyBufferToImage`.
  - `src/spirv_patch.c` injects `OpDecorate <id> NoContraction` on composite/float `OpSelect` instructions to prevent speculative folding bugs in ARM's `r32p0`/`r38p1` Valhall compiler.

### [`Themaister/Granite`](https://github.com/Themaister/Granite) (`assets/shaders/decode/`)
- **What we learned:**
  - Pure integer/bitfield GLSL compute decoders for BPTC (`bc6h`, `bc7`) and S3TC avoid divergent branching and can output into linear transfer buffers so `SRGB` image views and hardware framebuffer compression remain untouched.
- **How it is applied in `Bifröst`:**
  - `shaders/bc7_decode.comp` and `shaders/bc6h_decode.comp` decode all BC7 modes (`0..7`, 1–3 subsets, partition masks, channel rotation, P-bits) and BC6H HDR blocks using `local_size_x = 4, local_size_y = 4` (**16 threads = 1 exact Valhall hardware warp**), paired with an **XXH3 persistent disk cache** (`include/bifrost/xxh3.h`) and a **384 MB LRU scratch cap**.

---

## 2. In-Process Bionic Dispatch vs. Container IPC

### [`brunodev85/vortek`](https://github.com/brunodev85/vortek) & [`leegao/vortek-deep-dive`](https://github.com/leegao/vortek-deep-dive)
- **What we learned:**
  - Containerized PC emulators (`glibc` / Box64) require shared-memory command serialization to talk to Android's Bionic system driver, whereas **native Android `arm64-v8a` ports** live inside the same Bionic process space as `/vendor/lib64/hw/vulkan.mali.so`.
- **How it is applied in `Bifröst`:**
  - `src/layer_entry.c` implements a **zero-copy, in-process dispatch table** with zero IPC serialization overhead, while automatically sanitizing unsupported pipeline states (`VK_POLYGON_MODE_LINE` → `FILL`, Dual-Source Blend `SRC1` → `SRC_ALPHA` fallback, `logicOpEnable` stripping).

---

## 3. Official Khronos Layer Chaining & Extension Emulation

### [`KhronosGroup/Vulkan-ExtensionLayer`](https://github.com/KhronosGroup/Vulkan-ExtensionLayer)
- **What we learned:**
  - Standard `vkNegotiateLoaderLayerInterfaceVersion` chaining allows an unrooted Android APK (`jniLibs/arm64-v8a/libVkLayer_*.so`) to advertise modern Vulkan 1.2/1.3 extensions (`VK_KHR_synchronization2`, `VK_KHR_copy_commands2`) on top of older Vulkan 1.1 mobile ICDs, provided the layer strips emulated flags from `VkDeviceCreateInfo` before calling the physical ICD (`Advertise & Strip`).
- **How it is applied in `Bifröst`:**
  - `src/spoof_extensions.c` + `src/layer_entry.c` advertise `VK_KHR_synchronization2`, `VK_KHR_copy_commands2`, `VK_EXT_robustness2`, `VK_EXT_depth_clip_enable`, and `VK_EXT_custom_border_color`, translate `vkCmdPipelineBarrier2KHR` and `vkCmdCopyBufferToImage2KHR` down to Vulkan 1.1 on Mali-G57 (`api=1.1.177`), and strip emulated tokens during `vkCreateDevice`.

---

## 4. ARM Mali Valhall Hardware & Android 15–17 Loader Engineering

### ARM Mali Valhall GPU Best Practices & [`Botchan-21/portify`](https://github.com/Botchan-21/portify) (`mobile-gpu-quirks.json`)
- **What we learned:**
  - **AFBC Silent Disablement:** Setting `VK_IMAGE_USAGE_STORAGE_BIT` or `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT` without `VkImageFormatListCreateInfo` (`VK_KHR_image_format_list`) on color render targets forces the ARM Mali driver to disable **AFBC (Arm Frame Buffer Compression)**, losing ~40–50% memory bandwidth on 17 GB/s LPDDR4X SoCs like the Helio G99.
  - **Valhall 32-Register Occupancy Cliff:** Valhall executes 16-thread warps (`subgroupSize = 16`); crossing 32 work registers halves core occupancy from 64 warps (1,024 threads) to 32 warps (512 threads).
  - **Android 17 `libvkshim.so` & Swapchain 3-Image FIFO:** Documented in `portify` from `luisxl15/GOD-OF-WAR-HD-COLLECTION-ANDROID-PORT` (`android17-libvulkan-ignored`, `mali-xclipse-swapchain-blit-black`) and `RanggaCasper/ShaolinMonks-Android` (`non-bc-gpu-rgba8-oom`, 384 MB texture cap).
- **How it is applied in `Bifröst`:**
  - `src/afbc_tbdr.c` auto-injects `VkImageFormatListCreateInfo` (`UNORM` + `SRGB` pair), strips unused `STORAGE_BIT` on mutable color render targets, enforces 3-image `VK_PRESENT_MODE_FIFO_KHR`, and tracks transient attachments.
  - `src/vkshim_entry.c` builds `libvkshim.so` alongside `libVkLayer_bifrost.so`, audited to 16 KB page-size congruence via [`Botchan-21/android-native-doctor`](https://github.com/Botchan-21/android-native-doctor).
