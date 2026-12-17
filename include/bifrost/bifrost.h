/*
 * Bifröst Core Architecture — Android ARM64 Vulkan-on-Vulkan Bridge for ARM Mali / Valhall GPUs.
 */
#ifndef BIFROST_CORE_H_
#define BIFROST_CORE_H_

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "../vulkan/vulkan_core.h"
#include "../vulkan/vk_layer.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BIFROST_LAYER_NAME        "VK_LAYER_BIFROST_mali_bridge"
#define BIFROST_LAYER_DESCRIPTION "Bifrost Vulkan-on-Vulkan Compatibility & Valhall Turbo Bridge for ARM Mali"
#define BIFROST_VERSION_STRING    "0.1.0"
#define BIFROST_IMPL_VERSION      1U

#define BIFROST_VENDOR_ID_ARM     0x13B5U
#define BIFROST_VALHALL_WARP_SIZE 16U
#define BIFROST_DEFAULT_LRU_MB    384ULL

typedef enum BifrostBcnMode {
    BIFROST_BCN_HYBRID_ETC2 = 0,   /* Default: BC1-5 -> ETC2/EAC 1:1 GPU, BC6H/BC7 -> RGBA8 GPU + XXH3 Disk Cache */
    BIFROST_BCN_RGBA8_ONLY  = 1,   /* All BC1-7 -> RGBA8 GPU Compute + 384MB LRU */
    BIFROST_BCN_CPU_FALLBACK = 2,  /* Reference CPU decoder fallback (validation / debug) */
    BIFROST_BCN_DISABLED    = 3
} BifrostBcnMode;

typedef struct BifrostConfig {
    BifrostBcnMode bcn_mode;
    bool enable_afbc_guard;          /* Auto-inject VkImageFormatListCreateInfo & strip unneeded STORAGE_BIT */
    bool enable_lazy_transient_depth;/* Remap transient depth/MSAA to LAZILY_ALLOCATED on-chip Tile SRAM */
    bool enable_swapchain_fifo_fix;  /* Enforce 3-image FIFO & rewrite direct swapchain blits */
    bool enable_feature_spoof;       /* Advertise & Strip BCn, fillModeNonSolid, dualSrcBlend, sync2, copy2 */
    bool enable_spirv_barrier_fix;   /* Patch Mali OpSelect / composite constant compiler bugs */
    bool enable_spirv_fp16_opt;      /* Decorate eligible fragment math with RelaxedPrecision (<=32 reg Valhall) */
    bool force_activate_non_mali;    /* Allow testing on non-ARM vendors when BIFROST_FORCE_ENABLE=1 */
    uint64_t lru_budget_bytes;       /* Default: 384 MB (Tier 3 Mali-G57 4GB SoC cap) */
    char cache_dir[512];             /* Persistent XXH3 cache root (e.g. app filesDir/bifrost_cache) */
    char telemetry_path[512];        /* Optional JSON telemetry dump path for portify verify --lane adb */
} BifrostConfig;

typedef struct BifrostTelemetry {
    atomic_uint_fast64_t bcn_images_created;
    atomic_uint_fast64_t bcn_blocks_transcoded_etc2;
    atomic_uint_fast64_t bcn_blocks_decoded_rgba8;
    atomic_uint_fast64_t bcn_disk_cache_hits;
    atomic_uint_fast64_t bcn_disk_cache_misses;
    atomic_uint_fast64_t bcn_vram_saved_bytes;
    atomic_uint_fast64_t bcn_lru_current_bytes;
    atomic_uint_fast64_t bcn_lru_evictions;
    atomic_uint_fast64_t afbc_format_list_injected;
    atomic_uint_fast64_t afbc_storage_bit_stripped;
    atomic_uint_fast64_t transient_lazy_depth_bound;
    atomic_uint_fast64_t swapchain_fifo_enforced;
    atomic_uint_fast64_t swapchain_blits_intercepted;
    atomic_uint_fast64_t pipelines_wireframe_sanitized;
    atomic_uint_fast64_t pipelines_dualsrc_sanitized;
    atomic_uint_fast64_t pipelines_logicop_sanitized;
    atomic_uint_fast64_t spirv_modules_inspected;
    atomic_uint_fast64_t spirv_barriers_injected;
    atomic_uint_fast64_t spirv_fp16_decorations_added;
    atomic_uint_fast64_t spirv_cache_hits;
    atomic_uint_fast64_t sync2_barriers_translated;
    atomic_uint_fast64_t copy2_commands_translated;
} BifrostTelemetry;

