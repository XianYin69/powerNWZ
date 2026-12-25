/* 音乐工作室独立窗口：均衡器 / 转码 / 歌词 / 音频编辑 / 导出。
   与 settings.c 一样共用一个 Wayland display；所有 ffmpeg 操作只在按钮点击时执行，
   渲染路径不做任何 I/O（避免历史卡顿）。 */
#include "pw.h"
#include "studio.h"
#include "transcode.h"
#include "modeldb.h"
#include "sync.h"
#include "xdg-shell-client-protocol.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
#include <pthread.h>
int64_t now_ms(void);   /* main.c */
#include <sys/stat.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/prctl.h>

#define STU_W 960
#define STU_H 680
#define STU_HEADER_H 56
#define STU_TAB_H 40
#define STU_BODY_Y (STU_HEADER_H + STU_TAB_H)
#define ST_TABS 6

typedef enum {
    TAB_EQ = 0, TAB_CONVERT, TAB_LRC, TAB_EDIT, TAB_EXPORT, TAB_META
} studio_tab;

typedef struct {
    pw_rect tab[ST_TABS], import_btn, preview_btn;
    pw_rect eq_slider[PW_STUDIO_EQ_BANDS], eq_preset[6], eq_reset, eq_render;
    pw_rect cv_target[4], cv_apply;
    pw_rect lrc_load, lrc_scan, lrc_save, lrc_add, lrc_del, lrc_sort;
    pw_rect lrc_tminus[4], lrc_align, lrc_offset_minus, lrc_offset_plus;
    pw_rect lrc_rows[11], lrc_time_box, lrc_text_box;
    int lrc_row_indices[11], lrc_nrows;
    pw_rect ed_start_minus, ed_start_plus, ed_end_minus, ed_end_plus;
    pw_rect ed_fi_minus, ed_fi_plus, ed_fo_minus, ed_fo_plus;
    pw_rect ed_vol_minus, ed_vol_plus, ed_process;
    pw_rect ex_dest[2], ex_root, ex_browse, ex_artist_box, ex_title_box, ex_apply;
    pw_rect meta_field[5], meta_reload, meta_save;
    int ntabs;
} studio_hit;

static pw_app *app_g = NULL;
static studio_hit g_hit;
static studio_tab g_tab = TAB_EQ;
static pw_studio_fx g_fx;
static bool g_fx_init = false;

/* 工作室当前编辑的源音频 / 歌词 / 元数据 */
static char g_src[4096];
static char g_artist[256];
static char g_title[256];
static pw_studio_lrc *g_lrc = NULL;
static int g_lrc_sel = 0, g_lrc_scroll = 0;
static int g_lrc_edit = 0;   /* 0=无，1=当前行文本，2=当前行时间，3=作者，4=名称，5=导出根路径，10..14=元信息字段 */
static pw_studio_meta g_meta;
static char g_import_path[4096];
static char g_text_edit[512];
static char g_export_root[4096];
static int g_export_dest = 0;   /* 0=媒体库，1=WALKMAN */
static int g_cv_target = 0;     /* 0=mp3 1=m4a 2=wav 3=flac */
static const char *g_cv_exts[4] = { "mp3", "m4a", "wav", "flac" };
static char g_status[512];
static int g_status_until = 0;
static pid_t g_preview_pid = -1;

#define WT_REG 0
#define WT_BOLD 1

static void st_text(pw_app *app, pw_rect clip, int x, int y, const char *text, int size, uint32_t color, int weight) {
    pw_window *w = app->studio_win;
    int s = w->canvas.scale > 0 ? w->canvas.scale : 1;
    pw_rect pc = { clip.x*s, clip.y*s, clip.w*s, clip.h*s };
    pw_font_draw_w(app->font, w->canvas.px, w->canvas.stride,
                   w->canvas.w, w->canvas.h, pc, x*s, y*s, text, size*s, color, weight);
}
static void st_notify(const char *msg, int sec) {
    snprintf(g_status, sizeof(g_status), "%s", msg);
    g_status_until = (int)time(NULL) + sec;
}
static void st_fail(const char *prefix, const char *err) {
    snprintf(g_status, sizeof(g_status), "%s%s%s", prefix, err && err[0] ? "：" : "", err && err[0] ? err : "");
    g_status_until = (int)time(NULL) + 8;
}
static void st_set_source(const char *path, const char *artist, const char *title) {
    if (!path || !*path) return;
    snprintf(g_src, sizeof(g_src), "%s", path);
    if (g_lrc) { pw_studio_lrc_free(g_lrc); g_lrc = NULL; }
    g_lrc_sel = g_lrc_scroll = 0;
    /* 同名 .lrc 自动载入 */
    size_t n = strlen(g_src);
    const char *dot = strrchr(g_src, '.');
    if (dot && dot > g_src) {
        char *lrc = malloc(n + 5);
        if (lrc) {
            memcpy(lrc, g_src, (size_t)(dot - g_src));
            strcpy(lrc + (dot - g_src), ".lrc");
            char err[256] = {0};
            g_lrc = pw_studio_lrc_load(lrc, err, sizeof(err));
            free(lrc);
        }
    }
    if (!g_lrc) g_lrc = pw_studio_lrc_new();
    g_meta = pw_studio_meta_load(path);
    snprintf(g_artist, sizeof(g_artist), "%s", (artist && artist[0]) ? artist : g_meta.artist);
    snprintf(g_title, sizeof(g_title), "%s",
             (title && title[0] && g_meta.title[0] == 0) ? title :
             (g_meta.title[0] ? g_meta.title : (title && title[0] ? title : "未命名")));
    const char *ext = strrchr(g_src, '.');
    snprintf(g_fx.target_ext, sizeof(g_fx.target_ext), "%s", ext ? ext + 1 : "mp3");
    snprintf(g_import_path, sizeof(g_import_path), "%s", g_src);
}

static void st_sync_from_track(pw_app *app) {
    pw_track *t = app->audio ? pw_audio_current(app->audio) : NULL;
    if (!t || !t->path) return;
    st_set_source(t->path, t->artist, t->title && t->title[0] ? t->title : t->filename);
}
static void st_init(pw_app *app) {
    if (!g_fx_init) { g_fx = pw_studio_fx_default(); g_fx_init = true; }
    if (g_export_root[0] == 0) {
        const char *lib = pw_sync_library();
        if (lib && lib[0]) snprintf(g_export_root, sizeof(g_export_root), "%s", lib);
        else snprintf(g_export_root, sizeof(g_export_root), "%s", app->dev ? app->dev->root : "/media/WALKMAN");
    }
    if (g_src[0] == 0) st_sync_from_track(app);
}
/* 输入框光标：焦点态在文本末尾画 2px 竖线（闪烁由 main.c 每 500ms 翻转 cursor_visible） */
static void st_input_cursor(pw_app *app, pw_rect box, const char *text, int size, int tx, int ty) {
    if (!app->cursor_visible) return;
    int tw = 0;
    pw_font_measure_w(app->font, text, size, &tw, NULL, WT_REG);
    int cx = tx + tw;
    if (cx > box.x + box.w - 6) cx = box.x + box.w - 6;
    pw_fill(&app->studio_win->canvas, (pw_rect){cx, box.y + 8, 2, box.h - 16}, PW_ACCENT);
}

static void st_btn(pw_app *app, pw_rect r, const char *label, uint32_t bg, uint32_t fg) {
    pw_canvas *c = &app->studio_win->canvas;
    bool hov = rect_contains(r, app->studio_win->mouse_x, app->studio_win->mouse_y);
    pw_roundrect(c, r, 6, hov ? PW_PANEL3 : bg);
    int tw = 0; pw_font_measure_w(app->font, label, 12, &tw, NULL, WT_REG);
    st_text(app, r, r.x + (r.w - tw)/2, r.y + 9, label, 12, fg, WT_REG);
}
static void st_format_ms(int ms, char *out, size_t n) {
    int s = ms / 1000;
    snprintf(out, n, "%d:%02d.%02d", s / 60, s % 60, (ms / 10) % 100);
}
static void st_parse_ms(const char *s, int *ms) {
    int m = 0, sec = 0, frac = 0;
    if (sscanf(s, "%d:%d.%d", &m, &sec, &frac) >= 2) {
        if (frac >= 100) frac /= 10;
        *ms = m * 60000 + sec * 1000 + frac * 10;
    }
}

static void st_preview_param_changed(void);
static void st_eq_set_from_y(int i, int y) {
    if (i < 0 || i >= PW_STUDIO_EQ_BANDS) return;
    int top = g_hit.eq_slider[i].y;
    int h = g_hit.eq_slider[i].h;
    float frac = (float)(y - top) / (float)(h > 0 ? h : 1);   /* 0=顶部(+12)，1=底部(-12) */
    if (frac < 0) frac = 0;
    if (frac > 1) frac = 1;
    float db = 12.0f - frac * 24.0f;   /* 上方大、下方小 */
    g_fx.eq_bands[i] = (float)((int)(db * 2.0f + (db >= 0 ? 0.5f : -0.5f))) / 2.0f;
    st_preview_param_changed();
}

static int g_eq_drag = -1;

