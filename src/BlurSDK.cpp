#include "liquidblur/BlurSDK.h"

#include "copy_spv.h"
#include "downsample_spv.h"
#include "gaussian_spv.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

namespace liquidblur {
namespace {

constexpr uint32_t kMaxLevels = BlurSDK::kMaxMipLevels;
constexpr uint32_t kFrameSlots = BlurSDK::kFrameSlotCount;

// Must match shaders/gaussian.comp push_constant block.
struct GaussianPushConstants {
    int32_t lod;
    int32_t taps;
    int32_t direction;
    int32_t preserveAlpha;
    float sigma;
};
static_assert(sizeof(GaussianPushConstants) == 20, "gaussian.comp push constants must be 20 bytes.");

// Must match shaders/copy.comp push_constant block.
struct CopyPushConstants {
    float rect[4];
    float opacity;
    int32_t hasOverlay;
};
static_assert(sizeof(CopyPushConstants) == 24, "copy.comp push constants must be 24 bytes.");

constexpr uint32_t kMaxPushConstantBytes = 24;

void setReason(DeviceSupport& support, const std::string& message) {
    std::snprintf(support.reason, sizeof(support.reason), "%s", message.c_str());
}

std::string apiVersionToString(uint32_t version) {
    std::ostringstream ss;
    ss << VK_VERSION_MAJOR(version) << '.' << VK_VERSION_MINOR(version) << '.' << VK_VERSION_PATCH(version);
    return ss.str();
}

uint32_t fullMipChainLevels(uint32_t width, uint32_t height) {
    uint32_t dim = std::max(width, height);
    uint32_t levels = 1;
    while (dim > 1) {
        dim >>= 1;
        ++levels;
    }
    return levels;
}

struct GaussianParams {
    uint32_t level;
    int32_t taps;
    float sigma;
};

// Pick a pyramid level whose texel is small enough that a 17-tap separable
// Gaussian still looks smooth after bilinear upscaling, while keeping the
// kernel cheap. radius 4/8/12/24/40 -> level 1/2/2/3/4 on a 1600x1000 image.
GaussianParams gaussianParams(float radius, float sigmaScale, uint32_t mipLevels) {
    GaussianParams p{};
    if (!(radius > 0.0f) || mipLevels <= 1) {
        p.level = 0;
        p.sigma = 1.0f;
        p.taps = 0;
        return p;
    }
    uint32_t level = 0;
    if (radius >= 4.0f) {
        const uint32_t l = static_cast<uint32_t>(std::floor(std::log2(radius)));
        level = l > 0 ? l - 1 : 0;
    }
    level = std::min(level, mipLevels - 1);
    const float texelSize = static_cast<float>(1u << level);
    p.level = level;
    p.sigma = std::max(radius * sigmaScale / texelSize, 0.25f);
    const float kernelRadius = 3.0f * p.sigma;
    p.taps = static_cast<int32_t>(std::min(8.0f, std::max(1.0f, std::ceil(kernelRadius))));
    return p;
}

VkShaderModule createShaderModule(VkDevice device, const uint32_t* code, uint32_t byteCount) {
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = byteCount;
    info.pCode = code;
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device, &info, nullptr, &module) != VK_SUCCESS) return VK_NULL_HANDLE;
    return module;
}

} // namespace

class BlurSDK::Impl {
public:
    ~Impl() { destroy(); }

    std::string& lastErrorRef() { return error; }
    void clearError() { error.clear(); }
    uint32_t mipLevelCount() const { return pyramidImage_ ? mipLevels_ : 0; }