typedef struct BifrostInstanceDispatch {
    VkInstance instance;
    PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
    PFN_vkDestroyInstance DestroyInstance;
    PFN_vkEnumeratePhysicalDevices EnumeratePhysicalDevices;
    PFN_vkGetPhysicalDeviceProperties GetPhysicalDeviceProperties;
    PFN_vkGetPhysicalDeviceProperties2 GetPhysicalDeviceProperties2;
    PFN_vkGetPhysicalDeviceFeatures GetPhysicalDeviceFeatures;
    PFN_vkGetPhysicalDeviceFeatures2 GetPhysicalDeviceFeatures2;
    PFN_vkGetPhysicalDeviceFormatProperties GetPhysicalDeviceFormatProperties;
    PFN_vkGetPhysicalDeviceFormatProperties2 GetPhysicalDeviceFormatProperties2;
    PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties GetPhysicalDeviceQueueFamilyProperties;
    PFN_vkEnumerateDeviceExtensionProperties EnumerateDeviceExtensionProperties;
    PFN_vkCreateDevice CreateDevice;
} BifrostInstanceDispatch;

struct BifrostBcnContext;

typedef struct BifrostDeviceDispatch {
    VkDevice device;
    VkPhysicalDevice physical_device;
    bool is_mali;
    uint32_t vendor_id;
    uint32_t device_id;
    uint32_t driver_version;
    uint32_t api_version;
    char device_name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
    uint32_t graphics_queue_family;
    VkPhysicalDeviceMemoryProperties mem_props;
    VkPhysicalDeviceFeatures native_features;
    bool has_native_image_format_list;
    bool has_native_custom_border_color;
    bool has_native_sync2;
    bool has_native_copy2;

    struct BifrostBcnContext* bcn_ctx;

    PFN_vkGetDeviceProcAddr GetDeviceProcAddr;
    PFN_vkDestroyDevice DestroyDevice;
    PFN_vkGetDeviceQueue GetDeviceQueue;
    PFN_vkQueueSubmit QueueSubmit;
    PFN_vkQueueWaitIdle QueueWaitIdle;
    PFN_vkDeviceWaitIdle DeviceWaitIdle;
    PFN_vkAllocateMemory AllocateMemory;
    PFN_vkFreeMemory FreeMemory;
    PFN_vkMapMemory MapMemory;
    PFN_vkUnmapMemory UnmapMemory;
    PFN_vkBindBufferMemory BindBufferMemory;
    PFN_vkBindImageMemory BindImageMemory;
    PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements;
    PFN_vkGetImageMemoryRequirements GetImageMemoryRequirements;
    PFN_vkCreateFence CreateFence;
    PFN_vkDestroyFence DestroyFence;
    PFN_vkResetFences ResetFences;
    PFN_vkGetFenceStatus GetFenceStatus;
    PFN_vkWaitForFences WaitForFences;
    PFN_vkCreateBuffer CreateBuffer;
    PFN_vkDestroyBuffer DestroyBuffer;
    PFN_vkCreateImage CreateImage;
    PFN_vkDestroyImage DestroyImage;
    PFN_vkCreateImageView CreateImageView;
    PFN_vkDestroyImageView DestroyImageView;
    PFN_vkCreateShaderModule CreateShaderModule;
    PFN_vkDestroyShaderModule DestroyShaderModule;
    PFN_vkCreatePipelineLayout CreatePipelineLayout;
    PFN_vkDestroyPipelineLayout DestroyPipelineLayout;
    PFN_vkCreateGraphicsPipelines CreateGraphicsPipelines;
    PFN_vkCreateComputePipelines CreateComputePipelines;
    PFN_vkDestroyPipeline DestroyPipeline;
    PFN_vkCreateDescriptorSetLayout CreateDescriptorSetLayout;
    PFN_vkDestroyDescriptorSetLayout DestroyDescriptorSetLayout;
    PFN_vkCreateDescriptorPool CreateDescriptorPool;
    PFN_vkDestroyDescriptorPool DestroyDescriptorPool;
    PFN_vkAllocateDescriptorSets AllocateDescriptorSets;
    PFN_vkUpdateDescriptorSets UpdateDescriptorSets;
    PFN_vkCreateSampler CreateSampler;
    PFN_vkDestroySampler DestroySampler;
    PFN_vkCreateCommandPool CreateCommandPool;
    PFN_vkDestroyCommandPool DestroyCommandPool;
    PFN_vkAllocateCommandBuffers AllocateCommandBuffers;
    PFN_vkFreeCommandBuffers FreeCommandBuffers;
    PFN_vkBeginCommandBuffer BeginCommandBuffer;
    PFN_vkEndCommandBuffer EndCommandBuffer;
    PFN_vkCmdBindPipeline CmdBindPipeline;
    PFN_vkCmdBindDescriptorSets CmdBindDescriptorSets;
    PFN_vkCmdPushConstants CmdPushConstants;
    PFN_vkCmdDispatch CmdDispatch;
    PFN_vkCmdCopyBuffer CmdCopyBuffer;
    PFN_vkCmdCopyImage CmdCopyImage;
    PFN_vkCmdBlitImage CmdBlitImage;
    PFN_vkCmdCopyBufferToImage CmdCopyBufferToImage;
    PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer;
    PFN_vkCmdPipelineBarrier CmdPipelineBarrier;
    PFN_vkCreateSwapchainKHR CreateSwapchainKHR;
    PFN_vkGetSwapchainImagesKHR GetSwapchainImagesKHR;
} BifrostDeviceDispatch;