static void st_render_eq(pw_app *app, int lx, int lw, int y) {
    st_text(app, (pw_rect){lx, y, lw, 24}, lx, y, "10 段均衡器（-12 ~ +12 dB，仅导出/渲染时生效）", 13, PW_TEXT_DIM, WT_BOLD);
    y += 30;
    static const char *const pnames[6] = { "平直", "低音增强", "人声", "高音增强", "流行", "摇滚" };
    static const float eq_presets[6][PW_STUDIO_EQ_BANDS] = {
        {0,0,0,0,0,0,0,0,0,0},
        {6,5,4,2,0,0,0,-1,-1,-2},
        {-2,-2,0,3,5,4,2,0,-1,-2},
        {-2,-1,0,0,0,2,4,5,6,6},
        {3,2,0,-1,-1,1,3,4,3,2},
        {5,4,2,0,-1,1,3,4,5,4}
    };
    int pw = (lw - 5 * 8) / 6;
    for (int i = 0; i < 6; i++) {
        pw_rect r = {lx + i * (pw + 8), y, pw, 30};
        g_hit.eq_preset[i] = r;
        bool match = true;
        for (int b = 0; b < PW_STUDIO_EQ_BANDS; b++)
            if (g_fx.eq_bands[b] != eq_presets[i][b]) { match = false; break; }
        st_btn(app, r, pnames[i], match ? PW_SEL : PW_PANEL2, match ? PW_ACCENT : PW_TEXT);
        if (match) pw_rect_stroke(&app->studio_win->canvas, r, PW_ACCENT, 1);
    }
    y += 56;
    /* 横向 10 条竖滑杆：更像传统图示均衡器，一屏放得下 */
    int bw = (lw - 9 * 8) / 10;
    int bar_h = 160;
    for (int i = 0; i < PW_STUDIO_EQ_BANDS; i++) {
        int x = lx + i * (bw + 8);
        pw_rect track = {x + bw/2 - 5, y, 10, bar_h};
        g_hit.eq_slider[i] = track;
        pw_roundrect(&app->studio_win->canvas, track, 4, PW_PANEL3);
        float f = (g_fx.eq_bands[i] + 12.0f) / 24.0f;
        if (f < 0) f = 0;
        if (f > 1) f = 1;
        int cy = track.y + (int)(track.h * (1.0f - f));
        int zy = track.y + track.h / 2;
        uint32_t col = g_fx.eq_bands[i] > 0.1f ? PW_ACCENT : (g_fx.eq_bands[i] < -0.1f ? PW_GOLD : PW_TEXT_DARK);
        pw_roundrect(&app->studio_win->canvas,
                     (pw_rect){track.x, cy < zy ? cy : zy, track.w, (cy < zy ? zy : cy) - (cy < zy ? cy : zy)},
                     4, col);
        pw_roundrect(&app->studio_win->canvas, (pw_rect){track.x - 4, cy - 5, track.w + 8, 10}, 5, PW_TEXT);
        char db[24], fr[16];
        snprintf(db, sizeof(db), "%+.1f", g_fx.eq_bands[i]);
        snprintf(fr, sizeof(fr), pw_studio_eq_freqs[i] >= 1000 ? "%dk" : "%d",
                 pw_studio_eq_freqs[i] >= 1000 ? pw_studio_eq_freqs[i] / 1000 : pw_studio_eq_freqs[i]);
        int tw = 0; pw_font_measure_w(app->font, db, 10, &tw, NULL, WT_REG);
        st_text(app, (pw_rect){x, track.y - 18, bw, 18}, x + (bw - tw)/2, track.y - 16, db, 10, PW_TEXT, WT_REG);
        tw = 0; pw_font_measure_w(app->font, fr, 10, &tw, NULL, WT_REG);
        st_text(app, (pw_rect){x, track.y + bar_h + 6, bw, 18}, x + (bw - tw)/2, track.y + bar_h + 6, fr, 10, PW_TEXT, WT_REG);
    }
    y += bar_h + 34;
    g_hit.eq_reset = (pw_rect){lx, y, 120, 36};
    g_hit.eq_render = (pw_rect){lx + 132, y, 160, 36};
    st_btn(app, g_hit.eq_reset, "重置 EQ", PW_PANEL2, PW_TEXT);
    st_btn(app, g_hit.eq_render, "渲染到导出目录", PW_ACCENT2, 0xFFFFFFFF);
    st_text(app, (pw_rect){lx + 304, y, lw - 304, 36}, lx + 304, y + 10,
            "拖动滑块调各频段；参数在点「渲染 / 导出」时生效，不打断播放。", 11, PW_TEXT_DARK, WT_REG);
}

static void st_render_convert(pw_app *app, int lx, int lw, int y) {
    st_text(app, (pw_rect){lx, y, lw, 24}, lx, y, "转码输出格式", 13, PW_TEXT_DIM, WT_BOLD);
    y += 34;
    const pw_model_caps *caps = pw_model_caps_for(app->dev ? app->dev->model : "");
    for (int i = 0; i < 4; i++) {
        int col = i % 2, row = i / 2;
        pw_rect r = {lx + col * (lw/2), y + row * 48, lw/2 - 12, 40};
        g_hit.cv_target[i] = r;
        bool ok = (caps && pw_model_supports_audio(caps, g_cv_exts[i])) || !caps;
        int tw = 0; pw_font_measure_w(app->font, g_cv_exts[i], 13, &tw, NULL, WT_REG);
        char label[64];
        snprintf(label, sizeof(label), ".%s%s", g_cv_exts[i], ok ? "  ✓ 设备支持" : "  ✗ 设备不支持");
        bool active = (g_cv_target == i);
        pw_roundrect(&app->studio_win->canvas, r, 8, active ? PW_SEL : PW_PANEL2);
        if (active) pw_rect_stroke(&app->studio_win->canvas, r, PW_ACCENT, 1);
        st_text(app, r, r.x + 16, r.y + 11, label, 13, ok ? PW_TEXT : PW_TEXT_DARK, active ? WT_BOLD : WT_REG);
        (void)tw;
    }
    y += 108;
    st_text(app, (pw_rect){lx, y, lw, 48}, lx, y,
            "转码在「导出」时按目标格式执行；无均衡器/剪辑参数时走 ffmpeg 默认参数（mp3 320k 等）。", 11, PW_TEXT_DARK, WT_REG);
    y += 54;
    g_hit.cv_apply = (pw_rect){lx, y, 160, 36};
    st_btn(app, g_hit.cv_apply, "用此格式导出", PW_ACCENT2, 0xFFFFFFFF);
}

