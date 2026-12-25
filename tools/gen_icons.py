#!/usr/bin/env python3
"""生成 src/icons.c：把 Phosphor 等 SVG 渲染成 PNG 后内嵌为 C 数组。

用法：python3 tools/gen_icons.py [svg 目录]
默认从 tools/icons-svg/ 读，文件名为图标槽位名（见下）。
图标是白填充/白描边 + 透明底，运行时按 alpha 着色，所以一张图可染任意颜色。
"""
import io, os, sys
import cairosvg
from PIL import Image

SIZE = 64
HERE = os.path.dirname(os.path.abspath(__file__))
SRC = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "icons-svg")
OUT = os.path.join(HERE, "..", "src", "icons.c")

# 槽位顺序必须与 pw.h 的 pw_icon_id 一致
SLOTS = [
    ("play",           "play"),
    ("pause",          "pause"),
    ("skip_back",      "skip-back"),
    ("skip_forward",   "skip-forward"),
    ("search",         "magnifying-glass"),
    ("volume_2",       "speaker-high"),
    ("settings",       "gear-six"),
    ("refresh",        "arrow-clockwise"),
    ("book",           "book-open-text"),
    ("podcast",        "microphone"),
    ("sparkle",        "sparkle"),
]

def render(path):
    png = cairosvg.svg2png(url=path, output_width=SIZE, output_height=SIZE,
                           background_color=None)
    im = Image.open(io.BytesIO(png)).convert("RGBA")
    # 统一成纯白 + alpha：着色只看 alpha，颜色无关
    px = im.load()
    w, h = im.size
    for y in range(h):
        for x in range(w):
            r, g, b, a = px[x, y]
            if a:
                px[x, y] = (255, 255, 255, a)
    b = io.BytesIO()
    im.save(b, format="PNG", optimize=True)
    return b.getvalue()

def carray(name, data):
    lines = []
    for i in range(0, len(data), 16):
        lines.append("  " + ",".join(str(x) for x in data[i:i+16]) + ",")
    return "static const unsigned char %s[] = {\n%s\n};\n" % (name, "\n".join(lines))

