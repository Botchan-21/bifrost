/* Dynamic rendering + EDS core: see include/bifrost/dynamic.h. */
#include "../include/bifrost/dynamic.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

static uint64_t fnv1a(const void* data, size_t len, uint64_t h) {
    const uint8_t* p = (const uint8_t*)data;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t hash_u32(uint32_t v, uint64_t h) { return fnv1a(&v, sizeof(v), h); }
static uint64_t hash_u64(uint64_t v, uint64_t h) { return fnv1a(&v, sizeof(v), h); }
#define FNV_SEED 1469598103934665603ULL

/* ---- Descriptor normalization / equality ---- */

static void normalize_attachment(BifrostDynAttachment* a, bool resuming, bool suspending) {
    if (a->format == 0) {
        memset(a, 0, sizeof(*a));
        return;
    }
    if (resuming && a->load_op != BIFROST_LOAD_OP_CLEAR) a->load_op = BIFROST_LOAD_OP_LOAD;
    if (suspending) a->store_op = BIFROST_STORE_OP_STORE;
    if (a->load_op == BIFROST_LOAD_OP_NONE) a->load_op = BIFROST_LOAD_OP_DONT_CARE;
    if (a->store_op == BIFROST_STORE_OP_NONE) a->store_op = BIFROST_STORE_OP_DONT_CARE;
    if (a->stencil_load_op == BIFROST_LOAD_OP_NONE) a->stencil_load_op = BIFROST_LOAD_OP_DONT_CARE;
    if (a->stencil_store_op == BIFROST_STORE_OP_NONE) a->stencil_store_op = BIFROST_STORE_OP_DONT_CARE;
    if (resuming && a->stencil_load_op != BIFROST_LOAD_OP_CLEAR)
        a->stencil_load_op = BIFROST_LOAD_OP_LOAD;
    if (suspending) a->stencil_store_op = BIFROST_STORE_OP_STORE;
    if (a->resolve_mode == 0) {
        a->resolve_format = 0;
        a->resolve_layout = 0;
    }
    if (a->samples == 0) a->samples = 1;
}

bool bifrost_dyn_normalize_desc(BifrostDynRenderingDesc* desc) {
    if (!desc) return false;
    if (desc->color_count > BIFROST_DYN_MAX_COLOR_ATTACHMENTS) return false;
    bool resuming = (desc->flags & BIFROST_RENDERING_RESUMING) != 0;
    bool suspending = (desc->flags & BIFROST_RENDERING_SUSPENDING) != 0;
    for (uint32_t i = 0; i < BIFROST_DYN_MAX_COLOR_ATTACHMENTS; i++) {
        if (i < desc->color_count) {
            normalize_attachment(&desc->colors[i], resuming, suspending);
        } else {
            memset(&desc->colors[i], 0, sizeof(desc->colors[i]));
        }
    }
    /* Fold a separate stencil attachment into depth when formats match;
     * a mismatched separate stencil cannot be represented. */
    if (desc->stencil.format != 0) {
        if (desc->depth.format == 0) {
            desc->depth = desc->stencil;
        } else if (desc->depth.format == desc->stencil.format) {
            desc->depth.stencil_load_op = desc->stencil.stencil_load_op;
            desc->depth.stencil_store_op = desc->stencil.stencil_store_op;
            if (desc->depth.resolve_mode == 0 && desc->stencil.resolve_mode != 0) {
                desc->depth.resolve_mode = desc->stencil.resolve_mode;
                desc->depth.resolve_format = desc->stencil.resolve_format;
                desc->depth.resolve_layout = desc->stencil.resolve_layout;
            }
        } else {
            return false;
        }
        memset(&desc->stencil, 0, sizeof(desc->stencil));
    }
    normalize_attachment(&desc->depth, resuming, suspending);
    memset(&desc->stencil, 0, sizeof(desc->stencil));
    if (desc->layer_count == 0) desc->layer_count = 1;
    /* Suspend/resume/secondary flags are consumed by normalization and
     * by the begin call respectively; they are not part of the
     * render-pass identity beyond the load/store ops they forced. */
    desc->flags = 0;
    return true;
}

static bool attachment_equal(const BifrostDynAttachment* a, const BifrostDynAttachment* b) {
    return memcmp(a, b, sizeof(*a)) == 0;
}

bool bifrost_dyn_desc_equal(const BifrostDynRenderingDesc* a,
                            const BifrostDynRenderingDesc* b) {
    if (!a || !b) return false;
    if (a->layer_count != b->layer_count || a->view_mask != b->view_mask ||
        a->color_count != b->color_count) return false;
    for (uint32_t i = 0; i < a->color_count; i++) {
        if (!attachment_equal(&a->colors[i], &b->colors[i])) return false;
    }
    return attachment_equal(&a->depth, &b->depth) &&
           attachment_equal(&a->stencil, &b->stencil);
}

static uint64_t hash_attachment(const BifrostDynAttachment* a, uint64_t h) {
    return fnv1a(a, sizeof(*a), h);
}

uint64_t bifrost_dyn_desc_hash(const BifrostDynRenderingDesc* desc) {
    uint64_t h = FNV_SEED;
    h = hash_u32(desc->layer_count, h);
    h = hash_u32(desc->view_mask, h);
    h = hash_u32(desc->color_count, h);
    for (uint32_t i = 0; i < desc->color_count && i < BIFROST_DYN_MAX_COLOR_ATTACHMENTS; i++)
        h = hash_attachment(&desc->colors[i], h);
    h = hash_attachment(&desc->depth, h);
    h = hash_attachment(&desc->stencil, h);
    return h;
}

/* ---- Cache ---- */

#define DYN_MAX_FB_VIEWS (BIFROST_DYN_MAX_COLOR_ATTACHMENTS * 2u + 2u)

typedef struct RpEntry {
    BifrostDynRenderingDesc desc;
    uint64_t handle;
    uint32_t pins;
    uint64_t last_use;
    struct RpEntry* next;
} RpEntry;

typedef struct FbEntry {
    uint64_t render_pass;
    uint64_t views[DYN_MAX_FB_VIEWS];
    uint32_t view_count;
    uint32_t width, height, layers;
    uint64_t handle;
    uint32_t pins;
    uint64_t last_use;
    struct FbEntry* next;
} FbEntry;

struct BifrostDynCache {
    BifrostDynBackend backend;
    uint32_t rp_capacity, fb_capacity;
    pthread_mutex_t lock;
    RpEntry* rps;
    FbEntry* fbs;
    uint64_t tick;
    BifrostDynCacheStats stats;
};

/* Evict least-recently-used unpinned entries until within capacity.
 * Caller holds the lock. Framebuffers referencing an evicted render
 * pass are evicted first (they name it). */
static void evict_locked(BifrostDynCache* c) {
    for (;;) {
        uint64_t count = 0;
        FbEntry* victim = NULL;
        for (FbEntry* e = c->fbs; e; e = e->next) {
            count++;
            if (e->pins == 0 && (!victim || e->last_use < victim->last_use)) victim = e;
        }
        if (count <= c->fb_capacity || !victim) break;
        FbEntry** pp = &c->fbs;
        while (*pp && *pp != victim) pp = &(*pp)->next;
        if (*pp) *pp = victim->next;
        c->backend.destroy_framebuffer(c->backend.ctx, victim->handle);
        c->stats.fb_evictions++;
        free(victim);
    }
    for (;;) {
        uint64_t count = 0;
        RpEntry* victim = NULL;
        for (RpEntry* e = c->rps; e; e = e->next) {
            count++;
            if (e->pins == 0 && (!victim || e->last_use < victim->last_use)) victim = e;
        }
        if (count <= c->rp_capacity || !victim) break;
        /* Drop framebuffers built on the victim render pass. */
        FbEntry** fpp = &c->fbs;
        while (*fpp) {
            FbEntry* e = *fpp;
            if (e->render_pass == victim->handle && e->pins == 0) {
                *fpp = e->next;
                c->backend.destroy_framebuffer(c->backend.ctx, e->handle);
                c->stats.fb_evictions++;
                free(e);
            } else {
                fpp = &e->next;
            }
        }
        /* A pinned framebuffer still names the render pass: keep it. */
        bool still_named = false;
        for (FbEntry* e = c->fbs; e; e = e->next) {
            if (e->render_pass == victim->handle) still_named = true;
        }
        if (still_named) break;
        RpEntry** pp = &c->rps;
        while (*pp && *pp != victim) pp = &(*pp)->next;
        if (*pp) *pp = victim->next;
        c->backend.destroy_render_pass(c->backend.ctx, victim->handle);
        c->stats.rp_evictions++;
        free(victim);
    }
}

BifrostDynCache* bifrost_dyn_cache_create(BifrostDynBackend backend,
                                          uint32_t rp_capacity,
                                          uint32_t fb_capacity) {
    BifrostDynCache* c = (BifrostDynCache*)calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->backend = backend;
    c->rp_capacity = rp_capacity ? rp_capacity : 64;
    c->fb_capacity = fb_capacity ? fb_capacity : 128;
    pthread_mutex_init(&c->lock, NULL);
    return c;
}

void bifrost_dyn_cache_destroy(BifrostDynCache* c) {
    if (!c) return;
    FbEntry* fb = c->fbs;
    while (fb) {
        FbEntry* next = fb->next;
        c->backend.destroy_framebuffer(c->backend.ctx, fb->handle);
        free(fb);
        fb = next;
    }
    RpEntry* rp = c->rps;
    while (rp) {
        RpEntry* next = rp->next;
        c->backend.destroy_render_pass(c->backend.ctx, rp->handle);
        free(rp);
        rp = next;
    }
    pthread_mutex_destroy(&c->lock);
    free(c);
}

uint64_t bifrost_dyn_cache_render_pass(BifrostDynCache* c,
                                       const BifrostDynRenderingDesc* desc_in) {
    if (!c || !desc_in) return 0;
    BifrostDynRenderingDesc desc = *desc_in;
    if (!bifrost_dyn_normalize_desc(&desc)) return 0;
    pthread_mutex_lock(&c->lock);
    for (RpEntry* e = c->rps; e; e = e->next) {
        if (bifrost_dyn_desc_equal(&e->desc, &desc)) {
            e->pins++;
            e->last_use = ++c->tick;
            c->stats.rp_hits++;
            uint64_t handle = e->handle;
            pthread_mutex_unlock(&c->lock);
            return handle;
        }
    }
    c->stats.rp_misses++;
    uint64_t handle = 0;
    if (c->backend.create_render_pass(c->backend.ctx, &desc, &handle) != 0 || handle == 0) {
        pthread_mutex_unlock(&c->lock);
        return 0;
    }
    RpEntry* e = (RpEntry*)calloc(1, sizeof(*e));
    if (!e) {
        c->backend.destroy_render_pass(c->backend.ctx, handle);
        pthread_mutex_unlock(&c->lock);
        return 0;
    }
    e->desc = desc;
    e->handle = handle;
    e->pins = 1;
    e->last_use = ++c->tick;
    e->next = c->rps;
    c->rps = e;
    c->stats.rp_created++;
    evict_locked(c);
    pthread_mutex_unlock(&c->lock);
    return handle;
}

void bifrost_dyn_cache_unpin_rp(BifrostDynCache* c, uint64_t handle) {
    if (!c || handle == 0) return;
    pthread_mutex_lock(&c->lock);
    for (RpEntry* e = c->rps; e; e = e->next) {
        if (e->handle == handle) {
            if (e->pins > 0) e->pins--;
            break;
        }
    }
    evict_locked(c);
    pthread_mutex_unlock(&c->lock);
}

uint64_t bifrost_dyn_cache_framebuffer(BifrostDynCache* c,
                                       uint64_t render_pass,
                                       const uint64_t* views, uint32_t view_count,
                                       uint32_t width, uint32_t height,
                                       uint32_t layers) {
    if (!c || render_pass == 0 || view_count > DYN_MAX_FB_VIEWS) return 0;
    if (view_count > 0 && !views) return 0;
    pthread_mutex_lock(&c->lock);
    for (FbEntry* e = c->fbs; e; e = e->next) {
        if (e->render_pass == render_pass && e->view_count == view_count &&
            e->width == width && e->height == height && e->layers == layers &&
            (view_count == 0 || memcmp(e->views, views, view_count * sizeof(uint64_t)) == 0)) {
            e->pins++;
            e->last_use = ++c->tick;
            c->stats.fb_hits++;
            uint64_t handle = e->handle;
            pthread_mutex_unlock(&c->lock);
            return handle;
        }
    }
    c->stats.fb_misses++;
    uint64_t handle = 0;
    if (c->backend.create_framebuffer(c->backend.ctx, render_pass, views, view_count,
                                      width, height, layers, &handle) != 0 || handle == 0) {
        pthread_mutex_unlock(&c->lock);
        return 0;
    }
    FbEntry* e = (FbEntry*)calloc(1, sizeof(*e));
    if (!e) {
        c->backend.destroy_framebuffer(c->backend.ctx, handle);
        pthread_mutex_unlock(&c->lock);
        return 0;
    }
    e->render_pass = render_pass;
    if (view_count) memcpy(e->views, views, view_count * sizeof(uint64_t));
    e->view_count = view_count;
    e->width = width;
    e->height = height;
    e->layers = layers;
    e->handle = handle;
    e->pins = 1;
    e->last_use = ++c->tick;
    e->next = c->fbs;
    c->fbs = e;
    c->stats.fb_created++;
    evict_locked(c);
    pthread_mutex_unlock(&c->lock);
    return handle;
}

void bifrost_dyn_cache_unpin_fb(BifrostDynCache* c, uint64_t handle) {
    if (!c || handle == 0) return;
    pthread_mutex_lock(&c->lock);
    for (FbEntry* e = c->fbs; e; e = e->next) {
        if (e->handle == handle) {
            if (e->pins > 0) e->pins--;
            break;
        }
    }
    evict_locked(c);
    pthread_mutex_unlock(&c->lock);
}

void bifrost_dyn_cache_stats(BifrostDynCache* c, BifrostDynCacheStats* out) {
    if (!c || !out) return;
    pthread_mutex_lock(&c->lock);
    *out = c->stats;
    out->rp_entries = 0;
    out->fb_entries = 0;
    for (RpEntry* e = c->rps; e; e = e->next) out->rp_entries++;
    for (FbEntry* e = c->fbs; e; e = e->next) out->fb_entries++;
    pthread_mutex_unlock(&c->lock);
}

/* ---- EDS state / key ---- */

void bifrost_eds_state_reset(BifrostEdsState* state) {
    if (state) memset(state, 0, sizeof(*state));
}

void bifrost_eds_make_key(const BifrostEdsState* state,
                          const BifrostEdsState* baked,
                          uint32_t dynamic_mask, BifrostEdsKey* out) {
    memset(out, 0, sizeof(*out));
    out->dynamic_mask = dynamic_mask & BIFROST_EDS_ALL;
    BifrostEdsState* k = &out->state;
    /* Effective value per field: cmd-set value when set, else baked. */
#define PICK(field, bit) \
    k->field = ((dynamic_mask & (bit)) && state && (state->set_mask & (bit))) \
                   ? state->field \
                   : (baked ? baked->field : 0)
    PICK(cull_mode, BIFROST_EDS_CULL_MODE);
    PICK(front_face, BIFROST_EDS_FRONT_FACE);
    PICK(primitive_topology, BIFROST_EDS_PRIMITIVE_TOPOLOGY);
    PICK(viewport_count, BIFROST_EDS_VIEWPORT_WITH_COUNT);
    PICK(scissor_count, BIFROST_EDS_SCISSOR_WITH_COUNT);
    PICK(depth_test_enable, BIFROST_EDS_DEPTH_TEST_ENABLE);
    PICK(depth_write_enable, BIFROST_EDS_DEPTH_WRITE_ENABLE);
    PICK(depth_compare_op, BIFROST_EDS_DEPTH_COMPARE_OP);
    PICK(depth_bounds_test_enable, BIFROST_EDS_DEPTH_BOUNDS_TEST);
    PICK(stencil_test_enable, BIFROST_EDS_STENCIL_TEST_ENABLE);
#undef PICK
    if (dynamic_mask & BIFROST_EDS_VERTEX_BINDING_STRIDE) {
        for (uint32_t i = 0; i < BIFROST_DYN_MAX_VERTEX_BINDINGS; i++) {
            bool set = state && (state->vertex_stride_mask & (1u << i));
            k->vertex_strides[i] = set ? state->vertex_strides[i]
                                       : (baked ? baked->vertex_strides[i] : 0);
        }
        k->vertex_stride_mask = (1u << BIFROST_DYN_MAX_VERTEX_BINDINGS) - 1u;
    }
    if (dynamic_mask & BIFROST_EDS_STENCIL_OP) {
        bool set = state && (state->set_mask & BIFROST_EDS_STENCIL_OP);
        k->stencil_front = set ? state->stencil_front
                               : (baked ? baked->stencil_front : (BifrostEdsStencilOp){0});
        k->stencil_back = set ? state->stencil_back
                              : (baked ? baked->stencil_back : (BifrostEdsStencilOp){0});
    }
    k->set_mask = out->dynamic_mask;
}

bool bifrost_eds_key_equal(const BifrostEdsKey* a, const BifrostEdsKey* b) {
    if (!a || !b) return false;
    if (a->dynamic_mask != b->dynamic_mask) return false;
    const BifrostEdsState* x = &a->state;
    const BifrostEdsState* y = &b->state;
    uint32_t m = a->dynamic_mask;
    if ((m & BIFROST_EDS_CULL_MODE) && x->cull_mode != y->cull_mode) return false;
    if ((m & BIFROST_EDS_FRONT_FACE) && x->front_face != y->front_face) return false;
    if ((m & BIFROST_EDS_PRIMITIVE_TOPOLOGY) &&
        x->primitive_topology != y->primitive_topology) return false;
    if ((m & BIFROST_EDS_VIEWPORT_WITH_COUNT) &&
        x->viewport_count != y->viewport_count) return false;
    if ((m & BIFROST_EDS_SCISSOR_WITH_COUNT) &&
        x->scissor_count != y->scissor_count) return false;
    if ((m & BIFROST_EDS_VERTEX_BINDING_STRIDE) &&
        memcmp(x->vertex_strides, y->vertex_strides, sizeof(x->vertex_strides)) != 0)
        return false;
    if ((m & BIFROST_EDS_DEPTH_TEST_ENABLE) &&
        x->depth_test_enable != y->depth_test_enable) return false;
    if ((m & BIFROST_EDS_DEPTH_WRITE_ENABLE) &&
        x->depth_write_enable != y->depth_write_enable) return false;
    if ((m & BIFROST_EDS_DEPTH_COMPARE_OP) &&
        x->depth_compare_op != y->depth_compare_op) return false;
    if ((m & BIFROST_EDS_DEPTH_BOUNDS_TEST) &&
        x->depth_bounds_test_enable != y->depth_bounds_test_enable) return false;
    if ((m & BIFROST_EDS_STENCIL_TEST_ENABLE) &&
        x->stencil_test_enable != y->stencil_test_enable) return false;
    if ((m & BIFROST_EDS_STENCIL_OP) &&
        (memcmp(&x->stencil_front, &y->stencil_front, sizeof(x->stencil_front)) != 0 ||
         memcmp(&x->stencil_back, &y->stencil_back, sizeof(x->stencil_back)) != 0))
        return false;
    return true;
}

uint64_t bifrost_eds_key_hash(const BifrostEdsKey* key) {
    uint64_t h = FNV_SEED;
    h = hash_u32(key->dynamic_mask, h);
    const BifrostEdsState* s = &key->state;
    uint32_t m = key->dynamic_mask;
    if (m & BIFROST_EDS_CULL_MODE) h = hash_u32(s->cull_mode, h);
    if (m & BIFROST_EDS_FRONT_FACE) h = hash_u32(s->front_face, h);
    if (m & BIFROST_EDS_PRIMITIVE_TOPOLOGY) h = hash_u32(s->primitive_topology, h);
    if (m & BIFROST_EDS_VIEWPORT_WITH_COUNT) h = hash_u32(s->viewport_count, h);
    if (m & BIFROST_EDS_SCISSOR_WITH_COUNT) h = hash_u32(s->scissor_count, h);
    if (m & BIFROST_EDS_VERTEX_BINDING_STRIDE)
        h = fnv1a(s->vertex_strides, sizeof(s->vertex_strides), h);
    if (m & BIFROST_EDS_DEPTH_TEST_ENABLE) h = hash_u32(s->depth_test_enable, h);
    if (m & BIFROST_EDS_DEPTH_WRITE_ENABLE) h = hash_u32(s->depth_write_enable, h);
    if (m & BIFROST_EDS_DEPTH_COMPARE_OP) h = hash_u32(s->depth_compare_op, h);
    if (m & BIFROST_EDS_DEPTH_BOUNDS_TEST) h = hash_u32(s->depth_bounds_test_enable, h);
    if (m & BIFROST_EDS_STENCIL_TEST_ENABLE) h = hash_u32(s->stencil_test_enable, h);
    if (m & BIFROST_EDS_STENCIL_OP) {
        h = fnv1a(&s->stencil_front, sizeof(s->stencil_front), h);
        h = fnv1a(&s->stencil_back, sizeof(s->stencil_back), h);
    }
    return h;
}

uint64_t bifrost_eds_variant_bound(uint32_t dynamic_mask) {
    /* Application-valued fields (strides, stencil masks/references)
     * make the key space effectively unbounded; the layer cache bound
     * is the operative limit. */
    if (dynamic_mask & (BIFROST_EDS_VERTEX_BINDING_STRIDE | BIFROST_EDS_STENCIL_OP))
        return UINT64_MAX;
    uint64_t bound = 1;
    if (dynamic_mask & BIFROST_EDS_CULL_MODE) bound *= 4;            /* none/front/back/both */
    if (dynamic_mask & BIFROST_EDS_FRONT_FACE) bound *= 2;
    if (dynamic_mask & BIFROST_EDS_PRIMITIVE_TOPOLOGY) bound *= 11;  /* core topologies */
    if (dynamic_mask & BIFROST_EDS_VIEWPORT_WITH_COUNT) bound *= 16;
    if (dynamic_mask & BIFROST_EDS_SCISSOR_WITH_COUNT) bound *= 16;
    if (dynamic_mask & BIFROST_EDS_DEPTH_TEST_ENABLE) bound *= 2;
    if (dynamic_mask & BIFROST_EDS_DEPTH_WRITE_ENABLE) bound *= 2;
    if (dynamic_mask & BIFROST_EDS_DEPTH_COMPARE_OP) bound *= 8;
    if (dynamic_mask & BIFROST_EDS_DEPTH_BOUNDS_TEST) bound *= 2;
    if (dynamic_mask & BIFROST_EDS_STENCIL_TEST_ENABLE) bound *= 2;
    (void)hash_u64;
    return bound;
}
