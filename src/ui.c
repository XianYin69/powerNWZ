#include "pw.h"
#include "xdg-shell-client-protocol.h"
#include "sync.h"
#include "transcode.h"
#include "senseme.h"
#include "modeldb.h"

/* 与 main.c 的时钟一致 */
int64_t now_ms(void);
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <math.h>

/* 布局 */
/* 布局按窗口实时逻辑尺寸计算，支持最大化/resize */
#define VW          (app->win->width)
#define VH          (app->win->height)
#define LIST_X      (SIDEBAR_W)
#define LIST_Y      (HEADER_H)
#define DETAIL_W    320
/* 右栏在宽窗口下固定宽度，窄窗口（<1000）收窄到 280，更窄则隐藏由列表占满 */
#define DETAIL_W_ACTUAL ((VW) < 900 ? 0 : ((VW) < 1100 ? 268 : DETAIL_W))
#define LIST_W      (VW - SIDEBAR_W - DETAIL_W_ACTUAL)
#define LIST_H      (VH - HEADER_H - NOWPLAY_H)
#define DETAIL_X    (VW - DETAIL_W_ACTUAL)
#define DETAIL_Y    (HEADER_H)
#define DETAIL_H    (VH - HEADER_H - NOWPLAY_H)
/* 侧栏工具区/设备信息锚定底部，但保证不与分类列表重叠 */
#define TOOL_BLOCK_H  192
#define INFO_BLOCK_H  76
#define SIDE_MIN_TAIL 60

/* 控件命中区域（渲染时填充，点击时读取） */
static pw_rect g_search_box;
static pw_rect g_play_btn, g_prev_btn, g_next_btn, g_vol_slider, g_seek_bar;
static pw_rect g_side_items[CAT_COUNT];
static pw_rect g_row_rects[32];
static int g_row_indices[32];   /* 每行对应的 g_filtered 下标 */
static int g_nrows = 0;
/* 调试可见性：渲染后同步给 main 的调试钩子（仅调试用） */
int g_nrows_dbg_get(void) { return g_nrows; }
static pw_rect g_lyric_prev, g_lyric_next;
static pw_rect g_sync_toggle, g_sync_now, g_manual_btn, g_settings_btn, g_studio_btn;
static pw_rect g_manual_prev, g_manual_next, g_manual_scroll_up, g_manual_scroll_dn;
static pw_rect g_back_btn;       /* 播客单集视图的返回按钮 */
static pw_rect g_sm_cells[SM_COUNT];     /* SenseMe 频道网格单元 */
static pw_rect g_sm_rescan;              /* 重新分析按钮 */
static pw_track *g_sm_list[1024];        /* 当前频道的成员快照 */
static int g_sm_n = 0;
static pw_rect g_sm_row_rects[32];
static int g_sm_row_indices[32];
static int g_sm_nrows = 0;
static int g_visible_rows = 0;

/* SenseMe 频道成员：进入频道时算一次并缓存，曲库/分析进度变化时重算 */
/* 视图切换淡入：切分类/进出频道时调用，旧视图不瞬间消失，淡出 140ms */
static void view_fade(pw_app *app) {
    app->view_fade = 0.0f;
    app->fade_tick = (int)now_ms();
}

static void sm_build_list(pw_app *app) {
    g_sm_n = 0;
    if (app->cat != CAT_SENSEME || app->sm_channel < 0) return;
    int n = app->dev ? app->dev->ntracks : 0;
    if (n <= 0) return;
    g_sm_n = pw_sm_channel_tracks(app->dev->tracks, n,
                                  (pw_sm_channel)app->sm_channel,
                                  g_sm_list, (int)(sizeof(g_sm_list)/sizeof(g_sm_list[0])));
}

static const char *cat_names[CAT_COUNT] = {
    "所有曲目", "音乐", "播客", "最近播放", "收藏", "SenseMe 频道"
};

static pw_track **current_list(pw_app *app, int *n) {
    switch (app->cat) {
        case CAT_MUSIC:    *n = app->dev->ntracks;   return app->dev->tracks;
        case CAT_PODCAST:
            if (app->show_index >= 0 && app->show_index < app->dev->npodcast_shows) {
                *n = app->dev->podcast_shows[app->show_index].nepisodes;
                return app->dev->podcast_shows[app->show_index].episodes;
            }
            *n = app->dev->npodcasts; return app->dev->podcasts;
        case CAT_RECENT:   *n = app->dev->nrecent;   return app->dev->recent;
        case CAT_FAVORITE: *n = 0;                    return NULL;
        case CAT_SENSEME:  /* 见 sm_build_list() */
            if (app->sm_channel >= 0) { *n = g_sm_n; return g_sm_list; }
            *n = 0; return NULL;
        default:           *n = app->dev->ntracks;   return app->dev->tracks;
    }
}

static bool matches_search(pw_app *app, pw_track *t) {
    if (!app->search[0]) return true;
    const char *fields[] = { t->title, t->artist, t->album, t->filename };
    for (size_t i = 0; i < sizeof(fields)/sizeof(fields[0]); i++) {
        if (fields[i] && strcasestr(fields[i], app->search)) return true;
    }
    return false;
}

/* 过滤后的列表（静态缓冲，最多 512 首） */
static pw_track *g_filtered[512];
static int g_nfiltered = 0;
static void rebuild_filtered(pw_app *app) {
    if (app->cat == CAT_SENSEME && app->sm_channel >= 0) sm_build_list(app);
    int n = 0;
    pw_track **list = current_list(app, &n);
    g_nfiltered = 0;
    for (int i = 0; i < n && g_nfiltered < 512; i++)
        if (matches_search(app, list[i])) g_filtered[g_nfiltered++] = list[i];
}

static int ui_scale(pw_app *app) { return app->win->canvas.scale > 0 ? app->win->canvas.scale : 1; }

/* ---- 文本：小字用 Regular(0)，标题/强调用 Bold(1) ---- */
#define WT_REG 0
#define WT_BOLD 1

static void draw_textw(pw_app *app, pw_rect clip, int x, int y, const char *text, int size, uint32_t color, int weight) {
    int s = ui_scale(app);
    pw_rect pc = { clip.x*s, clip.y*s, clip.w*s, clip.h*s };
    pw_font_draw_w(app->font, app->win->canvas.px, app->win->canvas.stride,
                   app->win->canvas.w, app->win->canvas.h, pc, x*s, y*s, text, size*s, color, weight);
}

static void draw_text(pw_app *app, pw_rect clip, int x, int y, const char *text, int size, uint32_t color) {
    draw_textw(app, clip, x, y, text, size, color, WT_REG);
}

static void draw_text_rw(pw_app *app, pw_rect clip, int right, int y, const char *text, int size, uint32_t color, int weight) {
    int tw = 0; pw_font_measure_w(app->font, text, size, &tw, NULL, weight);
    draw_textw(app, clip, right - tw, y, text, size, color, weight);
}

static void draw_text_r(pw_app *app, pw_rect clip, int right, int y, const char *text, int size, uint32_t color) {
    draw_text_rw(app, clip, right, y, text, size, color, WT_REG);
}

static void draw_centeredw(pw_app *app, pw_rect clip, int cx, int y, const char *text, int size, uint32_t color, int weight) {
    int tw = 0; pw_font_measure_w(app->font, text, size, &tw, NULL, weight);
    draw_textw(app, clip, cx - tw/2, y, text, size, color, weight);
}

static void draw_centered(pw_app *app, pw_rect clip, int cx, int y, const char *text, int size, uint32_t color) {
    draw_centeredw(app, clip, cx, y, text, size, color, WT_REG);
}

/* 图标：内嵌 Lucide 矢量图标（见 icons.c），双线性缩放 + alpha 着色。
   不再手画几何，边缘干净、风格统一。 */
static void draw_icon_play(pw_app *app, pw_rect r, uint32_t color) {
    /* 播放三角视觉重心略偏左，内缩一圈更居中 */
    pw_rect d = { r.x + r.w/5, r.y + r.h/6, r.w*3/5, r.h*2/3 };
    pw_draw_icon(&app->win->canvas, PW_IC_PLAY, d, color);
}

static void draw_icon_pause(pw_app *app, pw_rect r, uint32_t color) {
    pw_rect d = { r.x + r.w/5, r.y + r.h/5, r.w*3/5, r.h*3/5 };
    pw_draw_icon(&app->win->canvas, PW_IC_PAUSE, d, color);
}

static void draw_icon_prevnext(pw_app *app, pw_rect r, uint32_t color, bool next) {
    int pad = r.w / 4;
    pw_rect d = { r.x + pad, r.y + pad, r.w - pad*2, r.h - pad*2 };
    pw_draw_icon(&app->win->canvas, next ? PW_IC_SKIP_FORWARD : PW_IC_SKIP_BACK, d, color);
}

