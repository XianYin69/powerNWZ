#include "pw.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <ctype.h>

/* ---------------- ID3v1/v2 解析 ---------------- */
static char *id3_decode(const char *buf, size_t len, int enc) {
    if (len == 0) return pw_strdup("");
    char *out;
    if (enc == 0) { /* ISO-8859-1 -> UTF-8 */
        out = malloc(len * 2 + 1);
        size_t j = 0;
        for (size_t i = 0; i < len; i++) {
            unsigned char c = (unsigned char)buf[i];
            if (c < 0x80) out[j++] = (char)c;
            else { out[j++] = (char)(0xC0 | (c >> 6)); out[j++] = (char)(0x80 | (c & 0x3F)); }
        }
        out[j] = 0;
        return out;
    } else if (enc == 1 || enc == 2) { /* UTF-16 with BOM */
        const unsigned char *p = (const unsigned char *)buf;
        size_t start = 0;
        bool le = true;
        if (len >= 2 && p[0] == 0xFF && p[1] == 0xFE) { le = true; start = 2; }
        else if (len >= 2 && p[0] == 0xFE && p[1] == 0xFF) { le = false; start = 2; }
        out = malloc(len * 3 + 1);
        size_t j = 0;
        for (size_t i = start; i + 1 < len; i += 2) {
            uint32_t cp = le ? (p[i] | (p[i+1] << 8)) : ((p[i] << 8) | p[i+1]);
            if (cp == 0) break;
            if (cp < 0x80) out[j++] = (char)cp;
            else if (cp < 0x800) { out[j++] = (char)(0xC0 | (cp >> 6)); out[j++] = (char)(0x80 | (cp & 0x3F)); }
            else if (cp < 0x10000) {
                out[j++] = (char)(0xE0 | (cp >> 12));
                out[j++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                out[j++] = (char)(0x80 | (cp & 0x3F));
            } else {
                out[j++] = (char)(0xF0 | (cp >> 18));
                out[j++] = (char)(0x80 | ((cp >> 12) & 0x3F));
                out[j++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                out[j++] = (char)(0x80 | (cp & 0x3F));
            }
        }
        out[j] = 0;
        return out;
    } else { /* UTF-8 */
        out = malloc(len + 1);
        memcpy(out, buf, len);
        out[len] = 0;
        return out;
    }
}

static int syncsafe(const unsigned char *b) {
    return ((b[0] & 0x7F) << 21) | ((b[1] & 0x7F) << 14) | ((b[2] & 0x7F) << 7) | (b[3] & 0x7F);
}

static void parse_id3v2(const unsigned char *buf, size_t len, pw_track *t) {
    if (len < 10 || memcmp(buf, "ID3", 3) != 0) return;
    int ver = buf[3];
    size_t tagsize = (size_t)syncsafe(buf + 6);
    if (tagsize > len - 10) tagsize = len - 10;
    size_t off = 10;
    if (buf[5] & 0x10) off += 4; /* footer in v2.4 */
    while (off + 10 <= 10 + tagsize && off + 10 <= len) {
        const unsigned char *f = buf + off;
        char fid[5] = {0};
        memcpy(fid, f, 4);
        if (fid[0] == 0) break;
        size_t fsz;
        if (ver == 2) fsz = (f[7] | (f[8] << 8) | (f[9] << 16));
        else fsz = syncsafe(f + 4);
        if (fsz == 0 || off + 10 + fsz > len) break;
        const unsigned char *data = f + 10;
        size_t dlen = fsz;
        if (strcmp(fid, "TIT2") == 0 || strcmp(fid, "TT2") == 0)
            t->title = id3_decode((const char*)data + 1, dlen - 1, data[0]);
        else if (strcmp(fid, "TPE1") == 0 || strcmp(fid, "TP1") == 0)
            t->artist = id3_decode((const char*)data + 1, dlen - 1, data[0]);
        else if (strcmp(fid, "TALB") == 0 || strcmp(fid, "TAL") == 0)
            t->album = id3_decode((const char*)data + 1, dlen - 1, data[0]);
        else if (strcmp(fid, "TCON") == 0 || strcmp(fid, "TCO") == 0)
            t->genre = id3_decode((const char*)data + 1, dlen - 1, data[0]);
        else if (strcmp(fid, "TLEN") == 0) {
            char *v = id3_decode((const char*)data + 1, dlen - 1, data[0]);
            t->duration_ms = atoi(v); free(v);
        }
        off += 10 + fsz;
    }
}

static void parse_id3v1(const unsigned char *tail, pw_track *t) {
    if (memcmp(tail, "TAG", 3) != 0) return;
    if (!t->title)  t->title  = id3_decode((const char*)tail+3,  30, 0);
    if (!t->artist) t->artist = id3_decode((const char*)tail+33, 30, 0);
    if (!t->album)  t->album  = id3_decode((const char*)tail+63, 30, 0);
    if (!t->genre && tail[126] < 192) {
        /* 简化：genre 编号存为十进制字符串 */
        char g[16]; snprintf(g, sizeof(g), "%d", tail[126]);
        t->genre = pw_strdup(g);
    }
}

static pw_track *track_new(const char *path) {
    pw_track *t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->path = pw_strdup(path);
    t->filename = pw_basename(path);
    t->title = pw_strip_ext(t->filename);
    t->artist = pw_strdup("");
    t->album = pw_strdup("");
    t->genre = pw_strdup("");
    /* 同名 lrc */
    char *dot = strrchr(t->path, '.');
    if (dot) {
        size_t n = (size_t)(dot - t->path);
        char *lrc = malloc(n + 5);
        memcpy(lrc, t->path, n);
        memcpy(lrc + n, ".lrc", 5);
        if (access(lrc, F_OK) == 0) t->lrc_path = lrc; else free(lrc);
    }
    /* 读 ID3：文本帧都在标签开头，16KB 足够且避免整块大标签拖慢 USB 扫描 */
    FILE *f = fopen(path, "rb");
    if (f) {
        unsigned char head[16 * 1024];
        size_t n = fread(head, 1, sizeof(head), f);
        parse_id3v2(head, n, t);
        unsigned char tail[128];
        if (fseek(f, -128, SEEK_END) == 0 && fread(tail, 1, 128, f) == 128) parse_id3v1(tail, t);
        fclose(f);
    }
    /* 清理 ID3 字符串首尾空白与 NUL 填充 */
    char **strs[] = { &t->title, &t->artist, &t->album, &t->genre };
    for (size_t i = 0; i < sizeof(strs)/sizeof(strs[0]); i++) {
        char *s = *strs[i];
        if (!s) continue;
        size_t n = strlen(s);
        while (n && (s[n-1] == 0 || isspace((unsigned char)s[n-1]))) s[--n] = 0;
        if (!n) { free(s); *strs[i] = pw_strdup(""); }
    }
    return t;
}

static void track_free(pw_track *t) {
    if (!t) return;
    free(t->path); free(t->filename); free(t->title);
    free(t->artist); free(t->album); free(t->genre); free(t->lrc_path);
    pw_track_cover_free(t);   /* 列表缩略图缓存 */
    free(t);
}

/* ---------------- 歌词 ---------------- */
pw_lyrics *pw_lyrics_load(const char *path) {
    if (!path) return NULL;
    size_t len = 0;
    char *buf = pw_read_file(path, &len);
    if (!buf) return NULL;
    pw_lyrics *l = calloc(1, sizeof(*l));
    int cap = 32;
    l->lines = calloc((size_t)cap, sizeof(pw_lyric_line));
    char *line = buf;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        /* 去掉 CR */
        size_t ll = strlen(line);
        if (ll && line[ll-1] == '\r') line[ll-1] = 0;
        if (line[0] == '[') {
            /* 可能有多个时间标签 [00:12.00][00:20.00]text */
            const char *p = line;
            int times[8], nt = 0;
            const char *txt = NULL;
            while (*p == '[') {
                const char *close = strchr(p, ']');
                if (!close) break;
                char tag[32];
                size_t tn = (size_t)(close - p - 1);
                if (tn >= sizeof(tag)) tn = sizeof(tag)-1;
                memcpy(tag, p+1, tn); tag[tn] = 0;
                if (tn >= 8 && isdigit((unsigned char)tag[0])) {
                    int ms = pw_parse_lrc_time(tag);
                    if (ms >= 0 && nt < 8) times[nt++] = ms;
                    else if (strncmp(tag, "offset:", 7) == 0) l->offset_ms = atoi(tag+7);
                }
                p = close + 1;
                txt = p;
            }
            if (txt && nt > 0) {
                for (int i = 0; i < nt; i++) {
                    if (l->n >= cap) {
                        cap *= 2;
                        l->lines = realloc(l->lines, (size_t)cap * sizeof(pw_lyric_line));
                    }
                    l->lines[l->n].time_ms = times[i];
                    l->lines[l->n].text = pw_strdup(txt);
                    l->n++;
                }
            }
        }
        line = nl ? nl + 1 : NULL;
    }
    free(buf);
    /* 排序 */
    for (int i = 0; i < l->n; i++)
        for (int j = i+1; j < l->n; j++)
            if (l->lines[j].time_ms < l->lines[i].time_ms) {
                pw_lyric_line tmp = l->lines[i]; l->lines[i] = l->lines[j]; l->lines[j] = tmp;
            }
    return l;
}

void pw_lyrics_free(pw_lyrics *l) {
    if (!l) return;
    for (int i = 0; i < l->n; i++) free(l->lines[i].text);
    free(l->lines); free(l);
}

int pw_lyrics_index_at(pw_lyrics *l, int time_ms) {
    if (!l || l->n == 0) return -1;
    int t = time_ms - l->offset_ms;
    int idx = -1;
    for (int i = 0; i < l->n; i++) {
        if (l->lines[i].time_ms <= t) idx = i; else break;
    }
    return idx;
}

/* ---------------- XML 简单提取 ---------------- */
static void xml_extract(const char *xml, const char *tag, char *out, size_t outsz) {
    out[0] = 0;
    if (!xml) return;
    char open[128], close[128];
    snprintf(open, sizeof(open), "<%s>", tag);
    snprintf(close, sizeof(close), "</%s>", tag);
    const char *s = strstr(xml, open);
    if (!s) return;
    s += strlen(open);
    const char *e = strstr(s, close);
    if (!e) return;
    size_t n = (size_t)(e - s);
    if (n >= outsz) n = outsz - 1;
    /* trim */
    while (n && isspace((unsigned char)*s)) { s++; n--; }
    while (n && isspace((unsigned char)s[n-1])) n--;
    memcpy(out, s, n); out[n] = 0;
}

/* ---------------- 目录扫描 ---------------- */
static bool has_audio_ext(const char *name) {
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    dot++;
    return pw_streq_ci(dot, "mp3") || pw_streq_ci(dot, "m4a") ||
           pw_streq_ci(dot, "wav") || pw_streq_ci(dot, "wma") ||
           pw_streq_ci(dot, "mp4") || pw_streq_ci(dot, "aac") ||
           pw_streq_ci(dot, "flac") || pw_streq_ci(dot, "ogg");
}

static void scan_dir_rec(const char *root, const char *sub, pw_strlist *out, int depth) {
    if (depth > 4) return;
    char dir[1024];
    snprintf(dir, sizeof(dir), "%s/%s", root, sub);
    DIR *dp = opendir(dir);
    if (!dp) return;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char rel[1024];
        snprintf(rel, sizeof(rel), "%s%s%s", sub, sub[0] ? "/" : "", de->d_name);
        char full[2048];
        snprintf(full, sizeof(full), "%s/%s", root, rel);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) scan_dir_rec(root, rel, out, depth + 1);
        else if (S_ISREG(st.st_mode) && has_audio_ext(de->d_name)) pw_strlist_add(out, pw_strdup(full));
    }
    closedir(dp);
}

