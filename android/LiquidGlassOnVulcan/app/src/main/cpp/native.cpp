#define VK_USE_PLATFORM_ANDROID_KHR 1

#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <jni.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>

#include <liquidblur/BlurSDK.h>
#include <liquidglass/GlassSDK.h>

#include "fullscreen_frag_spv.h"
#include "fullscreen_vert_spv.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#define LOG_TAG "LiquidGlassOnVulcan"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

void check(VkResult result, const char* what) {
    if (result != VK_SUCCESS) {
        throw std::runtime_error(std::string(what) + " failed (VkResult=" +
                                 std::to_string(static_cast<int>(result)) + ")");
    }
}

struct Image {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba;
};

bool nextToken(const uint8_t*& p, const uint8_t* end, std::string& token) {
    token.clear();
    while (p < end) {
        const unsigned char c = *p;
        if (c == '#') {
            while (p < end && *p != '\n') ++p;
            continue;
        }
        if (!std::isspace(c)) break;
        ++p;
    }
    if (p >= end) return false;
    while (p < end && !std::isspace(*p) && *p != '#') {
        token.push_back(static_cast<char>(*p));
        ++p;
    }
    return !token.empty();
}

bool loadPpmFromAsset(AAssetManager* assets, const char* name, Image& image) {
    if (!assets) return false;
    AAsset* asset = AAssetManager_open(assets, name, AASSET_MODE_BUFFER);
    if (!asset) return false;
    const int64_t length = AAsset_getLength(asset);
    std::vector<uint8_t> bytes(static_cast<size_t>(length));
    const int read = AAsset_read(asset, bytes.data(), bytes.size());
    AAsset_close(asset);
    if (read <= 0 || static_cast<size_t>(read) != bytes.size()) return false;

    const uint8_t* p = bytes.data();
    const uint8_t* end = bytes.data() + bytes.size();
    std::string magic, widthText, heightText, maxText;
    if (!nextToken(p, end, magic) || !nextToken(p, end, widthText) ||
        !nextToken(p, end, heightText) || !nextToken(p, end, maxText)) {
        return false;
    }
    if (magic != "P6") return false;
    const int w = std::atoi(widthText.c_str());
    const int h = std::atoi(heightText.c_str());
    if (w <= 0 || h <= 0 || std::atoi(maxText.c_str()) != 255) return false;
    // nextToken() stops on the single whitespace after the maxval token. Consume
    // exactly that separator (CRLF counts as one); pixel bytes may themselves be
    // whitespace values, so do not skip more.
    if (p < end && std::isspace(*p)) {
        const char separator = *p;
        ++p;
        if (separator == '\r' && p < end && *p == '\n') ++p;
    }
    if (static_cast<size_t>(w) * h * 3u > static_cast<size_t>(end - p)) return false;
    image.width = static_cast<uint32_t>(w);
    image.height = static_cast<uint32_t>(h);
    image.rgba.resize(static_cast<size_t>(w) * h * 4u);
    for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
        image.rgba[i * 4 + 0] = p[i * 3 + 0];
        image.rgba[i * 4 + 1] = p[i * 3 + 1];
        image.rgba[i * 4 + 2] = p[i * 3 + 2];
        image.rgba[i * 4 + 3] = 255;
    }
    return true;
}

void makeProceduralBackground(uint32_t width, uint32_t height, Image& image) {
    image.width = width;
    image.height = height;
    image.rgba.resize(static_cast<size_t>(width) * height * 4u);
    const float blobs[][5] = {
        {0.16f, 0.18f, 0.22f, 0.95f, 0.55f}, // x, y, radius, r, g
        {0.78f, 0.22f, 0.30f, 0.95f, 0.35f},
        {0.12f, 0.78f, 0.26f, 0.20f, 0.65f},
        {0.60f, 0.86f, 0.32f, 0.95f, 0.62f},
        {0.40f, 0.55f, 0.40f, 0.95f, 0.80f},
    };
    for (uint32_t y = 0; y < height; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(height - 1);
        for (uint32_t x = 0; x < width; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(width - 1);
            float r = 0.035f + 0.10f * u + 0.06f * v;
            float g = 0.055f + 0.08f * (1.0f - u) + 0.05f * v;
            float b = 0.12f + 0.16f * (1.0f - v) + 0.05f * u;
            for (const auto& blob : blobs) {
                const float dx = (u - blob[0]) * 1.4f;
                const float dy = v - blob[1];
                const float d = std::sqrt(dx * dx + dy * dy);
                const float falloff = std::max(0.0f, 1.0f - d / blob[2]);
                const float k = falloff * falloff * 0.75f;
                r += blob[3] * k;
                g += blob[4] * k;
                b += (1.0f - blob[3]) * k;
            }
            const float vig = 0.70f + 0.30f * std::sin(3.14159f * std::min(1.0f, u * 1.05f)) *
                                                 std::sin(3.14159f * std::min(1.0f, v * 1.05f));
            uint8_t* px = &image.rgba[(static_cast<size_t>(y) * width + x) * 4u];
            px[0] = static_cast<uint8_t>(std::clamp(r * vig, 0.0f, 1.0f) * 255.0f);
            px[1] = static_cast<uint8_t>(std::clamp(g * vig, 0.0f, 1.0f) * 255.0f);
            px[2] = static_cast<uint8_t>(std::clamp(b * vig, 0.0f, 1.0f) * 255.0f);
            px[3] = 255;
        }
    }
}