def main():
    arrays, externs, srcs, lens = [], [], [], []
    for slot, fname in SLOTS:
        path = os.path.join(SRC, fname + ".svg")
        if not os.path.exists(path):
            sys.exit("缺少 SVG：%s" % path)
        data = render(path)
        arrays.append(carray("ic_" + slot, data))
        externs.append("extern const unsigned char *pw_icon_%s_png; extern const size_t pw_icon_%s_len;"
                       % (slot, slot))
        srcs.append("pw_icon_%s_png" % slot)
        lens.append("pw_icon_%s_len" % slot)
        print("%-14s %s -> %d bytes" % (slot, fname, len(data)))

    body = "\n".join(arrays)
    defs = []
    for slot, _ in SLOTS:
        defs.append("const unsigned char *pw_icon_%s_png = ic_%s;\nconst size_t pw_icon_%s_len = sizeof(ic_%s);"
                    % (slot, slot, slot, slot))

    def wrap(items, per=3):
        out = []
        for i in range(0, len(items), per):
            out.append("        " + ", ".join(items[i:i+per]))
        return ",\n".join(out)

    code = '''/* 自动生成：图标由 SVG 渲染为 %(size)dpx PNG 后内嵌（见 tools/gen_icons.py）。
   图标库 Phosphor Icons (fill) https://phosphoricons.com — MIT License,
   Copyright (c) Phosphor Icons / Helena Zhang。重新生成：
       python3 tools/gen_icons.py
   图标是白色填充 + 透明底，绘制时按 alpha 上色，因此同一张图可染任意颜色。 */
#include <stddef.h>
#include <math.h>

#include "pw.h"

/* stb_image 的实现放在 audio.c（那里定义了 STB_IMAGE_IMPLEMENTATION），
   这里只能 extern 声明，否则重复符号。 */
extern unsigned char *stbi_load_from_memory(const unsigned char *buffer, int len,
                                            int *x, int *y, int *channels_in_file,
                                            int desired_channels);
extern void stbi_image_free(void *retval_from_stbi_load);

%(body)s

%(defs)s

static uint8_t *g_icon_px[PW_IC_COUNT];
static int g_icon_w[PW_IC_COUNT], g_icon_h[PW_IC_COUNT];

void pw_icons_init(void) {
    const unsigned char *src[PW_IC_COUNT] = {
%(srcs)s
    };
    const size_t len[PW_IC_COUNT] = {
%(lens)s
    };
    for (int i = 0; i < PW_IC_COUNT; i++) {
        if (g_icon_px[i] || !src[i]) continue;
        int w = 0, h = 0, n = 0;
        unsigned char *img = stbi_load_from_memory(src[i], (int)len[i], &w, &h, &n, 4);
        if (img) { g_icon_px[i] = img; g_icon_w[i] = w; g_icon_h[i] = h; }
    }
}

void pw_icons_free(void) {
    for (int i = 0; i < PW_IC_COUNT; i++) {
        if (g_icon_px[i]) { stbi_image_free(g_icon_px[i]); g_icon_px[i] = NULL; }
        g_icon_w[i] = g_icon_h[i] = 0;
    }
}

/* 双线性采样 + 按 alpha 着色绘制：图标永远是干净矢量观感，不会有手画锯齿 */
void pw_draw_icon(pw_canvas *c, pw_icon_id id, pw_rect dst, uint32_t color) {
    if (id < 0 || id >= PW_IC_COUNT) return;
    uint8_t *img = g_icon_px[id];
    int sw = g_icon_w[id], sh = g_icon_h[id];
    if (!img || sw <= 0 || sh <= 0 || dst.w <= 0 || dst.h <= 0) return;
    int s = c->scale > 0 ? c->scale : 1;
    int dx0 = dst.x * s, dy0 = dst.y * s, dw = dst.w * s, dh = dst.h * s;
    for (int y = 0; y < dh; y++) {
        /* 双线性：源坐标按比例映射 */
        float fy = ((float)y + 0.5f) * sh / dh - 0.5f;
        int y0 = (int)floorf(fy); float ty = fy - y0;
        int y1 = y0 + 1;
        if (y0 < 0) y0 = 0; if (y0 >= sh) y0 = sh - 1;
        if (y1 < 0) y1 = 0; if (y1 >= sh) y1 = sh - 1;
        int py = dy0 + y;
        if (py < 0 || py >= c->h) continue;
        uint32_t *row = &c->px[py * c->stride];
        for (int x = 0; x < dw; x++) {
            float fx = ((float)x + 0.5f) * sw / dw - 0.5f;
            int x0 = (int)floorf(fx); float tx = fx - x0;
            int x1 = x0 + 1;
            if (x0 < 0) x0 = 0; if (x0 >= sw) x0 = sw - 1;
            if (x1 < 0) x1 = 0; if (x1 >= sw) x1 = sw - 1;
            const uint8_t *p00 = img + (y0 * sw + x0) * 4;
            const uint8_t *p10 = img + (y0 * sw + x1) * 4;
            const uint8_t *p01 = img + (y1 * sw + x0) * 4;
            const uint8_t *p11 = img + (y1 * sw + x1) * 4;
            float a00 = p00[3], a10 = p10[3], a01 = p01[3], a11 = p11[3];
            float a = (a00 * (1 - tx) + a10 * tx) * (1 - ty) + (a01 * (1 - tx) + a11 * tx) * ty;
            if (a < 1.0f) continue;
            int px = dx0 + x;
            if (px < 0 || px >= c->w) continue;
            row[px] = pw_blend(row[px], color, (uint32_t)(a + 0.5f));
        }
    }
}
''' % {'size': SIZE, 'body': body, 'defs': "\n".join(defs),
       'srcs': wrap(srcs), 'lens': wrap(lens)}

    with open(OUT, "w", encoding="utf-8") as f:
        f.write(code)
    print("已写入", os.path.normpath(OUT))

if __name__ == "__main__":
    main()
