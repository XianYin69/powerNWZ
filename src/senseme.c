/* SenseMe™ 频道：自建 12 TONE 分析
 *
 * 背景：索尼 Walkman 的 SensMe 频道依赖 12 TONE ANALYSIS 的每曲分析结果，
 * 那份数据库在设备内置闪存里，UMS（普通 USB 大容量存储）挂载看不到，
 * 所以本程序自己做一份等价分析：
 *
 *   1. ffmpeg 解码一首曲子的中段（12 秒，从 40% 处开始，跳过前奏），
 *      单声道 22.05kHz s16le 从管道读入；
 *   2. 2048 点 Hann 窗、1024 跳步做幅度谱；由谱算：
 *        能量 energy  = 时域 RMS
 *        明亮 bright  = 谱质心
 *        低频 bass    = <200Hz 能量占比
 *        打击 perc    = 谱通量（帧间增长量之和）均值
 *        和声 harm    = 谱峰尖锐度（谐波/噪声比）
 *        节奏 bpm     = 谱通量包络自相关的对数正态加权峰值
 *   3. 每个频道是一个「原型」：各特征取中心值 + 宽度（以曲库内的百分位差为
 *      尺度），距离用高斯核，再乘一个软门限（如「激烈」要求能量够大、
 *      「抒情」要求低能量低打击感），分数 ≥ 0.35 的曲子进该频道。
 *      这样不依赖绝对标定——曲库整体偏安静也不会所有曲子都掉进「轻柔」。
 *
 * 全程后台线程 + 磁盘缓存，渲染路径只读缓存。 */
#include "pw.h"
#include "senseme.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#define SM_RATE     22050
#define SM_WIN      1024
#define SM_HOP      512
#define SM_NBIN     (SM_WIN / 2)
#define SM_SECONDS  12
#define SM_CHUNK    (SM_RATE * SM_SECONDS)
#define SM_TIMEOUT  12          /* 单曲 ffmpeg 超时（秒） */

/* ---------------- 特征归一化与频道原型 ---------------- */

/* 每个频道是一个「倾向」：6 个特征的加权和 + 软门限。
   比原型匹配更稳：原型距离在特征尺度很窄的曲库里（如 bright 0.65..0.83）
   会被单个维度主导，导致频道数量严重失衡；加权和可以按维度重要性取舍。
   6 个维度：energy 能量、bright 亮度、bass 低音、perc 打击感、harm 和声、bpm 节奏 */
typedef struct {
    float w_energy, w_bright, w_bass, w_perc, w_harm, w_bpm;
    /* 门限在归一化刻度（0..1，0.5=曲库中位）上：>0 表示"必须高于/低于该值" */
    float gate_energy_lo, gate_energy_hi;
    float gate_perc_lo, gate_harm_lo, gate_bass_hi;
    float jitter;
    /* 每个频道最多收多少比例，防止高权重频道独占曲库 */
    float max_ratio;
} sm_proto;

/* 权重按"这个维度更像什么"定：bpm 用 0.5 表示"不看节奏" */
static const sm_proto g_proto[SM_COUNT] = {
    /*                能量  亮度  低音  打击  和声  节奏   门限(能量低/高,打击≥,和声≥,低音≤)     扰动  最多比例 */
    /* 早晨 */ {  0.10f, 0.35f, 0.00f, -0.30f, 0.20f, 0.00f, -1,-1, -1, -1, -1, 0.00f, 0.00f },
    /* 白天 */ {  0.30f, 0.10f, 0.00f,  0.20f, 0.00f, 0.10f, -1,-1, -1, -1, -1, 0.00f, 0.00f },
    /* 傍晚 */ {  0.35f, 0.00f, 0.15f,  0.20f, 0.00f, 0.00f, -1,-1, -1, -1, -1, 0.00f, 0.00f },
    /* 夜晚 */ {  0.00f, 0.00f, 0.45f, -0.20f, 0.25f, 0.00f, -1,-1, -1, -1, -1, 0.00f, 0.00f },
    /* 午夜 */ { -0.35f, -0.20f, 0.40f, -0.35f, 0.30f, 0.00f, -1,-1, -1, -1, -1, 0.00f, 0.00f },
    /* 随机 */ {  0.00f, 0.00f, 0.00f,  0.00f, 0.00f, 0.00f, -1,-1, -1, -1, -1, 0.00f, 1.00f },
    /* 活力 */ {  0.55f, 0.15f, 0.00f,  0.55f, -0.20f, 0.45f, 0.50f,-1, 0.45f, -1, -1, 0.10f, 0.30f },
    /* 休闲 */ { -0.35f, -0.15f, 0.20f, -0.35f, 0.35f, -0.15f, -1,0.50f, 0.0f, 0.35f, -1, 0.10f, 0.30f },
    /* 欢快 */ {  0.35f, 0.45f, -0.15f, 0.30f, -0.10f, 0.25f, 0.35f,-1, -1, -1, -1, 0.12f, 0.30f },
    /* 轻柔 */ { -0.50f, -0.30f, 0.05f, -0.50f, 0.30f, -0.20f, -1,0.35f, 0.0f, -1, -1, 0.10f, 0.30f },
    /* 沙发 */ { -0.10f, -0.15f, 0.55f, -0.15f, 0.40f, -0.10f, -1,0.72f, -1, 0.40f, 0.60f, 0.10f, 0.30f },
    /* 抒情 */ { -0.45f, -0.20f, -0.05f, -0.50f, 0.50f, -0.25f, -1,0.45f, 0.0f, 0.55f, -1, 0.10f, 0.30f },
    /* 舞曲 */ {  0.40f, 0.10f, 0.55f,  0.45f, -0.25f, 0.40f, 0.35f,-1, 0.40f, -1, 0.55f, 0.10f, 0.30f },
    /* 激烈 */ {  0.70f, 0.10f, 0.25f,  0.65f, -0.30f, 0.35f, 0.60f,-1, 0.55f, -1, -1, 0.08f, 0.25f },
};

