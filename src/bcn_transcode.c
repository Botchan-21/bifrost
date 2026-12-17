#include "../include/bifrost/bifrost.h"
#include "../include/bifrost/xxh3.h"
#include "../shaders/generated/bifrost_shaders_spv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_TRACKED_BCN_IMAGES  1024
#define MAX_TRACKED_BUFFERS     2048
#define MAX_TRACKED_MEMORIES    1024
#define MAX_SCRATCH_SLABS       256
#define MAX_PENDING_CACHE_SAVES 128
#define VK_PIPELINE_BIND_POINT_COMPUTE 1U

typedef enum BifrostBcnPipeId {
    BCN_PIPE_BC1_ETC2 = 0,
    BCN_PIPE_BC3_ETC2_EAC = 1,
    BCN_PIPE_BC45_EAC = 2,
    BCN_PIPE_BC6H_RGBA8 = 3,
    BCN_PIPE_BC7_RGBA8 = 4,
    BCN_PIPE_COUNT = 5
} BifrostBcnPipeId;

typedef struct BcnTrackedImage {
    VkImage image;
    VkFormat orig_fmt;
    VkFormat actual_fmt;
    VkExtent3D extent;
    uint32_t mips;
    uint32_t layers;
} BcnTrackedImage;

typedef struct BcnTrackedBuffer {
    VkBuffer buffer;
    VkDeviceSize size;
    VkDeviceMemory memory;
    VkDeviceSize mem_offset;
} BcnTrackedBuffer;

typedef struct BcnTrackedMemory {
    VkDeviceMemory memory;
    VkDeviceSize map_offset;
    uint8_t* host_ptr;
} BcnTrackedMemory;

typedef struct BcnScratchSlab {
    VkBuffer buffer;
    VkDeviceMemory memory;
    void* mapped;
    VkDeviceSize size;
    uint64_t last_use_tick;
    bool in_use;
} BcnScratchSlab;

typedef struct BcnPendingCacheSave {
    bool active;
    uint64_t hash;
    const void* mapped_src;
    size_t byte_len;
} BcnPendingCacheSave;

typedef struct BifrostBcnContext {
    pthread_mutex_t lock;
    bool initialized;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout pipe_layout;
    VkShaderModule modules[BCN_PIPE_COUNT];
    VkPipeline pipelines[BCN_PIPE_COUNT];
    VkDescriptorPool desc_pool;
    uint32_t desc_cursor;
    VkDescriptorSet desc_ring[256];

    BcnTrackedImage images[MAX_TRACKED_BCN_IMAGES];
    BcnTrackedBuffer buffers[MAX_TRACKED_BUFFERS];
    BcnTrackedMemory memories[MAX_TRACKED_MEMORIES];

    BcnScratchSlab slabs[MAX_SCRATCH_SLABS];
    uint64_t tick;
    uint64_t total_slab_bytes;

    BcnPendingCacheSave pending_saves[MAX_PENDING_CACHE_SAVES];
} BifrostBcnContext;

typedef struct BcnPushEtc {
    uint32_t blocks_x;
    uint32_t blocks_y;
    uint32_t src_word_offset;
    uint32_t dst_word_offset;
    uint32_t flags;
} BcnPushEtc;

typedef struct BcnPushRgba {
    uint32_t width;
    uint32_t height;
    uint32_t blocks_x;
    uint32_t blocks_y;
    uint32_t src_block_offset;
    uint32_t dst_pixel_offset;
    uint32_t is_signed;
} BcnPushRgba;

static int find_host_visible_mem_type(const BifrostDeviceDispatch* dev, uint32_t type_bits) {
    VkFlags ideal = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < dev->mem_props.memoryTypeCount; i++) {
        if ((type_bits & (1U << i)) && ((dev->mem_props.memoryTypes[i].propertyFlags & ideal) == ideal)) {
            return (int)i;
        }
    }
    for (uint32_t i = 0; i < dev->mem_props.memoryTypeCount; i++) {
        if ((type_bits & (1U << i)) && (dev->mem_props.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
            return (int)i;
        }
    }
    return -1;
}

