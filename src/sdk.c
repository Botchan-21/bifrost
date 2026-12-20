/* Public SDK implementation. Includes only the public header; internal
 * registry/config access goes through the small declarations below so the
 * public ABI never exposes internal structures. Enum values and the
 * registry entry layout must match include/bifrost/bifrost.h. */
#include "../sdk/include/bifrost/bifrost_sdk.h"
#include "../include/vulkan/vulkan_core.h"

#include <dlfcn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --- internal registry/config surface (layout mirrors bifrost.h) --- */
typedef struct BifrostRegistryEntry {
    const char* id;
    int cls;
    const char* vk_feature;
    uint32_t risk_flags;
    const char* counter_name;
    const char* test_id;
    const char* note;
} BifrostRegistryEntry;

uint32_t bifrost_registry_count(void);
const BifrostRegistryEntry* bifrost_registry_entry(uint32_t index);
const BifrostRegistryEntry* bifrost_registry_find(const char* feature_id);
const char* bifrost_class_name(int cls);
bool bifrost_class_parse(const char* name, int* out);
void bifrost_init_config_once(void);
void bifrost_apply_policy_env(const char* spoof_mode, const char* allow_approx, const char* bcn_mode);

/* Governor core surface (src/governor.c; layout mirrors governor.h). */
struct BifrostGovernor;
typedef struct BifrostGovConfig { uint32_t size; int mode; uint32_t target_fps; } BifrostGovConfig;
typedef struct BifrostGovRecommendation {
    uint32_t size; int mode; uint32_t level; int reason;
    uint32_t porter_advised_render_scale_permille;
    uint32_t layer_approx_mask;
    bool layer_afbc_guard; bool layer_lazy_transient_depth;
    uint32_t frame_p50_us, frame_p95_us, frame_p99_us, budget_us;
    int thermal; uint64_t sequence;
} BifrostGovRecommendation;
struct BifrostGovernor* bifrost_gov_create(const BifrostGovConfig* config);
void bifrost_gov_destroy(struct BifrostGovernor* gov);
bool bifrost_gov_set_mode(struct BifrostGovernor* gov, int mode);
bool bifrost_gov_feed_frame(struct BifrostGovernor* gov, uint32_t frame_time_us, uint64_t now_us);
bool bifrost_gov_feed_present(struct BifrostGovernor* gov, uint64_t ts);
bool bifrost_gov_set_thermal(struct BifrostGovernor* gov, int state, uint32_t headroom, uint64_t now_us);
bool bifrost_gov_poll(struct BifrostGovernor* gov, BifrostGovRecommendation* out);

#define MAX_NATIVE_EXTS 256
#define MAX_NATIVE_FEATURES 16

struct BifrostHandle_T {
    char* profile_json;
    char spoof_mode[16];
    bool device_found;
    char gpu_name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
    char native_exts[MAX_NATIVE_EXTS][VK_MAX_EXTENSION_NAME_SIZE];
    uint32_t native_ext_count;
    struct { char name[64]; bool value; } native_features[MAX_NATIVE_FEATURES];
    uint32_t native_feature_count;
    struct BifrostGovernor* governor;
    BifrostGovernorCallback governor_callback;
    void* governor_callback_user;
};

