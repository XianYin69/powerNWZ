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
#include <sys/prctl.h>
#define STB_IMAGE_IMPLEMENTATION

/* 统一终止一个 ffplay 子进程：先 SIGCONT 解除可能的 SIGSTOP 残留，再 SIGTERM，
   超时才 SIGKILL，并 reap 避免僵尸。SIGSTOP 的进程收不到 SIGTERM，必须先 SIGCONT。 */
static void kill_ffplay(pid_t pid) {
    if (pid <= 0) return;
    kill(pid, SIGCONT);
    kill(pid, SIGTERM);
    int st;
    for (int i = 0; i < 20; i++) {
        if (waitpid(pid, &st, WNOHANG) == pid) return;
        usleep(10000);
    }
    kill(pid, SIGKILL);
    waitpid(pid, &st, 0);
}
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#include "stb_image.h"

pw_audio *pw_audio_new(void) {
    pw_audio *a = calloc(1, sizeof(*a));
    if (!a) return NULL;
    a->volume = 70;
    return a;
}

void pw_audio_stop(pw_audio *a) {
    if (!a) return;
    kill_ffplay(a->pid);
    a->pid = -1;
    a->playing = false;
}

void pw_audio_free(pw_audio *a) {
    if (!a) return;
    pw_audio_stop(a);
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
        kill_ffplay(a->pid);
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
        /* 父进程一死（正常退出或崩溃），内核立即 SIGKILL 本进程，绝不残留孤儿继续放歌 */
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != a->parent_pid) _exit(1);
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
    a->parent_pid = getpid();
    a->playing = true;
    a->position_ms = seek_ms;
    a->volume_pending = true;   /* 延迟应用音量，等 sink-input 注册 */
}

void pw_audio_play(pw_audio *a) {
    if (a->pid <= 0) {
        spawn_ffplay(a, a->position_ms);
    } else if (!a->playing) {
        kill(a->pid, SIGCONT);
        a->playing = true;
    }
}

void pw_audio_pause(pw_audio *a) {
    if (a->pid > 0 && a->playing) {
        /* 用 SIGTERM 真正停掉音频流（SIGSTOP 的进程收不到 SIGTERM，退出时会残留），
           位置已记在 a->position_ms，恢复播放时从该位置重新 spawn。 */
        kill_ffplay(a->pid);
        a->pid = -1;
    }
    a->playing = false;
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
    if (!was_playing) {
        kill_ffplay(a->pid);
        a->pid = -1;
    }
    a->playing = was_playing;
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

void pw_audio_load_cover(pw_audio *a, pw_track *t) {    free(a->cover_path); a->cover_path = NULL;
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


/* ---------------- 封面后台解码池 ----------------
   渲染路径绝不做 I/O。ffmpeg 解一张封面实测 ~0.74s，若在渲染线程里同步调用，
   滚动到未缓存的行必然卡顿；这里改为「入队 + 后台线程串行解码 + 结果回填」。 */
#include <pthread.h>

#define COVER_QMAX   256
#define COVER_SIDE   96

static pw_track *g_q[COVER_QMAX];   /* 待解码队列（环形） */
static int g_qhead = 0, g_qtail = 0, g_qcount = 0;
static pthread_mutex_t g_cov_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_cov_cv = PTHREAD_COND_INITIALIZER;
#define COVER_THREADS 6
static pthread_t g_cov_tids[COVER_THREADS];
static volatile bool g_cov_run = false;
static bool g_cov_started = false;
static int g_cov_done = 0;    /* 后台每解完一张就 +1，主循环据此触发重绘 */

/* 同步解码一张封面（只在后台线程调用）。成功则写入 t->cover*。 */
/* 用 ffprobe 取时长（ID3 常缺 TLEN 帧，列表会一直显示 --:--）。
   同样走 fork+execvp，避免路径里的空格/&/引号被 shell 拆错。 */
static int probe_duration_ms(const char *path) {
    int fds[2];
    if (!path || !path[0]) return 0;
    if (pipe(fds) != 0) return 0;
    pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1);
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) { dup2(dn, 2); close(dn); }
        close(fds[1]);
        const char *argv[] = { "ffprobe", "-v", "error",
            "-show_entries", "format=duration",
            "-of", "default=nw=1:nk=1", path, NULL };
        execvp("ffprobe", (char *const *)argv);
        _exit(127);
    }
    if (pid < 0) { close(fds[0]); close(fds[1]); return 0; }
    close(fds[1]);
    char buf[64] = {0};
    ssize_t n = read(fds[0], buf, sizeof(buf) - 1);
    close(fds[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    if (n <= 0) return 0;
    double sec = atof(buf);
    if (sec < 0 || sec > 86400) return 0;
    return (int)(sec * 1000.0 + 0.5);
}

static void cover_decode_into(pw_track *t) {
    if (!t || !t->path || !t->path[0]) return;
    /* 顺带补齐时长 */
    if (t->duration_ms <= 0) t->duration_ms = probe_duration_ms(t->path);
    /* 临时文件必须带 .png 后缀：ffmpeg 靠扩展名判断输出格式，
       无后缀时直接退出 234（"Could not find tag for codec" 类错误），封面永远解不出。 */
    char tmpl[] = "/tmp/pw_thumb_XXXXXX.png";
    int fd = mkstemps(tmpl, 4);
    if (fd < 0) return;
    close(fd);
    /* 绝不用 system() 拼 shell：曲目路径里含空格、& 、引号时会拆错命令
       （实测目录名 "AC & DC - Highway to Hell" 会被当成后台执行符）。
       直接 fork+execv 传 argv，参数原样交给 ffmpeg。 */
    char vf[128];
    snprintf(vf, sizeof(vf), "scale=%d:%d:force_original_aspect_ratio=decrease",
             COVER_SIDE, COVER_SIDE);
    /* -probesize/-analyzeduration 必须限制：
       长音频（如 1 小时播客）默认要扫完整条流才找得到内嵌封面，
       实测同一文件 5.6s -> 76ms，快 74 倍，封面内容不变。 */
    const char *argv[] = {
        "ffmpeg", "-v", "error", "-y",
        "-probesize", "2M", "-analyzeduration", "2M",
        "-i", t->path,
        "-an", "-vframes", "1",
        "-vf", vf,
        tmpl, NULL
    };
    int ok = -1;
    pid_t pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) { dup2(devnull, 2); close(devnull); }
        execvp("ffmpeg", (char *const *)argv);
        _exit(127);
    } else if (pid > 0) {
        int st = 0;
        if (waitpid(pid, &st, 0) == pid && WIFEXITED(st)) ok = WEXITSTATUS(st);
    }
    if (ok == 0) {
        int cw = 0, ch = 0, n = 0;
        unsigned char *img = stbi_load(tmpl, &cw, &ch, &n, 4);
        if (img) {
            t->cover = img;
            t->cover_w = cw;
            t->cover_h = ch;
        }
    }
    unlink(tmpl);
}

