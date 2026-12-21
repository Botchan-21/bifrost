/*
 * Bifröst Core Architecture (v1.5.1) — Android ARM64 Vulkan-on-Vulkan Bridge for ARM Mali / Valhall GPUs.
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
#include "handle_map.h"
#include "timeline.h"
#include "dynamic.h"
#include "governor.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BIFROST_LAYER_NAME        "VK_LAYER_BIFROST_mali_bridge"
#define BIFROST_LAYER_DESCRIPTION "Bifrost Vulkan-on-Vulkan Compatibility & Valhall Turbo Bridge for ARM Mali"
#define BIFROST_VERSION_STRING    "1.5.1"
#define BIFROST_IMPL_VERSION      150U
#define BIFROST_CACHE_ABI_VERSION 0x00010000U

#define BIFROST_VENDOR_ID_ARM     0x13B5U
#define BIFROST_VALHALL_WARP_SIZE 16U
#define BIFROST_DEFAULT_LRU_MB    384ULL
#define BIFROST_DEFAULT_DISK_MB   512ULL

typedef enum BifrostBcnMode {
    BIFROST_BCN_HYBRID_ETC2  = 0,  /* Default: BC1-5 -> ETC2/EAC 1:1 GPU, BC6H -> RGB9E5/RGBA16F, BC7 -> RGBA8 */
    BIFROST_BCN_RGBA8_ONLY   = 1,  /* Reference GPU decode: BC1-5/BC7 -> RGBA8, BC6H -> RGBA16F */
    BIFROST_BCN_CPU_FALLBACK = 2,  /* Clean-room C11 CPU reference decoder (validation / debug / zero-compute) */
    BIFROST_BCN_DISABLED     = 3
} BifrostBcnMode;

typedef enum BifrostBlitRpMode {
    BIFROST_BLIT_RP_OFF  = 0,
    BIFROST_BLIT_RP_AUTO = 1,
    BIFROST_BLIT_RP_ON   = 2
} BifrostBlitRpMode;

typedef enum BifrostSpoofMode {
    BIFROST_SPOOF_HONEST = 0, /* default: stub features are not advertised */
    BIFROST_SPOOF_COMPAT,     /* legacy 1.0.0 advertise-and-strip behavior */
    BIFROST_SPOOF_OFF         /* no feature advertising at all */
} BifrostSpoofMode;

#define BIFROST_APPROX_BCN     (1u << 0)
#define BIFROST_APPROX_DUALSRC (1u << 1)
#define BIFROST_APPROX_FP16    (1u << 2)

/* Capability registry: honest emulation class per feature (src/registry.c). */
typedef enum BifrostEmuClass {
    BIFROST_CLASS_NATIVE = 0,   /* driver provides it; Bifröst does nothing */
    BIFROST_CLASS_EXACT,        /* emulated with identical results */
    BIFROST_CLASS_VARIANT,      /* emulated via a different mechanism, same contract */
    BIFROST_CLASS_APPROX,       /* emulated with measurable loss (quality/precision) */
    BIFROST_CLASS_STUB,         /* advertised in compat mode only; behavior is dropped */
    BIFROST_CLASS_IMPOSSIBLE    /* not provided; honest refusal */
} BifrostEmuClass;

#define BIFROST_RISK_TILE_FLUSH    (1u << 0)
#define BIFROST_RISK_LOSSY         (1u << 1)
#define BIFROST_RISK_EXTRA_MEMORY  (1u << 2)
#define BIFROST_RISK_EXTRA_THREAD  (1u << 3)
#define BIFROST_RISK_STATE_REWRITE (1u << 4)

typedef struct BifrostRegistryEntry {
    const char* id;
    BifrostEmuClass cls;        /* class when the driver does not provide it natively */
    const char* vk_feature;     /* Vulkan feature or extension name, or NULL */
    uint32_t risk_flags;
    const char* counter_name;   /* telemetry counter; NULL only for IMPOSSIBLE */
    const char* test_id;        /* test that proves the entry */
    const char* note;
} BifrostRegistryEntry;

uint32_t bifrost_registry_count(void);
const BifrostRegistryEntry* bifrost_registry_entry(uint32_t index);
const BifrostRegistryEntry* bifrost_registry_find(const char* feature_id);
const BifrostRegistryEntry* bifrost_registry_find_vk(const char* vk_name);
const char* bifrost_class_name(BifrostEmuClass cls);
bool bifrost_class_parse(const char* name, BifrostEmuClass* out);
/* Pure advertise decision: exact/variant always, approx only when allowed,
 * stub only in compat mode, impossible never, nothing when off. */
bool bifrost_advertise_decision(BifrostEmuClass cls, BifrostSpoofMode mode, bool approx_allowed);