/* 只扫根目录顶层音频文件（不递归，用于没有 music/ 目录的扁平媒体库） */
static void scan_root_flat(const char *root, pw_strlist *out) {
    DIR *dp = opendir(root);
    if (!dp) return;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char full[2048];
        snprintf(full, sizeof(full), "%s/%s", root, de->d_name);
        struct stat st;
        if (stat(full, &st) == 0 && S_ISREG(st.st_mode) && has_audio_ext(de->d_name))
            pw_strlist_add(out, pw_strdup(full));
    }
    closedir(dp);
}

bool pw_device_is_mounted(const char *root) {
    struct stat st;
    return stat(root, &st) == 0 && S_ISDIR(st.st_mode);
}

static pw_device *pw_device_scan_common(pw_device *d, const char *root, bool local);

/* 找到根下名为 name 的子目录（不区分大小写），返回 1 且把实际目录名写进 out。
   out 为 NULL 或容量为 0 时只返回是否找到。 */
static int find_subdir_ci(const char *root, const char *name, char *out, size_t outsz) {
    DIR *dp = opendir(root);
    if (!dp) return 0;
    struct dirent *de;
    int found = 0;
    char actual[256] = "";
    while ((de = readdir(dp)) != NULL) {
        if (de->d_name[0] == '.') continue;
        if (pw_streq_ci(de->d_name, name)) {
            snprintf(actual, sizeof(actual), "%s", de->d_name);
            found = 1;
            break;
        }
    }
    closedir(dp);
    if (found && out && outsz) {
        snprintf(out, outsz, "%s", actual);
    }
    return found;
}

