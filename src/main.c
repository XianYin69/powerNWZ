#include "pw.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <signal.h>
#include <poll.h>
#include <pwd.h>
#include "dnd.h"
#include "sync.h"
#include "senseme.h"
#include "modeldb.h"
#include "xdg-shell-client-protocol.h"

static pw_app *g_app = NULL;
int g_nrows_dbg_get(void);   /* ui.c 提供：最近一帧可视行数 */

/* 按需重绘的脏标记：整帧 8MB 拷贝在 30fps 下很贵，只在界面有变化时渲染 */
static bool g_need_frame = true;
void pw_invalidate_main(void) { g_need_frame = true; }
static int g_last_mx = -1, g_last_my = -1;

static void on_signal(int sig) {
    (void)sig;
    if (g_app && g_app->win) g_app->win->closed = true;
}

/* 媒体来源选择：设备在线用设备；离线时若设置了本机媒体库就用它。
   返回的 pw_device 由调用者接管（先释放旧的后再赋值）。 */
static pw_device *scan_media_source(pw_app *app) {
    const char *root = app->device_root;
    if (pw_device_is_mounted(root)) {
        return pw_device_scan(root);
    }
    const char *lib = pw_sync_library();
    if (lib && lib[0] && pw_device_is_mounted(lib)) {
        return pw_device_scan_library(lib);
    }
    return pw_device_scan(root);   /* 离线且无媒体库：空设备，窗口照常打开 */
}

/* 重新扫描媒体来源并刷新播放队列 / SenseMe / 歌词引用。
   调用前会先停掉播放并断开后台解码对旧 track 的引用。 */
void pw_reload_media(pw_app *app, bool reset_selection) {
    if (!app) return;
    if (app->audio) {
        pw_audio_stop(app->audio);
    }
    pw_lyrics_free(app->lyrics);
    app->lyrics = NULL;
    free(app->lyrics_path);
    app->lyrics_path = NULL;
    pw_cover_pool_flush();
    pw_sm_flush();
    pw_device_free(app->dev);
    app->dev = scan_media_source(app);
    if (app->dev) {
        if (reset_selection) {
            app->selected = 0;
            app->scroll = 0;
            app->scroll_from = 0;
            app->show_index = -1;
            app->sm_channel = -1;
        }
        fprintf(stderr, "[media] 来源=%s %s，%d 首音乐，%d 个播客\n",
                app->dev->local ? "本机媒体库" : (app->dev->connected ? "设备" : "离线"),
                app->dev->root, app->dev->ntracks, app->dev->npodcasts);
        pw_audio_set_queue(app->audio, app->dev->tracks, app->dev->ntracks, 0);
        pw_sm_submit(app->dev->tracks, app->dev->ntracks);
    }
}

int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void sync_lyrics(pw_app *app) {
    pw_track *cur = pw_audio_current(app->audio);
    if (!cur) {
        if (app->lyrics) { pw_lyrics_free(app->lyrics); app->lyrics = NULL; }
        return;
    }
    /* 若当前曲目歌词未加载，则加载 */
    if (!app->lyrics || !app->lyrics_path || strcmp(app->lyrics_path, cur->lrc_path ? cur->lrc_path : "") != 0) {
        pw_lyrics_free(app->lyrics);
        app->lyrics = NULL;
        free(app->lyrics_path);
        app->lyrics_path = NULL;
        if (cur->lrc_path) {
            app->lyrics = pw_lyrics_load(cur->lrc_path);
            if (app->lyrics) app->lyrics_path = pw_strdup(cur->lrc_path);
        }
        app->lyrics_scroll = 0;
    }
}

static const char *default_device_root(char *buf, size_t n) {
    struct passwd *pw = getpwuid(getuid());
    const char *user = (pw && pw->pw_name) ? pw->pw_name : getenv("USER");
    if (user && user[0]) {
        snprintf(buf, n, "/run/media/%s/WALKMAN", user);
        return buf;
    }
    return "/media/WALKMAN";
}