typedef struct BifrostConfig {
    BifrostBcnMode bcn_mode;
    bool enable_bc6h_rgb9e5;          /* Use 32-bpp E5B9G9R9_UFLOAT for immutable BC6H_UFLOAT in hybrid mode */
    bool enable_bc6h_ldr_fallback;    /* Force tonemapped RGBA8 for BC6H only when BIFROST_BC6H_LDR=1 */
    bool enable_afbc_guard;           /* Auto-inject VkImageFormatListCreateInfo & ImageViewUsage guard */
    bool enable_afbc_strip_storage;   /* Strip image-level STORAGE_BIT on color RTs when safe / configured */
    bool enable_lazy_transient_depth; /* Remap transient depth/MSAA memoryTypeBits to LAZILY_ALLOCATED Tile SRAM */
    bool enable_swapchain_fifo_fix;   /* Enforce clamped 3-image FIFO & COLOR_ATTACHMENT usage on swapchain */
    BifrostBlitRpMode swapchain_blit_rp_mode; /* Rewrite direct swapchain vkCmdBlitImage to fullscreen RenderPass */
    bool enable_feature_spoof;        /* spoof_mode != OFF (kept for sanitize gating) */
    BifrostSpoofMode spoof_mode;      /* BIFROST_SPOOF=honest|compat|1|off; default honest */
    uint32_t allow_approx_mask;       /* BIFROST_ALLOW_APPROX=bcn,dualsrc,fp16|all|none */
    bool enable_spirv_barrier_fix;    /* Patch Mali OpSelect / arithmetic speculative folding bugs */
    bool enable_spirv_fp16_opt;       /* SSA taint-analyzed Fragment RelaxedPrecision (<=32 reg Valhall) */
    bool force_activate_non_mali;     /* Allow testing on non-ARM vendors when BIFROST_FORCE_ENABLE=1 */
    uint64_t lru_budget_bytes;        /* Default: 384 MB in-VRAM staging ring ceiling */
    uint64_t disk_cache_budget_bytes; /* Default: 512 MB persistent disk cache quota */
    char cache_dir[512];              /* Persistent XXH3 cache root (e.g. app filesDir/bifrost_cache) */
    char telemetry_path[512];         /* Atomic JSON telemetry dump path for portify verify --lane adb */
    bool enable_governor;             /* BIFROST_GOVERNOR=stable|balanced|quality (default off) */
    BifrostGovernorMode governor_mode;
} BifrostConfig;

typedef struct BifrostTelemetry {
    atomic_uint_fast64_t bcn_images_created;
    atomic_uint_fast64_t bcn_blocks_transcoded_etc2;
    atomic_uint_fast64_t bcn_blocks_decoded_rgba8;
    atomic_uint_fast64_t bcn_blocks_decoded_hdr;
    atomic_uint_fast64_t bcn_cpu_blocks_decoded;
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
    atomic_uint_fast64_t swapchain_blits_rewritten_rp;
    atomic_uint_fast64_t pipelines_wireframe_sanitized;
    atomic_uint_fast64_t pipelines_dualsrc_sanitized;
    atomic_uint_fast64_t pipelines_logicop_sanitized;
    atomic_uint_fast64_t spirv_modules_inspected;
    atomic_uint_fast64_t spirv_barriers_injected;
    atomic_uint_fast64_t spirv_fp16_decorations_added;
    atomic_uint_fast64_t spirv_tainted_highp_preserved;
    atomic_uint_fast64_t spirv_cache_hits;
    atomic_uint_fast64_t sync2_barriers_translated;
    atomic_uint_fast64_t queue_submit2_translated;
    atomic_uint_fast64_t copy2_commands_translated;
    atomic_uint_fast64_t depthclamp_sanitized;
    atomic_uint_fast64_t robustness2_stubbed;
    atomic_uint_fast64_t custom_border_stubbed;
    atomic_uint_fast64_t depth_clip_stubbed;
    atomic_uint_fast64_t format_feature_flags2_populated;
    atomic_uint_fast64_t timeline_waits_emulated;
    atomic_uint_fast64_t timeline_signals_emulated;
    atomic_uint_fast64_t timeline_submit_translations;
    atomic_uint_fast64_t dynamic_rendering_translations;
    atomic_uint_fast64_t dynamic_renderpasses_synthesized;
    atomic_uint_fast64_t dynamic_framebuffer_cache_hits;
    atomic_uint_fast64_t dynamic_framebuffer_cache_misses;
    atomic_uint_fast64_t eds_variant_pipelines_created;
    atomic_uint_fast64_t governor_recommendations_issued;
    atomic_uint_fast64_t governor_level_switches;
    atomic_uint_fast64_t governor_oscillation_guard_trips;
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
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR GetPhysicalDeviceSurfaceCapabilitiesKHR;
    PFN_vkCreateDevice CreateDevice;
} BifrostInstanceDispatch;

struct BifrostBcnContext;
struct BifrostTbdrContext;
struct BifrostBcnCmdData;