    Status initialize(const Config& cfg, const VulkanContext& ctx, std::string& error) {
        error.clear();
        if (initialized_) {
            error = "BlurSDK is already initialized. Call reset() before initializing again.";
            return Status::Busy;
        }
        if (!std::isfinite(cfg.blurRadiusPx) || cfg.blurRadiusPx < 0.0f ||
            !std::isfinite(cfg.mipBlendSigma) || cfg.mipBlendSigma <= 0.0f) {
            error = "Config requires a finite non-negative blurRadiusPx and a finite positive mipBlendSigma.";
            return Status::InvalidArgument;
        }
        if (cfg.maxMipLevels > kMaxLevels) {
            error = "Config.maxMipLevels must be 0 (full chain) or 1..16.";
            return Status::InvalidArgument;
        }
        if (!ctx.physicalDevice || !ctx.device || !ctx.computeQueue) {
            error = "VulkanContext requires physicalDevice, device and computeQueue.";
            return Status::BackendUnavailable;
        }

        const DeviceSupport support = BlurSDK::queryDeviceSupport(ctx.physicalDevice);
        if (!support.supported) {
            error = support.reason;
            return Status::Unsupported;
        }
        // The supplied queue family must be a compute family. The queue handle itself
        // cannot be introspected, so the application must pass the matching queue.
        uint32_t familyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(ctx.physicalDevice, &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(ctx.physicalDevice, &familyCount, families.data());
        if (ctx.computeQueueFamilyIndex >= familyCount ||
            (families[ctx.computeQueueFamilyIndex].queueFlags & VK_QUEUE_COMPUTE_BIT) == 0) {
            error = "computeQueueFamilyIndex does not refer to a queue family with VK_QUEUE_COMPUTE_BIT.";
            return Status::InvalidArgument;
        }

        config_ = cfg;
        context_ = ctx;
        physical_ = ctx.physicalDevice;
        device_ = ctx.device;
        maxImageDimension2D_ = support.maxImageDimension2D;

        const Status pipeStatus = createPipeline(error);
        if (pipeStatus != Status::Ok) {
            destroy();
            return pipeStatus;
        }
        initialized_ = true;
        return Status::Ok;
    }

    Status record(VkCommandBuffer commandBuffer, const VulkanInput& input, uint32_t frameSlot, std::string& error) {
        error.clear();
        if (!initialized_) {
            error = "BlurSDK is not initialized.";
            return Status::NotInitialized;
        }
        if (!commandBuffer || !input.imageView || input.width == 0 || input.height == 0) {
            error = "record() needs a command buffer, an input image view and non-zero dimensions.";
            return Status::InvalidArgument;
        }
        if (frameSlot >= kFrameSlots) {
            error = "frameSlot must be 0, 1 or 2.";
            return Status::InvalidArgument;
        }
        const bool inputLayoutOk = input.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
                                   input.layout == VK_IMAGE_LAYOUT_GENERAL;
        if (!inputLayoutOk) {
            error = "Input image must already be in SHADER_READ_ONLY_OPTIMAL or GENERAL layout.";
            return Status::InvalidArgument;
        }
        if (input.overlayImageView) {
            const bool overlayLayoutOk = input.overlayLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
                                         input.overlayLayout == VK_IMAGE_LAYOUT_GENERAL;
            if (!overlayLayoutOk) {
                error = "Overlay image must already be in SHADER_READ_ONLY_OPTIMAL or GENERAL layout.";
                return Status::InvalidArgument;
            }
            if (!std::isfinite(input.overlayOpacity) ||
                input.overlayOpacity < 0.0f || input.overlayOpacity > 1.0f) {
                error = "Overlay opacity must be finite and in [0, 1].";
                return Status::InvalidArgument;
            }
            if (!std::isfinite(input.overlayRect[0]) || !std::isfinite(input.overlayRect[1]) ||
                !std::isfinite(input.overlayRect[2]) || !std::isfinite(input.overlayRect[3]) ||
                input.overlayRect[2] <= 0.0f || input.overlayRect[3] <= 0.0f) {
                error = "Overlay rect coordinates must be finite, with positive width and height.";
                return Status::InvalidArgument;
            }
        }
        if (input.width > maxImageDimension2D_ || input.height > maxImageDimension2D_) {
            error = "Input dimensions exceed the device maxImageDimension2D.";
            return Status::Unsupported;
        }

        const uint32_t outW = config_.outputWidth ? config_.outputWidth : input.width;
        const uint32_t outH = config_.outputHeight ? config_.outputHeight : input.height;
        if (outW == 0 || outH == 0 || outW > maxImageDimension2D_ || outH > maxImageDimension2D_) {
            error = "Output dimensions exceed the device maxImageDimension2D or are zero.";
            return Status::Unsupported;
        }

        const GaussianParams requested = gaussianParams(config_.blurRadiusPx, config_.mipBlendSigma, mipLevels_);
        if (input.width != imageWidth_ || input.height != imageHeight_ ||
            outW != imageOutputWidth_ || outH != imageOutputHeight_ ||
            requested.level != blurLevel_) {
            // Recreating images invalidates descriptor sets. The caller must guarantee
            // that no submitted command buffer still references the old resources.
            // Changing radius across a mip boundary is treated like a resize.
            if (!createImagesAndDescriptors(input.width, input.height, outW, outH, error)) {
                return Status::GpuError;
            }
        }

        updateInputDescriptor(frameSlot, input);

        // The SDK rewrites the pyramid, both level-sized temporaries and every
        // output pixel each frame, so all four images are re-acquired from
        // UNDEFINED. The output may therefore be left in any layout after the app
        // samples it.
        VkImageMemoryBarrier barriers[4]{};
        barriers[0] = imageBarrier(pyramidImage_, 0, VK_ACCESS_SHADER_WRITE_BIT,
                                   VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, mipLevels_);
        barriers[1] = imageBarrier(outputImage_, 0, VK_ACCESS_SHADER_WRITE_BIT,
                                   VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, 1);
        barriers[2] = imageBarrier(tempImage_, 0, VK_ACCESS_SHADER_WRITE_BIT,
                                   VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, 1);
        barriers[3] = imageBarrier(smallImage_, 0, VK_ACCESS_SHADER_WRITE_BIT,
                                   VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, 1);
        vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 4, barriers);

        const size_t setBase = static_cast<size_t>(frameSlot) * (mipLevels_ + 3u);

        // Pass 1: copy input (plus optional overlay) into pyramid level 0.
        vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineCopy_);
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout_, 0, 1,
                                &descriptorSets_[setBase], 0, nullptr);
        CopyPushConstants copyParams{};
        std::memcpy(copyParams.rect, input.overlayRect, sizeof(copyParams.rect));
        copyParams.opacity = input.overlayOpacity;
        copyParams.hasOverlay = input.overlayImageView ? 1 : 0;
        vkCmdPushConstants(commandBuffer, pipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                           sizeof(copyParams), &copyParams);
        vkCmdDispatch(commandBuffer, (input.width + 7u) / 8u, (input.height + 7u) / 8u, 1);

        // Make level 0 readable before level 1 samples it.
        VkImageMemoryBarrier mipBarrier = imageBarrier(
            pyramidImage_, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, 0, 1);
        vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &mipBarrier);

        // Pass 2: build the remaining mip levels.
        vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineDownsample_);
        for (uint32_t level = 1; level < mipLevels_; ++level) {
            const VkDescriptorSet set = descriptorSets_[setBase + level];
            vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout_, 0, 1, &set, 0, nullptr);
            const uint32_t lw = std::max(1u, imageWidth_ >> level);
            const uint32_t lh = std::max(1u, imageHeight_ >> level);
            vkCmdDispatch(commandBuffer, (lw + 7u) / 8u, (lh + 7u) / 8u, 1);
            mipBarrier = imageBarrier(pyramidImage_, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                                      VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, level, 1);
            vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &mipBarrier);
        }

        // All levels are written; make the chain readable to the Gaussian pass.
        VkImageMemoryBarrier pyramidReadable = imageBarrier(
            pyramidImage_, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, 0, mipLevels_);
        vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &pyramidReadable);

        const GaussianParams gp = gaussianParams(config_.blurRadiusPx, config_.mipBlendSigma, mipLevels_);
        GaussianPushConstants gauss{};
        gauss.lod = static_cast<int32_t>(blurLevel_);
        gauss.taps = gp.taps;
        gauss.preserveAlpha = config_.preserveAlpha ? 1 : 0;
        gauss.sigma = gp.sigma;

        // Pass 3: horizontal Gaussian at the selected pyramid level.
        gauss.direction = 0;
        vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineGaussian_);
        const VkDescriptorSet horizSet = descriptorSets_[setBase + mipLevels_];
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout_, 0, 1, &horizSet, 0, nullptr);
        vkCmdPushConstants(commandBuffer, pipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                           sizeof(gauss), &gauss);
        vkCmdDispatch(commandBuffer, (blurWidth_ + 7u) / 8u, (blurHeight_ + 7u) / 8u, 1);

        VkImageMemoryBarrier tempReadable = imageBarrier(
            tempImage_, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, 0, 1);
        vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &tempReadable);

        // Pass 4: vertical Gaussian, still at level resolution.
        gauss.lod = 0;
        gauss.direction = 1;
        vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineGaussian_);
        const VkDescriptorSet vertSet = descriptorSets_[setBase + mipLevels_ + 1u];
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout_, 0, 1, &vertSet, 0, nullptr);
        vkCmdPushConstants(commandBuffer, pipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                           sizeof(gauss), &gauss);
        vkCmdDispatch(commandBuffer, (blurWidth_ + 7u) / 8u, (blurHeight_ + 7u) / 8u, 1);

        VkImageMemoryBarrier smallReadable = imageBarrier(
            smallImage_, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, 0, 1);
        vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &smallReadable);

        // Pass 5: 4-tap Catmull-Rom reconstruction into the output image.
        vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineCopy_);
        const VkDescriptorSet upSet = descriptorSets_[setBase + mipLevels_ + 2u];
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout_, 0, 1, &upSet, 0, nullptr);
        CopyPushConstants upsampleParams{};
        upsampleParams.rect[0] = 0.0f;
        upsampleParams.rect[1] = 0.0f;
        upsampleParams.rect[2] = 1.0f;
        upsampleParams.rect[3] = 1.0f;
        upsampleParams.opacity = 0.0f;
        upsampleParams.hasOverlay = 2;  // internal: Catmull-Rom upsample
        vkCmdPushConstants(commandBuffer, pipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                           sizeof(upsampleParams), &upsampleParams);
        vkCmdDispatch(commandBuffer, (imageOutputWidth_ + 7u) / 8u, (imageOutputHeight_ + 7u) / 8u, 1);

        // Make the output visible to later work on the same queue.
        VkImageMemoryBarrier outputReadable = imageBarrier(
            outputImage_, VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_MEMORY_READ_BIT,
            VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, 0, 1);
        vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &outputReadable);
        return Status::Ok;
    }

    VulkanOutput output() const {
        VulkanOutput out{};
        if (!initialized_ || !outputImage_) return out;
        out.image = outputImage_;
        out.imageView = outputView_;
        out.format = VK_FORMAT_R8G8B8A8_UNORM;
        out.layout = VK_IMAGE_LAYOUT_GENERAL;
        out.width = imageOutputWidth_;
        out.height = imageOutputHeight_;
        return out;
    }

    Status setBlur(float radiusPx, float blendSigma, std::string& error) {
        error.clear();
        if (!initialized_) {
            error = "BlurSDK is not initialized.";
            return Status::NotInitialized;
        }
        if (!std::isfinite(radiusPx) || !std::isfinite(blendSigma) || radiusPx < 0.0f || blendSigma <= 0.0f) {
            error = "Blur radius must be finite and non-negative; blend sigma must be finite and positive.";
            return Status::InvalidArgument;
        }
        config_.blurRadiusPx = radiusPx;
        config_.mipBlendSigma = blendSigma;
        return Status::Ok;
    }

    void destroy() {
        if (!device_) {
            initialized_ = false;
            return;
        }
        destroyImagesAndDescriptors();
        if (pipelineGaussian_) vkDestroyPipeline(device_, pipelineGaussian_, nullptr);
        if (pipelineDownsample_) vkDestroyPipeline(device_, pipelineDownsample_, nullptr);
        if (pipelineCopy_) vkDestroyPipeline(device_, pipelineCopy_, nullptr);
        if (pipelineLayout_) vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
        if (setLayout_) vkDestroyDescriptorSetLayout(device_, setLayout_, nullptr);
        if (sampler_) vkDestroySampler(device_, sampler_, nullptr);
        pipelineGaussian_ = pipelineDownsample_ = pipelineCopy_ = VK_NULL_HANDLE;
        pipelineLayout_ = VK_NULL_HANDLE;
        setLayout_ = VK_NULL_HANDLE;
        sampler_ = VK_NULL_HANDLE;
        device_ = VK_NULL_HANDLE;
        physical_ = VK_NULL_HANDLE;
        context_ = {};
        initialized_ = false;
    }

