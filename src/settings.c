/* 设置独立窗口：与 powerNWZ 共用一个 Wayland display，
   包含媒体库路径、配色预设/自定义强调色、自动同步、音量、自动转码、官方说明书入口。 */
#include "pw.h"
#include "sync.h"
#include "modeldb.h"
#include "xdg-shell-client-protocol.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SET_W 560
#define SET_H 780
#define SET_HEADER_H 56

typedef struct {
    pw_rect lib_box, browse_btn, sync_toggle, vol_bar, trans_toggle, manual_btn;
    pw_rect color_box, color_apply, base_toggle, theme_row[10];
    int nthemes;
} set_hit;

static set_hit g_hit;
static int g_set_scroll = 0;
static int g_set_content_h = 0;   /* 最近一帧内容实际高度，供滚动上限使用 */

/* 文本绘制 helpers（按设置窗口自己的 canvas/scale） */
#define WT_REG 0
#define WT_BOLD 1

static void s_text(pw_app *app, pw_rect clip, int x, int y, const char *text, int size, uint32_t color, int weight) {
    pw_window *w = app->settings_win;
    int s = w->canvas.scale > 0 ? w->canvas.scale : 1;
    pw_rect pc = { clip.x*s, clip.y*s, clip.w*s, clip.h*s };
    pw_font_draw_w(app->font, w->canvas.px, w->canvas.stride,
                   w->canvas.w, w->canvas.h, pc, x*s, y*s, text, size*s, color, weight);
}
static void s_text_r(pw_app *app, pw_rect clip, int right, int y, const char *text, int size, uint32_t color) {
    int tw = 0; pw_font_measure_w(app->font, text, size, &tw, NULL, WT_REG);
    s_text(app, clip, right - tw, y, text, size, color, WT_REG);
}

static void s_notify(pw_app *app, const char *msg, int sec) {
    snprintf(app->notice, sizeof(app->notice), "%s", msg);
    app->notice_until = (int)time(NULL) + sec;
}

