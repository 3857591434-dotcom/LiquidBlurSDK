// LiquidBlurSDK 0.3.0 — headless Vulkan 1.1 demo.
//
// Loads a PPM (P6) image, uploads it, runs the SDK's compute blur on the GPU,
// reads the result back and writes another PPM. Works on a real GPU and on
// Mesa's lavapipe software Vulkan device.
//
// Build:  cmake -S . -B build && cmake --build build -j
// Run:    ./build/demo/liquidblur_demo --input assets/wallpaper.ppm --output out/blur.ppm

#include <liquidblur/BlurSDK.h>
#if defined(LIQUIDBLUR_HAS_GLASS)
#include <liquidglass/GlassSDK.h>
#endif

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

struct DemoError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

void check(VkResult result, const char* what) {
    if (result != VK_SUCCESS) {
        throw DemoError(std::string(what) + " failed (VkResult=" + std::to_string(static_cast<int>(result)) + ")");
    }
}

struct ValidationCounters {
    uint32_t errors = 0;
    uint32_t warnings = 0;
};
ValidationCounters g_validation;

VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                             VkDebugUtilsMessageTypeFlagsEXT,
                                             const VkDebugUtilsMessengerCallbackDataEXT* data,
                                             void*) {
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        ++g_validation.errors;
        std::fprintf(stderr, "[validation][error] %s\n", data->pMessage);
    } else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        ++g_validation.warnings;
        std::fprintf(stderr, "[validation][warning] %s\n", data->pMessage);
    }
    return VK_FALSE;
}

struct Image {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba;
};

bool readPpm(const std::string& path, Image& image, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "Cannot open " + path;
        return false;
    }
    auto nextToken = [&](std::string& token) -> bool {
        token.clear();
        char c = 0;
        while (in.get(c)) {
            if (std::isspace(static_cast<unsigned char>(c))) continue;
            if (c == '#') {
                std::string line;
                std::getline(in, line);
                continue;
            }
            token.push_back(c);
            while (in.get(c)) {
                if (std::isspace(static_cast<unsigned char>(c))) break;
                if (c == '#') {
                    std::string line;
                    std::getline(in, line);
                    break;
                }
                token.push_back(c);
            }
            return true;
        }
        return false;
    };

    std::string magic, widthText, heightText, maxText;
    if (!nextToken(magic) || !nextToken(widthText) || !nextToken(heightText) || !nextToken(maxText)) {
        error = "Invalid PPM header";
        return false;
    }
    if (magic != "P6") {
        error = "Only binary PPM (P6) is supported";
        return false;
    }
    const int w = std::atoi(widthText.c_str());
    const int h = std::atoi(heightText.c_str());
    const int maxValue = std::atoi(maxText.c_str());
    if (w <= 0 || h <= 0 || maxValue != 255) {
        error = "PPM must have maxval 255 and positive dimensions";
        return false;
    }
    image.width = static_cast<uint32_t>(w);
    image.height = static_cast<uint32_t>(h);
    image.rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * static_cast<size_t>(h) * 3u);
    if (!in.read(reinterpret_cast<char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()))) {
        error = "PPM pixel data is truncated";
        return false;
    }
    for (size_t i = 0; i < static_cast<size_t>(w) * static_cast<size_t>(h); ++i) {
        image.rgba[i * 4 + 0] = rgb[i * 3 + 0];
        image.rgba[i * 4 + 1] = rgb[i * 3 + 1];
        image.rgba[i * 4 + 2] = rgb[i * 3 + 2];
        image.rgba[i * 4 + 3] = 255;
    }
    return true;
}

bool writePpm(const std::string& path, const Image& image, std::string& error) {
    std::ofstream out(path, std::ios::binary);
    if (!out) {
        error = "Cannot create " + path;
        return false;
    }
    out << "P6\n" << image.width << " " << image.height << "\n255\n";
    for (size_t i = 0; i < static_cast<size_t>(image.width) * image.height; ++i) {
        const uint8_t rgb[3] = {image.rgba[i * 4 + 0], image.rgba[i * 4 + 1], image.rgba[i * 4 + 2]};
        out.write(reinterpret_cast<const char*>(rgb), 3);
    }
    return static_cast<bool>(out);
}

