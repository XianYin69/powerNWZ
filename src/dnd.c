#include "dnd.h"
#include "transcode.h"
#include "modeldb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/stat.h>
#include <libgen.h>

static char *xstrdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static void set_err(char *err, size_t errsz, const char *msg) {
    if (err && errsz) snprintf(err, errsz, "%s", msg ? msg : "");
}

/* URI 解码：%XX 与 + 的处理（+ 保留，URI list 里 + 不是空格） */
static char *uri_decode(const char *s) {
    size_t n = strlen(s);
    char *out = malloc(n + 1);
    if (!out) return NULL;
    size_t j = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '%' && i + 2 < n && isxdigit((unsigned char)s[i+1]) && isxdigit((unsigned char)s[i+2])) {
            char hex[3] = { s[i+1], s[i+2], 0 };
            out[j++] = (char)strtol(hex, NULL, 16);
            i += 2;
        } else {
            out[j++] = s[i];
        }
    }
    out[j] = 0;
    return out;
}

pw_pathlist *pw_pathlist_parse_uri_list(const char *text) {
    if (!text) return NULL;
    pw_pathlist *l = calloc(1, sizeof(*l));
    if (!l) return NULL;
    int cap = 8;
    l->paths = calloc((size_t)cap, sizeof(char*));
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        while (len && (p[len-1] == '\r' || p[len-1] == ' ')) len--;
        if (len > 7 && strncmp(p, "file://", 7) == 0) {
            char *raw = malloc(len - 6);
            if (raw) {
                memcpy(raw, p + 7, len - 7);
                raw[len - 7] = 0;
                char *path = uri_decode(raw);
                free(raw);
                /* file:///path -> /path（去掉多余的 host 部分空串） */
                if (path && path[0] == '/') {
                    if (l->n == cap) {
                        cap *= 2;
                        char **np = realloc(l->paths, (size_t)cap * sizeof(char*));
                        if (!np) { free(path); break; }
                        l->paths = np;
                    }
                    l->paths[l->n++] = path;
                } else free(path);
            }
        } else if (len && p[0] == '/') {
            /* 也接受裸路径 */
            if (l->n == cap) {
                cap *= 2;
                char **np = realloc(l->paths, (size_t)cap * sizeof(char*));
                if (!np) break;
                l->paths = np;
            }
            l->paths[l->n] = malloc(len + 1);
            if (!l->paths[l->n]) break;
            memcpy(l->paths[l->n], p, len);
            l->paths[l->n][len] = 0;
            l->n++;
        }
        p = nl ? nl + 1 : p + len;
        if (!nl) break;
    }
    return l;
}

void pw_pathlist_free(pw_pathlist *l) {
    if (!l) return;
    for (int i = 0; i < l->n; i++) free(l->paths[i]);
    free(l->paths);
    free(l);
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static void strip_ext(const char *name, char *out, size_t outsz) {
    const char *dot = strrchr(name, '.');
    size_t n = dot && dot != name ? (size_t)(dot - name) : strlen(name);
    if (n >= outsz) n = outsz - 1;
    memcpy(out, name, n);
    out[n] = 0;
}

static void ensure_dir(const char *path) {
    struct stat st;
    if (stat(path, &st) == 0) return;
    mkdir(path, 0755);
}

static bool copy_file(const char *src, const char *dst, char *err, size_t errsz) {
    FILE *in = fopen(src, "rb");
    if (!in) { set_err(err, errsz, "无法打开源文件"); return false; }
    char tmp[2048];
    snprintf(tmp, sizeof(tmp), "%s.part", dst);
    FILE *out = fopen(tmp, "wb");
    if (!out) { fclose(in); set_err(err, errsz, "无法写入目标（权限或空间不足）"); return false; }
    char buf[65536];
    size_t r;
    bool ok = true;
    while ((r = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, r, out) != r) { ok = false; break; }
    }
    if (ferror(in)) ok = false;
    fclose(in);
    if (fclose(out) != 0) ok = false;
    if (!ok) { unlink(tmp); set_err(err, errsz, "复制中断（可能空间不足）"); return false; }
    if (rename(tmp, dst) != 0) { unlink(tmp); set_err(err, errsz, "落盘重命名失败"); return false; }
    return true;
}

