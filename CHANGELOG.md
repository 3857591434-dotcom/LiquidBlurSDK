# Changelog

All notable changes to LiquidBlurSDK are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project uses
[Semantic Versioning](https://semver.org/spec/v2.0.0.html).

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

### Added

- `liquidglass::GlassSDK`: rounded-rect refraction, 7-tap chromatic dispersion,
  white tint, rim highlight and soft drop shadow, composited in a compute pass.
- `Panel` parameter block with top-left origin, in output pixels.
- `demo/` headless Vulkan 1.1 demo (blur only and blur + glass), PPM assets and
  preview sheets.
- `examples/vulkan_example.cpp` minimal integration snippet.
- `tools/present_test.cpp` presentation-pass validation without a swapchain.
- `prebuilt/arm64-v8a` and `prebuilt/linux-x86_64` convenience binaries.
- `android/LiquidGlassOnVulcan` Gradle demo app (Java shell + JNI, six sliders,
  four presets).
- `queryDeviceSupport()` on both SDKs, callable before `VkDevice` creation.
- `BUILD.md` with build notes and a panel parameter cheat sheet.

### Changed

- Mip level selection is now `L = max(0, floor(log2(R)) - 1)`; radius changes
  inside a level only rewrite push constants.
- Full-resolution reconstruction uses four bilinear fetches (4-tap Catmull-Rom).
- Public headers use fixed-size storage and opaque handles only; no STL types
  cross the shared-library boundary.
- Android libraries are 16 KB page aligned and export only the public symbols.

### Fixed

- Android demo: sampler lifetime bug that wrote `VK_NULL_HANDLE` into a
  `COMBINED_IMAGE_SAMPLER` descriptor on the first `recreateAll()`.
- Demo: fall back to a procedural gradient background when
  `assets/wallpaper.ppm` is missing.
- Default demo blur lowered to 8 px so the glass refraction stays visible.

## [0.2.2] — 2026-11-28

### Fixed

- Validation-layer clean run on Mesa lavapipe (`0 error(s), 0 warning(s)`).
- Descriptor pool sizing when the mip chain is rebuilt at runtime.

## [0.2.1] — 2026-11-20

### Added

- `setBlur(radiusPx, blendSigma)` without pipeline rebuild.
- `mipLevelCount()` and `lastError()` accessors.

### Fixed

- `initialize()` on an already-initialized instance now returns `Status::Busy`
  instead of leaking GPU objects.

## [0.1.0] — 2026-11-10

### Added

- First public release: `liquidblur::BlurSDK` with copy, downsample and
  separable Gaussian compute shaders, three frame slots, and RGBA8 output.