typedef struct BifrostDeviceDispatch {
    VkDevice device;
    VkPhysicalDevice physical_device;
    BifrostInstanceDispatch* instance_dispatch;
    bool is_mali;
    uint32_t vendor_id;
    uint32_t device_id;
    uint32_t driver_version;
    uint32_t api_version;
    char device_name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
    uint32_t graphics_queue_family;
    VkPhysicalDeviceLimits limits;
    VkPhysicalDeviceMemoryProperties mem_props;
    VkPhysicalDeviceFeatures native_features;
    uint32_t lazy_memory_type_mask;
    bool has_native_image_format_list;
    bool has_native_custom_border_color;
    bool has_native_sync2;
    bool has_native_copy2;
    bool has_native_timeline_semaphore;
    bool has_native_dynamic_rendering;
    bool has_native_extended_dynamic_state;
    bool supports_rgb9e5_sampled;
    bool supports_rgba16f_sampled;

    struct BifrostTimelineDeviceCtx* timeline_ctx;
    struct BifrostDynamicDeviceCtx* dynamic_ctx;
    struct BifrostBcnContext* bcn_ctx;
    struct BifrostTbdrContext* tbdr_ctx;

    PFN_vkGetDeviceProcAddr GetDeviceProcAddr;
    PFN_vkDestroyDevice DestroyDevice;
    PFN_vkGetDeviceQueue GetDeviceQueue;
    PFN_vkQueueSubmit QueueSubmit;
    PFN_vkQueueSubmit2KHR QueueSubmit2KHR;
    PFN_vkQueueWaitIdle QueueWaitIdle;
    PFN_vkDeviceWaitIdle DeviceWaitIdle;
    PFN_vkAllocateMemory AllocateMemory;
    PFN_vkFreeMemory FreeMemory;
    PFN_vkMapMemory MapMemory;
    PFN_vkUnmapMemory UnmapMemory;
    PFN_vkFlushMappedMemoryRanges FlushMappedMemoryRanges;
    PFN_vkInvalidateMappedMemoryRanges InvalidateMappedMemoryRanges;
    PFN_vkBindBufferMemory BindBufferMemory;
    PFN_vkBindBufferMemory2 BindBufferMemory2;
    PFN_vkBindImageMemory BindImageMemory;
    PFN_vkBindImageMemory2 BindImageMemory2;
    PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements;
    PFN_vkGetBufferMemoryRequirements2 GetBufferMemoryRequirements2;
    PFN_vkGetImageMemoryRequirements GetImageMemoryRequirements;
    PFN_vkGetImageMemoryRequirements2 GetImageMemoryRequirements2;
    PFN_vkCreateSemaphore CreateSemaphore;
    PFN_vkDestroySemaphore DestroySemaphore;
    PFN_vkWaitSemaphores WaitSemaphores;
    PFN_vkSignalSemaphore SignalSemaphore;
    PFN_vkGetSemaphoreCounterValue GetSemaphoreCounterValue;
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
    PFN_vkCreateRenderPass CreateRenderPass;
    PFN_vkDestroyRenderPass DestroyRenderPass;
    PFN_vkCreateFramebuffer CreateFramebuffer;
    PFN_vkDestroyFramebuffer DestroyFramebuffer;
    PFN_vkCreateGraphicsPipelines CreateGraphicsPipelines;
    PFN_vkCreateComputePipelines CreateComputePipelines;
    PFN_vkDestroyPipeline DestroyPipeline;
    PFN_vkCreateDescriptorSetLayout CreateDescriptorSetLayout;
    PFN_vkDestroyDescriptorSetLayout DestroyDescriptorSetLayout;
    PFN_vkCreateDescriptorPool CreateDescriptorPool;
    PFN_vkDestroyDescriptorPool DestroyDescriptorPool;
    PFN_vkResetDescriptorPool ResetDescriptorPool;
    PFN_vkAllocateDescriptorSets AllocateDescriptorSets;
    PFN_vkUpdateDescriptorSets UpdateDescriptorSets;
    PFN_vkCreateSampler CreateSampler;
    PFN_vkDestroySampler DestroySampler;
    PFN_vkCreateCommandPool CreateCommandPool;
    PFN_vkDestroyCommandPool DestroyCommandPool;
    PFN_vkResetCommandPool ResetCommandPool;
    PFN_vkAllocateCommandBuffers AllocateCommandBuffers;
    PFN_vkFreeCommandBuffers FreeCommandBuffers;
    PFN_vkBeginCommandBuffer BeginCommandBuffer;
    PFN_vkEndCommandBuffer EndCommandBuffer;
    PFN_vkResetCommandBuffer ResetCommandBuffer;
    PFN_vkCmdBeginRenderPass CmdBeginRenderPass;
    PFN_vkCmdEndRenderPass CmdEndRenderPass;
    PFN_vkCmdBeginRendering CmdBeginRendering;
    PFN_vkCmdEndRendering CmdEndRendering;
    PFN_vkCmdSetCullMode CmdSetCullMode;
    PFN_vkCmdSetFrontFace CmdSetFrontFace;
    PFN_vkCmdSetPrimitiveTopology CmdSetPrimitiveTopology;
    PFN_vkCmdSetViewportWithCount CmdSetViewportWithCount;
    PFN_vkCmdSetScissorWithCount CmdSetScissorWithCount;
    PFN_vkCmdBindVertexBuffers CmdBindVertexBuffers;
    PFN_vkCmdBindVertexBuffers2 CmdBindVertexBuffers2;
    PFN_vkCmdSetDepthTestEnable CmdSetDepthTestEnable;
    PFN_vkCmdSetDepthWriteEnable CmdSetDepthWriteEnable;
    PFN_vkCmdSetDepthCompareOp CmdSetDepthCompareOp;
    PFN_vkCmdSetDepthBoundsTestEnable CmdSetDepthBoundsTestEnable;
    PFN_vkCmdSetStencilTestEnable CmdSetStencilTestEnable;
    PFN_vkCmdSetStencilOp CmdSetStencilOp;
    PFN_vkCmdSetStencilCompareMask CmdSetStencilCompareMask;
    PFN_vkCmdSetStencilWriteMask CmdSetStencilWriteMask;
    PFN_vkCmdSetStencilReference CmdSetStencilReference;
    PFN_vkCmdSetViewport CmdSetViewport;
    PFN_vkCmdSetScissor CmdSetScissor;
    PFN_vkCmdDraw CmdDraw;
    PFN_vkCmdBindPipeline CmdBindPipeline;
    PFN_vkCmdBindDescriptorSets CmdBindDescriptorSets;
    PFN_vkCmdPushConstants CmdPushConstants;
    PFN_vkCmdDispatch CmdDispatch;
    PFN_vkCmdCopyBuffer CmdCopyBuffer;
    PFN_vkCmdCopyImage CmdCopyImage;
    PFN_vkCmdBlitImage CmdBlitImage;
    PFN_vkCmdResolveImage CmdResolveImage;
    PFN_vkCmdCopyBufferToImage CmdCopyBufferToImage;
    PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer;
    PFN_vkCmdPipelineBarrier CmdPipelineBarrier;
    PFN_vkCmdSetEvent CmdSetEvent;
    PFN_vkCmdResetEvent CmdResetEvent;
    PFN_vkCmdWaitEvents CmdWaitEvents;
    PFN_vkCmdWriteTimestamp CmdWriteTimestamp;
    PFN_vkCreateSwapchainKHR CreateSwapchainKHR;
    PFN_vkDestroySwapchainKHR DestroySwapchainKHR;
    PFN_vkGetSwapchainImagesKHR GetSwapchainImagesKHR;
    PFN_vkQueuePresentKHR QueuePresentKHR;
} BifrostDeviceDispatch;