static void st_render_lrc(pw_app *app, int lx, int lw, int y) {
    g_hit.lrc_load = (pw_rect){lx, y, 96, 32};
    g_hit.lrc_scan = (pw_rect){lx + 104, y, 136, 32};
    g_hit.lrc_save = (pw_rect){lx + 248, y, 96, 32};
    g_hit.lrc_add  = (pw_rect){lx + 352, y, 96, 32};
    g_hit.lrc_del  = (pw_rect){lx + 456, y, 72, 32};
    g_hit.lrc_sort = (pw_rect){lx + 536, y, 80, 32};
    st_btn(app, g_hit.lrc_load, "载入 .lrc", PW_PANEL2, PW_TEXT);
    st_btn(app, g_hit.lrc_scan, "扫描歌词目录…", PW_PANEL2, PW_TEXT);
    st_btn(app, g_hit.lrc_save, "保存 .lrc", PW_ACCENT2, 0xFFFFFFFF);
    st_btn(app, g_hit.lrc_add,  "新增行", PW_PANEL2, PW_TEXT);
    st_btn(app, g_hit.lrc_del,  "删除", PW_PANEL2, PW_TEXT);
    st_btn(app, g_hit.lrc_sort, "排序", PW_PANEL2, PW_TEXT);
    y += 40;
    /* 当前行时间微调 */
    int mw = (lw - 20) / 4;
    static const char *dlabels[4] = { "-1s", "-0.1s", "+0.1s", "+1s" };
    for (int i = 0; i < 4; i++) {
        g_hit.lrc_tminus[i] = (pw_rect){lx + i * (mw + 6), y, mw, 28};
        st_btn(app, g_hit.lrc_tminus[i], dlabels[i], PW_PANEL2, PW_TEXT);
    }
    g_hit.lrc_align = (pw_rect){lx + 4 * (mw + 6), y, lw - 4 * (mw + 6), 28};
    st_btn(app, g_hit.lrc_align, "对准播放位置", PW_ACCENT2, 0xFFFFFFFF);
    y += 36;
    st_text(app, (pw_rect){lx, y, lw, 20}, lx, y + 2,
            "全局偏移", 11, PW_TEXT_DIM, WT_REG);
    g_hit.lrc_offset_minus = (pw_rect){lx + 72, y, 84, 26};
    g_hit.lrc_offset_plus  = (pw_rect){lx + 164, y, 84, 26};
    st_btn(app, g_hit.lrc_offset_minus, "-0.1s", PW_PANEL2, PW_TEXT);
    st_btn(app, g_hit.lrc_offset_plus,  "+0.1s", PW_PANEL2, PW_TEXT);
    char off[64];
    snprintf(off, sizeof(off), "offset: %+d ms", g_lrc ? g_lrc->offset_ms : 0);
    st_text(app, (pw_rect){lx + 260, y, lw - 260, 26}, lx + 260, y + 4, off, 11, PW_ACCENT, WT_REG);
    y += 36;

    /* 歌词编辑列表 */
    int n = g_lrc ? g_lrc->n : 0;
    int maxrows = 11;
    if (g_lrc_sel >= n) g_lrc_sel = n > 0 ? n - 1 : 0;
    if (g_lrc_scroll > g_lrc_sel) g_lrc_scroll = g_lrc_sel;
    if (g_lrc_scroll + maxrows <= g_lrc_sel) g_lrc_scroll = g_lrc_sel - maxrows + 1;
    if (g_lrc_scroll < 0) g_lrc_scroll = 0;
    pw_canvas *c = &app->studio_win->canvas;
    pw_roundrect(c, (pw_rect){lx, y, lw, maxrows * 30}, 8, PW_PANEL2);
    g_hit.lrc_nrows = 0;
    for (int k = 0; k < maxrows && g_lrc_scroll + k < n && g_hit.lrc_nrows < 11; k++) {
        int i = g_lrc_scroll + k;
        pw_rect row = {lx + 4, y + k * 30 + 2, lw - 8, 28};
        g_hit.lrc_rows[g_hit.lrc_nrows] = row;
        g_hit.lrc_row_indices[g_hit.lrc_nrows] = i;
        g_hit.lrc_nrows++;
        bool sel = (i == g_lrc_sel);
        if (sel) pw_roundrect(c, row, 6, PW_SEL);
        char tstr[16];
        st_format_ms(g_lrc->lines[i].time_ms, tstr, sizeof(tstr));
        st_text(app, row, row.x + 10, row.y + 6, tstr, 11, sel ? PW_ACCENT : PW_TEXT_DIM, WT_REG);
        char txt[240];
        pw_font_ellipsize_w(app->font, g_lrc->lines[i].text, 12, lw - 128, txt, sizeof(txt), WT_REG);
        st_text(app, row, row.x + 84, row.y + 5, txt, 12, sel ? PW_TEXT : PW_TEXT_DIM, WT_REG);
    }
    y += maxrows * 30 + 10;
    /* 编辑当前行：时间 + 文本 */
    st_text(app, (pw_rect){lx, y, lw, 22}, lx, y + 3, "当前行（点时间或文本编辑，Enter 确认，Esc 取消）", 11, PW_TEXT_DARK, WT_REG);
    y += 24;
    char cur_t[16] = "";
    if (g_lrc && g_lrc_sel < n) st_format_ms(g_lrc->lines[g_lrc_sel].time_ms, cur_t, sizeof(cur_t));
    g_hit.lrc_time_box = (pw_rect){lx, y, 80, 32};
    pw_roundrect(c, g_hit.lrc_time_box, 6, g_lrc_edit == 2 ? PW_PANEL3 : PW_PANEL2);
    pw_rect_stroke(c, g_hit.lrc_time_box, g_lrc_edit == 2 ? PW_ACCENT : PW_LINE, 1);
    st_text(app, g_hit.lrc_time_box, g_hit.lrc_time_box.x + 10, g_hit.lrc_time_box.y + 9,
            g_lrc_edit == 2 ? g_text_edit : cur_t, 12, PW_TEXT, WT_REG);
    if (g_lrc_edit == 2) st_input_cursor(app, g_hit.lrc_time_box, g_text_edit, 12,
                                          g_hit.lrc_time_box.x + 10, g_hit.lrc_time_box.y + 9);
    g_hit.lrc_text_box = (pw_rect){lx + 88, y, lw - 88, 32};
    pw_roundrect(c, g_hit.lrc_text_box, 6, g_lrc_edit == 1 ? PW_PANEL3 : PW_PANEL2);
    pw_rect_stroke(c, g_hit.lrc_text_box, g_lrc_edit == 1 ? PW_ACCENT : PW_LINE, 1);
    char cur_txt[400] = "";
    if (g_lrc && g_lrc_sel < n) snprintf(cur_txt, sizeof(cur_txt), "%s", g_lrc->lines[g_lrc_sel].text);
    char e[300];
    pw_font_ellipsize_w(app->font, g_lrc_edit == 1 ? g_text_edit : cur_txt, 12, g_hit.lrc_text_box.w - 24, e, sizeof(e), WT_REG);
    st_text(app, g_hit.lrc_text_box, g_hit.lrc_text_box.x + 10, g_hit.lrc_text_box.y + 9, e, 12, PW_TEXT, WT_REG);
    if (g_lrc_edit == 1) st_input_cursor(app, g_hit.lrc_text_box, g_text_edit, 12,
                                          g_hit.lrc_text_box.x + 10, g_hit.lrc_text_box.y + 9);
}

static void st_render_edit(pw_app *app, int lx, int lw, int y) {
    int dur = pw_studio_probe_duration_ms(g_src);
    int st = g_fx.trim_start_ms, en = g_fx.trim_end_ms > 0 ? g_fx.trim_end_ms : dur;
    char buf[64];
    st_text(app, (pw_rect){lx, y, lw, 24}, lx, y, "裁切 / 淡入淡出 / 音量（轻量 ffmpeg 渲染）", 13, PW_TEXT_DIM, WT_BOLD);
    y += 34;
    st_text(app, (pw_rect){lx, y, 90, 28}, lx, y + 6, "起点", 12, PW_TEXT, WT_REG);
    g_hit.ed_start_minus = (pw_rect){lx + 90, y, 72, 28};
    g_hit.ed_start_plus  = (pw_rect){lx + 168, y, 72, 28};
    st_btn(app, g_hit.ed_start_minus, "-1s", PW_PANEL2, PW_TEXT);
    st_btn(app, g_hit.ed_start_plus,  "+1s", PW_PANEL2, PW_TEXT);
    st_format_ms(st, buf, sizeof(buf));
    st_text(app, (pw_rect){lx + 250, y, 140, 28}, lx + 250, y + 6, buf, 12, PW_ACCENT, WT_REG);
    y += 36;
    st_text(app, (pw_rect){lx, y, 90, 28}, lx, y + 6, "终点", 12, PW_TEXT, WT_REG);
    g_hit.ed_end_minus = (pw_rect){lx + 90, y, 72, 28};
    g_hit.ed_end_plus  = (pw_rect){lx + 168, y, 72, 28};
    st_btn(app, g_hit.ed_end_minus, "-1s", PW_PANEL2, PW_TEXT);
    st_btn(app, g_hit.ed_end_plus,  "+1s", PW_PANEL2, PW_TEXT);
    st_format_ms(en, buf, sizeof(buf));
    st_text(app, (pw_rect){lx + 250, y, 140, 28}, lx + 250, y + 6, buf, 12, PW_ACCENT, WT_REG);
    y += 40;
    st_text(app, (pw_rect){lx, y, 90, 28}, lx, y + 6, "淡入", 12, PW_TEXT, WT_REG);
    g_hit.ed_fi_minus = (pw_rect){lx + 90, y, 72, 28};
    g_hit.ed_fi_plus  = (pw_rect){lx + 168, y, 72, 28};
    st_btn(app, g_hit.ed_fi_minus, "-0.5s", PW_PANEL2, PW_TEXT);
    st_btn(app, g_hit.ed_fi_plus,  "+0.5s", PW_PANEL2, PW_TEXT);
    snprintf(buf, sizeof(buf), "%.1f s", g_fx.fade_in_ms / 1000.0);
    st_text(app, (pw_rect){lx + 250, y, 140, 28}, lx + 250, y + 6, buf, 12, PW_ACCENT, WT_REG);
    y += 36;
    st_text(app, (pw_rect){lx, y, 90, 28}, lx, y + 6, "淡出", 12, PW_TEXT, WT_REG);
    g_hit.ed_fo_minus = (pw_rect){lx + 90, y, 72, 28};
    g_hit.ed_fo_plus  = (pw_rect){lx + 168, y, 72, 28};
    st_btn(app, g_hit.ed_fo_minus, "-0.5s", PW_PANEL2, PW_TEXT);
    st_btn(app, g_hit.ed_fo_plus,  "+0.5s", PW_PANEL2, PW_TEXT);
    snprintf(buf, sizeof(buf), "%.1f s", g_fx.fade_out_ms / 1000.0);
    st_text(app, (pw_rect){lx + 250, y, 140, 28}, lx + 250, y + 6, buf, 12, PW_ACCENT, WT_REG);
    y += 36;
    st_text(app, (pw_rect){lx, y, 90, 28}, lx, y + 6, "音量", 12, PW_TEXT, WT_REG);
    g_hit.ed_vol_minus = (pw_rect){lx + 90, y, 72, 28};
    g_hit.ed_vol_plus  = (pw_rect){lx + 168, y, 72, 28};
    st_btn(app, g_hit.ed_vol_minus, "-1dB", PW_PANEL2, PW_TEXT);
    st_btn(app, g_hit.ed_vol_plus,  "+1dB", PW_PANEL2, PW_TEXT);
    snprintf(buf, sizeof(buf), "%+.1f dB", g_fx.volume_db);
    st_text(app, (pw_rect){lx + 250, y, 140, 28}, lx + 250, y + 6, buf, 12, PW_ACCENT, WT_REG);
    y += 44;
    st_text(app, (pw_rect){lx, y, lw, 48}, lx, y,
            "裁切起点会把歌词时间轴同步前移；淡出按渲染后实际时长计算。处理为同步 ffmpeg，大文件会等几秒。", 11, PW_TEXT_DARK, WT_REG);
    y += 56;
    g_hit.ed_process = (pw_rect){lx, y, 190, 36};
    st_btn(app, g_hit.ed_process, "渲染到导出目录", PW_ACCENT2, 0xFFFFFFFF);
}