/* Global state & helpers */
extern BifrostConfig g_bifrost_cfg;
extern BifrostTelemetry g_bifrost_telemetry;

void bifrost_init_config_once(void);
void bifrost_logi(const char* fmt, ...);
void bifrost_logw(const char* fmt, ...);
void bifrost_loge(const char* fmt, ...);
void bifrost_export_telemetry(const BifrostDeviceDispatch* dev);

BifrostInstanceDispatch* bifrost_get_instance_dispatch(VkInstance instance);
BifrostInstanceDispatch* bifrost_get_instance_by_physdev(VkPhysicalDevice phys);
BifrostDeviceDispatch* bifrost_get_device_dispatch(VkDevice device);
BifrostDeviceDispatch* bifrost_get_device_by_cmdbuf(VkCommandBuffer cmd);
void bifrost_register_cmdbuf(VkCommandBuffer cmd, BifrostDeviceDispatch* dev);
void bifrost_unregister_cmdbuf(VkCommandBuffer cmd);

/* Module 2: Spoof & Extensions */
bool bifrost_is_bcn_format(VkFormat fmt);
VkFormat bifrost_target_format_for_bcn(VkFormat src_fmt, BifrostBcnMode mode);
uint32_t bifrost_bcn_block_bytes(VkFormat src_fmt);
void bifrost_spoof_features(VkPhysicalDeviceFeatures* feats);
void bifrost_spoof_features2(VkPhysicalDeviceFeatures2* feats2);
void bifrost_spoof_format_props(VkFormat format, VkFormatProperties* props);
VkResult bifrost_enumerate_device_extensions(
    BifrostInstanceDispatch* inst,
    VkPhysicalDevice phys,
    const char* pLayerName,
    uint32_t* pPropertyCount,
    VkExtensionProperties* pProperties);
VkResult bifrost_sanitize_graphics_pipelines(
    BifrostDeviceDispatch* dev,
    VkPipelineCache cache,
    uint32_t count,
    const VkGraphicsPipelineCreateInfo* infos,
    const VkAllocationCallbacks* alloc,
    VkPipeline* pipelines);
