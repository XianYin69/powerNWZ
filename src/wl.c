#include "pw.h"
#include "xdg-shell-client-protocol.h"
#include "xdg-decoration-client-protocol.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <errno.h>
#include <xkbcommon/xkbcommon.h>
#include <wayland-version.h>
#include <linux/input-event-codes.h>
#include <fcntl.h>

/* ------------ shm 缓冲池：双缓冲 ------------ */
typedef struct {
    struct wl_buffer *buffer;
    void *data;
    size_t size;
    int shm_fd;
    bool busy;                 /* 是否被 wayland 占用（需等待 release） */
} pw_buf;

typedef struct {
    pw_window *w;
    pw_buf bufs[2];
    int cur;
} pw_shm;

static void buffer_release(void *data, struct wl_buffer *buffer) {
    pw_buf *b = data;
    b->busy = false;
}
static const struct wl_buffer_listener buffer_listener = { .release = buffer_release };

static void shm_destroy(pw_shm *s) {
    for (int i = 0; i < 2; i++) {
        if (s->bufs[i].buffer) wl_buffer_destroy(s->bufs[i].buffer);
        if (s->bufs[i].data && s->bufs[i].data != MAP_FAILED) munmap(s->bufs[i].data, s->bufs[i].size);
        if (s->bufs[i].shm_fd >= 0) close(s->bufs[i].shm_fd);
    }
    free(s);
}

static pw_buf *shm_next(pw_shm *s) {
    /* 优先选空闲的 buffer；若都忙，用当前（可能 tearing，但不卡 UI） */
    for (int i = 0; i < 2; i++) {
        int idx = (s->cur + 1 + i) % 2;
        if (!s->bufs[idx].busy) { s->cur = idx; return &s->bufs[idx]; }
    }
    s->cur = (s->cur + 1) % 2;
    return &s->bufs[s->cur];
}

