/* VK_KHR_dynamic_rendering + VK_EXT_extended_dynamic_state emulation for
 * drivers without native support (stock Vulkan 1.1 Mali). Registry class:
 * VARIANT for both — the rendering/state contract is preserved, the
 * mechanism differs:
 *
 * Dynamic rendering:
 *  - vkCmdBeginRendering is translated to a synthesized classic
 *    VkRenderPass + VkFramebuffer from a bounded, pin-aware cache
 *    (src/dynamic.c). Attachment formats/samples come from tracked
 *    image/view creation; load/store/clear values, resolve attachments,
 *    viewMask (multiview render pass) and layerCount are carried over.
 *  - Suspend/resume maps to forced STORE on suspend and forced LOAD on
 *    resume. Secondary command buffers use contents=SECONDARY; the
 *    inheritance rendering info is tracked so pipeline variants in a
 *    secondary resolve against a compatible synthesized render pass.
 *  - Pipelines created with VkPipelineRenderingCreateInfo are created
 *    against a synthesized compatible render pass (same formats and
 *    samples; load/store/layout are not part of render-pass
 *    compatibility). The create info is deep-cloned so EDS variants can
 *    be built later.
 *
 * Extended dynamic state (EDS1):
 *  - vkCmdSet* state is captured per command buffer. A pipeline that
 *    declared EDS states dynamic gets variant pipelines with the
 *    effective state baked in, created on demand in a bounded
 *    per-pipeline cache (32 variants; beyond that the least recently
 *    used variant not bound in the current command buffer is evicted,
 *    and if all are bound the cache exceeds the bound rather than
 *    destroying a bound pipeline). Binding a pipeline, or changing EDS
 *    state while one is bound, binds the matching variant.
 *  - Viewport/scissor-with-count forward to vkCmdSetViewport/Scissor
 *    plus a variant with the matching viewport/scissor count.
 *    BindVertexBuffers2 forwards to vkCmdBindVertexBuffers plus a
 *    variant with the matching binding strides (first 8 bindings).
 *  - Stencil compare/write masks and reference are core dynamic states
 *    in Vulkan 1.0 when declared; they are captured into the variant
 *    key and also forwarded to the driver entry points when present.
 *
 * Known limits (documented in docs/porter): at most 8 color
 * attachments; a separate stencil attachment whose format differs from
 * depth is dropped (classic render passes have one depth/stencil
 * attachment); attachment samples for views of untracked images
 * (swapchain) default to 1; EDS2 states are not emulated; variant
 * pipelines are destroyed with the app pipeline, so destroying a
 * pipeline still bound in a pending command buffer is as invalid as
 * in native Vulkan. Device gate on real Mali hardware not yet run.
 *
 * When the driver provides a feature natively, that half passes
 * through untouched.
 */
#include "../include/bifrost/bifrost.h"

#include <stdlib.h>
#include <string.h>

#define DYN_RP_CACHE_CAPACITY 128u
#define DYN_FB_CACHE_CAPACITY 256u
#define DYN_VARIANT_CACHE_CAPACITY 32u
#define DYN_MAX_PINS 64u

typedef struct DynImageInfo {
    VkFormat format;
    uint32_t samples;
} DynImageInfo;

typedef struct DynViewInfo {
    VkImage image;
    VkFormat format;
    uint32_t samples;
} DynViewInfo;

typedef struct DynVariant {
    BifrostEdsKey key;
    uint64_t render_pass; /* synthesized RP the variant was built for, 0 = app/native */
    VkPipeline pipeline;
    uint64_t last_use;
    struct DynVariant* next;
} DynVariant;

/* Deep-cloned graphics pipeline create info for variant creation. All
 * pointers in `info` reference the clone's own allocations. */
typedef struct DynPipelineClone {
    VkGraphicsPipelineCreateInfo info;
    VkPipelineShaderStageCreateInfo* stages;
    char** stage_names;
    VkPipelineVertexInputStateCreateInfo* vertex_input;
    VkVertexInputBindingDescription* bindings;
    VkVertexInputAttributeDescription* attributes;
    VkPipelineInputAssemblyStateCreateInfo* input_assembly;
    VkPipelineViewportStateCreateInfo* viewport;
    VkViewport* viewports;
    VkRect2D* scissors;
    VkPipelineRasterizationStateCreateInfo* raster;
    VkPipelineMultisampleStateCreateInfo* multisample;
    VkSampleMask* sample_mask;
    VkPipelineDepthStencilStateCreateInfo* depth_stencil;
    VkPipelineColorBlendStateCreateInfo* blend;
    VkPipelineColorBlendAttachmentState* blend_attachments;
    VkPipelineDynamicStateCreateInfo* dynamic;
    uint32_t* dynamic_states;
    VkPipelineRenderingCreateInfo* rendering;
    VkFormat* rendering_color_formats;
} DynPipelineClone;

typedef struct DynPipeline {
    VkPipeline app_pipeline;
    DynPipelineClone clone;
    uint32_t eds_mask;          /* EDS1 states declared dynamic */
    BifrostEdsState baked;      /* static state values from create info */
    bool has_rendering_info;    /* created with PipelineRenderingCreateInfo */
    VkRenderPass app_render_pass;
    DynVariant* variants;
    uint32_t variant_count;
    uint64_t tick;
} DynPipeline;

typedef struct DynCmdState {
    VkCommandBuffer cmd;
    BifrostEdsState eds;
    VkPipeline bound_app_pipeline;
    VkPipeline bound_variant;
    bool in_dynamic_rendering;
    uint64_t current_render_pass; /* synthesized RP, pinned */
    /* Inheritance (secondary CB) rendering formats. */
    bool has_inheritance;
    BifrostDynRenderingDesc inheritance_desc;
    uint64_t inheritance_render_pass; /* pinned */
    /* Pins held until reset/free. */
    uint64_t rp_pins[DYN_MAX_PINS];
    uint32_t rp_pin_count;
    uint64_t fb_pins[DYN_MAX_PINS];
    uint32_t fb_pin_count;
} DynCmdState;

struct BifrostDynamicDeviceCtx {
    BifrostDeviceDispatch* dev;
    BifrostDynCache* cache;
    BifrostHandleMap images;
    BifrostHandleMap views;
    BifrostHandleMap pipelines;
    BifrostHandleMap cmdbufs;
    pthread_mutex_t lock; /* guards pipeline/variant/cmd state */
};

bool bifrost_dynamic_emulates_rendering(BifrostDeviceDispatch* dev) {
    return dev && dev->dynamic_ctx && !dev->has_native_dynamic_rendering;
}

bool bifrost_dynamic_emulates_eds(BifrostDeviceDispatch* dev) {
    return dev && dev->dynamic_ctx && !dev->has_native_extended_dynamic_state;
}

/* ---- Cache backend: real render pass / framebuffer synthesis ---- */

static int backend_create_render_pass(void* ctx, const BifrostDynRenderingDesc* desc,
                                      uint64_t* out_handle) {
    BifrostDeviceDispatch* dev = (BifrostDeviceDispatch*)ctx;
    VkAttachmentDescription atts[BIFROST_DYN_MAX_COLOR_ATTACHMENTS * 2 + 2];
    VkAttachmentReference color_refs[BIFROST_DYN_MAX_COLOR_ATTACHMENTS];
    VkAttachmentReference resolve_refs[BIFROST_DYN_MAX_COLOR_ATTACHMENTS];
    uint32_t att_count = 0;
    bool any_resolve = false;
    for (uint32_t i = 0; i < desc->color_count; i++) {
        const BifrostDynAttachment* a = &desc->colors[i];
        VkAttachmentDescription* d = &atts[att_count];
        memset(d, 0, sizeof(*d));
        d->format = (VkFormat)a->format;
        d->samples = a->samples;
        d->loadOp = a->load_op;
        d->storeOp = a->store_op;
        d->stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        d->stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        d->initialLayout = (VkImageLayout)a->layout;
        d->finalLayout = (VkImageLayout)a->layout;
        color_refs[i].attachment = att_count++;
        color_refs[i].layout = (VkImageLayout)a->layout;
        resolve_refs[i].attachment = 0xFFFFFFFFu; /* VK_ATTACHMENT_UNUSED */
        resolve_refs[i].layout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (a->resolve_mode != 0 && a->resolve_format != 0) any_resolve = true;
    }
    if (any_resolve) {
        for (uint32_t i = 0; i < desc->color_count; i++) {
            const BifrostDynAttachment* a = &desc->colors[i];
            if (a->resolve_mode == 0 || a->resolve_format == 0) continue;
            VkAttachmentDescription* d = &atts[att_count];
            memset(d, 0, sizeof(*d));
            d->format = (VkFormat)a->resolve_format;
            d->samples = 1;
            d->loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            d->storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            d->stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            d->stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            d->initialLayout = (VkImageLayout)a->resolve_layout;
            d->finalLayout = (VkImageLayout)a->resolve_layout;
            resolve_refs[i].attachment = att_count++;
            resolve_refs[i].layout = (VkImageLayout)a->resolve_layout;
        }
    }
    VkAttachmentReference depth_ref;
    bool has_depth = desc->depth.format != 0;
    if (has_depth) {
        const BifrostDynAttachment* a = &desc->depth;
        VkAttachmentDescription* d = &atts[att_count];
        memset(d, 0, sizeof(*d));
        d->format = (VkFormat)a->format;
        d->samples = a->samples;
        d->loadOp = a->load_op;
        d->storeOp = a->store_op;
        d->stencilLoadOp = a->stencil_load_op;
        d->stencilStoreOp = a->stencil_store_op;
        d->initialLayout = (VkImageLayout)a->layout;
        d->finalLayout = (VkImageLayout)a->layout;
        depth_ref.attachment = att_count++;
        depth_ref.layout = (VkImageLayout)a->layout;
        if (a->resolve_mode != 0 && a->resolve_format != 0) {
            /* Depth resolve needs VK_KHR_depth_stencil_resolve render
             * pass 2; classic synthesis stores the MSAA depth instead.
             * Documented limit; the resolve view is not written. */
            bifrost_logw("dynamic rendering: depth resolve not representable in classic render pass, ignored");
        }
    }

    VkSubpassDescription subpass;
    memset(&subpass, 0, sizeof(subpass));
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = desc->color_count;
    subpass.pColorAttachments = desc->color_count ? color_refs : NULL;
    subpass.pResolveAttachments = any_resolve ? resolve_refs : NULL;
    subpass.pDepthStencilAttachment = has_depth ? &depth_ref : NULL;

    /* External dependencies preserve load/store contents across the
     * synthesized pass boundary (dynamic rendering has implicit
     * synchronization at begin/end). */
    VkSubpassDependency deps[2];
    memset(deps, 0, sizeof(deps));
    VkFlags stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                     VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                     VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    VkFlags access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                     VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                     VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                     VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[0].srcSubpass = 0xFFFFFFFFu; /* VK_SUBPASS_EXTERNAL */
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = stages;
    deps[0].dstStageMask = stages;
    deps[0].srcAccessMask = access;
    deps[0].dstAccessMask = access;
    deps[0].dependencyFlags = 0x1; /* VK_DEPENDENCY_BY_REGION_BIT */
    deps[1] = deps[0];
    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = 0xFFFFFFFFu;

    VkRenderPassMultiviewCreateInfo multiview;
    uint32_t view_mask = desc->view_mask;
    memset(&multiview, 0, sizeof(multiview));
    multiview.sType = VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO;
    multiview.subpassCount = 1;
    multiview.pViewMasks = &view_mask;

    VkRenderPassCreateInfo info;
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.pNext = desc->view_mask ? &multiview : NULL;
    info.attachmentCount = att_count;
    info.pAttachments = att_count ? atts : NULL;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 2;
    info.pDependencies = deps;

    VkRenderPass rp = VK_NULL_HANDLE;
    VkResult res = dev->CreateRenderPass(dev->device, &info, NULL, &rp);
    if (res != VK_SUCCESS || rp == VK_NULL_HANDLE) return -1;
    *out_handle = (uint64_t)(uintptr_t)rp;
    atomic_fetch_add(&g_bifrost_telemetry.dynamic_renderpasses_synthesized, 1);
    return 0;
}