void pw_settings_render(pw_app *app) {
    if (!app->show_settings || !app->settings_win) return;
    pw_window *w = app->settings_win;
    pw_canvas *c = &w->canvas;
    int W = w->width, H = w->height;
    int S = c->scale > 0 ? c->scale : 1;
    pw_fill(c, (pw_rect){0, 0, W, H}, PW_BG);
    /* 内容区整体滚动，窄屏/矮屏也能看到全部项；标题栏在内容之后重画，
       保证向上滚动的内容不会盖住标题栏的「设置」 */
    int y = SET_HEADER_H + 16 - g_set_scroll;
    int lx = 24, lw = W - 48;

    /* ---- 配色 ---- */
    s_text(app, (pw_rect){lx, y, lw, 24}, lx, y, "配色主题", 13, PW_TEXT_DIM, WT_BOLD);
    y += 28;
    int cur = pw_theme_index();
    g_hit.nthemes = 0;
    int cell_w = (lw - 16) / 2, cell_h = 38;
    for (int i = 0; i < pw_theme_count() && g_hit.nthemes < 10; i++) {
        int col = i % 2, row = i / 2;
        pw_rect cell = { lx + col * (cell_w + 16), y + row * (cell_h + 8), cell_w, cell_h };
        g_hit.theme_row[g_hit.nthemes++] = cell;
        bool active = (cur == i);
        bool hover = rect_contains(cell, w->mouse_x, w->mouse_y);
        pw_roundrect(c, cell, 8, active ? PW_SEL : (hover ? PW_HOVER : PW_PANEL2));
        if (active) pw_rect_stroke(c, cell, PW_ACCENT, 1);
        /* 强调色圆点 */
        pw_roundrect(c, (pw_rect){cell.x + 12, cell.y + 11, 16, 16}, 8, pw_theme_accent(i));
        s_text(app, cell, cell.x + 38, cell.y + 10, pw_theme_name(i), 12,
               active ? PW_TEXT : PW_TEXT_DIM, active ? WT_BOLD : WT_REG);
    }
    y += ((pw_theme_count() + 1) / 2) * (cell_h + 8) + 8;

    /* 自定义强调色 */
    s_text(app, (pw_rect){lx, y, lw, 24}, lx, y+2, "自定义强调色 (#RRGGBB)", 12, PW_TEXT_DIM, WT_REG);
    y += 26;
    g_hit.color_box = (pw_rect){lx, y, lw - 96, 36};
    pw_roundrect(c, g_hit.color_box, 8, app->focus_color_edit ? PW_PANEL3 : PW_PANEL2);
    pw_rect_stroke(c, g_hit.color_box, app->focus_color_edit ? PW_ACCENT : PW_LINE, 1);
    s_text(app, g_hit.color_box, g_hit.color_box.x + 12, g_hit.color_box.y + 10,
           app->color_edit[0] ? app->color_edit : "#D4A05A", 12,
           app->color_edit[0] ? PW_TEXT : PW_TEXT_DARK, WT_REG);
    if (app->focus_color_edit && app->cursor_visible) {
        int tw = 0; pw_font_measure_w(app->font, app->color_edit, 12, &tw, NULL, WT_REG);
        pw_fill(c, (pw_rect){g_hit.color_box.x + 12 + tw, g_hit.color_box.y + 8, 2, 20}, PW_ACCENT);
    }
    g_hit.color_apply = (pw_rect){lx + lw - 88, y, 88, 36};
    pw_roundrect(c, g_hit.color_apply, 8, PW_ACCENT2);
    s_text(app, g_hit.color_apply, g_hit.color_apply.x + 22, g_hit.color_apply.y + 10,
           "应用", 12, 0xFFFFFFFF, WT_BOLD);
    y += 48;

    /* 深/浅底切换（保留当前强调色） */
    g_hit.base_toggle = (pw_rect){lx, y, lw, 34};
    pw_roundrect(c, g_hit.base_toggle, 8, PW_PANEL2);
    s_text(app, g_hit.base_toggle, g_hit.base_toggle.x + 14, g_hit.base_toggle.y + 9,
           "浅色底（保留当前强调色）", 12, PW_TEXT, WT_REG);
    bool light = pw_theme_is_light();
    pw_roundrect(c, (pw_rect){g_hit.base_toggle.x+g_hit.base_toggle.w-46, g_hit.base_toggle.y+9, 34, 16}, 8, light ? PW_GREEN : PW_TEXT_DARK);
    pw_roundrect(c, (pw_rect){g_hit.base_toggle.x+g_hit.base_toggle.w-(light?26:46), g_hit.base_toggle.y+7, 20, 20}, 10, 0xFFFFFFFF);
    y += 46;

    /* ---- 媒体库路径 ---- */
    pw_fill(c, (pw_rect){lx, y, lw, 1}, PW_LINE);
    y += 14;
    s_text(app, (pw_rect){lx, y, lw, 24}, lx, y, "电脑媒体库路径", 13, PW_TEXT_DIM, WT_BOLD);
    y += 28;
    g_hit.lib_box = (pw_rect){lx, y, lw - 96, 36};
    pw_roundrect(c, g_hit.lib_box, 8, app->focus_lib_edit ? PW_PANEL3 : PW_PANEL2);
    pw_rect_stroke(c, g_hit.lib_box, app->focus_lib_edit ? PW_ACCENT : PW_LINE, 1);
    char libe[560];
    pw_font_ellipsize(app->font,
                      app->lib_edit[0] ? app->lib_edit : "（未设置，点击后输入路径）",
                      12, g_hit.lib_box.w - 28, libe, sizeof(libe));
    int shown_w = 0; pw_font_measure(app->font, libe, 12, &shown_w, NULL);
    s_text(app, g_hit.lib_box, g_hit.lib_box.x + 12, g_hit.lib_box.y + 10, libe, 12,
           app->lib_edit[0] ? PW_TEXT : PW_TEXT_DARK, WT_REG);
    if (app->focus_lib_edit && app->cursor_visible && g_hit.lib_box.x + 12 + shown_w < g_hit.lib_box.x + g_hit.lib_box.w - 4)
        pw_fill(c, (pw_rect){g_hit.lib_box.x + 12 + shown_w, g_hit.lib_box.y + 8, 2, 20}, PW_ACCENT);
    g_hit.browse_btn = (pw_rect){lx + lw - 88, y, 88, 36};
    pw_roundrect(c, g_hit.browse_btn, 8, PW_ACCENT2);
    s_text(app, g_hit.browse_btn, g_hit.browse_btn.x + 18, g_hit.browse_btn.y + 10,
           "浏览…", 12, 0xFFFFFFFF, WT_REG);
    y += 48;

    /* ---- 自动同步 ---- */
    g_hit.sync_toggle = (pw_rect){lx, y, lw, 34};
    pw_roundrect(c, g_hit.sync_toggle, 8, PW_PANEL2);
    bool syn = pw_sync_enabled();
    s_text(app, g_hit.sync_toggle, g_hit.sync_toggle.x + 14, g_hit.sync_toggle.y + 9,
           "自动同步设备与媒体库", 12, PW_TEXT, WT_REG);
    pw_roundrect(c, (pw_rect){g_hit.sync_toggle.x+g_hit.sync_toggle.w-46, g_hit.sync_toggle.y+9, 34, 16}, 8, syn ? PW_GREEN : PW_TEXT_DARK);
    pw_roundrect(c, (pw_rect){g_hit.sync_toggle.x+g_hit.sync_toggle.w-(syn?26:46), g_hit.sync_toggle.y+7, 20, 20}, 10, 0xFFFFFFFF);
    y += 44;

    /* ---- 音量 ---- */
    s_text(app, (pw_rect){lx, y, lw, 24}, lx, y+2, "播放音量", 12, PW_TEXT_DIM, WT_REG);
    g_hit.vol_bar = (pw_rect){lx + 90, y + 12, lw - 150, 10};
    pw_roundrect(c, g_hit.vol_bar, 5, PW_PANEL3);
    pw_roundrect(c, (pw_rect){g_hit.vol_bar.x, g_hit.vol_bar.y,
                              g_hit.vol_bar.w * app->audio->volume / 100, g_hit.vol_bar.h}, 5, PW_ACCENT);
    char vs[16]; snprintf(vs, sizeof(vs), "%d%%", app->audio->volume);
    s_text_r(app, (pw_rect){lx, y, lw, 24}, lx + lw, y + 2, vs, 12, PW_TEXT_DIM);
    y += 40;

    /* ---- 自动转码 ---- */
    g_hit.trans_toggle = (pw_rect){lx, y, lw, 34};
    pw_roundrect(c, g_hit.trans_toggle, 8, PW_PANEL2);
    s_text(app, g_hit.trans_toggle, g_hit.trans_toggle.x + 14, g_hit.trans_toggle.y + 9,
           "导入时自动转换为兼容格式", 12, PW_TEXT, WT_REG);
    pw_roundrect(c, (pw_rect){g_hit.trans_toggle.x+g_hit.trans_toggle.w-46, g_hit.trans_toggle.y+9, 34, 16}, 8, app->auto_transcode ? PW_GREEN : PW_TEXT_DARK);
    pw_roundrect(c, (pw_rect){g_hit.trans_toggle.x+g_hit.trans_toggle.w-(app->auto_transcode?26:46), g_hit.trans_toggle.y+7, 20, 20}, 10, 0xFFFFFFFF);
    y += 44;

    /* ---- 官方说明书 ---- */
    g_hit.manual_btn = (pw_rect){lx, y, lw, 34};
    pw_roundrect(c, g_hit.manual_btn, 8, PW_PANEL2);
    s_text(app, g_hit.manual_btn, g_hit.manual_btn.x + 14, g_hit.manual_btn.y + 9,
           "打开索尼官方帮助指南（按当前型号）", 12, PW_ACCENT, WT_REG);
    y += 44;

    /* ---- 型号能力 ---- */
    pw_fill(c, (pw_rect){lx, y, lw, 1}, PW_LINE);
    y += 12;
    const pw_model_caps *caps = pw_model_caps_for(app->dev->model);
    char aud[256] = {0}, vid[128] = {0}, line[512];
    for (int i = 0; i < caps->naudio; i++) {
        size_t n = strlen(aud);
        snprintf(aud + n, sizeof(aud) - n, "%s%s", n ? " " : "", caps->audio[i]);
    }
    for (int i = 0; i < caps->nvideo; i++) {
        size_t n = strlen(vid);
        snprintf(vid + n, sizeof(vid) - n, "%s%s", n ? " " : "", caps->video[i]);
    }
    snprintf(line, sizeof(line), "当前型号  %s%s", caps->series, caps->hires ? " · Hi-Res" : "");
    s_text(app, (pw_rect){lx, y, lw, 20}, lx, y, line, 12, PW_TEXT, WT_REG); y += 20;
    snprintf(line, sizeof(line), "音频  %s", aud[0] ? aud : "—");
    s_text(app, (pw_rect){lx, y, lw, 20}, lx, y, line, 11, PW_TEXT_DIM, WT_REG); y += 18;
    snprintf(line, sizeof(line), "视频  %s", vid[0] ? vid : "—");
    s_text(app, (pw_rect){lx, y, lw, 20}, lx, y, line, 11, PW_TEXT_DIM, WT_REG);
    if (caps->hires && caps->max_rate) {
        y += 18;
        snprintf(line, sizeof(line), "最高采样  %d kHz / %d bit", caps->max_rate / 1000, caps->max_bits);
        s_text(app, (pw_rect){lx, y, lw, 20}, lx, y, line, 11, PW_TEXT_DIM, WT_REG);
    }
    /* 内容实际高度：从标题栏下缘起算，供滚动上限使用 */
    g_set_content_h = (y - (SET_HEADER_H + 16 - g_set_scroll)) + SET_HEADER_H + 16;

    /* 标题栏最后画，盖在内容之上，避免上滚的内容压住「设置」 */
    pw_fill(c, (pw_rect){0, 0, W, SET_HEADER_H}, PW_PANEL);
    pw_fill(c, (pw_rect){0, SET_HEADER_H - 1, W, 1}, PW_LINE);
    s_text(app, (pw_rect){20, 0, W - 40, SET_HEADER_H}, 20, 16, "设置", 18, PW_TEXT, WT_BOLD);
    s_text(app, (pw_rect){20, 0, W - 40, SET_HEADER_H}, 62, 22, "配色与媒体库", 12, PW_TEXT_DIM, WT_REG);
    (void)S;
}