int main(int argc, char **argv) {
    char default_root[512];
    const char *root = default_device_root(default_root, sizeof(default_root));
    bool start_maximized = false;
    /* 命令行：--set-library <路径> 设置媒体库后退出 */
    if (argc == 3 && strcmp(argv[1], "--set-library") == 0) {
        pw_sync_set_library(argv[2]);
        printf("媒体库已设为 %s\n", argv[2]);
        return 0;
    }
    /* --sync-now <媒体库> <设备根> 一次性同步（供脚本/测试） */
    if (argc == 4 && strcmp(argv[1], "--sync-now") == 0) {
        char err[256] = {0};
        int rc = pw_sync_run(argv[2], argv[3], err, sizeof(err));
        printf("同步%s%s\n", rc == 0 ? "完成" : "失败", rc == 0 ? "" : err);
        return rc;
    }
    /* --list-models：打印型号能力数据库（内置 + 用户覆盖），不进界面 */
    if (argc == 2 && strcmp(argv[1], "--list-models") == 0) {
        pw_modeldb_init();
        printf("型号能力数据库（内置 + ~/.config/powernwz/models.json 覆盖）\n");
        for (int i = 0; i < pw_model_count(); i++) {
            const pw_model_caps *m = pw_model_at(i);
            printf("[%s] %s\n", m->id, m->series);
            printf("    audio :");
            for (int k = 0; k < m->naudio; k++) printf(" %s", m->audio[k]);
            printf("\n    video :");
            for (int k = 0; k < m->nvideo; k++) printf(" %s", m->video[k]);
            printf("\n    hires : %s\n", m->hires ? "yes" : "no");
            if (m->max_rate) printf("    max   : %d kHz / %d bit\n", m->max_rate / 1000, m->max_bits);
            if (m->manual[0]) printf("    manual: %s\n", m->manual);
            if (m->note[0]) printf("    note  : %s\n", m->note);
        }
        printf("default: %s\n", pw_model_find("")->series);
        return 0;
    }
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--maximized") == 0) start_maximized = true;
        else if (argv[i][0] != '-') root = argv[i];
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    bool mounted = pw_device_is_mounted(root);
    if (!mounted) fprintf(stderr, "WALKMAN 未挂载于 %s，以离线模式启动（可浏览/设置，插入设备后可刷新）\n", root);

    pw_app *app = calloc(1, sizeof(*app));
    if (!app) return 1;
    g_app = app;
    /* 封面解码线程：把 ffmpeg 的 ~0.7s 开销移出渲染路径 */
    pw_cover_pool_start();
    pw_icons_init();
    pw_logo_init();
    /* 按用户上次选择恢复主题（含自定义强调色），深色为默认 */
    pw_theme_load();

    app->font = pw_font_load();
    if (!app->font) { fprintf(stderr, "字体加载失败\n"); return 1; }

    snprintf(app->device_root, sizeof(app->device_root), "%s", root);
    app->dev = scan_media_source(app);
    if (!app->dev) { fprintf(stderr, "设备扫描失败\n"); return 1; }
    printf("%s %s，%d 首音乐，%d 个播客\n",
           app->dev->local ? "离线模式（本机媒体库）" : (app->dev->connected ? "已连接" : "离线模式"),
           app->dev->model, app->dev->ntracks, app->dev->npodcasts);

    /* SenseMe 频道分析：后台线程串行做，结果进磁盘缓存；渲染只查缓存 */
    pw_sm_start();
    pw_sm_submit(app->dev->tracks, app->dev->ntracks);

    app->audio = pw_audio_new();
    pw_audio_set_queue(app->audio, app->dev->tracks, app->dev->ntracks, 0);
    if (app->dev->ntracks > 0)
        pw_audio_load_cover(app->audio, pw_audio_current(app->audio));

    pw_display *disp = pw_display_create();
    if (!disp) { fprintf(stderr, "Wayland 连接失败\n"); return 1; }
    app->win = pw_window_create(disp, WIN_W, WIN_H);
    if (!app->win) { fprintf(stderr, "Wayland 窗口创建失败\n"); pw_display_destroy(disp); return 1; }
    if (start_maximized) xdg_toplevel_set_maximized(app->win->toplevel);
    app->cat = CAT_MUSIC;
    app->selected = 0;
    app->focus = UI_FOCUS_NONE;
    app->show_index = -1;   /* 播客默认显示节目列表，-1 表示未进入具体节目 */
    app->sm_channel = -1;   /* SenseMe 默认显示频道网格，-1 表示未进入具体频道 */
    app->auto_transcode = true;
    snprintf(app->lib_edit, sizeof(app->lib_edit), "%s", pw_sync_library());

    int64_t last = now_ms();
    int64_t last_dev_check = 0;
    while (!app->win->closed) {
        /* 子窗口被点关闭按钮：只销毁子窗口，绝不退出主程序 */
        if (app->settings_win && app->settings_win->closed) {
            pw_window_destroy(app->settings_win);
            app->settings_win = NULL;
            app->show_settings = false;
        }
        if (app->studio_win && app->studio_win->closed) {
            pw_studio_ui_close(app);
        }
        /* 非阻塞处理输入：主窗口与设置窗口共用同一 display */
        pw_window_poll(app->win);
        if (!app->win->closed && app->win->pending_btn) {
            app->win->pending_btn = 0;
            if (getenv("PW_DEBUG_CLICK"))
                fprintf(stderr, "[click] x=%d y=%d rows=%d\n",
                        app->win->mouse_x, app->win->mouse_y, g_nrows_dbg_get());
            pw_ui_on_click(app, app->win->mouse_x, app->win->mouse_y);
            g_need_frame = true;
        }
        if (!app->win->closed && app->win->pending_key) {
            uint32_t key = app->win->pending_key;
            char text[64];
            snprintf(text, sizeof(text), "%s", app->win->pending_text);
            app->win->pending_key = 0;
            app->win->pending_text[0] = 0;
            pw_ui_on_key(app, key, text);
            g_need_frame = true;
        }
        /* 设置窗口的输入（用来改配色/媒体库/音量等） */
        pw_window *sw = app->settings_win;
        if (sw && sw->pending_btn) {
            sw->pending_btn = 0;
            pw_settings_on_click(app, sw->mouse_x, sw->mouse_y);
            g_need_frame = true;
        }
        if (sw && sw->pending_key) {
            uint32_t key = sw->pending_key;
            char text[64];
            snprintf(text, sizeof(text), "%s", sw->pending_text);
            sw->pending_key = 0; sw->pending_text[0] = 0;
            pw_settings_on_key(app, key, text);
            g_need_frame = true;
        }
        /* 音乐工作室窗口的输入 */
        pw_window *tw = app->studio_win;
        if (tw && tw->pending_btn) {
            tw->pending_btn = 0;
            pw_studio_ui_on_click(app, tw->mouse_x, tw->mouse_y);
            g_need_frame = true;
        }
        if (tw && tw->pending_key) {
            uint32_t key = tw->pending_key;
            char text[64];
            snprintf(text, sizeof(text), "%s", tw->pending_text);
            tw->pending_key = 0; tw->pending_text[0] = 0;
            pw_studio_ui_on_key(app, key, text);
            g_need_frame = true;
        }
        /* on_key/on_click 可能已销毁窗口（如 Esc 关闭），重新读取指针避免悬空 */
        sw = app->settings_win;
        tw = app->studio_win;
        int scroll = pw_wl_scroll_delta(app->win);
        if (scroll) {
            if (getenv("PW_DEBUG_CLICK"))
                fprintf(stderr, "[scroll] dy=%d mouse=(%d,%d) scroll=%d\n",
                        scroll, app->win->mouse_x, app->win->mouse_y, app->scroll);
            pw_ui_on_scroll(app, scroll);
            g_need_frame = true;
        }
        if (sw) {
            int sscroll = pw_wl_scroll_delta(sw);
            if (sscroll) { pw_settings_on_scroll(app, sscroll); g_need_frame = true; }
        }
        if (tw) {
            int tscroll = pw_wl_scroll_delta(tw);
            if (tscroll) { pw_studio_ui_on_scroll(app, tscroll); g_need_frame = true; }
        }

        /* 拖拽导入：解析 URI 列表并复制到设备对应目录（主窗口或设置窗口） */
        char *dropped = pw_wl_take_drop(app->win);
        if (!dropped && sw) dropped = pw_wl_take_drop(sw);
        if (!dropped && tw) dropped = pw_wl_take_drop(tw);
        if (dropped) {
            pw_pathlist *lst = pw_pathlist_parse_uri_list(dropped);
            free(dropped);
            /* 音乐工作室窗口打开时：拖音频/歌词文件进去即设为当前编辑源 */
            if (app->studio_show && tw && lst && lst->n > 0) {
                const char *p = lst->paths[0];
                const char *slash = strrchr(p, '/');
                const char *base = slash ? slash + 1 : p;
                char stem[300];
                size_t sn = strcspn(base, ".");
                if (sn >= sizeof(stem)) sn = sizeof(stem) - 1;
                memcpy(stem, base, sn); stem[sn] = 0;
                pw_studio_ui_set_source(p, "", stem);
                snprintf(app->notice, sizeof(app->notice), "工作室已导入 %.120s", p);
                app->notice_until = (int)time(NULL) + 6;
                pw_pathlist_free(lst);
            /* 设置窗口打开时：拖目录到设置窗口即设为媒体库路径（支持中文路径） */
            } else if (app->show_settings && sw && lst && lst->n > 0) {
                snprintf(app->lib_edit, sizeof(app->lib_edit), "%s", lst->paths[0]);
                pw_sync_set_library(app->lib_edit);
                snprintf(app->notice, sizeof(app->notice), "媒体库已设为 %.120s", app->lib_edit);
                app->notice_until = (int)time(NULL) + 6;
                if (app->dev->local || !app->dev->connected) pw_reload_media(app, true);
                pw_pathlist_free(lst);
            } else if (lst && lst->n > 0) {
                /* 离线（展示本机媒体库）时不改本地库，导入只针对已连接的设备 */
                if (app->dev->local || !app->dev->connected) {
                    snprintf(app->notice, sizeof(app->notice),
                             app->dev->local ? "当前是本机媒体库，导入需连接 WALKMAN"
                                             : "WALKMAN 未连接，无法导入；请连接设备后重试");
                    app->notice_until = (int)time(NULL) + 8;
                    pw_pathlist_free(lst);
                    continue;
                }
                pw_import_result res = pw_import_many(app->dev->root,
                        (const char *const *)lst->paths, lst->n, app->auto_transcode,
                        pw_model_caps_for(app->dev->model));
                snprintf(app->notice, sizeof(app->notice),
                         "导入完成：成功 %d，跳过 %d，失败 %d%s%s",
                         res.ok, res.skipped, res.failed,
                         res.failed ? " — " : "", res.failed ? res.last_err : "");
                app->notice_until = (int)time(NULL) + 12;
                /* 重新扫描设备，让新文件出现在列表 */
                pw_reload_media(app, false);
            }
            pw_pathlist_free(lst);
        }

        int64_t t = now_ms();
        int dt = (int)(t - last);
        if (dt > 500) dt = 500;
        last = t;

        /* 每秒检查设备插拔与媒体来源：设备在线用设备，离线用本机媒体库 */
        if (t - last_dev_check > 1000) {
            last_dev_check = t;
            bool now_mounted = pw_device_is_mounted(root);
            const char *lib = pw_sync_library();
            bool lib_ok = lib && lib[0] && pw_device_is_mounted(lib);
            bool showing_local = app->dev && app->dev->local;
            bool showing_device_online = app->dev && !app->dev->local && app->dev->connected;
            bool local_path_changed = showing_local && (!lib || strcmp(app->dev->root, lib) != 0);
            bool local_stale = showing_local && (lib_ok != app->dev->connected);
            bool need_reload = false;
            if (now_mounted && !showing_device_online) need_reload = true;   /* 设备插入 -> 切回设备 */
            else if (!now_mounted && showing_device_online) need_reload = true; /* 设备拔出 -> 切本机库或离线 */
            else if (!now_mounted && lib_ok && (!showing_local || local_path_changed)) need_reload = true;
            else if (!now_mounted && showing_local && local_stale) need_reload = true; /* 库目录出现/消失 */
            if (need_reload) {
                pw_reload_media(app, true);
                snprintf(app->notice, sizeof(app->notice), "%s",
                         now_mounted ? "WALKMAN 已连接，媒体库已刷新"
                                     : (app->dev && app->dev->local
                                            ? "WALKMAN 已断开，切换到本机媒体库"
                                            : "WALKMAN 已断开，进入离线模式"));
                app->notice_until = (int)time(NULL) + 6;
            }
        }

        /* 输入框光标每 500ms 闪烁（设置窗口 + 音乐工作室的编辑态共用） */
        bool any_editing = app->focus_lib_edit || app->focus_color_edit || pw_studio_ui_editing();
        if (any_editing && t - app->cursor_toggle > 500) {
            app->cursor_toggle = t;
            app->cursor_visible = !app->cursor_visible;
            g_need_frame = true;
        } else if (!any_editing && app->cursor_visible) {
            app->cursor_visible = false;
            g_need_frame = true;
        }
        /* 异步封面解码完成或通知条到期时，也需要刷新一帧 */
        extern int pw_cover_drain_ready(void);
        if (pw_cover_drain_ready() > 0) g_need_frame = true;
        /* 每完成一批分析刷新一帧，让 SenseMe 进度条与频道数量实时动 */
        if (pw_sm_drain_done(false) > 0) g_need_frame = true;
        if (app->notice[0] && (int)time(NULL) >= app->notice_until) g_need_frame = true;

        pw_audio_tick(app->audio, dt);
        pw_studio_ui_tick(app);
        sync_lyrics(app);

        /* 窗口尺寸变化（最大化/拖拽调整）时重建缓冲区 */
        if (app->win->need_resize) {
            pw_window_resize(app->win, app->win->pending_w, app->win->pending_h);
            g_need_frame = true;
        }
        if (sw && sw->need_resize) {
            pw_window_resize(sw, sw->pending_w, sw->pending_h);
            g_need_frame = true;
        }
        if (tw && tw->need_resize) {
            pw_window_resize(tw, tw->pending_w, tw->pending_h);
            g_need_frame = true;
        }

        /* 按需重绘：整帧 8MB 拷贝 + 全屏重绘在 30fps 下很贵。
           只在「有变化」时渲染：鼠标移动/输入、播放中推进进度、弹层与光标动画；
           空闲静止时跳过渲染，只保留事件等待。 */
        bool playing = app->audio->playing;
        bool mouse_moved = (app->win->mouse_x != g_last_mx || app->win->mouse_y != g_last_my);
        if (mouse_moved) { g_last_mx = app->win->mouse_x; g_last_my = app->win->mouse_y; }
        /* 视图切换淡入期间要连续渲染，否则只画一帧就静止，动画看不出来 */
        if (app->view_fade < 0.999f && app->fade_tick) g_need_frame = true;

        if (g_need_frame || playing || mouse_moved) {
            g_need_frame = false;
            if (getenv("PW_DEBUG_FRAME")) {
                int64_t t0 = now_ms();
                pw_ui_render(app);
                int64_t dtf = now_ms() - t0;
                if (dtf >= 0) fprintf(stderr, "[frame] %lldms (rows=%d)\n", (long long)dtf, g_nrows_dbg_get());
            } else {
                pw_ui_render(app);
            }
            pw_window_commit(app->win);
        }
        /* 设置窗口独立渲染提交 */
        if (sw && !sw->closed) {
            pw_settings_render(app);
            pw_window_commit(sw);
        }
        /* 音乐工作室窗口独立渲染提交 */
        if (tw && !tw->closed) {
            pw_studio_ui_render(app);
            pw_window_commit(tw);
        }

        /* 等事件：静止时可长等，播放中限 33ms 保证进度条平滑 */
        struct pollfd pfd = { .fd = wl_display_get_fd(app->win->display), .events = POLLIN };
        poll(&pfd, 1, playing ? 33 : 200);
        if (pfd.revents & POLLIN) pw_window_dispatch(app->win);
    }

    /* 先停掉工作室预览（若正在播），再销毁窗口；窗口必须在断开 Wayland 连接之前销毁。 */
    pw_studio_ui_close(app);
    if (app->settings_win) pw_window_destroy(app->settings_win);
    pw_window_destroy(app->win);
    pw_display_destroy(disp);
    pw_audio_stop(app->audio);
    /* 先停封面线程，再释放设备：否则后台线程可能访问已释放的 pw_track */
    pw_cover_pool_stop();
    pw_icons_free();
    pw_logo_free();
    pw_lyrics_free(app->lyrics);
    free(app->lyrics_path);
    pw_audio_free(app->audio);
    pw_device_free(app->dev);
    pw_font_free(app->font);
    pw_sm_stop();
    free(app);
    g_app = NULL;
    return 0;
}