uint32_t findMemoryType(VkPhysicalDevice physical, uint32_t allowed, VkMemoryPropertyFlags required) {
    VkPhysicalDeviceMemoryProperties properties{};
    vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    const VkMemoryPropertyFlags disallowed =
        VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT | VK_MEMORY_PROPERTY_PROTECTED_BIT;
    for (uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
        const VkMemoryPropertyFlags flags = properties.memoryTypes[i].propertyFlags;
        if ((allowed & (1u << i)) && (flags & required) == required && (flags & disallowed) == 0) return i;
    }
    throw DemoError("No matching Vulkan memory type");
}

struct Texture {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t width = 0;
    uint32_t height = 0;
};

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
};

Texture createTexture(VkDevice device, VkPhysicalDevice physical, uint32_t width, uint32_t height,
                      VkImageUsageFlags extraUsage) {
    Texture texture{};
    texture.width = width;
    texture.height = height;
    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
    imageInfo.extent = {width, height, 1};
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | extraUsage;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    check(vkCreateImage(device, &imageInfo, nullptr, &texture.image), "vkCreateImage");

    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device, texture.image, &requirements);
    VkMemoryAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = findMemoryType(physical, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    check(vkAllocateMemory(device, &allocation, nullptr, &texture.memory), "vkAllocateMemory(image)");
    check(vkBindImageMemory(device, texture.image, texture.memory, 0), "vkBindImageMemory");

    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = texture.image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
    viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    viewInfo.subresourceRange.baseMipLevel = 0;
    viewInfo.subresourceRange.levelCount = 1;
    viewInfo.subresourceRange.baseArrayLayer = 0;
    viewInfo.subresourceRange.layerCount = 1;
    check(vkCreateImageView(device, &viewInfo, nullptr, &texture.view), "vkCreateImageView");
    return texture;
}

void destroyTexture(VkDevice device, Texture& texture) {
    if (texture.view) vkDestroyImageView(device, texture.view, nullptr);
    if (texture.image) vkDestroyImage(device, texture.image, nullptr);
    if (texture.memory) vkFreeMemory(device, texture.memory, nullptr);
    texture = {};
}

Buffer createBuffer(VkDevice device, VkPhysicalDevice physical, VkDeviceSize size, VkBufferUsageFlags usage,
                    VkMemoryPropertyFlags properties) {
    Buffer buffer{};
    buffer.size = size;
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    check(vkCreateBuffer(device, &info, nullptr, &buffer.buffer), "vkCreateBuffer");

    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, buffer.buffer, &requirements);
    VkMemoryAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = findMemoryType(physical, requirements.memoryTypeBits, properties);
    check(vkAllocateMemory(device, &allocation, nullptr, &buffer.memory), "vkAllocateMemory(buffer)");
    check(vkBindBufferMemory(device, buffer.buffer, buffer.memory, 0), "vkBindBufferMemory");
    return buffer;
}

void destroyBuffer(VkDevice device, Buffer& buffer) {
    if (buffer.buffer) vkDestroyBuffer(device, buffer.buffer, nullptr);
    if (buffer.memory) vkFreeMemory(device, buffer.memory, nullptr);
    buffer = {};
}

VkCommandBuffer allocateCommandBuffer(VkDevice device, VkCommandPool pool) {
    VkCommandBufferAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocation.commandPool = pool;
    allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocation.commandBufferCount = 1;
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    check(vkAllocateCommandBuffers(device, &allocation, &commandBuffer), "vkAllocateCommandBuffers");
    return commandBuffer;
}

void beginCommandBuffer(VkCommandBuffer commandBuffer, bool oneTime) {
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = oneTime ? VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT : 0;
    check(vkBeginCommandBuffer(commandBuffer, &begin), "vkBeginCommandBuffer");
}

