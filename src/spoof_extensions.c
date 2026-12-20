#include "../include/bifrost/bifrost.h"

#include <stdlib.h>
#include <string.h>

/* Advertised extensions are derived from the capability registry
 * (src/registry.c): every entry whose vk_feature is an extension name and
 * whose class is not IMPOSSIBLE. There is no second hand-maintained list. */
static uint32_t emulated_extension_spec_version(const char* name) {
    if (strcmp(name, "VK_EXT_custom_border_color") == 0) return 12;
    if (strcmp(name, "VK_KHR_format_feature_flags2") == 0) return 2;
    if (strcmp(name, "VK_EXT_extended_dynamic_state") == 0) return 3;
    return 1;
}

bool bifrost_is_bcn_format(VkFormat fmt) {
    return (fmt >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && fmt <= VK_FORMAT_BC7_SRGB_BLOCK);
}

bool bifrost_is_bcn_srgb_format(VkFormat fmt) {
    switch (fmt) {
        case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
        case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
        case VK_FORMAT_BC2_SRGB_BLOCK:
        case VK_FORMAT_BC3_SRGB_BLOCK:
        case VK_FORMAT_BC7_SRGB_BLOCK:
            return true;
        default:
            return false;
    }
}

VkFormat bifrost_bcn_toggle_srgb(VkFormat fmt, bool want_srgb) {
    switch (fmt) {
        case VK_FORMAT_BC1_RGB_UNORM_BLOCK:
        case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
            return want_srgb ? VK_FORMAT_BC1_RGB_SRGB_BLOCK : VK_FORMAT_BC1_RGB_UNORM_BLOCK;
        case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
        case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
            return want_srgb ? VK_FORMAT_BC1_RGBA_SRGB_BLOCK : VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
        case VK_FORMAT_BC2_UNORM_BLOCK:
        case VK_FORMAT_BC2_SRGB_BLOCK:
            return want_srgb ? VK_FORMAT_BC2_SRGB_BLOCK : VK_FORMAT_BC2_UNORM_BLOCK;
        case VK_FORMAT_BC3_UNORM_BLOCK:
        case VK_FORMAT_BC3_SRGB_BLOCK:
            return want_srgb ? VK_FORMAT_BC3_SRGB_BLOCK : VK_FORMAT_BC3_UNORM_BLOCK;
        case VK_FORMAT_BC7_UNORM_BLOCK:
        case VK_FORMAT_BC7_SRGB_BLOCK:
            return want_srgb ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK;
        default:
            return fmt;
    }
}

uint32_t bifrost_uncompressed_pixel_bytes(VkFormat target_fmt) {
    switch (target_fmt) {
        case VK_FORMAT_R16G16B16A16_SFLOAT:
            return 8U;
        case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:
        case VK_FORMAT_R8G8B8A8_UNORM:
        case VK_FORMAT_R8G8B8A8_SNORM:
        case VK_FORMAT_R8G8B8A8_SRGB:
            return 4U;
        default:
            return 0U; /* block-compressed ETC2/EAC */
    }
}

VkFormat bifrost_target_format_for_bcn_ex(
    const BifrostDeviceDispatch* dev,
    VkFormat src_fmt,
    BifrostBcnMode mode,
    VkFlags image_create_flags) {
    if (mode == BIFROST_BCN_DISABLED) return src_fmt;

    bool use_etc2 = (mode == BIFROST_BCN_HYBRID_ETC2);
    switch (src_fmt) {
        case VK_FORMAT_BC1_RGB_UNORM_BLOCK:
            return use_etc2 ? VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK : VK_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
            return use_etc2 ? VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK : VK_FORMAT_R8G8B8A8_SRGB;
        case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
            return use_etc2 ? VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK : VK_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
            return use_etc2 ? VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK : VK_FORMAT_R8G8B8A8_SRGB;
        case VK_FORMAT_BC2_UNORM_BLOCK:
        case VK_FORMAT_BC3_UNORM_BLOCK:
            return use_etc2 ? VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK : VK_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_BC2_SRGB_BLOCK:
        case VK_FORMAT_BC3_SRGB_BLOCK:
            return use_etc2 ? VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK : VK_FORMAT_R8G8B8A8_SRGB;
        case VK_FORMAT_BC4_UNORM_BLOCK:
            return use_etc2 ? VK_FORMAT_EAC_R11_UNORM_BLOCK : VK_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_BC4_SNORM_BLOCK:
            return use_etc2 ? VK_FORMAT_EAC_R11_SNORM_BLOCK : VK_FORMAT_R8G8B8A8_SNORM;
        case VK_FORMAT_BC5_UNORM_BLOCK:
            return use_etc2 ? VK_FORMAT_EAC_R11G11_UNORM_BLOCK : VK_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_BC5_SNORM_BLOCK:
            return use_etc2 ? VK_FORMAT_EAC_R11G11_SNORM_BLOCK : VK_FORMAT_R8G8B8A8_SNORM;
        case VK_FORMAT_BC6H_UFLOAT_BLOCK: {
            if (g_bifrost_cfg.enable_bc6h_ldr_fallback) return VK_FORMAT_R8G8B8A8_UNORM;
            bool allow_rgb9e5 = use_etc2 &&
                                g_bifrost_cfg.enable_bc6h_rgb9e5 &&
                                ((image_create_flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) == 0) &&
                                (!dev || dev->supports_rgb9e5_sampled);
            if (allow_rgb9e5) return VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
            if (!dev || dev->supports_rgba16f_sampled) return VK_FORMAT_R16G16B16A16_SFLOAT;
            return VK_FORMAT_R8G8B8A8_UNORM;
        }
        case VK_FORMAT_BC6H_SFLOAT_BLOCK: {
            if (g_bifrost_cfg.enable_bc6h_ldr_fallback) return VK_FORMAT_R8G8B8A8_UNORM;
            if (!dev || dev->supports_rgba16f_sampled) return VK_FORMAT_R16G16B16A16_SFLOAT;
            return VK_FORMAT_R8G8B8A8_UNORM;
        }
        case VK_FORMAT_BC7_UNORM_BLOCK:
            return VK_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_BC7_SRGB_BLOCK:
            return VK_FORMAT_R8G8B8A8_SRGB;
        default:
            return src_fmt;
    }
}

VkFormat bifrost_target_format_for_bcn(VkFormat src_fmt, BifrostBcnMode mode) {
    return bifrost_target_format_for_bcn_ex(NULL, src_fmt, mode, 0);
}