#define BIFROST_SHADOW_MAX_SETS        8U
#define BIFROST_SHADOW_MAX_DYN_OFFSETS 8U
#define BIFROST_SHADOW_MAX_PUSH_BYTES  256U

typedef struct BifrostCmdBufState {
    VkCommandBuffer cmd;
    VkCommandPool pool;
    BifrostDeviceDispatch* dev;

    /* Shadowed Compute Bindings (restored after internal BCn compute dispatches) */
    VkPipeline compute_pipeline;
    VkPipelineLayout compute_set_layouts[BIFROST_SHADOW_MAX_SETS];
    VkDescriptorSet compute_sets[BIFROST_SHADOW_MAX_SETS];
    uint32_t compute_dyn_count[BIFROST_SHADOW_MAX_SETS];
    uint32_t compute_dyn_offsets[BIFROST_SHADOW_MAX_SETS][BIFROST_SHADOW_MAX_DYN_OFFSETS];
    uint8_t compute_sets_valid_mask;

    /* Shadowed Graphics Bindings (restored after internal Swapchain RenderPass blits) */
    VkPipeline gfx_pipeline;
    VkPipelineLayout gfx_set0_layout;
    VkDescriptorSet gfx_set0;
    uint32_t gfx_dyn0_count;
    uint32_t gfx_dyn0_offsets[BIFROST_SHADOW_MAX_DYN_OFFSETS];
    bool gfx_set0_valid;
    bool in_app_render_pass;
    VkViewport last_viewport;
    bool has_viewport;
    VkRect2D last_scissor;
    bool has_scissor;

    /* Shadowed Push Constants */
    uint8_t push_data[BIFROST_SHADOW_MAX_PUSH_BYTES];
    VkPipelineLayout push_layout;
    VkFlags push_stages;
    uint32_t push_size;

    /* Per-command-buffer BCn execution & descriptor lifecycle */
    struct BifrostBcnCmdData* bcn_cmd_data;
} BifrostCmdBufState;

/* Global state & helpers */
extern BifrostConfig g_bifrost_cfg;
extern BifrostTelemetry g_bifrost_telemetry;

