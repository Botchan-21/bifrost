#include "../include/bifrost/bifrost.h"

#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

BifrostConfig g_bifrost_cfg;
BifrostTelemetry g_bifrost_telemetry;

static pthread_once_t g_cfg_once = PTHREAD_ONCE_INIT;
static bool g_log_stderr = false;

typedef int (*PFN_android_log_vprint)(int prio, const char* tag, const char* fmt, va_list ap);
static PFN_android_log_vprint g_android_log_vprint = NULL;

static bool env_bool(const char* name, bool def_val) {
    const char* v = getenv(name);
    if (!v || !v[0]) return def_val;
    if (strcmp(v, "1") == 0 || strcmp(v, "true") == 0 || strcmp(v, "TRUE") == 0 || strcmp(v, "on") == 0) return true;
    if (strcmp(v, "0") == 0 || strcmp(v, "false") == 0 || strcmp(v, "FALSE") == 0 || strcmp(v, "off") == 0) return false;
    return def_val;
}

static void ensure_dir_exists(const char* dir) {
    if (!dir || !dir[0]) return;
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", dir);
    for (char* p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0700);
            *p = '/';
        }
    }
    mkdir(tmp, 0700);
}

static void init_config_impl(void) {
    void* log_lib = dlopen("liblog.so", RTLD_LAZY | RTLD_LOCAL);
    if (!log_lib) log_lib = dlopen("/system/lib64/liblog.so", RTLD_LAZY | RTLD_LOCAL);
    if (log_lib) {
        g_android_log_vprint = (PFN_android_log_vprint)dlsym(log_lib, "__android_log_vprint");
    }

    g_log_stderr = env_bool("BIFROST_STDERR", false);

    memset(&g_bifrost_cfg, 0, sizeof(g_bifrost_cfg));
    g_bifrost_cfg.bcn_mode = BIFROST_BCN_HYBRID_ETC2;
    const char* mode = getenv("BIFROST_BCN_MODE");
    if (mode) {
        if (strcmp(mode, "rgba8") == 0) g_bifrost_cfg.bcn_mode = BIFROST_BCN_RGBA8_ONLY;
        else if (strcmp(mode, "cpu") == 0) g_bifrost_cfg.bcn_mode = BIFROST_BCN_CPU_FALLBACK;
        else if (strcmp(mode, "off") == 0) g_bifrost_cfg.bcn_mode = BIFROST_BCN_DISABLED;
        else g_bifrost_cfg.bcn_mode = BIFROST_BCN_HYBRID_ETC2;
    }

    g_bifrost_cfg.enable_afbc_guard           = env_bool("BIFROST_AFBC_GUARD", true);
    g_bifrost_cfg.enable_lazy_transient_depth = env_bool("BIFROST_LAZY_DEPTH", true);
    g_bifrost_cfg.enable_swapchain_fifo_fix   = env_bool("BIFROST_FIFO_FIX", true);
    g_bifrost_cfg.enable_feature_spoof        = env_bool("BIFROST_SPOOF", true);
    g_bifrost_cfg.enable_spirv_barrier_fix    = env_bool("BIFROST_SPIRV_FIX", true);
    g_bifrost_cfg.enable_spirv_fp16_opt       = env_bool("BIFROST_SPIRV_FP16", false);
    g_bifrost_cfg.force_activate_non_mali     = env_bool("BIFROST_FORCE_ENABLE", false);

    uint64_t lru_mb = BIFROST_DEFAULT_LRU_MB;
    const char* lru_env = getenv("BIFROST_LRU_MB");
    if (lru_env && atoi(lru_env) > 16) {
        lru_mb = (uint64_t)atoi(lru_env);
    }
    g_bifrost_cfg.lru_budget_bytes = lru_mb * 1024ULL * 1024ULL;

    const char* cdir = getenv("BIFROST_CACHE_DIR");
    if (cdir && cdir[0]) {
        snprintf(g_bifrost_cfg.cache_dir, sizeof(g_bifrost_cfg.cache_dir), "%s", cdir);
        ensure_dir_exists(g_bifrost_cfg.cache_dir);
    }

    const char* tpath = getenv("BIFROST_TELEMETRY_PATH");
    if (tpath && tpath[0]) {
        snprintf(g_bifrost_cfg.telemetry_path, sizeof(g_bifrost_cfg.telemetry_path), "%s", tpath);
    }
}

void bifrost_init_config_once(void) {
    pthread_once(&g_cfg_once, init_config_impl);
}

static void bifrost_vlog(int prio, const char* level, const char* fmt, va_list ap) {
    if (g_android_log_vprint) {
        va_list cp;
        va_copy(cp, ap);
        g_android_log_vprint(prio, "BifrostVK", fmt, cp);
        va_end(cp);
    }
    if (g_log_stderr) {
        fprintf(stderr, "[BifrostVK][%s] ", level);
        vfprintf(stderr, fmt, ap);
        fprintf(stderr, "\n");
    }
}

