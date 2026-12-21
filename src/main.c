#include "pw.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <signal.h>
#include <poll.h>
#include "dnd.h"
#include "sync.h"

static pw_app *g_app = NULL;

static void on_signal(int sig) {
    (void)sig;
    if (g_app && g_app->win) g_app->win->closed = true;
}

static int64_t now_ms(void) {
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

int main(int argc, char **argv) {
    const char *root = "/run/media/ethanyan/WALKMAN";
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
    if (argc > 1 && argv[1][0] != '-') root = argv[1];

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    if (!pw_device_is_mounted(root)) {
        fprintf(stderr, "WALKMAN 未挂载于 %s\n", root);
        return 1;
    }

    pw_app *app = calloc(1, sizeof(*app));
    if (!app) return 1;
    g_app = app;

    app->font = pw_font_load();
    if (!app->font) { fprintf(stderr, "字体加载失败\n"); return 1; }

    app->dev = pw_device_scan(root);
    if (!app->dev) { fprintf(stderr, "设备扫描失败\n"); return 1; }
    printf("已连接 %s (%s)，%d 首音乐，%d 个播客\n",
           app->dev->model, app->dev->device_id, app->dev->ntracks, app->dev->npodcasts);

    app->audio = pw_audio_new();
    if (!app->dev->ntracks) {
        fprintf(stderr, "未找到音频文件\n");
        return 1;
    }
    pw_audio_set_queue(app->audio, app->dev->tracks, app->dev->ntracks, 0);
    pw_audio_load_cover(app->audio, pw_audio_current(app->audio));

    app->win = pw_window_create(WIN_W, WIN_H);
    if (!app->win) { fprintf(stderr, "Wayland 窗口创建失败\n"); return 1; }
    app->cat = CAT_MUSIC;
    app->selected = 0;
    app->focus = UI_FOCUS_NONE;
    app->auto_transcode = true;
    snprintf(app->lib_edit, sizeof(app->lib_edit), "%s", pw_sync_library());

    int64_t last = now_ms();
    while (!app->win->closed) {
        /* 非阻塞处理输入 */
        pw_window_poll(app->win);
        if (app->win->pending_btn) {
            app->win->pending_btn = 0;
            pw_ui_on_click(app, app->win->mouse_x, app->win->mouse_y);
        }
        if (app->win->pending_key) {
            uint32_t key = app->win->pending_key;
            char text[64];
            snprintf(text, sizeof(text), "%s", app->win->pending_text);
            app->win->pending_key = 0;
            app->win->pending_text[0] = 0;
            pw_ui_on_key(app, key, text);
        }
        int scroll = pw_wl_scroll_delta();
        if (scroll) pw_ui_on_scroll(app, scroll);

        /* 拖拽导入：解析 URI 列表并复制到设备对应目录 */
        char *dropped = pw_wl_take_drop();
        if (dropped) {
            pw_pathlist *lst = pw_pathlist_parse_uri_list(dropped);
            free(dropped);
            if (lst && lst->n > 0) {
                pw_import_result res = pw_import_many(app->dev->root,
                        (const char *const *)lst->paths, lst->n, app->auto_transcode);
                snprintf(app->notice, sizeof(app->notice),
                         "导入完成：成功 %d，跳过 %d，失败 %d%s%s",
                         res.ok, res.skipped, res.failed,
                         res.failed ? " — " : "", res.failed ? res.last_err : "");
                app->notice_until = (int)time(NULL) + 12;
                /* 重新扫描设备，让新文件出现在列表 */
                pw_device_free(app->dev);
                app->dev = pw_device_scan(root);
                if (app->dev) {
                    app->selected = 0; app->scroll = 0;
                    pw_audio_set_queue(app->audio, app->dev->tracks, app->dev->ntracks, 0);
                }
            }
            pw_pathlist_free(lst);
        }

        int64_t t = now_ms();
        int dt = (int)(t - last);
        if (dt > 500) dt = 500;
        last = t;
        pw_audio_tick(app->audio, dt);
        sync_lyrics(app);

        /* 当前 shm 缓冲固定为初始尺寸，窗口 configure 变化时钳回，避免越界写 */
        app->win->width = WIN_W; app->win->height = WIN_H;
        app->win->canvas.w = WIN_W; app->win->canvas.h = WIN_H;
        app->win->canvas.stride = WIN_W;

        pw_ui_render(app);
        pw_window_commit(app->win);

        /* 等事件：用 poll 限制到 ~30fps */
        struct pollfd pfd = { .fd = wl_display_get_fd(app->win->display), .events = POLLIN };
        poll(&pfd, 1, 33);
        if (pfd.revents & POLLIN) pw_window_dispatch(app->win);
    }

    /* 清理 */
    if (app->audio->pid > 0) kill(app->audio->pid, SIGTERM);
    pw_lyrics_free(app->lyrics);
    free(app->lyrics_path);
    pw_audio_free(app->audio);
    pw_device_free(app->dev);
    pw_font_free(app->font);
    pw_window_destroy(app->win);
    free(app);
    g_app = NULL;
    return 0;
}
