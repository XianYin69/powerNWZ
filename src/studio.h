#ifndef PW_STUDIO_H
#define PW_STUDIO_H

/* 轻量音乐工作室：LRC 读写/编辑/时间轴、ffmpeg 轻量处理、导出到媒体库/WALKMAN。
 * 本模块只依赖 libc + pthread + 系统 ffmpeg/ffprobe，可独立编译，不修改现有文件。
 * 主程序接入时把 src/studio.c 加入 Makefile 的 SRCS 即可。 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------- LRC 歌词 ---------------- */

typedef struct {
    int   time_ms;   /* 行起始时间（毫秒，非负） */
    char *text;      /* UTF-8 文本，不含换行 */
} pw_studio_lyric_line;

typedef struct {
    pw_studio_lyric_line *lines;
    int  n, cap;
    int  offset_ms;  /* [offset:±N] 全局偏移 */
} pw_studio_lrc;

/* 新建空歌词对象；失败返回 NULL */
pw_studio_lrc *pw_studio_lrc_new(void);
void pw_studio_lrc_free(pw_studio_lrc *l);

/* 读取 LRC（UTF-8，兼容 CR/LF/CRLF、多时间标签、[offset:]、元数据标签、BOM）。
 * 文件超过 512KB（WALKMAN 上限）或解析失败返回 NULL，原因写入 err。 */
pw_studio_lrc *pw_studio_lrc_load(const char *path, char *err, size_t errsz);

/* 原子写入 LRC：先写同目录 .tmp 再 rename，UTF-8 无 BOM、LF 换行、按时间升序输出。
 * 写入前自动裁剪到 WALKMAN 限制（≤1024 行、≤512KB、每行 ≤95 字符）；返回实际写入行数，
 * 失败返回 -1 并把原因写入 err。 */
int  pw_studio_lrc_save(const pw_studio_lrc *l, const char *path,
                        char *err, size_t errsz);

/* 编辑：插入返回新行下标，失败返回 -1；set_text 返回是否成功 */
int  pw_studio_lrc_add(pw_studio_lrc *l, int time_ms, const char *text);
int  pw_studio_lrc_set_text(pw_studio_lrc *l, int idx, const char *text);
int  pw_studio_lrc_set_time(pw_studio_lrc *l, int idx, int time_ms);
bool pw_studio_lrc_remove(pw_studio_lrc *l, int idx);
void pw_studio_lrc_shift(pw_studio_lrc *l, int idx, int delta_ms); /* idx<0 = 全部行 */
void pw_studio_lrc_offset(pw_studio_lrc *l, int offset_ms);
void pw_studio_lrc_sort(pw_studio_lrc *l);          /* 稳定升序，便于编辑后重排 */
void pw_studio_lrc_shift_to_pos(pw_studio_lrc *l, int time_ms, int pos_ms);
/* 按播放时间求当前行下标（计入 offset_ms），无匹配返回 -1 */
int  pw_studio_lrc_index_at(const pw_studio_lrc *l, int time_ms);
/* 时间轴缩放：源时长 src_ms -> 目标时长 dst_ms（裁切/变速后同步歌词） */
void pw_studio_lrc_rescale(pw_studio_lrc *l, int src_ms, int dst_ms);
/* 按裁切区间重建时间轴：保留 [start_ms, end_ms) 内的行（end_ms<=0 表示到结尾），
 * 行时间减 start_ms，并丢弃裁掉的行 */
void pw_studio_lrc_crop(pw_studio_lrc *l, int start_ms, int end_ms);

/* ---------------- 媒体元信息（ID3v2.3，mp3；直接改标签不重编码音频） ---------------- */

typedef struct {
    char title[256];
    char artist[256];
    char album[256];
    char genre[128];
    char comment[256];
} pw_studio_meta;

/* 读取音频元信息（mp3 的 ID3v2/v1；其余格式返回空结构） */
pw_studio_meta pw_studio_meta_load(const char *path);
/* 原子写入 ID3v2.3 标签到 mp3（只替换头部标签，音频数据零重编码）；
   其余格式返回 false。失败写 err。 */
bool pw_studio_meta_save(const char *path, const pw_studio_meta *meta,
                         char *err, size_t errsz);

/* ---------------- 轻量音频处理（ffmpeg） ---------------- */

#define PW_STUDIO_EQ_BANDS 10
/* 10 段图示均衡器中心频率（Hz），与 pw_studio_fx.eq_bands[] 一一对应 */
extern const int pw_studio_eq_freqs[PW_STUDIO_EQ_BANDS];