void bifrost_init_config_once(void);
void bifrost_logi(const char* fmt, ...);
void bifrost_logw(const char* fmt, ...);
void bifrost_loge(const char* fmt, ...);
void bifrost_export_telemetry(const BifrostDeviceDispatch* dev);
/* Governor layer hooks (src/governor_layer.c): present timestamps feed the
 * policy core; layer-applied toggles land in g_bifrost_cfg for objects
 * created afterwards. No-ops unless BIFROST_GOVERNOR enables a mode. */
void bifrost_governor_layer_feed_present(void);
void bifrost_governor_layer_feed_submit(void);

PFN_vkGetInstanceProcAddr bifrost_get_backend_gipa(void);
void* bifrost_dlsym_backend(const char* symbol_name);

BifrostInstanceDispatch* bifrost_get_instance_dispatch(VkInstance instance);
BifrostInstanceDispatch* bifrost_get_instance_by_physdev(VkPhysicalDevice phys);
BifrostDeviceDispatch* bifrost_get_device_dispatch(VkDevice device);
BifrostDeviceDispatch* bifrost_get_device_by_queue(VkQueue queue);
BifrostCmdBufState* bifrost_get_cmdbuf_state(VkCommandBuffer cmd);
BifrostDeviceDispatch* bifrost_get_device_by_cmdbuf(VkCommandBuffer cmd);
void bifrost_cmdbuf_reset_shadow_state(BifrostCmdBufState* st);

/* Module 1: Spoof, pNext Cloner & Vulkan 1.2/1.3 Translator */
bool bifrost_is_bcn_format(VkFormat fmt);
bool bifrost_is_bcn_srgb_format(VkFormat fmt);
VkFormat bifrost_bcn_toggle_srgb(VkFormat fmt, bool want_srgb);
VkFormat bifrost_target_format_for_bcn_ex(
    const BifrostDeviceDispatch* dev,
    VkFormat src_fmt,
    BifrostBcnMode mode,
    VkFlags image_create_flags);
VkFormat bifrost_target_format_for_bcn(VkFormat src_fmt, BifrostBcnMode mode);
uint32_t bifrost_bcn_block_bytes(VkFormat src_fmt);
uint32_t bifrost_uncompressed_pixel_bytes(VkFormat target_fmt);

void bifrost_spoof_features(VkPhysicalDeviceFeatures* feats);
void bifrost_spoof_features2(VkPhysicalDeviceFeatures2* feats2);
void bifrost_spoof_format_props(VkFormat format, VkFormatProperties* props);
void bifrost_spoof_format_props2(VkFormat format, VkFormatProperties2* props2);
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

VkFlags bifrost_translate_stage_mask2(VkFlags64 mask64, bool is_src);
VkFlags bifrost_translate_access_mask2(VkFlags64 access64);
void VKAPI_CALL bifrost_CmdPipelineBarrier2KHR(VkCommandBuffer cmd, const VkDependencyInfo* dep);
void VKAPI_CALL bifrost_CmdSetEvent2KHR(VkCommandBuffer cmd, VkEvent event, const VkDependencyInfo* dep);
void VKAPI_CALL bifrost_CmdResetEvent2KHR(VkCommandBuffer cmd, VkEvent event, VkFlags64 stageMask);
void VKAPI_CALL bifrost_CmdWaitEvents2KHR(VkCommandBuffer cmd, uint32_t eventCount, const VkEvent* pEvents, const VkDependencyInfo* pDeps);
void VKAPI_CALL bifrost_CmdWriteTimestamp2KHR(VkCommandBuffer cmd, VkFlags64 stage, VkQueryPool queryPool, uint32_t query);
VkResult VKAPI_CALL bifrost_QueueSubmit2KHR(VkQueue queue, uint32_t submitCount, const VkSubmitInfo2* pSubmits, VkFence fence);
void VKAPI_CALL bifrost_CmdCopyBuffer2KHR(VkCommandBuffer cmd, const VkCopyBufferInfo2* info);
void VKAPI_CALL bifrost_CmdCopyImage2KHR(VkCommandBuffer cmd, const VkCopyImageInfo2* info);
void VKAPI_CALL bifrost_CmdCopyBufferToImage2KHR(VkCommandBuffer cmd, const VkCopyBufferToImageInfo2* info);
void VKAPI_CALL bifrost_CmdCopyImageToBuffer2KHR(VkCommandBuffer cmd, const VkCopyImageToBufferInfo2* info);
void VKAPI_CALL bifrost_CmdBlitImage2KHR(VkCommandBuffer cmd, const VkBlitImageInfo2* info);
void VKAPI_CALL bifrost_CmdResolveImage2KHR(VkCommandBuffer cmd, const VkResolveImageInfo2* info);

/* Module 1b: VK_KHR_timeline_semaphore emulation (src/timeline_layer.c).
 * Active only when the driver lacks native timeline semaphores; native
 * devices pass every call through untouched. */
