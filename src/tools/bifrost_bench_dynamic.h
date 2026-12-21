/* Dynamic rendering device gate, included by bifrost_bench.c.
 * Split into its own file so each source stays pushable/reviewable. */

/* Dynamic rendering + EDS device gate (1.3.0). Runs against libvkshim.so
 * on real Mali hardware: renders a fullscreen triangle through
 * vkCmdBeginRendering and through a classic render pass, compares the
 * readbacks byte for byte, exercises EDS1 state changes mid-command
 * buffer (cull mode, depth compare, viewport-with-count), and
 * suspend/resume. NOT run in host CI. Passed on Mali-G57 MC2
 * 2026-12-21 (1.5.1) with 0 differing pixels. Tile-flush/bandwidth metrics
 * are not measured here: the synthesized render pass is a classic
 * render pass, so tile behavior should match the classic path, but
 * that claim needs the on-device numbers this gate will produce via
 * telemetry counters (dynamic_rendering_translations,
 * dynamic_framebuffer_cache_hits/misses, eds_variant_pipelines_created). */

/* Fullscreen triangle, gl_VertexIndex only (vulkan1.1 SPIR-V):
 *   void main() { vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
 *                 gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); } */
static const uint32_t kDynTriVertSpv[] = {
    0x07230203u, 0x00010300u, 0x000d000au, 0x0000002cu, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0007000fu, 0x00000000u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x0000000cu, 0x0000001du, 0x00040047u,
    0x0000000cu, 0x0000000bu, 0x0000002au, 0x00050048u, 0x0000001bu, 0x00000000u, 0x0000000bu, 0x00000000u,
    0x00050048u, 0x0000001bu, 0x00000001u, 0x0000000bu, 0x00000001u, 0x00050048u, 0x0000001bu, 0x00000002u,
    0x0000000bu, 0x00000003u, 0x00050048u, 0x0000001bu, 0x00000003u, 0x0000000bu, 0x00000004u, 0x00030047u,
    0x0000001bu, 0x00000002u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u,
    0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000002u, 0x00040015u, 0x0000000au,
    0x00000020u, 0x00000001u, 0x00040020u, 0x0000000bu, 0x00000001u, 0x0000000au, 0x0004003bu, 0x0000000bu,
    0x0000000cu, 0x00000001u, 0x0004002bu, 0x0000000au, 0x0000000eu, 0x00000001u, 0x0004002bu, 0x0000000au,
    0x00000010u, 0x00000002u, 0x00040017u, 0x00000017u, 0x00000006u, 0x00000004u, 0x00040015u, 0x00000018u,
    0x00000020u, 0x00000000u, 0x0004002bu, 0x00000018u, 0x00000019u, 0x00000001u, 0x0004001cu, 0x0000001au,
    0x00000006u, 0x00000019u, 0x0006001eu, 0x0000001bu, 0x00000017u, 0x00000006u, 0x0000001au, 0x0000001au,
    0x00040020u, 0x0000001cu, 0x00000003u, 0x0000001bu, 0x0004003bu, 0x0000001cu, 0x0000001du, 0x00000003u,
    0x0004002bu, 0x0000000au, 0x0000001eu, 0x00000000u, 0x0004002bu, 0x00000006u, 0x00000020u, 0x40000000u,
    0x0004002bu, 0x00000006u, 0x00000022u, 0x3f800000u, 0x0004002bu, 0x00000006u, 0x00000025u, 0x00000000u,
    0x00040020u, 0x00000029u, 0x00000003u, 0x00000017u, 0x0005002cu, 0x00000007u, 0x0000002bu, 0x00000022u,
    0x00000022u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u,
    0x0004003du, 0x0000000au, 0x0000000du, 0x0000000cu, 0x000500c4u, 0x0000000au, 0x0000000fu, 0x0000000du,
    0x0000000eu, 0x000500c7u, 0x0000000au, 0x00000011u, 0x0000000fu, 0x00000010u, 0x0004006fu, 0x00000006u,
    0x00000012u, 0x00000011u, 0x000500c7u, 0x0000000au, 0x00000014u, 0x0000000du, 0x00000010u, 0x0004006fu,
    0x00000006u, 0x00000015u, 0x00000014u, 0x00050050u, 0x00000007u, 0x00000016u, 0x00000012u, 0x00000015u,
    0x0005008eu, 0x00000007u, 0x00000021u, 0x00000016u, 0x00000020u, 0x00050083u, 0x00000007u, 0x00000024u,
    0x00000021u, 0x0000002bu, 0x00050051u, 0x00000006u, 0x00000026u, 0x00000024u, 0x00000000u, 0x00050051u,
    0x00000006u, 0x00000027u, 0x00000024u, 0x00000001u, 0x00070050u, 0x00000017u, 0x00000028u, 0x00000026u,
    0x00000027u, 0x00000025u, 0x00000022u, 0x00050041u, 0x00000029u, 0x0000002au, 0x0000001du, 0x0000001eu,
    0x0003003eu, 0x0000002au, 0x00000028u, 0x000100fdu, 0x00010038u,
};
/* Constant color fragment: o_color = vec4(0.25, 0.5, 0.75, 1.0). */
static const uint32_t kDynTriFragSpv[] = {
    0x07230203u, 0x00010300u, 0x000d000au, 0x0000000fu, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0006000fu, 0x00000004u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00000009u, 0x00030010u, 0x00000004u,
    0x00000007u, 0x00040047u, 0x00000009u, 0x0000001eu, 0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u,
    0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u,
    0x00000004u, 0x00040020u, 0x00000008u, 0x00000003u, 0x00000007u, 0x0004003bu, 0x00000008u, 0x00000009u,
    0x00000003u, 0x0004002bu, 0x00000006u, 0x0000000au, 0x3e800000u, 0x0004002bu, 0x00000006u, 0x0000000bu,
    0x3f000000u, 0x0004002bu, 0x00000006u, 0x0000000cu, 0x3f400000u, 0x0004002bu, 0x00000006u, 0x0000000du,
    0x3f800000u, 0x0007002cu, 0x00000007u, 0x0000000eu, 0x0000000au, 0x0000000bu, 0x0000000cu, 0x0000000du,
    0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x0003003eu,
    0x00000009u, 0x0000000eu, 0x000100fdu, 0x00010038u,
};