void VKAPI_CALL bifrost_CmdPipelineBarrier2KHR(VkCommandBuffer cmd, const VkDependencyInfo* dep);
void VKAPI_CALL bifrost_CmdCopyBuffer2KHR(VkCommandBuffer cmd, const VkCopyBufferInfo2* info);
void VKAPI_CALL bifrost_CmdCopyBufferToImage2KHR(VkCommandBuffer cmd, const VkCopyBufferToImageInfo2* info);
void VKAPI_CALL bifrost_CmdCopyImageToBuffer2KHR(VkCommandBuffer cmd, const VkCopyImageToBufferInfo2* info);

/* Module 3: BCn GPU Compute Transcoder + XXH3 Disk Cache + 384MB LRU */
VkResult bifrost_bcn_init_device(BifrostDeviceDispatch* dev);
void bifrost_bcn_destroy_device(BifrostDeviceDispatch* dev);
void bifrost_bcn_register_image(BifrostDeviceDispatch* dev, VkImage img, VkFormat orig_bcn_fmt, VkFormat actual_fmt, VkExtent3D extent, uint32_t mips, uint32_t layers);
void bifrost_bcn_unregister_image(BifrostDeviceDispatch* dev, VkImage img);
bool bifrost_bcn_lookup_image(BifrostDeviceDispatch* dev, VkImage img, VkFormat* out_orig_fmt, VkFormat* out_actual_fmt);
bool bifrost_bcn_intercept_copy_buffer_to_image(
    BifrostDeviceDispatch* dev,
    VkCommandBuffer cmd,
    VkBuffer srcBuffer,
    VkImage dstImage,
    VkImageLayout dstImageLayout,
    uint32_t regionCount,
    const VkBufferImageCopy* pRegions);
void bifrost_bcn_track_buffer(BifrostDeviceDispatch* dev, VkBuffer buf, VkDeviceSize size);
void bifrost_bcn_bind_buffer(BifrostDeviceDispatch* dev, VkBuffer buf, VkDeviceMemory mem, VkDeviceSize offset);
void bifrost_bcn_untrack_buffer(BifrostDeviceDispatch* dev, VkBuffer buf);
void bifrost_bcn_track_map(BifrostDeviceDispatch* dev, VkDeviceMemory mem, VkDeviceSize offset, void* host_ptr);
void bifrost_bcn_track_unmap(BifrostDeviceDispatch* dev, VkDeviceMemory mem);

/* Module 4: Mali AFBC Restorer & TBDR Optimizer */
VkResult bifrost_afbc_create_image(
    BifrostDeviceDispatch* dev,
    const VkImageCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkImage* pImage);
VkResult bifrost_tbdr_bind_image_memory(
    BifrostDeviceDispatch* dev,
    VkImage image,
    VkDeviceMemory memory,
    VkDeviceSize memoryOffset);
VkResult bifrost_tbdr_allocate_memory(
    BifrostDeviceDispatch* dev,
    const VkMemoryAllocateInfo* pAllocateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkDeviceMemory* pMemory);
VkResult bifrost_tbdr_create_swapchain(
    BifrostDeviceDispatch* dev,
    const VkSwapchainCreateInfoKHR* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSwapchainKHR* pSwapchain);
void bifrost_tbdr_register_swapchain_images(BifrostDeviceDispatch* dev, VkSwapchainKHR swapchain);
bool bifrost_tbdr_is_swapchain_image(BifrostDeviceDispatch* dev, VkImage image);

/* Module 5: Valhall SPIR-V Patcher & Disk Cache */
VkResult bifrost_spirv_create_shader_module(
    BifrostDeviceDispatch* dev,
    const VkShaderModuleCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkShaderModule* pShaderModule);

/* Exposed pure SPIR-V patcher helper for unit tests & offline CLI */
uint32_t* bifrost_patch_spirv_words(
    const uint32_t* words,
    size_t word_count,
    bool inject_barriers,
    bool apply_fp16_relaxed,
    size_t* out_word_count,
    uint32_t* out_barriers_added,
    uint32_t* out_fp16_added);

#ifdef __cplusplus
}
#endif

#endif /* BIFROST_CORE_H_ */
