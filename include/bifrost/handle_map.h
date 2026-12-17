/*
 * Dynamic Thread-Safe Open-Addressing Handle Map (uint64_t -> void*) for Bifröst (v1.0.0).
 * Eliminates all fixed-size 1024/2048 table overflows and wild-card fallbacks.
 */
#ifndef BIFROST_HANDLE_MAP_H_
#define BIFROST_HANDLE_MAP_H_

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct BifrostHandleSlot {
    uint64_t key; /* 0 = empty, ~0ULL = tombstone */
    void* value;
} BifrostHandleSlot;

typedef struct BifrostHandleMap {
    pthread_rwlock_t rwlock;
    BifrostHandleSlot* slots;
    size_t capacity;
    size_t count;
    size_t used_with_tombstones;
    bool initialized;
} BifrostHandleMap;

/* Callback returning true if entry should be removed (caller may free value inside callback) */
typedef bool (*BifrostMapPredicateFn)(uint64_t key, void* value, void* user_data);

void bifrost_map_init(BifrostHandleMap* map, size_t initial_pow2);
void bifrost_map_destroy(BifrostHandleMap* map, void (*free_val_fn)(void*));
bool bifrost_map_set(BifrostHandleMap* map, uint64_t key, void* value, void** out_old_value);
void* bifrost_map_get(BifrostHandleMap* map, uint64_t key);
void* bifrost_map_remove(BifrostHandleMap* map, uint64_t key);
size_t bifrost_map_remove_if(BifrostHandleMap* map, BifrostMapPredicateFn pred, void* user_data);

static inline uint64_t bifrost_ptr_key(const void* h) {
    return (uint64_t)(uintptr_t)h;
}

#ifdef __cplusplus
}
#endif

#endif /* BIFROST_HANDLE_MAP_H_ */