static VkResult ensure_bcn_pipelines_locked(BifrostDeviceDispatch* dev, BifrostBcnContext* ctx) {
    if (ctx->initialized) return VK_SUCCESS;

    VkDescriptorSetLayoutBinding bindings[2];
    memset(bindings, 0, sizeof(bindings));
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

    VkDescriptorSetLayoutCreateInfo dsl_ci = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2, bindings
    };
    VkResult res = dev->CreateDescriptorSetLayout(dev->device, &dsl_ci, NULL, &ctx->dsl);
    if (res != VK_SUCCESS) return res;

    VkPushConstantRange pcr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 32 };
    VkPipelineLayoutCreateInfo pl_ci = {
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &ctx->dsl, 1, &pcr
    };
    res = dev->CreatePipelineLayout(dev->device, &pl_ci, NULL, &ctx->pipe_layout);
    if (res != VK_SUCCESS) return res;

    const struct { const uint32_t* code; size_t size; } spvs[BCN_PIPE_COUNT] = {
        { kBifrostSpv_bc1_to_etc2,     sizeof(kBifrostSpv_bc1_to_etc2) },
        { kBifrostSpv_bc3_to_etc2_eac, sizeof(kBifrostSpv_bc3_to_etc2_eac) },
        { kBifrostSpv_bc45_to_eac,     sizeof(kBifrostSpv_bc45_to_eac) },
        { kBifrostSpv_bc6h_decode,     sizeof(kBifrostSpv_bc6h_decode) },
        { kBifrostSpv_bc7_decode,      sizeof(kBifrostSpv_bc7_decode) }
    };

    VkComputePipelineCreateInfo cp_cis[BCN_PIPE_COUNT];
    memset(cp_cis, 0, sizeof(cp_cis));

    for (int i = 0; i < BCN_PIPE_COUNT; i++) {
        VkShaderModuleCreateInfo sm_ci = {
            VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, spvs[i].size, spvs[i].code
        };
        res = dev->CreateShaderModule(dev->device, &sm_ci, NULL, &ctx->modules[i]);
        if (res != VK_SUCCESS) return res;

        cp_cis[i].sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cp_cis[i].stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cp_cis[i].stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cp_cis[i].stage.module = ctx->modules[i];
        cp_cis[i].stage.pName = "main";
        cp_cis[i].layout = ctx->pipe_layout;
    }

    res = dev->CreateComputePipelines(dev->device, VK_NULL_HANDLE, BCN_PIPE_COUNT, cp_cis, NULL, ctx->pipelines);
    if (res != VK_SUCCESS) return res;

    VkDescriptorPoolSize pool_sz = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 512 };
    VkDescriptorPoolCreateInfo dp_ci = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 256, 1, &pool_sz
    };
    res = dev->CreateDescriptorPool(dev->device, &dp_ci, NULL, &ctx->desc_pool);
    if (res != VK_SUCCESS) return res;

    VkDescriptorSetLayout layouts[256];
    for (int i = 0; i < 256; i++) layouts[i] = ctx->dsl;
    VkDescriptorSetAllocateInfo ds_ai = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, ctx->desc_pool, 256, layouts
    };
    res = dev->AllocateDescriptorSets(dev->device, &ds_ai, ctx->desc_ring);
    if (res != VK_SUCCESS) return res;

    ctx->initialized = true;
    bifrost_logi("Initialized 5 Valhall Warp-16 BCn->ETC2/EAC/RGBA8 GPU compute pipelines on %s", dev->device_name);
    return VK_SUCCESS;
}

VkResult bifrost_bcn_init_device(BifrostDeviceDispatch* dev) {
    BifrostBcnContext* ctx = (BifrostBcnContext*)calloc(1, sizeof(BifrostBcnContext));
    if (!ctx) return VK_ERROR_OUT_OF_HOST_MEMORY;
    pthread_mutex_init(&ctx->lock, NULL);
    dev->bcn_ctx = ctx;
    return VK_SUCCESS;
}

