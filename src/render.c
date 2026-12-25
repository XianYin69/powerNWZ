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
    if (w <= 0 || h <= 0) return;
    if (rad > w / 2) rad = w / 2;
    if (rad > h / 2) rad = h / 2;
    if (rad < 0) rad = 0;

    /* 快速路径：直角 + 不透明，等价于 pw_fill */
    if (rad == 0 && alpha >= 255) { pw_fill(c, r, color); return; }
    if (rad == 0) { pw_fill_alpha(c, r, color, alpha); return; }

    /* 同一行内绘制 [a0,a1) 区间，越界自动裁到画布 */
    #define ROW_SPAN(yy, a0, a1) do { \
        int _y = (yy); \
        if (_y >= 0 && _y < c->h) { \
            int _a0 = (a0) < 0 ? 0 : (a0); \
            int _a1 = (a1) > c->w ? c->w : (a1); \
            uint32_t *_row = &c->px[_y * c->stride]; \
            if (alpha >= 255) { for (int _x = _a0; _x < _a1; _x++) _row[_x] = color; } \
            else { for (int _x = _a0; _x < _a1; _x++) _row[_x] = pw_blend(_row[_x], color, alpha); } \
        } \
    } while (0)

    /* 1) 中间直边区域：整块矩形，无需逐像素判断圆角 */
    if (y0 + rad < y0 + h - rad) {
        for (int y = y0 + rad; y < y0 + h - rad; y++)
            ROW_SPAN(y, x0, x0 + w);
    }

    /* 2) 上下各 rad 行：每行只算左右两段弧，中间是直边 */
    int rr = rad * rad;
    for (int i = 0; i < rad; i++) {
        int dy = rad - i;          /* 圆心到该行的纵向距离 */
        int dx2 = rr - dy * dy;
        if (dx2 < 0) continue;
        int dx = 0;
        while ((dx + 1) * (dx + 1) <= dx2) dx++;   /* 该行的弧内半宽 */
        int left_end  = x0 + rad - dx;             /* 左侧弧结束位置 */
        int right_beg = x0 + w - rad + dx;         /* 右侧弧起始位置 */
        int top_y = y0 + i;
        int bot_y = y0 + h - 1 - i;
        /* 顶部行：左弧 + 中段 + 右弧 合并为三段（中段与弧段相邻，可直接连成一段由弧宽界定） */
        ROW_SPAN(top_y, left_end, right_beg);
        ROW_SPAN(bot_y, left_end, right_beg);
    }
    #undef ROW_SPAN
}

/* 从源图裁一块 (sx,sy,ss×ss) 等比缩放到 dst（逻辑坐标），并按圆角 6 裁掉四角。
   用于列表封面缩略图，避免非方图被拉扁。 */
void pw_blit_rgba_crop(pw_canvas *c, const uint8_t *src, int sw, int sh,
                       int sx, int sy, int ss, pw_rect dst) {
    if (!src || sw <= 0 || sh <= 0 || ss <= 0 || dst.w <= 0 || dst.h <= 0) return;
    if (sx < 0) sx = 0;
    if (sy < 0) sy = 0;
    if (sx + ss > sw) ss = sw - sx;
    if (sy + ss > sh) ss = sh - sy;
    if (ss <= 0) return;
    int s = S(c);
    int dx0 = dst.x * s, dy0 = dst.y * s, dw = dst.w * s, dh = dst.h * s;
    int rad = 6 * s;
    int rr = rad * rad;
    for (int y = 0; y < dh; y++) {
        int syy = sy + y * ss / dh;
        if (syy >= sh) syy = sh - 1;
        for (int x = 0; x < dw; x++) {
            /* 圆角裁剪 */
            int cxv = x < rad ? rad : (x >= dw - rad ? dw - rad - 1 : x);
            int cyv = y < rad ? rad : (y >= dh - rad ? dh - rad - 1 : y);
            if (rad > 0) {
                int ddx = x - cxv, ddy = y - cyv;
                if (ddx * ddx + ddy * ddy > rr) continue;
            }
            int sxx = sx + x * ss / dw;
            if (sxx >= sw) sxx = sw - 1;
            const uint8_t *p = src + (syy * sw + sxx) * 4;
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
