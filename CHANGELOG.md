# Changelog

All notable changes to LiquidBlurSDK are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project uses
[Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.3.2] — 2026-12-20

### Added

- `docs/FRAME_ACQUISITION.md` and `docs/FRAME_ACQUISITION.zh-CN.md`: recommended
  Android 10+ frame acquisition guide. Covers the fully GPU-resident
  `RenderNode` + `android.graphics.HardwareRenderer` -> `ImageReader`
  (`USAGE_GPU_SAMPLED_IMAGE | USAGE_GPU_COLOR_OUTPUT`) ->
  `Image.getHardwareBuffer()` -> `VK_ANDROID_external_memory_android_hardware_buffer`
  import -> `BlurSDK::record()` path, plus Android 12+ `RenderEffect`,
  MediaProjection/VirtualDisplay, PixelCopy fallback and synchronization rules.
- `README.md` links to the frame acquisition guide and documents the recommended
  producer pattern.

### Changed

- Version/build metadata synchronized to 0.3.2 (`VERSION`, `CMakeLists.txt`,
  README badges, prebuilt README).
- Rebuilt Android arm64-v8a prebuilt libraries (`libliquidblur.so`,
  `libliquidglass.so`) from the 0.3.1/0.3.2 source, so the prebuilt artifacts now
  contain the `GlassSDK` error-reporting/layout/parameter fixes. Both remain
  stripped, 16 KB page aligned, and depend only on `libvulkan`, `libm`, `libdl`,
  `libc`.

### Fixed

- Includes the 0.3.1 `GlassSDK` fixes: `lastError()` preserved after failed
  `initialize()`, compute queue-family validation, strict input-layout checks
  and finite `Panel` parameter validation.

## [0.3.1] — 2026-12-20

### Fixed

- `GlassSDK::initialize()` no longer loses `lastError()` when setup fails after
  assigning the device: `fail()` previously called `reset()` (which clears
  `error_`) after `setError(...)`, leaving callers with an empty error string.
- `GlassSDK::initialize()` now validates that `computeQueueFamilyIndex` exists
  and exposes `VK_QUEUE_COMPUTE_BIT`, matching `BlurSDK`'s check.
- `GlassSDK::record()` now rejects non-finite `Panel` parameters and input
  layouts other than `SHADER_READ_ONLY_OPTIMAL` / `GENERAL` (the previous check
  only rejected `UNDEFINED`, allowing validation errors on sampled inputs).

## [0.3.0] — 2026-12-05

- Initial Vulkan 1.1 release: `liquidblur::BlurSDK` mip-pyramid Gaussian blur
  with 4-tap Catmull-Rom reconstruction and `liquidglass::GlassSDK` plugin.