static char *meta_field_ptr(int idx) {
    switch (idx) {
        case 0: return g_meta.title;
        case 1: return g_meta.artist;
        case 2: return g_meta.album;
        case 3: return g_meta.genre;
        case 4: return g_meta.comment;
        default: return NULL;
    }
}
static size_t meta_field_cap(int idx) {
    static const size_t caps[5] = { sizeof(g_meta.title), sizeof(g_meta.artist), sizeof(g_meta.album),
                                    sizeof(g_meta.genre), sizeof(g_meta.comment) };
    return (idx >= 0 && idx < 5) ? caps[idx] : 64;
}

static void st_render_meta(pw_app *app, int lx, int lw, int y) {
    static const char *labels[5] = { "标题 (TIT2)", "艺人 (TPE1)", "专辑 (TALB)", "流派 (TCON)", "备注 (COMM)" };
    st_text(app, (pw_rect){lx, y, lw, 24}, lx, y, "媒体元信息（写入 mp3 的 ID3v2.3 标签，不重新编码音频）", 13, PW_TEXT_DIM, WT_BOLD);
    y += 32;
    for (int i = 0; i < 5; i++) {
        st_text(app, (pw_rect){lx, y, 110, 32}, lx, y + 8, labels[i], 12, PW_TEXT, WT_REG);
        pw_rect box = {lx + 118, y, lw - 118, 32};
        g_hit.meta_field[i] = box;
        bool focus = (g_lrc_edit == 10 + i);
        pw_roundrect(&app->studio_win->canvas, box, 6, focus ? PW_PANEL3 : PW_PANEL2);
        pw_rect_stroke(&app->studio_win->canvas, box, focus ? PW_ACCENT : PW_LINE, 1);
        const char *val = focus ? g_text_edit : meta_field_ptr(i);
        char e[280];
        pw_font_ellipsize(app->font, val, 12, box.w - 24, e, sizeof(e));
        st_text(app, box, box.x + 10, box.y + 9, e, 12, PW_TEXT, WT_REG);
        if (focus) st_input_cursor(app, box, g_text_edit, 12, box.x + 10, box.y + 9);
        y += 40;
    }
    y += 8;
    g_hit.meta_reload = (pw_rect){lx, y, 140, 36};
    g_hit.meta_save = (pw_rect){lx + 152, y, 200, 36};
    st_btn(app, g_hit.meta_reload, "从文件重新读取", PW_PANEL2, PW_TEXT);
    st_btn(app, g_hit.meta_save, "保存元信息到源文件", PW_ACCENT2, 0xFFFFFFFF);
    y += 52;
    st_text(app, (pw_rect){lx, y, lw, 48}, lx, y,
            "注：直接写回源 mp3 文件（非 mp3 格式请先「转码」导出后再写）。导出时也会带上这里的标题/艺人/专辑/流派。", 11, PW_TEXT_DARK, WT_REG);
}

static void st_render_export(pw_app *app, int lx, int lw, int y) {
    st_text(app, (pw_rect){lx, y, lw, 24}, lx, y, "导出目标", 13, PW_TEXT_DIM, WT_BOLD);
    y += 32;
    static const char *dnames[2] = { "本机媒体库（music/）", "WALKMAN 设备（MUSIC/）" };
    for (int i = 0; i < 2; i++) {
        g_hit.ex_dest[i] = (pw_rect){lx + i * (lw/2), y, lw/2 - 12, 38};
        bool act = (g_export_dest == i);
        pw_roundrect(&app->studio_win->canvas, g_hit.ex_dest[i], 8, act ? PW_SEL : PW_PANEL2);
        if (act) pw_rect_stroke(&app->studio_win->canvas, g_hit.ex_dest[i], PW_ACCENT, 1);
        st_text(app, g_hit.ex_dest[i], g_hit.ex_dest[i].x + 14, g_hit.ex_dest[i].y + 10,
                dnames[i], 12, act ? PW_TEXT : PW_TEXT_DIM, act ? WT_BOLD : WT_REG);
    }
    y += 48;
    st_text(app, (pw_rect){lx, y, lw, 22}, lx, y + 2, "根目录（可点击编辑，或「浏览…」选择）", 11, PW_TEXT_DIM, WT_REG);
    y += 26;
    g_hit.ex_root = (pw_rect){lx, y, lw - 104, 36};
    pw_roundrect(&app->studio_win->canvas, g_hit.ex_root, 6, g_lrc_edit == 5 ? PW_PANEL3 : PW_PANEL2);
    pw_rect_stroke(&app->studio_win->canvas, g_hit.ex_root, g_lrc_edit == 5 ? PW_ACCENT : PW_LINE, 1);
    char e[380];
    pw_font_ellipsize(app->font, g_export_root, 12, g_hit.ex_root.w - 24, e, sizeof(e));
    st_text(app, g_hit.ex_root, g_hit.ex_root.x + 10, g_hit.ex_root.y + 10, e, 12, PW_TEXT, WT_REG);
    if (g_lrc_edit == 5) st_input_cursor(app, g_hit.ex_root, g_text_edit, 12,
                                          g_hit.ex_root.x + 10, g_hit.ex_root.y + 10);
    g_hit.ex_browse = (pw_rect){lx + lw - 96, y, 96, 36};
    st_btn(app, g_hit.ex_browse, "浏览…", PW_ACCENT2, 0xFFFFFFFF);
    y += 48;
    st_text(app, (pw_rect){lx, y, 90, 32}, lx, y + 7, "作者", 12, PW_TEXT, WT_REG);
    g_hit.ex_artist_box = (pw_rect){lx + 90, y, (lw - 90)/2 - 6, 32};
    pw_roundrect(&app->studio_win->canvas, g_hit.ex_artist_box, 6, g_lrc_edit == 3 ? PW_PANEL3 : PW_PANEL2);
    pw_rect_stroke(&app->studio_win->canvas, g_hit.ex_artist_box, g_lrc_edit == 3 ? PW_ACCENT : PW_LINE, 1);
    st_text(app, g_hit.ex_artist_box, g_hit.ex_artist_box.x + 10, g_hit.ex_artist_box.y + 9,
            g_artist[0] ? g_artist : "（未知艺人）", 12, g_artist[0] ? PW_TEXT : PW_TEXT_DARK, WT_REG);
    if (g_lrc_edit == 3) st_input_cursor(app, g_hit.ex_artist_box, g_text_edit, 12,
                                          g_hit.ex_artist_box.x + 10, g_hit.ex_artist_box.y + 9);
    g_hit.ex_title_box = (pw_rect){lx + 90 + (lw - 90)/2 + 6, y, (lw - 90)/2 - 6, 32};
    pw_roundrect(&app->studio_win->canvas, g_hit.ex_title_box, 6, g_lrc_edit == 4 ? PW_PANEL3 : PW_PANEL2);
    pw_rect_stroke(&app->studio_win->canvas, g_hit.ex_title_box, g_lrc_edit == 4 ? PW_ACCENT : PW_LINE, 1);
    char te[180];
    pw_font_ellipsize_w(app->font, g_title, 12, g_hit.ex_title_box.w - 24, te, sizeof(te), WT_REG);
    st_text(app, g_hit.ex_title_box, g_hit.ex_title_box.x + 10, g_hit.ex_title_box.y + 9,
            te[0] ? te : "（媒体名称）", 12, g_title[0] ? PW_TEXT : PW_TEXT_DARK, WT_REG);
    if (g_lrc_edit == 4) st_input_cursor(app, g_hit.ex_title_box, g_text_edit, 12,
                                          g_hit.ex_title_box.x + 10, g_hit.ex_title_box.y + 9);
    y += 44;
    char base[600];
    snprintf(base, sizeof(base), "%.120s-%.200s", g_artist[0] ? g_artist : "未知艺人", g_title[0] ? g_title : "未命名");
    char preview[1400];
    snprintf(preview, sizeof(preview), "导出路径：%.600s/%s/%.320s/%.320s.%s（+同名 .lrc）",
             g_export_root, g_export_dest == PW_STUDIO_DEST_LIBRARY ? "music" : "MUSIC",
             base, base, g_cv_exts[g_cv_target]);
    char pe[500];
    pw_font_ellipsize(app->font, preview, 11, lw, pe, sizeof(pe));
    st_text(app, (pw_rect){lx, y, lw, 48}, lx, y + 4, pe, 11, PW_TEXT_DIM, WT_REG);
    y += 54;
    g_hit.ex_apply = (pw_rect){lx, y, 180, 38};
    st_btn(app, g_hit.ex_apply, "导出", PW_ACCENT2, 0xFFFFFFFF);
    st_text(app, (pw_rect){lx + 194, y, lw - 194, 38}, lx + 194, y + 11,
            "单向写入，不覆盖现有同名文件之外的目录", 11, PW_TEXT_DARK, WT_REG);
}

