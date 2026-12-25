/* 轻量音乐工作室实现：LRC 编辑/时间轴、ffmpeg 轻量处理、导出到媒体库/WALKMAN。
 * 设计要点：
 *   - 纯 libc + pthread；所有子进程走 fork+execvp，不经 shell（路径含空格/& 安全）。
 *   - LRC 写入遵循 Sony 官方帮助指南：UTF-8 无 BOM、CR/LF/LF、每行 ≤95 字符、
 *     按时间升序、≤1024 行、≤512KB；写入用临时文件 + rename 保证原子性。
 *   - ffmpeg 音频链只拼白名单参数，杜绝注入；路径完全以 argv 传递。
 *   - 导出布局 <root>/MUSIC/<作者>-<媒体名称>/<作者>-<媒体名称>.<ext> + 同名 .lrc。 */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "studio.h"
#include "transcode.h"
#include "modeldb.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <strings.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

const int pw_studio_eq_freqs[PW_STUDIO_EQ_BANDS] = {
    60, 170, 310, 600, 1000, 3000, 6000, 12000, 14000, 16000
};

/* WALKMAN 官方限制（见 Sony 帮助指南「如何创建LRC文件」） */
#define PW_LRC_MAX_LINES  1024
#define PW_LRC_MAX_BYTES  (512 * 1024)
#define PW_LRC_MAX_CHARS  95
#define PW_LRC_LOAD_MAX   (1024 * 1024)  /* 读入上限，超过则拒绝 */

/* ---------------- 小工具 ---------------- */

static char *s_dup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static void set_err(char *err, size_t errsz, const char *fmt, ...) {
    if (!err || !errsz) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errsz, fmt, ap);
    va_end(ap);
}

static int make_dirs(const char *path) {
    if (!path || !*path) return 0;
    char *tmp = s_dup(path);
    if (!tmp) return -1;
    size_t n = strlen(tmp);
    while (n > 1 && tmp[n - 1] == '/') tmp[--n] = 0;
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) { free(tmp); return -1; }
            *p = '/';
        }
    }
    int rc = (mkdir(tmp, 0755) == 0 || errno == EEXIST) ? 0 : -1;
    free(tmp);
    return rc;
}

static char *read_whole(const char *path, size_t maxbytes) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0 || (size_t)sz > maxbytes) { fclose(f); return NULL; }
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[got] = 0;
    return buf;
}

static bool copy_file_atomic(const char *src, const char *dst, char *err, size_t errsz) {
    size_t cap = strlen(dst) + 64;
    char *tmp = (char *)malloc(cap);
    if (!tmp) { set_err(err, errsz, "内存不足"); return false; }
    snprintf(tmp, cap, "%s.pw-studio-tmp-%ld", dst, (long)getpid());

    FILE *in = fopen(src, "rb");
    if (!in) {
        set_err(err, errsz, "无法读取 %s: %s", src, strerror(errno));
        free(tmp); return false;
    }
    FILE *out = fopen(tmp, "wb");
    if (!out) {
        set_err(err, errsz, "无法写入 %s: %s", tmp, strerror(errno));
        fclose(in); free(tmp); return false;
    }
    char buf[65536];
    size_t got;
    while ((got = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, got, out) != got) {
            set_err(err, errsz, "写入 %s 失败", tmp);
            fclose(in); fclose(out); unlink(tmp); free(tmp); return false;
        }
    }
    bool bad = ferror(in) != 0;
    fclose(in);
    if (fclose(out) != 0) bad = true;
    if (bad) {
        set_err(err, errsz, "复制 %s 失败", src);
        unlink(tmp); free(tmp); return false;
    }
    if (rename(tmp, dst) != 0) {
        set_err(err, errsz, "无法替换 %s: %s", dst, strerror(errno));
        unlink(tmp); free(tmp); return false;
    }
    free(tmp);
    return true;
}

/* ---------------- LRC 时间轴 ---------------- */

/* 解析 mm:ss.xx / mm:ss.xxx / mm:ss:xx，返回毫秒；失败 -1 */
static int parse_lrc_time(const char *s) {
    if (!s || !isdigit((unsigned char)s[0])) return -1;
    int min = 0, sec = 0, frac = 0, nfrac = 0;
    const char *p = s;
    while (isdigit((unsigned char)*p)) { min = min * 10 + (*p - '0'); p++; }
    if (*p != ':') return -1;
    p++;
    if (!isdigit((unsigned char)*p)) return -1;
    while (isdigit((unsigned char)*p)) { sec = sec * 10 + (*p - '0'); p++; }
    if (*p == '.' || *p == ':') {
        p++;
        while (isdigit((unsigned char)*p)) {
            if (nfrac < 3) frac = frac * 10 + (*p - '0');
            nfrac++;
            p++;
        }
    }
    if (*p) return -1;
    if (nfrac == 0) frac = 0;
    else if (nfrac == 1) frac *= 100;
    else if (nfrac == 2) frac *= 10;
    else frac /= 10;   /* 毫秒 */
    return min * 60000 + sec * 1000 + frac;
}

static void format_lrc_time(int ms, char *out, size_t n) {
    if (ms < 0) ms = 0;
    snprintf(out, n, "[%02d:%02d.%02d]", ms / 60000, (ms / 1000) % 60, (ms / 10) % 100);
}

/* 按 UTF-8 字符截断到 max_chars 个字符（不切断多字节序列） */
static void truncate_utf8(char *s, int max_chars) {
    int chars = 0;
    for (char *p = s; *p; ) {
        unsigned char c = (unsigned char)*p;
        int len = c < 0x80 ? 1 : (c < 0xE0 ? 2 : (c < 0xF0 ? 3 : 4));
        if (chars >= max_chars) { *p = 0; return; }
        /* 防止最后几个字节是不完整 UTF-8 序列时 p += len 越过 NUL */
        for (int k = 1; k < len; k++) if (!p[k]) { p[k] = 0; return; }
        p += len;
        chars++;
    }
}

