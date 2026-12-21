#include "pw.h"
#include <string.h>

/* 颜色为 0xAARRGGBB，画布为 0xAARRGGBB（KDE wl_shm 常用 ARG8888，实际写小端 -> BGRA 布局由 wl.c 转换） */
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

void pw_fill(pw_canvas *c, pw_rect r, uint32_t color) {
    int x0 = r.x < 0 ? 0 : r.x, y0 = r.y < 0 ? 0 : r.y;
    int x1 = r.x + r.w > c->w ? c->w : r.x + r.w;
    int y1 = r.y + r.h > c->h ? c->h : r.y + r.h;
    if (x0 >= x1 || y0 >= y1) return;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            c->px[y * c->stride + x] = color;
}

void pw_fill_alpha(pw_canvas *c, pw_rect r, uint32_t color, uint32_t alpha) {
    int x0 = r.x < 0 ? 0 : r.x, y0 = r.y < 0 ? 0 : r.y;
    int x1 = r.x + r.w > c->w ? c->w : r.x + r.w;
    int y1 = r.y + r.h > c->h ? c->h : r.y + r.h;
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
    if (radius > r.w / 2) radius = r.w / 2;
    if (radius > r.h / 2) radius = r.h / 2;
    int rr = radius * radius;
    for (int y = r.y; y < r.y + r.h; y++) {
        for (int x = r.x; x < r.x + r.w; x++) {
            int cx = x < r.x + radius ? r.x + radius : (x >= r.x + r.w - radius ? r.x + r.w - radius - 1 : x);
            int cy = y < r.y + radius ? r.y + radius : (y >= r.y + r.h - radius ? r.y + r.h - radius - 1 : y);
            if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) {
                int dx = x - cx, dy = y - cy;
                if (dx * dx + dy * dy <= rr || radius == 0) {
                    uint32_t *p = &c->px[y * c->stride + x];
                    *p = pw_blend(*p, color, alpha);
                }
            }
        }
    }
}

/* 最近邻缩放 RGBA -> 画布。src 为 RGBA（R 低字节? 这里按 stb 输出 RGBA 顺序） */
void pw_blit_rgba(pw_canvas *c, const uint8_t *src, int sw, int sh, pw_rect dst) {
    if (!src || sw <= 0 || sh <= 0 || dst.w <= 0 || dst.h <= 0) return;
    for (int y = 0; y < dst.h; y++) {
        int sy = y * sh / dst.h;
        if (sy >= sh) sy = sh - 1;
        for (int x = 0; x < dst.w; x++) {
            int sx = x * sw / dst.w;
            if (sx >= sw) sx = sw - 1;
            const uint8_t *s = src + (sy * sw + sx) * 4;
            uint8_t a = s[3];
            if (a == 0) continue;
            int dx = dst.x + x, dy = dst.y + y;
            if (dx < 0 || dy < 0 || dx >= c->w || dy >= c->h) continue;
            uint32_t col = 0xFF000000u | ((uint32_t)s[0] << 16) | ((uint32_t)s[1] << 8) | s[2];
            uint32_t *p = &c->px[dy * c->stride + dx];
            *p = pw_blend(*p, col, a);
        }
    }
}