void bifrost_spoof_features(VkPhysicalDeviceFeatures* feats) {
    if (!feats || !g_bifrost_cfg.enable_feature_spoof) return;
    BifrostSpoofMode mode = g_bifrost_cfg.spoof_mode;
    if (g_bifrost_cfg.bcn_mode != BIFROST_BCN_DISABLED &&
        bifrost_advertise_decision(BIFROST_CLASS_APPROX, mode,
                                   (g_bifrost_cfg.allow_approx_mask & BIFROST_APPROX_BCN) != 0)) {
        feats->textureCompressionBC = VK_TRUE;
    }
    if (bifrost_advertise_decision(BIFROST_CLASS_APPROX, mode,
                                   (g_bifrost_cfg.allow_approx_mask & BIFROST_APPROX_DUALSRC) != 0)) {
        feats->dualSrcBlend = VK_TRUE;
    }
    /* Stub features: advertised only in legacy compat mode. In honest mode
     * they stay at whatever the driver reported (VK_FALSE on Mali). */
    if (bifrost_advertise_decision(BIFROST_CLASS_STUB, mode, false)) {
        feats->fillModeNonSolid = VK_TRUE;
        feats->logicOp          = VK_TRUE;
        feats->depthClamp       = VK_TRUE;
    }
}

void bifrost_spoof_features2(VkPhysicalDeviceFeatures2* feats2) {
    if (!feats2) return;
    bifrost_spoof_features(&feats2->features);
    if (!g_bifrost_cfg.enable_feature_spoof) return;

    for (VkBaseOutStructure* cur = (VkBaseOutStructure*)feats2->pNext; cur != NULL; cur = cur->pNext) {
        if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES) {
            ((VkPhysicalDeviceSynchronization2Features*)cur)->synchronization2 = VK_TRUE;
        } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES &&
                   bifrost_advertise_decision(BIFROST_CLASS_VARIANT, g_bifrost_cfg.spoof_mode, false)) {
            /* Emulated exactly by src/timeline_layer.c when the driver
             * lacks native timeline semaphores (registry: variant). */
            ((VkPhysicalDeviceTimelineSemaphoreFeatures*)cur)->timelineSemaphore = VK_TRUE;
        } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES &&
                   bifrost_advertise_decision(BIFROST_CLASS_VARIANT, g_bifrost_cfg.spoof_mode, false)) {
            /* Emulated by src/dynamic_layer.c when the driver lacks
             * native dynamic rendering (registry: variant). */
            ((VkPhysicalDeviceDynamicRenderingFeatures*)cur)->dynamicRendering = VK_TRUE;
        } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT &&
                   bifrost_advertise_decision(BIFROST_CLASS_VARIANT, g_bifrost_cfg.spoof_mode, false)) {
            ((VkPhysicalDeviceExtendedDynamicStateFeaturesEXT*)cur)->extendedDynamicState = VK_TRUE;
        } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT &&
                   bifrost_advertise_decision(BIFROST_CLASS_STUB, g_bifrost_cfg.spoof_mode, false)) {
            VkPhysicalDeviceRobustness2FeaturesEXT* r2 = (VkPhysicalDeviceRobustness2FeaturesEXT*)cur;
            r2->robustBufferAccess2 = VK_TRUE;
            r2->robustImageAccess2  = VK_TRUE;
        } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT &&
                   bifrost_advertise_decision(BIFROST_CLASS_STUB, g_bifrost_cfg.spoof_mode, false)) {
            ((VkPhysicalDeviceDepthClipEnableFeaturesEXT*)cur)->depthClipEnable = VK_TRUE;
        } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT &&
                   bifrost_advertise_decision(BIFROST_CLASS_STUB, g_bifrost_cfg.spoof_mode, false)) {
            VkPhysicalDeviceCustomBorderColorFeaturesEXT* cbc = (VkPhysicalDeviceCustomBorderColorFeaturesEXT*)cur;
            cbc->customBorderColors = VK_TRUE;
            cbc->customBorderColorWithoutFormat = VK_TRUE;
        }
    }
}

void bifrost_spoof_format_props(VkFormat format, VkFormatProperties* props) {
    if (!props || !bifrost_is_bcn_format(format)) return;
    if (g_bifrost_cfg.bcn_mode == BIFROST_BCN_DISABLED) return;
    if (!bifrost_advertise_decision(BIFROST_CLASS_APPROX, g_bifrost_cfg.spoof_mode,
                                    (g_bifrost_cfg.allow_approx_mask & BIFROST_APPROX_BCN) != 0)) return;

    if (props->optimalTilingFeatures == 0) {
        props->optimalTilingFeatures =
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
            VK_FORMAT_FEATURE_BLIT_SRC_BIT |
            VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
            VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    }
}

void bifrost_spoof_format_props2(VkFormat format, VkFormatProperties2* props2) {
    if (!props2) return;
    bifrost_spoof_format_props(format, &props2->formatProperties);

    /* Populate VK_KHR_format_feature_flags2 (VkFormatProperties3) in pNext chain */
    for (VkBaseOutStructure* cur = (VkBaseOutStructure*)props2->pNext; cur != NULL; cur = cur->pNext) {
        if (cur->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3) {
            VkFormatProperties3* fp3 = (VkFormatProperties3*)cur;
            fp3->linearTilingFeatures  |= (VkFlags64)props2->formatProperties.linearTilingFeatures;
            fp3->optimalTilingFeatures |= (VkFlags64)props2->formatProperties.optimalTilingFeatures;
            fp3->bufferFeatures        |= (VkFlags64)props2->formatProperties.bufferFeatures;
            atomic_fetch_add(&g_bifrost_telemetry.format_feature_flags2_populated, 1);
        }
    }
}

static bool has_ext_in_list(const VkExtensionProperties* list, uint32_t count, const char* name) {
    for (uint32_t i = 0; i < count; i++) {
        if (strcmp(list[i].extensionName, name) == 0) return true;
    }
    return false;
}

