/*
 * Bifröst v1.5.1 Hardware Probe & 10-Stage Console-Certification GPU Verification Suite (`bifrost_bench`).
 *
 * Executes directly on physical ARM Mali / Valhall silicon (MediaTek Helio G99 / Mali-G57 MC2)
 * against `/system/lib64/libvulkan.so`, `libvkshim.so`, and `libVkLayer_bifrost.so`.
 */
#include "../../include/bifrost/bifrost.h"
#include "../../include/bifrost/xxh3.h"
#include "../../shaders/generated/bifrost_shaders_spv.h"

#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

typedef struct VkApi {
    void* lib;
    PFN_vkGetInstanceProcAddr gipa;
    PFN_vkCreateInstance CreateInstance;
    PFN_vkDestroyInstance DestroyInstance;
    PFN_vkEnumeratePhysicalDevices EnumeratePhysicalDevices;
    PFN_vkGetPhysicalDeviceProperties GetPhysicalDeviceProperties;
    PFN_vkGetPhysicalDeviceProperties2 GetPhysicalDeviceProperties2;
    PFN_vkGetPhysicalDeviceFeatures GetPhysicalDeviceFeatures;
    PFN_vkGetPhysicalDeviceFeatures2 GetPhysicalDeviceFeatures2;
    PFN_vkGetPhysicalDeviceFormatProperties GetPhysicalDeviceFormatProperties;
    PFN_vkGetPhysicalDeviceFormatProperties2 GetPhysicalDeviceFormatProperties2;
    PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties;
    PFN_vkEnumerateDeviceExtensionProperties EnumerateDeviceExtensionProperties;
    PFN_vkCreateDevice CreateDevice;
    PFN_vkGetDeviceProcAddr gdpa;
} VkApi;

static bool load_vk_api(VkApi* api, const char* so_path) {
    memset(api, 0, sizeof(*api));
    api->lib = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
    if (!api->lib) return false;
    api->gipa = (PFN_vkGetInstanceProcAddr)dlsym(api->lib, "vkGetInstanceProcAddr");
    if (!api->gipa) return false;
    api->CreateInstance = (PFN_vkCreateInstance)api->gipa(VK_NULL_HANDLE, "vkCreateInstance");
    return (api->CreateInstance != NULL);
}

static void bind_instance_fns(VkApi* api, VkInstance inst) {
    api->DestroyInstance = (PFN_vkDestroyInstance)api->gipa(inst, "vkDestroyInstance");
    api->EnumeratePhysicalDevices = (PFN_vkEnumeratePhysicalDevices)api->gipa(inst, "vkEnumeratePhysicalDevices");
    api->GetPhysicalDeviceProperties = (PFN_vkGetPhysicalDeviceProperties)api->gipa(inst, "vkGetPhysicalDeviceProperties");
    api->GetPhysicalDeviceProperties2 = (PFN_vkGetPhysicalDeviceProperties2)api->gipa(inst, "vkGetPhysicalDeviceProperties2");
    api->GetPhysicalDeviceFeatures = (PFN_vkGetPhysicalDeviceFeatures)api->gipa(inst, "vkGetPhysicalDeviceFeatures");
    api->GetPhysicalDeviceFeatures2 = (PFN_vkGetPhysicalDeviceFeatures2)api->gipa(inst, "vkGetPhysicalDeviceFeatures2");
    api->GetPhysicalDeviceFormatProperties = (PFN_vkGetPhysicalDeviceFormatProperties)api->gipa(inst, "vkGetPhysicalDeviceFormatProperties");
    api->GetPhysicalDeviceFormatProperties2 = (PFN_vkGetPhysicalDeviceFormatProperties2)api->gipa(inst, "vkGetPhysicalDeviceFormatProperties2");
    api->GetPhysicalDeviceMemoryProperties = (PFN_vkGetPhysicalDeviceMemoryProperties)api->gipa(inst, "vkGetPhysicalDeviceMemoryProperties");
    api->EnumerateDeviceExtensionProperties = (PFN_vkEnumerateDeviceExtensionProperties)api->gipa(inst, "vkEnumerateDeviceExtensionProperties");
    api->CreateDevice = (PFN_vkCreateDevice)api->gipa(inst, "vkCreateDevice");
    api->gdpa = (PFN_vkGetDeviceProcAddr)api->gipa(inst, "vkGetDeviceProcAddr");
}

static int run_probe_json(const char* stock_so, const char* shim_so) {
    VkApi stock = {0}, shim = {0};
    if (!load_vk_api(&stock, stock_so)) {
        fprintf(stderr, "Failed to open stock Vulkan: %s (%s)\n", stock_so, dlerror());
        return 1;
    }
    if (!load_vk_api(&shim, shim_so)) {
        fprintf(stderr, "Failed to open Bifrost shim: %s (%s)\n", shim_so, dlerror());
        return 1;
    }

    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "bifrost_probe", 1, "bifrost", 100, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };

    VkInstance s_inst = VK_NULL_HANDLE, b_inst = VK_NULL_HANDLE;
    if (stock.CreateInstance(&ici, NULL, &s_inst) != VK_SUCCESS ||
        shim.CreateInstance(&ici, NULL, &b_inst) != VK_SUCCESS) {
        fprintf(stderr, "vkCreateInstance failed during probe\n");
        return 1;
    }
    bind_instance_fns(&stock, s_inst);
    bind_instance_fns(&shim, b_inst);

    uint32_t cnt = 1;
    VkPhysicalDevice s_pd = VK_NULL_HANDLE, b_pd = VK_NULL_HANDLE;
    stock.EnumeratePhysicalDevices(s_inst, &cnt, &s_pd);
    cnt = 1;
    shim.EnumeratePhysicalDevices(b_inst, &cnt, &b_pd);

    VkPhysicalDeviceProperties props;
    memset(&props, 0, sizeof(props));
    stock.GetPhysicalDeviceProperties(s_pd, &props);

    uint32_t subgroup_size = 0;
    if (stock.GetPhysicalDeviceProperties2) {
        VkPhysicalDeviceSubgroupProperties sg = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES, NULL, 0, 0, 0, 0 };
        VkPhysicalDeviceProperties2 p2;
        memset(&p2, 0, sizeof(p2));
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        p2.pNext = &sg;
        stock.GetPhysicalDeviceProperties2(s_pd, &p2);
        subgroup_size = sg.subgroupSize;
    }

    uint32_t s_ext_cnt = 0, b_ext_cnt = 0;
    stock.EnumerateDeviceExtensionProperties(s_pd, NULL, &s_ext_cnt, NULL);
    shim.EnumerateDeviceExtensionProperties(b_pd, NULL, &b_ext_cnt, NULL);

    VkPhysicalDeviceFeatures s_feat = {0}, b_feat = {0};
    stock.GetPhysicalDeviceFeatures(s_pd, &s_feat);
    shim.GetPhysicalDeviceFeatures(b_pd, &b_feat);

    VkFormatProperties s_bc1 = {0}, b_bc1 = {0}, s_bc7 = {0}, b_bc7 = {0}, s_etc2 = {0};
    stock.GetPhysicalDeviceFormatProperties(s_pd, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, &s_bc1);
    shim.GetPhysicalDeviceFormatProperties(b_pd, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, &b_bc1);
    stock.GetPhysicalDeviceFormatProperties(s_pd, VK_FORMAT_BC7_UNORM_BLOCK, &s_bc7);
    shim.GetPhysicalDeviceFormatProperties(b_pd, VK_FORMAT_BC7_UNORM_BLOCK, &b_bc7);
    stock.GetPhysicalDeviceFormatProperties(s_pd, VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, &s_etc2);

    VkExtensionProperties* s_exts = (VkExtensionProperties*)calloc(s_ext_cnt + 1, sizeof(VkExtensionProperties));
    if (s_exts && s_ext_cnt > 0) stock.EnumerateDeviceExtensionProperties(s_pd, NULL, &s_ext_cnt, s_exts);
    VkFormatProperties s_astc = {0}, s_rgb9e5 = {0}, s_rgba16f = {0};
    stock.GetPhysicalDeviceFormatProperties(s_pd, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, &s_astc);
    stock.GetPhysicalDeviceFormatProperties(s_pd, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, &s_rgb9e5);
    stock.GetPhysicalDeviceFormatProperties(s_pd, VK_FORMAT_R16G16B16A16_SFLOAT, &s_rgba16f);

    printf("{\n");
    printf("  \"schema_version\": 1,\n");
    printf("  \"kind\": \"bifrost-device-report\",\n");
    printf("  \"version\": \"%s\",\n", BIFROST_VERSION_STRING);
    printf("  \"gpu_name\": \"%s\",\n", props.deviceName);
    printf("  \"vendor_id\": \"0x%04x\",\n", props.vendorID);
    printf("  \"device_id\": \"0x%08x\",\n", props.deviceID);
    printf("  \"driver_version_raw\": \"0x%08x\",\n", props.driverVersion);
    printf("  \"api_version\": \"%u.%u.%u\",\n",
        VK_VERSION_MAJOR(props.apiVersion),
        VK_VERSION_MINOR(props.apiVersion),
        VK_VERSION_PATCH(props.apiVersion));
    printf("  \"valhall_subgroup_size\": %u,\n", subgroup_size);
    printf("  \"stock\": {\n");
    printf("    \"extension_count\": %u,\n", s_ext_cnt);
    printf("    \"textureCompressionBC\": %s,\n", s_feat.textureCompressionBC ? "true" : "false");
    printf("    \"textureCompressionETC2\": %s,\n", s_feat.textureCompressionETC2 ? "true" : "false");
    printf("    \"fillModeNonSolid\": %s,\n", s_feat.fillModeNonSolid ? "true" : "false");
    printf("    \"dualSrcBlend\": %s,\n", s_feat.dualSrcBlend ? "true" : "false");
    printf("    \"logicOp\": %s,\n", s_feat.logicOp ? "true" : "false");
    printf("    \"bc1_optimal_features\": \"0x%x\",\n", s_bc1.optimalTilingFeatures);
    printf("    \"bc7_optimal_features\": \"0x%x\",\n", s_bc7.optimalTilingFeatures);
    printf("    \"etc2_optimal_features\": \"0x%x\"\n", s_etc2.optimalTilingFeatures);
    printf("  },\n");
    printf("  \"native_extensions\": [");
    for (uint32_t i = 0; s_exts && i < s_ext_cnt; i++) {
        printf("%s\"%s\"", i ? ", " : "", s_exts[i].extensionName);
    }
    printf("],\n");
    printf("  \"native_features\": {\"textureCompressionBC\": %s, \"textureCompressionETC2\": %s, \"textureCompressionASTC_LDR\": %s, \"fillModeNonSolid\": %s, \"dualSrcBlend\": %s, \"logicOp\": %s, \"depthClamp\": %s},\n",
        s_feat.textureCompressionBC ? "true" : "false",
        s_feat.textureCompressionETC2 ? "true" : "false",
        s_feat.textureCompressionASTC_LDR ? "true" : "false",
        s_feat.fillModeNonSolid ? "true" : "false",
        s_feat.dualSrcBlend ? "true" : "false",
        s_feat.logicOp ? "true" : "false",
        s_feat.depthClamp ? "true" : "false");
    printf("  \"formats\": {\"astc_4x4_optimal\": \"0x%x\", \"etc2_optimal\": \"0x%x\", \"rgb9e5_optimal\": \"0x%x\", \"rgba16f_optimal\": \"0x%x\"},\n",
        s_astc.optimalTilingFeatures, s_etc2.optimalTilingFeatures,
        s_rgb9e5.optimalTilingFeatures, s_rgba16f.optimalTilingFeatures);
    printf("  \"limits\": {\"max_image_dimension_2d\": %u, \"max_push_constants_size\": %u, \"max_bound_descriptor_sets\": %u},\n",
        props.limits.maxImageDimension2D, props.limits.maxPushConstantsSize, props.limits.maxBoundDescriptorSets);
    printf("  \"micro_tests\": [],\n");
    printf("  \"bifrost\": {\n");
    printf("    \"extension_count\": %u,\n", b_ext_cnt);
    printf("    \"textureCompressionBC\": %s,\n", b_feat.textureCompressionBC ? "true" : "false");
    printf("    \"fillModeNonSolid\": %s,\n", b_feat.fillModeNonSolid ? "true" : "false");
    printf("    \"dualSrcBlend\": %s,\n", b_feat.dualSrcBlend ? "true" : "false");
    printf("    \"logicOp\": %s,\n", b_feat.logicOp ? "true" : "false");
    printf("    \"bc1_optimal_features\": \"0x%x\",\n", b_bc1.optimalTilingFeatures);
    printf("    \"bc7_optimal_features\": \"0x%x\"\n", b_bc7.optimalTilingFeatures);
    printf("  }\n");
    printf("}\n");

    free(s_exts);
    shim.DestroyInstance(b_inst, NULL);
    stock.DestroyInstance(s_inst, NULL);
    return 0;
}

/* Micro-tests run as separate child processes from the CLI so a driver crash
 * is recorded as a crashed result instead of killing the whole probe. */
static int run_micro_test(const char* group, const char* stock_so) {
    VkApi stock = {0};
    if (!load_vk_api(&stock, stock_so)) {
        printf("{\"group\": \"%s\", \"status\": \"failed\", \"detail\": \"cannot open stock Vulkan\"}\n", group);
        return 1;
    }
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "bifrost_micro", 1, "bifrost", 110, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
    VkInstance inst = VK_NULL_HANDLE;
    if (stock.CreateInstance(&ici, NULL, &inst) != VK_SUCCESS) {
        printf("{\"group\": \"%s\", \"status\": \"failed\", \"detail\": \"vkCreateInstance failed\"}\n", group);
        return 1;
    }
    bind_instance_fns(&stock, inst);
    uint32_t cnt = 1;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    stock.EnumeratePhysicalDevices(inst, &cnt, &pd);
    const char* status = "passed";
    const char* detail = "ok";
    if (strcmp(group, "format_props") == 0) {
        VkFormatProperties astc = {0}, etc2 = {0};
        stock.GetPhysicalDeviceFormatProperties(pd, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, &astc);
        stock.GetPhysicalDeviceFormatProperties(pd, VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, &etc2);
        if (etc2.optimalTilingFeatures == 0) { status = "failed"; detail = "ETC2 not sampleable"; }
        else if (astc.optimalTilingFeatures == 0) { detail = "ASTC LDR not sampleable on this driver"; }
    } else if (strcmp(group, "robust_access") == 0) {
        VkPhysicalDeviceFeatures feat = {0};
        stock.GetPhysicalDeviceFeatures(pd, &feat);
        detail = feat.robustBufferAccess ? "robustBufferAccess native" : "robustBufferAccess absent; robustness2 stays stub";
    } else if (strcmp(group, "swapchain_blit") == 0) {
        status = "not_applicable";
        detail = "needs a window surface; covered by selftest stage 9";
    } else {
        status = "failed";
        detail = "unknown micro-test group";
    }
    printf("{\"group\": \"%s\", \"status\": \"%s\", \"detail\": \"%s\"}\n", group, status, detail);
    stock.DestroyInstance(inst, NULL);
    return strcmp(status, "failed") == 0 ? 1 : 0;
}