static bool file_exists(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static bool is_audio_ext(const char *name) {
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    dot++;
    return !strcasecmp(dot, "mp3") || !strcasecmp(dot, "m4a") || !strcasecmp(dot, "wav") ||
           !strcasecmp(dot, "wma") || !strcasecmp(dot, "aac") || !strcasecmp(dot, "flac") ||
           !strcasecmp(dot, "ogg") || !strcasecmp(dot, "m4b");
}

static bool is_video_ext(const char *name) {
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    dot++;
    return !strcasecmp(dot, "mp4") || !strcasecmp(dot, "m4v") || !strcasecmp(dot, "3gp") ||
           !strcasecmp(dot, "wmv") || !strcasecmp(dot, "mkv") || !strcasecmp(dot, "avi") ||
           !strcasecmp(dot, "mov") || !strcasecmp(dot, "webm") || !strcasecmp(dot, "flv");
}

static bool is_lyric_ext(const char *name) {
    const char *dot = strrchr(name, '.');
    return dot && !strcasecmp(dot + 1, "lrc");
}

char *pw_import_path(const char *root, const char *source, bool auto_transcode,
                     const pw_model_caps *caps,
                     char *err, size_t errsz) {
    set_err(err, errsz, "");
    if (!root || !source) { set_err(err, errsz, "参数为空"); return NULL; }
    struct stat st;
    if (stat(source, &st) != 0) { set_err(err, errsz, "源文件不存在"); return NULL; }
    if (!S_ISREG(st.st_mode)) { set_err(err, errsz, "只支持导入普通文件"); return NULL; }

    const char *name = base_name(source);
    pw_media_kind kind = pw_media_guess_kind(source);

    char catdir[2100];
    const char *catname = kind == PW_MEDIA_VIDEO ? "VIDEO" :
                          kind == PW_MEDIA_PODCAST ? "PODCASTS" : "MUSIC";
    snprintf(catdir, sizeof(catdir), "%s/%s", root, catname);
    ensure_dir(catdir);

    char title[512];
    strip_ext(name, title, sizeof(title));

    char dest_dir[2560];
    char dest_file[3072];
    char dest[3584];

    if (kind == PW_MEDIA_PODCAST) {
        /* 播客例外：不建专属文件夹，沿用原父目录名 */
        char src_copy[2048];
        snprintf(src_copy, sizeof(src_copy), "%s", source);
        char *parent = dirname(src_copy);
        const char *pname = parent ? base_name(parent) : "杂项";
        if (!pname || !*pname) pname = "杂项";
        snprintf(dest_dir, sizeof(dest_dir), "%s/%s", catdir, pname);
        ensure_dir(dest_dir);
        snprintf(dest_file, sizeof(dest_file), "%s", name);
        snprintf(dest, sizeof(dest), "%s/%s", dest_dir, dest_file);
    } else if (is_lyric_ext(name)) {
        /* 歌词：与同名媒体同目录（先落在 MUSIC 下同名目录，若无则放根） */
        snprintf(dest_dir, sizeof(dest_dir), "%s/%s", catdir, title);
        if (access(dest_dir, F_OK) != 0) {
            /* 没有对应曲目目录，放到 MUSIC 根 */
            snprintf(dest_dir, sizeof(dest_dir), "%s", catdir);
        }
        snprintf(dest_file, sizeof(dest_file), "%s", name);
        snprintf(dest, sizeof(dest), "%s/%s", dest_dir, dest_file);
    } else {
        /* 音乐/视频：一个文件夹一个专属媒体文件 */
        snprintf(dest_dir, sizeof(dest_dir), "%s/%s", catdir, title);
        ensure_dir(dest_dir);
        snprintf(dest_file, sizeof(dest_file), "%s", name);
        snprintf(dest, sizeof(dest), "%s/%s", dest_dir, dest_file);
    }

    if (file_exists(dest)) return xstrdup(dest);

    /* 格式不兼容且开启自动转码时才转码（兼容范围按型号能力库判定） */
    if (auto_transcode && (is_audio_ext(name) || is_video_ext(name)) &&
        !pw_media_is_compatible_caps(caps, source, kind)) {
        char tdir[2560];
        snprintf(tdir, sizeof(tdir), "%s", dest_dir);
        ensure_dir(tdir);
        char converted[3072];
        const char *ext = pw_transcode_target_ext_caps(caps, kind);
        char stem[2600];
        strip_ext(dest, stem, sizeof(stem));
        snprintf(converted, sizeof(converted), "%s.%s", stem, ext);
        if (pw_transcode(source, converted, kind, err, errsz)) {
            return xstrdup(converted);
        }
        return NULL;
    }

    if (!copy_file(source, dest, err, errsz)) return NULL;
    return xstrdup(dest);
}

pw_import_result pw_import_many(const char *root, const char *const *paths, int n,
                                bool auto_transcode, const pw_model_caps *caps) {
    pw_import_result r = {0};
    for (int i = 0; i < n; i++) {
        char err[256] = {0};
        char *dst = pw_import_path(root, paths[i], auto_transcode, caps, err, sizeof(err));
        if (dst) { r.ok++; free(dst); }
        else { r.failed++; snprintf(r.last_err, sizeof(r.last_err), "%s", err); }
    }
    return r;
}

char *pw_export_path(const char *root, const char *device_path, const char *dest_dir,
                     char *err, size_t errsz) {
    set_err(err, errsz, "");
    if (!device_path || !dest_dir) { set_err(err, errsz, "参数为空"); return NULL; }
    const char *name = base_name(device_path);
    char rel[2048];
    /* 相对设备根的路径 */
    size_t rl = root ? strlen(root) : 0;
    if (rl && strncmp(device_path, root, rl) == 0) {
        const char *p = device_path + rl;
        while (*p == '/') p++;
        snprintf(rel, sizeof(rel), "%s", p);
    } else {
        snprintf(rel, sizeof(rel), "%s", name);
    }
    char dest[3584];
    snprintf(dest, sizeof(dest), "%s/%s", dest_dir, rel);
    /* 建父目录 */
    char tmp[3584];
    snprintf(tmp, sizeof(tmp), "%s", dest);
    char *parent = dirname(tmp);
    if (parent) {
        /* 逐级创建 */
        char buf[3584];
        snprintf(buf, sizeof(buf), "%s", parent);
        for (char *q = buf + 1; *q; q++) {
            if (*q == '/') { *q = 0; mkdir(buf, 0755); *q = '/'; }
        }
        mkdir(buf, 0755);
    }
    if (!copy_file(device_path, dest, err, errsz)) return NULL;
    return xstrdup(dest);
}
