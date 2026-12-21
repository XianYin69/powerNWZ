#include "pw.h"
#include "xdg-shell-client-protocol.h"
#include "sync.h"
#include "manuals.h"
#include "transcode.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>

/* 布局 */
/* 布局按窗口实时逻辑尺寸计算，支持最大化/resize */
#define VW          (app->win->width)
#define VH          (app->win->height)
#define LIST_X      (SIDEBAR_W)
#define LIST_Y      (HEADER_H)
#define LIST_W      (VW - SIDEBAR_W - 330)
#define LIST_H      (VH - HEADER_H - NOWPLAY_H)
#define DETAIL_X    (VW - 330)
#define DETAIL_Y    (HEADER_H)
#define DETAIL_W    330
#define DETAIL_H    (VH - HEADER_H - NOWPLAY_H)

/* 控件命中区域（渲染时填充，点击时读取） */
static pw_rect g_search_box;
static pw_rect g_play_btn, g_prev_btn, g_next_btn, g_vol_slider, g_seek_bar;
static pw_rect g_side_items[CAT_COUNT];
static pw_rect g_row_rects[32];
static int g_row_indices[32];   /* 每行对应的 g_filtered 下标 */
static int g_nrows = 0;
static pw_rect g_lyric_prev, g_lyric_next;
static pw_rect g_sync_toggle, g_sync_now, g_manual_btn, g_settings_btn;
static pw_rect g_manual_prev, g_manual_next, g_manual_scroll_up, g_manual_scroll_dn;
static pw_rect g_lib_box, g_browse_btn, g_set_sync, g_set_vol, g_set_trans, g_set_manual;
static int g_visible_rows = 0;

static const char *cat_names[CAT_COUNT] = {
    "所有曲目", "音乐", "播客", "最近播放", "收藏"
};

