/* Capability registry — the single source of truth for what Bifröst claims.
 *
 * Every feature Bifröst advertises, emulates, stubs, or refuses has exactly
 * one entry here with an honest emulation class. Advertising code, the CLI
 * report/docs generators, and the public SDK all read this table; there is no
 * second hand-maintained feature list. Host tests enforce that every
 * non-NATIVE, non-IMPOSSIBLE entry names a telemetry counter that exists and
 * a test_id that exists in the test suite.
 *
 * Entry format is one line per feature and is parsed by bin/bifrost.mjs:
 * id, class, vk_feature_or_extension, risk_flags, counter, test_id, note
 * Use NULL for vk_feature/counter when not applicable (counter is NULL only
 * for IMPOSSIBLE entries, which by definition never run).
 */
#include "../include/bifrost/bifrost.h"

#include <string.h>

static const BifrostRegistryEntry kRegistry[] = {
    { "texture_compression_bc", BIFROST_CLASS_APPROX, "textureCompressionBC", BIFROST_RISK_LOSSY | BIFROST_RISK_EXTRA_MEMORY, "bcn_images_created", "bcn_device_gates", "BCn formats are transcoded/decoded on GPU; see per-format entries for the exact class" },
    { "bc1_bc5_etc2", BIFROST_CLASS_APPROX, NULL, BIFROST_RISK_LOSSY, "bcn_blocks_transcoded_etc2", "bcn_device_gates", "BC1-BC5 re-encoded 1:1 to ETC2/EAC; same size, small quality loss" },
    { "bc6h_hdr", BIFROST_CLASS_APPROX, NULL, BIFROST_RISK_LOSSY | BIFROST_RISK_EXTRA_MEMORY, "bcn_blocks_decoded_hdr", "bcn_device_gates", "BC6H decoded to RGB9E5 (32bpp) or RGBA16F (64bpp); HDR range preserved, precision reduced in RGB9E5" },
    { "bc7_decode", BIFROST_CLASS_EXACT, NULL, BIFROST_RISK_EXTRA_MEMORY, "bcn_blocks_decoded_rgba8", "bcn_device_gates", "BC7 decoded losslessly to RGBA8; exact pixels, 8x memory of the compressed form" },
    { "synchronization2", BIFROST_CLASS_VARIANT, "VK_KHR_synchronization2", BIFROST_RISK_STATE_REWRITE, "sync2_barriers_translated", "sync2_mapping_host", "QueueSubmit2/barrier2 translated to Vulkan 1.1; 64-bit stage/access masks collapse to 32-bit equivalents" },
    { "copy_commands2", BIFROST_CLASS_VARIANT, "VK_KHR_copy_commands2", BIFROST_RISK_STATE_REWRITE, "copy2_commands_translated", "copy2_device_gates", "Copy/blit/resolve 2-commands translated to Vulkan 1.1 forms" },
    { "format_feature_flags2", BIFROST_CLASS_VARIANT, "VK_KHR_format_feature_flags2", BIFROST_RISK_STATE_REWRITE, "format_feature_flags2_populated", "registry_invariants", "VkFormatProperties3 populated from the (possibly transcoded) format properties" },
    { "dual_src_blend", BIFROST_CLASS_APPROX, "dualSrcBlend", BIFROST_RISK_LOSSY | BIFROST_RISK_STATE_REWRITE, "pipelines_dualsrc_sanitized", "pipeline_sanitize_host", "SRC1 blend factors remapped to SRC_ALPHA family; result differs from true dual-source blending" },
    { "spirv_fp16", BIFROST_CLASS_APPROX, NULL, BIFROST_RISK_LOSSY, "spirv_fp16_decorations_added", "spirv_patch_host", "Fragment RelaxedPrecision after SSA taint analysis; numeric error is shader-dependent" },
    { "afbc_guard", BIFROST_CLASS_VARIANT, NULL, BIFROST_RISK_STATE_REWRITE, "afbc_format_list_injected", "tbdr_device_gates", "FormatList/ViewUsage injected to restore Mali AFBC compression on mutable color targets" },
    { "lazy_transient_depth", BIFROST_CLASS_VARIANT, NULL, BIFROST_RISK_STATE_REWRITE, "transient_lazy_depth_bound", "tbdr_device_gates", "Transient depth/MSAA remapped to LAZILY_ALLOCATED tile SRAM memory types" },
    { "swapchain_blit_rp", BIFROST_CLASS_VARIANT, NULL, BIFROST_RISK_STATE_REWRITE | BIFROST_RISK_TILE_FLUSH, "swapchain_blits_rewritten_rp", "tbdr_device_gates", "Direct swapchain blits rewritten as fullscreen RenderPasses" },
    { "fill_mode_non_solid", BIFROST_CLASS_STUB, "fillModeNonSolid", BIFROST_RISK_STATE_REWRITE, "pipelines_wireframe_sanitized", "pipeline_sanitize_host", "Advertised in compat mode only; wireframe/point pipelines are forced to FILL" },
    { "depth_clamp", BIFROST_CLASS_STUB, "depthClamp", BIFROST_RISK_STATE_REWRITE, "depthclamp_sanitized", "pipeline_sanitize_host", "Advertised in compat mode only; depthClampEnable is forced off, geometry clips instead of clamping" },
    { "logic_op", BIFROST_CLASS_STUB, "logicOp", BIFROST_RISK_STATE_REWRITE, "pipelines_logicop_sanitized", "pipeline_sanitize_host", "Advertised in compat mode only; logicOpEnable is forced off" },
    { "robustness2", BIFROST_CLASS_STUB, "VK_EXT_robustness2", BIFROST_RISK_STATE_REWRITE, "robustness2_stubbed", "registry_invariants", "Advertised in compat mode only; robust access guarantees are not provided by the driver" },
    { "depth_clip_enable", BIFROST_CLASS_STUB, "VK_EXT_depth_clip_enable", BIFROST_RISK_STATE_REWRITE, "depth_clip_stubbed", "registry_invariants", "Advertised in compat mode only; depth clip state is stripped from pipelines" },
    { "custom_border_color", BIFROST_CLASS_STUB, "VK_EXT_custom_border_color", BIFROST_RISK_STATE_REWRITE, "custom_border_stubbed", "registry_invariants", "Advertised in compat mode only; custom border colors fall back to driver defaults" },
    { "timeline_semaphore", BIFROST_CLASS_VARIANT, "VK_KHR_timeline_semaphore", BIFROST_RISK_EXTRA_THREAD | BIFROST_RISK_EXTRA_MEMORY, "timeline_submit_translations", "timeline_core_host", "Exact counter/wait/signal semantics via host state machine, binary shadow semaphores and a waiter thread; GPU signals land when the internal fence retires, and queue waits are signaled by the waiter thread. Device gate on real Mali hardware not yet run" },
    { "dynamic_rendering", BIFROST_CLASS_VARIANT, "VK_KHR_dynamic_rendering", BIFROST_RISK_TILE_FLUSH | BIFROST_RISK_EXTRA_MEMORY, "dynamic_rendering_translations", "dynamic_core_host", "vkCmdBeginRendering translated to synthesized classic render pass + framebuffer from a bounded pin-aware cache; suspend/resume via forced store/load; at most 8 color attachments and a separate stencil attachment with a different format than depth is dropped. Device gate on real Mali hardware not yet run" },
    { "extended_dynamic_state", BIFROST_CLASS_VARIANT, "VK_EXT_extended_dynamic_state", BIFROST_RISK_STATE_REWRITE | BIFROST_RISK_EXTRA_MEMORY, "eds_variant_pipelines_created", "dynamic_core_host", "EDS1 vkCmdSet state captured per command buffer and baked into bounded per-pipeline variant pipelines; viewport/scissor-with-count and vertex binding strides included. Device gate on real Mali hardware not yet run" },
    { "governor", BIFROST_CLASS_VARIANT, NULL, BIFROST_RISK_STATE_REWRITE, "governor_recommendations_issued", "governor_core_host", "Fidelity policy via SDK callback in three player modes (Stabil/Seimbang/Kualitas); render scale is porter-advised only, the layer applies approx/AFBC/lazy-transient toggles for newly created objects and cannot change resolution alone. Benchmark medians and thermal behavior on real Mali hardware not yet measured" },
    { "transform_feedback", BIFROST_CLASS_IMPOSSIBLE, "VK_EXT_transform_feedback", 0, NULL, "registry_impossible", "No emulation path on Mali Valhall; applications must disable effects that need it" },
    { "buffer_device_address", BIFROST_CLASS_IMPOSSIBLE, "VK_KHR_buffer_device_address", 0, NULL, "registry_impossible", "No emulation path; required by DXVK 2.x, which is therefore not promised" },
};

