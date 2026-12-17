#include "../include/bifrost/bifrost.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

extern void bifrost_bcn_flush_disk_cache(BifrostDeviceDispatch* dev);

#define MAX_INSTANCES  16
#define MAX_PHYSDEVS   32
#define MAX_DEVICES    32
#define MAX_CMDBUFS    1024

typedef struct PhysDevMap {
    VkPhysicalDevice phys;
    BifrostInstanceDispatch* inst;
} PhysDevMap;

typedef struct CmdBufMap {
    VkCommandBuffer cmd;
    BifrostDeviceDispatch* dev;
} CmdBufMap;

static pthread_mutex_t g_dispatch_lock = PTHREAD_MUTEX_INITIALIZER;
static BifrostInstanceDispatch g_instances[MAX_INSTANCES];
static PhysDevMap g_physdevs[MAX_PHYSDEVS];
static BifrostDeviceDispatch g_devices[MAX_DEVICES];
static CmdBufMap g_cmdbufs[MAX_CMDBUFS];

static void* g_backend_lib = NULL;
static PFN_vkGetInstanceProcAddr g_backend_gipa = NULL;

static PFN_vkGetInstanceProcAddr get_fallback_backend_gipa(void) {
    if (g_backend_gipa) return g_backend_gipa;
    bifrost_init_config_once();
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
    return g_backend_gipa;
}

BifrostInstanceDispatch* bifrost_get_instance_dispatch(VkInstance instance) {
    BifrostInstanceDispatch* found = NULL;
    pthread_mutex_lock(&g_dispatch_lock);
    for (int i = 0; i < MAX_INSTANCES; i++) {
        if (g_instances[i].instance == instance && instance != VK_NULL_HANDLE) {
            found = &g_instances[i];
            break;
        }
    }
    if (!found && g_instances[0].instance != VK_NULL_HANDLE) {
        found = &g_instances[0];
    }
    pthread_mutex_unlock(&g_dispatch_lock);
    return found;
}

BifrostInstanceDispatch* bifrost_get_instance_by_physdev(VkPhysicalDevice phys) {
    BifrostInstanceDispatch* found = NULL;
    pthread_mutex_lock(&g_dispatch_lock);
    for (int i = 0; i < MAX_PHYSDEVS; i++) {
        if (g_physdevs[i].phys == phys && phys != VK_NULL_HANDLE) {
            found = g_physdevs[i].inst;
            break;
        }
    }
    if (!found && g_instances[0].instance != VK_NULL_HANDLE) {
        found = &g_instances[0];
    }
    pthread_mutex_unlock(&g_dispatch_lock);
    return found;
}

BifrostDeviceDispatch* bifrost_get_device_dispatch(VkDevice device) {
    BifrostDeviceDispatch* found = NULL;
    pthread_mutex_lock(&g_dispatch_lock);
    for (int i = 0; i < MAX_DEVICES; i++) {
        if (g_devices[i].device == device && device != VK_NULL_HANDLE) {
            found = &g_devices[i];
            break;
        }
    }
    if (!found && g_devices[0].device != VK_NULL_HANDLE) {
        found = &g_devices[0];
    }
    pthread_mutex_unlock(&g_dispatch_lock);
    return found;
}

BifrostDeviceDispatch* bifrost_get_device_by_cmdbuf(VkCommandBuffer cmd) {
    BifrostDeviceDispatch* found = NULL;
    pthread_mutex_lock(&g_dispatch_lock);
    for (int i = 0; i < MAX_CMDBUFS; i++) {
        if (g_cmdbufs[i].cmd == cmd && cmd != VK_NULL_HANDLE) {
            found = g_cmdbufs[i].dev;
            break;
        }
    }
    if (!found && g_devices[0].device != VK_NULL_HANDLE) {
        found = &g_devices[0];
    }
    pthread_mutex_unlock(&g_dispatch_lock);
    return found;
}

