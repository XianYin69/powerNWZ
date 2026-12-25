#include "pw.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

/* 深色：低饱和暖灰 + 琥珀强调。层级靠极小明度差，不靠亮度跳跃，避免"塑料感"。 */
const pw_theme pw_theme_dark = {
    .bg        = 0xFF101113,
    .panel     = 0xFF17181A,
    .panel2    = 0xFF1D1E21,
    .panel3    = 0xFF25262A,
    .hover     = 0xFF1F2023,
    .sel       = 0xFF2A2B2F,
    .accent    = 0xFFD4A05A,
    .accent2   = 0xFF8C6A3C,
    .text      = 0xFFE6E3DE,
    .text_dim  = 0xFF8E8B85,
    .text_dark = 0xFF5C5A56,
    .green     = 0xFF7BA37A,
    .red       = 0xFFBD6B6B,
    .gold      = 0xFFC9A227,
    .line      = 0xFF2B2C2F,
};

/* 当前主题：默认深炭灰，启动时由 pw_theme_load() 按用户上次选择覆盖。
   必须是 pw_theme_dark 的副本而不是全零：PW_* 宏读这里的字段，
   全零会把窗口底色设成 alpha=0（窗口透明）。 */
static pw_theme g_theme_active = { .bg = 0xFF101113, .panel = 0xFF17181A, .panel2 = 0xFF1D1E21,
    .panel3 = 0xFF25262A, .hover = 0xFF1F2023, .sel = 0xFF2A2B2F,
    .accent = 0xFFD4A05A, .accent2 = 0xFF8C6A3C, .text = 0xFFE6E3DE,
    .text_dim = 0xFF8E8B85, .text_dark = 0xFF5C5A56, .green = 0xFF7BA37A,
    .red = 0xFFBD6B6B, .gold = 0xFFC9A227, .line = 0xFF2B2C2F };
const pw_theme *g_theme = &g_theme_active;

/* 浅色：暖白纸张质感。不是纯白（#FFFFFF 刺眼），用略微偏暖的米白；
   阴影层次靠比底色更深的暖灰，强调色沿用同一支琥珀以保证品牌一致。 */
const pw_theme pw_theme_light = {
    .bg        = 0xFFFAF8F4,   /* 米白底 */
    .panel     = 0xFFF3F0EA,   /* 侧栏比分栏浅灰一档 */
    .panel2    = 0xFFEDE9E2,   /* 卡片 */
    .panel3    = 0xFFE2DDD4,   /* 输入框 / 进度槽 */
    .hover     = 0xFFEFEBE4,
    .sel       = 0xFFE3DCD0,
    .accent    = 0xFFB8792E,   /* 浅色底上的琥珀要加深，否则对比不足 */
    .accent2   = 0xFFD9A05B,
    .text      = 0xFF2A2724,   /* 暖黑，不纯黑 */
    .text_dim  = 0xFF6B655D,
    .text_dark = 0xFF9C958B,
    .green     = 0xFF4B7A4A,
    .red       = 0xFFA84A4A,
    .gold      = 0xFF9A7418,
    .line      = 0xFFDCD6CC,
};

/* 配色预设：0=深炭灰 1=浅色纸，其余是在深色底上换强调色 */
const char *const pw_theme_names[PW_THEME_PRESETS] = {
    "深炭灰", "浅色纸",
    "暗色·碧蓝", "暗色·翠绿", "暗色·玫红", "暗色·靛紫",
    "暗色·青橙", "暗色·玫瑰",
};
const uint32_t pw_theme_accents[PW_THEME_PRESETS] = {
    0xFFD4A05A, 0xFFB8792E,
    0xFF5BB6E6, 0xFF5FBF7A, 0xFFE06A8C, 0xFF7C7CE8,
    0xFF3FAFCB, 0xFFC24A78,
};
const uint32_t pw_theme_accents2[PW_THEME_PRESETS] = {
    0xFF8C6A3C, 0xFFD9A05B,
    0xFF3E83B5, 0xFF3E8C5B, 0xFFA84A6A, 0xFF565ABA,
    0xFF2B8598, 0xFF963260,
};

