#include "../include/bifrost/bifrost.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

static pthread_once_t g_maps_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_backend_lock = PTHREAD_MUTEX_INITIALIZER;

static BifrostHandleMap g_instance_map;
static BifrostHandleMap g_physdev_map;
static BifrostHandleMap g_device_map;
static BifrostHandleMap g_queue_map;
static BifrostHandleMap g_cmdbuf_map;

static void* g_backend_lib = NULL;
static PFN_vkGetInstanceProcAddr g_backend_gipa = NULL;

static void init_maps_impl(void) {
    bifrost_map_init(&g_instance_map, 16);
    bifrost_map_init(&g_physdev_map, 32);
    bifrost_map_init(&g_device_map, 32);
    bifrost_map_init(&g_queue_map, 64);
    bifrost_map_init(&g_cmdbuf_map, 1024);
}

static inline void ensure_maps_init(void) {
    pthread_once(&g_maps_once, init_maps_impl);
}

PFN_vkGetInstanceProcAddr bifrost_get_backend_gipa(void) {
    if (g_backend_gipa) return g_backend_gipa;
    bifrost_init_config_once();
    pthread_mutex_lock(&g_backend_lock);
    if (!g_backend_gipa) {
        const char* override_lib = getenv("BIFROST_BACKEND_VULKAN");
        if (override_lib && override_lib[0]) {
            g_backend_lib = dlopen(override_lib, RTLD_NOW | RTLD_LOCAL);
        }
        if (!g_backend_lib) {
            /* Prefer real Android Bionic system Vulkan loader over Termux software llvmpipe */
            g_backend_lib = dlopen("/system/lib64/libvulkan.so", RTLD_NOW | RTLD_LOCAL);
        }
        if (!g_backend_lib) {
            g_backend_lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
        }
        if (g_backend_lib) {
            g_backend_gipa = (PFN_vkGetInstanceProcAddr)dlsym(g_backend_lib, "vkGetInstanceProcAddr");
        }
    }
    pthread_mutex_unlock(&g_backend_lock);
    return g_backend_gipa;
}

void* bifrost_dlsym_backend(const char* symbol_name) {
    if (!symbol_name) return NULL;
    (void)bifrost_get_backend_gipa();
    if (!g_backend_lib) return NULL;
    return dlsym(g_backend_lib, symbol_name);
}

BifrostInstanceDispatch* bifrost_get_instance_dispatch(VkInstance instance) {
    if (instance == VK_NULL_HANDLE) return NULL;
    ensure_maps_init();
    return (BifrostInstanceDispatch*)bifrost_map_get(&g_instance_map, bifrost_ptr_key(instance));
}

BifrostInstanceDispatch* bifrost_get_instance_by_physdev(VkPhysicalDevice phys) {
    if (phys == VK_NULL_HANDLE) return NULL;
    ensure_maps_init();
    return (BifrostInstanceDispatch*)bifrost_map_get(&g_physdev_map, bifrost_ptr_key(phys));
}

BifrostDeviceDispatch* bifrost_get_device_dispatch(VkDevice device) {
    if (device == VK_NULL_HANDLE) return NULL;
    ensure_maps_init();
    return (BifrostDeviceDispatch*)bifrost_map_get(&g_device_map, bifrost_ptr_key(device));
}

BifrostDeviceDispatch* bifrost_get_device_by_queue(VkQueue queue) {
    if (queue == VK_NULL_HANDLE) return NULL;
    ensure_maps_init();
    return (BifrostDeviceDispatch*)bifrost_map_get(&g_queue_map, bifrost_ptr_key(queue));
}

BifrostCmdBufState* bifrost_get_cmdbuf_state(VkCommandBuffer cmd) {
    if (cmd == VK_NULL_HANDLE) return NULL;
    ensure_maps_init();
    return (BifrostCmdBufState*)bifrost_map_get(&g_cmdbuf_map, bifrost_ptr_key(cmd));
}

BifrostDeviceDispatch* bifrost_get_device_by_cmdbuf(VkCommandBuffer cmd) {
    BifrostCmdBufState* st = bifrost_get_cmdbuf_state(cmd);
    return st ? st->dev : NULL;
}

void bifrost_cmdbuf_reset_shadow_state(BifrostCmdBufState* st) {
    if (!st) return;
    st->compute_pipeline = VK_NULL_HANDLE;
    memset(st->compute_set_layouts, 0, sizeof(st->compute_set_layouts));
    memset(st->compute_sets, 0, sizeof(st->compute_sets));
    memset(st->compute_dyn_count, 0, sizeof(st->compute_dyn_count));
    st->compute_sets_valid_mask = 0;

    st->gfx_pipeline = VK_NULL_HANDLE;
    st->gfx_set0_layout = VK_NULL_HANDLE;
    st->gfx_set0 = VK_NULL_HANDLE;
    st->gfx_dyn0_count = 0;
    st->gfx_set0_valid = false;
    st->in_app_render_pass = false;
    st->has_viewport = false;
    st->has_scissor = false;

    st->push_layout = VK_NULL_HANDLE;
    st->push_stages = 0;
    st->push_size = 0;
}

static void register_cmdbuf(VkCommandBuffer cmd, VkCommandPool pool, BifrostDeviceDispatch* dev) {
    if (!cmd || !dev) return;
    ensure_maps_init();
    BifrostCmdBufState* st = (BifrostCmdBufState*)calloc(1, sizeof(BifrostCmdBufState));
    if (!st) return;
    st->cmd = cmd;
    st->pool = pool;
    st->dev = dev;
    void* old_val = NULL;
    if (!bifrost_map_set(&g_cmdbuf_map, bifrost_ptr_key(cmd), st, &old_val)) {
        free(st);
        return;
    }
    if (old_val) {
        BifrostCmdBufState* old_st = (BifrostCmdBufState*)old_val;
        bifrost_dynamic_cmdbuf_free(old_st->dev, cmd);
        bifrost_bcn_on_cmdbuf_free(old_st->dev, old_st);
        free(old_st);
    }
}

static void unregister_cmdbuf(VkCommandBuffer cmd) {
    if (!cmd) return;
    ensure_maps_init();
    BifrostCmdBufState* st = (BifrostCmdBufState*)bifrost_map_remove(&g_cmdbuf_map, bifrost_ptr_key(cmd));
    if (st) {
        bifrost_dynamic_cmdbuf_free(st->dev, cmd);
        bifrost_bcn_on_cmdbuf_free(st->dev, st);
        free(st);
    }
}

/* Forward declarations for GetProcAddr tables */
BIFROST_EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char* pName);
BIFROST_EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* pName);

/* Instance-level Intercepts */
static VkResult VKAPI_CALL bifrost_EnumerateInstanceLayerProperties(uint32_t* pCount, VkLayerProperties* pProps) {
    if (!pCount) return VK_ERROR_INITIALIZATION_FAILED;
    if (!pProps) {
        *pCount = 1;
        return VK_SUCCESS;
    }
    if (*pCount == 0) return VK_INCOMPLETE;
    memset(&pProps[0], 0, sizeof(VkLayerProperties));
    strncpy(pProps[0].layerName, BIFROST_LAYER_NAME, VK_MAX_EXTENSION_NAME_SIZE - 1);
    pProps[0].specVersion = VK_API_VERSION_1_3;
    pProps[0].implementationVersion = BIFROST_IMPL_VERSION;
    strncpy(pProps[0].description, BIFROST_LAYER_DESCRIPTION, VK_MAX_DESCRIPTION_SIZE - 1);
    *pCount = 1;
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL bifrost_EnumerateInstanceExtensionProperties(
    const char* pLayerName,
    uint32_t* pPropertyCount,
    VkExtensionProperties* pProperties) {
    if (!pPropertyCount) return VK_ERROR_INITIALIZATION_FAILED;
    if (pLayerName && strcmp(pLayerName, BIFROST_LAYER_NAME) == 0) {
        *pPropertyCount = 0;
        return VK_SUCCESS;
    }
    PFN_vkGetInstanceProcAddr gipa = bifrost_get_backend_gipa();
    if (!gipa) return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkEnumerateInstanceExtensionProperties fn =
        (PFN_vkEnumerateInstanceExtensionProperties)gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties");
    if (!fn) return VK_ERROR_INITIALIZATION_FAILED;
    return fn(pLayerName, pPropertyCount, pProperties);
}

static VkResult VKAPI_CALL bifrost_EnumerateInstanceVersion(uint32_t* pApiVersion) {
    if (!pApiVersion) return VK_ERROR_INITIALIZATION_FAILED;
    *pApiVersion = VK_API_VERSION_1_3;
    return VK_SUCCESS;
}

static VkLayerInstanceCreateInfo* find_layer_instance_link(const void* pNext) {
    VkLayerInstanceCreateInfo* cur = (VkLayerInstanceCreateInfo*)pNext;
    while (cur) {
        if (cur->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO && cur->function == VK_LAYER_LINK_INFO) {
            return cur;
        }
        cur = (VkLayerInstanceCreateInfo*)cur->pNext;
    }
    return NULL;
}

static VkLayerDeviceCreateInfo* find_layer_device_link(const void* pNext) {
    VkLayerDeviceCreateInfo* cur = (VkLayerDeviceCreateInfo*)pNext;
    while (cur) {
        if (cur->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && cur->function == VK_LAYER_LINK_INFO) {
            return cur;
        }
        cur = (VkLayerDeviceCreateInfo*)cur->pNext;
    }
    return NULL;
}

static VkResult VKAPI_CALL bifrost_CreateInstance(
    const VkInstanceCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkInstance* pInstance) {
    if (!pCreateInfo || !pInstance) return VK_ERROR_INITIALIZATION_FAILED;
    bifrost_init_config_once();
    ensure_maps_init();

    PFN_vkGetInstanceProcAddr next_gipa = NULL;
    VkLayerInstanceCreateInfo* chain_info = find_layer_instance_link(pCreateInfo->pNext);
    if (chain_info && chain_info->u.pLayerInfo) {
        next_gipa = chain_info->u.pLayerInfo->pfnNextGetInstanceProcAddr;
        chain_info->u.pLayerInfo = chain_info->u.pLayerInfo->pNext;
    } else {
        next_gipa = bifrost_get_backend_gipa();
    }
    if (!next_gipa) return VK_ERROR_INITIALIZATION_FAILED;

    PFN_vkCreateInstance pfn_create = (PFN_vkCreateInstance)next_gipa(VK_NULL_HANDLE, "vkCreateInstance");
    if (!pfn_create) return VK_ERROR_INITIALIZATION_FAILED;

    /* Strip BIFROST_LAYER_NAME if running in direct shim mode so system loader doesn't fail lookup */
    VkInstanceCreateInfo mod_ci = *pCreateInfo;
    const char** filtered_layers = NULL;
    if (!chain_info && mod_ci.enabledLayerCount > 0 && mod_ci.ppEnabledLayerNames) {
        filtered_layers = (const char**)malloc(mod_ci.enabledLayerCount * sizeof(char*));
        if (filtered_layers) {
            uint32_t out_l = 0;
            for (uint32_t i = 0; i < mod_ci.enabledLayerCount; i++) {
                if (mod_ci.ppEnabledLayerNames[i] && strcmp(mod_ci.ppEnabledLayerNames[i], BIFROST_LAYER_NAME) != 0) {
                    filtered_layers[out_l++] = mod_ci.ppEnabledLayerNames[i];
                }
            }
            mod_ci.enabledLayerCount = out_l;
            mod_ci.ppEnabledLayerNames = filtered_layers;
        }
    }

    VkResult res = pfn_create(&mod_ci, pAllocator, pInstance);
    free(filtered_layers);
    if (res != VK_SUCCESS) return res;

    BifrostInstanceDispatch* d = (BifrostInstanceDispatch*)calloc(1, sizeof(BifrostInstanceDispatch));
    if (!d) return VK_ERROR_OUT_OF_HOST_MEMORY;
    d->instance = *pInstance;
    d->GetInstanceProcAddr = next_gipa;
    d->DestroyInstance = (PFN_vkDestroyInstance)next_gipa(*pInstance, "vkDestroyInstance");
    d->EnumeratePhysicalDevices = (PFN_vkEnumeratePhysicalDevices)next_gipa(*pInstance, "vkEnumeratePhysicalDevices");
    d->GetPhysicalDeviceProperties = (PFN_vkGetPhysicalDeviceProperties)next_gipa(*pInstance, "vkGetPhysicalDeviceProperties");
    d->GetPhysicalDeviceProperties2 = (PFN_vkGetPhysicalDeviceProperties2)next_gipa(*pInstance, "vkGetPhysicalDeviceProperties2");
    d->GetPhysicalDeviceFeatures = (PFN_vkGetPhysicalDeviceFeatures)next_gipa(*pInstance, "vkGetPhysicalDeviceFeatures");
    d->GetPhysicalDeviceFeatures2 = (PFN_vkGetPhysicalDeviceFeatures2)next_gipa(*pInstance, "vkGetPhysicalDeviceFeatures2");
    d->GetPhysicalDeviceFormatProperties = (PFN_vkGetPhysicalDeviceFormatProperties)next_gipa(*pInstance, "vkGetPhysicalDeviceFormatProperties");
    d->GetPhysicalDeviceFormatProperties2 = (PFN_vkGetPhysicalDeviceFormatProperties2)next_gipa(*pInstance, "vkGetPhysicalDeviceFormatProperties2");
    d->GetPhysicalDeviceMemoryProperties = (PFN_vkGetPhysicalDeviceMemoryProperties)next_gipa(*pInstance, "vkGetPhysicalDeviceMemoryProperties");
    d->GetPhysicalDeviceQueueFamilyProperties = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)next_gipa(*pInstance, "vkGetPhysicalDeviceQueueFamilyProperties");
    d->EnumerateDeviceExtensionProperties = (PFN_vkEnumerateDeviceExtensionProperties)next_gipa(*pInstance, "vkEnumerateDeviceExtensionProperties");
    d->GetPhysicalDeviceSurfaceCapabilitiesKHR = (PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)next_gipa(*pInstance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    d->CreateDevice = (PFN_vkCreateDevice)next_gipa(*pInstance, "vkCreateDevice");

    void* old_inst = NULL;
    bifrost_map_set(&g_instance_map, bifrost_ptr_key(*pInstance), d, &old_inst);
    free(old_inst);

    bifrost_logi("Bifröst v%s active (mode=%s)", BIFROST_VERSION_STRING, chain_info ? "VkLayer" : "vkshim");
    return VK_SUCCESS;
}

static bool match_physdev_inst_pred(uint64_t key, void* value, void* user_data) {
    (void)key;
    return value == user_data;
}

static void VKAPI_CALL bifrost_DestroyInstance(VkInstance instance, const VkAllocationCallbacks* pAllocator) {
    if (!instance) return;
    ensure_maps_init();
    BifrostInstanceDispatch* d = (BifrostInstanceDispatch*)bifrost_map_remove(&g_instance_map, bifrost_ptr_key(instance));
    if (!d) return;
    PFN_vkDestroyInstance destroy_fn = d->DestroyInstance;
    bifrost_map_remove_if(&g_physdev_map, match_physdev_inst_pred, d);
    free(d);
    if (destroy_fn) destroy_fn(instance, pAllocator);
}

static VkResult VKAPI_CALL bifrost_EnumeratePhysicalDevices(
    VkInstance instance,
    uint32_t* pPhysicalDeviceCount,
    VkPhysicalDevice* pPhysicalDevices) {
    BifrostInstanceDispatch* d = bifrost_get_instance_dispatch(instance);
    if (!d) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult res = d->EnumeratePhysicalDevices(instance, pPhysicalDeviceCount, pPhysicalDevices);
    if ((res == VK_SUCCESS || res == VK_INCOMPLETE) && pPhysicalDevices && pPhysicalDeviceCount) {
        for (uint32_t j = 0; j < *pPhysicalDeviceCount; j++) {
            bifrost_map_set(&g_physdev_map, bifrost_ptr_key(pPhysicalDevices[j]), d, NULL);
        }
    }
    return res;
}

static bool is_mali_physdev(BifrostInstanceDispatch* inst, VkPhysicalDevice phys) {
    if (g_bifrost_cfg.force_activate_non_mali) return true;
    VkPhysicalDeviceProperties props;
    memset(&props, 0, sizeof(props));
    inst->GetPhysicalDeviceProperties(phys, &props);
    return (props.vendorID == BIFROST_VENDOR_ID_ARM);
}

static void VKAPI_CALL bifrost_GetPhysicalDeviceFeatures(VkPhysicalDevice phys, VkPhysicalDeviceFeatures* pFeatures) {
    BifrostInstanceDispatch* inst = bifrost_get_instance_by_physdev(phys);
    if (!inst || !pFeatures) return;
    inst->GetPhysicalDeviceFeatures(phys, pFeatures);
    if (is_mali_physdev(inst, phys)) {
        bifrost_spoof_features(pFeatures);
    }
}

static void VKAPI_CALL bifrost_GetPhysicalDeviceFeatures2(VkPhysicalDevice phys, VkPhysicalDeviceFeatures2* pFeatures) {
    BifrostInstanceDispatch* inst = bifrost_get_instance_by_physdev(phys);
    if (!inst || !pFeatures) return;
    if (inst->GetPhysicalDeviceFeatures2) {
        inst->GetPhysicalDeviceFeatures2(phys, pFeatures);
    } else {
        inst->GetPhysicalDeviceFeatures(phys, &pFeatures->features);
    }
    if (is_mali_physdev(inst, phys)) {
        bifrost_spoof_features2(pFeatures);
    }
}

static void VKAPI_CALL bifrost_GetPhysicalDeviceProperties2(
    VkPhysicalDevice phys, VkPhysicalDeviceProperties2* pProperties) {
    BifrostInstanceDispatch* inst = bifrost_get_instance_by_physdev(phys);
    if (!inst || !pProperties) return;
    if (inst->GetPhysicalDeviceProperties2) {
        inst->GetPhysicalDeviceProperties2(phys, pProperties);
    } else {
        inst->GetPhysicalDeviceProperties(phys, &pProperties->properties);
    }
    if (is_mali_physdev(inst, phys) && g_bifrost_cfg.enable_feature_spoof) {
        for (VkBaseOutStructure* cur = (VkBaseOutStructure*)pProperties->pNext; cur; cur = cur->pNext) {
            if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_PROPERTIES) {
                /* Emulated counter is a full monotonic uint64_t. */
                ((VkPhysicalDeviceTimelineSemaphoreProperties*)cur)
                    ->maxTimelineSemaphoreValueDifference = UINT64_MAX;
            }
        }
    }
}

