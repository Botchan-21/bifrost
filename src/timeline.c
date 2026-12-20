/* Timeline semaphore core: see include/bifrost/timeline.h.
 *
 * Waiter wakeup design: a wait (single or many) allocates one waiter node
 * with its own mutex/cond, links it into every waited semaphore's waiter
 * list, then checks the counters. Signal/destroy walk their list and set
 * the node's wake flag under the node mutex. Registering before checking
 * closes the missed-wakeup window: a signal before registration is seen
 * by the counter check, a signal after registration sets the flag.
 */
#define _POSIX_C_SOURCE 200809L
#include "../include/bifrost/timeline.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct BifrostTimelineWaiterState {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    bool woken;
} BifrostTimelineWaiterState;

typedef struct BifrostTimelineWaiter {
    BifrostTimelineWaiterState* state; /* shared by every replica node */
    struct BifrostTimelineWaiter* next_in_timeline; /* per-timeline list */
} BifrostTimelineWaiter;

struct BifrostTimeline {
    pthread_mutex_t lock;
    uint64_t counter;
    bool destroyed;
    uint32_t refs; /* creator + in-flight waits */
    BifrostTimelineWaiter* waiters;
};

static void timeline_ref(BifrostTimeline* tl) {
    pthread_mutex_lock(&tl->lock);
    tl->refs++;
    pthread_mutex_unlock(&tl->lock);
}

static void timeline_unref(BifrostTimeline* tl) {
    pthread_mutex_lock(&tl->lock);
    uint32_t refs = --tl->refs;
    pthread_mutex_unlock(&tl->lock);
    if (refs == 0) {
        pthread_mutex_destroy(&tl->lock);
        free(tl);
    }
}

BifrostTimeline* bifrost_timeline_create(uint64_t initial_value) {
    BifrostTimeline* tl = (BifrostTimeline*)calloc(1, sizeof(BifrostTimeline));
    if (!tl) return NULL;
    pthread_mutex_init(&tl->lock, NULL);
    tl->counter = initial_value;
    tl->refs = 1;
    return tl;
}

static void wake_waiters_locked(BifrostTimeline* tl) {
    for (BifrostTimelineWaiter* w = tl->waiters; w; w = w->next_in_timeline) {
        pthread_mutex_lock(&w->state->lock);
        w->state->woken = true;
        pthread_cond_broadcast(&w->state->cond);
        pthread_mutex_unlock(&w->state->lock);
    }
}

void bifrost_timeline_destroy(BifrostTimeline* tl) {
    if (!tl) return;
    pthread_mutex_lock(&tl->lock);
    tl->destroyed = true;
    wake_waiters_locked(tl);
    pthread_mutex_unlock(&tl->lock);
    timeline_unref(tl);
}

bool bifrost_timeline_signal(BifrostTimeline* tl, uint64_t value) {
    if (!tl) return false;
    pthread_mutex_lock(&tl->lock);
    if (tl->destroyed || value <= tl->counter) {
        pthread_mutex_unlock(&tl->lock);
        return false;
    }
    tl->counter = value;
    wake_waiters_locked(tl);
    pthread_mutex_unlock(&tl->lock);
    return true;
}

uint64_t bifrost_timeline_counter(BifrostTimeline* tl) {
    if (!tl) return 0;
    pthread_mutex_lock(&tl->lock);
    uint64_t v = tl->counter;
    pthread_mutex_unlock(&tl->lock);
    return v;
}

bool bifrost_timeline_is_destroyed(BifrostTimeline* tl) {
    if (!tl) return true;
    pthread_mutex_lock(&tl->lock);
    bool d = tl->destroyed;
    pthread_mutex_unlock(&tl->lock);
    return d;
}

static struct timespec deadline_from_timeout_ns(uint64_t timeout_ns) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t add_sec = timeout_ns / 1000000000ULL;
    long add_nsec = (long)(timeout_ns % 1000000000ULL);
    ts.tv_sec += (time_t)add_sec;
    ts.tv_nsec += add_nsec;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_nsec -= 1000000000L;
        ts.tv_sec += 1;
    }
    return ts;
}

