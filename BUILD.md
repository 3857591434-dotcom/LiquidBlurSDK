# LiquidBlurSDK 0.3.0 构建说明

要求：CMake ≥ 3.20、支持 Vulkan 1.1 的驱动、glslc（Android NDK 自带）。

## A. 桌面（Linux，x86_64）

```bash
cmake -S . -B build-linux-glass -DCMAKE_BUILD_TYPE=Release -DLIQUIDBLUR_BUILD_LIQUID_GLASS=ON
cmake --build build-linux-glass -j
./build-linux-glass/demo/liquidblur_demo --input demo/assets/wallpaper.ppm \
  --output /tmp/glass.ppm --glass --radius 42 \
  --panel-x 18 --panel-y 378 --panel-w 1044 --panel-h 2202 \
  --panel-radius 114 --refraction 162 --refraction-amount 42 \
  --dispersion 0.58 --shadow 30
```

无 GPU 的机器可用 Mesa 的 lavapipe 软件实现：

```bash
export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json
```

## B. Android（arm64-v8a）

```bash
cmake -S . -B build-android-glass \
  -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 \
  -DLIQUIDBLUR_BUILD_LIQUID_GLASS=ON
cmake --build build-android-glass -j
```

宿主工程在 CMake 里加：

```cmake
set(LIQUIDBLUR_ROOT /path/to/LiquidBlurSDK-0.3.0)
add_subdirectory(${LIQUIDBLUR_ROOT} liquidblur)
target_link_libraries(your_target liquidblur liquidglass vulkan android log)
```

预编译产物：`prebuilt/arm64-v8a/libliquidblur.so`、`libliquidglass.so`，
头文件在 `include/liquidblur/`、`include/liquidglass/`。

## C. 面板参数速查

| 参数 | 含义 | 典型值 |
| --- | --- | --- |
| panel-x/y/w/h | 面板矩形（px，屏幕坐标） | 必须完全在屏内，否则 rim 被裁掉，折射不触发 |
| panel-radius | 圆角 px | 34–48dp |
| refraction | rim 高度 px | 54–88dp |
| refraction-amount | 边缘位移 px | 14–24dp |
| dispersion | 色散 0–1 | 0.58 |
| radius（BlurSDK） | 模糊半径 px | 18–30dp |

> 关键：面板贴满全屏时四边都在屏幕外，`refraction` 的采样带没有可见面积，
> 折射会完全不出现。要看到折射，面板必须内缩，边缘留在屏内。
