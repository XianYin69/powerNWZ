#ifndef PW_H
#define PW_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <sys/types.h>
#include <wayland-client.h>

struct zxdg_decoration_manager_v1;
struct zxdg_toplevel_decoration_v1;

/* ---------------- 配色（Media Go 蓝 + Music Center 暗色） ---------------- */
#define PW_BG          0xFF12161C
#define PW_PANEL       0xFF1B212B
#define PW_PANEL2      0xFF232B37
#define PW_PANEL3      0xFF2C3644
#define PW_ACCENT      0xFF3AA0FF
#define PW_ACCENT2     0xFF0A6FD1
#define PW_TEXT        0xFFE8EDF4
#define PW_TEXT_DIM    0xFF93A1B5
#define PW_TEXT_DARK   0xFF5D6B7E
#define PW_GREEN       0xFF3ED598
#define PW_RED         0xFFFF5D6C
#define PW_GOLD        0xFFFFC857
#define PW_LINE        0xFF33404F

/* ---------------- 几何 ---------------- */
#define WIN_W 1180
#define WIN_H 760
#define HEADER_H 92
#define SIDEBAR_W 230
#define NOWPLAY_H 116
#define ROW_H 54
#define ITEM_H 76

/* ---------------- 矩形/颜色 ---------------- */
typedef struct { int x, y, w, h; } pw_rect;
static inline bool rect_contains(pw_rect r, int x, int y) {
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}
uint32_t pw_blend(uint32_t dst, uint32_t src, uint32_t alpha); /* render.c */

/* ---------------- 字体 ---------------- */
typedef struct pw_font pw_font;
pw_font *pw_font_load(void);
void pw_font_free(pw_font *f);
/* 测量 UTF-8 文本像素宽高 */
void pw_font_measure(pw_font *f, const char *text, int size, int *w, int *h);
/* 绘制 UTF-8 文本，返回前进宽度 */
int pw_font_draw(pw_font *f, uint32_t *px, int stride, int W, int H,
                 pw_rect clip, int x, int y, const char *text, int size, uint32_t color);
/* 单行截断到 maxw 像素，结果写入 out（含 …） */
void pw_font_ellipsize(pw_font *f, const char *text, int size, int maxw, char *out, size_t outsz);

/* ---------------- 渲染画布 ---------------- */
typedef struct {
    uint32_t *px;
    int w, h, stride;      /* 物理像素尺寸（= 逻辑 × scale） */
    int scale;             /* HiDPI 倍率，1 表示普通 */
} pw_canvas;

void pw_fill(pw_canvas *c, pw_rect r, uint32_t color);
void pw_fill_alpha(pw_canvas *c, pw_rect r, uint32_t color, uint32_t alpha);
void pw_rect_stroke(pw_canvas *c, pw_rect r, uint32_t color, int width);
void pw_roundrect(pw_canvas *c, pw_rect r, int radius, uint32_t color);
void pw_roundrect_alpha(pw_canvas *c, pw_rect r, int radius, uint32_t color, uint32_t alpha);
void pw_hline(pw_canvas *c, int x, int y, int len, uint32_t color);
void pw_vline(pw_canvas *c, int x, int y, int len, uint32_t color);
/* 简单位图缩放（封面用 stb_image 解码后） */
void pw_blit_rgba(pw_canvas *c, const uint8_t *src, int sw, int sh, pw_rect dst);

/* ---------------- 曲目/歌词 ---------------- */
typedef struct {
    char *path;        /* 绝对路径 */
    char *filename;    /* 不带扩展名 */
    char *title;
    char *artist;
    char *album;
    char *genre;
    int   duration_ms; /* 来自 ID3 TLEN 或 ffprobe，0=未知 */
    char *lrc_path;    /* 同名 .lrc */
} pw_track;

typedef struct { int time_ms; char *text; } pw_lyric_line;
typedef struct {
    pw_lyric_line *lines;
    int n;
    int offset_ms;
} pw_lyrics;

pw_lyrics *pw_lyrics_load(const char *path);
void pw_lyrics_free(pw_lyrics *l);
int pw_lyrics_index_at(pw_lyrics *l, int time_ms);

/* ---------------- 设备扫描 ---------------- */
typedef enum { CAT_ALL=0, CAT_MUSIC, CAT_PODCAST, CAT_RECENT, CAT_FAVORITE, CAT_COUNT } pw_category;

typedef struct {
    char *root;                /* 挂载点 */
    bool connected;            /* 设备当前是否挂载 */
    char model[128];
    char marketing[160];
    char firmware[64];
    char device_id[96];
    char storage_type[32];
    int  max_full;
    uint64_t capacity_bytes, used_bytes, free_bytes;
    pw_track **tracks;
    int ntracks;
    pw_track **podcasts;
    int npodcasts;
    pw_track **recent;
    int nrecent;
} pw_device;

pw_device *pw_device_scan(const char *root);
void pw_device_free(pw_device *d);
bool pw_device_is_mounted(const char *root);

/* ---------------- 音频（ffplay 子进程） ---------------- */
typedef struct {
    pw_track **queue;
    int nqueue, cap;
    int cur;                 /* 当前索引 */
    bool playing;
    int  position_ms;        /* 播放位置估算 */
    int  volume;             /* 0..100 */
    bool volume_pending;     /* 新流启动后待应用音量 */
    pid_t pid;               /* ffplay 进程 */
    int  fd;                 /* 写命令的 fd */
    char *cover_path;        /* 解码出的封面临时文件路径 */
    int  cover_w, cover_h;
    uint8_t *cover_rgba;     /* 解码后 RGBA */
} pw_audio;

