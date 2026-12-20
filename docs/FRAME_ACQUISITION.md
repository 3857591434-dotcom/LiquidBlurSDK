# Recommended frame acquisition for LiquidBlurSDK (Android 10+)

LiquidBlurSDK is **compute-only**: it samples a `VkImage` you already own and
writes a blurred `VkImage`. It never submits work, waits on a queue, or reads
pixels back. The frame source you choose therefore decides latency, power use,
and whether pixels ever touch the CPU.

## TL;DR decision table

| Situation | Recommended frame source | CPU readback? | Notes |
| --- | --- | --- | --- |
| Your own renderer already produces a `VkImage` / `AHardwareBuffer` / `SurfaceTexture` | Sample that image directly | No | Best path: pass it as `BlurSDK::record()` input |
| Android 12+ (API 31+) Compose / View hierarchy | `RenderEffect` / `Modifier.blur` / `GraphicsLayer + BlurEffect` | No | Native HWUI blur; no SDK needed unless you also want Liquid Glass |
| Android 10–11 (API 29–30), blur your own Compose/View UI | **`RenderNode` + `HardwareRenderer` -> `ImageReader` (GPU usage) -> `Image.getHardwareBuffer()` -> Vulkan external memory import -> LiquidBlurSDK** | No (GPU->GPU) | Recommended path; see below. `HardwareRenderer`/`RenderNode` are public API 29; `Image.getHardwareBuffer()` is public API 28 |
| Android 10–11, blur another app's window / whole screen | `MediaProjection` + `VirtualDisplay` | No | Per-session system consent + recording indicator; mirror includes your own overlay windows (feedback risk). Only for screen-capture features |
| Android 10–11, arbitrary `Window` capture without MediaProjection | `PixelCopy.request(window, rect, bitmap, ...)` | **Yes** (GPU->CPU->Vulkan upload) | Only public fallback. Use a scaled-down destination Bitmap and measure; never capture full-res every frame |
| Other apps' hidden windows / SurfaceFlinger layers | `SurfaceControl.captureLayers` etc. | Usually CPU | Hidden / non-SDK APIs; blocked or OEM-dependent. Not recommended for production |

## Recommended Android 10 path: HardwareRenderer + ImageReader + AHardwareBuffer

```
existing Compose / View content
  |- recorded into your own RenderNode (crop + optional 1/N scale in canvas)
  |    `- android.graphics.HardwareRenderer.setContentRoot(renderNode)
  |         `- HardwareRenderer.setSurface(imageReader.surface)
  |              `- ImageReader (RGBA_8888, GPU_SAMPLED_IMAGE | GPU_COLOR_OUTPUT)
  |                   `- Image.getHardwareBuffer()
  |                        `- VK_ANDROID_external_memory_android_hardware_buffer import
  |                             `- LiquidBlurSDK::record() (mipmap Gaussian)
  |                                  `- present / composite (Vulkan swapchain; read back only for a prototype preview)
```

### 1. Create the GPU image reader

```kotlin
val reader = ImageReader.newInstance(
    outW, outH, PixelFormat.RGBA_8888, 3,
    HardwareBuffer.USAGE_GPU_SAMPLED_IMAGE or HardwareBuffer.USAGE_GPU_COLOR_OUTPUT,
)
reader.setOnImageAvailableListener({ r ->
    val image = r.acquireLatestImage() ?: return@setOnImageAvailableListener
    try {
        val ahb = image.hardwareBuffer   // API 28+, valid until image.close()
        nativeImportBlurAndPresent(ahb)  // must finish (or fence) before close()
    } finally {
        image.close()                    // keep Image open while Vulkan uses its AHardwareBuffer
    }
}, blurHandler)
```

- Format `RGBA_8888` (`AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM`); YUV needs `VkSamplerYcbcrConversion`.
- Size the reader **at the blur resolution** (e.g. 1/3 of the bar region). Scale in the RenderNode canvas; avoid allocating full-res GPU buffers you immediately downscale.
- Keep the `Image` open until the Vulkan submission sampling its `AHardwareBuffer` has completed (fence / queue wait / external semaphore).

### 2. Record existing UI into a RenderNode and draw with HardwareRenderer

`HardwareRenderer` draws the `RenderNode` you give it; it does **not** expose the Activity's already-composited window buffer. Keep the physical view hierarchy as the real UI (input/IME/accessibility keep working) and mirror its drawing into your node:

```kotlin
val node = RenderNode("blur-capture")
val renderer = HardwareRenderer().apply {
    setName("BlurCapture")
    setOpaque(true)
    setSurface(reader.surface)
}

