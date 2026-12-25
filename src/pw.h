#ifndef PW_H
#define PW_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <sys/types.h>
#include <wayland-client.h>

struct zxdg_decoration_manager_v1;
struct zxdg_toplevel_decoration_v1;
struct pw_model_caps;   /* 型号能力数据库条目（modeldb.h） */

/* ---------------- 配色：运行时主题（F2 切换深浅色） ----------------
   原来是一组编译期宏，只能深色。改成主题表后可以切换，
   深色用低饱和暖灰避免塑料感，浅色用暖白纸张质感。 */
typedef struct {
    uint32_t bg;        /* 窗口底色 */
    uint32_t panel;     /* 侧栏 / 分区 */
    uint32_t panel2;    /* 卡片 / 悬浮层 */
    uint32_t panel3;    /* 输入框 / 进度槽 / 封面占位 */
    uint32_t hover;     /* 行悬停 */
    uint32_t sel;       /* 行选中 */
    uint32_t accent;    /* 强调色 */
    uint32_t accent2;   /* 强调色深一档（填充块） */
    uint32_t text;      /* 主文本 */
    uint32_t text_dim;  /* 次要文本 */
    uint32_t text_dark; /* 最弱文本 */
    uint32_t green, red, gold;
    uint32_t line;      /* 分隔线 */
} pw_theme;

extern const pw_theme pw_theme_dark;
extern const pw_theme pw_theme_light;

/* 可选配色预设（第 0 项为深色，第 1 项为浅色，其后为强调色变体） */
#define PW_THEME_PRESETS 8
extern const char *const pw_theme_names[PW_THEME_PRESETS];
extern const uint32_t pw_theme_accents[PW_THEME_PRESETS];
extern const uint32_t pw_theme_accents2[PW_THEME_PRESETS];

#define PW_BG          (g_theme->bg)
#define PW_PANEL       (g_theme->panel)
#define PW_PANEL2      (g_theme->panel2)
#define PW_PANEL3      (g_theme->panel3)
#define PW_HOVER       (g_theme->hover)
#define PW_SEL         (g_theme->sel)
#define PW_ACCENT      (g_theme->accent)
#define PW_ACCENT2     (g_theme->accent2)
#define PW_TEXT        (g_theme->text)
#define PW_TEXT_DIM    (g_theme->text_dim)
#define PW_TEXT_DARK   (g_theme->text_dark)
#define PW_GREEN       (g_theme->green)
#define PW_RED         (g_theme->red)
#define PW_GOLD        (g_theme->gold)
#define PW_LINE        (g_theme->line)

/* 当前主题指针（ui.c 定义），启动时指向 dark，F2 切换 */
extern const pw_theme *g_theme;
/* 说明书：在浏览器打开索尼官方帮助指南（按型号查 modeldb，未命中落到检索页） */
void pw_open_official_guide(const char *model);
/* 型号能力：按型号取能力条目（modeldb，永不返回 NULL）；查询前会惰性 init */
const struct pw_model_caps *pw_model_caps_for(const char *model);

/* 持久化：~/.config/powernwz/theme（预设名 dark/light/... 或 custom:#RRGGBB,#RRGGBB） */
int  pw_theme_load(void);
void pw_theme_save(const char *name);
int  pw_theme_index(void);       /* 当前主题在 pw_themes[] 中的下标 */
int  pw_theme_count(void);
const char *pw_theme_name(int i);
uint32_t pw_theme_accent(int i);
void pw_theme_set(int i);        /* 切换主题并持久化 */
void pw_theme_set_custom(uint32_t accent, uint32_t accent2);
int  pw_theme_is_light(void);
void pw_theme_toggle_base(void);  /* 保留当前强调色，切换深/浅底并持久化 */
void pw_invalidate_main(void);    /* main.c：标记主窗口需要重绘 */
void pw_theme_derive(pw_theme *out, int base_light, uint32_t accent, uint32_t accent2);
int  pw_theme_parse_hex(const char *s, uint32_t *out);

