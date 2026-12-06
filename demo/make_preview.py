#!/usr/bin/env python3
"""Build comparison / glass previews and a self-contained before/after HTML."""
from pathlib import Path
import base64, io
from PIL import Image, ImageDraw, ImageFilter, ImageFont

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


def open_rgb(name):
    return Image.open(ROOT / name).convert("RGB")


def label_bar(width, text, sub=""):
    bar = Image.new("RGB", (width, 44), (10, 12, 22))
    d = ImageDraw.Draw(bar)
    d.text((16, 8), text, font=font(20, "Bold"), fill=(235, 242, 255))
    if sub:
        tw = d.textlength(text, font=font(20, "Bold"))
        d.text((16 + tw + 14, 12), sub, font=font(15), fill=(130, 150, 180))
    return bar


# ---- comparison grid ---------------------------------------------------------
original = open_rgb("assets/wallpaper.ppm")
radii = [(4, "blur_r4.ppm"), (12, "blur_r12.ppm"), (24, "blur_r24.ppm"), (40, "blur_r40.ppm")]
cell_w, cell_h = 760, 475
grid = Image.new("RGB", (cell_w * 2 + 60, 110 + (cell_h + 44 + 20) * 2 + 80), (7, 9, 16))
d = ImageDraw.Draw(grid)
d.text((30, 22), "LiquidBlur — Vulkan 1.1 compute blur", font=font(38, "Bold"), fill=(240, 246, 255))
d.text((30, 70), "mip pyramid + separable Gaussian · full chain · sigma 1.0",
       font=font(18), fill=(140, 165, 195))

items = [("original", original, "input")] + [(f"radius {r}", open_rgb(f"out/{name}").resize((cell_w, cell_h), Image.LANCZOS), f"out/{name}") for r, name in radii]
# reorder: original, r4, r24, r40
items = [items[0], items[1], items[3], items[4]]
for idx, (title, image, sub) in enumerate(items):
    col = idx % 2
    row = idx // 2
    x = 30 + col * (cell_w + 30)
    y = 110 + row * (cell_h + 44 + 20)
    grid.paste(image.resize((cell_w, cell_h), Image.LANCZOS), (x, y))
    grid.paste(label_bar(cell_w, title, sub), (x, y + cell_h))
    d.rectangle([x - 1, y - 1, x + cell_w, y + cell_h], outline=(60, 80, 110), width=1)
d.text((30, grid.height - 38), "LiquidBlurSDK 0.3.0 · Vulkan 1.1-only · validation: 0 errors / 0 warnings",
       font=font(16, "Semibold"), fill=(110, 130, 160))
grid.save(ROOT / "preview_compare.png")
print("wrote demo/preview_compare.png")

# ---- glass card example ------------------------------------------------------
bg = open_rgb("out/blur_r40.ppm")
canvas = bg.convert("RGBA")
card = Image.new("RGBA", canvas.size, (0, 0, 0, 0))
cd = ImageDraw.Draw(card)
box = (430, 245, 1170, 760)
radius = 46
# shadow
shadow = Image.new("RGBA", canvas.size, (0, 0, 0, 0))
sd = ImageDraw.Draw(shadow)
sd.rounded_rectangle([box[0] + 6, box[1] + 18, box[2] + 6, box[3] + 22], radius=radius, fill=(0, 0, 0, 130))
shadow = shadow.filter(ImageFilter.GaussianBlur(38))
canvas = Image.alpha_composite(canvas, shadow)
# glass body
cd.rounded_rectangle(box, radius=radius, fill=(255, 255, 255, 30), outline=(255, 255, 255, 135), width=2)
# inner top highlight
cd.rounded_rectangle([box[0] + 3, box[1] + 3, box[2] - 3, box[1] + 96], radius=radius - 2,
                     fill=(255, 255, 255, 12))
cd.line([(box[0] + 40, box[1] + 10), (box[2] - 40, box[1] + 10)], fill=(255, 255, 255, 120), width=2)
canvas = Image.alpha_composite(canvas, card)

