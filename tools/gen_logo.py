#!/usr/bin/env python3
"""把 assets/logo.png（实际是 SVG 源）渲染成 src/logo_data.h 内嵌 C 数组。

用法：python3 tools/gen_logo.py [logo 源文件]
logo 严格按原图直出：不裁边、不改色、不做主题重映射；运行时只按 alpha 合成。
"""
import io, os, sys
import cairosvg
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, ".."))
SRC = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "assets", "logo.png")
OUT = os.path.join(ROOT, "src", "logo_data.h")
BOX = 128        # 渲染尺寸（顶栏按 60pt 绘制，HiDPI 2x = 120，留一点余量）

def load_svg_bytes(path):
    with open(path, "rb") as f:
        head = f.read(64)
    return path   # cairosvg 按内容判断，扩展名不影响

png = cairosvg.svg2png(url=SRC, output_width=BOX * 2, output_height=BOX * 2,
                       background_color=None)
# 严格按原图渲染：不裁边、不拉伸、不改色。用户给什么，界面里就是什么。
im = Image.open(io.BytesIO(png)).convert("RGBA")
im = im.resize((BOX, BOX), Image.LANCZOS)
b = io.BytesIO()
im.save(b, format="PNG", optimize=True)
data = b.getvalue()

lines = []
for i in range(0, len(data), 16):
    lines.append("  " + ",".join(str(x) for x in data[i:i+16]) + ",")
code = ("/* 自动生成：assets/logo.png（SVG 源）渲染成 %dpx PNG 内嵌。\n"
        "   重新生成：python3 tools/gen_logo.py */\n"
        "static const unsigned char ic_logo[] = {\n%s\n};\n") % (BOX, "\n".join(lines))
with open(OUT, "w", encoding="utf-8") as f:
    f.write(code)
print("已写入 %s（%d 字节 PNG）" % (os.path.normpath(OUT), len(data)))