pw_device *pw_device_scan(const char *root) {
    pw_device *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->root = pw_strdup(root);
    d->connected = pw_device_is_mounted(root);
    if (!d->connected) {
        snprintf(d->model, sizeof(d->model), "WALKMAN 未连接");
        snprintf(d->marketing, sizeof(d->marketing), "插入设备后可管理媒体");
        return d;   /* 空设备，窗口照常打开 */
    }
    d->local = false;
    return pw_device_scan_common(d, root, false);
}

pw_device *pw_device_scan_library(const char *root) {
    pw_device *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->root = pw_strdup(root);
    d->connected = pw_device_is_mounted(root);
    d->local = true;
    if (!d->connected) {
        snprintf(d->model, sizeof(d->model), "本机媒体库");
        snprintf(d->marketing, sizeof(d->marketing), "媒体库路径不存在");
        return d;
    }
    snprintf(d->model, sizeof(d->model), "本机媒体库");
    return pw_device_scan_common(d, root, true);
}

/* ---------------- 公共扫描：设备与本机媒体库共用 ----------------
   设备根：MUSIC/、PODCASTS/；本机媒体库：music/、Podcast/（目录名不区分大小写）。
   local=true 时不读设备信息文件。 */
static pw_device *pw_device_scan_common(pw_device *d, const char *root, bool local) {
    if (!local) {
        /* MediaGo.xml */
        char mgp[1024];
        snprintf(mgp, sizeof(mgp), "%s/MEDIAGO/MediaGo.xml", root);
        size_t mglen = 0;
        char *mg = pw_read_file(mgp, &mglen);
        if (mg) {
            xml_extract(mg, "device-id", d->device_id, sizeof(d->device_id));
            xml_extract(mg, "preferred-name-device-id", d->model, sizeof(d->model));
            free(mg);
        }
        /* default-capability.xml */
        char capp[1024];
        snprintf(capp, sizeof(capp), "%s/default-capability.xml", root);
        size_t caplen = 0;
        char *cap = pw_read_file(capp, &caplen);
        if (cap) {
            if (!d->model[0]) xml_extract(cap, "model", d->model, sizeof(d->model));
            xml_extract(cap, "marketingname", d->marketing, sizeof(d->marketing));
            xml_extract(cap, "firmwareversion", d->firmware, sizeof(d->firmware));
            xml_extract(cap, "type", d->storage_type, sizeof(d->storage_type));
            free(cap);
        }
        if (!d->model[0]) snprintf(d->model, sizeof(d->model), "WALKMAN");
        if (!d->marketing[0]) snprintf(d->marketing, sizeof(d->marketing), "WALKMAN NWZ Series");
    } else if (!d->marketing[0]) {
        /* 本机媒体库：把路径末级当展示名，窗口里能看出在看哪份库 */
        char *base = pw_basename(root);
        snprintf(d->marketing, sizeof(d->marketing), "本机媒体库：%s", base && base[0] ? base : root);
        free(base);
    }

    /* 容量 */
    struct statvfs vfs;
    if (statvfs(root, &vfs) == 0) {
        d->capacity_bytes = vfs.f_blocks * vfs.f_frsize;
        d->free_bytes = vfs.f_bfree * vfs.f_frsize;
        d->used_bytes = d->capacity_bytes - d->free_bytes;
    }

    /* 目录名：设备 MUSIC/PODCASTS，本机媒体库 music/Podcast（大小写不敏感） */
    char music_sub[64] = "", pod_sub[64] = "";
    if (!local) {
        snprintf(music_sub, sizeof(music_sub), "MUSIC");
        snprintf(pod_sub, sizeof(pod_sub), "PODCASTS");
    } else {
        /* 本机媒体库常见写法是 music/ 与 Podcast/（单数、首字母大写） */
        if (!find_subdir_ci(root, "MUSIC", music_sub, sizeof(music_sub)))
            find_subdir_ci(root, "music", music_sub, sizeof(music_sub));
        if (!find_subdir_ci(root, "PODCASTS", pod_sub, sizeof(pod_sub)))
            find_subdir_ci(root, "Podcast", pod_sub, sizeof(pod_sub));
    }

    pw_strlist music = {0}, podcasts = {0};
    if (music_sub[0]) scan_dir_rec(root, music_sub, &music, 0);
    if (pod_sub[0]) scan_dir_rec(root, pod_sub, &podcasts, 0);
    if (!music_sub[0]) scan_root_flat(root, &music);   /* 没有 music 目录：根下散装音频当音乐 */
    d->ntracks = music.n;
    d->tracks = calloc((size_t)(music.n ? music.n : 1), sizeof(pw_track*));
    for (int i = 0; i < music.n; i++) d->tracks[i] = track_new(music.v[i]);
    d->npodcasts = podcasts.n;
    d->podcasts = calloc((size_t)(podcasts.n ? podcasts.n : 1), sizeof(pw_track*));
    for (int i = 0; i < podcasts.n; i++) d->podcasts[i] = track_new(podcasts.v[i]);
    /* strlist 只释放数组，字符串所有权已转交 track */
    free(music.v); free(podcasts.v);

    /* ---- 播客按节目分组：<播客目录>/<节目名>/*.mp3 ----
       同一父目录（节目名）的单集归为一组，散装文件归到"未分类"。 */
    char pod_prefix[1024];
    snprintf(pod_prefix, sizeof(pod_prefix), "%s/%s/", root, pod_sub);
    if (d->npodcasts > 0) {
        d->podcast_shows = calloc((size_t)d->npodcasts, sizeof(pw_show));
        d->npodcast_shows = 0;
        for (int i = 0; i < d->npodcasts; i++) {
            pw_track *t = d->podcasts[i];
            /* 取播客目录之后的第一级目录名作节目名 */
            const char *rel = strncmp(t->path, pod_prefix, strlen(pod_prefix)) == 0
                                  ? t->path + strlen(pod_prefix) : NULL;
            char show[256];
            if (rel) {
                const char *slash = strchr(rel, '/');
                if (slash) {
                    size_t n = (size_t)(slash - rel);
                    if (n >= sizeof(show)) n = sizeof(show) - 1;
                    memcpy(show, rel, n);
                    show[n] = 0;
                } else {
                    snprintf(show, sizeof(show), "未分类");
                }
            } else {
                snprintf(show, sizeof(show), "未分类");
            }
            /* 找同名的已有节目 */
            int found = -1;
            for (int k = 0; k < d->npodcast_shows; k++) {
                if (strcmp(d->podcast_shows[k].name, show) == 0) { found = k; break; }
            }
            if (found < 0) {
                found = d->npodcast_shows++;
                pw_show *sh = &d->podcast_shows[found];
                memset(sh, 0, sizeof(*sh));
                sh->name = pw_strdup(show);
                sh->episodes = calloc((size_t)d->npodcasts, sizeof(pw_track*));
            }
            pw_show *sh = &d->podcast_shows[found];
            if (sh->episodes) sh->episodes[sh->nepisodes++] = t;
        }
    }

    /* recent: 取前 12 首 */
    d->nrecent = d->ntracks < 12 ? d->ntracks : 12;
    d->recent = calloc((size_t)(d->nrecent ? d->nrecent : 1), sizeof(pw_track*));
    for (int i = 0; i < d->nrecent; i++) d->recent[i] = d->tracks[i];

    return d;
}

void pw_device_free(pw_device *d) {
    if (!d) return;
    free(d->root);
    for (int i = 0; i < d->ntracks; i++) track_free(d->tracks[i]);
    free(d->tracks);
    for (int i = 0; i < d->npodcast_shows; i++) {
        free(d->podcast_shows[i].name);
        free(d->podcast_shows[i].episodes);
        free(d->podcast_shows[i].cover);
    }
    free(d->podcast_shows);
    for (int i = 0; i < d->npodcasts; i++) track_free(d->podcasts[i]);
    free(d->podcasts);
    free(d->recent);
    free(d);
}