void submitAndWait(VkDevice device, VkQueue queue, VkCommandBuffer commandBuffer, VkFence fence) {
    check(vkEndCommandBuffer(commandBuffer), "vkEndCommandBuffer");
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commandBuffer;
    check(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit");
    check(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
}

Texture uploadImage(VkDevice device, VkPhysicalDevice physical, VkCommandPool pool, VkQueue queue,
                    const Image& image) {
    Texture texture = createTexture(device, physical, image.width, image.height, 0);
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(image.width) * image.height * 4u;
    Buffer staging = createBuffer(device, physical, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    void* mapped = nullptr;
    check(vkMapMemory(device, staging.memory, 0, bytes, 0, &mapped), "vkMapMemory");
    std::memcpy(mapped, image.rgba.data(), static_cast<size_t>(bytes));
    VkMappedMemoryRange flushRange{};
    flushRange.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
    flushRange.memory = staging.memory;
    flushRange.offset = 0;
    flushRange.size = VK_WHOLE_SIZE;
    check(vkFlushMappedMemoryRanges(device, 1, &flushRange), "vkFlushMappedMemoryRanges(upload)");
    vkUnmapMemory(device, staging.memory);

    VkCommandBuffer cmd = allocateCommandBuffer(device, pool);
    beginCommandBuffer(cmd, true);

    VkImageMemoryBarrier toTransfer{};
    toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toTransfer.srcAccessMask = 0;
    toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.image = texture.image;
    toTransfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &toTransfer);

    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {image.width, image.height, 1};
    vkCmdCopyBufferToImage(cmd, staging.buffer, texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    VkImageMemoryBarrier toSampled{};
    toSampled.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toSampled.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toSampled.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    toSampled.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toSampled.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    toSampled.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toSampled.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toSampled.image = texture.image;
    toSampled.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &toSampled);

    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = VK_NULL_HANDLE;
    check(vkCreateFence(device, &fenceInfo, nullptr, &fence), "vkCreateFence");
    submitAndWait(device, queue, cmd, fence);
    vkDestroyFence(device, fence, nullptr);
    vkFreeCommandBuffers(device, pool, 1, &cmd);
    destroyBuffer(device, staging);
    return texture;
}

struct DeviceChoice {
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties properties{};
    uint32_t queueFamily = 0;
    uint32_t timestampValidBits = 0;
};

const char* deviceTypeName(VkPhysicalDeviceType type) {
    switch (type) {
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "integrated GPU";
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return "discrete GPU";
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return "virtual GPU";
        case VK_PHYSICAL_DEVICE_TYPE_CPU: return "CPU";
        default: return "other";
    }
}

DeviceChoice chooseDevice(VkInstance instance, int requestedIndex) {
    uint32_t count = 0;
    check(vkEnumeratePhysicalDevices(instance, &count, nullptr), "vkEnumeratePhysicalDevices");
    if (count == 0) throw DemoError("No Vulkan physical device found");
    std::vector<VkPhysicalDevice> devices(count);
    check(vkEnumeratePhysicalDevices(instance, &count, devices.data()), "vkEnumeratePhysicalDevices");

    for (uint32_t i = 0; i < count; ++i) {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(devices[i], &properties);
        const liquidblur::DeviceSupport support = liquidblur::BlurSDK::queryDeviceSupport(devices[i]);
        std::printf("[device %u] %s | Vulkan %u.%u.%u | %s | %s\n", i, properties.deviceName,
                    VK_VERSION_MAJOR(properties.apiVersion), VK_VERSION_MINOR(properties.apiVersion),
                    VK_VERSION_PATCH(properties.apiVersion), deviceTypeName(properties.deviceType),
                    support.supported ? "supported" : "unsupported");
        if (!support.supported) std::printf("           reason: %s\n", support.reason);
    }

    if (requestedIndex >= 0 && static_cast<uint32_t>(requestedIndex) >= count) {
        throw DemoError("Requested device index is out of range");
    }

    for (uint32_t i = 0; i < count; ++i) {
        if (requestedIndex >= 0 && static_cast<uint32_t>(requestedIndex) != i) continue;
        const liquidblur::DeviceSupport support = liquidblur::BlurSDK::queryDeviceSupport(devices[i]);
        if (!support.supported) {
            if (requestedIndex >= 0) throw DemoError(std::string("Requested device is unsupported: ") + support.reason);
            continue;
        }
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(devices[i], &properties);
        uint32_t familyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &familyCount, families.data());

        uint32_t chosen = UINT32_MAX;
        for (uint32_t f = 0; f < familyCount; ++f) {
            if ((families[f].queueFlags & VK_QUEUE_COMPUTE_BIT) == 0) continue;
            if ((families[f].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0) {
                chosen = f;
                break;
            }
            if (chosen == UINT32_MAX) chosen = f;
        }
        if (chosen == UINT32_MAX) throw DemoError("No compute queue family on the supported device");
        DeviceChoice choice{};
        choice.physical = devices[i];
        choice.properties = properties;
        choice.queueFamily = chosen;
        choice.timestampValidBits = families[chosen].timestampValidBits;
        return choice;
    }
    throw DemoError("No Vulkan 1.1 device satisfies the LiquidBlur requirements");
}

struct InstanceBundle {
    VkInstance instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
};

InstanceBundle createInstance(bool enableValidation) {
    auto enumerateVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
        vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
    if (!enumerateVersion) throw DemoError("Vulkan loader is older than 1.1 (no vkEnumerateInstanceVersion)");
    uint32_t loaderVersion = 0;
    check(enumerateVersion(&loaderVersion), "vkEnumerateInstanceVersion");
    if (loaderVersion < VK_API_VERSION_1_1) {
        throw DemoError("Vulkan loader reports " + std::to_string(VK_VERSION_MAJOR(loaderVersion)) + "." +
                        std::to_string(VK_VERSION_MINOR(loaderVersion)) + ", but Vulkan 1.1 is required");
    }

    uint32_t layerCount = 0;
    vkEnumerateInstanceLayerProperties(&layerCount, nullptr);
    std::vector<VkLayerProperties> layers(layerCount);
    vkEnumerateInstanceLayerProperties(&layerCount, layers.data());
    const bool hasValidationLayer =
        std::any_of(layers.begin(), layers.end(), [](const VkLayerProperties& layer) {
            return std::strcmp(layer.layerName, "VK_LAYER_KHRONOS_validation") == 0;
        });
    if (enableValidation && !hasValidationLayer) {
        throw DemoError("--validation was requested, but VK_LAYER_KHRONOS_validation is not installed");
    }

    uint32_t extensionCount = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &extensionCount, nullptr);
    std::vector<VkExtensionProperties> extensions(extensionCount);
    vkEnumerateInstanceExtensionProperties(nullptr, &extensionCount, extensions.data());
    const bool hasDebugUtils =
        std::any_of(extensions.begin(), extensions.end(), [](const VkExtensionProperties& extension) {
            return std::strcmp(extension.extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0;
        });

    const char* validationLayer = "VK_LAYER_KHRONOS_validation";
    std::vector<const char*> enabledLayers;
    std::vector<const char*> enabledExtensions;
    if (enableValidation) enabledLayers.push_back(validationLayer);
    if (enableValidation && hasDebugUtils) enabledExtensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);

    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "LiquidBlurSDK Vulkan 1.1 demo";
    appInfo.applicationVersion = VK_MAKE_VERSION(0, 3, 0);
    appInfo.pEngineName = "LiquidBlurSDK";
    appInfo.engineVersion = VK_MAKE_VERSION(0, 3, 0);
    appInfo.apiVersion = VK_API_VERSION_1_1;

    VkInstanceCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    createInfo.pApplicationInfo = &appInfo;
    createInfo.enabledLayerCount = static_cast<uint32_t>(enabledLayers.size());
    createInfo.ppEnabledLayerNames = enabledLayers.data();
    createInfo.enabledExtensionCount = static_cast<uint32_t>(enabledExtensions.size());
    createInfo.ppEnabledExtensionNames = enabledExtensions.data();

    InstanceBundle bundle{};
    check(vkCreateInstance(&createInfo, nullptr, &bundle.instance), "vkCreateInstance");
    std::printf("[loader] Vulkan %u.%u.%u\n", VK_VERSION_MAJOR(loaderVersion), VK_VERSION_MINOR(loaderVersion),
                VK_VERSION_PATCH(loaderVersion));

    if (enableValidation && hasDebugUtils) {
        VkDebugUtilsMessengerCreateInfoEXT messengerInfo{};
        messengerInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        messengerInfo.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT |
                                        VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
        messengerInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                                    VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                                    VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        messengerInfo.pfnUserCallback = debugCallback;
        auto createMessenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(bundle.instance, "vkCreateDebugUtilsMessengerEXT"));
        if (createMessenger) {
            check(createMessenger(bundle.instance, &messengerInfo, nullptr, &bundle.messenger),
                  "vkCreateDebugUtilsMessengerEXT");
        }
    }
    return bundle;
}

