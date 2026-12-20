/*
 * Bifröst dynamic rendering + extended dynamic state core (1.3.0):
 * pure C11 host-testable translation state behind the
 * VK_KHR_dynamic_rendering and VK_EXT_extended_dynamic_state emulation.
 *
 * Two pieces, both backend-agnostic (the layer injects a backend that
 * creates real VkRenderPass/VkFramebuffer objects; host tests inject a
 * fake and assert on the synthesized descriptors):
 *
 *  1. A bounded, pin-aware cache from a dynamic-rendering descriptor
 *     (attachment formats/samples/load/store/layouts, resolve modes,
 *     viewMask, layerCount) to a synthesized render pass handle, and
 *     from (render pass, image views, extent, layers) to a framebuffer
 *     handle. Entries pinned by a recording command buffer are never
 *     evicted; if every entry is pinned the cache exceeds its bound
 *     rather than destroying an object a command buffer still names.
 *
 *  2. The extended-dynamic-state (EDS1) value set captured from
 *     vkCmdSet* calls, with a canonical key: two states produce the
 *     same key iff every field a variant pipeline would bake is equal.
 *     The variant space is bounded by the field domains (see
 *     bifrost_eds_variant_bound) and, in the layer, by a bounded
 *     per-pipeline variant cache.
 *
 * Field values mirror the Vulkan enums of the same name (VkFormat,
 * VkAttachmentLoadOp, VkCullModeFlags, ...) but this header does not
 * depend on the Vulkan headers, like timeline.h.
 */
#ifndef BIFROST_DYNAMIC_H_
#define BIFROST_DYNAMIC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BIFROST_DYN_MAX_COLOR_ATTACHMENTS 8u
#define BIFROST_DYN_MAX_VERTEX_BINDINGS   8u

/* VkRenderingFlags bits understood by the core. */
#define BIFROST_RENDERING_CONTENTS_SECONDARY 0x00000001u
#define BIFROST_RENDERING_SUSPENDING         0x00000002u
#define BIFROST_RENDERING_RESUMING           0x00000004u

/* VkAttachmentLoadOp / VkAttachmentStoreOp values (incl. NONE). */
#define BIFROST_LOAD_OP_LOAD      0u
#define BIFROST_LOAD_OP_CLEAR     1u
#define BIFROST_LOAD_OP_DONT_CARE 2u
#define BIFROST_LOAD_OP_NONE      1000401000u
#define BIFROST_STORE_OP_STORE     0u
#define BIFROST_STORE_OP_DONT_CARE 1u
#define BIFROST_STORE_OP_NONE      1000401001u

typedef struct BifrostDynAttachment {
    uint32_t format;          /* VkFormat; 0 = absent */
    uint32_t samples;         /* VkSampleCountFlagBits */
    uint32_t load_op;
    uint32_t store_op;
    uint32_t stencil_load_op; /* depth/stencil attachment only */
    uint32_t stencil_store_op;
    uint32_t layout;          /* VkImageLayout during rendering */
    uint32_t resolve_mode;    /* VkResolveModeFlagBits; 0 = no resolve */
    uint32_t resolve_format;  /* VkFormat of resolve view; 0 if none */
    uint32_t resolve_layout;  /* VkImageLayout of resolve view */
} BifrostDynAttachment;

typedef struct BifrostDynRenderingDesc {
    uint32_t flags;           /* BIFROST_RENDERING_* */
    uint32_t layer_count;
    uint32_t view_mask;
    uint32_t color_count;
    BifrostDynAttachment colors[BIFROST_DYN_MAX_COLOR_ATTACHMENTS];
    BifrostDynAttachment depth;    /* format 0 = no depth attachment */
    BifrostDynAttachment stencil;  /* format 0 = no separate stencil */
} BifrostDynRenderingDesc;

/* Normalize a descriptor in place for render-pass synthesis:
 *  - RESUMING forces load_op LOAD (contents were stored on suspend),
 *    SUSPENDING forces store_op STORE; this is how suspend/resume is
 *    represented with classic render passes.
 *  - LOAD_OP_NONE / STORE_OP_NONE become DONT_CARE (closest classic
 *    op; contents are undefined either way).
 *  - A separate stencil attachment with the same format as depth is
 *    folded into the depth attachment's stencil ops.
 * Returns false when the descriptor cannot be represented: more than
 * BIFROST_DYN_MAX_COLOR_ATTACHMENTS colors, or a separate stencil
 * attachment whose format differs from depth (classic render passes
 * have one depth/stencil attachment; the layer documents this limit
 * and drops the stencil attachment rather than corrupting the pass).
 */
bool bifrost_dyn_normalize_desc(BifrostDynRenderingDesc* desc);

bool bifrost_dyn_desc_equal(const BifrostDynRenderingDesc* a,
                            const BifrostDynRenderingDesc* b);
uint64_t bifrost_dyn_desc_hash(const BifrostDynRenderingDesc* desc);

/* ---- Synthesized render-pass / framebuffer cache ---- */

typedef struct BifrostDynBackend {
    void* ctx;
    /* Create a render pass for a normalized descriptor; 0 = success. */
    int (*create_render_pass)(void* ctx, const BifrostDynRenderingDesc* desc,
                              uint64_t* out_handle);
    void (*destroy_render_pass)(void* ctx, uint64_t handle);
    /* Create a framebuffer; views are opaque handles (VkImageView cast
     * on device) in attachment order: colors, resolves, depth. */
    int (*create_framebuffer)(void* ctx, uint64_t render_pass,
                              const uint64_t* views, uint32_t view_count,
                              uint32_t width, uint32_t height, uint32_t layers,
                              uint64_t* out_handle);
    void (*destroy_framebuffer)(void* ctx, uint64_t handle);
} BifrostDynBackend;

