#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "sync.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>
#include <utime.h>

/* ---------------- 小工具 ---------------- */

static char *xstrdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static void set_err(char *err, size_t errsz, const char *fmt, ...) {
    if (!err || errsz == 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errsz, fmt, ap);
    va_end(ap);
}

/* 递归建目录（类似 mkdir -p），失败返回 -1。 */
static int make_dirs(const char *path) {
    if (!path || !*path) return 0;
    char *tmp = xstrdup(path);
    if (!tmp) return -1;
    size_t n = strlen(tmp);
    while (n > 1 && tmp[n - 1] == '/') tmp[--n] = 0;
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                free(tmp);
                return -1;
            }
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        free(tmp);
        return -1;
    }
    free(tmp);
    return 0;
}

static int make_parent_dirs(const char *file) {
    const char *slash = strrchr(file, '/');
    if (!slash || slash == file) return 0;
    size_t n = (size_t)(slash - file);
    char *dir = (char *)malloc(n + 1);
    if (!dir) return -1;
    memcpy(dir, file, n);
    dir[n] = 0;
    int rc = make_dirs(dir);
    free(dir);
    return rc;
}

static char *join_path(const char *dir, const char *name) {
    size_t dn = strlen(dir), nn = strlen(name);
    int need_slash = (dn == 0 || dir[dn - 1] != '/');
    char *out = (char *)malloc(dn + (size_t)need_slash + nn + 1);
    if (!out) return NULL;
    memcpy(out, dir, dn);
    size_t pos = dn;
    if (need_slash) out[pos++] = '/';
    memcpy(out + pos, name, nn + 1);
    return out;
}

/* ---------------- 配置持久化 ---------------- */

static const char *config_path(void) {
    static char path[4096];
    const char *home = getenv("HOME");
    if (!home || !*home) home = ".";
    snprintf(path, sizeof(path), "%s/.config/powerwalkman/sync.json", home);
    return path;
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0 || sz > 16 * 1024 * 1024) { fclose(f); return NULL; }
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[got] = 0;
    return buf;
}

static char *json_get_string(const char *key, const char *json) {
    if (!json) return NULL;
    const char *p = strstr(json, key);
    if (!p) return NULL;
    const char *c = strchr(p, ':');
    if (!c) return NULL;
    c++;
    while (*c == ' ' || *c == '\t' || *c == '\r' || *c == '\n') c++;
    if (*c != '"') return NULL;
    c++;
    char *out = (char *)malloc(strlen(c) + 1);
    if (!out) return NULL;
    size_t n = 0;
    while (*c && *c != '"') {
        if (*c == '\\' && c[1]) {
            c++;
            switch (*c) {
                case 'n': out[n++] = '\n'; break;
                case 'r': out[n++] = '\r'; break;
                case 't': out[n++] = '\t'; break;
                case 'b': out[n++] = '\b'; break;
                case 'f': out[n++] = '\f'; break;
                case 'u': /* 简化：跳过 \uXXXX */
                    if (c[1] && c[2] && c[3] && c[4]) c += 4;
                    else out[n++] = '?';
                    break;
                default: out[n++] = *c; break;
            }
            c++;
        } else {
            out[n++] = *c++;
        }
    }
    out[n] = 0;
    return out;
}

static bool json_get_bool(const char *key, const char *json, bool fallback) {
    if (!json) return fallback;
    const char *p = strstr(json, key);
    if (!p) return fallback;
    const char *c = strchr(p, ':');
    if (!c) return fallback;
    c++;
    while (*c == ' ' || *c == '\t' || *c == '\r' || *c == '\n') c++;
    if (strncmp(c, "true", 4) == 0) return true;
    if (strncmp(c, "false", 5) == 0) return false;
    return fallback;
}

static void json_write_string(FILE *f, const char *s) {
    fputc('"', f);
    for (; s && *s; s++) {
        unsigned char ch = (unsigned char)*s;
        switch (ch) {
            case '"':  fputs("\\\"", f); break;
            case '\\': fputs("\\\\", f); break;
            case '\n': fputs("\\n", f); break;
            case '\r': fputs("\\r", f); break;
            case '\t': fputs("\\t", f); break;
            case '\b': fputs("\\b", f); break;
            case '\f': fputs("\\f", f); break;
            default:
                if (ch < 0x20) fprintf(f, "\\u%04x", ch);
                else fputc(ch, f);
        }
    }
    fputc('"', f);
}

