#ifndef PW_MODELDB_H
#define PW_MODELDB_H

#include <stdbool.h>
#include <stddef.h>

/* ------------------------------------------------------------------
 * WALKMAN 型号能力数据库
 *
 * 数据来源两层：
 *   1. 内置：data/models.json 在构建时转成 src/models_data.h（离线可用）
 *   2. 覆盖：~/.config/powernwz/models.json（可选，同 id 覆盖内置条目）
 *
 * 查不到型号时回退到内置的 default 条目（保守能力：mp3/m4a/wav/mp4）。
 * ------------------------------------------------------------------ */

typedef struct pw_model_caps {
    char *id;              /* 型号标识，如 "NWZ-E470" */
    char *series;          /* 展示名，如 "NWZ-E470 Series" */
    char **match;          /* 匹配前缀（大小写不敏感子串），如 "NWZ-E47" */
    int nmatch;
    char **audio;          /* 支持的音频扩展名（小写，不含点） */
    int naudio;
    char **video;          /* 支持的视频扩展名（小写，不含点） */
    int nvideo;
    bool hires;            /* 是否支持 Hi-Res */
    int max_rate;          /* 最高采样率（Hz），0=未知 */
    int max_bits;          /* 最高位深（bit），0=未知 */
    char *manual;          /* 官方说明书 URL；空串=走检索兜底 */
    char *note;            /* 备注（来源/限制） */
} pw_model_caps;

/* 初始化（解析内置 + 用户覆盖）。可重复调用，第二次是空操作。 */
void pw_modeldb_init(void);
/* 释放（进程退出前调用；不调也无妨，只是泄漏） */
void pw_modeldb_free(void);

/* 按设备型号查能力；未命中返回 default 条目（永不返回 NULL） */
const pw_model_caps *pw_model_find(const char *model);
/* 所有条目（含 default 之外的真实条目），用于调试/展示 */
int pw_model_count(void);
const pw_model_caps *pw_model_at(int i);

/* 该型号是否支持这个扩展名（大小写不敏感，不含点） */
bool pw_model_supports_audio(const pw_model_caps *m, const char *ext);
bool pw_model_supports_video(const pw_model_caps *m, const char *ext);

#endif /* PW_MODELDB_H */
