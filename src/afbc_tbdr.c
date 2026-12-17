#include "../include/bifrost/bifrost.h"
#include "../shaders/generated/bifrost_shaders_spv.h"

#include <stdlib.h>
#include <string.h>

#define TBDR_MAX_BLIT_FORMATS    8
#define TBDR_MAX_CACHED_TARGETS  32
#define TBDR_MAX_CACHED_SOURCES  64
#define TBDR_BLIT_DESC_RING_SIZE 128

typedef struct TbdrImageInfo {
    VkImage image;
    VkFormat format;
    VkExtent3D extent;
    VkFlags orig_usage;
    VkFlags actual_usage;
    bool is_transient;
    bool is_swapchain;
    bool stripped_storage;
    VkSwapchainKHR swapchain;
} TbdrImageInfo;

typedef struct TbdrBlitFormatPipe {
    bool active;
    VkFormat dst_format;
    VkImageLayout final_layout;
    uint32_t load_op;
    VkRenderPass render_pass;
    VkPipeline pipeline;
} TbdrBlitFormatPipe;

typedef struct TbdrBlitTargetCache {
    bool active;
    VkImage dst_image;
    VkSwapchainKHR swapchain;
    VkFormat format;
    VkExtent2D extent;
    VkRenderPass render_pass;
    VkImageView view;
    VkFramebuffer fb;
} TbdrBlitTargetCache;

typedef struct TbdrBlitSourceCache {
    bool active;
    VkImage src_image;
    VkFormat format;
    uint32_t mip;
    uint32_t layer;
    VkImageView view;
    uint64_t last_tick;
} TbdrBlitSourceCache;

typedef struct BifrostTbdrContext {
    pthread_mutex_t lock;
    BifrostHandleMap image_map;
    BifrostHandleMap mem_type_map; /* VkDeviceMemory -> (uintptr_t)(memTypeIndex + 1) */

    bool blit_base_ready;
    VkShaderModule vert_mod;
    VkShaderModule frag_mod;
    VkSampler sampler_nearest;
    VkSampler sampler_linear;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout pipe_layout;
    VkDescriptorPool desc_pool;
    VkDescriptorSet desc_ring[TBDR_BLIT_DESC_RING_SIZE];
    uint32_t desc_cursor;
    uint64_t tick;

    TbdrBlitFormatPipe fmt_pipes[TBDR_MAX_BLIT_FORMATS];
    TbdrBlitTargetCache targets[TBDR_MAX_CACHED_TARGETS];
    TbdrBlitSourceCache sources[TBDR_MAX_CACHED_SOURCES];
} BifrostTbdrContext;

static bool has_format_list_pnext(const void* pNext) {
    for (const VkBaseInStructure* cur = (const VkBaseInStructure*)pNext; cur != NULL; cur = cur->pNext) {
        if (cur->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO) return true;
    }
    return false;
}

static bool has_view_usage_pnext(const void* pNext) {
    for (const VkBaseInStructure* cur = (const VkBaseInStructure*)pNext; cur != NULL; cur = cur->pNext) {
        if (cur->sType == VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO) return true;
    }
    return false;
}

static bool get_srgb_pair(VkFormat fmt, VkFormat out_pair[2]) {
    switch (fmt) {
        case VK_FORMAT_R8G8B8A8_UNORM:
        case VK_FORMAT_R8G8B8A8_SRGB:
            out_pair[0] = VK_FORMAT_R8G8B8A8_UNORM;
            out_pair[1] = VK_FORMAT_R8G8B8A8_SRGB;
            return true;
        case VK_FORMAT_B8G8R8A8_UNORM:
        case VK_FORMAT_B8G8R8A8_SRGB:
            out_pair[0] = VK_FORMAT_B8G8R8A8_UNORM;
            out_pair[1] = VK_FORMAT_B8G8R8A8_SRGB;
            return true;
        case VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK:
        case VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK:
            out_pair[0] = VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;
            out_pair[1] = VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK;
            return true;
        case VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK:
        case VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK:
            out_pair[0] = VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK;
            out_pair[1] = VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK;
            return true;
        case VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK:
        case VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK:
            out_pair[0] = VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
            out_pair[1] = VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK;
            return true;
        default:
            return false;
    }
}

static bool is_srgb_view_format(VkFormat fmt) {
    return (fmt == VK_FORMAT_R8G8B8A8_SRGB ||
            fmt == VK_FORMAT_B8G8R8A8_SRGB ||
            fmt == VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK ||
            fmt == VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK ||
            fmt == VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK);
}

VkResult bifrost_tbdr_init_device(BifrostDeviceDispatch* dev) {
    BifrostTbdrContext* ctx = (BifrostTbdrContext*)calloc(1, sizeof(BifrostTbdrContext));
    if (!ctx) return VK_ERROR_OUT_OF_HOST_MEMORY;
    pthread_mutex_init(&ctx->lock, NULL);
    bifrost_map_init(&ctx->image_map, 256);
    bifrost_map_init(&ctx->mem_type_map, 256);
    dev->tbdr_ctx = ctx;
    return VK_SUCCESS;
}

