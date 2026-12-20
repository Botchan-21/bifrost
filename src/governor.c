/* Fidelity governor policy engine (1.5.0). See governor.h for the
 * honesty boundary: render scale is porter-advised, approx/AFBC/lazy
 * toggles are layer-applied for newly created objects only.
 *
 * Anti-oscillation design (proven by deterministic trace/fuzz tests):
 *  - decisions use window p95, never a single frame;
 *  - overload and headroom thresholds are separated by a wide dead band
 *    (step down above ~1.05x budget, step up only below 0.70x budget);
 *  - one level per decision, with a cooldown after every switch;
 *  - stepping up needs several consecutive headroom evaluations;
 *  - a direction reversal inside the guard window trips the oscillation
 *    guard: cooldown doubles (bounded) and the trip is counted;
 *  - switches are rate-limited per rolling minute; beyond the limit the
 *    level locks for a while instead of flapping.
 * Thermal caps are the one deliberate exception: they apply immediately.
 */
#include "../include/bifrost/governor.h"

#include <stdlib.h>
#include <string.h>

#define GOV_RING_CAPACITY 240u
#define GOV_MIN_SAMPLES 60u
#define GOV_EVAL_EVERY_FRAMES 30u
#define GOV_LEVEL_COUNT 6u
#define GOV_SWITCH_HISTORY 16u
#define GOV_MAX_SWITCHES_PER_MINUTE 6u

static const uint32_t kScalePermille[GOV_LEVEL_COUNT] = {
    1000u, 900u, 800u, 700u, 600u, 500u
};

struct BifrostGovernor {
    BifrostGovernorMode mode;
    uint32_t target_fps;
    uint32_t budget_us;

    uint32_t ring[GOV_RING_CAPACITY];
    uint32_t ring_count;
    uint32_t ring_head;
    uint32_t frames_since_eval;

    uint32_t level;          /* current fidelity level, 0 = full */
    uint32_t thermal_cap_level; /* minimum level imposed by heat */
    BifrostThermalState thermal;
    uint32_t headroom_permille;

    uint64_t now_us;         /* last injected/synthesized timestamp */
    uint64_t last_present_us;
    uint64_t cooldown_until_us;
    uint32_t cooldown_scale; /* guard multiplier, 1..8 */
    int last_direction;      /* -1 down (cheaper), +1 up, 0 none */
    uint64_t last_switch_us;
    uint32_t headroom_streak;
    uint64_t switch_times[GOV_SWITCH_HISTORY];
    uint32_t switch_time_count;
    uint64_t locked_until_us;

    bool recommendation_dirty;
    BifrostGovernorRecommendation current;
    BifrostGovernorStats stats;
};

static uint32_t mode_default_fps(BifrostGovernorMode mode) {
    return mode == BIFROST_GOVERNOR_STABLE ? 30u : 60u;
}

/* Cheapest level each mode may reach. Quality refuses deep cuts: a
 * player who picked Kualitas accepts frame drops before blur. */
static uint32_t mode_max_level(BifrostGovernorMode mode) {
    switch (mode) {
        case BIFROST_GOVERNOR_STABLE: return 5u;   /* down to 0.50x */
        case BIFROST_GOVERNOR_BALANCED: return 4u; /* down to 0.60x */
        case BIFROST_GOVERNOR_QUALITY: return 2u;  /* down to 0.80x */
    }
    return 4u;
}

/* Overload threshold as permille of budget. Quality tolerates more
 * overload before stepping down. */
static uint32_t mode_overload_permille(BifrostGovernorMode mode) {
    return mode == BIFROST_GOVERNOR_QUALITY ? 1250u : 1050u;
}

static uint32_t thermal_cap(BifrostThermalState state, uint32_t headroom_permille) {
    uint32_t cap = 0;
    switch (state) {
        case BIFROST_THERMAL_WARM: cap = 1u; break;     /* <= 0.90x */
        case BIFROST_THERMAL_HOT: cap = 3u; break;      /* <= 0.70x */
        case BIFROST_THERMAL_CRITICAL: cap = 5u; break; /* <= 0.50x */
        default: cap = 0u; break;
    }
    /* A caller-reported headroom collapse caps even without a thermal
     * state label; unknown headroom (UINT32_MAX) never caps. */
    if (headroom_permille != UINT32_MAX) {
        if (headroom_permille < 150u && cap < 3u) cap = 3u;
        else if (headroom_permille < 350u && cap < 1u) cap = 1u;
    }
    return cap;
}

