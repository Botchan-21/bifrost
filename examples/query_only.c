/* Path C: query-only. Ask what can be trusted on this device, then choose
 * your own render path. No layer, no shim, no behavior change. */
#include "bifrost/bifrost_sdk.h"

#include <stdio.h>
#include <stdlib.h>

static const char* class_name(BifrostEmuClass cls) {
    switch (cls) {
        case BIFROST_EMU_NATIVE: return "native";
        case BIFROST_EMU_EXACT: return "exact";
        case BIFROST_EMU_VARIANT: return "variant";
        case BIFROST_EMU_APPROX: return "approx";
        case BIFROST_EMU_STUB: return "stub";
        case BIFROST_EMU_IMPOSSIBLE: return "impossible";
    }
    return "unknown";
}

int main(void) {
    BifrostInitInfo info = { sizeof(info), BIFROST_SDK_ABI_VERSION, NULL, NULL };
    BifrostHandle h = NULL;
    BifrostResult r = bifrost_init(&info, &h);
    if (r != BIFROST_OK) {
        fprintf(stderr, "bifrost_init failed: %d\n", (int)r);
        return 1;
    }
    uint32_t count = 0;
    bifrost_enumerate_features(h, NULL, &count);
    BifrostFeatureInfo* features = (BifrostFeatureInfo*)calloc(count, sizeof(BifrostFeatureInfo));
    if (!features) return 1;
    r = bifrost_enumerate_features(h, features, &count);
    if (r != BIFROST_OK) {
        fprintf(stderr, "bifrost_enumerate_features failed: %d\n", (int)r);
        return 1;
    }
    for (uint32_t i = 0; i < count; i++) {
        printf("%-28s %-11s %s\n", features[i].feature_id, class_name(features[i].cls), features[i].note);
    }
    free(features);

    /* Governor: three player modes; render scale is advice the porter
     * applies, never something the layer claims to change alone. */
    bifrost_governor_set_mode(h, BIFROST_GOVERNOR_BALANCED);
    for (int i = 0; i < 600; i++) bifrost_governor_feed_frame(h, 8000, 0);
    for (int i = 0; i < 2400; i++) bifrost_governor_feed_frame(h, 25000, 0);
    BifrostGovernorRecommendation rec = { sizeof(rec) };
    if (bifrost_governor_get_recommendation(h, &rec) == BIFROST_OK) {
        printf("governor level=%u advised_scale=%u/1000 p95=%uus budget=%uus\n",
               rec.level, rec.porter_advised_render_scale_permille,
               rec.frame_p95_us, rec.budget_us);
    }
    bifrost_shutdown(h);
    return 0;
}