static void flush_pending_cache_saves_locked(BifrostBcnContext* ctx) {
    if (!g_bifrost_cfg.cache_dir[0]) return;
    for (int i = 0; i < MAX_PENDING_CACHE_SAVES; i++) {
        if (!ctx->pending_saves[i].active) continue;
        char path[640];
        snprintf(path, sizeof(path), "%s/bcn_%016llx.bin",
            g_bifrost_cfg.cache_dir, (unsigned long long)ctx->pending_saves[i].hash);
        char tmp_path[660];
        snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
        FILE* f = fopen(tmp_path, "wb");
        if (f) {
            uint64_t magic_len[2] = { 0x4249465242434E31ULL, (uint64_t)ctx->pending_saves[i].byte_len };
            fwrite(magic_len, sizeof(uint64_t), 2, f);
            fwrite(ctx->pending_saves[i].mapped_src, 1, ctx->pending_saves[i].byte_len, f);
            fclose(f);
            rename(tmp_path, path);
        }
        ctx->pending_saves[i].active = false;
    }
}

void bifrost_bcn_destroy_device(BifrostDeviceDispatch* dev) {
    BifrostBcnContext* ctx = dev->bcn_ctx;
    if (!ctx) return;

    pthread_mutex_lock(&ctx->lock);
    flush_pending_cache_saves_locked(ctx);

    for (int i = 0; i < MAX_SCRATCH_SLABS; i++) {
        if (ctx->slabs[i].buffer) {
            if (ctx->slabs[i].mapped) dev->UnmapMemory(dev->device, ctx->slabs[i].memory);
            dev->DestroyBuffer(dev->device, ctx->slabs[i].buffer, NULL);
            dev->FreeMemory(dev->device, ctx->slabs[i].memory, NULL);
        }
    }
    if (ctx->initialized) {
        if (ctx->desc_pool) dev->DestroyDescriptorPool(dev->device, ctx->desc_pool, NULL);
        for (int i = 0; i < BCN_PIPE_COUNT; i++) {
            if (ctx->pipelines[i]) dev->DestroyPipeline(dev->device, ctx->pipelines[i], NULL);
            if (ctx->modules[i]) dev->DestroyShaderModule(dev->device, ctx->modules[i], NULL);
        }
        if (ctx->pipe_layout) dev->DestroyPipelineLayout(dev->device, ctx->pipe_layout, NULL);
        if (ctx->dsl) dev->DestroyDescriptorSetLayout(dev->device, ctx->dsl, NULL);
    }
    pthread_mutex_unlock(&ctx->lock);
    pthread_mutex_destroy(&ctx->lock);
    free(ctx);
    dev->bcn_ctx = NULL;
}

void bifrost_bcn_register_image(
    BifrostDeviceDispatch* dev,
    VkImage img,
    VkFormat orig_bcn_fmt,
    VkFormat actual_fmt,
    VkExtent3D extent,
    uint32_t mips,
    uint32_t layers) {
    if (!dev->bcn_ctx) return;
    pthread_mutex_lock(&dev->bcn_ctx->lock);
    for (int i = 0; i < MAX_TRACKED_BCN_IMAGES; i++) {
        if (dev->bcn_ctx->images[i].image == VK_NULL_HANDLE || dev->bcn_ctx->images[i].image == img) {
            dev->bcn_ctx->images[i].image = img;
            dev->bcn_ctx->images[i].orig_fmt = orig_bcn_fmt;
            dev->bcn_ctx->images[i].actual_fmt = actual_fmt;
            dev->bcn_ctx->images[i].extent = extent;
            dev->bcn_ctx->images[i].mips = mips;
            dev->bcn_ctx->images[i].layers = layers;
            break;
        }
    }
    pthread_mutex_unlock(&dev->bcn_ctx->lock);
}

void bifrost_bcn_unregister_image(BifrostDeviceDispatch* dev, VkImage img) {
    if (!dev->bcn_ctx || !img) return;
    pthread_mutex_lock(&dev->bcn_ctx->lock);
    for (int i = 0; i < MAX_TRACKED_BCN_IMAGES; i++) {
        if (dev->bcn_ctx->images[i].image == img) {
            dev->bcn_ctx->images[i].image = VK_NULL_HANDLE;
            break;
        }
    }
    pthread_mutex_unlock(&dev->bcn_ctx->lock);
}