void pw_studio_ui_render(pw_app *app) {
    if (!app->studio_show || !app->studio_win) return;
    pw_window *w = app->studio_win;
    pw_canvas *c = &w->canvas;
    int W = w->width, H = w->height;
    pw_fill(c, (pw_rect){0, 0, W, H}, PW_BG);
    int lx = 24, lw = W - 48, y = STU_BODY_Y + 18;

    static const char *tab_names[ST_TABS] = { "均衡器", "转码", "歌词", "音频编辑", "导出", "元信息" };
    for (int i = 0; i < ST_TABS; i++) {
        int tw = 104;
        g_hit.tab[i] = (pw_rect){lx + i * (tw + 8), STU_HEADER_H + 6, tw, STU_TAB_H - 10};
        bool act = (i == (int)g_tab);
        bool hov = rect_contains(g_hit.tab[i], w->mouse_x, w->mouse_y);
        pw_roundrect(c, g_hit.tab[i], 8, act ? PW_SEL : (hov ? PW_HOVER : PW_PANEL2));
        if (act) pw_rect_stroke(c, g_hit.tab[i], PW_ACCENT, 1);
        int tw2 = 0; pw_font_measure_w(app->font, tab_names[i], 13, &tw2, NULL, act ? WT_BOLD : WT_REG);
        st_text(app, g_hit.tab[i], g_hit.tab[i].x + (tw - tw2)/2, g_hit.tab[i].y + 8,
                tab_names[i], 13, act ? PW_TEXT : PW_TEXT_DIM, act ? WT_BOLD : WT_REG);
    }
    pw_fill(c, (pw_rect){0, STU_BODY_Y - 1, W, 1}, PW_LINE);

    /* EQ 拖动：按住左键时随鼠标 y 连续调节 */
    if (!w->mouse_down) g_eq_drag = -1;
    else if (g_eq_drag >= 0 && g_eq_drag < PW_STUDIO_EQ_BANDS && g_tab == TAB_EQ)
        st_eq_set_from_y(g_eq_drag, w->mouse_y);

    switch (g_tab) {
        case TAB_EQ:      st_render_eq(app, lx, lw, y); break;
        case TAB_CONVERT: st_render_convert(app, lx, lw, y); break;
        case TAB_LRC:     st_render_lrc(app, lx, lw, y); break;
        case TAB_EDIT:    st_render_edit(app, lx, lw, y); break;
        case TAB_EXPORT:  st_render_export(app, lx, lw, y); break;
        case TAB_META:    st_render_meta(app, lx, lw, y); break;
    }

    /* 状态条 */
    pw_fill(c, (pw_rect){0, H - 42, W, 42}, PW_PANEL2);
    pw_fill(c, (pw_rect){0, H - 42, W, 1}, PW_LINE);
    if (g_status[0] && (int)time(NULL) < g_status_until) {
        char e[420];
        pw_font_ellipsize(app->font, g_status, 12, W - 48, e, sizeof(e));
        st_text(app, (pw_rect){24, H - 42, W - 48, 42}, 24, H - 29, e, 12, PW_ACCENT, WT_REG);
    } else {
        st_text(app, (pw_rect){24, H - 42, W - 48, 42}, 24, H - 29,
                "工作室：参数仅在你点「渲染 / 导出」时生效，播放与媒体库不会被实时改写", 11, PW_TEXT_DARK, WT_REG);
    }
    /* 标题栏最后画 */
    pw_fill(c, (pw_rect){0, 0, W, STU_HEADER_H}, PW_PANEL);
    pw_fill(c, (pw_rect){0, STU_HEADER_H - 1, W, 1}, PW_LINE);
    st_text(app, (pw_rect){20, 0, W - 40, STU_HEADER_H}, 20, 16, "音乐工作室", 18, PW_TEXT, WT_BOLD);
    char sub[300];
    snprintf(sub, sizeof(sub), "%.250s", g_title[0] ? g_title : "从当前播放曲目读取");
    st_text(app, (pw_rect){130, 0, W - 330, STU_HEADER_H}, 130, 22, sub, 12, PW_TEXT_DIM, WT_REG);
    g_hit.import_btn = (pw_rect){W - 300, 10, 116, 36};
    g_hit.preview_btn = (pw_rect){W - 176, 10, 156, 36};
    st_btn(app, g_hit.import_btn, "导入音频…", PW_PANEL2, PW_TEXT);
    st_btn(app, g_hit.preview_btn, g_preview_pid > 0 ? "停止预览" : "试听预览",
           g_preview_pid > 0 ? PW_SEL : PW_ACCENT2, g_preview_pid > 0 ? PW_ACCENT : 0xFFFFFFFF);
}

/* 生成渲染目标路径：~/.cache/powernwz/studio-render.<ext> */
static void st_render_path(char *out, size_t n, const char *ext) {
    const char *home = getenv("HOME");
    if (!home || !*home) home = "/tmp";
    snprintf(out, n, "%s/.cache/powernwz/studio-render.%s", home, ext);
}

static void st_do_render(pw_app *app) {
    if (!g_src[0]) { st_notify("请先在媒体库播放一首要编辑的曲目", 5); return; }
    char err[256] = {0};
    const char *ext = g_fx.target_ext[0] ? g_fx.target_ext : "mp3";
    char dst[4096];
    st_render_path(dst, sizeof(dst), ext);
    char dir[4096];
    snprintf(dir, sizeof(dir), "%s/.cache/powernwz", getenv("HOME") ? getenv("HOME") : "/tmp");
    mkdir(dir, 0755);
    if (pw_studio_process(g_src, dst, &g_fx, err, sizeof(err))) {
        st_notify("渲染完成；点「导出」按 作者-媒体名称 布局落盘", 5);
        snprintf(app->notice, sizeof(app->notice), "工作室渲染完成：%.200s", dst);
        app->notice_until = (int)time(NULL) + 6;
    } else st_fail("渲染失败", err);
}

static void st_do_export(pw_app *app) {
    if (!g_src[0]) { st_notify("请先在媒体库播放一首要编辑的曲目", 5); return; }
    if (!g_export_root[0]) { st_notify("请先设置导出根目录", 5); return; }
    if (g_export_dest == PW_STUDIO_DEST_WALKMAN && (!app->dev || !app->dev->connected)) {
        st_notify("WALKMAN 未连接，无法导出到设备", 5); return;
    }
    const char *ext = g_cv_exts[g_cv_target];
    char err[256] = {0};
    pw_studio_fx fx = g_fx;
    snprintf(fx.target_ext, sizeof(fx.target_ext), "%s", ext);
    /* 若需导出到与当前不同格式，先渲染到缓存再导出，避免二次占用设备 I/O；
       无效果时直接由 pw_studio_export 从源文件处理 */
    const char *use_src = g_src;
    char tmp_render[4096];
    if (!pw_studio_fx_is_identity(&fx)) {
        st_render_path(tmp_render, sizeof(tmp_render), ext);
        char rerr[256] = {0};
        if (!pw_studio_process(g_src, tmp_render, &fx, rerr, sizeof(rerr))) {
            st_fail("处理失败", rerr); return;
        }
        use_src = tmp_render;
        memset(&fx, 0, sizeof(fx));
        snprintf(fx.target_ext, sizeof(fx.target_ext), "%s", ext);
    }
    pw_studio_export_out out = {0};
    bool ok = pw_studio_export_as(g_export_root, g_artist, g_title, use_src, ext,
                                  &fx, g_lrc, (pw_studio_dest)g_export_dest,
                                  err, sizeof(err), &out);
    if (ok) {
        /* 把工作室编辑的元信息一并写入导出的 mp3（不改动音频流） */
        if (out.audio_path) {
            const char *odot = strrchr(out.audio_path, '.');
            if (odot && strcasecmp(odot + 1, "mp3") == 0) {
                pw_studio_meta m = g_meta;
                if (g_artist[0]) snprintf(m.artist, sizeof(m.artist), "%s", g_artist);
                if (g_title[0])  snprintf(m.title, sizeof(m.title), "%s", g_title);
                char merr[128] = {0};
                pw_studio_meta_save(out.audio_path, &m, merr, sizeof(merr));
            }
        }
        st_notify("导出完成", 5);
        snprintf(app->notice, sizeof(app->notice), "已导出：%.300s", out.audio_path ? out.audio_path : "");
        app->notice_until = (int)time(NULL) + 8;
        pw_studio_export_out_free(&out);
        /* 导出到当前正在展示的来源时刷新列表 */
        if ((g_export_dest == PW_STUDIO_DEST_WALKMAN && app->dev && app->dev->connected) ||
            (g_export_dest == PW_STUDIO_DEST_LIBRARY && app->dev && app->dev->local)) {
            extern void pw_reload_media(pw_app *, bool);
            pw_reload_media(app, false);
        }
    } else st_fail("导出失败", err);
}

static void st_lrc_save_to_current(pw_app *app) {
    if (!g_lrc) { st_notify("没有歌词可保存", 4); return; }
    pw_track *t = app->audio ? pw_audio_current(app->audio) : NULL;
    if (!t || !t->path) { st_notify("没有当前曲目", 4); return; }
    const char *dot = strrchr(t->path, '.');
    size_t stem_len = dot ? (size_t)(dot - t->path) : strlen(t->path);
    char *lrc_path = malloc(stem_len + 5);
    if (!lrc_path) return;
    memcpy(lrc_path, t->path, stem_len);
    strcpy(lrc_path + stem_len, ".lrc");
    char err[256] = {0};
    int written = pw_studio_lrc_save(g_lrc, lrc_path, err, sizeof(err));
    if (written >= 0) {
        st_notify("已保存同名 .lrc", 4);
        free(t->lrc_path);
        t->lrc_path = lrc_path;
        if (app->lyrics_path) { free(app->lyrics_path); app->lyrics_path = NULL; }
        if (app->lyrics) { pw_lyrics_free(app->lyrics); app->lyrics = NULL; }
    } else {
        st_fail("保存 .lrc 失败", err);
        free(lrc_path);
    }
}