pw_studio_lrc *pw_studio_lrc_new(void) {
    return (pw_studio_lrc *)calloc(1, sizeof(pw_studio_lrc));
}

void pw_studio_lrc_free(pw_studio_lrc *l) {
    if (!l) return;
    for (int i = 0; i < l->n; i++) free(l->lines[i].text);
    free(l->lines);
    free(l);
}

static bool lrc_grow(pw_studio_lrc *l) {
    if (l->n < l->cap) return true;
    int nc = l->cap ? l->cap * 2 : 32;
    pw_studio_lyric_line *nv = (pw_studio_lyric_line *)realloc(
        l->lines, (size_t)nc * sizeof(*nv));
    if (!nv) return false;
    l->lines = nv;
    l->cap = nc;
    return true;
}

int pw_studio_lrc_add(pw_studio_lrc *l, int time_ms, const char *text) {
    if (!l || time_ms < 0 || !text) return -1;
    char *copy = s_dup(text);
    if (!copy || !lrc_grow(l)) { free(copy); return -1; }
    int idx = l->n++;
    l->lines[idx].time_ms = time_ms;
    l->lines[idx].text = copy;
    return idx;
}

int pw_studio_lrc_set_text(pw_studio_lrc *l, int idx, const char *text) {
    if (!l || idx < 0 || idx >= l->n || !text) return -1;
    char *copy = s_dup(text);
    if (!copy) return -1;
    free(l->lines[idx].text);
    l->lines[idx].text = copy;
    return 0;
}

int pw_studio_lrc_set_time(pw_studio_lrc *l, int idx, int time_ms) {
    if (!l || idx < 0 || idx >= l->n || time_ms < 0) return -1;
    l->lines[idx].time_ms = time_ms;
    return 0;
}

bool pw_studio_lrc_remove(pw_studio_lrc *l, int idx) {
    if (!l || idx < 0 || idx >= l->n) return false;
    free(l->lines[idx].text);
    memmove(&l->lines[idx], &l->lines[idx + 1],
            (size_t)(l->n - idx - 1) * sizeof(l->lines[0]));
    l->n--;
    return true;
}

void pw_studio_lrc_shift(pw_studio_lrc *l, int idx, int delta_ms) {
    if (!l) return;
    if (idx < 0) {
        for (int i = 0; i < l->n; i++) {
            long t = (long)l->lines[i].time_ms + delta_ms;
            l->lines[i].time_ms = t < 0 ? 0 : (int)t;
        }
    } else if (idx < l->n) {
        long t = (long)l->lines[idx].time_ms + delta_ms;
        l->lines[idx].time_ms = t < 0 ? 0 : (int)t;
    }
}

void pw_studio_lrc_offset(pw_studio_lrc *l, int offset_ms) {
    if (l) l->offset_ms = offset_ms;
}

void pw_studio_lrc_sort(pw_studio_lrc *l) {
    if (!l || l->n < 2) return;
    /* 插入排序：时间轴基本有序，且保持同时间行的原有顺序（稳定） */
    for (int i = 1; i < l->n; i++) {
        pw_studio_lyric_line key = l->lines[i];
        int j = i - 1;
        while (j >= 0 && l->lines[j].time_ms > key.time_ms) {
            l->lines[j + 1] = l->lines[j];
            j--;
        }
        l->lines[j + 1] = key;
    }
}

int pw_studio_lrc_index_at(const pw_studio_lrc *l, int time_ms) {
    if (!l || l->n == 0) return -1;
    int t = time_ms - l->offset_ms;
    int idx = -1;
    for (int i = 0; i < l->n; i++) {
        if (l->lines[i].time_ms <= t) idx = i;
        else break;
    }
    return idx;
}

void pw_studio_lrc_rescale(pw_studio_lrc *l, int src_ms, int dst_ms) {
    if (!l || src_ms <= 0 || dst_ms <= 0) return;
    for (int i = 0; i < l->n; i++)
        l->lines[i].time_ms = (int)((long long)l->lines[i].time_ms * dst_ms / src_ms);
    l->offset_ms = (int)((long long)l->offset_ms * dst_ms / src_ms);
    pw_studio_lrc_sort(l);
}

void pw_studio_lrc_crop(pw_studio_lrc *l, int start_ms, int end_ms) {
    if (!l || start_ms < 0) return;
    int w = 0;
    for (int i = 0; i < l->n; i++) {
        int t = l->lines[i].time_ms;
        if (t < start_ms || (end_ms > 0 && t >= end_ms)) {
            free(l->lines[i].text);
            continue;
        }
        l->lines[w].time_ms = t - start_ms;
        l->lines[w].text = l->lines[i].text;
        w++;
    }
    l->n = w;
}

void pw_studio_lrc_shift_to_pos(pw_studio_lrc *l, int time_ms, int pos_ms) {
    pw_studio_lrc_shift(l, -1, pos_ms - time_ms);
    pw_studio_lrc_sort(l);
}

