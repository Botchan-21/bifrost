/*
 * Bifröst `libvkshim.so` Full Android 17+ Direct Loader Export Surface (v1.0.0).
 *
 * Exports all 232+ direct Vulkan 1.0 - 1.3, WSI, and Android Hardware Buffer C symbols
 * present in `/system/lib64/libvulkan.so` (plus KHR extension aliases), routing all
 * Bifröst-intercepted functions through Bifröst and all remaining functions through
 * zero-overhead AAPCS64 PIC tail-call trampolines.
 */
#include "../include/bifrost/bifrost.h"

#include <string.h>

BIFROST_EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char* pName);
BIFROST_EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* pName);

/* Explicit Instance-Level Intercepted Entrypoints */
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
    if (!instance) return;
    PFN_vkDestroyInstance fn = (PFN_vkDestroyInstance)vkGetInstanceProcAddr(instance, "vkDestroyInstance");
    if (fn) fn(instance, pAllocator);
}

BIFROST_EXPORT VkResult VKAPI_CALL vkEnumeratePhysicalDevices(
    VkInstance instance,
    uint32_t* pPhysicalDeviceCount,
    VkPhysicalDevice* pPhysicalDevices) {
    if (!instance) return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkEnumeratePhysicalDevices fn =
        (PFN_vkEnumeratePhysicalDevices)vkGetInstanceProcAddr(instance, "vkEnumeratePhysicalDevices");
    return fn ? fn(instance, pPhysicalDeviceCount, pPhysicalDevices) : VK_ERROR_INITIALIZATION_FAILED;
}

BIFROST_EXPORT void VKAPI_CALL vkGetPhysicalDeviceFeatures(
    VkPhysicalDevice physicalDevice,
    VkPhysicalDeviceFeatures* pFeatures) {
    BifrostInstanceDispatch* inst = bifrost_get_instance_by_physdev(physicalDevice);
    if (!inst) return;
    PFN_vkGetPhysicalDeviceFeatures fn =
        (PFN_vkGetPhysicalDeviceFeatures)vkGetInstanceProcAddr(inst->instance, "vkGetPhysicalDeviceFeatures");
    if (fn) fn(physicalDevice, pFeatures);
}

BIFROST_EXPORT void VKAPI_CALL vkGetPhysicalDeviceFeatures2(
    VkPhysicalDevice physicalDevice,
    VkPhysicalDeviceFeatures2* pFeatures) {
    BifrostInstanceDispatch* inst = bifrost_get_instance_by_physdev(physicalDevice);
    if (!inst) return;
    PFN_vkGetPhysicalDeviceFeatures2 fn =
        (PFN_vkGetPhysicalDeviceFeatures2)vkGetInstanceProcAddr(inst->instance, "vkGetPhysicalDeviceFeatures2");
    if (fn) fn(physicalDevice, pFeatures);
}

BIFROST_EXPORT void VKAPI_CALL vkGetPhysicalDeviceFeatures2KHR(
    VkPhysicalDevice physicalDevice,
    VkPhysicalDeviceFeatures2* pFeatures) {
    vkGetPhysicalDeviceFeatures2(physicalDevice, pFeatures);
}

BIFROST_EXPORT void VKAPI_CALL vkGetPhysicalDeviceFormatProperties(
    VkPhysicalDevice physicalDevice,
    VkFormat format,
    VkFormatProperties* pFormatProperties) {
    BifrostInstanceDispatch* inst = bifrost_get_instance_by_physdev(physicalDevice);
    if (!inst) return;
    PFN_vkGetPhysicalDeviceFormatProperties fn =
        (PFN_vkGetPhysicalDeviceFormatProperties)vkGetInstanceProcAddr(inst->instance, "vkGetPhysicalDeviceFormatProperties");
    if (fn) fn(physicalDevice, format, pFormatProperties);
}

