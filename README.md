# LiquidBlurSDK 0.3.0 — Vulkan-only + Liquid Glass On Vulcan

Real-time mip-pyramid Gaussian blur for app-owned Vulkan 1.1 renderers. It takes a live texture every frame, builds an SDK-owned mip pyramid with compute shaders, picks one pyramid level based on the requested radius, runs a normalized separable Gaussian at that level, and reconstructs the output with 4-tap Catmull-Rom. No CPU readback, no `glFinish`, no `vkQueueWaitIdle`.

This release is **Vulkan-only**. The OpenGL ES backend, GLES entry points, GLES shaders and the `LIQUIDBLUR_HAS_VULKAN` switch are gone. The library requires **Vulkan 1.1 or newer** and refuses devices below 1.1.

## What changed in 0.3.0

- Added the optional **Liquid Glass On Vulcan** plugin (`plugins/liquid_glass`, `libliquidglass`). It ports the GLES `GL 液态玻璃` APK composition shader to a Vulkan 1.1 compute pass: rounded-rect refraction, chromatic dispersion, rim highlight and drop shadow over the BlurSDK output.
- Added the `Liquid Glass On Vulcan` Android demo (`android/LiquidGlassOnVulcan`) with a Vulkan surface/swapchain, BlurSDK + GlassSDK passes, a fullscreen presentation pass and six live controls.
- `LIQUIDBLUR_BUILD_LIQUID_GLASS` (default ON) builds the plugin; the host demo gets `--glass` and panel flags.
- Version bumped to `0.3.0`.

## What changed from 0.2.1

- Replaced the final bilinear magnification with a 4-tap Catmull-Rom reconstruction (`copy.comp`, internal `hasOverlay == 2`). Bilinear upscaling of a low-resolution level leaves a diamond-shaped facet grid on smooth gradients; the 4-tap form removes it with four bilinear fetches, not a full-resolution pass.
- This is reconstruction only: the Gaussian level selection and sigma are unchanged.
- Version bumped to `0.2.2`.

## What changed from 0.2.0

- Replaced the single-tap, multi-LOD "Gaussian fusion" with a real separable Gaussian at a chosen pyramid level. The old shader sampled one texel per level, so large radii looked like a low-resolution mip upscale (blocky edges and text ghosting); adding levels did not help.
- `vk_blur.comp` is gone; `gaussian.comp` does a horizontal and vertical 17-tap pass at level resolution, then `copy.comp` reconstructs with 4-tap Catmull-Rom. The result tracks a full-resolution Gaussian closely.
- `maxMipLevels` now defaults to `0` (full chain), and `mipBlendSigma` defaults to `1.0` (sigma = `blurRadiusPx / 2^level`).
- Version bumped to `0.2.1`.

## What changed from 0.1.0

- Removed `GlesBackend`, `GlesTexture`, `GlesOverlay`, `setInputTexture`, `setOverlay`, `process` and `outputTexture`.
- Public API is now `BlurSDK::queryDeviceSupport`, `initialize(config, VulkanContext)`, `record(commandBuffer, VulkanInput, frameSlot)`, `output()`, `setBlur`, `reset`.
- `queryDeviceSupport` enforces the Vulkan 1.1 API version plus the format/limit/queue-family requirements before you create a `VkDevice`.
- SPIR-V is compiled with `glslc --target-env=vulkan1.1` (SPIR-V 1.3).
- Fixed a real shader bug: compute shaders used implicit-LOD `texture()`; compute has no implicit derivatives, so all taps now use explicit `textureLod()`.
- Fixed `cmake/bin2header.py` emitting only one closing brace, which nested the SDK in `liquidblur::liquidblur::liquidblur`.
- Overlay rects are documented as **top-left** origin, matching Vulkan texture coordinates (the old comment said bottom-left).
- The output image now includes `VK_IMAGE_USAGE_TRANSFER_SRC_BIT`, so apps can copy it for readback or screenshots. It stays in `GENERAL`.

