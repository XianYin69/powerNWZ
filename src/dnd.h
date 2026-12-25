#ifndef PW_DND_H
#define PW_DND_H

#include <stdbool.h>
#include <stddef.h>

/* 拖拽导入/导出：把本机文件按类别放到设备对应目录。
   一个文件夹放一个专属媒体文件（播客除外）。

   目录约定（设备根）：
     MUSIC/<Artist - Title>/<Artist - Title>.<ext>
     PODCASTS/<任意子目录>/<file>.<ext>
     VIDEO/<Title>/<Title>.<ext>          */

/* 一次拖入的多个路径（文本 URI 列表，换行分隔，file:// 前缀） */
typedef struct {
    char **paths;      /* 已解码为本地绝对路径 */
    int n;
} pw_pathlist;

pw_pathlist *pw_pathlist_parse_uri_list(const char *text);
void pw_pathlist_free(pw_pathlist *l);

struct pw_model_caps;   /* 型号能力条目，见 modeldb.h */

/* 把 source 路径导入设备 root。成功返回导入后的目标路径（malloc，调用者 free）。
   失败返回 NULL，并把原因写进 err。
   规则：
     - 音乐/视频：目标目录 <CAT>/<basename_without_ext>/，文件名与目录同名
     - 播客：目标目录 <CAT>/<原父目录名或"杂项">/，保留原文件名
     - 已存在同名文件时跳过（返回已有路径）
     - auto_transcode=true 且格式不兼容时先转码再复制；false 时直接复制原文件
     - caps 为对应型号的能力条目（NULL 时走最保守兜底），决定哪些格式需转码 */
char *pw_import_path(const char *root, const char *source, bool auto_transcode,
                     const struct pw_model_caps *caps,
                     char *err, size_t errsz);

/* 批量导入，逐条尝试，结果写入 counts */
typedef struct {
    int ok;
    int skipped;
    int failed;
    char last_err[256];
} pw_import_result;

pw_import_result pw_import_many(const char *root, const char *const *paths, int n,
                                bool auto_transcode,
                                const struct pw_model_caps *caps);

/* 从设备导出到本机 src_dir（保目录结构） */
char *pw_export_path(const char *root, const char *device_path, const char *dest_dir,
                     char *err, size_t errsz);

#endif /* PW_DND_H */