d = ImageDraw.Draw(canvas)
d.text((490, 300), "Liquid Glass", font=font(62, "Black"), fill=(248, 251, 255))
d.text((494, 382), "VULKAN 1.1  ·  MIP-PYRAMID BLUR", font=font(20, "Semibold"), fill=(150, 210, 240))
d.line([(492, 430), (1110, 430)], fill=(255, 255, 255, 70), width=1)

rows = [("Backdrop blur", "40 px"), ("Pyramid levels", "full"), ("Gaussian sigma", "1.0"),
        ("Output", "GENERAL layout · RGBA8")]
for i, (k, v) in enumerate(rows):
    y = 466 + i * 56
    d.text((492, y), k, font=font(23, "Medium"), fill=(225, 235, 250))
    vf = font(23, "Bold")
    tw = d.textlength(v, font=vf)
    d.text((1110 - tw, y), v, font=vf, fill=(150, 220, 255))
    d.line([(492, y + 42), (1110, y + 42)], fill=(255, 255, 255, 38), width=1)

d.text((492, 708), "blurred backdrop: SDK output  ·  card + text: app-side layer",
       font=font(16), fill=(160, 175, 200))

# corner sparkle
for cx, cy, r in [(1088, 302, 4), (1104, 318, 3), (1072, 322, 2)]:
    d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=(180, 245, 255, 220))

canvas.convert("RGB").save(ROOT / "preview_glass.png")
print("wrote demo/preview_glass.png")

# ---- self-contained HTML slider ---------------------------------------------
def data_uri(image):
    # Lossless PNG: JPEG mosquito noise on smooth gradients reads as "dust"
    # and makes people blame the blur kernel.
    buf = io.BytesIO()
    image.convert("RGB").save(buf, "PNG", optimize=True)
    return "data:image/png;base64," + base64.b64encode(buf.getvalue()).decode("ascii")

before = data_uri(original)
after = data_uri(open_rgb("out/blur_r24.ppm"))
glass = data_uri(Image.open(ROOT / "preview_glass.png"))