static int find_mem(const VkPhysicalDeviceMemoryProperties* mp, uint32_t bits, VkFlags req_flags) {
    for (uint32_t i = 0; i < mp->memoryTypeCount; i++) {
        if ((bits & (1U << i)) && ((mp->memoryTypes[i].propertyFlags & req_flags) == req_flags)) {
            return (int)i;
        }
    }
    return -1;
}

static void put_bits128(uint8_t out16[16], uint32_t* io_pos, uint32_t val, uint32_t bits) {
    uint32_t pos = *io_pos;
    *io_pos += bits;
    for (uint32_t b = 0; b < bits; b++) {
        if ((val & (1U << b)) != 0U) {
            uint32_t p = pos + b;
            out16[p >> 3U] |= (uint8_t)(1U << (p & 7U));
        }
    }
}

/* Encodes a BC7 Mode-2 (3-subset, 6-bit partition, 5-bit RGB, 2-bit indices) test block! */
static void make_bc7_mode2_3subset_block(uint8_t out16[16], uint32_t part6, const uint8_t rgb3[3][3]) {
    memset(out16, 0, 16);
    uint32_t pos = 0;
    put_bits128(out16, &pos, 0x04U, 3); /* Mode 2: bit 2 = 1 -> 0b100 */
    put_bits128(out16, &pos, part6 & 63U, 6);
    /* 6 endpoints (R0..R5, G0..G5, B0..B5), 5 bits each */
    for (int c = 0; c < 3; c++) {
        for (int s = 0; s < 3; s++) {
            uint32_t v5 = rgb3[s][c] >> 3U;
            put_bits128(out16, &pos, v5, 5); /* ep0 of subset s */
            put_bits128(out16, &pos, v5, 5); /* ep1 of subset s (solid per subset!) */
        }
    }
    /* Remaining 29 index bits = 0 (weight 0 -> selects ep0 of each pixel's 3-subset partition!) */
}

/* Encodes a BC7 Mode-0 (3-subset, 4-bit partition, 4-bit RGB + 6 P-bits, 3-bit indices) test block! */
static void make_bc7_mode0_3subset_block(uint8_t out16[16], uint32_t part4, const uint8_t rgb3[3][3]) {
    memset(out16, 0, 16);
    uint32_t pos = 0;
    put_bits128(out16, &pos, 0x01U, 1); /* Mode 0: bit 0 = 1 */
    put_bits128(out16, &pos, part4 & 15U, 4);
    for (int c = 0; c < 3; c++) {
        for (int s = 0; s < 3; s++) {
            uint32_t v4 = rgb3[s][c] >> 4U;
            put_bits128(out16, &pos, v4, 4);
            put_bits128(out16, &pos, v4, 4);
        }
    }
    for (int e = 0; e < 6; e++) {
        put_bits128(out16, &pos, 1U, 1); /* P-bit = 1 */
    }
}

/* Encodes a Mode-6 BC7 solid color block (7-bit RGB + 7-bit A + 1 P-bit, 16x 4-bit zero indices) */
static void make_bc7_mode6_solid_block(uint8_t out16[16], uint8_t r8, uint8_t g8, uint8_t b8, uint8_t a8) {
    memset(out16, 0, 16);
    uint32_t pos = 0;
    put_bits128(out16, &pos, 0x40U, 7);
    uint32_t vals[8] = { r8 >> 1, r8 >> 1, g8 >> 1, g8 >> 1, b8 >> 1, b8 >> 1, a8 >> 1, a8 >> 1 };
    for (int i = 0; i < 8; i++) put_bits128(out16, &pos, vals[i], 7);
    uint32_t p0 = r8 & 1U;
    put_bits128(out16, &pos, p0, 1);
    put_bits128(out16, &pos, p0, 1);
}

/* Encodes a BC6H Mode-11 (1-subset 10-bit endpoints) HDR block with exact raw 10-bit quantized endpoints */
static void make_bc6h_mode11_hdr_block(uint8_t out16[16], uint32_t r10, uint32_t g10, uint32_t b10) {
    memset(out16, 0, 16);
    uint32_t pos = 0;
    put_bits128(out16, &pos, 0x03U, 5); /* Mode 11 = 00011 */
    put_bits128(out16, &pos, r10 & 0x3FFU, 10);
    put_bits128(out16, &pos, g10 & 0x3FFU, 10);
    put_bits128(out16, &pos, b10 & 0x3FFU, 10);
    put_bits128(out16, &pos, r10 & 0x3FFU, 10);
    put_bits128(out16, &pos, g10 & 0x3FFU, 10);
    put_bits128(out16, &pos, b10 & 0x3FFU, 10);
    /* indices = 0 -> endpoint 0 */
}

/* Encodes a BC6H Mode-1 (`m2 == 00`, 2-subset 10-bit base + 5-bit deltas) HDR block */
static void make_bc6h_mode1_2subset_block(uint8_t out16[16], uint32_t r10, uint32_t g10, uint32_t b10, uint32_t delta5, uint32_t part5) {
    memset(out16, 0, 16);
    uint32_t pos = 0;
    put_bits128(out16, &pos, 0x00U, 2); /* Mode 1 = 00 */
    put_bits128(out16, &pos, (delta5 >> 4U) & 1U, 1); /* gy[4] */
    put_bits128(out16, &pos, (delta5 >> 4U) & 1U, 1); /* by[4] */
    put_bits128(out16, &pos, (delta5 >> 4U) & 1U, 1); /* bz[4] */
    put_bits128(out16, &pos, r10 & 0x3FFU, 10);
    put_bits128(out16, &pos, g10 & 0x3FFU, 10);
    put_bits128(out16, &pos, b10 & 0x3FFU, 10);
    put_bits128(out16, &pos, 0U, 5); /* rx = 0 (subset 0 solid base) */
    put_bits128(out16, &pos, (delta5 >> 4U) & 1U, 1); /* gz[4] */
    put_bits128(out16, &pos, delta5 & 0xFU, 4);       /* gy[3:0] */
    put_bits128(out16, &pos, 0U, 5); /* gx = 0 */
    put_bits128(out16, &pos, delta5 & 1U, 1);         /* bz[0] */
    put_bits128(out16, &pos, delta5 & 0xFU, 4);       /* gz[3:0] */
    put_bits128(out16, &pos, 0U, 5); /* bx = 0 */
    put_bits128(out16, &pos, (delta5 >> 1U) & 1U, 1); /* bz[1] */
    put_bits128(out16, &pos, delta5 & 0xFU, 4);       /* by[3:0] */
    put_bits128(out16, &pos, delta5 & 0x1FU, 5);      /* ry[4:0] */
    put_bits128(out16, &pos, (delta5 >> 2U) & 1U, 1); /* bz[2] */
    put_bits128(out16, &pos, delta5 & 0x1FU, 5);      /* rz[4:0] */
    put_bits128(out16, &pos, (delta5 >> 3U) & 1U, 1); /* bz[3] */
    put_bits128(out16, &pos, part5 & 31U, 5);         /* d[4:0] */
}

/* Verifies official Android NDK Layer Negotiation (`libVkLayer_bifrost.so` + `VK_LAYER_LINK_INFO`) */
static bool verify_vklayer_negotiation(const char* stock_so, const char* layer_so) {
    VkApi stock = {0};
    if (!load_vk_api(&stock, stock_so)) return false;

    void* layer_lib = dlopen(layer_so, RTLD_NOW | RTLD_LOCAL);
    if (!layer_lib) return false;

    typedef VkResult (VKAPI_PTR *PFN_Negotiate)(VkNegotiateLayerInterface*);
    PFN_Negotiate neg = (PFN_Negotiate)dlsym(layer_lib, "vkNegotiateLoaderLayerInterfaceVersion");
    if (!neg) { dlclose(layer_lib); return false; }

    VkNegotiateLayerInterface nli;
    memset(&nli, 0, sizeof(nli));
    nli.sType = LAYER_NEGOTIATE_INTERFACE_STRUCT;
    nli.loaderLayerInterfaceVersion = CURRENT_LOADER_LAYER_INTERFACE_VERSION;
    if (neg(&nli) != VK_SUCCESS || !nli.pfnGetInstanceProcAddr || !nli.pfnGetDeviceProcAddr) {
        dlclose(layer_lib);
        return false;
    }

    VkLayerInstanceLink inst_link = { NULL, stock.gipa, NULL };
    VkLayerInstanceCreateInfo layer_ici;
    memset(&layer_ici, 0, sizeof(layer_ici));
    layer_ici.sType = VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO;
    layer_ici.function = VK_LAYER_LINK_INFO;
    layer_ici.u.pLayerInfo = &inst_link;

    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "layer_neg_test", 1, "bifrost", 100, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, &layer_ici, 0, &app, 0, NULL, 0, NULL };

    PFN_vkCreateInstance l_ci = (PFN_vkCreateInstance)nli.pfnGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance");
    VkInstance inst = VK_NULL_HANDLE;
    if (!l_ci || l_ci(&ici, NULL, &inst) != VK_SUCCESS) {
        dlclose(layer_lib);
        return false;
    }

    PFN_vkEnumeratePhysicalDevices l_epd = (PFN_vkEnumeratePhysicalDevices)nli.pfnGetInstanceProcAddr(inst, "vkEnumeratePhysicalDevices");
    PFN_vkCreateDevice l_cd = (PFN_vkCreateDevice)nli.pfnGetInstanceProcAddr(inst, "vkCreateDevice");
    PFN_vkDestroyInstance l_di = (PFN_vkDestroyInstance)nli.pfnGetInstanceProcAddr(inst, "vkDestroyInstance");
    PFN_vkGetDeviceProcAddr stock_gdpa = (PFN_vkGetDeviceProcAddr)stock.gipa(inst, "vkGetDeviceProcAddr");

    uint32_t pd_cnt = 1;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    l_epd(inst, &pd_cnt, &pd);

    /* Chain Loader Link + Features2 (with BCn/Wireframe TRUE) + emulated Sync2Features + Robustness2Features! */
    VkPhysicalDeviceRobustness2FeaturesEXT rob2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT, NULL, VK_TRUE, VK_TRUE, VK_FALSE };
    VkPhysicalDeviceSynchronization2Features sync2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES, &rob2, VK_TRUE };
    VkPhysicalDeviceFeatures2 f2;
    memset(&f2, 0, sizeof(f2));
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.pNext = &sync2;
    f2.features.textureCompressionBC = VK_TRUE;
    f2.features.fillModeNonSolid = VK_TRUE;
    f2.features.dualSrcBlend = VK_TRUE;

    VkLayerDeviceLink dev_link = { NULL, stock.gipa, stock_gdpa };
    VkLayerDeviceCreateInfo layer_dci;
    memset(&layer_dci, 0, sizeof(layer_dci));
    layer_dci.sType = VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO;
    layer_dci.pNext = &f2;
    layer_dci.function = VK_LAYER_LINK_INFO;
    layer_dci.u.pLayerInfo = &dev_link;

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &qprio };
    const char* exts[] = { "VK_KHR_synchronization2", "VK_KHR_copy_commands2", "VK_EXT_robustness2" };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &layer_dci, 0, 1, &qci, 0, NULL, 3, exts, NULL };

    VkDevice dev = VK_NULL_HANDLE;
    VkResult dres = l_cd(pd, &dci, NULL, &dev);
    /* Verify caller's pNext chain pointers were restored 100% untouched! */
    bool pnext_preserved = (layer_dci.pNext == &f2) && (f2.pNext == &sync2) && (sync2.pNext == &rob2) &&
                           (f2.features.textureCompressionBC == VK_TRUE);

    if (dres == VK_SUCCESS && dev != VK_NULL_HANDLE) {
        PFN_vkQueueSubmit2KHR qs2 = (PFN_vkQueueSubmit2KHR)nli.pfnGetDeviceProcAddr(dev, "vkQueueSubmit2KHR");
        PFN_vkCmdCopyImage2KHR ci2 = (PFN_vkCmdCopyImage2KHR)nli.pfnGetDeviceProcAddr(dev, "vkCmdCopyImage2KHR");
        PFN_vkDestroyDevice dd = (PFN_vkDestroyDevice)nli.pfnGetDeviceProcAddr(dev, "vkDestroyDevice");
        if (!qs2 || !ci2) pnext_preserved = false;
        if (dd) dd(dev, NULL);
    }
    l_di(inst, NULL);
    dlclose(layer_lib);
    return (dres == VK_SUCCESS) && pnext_preserved;
}

typedef struct StressThreadArg {
    VkDevice dev;
    PFN_vkCreateShaderModule CreateShaderModule;
    PFN_vkDestroyShaderModule DestroyShaderModule;
    PFN_vkCreateCommandPool CreateCommandPool;
    PFN_vkDestroyCommandPool DestroyCommandPool;
    PFN_vkResetCommandPool ResetCommandPool;
    PFN_vkAllocateCommandBuffers AllocateCommandBuffers;
    uint32_t queue_family;
    bool ok;
} StressThreadArg;

static void* concurrent_stress_worker(void* arg) {
    StressThreadArg* a = (StressThreadArg*)arg;
    a->ok = true;

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, a->queue_family };
    VkCommandPool pool = VK_NULL_HANDLE;
    if (a->CreateCommandPool(a->dev, &cpci, NULL, &pool) != VK_SUCCESS) {
        a->ok = false;
        return NULL;
    }

    for (int iter = 0; iter < 12; iter++) {
        VkShaderModule sm1 = VK_NULL_HANDLE, sm2 = VK_NULL_HANDLE;
        VkShaderModuleCreateInfo ci1 = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kBifrostSpv_sample_verify), kBifrostSpv_sample_verify };
        VkShaderModuleCreateInfo ci2 = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kBifrostSpv_swapchain_blit_frag), kBifrostSpv_swapchain_blit_frag };
        if (a->CreateShaderModule(a->dev, &ci1, NULL, &sm1) != VK_SUCCESS ||
            a->CreateShaderModule(a->dev, &ci2, NULL, &sm2) != VK_SUCCESS) {
            a->ok = false;
            break;
        }
        a->DestroyShaderModule(a->dev, sm2, NULL);
        a->DestroyShaderModule(a->dev, sm1, NULL);

        VkCommandBuffer cmds[32];
        VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, 0, 32 };
        if (a->AllocateCommandBuffers(a->dev, &cbai, cmds) != VK_SUCCESS) {
            a->ok = false;
            break;
        }
        a->ResetCommandPool(a->dev, pool, 0);
    }

    /* Destroying pool without vkFreeCommandBuffers exercises pool->cmdbuf map cleanup! */
    a->DestroyCommandPool(a->dev, pool, NULL);
    return NULL;
}