static bool g_loaded = false;
static bool g_enabled = false;
static char *g_library = NULL;

static void load_config(void) {
    if (g_loaded) return;
    g_loaded = true;
    g_enabled = false;
    g_library = xstrdup("");
    char *data = read_file(config_path());
    if (!data) return;
    g_enabled = json_get_bool("\"enabled\"", data, false);
    char *lib = json_get_string("\"library\"", data);
    if (lib) {
        free(g_library);
        g_library = lib;
    }
    free(data);
}

static void save_config(void) {
    const char *path = config_path();
    if (make_parent_dirs(path) != 0) return;
    size_t len = strlen(path) + 16;
    char *tmp = (char *)malloc(len);
    if (!tmp) return;
    snprintf(tmp, len, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) { free(tmp); return; }
    fprintf(f, "{\n  \"enabled\": %s,\n  \"library\": ",
            g_enabled ? "true" : "false");
    json_write_string(f, g_library ? g_library : "");
    fputs("\n}\n", f);
    fclose(f);
    if (rename(tmp, path) != 0) unlink(tmp);
    free(tmp);
}

bool pw_sync_enabled(void) {
    load_config();
    return g_enabled;
}

void pw_sync_set_enabled(bool enabled) {
    load_config();
    g_enabled = enabled;
    save_config();
}

const char *pw_sync_library(void) {
    load_config();
    return g_library ? g_library : "";
}

void pw_sync_set_library(const char *path) {
    load_config();
    char *next = xstrdup(path && *path ? path : "");
    if (!next) return;
    free(g_library);
    g_library = next;
    save_config();
}

/* ---------------- 目录扫描与增量同步 ---------------- */

typedef struct {
    char *name;
    off_t size;
    time_t mtime;
} sync_entry;

typedef struct {
    sync_entry *v;
    size_t n, cap;
} sync_list;

static void list_free(sync_list *l) {
    for (size_t i = 0; i < l->n; i++) free(l->v[i].name);
    free(l->v);
    l->v = NULL;
    l->n = l->cap = 0;
}

static int list_add(sync_list *l, const char *name, off_t size, time_t mtime) {
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2 : 16;
        sync_entry *nv = (sync_entry *)realloc(l->v, nc * sizeof(*nv));
        if (!nv) return -1;
        l->v = nv;
        l->cap = nc;
    }
    char *copy = xstrdup(name);
    if (!copy) return -1;
    l->v[l->n].name = copy;
    l->v[l->n].size = size;
    l->v[l->n].mtime = mtime;
    l->n++;
    return 0;
}

static const sync_entry *list_find(const sync_list *l, const char *name) {
    for (size_t i = 0; i < l->n; i++)
        if (strcmp(l->v[i].name, name) == 0) return &l->v[i];
    return NULL;
}

static int scan_dir(const char *dir, sync_list *out, char *err, size_t errsz) {
    DIR *d = opendir(dir);
    if (!d) {
        set_err(err, errsz, "无法打开目录 %s: %s", dir, strerror(errno));
        return -1;
    }
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        const char *name = e->d_name;
        if (name[0] == '.') continue;              /* 隐藏文件及 . .. */
        char *full = join_path(dir, name);
        if (!full) continue;
        struct stat st;
        if (stat(full, &st) == 0 && S_ISREG(st.st_mode)) {
            if (list_add(out, name, (off_t)st.st_size, st.st_mtime) != 0) {
                free(full);
                closedir(d);
                set_err(err, errsz, "内存不足，无法扫描 %s", dir);
                return -1;
            }
        }
        free(full);
    }
    closedir(d);
    return 0;
}

static unsigned long tmp_counter = 0;

