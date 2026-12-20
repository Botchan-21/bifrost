/*
 * Bifröst public SDK for porters (v1.2.0).
 *
 * This header is the stable porter-facing ABI. It deliberately does not
 * expose any internal dispatch/config structures. Query-only use (path C)
 * works without the layer or shim active: the SDK probes the system Vulkan
 * backend itself and answers from the same capability registry the layer,
 * shim, and CLI report use, so all three give the same answer.
 *
 * Thread safety: distinct handles may be used concurrently. Calls on one
 * handle must be externally synchronized. bifrost_shutdown may not race
 * other calls on the same handle.
 */
#ifndef BIFROST_SDK_H_
#define BIFROST_SDK_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BIFROST_SDK_ABI_VERSION 1u
#define BIFROST_SDK_VERSION_STRING "1.2.0"

#if defined(__GNUC__) || defined(__clang__)
#define BIFROST_SDK_EXPORT __attribute__((visibility("default")))
#else
#define BIFROST_SDK_EXPORT
#endif

typedef enum BifrostResult {
    BIFROST_OK = 0,
    BIFROST_ERROR_INVALID_ARGUMENT = 1,
    BIFROST_ERROR_ABI_MISMATCH = 2,
    BIFROST_ERROR_NO_DEVICE = 3,
    BIFROST_ERROR_FEATURE_IMPOSSIBLE = 4,
    BIFROST_ERROR_PROFILE_INVALID = 5,
    BIFROST_ERROR_BUFFER_TOO_SMALL = 6
} BifrostResult;

/* Honest emulation class. Ordering is by increasing loss; a profile states
 * the worst class it accepts per feature. */
typedef enum BifrostEmuClass {
    BIFROST_EMU_NATIVE = 0,   /* driver provides it */
    BIFROST_EMU_EXACT = 1,    /* emulated, identical results */
    BIFROST_EMU_VARIANT = 2,  /* emulated via another mechanism, same contract */
    BIFROST_EMU_APPROX = 3,   /* emulated with measurable loss */
    BIFROST_EMU_STUB = 4,     /* compat mode only; behavior dropped */
    BIFROST_EMU_IMPOSSIBLE = 5
} BifrostEmuClass;

#define BIFROST_RISK_TILE_FLUSH    (1u << 0)
#define BIFROST_RISK_LOSSY         (1u << 1)
#define BIFROST_RISK_EXTRA_MEMORY  (1u << 2)
#define BIFROST_RISK_EXTRA_THREAD  (1u << 3)
#define BIFROST_RISK_STATE_REWRITE (1u << 4)

typedef struct BifrostHandle_T* BifrostHandle;

typedef struct BifrostInitInfo {
    uint32_t size;            /* sizeof(BifrostInitInfo), for ABI growth */
    uint32_t abi_version;     /* must be BIFROST_SDK_ABI_VERSION */
    const char* profile_json; /* profile schema v1 JSON, or NULL */
    const char* cache_dir;    /* persistent cache directory, or NULL */
} BifrostInitInfo;

typedef struct BifrostFeatureInfo {
    uint32_t size;            /* sizeof(BifrostFeatureInfo) */
    const char* feature_id;   /* registry id, e.g. "timeline_semaphore" */
    BifrostEmuClass cls;      /* effective class on this device */
    uint32_t risk_flags;      /* BIFROST_RISK_* */
    const char* note;         /* one-sentence compromise/reason */
} BifrostFeatureInfo;

/* Creates a handle and probes the system Vulkan backend when available.
 * Succeeds without a device (registry answers still apply); use
 * bifrost_get_report to see whether a device was found. Returns
 * BIFROST_ERROR_ABI_MISMATCH when abi_version does not match, and
 * BIFROST_ERROR_FEATURE_IMPOSSIBLE when profile_json requires a feature
 * this device+registry cannot provide at the accepted class. */
BIFROST_SDK_EXPORT BifrostResult bifrost_init(const BifrostInitInfo* info, BifrostHandle* out);

/* Answers the effective class of one registry feature id on this device.
 * Unknown ids return BIFROST_ERROR_INVALID_ARGUMENT. */
BIFROST_SDK_EXPORT BifrostResult bifrost_query_feature(BifrostHandle h, const char* feature_id, BifrostFeatureInfo* out);

/* Enumerates all registry features. Call with out=NULL to learn the count. */
BIFROST_SDK_EXPORT BifrostResult bifrost_enumerate_features(BifrostHandle h, BifrostFeatureInfo* out, uint32_t* count);

/* Validates and applies a profile (schema v1). Rejected profiles change
 * nothing. Accepted policy is written to the shared Bifröst configuration
 * and environment so the layer/shim in this process follow it. */
BIFROST_SDK_EXPORT BifrostResult bifrost_set_policy(BifrostHandle h, const char* profile_json);

/* JSON report (same feature classes as `bifrost report`). Two-call sizing:
 * call with buf=NULL to learn *len (including NUL), then again with a
 * buffer of that size. */
BIFROST_SDK_EXPORT BifrostResult bifrost_get_report(BifrostHandle h, char* buf, size_t* len);

BIFROST_SDK_EXPORT void bifrost_shutdown(BifrostHandle h);

#ifdef __cplusplus
}
#endif

#endif /* BIFROST_SDK_H_ */
