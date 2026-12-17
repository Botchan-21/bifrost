#include "../include/bifrost/bifrost.h"
#include "../include/bifrost/xxh3.h"
#include "../shaders/generated/bifrost_shaders_spv.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define BCN_CACHE_MAGIC_V2       0x324E434252464942ULL /* "BIFRBCN2" */
#define BCN_DEFAULT_ARENA_BYTES  (16ULL * 1024ULL * 1024ULL)
#define BCN_DESC_SETS_PER_CHUNK  64U
#define BCN_MAX_ARENAS           128
#define BCN_MAX_INFLIGHT_SUBS    256
#define BCN_MAX_POOLED_FENCES    64

typedef enum BifrostBcnPipeId {
    BCN_PIPE_BC1_ETC2 = 0,
    BCN_PIPE_BC3_ETC2_EAC = 1,
    BCN_PIPE_BC45_EAC = 2,
    BCN_PIPE_BC123_RGBA8 = 3,
    BCN_PIPE_BC45_RGBA8 = 4,
    BCN_PIPE_BC6H_DECODE = 5,
    BCN_PIPE_BC7_RGBA8 = 6,
    BCN_PIPE_COUNT = 7
} BifrostBcnPipeId;

typedef struct BcnTrackedImage {
    VkImage image;
    VkFormat orig_fmt;
    VkFormat actual_fmt;
    VkFlags create_flags;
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
    VkDeviceSize alloc_size;
    uint32_t mem_type_idx;
    bool is_coherent;
    bool is_mapped;
    VkDeviceSize map_offset;
    VkDeviceSize map_size;
    uint8_t* host_ptr;
} BcnTrackedMemory;

typedef struct BcnScratchArena {
    VkBuffer buffer;
    VkDeviceMemory memory;
    uint8_t* mapped;
    VkDeviceSize capacity;
    VkDeviceSize cursor;
    bool is_coherent;
    uint32_t recording_refcount;
    uint64_t retire_serial;
    uint64_t last_use_tick;
} BcnScratchArena;

typedef struct BcnDescChunk {
    VkDescriptorPool pool;
    VkDescriptorSet sets[BCN_DESC_SETS_PER_CHUNK];
    uint32_t used;
    uint64_t retire_serial;
    struct BcnDescChunk* next;
} BcnDescChunk;

typedef struct BcnSaveItem {
    uint64_t hash;
    int arena_idx;
    VkDeviceSize offset;
    size_t byte_len;
    uint32_t orig_fmt;
    uint32_t actual_fmt;
    uint64_t submit_serial;
    struct BcnSaveItem* next;
} BcnSaveItem;

typedef struct BifrostBcnCmdData {
    BcnDescChunk* desc_chunks;
    BcnSaveItem* rec_saves_head;
    BcnSaveItem* rec_saves_tail;
    uint8_t arena_touched[BCN_MAX_ARENAS];
    uint64_t last_submit_serial;
    bool has_bcn_gpu_work;
} BifrostBcnCmdData;

typedef struct BcnInflightSubmit {
    bool active;
    uint64_t serial;
    VkFence fence;
    bool owns_internal_fence;
} BcnInflightSubmit;

typedef struct BcnCacheHeaderV2 {
    uint64_t magic;
    uint32_t abi_version;
    uint32_t orig_fmt;
    uint32_t actual_fmt;
    uint32_t reserved;
    uint64_t payload_bytes;
} BcnCacheHeaderV2;

typedef struct BifrostBcnContext {
    pthread_mutex_t lock;
    bool initialized;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout pipe_layout;
    VkShaderModule modules[BCN_PIPE_COUNT];
    VkPipeline pipelines[BCN_PIPE_COUNT];

    BifrostHandleMap image_map;
    BifrostHandleMap buffer_map;
    BifrostHandleMap memory_map;

    BcnScratchArena arenas[BCN_MAX_ARENAS];
    uint64_t tick;
    uint64_t total_arena_bytes;

    BcnDescChunk* free_desc_chunks;
    BcnSaveItem* inflight_saves_head;
    BcnSaveItem* inflight_saves_tail;

    uint64_t next_submit_serial;
    uint64_t completed_serial;
    BcnInflightSubmit inflight_subs[BCN_MAX_INFLIGHT_SUBS];
    VkFence fence_pool[BCN_MAX_POOLED_FENCES];
    uint32_t fence_pool_count;
    uint32_t disk_writes_since_prune;
} BifrostBcnContext;

typedef struct BcnPushEtc {
    uint32_t blocks_x;
    uint32_t blocks_y;
    uint32_t slices;
    uint32_t src_word_offset;
    uint32_t src_row_blocks;
    uint32_t src_slice_blocks;
    uint32_t dst_word_offset;
    uint32_t flags;
} BcnPushEtc;

typedef struct BcnPushDecode {
    uint32_t width;
    uint32_t height;
    uint32_t slices;
    uint32_t blocks_x;
    uint32_t blocks_y;
    uint32_t src_word_offset;
    uint32_t src_row_blocks;
    uint32_t src_slice_blocks;
    uint32_t dst_word_offset;
    uint32_t flags;
} BcnPushDecode;

static int find_host_visible_mem_type(const BifrostDeviceDispatch* dev, uint32_t type_bits, bool* out_coherent) {
    VkFlags ideal_cached = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    for (uint32_t i = 0; i < dev->mem_props.memoryTypeCount; i++) {
        if ((type_bits & (1U << i)) && ((dev->mem_props.memoryTypes[i].propertyFlags & ideal_cached) == ideal_cached)) {
            if (out_coherent) *out_coherent = true;
            return (int)i;
        }
    }
    VkFlags ideal = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < dev->mem_props.memoryTypeCount; i++) {
        if ((type_bits & (1U << i)) && ((dev->mem_props.memoryTypes[i].propertyFlags & ideal) == ideal)) {
            if (out_coherent) *out_coherent = true;
            return (int)i;
        }
    }
    for (uint32_t i = 0; i < dev->mem_props.memoryTypeCount; i++) {
        if ((type_bits & (1U << i)) && (dev->mem_props.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
            if (out_coherent) *out_coherent = false;
            return (int)i;
        }
    }
    return -1;
}

static void flush_or_invalidate_range(
    const BifrostDeviceDispatch* dev,
    VkDeviceMemory mem,
    VkDeviceSize total_mem_size,
    VkDeviceSize offset,
    VkDeviceSize size,
    bool is_flush) {
    VkDeviceSize atom = (dev->limits.nonCoherentAtomSize > 0) ? dev->limits.nonCoherentAtomSize : 64ULL;
    VkDeviceSize aligned_off = offset & ~(atom - 1ULL);
    VkDeviceSize end = (offset + size + atom - 1ULL) & ~(atom - 1ULL);
    if (total_mem_size > 0 && end > total_mem_size) end = total_mem_size;
    if (end <= aligned_off) return;

    VkMappedMemoryRange rng = {
        VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, mem, aligned_off, end - aligned_off
    };
    if (is_flush) {
        if (dev->FlushMappedMemoryRanges) dev->FlushMappedMemoryRanges(dev->device, 1, &rng);
    } else {
        if (dev->InvalidateMappedMemoryRanges) dev->InvalidateMappedMemoryRanges(dev->device, 1, &rng);
    }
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

    VkPushConstantRange pcr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 40 };
    VkPipelineLayoutCreateInfo pl_ci = {
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &ctx->dsl, 1, &pcr
    };
    res = dev->CreatePipelineLayout(dev->device, &pl_ci, NULL, &ctx->pipe_layout);
    if (res != VK_SUCCESS) return res;

    const struct { const uint32_t* code; size_t size; } spvs[BCN_PIPE_COUNT] = {
        { kBifrostSpv_bc1_to_etc2,     sizeof(kBifrostSpv_bc1_to_etc2) },
        { kBifrostSpv_bc3_to_etc2_eac, sizeof(kBifrostSpv_bc3_to_etc2_eac) },
        { kBifrostSpv_bc45_to_eac,     sizeof(kBifrostSpv_bc45_to_eac) },
        { kBifrostSpv_bc123_to_rgba8,  sizeof(kBifrostSpv_bc123_to_rgba8) },
        { kBifrostSpv_bc45_to_rgba8,   sizeof(kBifrostSpv_bc45_to_rgba8) },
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

    ctx->initialized = true;
    bifrost_logi("Initialized 7 Valhall Warp-16 BC1..BC7 GPU compute pipelines on %s", dev->device_name);
    return VK_SUCCESS;
}