static pw_shm *shm_create(pw_window *w) {
    pw_shm *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->w = w;
    if (!w->disp || !w->disp->shm) { free(s); return NULL; }
    int sc = w->scale > 0 ? w->scale : 1;
    int stride = w->width * sc * 4;
    size_t sz = (size_t)stride * (w->height * sc);
    for (int i = 0; i < 2; i++) {
        pw_buf *b = &s->bufs[i];
        b->shm_fd = -1;
        char name[] = "/powernwz-shm-XXXXXX";
        int fd = memfd_create(name + 1, MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (fd < 0) { shm_destroy(s); return NULL; }
        if (ftruncate(fd, (off_t)sz) != 0) { close(fd); shm_destroy(s); return NULL; }
        void *data = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) { close(fd); shm_destroy(s); return NULL; }
        struct wl_shm_pool *pool = wl_shm_create_pool(w->disp->shm, fd, (int32_t)sz);
        if (!pool) { munmap(data, sz); close(fd); shm_destroy(s); return NULL; }
        b->buffer = wl_shm_pool_create_buffer(pool, 0, w->width * sc, w->height * sc, stride, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        if (!b->buffer) { munmap(data, sz); close(fd); shm_destroy(s); return NULL; }
        wl_buffer_add_listener(b->buffer, &buffer_listener, b);
        b->data = data; b->size = sz; b->shm_fd = fd; b->busy = false;
    }
    return s;
}

/* ------------ xdg_wm_base ping ------------ */
static void xdg_wm_base_ping(void *data, struct xdg_wm_base *base, uint32_t serial) {
    (void)data;
    xdg_wm_base_pong(base, serial);
}
static const struct xdg_wm_base_listener xdg_wm_base_listener = { .ping = xdg_wm_base_ping };

/* ------------ xdg_surface configure ------------ */
static void xdg_surface_configure(void *data, struct xdg_surface *xs, uint32_t serial) {
    pw_window *w = data;
    xdg_surface_ack_configure(xs, serial);
    w->configured = true;
}
static const struct xdg_surface_listener xdg_surface_listener = { .configure = xdg_surface_configure };

static void xdg_toplevel_configure(void *data, struct xdg_toplevel *t,
                                   int32_t width, int32_t height, struct wl_array *states) {
    pw_window *w = data;
    (void)t;
    bool max = false;
    for (size_t i = 0; i + sizeof(uint32_t) <= states->size; i += sizeof(uint32_t)) {
        uint32_t st;
        memcpy(&st, (char *)states->data + i, sizeof(st));
        if (st == XDG_TOPLEVEL_STATE_MAXIMIZED) { max = true; break; }
    }
    w->maximized = max;
    if (width > 0 && height > 0 &&
        (width != w->width || height != w->height)) {
        w->pending_w = width; w->pending_h = height;
        w->need_resize = true;
    }
}
static void xdg_toplevel_close(void *data, struct xdg_toplevel *t) {
    pw_window *w = data;
    (void)t;
    w->closed = true;
}
static const struct xdg_toplevel_listener xdg_toplevel_listener = {
    .configure = xdg_toplevel_configure,
    .close = xdg_toplevel_close,
};

/* ------------ keyboard（display 层共享一份，按 focus 路由） ------------ */
static void keyboard_keymap(void *data, struct wl_keyboard *kb, uint32_t format, int32_t fd, uint32_t size) {
    pw_display *d = data;
    (void)kb;
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
    if (size <= 1) { close(fd); return; }
    char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (map == MAP_FAILED) { close(fd); return; }
    close(fd);
    if (d->keymap) { munmap(map, size); return; }
    d->keymap = xkb_keymap_new_from_string(d->xkb_ctx, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, size);
    if (d->keymap) d->xkb_state = xkb_state_new(d->keymap);
}
static void keyboard_enter(void *data, struct wl_keyboard *kb, uint32_t serial,
                           struct wl_surface *surface, struct wl_array *keys) {
    pw_display *d = data;
    (void)kb; (void)serial; (void)keys;
    d->focus = surface ? wl_surface_get_user_data(surface) : NULL;
}
static void keyboard_leave(void *data, struct wl_keyboard *kb, uint32_t serial, struct wl_surface *surface) {
    pw_display *d = data;
    (void)kb; (void)serial; (void)surface;
    d->focus = NULL;
}
static void keyboard_key(void *data, struct wl_keyboard *kb, uint32_t serial, uint32_t time,
                         uint32_t key, uint32_t state) {
    pw_display *d = data;
    (void)kb; (void)serial; (void)time;
    pw_window *w = (pw_window *)d->focus;
    if (!w || state != WL_KEYBOARD_KEY_STATE_PRESSED || !d->xkb_state) return;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(d->xkb_state, key + 8);
    w->pending_key = sym;
    char buf[64];
    int n = xkb_state_key_get_utf8(d->xkb_state, key + 8, buf, sizeof(buf));
    if (n > 0) { buf[n < 63 ? n : 63] = 0; snprintf(w->pending_text, sizeof(w->pending_text), "%s", buf); }
    else w->pending_text[0] = 0;
}
static void keyboard_modifiers(void *data, struct wl_keyboard *kb, uint32_t serial,
                               uint32_t mods_depressed, uint32_t mods_latched,
                               uint32_t mods_locked, uint32_t group) {
    pw_display *d = data;
    (void)kb; (void)serial;
    if (!d->xkb_state) return;
    xkb_state_update_mask(d->xkb_state, mods_depressed, mods_latched, mods_locked, 0, 0, group);
}
static void keyboard_repeat_info(void *data, struct wl_keyboard *kb, int32_t rate, int32_t delay) {
    (void)data; (void)kb; (void)rate; (void)delay;
}
static const struct wl_keyboard_listener keyboard_listener = {
    .keymap = keyboard_keymap,
    .enter = keyboard_enter,
    .leave = keyboard_leave,
    .key = keyboard_key,
    .modifiers = keyboard_modifiers,
    .repeat_info = keyboard_repeat_info,
};

/* ------------ pointer（同上，按 enter 的 surface 路由） ------------ */
static pw_window *surface_window(struct wl_surface *s) {
    return s ? (pw_window *)wl_surface_get_user_data(s) : NULL;
}
static void pointer_enter(void *data, struct wl_pointer *p, uint32_t serial,
                          struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy) {
    pw_display *d = data;
    (void)p; (void)serial;
    pw_window *w = surface_window(surface);
    d->pointer_focus = (void *)w;
    if (w) { w->mouse_x = wl_fixed_to_int(sx); w->mouse_y = wl_fixed_to_int(sy); }
}
static void pointer_leave(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *surface) {
    pw_display *d = data;
    (void)p; (void)serial; (void)surface;
    d->pointer_focus = NULL;
}
static void pointer_motion(void *data, struct wl_pointer *p, uint32_t time, wl_fixed_t sx, wl_fixed_t sy) {
    pw_display *d = data;
    (void)p; (void)time;
    pw_window *w = (pw_window *)d->pointer_focus;
    if (w) { w->mouse_x = wl_fixed_to_int(sx); w->mouse_y = wl_fixed_to_int(sy); }
}
static void pointer_button(void *data, struct wl_pointer *p, uint32_t serial, uint32_t time,
                           uint32_t button, uint32_t state) {
    pw_display *d = data;
    (void)p; (void)serial; (void)time;
    pw_window *w = (pw_window *)d->pointer_focus;
    if (w && button == BTN_LEFT) {
        w->mouse_down = (state == WL_POINTER_BUTTON_STATE_PRESSED);
        if (w->mouse_down) w->pending_btn = 1;
    }
}
/* 用专用字段记录滚动累加。
   一帧（wl_pointer.frame）内各 compositor 可能只发其中一种：
   - 老型连续事件 axis(value)，值以 10 为步长（1 格滚轮）；
   - v5+ axis_discrete(+axis)；
   - v8+ axis_value120。
   按「每帧只采纳优先级最高的那种」处理，且不跨帧粘滞，避免互相屏蔽。 */
static pw_window *g_axis_window = NULL;
static int g_scroll_delta = 0;
/* 本帧已采纳的滚动来源优先级：0=无 1=axis 2=discrete 3=value120 */
static int g_axis_pick = 0;
static wl_fixed_t g_axis_acc = 0;

static void scroll_frame_reset(void) {
    g_axis_pick = 0;
    g_axis_acc = 0;
}
static void scroll_window_reset(pw_window *w) {
    if (g_axis_window != w) { g_axis_window = w; g_scroll_delta = 0; scroll_frame_reset(); }
}

static void pointer_axis(void *data, struct wl_pointer *p, uint32_t time, uint32_t axis, wl_fixed_t value) {
    pw_display *d = data;
    (void)p; (void)time;
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    scroll_window_reset(d->pointer_focus);
    if (!d->pointer_focus) return;
    /* 仅在更高优先级来源未出现时采纳；累加后按 10/格 折算成格数 */
    if (g_axis_pick > 1) return;
    g_axis_pick = 1;
    g_axis_acc += value;
}
static void pointer_frame(void *data, struct wl_pointer *p) {
    (void)data; (void)p;
    /* 帧结束：若本帧只有连续 axis 事件，在这里折算成格数 */
    if (g_axis_pick == 1) {
        double v = wl_fixed_to_double(g_axis_acc);
        int steps = (int)(v / 10.0);
        if (steps == 0 && v != 0) steps = v > 0 ? 1 : -1;  /* 不足一格也给一格，避免"滚了没反应" */
        g_scroll_delta += steps;
    }
    scroll_frame_reset();
}
static void pointer_axis_source(void *data, struct wl_pointer *p, uint32_t source) {
    (void)data; (void)p; (void)source;
    scroll_frame_reset();
}
static void pointer_axis_stop(void *data, struct wl_pointer *p, uint32_t time, uint32_t axis) {
    (void)data; (void)p; (void)time; (void)axis;
}
static void pointer_axis_discrete(void *data, struct wl_pointer *p, uint32_t axis, int32_t discrete) {
    pw_display *d = data;
    (void)p;
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    scroll_window_reset(d->pointer_focus);
    if (!d->pointer_focus) return;
    if (g_axis_pick >= 3) return;   /* value120 已采纳 */
    if (g_axis_pick != 2) {         /* 首次采纳 discrete：清掉本帧待定的连续值 */
        g_axis_pick = 2;
        g_axis_acc = 0;
    }
    g_scroll_delta += discrete;
}
#if WAYLAND_VERSION_MAJOR > 1 || (WAYLAND_VERSION_MAJOR == 1 && WAYLAND_VERSION_MINOR >= 21)
static void pointer_axis_value120(void *data, struct wl_pointer *p, uint32_t axis, int32_t value120) {
    pw_display *d = data;
    (void)p;
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    scroll_window_reset(d->pointer_focus);
    if (!d->pointer_focus) return;
    if (g_axis_pick != 3) { g_axis_pick = 3; g_axis_acc = 0; }
    /* value120 单位是 1/120 格，高精度滚轮会给出 15/30 等值 */
    if (value120 > 0) g_scroll_delta += (value120 + 60) / 120;
    else if (value120 < 0) g_scroll_delta -= ((-value120) + 60) / 120;
    if (value120 != 0 && g_scroll_delta == 0) g_scroll_delta += value120 > 0 ? 1 : -1;
}
#endif
#if WAYLAND_VERSION_MAJOR > 1 || (WAYLAND_VERSION_MAJOR == 1 && WAYLAND_VERSION_MINOR >= 23)
static void pointer_axis_rel_dir(void *data, struct wl_pointer *p, uint32_t axis, uint32_t dir) {
    (void)data; (void)p; (void)axis; (void)dir;
}
#endif
static const struct wl_pointer_listener pointer_listener = {
    .enter = pointer_enter,
    .leave = pointer_leave,
    .motion = pointer_motion,
    .button = pointer_button,
    .axis = pointer_axis,
    .frame = pointer_frame,
    .axis_source = pointer_axis_source,
    .axis_stop = pointer_axis_stop,
    .axis_discrete = pointer_axis_discrete,
#if WAYLAND_VERSION_MAJOR > 1 || (WAYLAND_VERSION_MAJOR == 1 && WAYLAND_VERSION_MINOR >= 21)
    .axis_value120 = pointer_axis_value120,
#endif
#if WAYLAND_VERSION_MAJOR > 1 || (WAYLAND_VERSION_MAJOR == 1 && WAYLAND_VERSION_MINOR >= 23)
    .axis_relative_direction = pointer_axis_rel_dir,
#endif
};

/* ------------ 拖拽接收（wl_data_device，display 层共享一份） ------------ */
static void data_offer_offer(void *data, struct wl_data_offer *offer, const char *mime) {
    pw_display *d = data;
    pw_window *w = (pw_window *)d->pointer_focus;
    if (w && strcmp(mime, "text/uri-list") == 0) {
        w->dnd_offer = offer;
        w->dnd_has_uri = true;
    }
}
static void data_offer_source_actions(void *data, struct wl_data_offer *offer, uint32_t a) { (void)data; (void)offer; (void)a; }
static void data_offer_action(void *data, struct wl_data_offer *offer, uint32_t a) { (void)data; (void)offer; (void)a; }
static const struct wl_data_offer_listener data_offer_listener = {
    .offer = data_offer_offer,
    .source_actions = data_offer_source_actions,
    .action = data_offer_action,
};

static void data_device_offer(void *data, struct wl_data_device *dd, struct wl_data_offer *id) {
    pw_display *d = data;
    pw_window *w = (pw_window *)d->pointer_focus;
    (void)dd;
    if (!w) return;
    w->dnd_offer = id;
    w->dnd_has_uri = false;
    wl_data_offer_add_listener(id, &data_offer_listener, d);
}
static void data_device_enter(void *data, struct wl_data_device *dd, uint32_t serial,
                              struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y,
                              struct wl_data_offer *id) {
    pw_display *d = data;
    (void)dd; (void)serial;
    pw_window *w = surface_window(surface);
    d->pointer_focus = (void *)w;
    if (!w) return;
    w->dnd_x = wl_fixed_to_int(x); w->dnd_y = wl_fixed_to_int(y);
    if (id) {
        w->dnd_offer = id;
        /* 接受 copy 动作 */
        if (w->dnd_offer) wl_data_offer_set_actions(w->dnd_offer,
                WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY,
                WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
    }
}
static void data_device_leave(void *data, struct wl_data_device *dd) {
    pw_display *d = data;
    pw_window *w = (pw_window *)d->pointer_focus;
    (void)dd;
    if (w) w->dnd_has_uri = false;
}
static void data_device_motion(void *data, struct wl_data_device *dd, uint32_t time,
                               wl_fixed_t x, wl_fixed_t y) {
    pw_display *d = data;
    pw_window *w = (pw_window *)d->pointer_focus;
    (void)dd; (void)time;
    if (w) { w->dnd_x = wl_fixed_to_int(x); w->dnd_y = wl_fixed_to_int(y); }
}
static void data_device_drop(void *data, struct wl_data_device *dd) {
    pw_display *d = data;
    pw_window *w = (pw_window *)d->pointer_focus;
    (void)dd;
    if (!w || !w->dnd_offer || !w->dnd_has_uri) return;
    int fds[2];
    if (pipe(fds) != 0) return;
    wl_data_offer_receive(w->dnd_offer, "text/uri-list", fds[1]);
    close(fds[1]);
    wl_display_flush(w->display);
    /* 非阻塞读取（compositor 通常立刻写；读不到就放弃） */
    char buf[16384];
    size_t total = 0;
    ssize_t n;
    while (total < sizeof(buf) - 1 && (n = read(fds[0], buf + total, sizeof(buf) - 1 - total)) > 0) {
        total += (size_t)n;
    }
    close(fds[0]);
    buf[total] = 0;
    free(w->dnd_uri_text);
    w->dnd_uri_text = NULL;
    if (total > 0) w->dnd_uri_text = pw_strdup(buf);
    wl_data_offer_finish(w->dnd_offer);
    wl_data_offer_destroy(w->dnd_offer);
    w->dnd_offer = NULL;
    w->dnd_has_uri = false;
}
static void data_device_selection(void *data, struct wl_data_device *dd, struct wl_data_offer *id) {
    (void)data; (void)dd;
    if (id) wl_data_offer_destroy(id);
}
static const struct wl_data_device_listener data_device_listener = {
    .data_offer = data_device_offer,
    .enter = data_device_enter,
    .leave = data_device_leave,
    .motion = data_device_motion,
    .drop = data_device_drop,
    .selection = data_device_selection,
};

/* ------------ wl_output（HiDPI scale） ------------ */
static pw_window *g_wl_window = NULL;   /* 最近创建的窗口：output_scale 回调用 */
static void output_geometry(void *d, struct wl_output *o, int32_t x, int32_t y,
                            int32_t physical_w, int32_t physical_h, int32_t subpixel,
                            const char *make, const char *model, int32_t transform) {
    (void)d; (void)o; (void)x; (void)y; (void)physical_w; (void)physical_h;
    (void)subpixel; (void)make; (void)model; (void)transform;
}
static void output_mode(void *d, struct wl_output *o, uint32_t flags,
                        int32_t w, int32_t h, int32_t refresh) {
    (void)d; (void)o; (void)flags; (void)w; (void)h; (void)refresh;
}
static void output_done(void *d, struct wl_output *o) { (void)d; (void)o; }
static void output_scale(void *d, struct wl_output *o, int32_t scale) {
    pw_display *disp = d;
    pw_window *w = g_wl_window;
    (void)disp;
    (void)o;
    if (scale >= 1 && scale <= 4) {
        disp->scale = scale;
        if (w) w->scale = scale;
    }
}
static void output_name(void *d, struct wl_output *o, const char *name) { (void)d; (void)o; (void)name; }
static void output_description(void *d, struct wl_output *o, const char *desc) { (void)d; (void)o; (void)desc; }
static const struct wl_output_listener output_listener = {
    .geometry = output_geometry,
    .mode = output_mode,
    .done = output_done,
    .scale = output_scale,
    .name = output_name,
    .description = output_description,
};

/* ------------ registry ------------ */
static void registry_global(void *data, struct wl_registry *reg, uint32_t id,
                            const char *name, uint32_t version) {
    (void)version;
    pw_display *d = data;
    if (strcmp(name, "wl_compositor") == 0)
        d->compositor = wl_registry_bind(reg, id, &wl_compositor_interface, 4);
    else if (strcmp(name, "wl_output") == 0) {
        if (!d->output) {
            d->output = wl_registry_bind(reg, id, &wl_output_interface, 3);
            wl_output_add_listener(d->output, &output_listener, d);
        }
    }
    else if (strcmp(name, "wl_shm") == 0)
        d->shm = wl_registry_bind(reg, id, &wl_shm_interface, 1);
    else if (strcmp(name, "wl_seat") == 0)
        d->seat = wl_registry_bind(reg, id, &wl_seat_interface, 7);
    else if (strcmp(name, "xdg_wm_base") == 0)
        d->wm_base = wl_registry_bind(reg, id, &xdg_wm_base_interface, 3);
    else if (strcmp(name, "wl_data_device_manager") == 0)
        d->dnd_manager = wl_registry_bind(reg, id, &wl_data_device_manager_interface, 3);
    else if (strcmp(name, "zxdg_decoration_manager_v1") == 0)
        d->decor_manager = wl_registry_bind(reg, id, &zxdg_decoration_manager_v1_interface, 1);
}
static void registry_remove(void *data, struct wl_registry *reg, uint32_t id) {
    (void)data; (void)reg; (void)id;
}
static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_remove,
};

/* shm 区域指针（挂在 window 上但不暴露在头文件的私有字段里，用一个全局映射） */
/* 每个窗口一份 shm 池；Display / 全局对象由 app 共享，见 pw_display_create */
typedef struct {
    pw_shm *shm;
} pw_win_priv;

/* 建立共享 Wayland display：创建第二个窗口时复用同一个连接与全局对象 */
pw_display *pw_display_create(void) {
    pw_display *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->display = wl_display_connect(NULL);
    if (!d->display) { free(d); return NULL; }
    d->registry = wl_display_get_registry(d->display);
    wl_registry_add_listener(d->registry, &registry_listener, d);
    wl_display_roundtrip(d->display);
    if (!d->compositor || !d->shm || !d->seat || !d->wm_base) {
        fprintf(stderr, "缺少 Wayland 全局对象: compositor=%p shm=%p seat=%p xdg_wm_base=%p\n",
                (void*)d->compositor, (void*)d->shm, (void*)d->seat, (void*)d->wm_base);
        wl_registry_destroy(d->registry);
        wl_display_disconnect(d->display);
        free(d);
        return NULL;
    }
    d->xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    xdg_wm_base_add_listener(d->wm_base, &xdg_wm_base_listener, d);
    /* seat 只取一次：两个窗口各取一次会让 compositor 把同一点击发给两个对象 */
    d->keyboard = wl_seat_get_keyboard(d->seat);
    if (d->keyboard) wl_keyboard_add_listener(d->keyboard, &keyboard_listener, d);
    d->pointer = wl_seat_get_pointer(d->seat);
    if (d->pointer) wl_pointer_add_listener(d->pointer, &pointer_listener, d);
    if (d->dnd_manager) {
        d->data_device = wl_data_device_manager_get_data_device(d->dnd_manager, d->seat);
        if (d->data_device) wl_data_device_add_listener(d->data_device, &data_device_listener, d);
    }
    wl_display_roundtrip(d->display);
    return d;
}

void pw_display_destroy(pw_display *d) {
    if (!d) return;
    if (d->data_device) wl_data_device_release(d->data_device);
    if (d->keyboard) wl_keyboard_release(d->keyboard);
    if (d->pointer) wl_pointer_release(d->pointer);
    if (d->xkb_state) xkb_state_unref(d->xkb_state);
    if (d->keymap) xkb_keymap_unref(d->keymap);
    if (d->xkb_ctx) xkb_context_unref(d->xkb_ctx);
    if (d->registry) wl_registry_destroy(d->registry);
    if (d->display) wl_display_disconnect(d->display);
    free(d);
}

pw_window *pw_window_create(pw_display *d, int width, int height) {
    if (!d) return NULL;
    pw_window *w = calloc(1, sizeof(*w));
    if (!w) return NULL;
    w->disp = d;
    w->display = d->display;   /* 共享连接：poll/dispatch 直接用这个 */
    w->priv = calloc(1, sizeof(pw_win_priv));
    if (!w->priv) { free(w); return NULL; }
    /* 让 registry/output 的回调拿到当前窗口（创建时只需 scale） */
    g_wl_window = w;

    w->surface = wl_compositor_create_surface(d->compositor);
    /* 让输入回调按 surface 找到对应窗口 */
    wl_surface_set_user_data(w->surface, w);
    w->xdg_surface = xdg_wm_base_get_xdg_surface(d->wm_base, w->surface);
    xdg_surface_add_listener(w->xdg_surface, &xdg_surface_listener, w);
    w->toplevel = xdg_surface_get_toplevel(w->xdg_surface);
    xdg_toplevel_add_listener(w->toplevel, &xdg_toplevel_listener, w);
    /* 请求 KWin 画系统标题栏与边框（服务端装饰） */
    if (d->decor_manager) {
        w->decor = zxdg_decoration_manager_v1_get_toplevel_decoration(d->decor_manager, w->toplevel);
        if (w->decor)
            zxdg_toplevel_decoration_v1_set_mode(w->decor, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }
    pw_window_set_title(w, "powerNWZ");

    w->scale = d->scale > 0 ? d->scale : 1;
    w->width = width; w->height = height;   /* 逻辑尺寸 */
    w->canvas.scale = w->scale;
    w->canvas.w = width * w->scale;
    w->canvas.h = height * w->scale;
    w->canvas.stride = w->canvas.w;
    w->canvas.px = calloc((size_t)w->canvas.w * w->canvas.h, sizeof(uint32_t));
    if (!w->canvas.px) { pw_window_destroy(w); return NULL; }
    wl_surface_set_buffer_scale(w->surface, w->scale);

    ((pw_win_priv*)w->priv)->shm = shm_create(w);
    if (!((pw_win_priv*)w->priv)->shm) { pw_window_destroy(w); return NULL; }
    wl_surface_commit(w->surface);
    wl_display_roundtrip(d->display);
    return w;
}

void pw_window_destroy(pw_window *w) {
    if (!w) return;
    free(w->canvas.px);
    free(w->dnd_uri_text);
    pw_win_priv *priv = w->priv;
    if (priv) {
        if (priv->shm) shm_destroy(priv->shm);
        free(priv);
    }
    if (w->decor) zxdg_toplevel_decoration_v1_destroy(w->decor);
    if (w->toplevel) xdg_toplevel_destroy(w->toplevel);
    if (w->xdg_surface) xdg_surface_destroy(w->xdg_surface);
    if (w->surface) wl_surface_destroy(w->surface);
    if (g_wl_window == w) g_wl_window = NULL;
    free(w);
}

void pw_window_set_title(pw_window *w, const char *title) {
    xdg_toplevel_set_title(w->toplevel, title);
    xdg_toplevel_set_app_id(w->toplevel, "powernwz");
}

void pw_window_poll(pw_window *w) {
    wl_display_dispatch_pending(w->display);
}

void pw_window_dispatch(pw_window *w) {
    wl_display_dispatch(w->display);
}

/* 把 canvas 像素拷贝到 shm buffer 并提交。
   canvas 是 0xAARRGGBB（内存小端 => B,G,R,A），wl_shm ARGB8888 期望内存为 B,G,R,A — 一致。 */
void pw_window_commit(pw_window *w) {
    pw_win_priv *priv = w->priv;
    pw_buf *b = shm_next(priv->shm);
    memcpy(b->data, w->canvas.px, (size_t)w->canvas.stride * w->canvas.h * 4);
    b->busy = true;
    wl_surface_attach(w->surface, b->buffer, 0, 0);
    wl_surface_damage(w->surface, 0, 0, w->canvas.w, w->canvas.h);
    wl_surface_commit(w->surface);
    wl_display_flush(w->display);
}

bool pw_window_resize(pw_window *w, int nw, int nh) {
    if (nw <= 0 || nh <= 0) return false;
    int s = w->scale > 0 ? w->scale : 1;
    /* 先销毁旧 shm 与 canvas */
    pw_win_priv *priv = w->priv;
    if (priv->shm) { shm_destroy(priv->shm); priv->shm = NULL; }
    free(w->canvas.px);
    w->width = nw; w->height = nh;
    w->canvas.scale = s;
    w->canvas.w = nw * s; w->canvas.h = nh * s; w->canvas.stride = nw * s;
    w->canvas.px = calloc((size_t)w->canvas.w * w->canvas.h, sizeof(uint32_t));
    if (!w->canvas.px) return false;
    priv->shm = shm_create(w);
    if (!priv->shm) return false;
    w->need_resize = false;
    return true;
}

int pw_wl_scroll_delta(pw_window *w) {
    if (g_axis_window != w) return 0;
    int d = g_scroll_delta;
    g_scroll_delta = 0;
    return d;
}

char *pw_wl_take_drop(pw_window *w) {
    if (!w) return NULL;
    char *s = w->dnd_uri_text;
    w->dnd_uri_text = NULL;
    return s;
}