static pw_track **current_list(pw_app *app, int *n) {
    switch (app->cat) {
        case CAT_MUSIC:    *n = app->dev->ntracks;   return app->dev->tracks;
        case CAT_PODCAST:  *n = app->dev->npodcasts; return app->dev->podcasts;
        case CAT_RECENT:   *n = app->dev->nrecent;   return app->dev->recent;
        case CAT_FAVORITE: *n = 0;                    return NULL;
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
    int n = 0;
    pw_track **list = current_list(app, &n);
    g_nfiltered = 0;
    for (int i = 0; i < n && g_nfiltered < 512; i++)
        if (matches_search(app, list[i])) g_filtered[g_nfiltered++] = list[i];
}

static int ui_scale(pw_app *app) { return app->win->canvas.scale > 0 ? app->win->canvas.scale : 1; }

static void draw_text(pw_app *app, pw_rect clip, int x, int y, const char *text, int size, uint32_t color) {
    int s = ui_scale(app);
    pw_rect pc = { clip.x*s, clip.y*s, clip.w*s, clip.h*s };
    pw_font_draw(app->font, app->win->canvas.px, app->win->canvas.stride,
                 app->win->canvas.w, app->win->canvas.h, pc, x*s, y*s, text, size*s, color);
}

static void draw_text_r(pw_app *app, pw_rect clip, int right, int y, const char *text, int size, uint32_t color) {
    int tw = 0; pw_font_measure(app->font, text, size, &tw, NULL);
    draw_text(app, clip, right - tw, y, text, size, color);
}

static void draw_centered(pw_app *app, pw_rect clip, int cx, int y, const char *text, int size, uint32_t color) {
    int tw = 0; pw_font_measure(app->font, text, size, &tw, NULL);
    draw_text(app, clip, cx - tw/2, y, text, size, color);
}

/* 图标：用纯几何绘制 */
static void draw_icon_play(pw_app *app, pw_rect r, uint32_t color) {
    pw_canvas *c = &app->win->canvas;
    int cx = r.x + r.w/2 - 2, cy = r.y + r.h/2;
    int hh = r.h / 3;
    for (int y = -hh; y <= hh; y++) {
        int w = (int)((double)(hh - abs(y)) * 1.1);
        if (w < 1) w = 1;
        pw_fill(c, (pw_rect){cx, cy + y, w, 1}, color);
    }
}

static void draw_icon_pause(pw_app *app, pw_rect r, uint32_t color) {
    pw_canvas *c = &app->win->canvas;
    int cx = r.x + r.w/2, cy = r.y + r.h/2;
    pw_fill(c, (pw_rect){cx - 7, cy - 8, 5, 16}, color);
    pw_fill(c, (pw_rect){cx + 2, cy - 8, 5, 16}, color);
}

static void draw_icon_prevnext(pw_app *app, pw_rect r, uint32_t color, bool next) {
    pw_canvas *c = &app->win->canvas;
    int cx = r.x + r.w/2, cy = r.y + r.h/2;
    for (int y = -8; y <= 8; y++) {
        int w = 8 - abs(y) / 2;
        if (next) pw_fill(c, (pw_rect){cx - 6, cy + y, w, 1}, color);
        else pw_fill(c, (pw_rect){cx + 6 - w, cy + y, w, 1}, color);
    }
    pw_fill(c, (pw_rect){next ? cx+3 : cx-8, cy - 8, 4, 16}, color);
}

static void draw_icon_search(pw_app *app, int x, int y, uint32_t color) {
    pw_canvas *c = &app->win->canvas;
    /* 圆 */
    for (int a = 0; a < 360; a += 10) {
        double rad = a * 3.14159 / 180;
        int px = x + 5 + (int)(5 * cos(rad));
        int py = y + 5 + (int)(5 * sin(rad));
        pw_fill(c, (pw_rect){px, py, 1, 1}, color);
    }
    for (int i = 0; i < 5; i++) pw_fill(c, (pw_rect){x + 9 + i, y + 9 + i, 1, 1}, color);
}

static void draw_volume_icon(pw_app *app, int x, int y, uint32_t color) {
    pw_canvas *c = &app->win->canvas;
    pw_fill(c, (pw_rect){x, y+3, 4, 8}, color);
    pw_fill(c, (pw_rect){x+4, y+1, 3, 12}, color);
    for (int i = 0; i < 3; i++)
        for (int k = 0; k <= i*2; k++)
            pw_fill(c, (pw_rect){x+8+i*4, y+6-k, 1, 1+2*k}, color);
}

/* ---------------- 渲染 ---------------- */
void pw_ui_render(pw_app *app) {
    pw_canvas *c = &app->win->canvas;
    int W = app->win->width, H = app->win->height;
    pw_fill(c, (pw_rect){0, 0, W, H}, PW_BG);

    /* ===== 顶栏 ===== */
    pw_fill(c, (pw_rect){0, 0, W, HEADER_H}, PW_PANEL);
    pw_fill(c, (pw_rect){0, HEADER_H-1, W, 1}, PW_LINE);
    /* logo 方块 */
    pw_roundrect(c, (pw_rect){24, 20, 52, 52}, 12, PW_ACCENT);
    draw_centered(app, (pw_rect){24, 20, 52, 52}, 50, 34, "W", 26, 0xFFFFFFFF);
    draw_text(app, (pw_rect){88, 0, 300, HEADER_H}, 88, 22, "powerWALKMAN", 22, PW_TEXT);
    char sub[256];
    snprintf(sub, sizeof(sub), "%s  ·  %s", app->dev->marketing[0] ? app->dev->marketing : app->dev->model,
             app->dev->connected ? "已连接" : "未连接");
    draw_text(app, (pw_rect){88, 0, 460, HEADER_H}, 88, 52, sub, 13, PW_TEXT_DIM);

    /* 搜索框 */
    g_search_box = (pw_rect){W - 360, 26, 250, 38};
    pw_roundrect(c, g_search_box, 8, app->focus == UI_FOCUS_SEARCH ? PW_PANEL3 : PW_PANEL2);
    pw_rect_stroke(c, g_search_box, app->focus == UI_FOCUS_SEARCH ? PW_ACCENT : PW_LINE, 1);
    draw_icon_search(app, g_search_box.x + 12, g_search_box.y + 11, PW_TEXT_DIM);
    char sdisp[280];
    snprintf(sdisp, sizeof(sdisp), "%s", app->search);
    draw_text(app, (pw_rect){g_search_box.x+32, g_search_box.y, g_search_box.w-40, g_search_box.h},
              g_search_box.x + 32, g_search_box.y + 10,
              sdisp[0] ? sdisp : "搜索曲目、艺人、专辑…",
              13, sdisp[0] ? PW_TEXT : PW_TEXT_DARK);
    if (app->focus == UI_FOCUS_SEARCH) {
        int tw = 0; pw_font_measure(app->font, sdisp, 13, &tw, NULL);
        pw_fill(c, (pw_rect){g_search_box.x+32+tw, g_search_box.y+9, 1, 20}, PW_ACCENT);
    }

    /* 设备状态灯：连接绿，离线灰 */
    pw_roundrect(c, (pw_rect){W - 92, 32, 12, 12}, 6, app->dev->connected ? PW_GREEN : PW_TEXT_DARK);
    draw_text(app, (pw_rect){W-200, 0, 100, HEADER_H}, W - 74, 30, "WALKMAN", 12, PW_TEXT_DIM);
    char cap[64]; pw_format_size(app->dev->used_bytes, cap, sizeof(cap));
    char tot[64]; pw_format_size(app->dev->capacity_bytes, tot, sizeof(tot));
    char capstr[160]; snprintf(capstr, sizeof(capstr), "%s / %s", cap, tot);
    draw_text_r(app, (pw_rect){W-200, 0, 100, HEADER_H}, W - 20, 52, capstr, 11, PW_TEXT_DARK);

    /* ===== 侧边栏 ===== */
    pw_fill(c, (pw_rect){0, HEADER_H, SIDEBAR_W, H - HEADER_H}, PW_PANEL);
    pw_fill(c, (pw_rect){SIDEBAR_W-1, HEADER_H, 1, H-HEADER_H}, PW_LINE);
    draw_text(app, (pw_rect){24, HEADER_H, SIDEBAR_W-40, 40}, 24, HEADER_H+20, "媒体库", 12, PW_TEXT_DARK);
    int sy = HEADER_H + 58;
    for (int i = 0; i < CAT_COUNT; i++) {
        g_side_items[i] = (pw_rect){12, sy, SIDEBAR_W-24, 44};
        bool active = (int)app->cat == i;
        if (active) {
            pw_roundrect(c, g_side_items[i], 8, PW_PANEL3);
            pw_fill(c, (pw_rect){12, sy, 3, 44}, PW_ACCENT);
        }
        draw_text(app, g_side_items[i], 30, sy+13, cat_names[i], 14, active ? PW_TEXT : PW_TEXT_DIM);
        char cnt[16];
        int n = 0;
        if (i == CAT_MUSIC) n = app->dev->ntracks;
        else if (i == CAT_PODCAST) n = app->dev->npodcasts;
        else if (i == CAT_RECENT) n = app->dev->nrecent;
        else if (i == CAT_ALL) n = app->dev->ntracks + app->dev->npodcasts;
        snprintf(cnt, sizeof(cnt), "%d", n);
        draw_text_r(app, g_side_items[i], SIDEBAR_W-24, sy+14, cnt, 12, active ? PW_ACCENT : PW_TEXT_DARK);
        sy += 52;
    }
    /* 侧栏底部：工具区（同步 / 说明书 / 设置） */
    int tool_y = H - 258;
    pw_fill(c, (pw_rect){16, tool_y, SIDEBAR_W-32, 1}, PW_LINE);
    draw_text(app, (pw_rect){24, tool_y, SIDEBAR_W-40, 24}, 24, tool_y+8, "工具", 12, PW_TEXT_DARK);
    /* 同步开关 */
    g_sync_toggle = (pw_rect){20, tool_y+28, SIDEBAR_W-40, 36};
    bool syn = pw_sync_enabled();
    pw_roundrect(c, g_sync_toggle, 8, syn ? PW_PANEL3 : PW_PANEL2);
    draw_text(app, g_sync_toggle, 30, g_sync_toggle.y+10, "自动同步", 13, syn ? PW_TEXT : PW_TEXT_DIM);
    /* 开关滑块 */
    pw_roundrect(c, (pw_rect){g_sync_toggle.x+g_sync_toggle.w-46, g_sync_toggle.y+10, 34, 16}, 8, syn ? PW_GREEN : PW_TEXT_DARK);
    pw_roundrect(c, (pw_rect){g_sync_toggle.x+g_sync_toggle.w-(syn?26:46), g_sync_toggle.y+8, 20, 20}, 10, 0xFFFFFFFF);
    /* 立即同步 + 说明书 */
    g_sync_now = (pw_rect){20, tool_y+70, (SIDEBAR_W-48)/2, 34};
    g_manual_btn = (pw_rect){20+(SIDEBAR_W-48)/2+8, tool_y+70, (SIDEBAR_W-48)/2, 34};
    pw_roundrect(c, g_sync_now, 8, PW_PANEL2);
    pw_roundrect(c, g_manual_btn, 8, PW_PANEL2);
    draw_centered(app, g_sync_now, g_sync_now.x+g_sync_now.w/2, g_sync_now.y+9, "立即同步", 12, PW_TEXT_DIM);
    draw_centered(app, g_manual_btn, g_manual_btn.x+g_manual_btn.w/2, g_manual_btn.y+9, "说明书", 12, PW_TEXT_DIM);
    /* 设置按钮 */
    g_settings_btn = (pw_rect){20, tool_y+110, SIDEBAR_W-40, 34};
    pw_roundrect(c, g_settings_btn, 8, PW_PANEL2);
    draw_centered(app, g_settings_btn, g_settings_btn.x+g_settings_btn.w/2, g_settings_btn.y+9, "⚙ 设置", 12, PW_TEXT_DIM);

    /* 侧栏底部：设备信息 */
    int info_y = H - 104;
    pw_fill(c, (pw_rect){16, info_y, SIDEBAR_W-32, 1}, PW_LINE);
    char info1[200]; snprintf(info1, sizeof(info1), "型号  %s", app->dev->model);
    char info2[120]; snprintf(info2, sizeof(info2), "固件  %s", app->dev->firmware[0] ? app->dev->firmware : "—");
    draw_text(app, (pw_rect){24, info_y, SIDEBAR_W-40, 100}, 24, info_y+10, info1, 11, PW_TEXT_DARK);
    draw_text(app, (pw_rect){24, info_y, SIDEBAR_W-40, 100}, 24, info_y+32, info2, 11, PW_TEXT_DARK);

    /* ===== 主列表 ===== */
    rebuild_filtered(app);
    draw_text(app, (pw_rect){LIST_X+16, LIST_Y, LIST_W-32, 40}, LIST_X+16, LIST_Y+18, cat_names[app->cat], 18, PW_TEXT);
    char result[64]; snprintf(result, sizeof(result), "%d 项", g_nfiltered);
    draw_text_r(app, (pw_rect){LIST_X+16, LIST_Y, LIST_W-32, 40}, LIST_X+LIST_W-16, LIST_Y+21, result, 12, PW_TEXT_DIM);

    int row_y = LIST_Y + 52;
    int available = LIST_H - 52;
    g_visible_rows = available / ITEM_H;
    if (app->scroll < 0) app->scroll = 0;
    if (app->scroll > g_nfiltered - g_visible_rows && g_nfiltered > g_visible_rows)
        app->scroll = g_nfiltered - g_visible_rows;
    g_nrows = 0;
    for (int i = app->scroll; i < g_nfiltered && g_nrows < g_visible_rows; i++) {
        pw_track *t = g_filtered[i];
        pw_rect row = (pw_rect){LIST_X+12, row_y, LIST_W-24, ITEM_H-6};
        bool sel = i == app->selected;
        bool cur = pw_audio_current(app->audio) == t;
        if (sel) pw_roundrect(c, row, 8, PW_PANEL2);
        else if (i % 2 == 0) pw_roundrect_alpha(c, row, 8, PW_PANEL, 80);
        /* 封面缩略：用主题色方块代替（实际封面在右侧详情显示） */
        uint32_t thumb = (uint32_t)(PW_ACCENT | (uint32_t)(pw_hash(t->title ? t->title : t->filename) & 0x7F7F7F));
        pw_roundrect(c, (pw_rect){row.x+10, row.y+8, 52, 52}, 6, thumb);
        if (cur) draw_icon_play(app, (pw_rect){row.x+24, row.y+18, 24, 24}, 0xFFFFFFFF);
        char line1[256], line2[256];
        snprintf(line1, sizeof(line1), "%s", t->title ? t->title : t->filename);
        snprintf(line2, sizeof(line2), "%s  ·  %s", t->artist && t->artist[0] ? t->artist : "未知艺人",
                 t->album && t->album[0] ? t->album : "未知专辑");
        char e1[240], e2[240];
        pw_font_ellipsize(app->font, line1, 15, row.w - 220, e1, sizeof(e1));
        pw_font_ellipsize(app->font, line2, 12, row.w - 220, e2, sizeof(e2));
        draw_text(app, row, row.x+74, row.y+10, e1, 15, cur ? PW_ACCENT : PW_TEXT);
        draw_text(app, row, row.x+74, row.y+36, e2, 12, PW_TEXT_DIM);
        char dur[16]; 
        if (t->duration_ms > 0) pw_format_time(t->duration_ms, dur, sizeof(dur)); else snprintf(dur, sizeof(dur), "--:--");
        draw_text_r(app, row, row.x+row.w-16, row.y+12, dur, 12, PW_TEXT_DARK);
        if (t->lrc_path) draw_text_r(app, row, row.x+row.w-16, row.y+36, "词", 12, PW_GREEN);
        if (g_nrows < 32) {
            g_row_rects[g_nrows] = row;
            g_row_indices[g_nrows] = i;
        }
        g_nrows++;
        row_y += ITEM_H;
    }

    /* 滚动条 */
    if (g_nfiltered > g_visible_rows) {
        int sh = LIST_H * g_visible_rows / g_nfiltered;
        int sy2 = LIST_Y + (LIST_H - sh) * app->scroll / (g_nfiltered - g_visible_rows);
        pw_roundrect(c, (pw_rect){LIST_X+LIST_W-6, LIST_Y, 4, LIST_H}, 2, PW_PANEL2);
        pw_roundrect(c, (pw_rect){LIST_X+LIST_W-6, sy2, 4, sh}, 2, PW_TEXT_DARK);
    }

    /* ===== 右侧详情/歌词 ===== */
    pw_fill(c, (pw_rect){DETAIL_X, DETAIL_Y, DETAIL_W, DETAIL_H}, PW_PANEL);
    pw_fill(c, (pw_rect){DETAIL_X, DETAIL_Y, 1, DETAIL_H}, PW_LINE);
    pw_track *cur = pw_audio_current(app->audio);
    /* 封面 */
    pw_rect cover = (pw_rect){DETAIL_X + (DETAIL_W-200)/2, DETAIL_Y+20, 200, 200};
    if (app->audio->cover_rgba) {
        pw_blit_rgba(c, app->audio->cover_rgba, app->audio->cover_w, app->audio->cover_h, cover);
    } else {
        pw_roundrect(c, cover, 12, PW_PANEL3);
        draw_centered(app, cover, cover.x+cover.w/2, cover.y+90, "♪", 64, PW_TEXT_DARK);
    }
    if (cur) {
        char t1[256], t2[256], t3[256];
        snprintf(t1, sizeof(t1), "%s", cur->title ? cur->title : cur->filename);
        snprintf(t2, sizeof(t2), "%s", cur->artist && cur->artist[0] ? cur->artist : "未知艺人");
        snprintf(t3, sizeof(t3), "%s", cur->album && cur->album[0] ? cur->album : "未知专辑");
        char e1[240]; pw_font_ellipsize(app->font, t1, 16, DETAIL_W-32, e1, sizeof(e1));
        draw_centered(app, (pw_rect){DETAIL_X, 0, DETAIL_W, DETAIL_H}, DETAIL_X+DETAIL_W/2, DETAIL_Y+236, e1, 16, PW_TEXT);
        char e2[240]; pw_font_ellipsize(app->font, t2, 12, DETAIL_W-32, e2, sizeof(e2));
        draw_centered(app, (pw_rect){DETAIL_X, 0, DETAIL_W, DETAIL_H}, DETAIL_X+DETAIL_W/2, DETAIL_Y+262, e2, 12, PW_TEXT_DIM);
        char e3[240]; pw_font_ellipsize(app->font, t3, 12, DETAIL_W-32, e3, sizeof(e3));
        draw_centered(app, (pw_rect){DETAIL_X, 0, DETAIL_W, DETAIL_H}, DETAIL_X+DETAIL_W/2, DETAIL_Y+282, e3, 12, PW_TEXT_DARK);
    }
    /* 歌词区 */
    int lyr_y = DETAIL_Y + 312;
    pw_fill(c, (pw_rect){DETAIL_X+16, lyr_y, DETAIL_W-32, 1}, PW_LINE);
    draw_text(app, (pw_rect){DETAIL_X+16, lyr_y, DETAIL_W-32, 28}, DETAIL_X+16, lyr_y+8,
              cur && cur->lrc_path ? "歌词" : "暂无歌词", 12, PW_TEXT_DARK);
    if (app->lyrics && app->lyrics->n > 0) {
        int active = pw_lyrics_index_at(app->lyrics, app->audio->position_ms);
        int show = active - app->lyrics_scroll;
        if (show < 0) { app->lyrics_scroll = active; show = 0; }
        if (show > 5) { app->lyrics_scroll = active - 5; show = 5; }
        int ly = lyr_y + 34;
        for (int k = 0; k < 6 && show + k < app->lyrics->n; k++) {
            int li = show + k;
            char e[256];
            const char *txt = app->lyrics->lines[li].text;
            pw_font_ellipsize(app->font, txt, 12, DETAIL_W-40, e, sizeof(e));
            uint32_t col = (li == active) ? PW_ACCENT : (li < active ? PW_TEXT_DARK : PW_TEXT_DIM);
            draw_text(app, (pw_rect){DETAIL_X+20, ly, DETAIL_W-40, 22},
                      DETAIL_X + 20 + (li == active ? 6 : 0), ly, e, 12, col);
            ly += 24;
        }
        /* 上一行/下一行按钮 */
        g_lyric_prev = (pw_rect){DETAIL_X+DETAIL_W-70, lyr_y+4, 24, 20};
        g_lyric_next = (pw_rect){DETAIL_X+DETAIL_W-40, lyr_y+4, 24, 20};
        draw_text(app, g_lyric_prev, g_lyric_prev.x+7, g_lyric_prev.y+3, "↑", 13, PW_TEXT_DIM);
        draw_text(app, g_lyric_next, g_lyric_next.x+7, g_lyric_next.y+3, "↓", 13, PW_TEXT_DIM);
    } else {
        g_lyric_prev = g_lyric_next = (pw_rect){0,0,0,0};
    }

    /* ===== 底部播放栏 ===== */
    int py = H - NOWPLAY_H;
    pw_fill(c, (pw_rect){0, py, W, NOWPLAY_H}, PW_PANEL2);
    pw_fill(c, (pw_rect){0, py, W, 1}, PW_LINE);
    /* 小封面 + 曲名 */
    pw_rect mini = (pw_rect){16, py+18, 80, 80};
    if (app->audio->cover_rgba) pw_blit_rgba(c, app->audio->cover_rgba, app->audio->cover_w, app->audio->cover_h, mini);
    else pw_roundrect(c, mini, 8, PW_PANEL3);
    if (cur) {
        char t1[200]; snprintf(t1, sizeof(t1), "%s", cur->title ? cur->title : cur->filename);
        char e1[180]; pw_font_ellipsize(app->font, t1, 13, 260, e1, sizeof(e1));
        draw_text(app, (pw_rect){108, py, 260, 50}, 108, py+26, e1, 13, PW_TEXT);
        char t2[200]; snprintf(t2, sizeof(t2), "%s", cur->artist && cur->artist[0] ? cur->artist : "");
        char e2[180]; pw_font_ellipsize(app->font, t2, 11, 260, e2, sizeof(e2));
        draw_text(app, (pw_rect){108, py, 260, 50}, 108, py+48, e2, 11, PW_TEXT_DIM);
    }
    /* 进度条 */
    g_seek_bar = (pw_rect){108, py+76, 320, 6};
    pw_roundrect(c, g_seek_bar, 3, PW_PANEL3);
    int dur = cur ? cur->duration_ms : 0;
    float prog = dur > 0 ? (float)app->audio->position_ms / dur : 0;
    if (prog < 0) prog = 0;
    if (prog > 1) prog = 1;
    pw_roundrect(c, (pw_rect){g_seek_bar.x, g_seek_bar.y, (int)(g_seek_bar.w*prog), 6}, 3, PW_ACCENT);
    pw_roundrect(c, (pw_rect){g_seek_bar.x + (int)(g_seek_bar.w*prog) - 5, g_seek_bar.y-3, 12, 12}, 6, PW_TEXT);
    char curtime[16], tottime[16];
    pw_format_time(app->audio->position_ms, curtime, sizeof(curtime));
    pw_format_time(dur, tottime, sizeof(tottime));
    draw_text(app, (pw_rect){108, py+58, 80, 20}, 108, py+58, curtime, 11, PW_TEXT_DIM);
    draw_text_r(app, (pw_rect){428-80, py+58, 80, 20}, 428, py+58, tottime, 11, PW_TEXT_DIM);

    /* 播放控制 */
    int cx = W/2;
    g_prev_btn = (pw_rect){cx-90, py+30, 44, 44};
    g_play_btn = (pw_rect){cx-22, py+22, 56, 56};
    g_next_btn = (pw_rect){cx+46, py+30, 44, 44};
    draw_icon_prevnext(app, g_prev_btn, PW_TEXT, false);
    pw_roundrect(c, g_play_btn, 28, PW_ACCENT);
    if (app->audio->playing) draw_icon_pause(app, g_play_btn, 0xFFFFFFFF);
    else draw_icon_play(app, g_play_btn, 0xFFFFFFFF);
    draw_icon_prevnext(app, g_next_btn, PW_TEXT, true);

    /* 音量 */
    g_vol_slider = (pw_rect){W-280, py+48, 160, 8};
    draw_volume_icon(app, W-310, py+45, PW_TEXT_DIM);
    pw_roundrect(c, g_vol_slider, 4, PW_PANEL3);
    pw_roundrect(c, (pw_rect){g_vol_slider.x, g_vol_slider.y, g_vol_slider.w*app->audio->volume/100, 8}, 4, PW_ACCENT);
    char volstr[16]; snprintf(volstr, sizeof(volstr), "%d%%", app->audio->volume);
    draw_text_r(app, (pw_rect){W-100, py+40, 80, 24}, W-20, py+42, volstr, 12, PW_TEXT_DIM);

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

    /* 设置面板 */
    if (app->show_settings) {
        pw_rect box = (pw_rect){W/2-300, H/2-200, 600, 400};
        pw_roundrect(c, box, 12, 0xF818222E);
        pw_rect_stroke(c, box, PW_ACCENT, 1);
        draw_centered(app, box, W/2, box.y+26, "设置", 20, PW_TEXT);
        int ry = box.y + 74;
        draw_text(app, box, box.x+28, ry, "电脑媒体库路径", 13, PW_TEXT_DIM);
        ry += 28;
        g_lib_box = (pw_rect){box.x+28, ry, box.w-56-90, 36};
        pw_roundrect(c, g_lib_box, 8, app->focus_lib_edit ? PW_PANEL3 : PW_PANEL2);
        pw_rect_stroke(c, g_lib_box, app->focus_lib_edit ? PW_ACCENT : PW_LINE, 1);
        char libdisp[600]; snprintf(libdisp, sizeof(libdisp), "%s", app->lib_edit[0] ? app->lib_edit : "（未设置，点击后输入路径）");
        /* 按可用宽度截断，留出光标位置 */
        char libe[560]; pw_font_ellipsize(app->font, libdisp, 12, g_lib_box.w-28, libe, sizeof(libe));
        int shown_w = 0; pw_font_measure(app->font, libe, 12, &shown_w, NULL);
        draw_text(app, g_lib_box, g_lib_box.x+12, g_lib_box.y+10, libe, 12,
                  app->lib_edit[0] ? PW_TEXT : PW_TEXT_DARK);
        /* 闪烁文本光标：聚焦且在显示区间末尾时画竖线 */
        if (app->focus_lib_edit && app->cursor_visible) {
            int cxx = g_lib_box.x + 12 + shown_w;
            if (cxx < g_lib_box.x + g_lib_box.w - 4)
                pw_fill(c, (pw_rect){cxx, g_lib_box.y+8, 2, 20}, PW_ACCENT);
        }
        /* 浏览按钮：用文件管理器选目录 */
        g_browse_btn = (pw_rect){g_lib_box.x + g_lib_box.w + 8, ry, 82, 36};
        pw_roundrect(c, g_browse_btn, 8, PW_ACCENT2);
        draw_centered(app, g_browse_btn, g_browse_btn.x+g_browse_btn.w/2, g_browse_btn.y+10, "浏览…", 12, 0xFFFFFFFF);
        ry += 52;
        g_set_sync = (pw_rect){box.x+28, ry, box.w-56, 34};
        pw_roundrect(c, g_set_sync, 8, PW_PANEL2);
        bool syn2 = pw_sync_enabled();
        draw_text(app, g_set_sync, g_set_sync.x+14, g_set_sync.y+9, "自动同步设备与媒体库", 13, PW_TEXT);
        pw_roundrect(c, (pw_rect){g_set_sync.x+g_set_sync.w-46, g_set_sync.y+9, 34, 16}, 8, syn2 ? PW_GREEN : PW_TEXT_DARK);
        pw_roundrect(c, (pw_rect){g_set_sync.x+g_set_sync.w-(syn2?26:46), g_set_sync.y+7, 20, 20}, 10, 0xFFFFFFFF);
        ry += 46;
        draw_text(app, box, box.x+28, ry, "播放音量", 13, PW_TEXT_DIM);
        g_set_vol = (pw_rect){box.x+140, ry+6, box.w-200, 12};
        pw_roundrect(c, g_set_vol, 6, PW_PANEL3);
        pw_roundrect(c, (pw_rect){g_set_vol.x, g_set_vol.y, g_set_vol.w*app->audio->volume/100, 12}, 6, PW_ACCENT);
        char vs[16]; snprintf(vs, sizeof(vs), "%d%%", app->audio->volume);
        draw_text_r(app, box, box.x+box.w-28, ry, vs, 12, PW_TEXT_DIM);
        ry += 46;
        g_set_trans = (pw_rect){box.x+28, ry, box.w-56, 34};
        pw_roundrect(c, g_set_trans, 8, PW_PANEL2);
        draw_text(app, g_set_trans, g_set_trans.x+14, g_set_trans.y+9, "导入时自动转换为兼容格式", 13, PW_TEXT);
        pw_roundrect(c, (pw_rect){g_set_trans.x+g_set_trans.w-46, g_set_trans.y+9, 34, 16}, 8, app->auto_transcode ? PW_GREEN : PW_TEXT_DARK);
        pw_roundrect(c, (pw_rect){g_set_trans.x+g_set_trans.w-(app->auto_transcode?26:46), g_set_trans.y+7, 20, 20}, 10, 0xFFFFFFFF);
        ry += 46;
        g_set_manual = (pw_rect){box.x+28, ry, box.w-56, 34};
        pw_roundrect(c, g_set_manual, 8, PW_PANEL2);
        draw_text(app, g_set_manual, g_set_manual.x+14, g_set_manual.y+9, "打开索尼官方说明书 (service.sony.com.cn)", 12, PW_ACCENT);
        draw_text(app, box, box.x+28, box.y+box.h-30, "点输入框键盘输入 / 点浏览选目录 / 拖文件夹进窗口；Enter 保存，Esc 关闭", 11, PW_TEXT_DARK);
    }

    /* 说明书面板（旧内置数据，保留兼容入口） */
    if (app->show_manual) {
        const pw_manual *all = pw_manuals(&app->manual_total);
        int midx = app->manual_index;
        if (!all || midx < 0 || midx >= app->manual_total) { app->show_manual = false; }
        else {
            const pw_manual *m = &all[midx];
            pw_rect box = (pw_rect){W/2-340, H/2-230, 680, 460};
            pw_roundrect(c, box, 12, 0xF818222E);
            pw_rect_stroke(c, box, PW_ACCENT, 1);
            draw_centered(app, box, W/2, box.y+28, m->title, 19, PW_TEXT);
            /* 上/下翻页按钮 */
            pw_rect prev_b = (pw_rect){box.x+16, box.y+56, 90, 30};
            pw_rect next_b = (pw_rect){box.x+box.w-106, box.y+56, 90, 30};
            draw_centered(app, prev_b, prev_b.x+prev_b.w/2, prev_b.y+8, "上一个", 12, PW_TEXT_DIM);
            draw_centered(app, next_b, next_b.x+next_b.w/2, next_b.y+8, "下一个", 12, PW_TEXT_DIM);
            /* 正文逐行渲染，带滚动 */
            int body_x = box.x + 24, body_y0 = box.y + 104;
            const char *body = m->body;
            int line_h = 22;
            int total_lines = 0;
            const char *lp = body;
            while (*lp) { const char *nl = strchr(lp, '\n'); total_lines++; lp = nl ? nl + 1 : lp + strlen(lp); }
            if (app->manual_scroll < 0) app->manual_scroll = 0;
            if (app->manual_scroll > total_lines - 10) app->manual_scroll = total_lines - 10;
            if (app->manual_scroll < 0) app->manual_scroll = 0;
            lp = body;
            int drawn = 0;
            char linebuf[400];
            while (*lp && drawn < 11) {
                const char *nl = strchr(lp, '\n');
                size_t len = nl ? (size_t)(nl - lp) : strlen(lp);
                if (len >= sizeof(linebuf)) len = sizeof(linebuf) - 1;
                memcpy(linebuf, lp, len); linebuf[len] = 0;
                if (drawn >= app->manual_scroll) {
                    bool heading = linebuf[0] == '#' || strncmp(linebuf, "◆", strlen("◆")) == 0;
                    uint32_t col = heading ? PW_ACCENT
                                  : (isspace((unsigned char)linebuf[0]) ? PW_TEXT_DARK : PW_TEXT);
                    int y = body_y0 + (drawn - app->manual_scroll) * line_h;
                    draw_text(app, box, body_x, y, linebuf, 12, col);
                }
                lp = nl ? nl + 1 : lp + strlen(lp);
                drawn++;
            }
            /* 存储按钮区供点击 */
            g_manual_prev = prev_b; g_manual_next = next_b;
            /* 滚动：在正文区点击上下移动 */
            g_manual_scroll_up = (pw_rect){box.x+140, box.y+92, box.w-280, 8};
            g_manual_scroll_dn = g_manual_scroll_up;
            draw_text(app, box, box.x+24, box.y+box.h-30, "翻页：← → ；滚动：↑ ↓；Esc 关闭", 11, PW_TEXT_DARK);
        }
    }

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
    /* 设置面板拦截 */
    if (app->show_settings) {
        if (rect_contains(g_lib_box, x, y)) { app->focus_lib_edit = true; app->cursor_visible = true; app->cursor_toggle = 0; return; }
        if (rect_contains(g_browse_btn, x, y)) {
            app->focus_lib_edit = false;
            /* 用 KDE 原生目录选择对话框选媒体库路径 */
            const char *start = app->lib_edit[0] ? app->lib_edit : "/home";
            char cmd[1200];
            snprintf(cmd, sizeof(cmd),
                     "kdialog --getexistingdirectory '%s' 2>/dev/null", start);
            FILE *pf = popen(cmd, "r");
            if (pf) {
                char buf[1024] = {0};
                if (fgets(buf, sizeof(buf), pf)) {
                    buf[strcspn(buf, "\r\n")] = 0;
                    if (buf[0]) {
                        snprintf(app->lib_edit, sizeof(app->lib_edit), "%s", buf);
                        pw_sync_set_library(app->lib_edit);
                        snprintf(app->notice, sizeof(app->notice), "媒体库已设为 %.120s", app->lib_edit);
                        app->notice_until = (int)time(NULL) + 6;
                    }
                }
                pclose(pf);
            }
            return;
        }
        if (rect_contains(g_set_sync, x, y)) { pw_sync_set_enabled(!pw_sync_enabled()); return; }
        if (rect_contains(g_set_vol, x, y)) {
            int v = (x - g_set_vol.x) * 100 / g_set_vol.w;
            pw_audio_set_volume(app->audio, v);
            return;
        }
        if (rect_contains(g_set_trans, x, y)) { app->auto_transcode = !app->auto_transcode; return; }
        if (rect_contains(g_set_manual, x, y)) {
            if (system("xdg-open 'https://service.sony.com.cn/download.html' >/dev/null 2>&1 &") != 0) { /* 浏览器可能未安装 */ }
            snprintf(app->notice, sizeof(app->notice), "已在浏览器打开索尼官方下载中心，请搜索 NWZ-E470");
            app->notice_until = (int)time(NULL) + 8;
            return;
        }
        app->focus_lib_edit = false;
        app->show_settings = false;
        return;
    }
    /* 说明书面板拦截 */
    if (app->show_manual) {
        if (rect_contains(g_manual_prev, x, y)) {
            app->manual_index = (app->manual_index - 1 + app->manual_total) % app->manual_total;
            app->manual_scroll = 0;
        } else if (rect_contains(g_manual_next, x, y)) {
            app->manual_index = (app->manual_index + 1) % app->manual_total;
            app->manual_scroll = 0;
        } else if (rect_contains(g_manual_scroll_up, x, y)) {
            if (app->manual_scroll > 0) app->manual_scroll--;
        } else if (rect_contains(g_manual_scroll_dn, x, y)) {
            app->manual_scroll++;
        } else {
            app->show_manual = false;
        }
        return;
    }
    /* 侧栏工具区 */
    if (rect_contains(g_sync_toggle, x, y)) {
        pw_sync_set_enabled(!pw_sync_enabled());
        snprintf(app->notice, sizeof(app->notice), "自动同步已%s", pw_sync_enabled() ? "开启" : "关闭");
        app->notice_until = (int)time(NULL) + 5;
        return;
    }
    if (rect_contains(g_sync_now, x, y)) {
        const char *lib = pw_sync_library();
        if (!lib || !lib[0]) {
            snprintf(app->notice, sizeof(app->notice), "请先用命令行设置媒体库：powerwalkman --set-library <路径>");
        } else {
            char err[256] = {0};
            int rc = pw_sync_run(lib, app->dev->root, err, sizeof(err));
            snprintf(app->notice, sizeof(app->notice), "同步%s%s", rc == 0 ? "完成" : "失败", rc == 0 ? "" : err);
            char saved_root[1024];
            snprintf(saved_root, sizeof(saved_root), "%s", app->dev->root);
            pw_device_free(app->dev);
            app->dev = pw_device_scan(saved_root);
            if (app->dev) pw_audio_set_queue(app->audio, app->dev->tracks, app->dev->ntracks, 0);
        }
        app->notice_until = (int)time(NULL) + 8;
        return;
    }
    if (rect_contains(g_settings_btn, x, y)) {
        app->show_settings = true;
        snprintf(app->lib_edit, sizeof(app->lib_edit), "%s", pw_sync_library());
        app->focus_lib_edit = false;
        return;
    }
    if (rect_contains(g_manual_btn, x, y)) {
        app->show_manual = true;
        /* 优先匹配当前型号 */
        const pw_manual *m = pw_manual_find(app->dev->model);
        app->manual_total = 0;
        const pw_manual *all = pw_manuals(&app->manual_total);
        app->manual_index = 0;
        if (m && all) for (int i = 0; i < app->manual_total; i++) if (&all[i] == m) { app->manual_index = i; break; }
        app->manual_scroll = 0;
        return;
    }
    /* 侧栏 */
    for (int i = 0; i < CAT_COUNT; i++) {
        if (rect_contains(g_side_items[i], x, y)) {
            app->cat = i; app->selected = 0; app->scroll = 0;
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
    if (rect_contains((pw_rect){LIST_X, LIST_Y, LIST_W, LIST_H}, app->win->mouse_x, app->win->mouse_y)) {
        app->scroll += dy * 3;
        if (app->scroll < 0) app->scroll = 0;
    } else if (rect_contains((pw_rect){DETAIL_X, DETAIL_Y, DETAIL_W, DETAIL_H}, app->win->mouse_x, app->win->mouse_y)) {
        if (app->lyrics_scroll + dy >= 0) app->lyrics_scroll += dy;
    }
}

void pw_ui_on_key(pw_app *app, uint32_t sym, const char *text) {
    /* 设置面板 */
    if (app->show_settings) {
        if (app->focus_lib_edit) {
            if (sym == 0xFF0D) { /* Enter 保存 */
                pw_sync_set_library(app->lib_edit);
                app->focus_lib_edit = false;
                snprintf(app->notice, sizeof(app->notice), "媒体库已保存：%.120s", app->lib_edit);
                app->notice_until = (int)time(NULL) + 6;
                return;
            }
            if (sym == 0xFF08) { size_t n = strlen(app->lib_edit); if (n) app->lib_edit[n-1] = 0; return; }
            if (text && text[0]) {
                size_t n = strlen(app->lib_edit);
                if (n + strlen(text) < sizeof(app->lib_edit)) strcat(app->lib_edit, text);
            }
            return;
        }
        if (sym == 0xFF1B) { app->show_settings = false; return; }
        return;
    }
    /* 说明书面板 */
    if (app->show_manual) {
        if (sym == 0xFF1B) { app->show_manual = false; return; } /* Esc */
        if (sym == 0xFF51) { app->manual_index = (app->manual_index - 1 + app->manual_total) % app->manual_total; app->manual_scroll = 0; return; }
        if (sym == 0xFF53) { app->manual_index = (app->manual_index + 1) % app->manual_total; app->manual_scroll = 0; return; }
        if (sym == 0xFF52) { if (app->manual_scroll > 0) app->manual_scroll--; return; }
        if (sym == 0xFF54) { app->manual_scroll++; return; }
        return;
    }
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
        case 0xFF09: break; /* Tab */
        default: break;
    }
}