typedef struct {
    float eq_bands[PW_STUDIO_EQ_BANDS]; /* 10 段增益 dB，-12..+12，0=平直 */
    float volume_db;    /* 整体音量 dB，0=不变 */
    int   fade_in_ms;   /* 淡入时长，0=关闭 */
    int   fade_out_ms;  /* 淡出时长，0=关闭 */
    int   trim_start_ms;/* 裁切起点，>=0 */
    int   trim_end_ms;  /* 裁切终点，<=0 表示到结尾 */
    int   bitrate_kbps; /* 输出码率，0=默认 320 */
    char  target_ext[16];/* 输出扩展名（不含点），空=沿用源扩展名 */
} pw_studio_fx;

pw_studio_fx pw_studio_fx_default(void);

/* 把 fx 转成 ffmpeg -af 滤镜字符串（malloc 返回，调用者 free；无效果返回 NULL）。
   导出与实时预览共用同一函数，保证听到的和导出的一致。 */
char *pw_studio_fx_filter(const pw_studio_fx *fx, int dur_ms);

/* 判断一组参数是否需要真的起 ffmpeg（全部默认时可直接复制） */
bool pw_studio_fx_is_identity(const pw_studio_fx *fx);

/* 执行轻量处理：ffmpeg -ss/-to + -af "equalizer=...,volume=...,afade=..." + 编码。
 * 使用 fork+execvp（不经 shell），路径含空格/& 安全；失败写 err 并返回 false。
 * 输出扩展名可根据目标设备能力指定（mp3/m4a/wav/flac/ogg 等）。 */
bool pw_studio_process(const char *src, const char *dst, const pw_studio_fx *fx,
                       char *err, size_t errsz);

/* 用 ffprobe 读取音频时长（毫秒）；失败返回 0 */
int  pw_studio_probe_duration_ms(const char *path);

/* ---------------- 导出到媒体库 / WALKMAN ---------------- */

/* 导出目标：本机媒体库（通常是 pw_sync_library()），或已挂载 WALKMAN 根
 * （例如 /run/media/$USER/WALKMAN）。两者的文件布局一致：
 *   <root>/MUSIC/<作者>-<媒体名称>/<作者>-<媒体名称>.<ext>
 *   <root>/MUSIC/<作者>-<媒体名称>/<作者>-<媒体名称>.lrc
 * 作者/名称为空时分别回退为「未知艺人」/源文件名主干；非法路径字符会被替换。 */
typedef enum {
    PW_STUDIO_DEST_LIBRARY = 0,
    PW_STUDIO_DEST_WALKMAN
} pw_studio_dest;

typedef struct {
    char *dir;         /* 生成的专属目录绝对路径 */
    char *audio_path;  /* 音频目标绝对路径 */
    char *lrc_path;    /* 同名 .lrc 路径；无歌词时为 NULL */
    char *title;       /* 清洗后的「作者-媒体名称」 */
} pw_studio_export_out;

void pw_studio_export_out_free(pw_studio_export_out *out);

/* 计算导出路径（不写文件）；调用者负责 free(*out_path) */
char *pw_studio_export_path(const char *root, const char *artist,
                            const char *title, const char *ext,
                            pw_studio_dest dest, char *err, size_t errsz);

/* 导出源音频（可选 fx 处理）与同名 LRC 到 root。
 * 若 fx 为 NULL 或为 identity，则按扩展名决定复制或按型号能力转码；
 * 若 fx 非 identity，则经 pw_studio_process 生成目标格式。
 * lyrics 为 NULL 时不写 .lrc（也不会删除已有 .lrc）。
 * 失败返回 false 并写 err；out 可为 NULL。 */
bool pw_studio_export(const char *root, const char *artist, const char *title,
                      const char *src_audio, const pw_studio_fx *fx,
                      const pw_studio_lrc *lyrics,
                      pw_studio_dest dest, char *err, size_t errsz,
                      pw_studio_export_out *out);

/* 同 pw_studio_export，但目标格式固定为 ext（如由型号能力库决定的 mp3/m4a） */
bool pw_studio_export_as(const char *root, const char *artist, const char *title,
                         const char *src_audio, const char *ext,
                         const pw_studio_fx *fx, const pw_studio_lrc *lyrics,
                         pw_studio_dest dest, char *err, size_t errsz,
                         pw_studio_export_out *out);

#ifdef __cplusplus
}
#endif

#endif /* PW_STUDIO_H */