void bifrost_register_cmdbuf(VkCommandBuffer cmd, BifrostDeviceDispatch* dev) {
    if (!cmd || !dev) return;
    pthread_mutex_lock(&g_dispatch_lock);
    for (int i = 0; i < MAX_CMDBUFS; i++) {
        if (g_cmdbufs[i].cmd == VK_NULL_HANDLE || g_cmdbufs[i].cmd == cmd) {
            g_cmdbufs[i].cmd = cmd;
            g_cmdbufs[i].dev = dev;
            break;
        }
    }
    pthread_mutex_unlock(&g_dispatch_lock);
}

void bifrost_unregister_cmdbuf(VkCommandBuffer cmd) {
    if (!cmd) return;
    pthread_mutex_lock(&g_dispatch_lock);
    for (int i = 0; i < MAX_CMDBUFS; i++) {
        if (g_cmdbufs[i].cmd == cmd) {
            g_cmdbufs[i].cmd = VK_NULL_HANDLE;
            g_cmdbufs[i].dev = NULL;
            break;
        }
    }
    pthread_mutex_unlock(&g_dispatch_lock);
}

/* Forward declarations for GetProcAddr tables */
BIFROST_EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char* pName);
BIFROST_EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* pName);

/* Instance-level Intercepts */
static VkResult VKAPI_CALL bifrost_EnumerateInstanceLayerProperties(uint32_t* pCount, VkLayerProperties* pProps) {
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
    if (pLayerName && strcmp(pLayerName, BIFROST_LAYER_NAME) == 0) {
        *pPropertyCount = 0;
        return VK_SUCCESS;
    }
    PFN_vkGetInstanceProcAddr gipa = get_fallback_backend_gipa();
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
    bifrost_init_config_once();

    PFN_vkGetInstanceProcAddr next_gipa = NULL;
    VkLayerInstanceCreateInfo* chain_info = pCreateInfo ? find_layer_instance_link(pCreateInfo->pNext) : NULL;
    if (chain_info && chain_info->u.pLayerInfo) {
        next_gipa = chain_info->u.pLayerInfo->pfnNextGetInstanceProcAddr;
        chain_info->u.pLayerInfo = chain_info->u.pLayerInfo->pNext;
    } else {
        next_gipa = get_fallback_backend_gipa();
    }
    if (!next_gipa) return VK_ERROR_INITIALIZATION_FAILED;

    PFN_vkCreateInstance pfn_create = (PFN_vkCreateInstance)next_gipa(VK_NULL_HANDLE, "vkCreateInstance");
    if (!pfn_create) return VK_ERROR_INITIALIZATION_FAILED;

    /* Strip BIFROST_LAYER_NAME if running in direct shim mode so system loader doesn't fail lookup */
    VkInstanceCreateInfo mod_ci = *pCreateInfo;
    const char* filtered_layers[32];
    if (!chain_info && mod_ci.enabledLayerCount > 0 && mod_ci.enabledLayerCount <= 32) {
        uint32_t out_l = 0;
        for (uint32_t i = 0; i < mod_ci.enabledLayerCount; i++) {
            if (strcmp(mod_ci.ppEnabledLayerNames[i], BIFROST_LAYER_NAME) != 0) {
                filtered_layers[out_l++] = mod_ci.ppEnabledLayerNames[i];
            }
        }
        mod_ci.enabledLayerCount = out_l;
        mod_ci.ppEnabledLayerNames = filtered_layers;
    }

    VkResult res = pfn_create(&mod_ci, pAllocator, pInstance);
    if (res != VK_SUCCESS) return res;

    pthread_mutex_lock(&g_dispatch_lock);
    for (int i = 0; i < MAX_INSTANCES; i++) {
        if (g_instances[i].instance == VK_NULL_HANDLE) {
            BifrostInstanceDispatch* d = &g_instances[i];
            memset(d, 0, sizeof(*d));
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
            d->CreateDevice = (PFN_vkCreateDevice)next_gipa(*pInstance, "vkCreateDevice");
            break;
        }
    }
    pthread_mutex_unlock(&g_dispatch_lock);

    bifrost_logi("Bifröst v%s active (mode=%s)", BIFROST_VERSION_STRING, chain_info ? "VkLayer" : "vkshim");
    return VK_SUCCESS;
}

