#include "liquidglass/GlassSDK.h"

#include "glass_spv.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace liquidglass {
namespace {

constexpr uint32_t kFrameSlots = GlassSDK::kFrameSlotCount;

// Must match shaders/glass.comp push_constant block.
struct GlassPushConstants {
    float panel[4];
    float p0[4];
    float p1[4];
    float p2[4];
    float outputSize[4];
    float inputSize[4];
};
static_assert(sizeof(GlassPushConstants) == 96, "glass.comp push constants must be 96 bytes.");

void setReason(DeviceSupport& support, const std::string& message) {
    std::snprintf(support.reason, sizeof(support.reason), "%s", message.c_str());
}

VkShaderModule createShaderModule(VkDevice device, const uint32_t* code, uint32_t codeSize) {
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = codeSize;
    info.pCode = code;
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device, &info, nullptr, &module) != VK_SUCCESS) return VK_NULL_HANDLE;
    return module;
}

} // namespace

const char* statusString(Status status) {
    switch (status) {
        case Status::Ok: return "Ok";
        case Status::NotInitialized: return "NotInitialized";
        case Status::InvalidArgument: return "InvalidArgument";
        case Status::Unsupported: return "Unsupported";
        case Status::ShaderError: return "ShaderError";
        case Status::GpuError: return "GpuError";
        default: return "Unknown";
    }
}

class GlassSDK::Impl {
public:
    Impl() = default;
    ~Impl() { reset(); }