BifrostTimelineWaitResult bifrost_timeline_wait_many(
    BifrostTimeline* const* tls, const uint64_t* values, uint32_t count,
    bool wait_all, uint64_t timeout_ns) {
    if (!tls || !values || count == 0) return BIFROST_TL_INVALID;
    for (uint32_t i = 0; i < count; i++) {
        if (!tls[i]) return BIFROST_TL_INVALID;
    }

    BifrostTimelineWaiterState waiter;
    pthread_mutex_init(&waiter.lock, NULL);
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&waiter.cond, &attr);
    pthread_condattr_destroy(&attr);
    waiter.woken = false;

    /* One list node per waited semaphore, all pointing at the shared
     * waiter state above. */
    BifrostTimelineWaiter* replicas =
        (BifrostTimelineWaiter*)calloc(count, sizeof(BifrostTimelineWaiter));
    if (!replicas) {
        pthread_cond_destroy(&waiter.cond);
        pthread_mutex_destroy(&waiter.lock);
        return BIFROST_TL_INVALID;
    }

    for (uint32_t i = 0; i < count; i++) timeline_ref(tls[i]);

    /* Register a replica in every timeline before checking counters. */
    for (uint32_t i = 0; i < count; i++) {
        replicas[i].state = &waiter;
        pthread_mutex_lock(&tls[i]->lock);
        replicas[i].next_in_timeline = tls[i]->waiters;
        tls[i]->waiters = &replicas[i];
        pthread_mutex_unlock(&tls[i]->lock);
    }

    struct timespec deadline = {0, 0};
    if (timeout_ns != UINT64_MAX) deadline = deadline_from_timeout_ns(timeout_ns);

    BifrostTimelineWaitResult result = BIFROST_TL_TIMEOUT;
    for (;;) {
        uint32_t satisfied = 0;
        bool any_destroyed = false;
        for (uint32_t i = 0; i < count; i++) {
            pthread_mutex_lock(&tls[i]->lock);
            if (tls[i]->counter >= values[i]) satisfied++;
            else if (tls[i]->destroyed) any_destroyed = true;
            pthread_mutex_unlock(&tls[i]->lock);
        }
        if (wait_all ? (satisfied == count) : (satisfied > 0)) {
            result = BIFROST_TL_OK;
            break;
        }
        if (any_destroyed && wait_all) {
            result = BIFROST_TL_DESTROYED;
            break;
        }
        if (any_destroyed && !wait_all && satisfied == 0) {
            /* Wait-any can still be satisfied by a live semaphore; only
             * give up when every unsatisfied semaphore is destroyed. */
            bool all_dead = true;
            for (uint32_t i = 0; i < count; i++) {
                pthread_mutex_lock(&tls[i]->lock);
                bool dead_or_done = tls[i]->destroyed || tls[i]->counter >= values[i];
                pthread_mutex_unlock(&tls[i]->lock);
                if (!dead_or_done) all_dead = false;
            }
            if (all_dead) {
                result = BIFROST_TL_DESTROYED;
                break;
            }
        }
        if (timeout_ns == 0) {
            result = BIFROST_TL_TIMEOUT;
            break;
        }

        pthread_mutex_lock(&waiter.lock);
        if (!waiter.woken) {
            if (timeout_ns == UINT64_MAX) {
                pthread_cond_wait(&waiter.cond, &waiter.lock);
            } else {
                int rc = pthread_cond_timedwait(&waiter.cond, &waiter.lock, &deadline);
                if (rc != 0 && !waiter.woken) {
                    pthread_mutex_unlock(&waiter.lock);
                    /* One final counter check before reporting timeout. */
                    uint32_t sat = 0;
                    for (uint32_t i = 0; i < count; i++) {
                        if (bifrost_timeline_counter(tls[i]) >= values[i]) sat++;
                    }
                    result = (wait_all ? (sat == count) : (sat > 0))
                                 ? BIFROST_TL_OK
                                 : BIFROST_TL_TIMEOUT;
                    goto unregister;
                }
            }
        }
        waiter.woken = false;
        pthread_mutex_unlock(&waiter.lock);
    }

