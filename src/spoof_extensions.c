#include "../include/bifrost/bifrost.h"

#include <stdlib.h>
#include <string.h>

/* Extensions advertised by Bifröst when missing from stock ARM Mali Vulkan 1.1 drivers (e.g. Helio G99 r32p0) */
static const VkExtensionProperties kEmulatedExtensions[] = {
    { "VK_KHR_synchronization2", 1 },
    { "VK_KHR_copy_commands2",   1 },
    { "VK_EXT_robustness2",      1 },
    { "VK_EXT_depth_clip_enable", 1 },
    { "VK_EXT_custom_border_color", 12 },
    { "VK_KHR_format_feature_flags2", 2 }
};

bool bifrost_is_bcn_format(VkFormat fmt) {
    return (fmt >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && fmt <= VK_FORMAT_BC7_SRGB_BLOCK);
}

uint32_t bifrost_bcn_block_bytes(VkFormat src_fmt) {
    switch (src_fmt) {
        case VK_FORMAT_BC1_RGB_UNORM_BLOCK:
        case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
        case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
        case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
        case VK_FORMAT_BC4_UNORM_BLOCK:
        case VK_FORMAT_BC4_SNORM_BLOCK:
            return 8U;
        default:
            return 16U;
    }
}

VkFormat bifrost_target_format_for_bcn(VkFormat src_fmt, BifrostBcnMode mode) {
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
            return use_etc2 ? VK_FORMAT_EAC_R11_SNORM_BLOCK : VK_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_BC5_UNORM_BLOCK:
            return use_etc2 ? VK_FORMAT_EAC_R11G11_UNORM_BLOCK : VK_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_BC5_SNORM_BLOCK:
            return use_etc2 ? VK_FORMAT_EAC_R11G11_SNORM_BLOCK : VK_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_BC6H_UFLOAT_BLOCK:
        case VK_FORMAT_BC6H_SFLOAT_BLOCK:
        case VK_FORMAT_BC7_UNORM_BLOCK:
            return VK_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_BC7_SRGB_BLOCK:
            return VK_FORMAT_R8G8B8A8_SRGB;
        default:
            return src_fmt;
    }
}

void bifrost_spoof_features(VkPhysicalDeviceFeatures* feats) {
    if (!feats || !g_bifrost_cfg.enable_feature_spoof) return;
    if (g_bifrost_cfg.bcn_mode != BIFROST_BCN_DISABLED) {
        feats->textureCompressionBC = VK_TRUE;
    }
    feats->fillModeNonSolid = VK_TRUE;
    feats->dualSrcBlend     = VK_TRUE;
    feats->logicOp          = VK_TRUE;
    feats->depthClamp       = VK_TRUE;
}

void bifrost_spoof_features2(VkPhysicalDeviceFeatures2* feats2) {
    if (!feats2) return;
    bifrost_spoof_features(&feats2->features);
    if (!g_bifrost_cfg.enable_feature_spoof) return;

    for (VkBaseOutStructure* cur = (VkBaseOutStructure*)feats2->pNext; cur != NULL; cur = cur->pNext) {
        if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES) {
            ((VkPhysicalDeviceSynchronization2Features*)cur)->synchronization2 = VK_TRUE;
        } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT) {
            VkPhysicalDeviceRobustness2FeaturesEXT* r2 = (VkPhysicalDeviceRobustness2FeaturesEXT*)cur;
            r2->robustBufferAccess2 = VK_TRUE;
            r2->robustImageAccess2  = VK_TRUE;
        } else if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT) {
            ((VkPhysicalDeviceDepthClipEnableFeaturesEXT*)cur)->depthClipEnable = VK_TRUE;
        }
    }
}