void bifrost_logi(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    bifrost_vlog(4, "INFO", fmt, ap);
    va_end(ap);
}

void bifrost_logw(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    bifrost_vlog(5, "WARN", fmt, ap);
    va_end(ap);
}

void bifrost_loge(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    bifrost_vlog(6, "ERR", fmt, ap);
    va_end(ap);
}

void bifrost_export_telemetry(const BifrostDeviceDispatch* dev) {
    if (!g_bifrost_cfg.telemetry_path[0]) return;
    FILE* f = fopen(g_bifrost_cfg.telemetry_path, "wb");
    if (!f) return;

    const char* mode_str = "hybrid-etc2";
    if (g_bifrost_cfg.bcn_mode == BIFROST_BCN_RGBA8_ONLY) mode_str = "rgba8-only";
    else if (g_bifrost_cfg.bcn_mode == BIFROST_BCN_CPU_FALLBACK) mode_str = "cpu-fallback";
    else if (g_bifrost_cfg.bcn_mode == BIFROST_BCN_DISABLED) mode_str = "disabled";

    fprintf(f, "{\n");
    fprintf(f, "  \"bridge\": \"Bifrost\",\n");
    fprintf(f, "  \"version\": \"%s\",\n", BIFROST_VERSION_STRING);
    if (dev) {
        fprintf(f, "  \"gpu_name\": \"%s\",\n", dev->device_name);
        fprintf(f, "  \"vendor_id\": \"0x%04x\",\n", dev->vendor_id);
        fprintf(f, "  \"device_id\": \"0x%08x\",\n", dev->device_id);
        fprintf(f, "  \"stock_api_version\": \"%u.%u.%u\",\n",
            VK_VERSION_MAJOR(dev->api_version),
            VK_VERSION_MINOR(dev->api_version),
            VK_VERSION_PATCH(dev->api_version));
        fprintf(f, "  \"is_mali_active\": %s,\n", dev->is_mali ? "true" : "false");
    }
    fprintf(f, "  \"bcn_mode\": \"%s\",\n", mode_str);
    fprintf(f, "  \"lru_budget_bytes\": %llu,\n", (unsigned long long)g_bifrost_cfg.lru_budget_bytes);
    fprintf(f, "  \"counters\": {\n");
    fprintf(f, "    \"bcn_images_created\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.bcn_images_created));
    fprintf(f, "    \"bcn_blocks_transcoded_etc2\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.bcn_blocks_transcoded_etc2));
    fprintf(f, "    \"bcn_blocks_decoded_rgba8\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.bcn_blocks_decoded_rgba8));
    fprintf(f, "    \"bcn_disk_cache_hits\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.bcn_disk_cache_hits));
    fprintf(f, "    \"bcn_disk_cache_misses\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.bcn_disk_cache_misses));
    fprintf(f, "    \"bcn_vram_saved_bytes\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.bcn_vram_saved_bytes));
    fprintf(f, "    \"bcn_lru_current_bytes\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.bcn_lru_current_bytes));
    fprintf(f, "    \"bcn_lru_evictions\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.bcn_lru_evictions));
    fprintf(f, "    \"afbc_format_list_injected\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.afbc_format_list_injected));
    fprintf(f, "    \"afbc_storage_bit_stripped\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.afbc_storage_bit_stripped));
    fprintf(f, "    \"transient_lazy_depth_bound\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.transient_lazy_depth_bound));
    fprintf(f, "    \"swapchain_fifo_enforced\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.swapchain_fifo_enforced));
    fprintf(f, "    \"pipelines_wireframe_sanitized\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.pipelines_wireframe_sanitized));
    fprintf(f, "    \"pipelines_dualsrc_sanitized\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.pipelines_dualsrc_sanitized));
    fprintf(f, "    \"pipelines_logicop_sanitized\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.pipelines_logicop_sanitized));
    fprintf(f, "    \"spirv_modules_inspected\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.spirv_modules_inspected));
    fprintf(f, "    \"spirv_barriers_injected\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.spirv_barriers_injected));
    fprintf(f, "    \"spirv_fp16_decorations_added\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.spirv_fp16_decorations_added));
    fprintf(f, "    \"spirv_cache_hits\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.spirv_cache_hits));
    fprintf(f, "    \"sync2_barriers_translated\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.sync2_barriers_translated));
    fprintf(f, "    \"copy2_commands_translated\": %llu\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.copy2_commands_translated));
    fprintf(f, "  }\n");
    fprintf(f, "}\n");
    fclose(f);
}
