# Tutorial Lengkap Cara Pakai Bifröst (`v1.1.0`)

Panduan praktis langkah demi langkah untuk mengetes, mengintegrasikan, dan melakukan *tuning* **Bifröst (`v1.1.0` Gold Master)** di game portingan Android (`arm64-v8a`)—khususnya untuk HP berchipset **MediaTek Helio G99 (`Mali-G57 MC2`)** atau GPU ARM Mali lainnya.

---

## Daftar Isi
1. [Persiapan & Cek Hardware Awal](#1-persiapan--cek-hardware-awal)
2. [Cara Pakai di Project Portingan APK (SDL3 / Static-Recomp / NDK)](#2-cara-pakai-di-project-portingan-apk-sdl3--static-recomp--ndk)
3. [Cara Pakai di Engine Closed-Source (Unity / Godot / Emulator)](#3-cara-pakai-di-engine-closed-source-unity--godot--emulator)
4. [Cara Pakai Mode Vulkan Layer Resmi (`libVkLayer_bifrost.so`)](#4-cara-pakai-mode-vulkan-layer-resmi-libvklayer_bifrostso)
5. [Memilih Profil & Environment Variable Tuning](#5-memilih-profil--environment-variable-tuning)
6. [Cara Membaca Telemetry & Debug](#6-cara-membaca-telemetry--debug)
7. [Troubleshooting Cepat](#7-troubleshooting-cepat)

---

## 1. Persiapan & Cek Hardware Awal

Jalankan perintah ini langsung di Termux (atau Linux + ADB) untuk memastikan binary `arm64-v8a` terkompilasi bersih (16 KB aligned) dan berfungsi di GPU HP lo:

```bash
cd ~/bifrost

# 1. Compile libVkLayer_bifrost.so & libvkshim.so (16 KB aligned)
node ./bin/bifrost.mjs build

# 2. Bandingkan driver bawaan HP vs fitur yang dibuka Bifröst
node ./bin/bifrost.mjs probe

# 3. Jalankan 10-stage / 19-gate live GPU certification test (BC1-7, BC6H HDR, BC5 SNORM, TBDR, SPIR-V)
node ./bin/bifrost.mjs selftest
```

*(Opsional)* Pastikan lolos seluruh gate Android 15/16/17 memakai `android-native-doctor`:
```bash
node ~/android-native-doctor/bin/android-native-doctor.mjs audit-apk ~/bifrost/build/arm64-v8a --min-sdk 28
```

---

## 2. Cara Pakai di Project Portingan APK (SDL3 / Static-Recomp / NDK)

Ini skenario paling umum untuk portingan `portify` (`static-recomp`, `decomp-reimpl`, `embedded-emulator`).

### Langkah 1 — Stage Binary ke `jniLibs` Project APK
Gunakan perintah `stage-apk` agar `libvkshim.so` dan `libVkLayer_bifrost.so` otomatis disalin ke folder `arm64-v8a` project Android lo:

```bash
node ~/bifrost/bin/bifrost.mjs stage-apk /path/ke/project-android/app/src/main/jniLibs --mode both --profile helio-g99-balanced
```

### Langkah 2 — Pastikan Packaging 16 KB di `build.gradle` / `build.gradle.kts`
Agar `.so` tetap uncompressed (`STORED`) dan 16 KB zip-aligned di Android 15–17:

```kotlin
// app/build.gradle.kts
android {
    packaging {
        jniLibs {
            useLegacyPackaging = false
        }
    }
}
```

### Langkah 3 — Aktifkan Sebelum Inisialisasi Vulkan / SDL3
Di entry point native (`SDL_main` atau `JNI_OnLoad` / `android_main`), pasang environment variable sebelum memanggil `SDL_Init(SDL_INIT_VIDEO)` atau `vkCreateInstance`:

```c
#include <stdlib.h>

void init_bifrost_for_mali(const char* app_internal_files_dir) {
    // 1. Arahkan SDL3 ke libvkshim.so (aman di Android 17+, otomatis passthrough di Snapdragon)
    setenv("SDL_HINT_VULKAN_LIBRARY", "libvkshim.so", 1);

    // 2. Simpan cache tekstur BCn & SPIR-V di internal storage (hindari FUSE stall /sdcard!)
    char cache_dir[512];
    snprintf(cache_dir, sizeof(cache_dir), "%s/bifrost_cache", app_internal_files_dir);
    setenv("BIFROST_CACHE_DIR", cache_dir, 1);

    // 3. Profil Balanced untuk Helio G99 (BC1-5 -> ETC2/EAC 1:1, BC6H/BC7 -> RGBA8 + LRU 384MB)
    setenv("BIFROST_BCN_MODE", "hybrid", 1);
    setenv("BIFROST_AFBC_GUARD", "1", 1);
    setenv("BIFROST_LAZY_DEPTH", "1", 1);
    setenv("BIFROST_FIFO_FIX", "1", 1);
    setenv("BIFROST_SPOOF", "1", 1);
    setenv("BIFROST_SPIRV_FIX", "1", 1);
    setenv("BIFROST_LRU_MB", "384", 1);
}
```

> **Catatan:** Kalau game dijalankan di **Snapdragon (Adreno)**, `libvkshim.so` mengecek `vendorID == 0x13B5` (ARM). Di luar ARM Mali, Bifröst otomatis menjadi **zero-overhead passthrough**, jadi aman dibiarkan selalu aktif di build universal APK.

---

## 3. Cara Pakai di Engine Closed-Source (Unity / Godot / Emulator)

Jika engine lo tidak memakai `SDL_HINT_VULKAN_LIBRARY` (misal prebuilt `libunity.so` atau `libgodot_android.so` yang memanggil `dlopen("libvulkan.so")` atau `dlopen("libvkshim.so")` dari Java/JNI):

1. **Stage `libvkshim.so`:**
   ```bash
   node ~/bifrost/bin/bifrost.mjs stage-apk /path/ke/app/src/main/jniLibs --mode shim
   ```
2. **Preload di `Application.onCreate()` / `MainActivity.onCreate()` (Kotlin/Java):**
   ```kotlin
   init {
       // Set env sebelum engine native di-load
       android.system.Os.setenv("BIFROST_CACHE_DIR", filesDir.absolutePath + "/bifrost_cache", true)
       android.system.Os.setenv("BIFROST_BCN_MODE", "hybrid", true)
       android.system.Os.setenv("BIFROST_AFBC_GUARD", "1", true)
       System.loadLibrary("vkshim") // Preload libvkshim.so
   }
   ```
3. Pada engine/loader yang mendukung custom driver path, arahkan ke `libvkshim.so` (jangan beri nama `libvulkan.so` di dalam `jniLibs`, karena Android 17 mengabaikan `libvulkan.so` bawaan APK).

---

## 4. Cara Pakai Mode Vulkan Layer Resmi (`libVkLayer_bifrost.so`)

Kalau lo **tidak ingin mengubah loader `dlopen`** sama sekali dan ingin memakai mekanisme resmi Android Vulkan Loader:

1. Pastikan `libVkLayer_bifrost.so` ada di `app/src/main/jniLibs/arm64-v8a/`.
2. Tambahkan `"VK_LAYER_BIFROST_mali_bridge"` saat membuat `VkInstance`:
   ```cpp
   const char* layers[] = { "VK_LAYER_BIFROST_mali_bridge" };
   VkInstanceCreateInfo ci = {};
   ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
   ci.enabledLayerCount = 1;
   ci.ppEnabledLayerNames = layers;
   ```
3. **Alternatif Tanpa Edit Kode APK (via ADB Debug Layer):**
   Jika APK punya flag `android:debuggable="true"` atau untuk testing cepat lewat ADB:
   ```bash
   adb shell settings put global enable_gpu_debug_layers 1
   adb shell settings put global gpu_debug_app com.nama.package.game
   adb shell settings put global gpu_debug_layers VK_LAYER_BIFROST_mali_bridge
   ```
   *(Matikan kembali setelah selesai dengan `adb shell settings delete global enable_gpu_debug_layers`.)*

---

## 5. Memilih Profil & Environment Variable Tuning

Lihat daftar profil bawaan:
```bash
node ~/bifrost/bin/bifrost.mjs profile list
node ~/bifrost/bin/bifrost.mjs profile env helio-g99-performance
```

| Profil | Kapan Dipakai? | Efek Utama |
| :--- | :--- | :--- |
| **`helio-g99-balanced`** *(Default)* | Portingan game PC/konsol umum di Helio G99 (4–8 GB RAM). | `BC1–5 → ETC2/EAC` 1:1, `BC6H/BC7 → RGBA8` + XXH3 cache, AFBC restorer, `LRU 384 MB`, `OpSelect` barrier fix. |
| **`helio-g99-performance`** | Game 3D berat yang *fragment-shader bound* (FPS mentok 20–25 di G99). | Mengaktifkan `BIFROST_SPIRV_FP16=1` (`RelaxedPrecision` `mediump` di fragment shader) agar register turun `≤ 32` → okupansi Valhall naik dari 32 ke **64 warp**. |
| **`mali-strict-compat`** | Debugging visual (curiga ada artefak kompresi ETC2). | Memaksa `BIFROST_BCN_MODE=rgba8` + `BIFROST_STDERR=1` untuk membandingkan hasil *pixel-exact* tanpa kompresi ulang ETC2. |

### Daftar Lengkap Environment Variable
- `BIFROST_BCN_MODE`: `hybrid` *(default)* | `rgba8` | `cpu` | `off`
- `BIFROST_BC6H_RGB9E5`: `1` *(default)* / `0` — gunakan format HDR native 32-bpp `E5B9G9R9_UFLOAT` untuk `BC6H_UFLOAT` (hemat 50% VRAM dibanding `RGBA16F` tanpa kliping HDR)
- `BIFROST_CACHE_DIR`: Path absolut folder cache persisten di `filesDir` (untuk ARMv8 NEON `XXH3` BCn & SPIR-V cache)
- `BIFROST_LRU_MB`: Batas memori arena staging BCn dalam MB (default `384`)
- `BIFROST_DISK_CACHE_MB`: Kuota maksimum ukuran cache disk dalam MB sebelum otomatis di-prune LRU (default `512`)
- `BIFROST_AFBC_GUARD`: `1` *(default)* / `0` — injeksi `VkImageFormatListCreateInfo` & `VkImageViewUsageCreateInfo` pada render target mutable
- `BIFROST_AFBC_STRIP_STORAGE`: `1` *(default)* / `0` — set `0` jika game memakai UAV `storageImage` langsung pada color render target
- `BIFROST_LAZY_DEPTH`: `1` *(default)* / `0` — remap `memoryTypeBits` transient depth/MSAA ke `LAZILY_ALLOCATED` on-chip Tile SRAM
- `BIFROST_FIFO_FIX`: `1` *(default)* / `0` — paksa clamped 3-image `FIFO` swapchain
- `BIFROST_SWAPCHAIN_BLIT_RP`: `auto` *(default)* | `on` | `off` — tulis ulang `vkCmdBlitImage` ke swapchain menjadi fullscreen triangle `VkRenderPass`
- `BIFROST_SPOOF`: `1` *(default)* / `0` — *Advertise & Strip* fitur/ekstensi (`Sync2`/`QueueSubmit2`/`Copy2`) & pipeline sanitizer
- `BIFROST_SPIRV_FIX`: `1` *(default)* / `0` — injeksi `NoContraction` pada `OpSelect` dan operan aritmetika float
- `BIFROST_SPIRV_FP16`: `0` *(default)* / `1` — dekorasi `RelaxedPrecision` FP16 berbasis SSA taint analysis (UV, shadow Dref, & derivative tetap `highp` 32-bit!)
- `BIFROST_TELEMETRY_PATH`: Path file JSON output atomik untuk audit runtime (27 counter)
- `BIFROST_STDERR`: `1` / `0` — cetak log ke `stderr` (selain Android `logcat` tag `BifrostVK`)

---

## 6. Cara Membaca Telemetry & Debug

Tambahkan `BIFROST_TELEMETRY_PATH` ke `filesDir` aplikasi sebelum menjalankan game, lalu tarik hasilnya lewat `adb`:

```bash
adb exec-out run-as com.nama.package.game cat files/bifrost-telemetry.json
```

Atau pantau log real-time lewat `logcat`:
```bash
adb logcat -s BifrostVK
```

Yang perlu dicek di JSON telemetry:
- **`bcn_vram_saved_bytes`:** Berapa byte VRAM & bandwidth yang dihemat berkat transcoding `BC1–BC5 → ETC2/EAC` dibanding `RGBA8`.
- **`bcn_disk_cache_hits` vs `bcn_disk_cache_misses`:** Di *boot* kedua, `hits` harus mendominasi sehingga loading tekstur jauh lebih cepat.
- **`afbc_format_list_injected` & `afbc_storage_bit_stripped`:** Jika > 0, artinya game tadinya mematikan AFBC Mali dan berhasil diselamatkan oleh Bifröst.
- **`pipelines_wireframe_sanitized` / `pipelines_dualsrc_sanitized`:** Menunjukkan berapa banyak pipeline yang tadinya bakal bikin game crash di Mali-G57.

---

## 7. Troubleshooting Cepat

| Gejala | Kemungkinan Penyebab | Solusi |
| :--- | :--- | :--- |
| Warna tekstur BC7 agak aneh / pecah | Shader fragment kena `BIFROST_SPIRV_FP16=1` pada efek HDR sensitif | Set `BIFROST_SPIRV_FP16=0` (kembali ke profil `helio-g99-balanced`). |
| Curiga artefak warna dari konversi BC1/BC3 → ETC2 | Palet gradient ekstrem pada UI/sprite 2D | Tes dengan `BIFROST_BCN_MODE=rgba8` (`mali-strict-compat`) untuk memastikan sumber masalah. |
| Loading pertama masih agak lama | `BIFROST_CACHE_DIR` belum di-set atau diarahkan ke `/sdcard` (FUSE lambat) | Arahkan `BIFROST_CACHE_DIR` ke `context.filesDir.absolutePath + "/bifrost_cache"`. |
| `dlopen` gagal di Android 15+ | `libvkshim.so` terkompresi di APK atau `useLegacyPackaging = true` | Set `useLegacyPackaging = false` dan audit APK pakai `android-native-doctor audit-apk`. |
