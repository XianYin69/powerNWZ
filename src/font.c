#include "pw.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include <fontconfig/fontconfig.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define NPATHS 6
/* 全局字号放大系数：用户偏好更大更粗的现代无衬线 */
#define FONT_SCALE 1.14f
static int fsize(int size) { int v = (int)(size * FONT_SCALE + 0.5f); return v < 1 ? 1 : v; }
struct pw_font {
    FT_Library lib;
    FcConfig *fc;
    char *paths[NPATHS];      /* 0: sans, 1: sans:lang=zh, 2-5: 备用 */
    int npaths;
    FT_Face faces[NPATHS];    /* 缓存的 face（按当前字号，字号变化时重建） */
    int face_size;
};

static char *fc_match_path(FcConfig *fc, const char *pattern) {
    FcPattern *p = FcNameParse((const FcChar8 *)pattern);
    if (!p) return NULL;
    FcConfigSubstitute(fc, p, FcMatchPattern);
    FcDefaultSubstitute(p);
    FcResult res;
    FcPattern *m = FcFontMatch(fc, p, &res);
    FcPatternDestroy(p);
    if (!m) return NULL;
    FcChar8 *file = NULL;
    FcPatternGetString(m, FC_FILE, 0, &file);
    char *out = file ? pw_strdup((const char *)file) : NULL;
    FcPatternDestroy(m);
    return out;
}

pw_font *pw_font_load(void) {
    pw_font *f = calloc(1, sizeof(*f));
    if (!f) return NULL;
    if (FT_Init_FreeType(&f->lib) != 0) { free(f); return NULL; }
    f->fc = FcInitLoadConfigAndFonts();
    if (!f->fc) { FT_Done_FreeType(f->lib); free(f); return NULL; }
    /* 现代无衬线 + 加粗：西文 Inter SemiBold，中文 Noto Sans CJK SC Bold */
    const char *pats[] = {
        "Inter:style=SemiBold",
        "Inter:style=Bold",
        "Noto Sans CJK SC:style=Bold",
        "Noto Sans CJK SC:style=Medium",
        "DejaVu Sans:style=Bold",
        "sans-serif:bold"
    };
    for (size_t i = 0; i < sizeof(pats)/sizeof(pats[0]) && f->npaths < NPATHS; i++) {
        char *path = fc_match_path(f->fc, pats[i]);
        if (!path) continue;
        bool dup = false;
        for (int j = 0; j < f->npaths; j++) if (strcmp(f->paths[j], path) == 0) { dup = true; break; }
        if (dup) { free(path); continue; }
        f->paths[f->npaths++] = path;
    }
    if (f->npaths == 0) { pw_font_free(f); return NULL; }
    return f;
}

void pw_font_free(pw_font *f) {
    if (!f) return;
    for (int i = 0; i < f->npaths; i++) {
        if (f->faces[i]) FT_Done_Face(f->faces[i]);
        free(f->paths[i]);
    }
    if (f->fc) FcConfigDestroy(f->fc);
    if (f->lib) FT_Done_FreeType(f->lib);
    free(f);
}

/* 简单 UTF-8 解码 */
static uint32_t utf8_next(const char **s) {
    const unsigned char *p = (const unsigned char *)*s;
    if (!*p) { (*s)++; return 0; }
    if (*p < 0x80) { (*s)++; return *p; }
    if ((*p & 0xE0) == 0xC0) {
        uint32_t c = ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F);
        *s += 2; return c;
    }
    if ((*p & 0xF0) == 0xE0) {
        uint32_t c = ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
        *s += 3; return c;
    }
    if ((*p & 0xF8) == 0xF0) {
        uint32_t c = ((uint32_t)(p[0] & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) |
                     ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
        *s += 4; return c;
    }
    (*s)++; return 0xFFFD;
}

/* 找第一个能渲染该字形的 face，返回槽位 bitmap。
   注意：g->face 是缓存的 face，调用者【不要】 FT_Done_Face。 */