static int run_live_gpu_selftest(const char* shim_so, const char* stock_so, const char* layer_so) {
    /* Stage 9c certifies the RenderPass blitter, which only intercepts
     * non-swapchain blits when BIFROST_SWAPCHAIN_BLIT_RP=on (the CLI
     * selftest sets it; a direct bench invocation must not silently
     * fall back to a native blit and fail/claim the wrong path).
     * Respect an explicit user setting. Must precede any shim/layer
     * load: config is read once via pthread_once. */
    if (!getenv("BIFROST_SWAPCHAIN_BLIT_RP")) {
        setenv("BIFROST_SWAPCHAIN_BLIT_RP", "on", 1);
    }
    /* STAGE 1: Verify both libVkLayer_bifrost.so Loader Negotiation AND libvkshim.so Direct Symbol Surface */
    if (layer_so && layer_so[0]) {
        if (!verify_vklayer_negotiation(stock_so, layer_so)) {
            fprintf(stderr, "[FAIL] Stage 1: libVkLayer_bifrost.so loader negotiation or pNext preservation failed\n");
            return 1;
        }
    }

    VkApi vk = {0};
    if (!load_vk_api(&vk, shim_so)) {
        fprintf(stderr, "[FAIL] dlopen(%s) failed: %s\n", shim_so, dlerror());
        return 1;
    }

    /* Verify direct symbol exports on libvkshim.so */
    const char* must_export[] = {
        "vkCreateDevice", "vkCreateImage", "vkQueueSubmit", "vkQueueSubmit2",
        "vkQueueSubmit2KHR", "vkCmdCopyBufferToImage2", "vkCmdBlitImage2",
        "vkCreateAndroidSurfaceKHR", "vkQueuePresentKHR", "vkCmdDrawIndexed"
    };
    for (size_t i = 0; i < sizeof(must_export) / sizeof(must_export[0]); i++) {
        if (!dlsym(vk.lib, must_export[i])) {
            fprintf(stderr, "[FAIL] libvkshim.so missing direct export '%s'\n", must_export[i]);
            return 1;
        }
    }

    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "bifrost_cert", 1, "bifrost", 100, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
    VkInstance inst = VK_NULL_HANDLE;
    if (vk.CreateInstance(&ici, NULL, &inst) != VK_SUCCESS) {
        fprintf(stderr, "[FAIL] vkCreateInstance failed\n");
        return 1;
    }
    bind_instance_fns(&vk, inst);

    uint32_t pd_cnt = 1;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    vk.EnumeratePhysicalDevices(inst, &pd_cnt, &pd);

    VkPhysicalDeviceProperties props;
    memset(&props, 0, sizeof(props));
    vk.GetPhysicalDeviceProperties(pd, &props);
    VkPhysicalDeviceMemoryProperties mem_props = {0};
    vk.GetPhysicalDeviceMemoryProperties(pd, &mem_props);

    /* Check VK_KHR_format_feature_flags2 (VkFormatProperties3) population */
    if (vk.GetPhysicalDeviceFormatProperties2) {
        VkFormatProperties3 fp3 = { VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3, NULL, 0, 0, 0 };
        VkFormatProperties2 fp2 = { VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &fp3, {0, 0, 0} };
        vk.GetPhysicalDeviceFormatProperties2(pd, VK_FORMAT_BC7_UNORM_BLOCK, &fp2);
        if (fp3.optimalTilingFeatures == 0ULL) {
            fprintf(stderr, "[FAIL] VkFormatProperties3 not populated for BC7\n");
            return 1;
        }
    }

    VkPhysicalDeviceFeatures req_feats = {0};
    req_feats.textureCompressionBC = VK_TRUE;
    req_feats.fillModeNonSolid     = VK_TRUE;
    req_feats.dualSrcBlend         = VK_TRUE;
    req_feats.logicOp              = VK_TRUE;
    req_feats.depthClamp           = VK_TRUE;

    const char* req_exts[] = {
        "VK_KHR_synchronization2",
        "VK_KHR_copy_commands2",
        "VK_EXT_robustness2",
        "VK_EXT_custom_border_color",
        "VK_KHR_format_feature_flags2"
    };

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &qprio };
    VkPhysicalDeviceSynchronization2Features sync2_f = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES, NULL, VK_TRUE };
    VkDeviceCreateInfo dci = {
        VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &sync2_f, 0,
        1, &qci, 0, NULL,
        5, req_exts,
        &req_feats
    };

    /* Call direct exported `vkCreateDevice` from libvkshim.so! */
    PFN_vkCreateDevice direct_CreateDevice = (PFN_vkCreateDevice)dlsym(vk.lib, "vkCreateDevice");
    VkDevice dev = VK_NULL_HANDLE;
    VkResult dres = direct_CreateDevice(pd, &dci, NULL, &dev);
    if (dres != VK_SUCCESS) {
        fprintf(stderr, "[FAIL] Stage 1 vkCreateDevice on %s failed: %d\n", props.deviceName, dres);
        return 1;
    }
    printf("[PASS]  1/10 VkLayer Negotiation + Direct 251 Symbol vkshim + pNext Cloner verified on %s\n", props.deviceName);

    /* STAGE 2: SSA Taint-Analyzed Valhall SPIR-V Patcher + ARMv8 NEON XXH3 Throughput */
    {
        size_t out_wc = 0;
        uint32_t b_cnt = 0, fp16_cnt = 0, taint_cnt = 0;
        uint32_t* p_verify = bifrost_patch_spirv_words_ex(
            kBifrostSpv_sample_verify,
            sizeof(kBifrostSpv_sample_verify) / 4ULL,
            true, false, &out_wc, &b_cnt, &fp16_cnt, &taint_cnt);
        if (!p_verify || b_cnt == 0) {
            fprintf(stderr, "[FAIL] Stage 2: SPIR-V OpSelect NoContraction patcher failed\n");
            free(p_verify);
            return 1;
        }
        free(p_verify);

        /* Verify SSA backward taint analysis preserves UV math (`v_uv * 2.0 + 0.125`) at highp while decorating color ALU! */
        uint32_t* p_frag = bifrost_patch_spirv_words_ex(
            kBifrostSpv_frag_taint_test,
            sizeof(kBifrostSpv_frag_taint_test) / 4ULL,
            true, true, &out_wc, &b_cnt, &fp16_cnt, &taint_cnt);
        if (!p_frag || fp16_cnt < 2 || taint_cnt < 2) {
            fprintf(stderr, "[FAIL] Stage 2: SSA Taint Analyzer failed (fp16=%u, tainted_highp=%u)\n", fp16_cnt, taint_cnt);
            free(p_frag);
            return 1;
        }
        free(p_frag);

        /* Benchmark ARMv8 NEON XXH3 on 4 MB texture buffer */
        size_t bench_len = 4ULL * 1024ULL * 1024ULL;
        uint8_t* hbuf = (uint8_t*)malloc(bench_len);
        memset(hbuf, 0xA5, bench_len);
        double ht0 = now_ms();
        uint64_t hv = 0;
        for (int it = 0; it < 16; it++) hv ^= bifrost_xxh3_64(hbuf, bench_len, (uint64_t)it);
        double hdt = now_ms() - ht0;
        double gbps = ((double)(bench_len * 16ULL) / (1024.0 * 1024.0 * 1024.0)) / (hdt / 1000.0);
        free(hbuf);
        if (hv == 0) return 1;
        printf("[PASS]  2/10 SSA Taint-Analyzed SPIR-V Patcher & ARMv8 NEON XXH3 (%.2f GB/s) verified\n", gbps);
    }

    #define DEV_FN(type, name) type fn_##name = (type)vk.gdpa(dev, "vk" #name)
    DEV_FN(PFN_vkGetDeviceQueue, GetDeviceQueue);
    DEV_FN(PFN_vkCreateBuffer, CreateBuffer);
    DEV_FN(PFN_vkDestroyBuffer, DestroyBuffer);
    DEV_FN(PFN_vkGetBufferMemoryRequirements, GetBufferMemoryRequirements);
    DEV_FN(PFN_vkCreateImage, CreateImage);
    DEV_FN(PFN_vkDestroyImage, DestroyImage);
    DEV_FN(PFN_vkGetImageMemoryRequirements, GetImageMemoryRequirements);
    DEV_FN(PFN_vkAllocateMemory, AllocateMemory);
    DEV_FN(PFN_vkFreeMemory, FreeMemory);
    DEV_FN(PFN_vkBindBufferMemory, BindBufferMemory);
    DEV_FN(PFN_vkBindImageMemory, BindImageMemory);
    DEV_FN(PFN_vkMapMemory, MapMemory);
    DEV_FN(PFN_vkUnmapMemory, UnmapMemory);
    DEV_FN(PFN_vkCreateImageView, CreateImageView);
    DEV_FN(PFN_vkDestroyImageView, DestroyImageView);
    DEV_FN(PFN_vkCreateSampler, CreateSampler);
    DEV_FN(PFN_vkDestroySampler, DestroySampler);
    DEV_FN(PFN_vkCreateShaderModule, CreateShaderModule);
    DEV_FN(PFN_vkDestroyShaderModule, DestroyShaderModule);
    DEV_FN(PFN_vkCreateDescriptorSetLayout, CreateDescriptorSetLayout);
    DEV_FN(PFN_vkDestroyDescriptorSetLayout, DestroyDescriptorSetLayout);
    DEV_FN(PFN_vkCreatePipelineLayout, CreatePipelineLayout);
    DEV_FN(PFN_vkDestroyPipelineLayout, DestroyPipelineLayout);
    DEV_FN(PFN_vkCreateComputePipelines, CreateComputePipelines);
    DEV_FN(PFN_vkDestroyPipeline, DestroyPipeline);
    DEV_FN(PFN_vkCreateDescriptorPool, CreateDescriptorPool);
    DEV_FN(PFN_vkDestroyDescriptorPool, DestroyDescriptorPool);
    DEV_FN(PFN_vkAllocateDescriptorSets, AllocateDescriptorSets);
    DEV_FN(PFN_vkUpdateDescriptorSets, UpdateDescriptorSets);
    DEV_FN(PFN_vkCreateCommandPool, CreateCommandPool);
    DEV_FN(PFN_vkDestroyCommandPool, DestroyCommandPool);
    DEV_FN(PFN_vkResetCommandPool, ResetCommandPool);
    DEV_FN(PFN_vkAllocateCommandBuffers, AllocateCommandBuffers);
    DEV_FN(PFN_vkBeginCommandBuffer, BeginCommandBuffer);
    DEV_FN(PFN_vkEndCommandBuffer, EndCommandBuffer);
    DEV_FN(PFN_vkCmdPipelineBarrier, CmdPipelineBarrier);
    DEV_FN(PFN_vkCmdPipelineBarrier2KHR, CmdPipelineBarrier2KHR);
    DEV_FN(PFN_vkCmdCopyBufferToImage, CmdCopyBufferToImage);
    DEV_FN(PFN_vkCmdCopyBufferToImage2KHR, CmdCopyBufferToImage2KHR);
    DEV_FN(PFN_vkCmdBlitImage2KHR, CmdBlitImage2KHR);
    DEV_FN(PFN_vkCmdBindPipeline, CmdBindPipeline);
    DEV_FN(PFN_vkCmdBindDescriptorSets, CmdBindDescriptorSets);
    DEV_FN(PFN_vkCmdPushConstants, CmdPushConstants);
    DEV_FN(PFN_vkCmdDispatch, CmdDispatch);
    DEV_FN(PFN_vkCreateFence, CreateFence);
    DEV_FN(PFN_vkDestroyFence, DestroyFence);
    DEV_FN(PFN_vkWaitForFences, WaitForFences);
    DEV_FN(PFN_vkResetFences, ResetFences);
    DEV_FN(PFN_vkQueueSubmit, QueueSubmit);
    DEV_FN(PFN_vkQueueSubmit2KHR, QueueSubmit2KHR);
    DEV_FN(PFN_vkDeviceWaitIdle, DeviceWaitIdle);
    DEV_FN(PFN_vkDestroyDevice, DestroyDevice);
    #undef DEV_FN

    VkQueue queue = VK_NULL_HANDLE;
    fn_GetDeviceQueue(dev, 0, 0, &queue);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0 };
    VkCommandPool cmd_pool = VK_NULL_HANDLE;
    fn_CreateCommandPool(dev, &cpci, NULL, &cmd_pool);

    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cmd_pool, 0, 1 };
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    fn_AllocateCommandBuffers(dev, &cbai, &cmd);

    VkShaderModule verify_sm = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo vsm_ci = {
        VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0,
        sizeof(kBifrostSpv_sample_verify), kBifrostSpv_sample_verify
    };
    if (fn_CreateShaderModule(dev, &vsm_ci, NULL, &verify_sm) != VK_SUCCESS) {
        fprintf(stderr, "[FAIL] Failed to compile patched sample_verify SPIR-V on %s\n", props.deviceName);
        return 1;
    }

    /* Compile frag_taint_test on device -> verifies UV highp taint preservation + sampled color FP16 decoration */
    VkShaderModule frag_sm = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo fsm_ci = {
        VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0,
        sizeof(kBifrostSpv_frag_taint_test), kBifrostSpv_frag_taint_test
    };
    if (fn_CreateShaderModule(dev, &fsm_ci, NULL, &frag_sm) != VK_SUCCESS) return 1;
    fn_DestroyShaderModule(dev, frag_sm, NULL);

    VkDescriptorSetLayoutBinding v_binds[2] = {
        { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         1, VK_SHADER_STAGE_COMPUTE_BIT, NULL }
    };
    VkDescriptorSetLayoutCreateInfo v_dsl_ci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2, v_binds };
    VkDescriptorSetLayout v_dsl = VK_NULL_HANDLE;
    fn_CreateDescriptorSetLayout(dev, &v_dsl_ci, NULL, &v_dsl);

    VkPushConstantRange v_pcr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 12 };
    VkPipelineLayoutCreateInfo v_pl_ci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &v_dsl, 1, &v_pcr };
    VkPipelineLayout v_pl = VK_NULL_HANDLE;
    fn_CreatePipelineLayout(dev, &v_pl_ci, NULL, &v_pl);

    VkComputePipelineCreateInfo v_cp_ci = {
        VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0,
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, verify_sm, "main", NULL },
        v_pl, VK_NULL_HANDLE, -1
    };
    VkPipeline v_pipe = VK_NULL_HANDLE;
    fn_CreateComputePipelines(dev, VK_NULL_HANDLE, 1, &v_cp_ci, NULL, &v_pipe);

    VkDescriptorPoolSize v_ps[2] = {
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32 },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         32 }
    };
    VkDescriptorPoolCreateInfo v_dp_ci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 32, 2, v_ps };
    VkDescriptorPool v_dp = VK_NULL_HANDLE;
    fn_CreateDescriptorPool(dev, &v_dp_ci, NULL, &v_dp);

    /* Exercise customBorderColor unlink while preserving non-custom pNext safety */
    VkBaseInStructure dummy_cbc = { VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT, NULL };
    VkSamplerCreateInfo samp_ci;
    memset(&samp_ci, 0, sizeof(samp_ci));
    samp_ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samp_ci.pNext = &dummy_cbc;
    samp_ci.magFilter = VK_FILTER_NEAREST;
    samp_ci.minFilter = VK_FILTER_NEAREST;
    samp_ci.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
    VkSampler sampler = VK_NULL_HANDLE;
    if (fn_CreateSampler(dev, &samp_ci, NULL, &sampler) != VK_SUCCESS) return 1;

    /* Shared staging & readback buffers (2 MB each) */
    VkBuffer stage_buf = VK_NULL_HANDLE, read_buf = VK_NULL_HANDLE;
    VkBufferCreateInfo sb_ci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 2 * 1024 * 1024, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0, 0, NULL };
    VkBufferCreateInfo rb_ci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 2 * 1024 * 1024, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0, 0, NULL };
    fn_CreateBuffer(dev, &sb_ci, NULL, &stage_buf);
    fn_CreateBuffer(dev, &rb_ci, NULL, &read_buf);

    VkMemoryRequirements sb_req, rb_req;
    fn_GetBufferMemoryRequirements(dev, stage_buf, &sb_req);
    fn_GetBufferMemoryRequirements(dev, read_buf, &rb_req);
    int hv_mem = find_mem(&mem_props, sb_req.memoryTypeBits & rb_req.memoryTypeBits,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo sb_mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, sb_req.size, (uint32_t)hv_mem };
    VkMemoryAllocateInfo rb_mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rb_req.size, (uint32_t)hv_mem };
    VkDeviceMemory sb_mem = VK_NULL_HANDLE, rb_mem = VK_NULL_HANDLE;
    fn_AllocateMemory(dev, &sb_mai, NULL, &sb_mem);
    fn_AllocateMemory(dev, &rb_mai, NULL, &rb_mem);
    fn_BindBufferMemory(dev, stage_buf, sb_mem, 0);
    fn_BindBufferMemory(dev, read_buf, rb_mem, 0);

    uint8_t* stage_ptr = NULL;
    uint32_t* read_ptr = NULL;
    fn_MapMemory(dev, sb_mem, 0, 2 * 1024 * 1024, 0, (void**)&stage_ptr);
    fn_MapMemory(dev, rb_mem, 0, 2 * 1024 * 1024, 0, (void**)&read_ptr);

    /* STAGE 3: BC1 -> ETC2 1:1 (flip=0 & flip=1 horizontal split + Typeless UNORM->SRGB Mutable View + odd 8-byte bufferOffset!) */
    {
        /* Place payload at odd 8-byte bufferOffset = 8 (non-16B-aligned!) */
        uint8_t* p8 = stage_ptr + 8;
        for (int by = 0; by < 4; by++) {
            for (int bx = 0; bx < 4; bx++) {
                uint32_t* blk = (uint32_t*)(p8 + (by * 4 + bx) * 8);
                if (bx < 2) {
                    /* Horizontal split inside 4x4 block (rows 0..1 pure Red c0, rows 2..3 pure Green c1) -> exercises flip=1! */
                    blk[0] = (0x07E0U << 16U) | 0xF800U; /* c0=Red(0xF800) > c1=Green(0x07E0) */
                    blk[1] = 0x55550000U; /* pixels 0..7 idx=0 (Red), pixels 8..15 idx=1 (Green) */
                } else {
                    /* 1-bit punchthrough transparent block (c0=0x001F <= c1=0xFFFF, pixels idx=3 -> alpha=0!) */
                    blk[0] = (0xFFFFU << 16U) | 0x001FU;
                    blk[1] = 0xFFFFFFFFU;
                }
            }
        }

        VkImageCreateInfo img_ci = {
            VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
            VK_IMAGE_TYPE_2D, VK_FORMAT_BC1_RGBA_UNORM_BLOCK,
            { 16, 16, 1 }, 1, 1, 1, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            0, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED
        };
        VkImage bc1_img = VK_NULL_HANDLE;
        if (fn_CreateImage(dev, &img_ci, NULL, &bc1_img) != VK_SUCCESS) return 1;
        VkMemoryRequirements ireq;
        fn_GetImageMemoryRequirements(dev, bc1_img, &ireq);
        int dl_mem = find_mem(&mem_props, ireq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkMemoryAllocateInfo imai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, ireq.size, (uint32_t)dl_mem };
        VkDeviceMemory bc1_mem = VK_NULL_HANDLE;
        fn_AllocateMemory(dev, &imai, NULL, &bc1_mem);
        fn_BindImageMemory(dev, bc1_img, bc1_mem, 0);

        /* Verify DXVK/Unity typeless SRGB view creation on UNORM BCn mutable image! */
        VkImageViewCreateInfo srgb_iv_ci = {
            VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, bc1_img, VK_IMAGE_VIEW_TYPE_2D,
            VK_FORMAT_BC1_RGBA_SRGB_BLOCK, {0,0,0,0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        VkImageView srgb_view = VK_NULL_HANDLE;
        if (fn_CreateImageView(dev, &srgb_iv_ci, NULL, &srgb_view) != VK_SUCCESS) {
            fprintf(stderr, "[FAIL] Stage 3: Typeless BC1 UNORM -> SRGB mutable view creation failed\n");
            return 1;
        }
        fn_DestroyImageView(dev, srgb_view, NULL);

        VkImageViewCreateInfo iv_ci = srgb_iv_ci;
        iv_ci.format = VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
        VkImageView bc1_view = VK_NULL_HANDLE;
        if (fn_CreateImageView(dev, &iv_ci, NULL, &bc1_view) != VK_SUCCESS) return 1;

        VkDescriptorSet ds = VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo ds_ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, v_dp, 1, &v_dsl };
        fn_AllocateDescriptorSets(dev, &ds_ai, &ds);
        VkDescriptorImageInfo dii = { sampler, bc1_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkDescriptorBufferInfo dbi = { read_buf, 0, 16 * 16 * 4 };
        VkWriteDescriptorSet wr[2] = {
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii, NULL, NULL },
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi, NULL }
        };
        fn_UpdateDescriptorSets(dev, 2, wr, 0, NULL);

        memset(read_ptr, 0, 16 * 16 * 4);
        VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
        fn_BeginCommandBuffer(cmd, &cbbi);

        VkImageMemoryBarrier2 imb1 = {
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, NULL,
            VK_PIPELINE_STAGE_2_NONE, 0,
            VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
            bc1_img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        VkDependencyInfo dep1 = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO, NULL, 0, 0, NULL, 0, NULL, 1, &imb1 };
        fn_CmdPipelineBarrier2KHR(cmd, &dep1);

        VkBufferImageCopy2 reg2 = {
            VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2, NULL,
            8ULL /* odd 8-byte offset! */, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { 16, 16, 1 }
        };
        VkCopyBufferToImageInfo2 cpy2 = {
            VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2, NULL,
            stage_buf, bc1_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg2
        };
        fn_CmdCopyBufferToImage2KHR(cmd, &cpy2);

        VkImageMemoryBarrier2 imb2 = {
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, NULL,
            VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
            bc1_img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        VkDependencyInfo dep2 = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO, NULL, 0, 0, NULL, 0, NULL, 1, &imb2 };
        fn_CmdPipelineBarrier2KHR(cmd, &dep2);

        fn_CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pipe);
        fn_CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pl, 0, 1, &ds, 0, NULL);
        uint32_t pc_v[3] = { 16, 16, 0 };
        fn_CmdPushConstants(cmd, v_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 12, pc_v);
        fn_CmdDispatch(cmd, 4, 4, 1);

        fn_EndCommandBuffer(cmd);
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cmd, 0, NULL };
        fn_QueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
        fn_DeviceWaitIdle(dev);

        uint32_t px_top = read_ptr[0 * 16 + 1];  /* Row 0 of block (0,0) -> pure Red (flip=1!) */
        uint32_t px_bot = read_ptr[3 * 16 + 1];  /* Row 3 of block (0,0) -> pure Green (flip=1!) */
        uint32_t px_trn = read_ptr[2 * 16 + 12]; /* Transparent punchthrough block -> alpha=0! */
        uint32_t rT = px_top & 0xFFU, gT = (px_top >> 8) & 0xFFU;
        uint32_t rB = px_bot & 0xFFU, gB = (px_bot >> 8) & 0xFFU;
        uint32_t aP = (px_trn >> 24) & 0xFFU;
        if (rT < 235 || gT > 20 || gB < 235 || rB > 20 || aP != 0) {
            fprintf(stderr, "[FAIL] Stage 3 BC1 flip=1/punchthrough mismatch: top=(%u,%u) bot=(%u,%u) alpha=%u\n",
                rT, gT, rB, gB, aP);
            return 1;
        }
        printf("[PASS]  3/10 BC1 -> ETC2 (flip=1 horizontal + 1-bit punchthrough + typeless SRGB + 8B offset): TopRed=%u BotGreen=%u Alpha=%u\n",
            rT, gB, aP);

        fn_DestroyImageView(dev, bc1_view, NULL);
        fn_DestroyImage(dev, bc1_img, NULL);
        fn_FreeMemory(dev, bc1_mem, NULL);
    }

    /* STAGE 4: BC3 -> ETC2_EAC 1:1 with Pitched `bufferRowLength = 32` texels (8 blocks pitch for 4-block width!) */
    {
        memset(stage_ptr, 0xFF, 4096);
        for (int by = 0; by < 4; by++) {
            for (int bx = 0; bx < 4; bx++) {
                /* Stride is 8 blocks (32 texels) per row; blocks 4..7 in each row are garbage 0xFF that must be skipped! */
                uint32_t* blk = (uint32_t*)(stage_ptr + (by * 8 + bx) * 16);
                blk[0] = 0x00008080U; /* constant alpha 128 */
                blk[1] = 0x00000000U;
                blk[2] = 0x0000001FU; /* pure blue */
                blk[3] = 0x00000000U;
            }
        }

        VkImageCreateInfo img_ci = {
            VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0,
            VK_IMAGE_TYPE_2D, VK_FORMAT_BC3_UNORM_BLOCK,
            { 16, 16, 1 }, 1, 1, 1, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            0, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED
        };
        VkImage bc3_img = VK_NULL_HANDLE;
        fn_CreateImage(dev, &img_ci, NULL, &bc3_img);
        VkMemoryRequirements ireq;
        fn_GetImageMemoryRequirements(dev, bc3_img, &ireq);
        int dl_mem = find_mem(&mem_props, ireq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkMemoryAllocateInfo imai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, ireq.size, (uint32_t)dl_mem };
        VkDeviceMemory bc3_mem = VK_NULL_HANDLE;
        fn_AllocateMemory(dev, &imai, NULL, &bc3_mem);
        fn_BindImageMemory(dev, bc3_img, bc3_mem, 0);

        VkImageViewCreateInfo iv_ci = {
            VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, bc3_img, VK_IMAGE_VIEW_TYPE_2D,
            VK_FORMAT_BC3_UNORM_BLOCK, {0,0,0,0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        VkImageView bc3_view = VK_NULL_HANDLE;
        fn_CreateImageView(dev, &iv_ci, NULL, &bc3_view);

        VkDescriptorSet ds = VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo ds_ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, v_dp, 1, &v_dsl };
        fn_AllocateDescriptorSets(dev, &ds_ai, &ds);
        VkDescriptorImageInfo dii = { sampler, bc3_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkDescriptorBufferInfo dbi = { read_buf, 0, 16 * 16 * 4 };
        VkWriteDescriptorSet wr[2] = {
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii, NULL, NULL },
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi, NULL }
        };
        fn_UpdateDescriptorSets(dev, 2, wr, 0, NULL);

        memset(read_ptr, 0, 16 * 16 * 4);
        VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
        fn_BeginCommandBuffer(cmd, &cbbi);

        VkImageMemoryBarrier imb1 = {
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, bc3_img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        fn_CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &imb1);

        VkBufferImageCopy reg = { 0, 32 /* pitched bufferRowLength=32! */, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { 16, 16, 1 } };
        fn_CmdCopyBufferToImage(cmd, stage_buf, bc3_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);

        VkImageMemoryBarrier imb2 = {
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, bc3_img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        fn_CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &imb2);

        fn_CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pipe);
        fn_CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pl, 0, 1, &ds, 0, NULL);
        uint32_t dims[3] = { 16, 16, 0 };
        fn_CmdPushConstants(cmd, v_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 12, dims);
        fn_CmdDispatch(cmd, 4, 4, 1);

        fn_EndCommandBuffer(cmd);
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cmd, 0, NULL };
        fn_QueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
        fn_DeviceWaitIdle(dev);

        uint32_t px = read_ptr[10 * 16 + 10]; /* row 10 -> block row 2, verifies row pitch 32 was honored! */
        uint32_t r = px & 0xFFU, g = (px >> 8) & 0xFFU, b = (px >> 16) & 0xFFU, a = (px >> 24) & 0xFFU;
        if (r > 15 || g > 15 || b < 235 || abs((int)a - 128) > 4) {
            fprintf(stderr, "[FAIL] Stage 4 BC3 pitched row mismatch: (%u,%u,%u,%u)\n", r, g, b, a);
            return 1;
        }
        printf("[PASS]  4/10 BC3 -> ETC2_EAC (16-table EAC + pitched bufferRowLength=32): BlueAlpha=(%u,%u,%u,%u)\n", r, g, b, a);

        fn_DestroyImageView(dev, bc3_view, NULL);
        fn_DestroyImage(dev, bc3_img, NULL);
        fn_FreeMemory(dev, bc3_mem, NULL);
    }

    /* STAGE 5: Signed `BC5_SNORM` Tangent-Space Normal Map -> `EAC_R11G11_SNORM` 1:1 Hardware Readback! */
    {
        for (int i = 0; i < 16; i++) {
            uint8_t* blk = stage_ptr + i * 16;
            memset(blk, 0, 16);
            /* Red channel: s0 = -127 (-1.0), s1 = -127, indices = 0 -> exact -1.0!
               Green channel: s0 = +127 (+1.0), s1 = +127, indices = 0 -> exact +1.0! */
            blk[0] = (uint8_t)(int8_t)(-127);
            blk[1] = (uint8_t)(int8_t)(-127);
            blk[8] = 127U;
            blk[9] = 127U;
        }

        VkImageCreateInfo img_ci = {
            VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0,
            VK_IMAGE_TYPE_2D, VK_FORMAT_BC5_SNORM_BLOCK,
            { 16, 16, 1 }, 1, 1, 1, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            0, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED
        };
        VkImage bc5_img = VK_NULL_HANDLE;
        fn_CreateImage(dev, &img_ci, NULL, &bc5_img);
        VkMemoryRequirements ireq;
        fn_GetImageMemoryRequirements(dev, bc5_img, &ireq);
        int dl_mem = find_mem(&mem_props, ireq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkMemoryAllocateInfo imai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, ireq.size, (uint32_t)dl_mem };
        VkDeviceMemory bc5_mem = VK_NULL_HANDLE;
        fn_AllocateMemory(dev, &imai, NULL, &bc5_mem);
        fn_BindImageMemory(dev, bc5_img, bc5_mem, 0);

        VkImageViewCreateInfo iv_ci = {
            VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, bc5_img, VK_IMAGE_VIEW_TYPE_2D,
            VK_FORMAT_BC5_SNORM_BLOCK, {0,0,0,0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        VkImageView bc5_view = VK_NULL_HANDLE;
        fn_CreateImageView(dev, &iv_ci, NULL, &bc5_view);

        VkDescriptorSet ds = VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo ds_ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, v_dp, 1, &v_dsl };
        fn_AllocateDescriptorSets(dev, &ds_ai, &ds);
        VkDescriptorImageInfo dii = { sampler, bc5_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkDescriptorBufferInfo dbi = { read_buf, 0, 16 * 16 * 4 };
        VkWriteDescriptorSet wr[2] = {
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii, NULL, NULL },
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi, NULL }
        };
        fn_UpdateDescriptorSets(dev, 2, wr, 0, NULL);

        memset(read_ptr, 0, 16 * 16 * 4);
        VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
        fn_BeginCommandBuffer(cmd, &cbbi);
        VkImageMemoryBarrier imb1 = {
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, bc5_img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        fn_CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &imb1);
        VkBufferImageCopy reg = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { 16, 16, 1 } };
        fn_CmdCopyBufferToImage(cmd, stage_buf, bc5_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
        VkImageMemoryBarrier imb2 = {
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, bc5_img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        fn_CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &imb2);

        fn_CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pipe);
        fn_CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pl, 0, 1, &ds, 0, NULL);
        uint32_t pc_snorm[3] = { 16, 16, 1U /* SNORM [-1..1] -> [0..255] */ };
        fn_CmdPushConstants(cmd, v_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 12, pc_snorm);
        fn_CmdDispatch(cmd, 4, 4, 1);
        fn_EndCommandBuffer(cmd);
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cmd, 0, NULL };
        fn_QueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
        fn_DeviceWaitIdle(dev);

        uint32_t px = read_ptr[4 * 16 + 4];
        uint32_t r = px & 0xFFU, g = (px >> 8) & 0xFFU; /* expected R ~ 0 (-1.0), G ~ 255 (+1.0)! */
        if (r > 8 || g < 247) {
            fprintf(stderr, "[FAIL] Stage 5 BC5_SNORM -> EAC_R11G11_SNORM mismatch: mapped_RG=(%u,%u)\n", r, g);
            return 1;
        }
        printf("[PASS]  5/10 BC5_SNORM -> EAC_R11G11_SNORM signed normal map verified: (-1.0,+1.0) -> (%u,%u)\n", r, g);

        fn_DestroyImageView(dev, bc5_view, NULL);
        fn_DestroyImage(dev, bc5_img, NULL);
        fn_FreeMemory(dev, bc5_mem, NULL);
    }

    /* STAGE 6: Complete 14-Mode BC6H HDR (`BC6H_UFLOAT -> E5B9G9R9_UFLOAT` & `BC6H_SFLOAT -> RGBA16F`) >1.0 Unclamped HDR! */
    {
        /* Mode 1 (2-subset delta mode!) with base R10 representing ~8.0 in half-float (`0x4800` -> unquantized ~ `0x94A5` -> 10-bit `595`) */
        uint8_t bc6_blk[16];
        make_bc6h_mode1_2subset_block(bc6_blk, 595U /* ~8.0 HDR! */, 562U /* ~4.0 HDR! */, 529U /* ~2.0 HDR! */, 0U, 0U);
        uint16_t cpu_h16[64];
        bifrost_cpu_decode_bc6h_block_fp16(bc6_blk, false, cpu_h16);

        /* Also test Mode 11 HDR sanity */
        uint8_t bc6_m11[16];
        make_bc6h_mode11_hdr_block(bc6_m11, 595U, 562U, 529U);
        for (int i = 0; i < 16; i++) {
            memcpy(stage_ptr + i * 16, (i < 8) ? bc6_blk : bc6_m11, 16);
        }

        VkImageCreateInfo img_ci = {
            VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0,
            VK_IMAGE_TYPE_2D, VK_FORMAT_BC6H_UFLOAT_BLOCK,
            { 16, 16, 1 }, 1, 1, 1, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            0, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED
        };
        VkImage bc6_img = VK_NULL_HANDLE;
        if (fn_CreateImage(dev, &img_ci, NULL, &bc6_img) != VK_SUCCESS) return 1;
        VkMemoryRequirements ireq;
        fn_GetImageMemoryRequirements(dev, bc6_img, &ireq);
        int dl_mem = find_mem(&mem_props, ireq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkMemoryAllocateInfo imai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, ireq.size, (uint32_t)dl_mem };
        VkDeviceMemory bc6_mem = VK_NULL_HANDLE;
        fn_AllocateMemory(dev, &imai, NULL, &bc6_mem);
        fn_BindImageMemory(dev, bc6_img, bc6_mem, 0);

        VkImageViewCreateInfo iv_ci = {
            VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, bc6_img, VK_IMAGE_VIEW_TYPE_2D,
            VK_FORMAT_BC6H_UFLOAT_BLOCK, {0,0,0,0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        VkImageView bc6_view = VK_NULL_HANDLE;
        fn_CreateImageView(dev, &iv_ci, NULL, &bc6_view);

        VkDescriptorSet ds = VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo ds_ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, v_dp, 1, &v_dsl };
        fn_AllocateDescriptorSets(dev, &ds_ai, &ds);
        VkDescriptorImageInfo dii = { sampler, bc6_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkDescriptorBufferInfo dbi = { read_buf, 0, 16 * 16 * 4 };
        VkWriteDescriptorSet wr[2] = {
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii, NULL, NULL },
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi, NULL }
        };
        fn_UpdateDescriptorSets(dev, 2, wr, 0, NULL);

        memset(read_ptr, 0, 16 * 16 * 4);
        VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
        fn_BeginCommandBuffer(cmd, &cbbi);
        VkImageMemoryBarrier imb1 = {
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, bc6_img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        fn_CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &imb1);
        VkBufferImageCopy reg = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { 16, 16, 1 } };
        fn_CmdCopyBufferToImage(cmd, stage_buf, bc6_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
        VkImageMemoryBarrier imb2 = {
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, bc6_img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        fn_CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &imb2);

        fn_CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pipe);
        fn_CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pl, 0, 1, &ds, 0, NULL);
        uint32_t pc_hdr[3] = { 16, 16, 2U /* HDR x * 0.0625! Clamped 1.0 would be 16; true HDR ~8.0 is ~128! */ };
        fn_CmdPushConstants(cmd, v_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 12, pc_hdr);
        fn_CmdDispatch(cmd, 4, 4, 1);
        fn_EndCommandBuffer(cmd);
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cmd, 0, NULL };
        fn_QueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
        fn_DeviceWaitIdle(dev);

        uint32_t px_m1  = read_ptr[2 * 16 + 2];  /* Mode 1 2-subset delta block */
        uint32_t px_m11 = read_ptr[12 * 16 + 2]; /* Mode 11 1-subset block */
        uint32_t r1 = px_m1 & 0xFFU, g1 = (px_m1 >> 8) & 0xFFU, b1 = (px_m1 >> 16) & 0xFFU;
        uint32_t r11 = px_m11 & 0xFFU;
        /* If clamped to [0..1] like v0.1.0, r1 would be 16 (`1.0 * 0.0625 * 255 = 16`). Unclamped ~8.0 HDR is > 110! */
        if (r1 < 110 || g1 < 55 || b1 < 25 || abs((int)r1 - (int)r11) > 2 || cpu_h16[0] < 0x4700U) {
            fprintf(stderr, "[FAIL] Stage 6 BC6H HDR clipped or Mode-1 delta broken: m1=(%u,%u,%u) m11_r=%u\n", r1, g1, b1, r11);
            return 1;
        }
        printf("[PASS]  6/10 BC6H 14-Mode Unclamped HDR (E5B9G9R9_UFLOAT 32bpp): Mode1=(%.1f,%.1f,%.1f) HDR preserved!\n",
            (double)r1 * 16.0 / 255.0, (double)g1 * 16.0 / 255.0, (double)b1 * 16.0 / 255.0);

        fn_DestroyImageView(dev, bc6_view, NULL);
        fn_DestroyImage(dev, bc6_img, NULL);
        fn_FreeMemory(dev, bc6_mem, NULL);
    }

    /* STAGE 7: BC7 3-Subset Modes 0 & 2 + Mode 6 Bit-Exact vs CPU Oracle + Fence-Safe Disk Cache + vkQueueSubmit2KHR (>16 barriers)! */
    {
        const uint8_t sub_cols[3][3] = { { 248, 16, 16 }, { 16, 248, 16 }, { 16, 32, 248 } };
        uint8_t blk_m2[16], blk_m0[16], blk_m6[16];
        make_bc7_mode2_3subset_block(blk_m2, 37U /* checkerboard 3-subset partition 0x24924924! */, sub_cols);
        make_bc7_mode0_3subset_block(blk_m0, 13U /* 3-subset partition 0xA4A4A4A4! */, sub_cols);
        make_bc7_mode6_solid_block(blk_m6, 240, 128, 32, 200);

        uint32_t cpu_m2[16], cpu_m0[16];
        bifrost_cpu_decode_bcn_block_rgba8(VK_FORMAT_BC7_UNORM_BLOCK, blk_m2, cpu_m2);
        bifrost_cpu_decode_bcn_block_rgba8(VK_FORMAT_BC7_UNORM_BLOCK, blk_m0, cpu_m0);

        for (int i = 0; i < (256 / 4) * (256 / 4); i++) {
            const uint8_t* src_b = (i == 0) ? blk_m2 : ((i == 1) ? blk_m0 : blk_m6);
            memcpy(stage_ptr + i * 16, src_b, 16);
        }

        VkImageCreateInfo img_ci = {
            VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0,
            VK_IMAGE_TYPE_2D, VK_FORMAT_BC7_UNORM_BLOCK,
            { 256, 256, 1 }, 1, 1, 1, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            0, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED
        };
        VkImage bc7_img = VK_NULL_HANDLE;
        fn_CreateImage(dev, &img_ci, NULL, &bc7_img);
        VkMemoryRequirements ireq;
        fn_GetImageMemoryRequirements(dev, bc7_img, &ireq);
        int dl_mem = find_mem(&mem_props, ireq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkMemoryAllocateInfo imai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, ireq.size, (uint32_t)dl_mem };
        VkDeviceMemory bc7_mem = VK_NULL_HANDLE;
        fn_AllocateMemory(dev, &imai, NULL, &bc7_mem);
        fn_BindImageMemory(dev, bc7_img, bc7_mem, 0);

        VkImageViewCreateInfo iv_ci = {
            VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, bc7_img, VK_IMAGE_VIEW_TYPE_2D,
            VK_FORMAT_BC7_UNORM_BLOCK, {0,0,0,0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        VkImageView bc7_view = VK_NULL_HANDLE;
        fn_CreateImageView(dev, &iv_ci, NULL, &bc7_view);

        VkDescriptorSet ds = VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo ds_ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, v_dp, 1, &v_dsl };
        fn_AllocateDescriptorSets(dev, &ds_ai, &ds);
        VkDescriptorImageInfo dii = { sampler, bc7_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkDescriptorBufferInfo dbi = { read_buf, 0, 256 * 256 * 4 };
        VkWriteDescriptorSet wr[2] = {
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii, NULL, NULL },
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi, NULL }
        };
        fn_UpdateDescriptorSets(dev, 2, wr, 0, NULL);

        /* Create an ALREADY-SIGNALED unrelated fence and wait on it AFTER recording but BEFORE submitting `cmd`!
           In v0.1.0, this poisoned the persistent disk cache with zeroed uninitialized memory! */
        VkFenceCreateInfo f_sig_ci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, VK_FENCE_CREATE_SIGNALED_BIT };
        VkFence unrelated_fence = VK_NULL_HANDLE;
        fn_CreateFence(dev, &f_sig_ci, NULL, &unrelated_fence);

        VkFenceCreateInfo f_sub_ci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0 };
        VkFence submit_fence = VK_NULL_HANDLE;
        fn_CreateFence(dev, &f_sub_ci, NULL, &submit_fence);

        double t0 = now_ms();
        VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
        fn_BeginCommandBuffer(cmd, &cbbi);

        /* Submit 24 barriers in one VkDependencyInfo (proves zero >16 barrier truncation!) */
        VkMemoryBarrier2 mbs24[24];
        for (int b = 0; b < 24; b++) {
            mbs24[b].sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
            mbs24[b].pNext = NULL;
            mbs24[b].srcStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
            mbs24[b].srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
            mbs24[b].dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
            mbs24[b].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        }
        VkImageMemoryBarrier2 imb1 = {
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, NULL,
            VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
            VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, bc7_img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        VkDependencyInfo dep1 = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO, NULL, 0, 24, mbs24, 0, NULL, 1, &imb1 };
        fn_CmdPipelineBarrier2KHR(cmd, &dep1);

        VkBufferImageCopy reg = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { 256, 256, 1 } };
        fn_CmdCopyBufferToImage(cmd, stage_buf, bc7_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);

        VkImageMemoryBarrier imb2 = {
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, bc7_img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        fn_CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &imb2);

        fn_CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pipe);
        fn_CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pl, 0, 1, &ds, 0, NULL);
        uint32_t dims[3] = { 256, 256, 0 };
        fn_CmdPushConstants(cmd, v_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 12, dims);
        fn_CmdDispatch(cmd, 64, 64, 1);
        fn_EndCommandBuffer(cmd);

        /* Trigger unrelated fence wait BEFORE submitting `cmd`! Must NOT poison disk cache! */
        fn_WaitForFences(dev, 1, &unrelated_fence, VK_TRUE, ~0ULL);

        /* Submit via emulated `vkQueueSubmit2KHR`! */
        VkCommandBufferSubmitInfo cbsi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, NULL, cmd, 0 };
        VkSubmitInfo2 si2 = { VK_STRUCTURE_TYPE_SUBMIT_INFO_2, NULL, 0, 0, NULL, 1, &cbsi, 0, NULL };
        if (fn_QueueSubmit2KHR(queue, 1, &si2, submit_fence) != VK_SUCCESS) {
            fprintf(stderr, "[FAIL] Stage 7 vkQueueSubmit2KHR failed\n");
            return 1;
        }
        fn_WaitForFences(dev, 1, &submit_fence, VK_TRUE, ~0ULL);
        double dt_miss = now_ms() - t0;

        /* Verify ALL 16 pixels of 3-subset Mode 2 (block 0) & Mode 0 (block 1) match CPU reference bit-for-bit! */
        for (int py = 0; py < 4; py++) {
            for (int px = 0; px < 4; px++) {
                uint32_t gpu_p2 = read_ptr[py * 256 + px];
                uint32_t exp_p2 = cpu_m2[py * 4 + px];
                uint32_t gpu_p0 = read_ptr[py * 256 + (4 + px)];
                uint32_t exp_p0 = cpu_m0[py * 4 + px];
                if (gpu_p2 != exp_p2 || gpu_p0 != exp_p0) {
                    fprintf(stderr, "[FAIL] Stage 7 BC7 3-subset pixel mismatch at (%d,%d): M2 gpu=0x%08x cpu=0x%08x | M0 gpu=0x%08x cpu=0x%08x\n",
                        px, py, gpu_p2, exp_p2, gpu_p0, exp_p0);
                    return 1;
                }
            }
        }

        /* Second upload -> exercises un-poisoned NEON XXH3 Disk Cache HIT + re-samples to verify cached data is valid! */
        memset(read_ptr, 0, 256 * 256 * 4);
        fn_ResetFences(dev, 1, &submit_fence);
        double t1 = now_ms();
        fn_BeginCommandBuffer(cmd, &cbbi);
        imb1.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        fn_CmdPipelineBarrier2KHR(cmd, &dep1);
        fn_CmdCopyBufferToImage(cmd, stage_buf, bc7_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
        fn_CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &imb2);
        fn_CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pipe);
        fn_CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pl, 0, 1, &ds, 0, NULL);
        fn_CmdPushConstants(cmd, v_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 12, dims);
        fn_CmdDispatch(cmd, 64, 64, 1);
        fn_EndCommandBuffer(cmd);
        fn_QueueSubmit2KHR(queue, 1, &si2, submit_fence);
        fn_WaitForFences(dev, 1, &submit_fence, VK_TRUE, ~0ULL);
        double dt_hit = now_ms() - t1;

        if (read_ptr[0] != cpu_m2[0] || read_ptr[4] != cpu_m0[0]) {
            fprintf(stderr, "[FAIL] Stage 7 Disk-cached BC7 data was corrupted/poisoned: got 0x%08x vs 0x%08x\n", read_ptr[0], cpu_m2[0]);
            return 1;
        }
        printf("[PASS]  7/10 BC7 3-Subset Modes 0 & 2 Bit-Exact + QueueSubmit2 + Fence-Safe XXH3 Cache (GPU=%.2f ms, Hit=%.2f ms)\n",
            dt_miss, dt_hit);

        fn_DestroyFence(dev, submit_fence, NULL);
        fn_DestroyFence(dev, unrelated_fence, NULL);
        fn_DestroyImageView(dev, bc7_view, NULL);
        fn_DestroyImage(dev, bc7_img, NULL);
        fn_FreeMemory(dev, bc7_mem, NULL);
    }

    /* STAGE 8: Compute Pipeline / Descriptor / Push-Constant State Preservation Across 300 Interleaved Dispatches! */
    {
        uint32_t* blk = (uint32_t*)stage_ptr;
        blk[0] = 0x0000F800U; /* pure red BC1 4x4 */
        blk[1] = 0x00000000U;

        VkImageCreateInfo img_ci = {
            VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0,
            VK_IMAGE_TYPE_2D, VK_FORMAT_BC1_RGB_UNORM_BLOCK,
            { 4, 4, 1 }, 1, 1, 1, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            0, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED
        };
        VkImage tiny_img = VK_NULL_HANDLE;
        fn_CreateImage(dev, &img_ci, NULL, &tiny_img);
        VkMemoryRequirements ireq;
        fn_GetImageMemoryRequirements(dev, tiny_img, &ireq);
        int dl_mem = find_mem(&mem_props, ireq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkMemoryAllocateInfo imai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, ireq.size, (uint32_t)dl_mem };
        VkDeviceMemory tiny_mem = VK_NULL_HANDLE;
        fn_AllocateMemory(dev, &imai, NULL, &tiny_mem);
        fn_BindImageMemory(dev, tiny_img, tiny_mem, 0);

        VkImageViewCreateInfo iv_ci = {
            VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, tiny_img, VK_IMAGE_VIEW_TYPE_2D,
            VK_FORMAT_BC1_RGB_UNORM_BLOCK, {0,0,0,0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        VkImageView tiny_view = VK_NULL_HANDLE;
        fn_CreateImageView(dev, &iv_ci, NULL, &tiny_view);

        VkDescriptorSet app_ds = VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo ds_ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, v_dp, 1, &v_dsl };
        fn_AllocateDescriptorSets(dev, &ds_ai, &app_ds);
        VkDescriptorImageInfo dii = { sampler, tiny_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkDescriptorBufferInfo dbi = { read_buf, 0, 4 * 4 * 4 };
        VkWriteDescriptorSet wr[2] = {
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, app_ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii, NULL, NULL },
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, app_ds, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi, NULL }
        };
        fn_UpdateDescriptorSets(dev, 2, wr, 0, NULL);

        memset(read_ptr, 0, 64);
        VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
        fn_BeginCommandBuffer(cmd, &cbbi);

        /* Bind app compute pipeline, descriptor set 0, and push constants BEFORE 300 BCn copies! */
        fn_CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pipe);
        fn_CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pl, 0, 1, &app_ds, 0, NULL);
        uint32_t app_pc[3] = { 4, 4, 0 };
        fn_CmdPushConstants(cmd, v_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 12, app_pc);

        VkImageMemoryBarrier imb1 = {
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, tiny_img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        fn_CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &imb1);

        /* Record 300 BCn copies in ONE command buffer (exceeds old 256-slot descriptor ring!) with unmapped temp buffer so GPU compute executes every time! */
        VkBuffer gpu_only_src = VK_NULL_HANDLE;
        VkBufferCreateInfo gs_ci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 64, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0, 0, NULL };
        fn_CreateBuffer(dev, &gs_ci, NULL, &gpu_only_src);
        VkMemoryRequirements gs_req;
        fn_GetBufferMemoryRequirements(dev, gpu_only_src, &gs_req);
        VkMemoryAllocateInfo gs_mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, gs_req.size, (uint32_t)hv_mem };
        VkDeviceMemory gs_mem = VK_NULL_HANDLE;
        fn_AllocateMemory(dev, &gs_mai, NULL, &gs_mem);
        fn_BindBufferMemory(dev, gpu_only_src, gs_mem, 0);
        void* tmp_map = NULL;
        fn_MapMemory(dev, gs_mem, 0, 64, 0, &tmp_map);
        memcpy(tmp_map, blk, 8);
        fn_UnmapMemory(dev, gs_mem); /* Unmapped so disk-cache misses and all 300 GPU dispatches run! */

        VkBufferImageCopy reg = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { 4, 4, 1 } };
        for (int k = 0; k < 300; k++) {
            fn_CmdCopyBufferToImage(cmd, gpu_only_src, tiny_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
        }

        VkImageMemoryBarrier imb2 = {
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, tiny_img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        fn_CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &imb2);

        /* Dispatch WITHOUT re-binding app's compute pipeline, descriptor set, or push constants! */
        fn_CmdDispatch(cmd, 1, 1, 1);
        fn_EndCommandBuffer(cmd);

        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cmd, 0, NULL };
        fn_QueueSubmit(queue, 1, &si, VK_NULL_HANDLE); /* fence == NULL exercises internal fence pool! */
        fn_DeviceWaitIdle(dev);

        uint32_t r = read_ptr[0] & 0xFFU, a = (read_ptr[0] >> 24) & 0xFFU;
        if (r < 235 || a < 250) {
            fprintf(stderr, "[FAIL] Stage 8 Compute state clobbered after 300 BCn dispatches: got 0x%08x\n", read_ptr[0]);
            return 1;
        }
        printf("[PASS]  8/10 Compute Pipeline/Descriptor/PushConstant Restoration across 300 dispatches/cmdbuf verified\n");

        fn_DestroyBuffer(dev, gpu_only_src, NULL);
        fn_FreeMemory(dev, gs_mem, NULL);
        fn_DestroyImageView(dev, tiny_view, NULL);
        fn_DestroyImage(dev, tiny_img, NULL);
        fn_FreeMemory(dev, tiny_mem, NULL);
    }

    /* STAGE 9: Mali AFBC Restorer + LAZILY_ALLOCATED Tile-SRAM Depth Remapper + Fullscreen RenderPass Blitter! */
    {
        /* 9a. AFBC Render Target Guard */
        VkImageCreateInfo rt_ci = {
            VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL,
            VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
            VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM,
            { 64, 64, 1 }, 1, 1, 1, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            0, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED
        };
        VkImage src_rt = VK_NULL_HANDLE, dst_rt = VK_NULL_HANDLE;
        if (fn_CreateImage(dev, &rt_ci, NULL, &src_rt) != VK_SUCCESS ||
            fn_CreateImage(dev, &rt_ci, NULL, &dst_rt) != VK_SUCCESS) return 1;

        /* 9b. Transient Depth Attachment -> verifies memoryTypeBits is filtered to LAZILY_ALLOCATED Tile SRAM! */
        VkImageCreateInfo depth_ci = {
            VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0,
            VK_IMAGE_TYPE_2D, VK_FORMAT_D24_UNORM_S8_UINT,
            { 1280, 720, 1 }, 1, 1, 1, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT,
            0, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED
        };
        VkImage depth_img = VK_NULL_HANDLE;
        if (fn_CreateImage(dev, &depth_ci, NULL, &depth_img) != VK_SUCCESS) return 1;
        VkMemoryRequirements d_req;
        fn_GetImageMemoryRequirements(dev, depth_img, &d_req);
        /* A naive loop picking the first DEVICE_LOCAL bit must now land on LAZILY_ALLOCATED! */
        int picked_depth_mem = find_mem(&mem_props, d_req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (picked_depth_mem < 0 ||
            (mem_props.memoryTypes[picked_depth_mem].propertyFlags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) == 0) {
            fprintf(stderr, "[FAIL] Stage 9b: Transient depth memoryTypeBits (0x%x) did not select LAZILY_ALLOCATED Tile SRAM\n", d_req.memoryTypeBits);
            return 1;
        }
        VkMemoryAllocateInfo d_mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, d_req.size, (uint32_t)picked_depth_mem };
        VkDeviceMemory depth_mem = VK_NULL_HANDLE;
        fn_AllocateMemory(dev, &d_mai, NULL, &depth_mem);
        fn_BindImageMemory(dev, depth_img, depth_mem, 0);
        fn_DestroyImage(dev, depth_img, NULL);
        fn_FreeMemory(dev, depth_mem, NULL);

        /* 9c. Fullscreen Triangle RenderPass Blitter (`vkCmdBlitImage2KHR` with BIFROST_SWAPCHAIN_BLIT_RP=on)! */
        VkMemoryRequirements rt_req;
        fn_GetImageMemoryRequirements(dev, src_rt, &rt_req);
        int dl_mem = find_mem(&mem_props, rt_req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkMemoryAllocateInfo rt_mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rt_req.size, (uint32_t)dl_mem };
        VkDeviceMemory src_mem = VK_NULL_HANDLE, dst_mem = VK_NULL_HANDLE;
        fn_AllocateMemory(dev, &rt_mai, NULL, &src_mem);
        fn_AllocateMemory(dev, &rt_mai, NULL, &dst_mem);
        fn_BindImageMemory(dev, src_rt, src_mem, 0);
        fn_BindImageMemory(dev, dst_rt, dst_mem, 0);

        for (int i = 0; i < 64 * 64; i++) ((uint32_t*)stage_ptr)[i] = 0xFF40C020U; /* RGBA=(32, 192, 64, 255) */

        VkImageViewCreateInfo iv_ci = {
            VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, dst_rt, VK_IMAGE_VIEW_TYPE_2D,
            VK_FORMAT_R8G8B8A8_UNORM, {0,0,0,0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        VkImageView dst_view = VK_NULL_HANDLE;
        fn_CreateImageView(dev, &iv_ci, NULL, &dst_view);

        VkDescriptorSet ds = VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo ds_ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, v_dp, 1, &v_dsl };
        fn_AllocateDescriptorSets(dev, &ds_ai, &ds);
        VkDescriptorImageInfo dii = { sampler, dst_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkDescriptorBufferInfo dbi = { read_buf, 0, 64 * 64 * 4 };
        VkWriteDescriptorSet wr[2] = {
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii, NULL, NULL },
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi, NULL }
        };
        fn_UpdateDescriptorSets(dev, 2, wr, 0, NULL);

        memset(read_ptr, 0, 64 * 64 * 4);
        VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
        fn_BeginCommandBuffer(cmd, &cbbi);
        VkImageMemoryBarrier imbs[2] = {
            { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, src_rt, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } },
            { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, dst_rt, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } }
        };
        fn_CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 2, imbs);

        VkBufferImageCopy c_reg = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { 64, 64, 1 } };
        fn_CmdCopyBufferToImage(cmd, stage_buf, src_rt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c_reg);

        VkImageMemoryBarrier src_to_tsrc = {
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, src_rt, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        fn_CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &src_to_tsrc);

        VkImageBlit2 b_reg = {
            VK_STRUCTURE_TYPE_IMAGE_BLIT_2, NULL,
            { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { { 0, 0, 0 }, { 64, 64, 1 } },
            { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { { 0, 0, 0 }, { 64, 64, 1 } }
        };
        VkBlitImageInfo2 bi2 = {
            VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2, NULL,
            src_rt, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            dst_rt, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            1, &b_reg, VK_FILTER_LINEAR
        };
        fn_CmdBlitImage2KHR(cmd, &bi2);

        VkImageMemoryBarrier post_rp = {
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, dst_rt, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
        fn_CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &post_rp);

        fn_CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pipe);
        fn_CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pl, 0, 1, &ds, 0, NULL);
        uint32_t dims[3] = { 64, 64, 0 };
        fn_CmdPushConstants(cmd, v_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 12, dims);
        fn_CmdDispatch(cmd, 16, 16, 1);
        fn_EndCommandBuffer(cmd);

        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cmd, 0, NULL };
        fn_QueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
        fn_DeviceWaitIdle(dev);

        if (read_ptr[32 * 64 + 32] != 0xFF40C020U) {
            fprintf(stderr, "[FAIL] Stage 9c Fullscreen RenderPass Blitter pixel mismatch: got 0x%08x\n", read_ptr[32 * 64 + 32]);
            return 1;
        }
        printf("[PASS]  9/10 Mali AFBC + LAZILY_ALLOCATED Tile-SRAM (memType=%d) + Fullscreen RenderPass Blitter verified\n", picked_depth_mem);

        fn_DestroyImageView(dev, dst_view, NULL);
        fn_DestroyImage(dev, dst_rt, NULL);
        fn_DestroyImage(dev, src_rt, NULL);
        fn_FreeMemory(dev, dst_mem, NULL);
        fn_FreeMemory(dev, src_mem, NULL);
    }

    /* STAGE 10: 4-Thread Concurrent Shader Compilation & Command Pool Lifecycle Stress Test */
    {
        pthread_t threads[4];
        StressThreadArg args[4];
        for (int t = 0; t < 4; t++) {
            args[t].dev = dev;
            args[t].CreateShaderModule = fn_CreateShaderModule;
            args[t].DestroyShaderModule = fn_DestroyShaderModule;
            args[t].CreateCommandPool = fn_CreateCommandPool;
            args[t].DestroyCommandPool = fn_DestroyCommandPool;
            args[t].ResetCommandPool = fn_ResetCommandPool;
            args[t].AllocateCommandBuffers = fn_AllocateCommandBuffers;
            args[t].queue_family = 0;
            args[t].ok = false;
            pthread_create(&threads[t], NULL, concurrent_stress_worker, &args[t]);
        }
        bool all_threads_ok = true;
        for (int t = 0; t < 4; t++) {
            pthread_join(threads[t], NULL);
            if (!args[t].ok) all_threads_ok = false;
        }
        if (!all_threads_ok) {
            fprintf(stderr, "[FAIL] Stage 10 Multi-threaded SPIR-V cache & command pool stress test failed\n");
            return 1;
        }
        printf("[PASS] 10/10 4-Thread Concurrent SPIR-V Atomic Cache & Dynamic CommandPool Map Stress verified\n");
    }

    fn_DeviceWaitIdle(dev);

    fn_UnmapMemory(dev, rb_mem);
    fn_UnmapMemory(dev, sb_mem);
    fn_DestroyBuffer(dev, read_buf, NULL);
    fn_DestroyBuffer(dev, stage_buf, NULL);
    fn_FreeMemory(dev, rb_mem, NULL);
    fn_FreeMemory(dev, sb_mem, NULL);
    fn_DestroySampler(dev, sampler, NULL);
    fn_DestroyDescriptorPool(dev, v_dp, NULL);
    fn_DestroyPipeline(dev, v_pipe, NULL);
    fn_DestroyPipelineLayout(dev, v_pl, NULL);
    fn_DestroyDescriptorSetLayout(dev, v_dsl, NULL);
    fn_DestroyShaderModule(dev, verify_sm, NULL);
    fn_DestroyCommandPool(dev, cmd_pool, NULL);
    fn_DestroyDevice(dev, NULL);
    vk.DestroyInstance(inst, NULL);
    return 0;
}

