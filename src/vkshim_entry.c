/*
 * Bifröst `libvkshim.so` Direct Loader Export Wrapper (Android 17+ compliant).
 *
 * Exports direct top-level Vulkan C symbols (`vkCreateInstance`, `vkEnumerateInstanceVersion`, etc.)
 * in addition to `vkGetInstanceProcAddr` / `vkGetDeviceProcAddr`, so closed-source engines
 * (Unity `libunity.so`, Godot prebuilt, SDL3 `SDL_HINT_VULKAN_LIBRARY=libvkshim.so`, and emulators)
 * that `dlsym` direct Vulkan symbols without going through Android's layer loader work seamlessly.
 */
#include "../include/bifrost/bifrost.h"

BIFROST_EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char* pName);

BIFROST_EXPORT VkResult VKAPI_CALL vkCreateInstance(
    const VkInstanceCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkInstance* pInstance) {
    PFN_vkCreateInstance fn = (PFN_vkCreateInstance)vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance");
    return fn ? fn(pCreateInfo, pAllocator, pInstance) : VK_ERROR_INITIALIZATION_FAILED;
}

BIFROST_EXPORT VkResult VKAPI_CALL vkEnumerateInstanceVersion(uint32_t* pApiVersion) {
    PFN_vkEnumerateInstanceVersion fn =
        (PFN_vkEnumerateInstanceVersion)vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion");
    return fn ? fn(pApiVersion) : VK_ERROR_INITIALIZATION_FAILED;
}

BIFROST_EXPORT void VKAPI_CALL vkDestroyInstance(VkInstance instance, const VkAllocationCallbacks* pAllocator) {
    PFN_vkDestroyInstance fn = (PFN_vkDestroyInstance)vkGetInstanceProcAddr(instance, "vkDestroyInstance");
    if (fn) fn(instance, pAllocator);
}

BIFROST_EXPORT VkResult VKAPI_CALL vkEnumeratePhysicalDevices(
    VkInstance instance,
    uint32_t* pPhysicalDeviceCount,
    VkPhysicalDevice* pPhysicalDevices) {
    PFN_vkEnumeratePhysicalDevices fn =
        (PFN_vkEnumeratePhysicalDevices)vkGetInstanceProcAddr(instance, "vkEnumeratePhysicalDevices");
    return fn ? fn(instance, pPhysicalDeviceCount, pPhysicalDevices) : VK_ERROR_INITIALIZATION_FAILED;
}
