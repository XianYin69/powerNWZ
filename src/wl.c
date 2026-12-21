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
    int sc = w->scale > 0 ? w->scale : 1;
    int stride = w->width * sc * 4;
    size_t sz = (size_t)stride * (w->height * sc);
    for (int i = 0; i < 2; i++) {
        pw_buf *b = &s->bufs[i];
        b->shm_fd = -1;
        char name[] = "/powerwalkman-shm-XXXXXX";
        int fd = memfd_create(name + 1, MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (fd < 0) { shm_destroy(s); return NULL; }
        if (ftruncate(fd, (off_t)sz) != 0) { close(fd); shm_destroy(s); return NULL; }
        void *data = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) { close(fd); shm_destroy(s); return NULL; }
        struct wl_shm_pool *pool = wl_shm_create_pool(w->shm, fd, (int32_t)sz);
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

/* ------------ keyboard ------------ */
static void keyboard_keymap(void *data, struct wl_keyboard *kb, uint32_t format, int32_t fd, uint32_t size) {
    pw_window *w = data;
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
    char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (map == MAP_FAILED) { close(fd); return; }
    close(fd);
    w->keymap = xkb_keymap_new_from_string(w->xkb_ctx, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, size);
    if (w->keymap) w->xkb_state = xkb_state_new(w->keymap);
}
static void keyboard_enter(void *data, struct wl_keyboard *kb, uint32_t serial,
                           struct wl_surface *surface, struct wl_array *keys) {
    (void)data; (void)kb; (void)serial; (void)surface; (void)keys;
}
static void keyboard_leave(void *data, struct wl_keyboard *kb, uint32_t serial, struct wl_surface *surface) {
    (void)data; (void)kb; (void)serial; (void)surface;
}
static void keyboard_key(void *data, struct wl_keyboard *kb, uint32_t serial, uint32_t time,
                         uint32_t key, uint32_t state) {
    pw_window *w = data;
    (void)kb; (void)serial; (void)time;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED || !w->xkb_state) return;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(w->xkb_state, key + 8);
    w->pending_key = sym;
    char buf[64];
    int n = xkb_state_key_get_utf8(w->xkb_state, key + 8, buf, sizeof(buf));
    if (n > 0) { buf[n < 63 ? n : 63] = 0; snprintf(w->pending_text, sizeof(w->pending_text), "%s", buf); }
    else w->pending_text[0] = 0;
}
static void keyboard_modifiers(void *data, struct wl_keyboard *kb, uint32_t serial,
                               uint32_t mods_depressed, uint32_t mods_latched,
                               uint32_t mods_locked, uint32_t group) {
    pw_window *w = data;
    (void)kb; (void)serial;
    if (!w->xkb_state) return;
    xkb_state_update_mask(w->xkb_state, mods_depressed, mods_latched, mods_locked, 0, 0, group);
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

/* ------------ pointer ------------ */
static void pointer_enter(void *data, struct wl_pointer *p, uint32_t serial,
                          struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy) {
    (void)data; (void)p; (void)serial; (void)surface;
    pw_window *w = data;
    w->mouse_x = wl_fixed_to_int(sx);
    w->mouse_y = wl_fixed_to_int(sy);
}
static void pointer_leave(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *surface) {
    (void)data; (void)p; (void)serial; (void)surface;
}
static void pointer_motion(void *data, struct wl_pointer *p, uint32_t time, wl_fixed_t sx, wl_fixed_t sy) {
    pw_window *w = data;
    (void)p; (void)time;
    w->mouse_x = wl_fixed_to_int(sx);
    w->mouse_y = wl_fixed_to_int(sy);
}
static void pointer_button(void *data, struct wl_pointer *p, uint32_t serial, uint32_t time,
                           uint32_t button, uint32_t state) {
    pw_window *w = data;
    (void)p; (void)serial; (void)time;
    if (button == BTN_LEFT && state == WL_POINTER_BUTTON_STATE_PRESSED) w->pending_btn = 1;
}
/* 用专用字段记录滚动累加 */
static int g_scroll_delta = 0;
static bool g_have_value120 = false;
static void pointer_axis(void *data, struct wl_pointer *p, uint32_t time, uint32_t axis, wl_fixed_t value) {
    (void)data; (void)p; (void)time; (void)axis; (void)value;
    /* 滚动由 axis_value120 / axis_discrete 处理，避免重复计数 */
}
static void pointer_frame(void *data, struct wl_pointer *p) { (void)data; (void)p; }
static void pointer_axis_source(void *data, struct wl_pointer *p, uint32_t source) { (void)data; (void)p; (void)source; }
static void pointer_axis_stop(void *data, struct wl_pointer *p, uint32_t time, uint32_t axis) { (void)data; (void)p; (void)time; (void)axis; }
static void pointer_axis_discrete(void *data, struct wl_pointer *p, uint32_t axis, int32_t discrete) {
    (void)data; (void)p; (void)axis;
    if (!g_have_value120) g_scroll_delta += discrete;
}
static void pointer_axis_value120(void *data, struct wl_pointer *p, uint32_t axis, int32_t value120) {
    (void)data; (void)p; (void)axis;
    g_have_value120 = true;
    g_scroll_delta += value120 > 0 ? 1 : -1;
}
static void pointer_axis_rel_dir(void *data, struct wl_pointer *p, uint32_t axis, uint32_t dir) {
    (void)data; (void)p; (void)axis; (void)dir;
}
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
    .axis_value120 = pointer_axis_value120,
    .axis_relative_direction = pointer_axis_rel_dir,
};

