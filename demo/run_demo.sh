#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
BUILD_DIR="${LIQUIDBLUR_BUILD_DIR:-$ROOT/build-linux}"
BIN="$BUILD_DIR/demo/liquidblur_demo"

GLSLC="${LIQUIDBLUR_GLSLC:-}"
if [ -z "$GLSLC" ] && [ -n "${ANDROID_NDK_HOME:-}" ]; then
  GLSLC="$ANDROID_NDK_HOME/shader-tools/linux-x86_64/glslc"
fi

if [ ! -x "$BIN" ]; then
  echo "building $BUILD_DIR ..."
  CMAKE_ARGS=(-S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release)
  if [ -n "$GLSLC" ]; then CMAKE_ARGS+=("-DLIQUIDBLUR_GLSLC=$GLSLC"); fi
  cmake "${CMAKE_ARGS[@]}"
  cmake --build "$BUILD_DIR" -j"$(nproc)"
fi

python3 "$HERE/make_assets.py"
mkdir -p "$HERE/out"
HAS_VALIDATION=0
for candidate in /usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json \
                 /etc/vulkan/explicit_layer.d/VkLayer_khronos_validation.json; do
  if [ -f "$candidate" ]; then HAS_VALIDATION=1; fi
done
for r in 4 12 24 40; do
  EXTRA=()
  if [ "$r" = "24" ] && [ "$HAS_VALIDATION" = "1" ]; then EXTRA+=(--validation); fi
  "$BIN" --input "$HERE/assets/wallpaper.ppm" --output "$HERE/out/blur_r${r}.ppm" \
         --radius "$r" --levels 0 --sigma 1.0 ${EXTRA[@]+"${EXTRA[@]}"}
done
"$BIN" --input "$HERE/assets/wallpaper.ppm" --overlay "$HERE/assets/overlay.ppm" \
       --overlay-opacity 0.2 --output "$HERE/out/blur_overlay.ppm" --radius 24 --levels 0 --sigma 1.0
"$BIN" --input "$HERE/assets/wallpaper.ppm" --output "$HERE/out/blur_half.ppm" \
       --radius 24 --levels 0 --sigma 1.0 --out-width 800 --out-height 500 --repeat 3
python3 "$HERE/make_preview.py"
echo
echo "previews:"
echo "  $HERE/preview_compare.png"
echo "  $HERE/preview_glass.png"
echo "  $HERE/preview.html"
