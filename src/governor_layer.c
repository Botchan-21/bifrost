/* Governor layer integration (1.5.0): feeds present timestamps from the
 * intercepted vkQueuePresentKHR into the policy core and applies the
 * layer-controlled part of each recommendation to the shared config.
 *
 * Only layer-applied toggles land here (approx allowance, AFBC guard,
 * lazy transient depth) and only for objects created after the change.
 * The porter-advised render scale is NOT applied by the layer -- it
 * cannot be; porters receive it through the SDK callback. When the SDK
 * and the layer run in one process they each own a governor instance
 * fed by the same present cadence; the env mode keeps them in agreement.
 *
 * Disabled by default: BIFROST_GOVERNOR=stable|balanced|quality enables.
 */
#include "../include/bifrost/bifrost.h"

#include <pthread.h>
#include <time.h>

static pthread_mutex_t g_gov_lock = PTHREAD_MUTEX_INITIALIZER;
static BifrostGovernor* g_gov = NULL;
static BifrostGovernorStats g_last_stats;

static uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static void apply_recommendation(const BifrostGovernorRecommendation* r) {
    g_bifrost_cfg.allow_approx_mask = r->layer_approx_mask;
    g_bifrost_cfg.enable_afbc_guard = r->layer_afbc_guard;
    g_bifrost_cfg.enable_lazy_transient_depth = r->layer_lazy_transient_depth;
}

static void mirror_telemetry(void) {
    BifrostGovernorStats st;
    bifrost_gov_stats(g_gov, &st);
    atomic_fetch_add(&g_bifrost_telemetry.governor_recommendations_issued,
                     st.recommendations_issued - g_last_stats.recommendations_issued);
    atomic_fetch_add(&g_bifrost_telemetry.governor_level_switches,
                     st.level_switches - g_last_stats.level_switches);
    atomic_fetch_add(&g_bifrost_telemetry.governor_oscillation_guard_trips,
                     st.oscillation_guard_trips - g_last_stats.oscillation_guard_trips);
    g_last_stats = st;
}

static bool ensure_governor(void) {
    bifrost_init_config_once();
    if (!g_bifrost_cfg.enable_governor) return false;
    if (!g_gov) {
        BifrostGovernorConfig cfg = { sizeof(cfg), g_bifrost_cfg.governor_mode, 0 };
        g_gov = bifrost_gov_create(&cfg);
        if (!g_gov) return false;
        bifrost_gov_stats(g_gov, &g_last_stats);
        BifrostGovernorRecommendation r;
        bifrost_gov_poll(g_gov, &r); /* consume the initial issue */
    }
    return true;
}

void bifrost_governor_layer_feed_present(void) {
    pthread_mutex_lock(&g_gov_lock);
    if (ensure_governor()) {
        bifrost_gov_feed_present(g_gov, now_us());
        BifrostGovernorRecommendation r;
        if (bifrost_gov_poll(g_gov, &r)) apply_recommendation(&r);
        mirror_telemetry();
    }
    pthread_mutex_unlock(&g_gov_lock);
}

void bifrost_governor_layer_feed_submit(void) {
    /* Submits are not frames: counting them as frame times would lie.
     * The hook exists so submit cadence can arm the present clock on
     * ports that present through a path the layer does not intercept;
     * it deliberately feeds no sample. */
    pthread_mutex_lock(&g_gov_lock);
    (void)ensure_governor();
    pthread_mutex_unlock(&g_gov_lock);
}
