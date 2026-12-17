#include "../include/bifrost/handle_map.h"

#include <stdlib.h>
#include <string.h>

#define BIFROST_KEY_EMPTY     0ULL
#define BIFROST_KEY_TOMBSTONE (~0ULL)

static inline uint64_t mix_handle_key(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    k *= 0xc4ceb9fe1a85ec53ULL;
    k ^= k >> 33;
    return k;
}

static uint64_t sanitize_key(uint64_t key) {
    if (key == BIFROST_KEY_TOMBSTONE) return BIFROST_KEY_TOMBSTONE - 1ULL;
    return key;
}

static bool rehash_locked(BifrostHandleMap* map, size_t new_cap) {
    BifrostHandleSlot* new_slots = (BifrostHandleSlot*)calloc(new_cap, sizeof(BifrostHandleSlot));
    if (!new_slots) return false;

    size_t mask = new_cap - 1;
    for (size_t i = 0; i < map->capacity; i++) {
        uint64_t k = map->slots[i].key;
        if (k != BIFROST_KEY_EMPTY && k != BIFROST_KEY_TOMBSTONE) {
            size_t idx = (size_t)(mix_handle_key(k) & mask);
            while (new_slots[idx].key != BIFROST_KEY_EMPTY) {
                idx = (idx + 1) & mask;
            }
            new_slots[idx].key = k;
            new_slots[idx].value = map->slots[i].value;
        }
    }

    free(map->slots);
    map->slots = new_slots;
    map->capacity = new_cap;
    map->used_with_tombstones = map->count;
    return true;
}

void bifrost_map_init(BifrostHandleMap* map, size_t initial_pow2) {
    if (!map) return;
    memset(map, 0, sizeof(*map));
    pthread_rwlock_init(&map->rwlock, NULL);
    size_t cap = 64;
    while (cap < initial_pow2) cap <<= 1;
    map->slots = (BifrostHandleSlot*)calloc(cap, sizeof(BifrostHandleSlot));
    map->capacity = map->slots ? cap : 0;
    map->initialized = true;
}

void bifrost_map_destroy(BifrostHandleMap* map, void (*free_val_fn)(void*)) {
    if (!map || !map->initialized) return;
    pthread_rwlock_wrlock(&map->rwlock);
    if (map->slots) {
        if (free_val_fn) {
            for (size_t i = 0; i < map->capacity; i++) {
                uint64_t k = map->slots[i].key;
                if (k != BIFROST_KEY_EMPTY && k != BIFROST_KEY_TOMBSTONE && map->slots[i].value) {
                    free_val_fn(map->slots[i].value);
                }
            }
        }
        free(map->slots);
        map->slots = NULL;
    }
    map->capacity = 0;
    map->count = 0;
    map->used_with_tombstones = 0;
    map->initialized = false;
    pthread_rwlock_unlock(&map->rwlock);
    pthread_rwlock_destroy(&map->rwlock);
}

bool bifrost_map_set(BifrostHandleMap* map, uint64_t key, void* value, void** out_old_value) {
    if (out_old_value) *out_old_value = NULL;
    if (!map || !map->initialized || key == BIFROST_KEY_EMPTY) return false;
    key = sanitize_key(key);

    pthread_rwlock_wrlock(&map->rwlock);
    if (map->capacity == 0) {
        if (!rehash_locked(map, 64)) {
            pthread_rwlock_unlock(&map->rwlock);
            return false;
        }
    } else if ((map->used_with_tombstones + 1) * 10 >= map->capacity * 7) {
        size_t next_cap = (map->count * 2 >= map->capacity) ? (map->capacity * 2) : map->capacity;
        if (next_cap < 64) next_cap = 64;
        if (!rehash_locked(map, next_cap)) {
            pthread_rwlock_unlock(&map->rwlock);
            return false;
        }
    }

    size_t mask = map->capacity - 1;
    size_t idx = (size_t)(mix_handle_key(key) & mask);
    size_t first_tomb = ~(size_t)0;

    while (true) {
        uint64_t cur = map->slots[idx].key;
        if (cur == key) {
            if (out_old_value) *out_old_value = map->slots[idx].value;
            map->slots[idx].value = value;
            pthread_rwlock_unlock(&map->rwlock);
            return true;
        }
        if (cur == BIFROST_KEY_EMPTY) {
            size_t target = (first_tomb != ~(size_t)0) ? first_tomb : idx;
            if (first_tomb == ~(size_t)0) map->used_with_tombstones++;
            map->slots[target].key = key;
            map->slots[target].value = value;
            map->count++;
            pthread_rwlock_unlock(&map->rwlock);
            return true;
        }
        if (cur == BIFROST_KEY_TOMBSTONE && first_tomb == ~(size_t)0) {
            first_tomb = idx;
        }
        idx = (idx + 1) & mask;
    }
}

void* bifrost_map_get(BifrostHandleMap* map, uint64_t key) {
    if (!map || !map->initialized || key == BIFROST_KEY_EMPTY) return NULL;
    key = sanitize_key(key);

    void* found = NULL;
    pthread_rwlock_rdlock(&map->rwlock);
    if (map->capacity > 0) {
        size_t mask = map->capacity - 1;
        size_t idx = (size_t)(mix_handle_key(key) & mask);
        size_t probes = 0;
        while (probes < map->capacity) {
            uint64_t cur = map->slots[idx].key;
            if (cur == key) {
                found = map->slots[idx].value;
                break;
            }
            if (cur == BIFROST_KEY_EMPTY) {
                break;
            }
            idx = (idx + 1) & mask;
            probes++;
        }
    }
    pthread_rwlock_unlock(&map->rwlock);
    return found;
}

void* bifrost_map_remove(BifrostHandleMap* map, uint64_t key) {
    if (!map || !map->initialized || key == BIFROST_KEY_EMPTY) return NULL;
    key = sanitize_key(key);

    void* removed = NULL;
    pthread_rwlock_wrlock(&map->rwlock);
    if (map->capacity > 0) {
        size_t mask = map->capacity - 1;
        size_t idx = (size_t)(mix_handle_key(key) & mask);
        size_t probes = 0;
        while (probes < map->capacity) {
            uint64_t cur = map->slots[idx].key;
            if (cur == key) {
                removed = map->slots[idx].value;
                map->slots[idx].key = BIFROST_KEY_TOMBSTONE;
                map->slots[idx].value = NULL;
                map->count--;
                break;
            }
            if (cur == BIFROST_KEY_EMPTY) {
                break;
            }
            idx = (idx + 1) & mask;
            probes++;
        }
    }
    pthread_rwlock_unlock(&map->rwlock);
    return removed;
}

size_t bifrost_map_remove_if(BifrostHandleMap* map, BifrostMapPredicateFn pred, void* user_data) {
    if (!map || !map->initialized || !pred) return 0;
    size_t removed_cnt = 0;
    pthread_rwlock_wrlock(&map->rwlock);
    for (size_t i = 0; i < map->capacity; i++) {
        uint64_t k = map->slots[i].key;
        if (k != BIFROST_KEY_EMPTY && k != BIFROST_KEY_TOMBSTONE) {
            if (pred(k, map->slots[i].value, user_data)) {
                map->slots[i].key = BIFROST_KEY_TOMBSTONE;
                map->slots[i].value = NULL;
                map->count--;
                removed_cnt++;
            }
        }
    }
    pthread_rwlock_unlock(&map->rwlock);
    return removed_cnt;
}