struct Options {
    std::string input;
    std::string output = "blur.ppm";
    std::string overlay;
    float radius = 24.0f;
    float sigma = 1.0f;
    float overlayOpacity = 0.2f;
    uint32_t levels = 0;
    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    uint32_t repeat = 1;
    int device = -1;
    bool validation = false;
    bool help = false;
#if defined(LIQUIDBLUR_HAS_GLASS)
    bool glass = false;
    float glassX = 380.0f;
    float glassY = 260.0f;
    float glassWidth = 840.0f;
    float glassHeight = 480.0f;
    float glassRadius = 48.0f;
    float glassRefractionHeight = 64.0f;
    float glassRefractionAmount = 40.0f;
    float glassDepth = 0.5f;
    float glassDispersion = 1.0f;
    float glassTint = 0.07f;
    float glassEdge = 0.16f;
    float glassShadowRadius = 28.0f;
    float glassShadowStrength = 0.35f;
#endif
};

void printHelp() {
    std::printf(
        "liquidblur_demo 0.3.0 (Vulkan 1.1 compute)\n"
        "  --input <file.ppm>        input image (P6, maxval 255), required\n"
        "  --output <file.ppm>       output image (default blur.ppm)\n"
        "  --overlay <file.ppm>      optional overlay composited before blur\n"
        "  --overlay-opacity <0..1>  overlay opacity (default 0.2)\n"
        "  --radius <px>             blur radius (default 24)\n"
        "  --sigma <value>           Gaussian sigma scale (default 1.0)\n"
        "  --levels <0..16>          max mip levels including level 0; 0 = full chain (default 0)\n"
        "  --out-width <px>          output width (default input width)\n"
        "  --out-height <px>         output height (default input height)\n"
        "  --repeat <n>              submit the blur n times (default 1)\n"
        "  --device <index>          pick a physical device by index\n"
#if defined(LIQUIDBLUR_HAS_GLASS)
        "  --glass                   composite a Liquid Glass panel over the blur\n"
        "  --panel-x/y <px>          panel top-left (default 380/260)\n"
        "  --panel-w/h <px>          panel size (default 840/480)\n"
        "  --panel-radius <px>       corner radius (default 48)\n"
        "  --refraction <px>         refractive rim height (default 64)\n"
        "  --refraction-amount <px>  rim displacement (default 40)\n"
        "  --dispersion <0..1>       chromatic dispersion (default 1)\n"
        "  --depth <0..1>            radial pull (default 0.5)\n"
        "  --shadow <px>             drop shadow radius (default 28)\n"
#endif
        "  --validation              enable VK_LAYER_KHRONOS_validation\n");
}