html = f"""<!doctype html>
<html lang="zh-CN">
<meta charset="utf-8">
<title>LiquidBlur — Vulkan 1.1 demo</title>
<style>
  :root {{
    --bg:#07090f; --panel:#10131d; --line:#232a3a; --text:#eef4ff; --dim:#8fa1bd; --accent:#7fd8ff;
    --split:50%;
  }}
  * {{ box-sizing:border-box; }}
  body {{ margin:0; background:var(--bg); color:var(--text);
        font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",Lato,"PingFang SC",sans-serif; }}
  .wrap {{ max-width:1180px; margin:0 auto; padding:48px 24px 72px; }}
  .eyebrow {{ color:var(--accent); letter-spacing:.18em; font-size:12px; font-weight:700; }}
  h1 {{ margin:10px 0 8px; font-size:44px; letter-spacing:-.02em; }}
  p.lead {{ color:var(--dim); max-width:760px; line-height:1.7; margin:0 0 28px; }}
  .chips {{ display:flex; gap:10px; flex-wrap:wrap; margin-bottom:32px; }}
  .chip {{ border:1px solid var(--line); color:var(--dim); padding:7px 11px; border-radius:999px; font-size:13px; }}
  .chip b {{ color:var(--text); font-weight:600; }}
  .stage {{ position:relative; border:1px solid var(--line); border-radius:18px; overflow:hidden;
           background:#000; aspect-ratio:8/5; box-shadow:0 30px 80px rgba(0,0,0,.45); }}
  .stage img {{ position:absolute; inset:0; width:100%; height:100%; object-fit:cover; display:block; user-select:none; }}
  #afterImg {{ z-index:1; }}
  #beforeImg {{ z-index:2; clip-path:inset(0 calc(100% - var(--split)) 0 0); }}
  .tag {{ position:absolute; top:16px; z-index:3; padding:6px 10px; border-radius:8px;
         background:rgba(6,9,16,.72); border:1px solid rgba(255,255,255,.14); font-size:12px;
         letter-spacing:.08em; color:#dfeaff; backdrop-filter:blur(8px); }}
  .tag.left {{ left:16px; }} .tag.right {{ right:16px; }}
  .handle {{ position:absolute; top:0; bottom:0; left:var(--split); width:2px; background:rgba(255,255,255,.85);
            z-index:4; box-shadow:0 0 24px rgba(127,216,255,.65); }}
  .handle::after {{ content:""; position:absolute; top:50%; left:50%; width:42px; height:42px;
                   transform:translate(-50%,-50%); border-radius:50%;
                   background:rgba(9,13,22,.7); border:1px solid rgba(255,255,255,.55); }}
  .handle::before {{ content:"↔"; position:absolute; top:50%; left:50%; transform:translate(-50%,-50%);
                    z-index:5; font-size:18px; color:#fff; }}
  input[type=range] {{ width:100%; margin:20px 0 8px; accent-color:var(--accent); }}
  .meta {{ display:flex; justify-content:space-between; color:var(--dim); font-size:13px; }}
  .glass {{ margin-top:44px; border:1px solid var(--line); border-radius:18px; overflow:hidden; }}
  .glass img {{ width:100%; display:block; }}
  .caption {{ color:var(--dim); font-size:13px; line-height:1.7; margin:10px 2px 0; }}
  .foot {{ margin-top:42px; color:#5d6d86; font-size:12px; border-top:1px solid var(--line); padding-top:18px; }}
</style>
<div class="wrap">
  <div class="eyebrow">LIQUIDBLURSDK 0.2.2 · VULKAN-ONLY</div>
  <h1>Vulkan 1.1 compute blur, frame by frame.</h1>
  <p class="lead">The SDK builds a mip pyramid with compute shaders, runs a separable Gaussian at the selected
  level, then reconstructs the output with 4-tap Catmull-Rom. No OpenGL ES, no CPU readback, no <code>glFinish</code>. Drag the divider to
  compare the sharp source with the radius-24 output.</p>
  <div class="chips">
    <span class="chip"><b>Vulkan 1.1</b> minimum</span>
    <span class="chip"><b>11</b> mip levels</span>
    <span class="chip"><b>1600×1000</b> RGBA8</span>
    <span class="chip"><b>0</b> validation errors</span>
  </div>

  <div class="stage" id="stage">
    <img id="afterImg" src="{after}" alt="radius 24 blur">
    <img id="beforeImg" src="{before}" alt="original">
    <span class="tag left">BEFORE · ORIGINAL</span>
    <span class="tag right">AFTER · RADIUS 24</span>
    <div class="handle"></div>
  </div>
  <input id="split" type="range" min="0" max="100" value="50" aria-label="before after split">
  <div class="meta"><span>← original</span><span>radius 24 px · sigma 1.0 · full chain</span><span>blurred →</span></div>

  <div class="glass">
    <img src="{glass}" alt="glass card example">
  </div>
  <div class="caption">Glass card example: the radius-40 SDK output is the backdrop; the card, border and text are
  ordinary app-side layers. The SDK never draws UI — it hands you a texture.</div>
  <div class="foot">LiquidBlurSDK 0.3.0 · SPIR-V 1.3 (vulkan1.1) · validation: 0 errors / 0 warnings</div>
</div>
<script>
  const stage = document.getElementById('stage');
  const range = document.getElementById('split');
  function apply() {{
    const v = Number(range.value);
    stage.style.setProperty('--split', v + '%');
  }}
  range.addEventListener('input', apply); apply();
</script>
</html>"""
(ROOT / "preview.html").write_text(html, encoding="utf-8")
print("wrote demo/preview.html")

# Also give the individual demo outputs a viewable PNG next to their PPM.
for _name in ("blur_r4", "blur_r12", "blur_r24", "blur_r40", "blur_overlay", "blur_half"):
    _src = ROOT / "out" / f"{_name}.ppm"
    if _src.exists():
        Image.open(_src).save(_src.with_suffix(".png"))