struct BifrostTimelineDeviceCtx;
void bifrost_timeline_device_init(BifrostDeviceDispatch* dev);
void bifrost_timeline_device_destroy(BifrostDeviceDispatch* dev);
bool bifrost_timeline_is_emulated(BifrostDeviceDispatch* dev, VkSemaphore sem);
VkResult bifrost_timeline_create_semaphore(BifrostDeviceDispatch* dev, const VkSemaphoreCreateInfo* info, const VkAllocationCallbacks* alloc, VkSemaphore* out);
bool bifrost_timeline_destroy_semaphore(BifrostDeviceDispatch* dev, VkSemaphore sem);
VkResult bifrost_timeline_wait_semaphores(BifrostDeviceDispatch* dev, const VkSemaphoreWaitInfo* info, uint64_t timeout);
VkResult bifrost_timeline_signal_semaphore(BifrostDeviceDispatch* dev, const VkSemaphoreSignalInfo* info);
VkResult bifrost_timeline_get_counter(BifrostDeviceDispatch* dev, VkSemaphore sem, uint64_t* out_value);

typedef struct BifrostTimelineSemValue {
    VkSemaphore semaphore;
    uint64_t value;      /* timeline value; ignored for binary semaphores */
    VkFlags stage_mask;  /* wait destination stage (waits only) */
} BifrostTimelineSemValue;

typedef struct BifrostTimelineSubmitDesc {
    uint32_t wait_count;
    const BifrostTimelineSemValue* waits;
    uint32_t cmd_count;
    const VkCommandBuffer* cmds;
    uint32_t signal_count;
    const BifrostTimelineSemValue* signals;
} BifrostTimelineSubmitDesc;

/* True when any wait/signal in the batch names an emulated timeline
 * semaphore and the batch must go through translation. */
bool bifrost_timeline_submit_needs_translation(BifrostDeviceDispatch* dev, uint32_t submit_count, const BifrostTimelineSubmitDesc* descs);
/* Translated submit: timeline waits become binary shadow waits signaled
 * by the waiter thread once the counter is reached (skipped when already
 * reached); timeline signals are applied by the waiter thread after an
 * internal fence retires. app_fence is signaled by the waiter thread. */
VkResult bifrost_timeline_queue_submit(BifrostDeviceDispatch* dev, VkQueue queue, uint32_t submit_count, const BifrostTimelineSubmitDesc* descs, VkFence app_fence);


/* Module 1c: VK_KHR_dynamic_rendering + VK_EXT_extended_dynamic_state
 * emulation (src/dynamic_layer.c). Active per-feature only when the
 * driver lacks native support; native features pass through. */
struct BifrostDynamicDeviceCtx;
void bifrost_dynamic_device_init(BifrostDeviceDispatch* dev);
void bifrost_dynamic_device_destroy(BifrostDeviceDispatch* dev);
bool bifrost_dynamic_emulates_rendering(BifrostDeviceDispatch* dev);
bool bifrost_dynamic_emulates_eds(BifrostDeviceDispatch* dev);
/* Image/view format+samples tracking for attachment synthesis. */
void bifrost_dynamic_track_image(BifrostDeviceDispatch* dev, VkImage image, VkFormat format, uint32_t samples);
void bifrost_dynamic_untrack_image(BifrostDeviceDispatch* dev, VkImage image);
void bifrost_dynamic_track_view(BifrostDeviceDispatch* dev, VkImageView view, VkImage image, VkFormat format);
void bifrost_dynamic_untrack_view(BifrostDeviceDispatch* dev, VkImageView view);
/* Graphics pipeline creation with dynamic-rendering/EDS translation;
 * delegates to bifrost_sanitize_graphics_pipelines for untracked infos. */
VkResult bifrost_dynamic_create_graphics_pipelines(
    BifrostDeviceDispatch* dev, VkPipelineCache cache, uint32_t count,
    const VkGraphicsPipelineCreateInfo* infos,
    const VkAllocationCallbacks* alloc, VkPipeline* pipelines);
/* Returns true when the pipeline was tracked (variants destroyed). */
bool bifrost_dynamic_destroy_pipeline(BifrostDeviceDispatch* dev, VkPipeline pipeline);
/* Command-buffer lifecycle + recording hooks. */
void bifrost_dynamic_cmdbuf_begin(BifrostDeviceDispatch* dev, VkCommandBuffer cmd,
                                  const VkCommandBufferBeginInfo* begin_info);
void bifrost_dynamic_cmdbuf_reset(BifrostDeviceDispatch* dev, VkCommandBuffer cmd);
void bifrost_dynamic_cmdbuf_free(BifrostDeviceDispatch* dev, VkCommandBuffer cmd);
void bifrost_dynamic_cmd_begin_rendering(BifrostDeviceDispatch* dev, VkCommandBuffer cmd,
                                         const VkRenderingInfo* info);
void bifrost_dynamic_cmd_end_rendering(BifrostDeviceDispatch* dev, VkCommandBuffer cmd);
/* Resolve the pipeline handle to actually bind (EDS variant or app
 * pipeline) and record the binding. */
VkPipeline bifrost_dynamic_cmd_bind_pipeline(BifrostDeviceDispatch* dev, VkCommandBuffer cmd,
                                             VkPipeline pipeline);
