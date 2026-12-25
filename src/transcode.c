#include "transcode.h"
#include "modeldb.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* 本地小写拷贝，避免依赖 util.c 的链接符号（本文件可独立编译） */
static char *pw_tc_lower_dup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char *p = malloc(n + 1);
    if (!p) return NULL;
    for (size_t i = 0; i < n; i++) p[i] = (char)tolower((unsigned char)s[i]);
    p[n] = '\0';
    return p;
}

/* 取最后一个路径分隔符之后的文件名 */
static const char *pw_tc_basename(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

/* 取最后一级目录名（小写，不含分隔符）写入 out；无父目录时写空串 */
static void pw_tc_parent_dir(const char *path, char *out, size_t outsz) {
    out[0] = '\0';
    if (!path) return;
    const char *slash = strrchr(path, '/');
    if (!slash) return;
    const char *start = slash;
    for (const char *p = path; p < slash; p++) {
        if (*p == '/') start = p + 1;
    }
    size_t n = (size_t)(slash - start);
    if (n >= outsz) n = outsz - 1;
    for (size_t i = 0; i < n; i++) out[i] = (char)tolower((unsigned char)start[i]);
    out[n] = '\0';
}

/* 取扩展名（小写，不含点）；无扩展名返回空串 */
static void pw_tc_ext(const char *path, char *out, size_t outsz) {
    out[0] = '\0';
    const char *base = pw_tc_basename(path);
    const char *dot = strrchr(base, '.');
    if (!dot || dot == base || !dot[1]) return;
    char *low = pw_tc_lower_dup(dot + 1);
    if (!low) return;
    snprintf(out, outsz, "%s", low);
    free(low);
}

static bool pw_tc_ext_is(const char *path, const char *wanted) {
    char ext[32];
    pw_tc_ext(path, ext, sizeof(ext));
    return strcmp(ext, wanted) == 0;
}

static bool pw_tc_dir_is(const char *path, const char *wanted) {
    char dir[128];
    pw_tc_parent_dir(path, dir, sizeof(dir));
    return strcmp(dir, wanted) == 0;
}

pw_media_kind pw_media_guess_kind(const char *path) {
    if (!path || !*path) return PW_MEDIA_MUSIC;

    /* 先看父目录名，优先级高于扩展名 */
    if (pw_tc_dir_is(path, "podcasts")) return PW_MEDIA_PODCAST;
    if (pw_tc_dir_is(path, "video"))    return PW_MEDIA_VIDEO;
    if (pw_tc_dir_is(path, "music"))    return PW_MEDIA_MUSIC;
    /* 路径任意层级含 podcast 也视为播客 */
    {
        char *low = pw_tc_lower_dup(path);
        if (low && strstr(low, "podcast")) { free(low); return PW_MEDIA_PODCAST; }
        free(low);
    }

    /* 再看扩展名 */
    if (pw_tc_ext_is(path, "mp4") || pw_tc_ext_is(path, "m4v") ||
        pw_tc_ext_is(path, "mkv") || pw_tc_ext_is(path, "avi") ||
        pw_tc_ext_is(path, "mov") || pw_tc_ext_is(path, "webm"))
        return PW_MEDIA_VIDEO;
    /* 播客按内容而非扩展名区分：只有路径含 podcast 关键词才归播客。
       flac/aac/ogg/wma/m4b 等都是音乐格式，统一归 MUSIC。 */
    return PW_MEDIA_MUSIC;
}

bool pw_media_is_compatible_caps(const pw_model_caps *caps,
                                 const char *path, pw_media_kind kind) {
    if (!path || !*path) return false;
    char ext[32];
    pw_tc_ext(path, ext, sizeof(ext));
    if (!ext[0]) return false;
    if (caps) {
        return kind == PW_MEDIA_VIDEO ? pw_model_supports_video(caps, ext)
                                      : pw_model_supports_audio(caps, ext);
    }
    /* 无型号时的兜底：老 WALKMAN 都能播 mp3/m4a/wav，视频 mp4 */
    if (kind == PW_MEDIA_VIDEO) return strcmp(ext, "mp4") == 0;
    return strcmp(ext, "mp3") == 0 || strcmp(ext, "m4a") == 0 ||
           strcmp(ext, "wav") == 0;
}

bool pw_media_is_compatible(const char *path, pw_media_kind kind) {
    return pw_media_is_compatible_caps(NULL, path, kind);
}

const char *pw_transcode_target_ext_caps(const pw_model_caps *caps,
                                         pw_media_kind kind) {
    if (caps) {
        if (kind == PW_MEDIA_VIDEO) {
            if (pw_model_supports_video(caps, "mp4")) return "mp4";
        } else {
            if (pw_model_supports_audio(caps, "mp3")) return "mp3";
            if (pw_model_supports_audio(caps, "m4a")) return "m4a";
        }
    }
    return kind == PW_MEDIA_VIDEO ? "mp4" : "mp3";
}

const char *pw_transcode_target_ext(pw_media_kind kind) {
    return pw_transcode_target_ext_caps(NULL, kind);
}

static void pw_tc_set_err(char *err, size_t errsz, const char *msg) {
    if (err && errsz) {
        snprintf(err, errsz, "%s", msg);
    }
}

/* 构造 ffmpeg 参数并 fork/exec。出错信息统一写 err。 */
bool pw_transcode(const char *src, const char *dst, pw_media_kind kind,
                  char *err, size_t errsz) {
    pw_tc_set_err(err, errsz, "");
    if (!src || !*src || !dst || !*dst) {
        pw_tc_set_err(err, errsz, "transcode: empty source or destination path");
        return false;
    }

    char *args[32];
    int n = 0;
    args[n++] = (char *)"ffmpeg";
    args[n++] = (char *)"-y";           /* 覆盖目标文件 */
    args[n++] = (char *)"-nostdin";     /* 不读标准输入 */
    args[n++] = (char *)"-hide_banner";
    args[n++] = (char *)"-loglevel";
    args[n++] = (char *)"error";
    args[n++] = (char *)"-i";
    args[n++] = (char *)src;

    if (kind == PW_MEDIA_VIDEO) {
        args[n++] = (char *)"-c:v";
        args[n++] = (char *)"libx264";
        args[n++] = (char *)"-pix_fmt";
        args[n++] = (char *)"yuv420p";
        args[n++] = (char *)"-c:a";
        args[n++] = (char *)"aac";
        args[n++] = (char *)"-b:a";
        args[n++] = (char *)"192k";
        args[n++] = (char *)"-movflags";
        args[n++] = (char *)"+faststart";
    } else {
        /* 音乐与播客：mp3 320k + loudnorm 响度归一化 */
        args[n++] = (char *)"-vn";
        args[n++] = (char *)"-af";
        args[n++] = (char *)"loudnorm=I=-16:TP=-1.5:LRA=11";
        args[n++] = (char *)"-c:a";
        args[n++] = (char *)"libmp3lame";
        args[n++] = (char *)"-b:a";
        args[n++] = (char *)"320k";
    }
    args[n++] = (char *)dst;
    args[n] = NULL;

    pid_t pid = fork();
    if (pid < 0) {
        pw_tc_set_err(err, errsz, "transcode: fork failed");
        return false;
    }
    if (pid == 0) {
        execvp("ffmpeg", args);
        _exit(127);
    }

    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        pw_tc_set_err(err, errsz, "transcode: waitpid failed");
        return false;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        pw_tc_set_err(err, errsz, "transcode: ffmpeg failed");
        return false;
    }
    return true;
}
