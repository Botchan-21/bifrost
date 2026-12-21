# Bifröst (`v1.5.1`)

**Zero-root, 16 KB page-aligned Android `arm64-v8a` Vulkan-on-Vulkan Compatibility & Valhall Performance Bridge for ARM Mali GPUs** — built for console and PC game ports on Android ([`portify`](https://github.com/Botchan-21/portify), [`portify-pack`](https://github.com/Botchan-21/portify-pack), and [`android-native-doctor`](https://github.com/Botchan-21/android-native-doctor)).

> **Baru pakai Bifröst?** Baca panduan lengkap langkah demi langkah di **[Tutorial Cara Pakai (`docs/TUTORIAL.md`)](./docs/TUTORIAL.md)**.

> *In Norse mythology, **Bifröst** is the burning rainbow bridge leading into **Valhall**. In graphics engineering, **Bifrost** and **Valhall** are ARM Mali's GPU architectures. `Bifröst` bridges desktop/console Vulkan features onto stock ARM Mali drivers without root and without unstable `mali_kbase` community kernel driver replacements.*

---

## Why `Bifröst`? (Instead of Community `PanVK-on-kbase` Drivers)

On devices like the **MediaTek Helio G99 (`MT6789`, ARM Mali-G57 MC2 — Valhall Gen 1, 17 GB/s LPDDR4X)**, stock OEM Vulkan drivers are stuck on older feature sets (e.g. **Vulkan `1.1.177` / `r32p0`**, 69 extensions, zero hardware `BC1–BC7` support, no `fillModeNonSolid`, no `dualSrcBlend`, no `VK_KHR_synchronization2` or `VK_KHR_copy_commands2`).

Replacing the entire ICD with community `PanVK-on-kbase` builds often causes `MMU page fault` crashes and broken sync fences because ARM changes proprietary `/dev/mali0` `ioctl` layouts across OEM kernel revisions (`r32p0` vs `r38p1` vs `r44p0`).

**`Bifröst v1.5.1` takes the opposite approach:** it sits **in-process (zero-copy)** directly *above* the OEM's rock-solid `/vendor/lib64/hw/vulkan.mali.so` driver as both:
1. **`libvkshim.so`** — Android 17-compliant direct Vulkan shim exporting the **complete 251 Vulkan 1.0–1.3, WSI, and Android Hardware Buffer symbol surface** (`SDL_HINT_VULKAN_LIBRARY=libvkshim.so` or `dlopen("libvkshim.so")`) for SDL3, Unity, Godot, DXVK, and emulators.
2. **`libVkLayer_bifrost.so`** — Official Android NDK bundled Vulkan Layer (`VK_LAYER_BIFROST_mali_bridge`) drop-in for `app/src/main/jniLibs/arm64-v8a/`.
3. **`libbifrost_sdk.so`** — Public C SDK for porters: query the honest emulation class of every feature, set profile policy, and read the same report the CLI prints (`sdk/include/bifrost/bifrost_sdk.h`, AAR Prefab in `sdk/android/`).

> **1.1.0 breaking change:** stub features that 1.0.0 advertised and then
> dropped are no longer advertised by default. See
> [`docs/migration-1.1.0.md`](docs/migration-1.1.0.md) and
> [`CHANGELOG.md`](CHANGELOG.md). There is no player manager app yet, and no
> global install for third-party games: Android only loads layers from an
> app's own library directory, so Bifröst works inside ports/emulators that
> embed it.

---

## Core Hardware Modules (`v1.5.1` Governor & Benchmark)

| Module | Bottleneck Solved on Mali / Helio G99 | `v1.5.1` Engineering Implementation |
| :--- | :--- | :--- |
| **1. Timeline-Safe Valhall Warp-16 `BCn` GPU Engine** | Desktop `BC1–BC7` textures expanded to `RGBA8` bloat VRAM & 17 GB/s bandwidth by **4×–8×** (`non-bc-gpu-rgba8-oom`). | 7 Valhall Warp-16 compute pipelines + clean-room C11 CPU reference oracle: transcodes **`BC1–BC5` (`UNORM`/`SRGB`/`SNORM`) 1:1 on GPU into native `ETC2`/`EAC`** (`flip=0/1`, `diff=0/1`, 16-table EAC, **0% VRAM bloat**), decodes **all 14 `BC6H` HDR modes** to native **`E5B9G9R9_UFLOAT` (32 bpp) / `RGBA16F` (64 bpp)** and **all 8 `BC7` modes (including 64-partition 3-subset Modes 0 & 2)** via fence-tracked 16 MB sub-allocated arenas, per-cmdbuf descriptor pools, full compute state save/restore, and **ARMv8 NEON `XXH3` persistent disk cache**. |
| **2. Mali AFBC, Tile-SRAM & Swapchain RenderPass Turbocharger** | DXVK & PC engines pass `MUTABLE_FORMAT_BIT` + `STORAGE_BIT` on color targets (disabling **AFBC ~40–50% bandwidth compression**), spill transient depth to DRAM, and trigger `mali-xclipse-swapchain-blit-black`. | Preserves typeless `BCn` `UNORM`/`SRGB` views, auto-injects `VkImageFormatListCreateInfo` + `VkImageViewUsageCreateInfo`, remaps `TRANSIENT_ATTACHMENT` depth/MSAA `memoryTypeBits` to **`LAZILY_ALLOCATED` on-chip Tile SRAM**, enforces `SurfaceCapabilities`-clamped **3-image `FIFO`**, and rewrites direct swapchain `vkCmdBlitImage[2]` calls into **fullscreen triangle RenderPasses**. |
| **3. Honest Advertise + Vulkan 1.2/1.3 Translator** | Games crash at boot on Vulkan `1.1.177` calling `vkQueueSubmit2KHR`, `vkCmdPipelineBarrier2KHR` (>16 barriers / 64-bit `STAGE_2_COPY`/`ACCESS_2_SHADER_SAMPLED_READ`), `copy_commands2`, `BCn`, `fillModeNonSolid`, or `dualSrcBlend`. | Non-destructively filters `pNext` chains in both `VkLayer` and `vkshim` modes, translates the entire `VK_KHR_synchronization2` (`QueueSubmit2`, `PipelineBarrier2`, `WaitEvents2`, `WriteTimestamp2`) & `VK_KHR_copy_commands2` (`CopyBuffer2`, `CopyImage2`, `BlitImage2`, `ResolveImage2`) surface down to Vulkan 1.1 with zero barrier truncation, Stub features (wireframe/depthClamp/logicOp/robustness2/custom border/depth clip) are **not advertised** in the default honest mode; legacy advertise-and-strip is explicit opt-in via `BIFROST_SPOOF=compat`. |
| **4. SSA Taint-Analyzed Valhall SPIR-V Patcher** | Mali `r32p0`/`r38p1` compilers mis-optimize `OpSelect` chains, >32 FP32 registers halve Valhall warp occupancy (`64 → 32 warps`), while naive FP16 demotion corrupts UVs and shadows. | Call-graph-scoped binary SPIR-V analyzer (`src/spirv_patch.c`) attaches `NoContraction` barriers and applies `RelaxedPrecision` (`mediump` FP16) **exclusively to Fragment-only functions after backward/forward SSA taint analysis preserves 32-bit `highp` on UV sample chains, `FragCoord`, `FragDepth`/`Dref` shadows, and derivatives**, backed by atomic versioned NEON `XXH3` disk caching. |
| **5. Lock-Free Atomic JSON Telemetry** | Blind performance debugging on unrooted Android devices. | Atomically exports 43 runtime counters (`.tmp.<pid>` + `rename`, JSON-escaped) including `bcn_vram_saved_bytes`, `bcn_blocks_decoded_hdr`, `transient_lazy_depth_bound`, `swapchain_blits_rewritten_rp`, `spirv_tainted_highp_preserved`, and `queue_submit2_translated`. |
| **6. Dynamic Rendering + Extended Dynamic State Bridge** | Vulkan 1.3 ports call `vkCmdBeginRendering` and EDS1 `vkCmdSet*` state that stock Mali 1.1 drivers do not expose. | Synthesizes classic render passes/framebuffers from a bounded pin-aware cache (load/store/clear, resolve, viewMask, suspend/resume via forced store/load) and bakes captured EDS1 state into bounded per-pipeline variant pipelines. Registry class `variant` for both; **device gate passed on Mali-G57 MC2 (2026-12-21, 1.5.1)**, dynamic vs classic readback identical. |

---

## Capability Registry — honest class per feature

Every feature Bifröst advertises, emulates, stubs, or refuses has one entry
in `src/registry.c` with an emulation class: `native`, `exact`, `variant`,
`approx`, `stub`, or `impossible`. This table is generated from that registry
(`node bin/bifrost.mjs docs`); CI fails if it drifts. In the default honest
mode, `stub` features are not advertised at all — see the migration notes.

<!-- BEGIN GENERATED REGISTRY TABLE -->
| Feature | Class | Vulkan name | Risks | Telemetry counter |
|---|---|---|---|---|
| `texture_compression_bc` | approx | `textureCompressionBC` | lossy, extra_memory | `bcn_images_created` |
| `bc1_bc5_etc2` | approx | — | lossy | `bcn_blocks_transcoded_etc2` |
| `bc6h_hdr` | approx | — | lossy, extra_memory | `bcn_blocks_decoded_hdr` |
| `bc7_decode` | exact | — | extra_memory | `bcn_blocks_decoded_rgba8` |
| `synchronization2` | variant | `VK_KHR_synchronization2` | state_rewrite | `sync2_barriers_translated` |
| `copy_commands2` | variant | `VK_KHR_copy_commands2` | state_rewrite | `copy2_commands_translated` |
| `format_feature_flags2` | variant | `VK_KHR_format_feature_flags2` | state_rewrite | `format_feature_flags2_populated` |
| `dual_src_blend` | approx | `dualSrcBlend` | lossy, state_rewrite | `pipelines_dualsrc_sanitized` |
| `spirv_fp16` | approx | — | lossy | `spirv_fp16_decorations_added` |
| `afbc_guard` | variant | — | state_rewrite | `afbc_format_list_injected` |
| `lazy_transient_depth` | variant | — | state_rewrite | `transient_lazy_depth_bound` |
| `swapchain_blit_rp` | variant | — | state_rewrite, tile_flush | `swapchain_blits_rewritten_rp` |
| `fill_mode_non_solid` | stub | `fillModeNonSolid` | state_rewrite | `pipelines_wireframe_sanitized` |
| `depth_clamp` | stub | `depthClamp` | state_rewrite | `depthclamp_sanitized` |
| `logic_op` | stub | `logicOp` | state_rewrite | `pipelines_logicop_sanitized` |
| `robustness2` | stub | `VK_EXT_robustness2` | state_rewrite | `robustness2_stubbed` |
| `depth_clip_enable` | stub | `VK_EXT_depth_clip_enable` | state_rewrite | `depth_clip_stubbed` |
| `custom_border_color` | stub | `VK_EXT_custom_border_color` | state_rewrite | `custom_border_stubbed` |
| `timeline_semaphore` | variant | `VK_KHR_timeline_semaphore` | extra_thread, extra_memory | `timeline_submit_translations` |
| `dynamic_rendering` | variant | `VK_KHR_dynamic_rendering` | tile_flush, extra_memory | `dynamic_rendering_translations` |
| `extended_dynamic_state` | variant | `VK_EXT_extended_dynamic_state` | state_rewrite, extra_memory | `eds_variant_pipelines_created` |
| `governor` | variant | — | state_rewrite | `governor_recommendations_issued` |
| `transform_feedback` | impossible | `VK_EXT_transform_feedback` | — | — |
| `buffer_device_address` | impossible | `VK_KHR_buffer_device_address` | — | — |
<!-- END GENERATED REGISTRY TABLE -->


## Quickstart

Requires **Node.js 20+** and **Clang** (Android NDK r27+ or Termux Bionic Clang; CMake 3.18+ optional via `--cmake`; zero external Vulkan SDK headers required):

```bash
# 1. Compile 11 Valhall Warp-16 GLSL shaders to Vulkan 1.1 SPIR-V
npm run shaders

# 2. Build 16 KB page-aligned arm64-v8a libraries (libVkLayer_bifrost.so & libvkshim.so)
node ./bin/bifrost.mjs build

# 3. Compare stock Mali GPU capabilities vs Bifröst on live hardware
node ./bin/bifrost.mjs probe

# 4. Execute the 10-stage / 19-gate live GPU certification suite (hybrid + rgba8 + cpu modes)
node ./bin/bifrost.mjs selftest

# 5. Stage 16 KB binaries into your Android port's jniLibs directory
node ./bin/bifrost.mjs stage-apk /path/to/app/src/main/jniLibs --mode both --profile helio-g99-balanced

# 6. Run the automated Node & CMake test suite
npm test
```

---

## Integrating into an Android Game Port (`portify` / SDL3 / NDK)

1. Stage `libvkshim.so` (and optionally `libVkLayer_bifrost.so`) into `app/src/main/jniLibs/arm64-v8a/` with uncompressed 16 KB zip-aligned packaging (`useLegacyPackaging = false`).
2. Before initializing SDL3 Vulkan or calling `dlopen`:

```c
setenv("SDL_HINT_VULKAN_LIBRARY", "libvkshim.so", 1);
setenv("BIFROST_CACHE_DIR", app_files_dir_cache_path, 1); /* Persistent NEON XXH3 BCn & SPIR-V cache */
setenv("BIFROST_BCN_MODE", "hybrid", 1);                  /* BC1-5 -> ETC2/EAC 1:1, BC6H -> RGB9E5/RGBA16F, BC7 -> RGBA8 */
setenv("BIFROST_AFBC_GUARD", "1", 1);                     /* Restore Mali AFBC lossless compression */
setenv("BIFROST_LAZY_DEPTH", "1", 1);                     /* Remap transient depth/MSAA to LAZILY_ALLOCATED Tile SRAM */
setenv("BIFROST_FIFO_FIX", "1", 1);                       /* Clamped 3-image FIFO + RenderPass swapchain blitter */
setenv("BIFROST_SPIRV_FIX", "1", 1);                      /* Guard Mali OpSelect compiler folding bugs */
```

For heavy fragment-bound ports on Helio G99, switch to the `helio-g99-performance` profile (`BIFROST_SPIRV_FP16=1`) to enable SSA taint-safe Fragment `RelaxedPrecision` (`mediump` FP16) register compression (`<= 32` Valhall work registers → full 64-warp occupancy without UV or shadow corruption).

---

## Repository Structure

```text
bifrost/
├── bin/bifrost.mjs                 # Zero-dependency CLI: build | probe | report | registry | docs | selftest | stage-apk | profile
├── scripts/compile-shaders.mjs     # Deterministic GLSL -> embedded Vulkan 1.1 SPIR-V C header compiler
├── include/
│   ├── vulkan/                     # Self-contained exact-ABI Vulkan 1.3 + Loader-Layer negotiation headers
│   └── bifrost/                    # Core dispatch, dynamic rwlock handle map, & ARMv8 NEON XXH3 headers
├── shaders/                        # 11 Valhall Warp-16 (local_size 4x4 = 16) GLSL compute & RenderPass shaders
├── src/
│   ├── handle_map.c                # Dynamic power-of-two pthread_rwlock open-addressing handle maps
│   ├── layer_entry.c               # Dispatch tables, non-destructive pNext cloner & shadow state tracker
│   ├── vkshim_entry.c              # Complete 251 symbol AAPCS64 PIC trampoline export surface
│   ├── vk_layer.map / vkshim.map   # Linker version scripts preventing internal symbol leakage
│   ├── bcn_transcode.c             # Fence-safe sub-allocated GPU BC1-7 engine + NEON XXH3 disk cache
│   ├── bcn_cpu_ref.c               # Clean-room C11 reference BC1-7 / 14-mode BC6H / 3-subset BC7 oracle
│   ├── afbc_tbdr.c                 # AFBC FormatList/ViewUsage guard, Lazy Tile-SRAM & RenderPass Blitter
│   ├── spoof_extensions.c          # Full Sync2 (QueueSubmit2/Barrier2) & CopyCommands2 translator
│   ├── spirv_patch.c               # Call-graph & SSA taint-analyzed SPIR-V OpSelect + FP16 patcher
│   ├── telemetry.c                 # Atomic JSON telemetry & dynamic Android logcat bridge
│   └── tools/bifrost_bench.c       # Live GPU hardware probe & 10-stage pixel-verified certification suite
├── profiles/                       # Curated tuning profiles (helio-g99-balanced, helio-g99-performance, mali-strict-compat)
├── test/bifrost.test.mjs           # Node + CMake + ELF symbol hygiene test suite (`npm test`)
├── SKILL.md                        # AI Agent Skill specification
├── AGENTS.md / CLAUDE.md           # Multi-agent repository conventions
└── REFERENCES.md                   # Reference repositories & graphics engineering attribution
```

## License

MIT — see [`LICENSE`](LICENSE).