static char* dup_str(const char* s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char* p = (char*)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static void probe_backend(BifrostHandle h) {
    const char* paths[] = { getenv("BIFROST_BACKEND_VULKAN"), "/system/lib64/libvulkan.so", "libvulkan.so" };
    void* lib = NULL;
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]) && !lib; i++) {
        if (paths[i] && paths[i][0]) lib = dlopen(paths[i], RTLD_NOW | RTLD_LOCAL);
    }
    if (!lib) return;
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    if (!gipa) { dlclose(lib); return; }
    PFN_vkCreateInstance create_instance = (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
    if (!create_instance) { dlclose(lib); return; }
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "bifrost_sdk_probe", 1, "bifrost", 110, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
    VkInstance inst = VK_NULL_HANDLE;
    if (create_instance(&ici, NULL, &inst) != VK_SUCCESS) { dlclose(lib); return; }
    PFN_vkEnumeratePhysicalDevices enum_pd = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties get_props = (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
    PFN_vkGetPhysicalDeviceFeatures get_feats = (PFN_vkGetPhysicalDeviceFeatures)gipa(inst, "vkGetPhysicalDeviceFeatures");
    PFN_vkEnumerateDeviceExtensionProperties enum_ext = (PFN_vkEnumerateDeviceExtensionProperties)gipa(inst, "vkEnumerateDeviceExtensionProperties");
    PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)gipa(inst, "vkDestroyInstance");
    uint32_t cnt = 1;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    if (enum_pd && enum_pd(inst, &cnt, &pd) == VK_SUCCESS && pd != VK_NULL_HANDLE) {
        h->device_found = true;
        if (get_props) {
            VkPhysicalDeviceProperties props;
            memset(&props, 0, sizeof(props));
            get_props(pd, &props);
            strncpy(h->gpu_name, props.deviceName, sizeof(h->gpu_name) - 1);
        }
        if (enum_ext) {
            uint32_t n = 0;
            enum_ext(pd, NULL, &n, NULL);
            VkExtensionProperties* exts = (VkExtensionProperties*)calloc(n + 1, sizeof(VkExtensionProperties));
            if (exts) {
                enum_ext(pd, NULL, &n, exts);
                for (uint32_t i = 0; i < n && h->native_ext_count < MAX_NATIVE_EXTS; i++) {
                    strncpy(h->native_exts[h->native_ext_count++], exts[i].extensionName, VK_MAX_EXTENSION_NAME_SIZE - 1);
                }
                free(exts);
            }
        }
        if (get_feats) {
            VkPhysicalDeviceFeatures f;
            memset(&f, 0, sizeof(f));
            get_feats(pd, &f);
            struct { const char* name; VkBool32 v; } known[] = {
                { "textureCompressionBC", f.textureCompressionBC },
                { "fillModeNonSolid", f.fillModeNonSolid },
                { "dualSrcBlend", f.dualSrcBlend },
                { "logicOp", f.logicOp },
                { "depthClamp", f.depthClamp },
            };
            for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
                strncpy(h->native_features[h->native_feature_count].name, known[i].name, 63);
                h->native_features[h->native_feature_count].value = known[i].v == VK_TRUE;
                h->native_feature_count++;
            }
        }
    }
    if (destroy) destroy(inst, NULL);
    dlclose(lib);
}

static int effective_class(BifrostHandle h, const BifrostRegistryEntry* e) {
    if (e->vk_feature) {
        for (uint32_t i = 0; i < h->native_ext_count; i++) {
            if (strcmp(h->native_exts[i], e->vk_feature) == 0) return BIFROST_EMU_NATIVE;
        }
        for (uint32_t i = 0; i < h->native_feature_count; i++) {
            if (strcmp(h->native_features[i].name, e->vk_feature) == 0 && h->native_features[i].value) {
                return BIFROST_EMU_NATIVE;
            }
        }
    }
    return e->cls;
}

/* Minimal profile JSON scanning: the full schema validator lives in the CLI;
 * the SDK checks the parts that affect policy (requires + env) and rejects
 * anything it cannot understand in those parts. */
static bool json_string_after(const char* json, const char* key, char* out, size_t out_size) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char* p = strstr(json, pat);
    if (!p) return false;
    p = strchr(p + strlen(pat), ':');
    if (!p) return false;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (*p != '"') return false;
    p++;
    size_t n = 0;
    while (*p && *p != '"' && n + 1 < out_size) {
        if (*p == '\\' && p[1]) p++;
        out[n++] = *p++;
    }
    out[n] = '\0';
    return *p == '"';
}