VkResult bifrost_enumerate_device_extensions(
    BifrostInstanceDispatch* inst,
    VkPhysicalDevice phys,
    const char* pLayerName,
    uint32_t* pPropertyCount,
    VkExtensionProperties* pProperties) {
    if (!pPropertyCount) return VK_ERROR_INITIALIZATION_FAILED;
    if (pLayerName && strcmp(pLayerName, BIFROST_LAYER_NAME) == 0) {
        *pPropertyCount = 0;
        return VK_SUCCESS;
    }

    uint32_t native_count = 0;
    VkResult res = inst->EnumerateDeviceExtensionProperties(phys, pLayerName, &native_count, NULL);
    if (res != VK_SUCCESS) return res;

    VkExtensionProperties* native_exts = (VkExtensionProperties*)calloc(native_count + 16, sizeof(VkExtensionProperties));
    if (!native_exts) return VK_ERROR_OUT_OF_HOST_MEMORY;

    res = inst->EnumerateDeviceExtensionProperties(phys, pLayerName, &native_count, native_exts);
    if (res != VK_SUCCESS) {
        free(native_exts);
        return res;
    }

    uint32_t total = native_count;
    if (g_bifrost_cfg.enable_feature_spoof && pLayerName == NULL) {
        for (uint32_t i = 0; i < bifrost_registry_count(); i++) {
            const BifrostRegistryEntry* e = bifrost_registry_entry(i);
            if (!e->vk_feature || strncmp(e->vk_feature, "VK_", 3) != 0) continue;
            if (!bifrost_advertise_decision(e->cls, g_bifrost_cfg.spoof_mode, true)) continue;
            if (has_ext_in_list(native_exts, native_count, e->vk_feature)) continue;
            VkExtensionProperties prop;
            memset(&prop, 0, sizeof(prop));
            strncpy(prop.extensionName, e->vk_feature, sizeof(prop.extensionName) - 1);
            prop.specVersion = emulated_extension_spec_version(e->vk_feature);
            native_exts[total++] = prop;
        }
    }

    if (!pProperties) {
        *pPropertyCount = total;
        free(native_exts);
        return VK_SUCCESS;
    }

    uint32_t to_copy = (*pPropertyCount < total) ? *pPropertyCount : total;
    memcpy(pProperties, native_exts, to_copy * sizeof(VkExtensionProperties));
    *pPropertyCount = to_copy;
    free(native_exts);
    return (to_copy < total) ? VK_INCOMPLETE : VK_SUCCESS;
}

static bool is_dualsrc_factor(VkBlendFactor f) {
    return (f >= VK_BLEND_FACTOR_SRC1_COLOR && f <= VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA);
}

static VkBlendFactor fallback_dualsrc_factor(VkBlendFactor f) {
    switch (f) {
        case VK_BLEND_FACTOR_SRC1_COLOR:
        case VK_BLEND_FACTOR_SRC1_ALPHA:
            return VK_BLEND_FACTOR_SRC_ALPHA;
        case VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR:
        case VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA:
            return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        default:
            return f;
    }
}

VkResult bifrost_sanitize_graphics_pipelines(
    BifrostDeviceDispatch* dev,
    VkPipelineCache cache,
    uint32_t count,
    const VkGraphicsPipelineCreateInfo* infos,
    const VkAllocationCallbacks* alloc,
    VkPipeline* pipelines) {
    if (!dev->is_mali || !g_bifrost_cfg.enable_feature_spoof || count == 0 || !infos) {
        return dev->CreateGraphicsPipelines(dev->device, cache, count, infos, alloc, pipelines);
    }

    bool needs_patch = false;
    for (uint32_t i = 0; i < count; i++) {
        if (infos[i].pRasterizationState) {
            if (!dev->native_features.fillModeNonSolid &&
                infos[i].pRasterizationState->polygonMode != VK_POLYGON_MODE_FILL) {
                needs_patch = true;
            }
            if (!dev->native_features.depthClamp &&
                infos[i].pRasterizationState->depthClampEnable) {
                needs_patch = true;
            }
        }
        if (infos[i].pColorBlendState) {
            if (!dev->native_features.logicOp && infos[i].pColorBlendState->logicOpEnable) {
                needs_patch = true;
            }
            if (!dev->native_features.dualSrcBlend && infos[i].pColorBlendState->pAttachments) {
                for (uint32_t a = 0; a < infos[i].pColorBlendState->attachmentCount; a++) {
                    const VkPipelineColorBlendAttachmentState* att = &infos[i].pColorBlendState->pAttachments[a];
                    if (att->blendEnable &&
                        (is_dualsrc_factor(att->srcColorBlendFactor) ||
                         is_dualsrc_factor(att->dstColorBlendFactor) ||
                         is_dualsrc_factor(att->srcAlphaBlendFactor) ||
                         is_dualsrc_factor(att->dstAlphaBlendFactor))) {
                        needs_patch = true;
                    }
                }
            }
        }
    }

    if (!needs_patch) {
        return dev->CreateGraphicsPipelines(dev->device, cache, count, infos, alloc, pipelines);
    }

    VkGraphicsPipelineCreateInfo* cloned = (VkGraphicsPipelineCreateInfo*)calloc(count, sizeof(VkGraphicsPipelineCreateInfo));
    VkPipelineRasterizationStateCreateInfo* rasts = (VkPipelineRasterizationStateCreateInfo*)calloc(count, sizeof(VkPipelineRasterizationStateCreateInfo));
    VkPipelineColorBlendStateCreateInfo* blends = (VkPipelineColorBlendStateCreateInfo*)calloc(count, sizeof(VkPipelineColorBlendStateCreateInfo));
    VkPipelineColorBlendAttachmentState** att_arrays = (VkPipelineColorBlendAttachmentState**)calloc(count, sizeof(void*));
    if (!cloned || !rasts || !blends || !att_arrays) {
        free(att_arrays); free(blends); free(rasts); free(cloned);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }

    for (uint32_t i = 0; i < count; i++) {
        cloned[i] = infos[i];
        if (infos[i].pRasterizationState) {
            bool rast_touched = false;
            rasts[i] = *infos[i].pRasterizationState;
            /* Strip emulated VkPipelineRasterizationDepthClipStateCreateInfoEXT if present */
            rasts[i].pNext = NULL;
            if (!dev->native_features.fillModeNonSolid && rasts[i].polygonMode != VK_POLYGON_MODE_FILL) {
                rasts[i].polygonMode = VK_POLYGON_MODE_FILL;
                rast_touched = true;
                atomic_fetch_add(&g_bifrost_telemetry.pipelines_wireframe_sanitized, 1);
            }
            if (!dev->native_features.depthClamp && rasts[i].depthClampEnable) {
                rasts[i].depthClampEnable = VK_FALSE;
                rast_touched = true;
                atomic_fetch_add(&g_bifrost_telemetry.depthclamp_sanitized, 1);
            }
            if (rast_touched || infos[i].pRasterizationState->pNext != NULL) {
                cloned[i].pRasterizationState = &rasts[i];
            }
        }
        if (infos[i].pColorBlendState) {
            blends[i] = *infos[i].pColorBlendState;
            bool blend_touched = false;
            if (!dev->native_features.logicOp && blends[i].logicOpEnable) {
                blends[i].logicOpEnable = VK_FALSE;
                blend_touched = true;
                atomic_fetch_add(&g_bifrost_telemetry.pipelines_logicop_sanitized, 1);
            }
            if (!dev->native_features.dualSrcBlend && blends[i].attachmentCount > 0 && blends[i].pAttachments) {
                att_arrays[i] = (VkPipelineColorBlendAttachmentState*)calloc(blends[i].attachmentCount, sizeof(VkPipelineColorBlendAttachmentState));
                if (att_arrays[i]) {
                    memcpy(att_arrays[i], blends[i].pAttachments, blends[i].attachmentCount * sizeof(VkPipelineColorBlendAttachmentState));
                    bool dual_fixed = false;
                    for (uint32_t a = 0; a < blends[i].attachmentCount; a++) {
                        VkPipelineColorBlendAttachmentState* att = &att_arrays[i][a];
                        if (!att->blendEnable) continue;
                        if (is_dualsrc_factor(att->srcColorBlendFactor)) { att->srcColorBlendFactor = fallback_dualsrc_factor(att->srcColorBlendFactor); dual_fixed = true; }
                        if (is_dualsrc_factor(att->dstColorBlendFactor)) { att->dstColorBlendFactor = fallback_dualsrc_factor(att->dstColorBlendFactor); dual_fixed = true; }
                        if (is_dualsrc_factor(att->srcAlphaBlendFactor)) { att->srcAlphaBlendFactor = fallback_dualsrc_factor(att->srcAlphaBlendFactor); dual_fixed = true; }
                        if (is_dualsrc_factor(att->dstAlphaBlendFactor)) { att->dstAlphaBlendFactor = fallback_dualsrc_factor(att->dstAlphaBlendFactor); dual_fixed = true; }
                    }
                    if (dual_fixed) {
                        blends[i].pAttachments = att_arrays[i];
                        blend_touched = true;
                        atomic_fetch_add(&g_bifrost_telemetry.pipelines_dualsrc_sanitized, 1);
                    }
                }
            }
            if (blend_touched) {
                cloned[i].pColorBlendState = &blends[i];
            }
        }
    }

    VkResult res = dev->CreateGraphicsPipelines(dev->device, cache, count, cloned, alloc, pipelines);

    for (uint32_t i = 0; i < count; i++) free(att_arrays[i]);
    free(att_arrays);
    free(blends);
    free(rasts);
    free(cloned);
    return res;
}

