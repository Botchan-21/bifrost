/*
 * Bifröst public SDK for porters (v1.3.0).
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
#define BIFROST_SDK_VERSION_STRING "1.3.0"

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

/* ---- Fidelity governor (1.5.0) ----
 * Three player modes, no other knobs. The governor recommends; it does
 * not and cannot change render resolution by itself. Render scale in a
 * recommendation is porter-advised (apply it via your scaler/swapchain);
 * approx/AFBC/lazy-transient fields are layer-applied for objects the
 * layer creates after the change. Feed frame times or present
 * timestamps from your loop; register a callback or poll. */
typedef enum BifrostGovernorMode {
    BIFROST_GOVERNOR_STABLE = 0,   /* "Stabil" */
    BIFROST_GOVERNOR_BALANCED = 1, /* "Seimbang" (default) */
    BIFROST_GOVERNOR_QUALITY = 2   /* "Kualitas" */
} BifrostGovernorMode;

typedef enum BifrostThermalState {
    BIFROST_THERMAL_UNKNOWN = 0,
    BIFROST_THERMAL_NOMINAL = 1,
    BIFROST_THERMAL_WARM = 2,
    BIFROST_THERMAL_HOT = 3,
    BIFROST_THERMAL_CRITICAL = 4
} BifrostThermalState;

typedef struct BifrostGovernorRecommendation {
    uint32_t size;
    BifrostGovernorMode mode;
    uint32_t level;             /* 0 = full fidelity, higher = cheaper */
    uint32_t reason;            /* 0 none, 1 overload, 2 headroom, 3 thermal, 4 mode */
    uint32_t porter_advised_render_scale_permille; /* 500..1000, porter applies */
    uint32_t layer_approx_mask; /* BIFROST_RISK-style bits: 1 bcn, 2 dualsrc, 4 fp16 */
    int layer_afbc_guard;
    int layer_lazy_transient_depth;
    uint32_t frame_p50_us;
    uint32_t frame_p95_us;
    uint32_t frame_p99_us;
    uint32_t budget_us;
    BifrostThermalState thermal;
    uint64_t sequence;
} BifrostGovernorRecommendation;

typedef void (*BifrostGovernorCallback)(void* user,
    const BifrostGovernorRecommendation* recommendation);

BIFROST_SDK_EXPORT BifrostResult bifrost_governor_set_mode(BifrostHandle h, BifrostGovernorMode mode);
BIFROST_SDK_EXPORT BifrostResult bifrost_governor_set_callback(BifrostHandle h,
    BifrostGovernorCallback callback, void* user);
BIFROST_SDK_EXPORT BifrostResult bifrost_governor_feed_frame(BifrostHandle h,
    uint32_t frame_time_us, uint64_t now_us);
BIFROST_SDK_EXPORT BifrostResult bifrost_governor_feed_present(BifrostHandle h,
    uint64_t present_timestamp_us);
BIFROST_SDK_EXPORT BifrostResult bifrost_governor_set_thermal(BifrostHandle h,
    BifrostThermalState state, uint32_t headroom_permille, uint64_t now_us);
BIFROST_SDK_EXPORT BifrostResult bifrost_governor_get_recommendation(BifrostHandle h,
    BifrostGovernorRecommendation* out);

#ifdef __cplusplus
}
#endif

#endif /* BIFROST_SDK_H_ */
