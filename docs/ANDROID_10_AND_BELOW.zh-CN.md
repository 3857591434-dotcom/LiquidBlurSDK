# 安卓 10 及以下接入追加说明（API ≤ 29）

本文是 [`FRAME_ACQUISITION.zh-CN.md`](FRAME_ACQUISITION.zh-CN.md) 的补充，专门说明
**Android 10（API 29）及以下** 如何把帧交给 LiquidBlurSDK，以及我们在真机验证
`RenderNode + HardwareRenderer + ImageReader + AHardwareBuffer + Vulkan 外部内存`
时踩到的 Android 10 必改项。Android 11（API 30）没有 `RenderEffect`，走的也是同一条
`HardwareRenderer` 路径；SDK 的 Android 预编译库最低平台是 API 29。

## 一句话选型

| 系统版本 | 推荐取帧 | 是否经过 CPU | 说明 |
| --- | --- | --- | --- |
| Android 10（API 29） | `RenderNode` → `HardwareRenderer` → `ImageReader`（GPU usage）→ `Image.getHardwareBuffer()` → Vulkan 外部内存导入 | **否** | 本文主路径；保留现有 Compose/View UI，不需要重写成 Vulkan |
| Android 10（API 29）且设备缺少 `VK_ANDROID_external_memory_android_hardware_buffer` | 缩小目标 Bitmap 的 `PixelCopy` → 锁像素上传/读回 | 是 | 唯一公开兜底，见 `FRAME_ACQUISITION.zh-CN.md` 的 PixelCopy 小节 |
| Android 8–9（API 26–28） | `PixelCopy` 到缩小 Bitmap → 上传，或 CPU 降采样模糊/关闭实时模糊 | 是 | 公开 `android.graphics.HardwareRenderer` 从 API 29 才开始有；没有零拷贝路径 |
| Android 7.1 及以下 | 不支持 | — | API < 26 不在 SDK 支持范围 |

> `MediaProjection + VirtualDisplay` 需要录屏授权和常驻提示，还会把自身浮层录进去；
> 隐藏 `SurfaceControl.captureLayers` 是 non-SDK、随 OEM 变动。二者都不建议作为产品取帧方案。

## 为什么 Android 10 可以 GPU→GPU

- `HardwareRenderer`（API 29）是公开类：接收一个 `RenderNode`，用 Android 自己的 HWUI
  渲染线程把内容画到你给的 `Surface`。
- `ImageReader.newInstance(w, h, PixelFormat.RGBA_8888, 3, USAGE_GPU_SAMPLED_IMAGE | USAGE_GPU_COLOR_OUTPUT)`
  提供一个 GPU 可写、GPU 可采样的 Surface。
- `Image.getHardwareBuffer()`（API 28）拿到 `AHardwareBuffer`，经
  `VK_ANDROID_external_memory_android_hardware_buffer` 导入 VkImage，直接交给
  `BlurSDK::record()`。
- 全程不调用 `PixelCopy.request(Window, Rect, Bitmap)`，不分配输入 Bitmap，不做
  GPU→CPU→Vulkan 往返。

限制也要明确：

- `HardwareRenderer` **只渲染你传给它的 `RenderNode`**，不会自动拿到 Activity 已经合成好的
  Window 缓冲区。你需要在 UI 线程把现有 View 树录制到自己的 RenderNode。
- 现有 Compose/View 树继续作为真正的 UI（触摸、输入法、无障碍不变），只是把它的绘制
  记录镜像一份给 RenderNode。
- 不要把玻璃底栏自己画进被捕获的 View，否则底栏会采样到自己的上一帧形成反馈。常见做法：
  玻璃底栏放在独立的 `Popup`/子窗口，捕获 Activity 的 `decorView`，或捕获前裁剪掉底栏区域。

## Android 10 最小可用代码

### 1. GPU ImageReader

