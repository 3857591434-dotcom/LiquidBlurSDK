#!/usr/bin/env python3
"""Generate the demo wallpaper and write it as binary PPM (P6)."""
from pathlib import Path
import math
from PIL import Image, ImageDraw, ImageFilter, ImageFont

W, H = 1600, 1000
ROOT = Path(__file__).resolve().parent
FONT_DIRS = ["/usr/share/fonts/truetype/lato", "/usr/share/fonts/truetype/dejavu"]


def font(size, weight="Regular"):
    names = [f"Lato-{weight}.ttf", "DejaVuSans-Bold.ttf" if weight == "Bold" else "DejaVuSans.ttf"]
    for directory in FONT_DIRS:
        for name in names:
            path = Path(directory) / name
            if path.exists():
                return ImageFont.truetype(str(path), size)
    return ImageFont.load_default()


def vertical_gradient(w, h, top, bottom):
    img = Image.new("RGB", (w, h))
    d = ImageDraw.Draw(img)
    for y in range(h):
        t = y / max(1, h - 1)
        # ease-in-out for a softer falloff
        t = t * t * (3 - 2 * t)
        c = tuple(int(top[i] + (bottom[i] - top[i]) * t) for i in range(3))
        d.line([(0, y), (w, y)], fill=c)
    return img