static void VKAPI_CALL bifrost_DestroyInstance(VkInstance instance, const VkAllocationCallbacks* pAllocator) {
    BifrostInstanceDispatch* d = bifrost_get_instance_dispatch(instance);
    if (!d) return;
    PFN_vkDestroyInstance destroy_fn = d->DestroyInstance;
    pthread_mutex_lock(&g_dispatch_lock);
    for (int i = 0; i < MAX_PHYSDEVS; i++) {
        if (g_physdevs[i].inst == d) {
            g_physdevs[i].phys = VK_NULL_HANDLE;
            g_physdevs[i].inst = NULL;
        }
    }
    d->instance = VK_NULL_HANDLE;
    pthread_mutex_unlock(&g_dispatch_lock);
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
        pthread_mutex_lock(&g_dispatch_lock);
        for (uint32_t j = 0; j < *pPhysicalDeviceCount; j++) {
            for (int i = 0; i < MAX_PHYSDEVS; i++) {
                if (g_physdevs[i].phys == VK_NULL_HANDLE || g_physdevs[i].phys == pPhysicalDevices[j]) {
                    g_physdevs[i].phys = pPhysicalDevices[j];
                    g_physdevs[i].inst = d;
                    break;
                }
            }
        }
        pthread_mutex_unlock(&g_dispatch_lock);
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
    if (!inst) return;
    inst->GetPhysicalDeviceFeatures(phys, pFeatures);
    if (is_mali_physdev(inst, phys)) {
        bifrost_spoof_features(pFeatures);
    }
}

static void VKAPI_CALL bifrost_GetPhysicalDeviceFeatures2(VkPhysicalDevice phys, VkPhysicalDeviceFeatures2* pFeatures) {
    BifrostInstanceDispatch* inst = bifrost_get_instance_by_physdev(phys);
    if (!inst) return;
    if (inst->GetPhysicalDeviceFeatures2) {
        inst->GetPhysicalDeviceFeatures2(phys, pFeatures);
    } else if (pFeatures) {
        inst->GetPhysicalDeviceFeatures(phys, &pFeatures->features);
    }
    if (is_mali_physdev(inst, phys)) {
        bifrost_spoof_features2(pFeatures);
    }
}