static BifrostResult validate_and_apply_profile(BifrostHandle h, const char* profile_json) {
    if (!profile_json) return BIFROST_OK;
    if (!strstr(profile_json, "\"id\"") || !strstr(profile_json, "\"mode\"")) {
        return BIFROST_ERROR_PROFILE_INVALID;
    }
    char spoof[16] = "honest";
    json_string_after(profile_json, "BIFROST_SPOOF", spoof, sizeof(spoof));
    bool compat = strcmp(spoof, "compat") == 0 || strcmp(spoof, "1") == 0;

    /* requires[] entries: scan each "id" inside the requires array region. */
    const char* req = strstr(profile_json, "\"requires\"");
    if (req) {
        const char* end = strchr(req, ']');
        if (!end) return BIFROST_ERROR_PROFILE_INVALID;
        const char* p = req;
        while (p < end) {
            const char* id_key = strstr(p, "\"id\"");
            if (!id_key || id_key > end) break;
            char id[64];
            if (!json_string_after(id_key, "id", id, sizeof(id))) return BIFROST_ERROR_PROFILE_INVALID;
            char max_class[16] = "";
            const char* mc_key = strstr(id_key, "\"max_class\"");
            if (!mc_key || mc_key > end || !json_string_after(mc_key, "max_class", max_class, sizeof(max_class))) {
                return BIFROST_ERROR_PROFILE_INVALID;
            }
            const BifrostRegistryEntry* e = bifrost_registry_find(id);
            if (!e) return BIFROST_ERROR_PROFILE_INVALID;
            int max_cls;
            if (!bifrost_class_parse(max_class, &max_cls) || max_cls == BIFROST_EMU_IMPOSSIBLE) {
                return BIFROST_ERROR_PROFILE_INVALID;
            }
            int eff = effective_class(h, e);
            if (eff > max_cls) return BIFROST_ERROR_FEATURE_IMPOSSIBLE;
            if (eff == BIFROST_EMU_STUB && !compat) return BIFROST_ERROR_FEATURE_IMPOSSIBLE;
            p = mc_key + 11;
        }
    }

    char approx[64] = "";
    char bcn[32] = "";
    json_string_after(profile_json, "BIFROST_ALLOW_APPROX", approx, sizeof(approx));
    json_string_after(profile_json, "BIFROST_BCN_MODE", bcn, sizeof(bcn));
    bifrost_apply_policy_env(spoof, approx[0] ? approx : NULL, bcn[0] ? bcn : NULL);
    strncpy(h->spoof_mode, spoof, sizeof(h->spoof_mode) - 1);
    free(h->profile_json);
    h->profile_json = dup_str(profile_json);
    return BIFROST_OK;
}

BifrostResult bifrost_init(const BifrostInitInfo* info, BifrostHandle* out) {
    if (!info || !out) return BIFROST_ERROR_INVALID_ARGUMENT;
    *out = NULL;
    if (info->size < sizeof(BifrostInitInfo)) return BIFROST_ERROR_INVALID_ARGUMENT;
    if (info->abi_version != BIFROST_SDK_ABI_VERSION) return BIFROST_ERROR_ABI_MISMATCH;
    BifrostHandle h = (BifrostHandle)calloc(1, sizeof(*h));
    if (!h) return BIFROST_ERROR_INVALID_ARGUMENT;
    strncpy(h->spoof_mode, "honest", sizeof(h->spoof_mode) - 1);
    bifrost_init_config_once();
    if (info->cache_dir && info->cache_dir[0]) setenv("BIFROST_CACHE_DIR", info->cache_dir, 1);
    {
        BifrostGovConfig gcfg = { sizeof(gcfg), BIFROST_GOVERNOR_BALANCED, 0 };
        h->governor = bifrost_gov_create(&gcfg);
        if (!h->governor) { free(h); return BIFROST_ERROR_INVALID_ARGUMENT; }
    }
    probe_backend(h);
    BifrostResult r = validate_and_apply_profile(h, info->profile_json);
    if (r != BIFROST_OK) {
        bifrost_gov_destroy(h->governor);
        free(h->profile_json);
        free(h);
        return r;
    }
    *out = h;
    return BIFROST_OK;
}

