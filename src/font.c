#include "pw.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include <fontconfig/fontconfig.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define NPATHS 6
/* 字号放大系数：只对 <=13px 的小字轻微放大，大标题保持原比例，避免整体发虚 */
static int fsize(int size) { int v = (int)(size * 1.06f + 0.5f); return v < 1 ? 1 : v; }

/* ---------------- 字形位图缓存 ----------------
   原来每帧对每个字符都跑一遍 FT_Set_Pixel_Sizes + FT_Load_Glyph + 位图展开，
   实测整帧 24ms 主要在文字上。这里按 (码点,字号,字重) 缓存已渲染的 alpha 位图，
   命中后只做一次 alpha 混合，不再进 FreeType。 */
typedef struct GlyphEnt {
    uint32_t cp;
    int size, weight;
    int w, h;          /* 位图尺寸 */
    int left, top;     /* 相对基线的偏移 */
    int advance;       /* 前进宽度 */
    uint8_t *bm;       /* alpha 位图，w*h，可能为 NULL（空白字形） */
    struct GlyphEnt *next;
} GlyphEnt;

#define GLYPH_BUCKETS 4096
static GlyphEnt *g_glyphs[GLYPH_BUCKETS];
static int g_glyph_count = 0;
#define GLYPH_CACHE_MAX 20000   /* 上限保护，超了直接清空重建 */

