#include "../include/bifrost/bifrost.h"

#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

BifrostConfig g_bifrost_cfg;
BifrostTelemetry g_bifrost_telemetry;

static pthread_once_t g_cfg_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_telemetry_io_lock = PTHREAD_MUTEX_INITIALIZER;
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

    g_bifrost_cfg.enable_bc6h_rgb9e5          = env_bool("BIFROST_BC6H_RGB9E5", true);
    g_bifrost_cfg.enable_bc6h_ldr_fallback    = env_bool("BIFROST_BC6H_LDR", false);
    g_bifrost_cfg.enable_afbc_guard           = env_bool("BIFROST_AFBC_GUARD", true);
    g_bifrost_cfg.enable_afbc_strip_storage   = env_bool("BIFROST_AFBC_STRIP_STORAGE", true);
    g_bifrost_cfg.enable_lazy_transient_depth = env_bool("BIFROST_LAZY_DEPTH", true);
    g_bifrost_cfg.enable_swapchain_fifo_fix   = env_bool("BIFROST_FIFO_FIX", true);
    {
        const char* spoof = getenv("BIFROST_SPOOF");
        if (!spoof || !spoof[0] || strcmp(spoof, "honest") == 0) {
            g_bifrost_cfg.spoof_mode = BIFROST_SPOOF_HONEST;
        } else if (strcmp(spoof, "compat") == 0 || strcmp(spoof, "1") == 0 ||
                   strcmp(spoof, "true") == 0 || strcmp(spoof, "on") == 0) {
            g_bifrost_cfg.spoof_mode = BIFROST_SPOOF_COMPAT;
        } else if (strcmp(spoof, "off") == 0 || strcmp(spoof, "0") == 0 ||
                   strcmp(spoof, "false") == 0) {
            g_bifrost_cfg.spoof_mode = BIFROST_SPOOF_OFF;
        } else {
            g_bifrost_cfg.spoof_mode = BIFROST_SPOOF_HONEST;
        }
        g_bifrost_cfg.enable_feature_spoof = g_bifrost_cfg.spoof_mode != BIFROST_SPOOF_OFF;
    }
    {
        const char* approx = getenv("BIFROST_ALLOW_APPROX");
        if (!approx || !approx[0]) {
            g_bifrost_cfg.allow_approx_mask = BIFROST_APPROX_BCN | BIFROST_APPROX_DUALSRC;
        } else if (strcmp(approx, "all") == 0) {
            g_bifrost_cfg.allow_approx_mask = BIFROST_APPROX_BCN | BIFROST_APPROX_DUALSRC | BIFROST_APPROX_FP16;
        } else if (strcmp(approx, "none") == 0) {
            g_bifrost_cfg.allow_approx_mask = 0;
        } else {
            uint32_t mask = 0;
            if (strstr(approx, "bcn")) mask |= BIFROST_APPROX_BCN;
            if (strstr(approx, "dualsrc")) mask |= BIFROST_APPROX_DUALSRC;
            if (strstr(approx, "fp16")) mask |= BIFROST_APPROX_FP16;
            g_bifrost_cfg.allow_approx_mask = mask;
        }
    }
    g_bifrost_cfg.enable_spirv_barrier_fix    = env_bool("BIFROST_SPIRV_FIX", true);
    g_bifrost_cfg.enable_spirv_fp16_opt       = env_bool("BIFROST_SPIRV_FP16", false);
    g_bifrost_cfg.force_activate_non_mali     = env_bool("BIFROST_FORCE_ENABLE", false);

    g_bifrost_cfg.swapchain_blit_rp_mode = BIFROST_BLIT_RP_AUTO;
    const char* blit_rp = getenv("BIFROST_SWAPCHAIN_BLIT_RP");
    if (blit_rp && blit_rp[0]) {
        if (strcmp(blit_rp, "off") == 0 || strcmp(blit_rp, "0") == 0) {
            g_bifrost_cfg.swapchain_blit_rp_mode = BIFROST_BLIT_RP_OFF;
        } else if (strcmp(blit_rp, "on") == 0 || strcmp(blit_rp, "1") == 0) {
            g_bifrost_cfg.swapchain_blit_rp_mode = BIFROST_BLIT_RP_ON;
        }
    }

    uint64_t lru_mb = BIFROST_DEFAULT_LRU_MB;
    const char* lru_env = getenv("BIFROST_LRU_MB");
    if (lru_env && atoi(lru_env) >= 16) {
        lru_mb = (uint64_t)atoi(lru_env);
    }
    g_bifrost_cfg.lru_budget_bytes = lru_mb * 1024ULL * 1024ULL;

    uint64_t disk_mb = BIFROST_DEFAULT_DISK_MB;
    const char* disk_env = getenv("BIFROST_DISK_CACHE_MB");
    if (disk_env && atoi(disk_env) >= 16) {
        disk_mb = (uint64_t)atoi(disk_env);
    }
    g_bifrost_cfg.disk_cache_budget_bytes = disk_mb * 1024ULL * 1024ULL;

    const char* cdir = getenv("BIFROST_CACHE_DIR");
    if (cdir && cdir[0]) {
        snprintf(g_bifrost_cfg.cache_dir, sizeof(g_bifrost_cfg.cache_dir), "%s", cdir);
        ensure_dir_exists(g_bifrost_cfg.cache_dir);
    }

    {
        const char* gov = getenv("BIFROST_GOVERNOR");
        g_bifrost_cfg.enable_governor = false;
        g_bifrost_cfg.governor_mode = BIFROST_GOVERNOR_BALANCED;
        if (gov && gov[0] && strcmp(gov, "off") != 0) {
            g_bifrost_cfg.enable_governor = true;
            if (strcmp(gov, "stable") == 0) g_bifrost_cfg.governor_mode = BIFROST_GOVERNOR_STABLE;
            else if (strcmp(gov, "quality") == 0) g_bifrost_cfg.governor_mode = BIFROST_GOVERNOR_QUALITY;
            else if (strcmp(gov, "balanced") != 0) g_bifrost_cfg.enable_governor = false;
        }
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

static void fprint_json_escaped(FILE* f, const char* s) {
    fputc('"', f);
    if (s) {
        for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
            if (*p == '"' || *p == '\\') {
                fputc('\\', f);
                fputc((int)*p, f);
            } else if (*p == '\n') {
                fputs("\\n", f);
            } else if (*p == '\r') {
                fputs("\\r", f);
            } else if (*p == '\t') {
                fputs("\\t", f);
            } else if (*p >= 0x20) {
                fputc((int)*p, f);
            }
        }
    }
    fputc('"', f);
}