pw_studio_lrc *pw_studio_lrc_load(const char *path, char *err, size_t errsz) {
    set_err(err, errsz, "");
    if (!path || !*path) { set_err(err, errsz, "LRC 路径为空"); return NULL; }
    struct stat st;
    if (stat(path, &st) != 0) { set_err(err, errsz, "无法读取 %s: %s", path, strerror(errno)); return NULL; }
    if (st.st_size > PW_LRC_MAX_BYTES) { set_err(err, errsz, "LRC 超过 512KB 上限"); return NULL; }
    char *buf = read_whole(path, PW_LRC_LOAD_MAX);
    if (!buf) { set_err(err, errsz, "无法读取 %s", path); return NULL; }

    pw_studio_lrc *l = pw_studio_lrc_new();
    if (!l) { free(buf); set_err(err, errsz, "内存不足"); return NULL; }

    char *p = buf;
    if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB &&
        (unsigned char)p[2] == 0xBF) p += 3;   /* 跳过 UTF-8 BOM */

    while (p && *p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = 0;
        size_t len = strlen(p);
        if (len && p[len - 1] == '\r') p[--len] = 0;

        if (len > 0 && p[0] == '[') {
            int times[16], nt = 0;
            const char *q = p;
            const char *text = NULL;
            while (*q == '[') {
                const char *close = strchr(q, ']');
                if (!close) break;
                size_t tn = (size_t)(close - q - 1);
                if (tn < 32) {
                    char tag[32];
                    memcpy(tag, q + 1, tn);
                    tag[tn] = 0;
                    if (strncmp(tag, "offset:", 7) == 0) {
                        l->offset_ms = atoi(tag + 7);
                    } else if (isdigit((unsigned char)tag[0])) {
                        int ms = parse_lrc_time(tag);
                        if (ms >= 0 && nt < 16) times[nt++] = ms;
                    }
                }
                q = close + 1;
                text = q;
            }
            if (nt > 0 && text) {
                for (int i = 0; i < nt; i++) {
                    if (pw_studio_lrc_add(l, times[i], text) < 0) {
                        free(buf); pw_studio_lrc_free(l);
                        set_err(err, errsz, "内存不足");
                        return NULL;
                    }
                }
            }
        }
        p = nl ? nl + 1 : NULL;
    }
    free(buf);
    pw_studio_lrc_sort(l);
    return l;
}

int pw_studio_lrc_save(const pw_studio_lrc *l, const char *path,
                       char *err, size_t errsz) {
    set_err(err, errsz, "");
    if (!l || !path || !*path) { set_err(err, errsz, "参数为空"); return -1; }
    const char *slash = strrchr(path, '/');
    if (slash && slash != path) {
        char *dir = (char *)malloc((size_t)(slash - path) + 1);
        if (!dir) { set_err(err, errsz, "内存不足"); return -1; }
        memcpy(dir, path, (size_t)(slash - path));
        dir[slash - path] = 0;
        int rc = make_dirs(dir);
        if (rc != 0) set_err(err, errsz, "无法创建目录 %s: %s", dir, strerror(errno));
        free(dir);
        if (rc != 0) return -1;
    }

    size_t cap = 8192;
    char *out = (char *)malloc(cap);
    if (!out) { set_err(err, errsz, "内存不足"); return -1; }
    size_t used = 0;
    int written = 0;

    /* 拷贝并稳定排序，不改动调用方的 l */
    pw_studio_lrc *tmp = pw_studio_lrc_new();
    if (!tmp) { free(out); set_err(err, errsz, "内存不足"); return -1; }
    tmp->offset_ms = l->offset_ms;
    for (int i = 0; i < l->n && tmp->n < PW_LRC_MAX_LINES; i++) {
        if (pw_studio_lrc_add(tmp, l->lines[i].time_ms, l->lines[i].text) < 0) break;
    }
    pw_studio_lrc_sort(tmp);

    if (tmp->offset_ms != 0) {
        int n = snprintf(out + used, cap - used, "[offset:%d]\n", tmp->offset_ms);
        used += (size_t)n;
    }
    char tag[24];
    for (int i = 0; i < tmp->n; i++) {
        char *text = s_dup(tmp->lines[i].text ? tmp->lines[i].text : "");
        if (!text) break;
        truncate_utf8(text, PW_LRC_MAX_CHARS);
        /* 去掉文本内部的换行，避免破坏行结构 */
        for (char *q = text; *q; q++) if (*q == '\n' || *q == '\r') *q = ' ';
        format_lrc_time(tmp->lines[i].time_ms, tag, sizeof(tag));
        size_t need = strlen(tag) + strlen(text) + 2;
        if (used + need > PW_LRC_MAX_BYTES) { free(text); break; }
        if (used + need > cap) {
            size_t ncap = cap * 2;
            char *nv = (char *)realloc(out, ncap);
            if (!nv) { free(text); break; }
            out = nv; cap = ncap;
        }
        used += (size_t)snprintf(out + used, cap - used, "%s%s\n", tag, text);
        free(text);
        written++;
    }
    pw_studio_lrc_free(tmp);

    size_t tlen = strlen(path) + 64;
    char *tmp_path = (char *)malloc(tlen);
    if (!tmp_path) { free(out); set_err(err, errsz, "内存不足"); return -1; }
    snprintf(tmp_path, tlen, "%s.pw-studio-lrc-%ld.tmp", path, (long)getpid());
    FILE *f = fopen(tmp_path, "wb");
    if (!f) {
        set_err(err, errsz, "无法写入 %s: %s", tmp_path, strerror(errno));
        free(tmp_path); free(out); return -1;
    }
    bool ok = fwrite(out, 1, used, f) == used && fclose(f) == 0;
    if (!ok) {
        set_err(err, errsz, "写入 %s 失败", tmp_path);
        unlink(tmp_path);
        free(tmp_path); free(out); return -1;
    }
    if (rename(tmp_path, path) != 0) {
        set_err(err, errsz, "无法替换 %s: %s", path, strerror(errno));
        unlink(tmp_path);
        free(tmp_path); free(out); return -1;
    }
    free(tmp_path);
    free(out);
    return written;
}

/* ---------------- 元信息（ID3v2.3，mp3 专用，直接改标签不重编码） ---------------- */