static void VKAPI_CALL bifrost_GetPhysicalDeviceFormatProperties(
    VkPhysicalDevice phys,
    VkFormat format,
    VkFormatProperties* pFormatProperties) {
    BifrostInstanceDispatch* inst = bifrost_get_instance_by_physdev(phys);
    if (!inst) return;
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
        bifrost_spoof_format_props(format, &pFormatProperties->formatProperties);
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

static VkResult VKAPI_CALL bifrost_CreateDevice(
    VkPhysicalDevice physicalDevice,
    const VkDeviceCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkDevice* pDevice) {
    BifrostInstanceDispatch* inst = bifrost_get_instance_by_physdev(physicalDevice);
    if (!inst || !pCreateInfo) return VK_ERROR_INITIALIZATION_FAILED;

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
    for (uint32_t i = 0; i < nat_ext_cnt; i++) {
        if (strcmp(nat_exts[i].extensionName, "VK_KHR_image_format_list") == 0) has_fmt_list = true;
        else if (strcmp(nat_exts[i].extensionName, "VK_EXT_custom_border_color") == 0) has_cbc = true;
        else if (strcmp(nat_exts[i].extensionName, "VK_KHR_synchronization2") == 0) has_sync2 = true;
        else if (strcmp(nat_exts[i].extensionName, "VK_KHR_copy_commands2") == 0) has_copy2 = true;
    }

    /* Strip emulated extensions & auto-enable VK_KHR_image_format_list when available on Mali! */
    VkDeviceCreateInfo mod_ci = *pCreateInfo;
    const char** clean_exts = (const char**)calloc(pCreateInfo->enabledExtensionCount + 4, sizeof(char*));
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
    if (mali && has_fmt_list && !fmt_list_already_enabled) {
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

    /* Filter unsupported extension feature structs from pNext chain while keeping loader links */
    VkPhysicalDeviceFeatures2 local_f2;
    bool cloned_f2 = false;
    for (const VkBaseInStructure* cur = (const VkBaseInStructure*)pCreateInfo->pNext; cur != NULL; cur = cur->pNext) {
        if (cur->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) {
            local_f2 = *(const VkPhysicalDeviceFeatures2*)cur;
            sanitize_features_for_native(&local_f2.features, &native_feats);
            local_f2.pNext = NULL; /* drop emulated feature structs safely when unlinked */
            if (!chain_info) {
                mod_ci.pNext = &local_f2;
                cloned_f2 = true;
            }
            break;
        }
    }
    (void)cloned_f2;

    /* If pNext only had emulated feature structs (like Synchronization2Features) that Mali r32p0 doesn't know, unlink them */
    if (!chain_info && mod_ci.pNext) {
        const VkBaseInStructure* top = (const VkBaseInStructure*)mod_ci.pNext;
        if (top->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES ||
            top->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT ||
            top->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT) {
            mod_ci.pNext = top->pNext;
        }
    }

    VkResult res = inst->CreateDevice(physicalDevice, &mod_ci, pAllocator, pDevice);
    free(clean_exts);
    free(nat_exts);
    if (res != VK_SUCCESS) return res;

    if (!next_gdpa) {
        next_gdpa = (PFN_vkGetDeviceProcAddr)inst->GetInstanceProcAddr(inst->instance, "vkGetDeviceProcAddr");
    }
    if (!next_gdpa) return VK_ERROR_INITIALIZATION_FAILED;

    BifrostDeviceDispatch* dev = NULL;
    pthread_mutex_lock(&g_dispatch_lock);
    for (int i = 0; i < MAX_DEVICES; i++) {
        if (g_devices[i].device == VK_NULL_HANDLE) {
            dev = &g_devices[i];
            memset(dev, 0, sizeof(*dev));
            dev->device = *pDevice;
            break;
        }
    }
    pthread_mutex_unlock(&g_dispatch_lock);
    if (!dev) return VK_ERROR_TOO_MANY_OBJECTS;

    dev->physical_device = physicalDevice;
    dev->is_mali = mali;
    dev->vendor_id = props.vendorID;
    dev->device_id = props.deviceID;
    dev->driver_version = props.driverVersion;
    dev->api_version = props.apiVersion;
    strncpy(dev->device_name, props.deviceName, sizeof(dev->device_name) - 1);
    dev->native_features = native_feats;
    dev->has_native_image_format_list = has_fmt_list;
    dev->has_native_custom_border_color = has_cbc;
    dev->has_native_sync2 = has_sync2;
    dev->has_native_copy2 = has_copy2;
    inst->GetPhysicalDeviceMemoryProperties(physicalDevice, &dev->mem_props);

    if (pCreateInfo->queueCreateInfoCount > 0 && pCreateInfo->pQueueCreateInfos) {
        dev->graphics_queue_family = pCreateInfo->pQueueCreateInfos[0].queueFamilyIndex;
    }

    #define LOAD_DEV_FN(field, name) dev->field = (PFN_vk##field)next_gdpa(*pDevice, name)
    dev->GetDeviceProcAddr = next_gdpa;
    LOAD_DEV_FN(DestroyDevice, "vkDestroyDevice");
    LOAD_DEV_FN(GetDeviceQueue, "vkGetDeviceQueue");
    LOAD_DEV_FN(QueueSubmit, "vkQueueSubmit");
    LOAD_DEV_FN(QueueWaitIdle, "vkQueueWaitIdle");
    LOAD_DEV_FN(DeviceWaitIdle, "vkDeviceWaitIdle");
    LOAD_DEV_FN(AllocateMemory, "vkAllocateMemory");
    LOAD_DEV_FN(FreeMemory, "vkFreeMemory");
    LOAD_DEV_FN(MapMemory, "vkMapMemory");
    LOAD_DEV_FN(UnmapMemory, "vkUnmapMemory");
    LOAD_DEV_FN(BindBufferMemory, "vkBindBufferMemory");
    LOAD_DEV_FN(BindImageMemory, "vkBindImageMemory");
    LOAD_DEV_FN(GetBufferMemoryRequirements, "vkGetBufferMemoryRequirements");
    LOAD_DEV_FN(GetImageMemoryRequirements, "vkGetImageMemoryRequirements");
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
    LOAD_DEV_FN(CreateGraphicsPipelines, "vkCreateGraphicsPipelines");
    LOAD_DEV_FN(CreateComputePipelines, "vkCreateComputePipelines");
    LOAD_DEV_FN(DestroyPipeline, "vkDestroyPipeline");
    LOAD_DEV_FN(CreateDescriptorSetLayout, "vkCreateDescriptorSetLayout");
    LOAD_DEV_FN(DestroyDescriptorSetLayout, "vkDestroyDescriptorSetLayout");
    LOAD_DEV_FN(CreateDescriptorPool, "vkCreateDescriptorPool");
    LOAD_DEV_FN(DestroyDescriptorPool, "vkDestroyDescriptorPool");
    LOAD_DEV_FN(AllocateDescriptorSets, "vkAllocateDescriptorSets");
    LOAD_DEV_FN(UpdateDescriptorSets, "vkUpdateDescriptorSets");
    LOAD_DEV_FN(CreateSampler, "vkCreateSampler");
    LOAD_DEV_FN(DestroySampler, "vkDestroySampler");
    LOAD_DEV_FN(CreateCommandPool, "vkCreateCommandPool");
    LOAD_DEV_FN(DestroyCommandPool, "vkDestroyCommandPool");
    LOAD_DEV_FN(AllocateCommandBuffers, "vkAllocateCommandBuffers");
    LOAD_DEV_FN(FreeCommandBuffers, "vkFreeCommandBuffers");
    LOAD_DEV_FN(BeginCommandBuffer, "vkBeginCommandBuffer");
    LOAD_DEV_FN(EndCommandBuffer, "vkEndCommandBuffer");
    LOAD_DEV_FN(CmdBindPipeline, "vkCmdBindPipeline");
    LOAD_DEV_FN(CmdBindDescriptorSets, "vkCmdBindDescriptorSets");
    LOAD_DEV_FN(CmdPushConstants, "vkCmdPushConstants");
    LOAD_DEV_FN(CmdDispatch, "vkCmdDispatch");
    LOAD_DEV_FN(CmdCopyBuffer, "vkCmdCopyBuffer");
    LOAD_DEV_FN(CmdCopyImage, "vkCmdCopyImage");
    LOAD_DEV_FN(CmdBlitImage, "vkCmdBlitImage");
    LOAD_DEV_FN(CmdCopyBufferToImage, "vkCmdCopyBufferToImage");
    LOAD_DEV_FN(CmdCopyImageToBuffer, "vkCmdCopyImageToBuffer");
    LOAD_DEV_FN(CmdPipelineBarrier, "vkCmdPipelineBarrier");
    LOAD_DEV_FN(CreateSwapchainKHR, "vkCreateSwapchainKHR");
    LOAD_DEV_FN(GetSwapchainImagesKHR, "vkGetSwapchainImagesKHR");
    #undef LOAD_DEV_FN

    if (dev->is_mali) {
        bifrost_bcn_init_device(dev);
        bifrost_logi("Bound Bifröst device bridge to %s (API %u.%u.%u, AFBC fmt_list=%d)",
            dev->device_name,
            VK_VERSION_MAJOR(dev->api_version),
            VK_VERSION_MINOR(dev->api_version),
            VK_VERSION_PATCH(dev->api_version),
            dev->has_native_image_format_list ? 1 : 0);
    }

    return VK_SUCCESS;
}

/* Device-level Intercepts */
static void VKAPI_CALL bifrost_DestroyDevice(VkDevice device, const VkAllocationCallbacks* pAllocator) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return;
    bifrost_export_telemetry(dev);
    bifrost_bcn_destroy_device(dev);
    PFN_vkDestroyDevice destroy_fn = dev->DestroyDevice;

    pthread_mutex_lock(&g_dispatch_lock);
    for (int i = 0; i < MAX_CMDBUFS; i++) {
        if (g_cmdbufs[i].dev == dev) {
            g_cmdbufs[i].cmd = VK_NULL_HANDLE;
            g_cmdbufs[i].dev = NULL;
        }
    }
    dev->device = VK_NULL_HANDLE;
    pthread_mutex_unlock(&g_dispatch_lock);

    if (destroy_fn) destroy_fn(device, pAllocator);
}

static VkResult VKAPI_CALL bifrost_DeviceWaitIdle(VkDevice device) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    VkResult r = dev->DeviceWaitIdle(device);
    if (r == VK_SUCCESS) {
        bifrost_bcn_flush_disk_cache(dev);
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
    if (r == VK_SUCCESS) {
        bifrost_bcn_flush_disk_cache(dev);
    }
    return r;
}

static VkResult VKAPI_CALL bifrost_CreateBuffer(
    VkDevice device,
    const VkBufferCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkBuffer* pBuffer) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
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
        bifrost_bcn_track_map(dev, memory, offset, *ppData);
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
    return bifrost_afbc_create_image(dev, pCreateInfo, pAllocator, pImage);
}