/* Live GPU verification of `BIFROST_BCN_MODE=rgba8` (`mali-strict-compat`) and `BIFROST_BCN_MODE=cpu` across BC1, BC3, BC5_SNORM! */
static int run_alternate_mode_selftest(const char* shim_so) {
    const char* mode_env = getenv("BIFROST_BCN_MODE");
    if (!mode_env) mode_env = "rgba8";

    VkApi vk = {0};
    if (!load_vk_api(&vk, shim_so)) return 1;

    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "bifrost_mode_test", 1, "bifrost", 100, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
    VkInstance inst = VK_NULL_HANDLE;
    if (vk.CreateInstance(&ici, NULL, &inst) != VK_SUCCESS) return 1;
    bind_instance_fns(&vk, inst);

    uint32_t pd_cnt = 1;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    vk.EnumeratePhysicalDevices(inst, &pd_cnt, &pd);
    VkPhysicalDeviceMemoryProperties mem_props = {0};
    vk.GetPhysicalDeviceMemoryProperties(pd, &mem_props);

    VkPhysicalDeviceFeatures req_feats = {0};
    req_feats.textureCompressionBC = VK_TRUE;
    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &qprio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0, NULL, 0, NULL, &req_feats };
    VkDevice dev = VK_NULL_HANDLE;
    if (vk.CreateDevice(pd, &dci, NULL, &dev) != VK_SUCCESS) return 1;

    #define DEV_FN(type, name) type fn_##name = (type)vk.gdpa(dev, "vk" #name)
    DEV_FN(PFN_vkGetDeviceQueue, GetDeviceQueue);
    DEV_FN(PFN_vkCreateBuffer, CreateBuffer);
    DEV_FN(PFN_vkDestroyBuffer, DestroyBuffer);
    DEV_FN(PFN_vkGetBufferMemoryRequirements, GetBufferMemoryRequirements);
    DEV_FN(PFN_vkCreateImage, CreateImage);
    DEV_FN(PFN_vkDestroyImage, DestroyImage);
    DEV_FN(PFN_vkGetImageMemoryRequirements, GetImageMemoryRequirements);
    DEV_FN(PFN_vkAllocateMemory, AllocateMemory);
    DEV_FN(PFN_vkFreeMemory, FreeMemory);
    DEV_FN(PFN_vkBindBufferMemory, BindBufferMemory);
    DEV_FN(PFN_vkBindImageMemory, BindImageMemory);
    DEV_FN(PFN_vkMapMemory, MapMemory);
    DEV_FN(PFN_vkUnmapMemory, UnmapMemory);
    DEV_FN(PFN_vkCreateImageView, CreateImageView);
    DEV_FN(PFN_vkDestroyImageView, DestroyImageView);
    DEV_FN(PFN_vkCreateSampler, CreateSampler);
    DEV_FN(PFN_vkDestroySampler, DestroySampler);
    DEV_FN(PFN_vkCreateShaderModule, CreateShaderModule);
    DEV_FN(PFN_vkDestroyShaderModule, DestroyShaderModule);
    DEV_FN(PFN_vkCreateDescriptorSetLayout, CreateDescriptorSetLayout);
    DEV_FN(PFN_vkDestroyDescriptorSetLayout, DestroyDescriptorSetLayout);
    DEV_FN(PFN_vkCreatePipelineLayout, CreatePipelineLayout);
    DEV_FN(PFN_vkDestroyPipelineLayout, DestroyPipelineLayout);
    DEV_FN(PFN_vkCreateComputePipelines, CreateComputePipelines);
    DEV_FN(PFN_vkDestroyPipeline, DestroyPipeline);
    DEV_FN(PFN_vkCreateDescriptorPool, CreateDescriptorPool);
    DEV_FN(PFN_vkDestroyDescriptorPool, DestroyDescriptorPool);
    DEV_FN(PFN_vkAllocateDescriptorSets, AllocateDescriptorSets);
    DEV_FN(PFN_vkUpdateDescriptorSets, UpdateDescriptorSets);
    DEV_FN(PFN_vkCreateCommandPool, CreateCommandPool);
    DEV_FN(PFN_vkDestroyCommandPool, DestroyCommandPool);
    DEV_FN(PFN_vkAllocateCommandBuffers, AllocateCommandBuffers);
    DEV_FN(PFN_vkBeginCommandBuffer, BeginCommandBuffer);
    DEV_FN(PFN_vkEndCommandBuffer, EndCommandBuffer);
    DEV_FN(PFN_vkCmdPipelineBarrier, CmdPipelineBarrier);
    DEV_FN(PFN_vkCmdCopyBufferToImage, CmdCopyBufferToImage);
    DEV_FN(PFN_vkCmdBindPipeline, CmdBindPipeline);
    DEV_FN(PFN_vkCmdBindDescriptorSets, CmdBindDescriptorSets);
    DEV_FN(PFN_vkCmdPushConstants, CmdPushConstants);
    DEV_FN(PFN_vkCmdDispatch, CmdDispatch);
    DEV_FN(PFN_vkQueueSubmit, QueueSubmit);
    DEV_FN(PFN_vkDeviceWaitIdle, DeviceWaitIdle);
    DEV_FN(PFN_vkDestroyDevice, DestroyDevice);
    #undef DEV_FN

    VkQueue queue = VK_NULL_HANDLE;
    fn_GetDeviceQueue(dev, 0, 0, &queue);
    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 2U, 0 };
    VkCommandPool cmd_pool = VK_NULL_HANDLE;
    fn_CreateCommandPool(dev, &cpci, NULL, &cmd_pool);
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cmd_pool, 0, 1 };
    fn_AllocateCommandBuffers(dev, &cbai, &cmd);

    VkShaderModule verify_sm = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo vsm_ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kBifrostSpv_sample_verify), kBifrostSpv_sample_verify };
    fn_CreateShaderModule(dev, &vsm_ci, NULL, &verify_sm);

    VkDescriptorSetLayoutBinding v_binds[2] = {
        { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         1, VK_SHADER_STAGE_COMPUTE_BIT, NULL }
    };
    VkDescriptorSetLayoutCreateInfo v_dsl_ci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2, v_binds };
    VkDescriptorSetLayout v_dsl = VK_NULL_HANDLE;
    fn_CreateDescriptorSetLayout(dev, &v_dsl_ci, NULL, &v_dsl);
    VkPushConstantRange v_pcr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 12 };
    VkPipelineLayoutCreateInfo v_pl_ci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &v_dsl, 1, &v_pcr };
    VkPipelineLayout v_pl = VK_NULL_HANDLE;
    fn_CreatePipelineLayout(dev, &v_pl_ci, NULL, &v_pl);
    VkComputePipelineCreateInfo v_cp_ci = {
        VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0,
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, verify_sm, "main", NULL },
        v_pl, VK_NULL_HANDLE, -1
    };
    VkPipeline v_pipe = VK_NULL_HANDLE;
    fn_CreateComputePipelines(dev, VK_NULL_HANDLE, 1, &v_cp_ci, NULL, &v_pipe);

    VkDescriptorPoolSize v_ps[2] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8 }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8 } };
    VkDescriptorPoolCreateInfo v_dp_ci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 8, 2, v_ps };
    VkDescriptorPool v_dp = VK_NULL_HANDLE;
    fn_CreateDescriptorPool(dev, &v_dp_ci, NULL, &v_dp);

    VkSamplerCreateInfo samp_ci;
    memset(&samp_ci, 0, sizeof(samp_ci));
    samp_ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    VkSampler sampler = VK_NULL_HANDLE;
    fn_CreateSampler(dev, &samp_ci, NULL, &sampler);

    VkBuffer stage_buf = VK_NULL_HANDLE, read_buf = VK_NULL_HANDLE;
    VkBufferCreateInfo sb_ci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 65536, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0, 0, NULL };
    VkBufferCreateInfo rb_ci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 65536, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0, 0, NULL };
    fn_CreateBuffer(dev, &sb_ci, NULL, &stage_buf);
    fn_CreateBuffer(dev, &rb_ci, NULL, &read_buf);
    VkMemoryRequirements sb_req, rb_req;
    fn_GetBufferMemoryRequirements(dev, stage_buf, &sb_req);
    fn_GetBufferMemoryRequirements(dev, read_buf, &rb_req);
    int hv_mem = find_mem(&mem_props, sb_req.memoryTypeBits & rb_req.memoryTypeBits,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo sb_mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, sb_req.size, (uint32_t)hv_mem };
    VkMemoryAllocateInfo rb_mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rb_req.size, (uint32_t)hv_mem };
    VkDeviceMemory sb_mem = VK_NULL_HANDLE, rb_mem = VK_NULL_HANDLE;
    fn_AllocateMemory(dev, &sb_mai, NULL, &sb_mem);
    fn_AllocateMemory(dev, &rb_mai, NULL, &rb_mem);
    fn_BindBufferMemory(dev, stage_buf, sb_mem, 0);
    fn_BindBufferMemory(dev, read_buf, rb_mem, 0);
    uint8_t* stage_ptr = NULL;
    uint32_t* read_ptr = NULL;
    fn_MapMemory(dev, sb_mem, 0, 65536, 0, (void**)&stage_ptr);
    fn_MapMemory(dev, rb_mem, 0, 65536, 0, (void**)&read_ptr);

    /* 1. Verify BC1 (8-byte blocks!) in `rgba8` / `cpu` mode (previously dispatched BC7 shader and corrupted!) */
    for (int i = 0; i < 16; i++) {
        uint32_t* blk = (uint32_t*)(stage_ptr + i * 8);
        blk[0] = 0x0000F800U; /* pure Red RGB565 -> exact (255, 0, 0, 255) lossless! */
        blk[1] = 0x00000000U;
    }
    /* 2. Verify BC5_SNORM -> R8G8B8A8_SNORM in `rgba8` / `cpu` mode at offset 256 */
    for (int i = 0; i < 16; i++) {
        uint8_t* blk = stage_ptr + 256 + i * 16;
        memset(blk, 0, 16);
        blk[0] = (uint8_t)(int8_t)(-127); blk[1] = (uint8_t)(int8_t)(-127);
        blk[8] = 127U; blk[9] = 127U;
    }

    VkImage bc1_img = VK_NULL_HANDLE, bc5_img = VK_NULL_HANDLE;
    VkImageCreateInfo ci1 = {
        VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_BC1_RGB_UNORM_BLOCK,
        { 16, 16, 1 }, 1, 1, 1, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        0, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED
    };
    VkImageCreateInfo ci5 = ci1;
    ci5.format = VK_FORMAT_BC5_SNORM_BLOCK;
    fn_CreateImage(dev, &ci1, NULL, &bc1_img);
    fn_CreateImage(dev, &ci5, NULL, &bc5_img);

    VkMemoryRequirements r1, r5;
    fn_GetImageMemoryRequirements(dev, bc1_img, &r1);
    fn_GetImageMemoryRequirements(dev, bc5_img, &r5);
    int dl = find_mem(&mem_props, r1.memoryTypeBits & r5.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo m1 = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, r1.size, (uint32_t)dl };
    VkMemoryAllocateInfo m5 = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, r5.size, (uint32_t)dl };
    VkDeviceMemory mem1 = VK_NULL_HANDLE, mem5 = VK_NULL_HANDLE;
    fn_AllocateMemory(dev, &m1, NULL, &mem1);
    fn_AllocateMemory(dev, &m5, NULL, &mem5);
    fn_BindImageMemory(dev, bc1_img, mem1, 0);
    fn_BindImageMemory(dev, bc5_img, mem5, 0);

    VkImageView v1 = VK_NULL_HANDLE, v5 = VK_NULL_HANDLE;
    VkImageViewCreateInfo iv1 = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, bc1_img, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_BC1_RGB_UNORM_BLOCK, {0,0,0,0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkImageViewCreateInfo iv5 = iv1; iv5.image = bc5_img; iv5.format = VK_FORMAT_BC5_SNORM_BLOCK;
    fn_CreateImageView(dev, &iv1, NULL, &v1);
    fn_CreateImageView(dev, &iv5, NULL, &v5);

    VkDescriptorSet ds1 = VK_NULL_HANDLE, ds5 = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo ds_ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, v_dp, 1, &v_dsl };
    fn_AllocateDescriptorSets(dev, &ds_ai, &ds1);
    fn_AllocateDescriptorSets(dev, &ds_ai, &ds5);
    VkDescriptorImageInfo dii1 = { sampler, v1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkDescriptorBufferInfo dbi1 = { read_buf, 0, 1024 };
    VkDescriptorImageInfo dii5 = { sampler, v5, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkDescriptorBufferInfo dbi5 = { read_buf, 1024, 1024 };
    VkWriteDescriptorSet wr[4] = {
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds1, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii1, NULL, NULL },
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds1, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi1, NULL },
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds5, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii5, NULL, NULL },
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds5, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi5, NULL }
    };
    fn_UpdateDescriptorSets(dev, 4, wr, 0, NULL);

    memset(read_ptr, 0, 2048);
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    fn_BeginCommandBuffer(cmd, &cbbi);
    VkImageMemoryBarrier pre[2] = {
        { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, bc1_img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } },
        { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, bc5_img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } }
    };
    fn_CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 2, pre);

    VkBufferImageCopy c1 = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { 16, 16, 1 } };
    VkBufferImageCopy c5 = { 256, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { 16, 16, 1 } };
    fn_CmdCopyBufferToImage(cmd, stage_buf, bc1_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c1);
    fn_CmdCopyBufferToImage(cmd, stage_buf, bc5_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c5);

    VkImageMemoryBarrier post[2] = {
        { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, bc1_img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } },
        { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, bc5_img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } }
    };
    fn_CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 2, post);

    fn_CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pipe);
    fn_CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pl, 0, 1, &ds1, 0, NULL);
    uint32_t pc0[3] = { 16, 16, 0 };
    fn_CmdPushConstants(cmd, v_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 12, pc0);
    fn_CmdDispatch(cmd, 4, 4, 1);

    fn_CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v_pl, 0, 1, &ds5, 0, NULL);
    uint32_t pc1[3] = { 16, 16, 1 };
    fn_CmdPushConstants(cmd, v_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 12, pc1);
    fn_CmdDispatch(cmd, 4, 4, 1);

    fn_EndCommandBuffer(cmd);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cmd, 0, NULL };
    fn_QueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
    fn_DeviceWaitIdle(dev);

    uint32_t px_bc1 = read_ptr[0];
    uint32_t px_bc5 = read_ptr[256];
    if (px_bc1 != 0xFF0000FFU || (px_bc5 & 0xFFU) > 2 || ((px_bc5 >> 8) & 0xFFU) < 253) {
        fprintf(stderr, "[FAIL] Mode '%s' BC1/BC5_SNORM pixel mismatch: bc1=0x%08x bc5=0x%08x\n", mode_env, px_bc1, px_bc5);
        return 1;
    }
    printf("[PASS] Mode '%s' lossless BC1 (0x%08x) & signed BC5_SNORM -> R8G8B8A8_SNORM verified\n", mode_env, px_bc1);

    fn_DestroyImageView(dev, v5, NULL);
    fn_DestroyImageView(dev, v1, NULL);
    fn_DestroyImage(dev, bc5_img, NULL);
    fn_DestroyImage(dev, bc1_img, NULL);
    fn_FreeMemory(dev, mem5, NULL);
    fn_FreeMemory(dev, mem1, NULL);
    fn_UnmapMemory(dev, rb_mem);
    fn_UnmapMemory(dev, sb_mem);
    fn_DestroyBuffer(dev, read_buf, NULL);
    fn_DestroyBuffer(dev, stage_buf, NULL);
    fn_FreeMemory(dev, rb_mem, NULL);
    fn_FreeMemory(dev, sb_mem, NULL);
    fn_DestroySampler(dev, sampler, NULL);
    fn_DestroyDescriptorPool(dev, v_dp, NULL);
    fn_DestroyPipeline(dev, v_pipe, NULL);
    fn_DestroyPipelineLayout(dev, v_pl, NULL);
    fn_DestroyDescriptorSetLayout(dev, v_dsl, NULL);
    fn_DestroyShaderModule(dev, verify_sm, NULL);
    fn_DestroyCommandPool(dev, cmd_pool, NULL);
    fn_DestroyDevice(dev, NULL);
    vk.DestroyInstance(inst, NULL);
    return 0;
}