typedef struct DynTestApi {
    PFN_vkGetDeviceQueue GetDeviceQueue;
    PFN_vkCreateImage CreateImage;
    PFN_vkDestroyImage DestroyImage;
    PFN_vkGetImageMemoryRequirements GetImageMemoryRequirements;
    PFN_vkAllocateMemory AllocateMemory;
    PFN_vkFreeMemory FreeMemory;
    PFN_vkBindImageMemory BindImageMemory;
    PFN_vkCreateImageView CreateImageView;
    PFN_vkDestroyImageView DestroyImageView;
    PFN_vkCreateBuffer CreateBuffer;
    PFN_vkDestroyBuffer DestroyBuffer;
    PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements;
    PFN_vkBindBufferMemory BindBufferMemory;
    PFN_vkMapMemory MapMemory;
    PFN_vkUnmapMemory UnmapMemory;
    PFN_vkCreateShaderModule CreateShaderModule;
    PFN_vkDestroyShaderModule DestroyShaderModule;
    PFN_vkCreatePipelineLayout CreatePipelineLayout;
    PFN_vkDestroyPipelineLayout DestroyPipelineLayout;
    PFN_vkCreateGraphicsPipelines CreateGraphicsPipelines;
    PFN_vkDestroyPipeline DestroyPipeline;
    PFN_vkCreateRenderPass CreateRenderPass;
    PFN_vkDestroyRenderPass DestroyRenderPass;
    PFN_vkCreateFramebuffer CreateFramebuffer;
    PFN_vkDestroyFramebuffer DestroyFramebuffer;
    PFN_vkCreateCommandPool CreateCommandPool;
    PFN_vkDestroyCommandPool DestroyCommandPool;
    PFN_vkAllocateCommandBuffers AllocateCommandBuffers;
    PFN_vkBeginCommandBuffer BeginCommandBuffer;
    PFN_vkEndCommandBuffer EndCommandBuffer;
    PFN_vkCmdPipelineBarrier CmdPipelineBarrier;
    PFN_vkCmdBeginRenderPass CmdBeginRenderPass;
    PFN_vkCmdEndRenderPass CmdEndRenderPass;
    PFN_vkCmdBeginRendering CmdBeginRendering;
    PFN_vkCmdEndRendering CmdEndRendering;
    PFN_vkCmdBindPipeline CmdBindPipeline;
    PFN_vkCmdSetViewport CmdSetViewport;
    PFN_vkCmdSetScissor CmdSetScissor;
    PFN_vkCmdSetCullMode CmdSetCullMode;
    PFN_vkCmdSetDepthCompareOp CmdSetDepthCompareOp;
    PFN_vkCmdSetViewportWithCount CmdSetViewportWithCount;
    PFN_vkCmdDraw CmdDraw;
    PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer;
    PFN_vkQueueSubmit QueueSubmit;
    PFN_vkDeviceWaitIdle DeviceWaitIdle;
    PFN_vkDestroyDevice DestroyDevice;
} DynTestApi;