## Requirements

- Vulkan 1.1+ physical device (`VkPhysicalDeviceProperties::apiVersion >= VK_API_VERSION_1_1`).
- Create `VkInstance` and `VkDevice` with `VkApplicationInfo::apiVersion >= VK_API_VERSION_1_1`. The SDK checks the physical device, but it cannot inspect the apiVersion that a `VkDevice` was created with.
- One compute queue family with `VK_QUEUE_COMPUTE_BIT`; pass its index in `VulkanContext`.
- `VK_FORMAT_R8G8B8A8_UNORM` with storage + sampled + linear-filter + transfer-source support (mandatory for this format on conformant Vulkan 1.1 devices).
- `glslc` at build time (Vulkan SDK, or the NDK's `shader-tools`).
- CMake 3.22+, C++17, Python 3 (for the SPIR-V-to-header step).
- Android: API 29 (Android 10) or newer is the practical floor for Vulkan 1.1 devices.

## Build — desktop / host

```bash
cmake -S . -B build-linux \
  -DCMAKE_BUILD_TYPE=Release \
  -DLIQUIDBLUR_GLSLC=$ANDROID_NDK_HOME/shader-tools/linux-x86_64/glslc
cmake --build build-linux -j
```

On a machine with the Vulkan SDK installed, omit `-DLIQUIDBLUR_GLSLC` and CMake will find `glslc` in `$VULKAN_SDK/bin`.

## Build — Android NDK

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

Output: `build-android/libliquidblur.so`, depending only on `libvulkan.so` (plus libc/libm/libdl). The library is linked with 16 KB page alignment for Android 15+ devices.

To use the prebuilt library in an Android app, copy `prebuilt/arm64-v8a/libliquidblur.so` to `app/src/main/jniLibs/arm64-v8a/`, put `include/` on the include path, and link `liquidblur` plus `vulkan`. The public data structs contain only fixed-size storage and opaque Vulkan handles; no `std::string` is passed across the ABI.

## Demo

The `demo/` directory builds a headless Vulkan 1.1 program: it loads a PPM, uploads it, records the blur, copies the output back and writes a PPM. It works on real GPUs and on Mesa lavapipe.

```bash
# generate the test wallpaper (PIL)
python3 demo/make_assets.py

# run on the first Vulkan 1.1 device with the validation layer enabled
./build-linux/demo/liquidblur_demo \
  --input demo/assets/wallpaper.ppm \
  --output demo/out/blur_r24.ppm \
  --radius 24 --levels 0 --sigma 1.0 --validation

# multi-radius sweep + preview images
bash demo/run_demo.sh
```

Typical output:

```text
[loader] Vulkan 1.3.204
[device 0] llvmpipe (LLVM 15.0.7, 256 bits) | Vulkan 1.3.255 | CPU | supported
[choose] llvmpipe ... | queue family 0 | timestamps yes
[blur] 1600x1000 -> 1600x1000 | 11 mip levels | radius 24.00 px | sigma 1.00
[gpu] ~60 ms average over 1 frame(s)
[validation] 0 error(s), 0 warning(s)
```

See `demo/preview_compare.png` (blur sweep) and `demo/preview_glass_vk.png` (GPU glass output with an app-layer label) in this package.

### Demo with Liquid Glass On Vulcan

```bash
./build-linux/demo/liquidblur_demo \
  --input demo/assets/wallpaper.ppm \
  --output demo/out/glass_r40.ppm \
  --radius 40 --glass --validation
```

This runs BlurSDK, then GlassSDK, then readback. The panel flags are
`--panel-x/--panel-y/--panel-w/--panel-h`, `--panel-radius`, `--refraction`,
`--refraction-amount`, `--dispersion`, `--depth` and `--shadow`.
`demo/make_glass_preview.py` adds the app-layer title to the GPU output.

## Liquid Glass On Vulcan plugin

`plugins/liquid_glass` is an optional Vulkan 1.1 compute compositor that ports
the GLES `GL 液态玻璃` shader to Vulkan. It does not blur; it takes the
BlurSDK output and draws the rounded glass panel (refraction, 7-tap chromatic
dispersion, tint, rim highlight, optional drop shadow). The app draws text on
top.

```cpp
#include <liquidglass/GlassSDK.h>
using namespace liquidglass;

GlassSDK glass;
Config gcfg{width, height};
glass.initialize(gcfg, liquidglass::VulkanContext{physicalDevice, device, computeQueue, queueFamily});
glass.record(cmd, VulkanInput{blur.output().imageView, blur.output().layout, width, height},
             Panel{380, 260, 840, 480}, frameSlot);
VulkanOutput gout = glass.output(); // RGBA8, GENERAL
```

The plugin is built by default (`LIQUIDBLUR_BUILD_LIQUID_GLASS=ON`) and installed
as `libliquidglass`; `prebuilt/arm64-v8a/libliquidglass.so` is the stripped
Android arm64 build. See `plugins/liquid_glass/README.md` for the full API,
coordinate conventions and synchronization contract.

### Android APK

`android/LiquidGlassOnVulcan` is a complete Vulkan 1.1 demo app for the plugin:
`com.doubao.liquidglassvulkan`, label **Liquid Glass On Vulcan**, arm64-v8a,
minSdk 29. It owns the surface/swapchain, runs BlurSDK + GlassSDK, then
presents with a fullscreen graphics pass. Six sliders and three presets are
in the Java overlay. See the project README for build and install steps.

## Integration

```cpp
#include <liquidblur/BlurSDK.h>
using namespace liquidblur;

BlurSDK blur;
Config cfg;
cfg.maxMipLevels = 0;      // 0 = full chain
cfg.blurRadiusPx = 24.0f;
cfg.mipBlendSigma = 1.0f;  // sigma = radius / 2^level
cfg.preserveAlpha = true;

// Instance and device must have been created with apiVersion >= VK_API_VERSION_1_1.
VulkanContext ctx{physicalDevice, device, computeQueue, computeQueueFamilyIndex};
Status s = blur.initialize(cfg, ctx);
if (s != Status::Ok) { /* blur.lastError() */ }

// Every frame, on a command buffer allocated from the same compute family:
VulkanInput in{};
in.imageView = liveView;
in.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
in.width = width;
in.height = height;
blur.record(cmd, in, frameSlot); // frameSlot 0..2

VulkanOutput out = blur.output(); // sample out.imageView in out.layout (GENERAL)
```

## Lifetime, threading and synchronization

- One SDK instance is not internally thread-safe. Calling `initialize` on an initialized instance returns `Status::Busy`; call `reset()` first.
- The application owns `VkInstance`, `VkDevice`, the compute queue, command buffers, and submission fences. The SDK owns its image pyramid, output image, descriptor sets and pipelines.
- `initialize` and `reset` must run while the device is not executing SDK work. `reset` destroys GPU objects; call it before `vkDestroyDevice`.
- `record` records compute work only. It does not submit, wait, read back, or call `vkQueueWaitIdle`.
- Call `record` outside a render pass, from a command buffer allocated on the compute queue family. It records compute dispatches and pipeline barriers.
- Record one frame per command buffer. Descriptor sets are updated on the CPU during `record`; recording two different inputs into the same command buffer would make the earlier dispatch observe the later descriptor.
- `frameSlot` is `0..2`. Do not update/reuse a slot until the fence of its previous submission has signalled. Descriptor sets are updated on the CPU inside `record`, so a slot in flight must not be touched.
- If input or output dimensions change, or if the radius crosses a mip boundary (for example 3.9 -> 4.0 px, which changes the selected level), **all previously submitted work that used the old images must have completed** before calling `record` again: the SDK destroys and recreates its images and descriptor pool, and the old handles become invalid. Radius changes within the same level only change push constants.
- Input and overlay images must already be in `SHADER_READ_ONLY_OPTIMAL` or `GENERAL` at the layout you declare. The application must make its producer writes visible to compute reads. The SDK records only the work inside its own pass.
- `output()` reports the image in `VK_IMAGE_LAYOUT_GENERAL`. Sampling it with a `GENERAL` descriptor is valid. You may also transition it to `SHADER_READ_ONLY_OPTIMAL` for your render pass: the next `record` re-acquires all internal images from `UNDEFINED` and re-establishes `GENERAL`, so no manual transition back is needed. Just ensure all reads of the previous output have completed (same-queue ordering) before reusing the SDK instance.
- The final barrier in `record` makes output writes available to later commands on the same queue. If you use another queue, add a queue-family ownership transfer and semaphore yourself.
- There is one output image per SDK instance, shared by all frame slots. Sample or copy it before the next `record` overwrites it.
- The SDK rewrites every pyramid level and every output pixel every frame; its `UNDEFINED` re-acquisition is therefore lossless.

## Quality and cost

The blur pass runs at a selected pyramid level, not at full resolution. For `blurRadiusPx = R`, the level is `L = max(0, floor(log2(R)) - 1)`; the in-level sigma is `R / 2^L * mipBlendSigma` (default `1.0`), and the kernel is a 17-tap separable Gaussian capped at 8 taps per direction. The smoothed level is reconstructed with 4-tap Catmull-Rom (four bilinear fetches, no full-resolution pass). This keeps cost low for large radii and avoids the mip-upscale blockiness of 0.2.0.

`maxMipLevels` and `mipBlendSigma` are quality/performance controls. The full chain is built every frame; only the selected level and its two level-sized temporaries are blurred. Levels above the selected level are not sampled, so increasing `maxMipLevels` beyond that level cannot change the image; it only adds pyramid construction work. The dominant cost is the output-sized reconstruction plus pyramid construction, not the radius. Bench on the target device; 8-16 levels are cheap at 1600x1000, while 4K/8K inputs should be measured.

Initialization, first allocation and resize are more expensive than steady-state frames. Reuse stable dimensions where possible. The sample timings above come from lavapipe (a CPU device) and are only a correctness/sanity check, not GPU performance.

## Device validation details

`BlurSDK::queryDeviceSupport` checks:

- `apiVersion >= VK_API_VERSION_1_1`
- `VK_FORMAT_R8G8B8A8_UNORM` optimal-tiling: storage image, sampled image, linear filter, transfer source
- `maxPushConstantsSize >= 24`
- 8×8 compute workgroups (`maxComputeWorkGroupInvocations >= 64`, sizes ≥ 8)
- descriptor limits for 2 sampled + 1 storage image per stage/set
- at least one queue family with `VK_QUEUE_COMPUTE_BIT`

The SDK uses only Vulkan 1.1 core functionality; it does not require `VK_KHR_*` device extensions and uses no 1.2/1.3 commands.

## Verification performed

- Linux host build (GCC 11), Vulkan 1.3.204 loader, Mesa lavapipe: `0 error(s), 0 warning(s)` with `VK_LAYER_KHRONOS_validation`.
- SPIR-V disassembly: `Version: 1.3` (Vulkan 1.1 target); `spirv-val --target-env vulkan1.1` passes for all three shaders.
- Android arm64-v8a cross-build with NDK 26.3, `ANDROID_PLATFORM=android-29`: links only `libvulkan.so`, `libm.so`, `libdl.so`, `libc.so`.

## Layout

```
include/liquidblur/BlurSDK.h   public Vulkan-only API
src/BlurSDK.cpp                implementation (pipeline, images, barriers)
shaders/*.comp                 Vulkan 1.1 compute shaders
cmake/bin2header.py            SPIR-V -> C header
demo/                          headless demo, assets and previews
examples/vulkan_example.cpp    integration snippet
prebuilt/                      stripped Android arm64 and Linux binaries (delivery only)
```