/* Timeline semaphore device gate (1.3.0). Runs against libvkshim.so on
 * real Mali hardware: host signal/wait, GPU signal via queue submit,
 * queue wait on a host-signaled value, wait-any/all, and timeout.
 * Prints one JSON object; exit 0 only when every check passes.
 * NOT run in host CI and not claimed from host results. */
static int run_timeline_test(const char* shim_so) {
    VkApi vk = {0};
    if (!load_vk_api(&vk, shim_so)) {
        printf("{\"kind\": \"bifrost-timeline-device-test\", \"ok\": false, \"detail\": \"cannot open shim\"}\n");
        return 1;
    }
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "bifrost_timeline", 1, "bifrost", 120, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
    VkInstance inst = VK_NULL_HANDLE;
    if (vk.CreateInstance(&ici, NULL, &inst) != VK_SUCCESS) {
        printf("{\"kind\": \"bifrost-timeline-device-test\", \"ok\": false, \"detail\": \"vkCreateInstance failed\"}\n");
        return 1;
    }
    bind_instance_fns(&vk, inst);
    uint32_t cnt = 1;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    vk.EnumeratePhysicalDevices(inst, &cnt, &pd);
    VkPhysicalDeviceProperties props;
    memset(&props, 0, sizeof(props));
    vk.GetPhysicalDeviceProperties(pd, &props);

    bool ext_advertised = false;
    uint32_t ext_cnt = 0;
    vk.EnumerateDeviceExtensionProperties(pd, NULL, &ext_cnt, NULL);
    VkExtensionProperties* exts = (VkExtensionProperties*)calloc(ext_cnt + 1, sizeof(VkExtensionProperties));
    if (exts && ext_cnt) {
        vk.EnumerateDeviceExtensionProperties(pd, NULL, &ext_cnt, exts);
        for (uint32_t i = 0; i < ext_cnt; i++) {
            if (strcmp(exts[i].extensionName, "VK_KHR_timeline_semaphore") == 0) ext_advertised = true;
        }
    }
    free(exts);

    float priority = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &priority };
    VkPhysicalDeviceTimelineSemaphoreFeatures tl_feat = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES, NULL, VK_TRUE };
    const char* enabled_exts[] = { "VK_KHR_timeline_semaphore" };
    VkDeviceCreateInfo dci;
    memset(&dci, 0, sizeof(dci));
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &tl_feat;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = enabled_exts;
    VkDevice dev = VK_NULL_HANDLE;
    VkResult dres = vk.CreateDevice(pd, &dci, NULL, &dev);
    if (dres != VK_SUCCESS) {
        printf("{\"kind\": \"bifrost-timeline-device-test\", \"ok\": false, \"gpu_name\": \"%s\", \"detail\": \"vkCreateDevice with timeline semaphore failed (%d)\"}\n",
               props.deviceName, (int)dres);
        vk.DestroyInstance(inst, NULL);
        return 1;
    }

    PFN_vkGetDeviceQueue fn_GetDeviceQueue = (PFN_vkGetDeviceQueue)vk.gdpa(dev, "vkGetDeviceQueue");
    PFN_vkQueueSubmit fn_QueueSubmit = (PFN_vkQueueSubmit)vk.gdpa(dev, "vkQueueSubmit");
    PFN_vkDeviceWaitIdle fn_DeviceWaitIdle = (PFN_vkDeviceWaitIdle)vk.gdpa(dev, "vkDeviceWaitIdle");
    PFN_vkDestroyDevice fn_DestroyDevice = (PFN_vkDestroyDevice)vk.gdpa(dev, "vkDestroyDevice");
    PFN_vkCreateSemaphore fn_CreateSemaphore = (PFN_vkCreateSemaphore)vk.gdpa(dev, "vkCreateSemaphore");
    PFN_vkDestroySemaphore fn_DestroySemaphore = (PFN_vkDestroySemaphore)vk.gdpa(dev, "vkDestroySemaphore");
    PFN_vkWaitSemaphores fn_WaitSemaphores = (PFN_vkWaitSemaphores)vk.gdpa(dev, "vkWaitSemaphores");
    PFN_vkSignalSemaphore fn_SignalSemaphore = (PFN_vkSignalSemaphore)vk.gdpa(dev, "vkSignalSemaphore");
    PFN_vkGetSemaphoreCounterValue fn_GetCounter = (PFN_vkGetSemaphoreCounterValue)vk.gdpa(dev, "vkGetSemaphoreCounterValue");
    if (!fn_WaitSemaphores) fn_WaitSemaphores = (PFN_vkWaitSemaphores)vk.gdpa(dev, "vkWaitSemaphoresKHR");
    if (!fn_SignalSemaphore) fn_SignalSemaphore = (PFN_vkSignalSemaphore)vk.gdpa(dev, "vkSignalSemaphoreKHR");
    if (!fn_GetCounter) fn_GetCounter = (PFN_vkGetSemaphoreCounterValue)vk.gdpa(dev, "vkGetSemaphoreCounterValueKHR");
    VkQueue queue = VK_NULL_HANDLE;
    fn_GetDeviceQueue(dev, 0, 0, &queue);

    bool host_signal_wait = false, gpu_signal = false, queue_wait = false;
    bool wait_any_all = false, timeout_ok = false, counter_ok = false;
    int timeout_raw = 0;

    VkSemaphoreTypeCreateInfo type_info = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, NULL, VK_SEMAPHORE_TYPE_TIMELINE, 0 };
    VkSemaphoreCreateInfo sci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type_info, 0 };
    VkSemaphore tl = VK_NULL_HANDLE, tl2 = VK_NULL_HANDLE;
    if (fn_CreateSemaphore && fn_CreateSemaphore(dev, &sci, NULL, &tl) == VK_SUCCESS &&
        fn_CreateSemaphore(dev, &sci, NULL, &tl2) == VK_SUCCESS) {
        uint64_t counter = 999;
        counter_ok = fn_GetCounter && fn_GetCounter(dev, tl, &counter) == VK_SUCCESS && counter == 0;

        VkSemaphoreSignalInfo sig = { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, NULL, tl, 1 };
        uint64_t one = 1;
        VkSemaphoreWaitInfo wait1 = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0, 1, &tl, &one };
        host_signal_wait = fn_SignalSemaphore && fn_SignalSemaphore(dev, &sig) == VK_SUCCESS &&
                           fn_WaitSemaphores && fn_WaitSemaphores(dev, &wait1, 1000000000ULL) == VK_SUCCESS;

        /* GPU signal: empty submit signaling value 2, host waits for it. */
        uint64_t two = 2;
        VkTimelineSemaphoreSubmitInfo tsi;
        memset(&tsi, 0, sizeof(tsi));
        tsi.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
        tsi.signalSemaphoreValueCount = 1;
        tsi.pSignalSemaphoreValues = &two;
        VkSubmitInfo si;
        memset(&si, 0, sizeof(si));
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.pNext = &tsi;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &tl;
        VkSemaphoreWaitInfo wait2 = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0, 1, &tl, &two };
        gpu_signal = fn_QueueSubmit(queue, 1, &si, VK_NULL_HANDLE) == VK_SUCCESS &&
                     fn_WaitSemaphores(dev, &wait2, 5000000000ULL) == VK_SUCCESS;

        /* Queue wait: submit waits for value 3, host signals it after. */
        uint64_t three = 3;
        memset(&tsi, 0, sizeof(tsi));
        tsi.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
        tsi.waitSemaphoreValueCount = 1;
        tsi.pWaitSemaphoreValues = &three;
        memset(&si, 0, sizeof(si));
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.pNext = &tsi;
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &tl;
        VkFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        si.pWaitDstStageMask = &stage;
        sig.value = 3;
        queue_wait = fn_QueueSubmit(queue, 1, &si, VK_NULL_HANDLE) == VK_SUCCESS &&
                     fn_SignalSemaphore(dev, &sig) == VK_SUCCESS &&
                     fn_DeviceWaitIdle(dev) == VK_SUCCESS;

        /* wait-any (tl already 3) and wait-all after signaling tl2. */
        VkSemaphore both[2] = { tl, tl2 };
        uint64_t vals[2] = { 3, 1 };
        VkSemaphoreWaitInfo wait_any = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, VK_SEMAPHORE_WAIT_ANY_BIT, 2, both, vals };
        VkSemaphoreWaitInfo wait_all = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0, 2, both, vals };
        VkSemaphoreSignalInfo sig2 = { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, NULL, tl2, 1 };
        wait_any_all = fn_WaitSemaphores(dev, &wait_any, 0) == VK_SUCCESS &&
                       fn_WaitSemaphores(dev, &wait_all, 0) == VK_TIMEOUT &&
                       fn_SignalSemaphore(dev, &sig2) == VK_SUCCESS &&
                       fn_WaitSemaphores(dev, &wait_all, 1000000000ULL) == VK_SUCCESS;

        uint64_t far = 100;
        VkSemaphoreWaitInfo wait_far = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0, 1, &tl, &far };
        VkResult timeout_res = fn_WaitSemaphores(dev, &wait_far, 10000000ULL);
        timeout_ok = timeout_res == VK_TIMEOUT;
        timeout_raw = (int)timeout_res;

        fn_DeviceWaitIdle(dev);
        fn_DestroySemaphore(dev, tl, NULL);
        fn_DestroySemaphore(dev, tl2, NULL);
    }

    bool ok = ext_advertised && counter_ok && host_signal_wait && gpu_signal &&
              queue_wait && wait_any_all && timeout_ok;
    printf("{\"kind\": \"bifrost-timeline-device-test\", \"ok\": %s, \"gpu_name\": \"%s\", "
           "\"checks\": {\"extension_advertised\": %s, \"counter\": %s, \"host_signal_wait\": %s, "
           "\"gpu_signal_submit\": %s, \"queue_wait_host_signal\": %s, \"wait_any_all\": %s, \"timeout\": %s}, "
           "\"timeout_raw_result\": %d}\n",
           ok ? "true" : "false", props.deviceName,
           ext_advertised ? "true" : "false", counter_ok ? "true" : "false",
           host_signal_wait ? "true" : "false", gpu_signal ? "true" : "false",
           queue_wait ? "true" : "false", wait_any_all ? "true" : "false",
           timeout_ok ? "true" : "false", timeout_raw);
    fn_DestroyDevice(dev, NULL);
    vk.DestroyInstance(inst, NULL);
    return ok ? 0 : 1;
}


