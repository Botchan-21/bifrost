#include "../include/bifrost/bifrost.h"
#include "../include/bifrost/xxh3.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* SPIR-V Core Constants & Opcodes */
#define SPV_MAGIC                  0x07230203U
#define SPV_OP_ENTRY_POINT         15U
#define SPV_OP_TYPE_VOID           19U
#define SPV_OP_TYPE_FLOAT          22U
#define SPV_OP_TYPE_VECTOR         23U
#define SPV_OP_FUNCTION            54U
#define SPV_OP_DECORATE            71U
#define SPV_OP_MEMBER_DECORATE     72U
#define SPV_OP_IMAGE_SAMPLE_IMPL   87U
#define SPV_OP_FADD                129U
#define SPV_OP_FSUB                131U
#define SPV_OP_FMUL                133U
#define SPV_OP_FDIV                136U
#define SPV_OP_VECTOR_TIMES_SCALAR 142U
#define SPV_OP_DOT                 148U
#define SPV_OP_SELECT              169U

#define SPV_EXEC_MODEL_FRAGMENT    4U
#define SPV_DEC_RELAXED_PRECISION  0U
#define SPV_DEC_NO_CONTRACTION     42U

#define MAX_PATCH_ANNOTATIONS      512
#define MAX_FLOAT_TYPES            64

static bool id_in_array(const uint32_t* arr, size_t cnt, uint32_t id) {
    for (size_t i = 0; i < cnt; i++) {
        if (arr[i] == id) return true;
    }
    return false;
}

/*
 * Pure in-memory SPIR-V binary analyzer & mutator for ARM Mali Valhall GPUs:
 *  1. Stability Pass (`inject_barriers`): Finds composite/float `OpSelect` SSA instructions that
 *     trigger speculative folding bugs in ARM Mali r32p0/r38p1 compilers and attaches
 *     `OpDecorate <id> NoContraction` in the Annotation section (100% SSA-safe, zero extra capabilities).
 *  2. Valhall Occupancy Pass (`apply_fp16_relaxed`): For Fragment Shaders (`ExecutionModel == 4`),
 *     decorates eligible FP32 ALU & texture sample results with `RelaxedPrecision` (`mediump` FP16)
 *     so Valhall packs 2 values per 32-bit work register, staying <= 32 registers (64-warp occupancy!).
 */