void pw_settings_on_click(pw_app *app, int x, int y) {
    /* 标题栏区域不触发任何内容控件 */
    if (y < SET_HEADER_H) return;
    /* 渲染时所有命中区已减去 g_set_scroll，点击用屏幕坐标直接比较 */
    int yy = y;
    for (int i = 0; i < g_hit.nthemes; i++) {
        if (rect_contains(g_hit.theme_row[i], x, yy)) {
            pw_theme_set(i);
            pw_invalidate_main();
            return;
        }
    }
    if (rect_contains(g_hit.color_box, x, yy)) {
        app->focus_color_edit = true; app->focus_lib_edit = false;
        app->cursor_visible = true; app->cursor_toggle = 0;
        return;
    }
    if (rect_contains(g_hit.color_apply, x, yy)) {
        uint32_t acc = 0;
        if (pw_theme_parse_hex(app->color_edit, &acc)) {
            pw_theme_set_custom(acc, 0);
            pw_invalidate_main();
            s_notify(app, "自定义配色已应用", 4);
        } else {
            s_notify(app, "颜色格式应为 #RRGGBB", 4);
        }
        return;
    }
    /* 浅色底开关 */
    if (rect_contains(g_hit.base_toggle, x, yy)) {
        pw_theme_toggle_base();
        pw_invalidate_main();
        return;
    }
    if (rect_contains(g_hit.lib_box, x, yy)) {
        app->focus_lib_edit = true; app->focus_color_edit = false;
        app->cursor_visible = true; app->cursor_toggle = 0;
        return;
    }
    if (rect_contains(g_hit.browse_btn, x, yy)) {
        app->focus_lib_edit = false;
        const char *start = app->lib_edit[0] ? app->lib_edit : "/home";
        char cmd[1200];
        snprintf(cmd, sizeof(cmd), "kdialog --getexistingdirectory '%s' 2>/dev/null", start);
        FILE *pf = popen(cmd, "r");
        if (pf) {
            char buf[1024] = {0};
            if (fgets(buf, sizeof(buf), pf)) {
                buf[strcspn(buf, "\r\n")] = 0;
                if (buf[0]) {
                    snprintf(app->lib_edit, sizeof(app->lib_edit), "%s", buf);
                    pw_sync_set_library(app->lib_edit);
                    s_notify(app, "媒体库已更新", 5);
                    if (app->dev->local || !app->dev->connected) pw_reload_media(app, true);
                }
            }
            pclose(pf);
        }
        return;
    }
    if (rect_contains(g_hit.sync_toggle, x, yy)) { pw_sync_set_enabled(!pw_sync_enabled()); return; }
    if (rect_contains(g_hit.vol_bar, x, yy)) {
        int v = (x - g_hit.vol_bar.x) * 100 / g_hit.vol_bar.w;
        pw_audio_set_volume(app->audio, v);
        return;
    }
    if (rect_contains(g_hit.trans_toggle, x, yy)) { app->auto_transcode = !app->auto_transcode; return; }
    if (rect_contains(g_hit.manual_btn, x, yy)) {
        pw_open_official_guide(app->dev->model);
        s_notify(app, "已在浏览器打开索尼官方帮助指南", 6);
        return;
    }
    app->focus_lib_edit = false;
    app->focus_color_edit = false;
}