static void VKAPI_CALL bifrost_GetPhysicalDeviceFormatProperties(
    VkPhysicalDevice phys,
    VkFormat format,
    VkFormatProperties* pFormatProperties) {
    BifrostInstanceDispatch* inst = bifrost_get_instance_by_physdev(phys);
    if (!inst || !pFormatProperties) return;
    inst->GetPhysicalDeviceFormatProperties(phys, format, pFormatProperties);
    if (is_mali_physdev(inst, phys)) {
        bifrost_spoof_format_props(format, pFormatProperties);
    }
}

static void VKAPI_CALL bifrost_GetPhysicalDeviceFormatProperties2(
    VkPhysicalDevice phys,
    VkFormat format,
    VkFormatProperties2* pFormatProperties) {
    BifrostInstanceDispatch* inst = bifrost_get_instance_by_physdev(phys);
    if (!inst || !pFormatProperties) return;
    if (inst->GetPhysicalDeviceFormatProperties2) {
        inst->GetPhysicalDeviceFormatProperties2(phys, format, pFormatProperties);
    } else {
        inst->GetPhysicalDeviceFormatProperties(phys, format, &pFormatProperties->formatProperties);
    }
    if (is_mali_physdev(inst, phys)) {
        bifrost_spoof_format_props2(format, pFormatProperties);
    }
}

static VkResult VKAPI_CALL bifrost_EnumerateDeviceExtensionProperties(
    VkPhysicalDevice phys,
    const char* pLayerName,
    uint32_t* pPropertyCount,
    VkExtensionProperties* pProperties) {
    BifrostInstanceDispatch* inst = bifrost_get_instance_by_physdev(phys);
    if (!inst) return VK_ERROR_INITIALIZATION_FAILED;
    if (!is_mali_physdev(inst, phys)) {
        return inst->EnumerateDeviceExtensionProperties(phys, pLayerName, pPropertyCount, pProperties);
    }
    return bifrost_enumerate_device_extensions(inst, phys, pLayerName, pPropertyCount, pProperties);
}

static void sanitize_features_for_native(VkPhysicalDeviceFeatures* req, const VkPhysicalDeviceFeatures* native_f) {
    if (!native_f->textureCompressionBC) req->textureCompressionBC = VK_FALSE;
    if (!native_f->fillModeNonSolid)     req->fillModeNonSolid = VK_FALSE;
    if (!native_f->dualSrcBlend)         req->dualSrcBlend = VK_FALSE;
    if (!native_f->logicOp)              req->logicOp = VK_FALSE;
    if (!native_f->depthClamp)           req->depthClamp = VK_FALSE;
}

typedef struct PNextPatchUndo {
    VkBaseOutStructure* node;
    VkBaseOutStructure* orig_next;
} PNextPatchUndo;

static bool should_strip_device_pnext(
    VkStructureType sType,
    bool has_sync2,
    bool has_rob2,
    bool has_depth_clip,
    bool has_cbc,
    bool has_eds,
    bool has_timeline,
    bool has_dynamic_rendering) {
    if (sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES && !has_sync2) return true;
    if (sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT && !has_rob2) {
        atomic_fetch_add(&g_bifrost_telemetry.robustness2_stubbed, 1);
        return true;
    }
    if (sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT && !has_depth_clip) {
        atomic_fetch_add(&g_bifrost_telemetry.depth_clip_stubbed, 1);
        return true;
    }
    if (sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT && !has_cbc) {
        atomic_fetch_add(&g_bifrost_telemetry.custom_border_stubbed, 1);
        return true;
    }
    if (sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT && !has_eds) return true;
    /* Dynamic rendering features are emulated (variant); the native
     * driver must not see the feature struct when it lacks support. */
    if (sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES && !has_dynamic_rendering) return true;
    /* Timeline features are emulated (variant); the native driver must
     * not see the feature struct when it lacks timeline support. */
    if (sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES && !has_timeline) return true;
    return false;
}

