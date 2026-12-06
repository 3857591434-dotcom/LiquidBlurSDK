# LiquidBlurSDK

**Compute-only Vulkan 1.1 blur and liquid-glass compositing for renderers you already own.**

![Vulkan](https://img.shields.io/badge/Vulkan-1.1%2B-A41E22?logo=vulkan&logoColor=white)
![C++](https://img.shields.io/badge/C%2B%2B-17-00599C?logo=cplusplus&logoColor=white)
![Platform](https://img.shields.io/badge/Android%2010%2B%20%7C%20Linux-informational)
![Version](https://img.shields.io/badge/version-0.3.0-lightgrey)
![License](https://img.shields.io/badge/license-MIT-green)

LiquidBlurSDK is a small C++17 library for applications that already own a
Vulkan device. It never creates an instance or device, never submits work, never
waits on a queue and never reads pixels back — it records its passes into **your**
command buffer and hands you an image view.

<p align="center"><img src="demo/preview_glass_vk.png" width="760" alt="Liquid glass panel composited over a Vulkan-blurred backdrop"></p>

| Module | Library | Responsibility |
| --- | --- | --- |
| **LiquidBlur** | `libliquidblur` | Mip-pyramid Gaussian blur with Catmull-Rom reconstruction |
| **Liquid Glass On Vulcan** | `libliquidglass` | Rounded glass panel: refraction, dispersion, rim light, shadow |

The second module is optional and has no link-time dependency on the first one.

## Highlights

- **Vulkan 1.1+, compute-only.** No OpenGL ES backend, no `vkQueueWaitIdle`, no
  CPU readback, no `glFinish`.
- **The app stays in charge.** The SDK borrows `VkPhysicalDevice`, `VkDevice`
  and a compute queue; it owns only its own images, pipelines and descriptor
  sets.
- **Stable ABI.** Every public struct has fixed-size storage and opaque Vulkan
  handles — no `std::string` or STL containers cross the shared-library boundary.
- **Cheap radius changes.** Changing the radius inside the same mip level only
  rewrites push constants; no pipeline or image rebuild.
- **Android-ready.** 16 KB page aligned, links only against `libvulkan.so`,
  `libm.so`, `libdl.so` and `libc.so`.

## How it works

```
input image ─► copy.comp ─► downsample.comp ×N ─► gaussian.comp (H then V) ─► copy.comp ─► output
                              mip pyramid            selected level       4-tap Catmull-Rom
```

For `blurRadiusPx = R` the SDK selects level `L = max(0, floor(log2(R)) - 1)`,
runs a 17-tap separable Gaussian (at most 8 taps per direction) at that level
with sigma `R / 2^L * mipBlendSigma`, then reconstructs the full-resolution result
with four bilinear fetches (4-tap Catmull-Rom). The full pyramid is rebuilt every
frame; only the selected level and its two temporaries are blurred.

The glass pass takes the blurred image and composites one rounded panel:
rounded-rect refraction, optional 7-tap chromatic dispersion, white tint, rim
highlight and a soft drop shadow.

## Requirements

- Vulkan 1.1 or newer physical device. `VkInstance`/`VkDevice` must be created
  with `VkApplicationInfo::apiVersion >= VK_API_VERSION_1_1`.
- One queue family with `VK_QUEUE_COMPUTE_BIT`; create command buffers from it.
- `VK_FORMAT_R8G8B8A8_UNORM` with storage, sampled, linear-filter and
  transfer-source support (mandatory for this format on conformant Vulkan 1.1
  devices).
- `glslc` at build time (Vulkan SDK, or the NDK `shader-tools`).
- CMake 3.22+, C++17, Python 3 (SPIR-V → header step).
- Android: API 29 (Android 10) or newer, arm64-v8a.

## Build

### Linux / desktop

```bash
cmake -S . -B build-linux \
  -DCMAKE_BUILD_TYPE=Release \
  -DLIQUIDBLUR_GLSLC=$ANDROID_NDK_HOME/shader-tools/linux-x86_64/glslc
cmake --build build-linux -j
```

With the Vulkan SDK installed, omit `-DLIQUIDBLUR_GLSLC` and CMake finds `glslc`
in `$VULKAN_SDK/bin`.

### Android (arm64-v8a, NDK)

```bash
export ANDROID_NDK_HOME=/path/to/ndk/26.3.11579264

cmake -S . -B build-android \
  -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=arm64-v8a \
  -DANDROID_PLATFORM=android-29 \
  -DLIQUIDBLUR_BUILD_SHARED=ON \
  -DLIQUIDBLUR_BUILD_DEMO=OFF \
  -DLIQUIDBLUR_GLSLC=$ANDROID_NDK_HOME/shader-tools/linux-x86_64/glslc
cmake --build build-android --config Release -j
```

Outputs: `build-android/libliquidblur.so` and, with
`LIQUIDBLUR_BUILD_LIQUID_GLASS=ON` (default), `libliquidglass.so`.

### Android demo app

`android/LiquidGlassOnVulcan` is a complete Gradle project (AGP 8.5.2,
compileSdk 35, minSdk 29, versionCode 3 / 1.0.2) that statically links both
libraries into `libliquidglassapp.so`. A sideloadable build is included at
[`android/LiquidGlassOnVulcan/app-release.apk`](android/LiquidGlassOnVulcan/app-release.apk)
(debug-key signed, arm64-v8a, package `com.doubao.liquidglassvulkan`).

## Prebuilt binaries

The `prebuilt/` directory ships convenience artifacts from the 0.3.0 build:

| Path | Description |
| --- | --- |
| `prebuilt/arm64-v8a/libliquidblur.so` | Android arm64-v8a, NDK r26.3, API 29, stripped, 16 KB aligned |
| `prebuilt/arm64-v8a/libliquidglass.so` | Android arm64-v8a glass plugin |
| `prebuilt/linux-x86_64/*.so` | Linux x86-64 shared libraries |
| `prebuilt/linux-x86_64/liquidblur_demo` | Headless Linux demo binary |

Copy `prebuilt/arm64-v8a/*.so` into `jniLibs/arm64-v8a/` and put `include/` on
the include path, or build from source as above. See
[`prebuilt/README.md`](prebuilt/README.md) for dependency and ABI details.

## Integrate

```cpp
#include <liquidblur/BlurSDK.h>

liquidblur::BlurSDK blur;

liquidblur::Config cfg;
cfg.maxMipLevels  = 0;      // 0 = full chain
cfg.blurRadiusPx  = 24.0f;
cfg.mipBlendSigma = 1.0f;   // sigma = radius / 2^level
cfg.preserveAlpha = true;

liquidblur::VulkanContext ctx{physicalDevice, device, computeQueue, computeFamily};
if (blur.initialize(cfg, ctx) != liquidblur::Status::Ok) {
    // blur.lastError()
}

// Every frame, on a command buffer from the compute family:
liquidblur::VulkanInput in{};
in.imageView = liveView;
in.layout    = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
in.width     = width;
in.height    = height;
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
panel.cornerRadius = 48;
panel.refractionHeight = 72;
panel.refractionAmount = 40;
panel.dispersion = 0.8f;
panel.shadowRadius = 28;

glass.record(cmd, {out.imageView, out.layout, width, height}, panel, frameSlot);
liquidglass::VulkanOutput gout = glass.output();
```

Place the panel **inside** the screen. A panel that fills the whole surface has
no visible rim, so refraction has no area to sample and will not appear.

## API

### `liquidblur::BlurSDK`

| Member | Description |
| --- | --- |
| `static DeviceSupport queryDeviceSupport(VkPhysicalDevice)` | Checks API version, format features, push-constant size, workgroup limits and compute queue availability. Call before creating `VkDevice`. |
| `Status initialize(const Config&, const VulkanContext&)` | Creates pipelines, sampler, images and descriptor sets. |
| `Status record(VkCommandBuffer, const VulkanInput&, uint32_t frameSlot = 0)` | Records the blur. No submit, no wait, no readback. |
| `Status setBlur(float radiusPx, float blendSigma)` | Updates radius/sigma without rebuilding pipelines. |
| `VulkanOutput output() const` | Current output image (RGBA8, `GENERAL`). |
| `void reset()` | Destroys all GPU objects; the device must be idle with respect to the SDK. |
| `const char* lastError() const` | Human-readable error from the last failing call. |
| `uint32_t mipLevelCount() const` | Number of levels in the current pyramid. |

### `liquidglass::GlassSDK`

| Member | Description |
| --- | --- |
| `static DeviceSupport queryDeviceSupport(VkPhysicalDevice)` | Same baseline checks as BlurSDK plus the plugin's limits. |
| `Status initialize(const Config&, const VulkanContext&)` | Creates sampler, pipeline, descriptors and the output image. |
| `Status record(VkCommandBuffer, const VulkanInput&, const Panel&, uint32_t frameSlot = 0)` | Composites one panel. |
| `VulkanOutput output() const` | RGBA8 output, `GENERAL`, like BlurSDK. |
| `void reset()` | Destroys GPU objects. |
| `const char* lastError() const` | Last error string. |
| `uint32_t outputWidth() / outputHeight() const` | Output dimensions. |

`Panel` exposes `x/y/width/height`, `cornerRadius`, `refractionHeight`,
`refractionAmount`, `depth`, `dispersion`, `lod`, `tint`, `edgeHighlight`,
`shadowRadius` and `shadowStrength`. Coordinates are **top-left** origin, in
output pixels.

## Lifetime and synchronization

- One instance is not internally thread-safe. `initialize` on an initialized
  instance returns `Status::Busy`; call `reset()` first.
- The application owns the instance, device, queue, command buffers and fences.
- `record` only records compute work. It does not submit, wait or read back.
- Record one frame per command buffer. Descriptor sets are updated on the CPU
  inside `record`; recording two different inputs into one command buffer would
  make the earlier dispatch observe the later descriptors.
- `frameSlot` is `0..2`. Do not touch a slot until the fence of its previous
  submission has signalled.
- If the input/output dimensions change, or the radius crosses a mip boundary
  (e.g. 3.9 → 4.0 px), all previously submitted work using the old images must
  have completed: the SDK recreates its images and descriptor pool.
- Input and overlay images must already be in the layout you declare
  (`SHADER_READ_ONLY_OPTIMAL` or `GENERAL`); the application is responsible for
  making producer writes visible to compute reads.
- `output()` is in `GENERAL`. Sampling it with a `GENERAL` descriptor is valid;
  you may also transition it to `SHADER_READ_ONLY_OPTIMAL` for your render pass.

## Demo

`demo/` is a headless Vulkan 1.1 program: it loads a PPM, uploads it, records
the blur (and optionally the glass pass), copies the output back and writes a
PPM. It runs on a real GPU and on Mesa lavapipe.

```bash
# 1. regenerate the test wallpaper (requires Pillow; assets are committed too)
python3 demo/make_assets.py

# 2. blur only
./build-linux/demo/liquidblur_demo \
  --input demo/assets/wallpaper.ppm \
  --output demo/out/blur_r24.ppm \
  --radius 24 --levels 0 --sigma 1.0 --validation

# 3. blur + glass, then build the comparison sheets
bash demo/run_demo.sh
bash demo/run_glass_demo.sh
```

<p align="center"><img src="demo/preview_compare.png" width="760" alt="Blur sweep: original, radius 4, 24 and 40"></p>

Preview images in this README are produced by `demo/run_demo.sh` and
`demo/run_glass_demo.sh` and committed alongside the demo.

## Repository layout

```
include/liquidblur/BlurSDK.h        public blur API
src/BlurSDK.cpp                     implementation
shaders/*.comp                      Vulkan 1.1 compute shaders
plugins/liquid_glass/               optional glass compositor
demo/                               headless demo, assets, previews
prebuilt/                           arm64-v8a and linux-x86_64 binaries
examples/vulkan_example.cpp         minimal integration snippet
tools/present_test.cpp              presentation-pass validation
android/LiquidGlassOnVulcan/        Android demo application
BUILD.md                            build notes and panel parameter cheat sheet
```

## Compatibility and limitations

- Vulkan 1.1 core only — no `VK_KHR_*` device extensions, no 1.2/1.3 commands.
- Output is `VK_FORMAT_R8G8B8A8_UNORM`. Other formats are not supported yet.
- The glass plugin composites **one panel per `record()` call**. Multiple panels
  need ping-pong outputs or multiple instances.
- The demo and SDK are verified against Mesa lavapipe with the Khronos validation
  layer (`0 error(s), 0 warning(s)`); Android runtime behaviour depends on the
  vendor driver and should be tested on device.
- 0.x: the API may still change before 1.0.

## License

[MIT](LICENSE) © 2026 3857591434-dotcom