/* 当前底色（深/浅），自定义配色时沿用它 */
static int g_base_light = 0;

/* 把 accent2 缺省时按 accent 的 0.55 倍压暗，保证填充块与强调色有层级 */
static uint32_t derive_accent2(uint32_t accent) {
    unsigned r = (accent >> 16) & 0xFF, g = (accent >> 8) & 0xFF, b = accent & 0xFF;
    return 0xFF000000u | ((uint32_t)(r * 0.55) << 16) | ((uint32_t)(g * 0.55) << 8) | (uint32_t)(b * 0.55);
}

/* 由底色 + 强调色生成主题：基色取 dark/light，只覆盖强调色 */
void pw_theme_derive(pw_theme *out, int base_light, uint32_t accent, uint32_t accent2) {
    const pw_theme *base = base_light ? &pw_theme_light : &pw_theme_dark;
    *out = *base;
    if (accent) out->accent = accent;
    if (accent2) out->accent2 = accent2;
    else out->accent2 = derive_accent2(out->accent);
    if (base_light) {
        /* 浅色底上强调色太浅会看不清，做一次对比度修正 */
        unsigned r = (out->accent >> 16) & 0xFF, g = (out->accent >> 8) & 0xFF, b = out->accent & 0xFF;
        unsigned lum = (3u * r + 6u * g + 1u * b) / 10u;
        if (lum > 150) {
            r = (uint32_t)(r * 0.55); g = (uint32_t)(g * 0.55); b = (uint32_t)(b * 0.55);
            out->accent = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }
}

static void theme_path(char *out, size_t n) {
    const char *home = getenv("HOME");
    if (!home) home = ".";
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0])
        snprintf(out, n, "%s/powernwz/theme", xdg);
    else
        snprintf(out, n, "%s/.config/powernwz/theme", home);
}

/* 解析 #RRGGBB / RRGGBB；成功返回 1 */
int pw_theme_parse_hex(const char *s, uint32_t *out) {
    if (!s || !s[0]) return 0;
    if (s[0] == '#') s++;
    unsigned v = 0;
    int n = 0;
    for (const char *p = s; *p; p++) {
        char c = *p;
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return 0;
        v = (v << 4) | (unsigned)d;
        if (++n > 6) return 0;
    }
    if (n != 6) return 0;
    *out = 0xFF000000u | v;
    return 1;
}

/* 加载一条主题描述：
   "custom:#RRGGBB[,#RRGGBB][,light|dark]"  自定义
   "dark" / "light" / 预设名                   预置
   返回 1 = 浅色底；失败返回 0（保持默认深色） */
static int theme_load_desc(const char *desc) {
    if (!desc || !desc[0]) return 0;
    if (strncmp(desc, "custom:", 7) == 0) {
        char a[16] = {0}, b[16] = {0};
        const char *p = desc + 7;
        int i = 0;
        while (p[i] && p[i] != ',' && i < 15) { a[i] = p[i]; i++; }
        a[i] = 0;
        int j = 0;
        if (p[i] == ',') {
            i++;
            while (p[i] && p[i] != ',' && j < 15) { b[j] = p[i]; j++; i++; }
            b[j] = 0;
        }
        int light = g_base_light;
        if (p[i] == ',') {
            i++;
            if (strcmp(p + i, "light") == 0) light = 1;
            else if (strcmp(p + i, "dark") == 0) light = 0;
        }
        uint32_t c1 = 0, c2 = 0;
        if (!pw_theme_parse_hex(a, &c1)) return 0;
        if (b[0] && !pw_theme_parse_hex(b, &c2)) c2 = 0;
        g_base_light = light;
        pw_theme_derive(&g_theme_active, light, c1, c2);
        return light;
    }
    int idx = -1;
    for (int i = 0; i < PW_THEME_PRESETS; i++)
        if (strcmp(pw_theme_names[i], desc) == 0) { idx = i; break; }
    if (idx < 0) {
        if (strcmp(desc, "light") == 0) idx = 1;
        else if (strcmp(desc, "dark") == 0) idx = 0;
        else return 0;
    }
    int light = (idx == 1);
    g_base_light = light;
    pw_theme_derive(&g_theme_active, light, pw_theme_accents[idx], pw_theme_accents2[idx]);
    return light;
}