static void fill_recommendation(BifrostGovernor* gov, BifrostGovernorReason reason) {
    BifrostGovernorRecommendation* r = &gov->current;
    memset(r, 0, sizeof(*r));
    r->size = (uint32_t)sizeof(*r);
    r->mode = gov->mode;
    r->level = gov->level;
    r->reason = reason;
    r->porter_advised_render_scale_permille = kScalePermille[gov->level];
    /* Layer-applied policy per level. AFBC guard and lazy transient
     * depth stay on at every level: they save bandwidth/memory without
     * a quality tradeoff the governor needs to bargain with. Approx
     * allowance widens only when the frame budget is being missed. */
    r->layer_afbc_guard = true;
    r->layer_lazy_transient_depth = true;
    if (gov->level == 0u) {
        r->layer_approx_mask = BIFROST_GOVERNOR_APPROX_BCN;
    } else if (gov->level <= 2u) {
        r->layer_approx_mask = BIFROST_GOVERNOR_APPROX_BCN |
                               BIFROST_GOVERNOR_APPROX_DUALSRC;
    } else {
        r->layer_approx_mask = BIFROST_GOVERNOR_APPROX_BCN |
                               BIFROST_GOVERNOR_APPROX_DUALSRC |
                               BIFROST_GOVERNOR_APPROX_FP16;
    }
    bifrost_governor_percentiles(gov, &r->frame_p50_us, &r->frame_p95_us, &r->frame_p99_us);
    r->budget_us = gov->budget_us;
    r->thermal = gov->thermal;
    r->sequence = gov->stats.recommendations_issued;
}

static void issue(BifrostGovernor* gov, BifrostGovernorReason reason) {
    gov->stats.recommendations_issued++;
    fill_recommendation(gov, reason);
    gov->recommendation_dirty = true;
}

static uint32_t switches_in_last_minute(const BifrostGovernor* gov) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < gov->switch_time_count && i < GOV_SWITCH_HISTORY; i++) {
        if (gov->now_us >= gov->switch_times[i] &&
            gov->now_us - gov->switch_times[i] < 60000000ull) n++;
    }
    return n;
}

/* Move to new_level. Returns false when the rate limiter locks the
 * level (thermal-forced moves bypass the limiter: heat wins). */
static bool switch_level(BifrostGovernor* gov, uint32_t new_level,
                         BifrostGovernorReason reason, bool thermal_forced) {
    if (new_level == gov->level) return false;
    if (!thermal_forced) {
        if (gov->now_us < gov->locked_until_us) return false;
        if (switches_in_last_minute(gov) >= GOV_MAX_SWITCHES_PER_MINUTE) {
            gov->locked_until_us = gov->now_us + 15000000ull; /* lock 15 s */
            gov->stats.oscillation_guard_trips++;
            return false;
        }
    }
    int direction = new_level > gov->level ? -1 : 1;
    if (!thermal_forced && gov->last_direction != 0 && direction != gov->last_direction &&
        gov->now_us >= gov->last_switch_us &&
        gov->now_us - gov->last_switch_us < 10000000ull) {
        /* Reversal within 10 s: the load estimate is flapping. Back off
         * exponentially instead of chasing it. */
        gov->stats.oscillation_guard_trips++;
        if (gov->cooldown_scale < 8u) gov->cooldown_scale *= 2u;
    } else if (gov->cooldown_scale > 1u) {
        gov->cooldown_scale /= 2u;
    }
    gov->level = new_level;
    gov->last_direction = direction;
    gov->last_switch_us = gov->now_us;
    gov->headroom_streak = 0;
    gov->stats.level_switches++;
    if (gov->switch_time_count < GOV_SWITCH_HISTORY) {
        gov->switch_times[gov->switch_time_count++] = gov->now_us;
    } else {
        memmove(gov->switch_times, gov->switch_times + 1,
                sizeof(gov->switch_times) - sizeof(gov->switch_times[0]));
        gov->switch_times[GOV_SWITCH_HISTORY - 1u] = gov->now_us;
    }
    uint64_t cooldown = (direction < 0 ? 2000000ull : 5000000ull) * gov->cooldown_scale;
    gov->cooldown_until_us = gov->now_us + cooldown;
    issue(gov, reason);
    return true;
}

