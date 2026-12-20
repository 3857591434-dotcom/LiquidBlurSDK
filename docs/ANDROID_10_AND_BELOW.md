# Addendum: Using LiquidBlurSDK on Android 10 and Below (API ≤ 29)

This is a companion to [`FRAME_ACQUISITION.md`](FRAME_ACQUISITION.md). It explains
how to feed frames to LiquidBlurSDK on **Android 10 (API 29) and below**, including
the Android 10-specific fix we found on a real device while validating the
`RenderNode + HardwareRenderer + ImageReader + AHardwareBuffer + Vulkan external
memory` path. Android 11 (API 30) has no `RenderEffect` either and uses the same
`HardwareRenderer` path; the Android prebuilt libraries target Android 10+ (API 29).

## Quick selection

| OS version | Recommended frame source | CPU round-trip | Notes |
| --- | --- | --- | --- |
| Android 10 (API 29) | `RenderNode` → `HardwareRenderer` → `ImageReader` (GPU usage) → `Image.getHardwareBuffer()` → Vulkan external-memory import | **No** | Main path below; keep your existing Compose/View UI, no Vulkan UI rewrite |
| Android 10, device lacks `VK_ANDROID_external_memory_android_hardware_buffer` | Downscaled `PixelCopy` → Bitmap upload | Yes | Only public fallback; see the PixelCopy section of `FRAME_ACQUISITION.md` |
| Android 8–9 (API 26–28) | Downscaled `PixelCopy` → upload, or CPU blur / disable live blur | Yes | Public `android.graphics.HardwareRenderer` starts at API 29; no zero-copy public path |
| Android 7.1 and older | Unsupported | — | API < 26 is outside SDK support |

`MediaProjection + VirtualDisplay` needs a screen-capture grant and shows a
recording indicator; it also captures your own overlay. Hidden `SurfaceControl`
capture APIs are non-SDK and vary by OEM. Neither is recommended for a product.

## Why Android 10 can stay GPU→GPU

- `HardwareRenderer` (API 29) takes a `RenderNode` and renders it to a `Surface`
  using Android's own HWUI render thread.
- `ImageReader.newInstance(w, h, PixelFormat.RGBA_8888, 3, USAGE_GPU_SAMPLED_IMAGE | USAGE_GPU_COLOR_OUTPUT)`
  provides a GPU-writable and GPU-samplable Surface.
- `Image.getHardwareBuffer()` (API 28) exposes the `AHardwareBuffer`, which can be
  imported as a `VkImage` via `VK_ANDROID_external_memory_android_hardware_buffer`
  and passed straight to `BlurSDK::record()`.
- No `PixelCopy.request(Window, Rect, Bitmap)`, no input Bitmap, no GPU→CPU→Vulkan
  round-trip.

Limits to keep in mind:

- `HardwareRenderer` **only renders the `RenderNode` you give it**; it does not
  automatically obtain the Activity's already-composited window buffer. Record your
  existing view tree into your own RenderNode on the UI thread.
- Your real Compose/View hierarchy stays on screen as the UI (touch, IME and
  accessibility keep working); you only mirror its drawing.
- Never include the glass bar itself in the captured view, or the bar samples its
  own previous frame (feedback). Put the bar in a separate `Popup` window, or clip
  it out before recording.

## Minimal Android 10 code

### 1. GPU ImageReader

```kotlin
val outW = max(1, contentWidth / 3)   // record directly at 1/3 blur resolution
val outH = max(1, (barHeightPx * outW / contentWidth.toFloat()).roundToInt())
val reader = ImageReader.newInstance(
    outW, outH, PixelFormat.RGBA_8888, 3,
    HardwareBuffer.USAGE_GPU_SAMPLED_IMAGE or HardwareBuffer.USAGE_GPU_COLOR_OUTPUT,
)
reader.setOnImageAvailableListener({ r ->
    val image = r.acquireLatestImage() ?: return@setOnImageAvailableListener
    try {
        val ahb = image.hardwareBuffer ?: return@setOnImageAvailableListener
        nativeImportBlurAndConsume(ahb)   // must finish Vulkan submission/read before returning
    } finally {
        image.close()                      // never close while Vulkan still uses the AHardwareBuffer
    }
}, readerHandler)
```

### 2. RenderNode + HardwareRenderer (with the Android 10 must-have fix)