static VkResult VKAPI_CALL bifrost_CreateDevice(
    VkPhysicalDevice physicalDevice,
    const VkDeviceCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkDevice* pDevice) {
    BifrostInstanceDispatch* inst = bifrost_get_instance_by_physdev(physicalDevice);
    if (!inst || !pCreateInfo || !pDevice) return VK_ERROR_INITIALIZATION_FAILED;

    PFN_vkGetDeviceProcAddr next_gdpa = NULL;
    VkLayerDeviceCreateInfo* chain_info = find_layer_device_link(pCreateInfo->pNext);
    if (chain_info && chain_info->u.pLayerInfo) {
        next_gdpa = chain_info->u.pLayerInfo->pfnNextGetDeviceProcAddr;
        chain_info->u.pLayerInfo = chain_info->u.pLayerInfo->pNext;
    }

    VkPhysicalDeviceProperties props;
    memset(&props, 0, sizeof(props));
    inst->GetPhysicalDeviceProperties(physicalDevice, &props);
    bool mali = (props.vendorID == BIFROST_VENDOR_ID_ARM) || g_bifrost_cfg.force_activate_non_mali;

    VkPhysicalDeviceFeatures native_feats;
    memset(&native_feats, 0, sizeof(native_feats));
    inst->GetPhysicalDeviceFeatures(physicalDevice, &native_feats);

    /* Query native extension list for Advertise & Strip + AFBC capability check */
    uint32_t nat_ext_cnt = 0;
    inst->EnumerateDeviceExtensionProperties(physicalDevice, NULL, &nat_ext_cnt, NULL);
    VkExtensionProperties* nat_exts = (VkExtensionProperties*)calloc(nat_ext_cnt + 1, sizeof(VkExtensionProperties));
    if (nat_exts && nat_ext_cnt > 0) {
        inst->EnumerateDeviceExtensionProperties(physicalDevice, NULL, &nat_ext_cnt, nat_exts);
    }

    bool has_fmt_list = false, has_cbc = false, has_sync2 = false, has_copy2 = false;
    bool has_rob2 = false, has_depth_clip = false, has_eds = false, has_timeline = false;
    bool has_dynamic_rendering = false;
    for (uint32_t i = 0; i < nat_ext_cnt; i++) {
        const char* en = nat_exts[i].extensionName;
        if (strcmp(en, "VK_KHR_image_format_list") == 0) has_fmt_list = true;
        else if (strcmp(en, "VK_EXT_custom_border_color") == 0) has_cbc = true;
        else if (strcmp(en, "VK_KHR_synchronization2") == 0) has_sync2 = true;
        else if (strcmp(en, "VK_KHR_copy_commands2") == 0) has_copy2 = true;
        else if (strcmp(en, "VK_EXT_robustness2") == 0) has_rob2 = true;
        else if (strcmp(en, "VK_EXT_depth_clip_enable") == 0) has_depth_clip = true;
        else if (strcmp(en, "VK_EXT_extended_dynamic_state") == 0) has_eds = true;
        else if (strcmp(en, "VK_KHR_timeline_semaphore") == 0) has_timeline = true;
        else if (strcmp(en, "VK_KHR_dynamic_rendering") == 0) has_dynamic_rendering = true;
    }
    if (VK_VERSION_MAJOR(props.apiVersion) > 1 ||
        (VK_VERSION_MAJOR(props.apiVersion) == 1 && VK_VERSION_MINOR(props.apiVersion) >= 2)) {
        has_fmt_list = true;
        has_timeline = true;
    }
    if (VK_VERSION_MAJOR(props.apiVersion) > 1 ||
        (VK_VERSION_MAJOR(props.apiVersion) == 1 && VK_VERSION_MINOR(props.apiVersion) >= 3)) {
        /* Dynamic rendering and extended dynamic state are core in 1.3. */
        has_dynamic_rendering = true;
        has_eds = true;
    }

    /* Honest mode: explicitly requesting an IMPOSSIBLE feature that the
     * driver does not provide natively is refused with a clear error,
     * instead of being stripped silently. Compat mode keeps 1.0.0 behavior. */
    if (mali && g_bifrost_cfg.spoof_mode == BIFROST_SPOOF_HONEST) {
        for (uint32_t i = 0; i < pCreateInfo->enabledExtensionCount; i++) {
            const char* req_ext = pCreateInfo->ppEnabledExtensionNames[i];
            const BifrostRegistryEntry* e = bifrost_registry_find_vk(req_ext);
            if (!e || e->cls != BIFROST_CLASS_IMPOSSIBLE) continue;
            bool native = false;
            for (uint32_t j = 0; j < nat_ext_cnt; j++) {
                if (strcmp(nat_exts[j].extensionName, req_ext) == 0) native = true;
            }
            if (!native) {
                bifrost_loge("Refusing vkCreateDevice: %s is class impossible (%s)", req_ext, e->note);
                free(nat_exts);
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }
        }
    }

    /* Strip emulated extensions & auto-enable VK_KHR_image_format_list when available on Mali */
    VkDeviceCreateInfo mod_ci = *pCreateInfo;
    const char** clean_exts = (const char**)calloc(pCreateInfo->enabledExtensionCount + 4, sizeof(char*));
    if (!clean_exts) {
        free(nat_exts);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    uint32_t clean_ext_cnt = 0;
    bool fmt_list_already_enabled = false;

    for (uint32_t i = 0; i < pCreateInfo->enabledExtensionCount; i++) {
        const char* req_ext = pCreateInfo->ppEnabledExtensionNames[i];
        bool natively_present = false;
        for (uint32_t j = 0; j < nat_ext_cnt; j++) {
            if (strcmp(nat_exts[j].extensionName, req_ext) == 0) {
                natively_present = true;
                break;
            }
        }
        if (natively_present) {
            clean_exts[clean_ext_cnt++] = req_ext;
            if (strcmp(req_ext, "VK_KHR_image_format_list") == 0) fmt_list_already_enabled = true;
        } else {
            bifrost_logi("Stripped emulated extension '%s' before native vkCreateDevice on %s", req_ext, props.deviceName);
        }
    }
    if (mali && has_fmt_list && !fmt_list_already_enabled &&
        !(VK_VERSION_MAJOR(props.apiVersion) == 1 && VK_VERSION_MINOR(props.apiVersion) >= 2)) {
        clean_exts[clean_ext_cnt++] = "VK_KHR_image_format_list";
    }
    mod_ci.enabledExtensionCount = clean_ext_cnt;
    mod_ci.ppEnabledExtensionNames = clean_exts;

    /* Sanitize spoofed feature bits before native vkCreateDevice */
    VkPhysicalDeviceFeatures clean_feats;
    if (pCreateInfo->pEnabledFeatures) {
        clean_feats = *pCreateInfo->pEnabledFeatures;
        sanitize_features_for_native(&clean_feats, &native_feats);
        mod_ci.pEnabledFeatures = &clean_feats;
    }

    /* Non-destructively filter pNext in BOTH VkLayer and vkshim modes, restoring caller links after CreateDevice */
    PNextPatchUndo undos[64];
    size_t undo_cnt = 0;
    VkPhysicalDeviceFeatures2 local_f2;
    memset(&local_f2, 0, sizeof(local_f2));

    VkBaseOutStructure head_sentinel;
    head_sentinel.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    head_sentinel.pNext = (VkBaseOutStructure*)pCreateInfo->pNext;

    VkBaseOutStructure* prev_kept = &head_sentinel;
    VkBaseOutStructure* cur = (VkBaseOutStructure*)pCreateInfo->pNext;
    while (cur) {
        VkBaseOutStructure* next = cur->pNext;
        if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) {
            local_f2 = *(const VkPhysicalDeviceFeatures2*)cur;
            sanitize_features_for_native(&local_f2.features, &native_feats);
            local_f2.pNext = next;
            if (prev_kept != &head_sentinel && undo_cnt < 64) {
                undos[undo_cnt].node = prev_kept;
                undos[undo_cnt].orig_next = prev_kept->pNext;
                undo_cnt++;
            }
            prev_kept->pNext = (VkBaseOutStructure*)&local_f2;
            prev_kept = (VkBaseOutStructure*)&local_f2;
        } else if (should_strip_device_pnext(cur->sType, has_sync2, has_rob2, has_depth_clip, has_cbc, has_eds, has_timeline, has_dynamic_rendering)) {
            if (prev_kept != &head_sentinel && prev_kept != (VkBaseOutStructure*)&local_f2 && undo_cnt < 64) {
                undos[undo_cnt].node = prev_kept;
                undos[undo_cnt].orig_next = prev_kept->pNext;
                undo_cnt++;
            }
            prev_kept->pNext = next;
        } else {
            if (prev_kept->pNext != cur) {
                if (prev_kept != &head_sentinel && prev_kept != (VkBaseOutStructure*)&local_f2 && undo_cnt < 64) {
                    undos[undo_cnt].node = prev_kept;
                    undos[undo_cnt].orig_next = prev_kept->pNext;
                    undo_cnt++;
                }
                prev_kept->pNext = cur;
            }
            prev_kept = cur;
        }
        cur = next;
    }
    mod_ci.pNext = head_sentinel.pNext;

    VkResult res = inst->CreateDevice(physicalDevice, &mod_ci, pAllocator, pDevice);

    /* Restore any mutated pNext pointers in reverse order so caller's pCreateInfo chain is 100% pristine */
    while (undo_cnt > 0) {
        undo_cnt--;
        undos[undo_cnt].node->pNext = undos[undo_cnt].orig_next;
    }
    free(clean_exts);
    free(nat_exts);
    if (res != VK_SUCCESS) return res;

    if (!next_gdpa) {
        next_gdpa = (PFN_vkGetDeviceProcAddr)inst->GetInstanceProcAddr(inst->instance, "vkGetDeviceProcAddr");
    }
    if (!next_gdpa) return VK_ERROR_INITIALIZATION_FAILED;

    BifrostDeviceDispatch* dev = (BifrostDeviceDispatch*)calloc(1, sizeof(BifrostDeviceDispatch));
    if (!dev) return VK_ERROR_OUT_OF_HOST_MEMORY;

    dev->device = *pDevice;
    dev->physical_device = physicalDevice;
    dev->instance_dispatch = inst;
    dev->is_mali = mali;
    dev->vendor_id = props.vendorID;
    dev->device_id = props.deviceID;
    dev->driver_version = props.driverVersion;
    dev->api_version = props.apiVersion;
    dev->limits = props.limits;
    strncpy(dev->device_name, props.deviceName, sizeof(dev->device_name) - 1);
    dev->native_features = native_feats;
    dev->has_native_image_format_list = has_fmt_list;
    dev->has_native_custom_border_color = has_cbc;
    dev->has_native_sync2 = has_sync2;
    dev->has_native_copy2 = has_copy2;
    dev->has_native_timeline_semaphore = has_timeline;
    dev->has_native_dynamic_rendering = has_dynamic_rendering;
    dev->has_native_extended_dynamic_state = has_eds;
    inst->GetPhysicalDeviceMemoryProperties(physicalDevice, &dev->mem_props);

    for (uint32_t m = 0; m < dev->mem_props.memoryTypeCount; m++) {
        VkFlags pf = dev->mem_props.memoryTypes[m].propertyFlags;
        if ((pf & (VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)) ==
            (VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)) {
            dev->lazy_memory_type_mask |= (1U << m);
        }
    }

    VkFormatProperties fp_rgb9e5 = {0}, fp_rgba16f = {0};
    inst->GetPhysicalDeviceFormatProperties(physicalDevice, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, &fp_rgb9e5);
    inst->GetPhysicalDeviceFormatProperties(physicalDevice, VK_FORMAT_R16G16B16A16_SFLOAT, &fp_rgba16f);
    VkFlags req_hdr = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    dev->supports_rgb9e5_sampled  = ((fp_rgb9e5.optimalTilingFeatures & req_hdr) == req_hdr);
    dev->supports_rgba16f_sampled = ((fp_rgba16f.optimalTilingFeatures & req_hdr) == req_hdr);

    if (pCreateInfo->queueCreateInfoCount > 0 && pCreateInfo->pQueueCreateInfos) {
        dev->graphics_queue_family = pCreateInfo->pQueueCreateInfos[0].queueFamilyIndex;
    }

    #define LOAD_DEV_FN(field, name) dev->field = (PFN_vk##field)next_gdpa(*pDevice, name)
    dev->GetDeviceProcAddr = next_gdpa;
    LOAD_DEV_FN(DestroyDevice, "vkDestroyDevice");
    LOAD_DEV_FN(GetDeviceQueue, "vkGetDeviceQueue");
    LOAD_DEV_FN(QueueSubmit, "vkQueueSubmit");
    LOAD_DEV_FN(QueueSubmit2KHR, "vkQueueSubmit2KHR");
    if (!dev->QueueSubmit2KHR) LOAD_DEV_FN(QueueSubmit2KHR, "vkQueueSubmit2");
    LOAD_DEV_FN(QueueWaitIdle, "vkQueueWaitIdle");
    LOAD_DEV_FN(DeviceWaitIdle, "vkDeviceWaitIdle");
    LOAD_DEV_FN(AllocateMemory, "vkAllocateMemory");
    LOAD_DEV_FN(FreeMemory, "vkFreeMemory");
    LOAD_DEV_FN(MapMemory, "vkMapMemory");
    LOAD_DEV_FN(UnmapMemory, "vkUnmapMemory");
    LOAD_DEV_FN(FlushMappedMemoryRanges, "vkFlushMappedMemoryRanges");
    LOAD_DEV_FN(InvalidateMappedMemoryRanges, "vkInvalidateMappedMemoryRanges");
    LOAD_DEV_FN(BindBufferMemory, "vkBindBufferMemory");
    LOAD_DEV_FN(BindBufferMemory2, "vkBindBufferMemory2");
    if (!dev->BindBufferMemory2) LOAD_DEV_FN(BindBufferMemory2, "vkBindBufferMemory2KHR");
    LOAD_DEV_FN(BindImageMemory, "vkBindImageMemory");
    LOAD_DEV_FN(BindImageMemory2, "vkBindImageMemory2");
    if (!dev->BindImageMemory2) LOAD_DEV_FN(BindImageMemory2, "vkBindImageMemory2KHR");
    LOAD_DEV_FN(GetBufferMemoryRequirements, "vkGetBufferMemoryRequirements");
    LOAD_DEV_FN(GetBufferMemoryRequirements2, "vkGetBufferMemoryRequirements2");
    if (!dev->GetBufferMemoryRequirements2) LOAD_DEV_FN(GetBufferMemoryRequirements2, "vkGetBufferMemoryRequirements2KHR");
    LOAD_DEV_FN(GetImageMemoryRequirements, "vkGetImageMemoryRequirements");
    LOAD_DEV_FN(GetImageMemoryRequirements2, "vkGetImageMemoryRequirements2");
    if (!dev->GetImageMemoryRequirements2) LOAD_DEV_FN(GetImageMemoryRequirements2, "vkGetImageMemoryRequirements2KHR");
    LOAD_DEV_FN(CreateSemaphore, "vkCreateSemaphore");
    LOAD_DEV_FN(DestroySemaphore, "vkDestroySemaphore");
    LOAD_DEV_FN(WaitSemaphores, "vkWaitSemaphores");
    if (!dev->WaitSemaphores) LOAD_DEV_FN(WaitSemaphores, "vkWaitSemaphoresKHR");
    LOAD_DEV_FN(SignalSemaphore, "vkSignalSemaphore");
    if (!dev->SignalSemaphore) LOAD_DEV_FN(SignalSemaphore, "vkSignalSemaphoreKHR");
    LOAD_DEV_FN(GetSemaphoreCounterValue, "vkGetSemaphoreCounterValue");
    if (!dev->GetSemaphoreCounterValue) LOAD_DEV_FN(GetSemaphoreCounterValue, "vkGetSemaphoreCounterValueKHR");
    LOAD_DEV_FN(CreateFence, "vkCreateFence");
    LOAD_DEV_FN(DestroyFence, "vkDestroyFence");
    LOAD_DEV_FN(ResetFences, "vkResetFences");
    LOAD_DEV_FN(GetFenceStatus, "vkGetFenceStatus");
    LOAD_DEV_FN(WaitForFences, "vkWaitForFences");
    LOAD_DEV_FN(CreateBuffer, "vkCreateBuffer");
    LOAD_DEV_FN(DestroyBuffer, "vkDestroyBuffer");
    LOAD_DEV_FN(CreateImage, "vkCreateImage");
    LOAD_DEV_FN(DestroyImage, "vkDestroyImage");
    LOAD_DEV_FN(CreateImageView, "vkCreateImageView");
    LOAD_DEV_FN(DestroyImageView, "vkDestroyImageView");
    LOAD_DEV_FN(CreateShaderModule, "vkCreateShaderModule");
    LOAD_DEV_FN(DestroyShaderModule, "vkDestroyShaderModule");
    LOAD_DEV_FN(CreatePipelineLayout, "vkCreatePipelineLayout");
    LOAD_DEV_FN(DestroyPipelineLayout, "vkDestroyPipelineLayout");
    LOAD_DEV_FN(CreateRenderPass, "vkCreateRenderPass");
    LOAD_DEV_FN(DestroyRenderPass, "vkDestroyRenderPass");
    LOAD_DEV_FN(CreateFramebuffer, "vkCreateFramebuffer");
    LOAD_DEV_FN(DestroyFramebuffer, "vkDestroyFramebuffer");
    LOAD_DEV_FN(CreateGraphicsPipelines, "vkCreateGraphicsPipelines");
    LOAD_DEV_FN(CreateComputePipelines, "vkCreateComputePipelines");
    LOAD_DEV_FN(DestroyPipeline, "vkDestroyPipeline");
    LOAD_DEV_FN(CreateDescriptorSetLayout, "vkCreateDescriptorSetLayout");
    LOAD_DEV_FN(DestroyDescriptorSetLayout, "vkDestroyDescriptorSetLayout");
    LOAD_DEV_FN(CreateDescriptorPool, "vkCreateDescriptorPool");
    LOAD_DEV_FN(DestroyDescriptorPool, "vkDestroyDescriptorPool");
    LOAD_DEV_FN(ResetDescriptorPool, "vkResetDescriptorPool");
    LOAD_DEV_FN(AllocateDescriptorSets, "vkAllocateDescriptorSets");
    LOAD_DEV_FN(UpdateDescriptorSets, "vkUpdateDescriptorSets");
    LOAD_DEV_FN(CreateSampler, "vkCreateSampler");
    LOAD_DEV_FN(DestroySampler, "vkDestroySampler");
    LOAD_DEV_FN(CreateCommandPool, "vkCreateCommandPool");
    LOAD_DEV_FN(DestroyCommandPool, "vkDestroyCommandPool");
    LOAD_DEV_FN(ResetCommandPool, "vkResetCommandPool");
    LOAD_DEV_FN(AllocateCommandBuffers, "vkAllocateCommandBuffers");
    LOAD_DEV_FN(FreeCommandBuffers, "vkFreeCommandBuffers");
    LOAD_DEV_FN(BeginCommandBuffer, "vkBeginCommandBuffer");
    LOAD_DEV_FN(EndCommandBuffer, "vkEndCommandBuffer");
    LOAD_DEV_FN(ResetCommandBuffer, "vkResetCommandBuffer");
    LOAD_DEV_FN(CmdBeginRenderPass, "vkCmdBeginRenderPass");
    LOAD_DEV_FN(CmdEndRenderPass, "vkCmdEndRenderPass");
    LOAD_DEV_FN(CmdBeginRendering, "vkCmdBeginRendering");
    if (!dev->CmdBeginRendering) LOAD_DEV_FN(CmdBeginRendering, "vkCmdBeginRenderingKHR");
    LOAD_DEV_FN(CmdEndRendering, "vkCmdEndRendering");
    if (!dev->CmdEndRendering) LOAD_DEV_FN(CmdEndRendering, "vkCmdEndRenderingKHR");
    LOAD_DEV_FN(CmdSetCullMode, "vkCmdSetCullMode");
    if (!dev->CmdSetCullMode) LOAD_DEV_FN(CmdSetCullMode, "vkCmdSetCullModeEXT");
    LOAD_DEV_FN(CmdSetFrontFace, "vkCmdSetFrontFace");
    if (!dev->CmdSetFrontFace) LOAD_DEV_FN(CmdSetFrontFace, "vkCmdSetFrontFaceEXT");
    LOAD_DEV_FN(CmdSetPrimitiveTopology, "vkCmdSetPrimitiveTopology");
    if (!dev->CmdSetPrimitiveTopology) LOAD_DEV_FN(CmdSetPrimitiveTopology, "vkCmdSetPrimitiveTopologyEXT");
    LOAD_DEV_FN(CmdSetViewportWithCount, "vkCmdSetViewportWithCount");
    if (!dev->CmdSetViewportWithCount) LOAD_DEV_FN(CmdSetViewportWithCount, "vkCmdSetViewportWithCountEXT");
    LOAD_DEV_FN(CmdSetScissorWithCount, "vkCmdSetScissorWithCount");
    if (!dev->CmdSetScissorWithCount) LOAD_DEV_FN(CmdSetScissorWithCount, "vkCmdSetScissorWithCountEXT");
    LOAD_DEV_FN(CmdBindVertexBuffers, "vkCmdBindVertexBuffers");
    LOAD_DEV_FN(CmdBindVertexBuffers2, "vkCmdBindVertexBuffers2");
    if (!dev->CmdBindVertexBuffers2) LOAD_DEV_FN(CmdBindVertexBuffers2, "vkCmdBindVertexBuffers2EXT");
    LOAD_DEV_FN(CmdSetDepthTestEnable, "vkCmdSetDepthTestEnable");
    if (!dev->CmdSetDepthTestEnable) LOAD_DEV_FN(CmdSetDepthTestEnable, "vkCmdSetDepthTestEnableEXT");
    LOAD_DEV_FN(CmdSetDepthWriteEnable, "vkCmdSetDepthWriteEnable");
    if (!dev->CmdSetDepthWriteEnable) LOAD_DEV_FN(CmdSetDepthWriteEnable, "vkCmdSetDepthWriteEnableEXT");
    LOAD_DEV_FN(CmdSetDepthCompareOp, "vkCmdSetDepthCompareOp");
    if (!dev->CmdSetDepthCompareOp) LOAD_DEV_FN(CmdSetDepthCompareOp, "vkCmdSetDepthCompareOpEXT");
    LOAD_DEV_FN(CmdSetDepthBoundsTestEnable, "vkCmdSetDepthBoundsTestEnable");
    if (!dev->CmdSetDepthBoundsTestEnable) LOAD_DEV_FN(CmdSetDepthBoundsTestEnable, "vkCmdSetDepthBoundsTestEnableEXT");
    LOAD_DEV_FN(CmdSetStencilTestEnable, "vkCmdSetStencilTestEnable");
    if (!dev->CmdSetStencilTestEnable) LOAD_DEV_FN(CmdSetStencilTestEnable, "vkCmdSetStencilTestEnableEXT");
    LOAD_DEV_FN(CmdSetStencilOp, "vkCmdSetStencilOp");
    if (!dev->CmdSetStencilOp) LOAD_DEV_FN(CmdSetStencilOp, "vkCmdSetStencilOpEXT");
    LOAD_DEV_FN(CmdSetStencilCompareMask, "vkCmdSetStencilCompareMask");
    LOAD_DEV_FN(CmdSetStencilWriteMask, "vkCmdSetStencilWriteMask");
    LOAD_DEV_FN(CmdSetStencilReference, "vkCmdSetStencilReference");
    LOAD_DEV_FN(CmdSetViewport, "vkCmdSetViewport");
    LOAD_DEV_FN(CmdSetScissor, "vkCmdSetScissor");
    LOAD_DEV_FN(CmdDraw, "vkCmdDraw");
    LOAD_DEV_FN(CmdBindPipeline, "vkCmdBindPipeline");
    LOAD_DEV_FN(CmdBindDescriptorSets, "vkCmdBindDescriptorSets");
    LOAD_DEV_FN(CmdPushConstants, "vkCmdPushConstants");
    LOAD_DEV_FN(CmdDispatch, "vkCmdDispatch");
    LOAD_DEV_FN(CmdCopyBuffer, "vkCmdCopyBuffer");
    LOAD_DEV_FN(CmdCopyImage, "vkCmdCopyImage");
    LOAD_DEV_FN(CmdBlitImage, "vkCmdBlitImage");
    LOAD_DEV_FN(CmdResolveImage, "vkCmdResolveImage");
    LOAD_DEV_FN(CmdCopyBufferToImage, "vkCmdCopyBufferToImage");
    LOAD_DEV_FN(CmdCopyImageToBuffer, "vkCmdCopyImageToBuffer");
    LOAD_DEV_FN(CmdPipelineBarrier, "vkCmdPipelineBarrier");
    LOAD_DEV_FN(CmdSetEvent, "vkCmdSetEvent");
    LOAD_DEV_FN(CmdResetEvent, "vkCmdResetEvent");
    LOAD_DEV_FN(CmdWaitEvents, "vkCmdWaitEvents");
    LOAD_DEV_FN(CmdWriteTimestamp, "vkCmdWriteTimestamp");
    LOAD_DEV_FN(CreateSwapchainKHR, "vkCreateSwapchainKHR");
    LOAD_DEV_FN(DestroySwapchainKHR, "vkDestroySwapchainKHR");
    LOAD_DEV_FN(GetSwapchainImagesKHR, "vkGetSwapchainImagesKHR");
    LOAD_DEV_FN(QueuePresentKHR, "vkQueuePresentKHR");
    #undef LOAD_DEV_FN

    void* old_dev = NULL;
    bifrost_map_set(&g_device_map, bifrost_ptr_key(*pDevice), dev, &old_dev);
    free(old_dev);

    /* Pre-register all created VkQueues so QueueSubmit/QueueSubmit2/QueueWaitIdle always resolve O(1) */
    if (dev->GetDeviceQueue && pCreateInfo->pQueueCreateInfos) {
        for (uint32_t qf = 0; qf < pCreateInfo->queueCreateInfoCount; qf++) {
            const VkDeviceQueueCreateInfo* qinfo = &pCreateInfo->pQueueCreateInfos[qf];
            if (qinfo->flags == 0) {
                for (uint32_t qi = 0; qi < qinfo->queueCount; qi++) {
                    VkQueue q = VK_NULL_HANDLE;
                    dev->GetDeviceQueue(*pDevice, qinfo->queueFamilyIndex, qi, &q);
                    if (q) bifrost_map_set(&g_queue_map, bifrost_ptr_key(q), dev, NULL);
                }
            }
        }
    }

    if (dev->is_mali) {
        bifrost_tbdr_init_device(dev);
        bifrost_bcn_init_device(dev);
        bifrost_timeline_device_init(dev);
        bifrost_dynamic_device_init(dev);
        bifrost_logi("Bound Bifröst v%s bridge to %s (API %u.%u.%u, AFBC fmt_list=%d, lazy_sram_mask=0x%x)",
            BIFROST_VERSION_STRING,
            dev->device_name,
            VK_VERSION_MAJOR(dev->api_version),
            VK_VERSION_MINOR(dev->api_version),
            VK_VERSION_PATCH(dev->api_version),
            dev->has_native_image_format_list ? 1 : 0,
            dev->lazy_memory_type_mask);
    }

    return VK_SUCCESS;
}