    DeviceSupport querySupport(VkPhysicalDevice physical) const {
        DeviceSupport support{};
        if (!physical) {
            setReason(support, "VkPhysicalDevice is VK_NULL_HANDLE.");
            return support;
        }
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(physical, &properties);
        support.apiVersion = properties.apiVersion;
        support.maxImageDimension2D = properties.limits.maxImageDimension2D;

        if (properties.apiVersion < VK_API_VERSION_1_1) {
            setReason(support, "Vulkan 1.1 is required; device reports " +
                                   std::to_string(VK_VERSION_MAJOR(properties.apiVersion)) + "." +
                                   std::to_string(VK_VERSION_MINOR(properties.apiVersion)) + ".");
            return support;
        }
        if (properties.limits.maxPushConstantsSize < GlassSDK::kPushConstantBytes) {
            setReason(support, "maxPushConstantsSize is smaller than 96 bytes.");
            return support;
        }

        uint32_t familyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &familyCount, families.data());
        for (uint32_t i = 0; i < familyCount; ++i) {
            if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) ++support.computeQueueFamilyCount;
        }
        if (support.computeQueueFamilyCount == 0) {
            setReason(support, "No compute queue family.");
            return support;
        }

        VkFormatProperties format{};
        vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &format);
        if ((format.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) == 0) {
            setReason(support, "VK_FORMAT_R8G8B8A8_UNORM does not support storage images.");
            return support;
        }

        support.supported = true;
        return support;
    }

    Status initialize(const Config& config, const VulkanContext& context) {
        reset();
        error_.clear();
        if (!context.physicalDevice || !context.device || !context.computeQueue) {
            setError("VulkanContext has a null physical device, device or queue.");
            return Status::InvalidArgument;
        }
        if (config.outputWidth == 0 || config.outputHeight == 0) {
            setError("Config::outputWidth and outputHeight must be non-zero.");
            return Status::InvalidArgument;
        }

        DeviceSupport support = querySupport(context.physicalDevice);
        if (!support.supported) {
            setError(support.reason);
            return Status::Unsupported;
        }
        if (config.outputWidth > support.maxImageDimension2D ||
            config.outputHeight > support.maxImageDimension2D) {
            setError("Output dimensions exceed maxImageDimension2D.");
            return Status::Unsupported;
        }
        // A VkQueue cannot be introspected: verify that the supplied family index
        // actually exists and exposes compute, mirroring BlurSDK's validation.
        uint32_t familyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(context.physicalDevice, &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(context.physicalDevice, &familyCount, families.data());
        if (context.computeQueueFamilyIndex >= familyCount ||
            (families[context.computeQueueFamilyIndex].queueFlags & VK_QUEUE_COMPUTE_BIT) == 0) {
            setError("computeQueueFamilyIndex does not refer to a queue family with VK_QUEUE_COMPUTE_BIT.");
            return Status::InvalidArgument;
        }

        physical_ = context.physicalDevice;
        device_ = context.device;
        queue_ = context.computeQueue;
        queueFamily_ = context.computeQueueFamilyIndex;
        width_ = config.outputWidth;
        height_ = config.outputHeight;

        if (!createSampler()) return fail(Status::GpuError, "vkCreateSampler failed.");
        if (!createDescriptorLayout()) return fail(Status::GpuError, "vkCreateDescriptorSetLayout failed.");
        if (!createPipelineLayout()) return fail(Status::GpuError, "vkCreatePipelineLayout failed.");
        if (!createPipeline()) return fail(Status::ShaderError, "vkCreateComputePipelines failed.");
        if (!createOutputImage()) return fail(Status::GpuError, "Could not create the glass output image.");
        if (!createDescriptors()) return fail(Status::GpuError, "Could not create glass descriptor sets.");

        initialized_ = true;
        return Status::Ok;
    }

    Status record(VkCommandBuffer commandBuffer, const VulkanInput& input, const Panel& panel,
                  uint32_t frameSlot) {
        if (!initialized_) {
            setError("GlassSDK is not initialized.");
            return Status::NotInitialized;
        }
        if (!commandBuffer || !input.imageView || input.width == 0 || input.height == 0) {
            setError("record() requires a command buffer and a non-empty input image.");
            return Status::InvalidArgument;
        }
        if (input.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
            input.layout != VK_IMAGE_LAYOUT_GENERAL) {
            setError("Input image must already be in SHADER_READ_ONLY_OPTIMAL or GENERAL layout.");
            return Status::InvalidArgument;
        }
        if (frameSlot >= kFrameSlots) {
            setError("frameSlot must be 0..2.");
            return Status::InvalidArgument;
        }
        if (!(panel.width > 0.0f) || !(panel.height > 0.0f)) {
            setError("Panel::width and height must be positive.");
            return Status::InvalidArgument;
        }
        if (!std::isfinite(panel.x) || !std::isfinite(panel.y) ||
            !std::isfinite(panel.width) || !std::isfinite(panel.height) ||
            !std::isfinite(panel.cornerRadius) || !std::isfinite(panel.refractionHeight) ||
            !std::isfinite(panel.refractionAmount) || !std::isfinite(panel.dispersion) ||
            !std::isfinite(panel.tint) || !std::isfinite(panel.edgeHighlight) ||
            !std::isfinite(panel.shadowRadius) || !std::isfinite(panel.shadowStrength)) {
            setError("Panel parameters must be finite numbers.");
            return Status::InvalidArgument;
        }

        VkDescriptorImageInfo sourceInfo{};
        sourceInfo.sampler = sampler_;
        sourceInfo.imageView = input.imageView;
        sourceInfo.imageLayout = input.layout;
        VkDescriptorImageInfo destinationInfo{};
        destinationInfo.imageView = outputView_;
        destinationInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

        VkWriteDescriptorSet writes[2]{};
        writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[0].dstSet = sets_[frameSlot];
        writes[0].dstBinding = 0;
        writes[0].dstArrayElement = 0;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[0].descriptorCount = 1;
        writes[0].pImageInfo = &sourceInfo;
        writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[1].dstSet = sets_[frameSlot];
        writes[1].dstBinding = 1;
        writes[1].dstArrayElement = 0;
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[1].descriptorCount = 1;
        writes[1].pImageInfo = &destinationInfo;
        vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);

        VkImageMemoryBarrier outputBarrier{};
        outputBarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        outputBarrier.srcAccessMask = 0;
        outputBarrier.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        outputBarrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        outputBarrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        outputBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        outputBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        outputBarrier.image = outputImage_;
        outputBarrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr,
                             1, &outputBarrier);

        VkMemoryBarrier memoryBarrier{};
        memoryBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        memoryBarrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
        memoryBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &memoryBarrier,
                             0, nullptr, 0, nullptr);

        GlassPushConstants push{};
        push.panel[0] = panel.x;
        push.panel[1] = panel.y;
        push.panel[2] = panel.width;
        push.panel[3] = panel.height;
        push.p0[0] = panel.cornerRadius;
        push.p0[1] = panel.refractionHeight;
        push.p0[2] = panel.refractionAmount;
        push.p0[3] = panel.depth;
        push.p1[0] = panel.dispersion;
        push.p1[1] = panel.lod;
        push.p1[2] = panel.tint;
        push.p1[3] = panel.edgeHighlight;
        push.p2[0] = panel.shadowRadius;
        push.p2[1] = panel.shadowStrength;
        push.p2[2] = 0.0f;
        push.p2[3] = 0.0f;
        push.outputSize[0] = static_cast<float>(width_);
        push.outputSize[1] = static_cast<float>(height_);
        push.inputSize[0] = static_cast<float>(input.width);
        push.inputSize[1] = static_cast<float>(input.height);

        vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout_, 0, 1,
                                &sets_[frameSlot], 0, nullptr);
        vkCmdPushConstants(commandBuffer, pipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                           sizeof(push), &push);
        vkCmdDispatch(commandBuffer, (width_ + 7u) / 8u, (height_ + 7u) / 8u, 1);

        VkImageMemoryBarrier ready{};
        ready.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        ready.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        ready.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        ready.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        ready.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        ready.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ready.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ready.image = outputImage_;
        ready.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr,
                             1, &ready);
        return Status::Ok;
    }

    VulkanOutput output() const {
        VulkanOutput result{};
        if (!initialized_) return result;
        result.image = outputImage_;
        result.imageView = outputView_;
        result.format = VK_FORMAT_R8G8B8A8_UNORM;
        result.layout = VK_IMAGE_LAYOUT_GENERAL;
        result.width = width_;
        result.height = height_;
        return result;
    }

    void reset() {
        if (device_) {
            for (VkDescriptorSet& set : sets_) set = VK_NULL_HANDLE;
            if (descriptorPool_) vkDestroyDescriptorPool(device_, descriptorPool_, nullptr);
            if (pipeline_) vkDestroyPipeline(device_, pipeline_, nullptr);
            if (pipelineLayout_) vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
            if (setLayout_) vkDestroyDescriptorSetLayout(device_, setLayout_, nullptr);
            if (sampler_) vkDestroySampler(device_, sampler_, nullptr);
            if (outputView_) vkDestroyImageView(device_, outputView_, nullptr);
            if (outputImage_) vkDestroyImage(device_, outputImage_, nullptr);
            if (outputMemory_) vkFreeMemory(device_, outputMemory_, nullptr);
        }
        outputImage_ = VK_NULL_HANDLE;
        outputView_ = VK_NULL_HANDLE;
        outputMemory_ = VK_NULL_HANDLE;
        descriptorPool_ = VK_NULL_HANDLE;
        pipeline_ = VK_NULL_HANDLE;
        pipelineLayout_ = VK_NULL_HANDLE;
        setLayout_ = VK_NULL_HANDLE;
        sampler_ = VK_NULL_HANDLE;
        physical_ = VK_NULL_HANDLE;
        device_ = VK_NULL_HANDLE;
        queue_ = VK_NULL_HANDLE;
        width_ = height_ = 0;
        initialized_ = false;
        error_.clear();
    }

    const char* lastError() const { return error_.c_str(); }
    uint32_t outputWidth() const { return width_; }
    uint32_t outputHeight() const { return height_; }