static void evaluate(BifrostGovernor* gov) {
    gov->stats.evaluations++;
    if (gov->ring_count < GOV_MIN_SAMPLES) return;
    uint32_t p95 = 0;
    bifrost_governor_percentiles(gov, NULL, &p95, NULL);
    if (gov->now_us < gov->cooldown_until_us) return;

    uint32_t max_level = mode_max_level(gov->mode);
    uint64_t overload_at = (uint64_t)gov->budget_us * mode_overload_permille(gov->mode) / 1000u;
    uint64_t headroom_at = (uint64_t)gov->budget_us * 700u / 1000u;

    if ((uint64_t)p95 > overload_at) {
        gov->headroom_streak = 0;
        if (gov->level < max_level) {
            switch_level(gov, gov->level + 1u, BIFROST_GOVERNOR_REASON_OVERLOAD, false);
        }
    } else if ((uint64_t)p95 < headroom_at) {
        /* Step up only on sustained headroom, and never above the
         * thermal cap. Quality recovers faster (2 evaluations). */
        uint32_t needed = gov->mode == BIFROST_GOVERNOR_QUALITY ? 2u : 3u;
        if (++gov->headroom_streak >= needed && gov->level > gov->thermal_cap_level) {
            switch_level(gov, gov->level - 1u, BIFROST_GOVERNOR_REASON_HEADROOM, false);
        }
    } else {
        gov->headroom_streak = 0; /* dead band: hold */
    }
}

BifrostGovernor* bifrost_governor_create(const BifrostGovernorConfig* config) {
    BifrostGovernor* gov = (BifrostGovernor*)calloc(1, sizeof(*gov));
    if (!gov) return NULL;
    gov->mode = BIFROST_GOVERNOR_BALANCED;
    gov->thermal = BIFROST_THERMAL_UNKNOWN;
    gov->headroom_permille = UINT32_MAX;
    gov->cooldown_scale = 1u;
    uint32_t fps = 0;
    if (config) {
        if (config->mode >= BIFROST_GOVERNOR_STABLE && config->mode <= BIFROST_GOVERNOR_QUALITY)
            gov->mode = config->mode;
        fps = config->target_fps;
    }
    gov->target_fps = fps ? fps : mode_default_fps(gov->mode);
    gov->budget_us = 1000000u / gov->target_fps;
    issue(gov, BIFROST_GOVERNOR_REASON_NONE);
    return gov;
}

void bifrost_governor_destroy(BifrostGovernor* gov) { free(gov); }

bool bifrost_governor_set_mode(BifrostGovernor* gov, BifrostGovernorMode mode) {
    if (!gov || mode < BIFROST_GOVERNOR_STABLE || mode > BIFROST_GOVERNOR_QUALITY) return false;
    if (mode == gov->mode) return true;
    gov->mode = mode;
    gov->target_fps = mode_default_fps(mode);
    gov->budget_us = 1000000u / gov->target_fps;
    gov->headroom_streak = 0;
    /* Clamp into the new mode's floor; a mode change is a player
     * decision, not oscillation, so it bypasses guard/cooldown. */
    uint32_t max_level = mode_max_level(mode);
    uint32_t target = gov->level > max_level ? max_level : gov->level;
    if (target < gov->thermal_cap_level) target = gov->thermal_cap_level;
    if (target != gov->level) {
        gov->level = target;
        gov->stats.level_switches++;
    }
    gov->cooldown_until_us = gov->now_us + 1000000ull;
    issue(gov, BIFROST_GOVERNOR_REASON_MODE);
    return true;
}

BifrostGovernorMode bifrost_governor_mode(const BifrostGovernor* gov) {
    return gov ? gov->mode : BIFROST_GOVERNOR_BALANCED;
}

