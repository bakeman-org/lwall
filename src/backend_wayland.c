#define _GNU_SOURCE
#include "lwall.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-util.h>
#include <xkbcommon/xkbcommon.h>

struct zwlr_layer_shell_v1;
struct zwlr_layer_surface_v1;
static const struct wl_interface zwlr_layer_surface_v1_interface;

enum {
  ZWLR_LAYER_SHELL_V1_GET_LAYER_SURFACE = 0,
  ZWLR_LAYER_SHELL_V1_DESTROY = 1,
};
enum {
  ZWLR_LAYER_SURFACE_V1_SET_SIZE = 0,
  ZWLR_LAYER_SURFACE_V1_SET_ANCHOR = 1,
  ZWLR_LAYER_SURFACE_V1_SET_EXCLUSIVE_ZONE = 2,
  ZWLR_LAYER_SURFACE_V1_SET_MARGIN = 3,
  ZWLR_LAYER_SURFACE_V1_SET_KEYBOARD_INTERACTIVITY = 4,
  ZWLR_LAYER_SURFACE_V1_GET_POPUP = 5,
  ZWLR_LAYER_SURFACE_V1_ACK_CONFIGURE = 6,
  ZWLR_LAYER_SURFACE_V1_DESTROY = 7,
};

struct zwlr_layer_surface_v1_listener {
  void (*configure)(void *data, struct zwlr_layer_surface_v1 *s,
                    uint32_t serial, uint32_t width, uint32_t height);
  void (*closed)(void *data, struct zwlr_layer_surface_v1 *s);
};

static inline void zwlr_layer_surface_v1_set_size(
    struct zwlr_layer_surface_v1 *s, int32_t width, int32_t height) {
  wl_proxy_marshal((struct wl_proxy *)s, ZWLR_LAYER_SURFACE_V1_SET_SIZE, width,
                   height);
}
static inline void zwlr_layer_surface_v1_set_anchor(
    struct zwlr_layer_surface_v1 *s, uint32_t anchor) {
  wl_proxy_marshal((struct wl_proxy *)s, ZWLR_LAYER_SURFACE_V1_SET_ANCHOR,
                   anchor);
}
static inline void zwlr_layer_surface_v1_set_exclusive_zone(
    struct zwlr_layer_surface_v1 *s, int32_t zone) {
  wl_proxy_marshal((struct wl_proxy *)s, ZWLR_LAYER_SURFACE_V1_SET_EXCLUSIVE_ZONE,
                   zone);
}
static inline void zwlr_layer_surface_v1_set_margin(
    struct zwlr_layer_surface_v1 *s, int32_t top, int32_t right, int32_t bottom,
    int32_t left) {
  wl_proxy_marshal((struct wl_proxy *)s, ZWLR_LAYER_SURFACE_V1_SET_MARGIN, top,
                   right, bottom, left);
}
static inline void zwlr_layer_surface_v1_set_keyboard_interactivity(
    struct zwlr_layer_surface_v1 *s, uint32_t mode) {
  wl_proxy_marshal((struct wl_proxy *)s,
                   ZWLR_LAYER_SURFACE_V1_SET_KEYBOARD_INTERACTIVITY, mode);
}
static inline void zwlr_layer_surface_v1_ack_configure(
    struct zwlr_layer_surface_v1 *s, uint32_t serial) {
  wl_proxy_marshal((struct wl_proxy *)s, ZWLR_LAYER_SURFACE_V1_ACK_CONFIGURE,
                   serial);
}
static inline void zwlr_layer_surface_v1_add_listener(
    struct zwlr_layer_surface_v1 *s,
    const struct zwlr_layer_surface_v1_listener *l, void *data) {
  wl_proxy_add_listener((struct wl_proxy *)s, (void (**)(void))l, data);
}
static inline void zwlr_layer_surface_v1_destroy(
    struct zwlr_layer_surface_v1 *s) {
  wl_proxy_marshal((struct wl_proxy *)s, ZWLR_LAYER_SURFACE_V1_DESTROY);
}
static inline void zwlr_layer_shell_v1_destroy(struct zwlr_layer_shell_v1 *s) {
  wl_proxy_marshal((struct wl_proxy *)s, ZWLR_LAYER_SHELL_V1_DESTROY);
}
static inline struct zwlr_layer_surface_v1 *zwlr_layer_shell_v1_get_layer_surface(
    struct zwlr_layer_shell_v1 *s, struct wl_surface *surface,
    struct wl_output *output, uint32_t layer, const char *ns) {
  return (struct zwlr_layer_surface_v1 *)wl_proxy_marshal_constructor(
      (struct wl_proxy *)s, ZWLR_LAYER_SHELL_V1_GET_LAYER_SURFACE,
      (const struct wl_interface *)&zwlr_layer_surface_v1_interface, NULL,
      surface, output, layer, ns);
}