static void VKAPI_CALL bifrost_DestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks* pAllocator) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return;
    bifrost_bcn_unregister_image(dev, image);
    dev->DestroyImage(device, image, pAllocator);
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

static VkResult VKAPI_CALL bifrost_CreateImageView(
    VkDevice device,
    const VkImageViewCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkImageView* pView) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    VkImageViewCreateInfo mod = *pCreateInfo;
    VkFormat orig_fmt = VK_FORMAT_UNDEFINED, actual_fmt = VK_FORMAT_UNDEFINED;
    if (dev->is_mali && bifrost_bcn_lookup_image(dev, pCreateInfo->image, &orig_fmt, &actual_fmt)) {
        if (bifrost_is_bcn_format(mod.format)) {
            mod.format = bifrost_target_format_for_bcn(mod.format, g_bifrost_cfg.bcn_mode);
        } else {
            mod.format = actual_fmt;
        }
    }
    return dev->CreateImageView(device, &mod, pAllocator, pView);
}

static VkResult VKAPI_CALL bifrost_CreateSampler(
    VkDevice device,
    const VkSamplerCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSampler* pSampler) {
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (!dev) return VK_ERROR_DEVICE_LOST;
    VkSamplerCreateInfo mod = *pCreateInfo;
    if (dev->is_mali && !dev->has_native_custom_border_color &&
        (mod.borderColor == VK_BORDER_COLOR_FLOAT_CUSTOM_EXT || mod.borderColor == VK_BORDER_COLOR_INT_CUSTOM_EXT)) {
        mod.borderColor = (mod.borderColor == VK_BORDER_COLOR_INT_CUSTOM_EXT)
            ? VK_BORDER_COLOR_INT_TRANSPARENT_BLACK
            : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        mod.pNext = NULL;
    }
    return dev->CreateSampler(device, &mod, pAllocator, pSampler);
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
    return bifrost_sanitize_graphics_pipelines(dev, pipelineCache, createInfoCount, pCreateInfos, pAllocator, pPipelines);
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
            bifrost_register_cmdbuf(pCommandBuffers[i], dev);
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
            bifrost_unregister_cmdbuf(pCommandBuffers[i]);
        }
    }
    dev->FreeCommandBuffers(device, commandPool, commandBufferCount, pCommandBuffers);
}