static void backend_destroy_render_pass(void* ctx, uint64_t handle) {
    BifrostDeviceDispatch* dev = (BifrostDeviceDispatch*)ctx;
    dev->DestroyRenderPass(dev->device, (VkRenderPass)(uintptr_t)handle, NULL);
}

static int backend_create_framebuffer(void* ctx, uint64_t render_pass,
                                      const uint64_t* views, uint32_t view_count,
                                      uint32_t width, uint32_t height, uint32_t layers,
                                      uint64_t* out_handle) {
    BifrostDeviceDispatch* dev = (BifrostDeviceDispatch*)ctx;
    VkImageView fb_views[BIFROST_DYN_MAX_COLOR_ATTACHMENTS * 2 + 2];
    for (uint32_t i = 0; i < view_count; i++) fb_views[i] = (VkImageView)(uintptr_t)views[i];
    VkFramebufferCreateInfo info;
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    info.renderPass = (VkRenderPass)(uintptr_t)render_pass;
    info.attachmentCount = view_count;
    info.pAttachments = view_count ? fb_views : NULL;
    info.width = width;
    info.height = height;
    info.layers = layers;
    VkFramebuffer fb = VK_NULL_HANDLE;
    VkResult res = dev->CreateFramebuffer(dev->device, &info, NULL, &fb);
    if (res != VK_SUCCESS || fb == VK_NULL_HANDLE) return -1;
    *out_handle = (uint64_t)(uintptr_t)fb;
    return 0;
}

static void backend_destroy_framebuffer(void* ctx, uint64_t handle) {
    BifrostDeviceDispatch* dev = (BifrostDeviceDispatch*)ctx;
    dev->DestroyFramebuffer(dev->device, (VkFramebuffer)(uintptr_t)handle, NULL);
}

void bifrost_dynamic_device_init(BifrostDeviceDispatch* dev) {
    if (!dev || dev->dynamic_ctx) return;
    if (dev->has_native_dynamic_rendering && dev->has_native_extended_dynamic_state) return;
    struct BifrostDynamicDeviceCtx* ctx =
        (struct BifrostDynamicDeviceCtx*)calloc(1, sizeof(*ctx));
    if (!ctx) return;
    ctx->dev = dev;
    BifrostDynBackend backend = { dev, backend_create_render_pass,
                                  backend_destroy_render_pass,
                                  backend_create_framebuffer,
                                  backend_destroy_framebuffer };
    ctx->cache = bifrost_dyn_cache_create(backend, DYN_RP_CACHE_CAPACITY,
                                          DYN_FB_CACHE_CAPACITY);
    bifrost_map_init(&ctx->images, 64);
    bifrost_map_init(&ctx->views, 64);
    bifrost_map_init(&ctx->pipelines, 64);
    bifrost_map_init(&ctx->cmdbufs, 256);
    pthread_mutex_init(&ctx->lock, NULL);
    dev->dynamic_ctx = ctx;
}

static void free_clone(DynPipelineClone* clone);

static void free_pipeline_entry(void* value) {
    DynPipeline* p = (DynPipeline*)value;
    if (!p) return;
    /* Variants are destroyed by bifrost_dynamic_destroy_pipeline /
     * device destroy before this runs; free only the clone here. */
    free_clone(&p->clone);
    free(p);
}

void bifrost_dynamic_device_destroy(BifrostDeviceDispatch* dev) {
    if (!dev || !dev->dynamic_ctx) return;
    struct BifrostDynamicDeviceCtx* ctx = dev->dynamic_ctx;
    dev->dynamic_ctx = NULL;
    /* Destroy variant pipelines before the cache/render passes. The
     * device is idle at this point (DestroyDevice waits). */
    /* Walk pipelines via remove_if collecting variants. */
    /* (Implemented with a predicate that destroys variants.) */
    extern bool bifrost_dyn_destroy_variants_pred(uint64_t, void*, void*);
    bifrost_map_remove_if(&ctx->pipelines, bifrost_dyn_destroy_variants_pred, dev);
    bifrost_map_destroy(&ctx->pipelines, free_pipeline_entry);
    bifrost_map_destroy(&ctx->cmdbufs, free);
    bifrost_map_destroy(&ctx->views, free);
    bifrost_map_destroy(&ctx->images, free);
    bifrost_dyn_cache_destroy(ctx->cache);
    pthread_mutex_destroy(&ctx->lock);
    free(ctx);
}

bool bifrost_dyn_destroy_variants_pred(uint64_t key, void* value, void* user_data) {
    (void)key;
    DynPipeline* p = (DynPipeline*)value;
    BifrostDeviceDispatch* dev = (BifrostDeviceDispatch*)user_data;
    DynVariant* v = p->variants;
    while (v) {
        DynVariant* next = v->next;
        dev->DestroyPipeline(dev->device, v->pipeline, NULL);
        free(v);
        v = next;
    }
    p->variants = NULL;
    p->variant_count = 0;
    return false; /* keep entry; map_destroy frees it */
}

/* ---- Image/view tracking ---- */

void bifrost_dynamic_track_image(BifrostDeviceDispatch* dev, VkImage image,
                                 VkFormat format, uint32_t samples) {
    if (!dev || !dev->dynamic_ctx || image == VK_NULL_HANDLE) return;
    DynImageInfo* info = (DynImageInfo*)calloc(1, sizeof(*info));
    if (!info) return;
    info->format = format;
    info->samples = samples ? samples : 1;
    void* old = NULL;
    bifrost_map_set(&dev->dynamic_ctx->images, bifrost_ptr_key(image), info, &old);
    free(old);
}

void bifrost_dynamic_untrack_image(BifrostDeviceDispatch* dev, VkImage image) {
    if (!dev || !dev->dynamic_ctx || image == VK_NULL_HANDLE) return;
    free(bifrost_map_remove(&dev->dynamic_ctx->images, bifrost_ptr_key(image)));
}

void bifrost_dynamic_track_view(BifrostDeviceDispatch* dev, VkImageView view,
                                VkImage image, VkFormat format) {
    if (!dev || !dev->dynamic_ctx || view == VK_NULL_HANDLE) return;
    DynViewInfo* info = (DynViewInfo*)calloc(1, sizeof(*info));
    if (!info) return;
    info->image = image;
    info->format = format;
    VkFormat orig_fmt = VK_FORMAT_UNDEFINED, actual_fmt = VK_FORMAT_UNDEFINED;
    if (bifrost_bcn_lookup_image(dev, image, &orig_fmt, &actual_fmt) &&
        actual_fmt != VK_FORMAT_UNDEFINED) {
        info->format = actual_fmt;
    }
    info->samples = 1;
    DynImageInfo* img = (DynImageInfo*)bifrost_map_get(
        &dev->dynamic_ctx->images, bifrost_ptr_key(image));
    if (img) info->samples = img->samples;
    void* old = NULL;
    bifrost_map_set(&dev->dynamic_ctx->views, bifrost_ptr_key(view), info, &old);
    free(old);
}

void bifrost_dynamic_untrack_view(BifrostDeviceDispatch* dev, VkImageView view) {
    if (!dev || !dev->dynamic_ctx || view == VK_NULL_HANDLE) return;
    free(bifrost_map_remove(&dev->dynamic_ctx->views, bifrost_ptr_key(view)));
}

static void view_format_samples(BifrostDeviceDispatch* dev, VkImageView view,
                                uint32_t* out_format, uint32_t* out_samples) {
    *out_format = 0;
    *out_samples = 1;
    if (!dev->dynamic_ctx || view == VK_NULL_HANDLE) return;
    DynViewInfo* info = (DynViewInfo*)bifrost_map_get(
        &dev->dynamic_ctx->views, bifrost_ptr_key(view));
    if (info) {
        *out_format = (uint32_t)info->format;
        *out_samples = info->samples;
    }
}

/* ---- Pipeline create-info clone ---- */

