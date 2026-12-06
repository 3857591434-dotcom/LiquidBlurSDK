# Liquid Glass On Vulcan

**LiquidBlurSDK optional plugin — Vulkan 1.1 compute glass compositor — plugin 0.1.0**

This plugin is the Vulkan port of the glass composition pass used by the GLES
`GL 液态玻璃` APK (`com.doubao.glglass`). The APK itself only contains a GLES 3.0
native library; its `BACKEND_INTERNAL_VULKAN` constant is an enum placeholder.
This plugin takes the real GLSL `sdRoundedRect` / `gradSd` / `circleMap`
refraction path and runs it as a Vulkan 1.1 compute shader.

It does **one thing**: composite a rounded-rectangle glass panel over an
already-blurred image. It does not blur; pair it with `liquidblur::BlurSDK`:

```
original texture
   -> BlurSDK (mip-pyramid Gaussian)
   -> GlassSDK (rounded rect, refraction, dispersion, tint, edge, shadow)
   -> output image
```

The app layer draws the text/icons on top. The glass pass itself is GPU-only and
does not read back to the CPU.

## API

`#include <liquidglass/GlassSDK.h>`

- `GlassSDK::queryDeviceSupport(VkPhysicalDevice)` — checks Vulkan 1.1, a
  compute queue family, 96-byte push constants and
  `VK_FORMAT_R8G8B8A8_UNORM` storage-image support.
- `initialize(Config{outputWidth, outputHeight}, VulkanContext)` — creates the
  sampler, descriptor sets, pipeline and an RGBA8 output image. The app owns the
  `VkInstance`, `VkDevice` and queue.
- `record(VkCommandBuffer, VulkanInput{imageView, layout, width, height},
  Panel, frameSlot)` — records one panel. No submit, no wait.
- `output()` — returns the plugin-owned `VkImage` / `VkImageView` in
  `VK_IMAGE_LAYOUT_GENERAL`, with `SAMPLED` and `TRANSFER_SRC` usage.
- `reset()` — destroys internal GPU objects. Call after the device is idle.

`VulkanInput::layout` may be `VK_IMAGE_LAYOUT_GENERAL` (the BlurSDK output) or
`VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL`. The plugin inserts a global memory
dependency before dispatch. The caller must still ensure the producer has
completed (a fence/semaphore or another command in the same command buffer).

Coordinates are **top-left pixel coordinates**, matching Vulkan texture
coordinates. The panel rectangle is in output pixels; its centre and corner
radius are clamped to the panel size.

## Panel parameters

- `x, y, width, height` — panel rectangle in output pixels.
- `cornerRadius` — rounded-corner radius in pixels.
- `refractionHeight` — thickness of the refractive rim; the flat centre is
  sampled straight.
- `refractionAmount` — maximum rim displacement in pixels.
- `depth` — 0 = pure radial gradient, 1 = pulled toward the panel centre.
- `dispersion` — chromatic split; values above 0.5 use the 7-tap RGB path.
- `lod` — explicit texture LOD, normally 0.
- `tint` — white mix into the glass, 0..1.
- `edgeHighlight` — rim highlight strength.
- `shadowRadius`, `shadowStrength` — optional soft drop shadow outside the panel.

## Build

Desktop / Linux, static plugin + demo:

```bash
cmake -S . -B build-linux \
  -DCMAKE_BUILD_TYPE=Release \
  -DLIQUIDBLUR_BUILD_LIQUID_GLASS=ON \
  -DLIQUIDBLUR_GLSLC=$ANDROID_NDK_HOME/shader-tools/linux-x86_64/glslc
cmake --build build-linux -j
```

Android arm64-v8a shared plugin:

```bash
cmake -S . -B build-android-glass \
  -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=arm64-v8a \
  -DANDROID_PLATFORM=android-29 \
  -DLIQUIDBLUR_BUILD_SHARED=ON \
  -DLIQUIDBLUR_BUILD_DEMO=OFF \
  -DLIQUIDBLUR_BUILD_LIQUID_GLASS=ON \
  -DLIQUIDBLUR_GLSLC=$ANDROID_NDK_HOME/shader-tools/linux-x86_64/glslc
cmake --build build-android-glass -j
```

Products: `libliquidblur.so` and
`plugins/liquid_glass/libliquidglass.so`. Both depend only on
`libvulkan.so`, `libm.so`, `libdl.so` and `libc.so`, use a 16 KB page alignment
and expose the C++ API with hidden visibility otherwise.

## Demo

The host demo accepts `--glass`; it first runs BlurSDK, then GlassSDK, then
readback:

```bash
./build-linux/demo/liquidblur_demo \
  --input demo/assets/wallpaper.ppm \
  --output demo/out/glass_r40.ppm \
  --radius 40 --glass --validation
```

Options: `--panel-x/--panel-y/--panel-w/--panel-h`, `--panel-radius`,
`--refraction`, `--refraction-amount`, `--dispersion`, `--depth`, `--shadow`.

## Android integration

The sample app is in `../../android/LiquidGlassOnVulcan`. It links `liquidblur`
and `liquidglass` statically into `libliquidglassapp.so`, creates a Vulkan 1.1
device and swapchain, and draws the glass output with a fullscreen graphics
pass. To use the prebuilt shared plugin, copy
`prebuilt/arm64-v8a/libliquidglass.so` to `jniLibs/arm64-v8a/` and put
`include/` on the include path.

## Performance

Per frame the plugin dispatches one 8×8 compute grid. With
`dispersion <= 0.5` it is one texture fetch per pixel; above 0.5 it is the
7-tap chromatic path. On Mesa lavapipe at 1600×1000, the total blur + glass
frame is around 150 ms; on mobile GPUs the pass is designed for real-time use
but should be measured on the target device. The plugin is a compositor, not a
blur substitute.