Options parseOptions(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) throw DemoError("Missing value after " + arg);
            return argv[++i];
        };
        if (arg == "--input") options.input = value();
        else if (arg == "--output") options.output = value();
        else if (arg == "--overlay") options.overlay = value();
        else if (arg == "--overlay-opacity") options.overlayOpacity = static_cast<float>(std::atof(value().c_str()));
        else if (arg == "--radius") options.radius = static_cast<float>(std::atof(value().c_str()));
        else if (arg == "--sigma") options.sigma = static_cast<float>(std::atof(value().c_str()));
        else if (arg == "--levels") options.levels = static_cast<uint32_t>(std::atoi(value().c_str()));
        else if (arg == "--out-width") options.outWidth = static_cast<uint32_t>(std::atoi(value().c_str()));
        else if (arg == "--out-height") options.outHeight = static_cast<uint32_t>(std::atoi(value().c_str()));
        else if (arg == "--repeat") options.repeat = static_cast<uint32_t>(std::atoi(value().c_str()));
        else if (arg == "--device") options.device = std::atoi(value().c_str());
        else if (arg == "--validation") options.validation = true;
#if defined(LIQUIDBLUR_HAS_GLASS)
        else if (arg == "--glass") options.glass = true;
        else if (arg == "--panel-x") options.glassX = static_cast<float>(std::atof(value().c_str()));
        else if (arg == "--panel-y") options.glassY = static_cast<float>(std::atof(value().c_str()));
        else if (arg == "--panel-w") options.glassWidth = static_cast<float>(std::atof(value().c_str()));
        else if (arg == "--panel-h") options.glassHeight = static_cast<float>(std::atof(value().c_str()));
        else if (arg == "--panel-radius") options.glassRadius = static_cast<float>(std::atof(value().c_str()));
        else if (arg == "--refraction") options.glassRefractionHeight = static_cast<float>(std::atof(value().c_str()));
        else if (arg == "--refraction-amount") options.glassRefractionAmount = static_cast<float>(std::atof(value().c_str()));
        else if (arg == "--dispersion") options.glassDispersion = static_cast<float>(std::atof(value().c_str()));
        else if (arg == "--depth") options.glassDepth = static_cast<float>(std::atof(value().c_str()));
        else if (arg == "--shadow") options.glassShadowRadius = static_cast<float>(std::atof(value().c_str()));
#endif
        else if (arg == "--help" || arg == "-h") options.help = true;
        else throw DemoError("Unknown argument: " + arg);
    }
    if (!options.help && options.input.empty()) throw DemoError("--input is required");
    if (options.repeat == 0) throw DemoError("--repeat must be at least 1");
    if (options.levels > 16) throw DemoError("--levels must be 0..16 (0 = full chain)");
    return options;
}

} // namespace