/* Enforces disk cache quota (`disk_cache_budget_bytes`) by pruning oldest `.bin` files when exceeded */
typedef struct DiskCacheEntry {
    char name[128];
    time_t mtime;
    uint64_t size;
} DiskCacheEntry;

static int cmp_disk_entry_mtime(const void* a, const void* b) {
    const DiskCacheEntry* ea = (const DiskCacheEntry*)a;
    const DiskCacheEntry* eb = (const DiskCacheEntry*)b;
    if (ea->mtime < eb->mtime) return -1;
    if (ea->mtime > eb->mtime) return 1;
    return 0;
}

static void prune_disk_cache_if_needed(void) {
    if (!g_bifrost_cfg.cache_dir[0] || g_bifrost_cfg.disk_cache_budget_bytes == 0) return;
    DIR* d = opendir(g_bifrost_cfg.cache_dir);
    if (!d) return;

    size_t cap = 128, cnt = 0;
    uint64_t total_bytes = 0;
    DiskCacheEntry* entries = (DiskCacheEntry*)malloc(cap * sizeof(DiskCacheEntry));
    if (!entries) {
        closedir(d);
        return;
    }

    struct dirent* ent;
    while ((ent = readdir(d)) != NULL) {
        size_t nlen = strlen(ent->d_name);
        if (nlen < 5 || strcmp(ent->d_name + nlen - 4, ".bin") != 0) continue;
        char full[768];
        snprintf(full, sizeof(full), "%s/%s", g_bifrost_cfg.cache_dir, ent->d_name);
        struct stat st;
        if (stat(full, &st) == 0 && S_ISREG(st.st_mode)) {
            if (cnt == cap) {
                cap *= 2;
                DiskCacheEntry* grown = (DiskCacheEntry*)realloc(entries, cap * sizeof(DiskCacheEntry));
                if (!grown) break;
                entries = grown;
            }
            strncpy(entries[cnt].name, ent->d_name, sizeof(entries[cnt].name) - 1);
            entries[cnt].name[sizeof(entries[cnt].name) - 1] = '\0';
            entries[cnt].mtime = st.st_mtime;
            entries[cnt].size = (uint64_t)st.st_size;
            total_bytes += (uint64_t)st.st_size;
            cnt++;
        }
    }
    closedir(d);

    if (total_bytes > g_bifrost_cfg.disk_cache_budget_bytes && cnt > 1) {
        qsort(entries, cnt, sizeof(DiskCacheEntry), cmp_disk_entry_mtime);
        uint64_t target = (g_bifrost_cfg.disk_cache_budget_bytes * 3ULL) / 4ULL;
        for (size_t i = 0; i < cnt && total_bytes > target; i++) {
            char full[768];
            snprintf(full, sizeof(full), "%s/%s", g_bifrost_cfg.cache_dir, entries[i].name);
            if (unlink(full) == 0) {
                total_bytes = (total_bytes > entries[i].size) ? (total_bytes - entries[i].size) : 0;
            }
        }
    }
    free(entries);
}

static void write_cache_file_atomic(
    uint64_t hash,
    uint32_t orig_fmt,
    uint32_t actual_fmt,
    const void* src_ptr,
    size_t byte_len) {
    if (!g_bifrost_cfg.cache_dir[0] || !src_ptr || byte_len == 0) return;

    char path[640];
    snprintf(path, sizeof(path), "%s/bcn_%016llx.bin",
        g_bifrost_cfg.cache_dir, (unsigned long long)hash);

    /* Skip duplicate write if cache file already landed from another thread */
    struct stat st;
    if (stat(path, &st) == 0 && (uint64_t)st.st_size == sizeof(BcnCacheHeaderV2) + byte_len) {
        return;
    }

    char tmp_path[680];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%d.%lu",
        path, (int)getpid(), (unsigned long)(uintptr_t)pthread_self());

    FILE* f = fopen(tmp_path, "wb");
    if (!f) return;

    BcnCacheHeaderV2 hdr = {
        BCN_CACHE_MAGIC_V2,
        BIFROST_CACHE_ABI_VERSION,
        orig_fmt,
        actual_fmt,
        0U,
        (uint64_t)byte_len
    };
    bool ok = (fwrite(&hdr, sizeof(hdr), 1, f) == 1) &&
              (fwrite(src_ptr, 1, byte_len, f) == byte_len);
    fclose(f);

    if (ok) {
        rename(tmp_path, path);
    } else {
        unlink(tmp_path);
    }
}

static bool try_load_disk_cache(
    uint64_t hash,
    uint32_t orig_fmt,
    uint32_t actual_fmt,
    void* dst_mapped,
    size_t expected_len) {
    if (!g_bifrost_cfg.cache_dir[0] || !dst_mapped) return false;
    char path[640];
    snprintf(path, sizeof(path), "%s/bcn_%016llx.bin", g_bifrost_cfg.cache_dir, (unsigned long long)hash);
    FILE* f = fopen(path, "rb");
    if (!f) return false;

    BcnCacheHeaderV2 hdr;
    memset(&hdr, 0, sizeof(hdr));
    if (fread(&hdr, sizeof(hdr), 1, f) != 1 ||
        hdr.magic != BCN_CACHE_MAGIC_V2 ||
        hdr.abi_version != BIFROST_CACHE_ABI_VERSION ||
        hdr.orig_fmt != orig_fmt ||
        hdr.actual_fmt != actual_fmt ||
        hdr.payload_bytes != (uint64_t)expected_len) {
        fclose(f);
        return false;
    }
    size_t got = fread(dst_mapped, 1, expected_len, f);
    fclose(f);
    return (got == expected_len);
}

static void flush_retired_saves_locked(BifrostDeviceDispatch* dev, BifrostBcnContext* ctx) {
    while (ctx->inflight_saves_head && ctx->inflight_saves_head->submit_serial <= ctx->completed_serial) {
        BcnSaveItem* item = ctx->inflight_saves_head;
        ctx->inflight_saves_head = item->next;
        if (!ctx->inflight_saves_head) ctx->inflight_saves_tail = NULL;

        if (item->arena_idx >= 0 && item->arena_idx < BCN_MAX_ARENAS) {
            BcnScratchArena* ar = &ctx->arenas[item->arena_idx];
            if (ar->buffer != VK_NULL_HANDLE && ar->mapped != NULL &&
                item->offset + item->byte_len <= ar->capacity) {
                if (!ar->is_coherent) {
                    flush_or_invalidate_range(dev, ar->memory, ar->capacity, item->offset, item->byte_len, false);
                }
                write_cache_file_atomic(item->hash, item->orig_fmt, item->actual_fmt,
                    ar->mapped + item->offset, item->byte_len);
                ctx->disk_writes_since_prune++;
                if (ctx->disk_writes_since_prune >= 32U) {
                    ctx->disk_writes_since_prune = 0;
                    prune_disk_cache_if_needed();
                }
            }
        }
        free(item);
    }
}