/* ------------ 拖拽接收（wl_data_device） ------------ */
static void data_offer_offer(void *data, struct wl_data_offer *offer, const char *mime) {
    pw_window *w = data;
    if (strcmp(mime, "text/uri-list") == 0) {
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
    pw_window *w = data;
    (void)dd;
    w->dnd_offer = id;
    w->dnd_has_uri = false;
    wl_data_offer_add_listener(id, &data_offer_listener, w);
}
static void data_device_enter(void *data, struct wl_data_device *dd, uint32_t serial,
                              struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y,
                              struct wl_data_offer *id) {
    pw_window *w = data;
    (void)dd; (void)surface;
    w->dnd_x = wl_fixed_to_int(x); w->dnd_y = wl_fixed_to_int(y);
    if (id) {
        w->dnd_offer = id;
        /* 接受 copy 动作 */
        if (w->dnd_offer) wl_data_offer_set_actions(w->dnd_offer,
                WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY,
                WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
    }
    (void)serial;
}
static void data_device_leave(void *data, struct wl_data_device *dd) {
    pw_window *w = data;
    (void)dd;
    w->dnd_has_uri = false;
}
static void data_device_motion(void *data, struct wl_data_device *dd, uint32_t time,
                               wl_fixed_t x, wl_fixed_t y) {
    pw_window *w = data;
    (void)dd; (void)time;
    w->dnd_x = wl_fixed_to_int(x); w->dnd_y = wl_fixed_to_int(y);
}
static void data_device_drop(void *data, struct wl_data_device *dd) {
    pw_window *w = data;
    (void)dd;
    if (!w->dnd_offer || !w->dnd_has_uri) return;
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
    pw_window *w = d;
    (void)o;
    if (scale >= 1 && scale <= 4) w->scale = scale;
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
    pw_window *w = data;
    if (strcmp(name, "wl_compositor") == 0)
        w->compositor = wl_registry_bind(reg, id, &wl_compositor_interface, 4);
    else if (strcmp(name, "wl_output") == 0) {
        if (!w->output) {
            w->output = wl_registry_bind(reg, id, &wl_output_interface, 3);
            wl_output_add_listener(w->output, &output_listener, w);
        }
    }
    else if (strcmp(name, "wl_shm") == 0)
        w->shm = wl_registry_bind(reg, id, &wl_shm_interface, 1);
    else if (strcmp(name, "wl_seat") == 0)
        w->seat = wl_registry_bind(reg, id, &wl_seat_interface, 7);
    else if (strcmp(name, "xdg_wm_base") == 0)
        w->wm_base = wl_registry_bind(reg, id, &xdg_wm_base_interface, 3);
    else if (strcmp(name, "wl_data_device_manager") == 0)
        w->dnd_manager = wl_registry_bind(reg, id, &wl_data_device_manager_interface, 3);
    else if (strcmp(name, "zxdg_decoration_manager_v1") == 0)
        w->decor_manager = wl_registry_bind(reg, id, &zxdg_decoration_manager_v1_interface, 1);
}
static void registry_remove(void *data, struct wl_registry *reg, uint32_t id) {
    (void)data; (void)reg; (void)id;
}
static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_remove,
};

/* shm 区域指针（挂在 window 上但不暴露在头文件的私有字段里，用一个全局映射） */
static pw_shm *g_shm = NULL;
static pw_window *g_wl_window = NULL;

pw_window *pw_window_create(int width, int height) {
    pw_window *w = calloc(1, sizeof(*w));
    if (!w) return NULL;
    w->display = wl_display_connect(NULL);
    if (!w->display) { free(w); return NULL; }
    w->registry = wl_display_get_registry(w->display);
    wl_registry_add_listener(w->registry, &registry_listener, w);
    wl_display_roundtrip(w->display);
    if (!w->compositor || !w->shm || !w->seat || !w->wm_base) {
        fprintf(stderr, "缺少 Wayland 全局对象: compositor=%p shm=%p seat=%p xdg_wm_base=%p\n",
                (void*)w->compositor, (void*)w->shm, (void*)w->seat, (void*)w->wm_base);
        pw_window_destroy(w);
        return NULL;
    }
    w->xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    xdg_wm_base_add_listener(w->wm_base, &xdg_wm_base_listener, w);

    w->keyboard = wl_seat_get_keyboard(w->seat);
    if (w->keyboard) wl_keyboard_add_listener(w->keyboard, &keyboard_listener, w);
    w->pointer = wl_seat_get_pointer(w->seat);
    if (w->pointer) wl_pointer_add_listener(w->pointer, &pointer_listener, w);
    if (w->dnd_manager) {
        w->data_device = wl_data_device_manager_get_data_device(w->dnd_manager, w->seat);
        if (w->data_device) wl_data_device_add_listener(w->data_device, &data_device_listener, w);
    }
    wl_display_roundtrip(w->display);

    w->surface = wl_compositor_create_surface(w->compositor);
    w->xdg_surface = xdg_wm_base_get_xdg_surface(w->wm_base, w->surface);
    xdg_surface_add_listener(w->xdg_surface, &xdg_surface_listener, w);
    w->toplevel = xdg_surface_get_toplevel(w->xdg_surface);
    xdg_toplevel_add_listener(w->toplevel, &xdg_toplevel_listener, w);
    /* 请求 KWin 画系统标题栏与边框（服务端装饰） */
    if (w->decor_manager) {
        w->decor = zxdg_decoration_manager_v1_get_toplevel_decoration(w->decor_manager, w->toplevel);
        if (w->decor)
            zxdg_toplevel_decoration_v1_set_mode(w->decor, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }
    pw_window_set_title(w, "powerWALKMAN");
    xdg_toplevel_set_min_size(w->toplevel, 760, 520);

    if (w->scale < 1) w->scale = 1;
    w->width = width; w->height = height;   /* 逻辑尺寸 */
    w->canvas.scale = w->scale;
    w->canvas.w = width * w->scale;
    w->canvas.h = height * w->scale;
    w->canvas.stride = w->canvas.w;
    w->canvas.px = calloc((size_t)w->canvas.w * w->canvas.h, sizeof(uint32_t));
    if (!w->canvas.px) { pw_window_destroy(w); return NULL; }
    wl_surface_set_buffer_scale(w->surface, w->scale);

    g_shm = shm_create(w);
    if (!g_shm) { pw_window_destroy(w); return NULL; }
    g_wl_window = w;
    wl_surface_commit(w->surface);
    wl_display_roundtrip(w->display);
    return w;
}

void pw_window_destroy(pw_window *w) {
    if (!w) return;
    free(w->canvas.px);
    free(w->dnd_uri_text);
    if (g_shm) { shm_destroy(g_shm); g_shm = NULL; }
    if (w->data_device) wl_data_device_release(w->data_device);
    if (w->decor) zxdg_toplevel_decoration_v1_destroy(w->decor);
    if (w->keyboard) wl_keyboard_release(w->keyboard);
    if (w->pointer) wl_pointer_release(w->pointer);
    if (w->xkb_state) xkb_state_unref(w->xkb_state);
    if (w->keymap) xkb_keymap_unref(w->keymap);
    if (w->xkb_ctx) xkb_context_unref(w->xkb_ctx);
    if (w->toplevel) xdg_toplevel_destroy(w->toplevel);
    if (w->xdg_surface) xdg_surface_destroy(w->xdg_surface);
    if (w->surface) wl_surface_destroy(w->surface);
    if (w->registry) wl_registry_destroy(w->registry);
    if (w->display) wl_display_disconnect(w->display);
    if (g_wl_window == w) g_wl_window = NULL;
    free(w);
}

void pw_window_set_title(pw_window *w, const char *title) {
    xdg_toplevel_set_title(w->toplevel, title);
    xdg_toplevel_set_app_id(w->toplevel, "powerwalkman");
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
    pw_buf *b = shm_next(g_shm);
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
    if (g_shm) { shm_destroy(g_shm); g_shm = NULL; }
    free(w->canvas.px);
    w->width = nw; w->height = nh;
    w->canvas.scale = s;
    w->canvas.w = nw * s; w->canvas.h = nh * s; w->canvas.stride = nw * s;
    w->canvas.px = calloc((size_t)w->canvas.w * w->canvas.h, sizeof(uint32_t));
    if (!w->canvas.px) return false;
    g_shm = shm_create(w);
    if (!g_shm) return false;
    w->need_resize = false;
    return true;
}

int pw_wl_scroll_delta(void) {
    int d = g_scroll_delta;
    g_scroll_delta = 0;
    return d;
}

char *pw_wl_take_drop(void) {
    if (!g_wl_window) return NULL;
    char *s = g_wl_window->dnd_uri_text;
    g_wl_window->dnd_uri_text = NULL;
    return s;
}
