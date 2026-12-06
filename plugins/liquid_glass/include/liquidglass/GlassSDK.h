#pragma once

// Liquid Glass On Vulcan — LiquidBlurSDK optional plugin, 0.1.0
// Vulkan 1.1 compute glass compositor.
//
// The plugin takes an already blurred image (typically liquidblur::BlurSDK::output())
// and composites a rounded-rectangle glass panel over it: refraction, chromatic
// dispersion, edge highlight and tint. The application owns the VkInstance,
// VkDevice and queue; the plugin owns only its sampler, pipeline, descriptor sets
// and the output image.

#include <vulkan/vulkan.h>

#if !defined(VK_VERSION_1_1)
#error "Liquid Glass On Vulcan requires Vulkan 1.1 (or newer) headers."
#endif

#include <cstdint>
#include <memory>

#if defined(_WIN32)
#  if defined(LIQUIDGLASS_BUILD_SHARED)
#    define LIQUIDGLASS_API __declspec(dllexport)
#  else
#    define LIQUIDGLASS_API
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define LIQUIDGLASS_API __attribute__((visibility("default")))
#else
#  define LIQUIDGLASS_API
#endif

namespace liquidglass {

enum class Status : uint8_t {
    Ok = 0,
    NotInitialized,
    InvalidArgument,
    Unsupported,
    ShaderError,
    GpuError
};

struct Config {
    // Output / compositing resolution in pixels. Must be non-zero.
    uint32_t outputWidth = 0;
    uint32_t outputHeight = 0;
};

struct VulkanContext {
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue computeQueue = VK_NULL_HANDLE;
    uint32_t computeQueueFamilyIndex = 0;
};

struct VulkanInput {
    // Blurred background. It should be sampled by the shader at the output pixel
    // coordinate, so normally it has the same dimensions as the output.
    VkImageView imageView = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_GENERAL;
    uint32_t width = 0;
    uint32_t height = 0;
};

struct Panel {
    // Panel rectangle in output pixels, origin at the TOP-LEFT.
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;

    // Corner radius in pixels, clamped to half of the smaller side.
    float cornerRadius = 32.0f;
    // Thickness of the refractive rim in pixels. Inside this rim the background
    // is bent; the flat centre is sampled straight.
    float refractionHeight = 48.0f;
    // Maximum displacement in pixels at the outer edge of the rim.
    float refractionAmount = 24.0f;
    // 0 = pure radial gradient, 1 = strongly pulled toward the panel centre.
    float depth = 0.5f;
    // Chromatic dispersion strength. > 0.5 enables the 7-tap RGB split path.
    float dispersion = 1.0f;
    // Texture LOD used to fetch the blurred background. Usually 0.
    float lod = 0.0f;
    // White tint mixed into the glass (0..1).
    float tint = 0.07f;
    // Rim highlight strength.
    float edgeHighlight = 0.16f;
    // Optional soft drop shadow outside the panel, in pixels.
    float shadowRadius = 28.0f;
    // Drop shadow darkening strength (0..1).
    float shadowStrength = 0.35f;
};

struct VulkanOutput {
    VkImage image = VK_NULL_HANDLE;
    VkImageView imageView = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    // After record() the image is in GENERAL and is ready to be copied or
    // sampled. It has TRANSFER_SRC and SAMPLED usage.
    VkImageLayout layout = VK_IMAGE_LAYOUT_GENERAL;
    uint32_t width = 0;
    uint32_t height = 0;
};

struct DeviceSupport {
    bool supported = false;
    uint32_t apiVersion = 0;
    uint32_t maxImageDimension2D = 0;
    uint32_t computeQueueFamilyCount = 0;
    char reason[256] = {};
};

class LIQUIDGLASS_API GlassSDK final {
public:
    static constexpr uint32_t kMinimumApiVersion = VK_API_VERSION_1_1;
    static constexpr uint32_t kFrameSlotCount = 3;
    static constexpr uint32_t kPushConstantBytes = 96;

    GlassSDK();
    ~GlassSDK();
    GlassSDK(GlassSDK&&) noexcept;
    GlassSDK& operator=(GlassSDK&&) noexcept;
    GlassSDK(const GlassSDK&) = delete;
    GlassSDK& operator=(const GlassSDK&) = delete;

    static DeviceSupport queryDeviceSupport(VkPhysicalDevice physicalDevice);

    Status initialize(const Config& config, const VulkanContext& context);

    // Composites one glass panel over input into the plugin's output image.
    // Records only; no submit or wait. frameSlot is 0..2; do not reuse a slot
    // until its previous submission has completed.
    Status record(VkCommandBuffer commandBuffer, const VulkanInput& input,
                  const Panel& panel, uint32_t frameSlot = 0);

    VulkanOutput output() const;

    void reset();

    const char* lastError() const;
    uint32_t outputWidth() const;
    uint32_t outputHeight() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

LIQUIDGLASS_API const char* statusString(Status status);

} // namespace liquidglass