uint32_t* bifrost_patch_spirv_words(
    const uint32_t* words,
    size_t word_count,
    bool inject_barriers,
    bool apply_fp16_relaxed,
    size_t* out_word_count,
    uint32_t* out_barriers_added,
    uint32_t* out_fp16_added) {
    if (out_barriers_added) *out_barriers_added = 0;
    if (out_fp16_added) *out_fp16_added = 0;
    if (out_word_count) *out_word_count = word_count;

    if (!words || word_count < 6 || words[0] != SPV_MAGIC) return NULL;
    if (!inject_barriers && !apply_fp16_relaxed) return NULL;

    bool is_fragment = false;
    size_t annotation_insert_offset = 0;

    uint32_t float32_types[MAX_FLOAT_TYPES];
    size_t float32_type_cnt = 0;

    uint32_t already_relaxed[MAX_PATCH_ANNOTATIONS];
    size_t already_relaxed_cnt = 0;

    uint32_t already_nocontract[MAX_PATCH_ANNOTATIONS];
    size_t already_nocontract_cnt = 0;

    uint32_t add_nocontract[MAX_PATCH_ANNOTATIONS];
    size_t add_nocontract_cnt = 0;

    uint32_t add_relaxed[MAX_PATCH_ANNOTATIONS];
    size_t add_relaxed_cnt = 0;

    /* Single linear scan across SPIR-V instruction stream */
    size_t pc = 5;
    while (pc < word_count) {
        uint32_t w0 = words[pc];
        uint32_t wc = w0 >> 16U;
        uint32_t op = w0 & 0xFFFFU;
        if (wc == 0 || pc + wc > word_count) return NULL; /* malformed SPIR-V */

        if (op == SPV_OP_ENTRY_POINT && wc >= 3) {
            if (words[pc + 1] == SPV_EXEC_MODEL_FRAGMENT) {
                is_fragment = true;
            }
        } else if (op == SPV_OP_DECORATE && wc >= 3) {
            uint32_t target = words[pc + 1];
            uint32_t dec = words[pc + 2];
            if (dec == SPV_DEC_RELAXED_PRECISION && already_relaxed_cnt < MAX_PATCH_ANNOTATIONS) {
                already_relaxed[already_relaxed_cnt++] = target;
            } else if (dec == SPV_DEC_NO_CONTRACTION && already_nocontract_cnt < MAX_PATCH_ANNOTATIONS) {
                already_nocontract[already_nocontract_cnt++] = target;
            }
        }

        /* First Type / Constant / Variable / Function marks end of Annotation section */
        if (annotation_insert_offset == 0 && op >= SPV_OP_TYPE_VOID && op != SPV_OP_DECORATE && op != SPV_OP_MEMBER_DECORATE && op < 71U) {
            annotation_insert_offset = pc;
        }

        if (op == SPV_OP_TYPE_FLOAT && wc >= 3 && words[pc + 2] == 32U) {
            if (float32_type_cnt < MAX_FLOAT_TYPES) {
                float32_types[float32_type_cnt++] = words[pc + 1];
            }
        } else if (op == SPV_OP_TYPE_VECTOR && wc >= 4) {
            if (id_in_array(float32_types, float32_type_cnt, words[pc + 2])) {
                if (float32_type_cnt < MAX_FLOAT_TYPES) {
                    float32_types[float32_type_cnt++] = words[pc + 1];
                }
            }
        } else if (op == SPV_OP_SELECT && wc == 6 && inject_barriers) {
            uint32_t res_type = words[pc + 1];
            uint32_t res_id   = words[pc + 2];
            if (id_in_array(float32_types, float32_type_cnt, res_type) &&
                !id_in_array(already_nocontract, already_nocontract_cnt, res_id) &&
                !id_in_array(add_nocontract, add_nocontract_cnt, res_id) &&
                add_nocontract_cnt < MAX_PATCH_ANNOTATIONS) {
                add_nocontract[add_nocontract_cnt++] = res_id;
            }
        } else if (apply_fp16_relaxed && is_fragment && wc >= 3 &&
                   (op == SPV_OP_FMUL || op == SPV_OP_FADD || op == SPV_OP_FSUB ||
                    op == SPV_OP_VECTOR_TIMES_SCALAR || op == SPV_OP_DOT ||
                    op == SPV_OP_IMAGE_SAMPLE_IMPL)) {
            uint32_t res_type = words[pc + 1];
            uint32_t res_id   = words[pc + 2];
            if (id_in_array(float32_types, float32_type_cnt, res_type) &&
                !id_in_array(already_relaxed, already_relaxed_cnt, res_id) &&
                !id_in_array(add_relaxed, add_relaxed_cnt, res_id) &&
                add_relaxed_cnt < MAX_PATCH_ANNOTATIONS) {
                add_relaxed[add_relaxed_cnt++] = res_id;
            }
        }

        pc += wc;
    }

    if (annotation_insert_offset == 0 || (add_nocontract_cnt == 0 && add_relaxed_cnt == 0)) {
        return NULL; /* No mutation needed */
    }

    size_t extra_words = (add_nocontract_cnt + add_relaxed_cnt) * 3ULL;
    size_t new_total = word_count + extra_words;
    uint32_t* patched = (uint32_t*)malloc(new_total * sizeof(uint32_t));
    if (!patched) return NULL;

    memcpy(patched, words, annotation_insert_offset * sizeof(uint32_t));
    size_t dst = annotation_insert_offset;

    for (size_t i = 0; i < add_nocontract_cnt; i++) {
        patched[dst++] = (3U << 16U) | SPV_OP_DECORATE;
        patched[dst++] = add_nocontract[i];
        patched[dst++] = SPV_DEC_NO_CONTRACTION;
    }
    for (size_t i = 0; i < add_relaxed_cnt; i++) {
        patched[dst++] = (3U << 16U) | SPV_OP_DECORATE;
        patched[dst++] = add_relaxed[i];
        patched[dst++] = SPV_DEC_RELAXED_PRECISION;
    }

    memcpy(patched + dst, words + annotation_insert_offset, (word_count - annotation_insert_offset) * sizeof(uint32_t));

    if (out_word_count) *out_word_count = new_total;
    if (out_barriers_added) *out_barriers_added = (uint32_t)add_nocontract_cnt;
    if (out_fp16_added) *out_fp16_added = (uint32_t)add_relaxed_cnt;
    return patched;
}