static const char *g_ch_names[SM_COUNT] = {
    "早晨", "白天", "傍晚", "夜晚", "午夜",
    "所有歌曲随机播放",
    "活力", "休闲", "欢快", "轻柔", "沙发音乐", "抒情", "舞曲", "激烈",
};

const char *pw_sm_channel_name(pw_sm_channel ch) {
    if ((int)ch < 0 || (int)ch >= SM_COUNT) return "频道";
    return g_ch_names[ch];
}

int pw_sm_time_channel(int hour) {
    if (hour < 0 || hour > 23) hour = 0;
    if (hour >= 5  && hour < 11) return SM_MORNING;
    if (hour >= 11 && hour < 16) return SM_DAY;
    if (hour >= 16 && hour < 19) return SM_EVENING;
    if (hour >= 19 && hour < 23) return SM_NIGHT;
    return SM_MIDNIGHT;
}

int pw_sm_time_index(pw_sm_channel ch) {
    switch (ch) {
        case SM_MORNING:  return 0;
        case SM_DAY:      return 1;
        case SM_EVENING:  return 2;
        case SM_NIGHT:    return 3;
        case SM_MIDNIGHT: return 4;
        default:          return -1;
    }
}

/* ---------------- 缓存：~/.cache/powernwz/senseme.v2 ---------------- */

typedef struct {
    char *key;              /* 文件名 | 大小 | mtime */
    char *dir;              /* 所在目录：同名不同目录的同曲会被区分 */
    pw_sm_feat f;
    bool ok;                /* 分析是否成功（失败项不再重试，避免死循环） */
} sm_entry;

static sm_entry *g_entries = NULL;
static int g_nentries = 0, g_cap_entries = 0;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static char *g_cache_path = NULL;
static char *g_cache_dir = NULL;

static void ensure_cache_path(void) {
    if (g_cache_path) return;
    const char *base = getenv("XDG_CACHE_HOME");
    char dir[1024];
    if (base && base[0]) snprintf(dir, sizeof(dir), "%s/powernwz", base);
    else {
        const char *home = getenv("HOME");
        snprintf(dir, sizeof(dir), "%s/.cache/powernwz", home ? home : "/tmp");
    }
    g_cache_dir = pw_strdup(dir);
    char p[1200];
    snprintf(p, sizeof(p), "%s/senseme.v2", dir);
    g_cache_path = pw_strdup(p);
}

static int cmp_entry_key(const void *a, const void *b) {
    return strcmp(((const sm_entry *)a)->key, ((const sm_entry *)b)->key);
}

static void entries_sort(void) {
    if (g_nentries > 1)
        qsort(g_entries, (size_t)g_nentries, sizeof(sm_entry), cmp_entry_key);
}

static sm_entry *entry_find2(const char *key, const char *dir) {
    int lo = 0, hi = g_nentries - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        int c = strcmp(g_entries[mid].key, key);
        if (c == 0) {
            /* 同 key 可能有多个目录：线性扫相同 key 的邻居 */
            int i = mid;
            while (i > 0 && strcmp(g_entries[i - 1].key, key) == 0) i--;
            for (; i < g_nentries && strcmp(g_entries[i].key, key) == 0; i++) {
                if (strcmp(g_entries[i].dir, dir) == 0) return &g_entries[i];
            }
            return NULL;
        }
        if (c < 0) lo = mid + 1; else hi = mid - 1;
    }
    return NULL;
}

static void split_path(const char *path, char *dir, size_t dn) {
    snprintf(dir, dn, "%s", path ? path : "");
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0;
}

static sm_entry *entry_find(const char *key, const char *path) {
    char dir[768];
    split_path(path, dir, sizeof(dir));
    return entry_find2(key, dir);
}

static sm_entry *entry_add(const char *key, const char *dir, const pw_sm_feat *f) {
    if (g_nentries == g_cap_entries) {
        int nc = g_cap_entries ? g_cap_entries * 2 : 256;
        sm_entry *n = realloc(g_entries, (size_t)nc * sizeof(sm_entry));
        if (!n) return NULL;
        g_entries = n; g_cap_entries = nc;
    }
    sm_entry *e = &g_entries[g_nentries++];
    memset(e, 0, sizeof(*e));
    e->key = pw_strdup(key);
    e->dir = pw_strdup(dir ? dir : "");
    e->ok = (f != NULL);
    if (f) e->f = *f;
    entries_sort();
    return entry_find2(key, e->dir);
}

static void entry_remove2(const char *key, const char *dir) {
    sm_entry *e = entry_find2(key, dir);
    if (!e) return;
    size_t idx = (size_t)(e - g_entries);
    free(e->key);
    free(e->dir);
    memmove(&g_entries[idx], &g_entries[idx + 1],
            (size_t)(g_nentries - (int)idx - 1) * sizeof(sm_entry));
    g_nentries--;
}

static void make_key(const char *path, char *out, size_t n) {
    struct stat st;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if (stat(path, &st) == 0)
        snprintf(out, n, "%s|%lld|%lld", base, (long long)st.st_size, (long long)st.st_mtime);
    else
        snprintf(out, n, "%s|?|?", base);
}