/* Spec-accurate 64-bit VK_KHR_synchronization2 -> 32-bit Vulkan 1.1 stage/access mapping */
VkFlags bifrost_translate_stage_mask2(VkFlags64 mask64, bool is_src) {
    if (mask64 == VK_PIPELINE_STAGE_2_NONE) {
        return is_src ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    }
    VkFlags out = (VkFlags)(mask64 & 0x1FFFFULL);
    if (mask64 & (VK_PIPELINE_STAGE_2_COPY_BIT |
                  VK_PIPELINE_STAGE_2_RESOLVE_BIT |
                  VK_PIPELINE_STAGE_2_BLIT_BIT |
                  VK_PIPELINE_STAGE_2_CLEAR_BIT)) {
        out |= VK_PIPELINE_STAGE_TRANSFER_BIT;
    }
    if (mask64 & (VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT |
                  VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT)) {
        out |= VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
    }
    if (mask64 & VK_PIPELINE_STAGE_2_PRE_RASTERIZATION_SHADERS_BIT) {
        out |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
        if (out == 0) out = VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT;
    }
    /* Catch any higher vendor/raytracing/mesh stage bits safely */
    if ((mask64 >> 39ULL) != 0ULL && out == 0) {
        out = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    }
    if (out == 0) {
        out = is_src ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    }
    return out;
}

VkFlags bifrost_translate_access_mask2(VkFlags64 access64) {
    if (access64 == VK_ACCESS_2_NONE) return 0U;
    VkFlags out = (VkFlags)(access64 & 0x1FFFFULL);
    if (access64 & (VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT)) {
        out |= VK_ACCESS_SHADER_READ_BIT;
    }
    if (access64 & VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT) {
        out |= VK_ACCESS_SHADER_WRITE_BIT;
    }
    return out;
}