static bool cleanup_cmdbuf_for_dev_pred(uint64_t key, void* value, void* user_data) {
    (void)key;
    BifrostCmdBufState* st = (BifrostCmdBufState*)value;
    if (st && st->dev == (BifrostDeviceDispatch*)user_data) {
        bifrost_dynamic_cmdbuf_free(st->dev, st->cmd);
        bifrost_bcn_on_cmdbuf_free(st->dev, st);
        free(st);
        return true;
    }
    return false;
}

static bool cleanup_queue_for_dev_pred(uint64_t key, void* value, void* user_data) {
    (void)key;
    return value == user_data;
}

/* Device-level Intercepts */
static void VKAPI_CALL bifrost_DestroyDevice(VkDevice device, const VkAllocationCallbacks* pAllocator) {
    if (!device) return;
    ensure_maps_init();
    BifrostDeviceDispatch* dev = (BifrostDeviceDispatch*)bifrost_map_remove(&g_device_map, bifrost_ptr_key(device));
    if (!dev) return;

    if (dev->DeviceWaitIdle) dev->DeviceWaitIdle(device);
    bifrost_bcn_poll_fences(dev, true);
    bifrost_export_telemetry(dev);

    bifrost_map_remove_if(&g_cmdbuf_map, cleanup_cmdbuf_for_dev_pred, dev);
    bifrost_map_remove_if(&g_queue_map, cleanup_queue_for_dev_pred, dev);

    bifrost_dynamic_device_destroy(dev);
    bifrost_timeline_device_destroy(dev);
    bifrost_bcn_destroy_device(dev);
    bifrost_tbdr_destroy_device(dev);

    PFN_vkDestroyDevice destroy_fn = dev->DestroyDevice;
    free(dev);
    if (destroy_fn) destroy_fn(device, pAllocator);
}

static void VKAPI_CALL bifrost_GetDeviceQueue(
    VkDevice device,
    uint32_t queueFamilyIndex,
    uint32_t queueIndex,
    VkQueue* pQueue) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev || !pQueue) return;
    dev->GetDeviceQueue(device, queueFamilyIndex, queueIndex, pQueue);
    if (*pQueue) {
        bifrost_map_set(&g_queue_map, bifrost_ptr_key(*pQueue), dev, NULL);
    }
}

/* Governor present hook: timestamps feed the fidelity policy core.
 * Passthrough result is the driver's, untouched. */
static VkResult VKAPI_CALL bifrost_QueuePresentKHR(
    VkQueue queue, const VkPresentInfoKHR* pPresentInfo) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_queue(queue);
    if (!dev || !dev->QueuePresentKHR) return VK_ERROR_DEVICE_LOST;
    VkResult r = dev->QueuePresentKHR(queue, pPresentInfo);
    if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) bifrost_governor_layer_feed_present();
    return r;
}