void bifrost_tbdr_destroy_device(BifrostDeviceDispatch* dev) {
    BifrostTbdrContext* ctx = dev ? dev->tbdr_ctx : NULL;
    if (!ctx) return;

    pthread_mutex_lock(&ctx->lock);
    for (int i = 0; i < TBDR_MAX_CACHED_SOURCES; i++) {
        if (ctx->sources[i].active && ctx->sources[i].view) {
            dev->DestroyImageView(dev->device, ctx->sources[i].view, NULL);
        }
    }
    for (int i = 0; i < TBDR_MAX_CACHED_TARGETS; i++) {
        if (ctx->targets[i].active) {
            if (ctx->targets[i].fb) dev->DestroyFramebuffer(dev->device, ctx->targets[i].fb, NULL);
            if (ctx->targets[i].view) dev->DestroyImageView(dev->device, ctx->targets[i].view, NULL);
        }
    }
    for (int i = 0; i < TBDR_MAX_BLIT_FORMATS; i++) {
        if (ctx->fmt_pipes[i].active) {
            if (ctx->fmt_pipes[i].pipeline) dev->DestroyPipeline(dev->device, ctx->fmt_pipes[i].pipeline, NULL);
            if (ctx->fmt_pipes[i].render_pass) dev->DestroyRenderPass(dev->device, ctx->fmt_pipes[i].render_pass, NULL);
        }
    }
    if (ctx->blit_base_ready) {
        if (ctx->desc_pool) dev->DestroyDescriptorPool(dev->device, ctx->desc_pool, NULL);
        if (ctx->pipe_layout) dev->DestroyPipelineLayout(dev->device, ctx->pipe_layout, NULL);
        if (ctx->dsl) dev->DestroyDescriptorSetLayout(dev->device, ctx->dsl, NULL);
        if (ctx->sampler_linear) dev->DestroySampler(dev->device, ctx->sampler_linear, NULL);
        if (ctx->sampler_nearest) dev->DestroySampler(dev->device, ctx->sampler_nearest, NULL);
        if (ctx->frag_mod) dev->DestroyShaderModule(dev->device, ctx->frag_mod, NULL);
        if (ctx->vert_mod) dev->DestroyShaderModule(dev->device, ctx->vert_mod, NULL);
    }

    bifrost_map_destroy(&ctx->image_map, free);
    bifrost_map_destroy(&ctx->mem_type_map, NULL);
    pthread_mutex_unlock(&ctx->lock);
    pthread_mutex_destroy(&ctx->lock);
    free(ctx);
    dev->tbdr_ctx = NULL;
}