static void free_clone(DynPipelineClone* c) {
    if (!c) return;
    if (c->stage_names) {
        for (uint32_t i = 0; i < c->info.stageCount; i++) free(c->stage_names[i]);
    }
    free(c->stage_names);
    free(c->stages);
    free(c->bindings);
    free(c->attributes);
    free(c->vertex_input);
    free(c->input_assembly);
    free(c->viewports);
    free(c->scissors);
    free(c->viewport);
    free(c->raster);
    free(c->sample_mask);
    free(c->multisample);
    free(c->depth_stencil);
    free(c->blend_attachments);
    free(c->blend);
    free(c->dynamic_states);
    free(c->dynamic);
    free(c->rendering_color_formats);
    free(c->rendering);
    memset(c, 0, sizeof(*c));
}

static char* dup_str(const char* s) {
    if (!s) return NULL;
    size_t len = strlen(s) + 1;
    char* out = (char*)malloc(len);
    if (out) memcpy(out, s, len);
    return out;
}

/* Deep-clone the parts of a graphics pipeline create info that variant
 * creation needs. Unknown pNext nodes are dropped except
 * VkPipelineRenderingCreateInfo, which is cloned and re-linked. */
static bool clone_pipeline_info(const VkGraphicsPipelineCreateInfo* src,
                                DynPipelineClone* out) {
    memset(out, 0, sizeof(*out));
    out->info = *src;
    out->info.pNext = NULL;
    out->info.basePipelineHandle = VK_NULL_HANDLE;
    out->info.basePipelineIndex = -1;

    if (src->stageCount > 0 && src->pStages) {
        out->stages = (VkPipelineShaderStageCreateInfo*)calloc(
            src->stageCount, sizeof(VkPipelineShaderStageCreateInfo));
        out->stage_names = (char**)calloc(src->stageCount, sizeof(char*));
        if (!out->stages || !out->stage_names) goto fail;
        for (uint32_t i = 0; i < src->stageCount; i++) {
            out->stages[i] = src->pStages[i];
            out->stages[i].pNext = NULL;
            out->stage_names[i] = dup_str(src->pStages[i].pName);
            out->stages[i].pName = out->stage_names[i];
        }
        out->info.pStages = out->stages;
    }
    if (src->pVertexInputState) {
        const VkPipelineVertexInputStateCreateInfo* vi =
            (const VkPipelineVertexInputStateCreateInfo*)src->pVertexInputState;
        out->vertex_input = (VkPipelineVertexInputStateCreateInfo*)calloc(1, sizeof(*out->vertex_input));
        if (!out->vertex_input) goto fail;
        *out->vertex_input = *vi;
        out->vertex_input->pNext = NULL;
        if (vi->vertexBindingDescriptionCount > 0 && vi->pVertexBindingDescriptions) {
            out->bindings = (VkVertexInputBindingDescription*)calloc(
                vi->vertexBindingDescriptionCount, sizeof(VkVertexInputBindingDescription));
            if (!out->bindings) goto fail;
            memcpy(out->bindings, vi->pVertexBindingDescriptions,
                   vi->vertexBindingDescriptionCount * sizeof(VkVertexInputBindingDescription));
            out->vertex_input->pVertexBindingDescriptions = out->bindings;
        }
        if (vi->vertexAttributeDescriptionCount > 0 && vi->pVertexAttributeDescriptions) {
            out->attributes = (VkVertexInputAttributeDescription*)calloc(
                vi->vertexAttributeDescriptionCount, sizeof(VkVertexInputAttributeDescription));
            if (!out->attributes) goto fail;
            memcpy(out->attributes, vi->pVertexAttributeDescriptions,
                   vi->vertexAttributeDescriptionCount * sizeof(VkVertexInputAttributeDescription));
            out->vertex_input->pVertexAttributeDescriptions = out->attributes;
        }
        out->info.pVertexInputState = out->vertex_input;
    }
    if (src->pInputAssemblyState) {
        out->input_assembly = (VkPipelineInputAssemblyStateCreateInfo*)calloc(1, sizeof(*out->input_assembly));
        if (!out->input_assembly) goto fail;
        *out->input_assembly = *(const VkPipelineInputAssemblyStateCreateInfo*)src->pInputAssemblyState;
        out->input_assembly->pNext = NULL;
        out->info.pInputAssemblyState = out->input_assembly;
    }
    if (src->pViewportState) {
        const VkPipelineViewportStateCreateInfo* vp =
            (const VkPipelineViewportStateCreateInfo*)src->pViewportState;
        out->viewport = (VkPipelineViewportStateCreateInfo*)calloc(1, sizeof(*out->viewport));
        if (!out->viewport) goto fail;
        *out->viewport = *vp;
        out->viewport->pNext = NULL;
        if (vp->viewportCount > 0 && vp->pViewports) {
            out->viewports = (VkViewport*)calloc(vp->viewportCount, sizeof(VkViewport));
            if (!out->viewports) goto fail;
            memcpy(out->viewports, vp->pViewports, vp->viewportCount * sizeof(VkViewport));
            out->viewport->pViewports = out->viewports;
        }
        if (vp->scissorCount > 0 && vp->pScissors) {
            out->scissors = (VkRect2D*)calloc(vp->scissorCount, sizeof(VkRect2D));
            if (!out->scissors) goto fail;
            memcpy(out->scissors, vp->pScissors, vp->scissorCount * sizeof(VkRect2D));
            out->viewport->pScissors = out->scissors;
        }
        out->info.pViewportState = out->viewport;
    }
    if (src->pRasterizationState) {
        out->raster = (VkPipelineRasterizationStateCreateInfo*)calloc(1, sizeof(*out->raster));
        if (!out->raster) goto fail;
        *out->raster = *src->pRasterizationState;
        out->raster->pNext = NULL;
        out->info.pRasterizationState = out->raster;
    }
    if (src->pMultisampleState) {
        const VkPipelineMultisampleStateCreateInfo* ms =
            (const VkPipelineMultisampleStateCreateInfo*)src->pMultisampleState;
        out->multisample = (VkPipelineMultisampleStateCreateInfo*)calloc(1, sizeof(*out->multisample));
        if (!out->multisample) goto fail;
        *out->multisample = *ms;
        out->multisample->pNext = NULL;
        if (ms->pSampleMask) {
            uint32_t words = (ms->rasterizationSamples + 31u) / 32u;
            if (words == 0) words = 1;
            out->sample_mask = (VkSampleMask*)calloc(words, sizeof(VkSampleMask));
            if (!out->sample_mask) goto fail;
            memcpy(out->sample_mask, ms->pSampleMask, words * sizeof(VkSampleMask));
            out->multisample->pSampleMask = out->sample_mask;
        }
        out->info.pMultisampleState = out->multisample;
    }
    if (src->pDepthStencilState) {
        out->depth_stencil = (VkPipelineDepthStencilStateCreateInfo*)calloc(1, sizeof(*out->depth_stencil));
        if (!out->depth_stencil) goto fail;
        *out->depth_stencil = *(const VkPipelineDepthStencilStateCreateInfo*)src->pDepthStencilState;
        out->depth_stencil->pNext = NULL;
        out->info.pDepthStencilState = out->depth_stencil;
    }
    if (src->pColorBlendState) {
        out->blend = (VkPipelineColorBlendStateCreateInfo*)calloc(1, sizeof(*out->blend));
        if (!out->blend) goto fail;
        *out->blend = *src->pColorBlendState;
        out->blend->pNext = NULL;
        if (src->pColorBlendState->attachmentCount > 0 && src->pColorBlendState->pAttachments) {
            out->blend_attachments = (VkPipelineColorBlendAttachmentState*)calloc(
                src->pColorBlendState->attachmentCount, sizeof(VkPipelineColorBlendAttachmentState));
            if (!out->blend_attachments) goto fail;
            memcpy(out->blend_attachments, src->pColorBlendState->pAttachments,
                   src->pColorBlendState->attachmentCount * sizeof(VkPipelineColorBlendAttachmentState));
            out->blend->pAttachments = out->blend_attachments;
        }
        out->info.pColorBlendState = out->blend;
    }
    if (src->pDynamicState) {
        const VkPipelineDynamicStateCreateInfo* dyn =
            (const VkPipelineDynamicStateCreateInfo*)src->pDynamicState;
        out->dynamic = (VkPipelineDynamicStateCreateInfo*)calloc(1, sizeof(*out->dynamic));
        if (!out->dynamic) goto fail;
        *out->dynamic = *dyn;
        out->dynamic->pNext = NULL;
        if (dyn->dynamicStateCount > 0 && dyn->pDynamicStates) {
            out->dynamic_states = (uint32_t*)calloc(dyn->dynamicStateCount, sizeof(uint32_t));
            if (!out->dynamic_states) goto fail;
            memcpy(out->dynamic_states, dyn->pDynamicStates,
                   dyn->dynamicStateCount * sizeof(uint32_t));
            out->dynamic->pDynamicStates = out->dynamic_states;
        }
        out->info.pDynamicState = out->dynamic;
    }
    for (const VkBaseInStructure* cur = (const VkBaseInStructure*)src->pNext; cur; cur = cur->pNext) {
        if (cur->sType == VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO) {
            const VkPipelineRenderingCreateInfo* ri =
                (const VkPipelineRenderingCreateInfo*)cur;
            out->rendering = (VkPipelineRenderingCreateInfo*)calloc(1, sizeof(*out->rendering));
            if (!out->rendering) goto fail;
            *out->rendering = *ri;
            out->rendering->pNext = NULL;
            if (ri->colorAttachmentCount > 0 && ri->pColorAttachmentFormats) {
                out->rendering_color_formats = (VkFormat*)calloc(
                    ri->colorAttachmentCount, sizeof(VkFormat));
                if (!out->rendering_color_formats) goto fail;
                memcpy(out->rendering_color_formats, ri->pColorAttachmentFormats,
                       ri->colorAttachmentCount * sizeof(VkFormat));
                out->rendering->pColorAttachmentFormats = out->rendering_color_formats;
            }
            out->info.pNext = out->rendering;
        }
    }
    return true;
fail:
    free_clone(out);
    return false;
}