static VkResult VKAPI_CALL bifrost_QueueSubmit(
    VkQueue queue,
    uint32_t submitCount,
    const VkSubmitInfo* pSubmits,
    VkFence fence) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_queue(queue);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    bifrost_governor_layer_feed_submit();

    VkFence effective_fence = fence;
    if (dev->is_mali) {
        uint32_t total_cmds = 0;
        for (uint32_t i = 0; i < submitCount; i++) {
            total_cmds += pSubmits[i].commandBufferCount;
        }
        VkCommandBuffer stack_cmds[64];
        VkCommandBuffer* all_cmds = (total_cmds <= 64)
            ? stack_cmds
            : (VkCommandBuffer*)malloc(total_cmds * sizeof(VkCommandBuffer));
        if (all_cmds) {
            uint32_t cur = 0;
            for (uint32_t i = 0; i < submitCount; i++) {
                for (uint32_t c = 0; c < pSubmits[i].commandBufferCount; c++) {
                    all_cmds[cur++] = pSubmits[i].pCommandBuffers[c];
                }
            }
            bifrost_bcn_on_queue_submit(dev, queue, total_cmds, all_cmds, fence, &effective_fence);
            if (all_cmds != stack_cmds) free(all_cmds);
        }
    }

    /* Emulated timeline semaphores in a classic submit: values ride in
     * VkTimelineSemaphoreSubmitInfo. Translate the whole batch so fake
     * handles never reach the driver; binary-only batches pass through. */
    if (dev->timeline_ctx && submitCount > 0 && pSubmits) {
        uint32_t total_waits = 0, total_sigs = 0;
        for (uint32_t i = 0; i < submitCount; i++) {
            total_waits += pSubmits[i].waitSemaphoreCount;
            total_sigs += pSubmits[i].signalSemaphoreCount;
        }
        BifrostTimelineSubmitDesc* descs =
            (BifrostTimelineSubmitDesc*)calloc(submitCount, sizeof(BifrostTimelineSubmitDesc));
        BifrostTimelineSemValue* waits =
            (BifrostTimelineSemValue*)calloc(total_waits ? total_waits : 1, sizeof(BifrostTimelineSemValue));
        BifrostTimelineSemValue* sigs =
            (BifrostTimelineSemValue*)calloc(total_sigs ? total_sigs : 1, sizeof(BifrostTimelineSemValue));
        if (!descs || !waits || !sigs) {
            free(sigs); free(waits); free(descs);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        uint32_t w_cur = 0, s_cur = 0;
        for (uint32_t i = 0; i < submitCount; i++) {
            const VkTimelineSemaphoreSubmitInfo* tsi = NULL;
            for (const VkBaseInStructure* cur = (const VkBaseInStructure*)pSubmits[i].pNext; cur; cur = cur->pNext) {
                if (cur->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO) {
                    tsi = (const VkTimelineSemaphoreSubmitInfo*)cur;
                }
            }
            descs[i].wait_count = pSubmits[i].waitSemaphoreCount;
            descs[i].waits = &waits[w_cur];
            for (uint32_t w = 0; w < descs[i].wait_count; w++, w_cur++) {
                waits[w_cur].semaphore = pSubmits[i].pWaitSemaphores[w];
                waits[w_cur].stage_mask =
                    pSubmits[i].pWaitDstStageMask ? pSubmits[i].pWaitDstStageMask[w] : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
                waits[w_cur].value =
                    (tsi && w < tsi->waitSemaphoreValueCount && tsi->pWaitSemaphoreValues)
                        ? tsi->pWaitSemaphoreValues[w] : 0;
            }
            descs[i].cmd_count = pSubmits[i].commandBufferCount;
            descs[i].cmds = pSubmits[i].pCommandBuffers;
            descs[i].signal_count = pSubmits[i].signalSemaphoreCount;
            descs[i].signals = &sigs[s_cur];
            for (uint32_t sg = 0; sg < descs[i].signal_count; sg++, s_cur++) {
                sigs[s_cur].semaphore = pSubmits[i].pSignalSemaphores[sg];
                sigs[s_cur].value =
                    (tsi && sg < tsi->signalSemaphoreValueCount && tsi->pSignalSemaphoreValues)
                        ? tsi->pSignalSemaphoreValues[sg] : 0;
            }
        }
        bool needs = bifrost_timeline_submit_needs_translation(dev, submitCount, descs);
        VkResult tr = VK_SUCCESS;
        if (needs) tr = bifrost_timeline_queue_submit(dev, queue, submitCount, descs, effective_fence);
        free(sigs); free(waits); free(descs);
        if (needs) return tr;
    }
    return dev->QueueSubmit(queue, submitCount, pSubmits, effective_fence);
}

/* Timeline semaphore entry points: emulated when the driver lacks native
 * support, pass-through otherwise. */
static VkResult VKAPI_CALL bifrost_CreateSemaphore(
    VkDevice device, const VkSemaphoreCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator, VkSemaphore* pSemaphore) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev || !pCreateInfo || !pSemaphore) return VK_ERROR_DEVICE_LOST;
    return bifrost_timeline_create_semaphore(dev, pCreateInfo, pAllocator, pSemaphore);
}

static void VKAPI_CALL bifrost_DestroySemaphore(
    VkDevice device, VkSemaphore semaphore, const VkAllocationCallbacks* pAllocator) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev || semaphore == VK_NULL_HANDLE) return;
    if (bifrost_timeline_destroy_semaphore(dev, semaphore)) return;
    dev->DestroySemaphore(device, semaphore, pAllocator);
}

static VkResult VKAPI_CALL bifrost_WaitSemaphores(
    VkDevice device, const VkSemaphoreWaitInfo* pWaitInfo, uint64_t timeout) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    return bifrost_timeline_wait_semaphores(dev, pWaitInfo, timeout);
}

static VkResult VKAPI_CALL bifrost_SignalSemaphore(
    VkDevice device, const VkSemaphoreSignalInfo* pSignalInfo) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    return bifrost_timeline_signal_semaphore(dev, pSignalInfo);
}

static VkResult VKAPI_CALL bifrost_GetSemaphoreCounterValue(
    VkDevice device, VkSemaphore semaphore, uint64_t* pValue) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev || !pValue) return VK_ERROR_DEVICE_LOST;
    return bifrost_timeline_get_counter(dev, semaphore, pValue);
}

static VkResult VKAPI_CALL bifrost_QueueWaitIdle(VkQueue queue) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_queue(queue);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    VkResult r = dev->QueueWaitIdle(queue);
    if (r == VK_SUCCESS && dev->is_mali) {
        bifrost_bcn_poll_fences(dev, true);
    }
    return r;
}

static VkResult VKAPI_CALL bifrost_DeviceWaitIdle(VkDevice device) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    VkResult r = dev->DeviceWaitIdle(device);
    if (r == VK_SUCCESS) {
        if (dev->is_mali) bifrost_bcn_poll_fences(dev, true);
        bifrost_export_telemetry(dev);
    }
    return r;
}

static VkResult VKAPI_CALL bifrost_WaitForFences(
    VkDevice device,
    uint32_t fenceCount,
    const VkFence* pFences,
    VkBool32 waitAll,
    uint64_t timeout) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    VkResult r = dev->WaitForFences(device, fenceCount, pFences, waitAll, timeout);
    if (r == VK_SUCCESS && dev->is_mali) {
        if (waitAll && pFences) {
            for (uint32_t i = 0; i < fenceCount; i++) {
                bifrost_bcn_on_fence_destroyed_or_reset(dev, pFences[i], true);
            }
        }
        bifrost_bcn_poll_fences(dev, false);
    }
    return r;
}

static VkResult VKAPI_CALL bifrost_GetFenceStatus(VkDevice device, VkFence fence) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    VkResult r = dev->GetFenceStatus(device, fence);
    if (r == VK_SUCCESS && dev->is_mali) {
        bifrost_bcn_on_fence_destroyed_or_reset(dev, fence, true);
        bifrost_bcn_poll_fences(dev, false);
    }
    return r;
}

static VkResult VKAPI_CALL bifrost_ResetFences(VkDevice device, uint32_t fenceCount, const VkFence* pFences) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    if (dev->is_mali && pFences) {
        /* Per Vulkan spec, an app may only reset fences that are not in-flight (already signaled) */
        for (uint32_t i = 0; i < fenceCount; i++) {
            bifrost_bcn_on_fence_destroyed_or_reset(dev, pFences[i], true);
        }
    }
    return dev->ResetFences(device, fenceCount, pFences);
}

static void VKAPI_CALL bifrost_DestroyFence(VkDevice device, VkFence fence, const VkAllocationCallbacks* pAllocator) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return;
    if (dev->is_mali && fence) {
        bool sig = (dev->GetFenceStatus(device, fence) == VK_SUCCESS);
        bifrost_bcn_on_fence_destroyed_or_reset(dev, fence, sig);
    }
    dev->DestroyFence(device, fence, pAllocator);
}

static VkResult VKAPI_CALL bifrost_AllocateMemory(
    VkDevice device,
    const VkMemoryAllocateInfo* pAllocateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkDeviceMemory* pMemory) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev || !pAllocateInfo || !pMemory) return VK_ERROR_DEVICE_LOST;
    VkResult res = bifrost_tbdr_allocate_memory(dev, pAllocateInfo, pAllocator, pMemory);
    if (res == VK_SUCCESS && dev->is_mali) {
        bifrost_bcn_track_alloc_memory(dev, *pMemory, pAllocateInfo->allocationSize, pAllocateInfo->memoryTypeIndex);
    }
    return res;
}

static void VKAPI_CALL bifrost_FreeMemory(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks* pAllocator) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return;
    if (dev->is_mali && memory) {
        bifrost_bcn_track_free_memory(dev, memory);
    }
    dev->FreeMemory(device, memory, pAllocator);
}

static VkResult VKAPI_CALL bifrost_CreateBuffer(
    VkDevice device,
    const VkBufferCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkBuffer* pBuffer) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev || !pCreateInfo || !pBuffer) return VK_ERROR_DEVICE_LOST;
    VkBufferCreateInfo mod = *pCreateInfo;
    /* Ensure staging buffers can be read zero-copy by our Valhall Warp-16 BCn compute shaders */
    if (dev->is_mali && (mod.usage & VK_BUFFER_USAGE_TRANSFER_SRC_BIT) != 0) {
        mod.usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    }
    VkResult res = dev->CreateBuffer(device, &mod, pAllocator, pBuffer);
    if (res == VK_SUCCESS && dev->is_mali && (pCreateInfo->usage & VK_BUFFER_USAGE_TRANSFER_SRC_BIT) != 0) {
        bifrost_bcn_track_buffer(dev, *pBuffer, pCreateInfo->size);
    }
    return res;
}

static void VKAPI_CALL bifrost_DestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks* pAllocator) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return;
    bifrost_bcn_untrack_buffer(dev, buffer);
    dev->DestroyBuffer(device, buffer, pAllocator);
}

static VkResult VKAPI_CALL bifrost_BindBufferMemory(
    VkDevice device,
    VkBuffer buffer,
    VkDeviceMemory memory,
    VkDeviceSize memoryOffset) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    VkResult res = dev->BindBufferMemory(device, buffer, memory, memoryOffset);
    if (res == VK_SUCCESS && dev->is_mali) {
        bifrost_bcn_bind_buffer(dev, buffer, memory, memoryOffset);
    }
    return res;
}

static VkResult VKAPI_CALL bifrost_BindBufferMemory2(
    VkDevice device,
    uint32_t bindInfoCount,
    const VkBindBufferMemoryInfo* pBindInfos) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev || !dev->BindBufferMemory2) return VK_ERROR_DEVICE_LOST;
    VkResult res = dev->BindBufferMemory2(device, bindInfoCount, pBindInfos);
    if (res == VK_SUCCESS && dev->is_mali && pBindInfos) {
        for (uint32_t i = 0; i < bindInfoCount; i++) {
            bifrost_bcn_bind_buffer(dev, pBindInfos[i].buffer, pBindInfos[i].memory, pBindInfos[i].memoryOffset);
        }
    }
    return res;
}

static VkResult VKAPI_CALL bifrost_MapMemory(
    VkDevice device,
    VkDeviceMemory memory,
    VkDeviceSize offset,
    VkDeviceSize size,
    VkFlags flags,
    void** ppData) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    VkResult res = dev->MapMemory(device, memory, offset, size, flags, ppData);
    if (res == VK_SUCCESS && dev->is_mali && ppData && *ppData) {
        bifrost_bcn_track_map(dev, memory, offset, size, *ppData);
    }
    return res;
}

static void VKAPI_CALL bifrost_UnmapMemory(VkDevice device, VkDeviceMemory memory) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return;
    if (dev->is_mali) bifrost_bcn_track_unmap(dev, memory);
    dev->UnmapMemory(device, memory);
}

static VkResult VKAPI_CALL bifrost_CreateImage(
    VkDevice device,
    const VkImageCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkImage* pImage) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    VkResult res = bifrost_afbc_create_image(dev, pCreateInfo, pAllocator, pImage);
    if (res == VK_SUCCESS && pCreateInfo && pImage) {
        bifrost_dynamic_track_image(dev, *pImage, pCreateInfo->format, pCreateInfo->samples);
    }
    return res;
}

static void VKAPI_CALL bifrost_DestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks* pAllocator) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return;
    if (dev->is_mali) {
        bifrost_bcn_unregister_image(dev, image);
        bifrost_tbdr_on_destroy_image(dev, image);
        bifrost_dynamic_untrack_image(dev, image);
    }
    dev->DestroyImage(device, image, pAllocator);
}

static void VKAPI_CALL bifrost_GetImageMemoryRequirements(
    VkDevice device,
    VkImage image,
    VkMemoryRequirements* pMemoryRequirements) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev || !pMemoryRequirements) return;
    dev->GetImageMemoryRequirements(device, image, pMemoryRequirements);
    if (dev->is_mali) {
        bifrost_tbdr_filter_image_mem_reqs(dev, image, pMemoryRequirements);
    }
}

static void VKAPI_CALL bifrost_GetImageMemoryRequirements2(
    VkDevice device,
    const VkImageMemoryRequirementsInfo2* pInfo,
    VkMemoryRequirements2* pMemoryRequirements) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev || !pInfo || !pMemoryRequirements) return;
    if (dev->GetImageMemoryRequirements2) {
        dev->GetImageMemoryRequirements2(device, pInfo, pMemoryRequirements);
    } else {
        dev->GetImageMemoryRequirements(device, pInfo->image, &pMemoryRequirements->memoryRequirements);
    }
    if (dev->is_mali) {
        bifrost_tbdr_filter_image_mem_reqs(dev, pInfo->image, &pMemoryRequirements->memoryRequirements);
    }
}

static VkResult VKAPI_CALL bifrost_BindImageMemory(
    VkDevice device,
    VkImage image,
    VkDeviceMemory memory,
    VkDeviceSize memoryOffset) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    return bifrost_tbdr_bind_image_memory(dev, image, memory, memoryOffset);
}

static VkResult VKAPI_CALL bifrost_BindImageMemory2(
    VkDevice device,
    uint32_t bindInfoCount,
    const VkBindImageMemoryInfo* pBindInfos) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev || !dev->BindImageMemory2) return VK_ERROR_DEVICE_LOST;
    VkResult res = dev->BindImageMemory2(device, bindInfoCount, pBindInfos);
    if (res == VK_SUCCESS && dev->is_mali && pBindInfos) {
        for (uint32_t i = 0; i < bindInfoCount; i++) {
            /* Update transient Tile-SRAM telemetry if bound to LAZILY_ALLOCATED memory */
            (void)bifrost_tbdr_is_swapchain_image(dev, pBindInfos[i].image);
        }
    }
    return res;
}