```kotlin
val node = RenderNode("blur-capture").apply {
    setPosition(0, 0, outW, outH)
    setClipToBounds(true)
}
val renderer = HardwareRenderer().apply {
    setName("BlurCapture")
    setOpaque(true)
    setSurface(reader.surface)
    setContentRoot(node)
}

fun capture(contentView: View, barHeightPx: Int) {
    val canvas = node.beginRecording()          // UI thread only
    try {
        val s = outW.toFloat() / contentView.width
        canvas.save()
        canvas.scale(s, s)
        canvas.translate(0f, -(contentView.height - barHeightPx).toFloat())
        contentView.draw(canvas)                // existing ComposeView / View tree
        canvas.restore()
    } finally {
        node.endRecording()
    }

    val result = renderer.createRenderRequest()
        .setVsyncTime(System.nanoTime())        // ★ REQUIRED on Android 10, see below
        .setWaitForPresent(true)
        .syncAndDraw()
    // SYNC_OK: ok; SYNC_REDRAW_REQUESTED: retry next frame; otherwise degrade.
}
```

Record only when content is actually invalidated: attach a
`ViewTreeObserver.OnDrawListener` that sets `dirty = true`, then in a
`Choreographer.FrameCallback` record and `syncAndDraw()` when `dirty && !busy`.
Do not re-record a static screen every frame.

### 3. ★ Android 10 must-have: `FrameRenderRequest.setVsyncTime(System.nanoTime())`

On a real device (Honor V20 / Kirin 980 / Mali-G76 / Android 10 / Vulkan 1.1.97)
omitting this caused a `SIGABRT` on `RenderThread` right after the first frame:

- All native work succeeded (`AHardwareBuffer` import, `BlurSDK::record()`, readback);
  then `libhwui.so` hit `LOG_ALWAYS_FATAL` and aborted inside `JankTracker::finishFrame`:

  ```
  Impossible totalDuration 0
  ```

- Cause: Android 10's `HardwareRenderer.FrameRenderRequest.reset()` defaults the
  intended-vsync to `AnimationUtils.currentAnimationTimeMillis()`. Inside a
  `Choreographer.FrameCallback` that is the **locked vsync clock** (older than now).
  HWUI then subtracts RenderThread queue wait (`SyncStart - SyncQueued`) from frame
  duration. Because `HardwareRenderer` work queues behind the Activity window draw,
  the subtraction can reduce `totalDuration` to 0, tripping
  `LOG_ALWAYS_FATAL_IF(totalDuration <= 0, ...)`.
- Fix: call `.setVsyncTime(System.nanoTime())` before `syncAndDraw()` (the API docs
  also allow `CLOCK_MONOTONIC` `System.nanoTime()`). Then
  `IntendedVsync >= SyncQueued`, so the duration stays positive after subtracting
  the stall. Keep this on Android 11 (API 30) as well.

## Vulkan 1.1 AHardwareBuffer import checklist

- Enable `VK_ANDROID_external_memory_android_hardware_buffer` when creating the
  `VkDevice` after checking device extension support; fall back to PixelCopy if
  missing. Optionally enable `VK_KHR_external_memory` and
  `VK_KHR_dedicated_allocation`.
- In JNI, get `AHardwareBuffer*` with `AHardwareBuffer_fromHardwareBuffer(env, jHardwareBuffer)`;
  `AHardwareBuffer_describe` must report `AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM` and
  matching width/height/layers.
- Create a fresh external `VkImage` per frame: `pNext = VkExternalMemoryImageCreateInfo`,
  `handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID`,
  `usage = VK_IMAGE_USAGE_SAMPLED_BIT`, `tiling = OPTIMAL`.
- Query `vkGetAndroidHardwareBufferPropertiesANDROID` for `allocationSize` and
  `memoryTypeBits`; allocate with `VkMemoryDedicatedAllocateInfo{image}` →
  `VkImportAndroidHardwareBufferInfoANDROID{buffer = ahb}` chained through
  `VkMemoryAllocateInfo.pNext`.
- Bind memory, barrier `UNDEFINED → SHADER_READ_ONLY_OPTIMAL`, then:

  ```cpp
  liquidblur::VulkanInput in{};
  in.imageView = importedView;
  in.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  in.width = desc.width;
  in.height = desc.height;
  blur.record(cmd, in, /*frameSlot=*/0);
  ```

- Wait on a `VkFence` (2 s timeout); on timeout call `vkQueueWaitIdle` before
  destroying imported image/memory/view. Never close the `Image` or free the AHB
  while Vulkan still samples it.
