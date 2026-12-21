/* VK_KHR_timeline_semaphore emulation for drivers without native support
 * (stock Vulkan 1.1 Mali). Registry class: VARIANT — the counter, wait,
 * and signal contract is exact, the mechanism differs:
 *
 *  - A timeline VkSemaphore handle is a BifrostTimeline core object
 *    (src/timeline.c); binary semaphores remain real driver objects.
 *  - Host wait/signal/counter run on the core state machine.
 *  - Queue-submit timeline waits become binary shadow-semaphore waits.
 *    A per-device waiter thread blocks on the core counter and then
 *    submits an empty batch signaling the shadow. Waits whose value is
 *    already reached are dropped (the ordering they express is already
 *    satisfied). Shadow waits are pooled and reused only after the
 *    consuming submit's internal fence retires, when the binary is
 *    known unsignaled again.
 *  - Queue-submit timeline signals are applied by the waiter thread
 *    after an internal fence for the batch retires. No binary shadow is
 *    needed on the signal side: the fence is the completion proof, and
 *    a signaled binary that nobody waits on could never be pooled
 *    safely anyway.
 *  - The application fence, when present, is signaled by the waiter
 *    thread with an empty submit after the internal fence retires, so
 *    the application cannot reset it before the waiter observes it.
 *
 * Known limits (documented in docs/porter): the waiter thread submits
 * to application queues under the layer submit mutex, which serializes
 * every submit that passes through Bifröst; externally synchronized
 * queue operations that bypass the layer (vkQueuePresentKHR,
 * vkQueueWaitIdle) racing a pending timeline wait are not serialized.
 * Timeline semaphore import/export (VK_KHR_external_semaphore) is not
 * emulated. Device gate passed on Mali-G57 MC2 (native driver) in
 * 1.5.1; emulation on a non-native driver remains device-unproven.
 *
 * When the driver provides native timeline semaphores calls pass
 * through, with one exception: finite-timeout host waits are polled
 * (see bifrost_timeline_wait_semaphores) because the Mali-G57 MC2
 * stock driver (Vulkan 1.1.177, verified 2026-12-21 bypassing
 * Bifröst entirely) returns VK_ERROR_DEVICE_LOST instead of
 * VK_TIMEOUT when a native timeline wait with timeout > 0 expires
 * unmet. Timeout 0 and already-satisfied waits behave correctly.
 */
#define _POSIX_C_SOURCE 200809L
#include "../include/bifrost/bifrost.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct TimelineSignalOp {
    BifrostTimeline* tl;
    uint64_t value;
} TimelineSignalOp;

typedef enum TimelineJobKind {
    JOB_FENCE_RETIRE,   /* wait internal fence, then apply signals/app fence */
    JOB_WAIT_SIGNAL,    /* wait core counter, then signal binary shadow */
    JOB_STOP
} TimelineJobKind;

typedef struct TimelineJob {
    TimelineJobKind kind;
    struct TimelineJob* next;
    /* JOB_FENCE_RETIRE */
    VkFence internal_fence;
    VkQueue queue;
    VkFence app_fence;
    TimelineSignalOp* signals;
    uint32_t signal_count;
    VkSemaphore* shadows_to_pool; /* wait shadows consumed by the batch */
    uint32_t shadow_count;
    /* JOB_WAIT_SIGNAL */
    BifrostTimeline* wait_tl;
    uint64_t wait_value;
    VkSemaphore shadow;
} TimelineJob;

struct BifrostTimelineDeviceCtx {
    BifrostDeviceDispatch* dev;
    BifrostHandleMap semaphores; /* VkSemaphore handle -> BifrostTimeline* */
    BifrostBinaryPool* pool;
    pthread_t thread;
    bool thread_started;
    pthread_mutex_t job_lock;
    pthread_cond_t job_cond;
    TimelineJob* job_head;
    TimelineJob* job_tail;
    pthread_mutex_t submit_lock; /* serializes driver submits via the layer */
};