static VkResult VKAPI_CALL bifrost_CreateImageView(
    VkDevice device,
    const VkImageViewCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkImageView* pView) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    VkResult res = bifrost_afbc_create_image_view(dev, pCreateInfo, pAllocator, pView);
    if (res == VK_SUCCESS && pCreateInfo && pView) {
        bifrost_dynamic_track_view(dev, *pView, pCreateInfo->image, pCreateInfo->format);
    }
    return res;
}

static VkResult VKAPI_CALL bifrost_CreateSampler(
    VkDevice device,
    const VkSamplerCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSampler* pSampler) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev || !pCreateInfo) return VK_ERROR_DEVICE_LOST;
    VkSamplerCreateInfo mod = *pCreateInfo;

    PNextPatchUndo undos[16];
    size_t undo_cnt = 0;
    if (dev->is_mali && !dev->has_native_custom_border_color &&
        (mod.borderColor == VK_BORDER_COLOR_FLOAT_CUSTOM_EXT || mod.borderColor == VK_BORDER_COLOR_INT_CUSTOM_EXT)) {
        mod.borderColor = (mod.borderColor == VK_BORDER_COLOR_INT_CUSTOM_EXT)
            ? VK_BORDER_COLOR_INT_TRANSPARENT_BLACK
            : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;

        /* Unlink ONLY VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT, preserving YCbCr/Reduction */
        VkBaseOutStructure head = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, (VkBaseOutStructure*)pCreateInfo->pNext };
        VkBaseOutStructure* prev = &head;
        VkBaseOutStructure* cur = (VkBaseOutStructure*)pCreateInfo->pNext;
        while (cur) {
            VkBaseOutStructure* next = cur->pNext;
            if (cur->sType == VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT) {
                if (prev != &head && undo_cnt < 16) {
                    undos[undo_cnt].node = prev;
                    undos[undo_cnt].orig_next = prev->pNext;
                    undo_cnt++;
                }
                prev->pNext = next;
            } else {
                prev = cur;
            }
            cur = next;
        }
        mod.pNext = head.pNext;
    }

    VkResult res = dev->CreateSampler(device, &mod, pAllocator, pSampler);
    while (undo_cnt > 0) {
        undo_cnt--;
        undos[undo_cnt].node->pNext = undos[undo_cnt].orig_next;
    }
    return res;
}

static VkResult VKAPI_CALL bifrost_CreateShaderModule(
    VkDevice device,
    const VkShaderModuleCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkShaderModule* pShaderModule) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    return bifrost_spirv_create_shader_module(dev, pCreateInfo, pAllocator, pShaderModule);
}

static VkResult VKAPI_CALL bifrost_CreateGraphicsPipelines(
    VkDevice device,
    VkPipelineCache pipelineCache,
    uint32_t createInfoCount,
    const VkGraphicsPipelineCreateInfo* pCreateInfos,
    const VkAllocationCallbacks* pAllocator,
    VkPipeline* pPipelines) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    return bifrost_dynamic_create_graphics_pipelines(dev, pipelineCache, createInfoCount, pCreateInfos, pAllocator, pPipelines);
}

/* Command Pool & Command Buffer Lifecycle + Shadow State Tracking */
typedef struct PoolCleanupCtx {
    BifrostDeviceDispatch* dev;
    VkCommandPool pool;
    bool destroy_cmdbufs;
} PoolCleanupCtx;

static bool cmdpool_cleanup_pred(uint64_t key, void* value, void* user_data) {
    (void)key;
    BifrostCmdBufState* st = (BifrostCmdBufState*)value;
    PoolCleanupCtx* ctx = (PoolCleanupCtx*)user_data;
    if (st && st->dev == ctx->dev && st->pool == ctx->pool) {
        if (ctx->destroy_cmdbufs) {
            bifrost_dynamic_cmdbuf_free(st->dev, st->cmd);
            bifrost_bcn_on_cmdbuf_free(st->dev, st);
            free(st);
            return true;
        } else {
            bifrost_cmdbuf_reset_shadow_state(st);
            bifrost_dynamic_cmdbuf_reset(st->dev, st->cmd);
            bifrost_bcn_on_cmdbuf_reset(st->dev, st);
            return false;
        }
    }
    return false;
}

static void VKAPI_CALL bifrost_DestroyCommandPool(
    VkDevice device,
    VkCommandPool commandPool,
    const VkAllocationCallbacks* pAllocator) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return;
    if (commandPool) {
        PoolCleanupCtx ctx = { dev, commandPool, true };
        bifrost_map_remove_if(&g_cmdbuf_map, cmdpool_cleanup_pred, &ctx);
    }
    dev->DestroyCommandPool(device, commandPool, pAllocator);
}

static VkResult VKAPI_CALL bifrost_ResetCommandPool(
    VkDevice device,
    VkCommandPool commandPool,
    VkFlags flags) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    if (commandPool) {
        PoolCleanupCtx ctx = { dev, commandPool, false };
        bifrost_map_remove_if(&g_cmdbuf_map, cmdpool_cleanup_pred, &ctx);
    }
    return dev->ResetCommandPool(device, commandPool, flags);
}

static VkResult VKAPI_CALL bifrost_AllocateCommandBuffers(
    VkDevice device,
    const VkCommandBufferAllocateInfo* pAllocateInfo,
    VkCommandBuffer* pCommandBuffers) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    VkResult res = dev->AllocateCommandBuffers(device, pAllocateInfo, pCommandBuffers);
    if (res == VK_SUCCESS && pCommandBuffers && pAllocateInfo) {
        for (uint32_t i = 0; i < pAllocateInfo->commandBufferCount; i++) {
            register_cmdbuf(pCommandBuffers[i], pAllocateInfo->commandPool, dev);
        }
    }
    return res;
}

static void VKAPI_CALL bifrost_FreeCommandBuffers(
    VkDevice device,
    VkCommandPool commandPool,
    uint32_t commandBufferCount,
    const VkCommandBuffer* pCommandBuffers) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return;
    if (pCommandBuffers) {
        for (uint32_t i = 0; i < commandBufferCount; i++) {
            bifrost_dynamic_cmdbuf_free(dev, pCommandBuffers[i]);
            unregister_cmdbuf(pCommandBuffers[i]);
        }
    }
    dev->FreeCommandBuffers(device, commandPool, commandBufferCount, pCommandBuffers);
}

static VkResult VKAPI_CALL bifrost_BeginCommandBuffer(
    VkCommandBuffer commandBuffer,
    const VkCommandBufferBeginInfo* pBeginInfo) {
    BifrostCmdBufState* st = bifrost_get_cmdbuf_state(commandBuffer);
    if (!st || !st->dev) return VK_ERROR_DEVICE_LOST;
    bifrost_cmdbuf_reset_shadow_state(st);
    bifrost_dynamic_cmdbuf_begin(st->dev, commandBuffer, pBeginInfo);
    bifrost_bcn_on_cmdbuf_reset(st->dev, st);
    return st->dev->BeginCommandBuffer(commandBuffer, pBeginInfo);
}

static VkResult VKAPI_CALL bifrost_ResetCommandBuffer(VkCommandBuffer commandBuffer, VkFlags flags) {
    BifrostCmdBufState* st = bifrost_get_cmdbuf_state(commandBuffer);
    if (!st || !st->dev) return VK_ERROR_DEVICE_LOST;
    bifrost_cmdbuf_reset_shadow_state(st);
    bifrost_dynamic_cmdbuf_reset(st->dev, commandBuffer);
    bifrost_bcn_on_cmdbuf_reset(st->dev, st);
    return st->dev->ResetCommandBuffer(commandBuffer, flags);
}

static void VKAPI_CALL bifrost_CmdBindPipeline(
    VkCommandBuffer commandBuffer,
    uint32_t pipelineBindPoint,
    VkPipeline pipeline) {
    BifrostCmdBufState* st = bifrost_get_cmdbuf_state(commandBuffer);
    if (!st || !st->dev) return;
    VkPipeline resolved = pipeline;
    if (pipelineBindPoint == VK_PIPELINE_BIND_POINT_COMPUTE) {
        st->compute_pipeline = pipeline;
    } else if (pipelineBindPoint == VK_PIPELINE_BIND_POINT_GRAPHICS) {
        st->gfx_pipeline = pipeline;
        resolved = bifrost_dynamic_cmd_bind_pipeline(st->dev, commandBuffer, pipeline);
    }
    st->dev->CmdBindPipeline(commandBuffer, pipelineBindPoint, resolved);
}

static void VKAPI_CALL bifrost_CmdBindDescriptorSets(
    VkCommandBuffer commandBuffer,
    uint32_t pipelineBindPoint,
    VkPipelineLayout layout,
    uint32_t firstSet,
    uint32_t descriptorSetCount,
    const VkDescriptorSet* pDescriptorSets,
    uint32_t dynamicOffsetCount,
    const uint32_t* pDynamicOffsets) {
    BifrostCmdBufState* st = bifrost_get_cmdbuf_state(commandBuffer);
    if (!st || !st->dev) return;

    if (pipelineBindPoint == VK_PIPELINE_BIND_POINT_COMPUTE && pDescriptorSets) {
        /* Shadow set 0..7 so internal BCn compute dispatches on set 0 can restore app state cleanly */
        if (firstSet == 0 && descriptorSetCount == 1 && dynamicOffsetCount <= BIFROST_SHADOW_MAX_DYN_OFFSETS) {
            st->compute_set_layouts[0] = layout;
            st->compute_sets[0] = pDescriptorSets[0];
            st->compute_dyn_count[0] = dynamicOffsetCount;
            if (dynamicOffsetCount > 0 && pDynamicOffsets) {
                memcpy(st->compute_dyn_offsets[0], pDynamicOffsets, dynamicOffsetCount * sizeof(uint32_t));
            }
            st->compute_sets_valid_mask |= 1U;
        } else {
            for (uint32_t i = 0; i < descriptorSetCount; i++) {
                uint32_t slot = firstSet + i;
                if (slot < BIFROST_SHADOW_MAX_SETS) {
                    st->compute_set_layouts[slot] = layout;
                    st->compute_sets[slot] = pDescriptorSets[i];
                    st->compute_dyn_count[slot] = 0;
                    if (dynamicOffsetCount == 0) {
                        st->compute_sets_valid_mask |= (uint8_t)(1U << slot);
                    } else if (slot == 0) {
                        /* Dynamic offsets shared across multi-set bind: clear set 0 fast restore if ambiguous */
                        st->compute_sets_valid_mask &= ~1U;
                    }
                }
            }
        }
    } else if (pipelineBindPoint == VK_PIPELINE_BIND_POINT_GRAPHICS && pDescriptorSets) {
        if (firstSet == 0 && descriptorSetCount >= 1) {
            st->gfx_set0_layout = layout;
            st->gfx_set0 = pDescriptorSets[0];
            if (descriptorSetCount == 1 && dynamicOffsetCount <= BIFROST_SHADOW_MAX_DYN_OFFSETS) {
                st->gfx_dyn0_count = dynamicOffsetCount;
                if (dynamicOffsetCount > 0 && pDynamicOffsets) {
                    memcpy(st->gfx_dyn0_offsets, pDynamicOffsets, dynamicOffsetCount * sizeof(uint32_t));
                }
                st->gfx_set0_valid = true;
            } else if (dynamicOffsetCount == 0) {
                st->gfx_dyn0_count = 0;
                st->gfx_set0_valid = true;
            } else {
                st->gfx_set0_valid = false;
            }
        }
    }

    st->dev->CmdBindDescriptorSets(
        commandBuffer, pipelineBindPoint, layout, firstSet,
        descriptorSetCount, pDescriptorSets, dynamicOffsetCount, pDynamicOffsets);
}

static void VKAPI_CALL bifrost_CmdPushConstants(
    VkCommandBuffer commandBuffer,
    VkPipelineLayout layout,
    VkFlags stageFlags,
    uint32_t offset,
    uint32_t size,
    const void* pValues) {
    BifrostCmdBufState* st = bifrost_get_cmdbuf_state(commandBuffer);
    if (!st || !st->dev) return;
    if (pValues && offset + size <= BIFROST_SHADOW_MAX_PUSH_BYTES) {
        memcpy(st->push_data + offset, pValues, size);
        st->push_layout = layout;
        st->push_stages |= stageFlags;
        if (offset + size > st->push_size) st->push_size = offset + size;
    }
    st->dev->CmdPushConstants(commandBuffer, layout, stageFlags, offset, size, pValues);
}

static void VKAPI_CALL bifrost_CmdSetViewport(
    VkCommandBuffer commandBuffer,
    uint32_t firstViewport,
    uint32_t viewportCount,
    const VkViewport* pViewports) {
    BifrostCmdBufState* st = bifrost_get_cmdbuf_state(commandBuffer);
    if (!st || !st->dev) return;
    if (firstViewport == 0 && viewportCount >= 1 && pViewports) {
        st->last_viewport = pViewports[0];
        st->has_viewport = true;
    }
    st->dev->CmdSetViewport(commandBuffer, firstViewport, viewportCount, pViewports);
}

static void VKAPI_CALL bifrost_CmdSetScissor(
    VkCommandBuffer commandBuffer,
    uint32_t firstScissor,
    uint32_t scissorCount,
    const VkRect2D* pScissors) {
    BifrostCmdBufState* st = bifrost_get_cmdbuf_state(commandBuffer);
    if (!st || !st->dev) return;
    if (firstScissor == 0 && scissorCount >= 1 && pScissors) {
        st->last_scissor = pScissors[0];
        st->has_scissor = true;
    }
    st->dev->CmdSetScissor(commandBuffer, firstScissor, scissorCount, pScissors);
}