def add_glow(base, center, radius, color, strength=0.55, blur=110):
    layer = Image.new("RGBA", base.size, (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)
    cx, cy = center
    d.ellipse([cx - radius, cy - radius, cx + radius, cy + radius], fill=color + (255,))
    layer = layer.filter(ImageFilter.GaussianBlur(blur))
    px = layer.load()
    # multiply alpha by strength
    for y in range(layer.height):
        for x in range(layer.width):
            r, g, b, a = px[x, y]
            px[x, y] = (r, g, b, int(a * strength))
    return Image.alpha_composite(base.convert("RGBA"), layer).convert("RGB")


base = vertical_gradient(W, H, (9, 12, 26), (38, 20, 56))
base = add_glow(base, (330, 300), 300, (40, 210, 255), 0.62, 130)
base = add_glow(base, (1270, 240), 330, (255, 70, 190), 0.55, 150)
base = add_glow(base, (1080, 820), 280, (255, 170, 60), 0.50, 140)
base = add_glow(base, (620, 760), 240, (100, 120, 255), 0.45, 120)

# Fine grid, gives the blur something high-frequency to erase.
grid = Image.new("RGBA", (W, H), (0, 0, 0, 0))
gd = ImageDraw.Draw(grid)
for x in range(0, W, 24):
    gd.line([(x, 0), (x, H)], fill=(255, 255, 255, 14), width=1)
for y in range(0, H, 24):
    gd.line([(0, y), (W, y)], fill=(255, 255, 255, 14), width=1)
base = Image.alpha_composite(base.convert("RGBA"), grid).convert("RGB")

# Soft vignette so the top-left title stays readable.
vig = Image.new("L", (W, H), 0)
vd = ImageDraw.Draw(vig)
vd.ellipse([-W * 0.25, -H * 0.35, W * 1.05, H * 1.15], fill=255)
vig = vig.filter(ImageFilter.GaussianBlur(160))
black = Image.new("RGB", (W, H), (3, 5, 12))
base = Image.composite(base, black, vig)

draw = ImageDraw.Draw(base)

# Title block.
draw.rounded_rectangle([70, 60, 96, 96], radius=13, fill=(120, 220, 255))
draw.text((116, 52), "LiquidBlur", font=font(64, "Black"), fill=(240, 246, 255))
draw.text((120, 130), "VULKAN 1.1  ·  COMPUTE-ONLY  ·  MIP PYRAMID",
          font=font(24, "Semibold"), fill=(150, 205, 235))
draw.text((120, 166), "No OpenGL ES. No CPU readback. No glFinish.",
          font=font(22, "Regular"), fill=(170, 180, 205))

# A faux translucent settings panel with crisp details.
panel = Image.new("RGBA", (W, H), (0, 0, 0, 0))
pd = ImageDraw.Draw(panel)
px0, py0, px1, py1 = 860, 300, 1500, 790
pd.rounded_rectangle([px0, py0, px1, py1], radius=42, fill=(255, 255, 255, 26),
                     outline=(255, 255, 255, 110), width=2)
pd.rounded_rectangle([px0 + 14, py0 + 14, px1 - 14, py1 - 14], radius=32,
                     outline=(255, 255, 255, 34), width=1)
pd.text((px0 + 46, py0 + 42), "Separable Gaussian", font=font(34, "Bold"), fill=(245, 248, 255))
pd.text((px0 + 46, py0 + 88), "full mip chain · sigma 1.0", font=font(20, "Regular"), fill=(170, 190, 215))
# rows with toggle pills
rows = [("Blur radius", "24 px"), ("Sigma", "1.0 σ"), ("Levels", "full"), ("Backend", "Vulkan 1.1")]
for i, (k, v) in enumerate(rows):
    y = py0 + 150 + i * 56
    pd.line([(px0 + 46, y + 44), (px1 - 46, y + 44)], fill=(255, 255, 255, 38), width=1)
    pd.text((px0 + 46, y), k, font=font(22, "Medium"), fill=(225, 232, 245))
    value_font = font(22, "Semibold")
    value_box = pd.textbbox((0, 0), v, font=value_font)
    value_width = value_box[2] - value_box[0]
    pd.text((px1 - 122 - value_width, y), v, font=value_font, fill=(150, 215, 255))
    pd.rounded_rectangle([px1 - 92, y - 4, px1 - 46, y + 30], radius=17,
                         fill=(90, 210, 255, 70), outline=(160, 235, 255, 180), width=1)
    pd.ellipse([px1 - 58, y + 2, px1 - 38, y + 22], fill=(180, 245, 255, 230))

# fine print at the bottom of the panel
pd.text((px0 + 46, py1 - 64), "shaders/copy.comp → downsample.comp → gaussian.comp",
        font=font(16), fill=(150, 170, 195))

base = Image.alpha_composite(base.convert("RGBA"), panel).convert("RGB")

# Small high-frequency "photo strip" to make blur differences obvious.
draw = ImageDraw.Draw(base)
strip = [("00", (250, 120, 90)), ("01", (110, 230, 170)), ("02", (120, 170, 255)),
         ("03", (250, 210, 100)), ("04", (230, 130, 230))]
for i, (label, color) in enumerate(strip):
    x = 90 + i * 128
    y = 610
    draw.rounded_rectangle([x, y, x + 108, y + 150], radius=18, fill=color)
    draw.text((x + 12, y + 12), label, font=font(18, "Bold"), fill=(20, 20, 30))
    for k in range(5):
        draw.line([(x + 14, y + 52 + k * 16), (x + 94, y + 42 + k * 16)],
                  fill=(255, 255, 255, 120), width=1)

draw.text((90, 800), "1,600 × 1,000 px · 32-bit RGBA · generated test pattern",
          font=font(22, "Regular"), fill=(180, 190, 210))
draw.text((90, 840), "Every line above should dissolve as radius grows.",
          font=font(22, "Medium"), fill=(150, 210, 240))

# Footer markers.
for i in range(24):
    x = 90 + i * 18
    draw.line([(x, 900), (x, 916 - (i % 5) * 3)], fill=(255, 255, 255, 70), width=1)
draw.text((90, 930), "LIQUIDBLUR / VULKAN 1.1 / 0.2.2",
          font=font(16, "Semibold"), fill=(120, 135, 160))

out = ROOT / "assets" / "wallpaper.ppm"
with open(out, "wb") as f:
    f.write(b"P6\n%d %d\n255\n" % (W, H))
    f.write(base.tobytes())
print(f"wrote {out} ({W}x{H})")

# A compact HUD-style overlay; PPM has no alpha, so the compositor uses opacity.
overlay = Image.new("RGB", (320, 240), (7, 11, 18))
od = ImageDraw.Draw(overlay)
od.rounded_rectangle([6, 6, 313, 233], radius=20, outline=(0, 229, 255), width=3)
od.rounded_rectangle([14, 14, 305, 225], radius=15, outline=(30, 60, 82), width=1)
od.text((28, 30), "OVERLAY", font=font(36, "Bold"), fill=(235, 247, 255))
od.text((30, 84), "VULKAN 1.1 / COMPOSITE", font=font(14), fill=(112, 196, 220))
od.line([(30, 118), (290, 118)], fill=(40, 90, 112), width=1)
for i, text in enumerate(("source + SDK pass", "one command buffer", "output · GENERAL/RGBA8")):
    od.text((30, 132 + i * 24), text, font=font(13), fill=(160, 190, 210))
od.text((30, 208), "LIQUIDBLUR", font=font(11, "Semibold"), fill=(90, 120, 145))
out = ROOT / "assets" / "overlay.ppm"
with open(out, "wb") as f:
    f.write(b"P6\n%d %d\n255\n" % (320, 240))
    f.write(overlay.tobytes())
print(f"wrote {out} (320x240)")