static void cache_load(void) {
    ensure_cache_path();
    FILE *fp = fopen(g_cache_path, "r");
    if (!fp) return;
    char line[2048];
    while (fgets(line, sizeof(line), fp)) {
        char key[600], dir[800];
        pw_sm_feat f;
        f.tones = 0.5f;
        char flag = ' ';
        int nf = sscanf(line, "%599[^;];%799[^;];%c%f %f %f %f %f %f %f",
                        key, dir, &flag, &f.bpm, &f.energy, &f.bright, &f.bass,
                        &f.perc, &f.harm, &f.tones);
        if (nf < 9) continue;
        float sane[7] = { f.bpm, f.energy, f.bright, f.bass, f.perc, f.harm, f.tones };
        bool ok = true;
        for (int k = 0; k < 7; k++)
            if (!(sane[k] == sane[k]) || isinf(sane[k])) ok = false;   /* NaN/Inf 丢弃 */
        if (!ok) continue;
        char *nl = strchr(dir, '\n');
        if (nl) *nl = 0;
        if (entry_find2(key, dir)) entry_remove2(key, dir);   /* 去重，后写的赢 */
        sm_entry *e = entry_add(key, dir, &f);
        if (e && flag == '!') e->ok = false;
    }
    fclose(fp);
}

static void cache_save(void) {
    ensure_cache_path();
    if (!g_cache_dir) return;
    mkdir(g_cache_dir, 0755);
    char tmp[1300];
    snprintf(tmp, sizeof(tmp), "%s.tmp", g_cache_path);
    FILE *fp = fopen(tmp, "w");
    if (!fp) return;
    for (int i = 0; i < g_nentries; i++) {
        const sm_entry *e = &g_entries[i];
        /* key;dir;标记 特征七项；失败项标记为 '!'，下次启动也不再重试 */
        fprintf(fp, "%s;", e->key);
        for (const char *d = e->dir ? e->dir : ""; *d; d++) fputc(*d == ';' || *d == '\n' ? '_' : *d, fp);
        fprintf(fp, ";%c%.2f %.4f %.4f %.4f %.4f %.4f %.4f\n", e->ok ? ' ' : '!',
                e->f.bpm, e->f.energy, e->f.bright, e->f.bass, e->f.perc, e->f.harm,
                e->f.tones);
    }
    fclose(fp);
    if (rename(tmp, g_cache_path) != 0) unlink(tmp);
}

/* ---------------- 音频分析 ---------------- */

