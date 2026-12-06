#!/usr/bin/env bash
# Build and run the headless presentation-pass validation (no swapchain).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${OUT:-/tmp/present_test}"
mkdir -p "$OUT"
GLSLC="${LIQUIDBLUR_GLSLC:?Set LIQUIDBLUR_GLSLC to glslc (Vulkan SDK or NDK shader-tools)}"
"$GLSLC" --target-env=vulkan1.1 -O "$ROOT/android/LiquidGlassOnVulcan/app/src/main/cpp/fullscreen.vert" -o "$OUT/fullscreen.vert.spv"
"$GLSLC" --target-env=vulkan1.1 -O "$ROOT/android/LiquidGlassOnVulcan/app/src/main/cpp/fullscreen.frag" -o "$OUT/fullscreen.frag.spv"
g++ -std=c++17 -O2 -Wall "$ROOT/tools/present_test.cpp" -lvulkan -o "$OUT/present_test"
"$OUT/present_test" "$OUT/fullscreen.vert.spv" "$OUT/fullscreen.frag.spv"