static void recycle_internal_fence_locked(BifrostDeviceDispatch* dev, BifrostBcnContext* ctx, VkFence f) {
    if (!f) return;
    if (ctx->fence_pool_count < BCN_MAX_POOLED_FENCES) {
        dev->ResetFences(dev->device, 1, &f);
        ctx->fence_pool[ctx->fence_pool_count++] = f;
    } else {
        dev->DestroyFence(dev->device, f, NULL);
    }
}

static VkFence acquire_internal_fence_locked(BifrostDeviceDispatch* dev, BifrostBcnContext* ctx) {
    if (ctx->fence_pool_count > 0) {
        return ctx->fence_pool[--ctx->fence_pool_count];
    }
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0 };
    VkFence f = VK_NULL_HANDLE;
    if (dev->CreateFence(dev->device, &fci, NULL, &f) != VK_SUCCESS) return VK_NULL_HANDLE;
    return f;
}

static void poll_retired_submissions_locked(BifrostDeviceDispatch* dev, BifrostBcnContext* ctx, bool device_is_idle) {
    for (int i = 0; i < BCN_MAX_INFLIGHT_SUBS; i++) {
        BcnInflightSubmit* sub = &ctx->inflight_subs[i];
        if (!sub->active) continue;

        bool done = device_is_idle;
        if (!done && sub->fence != VK_NULL_HANDLE) {
            if (dev->GetFenceStatus(dev->device, sub->fence) == VK_SUCCESS) {
                done = true;
            }
        }
        if (done) {
            if (sub->serial > ctx->completed_serial) {
                ctx->completed_serial = sub->serial;
            }
            if (sub->owns_internal_fence && sub->fence != VK_NULL_HANDLE) {
                recycle_internal_fence_locked(dev, ctx, sub->fence);
            }
            memset(sub, 0, sizeof(*sub));
        }
    }

    if (device_is_idle && ctx->next_submit_serial > ctx->completed_serial) {
        ctx->completed_serial = ctx->next_submit_serial;
    }

    /* Flush completed GPU->Disk saves BEFORE resetting arena cursors! */
    flush_retired_saves_locked(dev, ctx);

    /* Reset write cursors on arenas whose submissions have all retired and have 0 active recordings */
    for (int i = 0; i < BCN_MAX_ARENAS; i++) {
        BcnScratchArena* ar = &ctx->arenas[i];
        if (ar->buffer != VK_NULL_HANDLE &&
            ar->recording_refcount == 0 &&
            ar->retire_serial <= ctx->completed_serial &&
            ar->cursor > 0) {
            ar->cursor = 0;
        }
    }
}

void bifrost_bcn_poll_fences(BifrostDeviceDispatch* dev, bool device_is_idle) {
    if (!dev || !dev->bcn_ctx) return;
    pthread_mutex_lock(&dev->bcn_ctx->lock);
    poll_retired_submissions_locked(dev, dev->bcn_ctx, device_is_idle);
    pthread_mutex_unlock(&dev->bcn_ctx->lock);
}

void bifrost_bcn_on_fence_destroyed_or_reset(BifrostDeviceDispatch* dev, VkFence fence, bool was_signaled) {
    if (!dev || !dev->bcn_ctx || !fence) return;
    BifrostBcnContext* ctx = dev->bcn_ctx;
    pthread_mutex_lock(&ctx->lock);
    for (int i = 0; i < BCN_MAX_INFLIGHT_SUBS; i++) {
        BcnInflightSubmit* sub = &ctx->inflight_subs[i];
        if (sub->active && !sub->owns_internal_fence && sub->fence == fence) {
            if (was_signaled && sub->serial > ctx->completed_serial) {
                ctx->completed_serial = sub->serial;
            }
            memset(sub, 0, sizeof(*sub));
        }
    }
    flush_retired_saves_locked(dev, ctx);
    for (int i = 0; i < BCN_MAX_ARENAS; i++) {
        BcnScratchArena* ar = &ctx->arenas[i];
        if (ar->buffer != VK_NULL_HANDLE &&
            ar->recording_refcount == 0 &&
            ar->retire_serial <= ctx->completed_serial &&
            ar->cursor > 0) {
            ar->cursor = 0;
        }
    }
    pthread_mutex_unlock(&ctx->lock);
}

void bifrost_bcn_flush_disk_cache(BifrostDeviceDispatch* dev) {
    bifrost_bcn_poll_fences(dev, false);
}

VkResult bifrost_bcn_init_device(BifrostDeviceDispatch* dev) {
    BifrostBcnContext* ctx = (BifrostBcnContext*)calloc(1, sizeof(BifrostBcnContext));
    if (!ctx) return VK_ERROR_OUT_OF_HOST_MEMORY;
    pthread_mutex_init(&ctx->lock, NULL);
    bifrost_map_init(&ctx->image_map, 256);
    bifrost_map_init(&ctx->buffer_map, 512);
    bifrost_map_init(&ctx->memory_map, 256);
    dev->bcn_ctx = ctx;
    return VK_SUCCESS;
}

void bifrost_bcn_destroy_device(BifrostDeviceDispatch* dev) {
    BifrostBcnContext* ctx = dev ? dev->bcn_ctx : NULL;
    if (!ctx) return;

    pthread_mutex_lock(&ctx->lock);
    poll_retired_submissions_locked(dev, ctx, true);

    while (ctx->inflight_saves_head) {
        BcnSaveItem* nxt = ctx->inflight_saves_head->next;
        free(ctx->inflight_saves_head);
        ctx->inflight_saves_head = nxt;
    }
    ctx->inflight_saves_tail = NULL;

    for (int i = 0; i < BCN_MAX_INFLIGHT_SUBS; i++) {
        if (ctx->inflight_subs[i].active && ctx->inflight_subs[i].owns_internal_fence && ctx->inflight_subs[i].fence) {
            dev->DestroyFence(dev->device, ctx->inflight_subs[i].fence, NULL);
        }
    }
    for (uint32_t i = 0; i < ctx->fence_pool_count; i++) {
        if (ctx->fence_pool[i]) dev->DestroyFence(dev->device, ctx->fence_pool[i], NULL);
    }

    while (ctx->free_desc_chunks) {
        BcnDescChunk* ch = ctx->free_desc_chunks;
        ctx->free_desc_chunks = ch->next;
        if (ch->pool) dev->DestroyDescriptorPool(dev->device, ch->pool, NULL);
        free(ch);
    }

    for (int i = 0; i < BCN_MAX_ARENAS; i++) {
        if (ctx->arenas[i].buffer) {
            if (ctx->arenas[i].mapped) dev->UnmapMemory(dev->device, ctx->arenas[i].memory);
            dev->DestroyBuffer(dev->device, ctx->arenas[i].buffer, NULL);
            dev->FreeMemory(dev->device, ctx->arenas[i].memory, NULL);
        }
    }

    if (ctx->initialized) {
        for (int i = 0; i < BCN_PIPE_COUNT; i++) {
            if (ctx->pipelines[i]) dev->DestroyPipeline(dev->device, ctx->pipelines[i], NULL);
            if (ctx->modules[i]) dev->DestroyShaderModule(dev->device, ctx->modules[i], NULL);
        }
        if (ctx->pipe_layout) dev->DestroyPipelineLayout(dev->device, ctx->pipe_layout, NULL);
        if (ctx->dsl) dev->DestroyDescriptorSetLayout(dev->device, ctx->dsl, NULL);
    }

    bifrost_map_destroy(&ctx->image_map, free);
    bifrost_map_destroy(&ctx->buffer_map, free);
    bifrost_map_destroy(&ctx->memory_map, free);
    prune_disk_cache_if_needed();

    pthread_mutex_unlock(&ctx->lock);
    pthread_mutex_destroy(&ctx->lock);
    free(ctx);
    dev->bcn_ctx = NULL;
}

