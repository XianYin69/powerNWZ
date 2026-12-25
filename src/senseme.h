#ifndef PW_SENSEME_H
#define PW_SENSEME_H

#include <stdbool.h>

/* ---------------- SenseMe™ 频道（自建 12 TONE 分析） ----------------
   设备 FAT 分区里没有索尼的 12 TONE 数据库（它在内置闪存里，UMS 挂载不可见），
   所以这里自己分析：ffmpeg 解码每首曲子的中段，算节奏/能量/明亮度/低音等特征，
   再用「原型 + 参考百分位排名」映射到索尼那 12 个频道。

   分析是后台线程串行做的（ffmpeg 一个进程一探，几十毫秒到几百毫秒一首），
   结果按「文件名 + 大小 + mtime」写进缓存文件，设备重扫/重启后不用重算。
   渲染路径绝不做 I/O、绝不阻塞。 */

typedef enum {
    SM_MORNING = 0,   /* 早晨（以时间为准） */
    SM_DAY,           /* 白天 */
    SM_EVENING,       /* 傍晚 */
    SM_NIGHT,         /* 夜晚 */
    SM_MIDNIGHT,      /* 午夜 */
    SM_SHUFFLE,       /* 所有歌曲随机播放 */
    SM_ENERGETIC,     /* 活力 */
    SM_RELAX,         /* 休闲 */
    SM_CHEERFUL,      /* 欢快 */
    SM_MELLOW,        /* 轻柔 */
    SM_LOUNGE,        /* 沙发音乐 */
    SM_BALLAD,        /* 抒情 */
    SM_DANCE,         /* 舞曲 */
    SM_INTENSE,       /* 激烈 */
    SM_COUNT
} pw_sm_channel;

typedef struct {
    float bpm;      /* 估计节奏（交织节拍，60..200） */
    float energy;   /* 有效值能量，0..1 */
    float bright;   /* 感知亮度：对数频率质心，0..1（100Hz..8kHz） */
    float bass;     /* 低频占比 <200Hz，0..1 */
    float perc;     /* 打击感：谱通量 / 总能量，0..1 */
    float harm;     /* 和声度：峰值 bin 能量占比（谐波多则高） */
    float tones;    /* 调性感：每帧谱峰数 / 15，0..1（噪声/打击平坦，旋律多峰） */
} pw_sm_feat;

struct pw_track;

const char *pw_sm_channel_name(pw_sm_channel ch);
/* 以时间为准的频道（早晨/白天/傍晚/夜晚/午夜），其余返回 -1 */
int pw_sm_time_channel(int hour);
/* 时间频道在一天中的顺序下标 0..4，其它返回 -1 */
int pw_sm_time_index(pw_sm_channel ch);

/* 分析池：启动后台线程，入队曲目，随时查状态 */
void pw_sm_start(void);
void pw_sm_stop(void);
/* 清空队列（释放 track 之前必须调用，避免后台线程 use-after-free）。
   分析中的那一首会立刻放弃。 */
void pw_sm_flush(void);
/* 为曲库入队所有还没分析过的曲目（缓存命中则不重算）。重复调用幂等。 */
void pw_sm_submit(struct pw_track **tracks, int n);
/* 已完成的分析数；drain=true 时取走后清零（主循环据此刷新帧与频道） */
int pw_sm_drain_done(bool drain);
/* 待分析 / 总数 */
void pw_sm_progress(int *done, int *total);
/* 查询某曲是否已分析（就绪返回 true 并填充 out） */
bool pw_sm_feat_of(const struct pw_track *t, pw_sm_feat *out);
/* 强制重算全部（清缓存后重新分析） */
void pw_sm_reset(struct pw_track **tracks, int n);

/* 频道成员：返回写入 out 的数量（out 可为 NULL 只计数）。order 非 NULL 时
   按播放顺序写入（时间频道是固定曲线、其它频道带一点随机扰动，保证每次进入
   顺序不同、但重复进入同一频道也稳定不乱跳）。 */
int pw_sm_channel_tracks(struct pw_track **tracks, int n, pw_sm_channel ch,
                         struct pw_track **out, int cap);
/* 列出一个频道里的统计（用于侧栏/标题右侧显示 "N 首"） */
int pw_sm_channel_count(struct pw_track **tracks, int n, pw_sm_channel ch);

#endif /* PW_SENSEME_H */