static void VKAPI_CALL bifrost_CmdCopyBufferToImage(
    VkCommandBuffer commandBuffer,
    VkBuffer srcBuffer,
    VkImage dstImage,
    VkImageLayout dstImageLayout,
    uint32_t regionCount,
    const VkBufferImageCopy* pRegions) {
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (!dev) return;
    if (dev->is_mali && bifrost_bcn_intercept_copy_buffer_to_image(
            dev, commandBuffer, srcBuffer, dstImage, dstImageLayout, regionCount, pRegions)) {
        return;
    }
    dev->CmdCopyBufferToImage(commandBuffer, srcBuffer, dstImage, dstImageLayout, regionCount, pRegions);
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
    BifrostDeviceDispatch* dev = bifrost_get_device_by_cmdbuf(commandBuffer);
    if (!dev) return;
    if (dev->is_mali && bifrost_tbdr_is_swapchain_image(dev, dstImage)) {
        atomic_fetch_add(&g_bifrost_telemetry.swapchain_blits_intercepted, 1);
    }
    dev->CmdBlitImage(commandBuffer, srcImage, srcImageLayout, dstImage, dstImageLayout, regionCount, pRegions, filter);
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

/* Official Khronos ProcAddr Resolution */
BIFROST_EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* pName) {
    if (!pName) return NULL;
    if (strcmp(pName, "vkGetDeviceProcAddr") == 0) return (PFN_vkVoidFunction)vkGetDeviceProcAddr;
    if (strcmp(pName, "vkDestroyDevice") == 0) return (PFN_vkVoidFunction)bifrost_DestroyDevice;
    if (strcmp(pName, "vkDeviceWaitIdle") == 0) return (PFN_vkVoidFunction)bifrost_DeviceWaitIdle;
    if (strcmp(pName, "vkWaitForFences") == 0) return (PFN_vkVoidFunction)bifrost_WaitForFences;
    if (strcmp(pName, "vkCreateBuffer") == 0) return (PFN_vkVoidFunction)bifrost_CreateBuffer;
    if (strcmp(pName, "vkDestroyBuffer") == 0) return (PFN_vkVoidFunction)bifrost_DestroyBuffer;
    if (strcmp(pName, "vkBindBufferMemory") == 0) return (PFN_vkVoidFunction)bifrost_BindBufferMemory;
    if (strcmp(pName, "vkMapMemory") == 0) return (PFN_vkVoidFunction)bifrost_MapMemory;
    if (strcmp(pName, "vkUnmapMemory") == 0) return (PFN_vkVoidFunction)bifrost_UnmapMemory;
    if (strcmp(pName, "vkCreateImage") == 0) return (PFN_vkVoidFunction)bifrost_CreateImage;
    if (strcmp(pName, "vkDestroyImage") == 0) return (PFN_vkVoidFunction)bifrost_DestroyImage;
    if (strcmp(pName, "vkBindImageMemory") == 0) return (PFN_vkVoidFunction)bifrost_BindImageMemory;
    if (strcmp(pName, "vkCreateImageView") == 0) return (PFN_vkVoidFunction)bifrost_CreateImageView;
    if (strcmp(pName, "vkCreateSampler") == 0) return (PFN_vkVoidFunction)bifrost_CreateSampler;
    if (strcmp(pName, "vkCreateShaderModule") == 0) return (PFN_vkVoidFunction)bifrost_CreateShaderModule;
    if (strcmp(pName, "vkCreateGraphicsPipelines") == 0) return (PFN_vkVoidFunction)bifrost_CreateGraphicsPipelines;
    if (strcmp(pName, "vkAllocateCommandBuffers") == 0) return (PFN_vkVoidFunction)bifrost_AllocateCommandBuffers;
    if (strcmp(pName, "vkFreeCommandBuffers") == 0) return (PFN_vkVoidFunction)bifrost_FreeCommandBuffers;
    if (strcmp(pName, "vkCmdCopyBufferToImage") == 0) return (PFN_vkVoidFunction)bifrost_CmdCopyBufferToImage;
    if (strcmp(pName, "vkCmdBlitImage") == 0) return (PFN_vkVoidFunction)bifrost_CmdBlitImage;
    if (strcmp(pName, "vkCreateSwapchainKHR") == 0) return (PFN_vkVoidFunction)bifrost_CreateSwapchainKHR;

    /* Emulated Vulkan 1.2 / 1.3 entrypoints when missing on Mali Vulkan 1.1 drivers */
    BifrostDeviceDispatch* dev = bifrost_get_device_dispatch(device);
    if (strcmp(pName, "vkCmdPipelineBarrier2") == 0 || strcmp(pName, "vkCmdPipelineBarrier2KHR") == 0) {
        if (dev && !dev->has_native_sync2) return (PFN_vkVoidFunction)bifrost_CmdPipelineBarrier2KHR;
    }
    if (strcmp(pName, "vkCmdCopyBuffer2") == 0 || strcmp(pName, "vkCmdCopyBuffer2KHR") == 0) {
        if (dev && !dev->has_native_copy2) return (PFN_vkVoidFunction)bifrost_CmdCopyBuffer2KHR;
    }
    if (strcmp(pName, "vkCmdCopyBufferToImage2") == 0 || strcmp(pName, "vkCmdCopyBufferToImage2KHR") == 0) {
        return (PFN_vkVoidFunction)bifrost_CmdCopyBufferToImage2KHR;
    }
    if (strcmp(pName, "vkCmdCopyImageToBuffer2") == 0 || strcmp(pName, "vkCmdCopyImageToBuffer2KHR") == 0) {
        if (dev && !dev->has_native_copy2) return (PFN_vkVoidFunction)bifrost_CmdCopyImageToBuffer2KHR;
    }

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
    if (strcmp(pName, "vkDestroyInstance") == 0) return (PFN_vkVoidFunction)bifrost_DestroyInstance;
    if (strcmp(pName, "vkEnumeratePhysicalDevices") == 0) return (PFN_vkVoidFunction)bifrost_EnumeratePhysicalDevices;
    if (strcmp(pName, "vkGetPhysicalDeviceFeatures") == 0) return (PFN_vkVoidFunction)bifrost_GetPhysicalDeviceFeatures;
    if (strcmp(pName, "vkGetPhysicalDeviceFeatures2") == 0 || strcmp(pName, "vkGetPhysicalDeviceFeatures2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_GetPhysicalDeviceFeatures2;
    if (strcmp(pName, "vkGetPhysicalDeviceFormatProperties") == 0) return (PFN_vkVoidFunction)bifrost_GetPhysicalDeviceFormatProperties;
    if (strcmp(pName, "vkGetPhysicalDeviceFormatProperties2") == 0 || strcmp(pName, "vkGetPhysicalDeviceFormatProperties2KHR") == 0)
        return (PFN_vkVoidFunction)bifrost_GetPhysicalDeviceFormatProperties2;
    if (strcmp(pName, "vkEnumerateDeviceExtensionProperties") == 0) return (PFN_vkVoidFunction)bifrost_EnumerateDeviceExtensionProperties;
    if (strcmp(pName, "vkCreateDevice") == 0) return (PFN_vkVoidFunction)bifrost_CreateDevice;
    if (strcmp(pName, "vkGetDeviceProcAddr") == 0) return (PFN_vkVoidFunction)vkGetDeviceProcAddr;

    /* Device functions queried via vkGetInstanceProcAddr */
    PFN_vkVoidFunction dev_fn = vkGetDeviceProcAddr(VK_NULL_HANDLE, pName);
    if (dev_fn) return dev_fn;

    BifrostInstanceDispatch* inst = bifrost_get_instance_dispatch(instance);
    if (inst && inst->GetInstanceProcAddr) {
        return inst->GetInstanceProcAddr(instance, pName);
    }
    PFN_vkGetInstanceProcAddr fallback = get_fallback_backend_gipa();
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