unregister:
    for (uint32_t i = 0; i < count; i++) {
        pthread_mutex_lock(&tls[i]->lock);
        BifrostTimelineWaiter** pp = &tls[i]->waiters;
        while (*pp) {
            if (*pp == &replicas[i]) {
                *pp = replicas[i].next_in_timeline;
                break;
            }
            pp = &(*pp)->next_in_timeline;
        }
        pthread_mutex_unlock(&tls[i]->lock);
    }
    for (uint32_t i = 0; i < count; i++) timeline_unref(tls[i]);
    free(replicas);
    pthread_cond_destroy(&waiter.cond);
    pthread_mutex_destroy(&waiter.lock);
    return result;
}

BifrostTimelineWaitResult bifrost_timeline_wait(
    BifrostTimeline* tl, uint64_t value, uint64_t timeout_ns) {
    return bifrost_timeline_wait_many(&tl, &value, 1, true, timeout_ns);
}

/* ---- Binary shadow-semaphore pool ---- */

struct BifrostBinaryPool {
    pthread_mutex_t lock;
    BifrostBinaryBackend backend;
    uint64_t* free_handles;
    size_t free_count;
    size_t free_capacity;
    uint64_t created;
    uint64_t reused;
};

BifrostBinaryPool* bifrost_binary_pool_create(BifrostBinaryBackend backend) {
    if (!backend.create || !backend.destroy) return NULL;
    BifrostBinaryPool* pool = (BifrostBinaryPool*)calloc(1, sizeof(BifrostBinaryPool));
    if (!pool) return NULL;
    pthread_mutex_init(&pool->lock, NULL);
    pool->backend = backend;
    return pool;
}

void bifrost_binary_pool_destroy(BifrostBinaryPool* pool) {
    if (!pool) return;
    for (size_t i = 0; i < pool->free_count; i++) {
        pool->backend.destroy(pool->backend.ctx, pool->free_handles[i]);
    }
    free(pool->free_handles);
    pthread_mutex_destroy(&pool->lock);
    free(pool);
}

uint64_t bifrost_binary_pool_acquire(BifrostBinaryPool* pool) {
    if (!pool) return 0;
    pthread_mutex_lock(&pool->lock);
    if (pool->free_count > 0) {
        uint64_t h = pool->free_handles[--pool->free_count];
        pool->reused++;
        pthread_mutex_unlock(&pool->lock);
        return h;
    }
    pthread_mutex_unlock(&pool->lock);
    uint64_t h = 0;
    if (pool->backend.create(pool->backend.ctx, &h) != 0 || h == 0) return 0;
    pthread_mutex_lock(&pool->lock);
    pool->created++;
    pthread_mutex_unlock(&pool->lock);
    return h;
}

void bifrost_binary_pool_release(BifrostBinaryPool* pool, uint64_t handle) {
    if (!pool || handle == 0) return;
    pthread_mutex_lock(&pool->lock);
    if (pool->free_count == pool->free_capacity) {
        size_t new_cap = pool->free_capacity ? pool->free_capacity * 2 : 16;
        uint64_t* grown = (uint64_t*)realloc(pool->free_handles, new_cap * sizeof(uint64_t));
        if (!grown) {
            pthread_mutex_unlock(&pool->lock);
            pool->backend.destroy(pool->backend.ctx, handle);
            return;
        }
        pool->free_handles = grown;
        pool->free_capacity = new_cap;
    }
    pool->free_handles[pool->free_count++] = handle;
    pthread_mutex_unlock(&pool->lock);
}

void bifrost_binary_pool_discard(BifrostBinaryPool* pool, uint64_t handle) {
    if (!pool || handle == 0) return;
    pool->backend.destroy(pool->backend.ctx, handle);
}

void bifrost_binary_pool_stats(
    BifrostBinaryPool* pool, uint64_t* out_created, uint64_t* out_reused,
    uint64_t* out_free) {
    if (!pool) return;
    pthread_mutex_lock(&pool->lock);
    if (out_created) *out_created = pool->created;
    if (out_reused) *out_reused = pool->reused;
    if (out_free) *out_free = (uint64_t)pool->free_count;
    pthread_mutex_unlock(&pool->lock);
}