#define ANCHOR_TOP 1
#define ANCHOR_BOTTOM 2
#define ANCHOR_LEFT 4
#define ANCHOR_RIGHT 8

static struct wl_display *dpy;
static struct wl_registry *registry;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct zwlr_layer_shell_v1 *lshell;
static struct wl_surface *surf;
static struct zwlr_layer_surface_v1 *lsurf;
static struct wl_shm_pool *pool;
static struct wl_buffer *bufs[2];
static uint8_t *shmdata;
static int shm_fd = -1;
static int buf_free[2] = {1, 1};
static int configured;

static struct wl_seat *seat;
static struct wl_pointer *wpointer;
static struct wl_keyboard *wkeyboard;
static struct xkb_context *xkb_ctx;
static struct xkb_state *xkb_state;
static uint32_t wl_mods;
static double ptr_x, ptr_y;

static void buf_release(void *data, struct wl_buffer *b) {
  (void)data;
  for (int i = 0; i < 2; i++)
    if (bufs[i] == b) {
      buf_free[i] = 1;
      LW_VLOG("lwall[wayland]: buffer %d released\n", i);
    }
}
static const struct wl_buffer_listener buf_listener = {buf_release};

static void lsurf_configure(void *data, struct zwlr_layer_surface_v1 *s,
                            uint32_t serial, uint32_t w, uint32_t h) {
  (void)data; (void)s;
  zwlr_layer_surface_v1_ack_configure(lsurf, serial);
  fprintf(stderr, "lwall: configure serial=%u w=%u h=%u\n", serial, w, h);
  if (!configured && w > 0 && h > 0) {
    buf_w = w;
    buf_h = h;
  }
  configured = 1;
  LW_VLOG("lwall[wayland]: layer surface configured (%ux%u)\n", w, h);
}

static void lsurf_closed(void *data, struct zwlr_layer_surface_v1 *s) {
  (void)data; (void)s;
  fprintf(stderr, "lwall[wayland]: layer surface closed\n");
  if (loop) g_main_loop_quit(loop);
}
static const struct zwlr_layer_surface_v1_listener lsurf_listener = {
    lsurf_configure, lsurf_closed};

static const struct wl_interface zwlr_layer_surface_v1_interface;
static const struct wl_interface zwlr_layer_shell_v1_interface;
static const struct wl_interface *ls_types[5] = {
    &zwlr_layer_surface_v1_interface, NULL, NULL, NULL, NULL};
static const struct wl_message shell_requests[] = {
    {"get_layer_surface", "no?ous", ls_types},
    {"destroy", "", ls_types + 5},
};
static const struct wl_interface zwlr_layer_shell_v1_interface = {
    "zwlr_layer_shell_v1", 4, 2, shell_requests, 0, NULL};
static const struct wl_message layer_surface_requests[] = {
    {"set_size", "uu", ls_types + 1},
    {"set_anchor", "u", ls_types + 1},
    {"set_exclusive_zone", "i", ls_types + 1},
    {"set_margin", "iiii", ls_types + 1},
    {"set_keyboard_interactivity", "u", ls_types + 1},
    {"get_popup", "oo", ls_types + 1},
    {"ack_configure", "u", ls_types + 1},
    {"destroy", "", ls_types + 5},
};
static const struct wl_message layer_surface_events[] = {
    {"configure", "uuu", ls_types + 1},
    {"closed", "", ls_types + 5},
};
static const struct wl_interface zwlr_layer_surface_v1_interface = {
    "zwlr_layer_surface_v1", 4, 8, layer_surface_requests, 2,
    layer_surface_events};

