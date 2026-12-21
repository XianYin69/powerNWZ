#include "pw.h"
#include <string.h>

/* 颜色 0xAARRGGBB。渲染 API 一律接收【逻辑坐标】，内部按 canvas.scale 放大到物理像素。
   这样 UI 代码无需关心 HiDPI，KWin 也不需要拉伸 buffer。 */
uint32_t pw_blend(uint32_t dst, uint32_t src, uint32_t alpha) {
    if (alpha >= 255) return src;
    if (alpha == 0) return dst;
    uint32_t dr = (dst >> 16) & 255, dg = (dst >> 8) & 255, db = dst & 255;
    uint32_t sr = (src >> 16) & 255, sg = (src >> 8) & 255, sb = src & 255;
    uint32_t r = dr + ((sr - dr) * alpha) / 255;
    uint32_t g = dg + ((sg - dg) * alpha) / 255;
    uint32_t b = db + ((sb - db) * alpha) / 255;
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

#define S(c) ((c)->scale > 0 ? (c)->scale : 1)

void pw_fill(pw_canvas *c, pw_rect r, uint32_t color) {
    int s = S(c);
    int x0 = r.x * s, y0 = r.y * s, x1 = (r.x + r.w) * s, y1 = (r.y + r.h) * s;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > c->w) x1 = c->w;
    if (y1 > c->h) y1 = c->h;
    if (x0 >= x1 || y0 >= y1) return;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            c->px[y * c->stride + x] = color;
}

void pw_fill_alpha(pw_canvas *c, pw_rect r, uint32_t color, uint32_t alpha) {
    int s = S(c);
    int x0 = r.x * s, y0 = r.y * s, x1 = (r.x + r.w) * s, y1 = (r.y + r.h) * s;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > c->w) x1 = c->w;
    if (y1 > c->h) y1 = c->h;
    if (x0 >= x1 || y0 >= y1) return;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            uint32_t *p = &c->px[y * c->stride + x];
            *p = pw_blend(*p, color, alpha);
        }
}

void pw_hline(pw_canvas *c, int x, int y, int len, uint32_t color) {
    pw_fill(c, (pw_rect){x, y, len, 1}, color);
}
void pw_vline(pw_canvas *c, int x, int y, int len, uint32_t color) {
    pw_fill(c, (pw_rect){x, y, 1, len}, color);
}

void pw_rect_stroke(pw_canvas *c, pw_rect r, uint32_t color, int width) {
    pw_fill(c, (pw_rect){r.x, r.y, r.w, width}, color);
    pw_fill(c, (pw_rect){r.x, r.y + r.h - width, r.w, width}, color);
    pw_fill(c, (pw_rect){r.x, r.y, width, r.h}, color);
    pw_fill(c, (pw_rect){r.x + r.w - width, r.y, width, r.h}, color);
}

void pw_roundrect(pw_canvas *c, pw_rect r, int radius, uint32_t color) {
    pw_roundrect_alpha(c, r, radius, color, 255);
}

void pw_roundrect_alpha(pw_canvas *c, pw_rect r, int radius, uint32_t color, uint32_t alpha) {
    int s = S(c);
    int x0 = r.x * s, y0 = r.y * s, w = r.w * s, h = r.h * s, rad = radius * s;
    if (rad > w / 2) rad = w / 2;
    if (rad > h / 2) rad = h / 2;
    int rr = rad * rad;
    for (int y = y0; y < y0 + h; y++) {
        for (int x = x0; x < x0 + w; x++) {
            int cx = x < x0 + rad ? x0 + rad : (x >= x0 + w - rad ? x0 + w - rad - 1 : x);
            int cy = y < y0 + rad ? y0 + rad : (y >= y0 + h - rad ? y0 + h - rad - 1 : y);
            if (x >= 0 && y >= 0 && x < c->w && y < c->h) {
                int dx = x - cx, dy = y - cy;
                if (dx * dx + dy * dy <= rr || rad == 0) {
                    uint32_t *p = &c->px[y * c->stride + x];
                    *p = pw_blend(*p, color, alpha);
                }
            }
        }
    }
}

/* 最近邻缩放 RGBA -> 画布。dst 为逻辑坐标。src 为 RGBA(stb 顺序)。 */
void pw_blit_rgba(pw_canvas *c, const uint8_t *src, int sw, int sh, pw_rect dst) {
    if (!src || sw <= 0 || sh <= 0 || dst.w <= 0 || dst.h <= 0) return;
    int s = S(c);
    int dx0 = dst.x * s, dy0 = dst.y * s, dw = dst.w * s, dh = dst.h * s;
    for (int y = 0; y < dh; y++) {
        int sy = y * sh / dh;
        if (sy >= sh) sy = sh - 1;
        for (int x = 0; x < dw; x++) {
            int sx = x * sw / dw;
            if (sx >= sw) sx = sw - 1;
            const uint8_t *p = src + (sy * sw + sx) * 4;
            uint8_t a = p[3];
            if (a == 0) continue;
            int px = dx0 + x, py = dy0 + y;
            if (px < 0 || py < 0 || px >= c->w || py >= c->h) continue;
            uint32_t col = 0xFF000000u | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
            uint32_t *d = &c->px[py * c->stride + px];
            *d = pw_blend(*d, col, a);
        }
    }
}