VkResult bifrost_afbc_create_image(
    BifrostDeviceDispatch* dev,
    const VkImageCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkImage* pImage) {
    if (!pCreateInfo || !pImage) return VK_ERROR_INITIALIZATION_FAILED;

    VkImageCreateInfo mod = *pCreateInfo;
    VkFormat orig_fmt = pCreateInfo->format;
    bool was_bcn = false;
    bool stripped_storage = false;

    VkImageFormatListCreateInfo fmt_list_ci;
    VkFormat pair_formats[2];

    /* 1. Intercept BC1..BC7 textures and rewrite to native Mali ETC2/EAC (1:1), RGB9E5/RGBA16F, or RGBA8 */
    if (dev->is_mali && bifrost_is_bcn_format(orig_fmt) && g_bifrost_cfg.bcn_mode != BIFROST_BCN_DISABLED) {
        VkFormat target_fmt = bifrost_target_format_for_bcn_ex(dev, orig_fmt, g_bifrost_cfg.bcn_mode, pCreateInfo->flags);
        mod.format = target_fmt;
        mod.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        mod.flags &= ~VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;

        /* Preserve MUTABLE_FORMAT_BIT + inject FormatList on UNORM/SRGB BCn textures so DXVK/Unity typeless sRGB views work! */
        if ((mod.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) != 0) {
            if (get_srgb_pair(target_fmt, pair_formats)) {
                if (dev->has_native_image_format_list && !has_format_list_pnext(mod.pNext)) {
                    memset(&fmt_list_ci, 0, sizeof(fmt_list_ci));
                    fmt_list_ci.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO;
                    fmt_list_ci.pNext = mod.pNext;
                    fmt_list_ci.viewFormatCount = 2;
                    fmt_list_ci.pViewFormats = pair_formats;
                    mod.pNext = &fmt_list_ci;
                }
            } else {
                mod.flags &= ~VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
            }
        }

        /* Compressed ETC2/EAC, RGB9E5, or SRGB targets cannot carry STORAGE_BIT */
        if (target_fmt != VK_FORMAT_R8G8B8A8_UNORM &&
            target_fmt != VK_FORMAT_R8G8B8A8_SNORM &&
            target_fmt != VK_FORMAT_R16G16B16A16_SFLOAT) {
            mod.usage &= ~VK_IMAGE_USAGE_STORAGE_BIT;
        }
        was_bcn = true;
    }

    /* 2. Mali AFBC Restorer on Color Attachments / Render Targets */
    if (dev->is_mali && g_bifrost_cfg.enable_afbc_guard && !was_bcn &&
        mod.tiling == VK_IMAGE_TILING_OPTIMAL &&
        (mod.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0) {

        bool has_pair = get_srgb_pair(mod.format, pair_formats);
        if ((mod.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) != 0 && has_pair) {
            if ((mod.usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0) {
                if (g_bifrost_cfg.enable_afbc_strip_storage) {
                    mod.usage &= ~VK_IMAGE_USAGE_STORAGE_BIT;
                    stripped_storage = true;
                    atomic_fetch_add(&g_bifrost_telemetry.afbc_storage_bit_stripped, 1);
                } else {
                    /* Keep STORAGE_BIT for UAV compute shaders while allowing SRGB non-storage views via EXTENDED_USAGE */
                    mod.flags |= VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
                }
            }
            if (dev->has_native_image_format_list && !has_format_list_pnext(mod.pNext)) {
                memset(&fmt_list_ci, 0, sizeof(fmt_list_ci));
                fmt_list_ci.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO;
                fmt_list_ci.pNext = mod.pNext;
                fmt_list_ci.viewFormatCount = 2;
                fmt_list_ci.pViewFormats = pair_formats;
                mod.pNext = &fmt_list_ci;
                atomic_fetch_add(&g_bifrost_telemetry.afbc_format_list_injected, 1);
            }
        }
    }

    VkResult res = dev->CreateImage(dev->device, &mod, pAllocator, pImage);
    if (res != VK_SUCCESS) return res;

    if (was_bcn) {
        bifrost_bcn_register_image(dev, *pImage, orig_fmt, mod.format, mod.flags, mod.extent, mod.mipLevels, mod.arrayLayers);
        atomic_fetch_add(&g_bifrost_telemetry.bcn_images_created, 1);

        /* Calculate VRAM saved vs naive uncompressed expansion across mip/layer/depth volume */
        uint64_t slices = (uint64_t)((mod.extent.depth > 1U) ? mod.extent.depth : mod.arrayLayers);
        uint64_t pixels = (uint64_t)mod.extent.width * (uint64_t)mod.extent.height * slices;
        bool is_bc6 = (orig_fmt == VK_FORMAT_BC6H_UFLOAT_BLOCK || orig_fmt == VK_FORMAT_BC6H_SFLOAT_BLOCK);
        uint64_t baseline_bytes = pixels * (is_bc6 ? 8ULL : 4ULL);
        uint64_t actual_bytes = baseline_bytes;

        if (mod.format >= VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK && mod.format <= VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK) {
            actual_bytes = pixels / 2ULL; /* 4 bpp -> 8x smaller than RGBA8 */
        } else if (mod.format == VK_FORMAT_EAC_R11_UNORM_BLOCK || mod.format == VK_FORMAT_EAC_R11_SNORM_BLOCK) {
            actual_bytes = pixels / 2ULL; /* 4 bpp */
        } else if (mod.format >= VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK && mod.format <= VK_FORMAT_EAC_R11G11_SNORM_BLOCK) {
            actual_bytes = pixels * 1ULL; /* 8 bpp -> 4x smaller than RGBA8 */
        } else if (mod.format == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32) {
            actual_bytes = pixels * 4ULL; /* 32 bpp HDR -> 2x smaller than 64-bpp RGBA16F */
        }
        if (baseline_bytes > actual_bytes) {
            atomic_fetch_add(&g_bifrost_telemetry.bcn_vram_saved_bytes, baseline_bytes - actual_bytes);
        }
    }

    if (dev->is_mali && dev->tbdr_ctx) {
        bool is_transient = g_bifrost_cfg.enable_lazy_transient_depth &&
            (mod.usage & VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT) != 0 &&
            (mod.usage & ~(VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT |
                           VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                           VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                           VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT)) == 0;

        TbdrImageInfo* ti = (TbdrImageInfo*)calloc(1, sizeof(TbdrImageInfo));
        if (ti) {
            ti->image = *pImage;
            ti->format = mod.format;
            ti->extent = mod.extent;
            ti->orig_usage = pCreateInfo->usage;
            ti->actual_usage = mod.usage;
            ti->is_transient = is_transient;
            ti->stripped_storage = stripped_storage;
            void* old_v = NULL;
            if (!bifrost_map_set(&dev->tbdr_ctx->image_map, bifrost_ptr_key(*pImage), ti, &old_v)) {
                free(ti);
            } else {
                free(old_v);
            }
        }
    }

    return VK_SUCCESS;
}

void bifrost_tbdr_on_destroy_image(BifrostDeviceDispatch* dev, VkImage image) {
    if (!dev || !dev->tbdr_ctx || !image) return;
    BifrostTbdrContext* ctx = dev->tbdr_ctx;

    void* removed = bifrost_map_remove(&ctx->image_map, bifrost_ptr_key(image));
    free(removed);

    pthread_mutex_lock(&ctx->lock);
    for (int i = 0; i < TBDR_MAX_CACHED_SOURCES; i++) {
        if (ctx->sources[i].active && ctx->sources[i].src_image == image) {
            if (ctx->sources[i].view) dev->DestroyImageView(dev->device, ctx->sources[i].view, NULL);
            memset(&ctx->sources[i], 0, sizeof(ctx->sources[i]));
        }
    }
    for (int i = 0; i < TBDR_MAX_CACHED_TARGETS; i++) {
        if (ctx->targets[i].active && ctx->targets[i].dst_image == image) {
            if (ctx->targets[i].fb) dev->DestroyFramebuffer(dev->device, ctx->targets[i].fb, NULL);
            if (ctx->targets[i].view) dev->DestroyImageView(dev->device, ctx->targets[i].view, NULL);
            memset(&ctx->targets[i], 0, sizeof(ctx->targets[i]));
        }
    }
    pthread_mutex_unlock(&ctx->lock);
}

VkResult bifrost_afbc_create_image_view(
    BifrostDeviceDispatch* dev,
    const VkImageViewCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkImageView* pView) {
    if (!pCreateInfo || !pView) return VK_ERROR_INITIALIZATION_FAILED;

    VkImageViewCreateInfo mod = *pCreateInfo;
    VkFormat orig_fmt = VK_FORMAT_UNDEFINED, actual_fmt = VK_FORMAT_UNDEFINED;

    if (dev->is_mali && bifrost_bcn_lookup_image(dev, pCreateInfo->image, &orig_fmt, &actual_fmt)) {
        if (bifrost_is_bcn_format(mod.format)) {
            bool want_srgb = bifrost_is_bcn_srgb_format(mod.format);
            VkFormat pair[2];
            if (get_srgb_pair(actual_fmt, pair)) {
                mod.format = want_srgb ? pair[1] : pair[0];
            } else {
                mod.format = actual_fmt;
            }
        } else {
            mod.format = actual_fmt;
        }
    }

    /* Inject VkImageViewUsageCreateInfo when creating an SRGB view on a mutable color image retaining STORAGE_BIT */
    VkImageViewUsageCreateInfo view_usage_ci;
    if (dev->is_mali && dev->tbdr_ctx) {
        TbdrImageInfo* ti = (TbdrImageInfo*)bifrost_map_get(&dev->tbdr_ctx->image_map, bifrost_ptr_key(pCreateInfo->image));
        if (ti && is_srgb_view_format(mod.format) &&
            (ti->actual_usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0 &&
            !has_view_usage_pnext(mod.pNext)) {
            memset(&view_usage_ci, 0, sizeof(view_usage_ci));
            view_usage_ci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO;
            view_usage_ci.pNext = mod.pNext;
            view_usage_ci.usage = ti->actual_usage & ~VK_IMAGE_USAGE_STORAGE_BIT;
            mod.pNext = &view_usage_ci;
        }
    }

    return dev->CreateImageView(dev->device, &mod, pAllocator, pView);
}

/* Guides allocators (VMA, DXVK, SDL3, Unity) to select ARM Mali's LAZILY_ALLOCATED Tile-SRAM heap! */
void bifrost_tbdr_filter_image_mem_reqs(
    BifrostDeviceDispatch* dev,
    VkImage image,
    VkMemoryRequirements* pMemoryRequirements) {
    if (!dev || !dev->tbdr_ctx || !image || !pMemoryRequirements) return;
    if (!g_bifrost_cfg.enable_lazy_transient_depth || dev->lazy_memory_type_mask == 0) return;

    TbdrImageInfo* ti = (TbdrImageInfo*)bifrost_map_get(&dev->tbdr_ctx->image_map, bifrost_ptr_key(image));
    if (ti && ti->is_transient) {
        uint32_t lazy_candidates = pMemoryRequirements->memoryTypeBits & dev->lazy_memory_type_mask;
        if (lazy_candidates != 0U) {
            pMemoryRequirements->memoryTypeBits = lazy_candidates;
        }
    }
}

VkResult bifrost_tbdr_allocate_memory(
    BifrostDeviceDispatch* dev,
    const VkMemoryAllocateInfo* pAllocateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkDeviceMemory* pMemory) {
    uint32_t chosen_type = pAllocateInfo->memoryTypeIndex;
    VkResult res = dev->AllocateMemory(dev->device, pAllocateInfo, pAllocator, pMemory);

    /* Graceful fallback to standard DEVICE_LOCAL DRAM if LAZILY_ALLOCATED Tile-SRAM heap ever runs out */
    if (res == VK_ERROR_OUT_OF_DEVICE_MEMORY &&
        dev->is_mali &&
        chosen_type < dev->mem_props.memoryTypeCount &&
        (dev->mem_props.memoryTypes[chosen_type].propertyFlags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) != 0) {
        for (uint32_t i = 0; i < dev->mem_props.memoryTypeCount; i++) {
            VkFlags pf = dev->mem_props.memoryTypes[i].propertyFlags;
            if ((pf & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0 &&
                (pf & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) == 0) {
                VkMemoryAllocateInfo fallback = *pAllocateInfo;
                fallback.memoryTypeIndex = i;
                res = dev->AllocateMemory(dev->device, &fallback, pAllocator, pMemory);
                if (res == VK_SUCCESS) {
                    chosen_type = i;
                    break;
                }
            }
        }
    }

    if (res == VK_SUCCESS && dev->is_mali && dev->tbdr_ctx && *pMemory) {
        bifrost_map_set(&dev->tbdr_ctx->mem_type_map, bifrost_ptr_key(*pMemory),
            (void*)(uintptr_t)(chosen_type + 1U), NULL);
    }
    return res;
}

VkResult bifrost_tbdr_bind_image_memory(
    BifrostDeviceDispatch* dev,
    VkImage image,
    VkDeviceMemory memory,
    VkDeviceSize memoryOffset) {
    VkResult res = dev->BindImageMemory(dev->device, image, memory, memoryOffset);
    if (res == VK_SUCCESS && dev->is_mali && dev->tbdr_ctx) {
        TbdrImageInfo* ti = (TbdrImageInfo*)bifrost_map_get(&dev->tbdr_ctx->image_map, bifrost_ptr_key(image));
        uintptr_t enc_type = (uintptr_t)bifrost_map_get(&dev->tbdr_ctx->mem_type_map, bifrost_ptr_key(memory));
        if (ti && ti->is_transient && enc_type > 0) {
            uint32_t mem_idx = (uint32_t)(enc_type - 1U);
            if ((dev->lazy_memory_type_mask & (1U << mem_idx)) != 0U) {
                atomic_fetch_add(&g_bifrost_telemetry.transient_lazy_depth_bound, 1);
            }
        }
    }
    return res;
}

/* Mitigates mali-xclipse-swapchain-blit-black (SurfaceCapabilities-clamped 3-image FIFO + COLOR_ATTACHMENT usage) */
VkResult bifrost_tbdr_create_swapchain(
    BifrostDeviceDispatch* dev,
    const VkSwapchainCreateInfoKHR* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSwapchainKHR* pSwapchain) {
    if (!dev->CreateSwapchainKHR) return VK_ERROR_EXTENSION_NOT_PRESENT;
    if (!pCreateInfo || !pSwapchain) return VK_ERROR_INITIALIZATION_FAILED;

    VkSwapchainCreateInfoKHR mod = *pCreateInfo;
    if (dev->is_mali && g_bifrost_cfg.enable_swapchain_fifo_fix) {
        VkSurfaceCapabilitiesKHR caps;
        bool have_caps = false;
        memset(&caps, 0, sizeof(caps));
        if (pCreateInfo->surface != VK_NULL_HANDLE &&
            dev->instance_dispatch &&
            dev->instance_dispatch->GetPhysicalDeviceSurfaceCapabilitiesKHR) {
            if (dev->instance_dispatch->GetPhysicalDeviceSurfaceCapabilitiesKHR(
                    dev->physical_device, pCreateInfo->surface, &caps) == VK_SUCCESS) {
                have_caps = true;
            }
        }

        bool changed = false;
        if (mod.presentMode == VK_PRESENT_MODE_MAILBOX_KHR || mod.presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR) {
            mod.presentMode = VK_PRESENT_MODE_FIFO_KHR;
            changed = true;
        }
        uint32_t target_min = 3U;
        if (have_caps) {
            if (target_min < caps.minImageCount) target_min = caps.minImageCount;
            if (caps.maxImageCount > 0U && target_min > caps.maxImageCount) target_min = caps.maxImageCount;
        }
        if (mod.minImageCount < target_min) {
            mod.minImageCount = target_min;
            changed = true;
        }
        if (!have_caps || caps.supportedUsageFlags == 0U ||
            (caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0U) {
            mod.imageUsage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        }
        if (changed) {
            atomic_fetch_add(&g_bifrost_telemetry.swapchain_fifo_enforced, 1);
        }
    }

    VkResult res = dev->CreateSwapchainKHR(dev->device, &mod, pAllocator, pSwapchain);
    if (res == VK_SUCCESS && dev->is_mali) {
        bifrost_tbdr_register_swapchain_images(dev, *pSwapchain, mod.imageFormat, mod.imageExtent);
    }
    return res;
}

static bool remove_swapchain_imgs_pred(uint64_t key, void* value, void* user_data) {
    (void)key;
    TbdrImageInfo* ti = (TbdrImageInfo*)value;
    if (ti && ti->is_swapchain && ti->swapchain == (VkSwapchainKHR)user_data) {
        free(ti);
        return true;
    }
    return false;
}

void bifrost_tbdr_destroy_swapchain(
    BifrostDeviceDispatch* dev,
    VkSwapchainKHR swapchain,
    const VkAllocationCallbacks* pAllocator) {
    if (dev->is_mali && dev->tbdr_ctx && swapchain) {
        BifrostTbdrContext* ctx = dev->tbdr_ctx;
        bifrost_map_remove_if(&ctx->image_map, remove_swapchain_imgs_pred, swapchain);

        pthread_mutex_lock(&ctx->lock);
        for (int i = 0; i < TBDR_MAX_CACHED_TARGETS; i++) {
            if (ctx->targets[i].active && ctx->targets[i].swapchain == swapchain) {
                if (ctx->targets[i].fb) dev->DestroyFramebuffer(dev->device, ctx->targets[i].fb, NULL);
                if (ctx->targets[i].view) dev->DestroyImageView(dev->device, ctx->targets[i].view, NULL);
                memset(&ctx->targets[i], 0, sizeof(ctx->targets[i]));
            }
        }
        pthread_mutex_unlock(&ctx->lock);
    }
    if (dev->DestroySwapchainKHR) {
        dev->DestroySwapchainKHR(dev->device, swapchain, pAllocator);
    }
}

void bifrost_tbdr_register_swapchain_images(
    BifrostDeviceDispatch* dev,
    VkSwapchainKHR swapchain,
    VkFormat format,
    VkExtent2D extent) {
    if (!dev || !dev->tbdr_ctx || !dev->GetSwapchainImagesKHR) return;
    uint32_t cnt = 0;
    if (dev->GetSwapchainImagesKHR(dev->device, swapchain, &cnt, NULL) != VK_SUCCESS || cnt == 0) return;
    VkImage* imgs = (VkImage*)malloc(cnt * sizeof(VkImage));
    if (!imgs) return;

    if (dev->GetSwapchainImagesKHR(dev->device, swapchain, &cnt, imgs) == VK_SUCCESS) {
        for (uint32_t j = 0; j < cnt; j++) {
            TbdrImageInfo* ti = (TbdrImageInfo*)calloc(1, sizeof(TbdrImageInfo));
            if (!ti) continue;
            ti->image = imgs[j];
            ti->format = format;
            ti->extent.width = extent.width;
            ti->extent.height = extent.height;
            ti->extent.depth = 1U;
            ti->actual_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            ti->is_swapchain = true;
            ti->swapchain = swapchain;
            void* old_v = NULL;
            if (!bifrost_map_set(&dev->tbdr_ctx->image_map, bifrost_ptr_key(imgs[j]), ti, &old_v)) {
                free(ti);
            } else {
                free(old_v);
            }
        }
    }
    free(imgs);
}

bool bifrost_tbdr_is_swapchain_image(BifrostDeviceDispatch* dev, VkImage image) {
    if (!dev || !dev->tbdr_ctx || !image) return false;
    TbdrImageInfo* ti = (TbdrImageInfo*)bifrost_map_get(&dev->tbdr_ctx->image_map, bifrost_ptr_key(image));
    return (ti && ti->is_swapchain);
}

/* Real Fullscreen Triangle RenderPass Swapchain Blitter (`swapchain_blit.vert` + `swapchain_blit.frag`) */
static bool ensure_blit_base_locked(BifrostDeviceDispatch* dev, BifrostTbdrContext* ctx) {
    if (ctx->blit_base_ready) return true;

    VkShaderModuleCreateInfo vs_ci = {
        VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0,
        sizeof(kBifrostSpv_swapchain_blit_vert), kBifrostSpv_swapchain_blit_vert
    };
    VkShaderModuleCreateInfo fs_ci = {
        VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0,
        sizeof(kBifrostSpv_swapchain_blit_frag), kBifrostSpv_swapchain_blit_frag
    };
    if (dev->CreateShaderModule(dev->device, &vs_ci, NULL, &ctx->vert_mod) != VK_SUCCESS) return false;
    if (dev->CreateShaderModule(dev->device, &fs_ci, NULL, &ctx->frag_mod) != VK_SUCCESS) return false;

    VkSamplerCreateInfo sci;
    memset(&sci, 0, sizeof(sci));
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter = VK_FILTER_NEAREST;
    sci.minFilter = VK_FILTER_NEAREST;
    sci.addressModeU = 2U; /* CLAMP_TO_EDGE */
    sci.addressModeV = 2U;
    sci.addressModeW = 2U;
    if (dev->CreateSampler(dev->device, &sci, NULL, &ctx->sampler_nearest) != VK_SUCCESS) return false;

    sci.magFilter = VK_FILTER_LINEAR;
    sci.minFilter = VK_FILTER_LINEAR;
    if (dev->CreateSampler(dev->device, &sci, NULL, &ctx->sampler_linear) != VK_SUCCESS) return false;

    VkDescriptorSetLayoutBinding bind = {
        0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL
    };
    VkDescriptorSetLayoutCreateInfo dsl_ci = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &bind
    };
    if (dev->CreateDescriptorSetLayout(dev->device, &dsl_ci, NULL, &ctx->dsl) != VK_SUCCESS) return false;

    VkPushConstantRange pcr = { VK_SHADER_STAGE_VERTEX_BIT, 0, 16 };
    VkPipelineLayoutCreateInfo pl_ci = {
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &ctx->dsl, 1, &pcr
    };
    if (dev->CreatePipelineLayout(dev->device, &pl_ci, NULL, &ctx->pipe_layout) != VK_SUCCESS) return false;

    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, TBDR_BLIT_DESC_RING_SIZE };
    VkDescriptorPoolCreateInfo dp_ci = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, TBDR_BLIT_DESC_RING_SIZE, 1, &ps
    };
    if (dev->CreateDescriptorPool(dev->device, &dp_ci, NULL, &ctx->desc_pool) != VK_SUCCESS) return false;

    VkDescriptorSetLayout layouts[TBDR_BLIT_DESC_RING_SIZE];
    for (int i = 0; i < TBDR_BLIT_DESC_RING_SIZE; i++) layouts[i] = ctx->dsl;
    VkDescriptorSetAllocateInfo ds_ai = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, ctx->desc_pool, TBDR_BLIT_DESC_RING_SIZE, layouts
    };
    if (dev->AllocateDescriptorSets(dev->device, &ds_ai, ctx->desc_ring) != VK_SUCCESS) return false;

    ctx->blit_base_ready = true;
    return true;
}

static TbdrBlitFormatPipe* get_or_create_blit_pipe_locked(
    BifrostDeviceDispatch* dev,
    BifrostTbdrContext* ctx,
    VkFormat dst_fmt,
    VkImageLayout final_layout,
    uint32_t load_op) {
    for (int i = 0; i < TBDR_MAX_BLIT_FORMATS; i++) {
        if (ctx->fmt_pipes[i].active &&
            ctx->fmt_pipes[i].dst_format == dst_fmt &&
            ctx->fmt_pipes[i].final_layout == final_layout &&
            ctx->fmt_pipes[i].load_op == load_op) {
            return &ctx->fmt_pipes[i];
        }
    }

    int slot = -1;
    for (int i = 0; i < TBDR_MAX_BLIT_FORMATS; i++) {
        if (!ctx->fmt_pipes[i].active) { slot = i; break; }
    }
    if (slot < 0) return NULL;

    VkAttachmentDescription att = {
        0, dst_fmt, VK_SAMPLE_COUNT_1_BIT,
        load_op, VK_ATTACHMENT_STORE_OP_STORE,
        VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
        (load_op == VK_ATTACHMENT_LOAD_OP_LOAD) ? final_layout : VK_IMAGE_LAYOUT_UNDEFINED,
        final_layout
    };
    VkAttachmentReference color_ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription subpass = {
        0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &color_ref, NULL, NULL, 0, NULL
    };
    VkRenderPassCreateInfo rp_ci = {
        VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &att, 1, &subpass, 0, NULL
    };
    VkRenderPass rp = VK_NULL_HANDLE;
    if (dev->CreateRenderPass(dev->device, &rp_ci, NULL, &rp) != VK_SUCCESS) return NULL;

    VkPipelineShaderStageCreateInfo stages[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT,   ctx->vert_mod, "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, ctx->frag_mod, "main", NULL }
    };
    VkPipelineVertexInputStateCreateInfo vi = {
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL
    };
    VkPipelineInputAssemblyStateCreateInfo ia = {
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE
    };
    VkPipelineViewportStateCreateInfo vp = {
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL
    };
    VkPipelineRasterizationStateCreateInfo rs = {
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0,
        VK_FALSE, VK_FALSE, VK_POLYGON_MODE_FILL, 0U /* CULL_NONE */, 0U, VK_FALSE, 0.0f, 0.0f, 0.0f, 1.0f
    };
    VkPipelineMultisampleStateCreateInfo ms = {
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT, VK_FALSE, 0.0f, NULL, VK_FALSE, VK_FALSE
    };
    VkPipelineColorBlendAttachmentState cba = {
        VK_FALSE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 0U, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 0U, VK_COLOR_COMPONENT_ALL_BITS
    };
    VkPipelineColorBlendStateCreateInfo cb = {
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, 0U, 1, &cba, {0,0,0,0}
    };
    uint32_t dyn_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo ds = {
        VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn_states
    };

    VkGraphicsPipelineCreateInfo gp_ci = {
        VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, NULL, 0,
        2, stages, &vi, &ia, NULL, &vp, &rs, &ms, NULL, &cb, &ds,
        ctx->pipe_layout, rp, 0, VK_NULL_HANDLE, -1
    };
    VkPipeline pipe = VK_NULL_HANDLE;
    if (dev->CreateGraphicsPipelines(dev->device, VK_NULL_HANDLE, 1, &gp_ci, NULL, &pipe) != VK_SUCCESS) {
        dev->DestroyRenderPass(dev->device, rp, NULL);
        return NULL;
    }

    ctx->fmt_pipes[slot].active = true;
    ctx->fmt_pipes[slot].dst_format = dst_fmt;
    ctx->fmt_pipes[slot].final_layout = final_layout;
    ctx->fmt_pipes[slot].load_op = load_op;
    ctx->fmt_pipes[slot].render_pass = rp;
    ctx->fmt_pipes[slot].pipeline = pipe;
    return &ctx->fmt_pipes[slot];
}

static TbdrBlitTargetCache* get_or_create_target_fb_locked(
    BifrostDeviceDispatch* dev,
    BifrostTbdrContext* ctx,
    const TbdrImageInfo* dst_info,
    VkRenderPass rp) {
    for (int i = 0; i < TBDR_MAX_CACHED_TARGETS; i++) {
        if (ctx->targets[i].active &&
            ctx->targets[i].dst_image == dst_info->image &&
            ctx->targets[i].render_pass == rp) {
            return &ctx->targets[i];
        }
    }

    int slot = -1;
    for (int i = 0; i < TBDR_MAX_CACHED_TARGETS; i++) {
        if (!ctx->targets[i].active) { slot = i; break; }
    }
    if (slot < 0) return NULL;

    VkImageViewCreateInfo iv_ci = {
        VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0,
        dst_info->image, VK_IMAGE_VIEW_TYPE_2D, dst_info->format,
        {0, 0, 0, 0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };
    VkImageView view = VK_NULL_HANDLE;
    if (dev->CreateImageView(dev->device, &iv_ci, NULL, &view) != VK_SUCCESS) return NULL;

    VkFramebufferCreateInfo fb_ci = {
        VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0,
        rp, 1, &view, dst_info->extent.width, dst_info->extent.height, 1
    };
    VkFramebuffer fb = VK_NULL_HANDLE;
    if (dev->CreateFramebuffer(dev->device, &fb_ci, NULL, &fb) != VK_SUCCESS) {
        dev->DestroyImageView(dev->device, view, NULL);
        return NULL;
    }

    ctx->targets[slot].active = true;
    ctx->targets[slot].dst_image = dst_info->image;
    ctx->targets[slot].swapchain = dst_info->swapchain;
    ctx->targets[slot].format = dst_info->format;
    ctx->targets[slot].extent.width = dst_info->extent.width;
    ctx->targets[slot].extent.height = dst_info->extent.height;
    ctx->targets[slot].render_pass = rp;
    ctx->targets[slot].view = view;
    ctx->targets[slot].fb = fb;
    return &ctx->targets[slot];
}

static VkImageView get_or_create_source_view_locked(
    BifrostDeviceDispatch* dev,
    BifrostTbdrContext* ctx,
    VkImage src_img,
    VkFormat src_fmt,
    uint32_t mip,
    uint32_t layer) {
    ctx->tick++;
    for (int i = 0; i < TBDR_MAX_CACHED_SOURCES; i++) {
        if (ctx->sources[i].active &&
            ctx->sources[i].src_image == src_img &&
            ctx->sources[i].format == src_fmt &&
            ctx->sources[i].mip == mip &&
            ctx->sources[i].layer == layer) {
            ctx->sources[i].last_tick = ctx->tick;
            return ctx->sources[i].view;
        }
    }

    int slot = -1;
    uint64_t oldest_tick = ~0ULL;
    int oldest_idx = 0;
    for (int i = 0; i < TBDR_MAX_CACHED_SOURCES; i++) {
        if (!ctx->sources[i].active) { slot = i; break; }
        if (ctx->sources[i].last_tick < oldest_tick) {
            oldest_tick = ctx->sources[i].last_tick;
            oldest_idx = i;
        }
    }
    if (slot < 0) {
        slot = oldest_idx;
        if (ctx->sources[slot].view) dev->DestroyImageView(dev->device, ctx->sources[slot].view, NULL);
        memset(&ctx->sources[slot], 0, sizeof(ctx->sources[slot]));
    }

    VkImageViewCreateInfo iv_ci = {
        VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0,
        src_img, VK_IMAGE_VIEW_TYPE_2D, src_fmt,
        {0, 0, 0, 0}, { VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, layer, 1 }
    };
    VkImageView view = VK_NULL_HANDLE;
    if (dev->CreateImageView(dev->device, &iv_ci, NULL, &view) != VK_SUCCESS) return VK_NULL_HANDLE;

    ctx->sources[slot].active = true;
    ctx->sources[slot].src_image = src_img;
    ctx->sources[slot].format = src_fmt;
    ctx->sources[slot].mip = mip;
    ctx->sources[slot].layer = layer;
    ctx->sources[slot].view = view;
    ctx->sources[slot].last_tick = ctx->tick;
    return view;
}

bool bifrost_tbdr_intercept_swapchain_blit(
    BifrostDeviceDispatch* dev,
    BifrostCmdBufState* cmd_state,
    VkImage srcImage,
    VkImageLayout srcImageLayout,
    VkImage dstImage,
    VkImageLayout dstImageLayout,
    uint32_t regionCount,
    const VkImageBlit* pRegions,
    VkFilter filter) {
    if (!dev || !dev->tbdr_ctx || !cmd_state || regionCount == 0 || !pRegions) return false;
    if (cmd_state->in_app_render_pass) return false;

    BifrostTbdrContext* ctx = dev->tbdr_ctx;
    TbdrImageInfo* dst_info = (TbdrImageInfo*)bifrost_map_get(&ctx->image_map, bifrost_ptr_key(dstImage));

    bool force_on = (g_bifrost_cfg.swapchain_blit_rp_mode == BIFROST_BLIT_RP_ON);
    bool is_swap  = (dst_info && dst_info->is_swapchain);
    if (!is_swap && !(force_on && dst_info && (dst_info->actual_usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0)) {
        return false;
    }

    atomic_fetch_add(&g_bifrost_telemetry.swapchain_blits_intercepted, 1);

    bool rp_enabled = (g_bifrost_cfg.swapchain_blit_rp_mode == BIFROST_BLIT_RP_ON) ||
                      (g_bifrost_cfg.swapchain_blit_rp_mode == BIFROST_BLIT_RP_AUTO && g_bifrost_cfg.enable_swapchain_fifo_fix);
    if (!rp_enabled) return false;

    TbdrImageInfo* src_info = (TbdrImageInfo*)bifrost_map_get(&ctx->image_map, bifrost_ptr_key(srcImage));
    if (!src_info || (src_info->actual_usage & VK_IMAGE_USAGE_SAMPLED_BIT) == 0) {
        return false; /* Source image cannot be bound to a sampler2D; fall back to native CmdBlitImage */
    }
    if ((dst_info->actual_usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) == 0 ||
        dst_info->extent.width == 0 || dst_info->extent.height == 0) {
        return false;
    }

    pthread_mutex_lock(&ctx->lock);
    if (!ensure_blit_base_locked(dev, ctx)) {
        pthread_mutex_unlock(&ctx->lock);
        return false;
    }

    VkCommandBuffer cmd = cmd_state->cmd;
    bool need_src_layout_fix = (srcImageLayout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
                                srcImageLayout != VK_IMAGE_LAYOUT_GENERAL);

    if (need_src_layout_fix) {
        VkImageMemoryBarrier to_read = {
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL,
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT,
            srcImageLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
            srcImage, { VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS }
        };
        dev->CmdPipelineBarrier(
            cmd,
            VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            0, 0, NULL, 0, NULL, 1, &to_read);
    }

    VkImageLayout sample_layout = need_src_layout_fix ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : srcImageLayout;
    bool all_drawn = true;

    for (uint32_t r = 0; r < regionCount; r++) {
        const VkImageBlit* reg = &pRegions[r];
        if (reg->dstSubresource.mipLevel != 0 || reg->dstSubresource.baseArrayLayer != 0) {
            all_drawn = false;
            break;
        }

        int32_t dx0 = reg->dstOffsets[0].x, dy0 = reg->dstOffsets[0].y;
        int32_t dx1 = reg->dstOffsets[1].x, dy1 = reg->dstOffsets[1].y;
        int32_t sx0 = reg->srcOffsets[0].x, sy0 = reg->srcOffsets[0].y;
        int32_t sx1 = reg->srcOffsets[1].x, sy1 = reg->srcOffsets[1].y;

        if (dx0 > dx1) { int32_t t = dx0; dx0 = dx1; dx1 = t; int32_t ts = sx0; sx0 = sx1; sx1 = ts; }
        if (dy0 > dy1) { int32_t t = dy0; dy0 = dy1; dy1 = t; int32_t ts = sy0; sy0 = sy1; sy1 = ts; }

        if (dx1 <= 0 || dy1 <= 0 || dx0 >= (int32_t)dst_info->extent.width || dy0 >= (int32_t)dst_info->extent.height) {
            continue;
        }

        bool full_cover = (dx0 <= 0 && dy0 <= 0 &&
                           dx1 >= (int32_t)dst_info->extent.width &&
                           dy1 >= (int32_t)dst_info->extent.height);
        uint32_t load_op = (r == 0 && full_cover) ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_LOAD;

        TbdrBlitFormatPipe* fpipe = get_or_create_blit_pipe_locked(dev, ctx, dst_info->format, dstImageLayout, load_op);
        if (!fpipe) { all_drawn = false; break; }

        TbdrBlitTargetCache* tgt = get_or_create_target_fb_locked(dev, ctx, dst_info, fpipe->render_pass);
        if (!tgt) { all_drawn = false; break; }

        uint32_t src_mip = reg->srcSubresource.mipLevel;
        uint32_t src_layer = reg->srcSubresource.baseArrayLayer;
        VkImageView src_view = get_or_create_source_view_locked(dev, ctx, srcImage, src_info->format, src_mip, src_layer);
        if (!src_view) { all_drawn = false; break; }

        VkDescriptorSet ds = ctx->desc_ring[ctx->desc_cursor % TBDR_BLIT_DESC_RING_SIZE];
        ctx->desc_cursor++;

        VkSampler samp = (filter == VK_FILTER_LINEAR) ? ctx->sampler_linear : ctx->sampler_nearest;
        VkDescriptorImageInfo dii = { samp, src_view, sample_layout };
        VkWriteDescriptorSet wds = {
            VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 0, 0, 1,
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii, NULL, NULL
        };
        dev->UpdateDescriptorSets(dev->device, 1, &wds, 0, NULL);

        uint32_t mip_w = (src_info->extent.width >> src_mip) ? (src_info->extent.width >> src_mip) : 1U;
        uint32_t mip_h = (src_info->extent.height >> src_mip) ? (src_info->extent.height >> src_mip) : 1U;
        float u0 = (float)sx0 / (float)mip_w;
        float v0 = (float)sy0 / (float)mip_h;
        float u1 = (float)sx1 / (float)mip_w;
        float v1 = (float)sy1 / (float)mip_h;
        float uv_scale_bias[4] = { u1 - u0, v1 - v0, u0, v0 };

        VkRenderPassBeginInfo rp_bi = {
            VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL,
            fpipe->render_pass, tgt->fb,
            { { 0, 0 }, { dst_info->extent.width, dst_info->extent.height } },
            0, NULL
        };
        dev->CmdBeginRenderPass(cmd, &rp_bi, 0U);
        dev->CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fpipe->pipeline);
        dev->CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ctx->pipe_layout, 0, 1, &ds, 0, NULL);

        VkViewport vp = { (float)dx0, (float)dy0, (float)(dx1 - dx0), (float)(dy1 - dy0), 0.0f, 1.0f };
        int32_t sc_x = (dx0 > 0) ? dx0 : 0;
        int32_t sc_y = (dy0 > 0) ? dy0 : 0;
        int32_t sc_x1 = (dx1 < (int32_t)dst_info->extent.width) ? dx1 : (int32_t)dst_info->extent.width;
        int32_t sc_y1 = (dy1 < (int32_t)dst_info->extent.height) ? dy1 : (int32_t)dst_info->extent.height;
        VkRect2D sc = { { sc_x, sc_y }, { (uint32_t)(sc_x1 - sc_x), (uint32_t)(sc_y1 - sc_y) } };

        dev->CmdSetViewport(cmd, 0, 1, &vp);
        dev->CmdSetScissor(cmd, 0, 1, &sc);
        dev->CmdPushConstants(cmd, ctx->pipe_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 16, uv_scale_bias);
        dev->CmdDraw(cmd, 3, 1, 0, 0);
        dev->CmdEndRenderPass(cmd);
    }

    if (need_src_layout_fix) {
        VkImageMemoryBarrier back_to_orig = {
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL,
            VK_ACCESS_SHADER_READ_BIT,
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_MEMORY_READ_BIT,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, srcImageLayout,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
            srcImage, { VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS }
        };
        dev->CmdPipelineBarrier(
            cmd,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            0, 0, NULL, 0, NULL, 1, &back_to_orig);
    }

    /* Restore application graphics pipeline, descriptor set 0, push constants, viewport & scissor */
    if (cmd_state->gfx_pipeline != VK_NULL_HANDLE) {
        dev->CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, cmd_state->gfx_pipeline);
    }
    if (cmd_state->gfx_set0_valid && cmd_state->gfx_set0_layout != VK_NULL_HANDLE && cmd_state->gfx_set0 != VK_NULL_HANDLE) {
        dev->CmdBindDescriptorSets(
            cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
            cmd_state->gfx_set0_layout, 0, 1, &cmd_state->gfx_set0,
            cmd_state->gfx_dyn0_count,
            cmd_state->gfx_dyn0_count ? cmd_state->gfx_dyn0_offsets : NULL);
    }
    if (cmd_state->push_layout != VK_NULL_HANDLE && cmd_state->push_size > 0) {
        dev->CmdPushConstants(cmd, cmd_state->push_layout, cmd_state->push_stages, 0, cmd_state->push_size, cmd_state->push_data);
    }
    if (cmd_state->has_viewport) {
        dev->CmdSetViewport(cmd, 0, 1, &cmd_state->last_viewport);
    }
    if (cmd_state->has_scissor) {
        dev->CmdSetScissor(cmd, 0, 1, &cmd_state->last_scissor);
    }

    pthread_mutex_unlock(&ctx->lock);

    if (!all_drawn) {
        return false;
    }
    atomic_fetch_add(&g_bifrost_telemetry.swapchain_blits_rewritten_rp, 1);
    return true;
}