static void reg_global(void *data, struct wl_registry *r, uint32_t name,
                       const char *iface, uint32_t ver) {
  (void)data;
  LW_VLOG("lwall[wayland]: global %u %s v%u\n", name, iface, ver);
  if (!strcmp(iface, "wl_compositor"))
    compositor = wl_registry_bind(r, name, &wl_compositor_interface,
                                  ver < 5 ? ver : 5);
  else if (!strcmp(iface, "wl_shm"))
    shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
  else if (!strcmp(iface, "zwlr_layer_shell_v1"))
    lshell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface,
                              ver < 4 ? ver : 4);
  else if (!strcmp(iface, "wl_seat"))
    // v3 avoids the v4+ `repeat` key event: our listener table (matching the
    // system headers) has no slot for it, so a higher version aborts here.
    seat = wl_registry_bind(r, name, &wl_seat_interface, ver < 3 ? ver : 3);
}
static void reg_remove(void *data, struct wl_registry *r, uint32_t name) {
  (void)data; (void)r; (void)name;
}
static const struct wl_registry_listener reg_listener = {reg_global, reg_remove};

static void ptr_enter(void *d, struct wl_pointer *p, uint32_t serial,
                      struct wl_surface *s, wl_fixed_t sx, wl_fixed_t sy) {
  (void)d; (void)p; (void)serial; (void)s;
  ptr_x = wl_fixed_to_double(sx);
  ptr_y = wl_fixed_to_double(sy);
}
static void ptr_leave(void *d, struct wl_pointer *p, uint32_t serial,
                      struct wl_surface *s) {
  (void)d; (void)p; (void)serial; (void)s;
}
static void ptr_motion(void *d, struct wl_pointer *p, uint32_t time,
                       wl_fixed_t sx, wl_fixed_t sy) {
  (void)d; (void)p; (void)time;
  ptr_x = wl_fixed_to_double(sx);
  ptr_y = wl_fixed_to_double(sy);
  LwallInput in = {0};
  in.type = LW_INPUT_MOTION;
  in.x = ptr_x;
  in.y = ptr_y;
  in.mods = wl_mods;
  lwall_dispatch_input(&in);
}
// evdev button code -> GDK button number (1=left 2=middle 3=right 8=back 9=fwd)
int wl_button_to_gdk(uint32_t button) {
  switch (button) {
    case 272: return 1;
    case 273: return 3;
    case 274: return 2;
    case 275: return 8;
    case 276: return 9;
    default:  return 1;
  }
}

static void ptr_button(void *d, struct wl_pointer *p, uint32_t serial,
                       uint32_t time, uint32_t button, uint32_t state) {
  (void)d; (void)p; (void)serial; (void)time;
  LwallInput in = {0};
  in.mods = wl_mods;
  in.x = ptr_x;
  in.y = ptr_y;
  // Wayland reports evdev button codes; GDK/X11 use 1=left, 2=middle,
  // 3=right, 8=back, 9=forward. Scroll is delivered via wl_pointer.axis,
  // NOT via side-button presses.
  in.button = wl_button_to_gdk(button);
  in.type = state == WL_POINTER_BUTTON_STATE_PRESSED ? LW_INPUT_PRESS
                                                    : LW_INPUT_RELEASE;
  lwall_dispatch_input(&in);
}
static void ptr_axis(void *d, struct wl_pointer *p, uint32_t time,
                     uint32_t axis, wl_fixed_t value) {
  (void)d; (void)p; (void)time;
  LwallInput in = {0};
  in.type = LW_INPUT_SCROLL;
  in.x = ptr_x;
  in.y = ptr_y;
  double v = wl_fixed_to_double(value);
  if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) in.dy = v;
  else in.dx = v;
  in.mods = wl_mods;
  lwall_dispatch_input(&in);
}
static const struct wl_pointer_listener ptr_listener = {
    .enter = ptr_enter, .leave = ptr_leave, .motion = ptr_motion,
    .button = ptr_button, .axis = ptr_axis,
};