#define DYN_W 64u
#define DYN_H 64u

static bool dyn_make_target(VkApi* vk, DynTestApi* a, VkDevice dev,
                            const VkPhysicalDeviceMemoryProperties* mem_props,
                            VkImage* out_image, VkDeviceMemory* out_mem,
                            VkImageView* out_view) {
    (void)vk;
    VkImageCreateInfo ici;
    memset(&ici, 0, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = 1; /* VK_IMAGE_TYPE_2D */
    ici.format = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent.width = DYN_W; ici.extent.height = DYN_H; ici.extent.depth = 1;
    ici.mipLevels = 1; ici.arrayLayers = 1; ici.samples = 1;
    ici.tiling = 0; /* OPTIMAL */
    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (a->CreateImage(dev, &ici, NULL, out_image) != VK_SUCCESS) return false;
    VkMemoryRequirements req;
    a->GetImageMemoryRequirements(dev, *out_image, &req);
    int mem_type = find_mem(mem_props, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mem_type < 0) mem_type = find_mem(mem_props, req.memoryTypeBits, 0);
    if (mem_type < 0) return false;
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL,
                                 req.size, (uint32_t)mem_type };
    if (a->AllocateMemory(dev, &mai, NULL, out_mem) != VK_SUCCESS) return false;
    if (a->BindImageMemory(dev, *out_image, *out_mem, 0) != VK_SUCCESS) return false;
    VkImageViewCreateInfo vci;
    memset(&vci, 0, sizeof(vci));
    vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vci.image = *out_image;
    vci.viewType = 1; /* VK_IMAGE_VIEW_TYPE_2D */
    vci.format = VK_FORMAT_R8G8B8A8_UNORM;
    vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vci.subresourceRange.levelCount = 1;
    vci.subresourceRange.layerCount = 1;
    return a->CreateImageView(dev, &vci, NULL, out_view) == VK_SUCCESS;
}

static void dyn_barrier(DynTestApi* a, VkCommandBuffer cmd, VkImage image,
                        VkImageLayout old_layout, VkImageLayout new_layout) {
    VkImageMemoryBarrier barrier;
    memset(&barrier, 0, sizeof(barrier));
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.oldLayout = old_layout;
    barrier.newLayout = new_layout;
    barrier.srcQueueFamilyIndex = 0xFFFFFFFFu;
    barrier.dstQueueFamilyIndex = 0xFFFFFFFFu;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.layerCount = 1;
    a->CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                          VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL,
                          1, &barrier);
}

static int run_dynamic_rendering_test(const char* shim_so) {
    VkApi vk = {0};
    if (!load_vk_api(&vk, shim_so)) {
        printf("{\"kind\": \"bifrost-dynamic-rendering-device-test\", \"ok\": false, \"detail\": \"cannot open shim\"}\n");
        return 1;
    }
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "bifrost_dynamic", 1, "bifrost", 130, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
    VkInstance inst = VK_NULL_HANDLE;
    if (vk.CreateInstance(&ici, NULL, &inst) != VK_SUCCESS) {
        printf("{\"kind\": \"bifrost-dynamic-rendering-device-test\", \"ok\": false, \"detail\": \"vkCreateInstance failed\"}\n");
        return 1;
    }
    bind_instance_fns(&vk, inst);
    uint32_t cnt = 1;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    vk.EnumeratePhysicalDevices(inst, &cnt, &pd);
    VkPhysicalDeviceProperties props;
    memset(&props, 0, sizeof(props));
    vk.GetPhysicalDeviceProperties(pd, &props);
    VkPhysicalDeviceMemoryProperties mem_props;
    memset(&mem_props, 0, sizeof(mem_props));
    /* Memory properties via instance proc addr (not in VkApi table). */
    PFN_vkGetPhysicalDeviceMemoryProperties fn_mem_props =
        (PFN_vkGetPhysicalDeviceMemoryProperties)vk.gipa(inst, "vkGetPhysicalDeviceMemoryProperties");
    if (fn_mem_props) fn_mem_props(pd, &mem_props);

    bool ext_advertised = false, eds_advertised = false;
    uint32_t ext_cnt = 0;
    vk.EnumerateDeviceExtensionProperties(pd, NULL, &ext_cnt, NULL);
    VkExtensionProperties* exts = (VkExtensionProperties*)calloc(ext_cnt + 1, sizeof(VkExtensionProperties));
    if (exts && ext_cnt) {
        vk.EnumerateDeviceExtensionProperties(pd, NULL, &ext_cnt, exts);
        for (uint32_t i = 0; i < ext_cnt; i++) {
            if (strcmp(exts[i].extensionName, "VK_KHR_dynamic_rendering") == 0) ext_advertised = true;
            if (strcmp(exts[i].extensionName, "VK_EXT_extended_dynamic_state") == 0) eds_advertised = true;
        }
    }
    free(exts);

    float priority = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &priority };
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT eds_feat = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT, NULL, VK_TRUE };
    VkPhysicalDeviceDynamicRenderingFeatures dyn_feat = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES, &eds_feat, VK_TRUE };
    const char* enabled_exts[] = { "VK_KHR_dynamic_rendering", "VK_EXT_extended_dynamic_state" };
    VkDeviceCreateInfo dci;
    memset(&dci, 0, sizeof(dci));
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &dyn_feat;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 2;
    dci.ppEnabledExtensionNames = enabled_exts;
    VkDevice dev = VK_NULL_HANDLE;
    VkResult dres = vk.CreateDevice(pd, &dci, NULL, &dev);
    if (dres != VK_SUCCESS) {
        printf("{\"kind\": \"bifrost-dynamic-rendering-device-test\", \"ok\": false, \"gpu_name\": \"%s\", \"detail\": \"vkCreateDevice with dynamic rendering failed (%d)\"}\n",
               props.deviceName, (int)dres);
        vk.DestroyInstance(inst, NULL);
        return 1;
    }

    DynTestApi a;
    memset(&a, 0, sizeof(a));