static void VKAPI_CALL bifrost_CmdBeginRenderPass(
    VkCommandBuffer commandBuffer,
    const VkRenderPassBeginInfo* pRenderPassBegin,
    uint32_t contents) {
    BifrostCmdBufState* st = bifrost_get_cmdbuf_state(commandBuffer);
    if (!st || !st->dev) return;
    st->in_app_render_pass = true;
    st->dev->CmdBeginRenderPass(commandBuffer, pRenderPassBegin, contents);
}

static void VKAPI_CALL bifrost_CmdEndRenderPass(VkCommandBuffer commandBuffer) {
    BifrostCmdBufState* st = bifrost_get_cmdbuf_state(commandBuffer);
    if (!st || !st->dev) return;
    st->in_app_render_pass = false;
    st->dev->CmdEndRenderPass(commandBuffer);
}

static void VKAPI_CALL bifrost_CmdCopyBufferToImage(
    VkCommandBuffer commandBuffer,
    VkBuffer srcBuffer,
    VkImage dstImage,
    VkImageLayout dstImageLayout,
    uint32_t regionCount,
    const VkBufferImageCopy* pRegions) {
    BifrostCmdBufState* st = bifrost_get_cmdbuf_state(commandBuffer);
    if (!st || !st->dev) return;
    if (st->dev->is_mali && bifrost_bcn_intercept_copy_buffer_to_image(
            st->dev, st, srcBuffer, dstImage, dstImageLayout, regionCount, pRegions)) {
        return;
    }
    st->dev->CmdCopyBufferToImage(commandBuffer, srcBuffer, dstImage, dstImageLayout, regionCount, pRegions);
}

static void VKAPI_CALL bifrost_CmdBlitImage(
    VkCommandBuffer commandBuffer,
    VkImage srcImage,
    VkImageLayout srcImageLayout,
    VkImage dstImage,
    VkImageLayout dstImageLayout,
    uint32_t regionCount,
    const VkImageBlit* pRegions,
    VkFilter filter) {
    BifrostCmdBufState* st = bifrost_get_cmdbuf_state(commandBuffer);
    if (!st || !st->dev) return;
    if (st->dev->is_mali && bifrost_tbdr_intercept_swapchain_blit(
            st->dev, st, srcImage, srcImageLayout, dstImage, dstImageLayout, regionCount, pRegions, filter)) {
        return;
    }
    st->dev->CmdBlitImage(commandBuffer, srcImage, srcImageLayout, dstImage, dstImageLayout, regionCount, pRegions, filter);
}


/* Dynamic rendering + EDS entry points: emulated when the driver lacks
 * native support, pass-through otherwise (handled in dynamic_layer.c). */
static void VKAPI_CALL bifrost_CmdBeginRendering(VkCommandBuffer commandBuffer,
                                                 const VkRenderingInfo* pRenderingInfo) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (!dev) return;
    bifrost_dynamic_cmd_begin_rendering(dev, commandBuffer, pRenderingInfo);
    BifrostCmdBufState* st = bifrost_get_cmdbuf_state(commandBuffer);
    if (st) st->in_app_render_pass = true;
}

static void VKAPI_CALL bifrost_CmdEndRendering(VkCommandBuffer commandBuffer) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (!dev) return;
    bifrost_dynamic_cmd_end_rendering(dev, commandBuffer);
    BifrostCmdBufState* st = bifrost_get_cmdbuf_state(commandBuffer);
    if (st) st->in_app_render_pass = false;
}

static void VKAPI_CALL bifrost_CmdSetCullMode(VkCommandBuffer commandBuffer, VkFlags cullMode) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (dev) bifrost_dynamic_cmd_set_cull_mode(dev, commandBuffer, cullMode);
}
static void VKAPI_CALL bifrost_CmdSetFrontFace(VkCommandBuffer commandBuffer, uint32_t frontFace) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (dev) bifrost_dynamic_cmd_set_front_face(dev, commandBuffer, frontFace);
}
static void VKAPI_CALL bifrost_CmdSetPrimitiveTopology(VkCommandBuffer commandBuffer, uint32_t topology) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (dev) bifrost_dynamic_cmd_set_primitive_topology(dev, commandBuffer, topology);
}
static void VKAPI_CALL bifrost_CmdSetViewportWithCount(VkCommandBuffer commandBuffer, uint32_t count, const VkViewport* viewports) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (dev) bifrost_dynamic_cmd_set_viewport_with_count(dev, commandBuffer, count, viewports);
}
static void VKAPI_CALL bifrost_CmdSetScissorWithCount(VkCommandBuffer commandBuffer, uint32_t count, const VkRect2D* scissors) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (dev) bifrost_dynamic_cmd_set_scissor_with_count(dev, commandBuffer, count, scissors);
}
static void VKAPI_CALL bifrost_CmdBindVertexBuffers2(VkCommandBuffer commandBuffer, uint32_t firstBinding, uint32_t bindingCount, const VkBuffer* pBuffers, const VkDeviceSize* pOffsets, const VkDeviceSize* pSizes, const VkDeviceSize* pStrides) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (dev) bifrost_dynamic_cmd_bind_vertex_buffers2(dev, commandBuffer, firstBinding, bindingCount, pBuffers, pOffsets, pSizes, pStrides);
}
static void VKAPI_CALL bifrost_CmdSetDepthTestEnable(VkCommandBuffer commandBuffer, VkBool32 enable) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (dev) bifrost_dynamic_cmd_set_depth_test_enable(dev, commandBuffer, enable);
}
static void VKAPI_CALL bifrost_CmdSetDepthWriteEnable(VkCommandBuffer commandBuffer, VkBool32 enable) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (dev) bifrost_dynamic_cmd_set_depth_write_enable(dev, commandBuffer, enable);
}
static void VKAPI_CALL bifrost_CmdSetDepthCompareOp(VkCommandBuffer commandBuffer, uint32_t compareOp) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (dev) bifrost_dynamic_cmd_set_depth_compare_op(dev, commandBuffer, compareOp);
}
static void VKAPI_CALL bifrost_CmdSetDepthBoundsTestEnable(VkCommandBuffer commandBuffer, VkBool32 enable) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (dev) bifrost_dynamic_cmd_set_depth_bounds_test_enable(dev, commandBuffer, enable);
}
static void VKAPI_CALL bifrost_CmdSetStencilTestEnable(VkCommandBuffer commandBuffer, VkBool32 enable) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (dev) bifrost_dynamic_cmd_set_stencil_test_enable(dev, commandBuffer, enable);
}
static void VKAPI_CALL bifrost_CmdSetStencilOp(VkCommandBuffer commandBuffer, VkFlags faceMask, uint32_t failOp, uint32_t passOp, uint32_t depthFailOp, uint32_t compareOp) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (dev) bifrost_dynamic_cmd_set_stencil_op(dev, commandBuffer, faceMask, failOp, passOp, depthFailOp, compareOp);
}
static void VKAPI_CALL bifrost_CmdSetStencilCompareMask(VkCommandBuffer commandBuffer, VkFlags faceMask, uint32_t compareMask) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (dev) bifrost_dynamic_cmd_set_stencil_compare_mask(dev, commandBuffer, faceMask, compareMask);
}
static void VKAPI_CALL bifrost_CmdSetStencilWriteMask(VkCommandBuffer commandBuffer, VkFlags faceMask, uint32_t writeMask) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (dev) bifrost_dynamic_cmd_set_stencil_write_mask(dev, commandBuffer, faceMask, writeMask);
}
static void VKAPI_CALL bifrost_CmdSetStencilReference(VkCommandBuffer commandBuffer, VkFlags faceMask, uint32_t reference) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (dev) bifrost_dynamic_cmd_set_stencil_reference(dev, commandBuffer, faceMask, reference);
}

static void VKAPI_CALL bifrost_DestroyPipeline(VkDevice device, VkPipeline pipeline, const VkAllocationCallbacks* pAllocator) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev || pipeline == VK_NULL_HANDLE) return;
    bifrost_dynamic_destroy_pipeline(dev, pipeline);
    dev->DestroyPipeline(device, pipeline, pAllocator);
}

static void VKAPI_CALL bifrost_DestroyImageView(VkDevice device, VkImageView imageView, const VkAllocationCallbacks* pAllocator) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev || imageView == VK_NULL_HANDLE) return;
    bifrost_dynamic_untrack_view(dev, imageView);
    dev->DestroyImageView(device, imageView, pAllocator);
}

static VkResult VKAPI_CALL bifrost_CreateSwapchainKHR(
    VkDevice device,
    const VkSwapchainCreateInfoKHR* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSwapchainKHR* pSwapchain) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    return bifrost_tbdr_create_swapchain(dev, pCreateInfo, pAllocator, pSwapchain);
}

static void VKAPI_CALL bifrost_DestroySwapchainKHR(
    VkDevice device,
    VkSwapchainKHR swapchain,
    const VkAllocationCallbacks* pAllocator) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return;
    bifrost_tbdr_destroy_swapchain(dev, swapchain, pAllocator);
}