bool bifrost_bcn_lookup_image(BifrostDeviceDispatch* dev, VkImage img, VkFormat* out_orig_fmt, VkFormat* out_actual_fmt) {
    if (!dev->bcn_ctx || !img) return false;
    bool found = false;
    pthread_mutex_lock(&dev->bcn_ctx->lock);
    for (int i = 0; i < MAX_TRACKED_BCN_IMAGES; i++) {
        if (dev->bcn_ctx->images[i].image == img) {
            if (out_orig_fmt) *out_orig_fmt = dev->bcn_ctx->images[i].orig_fmt;
            if (out_actual_fmt) *out_actual_fmt = dev->bcn_ctx->images[i].actual_fmt;
            found = true;
            break;
        }
    }
    pthread_mutex_unlock(&dev->bcn_ctx->lock);
    return found;
}

void bifrost_bcn_track_buffer(BifrostDeviceDispatch* dev, VkBuffer buf, VkDeviceSize size) {
    if (!dev->bcn_ctx || !buf) return;
    pthread_mutex_lock(&dev->bcn_ctx->lock);
    for (int i = 0; i < MAX_TRACKED_BUFFERS; i++) {
        if (dev->bcn_ctx->buffers[i].buffer == VK_NULL_HANDLE || dev->bcn_ctx->buffers[i].buffer == buf) {
            dev->bcn_ctx->buffers[i].buffer = buf;
            dev->bcn_ctx->buffers[i].size = size;
            dev->bcn_ctx->buffers[i].memory = VK_NULL_HANDLE;
            dev->bcn_ctx->buffers[i].mem_offset = 0;
            break;
        }
    }
    pthread_mutex_unlock(&dev->bcn_ctx->lock);
}

void bifrost_bcn_bind_buffer(BifrostDeviceDispatch* dev, VkBuffer buf, VkDeviceMemory mem, VkDeviceSize offset) {
    if (!dev->bcn_ctx || !buf) return;
    pthread_mutex_lock(&dev->bcn_ctx->lock);
    for (int i = 0; i < MAX_TRACKED_BUFFERS; i++) {
        if (dev->bcn_ctx->buffers[i].buffer == buf) {
            dev->bcn_ctx->buffers[i].memory = mem;
            dev->bcn_ctx->buffers[i].mem_offset = offset;
            break;
        }
    }
    pthread_mutex_unlock(&dev->bcn_ctx->lock);
}

void bifrost_bcn_untrack_buffer(BifrostDeviceDispatch* dev, VkBuffer buf) {
    if (!dev->bcn_ctx || !buf) return;
    pthread_mutex_lock(&dev->bcn_ctx->lock);
    for (int i = 0; i < MAX_TRACKED_BUFFERS; i++) {
        if (dev->bcn_ctx->buffers[i].buffer == buf) {
            dev->bcn_ctx->buffers[i].buffer = VK_NULL_HANDLE;
            break;
        }
    }
    pthread_mutex_unlock(&dev->bcn_ctx->lock);
}

void bifrost_bcn_track_map(BifrostDeviceDispatch* dev, VkDeviceMemory mem, VkDeviceSize offset, void* host_ptr) {
    if (!dev->bcn_ctx || !mem) return;
    pthread_mutex_lock(&dev->bcn_ctx->lock);
    for (int i = 0; i < MAX_TRACKED_MEMORIES; i++) {
        if (dev->bcn_ctx->memories[i].memory == VK_NULL_HANDLE || dev->bcn_ctx->memories[i].memory == mem) {
            dev->bcn_ctx->memories[i].memory = mem;
            dev->bcn_ctx->memories[i].map_offset = offset;
            dev->bcn_ctx->memories[i].host_ptr = (uint8_t*)host_ptr;
            break;
        }
    }
    pthread_mutex_unlock(&dev->bcn_ctx->lock);
}