static uint32_t id3_synchsafe(uint32_t v) {
    return ((v >> 21) & 0x7F) << 24 | ((v >> 14) & 0x7F) << 16 |
           ((v >> 7) & 0x7F) << 8 | (v & 0x7F);
}
static uint32_t id3_unsynchsafe(const unsigned char *b) {
    return ((uint32_t)(b[0] & 0x7F) << 21) | ((uint32_t)(b[1] & 0x7F) << 14) |
           ((uint32_t)(b[2] & 0x7F) << 7) | (b[3] & 0x7F);
}

/* 从 UTF-16 / ISO-8859-1 / UTF-8 解码 ID3 文本帧内容为 UTF-8 */
static void id3_text_to_utf8(const unsigned char *p, size_t n, char *out, size_t outsz) {
    out[0] = 0;
    if (n < 1 || outsz < 2) return;
    unsigned char enc = p[0];
    const unsigned char *src = p + 1;
    size_t sn = n - 1;
    size_t k = 0;
    if (enc == 1 || enc == 2) {
        size_t start = 0;
        bool le = true;
        if (sn >= 2 && src[0] == 0xFF && src[1] == 0xFE) { le = true; start = 2; }
        else if (sn >= 2 && src[0] == 0xFE && src[1] == 0xFF) { le = false; start = 2; }
        for (size_t i = start; i + 1 < sn && k + 4 < outsz; i += 2) {
            uint32_t cp = le ? (src[i] | (src[i+1] << 8)) : ((src[i] << 8) | src[i+1]);
            if (cp == 0) break;
            if (cp < 0x80) out[k++] = (char)cp;
            else if (cp < 0x800) {
                out[k++] = (char)(0xC0 | (cp >> 6));
                out[k++] = (char)(0x80 | (cp & 0x3F));
            } else if (cp < 0x10000) {
                out[k++] = (char)(0xE0 | (cp >> 12));
                out[k++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                out[k++] = (char)(0x80 | (cp & 0x3F));
            }
        }
    } else if (enc == 0) {
        for (size_t i = 0; i < sn && k + 2 < outsz; i++) {
            unsigned char c = src[i];
            if (!c) break;
            if (c < 0x80) out[k++] = (char)c;
            else { out[k++] = (char)(0xC0 | (c >> 6)); out[k++] = (char)(0x80 | (c & 0x3F)); }
        }
    } else {
        for (size_t i = 0; i < sn && k + 1 < outsz; i++) {
            if (!src[i]) break;
            out[k++] = (char)src[i];
        }
    }
    out[k] = 0;
    while (k && (out[k-1] == 0 || out[k-1] == ' ' || out[k-1] == '\r' || out[k-1] == '\n')) out[--k] = 0;
}

pw_studio_meta pw_studio_meta_load(const char *path) {
    pw_studio_meta m;
    memset(&m, 0, sizeof(m));
    if (!path || !*path) return m;
    FILE *f = fopen(path, "rb");
    if (!f) return m;
    unsigned char head[256 * 1024];
    size_t n = fread(head, 1, sizeof(head), f);
    fclose(f);
    if (n < 10 || memcmp(head, "ID3", 3) != 0) return m;
    size_t tagsize = id3_unsynchsafe(head + 6);
    if (tagsize > n - 10) tagsize = n - 10;
    int ver = head[3];
    size_t off = 10;
    if (head[5] & 0x10) off += 4;   /* footer */
    while (off + 10 <= 10 + tagsize) {
        const unsigned char *fr = head + off;
        char fid[5] = {0};
        memcpy(fid, fr, 4);
        if (!fid[0]) break;
        size_t fsz = (ver == 2)
            ? (size_t)(fr[7] | (fr[8] << 8) | (fr[9] << 16))
            : (size_t)id3_unsynchsafe(fr + 4);
        if (off + 10 + fsz > 10 + tagsize) break;
        const unsigned char *data = fr + 10;
        char *dst = NULL; size_t dstsz = 0;
        if (!strcmp(fid, "TIT2") || !strcmp(fid, "TT2")) { dst = m.title; dstsz = sizeof(m.title); }
        else if (!strcmp(fid, "TPE1") || !strcmp(fid, "TP1")) { dst = m.artist; dstsz = sizeof(m.artist); }
        else if (!strcmp(fid, "TALB") || !strcmp(fid, "TAL")) { dst = m.album; dstsz = sizeof(m.album); }
        else if (!strcmp(fid, "TCON") || !strcmp(fid, "TCO")) { dst = m.genre; dstsz = sizeof(m.genre); }
        else if (!strcmp(fid, "COMM") || !strcmp(fid, "COM")) {
            /* COMM: enc(1) + lang(3) + desc(NUL 结尾) + text（文本本身不带编码前缀） */
            if (fsz >= 6) {
                const unsigned char *p = data + 4;
                while (p < data + fsz && *p) p++;
                if (p < data + fsz) p++;   /* 跳过 desc 的 NUL */
                size_t cl = (size_t)(data + fsz - p);
                if (cl >= sizeof(m.comment)) cl = sizeof(m.comment) - 1;
                memcpy(m.comment, p, cl);
                m.comment[cl] = 0;
                while (cl && (m.comment[cl-1] == 0 || m.comment[cl-1] == ' ')) m.comment[--cl] = 0;
            }
        }
        if (dst && fsz >= 1) id3_text_to_utf8(data, fsz, dst, dstsz);
        off += 10 + fsz;
    }
    return m;
}

/* 写一个 ID3v2.3 文本帧；返回帧总长 */
static size_t id3_make_text_frame(unsigned char *out, const char *fid, const char *text) {
    size_t len = text ? strlen(text) : 0;
    if (len > 65500) len = 65500;
    size_t fsz = 1 + len;   /* encoding=0x03 (UTF-8) + 文本 */
    memcpy(out, fid, 4);
    uint32_t ss = id3_synchsafe((uint32_t)fsz);
    out[4] = (unsigned char)((ss >> 24) & 0xFF);
    out[5] = (unsigned char)((ss >> 16) & 0xFF);
    out[6] = (unsigned char)((ss >> 8) & 0xFF);
    out[7] = (unsigned char)(ss & 0xFF);
    out[8] = out[9] = 0;    /* status/format flags */
    out[10] = 0x03;         /* UTF-8 */
    if (len) memcpy(out + 11, text, len);
    return 10 + fsz;
}

bool pw_studio_meta_save(const char *path, const pw_studio_meta *meta,
                         char *err, size_t errsz) {
    if (err && errsz) err[0] = 0;
    if (!path || !*path || !meta) {
        if (err && errsz) snprintf(err, errsz, "参数为空");
        return false;
    }
    const char *dot = strrchr(path, '.');
    if (!dot || strcasecmp(dot + 1, "mp3") != 0) {
        if (err && errsz) snprintf(err, errsz, "仅支持为 mp3 写入 ID3 元信息");
        return false;
    }
    /* 保留原 ID3 之后的音频数据（跳过已有 ID3v2 头，保留 ID3v1 尾） */
    FILE *f = fopen(path, "rb");
    if (!f) { if (err && errsz) snprintf(err, errsz, "无法读取 %s", path); return false; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long total = ftell(f);
    if (total < 0) { fclose(f); return false; }
    long audio_start = 0;
    rewind(f);
    unsigned char hdr[10];
    if (fread(hdr, 1, 10, f) == 10 && memcmp(hdr, "ID3", 3) == 0) {
        long skip = (long)id3_unsynchsafe(hdr + 6) + 10;
        if (hdr[5] & 0x10) skip += 4;
        if (skip > 0 && skip < total) {
            audio_start = skip;
            fseek(f, audio_start, SEEK_SET);
        } else audio_start = total;
    }
    long audio_len = total - audio_start;
    if (audio_len <= 0) { fclose(f); if (err && errsz) snprintf(err, errsz, "音频数据为空"); return false; }
    /* 尾部若存在 ID3v1 (128B "TAG")，写回时保留 */
    unsigned char v1[128];
    bool has_v1 = false;
    if (audio_len >= 128) {
        fseek(f, total - 128, SEEK_SET);
        if (fread(v1, 1, 128, f) == 128 && memcmp(v1, "TAG", 3) == 0) {
            has_v1 = true;
            audio_len -= 128;
        }
    }

    /* 拼 ID3v2.3 标签 */
    size_t cap = 4096;
    unsigned char *tag = calloc(1, cap);
    if (!tag) { fclose(f); return false; }
    memcpy(tag, "ID3", 3);
    tag[3] = 3; tag[4] = 0; tag[5] = 0;   /* v2.3，无 flag */
    size_t pos = 10;
    if (meta->title[0])  { if (pos + 11 + strlen(meta->title) > cap) cap += 1024, tag = realloc(tag, cap); pos += id3_make_text_frame(tag + pos, "TIT2", meta->title); }
    if (meta->artist[0]) { if (pos + 11 + strlen(meta->artist) > cap) cap += 1024, tag = realloc(tag, cap); pos += id3_make_text_frame(tag + pos, "TPE1", meta->artist); }
    if (meta->album[0])  { if (pos + 11 + strlen(meta->album) > cap) cap += 1024, tag = realloc(tag, cap); pos += id3_make_text_frame(tag + pos, "TALB", meta->album); }
    if (meta->genre[0])  { if (pos + 11 + strlen(meta->genre) > cap) cap += 1024, tag = realloc(tag, cap); pos += id3_make_text_frame(tag + pos, "TCON", meta->genre); }
    if (meta->comment[0]) {
        size_t cl = strlen(meta->comment);
        if (cl > 65000) cl = 65000;
        size_t fsz = 1 + 3 + 1 + cl;  /* enc + lang("eng") + desc(NUL) + text */
        if (pos + 10 + fsz > cap) { cap += 1024; tag = realloc(tag, cap); }
        memcpy(tag + pos, "COMM", 4);
        uint32_t ss = id3_synchsafe((uint32_t)fsz);
        tag[pos+4] = (unsigned char)((ss >> 24) & 0xFF);
        tag[pos+5] = (unsigned char)((ss >> 16) & 0xFF);
        tag[pos+6] = (unsigned char)((ss >> 8) & 0xFF);
        tag[pos+7] = (unsigned char)(ss & 0xFF);
        tag[pos+8] = tag[pos+9] = 0;
        tag[pos+10] = 0x03;
        memcpy(tag + pos + 11, "eng", 3);
        tag[pos+14] = 0;
        memcpy(tag + pos + 15, meta->comment, cl);
        pos += 10 + fsz;
    }
    uint32_t tss = id3_synchsafe((uint32_t)(pos - 10));
    tag[6] = (unsigned char)((tss >> 24) & 0xFF);
    tag[7] = (unsigned char)((tss >> 16) & 0xFF);
    tag[8] = (unsigned char)((tss >> 8) & 0xFF);
    tag[9] = (unsigned char)(tss & 0xFF);

    /* 写临时文件后 rename 到位，避免中途失败损坏原文件 */
    size_t tlen = strlen(path) + 32;
    char *tmp = malloc(tlen);
    if (!tmp) { free(tag); fclose(f); return false; }
    const char *slash = strrchr(path, '/');
    size_t dirlen = slash ? (size_t)(slash - path) + 1 : 0;
    snprintf(tmp, tlen, "%.*s.pw-meta-%ld.tmp", (int)dirlen, path, (long)getpid());
    FILE *out = fopen(tmp, "wb");
    if (!out) {
        if (err && errsz) snprintf(err, errsz, "无法写入 %s", tmp);
        free(tmp); free(tag); fclose(f); return false;
    }
    bool ok = fwrite(tag, 1, pos, out) == pos;
    free(tag);
    char buf[65536];
    fseek(f, audio_start, SEEK_SET);
    while (ok && audio_len > 0) {
        size_t want = audio_len < (long)sizeof(buf) ? (size_t)audio_len : sizeof(buf);
        size_t got = fread(buf, 1, want, f);
        if (got == 0 || fwrite(buf, 1, got, out) != got) ok = false;
        audio_len -= (long)got;
    }
    if (ok && has_v1) ok = (fwrite(v1, 1, 128, out) == 128);
    fclose(f);
    if (fclose(out) != 0) ok = false;
    if (!ok) {
        if (err && errsz) snprintf(err, errsz, "写入中断");
        unlink(tmp);
    } else if (rename(tmp, path) != 0) {
        if (err && errsz) snprintf(err, errsz, "无法替换原文件: %s", strerror(errno));
        unlink(tmp);
        ok = false;
    }
    free(tmp);
    return ok;
}

/* ---------------- 轻量音频处理（ffmpeg） ---------------- */

pw_studio_fx pw_studio_fx_default(void) {
    pw_studio_fx fx;
    memset(&fx, 0, sizeof(fx));
    return fx;
}

bool pw_studio_fx_is_identity(const pw_studio_fx *fx) {
    if (!fx) return true;
    for (int i = 0; i < PW_STUDIO_EQ_BANDS; i++)
        if (fx->eq_bands[i] != 0.0f) return false;
    return fx->volume_db == 0.0f && fx->fade_in_ms <= 0 && fx->fade_out_ms <= 0 &&
           fx->trim_start_ms <= 0 && fx->trim_end_ms <= 0 &&
           fx->bitrate_kbps == 0 && fx->target_ext[0] == 0;
}

/* 构造 -af 滤镜链。所有数值先做范围钳制再以 %f 格式化，杜绝注入 */
char *pw_studio_fx_filter(const pw_studio_fx *fx, int dur_ms) {
    char filt[1024] = {0};
    size_t used = 0;
#define APPEND(fmt, ...) do { \
    int n_ = snprintf(filt + used, sizeof(filt) - used, fmt, ##__VA_ARGS__); \
    if (n_ > 0 && (size_t)n_ < sizeof(filt) - used) used += (size_t)n_; \
} while (0)

    float vol = fx->volume_db;
    if (vol < -24) vol = -24;
    if (vol > 12) vol = 12;

    for (int i = 0; i < PW_STUDIO_EQ_BANDS; i++) {
        float g = fx->eq_bands[i];
        if (g < -12) g = -12;
        if (g > 12) g = 12;
        if (g != 0.0f) APPEND("equalizer=f=%d:t=q:w=1:g=%.2f,", pw_studio_eq_freqs[i], (double)g);
    }
    if (vol != 0.0f) APPEND("volume=%.2fdB,", (double)vol);

    int fi = fx->fade_in_ms, fo = fx->fade_out_ms;
    if (fi < 0) fi = 0;
    if (fo < 0) fo = 0;
    if (dur_ms > 0) {
        if (fo > dur_ms / 2) fo = dur_ms / 2;
        if (fi > dur_ms / 2) fi = dur_ms / 2;
    }
    if (fi > 0) APPEND("afade=t=in:st=0:d=%.3f,", fi / 1000.0);
    if (fo > 0 && dur_ms > 0) {
        double st = (dur_ms - fo) / 1000.0;
        if (st < 0) st = 0;
        APPEND("afade=t=out:st=%.3f:d=%.3f,", st, fo / 1000.0);
    }
#undef APPEND
    if (used > 0 && filt[used - 1] == ',') filt[--used] = 0;
    return used > 0 ? s_dup(filt) : NULL;
}

static const char *codec_for_ext(const char *ext) {
    if (!ext || !*ext || strcasecmp(ext, "mp3") == 0) return "libmp3lame";
    if (strcasecmp(ext, "m4a") == 0 || strcasecmp(ext, "aac") == 0) return "aac";
    if (strcasecmp(ext, "wav") == 0) return "pcm_s16le";
    if (strcasecmp(ext, "flac") == 0) return "flac";
    if (strcasecmp(ext, "ogg") == 0) return "libvorbis";
    if (strcasecmp(ext, "opus") == 0) return "libopus";
    if (strcasecmp(ext, "wma") == 0) return "wmav2";
    return NULL;
}

static bool run_ffmpeg(char *const args[], char *err, size_t errsz) {
    pid_t pid = fork();
    if (pid < 0) { set_err(err, errsz, "fork 失败: %s", strerror(errno)); return false; }
    if (pid == 0) {
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) { dup2(dn, 0); close(dn); }
        execvp("ffmpeg", args);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) { set_err(err, errsz, "waitpid 失败: %s", strerror(errno)); return false; }
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        set_err(err, errsz, "ffmpeg 退出码 %d",
                WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        return false;
    }
    return true;
}

bool pw_studio_process(const char *src, const char *dst, const pw_studio_fx *fx,
                       char *err, size_t errsz) {
    set_err(err, errsz, "");
    if (!src || !*src || !dst || !*dst) {
        set_err(err, errsz, "源或目标路径为空"); return false;
    }
    if (!fx) fx = &(pw_studio_fx){0};

    const char *dst_ext = NULL;
    if (fx->target_ext[0]) {
        dst_ext = fx->target_ext;
        while (*dst_ext == '.') dst_ext++;
    } else {
        const char *dot = strrchr(dst, '.');
        const char *slash = strrchr(dst, '/');
        dst_ext = (dot && (!slash || dot > slash)) ? dot + 1 : "mp3";
    }
    const char *codec = codec_for_ext(dst_ext);
    if (!codec) { set_err(err, errsz, "不支持的目标格式 .%s", dst_ext); return false; }

    int src_dur = pw_studio_probe_duration_ms(src);
    if (src_dur <= 0) src_dur = fx->trim_end_ms > 0 ? fx->trim_end_ms : 0;
    int start = fx->trim_start_ms < 0 ? 0 : fx->trim_start_ms;
    int end = fx->trim_end_ms;
    if (end > 0 && end <= start) { set_err(err, errsz, "裁切终点必须晚于起点"); return false; }
    int dur = (end > 0 && src_dur > 0) ? (end - start < src_dur - start ? end - start : src_dur - start) : 0;

    char *filter = pw_studio_fx_filter(fx, dur);
    char start_buf[32], dur_buf[32], br_buf[32];
    snprintf(start_buf, sizeof(start_buf), "%.3f", start / 1000.0);
    snprintf(dur_buf, sizeof(dur_buf), "%.3f", dur / 1000.0);

    char *args[40];
    int n = 0;
    args[n++] = (char *)"ffmpeg";
    args[n++] = (char *)"-y";
    args[n++] = (char *)"-nostdin";
    args[n++] = (char *)"-hide_banner";
    args[n++] = (char *)"-loglevel";
    args[n++] = (char *)"error";
    if (start > 0) { args[n++] = (char *)"-ss"; args[n++] = start_buf; }
    args[n++] = (char *)"-i";
    args[n++] = (char *)src;
    if (dur > 0) { args[n++] = (char *)"-t"; args[n++] = dur_buf; }
    args[n++] = (char *)"-vn";
    if (filter) { args[n++] = (char *)"-af"; args[n++] = filter; }
    args[n++] = (char *)"-c:a";
    args[n++] = (char *)codec;
    if (fx->bitrate_kbps > 0 && strcmp(codec, "pcm_s16le") != 0 &&
        strcmp(codec, "flac") != 0) {
        int br = fx->bitrate_kbps;
        if (br < 32) br = 32;
        if (br > 1536) br = 1536;
        snprintf(br_buf, sizeof(br_buf), "%dk", br);
        args[n++] = (char *)"-b:a";
        args[n++] = br_buf;
    }
    args[n++] = (char *)dst;
    args[n] = NULL;

    bool ok = run_ffmpeg(args, err, errsz);
    free(filter);
    if (!ok) unlink(dst);
    return ok;
}

int pw_studio_probe_duration_ms(const char *path) {
    if (!path || !*path) return 0;
    char *args[16] = {
        (char *)"ffprobe", (char *)"-v", (char *)"error",
        (char *)"-show_entries", (char *)"format=duration",
        (char *)"-of", (char *)"default=noprint_wrappers=1:nokey=1",
        (char *)path, NULL
    };
    int pfd[2];
    if (pipe(pfd) != 0) return 0;
    pid_t pid = fork();
    if (pid < 0) { close(pfd[0]); close(pfd[1]); return 0; }
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], 1);
        close(pfd[1]);
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) { dup2(dn, 0); close(dn); }
        execvp("ffprobe", args);
        _exit(127);
    }
    close(pfd[1]);
    char buf[64] = {0};
    size_t got = 0, cap = sizeof(buf) - 1;
    ssize_t r;
    while (got < cap && (r = read(pfd[0], buf + got, cap - got)) > 0) got += (size_t)r;
    close(pfd[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return 0;
    buf[got] = 0;
    double sec = strtod(buf, NULL);
    if (sec <= 0) return 0;
    return (int)(sec * 1000.0 + 0.5);
}

/* ---------------- 导出布局 ---------------- */

/* 清洗文件名组件：去掉路径分隔符、控制字符与 Shell/文件系统敏感字符 */
static char *sanitize_component(const char *s, size_t maxlen) {
    if (!s) return NULL;
    char *out = (char *)calloc(maxlen + 1, 1);
    if (!out) return NULL;
    size_t k = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p && k < maxlen; p++) {
        unsigned char c = *p;
        if (c < 0x20 || c == 0x7F || c == '/' || c == '\\' || c == ':' ||
            c == '*' || c == '?' || c == '"' || c == '<' || c == '>' ||
            c == '|' || c == '&' || c == ';' || c == '$' || c == '`') {
            out[k++] = '_';
        } else {
            out[k++] = (char)c;
        }
    }
    /* 去尾部空格与点（Windows/FAT 设备不友好） */
    while (k && (out[k - 1] == ' ' || out[k - 1] == '.')) out[--k] = 0;
    if (!k) { out[0] = '_'; k = 1; }
    return out;
}

