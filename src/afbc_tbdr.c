#include "../include/bifrost/bifrost.h"

#include <stdlib.h>
#include <string.h>

#define MAX_TRANSIENT_IMAGES 256
#define MAX_SWAPCHAIN_IMAGES 32

typedef struct TransientDepthSlot {
    VkImage image;
    VkDevice device;
} TransientDepthSlot;

static pthread_mutex_t g_tbdr_lock = PTHREAD_MUTEX_INITIALIZER;
static TransientDepthSlot g_transient_slots[MAX_TRANSIENT_IMAGES];
static VkImage g_swapchain_images[MAX_SWAPCHAIN_IMAGES];

static bool has_format_list_pnext(const void* pNext) {
    for (const VkBaseInStructure* cur = (const VkBaseInStructure*)pNext; cur != NULL; cur = cur->pNext) {
        if (cur->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO) return true;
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
        default:
            return false;
    }
}

static void record_transient_depth(VkDevice dev, VkImage img) {
    pthread_mutex_lock(&g_tbdr_lock);
    for (int i = 0; i < MAX_TRANSIENT_IMAGES; i++) {
        if (g_transient_slots[i].image == VK_NULL_HANDLE) {
            g_transient_slots[i].image = img;
            g_transient_slots[i].device = dev;
            break;
        }
    }
    pthread_mutex_unlock(&g_tbdr_lock);
}

static bool is_transient_depth(VkImage img) {
    bool found = false;
    pthread_mutex_lock(&g_tbdr_lock);
    for (int i = 0; i < MAX_TRANSIENT_IMAGES; i++) {
        if (g_transient_slots[i].image == img) {
            found = true;
            break;
        }
    }
    pthread_mutex_unlock(&g_tbdr_lock);
    return found;
}

