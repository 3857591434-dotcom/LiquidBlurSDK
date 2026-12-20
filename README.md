# LiquidBlurSDK

**Compute-only Vulkan 1.1 blur and liquid-glass compositing for renderers you already own.**

![Vulkan](https://img.shields.io/badge/Vulkan-1.1%2B-A41E22?logo=vulkan&logoColor=white)
![C++](https://img.shields.io/badge/C%2B%2B-17-00599C?logo=cplusplus&logoColor=white)
![Platform](https://img.shields.io/badge/Android%2010%2B%20%7C%20Linux-informational)
![Version](https://img.shields.io/badge/version-0.3.2-lightgrey)
![License](https://img.shields.io/badge/license-MIT-green)

LiquidBlurSDK is a small C++17 library for applications that already own a
Vulkan device. It never creates an instance or device, never submits work, never
waits on a queue and never reads pixels back - it records its passes into **your**
command buffer and hands you an image view.

| Module | Library | Responsibility |
| --- | --- | --- |
| **LiquidBlur** | `libliquidblur` | Mip-pyramid Gaussian blur with Catmull-Rom reconstruction |
| **Liquid Glass On Vulcan** | `libliquidglass` | Rounded glass panel: refraction, dispersion, rim light, shadow |

The second module is optional and has no link-time dependency on the first one.

## Highlights

- **Vulkan 1.1+, compute-only.** No OpenGL ES backend, no `vkQueueWaitIdle`, no CPU readback, no `glFinish`.
- **The app stays in charge.** The SDK borrows `VkPhysicalDevice`, `VkDevice` and a compute queue; it owns only its own images, pipelines and descriptor sets.
- **Stable ABI.** Fixed-size storage and opaque Vulkan handles only; no STL across the shared-library boundary.
- **Cheap radius changes.** Changing radius inside the same mip level only rewrites push constants.
- **Android-ready.** 16 KB page aligned, links only against `libvulkan.so`, `libm.so`, `libdl.so` and `libc.so`.

## How it works

```
input image -> copy.comp -> downsample.comp xN -> gaussian.comp (H then V) -> copy.comp -> output
                            mip pyramid          selected level         4-tap Catmull-Rom
```

For `blurRadiusPx = R` the SDK selects level `L = max(0, floor(log2(R)) - 1)`,
runs a 17-tap separable Gaussian at that level with sigma
`R / 2^L * mipBlendSigma`, then reconstructs the full-resolution result with
four bilinear fetches (4-tap Catmull-Rom).

## Frame acquisition on Android (read this before integrating)

The SDK samples a **`VkImage` you already own**. On Android 10-11 (API 29-30)
you do **not** need PixelCopy or a CPU Bitmap if you control the producer:

```
existing Compose / View content
  |- RenderNode (crop + optional scale in canvas)
  |    |- android.graphics.HardwareRenderer -> ImageReader Surface
  |         |- ImageReader(RGBA_8888, USAGE_GPU_SAMPLED_IMAGE | USAGE_GPU_COLOR_OUTPUT)
  |              |- Image.getHardwareBuffer()
  |                   |- VK_ANDROID_external_memory_android_hardware_buffer import
  |                        |- BlurSDK::record() (mipmap Gaussian) -> your presentation
```

`HardwareRenderer` (API 29) and `Image.getHardwareBuffer()` (API 28) are public
Android APIs; this path is GPU->GPU with no CPU readback. Keep the `Image` open
until the Vulkan submission using its `AHardwareBuffer` has completed. On
Android 12+ Compose/View apps can use the native `RenderEffect`/`BlurEffect`.

Full guide with code and synchronization rules:

- [`docs/FRAME_ACQUISITION.md`](docs/FRAME_ACQUISITION.md) (English)
- [`docs/FRAME_ACQUISITION.zh-CN.md`](docs/FRAME_ACQUISITION.zh-CN.md) (中文)

`PixelCopy.request(Window, Rect, Bitmap, ...)` remains the public fallback for
capturing an arbitrary window you do not produce; it is a GPU->CPU readback, so
scale the destination Bitmap down and measure latency.

## Requirements

- Vulkan 1.1+ physical device; create `VkInstance`/`VkDevice` with `apiVersion >= VK_API_VERSION_1_1`.
- One queue family with `VK_QUEUE_COMPUTE_BIT`; create command buffers from it.
- `VK_FORMAT_R8G8B8A8_UNORM` with storage, sampled, linear-filter and transfer-source support.
- For `AHardwareBuffer` input: device extension `VK_ANDROID_external_memory_android_hardware_buffer`.
- `glslc` at build time; CMake 3.22+, C++17, Python 3.
- Android: API 29 (Android 10) or newer, arm64-v8a.

## Build

```bash
# Android arm64-v8a
export ANDROID_NDK_HOME=/path/to/ndk/26.3.11579264
cmake -S . -B build-android \
  -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 \
  -DLIQUIDBLUR_BUILD_SHARED=ON -DLIQUIDBLUR_BUILD_DEMO=OFF \
  -DLIQUIDBLUR_GLSLC=$ANDROID_NDK_HOME/shader-tools/linux-x86_64/glslc
cmake --build build-android --config Release -j
```

Outputs `libliquidblur.so` and (with `LIQUIDBLUR_BUILD_LIQUID_GLASS=ON`) `libliquidglass.so`.

## Prebuilt binaries

The `prebuilt/` directory ships convenience artifacts from the **0.3.2** source:

| Path | Description |
| --- | --- |
| `prebuilt/arm64-v8a/libliquidblur.so` | Android arm64-v8a, NDK r26.3, API 29, stripped, 16 KB aligned (rebuilt for 0.3.2) |
| `prebuilt/arm64-v8a/libliquidglass.so` | Android arm64-v8a glass plugin (rebuilt for 0.3.2, includes 0.3.1 fixes) |
| `prebuilt/linux-x86_64/*.so` | Linux x86-64 shared libraries (0.3.0 host build; rebuild from source for 0.3.2 changes) |
| `prebuilt/linux-x86_64/liquidblur_demo` | Headless Linux demo binary |

See [`prebuilt/README.md`](prebuilt/README.md) for dependency and ABI details.

## Integrate

```cpp
#include <liquidblur/BlurSDK.h>

liquidblur::BlurSDK blur;
liquidblur::Config cfg;
cfg.maxMipLevels = 0;      // 0 = full chain
cfg.blurRadiusPx = 24.0f;
cfg.mipBlendSigma = 1.0f;
cfg.preserveAlpha = true;

liquidblur::VulkanContext ctx{physicalDevice, device, computeQueue, computeFamily};
if (blur.initialize(cfg, ctx) != liquidblur::Status::Ok) {
    // blur.lastError()
}

liquidblur::VulkanInput in{};
in.imageView = liveView;
in.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
in.width = width;
in.height = height;
blur.record(cmd, in, frameSlot);          // frameSlot 0..2
liquidblur::VulkanOutput out = blur.output();  // RGBA8, GENERAL
```

Glass compositing on top:

```cpp
#include <liquidglass/GlassSDK.h>

liquidglass::GlassSDK glass;
liquidglass::Config gcfg{width, height};
glass.initialize(gcfg, {physicalDevice, device, computeQueue, computeFamily});

liquidglass::Panel panel;
panel.x = 380; panel.y = 260; panel.width = 840; panel.height = 480;
panel.cornerRadius = 48; panel.refractionHeight = 72; panel.refractionAmount = 40;
panel.dispersion = 0.8f; panel.shadowRadius = 28;
glass.record(cmd, {out.imageView, out.layout, width, height}, panel, frameSlot);
```

Place the panel **inside** the screen; a panel filling the whole surface has no visible rim.

## API

### `liquidblur::BlurSDK`

| Member | Description |
| --- | --- |
| `static DeviceSupport queryDeviceSupport(VkPhysicalDevice)` | Checks API version, format features, push-constant size, workgroup limits and compute queue availability. Call before creating `VkDevice`. |
| `Status initialize(const Config&, const VulkanContext&)` | Creates pipelines, sampler, images and descriptor sets. Returns `Status::Busy` if already initialized. |
| `Status record(VkCommandBuffer, const VulkanInput&, uint32_t frameSlot = 0)` | Records the blur. No submit, no wait, no readback. |
| `Status setBlur(float radiusPx, float blendSigma)` | Updates radius/sigma without rebuilding pipelines. |
| `VulkanOutput output() const` | Current output image (RGBA8, `GENERAL`). |
| `void reset()` | Destroys all GPU objects; device must be idle. |
| `const char* lastError() const` | Human-readable error from the last failing call. |
| `uint32_t mipLevelCount() const` | Number of levels in the current pyramid. |

### `liquidglass::GlassSDK`

| Member | Description |
| --- | --- |
| `static DeviceSupport queryDeviceSupport(VkPhysicalDevice)` | Same baseline checks as BlurSDK plus plugin limits. |
| `Status initialize(const Config&, const VulkanContext&)` | Creates sampler, pipeline, descriptors and output image. Preserves `lastError()` on failure. |
| `Status record(VkCommandBuffer, const VulkanInput&, const Panel&, uint32_t frameSlot = 0)` | Composites one panel. Rejects non-finite `Panel` values and invalid input layouts. |
| `VulkanOutput output() const` | RGBA8 output, `GENERAL`. |
| `void reset()` | Destroys GPU objects. |
| `const char* lastError() const` | Last error string. |
| `uint32_t outputWidth() / outputHeight() const` | Output dimensions. |

`Panel` exposes `x/y/width/height`, `cornerRadius`, `refractionHeight`, `refractionAmount`, `depth`, `dispersion`, `lod`, `tint`, `edgeHighlight`, `shadowRadius`, `shadowStrength` (top-left origin, output pixels).

## Lifetime and synchronization

- One instance is not internally thread-safe. `initialize` on an initialized instance returns `Status::Busy`; call `reset()` first.
- The application owns instance, device, queue, command buffers and fences.
- `record` only records compute work. It does not submit, wait or read back.
- Record one frame per command buffer; descriptor sets are updated on the CPU inside `record`.
- `frameSlot` is `0..2`; do not touch a slot until the previous submission fence has signalled.
- On input/output size changes or radius crossing a mip boundary, all previous submissions using old images must have completed.
- Input images must already be in the declared layout (`SHADER_READ_ONLY_OPTIMAL` or `GENERAL`).
- When importing `AHardwareBuffer`, keep the source `Image` open until the Vulkan submission (or fence/external semaphore) has finished reading the imported `VkImage`.
- `output()` is in `GENERAL`; sampling with a `GENERAL` descriptor is valid.

## Repository layout

```
include/liquidblur/BlurSDK.h        public blur API
src/BlurSDK.cpp                     implementation
shaders/*.comp                      Vulkan 1.1 compute shaders
plugins/liquid_glass/               optional glass compositor
prebuilt/                           arm64-v8a and linux-x86_64 binaries
examples/                           integration snippets
android/LiquidGlassOnVulcan/        Android demo application
docs/FRAME_ACQUISITION*.md          Android frame-source guide (EN / zh-CN)
BUILD.md                            build notes and panel parameter cheat sheet
```

## Compatibility and limitations

- Vulkan 1.1 core only; no 1.2/1.3 commands. `VK_ANDROID_external_memory_android_hardware_buffer` is optional and only needed for `AHardwareBuffer` input.
- Output is `VK_FORMAT_R8G8B8A8_UNORM`.
- Glass plugin composites one panel per `record()` call.
- 0.x: API may still change before 1.0.

## License

[MIT](LICENSE) © 2026 3857591434-dotcom