pw_audio *pw_audio_new(void);
void pw_audio_free(pw_audio *a);
void pw_audio_set_queue(pw_audio *a, pw_track **list, int n, int start);
void pw_audio_play(pw_audio *a);
void pw_audio_pause(pw_audio *a);
void pw_audio_toggle(pw_audio *a);
void pw_audio_next(pw_audio *a);
void pw_audio_prev(pw_audio *a);
void pw_audio_seek(pw_audio *a, int ms);
void pw_audio_set_volume(pw_audio *a, int v);
void pw_audio_tick(pw_audio *a, int dt_ms);
pw_track *pw_audio_current(pw_audio *a);
void pw_audio_load_cover(pw_audio *a, pw_track *t);

/* ---------------- 工具 ---------------- */
char *pw_read_file(const char *path, size_t *len);
char *pw_strdup(const char *s);
char *pw_dirname(const char *path);
char *pw_basename(const char *path);
char *pw_strip_ext(const char *s);
void pw_basename_nl(const char *path, char *out, size_t n);
int  pw_parse_lrc_time(const char *s);
void pw_format_time(int ms, char *out, size_t n);
void pw_format_size(uint64_t bytes, char *out, size_t n);
uint32_t pw_hash(const char *s);
bool pw_streq_ci(const char *a, const char *b);

/* ---------------- Wayland 窗口 ---------------- */
typedef struct {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_output *output;
    struct wl_seat *seat;
    struct xdg_wm_base *wm_base;
    struct zxdg_decoration_manager_v1 *decor_manager;
    struct zxdg_toplevel_decoration_v1 *decor;
    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *toplevel;
    struct wl_keyboard *keyboard;
    struct wl_pointer *pointer;
    /* 拖拽接收 */
    struct wl_data_device_manager *dnd_manager;
    struct wl_data_device *data_device;
    struct wl_data_offer *dnd_offer;
    bool dnd_has_uri;
    char *dnd_uri_text;       /* 收到 drop 时待处理的 URI 列表 */
    int dnd_x, dnd_y;
    struct xkb_context *xkb_ctx;
    struct xkb_keymap *keymap;
    struct xkb_state *xkb_state;
    pw_canvas canvas;
    int width, height;       /* 逻辑尺寸 */
    int scale;
    int pending_w, pending_h;
    bool need_resize;
    bool maximized;
    bool configured;
    bool closed;
    /* 输入状态 */
    int mouse_x, mouse_y;
    int pending_btn;         /* 1=按下待处理 */
    uint32_t pending_key;    /* xkb keysym */
    char pending_text[64];
    /* callback */
    struct wl_callback *frame_cb;
} pw_window;

pw_window *pw_window_create(int w, int h);
void pw_window_destroy(pw_window *w);
void pw_window_poll(pw_window *w);       /* 处理待处理事件（非阻塞） */
void pw_window_dispatch(pw_window *w);   /* wl_display_dispatch（阻塞到事件） */
void pw_window_commit(pw_window *w);
void pw_window_set_title(pw_window *w, const char *title);
bool pw_window_resize(pw_window *w, int nw, int nh);
int pw_wl_scroll_delta(void);   /* 取走并清零累计滚动格数 */
char *pw_wl_take_drop(void);    /* 取走并清空拖入的 URI 列表（malloc，或 NULL） */

/* ---------------- UI ---------------- */
typedef enum {
    UI_FOCUS_NONE=0, UI_FOCUS_SEARCH, UI_FOCUS_LIST
} pw_focus;

typedef struct {
    pw_window *win;
    pw_device *dev;
    pw_audio *audio;
    pw_font *font;
    pw_category cat;
    int selected;            /* 当前列表选中索引 */
    int scroll;              /* 列表滚动偏移（行） */
    char search[256];
    pw_focus focus;
    pw_lyrics *lyrics;
    char *lyrics_path;
    int canvas_w, canvas_h;
    int lyrics_scroll;
    bool show_help;
    char notice[512];        /* 底部操作提示（导入/同步结果等） */
    int  notice_until;       /* 提示到期时间（秒，time(NULL)） */
    bool show_settings;      /* 设置面板 */
    char lib_edit[512];      /* 设置面板媒体库路径编辑缓冲 */
    bool focus_lib_edit;
    bool cursor_visible;     /* 输入框光标闪烁状态 */
    int64_t cursor_toggle;   /* 上次翻转时间(ms) */
    bool auto_transcode;
    bool show_manual;        /* 说明书面板 */
    int  manual_total;
    int  manual_index;
    int  manual_scroll;
    bool dragging_seek;
    int  drag_seek_x;
    int  hover;              /* 当前 hover 的控制 id，0=无 */
} pw_app;

void pw_ui_render(pw_app *app);
void pw_ui_on_click(pw_app *app, int x, int y);
void pw_ui_on_key(pw_app *app, uint32_t keysym, const char *text);
void pw_ui_on_scroll(pw_app *app, int dy);

/* ---------------- 文件扫描辅助（device.c 内部用） ---------------- */
typedef struct { char **v; int n, cap; } pw_strlist;
void pw_strlist_add(pw_strlist *l, char *s);
void pw_strlist_free(pw_strlist *l);

#endif /* PW_H */