void bifrost_bcn_track_unmap(BifrostDeviceDispatch* dev, VkDeviceMemory mem) {
    if (!dev->bcn_ctx || !mem) return;
    /* Flush any completed GPU->Disk cache writes opportunistically before memory lifecycle shifts */
    pthread_mutex_lock(&dev->bcn_ctx->lock);
    for (int i = 0; i < MAX_TRACKED_MEMORIES; i++) {
        if (dev->bcn_ctx->memories[i].memory == mem) {
            dev->bcn_ctx->memories[i].memory = VK_NULL_HANDLE;
            dev->bcn_ctx->memories[i].host_ptr = NULL;
            break;
        }
    }
    pthread_mutex_unlock(&dev->bcn_ctx->lock);
}

static const uint8_t* resolve_buffer_host_ptr_locked(BifrostBcnContext* ctx, VkBuffer buf, VkDeviceSize byte_offset) {
    for (int i = 0; i < MAX_TRACKED_BUFFERS; i++) {
        if (ctx->buffers[i].buffer == buf && ctx->buffers[i].memory != VK_NULL_HANDLE) {
            VkDeviceMemory mem = ctx->buffers[i].memory;
            VkDeviceSize total_off = ctx->buffers[i].mem_offset + byte_offset;
            for (int m = 0; m < MAX_TRACKED_MEMORIES; m++) {
                if (ctx->memories[m].memory == mem && ctx->memories[m].host_ptr != NULL) {
                    if (total_off >= ctx->memories[m].map_offset) {
                        return ctx->memories[m].host_ptr + (total_off - ctx->memories[m].map_offset);
                    }
                }
            }
        }
    }
    return NULL;
}

/* Allocates or recycles a scratch buffer within the 384 MB LRU budget */
static BcnScratchSlab* acquire_scratch_slab_locked(BifrostDeviceDispatch* dev, BifrostBcnContext* ctx, VkDeviceSize needed_bytes) {
    VkDeviceSize aligned = (needed_bytes + 4095ULL) & ~4095ULL;
    ctx->tick++;

    /* Evict oldest slabs if adding `aligned` would exceed the 384 MB LRU budget */
    while (ctx->total_slab_bytes + aligned > g_bifrost_cfg.lru_budget_bytes) {
        int oldest = -1;
        uint64_t best_tick = ~0ULL;
        for (int i = 0; i < MAX_SCRATCH_SLABS; i++) {
            if (ctx->slabs[i].buffer != VK_NULL_HANDLE && ctx->slabs[i].last_use_tick < best_tick) {
                best_tick = ctx->slabs[i].last_use_tick;
                oldest = i;
            }
        }
        if (oldest < 0) break;
        dev->DeviceWaitIdle(dev->device);
        flush_pending_cache_saves_locked(ctx);
        if (ctx->slabs[oldest].mapped) dev->UnmapMemory(dev->device, ctx->slabs[oldest].memory);
        dev->DestroyBuffer(dev->device, ctx->slabs[oldest].buffer, NULL);
        dev->FreeMemory(dev->device, ctx->slabs[oldest].memory, NULL);
        ctx->total_slab_bytes -= ctx->slabs[oldest].size;
        memset(&ctx->slabs[oldest], 0, sizeof(BcnScratchSlab));
        atomic_fetch_add(&g_bifrost_telemetry.bcn_lru_evictions, 1);
    }

    int free_slot = -1;
    for (int i = 0; i < MAX_SCRATCH_SLABS; i++) {
        if (ctx->slabs[i].buffer == VK_NULL_HANDLE) {
            free_slot = i;
            break;
        }
    }
    if (free_slot < 0) {
        /* Recycle oldest slot after idle sync */
        dev->DeviceWaitIdle(dev->device);
        flush_pending_cache_saves_locked(ctx);
        free_slot = 0;
        for (int i = 1; i < MAX_SCRATCH_SLABS; i++) {
            if (ctx->slabs[i].last_use_tick < ctx->slabs[free_slot].last_use_tick) free_slot = i;
        }
        if (ctx->slabs[free_slot].mapped) dev->UnmapMemory(dev->device, ctx->slabs[free_slot].memory);
        dev->DestroyBuffer(dev->device, ctx->slabs[free_slot].buffer, NULL);
        dev->FreeMemory(dev->device, ctx->slabs[free_slot].memory, NULL);
        ctx->total_slab_bytes -= ctx->slabs[free_slot].size;
        memset(&ctx->slabs[free_slot], 0, sizeof(BcnScratchSlab));
        atomic_fetch_add(&g_bifrost_telemetry.bcn_lru_evictions, 1);
    }

    VkBufferCreateInfo bci = {
        VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, aligned,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        0, 0, NULL
    };
    VkBuffer buf = VK_NULL_HANDLE;
    if (dev->CreateBuffer(dev->device, &bci, NULL, &buf) != VK_SUCCESS) return NULL;

    VkMemoryRequirements req;
    dev->GetBufferMemoryRequirements(dev->device, buf, &req);
    int mem_idx = find_host_visible_mem_type(dev, req.memoryTypeBits);
    if (mem_idx < 0) {
        dev->DestroyBuffer(dev->device, buf, NULL);
        return NULL;
    }

    VkMemoryAllocateInfo mai = {
        VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, (uint32_t)mem_idx
    };
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (dev->AllocateMemory(dev->device, &mai, NULL, &mem) != VK_SUCCESS) {
        dev->DestroyBuffer(dev->device, buf, NULL);
        return NULL;
    }
    dev->BindBufferMemory(dev->device, buf, mem, 0);
    void* mapped = NULL;
    dev->MapMemory(dev->device, mem, 0, aligned, 0, &mapped);

    ctx->slabs[free_slot].buffer = buf;
    ctx->slabs[free_slot].memory = mem;
    ctx->slabs[free_slot].mapped = mapped;
    ctx->slabs[free_slot].size = aligned;
    ctx->slabs[free_slot].last_use_tick = ctx->tick;
    ctx->slabs[free_slot].in_use = true;
    ctx->total_slab_bytes += aligned;
    atomic_store(&g_bifrost_telemetry.bcn_lru_current_bytes, ctx->total_slab_bytes);
    return &ctx->slabs[free_slot];
}