static uint32_t eds_bit_for_dynamic_state(uint32_t state) {
    switch (state) {
        case VK_DYNAMIC_STATE_CULL_MODE: return BIFROST_EDS_CULL_MODE;
        case VK_DYNAMIC_STATE_FRONT_FACE: return BIFROST_EDS_FRONT_FACE;
        case VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY: return BIFROST_EDS_PRIMITIVE_TOPOLOGY;
        case VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT: return BIFROST_EDS_VIEWPORT_WITH_COUNT;
        case VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT: return BIFROST_EDS_SCISSOR_WITH_COUNT;
        case VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE: return BIFROST_EDS_VERTEX_BINDING_STRIDE;
        case VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE: return BIFROST_EDS_DEPTH_TEST_ENABLE;
        case VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE: return BIFROST_EDS_DEPTH_WRITE_ENABLE;
        case VK_DYNAMIC_STATE_DEPTH_COMPARE_OP: return BIFROST_EDS_DEPTH_COMPARE_OP;
        case VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE: return BIFROST_EDS_DEPTH_BOUNDS_TEST;
        case VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE: return BIFROST_EDS_STENCIL_TEST_ENABLE;
        case VK_DYNAMIC_STATE_STENCIL_OP: return BIFROST_EDS_STENCIL_OP;
        default: return 0;
    }
}

static void baked_state_from_clone(const DynPipelineClone* clone, BifrostEdsState* baked) {
    bifrost_eds_state_reset(baked);
    if (clone->raster) {
        baked->cull_mode = clone->raster->cullMode;
        baked->front_face = clone->raster->frontFace;
    }
    if (clone->input_assembly) baked->primitive_topology = clone->input_assembly->topology;
    if (clone->viewport) {
        baked->viewport_count = clone->viewport->viewportCount;
        baked->scissor_count = clone->viewport->scissorCount;
    }
    if (clone->vertex_input && clone->bindings) {
        for (uint32_t i = 0; i < clone->vertex_input->vertexBindingDescriptionCount; i++) {
            uint32_t binding = clone->bindings[i].binding;
            if (binding < BIFROST_DYN_MAX_VERTEX_BINDINGS) {
                baked->vertex_strides[binding] = clone->bindings[i].stride;
                baked->vertex_stride_mask |= (1u << binding);
            }
        }
    }
    if (clone->depth_stencil) {
        const VkPipelineDepthStencilStateCreateInfo* ds = clone->depth_stencil;
        baked->depth_test_enable = ds->depthTestEnable ? 1 : 0;
        baked->depth_write_enable = ds->depthWriteEnable ? 1 : 0;
        baked->depth_compare_op = ds->depthCompareOp;
        baked->depth_bounds_test_enable = ds->depthBoundsTestEnable ? 1 : 0;
        baked->stencil_test_enable = ds->stencilTestEnable ? 1 : 0;
        memcpy(&baked->stencil_front, &ds->front, sizeof(baked->stencil_front));
        memcpy(&baked->stencil_back, &ds->back, sizeof(baked->stencil_back));
    }
    baked->set_mask = BIFROST_EDS_ALL;
}

/* Build the descriptor for a compatible render pass from pipeline
 * rendering formats (load/store/layout do not affect compatibility). */
static void desc_from_rendering_formats(const VkPipelineRenderingCreateInfo* ri,
                                        uint32_t samples,
                                        BifrostDynRenderingDesc* desc) {
    memset(desc, 0, sizeof(*desc));
    desc->layer_count = 1;
    desc->view_mask = ri->viewMask;
    desc->color_count = ri->colorAttachmentCount;
    if (desc->color_count > BIFROST_DYN_MAX_COLOR_ATTACHMENTS)
        desc->color_count = BIFROST_DYN_MAX_COLOR_ATTACHMENTS;
    for (uint32_t i = 0; i < desc->color_count; i++) {
        desc->colors[i].format = (uint32_t)ri->pColorAttachmentFormats[i];
        desc->colors[i].samples = samples;
        desc->colors[i].load_op = BIFROST_LOAD_OP_DONT_CARE;
        desc->colors[i].store_op = BIFROST_STORE_OP_STORE;
        desc->colors[i].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }
    if (ri->depthAttachmentFormat != VK_FORMAT_UNDEFINED ||
        ri->stencilAttachmentFormat != VK_FORMAT_UNDEFINED) {
        desc->depth.format = (uint32_t)(ri->depthAttachmentFormat != VK_FORMAT_UNDEFINED
                                            ? ri->depthAttachmentFormat
                                            : ri->stencilAttachmentFormat);
        desc->depth.samples = samples;
        desc->depth.load_op = BIFROST_LOAD_OP_DONT_CARE;
        desc->depth.store_op = BIFROST_STORE_OP_DONT_CARE;
        desc->depth.stencil_load_op = BIFROST_LOAD_OP_DONT_CARE;
        desc->depth.stencil_store_op = BIFROST_STORE_OP_DONT_CARE;
        desc->depth.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    }
}

/* Prepare a clone for driver creation: strip emulated EDS dynamic
 * states (their values are baked per variant), translate
 * viewport/scissor-with-count to core dynamic viewport/scissor, and
 * point renderPass at the synthesized pass when dynamic rendering is
 * emulated. Mutates the clone; callers pass a scratch clone. */
static void prepare_clone_for_driver(BifrostDeviceDispatch* dev,
                                     DynPipelineClone* clone,
                                     const BifrostEdsState* effective,
                                     uint64_t render_pass) {
    if (clone->raster && effective) {
        clone->raster->cullMode = effective->cull_mode;
        clone->raster->frontFace = effective->front_face;
    }
    if (clone->input_assembly && effective)
        clone->input_assembly->topology = effective->primitive_topology;
    if (clone->depth_stencil && effective) {
        VkPipelineDepthStencilStateCreateInfo* ds = clone->depth_stencil;
        ds->depthTestEnable = effective->depth_test_enable ? VK_TRUE : VK_FALSE;
        ds->depthWriteEnable = effective->depth_write_enable ? VK_TRUE : VK_FALSE;
        ds->depthCompareOp = effective->depth_compare_op;
        ds->depthBoundsTestEnable = effective->depth_bounds_test_enable ? VK_TRUE : VK_FALSE;
        ds->stencilTestEnable = effective->stencil_test_enable ? VK_TRUE : VK_FALSE;
        memcpy(&ds->front, &effective->stencil_front, sizeof(ds->front));
        memcpy(&ds->back, &effective->stencil_back, sizeof(ds->back));
    }
    if (clone->viewport && effective) {
        if (effective->viewport_count > 0)
            clone->viewport->viewportCount = effective->viewport_count;
        if (effective->scissor_count > 0)
            clone->viewport->scissorCount = effective->scissor_count;
        /* When viewport/scissor state is dynamic (core or with-count),
         * the arrays are ignored by the driver and may be shorter
         * than the baked count; drop them. Static arrays stay. */
        bool vp_dynamic = false, sc_dynamic = false;
        if (clone->dynamic && clone->dynamic_states) {
            for (uint32_t i = 0; i < clone->dynamic->dynamicStateCount; i++) {
                uint32_t st = clone->dynamic_states[i];
                if (st == VK_DYNAMIC_STATE_VIEWPORT ||
                    st == VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT) vp_dynamic = true;
                if (st == VK_DYNAMIC_STATE_SCISSOR ||
                    st == VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT) sc_dynamic = true;
            }
        }
        if (vp_dynamic) clone->viewport->pViewports = NULL;
        if (sc_dynamic) clone->viewport->pScissors = NULL;
    }
    if (clone->vertex_input && clone->bindings && effective) {
        for (uint32_t i = 0; i < clone->vertex_input->vertexBindingDescriptionCount; i++) {
            uint32_t binding = clone->bindings[i].binding;
            if (binding < BIFROST_DYN_MAX_VERTEX_BINDINGS &&
                (effective->vertex_stride_mask & (1u << binding))) {
                clone->bindings[i].stride = effective->vertex_strides[binding];
            }
        }
    }
    if (clone->dynamic && clone->dynamic_states) {
        uint32_t out_count = 0;
        bool has_viewport = false, has_scissor = false;
        for (uint32_t i = 0; i < clone->dynamic->dynamicStateCount; i++) {
            uint32_t state = clone->dynamic_states[i];
            if (state == VK_DYNAMIC_STATE_VIEWPORT) has_viewport = true;
            if (state == VK_DYNAMIC_STATE_SCISSOR) has_scissor = true;
        }
        for (uint32_t i = 0; i < clone->dynamic->dynamicStateCount; i++) {
            uint32_t state = clone->dynamic_states[i];
            if (bifrost_dynamic_emulates_eds(dev) && eds_bit_for_dynamic_state(state) != 0) {
                if (state == VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT && !has_viewport) {
                    clone->dynamic_states[out_count++] = VK_DYNAMIC_STATE_VIEWPORT;
                    has_viewport = true;
                } else if (state == VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT && !has_scissor) {
                    clone->dynamic_states[out_count++] = VK_DYNAMIC_STATE_SCISSOR;
                    has_scissor = true;
                }
                continue;
            }
            clone->dynamic_states[out_count++] = state;
        }
        clone->dynamic->dynamicStateCount = out_count;
        if (out_count == 0) clone->info.pDynamicState = NULL;
    }
    if (bifrost_dynamic_emulates_rendering(dev) && clone->rendering) {
        clone->info.pNext = NULL;
        clone->info.renderPass = (VkRenderPass)(uintptr_t)render_pass;
        clone->info.subpass = 0;
    }
}

/* Create one driver pipeline from a tracked clone with effective EDS
 * state baked and the given render pass (0 keeps the clone's). Goes
 * through the sanitize path so wireframe/depth-clamp/logic-op/dual-src
 * handling composes. */
