#include <liquidblur/BlurSDK.h>

// The app owns the VkInstance, VkDevice and compute queue. The device must be
// created with VkApplicationInfo::apiVersion >= VK_API_VERSION_1_1.

bool createBlur(liquidblur::BlurSDK& blur,
                VkPhysicalDevice physicalDevice,
                VkDevice device,
                VkQueue computeQueue,
                uint32_t computeQueueFamily) {
    using namespace liquidblur;

    const DeviceSupport support = BlurSDK::queryDeviceSupport(physicalDevice);
    if (!support.supported) {
        // support.reason explains the missing Vulkan 1.1 requirement.
        return false;
    }

    Config config;
    config.maxMipLevels = 0;        // 0 = full chain, max 16
    config.blurRadiusPx = 18.0f;    // approximate source-pixel radius
    config.mipBlendSigma = 1.0f;    // 1.0 = sigma = radius / 2^level
    config.preserveAlpha = true;

    const VulkanContext context{physicalDevice, device, computeQueue, computeQueueFamily};
    const Status status = blur.initialize(config, context);
    return status == Status::Ok;
}

void recordBlurFrame(liquidblur::BlurSDK& blur,
                     VkCommandBuffer commandBuffer,
                     VkImageView liveInputView,
                     VkImageView overlayView,
                     uint32_t width,
                     uint32_t height,
                     uint32_t frameSlot) {
    using namespace liquidblur;

    VulkanInput input{};
    input.imageView = liveInputView;
    input.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    input.width = width;
    input.height = height;
    input.overlayImageView = overlayView; // VK_NULL_HANDLE disables the overlay
    input.overlayLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    input.overlayRect[0] = 0.05f; // normalized, origin at top-left
    input.overlayRect[1] = 0.05f;
    input.overlayRect[2] = 0.90f;
    input.overlayRect[3] = 0.90f;
    input.overlayOpacity = 0.18f;

    const Status status = blur.record(commandBuffer, input, frameSlot);
    if (status != Status::Ok) return;

    // Sample output.imageView with a descriptor in output.layout (GENERAL) on the
    // same compute queue. Do not transition the image unless you transition it
    // back to GENERAL before the next record().
    const VulkanOutput output = blur.output();
    (void)output;
}