/* 返回 1 = 浅色 */
int pw_theme_load(void) {
    char p[1024];
    theme_path(p, sizeof(p));
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    char buf[256] = {0};
    if (!fgets(buf, sizeof(buf), f)) { fclose(f); return 0; }
    fclose(f);
    char *nl = strchr(buf, '\n');
    if (nl) *nl = 0;
    return theme_load_desc(buf);
}

void pw_theme_save(const char *name) {
    char p[1024];
    theme_path(p, sizeof(p));
    /* 逐级建目录，失败就静默放弃（主题只是偏好，不该影响启动） */
    char dir[1024];
    snprintf(dir, sizeof(dir), "%s", p);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = 0;
        char tmp[1024];
        snprintf(tmp, sizeof(tmp), "%s", dir);
        for (char *q = tmp + 1; *q; q++) {
            if (*q == '/') {
                *q = 0;
                mkdir(tmp, 0755);
                *q = '/';
            }
        }
        mkdir(tmp, 0755);
    }
    FILE *f = fopen(p, "w");
    if (!f) return;
    fprintf(f, "%s\n", name && name[0] ? name : "dark");
    fclose(f);
}

/* 当前配色对应哪个预设；自定义时返回 -1 */
int pw_theme_index(void) {
    for (int i = 0; i < PW_THEME_PRESETS; i++)
        if (g_theme->accent == pw_theme_accents[i] &&
            g_theme->accent2 == pw_theme_accents2[i])
            return i;
    return -1;
}

int pw_theme_count(void) { return PW_THEME_PRESETS; }

const char *pw_theme_name(int i) {
    if (i < 0 || i >= PW_THEME_PRESETS) return "";
    return pw_theme_names[i];
}

uint32_t pw_theme_accent(int i) {
    if (i < 0 || i >= PW_THEME_PRESETS) return g_theme->accent;
    return pw_theme_accents[i];
}

void pw_theme_set(int i) {
    if (i < 0 || i >= PW_THEME_PRESETS) return;
    g_base_light = (i == 1) ? 1 : 0;
    pw_theme_derive(&g_theme_active, g_base_light, pw_theme_accents[i], pw_theme_accents2[i]);
    pw_theme_save(pw_theme_names[i]);
}

void pw_theme_set_custom(uint32_t accent, uint32_t accent2) {
    if (!accent) accent = g_theme->accent;
    if (!accent2) accent2 = derive_accent2(accent);
    pw_theme_derive(&g_theme_active, g_base_light, accent, accent2);
    /* 记录文件名：custom:#RRGGBB,#RRGGBB,light|dark */
    char fn[128];
    snprintf(fn, sizeof(fn), "custom:#%06X,#%06X,%s",
             accent & 0xFFFFFF, accent2 & 0xFFFFFF,
             g_base_light ? "light" : "dark");
    pw_theme_save(fn);
}

int pw_theme_is_light(void) { return g_base_light; }

void pw_theme_toggle_base(void) {
    g_base_light = !g_base_light;
    int idx = pw_theme_index();
    uint32_t acc = g_theme->accent;
    pw_theme_derive(&g_theme_active, g_base_light, acc, 0);
    if (idx < 0) {
        /* 自定义强调色：持久化修正后的实际值，切深浅底不会丢配色 */
        char fn[128];
        snprintf(fn, sizeof(fn), "custom:#%06X,#%06X,%s",
                 g_theme->accent & 0xFFFFFF, g_theme->accent2 & 0xFFFFFF,
                 g_base_light ? "light" : "dark");
        pw_theme_save(fn);
    } else if (g_theme->accent != acc) {
        /* 浅色预设做了对比度修正，同样存成 custom 保证重启一致 */
        char fn[128];
        snprintf(fn, sizeof(fn), "custom:#%06X,#%06X,%s",
                 g_theme->accent & 0xFFFFFF, g_theme->accent2 & 0xFFFFFF,
                 g_base_light ? "light" : "dark");
        pw_theme_save(fn);
    } else {
        pw_theme_save(g_base_light ? "light" : "dark");
    }
}
