# Third-party references and clean-room policy

Bifröst is MIT-licensed (see `LICENSE`). The policy for outside code is
clean-room by default: **read the principle, write our own implementation**.
Code is only imported when its license is unambiguous, compatible with MIT,
and recorded here with the source commit. Nothing in the tree today is copied
from the projects below; they were read for design and edge cases.

| Reference | License (as stated by the project) | How Bifröst uses it |
|---|---|---|
| Khronos Vulkan-ExtensionLayer | Apache-2.0 | Design reference for emulation layers that disable themselves when the driver supports a feature natively |
| Mesa (Vulkan runtime, PanVK) | MIT for most files; per-file check required | Design reference for timeline-semaphore emulation patterns and render-pass behavior; no code copied |
| Valve Fossilize | MIT | External tool reference for pipeline capture/replay; not bundled |
| LunarG GFXReconstruct | MIT (verify before any use) | External capture/replay tool reference; not bundled |
| Arm Accuracy Super Resolution | MIT | Candidate future upscaler; not integrated, not proven on Mali-G57 |
| Basis Universal | Apache-2.0 | Reference for BC7→ASTC transcoding quality expectations; not integrated |
| DXVK | zlib/libpng | Read only for per-version Vulkan feature requirements; no code copied |
| Vulkan CTS (dEQP) | Apache-2.0 | Run as a conformance tool against the layer; not copied |
| Winlator and derivatives | Varies per fork | Profile/UX pattern study only; integration happens through the public SDK |

Bundled headers under `include/vulkan/` are minimal, self-contained ABI
declarations written for this project so the build needs no external Vulkan
SDK. They declare Khronos API types and constants for interoperability.

Vendor libraries are never bundled. At runtime Bifröst loads the device's own
`/vendor/lib64/hw/vulkan.mali.so` (or the system Vulkan loader) in-process and
does not copy or redistribute it.