static void flatten_dependency_info(
    const VkDependencyInfo* dep,
    VkFlags* io_src_stages,
    VkFlags* io_dst_stages,
    VkMemoryBarrier* out_mb,
    VkBufferMemoryBarrier* out_bb,
    VkImageMemoryBarrier* out_ib) {
    for (uint32_t i = 0; i < dep->memoryBarrierCount; i++) {
        *io_src_stages |= bifrost_translate_stage_mask2(dep->pMemoryBarriers[i].srcStageMask, true);
        *io_dst_stages |= bifrost_translate_stage_mask2(dep->pMemoryBarriers[i].dstStageMask, false);
        out_mb[i].sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        out_mb[i].pNext = NULL;
        out_mb[i].srcAccessMask = bifrost_translate_access_mask2(dep->pMemoryBarriers[i].srcAccessMask);
        out_mb[i].dstAccessMask = bifrost_translate_access_mask2(dep->pMemoryBarriers[i].dstAccessMask);
    }
    for (uint32_t i = 0; i < dep->bufferMemoryBarrierCount; i++) {
        *io_src_stages |= bifrost_translate_stage_mask2(dep->pBufferMemoryBarriers[i].srcStageMask, true);
        *io_dst_stages |= bifrost_translate_stage_mask2(dep->pBufferMemoryBarriers[i].dstStageMask, false);
        out_bb[i].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        out_bb[i].pNext = NULL;
        out_bb[i].srcAccessMask = bifrost_translate_access_mask2(dep->pBufferMemoryBarriers[i].srcAccessMask);
        out_bb[i].dstAccessMask = bifrost_translate_access_mask2(dep->pBufferMemoryBarriers[i].dstAccessMask);
        out_bb[i].srcQueueFamilyIndex = dep->pBufferMemoryBarriers[i].srcQueueFamilyIndex;
        out_bb[i].dstQueueFamilyIndex = dep->pBufferMemoryBarriers[i].dstQueueFamilyIndex;
        out_bb[i].buffer = dep->pBufferMemoryBarriers[i].buffer;
        out_bb[i].offset = dep->pBufferMemoryBarriers[i].offset;
        out_bb[i].size   = dep->pBufferMemoryBarriers[i].size;
    }
    for (uint32_t i = 0; i < dep->imageMemoryBarrierCount; i++) {
        *io_src_stages |= bifrost_translate_stage_mask2(dep->pImageMemoryBarriers[i].srcStageMask, true);
        *io_dst_stages |= bifrost_translate_stage_mask2(dep->pImageMemoryBarriers[i].dstStageMask, false);
        out_ib[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        out_ib[i].pNext = NULL;
        out_ib[i].srcAccessMask = bifrost_translate_access_mask2(dep->pImageMemoryBarriers[i].srcAccessMask);
        out_ib[i].dstAccessMask = bifrost_translate_access_mask2(dep->pImageMemoryBarriers[i].dstAccessMask);
        out_ib[i].oldLayout = dep->pImageMemoryBarriers[i].oldLayout;
        out_ib[i].newLayout = dep->pImageMemoryBarriers[i].newLayout;
        out_ib[i].srcQueueFamilyIndex = dep->pImageMemoryBarriers[i].srcQueueFamilyIndex;
        out_ib[i].dstQueueFamilyIndex = dep->pImageMemoryBarriers[i].dstQueueFamilyIndex;
        out_ib[i].image = dep->pImageMemoryBarriers[i].image;
        out_ib[i].subresourceRange = dep->pImageMemoryBarriers[i].subresourceRange;
    }
}

/* VK_KHR_synchronization2 -> Vulkan 1.1 vkCmdPipelineBarrier (zero barrier truncation!) */
void VKAPI_CALL bifrost_CmdPipelineBarrier2KHR(VkCommandBuffer cmd, const VkDependencyInfo* dep) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(cmd);
    if (!dev || !dep) return;

    uint32_t mb_cnt = dep->memoryBarrierCount;
    uint32_t bb_cnt = dep->bufferMemoryBarrierCount;
    uint32_t ib_cnt = dep->imageMemoryBarrierCount;

    VkMemoryBarrier stack_mb[16];
    VkBufferMemoryBarrier stack_bb[32];
    VkImageMemoryBarrier stack_ib[32];

    VkMemoryBarrier* mb = (mb_cnt <= 16) ? stack_mb : (VkMemoryBarrier*)malloc(mb_cnt * sizeof(VkMemoryBarrier));
    VkBufferMemoryBarrier* bb = (bb_cnt <= 32) ? stack_bb : (VkBufferMemoryBarrier*)malloc(bb_cnt * sizeof(VkBufferMemoryBarrier));
    VkImageMemoryBarrier* ib = (ib_cnt <= 32) ? stack_ib : (VkImageMemoryBarrier*)malloc(ib_cnt * sizeof(VkImageMemoryBarrier));

    if ((mb_cnt > 0 && !mb) || (bb_cnt > 0 && !bb) || (ib_cnt > 0 && !ib)) {
        if (mb != stack_mb) free(mb);
        if (bb != stack_bb) free(bb);
        if (ib != stack_ib) free(ib);
        return;
    }

    VkFlags src_stages = 0;
    VkFlags dst_stages = 0;
    flatten_dependency_info(dep, &src_stages, &dst_stages, mb, bb, ib);

    if (src_stages == 0) src_stages = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    if (dst_stages == 0) dst_stages = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;

    atomic_fetch_add(&g_bifrost_telemetry.sync2_barriers_translated, 1);
    dev->CmdPipelineBarrier(
        cmd, src_stages, dst_stages, dep->dependencyFlags,
        mb_cnt, mb_cnt ? mb : NULL,
        bb_cnt, bb_cnt ? bb : NULL,
        ib_cnt, ib_cnt ? ib : NULL);

    if (mb != stack_mb) free(mb);
    if (bb != stack_bb) free(bb);
    if (ib != stack_ib) free(ib);
}

void VKAPI_CALL bifrost_CmdSetEvent2KHR(VkCommandBuffer cmd, VkEvent event, const VkDependencyInfo* dep) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(cmd);
    if (!dev || !dev->CmdSetEvent) return;
    VkFlags stages = 0;
    if (dep) {
        for (uint32_t i = 0; i < dep->memoryBarrierCount; i++) stages |= bifrost_translate_stage_mask2(dep->pMemoryBarriers[i].srcStageMask, true);
        for (uint32_t i = 0; i < dep->bufferMemoryBarrierCount; i++) stages |= bifrost_translate_stage_mask2(dep->pBufferMemoryBarriers[i].srcStageMask, true);
        for (uint32_t i = 0; i < dep->imageMemoryBarrierCount; i++) stages |= bifrost_translate_stage_mask2(dep->pImageMemoryBarriers[i].srcStageMask, true);
    }
    if (stages == 0) stages = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    dev->CmdSetEvent(cmd, event, stages);
}

void VKAPI_CALL bifrost_CmdResetEvent2KHR(VkCommandBuffer cmd, VkEvent event, VkFlags64 stageMask) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(cmd);
    if (!dev || !dev->CmdResetEvent) return;
    dev->CmdResetEvent(cmd, event, bifrost_translate_stage_mask2(stageMask, true));
}

void VKAPI_CALL bifrost_CmdWaitEvents2KHR(
    VkCommandBuffer cmd,
    uint32_t eventCount,
    const VkEvent* pEvents,
    const VkDependencyInfo* pDeps) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(cmd);
    if (!dev || !dev->CmdWaitEvents || eventCount == 0 || !pEvents || !pDeps) return;

    uint32_t total_mb = 0, total_bb = 0, total_ib = 0;
    for (uint32_t e = 0; e < eventCount; e++) {
        total_mb += pDeps[e].memoryBarrierCount;
        total_bb += pDeps[e].bufferMemoryBarrierCount;
        total_ib += pDeps[e].imageMemoryBarrierCount;
    }

    VkMemoryBarrier* mb = total_mb ? (VkMemoryBarrier*)malloc(total_mb * sizeof(VkMemoryBarrier)) : NULL;
    VkBufferMemoryBarrier* bb = total_bb ? (VkBufferMemoryBarrier*)malloc(total_bb * sizeof(VkBufferMemoryBarrier)) : NULL;
    VkImageMemoryBarrier* ib = total_ib ? (VkImageMemoryBarrier*)malloc(total_ib * sizeof(VkImageMemoryBarrier)) : NULL;

    VkFlags src_stages = 0, dst_stages = 0;
    uint32_t o_mb = 0, o_bb = 0, o_ib = 0;
    for (uint32_t e = 0; e < eventCount; e++) {
        flatten_dependency_info(&pDeps[e], &src_stages, &dst_stages,
            mb ? (mb + o_mb) : NULL,
            bb ? (bb + o_bb) : NULL,
            ib ? (ib + o_ib) : NULL);
        o_mb += pDeps[e].memoryBarrierCount;
        o_bb += pDeps[e].bufferMemoryBarrierCount;
        o_ib += pDeps[e].imageMemoryBarrierCount;
    }
    if (src_stages == 0) src_stages = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    if (dst_stages == 0) dst_stages = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;

    dev->CmdWaitEvents(cmd, eventCount, pEvents, src_stages, dst_stages,
        total_mb, mb, total_bb, bb, total_ib, ib);

    free(mb);
    free(bb);
    free(ib);
}