/* EDS vkCmdSet* hooks: record state, forward or translate, rebind variant. */
void bifrost_dynamic_cmd_set_cull_mode(BifrostDeviceDispatch* dev, VkCommandBuffer cmd, VkFlags cull_mode);
void bifrost_dynamic_cmd_set_front_face(BifrostDeviceDispatch* dev, VkCommandBuffer cmd, uint32_t front_face);
void bifrost_dynamic_cmd_set_primitive_topology(BifrostDeviceDispatch* dev, VkCommandBuffer cmd, uint32_t topology);
void bifrost_dynamic_cmd_set_viewport_with_count(BifrostDeviceDispatch* dev, VkCommandBuffer cmd, uint32_t count, const VkViewport* viewports);
void bifrost_dynamic_cmd_set_scissor_with_count(BifrostDeviceDispatch* dev, VkCommandBuffer cmd, uint32_t count, const VkRect2D* scissors);
void bifrost_dynamic_cmd_bind_vertex_buffers2(BifrostDeviceDispatch* dev, VkCommandBuffer cmd,
                                              uint32_t first_binding, uint32_t binding_count,
                                              const VkBuffer* buffers, const VkDeviceSize* offsets,
                                              const VkDeviceSize* sizes, const VkDeviceSize* strides);
void bifrost_dynamic_cmd_set_depth_test_enable(BifrostDeviceDispatch* dev, VkCommandBuffer cmd, VkBool32 enable);
void bifrost_dynamic_cmd_set_depth_write_enable(BifrostDeviceDispatch* dev, VkCommandBuffer cmd, VkBool32 enable);
void bifrost_dynamic_cmd_set_depth_compare_op(BifrostDeviceDispatch* dev, VkCommandBuffer cmd, uint32_t compare_op);
void bifrost_dynamic_cmd_set_depth_bounds_test_enable(BifrostDeviceDispatch* dev, VkCommandBuffer cmd, VkBool32 enable);
void bifrost_dynamic_cmd_set_stencil_test_enable(BifrostDeviceDispatch* dev, VkCommandBuffer cmd, VkBool32 enable);
void bifrost_dynamic_cmd_set_stencil_op(BifrostDeviceDispatch* dev, VkCommandBuffer cmd, VkFlags face_mask,
                                        uint32_t fail_op, uint32_t pass_op, uint32_t depth_fail_op, uint32_t compare_op);
void bifrost_dynamic_cmd_set_stencil_compare_mask(BifrostDeviceDispatch* dev, VkCommandBuffer cmd, VkFlags face_mask, uint32_t compare_mask);
void bifrost_dynamic_cmd_set_stencil_write_mask(BifrostDeviceDispatch* dev, VkCommandBuffer cmd, VkFlags face_mask, uint32_t write_mask);
void bifrost_dynamic_cmd_set_stencil_reference(BifrostDeviceDispatch* dev, VkCommandBuffer cmd, VkFlags face_mask, uint32_t reference);

/* Module 2: Timeline-Safe BCn GPU Compute Transcoder + NEON XXH3 Disk Cache + CPU Reference */
VkResult bifrost_bcn_init_device(BifrostDeviceDispatch* dev);
void bifrost_bcn_destroy_device(BifrostDeviceDispatch* dev);
void bifrost_bcn_on_cmdbuf_reset(BifrostDeviceDispatch* dev, BifrostCmdBufState* st);
void bifrost_bcn_on_cmdbuf_free(BifrostDeviceDispatch* dev, BifrostCmdBufState* st);
void bifrost_bcn_on_queue_submit(
    BifrostDeviceDispatch* dev,
    VkQueue queue,
    uint32_t cmd_count,
    const VkCommandBuffer* cmds,
    VkFence app_fence,
    VkFence* out_substitute_fence);
void bifrost_bcn_poll_fences(BifrostDeviceDispatch* dev, bool device_is_idle);
void bifrost_bcn_on_fence_destroyed_or_reset(BifrostDeviceDispatch* dev, VkFence fence, bool was_signaled);
void bifrost_bcn_flush_disk_cache(BifrostDeviceDispatch* dev);

void bifrost_bcn_register_image(
    BifrostDeviceDispatch* dev,
    VkImage img,
    VkFormat orig_bcn_fmt,
    VkFormat actual_fmt,
    VkFlags create_flags,
    VkExtent3D extent,
    uint32_t mips,
    uint32_t layers);
void bifrost_bcn_unregister_image(BifrostDeviceDispatch* dev, VkImage img);
bool bifrost_bcn_lookup_image(BifrostDeviceDispatch* dev, VkImage img, VkFormat* out_orig_fmt, VkFormat* out_actual_fmt);
bool bifrost_bcn_intercept_copy_buffer_to_image(
    BifrostDeviceDispatch* dev,
    BifrostCmdBufState* cmd_state,
    VkBuffer srcBuffer,
    VkImage dstImage,
    VkImageLayout dstImageLayout,
    uint32_t regionCount,
    const VkBufferImageCopy* pRegions);