void bifrost_export_telemetry(const BifrostDeviceDispatch* dev) {
    if (!g_bifrost_cfg.telemetry_path[0]) return;

    pthread_mutex_lock(&g_telemetry_io_lock);
    char tmp_path[576];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%d", g_bifrost_cfg.telemetry_path, (int)getpid());
    FILE* f = fopen(tmp_path, "wb");
    if (!f) {
        pthread_mutex_unlock(&g_telemetry_io_lock);
        return;
    }

    const char* mode_str = "hybrid-etc2";
    if (g_bifrost_cfg.bcn_mode == BIFROST_BCN_RGBA8_ONLY) mode_str = "rgba8-only";
    else if (g_bifrost_cfg.bcn_mode == BIFROST_BCN_CPU_FALLBACK) mode_str = "cpu-fallback";
    else if (g_bifrost_cfg.bcn_mode == BIFROST_BCN_DISABLED) mode_str = "disabled";

    fprintf(f, "{\n");
    fprintf(f, "  \"bridge\": \"Bifrost\",\n");
    fprintf(f, "  \"version\": \"%s\",\n", BIFROST_VERSION_STRING);
    if (dev) {
        fprintf(f, "  \"gpu_name\": ");
        fprint_json_escaped(f, dev->device_name);
        fprintf(f, ",\n");
        fprintf(f, "  \"vendor_id\": \"0x%04x\",\n", dev->vendor_id);
        fprintf(f, "  \"device_id\": \"0x%08x\",\n", dev->device_id);
        fprintf(f, "  \"stock_api_version\": \"%u.%u.%u\",\n",
            VK_VERSION_MAJOR(dev->api_version),
            VK_VERSION_MINOR(dev->api_version),
            VK_VERSION_PATCH(dev->api_version));
        fprintf(f, "  \"is_mali_active\": %s,\n", dev->is_mali ? "true" : "false");
    }
    fprintf(f, "  \"bcn_mode\": \"%s\",\n", mode_str);
    fprintf(f, "  \"spoof_mode\": \"%s\",\n",
        g_bifrost_cfg.spoof_mode == BIFROST_SPOOF_COMPAT ? "compat" :
        g_bifrost_cfg.spoof_mode == BIFROST_SPOOF_OFF ? "off" : "honest");
    fprintf(f, "  \"lru_budget_bytes\": %llu,\n", (unsigned long long)g_bifrost_cfg.lru_budget_bytes);
    fprintf(f, "  \"disk_cache_budget_bytes\": %llu,\n", (unsigned long long)g_bifrost_cfg.disk_cache_budget_bytes);
    fprintf(f, "  \"counters\": {\n");
    fprintf(f, "    \"bcn_images_created\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.bcn_images_created));
    fprintf(f, "    \"bcn_blocks_transcoded_etc2\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.bcn_blocks_transcoded_etc2));
    fprintf(f, "    \"bcn_blocks_decoded_rgba8\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.bcn_blocks_decoded_rgba8));
    fprintf(f, "    \"bcn_blocks_decoded_hdr\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.bcn_blocks_decoded_hdr));
    fprintf(f, "    \"bcn_cpu_blocks_decoded\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.bcn_cpu_blocks_decoded));
    fprintf(f, "    \"bcn_disk_cache_hits\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.bcn_disk_cache_hits));
    fprintf(f, "    \"bcn_disk_cache_misses\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.bcn_disk_cache_misses));
    fprintf(f, "    \"bcn_vram_saved_bytes\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.bcn_vram_saved_bytes));
    fprintf(f, "    \"bcn_lru_current_bytes\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.bcn_lru_current_bytes));
    fprintf(f, "    \"bcn_lru_evictions\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.bcn_lru_evictions));
    fprintf(f, "    \"afbc_format_list_injected\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.afbc_format_list_injected));
    fprintf(f, "    \"afbc_storage_bit_stripped\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.afbc_storage_bit_stripped));
    fprintf(f, "    \"transient_lazy_depth_bound\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.transient_lazy_depth_bound));
    fprintf(f, "    \"swapchain_fifo_enforced\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.swapchain_fifo_enforced));
    fprintf(f, "    \"swapchain_blits_intercepted\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.swapchain_blits_intercepted));
    fprintf(f, "    \"swapchain_blits_rewritten_rp\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.swapchain_blits_rewritten_rp));
    fprintf(f, "    \"pipelines_wireframe_sanitized\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.pipelines_wireframe_sanitized));
    fprintf(f, "    \"pipelines_dualsrc_sanitized\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.pipelines_dualsrc_sanitized));
    fprintf(f, "    \"pipelines_logicop_sanitized\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.pipelines_logicop_sanitized));
    fprintf(f, "    \"spirv_modules_inspected\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.spirv_modules_inspected));
    fprintf(f, "    \"spirv_barriers_injected\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.spirv_barriers_injected));
    fprintf(f, "    \"spirv_fp16_decorations_added\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.spirv_fp16_decorations_added));
    fprintf(f, "    \"spirv_tainted_highp_preserved\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.spirv_tainted_highp_preserved));
    fprintf(f, "    \"spirv_cache_hits\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.spirv_cache_hits));
    fprintf(f, "    \"sync2_barriers_translated\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.sync2_barriers_translated));
    fprintf(f, "    \"queue_submit2_translated\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.queue_submit2_translated));
    fprintf(f, "    \"copy2_commands_translated\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.copy2_commands_translated));
    fprintf(f, "    \"depthclamp_sanitized\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.depthclamp_sanitized));
    fprintf(f, "    \"robustness2_stubbed\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.robustness2_stubbed));
    fprintf(f, "    \"custom_border_stubbed\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.custom_border_stubbed));
    fprintf(f, "    \"depth_clip_stubbed\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.depth_clip_stubbed));
    fprintf(f, "    \"format_feature_flags2_populated\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.format_feature_flags2_populated));
    fprintf(f, "    \"timeline_waits_emulated\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.timeline_waits_emulated));
    fprintf(f, "    \"timeline_signals_emulated\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.timeline_signals_emulated));
    fprintf(f, "    \"timeline_submit_translations\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.timeline_submit_translations));
    fprintf(f, "    \"dynamic_rendering_translations\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.dynamic_rendering_translations));
    fprintf(f, "    \"dynamic_renderpasses_synthesized\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.dynamic_renderpasses_synthesized));
    fprintf(f, "    \"dynamic_framebuffer_cache_hits\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.dynamic_framebuffer_cache_hits));
    fprintf(f, "    \"dynamic_framebuffer_cache_misses\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.dynamic_framebuffer_cache_misses));
    fprintf(f, "    \"eds_variant_pipelines_created\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.eds_variant_pipelines_created));
    fprintf(f, "    \"governor_recommendations_issued\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.governor_recommendations_issued));
    fprintf(f, "    \"governor_level_switches\": %llu,\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.governor_level_switches));
    fprintf(f, "    \"governor_oscillation_guard_trips\": %llu\n", (unsigned long long)atomic_load(&g_bifrost_telemetry.governor_oscillation_guard_trips));
    fprintf(f, "  }\n");
    fprintf(f, "}\n");
    fclose(f);
    rename(tmp_path, g_bifrost_cfg.telemetry_path);
    pthread_mutex_unlock(&g_telemetry_io_lock);
}

/* SDK policy application: writes the shared config and environment so the
 * layer/shim in this process follow the same policy the porter set. */
void bifrost_apply_policy_env(const char* spoof_mode, const char* allow_approx, const char* bcn_mode) {
    bifrost_init_config_once();
    if (spoof_mode && spoof_mode[0]) {
        setenv("BIFROST_SPOOF", spoof_mode, 1);
        if (strcmp(spoof_mode, "compat") == 0 || strcmp(spoof_mode, "1") == 0 ||
            strcmp(spoof_mode, "true") == 0 || strcmp(spoof_mode, "on") == 0) {
            g_bifrost_cfg.spoof_mode = BIFROST_SPOOF_COMPAT;
        } else if (strcmp(spoof_mode, "off") == 0 || strcmp(spoof_mode, "0") == 0) {
            g_bifrost_cfg.spoof_mode = BIFROST_SPOOF_OFF;
        } else {
            g_bifrost_cfg.spoof_mode = BIFROST_SPOOF_HONEST;
        }
        g_bifrost_cfg.enable_feature_spoof = g_bifrost_cfg.spoof_mode != BIFROST_SPOOF_OFF;
    }
    if (allow_approx && allow_approx[0]) {
        setenv("BIFROST_ALLOW_APPROX", allow_approx, 1);
        if (strcmp(allow_approx, "all") == 0) {
            g_bifrost_cfg.allow_approx_mask = BIFROST_APPROX_BCN | BIFROST_APPROX_DUALSRC | BIFROST_APPROX_FP16;
        } else if (strcmp(allow_approx, "none") == 0) {
            g_bifrost_cfg.allow_approx_mask = 0;
        } else {
            uint32_t mask = 0;
            if (strstr(allow_approx, "bcn")) mask |= BIFROST_APPROX_BCN;
            if (strstr(allow_approx, "dualsrc")) mask |= BIFROST_APPROX_DUALSRC;
            if (strstr(allow_approx, "fp16")) mask |= BIFROST_APPROX_FP16;
            g_bifrost_cfg.allow_approx_mask = mask;
        }
    }
    if (bcn_mode && bcn_mode[0]) {
        setenv("BIFROST_BCN_MODE", bcn_mode, 1);
        if (strcmp(bcn_mode, "rgba8") == 0) g_bifrost_cfg.bcn_mode = BIFROST_BCN_RGBA8_ONLY;
        else if (strcmp(bcn_mode, "cpu") == 0) g_bifrost_cfg.bcn_mode = BIFROST_BCN_CPU_FALLBACK;
        else if (strcmp(bcn_mode, "off") == 0) g_bifrost_cfg.bcn_mode = BIFROST_BCN_DISABLED;
        else g_bifrost_cfg.bcn_mode = BIFROST_BCN_HYBRID_ETC2;
    }
}