VkResult bifrost_afbc_create_image(
    BifrostDeviceDispatch* dev,
    const VkImageCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkImage* pImage) {
    VkImageCreateInfo mod = *pCreateInfo;
    VkFormat orig_fmt = pCreateInfo->format;
    bool was_bcn = false;

    /* 1. Intercept BC1..BC7 textures and rewrite to native Mali ETC2/EAC (1:1) or RGBA8 */
    if (dev->is_mali && bifrost_is_bcn_format(orig_fmt) && g_bifrost_cfg.bcn_mode != BIFROST_BCN_DISABLED) {
        VkFormat target_fmt = bifrost_target_format_for_bcn(orig_fmt, g_bifrost_cfg.bcn_mode);
        mod.format = target_fmt;
        mod.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        mod.flags &= ~(VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT | VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
        /* Compressed ETC2/EAC or SRGB targets cannot carry STORAGE_BIT */
        if (target_fmt != VK_FORMAT_R8G8B8A8_UNORM) {
            mod.usage &= ~VK_IMAGE_USAGE_STORAGE_BIT;
        }
        was_bcn = true;
    }

    /* 2. Mali AFBC Restorer on Color Attachments / Render Targets */
    VkImageFormatListCreateInfo fmt_list_ci;
    VkFormat pair_formats[2];
    if (dev->is_mali && g_bifrost_cfg.enable_afbc_guard && !was_bcn &&
        mod.tiling == VK_IMAGE_TILING_OPTIMAL &&
        (mod.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0) {

        bool has_pair = get_srgb_pair(mod.format, pair_formats);

        /* DXVK/PC engines often set MUTABLE_FORMAT + STORAGE_BIT on UNORM/SRGB color targets,
           silently disabling AFBC lossless compression (~50% bandwidth loss on Helio G99!). */
        if ((mod.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) != 0 && has_pair) {
            if ((mod.usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0) {
                mod.usage &= ~VK_IMAGE_USAGE_STORAGE_BIT;
                atomic_fetch_add(&g_bifrost_telemetry.afbc_storage_bit_stripped, 1);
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
        bifrost_bcn_register_image(dev, *pImage, orig_fmt, mod.format, mod.extent, mod.mipLevels, mod.arrayLayers);
        atomic_fetch_add(&g_bifrost_telemetry.bcn_images_created, 1);

        /* Calculate VRAM saved vs naive RGBA8 (4 bytes/pixel) expansion */
        uint64_t pixels = (uint64_t)mod.extent.width * (uint64_t)mod.extent.height * (uint64_t)mod.arrayLayers;
        uint64_t rgba8_bytes = pixels * 4ULL;
        uint64_t actual_bytes = rgba8_bytes;
        if (mod.format >= VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK && mod.format <= VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK) {
            actual_bytes = pixels / 2ULL; /* 4 bpp -> 8x smaller than RGBA8! */
        } else if (mod.format == VK_FORMAT_EAC_R11_UNORM_BLOCK || mod.format == VK_FORMAT_EAC_R11_SNORM_BLOCK) {
            actual_bytes = pixels / 2ULL; /* 4 bpp */
        } else if (mod.format >= VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK && mod.format <= VK_FORMAT_EAC_R11G11_SNORM_BLOCK) {
            actual_bytes = pixels * 1ULL; /* 8 bpp -> 4x smaller than RGBA8! */
        }
        if (rgba8_bytes > actual_bytes) {
            atomic_fetch_add(&g_bifrost_telemetry.bcn_vram_saved_bytes, rgba8_bytes - actual_bytes);
        }
    }

    if (dev->is_mali && g_bifrost_cfg.enable_lazy_transient_depth &&
        (mod.usage & VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT) != 0 &&
        (mod.usage & (VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) != 0) {
        record_transient_depth(dev->device, *pImage);
    }

    return VK_SUCCESS;
}

VkResult bifrost_tbdr_allocate_memory(
    BifrostDeviceDispatch* dev,
    const VkMemoryAllocateInfo* pAllocateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkDeviceMemory* pMemory) {
    return dev->AllocateMemory(dev->device, pAllocateInfo, pAllocator, pMemory);
}

VkResult bifrost_tbdr_bind_image_memory(
    BifrostDeviceDispatch* dev,
    VkImage image,
    VkDeviceMemory memory,
    VkDeviceSize memoryOffset) {
    if (dev->is_mali && is_transient_depth(image)) {
        atomic_fetch_add(&g_bifrost_telemetry.transient_lazy_depth_bound, 1);
    }
    return dev->BindImageMemory(dev->device, image, memory, memoryOffset);
}

/* Mitigates mali-xclipse-swapchain-blit-black (3-image FIFO present mode, render-pass friendly usage) */
VkResult bifrost_tbdr_create_swapchain(
    BifrostDeviceDispatch* dev,
    const VkSwapchainCreateInfoKHR* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSwapchainKHR* pSwapchain) {
    if (!dev->CreateSwapchainKHR) return VK_ERROR_EXTENSION_NOT_PRESENT;

    VkSwapchainCreateInfoKHR mod = *pCreateInfo;
    if (dev->is_mali && g_bifrost_cfg.enable_swapchain_fifo_fix) {
        bool changed = false;
        if (mod.presentMode == VK_PRESENT_MODE_MAILBOX_KHR || mod.presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR) {
            mod.presentMode = VK_PRESENT_MODE_FIFO_KHR;
            changed = true;
        }
        if (mod.minImageCount < 3U) {
            mod.minImageCount = 3U;
            changed = true;
        }
        mod.imageUsage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (changed) {
            atomic_fetch_add(&g_bifrost_telemetry.swapchain_fifo_enforced, 1);
        }
    }

    VkResult res = dev->CreateSwapchainKHR(dev->device, &mod, pAllocator, pSwapchain);
    if (res == VK_SUCCESS && dev->is_mali) {
        bifrost_tbdr_register_swapchain_images(dev, *pSwapchain);
    }
    return res;
}

void bifrost_tbdr_register_swapchain_images(BifrostDeviceDispatch* dev, VkSwapchainKHR swapchain) {
    if (!dev->GetSwapchainImagesKHR) return;
    uint32_t cnt = 0;
    if (dev->GetSwapchainImagesKHR(dev->device, swapchain, &cnt, NULL) != VK_SUCCESS || cnt == 0) return;
    if (cnt > 8) cnt = 8;
    VkImage imgs[8];
    if (dev->GetSwapchainImagesKHR(dev->device, swapchain, &cnt, imgs) != VK_SUCCESS) return;

    pthread_mutex_lock(&g_tbdr_lock);
    for (uint32_t j = 0; j < cnt; j++) {
        for (int i = 0; i < MAX_SWAPCHAIN_IMAGES; i++) {
            if (g_swapchain_images[i] == VK_NULL_HANDLE || g_swapchain_images[i] == imgs[j]) {
                g_swapchain_images[i] = imgs[j];
                break;
            }
        }
    }
    pthread_mutex_unlock(&g_tbdr_lock);
}

bool bifrost_tbdr_is_swapchain_image(BifrostDeviceDispatch* dev, VkImage image) {
    (void)dev;
    bool found = false;
    pthread_mutex_lock(&g_tbdr_lock);
    for (int i = 0; i < MAX_SWAPCHAIN_IMAGES; i++) {
        if (g_swapchain_images[i] == image) {
            found = true;
            break;
        }
    }
    pthread_mutex_unlock(&g_tbdr_lock);
    return found;
}
