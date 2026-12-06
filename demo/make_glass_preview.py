#!/usr/bin/env python3
"""Compose an app-layer label over the GPU glass output for documentation.

The glass panel itself is produced by the Vulkan plugin; this script only draws
the title and parameter rows, exactly like an Android app would draw its text
layer on top. It is not part of the GPU path.
"""
import argparse
import pathlib

from PIL import Image, ImageDraw, ImageFilter, ImageFont


def font(path: str, size: int) -> ImageFont.FreeTypeFont:
    try:
        return ImageFont.truetype(path, size)
    except OSError:
        return ImageFont.load_default()


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--input", default="demo/out/glass_r40.png")
    parser.add_argument("--output", default="demo/preview_glass_vk.png")
    parser.add_argument("--radius", default="40 px")
    parser.add_argument("--panel", default="380,260,840,480")
    args = parser.parse_args()

    base = Image.open(args.input).convert("RGBA")
    width, height = base.size
    x, y, w, h = (int(v) for v in args.panel.split(","))
    layer = Image.new("RGBA", base.size, (0, 0, 0, 0))
    draw = ImageDraw.Draw(layer)

    bold = font("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", 58)
    regular = font("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", 16)
    mono = font("/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf", 17)
    small = font("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", 13)

    left = x + 50
    right = x + w - 60
    top = y + 58
    draw.text((left, top), "Liquid Glass", font=bold, fill=(245, 250, 255, 255))
    draw.text((left + 2, top + 74),
              "ON VULCAN  ·  VULKAN 1.1  ·  COMPUTE GLASS",
              font=regular, fill=(170, 205, 235, 235))
    draw.line([(left, top + 112), (right, top + 112)], fill=(255, 255, 255, 90), width=1)

    rows = [("Backdrop blur", args.radius), ("Pyramid levels", "full"),
            ("Gaussian sigma", "1.0"), ("Glass dispersion", "1.0")]
    row_y = top + 138
    for key, value in rows:
        draw.text((left, row_y), key, font=mono, fill=(210, 225, 245, 235))
        draw.text((right, row_y), value, font=mono, fill=(125, 235, 213, 255), anchor="ra")
        draw.line([(left, row_y + 27), (right, row_y + 27)], fill=(255, 255, 255, 35), width=1)
        row_y += 43

    draw.text((left, y + h - 98), "GPU composited by LiquidGlassOnVulkan",
              font=small, fill=(175, 200, 225, 220))
    draw.text((left, y + h - 76), "blur: LiquidBlurSDK 0.3.0  ·  glass: compute shader",
              font=small, fill=(150, 175, 205, 200))
    draw.ellipse([right - 8, y + h - 94, right + 4, y + h - 82], fill=(120, 235, 210, 255))

    # Soften the text layer a little so it reads as UI over glass, not print.
    layer = layer.filter(ImageFilter.GaussianBlur(0.35))
    result = Image.alpha_composite(base, layer).convert("RGB")
    pathlib.Path(args.output).parent.mkdir(parents=True, exist_ok=True)
    result.save(args.output)
    print(f"wrote {args.output} ({width}x{height})")


if __name__ == "__main__":
    main()
