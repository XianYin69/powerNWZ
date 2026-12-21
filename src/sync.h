#ifndef PW_SYNC_H
#define PW_SYNC_H

#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 可开关的设备<->电脑媒体库增量同步。
 * 配置持久化到 ~/.config/powerwalkman/sync.json（enabled + library 路径）。 */

/* 同步开关是否已打开（首次调用时从配置加载）。 */
bool pw_sync_enabled(void);
/* 设置同步开关并持久化。 */
void pw_sync_set_enabled(bool enabled);

/* 当前媒体库路径；未设置时返回空串 ""。返回的是内部指针，勿 free。 */
const char *pw_sync_library(void);
/* 设置媒体库路径并持久化。传入 NULL/空串表示清空。 */
void pw_sync_set_library(const char *path);

/* 在 local 与 remote 两个目录之间做双向增量同步：
 *   - 两边都扫描，某侧缺失的文件复制到对侧；
 *   - 两边都存在但内容不一致（大小或 mtime 不同）时保留较新的（mtime 优先，
 *     相同则大小较大者胜出）。
 * 判定依据：文件名 + 大小 + mtime。流式遍历，跳过隐藏文件与子目录。
 * 返回 0 表示全部完成；-1 表示至少一项失败，首条错误写入 err（err 可为 NULL）。 */
int pw_sync_run(const char *local, const char *remote, char *err, size_t errsz);

#ifdef __cplusplus
}
#endif

#endif /* PW_SYNC_H */