struct pw_font {
    FT_Library lib;
    FcConfig *fc;
    char *paths[NPATHS];      /* 0: sans, 1: sans:lang=zh, 2-5: 备用 */
    int npaths;
    char *paths_w[NPATHS];    /* 加粗字面（同上顺序） */
    int npaths_w;
    FT_Face faces[NPATHS];    /* 缓存：当前 (size,weight) 组合 */
    int face_size;
    int face_weight;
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

/* 按顺序把 pattern 匹配到的字体路径去重后填入 out[]，返回条数 */
static int fc_collect(pw_font *f, char **out, int cap, const char *const *pats, size_t npats) {
    int n = 0;
    for (size_t i = 0; i < npats && n < cap; i++) {
        char *path = fc_match_path(f->fc, pats[i]);
        if (!path) continue;
        bool dup = false;
        for (int j = 0; j < n; j++) if (strcmp(out[j], path) == 0) { dup = true; break; }
        if (dup) { free(path); continue; }
        out[n++] = path;
    }
    return n;
}

static void glyph_cache_clear(void) {
    for (int i = 0; i < GLYPH_BUCKETS; i++) {
        GlyphEnt *e = g_glyphs[i];
        while (e) {
            GlyphEnt *n = e->next;
            free(e->bm);
            free(e);
            e = n;
        }
        g_glyphs[i] = NULL;
    }
    g_glyph_count = 0;
}

pw_font *pw_font_load(void) {
    pw_font *f = calloc(1, sizeof(*f));
    if (!f) return NULL;
    if (FT_Init_FreeType(&f->lib) != 0) { free(f); return NULL; }
    f->fc = FcInitLoadConfigAndFonts();
    if (!f->fc) { FT_Done_FreeType(f->lib); free(f); return NULL; }
    /* 常规字重：西文 Inter Regular，中文 Noto Sans CJK SC Regular —— 小字清晰 */
    static const char *const pats_reg[] = {
        "Inter:style=Regular",
        "Noto Sans CJK SC:style=Regular",
        "Noto Sans CJK SC:style=Demilight",
        "DejaVu Sans:style=Book",
        "sans-serif"
    };
    f->npaths = fc_collect(f, f->paths, NPATHS, pats_reg,
                           sizeof(pats_reg)/sizeof(pats_reg[0]));
    /* 加粗字重：只用于标题/按钮等大字号 */
    static const char *const pats_bold[] = {
        "Inter:style=SemiBold",
        "Inter:style=Bold",
        "Noto Sans CJK SC:style=Bold",
        "Noto Sans CJK SC:style=Medium",
        "DejaVu Sans:style=Bold",
        "sans-serif:bold"
    };
    f->npaths_w = fc_collect(f, f->paths_w, NPATHS, pats_bold,
                             sizeof(pats_bold)/sizeof(pats_bold[0]));
    if (f->npaths == 0) { pw_font_free(f); return NULL; }
    /* 加粗集为空时退回常规集 */
    if (f->npaths_w == 0) {
        for (int i = 0; i < f->npaths; i++) f->paths_w[i] = pw_strdup(f->paths[i]);
        f->npaths_w = f->npaths;
    }
    f->face_size = -1;
    f->face_weight = -1;
    return f;
}

void pw_font_free(pw_font *f) {
    glyph_cache_clear();
    if (!f) return;
    for (int i = 0; i < NPATHS; i++) {
        if (f->faces[i]) FT_Done_Face(f->faces[i]);
        if (f->paths[i]) free(f->paths[i]);
        if (f->paths_w[i]) free(f->paths_w[i]);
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

/* 直接用 FreeType 渲染一个字形（缓存未命中时调用） */
static bool glyph_render(pw_font *f, uint32_t cp, int size, int weight, GlyphEnt *out) {
    if (f->face_size != size || f->face_weight != weight) {
        for (int i = 0; i < NPATHS; i++) if (f->faces[i]) { FT_Done_Face(f->faces[i]); f->faces[i] = NULL; }
        f->face_size = size;
        f->face_weight = weight;
    }
    char **paths = weight ? f->paths_w : f->paths;
    const int n = weight ? f->npaths_w : f->npaths;
    for (int i = 0; i < n; i++) {
        FT_Face face = f->faces[i];
        if (!face) {
            if (FT_New_Face(f->lib, paths[i], 0, &face) != 0) { f->faces[i] = NULL; continue; }
            f->faces[i] = face;
        }
        FT_Set_Pixel_Sizes(face, 0, size);
        FT_UInt idx = FT_Get_Char_Index(face, cp);
        if (!idx) continue;
        FT_Int32 flags = FT_LOAD_RENDER | (size <= 14 ? FT_LOAD_TARGET_LIGHT : FT_LOAD_TARGET_NORMAL);
        if (FT_Load_Glyph(face, idx, flags) != 0) continue;
        FT_GlyphSlot sl = face->glyph;
        out->cp = cp;
        out->size = size;
        out->weight = weight;
        out->w = (int)sl->bitmap.width;
        out->h = (int)sl->bitmap.rows;
        out->left = sl->bitmap_left;
        out->top = sl->bitmap_top;
        out->advance = (int)sl->metrics.horiAdvance / 64;
        out->bm = NULL;
        if (out->w > 0 && out->h > 0) {
            out->bm = malloc((size_t)out->w * out->h);
            if (out->bm) {
                for (int r = 0; r < out->h; r++)
                    memcpy(out->bm + r * out->w, sl->bitmap.buffer + r * sl->bitmap.pitch, out->w);
            }
        }
        return true;
    }
    return false;
}

static GlyphEnt *glyph_get(pw_font *f, uint32_t cp, int size, int weight) {
    if (g_glyph_count > GLYPH_CACHE_MAX) glyph_cache_clear();
    unsigned h = cp * 2654435761u + (unsigned)size * 97u + (unsigned)weight * 7919u;
    h %= GLYPH_BUCKETS;
    for (GlyphEnt *e = g_glyphs[h]; e; e = e->next)
        if (e->cp == cp && e->size == size && e->weight == weight) return e;
    GlyphEnt tmp;
    memset(&tmp, 0, sizeof tmp);
    if (!glyph_render(f, cp, size, weight, &tmp)) return NULL;
    GlyphEnt *e = malloc(sizeof *e);
    if (!e) { free(tmp.bm); return NULL; }
    *e = tmp;
    e->next = g_glyphs[h];
    g_glyphs[h] = e;
    g_glyph_count++;
    return e;
}

void pw_font_measure_w(pw_font *f, const char *text, int size, int *w, int *h, int weight) {
    size = fsize(size);
    int total = 0, maxh = size;
    const char *s = text;
    while (*s) {
        uint32_t cp = utf8_next(&s);
        GlyphEnt *e = glyph_get(f, cp, size, weight);
        if (e) {
            total += e->advance;
            if (e->h > maxh) maxh = e->h;
        } else {
            total += size / 2;
        }
    }
    if (w) *w = total;
    if (h) *h = maxh;
}

void pw_font_measure(pw_font *f, const char *text, int size, int *w, int *h) {
    pw_font_measure_w(f, text, size, w, h, 1);
}

int pw_font_draw_w(pw_font *f, uint32_t *px, int stride, int W, int H,
                   pw_rect clip, int x, int y, const char *text, int size, uint32_t color, int weight) {
    size = fsize(size);
    int pen = x;
    const char *s = text;
    while (*s) {
        uint32_t cp = utf8_next(&s);
        GlyphEnt *e = glyph_get(f, cp, size, weight);
        if (!e) { pen += size / 2; continue; }
        if (e->bm) {
            int gx = pen + e->left;
            int gy = y + size - e->top;
            for (int r = 0; r < e->h; r++) {
                int yy = gy + r;
                if (yy < 0 || yy >= H) continue;
                const uint8_t *src = e->bm + r * e->w;
                uint32_t *dst = &px[yy * stride];
                for (int c = 0; c < e->w; c++) {
                    int xx = gx + c;
                    if (xx < 0 || xx >= W) continue;
                    uint8_t a = src[c];
                    if (!a) continue;
                    dst[xx] = pw_blend(dst[xx], color, a);
                }
            }
        }
        pen += e->advance;
    }
    return pen - x;
}

int pw_font_draw(pw_font *f, uint32_t *px, int stride, int W, int H,
                 pw_rect clip, int x, int y, const char *text, int size, uint32_t color) {
    return pw_font_draw_w(f, px, stride, W, H, clip, x, y, text, size, color, 1);
}

void pw_font_ellipsize_w(pw_font *f, const char *text, int size, int maxw, char *out, size_t outsz, int weight) {
    if (!outsz) return;
    out[0] = 0;
    int tw = 0;
    pw_font_measure_w(f, text, size, &tw, NULL, weight);
    if (tw <= maxw) { snprintf(out, outsz, "%s", text); return; }
    int ew = 0; pw_font_measure_w(f, "…", size, &ew, NULL, weight);
    int budget = maxw - ew;
    const char *s = text;
    size_t cut = 0;
    int w = 0;
    while (*s) {
        uint32_t cp = utf8_next(&s);
        GlyphEnt *e = glyph_get(f, cp, size, weight);
        int cw = e ? e->advance : size / 2;
        if (w + cw > budget) break;
        w += cw;
        cut = (size_t)(s - text);
    }
    size_t n = cut < outsz - 4 ? cut : outsz - 4;
    memcpy(out, text, n);
    memcpy(out + n, "…", strlen("…") + 1);
}

void pw_font_ellipsize(pw_font *f, const char *text, int size, int maxw, char *out, size_t outsz) {
    pw_font_ellipsize_w(f, text, size, maxw, out, outsz, 1);
}