static void draw_icon_search(pw_app *app, int x, int y, uint32_t color) {
    pw_rect d = { x, y, 16, 16 };
    pw_draw_icon(&app->win->canvas, PW_IC_SEARCH, d, color);
}

static void draw_volume_icon(pw_app *app, int x, int y, uint32_t color) {
    pw_rect d = { x, y, 18, 18 };
    pw_draw_icon(&app->win->canvas, PW_IC_VOLUME, d, color);
}

/* ---------------- 渲染 ---------------- */
void pw_ui_render(pw_app *app) {
    pw_canvas *c = &app->win->canvas;
    int W = app->win->width, H = app->win->height;
    pw_fill(c, (pw_rect){0, 0, W, H}, PW_BG);

    /* ===== 顶栏 ===== */
    pw_fill(c, (pw_rect){0, 0, W, HEADER_H}, PW_PANEL);
    pw_fill(c, (pw_rect){0, HEADER_H-1, W, 1}, PW_LINE);
    /* 应用 logo（assets/logo.svg 内嵌） */
    pw_draw_logo(c, (pw_rect){22, 14, 60, 60});
    draw_text(app, (pw_rect){88, 0, 300, HEADER_H}, 88, 22, "powerNWZ", 22, PW_TEXT);
    char sub[256];
    if (app->dev->local) {
        snprintf(sub, sizeof(sub), "%s  ·  %s",
                 app->dev->marketing[0] ? app->dev->marketing : "本机媒体库",
                 app->dev->connected ? "离线（设备未连接）" : "路径不存在，请到设置里配置");
    } else {
        snprintf(sub, sizeof(sub), "%s  ·  %s", app->dev->marketing[0] ? app->dev->marketing : app->dev->model,
                 app->dev->connected ? "已连接" : "未连接");
    }
    draw_text(app, (pw_rect){88, 0, 460, HEADER_H}, 88, 52, sub, 13, PW_TEXT_DIM);

    /* 搜索框 */
    g_search_box = (pw_rect){W - 356, 20, 246, 36};
    pw_roundrect(c, g_search_box, 8, app->focus == UI_FOCUS_SEARCH ? PW_PANEL3 : PW_PANEL2);
    pw_rect_stroke(c, g_search_box, app->focus == UI_FOCUS_SEARCH ? PW_ACCENT : PW_LINE, 1);
    draw_icon_search(app, g_search_box.x + 12, g_search_box.y + 10, PW_TEXT_DIM);
    char sdisp[280];
    snprintf(sdisp, sizeof(sdisp), "%s", app->search);
    draw_textw(app, (pw_rect){g_search_box.x+32, g_search_box.y, g_search_box.w-40, g_search_box.h},
              g_search_box.x + 32, g_search_box.y + 9,
              sdisp[0] ? sdisp : "搜索曲目、艺人、专辑…",
              13, sdisp[0] ? PW_TEXT : PW_TEXT_DARK, WT_REG);
    if (app->focus == UI_FOCUS_SEARCH) {
        int tw = 0; pw_font_measure_w(app->font, sdisp, 13, &tw, NULL, WT_REG);
        pw_fill(c, (pw_rect){g_search_box.x+32+tw, g_search_box.y+8, 1, 20}, PW_ACCENT);
    }

    /* 设备状态灯：连接绿，本机媒体库蓝，离线灰 */
    uint32_t lamp = app->dev->local ? PW_ACCENT : (app->dev->connected ? PW_GREEN : PW_TEXT_DARK);
    pw_roundrect(c, (pw_rect){W - 92, 29, 10, 10}, 5, lamp);
    draw_textw(app, (pw_rect){W-200, 0, 100, HEADER_H}, W - 76, 27,
               app->dev->local ? "本机媒体库" : "WALKMAN", 11, PW_TEXT_DIM, WT_REG);
    char cap[64]; pw_format_size(app->dev->used_bytes, cap, sizeof(cap));
    char tot[64]; pw_format_size(app->dev->capacity_bytes, tot, sizeof(tot));
    char capstr[160]; snprintf(capstr, sizeof(capstr), "%s / %s", cap, tot);
    draw_text_r(app, (pw_rect){W-220, 0, 120, HEADER_H}, W - 20, 46, capstr, 10, PW_TEXT_DARK);

    /* ===== 侧边栏 ===== */
    pw_fill(c, (pw_rect){0, HEADER_H, SIDEBAR_W, H - HEADER_H}, PW_PANEL);
    pw_fill(c, (pw_rect){SIDEBAR_W-1, HEADER_H, 1, H-HEADER_H}, PW_LINE);
    draw_textw(app, (pw_rect){24, HEADER_H, SIDEBAR_W-40, 30}, 24, HEADER_H+16, "媒体库", 11, PW_TEXT_DARK, WT_BOLD);
    int sy = HEADER_H + 40;
    for (int i = 0; i < CAT_COUNT; i++) {
        g_side_items[i] = (pw_rect){12, sy, SIDEBAR_W-24, 36};
        bool active = (int)app->cat == i;
        bool hov = !active && rect_contains(g_side_items[i], app->win->mouse_x, app->win->mouse_y);
        if (active) {
            pw_roundrect(c, g_side_items[i], 8, PW_SEL);
            pw_roundrect(c, (pw_rect){12, sy+8, 3, 22}, 2, PW_ACCENT);
        } else if (hov) {
            pw_roundrect(c, g_side_items[i], 8, PW_HOVER);
        }
        /* 每个分类一个 Lucide 图标 */
        pw_icon_id cid = PW_IC_PLAY;
        switch (i) {
            case CAT_ALL:      cid = PW_IC_PLAY; break;
            case CAT_MUSIC:    cid = PW_IC_PLAY; break;
            case CAT_PODCAST:  cid = PW_IC_PODCAST; break;
            case CAT_RECENT:   cid = PW_IC_REFRESH; break;
            case CAT_FAVORITE: cid = PW_IC_BOOK; break;
            case CAT_SENSEME:  cid = PW_IC_SPARKLE; break;
            default: cid = PW_IC_PLAY; break;
        }
        pw_draw_icon(c, cid, (pw_rect){30, sy+9, 18, 18},
                     active ? PW_ACCENT : PW_TEXT_DARK);
        draw_textw(app, g_side_items[i], 58, sy+11, cat_names[i], 13,
                   active ? PW_TEXT : PW_TEXT_DIM, active ? WT_BOLD : WT_REG);
        char cnt[16];
        int n = 0;
        if (i == CAT_MUSIC) n = app->dev->ntracks;
        else if (i == CAT_PODCAST) n = app->dev->npodcasts;
        else if (i == CAT_RECENT) n = app->dev->nrecent;
        else if (i == CAT_ALL) n = app->dev->ntracks + app->dev->npodcasts;
        else if (i == CAT_SENSEME) {
            int d = 0, tt = 0;
            pw_sm_progress(&d, &tt);
            snprintf(cnt, sizeof(cnt), tt > 0 ? "%d/%d" : "%d", d, tt);
        }
        snprintf(cnt, sizeof(cnt), "%d", n);
        draw_text_r(app, g_side_items[i], SIDEBAR_W-26, sy+12, cnt, 11, active ? PW_ACCENT : PW_TEXT_DARK);
        sy += 40;
    }
    /* 侧栏底部：工具区。锚定底部但用「分类列表末尾 vs 底部反向位置」取较大值，避免矮窗口重叠 */
    int cats_end = sy + 8;
    int tool_y = H - NOWPLAY_H - TOOL_BLOCK_H - INFO_BLOCK_H - 8;
    if (tool_y < cats_end) tool_y = cats_end;          /* 矮窗口时下推，必要时压缩 */
    int info_y = H - NOWPLAY_H - INFO_BLOCK_H;
    if (info_y < tool_y + TOOL_BLOCK_H) info_y = tool_y + TOOL_BLOCK_H;
    pw_fill(c, (pw_rect){16, tool_y, SIDEBAR_W-32, 1}, PW_LINE);
    draw_textw(app, (pw_rect){24, tool_y, SIDEBAR_W-40, 24}, 24, tool_y+8, "工具", 11, PW_TEXT_DARK, WT_BOLD);
    /* 同步开关 */
    g_sync_toggle = (pw_rect){20, tool_y+24, SIDEBAR_W-40, 32};
    bool syn = pw_sync_enabled();
    pw_roundrect(c, g_sync_toggle, 8, syn ? PW_PANEL3 : PW_PANEL2);
    draw_text(app, g_sync_toggle, 30, g_sync_toggle.y+8, "自动同步", 13, syn ? PW_TEXT : PW_TEXT_DIM);
    /* 开关滑块 */
    pw_roundrect(c, (pw_rect){g_sync_toggle.x+g_sync_toggle.w-46, g_sync_toggle.y+8, 34, 16}, 8, syn ? PW_GREEN : PW_TEXT_DARK);
    pw_roundrect(c, (pw_rect){g_sync_toggle.x+g_sync_toggle.w-(syn?26:46), g_sync_toggle.y+6, 20, 20}, 10, 0xFFFFFFFF);
    /* 立即同步 + 说明书 */
    g_sync_now = (pw_rect){20, tool_y+60, (SIDEBAR_W-48)/2, 38};
    g_manual_btn = (pw_rect){20+(SIDEBAR_W-48)/2+8, tool_y+60, (SIDEBAR_W-48)/2, 38};
    bool h_sync = rect_contains(g_sync_now, app->win->mouse_x, app->win->mouse_y);
    bool h_man = rect_contains(g_manual_btn, app->win->mouse_x, app->win->mouse_y);
    pw_roundrect(c, g_sync_now, 8, h_sync ? PW_PANEL3 : PW_PANEL2);
    pw_roundrect(c, g_manual_btn, 8, h_man ? PW_PANEL3 : PW_PANEL2);
    pw_draw_icon(c, PW_IC_REFRESH, (pw_rect){g_sync_now.x + g_sync_now.w/2 - 32, g_sync_now.y+11, 16, 16},
                 h_sync ? PW_ACCENT : PW_TEXT_DIM);
    draw_textw(app, g_sync_now, g_sync_now.x + g_sync_now.w/2 - 10, g_sync_now.y+11, "同步", 12,
               h_sync ? PW_TEXT : PW_TEXT_DIM, WT_REG);
    pw_draw_icon(c, PW_IC_BOOK, (pw_rect){g_manual_btn.x + g_manual_btn.w/2 - 32, g_manual_btn.y+11, 16, 16},
                 h_man ? PW_ACCENT : PW_TEXT_DIM);
    draw_textw(app, g_manual_btn, g_manual_btn.x + g_manual_btn.w/2 - 10, g_manual_btn.y+11, "说明书", 12,
               h_man ? PW_TEXT : PW_TEXT_DIM, WT_REG);
    /* 设置 / 音乐工作室 按钮 */
    g_settings_btn = (pw_rect){20, tool_y+104, SIDEBAR_W-40, 38};
    bool h_set = rect_contains(g_settings_btn, app->win->mouse_x, app->win->mouse_y);
    pw_roundrect(c, g_settings_btn, 8, h_set ? PW_PANEL3 : PW_PANEL2);
    pw_draw_icon(c, PW_IC_SETTINGS, (pw_rect){g_settings_btn.x + g_settings_btn.w/2 - 28, g_settings_btn.y+11, 16, 16},
                 h_set ? PW_ACCENT : PW_TEXT_DIM);
    draw_textw(app, g_settings_btn, g_settings_btn.x + g_settings_btn.w/2 - 6, g_settings_btn.y+11, "设置", 12,
               h_set ? PW_TEXT : PW_TEXT_DIM, WT_REG);
    g_studio_btn = (pw_rect){20, tool_y+148, SIDEBAR_W-40, 38};
    bool h_stu = rect_contains(g_studio_btn, app->win->mouse_x, app->win->mouse_y);
    pw_roundrect(c, g_studio_btn, 8, app->studio_show ? PW_SEL : (h_stu ? PW_PANEL3 : PW_PANEL2));
    pw_draw_icon(c, PW_IC_SPARKLE, (pw_rect){g_studio_btn.x + g_studio_btn.w/2 - 36, g_studio_btn.y+11, 16, 16},
                 (app->studio_show || h_stu) ? PW_ACCENT : PW_TEXT_DIM);
    draw_textw(app, g_studio_btn, g_studio_btn.x + g_studio_btn.w/2 - 10, g_studio_btn.y+11, "音乐工作室", 12,
               (app->studio_show || h_stu) ? PW_TEXT : PW_TEXT_DIM, WT_REG);

    /* 侧栏底部：设备信息 */
    pw_fill(c, (pw_rect){16, info_y, SIDEBAR_W-32, 1}, PW_LINE);
    char info1[200]; snprintf(info1, sizeof(info1), "型号  %s", app->dev->model);
    char info2[120]; snprintf(info2, sizeof(info2), "固件  %s", app->dev->firmware[0] ? app->dev->firmware : "—");
    draw_textw(app, (pw_rect){24, info_y, SIDEBAR_W-40, INFO_BLOCK_H}, 24, info_y+10, info1, 10, PW_TEXT_DARK, WT_REG);
    draw_textw(app, (pw_rect){24, info_y, SIDEBAR_W-40, INFO_BLOCK_H}, 24, info_y+28, info2, 10, PW_TEXT_DARK, WT_REG);
    /* 型号能力：Hi-Res 标记 + 格式摘要（来自型号能力数据库） */
    {
        const pw_model_caps *caps = pw_model_caps_for(app->dev->model);
        char cap[160];
        if (caps->hires && caps->max_rate)
            snprintf(cap, sizeof(cap), "Hi-Res %d kHz/%d bit", caps->max_rate / 1000, caps->max_bits);
        else if (caps->hires)
            snprintf(cap, sizeof(cap), "Hi-Res ✓");
        else
            snprintf(cap, sizeof(cap), "%s", caps->series);
        draw_textw(app, (pw_rect){24, info_y, SIDEBAR_W-40, INFO_BLOCK_H}, 24, info_y+46, cap, 10,
                   caps->hires ? PW_ACCENT : PW_TEXT_DARK, WT_REG);
    }

    /* ===== 主列表 ===== */
    rebuild_filtered(app);

    /* SenseMe 频道：跟播客一样的「网格 -> 频道内曲目」两级结构 */
    bool sm_channels = (app->cat == CAT_SENSEME && app->sm_channel < 0);
    g_sm_rescan = (pw_rect){0, 0, 0, 0};
    g_sm_nrows = 0;
    g_back_btn = (pw_rect){0, 0, 0, 0};
    if (sm_channels) {
        int done = 0, total = 0, ntr = app->dev->ntracks;
        pw_sm_progress(&done, &total);
        int analysed = pw_sm_channel_count(app->dev->tracks, ntr, SM_SHUFFLE);
        draw_textw(app, (pw_rect){LIST_X+20, LIST_Y, LIST_W-40, 40}, LIST_X+20, LIST_Y+16,
                   "SenseMe™ 频道", 17, PW_TEXT, WT_BOLD);
        char rs[128];
        if (ntr == 0) snprintf(rs, sizeof(rs), "没有曲目");
        else if (analysed < ntr) snprintf(rs, sizeof(rs), "分析中 %d / %d", analysed, ntr);
        else snprintf(rs, sizeof(rs), "%d 首已分析", analysed);
        draw_text_r(app, (pw_rect){LIST_X+20, LIST_Y, LIST_W-40, 40}, LIST_X+LIST_W-20, LIST_Y+19, rs, 12, PW_TEXT_DIM);

        /* 分析未完成时给一条进度条，让"慢"看得见 */
        int gy0 = LIST_Y + 50;
        if (analysed < ntr) {
            pw_rect bar = {LIST_X+20, LIST_Y+44, LIST_W-40, 4};
            pw_roundrect(c, bar, 2, PW_PANEL3);
            int fw = ntr > 0 ? bar.w * analysed / ntr : 0;
            if (fw > 0) pw_roundrect(c, (pw_rect){bar.x, bar.y, fw, bar.h}, 2, PW_ACCENT);
            gy0 = LIST_Y + 60;
        }

        /* 时间频道一行（5 个），心情频道再一行（8 个），最后是全部随机 */
        int cell_w = 150, cell_h = 78, gap = 10;
        int cols = (LIST_W - 40 + gap) / (cell_w + gap);
        if (cols < 1) cols = 1;
        int col = 0, row = 0;
        g_sm_nrows = 0;
        for (int i = 0; i < SM_COUNT; i++) {
            if (i == SM_SHUFFLE) continue;      /* 放最后单独展示 */
            int x = LIST_X + 20 + col * (cell_w + gap);
            int y = gy0 + row * (cell_h + gap);
            if (y + cell_h > LIST_Y + LIST_H) break;
            pw_rect cell = {x, y, cell_w, cell_h};
            bool hov = rect_contains(cell, app->win->mouse_x, app->win->mouse_y);
            int cnt = pw_sm_channel_count(app->dev->tracks, ntr, (pw_sm_channel)i);
            bool is_time = pw_sm_time_index((pw_sm_channel)i) >= 0;
            time_t now = time(NULL);
            struct tm tmv;
            localtime_r(&now, &tmv);
            bool cur_time = is_time && pw_sm_time_channel((int)tmv.tm_hour) == i;
            pw_roundrect(c, cell, 10, hov ? PW_HOVER : PW_PANEL2);
            if (cur_time) pw_rect_stroke(c, cell, hov ? PW_ACCENT : PW_LINE, 1);
            pw_roundrect(c, (pw_rect){cell.x + 10, cell.y + 10, 28, 28}, 8, cnt ? PW_ACCENT2 : PW_PANEL3);
            pw_draw_icon(c, is_time ? PW_IC_REFRESH : PW_IC_SPARKLE,
                         (pw_rect){cell.x + 16, cell.y + 16, 16, 16},
                         cnt ? PW_TEXT : PW_TEXT_DARK);
            char nm[64];
            snprintf(nm, sizeof(nm), "%s", pw_sm_channel_name((pw_sm_channel)i));
            draw_textw(app, cell, cell.x + 46, cell.y + 12, nm, 13,
                       cnt ? PW_TEXT : PW_TEXT_DARK, WT_BOLD);
            char sub[64];
            if (cnt > 0) snprintf(sub, sizeof(sub), "%d 首", cnt);
            else snprintf(sub, sizeof(sub), "无匹配曲目");
            draw_textw(app, cell, cell.x + 46, cell.y + 34, sub, 11, PW_TEXT_DIM, WT_REG);
            if (is_time) {
                draw_textw(app, cell, cell.x + 12, cell.y + 50,
                           cur_time ? "现在时段" : "按时段", 10,
                           cur_time ? PW_ACCENT : PW_TEXT_DARK, WT_REG);
            }
            g_sm_cells[i] = cell;
            if (g_sm_nrows < 32) { g_sm_row_rects[g_sm_nrows] = cell; g_sm_row_indices[g_sm_nrows] = i; }
            g_sm_nrows++;
            col++;
            if (col >= cols) { col = 0; row++; }
        }
        /* 所有歌曲随机播放：单独一整条。
           注意：上面的网格在超出可视区时会 break，此时 row 停在上一行，
           直接用 row 算 y 会和那一行的格子重叠（曾出现「激烈」与随机卡片叠在一起）。
           这里改用行内最后一个格子的真实底部推进。 */
        {
            int y = (g_sm_nrows > 0) ? g_sm_row_rects[g_sm_nrows - 1].y + cell_h + gap + 6
                                     : gy0 + 6;
            if (y + 52 <= LIST_Y + LIST_H) {
                pw_rect wide = {LIST_X + 20, y, LIST_W - 40, 52};
                bool hov = rect_contains(wide, app->win->mouse_x, app->win->mouse_y);
                int cnt = pw_sm_channel_count(app->dev->tracks, ntr, SM_SHUFFLE);
                pw_roundrect(c, wide, 10, hov ? PW_HOVER : PW_PANEL2);
                pw_roundrect(c, (pw_rect){wide.x + 10, wide.y + 12, 28, 28}, 8, PW_ACCENT2);
                pw_draw_icon(c, PW_IC_PLAY, (pw_rect){wide.x + 16, wide.y + 18, 16, 16}, PW_TEXT);
                draw_textw(app, wide, wide.x + 46, wide.y + 10, pw_sm_channel_name(SM_SHUFFLE), 13, PW_TEXT, WT_BOLD);
                char sub[64]; snprintf(sub, sizeof(sub), "%d 首 · 随机顺序", cnt);
                draw_textw(app, wide, wide.x + 46, wide.y + 28, sub, 11, PW_TEXT_DIM, WT_REG);
                g_sm_cells[SM_SHUFFLE] = wide;
                if (g_sm_nrows < 32) { g_sm_row_rects[g_sm_nrows] = wide; g_sm_row_indices[g_sm_nrows] = SM_SHUFFLE; }
                g_sm_nrows++;
                row++;
            }
        }
        /* 底部：重新分析入口（说明为什么慢 / 怎么重来） */
        int lasty = (g_sm_nrows > 0) ? g_sm_row_rects[g_sm_nrows - 1].y : gy0;
        int by = lasty + (cell_h + gap);
        if (by + 30 <= LIST_Y + LIST_H) {
            g_sm_rescan = (pw_rect){LIST_X + 20, by, 132, 28};
            bool hv = rect_contains(g_sm_rescan, app->win->mouse_x, app->win->mouse_y);
            pw_roundrect(c, g_sm_rescan, 6, hv ? PW_PANEL3 : PW_PANEL2);
            draw_centeredw(app, g_sm_rescan, g_sm_rescan.x + g_sm_rescan.w/2, g_sm_rescan.y + 6,
                           "重新分析全部", 11, hv ? PW_TEXT : PW_TEXT_DIM, WT_REG);
        }
        g_visible_rows = row + 1;
        goto after_list;
    }

    /* 播客：先显示节目网格；点进某个节目后再显示该节目的单集 */
    bool showing_shows = (app->cat == CAT_PODCAST && app->show_index < 0 &&
                          app->dev->npodcast_shows > 0);
    if (showing_shows) {
        draw_textw(app, (pw_rect){LIST_X+20, LIST_Y, LIST_W-40, 40}, LIST_X+20, LIST_Y+16,
                   "播客节目", 17, PW_TEXT, WT_BOLD);
        char rs[64]; snprintf(rs, sizeof(rs), "%d 个节目", app->dev->npodcast_shows);
        draw_text_r(app, (pw_rect){LIST_X+20, LIST_Y, LIST_W-40, 40}, LIST_X+LIST_W-20, LIST_Y+19, rs, 12, PW_TEXT_DIM);

        /* 网格布局：每格 168x196（封面上方 + 节目名 + 集数） */
        int gx0 = LIST_X + 20, gy0 = LIST_Y + 50;
        int cell_w = 168, cell_h = 200, gap = 12;
        int cols = (LIST_W - 40 + gap) / (cell_w + gap);
        if (cols < 1) cols = 1;
        int col_i = 0, row_i = 0;
        g_nrows = 0;
        for (int i = 0; i < app->dev->npodcast_shows; i++) {
            pw_show *sh = &app->dev->podcast_shows[i];
            int x = gx0 + col_i * (cell_w + gap);
            int y = gy0 + row_i * (cell_h + gap);
            if (y + cell_h > LIST_Y + LIST_H) break;   /* 超出可视区，靠滚动 */
            pw_rect cell = {x, y, cell_w, cell_h};
            bool hov = rect_contains(cell, app->win->mouse_x, app->win->mouse_y);
            if (hov) pw_roundrect(c, cell, 10, PW_HOVER);
            /* 节目封面：取首集封面 */
            pw_rect cov = {x + 8, y + 8, cell_w - 16, cell_w - 16};
            int cw2 = 0, ch2 = 0;
            const uint8_t *cv2 = NULL;
            if (sh->nepisodes > 0) {
                cv2 = pw_cover_peek(sh->episodes[0], &cw2, &ch2);
                if (!cv2 && !sh->episodes[0]->cover_ok) pw_cover_request(sh->episodes[0]);
            }
            if (cv2 && cw2 > 0 && ch2 > 0) {
                int side = cw2 < ch2 ? cw2 : ch2;
                pw_blit_rgba_crop(c, cv2, cw2, ch2, (cw2-side)/2, (ch2-side)/2, side, cov);
            } else {
                pw_roundrect(c, cov, 8, PW_PANEL3);
                pw_draw_icon(c, PW_IC_PODCAST,
                             (pw_rect){cov.x + cov.w/2 - 18, cov.y + cov.h/2 - 18, 36, 36},
                             PW_TEXT_DARK);
            }
            /* 节目名（最多两行高度内截断）与集数 */
            char nm[200];
            pw_font_ellipsize_w(app->font, sh->name, 12, cell_w - 20, nm, sizeof(nm), WT_BOLD);
            draw_textw(app, cell, x + 10, y + cov.h + 16, nm, 12, PW_TEXT, WT_BOLD);
            char ep[48]; snprintf(ep, sizeof(ep), "%d 集", sh->nepisodes);
            draw_text(app, cell, x + 10, y + cov.h + 34, ep, 11, PW_TEXT_DIM);
            if (g_nrows < 32) { g_row_rects[g_nrows] = cell; g_row_indices[g_nrows] = i; }
            g_nrows++;
            col_i++;
            if (col_i >= cols) { col_i = 0; row_i++; }
        }
        g_visible_rows = row_i + 1;
        goto after_list;
    }

    /* SenseMe 频道曲目视图：顶部标题 + 返回频道列表 */
    if (app->cat == CAT_SENSEME && app->sm_channel >= 0) {
        draw_textw(app, (pw_rect){LIST_X+20, LIST_Y, LIST_W-40, 40}, LIST_X+20, LIST_Y+16,
                   pw_sm_channel_name((pw_sm_channel)app->sm_channel), 17, PW_TEXT, WT_BOLD);
        char rs[64]; snprintf(rs, sizeof(rs), "%d 首 · 随机顺序", g_sm_n);
        draw_text_r(app, (pw_rect){LIST_X+20, LIST_Y, LIST_W-40, 40}, LIST_X+LIST_W-20, LIST_Y+19, rs, 12, PW_TEXT_DIM);
        g_back_btn = (pw_rect){LIST_X + LIST_W - 100, LIST_Y + 12, 84, 30};
        bool hbk = rect_contains(g_back_btn, app->win->mouse_x, app->win->mouse_y);
        pw_roundrect(c, g_back_btn, 6, hbk ? PW_PANEL3 : PW_PANEL2);
        draw_centeredw(app, g_back_btn, g_back_btn.x + g_back_btn.w/2, g_back_btn.y + 7,
                       "← 频道", 12, hbk ? PW_TEXT : PW_TEXT_DIM, WT_REG);
        draw_textw(app, (pw_rect){LIST_X+20, LIST_Y+46, LIST_W-40, 24}, LIST_X+20, LIST_Y+48,
                   "按风格与时段自动分组；不是设备的 12 TONE 结果，而是本程序自建特征分析。",
                   10, PW_TEXT_DARK, WT_REG);
    } else if (app->cat == CAT_PODCAST && app->show_index >= 0 &&
               app->show_index < app->dev->npodcast_shows) {
        /* 播客单集视图：顶部给一个返回节目列表的入口 */
        draw_textw(app, (pw_rect){LIST_X+20, LIST_Y, LIST_W-40, 40}, LIST_X+20, LIST_Y+16,
                   app->dev->podcast_shows[app->show_index].name, 17, PW_TEXT, WT_BOLD);
        g_back_btn = (pw_rect){LIST_X + LIST_W - 100, LIST_Y + 12, 84, 30};
        bool hbk = rect_contains(g_back_btn, app->win->mouse_x, app->win->mouse_y);
        pw_roundrect(c, g_back_btn, 6, hbk ? PW_PANEL3 : PW_PANEL2);
        draw_centeredw(app, g_back_btn, g_back_btn.x + g_back_btn.w/2, g_back_btn.y + 7,
                       "← 节目", 12, hbk ? PW_TEXT : PW_TEXT_DIM, WT_REG);
    } else {
        draw_textw(app, (pw_rect){LIST_X+20, LIST_Y, LIST_W-40, 40}, LIST_X+20, LIST_Y+16,
                   cat_names[app->cat], 17, PW_TEXT, WT_BOLD);
        char result[64]; snprintf(result, sizeof(result), "%d 项", g_nfiltered);
        draw_text_r(app, (pw_rect){LIST_X+20, LIST_Y, LIST_W-40, 40}, LIST_X+LIST_W-20, LIST_Y+19, result, 12, PW_TEXT_DIM);
    }

    bool sm_row_shift = (app->cat == CAT_SENSEME && app->sm_channel >= 0);
    int row_y = LIST_Y + (sm_row_shift ? 74 : 46);
    int available = LIST_H - (sm_row_shift ? 74 : 46);
    g_visible_rows = available / ITEM_H;
    if (g_visible_rows < 0) g_visible_rows = 0;
    /* 滚动缓动：目标值是 scroll，实际显示用滚动中的中间值，避免回滚时"跳" */
    {
        int target = app->scroll;
        int max_scroll = g_nfiltered - g_visible_rows;
        if (max_scroll < 0) max_scroll = 0;
        if (target > max_scroll) target = max_scroll;
        if (target < 0) target = 0;
        if (app->scroll_from == 0) app->scroll_from = (float)app->scroll;
        if ((int)app->scroll_from != target) {
            app->scroll_from += (target - (int)app->scroll_from) * 0.35f;
            if (fabsf(target - (int)app->scroll_from) < 0.5f) app->scroll_from = (float)target;
        } else {
            app->scroll_from = (float)target;
        }
        app->scroll = (int)app->scroll_from;
    }
    g_nrows = 0;
    for (int i = app->scroll; i < g_nfiltered && g_nrows < g_visible_rows; i++) {
        pw_track *t = g_filtered[i];
        pw_rect row = (pw_rect){LIST_X+12, row_y, LIST_W-24, ITEM_H-ROW_PAD};
        bool sel = i == app->selected;
        bool cur = pw_audio_current(app->audio) == t;
        /* 鼠标是否在本行：单一 hover 态，不再叠斑马纹 */
        bool hov = !sel && rect_contains(row, app->win->mouse_x, app->win->mouse_y);
        if (sel) {
            pw_roundrect(c, row, 8, PW_SEL);
            /* 选中左侧 3px 强调条 */
            pw_roundrect(c, (pw_rect){row.x, row.y + 8, 3, row.h - 16}, 2, PW_ACCENT);
        } else if (hov) {
            pw_roundrect(c, row, 8, PW_HOVER);
        }
        /* 封面缩略：真实封面图。只查缓存，未就绪则入队后台解码并先画占位 */
        pw_rect thumb = (pw_rect){row.x+10, row.y + (row.h-44)/2, 44, 44};
        int tw2 = 0, th2 = 0;
        const uint8_t *cv = pw_cover_peek(t, &tw2, &th2);
        if (!cv && !t->cover_ok) pw_cover_request(t);   /* 只入队，不阻塞 */
        if (cv && tw2 > 0 && th2 > 0) {
            /* 等比居中填充到 44x44 */
            int side = tw2 < th2 ? tw2 : th2;
            int offx = (tw2 - side) / 2, offy = (th2 - side) / 2;
            pw_blit_rgba_crop(c, cv, tw2, th2, offx, offy, side, thumb);
        } else {
            pw_roundrect(c, thumb, 6, cur ? PW_ACCENT2 : PW_PANEL3);
            int tcx = thumb.x + thumb.w/2, tcy = thumb.y + thumb.h/2;
            pw_fill(c, (pw_rect){tcx-2, tcy-9, 3, 18}, PW_TEXT_DARK);
            pw_fill(c, (pw_rect){tcx-2, tcy-9, 9, 3}, PW_TEXT_DARK);
            pw_roundrect(c, (pw_rect){tcx-6, tcy+5, 9, 7}, 3, PW_TEXT_DARK);
        }
        if (cur) draw_icon_play(app, thumb, 0xFFFFFFFF);
        char line1[256], line2[256];
        snprintf(line1, sizeof(line1), "%s", t->title ? t->title : t->filename);
        snprintf(line2, sizeof(line2), "%s  ·  %s", t->artist && t->artist[0] ? t->artist : "未知艺人",
                 t->album && t->album[0] ? t->album : "未知专辑");
        char e1[240], e2[240];
        int text_w = row.w - 200;
        pw_font_ellipsize_w(app->font, line1, 14, text_w, e1, sizeof(e1), WT_REG);
        pw_font_ellipsize_w(app->font, line2, 11, text_w, e2, sizeof(e2), WT_REG);
        draw_textw(app, row, row.x+64, row.y+9, e1, 14, cur ? PW_ACCENT : PW_TEXT, cur ? WT_BOLD : WT_REG);
        draw_textw(app, row, row.x+64, row.y+29, e2, 11, PW_TEXT_DIM, WT_REG);
        char dur[16];
        if (t->duration_ms > 0) pw_format_time(t->duration_ms, dur, sizeof(dur)); else snprintf(dur, sizeof(dur), "--:--");
        draw_text_r(app, row, row.x+row.w-14, row.y+10, dur, 11, PW_TEXT_DARK);
        if (t->lrc_path) draw_text_r(app, row, row.x+row.w-14, row.y+29, "LRC", 10, PW_GREEN);
        if (g_nrows < 32) {
            g_row_rects[g_nrows] = row;
            g_row_indices[g_nrows] = i;
        }
        g_nrows++;
        row_y += ITEM_H;
    }

    /* 空列表提示 */
    if (g_nfiltered == 0) {
        const char *msg = app->search[0] ? "没有匹配的曲目" : "媒体库为空";
        draw_centeredw(app, (pw_rect){LIST_X, LIST_Y+60, LIST_W, 80},
                       LIST_X + LIST_W/2, LIST_Y + 90, msg, 14, PW_TEXT_DARK, WT_REG);
    }

after_list:
    ;   /* 节目网格分支跳到这里，跳过单集列表渲染 */

    /* 视图切换淡入：用一层背景色覆盖列表区域，alpha 从 0.55 线性降到 0，
       看起来是"新视图淡入"，而不是瞬间跳变 */
    if (app->view_fade < 0.999f && app->fade_tick) {
        float t = (float)(now_ms() - app->fade_tick) / 140.0f;
        app->view_fade = t < 0 ? 0 : (t > 1 ? 1 : t);
        if (app->view_fade >= 0.999f) { app->fade_tick = 0; app->view_fade = 1.0f; }
        else {
            uint32_t a = (uint32_t)(255.0f * (1.0f - app->view_fade));
            pw_fill_alpha(c, (pw_rect){LIST_X, LIST_Y, LIST_W, LIST_H}, PW_BG, a);
        }
    }

    /* 滚动条：窄轨，仅在有溢出时出现 */
    if (g_visible_rows > 0 && g_nfiltered > g_visible_rows) {
        int sh = LIST_H * g_visible_rows / g_nfiltered;
        if (sh < 24) sh = 24;
        int sy2 = LIST_Y + (LIST_H - sh) * app->scroll / (g_nfiltered - g_visible_rows);
        pw_roundrect(c, (pw_rect){LIST_X+LIST_W-7, LIST_Y+2, 3, LIST_H-4}, 2, PW_PANEL3);
        pw_roundrect(c, (pw_rect){LIST_X+LIST_W-7, sy2, 3, sh}, 2, PW_TEXT_DARK);
    }

    /* ===== 右侧详情/歌词 ===== */
    if (DETAIL_W_ACTUAL > 0) {
    pw_fill(c, (pw_rect){DETAIL_X, DETAIL_Y, DETAIL_W_ACTUAL, DETAIL_H}, PW_PANEL);
    pw_fill(c, (pw_rect){DETAIL_X, DETAIL_Y, 1, DETAIL_H}, PW_LINE);
    }
    pw_track *cur = pw_audio_current(app->audio);
    if (DETAIL_W_ACTUAL > 0) {
    /* 封面：按可用宽度自适应，最大 200 */
    int cover_sz = DETAIL_W_ACTUAL - 56;
    if (cover_sz > 200) cover_sz = 200;
    if (cover_sz < 96) cover_sz = 96;
    pw_rect cover = (pw_rect){DETAIL_X + (DETAIL_W_ACTUAL-cover_sz)/2, DETAIL_Y+18, cover_sz, cover_sz};
    if (app->audio->cover_rgba) {
        pw_blit_rgba(c, app->audio->cover_rgba, app->audio->cover_w, app->audio->cover_h, cover);
    } else {
        pw_roundrect(c, cover, 12, PW_PANEL3);
        draw_centered(app, cover, cover.x+cover.w/2, cover.y + cover_sz/2 - 26, "♪", 52, PW_TEXT_DARK);
    }
    int ty = DETAIL_Y + 18 + cover_sz + 16;
    if (cur) {
        char t1[256], t2[256], t3[256];
        snprintf(t1, sizeof(t1), "%s", cur->title ? cur->title : cur->filename);
        snprintf(t2, sizeof(t2), "%s", cur->artist && cur->artist[0] ? cur->artist : "未知艺人");
        snprintf(t3, sizeof(t3), "%s", cur->album && cur->album[0] ? cur->album : "未知专辑");
        char e1[240]; pw_font_ellipsize_w(app->font, t1, 15, DETAIL_W_ACTUAL-32, e1, sizeof(e1), WT_BOLD);
        draw_centeredw(app, (pw_rect){DETAIL_X, 0, DETAIL_W_ACTUAL, DETAIL_H}, DETAIL_X+DETAIL_W_ACTUAL/2, ty, e1, 15, PW_TEXT, WT_BOLD);
        char e2[240]; pw_font_ellipsize_w(app->font, t2, 12, DETAIL_W_ACTUAL-32, e2, sizeof(e2), WT_REG);
        draw_centered(app, (pw_rect){DETAIL_X, 0, DETAIL_W_ACTUAL, DETAIL_H}, DETAIL_X+DETAIL_W_ACTUAL/2, ty+24, e2, 12, PW_TEXT_DIM);
        char e3[240]; pw_font_ellipsize(app->font, t3, 11, DETAIL_W_ACTUAL-32, e3, sizeof(e3));
        draw_centered(app, (pw_rect){DETAIL_X, 0, DETAIL_W_ACTUAL, DETAIL_H}, DETAIL_X+DETAIL_W_ACTUAL/2, ty+42, e3, 11, PW_TEXT_DARK);
    }
    /* 歌词区 */
    int lyr_y = ty + 70;
    if (lyr_y < DETAIL_Y + 320) lyr_y = DETAIL_Y + 320;
    pw_fill(c, (pw_rect){DETAIL_X+16, lyr_y, DETAIL_W_ACTUAL-32, 1}, PW_LINE);
    draw_textw(app, (pw_rect){DETAIL_X+16, lyr_y, DETAIL_W_ACTUAL-32, 28}, DETAIL_X+16, lyr_y+8,
              cur && cur->lrc_path ? "歌词" : "暂无歌词", 11, PW_TEXT_DARK, WT_BOLD);
    if (app->lyrics && app->lyrics->n > 0) {
        int active = pw_lyrics_index_at(app->lyrics, app->audio->position_ms);
        int show = active - app->lyrics_scroll;
        if (show < 0) { app->lyrics_scroll = active; show = 0; }
        if (show > 5) { app->lyrics_scroll = active - 5; show = 5; }
        int ly = lyr_y + 32;
        for (int k = 0; k < 6 && show + k < app->lyrics->n; k++) {
            int li = show + k;
            char e[256];
            const char *txt = app->lyrics->lines[li].text;
            pw_font_ellipsize_w(app->font, txt, 12, DETAIL_W_ACTUAL-40, e, sizeof(e), li == active ? WT_BOLD : WT_REG);
            uint32_t col = (li == active) ? PW_ACCENT : (li < active ? PW_TEXT_DARK : PW_TEXT_DIM);
            draw_textw(app, (pw_rect){DETAIL_X+20, ly, DETAIL_W_ACTUAL-40, 22},
                      DETAIL_X + 20 + (li == active ? 6 : 0), ly, e, 12, col, li == active ? WT_BOLD : WT_REG);
            ly += 24;
        }
        /* 上一行/下一行按钮 */
        g_lyric_prev = (pw_rect){DETAIL_X+DETAIL_W_ACTUAL-70, lyr_y+4, 24, 20};
        g_lyric_next = (pw_rect){DETAIL_X+DETAIL_W_ACTUAL-40, lyr_y+4, 24, 20};
        draw_text(app, g_lyric_prev, g_lyric_prev.x+7, g_lyric_prev.y+3, "↑", 13, PW_TEXT_DIM);
        draw_text(app, g_lyric_next, g_lyric_next.x+7, g_lyric_next.y+3, "↓", 13, PW_TEXT_DIM);
    } else {
        g_lyric_prev = g_lyric_next = (pw_rect){0,0,0,0};
    }
    } else {
        g_lyric_prev = g_lyric_next = (pw_rect){0,0,0,0};
    }

    /* ===== 底部播放栏 =====
       两行结构：上一行封面/曲名/播放控件/音量，下一行进度条与时间。
       旧版把进度条放在控件所在的一行（x 从 104 跨过居中的播放按钮），
       与 prev/play/next 重叠，这里上下分层后不再相交。 */
    int py = H - NOWPLAY_H;
    pw_fill(c, (pw_rect){0, py, W, NOWPLAY_H}, PW_PANEL2);
    pw_fill(c, (pw_rect){0, py, W, 1}, PW_LINE);
    /* 上一行：小封面 + 曲名 */
    pw_rect mini = (pw_rect){16, py+8, 60, 60};
    if (app->audio->cover_rgba) pw_blit_rgba(c, app->audio->cover_rgba, app->audio->cover_w, app->audio->cover_h, mini);
    else pw_roundrect(c, mini, 8, PW_PANEL3);
    if (cur) {
        char t1[200]; snprintf(t1, sizeof(t1), "%s", cur->title ? cur->title : cur->filename);
        char e1[180]; pw_font_ellipsize_w(app->font, t1, 13, 200, e1, sizeof(e1), WT_BOLD);
        draw_textw(app, (pw_rect){90, py, 210, 40}, 90, py+12, e1, 13, PW_TEXT, WT_BOLD);
        char t2[200]; snprintf(t2, sizeof(t2), "%s", cur->artist && cur->artist[0] ? cur->artist : "");
        char e2[180]; pw_font_ellipsize(app->font, t2, 11, 200, e2, sizeof(e2));
        draw_text(app, (pw_rect){90, py, 210, 40}, 90, py+33, e2, 11, PW_TEXT_DIM);
    }
    /* 播放控制：居中，压在上一行内（进度条已挪到下一行，互不重叠） */
    int cx = W/2;
    g_prev_btn = (pw_rect){cx-80, py+12, 36, 36};
    g_play_btn = (pw_rect){cx-24, py+6, 48, 48};
    g_next_btn = (pw_rect){cx+44, py+12, 36, 36};
    bool h_prev = rect_contains(g_prev_btn, app->win->mouse_x, app->win->mouse_y);
    bool h_next = rect_contains(g_next_btn, app->win->mouse_x, app->win->mouse_y);
    bool h_play = rect_contains(g_play_btn, app->win->mouse_x, app->win->mouse_y);
    if (h_prev || h_next) {
        pw_roundrect(c, (pw_rect){(h_prev ? g_prev_btn : g_next_btn).x - 2,
                                  (h_prev ? g_prev_btn : g_next_btn).y - 2, 40, 40}, 20, PW_PANEL3);
    }
    draw_icon_prevnext(app, g_prev_btn, h_prev ? PW_TEXT : PW_TEXT_DIM, false);
    pw_roundrect(c, g_play_btn, 24, h_play ? PW_ACCENT2 : PW_ACCENT);
    if (app->audio->playing) draw_icon_pause(app, g_play_btn, 0xFFFFFFFF);
    else draw_icon_play(app, g_play_btn, 0xFFFFFFFF);
    draw_icon_prevnext(app, g_next_btn, h_next ? PW_TEXT : PW_TEXT_DIM, true);

    /* 音量：右上一行，与播放控件行不重叠 */
    g_vol_slider = (pw_rect){W-268, py+18, 140, 4};
    draw_volume_icon(app, W-296, py+15, PW_TEXT_DIM);
    pw_roundrect(c, g_vol_slider, 2, PW_PANEL3);
    pw_roundrect(c, (pw_rect){g_vol_slider.x, g_vol_slider.y, g_vol_slider.w*app->audio->volume/100, 4}, 2, PW_ACCENT);
    char volstr[16]; snprintf(volstr, sizeof(volstr), "%d%%", app->audio->volume);
    draw_text_rw(app, (pw_rect){W-104, py+12, 84, 20}, W-20, py+14, volstr, 11, PW_TEXT_DIM, WT_REG);

    /* 下一行：进度条 + 时间（控件在这一行没有任何矩形，不再重叠） */
    int seek_x = 90;
    int seek_w = W - seek_x - 300;
    if (seek_w < 160) seek_w = 160;
    if (seek_w > 620) seek_w = 620;
    g_seek_bar = (pw_rect){seek_x, py+78, seek_w, 4};
    pw_roundrect(c, g_seek_bar, 2, PW_PANEL3);
    int dur = cur ? cur->duration_ms : 0;
    float prog = dur > 0 ? (float)app->audio->position_ms / dur : 0;
    if (prog < 0) prog = 0;
    if (prog > 1) prog = 1;
    pw_roundrect(c, (pw_rect){g_seek_bar.x, g_seek_bar.y, (int)(g_seek_bar.w*prog), 4}, 2, PW_ACCENT);
    /* 拖拽手柄：仅在 hover 附近或播放时显示小圆点 */
    int hx = g_seek_bar.x + (int)(g_seek_bar.w*prog);
    bool h_seek = rect_contains((pw_rect){g_seek_bar.x, g_seek_bar.y-8, g_seek_bar.w, 16},
                                app->win->mouse_x, app->win->mouse_y);
    if (dur > 0)
        pw_roundrect(c, (pw_rect){hx-5, g_seek_bar.y-3 + (h_seek ? 0 : 1), 10, 10}, 5, h_seek ? PW_ACCENT : PW_TEXT);
    char curtime[16], tottime[16];
    pw_format_time(app->audio->position_ms, curtime, sizeof(curtime));
    pw_format_time(dur, tottime, sizeof(tottime));
    draw_text(app, (pw_rect){seek_x, py+62, 70, 16}, seek_x, py+62, curtime, 10, PW_TEXT_DIM);
    draw_text_r(app, (pw_rect){seek_x+seek_w-70, py+62, 70, 16}, seek_x+seek_w, py+62, tottime, 10, PW_TEXT_DIM);

    /* 通知条（导入/同步结果） */
    if (app->notice[0] && (int)time(NULL) < app->notice_until) {
        char disp[512]; snprintf(disp, sizeof(disp), "%s", app->notice);
        int tw = 0; pw_font_measure(app->font, disp, 12, &tw, NULL);
        int bw = tw + 40;
        int bx = W/2 - bw/2, by = H - NOWPLAY_H - 28;
        pw_roundrect(c, (pw_rect){bx, by, bw, 24}, 8, 0xF818222E);
        pw_rect_stroke(c, (pw_rect){bx, by, bw, 24}, PW_ACCENT, 1);
        draw_text(app, (pw_rect){bx, by, bw, 24}, bx + 18, by+5, disp, 12, PW_TEXT);
    }

    /* 设置已移到独立 Wayland 窗口（settings.c），主界面不再画遮罩 */

    /* 快捷键提示 */
    if (app->show_help) {
        pw_rect box = (pw_rect){W/2-250, H/2-150, 500, 300};
        pw_roundrect(c, box, 12, 0xF818222E);
        pw_rect_stroke(c, box, PW_ACCENT, 1);
        draw_centered(app, box, W/2, box.y+24, "快捷键", 20, PW_TEXT);
        const char *helps[] = {
            "空格  播放/暂停", "← / →  上一首 / 下一首",
            "↑ / ↓  列表上下选择", "Enter  播放选中曲目",
            "/  聚焦搜索框", "Esc  关闭本窗口 / 退出搜索",
            "鼠标滚轮  滚动列表", "点击封面区  切换歌词滚动"
        };
        int hy = box.y + 70;
        for (size_t i = 0; i < sizeof(helps)/sizeof(helps[0]); i++) {
            draw_text(app, box, box.x+40, hy, helps[i], 13, PW_TEXT_DIM);
            hy += 26;
        }
    }
}