int main(int argc, char** argv) {
    try {
        const Options options = parseOptions(argc, argv);
        if (options.help) {
            printHelp();
            return 0;
        }

        Image inputImage;
        std::string error;
        if (!readPpm(options.input, inputImage, error)) throw DemoError(error);
        Image overlayImage;
        if (!options.overlay.empty() && !readPpm(options.overlay, overlayImage, error)) throw DemoError(error);

        InstanceBundle instanceBundle = createInstance(options.validation);
        VkInstance instance = instanceBundle.instance;
        DeviceChoice device = chooseDevice(instance, options.device);

        float priority = 1.0f;
        VkDeviceQueueCreateInfo queueInfo{};
        queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queueInfo.queueFamilyIndex = device.queueFamily;
        queueInfo.queueCount = 1;
        queueInfo.pQueuePriorities = &priority;
        VkPhysicalDeviceFeatures features{};
        VkDeviceCreateInfo deviceInfo{};
        deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        deviceInfo.queueCreateInfoCount = 1;
        deviceInfo.pQueueCreateInfos = &queueInfo;
        deviceInfo.pEnabledFeatures = &features;
        VkDevice vkDevice = VK_NULL_HANDLE;
        check(vkCreateDevice(device.physical, &deviceInfo, nullptr, &vkDevice), "vkCreateDevice");
        VkQueue queue = VK_NULL_HANDLE;
        vkGetDeviceQueue(vkDevice, device.queueFamily, 0, &queue);

        std::printf("[choose] %s | Vulkan %u.%u.%u | queue family %u | timestamps %s\n",
                    device.properties.deviceName, VK_VERSION_MAJOR(device.properties.apiVersion),
                    VK_VERSION_MINOR(device.properties.apiVersion), VK_VERSION_PATCH(device.properties.apiVersion),
                    device.queueFamily, device.timestampValidBits ? "yes" : "no");

        VkCommandPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = device.queueFamily;
        VkCommandPool commandPool = VK_NULL_HANDLE;
        check(vkCreateCommandPool(vkDevice, &poolInfo, nullptr, &commandPool), "vkCreateCommandPool");

        Texture inputTexture = uploadImage(vkDevice, device.physical, commandPool, queue, inputImage);
        Texture overlayTexture{};
        if (!options.overlay.empty()) {
            overlayTexture = uploadImage(vkDevice, device.physical, commandPool, queue, overlayImage);
        }

        liquidblur::BlurSDK blur;
        liquidblur::Config config;
        config.maxMipLevels = options.levels;
        config.blurRadiusPx = options.radius;
        config.mipBlendSigma = options.sigma;
        config.outputWidth = options.outWidth;
        config.outputHeight = options.outHeight;
        const liquidblur::VulkanContext context{device.physical, vkDevice, queue, device.queueFamily};
        const liquidblur::Status initStatus = blur.initialize(config, context);
        if (initStatus != liquidblur::Status::Ok) {
            throw DemoError(std::string("BlurSDK::initialize failed: ") + liquidblur::statusString(initStatus) +
                            " — " + blur.lastError());
        }
        const liquidblur::Status blurStatus = blur.setBlur(options.radius, options.sigma);
        if (blurStatus != liquidblur::Status::Ok) {
            throw DemoError(std::string("BlurSDK::setBlur failed: ") + blur.lastError());
        }

        const uint32_t outWidth = options.outWidth ? options.outWidth : inputImage.width;
        const uint32_t outHeight = options.outHeight ? options.outHeight : inputImage.height;
#if defined(LIQUIDBLUR_HAS_GLASS)
        liquidglass::GlassSDK glass;
        if (options.glass) {
            liquidglass::Config glassConfig;
            glassConfig.outputWidth = outWidth;
            glassConfig.outputHeight = outHeight;
            const liquidglass::VulkanContext glassContext{
                device.physical, vkDevice, queue, device.queueFamily};
            const liquidglass::Status glassInit = glass.initialize(glassConfig, glassContext);
            if (glassInit != liquidglass::Status::Ok) {
                throw DemoError(std::string("GlassSDK::initialize failed: ") +
                                liquidglass::statusString(glassInit) + " — " + glass.lastError());
            }
        }
#endif
        Buffer readback = createBuffer(vkDevice, device.physical,
                                       static_cast<VkDeviceSize>(outWidth) * outHeight * 4u,
                                       VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);

        VkQueryPool queryPool = VK_NULL_HANDLE;
        if (device.timestampValidBits > 0) {
            VkQueryPoolCreateInfo queryInfo{};
            queryInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
            queryInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
            queryInfo.queryCount = 2;
            check(vkCreateQueryPool(vkDevice, &queryInfo, nullptr, &queryPool), "vkCreateQueryPool");
        }

        VkCommandBuffer commandBuffer = allocateCommandBuffer(vkDevice, commandPool);
        VkFenceCreateInfo fenceInfo{};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        VkFence fence = VK_NULL_HANDLE;
        check(vkCreateFence(vkDevice, &fenceInfo, nullptr, &fence), "vkCreateFence");

        double totalGpuMs = 0.0;
        const auto cpuStart = std::chrono::steady_clock::now();
        for (uint32_t iteration = 0; iteration < options.repeat; ++iteration) {
            check(vkResetCommandBuffer(commandBuffer, 0), "vkResetCommandBuffer");
            beginCommandBuffer(commandBuffer, false);
            if (queryPool) {
                vkCmdResetQueryPool(commandBuffer, queryPool, 0, 2);
                vkCmdWriteTimestamp(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, queryPool, 0);
            }

            liquidblur::VulkanInput blurInput;
            blurInput.imageView = inputTexture.view;
            blurInput.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            blurInput.width = inputImage.width;
            blurInput.height = inputImage.height;
            if (overlayTexture.view) {
                blurInput.overlayImageView = overlayTexture.view;
                blurInput.overlayLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                // Small top-right HUD badge; the overlay texture is 4:3.
                blurInput.overlayRect[0] = 0.68f;
                blurInput.overlayRect[1] = 0.04f;
                blurInput.overlayRect[2] = 0.28f;
                blurInput.overlayRect[3] = 0.34f;
                blurInput.overlayOpacity = options.overlayOpacity;
            }
            const liquidblur::Status recordStatus = blur.record(commandBuffer, blurInput, 0);
            if (recordStatus != liquidblur::Status::Ok) {
                throw DemoError(std::string("BlurSDK::record failed: ") + liquidblur::statusString(recordStatus) +
                                " — " + blur.lastError());
            }
#if defined(LIQUIDBLUR_HAS_GLASS)
            if (options.glass) {
                const liquidblur::VulkanOutput blurOutput = blur.output();
                liquidglass::Panel panel;
                panel.x = options.glassX;
                panel.y = options.glassY;
                panel.width = options.glassWidth;
                panel.height = options.glassHeight;
                panel.cornerRadius = options.glassRadius;
                panel.refractionHeight = options.glassRefractionHeight;
                panel.refractionAmount = options.glassRefractionAmount;
                panel.depth = options.glassDepth;
                panel.dispersion = options.glassDispersion;
                panel.tint = options.glassTint;
                panel.edgeHighlight = options.glassEdge;
                panel.shadowRadius = options.glassShadowRadius;
                panel.shadowStrength = options.glassShadowStrength;
                liquidglass::VulkanInput glassInput;
                glassInput.imageView = blurOutput.imageView;
                glassInput.layout = blurOutput.layout;
                glassInput.width = blurOutput.width;
                glassInput.height = blurOutput.height;
                const liquidglass::Status glassStatus = glass.record(commandBuffer, glassInput, panel, 0);
                if (glassStatus != liquidglass::Status::Ok) {
                    throw DemoError(std::string("GlassSDK::record failed: ") +
                                    liquidglass::statusString(glassStatus) + " — " + glass.lastError());
                }
            }
#endif
            if (queryPool) {
                vkCmdWriteTimestamp(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, queryPool, 1);
            }

            VkImage outputImage = blur.output().image;
            VkImageView outputImageView = blur.output().imageView;
#if defined(LIQUIDBLUR_HAS_GLASS)
            if (options.glass) {
                const liquidglass::VulkanOutput glassOutput = glass.output();
                outputImage = glassOutput.image;
                outputImageView = glassOutput.imageView;
            }
#endif
            if (!outputImage || !outputImageView) throw DemoError("The selected output image is empty.");

            VkImageMemoryBarrier outputToTransfer{};
            outputToTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            outputToTransfer.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
            outputToTransfer.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            outputToTransfer.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
            outputToTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            outputToTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            outputToTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            outputToTransfer.image = outputImage;
            outputToTransfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &outputToTransfer);

            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {outWidth, outHeight, 1};
            vkCmdCopyImageToBuffer(commandBuffer, outputImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   readback.buffer, 1, &region);

            // Hand the image back in GENERAL for a tidy end state. record() re-acquires
            // its images from UNDEFINED, so it also accepts a sampling layout here.
            VkImageMemoryBarrier backToGeneral{};
            backToGeneral.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            backToGeneral.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            backToGeneral.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            backToGeneral.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            backToGeneral.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            backToGeneral.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            backToGeneral.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            backToGeneral.image = outputImage;
            backToGeneral.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &backToGeneral);

            VkBufferMemoryBarrier bufferToHost{};
            bufferToHost.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            bufferToHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            bufferToHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            bufferToHost.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            bufferToHost.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            bufferToHost.buffer = readback.buffer;
            bufferToHost.offset = 0;
            bufferToHost.size = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                                 0, 0, nullptr, 1, &bufferToHost, 0, nullptr);

            if (iteration > 0) check(vkResetFences(vkDevice, 1, &fence), "vkResetFences");
            submitAndWait(vkDevice, queue, commandBuffer, fence);

            if (queryPool) {
                uint64_t timestamps[2] = {0, 0};
                const VkResult queryResult = vkGetQueryPoolResults(
                    vkDevice, queryPool, 0, 2, sizeof(timestamps), timestamps, sizeof(uint64_t),
                    VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
                if (queryResult == VK_SUCCESS) {
                    totalGpuMs += static_cast<double>(timestamps[1] - timestamps[0]) *
                                  device.properties.limits.timestampPeriod / 1'000'000.0;
                }
            }
        }
        const auto cpuEnd = std::chrono::steady_clock::now();
        const double cpuMs = std::chrono::duration<double, std::milli>(cpuEnd - cpuStart).count();

        if (!queryPool) vkDeviceWaitIdle(vkDevice);
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(outWidth) * outHeight * 4u;
        void* mapped = nullptr;
        check(vkMapMemory(vkDevice, readback.memory, 0, bytes, 0, &mapped), "vkMapMemory(readback)");
        VkMappedMemoryRange range{};
        range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.memory = readback.memory;
        range.offset = 0;
        range.size = VK_WHOLE_SIZE;
        vkInvalidateMappedMemoryRanges(vkDevice, 1, &range);
        Image outputImage;
        outputImage.width = outWidth;
        outputImage.height = outHeight;
        outputImage.rgba.resize(static_cast<size_t>(bytes));
        std::memcpy(outputImage.rgba.data(), mapped, static_cast<size_t>(bytes));
        vkUnmapMemory(vkDevice, readback.memory);

        if (!writePpm(options.output, outputImage, error)) throw DemoError(error);

        std::printf("[blur] %ux%u -> %ux%u | %u mip levels | radius %.2f px | sigma %.2f\n",
                    inputImage.width, inputImage.height, outWidth, outHeight, blur.mipLevelCount(),
                    options.radius, options.sigma);
        if (queryPool) {
            std::printf("[gpu] %.3f ms average over %u frame(s)\n", totalGpuMs / options.repeat, options.repeat);
        }
        std::printf("[cpu] %.3f ms wall clock over %u frame(s)\n", cpuMs, options.repeat);
        std::printf("[out] %s\n", options.output.c_str());
        if (options.validation) {
            std::printf("[validation] %u error(s), %u warning(s)\n", g_validation.errors, g_validation.warnings);
        }

        blur.reset();
#if defined(LIQUIDBLUR_HAS_GLASS)
        glass.reset();
#endif
        if (queryPool) vkDestroyQueryPool(vkDevice, queryPool, nullptr);
        vkDestroyFence(vkDevice, fence, nullptr);
        vkFreeCommandBuffers(vkDevice, commandPool, 1, &commandBuffer);
        vkDestroyCommandPool(vkDevice, commandPool, nullptr);
        destroyBuffer(vkDevice, readback);
        destroyTexture(vkDevice, overlayTexture);
        destroyTexture(vkDevice, inputTexture);
        vkDeviceWaitIdle(vkDevice);
        vkDestroyDevice(vkDevice, nullptr);
        if (instanceBundle.messenger) {
            auto destroyMessenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
            if (destroyMessenger) destroyMessenger(instance, instanceBundle.messenger, nullptr);
        }
        vkDestroyInstance(instance, nullptr);
        return g_validation.errors == 0 ? 0 : 2;
    } catch (const DemoError& error) {
        std::fprintf(stderr, "[error] %s\n", error.what());
        return 1;
    }
}