static void release_cmd_data_locked(BifrostBcnContext* ctx, BifrostBcnCmdData* cd) {
    if (!cd) return;
    /* Drop any unsubmitted disk-cache save items and release recording arena holds */
    while (cd->rec_saves_head) {
        BcnSaveItem* nxt = cd->rec_saves_head->next;
        free(cd->rec_saves_head);
        cd->rec_saves_head = nxt;
    }
    cd->rec_saves_tail = NULL;

    for (int i = 0; i < BCN_MAX_ARENAS; i++) {
        if (cd->arena_touched[i]) {
            if (ctx->arenas[i].recording_refcount > 0) {
                ctx->arenas[i].recording_refcount--;
            }
            cd->arena_touched[i] = 0;
        }
    }

    /* Return descriptor pool chunks to ctx->free_desc_chunks stamped with last_submit_serial */
    while (cd->desc_chunks) {
        BcnDescChunk* ch = cd->desc_chunks;
        cd->desc_chunks = ch->next;
        ch->retire_serial = cd->last_submit_serial;
        ch->next = ctx->free_desc_chunks;
        ctx->free_desc_chunks = ch;
    }
    cd->has_bcn_gpu_work = false;
}

void bifrost_bcn_on_cmdbuf_reset(BifrostDeviceDispatch* dev, BifrostCmdBufState* st) {
    if (!dev || !dev->bcn_ctx || !st || !st->bcn_cmd_data) return;
    pthread_mutex_lock(&dev->bcn_ctx->lock);
    release_cmd_data_locked(dev->bcn_ctx, st->bcn_cmd_data);
    pthread_mutex_unlock(&dev->bcn_ctx->lock);
}

void bifrost_bcn_on_cmdbuf_free(BifrostDeviceDispatch* dev, BifrostCmdBufState* st) {
    if (!st || !st->bcn_cmd_data) return;
    if (dev && dev->bcn_ctx) {
        pthread_mutex_lock(&dev->bcn_ctx->lock);
        release_cmd_data_locked(dev->bcn_ctx, st->bcn_cmd_data);
        pthread_mutex_unlock(&dev->bcn_ctx->lock);
    }
    free(st->bcn_cmd_data);
    st->bcn_cmd_data = NULL;
}

void bifrost_bcn_on_queue_submit(
    BifrostDeviceDispatch* dev,
    VkQueue queue,
    uint32_t cmd_count,
    const VkCommandBuffer* cmds,
    VkFence app_fence,
    VkFence* out_substitute_fence) {
    (void)queue;
    if (out_substitute_fence) *out_substitute_fence = app_fence;
    if (!dev || !dev->bcn_ctx) return;

    BifrostBcnContext* ctx = dev->bcn_ctx;
    pthread_mutex_lock(&ctx->lock);

    poll_retired_submissions_locked(dev, ctx, false);

    bool any_bcn_work = false;
    for (uint32_t i = 0; i < cmd_count; i++) {
        BifrostCmdBufState* st = bifrost_get_cmdbuf_state(cmds[i]);
        if (st && st->bcn_cmd_data && st->bcn_cmd_data->has_bcn_gpu_work) {
            any_bcn_work = true;
            break;
        }
    }

    if (!any_bcn_work && app_fence == VK_NULL_HANDLE) {
        pthread_mutex_unlock(&ctx->lock);
        return;
    }

    uint64_t serial = ++ctx->next_submit_serial;
    VkFence track_fence = app_fence;
    bool owns_internal = false;

    if (any_bcn_work && track_fence == VK_NULL_HANDLE) {
        track_fence = acquire_internal_fence_locked(dev, ctx);
        if (track_fence != VK_NULL_HANDLE) {
            owns_internal = true;
            if (out_substitute_fence) *out_substitute_fence = track_fence;
        }
    }

    /* Record submission in inflight_subs ring */
    if (track_fence != VK_NULL_HANDLE) {
        int slot = -1;
        for (int i = 0; i < BCN_MAX_INFLIGHT_SUBS; i++) {
            if (!ctx->inflight_subs[i].active) { slot = i; break; }
        }
        if (slot >= 0) {
            ctx->inflight_subs[slot].active = true;
            ctx->inflight_subs[slot].serial = serial;
            ctx->inflight_subs[slot].fence = track_fence;
            ctx->inflight_subs[slot].owns_internal_fence = owns_internal;
        } else if (owns_internal) {
            /* Table full: leave app_fence untouched rather than leaking internal fence */
            recycle_internal_fence_locked(dev, ctx, track_fence);
            if (out_substitute_fence) *out_substitute_fence = app_fence;
        }
    }

    /* Promote command buffer arena holds & pending disk-cache saves onto the GPU timeline */
    for (uint32_t i = 0; i < cmd_count; i++) {
        BifrostCmdBufState* st = bifrost_get_cmdbuf_state(cmds[i]);
        if (!st || !st->bcn_cmd_data) continue;
        BifrostBcnCmdData* cd = st->bcn_cmd_data;
        cd->last_submit_serial = serial;

        for (int a = 0; a < BCN_MAX_ARENAS; a++) {
            if (cd->arena_touched[a]) {
                if (serial > ctx->arenas[a].retire_serial) {
                    ctx->arenas[a].retire_serial = serial;
                }
                if (ctx->arenas[a].recording_refcount > 0) {
                    ctx->arenas[a].recording_refcount--;
                }
                cd->arena_touched[a] = 0;
            }
        }

        while (cd->rec_saves_head) {
            BcnSaveItem* item = cd->rec_saves_head;
            cd->rec_saves_head = item->next;
            item->submit_serial = serial;
            item->next = NULL;
            if (ctx->inflight_saves_tail) {
                ctx->inflight_saves_tail->next = item;
                ctx->inflight_saves_tail = item;
            } else {
                ctx->inflight_saves_head = ctx->inflight_saves_tail = item;
            }
        }
        cd->rec_saves_tail = NULL;
    }

    pthread_mutex_unlock(&ctx->lock);
}

/* Resource Tracking Helpers (Dynamic Maps — zero 1024/2048 table caps) */
void bifrost_bcn_register_image(
    BifrostDeviceDispatch* dev,
    VkImage img,
    VkFormat orig_bcn_fmt,
    VkFormat actual_fmt,
    VkFlags create_flags,
    VkExtent3D extent,
    uint32_t mips,
    uint32_t layers) {
    if (!dev || !dev->bcn_ctx || !img) return;
    BcnTrackedImage* ti = (BcnTrackedImage*)malloc(sizeof(BcnTrackedImage));
    if (!ti) return;
    ti->image = img;
    ti->orig_fmt = orig_bcn_fmt;
    ti->actual_fmt = actual_fmt;
    ti->create_flags = create_flags;
    ti->extent = extent;
    ti->mips = mips;
    ti->layers = layers;

    void* old_val = NULL;
    if (!bifrost_map_set(&dev->bcn_ctx->image_map, bifrost_ptr_key(img), ti, &old_val)) {
        free(ti);
        return;
    }
    free(old_val);
}

void bifrost_bcn_unregister_image(BifrostDeviceDispatch* dev, VkImage img) {
    if (!dev || !dev->bcn_ctx || !img) return;
    void* removed = bifrost_map_remove(&dev->bcn_ctx->image_map, bifrost_ptr_key(img));
    free(removed);
}

bool bifrost_bcn_lookup_image(BifrostDeviceDispatch* dev, VkImage img, VkFormat* out_orig_fmt, VkFormat* out_actual_fmt) {
    if (!dev || !dev->bcn_ctx || !img) return false;
    BcnTrackedImage* ti = (BcnTrackedImage*)bifrost_map_get(&dev->bcn_ctx->image_map, bifrost_ptr_key(img));
    if (!ti) return false;
    if (out_orig_fmt) *out_orig_fmt = ti->orig_fmt;
    if (out_actual_fmt) *out_actual_fmt = ti->actual_fmt;
    return true;
}

