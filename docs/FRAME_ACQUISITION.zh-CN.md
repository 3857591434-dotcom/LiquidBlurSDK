# LiquidBlurSDK Android 取帧建议（Android 10+）

LiquidBlurSDK 是 **compute-only** 的：只采样你已持有的 `VkImage`，把模糊结果写入自己的输出图像，不创建 device、不提交队列、不等待、也不读回 CPU。帧从哪来直接决定延迟、耗电和是否发生 CPU 回读。

## 选型速查

| 场景 | 推荐取帧方式 | CPU 回读 | 说明 |
| --- | --- | --- | --- |
| 自己的渲染器已产出 `VkImage` / `AHardwareBuffer` / `SurfaceTexture` | 直接作为 `BlurSDK::record()` 输入 | 否 | 最优路径 |
| Android 12+（API 31+）Compose / View | `RenderEffect` / `Modifier.blur` / `GraphicsLayer + BlurEffect` | 否 | 原生 HWUI 模糊；不需要 SDK，除非还要 Liquid Glass |
| Android 10–11（API 29–30）模糊自己的 Compose/View UI | **`RenderNode` + `HardwareRenderer` → `ImageReader`（GPU usage）→ `Image.getHardwareBuffer()` → Vulkan 外部内存导入 → LiquidBlurSDK** | 否（GPU→GPU） | 推荐路径，见下文 |
| Android 10–11 模糊其他应用窗口/整屏 | `MediaProjection` + `VirtualDisplay` | 否 | 每次要系统授权与录屏提示；会把自身浮层录进去，有反馈风险 |
| Android 10–11 任意 `Window`、无 MediaProjection | `PixelCopy.request(window, rect, bitmap, …)` | **是**（GPU→CPU→Vulkan 上传） | 唯一公开兜底；必须用缩小后的目标 Bitmap 并实测 |
| 其他应用隐藏窗口 / SurfaceFlinger 图层 | `SurfaceControl.captureLayers` 等 | 通常仍是 CPU | 隐藏/non-SDK API，可能被限制或随 OEM 不同；不建议生产使用 |

## 推荐路径：HardwareRenderer + ImageReader + AHardwareBuffer

```
现有 Compose / View 内容
  └─ 记录到自己的 RenderNode（canvas 裁剪到底栏区域，可同时 1/N 缩放）
       └─ HardwareRenderer.setContentRoot(renderNode)
            └─ HardwareRenderer.setSurface(imageReader.surface)
                 └─ ImageReader（RGBA_8888，USAGE_GPU_SAMPLED_IMAGE | USAGE_GPU_COLOR_OUTPUT）
                      └─ Image.getHardwareBuffer()
                           └─ VK_ANDROID_external_memory_android_hardware_buffer 导入
                                └─ LiquidBlurSDK::record()（mipmap 高斯）
                                     └─ Vulkan 呈现 / 合成
```

### 1. 创建 GPU ImageReader

```kotlin
val reader = ImageReader.newInstance(
    outW, outH, PixelFormat.RGBA_8888, 3,
    HardwareBuffer.USAGE_GPU_SAMPLED_IMAGE or HardwareBuffer.USAGE_GPU_COLOR_OUTPUT,
)
reader.setOnImageAvailableListener({ r ->
    val image = r.acquireLatestImage() ?: return@setOnImageAvailableListener
    try {
        val ahb = image.hardwareBuffer   // API 28+，image.close() 之前有效
        nativeImportBlurAndPresent(ahb)  // 必须在 close 前完成，或用 fence 保证 Vulkan 读完
    } finally {
        image.close()                    // Vulkan 还在用时绝不能提前 close
    }
}, blurHandler)
```

- 用 `RGBA_8888`（`AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM`）；YUV 需配合 `VkSamplerYcbcrConversion`。
- ImageReader 尺寸直接设为模糊分辨率（如底栏区域的 1/3），在 RenderNode canvas 里缩放。

### 2. 录制 RenderNode 并交给 HardwareRenderer

`HardwareRenderer` 只渲染你给的 `RenderNode`，不会自动取得 Activity 已合成的 Window 缓冲。保留物理 View 树作为真正 UI（触控/输入法/无障碍正常），把同一棵内容视图画进自己的 RenderNode：