static void kbd_keymap(void *d, struct wl_keyboard *k, uint32_t format,
                       int fd, uint32_t size) {
  (void)d; (void)k;
  if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || size == 0) {
    close(fd);
    return;
  }
  char *buf = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
  close(fd);
  if (buf == MAP_FAILED) return;
  if (!xkb_ctx) xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  struct xkb_keymap *km = xkb_keymap_new_from_string(
      xkb_ctx, buf, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
  munmap(buf, size);
  if (!km) return;
  if (xkb_state) xkb_state_unref(xkb_state);
  xkb_state = xkb_state_new(km);
  xkb_keymap_unref(km);
}
static void kbd_enter(void *d, struct wl_keyboard *k, uint32_t serial,
                      struct wl_surface *s, struct wl_array *keys) {
  (void)d; (void)k; (void)serial; (void)s; (void)keys;
}
static void kbd_leave(void *d, struct wl_keyboard *k, uint32_t serial,
                      struct wl_surface *s) {
  (void)d; (void)k; (void)serial; (void)s;
}
static void kbd_key(void *d, struct wl_keyboard *k, uint32_t serial,
                    uint32_t time, uint32_t key, uint32_t state) {
  (void)d; (void)k; (void)serial; (void)time;
  LwallInput in = {0};
  in.type = state == WL_KEYBOARD_KEY_STATE_PRESSED ? LW_INPUT_KEY_DOWN
                                                   : LW_INPUT_KEY_UP;
  if (xkb_state) in.key = xkb_state_key_get_one_sym(xkb_state, key + 8);
  in.mods = wl_mods;
  lwall_dispatch_input(&in);
}
static void kbd_mods(void *d, struct wl_keyboard *k, uint32_t serial,
                     uint32_t depressed, uint32_t latched, uint32_t locked,
                     uint32_t group) {
  (void)d; (void)k; (void)serial;
  if (!xkb_state) return;
  xkb_state_update_mask(xkb_state, depressed, latched, locked, 0, 0, group);
  uint32_t m = xkb_state_serialize_mods(xkb_state, XKB_STATE_MODS_EFFECTIVE);
  wl_mods = ((m & 1u) ? 1u : 0) | ((m & 2u) ? 2u : 0) |
            ((m & 4u) ? 4u : 0) | ((m & 8u) ? 8u : 0);
}
static const struct wl_keyboard_listener kbd_listener = {
    .keymap = kbd_keymap, .enter = kbd_enter, .leave = kbd_leave,
    .key = kbd_key, .modifiers = kbd_mods,
};

static void wl_input_init(void) {
  if (!g_interactive || !seat) return;
  wpointer = wl_seat_get_pointer(seat);
  if (wpointer) wl_pointer_add_listener(wpointer, &ptr_listener, NULL);
  wkeyboard = wl_seat_get_keyboard(seat);
  if (wkeyboard) wl_keyboard_add_listener(wkeyboard, &kbd_listener, NULL);
  LW_VLOG("lwall[wayland]: input listeners pointer=%d keyboard=%d\n",
          wpointer != NULL, wkeyboard != NULL);
}

void wl_cleanup(void) {
  if (wkeyboard) { wl_keyboard_destroy(wkeyboard); wkeyboard = NULL; }
  if (wpointer) { wl_pointer_destroy(wpointer); wpointer = NULL; }
  if (seat) { wl_seat_destroy(seat); seat = NULL; }
  if (xkb_state) { xkb_state_unref(xkb_state); xkb_state = NULL; }
  if (xkb_ctx) { xkb_context_unref(xkb_ctx); xkb_ctx = NULL; }
  for (int i = 0; i < 2; i++)
    if (bufs[i]) { wl_buffer_destroy(bufs[i]); bufs[i] = NULL; }
  if (pool) { wl_shm_pool_destroy(pool); pool = NULL; }
  if (shmdata) {
    munmap(shmdata, (size_t)buf_stride * buf_h * 2);
    shmdata = NULL;
  }
  if (shm_fd >= 0) { close(shm_fd); shm_fd = -1; }
  if (lsurf) { zwlr_layer_surface_v1_destroy(lsurf); lsurf = NULL; }
  if (surf) { wl_surface_destroy(surf); surf = NULL; }
  if (lshell) { zwlr_layer_shell_v1_destroy(lshell); lshell = NULL; }
  if (dpy) wl_display_disconnect(dpy);
  dpy = NULL;
}

int wl_probe(void) {
  dpy = wl_display_connect(NULL);
  if (!dpy) {
    LW_VLOG("lwall[wayland]: no Wayland display\n");
    return -1;
  }
  registry = wl_display_get_registry(dpy);
  wl_registry_add_listener(registry, &reg_listener, NULL);
  wl_display_dispatch(dpy);
  wl_display_roundtrip(dpy);
  if (!compositor || !shm || !lshell) {
    LW_VLOG("lwall[wayland]: missing globals compositor=%d shm=%d "
            "layer_shell=%d\n", compositor != NULL, shm != NULL,
            lshell != NULL);
    wl_cleanup();
    return -1;
  }
  LW_VLOG("lwall[wayland]: display connected\n");
  return 0;
}