/* 跑一次 ffmpeg 解码片段到 pcm（单声道 22.05k s16le）。超时返回 false。 */
static bool decode_segment(const char *path, int16_t *pcm, int expect)
{
    /* 先用 ffprobe 拿时长：取中段 12 秒（从 40% 处起），跳过前奏也不撞结尾淡出。
       ffprobe 对坏文件也可能失败，失败就从头读。 */
    double dur = 0;
    {
        int fd2[2];
        if (pipe(fd2) == 0) {
            pid_t p2 = fork();
            if (p2 == 0) {
                dup2(fd2[1], STDOUT_FILENO);
                int devnull = open("/dev/null", O_WRONLY);
                if (devnull >= 0) dup2(devnull, STDERR_FILENO);
                close(fd2[0]); close(fd2[1]);
                execlp("ffprobe", "ffprobe", "-v", "error", "-show_entries", "format=duration",
                       "-of", "default=nw=1:nk=1", path, (char *)NULL);
                _exit(127);
            }
            close(fd2[1]);
            char buf[64] = {0};
            ssize_t r = read(fd2[0], buf, sizeof(buf) - 1);
            close(fd2[0]);
            if (r > 0) dur = atof(buf);
            int st2; waitpid(p2, &st2, 0);
        }
    }
    char ss[32] = "0";
    if (dur > 24) snprintf(ss, sizeof(ss), "%.1f", dur * 0.40);

    int fd[2];
    if (pipe(fd) != 0) return false;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addclose(&fa, fd[0]);
    posix_spawn_file_actions_adddup2(&fa, fd[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&fa, fd[1]);   /* 关掉，免得占着管道写端 */
    posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

    char *argv[] = {
        "ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "quiet",
        "-ss", ss, "-t", "12",
        "-i", (char *)path,
        "-map", "a:0", "-vn", "-ac", "1", "-ar", "22050",
        "-f", "s16le", "-", NULL
    };
    pid_t pid;
    int rc = posix_spawnp(&pid, "ffmpeg", &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fd[1]);
    if (rc != 0) { close(fd[0]); return false; }

    int total = 0;
    for (;;) {
        if (total >= expect) break;
        ssize_t n = read(fd[0], (char *)pcm + (size_t)total * 2, (size_t)(expect - total) * 2);
        if (n <= 0) break;
        total += (int)(n / 2);
    }
    close(fd[0]);
    kill(pid, SIGTERM);   /* 取够了就收工，长曲子不用等 */
    int st = 0;
    for (int i = 0; i < 20; i++) {
        if (waitpid(pid, &st, WNOHANG) == pid) break;
        struct timespec ts = {0, 20 * 1000 * 1000};
        nanosleep(&ts, NULL);
    }
    return total >= SM_WIN * 2;   /* 至少两帧才值得分析 */
}

/* 自相关求节奏：包络取 40~200 BPM 范围的峰，对数正态加权让 120BPM 附近更可信 */
static float estimate_bpm(const float *env, int n, float fps)
{
    if (n < 64) return 100.f;
    int lo = (int)(fps * 60.f / 200.f);   /* 200 BPM -> 最小滞后 */
    int hi = (int)(fps * 60.f / 60.f);    /* 60 BPM  -> 最大滞后 */
    if (hi >= n) hi = n - 1;
    if (lo < 1) lo = 1;
    if (hi <= lo) return 100.f;
    float mean = 0;
    for (int i = 0; i < n; i++) mean += env[i];
    mean /= n;
    float best = -1; int best_lag = lo;
    for (int lag = lo; lag <= hi; lag++) {
        float ac = 0;
        for (int i = 0; i + lag < n; i++) ac += (env[i] - mean) * (env[i + lag] - mean);
        ac /= (float)(n - lag);
        float bpm = 60.f * fps / (float)lag;
        /* 对数正态先验：100 BPM 最可能，150/70 打对折 */
        float z = logf(bpm / 105.f) / 0.35f;
        ac *= expf(-0.5f * z * z);
        if (ac > best) { best = ac; best_lag = lag; }
    }
    return 60.f * fps / (float)best_lag;
}

static bool analyze_pcm(const int16_t *pcm, int n, pw_sm_feat *out)
{
    if (n < SM_WIN) return false;
    int nfr = (n - SM_WIN) / SM_HOP + 1;
    if (nfr < 8) nfr = 8;
    if (nfr > 300) nfr = 300;

    static float win[SM_WIN];
    static bool win_ready = false;
    if (!win_ready) {
        for (int i = 0; i < SM_WIN; i++) win[i] = 0.5f - 0.5f * cosf(2.f * (float)M_PI * i / (SM_WIN - 1));
        win_ready = true;
    }

    double *sumbin = calloc(SM_NBIN, sizeof(double));
    if (!sumbin) return false;
    float *env = malloc(sizeof(float) * (size_t)nfr);
    if (!env) { free(sumbin); return false; }

    float *prev = calloc(SM_NBIN, sizeof(float));
    float *mag = malloc(sizeof(float) * SM_NBIN);
    if (!prev || !mag) { free(sumbin); free(env); free(prev); free(mag); return false; }

    double rms_sum = 0, perc_sum = 0, harm_sum = 0, flux_den = 0;
    double peak_cnt = 0;
    int harm_fr = 0;
    for (int f = 0; f < nfr; f++) {
        const int16_t *src = pcm + f * SM_HOP;
        double acc = 0;
        for (int i = 0; i < SM_WIN; i++) {
            double x = (double)src[i] / 32768.0;
            acc += x * x;
        }
        rms_sum += sqrt(acc / SM_WIN);

        /* 幅度谱：DFT 直算 1024 个 bin × 300 帧 ≈ 300 万次乘加，几十毫秒可接受 */
        double flux = 0;
        int peaks = 0;
        double peak_e = 0, total_e = 0;
        for (int k = 0; k < SM_NBIN; k++) {
            double re = 0, im = 0;
            double w = 2.0 * M_PI * k / SM_WIN;
            for (int i = 0; i < SM_WIN; i += 2) {     /* 步进 2，谱形足够 */
                double x = (double)src[i] / 32768.0 * win[i];
                re += x * cos(w * i);
                im -= x * sin(w * i);
            }
            float m = (float)sqrt(re * re + im * im);
            mag[k] = m;
            float d = m - prev[k];
            if (d > 0) flux += d;
            sumbin[k] += m;
            total_e += m;
            prev[k] = m;
        }
        /* 局部谱峰：比左右邻居都高且高于本帧平均的 bin 视为谐波/旋律峰 */
        double frame_mean = total_e / SM_NBIN;
        for (int k = 2; k < SM_NBIN - 1; k++) {
            if (mag[k] > mag[k - 1] && mag[k] >= mag[k + 1] && mag[k] > frame_mean && mag[k] > 0.02f) {
                peaks += 1;
                peak_e += mag[k];
            }
        }
        peak_cnt += peaks;
        /* 只用有声帧统计谐波度：静音/轻声帧的"峰"是噪声，会把所有曲子拉成同一个值 */
        if (total_e > 1e-6) { harm_sum += peak_e / total_e; harm_fr++; }
        perc_sum += flux;
        flux_den += total_e;
        env[f] = (float)flux;
    }
    free(prev); free(mag);

    /* 谱质心与低频占比 */
    double num = 0, den = 0, bass_e = 0;
    int bass_bin = (int)(200.0 * SM_WIN / SM_RATE);
    for (int k = 1; k < SM_NBIN; k++) {
        num += sumbin[k] * (k * (double)SM_RATE / SM_WIN);
        den += sumbin[k];
        if (k <= bass_bin) bass_e += sumbin[k];
    }
    /* 对数频率质心（100Hz..8kHz 映射到 0..1）：线性频率质心会被几个强高频
       bin 拉满、几百 Hz 的差异被吞掉，换成感知刻度才分得开。 */
    if (den > 1e-9) {
        double lsum = 0;
        for (int k = 1; k < SM_NBIN; k++) {
            double hz = k * (double)SM_RATE / SM_WIN;
            if (hz < 100.0) continue;
            double u = log2(hz / 100.0) / log2(8000.0 / 100.0);
            if (u < 0) u = 0;
            if (u > 1) u = 1;
            lsum += sumbin[k] * u;
        }
        out->bright = (float)(lsum / den);
    } else {
        out->bright = 0.5f;
    }
    out->bass   = den > 1e-9 ? (float)(bass_e / den) : 0.3f;
    out->energy = (float)(rms_sum / nfr);
    /* 打击感 = 每帧谱通量 / 该帧总能量：和响度无关，只反映"变化有多剧烈" */
    out->perc   = (float)(perc_sum / (flux_den > 1e-9 ? flux_den : 1.0));
    out->harm   = harm_fr > 0 ? (float)(harm_sum / harm_fr) : 0.30f;
    /* 谐波度：平坦谱（噪声/打击）峰少，窄带（旋律/和弦）峰多 */
    out->tones  = (float)(peak_cnt / nfr);
    out->bpm    = estimate_bpm(env, nfr, (float)SM_RATE / SM_HOP);
    if (out->bpm < 50.f || out->bpm > 220.f) out->bpm = 100.f;

    /* 收敛到合理量纲，缓存好读 */
    out->energy = fminf(fmaxf(out->energy * 3.0f, 0.f), 1.f);
    out->harm   = fminf(fmaxf(out->harm, 0.f), 1.f);          /* 已是 0..1 比值 */
    out->tones  = fminf(fmaxf(out->tones / 60.f, 0.f), 1.f);
    out->perc   = fminf(fmaxf(out->perc, 0.f), 1.f);          /* 通量/能量 比值 */
    free(sumbin); free(env);
    return true;
}

/* ---------------- 后台分析池 ---------------- */

static pw_track **g_all = NULL;
static int g_nall = 0;
static int *g_state = NULL;        /* 0=未分析 1=已分析 2=失败 */
static int64_t *g_order = NULL;    /* 入队序号，FIFO */
static int g_ndone_total = 0;      /* 已分析条数（含缓存命中） */
static int g_ndone_new = 0;        /* 本次会话新算出的条数（供 drain） */
static int64_t g_seq = 0;
static bool g_running = false;
static bool g_quit = false;
static bool g_generation_bump = false;  /* flush 后让在跑的线程放弃 */
static unsigned g_generation = 0;
static pthread_t g_thread;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;

static void *sm_worker(void *arg) {
    (void)arg;
    for (;;) {
        pw_track *t = NULL;
        char key[512], tdir[768];
        unsigned gen;
        pthread_mutex_lock(&g_lock);
        while (!g_quit) {
            int best = -1;
            int64_t best_seq = 0;
            for (int i = 0; i < g_nall; i++) {
                if (g_state[i] == 0 && (best < 0 || g_order[i] < best_seq)) { best = i; best_seq = g_order[i]; }
            }
            if (best >= 0) {
                /* 取外卖：把指针和 key 拷出来，但 track 生命周期由 flush 的 generation 保证 */
                t = g_all[best];
                g_order[best] = INT64_MAX;   /* 占位，防重复取 */
                g_state[best] = 3;           /* 分析中 */
                make_key(t->path, key, sizeof(key));
                split_path(t->path, tdir, sizeof(tdir));
                gen = g_generation;
                break;
            }
            pthread_cond_wait(&g_cv, &g_lock);
        }
        if (g_quit) { pthread_mutex_unlock(&g_lock); break; }
        bool stale = (g_generation_bump && gen != g_generation);
        pthread_mutex_unlock(&g_lock);
        if (stale) continue;

        int16_t *pcm = malloc(sizeof(int16_t) * SM_CHUNK);
        pw_sm_feat f;
        bool ok = pcm && decode_segment(t->path, pcm, SM_CHUNK) && analyze_pcm(pcm, SM_CHUNK, &f);
        free(pcm);

        pthread_mutex_lock(&g_lock);
        if (g_generation_bump && gen != g_generation) {
            pthread_mutex_unlock(&g_lock);
            continue;
        }
        if (ok) {
            entry_remove2(key, tdir);
            entry_add(key, tdir, &f);
        } else {
            /* 记失败，之后不再重试（除非用户显式重置缓存） */
            entry_remove2(key, tdir);
            sm_entry *f0 = entry_add(key, tdir, NULL);
            if (f0) f0->ok = false;
        }
        /* 标回状态 */
        for (int i = 0; i < g_nall; i++) {
            if (g_all[i] == t && g_state[i] == 3) {
                g_state[i] = ok ? 1 : 2;
                break;
            }
        }
        if (ok) { g_ndone_total++; g_ndone_new++; }
        if (g_ndone_new % 8 == 0 || !ok) {
            /* 存盘开销很小（几百行），每 8 首落一次 */
            cache_save();
        }
        pthread_mutex_unlock(&g_lock);
    }
    pthread_mutex_lock(&g_lock);
    if (g_ndone_new) cache_save();
    pthread_mutex_unlock(&g_lock);
    return NULL;
}

void pw_sm_cache_reset(void);

void pw_sm_start(void) {
    if (g_running) return;
    pthread_mutex_lock(&g_lock);
    ensure_cache_path();
    if (g_nentries == 0) cache_load();
    pthread_mutex_unlock(&g_lock);
    g_quit = false;
    if (pthread_create(&g_thread, NULL, sm_worker, NULL) == 0)
        g_running = true;
}

void pw_sm_stop(void) {
    if (!g_running) return;
    pthread_mutex_lock(&g_lock);
    g_quit = true;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_lock);
    pthread_join(g_thread, NULL);
    g_running = false;
    pthread_mutex_lock(&g_lock);
    cache_save();
    pthread_mutex_unlock(&g_lock);
}