/* ---- binary pool backend over real driver semaphores ---- */

static int pool_backend_create(void* ctx, uint64_t* out_handle) {
    BifrostDeviceDispatch* dev = (BifrostDeviceDispatch*)ctx;
    VkSemaphoreCreateInfo info;
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    VkSemaphore sem = VK_NULL_HANDLE;
    VkResult r = dev->CreateSemaphore(dev->device, &info, NULL, &sem);
    if (r != VK_SUCCESS || sem == VK_NULL_HANDLE) return -1;
    *out_handle = (uint64_t)(uintptr_t)sem;
    return 0;
}

static void pool_backend_destroy(void* ctx, uint64_t handle) {
    BifrostDeviceDispatch* dev = (BifrostDeviceDispatch*)ctx;
    if (handle) dev->DestroySemaphore(dev->device, (VkSemaphore)(uintptr_t)handle, NULL);
}

/* ---- waiter thread ---- */

static void job_enqueue(struct BifrostTimelineDeviceCtx* ctx, TimelineJob* job) {
    pthread_mutex_lock(&ctx->job_lock);
    job->next = NULL;
    if (ctx->job_tail) ctx->job_tail->next = job;
    else ctx->job_head = job;
    ctx->job_tail = job;
    pthread_cond_signal(&ctx->job_cond);
    pthread_mutex_unlock(&ctx->job_lock);
}

static void submit_empty(struct BifrostTimelineDeviceCtx* ctx, VkQueue queue,
                         VkSemaphore signal_sem, VkFence fence) {
    BifrostDeviceDispatch* dev = ctx->dev;
    VkSubmitInfo info;
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    if (signal_sem != VK_NULL_HANDLE) {
        info.signalSemaphoreCount = 1;
        info.pSignalSemaphores = &signal_sem;
    }
    pthread_mutex_lock(&ctx->submit_lock);
    dev->QueueSubmit(queue, 1, &info, fence);
    pthread_mutex_unlock(&ctx->submit_lock);
}

static void run_job(struct BifrostTimelineDeviceCtx* ctx, TimelineJob* job) {
    BifrostDeviceDispatch* dev = ctx->dev;
    if (job->kind == JOB_WAIT_SIGNAL) {
        /* If the timeline is destroyed while pending (undefined in
         * Vulkan), still signal the shadow so the GPU batch unblocks. */
        (void)bifrost_timeline_wait(job->wait_tl, job->wait_value, UINT64_MAX);
        submit_empty(ctx, job->queue, job->shadow, VK_NULL_HANDLE);
    } else if (job->kind == JOB_FENCE_RETIRE) {
        if (job->internal_fence != VK_NULL_HANDLE) {
            dev->WaitForFences(dev->device, 1, &job->internal_fence, VK_TRUE, UINT64_MAX);
            dev->DestroyFence(dev->device, job->internal_fence, NULL);
        }
        for (uint32_t i = 0; i < job->signal_count; i++) {
            if (bifrost_timeline_signal(job->signals[i].tl, job->signals[i].value)) {
                atomic_fetch_add(&g_bifrost_telemetry.timeline_signals_emulated, 1);
            }
        }
        for (uint32_t i = 0; i < job->shadow_count; i++) {
            /* Consuming batch retired: the binary wait was satisfied and
             * the semaphore is unsignaled again, safe to pool. */
            bifrost_binary_pool_release(ctx->pool, (uint64_t)(uintptr_t)job->shadows_to_pool[i]);
        }
        if (job->app_fence != VK_NULL_HANDLE) {
            submit_empty(ctx, job->queue, VK_NULL_HANDLE, job->app_fence);
        }
    }
    free(job->signals);
    free(job->shadows_to_pool);
    free(job);
}

