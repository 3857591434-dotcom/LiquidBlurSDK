#pragma once

// LiquidBlurSDK 0.3.0
// Vulkan-only real-time mip-pyramid Gaussian blur with Catmull-Rom reconstruction.
// Minimum requirement: Vulkan 1.1. The application owns the VkInstance, VkDevice,
// compute queue and command buffers; this SDK owns only its internal images and
// pipelines.

#include <vulkan/vulkan.h>

#if !defined(VK_VERSION_1_1)
#error "LiquidBlurSDK requires Vulkan 1.1 (or newer) headers."
#endif

#include <cstdint>
#include <memory>

#if defined(_WIN32)
#  if defined(LIQUIDBLUR_BUILD_SHARED)
#    define LIQUIDBLUR_API __declspec(dllexport)
#  else
#    define LIQUIDBLUR_API
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define LIQUIDBLUR_API __attribute__((visibility("default")))
#else
#  define LIQUIDBLUR_API
#endif

namespace liquidblur {

enum class Status : uint8_t {
    Ok = 0,
    NotInitialized,
    InvalidArgument,
    Unsupported,
    BackendUnavailable,
    ShaderError,
    GpuError,
    Busy
};

struct Config {
    // Maximum pyramid levels, including level 0. 0 means the full chain.
    // The SDK accepts 1..16 (kMaxMipLevels); higher values are rejected.
    uint32_t maxMipLevels = 0;
    // Approximate blur radius in source pixels.
    float blurRadiusPx = 16.0f;
    // Gaussian sigma multiplier at the selected pyramid level. 1.0 gives
    // sigma = blurRadiusPx / 2^level, matching a full-resolution Gaussian.
    float mipBlendSigma = 1.0f;
    // Output dimensions. 0 means the corresponding input dimension.
    uint32_t outputWidth = 0;
    uint32_t outputHeight = 0;
    // Preserve source alpha in the output. false forces opaque output.
    bool preserveAlpha = true;
};

struct VulkanContext {
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    // Queue used by record(). Must belong to computeQueueFamilyIndex.
    VkQueue computeQueue = VK_NULL_HANDLE;
    uint32_t computeQueueFamilyIndex = 0;
};

struct VulkanInput {
    VkImageView imageView = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    uint32_t width = 0;
    uint32_t height = 0;
    // Optional overlay composited into the source before pyramid generation.
    VkImageView overlayImageView = VK_NULL_HANDLE;
    VkImageLayout overlayLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    // Normalized rect, origin at the TOP-LEFT, matching Vulkan texture coordinates.
    // Values in [0,1] for a rect inside the source; outside values are clipped.
    float overlayRect[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    float overlayOpacity = 1.0f;
};

struct VulkanOutput {
    VkImage image = VK_NULL_HANDLE;
    VkImageView imageView = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    // VK_IMAGE_LAYOUT_GENERAL when returned by output(); sample it with a GENERAL
    // descriptor. A later transition for sampling is allowed: record() re-acquires
    // the image from UNDEFINED and re-establishes GENERAL on the next frame.
    VkImageLayout layout = VK_IMAGE_LAYOUT_GENERAL;
    uint32_t width = 0;
    uint32_t height = 0;
};

struct DeviceSupport {
    bool supported = false;
    uint32_t apiVersion = 0;
    uint32_t maxImageDimension2D = 0;
    uint32_t maxMipLevels = 0;
    uint32_t computeQueueFamilyCount = 0;
    // Human-readable reason when supported == false. Fixed storage keeps the
    // public ABI free of STL objects across shared-library boundaries.
    char reason[256] = {};
};

class LIQUIDBLUR_API BlurSDK final {
public:
    static constexpr uint32_t kMinimumApiVersion = VK_API_VERSION_1_1;
    static constexpr uint32_t kMaxMipLevels = 16;
    static constexpr uint32_t kFrameSlotCount = 3;

    BlurSDK();
    ~BlurSDK();
    BlurSDK(BlurSDK&&) noexcept;
    BlurSDK& operator=(BlurSDK&&) noexcept;
    BlurSDK(const BlurSDK&) = delete;
    BlurSDK& operator=(const BlurSDK&) = delete;

    // Checks a physical device against the Vulkan 1.1 baseline and the format /
    // limit requirements of this SDK. Call this before creating a VkDevice.
    static DeviceSupport queryDeviceSupport(VkPhysicalDevice physicalDevice);

    // The application must create its VkInstance and VkDevice with
    // VkApplicationInfo::apiVersion >= VK_API_VERSION_1_1. The context is borrowed;
    // the SDK does not destroy the device or queue. Requires a valid handle.
    Status initialize(const Config& config, const VulkanContext& context);

    // Records the whole blur into commandBuffer. No submit, no wait, no readback.
    // frameSlot is 0..2: do not reuse a slot until the fence of its previous
    // submission has signalled. If dimensions change, or if the radius crosses
    // a mip boundary (which recreates internal level-sized images), all previous
    // work that used the old images must have completed first.
    Status record(VkCommandBuffer commandBuffer, const VulkanInput& input, uint32_t frameSlot = 0);

    VulkanOutput output() const;

    // Radius / sigma can be changed without rebuilding pipelines.
    Status setBlur(float radiusPx, float blendSigma);

    // Destroys all GPU objects. Requires the device to be idle w.r.t. this SDK.
    // The BlurSDK can be initialized again afterwards.
    void reset();

    const char* lastError() const;
    uint32_t mipLevelCount() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

LIQUIDBLUR_API const char* statusString(Status status);

} // namespace liquidblur