typedef struct BifrostDynCache BifrostDynCache;

typedef struct BifrostDynCacheStats {
    uint64_t rp_hits, rp_misses, rp_created, rp_evictions;
    uint64_t fb_hits, fb_misses, fb_created, fb_evictions;
    uint64_t rp_entries, fb_entries;
} BifrostDynCacheStats;

/* Capacities are soft bounds: pinned entries are never evicted, so the
 * cache may exceed them while command buffers hold pins. */
BifrostDynCache* bifrost_dyn_cache_create(BifrostDynBackend backend,
                                          uint32_t rp_capacity,
                                          uint32_t fb_capacity);
/* Destroys every cached object via the backend. Callers must have
 * released all pins (device idle) first. */
void bifrost_dyn_cache_destroy(BifrostDynCache* cache);

/* Look up or synthesize the render pass for desc (normalized copy is
 * used as the key; the caller's desc is not modified). The returned
 * handle is pinned once; release with bifrost_dyn_cache_unpin_rp when
 * the recording command buffer is reset/freed. 0 on failure. */
uint64_t bifrost_dyn_cache_render_pass(BifrostDynCache* cache,
                                       const BifrostDynRenderingDesc* desc);
void bifrost_dyn_cache_unpin_rp(BifrostDynCache* cache, uint64_t handle);

/* Look up or create the framebuffer. Pinned like render passes. */
uint64_t bifrost_dyn_cache_framebuffer(BifrostDynCache* cache,
                                       uint64_t render_pass,
                                       const uint64_t* views, uint32_t view_count,
                                       uint32_t width, uint32_t height,
                                       uint32_t layers);
void bifrost_dyn_cache_unpin_fb(BifrostDynCache* cache, uint64_t handle);

void bifrost_dyn_cache_stats(BifrostDynCache* cache, BifrostDynCacheStats* out);

/* ---- Extended dynamic state (EDS1) ---- */

/* Which EDS1 states a pipeline declared dynamic; bit i mirrors the
 * order of the fields below. */
#define BIFROST_EDS_CULL_MODE            (1u << 0)
#define BIFROST_EDS_FRONT_FACE           (1u << 1)
#define BIFROST_EDS_PRIMITIVE_TOPOLOGY   (1u << 2)
#define BIFROST_EDS_VIEWPORT_WITH_COUNT  (1u << 3)
#define BIFROST_EDS_SCISSOR_WITH_COUNT   (1u << 4)
#define BIFROST_EDS_VERTEX_BINDING_STRIDE (1u << 5)
#define BIFROST_EDS_DEPTH_TEST_ENABLE    (1u << 6)
#define BIFROST_EDS_DEPTH_WRITE_ENABLE   (1u << 7)
#define BIFROST_EDS_DEPTH_COMPARE_OP     (1u << 8)
#define BIFROST_EDS_DEPTH_BOUNDS_TEST    (1u << 9)
#define BIFROST_EDS_STENCIL_TEST_ENABLE  (1u << 10)
#define BIFROST_EDS_STENCIL_OP           (1u << 11)
#define BIFROST_EDS_ALL                  0x0FFFu

typedef struct BifrostEdsStencilOp {
    uint32_t fail_op, pass_op, depth_fail_op, compare_op;
    uint32_t compare_mask, write_mask, reference;
} BifrostEdsStencilOp;

typedef struct BifrostEdsState {
    uint32_t set_mask;        /* BIFROST_EDS_* fields set at least once */
    uint32_t cull_mode;       /* VkCullModeFlags */
    uint32_t front_face;      /* VkFrontFace */
    uint32_t primitive_topology;
    uint32_t viewport_count;
    uint32_t scissor_count;
    uint32_t vertex_strides[BIFROST_DYN_MAX_VERTEX_BINDINGS];
    uint32_t vertex_stride_mask; /* bindings whose stride was set */
    uint32_t depth_test_enable;
    uint32_t depth_write_enable;
    uint32_t depth_compare_op;
    uint32_t depth_bounds_test_enable;
    uint32_t stencil_test_enable;
    BifrostEdsStencilOp stencil_front;
    BifrostEdsStencilOp stencil_back;
} BifrostEdsState;

void bifrost_eds_state_reset(BifrostEdsState* state);

/* Canonical variant key for the fields in dynamic_mask: fields outside
 * the mask (and unset fields, which take the pipeline's baked value)
 * do not affect the key. *out_hash is a 64-bit FNV-1a over the key
 * fields; equality is by bifrost_eds_key_equal, not by hash alone. */
typedef struct BifrostEdsKey {
    uint32_t dynamic_mask;
    BifrostEdsState state;    /* only dynamic_mask fields are meaningful */
} BifrostEdsKey;

void bifrost_eds_make_key(const BifrostEdsState* state,
                          const BifrostEdsState* baked,
                          uint32_t dynamic_mask, BifrostEdsKey* out);
bool bifrost_eds_key_equal(const BifrostEdsKey* a, const BifrostEdsKey* b);
uint64_t bifrost_eds_key_hash(const BifrostEdsKey* key);

/* Upper bound on distinct variant keys for a dynamic_mask, from the
 * field domains (cull 4, front face 2, topology 11, viewport/scissor
 * counts capped at 16 each in the bound, depth/stencil booleans and
 * compare ops, stencil ops). Vertex strides and stencil masks/
 * references are application-valued, so the bound saturates at
 * UINT64_MAX when those are dynamic: the layer's bounded variant
 * cache is the operative limit there, and it is reported in stats. */
uint64_t bifrost_eds_variant_bound(uint32_t dynamic_mask);

#ifdef __cplusplus
}
#endif

#endif /* BIFROST_DYNAMIC_H_ */