static void* waiter_thread_main(void* arg) {
    struct BifrostTimelineDeviceCtx* ctx = (struct BifrostTimelineDeviceCtx*)arg;
    for (;;) {
        pthread_mutex_lock(&ctx->job_lock);
        while (!ctx->job_head) pthread_cond_wait(&ctx->job_cond, &ctx->job_lock);
        TimelineJob* job = ctx->job_head;
        ctx->job_head = job->next;
        if (!ctx->job_head) ctx->job_tail = NULL;
        pthread_mutex_unlock(&ctx->job_lock);
        if (job->kind == JOB_STOP) {
            free(job);
            break;
        }
        run_job(ctx, job);
    }
    return NULL;
}

/* ---- device lifecycle ---- */

void bifrost_timeline_device_init(BifrostDeviceDispatch* dev) {
    if (!dev || dev->has_native_timeline_semaphore || !dev->is_mali) return;
    struct BifrostTimelineDeviceCtx* ctx =
        (struct BifrostTimelineDeviceCtx*)calloc(1, sizeof(*ctx));
    if (!ctx) return;
    ctx->dev = dev;
    bifrost_map_init(&ctx->semaphores, 64);
    pthread_mutex_init(&ctx->job_lock, NULL);
    pthread_cond_init(&ctx->job_cond, NULL);
    pthread_mutex_init(&ctx->submit_lock, NULL);
    BifrostBinaryBackend backend = { dev, pool_backend_create, pool_backend_destroy };
    ctx->pool = bifrost_binary_pool_create(backend);
    if (pthread_create(&ctx->thread, NULL, waiter_thread_main, ctx) == 0) {
        ctx->thread_started = true;
    }
    dev->timeline_ctx = ctx;
}

static bool destroy_timeline_pred(uint64_t key, void* value, void* user_data) {
    (void)key;
    (void)user_data;
    bifrost_timeline_destroy((BifrostTimeline*)value);
    return true;
}

void bifrost_timeline_device_destroy(BifrostDeviceDispatch* dev) {
    if (!dev || !dev->timeline_ctx) return;
    struct BifrostTimelineDeviceCtx* ctx = dev->timeline_ctx;
    dev->timeline_ctx = NULL;
    /* Caller has waited for device idle: queued fence jobs retire
     * immediately. Drain them before stopping the thread so timeline
     * signals and application fences are not lost. */
    if (ctx->thread_started) {
        TimelineJob* stop = (TimelineJob*)calloc(1, sizeof(TimelineJob));
        if (stop) {
            stop->kind = JOB_STOP;
            job_enqueue(ctx, stop);
            pthread_join(ctx->thread, NULL);
        }
    }
    bifrost_map_remove_if(&ctx->semaphores, destroy_timeline_pred, NULL);
    bifrost_binary_pool_destroy(ctx->pool);
    pthread_mutex_destroy(&ctx->submit_lock);
    pthread_cond_destroy(&ctx->job_cond);
    pthread_mutex_destroy(&ctx->job_lock);
    free(ctx);
}

/* ---- semaphore objects ---- */

static BifrostTimeline* lookup_timeline(BifrostDeviceDispatch* dev, VkSemaphore sem) {
    if (!dev || !dev->timeline_ctx || sem == VK_NULL_HANDLE) return NULL;
    return (BifrostTimeline*)bifrost_map_get(
        &dev->timeline_ctx->semaphores, (uint64_t)(uintptr_t)sem);
}

bool bifrost_timeline_is_emulated(BifrostDeviceDispatch* dev, VkSemaphore sem) {
    return lookup_timeline(dev, sem) != NULL;
}