private:
    Status createPipeline(std::string& error) {
        VkDescriptorSetLayoutBinding bindings[3]{};
        bindings[0].binding = 0;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[0].descriptorCount = 1;
        bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        bindings[1].binding = 1;
        bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        bindings[1].descriptorCount = 1;
        bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        bindings[2].binding = 2;
        bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[2].descriptorCount = 1;
        bindings[2].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

        VkDescriptorSetLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        layoutInfo.bindingCount = 3;
        layoutInfo.pBindings = bindings;
        if (vkCreateDescriptorSetLayout(device_, &layoutInfo, nullptr, &setLayout_) != VK_SUCCESS) {
            error = "vkCreateDescriptorSetLayout failed.";
            return Status::GpuError;
        }

        VkPushConstantRange pushRange{};
        pushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        pushRange.offset = 0;
        pushRange.size = kMaxPushConstantBytes;
        VkPipelineLayoutCreateInfo pipelineLayoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pipelineLayoutInfo.setLayoutCount = 1;
        pipelineLayoutInfo.pSetLayouts = &setLayout_;
        pipelineLayoutInfo.pushConstantRangeCount = 1;
        pipelineLayoutInfo.pPushConstantRanges = &pushRange;
        if (vkCreatePipelineLayout(device_, &pipelineLayoutInfo, nullptr, &pipelineLayout_) != VK_SUCCESS) {
            error = "vkCreatePipelineLayout failed.";
            return Status::GpuError;
        }

        VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        samplerInfo.magFilter = VK_FILTER_LINEAR;
        samplerInfo.minFilter = VK_FILTER_LINEAR;
        samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.anisotropyEnable = VK_FALSE;
        samplerInfo.maxAnisotropy = 1.0f;
        samplerInfo.compareEnable = VK_FALSE;
        samplerInfo.compareOp = VK_COMPARE_OP_NEVER;
        samplerInfo.minLod = 0.0f;
        samplerInfo.maxLod = static_cast<float>(kMaxLevels);
        samplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        samplerInfo.unnormalizedCoordinates = VK_FALSE;
        if (vkCreateSampler(device_, &samplerInfo, nullptr, &sampler_) != VK_SUCCESS) {
            error = "vkCreateSampler failed.";
            return Status::GpuError;
        }

        VkShaderModule copyModule = createShaderModule(device_, spirv::kcopy, spirv::kcopySize);
        VkShaderModule downModule = createShaderModule(device_, spirv::kdownsample, spirv::kdownsampleSize);
        VkShaderModule gaussModule = createShaderModule(device_, spirv::kgaussian, spirv::kgaussianSize);
        if (!copyModule || !downModule || !gaussModule) {
            if (copyModule) vkDestroyShaderModule(device_, copyModule, nullptr);
            if (downModule) vkDestroyShaderModule(device_, downModule, nullptr);
            if (gaussModule) vkDestroyShaderModule(device_, gaussModule, nullptr);
            error = "Could not create Vulkan compute shader modules (SPIR-V target must be Vulkan 1.1).";
            return Status::ShaderError;
        }

        const auto makePipeline = [&](VkShaderModule module, VkPipeline* pipeline) -> bool {
            VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            stage.module = module;
            stage.pName = "main";
            VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            info.stage = stage;
            info.layout = pipelineLayout_;
            info.basePipelineHandle = VK_NULL_HANDLE;
            info.basePipelineIndex = -1;
            return vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr, pipeline) == VK_SUCCESS;
        };
        const bool okCopy = makePipeline(copyModule, &pipelineCopy_);
        const bool okDown = makePipeline(downModule, &pipelineDownsample_);
        const bool okGauss = makePipeline(gaussModule, &pipelineGaussian_);
        vkDestroyShaderModule(device_, copyModule, nullptr);
        vkDestroyShaderModule(device_, downModule, nullptr);
        vkDestroyShaderModule(device_, gaussModule, nullptr);
        if (!okCopy || !okDown || !okGauss) {
            error = "vkCreateComputePipelines failed.";
            return Status::ShaderError;
        }
        return Status::Ok;
    }

    uint32_t findMemoryType(uint32_t allowedTypes, VkMemoryPropertyFlags required) const {
        VkPhysicalDeviceMemoryProperties properties{};
        vkGetPhysicalDeviceMemoryProperties(physical_, &properties);
        const VkMemoryPropertyFlags disallowed =
            VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT | VK_MEMORY_PROPERTY_PROTECTED_BIT;
        for (uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
            const VkMemoryPropertyFlags flags = properties.memoryTypes[i].propertyFlags;
            if ((allowedTypes & (1u << i)) && (flags & required) == required &&
                (flags & disallowed) == 0) {
                return i;
            }
        }
        return UINT32_MAX;
    }

    bool createImage(uint32_t width, uint32_t height, uint32_t levels, bool transferSrc,
                     VkImage* image, VkDeviceMemory* memory, std::string& error) {
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = VK_FORMAT_R8G8B8A8_UNORM;
        info.extent = {width, height, 1};
        info.mipLevels = levels;
        info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (transferSrc) info.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(device_, &info, nullptr, image) != VK_SUCCESS) {
            error = "vkCreateImage failed.";
            return false;
        }

        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device_, *image, &requirements);
        const uint32_t memoryType = findMemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (memoryType == UINT32_MAX) {
            error = "No DEVICE_LOCAL memory type is available for the SDK image.";
            return false;
        }
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = memoryType;
        if (vkAllocateMemory(device_, &allocation, nullptr, memory) != VK_SUCCESS) {
            error = "vkAllocateMemory failed.";
            return false;
        }
        if (vkBindImageMemory(device_, *image, *memory, 0) != VK_SUCCESS) {
            error = "vkBindImageMemory failed.";
            return false;
        }
        return true;
    }

    bool createView(VkImage image, uint32_t baseLevel, uint32_t levelCount, VkImageView* view, std::string& error) {
        VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        info.image = image;
        info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        info.format = VK_FORMAT_R8G8B8A8_UNORM;
        info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        info.subresourceRange.baseMipLevel = baseLevel;
        info.subresourceRange.levelCount = levelCount;
        info.subresourceRange.baseArrayLayer = 0;
        info.subresourceRange.layerCount = 1;
        if (vkCreateImageView(device_, &info, nullptr, view) != VK_SUCCESS) {
            error = "vkCreateImageView failed.";
            return false;
        }
        return true;
    }

    bool createImagesAndDescriptors(uint32_t width, uint32_t height, uint32_t outWidth, uint32_t outHeight,
                                    std::string& error) {
        destroyImagesAndDescriptors();
        if (!width || !height || !outWidth || !outHeight ||
            width > maxImageDimension2D_ || height > maxImageDimension2D_ ||
            outWidth > maxImageDimension2D_ || outHeight > maxImageDimension2D_) {
            error = "Requested image dimensions are zero or exceed maxImageDimension2D.";
            return false;
        }

        const uint32_t fullLevels = fullMipChainLevels(width, height);
        uint32_t wanted = config_.maxMipLevels == 0 ? fullLevels : std::min(config_.maxMipLevels, fullLevels);
        mipLevels_ = std::clamp(wanted, 1u, kMaxLevels);
        imageWidth_ = width;
        imageHeight_ = height;
        imageOutputWidth_ = outWidth;
        imageOutputHeight_ = outHeight;

        if (!createImage(width, height, mipLevels_, false, &pyramidImage_, &pyramidMemory_, error)) {
            destroyImagesAndDescriptors();
            return false;
        }
        if (!createView(pyramidImage_, 0, mipLevels_, &pyramidFullView_, error)) {
            destroyImagesAndDescriptors();
            return false;
        }
        mipViews_.resize(mipLevels_, VK_NULL_HANDLE);
        for (uint32_t level = 0; level < mipLevels_; ++level) {
            if (!createView(pyramidImage_, level, 1, &mipViews_[level], error)) {
                destroyImagesAndDescriptors();
                return false;
            }
        }
        if (!createImage(outWidth, outHeight, 1, true, &outputImage_, &outputMemory_, error)) {
            destroyImagesAndDescriptors();
            return false;
        }
        if (!createView(outputImage_, 0, 1, &outputView_, error)) {
            destroyImagesAndDescriptors();
            return false;
        }

        const GaussianParams gp = gaussianParams(config_.blurRadiusPx, config_.mipBlendSigma, mipLevels_);
        blurLevel_ = gp.level;
        blurWidth_ = std::max(1u, width >> blurLevel_);
        blurHeight_ = std::max(1u, height >> blurLevel_);
        if (!createImage(blurWidth_, blurHeight_, 1, false, &tempImage_, &tempMemory_, error) ||
            !createView(tempImage_, 0, 1, &tempView_, error) ||
            !createImage(blurWidth_, blurHeight_, 1, false, &smallImage_, &smallMemory_, error) ||
            !createView(smallImage_, 0, 1, &smallView_, error)) {
            destroyImagesAndDescriptors();
            return false;
        }

        const uint32_t setCount = kFrameSlots * (mipLevels_ + 3u);
        VkDescriptorPoolSize poolSizes[2]{};
        poolSizes[0] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, setCount * 2u};
        poolSizes[1] = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, setCount};
        VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        poolInfo.maxSets = setCount;
        poolInfo.poolSizeCount = 2;
        poolInfo.pPoolSizes = poolSizes;
        if (vkCreateDescriptorPool(device_, &poolInfo, nullptr, &descriptorPool_) != VK_SUCCESS) {
            error = "vkCreateDescriptorPool failed.";
            destroyImagesAndDescriptors();
            return false;
        }

        std::vector<VkDescriptorSetLayout> layouts(setCount, setLayout_);
        descriptorSets_.resize(setCount, VK_NULL_HANDLE);
        VkDescriptorSetAllocateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocation.descriptorPool = descriptorPool_;
        allocation.descriptorSetCount = setCount;
        allocation.pSetLayouts = layouts.data();
        if (vkAllocateDescriptorSets(device_, &allocation, descriptorSets_.data()) != VK_SUCCESS) {
            error = "vkAllocateDescriptorSets failed.";
            destroyImagesAndDescriptors();
            return false;
        }

        for (uint32_t slot = 0; slot < kFrameSlots; ++slot) {
            const size_t base = static_cast<size_t>(slot) * (mipLevels_ + 3u);
            writeDestination(descriptorSets_[base], mipViews_[0]);
            for (uint32_t level = 1; level < mipLevels_; ++level) {
                writeSet(descriptorSets_[base + level], mipViews_[level - 1], mipViews_[level]);
            }
            writeSet(descriptorSets_[base + mipLevels_], pyramidFullView_, tempView_);
            writeSet(descriptorSets_[base + mipLevels_ + 1u], tempView_, smallView_);
            writeSet(descriptorSets_[base + mipLevels_ + 2u], smallView_, outputView_);
        }
        return true;
    }

    void writeDestination(VkDescriptorSet set, VkImageView destination) {
        VkDescriptorImageInfo imageInfo{};
        imageInfo.imageView = destination;
        imageInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = set;
        write.dstBinding = 1;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        write.pImageInfo = &imageInfo;
        vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
    }

    void writeSet(VkDescriptorSet set, VkImageView source, VkImageView destination) {
        VkDescriptorImageInfo sourceInfo{};
        sourceInfo.sampler = sampler_;
        sourceInfo.imageView = source;
        sourceInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

        VkDescriptorImageInfo destinationInfo{};
        destinationInfo.imageView = destination;
        destinationInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

        VkDescriptorImageInfo overlayInfo = sourceInfo;
        VkWriteDescriptorSet writes[3]{};
        writes[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[0].dstSet = set;
        writes[0].dstBinding = 0;
        writes[0].descriptorCount = 1;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[0].pImageInfo = &sourceInfo;
        writes[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[1].dstSet = set;
        writes[1].dstBinding = 1;
        writes[1].descriptorCount = 1;
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[1].pImageInfo = &destinationInfo;
        writes[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[2].dstSet = set;
        writes[2].dstBinding = 2;
        writes[2].descriptorCount = 1;
        writes[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[2].pImageInfo = &overlayInfo;
        vkUpdateDescriptorSets(device_, 3, writes, 0, nullptr);
    }

    void updateInputDescriptor(uint32_t slot, const VulkanInput& input) {
        const size_t base = static_cast<size_t>(slot) * (mipLevels_ + 3u);
        VkDescriptorImageInfo sourceInfo{};
        sourceInfo.sampler = sampler_;
        sourceInfo.imageView = input.imageView;
        sourceInfo.imageLayout = input.layout;

        VkDescriptorImageInfo overlayInfo = sourceInfo;
        if (input.overlayImageView) {
            overlayInfo.imageView = input.overlayImageView;
            overlayInfo.imageLayout = input.overlayLayout;
        }

        VkWriteDescriptorSet writes[2]{};
        writes[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[0].dstSet = descriptorSets_[base];
        writes[0].dstBinding = 0;
        writes[0].descriptorCount = 1;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[0].pImageInfo = &sourceInfo;
        writes[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[1].dstSet = descriptorSets_[base];
        writes[1].dstBinding = 2;
        writes[1].descriptorCount = 1;
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[1].pImageInfo = &overlayInfo;
        vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);
    }

    VkImageMemoryBarrier imageBarrier(VkImage image, VkAccessFlags srcAccess, VkAccessFlags dstAccess,
                                      VkImageLayout oldLayout, VkImageLayout newLayout,
                                      uint32_t baseMip, uint32_t levelCount) const {
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.srcAccessMask = srcAccess;
        barrier.dstAccessMask = dstAccess;
        barrier.oldLayout = oldLayout;
        barrier.newLayout = newLayout;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image;
        barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        barrier.subresourceRange.baseMipLevel = baseMip;
        barrier.subresourceRange.levelCount = levelCount;
        barrier.subresourceRange.baseArrayLayer = 0;
        barrier.subresourceRange.layerCount = 1;
        return barrier;
    }

    void destroyImagesAndDescriptors() {
        if (!device_) return;
        if (descriptorPool_) vkDestroyDescriptorPool(device_, descriptorPool_, nullptr);
        descriptorPool_ = VK_NULL_HANDLE;
        descriptorSets_.clear();
        for (VkImageView view : mipViews_) {
            if (view) vkDestroyImageView(device_, view, nullptr);
        }
        mipViews_.clear();
        if (pyramidFullView_) vkDestroyImageView(device_, pyramidFullView_, nullptr);
        if (outputView_) vkDestroyImageView(device_, outputView_, nullptr);
        if (tempView_) vkDestroyImageView(device_, tempView_, nullptr);
        if (smallView_) vkDestroyImageView(device_, smallView_, nullptr);
        pyramidFullView_ = outputView_ = tempView_ = smallView_ = VK_NULL_HANDLE;
        if (pyramidImage_) vkDestroyImage(device_, pyramidImage_, nullptr);
        if (outputImage_) vkDestroyImage(device_, outputImage_, nullptr);
        if (tempImage_) vkDestroyImage(device_, tempImage_, nullptr);
        if (smallImage_) vkDestroyImage(device_, smallImage_, nullptr);
        pyramidImage_ = outputImage_ = tempImage_ = smallImage_ = VK_NULL_HANDLE;
        if (pyramidMemory_) vkFreeMemory(device_, pyramidMemory_, nullptr);
        if (outputMemory_) vkFreeMemory(device_, outputMemory_, nullptr);
        if (tempMemory_) vkFreeMemory(device_, tempMemory_, nullptr);
        if (smallMemory_) vkFreeMemory(device_, smallMemory_, nullptr);
        pyramidMemory_ = outputMemory_ = tempMemory_ = smallMemory_ = VK_NULL_HANDLE;
        imageWidth_ = imageHeight_ = imageOutputWidth_ = imageOutputHeight_ = 0;
        blurWidth_ = blurHeight_ = 0;
        blurLevel_ = 0;
        mipLevels_ = 1;
    }

    Config config_{};
    VulkanContext context_{};
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    uint32_t maxImageDimension2D_ = 0;
    bool initialized_ = false;
    std::string error;

    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline pipelineCopy_ = VK_NULL_HANDLE;
    VkPipeline pipelineDownsample_ = VK_NULL_HANDLE;
    VkPipeline pipelineGaussian_ = VK_NULL_HANDLE;

    VkDescriptorPool descriptorPool_ = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> descriptorSets_;

    VkImage pyramidImage_ = VK_NULL_HANDLE;
    VkDeviceMemory pyramidMemory_ = VK_NULL_HANDLE;
    VkImageView pyramidFullView_ = VK_NULL_HANDLE;
    std::vector<VkImageView> mipViews_;

    VkImage outputImage_ = VK_NULL_HANDLE;
    VkDeviceMemory outputMemory_ = VK_NULL_HANDLE;
    VkImageView outputView_ = VK_NULL_HANDLE;

    VkImage tempImage_ = VK_NULL_HANDLE;
    VkDeviceMemory tempMemory_ = VK_NULL_HANDLE;
    VkImageView tempView_ = VK_NULL_HANDLE;
    VkImage smallImage_ = VK_NULL_HANDLE;
    VkDeviceMemory smallMemory_ = VK_NULL_HANDLE;
    VkImageView smallView_ = VK_NULL_HANDLE;

    uint32_t imageWidth_ = 0;
    uint32_t imageHeight_ = 0;
    uint32_t imageOutputWidth_ = 0;
    uint32_t imageOutputHeight_ = 0;
    uint32_t mipLevels_ = 1;
    uint32_t blurLevel_ = 0;
    uint32_t blurWidth_ = 0;
    uint32_t blurHeight_ = 0;
};

BlurSDK::BlurSDK() : impl_(new Impl) {}
BlurSDK::~BlurSDK() = default;
BlurSDK::BlurSDK(BlurSDK&&) noexcept = default;
BlurSDK& BlurSDK::operator=(BlurSDK&&) noexcept = default;

DeviceSupport BlurSDK::queryDeviceSupport(VkPhysicalDevice physicalDevice) {
    DeviceSupport support{};
    if (!physicalDevice) {
        setReason(support, "physicalDevice is VK_NULL_HANDLE.");
        return support;
    }

    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physicalDevice, &properties);
    support.apiVersion = properties.apiVersion;
    support.maxImageDimension2D = properties.limits.maxImageDimension2D;

    if (properties.apiVersion < VK_API_VERSION_1_1) {
        setReason(support, "Device reports Vulkan " + apiVersionToString(properties.apiVersion) +
                              "; LiquidBlurSDK requires Vulkan 1.1 or newer.");
        return support;
    }
    if (properties.limits.maxImageDimension2D == 0) {
        setReason(support, "Device reports maxImageDimension2D = 0.");
        return support;
    }
    support.maxMipLevels = std::min(kMaxLevels, fullMipChainLevels(properties.limits.maxImageDimension2D,
                                                                  properties.limits.maxImageDimension2D));

    VkFormatProperties formatProperties{};
    vkGetPhysicalDeviceFormatProperties(physicalDevice, VK_FORMAT_R8G8B8A8_UNORM, &formatProperties);
    const VkFormatFeatureFlags requiredFormatFeatures =
        VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
        VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    if ((formatProperties.optimalTilingFeatures & requiredFormatFeatures) != requiredFormatFeatures) {
        setReason(support, "VK_FORMAT_R8G8B8A8_UNORM lacks storage, sampled, linear-filter or transfer-src support.");
        return support;
    }

    const VkPhysicalDeviceLimits& limits = properties.limits;
    if (limits.maxPushConstantsSize < kMaxPushConstantBytes) {
        setReason(support, "maxPushConstantsSize is below the required 24 bytes.");
        return support;
    }
    if (limits.maxComputeWorkGroupInvocations < 64 ||
        limits.maxComputeWorkGroupSize[0] < 8 || limits.maxComputeWorkGroupSize[1] < 8) {
        setReason(support, "Device cannot run 8x8 compute workgroups.");
        return support;
    }
    if (limits.maxPerStageDescriptorSamplers < 2 || limits.maxPerStageDescriptorSampledImages < 2 ||
        limits.maxPerStageDescriptorStorageImages < 1 ||
        limits.maxDescriptorSetSamplers < 2 || limits.maxDescriptorSetSampledImages < 2 ||
        limits.maxDescriptorSetStorageImages < 1) {
        setReason(support, "Descriptor limits are below the SDK's requirements.");
        return support;
    }

    uint32_t familyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &familyCount, nullptr);
    std::vector<VkQueueFamilyProperties> families(familyCount);
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &familyCount, families.data());
    uint32_t computeFamilies = 0;
    for (const auto& family : families) {
        if (family.queueFlags & VK_QUEUE_COMPUTE_BIT) ++computeFamilies;
    }
    support.computeQueueFamilyCount = computeFamilies;
    if (computeFamilies == 0) {
        setReason(support, "Device exposes no queue family with VK_QUEUE_COMPUTE_BIT.");
        return support;
    }

    support.supported = true;
    return support;
}

Status BlurSDK::initialize(const Config& config, const VulkanContext& context) {
    if (!impl_) impl_.reset(new Impl);
    return impl_->initialize(config, context, impl_->lastErrorRef());
}

Status BlurSDK::record(VkCommandBuffer commandBuffer, const VulkanInput& input, uint32_t frameSlot) {
    if (!impl_) return Status::NotInitialized;
    return impl_->record(commandBuffer, input, frameSlot, impl_->lastErrorRef());
}

VulkanOutput BlurSDK::output() const {
    if (!impl_) return {};
    return impl_->output();
}

Status BlurSDK::setBlur(float radiusPx, float blendSigma) {
    if (!impl_) return Status::NotInitialized;
    return impl_->setBlur(radiusPx, blendSigma, impl_->lastErrorRef());
}

void BlurSDK::reset() {
    if (!impl_) return;
    impl_->destroy();
    impl_->clearError();
}

const char* BlurSDK::lastError() const {
    return impl_ ? impl_->lastErrorRef().c_str() : "No implementation.";
}

uint32_t BlurSDK::mipLevelCount() const {
    return impl_ ? impl_->mipLevelCount() : 0;
}

LIQUIDBLUR_API const char* statusString(Status status) {
    switch (status) {
        case Status::Ok: return "Ok";
        case Status::NotInitialized: return "NotInitialized";
        case Status::InvalidArgument: return "InvalidArgument";
        case Status::Unsupported: return "Unsupported";
        case Status::BackendUnavailable: return "BackendUnavailable";
        case Status::ShaderError: return "ShaderError";
        case Status::GpuError: return "GpuError";
        case Status::Busy: return "Busy";
    }
    return "Unknown";
}

} // namespace liquidblur