/* 复制到临时文件后 rename 到位，避免半截文件；保留源文件 mtime。 */
static int copy_file(const char *src_dir, const char *dst_dir, const char *name,
                     char *err, size_t errsz) {
    char *src = join_path(src_dir, name);
    char *dst = join_path(dst_dir, name);
    if (!src || !dst) {
        free(src); free(dst);
        set_err(err, errsz, "内存不足");
        return -1;
    }
    size_t cap = strlen(dst) + 64;
    char *tmp = (char *)malloc(cap);
    if (!tmp) {
        free(src); free(dst);
        set_err(err, errsz, "内存不足");
        return -1;
    }
    snprintf(tmp, cap, "%s/.pw-sync-tmp-%ld-%lu", dst_dir,
             (long)getpid(), ++tmp_counter);

    int rc = -1;
    FILE *in = fopen(src, "rb");
    if (!in) {
        set_err(err, errsz, "无法读取 %s: %s", src, strerror(errno));
        goto done;
    }
    FILE *out = fopen(tmp, "wb");
    if (!out) {
        set_err(err, errsz, "无法写入 %s: %s", tmp, strerror(errno));
        fclose(in);
        goto done;
    }
    char buf[65536];
    size_t got;
    while ((got = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, got, out) != got) {
            set_err(err, errsz, "写入 %s 失败", tmp);
            fclose(in); fclose(out);
            goto done;
        }
    }
    if (ferror(in)) {
        set_err(err, errsz, "读取 %s 失败", src);
        fclose(in); fclose(out);
        goto done;
    }
    fclose(in);
    fclose(out);

    struct stat st;
    if (stat(src, &st) == 0) {
        struct utimbuf tb;
        tb.actime = st.st_mtime;
        tb.modtime = st.st_mtime;
        utime(tmp, &tb);
    }
    if (rename(tmp, dst) != 0) {
        set_err(err, errsz, "无法替换 %s: %s", dst, strerror(errno));
        unlink(tmp);
        goto done;
    }
    rc = 0;

done:
    free(src); free(dst); free(tmp);
    return rc;
}

static int entry_differs(const sync_entry *a, const sync_entry *b) {
    return a->size != b->size || a->mtime != b->mtime;
}

/* mtime 较新者胜；mtime 相同则大小较大者胜。 */
static bool entry_is_newer(const sync_entry *a, const sync_entry *b) {
    if (a->mtime != b->mtime) return a->mtime > b->mtime;
    return a->size > b->size;
}

int pw_sync_run(const char *local, const char *remote, char *err, size_t errsz) {
    if (err && errsz) err[0] = 0;
    if (!local || !*local || !remote || !*remote) {
        set_err(err, errsz, "同步目录不能为空");
        return -1;
    }
    if (make_dirs(local) != 0 || make_dirs(remote) != 0) {
        set_err(err, errsz, "无法创建同步目录");
        return -1;
    }

    sync_list a = {0}, b = {0};
    int rc = -1;
    if (scan_dir(local, &a, err, errsz) != 0) goto out;
    if (scan_dir(remote, &b, err, errsz) != 0) goto out;

    /* 一侧缺失 -> 复制到对侧 */
    for (size_t i = 0; i < a.n; i++) {
        if (!list_find(&b, a.v[i].name)) {
            if (copy_file(local, remote, a.v[i].name, err, errsz) != 0) goto out;
        }
    }
    for (size_t i = 0; i < b.n; i++) {
        if (!list_find(&a, b.v[i].name)) {
            if (copy_file(remote, local, b.v[i].name, err, errsz) != 0) goto out;
        }
    }
    /* 两侧都有但不一致 -> 保留较新的一份 */
    for (size_t i = 0; i < a.n; i++) {
        const sync_entry *other = list_find(&b, a.v[i].name);
        if (other && entry_differs(&a.v[i], other)) {
            if (entry_is_newer(&a.v[i], other)) {
                if (copy_file(local, remote, a.v[i].name, err, errsz) != 0) goto out;
            } else {
                if (copy_file(remote, local, a.v[i].name, err, errsz) != 0) goto out;
            }
        }
    }
    rc = 0;

out:
    list_free(&a);
    list_free(&b);
    return rc;
}