void bifrost_bcn_track_buffer(BifrostDeviceDispatch* dev, VkBuffer buf, VkDeviceSize size) {
    if (!dev || !dev->bcn_ctx || !buf) return;
    BcnTrackedBuffer* tb = (BcnTrackedBuffer*)calloc(1, sizeof(BcnTrackedBuffer));
    if (!tb) return;
    tb->buffer = buf;
    tb->size = size;
    void* old_val = NULL;
    if (!bifrost_map_set(&dev->bcn_ctx->buffer_map, bifrost_ptr_key(buf), tb, &old_val)) {
        free(tb);
        return;
    }
    free(old_val);
}

void bifrost_bcn_bind_buffer(BifrostDeviceDispatch* dev, VkBuffer buf, VkDeviceMemory mem, VkDeviceSize offset) {
    if (!dev || !dev->bcn_ctx || !buf) return;
    pthread_mutex_lock(&dev->bcn_ctx->lock);
    BcnTrackedBuffer* tb = (BcnTrackedBuffer*)bifrost_map_get(&dev->bcn_ctx->buffer_map, bifrost_ptr_key(buf));
    if (tb) {
        tb->memory = mem;
        tb->mem_offset = offset;
    }
    pthread_mutex_unlock(&dev->bcn_ctx->lock);
}

void bifrost_bcn_untrack_buffer(BifrostDeviceDispatch* dev, VkBuffer buf) {
    if (!dev || !dev->bcn_ctx || !buf) return;
    void* removed = bifrost_map_remove(&dev->bcn_ctx->buffer_map, bifrost_ptr_key(buf));
    free(removed);
}

void bifrost_bcn_track_alloc_memory(BifrostDeviceDispatch* dev, VkDeviceMemory mem, VkDeviceSize size, uint32_t mem_type_idx) {
    if (!dev || !dev->bcn_ctx || !mem) return;
    BcnTrackedMemory* tm = (BcnTrackedMemory*)calloc(1, sizeof(BcnTrackedMemory));
    if (!tm) return;
    tm->memory = mem;
    tm->alloc_size = size;
    tm->mem_type_idx = mem_type_idx;
    if (mem_type_idx < dev->mem_props.memoryTypeCount) {
        tm->is_coherent = ((dev->mem_props.memoryTypes[mem_type_idx].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0);
    }
    void* old_val = NULL;
    if (!bifrost_map_set(&dev->bcn_ctx->memory_map, bifrost_ptr_key(mem), tm, &old_val)) {
        free(tm);
        return;
    }
    free(old_val);
}

void bifrost_bcn_track_free_memory(BifrostDeviceDispatch* dev, VkDeviceMemory mem) {
    if (!dev || !dev->bcn_ctx || !mem) return;
    void* removed = bifrost_map_remove(&dev->bcn_ctx->memory_map, bifrost_ptr_key(mem));
    free(removed);
}

void bifrost_bcn_track_map(BifrostDeviceDispatch* dev, VkDeviceMemory mem, VkDeviceSize offset, VkDeviceSize size, void* host_ptr) {
    if (!dev || !dev->bcn_ctx || !mem) return;
    pthread_mutex_lock(&dev->bcn_ctx->lock);
    BcnTrackedMemory* tm = (BcnTrackedMemory*)bifrost_map_get(&dev->bcn_ctx->memory_map, bifrost_ptr_key(mem));
    if (!tm) {
        tm = (BcnTrackedMemory*)calloc(1, sizeof(BcnTrackedMemory));
        if (tm) {
            tm->memory = mem;
            tm->is_coherent = true;
            void* old_v = NULL;
            if (!bifrost_map_set(&dev->bcn_ctx->memory_map, bifrost_ptr_key(mem), tm, &old_v)) {
                free(tm);
                tm = NULL;
            } else {
                free(old_v);
            }
        }
    }
    if (tm) {
        tm->is_mapped = true;
        tm->map_offset = offset;
        tm->map_size = size;
        tm->host_ptr = (uint8_t*)host_ptr;
    }
    pthread_mutex_unlock(&dev->bcn_ctx->lock);
}

void bifrost_bcn_track_unmap(BifrostDeviceDispatch* dev, VkDeviceMemory mem) {
    if (!dev || !dev->bcn_ctx || !mem) return;
    pthread_mutex_lock(&dev->bcn_ctx->lock);
    BcnTrackedMemory* tm = (BcnTrackedMemory*)bifrost_map_get(&dev->bcn_ctx->memory_map, bifrost_ptr_key(mem));
    if (tm) {
        tm->is_mapped = false;
        tm->host_ptr = NULL;
    }
    pthread_mutex_unlock(&dev->bcn_ctx->lock);
}

static const uint8_t* resolve_buffer_host_ptr_locked(
    BifrostDeviceDispatch* dev,
    BifrostBcnContext* ctx,
    VkBuffer buf,
    VkDeviceSize byte_offset,
    size_t byte_len) {
    BcnTrackedBuffer* tb = (BcnTrackedBuffer*)bifrost_map_get(&ctx->buffer_map, bifrost_ptr_key(buf));
    if (!tb || tb->memory == VK_NULL_HANDLE) return NULL;
    if (byte_offset + byte_len > tb->size) return NULL;

    BcnTrackedMemory* tm = (BcnTrackedMemory*)bifrost_map_get(&ctx->memory_map, bifrost_ptr_key(tb->memory));
    if (!tm || !tm->is_mapped || !tm->host_ptr) return NULL;

    VkDeviceSize total_off = tb->mem_offset + byte_offset;
    if (total_off < tm->map_offset) return NULL;
    VkDeviceSize rel = total_off - tm->map_offset;
    if (tm->map_size != VK_WHOLE_SIZE && tm->map_size > 0 && rel + byte_len > tm->map_size) return NULL;

    if (!tm->is_coherent) {
        flush_or_invalidate_range(dev, tm->memory, tm->alloc_size, total_off, byte_len, false);
    }
    return tm->host_ptr + rel;
}

static BifrostBcnCmdData* ensure_cmd_data_locked(BifrostCmdBufState* st) {
    if (!st->bcn_cmd_data) {
        st->bcn_cmd_data = (BifrostBcnCmdData*)calloc(1, sizeof(BifrostBcnCmdData));
    }
    return st->bcn_cmd_data;
}

static VkDescriptorSet allocate_cmd_desc_set_locked(
    BifrostDeviceDispatch* dev,
    BifrostBcnContext* ctx,
    BifrostBcnCmdData* cd) {
    if (cd->desc_chunks && cd->desc_chunks->used < BCN_DESC_SETS_PER_CHUNK) {
        return cd->desc_chunks->sets[cd->desc_chunks->used++];
    }

    /* Try to recycle a retired descriptor chunk from ctx->free_desc_chunks */
    BcnDescChunk** prev_link = &ctx->free_desc_chunks;
    BcnDescChunk* recycled = NULL;
    while (*prev_link) {
        BcnDescChunk* cand = *prev_link;
        if (cand->retire_serial <= ctx->completed_serial) {
            *prev_link = cand->next;
            recycled = cand;
            break;
        }
        prev_link = &cand->next;
    }

    if (recycled) {
        recycled->used = 1U;
        recycled->next = cd->desc_chunks;
        cd->desc_chunks = recycled;
        return recycled->sets[0];
    }

    BcnDescChunk* chunk = (BcnDescChunk*)calloc(1, sizeof(BcnDescChunk));
    if (!chunk) return VK_NULL_HANDLE;

    VkDescriptorPoolSize pool_sz = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, BCN_DESC_SETS_PER_CHUNK * 2U };
    VkDescriptorPoolCreateInfo dp_ci = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0,
        BCN_DESC_SETS_PER_CHUNK, 1, &pool_sz
    };
    if (dev->CreateDescriptorPool(dev->device, &dp_ci, NULL, &chunk->pool) != VK_SUCCESS) {
        free(chunk);
        return VK_NULL_HANDLE;
    }

    VkDescriptorSetLayout layouts[BCN_DESC_SETS_PER_CHUNK];
    for (uint32_t i = 0; i < BCN_DESC_SETS_PER_CHUNK; i++) layouts[i] = ctx->dsl;
    VkDescriptorSetAllocateInfo ds_ai = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL,
        chunk->pool, BCN_DESC_SETS_PER_CHUNK, layouts
    };
    if (dev->AllocateDescriptorSets(dev->device, &ds_ai, chunk->sets) != VK_SUCCESS) {
        dev->DestroyDescriptorPool(dev->device, chunk->pool, NULL);
        free(chunk);
        return VK_NULL_HANDLE;
    }

    chunk->used = 1U;
    chunk->next = cd->desc_chunks;
    cd->desc_chunks = chunk;
    return chunk->sets[0];
}