void pw_sm_flush(void) {
    pw_sm_cache_reset();      /* 缓存里是旧 track 指针，先丢 */
    pthread_mutex_lock(&g_lock);
    g_generation++;
    g_generation_bump = true;
    free(g_all); g_all = NULL; g_nall = 0;
    free(g_state); g_state = NULL;
    free(g_order); g_order = NULL;
    g_ndone_total = 0;
    pthread_mutex_unlock(&g_lock);
    /* 等后台那一首（如果有）退出，确保没人还在碰旧 track */
    if (g_running) {
        pthread_mutex_lock(&g_lock);
        for (int i = 0; i < 300; i++) {
            bool busy = false;
            for (int k = 0; k < g_nall; k++) if (g_state[k] == 3) busy = true;
            if (!busy) break;
            pthread_mutex_unlock(&g_lock);
            struct timespec ts = {0, 10 * 1000 * 1000};
            nanosleep(&ts, NULL);
            pthread_mutex_lock(&g_lock);
        }
        g_generation_bump = false;
        pthread_mutex_unlock(&g_lock);
    } else {
        pthread_mutex_lock(&g_lock);
        g_generation_bump = false;
        pthread_mutex_unlock(&g_lock);
    }
}

void pw_sm_submit(pw_track **tracks, int n) {
    if (!tracks || n <= 0) return;
    if (!g_running) pw_sm_start();
    pthread_mutex_lock(&g_lock);
    /* 先确认缓存里有哪些已经算过：命中直接标 1，不占队列 */
    for (int i = 0; i < n; i++) {
        pw_track *t = tracks[i];
        if (!t || !t->path) continue;
        char key[512];
        make_key(t->path, key, sizeof(key));
        sm_entry *e = entry_find(key, t->path);
        if (e) { g_ndone_total++; continue; }
        /* 防止同一首重复入队 */
        bool dup = false;
        for (int k = 0; k < g_nall; k++)
            if (g_all[k] == t) { dup = true; break; }
        if (dup) continue;
        pw_track **na = realloc(g_all, sizeof(pw_track *) * (size_t)(g_nall + 1));
        int *ns = realloc(g_state, sizeof(int) * (size_t)(g_nall + 1));
        int64_t *no = realloc(g_order, sizeof(int64_t) * (size_t)(g_nall + 1));
        if (!na || !ns || !no) { if (na) g_all = na; if (ns) g_state = ns; if (no) g_order = no; break; }
        g_all = na; g_state = ns; g_order = no;
        g_all[g_nall] = t;
        g_state[g_nall] = 0;
        g_order[g_nall] = g_seq++;
        g_nall++;
    }
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_lock);
}