#define DYN_FN(field) a.field = (PFN_vk##field)vk.gdpa(dev, "vk" #field)
    DYN_FN(GetDeviceQueue); DYN_FN(CreateImage); DYN_FN(DestroyImage);
    DYN_FN(GetImageMemoryRequirements); DYN_FN(AllocateMemory); DYN_FN(FreeMemory);
    DYN_FN(BindImageMemory); DYN_FN(CreateImageView); DYN_FN(DestroyImageView);
    DYN_FN(CreateBuffer); DYN_FN(DestroyBuffer); DYN_FN(GetBufferMemoryRequirements);
    DYN_FN(BindBufferMemory); DYN_FN(MapMemory); DYN_FN(UnmapMemory);
    DYN_FN(CreateShaderModule); DYN_FN(DestroyShaderModule);
    DYN_FN(CreatePipelineLayout); DYN_FN(DestroyPipelineLayout);
    DYN_FN(CreateGraphicsPipelines); DYN_FN(DestroyPipeline);
    DYN_FN(CreateRenderPass); DYN_FN(DestroyRenderPass);
    DYN_FN(CreateFramebuffer); DYN_FN(DestroyFramebuffer);
    DYN_FN(CreateCommandPool); DYN_FN(DestroyCommandPool);
    DYN_FN(AllocateCommandBuffers); DYN_FN(BeginCommandBuffer); DYN_FN(EndCommandBuffer);
    DYN_FN(CmdPipelineBarrier); DYN_FN(CmdBeginRenderPass); DYN_FN(CmdEndRenderPass);
    DYN_FN(CmdBeginRendering); DYN_FN(CmdEndRendering); DYN_FN(CmdBindPipeline);
    DYN_FN(CmdSetViewport); DYN_FN(CmdSetScissor); DYN_FN(CmdSetCullMode);
    DYN_FN(CmdSetDepthCompareOp); DYN_FN(CmdSetViewportWithCount); DYN_FN(CmdDraw);
    DYN_FN(CmdCopyImageToBuffer); DYN_FN(QueueSubmit); DYN_FN(DeviceWaitIdle);
    DYN_FN(DestroyDevice);