VkResult bifrost_timeline_create_semaphore(
    BifrostDeviceDispatch* dev, const VkSemaphoreCreateInfo* info,
    const VkAllocationCallbacks* alloc, VkSemaphore* out) {
    const VkSemaphoreTypeCreateInfo* type_info = NULL;
    for (const VkBaseInStructure* cur = (const VkBaseInStructure*)info->pNext; cur; cur = cur->pNext) {
        if (cur->sType == VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO) {
            type_info = (const VkSemaphoreTypeCreateInfo*)cur;
        }
    }
    if (!type_info || type_info->semaphoreType == VK_SEMAPHORE_TYPE_BINARY ||
        dev->has_native_timeline_semaphore || !dev->timeline_ctx) {
        /* Binary semaphores (and everything on native devices) are real
         * driver objects. The type-create pNext is stripped when the
         * driver has no timeline support so it never sees it. */
        if (type_info && !dev->has_native_timeline_semaphore) {
            VkSemaphoreCreateInfo clean = *info;
            clean.pNext = NULL;
            return dev->CreateSemaphore(dev->device, &clean, alloc, out);
        }
        return dev->CreateSemaphore(dev->device, info, alloc, out);
    }
    BifrostTimeline* tl = bifrost_timeline_create(type_info->initialValue);
    if (!tl) return VK_ERROR_OUT_OF_HOST_MEMORY;
    VkSemaphore handle = (VkSemaphore)(uintptr_t)tl;
    if (!bifrost_map_set(&dev->timeline_ctx->semaphores,
                         (uint64_t)(uintptr_t)handle, tl, NULL)) {
        bifrost_timeline_destroy(tl);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    *out = handle;
    return VK_SUCCESS;
}

bool bifrost_timeline_destroy_semaphore(BifrostDeviceDispatch* dev, VkSemaphore sem) {
    if (!dev || !dev->timeline_ctx || sem == VK_NULL_HANDLE) return false;
    BifrostTimeline* tl = (BifrostTimeline*)bifrost_map_remove(
        &dev->timeline_ctx->semaphores, (uint64_t)(uintptr_t)sem);
    if (!tl) return false;
    bifrost_timeline_destroy(tl);
    return true;
}

VkResult bifrost_timeline_wait_semaphores(
    BifrostDeviceDispatch* dev, const VkSemaphoreWaitInfo* info, uint64_t timeout) {
    if (!info || info->semaphoreCount == 0) return VK_ERROR_VALIDATION_FAILED_EXT;
    BifrostTimeline** tls = (BifrostTimeline**)calloc(info->semaphoreCount, sizeof(void*));
    if (!tls) return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (uint32_t i = 0; i < info->semaphoreCount; i++) {
        tls[i] = lookup_timeline(dev, info->pSemaphores[i]);
        if (!tls[i]) {
            free(tls);
            if (dev->has_native_timeline_semaphore && dev->WaitSemaphores) {
                if (timeout == 0 || timeout == UINT64_MAX) {
                    return dev->WaitSemaphores(dev->device, info, timeout);
                }
                /* Finite timeout: poll with timeout-0 waits instead of
                 * handing the driver a finite timeout (Mali-G57 stock
                 * driver returns DEVICE_LOST on expiry, see header).
                 * Semantics preserved: SUCCESS as soon as the wait is
                 * satisfied, VK_TIMEOUT at the deadline, any other
                 * driver result propagated immediately. */
                struct timespec start;
                clock_gettime(CLOCK_MONOTONIC, &start);
                for (;;) {
                    VkResult r = dev->WaitSemaphores(dev->device, info, 0);
                    if (r != VK_TIMEOUT) return r;
                    struct timespec now;
                    clock_gettime(CLOCK_MONOTONIC, &now);
                    uint64_t elapsed_ns =
                        (uint64_t)(now.tv_sec - start.tv_sec) * 1000000000ULL +
                        (uint64_t)(now.tv_nsec - start.tv_nsec);
                    if (elapsed_ns >= timeout) return VK_TIMEOUT;
                    uint64_t remain_ns = timeout - elapsed_ns;
                    struct timespec nap = { 0, (long)(remain_ns < 1000000ULL
                                                           ? remain_ns : 1000000ULL) };
                    nanosleep(&nap, NULL);
                }
            }
            return VK_ERROR_VALIDATION_FAILED_EXT;
        }
    }
    bool wait_all = (info->flags & VK_SEMAPHORE_WAIT_ANY_BIT) == 0;
    BifrostTimelineWaitResult r =
        bifrost_timeline_wait_many(tls, info->pValues, info->semaphoreCount, wait_all, timeout);
    free(tls);
    atomic_fetch_add(&g_bifrost_telemetry.timeline_waits_emulated, 1);
    switch (r) {
        case BIFROST_TL_OK: return VK_SUCCESS;
        case BIFROST_TL_TIMEOUT: return VK_TIMEOUT;
        default: return VK_ERROR_DEVICE_LOST;
    }
}

VkResult bifrost_timeline_signal_semaphore(
    BifrostDeviceDispatch* dev, const VkSemaphoreSignalInfo* info) {
    if (!info) return VK_ERROR_VALIDATION_FAILED_EXT;
    BifrostTimeline* tl = lookup_timeline(dev, info->semaphore);
    if (!tl) {
        if (dev->has_native_timeline_semaphore && dev->SignalSemaphore) {
            return dev->SignalSemaphore(dev->device, info);
        }
        return VK_ERROR_VALIDATION_FAILED_EXT;
    }
    if (!bifrost_timeline_signal(tl, info->value)) {
        /* Monotonicity violation: counter left unchanged. */
        return VK_ERROR_VALIDATION_FAILED_EXT;
    }
    atomic_fetch_add(&g_bifrost_telemetry.timeline_signals_emulated, 1);
    return VK_SUCCESS;
}

VkResult bifrost_timeline_get_counter(
    BifrostDeviceDispatch* dev, VkSemaphore sem, uint64_t* out_value) {
    BifrostTimeline* tl = lookup_timeline(dev, sem);
    if (!tl) {
        if (dev->has_native_timeline_semaphore && dev->GetSemaphoreCounterValue) {
            return dev->GetSemaphoreCounterValue(dev->device, sem, out_value);
        }
        return VK_ERROR_VALIDATION_FAILED_EXT;
    }
    *out_value = bifrost_timeline_counter(tl);
    return VK_SUCCESS;
}

/* ---- queue submit translation ---- */

bool bifrost_timeline_submit_needs_translation(
    BifrostDeviceDispatch* dev, uint32_t submit_count,
    const BifrostTimelineSubmitDesc* descs) {
    if (!dev || !dev->timeline_ctx || !descs) return false;
    for (uint32_t s = 0; s < submit_count; s++) {
        for (uint32_t i = 0; i < descs[s].wait_count; i++) {
            if (lookup_timeline(dev, descs[s].waits[i].semaphore)) return true;
        }
        for (uint32_t i = 0; i < descs[s].signal_count; i++) {
            if (lookup_timeline(dev, descs[s].signals[i].semaphore)) return true;
        }
    }
    return false;
}

VkResult bifrost_timeline_queue_submit(
    BifrostDeviceDispatch* dev, VkQueue queue, uint32_t submit_count,
    const BifrostTimelineSubmitDesc* descs, VkFence app_fence) {
    struct BifrostTimelineDeviceCtx* ctx = dev->timeline_ctx;
    if (!ctx) return VK_ERROR_DEVICE_LOST;

    uint32_t total_waits = 0, total_signals = 0;
    for (uint32_t s = 0; s < submit_count; s++) {
        total_waits += descs[s].wait_count;
        total_signals += descs[s].signal_count;
    }

    VkSubmitInfo* infos = (VkSubmitInfo*)calloc(submit_count ? submit_count : 1, sizeof(VkSubmitInfo));
    VkSemaphore* wait_sems = (VkSemaphore*)calloc(total_waits ? total_waits : 1, sizeof(VkSemaphore));
    VkFlags* wait_stages = (VkFlags*)calloc(total_waits ? total_waits : 1, sizeof(VkFlags));
    VkSemaphore* sig_sems = (VkSemaphore*)calloc(total_signals ? total_signals : 1, sizeof(VkSemaphore));
    TimelineSignalOp* tl_signals =
        (TimelineSignalOp*)calloc(total_signals ? total_signals : 1, sizeof(TimelineSignalOp));
    VkSemaphore* shadows =
        (VkSemaphore*)calloc(total_waits ? total_waits : 1, sizeof(VkSemaphore));
    TimelineJob** wait_jobs =
        (TimelineJob**)calloc(total_waits ? total_waits : 1, sizeof(TimelineJob*));
    if (!infos || !wait_sems || !wait_stages || !sig_sems || !tl_signals || !shadows || !wait_jobs) {
        free(wait_jobs); free(shadows); free(tl_signals); free(sig_sems);
        free(wait_stages); free(wait_sems); free(infos);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }

    uint32_t w_off = 0, s_off = 0, tl_sig_count = 0, shadow_count = 0, wait_job_count = 0;
    for (uint32_t s = 0; s < submit_count; s++) {
        uint32_t w_start = w_off, s_start = s_off;
        for (uint32_t i = 0; i < descs[s].wait_count; i++) {
            VkSemaphore sem = descs[s].waits[i].semaphore;
            uint64_t value = descs[s].waits[i].value;
            BifrostTimeline* tl = lookup_timeline(dev, sem);
            if (!tl) {
                wait_sems[w_off] = sem;
                wait_stages[w_off] = descs[s].waits[i].stage_mask;
                w_off++;
            } else if (bifrost_timeline_counter(tl) >= value) {
                /* Already reached: the ordering is satisfied, drop it. */
                atomic_fetch_add(&g_bifrost_telemetry.timeline_waits_emulated, 1);
            } else {
                uint64_t shadow = bifrost_binary_pool_acquire(ctx->pool);
                if (shadow == 0) {
                    for (uint32_t j = 0; j < wait_job_count; j++) free(wait_jobs[j]);
                    for (uint32_t j = 0; j < shadow_count; j++) {
                        bifrost_binary_pool_release(ctx->pool, (uint64_t)(uintptr_t)shadows[j]);
                    }
                    free(wait_jobs); free(shadows); free(tl_signals); free(sig_sems);
                    free(wait_stages); free(wait_sems); free(infos);
                    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
                }
                TimelineJob* job = (TimelineJob*)calloc(1, sizeof(TimelineJob));
                if (!job) {
                    bifrost_binary_pool_release(ctx->pool, shadow);
                    for (uint32_t j = 0; j < wait_job_count; j++) free(wait_jobs[j]);
                    for (uint32_t j = 0; j < shadow_count; j++) {
                        bifrost_binary_pool_release(ctx->pool, (uint64_t)(uintptr_t)shadows[j]);
                    }
                    free(wait_jobs); free(shadows); free(tl_signals); free(sig_sems);
                    free(wait_stages); free(wait_sems); free(infos);
                    return VK_ERROR_OUT_OF_HOST_MEMORY;
                }
                job->kind = JOB_WAIT_SIGNAL;
                job->queue = queue;
                job->wait_tl = tl;
                job->wait_value = value;
                job->shadow = (VkSemaphore)(uintptr_t)shadow;
                wait_jobs[wait_job_count++] = job;
                shadows[shadow_count++] = job->shadow;
                wait_sems[w_off] = job->shadow;
                wait_stages[w_off] = descs[s].waits[i].stage_mask;
                w_off++;
                atomic_fetch_add(&g_bifrost_telemetry.timeline_waits_emulated, 1);
            }
        }
        for (uint32_t i = 0; i < descs[s].signal_count; i++) {
            VkSemaphore sem = descs[s].signals[i].semaphore;
            BifrostTimeline* tl = lookup_timeline(dev, sem);
            if (!tl) {
                sig_sems[s_off++] = sem;
            } else {
                tl_signals[tl_sig_count].tl = tl;
                tl_signals[tl_sig_count].value = descs[s].signals[i].value;
                tl_sig_count++;
            }
        }
        infos[s].sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        infos[s].waitSemaphoreCount = w_off - w_start;
        infos[s].pWaitSemaphores = infos[s].waitSemaphoreCount ? &wait_sems[w_start] : NULL;
        infos[s].pWaitDstStageMask = infos[s].waitSemaphoreCount ? &wait_stages[w_start] : NULL;
        infos[s].commandBufferCount = descs[s].cmd_count;
        infos[s].pCommandBuffers = descs[s].cmd_count ? descs[s].cmds : NULL;
        infos[s].signalSemaphoreCount = s_off - s_start;
        infos[s].pSignalSemaphores = infos[s].signalSemaphoreCount ? &sig_sems[s_start] : NULL;
    }

    /* Internal fence proves batch completion for timeline signals,
     * shadow pooling, and the application fence. */
    VkFence internal_fence = VK_NULL_HANDLE;
    VkFenceCreateInfo fence_info;
    memset(&fence_info, 0, sizeof(fence_info));
    fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkResult fr = dev->CreateFence(dev->device, &fence_info, NULL, &internal_fence);
    if (fr != VK_SUCCESS) {
        for (uint32_t j = 0; j < wait_job_count; j++) free(wait_jobs[j]);
        for (uint32_t j = 0; j < shadow_count; j++) {
            bifrost_binary_pool_release(ctx->pool, (uint64_t)(uintptr_t)shadows[j]);
        }
        free(wait_jobs); free(shadows); free(tl_signals); free(sig_sems);
        free(wait_stages); free(wait_sems); free(infos);
        return fr;
    }

    /* Enqueue wait-signal jobs before submitting: signaling a shadow
     * before the consuming batch reaches the driver is harmless. */
    for (uint32_t j = 0; j < wait_job_count; j++) job_enqueue(ctx, wait_jobs[j]);
    free(wait_jobs);

    pthread_mutex_lock(&ctx->submit_lock);
    VkResult res = dev->QueueSubmit(queue, submit_count, infos, internal_fence);
    pthread_mutex_unlock(&ctx->submit_lock);

    free(sig_sems);
    free(wait_stages);
    free(wait_sems);
    free(infos);

    if (res != VK_SUCCESS) {
        /* Batch never ran: timeline signals must not be applied and the
         * application fence stays unsignaled. Wait shadows may still be
         * signaled by their jobs; leak them rather than pool a binary
         * whose state is unknown. */
        dev->DestroyFence(dev->device, internal_fence, NULL);
        free(shadows);
        free(tl_signals);
        return res;
    }

    TimelineJob* retire = (TimelineJob*)calloc(1, sizeof(TimelineJob));
    if (!retire) {
        /* Submitted but cannot track retirement: block until done and
         * apply inline rather than lose signals. */
        dev->WaitForFences(dev->device, 1, &internal_fence, VK_TRUE, UINT64_MAX);
        dev->DestroyFence(dev->device, internal_fence, NULL);
        for (uint32_t i = 0; i < tl_sig_count; i++) {
            if (bifrost_timeline_signal(tl_signals[i].tl, tl_signals[i].value)) {
                atomic_fetch_add(&g_bifrost_telemetry.timeline_signals_emulated, 1);
            }
        }
        for (uint32_t j = 0; j < shadow_count; j++) {
            bifrost_binary_pool_release(ctx->pool, (uint64_t)(uintptr_t)shadows[j]);
        }
        free(shadows);
        free(tl_signals);
        if (app_fence != VK_NULL_HANDLE) submit_empty(ctx, queue, VK_NULL_HANDLE, app_fence);
        atomic_fetch_add(&g_bifrost_telemetry.timeline_submit_translations, 1);
        return VK_SUCCESS;
    }
    retire->kind = JOB_FENCE_RETIRE;
    retire->queue = queue;
    retire->internal_fence = internal_fence;
    retire->app_fence = app_fence;
    retire->signals = tl_signals;
    retire->signal_count = tl_sig_count;
    retire->shadows_to_pool = shadows;
    retire->shadow_count = shadow_count;
    job_enqueue(ctx, retire);
    atomic_fetch_add(&g_bifrost_telemetry.timeline_submit_translations, 1);
    return VK_SUCCESS;
}