bool bifrost_governor_feed_frame(BifrostGovernor* gov, uint32_t frame_time_us, uint64_t now_us) {
    if (!gov || frame_time_us == 0u) return false;
    /* Clamp absurd samples (loading hitch, debugger pause) so one stall
     * cannot poison the window; the clamp is 4x budget. */
    uint32_t cap = gov->budget_us * 4u;
    uint32_t sample = frame_time_us > cap ? cap : frame_time_us;
    gov->ring[gov->ring_head] = sample;
    gov->ring_head = (gov->ring_head + 1u) % GOV_RING_CAPACITY;
    if (gov->ring_count < GOV_RING_CAPACITY) gov->ring_count++;
    gov->stats.frames_fed++;
    gov->now_us = now_us ? now_us : gov->now_us + frame_time_us;
    if (++gov->frames_since_eval >= GOV_EVAL_EVERY_FRAMES) {
        gov->frames_since_eval = 0;
        uint64_t before = gov->stats.recommendations_issued;
        evaluate(gov);
        return gov->stats.recommendations_issued != before;
    }
    return false;
}

bool bifrost_governor_feed_present(BifrostGovernor* gov, uint64_t present_timestamp_us) {
    if (!gov || present_timestamp_us == 0u) return false;
    if (gov->last_present_us == 0u) {
        gov->last_present_us = present_timestamp_us;
        gov->now_us = present_timestamp_us;
        return false;
    }
    if (present_timestamp_us <= gov->last_present_us) return false;
    uint64_t delta = present_timestamp_us - gov->last_present_us;
    gov->last_present_us = present_timestamp_us;
    if (delta > 1000000ull) { /* >1 s gap: resync, do not count as a frame */
        gov->now_us = present_timestamp_us;
        return false;
    }
    return bifrost_governor_feed_frame(gov, (uint32_t)delta, present_timestamp_us);
}

bool bifrost_governor_set_thermal(BifrostGovernor* gov, BifrostThermalState state,
                                  uint32_t headroom_permille, uint64_t now_us) {
    if (!gov || state < BIFROST_THERMAL_UNKNOWN || state > BIFROST_THERMAL_CRITICAL) return false;
    if (now_us) gov->now_us = now_us;
    gov->thermal = state;
    gov->headroom_permille = headroom_permille;
    uint32_t cap = thermal_cap(state, headroom_permille);
    bool changed = cap != gov->thermal_cap_level;
    gov->thermal_cap_level = cap;
    if (gov->level < cap) {
        gov->stats.thermal_caps_applied++;
        return switch_level(gov, cap, BIFROST_GOVERNOR_REASON_THERMAL, true);
    }
    if (changed && cap == 0u) {
        /* Heat cleared: allow recovery through the normal headroom path
         * instead of snapping back instantly. */
        gov->cooldown_until_us = gov->now_us + 2000000ull;
        gov->headroom_streak = 0;
    }
    return false;
}

bool bifrost_governor_poll(BifrostGovernor* gov, BifrostGovernorRecommendation* out) {
    if (!gov) return false;
    if (out) *out = gov->current;
    bool changed = gov->recommendation_dirty;
    gov->recommendation_dirty = false;
    return changed;
}

void bifrost_governor_stats(const BifrostGovernor* gov, BifrostGovernorStats* out) {
    if (!gov || !out) return;
    *out = gov->stats;
}

static int cmp_u32(const void* a, const void* b) {
    uint32_t x = *(const uint32_t*)a, y = *(const uint32_t*)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

void bifrost_governor_percentiles(const BifrostGovernor* gov,
                                  uint32_t* p50_us, uint32_t* p95_us, uint32_t* p99_us) {
    if (p50_us) *p50_us = 0;
    if (p95_us) *p95_us = 0;
    if (p99_us) *p99_us = 0;
    if (!gov || gov->ring_count == 0u) return;
    uint32_t sorted[GOV_RING_CAPACITY];
    memcpy(sorted, gov->ring, gov->ring_count * sizeof(uint32_t));
    qsort(sorted, gov->ring_count, sizeof(uint32_t), cmp_u32);
    /* Nearest-rank percentiles. */
    if (p50_us) *p50_us = sorted[(50u * gov->ring_count + 99u) / 100u - 1u];
    if (p95_us) *p95_us = sorted[(95u * gov->ring_count + 99u) / 100u - 1u];
    if (p99_us) *p99_us = sorted[(99u * gov->ring_count + 99u) / 100u - 1u];
}
