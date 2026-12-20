/* Path A/B smoke example: draw one fullscreen triangle offscreen through
 * libvkshim.so (or the layer, when enabled by the loader), read the center
 * pixel back, and print the SDK report for the same device. Device-only:
 * needs a real Vulkan driver; CI only compiles it.
 *
 * Usage: example_layer_triangle [path-to-libvkshim.so]
 */
#include "bifrost/bifrost_sdk.h"
#include "../include/vulkan/vulkan_core.h"
#include "../shaders/generated/bifrost_shaders_spv.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { VkResult _r = (expr); if (_r != VK_SUCCESS) { \
    fprintf(stderr, "%s failed: %d\n", #expr, (int)_r); return 1; } } while (0)

typedef struct Vk {
    void* lib;
    PFN_vkGetInstanceProcAddr gipa;
    PFN_vkCreateInstance CreateInstance;
    PFN_vkDestroyInstance DestroyInstance;
    PFN_vkEnumeratePhysicalDevices EnumeratePhysicalDevices;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties GetQueueFamilyProperties;
    PFN_vkGetPhysicalDeviceMemoryProperties GetMemoryProperties;
    PFN_vkCreateDevice CreateDevice;
    PFN_vkDestroyDevice DestroyDevice;
    PFN_vkGetDeviceQueue GetDeviceQueue;
    PFN_vkDeviceWaitIdle DeviceWaitIdle;
    PFN_vkCreateImage CreateImage;
    PFN_vkDestroyImage DestroyImage;
    PFN_vkCreateImageView CreateImageView;
    PFN_vkDestroyImageView DestroyImageView;
    PFN_vkCreateSampler CreateSampler;
    PFN_vkDestroySampler DestroySampler;
    PFN_vkAllocateMemory AllocateMemory;
    PFN_vkFreeMemory FreeMemory;
    PFN_vkBindImageMemory BindImageMemory;
    PFN_vkBindBufferMemory BindBufferMemory;
    PFN_vkGetImageMemoryRequirements GetImageMemoryRequirements;
    PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements;
    PFN_vkCreateBuffer CreateBuffer;
    PFN_vkDestroyBuffer DestroyBuffer;
    PFN_vkMapMemory MapMemory;
    PFN_vkUnmapMemory UnmapMemory;
    PFN_vkCreateRenderPass CreateRenderPass;
    PFN_vkDestroyRenderPass DestroyRenderPass;
    PFN_vkCreateFramebuffer CreateFramebuffer;
    PFN_vkDestroyFramebuffer DestroyFramebuffer;
    PFN_vkCreateShaderModule CreateShaderModule;
    PFN_vkDestroyShaderModule DestroyShaderModule;
    PFN_vkCreateDescriptorSetLayout CreateDescriptorSetLayout;
    PFN_vkDestroyDescriptorSetLayout DestroyDescriptorSetLayout;
    PFN_vkCreatePipelineLayout CreatePipelineLayout;
    PFN_vkDestroyPipelineLayout DestroyPipelineLayout;
    PFN_vkCreateGraphicsPipelines CreateGraphicsPipelines;
    PFN_vkDestroyPipeline DestroyPipeline;
    PFN_vkCreateDescriptorPool CreateDescriptorPool;
    PFN_vkDestroyDescriptorPool DestroyDescriptorPool;
    PFN_vkAllocateDescriptorSets AllocateDescriptorSets;
    PFN_vkUpdateDescriptorSets UpdateDescriptorSets;
    PFN_vkCreateCommandPool CreateCommandPool;
    PFN_vkDestroyCommandPool DestroyCommandPool;
    PFN_vkAllocateCommandBuffers AllocateCommandBuffers;
    PFN_vkBeginCommandBuffer BeginCommandBuffer;
    PFN_vkEndCommandBuffer EndCommandBuffer;
    PFN_vkCmdPipelineBarrier CmdPipelineBarrier;
    PFN_vkCmdCopyBufferToImage CmdCopyBufferToImage;
    PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer;
    PFN_vkCmdBeginRenderPass CmdBeginRenderPass;
    PFN_vkCmdEndRenderPass CmdEndRenderPass;
    PFN_vkCmdBindPipeline CmdBindPipeline;
    PFN_vkCmdBindDescriptorSets CmdBindDescriptorSets;
    PFN_vkCmdPushConstants CmdPushConstants;
    PFN_vkCmdSetViewport CmdSetViewport;
    PFN_vkCmdSetScissor CmdSetScissor;
    PFN_vkCmdDraw CmdDraw;
    PFN_vkQueueSubmit QueueSubmit;
    PFN_vkQueueWaitIdle QueueWaitIdle;
} Vk;

#define LOAD(vk, inst, name) (vk)->name = (PFN_vk##name)(vk)->gipa((inst), "vk" #name)

static uint32_t find_mem(const VkPhysicalDeviceMemoryProperties* mp, uint32_t bits, VkFlags want) {
    for (uint32_t i = 0; i < mp->memoryTypeCount; i++) {
        if ((bits & (1u << i)) && (mp->memoryTypes[i].propertyFlags & want) == want) return i;
    }
    return UINT32_MAX;
}

int main(int argc, char** argv) {
    const char* shim_path = argc > 1 ? argv[1] : "libvkshim.so";

    BifrostInitInfo info = { sizeof(info), BIFROST_SDK_ABI_VERSION, NULL, NULL };
    BifrostHandle h = NULL;
    if (bifrost_init(&info, &h) == BIFROST_OK) {
        size_t len = 0;
        bifrost_get_report(h, NULL, &len);
        char* report = (char*)malloc(len);
        if (report && bifrost_get_report(h, report, &len) == BIFROST_OK) puts(report);
        free(report);
        bifrost_shutdown(h);
    }

    Vk vk = {0};
    vk.lib = dlopen(shim_path, RTLD_NOW | RTLD_LOCAL);
    if (!vk.lib) { fprintf(stderr, "dlopen(%s): %s\n", shim_path, dlerror()); return 1; }
    vk.gipa = (PFN_vkGetInstanceProcAddr)dlsym(vk.lib, "vkGetInstanceProcAddr");
    LOAD(&vk, VK_NULL_HANDLE, CreateInstance);
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "bifrost_triangle", 1, "bifrost", 110, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
    VkInstance inst = VK_NULL_HANDLE;
    CHECK(vk.CreateInstance(&ici, NULL, &inst));
    LOAD(&vk, inst, DestroyInstance); LOAD(&vk, inst, EnumeratePhysicalDevices);
    LOAD(&vk, inst, CreateDevice); LOAD(&vk, inst, DestroyDevice);
    LOAD(&vk, inst, GetDeviceQueue); LOAD(&vk, inst, DeviceWaitIdle);
    LOAD(&vk, inst, CreateImage); LOAD(&vk, inst, DestroyImage);
    LOAD(&vk, inst, CreateImageView); LOAD(&vk, inst, DestroyImageView);
    LOAD(&vk, inst, CreateSampler); LOAD(&vk, inst, DestroySampler);
    LOAD(&vk, inst, AllocateMemory); LOAD(&vk, inst, FreeMemory);
    LOAD(&vk, inst, BindImageMemory); LOAD(&vk, inst, BindBufferMemory);
    LOAD(&vk, inst, GetImageMemoryRequirements); LOAD(&vk, inst, GetBufferMemoryRequirements);
    LOAD(&vk, inst, CreateBuffer); LOAD(&vk, inst, DestroyBuffer);
    LOAD(&vk, inst, MapMemory); LOAD(&vk, inst, UnmapMemory);
    LOAD(&vk, inst, CreateRenderPass); LOAD(&vk, inst, DestroyRenderPass);
    LOAD(&vk, inst, CreateFramebuffer); LOAD(&vk, inst, DestroyFramebuffer);
    LOAD(&vk, inst, CreateShaderModule); LOAD(&vk, inst, DestroyShaderModule);
    LOAD(&vk, inst, CreateDescriptorSetLayout); LOAD(&vk, inst, DestroyDescriptorSetLayout);
    LOAD(&vk, inst, CreatePipelineLayout); LOAD(&vk, inst, DestroyPipelineLayout);
    LOAD(&vk, inst, CreateGraphicsPipelines); LOAD(&vk, inst, DestroyPipeline);
    LOAD(&vk, inst, CreateDescriptorPool); LOAD(&vk, inst, DestroyDescriptorPool);
    LOAD(&vk, inst, AllocateDescriptorSets); LOAD(&vk, inst, UpdateDescriptorSets);
    LOAD(&vk, inst, CreateCommandPool); LOAD(&vk, inst, DestroyCommandPool);
    LOAD(&vk, inst, AllocateCommandBuffers); LOAD(&vk, inst, BeginCommandBuffer);
    LOAD(&vk, inst, EndCommandBuffer); LOAD(&vk, inst, CmdPipelineBarrier);
    LOAD(&vk, inst, CmdCopyBufferToImage); LOAD(&vk, inst, CmdCopyImageToBuffer);
    LOAD(&vk, inst, CmdBeginRenderPass); LOAD(&vk, inst, CmdEndRenderPass);
    LOAD(&vk, inst, CmdBindPipeline); LOAD(&vk, inst, CmdBindDescriptorSets);
    LOAD(&vk, inst, CmdPushConstants); LOAD(&vk, inst, CmdSetViewport);
    LOAD(&vk, inst, CmdSetScissor); LOAD(&vk, inst, CmdDraw);
    LOAD(&vk, inst, QueueSubmit); LOAD(&vk, inst, QueueWaitIdle);
    vk.GetQueueFamilyProperties = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)vk.gipa(inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    vk.GetMemoryProperties = (PFN_vkGetPhysicalDeviceMemoryProperties)vk.gipa(inst, "vkGetPhysicalDeviceMemoryProperties");

    uint32_t pd_count = 1;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    CHECK(vk.EnumeratePhysicalDevices(inst, &pd_count, &pd));
    uint32_t qf_count = 0;
    vk.GetQueueFamilyProperties(pd, &qf_count, NULL);
    VkQueueFamilyProperties* qfs = (VkQueueFamilyProperties*)calloc(qf_count, sizeof(*qfs));
    vk.GetQueueFamilyProperties(pd, &qf_count, qfs);
    uint32_t qf = 0;
    for (uint32_t i = 0; i < qf_count; i++) if (qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { qf = i; break; }
    free(qfs);
    VkPhysicalDeviceMemoryProperties mem_props;
    vk.GetMemoryProperties(pd, &mem_props);

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, qf, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0, NULL, 0, NULL, NULL };
    VkDevice dev = VK_NULL_HANDLE;
    CHECK(vk.CreateDevice(pd, &dci, NULL, &dev));
    VkQueue queue = VK_NULL_HANDLE;
    vk.GetDeviceQueue(dev, qf, 0, &queue);

    /* 64x64 color target + 1x1 green texture + staging/readback buffers. */
    VkImageCreateInfo img_ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D,
        VK_FORMAT_R8G8B8A8_UNORM, {64, 64, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED };
    VkImage target = VK_NULL_HANDLE, tex = VK_NULL_HANDLE;
    CHECK(vk.CreateImage(dev, &img_ci, NULL, &target));
    img_ci.extent.width = img_ci.extent.height = 1;
    img_ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    CHECK(vk.CreateImage(dev, &img_ci, NULL, &tex));
    VkMemoryRequirements req;
    vk.GetImageMemoryRequirements(dev, target, &req);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size,
        find_mem(&mem_props, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    VkDeviceMemory target_mem = VK_NULL_HANDLE, tex_mem = VK_NULL_HANDLE;
    CHECK(vk.AllocateMemory(dev, &mai, NULL, &target_mem));
    CHECK(vk.BindImageMemory(dev, target, target_mem, 0));
    vk.GetImageMemoryRequirements(dev, tex, &req);
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = find_mem(&mem_props, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    CHECK(vk.AllocateMemory(dev, &mai, NULL, &tex_mem));
    CHECK(vk.BindImageMemory(dev, tex, tex_mem, 0));

    VkBufferCreateInfo buf_ci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 64 * 64 * 4,
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    VkBuffer staging = VK_NULL_HANDLE;
    CHECK(vk.CreateBuffer(dev, &buf_ci, NULL, &staging));
    vk.GetBufferMemoryRequirements(dev, staging, &req);
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = find_mem(&mem_props, req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory staging_mem = VK_NULL_HANDLE;
    CHECK(vk.AllocateMemory(dev, &mai, NULL, &staging_mem));
    CHECK(vk.BindBufferMemory(dev, staging, staging_mem, 0));
    uint32_t* pixels = NULL;
    CHECK(vk.MapMemory(dev, staging_mem, 0, 64 * 64 * 4, 0, (void**)&pixels));
    pixels[0] = 0xFF00FF00u; /* green texel, RGBA byte order in memory: G=0xFF */
    vk.UnmapMemory(dev, staging_mem);

    VkImageViewCreateInfo view_ci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, target,
        VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {0, 0, 0, 0},
        { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkImageView target_view = VK_NULL_HANDLE, tex_view = VK_NULL_HANDLE;
    CHECK(vk.CreateImageView(dev, &view_ci, NULL, &target_view));
    view_ci.image = tex;
    CHECK(vk.CreateImageView(dev, &view_ci, NULL, &tex_view));
    VkSamplerCreateInfo samp_ci = {0};
    samp_ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samp_ci.magFilter = samp_ci.minFilter = VK_FILTER_NEAREST;
    samp_ci.addressModeU = samp_ci.addressModeV = samp_ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samp_ci.maxLod = 1.0f;
    VkSampler sampler = VK_NULL_HANDLE;
    CHECK(vk.CreateSampler(dev, &samp_ci, NULL, &sampler));

    VkAttachmentDescription att = { 0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT,
        VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
        VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL };
    VkAttachmentReference att_ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub = { 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &att_ref, NULL, NULL, 0, NULL };
    VkRenderPassCreateInfo rp_ci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &att, 1, &sub, 0, NULL };
    VkRenderPass rp = VK_NULL_HANDLE;
    CHECK(vk.CreateRenderPass(dev, &rp_ci, NULL, &rp));
    VkFramebufferCreateInfo fb_ci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, rp, 1, &target_view, 64, 64, 1 };
    VkFramebuffer fb = VK_NULL_HANDLE;
    CHECK(vk.CreateFramebuffer(dev, &fb_ci, NULL, &fb));

    VkShaderModuleCreateInfo sm_ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0,
        sizeof(kBifrostSpv_swapchain_blit_vert), kBifrostSpv_swapchain_blit_vert };
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    CHECK(vk.CreateShaderModule(dev, &sm_ci, NULL, &vs));
    sm_ci.codeSize = sizeof(kBifrostSpv_swapchain_blit_frag);
    sm_ci.pCode = kBifrostSpv_swapchain_blit_frag;
    CHECK(vk.CreateShaderModule(dev, &sm_ci, NULL, &fs));

    VkDescriptorSetLayoutBinding binding = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dsl_ci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &binding };
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    CHECK(vk.CreateDescriptorSetLayout(dev, &dsl_ci, NULL, &dsl));
    VkPushConstantRange pc_range = { VK_SHADER_STAGE_VERTEX_BIT, 0, 16 };
    VkPipelineLayoutCreateInfo pl_ci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &dsl, 1, &pc_range };
    VkPipelineLayout layout = VK_NULL_HANDLE;
    CHECK(vk.CreatePipelineLayout(dev, &pl_ci, NULL, &layout));

    VkPipelineShaderStageCreateInfo stages[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", NULL },
    };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE };
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL };
    VkPipelineRasterizationStateCreateInfo rs = {0};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = {0};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba = {0};
    cba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb = {0};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1; cb.pAttachments = &cba;
    VkDynamicState dyn_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dyn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn_states };
    VkGraphicsPipelineCreateInfo pipe_ci = {0};
    pipe_ci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipe_ci.stageCount = 2; pipe_ci.pStages = stages;
    pipe_ci.pVertexInputState = &vi; pipe_ci.pInputAssemblyState = &ia;
    pipe_ci.pViewportState = &vp; pipe_ci.pRasterizationState = &rs;
    pipe_ci.pMultisampleState = &ms; pipe_ci.pColorBlendState = &cb;
    pipe_ci.pDynamicState = &dyn; pipe_ci.layout = layout;
    pipe_ci.renderPass = rp; pipe_ci.subpass = 0; pipe_ci.basePipelineIndex = -1;
    VkPipeline pipe = VK_NULL_HANDLE;
    CHECK(vk.CreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &pipe_ci, NULL, &pipe));

    VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 };
    VkDescriptorPoolCreateInfo pool_ci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 1, &pool_size };
    VkDescriptorPool pool = VK_NULL_HANDLE;
    CHECK(vk.CreateDescriptorPool(dev, &pool_ci, NULL, &pool));
    VkDescriptorSetAllocateInfo ds_ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, pool, 1, &dsl };
    VkDescriptorSet set = VK_NULL_HANDLE;
    CHECK(vk.AllocateDescriptorSets(dev, &ds_ai, &set));
    VkDescriptorImageInfo img_info = { sampler, tex_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet write = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 0, 0, 1,
        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &img_info, NULL, NULL };
    vk.UpdateDescriptorSets(dev, 1, &write, 0, NULL);

    VkCommandPoolCreateInfo cp_ci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, qf };
    VkCommandPool cmd_pool = VK_NULL_HANDLE;
    CHECK(vk.CreateCommandPool(dev, &cp_ci, NULL, &cmd_pool));
    VkCommandBufferAllocateInfo cb_ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cmd_pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    CHECK(vk.AllocateCommandBuffers(dev, &cb_ai, &cmd));
    VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, 0, NULL };
    CHECK(vk.BeginCommandBuffer(cmd, &begin));
    VkImageMemoryBarrier barriers[2] = {
        { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
          VK_QUEUE_FAMILY_IGNORED, tex, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } },
        { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
          VK_QUEUE_FAMILY_IGNORED, target, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } },
    };
    vk.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        0, 0, NULL, 0, NULL, 2, barriers);
    VkBufferImageCopy copy = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0, 0, 0}, {1, 1, 1} };
    vk.CmdCopyBufferToImage(cmd, staging, tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    VkImageMemoryBarrier tex_barrier = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, tex,
        { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    vk.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        0, 0, NULL, 0, NULL, 1, &tex_barrier);
    VkClearValue clear = { {{0.0f, 0.0f, 0.0f, 1.0f}} };
    VkRenderPassBeginInfo rp_begin = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb,
        {{0, 0}, {64, 64}}, 1, &clear };
    vk.CmdBeginRenderPass(cmd, &rp_begin, VK_SUBPASS_CONTENTS_INLINE);
    vk.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vk.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, NULL);
    float pc[4] = { 1.0f, 1.0f, 0.0f, 0.0f };
    vk.CmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 16, pc);
    VkViewport viewport = { 0, 0, 64, 64, 0.0f, 1.0f };
    VkRect2D scissor = { {0, 0}, {64, 64} };
    vk.CmdSetViewport(cmd, 0, 1, &viewport);
    vk.CmdSetScissor(cmd, 0, 1, &scissor);
    vk.CmdDraw(cmd, 3, 1, 0, 0);
    vk.CmdEndRenderPass(cmd);
    VkBufferImageCopy readback = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0, 0, 0}, {64, 64, 1} };
    vk.CmdCopyImageToBuffer(cmd, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging, 1, &readback);
    CHECK(vk.EndCommandBuffer(cmd));
    VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cmd, 0, NULL };
    CHECK(vk.QueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
    CHECK(vk.QueueWaitIdle(queue));

    CHECK(vk.MapMemory(dev, staging_mem, 0, 64 * 64 * 4, 0, (void**)&pixels));
    uint32_t center = pixels[32 * 64 + 32];
    vk.UnmapMemory(dev, staging_mem);
    printf("center pixel: 0x%08x\n", center);

    vk.DestroyCommandPool(dev, cmd_pool, NULL);
    vk.DestroyDescriptorPool(dev, pool, NULL);
    vk.DestroyPipeline(dev, pipe, NULL);
    vk.DestroyPipelineLayout(dev, layout, NULL);
    vk.DestroyDescriptorSetLayout(dev, dsl, NULL);
    vk.DestroyShaderModule(dev, vs, NULL);
    vk.DestroyShaderModule(dev, fs, NULL);
    vk.DestroyFramebuffer(dev, fb, NULL);
    vk.DestroyRenderPass(dev, rp, NULL);
    vk.DestroySampler(dev, sampler, NULL);
    vk.DestroyImageView(dev, target_view, NULL);
    vk.DestroyImageView(dev, tex_view, NULL);
    vk.DestroyBuffer(dev, staging, NULL);
    vk.FreeMemory(dev, staging_mem, NULL);
    vk.DestroyImage(dev, target, NULL);
    vk.DestroyImage(dev, tex, NULL);
    vk.FreeMemory(dev, target_mem, NULL);
    vk.FreeMemory(dev, tex_mem, NULL);
    vk.DestroyDevice(dev, NULL);
    vk.DestroyInstance(inst, NULL);
    dlclose(vk.lib);
    return center == 0xFF00FF00u ? 0 : 1;
}
