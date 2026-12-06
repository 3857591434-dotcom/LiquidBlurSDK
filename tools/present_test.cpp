// Headless validation for the fullscreen graphics pass used by the Android
// LiquidGlassOnVulcan renderer. It does not test a swapchain or SurfaceView;
// it tests the same render-pass/pipeline/descriptor/fragment-shader shape on
// a plain RGBA8 color attachment.
//
// Build: see tools/build_present_test.sh
#include <vulkan/vulkan.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define CHECK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { \
    std::fprintf(stderr, "FAILED %s: %d\n", #x, (int)r_); std::exit(1); } } while (0)

static uint32_t findMemoryType(VkPhysicalDevice phys, uint32_t bits, VkMemoryPropertyFlags props) {
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(phys, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & props) == props) return i;
    }
    std::fprintf(stderr, "no memory type\n");
    std::exit(1);
}

static void imageBarrier(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect,
                         VkImageLayout oldLayout, VkImageLayout newLayout,
                         VkAccessFlags srcAccess, VkAccessFlags dstAccess,
                         VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = oldLayout; b.newLayout = newLayout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image; b.subresourceRange = {aspect, 0, 1, 0, 1};
    b.srcAccessMask = srcAccess; b.dstAccessMask = dstAccess;
    vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

int main(int argc, char** argv) {
    const char* vertPath = argc > 1 ? argv[1] : "/tmp/present_test/fullscreen.vert.spv";
    const char* fragPath = argc > 2 ? argv[2] : "/tmp/present_test/fullscreen.frag.spv";
    const uint32_t S = 256;

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "present-test"; app.apiVersion = VK_API_VERSION_1_1;
    const char* layers[] = {"VK_LAYER_KHRONOS_validation"};
    const char* exts[] = {"VK_EXT_debug_utils"};
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app; ici.enabledLayerCount = 1; ici.ppEnabledLayerNames = layers;
    ici.enabledExtensionCount = 1; ici.ppEnabledExtensionNames = exts;
    VkInstance instance; CHECK(vkCreateInstance(&ici, nullptr, &instance));

    uint32_t count = 0; CHECK(vkEnumeratePhysicalDevices(instance, &count, nullptr));
    std::vector<VkPhysicalDevice> phys(count); CHECK(vkEnumeratePhysicalDevices(instance, &count, phys.data()));
    VkPhysicalDevice chosen = VK_NULL_HANDLE; uint32_t family = 0;
    for (auto p : phys) {
        uint32_t fc = 0; vkGetPhysicalDeviceQueueFamilyProperties(p, &fc, nullptr);
        std::vector<VkQueueFamilyProperties> f(fc); vkGetPhysicalDeviceQueueFamilyProperties(p, &fc, f.data());
        for (uint32_t i = 0; i < fc; ++i) if (f[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            chosen = p; family = i; break;
        }
        if (chosen) break;
    }
    if (!chosen) { std::fprintf(stderr, "no graphics device\n"); return 1; }

    float prio = 1.0f; VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = family; qci.queueCount = 1; qci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci;
    VkDevice device; CHECK(vkCreateDevice(chosen, &dci, nullptr, &device));
    VkQueue queue; vkGetDeviceQueue(device, family, 0, &queue);
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; pci.queueFamilyIndex = family;
    VkCommandPool pool; CHECK(vkCreateCommandPool(device, &pci, nullptr, &pool));

    // Color attachment.
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D; ci.format = VK_FORMAT_R8G8B8A8_UNORM;
    ci.extent = {S, S, 1}; ci.mipLevels = 1; ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage color; CHECK(vkCreateImage(device, &ci, nullptr, &color));
    VkMemoryRequirements mr{}; vkGetImageMemoryRequirements(device, color, &mr);
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = mr.size; mai.memoryTypeIndex = findMemoryType(chosen, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory colorMem; CHECK(vkAllocateMemory(device, &mai, nullptr, &colorMem));
    CHECK(vkBindImageMemory(device, color, colorMem, 0));
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = color; vci.viewType = VK_IMAGE_VIEW_TYPE_2D; vci.format = ci.format;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView colorView; CHECK(vkCreateImageView(device, &vci, nullptr, &colorView));

    // Sampled source with a solid color.
    VkImageCreateInfo srcCi = ci;
    srcCi.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImage src; CHECK(vkCreateImage(device, &srcCi, nullptr, &src));
    VkMemoryRequirements smr{}; vkGetImageMemoryRequirements(device, src, &smr);
    mai.allocationSize = smr.size; mai.memoryTypeIndex = findMemoryType(chosen, smr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory srcMem; CHECK(vkAllocateMemory(device, &mai, nullptr, &srcMem));
    CHECK(vkBindImageMemory(device, src, srcMem, 0));
    VkImageViewCreateInfo svci = vci; svci.image = src; VkImageView srcView; CHECK(vkCreateImageView(device, &svci, nullptr, &srcView));

    const uint32_t bytes = S * S * 4;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = bytes; bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer staging; CHECK(vkCreateBuffer(device, &bci, nullptr, &staging));
    VkMemoryRequirements bmr{}; vkGetBufferMemoryRequirements(device, staging, &bmr);
    mai.allocationSize = bmr.size; mai.memoryTypeIndex = findMemoryType(chosen, bmr.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory stagingMem; CHECK(vkAllocateMemory(device, &mai, nullptr, &stagingMem));
    CHECK(vkBindBufferMemory(device, staging, stagingMem, 0));
    void* mapped = nullptr; CHECK(vkMapMemory(device, stagingMem, 0, bytes, 0, &mapped));
    uint32_t* px = static_cast<uint32_t*>(mapped);
    for (uint32_t i = 0; i < S * S; ++i) px[i] = 0xFFFF0000u; // RGBA red
    vkUnmapMemory(device, stagingMem);

    VkCommandBufferAllocateInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cbi.commandPool = pool; cbi.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cbi.commandBufferCount = 1;
    VkCommandBuffer cmd; CHECK(vkAllocateCommandBuffers(device, &cbi, &cmd));
    VkCommandBufferBeginInfo cbb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    cbb.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; CHECK(vkBeginCommandBuffer(cmd, &cbb));

    // Upload source.
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {S, S, 1};
    imageBarrier(cmd, src, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                 VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    vkCmdCopyBufferToImage(cmd, staging, src, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    imageBarrier(cmd, src, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                 VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    CHECK(vkEndCommandBuffer(cmd));
    VkSubmitInfo sub{VK_STRUCTURE_TYPE_SUBMIT_INFO}; sub.commandBufferCount = 1; sub.pCommandBuffers = &cmd;
    CHECK(vkQueueSubmit(queue, 1, &sub, VK_NULL_HANDLE)); CHECK(vkQueueWaitIdle(queue));

    // Render pass: clear, load, store, final TRANSFER_SRC.
    VkAttachmentDescription att{};
    att.format = VK_FORMAT_R8G8B8A8_UNORM; att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED; att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp{}; sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = 1; sp.pColorAttachments = &ref;
    VkRenderPassCreateInfo rci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rci.attachmentCount = 1; rci.pAttachments = &att; rci.subpassCount = 1; rci.pSubpasses = &sp;
    VkRenderPass pass; CHECK(vkCreateRenderPass(device, &rci, nullptr, &pass));
    VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fci.renderPass = pass; fci.attachmentCount = 1; fci.pAttachments = &colorView;
    fci.width = S; fci.height = S; fci.layers = 1;
    VkFramebuffer fb; CHECK(vkCreateFramebuffer(device, &fci, nullptr, &fb));

    // Descriptor set.
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = VK_FILTER_LINEAR; sci.minFilter = VK_FILTER_LINEAR;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.maxLod = 1.0f;
    VkSampler sampler; CHECK(vkCreateSampler(device, &sci, nullptr, &sampler));
    VkDescriptorSetLayoutBinding bind{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, &sampler};
    VkDescriptorSetLayoutCreateInfo dlci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dlci.bindingCount = 1; dlci.pBindings = &bind;
    VkDescriptorSetLayout dsl; CHECK(vkCreateDescriptorSetLayout(device, &dlci, nullptr, &dsl));
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
    VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpci.maxSets = 1; dpci.poolSizeCount = 1; dpci.pPoolSizes = &ps;
    VkDescriptorPool dp; CHECK(vkCreateDescriptorPool(device, &dpci, nullptr, &dp));
    VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dsai.descriptorPool = dp; dsai.descriptorSetCount = 1; dsai.pSetLayouts = &dsl;
    VkDescriptorSet ds; CHECK(vkAllocateDescriptorSets(device, &dsai, &ds));
    VkDescriptorImageInfo dii{sampler, srcView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = ds; write.dstBinding = 0; write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; write.pImageInfo = &dii;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);

    // Shaders.
    std::vector<VkShaderModule> modules;
    auto load = [&](const char* path, VkShaderStageFlagBits stage) {
        FILE* f = std::fopen(path, "rb");
        if (!f) { std::fprintf(stderr, "open %s failed\n", path); std::exit(1); }
        std::fseek(f, 0, SEEK_END); long n = std::ftell(f); std::fseek(f, 0, SEEK_SET);
        std::vector<unsigned char> code((size_t)n); std::fread(code.data(), 1, code.size(), f); std::fclose(f);
        VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        smci.codeSize = code.size(); smci.pCode = reinterpret_cast<const uint32_t*>(code.data());
        VkShaderModule mod; CHECK(vkCreateShaderModule(device, &smci, nullptr, &mod));
        modules.push_back(mod);
        VkPipelineShaderStageCreateInfo si{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        si.stage = stage; si.module = mod; si.pName = "main";
        return si;
    };
    VkPipelineShaderStageCreateInfo stages[2] = {load(vertPath, VK_SHADER_STAGE_VERTEX_BIT),
                                                  load(fragPath, VK_SHADER_STAGE_FRAGMENT_BIT)};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport vp{0, 0, (float)S, (float)S, 0, 1}; VkRect2D sc{{0, 0}, {S, S}};
    VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = 1; vps.pViewports = &vp; vps.scissorCount = 1; vps.pScissors = &sc;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba{}; cba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1; cb.pAttachments = &cba;
    VkPipelineLayoutCreateInfo plc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plc.setLayoutCount = 1; plc.pSetLayouts = &dsl;
    VkPipelineLayout layout; CHECK(vkCreatePipelineLayout(device, &plc, nullptr, &layout));
    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.stageCount = 2; gp.pStages = stages; gp.pVertexInputState = &vi; gp.pInputAssemblyState = &ia;
    gp.pViewportState = &vps; gp.pRasterizationState = &rs; gp.pMultisampleState = &ms;
    gp.pColorBlendState = &cb; gp.layout = layout; gp.renderPass = pass; gp.subpass = 0;
    VkPipeline pipeline; CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gp, nullptr, &pipeline));

    // Draw into the color image.
    CHECK(vkResetCommandBuffer(cmd, 0)); CHECK(vkBeginCommandBuffer(cmd, &cbb));
    VkClearValue clear{}; clear.color = {{0, 0, 1, 1}};
    VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rp.renderPass = pass; rp.framebuffer = fb; rp.renderArea = {{0, 0}, {S, S}};
    rp.clearValueCount = 1; rp.pClearValues = &clear;
    vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &ds, 0, nullptr);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);
    imageBarrier(cmd, color, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                 VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                 VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy read{};
    read.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    read.imageExtent = {S, S, 1};
    vkCmdCopyImageToBuffer(cmd, color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging, 1, &read);
    CHECK(vkEndCommandBuffer(cmd));
    CHECK(vkQueueSubmit(queue, 1, &sub, VK_NULL_HANDLE)); CHECK(vkQueueWaitIdle(queue));

    CHECK(vkMapMemory(device, stagingMem, 0, bytes, 0, &mapped));
    px = static_cast<uint32_t*>(mapped);
    uint32_t center = px[(S / 2) * S + S / 2];
    std::printf("center pixel = 0x%08x\n", center);
    const bool ok = (center & 0x00FFFFFFu) == 0x00FF0000u; // red, alpha may be FF
    vkUnmapMemory(device, stagingMem);

    vkDestroyPipeline(device, pipeline, nullptr);
    for (VkShaderModule module : modules) vkDestroyShaderModule(device, module, nullptr);
    vkDestroyPipelineLayout(device, layout, nullptr);
    vkDestroyDescriptorPool(device, dp, nullptr);
    vkDestroyDescriptorSetLayout(device, dsl, nullptr);
    vkDestroySampler(device, sampler, nullptr);
    vkDestroyFramebuffer(device, fb, nullptr);
    vkDestroyRenderPass(device, pass, nullptr);
    vkDestroyImageView(device, srcView, nullptr);
    vkDestroyImage(device, src, nullptr);
    vkFreeMemory(device, srcMem, nullptr);
    vkDestroyImageView(device, colorView, nullptr);
    vkDestroyImage(device, color, nullptr);
    vkFreeMemory(device, colorMem, nullptr);
    vkDestroyBuffer(device, staging, nullptr);
    vkFreeMemory(device, stagingMem, nullptr);
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    std::printf(ok ? "PASS\n" : "FAIL: unexpected center pixel\n");
    return ok ? 0 : 1;
}