static bool try_load_disk_cache(uint64_t hash, void* dst_mapped, size_t expected_len) {
    if (!g_bifrost_cfg.cache_dir[0] || !dst_mapped) return false;
    char path[640];
    snprintf(path, sizeof(path), "%s/bcn_%016llx.bin", g_bifrost_cfg.cache_dir, (unsigned long long)hash);
    FILE* f = fopen(path, "rb");
    if (!f) return false;

    uint64_t hdr[2] = {0, 0};
    if (fread(hdr, sizeof(uint64_t), 2, f) != 2 ||
        hdr[0] != 0x4249465242434E31ULL ||
        hdr[1] != (uint64_t)expected_len) {
        fclose(f);
        return false;
    }
    size_t got = fread(dst_mapped, 1, expected_len, f);
    fclose(f);
    return (got == expected_len);
}

static void enqueue_disk_cache_save_locked(BifrostBcnContext* ctx, uint64_t hash, const void* mapped_ptr, size_t byte_len) {
    if (!g_bifrost_cfg.cache_dir[0] || !mapped_ptr) return;
    for (int i = 0; i < MAX_PENDING_CACHE_SAVES; i++) {
        if (!ctx->pending_saves[i].active) {
            ctx->pending_saves[i].active = true;
            ctx->pending_saves[i].hash = hash;
            ctx->pending_saves[i].mapped_src = mapped_ptr;
            ctx->pending_saves[i].byte_len = byte_len;
            return;
        }
    }
}

void bifrost_bcn_flush_disk_cache(BifrostDeviceDispatch* dev) {
    if (!dev || !dev->bcn_ctx) return;
    pthread_mutex_lock(&dev->bcn_ctx->lock);
    flush_pending_cache_saves_locked(dev->bcn_ctx);
    pthread_mutex_unlock(&dev->bcn_ctx->lock);
}

