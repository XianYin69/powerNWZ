/* 应用 logo（assets/logo.png，实为 SVG 源，渲染成 128px PNG 内嵌，见 .pdsh/tmp/gen_logo.py）。
 *
 * 严格按原图 RGB + alpha 直出，不做任何颜色/亮度变换：
 * 用户给的 logo 是什么样，顶栏里就还是什么样。
 * 注意 pw_blend() 在 alpha>=255 时直接 return src，所以拼色必须带 0xFF alpha，
 * 否则实心像素会变成全透明。 */
#include <stddef.h>
#include <math.h>
#include <stdlib.h>

#include "pw.h"

extern unsigned char *stbi_load_from_memory(const unsigned char *buffer, int len,
                                            int *x, int *y, int *channels_in_file,
                                            int desired_channels);
extern void stbi_image_free(void *retval_from_stbi_load);

#include "logo_data.h"

static uint8_t *g_logo_px;   /* RGBA，原色 */
static int g_logo_w, g_logo_h;

void pw_logo_init(void) {
    if (g_logo_px) return;
    int w = 0, h = 0, n = 0;
    unsigned char *img = stbi_load_from_memory(ic_logo, (int)sizeof(ic_logo), &w, &h, &n, 4);
    if (!img || w <= 0 || h <= 0) { if (img) stbi_image_free(img); return; }
    g_logo_px = img;
    g_logo_w = w;
    g_logo_h = h;
}

void pw_logo_free(void) {
    if (g_logo_px) { stbi_image_free(g_logo_px); g_logo_px = NULL; }
    g_logo_w = g_logo_h = 0;
}

void pw_draw_logo(pw_canvas *c, pw_rect dst) {
    if (!g_logo_px || g_logo_w <= 0 || g_logo_h <= 0) return;
    int s = c->scale > 0 ? c->scale : 1;
    int dx0 = dst.x * s, dy0 = dst.y * s, dw = dst.w * s, dh = dst.h * s;
    for (int y = 0; y < dh; y++) {
        float fy = ((float)y + 0.5f) * g_logo_h / dh - 0.5f;
        int y0 = (int)floorf(fy); float ty = fy - y0;
        int y1 = y0 + 1;
        if (y0 < 0) y0 = 0;
        if (y0 >= g_logo_h) y0 = g_logo_h - 1;
        if (y1 < 0) y1 = 0;
        if (y1 >= g_logo_h) y1 = g_logo_h - 1;
        int py = dy0 + y;
        if (py < 0 || py >= c->h) continue;
        uint32_t *row = &c->px[py * c->stride];
        for (int x = 0; x < dw; x++) {
            float fx = ((float)x + 0.5f) * g_logo_w / dw - 0.5f;
            int x0 = (int)floorf(fx); float tx = fx - x0;
            int x1 = x0 + 1;
            if (x0 < 0) x0 = 0;
            if (x0 >= g_logo_w) x0 = g_logo_w - 1;
            if (x1 < 0) x1 = 0;
            if (x1 >= g_logo_w) x1 = g_logo_w - 1;
            const uint8_t *p00 = g_logo_px + (y0 * g_logo_w + x0) * 4;
            const uint8_t *p10 = g_logo_px + (y0 * g_logo_w + x1) * 4;
            const uint8_t *p01 = g_logo_px + (y1 * g_logo_w + x0) * 4;
            const uint8_t *p11 = g_logo_px + (y1 * g_logo_w + x1) * 4;
            float a = ((p00[3] * (1 - tx) + p10[3] * tx) * (1 - ty)
                     + (p01[3] * (1 - tx) + p11[3] * tx) * ty) / 255.0f;
            if (a < 0.004f) continue;
            float r = (p00[0] * (1 - tx) + p10[0] * tx) * (1 - ty)
                    + (p01[0] * (1 - tx) + p11[0] * tx) * ty;
            float g = (p00[1] * (1 - tx) + p10[1] * tx) * (1 - ty)
                    + (p01[1] * (1 - tx) + p11[1] * tx) * ty;
            float b = (p00[2] * (1 - tx) + p10[2] * tx) * (1 - ty)
                    + (p01[2] * (1 - tx) + p11[2] * tx) * ty;
            uint32_t col = 0xFF000000u
                         | ((uint32_t)(r + 0.5f) << 16)
                         | ((uint32_t)(g + 0.5f) << 8)
                         | (uint32_t)(b + 0.5f);
            int px = dx0 + x;
            if (px < 0 || px >= c->w) continue;
            row[px] = pw_blend(row[px], col, (uint32_t)(a * 255.0f + 0.5f));
        }
    }
}