static PFN_vkVoidFunction lookup_intercepted_device_fn(const char* pName) {
    if (strcmp(pName, "vkGetDeviceProcAddr") == 0) return (PFN_vkVoidFunction)vkGetDeviceProcAddr;
    if (strcmp(pName, "vkDestroyDevice") == 0) return (PFN_vkVoidFunction)bifrost_DestroyDevice;
    if (strcmp(pName, "vkGetDeviceQueue") == 0) return (PFN_vkVoidFunction)bifrost_GetDeviceQueue;
    if (strcmp(pName, "vkQueueSubmit") == 0) return (PFN_vkVoidFunction)bifrost_QueueSubmit;
    if (strcmp(pName, "vkQueuePresentKHR") == 0) return (PFN_vkVoidFunction)bifrost_QueuePresentKHR;
    if (strcmp(pName, "vkCreateSemaphore") == 0) return (PFN_vkVoidFunction)bifrost_CreateSemaphore;
    if (strcmp(pName, "vkDestroySemaphore") == 0) return (PFN_vkVoidFunction)bifrost_DestroySemaphore;
    if (strcmp(pName, "vkWaitSemaphores") == 0 || strcmp(pName, "vkWaitSemaphoresKHR") == 0)
        return (PFN_vkVoidFunction)bifrost_WaitSemaphores;
    if (strcmp(pName, "vkSignalSemaphore") == 0 || strcmp(pName, "vkSignalSemaphoreKHR") == 0)
        return (PFN_vkVoidFunction)bifrost_SignalSemaphore;
    if (strcmp(pName, "vkGetSemaphoreCounterValue") == 0 || strcmp(pName, "vkGetSemaphoreCounterValueKHR") == 0)
        return (PFN_vkVoidFunction)bifrost_GetSemaphoreCounterValue;
    if (strcmp(pName, "vkGetPhysicalDeviceProperties2") == 0 || strcmp(pName, "vkGetPhysicalDeviceProperties2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_GetPhysicalDeviceProperties2;
    if (strcmp(pName, "vkQueueWaitIdle") == 0) return (PFN_vkVoidFunction)bifrost_QueueWaitIdle;
    if (strcmp(pName, "vkDeviceWaitIdle") == 0) return (PFN_vkVoidFunction)bifrost_DeviceWaitIdle;
    if (strcmp(pName, "vkWaitForFences") == 0) return (PFN_vkVoidFunction)bifrost_WaitForFences;
    if (strcmp(pName, "vkGetFenceStatus") == 0) return (PFN_vkVoidFunction)bifrost_GetFenceStatus;
    if (strcmp(pName, "vkResetFences") == 0) return (PFN_vkVoidFunction)bifrost_ResetFences;
    if (strcmp(pName, "vkDestroyFence") == 0) return (PFN_vkVoidFunction)bifrost_DestroyFence;
    if (strcmp(pName, "vkAllocateMemory") == 0) return (PFN_vkVoidFunction)bifrost_AllocateMemory;
    if (strcmp(pName, "vkFreeMemory") == 0) return (PFN_vkVoidFunction)bifrost_FreeMemory;
    if (strcmp(pName, "vkCreateBuffer") == 0) return (PFN_vkVoidFunction)bifrost_CreateBuffer;
    if (strcmp(pName, "vkDestroyBuffer") == 0) return (PFN_vkVoidFunction)bifrost_DestroyBuffer;
    if (strcmp(pName, "vkBindBufferMemory") == 0) return (PFN_vkVoidFunction)bifrost_BindBufferMemory;
    if (strcmp(pName, "vkBindBufferMemory2") == 0 || strcmp(pName, "vkBindBufferMemory2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_BindBufferMemory2;
    if (strcmp(pName, "vkMapMemory") == 0) return (PFN_vkVoidFunction)bifrost_MapMemory;
    if (strcmp(pName, "vkUnmapMemory") == 0) return (PFN_vkVoidFunction)bifrost_UnmapMemory;
    if (strcmp(pName, "vkCreateImage") == 0) return (PFN_vkVoidFunction)bifrost_CreateImage;
    if (strcmp(pName, "vkDestroyImage") == 0) return (PFN_vkVoidFunction)bifrost_DestroyImage;
    if (strcmp(pName, "vkGetImageMemoryRequirements") == 0) return (PFN_vkVoidFunction)bifrost_GetImageMemoryRequirements;
    if (strcmp(pName, "vkGetImageMemoryRequirements2") == 0 || strcmp(pName, "vkGetImageMemoryRequirements2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_GetImageMemoryRequirements2;
    if (strcmp(pName, "vkBindImageMemory") == 0) return (PFN_vkVoidFunction)bifrost_BindImageMemory;
    if (strcmp(pName, "vkBindImageMemory2") == 0 || strcmp(pName, "vkBindImageMemory2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_BindImageMemory2;
    if (strcmp(pName, "vkCreateImageView") == 0) return (PFN_vkVoidFunction)bifrost_CreateImageView;
    if (strcmp(pName, "vkCreateSampler") == 0) return (PFN_vkVoidFunction)bifrost_CreateSampler;
    if (strcmp(pName, "vkCreateShaderModule") == 0) return (PFN_vkVoidFunction)bifrost_CreateShaderModule;
    if (strcmp(pName, "vkCreateGraphicsPipelines") == 0) return (PFN_vkVoidFunction)bifrost_CreateGraphicsPipelines;
    if (strcmp(pName, "vkDestroyCommandPool") == 0) return (PFN_vkVoidFunction)bifrost_DestroyCommandPool;
    if (strcmp(pName, "vkResetCommandPool") == 0) return (PFN_vkVoidFunction)bifrost_ResetCommandPool;
    if (strcmp(pName, "vkAllocateCommandBuffers") == 0) return (PFN_vkVoidFunction)bifrost_AllocateCommandBuffers;
    if (strcmp(pName, "vkFreeCommandBuffers") == 0) return (PFN_vkVoidFunction)bifrost_FreeCommandBuffers;
    if (strcmp(pName, "vkBeginCommandBuffer") == 0) return (PFN_vkVoidFunction)bifrost_BeginCommandBuffer;
    if (strcmp(pName, "vkResetCommandBuffer") == 0) return (PFN_vkVoidFunction)bifrost_ResetCommandBuffer;
    if (strcmp(pName, "vkCmdBindPipeline") == 0) return (PFN_vkVoidFunction)bifrost_CmdBindPipeline;
    if (strcmp(pName, "vkCmdBindDescriptorSets") == 0) return (PFN_vkVoidFunction)bifrost_CmdBindDescriptorSets;
    if (strcmp(pName, "vkCmdPushConstants") == 0) return (PFN_vkVoidFunction)bifrost_CmdPushConstants;
    if (strcmp(pName, "vkCmdSetViewport") == 0) return (PFN_vkVoidFunction)bifrost_CmdSetViewport;
    if (strcmp(pName, "vkCmdSetScissor") == 0) return (PFN_vkVoidFunction)bifrost_CmdSetScissor;
    if (strcmp(pName, "vkCmdBeginRenderPass") == 0) return (PFN_vkVoidFunction)bifrost_CmdBeginRenderPass;
    if (strcmp(pName, "vkCmdEndRenderPass") == 0) return (PFN_vkVoidFunction)bifrost_CmdEndRenderPass;
    if (strcmp(pName, "vkCmdCopyBufferToImage") == 0) return (PFN_vkVoidFunction)bifrost_CmdCopyBufferToImage;
    if (strcmp(pName, "vkCmdBlitImage") == 0) return (PFN_vkVoidFunction)bifrost_CmdBlitImage;
    if (strcmp(pName, "vkCmdBeginRendering") == 0 || strcmp(pName, "vkCmdBeginRenderingKHR") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdBeginRendering;
    if (strcmp(pName, "vkCmdEndRendering") == 0 || strcmp(pName, "vkCmdEndRenderingKHR") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdEndRendering;
    if (strcmp(pName, "vkCmdSetCullMode") == 0 || strcmp(pName, "vkCmdSetCullModeEXT") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdSetCullMode;
    if (strcmp(pName, "vkCmdSetFrontFace") == 0 || strcmp(pName, "vkCmdSetFrontFaceEXT") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdSetFrontFace;
    if (strcmp(pName, "vkCmdSetPrimitiveTopology") == 0 || strcmp(pName, "vkCmdSetPrimitiveTopologyEXT") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdSetPrimitiveTopology;
    if (strcmp(pName, "vkCmdSetViewportWithCount") == 0 || strcmp(pName, "vkCmdSetViewportWithCountEXT") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdSetViewportWithCount;
    if (strcmp(pName, "vkCmdSetScissorWithCount") == 0 || strcmp(pName, "vkCmdSetScissorWithCountEXT") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdSetScissorWithCount;
    if (strcmp(pName, "vkCmdBindVertexBuffers2") == 0 || strcmp(pName, "vkCmdBindVertexBuffers2EXT") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdBindVertexBuffers2;
    if (strcmp(pName, "vkCmdSetDepthTestEnable") == 0 || strcmp(pName, "vkCmdSetDepthTestEnableEXT") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdSetDepthTestEnable;
    if (strcmp(pName, "vkCmdSetDepthWriteEnable") == 0 || strcmp(pName, "vkCmdSetDepthWriteEnableEXT") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdSetDepthWriteEnable;
    if (strcmp(pName, "vkCmdSetDepthCompareOp") == 0 || strcmp(pName, "vkCmdSetDepthCompareOpEXT") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdSetDepthCompareOp;
    if (strcmp(pName, "vkCmdSetDepthBoundsTestEnable") == 0 || strcmp(pName, "vkCmdSetDepthBoundsTestEnableEXT") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdSetDepthBoundsTestEnable;
    if (strcmp(pName, "vkCmdSetStencilTestEnable") == 0 || strcmp(pName, "vkCmdSetStencilTestEnableEXT") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdSetStencilTestEnable;
    if (strcmp(pName, "vkCmdSetStencilOp") == 0 || strcmp(pName, "vkCmdSetStencilOpEXT") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdSetStencilOp;
    if (strcmp(pName, "vkCmdSetStencilCompareMask") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdSetStencilCompareMask;
    if (strcmp(pName, "vkCmdSetStencilWriteMask") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdSetStencilWriteMask;
    if (strcmp(pName, "vkCmdSetStencilReference") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdSetStencilReference;
    if (strcmp(pName, "vkDestroyPipeline") == 0) return (PFN_vkVoidFunction)bifrost_DestroyPipeline;
    if (strcmp(pName, "vkDestroyImageView") == 0) return (PFN_vkVoidFunction)bifrost_DestroyImageView;
    if (strcmp(pName, "vkCreateSwapchainKHR") == 0) return (PFN_vkVoidFunction)bifrost_CreateSwapchainKHR;
    if (strcmp(pName, "vkDestroySwapchainKHR") == 0) return (PFN_vkVoidFunction)bifrost_DestroySwapchainKHR;

    /* Spec-complete VK_KHR_synchronization2 & VK_KHR_copy_commands2 entrypoints */
    if (strcmp(pName, "vkQueueSubmit2") == 0 || strcmp(pName, "vkQueueSubmit2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_QueueSubmit2KHR;
    if (strcmp(pName, "vkCmdPipelineBarrier2") == 0 || strcmp(pName, "vkCmdPipelineBarrier2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdPipelineBarrier2KHR;
    if (strcmp(pName, "vkCmdSetEvent2") == 0 || strcmp(pName, "vkCmdSetEvent2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdSetEvent2KHR;
    if (strcmp(pName, "vkCmdResetEvent2") == 0 || strcmp(pName, "vkCmdResetEvent2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdResetEvent2KHR;
    if (strcmp(pName, "vkCmdWaitEvents2") == 0 || strcmp(pName, "vkCmdWaitEvents2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdWaitEvents2KHR;
    if (strcmp(pName, "vkCmdWriteTimestamp2") == 0 || strcmp(pName, "vkCmdWriteTimestamp2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdWriteTimestamp2KHR;
    if (strcmp(pName, "vkCmdCopyBuffer2") == 0 || strcmp(pName, "vkCmdCopyBuffer2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdCopyBuffer2KHR;
    if (strcmp(pName, "vkCmdCopyImage2") == 0 || strcmp(pName, "vkCmdCopyImage2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdCopyImage2KHR;
    if (strcmp(pName, "vkCmdCopyBufferToImage2") == 0 || strcmp(pName, "vkCmdCopyBufferToImage2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdCopyBufferToImage2KHR;
    if (strcmp(pName, "vkCmdCopyImageToBuffer2") == 0 || strcmp(pName, "vkCmdCopyImageToBuffer2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdCopyImageToBuffer2KHR;
    if (strcmp(pName, "vkCmdBlitImage2") == 0 || strcmp(pName, "vkCmdBlitImage2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdBlitImage2KHR;
    if (strcmp(pName, "vkCmdResolveImage2") == 0 || strcmp(pName, "vkCmdResolveImage2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_CmdResolveImage2KHR;

    return NULL;
}

/* Official Khronos ProcAddr Resolution */
BIFROST_EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* pName) {
    if (!pName) return NULL;
    PFN_vkVoidFunction intercepted = lookup_intercepted_device_fn(pName);
    if (intercepted) return intercepted;

    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (dev && dev->GetDeviceProcAddr) {
        return dev->GetDeviceProcAddr(device, pName);
    }
    return NULL;
}

BIFROST_EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char* pName) {
    if (!pName) return NULL;
    if (strcmp(pName, "vkGetInstanceProcAddr") == 0) return (PFN_vkVoidFunction)vkGetInstanceProcAddr;
    if (strcmp(pName, "vkEnumerateInstanceLayerProperties") == 0) return (PFN_vkVoidFunction)bifrost_EnumerateInstanceLayerProperties;
    if (strcmp(pName, "vkEnumerateInstanceExtensionProperties") == 0) return (PFN_vkVoidFunction)bifrost_EnumerateInstanceExtensionProperties;
    if (strcmp(pName, "vkEnumerateInstanceVersion") == 0) return (PFN_vkVoidFunction)bifrost_EnumerateInstanceVersion;
    if (strcmp(pName, "vkCreateInstance") == 0) return (PFN_vkVoidFunction)bifrost_CreateInstance;

    /* Per Khronos Loader spec, vkGetInstanceProcAddr(NULL, ...) only resolves global pre-instance functions */
    if (instance == VK_NULL_HANDLE) {
        return NULL;
    }

    if (strcmp(pName, "vkDestroyInstance") == 0) return (PFN_vkVoidFunction)bifrost_DestroyInstance;
    if (strcmp(pName, "vkEnumeratePhysicalDevices") == 0) return (PFN_vkVoidFunction)bifrost_EnumeratePhysicalDevices;
    if (strcmp(pName, "vkGetPhysicalDeviceFeatures") == 0) return (PFN_vkVoidFunction)bifrost_GetPhysicalDeviceFeatures;
    if (strcmp(pName, "vkGetPhysicalDeviceProperties2") == 0 || strcmp(pName, "vkGetPhysicalDeviceProperties2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_GetPhysicalDeviceProperties2;
    if (strcmp(pName, "vkGetPhysicalDeviceFeatures2") == 0 || strcmp(pName, "vkGetPhysicalDeviceFeatures2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_GetPhysicalDeviceFeatures2;
    if (strcmp(pName, "vkGetPhysicalDeviceFormatProperties") == 0) return (PFN_vkVoidFunction)bifrost_GetPhysicalDeviceFormatProperties;
    if (strcmp(pName, "vkGetPhysicalDeviceFormatProperties2") == 0 || strcmp(pName, "vkGetPhysicalDeviceFormatProperties2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_GetPhysicalDeviceFormatProperties2;
    if (strcmp(pName, "vkEnumerateDeviceExtensionProperties") == 0) return (PFN_vkVoidFunction)bifrost_EnumerateDeviceExtensionProperties;
    if (strcmp(pName, "vkCreateDevice") == 0) return (PFN_vkVoidFunction)bifrost_CreateDevice;
    if (strcmp(pName, "vkGetDeviceProcAddr") == 0) return (PFN_vkVoidFunction)vkGetDeviceProcAddr;

    /* Device functions queried via vkGetInstanceProcAddr */
    PFN_vkVoidFunction dev_fn = lookup_intercepted_device_fn(pName);
    if (dev_fn) return dev_fn;

    BifrostInstanceDispatch* inst = bifrost_get_instance_dispatch(instance);
    if (inst && inst->GetInstanceProcAddr) {
        return inst->GetInstanceProcAddr(instance, pName);
    }
    PFN_vkGetInstanceProcAddr fallback = bifrost_get_backend_gipa();
    return fallback ? fallback(instance, pName) : NULL;
}

/* Official Android NDK Vulkan Layer Negotiation Entrypoints */
BIFROST_EXPORT VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* pVersionStruct) {
    if (!pVersionStruct || pVersionStruct->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (pVersionStruct->loaderLayerInterfaceVersion > CURRENT_LOADER_LAYER_INTERFACE_VERSION) {
        pVersionStruct->loaderLayerInterfaceVersion = CURRENT_LOADER_LAYER_INTERFACE_VERSION;
    }
    pVersionStruct->pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    pVersionStruct->pfnGetDeviceProcAddr = vkGetDeviceProcAddr;
    pVersionStruct->pfnGetPhysicalDeviceProcAddr = NULL;
    return VK_SUCCESS;
}

BIFROST_EXPORT VkResult VKAPI_CALL vkEnumerateInstanceLayerProperties(uint32_t* pPropertyCount, VkLayerProperties* pProperties) {
    return bifrost_EnumerateInstanceLayerProperties(pPropertyCount, pProperties);
}

BIFROST_EXPORT VkResult VKAPI_CALL vkEnumerateInstanceExtensionProperties(
    const char* pLayerName,
    uint32_t* pPropertyCount,
    VkExtensionProperties* pProperties) {
    return bifrost_EnumerateInstanceExtensionProperties(pLayerName, pPropertyCount, pProperties);
}

BIFROST_EXPORT VkResult VKAPI_CALL vkEnumerateDeviceLayerProperties(
    VkPhysicalDevice physicalDevice,
    uint32_t* pPropertyCount,
    VkLayerProperties* pProperties) {
    (void)physicalDevice;
    return bifrost_EnumerateInstanceLayerProperties(pPropertyCount, pProperties);
}

BIFROST_EXPORT VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(
    VkPhysicalDevice physicalDevice,
    const char* pLayerName,
    uint32_t* pPropertyCount,
    VkExtensionProperties* pProperties) {
    return bifrost_EnumerateDeviceExtensionProperties(physicalDevice, pLayerName, pPropertyCount, pProperties);
}
