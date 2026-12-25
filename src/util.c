#include "pw.h"
#include "modeldb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <sys/stat.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/wait.h>

char *pw_strdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

char *pw_read_file(const char *path, size_t *outlen) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0 || sz > 64 * 1024 * 1024) { fclose(f); return NULL; }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[got] = 0;
    if (outlen) *outlen = got;
    return buf;
}

char *pw_dirname(const char *path) {
    if (!path) return NULL;
    const char *slash = strrchr(path, '/');
    if (!slash) return pw_strdup(".");
    if (slash == path) return pw_strdup("/");
    size_t n = (size_t)(slash - path);
    char *out = malloc(n + 1);
    if (out) { memcpy(out, path, n); out[n] = 0; }
    return out;
}

char *pw_basename(const char *path) {
    if (!path) return NULL;
    const char *slash = strrchr(path, '/');
    return pw_strdup(slash ? slash + 1 : path);
}

char *pw_strip_ext(const char *s) {
    if (!s) return NULL;
    const char *dot = strrchr(s, '.');
    if (!dot) return pw_strdup(s);
    size_t n = (size_t)(dot - s);
    char *out = malloc(n + 1);
    if (out) { memcpy(out, s, n); out[n] = 0; }
    return out;
}

void pw_basename_nl(const char *path, char *out, size_t n) {
    const char *slash = path ? strrchr(path, '/') : NULL;
    const char *base = slash ? slash + 1 : (path ? path : "");
    const char *dot = strrchr(base, '.');
    size_t len = dot ? (size_t)(dot - base) : strlen(base);
    if (len >= n) len = n - 1;
    memcpy(out, base, len);
    out[len] = 0;
}

/* LRC 时间 [mm:ss.xx] -> ms */
int pw_parse_lrc_time(const char *s) {
    int min = 0, sec = 0, frac = 0;
    if (sscanf(s, "%d:%d.%d", &min, &sec, &frac) >= 2) {
        /* frac 可能是 2 位(xx/100)或 1 位(x/10) */
        if (frac >= 100) frac /= 10;
        return min * 60000 + sec * 1000 + frac * 10;
    }
    return -1;
}

void pw_format_time(int ms, char *out, size_t n) {
    if (ms < 0) ms = 0;
    int sec = ms / 1000;
    int min = sec / 60;
    sec %= 60;
    snprintf(out, n, "%d:%02d", min, sec);
}

void pw_format_size(uint64_t bytes, char *out, size_t n) {
    const char *units[] = {"B", "KB", "MB", "GB", "TB"};
    double v = (double)bytes;
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; i++; }
    if (i == 0) snprintf(out, n, "%llu %s", (unsigned long long)bytes, units[i]);
    else snprintf(out, n, "%.1f %s", v, units[i]);
}

uint32_t pw_hash(const char *s) {
    uint32_t h = 2166136261u;
    for (; s && *s; s++) { h ^= (uint8_t)*s; h *= 16777619u; }
    return h;
}

bool pw_streq_ci(const char *a, const char *b) {
    if (!a || !b) return a == b;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++; b++;
    }
    return *a == 0 && *b == 0;
}

void pw_strlist_add(pw_strlist *l, char *s) {
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 16;
        char **nv = realloc(l->v, (size_t)nc * sizeof(*nv));
        if (!nv) return;
        l->v = nv; l->cap = nc;
    }
    l->v[l->n++] = s;
}

void pw_strlist_free(pw_strlist *l) {
    for (int i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
    l->v = NULL; l->n = l->cap = 0;
}

/* 在浏览器打开索尼官方帮助指南。
 * 地址来自型号能力数据库（data/models.json 的 manual 字段）：
 *   已知型号 -> 官方指南直达 URL
 *   未知型号 -> Bing site: 检索兜底（不会失效）
 * 用 fork+execvp 调 xdg-open，避免 system() 拼 shell 被型号里的字符影响。 */

/* 未知型号的兜底：用 site: 限定在索尼官方指南域名内检索该型号。
   实测该入口对任意型号都返回 200，比把用户丢到下载中心首页有用得多。 */
static void guide_search_url(const char *model, char *out, size_t n) {
    char q[256];
    /* 保留字母数字与连字符（型号主体），UTF-8 多字节字符原样保留，
       否则"索尼某型号"这种串会被滤成单个字母，检索毫无意义。 */
    size_t k = 0;
    for (const char *p = model; p && *p && k < sizeof(q) - 32; p++) {
        unsigned char ch = (unsigned char)*p;
        if (ch >= 0x80) { q[k++] = (char)ch; continue; }   /* UTF-8 续字节/首字节 */
        if (isalnum(ch) || ch == '-' || ch == '_') q[k++] = (char)ch;
    }
    q[k] = 0;
    /* 全被滤掉（例如只剩空格）时退回通用入口 */
    if (!q[0]) snprintf(q, sizeof(q), "WALKMAN");
    snprintf(out, n, "https://www.bing.com/search?q=site%%3Ahelpguide.sony.net%%20%s", q);
}

const struct pw_model_caps *pw_model_caps_for(const char *model) {
    return pw_model_find(model);
}

void pw_open_official_guide(const char *model) {
    char url[512];
    const pw_model_caps *caps = model && model[0] ? pw_model_find(model) : NULL;
    if (caps && caps->manual && caps->manual[0])
        snprintf(url, sizeof(url), "%s", caps->manual);
    else if (model && model[0]) guide_search_url(model, url, sizeof(url));
    else snprintf(url, sizeof(url), "https://helpguide.sony.net/networkplayer/");
    pid_t pid = fork();
    if (pid == 0) {
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) { dup2(dn, 1); dup2(dn, 2); close(dn); }
        const char *argv[] = { "xdg-open", url, NULL };
        execvp("xdg-open", (char *const *)argv);
        _exit(127);
    } else if (pid > 0) {
        /* 不等待，浏览器自己起；父进程顺手回收避免僵尸 */
        int st = 0;
        waitpid(pid, &st, WNOHANG);
    }
}