uint32_t bifrost_registry_count(void) {
    return (uint32_t)(sizeof(kRegistry) / sizeof(kRegistry[0]));
}

const BifrostRegistryEntry* bifrost_registry_entry(uint32_t index) {
    if (index >= bifrost_registry_count()) return NULL;
    return &kRegistry[index];
}

const BifrostRegistryEntry* bifrost_registry_find(const char* feature_id) {
    if (!feature_id) return NULL;
    for (uint32_t i = 0; i < bifrost_registry_count(); i++) {
        if (strcmp(kRegistry[i].id, feature_id) == 0) return &kRegistry[i];
    }
    return NULL;
}

const BifrostRegistryEntry* bifrost_registry_find_vk(const char* vk_name) {
    if (!vk_name) return NULL;
    for (uint32_t i = 0; i < bifrost_registry_count(); i++) {
        if (kRegistry[i].vk_feature && strcmp(kRegistry[i].vk_feature, vk_name) == 0) return &kRegistry[i];
    }
    return NULL;
}

const char* bifrost_class_name(BifrostEmuClass cls) {
    switch (cls) {
        case BIFROST_CLASS_NATIVE: return "native";
        case BIFROST_CLASS_EXACT: return "exact";
        case BIFROST_CLASS_VARIANT: return "variant";
        case BIFROST_CLASS_APPROX: return "approx";
        case BIFROST_CLASS_STUB: return "stub";
        case BIFROST_CLASS_IMPOSSIBLE: return "impossible";
    }
    return "unknown";
}

bool bifrost_class_parse(const char* name, BifrostEmuClass* out) {
    if (!name || !out) return false;
    for (int c = BIFROST_CLASS_NATIVE; c <= BIFROST_CLASS_IMPOSSIBLE; c++) {
        if (strcmp(bifrost_class_name((BifrostEmuClass)c), name) == 0) {
            *out = (BifrostEmuClass)c;
            return true;
        }
    }
    return false;
}

bool bifrost_advertise_decision(BifrostEmuClass cls, BifrostSpoofMode mode, bool approx_allowed) {
    if (mode == BIFROST_SPOOF_OFF) return false;
    switch (cls) {
        case BIFROST_CLASS_NATIVE:
        case BIFROST_CLASS_EXACT:
        case BIFROST_CLASS_VARIANT:
            return true;
        case BIFROST_CLASS_APPROX:
            return approx_allowed || mode == BIFROST_SPOOF_COMPAT;
        case BIFROST_CLASS_STUB:
            return mode == BIFROST_SPOOF_COMPAT;
        case BIFROST_CLASS_IMPOSSIBLE:
            return false;
    }
    return false;
}