void bifrost_bcn_track_buffer(BifrostDeviceDispatch* dev, VkBuffer buf, VkDeviceSize size);
void bifrost_bcn_bind_buffer(BifrostDeviceDispatch* dev, VkBuffer buf, VkDeviceMemory mem, VkDeviceSize offset);
void bifrost_bcn_untrack_buffer(BifrostDeviceDispatch* dev, VkBuffer buf);
void bifrost_bcn_track_alloc_memory(BifrostDeviceDispatch* dev, VkDeviceMemory mem, VkDeviceSize size, uint32_t mem_type_idx);
void bifrost_bcn_track_free_memory(BifrostDeviceDispatch* dev, VkDeviceMemory mem);
void bifrost_bcn_track_map(BifrostDeviceDispatch* dev, VkDeviceMemory mem, VkDeviceSize offset, VkDeviceSize size, void* host_ptr);
void bifrost_bcn_track_unmap(BifrostDeviceDispatch* dev, VkDeviceMemory mem);

/* Clean-room C11 Reference CPU Decoder (Oracle & BIFROST_BCN_CPU_FALLBACK) */
void bifrost_cpu_decode_bcn_block_rgba8(VkFormat fmt, const uint8_t* block, uint32_t out_rgba8[16]);
void bifrost_cpu_decode_bc6h_block_fp16(const uint8_t block[16], bool is_signed, uint16_t out_rgba16f[16 * 4]);
uint32_t bifrost_pack_rgb9e5_from_fp16(uint16_t r_h, uint16_t g_h, uint16_t b_h);
void bifrost_cpu_decode_bcn_region(
    VkFormat orig_fmt,
    VkFormat target_fmt,
    const uint8_t* src_bytes,
    uint32_t width,
    uint32_t height,
    uint32_t slices,
    uint32_t row_length_texels,
    uint32_t image_height_texels,
    uint8_t* dst_bytes);

/* Module 3: Mali AFBC Restorer, Lazy Tile-SRAM Depth & Swapchain RenderPass Blitter */
VkResult bifrost_tbdr_init_device(BifrostDeviceDispatch* dev);
void bifrost_tbdr_destroy_device(BifrostDeviceDispatch* dev);
VkResult bifrost_afbc_create_image(
    BifrostDeviceDispatch* dev,
    const VkImageCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkImage* pImage);
void bifrost_tbdr_on_destroy_image(BifrostDeviceDispatch* dev, VkImage image);
VkResult bifrost_afbc_create_image_view(
    BifrostDeviceDispatch* dev,
    const VkImageViewCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkImageView* pView);
void bifrost_tbdr_filter_image_mem_reqs(
    BifrostDeviceDispatch* dev,
    VkImage image,
    VkMemoryRequirements* pMemoryRequirements);
VkResult bifrost_tbdr_allocate_memory(
    BifrostDeviceDispatch* dev,
    const VkMemoryAllocateInfo* pAllocateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkDeviceMemory* pMemory);
VkResult bifrost_tbdr_bind_image_memory(
    BifrostDeviceDispatch* dev,
    VkImage image,
    VkDeviceMemory memory,
    VkDeviceSize memoryOffset);
VkResult bifrost_tbdr_create_swapchain(
    BifrostDeviceDispatch* dev,
    const VkSwapchainCreateInfoKHR* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSwapchainKHR* pSwapchain);
void bifrost_tbdr_destroy_swapchain(
    BifrostDeviceDispatch* dev,
    VkSwapchainKHR swapchain,
    const VkAllocationCallbacks* pAllocator);
void bifrost_tbdr_register_swapchain_images(BifrostDeviceDispatch* dev, VkSwapchainKHR swapchain, VkFormat format, VkExtent2D extent);
bool bifrost_tbdr_is_swapchain_image(BifrostDeviceDispatch* dev, VkImage image);
bool bifrost_tbdr_intercept_swapchain_blit(
    BifrostDeviceDispatch* dev,
    BifrostCmdBufState* cmd_state,
    VkImage srcImage,
    VkImageLayout srcImageLayout,
    VkImage dstImage,
    VkImageLayout dstImageLayout,
    uint32_t regionCount,
    const VkImageBlit* pRegions,
    VkFilter filter);

/* Module 4: SSA Taint-Analyzed Valhall SPIR-V Patcher & Atomic Disk Cache */
VkResult bifrost_spirv_create_shader_module(
    BifrostDeviceDispatch* dev,
    const VkShaderModuleCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkShaderModule* pShaderModule);

uint32_t* bifrost_patch_spirv_words_ex(
    const uint32_t* words,
    size_t word_count,
    bool inject_barriers,
    bool apply_fp16_relaxed,
    size_t* out_word_count,
    uint32_t* out_barriers_added,
    uint32_t* out_fp16_added,
    uint32_t* out_tainted_skipped);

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