VkResult bifrost_spirv_create_shader_module(
    BifrostDeviceDispatch* dev,
    const VkShaderModuleCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkShaderModule* pShaderModule) {
    if (!dev->is_mali || !pCreateInfo || !pCreateInfo->pCode || pCreateInfo->codeSize < 24 ||
        (!g_bifrost_cfg.enable_spirv_barrier_fix && !g_bifrost_cfg.enable_spirv_fp16_opt)) {
        return dev->CreateShaderModule(dev->device, pCreateInfo, pAllocator, pShaderModule);
    }

    atomic_fetch_add(&g_bifrost_telemetry.spirv_modules_inspected, 1);

    uint64_t seed = (g_bifrost_cfg.enable_spirv_barrier_fix ? 1ULL : 0ULL) |
                    (g_bifrost_cfg.enable_spirv_fp16_opt ? 2ULL : 0ULL);
    uint64_t spv_hash = bifrost_hash64(pCreateInfo->pCode, pCreateInfo->codeSize, seed);

    /* 1. Check XXH3 Persistent SPIR-V Disk Cache */
    if (g_bifrost_cfg.cache_dir[0]) {
        char cpath[640];
        snprintf(cpath, sizeof(cpath), "%s/spv_%016llx.bin", g_bifrost_cfg.cache_dir, (unsigned long long)spv_hash);
        FILE* f = fopen(cpath, "rb");
        if (f) {
            uint64_t hdr[2] = {0, 0};
            if (fread(hdr, sizeof(uint64_t), 2, f) == 2 && hdr[0] == 0x4249465253505631ULL && hdr[1] >= 24 && (hdr[1] % 4) == 0) {
                uint32_t* cached_words = (uint32_t*)malloc((size_t)hdr[1]);
                if (cached_words && fread(cached_words, 1, (size_t)hdr[1], f) == (size_t)hdr[1]) {
                    fclose(f);
                    VkShaderModuleCreateInfo mod_ci = *pCreateInfo;
                    mod_ci.codeSize = (size_t)hdr[1];
                    mod_ci.pCode = cached_words;
                    VkResult res = dev->CreateShaderModule(dev->device, &mod_ci, pAllocator, pShaderModule);
                    free(cached_words);
                    if (res == VK_SUCCESS) {
                        atomic_fetch_add(&g_bifrost_telemetry.spirv_cache_hits, 1);
                        return VK_SUCCESS;
                    }
                } else {
                    free(cached_words);
                }
            }
            if (f) fclose(f);
        }
    }

    /* 2. Run Valhall SPIR-V Analyzer & Patcher */
    size_t new_wc = 0;
    uint32_t barriers = 0, fp16s = 0;
    uint32_t* patched = bifrost_patch_spirv_words(
        pCreateInfo->pCode,
        pCreateInfo->codeSize / 4ULL,
        g_bifrost_cfg.enable_spirv_barrier_fix,
        g_bifrost_cfg.enable_spirv_fp16_opt,
        &new_wc,
        &barriers,
        &fp16s);

    if (!patched) {
        return dev->CreateShaderModule(dev->device, pCreateInfo, pAllocator, pShaderModule);
    }

    VkShaderModuleCreateInfo mod_ci = *pCreateInfo;
    mod_ci.codeSize = new_wc * 4ULL;
    mod_ci.pCode = patched;

    VkResult res = dev->CreateShaderModule(dev->device, &mod_ci, pAllocator, pShaderModule);
    if (res != VK_SUCCESS) {
        /* Graceful fallback to unpatched SPIR-V if vendor compiler dislikes any mutation */
        free(patched);
        return dev->CreateShaderModule(dev->device, pCreateInfo, pAllocator, pShaderModule);
    }

    atomic_fetch_add(&g_bifrost_telemetry.spirv_barriers_injected, barriers);
    atomic_fetch_add(&g_bifrost_telemetry.spirv_fp16_decorations_added, fp16s);

    if (g_bifrost_cfg.cache_dir[0]) {
        char cpath[640];
        snprintf(cpath, sizeof(cpath), "%s/spv_%016llx.bin", g_bifrost_cfg.cache_dir, (unsigned long long)spv_hash);
        FILE* f = fopen(cpath, "wb");
        if (f) {
            uint64_t hdr[2] = { 0x4249465253505631ULL, (uint64_t)(new_wc * 4ULL) };
            fwrite(hdr, sizeof(uint64_t), 2, f);
            fwrite(patched, sizeof(uint32_t), new_wc, f);
            fclose(f);
        }
    }

    free(patched);
    return VK_SUCCESS;
}