fun capture(contentView: View, barHeightPx: Int) {
    // UI thread, only when content changed (OnDrawListener + Choreographer).
    val canvas = node.beginRecording(outW, outH)
    try {
        val s = outW.toFloat() / contentView.width
        canvas.save()
        canvas.scale(s, s)
        canvas.translate(0f, -(contentView.height - barHeightPx).toFloat())
        contentView.draw(canvas)       // existing ComposeView / View tree, unchanged
        canvas.restore()
    } finally {
        node.endRecording()
    }
    renderer.setContentRoot(node)
    val result = renderer.createRenderRequest()
        .setWaitForPresent(true)
        .syncAndDraw()
    // SYNC_OK normal; SYNC_REDRAW_REQUESTED retry next frame.
}
```

Caveats:

- Do not include the glass bar overlay itself in the captured view (feedback loop).
- Record only on invalidation; never re-record a static screen every frame.
- `RenderNode` / `RecordingCanvas` are not thread-safe: record on the UI thread; `HardwareRenderer` owns its render thread.
- Handle `syncAndDraw()` results (`SYNC_OK`, `SYNC_FRAME_DROPPED`, `SYNC_REDRAW_REQUESTED`, lost surface).

### 3. Import AHardwareBuffer into Vulkan 1.1 (NDK)

- Enable device extension `VK_ANDROID_external_memory_android_hardware_buffer` at `vkCreateDevice` and check support first.
- `AHardwareBuffer* ahb = AHardwareBuffer_fromHardwareBuffer(env, jHardwareBuffer);` then `AHardwareBuffer_describe`.
- Create `VkImage` with `VkExternalMemoryImageCreateInfo{ handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID }`, format `VK_FORMAT_R8G8B8A8_UNORM`, usage `VK_IMAGE_USAGE_SAMPLED_BIT`, tiling `OPTIMAL`.
- `vkGetAndroidHardwareBufferPropertiesANDROID(device, ahb, &props)` gives `allocationSize` and `memoryTypeBits`.
- Allocate memory with `VkMemoryAllocateInfo.pNext` -> `VkMemoryDedicatedAllocateInfo{ image }` -> `VkImportAndroidHardwareBufferInfoANDROID{ buffer = ahb }`; memoryTypeIndex from `props.memoryTypeBits`.
- Bind, transition `UNDEFINED -> SHADER_READ_ONLY_OPTIMAL`, then pass as `liquidblur::VulkanInput{ imageView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, w, h }` to `BlurSDK::record()`.
- SDK output is `R8G8B8A8_UNORM` in `GENERAL`; present via your own Vulkan render pass/swapchain, or run GlassSDK on top.

### 4. Synchronization and lifecycle checklist

- Producer must finish writing before Vulkan samples; `setWaitForPresent(true)` + ImageReader is usually enough for prototypes, but production should use explicit fence/semaphore if the driver defers composition.
- Never `Image.close()` while Vulkan still references its `AHardwareBuffer`.
- Re-import each new Image/HardwareBuffer; don't cache a `VkImage` across buffers unless you own a ring of stable `AHardwareBuffer`s.
- Synchronize `frameSlot` (0..2) reuse with fences.
- Radius is in the captured input's pixels (`radiusPx / scale`).
- GPU->GPU is not free: it still costs one HWUI composition + sampling, but removes the GPU->CPU->GPU round-trip. Measure on device.

## Fallback: PixelCopy (only when you do not control the producer)

`PixelCopy.request(Window, Rect, Bitmap, listener, handler)` is the only public way to read another window's pixels without MediaProjection, and it is a GPU->CPU readback:

- Capture only the region you need and set the destination Bitmap to a **scaled-down size** (e.g. 360x64 instead of 1080x192); PixelCopy scales the source rect to the destination.
- Reuse destination Bitmaps in a ring; hand pixels to Vulkan via direct buffers / locked Bitmaps, not JNI `int[]`.
- Keep only one capture in flight and drop stale frames.

## Prototype reference

The `BlurProbe` Android 10 prototype validates the recommended path end to end: existing Compose content -> RenderNode (1/3 scale, bottom 64dp crop) -> HardwareRenderer -> ImageReader -> `Image.getHardwareBuffer()` -> Vulkan external memory import -> LiquidBlurSDK mipmap Gaussian -> preview with per-stage latency stats.
