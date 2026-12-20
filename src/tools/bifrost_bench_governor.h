/* Governor + benchmark device gate (1.5.0), included by bifrost_bench.c.
 *
 * Runs the policy core on the device CPU against deterministic traces
 * (step load, thermal cap, recovery) and prints the benchmark protocol
 * plan. It does NOT measure a game workload: benchmark medians come
 * from 3 conditions x 5 measured runs of a real workload fed to
 * `bifrost bench-protocol --input`. Until those runs exist on physical
 * Mali hardware, governor benchmark/thermal claims stay device-unproven.
 * NOT run in host CI. */
static int run_governor_test(void) {
    BifrostGovernorConfig cfg = { sizeof(cfg), BIFROST_GOVERNOR_BALANCED, 0 };
    BifrostGovernor* gov = bifrost_gov_create(&cfg);
    if (!gov) return 1;
    for (int i = 0; i < 600; i++) bifrost_gov_feed_frame(gov, 8000, 0);
    BifrostGovernorRecommendation r;
    bifrost_gov_poll(gov, &r);
    bool comfortable_full = r.level == 0;
    for (int i = 0; i < 2400; i++) bifrost_gov_feed_frame(gov, 25000, 0);
    bifrost_gov_poll(gov, &r);
    bool step_down_floor = r.level == 4 &&
        r.porter_advised_render_scale_permille == 600;
    bifrost_gov_set_thermal(gov, BIFROST_THERMAL_CRITICAL, 50, 0);
    bifrost_gov_poll(gov, &r);
    bool thermal_cap = r.level == 5;
    bifrost_gov_set_thermal(gov, BIFROST_THERMAL_NOMINAL, 900, 0);
    for (int i = 0; i < 3600; i++) bifrost_gov_feed_frame(gov, 5000, 0);
    bifrost_gov_poll(gov, &r);
    bool recovery = r.level < 5;
    BifrostGovernorStats st;
    bifrost_gov_stats(gov, &st);
    bool bounded_switches = st.level_switches <= 12;
    bifrost_gov_destroy(gov);
    bool ok = comfortable_full && step_down_floor && thermal_cap &&
              recovery && bounded_switches;
    printf("{\"kind\":\"bifrost-governor-device-test\",\"ok\":%s,"
           "\"checks\":{\"comfortable_full\":%s,\"step_down_floor\":%s,"
           "\"thermal_cap\":%s,\"recovery\":%s,\"bounded_switches\":%s},"
           "\"benchmark\":{\"conditions\":[\"stock\",\"bifrost_honest\","
           "\"bifrost_governor_balanced\"],\"runs_required_per_condition\":5,"
           "\"status\":\"device_unproven_until_workload_runs\"}}\n",
           ok ? "true" : "false",
           comfortable_full ? "true" : "false",
           step_down_floor ? "true" : "false",
           thermal_cap ? "true" : "false",
           recovery ? "true" : "false",
           bounded_switches ? "true" : "false");
    return ok ? 0 : 1;
}
