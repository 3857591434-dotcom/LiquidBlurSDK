# Prebuilt binaries

These are convenience artifacts from the 0.3.0 build.

## arm64-v8a/libliquidblur.so

- Android arm64-v8a shared library, NDK r26.3, `ANDROID_PLATFORM=android-29`.
- Stripped; exported symbols are only the `liquidblur::BlurSDK` API and `statusString`.
- `NEEDED`: `libvulkan.so`, `libm.so`, `libdl.so`, `libc.so`.
- All `PT_LOAD` segments are 16 KB aligned (`-Wl,-z,max-page-size=16384`).
- Copy to `app/src/main/jniLibs/arm64-v8a/` and link the app's native target against it.

## arm64-v8a/libliquidglass.so

- Android arm64-v8a shared library for the optional `liquidglass` plugin.
- Stripped; exports the `liquidglass::GlassSDK` API, no dependency on `libliquidblur`.
- `NEEDED`: `libvulkan.so`, `libm.so`, `libdl.so`, `libc.so`; 16 KB aligned.
- Pair it with `libliquidblur.so`: BlurSDK produces the background, GlassSDK
  composites the panel.

This is not an APK. The SDK is a C++ library; the app owns `VkInstance`, `VkDevice`,
the compute queue, command buffers and presentation.

## linux-x86_64/libliquidblur.so and libliquidglass.so

- Dynamically linked Linux x86-64 Vulkan 1.1 libraries, built with system Vulkan
  headers and a local glslc. Use them only when your ABI matches; otherwise
  build from source.
- `libliquidglass.so` depends only on the Vulkan loader, like the Android build.

## linux-x86_64/liquidblur_demo

- Headless Vulkan 1.1 demo for x86-64 Linux; dynamically links the system Vulkan loader.
- Run `./liquidblur_demo --help`; it reads/writes PPM (P6) and uses no window/surface.
- `--glass` runs BlurSDK + GlassSDK; the rest of the panel flags are in the help.
- Build from source if your glibc or CPU differs: see the top-level README.

## android/LiquidGlassOnVulcan/app-release.apk

The demo APK lives in `android/LiquidGlassOnVulcan/app/build/outputs/apk/release/`;
it is not copied into this directory by default (it would make the SDK zip
larger). Use the top-level `dist/` package or the APK path in the Android
project.