static void st_lrc_load_dialog(void) {
    char cmd[1200];
    snprintf(cmd, sizeof(cmd), "kdialog --getopenfilename '%.1000s' '*.lrc|LRC 歌词文件' 2>/dev/null",
             g_src[0] ? g_src : "/home");
    FILE *pf = popen(cmd, "r");
    if (!pf) return;
    char buf[1024] = {0};
    if (fgets(buf, sizeof(buf), pf)) {
        buf[strcspn(buf, "\r\n")] = 0;
        if (buf[0]) {
            char err[256] = {0};
            pw_studio_lrc *nl = pw_studio_lrc_load(buf, err, sizeof(err));
            if (nl) {
                if (g_lrc) pw_studio_lrc_free(g_lrc);
                g_lrc = nl; g_lrc_sel = g_lrc_scroll = 0;
                st_notify("歌词已载入", 4);
            } else st_fail("载入失败", err);
        }
    }
    pclose(pf);
}

/* 实时预览：直接用 ffplay -af 流式播放源文件 + 当前滤镜，不预先渲染文件。
   调 EQ / 淡入淡出 / 音量后，松手约 250ms 自动从当前位置无缝续播新参数。 */
static bool g_preview_paused_main = false;
static int64_t g_preview_pos_ms = 0;
static int64_t g_preview_started_ms = 0;
static int64_t g_preview_dur_ms = 0;
static int64_t g_preview_rearm_at = 0;   /* 0=无需重排；否则到点重启 ffplay 应用新滤镜 */
static pw_studio_fx g_preview_fx;

static void st_preview_stop(pw_app *app, bool resume_main) {
    g_preview_rearm_at = 0;
    if (g_preview_pid > 0) {
        kill(g_preview_pid, SIGCONT);
        kill(g_preview_pid, SIGTERM);
        int st;
        for (int i = 0; i < 10; i++) {
            if (waitpid(g_preview_pid, &st, WNOHANG) == g_preview_pid) break;
            usleep(10000);
        }
        if (waitpid(g_preview_pid, &st, WNOHANG) != g_preview_pid) {
            kill(g_preview_pid, SIGKILL);
            waitpid(g_preview_pid, &st, 0);
        }
        g_preview_pid = -1;
    }
    if (resume_main && g_preview_paused_main && app && app->audio) {
        g_preview_paused_main = false;
        pw_audio_play(app->audio);
    }
}

/* 立即重启预览 ffplay（从 g_preview_pos_ms 续播，套用 g_preview_fx） */
static void st_preview_spawn(pw_app *app) {
    st_preview_stop(app, false);
    if (!g_src[0]) return;

    /* 构造 -af：裁切/淡入淡出/EQ/音量，与导出共用 pw_studio_fx_filter */
    int dur = g_preview_dur_ms > 0 ? (int)g_preview_dur_ms : pw_studio_probe_duration_ms(g_src);
    char *filter = pw_studio_fx_filter(&g_preview_fx, dur);
    char seek[32];
    int seek_ms = (int)g_preview_pos_ms;
    if (g_preview_fx.trim_start_ms > 0 && seek_ms < g_preview_fx.trim_start_ms)
        seek_ms = g_preview_fx.trim_start_ms;
    snprintf(seek, sizeof(seek), "%.3f", seek_ms / 1000.0);

    pid_t ppid = getpid();
    pid_t pid = fork();
    if (pid < 0) { free(filter); return; }
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != ppid) _exit(1);
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) { dup2(dn, 0); close(dn); }
        if (freopen("/dev/null", "w", stderr) == NULL) {}
        char vol[16];
        snprintf(vol, sizeof(vol), "%d", app->audio ? app->audio->volume : 70);
        int n = 0;
        char *argv[24];
        argv[n++] = (char *)"ffplay";
        argv[n++] = (char *)"-nodisp";
        argv[n++] = (char *)"-autoexit";
        argv[n++] = (char *)"-loglevel";
        argv[n++] = (char *)"error";
        argv[n++] = (char *)"-ss";
        argv[n++] = seek;
        argv[n++] = (char *)"-volume";
        argv[n++] = vol;
        if (filter) { argv[n++] = (char *)"-af"; argv[n++] = filter; }
        argv[n++] = g_src;
        argv[n] = NULL;
        execvp("ffplay", argv);
        _exit(127);
    }
    free(filter);
    g_preview_pid = pid;
    g_preview_started_ms = now_ms();
    g_preview_fx = g_fx;
}

static void st_preview_toggle(pw_app *app) {
    if (g_preview_pid != -1 || g_preview_paused_main) {
        st_preview_stop(app, true);
        st_notify("已停止实时预览", 3);
        return;
    }
    if (!g_src[0]) { st_notify("没有可预览的源音频", 4); return; }
    if (app->audio && app->audio->playing) {
        pw_audio_pause(app->audio);
        g_preview_paused_main = true;
    }
    g_preview_pos_ms = 0;
    g_preview_dur_ms = pw_studio_probe_duration_ms(g_src);
    g_preview_fx = g_fx;
    st_preview_spawn(app);
    st_notify("实时预览中：调参数后松手即生效", 5);
}

/* 参数变化：记录待重启，250ms 防抖（拖动滑块时不至于每像素重启一次 ffplay） */
static void st_preview_param_changed(void) {
    if (g_preview_pid > 0) g_preview_rearm_at = now_ms() + 250;
}

/* 主循环每帧调用：更新预览进度、防抖重启、回收结束的预览进程 */
void pw_studio_ui_tick(pw_app *app) {
    /* 用户在主界面主动播放了音乐：立即停掉预览，避免两路混音 */
    if (g_preview_pid != -1 && app && app->audio && app->audio->playing) {
        st_preview_stop(app, false);
        return;
    }
    if (g_preview_pid > 0) {
        int64_t t = now_ms();
        int64_t dur = g_preview_dur_ms > 0 ? g_preview_dur_ms : pw_studio_probe_duration_ms(g_src);
        /* 若做了裁切，播放到裁切终点就停止/循环 */
        if (g_preview_fx.trim_end_ms > 0 &&
            g_preview_pos_ms + (t - g_preview_started_ms) >= g_preview_fx.trim_end_ms) {
            st_preview_stop(app, true);
            st_notify("预览播放完毕", 3);
            return;
        }
        if (dur > 0 && g_preview_pos_ms + (t - g_preview_started_ms) >= dur) {
            st_preview_stop(app, true);
            st_notify("预览播放完毕", 3);
            return;
        }
        if (g_preview_rearm_at > 0 && t >= g_preview_rearm_at) {
            g_preview_pos_ms += (t - g_preview_started_ms);
            if (dur > 0 && g_preview_pos_ms >= dur) g_preview_pos_ms = 0;
            g_preview_rearm_at = 0;
            st_preview_spawn(app);
            return;
        }
        int st;
        if (waitpid(g_preview_pid, &st, WNOHANG) == g_preview_pid) {
            g_preview_pid = -1;
            g_preview_rearm_at = 0;
            if (g_preview_paused_main && app && app->audio) {
                g_preview_paused_main = false;
                pw_audio_play(app->audio);
            }
        }
    }
}

/* 导入音频：kdialog 选文件后作为工作室当前源，自动载入同名 .lrc */
static void st_import_dialog(void) {
    char cmd[1200];
    snprintf(cmd, sizeof(cmd),
             "kdialog --getopenfilename '%.1000s' '*.mp3 *.wav *.flac *.m4a *.ogg *.wma *.aac|音频文件' 2>/dev/null",
             g_src[0] ? g_src : "/home");
    FILE *pf = popen(cmd, "r");
    if (!pf) return;
    char buf[1024] = {0};
    if (fgets(buf, sizeof(buf), pf)) {
        buf[strcspn(buf, "\r\n")] = 0;
        if (buf[0]) {
            const char *slash = strrchr(buf, '/');
            const char *base = slash ? slash + 1 : buf;
            char stem[300];
            size_t n = strcspn(base, ".");
            if (n >= sizeof(stem)) n = sizeof(stem) - 1;
            memcpy(stem, base, n); stem[n] = 0;
            pw_studio_ui_set_source(buf, "", stem);
        }
    }
    pclose(pf);
}

