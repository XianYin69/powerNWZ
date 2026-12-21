#include "pw.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#include "stb_image.h"

pw_audio *pw_audio_new(void) {
    pw_audio *a = calloc(1, sizeof(*a));
    if (!a) return NULL;
    a->volume = 70;
    return a;
}

void pw_audio_free(pw_audio *a) {
    if (!a) return;
    if (a->pid > 0) {
        kill(a->pid, SIGTERM);
        int st; waitpid(a->pid, &st, WNOHANG);
    }
    if (a->fd >= 0) close(a->fd);
    free(a->queue);
    free(a->cover_path);
    free(a->cover_rgba);
    free(a);
}

void pw_audio_set_queue(pw_audio *a, pw_track **list, int n, int start) {
    free(a->queue);
    a->nqueue = n;
    a->cap = n;
    a->queue = calloc((size_t)(n ? n : 1), sizeof(pw_track*));
    for (int i = 0; i < n; i++) a->queue[i] = list[i];
    a->cur = (start >= 0 && start < n) ? start : 0;
    a->position_ms = 0;
}

static void apply_sink_volume(const pw_audio *a);

static void spawn_ffplay(pw_audio *a, int seek_ms) {
    if (a->pid > 0) {
        kill(a->pid, SIGTERM);
        int st;
        /* 给旧进程一点时间退出，再阻塞回收，避免僵尸 */
        for (int i = 0; i < 10; i++) {
            if (waitpid(a->pid, &st, WNOHANG) == a->pid) break;
            usleep(10000);
        }
        if (waitpid(a->pid, &st, WNOHANG) != a->pid) {
            kill(a->pid, SIGKILL);
            waitpid(a->pid, &st, 0);
        }
        a->pid = -1;
    }
    if (a->fd >= 0) { close(a->fd); a->fd = -1; }
    pw_track *t = pw_audio_current(a);
    if (!t) return;
    char seek[32];
    snprintf(seek, sizeof(seek), "%d", seek_ms / 1000);

    int pipefd[2];
    if (pipe(pipefd) != 0) return;
    pid_t pid = fork();
    if (pid < 0) { close(pipefd[0]); close(pipefd[1]); return; }
    if (pid == 0) {
        close(pipefd[1]);
        dup2(pipefd[0], STDIN_FILENO);
        close(pipefd[0]);
        /* 静音 stderr 除非 DEBUG */
        if (!getenv("PW_DEBUG_AUDIO")) { if (freopen("/dev/null", "w", stderr) == NULL) {} }
        char vol[32];
        snprintf(vol, sizeof(vol), "%d", a->volume);
        char *argv[] = {
            "ffplay", "-nodisp", "-autoexit", "-loglevel", "error",
            "-ss", seek, "-volume", vol,
            (char*)t->path, NULL
        };
        execvp("ffplay", argv);
        _exit(127);
    }
    close(pipefd[0]);
    a->fd = pipefd[1];
    a->pid = pid;
    a->playing = true;
    a->position_ms = seek_ms;
    a->volume_pending = true;   /* 延迟应用音量，等 sink-input 注册 */
}

void pw_audio_play(pw_audio *a) {
    if (a->pid > 0 && !a->playing) {
        /* 若是 SIGSTOP 暂停，则继续 */
        kill(a->pid, SIGCONT);
        a->playing = true;
    } else if (a->pid <= 0) {
        spawn_ffplay(a, a->position_ms);
    }
}

void pw_audio_pause(pw_audio *a) {
    if (a->pid > 0 && a->playing) {
        kill(a->pid, SIGSTOP);
        a->playing = false;
    }
}

void pw_audio_toggle(pw_audio *a) {
    if (a->playing) pw_audio_pause(a); else pw_audio_play(a);
}

void pw_audio_next(pw_audio *a) {
    if (a->nqueue <= 0) return;
    a->cur = (a->cur + 1) % a->nqueue;
    a->position_ms = 0;
    spawn_ffplay(a, 0);
    pw_audio_load_cover(a, pw_audio_current(a));
}