void VKAPI_CALL bifrost_CmdWriteTimestamp2KHR(VkCommandBuffer cmd, VkFlags64 stage, VkQueryPool queryPool, uint32_t query) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(cmd);
    if (!dev || !dev->CmdWriteTimestamp) return;
    VkFlags s32 = bifrost_translate_stage_mask2(stage, true);
    /* vkCmdWriteTimestamp requires a single bit in Vulkan 1.1; pick highest set stage bit */
    if ((s32 & (s32 - 1U)) != 0U) {
        uint32_t bit = 1U << (31 - __builtin_clz(s32));
        s32 = bit;
    }
    dev->CmdWriteTimestamp(cmd, s32, queryPool, query);
}

VkResult VKAPI_CALL bifrost_QueueSubmit2KHR(
    VkQueue queue,
    uint32_t submitCount,
    const VkSubmitInfo2* pSubmits,
    VkFence fence) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_queue(queue);
    if (!dev) return VK_ERROR_DEVICE_LOST;

    if (submitCount == 0 || !pSubmits) {
        VkFence sub_fence = fence;
        bifrost_bcn_on_queue_submit(dev, queue, 0, NULL, fence, &sub_fence);
        if (dev->has_native_sync2 && dev->QueueSubmit2KHR) {
            return dev->QueueSubmit2KHR(queue, 0, NULL, sub_fence);
        }
        return dev->QueueSubmit(queue, 0, NULL, sub_fence);
    }

    /* Track all submitted command buffers for timeline-safe BCn slab & disk-cache retirement */
    uint32_t total_cmds = 0;
    uint32_t total_waits = 0;
    uint32_t total_sigs = 0;
    for (uint32_t s = 0; s < submitCount; s++) {
        total_cmds  += pSubmits[s].commandBufferInfoCount;
        total_waits += pSubmits[s].waitSemaphoreInfoCount;
        total_sigs  += pSubmits[s].signalSemaphoreInfoCount;
    }

    VkCommandBuffer stack_all_cmds[64];
    VkCommandBuffer* all_cmds = (total_cmds <= 64)
        ? stack_all_cmds
        : (VkCommandBuffer*)malloc(total_cmds * sizeof(VkCommandBuffer));
    if (total_cmds > 0 && !all_cmds) return VK_ERROR_OUT_OF_HOST_MEMORY;

    uint32_t c_cur = 0;
    for (uint32_t s = 0; s < submitCount; s++) {
        for (uint32_t c = 0; c < pSubmits[s].commandBufferInfoCount; c++) {
            all_cmds[c_cur++] = pSubmits[s].pCommandBufferInfos[c].commandBuffer;
        }
    }

    VkFence effective_fence = fence;
    bifrost_bcn_on_queue_submit(dev, queue, total_cmds, all_cmds, fence, &effective_fence);

    /* Emulated timeline semaphores must never reach the driver, even on
     * the native synchronization2 path: translate the whole batch. */
    if (dev->timeline_ctx) {
        BifrostTimelineSubmitDesc* descs =
            (BifrostTimelineSubmitDesc*)calloc(submitCount, sizeof(BifrostTimelineSubmitDesc));
        BifrostTimelineSemValue* waits =
            (BifrostTimelineSemValue*)calloc(total_waits ? total_waits : 1, sizeof(BifrostTimelineSemValue));
        BifrostTimelineSemValue* sigs =
            (BifrostTimelineSemValue*)calloc(total_sigs ? total_sigs : 1, sizeof(BifrostTimelineSemValue));
        if (!descs || !waits || !sigs) {
            free(sigs); free(waits); free(descs);
            if (all_cmds != stack_all_cmds) free(all_cmds);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        uint32_t w_cur = 0, s_cur = 0, c_cur2 = 0;
        for (uint32_t i = 0; i < submitCount; i++) {
            descs[i].wait_count = pSubmits[i].waitSemaphoreInfoCount;
            descs[i].waits = &waits[w_cur];
            for (uint32_t w = 0; w < descs[i].wait_count; w++, w_cur++) {
                waits[w_cur].semaphore = pSubmits[i].pWaitSemaphoreInfos[w].semaphore;
                waits[w_cur].value = pSubmits[i].pWaitSemaphoreInfos[w].value;
                waits[w_cur].stage_mask =
                    bifrost_translate_stage_mask2(pSubmits[i].pWaitSemaphoreInfos[w].stageMask, false);
            }
            descs[i].cmd_count = pSubmits[i].commandBufferInfoCount;
            descs[i].cmds = descs[i].cmd_count ? &all_cmds[c_cur2] : NULL;
            c_cur2 += descs[i].cmd_count;
            descs[i].signal_count = pSubmits[i].signalSemaphoreInfoCount;
            descs[i].signals = &sigs[s_cur];
            for (uint32_t sg = 0; sg < descs[i].signal_count; sg++, s_cur++) {
                sigs[s_cur].semaphore = pSubmits[i].pSignalSemaphoreInfos[sg].semaphore;
                sigs[s_cur].value = pSubmits[i].pSignalSemaphoreInfos[sg].value;
            }
        }
        bool needs = bifrost_timeline_submit_needs_translation(dev, submitCount, descs);
        VkResult tr = VK_SUCCESS;
        if (needs) tr = bifrost_timeline_queue_submit(dev, queue, submitCount, descs, effective_fence);
        free(sigs); free(waits); free(descs);
        if (needs) {
            if (all_cmds != stack_all_cmds) free(all_cmds);
            return tr;
        }
    }

    if (dev->has_native_sync2 && dev->QueueSubmit2KHR) {
        VkResult r = dev->QueueSubmit2KHR(queue, submitCount, pSubmits, effective_fence);
        if (all_cmds != stack_all_cmds) free(all_cmds);
        return r;
    }

    /* Translate VkSubmitInfo2[] -> Vulkan 1.1 VkSubmitInfo[] (+ optional timeline semaphore values) */
    VkSubmitInfo* si1 = (VkSubmitInfo*)calloc(submitCount, sizeof(VkSubmitInfo));
    VkTimelineSemaphoreSubmitInfo* tsi = (VkTimelineSemaphoreSubmitInfo*)calloc(submitCount, sizeof(VkTimelineSemaphoreSubmitInfo));
    VkSemaphore* wait_sems = total_waits ? (VkSemaphore*)malloc(total_waits * sizeof(VkSemaphore)) : NULL;
    VkFlags* wait_stages   = total_waits ? (VkFlags*)malloc(total_waits * sizeof(VkFlags)) : NULL;
    uint64_t* wait_vals    = total_waits ? (uint64_t*)malloc(total_waits * sizeof(uint64_t)) : NULL;
    VkSemaphore* sig_sems  = total_sigs  ? (VkSemaphore*)malloc(total_sigs * sizeof(VkSemaphore)) : NULL;
    uint64_t* sig_vals     = total_sigs  ? (uint64_t*)malloc(total_sigs * sizeof(uint64_t)) : NULL;

    if (!si1 || !tsi || (total_waits && (!wait_sems || !wait_stages || !wait_vals)) || (total_sigs && (!sig_sems || !sig_vals))) {
        free(sig_vals); free(sig_sems); free(wait_vals); free(wait_stages); free(wait_sems); free(tsi); free(si1);
        if (all_cmds != stack_all_cmds) free(all_cmds);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }

    uint32_t w_off = 0, s_off = 0, cmd_off = 0;
    for (uint32_t i = 0; i < submitCount; i++) {
        bool has_timeline_val = false;
        uint32_t wc = pSubmits[i].waitSemaphoreInfoCount;
        for (uint32_t w = 0; w < wc; w++) {
            wait_sems[w_off + w]   = pSubmits[i].pWaitSemaphoreInfos[w].semaphore;
            wait_stages[w_off + w] = bifrost_translate_stage_mask2(pSubmits[i].pWaitSemaphoreInfos[w].stageMask, false);
            wait_vals[w_off + w]   = pSubmits[i].pWaitSemaphoreInfos[w].value;
            if (wait_vals[w_off + w] != 0ULL) has_timeline_val = true;
        }
        uint32_t sc = pSubmits[i].signalSemaphoreInfoCount;
        for (uint32_t sg = 0; sg < sc; sg++) {
            sig_sems[s_off + sg] = pSubmits[i].pSignalSemaphoreInfos[sg].semaphore;
            sig_vals[s_off + sg] = pSubmits[i].pSignalSemaphoreInfos[sg].value;
            if (sig_vals[s_off + sg] != 0ULL) has_timeline_val = true;
        }

        si1[i].sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si1[i].pNext = NULL;
        si1[i].waitSemaphoreCount = wc;
        si1[i].pWaitSemaphores = wc ? &wait_sems[w_off] : NULL;
        si1[i].pWaitDstStageMask = wc ? &wait_stages[w_off] : NULL;
        si1[i].commandBufferCount = pSubmits[i].commandBufferInfoCount;
        si1[i].pCommandBuffers = pSubmits[i].commandBufferInfoCount ? &all_cmds[cmd_off] : NULL;
        si1[i].signalSemaphoreCount = sc;
        si1[i].pSignalSemaphores = sc ? &sig_sems[s_off] : NULL;

        if (has_timeline_val && dev->has_native_timeline_semaphore) {
            tsi[i].sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
            tsi[i].pNext = NULL;
            tsi[i].waitSemaphoreValueCount = wc;
            tsi[i].pWaitSemaphoreValues = wc ? &wait_vals[w_off] : NULL;
            tsi[i].signalSemaphoreValueCount = sc;
            tsi[i].pSignalSemaphoreValues = sc ? &sig_vals[s_off] : NULL;
            si1[i].pNext = &tsi[i];
        }

        w_off += wc;
        s_off += sc;
        cmd_off += pSubmits[i].commandBufferInfoCount;
    }

    atomic_fetch_add(&g_bifrost_telemetry.queue_submit2_translated, 1);
    VkResult res = dev->QueueSubmit(queue, submitCount, si1, effective_fence);

    free(sig_vals); free(sig_sems); free(wait_vals); free(wait_stages); free(wait_sems); free(tsi); free(si1);
    if (all_cmds != stack_all_cmds) free(all_cmds);
    return res;
}