```kotlin
val node = RenderNode("blur-capture")
val renderer = HardwareRenderer().apply {
    setName("BlurCapture")
    setOpaque(true)
    setSurface(reader.surface)
}

fun capture(contentView: View, barHeightPx: Int) {
    val canvas = node.beginRecording(outW, outH)   // UI 线程，仅在内容变化时
    try {
        val s = outW.toFloat() / contentView.width
        canvas.save()
        canvas.scale(s, s)
        canvas.translate(0f, -(contentView.height - barHeightPx).toFloat())
        contentView.draw(canvas)
        canvas.restore()
    } finally {
        node.endRecording()
    }
    renderer.setContentRoot(node)
    val result = renderer.createRenderRequest().setWaitForPresent(true).syncAndDraw()
}
```

- 不要把玻璃底栏自己画进被捕获的 View，避免反馈。
- 只在内容 invalidate 时录制；静态页面不要每帧重录。
- `RenderNode`/`RecordingCanvas` 不是线程安全的，录制在 UI 线程；`HardwareRenderer` 自己管理渲染线程。

### 3. Vulkan 1.1 导入 AHardwareBuffer（NDK）

- 创建设备时启用 `VK_ANDROID_external_memory_android_hardware_buffer` 扩展，并先检查支持。
- `AHardwareBuffer_fromHardwareBuffer(env, jHardwareBuffer)` 取 `AHardwareBuffer*`，`AHardwareBuffer_describe` 检查格式为 `AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM`。
- `VkImageCreateInfo.pNext` 挂 `VkExternalMemoryImageCreateInfo`，`handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID`，`usage = VK_IMAGE_USAGE_SAMPLED_BIT`，`tiling = OPTIMAL`。
- `vkGetAndroidHardwareBufferPropertiesANDROID` 取 `allocationSize` 与 `memoryTypeBits`。
- `VkMemoryAllocateInfo.pNext`：`VkMemoryDedicatedAllocateInfo{image}` → `VkImportAndroidHardwareBufferInfoANDROID{buffer=ahb}`；`memoryTypeIndex` 取 `memoryTypeBits` 首个可用位。
- bind 后 barrier `UNDEFINED → SHADER_READ_ONLY_OPTIMAL`，再交给 `BlurSDK::record()`。
- SDK 输出为 `R8G8B8A8_UNORM`、`GENERAL`；用你自己的 Vulkan render pass/swapchain 呈现，或在其上跑 GlassSDK。

### 4. 同步与生命周期

- 生产者写完前 Vulkan 不能采样；正式产品用显式 fence/semaphore（或 native AImageReader 自带 fence）。
- `Image.close()` 必须等引用其 AHardwareBuffer 的 Vulkan 提交完成。
- 每个新 Image 重新导入；不要跨帧缓存 `VkImage`，除非持有稳定 buffer 环。
- `frameSlot` 0..2 复用与 fence 对齐。
- 半径按捕获分辨率换算（`radiusPx / scale`）。
- GPU→GPU 不是零成本：仍有一次 HWUI 合成 + 采样，但省掉 GPU→CPU→GPU 往返，需真机实测。

## 兜底：PixelCopy

`PixelCopy.request(Window, Rect, Bitmap, listener, handler)` 是不走 MediaProjection 时读取其他窗口像素的唯一公开接口，属于 GPU→CPU 回读：只截需要区域、目标 Bitmap 直接设为缩小尺寸（PixelCopy 会缩放）、环形复用 Bitmap、用 direct buffer / 锁像素 Bitmap 交给 Vulkan，同一时刻只保留一个在途请求并丢弃过期帧。

## 参考实现

`BlurProbe` Android 10 探针把上述链路完整跑通：现有 Compose 内容 → RenderNode（1/3 缩放 + 底部 64dp 裁剪）→ HardwareRenderer → ImageReader → `Image.getHardwareBuffer()` → Vulkan 外部内存导入 → LiquidBlurSDK mipmap 高斯 → 带分阶段耗时统计的预览。