BifrostResult bifrost_query_feature(BifrostHandle h, const char* feature_id, BifrostFeatureInfo* out) {
    if (!h || !feature_id || !out) return BIFROST_ERROR_INVALID_ARGUMENT;
    if (out->size < sizeof(BifrostFeatureInfo)) return BIFROST_ERROR_INVALID_ARGUMENT;
    const BifrostRegistryEntry* e = bifrost_registry_find(feature_id);
    if (!e) return BIFROST_ERROR_INVALID_ARGUMENT;
    out->feature_id = e->id;
    out->cls = (BifrostEmuClass)effective_class(h, e);
    out->risk_flags = e->risk_flags;
    out->note = e->note;
    return BIFROST_OK;
}

BifrostResult bifrost_enumerate_features(BifrostHandle h, BifrostFeatureInfo* out, uint32_t* count) {
    if (!h || !count) return BIFROST_ERROR_INVALID_ARGUMENT;
    uint32_t total = bifrost_registry_count();
    if (!out) {
        *count = total;
        return BIFROST_OK;
    }
    uint32_t n = *count < total ? *count : total;
    for (uint32_t i = 0; i < n; i++) {
        const BifrostRegistryEntry* e = bifrost_registry_entry(i);
        out[i].size = sizeof(BifrostFeatureInfo);
        out[i].feature_id = e->id;
        out[i].cls = (BifrostEmuClass)effective_class(h, e);
        out[i].risk_flags = e->risk_flags;
        out[i].note = e->note;
    }
    *count = n;
    return n < total ? BIFROST_ERROR_BUFFER_TOO_SMALL : BIFROST_OK;
}

BifrostResult bifrost_set_policy(BifrostHandle h, const char* profile_json) {
    if (!h || !profile_json) return BIFROST_ERROR_INVALID_ARGUMENT;
    return validate_and_apply_profile(h, profile_json);
}

BifrostResult bifrost_get_report(BifrostHandle h, char* buf, size_t* len) {
    if (!h || !len) return BIFROST_ERROR_INVALID_ARGUMENT;
    size_t cap = 16384;
    char* tmp = (char*)malloc(cap);
    if (!tmp) return BIFROST_ERROR_INVALID_ARGUMENT;
    size_t n = 0;
    n += (size_t)snprintf(tmp + n, cap - n,
        "{\n  \"schema_version\": 1,\n  \"kind\": \"bifrost-sdk-report\",\n"
        "  \"version\": \"%s\",\n  \"device_found\": %s,\n  \"gpu_name\": \"%s\",\n"
        "  \"spoof_mode\": \"%s\",\n  \"features\": [",
        BIFROST_SDK_VERSION_STRING, h->device_found ? "true" : "false",
        h->gpu_name, h->spoof_mode);
    for (uint32_t i = 0; i < bifrost_registry_count(); i++) {
        const BifrostRegistryEntry* e = bifrost_registry_entry(i);
        n += (size_t)snprintf(tmp + n, cap - n,
            "%s\n    {\"id\": \"%s\", \"class\": \"%s\", \"registry_class\": \"%s\", \"counter\": %s%s%s}",
            i ? "," : "", e->id, bifrost_class_name(effective_class(h, e)),
            bifrost_class_name(e->cls),
            e->counter_name ? "\"" : "", e->counter_name ? e->counter_name : "null",
            e->counter_name ? "\"" : "");
        if (n >= cap - 256) break;
    }
    n += (size_t)snprintf(tmp + n, cap - n, "\n  ]\n}\n");
    size_t need = n + 1;
    if (!buf || *len < need) {
        *len = need;
        free(tmp);
        return buf ? BIFROST_ERROR_BUFFER_TOO_SMALL : BIFROST_OK;
    }
    memcpy(buf, tmp, need);
    *len = need;
    free(tmp);
    return BIFROST_OK;
}

void bifrost_shutdown(BifrostHandle h) {
    if (!h) return;
    bifrost_gov_destroy(h->governor);
    free(h->profile_json);
    free(h);
}

/* ---- Fidelity governor (1.5.0) ---- */