Image scaleImage(const Image& src, uint32_t width, uint32_t height) {
    Image out;
    out.width = width;
    out.height = height;
    out.rgba.resize(static_cast<size_t>(width) * height * 4u);
    for (uint32_t y = 0; y < height; ++y) {
        const float sy = (static_cast<float>(y) + 0.5f) * src.height / height - 0.5f;
        const int y0 = std::clamp(static_cast<int>(std::floor(sy)), 0, static_cast<int>(src.height) - 1);
        const int y1 = std::min(y0 + 1, static_cast<int>(src.height) - 1);
        const float fy = sy - std::floor(sy);
        for (uint32_t x = 0; x < width; ++x) {
            const float sx = (static_cast<float>(x) + 0.5f) * src.width / width - 0.5f;
            const int x0 = std::clamp(static_cast<int>(std::floor(sx)), 0, static_cast<int>(src.width) - 1);
            const int x1 = std::min(x0 + 1, static_cast<int>(src.width) - 1);
            const float fx = sx - std::floor(sx);
            const float weights[4] = {(1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy};
            const int xs[4] = {x0, x1, x0, x1};
            const int ys[4] = {y0, y0, y1, y1};
            float c[4] = {0, 0, 0, 0};
            for (int i = 0; i < 4; ++i) {
                const uint8_t* p = &src.rgba[(static_cast<size_t>(ys[i]) * src.width + xs[i]) * 4u];
                c[0] += p[0] * weights[i];
                c[1] += p[1] * weights[i];
                c[2] += p[2] * weights[i];
                c[3] += p[3] * weights[i];
            }
            uint8_t* p = &out.rgba[(static_cast<size_t>(y) * width + x) * 4u];
            p[0] = static_cast<uint8_t>(c[0]);
            p[1] = static_cast<uint8_t>(c[1]);
            p[2] = static_cast<uint8_t>(c[2]);
            p[3] = static_cast<uint8_t>(c[3]);
        }
    }
    return out;
}

struct Settings {
    std::atomic<float> radius{32.0f};
    std::atomic<float> corner{48.0f};
    std::atomic<float> refractionHeight{72.0f};
    std::atomic<float> refractionAmount{40.0f};
    std::atomic<float> dispersion{0.8f};
    std::atomic<float> shadow{28.0f};
    std::atomic<float> tint{0.07f};
    std::atomic<float> edge{0.18f};
};

class Renderer {
public:
    Renderer() = default;
    ~Renderer() { stop(); }

    bool start(ANativeWindow* window, AAssetManager* assets, int width, int height) {
        stop();
        if (!window) {
            setError("ANativeWindow is null.");
            return false;
        }
        window_ = window;
        ANativeWindow_acquire(window_);
        assets_ = assets;
        pendingWidth_.store(width > 0 ? width : 1080);
        pendingHeight_.store(height > 0 ? height : 2400);
        running_.store(true);
        thread_ = std::thread([this] { run(); });
        return true;
    }

    void stop() {
        if (thread_.joinable()) {
            running_.store(false);
            thread_.join();
        }
        if (window_) {
            ANativeWindow_release(window_);
            window_ = nullptr;
        }
        assets_ = nullptr;
    }

    void resize(int width, int height) {
        if (width > 0 && height > 0) {
            pendingWidth_.store(width);
            pendingHeight_.store(height);
        }
    }

    void setParams(float radius, float corner, float refractionHeight, float refractionAmount,
                   float dispersion, float shadow, float tint, float edge) {
        settings_.radius.store(radius);
        settings_.corner.store(corner);
        settings_.refractionHeight.store(refractionHeight);
        settings_.refractionAmount.store(refractionAmount);
        settings_.dispersion.store(dispersion);
        settings_.shadow.store(shadow);
        settings_.tint.store(tint);
        settings_.edge.store(edge);
    }

    float fps() const { return fps_.load(); }

    std::string error() const {
        std::lock_guard<std::mutex> lock(errorMutex_);
        return error_;
    }

private:
    void setError(const std::string& message) {
        {
            std::lock_guard<std::mutex> lock(errorMutex_);
            error_ = message;
        }
        LOGE("%s", message.c_str());
    }

    void run() {
        try {
            LOGI("render thread start");
            initVulkan();
            LOGI("Vulkan initialized: %s", deviceName_.c_str());
            while (running_.load()) {
                const uint32_t requestedW = pendingWidth_.load();
                const uint32_t requestedH = pendingHeight_.load();
                if (!swapchain_ || forceRecreate_ ||
                    requestedW != extent_.width || requestedH != extent_.height) {
                    recreateAll(requestedW, requestedH);
                }
                if (!swapchain_) break;
                drawFrame();
            }
            destroyAll();
            LOGI("render thread stop");
        } catch (const std::exception& e) {
            setError(e.what());
            destroyAll();
        }
    }

    // ---- Vulkan setup -------------------------------------------------------
    void initVulkan() {
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = "Liquid Glass On Vulcan";
        app.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
        app.pEngineName = "LiquidGlassOnVulkan";
        app.engineVersion = VK_MAKE_VERSION(1, 0, 0);
        app.apiVersion = VK_API_VERSION_1_1;

        const char* extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME,
                                    VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
        VkInstanceCreateInfo instanceInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        instanceInfo.pApplicationInfo = &app;
        instanceInfo.enabledExtensionCount = 2;
        instanceInfo.ppEnabledExtensionNames = extensions;
        check(vkCreateInstance(&instanceInfo, nullptr, &instance_), "vkCreateInstance");

        VkAndroidSurfaceCreateInfoKHR surfaceInfo{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
        surfaceInfo.window = window_;
        check(vkCreateAndroidSurfaceKHR(instance_, &surfaceInfo, nullptr, &surface_),
              "vkCreateAndroidSurfaceKHR");

        choosePhysicalDevice();
        createDevice();
        createCommandPool();
        createSyncObjects();
        // sampler_ is owned by the recreate cycle: destroyGraphics() releases it
        // and recreateAll() creates a fresh one for the new descriptor set.
    }

    void choosePhysicalDevice() {
        uint32_t count = 0;
        check(vkEnumeratePhysicalDevices(instance_, &count, nullptr), "vkEnumeratePhysicalDevices");
        if (count == 0) throw std::runtime_error("No Vulkan physical device.");
        std::vector<VkPhysicalDevice> devices(count);
        check(vkEnumeratePhysicalDevices(instance_, &count, devices.data()), "vkEnumeratePhysicalDevices");

        for (VkPhysicalDevice candidate : devices) {
            VkPhysicalDeviceProperties properties{};
            vkGetPhysicalDeviceProperties(candidate, &properties);
            if (properties.apiVersion < VK_API_VERSION_1_1) continue;

            uint32_t familyCount = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &familyCount, nullptr);
            std::vector<VkQueueFamilyProperties> families(familyCount);
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &familyCount, families.data());
            for (uint32_t i = 0; i < familyCount; ++i) {
                if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0 ||
                    (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) == 0) {
                    continue;
                }
                VkBool32 present = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i, surface_, &present);
                if (!present) continue;
                physical_ = candidate;
                queueFamily_ = i;
                deviceName_ = properties.deviceName;
                return;
            }
        }
        throw std::runtime_error("No Vulkan 1.1 device with graphics+compute+present queue.");
    }

    void createDevice() {
        uint32_t extensionCount = 0;
        vkEnumerateDeviceExtensionProperties(physical_, nullptr, &extensionCount, nullptr);
        std::vector<VkExtensionProperties> extensions(extensionCount);
        vkEnumerateDeviceExtensionProperties(physical_, nullptr, &extensionCount, extensions.data());
        bool hasSwapchain = false;
        for (const auto& extension : extensions) {
            if (std::strcmp(extension.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0) {
                hasSwapchain = true;
                break;
            }
        }
        if (!hasSwapchain) throw std::runtime_error("VK_KHR_swapchain is not available.");

        float priority = 1.0f;
        VkDeviceQueueCreateInfo queueInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queueInfo.queueFamilyIndex = queueFamily_;
        queueInfo.queueCount = 1;
        queueInfo.pQueuePriorities = &priority;
        VkPhysicalDeviceFeatures features{};
        VkDeviceCreateInfo deviceInfo{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        deviceInfo.queueCreateInfoCount = 1;
        deviceInfo.pQueueCreateInfos = &queueInfo;
        deviceInfo.pEnabledFeatures = &features;
        deviceInfo.enabledExtensionCount = 1;
        const char* swapchainExt = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        deviceInfo.ppEnabledExtensionNames = &swapchainExt;
        check(vkCreateDevice(physical_, &deviceInfo, nullptr, &device_), "vkCreateDevice");
        vkGetDeviceQueue(device_, queueFamily_, 0, &queue_);
    }

    void createCommandPool() {
        VkCommandPoolCreateInfo info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        info.queueFamilyIndex = queueFamily_;
        check(vkCreateCommandPool(device_, &info, nullptr, &commandPool_), "vkCreateCommandPool");
        VkCommandBufferAllocateInfo allocation{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocation.commandPool = commandPool_;
        allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocation.commandBufferCount = 1;
        check(vkAllocateCommandBuffers(device_, &allocation, &commandBuffer_),
              "vkAllocateCommandBuffers");
    }

    void createSyncObjects() {
        VkSemaphoreCreateInfo semaphoreInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        check(vkCreateSemaphore(device_, &semaphoreInfo, nullptr, &imageAvailable_),
              "vkCreateSemaphore");
        check(vkCreateSemaphore(device_, &semaphoreInfo, nullptr, &renderFinished_),
              "vkCreateSemaphore");
        VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        check(vkCreateFence(device_, &fenceInfo, nullptr, &inFlight_), "vkCreateFence");
    }

    void createSampler() {
        VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        info.magFilter = VK_FILTER_LINEAR;
        info.minFilter = VK_FILTER_LINEAR;
        info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        info.maxLod = 0.0f;
        check(vkCreateSampler(device_, &info, nullptr, &sampler_), "vkCreateSampler");
    }

    // ---- swapchain / render pass / pipeline ---------------------------------
    void recreateAll(uint32_t requestedWidth, uint32_t requestedHeight) {
        forceRecreate_ = false;
        if (device_) vkDeviceWaitIdle(device_);
        destroySwapchain();
        destroyGlassAndBlur();
        destroyBackground();
        destroyGraphics();

        // createSampler() must run after destroyGraphics(): the old sampler is
        // destroyed there, and updateGraphicsDescriptor() needs a live handle.
        createSampler();
        extent_ = chooseExtent(requestedWidth, requestedHeight);
        createSwapchain();
        createRenderPass();
        createGraphicsPipeline();
        createBackground();
        createGlassAndBlur();
        updateGraphicsDescriptor();
        LOGI("recreated at %ux%u", extent_.width, extent_.height);
    }

    VkExtent2D chooseExtent(uint32_t requestedWidth, uint32_t requestedHeight) {
        VkSurfaceCapabilitiesKHR caps{};
        check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &caps),
              "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
        if (caps.currentExtent.width != UINT32_MAX) return caps.currentExtent;
        int windowW = ANativeWindow_getWidth(window_);
        int windowH = ANativeWindow_getHeight(window_);
        VkExtent2D extent{};
        extent.width = static_cast<uint32_t>(windowW > 0 ? windowW : requestedWidth);
        extent.height = static_cast<uint32_t>(windowH > 0 ? windowH : requestedHeight);
        extent.width = std::clamp(extent.width, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(extent.height, caps.minImageExtent.height, caps.maxImageExtent.height);
        return extent;
    }

    void createSwapchain() {
        VkSurfaceCapabilitiesKHR caps{};
        check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &caps),
              "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");

        uint32_t formatCount = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &formatCount, nullptr);
        std::vector<VkSurfaceFormatKHR> formats(formatCount);
        vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &formatCount, formats.data());
        VkSurfaceFormatKHR selected = formats.empty() ? VkSurfaceFormatKHR{VK_FORMAT_R8G8B8A8_UNORM,
                                                                         VK_COLOR_SPACE_SRGB_NONLINEAR_KHR}
                                                     : formats[0];
        if (selected.format == VK_FORMAT_UNDEFINED) {
            selected = {VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
        }
        for (const auto& format : formats) {
            if (format.format == VK_FORMAT_R8G8B8A8_UNORM ||
                format.format == VK_FORMAT_B8G8R8A8_UNORM) {
                selected = format;
                break;
            }
        }
        swapchainFormat_ = selected.format;

        uint32_t imageCount = caps.minImageCount + 1;
        if (caps.maxImageCount > 0) imageCount = std::min(imageCount, caps.maxImageCount);
        imageCount = std::max(imageCount, caps.minImageCount);
        VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        info.surface = surface_;
        info.minImageCount = imageCount;
        info.imageFormat = selected.format;
        info.imageColorSpace = selected.colorSpace;
        info.imageExtent = extent_;
        info.imageArrayLayers = 1;
        info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.preTransform = caps.currentTransform;
        info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        info.clipped = VK_TRUE;
        info.oldSwapchain = swapchain_;
        check(vkCreateSwapchainKHR(device_, &info, nullptr, &swapchain_), "vkCreateSwapchainKHR");

        uint32_t count = 0;
        check(vkGetSwapchainImagesKHR(device_, swapchain_, &count, nullptr), "vkGetSwapchainImagesKHR");
        swapImages_.resize(count);
        check(vkGetSwapchainImagesKHR(device_, swapchain_, &count, swapImages_.data()),
              "vkGetSwapchainImagesKHR");
        swapViews_.resize(count);
        for (size_t i = 0; i < swapImages_.size(); ++i) {
            VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            view.image = swapImages_[i];
            view.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view.format = swapchainFormat_;
            view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            check(vkCreateImageView(device_, &view, nullptr, &swapViews_[i]), "vkCreateImageView");
        }
        // Framebuffers are created after the render pass exists.
    }

    void createRenderPass() {
        VkAttachmentDescription color{};
        color.format = swapchainFormat_;
        color.samples = VK_SAMPLE_COUNT_1_BIT;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        color.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

        VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &reference;
        VkSubpassDependency dependency{};
        dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
        dependency.dstSubpass = 0;
        dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

        VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        info.attachmentCount = 1;
        info.pAttachments = &color;
        info.subpassCount = 1;
        info.pSubpasses = &subpass;
        info.dependencyCount = 1;
        info.pDependencies = &dependency;
        check(vkCreateRenderPass(device_, &info, nullptr, &renderPass_), "vkCreateRenderPass");

        framebuffers_.resize(swapViews_.size());
        for (size_t i = 0; i < swapViews_.size(); ++i) {
            VkFramebufferCreateInfo framebuffer{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            framebuffer.renderPass = renderPass_;
            framebuffer.attachmentCount = 1;
            framebuffer.pAttachments = &swapViews_[i];
            framebuffer.width = extent_.width;
            framebuffer.height = extent_.height;
            framebuffer.layers = 1;
            check(vkCreateFramebuffer(device_, &framebuffer, nullptr, &framebuffers_[i]),
                  "vkCreateFramebuffer");
        }
    }

    void createGraphicsPipeline() {
        VkShaderModule vert = createShaderModule(liquidblur::spirv::kfullscreen_vert,
                                                 liquidblur::spirv::kfullscreen_vertSize);
        VkShaderModule frag = createShaderModule(liquidblur::spirv::kfullscreen_frag,
                                                 liquidblur::spirv::kfullscreen_fragSize);
        if (!vert || !frag) throw std::runtime_error("Could not create fullscreen shader modules.");

        VkDescriptorSetLayoutBinding binding{};
        binding.binding = 0;
        binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        binding.descriptorCount = 1;
        binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        setInfo.bindingCount = 1;
        setInfo.pBindings = &binding;
        check(vkCreateDescriptorSetLayout(device_, &setInfo, nullptr, &descriptorSetLayout_),
              "vkCreateDescriptorSetLayout");

        VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        layoutInfo.setLayoutCount = 1;
        layoutInfo.pSetLayouts = &descriptorSetLayout_;
        check(vkCreatePipelineLayout(device_, &layoutInfo, nullptr, &pipelineLayout_),
              "vkCreatePipelineLayout");

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vert;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = frag;
        stages[1].pName = "main";

        VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo inputAssembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewportState{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewportState.viewportCount = 1;
        viewportState.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        raster.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState blendAttachment{};
        blendAttachment.colorWriteMask = 0xF;
        blendAttachment.blendEnable = VK_FALSE;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = 1;
        blend.pAttachments = &blendAttachment;
        const VkDynamicState dynamicStates[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = dynamicStates;

        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &vertexInput;
        info.pInputAssemblyState = &inputAssembly;
        info.pViewportState = &viewportState;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &multisample;
        info.pColorBlendState = &blend;
        info.pDynamicState = &dynamic;
        info.layout = pipelineLayout_;
        info.renderPass = renderPass_;
        info.subpass = 0;
        check(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline_),
              "vkCreateGraphicsPipelines");
        vkDestroyShaderModule(device_, vert, nullptr);
        vkDestroyShaderModule(device_, frag, nullptr);
    }

    VkShaderModule createShaderModule(const uint32_t* code, uint32_t size) {
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize = size;
        info.pCode = code;
        VkShaderModule module = VK_NULL_HANDLE;
        if (vkCreateShaderModule(device_, &info, nullptr, &module) != VK_SUCCESS) return VK_NULL_HANDLE;
        return module;
    }

    uint32_t findMemoryType(uint32_t allowed, VkMemoryPropertyFlags required) const {
        VkPhysicalDeviceMemoryProperties properties{};
        vkGetPhysicalDeviceMemoryProperties(physical_, &properties);
        for (uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
            const VkMemoryPropertyFlags flags = properties.memoryTypes[i].propertyFlags;
            if ((allowed & (1u << i)) && (flags & required) == required) return i;
        }
        throw std::runtime_error("No suitable Vulkan memory type.");
    }

    void createBackground() {
        Image image;
        if (!loadPpmFromAsset(assets_, "wallpaper.ppm", image)) {
            makeProceduralBackground(extent_.width, extent_.height, image);
        }
        if (image.width != extent_.width || image.height != extent_.height) {
            image = scaleImage(image, extent_.width, extent_.height);
        }

        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = VK_FORMAT_R8G8B8A8_UNORM;
        info.extent = {extent_.width, extent_.height, 1};
        info.mipLevels = 1;
        info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        check(vkCreateImage(device_, &info, nullptr, &backgroundImage_), "vkCreateImage(background)");
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device_, backgroundImage_, &requirements);
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = findMemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        check(vkAllocateMemory(device_, &allocation, nullptr, &backgroundMemory_), "vkAllocateMemory(background)");
        check(vkBindImageMemory(device_, backgroundImage_, backgroundMemory_, 0), "vkBindImageMemory(background)");

        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = backgroundImage_;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = VK_FORMAT_R8G8B8A8_UNORM;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        check(vkCreateImageView(device_, &view, nullptr, &backgroundView_), "vkCreateImageView(background)");

        const VkDeviceSize bytes = static_cast<VkDeviceSize>(extent_.width) * extent_.height * 4u;
        VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bufferInfo.size = bytes;
        bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VkBuffer staging{};
        VkDeviceMemory stagingMemory{};
        check(vkCreateBuffer(device_, &bufferInfo, nullptr, &staging), "vkCreateBuffer(staging)");
        vkGetBufferMemoryRequirements(device_, staging, &requirements);
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = findMemoryType(requirements.memoryTypeBits,
                                                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
        check(vkAllocateMemory(device_, &allocation, nullptr, &stagingMemory), "vkAllocateMemory(staging)");
        check(vkBindBufferMemory(device_, staging, stagingMemory, 0), "vkBindBufferMemory(staging)");
        void* mapped = nullptr;
        check(vkMapMemory(device_, stagingMemory, 0, bytes, 0, &mapped), "vkMapMemory(staging)");
        std::memcpy(mapped, image.rgba.data(), static_cast<size_t>(bytes));
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = stagingMemory;
        range.offset = 0;
        range.size = VK_WHOLE_SIZE;
        check(vkFlushMappedMemoryRanges(device_, 1, &range), "vkFlushMappedMemoryRanges");
        vkUnmapMemory(device_, stagingMemory);

        VkCommandBuffer cmd = beginOneTime();
        VkImageMemoryBarrier toTransfer{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        toTransfer.srcAccessMask = 0;
        toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.image = backgroundImage_;
        toTransfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &toTransfer);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {extent_.width, extent_.height, 1};
        vkCmdCopyBufferToImage(cmd, staging, backgroundImage_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        VkImageMemoryBarrier toSampled{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        toSampled.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toSampled.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        toSampled.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toSampled.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toSampled.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toSampled.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toSampled.image = backgroundImage_;
        toSampled.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &toSampled);
        endOneTime(cmd);

        vkDestroyBuffer(device_, staging, nullptr);
        vkFreeMemory(device_, stagingMemory, nullptr);
    }

    VkCommandBuffer beginOneTime() {
        VkCommandBufferAllocateInfo allocation{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocation.commandPool = commandPool_;
        allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocation.commandBufferCount = 1;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        check(vkAllocateCommandBuffers(device_, &allocation, &cmd), "vkAllocateCommandBuffers(one-time)");
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer(one-time)");
        return cmd;
    }

    void endOneTime(VkCommandBuffer cmd) {
        check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer(one-time)");
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        check(vkQueueSubmit(queue_, 1, &submit, VK_NULL_HANDLE), "vkQueueSubmit(one-time)");
        check(vkQueueWaitIdle(queue_), "vkQueueWaitIdle(one-time)");
        vkFreeCommandBuffers(device_, commandPool_, 1, &cmd);
    }

    void createGlassAndBlur() {
        liquidblur::Config blurConfig;
        blurConfig.maxMipLevels = 0;
        blurConfig.blurRadiusPx = settings_.radius.load();
        blurConfig.mipBlendSigma = 1.0f;
        blurConfig.outputWidth = extent_.width;
        blurConfig.outputHeight = extent_.height;
        const liquidblur::VulkanContext context{physical_, device_, queue_, queueFamily_};
        const liquidblur::Status blurStatus = blur_.initialize(blurConfig, context);
        if (blurStatus != liquidblur::Status::Ok) {
            throw std::runtime_error(std::string("BlurSDK::initialize: ") + blur_.lastError());
        }
        const liquidblur::Status blurSet = blur_.setBlur(settings_.radius.load(), 1.0f);
        if (blurSet != liquidblur::Status::Ok) {
            throw std::runtime_error(std::string("BlurSDK::setBlur: ") + blur_.lastError());
        }

        liquidglass::Config glassConfig;
        glassConfig.outputWidth = extent_.width;
        glassConfig.outputHeight = extent_.height;
        const liquidglass::VulkanContext glassContext{physical_, device_, queue_, queueFamily_};
        const liquidglass::Status glassStatus = glass_.initialize(glassConfig, glassContext);
        if (glassStatus != liquidglass::Status::Ok) {
            throw std::runtime_error(std::string("GlassSDK::initialize: ") + glass_.lastError());
        }
    }

    void updateGraphicsDescriptor() {
        if (descriptorSet_ == VK_NULL_HANDLE) {
            VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
            VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            pool.maxSets = 1;
            pool.poolSizeCount = 1;
            pool.pPoolSizes = &size;
            check(vkCreateDescriptorPool(device_, &pool, nullptr, &descriptorPool_),
                  "vkCreateDescriptorPool");
            VkDescriptorSetAllocateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            allocation.descriptorPool = descriptorPool_;
            allocation.descriptorSetCount = 1;
            allocation.pSetLayouts = &descriptorSetLayout_;
            check(vkAllocateDescriptorSets(device_, &allocation, &descriptorSet_),
                  "vkAllocateDescriptorSets");
        }
        const liquidglass::VulkanOutput glassOutput = glass_.output();
        VkDescriptorImageInfo imageInfo{};
        imageInfo.sampler = sampler_;
        imageInfo.imageView = glassOutput.imageView;
        imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = descriptorSet_;
        write.dstBinding = 0;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.descriptorCount = 1;
        write.pImageInfo = &imageInfo;
        vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
    }

    // ---- frame --------------------------------------------------------------
    void drawFrame() {
        vkWaitForFences(device_, 1, &inFlight_, VK_TRUE, UINT64_MAX);
        // Do not block forever on acquire: SurfaceView can be torn down while the
        // render thread is waiting for an image, and stop() must be able to join.
        const uint64_t acquireTimeoutNs = 100ull * 1000ull * 1000ull;
        VkResult acquire = vkAcquireNextImageKHR(device_, swapchain_, acquireTimeoutNs,
                                                 imageAvailable_, VK_NULL_HANDLE, &imageIndex_);
        if (acquire == VK_TIMEOUT || acquire == VK_NOT_READY) return;
        if (acquire == VK_ERROR_OUT_OF_DATE_KHR) {
            pendingWidth_.store(ANativeWindow_getWidth(window_) > 0 ? ANativeWindow_getWidth(window_) : extent_.width);
            pendingHeight_.store(ANativeWindow_getHeight(window_) > 0 ? ANativeWindow_getHeight(window_) : extent_.height);
            forceRecreate_ = true;
            return;
        }
        if (acquire != VK_SUCCESS && acquire != VK_SUBOPTIMAL_KHR) {
            throw std::runtime_error("vkAcquireNextImageKHR failed.");
        }
        vkResetFences(device_, 1, &inFlight_);
        check(vkResetCommandBuffer(commandBuffer_, 0), "vkResetCommandBuffer");
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(commandBuffer_, &begin), "vkBeginCommandBuffer");

        const float radius = settings_.radius.load();
        const liquidblur::Status blurSet = blur_.setBlur(radius, 1.0f);
        if (blurSet != liquidblur::Status::Ok) {
            throw std::runtime_error(std::string("BlurSDK::setBlur: ") + blur_.lastError());
        }
        liquidblur::VulkanInput blurInput;
        blurInput.imageView = backgroundView_;
        blurInput.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        blurInput.width = extent_.width;
        blurInput.height = extent_.height;
        const liquidblur::Status blurStatus = blur_.record(commandBuffer_, blurInput, 0);
        if (blurStatus != liquidblur::Status::Ok) {
            throw std::runtime_error(std::string("BlurSDK::record: ") + blur_.lastError());
        }

        const liquidblur::VulkanOutput blurOutput = blur_.output();
        liquidglass::VulkanInput glassInput;
        glassInput.imageView = blurOutput.imageView;
        glassInput.layout = blurOutput.layout;
        glassInput.width = blurOutput.width;
        glassInput.height = blurOutput.height;
        liquidglass::Panel panel;
        panel.x = static_cast<float>(extent_.width) * 0.06f;
        panel.y = static_cast<float>(extent_.height) * 0.07f;
        panel.width = static_cast<float>(extent_.width) * 0.88f;
        panel.height = static_cast<float>(extent_.height) * 0.40f;
        panel.cornerRadius = settings_.corner.load();
        panel.refractionHeight = settings_.refractionHeight.load();
        panel.refractionAmount = settings_.refractionAmount.load();
        panel.dispersion = settings_.dispersion.load();
        panel.depth = 0.5f;
        panel.tint = settings_.tint.load();
        panel.edgeHighlight = settings_.edge.load();
        panel.shadowRadius = settings_.shadow.load();
        panel.shadowStrength = 0.38f;
        const liquidglass::Status glassStatus = glass_.record(commandBuffer_, glassInput, panel, 0);
        if (glassStatus != liquidglass::Status::Ok) {
            throw std::runtime_error(std::string("GlassSDK::record: ") + glass_.lastError());
        }
        const liquidglass::VulkanOutput glassOutput = glass_.output();

        VkImageMemoryBarrier glassToSample{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        glassToSample.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        glassToSample.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        glassToSample.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        glassToSample.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        glassToSample.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        glassToSample.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        glassToSample.image = glassOutput.image;
        glassToSample.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(commandBuffer_, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr,
                             1, &glassToSample);

        VkImageMemoryBarrier toColor{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        toColor.srcAccessMask = 0;
        toColor.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        toColor.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toColor.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        toColor.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toColor.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toColor.image = swapImages_[imageIndex_];
        toColor.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(commandBuffer_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr,
                             1, &toColor);

        VkClearValue clear{};
        clear.color = {{0.02f, 0.03f, 0.05f, 1.0f}};
        VkRenderPassBeginInfo renderBegin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        renderBegin.renderPass = renderPass_;
        renderBegin.framebuffer = framebuffers_[imageIndex_];
        renderBegin.renderArea.offset = {0, 0};
        renderBegin.renderArea.extent = extent_;
        renderBegin.clearValueCount = 1;
        renderBegin.pClearValues = &clear;
        vkCmdBeginRenderPass(commandBuffer_, &renderBegin, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(commandBuffer_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
        vkCmdBindDescriptorSets(commandBuffer_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                                0, 1, &descriptorSet_, 0, nullptr);
        VkViewport viewport{0.0f, 0.0f, static_cast<float>(extent_.width),
                            static_cast<float>(extent_.height), 0.0f, 1.0f};
        VkRect2D scissor{{0, 0}, extent_};
        vkCmdSetViewport(commandBuffer_, 0, 1, &viewport);
        vkCmdSetScissor(commandBuffer_, 0, 1, &scissor);
        vkCmdDraw(commandBuffer_, 3, 1, 0, 0);
        vkCmdEndRenderPass(commandBuffer_);
        check(vkEndCommandBuffer(commandBuffer_), "vkEndCommandBuffer");

        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        VkSemaphore wait[] = {imageAvailable_};
        VkPipelineStageFlags waitStages[] = {VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = wait;
        submit.pWaitDstStageMask = waitStages;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &commandBuffer_;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &renderFinished_;
        check(vkQueueSubmit(queue_, 1, &submit, inFlight_), "vkQueueSubmit");

        VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &renderFinished_;
        present.swapchainCount = 1;
        present.pSwapchains = &swapchain_;
        present.pImageIndices = &imageIndex_;
        const VkResult presentResult = vkQueuePresentKHR(queue_, &present);
        if (presentResult == VK_ERROR_OUT_OF_DATE_KHR || presentResult == VK_SUBOPTIMAL_KHR ||
            acquire == VK_SUBOPTIMAL_KHR) {
            int w = ANativeWindow_getWidth(window_);
            int h = ANativeWindow_getHeight(window_);
            if (w > 0 && h > 0) {
                pendingWidth_.store(w);
                pendingHeight_.store(h);
            }
            forceRecreate_ = true;
        }
        updateFps();
    }

    void updateFps() {
        const auto now = std::chrono::steady_clock::now();
        ++frames_;
        const double elapsed = std::chrono::duration<double>(now - fpsStart_).count();
        if (elapsed >= 0.5) {
            fps_.store(static_cast<float>(frames_ / elapsed));
            frames_ = 0;
            fpsStart_ = now;
        }
    }

    // ---- teardown -----------------------------------------------------------
    void destroyGraphics() {
        if (descriptorPool_) vkDestroyDescriptorPool(device_, descriptorPool_, nullptr);
        descriptorPool_ = VK_NULL_HANDLE;
        descriptorSet_ = VK_NULL_HANDLE;
        if (pipeline_) vkDestroyPipeline(device_, pipeline_, nullptr);
        pipeline_ = VK_NULL_HANDLE;
        if (pipelineLayout_) vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
        pipelineLayout_ = VK_NULL_HANDLE;
        if (descriptorSetLayout_) vkDestroyDescriptorSetLayout(device_, descriptorSetLayout_, nullptr);
        descriptorSetLayout_ = VK_NULL_HANDLE;
        if (sampler_) vkDestroySampler(device_, sampler_, nullptr);
        sampler_ = VK_NULL_HANDLE;
    }

    void destroyBackground() {
        if (backgroundView_) vkDestroyImageView(device_, backgroundView_, nullptr);
        backgroundView_ = VK_NULL_HANDLE;
        if (backgroundImage_) vkDestroyImage(device_, backgroundImage_, nullptr);
        backgroundImage_ = VK_NULL_HANDLE;
        if (backgroundMemory_) vkFreeMemory(device_, backgroundMemory_, nullptr);
        backgroundMemory_ = VK_NULL_HANDLE;
    }

    void destroyGlassAndBlur() {
        blur_.reset();
        glass_.reset();
    }

    void destroySwapchain() {
        for (auto framebuffer : framebuffers_) {
            if (framebuffer) vkDestroyFramebuffer(device_, framebuffer, nullptr);
        }
        framebuffers_.clear();
        for (auto view : swapViews_) {
            if (view) vkDestroyImageView(device_, view, nullptr);
        }
        swapViews_.clear();
        swapImages_.clear();
        if (renderPass_) vkDestroyRenderPass(device_, renderPass_, nullptr);
        renderPass_ = VK_NULL_HANDLE;
        if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }

    void destroyAll() {
        if (device_) vkDeviceWaitIdle(device_);
        destroySwapchain();
        destroyGlassAndBlur();
        destroyBackground();
        destroyGraphics();
        if (inFlight_) vkDestroyFence(device_, inFlight_, nullptr);
        inFlight_ = VK_NULL_HANDLE;
        if (renderFinished_) vkDestroySemaphore(device_, renderFinished_, nullptr);
        renderFinished_ = VK_NULL_HANDLE;
        if (imageAvailable_) vkDestroySemaphore(device_, imageAvailable_, nullptr);
        imageAvailable_ = VK_NULL_HANDLE;
        if (commandPool_) vkDestroyCommandPool(device_, commandPool_, nullptr);
        commandPool_ = VK_NULL_HANDLE;
        commandBuffer_ = VK_NULL_HANDLE;
        if (device_) vkDestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
        if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
        surface_ = VK_NULL_HANDLE;
        if (instance_) vkDestroyInstance(instance_, nullptr);
        instance_ = VK_NULL_HANDLE;
        physical_ = VK_NULL_HANDLE;
        queue_ = VK_NULL_HANDLE;
        swapchainFormat_ = VK_FORMAT_UNDEFINED;
        extent_ = {};
    }

    ANativeWindow* window_ = nullptr;
    AAssetManager* assets_ = nullptr;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<uint32_t> pendingWidth_{1080};
    std::atomic<uint32_t> pendingHeight_{2400};
    Settings settings_;
    std::atomic<float> fps_{0.0f};
    bool forceRecreate_ = false;
    mutable std::mutex errorMutex_;
    std::string error_;
    std::string deviceName_;

    VkInstance instance_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t queueFamily_ = 0;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swapchainFormat_ = VK_FORMAT_UNDEFINED;
    VkExtent2D extent_{};
    std::vector<VkImage> swapImages_;
    std::vector<VkImageView> swapViews_;
    std::vector<VkFramebuffer> framebuffers_;
    VkRenderPass renderPass_ = VK_NULL_HANDLE;
    VkCommandPool commandPool_ = VK_NULL_HANDLE;
    VkCommandBuffer commandBuffer_ = VK_NULL_HANDLE;
    VkSemaphore imageAvailable_ = VK_NULL_HANDLE;
    VkSemaphore renderFinished_ = VK_NULL_HANDLE;
    VkFence inFlight_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout descriptorSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool_ = VK_NULL_HANDLE;
    VkDescriptorSet descriptorSet_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    uint32_t imageIndex_ = 0;

    liquidblur::BlurSDK blur_;
    liquidglass::GlassSDK glass_;
    VkImage backgroundImage_ = VK_NULL_HANDLE;
    VkDeviceMemory backgroundMemory_ = VK_NULL_HANDLE;
    VkImageView backgroundView_ = VK_NULL_HANDLE;

    uint32_t frames_ = 0;
    std::chrono::steady_clock::time_point fpsStart_ = std::chrono::steady_clock::now();
};

Renderer* fromHandle(jlong handle) {
    return reinterpret_cast<Renderer*>(handle);
}

} // namespace

extern "C" JNIEXPORT jlong JNICALL
Java_com_doubao_liquidglassvulkan_LiquidGlassView_nativeCreate(JNIEnv*, jobject) {
    return reinterpret_cast<jlong>(new Renderer());
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_doubao_liquidglassvulkan_LiquidGlassView_nativeStart(
        JNIEnv* env, jobject, jlong handle, jobject surface, jobject assets, jint width, jint height) {
    Renderer* renderer = fromHandle(handle);
    if (!renderer || !surface) return JNI_FALSE;
    ANativeWindow* window = ANativeWindow_fromSurface(env, surface);
    if (!window) return JNI_FALSE;
    AAssetManager* assetManager = assets ? AAssetManager_fromJava(env, assets) : nullptr;
    const bool ok = renderer->start(window, assetManager, width, height);
    ANativeWindow_release(window);
    return ok ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_doubao_liquidglassvulkan_LiquidGlassView_nativeStop(JNIEnv*, jobject, jlong handle) {
    if (Renderer* renderer = fromHandle(handle)) renderer->stop();
}

extern "C" JNIEXPORT void JNICALL
Java_com_doubao_liquidglassvulkan_LiquidGlassView_nativeResize(
        JNIEnv*, jobject, jlong handle, jint width, jint height) {
    if (Renderer* renderer = fromHandle(handle)) renderer->resize(width, height);
}

extern "C" JNIEXPORT void JNICALL
Java_com_doubao_liquidglassvulkan_LiquidGlassView_nativeSetParams(
        JNIEnv*, jobject, jlong handle, jfloat radius, jfloat corner, jfloat refractionHeight,
        jfloat refractionAmount, jfloat dispersion, jfloat shadow, jfloat tint, jfloat edge) {
    if (Renderer* renderer = fromHandle(handle)) {
        renderer->setParams(radius, corner, refractionHeight, refractionAmount,
                            dispersion, shadow, tint, edge);
    }
}

extern "C" JNIEXPORT jfloat JNICALL
Java_com_doubao_liquidglassvulkan_LiquidGlassView_nativeGetFps(JNIEnv*, jobject, jlong handle) {
    Renderer* renderer = fromHandle(handle);
    return renderer ? renderer->fps() : 0.0f;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_doubao_liquidglassvulkan_LiquidGlassView_nativeGetError(JNIEnv* env, jobject, jlong handle) {
    Renderer* renderer = fromHandle(handle);
    const std::string error = renderer ? renderer->error() : "native handle is null";
    return env->NewStringUTF(error.c_str());
}

extern "C" JNIEXPORT void JNICALL
Java_com_doubao_liquidglassvulkan_LiquidGlassView_nativeDestroy(JNIEnv*, jobject, jlong handle) {
    Renderer* renderer = fromHandle(handle);
    if (renderer) {
        renderer->stop();
        delete renderer;
    }
}