/* Sub-allocates an aligned slice from a fence-retired scratch arena (NEVER destroys in-flight or recording arenas!) */
static bool acquire_scratch_slice_locked(
    BifrostDeviceDispatch* dev,
    BifrostBcnContext* ctx,
    BifrostBcnCmdData* cd,
    VkDeviceSize needed_bytes,
    int* out_arena_idx,
    VkDeviceSize* out_offset) {
    poll_retired_submissions_locked(dev, ctx, false);

    VkDeviceSize align = 64ULL;
    if (dev->limits.minStorageBufferOffsetAlignment > align) align = dev->limits.minStorageBufferOffsetAlignment;
    if (dev->limits.optimalBufferCopyOffsetAlignment > align) align = dev->limits.optimalBufferCopyOffsetAlignment;
    VkDeviceSize aligned_need = (needed_bytes + align - 1ULL) & ~(align - 1ULL);
    ctx->tick++;

    /* 1. Fast sub-allocation from an existing arena with available room */
    for (int i = 0; i < BCN_MAX_ARENAS; i++) {
        BcnScratchArena* ar = &ctx->arenas[i];
        if (ar->buffer == VK_NULL_HANDLE) continue;
        VkDeviceSize cur_aligned = (ar->cursor + align - 1ULL) & ~(align - 1ULL);
        if (cur_aligned + aligned_need <= ar->capacity) {
            ar->cursor = cur_aligned + aligned_need;
            ar->last_use_tick = ctx->tick;
            if (!cd->arena_touched[i]) {
                cd->arena_touched[i] = 1;
                ar->recording_refcount++;
            }
            *out_arena_idx = i;
            *out_offset = cur_aligned;
            return true;
        }
    }

    /* 2. Need a new arena: evict ONLY completely idle arenas (`recording_refcount == 0 && retire_serial <= completed_serial`) */
    VkDeviceSize alloc_cap = (aligned_need > BCN_DEFAULT_ARENA_BYTES) ? aligned_need : BCN_DEFAULT_ARENA_BYTES;
    alloc_cap = (alloc_cap + 16383ULL) & ~16383ULL;

    while (ctx->total_arena_bytes + alloc_cap > g_bifrost_cfg.lru_budget_bytes) {
        int oldest_idle = -1;
        uint64_t best_tick = ~0ULL;
        for (int i = 0; i < BCN_MAX_ARENAS; i++) {
            BcnScratchArena* ar = &ctx->arenas[i];
            if (ar->buffer != VK_NULL_HANDLE &&
                ar->recording_refcount == 0 &&
                ar->retire_serial <= ctx->completed_serial &&
                ar->last_use_tick < best_tick) {
                best_tick = ar->last_use_tick;
                oldest_idle = i;
            }
        }
        if (oldest_idle < 0) {
            /* All existing arenas are either in-flight on GPU or held by active command recordings;
               spill temporarily rather than stalling or causing use-after-free! */
            break;
        }
        BcnScratchArena* ev = &ctx->arenas[oldest_idle];
        if (ev->mapped) dev->UnmapMemory(dev->device, ev->memory);
        dev->DestroyBuffer(dev->device, ev->buffer, NULL);
        dev->FreeMemory(dev->device, ev->memory, NULL);
        ctx->total_arena_bytes -= ev->capacity;
        memset(ev, 0, sizeof(*ev));
        atomic_fetch_add(&g_bifrost_telemetry.bcn_lru_evictions, 1);
    }

    int free_slot = -1;
    for (int i = 0; i < BCN_MAX_ARENAS; i++) {
        if (ctx->arenas[i].buffer == VK_NULL_HANDLE) {
            free_slot = i;
            break;
        }
    }
    if (free_slot < 0) return false;

    VkBufferCreateInfo bci = {
        VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, alloc_cap,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        0, 0, NULL
    };
    VkBuffer buf = VK_NULL_HANDLE;
    if (dev->CreateBuffer(dev->device, &bci, NULL, &buf) != VK_SUCCESS) return false;

    VkMemoryRequirements req;
    dev->GetBufferMemoryRequirements(dev->device, buf, &req);
    bool coherent = true;
    int mem_idx = find_host_visible_mem_type(dev, req.memoryTypeBits, &coherent);
    if (mem_idx < 0) {
        dev->DestroyBuffer(dev->device, buf, NULL);
        return false;
    }

    VkMemoryAllocateInfo mai = {
        VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, (uint32_t)mem_idx
    };
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (dev->AllocateMemory(dev->device, &mai, NULL, &mem) != VK_SUCCESS) {
        dev->DestroyBuffer(dev->device, buf, NULL);
        return false;
    }
    if (dev->BindBufferMemory(dev->device, buf, mem, 0) != VK_SUCCESS) {
        dev->DestroyBuffer(dev->device, buf, NULL);
        dev->FreeMemory(dev->device, mem, NULL);
        return false;
    }

    void* mapped = NULL;
    if (dev->MapMemory(dev->device, mem, 0, alloc_cap, 0, &mapped) != VK_SUCCESS) {
        dev->DestroyBuffer(dev->device, buf, NULL);
        dev->FreeMemory(dev->device, mem, NULL);
        return false;
    }

    BcnScratchArena* ar = &ctx->arenas[free_slot];
    ar->buffer = buf;
    ar->memory = mem;
    ar->mapped = (uint8_t*)mapped;
    ar->capacity = alloc_cap;
    ar->cursor = aligned_need;
    ar->is_coherent = coherent;
    ar->recording_refcount = 1U;
    ar->retire_serial = 0ULL;
    ar->last_use_tick = ctx->tick;
    cd->arena_touched[free_slot] = 1;

    ctx->total_arena_bytes += alloc_cap;
    atomic_store(&g_bifrost_telemetry.bcn_lru_current_bytes, ctx->total_arena_bytes);

    *out_arena_idx = free_slot;
    *out_offset = 0ULL;
    return true;
}

static void enqueue_cmd_cache_save_locked(
    BifrostBcnCmdData* cd,
    uint64_t hash,
    int arena_idx,
    VkDeviceSize offset,
    size_t byte_len,
    VkFormat orig_fmt,
    VkFormat actual_fmt) {
    if (!g_bifrost_cfg.cache_dir[0] || hash == 0) return;
    BcnSaveItem* item = (BcnSaveItem*)calloc(1, sizeof(BcnSaveItem));
    if (!item) return;
    item->hash = hash;
    item->arena_idx = arena_idx;
    item->offset = offset;
    item->byte_len = byte_len;
    item->orig_fmt = (uint32_t)orig_fmt;
    item->actual_fmt = (uint32_t)actual_fmt;
    if (cd->rec_saves_tail) {
        cd->rec_saves_tail->next = item;
        cd->rec_saves_tail = item;
    } else {
        cd->rec_saves_head = cd->rec_saves_tail = item;
    }
}