int pw_sm_drain_done(bool drain) {
    pthread_mutex_lock(&g_lock);
    int v = g_ndone_new;
    if (drain) g_ndone_new = 0;
    pthread_mutex_unlock(&g_lock);
    return v;
}

static int g_last_total = 0;
static int g_last_done = 0;

void pw_sm_progress(int *done, int *total) {
    pthread_mutex_lock(&g_lock);
    int d = 0, tt = 0;
    for (int i = 0; i < g_nall; i++) {
        tt++;
        if (g_state[i] == 1) d++;
    }
    pthread_mutex_unlock(&g_lock);
    if (tt > 0) { g_last_total = tt; g_last_done = d; }
    /* total 用「会话里曾经提交过的最大数」，避免队列清空后归零 */
    if (done) *done = g_last_total ? g_last_done : 0;
    if (total) *total = g_last_total;
}

bool pw_sm_feat_of(const pw_track *t, pw_sm_feat *out) {
    if (!t || !t->path) return false;
    char key[512];
    make_key(t->path, key, sizeof(key));
    pthread_mutex_lock(&g_lock);
    char tmp_dbg[768];
    sm_entry *e = entry_find(key, t->path);
    if (getenv("PW_SM_DBG") && !e) {
        split_path(t->path, tmp_dbg, sizeof(tmp_dbg));
        fprintf(stderr, "[sm] miss key='%s' dir='%s' n=%d\n", key, tmp_dbg, g_nentries);
    }
    if (!e || !e->ok) {
        bool queued = false;
        for (int i = 0; i < g_nall; i++) if (g_all[i] == t) { queued = true; break; }
        pthread_mutex_unlock(&g_lock);
        /* 还没算出来且不在队列里（旧曲库或已被 flush）：补入队，下次再来查。
           注意别持锁调 submit（非递归锁会死锁）。 */
        if (!queued && g_running) pw_sm_submit((pw_track **)&t, 1);
        return false;
    }
    if (out) *out = e->f;
    pthread_mutex_unlock(&g_lock);
    return true;
}

void pw_sm_reset(pw_track **tracks, int n) {
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_nentries; i++) { free(g_entries[i].key); free(g_entries[i].dir); }
    free(g_entries); g_entries = NULL; g_nentries = 0; g_cap_entries = 0;
    g_last_total = 0; g_last_done = 0;
    pthread_mutex_unlock(&g_lock);
    cache_save();
    pw_sm_submit(tracks, n);
}

/* ---------------- 频道映射 ---------------- */

/* ---------------- 频道成员计算 ----------------
   特征先映射到 0..1 的"刻度"（0.5 是典型值，两端是极端）。
   映射尺度取「固定先验带宽」与「曲库实测 2σ」的较大者：
   曲库窄时用先验（避免偏执地把小差异放大），曲库宽时用实测（自适应）。
   这样单曲库、几十首小曲库、几百首大曲库都不会退化成"全部落在同一个频道"。 */
static float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }

/* 特征 -> 0.5 为中心的刻度。用「曲库实测 mean/sd」归一化，并把 sd 夹到
   一个下限：曲库本身很窄时不要把小差异放大成极端值（否则随机会变随机噪声）。
   实测这台设备的 237 首：energy 0.18..1.0、bright 0.65..0.83、bass 0.01..0.22，
   跟"教科书先验"差得远，所以必须按库自适应。 */
typedef struct { pw_track *t; pw_sm_feat f; } sm_snap;

typedef struct {
    float mean[7], sd[7];
} sm_norm;

static void feat_raw(const pw_sm_feat *f, float v[7]);

#define SM_SD_FLOOR(k) ((k) == 0 ? 0.10f : (k) == 1 ? 0.025f : (k) == 2 ? 0.030f \
                      : (k) == 3 ? 0.035f : (k) == 4 ? 0.025f : (k) == 5 ? 12.0f : 0.08f)

static void norm_build(sm_snap *sn, int cnt, sm_norm *nm) {
    for (int k = 0; k < 7; k++) { nm->mean[k] = 0; nm->sd[k] = 1; }
    if (cnt <= 0) return;
    double m[7] = {0}, sq[7] = {0};
    for (int i = 0; i < cnt; i++) {
        float v[7];
        feat_raw(&sn[i].f, v);
        for (int k = 0; k < 7; k++) { m[k] += v[k]; sq[k] += (double)v[k] * v[k]; }
    }
    for (int k = 0; k < 7; k++) {
        double mu = m[k] / cnt;
        double var = sq[k] / cnt - mu * mu;
        double sd = var > 0 ? sqrt(var) : 0;
        double floor_ = SM_SD_FLOOR(k);
        if (sd < floor_) sd = floor_;
        nm->mean[k] = (float)mu;
        nm->sd[k] = (float)sd;
    }
}