void pw_settings_on_scroll(pw_app *app, int dy) {
    /* 用实际内容高度算上限，保证最下面几项也能滚到 */
    int content_h = g_set_content_h > 0 ? g_set_content_h : 780;
    int max_scroll = content_h - app->settings_win->height;
    if (max_scroll < 0) max_scroll = 0;
    g_set_scroll += dy * 28;
    if (g_set_scroll < 0) g_set_scroll = 0;
    if (g_set_scroll > max_scroll) g_set_scroll = max_scroll;
}

void pw_settings_on_key(pw_app *app, uint32_t sym, const char *text) {
    char *buf = NULL; size_t cap = 0;
    if (app->focus_lib_edit) { buf = app->lib_edit; cap = sizeof(app->lib_edit); }
    else if (app->focus_color_edit) { buf = app->color_edit; cap = sizeof(app->color_edit); }
    if (buf) {
        if (sym == 0xFF0D) { /* Enter 保存 */
            if (app->focus_lib_edit) {
                pw_sync_set_library(app->lib_edit);
                s_notify(app, "媒体库已保存", 5);
                if (app->dev->local || !app->dev->connected) pw_reload_media(app, true);
            } else {
                uint32_t acc = 0;
                if (pw_theme_parse_hex(app->color_edit, &acc)) {
                    pw_theme_set_custom(acc, 0);
                    pw_invalidate_main();
                    s_notify(app, "自定义配色已应用", 4);
                } else s_notify(app, "颜色格式应为 #RRGGBB", 4);
            }
            app->focus_lib_edit = app->focus_color_edit = false;
            return;
        }
        if (sym == 0xFF08) { size_t n = strlen(buf); if (n) buf[n-1] = 0; return; }
        if (text && text[0]) {
            size_t n = strlen(buf);
            if (n + strlen(text) < cap) strcat(buf, text);
        }
        return;
    }
    if (sym == 0xFF1B) { /* Esc 关闭设置窗口 */
        extern void pw_settings_close(pw_app *app);
        pw_settings_close(app);
    }
}

void pw_settings_open(pw_app *app) {
    g_set_scroll = 0;
    app->show_settings = true;
    app->focus_lib_edit = app->focus_color_edit = false;
    snprintf(app->lib_edit, sizeof(app->lib_edit), "%s", pw_sync_library());
    snprintf(app->color_edit, sizeof(app->color_edit), "#%06X", g_theme->accent & 0xFFFFFF);
    if (!app->settings_win) {
        app->settings_win = pw_window_create(app->win->disp, SET_W, SET_H);
        if (app->settings_win) {
            pw_window_set_title(app->settings_win, "powerNWZ 设置");
            xdg_toplevel_set_min_size(app->settings_win->toplevel, 420, 420);
        }
    }
    if (app->settings_win) pw_window_commit(app->settings_win);
}

void pw_settings_close(pw_app *app) {
    app->show_settings = false;
    app->focus_lib_edit = app->focus_color_edit = false;
    if (app->settings_win) {
        pw_window_destroy(app->settings_win);
        app->settings_win = NULL;
    }
}

int pw_settings_is_open(pw_app *app) { return app->show_settings && app->settings_win != NULL; }