bool bifrost_bcn_intercept_copy_buffer_to_image(
    BifrostDeviceDispatch* dev,
    VkCommandBuffer cmd,
    VkBuffer srcBuffer,
    VkImage dstImage,
    VkImageLayout dstImageLayout,
    uint32_t regionCount,
    const VkBufferImageCopy* pRegions) {
    VkFormat orig_fmt = VK_FORMAT_UNDEFINED;
    VkFormat actual_fmt = VK_FORMAT_UNDEFINED;
    if (!bifrost_bcn_lookup_image(dev, dstImage, &orig_fmt, &actual_fmt)) {
        return false;
    }

    BifrostBcnContext* ctx = dev->bcn_ctx;
    pthread_mutex_lock(&ctx->lock);

    if (ensure_bcn_pipelines_locked(dev, ctx) != VK_SUCCESS) {
        pthread_mutex_unlock(&ctx->lock);
        return false;
    }

    bool target_is_rgba8 = (actual_fmt == VK_FORMAT_R8G8B8A8_UNORM || actual_fmt == VK_FORMAT_R8G8B8A8_SRGB);
    uint32_t src_blk_bytes = bifrost_bcn_block_bytes(orig_fmt);

    for (uint32_t r = 0; r < regionCount; r++) {
        const VkBufferImageCopy* reg = &pRegions[r];
        uint32_t w = reg->imageExtent.width;
        uint32_t h = reg->imageExtent.height;
        uint32_t layers = (reg->imageSubresource.layerCount > 0) ? reg->imageSubresource.layerCount : 1U;
        uint32_t bx = (w + 3U) / 4U;
        uint32_t by = ((h + 3U) / 4U) * layers;
        uint32_t total_blocks = bx * by;

        size_t src_byte_len = (size_t)total_blocks * (size_t)src_blk_bytes;
        size_t dst_byte_len = target_is_rgba8
            ? ((size_t)w * (size_t)h * (size_t)layers * 4ULL)
            : src_byte_len; /* 1:1 exact block byte size for ETC2/EAC! */

        BcnScratchSlab* slab = acquire_scratch_slab_locked(dev, ctx, dst_byte_len);
        if (!slab) continue;

        /* Check XXH3 Persistent Disk Cache if staging buffer host pointer is known */
        uint64_t content_hash = 0;
        bool cache_hit = false;
        const uint8_t* src_host = resolve_buffer_host_ptr_locked(ctx, srcBuffer, reg->bufferOffset);
        if (src_host && g_bifrost_cfg.cache_dir[0]) {
            uint64_t seed = ((uint64_t)orig_fmt << 32) | ((uint64_t)actual_fmt << 16) | ((uint64_t)w ^ ((uint64_t)h << 8));
            content_hash = bifrost_hash64(src_host, src_byte_len, seed);
            if (try_load_disk_cache(content_hash, slab->mapped, dst_byte_len)) {
                cache_hit = true;
                atomic_fetch_add(&g_bifrost_telemetry.bcn_disk_cache_hits, 1);
            } else {
                atomic_fetch_add(&g_bifrost_telemetry.bcn_disk_cache_misses, 1);
            }
        }

        if (!cache_hit) {
            /* Select matching Valhall Warp-16 Compute Pipeline */
            BifrostBcnPipeId pipe_id = BCN_PIPE_BC1_ETC2;
            uint32_t flags = 0;
            if (!target_is_rgba8) {
                if (orig_fmt >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && orig_fmt <= VK_FORMAT_BC1_RGBA_SRGB_BLOCK) {
                    pipe_id = BCN_PIPE_BC1_ETC2;
                    if (orig_fmt == VK_FORMAT_BC1_RGBA_UNORM_BLOCK || orig_fmt == VK_FORMAT_BC1_RGBA_SRGB_BLOCK) {
                        flags |= 1U; /* punchthrough 1-bit alpha */
                    }
                } else if (orig_fmt == VK_FORMAT_BC2_UNORM_BLOCK || orig_fmt == VK_FORMAT_BC2_SRGB_BLOCK) {
                    pipe_id = BCN_PIPE_BC3_ETC2_EAC;
                    flags |= 2U; /* explicit 4-bit alpha */
                } else if (orig_fmt == VK_FORMAT_BC3_UNORM_BLOCK || orig_fmt == VK_FORMAT_BC3_SRGB_BLOCK) {
                    pipe_id = BCN_PIPE_BC3_ETC2_EAC;
                } else if (orig_fmt == VK_FORMAT_BC4_UNORM_BLOCK || orig_fmt == VK_FORMAT_BC4_SNORM_BLOCK) {
                    pipe_id = BCN_PIPE_BC45_EAC;
                } else {
                    pipe_id = BCN_PIPE_BC45_EAC;
                    flags |= 1U; /* BC5 2-channel */
                }
            } else {
                if (orig_fmt == VK_FORMAT_BC6H_UFLOAT_BLOCK || orig_fmt == VK_FORMAT_BC6H_SFLOAT_BLOCK) {
                    pipe_id = BCN_PIPE_BC6H_RGBA8;
                    flags = (orig_fmt == VK_FORMAT_BC6H_SFLOAT_BLOCK) ? 1U : 0U;
                } else {
                    pipe_id = BCN_PIPE_BC7_RGBA8;
                }
            }

            VkDescriptorSet ds = ctx->desc_ring[ctx->desc_cursor & 255U];
            ctx->desc_cursor++;

            VkDescriptorBufferInfo src_dbi = { srcBuffer, 0, VK_WHOLE_SIZE };
            VkDescriptorBufferInfo dst_dbi = { slab->buffer, 0, dst_byte_len };
            VkWriteDescriptorSet writes[2];
            memset(writes, 0, sizeof(writes));
            writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[0].dstSet = ds;
            writes[0].dstBinding = 0;
            writes[0].descriptorCount = 1;
            writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[0].pBufferInfo = &src_dbi;

            writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[1].dstSet = ds;
            writes[1].dstBinding = 1;
            writes[1].descriptorCount = 1;
            writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[1].pBufferInfo = &dst_dbi;

            dev->UpdateDescriptorSets(dev->device, 2, writes, 0, NULL);

            VkMemoryBarrier pre_mb = {
                VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL,
                VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT
            };
            dev->CmdPipelineBarrier(
                cmd,
                VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                0, 1, &pre_mb, 0, NULL, 0, NULL);

            dev->CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx->pipelines[pipe_id]);
            dev->CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx->pipe_layout, 0, 1, &ds, 0, NULL);

            if (!target_is_rgba8) {
                BcnPushEtc pc_etc = {
                    bx, by,
                    (uint32_t)(reg->bufferOffset / 4ULL),
                    0U,
                    flags
                };
                dev->CmdPushConstants(cmd, ctx->pipe_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc_etc), &pc_etc);
                atomic_fetch_add(&g_bifrost_telemetry.bcn_blocks_transcoded_etc2, total_blocks);
            } else {
                BcnPushRgba pc_rgba = {
                    w, h * layers, bx, by,
                    (uint32_t)(reg->bufferOffset / 16ULL),
                    0U,
                    flags
                };
                dev->CmdPushConstants(cmd, ctx->pipe_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc_rgba), &pc_rgba);
                atomic_fetch_add(&g_bifrost_telemetry.bcn_blocks_decoded_rgba8, total_blocks);
            }

            /* Each workgroup is 4x4 = 16 threads (1 exact Valhall warp) */
            dev->CmdDispatch(cmd, (bx + 3U) / 4U, (by + 3U) / 4U, 1U);

            VkMemoryBarrier post_mb = {
                VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL,
                VK_ACCESS_SHADER_WRITE_BIT,
                VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_HOST_READ_BIT
            };
            dev->CmdPipelineBarrier(
                cmd,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                0, 1, &post_mb, 0, NULL, 0, NULL);

            if (content_hash != 0 && slab->mapped != NULL) {
                enqueue_disk_cache_save_locked(ctx, content_hash, slab->mapped, dst_byte_len);
            }
        }

        VkBufferImageCopy out_reg = *reg;
        out_reg.bufferOffset = 0;
        out_reg.bufferRowLength = 0;
        out_reg.bufferImageHeight = 0;
        dev->CmdCopyBufferToImage(cmd, slab->buffer, dstImage, dstImageLayout, 1, &out_reg);
    }

    pthread_mutex_unlock(&ctx->lock);
    return true;
}
