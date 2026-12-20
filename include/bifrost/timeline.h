/*
 * Bifröst timeline semaphore core (1.2.0): pure C11 host-testable state
 * machine behind the VK_KHR_timeline_semaphore emulation.
 *
 * Semantics mirror the Vulkan contract:
 *  - the counter is monotonic; signaling a value <= current is rejected
 *    and leaves the counter unchanged;
 *  - host waits block until counter >= value, with an optional timeout
 *    (UINT64_MAX = wait forever, 0 = poll);
 *  - wait-any wakes when any listed semaphore reaches its value,
 *    wait-all when every listed semaphore has;
 *  - destroying a semaphore with pending host waiters is undefined in
 *    Vulkan; here it is defined defensively: waiters wake with
 *    BIFROST_TL_DESTROYED and the object is freed once the last waiter
 *    leaves (reference counted), so no use-after-free is possible.
 *
 * The binary shadow-semaphore pool is backend-agnostic: the layer injects
 * a backend that creates real VkSemaphore binary objects, host tests
 * inject a fake. Handles are opaque uint64_t (VkSemaphore cast on device).
 */
#ifndef BIFROST_TIMELINE_H_
#define BIFROST_TIMELINE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct BifrostTimeline BifrostTimeline;

typedef enum BifrostTimelineWaitResult {
    BIFROST_TL_OK = 0,        /* condition reached */
    BIFROST_TL_TIMEOUT,       /* timeout elapsed before the condition */
    BIFROST_TL_DESTROYED,     /* a waited semaphore was destroyed */
    BIFROST_TL_INVALID        /* bad arguments */
} BifrostTimelineWaitResult;

BifrostTimeline* bifrost_timeline_create(uint64_t initial_value);
/* Marks destroyed, wakes pending waiters with BIFROST_TL_DESTROYED, and
 * drops the creator reference. The pointer must not be used afterwards
 * except by waits already in flight. */
void bifrost_timeline_destroy(BifrostTimeline* tl);
/* Monotonic signal: returns false (counter unchanged) when value is not
 * greater than the current counter or the semaphore is destroyed. */
bool bifrost_timeline_signal(BifrostTimeline* tl, uint64_t value);
uint64_t bifrost_timeline_counter(BifrostTimeline* tl);
bool bifrost_timeline_is_destroyed(BifrostTimeline* tl);

BifrostTimelineWaitResult bifrost_timeline_wait(
    BifrostTimeline* tl, uint64_t value, uint64_t timeout_ns);
BifrostTimelineWaitResult bifrost_timeline_wait_many(
    BifrostTimeline* const* tls, const uint64_t* values, uint32_t count,
    bool wait_all, uint64_t timeout_ns);

/* ---- Binary shadow-semaphore pool (injectable backend) ---- */

typedef struct BifrostBinaryBackend {
    void* ctx;
    /* Create one unsignaled binary semaphore; 0 return = success. */
    int (*create)(void* ctx, uint64_t* out_handle);
    void (*destroy)(void* ctx, uint64_t handle);
} BifrostBinaryBackend;

typedef struct BifrostBinaryPool BifrostBinaryPool;

BifrostBinaryPool* bifrost_binary_pool_create(BifrostBinaryBackend backend);
/* Destroys every pooled (free) handle via the backend. Handles still
 * acquired are the caller's responsibility. */
void bifrost_binary_pool_destroy(BifrostBinaryPool* pool);
/* Returns a pooled handle when available (reuse), else creates one.
 * Returns 0 on backend failure. */
uint64_t bifrost_binary_pool_acquire(BifrostBinaryPool* pool);
/* Returns a handle to the pool for reuse. Only handles known to be back
 * in the unsignaled state may be released; see timeline.c callers. */
void bifrost_binary_pool_release(BifrostBinaryPool* pool, uint64_t handle);
/* Destroys a handle immediately instead of pooling it (e.g. a signaled
 * binary semaphore that can never be reused safely). */
void bifrost_binary_pool_discard(BifrostBinaryPool* pool, uint64_t handle);
void bifrost_binary_pool_stats(
    BifrostBinaryPool* pool, uint64_t* out_created, uint64_t* out_reused,
    uint64_t* out_free);

#ifdef __cplusplus
}
#endif

#endif /* BIFROST_TIMELINE_H_ */