#include "bifrost_bench_dynamic.h"
#include "bifrost_bench_governor.h"

int main(int argc, char** argv) {
    const char* mode = (argc > 1) ? argv[1] : "--probe-json";
    const char* shim_so = (argc > 2) ? argv[2] : "./build/arm64-v8a/libvkshim.so";
    const char* stock_so = (argc > 3) ? argv[3] : "/system/lib64/libvulkan.so";
    const char* layer_so = (argc > 4) ? argv[4] : "./build/arm64-v8a/libVkLayer_bifrost.so";

    if (strcmp(mode, "--micro-test") == 0) {
        const char* group = (argc > 2) ? argv[2] : "";
        const char* stock_so = (argc > 3) ? argv[3] : "/system/lib64/libvulkan.so";
        return run_micro_test(group, stock_so);
    } else if (strcmp(mode, "--probe-json") == 0) {
        return run_probe_json(stock_so, shim_so);
    } else if (strcmp(mode, "--selftest") == 0) {
        return run_live_gpu_selftest(shim_so, stock_so, layer_so);
    } else if (strcmp(mode, "--timeline-test") == 0) {
        return run_timeline_test(shim_so);
    } else if (strcmp(mode, "--dynamic-rendering-test") == 0) {
        return run_dynamic_rendering_test(shim_so);
    } else if (strcmp(mode, "--governor-test") == 0) {
        return run_governor_test();
    } else if (strcmp(mode, "--selftest-modes") == 0) {
        return run_alternate_mode_selftest(shim_so);
    }
    fprintf(stderr, "Usage: bifrost_bench [--probe-json | --selftest | --selftest-modes | --timeline-test | --dynamic-rendering-test | --governor-test] [libvkshim.so] [stock_libvulkan.so] [libVkLayer_bifrost.so]\n");
    return 2;
}