static char *stem_of(const char *path) {
    if (!path) return NULL;
    const char *slash = strrchr(path, '/');
    const char *base = slash ? slash + 1 : path;
    const char *dot = strrchr(base, '.');
    size_t n = dot ? (size_t)(dot - base) : strlen(base);
    char *out = (char *)malloc(n + 1);
    if (out) { memcpy(out, base, n); out[n] = 0; }
    return out;
}

static char *make_title(const char *artist, const char *title) {
    char *a = sanitize_component(artist && *artist ? artist : "未知艺人", 80);
    char *t = sanitize_component(title && *title ? title : "未命名", 120);
    if (!a || !t) { free(a); free(t); return NULL; }
    size_t n = strlen(a) + strlen(t) + 2;
    char *out = (char *)malloc(n);
    if (out) snprintf(out, n, "%s-%s", a, t);
    free(a); free(t);
    return out;
}

static char *export_path_for(const char *root, const char *artist,
                             const char *title, const char *ext,
                             const char *catdir,
                             char *err, size_t errsz) {
    set_err(err, errsz, "");
    if (!root || !*root || !title) {
        set_err(err, errsz, "导出根路径或媒体名称为空"); return NULL;
    }
    char *base = make_title(artist, title);
    if (!base) { set_err(err, errsz, "内存不足"); return NULL; }
    const char *e = ext && *ext ? ext : "mp3";
    while (*e == '.') e++;
    char *safe_ext = sanitize_component(e, 12);
    size_t n = strlen(root) + strlen(base) * 2 + strlen(safe_ext) + strlen(catdir) + 8;
    char *audio = (char *)malloc(n);
    if (!audio || !safe_ext) {
        free(base); free(safe_ext); free(audio);
        set_err(err, errsz, "内存不足"); return NULL;
    }
    snprintf(audio, n, "%s/%s/%s/%s.%s", root, catdir, base, base, safe_ext);
    free(base); free(safe_ext);
    return audio;
}