/* ---------------- 几何 ---------------- */
#define WIN_W 1180
#define WIN_H 760
#define HEADER_H 76
#define SIDEBAR_W 232
#define NOWPLAY_H 104
#define ROW_H 52
#define ITEM_H 60                 /* 行高 76 -> 60：一屏多放 3 首 */
#define ROW_PAD 6                 /* 行内上下留白，实际行块 = ITEM_H - ROW_PAD */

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
/* 带字重的绘制/测量：weight 0=Regular 1=Medium 2=Bold（小字用 Regular，避免中文发糊） */
int pw_font_draw_w(pw_font *f, uint32_t *px, int stride, int W, int H,
                   pw_rect clip, int x, int y, const char *text, int size, uint32_t color, int weight);
void pw_font_measure_w(pw_font *f, const char *text, int size, int *w, int *h, int weight);
/* 单行截断到 maxw 像素，结果写入 out（含 …） */
void pw_font_ellipsize(pw_font *f, const char *text, int size, int maxw, char *out, size_t outsz);
void pw_font_ellipsize_w(pw_font *f, const char *text, int size, int maxw, char *out, size_t outsz, int weight);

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
/* 裁切源图一块正方形区域再等比缩放到 dst，带圆角裁剪 */
void pw_blit_rgba_crop(pw_canvas *c, const uint8_t *src, int sw, int sh,
                       int sx, int sy, int ss, pw_rect dst);

/* ---------------- 图标（内嵌 Lucide PNG，见 icons.c） ----------------
   图标是白色描边 + 透明底，绘制时按 alpha 上色，因此同一张图可染任意颜色。 */
typedef enum {
    PW_IC_PLAY=0, PW_IC_PAUSE, PW_IC_SKIP_BACK, PW_IC_SKIP_FORWARD,
    PW_IC_SEARCH, PW_IC_VOLUME, PW_IC_SETTINGS, PW_IC_REFRESH,
    PW_IC_BOOK, PW_IC_PODCAST, PW_IC_SPARKLE, PW_IC_COUNT
} pw_icon_id;

void pw_icons_init(void);
void pw_icons_free(void);
/* 以 color 着色绘制图标，dst 为逻辑坐标矩形 */
void pw_draw_icon(pw_canvas *c, pw_icon_id id, pw_rect dst, uint32_t color);

/* 应用 logo（assets/logo.svg 渲染并内嵌，见 logo.c） */
void pw_logo_init(void);
void pw_logo_free(void);
void pw_draw_logo(pw_canvas *c, pw_rect dst);

/* 播客节目（同一文件夹下的一组单集） */
struct pw_track;   /* 前向声明：pw_track 定义在下方 */
typedef struct pw_show {
    char *name;          /* 节目名 = 父目录名 */
    struct pw_track **episodes;
    int nepisodes;
    uint8_t *cover;      /* 节目封面：取首集封面，惰性解码 */
    int cover_w, cover_h;
    bool cover_ok;
} pw_show;