```kotlin
val outW = max(1, contentWidth / 3)   // 直接录到 1/3 模糊分辨率，降低 HWUI/采样成本
val outH = max(1, (barHeightPx * outW / contentWidth.toFloat()).roundToInt())
val reader = ImageReader.newInstance(
    outW, outH, PixelFormat.RGBA_8888, 3,
    HardwareBuffer.USAGE_GPU_SAMPLED_IMAGE or HardwareBuffer.USAGE_GPU_COLOR_OUTPUT,
)
reader.setOnImageAvailableListener({ r ->
    val image = r.acquireLatestImage() ?: return@setOnImageAvailableListener
    try {
        val ahb = image.hardwareBuffer ?: return@setOnImageAvailableListener
        nativeImportBlurAndConsume(ahb)   // 必须等 Vulkan 提交读完后再返回
    } finally {
        image.close()                      // Vulkan 还在用 AHardwareBuffer 时绝不能提前 close
    }
}, readerHandler)
```

### 2. RenderNode + HardwareRenderer（含 Android 10 必改项）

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
    val canvas = node.beginRecording()          // 仅 UI 线程
    try {
        val s = outW.toFloat() / contentView.width
        canvas.save()
        canvas.scale(s, s)
        canvas.translate(0f, -(contentView.height - barHeightPx).toFloat())
        contentView.draw(canvas)                // 现有 ComposeView / View 树
        canvas.restore()
    } finally {
        node.endRecording()
    }

    val result = renderer.createRenderRequest()
        .setVsyncTime(System.nanoTime())        // ★ Android 10 必须显式设置，见下文
        .setWaitForPresent(true)
        .syncAndDraw()
    // SYNC_OK 正常；SYNC_REDRAW_REQUESTED 下一帧重试；其他错误走降级
}
```

只在内容真正 invalidate 时录制：给内容 View 挂 `ViewTreeObserver.OnDrawListener` 把
`dirty` 置位，再用 `Choreographer.FrameCallback` 在 `dirty && !busy` 时录制并
`syncAndDraw()`。静态页面不要每帧重录。

### 3. ★ Android 10 必改：给 `FrameRenderRequest` 传 `setVsyncTime(System.nanoTime())`

这是真机（荣耀 V20 / 麒麟 980 / Mali-G76 / Android 10 / Vulkan 1.1.97）实测踩到的
HWUI 崩溃，**不设置会在首帧后触发 SIGABRT**：

- 现象：Vulkan 导入、`BlurSDK::record()`、读回全都成功；随后 `RenderThread` 在
  `libhwui.so` 里 `__android_log_assert → abort()`，stderr/日志中的断言原文是：

  ```
  Impossible totalDuration 0
  ```

- 原因：Android 10 `HardwareRenderer.FrameRenderRequest.reset()` 默认把 intended-vsync
  设为 `AnimationUtils.currentAnimationTimeMillis()`。在 `Choreographer.FrameCallback` 里
  这是当前帧的**锁定 vsync 时钟**（比实际时间早）；而 HWUI 的 `JankTracker::finishFrame()`
  计算帧耗时时要减去 RenderThread 排队等待时间（`SyncStart - SyncQueued`）。
  `HardwareRenderer` 的帧排在 Activity 主窗口绘制之后，排队一长，扣完的
  `totalDuration` 变成 0，触发 `LOG_ALWAYS_FATAL_IF(totalDuration <= 0, ...)`。
- 修复：在 `syncAndDraw()` 之前调用 `.setVsyncTime(System.nanoTime())`（官方文档也允许
  使用 `CLOCK_MONOTONIC` 的 `System.nanoTime()`）。这样 `IntendedVsync >= SyncQueued`，
  扣除排队时间后耗时恒为正。

这条对 Android 11（API 30）同样建议保留；在 API 31+ 走 `RenderEffect` 的应用不会用到
`HardwareRenderer`，无需此补丁。

## Vulkan 1.1 导入 AHardwareBuffer 清单

- 创建 `VkDevice` 时启用 `VK_ANDROID_external_memory_android_hardware_buffer`（先枚举
  设备扩展确认支持；不支持就回退 PixelCopy）。按需附带 `VK_KHR_external_memory`、
  `VK_KHR_dedicated_allocation`。
- JNI 里 `AHardwareBuffer_fromHardwareBuffer(env, jHardwareBuffer)` 取 `AHardwareBuffer*`，
  `AHardwareBuffer_describe` 校验 `width/height/layers` 以及格式必须是
  `AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM`。
- 每帧新建外部 `VkImage`：`pNext` 挂 `VkExternalMemoryImageCreateInfo`，
  `handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID`，
  `usage = VK_IMAGE_USAGE_SAMPLED_BIT`，`tiling = OPTIMAL`。
- `vkGetAndroidHardwareBufferPropertiesANDROID` 取 `allocationSize` 与 `memoryTypeBits`；
  分配内存时 `pNext` 链为 `VkMemoryDedicatedAllocateInfo{image}` →
  `VkImportAndroidHardwareBufferInfoANDROID{buffer = ahb}`，`memoryTypeIndex` 取
  `memoryTypeBits` 的首个可用位。
- `vkBindImageMemory` 后把布局从 `UNDEFINED` 转到 `SHADER_READ_ONLY_OPTIMAL`，再调用：

  ```cpp
  liquidblur::VulkanInput in{};
  in.imageView = importedView;
  in.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  in.width = desc.width;
  in.height = desc.height;
  blur.record(cmd, in, /*frameSlot=*/0);
  ```

- 用 `VkFence`（超时 2 秒）等待提交完成；失败时先 `vkQueueWaitIdle` 再释放导入的
  image/memory/view，绝不能 Vulkan 还在采样时 `Image.close()` 或销毁 AHardwareBuffer。
- SDK 输出在 `blur.output()`（RGBA8 / `GENERAL` 布局）。正式产品应直接用 Vulkan
  render pass / swapchain 或 GPU 合成呈现，保持零 CPU 回读；只有预览/诊断才建议读回。
  若只读回底栏 1/3 尺寸（如 360×64，约 92 KB），可在 native 回写 direct ByteBuffer 时
  顺手做 EV 曝光（`rgb × 2^EV`），Kotlin 用 `Bitmap.copyPixelsFromBuffer` 更新三缓冲
  Bitmap（递增 generation id 让 HWUI 上传新帧）。

## 同步与生命周期（Android 10）

- `HardwareRenderer.syncAndDraw()` 会等 HWUI 把树同步完；`setWaitForPresent(true)` 只是
  原型级同步。若驱动延迟合成，正式产品应额外用显式 fence/semaphore；Android 10 没有
  公开 `Image.getFence()`（API 33 才有），必要时用 native `AImageReader` 或自己持有
  稳定 AHardwareBuffer 环。
- 每个新 `Image` 重新导入 VkImage；不要跨帧缓存单个导入的 VkImage（除非自己管理
  稳定 AHardwareBuffer 环），否则会读到已释放的 buffer。
- `Image.getHardwareBuffer()` 返回的 buffer 只在 `Image` 关闭前有效；native 调用必须在
  `image.close()` 之前等 fence 完成。
- 同一时刻只保留一个在途帧（`busy` 标志），`ImageReader` `maxImages=3`，用
  `acquireLatestImage()` 并在处理完立即关闭；结果回主线程后清 `busy`，避免旧帧堆积。
- 录制必须在 UI 线程（`RenderNode`/`RecordingCanvas` 非线程安全）；`HardwareRenderer`
  自己管理渲染线程，不要在别的线程 `draw`。
- 发生 `SYNC_REDRAW_REQUESTED` 时下一帧重试；`SYNC_FRAME_DROPPED`/其他错误记录并降级。

## Android 9 及以下（API ≤ 28）怎么办

公开的 `android.graphics.HardwareRenderer` 从 API 29 才存在，因此 API 28 及以下**没有
零拷贝的 RenderNode→ImageReader→AHardwareBuffer 路径**。建议：

1. 优先降级到 `PixelCopy.request(window, srcRect, destBitmap, ...)`，把目标 Bitmap
   直接设为缩小尺寸（如 1/3：360×64，回读约 92 KB），再走 `BlurSDK` 的 Bitmap 上传
   路径（`AndroidBitmap_lockPixels` / direct buffer），或 CPU 盒式模糊兜底。
2. 如果只是想要磨砂观感、且能接受非实时，降低更新频率（例如最多 20–30 fps）并减小
   目标尺寸，避免拖累滑动。
3. 不要尝试用 GLES 替代 Vulkan：LiquidBlurSDK 本身只做 Vulkan 1.1 compute，GLES 只是
   另一条 CPU/GPU 同步更重的绕路，SDK 不提供 GLES 后端。
4. 不要用 `MediaProjection` 伪装零拷贝：授权弹窗、录屏通知、录到自身浮层的反馈都不适合
   客户端产品。

## 排障表

| 现象 | 原因 / 处理 |
| --- | --- |
| 首帧成功、随后 `RenderThread` 收到 `SIGABRT`，日志含 `Impossible totalDuration 0` | 未设置 `setVsyncTime(System.nanoTime())`；Android 10 HWUI JankTracker 断言，见上文 |
| `Image.getHardwareBuffer()` 返回 null 或格式不是 RGBA8 | `ImageReader` 没用 `PixelFormat.RGBA_8888`；或 usage flags 缺少 `USAGE_GPU_SAMPLED_IMAGE | USAGE_GPU_COLOR_OUTPUT` |
| Vulkan 报 `VK_ERROR_INVALID_EXTERNAL_HANDLE` / 无兼容内存类型 | 设备未启用 `VK_ANDROID_external_memory_android_hardware_buffer`，或内存分配没挂 `VkMemoryDedicatedAllocateInfo` + `VkImportAndroidHardwareBufferInfoANDROID` |
| 底栏出现自己上一帧的拖影/反馈 | 被捕获的 View 包含玻璃底栏自身；把底栏放进独立 Popup 或录制前裁剪掉底栏区域 |
| 画面卡、延迟大 | 检查是否还在走全分辨率 PixelCopy/CPU 回读；`ImageReader` 直接建 1/3 目标尺寸，RenderNode canvas 里缩放；只在内容变化时录制 |
| 模糊半径明显不对 | SDK 半径是目标分辨率像素；按 `radiusSourcePx * targetW / contentW` 换算 |
| Android 8/9 没有 `HardwareRenderer` | 正常；走 PixelCopy 缩小 Bitmap→BlurSDK/CPU 兜底，没有公开零拷贝替代 |
| 首帧耗时高（几十毫秒） | Vulkan 设备/管线首次初始化与首帧着色器编译是一次性成本；后续稳态帧只做导入+record+fence 等待 |

## 真机验证记录（参考）

在荣耀 V20（PCT-AL10，麒麟 980，Android 10 / API 29，Mali-G76，Vulkan 1.1.97）上，
使用 `BlurProbe` 探针实测：

- 内容 1080×2193，底栏区域 1080×192 → 目标 360×64；`RenderNode` 录制 1/3 缩放 +
  底部裁剪，`HardwareRenderer` 输出到 GPU ImageReader。
- 首帧约 30–50 ms（含初始化）；稳态帧 `AHardwareBuffer` 导入 + `BlurSDK::record()`
  全 mipmap 高斯 + 小尺寸回读约 3–4 ms，主循环连续出帧流畅。
- 未加 `setVsyncTime(System.nanoTime())` 时，首帧/第二帧后必现 `RenderThread` 的
  `Impossible totalDuration 0` SIGABRT；加上后稳定运行，无崩溃。
- 这证明 Android 10 上 GPU→GPU 的 `HardwareRenderer → AHB → Vulkan` 路线可用且比
  PixelCopy 全分辨率采集（此前实测约 20.7 ms/帧）低延迟得多。