/* ---------------- 点击处理 ---------------- */
void pw_ui_on_click(pw_app *app, int x, int y) {
    /* 帮助层：点任意处关闭 */
    if (app->show_help) { app->show_help = false; return; }
    /* 侧栏工具区：同步按钮在离线/本机媒体库时给出明确提示，不误触发同步 */
    if (rect_contains(g_sync_toggle, x, y)) {
        pw_sync_set_enabled(!pw_sync_enabled());
        snprintf(app->notice, sizeof(app->notice), "自动同步已%s", pw_sync_enabled() ? "开启" : "关闭");
        app->notice_until = (int)time(NULL) + 5;
        return;
    }
    if (rect_contains(g_sync_now, x, y)) {
        const char *lib = pw_sync_library();
        if (app->dev->local) {
            snprintf(app->notice, sizeof(app->notice), "WALKMAN 未连接，无法同步；当前显示的是本机媒体库");
            app->notice_until = (int)time(NULL) + 6;
            return;
        }
        if (!lib || !lib[0]) {
            snprintf(app->notice, sizeof(app->notice), "请先用命令行设置媒体库：powernwz --set-library <路径>");
        } else {
            char err[256] = {0};
            int rc = pw_sync_run(lib, app->dev->root, err, sizeof(err));
            snprintf(app->notice, sizeof(app->notice), "同步%s%s", rc == 0 ? "完成" : "失败", rc == 0 ? "" : err);
            pw_reload_media(app, false);
        }
        app->notice_until = (int)time(NULL) + 8;
        return;
    }
    if (rect_contains(g_settings_btn, x, y)) {
        extern void pw_settings_open(pw_app *app);
        pw_settings_open(app);
        return;
    }
    if (rect_contains(g_studio_btn, x, y)) {
        extern void pw_studio_ui_open(pw_app *app);
        if (app->studio_show) pw_studio_ui_close(app);
        else pw_studio_ui_open(app);
        return;
    }
    if (rect_contains(g_manual_btn, x, y)) {
        /* 说明书 = 索尼官方帮助指南，直接在浏览器打开，不在程序里自建一份 */
        pw_open_official_guide(app->dev->model);
        snprintf(app->notice, sizeof(app->notice), "已在浏览器打开索尼官方帮助指南");
        app->notice_until = (int)time(NULL) + 5;
        return;
    }
    /* 播客 / SenseMe：返回上一级列表 */
    if (rect_contains(g_back_btn, x, y)) {
        if (app->cat == CAT_SENSEME) app->sm_channel = -1;
        else app->show_index = -1;
        app->selected = 0;
        app->scroll = 0;
        app->scroll_from = 0;
        view_fade(app);
        return;
    }
    /* SenseMe：频道网格点击（含"所有歌曲随机"） */
    if (app->cat == CAT_SENSEME && app->sm_channel < 0) {
        if (rect_contains(g_sm_rescan, x, y)) {
            pw_sm_reset(app->dev->tracks, app->dev->ntracks);
            snprintf(app->notice, sizeof(app->notice), "已清空分析缓存，重新分析 %d 首", app->dev->ntracks);
            app->notice_until = (int)time(NULL) + 6;
            return;
        }
        for (int k = 0; k < g_sm_nrows; k++) {
            if (rect_contains(g_sm_row_rects[k], x, y)) {
                int ch = g_sm_row_indices[k];
                if (pw_sm_channel_count(app->dev->tracks, app->dev->ntracks, (pw_sm_channel)ch) == 0) {
                    snprintf(app->notice, sizeof(app->notice), "「%s」里还没有匹配的曲目",
                             pw_sm_channel_name((pw_sm_channel)ch));
                    app->notice_until = (int)time(NULL) + 5;
                    return;
                }
                app->sm_channel = ch;
                app->selected = 0;
                app->scroll = 0;
                app->scroll_from = 0;
                view_fade(app);
                return;
            }
        }
        /* 注意：这里不能 return。侧栏（切分类）的命中判断在下面，
           早退会把侧栏点击吞掉，用户就"切不出 SenseMe"了。落到下面继续判。 */
    }
    /* 节目网格点击：进入该节目 */
    if (app->cat == CAT_PODCAST && app->show_index < 0 && app->dev->npodcast_shows > 0) {
        for (int k = 0; k < g_nrows; k++) {
            if (rect_contains(g_row_rects[k], x, y)) {
                app->show_index = g_row_indices[k];
                app->selected = 0;
                app->scroll = 0;
                app->scroll_from = 0;
                view_fade(app);
                return;
            }
        }
    }

    /* 侧栏 */
    for (int i = 0; i < CAT_COUNT; i++) {
        if (rect_contains(g_side_items[i], x, y)) {
            app->cat = i; app->selected = 0; app->scroll = 0;
            app->scroll_from = 0;
            app->show_index = -1;   /* 切分类时退回节目列表 */
            app->sm_channel = -1;   /* SenseMe 退回频道网格 */
            // 切换类别时重载歌词（由 main 在下一帧处理）
            return;
        }
    }
    /* 搜索框 */
    if (rect_contains(g_search_box, x, y)) { app->focus = UI_FOCUS_SEARCH; return; }
    /* 列表行 */
    for (int k = 0; k < g_nrows; k++) {
        if (rect_contains(g_row_rects[k], x, y)) {
            int idx = g_row_indices[k];
            app->selected = idx;
            if (idx >= 0 && idx < g_nfiltered) {
                pw_track *t = g_filtered[idx];
                /* 找到在音频队列中的位置 */
                int qi = -1;
                for (int q = 0; q < app->audio->nqueue; q++)
                    if (app->audio->queue[q] == t) { qi = q; break; }
                if (qi >= 0) { app->audio->cur = qi; app->audio->position_ms = 0; }
                else { pw_audio_set_queue(app->audio, g_filtered, g_nfiltered, idx); }
                pw_audio_play(app->audio);
                pw_audio_load_cover(app->audio, t);
            }
            return;
        }
    }
    /* 播放控制 */
    if (rect_contains(g_play_btn, x, y)) { pw_audio_toggle(app->audio); return; }
    if (rect_contains(g_prev_btn, x, y)) { pw_audio_prev(app->audio); return; }
    if (rect_contains(g_next_btn, x, y)) { pw_audio_next(app->audio); return; }
    /* 进度条 */
    if (rect_contains((pw_rect){g_seek_bar.x, g_seek_bar.y-10, g_seek_bar.w, 26}, x, y)) {
        pw_track *t = pw_audio_current(app->audio);
        if (t && t->duration_ms > 0) {
            float f = (float)(x - g_seek_bar.x) / g_seek_bar.w;
            pw_audio_seek(app->audio, (int)(f * t->duration_ms));
        }
        return;
    }
    /* 音量 */
    if (rect_contains((pw_rect){g_vol_slider.x, g_vol_slider.y-10, g_vol_slider.w, 28}, x, y)) {
        int v = (x - g_vol_slider.x) * 100 / g_vol_slider.w;
        pw_audio_set_volume(app->audio, v);
        return;
    }
    /* 歌词滚动 */
    if (rect_contains(g_lyric_prev, x, y)) { if (app->lyrics_scroll > 0) app->lyrics_scroll--; return; }
    if (rect_contains(g_lyric_next, x, y)) { if (app->lyrics) { int a = pw_lyrics_index_at(app->lyrics, app->audio->position_ms); if (app->lyrics_scroll < a) app->lyrics_scroll++; } return; }
    /* 详情封面点击：显示帮助 */
    if (rect_contains((pw_rect){DETAIL_X, DETAIL_Y, DETAIL_W, 320}, x, y)) { app->show_help = true; return; }
    app->focus = UI_FOCUS_NONE;
}

