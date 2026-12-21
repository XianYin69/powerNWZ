#include "pw.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <sys/stat.h>
#include <errno.h>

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