void pw_audio_prev(pw_audio *a) {
    if (a->nqueue <= 0) return;
    a->cur = (a->cur - 1 + a->nqueue) % a->nqueue;
    a->position_ms = 0;
    spawn_ffplay(a, 0);
    pw_audio_load_cover(a, pw_audio_current(a));
}

void pw_audio_seek(pw_audio *a, int ms) {
    if (ms < 0) ms = 0;
    pw_track *t = pw_audio_current(a);
    if (t && t->duration_ms > 0 && ms > t->duration_ms - 1000) ms = t->duration_ms - 1000;
    bool was_playing = a->playing;
    spawn_ffplay(a, ms);
    a->playing = was_playing;
    if (!was_playing && a->pid > 0) kill(a->pid, SIGSTOP);
}

/* 通过 pactl 按 PID 找到 ffplay 的 sink-input 并实时调音量。
   ffplay 的 -volume 只在启动时生效，滑块必须走这里。 */
static void apply_sink_volume(const pw_audio *a) {
    if (!a->playing) return;
    /* ffplay 的 sink-input 无 PID 属性，但 application.name="ffplay" 在本应用中唯一 */
    const char *script =
        "pactl list sink-inputs 2>/dev/null | awk "
        "'/^Sink Input #/{idx=$3; sub(\"#\",\"\",idx)} "
        "/application.name = \\\"ffplay\\\"/{print idx; exit}'";
    FILE *pf = popen(script, "r");
    if (!pf) return;
    char line[32] = {0};
    if (fgets(line, sizeof(line), pf)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0]) {
            char cmd[128];
            snprintf(cmd, sizeof(cmd), "pactl set-sink-input-volume %s %d%% 2>/dev/null", line, a->volume);
            if (system(cmd) != 0) { /* 忽略：播放端可能已退出 */ }
        }
    }
    pclose(pf);
}

void pw_audio_set_volume(pw_audio *a, int v) {
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    a->volume = v;
    a->volume_pending = false;   /* 用户已明确设置，立即应用 */
    apply_sink_volume(a);
}

void pw_audio_tick(pw_audio *a, int dt_ms) {
    if (a->volume_pending && a->playing && a->pid > 0) {
        apply_sink_volume(a);
        a->volume_pending = false;
    }
    if (a->playing && a->pid > 0) {
        a->position_ms += dt_ms;
        pw_track *t = pw_audio_current(a);
        if (t && t->duration_ms > 0 && a->position_ms >= t->duration_ms) pw_audio_next(a);
    }
    /* 回收已退出的进程 */
    if (a->pid > 0) {
        int st;
        pid_t r = waitpid(a->pid, &st, WNOHANG);
        if (r == a->pid) {
            a->pid = -1;
            a->playing = false;
            /* 自然结束 -> 下一首 */
            if (a->fd >= 0) { close(a->fd); a->fd = -1; }
            if (a->nqueue > 0) pw_audio_next(a);
        }
    }
}

pw_track *pw_audio_current(pw_audio *a) {
    if (!a || !a->queue || a->nqueue <= 0) return NULL;
    return a->queue[a->cur];
}

void pw_audio_load_cover(pw_audio *a, pw_track *t) {
    free(a->cover_path); a->cover_path = NULL;
    free(a->cover_rgba); a->cover_rgba = NULL;
    a->cover_w = a->cover_h = 0;
    if (!t) return;
    /* 用 ffmpeg 从 ID3 APIC 提取封面到临时 PNG（一次解码，~30ms） */
    char cmd[2048];
    snprintf(cmd, sizeof(cmd),
             "ffmpeg -v error -y -i '%s' -an -vframes 1 -vf 'scale=256:256:force_original_aspect_ratio=decrease,pad=256:256:(ow-iw)/2:(oh-ih)/2' /tmp/pw_cover_%d.png 2>/dev/null",
             t->path, (int)getpid());
    int rc = system(cmd);
    (void)rc;
    char path[128];
    snprintf(path, sizeof(path), "/tmp/pw_cover_%d.png", (int)getpid());
    int cw, ch, channels;
    unsigned char *img = stbi_load(path, &cw, &ch, &channels, 4);
    if (img) {
        a->cover_rgba = img;
        a->cover_w = cw; a->cover_h = ch;
        a->cover_path = pw_strdup(path);
    }
    unlink(path);
}