BIFROST_EXPORT void VKAPI_CALL vkGetPhysicalDeviceFormatProperties2(
    VkPhysicalDevice physicalDevice,
    VkFormat format,
    VkFormatProperties2* pFormatProperties) {
    BifrostInstanceDispatch* inst = bifrost_get_instance_by_physdev(physicalDevice);
    if (!inst) return;
    PFN_vkGetPhysicalDeviceFormatProperties2 fn =
        (PFN_vkGetPhysicalDeviceFormatProperties2)vkGetInstanceProcAddr(inst->instance, "vkGetPhysicalDeviceFormatProperties2");
    if (fn) fn(physicalDevice, format, pFormatProperties);
}

BIFROST_EXPORT void VKAPI_CALL vkGetPhysicalDeviceFormatProperties2KHR(
    VkPhysicalDevice physicalDevice,
    VkFormat format,
    VkFormatProperties2* pFormatProperties) {
    vkGetPhysicalDeviceFormatProperties2(physicalDevice, format, pFormatProperties);
}

BIFROST_EXPORT VkResult VKAPI_CALL vkCreateDevice(
    VkPhysicalDevice physicalDevice,
    const VkDeviceCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkDevice* pDevice) {
    BifrostInstanceDispatch* inst = bifrost_get_instance_by_physdev(physicalDevice);
    if (!inst) return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkCreateDevice fn = (PFN_vkCreateDevice)vkGetInstanceProcAddr(inst->instance, "vkCreateDevice");
    return fn ? fn(physicalDevice, pCreateInfo, pAllocator, pDevice) : VK_ERROR_INITIALIZATION_FAILED;
}

/* Lazy slot resolver used by AAPCS64 trampolines: checks Bifröst intercepted device table first, then system loader */
void* bifrost_vkshim_resolve_slot(const char* name, void** slot) {
    PFN_vkVoidFunction intercepted = vkGetDeviceProcAddr(VK_NULL_HANDLE, name);
    void* target = (void*)intercepted;
    if (!target) {
        target = bifrost_dlsym_backend(name);
    }
    if (target && slot) {
        __atomic_store_n(slot, target, __ATOMIC_RELEASE);
    }
    return target;
}

#if defined(__aarch64__)

#define BIFROST_SHIM_TRAMPOLINE(sym)                                        \
    __asm__(                                                                \
        ".pushsection .bss\n"                                               \
        ".balign 8\n"                                                       \
        ".L_bf_slot_" #sym ":\n"                                            \
        ".quad 0\n"                                                         \
        ".popsection\n"                                                     \
        ".pushsection .rodata\n"                                            \
        ".L_bf_name_" #sym ":\n"                                            \
        ".asciz \"" #sym "\"\n"                                             \
        ".popsection\n"                                                     \
        ".pushsection .text\n"                                              \
        ".globl " #sym "\n"                                                 \
        ".type " #sym ", %function\n"                                       \
        ".balign 4\n"                                                       \
        #sym ":\n"                                                          \
        "adrp x16, .L_bf_slot_" #sym "\n"                                   \
        "ldr  x16, [x16, :lo12:.L_bf_slot_" #sym "]\n"                      \
        "cbz  x16, .L_bf_slow_" #sym "\n"                                   \
        "br   x16\n"                                                        \
        ".L_bf_slow_" #sym ":\n"                                            \
        "sub  sp, sp, #224\n"                                               \
        "stp  x29, x30, [sp, #0]\n"                                         \
        "stp  x0,  x1,  [sp, #16]\n"                                        \
        "stp  x2,  x3,  [sp, #32]\n"                                        \
        "stp  x4,  x5,  [sp, #48]\n"                                        \
        "stp  x6,  x7,  [sp, #64]\n"                                        \
        "str  x8,       [sp, #80]\n"                                        \
        "stp  q0,  q1,  [sp, #96]\n"                                        \
        "stp  q2,  q3,  [sp, #128]\n"                                       \
        "stp  q4,  q5,  [sp, #160]\n"                                       \
        "stp  q6,  q7,  [sp, #192]\n"                                       \
        "adrp x0, .L_bf_name_" #sym "\n"                                    \
        "add  x0, x0, :lo12:.L_bf_name_" #sym "\n"                          \
        "adrp x1, .L_bf_slot_" #sym "\n"                                    \
        "add  x1, x1, :lo12:.L_bf_slot_" #sym "\n"                          \
        "bl   bifrost_vkshim_resolve_slot\n"                                \
        "mov  x16, x0\n"                                                    \
        "ldp  q6,  q7,  [sp, #192]\n"                                       \
        "ldp  q4,  q5,  [sp, #160]\n"                                       \
        "ldp  q2,  q3,  [sp, #128]\n"                                       \
        "ldp  q0,  q1,  [sp, #96]\n"                                        \
        "ldr  x8,       [sp, #80]\n"                                        \
        "ldp  x6,  x7,  [sp, #64]\n"                                        \
        "ldp  x4,  x5,  [sp, #48]\n"                                        \
        "ldp  x2,  x3,  [sp, #32]\n"                                        \
        "ldp  x0,  x1,  [sp, #16]\n"                                        \
        "ldp  x29, x30, [sp, #0]\n"                                         \
        "add  sp, sp, #224\n"                                               \
        "cbz  x16, .L_bf_fail_" #sym "\n"                                   \
        "br   x16\n"                                                        \
        ".L_bf_fail_" #sym ":\n"                                            \
        "mov  w0, #-3\n"                                                    \
        "ret\n"                                                             \
        ".size " #sym ", .-" #sym "\n"                                      \
        ".popsection\n"                                                     \
    );