- SDK output is RGBA8 in `GENERAL` layout (`blur.output()`). Production should
  present it with a Vulkan render pass/swapchain or GPU composition (zero readback).
  Prototype preview only: read back the 1/3-size output (e.g. 360×64 ≈ 92 KB) into
  a direct ByteBuffer with EV exposure (`rgb × 2^EV`), then
  `Bitmap.copyPixelsFromBuffer` into a 3-slot Bitmap ring (bumping generation id).

## Synchronization and lifecycle

- `syncAndDraw()` with `setWaitForPresent(true)` is enough for prototypes; for
  production add an explicit fence/semaphore if the driver defers composition.
  Android 10 has no public `Image.getFence()` (API 33+); use native `AImageReader`
  or a stable AHardwareBuffer ring if you need explicit fences.
- Re-import each new `Image`; do not cache one imported `VkImage` across frames
  unless you own a stable ring of AHardwareBuffers.
- `Image.getHardwareBuffer()` is valid only until `image.close()`; complete native
  work first.
- Keep one frame in flight (`busy` flag), `ImageReader` `maxImages = 3`, call
  `acquireLatestImage()` and close immediately after processing; clear `busy` on
  the main thread when the output is published.
- Record on the UI thread only; `HardwareRenderer` owns its render thread.
- Handle `SYNC_REDRAW_REQUESTED` by retrying next frame; log and fall back on
  `SYNC_FRAME_DROPPED`/other errors.

## Android 9 and below (API ≤ 28)

Public `android.graphics.HardwareRenderer` only exists from API 29, so API 28 and
below have **no public zero-copy RenderNode→ImageReader→AHardwareBuffer path**:

1. Fall back to `PixelCopy.request(window, srcRect, destBitmap, ...)` with a
   **downscaled destination Bitmap** (e.g. 360×64 ≈ 92 KB), then use the Bitmap
   upload path (`AndroidBitmap_lockPixels` / direct buffer) or CPU box blur.
2. For just a frosted look on old devices, lower the update rate (20–30 fps) and
   target size.
3. Do not replace Vulkan with GLES: LiquidBlurSDK is compute-only Vulkan 1.1 and
   offers no GLES backend.
4. Do not fake zero-copy with `MediaProjection`: permission prompt, recording
   indicator and self-capture feedback make it unsuitable for a client UI.

## Troubleshooting

| Symptom | Cause / action |
| --- | --- |
| First frame succeeds, then `RenderThread` gets `SIGABRT` with `Impossible totalDuration 0` | Missing `setVsyncTime(System.nanoTime())`; Android 10 HWUI JankTracker assertion |
| `Image.getHardwareBuffer()` is null or format is not RGBA8 | `ImageReader` not `PixelFormat.RGBA_8888`, or missing `USAGE_GPU_SAMPLED_IMAGE | USAGE_GPU_COLOR_OUTPUT` |
| `VK_ERROR_INVALID_EXTERNAL_HANDLE` / no compatible memory type | Extension not enabled on the device, or allocation missing `VkMemoryDedicatedAllocateInfo` + `VkImportAndroidHardwareBufferInfoANDROID` |
| Bar shows ghosting/feedback of its own previous frame | Captured view includes the glass bar; use a separate Popup or clip out the bar region |
| High latency / jank | Still doing full-res PixelCopy or CPU readback; create the ImageReader at 1/3 size, scale in RenderNode canvas, record only on invalidation |
| Blur radius looks wrong | SDK radius is in target-resolution pixels: `radiusSourcePx * targetW / contentW` |
| No `HardwareRenderer` on Android 8/9 | Expected; use downscaled PixelCopy → BlurSDK/CPU fallback |
| First frame takes tens of ms | One-time Vulkan init/shader warm-up; steady-state frames only import + record + fence wait |

## Measured reference

On Honor V20 (PCT-AL10, Kirin 980, Android 10 / API 29, Mali-G76,
Vulkan 1.1.97), the `BlurProbe` prototype measured:

- Content 1080×2193, bottom bar region 1080×192 → target 360×64; RenderNode
  recorded at 1/3 scale clipped to the bottom region, HardwareRenderer outputs to
  the GPU ImageReader.
- First frame ~30–50 ms including initialization; steady-state AHB import +
  LiquidBlurSDK full mipmap Gaussian + small readback ~3–4 ms, smooth continuous
  frames on the main loop.
- Without `setVsyncTime(System.nanoTime())`, `RenderThread` reliably aborted with
  `Impossible totalDuration 0` after the first/second frame; with it, no crash.
- This confirms the GPU→GPU path on Android 10 is viable and much lower latency
  than full-resolution PixelCopy capture (previously ~20.7 ms/frame).