/* VK_KHR_copy_commands2 -> Vulkan 1.1 copy/blit/resolve commands (+ BCn & Swapchain Blit interception!) */
void VKAPI_CALL bifrost_CmdCopyBuffer2KHR(VkCommandBuffer cmd, const VkCopyBufferInfo2* info) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(cmd);
    if (!dev || !info || info->regionCount == 0) return;

    VkBufferCopy stack_regs[32];
    VkBufferCopy* regs = (info->regionCount <= 32)
        ? stack_regs
        : (VkBufferCopy*)malloc(info->regionCount * sizeof(VkBufferCopy));
    if (!regs) return;

    for (uint32_t i = 0; i < info->regionCount; i++) {
        regs[i].srcOffset = info->pRegions[i].srcOffset;
        regs[i].dstOffset = info->pRegions[i].dstOffset;
        regs[i].size      = info->pRegions[i].size;
    }
    atomic_fetch_add(&g_bifrost_telemetry.copy2_commands_translated, 1);
    dev->CmdCopyBuffer(cmd, info->srcBuffer, info->dstBuffer, info->regionCount, regs);
    if (regs != stack_regs) free(regs);
}

void VKAPI_CALL bifrost_CmdCopyImage2KHR(VkCommandBuffer cmd, const VkCopyImageInfo2* info) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(cmd);
    if (!dev || !info || info->regionCount == 0) return;

    VkImageCopy stack_regs[32];
    VkImageCopy* regs = (info->regionCount <= 32)
        ? stack_regs
        : (VkImageCopy*)malloc(info->regionCount * sizeof(VkImageCopy));
    if (!regs) return;

    for (uint32_t i = 0; i < info->regionCount; i++) {
        regs[i].srcSubresource = info->pRegions[i].srcSubresource;
        regs[i].srcOffset      = info->pRegions[i].srcOffset;
        regs[i].dstSubresource = info->pRegions[i].dstSubresource;
        regs[i].dstOffset      = info->pRegions[i].dstOffset;
        regs[i].extent         = info->pRegions[i].extent;
    }
    atomic_fetch_add(&g_bifrost_telemetry.copy2_commands_translated, 1);
    dev->CmdCopyImage(cmd, info->srcImage, info->srcImageLayout, info->dstImage, info->dstImageLayout, info->regionCount, regs);
    if (regs != stack_regs) free(regs);
}