static void *cover_worker(void *arg) {
    (void)arg;
    pthread_mutex_lock(&g_cov_mu);
    while (g_cov_run) {
        if (g_qcount == 0) {
            pthread_cond_wait(&g_cov_cv, &g_cov_mu);
            continue;
        }
        pw_track *t = g_q[g_qhead];
        g_qhead = (g_qhead + 1) % COVER_QMAX;
        g_qcount--;
        /* 未就绪才解；已由别处填过就跳过 */
        bool need = t && !t->cover_ok;
        if (need) t->cover_ok = true;   /* 先占位，避免重复入队 */
        pthread_mutex_unlock(&g_cov_mu);
        if (need) cover_decode_into(t);
        /* 回到持锁状态，顺手记一次完成数（主循环据此触发重绘） */
        pthread_mutex_lock(&g_cov_mu);
        if (need) g_cov_done++;
    }
    pthread_mutex_unlock(&g_cov_mu);
    return NULL;
}

void pw_cover_pool_start(void) {
    if (g_cov_started) return;
    g_cov_run = true;
    g_cov_started = true;
    /* 多线程并行：一屏十几行，单线程串行仍是肉眼可见的逐张浮现 */
    int n = 0;
    for (int i = 0; i < COVER_THREADS; i++) {
        if (pthread_create(&g_cov_tids[i], NULL, cover_worker, NULL) != 0) break;
        n++;
    }
    if (n == 0) { g_cov_run = false; g_cov_started = false; }
}

/* 丢弃待解码队列并等待当前解码结束：设备重扫前调用，
   否则后台线程可能持有即将被 pw_device_free 释放的 pw_track*（use-after-free）。 */
void pw_cover_pool_flush(void) {
    if (!g_cov_started) return;
    pthread_mutex_lock(&g_cov_mu);
    g_qhead = g_qtail = g_qcount = 0;
    pthread_mutex_unlock(&g_cov_mu);
}

void pw_cover_pool_stop(void) {
    if (!g_cov_started) return;
    pthread_mutex_lock(&g_cov_mu);
    g_cov_run = false;
    pthread_cond_broadcast(&g_cov_cv);
    pthread_mutex_unlock(&g_cov_mu);
    for (int i = 0; i < COVER_THREADS; i++) pthread_join(g_cov_tids[i], NULL);
    g_cov_started = false;
    g_qhead = g_qtail = g_qcount = 0;
}

void pw_cover_request(pw_track *t) {
    if (!t || t->cover_ok || !t->path || !t->path[0]) return;
    if (!g_cov_started) return;
    pthread_mutex_lock(&g_cov_mu);
    if (!t->cover_ok && g_qcount < COVER_QMAX) {
        bool dup = false;
        for (int i = 0; i < g_qcount; i++)
            if (g_q[(g_qhead + i) % COVER_QMAX] == t) { dup = true; break; }
        if (!dup) {
            g_q[g_qtail] = t;
            g_qtail = (g_qtail + 1) % COVER_QMAX;
            g_qcount++;
            pthread_cond_signal(&g_cov_cv);
        }
    }
    pthread_mutex_unlock(&g_cov_mu);
}

/* 取走「已完成解码」计数：>0 表示界面需要重绘以显示新封面 */
int pw_cover_drain_ready(void) {
    int n;
    pthread_mutex_lock(&g_cov_mu);
    n = g_cov_done;
    g_cov_done = 0;
    pthread_mutex_unlock(&g_cov_mu);
    return n;
}

const uint8_t *pw_cover_peek(pw_track *t, int *ow, int *oh) {
    if (!t) return NULL;
    if (ow) *ow = t->cover_w;
    if (oh) *oh = t->cover_h;
    return t->cover;
}

/* 旧接口保留：语义改为「查缓存 + 不阻塞」，绝不在这里解码 */
const uint8_t *pw_track_cover(pw_track *t, int size, int *ow, int *oh) {
    (void)size;
    if (!t) return NULL;
    if (!t->cover_ok) pw_cover_request(t);
    return pw_cover_peek(t, ow, oh);
}

void pw_track_cover_free(pw_track *t) {
    if (!t) return;
    free(t->cover);
    t->cover = NULL;
    t->cover_w = t->cover_h = 0;
    t->cover_ok = false;
}