void pw_ui_on_scroll(pw_app *app, int dy) {
    int mx = app->win->mouse_x, my = app->win->mouse_y;
    /* 弹层优先拦截，避免背后列表跟着滚 */
    if (app->show_help) return;

    if (rect_contains((pw_rect){LIST_X, LIST_Y, LIST_W, LIST_H}, mx, my)) {
        app->scroll += dy * 3;
        /* 夹紧到合法范围，避免越界累积导致"回滚还停在底部" */
        int max_scroll = g_nfiltered - g_visible_rows;
        if (max_scroll < 0) max_scroll = 0;
        if (app->scroll > max_scroll) app->scroll = max_scroll;
        if (app->scroll < 0) app->scroll = 0;
        /* 滚轮同步选中项，保证键盘与鼠标操作同一行 */
        int shown = app->scroll + g_visible_rows - 1;
        if (app->selected < app->scroll) app->selected = app->scroll;
        if (app->selected > shown) app->selected = shown;
    } else if (DETAIL_W_ACTUAL > 0 &&
               rect_contains((pw_rect){DETAIL_X, DETAIL_Y, DETAIL_W_ACTUAL, DETAIL_H}, mx, my)) {
        if (app->lyrics_scroll + dy >= 0) app->lyrics_scroll += dy;
    } else if (rect_contains((pw_rect){0, HEADER_H, SIDEBAR_W, LIST_H}, mx, my)) {
        /* 侧栏滚动无效，忽略 */
        (void)dy;
    }
}