char *pw_studio_export_path(const char *root, const char *artist,
                            const char *title, const char *ext,
                            pw_studio_dest dest, char *err, size_t errsz) {
    return export_path_for(root, artist, title, ext,
                           dest == PW_STUDIO_DEST_LIBRARY ? "music" : "MUSIC", err, errsz);
}

void pw_studio_export_out_free(pw_studio_export_out *out) {
    if (!out) return;
    free(out->dir); free(out->audio_path); free(out->lrc_path); free(out->title);
    memset(out, 0, sizeof(*out));
}

bool pw_studio_export_as(const char *root, const char *artist, const char *title,
                         const char *src_audio, const char *ext,
                         const pw_studio_fx *fx, const pw_studio_lrc *lyrics,
                         pw_studio_dest dest, char *err, size_t errsz,
                         pw_studio_export_out *out) {
    set_err(err, errsz, "");
    if (out) memset(out, 0, sizeof(*out));
    if (!root || !*root || !src_audio || !*src_audio) {
        set_err(err, errsz, "导出参数为空"); return false;
    }
    struct stat st;
    if (stat(src_audio, &st) != 0 || !S_ISREG(st.st_mode)) {
        set_err(err, errsz, "源音频不存在: %s", src_audio); return false;
    }
    char *src_stem = stem_of(src_audio);
    char *t = (title && *title) ? s_dup(title) : s_dup(src_stem);
    free(src_stem);
    if (!t) { set_err(err, errsz, "内存不足"); return false; }

    const char *use_ext = ext && *ext ? ext : "mp3";
    while (*use_ext == '.') use_ext++;
    char *audio = export_path_for(root, artist, t, use_ext,
                                  dest == PW_STUDIO_DEST_LIBRARY ? "music" : "MUSIC",
                                  err, errsz);
    if (!audio) { free(t); return false; }
    char *slash = strrchr(audio, '/');
    char *dir = slash ? strndup(audio, (size_t)(slash - audio)) : NULL;
    char *base = slash ? strndup(slash + 1, strlen(slash + 1) - strlen(use_ext) - 1) : NULL;
    if (!dir || !base) {
        free(dir); free(base); free(audio); free(t);
        set_err(err, errsz, "内存不足"); return false;
    }
    if (make_dirs(dir) != 0) {
        set_err(err, errsz, "无法创建 %s: %s", dir, strerror(errno));
        free(dir); free(base); free(audio); free(t);
        return false;
    }

    bool need_fx = fx && !pw_studio_fx_is_identity(fx);
    bool ok;
    if (need_fx) {
        pw_studio_fx f = *fx;
        snprintf(f.target_ext, sizeof(f.target_ext), "%s", use_ext);
        ok = pw_studio_process(src_audio, audio, &f, err, errsz);
    } else {
        /* 无效果：按目标扩展名复制（格式不同则走轻量转码，不附加任何滤镜） */
        const char *src_dot = strrchr(src_audio, '.');
        const char *src_ext = src_dot ? src_dot + 1 : "";
        if (strcasecmp(src_ext, use_ext) == 0) {
            ok = copy_file_atomic(src_audio, audio, err, errsz);
        } else {
            pw_studio_fx plain = pw_studio_fx_default();
            snprintf(plain.target_ext, sizeof(plain.target_ext), "%s", use_ext);
            ok = pw_studio_process(src_audio, audio, &plain, err, errsz);
        }
    }

    char *lrc_path = NULL;
    if (ok && lyrics && lyrics->n > 0) {
        size_t n = strlen(dir) + strlen(base) + 6;
        lrc_path = (char *)malloc(n);
        if (lrc_path) {
            snprintf(lrc_path, n, "%s/%s.lrc", dir, base);
            if (pw_studio_lrc_save(lyrics, lrc_path, err, errsz) < 0) {
                free(lrc_path); lrc_path = NULL; ok = false;
            }
        } else {
            ok = false;
            set_err(err, errsz, "内存不足");
        }
    }

    if (out && ok) {
        out->dir = dir; dir = NULL;
        out->audio_path = audio; audio = NULL;
        out->lrc_path = lrc_path; lrc_path = NULL;
        out->title = s_dup(base);
    }
    free(dir); free(base); free(audio); free(lrc_path); free(t);
    return ok;
}

bool pw_studio_export(const char *root, const char *artist, const char *title,
                      const char *src_audio, const pw_studio_fx *fx,
                      const pw_studio_lrc *lyrics,
                      pw_studio_dest dest, char *err, size_t errsz,
                      pw_studio_export_out *out) {
    const char *src_dot = src_audio ? strrchr(src_audio, '.') : NULL;
    const char *ext = fx && fx->target_ext[0] ? fx->target_ext :
                      (src_dot ? src_dot + 1 : "mp3");
    return pw_studio_export_as(root, artist, title, src_audio, ext, fx, lyrics,
                               dest, err, errsz, out);
}