static void restore_app_compute_state(BifrostDeviceDispatch* dev, BifrostCmdBufState* st) {
    VkCommandBuffer cmd = st->cmd;
    if (st->compute_pipeline != VK_NULL_HANDLE) {
        dev->CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, st->compute_pipeline);
    }
    if ((st->compute_sets_valid_mask & 1U) != 0U &&
        st->compute_set_layouts[0] != VK_NULL_HANDLE &&
        st->compute_sets[0] != VK_NULL_HANDLE) {
        dev->CmdBindDescriptorSets(
            cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
            st->compute_set_layouts[0], 0, 1, &st->compute_sets[0],
            st->compute_dyn_count[0],
            st->compute_dyn_count[0] ? st->compute_dyn_offsets[0] : NULL);
    }
    if (st->push_layout != VK_NULL_HANDLE && st->push_size > 0) {
        dev->CmdPushConstants(cmd, st->push_layout, st->push_stages, 0, st->push_size, st->push_data);
    }
}

bool bifrost_bcn_intercept_copy_buffer_to_image(
    BifrostDeviceDispatch* dev,
    BifrostCmdBufState* cmd_state,
    VkBuffer srcBuffer,
    VkImage dstImage,
    VkImageLayout dstImageLayout,
    uint32_t regionCount,
    const VkBufferImageCopy* pRegions) {
    if (!dev || !dev->bcn_ctx || !cmd_state || regionCount == 0 || !pRegions) return false;

    VkFormat orig_fmt = VK_FORMAT_UNDEFINED;
    VkFormat actual_fmt = VK_FORMAT_UNDEFINED;
    if (!bifrost_bcn_lookup_image(dev, dstImage, &orig_fmt, &actual_fmt)) {
        return false;
    }

    BifrostBcnContext* ctx = dev->bcn_ctx;
    VkCommandBuffer cmd = cmd_state->cmd;
    pthread_mutex_lock(&ctx->lock);

    BifrostBcnCmdData* cd = ensure_cmd_data_locked(cmd_state);
    if (!cd) {
        pthread_mutex_unlock(&ctx->lock);
        return false;
    }

    uint32_t pixel_bytes = bifrost_uncompressed_pixel_bytes(actual_fmt);
    bool target_is_uncompressed = (pixel_bytes > 0U);
    uint32_t src_blk_bytes = bifrost_bcn_block_bytes(orig_fmt);
    bool used_gpu_compute = false;

    for (uint32_t r = 0; r < regionCount; r++) {
        const VkBufferImageCopy* reg = &pRegions[r];
        uint32_t w = reg->imageExtent.width;
        uint32_t h = reg->imageExtent.height;
        uint32_t depth = (reg->imageExtent.depth > 1U) ? reg->imageExtent.depth : 1U;
        uint32_t layers = (reg->imageSubresource.layerCount > 1U) ? reg->imageSubresource.layerCount : 1U;
        uint32_t slices = (depth > 1U) ? depth : layers;

        uint32_t bx = (w + 3U) / 4U;
        uint32_t by = (h + 3U) / 4U;
        uint32_t row_blks = (reg->bufferRowLength > 0U) ? ((reg->bufferRowLength + 3U) / 4U) : bx;
        uint32_t img_rows = (reg->bufferImageHeight > 0U) ? ((reg->bufferImageHeight + 3U) / 4U) : by;
        uint32_t slice_blks = row_blks * img_rows;

        uint64_t total_tight_blocks = (uint64_t)bx * (uint64_t)by * (uint64_t)slices;
        size_t src_span_bytes = (slices > 0)
            ? (((size_t)(slices - 1U) * slice_blks + (size_t)(by - 1U) * row_blks + bx) * (size_t)src_blk_bytes)
            : 0ULL;
        size_t dst_byte_len = target_is_uncompressed
            ? ((size_t)w * (size_t)h * (size_t)slices * (size_t)pixel_bytes)
            : ((size_t)total_tight_blocks * (size_t)src_blk_bytes);

        int arena_idx = -1;
        VkDeviceSize slice_off = 0;
        if (!acquire_scratch_slice_locked(dev, ctx, cd, dst_byte_len, &arena_idx, &slice_off)) {
            continue;
        }
        BcnScratchArena* arena = &ctx->arenas[arena_idx];
        uint8_t* dst_mapped = arena->mapped + slice_off;

        /* 1. Check ARMv8 NEON XXH3 Persistent Disk Cache when staging buffer host pointer is mapped */
        uint64_t content_hash = 0;
        bool cache_hit = false;
        const uint8_t* src_host = resolve_buffer_host_ptr_locked(dev, ctx, srcBuffer, reg->bufferOffset, src_span_bytes);
        if (src_host && g_bifrost_cfg.cache_dir[0]) {
            uint64_t seed = ((uint64_t)BIFROST_CACHE_ABI_VERSION << 44) |
                            ((uint64_t)orig_fmt << 32) |
                            ((uint64_t)actual_fmt << 20) |
                            ((uint64_t)row_blks << 10) |
                            ((uint64_t)w ^ ((uint64_t)h << 8) ^ ((uint64_t)slices << 16));
            content_hash = bifrost_xxh3_64(src_host, src_span_bytes, seed);
            if (content_hash == 0) content_hash = 1ULL;
            if (try_load_disk_cache(content_hash, (uint32_t)orig_fmt, (uint32_t)actual_fmt, dst_mapped, dst_byte_len)) {
                if (!arena->is_coherent) {
                    flush_or_invalidate_range(dev, arena->memory, arena->capacity, slice_off, dst_byte_len, true);
                }
                cache_hit = true;
                atomic_fetch_add(&g_bifrost_telemetry.bcn_disk_cache_hits, 1);
            } else {
                atomic_fetch_add(&g_bifrost_telemetry.bcn_disk_cache_misses, 1);
            }
        }

        /* 2. Reference CPU Decoder Path (`BIFROST_BCN_MODE=cpu`) when host staging pointer is available */
        bool handled_on_cpu = false;
        if (!cache_hit && g_bifrost_cfg.bcn_mode == BIFROST_BCN_CPU_FALLBACK && target_is_uncompressed && src_host != NULL) {
            bifrost_cpu_decode_bcn_region(
                orig_fmt, actual_fmt, src_host,
                w, h, slices, reg->bufferRowLength, reg->bufferImageHeight,
                dst_mapped);
            if (!arena->is_coherent) {
                flush_or_invalidate_range(dev, arena->memory, arena->capacity, slice_off, dst_byte_len, true);
            }
            if (content_hash != 0) {
                write_cache_file_atomic(content_hash, (uint32_t)orig_fmt, (uint32_t)actual_fmt, dst_mapped, dst_byte_len);
            }
            atomic_fetch_add(&g_bifrost_telemetry.bcn_cpu_blocks_decoded, total_tight_blocks);
            if (orig_fmt == VK_FORMAT_BC6H_UFLOAT_BLOCK || orig_fmt == VK_FORMAT_BC6H_SFLOAT_BLOCK) {
                atomic_fetch_add(&g_bifrost_telemetry.bcn_blocks_decoded_hdr, total_tight_blocks);
            } else {
                atomic_fetch_add(&g_bifrost_telemetry.bcn_blocks_decoded_rgba8, total_tight_blocks);
            }
            handled_on_cpu = true;
        }

        /* 3. Valhall Warp-16 GPU Compute Transcoder / Decoder Path */
        if (!cache_hit && !handled_on_cpu) {
            if (ensure_bcn_pipelines_locked(dev, ctx) != VK_SUCCESS) {
                continue;
            }
            VkDescriptorSet ds = allocate_cmd_desc_set_locked(dev, ctx, cd);
            if (ds == VK_NULL_HANDLE) continue;

            BifrostBcnPipeId pipe_id = BCN_PIPE_BC1_ETC2;
            uint32_t flags = 0;

            if (!target_is_uncompressed) {
                if (orig_fmt >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && orig_fmt <= VK_FORMAT_BC1_RGBA_SRGB_BLOCK) {
                    pipe_id = BCN_PIPE_BC1_ETC2;
                    if (orig_fmt == VK_FORMAT_BC1_RGBA_UNORM_BLOCK || orig_fmt == VK_FORMAT_BC1_RGBA_SRGB_BLOCK) {
                        flags |= 1U;
                    }
                } else if (orig_fmt == VK_FORMAT_BC2_UNORM_BLOCK || orig_fmt == VK_FORMAT_BC2_SRGB_BLOCK) {
                    pipe_id = BCN_PIPE_BC3_ETC2_EAC;
                    flags |= 2U;
                } else if (orig_fmt == VK_FORMAT_BC3_UNORM_BLOCK || orig_fmt == VK_FORMAT_BC3_SRGB_BLOCK) {
                    pipe_id = BCN_PIPE_BC3_ETC2_EAC;
                } else if (orig_fmt == VK_FORMAT_BC4_UNORM_BLOCK || orig_fmt == VK_FORMAT_BC4_SNORM_BLOCK) {
                    pipe_id = BCN_PIPE_BC45_EAC;
                    if (orig_fmt == VK_FORMAT_BC4_SNORM_BLOCK) flags |= 2U;
                } else {
                    pipe_id = BCN_PIPE_BC45_EAC;
                    flags |= 1U;
                    if (orig_fmt == VK_FORMAT_BC5_SNORM_BLOCK) flags |= 2U;
                }
            } else {
                if (orig_fmt == VK_FORMAT_BC1_RGB_UNORM_BLOCK || orig_fmt == VK_FORMAT_BC1_RGB_SRGB_BLOCK) {
                    pipe_id = BCN_PIPE_BC123_RGBA8;
                    flags = 0U;
                } else if (orig_fmt == VK_FORMAT_BC1_RGBA_UNORM_BLOCK || orig_fmt == VK_FORMAT_BC1_RGBA_SRGB_BLOCK) {
                    pipe_id = BCN_PIPE_BC123_RGBA8;
                    flags = 1U;
                } else if (orig_fmt == VK_FORMAT_BC2_UNORM_BLOCK || orig_fmt == VK_FORMAT_BC2_SRGB_BLOCK) {
                    pipe_id = BCN_PIPE_BC123_RGBA8;
                    flags = 2U;
                } else if (orig_fmt == VK_FORMAT_BC3_UNORM_BLOCK || orig_fmt == VK_FORMAT_BC3_SRGB_BLOCK) {
                    pipe_id = BCN_PIPE_BC123_RGBA8;
                    flags = 3U;
                } else if (orig_fmt == VK_FORMAT_BC4_UNORM_BLOCK || orig_fmt == VK_FORMAT_BC4_SNORM_BLOCK) {
                    pipe_id = BCN_PIPE_BC45_RGBA8;
                    flags = (orig_fmt == VK_FORMAT_BC4_SNORM_BLOCK) ? 2U : 0U;
                } else if (orig_fmt == VK_FORMAT_BC5_UNORM_BLOCK || orig_fmt == VK_FORMAT_BC5_SNORM_BLOCK) {
                    pipe_id = BCN_PIPE_BC45_RGBA8;
                    flags = 1U | ((orig_fmt == VK_FORMAT_BC5_SNORM_BLOCK) ? 2U : 0U);
                } else if (orig_fmt == VK_FORMAT_BC6H_UFLOAT_BLOCK || orig_fmt == VK_FORMAT_BC6H_SFLOAT_BLOCK) {
                    pipe_id = BCN_PIPE_BC6H_DECODE;
                    uint32_t out_mode = 0U; /* RGBA16F */
                    if (actual_fmt == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32) out_mode = 1U;
                    else if (actual_fmt == VK_FORMAT_R8G8B8A8_UNORM) out_mode = 2U;
                    flags = ((orig_fmt == VK_FORMAT_BC6H_SFLOAT_BLOCK) ? 1U : 0U) | (out_mode << 1U);
                } else {
                    pipe_id = BCN_PIPE_BC7_RGBA8;
                }
            }

            /* Align SSBO descriptor base to minStorageBufferOffsetAlignment so >16GB & odd-8B offsets work! */
            VkDeviceSize ssbo_align = (dev->limits.minStorageBufferOffsetAlignment > 4ULL)
                ? dev->limits.minStorageBufferOffsetAlignment : 64ULL;
            VkDeviceSize src_ssbo_base = reg->bufferOffset & ~(ssbo_align - 1ULL);
            uint32_t src_word_off = (uint32_t)((reg->bufferOffset - src_ssbo_base) / 4ULL);

            VkDescriptorBufferInfo src_dbi = { srcBuffer, src_ssbo_base, VK_WHOLE_SIZE };
            VkDescriptorBufferInfo dst_dbi = { arena->buffer, slice_off, dst_byte_len };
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
                VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT
            };
            dev->CmdPipelineBarrier(
                cmd,
                VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                0, 1, &pre_mb, 0, NULL, 0, NULL);

            dev->CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx->pipelines[pipe_id]);
            dev->CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx->pipe_layout, 0, 1, &ds, 0, NULL);

            if (!target_is_uncompressed) {
                BcnPushEtc pc_etc = {
                    bx, by, slices,
                    src_word_off, row_blks, slice_blks,
                    0U, flags
                };
                dev->CmdPushConstants(cmd, ctx->pipe_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc_etc), &pc_etc);
                atomic_fetch_add(&g_bifrost_telemetry.bcn_blocks_transcoded_etc2, total_tight_blocks);
            } else {
                BcnPushDecode pc_dec = {
                    w, h, slices, bx, by,
                    src_word_off, row_blks, slice_blks,
                    0U, flags
                };
                dev->CmdPushConstants(cmd, ctx->pipe_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc_dec), &pc_dec);
                if (pipe_id == BCN_PIPE_BC6H_DECODE && actual_fmt != VK_FORMAT_R8G8B8A8_UNORM) {
                    atomic_fetch_add(&g_bifrost_telemetry.bcn_blocks_decoded_hdr, total_tight_blocks);
                } else {
                    atomic_fetch_add(&g_bifrost_telemetry.bcn_blocks_decoded_rgba8, total_tight_blocks);
                }
            }

            uint32_t total_by = by * slices;
            dev->CmdDispatch(cmd, (bx + 3U) / 4U, (total_by + 3U) / 4U, 1U);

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

            cd->has_bcn_gpu_work = true;
            used_gpu_compute = true;

            if (content_hash != 0) {
                enqueue_cmd_cache_save_locked(cd, content_hash, arena_idx, slice_off, dst_byte_len, orig_fmt, actual_fmt);
            }
        }

        VkBufferImageCopy out_reg = *reg;
        out_reg.bufferOffset = slice_off;
        out_reg.bufferRowLength = 0;
        out_reg.bufferImageHeight = 0;
        dev->CmdCopyBufferToImage(cmd, arena->buffer, dstImage, dstImageLayout, 1, &out_reg);
    }

    /* Restore application's bound compute pipeline, descriptor set 0, and push constants */
    if (used_gpu_compute) {
        restore_app_compute_state(dev, cmd_state);
    }

    pthread_mutex_unlock(&ctx->lock);
    return true;
}
