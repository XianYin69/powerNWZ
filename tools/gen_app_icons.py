#!/usr/bin/env python3
"""把 assets/logo.png（SVG 源）渲染成各尺寸应用图标。

输出：
  assets/app-icon/<size>.png                     仓库内留档
  ~/.local/share/icons/hicolor/<size>x<size>/apps/powernwz.png   系统图标主题

严格按原图直出：不加底、不改色、不裁边。
"""
import io, os, sys
import cairosvg
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, ".."))
SRC = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "assets", "logo.png")
SIZES = [16, 24, 32, 48, 64, 128, 256, 512]
REPO_DIR = os.path.join(ROOT, "assets", "app-icon")
HOME = os.path.expanduser("~")

os.makedirs(REPO_DIR, exist_ok=True)
for s in SIZES:
    png = cairosvg.svg2png(url=SRC, output_width=s, output_height=s, background_color=None)
    im = Image.open(io.BytesIO(png)).convert("RGBA")
    im.save(os.path.join(REPO_DIR, "%d.png" % s), format="PNG", optimize=True)
    d = os.path.join(HOME, ".local/share/icons/hicolor/%dx%d/apps" % (s, s))
    os.makedirs(d, exist_ok=True)
    im.save(os.path.join(d, "powernwz.png"), format="PNG", optimize=True)
    print("%4d ok" % s)
print("done")