void bifrost_spoof_format_props(VkFormat format, VkFormatProperties* props) {
    if (!props || !bifrost_is_bcn_format(format)) return;
    if (g_bifrost_cfg.bcn_mode == BIFROST_BCN_DISABLED) return;

    if (props->optimalTilingFeatures == 0) {
        props->optimalTilingFeatures =
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
            VK_FORMAT_FEATURE_BLIT_SRC_BIT |
            VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
            VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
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
    if (g_bifrost_cfg.enable_feature_spoof) {
        size_t emu_n = sizeof(kEmulatedExtensions) / sizeof(kEmulatedExtensions[0]);
        for (size_t i = 0; i < emu_n; i++) {
            if (!has_ext_in_list(native_exts, native_count, kEmulatedExtensions[i].extensionName)) {
                native_exts[total++] = kEmulatedExtensions[i];
            }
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
    if (!dev->is_mali || !g_bifrost_cfg.enable_feature_spoof || count == 0) {
        return dev->CreateGraphicsPipelines(dev->device, cache, count, infos, alloc, pipelines);
    }

    bool needs_patch = false;
    for (uint32_t i = 0; i < count; i++) {
        if (infos[i].pRasterizationState &&
            !dev->native_features.fillModeNonSolid &&
            infos[i].pRasterizationState->polygonMode != VK_POLYGON_MODE_FILL) {
            needs_patch = true;
        }
        if (infos[i].pColorBlendState) {
            if (!dev->native_features.logicOp && infos[i].pColorBlendState->logicOpEnable) {
                needs_patch = true;
            }
            if (!dev->native_features.dualSrcBlend) {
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

    for (uint32_t i = 0; i < count; i++) {
        cloned[i] = infos[i];
        if (infos[i].pRasterizationState &&
            !dev->native_features.fillModeNonSolid &&
            infos[i].pRasterizationState->polygonMode != VK_POLYGON_MODE_FILL) {
            rasts[i] = *infos[i].pRasterizationState;
            rasts[i].polygonMode = VK_POLYGON_MODE_FILL;
            cloned[i].pRasterizationState = &rasts[i];
            atomic_fetch_add(&g_bifrost_telemetry.pipelines_wireframe_sanitized, 1);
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

static VkFlags clamp_stage_mask64(VkFlags64 mask64) {
    VkFlags lo = (VkFlags)(mask64 & 0x1FFFFULL);
    if (lo == 0) return VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    return lo;
}

static VkFlags clamp_access_mask64(VkFlags64 access64) {
    return (VkFlags)(access64 & 0x1FFFFULL);
}

/* VK_KHR_synchronization2 -> Vulkan 1.1 vkCmdPipelineBarrier */
void VKAPI_CALL bifrost_CmdPipelineBarrier2KHR(VkCommandBuffer cmd, const VkDependencyInfo* dep) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(cmd);
    if (!dev || !dep) return;

    VkFlags src_stages = 0;
    VkFlags dst_stages = 0;

    VkMemoryBarrier stack_mb[8];
    VkBufferMemoryBarrier stack_bb[16];
    VkImageMemoryBarrier stack_ib[16];

    uint32_t mb_cnt = (dep->memoryBarrierCount <= 8) ? dep->memoryBarrierCount : 8;
    uint32_t bb_cnt = (dep->bufferMemoryBarrierCount <= 16) ? dep->bufferMemoryBarrierCount : 16;
    uint32_t ib_cnt = (dep->imageMemoryBarrierCount <= 16) ? dep->imageMemoryBarrierCount : 16;

    for (uint32_t i = 0; i < mb_cnt; i++) {
        src_stages |= clamp_stage_mask64(dep->pMemoryBarriers[i].srcStageMask);
        dst_stages |= clamp_stage_mask64(dep->pMemoryBarriers[i].dstStageMask);
        stack_mb[i].sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        stack_mb[i].pNext = NULL;
        stack_mb[i].srcAccessMask = clamp_access_mask64(dep->pMemoryBarriers[i].srcAccessMask);
        stack_mb[i].dstAccessMask = clamp_access_mask64(dep->pMemoryBarriers[i].dstAccessMask);
    }
    for (uint32_t i = 0; i < bb_cnt; i++) {
        src_stages |= clamp_stage_mask64(dep->pBufferMemoryBarriers[i].srcStageMask);
        dst_stages |= clamp_stage_mask64(dep->pBufferMemoryBarriers[i].dstStageMask);
        stack_bb[i].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        stack_bb[i].pNext = NULL;
        stack_bb[i].srcAccessMask = clamp_access_mask64(dep->pBufferMemoryBarriers[i].srcAccessMask);
        stack_bb[i].dstAccessMask = clamp_access_mask64(dep->pBufferMemoryBarriers[i].dstAccessMask);
        stack_bb[i].srcQueueFamilyIndex = dep->pBufferMemoryBarriers[i].srcQueueFamilyIndex;
        stack_bb[i].dstQueueFamilyIndex = dep->pBufferMemoryBarriers[i].dstQueueFamilyIndex;
        stack_bb[i].buffer = dep->pBufferMemoryBarriers[i].buffer;
        stack_bb[i].offset = dep->pBufferMemoryBarriers[i].offset;
        stack_bb[i].size   = dep->pBufferMemoryBarriers[i].size;
    }
    for (uint32_t i = 0; i < ib_cnt; i++) {
        src_stages |= clamp_stage_mask64(dep->pImageMemoryBarriers[i].srcStageMask);
        dst_stages |= clamp_stage_mask64(dep->pImageMemoryBarriers[i].dstStageMask);
        stack_ib[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        stack_ib[i].pNext = NULL;
        stack_ib[i].srcAccessMask = clamp_access_mask64(dep->pImageMemoryBarriers[i].srcAccessMask);
        stack_ib[i].dstAccessMask = clamp_access_mask64(dep->pImageMemoryBarriers[i].dstAccessMask);
        stack_ib[i].oldLayout = dep->pImageMemoryBarriers[i].oldLayout;
        stack_ib[i].newLayout = dep->pImageMemoryBarriers[i].newLayout;
        stack_ib[i].srcQueueFamilyIndex = dep->pImageMemoryBarriers[i].srcQueueFamilyIndex;
        stack_ib[i].dstQueueFamilyIndex = dep->pImageMemoryBarriers[i].dstQueueFamilyIndex;
        stack_ib[i].image = dep->pImageMemoryBarriers[i].image;
        stack_ib[i].subresourceRange = dep->pImageMemoryBarriers[i].subresourceRange;
    }

    if (src_stages == 0) src_stages = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    if (dst_stages == 0) dst_stages = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;

    atomic_fetch_add(&g_bifrost_telemetry.sync2_barriers_translated, 1);
    dev->CmdPipelineBarrier(
        cmd, src_stages, dst_stages, dep->dependencyFlags,
        mb_cnt, stack_mb, bb_cnt, stack_bb, ib_cnt, stack_ib);
}

/* VK_KHR_copy_commands2 -> Vulkan 1.1 copy commands (+ BCn interception!) */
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

void VKAPI_CALL bifrost_CmdCopyBufferToImage2KHR(VkCommandBuffer cmd, const VkCopyBufferToImageInfo2* info) {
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
    if (!bifrost_bcn_intercept_copy_buffer_to_image(
            dev, cmd, info->srcBuffer, info->dstImage, info->dstImageLayout, info->regionCount, regs)) {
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