/* 原始特征按固定顺序取出：energy, bright, bass, perc, harm, bpm, tones */
static void feat_raw(const pw_sm_feat *f, float v[7]) {
    v[0] = f->energy; v[1] = f->bright; v[2] = f->bass;
    v[3] = f->perc;   v[4] = f->harm;   v[5] = f->bpm; v[6] = f->tones;
}

static void feat_scale(const pw_sm_feat *f, const sm_norm *nm, float scale[7]) {
    float v[7];
    feat_raw(f, v);
    for (int k = 0; k < 6; k++) {
        if (k == 5) { scale[5] = v[5]; continue; }        /* bpm 用真值比较 */
        /* ±2.2σ 映射到 0..1 */
        float p = 0.5f + (v[k] - nm->mean[k]) / (2.2f * nm->sd[k]);
        scale[k] = clamp01(p);
    }
    scale[6] = clamp01(0.5f + (v[6] - nm->mean[6]) / (1.6f * nm->sd[6]));
}

/* 频道打分：6 维加权和（0.5 是曲库中位，越偏离中位贡献越大 -> 乘 2 拉回 0..1）。
   再乘软门限，最后按比例截断（见 channel_fill）。 */
static float proto_score(const sm_proto *p, const float *q) {
    float s = 0.5f
            + (p->w_energy * (q[0] - 0.5f) + p->w_bright * (q[1] - 0.5f)
             + p->w_bass   * (q[2] - 0.5f) + p->w_perc   * (q[3] - 0.5f)
             + p->w_harm   * (q[4] - 0.5f)) * 2.0f;
    /* 节奏：真值 bpm 与目标差多少（不占权重则为 0） */
    if (p->w_bpm != 0.0f) {
        float bpm_ref = 0;
        if (p->w_bpm > 0) bpm_ref = 125.f;    /* 正向：越快越强 */
        float dz = (q[5] - bpm_ref) / 45.f;
        s += p->w_bpm * (clamp01(0.5f - 0.5f * dz) - 0.5f) * 2.0f * 0.5f;
    }
    if (p->gate_energy_lo >= 0) s *= clamp01((q[0] - p->gate_energy_lo) / 0.20f);
    if (p->gate_energy_hi >= 0) s *= clamp01((p->gate_energy_hi - q[0]) / 0.20f);
    if (p->gate_perc_lo  >= 0)  s *= clamp01((q[3] - p->gate_perc_lo) / 0.20f);
    if (p->gate_harm_lo  >= 0)  s *= clamp01((q[4] - p->gate_harm_lo) / 0.20f);
    if (p->gate_bass_hi  >= 0)  s *= clamp01((p->gate_bass_hi - q[2]) / 0.20f);
    return clamp01(s);
}

#define SM_THRESHOLD 0.35f

/* 时间频道：把曲子的"当下适配度"按一天中的位置算成排序权重。
   早晨偏明亮柔和，白天偏中等能量，傍晚偏能量与低频，夜晚偏低频和声，午夜最安静。
   不打散曲目顺序概念，按"现在最合适"从高到低排。 */
static float time_weight(int idx, const float *q) {
    static const float proto[5][4] = {
        /* energy, bright, bass, perc —— 0.5 都是"曲库中位" */
        {0.24f, 0.34f, 0.30f, 0.28f},   /* 早晨 */
        {0.58f, 0.56f, 0.50f, 0.56f},   /* 白天 */
        {0.66f, 0.50f, 0.62f, 0.58f},   /* 傍晚 */
        {0.42f, 0.44f, 0.68f, 0.38f},   /* 夜晚 */
        {0.22f, 0.28f, 0.64f, 0.24f},   /* 午夜 */
    };
    static const float w[4] = {0.22f, 0.26f, 0.28f, 0.24f};
    if (idx < 0 || idx > 4) return 0;
    float msd = 0;
    for (int k = 0; k < 4; k++) {
        float z = (q[k] - proto[idx][k]) / w[k];
        msd += z * z;
    }
    return expf(-0.5f * msd / 4.f);
}

/* 确定性扰动：同一首在同一频道里位置稳定（重复进入不跳），不同频道不同 */
static float jitter_of(const char *path, int ch) {
    uint32_t h = pw_hash(path ? path : "?");
    h ^= (uint32_t)(ch * 2654435761u);
    h ^= h >> 13; h *= 1274126177u; h ^= h >> 16;
    return (float)(h & 0xFFFF) / 65535.f;
}

typedef struct { pw_track *t; float score, key; } sm_cand;

static int cmp_cand(const void *a, const void *b) {
    const sm_cand *x = a, *y = b;
    if (x->key > y->key) return -1;
    if (x->key < y->key) return 1;
    return 0;
}

/* 收集曲库里有分析的曲目（快照，之后不加锁地做批量计算） */
static int collect_snapshot(pw_track **tracks, int n, sm_snap **out) {
    sm_snap *sn = malloc(sizeof(sm_snap) * (size_t)(n > 0 ? n : 1));
    if (!sn) { *out = NULL; return 0; }
    int cnt = 0;
    for (int i = 0; i < n; i++) {
        if (!tracks[i] || !tracks[i]->path) continue;
        if (!pw_sm_feat_of(tracks[i], &sn[cnt].f)) continue;
        sn[cnt].t = tracks[i];
        cnt++;
    }
    *out = sn;
    return cnt;
}

/* 按频道挑成员。时间频道 -> 按适配度排序；心情频道 -> 分数 + 微扰动，
   分数 < 阈值出局；随机频道 -> 全部按扰动排序。 */