/* Complete Android /system/lib64/libvulkan.so Symbol Surface + KHR Aliases */
BIFROST_SHIM_TRAMPOLINE(vkAcquireNextImage2KHR)
BIFROST_SHIM_TRAMPOLINE(vkAcquireNextImageKHR)
BIFROST_SHIM_TRAMPOLINE(vkAllocateCommandBuffers)
BIFROST_SHIM_TRAMPOLINE(vkAllocateDescriptorSets)
BIFROST_SHIM_TRAMPOLINE(vkAllocateMemory)
BIFROST_SHIM_TRAMPOLINE(vkBeginCommandBuffer)
BIFROST_SHIM_TRAMPOLINE(vkBindBufferMemory)
BIFROST_SHIM_TRAMPOLINE(vkBindBufferMemory2)
BIFROST_SHIM_TRAMPOLINE(vkBindBufferMemory2KHR)
BIFROST_SHIM_TRAMPOLINE(vkBindImageMemory)
BIFROST_SHIM_TRAMPOLINE(vkBindImageMemory2)
BIFROST_SHIM_TRAMPOLINE(vkBindImageMemory2KHR)
BIFROST_SHIM_TRAMPOLINE(vkCmdBeginQuery)
BIFROST_SHIM_TRAMPOLINE(vkCmdBeginRenderPass)
BIFROST_SHIM_TRAMPOLINE(vkCmdBeginRenderPass2)
BIFROST_SHIM_TRAMPOLINE(vkCmdBeginRendering)
BIFROST_SHIM_TRAMPOLINE(vkCmdBindDescriptorSets)
BIFROST_SHIM_TRAMPOLINE(vkCmdBindIndexBuffer)
BIFROST_SHIM_TRAMPOLINE(vkCmdBindPipeline)
BIFROST_SHIM_TRAMPOLINE(vkCmdBindVertexBuffers)
BIFROST_SHIM_TRAMPOLINE(vkCmdBindVertexBuffers2)
BIFROST_SHIM_TRAMPOLINE(vkCmdBlitImage)
BIFROST_SHIM_TRAMPOLINE(vkCmdBlitImage2)
BIFROST_SHIM_TRAMPOLINE(vkCmdBlitImage2KHR)
BIFROST_SHIM_TRAMPOLINE(vkCmdClearAttachments)
BIFROST_SHIM_TRAMPOLINE(vkCmdClearColorImage)
BIFROST_SHIM_TRAMPOLINE(vkCmdClearDepthStencilImage)
BIFROST_SHIM_TRAMPOLINE(vkCmdCopyBuffer)
BIFROST_SHIM_TRAMPOLINE(vkCmdCopyBuffer2)
BIFROST_SHIM_TRAMPOLINE(vkCmdCopyBuffer2KHR)
BIFROST_SHIM_TRAMPOLINE(vkCmdCopyBufferToImage)
BIFROST_SHIM_TRAMPOLINE(vkCmdCopyBufferToImage2)
BIFROST_SHIM_TRAMPOLINE(vkCmdCopyBufferToImage2KHR)
BIFROST_SHIM_TRAMPOLINE(vkCmdCopyImage)
BIFROST_SHIM_TRAMPOLINE(vkCmdCopyImage2)
BIFROST_SHIM_TRAMPOLINE(vkCmdCopyImage2KHR)
BIFROST_SHIM_TRAMPOLINE(vkCmdCopyImageToBuffer)
BIFROST_SHIM_TRAMPOLINE(vkCmdCopyImageToBuffer2)
BIFROST_SHIM_TRAMPOLINE(vkCmdCopyImageToBuffer2KHR)
BIFROST_SHIM_TRAMPOLINE(vkCmdCopyQueryPoolResults)
BIFROST_SHIM_TRAMPOLINE(vkCmdDispatch)
BIFROST_SHIM_TRAMPOLINE(vkCmdDispatchBase)
BIFROST_SHIM_TRAMPOLINE(vkCmdDispatchIndirect)
BIFROST_SHIM_TRAMPOLINE(vkCmdDraw)
BIFROST_SHIM_TRAMPOLINE(vkCmdDrawIndexed)
BIFROST_SHIM_TRAMPOLINE(vkCmdDrawIndexedIndirect)
BIFROST_SHIM_TRAMPOLINE(vkCmdDrawIndexedIndirectCount)
BIFROST_SHIM_TRAMPOLINE(vkCmdDrawIndirect)
BIFROST_SHIM_TRAMPOLINE(vkCmdDrawIndirectCount)
BIFROST_SHIM_TRAMPOLINE(vkCmdEndQuery)
BIFROST_SHIM_TRAMPOLINE(vkCmdEndRenderPass)
BIFROST_SHIM_TRAMPOLINE(vkCmdEndRenderPass2)
BIFROST_SHIM_TRAMPOLINE(vkCmdEndRendering)
BIFROST_SHIM_TRAMPOLINE(vkCmdExecuteCommands)
BIFROST_SHIM_TRAMPOLINE(vkCmdFillBuffer)
BIFROST_SHIM_TRAMPOLINE(vkCmdNextSubpass)
BIFROST_SHIM_TRAMPOLINE(vkCmdNextSubpass2)
BIFROST_SHIM_TRAMPOLINE(vkCmdPipelineBarrier)
BIFROST_SHIM_TRAMPOLINE(vkCmdPipelineBarrier2)
BIFROST_SHIM_TRAMPOLINE(vkCmdPipelineBarrier2KHR)
BIFROST_SHIM_TRAMPOLINE(vkCmdPushConstants)
BIFROST_SHIM_TRAMPOLINE(vkCmdResetEvent)
BIFROST_SHIM_TRAMPOLINE(vkCmdResetEvent2)
BIFROST_SHIM_TRAMPOLINE(vkCmdResetEvent2KHR)
BIFROST_SHIM_TRAMPOLINE(vkCmdResetQueryPool)
BIFROST_SHIM_TRAMPOLINE(vkCmdResolveImage)
BIFROST_SHIM_TRAMPOLINE(vkCmdResolveImage2)
BIFROST_SHIM_TRAMPOLINE(vkCmdResolveImage2KHR)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetBlendConstants)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetCullMode)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetDepthBias)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetDepthBiasEnable)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetDepthBounds)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetDepthBoundsTestEnable)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetDepthCompareOp)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetDepthTestEnable)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetDepthWriteEnable)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetDeviceMask)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetEvent)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetEvent2)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetEvent2KHR)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetFrontFace)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetLineWidth)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetPrimitiveRestartEnable)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetPrimitiveTopology)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetRasterizerDiscardEnable)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetScissor)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetScissorWithCount)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetStencilCompareMask)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetStencilOp)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetStencilReference)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetStencilTestEnable)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetStencilWriteMask)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetViewport)
BIFROST_SHIM_TRAMPOLINE(vkCmdSetViewportWithCount)
BIFROST_SHIM_TRAMPOLINE(vkCmdUpdateBuffer)
BIFROST_SHIM_TRAMPOLINE(vkCmdWaitEvents)
BIFROST_SHIM_TRAMPOLINE(vkCmdWaitEvents2)
BIFROST_SHIM_TRAMPOLINE(vkCmdWaitEvents2KHR)
BIFROST_SHIM_TRAMPOLINE(vkCmdWriteTimestamp)
BIFROST_SHIM_TRAMPOLINE(vkCmdWriteTimestamp2)
BIFROST_SHIM_TRAMPOLINE(vkCmdWriteTimestamp2KHR)
BIFROST_SHIM_TRAMPOLINE(vkCreateAndroidSurfaceKHR)
BIFROST_SHIM_TRAMPOLINE(vkCreateBuffer)
BIFROST_SHIM_TRAMPOLINE(vkCreateBufferView)
BIFROST_SHIM_TRAMPOLINE(vkCreateCommandPool)
BIFROST_SHIM_TRAMPOLINE(vkCreateComputePipelines)
BIFROST_SHIM_TRAMPOLINE(vkCreateDescriptorPool)
BIFROST_SHIM_TRAMPOLINE(vkCreateDescriptorSetLayout)
BIFROST_SHIM_TRAMPOLINE(vkCreateDescriptorUpdateTemplate)
BIFROST_SHIM_TRAMPOLINE(vkCreateEvent)
BIFROST_SHIM_TRAMPOLINE(vkCreateFence)
BIFROST_SHIM_TRAMPOLINE(vkCreateFramebuffer)
BIFROST_SHIM_TRAMPOLINE(vkCreateGraphicsPipelines)
BIFROST_SHIM_TRAMPOLINE(vkCreateImage)
BIFROST_SHIM_TRAMPOLINE(vkCreateImageView)
BIFROST_SHIM_TRAMPOLINE(vkCreatePipelineCache)
BIFROST_SHIM_TRAMPOLINE(vkCreatePipelineLayout)
BIFROST_SHIM_TRAMPOLINE(vkCreatePrivateDataSlot)
BIFROST_SHIM_TRAMPOLINE(vkCreateQueryPool)
BIFROST_SHIM_TRAMPOLINE(vkCreateRenderPass)
BIFROST_SHIM_TRAMPOLINE(vkCreateRenderPass2)
BIFROST_SHIM_TRAMPOLINE(vkCreateSampler)
BIFROST_SHIM_TRAMPOLINE(vkCreateSamplerYcbcrConversion)
BIFROST_SHIM_TRAMPOLINE(vkCreateSemaphore)
BIFROST_SHIM_TRAMPOLINE(vkCreateShaderModule)
BIFROST_SHIM_TRAMPOLINE(vkCreateSwapchainKHR)
BIFROST_SHIM_TRAMPOLINE(vkDestroyBuffer)
BIFROST_SHIM_TRAMPOLINE(vkDestroyBufferView)
BIFROST_SHIM_TRAMPOLINE(vkDestroyCommandPool)
BIFROST_SHIM_TRAMPOLINE(vkDestroyDescriptorPool)
BIFROST_SHIM_TRAMPOLINE(vkDestroyDescriptorSetLayout)
BIFROST_SHIM_TRAMPOLINE(vkDestroyDescriptorUpdateTemplate)
BIFROST_SHIM_TRAMPOLINE(vkDestroyDevice)
BIFROST_SHIM_TRAMPOLINE(vkDestroyEvent)
BIFROST_SHIM_TRAMPOLINE(vkDestroyFence)
BIFROST_SHIM_TRAMPOLINE(vkDestroyFramebuffer)
BIFROST_SHIM_TRAMPOLINE(vkDestroyImage)
BIFROST_SHIM_TRAMPOLINE(vkDestroyImageView)
BIFROST_SHIM_TRAMPOLINE(vkDestroyPipeline)
BIFROST_SHIM_TRAMPOLINE(vkDestroyPipelineCache)
BIFROST_SHIM_TRAMPOLINE(vkDestroyPipelineLayout)
BIFROST_SHIM_TRAMPOLINE(vkDestroyPrivateDataSlot)
BIFROST_SHIM_TRAMPOLINE(vkDestroyQueryPool)
BIFROST_SHIM_TRAMPOLINE(vkDestroyRenderPass)
BIFROST_SHIM_TRAMPOLINE(vkDestroySampler)
BIFROST_SHIM_TRAMPOLINE(vkDestroySamplerYcbcrConversion)
BIFROST_SHIM_TRAMPOLINE(vkDestroySemaphore)
BIFROST_SHIM_TRAMPOLINE(vkDestroyShaderModule)
BIFROST_SHIM_TRAMPOLINE(vkDestroySurfaceKHR)
BIFROST_SHIM_TRAMPOLINE(vkDestroySwapchainKHR)
BIFROST_SHIM_TRAMPOLINE(vkDeviceWaitIdle)
BIFROST_SHIM_TRAMPOLINE(vkEndCommandBuffer)
BIFROST_SHIM_TRAMPOLINE(vkEnumeratePhysicalDeviceGroups)
BIFROST_SHIM_TRAMPOLINE(vkFlushMappedMemoryRanges)
BIFROST_SHIM_TRAMPOLINE(vkFreeCommandBuffers)
BIFROST_SHIM_TRAMPOLINE(vkFreeDescriptorSets)
BIFROST_SHIM_TRAMPOLINE(vkFreeMemory)
BIFROST_SHIM_TRAMPOLINE(vkGetAndroidHardwareBufferPropertiesANDROID)
BIFROST_SHIM_TRAMPOLINE(vkGetBufferDeviceAddress)
BIFROST_SHIM_TRAMPOLINE(vkGetBufferMemoryRequirements)
BIFROST_SHIM_TRAMPOLINE(vkGetBufferMemoryRequirements2)
BIFROST_SHIM_TRAMPOLINE(vkGetBufferMemoryRequirements2KHR)
BIFROST_SHIM_TRAMPOLINE(vkGetBufferOpaqueCaptureAddress)
BIFROST_SHIM_TRAMPOLINE(vkGetDescriptorSetLayoutSupport)
BIFROST_SHIM_TRAMPOLINE(vkGetDeviceBufferMemoryRequirements)
BIFROST_SHIM_TRAMPOLINE(vkGetDeviceGroupPeerMemoryFeatures)
BIFROST_SHIM_TRAMPOLINE(vkGetDeviceGroupPresentCapabilitiesKHR)
BIFROST_SHIM_TRAMPOLINE(vkGetDeviceGroupSurfacePresentModesKHR)
BIFROST_SHIM_TRAMPOLINE(vkGetDeviceImageMemoryRequirements)
BIFROST_SHIM_TRAMPOLINE(vkGetDeviceImageSparseMemoryRequirements)
BIFROST_SHIM_TRAMPOLINE(vkGetDeviceMemoryCommitment)
BIFROST_SHIM_TRAMPOLINE(vkGetDeviceMemoryOpaqueCaptureAddress)
BIFROST_SHIM_TRAMPOLINE(vkGetDeviceQueue)
BIFROST_SHIM_TRAMPOLINE(vkGetDeviceQueue2)
BIFROST_SHIM_TRAMPOLINE(vkGetEventStatus)
BIFROST_SHIM_TRAMPOLINE(vkGetFenceStatus)
BIFROST_SHIM_TRAMPOLINE(vkGetImageMemoryRequirements)
BIFROST_SHIM_TRAMPOLINE(vkGetImageMemoryRequirements2)
BIFROST_SHIM_TRAMPOLINE(vkGetImageMemoryRequirements2KHR)
BIFROST_SHIM_TRAMPOLINE(vkGetImageSparseMemoryRequirements)
BIFROST_SHIM_TRAMPOLINE(vkGetImageSparseMemoryRequirements2)
BIFROST_SHIM_TRAMPOLINE(vkGetImageSubresourceLayout)
BIFROST_SHIM_TRAMPOLINE(vkGetMemoryAndroidHardwareBufferANDROID)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDeviceExternalBufferProperties)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDeviceExternalFenceProperties)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDeviceExternalSemaphoreProperties)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDeviceImageFormatProperties)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDeviceImageFormatProperties2)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDeviceMemoryProperties)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDeviceMemoryProperties2)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDevicePresentRectanglesKHR)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDeviceProperties)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDeviceProperties2)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDeviceQueueFamilyProperties)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDeviceQueueFamilyProperties2)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDeviceSparseImageFormatProperties)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDeviceSparseImageFormatProperties2)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDeviceSurfaceFormatsKHR)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDeviceSurfacePresentModesKHR)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDeviceSurfaceSupportKHR)
BIFROST_SHIM_TRAMPOLINE(vkGetPhysicalDeviceToolProperties)
BIFROST_SHIM_TRAMPOLINE(vkGetPipelineCacheData)
BIFROST_SHIM_TRAMPOLINE(vkGetPrivateData)
BIFROST_SHIM_TRAMPOLINE(vkGetQueryPoolResults)
BIFROST_SHIM_TRAMPOLINE(vkGetRenderAreaGranularity)
BIFROST_SHIM_TRAMPOLINE(vkGetSemaphoreCounterValue)
BIFROST_SHIM_TRAMPOLINE(vkGetSwapchainImagesKHR)
BIFROST_SHIM_TRAMPOLINE(vkInvalidateMappedMemoryRanges)
BIFROST_SHIM_TRAMPOLINE(vkMapMemory)
BIFROST_SHIM_TRAMPOLINE(vkMergePipelineCaches)
BIFROST_SHIM_TRAMPOLINE(vkQueueBindSparse)
BIFROST_SHIM_TRAMPOLINE(vkQueuePresentKHR)
BIFROST_SHIM_TRAMPOLINE(vkQueueSubmit)
BIFROST_SHIM_TRAMPOLINE(vkQueueSubmit2)
BIFROST_SHIM_TRAMPOLINE(vkQueueSubmit2KHR)
BIFROST_SHIM_TRAMPOLINE(vkQueueWaitIdle)
BIFROST_SHIM_TRAMPOLINE(vkResetCommandBuffer)
BIFROST_SHIM_TRAMPOLINE(vkResetCommandPool)
BIFROST_SHIM_TRAMPOLINE(vkResetDescriptorPool)
BIFROST_SHIM_TRAMPOLINE(vkResetEvent)
BIFROST_SHIM_TRAMPOLINE(vkResetFences)
BIFROST_SHIM_TRAMPOLINE(vkResetQueryPool)
BIFROST_SHIM_TRAMPOLINE(vkSetEvent)
BIFROST_SHIM_TRAMPOLINE(vkSetPrivateData)
BIFROST_SHIM_TRAMPOLINE(vkSignalSemaphore)
BIFROST_SHIM_TRAMPOLINE(vkTrimCommandPool)
BIFROST_SHIM_TRAMPOLINE(vkUnmapMemory)
BIFROST_SHIM_TRAMPOLINE(vkUpdateDescriptorSetWithTemplate)
BIFROST_SHIM_TRAMPOLINE(vkUpdateDescriptorSets)
BIFROST_SHIM_TRAMPOLINE(vkWaitForFences)
BIFROST_SHIM_TRAMPOLINE(vkWaitSemaphores)

#endif /* __aarch64__ */
