#!/usr/bin/env bash
# Reproduce the 0.3.0 glass demo outputs. Run from the SDK root.
set -euo pipefail
BUILD="${1:-build-linux-glass}"
OUT="demo/out"
mkdir -p "$OUT"
"$BUILD/demo/liquidblur_demo" \
  --input demo/assets/wallpaper.ppm \
  --output "$OUT/glass_r40.ppm" \
  --radius 40 --glass --validation
python3 - "$OUT/glass_r40.ppm" "$OUT/glass_r40.png" <<'PY'
import sys
from PIL import Image
src, dst = sys.argv[1], sys.argv[2]
Image.open(src).save(dst)
print("wrote", dst)
PY
python3 demo/make_glass_preview.py --input "$OUT/glass_r40.png" --output demo/preview_glass_vk.png --radius '40 px'