static int channel_fill(pw_track **tracks, int n, pw_sm_channel ch, sm_cand **out_cand)
{
    *out_cand = NULL;
    sm_snap *sn = NULL;
    int cnt = collect_snapshot(tracks, n, &sn);
    if (cnt == 0) { free(sn); return 0; }
    sm_cand *cand = calloc((size_t)cnt, sizeof(sm_cand));
    if (!cand) { free(sn); return 0; }

    sm_norm nm;
    norm_build(sn, cnt, &nm);
    const sm_proto *p = (ch >= 0 && ch < SM_COUNT) ? &g_proto[ch] : &g_proto[SM_SHUFFLE];
    int tidx = pw_sm_time_index(ch);
    int m = 0;
    for (int i = 0; i < cnt; i++) {
        float q[7];
        feat_scale(&sn[i].f, &nm, q);
        if (tidx >= 0) {
            /* 时间频道收全部曲子，只按"当下有多合适"排序，不淘汰 */
            cand[m].t = sn[i].t;
            cand[m].score = time_weight(tidx, q);
            cand[m].key = cand[m].score;
            m++;
        } else if (ch == SM_SHUFFLE) {
            cand[m].t = sn[i].t;
            cand[m].score = 1.f;
            cand[m].key = jitter_of(sn[i].t->path, SM_SHUFFLE);
            m++;
        } else {
            float sc = proto_score(p, q);
            cand[m].t = sn[i].t;
            cand[m].score = sc;
            cand[m].key = sc + p->jitter * jitter_of(sn[i].t->path, (int)ch);
            m++;
        }
    }
    free(sn);

    /* 心情频道：按打分排序后截断。
       1) 绝对下限：低于 SM_THRESHOLD 的不要（避免"凑数"）；
       2) 相对下限：低于最佳分 60% 的不要（曲库整体不合适时频道就窄）；
       3) 比例上限：最多收 max_ratio 比例的曲子，防止一个频道吃掉整个曲库；
       保证至少 1 首（只要曲库非空），否则频道永远不显示。 */
    if (tidx < 0 && ch != SM_SHUFFLE) {
        qsort(cand, (size_t)m, sizeof(sm_cand), cmp_cand);
        float best = m > 0 ? cand[0].score : 0;
        float floor_abs = SM_THRESHOLD;
        float floor_rel = best * 0.60f;
        float floor_s = floor_abs > floor_rel ? floor_abs : floor_rel;
        int capn = (int)(cnt * p->max_ratio);
        if (capn < 1) capn = 1;
        int keep = 0;
        for (int i = 0; i < m && keep < capn; i++) {
            if (cand[i].score < floor_s && keep > 0) break;
            cand[keep++] = cand[i];
        }
        m = keep;
    }
    *out_cand = cand;
    return m;
}

/* ---------------- 频道结果缓存 ----------------
   渲染路径每帧都会问"每个频道有几首 / 成员是谁"，而一次 channel_fill 要扫遍
   整个曲库、对每首查缓存并排序。14 个频道 × 每帧 = 卡死（实测播放时界面无响应）。
   所以按「曲库指针 + 首数 + 分析代数」做一次缓存，只在真的变了才重算。 */
typedef struct {
    pw_track **tracks;
    int n;
    unsigned gen;
    int valid;
    uint64_t last_ts;
    sm_cand *cand;
    int cnt;
} sm_chan_cache;

static sm_chan_cache g_cc[SM_COUNT];

unsigned pw_sm_generation(void) {
    pthread_mutex_lock(&g_lock);
    unsigned v = (unsigned)(g_ndone_total * 131 + g_nentries * 7 + g_generation);
    pthread_mutex_unlock(&g_lock);
    return v;
}

void pw_sm_cache_reset(void) {
    for (int i = 0; i < SM_COUNT; i++) {
        free(g_cc[i].cand); g_cc[i].cand = NULL;
        g_cc[i].cnt = 0; g_cc[i].valid = 0;
    }
}

/* 取（必要时重算）某频道的候选数组，已按播放顺序排好 */
static const sm_chan_cache *chan_get(pw_track **tracks, int n, pw_sm_channel ch) {
    static unsigned long calls = 0;
    calls++;
    sm_chan_cache *cc = &g_cc[(int)ch];
    unsigned gen = pw_sm_generation();
    if (cc->valid && cc->tracks == tracks && cc->n == n && cc->gen == gen)
        return cc;
    /* 分析进行中代数会逐首变化，若每帧都重算就又卡死了。
       限制重建频率（400ms 一次），期间按上一代结果显示，够了。 */
    if (cc->valid && cc->tracks == tracks && cc->n == n) {
        uint64_t now = (uint64_t)clock() * 1000000ULL / CLOCKS_PER_SEC;
        if (now - cc->last_ts < 400) return cc;
    }
    sm_cand *cand = NULL;
    int cnt = channel_fill(tracks, n, ch, &cand);
    if (!cand) { cnt = 0; cand = NULL; }
    qsort(cand, (size_t)cnt, sizeof(sm_cand), cmp_cand);
    free(cc->cand);
    cc->cand = cand;
    cc->cnt = cnt;
    cc->tracks = tracks;
    cc->n = n;
    cc->gen = gen;
    cc->valid = 1;
    cc->last_ts = (uint64_t)clock() * 1000000ULL / CLOCKS_PER_SEC;
    return cc;
}

int pw_sm_channel_tracks(pw_track **tracks, int n, pw_sm_channel ch,
                         pw_track **out, int cap)
{
    if (!tracks || n <= 0) return 0;
    const sm_chan_cache *cc = chan_get(tracks, n, ch);
    int want = cc->cnt < cap ? cc->cnt : cap;
    for (int i = 0; i < want; i++) if (out) out[i] = cc->cand[i].t;
    return want;
}

int pw_sm_channel_count(pw_track **tracks, int n, pw_sm_channel ch) {
    if (!tracks || n <= 0) return 0;
    return chan_get(tracks, n, ch)->cnt;
}
