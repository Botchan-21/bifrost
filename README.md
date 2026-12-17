# Bifröst (`v0.1.0`)

**Zero-root, 16 KB page-aligned Android `arm64-v8a` Vulkan-on-Vulkan Compatibility & Valhall Performance Bridge for ARM Mali GPUs** — built for console and PC game ports on Android ([`portify`](https://github.com/Botchan-21/portify), [`portify-pack`](https://github.com/Botchan-21/portify-pack), and [`android-native-doctor`](https://github.com/Botchan-21/android-native-doctor)).

> **Baru pakai Bifröst?** Baca panduan lengkap langkah demi langkah di **[Tutorial Cara Pakai (`docs/TUTORIAL.md`)](./docs/TUTORIAL.md)**.

> *In Norse mythology, **Bifröst** is the burning rainbow bridge leading into **Valhall**. In graphics engineering, **Bifrost** and **Valhall** are ARM Mali's GPU architectures. `Bifröst` bridges desktop/console Vulkan features onto stock ARM Mali drivers without root and without unstable `mali_kbase` community kernel driver replacements.*

---

## Why `Bifröst`? (Instead of Community `PanVK-on-kbase` Drivers)

On devices like the **MediaTek Helio G99 (`MT6789`, ARM Mali-G57 MC2 — Valhall Gen 1, 17 GB/s LPDDR4X)**, stock OEM Vulkan drivers are stuck on older feature sets (e.g. **Vulkan `1.1.177` / `r32p0`**, 69 extensions, zero hardware `BC1–BC7` support, no `fillModeNonSolid`, no `dualSrcBlend`, no `VK_KHR_synchronization2` or `VK_KHR_copy_commands2`).

Replacing the entire ICD with community `PanVK-on-kbase` builds often causes `MMU page fault` crashes and broken sync fences because ARM changes proprietary `/dev/mali0` `ioctl` layouts across OEM kernel revisions (`r32p0` vs `r38p1` vs `r44p0`).

**`Bifröst` takes the opposite approach:** it sits **in-process (zero-copy)** directly *above* the OEM's rock-solid `/vendor/lib64/hw/vulkan.mali.so` driver as both:
1. **`libvkshim.so`** — Android 17-compliant direct Vulkan shim (`SDL_HINT_VULKAN_LIBRARY=libvkshim.so` or `dlopen("libvkshim.so")`) for SDL3, Unity, Godot, and emulators.
2. **`libVkLayer_bifrost.so`** — Official Android NDK bundled Vulkan Layer (`VK_LAYER_BIFROST_mali_bridge`) drop-in for `app/src/main/jniLibs/arm64-v8a/`.

---

## Five Core Hardware Modules

| Module | Bottleneck Solved on Mali / Helio G99 | Engineering Implementation |
| :--- | :--- | :--- |
| **1. Hybrid Valhall Warp-16 `BCn` GPU Transcoder** | Desktop `BC1–BC7` textures expanded to `RGBA8` bloat VRAM & 17 GB/s bandwidth by **4×–8×** (`non-bc-gpu-rgba8-oom`). | Transcodes **`BC1–BC5` 1:1 on GPU into native hardware `ETC2` / `EAC`** (`8 B → 8 B` 4 bpp, `16 B → 16 B` 8 bpp = **0% VRAM bloat**), and decodes **`BC6H` / `BC7` (Modes 0–7)** via 16-thread Valhall compute shaders + **XXH3 persistent disk cache** + **384 MB LRU cap**. |
| **2. Mali AFBC & TBDR Turbocharger** | DXVK & PC engines pass `MUTABLE_FORMAT_BIT` + `STORAGE_BIT` on color targets, silently disabling **AFBC lossless compression (~40–50% bandwidth loss)**. | Auto-injects `VkImageFormatListCreateInfo` (`UNORM` + `SRGB` pair), strips unused `STORAGE_BIT` on mutable color attachments, tracks transient depth attachments, and enforces **3-image `FIFO` swapchain** (`mali-xclipse-swapchain-blit-black`). |
| **3. Advertise & Strip + Vulkan 1.2/1.3 Translator** | Games crash at boot on Vulkan `1.1.177` requesting `synchronization2`, `copy_commands2`, `BCn`, `fillModeNonSolid`, or `dualSrcBlend`. | Advertises missing features/extensions to the game, translates `vkCmdPipelineBarrier2KHR` & `vkCmdCopyBufferToImage2KHR` down to Vulkan 1.1, sanitizes wireframe/dual-source pipelines, and strips emulated flags before native `vkCreateDevice`. |
| **4. Valhall SPIR-V Binary Patcher** | Mali `r32p0`/`r38p1` compilers mis-optimize composite `OpSelect` chains, and >32 FP32 registers cut Valhall warp occupancy in half (`64 → 32 warps`). | Single-pass binary SPIR-V analyzer (`src/spirv_patch.c`) attaches `NoContraction` on float/vector `OpSelect` results and optionally decorates Fragment ALU ops with `RelaxedPrecision` (`mediump` FP16) + persistent SPIR-V disk cache. |
| **5. Lock-Free JSON Telemetry** | Blind performance debugging on unrooted Android devices. | Exports atomic runtime metrics (`bcn_vram_saved_bytes`, `afbc_format_list_injected`, `bcn_disk_cache_hits`, `spirv_barriers_injected`) for `portify verify --lane adb`. |

---

## Live Hardware Verification (MediaTek Helio G99 / ARM Mali-G57 MC2)

Verified directly on physical `MT6789` (`Mali-G57 MC2`, stock `Vulkan 1.1.177`, `r32p0` `0x08001000`):

```text
=== Bifröst Live Hardware Probe ===
GPU           : Mali-G57 MC2 (vendor=0x13b5, device=0x90930010)
Stock API     : Vulkan 1.1.177 (driver=0x08001000)
Valhall Warp  : 16 threads/subgroup
Extensions    : 69 stock -> 74 via Bifröst
BCn Textures  : false (0x0) -> true (0xd401)
Wireframe     : false -> true
DualSrcBlend  : false -> true
LogicOp       : false -> true

[PASS] 1/6 Advertise & Strip vkCreateDevice succeeded on Mali-G57 MC2 (BCn+Wireframe+DualSrc+Sync2+Copy2)
[PASS] 2/6 Valhall SPIR-V Patcher accepted by vendor compiler on Mali-G57 MC2
[PASS] 3/6 Live GPU BC1 -> ETC2 (1:1 4bpp) transcoded & hardware-sampled: Red=(253,0,0,255) Green=(0,253,0,255)
[PASS] 4/6 Live GPU BC3 -> ETC2_EAC (1:1 8bpp) transcoded & hardware-sampled: BlueAlpha=(0,0,253,128)
[PASS] 5/6 Live GPU BC7 Mode-6 decoded & cached: Orange=(240,128,32,200) | GPU=6.05 ms, XXH3-Hit=2.81 ms
[PASS] 6/6 Mali AFBC Restorer injected VkImageFormatListCreateInfo & stripped STORAGE_BIT on 720p RT
```

Both `libVkLayer_bifrost.so` (`~165 KB`) and `libvkshim.so` (`~166 KB`) pass **8/8 `android-native-doctor audit-apk` gates** (`16 KB aligned & congruent`, `DT_NEEDED: libdl.so, libm.so, libc.so` only, zero `DT_RUNPATH`, zero `DT_TEXTREL`, zero `statx`).

---

## Quickstart

Requires **Node.js 20+** and **Clang** (Android NDK r27+ or Termux Bionic Clang; zero external Vulkan SDK headers required):

```bash
# 1. Build 16 KB page-aligned arm64-v8a libraries (libVkLayer_bifrost.so & libvkshim.so)
node ./bin/bifrost.mjs build

# 2. Compare stock Mali GPU capabilities vs Bifröst on live hardware
node ./bin/bifrost.mjs probe

# 3. Execute the 6-stage live GPU hardware & telemetry selftest
node ./bin/bifrost.mjs selftest

# 4. Stage 16 KB binaries into your Android port's jniLibs directory
node ./bin/bifrost.mjs stage-apk /path/to/app/src/main/jniLibs --mode both --profile helio-g99-balanced

# 5. Run the automated Node test suite
npm test
```

---

## Integrating into an Android Game Port (`portify` / SDL3 / NDK)

1. Stage `libvkshim.so` (and optionally `libVkLayer_bifrost.so`) into `app/src/main/jniLibs/arm64-v8a/` with uncompressed 16 KB zip-aligned packaging (`useLegacyPackaging = false`).
2. Before initializing SDL3 Vulkan or calling `dlopen`:

```c
setenv("SDL_HINT_VULKAN_LIBRARY", "libvkshim.so", 1);
setenv("BIFROST_CACHE_DIR", app_files_dir_cache_path, 1); /* Persistent XXH3 BCn & SPIR-V cache */
setenv("BIFROST_BCN_MODE", "hybrid", 1);                  /* BC1-5 -> ETC2/EAC 1:1, BC6H/BC7 -> RGBA8 */
setenv("BIFROST_AFBC_GUARD", "1", 1);                     /* Restore Mali AFBC lossless compression */
setenv("BIFROST_SPIRV_FIX", "1", 1);                      /* Guard Mali OpSelect compiler folding bugs */
```

For heavy fragment-bound ports on Helio G99, switch to the `helio-g99-performance` profile (`BIFROST_SPIRV_FP16=1`) to enable automatic Fragment `RelaxedPrecision` (`mediump` FP16) register compression (`<= 32` Valhall work registers → full 64-warp occupancy).

---

## Repository Structure

```text
bifrost/
├── bin/bifrost.mjs                 # Zero-dependency CLI: build | probe | selftest | stage-apk | profile
├── scripts/compile-shaders.mjs     # Deterministic GLSL -> embedded SPIR-V C header compiler
├── include/
│   ├── vulkan/                     # Self-contained Vulkan 1.3 + Loader-Layer negotiation ABI headers
│   └── bifrost/                    # Core dispatch, telemetry, and XXH64/XXH3 content hash headers
├── shaders/                        # Valhall Warp-16 (local_size 4x4 = 16) GLSL compute & blit shaders
├── src/
│   ├── layer_entry.c               # In-process dispatch table & VK_LAYER_BIFROST_mali_bridge entrypoints
│   ├── vkshim_entry.c              # Direct Android 17-safe libvkshim.so loader exports
│   ├── bcn_transcode.c             # GPU BC1-5->ETC2/EAC & BC6H/BC7 compute engine + XXH3 cache + 384MB LRU
│   ├── afbc_tbdr.c                 # Mali AFBC FormatList restorer, STORAGE_BIT guard & 3-image FIFO fix
│   ├── spoof_extensions.c          # Advertise & Strip, pipeline sanitizer, Sync2 & CopyCommands2 translator
│   ├── spirv_patch.c               # Binary SPIR-V OpSelect NoContraction & Valhall FP16 occupancy patcher
│   ├── telemetry.c                 # Atomic JSON telemetry & dynamic Android logcat bridge
│   └── tools/bifrost_bench.c       # Live GPU hardware probe & 6-stage pixel-verified selftest harness
├── profiles/                       # Curated tuning profiles (helio-g99-balanced, helio-g99-performance, ...)
├── test/bifrost.test.mjs           # Node test runner suite (`npm test`)
├── SKILL.md                        # AI Agent Skill specification
├── AGENTS.md / CLAUDE.md           # Multi-agent repository conventions
└── REFERENCES.md                   # Reference repositories & graphics engineering attribution
```

## License

MIT — see [`LICENSE`](LICENSE).