typedef struct { FT_GlyphSlot slot; } Glyph;
static bool glyph_load(pw_font *f, uint32_t cp, int size, Glyph *g) {
    if (f->face_size != size) {
        for (int i = 0; i < f->npaths; i++) if (f->faces[i]) { FT_Done_Face(f->faces[i]); f->faces[i] = NULL; }
        f->face_size = size;
    }
    for (int i = 0; i < f->npaths; i++) {
        FT_Face face = f->faces[i];
        if (!face) {
            if (FT_New_Face(f->lib, f->paths[i], 0, &face) != 0) { f->faces[i] = NULL; continue; }
            f->faces[i] = face;
        }
        FT_Set_Pixel_Sizes(face, 0, size);
        FT_UInt idx = FT_Get_Char_Index(face, cp);
        if (!idx) continue;
        if (FT_Load_Glyph(face, idx, FT_LOAD_RENDER) != 0) continue;
        g->slot = face->glyph;
        return true;
    }
    return false;
}

void pw_font_measure(pw_font *f, const char *text, int size, int *w, int *h) {
    size = fsize(size);
    int total = 0, maxh = size;
    const char *s = text;
    while (*s) {
        uint32_t cp = utf8_next(&s);
        Glyph g;
        if (glyph_load(f, cp, size, &g)) {
            total += (int)g.slot->metrics.horiAdvance / 64;
            if ((int)g.slot->bitmap.rows > maxh) maxh = (int)g.slot->bitmap.rows;
        } else {
            total += size / 2;
        }
    }
    if (w) *w = total;
    if (h) *h = maxh;
}

/* 绘制：x/y/size 均为逻辑像素，内部按 scale 放大到物理像素。
   clip 也是逻辑像素。W/H 是物理画布尺寸。 */
int pw_font_draw(pw_font *f, uint32_t *px, int stride, int W, int H,
                 pw_rect clip, int x, int y, const char *text, int size, uint32_t color) {
    /* 从 stride 推不出 scale，调用方通过 size 已放大？——改由本函数按全局 scale 处理。
       为避免 ABI 变动，用 canvas 的 scale 无法通过参数传入，这里约定：
       UI 传入的 size 已经是【物理字号】，x/y 是【物理坐标】，clip 也物理。
       缩放由 ui.c 的 draw_text 包装层完成。 */
    (void)clip;
    size = fsize(size);
    int pen = x;
    const char *s = text;
    while (*s) {
        uint32_t cp = utf8_next(&s);
        Glyph g;
        if (!glyph_load(f, cp, size, &g)) { pen += size / 2; continue; }
        FT_Bitmap *bm = &g.slot->bitmap;
        int gx = pen + g.slot->bitmap_left;
        int gy = y + size - (int)g.slot->bitmap_top;
        for (int r = 0; r < (int)bm->rows; r++) {
            int yy = gy + r;
            if (yy < 0 || yy >= H) continue;
            for (int c = 0; c < (int)bm->width; c++) {
                int xx = gx + c;
                if (xx < 0 || xx >= W) continue;
                uint8_t a = bm->buffer[r * bm->pitch + c];
                if (!a) continue;
                uint32_t *p = &px[yy * stride + xx];
                *p = pw_blend(*p, color, a);
            }
        }
        pen += (int)g.slot->metrics.horiAdvance / 64;
    }
    return pen - x;
}

void pw_font_ellipsize(pw_font *f, const char *text, int size, int maxw, char *out, size_t outsz) {
    if (!outsz) return;
    out[0] = 0;
    int tw = 0;
    pw_font_measure(f, text, size, &tw, NULL);
    if (tw <= maxw) { snprintf(out, outsz, "%s", text); return; }
    int ew = 0; pw_font_measure(f, "…", size, &ew, NULL);
    int budget = maxw - ew;
    /* 逐码点推进，按码点边界截断 */
    const char *s = text;
    size_t cut = 0;
    int w = 0;
    while (*s) {
        uint32_t cp = utf8_next(&s);
        Glyph g;
        int cw;
        if (glyph_load(f, cp, size, &g)) {
            cw = (int)g.slot->metrics.horiAdvance / 64;
        } else cw = size / 2;
        if (w + cw > budget) break;
        w += cw;
        cut = (size_t)(s - text);
    }
    size_t n = cut < outsz - 4 ? cut : outsz - 4;
    memcpy(out, text, n);
    memcpy(out + n, "…", strlen("…") + 1);
}
