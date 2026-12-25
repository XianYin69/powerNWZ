#ifndef PW_TRANSCODE_H
#define PW_TRANSCODE_H

#include <stdbool.h>
#include <stddef.h>

struct pw_model_caps;   /* 型号能力条目，见 modeldb.h */

/* 媒体类别：与 WALKMAN 上的 MUSIC / PODCASTS / VIDEO 目录对应 */
typedef enum {
    PW_MEDIA_MUSIC = 0,
    PW_MEDIA_PODCAST,
    PW_MEDIA_VIDEO
} pw_media_kind;

/* 按父目录名（MUSIC/PODCASTS/VIDEO）或扩展名推断类别；无法判断时按音乐处理 */
pw_media_kind pw_media_guess_kind(const char *path);

/* NWZ-E470 严格格式：音乐/播客仅 mp3,m4a,wav；视频仅 mp4。
   真正判断走型号能力数据库（modeldb），这里保留无型号的兜底版本。 */
bool pw_media_is_compatible(const char *path, pw_media_kind kind);
/* 按型号能力判断：caps 为 NULL 时等同上面的兜底版本 */
bool pw_media_is_compatible_caps(const struct pw_model_caps *caps,
                                 const char *path, pw_media_kind kind);

/* 转换目标扩展名（不含点）：音乐/播客 = mp3，视频 = mp4。
   caps 非 NULL 时：设备不支持 mp3 则退到它支持的 m4a（再不行按兜底）。 */
const char *pw_transcode_target_ext(pw_media_kind kind);
const char *pw_transcode_target_ext_caps(const struct pw_model_caps *caps,
                                         pw_media_kind kind);

/* 走 ffmpeg 子进程转换。成功返回 true；失败返回 false 并把原因写入 err/errsz。
   err 可为 NULL；errsz 为 0 时不写。 */
bool pw_transcode(const char *src, const char *dst, pw_media_kind kind,
                  char *err, size_t errsz);

#endif /* PW_TRANSCODE_H */