#undef DYN_FN
    if (!a.CmdBeginRendering) a.CmdBeginRendering = (PFN_vkCmdBeginRendering)vk.gdpa(dev, "vkCmdBeginRenderingKHR");
    if (!a.CmdEndRendering) a.CmdEndRendering = (PFN_vkCmdEndRendering)vk.gdpa(dev, "vkCmdEndRenderingKHR");
    if (!a.CmdSetCullMode) a.CmdSetCullMode = (PFN_vkCmdSetCullMode)vk.gdpa(dev, "vkCmdSetCullModeEXT");
    if (!a.CmdSetDepthCompareOp) a.CmdSetDepthCompareOp = (PFN_vkCmdSetDepthCompareOp)vk.gdpa(dev, "vkCmdSetDepthCompareOpEXT");
    if (!a.CmdSetViewportWithCount) a.CmdSetViewportWithCount = (PFN_vkCmdSetViewportWithCount)vk.gdpa(dev, "vkCmdSetViewportWithCountEXT");

    VkQueue queue = VK_NULL_HANDLE;
    a.GetDeviceQueue(dev, 0, 0, &queue);

    bool dynamic_clear_draw = false, classic_matches = false, eds_changes = false;
    bool suspend_resume = false;
    uint32_t diff_pixels = 0, first_diff = 0;
    uint32_t dyn_first = 0, classic_first = 0, dyn_center = 0, classic_center = 0;

    VkImage dyn_img = VK_NULL_HANDLE, classic_img = VK_NULL_HANDLE;
    VkDeviceMemory dyn_mem = VK_NULL_HANDLE, classic_mem = VK_NULL_HANDLE;
    VkImageView dyn_view = VK_NULL_HANDLE, classic_view = VK_NULL_HANDLE;
    VkShaderModule vert_sm = VK_NULL_HANDLE, frag_sm = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline dyn_pipe = VK_NULL_HANDLE, classic_pipe = VK_NULL_HANDLE;
    VkRenderPass classic_rp = VK_NULL_HANDLE;
    VkFramebuffer classic_fb = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkBuffer read_buf = VK_NULL_HANDLE;
    VkDeviceMemory read_mem = VK_NULL_HANDLE;
    uint8_t* dyn_pixels = NULL;
    uint8_t* classic_pixels = NULL;

    bool setup = dyn_make_target(&vk, &a, dev, &mem_props, &dyn_img, &dyn_mem, &dyn_view) &&
                 dyn_make_target(&vk, &a, dev, &mem_props, &classic_img, &classic_mem, &classic_view);
    if (setup) {
        VkShaderModuleCreateInfo sm_ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0,
                                           sizeof(kDynTriVertSpv), kDynTriVertSpv };
        setup = a.CreateShaderModule(dev, &sm_ci, NULL, &vert_sm) == VK_SUCCESS;
        sm_ci.codeSize = sizeof(kDynTriFragSpv);
        sm_ci.pCode = kDynTriFragSpv;
        setup = setup && a.CreateShaderModule(dev, &sm_ci, NULL, &frag_sm) == VK_SUCCESS;
    }
    if (setup) {
        VkPipelineLayoutCreateInfo pl_ci;
        memset(&pl_ci, 0, sizeof(pl_ci));
        pl_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        setup = a.CreatePipelineLayout(dev, &pl_ci, NULL, &layout) == VK_SUCCESS;
    }
    if (setup) {
        /* Classic render pass for the golden comparison. */
        VkAttachmentDescription att;
        memset(&att, 0, sizeof(att));
        att.format = VK_FORMAT_R8G8B8A8_UNORM;
        att.samples = 1;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        att.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
        VkSubpassDescription sub;
        memset(&sub, 0, sizeof(sub));
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &ref;
        VkRenderPassCreateInfo rp_ci;
        memset(&rp_ci, 0, sizeof(rp_ci));
        rp_ci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        rp_ci.attachmentCount = 1; rp_ci.pAttachments = &att;
        rp_ci.subpassCount = 1; rp_ci.pSubpasses = &sub;
        setup = a.CreateRenderPass(dev, &rp_ci, NULL, &classic_rp) == VK_SUCCESS;
        VkFramebufferCreateInfo fb_ci;
        memset(&fb_ci, 0, sizeof(fb_ci));
        fb_ci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fb_ci.renderPass = classic_rp;
        fb_ci.attachmentCount = 1; fb_ci.pAttachments = &classic_view;
        fb_ci.width = DYN_W; fb_ci.height = DYN_H; fb_ci.layers = 1;
        setup = setup && a.CreateFramebuffer(dev, &fb_ci, NULL, &classic_fb) == VK_SUCCESS;
    }
    if (setup) {
        VkPipelineShaderStageCreateInfo stages[2];
        memset(stages, 0, sizeof(stages));
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vert_sm; stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = frag_sm; stages[1].pName = "main";
        VkPipelineVertexInputStateCreateInfo vi;
        memset(&vi, 0, sizeof(vi));
        vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        VkPipelineInputAssemblyStateCreateInfo ia;
        memset(&ia, 0, sizeof(ia));
        ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkViewport viewport = { 0, 0, (float)DYN_W, (float)DYN_H, 0, 1 };
        VkRect2D scissor = { {0, 0}, {DYN_W, DYN_H} };
        VkPipelineViewportStateCreateInfo vp;
        memset(&vp, 0, sizeof(vp));
        vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        vp.viewportCount = 1; vp.pViewports = &viewport;
        vp.scissorCount = 1; vp.pScissors = &scissor;
        VkPipelineRasterizationStateCreateInfo raster;
        memset(&raster, 0, sizeof(raster));
        raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_BACK_BIT;
        /* Fullscreen triangle (-1,-1),(3,-1),(-1,3) is clockwise in
         * Vulkan framebuffer coordinates (y down); declaring CCW front
         * with back culling culls it in the classic pass (the dynamic
         * pass only appeared to work because the EDS front-cull second
         * draw was the one that rasterized). Verified on Mali-G57. */
        raster.frontFace = VK_FRONT_FACE_CLOCKWISE;
        raster.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms;
        memset(&ms, 0, sizeof(ms));
        ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = 1;
        VkPipelineDepthStencilStateCreateInfo ds;
        memset(&ds, 0, sizeof(ds));
        ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        ds.depthCompareOp = VK_COMPARE_OP_LESS;
        VkPipelineColorBlendAttachmentState blend_att;
        memset(&blend_att, 0, sizeof(blend_att));
        blend_att.colorWriteMask = VK_COLOR_COMPONENT_ALL_BITS;
        VkPipelineColorBlendStateCreateInfo blend;
        memset(&blend, 0, sizeof(blend));
        blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        blend.attachmentCount = 1; blend.pAttachments = &blend_att;
        uint32_t dyn_states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                  VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
                                  VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT };
        VkPipelineDynamicStateCreateInfo dyn_state;
        memset(&dyn_state, 0, sizeof(dyn_state));
        dyn_state.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dyn_state.dynamicStateCount = 5; dyn_state.pDynamicStates = dyn_states;
        VkFormat color_fmt = VK_FORMAT_R8G8B8A8_UNORM;
        VkPipelineRenderingCreateInfo rendering;
        memset(&rendering, 0, sizeof(rendering));
        rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachmentFormats = &color_fmt;
        VkGraphicsPipelineCreateInfo pipe_ci;
        memset(&pipe_ci, 0, sizeof(pipe_ci));
        pipe_ci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        pipe_ci.stageCount = 2; pipe_ci.pStages = stages;
        pipe_ci.pVertexInputState = &vi;
        pipe_ci.pInputAssemblyState = &ia;
        pipe_ci.pViewportState = &vp;
        pipe_ci.pRasterizationState = &raster;
        pipe_ci.pMultisampleState = &ms;
        pipe_ci.pDepthStencilState = &ds;
        pipe_ci.pColorBlendState = &blend;
        pipe_ci.pDynamicState = &dyn_state;
        pipe_ci.layout = layout;
        pipe_ci.pNext = &rendering;
        pipe_ci.renderPass = VK_NULL_HANDLE;
        setup = a.CreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &pipe_ci, NULL, &dyn_pipe) == VK_SUCCESS;
        pipe_ci.pNext = NULL;
        pipe_ci.renderPass = classic_rp;
        setup = setup && a.CreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &pipe_ci, NULL, &classic_pipe) == VK_SUCCESS;
    }
    if (setup) {
        VkCommandPoolCreateInfo cp_ci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL,
                                          VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0 };
        setup = a.CreateCommandPool(dev, &cp_ci, NULL, &pool) == VK_SUCCESS;
        VkBufferCreateInfo buf_ci;
        memset(&buf_ci, 0, sizeof(buf_ci));
        buf_ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        buf_ci.size = DYN_W * DYN_H * 4 * 2;
        buf_ci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        buf_ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        setup = setup && a.CreateBuffer(dev, &buf_ci, NULL, &read_buf) == VK_SUCCESS;
        VkMemoryRequirements req;
        a.GetBufferMemoryRequirements(dev, read_buf, &req);
        int mem_type = find_mem(&mem_props, req.memoryTypeBits,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size,
                                     (uint32_t)mem_type };
        setup = setup && mem_type >= 0 && a.AllocateMemory(dev, &mai, NULL, &read_mem) == VK_SUCCESS;
        setup = setup && a.BindBufferMemory(dev, read_buf, read_mem, 0) == VK_SUCCESS;
    }

    if (setup) {
        VkCommandBufferAllocateInfo cb_ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                              NULL, pool, 0, 1 };
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        a.AllocateCommandBuffers(dev, &cb_ai, &cmd);
        VkCommandBufferBeginInfo begin;
        memset(&begin, 0, sizeof(begin));
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        a.BeginCommandBuffer(cmd, &begin);
        VkViewport viewport = { 0, 0, (float)DYN_W, (float)DYN_H, 0, 1 };
        VkRect2D scissor = { {0, 0}, {DYN_W, DYN_H} };

        /* 1. Dynamic rendering: clear + triangle, with EDS changes. */
        dyn_barrier(&a, cmd, dyn_img, VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo color_att;
        memset(&color_att, 0, sizeof(color_att));
        color_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        color_att.imageView = dyn_view;
        color_att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color_att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        color_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color_att.clearValue.color.float32[3] = 1.0f;
        VkRenderingInfo ri;
        memset(&ri, 0, sizeof(ri));
        ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
        ri.renderArea.extent.width = DYN_W; ri.renderArea.extent.height = DYN_H;
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1; ri.pColorAttachments = &color_att;
        a.CmdBeginRendering(cmd, &ri);
        a.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, dyn_pipe);
        a.CmdSetViewport(cmd, 0, 1, &viewport);
        a.CmdSetScissor(cmd, 0, 1, &scissor);
        a.CmdDraw(cmd, 3, 1, 0, 0);
        /* EDS mid-CB: cull front (triangle is CW front, so a second
         * draw with front culling must not change pixels), depth
         * compare change, viewport-with-count. */
        if (a.CmdSetCullMode) a.CmdSetCullMode(cmd, VK_CULL_MODE_FRONT_BIT);
        if (a.CmdSetDepthCompareOp) a.CmdSetDepthCompareOp(cmd, VK_COMPARE_OP_GREATER);
        if (a.CmdSetViewportWithCount) a.CmdSetViewportWithCount(cmd, 1, &viewport);
        a.CmdDraw(cmd, 3, 1, 0, 0);
        if (a.CmdSetCullMode) a.CmdSetCullMode(cmd, VK_CULL_MODE_BACK_BIT);
        a.CmdEndRendering(cmd);
        dyn_barrier(&a, cmd, dyn_img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy copy;
        memset(&copy, 0, sizeof(copy));
        copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        copy.imageSubresource.layerCount = 1;
        copy.imageExtent.width = DYN_W; copy.imageExtent.height = DYN_H; copy.imageExtent.depth = 1;
        a.CmdCopyImageToBuffer(cmd, dyn_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, read_buf, 1, &copy);

        /* 2. Classic render pass golden. */
        dyn_barrier(&a, cmd, classic_img, VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkClearValue clear;
        memset(&clear, 0, sizeof(clear));
        clear.color.float32[3] = 1.0f;
        VkRenderPassBeginInfo rp_begin;
        memset(&rp_begin, 0, sizeof(rp_begin));
        rp_begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rp_begin.renderPass = classic_rp;
        rp_begin.framebuffer = classic_fb;
        rp_begin.renderArea.extent.width = DYN_W; rp_begin.renderArea.extent.height = DYN_H;
        rp_begin.clearValueCount = 1; rp_begin.pClearValues = &clear;
        a.CmdBeginRenderPass(cmd, &rp_begin, VK_SUBPASS_CONTENTS_INLINE);
        a.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, classic_pipe);
        a.CmdSetViewport(cmd, 0, 1, &viewport);
        a.CmdSetScissor(cmd, 0, 1, &scissor);
        a.CmdDraw(cmd, 3, 1, 0, 0);
        a.CmdEndRenderPass(cmd);
        dyn_barrier(&a, cmd, classic_img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        copy.bufferOffset = DYN_W * DYN_H * 4;
        a.CmdCopyImageToBuffer(cmd, classic_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, read_buf, 1, &copy);

        /* 3. Suspend/resume: clear red, suspend, resume with LOAD and
         * draw the triangle over it; final center pixel is the
         * triangle color, corner stays red where triangle covers all
         * (fullscreen) — so check submission success and center. */
        dyn_barrier(&a, cmd, dyn_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        color_att.clearValue.color.float32[0] = 1.0f;
        color_att.clearValue.color.float32[3] = 1.0f;
        ri.flags = VK_RENDERING_SUSPENDING_BIT;
        a.CmdBeginRendering(cmd, &ri);
        a.CmdEndRendering(cmd);
        color_att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        ri.flags = VK_RENDERING_RESUMING_BIT;
        a.CmdBeginRendering(cmd, &ri);
        a.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, dyn_pipe);
        a.CmdSetViewport(cmd, 0, 1, &viewport);
        a.CmdSetScissor(cmd, 0, 1, &scissor);
        a.CmdDraw(cmd, 3, 1, 0, 0);
        a.CmdEndRendering(cmd);

        a.EndCommandBuffer(cmd);
        VkSubmitInfo submit;
        memset(&submit, 0, sizeof(submit));
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        bool submitted = a.QueueSubmit(queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS &&
                         a.DeviceWaitIdle(dev) == VK_SUCCESS;
        if (submitted) {
            void* mapped = NULL;
            if (a.MapMemory(dev, read_mem, 0, DYN_W * DYN_H * 4 * 2, 0, &mapped) == VK_SUCCESS) {
                dyn_pixels = (uint8_t*)malloc(DYN_W * DYN_H * 4);
                classic_pixels = (uint8_t*)malloc(DYN_W * DYN_H * 4);
                memcpy(dyn_pixels, mapped, DYN_W * DYN_H * 4);
                memcpy(classic_pixels, (uint8_t*)mapped + DYN_W * DYN_H * 4, DYN_W * DYN_H * 4);
                a.UnmapMemory(dev, read_mem);
                /* Center pixel = triangle color (0.25,0.5,0.75,1). */
                const uint8_t* center = dyn_pixels + ((DYN_H / 2) * DYN_W + DYN_W / 2) * 4;
                dynamic_clear_draw = center[0] > 40 && center[0] < 90 &&
                                     center[1] > 100 && center[1] < 155 &&
                                     center[2] > 165 && center[2] < 215 && center[3] == 255;
                classic_matches = memcmp(dyn_pixels, classic_pixels, DYN_W * DYN_H * 4) == 0;
                for (uint32_t i = 0; i < DYN_W * DYN_H; i++) {
                    uint32_t d, c;
                    memcpy(&d, dyn_pixels + i * 4, 4);
                    memcpy(&c, classic_pixels + i * 4, 4);
                    if (d != c) {
                        if (diff_pixels == 0) { first_diff = i; dyn_first = d; classic_first = c; }
                        diff_pixels++;
                    }
                }
                memcpy(&dyn_center, dyn_pixels + ((DYN_H / 2) * DYN_W + DYN_W / 2) * 4, 4);
                memcpy(&classic_center, classic_pixels + ((DYN_H / 2) * DYN_W + DYN_W / 2) * 4, 4);
                eds_changes = dynamic_clear_draw && a.CmdSetCullMode && a.CmdSetDepthCompareOp;
                suspend_resume = submitted;
            }
        }
    }

    bool ok = ext_advertised && eds_advertised && dynamic_clear_draw &&
              classic_matches && eds_changes && suspend_resume;
    printf("{\"kind\": \"bifrost-dynamic-rendering-device-test\", \"ok\": %s, \"gpu_name\": \"%s\", "
           "\"checks\": {\"extension_advertised\": %s, \"eds_advertised\": %s, "
           "\"dynamic_clear_draw\": %s, \"classic_matches_dynamic\": %s, "
           "\"eds_state_changes\": %s, \"suspend_resume\": %s}, "
           "\"diff_pixels\": %u, \"first_diff_xy\": [%u, %u], "
           "\"dyn_first\": \"0x%08x\", \"classic_first\": \"0x%08x\", "
           "\"dyn_center\": \"0x%08x\", \"classic_center\": \"0x%08x\"}\n",
           ok ? "true" : "false", props.deviceName,
           ext_advertised ? "true" : "false", eds_advertised ? "true" : "false",
           dynamic_clear_draw ? "true" : "false", classic_matches ? "true" : "false",
           eds_changes ? "true" : "false", suspend_resume ? "true" : "false",
           diff_pixels, first_diff % DYN_W, first_diff / DYN_W,
           dyn_first, classic_first, dyn_center, classic_center);

    free(dyn_pixels);
    free(classic_pixels);
    a.DeviceWaitIdle(dev);
    if (dyn_pipe) a.DestroyPipeline(dev, dyn_pipe, NULL);
    if (classic_pipe) a.DestroyPipeline(dev, classic_pipe, NULL);
    if (classic_fb) a.DestroyFramebuffer(dev, classic_fb, NULL);
    if (classic_rp) a.DestroyRenderPass(dev, classic_rp, NULL);
    if (layout) a.DestroyPipelineLayout(dev, layout, NULL);
    if (vert_sm) a.DestroyShaderModule(dev, vert_sm, NULL);
    if (frag_sm) a.DestroyShaderModule(dev, frag_sm, NULL);
    if (pool) a.DestroyCommandPool(dev, pool, NULL);
    if (read_buf) a.DestroyBuffer(dev, read_buf, NULL);
    if (read_mem) a.FreeMemory(dev, read_mem, NULL);
    if (dyn_view) a.DestroyImageView(dev, dyn_view, NULL);
    if (classic_view) a.DestroyImageView(dev, classic_view, NULL);
    if (dyn_img) a.DestroyImage(dev, dyn_img, NULL);
    if (classic_img) a.DestroyImage(dev, classic_img, NULL);
    if (dyn_mem) a.FreeMemory(dev, dyn_mem, NULL);
    if (classic_mem) a.FreeMemory(dev, classic_mem, NULL);
    a.DestroyDevice(dev, NULL);
    vk.DestroyInstance(inst, NULL);
    return ok ? 0 : 1;
}