void pw_ui_on_key(pw_app *app, uint32_t sym, const char *text) {
    /* 搜索框输入 */
    if (app->focus == UI_FOCUS_SEARCH) {
        if (sym == 0xFF1B) { app->focus = UI_FOCUS_NONE; return; } /* Esc */
        if (sym == 0xFF0D) { /* Enter: 播放第一条结果 */
            app->focus = UI_FOCUS_NONE;
            if (g_nfiltered > 0) {
                pw_track *t = g_filtered[0];
                pw_audio_set_queue(app->audio, g_filtered, g_nfiltered, 0);
                pw_audio_play(app->audio);
                pw_audio_load_cover(app->audio, t);
            }
            return;
        }
        if (sym == 0xFF08) { /* Backspace */
            size_t n = strlen(app->search);
            if (n) app->search[n-1] = 0;
            app->selected = 0; app->scroll = 0;
            return;
        }
        if (text && text[0]) {
            size_t n = strlen(app->search);
            if (n + strlen(text) < sizeof(app->search)) {
                strcat(app->search, text);
                app->selected = 0; app->scroll = 0;
            }
        }
        return;
    }
    /* 全局快捷键 */
    switch (sym) {
        case 0x20: pw_audio_toggle(app->audio); break; /* space */
        case 0xFF51: pw_audio_prev(app->audio); break; /* Left */
        case 0xFF53: pw_audio_next(app->audio); break; /* Right */
        case 0xFF52: /* Up */
            if (app->selected > 0) app->selected--;
            if (app->selected < app->scroll) app->scroll = app->selected;
            break;
        case 0xFF54: /* Down */
            if (app->selected < g_nfiltered - 1) app->selected++;
            if (app->selected >= app->scroll + g_visible_rows) app->scroll = app->selected - g_visible_rows + 1;
            break;
        case 0xFF0D: { /* Enter */
            if (app->selected >= 0 && app->selected < g_nfiltered) {
                pw_track *t = g_filtered[app->selected];
                pw_audio_set_queue(app->audio, g_filtered, g_nfiltered, app->selected);
                pw_audio_play(app->audio);
                pw_audio_load_cover(app->audio, t);
            }
            break;
        }
        case 0x002F: app->focus = UI_FOCUS_SEARCH; break; /* / */
        case 0xFF1B: /* Esc */
            if (app->show_help) app->show_help = false;
            else app->search[0] = 0;
            break;
        case 0x003F: app->show_help = !app->show_help; break; /* ? */
        case 0xFFC8: /* F11 最大化切换 */
            if (app->win->maximized) xdg_toplevel_unset_maximized(app->win->toplevel);
            else xdg_toplevel_set_maximized(app->win->toplevel);
            break;
        case 0xFFBF: /* F2：保留当前强调色，切换深色/浅色底 */
            pw_theme_toggle_base();
            pw_invalidate_main();
            break;
        case 0xFF09: break; /* Tab */
        default: break;
    }
}
