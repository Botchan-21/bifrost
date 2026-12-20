/*
 * Bifröst fidelity governor core (1.5.0): pure C11 host-testable policy
 * engine behind the SDK governor callback.
 *
 * Honesty boundary, stated once and enforced by the types below:
 * the layer cannot change a game's render resolution by itself. Render
 * scale is therefore a *porter-advised* value: the governor recommends,
 * the porter/manager applies it (swapchain recreation, dynamic
 * resolution, internal scaler). What the layer itself controls for
 * objects created after a recommendation -- the approx-feature allowance
 * for new pipelines/images, the AFBC guard for new images, and lazy
 * transient depth for new allocations -- is reported separately as
 * *layer-applied*. Nothing here claims an effect the layer cannot cause.
 *
 * Player modes are exactly three: Stabil (stable), Seimbang (balanced),
 * Kualitas (quality). There are no other knobs in the public contract.
 *
 * The engine is deterministic: it never reads a clock. Frame times,
 * present timestamps, and thermal/headroom signals are injected by the
 * caller, so host tests replay exact traces and fuzz seeds.
 */
#ifndef BIFROST_GOVERNOR_H_
#define BIFROST_GOVERNOR_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum BifrostGovernorMode {
    BIFROST_GOVERNOR_STABLE = 0,   /* "Stabil": hold a steady frame budget */
    BIFROST_GOVERNOR_BALANCED = 1, /* "Seimbang": adaptive default */
    BIFROST_GOVERNOR_QUALITY = 2   /* "Kualitas": fidelity first, drops accepted */
} BifrostGovernorMode;

typedef enum BifrostThermalState {
    BIFROST_THERMAL_UNKNOWN = 0, /* no signal injected; treated as nominal */
    BIFROST_THERMAL_NOMINAL = 1,
    BIFROST_THERMAL_WARM = 2,
    BIFROST_THERMAL_HOT = 3,
    BIFROST_THERMAL_CRITICAL = 4
} BifrostThermalState;

typedef enum BifrostGovernorReason {
    BIFROST_GOVERNOR_REASON_NONE = 0,
    BIFROST_GOVERNOR_REASON_OVERLOAD,  /* p95 above budget: step down */
    BIFROST_GOVERNOR_REASON_HEADROOM,  /* sustained p95 below budget: step up */
    BIFROST_GOVERNOR_REASON_THERMAL,   /* thermal cap forced the level */
    BIFROST_GOVERNOR_REASON_MODE       /* player/porter changed the mode */
} BifrostGovernorReason;

/* Approx allowance bits; values match BIFROST_APPROX_* in bifrost.h. */
#define BIFROST_GOVERNOR_APPROX_BCN     (1u << 0)
#define BIFROST_GOVERNOR_APPROX_DUALSRC (1u << 1)
#define BIFROST_GOVERNOR_APPROX_FP16    (1u << 2)

typedef struct BifrostGovernorConfig {
    uint32_t size;              /* sizeof(BifrostGovernorConfig) */
    BifrostGovernorMode mode;
    uint32_t target_fps;        /* 0 = mode default (30 stable, 60 else) */
} BifrostGovernorConfig;

typedef struct BifrostGovernorRecommendation {
    uint32_t size;              /* sizeof(BifrostGovernorRecommendation) */
    BifrostGovernorMode mode;
    uint32_t level;             /* 0 = full fidelity, higher = cheaper */
    BifrostGovernorReason reason;
    /* Porter-advised: only the porter/manager can apply render scale. */
    uint32_t porter_advised_render_scale_permille; /* 500..1000 */
    /* Layer-applied for objects created after this recommendation. */
    uint32_t layer_approx_mask; /* BIFROST_GOVERNOR_APPROX_* */
    bool layer_afbc_guard;
    bool layer_lazy_transient_depth;
    /* Evidence the decision was made from (microseconds). */
    uint32_t frame_p50_us;
    uint32_t frame_p95_us;
    uint32_t frame_p99_us;
    uint32_t budget_us;
    BifrostThermalState thermal;
    uint64_t sequence;          /* increments on every issued change */
} BifrostGovernorRecommendation;

typedef struct BifrostGovernorStats {
    uint64_t frames_fed;
    uint64_t evaluations;
    uint64_t recommendations_issued;
    uint64_t level_switches;
    uint64_t oscillation_guard_trips;
    uint64_t thermal_caps_applied;
} BifrostGovernorStats;

typedef struct BifrostGovernor BifrostGovernor;

BifrostGovernor* bifrost_governor_create(const BifrostGovernorConfig* config);
void bifrost_governor_destroy(BifrostGovernor* gov);

/* Player/porter mode switch. Recomputes budget/floor immediately and
 * issues a fresh recommendation (reason MODE) on the next poll. */
bool bifrost_governor_set_mode(BifrostGovernor* gov, BifrostGovernorMode mode);
BifrostGovernorMode bifrost_governor_mode(const BifrostGovernor* gov);

/* Feed one measured frame time. now_us is a monotonic timestamp; pass 0
 * to synthesize time from cumulative frame times (deterministic tests).
 * Returns true when a new recommendation was issued by this frame. */
bool bifrost_governor_feed_frame(BifrostGovernor* gov, uint32_t frame_time_us, uint64_t now_us);
/* Feed a present timestamp; frame time is the delta from the previous
 * present. The first present only arms the clock. */
bool bifrost_governor_feed_present(BifrostGovernor* gov, uint64_t present_timestamp_us);

/* Inject a thermal/headroom signal. headroom_permille is the caller's
 * estimate of remaining sustained-performance headroom (0..1000), or
 * UINT32_MAX when unknown. Thermal caps apply immediately, bypassing
 * the normal cooldown, because heat does not wait for hysteresis. */
bool bifrost_governor_set_thermal(BifrostGovernor* gov, BifrostThermalState state,
                                  uint32_t headroom_permille, uint64_t now_us);

/* Current recommendation. Returns true when it changed since the last
 * poll (or on first poll); out is always filled when non-NULL. */
bool bifrost_governor_poll(BifrostGovernor* gov, BifrostGovernorRecommendation* out);
void bifrost_governor_stats(const BifrostGovernor* gov, BifrostGovernorStats* out);
/* Percentiles of the current ring window; 0 when no samples yet. */
void bifrost_governor_percentiles(const BifrostGovernor* gov,
                                  uint32_t* p50_us, uint32_t* p95_us, uint32_t* p99_us);

#ifdef __cplusplus
}
#endif

#endif /* BIFROST_GOVERNOR_H_ */