/* 扫描歌词目录：按音频文件名主干匹配 .lrc（含大小写不敏感、忽略路径差异） */
static void st_lrc_scan_dialog(void) {
    char cmd[1200];
    snprintf(cmd, sizeof(cmd), "kdialog --getexistingdirectory '%.900s' 2>/dev/null",
             g_src[0] ? g_src : "/home");
    FILE *pf = popen(cmd, "r");
    char dir[1024] = {0};
    if (pf) {
        if (fgets(dir, sizeof(dir), pf)) dir[strcspn(dir, "\r\n")] = 0;
        pclose(pf);
    }
    if (!dir[0]) return;
    const char *slash = strrchr(g_src, '/');
    const char *base = slash ? slash + 1 : g_src;
    size_t stem_len = strcspn(base, ".");
    if (stem_len == 0 || stem_len >= 512) stem_len = 511;
    char stem[512];
    memcpy(stem, base, stem_len); stem[stem_len] = 0;
    DIR *d = opendir(dir);
    if (!d) { st_notify("无法打开歌词目录", 4); return; }
    struct dirent *e;
    char found[2048] = {0};
    while ((e = readdir(d)) != NULL) {
        const char *nm = e->d_name;
        const char *dot = strrchr(nm, '.');
        if (!dot || strcasecmp(dot + 1, "lrc") != 0) continue;
        size_t n = (size_t)(dot - nm);
        if (n != stem_len) continue;
        size_t k = 0;
        for (; k < n; k++) if (tolower((unsigned char)nm[k]) != tolower((unsigned char)stem[k])) break;
        if (k == n) {
            snprintf(found, sizeof(found), "%s/%s", dir, nm);
            break;
        }
    }
    closedir(d);
    if (!found[0]) {
        st_notify("该目录里没有与音频同名的 .lrc", 5);
        return;
    }
    char err[256] = {0};
    pw_studio_lrc *nl = pw_studio_lrc_load(found, err, sizeof(err));
    if (nl) {
        if (g_lrc) pw_studio_lrc_free(g_lrc);
        g_lrc = nl; g_lrc_sel = g_lrc_scroll = 0;
        st_notify("已匹配并载入歌词", 5);
    } else st_fail("歌词解析失败", err);
}

void pw_studio_ui_on_click(pw_app *app, int x, int y) {
    if (y < STU_HEADER_H) {
        if (rect_contains(g_hit.import_btn, x, y)) st_import_dialog();
        else if (rect_contains(g_hit.preview_btn, x, y)) st_preview_toggle(app);
        return;
    }
    for (int i = 0; i < ST_TABS; i++) {
        if (rect_contains(g_hit.tab[i], x, y)) { g_tab = (studio_tab)i; g_lrc_edit = 0; return; }
    }
    if (rect_contains(g_hit.import_btn, x, y)) { st_import_dialog(); return; }
    if (rect_contains(g_hit.preview_btn, x, y)) { st_preview_toggle(app); return; }
    g_lrc_edit = 0;
    app->cursor_visible = true;
    app->cursor_toggle = now_ms();
    switch (g_tab) {
    case TAB_EQ:
        for (int i = 0; i < 6; i++) {
            if (rect_contains(g_hit.eq_preset[i], x, y)) {
                static const float eq_presets[6][PW_STUDIO_EQ_BANDS] = {
                    {0,0,0,0,0,0,0,0,0,0},
                    {6,5,4,2,0,0,0,-1,-1,-2},
                    {-2,-2,0,3,5,4,2,0,-1,-2},
                    {-2,-1,0,0,0,2,4,5,6,6},
                    {3,2,0,-1,-1,1,3,4,3,2},
                    {5,4,2,0,-1,1,3,4,5,4}
                };
                for (int b = 0; b < PW_STUDIO_EQ_BANDS; b++) g_fx.eq_bands[b] = eq_presets[i][b];
                st_preview_param_changed();
                return;
            }
        }
        /* EQ 滑块：命中整条竖列（宽 bw+8），且「越靠上增益越大」（与图形一致：顶部 +12，底部 -12） */
        for (int i = 0; i < PW_STUDIO_EQ_BANDS; i++) {
            pw_rect hit = g_hit.eq_slider[i];
            hit.x -= 4; hit.w += 8; hit.y -= 16; hit.h += 32;
            if (rect_contains(hit, x, y)) {
                g_eq_drag = i;
                st_eq_set_from_y(i, y);
                return;
            }
        }
        if (rect_contains(g_hit.eq_reset, x, y)) {
            memset(g_fx.eq_bands, 0, sizeof(g_fx.eq_bands));
            st_preview_param_changed();
            return;
        }
        if (rect_contains(g_hit.eq_render, x, y)) { st_do_render(app); return; }
        break;
    case TAB_CONVERT:
        for (int i = 0; i < 4; i++)
            if (rect_contains(g_hit.cv_target[i], x, y)) { g_cv_target = i; return; }
        if (rect_contains(g_hit.cv_apply, x, y)) { g_tab = TAB_EXPORT; return; }
        break;
    case TAB_LRC: {
        if (rect_contains(g_hit.lrc_load, x, y)) { st_lrc_load_dialog(); return; }
        if (rect_contains(g_hit.lrc_scan, x, y)) { st_lrc_scan_dialog(); return; }
        if (rect_contains(g_hit.lrc_save, x, y)) { st_lrc_save_to_current(app); return; }
        if (rect_contains(g_hit.lrc_add, x, y)) {
            if (!g_lrc) g_lrc = pw_studio_lrc_new();
            int t = g_lrc ? g_lrc->n : 0;
            if (g_lrc && g_lrc->n > 0) t = g_lrc->lines[g_lrc->n - 1].time_ms + 5000;
            else t = app->audio ? app->audio->position_ms : 0;
            g_lrc_sel = pw_studio_lrc_add(g_lrc, t, "新歌词");
            g_lrc_edit = 1;
            snprintf(g_text_edit, sizeof(g_text_edit), "新歌词");
            return;
        }
        if (rect_contains(g_hit.lrc_del, x, y)) {
            if (g_lrc && pw_studio_lrc_remove(g_lrc, g_lrc_sel)) {
                if (g_lrc_sel >= g_lrc->n) g_lrc_sel = g_lrc->n - 1;
            }
            return;
        }
        if (rect_contains(g_hit.lrc_sort, x, y)) { if (g_lrc) pw_studio_lrc_sort(g_lrc); return; }
        static const int deltas[4] = { -1000, -100, 100, 1000 };
        for (int i = 0; i < 4; i++) {
            if (rect_contains(g_hit.lrc_tminus[i], x, y)) {
                if (g_lrc && g_lrc_sel < g_lrc->n) pw_studio_lrc_shift(g_lrc, g_lrc_sel, deltas[i]);
                return;
            }
        }
        if (rect_contains(g_hit.lrc_align, x, y)) {
            if (g_lrc && g_lrc_sel < g_lrc->n) {
                pw_studio_lrc_shift(g_lrc, g_lrc_sel, app->audio->position_ms - g_lrc->lines[g_lrc_sel].time_ms);
                pw_studio_lrc_sort(g_lrc);
                st_notify("已对齐到当前播放位置", 3);
            }
            return;
        }
        if (rect_contains(g_hit.lrc_offset_minus, x, y)) { if (g_lrc) g_lrc->offset_ms -= 100; return; }
        if (rect_contains(g_hit.lrc_offset_plus, x, y))  { if (g_lrc) g_lrc->offset_ms += 100; return; }
        if (rect_contains(g_hit.lrc_time_box, x, y)) {
            if (g_lrc && g_lrc_sel < g_lrc->n) {
                g_lrc_edit = 2;
                st_format_ms(g_lrc->lines[g_lrc_sel].time_ms, g_text_edit, sizeof(g_text_edit));
            }
            return;
        }
        if (rect_contains(g_hit.lrc_text_box, x, y)) {
            if (g_lrc && g_lrc_sel < g_lrc->n) {
                g_lrc_edit = 1;
                snprintf(g_text_edit, sizeof(g_text_edit), "%s", g_lrc->lines[g_lrc_sel].text);
            }
            return;
        }
        /* 列表行选择：直接用渲染时记录的命中矩形 */
        for (int k = 0; k < g_hit.lrc_nrows; k++) {
            if (rect_contains(g_hit.lrc_rows[k], x, y)) {
                g_lrc_sel = g_hit.lrc_row_indices[k];
                return;
            }
        }
        break;
    }
    case TAB_EDIT: {
        int dur = pw_studio_probe_duration_ms(g_src);
        if (rect_contains(g_hit.ed_start_minus, x, y)) { g_fx.trim_start_ms = g_fx.trim_start_ms > 1000 ? g_fx.trim_start_ms - 1000 : 0; st_preview_param_changed(); return; }
        if (rect_contains(g_hit.ed_start_plus, x, y))  { g_fx.trim_start_ms += 1000; st_preview_param_changed(); return; }
        if (rect_contains(g_hit.ed_end_minus, x, y))   { int e = g_fx.trim_end_ms > 0 ? g_fx.trim_end_ms : dur; g_fx.trim_end_ms = e > 1000 ? e - 1000 : 0; st_preview_param_changed(); return; }
        if (rect_contains(g_hit.ed_end_plus, x, y))    { int e = g_fx.trim_end_ms > 0 ? g_fx.trim_end_ms : dur; g_fx.trim_end_ms = (dur > 0 && e + 1000 < dur) ? e + 1000 : (dur ? dur : e); st_preview_param_changed(); return; }
        if (rect_contains(g_hit.ed_fi_minus, x, y))    { g_fx.fade_in_ms = g_fx.fade_in_ms > 500 ? g_fx.fade_in_ms - 500 : 0; st_preview_param_changed(); return; }
        if (rect_contains(g_hit.ed_fi_plus, x, y))     { g_fx.fade_in_ms += 500; st_preview_param_changed(); return; }
        if (rect_contains(g_hit.ed_fo_minus, x, y))    { g_fx.fade_out_ms = g_fx.fade_out_ms > 500 ? g_fx.fade_out_ms - 500 : 0; st_preview_param_changed(); return; }
        if (rect_contains(g_hit.ed_fo_plus, x, y))     { g_fx.fade_out_ms += 500; st_preview_param_changed(); return; }
        if (rect_contains(g_hit.ed_vol_minus, x, y))   { g_fx.volume_db -= 1.0f; st_preview_param_changed(); return; }
        if (rect_contains(g_hit.ed_vol_plus, x, y))    { g_fx.volume_db += 1.0f; st_preview_param_changed(); return; }
        if (rect_contains(g_hit.ed_process, x, y)) {
            if (g_fx.trim_start_ms > 0 && g_lrc) pw_studio_lrc_crop(g_lrc, g_fx.trim_start_ms, 0);
            if (g_fx.trim_start_ms > 0) g_fx.trim_start_ms = 0;
            st_do_render(app);
            return;
        }
        break;
    }
    case TAB_META:
        for (int i = 0; i < 5; i++) {
            if (rect_contains(g_hit.meta_field[i], x, y)) {
                g_lrc_edit = 10 + i;
                snprintf(g_text_edit, sizeof(g_text_edit), "%s", meta_field_ptr(i));
                return;
            }
        }
        if (rect_contains(g_hit.meta_reload, x, y)) {
            if (g_src[0]) {
                g_meta = pw_studio_meta_load(g_src);
                st_notify("已从源文件读取元信息", 4);
            }
            return;
        }
        if (rect_contains(g_hit.meta_save, x, y)) {
            if (!g_src[0]) { st_notify("请先导入音频", 4); return; }
            char err[256] = {0};
            if (pw_studio_meta_save(g_src, &g_meta, err, sizeof(err))) {
                st_notify("元信息已写入源文件（ID3v2.3）", 5);
                /* 同步刷新当前播放列表中的曲目字段 */
                if (app->dev) {
                    for (int i = 0; i < app->dev->ntracks; i++) {
                        pw_track *t = app->dev->tracks[i];
                        if (t && t->path && strcmp(t->path, g_src) == 0) {
                            free(t->title); t->title = pw_strdup(g_meta.title);
                            free(t->artist); t->artist = pw_strdup(g_meta.artist);
                            free(t->album); t->album = pw_strdup(g_meta.album);
                            free(t->genre); t->genre = pw_strdup(g_meta.genre);
                        }
                    }
                }
            } else st_fail("写入元信息失败", err);
            return;
        }
        break;
    case TAB_EXPORT:
        for (int i = 0; i < 2; i++)
            if (rect_contains(g_hit.ex_dest[i], x, y)) {
                g_export_dest = i;
                if (i == PW_STUDIO_DEST_LIBRARY) {
                    const char *lib = pw_sync_library();
                    if (lib && lib[0]) snprintf(g_export_root, sizeof(g_export_root), "%s", lib);
                } else if (app->dev && app->dev->root) {
                    snprintf(g_export_root, sizeof(g_export_root), "%s", app->dev->root);
                }
                return;
            }
        if (rect_contains(g_hit.ex_browse, x, y)) {
            char cmd[1200];
            snprintf(cmd, sizeof(cmd), "kdialog --getexistingdirectory '%.1000s' 2>/dev/null",
                     g_export_root[0] ? g_export_root : "/home");
            FILE *pf = popen(cmd, "r");
            if (pf) {
                char buf[1024] = {0};
                if (fgets(buf, sizeof(buf), pf)) {
                    buf[strcspn(buf, "\r\n")] = 0;
                    if (buf[0]) snprintf(g_export_root, sizeof(g_export_root), "%s", buf);
                }
                pclose(pf);
            }
            return;
        }
        if (rect_contains(g_hit.ex_root, x, y)) { g_lrc_edit = 5; snprintf(g_text_edit, sizeof(g_text_edit), "%.480s", g_export_root); return; }
        if (rect_contains(g_hit.ex_artist_box, x, y)) { g_lrc_edit = 3; snprintf(g_text_edit, sizeof(g_text_edit), "%s", g_artist); return; }
        if (rect_contains(g_hit.ex_title_box, x, y)) { g_lrc_edit = 4; snprintf(g_text_edit, sizeof(g_text_edit), "%s", g_title); return; }
        if (rect_contains(g_hit.ex_apply, x, y)) { st_do_export(app); return; }
        break;
    }
}