static VkResult create_variant_pipeline(BifrostDeviceDispatch* dev,
                                        const DynPipeline* tracked,
                                        const BifrostEdsState* effective,
                                        uint64_t render_pass,
                                        VkPipeline* out_pipeline) {
    DynPipelineClone scratch;
    if (!clone_pipeline_info(&tracked->clone.info, &scratch)) {
        /* clone_pipeline_info drops pNext except rendering info; the
         * tracked clone already carries it, so re-clone from a
         * reconstructed info. */
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    /* The scratch clone lost the rendering info link if the tracked
     * clone's pNext was not the rendering struct; restore from tracked. */
    if (tracked->clone.rendering && !scratch.rendering) {
        scratch.rendering = (VkPipelineRenderingCreateInfo*)calloc(1, sizeof(*scratch.rendering));
        if (!scratch.rendering) {
            free_clone(&scratch);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        *scratch.rendering = *tracked->clone.rendering;
        scratch.rendering->pNext = NULL;
        if (tracked->clone.rendering_color_formats) {
            scratch.rendering_color_formats = (VkFormat*)calloc(
                scratch.rendering->colorAttachmentCount, sizeof(VkFormat));
            if (!scratch.rendering_color_formats) {
                free_clone(&scratch);
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
            memcpy(scratch.rendering_color_formats,
                   tracked->clone.rendering_color_formats,
                   scratch.rendering->colorAttachmentCount * sizeof(VkFormat));
            scratch.rendering->pColorAttachmentFormats = scratch.rendering_color_formats;
        }
        scratch.info.pNext = scratch.rendering;
    }
    prepare_clone_for_driver(dev, &scratch, effective, render_pass);
    VkResult res = bifrost_sanitize_graphics_pipelines(
        dev, VK_NULL_HANDLE, 1, &scratch.info, NULL, out_pipeline);
    free_clone(&scratch);
    return res;
}

static bool pipeline_needs_tracking(BifrostDeviceDispatch* dev,
                                    const VkGraphicsPipelineCreateInfo* info,
                                    uint32_t* out_eds_mask, bool* out_rendering) {
    uint32_t mask = 0;
    if (info->pDynamicState) {
        const VkPipelineDynamicStateCreateInfo* dyn =
            (const VkPipelineDynamicStateCreateInfo*)info->pDynamicState;
        if (dyn->pDynamicStates) {
            for (uint32_t i = 0; i < dyn->dynamicStateCount; i++)
                mask |= eds_bit_for_dynamic_state(dyn->pDynamicStates[i]);
        }
    }
    bool rendering = false;
    for (const VkBaseInStructure* cur = (const VkBaseInStructure*)info->pNext; cur; cur = cur->pNext) {
        if (cur->sType == VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO) rendering = true;
    }
    *out_eds_mask = mask;
    *out_rendering = rendering;
    if (rendering && bifrost_dynamic_emulates_rendering(dev)) return true;
    if (mask != 0 && bifrost_dynamic_emulates_eds(dev)) return true;
    return false;
}

VkResult bifrost_dynamic_create_graphics_pipelines(
    BifrostDeviceDispatch* dev, VkPipelineCache cache, uint32_t count,
    const VkGraphicsPipelineCreateInfo* infos,
    const VkAllocationCallbacks* alloc, VkPipeline* pipelines) {
    if (!dev->dynamic_ctx || count == 0 || !infos) {
        return bifrost_sanitize_graphics_pipelines(dev, cache, count, infos, alloc, pipelines);
    }
    bool any_tracked = false;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t mask; bool rendering;
        if (pipeline_needs_tracking(dev, &infos[i], &mask, &rendering)) any_tracked = true;
    }
    if (!any_tracked) {
        return bifrost_sanitize_graphics_pipelines(dev, cache, count, infos, alloc, pipelines);
    }

    VkResult first_error = VK_SUCCESS;
    for (uint32_t i = 0; i < count; i++) {
        pipelines[i] = VK_NULL_HANDLE;
        uint32_t mask; bool rendering;
        if (!pipeline_needs_tracking(dev, &infos[i], &mask, &rendering)) {
            VkResult res = bifrost_sanitize_graphics_pipelines(
                dev, cache, 1, &infos[i], alloc, &pipelines[i]);
            if (res != VK_SUCCESS && first_error == VK_SUCCESS) first_error = res;
            continue;
        }
        DynPipeline* tracked = (DynPipeline*)calloc(1, sizeof(*tracked));
        if (!tracked) {
            if (first_error == VK_SUCCESS) first_error = VK_ERROR_OUT_OF_HOST_MEMORY;
            continue;
        }
        if (!clone_pipeline_info(&infos[i], &tracked->clone)) {
            free(tracked);
            if (first_error == VK_SUCCESS) first_error = VK_ERROR_OUT_OF_HOST_MEMORY;
            continue;
        }
        tracked->eds_mask = mask;
        tracked->has_rendering_info = rendering;
        tracked->app_render_pass = infos[i].renderPass;
        baked_state_from_clone(&tracked->clone, &tracked->baked);

        uint64_t render_pass = 0;
        if (rendering && bifrost_dynamic_emulates_rendering(dev) && tracked->clone.rendering) {
            uint32_t samples = tracked->clone.multisample
                                   ? tracked->clone.multisample->rasterizationSamples : 1;
            BifrostDynRenderingDesc desc;
            desc_from_rendering_formats(tracked->clone.rendering, samples, &desc);
            render_pass = bifrost_dyn_cache_render_pass(dev->dynamic_ctx->cache, &desc);
            if (render_pass == 0) {
                free_clone(&tracked->clone);
                free(tracked);
                if (first_error == VK_SUCCESS) first_error = VK_ERROR_OUT_OF_HOST_MEMORY;
                continue;
            }
            /* The base pipeline names this render pass for its whole
             * lifetime; keep the pin (released at device destroy). */
        }
        VkResult res = create_variant_pipeline(dev, tracked, &tracked->baked,
                                               render_pass, &pipelines[i]);
        if (res != VK_SUCCESS) {
            free_clone(&tracked->clone);
            free(tracked);
            if (first_error == VK_SUCCESS) first_error = res;
            continue;
        }
        tracked->app_pipeline = pipelines[i];
        void* old = NULL;
        bifrost_map_set(&dev->dynamic_ctx->pipelines,
                        bifrost_ptr_key(pipelines[i]), tracked, &old);
        if (old) free_pipeline_entry(old);
    }
    return first_error;
}

bool bifrost_dynamic_destroy_pipeline(BifrostDeviceDispatch* dev, VkPipeline pipeline) {
    if (!dev->dynamic_ctx || pipeline == VK_NULL_HANDLE) return false;
    DynPipeline* tracked = (DynPipeline*)bifrost_map_remove(
        &dev->dynamic_ctx->pipelines, bifrost_ptr_key(pipeline));
    if (!tracked) return false;
    DynVariant* v = tracked->variants;
    while (v) {
        DynVariant* next = v->next;
        dev->DestroyPipeline(dev->device, v->pipeline, NULL);
        free(v);
        v = next;
    }
    free_clone(&tracked->clone);
    free(tracked);
    return true; /* caller destroys the app pipeline itself */
}

/* ---- Command buffer state ---- */

static DynCmdState* cmd_state(BifrostDeviceDispatch* dev, VkCommandBuffer cmd,
                              bool create) {
    if (!dev->dynamic_ctx || cmd == VK_NULL_HANDLE) return NULL;
    DynCmdState* st = (DynCmdState*)bifrost_map_get(
        &dev->dynamic_ctx->cmdbufs, bifrost_ptr_key(cmd));
    if (!st && create) {
        st = (DynCmdState*)calloc(1, sizeof(*st));
        if (!st) return NULL;
        st->cmd = cmd;
        void* old = NULL;
        bifrost_map_set(&dev->dynamic_ctx->cmdbufs, bifrost_ptr_key(cmd), st, &old);
        free(old);
    }
    return st;
}

static void release_cmd_pins(BifrostDeviceDispatch* dev, DynCmdState* st) {
    for (uint32_t i = 0; i < st->rp_pin_count; i++)
        bifrost_dyn_cache_unpin_rp(dev->dynamic_ctx->cache, st->rp_pins[i]);
    for (uint32_t i = 0; i < st->fb_pin_count; i++)
        bifrost_dyn_cache_unpin_fb(dev->dynamic_ctx->cache, st->fb_pins[i]);
    st->rp_pin_count = 0;
    st->fb_pin_count = 0;
    st->current_render_pass = 0;
    st->inheritance_render_pass = 0;
}

static void pin_rp(DynCmdState* st, uint64_t handle) {
    if (handle && st->rp_pin_count < DYN_MAX_PINS) st->rp_pins[st->rp_pin_count++] = handle;
}
static void pin_fb(DynCmdState* st, uint64_t handle) {
    if (handle && st->fb_pin_count < DYN_MAX_PINS) st->fb_pins[st->fb_pin_count++] = handle;
}

void bifrost_dynamic_cmdbuf_begin(BifrostDeviceDispatch* dev, VkCommandBuffer cmd,
                                  const VkCommandBufferBeginInfo* begin_info) {
    if (!dev->dynamic_ctx) return;
    DynCmdState* st = cmd_state(dev, cmd, true);
    if (!st) return;
    pthread_mutex_lock(&dev->dynamic_ctx->lock);
    release_cmd_pins(dev, st);
    bifrost_eds_state_reset(&st->eds);
    st->bound_app_pipeline = VK_NULL_HANDLE;
    st->bound_variant = VK_NULL_HANDLE;
    st->in_dynamic_rendering = false;
    st->has_inheritance = false;
    memset(&st->inheritance_desc, 0, sizeof(st->inheritance_desc));
    if (begin_info && begin_info->pInheritanceInfo) {
        const VkBaseInStructure* inh =
            (const VkBaseInStructure*)begin_info->pInheritanceInfo;
        for (const VkBaseInStructure* cur = inh; cur; cur = cur->pNext) {
            if (cur->sType == VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO) {
                const VkCommandBufferInheritanceRenderingInfo* ri =
                    (const VkCommandBufferInheritanceRenderingInfo*)cur;
                VkPipelineRenderingCreateInfo fake;
                memset(&fake, 0, sizeof(fake));
                fake.viewMask = ri->viewMask;
                fake.colorAttachmentCount = ri->colorAttachmentCount;
                fake.pColorAttachmentFormats = ri->pColorAttachmentFormats;
                fake.depthAttachmentFormat = ri->depthAttachmentFormat;
                fake.stencilAttachmentFormat = ri->stencilAttachmentFormat;
                desc_from_rendering_formats(&fake, ri->rasterizationSamples,
                                            &st->inheritance_desc);
                st->has_inheritance = true;
            }
        }
    }
    pthread_mutex_unlock(&dev->dynamic_ctx->lock);
}

void bifrost_dynamic_cmdbuf_reset(BifrostDeviceDispatch* dev, VkCommandBuffer cmd) {
    if (!dev->dynamic_ctx) return;
    DynCmdState* st = cmd_state(dev, cmd, false);
    if (!st) return;
    pthread_mutex_lock(&dev->dynamic_ctx->lock);
    release_cmd_pins(dev, st);
    bifrost_eds_state_reset(&st->eds);
    st->bound_app_pipeline = VK_NULL_HANDLE;
    st->bound_variant = VK_NULL_HANDLE;
    st->in_dynamic_rendering = false;
    st->has_inheritance = false;
    pthread_mutex_unlock(&dev->dynamic_ctx->lock);
}

void bifrost_dynamic_cmdbuf_free(BifrostDeviceDispatch* dev, VkCommandBuffer cmd) {
    if (!dev->dynamic_ctx) return;
    DynCmdState* st = (DynCmdState*)bifrost_map_remove(
        &dev->dynamic_ctx->cmdbufs, bifrost_ptr_key(cmd));
    if (!st) return;
    pthread_mutex_lock(&dev->dynamic_ctx->lock);
    release_cmd_pins(dev, st);
    pthread_mutex_unlock(&dev->dynamic_ctx->lock);
    free(st);
}

/* ---- Dynamic rendering begin/end ---- */

static void fill_attachment(BifrostDeviceDispatch* dev,
                            const VkRenderingAttachmentInfo* src,
                            BifrostDynAttachment* dst) {
    memset(dst, 0, sizeof(*dst));
    if (!src || src->imageView == VK_NULL_HANDLE) return;
    view_format_samples(dev, src->imageView, &dst->format, &dst->samples);
    dst->load_op = src->loadOp;
    dst->store_op = src->storeOp;
    dst->stencil_load_op = src->loadOp;
    dst->stencil_store_op = src->storeOp;
    dst->layout = (uint32_t)src->imageLayout;
    dst->resolve_mode = src->resolveMode;
    if (src->resolveImageView != VK_NULL_HANDLE) {
        uint32_t resolve_samples = 1;
        view_format_samples(dev, src->resolveImageView, &dst->resolve_format,
                            &resolve_samples);
        dst->resolve_layout = (uint32_t)src->resolveImageLayout;
    }
}

void bifrost_dynamic_cmd_begin_rendering(BifrostDeviceDispatch* dev,
                                         VkCommandBuffer cmd,
                                         const VkRenderingInfo* info) {
    if (!bifrost_dynamic_emulates_rendering(dev)) {
        if (dev->CmdBeginRendering) dev->CmdBeginRendering(cmd, info);
        return;
    }
    if (!info) return;
    DynCmdState* st = cmd_state(dev, cmd, true);
    if (!st) return;

    BifrostDynRenderingDesc desc;
    memset(&desc, 0, sizeof(desc));
    desc.flags = info->flags;
    desc.layer_count = info->layerCount;
    desc.view_mask = info->viewMask;
    desc.color_count = info->colorAttachmentCount;
    if (desc.color_count > BIFROST_DYN_MAX_COLOR_ATTACHMENTS) {
        bifrost_loge("dynamic rendering: %u color attachments exceeds emulated limit %u, truncating",
                     desc.color_count, BIFROST_DYN_MAX_COLOR_ATTACHMENTS);
        desc.color_count = BIFROST_DYN_MAX_COLOR_ATTACHMENTS;
    }
    for (uint32_t i = 0; i < desc.color_count; i++)
        fill_attachment(dev, &info->pColorAttachments[i], &desc.colors[i]);
    fill_attachment(dev, info->pDepthAttachment, &desc.depth);
    fill_attachment(dev, info->pStencilAttachment, &desc.stencil);
    bool stencil_dropped = false;
    if (desc.stencil.format != 0 && desc.depth.format != 0 &&
        desc.stencil.format != desc.depth.format) {
        /* Documented limit: one classic depth/stencil attachment. */
        memset(&desc.stencil, 0, sizeof(desc.stencil));
        stencil_dropped = true;
    }
    (void)stencil_dropped;

    uint64_t rp = bifrost_dyn_cache_render_pass(dev->dynamic_ctx->cache, &desc);
    if (rp == 0) {
        bifrost_loge("dynamic rendering: render pass synthesis failed");
        return;
    }

    /* Framebuffer views in synthesized attachment order: colors,
     * color resolves, depth. */
    uint64_t views[BIFROST_DYN_MAX_COLOR_ATTACHMENTS * 2 + 2];
    uint32_t view_count = 0;
    for (uint32_t i = 0; i < desc.color_count; i++)
        views[view_count++] = (uint64_t)(uintptr_t)info->pColorAttachments[i].imageView;
    bool any_resolve = false;
    for (uint32_t i = 0; i < desc.color_count; i++)
        if (desc.colors[i].resolve_mode != 0 && desc.colors[i].resolve_format != 0)
            any_resolve = true;
    if (any_resolve) {
        for (uint32_t i = 0; i < desc.color_count; i++) {
            if (desc.colors[i].resolve_mode != 0 && desc.colors[i].resolve_format != 0)
                views[view_count++] =
                    (uint64_t)(uintptr_t)info->pColorAttachments[i].resolveImageView;
        }
    }
    if (desc.depth.format != 0) {
        VkImageView depth_view = info->pDepthAttachment
                                     ? info->pDepthAttachment->imageView
                                     : info->pStencilAttachment->imageView;
        views[view_count++] = (uint64_t)(uintptr_t)depth_view;
    }
    uint32_t width = (uint32_t)(info->renderArea.offset.x + (int32_t)info->renderArea.extent.width);
    uint32_t height = (uint32_t)(info->renderArea.offset.y + (int32_t)info->renderArea.extent.height);
    uint32_t layers = info->layerCount ? info->layerCount : 1;
    uint64_t fb = bifrost_dyn_cache_framebuffer(
        dev->dynamic_ctx->cache, rp, views, view_count, width, height, layers);
    if (fb == 0) {
        bifrost_dyn_cache_unpin_rp(dev->dynamic_ctx->cache, rp);
        bifrost_loge("dynamic rendering: framebuffer synthesis failed");
        return;
    }

    /* Clear values in attachment order. */
    VkClearValue clears[BIFROST_DYN_MAX_COLOR_ATTACHMENTS * 2 + 2];
    uint32_t clear_count = 0;
    for (uint32_t i = 0; i < desc.color_count; i++)
        clears[clear_count++] = info->pColorAttachments[i].clearValue;
    if (any_resolve) {
        for (uint32_t i = 0; i < desc.color_count; i++) {
            if (desc.colors[i].resolve_mode != 0 && desc.colors[i].resolve_format != 0) {
                memset(&clears[clear_count], 0, sizeof(VkClearValue));
                clear_count++;
            }
        }
    }
    if (desc.depth.format != 0) {
        const VkRenderingAttachmentInfo* d =
            info->pDepthAttachment ? info->pDepthAttachment : info->pStencilAttachment;
        clears[clear_count++] = d->clearValue;
    }

    pthread_mutex_lock(&dev->dynamic_ctx->lock);
    pin_rp(st, rp);
    pin_fb(st, fb);
    st->current_render_pass = rp;
    st->in_dynamic_rendering = true;
    pthread_mutex_unlock(&dev->dynamic_ctx->lock);

    VkRenderPassBeginInfo begin;
    memset(&begin, 0, sizeof(begin));
    begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    begin.renderPass = (VkRenderPass)(uintptr_t)rp;
    begin.framebuffer = (VkFramebuffer)(uintptr_t)fb;
    begin.renderArea = info->renderArea;
    begin.clearValueCount = clear_count;
    begin.pClearValues = clear_count ? clears : NULL;
    uint32_t contents = (info->flags & VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT)
                            ? VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS
                            : VK_SUBPASS_CONTENTS_INLINE;
    dev->CmdBeginRenderPass(cmd, &begin, contents);
    atomic_fetch_add(&g_bifrost_telemetry.dynamic_rendering_translations, 1);
    BifrostDynCacheStats stats;
    bifrost_dyn_cache_stats(dev->dynamic_ctx->cache, &stats);
    atomic_store(&g_bifrost_telemetry.dynamic_framebuffer_cache_hits, stats.fb_hits);
    atomic_store(&g_bifrost_telemetry.dynamic_framebuffer_cache_misses, stats.fb_misses);
}

void bifrost_dynamic_cmd_end_rendering(BifrostDeviceDispatch* dev,
                                       VkCommandBuffer cmd) {
    if (!bifrost_dynamic_emulates_rendering(dev)) {
        if (dev->CmdEndRendering) dev->CmdEndRendering(cmd);
        return;
    }
    DynCmdState* st = cmd_state(dev, cmd, false);
    dev->CmdEndRenderPass(cmd);
    if (st) {
        pthread_mutex_lock(&dev->dynamic_ctx->lock);
        st->in_dynamic_rendering = false;
        st->current_render_pass = 0;
        pthread_mutex_unlock(&dev->dynamic_ctx->lock);
    }
}

/* ---- EDS variant resolution ---- */

/* Render pass a variant must be built for in this command buffer:
 * current synthesized pass inside dynamic rendering, inheritance pass
 * in a secondary, else 0 (app render pass / native rendering info). */
static uint64_t variant_render_pass(BifrostDeviceDispatch* dev, DynCmdState* st) {
    if (!bifrost_dynamic_emulates_rendering(dev)) return 0;
    if (st->in_dynamic_rendering && st->current_render_pass) return st->current_render_pass;
    if (st->has_inheritance) {
        if (!st->inheritance_render_pass) {
            uint64_t rp = bifrost_dyn_cache_render_pass(
                dev->dynamic_ctx->cache, &st->inheritance_desc);
            if (rp) {
                pin_rp(st, rp);
                st->inheritance_render_pass = rp;
            }
        }
        return st->inheritance_render_pass;
    }
    return 0;
}

/* Caller holds ctx->lock. Returns pipeline to bind. */
static VkPipeline resolve_variant_locked(BifrostDeviceDispatch* dev,
                                         DynCmdState* st,
                                         DynPipeline* tracked) {
    if (!bifrost_dynamic_emulates_eds(dev) || tracked->eds_mask == 0) {
        /* Still may need a variant for a different synthesized render
         * pass than the base was built for (formats must match for
         * compatibility; a different RP handle with same formats is
         * compatible, so the base pipeline is fine). */
        return tracked->app_pipeline;
    }
    BifrostEdsKey key;
    bifrost_eds_make_key(&st->eds, &tracked->baked, tracked->eds_mask, &key);
    uint64_t rp = variant_render_pass(dev, st);
    if (tracked->has_rendering_info && bifrost_dynamic_emulates_rendering(dev) && rp == 0) {
        /* EDS setter / pipeline bind outside dynamic rendering: a
         * variant built now would have neither a render pass nor
         * rendering info (prepare_clone strips it), which drivers
         * reject or crash on (observed segfault on Mali-G57).
         * Defer: state is recorded in st->eds and the variant is
         * resolved when the pipeline is bound inside rendering. */
        return tracked->app_pipeline;
    }
    for (DynVariant* v = tracked->variants; v; v = v->next) {
        if (v->render_pass == rp && bifrost_eds_key_equal(&v->key, &key)) {
            v->last_use = ++tracked->tick;
            return v->pipeline;
        }
    }
    /* Effective state = key state merged over baked. */
    BifrostEdsState effective = tracked->baked;
    BifrostEdsState key_state = key.state;
    if (tracked->eds_mask & BIFROST_EDS_CULL_MODE) effective.cull_mode = key_state.cull_mode;
    if (tracked->eds_mask & BIFROST_EDS_FRONT_FACE) effective.front_face = key_state.front_face;
    if (tracked->eds_mask & BIFROST_EDS_PRIMITIVE_TOPOLOGY)
        effective.primitive_topology = key_state.primitive_topology;
    if (tracked->eds_mask & BIFROST_EDS_VIEWPORT_WITH_COUNT)
        effective.viewport_count = key_state.viewport_count;
    if (tracked->eds_mask & BIFROST_EDS_SCISSOR_WITH_COUNT)
        effective.scissor_count = key_state.scissor_count;
    if (tracked->eds_mask & BIFROST_EDS_VERTEX_BINDING_STRIDE) {
        memcpy(effective.vertex_strides, key_state.vertex_strides,
               sizeof(effective.vertex_strides));
        effective.vertex_stride_mask = key_state.vertex_stride_mask;
    }
    if (tracked->eds_mask & BIFROST_EDS_DEPTH_TEST_ENABLE)
        effective.depth_test_enable = key_state.depth_test_enable;
    if (tracked->eds_mask & BIFROST_EDS_DEPTH_WRITE_ENABLE)
        effective.depth_write_enable = key_state.depth_write_enable;
    if (tracked->eds_mask & BIFROST_EDS_DEPTH_COMPARE_OP)
        effective.depth_compare_op = key_state.depth_compare_op;
    if (tracked->eds_mask & BIFROST_EDS_DEPTH_BOUNDS_TEST)
        effective.depth_bounds_test_enable = key_state.depth_bounds_test_enable;
    if (tracked->eds_mask & BIFROST_EDS_STENCIL_TEST_ENABLE)
        effective.stencil_test_enable = key_state.stencil_test_enable;
    if (tracked->eds_mask & BIFROST_EDS_STENCIL_OP) {
        effective.stencil_front = key_state.stencil_front;
        effective.stencil_back = key_state.stencil_back;
    }

    /* Base pipeline already matches the baked state in its own render
     * pass; reuse it when the key equals baked and RP matches base. */
    BifrostEdsKey baked_key;
    BifrostEdsState empty;
    bifrost_eds_state_reset(&empty);
    bifrost_eds_make_key(&empty, &tracked->baked, tracked->eds_mask, &baked_key);
    if (bifrost_eds_key_equal(&key, &baked_key) &&
        (rp == 0 || !tracked->has_rendering_info ||
         !bifrost_dynamic_emulates_rendering(dev))) {
        return tracked->app_pipeline;
    }

    VkPipeline variant = VK_NULL_HANDLE;
    VkResult res = create_variant_pipeline(dev, tracked, &effective, rp, &variant);
    if (res != VK_SUCCESS || variant == VK_NULL_HANDLE) {
        bifrost_loge("EDS variant pipeline creation failed (%d); binding base pipeline",
                     (int)res);
        return tracked->app_pipeline;
    }
    DynVariant* entry = (DynVariant*)calloc(1, sizeof(*entry));
    if (!entry) {
        dev->DestroyPipeline(dev->device, variant, NULL);
        return tracked->app_pipeline;
    }
    entry->key = key;
    entry->render_pass = rp;
    entry->pipeline = variant;
    entry->last_use = ++tracked->tick;
    entry->next = tracked->variants;
    tracked->variants = entry;
    tracked->variant_count++;
    atomic_fetch_add(&g_bifrost_telemetry.eds_variant_pipelines_created, 1);

    /* Bounded cache: evict LRU variants not currently bound here. */
    while (tracked->variant_count > DYN_VARIANT_CACHE_CAPACITY) {
        DynVariant* victim = NULL;
        DynVariant** victim_pp = NULL;
        for (DynVariant** pp = &tracked->variants; *pp; pp = &(*pp)->next) {
            DynVariant* v = *pp;
            if (v->pipeline == st->bound_variant) continue;
            if (!victim || v->last_use < victim->last_use) {
                victim = v;
                victim_pp = pp;
            }
        }
        if (!victim) break; /* all bound: exceed bound, documented */
        *victim_pp = victim->next;
        dev->DestroyPipeline(dev->device, victim->pipeline, NULL);
        free(victim);
        tracked->variant_count--;
    }
    return variant;
}

VkPipeline bifrost_dynamic_cmd_bind_pipeline(BifrostDeviceDispatch* dev,
                                             VkCommandBuffer cmd,
                                             VkPipeline pipeline) {
    if (!dev->dynamic_ctx) return pipeline;
    DynCmdState* st = cmd_state(dev, cmd, true);
    if (!st) return pipeline;
    pthread_mutex_lock(&dev->dynamic_ctx->lock);
    st->bound_app_pipeline = pipeline;
    DynPipeline* tracked = (DynPipeline*)bifrost_map_get(
        &dev->dynamic_ctx->pipelines, bifrost_ptr_key(pipeline));
    VkPipeline resolved = tracked ? resolve_variant_locked(dev, st, tracked) : pipeline;
    st->bound_variant = resolved;
    pthread_mutex_unlock(&dev->dynamic_ctx->lock);
    return resolved;
}

/* After an EDS state change, rebind the variant if a tracked pipeline
 * is bound and the resolved variant changed. Caller does not hold lock. */
static void rebind_variant_if_needed(BifrostDeviceDispatch* dev, VkCommandBuffer cmd,
                                     DynCmdState* st) {
    if (!st || st->bound_app_pipeline == VK_NULL_HANDLE) return;
    pthread_mutex_lock(&dev->dynamic_ctx->lock);
    DynPipeline* tracked = (DynPipeline*)bifrost_map_get(
        &dev->dynamic_ctx->pipelines, bifrost_ptr_key(st->bound_app_pipeline));
    VkPipeline resolved = tracked ? resolve_variant_locked(dev, st, tracked)
                                  : st->bound_app_pipeline;
    bool changed = resolved != st->bound_variant;
    st->bound_variant = resolved;
    pthread_mutex_unlock(&dev->dynamic_ctx->lock);
    if (changed) {
        dev->CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, resolved);
    }
}

/* ---- EDS vkCmdSet* hooks ---- */

#define EDS_SETTER_PREAMBLE() \
    if (!dev->dynamic_ctx) return; \
    DynCmdState* st = cmd_state(dev, cmd, true); \
    if (!st) return

void bifrost_dynamic_cmd_set_cull_mode(BifrostDeviceDispatch* dev, VkCommandBuffer cmd,
                                       VkFlags cull_mode) {
    if (!bifrost_dynamic_emulates_eds(dev)) {
        if (dev->CmdSetCullMode) dev->CmdSetCullMode(cmd, cull_mode);
        return;
    }
    EDS_SETTER_PREAMBLE();
    st->eds.cull_mode = cull_mode;
    st->eds.set_mask |= BIFROST_EDS_CULL_MODE;
    rebind_variant_if_needed(dev, cmd, st);
}

void bifrost_dynamic_cmd_set_front_face(BifrostDeviceDispatch* dev, VkCommandBuffer cmd,
                                        uint32_t front_face) {
    if (!bifrost_dynamic_emulates_eds(dev)) {
        if (dev->CmdSetFrontFace) dev->CmdSetFrontFace(cmd, front_face);
        return;
    }
    EDS_SETTER_PREAMBLE();
    st->eds.front_face = front_face;
    st->eds.set_mask |= BIFROST_EDS_FRONT_FACE;
    rebind_variant_if_needed(dev, cmd, st);
}

void bifrost_dynamic_cmd_set_primitive_topology(BifrostDeviceDispatch* dev,
                                                VkCommandBuffer cmd, uint32_t topology) {
    if (!bifrost_dynamic_emulates_eds(dev)) {
        if (dev->CmdSetPrimitiveTopology) dev->CmdSetPrimitiveTopology(cmd, topology);
        return;
    }
    EDS_SETTER_PREAMBLE();
    st->eds.primitive_topology = topology;
    st->eds.set_mask |= BIFROST_EDS_PRIMITIVE_TOPOLOGY;
    rebind_variant_if_needed(dev, cmd, st);
}

void bifrost_dynamic_cmd_set_viewport_with_count(BifrostDeviceDispatch* dev,
                                                 VkCommandBuffer cmd, uint32_t count,
                                                 const VkViewport* viewports) {
    if (!bifrost_dynamic_emulates_eds(dev)) {
        if (dev->CmdSetViewportWithCount) dev->CmdSetViewportWithCount(cmd, count, viewports);
        return;
    }
    EDS_SETTER_PREAMBLE();
    st->eds.viewport_count = count;
    st->eds.set_mask |= BIFROST_EDS_VIEWPORT_WITH_COUNT;
    rebind_variant_if_needed(dev, cmd, st);
    if (dev->CmdSetViewport && count > 0 && viewports)
        dev->CmdSetViewport(cmd, 0, count, viewports);
}

void bifrost_dynamic_cmd_set_scissor_with_count(BifrostDeviceDispatch* dev,
                                                VkCommandBuffer cmd, uint32_t count,
                                                const VkRect2D* scissors) {
    if (!bifrost_dynamic_emulates_eds(dev)) {
        if (dev->CmdSetScissorWithCount) dev->CmdSetScissorWithCount(cmd, count, scissors);
        return;
    }
    EDS_SETTER_PREAMBLE();
    st->eds.scissor_count = count;
    st->eds.set_mask |= BIFROST_EDS_SCISSOR_WITH_COUNT;
    rebind_variant_if_needed(dev, cmd, st);
    if (dev->CmdSetScissor && count > 0 && scissors)
        dev->CmdSetScissor(cmd, 0, count, scissors);
}

void bifrost_dynamic_cmd_bind_vertex_buffers2(BifrostDeviceDispatch* dev,
                                              VkCommandBuffer cmd,
                                              uint32_t first_binding,
                                              uint32_t binding_count,
                                              const VkBuffer* buffers,
                                              const VkDeviceSize* offsets,
                                              const VkDeviceSize* sizes,
                                              const VkDeviceSize* strides) {
    (void)sizes; /* sizes only bound the binding; classic bind has no size */
    if (!bifrost_dynamic_emulates_eds(dev)) {
        if (dev->CmdBindVertexBuffers2) {
            dev->CmdBindVertexBuffers2(cmd, first_binding, binding_count, buffers,
                                       offsets, sizes, strides);
        }
        return;
    }
    EDS_SETTER_PREAMBLE();
    if (strides) {
        for (uint32_t i = 0; i < binding_count; i++) {
            uint32_t binding = first_binding + i;
            if (binding < BIFROST_DYN_MAX_VERTEX_BINDINGS) {
                st->eds.vertex_strides[binding] = (uint32_t)strides[i];
                st->eds.vertex_stride_mask |= (1u << binding);
            }
        }
        st->eds.set_mask |= BIFROST_EDS_VERTEX_BINDING_STRIDE;
    }
    rebind_variant_if_needed(dev, cmd, st);
    if (dev->CmdBindVertexBuffers)
        dev->CmdBindVertexBuffers(cmd, first_binding, binding_count, buffers, offsets);
}

void bifrost_dynamic_cmd_set_depth_test_enable(BifrostDeviceDispatch* dev,
                                               VkCommandBuffer cmd, VkBool32 enable) {
    if (!bifrost_dynamic_emulates_eds(dev)) {
        if (dev->CmdSetDepthTestEnable) dev->CmdSetDepthTestEnable(cmd, enable);
        return;
    }
    EDS_SETTER_PREAMBLE();
    st->eds.depth_test_enable = enable ? 1 : 0;
    st->eds.set_mask |= BIFROST_EDS_DEPTH_TEST_ENABLE;
    rebind_variant_if_needed(dev, cmd, st);
}

void bifrost_dynamic_cmd_set_depth_write_enable(BifrostDeviceDispatch* dev,
                                                VkCommandBuffer cmd, VkBool32 enable) {
    if (!bifrost_dynamic_emulates_eds(dev)) {
        if (dev->CmdSetDepthWriteEnable) dev->CmdSetDepthWriteEnable(cmd, enable);
        return;
    }
    EDS_SETTER_PREAMBLE();
    st->eds.depth_write_enable = enable ? 1 : 0;
    st->eds.set_mask |= BIFROST_EDS_DEPTH_WRITE_ENABLE;
    rebind_variant_if_needed(dev, cmd, st);
}

void bifrost_dynamic_cmd_set_depth_compare_op(BifrostDeviceDispatch* dev,
                                              VkCommandBuffer cmd, uint32_t compare_op) {
    if (!bifrost_dynamic_emulates_eds(dev)) {
        if (dev->CmdSetDepthCompareOp) dev->CmdSetDepthCompareOp(cmd, compare_op);
        return;
    }
    EDS_SETTER_PREAMBLE();
    st->eds.depth_compare_op = compare_op;
    st->eds.set_mask |= BIFROST_EDS_DEPTH_COMPARE_OP;
    rebind_variant_if_needed(dev, cmd, st);
}

void bifrost_dynamic_cmd_set_depth_bounds_test_enable(BifrostDeviceDispatch* dev,
                                                      VkCommandBuffer cmd, VkBool32 enable) {
    if (!bifrost_dynamic_emulates_eds(dev)) {
        if (dev->CmdSetDepthBoundsTestEnable) dev->CmdSetDepthBoundsTestEnable(cmd, enable);
        return;
    }
    EDS_SETTER_PREAMBLE();
    st->eds.depth_bounds_test_enable = enable ? 1 : 0;
    st->eds.set_mask |= BIFROST_EDS_DEPTH_BOUNDS_TEST;
    rebind_variant_if_needed(dev, cmd, st);
}

void bifrost_dynamic_cmd_set_stencil_test_enable(BifrostDeviceDispatch* dev,
                                                 VkCommandBuffer cmd, VkBool32 enable) {
    if (!bifrost_dynamic_emulates_eds(dev)) {
        if (dev->CmdSetStencilTestEnable) dev->CmdSetStencilTestEnable(cmd, enable);
        return;
    }
    EDS_SETTER_PREAMBLE();
    st->eds.stencil_test_enable = enable ? 1 : 0;
    st->eds.set_mask |= BIFROST_EDS_STENCIL_TEST_ENABLE;
    rebind_variant_if_needed(dev, cmd, st);
}

static void apply_stencil_op(BifrostEdsState* eds, VkFlags face_mask,
                             uint32_t fail_op, uint32_t pass_op,
                             uint32_t depth_fail_op, uint32_t compare_op) {
    if (face_mask & VK_STENCIL_FACE_FRONT_BIT) {
        eds->stencil_front.fail_op = fail_op;
        eds->stencil_front.pass_op = pass_op;
        eds->stencil_front.depth_fail_op = depth_fail_op;
        eds->stencil_front.compare_op = compare_op;
    }
    if (face_mask & VK_STENCIL_FACE_BACK_BIT) {
        eds->stencil_back.fail_op = fail_op;
        eds->stencil_back.pass_op = pass_op;
        eds->stencil_back.depth_fail_op = depth_fail_op;
        eds->stencil_back.compare_op = compare_op;
    }
    eds->set_mask |= BIFROST_EDS_STENCIL_OP;
}

void bifrost_dynamic_cmd_set_stencil_op(BifrostDeviceDispatch* dev, VkCommandBuffer cmd,
                                        VkFlags face_mask, uint32_t fail_op,
                                        uint32_t pass_op, uint32_t depth_fail_op,
                                        uint32_t compare_op) {
    if (!bifrost_dynamic_emulates_eds(dev)) {
        if (dev->CmdSetStencilOp)
            dev->CmdSetStencilOp(cmd, face_mask, fail_op, pass_op, depth_fail_op, compare_op);
        return;
    }
    EDS_SETTER_PREAMBLE();
    apply_stencil_op(&st->eds, face_mask, fail_op, pass_op, depth_fail_op, compare_op);
    rebind_variant_if_needed(dev, cmd, st);
}

void bifrost_dynamic_cmd_set_stencil_compare_mask(BifrostDeviceDispatch* dev,
                                                  VkCommandBuffer cmd, VkFlags face_mask,
                                                  uint32_t compare_mask) {
    EDS_SETTER_PREAMBLE();
    if (face_mask & VK_STENCIL_FACE_FRONT_BIT) st->eds.stencil_front.compare_mask = compare_mask;
    if (face_mask & VK_STENCIL_FACE_BACK_BIT) st->eds.stencil_back.compare_mask = compare_mask;
    st->eds.set_mask |= BIFROST_EDS_STENCIL_OP;
    rebind_variant_if_needed(dev, cmd, st);
    /* Core dynamic state when declared: forward when driver has it. */
    if (dev->CmdSetStencilCompareMask) dev->CmdSetStencilCompareMask(cmd, face_mask, compare_mask);
}

void bifrost_dynamic_cmd_set_stencil_write_mask(BifrostDeviceDispatch* dev,
                                                VkCommandBuffer cmd, VkFlags face_mask,
                                                uint32_t write_mask) {
    EDS_SETTER_PREAMBLE();
    if (face_mask & VK_STENCIL_FACE_FRONT_BIT) st->eds.stencil_front.write_mask = write_mask;
    if (face_mask & VK_STENCIL_FACE_BACK_BIT) st->eds.stencil_back.write_mask = write_mask;
    st->eds.set_mask |= BIFROST_EDS_STENCIL_OP;
    rebind_variant_if_needed(dev, cmd, st);
    if (dev->CmdSetStencilWriteMask) dev->CmdSetStencilWriteMask(cmd, face_mask, write_mask);
}

void bifrost_dynamic_cmd_set_stencil_reference(BifrostDeviceDispatch* dev,
                                               VkCommandBuffer cmd, VkFlags face_mask,
                                               uint32_t reference) {
    EDS_SETTER_PREAMBLE();
    if (face_mask & VK_STENCIL_FACE_FRONT_BIT) st->eds.stencil_front.reference = reference;
    if (face_mask & VK_STENCIL_FACE_BACK_BIT) st->eds.stencil_back.reference = reference;
    st->eds.set_mask |= BIFROST_EDS_STENCIL_OP;
    rebind_variant_if_needed(dev, cmd, st);
    if (dev->CmdSetStencilReference) dev->CmdSetStencilReference(cmd, face_mask, reference);
}