/* ---------------- 曲目/歌词 ---------------- */
typedef struct pw_track {
    char *path;        /* 绝对路径 */
    char *filename;    /* 不带扩展名 */
    char *title;
    char *artist;
    char *album;
    char *genre;
    int   duration_ms; /* 来自 ID3 TLEN 或 ffprobe，0=未知 */
    char *lrc_path;    /* 同名 .lrc */
    /* 封面缩略图（列表用）：惰性解码，解码后缓存在结构内，不重复解码 */
    uint8_t *cover;    /* RGBA，可能为 NULL */
    int      cover_w, cover_h;
    bool     cover_ok; /* 已尝试解码（成功或失败） */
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
typedef enum { CAT_ALL=0, CAT_MUSIC, CAT_PODCAST, CAT_RECENT, CAT_FAVORITE, CAT_SENSEME, CAT_COUNT } pw_category;

typedef struct {
    char *root;                /* 挂载点（本机媒体库时为媒体库路径） */
    bool connected;            /* 设备当前是否挂载 */
    bool local;                /* 正在展示本机媒体库（设备未连接时的离线来源） */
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
    /* 播客按节目（父目录名）分组：PODCASTS/节目名/*.mp3。
       无子目录的散装文件归到"未分类"。 */
    int npodcast_shows;
    pw_show *podcast_shows;
    pw_track **recent;
    int nrecent;
} pw_device;

pw_device *pw_device_scan(const char *root);
/* 扫描本机媒体库（离线时的来源）：目录名不区分大小写，兼容 music/ 与 MUSIC/、Podcast/ 与 PODCASTS/ */
pw_device *pw_device_scan_library(const char *root);
void pw_device_free(pw_device *d);
bool pw_device_is_mounted(const char *root);

/* ---------------- 音频（ffplay 子进程） ---------------- */typedef struct {
    pw_track **queue;
    int nqueue, cap;
    int cur;                 /* 当前索引 */
    bool playing;
    int  position_ms;        /* 播放位置估算 */
    int  volume;             /* 0..100 */
    bool volume_pending;     /* 新流启动后待应用音量 */
    pid_t pid;               /* ffplay 进程 */
    pid_t parent_pid;        /* 创建时的父进程 pid，用于 PDEATHSIG 竞态校验 */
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
void pw_audio_stop(pw_audio *a);   /* 立即终止 ffplay 并置为停止（用于退出/切换来源） */
void pw_audio_toggle(pw_audio *a);
void pw_audio_next(pw_audio *a);
void pw_audio_prev(pw_audio *a);
void pw_audio_seek(pw_audio *a, int ms);
void pw_audio_set_volume(pw_audio *a, int v);
void pw_audio_tick(pw_audio *a, int dt_ms);
pw_track *pw_audio_current(pw_audio *a);
void pw_audio_load_cover(pw_audio *a, pw_track *t);

/* ---------------- 曲目封面（列表缩略图，惰性解码并缓存到 pw_track） ---------------- */
/* 解码并缓存指定尺寸的封面缩略图；失败返回 NULL（会置 cover_ok，不会重复尝试） */
const uint8_t *pw_track_cover(pw_track *t, int size, int *w, int *h);
void pw_track_cover_free(pw_track *t);

/* ---------------- 封面后台解码器 ----------------
   渲染路径绝不做 I/O：未就绪就画占位并入队，后台线程串行解码后回填。
   ffmpeg 解一张封面约 0.7s，必须离开渲染线程，否则滚动会卡成幻灯片。 */
void pw_cover_pool_start(void);
void pw_cover_pool_stop(void);
/* 清空待解码队列（设备重扫/释放曲目前必须调用，避免 use-after-free） */
void pw_cover_pool_flush(void);
/* 取走已完成解码计数，>0 表示需要刷新一帧 */
int pw_cover_drain_ready(void);
/* 请求异步解码（已就绪/已入队则直接返回）；线���安全 */
void pw_cover_request(pw_track *t);
/* 只查缓存，绝不阻塞解码：就绪返回像素，未就绪返回 NULL */
const uint8_t *pw_cover_peek(pw_track *t, int *w, int *h);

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
/* 共享的 Wayland 连接与全局对象：主窗口与设置窗口共用一份 */
typedef struct {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_output *output;
    int scale;
    struct wl_seat *seat;
    struct wl_pointer *pointer;      /* 与 seat 一起只创建一次，事件按 surface 路由 */
    struct wl_keyboard *keyboard;
    struct wl_data_device *data_device;
    void *focus;                     /* 当前拥有键盘焦点的窗口（wl.c 内部用） */
    void *pointer_focus;             /* 当前指针所在窗口：与键盘焦点必须分开，否则鼠标会点到别的窗口 */
    struct xdg_wm_base *wm_base;
    struct zxdg_decoration_manager_v1 *decor_manager;
    struct wl_data_device_manager *dnd_manager;
    struct xkb_context *xkb_ctx;
    struct xkb_keymap *keymap;
    struct xkb_state *xkb_state;
} pw_display;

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
    /* 拖拽接收（input 由 pw_display 共享） */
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
    pw_display *disp;        /* 共享连接的宿主 */
    void *priv;              /* wl.c 私有：每窗口独立的 shm 池 */
    int mouse_x, mouse_y;
    int pending_btn;         /* 1=按下待处理 */
    bool mouse_down;         /* 左键当前是否按住（用于滑块拖动） */
    uint32_t pending_key;    /* xkb keysym */
    char pending_text[64];
    /* callback */
    struct wl_callback *frame_cb;
} pw_window;

pw_display *pw_display_create(void);
void pw_display_destroy(pw_display *d);
pw_window *pw_window_create(pw_display *d, int w, int h);
void pw_window_destroy(pw_window *w);
void pw_window_poll(pw_window *w);       /* 处理待处理事件（非阻塞） */
void pw_window_dispatch(pw_window *w);   /* wl_display_dispatch（阻塞到事件） */
void pw_window_commit(pw_window *w);
void pw_window_set_title(pw_window *w, const char *title);
bool pw_window_resize(pw_window *w, int nw, int nh);
int pw_wl_scroll_delta(pw_window *w);   /* 取走并清零累计滚动格数 */
char *pw_wl_take_drop(pw_window *w);    /* 取走并清空拖入的 URI 列表（malloc，或 NULL） */

/* ---------------- UI ---------------- */
typedef enum {
    UI_FOCUS_NONE=0, UI_FOCUS_SEARCH, UI_FOCUS_LIST
} pw_focus;

typedef struct {
    pw_window *win;
    pw_device *dev;
    char device_root[1024];  /* 设备挂载点（离线时自动改用本机媒体库） */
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
    bool show_settings;      /* 设置独立窗口是否打开 */
    pw_window *settings_win; /* 设置窗口 */
    char lib_edit[512];      /* 设置窗口媒体库路径编辑缓冲 */
    bool focus_lib_edit;
    bool cursor_visible;     /* 输入框光标闪烁状态 */
    int64_t cursor_toggle;   /* 上次翻转时间(ms) */
    char color_edit[16];     /* 设置窗口强调色十六进制编辑缓冲 */
    bool focus_color_edit;
    int  theme_sel;          /* 当前选中的配色预设下标，-1=自定义 */
    bool auto_transcode;
    bool show_manual;        /* 说明书面板 */
    int  manual_total;
    int  manual_index;
    int  manual_scroll;
    bool dragging_seek;
    int  drag_seek_x;
    int  hover;              /* 当前 hover 的控制 id，0=无 */
    int  show_index;         /* 播客：当前进入的节目下标，-1=节目列表 */
    float view_fade;         /* 视图切换淡入进度 0..1，渲染时叠一层不透明度递减的层 */
    int  fade_tick;          /* 淡入开始的时刻（ms，now_ms），0=未在淡入 */
    float scroll_from;       /* 滚动缓动：目标值 */
    int  sm_channel;         /* SenseMe：当前进入的频道下标，-1=频道列表 */
    bool sm_dirty;           /* SenseMe：曲库或分析结果变化，频道成员需重算 */
    bool studio_show;        /* 音乐工作室窗口是否打开 */
    pw_window *studio_win;   /* 音乐工作室独立窗口 */
} pw_app;

/* 重新扫描媒体来源：设备在线用设备，离线用设置里的本机媒体库 */
void pw_reload_media(pw_app *app, bool reset_selection);

void pw_ui_render(pw_app *app);
void pw_ui_on_click(pw_app *app, int x, int y);
void pw_ui_on_key(pw_app *app, uint32_t keysym, const char *text);
void pw_ui_on_scroll(pw_app *app, int dy);

/* 设置独立窗口（settings.c） */
void pw_settings_open(pw_app *app);
void pw_settings_close(pw_app *app);
int  pw_settings_is_open(pw_app *app);
void pw_settings_render(pw_app *app);
void pw_settings_on_click(pw_app *app, int x, int y);
void pw_settings_on_key(pw_app *app, uint32_t sym, const char *text);
void pw_settings_on_scroll(pw_app *app, int dy);

/* 音乐工作室独立窗口（studio_ui.c） */
void pw_studio_ui_open(pw_app *app);
void pw_studio_ui_close(pw_app *app);
int  pw_studio_ui_is_open(pw_app *app);
void pw_studio_ui_render(pw_app *app);
void pw_studio_ui_on_click(pw_app *app, int x, int y);
void pw_studio_ui_on_key(pw_app *app, uint32_t sym, const char *text);
void pw_studio_ui_on_scroll(pw_app *app, int dy);
void pw_studio_ui_set_source(const char *path, const char *artist, const char *title);
int  pw_studio_ui_editing(void);   /* 工作室输入框是否有键盘焦点（驱动光标闪烁） */
void pw_studio_ui_tick(pw_app *app);   /* 主循环每帧调用：回收预览进程，预览结束时恢复主播放 */

/* ---------------- 文件扫描辅助（device.c 内部用） ---------------- */
typedef struct { char **v; int n, cap; } pw_strlist;
void pw_strlist_add(pw_strlist *l, char *s);
void pw_strlist_free(pw_strlist *l);

#endif /* PW_H */