static void governor_convert(const BifrostGovRecommendation* in,
                             BifrostGovernorRecommendation* out) {
    memset(out, 0, sizeof(*out));
    out->size = (uint32_t)sizeof(*out);
    out->mode = (BifrostGovernorMode)in->mode;
    out->level = in->level;
    out->reason = (uint32_t)in->reason;
    out->porter_advised_render_scale_permille = in->porter_advised_render_scale_permille;
    out->layer_approx_mask = in->layer_approx_mask;
    out->layer_afbc_guard = in->layer_afbc_guard ? 1 : 0;
    out->layer_lazy_transient_depth = in->layer_lazy_transient_depth ? 1 : 0;
    out->frame_p50_us = in->frame_p50_us;
    out->frame_p95_us = in->frame_p95_us;
    out->frame_p99_us = in->frame_p99_us;
    out->budget_us = in->budget_us;
    out->thermal = (BifrostThermalState)in->thermal;
    out->sequence = in->sequence;
}

static void governor_dispatch(BifrostHandle h) {
    BifrostGovRecommendation core;
    if (bifrost_gov_poll(h->governor, &core) && h->governor_callback) {
        BifrostGovernorRecommendation pub;
        governor_convert(&core, &pub);
        h->governor_callback(h->governor_callback_user, &pub);
    }
}

BifrostResult bifrost_governor_set_mode(BifrostHandle h, BifrostGovernorMode mode) {
    if (!h || mode < BIFROST_GOVERNOR_STABLE || mode > BIFROST_GOVERNOR_QUALITY)
        return BIFROST_ERROR_INVALID_ARGUMENT;
    if (!bifrost_gov_set_mode(h->governor, (int)mode)) return BIFROST_ERROR_INVALID_ARGUMENT;
    /* Keep the layer instance in this process in the same mode. */
    setenv("BIFROST_GOVERNOR",
           mode == BIFROST_GOVERNOR_STABLE ? "stable" :
           mode == BIFROST_GOVERNOR_QUALITY ? "quality" : "balanced", 1);
    governor_dispatch(h);
    return BIFROST_OK;
}

BifrostResult bifrost_governor_set_callback(BifrostHandle h,
    BifrostGovernorCallback callback, void* user) {
    if (!h) return BIFROST_ERROR_INVALID_ARGUMENT;
    h->governor_callback = callback;
    h->governor_callback_user = user;
    return BIFROST_OK;
}

BifrostResult bifrost_governor_feed_frame(BifrostHandle h,
    uint32_t frame_time_us, uint64_t now_us) {
    if (!h || frame_time_us == 0) return BIFROST_ERROR_INVALID_ARGUMENT;
    bifrost_gov_feed_frame(h->governor, frame_time_us, now_us);
    governor_dispatch(h);
    return BIFROST_OK;
}

BifrostResult bifrost_governor_feed_present(BifrostHandle h,
    uint64_t present_timestamp_us) {
    if (!h || present_timestamp_us == 0) return BIFROST_ERROR_INVALID_ARGUMENT;
    bifrost_gov_feed_present(h->governor, present_timestamp_us);
    governor_dispatch(h);
    return BIFROST_OK;
}

BifrostResult bifrost_governor_set_thermal(BifrostHandle h,
    BifrostThermalState state, uint32_t headroom_permille, uint64_t now_us) {
    if (!h || state < BIFROST_THERMAL_UNKNOWN || state > BIFROST_THERMAL_CRITICAL)
        return BIFROST_ERROR_INVALID_ARGUMENT;
    bifrost_gov_set_thermal(h->governor, (int)state, headroom_permille, now_us);
    governor_dispatch(h);
    return BIFROST_OK;
}

BifrostResult bifrost_governor_get_recommendation(BifrostHandle h,
    BifrostGovernorRecommendation* out) {
    if (!h || !out || out->size < sizeof(BifrostGovernorRecommendation))
        return BIFROST_ERROR_INVALID_ARGUMENT;
    BifrostGovRecommendation core;
    bifrost_gov_poll(h->governor, &core);
    governor_convert(&core, out);
    return BIFROST_OK;
}