int wl_setup(void) {
  surf = wl_compositor_create_surface(compositor);
  lsurf = zwlr_layer_shell_v1_get_layer_surface(lshell, surf, NULL, g_layer,
                                                "lwall");
  if (g_w > 0 && g_h > 0) {
    zwlr_layer_surface_v1_set_size(lsurf, g_w, g_h);
    zwlr_layer_surface_v1_set_anchor(lsurf, ANCHOR_TOP | ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_margin(lsurf, g_y, 0, 0, g_x);
    zwlr_layer_surface_v1_set_exclusive_zone(lsurf, -1);
  } else {
    zwlr_layer_surface_v1_set_anchor(lsurf, ANCHOR_TOP | ANCHOR_BOTTOM |
                                               ANCHOR_LEFT | ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(lsurf, -1);
  }
  // --keys: claim keyboard focus even on background/bottom layer so key
  // presses (space, arrows, ...) reach the web page. Without it, keyboard
  // goes to real windows (st, browser) — safer default.
  int want_kb = g_interactive &&
      (g_keys || g_layer == LAYER_TOP || g_layer == LAYER_OVERLAY);
  LW_VLOG("lwall[wayland]: surface geometry %dx%d+%d+%d keyboard=%d\n",
          g_w, g_h, g_x, g_y, want_kb);
  zwlr_layer_surface_v1_set_keyboard_interactivity(lsurf, want_kb);
  zwlr_layer_surface_v1_add_listener(lsurf, &lsurf_listener, NULL);
  wl_surface_commit(surf);
  wl_display_flush(dpy);
  while (!configured)
    wl_display_dispatch(dpy);
  wl_input_init();
  return 0;
}

int wl_buffers(void) {
  if (buf_w <= 0 || buf_h <= 0) return -1;
  buf_stride = buf_w * 4;
  size_t size = (size_t)buf_stride * buf_h * 2;
  int fd = memfd_create("lwall", 0);
  if (fd < 0 || ftruncate(fd, size) < 0) { perror("memfd"); return -1; }
  shmdata = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (shmdata == MAP_FAILED) {
    perror("mmap");
    close(fd);
    return -1;
  }
  shm_fd = fd;
  LW_VLOG("lwall[wayland]: shm %zux%u stride=%d bytes=%zu fd=%d\n",
          (size_t)buf_w, (unsigned)buf_h, buf_stride, size, fd);
  pool = wl_shm_create_pool(shm, shm_fd, size);
  for (int i = 0; i < 2; i++) {
    bufs[i] = wl_shm_pool_create_buffer(pool, i * buf_stride * buf_h, buf_w,
                                        buf_h, buf_stride,
                                        WL_SHM_FORMAT_ARGB8888);
    wl_buffer_add_listener(bufs[i], &buf_listener, NULL);
    buf_free[i] = 1;
    csurf[i] = cairo_image_surface_create_for_data(
        shmdata + (size_t)i * buf_stride * buf_h, CAIRO_FORMAT_ARGB32, buf_w,
        buf_h, buf_stride);
  }
  return 0;
}

void wl_frame(void) {
  int idx = -1;
  for (int i = 0; i < 2; i++)
    if (buf_free[i]) { idx = i; break; }
  if (idx < 0) {
    LW_VLOG("lwall[wayland]: no free buffer, dropping frame\n");
    return;
  }
  buf_free[idx] = 0;
  LW_VLOG("lwall[wayland]: commit frame via buffer %d\n", idx);
  cairo_t *cr = cairo_create(csurf[idx]);
  if (g_plugin) g_plugin->render(cr);
  cairo_destroy(cr);
  wl_surface_attach(surf, bufs[idx], 0, 0);
  wl_surface_damage_buffer(surf, 0, 0, buf_w, buf_h);
  wl_surface_commit(surf);
}

void wl_flush(void) { wl_display_flush(dpy); }

int wl_fd(void) { return wl_display_get_fd(dpy); }

gboolean wl_event(GIOChannel *src, GIOCondition cond, gpointer data) {
  (void)src; (void)data;
  if (cond & (G_IO_ERR | G_IO_HUP)) {
    fprintf(stderr, "lwall[wayland]: display disconnected (cond=0x%x)\n", cond);
    if (loop) g_main_loop_quit(loop);
    return FALSE;
  }
  wl_display_dispatch(dpy);
  return TRUE;
}