void VKAPI_CALL bifrost_CmdCopyBufferToImage2KHR(VkCommandBuffer cmd, const VkCopyBufferToImageInfo2* info) {
    BifrostCmdBufState* st = bifrost_get_cmdbuf_state(cmd);
    if (!st || !st->dev || !info || info->regionCount == 0) return;
    BifrostDeviceDispatch* dev = st->dev;

    VkBufferImageCopy stack_regs[32];
    VkBufferImageCopy* regs = (info->regionCount <= 32)
        ? stack_regs
        : (VkBufferImageCopy*)malloc(info->regionCount * sizeof(VkBufferImageCopy));
    if (!regs) return;

    for (uint32_t i = 0; i < info->regionCount; i++) {
        regs[i].bufferOffset      = info->pRegions[i].bufferOffset;
        regs[i].bufferRowLength   = info->pRegions[i].bufferRowLength;
        regs[i].bufferImageHeight = info->pRegions[i].bufferImageHeight;
        regs[i].imageSubresource  = info->pRegions[i].imageSubresource;
        regs[i].imageOffset       = info->pRegions[i].imageOffset;
        regs[i].imageExtent       = info->pRegions[i].imageExtent;
    }

    atomic_fetch_add(&g_bifrost_telemetry.copy2_commands_translated, 1);
    if (!(dev->is_mali && bifrost_bcn_intercept_copy_buffer_to_image(
            dev, st, info->srcBuffer, info->dstImage, info->dstImageLayout, info->regionCount, regs))) {
        dev->CmdCopyBufferToImage(cmd, info->srcBuffer, info->dstImage, info->dstImageLayout, info->regionCount, regs);
    }
    if (regs != stack_regs) free(regs);
}

void VKAPI_CALL bifrost_CmdCopyImageToBuffer2KHR(VkCommandBuffer cmd, const VkCopyImageToBufferInfo2* info) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(cmd);
    if (!dev || !info || info->regionCount == 0) return;

    VkBufferImageCopy stack_regs[32];
    VkBufferImageCopy* regs = (info->regionCount <= 32)
        ? stack_regs
        : (VkBufferImageCopy*)malloc(info->regionCount * sizeof(VkBufferImageCopy));
    if (!regs) return;

    for (uint32_t i = 0; i < info->regionCount; i++) {
        regs[i].bufferOffset      = info->pRegions[i].bufferOffset;
        regs[i].bufferRowLength   = info->pRegions[i].bufferRowLength;
        regs[i].bufferImageHeight = info->pRegions[i].bufferImageHeight;
        regs[i].imageSubresource  = info->pRegions[i].imageSubresource;
        regs[i].imageOffset       = info->pRegions[i].imageOffset;
        regs[i].imageExtent       = info->pRegions[i].imageExtent;
    }

    atomic_fetch_add(&g_bifrost_telemetry.copy2_commands_translated, 1);
    dev->CmdCopyImageToBuffer(cmd, info->srcImage, info->srcImageLayout, info->dstBuffer, info->regionCount, regs);
    if (regs != stack_regs) free(regs);
}

void VKAPI_CALL bifrost_CmdBlitImage2KHR(VkCommandBuffer cmd, const VkBlitImageInfo2* info) {
    BifrostCmdBufState* st = bifrost_get_cmdbuf_state(cmd);
    if (!st || !st->dev || !info || info->regionCount == 0) return;
    BifrostDeviceDispatch* dev = st->dev;

    VkImageBlit stack_regs[32];
    VkImageBlit* regs = (info->regionCount <= 32)
        ? stack_regs
        : (VkImageBlit*)malloc(info->regionCount * sizeof(VkImageBlit));
    if (!regs) return;

    for (uint32_t i = 0; i < info->regionCount; i++) {
        regs[i].srcSubresource = info->pRegions[i].srcSubresource;
        regs[i].srcOffsets[0]  = info->pRegions[i].srcOffsets[0];
        regs[i].srcOffsets[1]  = info->pRegions[i].srcOffsets[1];
        regs[i].dstSubresource = info->pRegions[i].dstSubresource;
        regs[i].dstOffsets[0]  = info->pRegions[i].dstOffsets[0];
        regs[i].dstOffsets[1]  = info->pRegions[i].dstOffsets[1];
    }

    atomic_fetch_add(&g_bifrost_telemetry.copy2_commands_translated, 1);
    if (!(dev->is_mali && bifrost_tbdr_intercept_swapchain_blit(
            dev, st, info->srcImage, info->srcImageLayout, info->dstImage, info->dstImageLayout,
            info->regionCount, regs, info->filter))) {
        dev->CmdBlitImage(cmd, info->srcImage, info->srcImageLayout, info->dstImage, info->dstImageLayout,
            info->regionCount, regs, info->filter);
    }
    if (regs != stack_regs) free(regs);
}

void VKAPI_CALL bifrost_CmdResolveImage2KHR(VkCommandBuffer cmd, const VkResolveImageInfo2* info) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(cmd);
    if (!dev || !dev->CmdResolveImage || !info || info->regionCount == 0) return;

    VkImageResolve stack_regs[16];
    VkImageResolve* regs = (info->regionCount <= 16)
        ? stack_regs
        : (VkImageResolve*)malloc(info->regionCount * sizeof(VkImageResolve));
    if (!regs) return;

    for (uint32_t i = 0; i < info->regionCount; i++) {
        regs[i].srcSubresource = info->pRegions[i].srcSubresource;
        regs[i].srcOffset      = info->pRegions[i].srcOffset;
        regs[i].dstSubresource = info->pRegions[i].dstSubresource;
        regs[i].dstOffset      = info->pRegions[i].dstOffset;
        regs[i].extent         = info->pRegions[i].extent;
    }

    atomic_fetch_add(&g_bifrost_telemetry.copy2_commands_translated, 1);
    dev->CmdResolveImage(cmd, info->srcImage, info->srcImageLayout, info->dstImage, info->dstImageLayout, info->regionCount, regs);
    if (regs != stack_regs) free(regs);
}