void pw_studio_ui_on_scroll(pw_app *app, int dy) {
    (void)app;
    if (g_tab != TAB_LRC || !g_lrc) return;
    int n = g_lrc->n;
    if (n <= 11) return;
    g_lrc_scroll += dy * 3;
    if (g_lrc_scroll < 0) g_lrc_scroll = 0;
    if (g_lrc_scroll > n - 11) g_lrc_scroll = n - 11;
}

void pw_studio_ui_on_key(pw_app *app, uint32_t sym, const char *text) {
    if (!g_lrc_edit) {
        if (sym == 0xFF1B) pw_studio_ui_close(app);   /* Esc */
        return;
    }
    char *buf = g_text_edit;
    size_t cap = sizeof(g_text_edit);
    if (sym == 0xFF0D) {
        if (g_lrc_edit >= 10 && g_lrc_edit <= 14) {
            int idx = g_lrc_edit - 10;
            char *dst = meta_field_ptr(idx);
            if (dst) snprintf(dst, meta_field_cap(idx), "%s", g_text_edit);
            g_lrc_edit = 0;
            return;
        }
        if (g_lrc_edit == 1 && g_lrc && g_lrc_sel < g_lrc->n)
            pw_studio_lrc_set_text(g_lrc, g_lrc_sel, g_text_edit);
        else if (g_lrc_edit == 2 && g_lrc && g_lrc_sel < g_lrc->n) {
            int ms = 0; st_parse_ms(g_text_edit, &ms);
            pw_studio_lrc_set_time(g_lrc, g_lrc_sel, ms);
            pw_studio_lrc_sort(g_lrc);
        } else if (g_lrc_edit == 3) snprintf(g_artist, sizeof(g_artist), "%s", g_text_edit);
        else if (g_lrc_edit == 4) snprintf(g_title, sizeof(g_title), "%s", g_text_edit);
        else if (g_lrc_edit == 5) snprintf(g_export_root, sizeof(g_export_root), "%s", g_text_edit);
        g_lrc_edit = 0;
        return;
    }
    if (sym == 0xFF1B) { g_lrc_edit = 0; return; }
    if (sym == 0xFF08) {   /* Backspace：按 UTF-8 字符退格，不把中文删成乱码 */
        size_t n = strlen(buf);
        while (n > 0) { n--; if (((unsigned char)buf[n] & 0xC0) != 0x80) break; }
        buf[n] = 0;
        return;
    }
    if (text && text[0] && strlen(buf) + strlen(text) < cap) strcat(buf, text);
}

void pw_studio_ui_set_source(const char *path, const char *artist, const char *title) {
    st_set_source(path, artist, title);
    /* 导入即成为当前播放源：加入队列首位并播放，预览/播放/歌词都指向它 */
    if (app_g && app_g->audio) {
        pw_track *t = calloc(1, sizeof(*t));
        if (t) {
            t->path = pw_strdup(path);
            t->filename = pw_basename(path);
            t->title = pw_strdup(title && title[0] ? title : t->filename);
            t->artist = pw_strdup(artist && artist[0] ? artist : "");
            t->album = pw_strdup("");
            t->genre = pw_strdup("");
            t->duration_ms = pw_studio_probe_duration_ms(path);
            t->lrc_path = NULL;
            if (g_lrc && g_lrc->n > 0 && path) {
                size_t n = strlen(path);
                const char *dot = strrchr(path, '.');
                if (dot && dot > path) {
                    char *lrc = malloc(n + 5);
                    if (lrc) {
                        memcpy(lrc, path, (size_t)(dot - path));
                        strcpy(lrc + (dot - path), ".lrc");
                        t->lrc_path = lrc;
                    }
                }
            }
            pw_track **q = calloc(1, sizeof(pw_track *));
            if (q) {
                q[0] = t;
                pw_audio_set_queue(app_g->audio, q, 1, 0);
                free(q);
                pw_audio_play(app_g->audio);
                pw_audio_load_cover(app_g->audio, t);
            } else {
                free(t->path); free(t->filename); free(t->title);
                free(t->artist); free(t->album); free(t->genre); free(t->lrc_path);
                free(t);
            }
        }
    }
    st_notify("已导入音频并加入播放队列（可到「导出」页改作者/名称）", 6);
}

void pw_studio_ui_open(pw_app *app) {
    if (g_preview_pid > 0) {
        int st; waitpid(g_preview_pid, &st, WNOHANG);
        g_preview_pid = -1;
    }
    app_g = app;
    st_init(app);
    /* 每次打开都重新对齐当前播放曲目，避免用户在媒体库切了曲却还在编辑上一首 */
    st_sync_from_track(app);
    g_lrc_edit = 0;
    app->studio_show = true;
    if (!app->studio_win) {
        app->studio_win = pw_window_create(app->win->disp, STU_W, STU_H);
        if (app->studio_win) {
            pw_window_set_title(app->studio_win, "powerNWZ 音乐工作室");
            xdg_toplevel_set_min_size(app->studio_win->toplevel, 640, 520);
        }
    }
    if (app->studio_win) pw_window_commit(app->studio_win);
}

void pw_studio_ui_close(pw_app *app) {
    st_preview_stop(app, true);
    app->studio_show = false;
    g_lrc_edit = 0;
    if (app->studio_win) {
        pw_window_destroy(app->studio_win);
        app->studio_win = NULL;
    }
}

int pw_studio_ui_is_open(pw_app *app) { return app->studio_show && app->studio_win != NULL; }

int pw_studio_ui_editing(void) { return g_lrc_edit != 0; }
