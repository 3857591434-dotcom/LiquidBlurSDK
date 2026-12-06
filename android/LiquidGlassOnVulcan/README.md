# Liquid Glass On Vulcan — Android app

Vulkan 1.1 demo app for the `liquidglass` plugin. Package:
`com.doubao.liquidglassvulkan`, label: **Liquid Glass On Vulcan**, version 1.0.2 (versionCode 3).
A sideloadable build is committed at [`app-release.apk`](app-release.apk).

## 1.0.2 demo visibility

- Default blur is now 8 px, so the wallpaper text/panel behind the glass is not erased by a 32 px blur before refraction.
- Added a fourth preset, `折射测试` (blur 4, rim 120, displacement 100, dispersion 1.0). It makes the edge refraction obvious on the otherwise smooth demo wallpaper.
- The glass shader was not changed; desktop checkerboard still shows refraction (amount 0→40 max channel delta 184/255).

## 1.0.1 hotfix

- Fixed a deterministic sampler lifetime bug: `initVulkan()` created `sampler_`, then the first `recreateAll()` called `destroyGraphics()`, which destroyed and nulled it. `createRenderPass()` did not recreate it, so `updateGraphicsDescriptor()` wrote `VK_NULL_HANDLE` into a `COMBINED_IMAGE_SAMPLER` descriptor and `vkCmdDraw()` used it. `createSampler()` now runs inside `recreateAll()` after `destroyGraphics()`.
- Version bump to 1.0.1 / versionCode 2.

## What it does

- One full-screen `SurfaceView`, backed by a native Vulkan render thread.
- The background wallpaper is blurred by `liquidblur::BlurSDK` (full mip
  pyramid, Gaussian).
- The glass panel is composited by `liquidglass::GlassSDK` in a compute pass.
- A fullscreen graphics pass presents the glass output to the swapchain.
- A small Java overlay provides six live sliders (blur radius, corner radius,
  refraction rim height, refraction amount, dispersion, shadow) and four
  presets (清透 / 柔雾 / 强折射 / 折射测试).

## Requirements

- Android 10 (API 29) or newer.
- arm64-v8a device with Vulkan 1.1 support. The APK declares the Vulkan feature
  as non-required so it can be installed on unsupported devices, but the native
  renderer will report an error instead of drawing.
- No OpenGL fallback; the app is Vulkan-only.

## Build

```bash
cd LiquidBlurSDK/android/LiquidGlassOnVulcan
JAVA_HOME=/path/to/jdk-17 \
  /path/to/gradle-8.7/bin/gradle --no-daemon :app:assembleRelease
```

The SDK root is passed to CMake as `-DLIQUIDBLUR_ROOT=${rootProject.projectDir}/../..`.
The build statically links `libliquidblur.a` and `libliquidglass.a` into
`libliquidglassapp.so`. The release APK is signed with the local debug key
(`app/build/outputs/apk/release/app-release.apk`), suitable for sideloading but
not for store distribution.

The demo falls back to a procedural gradient background when
`app/src/main/assets/wallpaper.ppm` is absent. To use the reference wallpaper,
run `python3 demo/make_assets.py` at the repository root and copy
`demo/assets/wallpaper.ppm` into `app/src/main/assets/`. (The committed $\n$assets/wallpaper.ppm$\n$ already does this.)

## Install

```bash
adb install -r app-release.apk
```

If the app opens to a black surface, wait for the first frame; if it stays black,
the overlay will show a Vulkan error message and a Toast with the native error.

## Native structure

- `native.cpp` — Vulkan instance/device/swapchain, background upload, BlurSDK +
  GlassSDK passes, fullscreen graphics pass, JNI.
- `fullscreen.vert` / `fullscreen.frag` — presentation pass.
- `LiquidGlassView.java` — SurfaceView lifecycle and JNI bridge.
- `MainActivity.java` — programmatic overlay UI and parameter plumbing.

## Known limits

- The build environment has no adb/emulator, so the APK is compile- and
  static-check verified only; runtime verification is on-device.
- The glass pass supports one panel per `record()` call. The demo uses one
  panel. Multiple panels need ping-pong outputs or multiple glass instances.
- The render target is full surface resolution; on low-end GPUs use a smaller
  dispersion value or lower the blur radius.