private:
    Status fail(Status status, const std::string& message) {
        // reset() clears error_; capture the failure message afterwards so
        // lastError() remains useful for diagnosing initialization failures.
        reset();
        setError(message);
        return status;
    }

    void setError(const std::string& message) {
        error_ = message;
    }

    bool createSampler() {
        VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        info.magFilter = VK_FILTER_LINEAR;
        info.minFilter = VK_FILTER_LINEAR;
        info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        info.anisotropyEnable = VK_FALSE;
        info.maxAnisotropy = 1.0f;
        info.compareEnable = VK_FALSE;
        info.compareOp = VK_COMPARE_OP_NEVER;
        info.minLod = 0.0f;
        info.maxLod = 0.0f;
        info.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        info.unnormalizedCoordinates = VK_FALSE;
        return vkCreateSampler(device_, &info, nullptr, &sampler_) == VK_SUCCESS;
    }

    bool createDescriptorLayout() {
        VkDescriptorSetLayoutBinding bindings[2]{};
        bindings[0].binding = 0;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[0].descriptorCount = 1;
        bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        bindings[1].binding = 1;
        bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        bindings[1].descriptorCount = 1;
        bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        info.bindingCount = 2;
        info.pBindings = bindings;
        return vkCreateDescriptorSetLayout(device_, &info, nullptr, &setLayout_) == VK_SUCCESS;
    }

    bool createPipelineLayout() {
        VkPushConstantRange range{};
        range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        range.offset = 0;
        range.size = GlassSDK::kPushConstantBytes;
        VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        info.setLayoutCount = 1;
        info.pSetLayouts = &setLayout_;
        info.pushConstantRangeCount = 1;
        info.pPushConstantRanges = &range;
        return vkCreatePipelineLayout(device_, &info, nullptr, &pipelineLayout_) == VK_SUCCESS;
    }

    bool createPipeline() {
        VkShaderModule module = createShaderModule(device_, liquidblur::spirv::kglass,
                                                   liquidblur::spirv::kglassSize);
        if (!module) return false;
        VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        stage.module = module;
        stage.pName = "main";
        VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        info.stage = stage;
        info.layout = pipelineLayout_;
        info.basePipelineHandle = VK_NULL_HANDLE;
        info.basePipelineIndex = -1;
        const bool ok = vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr,
                                                 &pipeline_) == VK_SUCCESS;
        vkDestroyShaderModule(device_, module, nullptr);
        return ok;
    }

    uint32_t findMemoryType(uint32_t allowed, VkMemoryPropertyFlags required) const {
        VkPhysicalDeviceMemoryProperties properties{};
        vkGetPhysicalDeviceMemoryProperties(physical_, &properties);
        const VkMemoryPropertyFlags disallowed =
            VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT | VK_MEMORY_PROPERTY_PROTECTED_BIT;
        for (uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
            const VkMemoryPropertyFlags flags = properties.memoryTypes[i].propertyFlags;
            if ((allowed & (1u << i)) && (flags & required) == required && (flags & disallowed) == 0) {
                return i;
            }
        }
        return UINT32_MAX;
    }

    bool createOutputImage() {
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = VK_FORMAT_R8G8B8A8_UNORM;
        info.extent = {width_, height_, 1};
        info.mipLevels = 1;
        info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(device_, &info, nullptr, &outputImage_) != VK_SUCCESS) return false;

        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device_, outputImage_, &requirements);
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = findMemoryType(requirements.memoryTypeBits,
                                                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (allocation.memoryTypeIndex == UINT32_MAX ||
            vkAllocateMemory(device_, &allocation, nullptr, &outputMemory_) != VK_SUCCESS ||
            vkBindImageMemory(device_, outputImage_, outputMemory_, 0) != VK_SUCCESS) {
            return false;
        }

        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = outputImage_;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = VK_FORMAT_R8G8B8A8_UNORM;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        return vkCreateImageView(device_, &view, nullptr, &outputView_) == VK_SUCCESS;
    }

    bool createDescriptors() {
        VkDescriptorPoolSize sizes[2]{};
        sizes[0] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kFrameSlots};
        sizes[1] = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kFrameSlots};
        VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pool.maxSets = kFrameSlots;
        pool.poolSizeCount = 2;
        pool.pPoolSizes = sizes;
        if (vkCreateDescriptorPool(device_, &pool, nullptr, &descriptorPool_) != VK_SUCCESS) return false;

        VkDescriptorSetLayout layouts[kFrameSlots] = {setLayout_, setLayout_, setLayout_};
        VkDescriptorSetAllocateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocation.descriptorPool = descriptorPool_;
        allocation.descriptorSetCount = kFrameSlots;
        allocation.pSetLayouts = layouts;
        if (vkAllocateDescriptorSets(device_, &allocation, sets_) != VK_SUCCESS) return false;

        for (uint32_t i = 0; i < kFrameSlots; ++i) {
            VkDescriptorImageInfo destination{};
            destination.imageView = outputView_;
            destination.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = sets_[i];
            write.dstBinding = 1;
            write.dstArrayElement = 0;
            write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            write.descriptorCount = 1;
            write.pImageInfo = &destination;
            vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
        }
        return true;
    }

    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t queueFamily_ = 0;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool_ = VK_NULL_HANDLE;
    VkDescriptorSet sets_[kFrameSlots] = {};
    VkImage outputImage_ = VK_NULL_HANDLE;
    VkDeviceMemory outputMemory_ = VK_NULL_HANDLE;
    VkImageView outputView_ = VK_NULL_HANDLE;
    bool initialized_ = false;
    std::string error_;
};

GlassSDK::GlassSDK() : impl_(std::make_unique<Impl>()) {}
GlassSDK::~GlassSDK() = default;
GlassSDK::GlassSDK(GlassSDK&&) noexcept = default;
GlassSDK& GlassSDK::operator=(GlassSDK&&) noexcept = default;

DeviceSupport GlassSDK::queryDeviceSupport(VkPhysicalDevice physicalDevice) {
    return Impl().querySupport(physicalDevice);
}

Status GlassSDK::initialize(const Config& config, const VulkanContext& context) {
    return impl_->initialize(config, context);
}

Status GlassSDK::record(VkCommandBuffer commandBuffer, const VulkanInput& input,
                        const Panel& panel, uint32_t frameSlot) {
    return impl_->record(commandBuffer, input, panel, frameSlot);
}

VulkanOutput GlassSDK::output() const { return impl_->output(); }

void GlassSDK::reset() { impl_->reset(); }

const char* GlassSDK::lastError() const { return impl_->lastError(); }

uint32_t GlassSDK::outputWidth() const { return impl_->outputWidth(); }

uint32_t GlassSDK::outputHeight() const { return impl_->outputHeight(); }

} // namespace liquidglass
