// lwall: lua-driven btop-style system monitor wallpaper.
// Universal: auto-detects Wayland (layer-shell: sway/niri/hyprland/...) and
// X11 (i3wm/openbox/...), single binary, same lua plugin API.
// Lua plugin API:
//   bw.width bw.height bw.clear(color) bw.box(x,y,w,h,color)
//   bw.text(str,x,y,fg[,size[,bold]]) bw.bar(x,y,w,h,frac,fg,bg)
//   plugin must define on_frame() called every frame.
#define _GNU_SOURCE
#include <cairo.h>
#include <errno.h>
#include <glib.h>
#include <locale.h>
#include <lua.h>
#include <lualib.h>
#include <lauxlib.h>
#include <pango/pango.h>
#include <pango/pangocairo.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <wayland-client.h>
#include <wayland-util.h>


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

#define FL_BOLD 1
#define FL_ITALIC 2
#define FL_UNDER 4
#define FL_REV 8

#define DEF_FG 0xc8c8c8
#define DEF_BG 0x000000

#define LAYER_BG 0
#define LAYER_BOTTOM 1
#define LAYER_TOP 2
#define ANCHOR_TOP 1
#define ANCHOR_BOTTOM 2
#define ANCHOR_LEFT 4
#define ANCHOR_RIGHT 8

enum { BK_WAYLAND = 0, BK_X11 = 1 };

typedef struct {
  uint32_t cp;
  uint32_t fg, bg;
  uint8_t flags;
} Cell;

static const char *g_cmd = "btop";
static int g_font_size = 12;
static int g_w = 0, g_h = 0, g_x = 0, g_y = 0;
static int g_layer = LAYER_BG;
static int g_backend = BK_WAYLAND;

static int buf_w, buf_h, buf_stride;
static cairo_surface_t *csurf[2]; // cairo image surfaces, one per buffer
static PangoContext *pctx;
static PangoFontDescription *fdesc;
static int cell_w = 8, cell_h = 16;
static int rows, cols;
static int cur_x, cur_y;
static uint32_t cur_fg = DEF_FG, cur_bg = DEF_BG;
static uint8_t cur_flags = 0;
static volatile int dirty = 0;
static GMainLoop *loop;

static lua_State *L;
static cairo_t *g_cr;

static void x11_frame(void);

// ---------------- Wayland backend state ----------------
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

// ---------------- X11 backend state ----------------
static Display *xdpy;
static int xscr;
static Window xwin;
static Pixmap xpix[2];
static GC xgc;
static XImage *ximg;
static int xcur;
static uint8_t *xdata;
static int xdestroyed;

static void col(lua_State *l, int i, double *r, double *g, double *b) {
  unsigned v = (unsigned)luaL_checkinteger(l, i);
  *r = ((v >> 16) & 255) / 255.0;
  *g = ((v >> 8) & 255) / 255.0;
  *b = (v & 255) / 255.0;
}
static int l_clear(lua_State *l) {
  double r, g, b;
  col(l, 1, &r, &g, &b);
  cairo_set_source_rgb(g_cr, r, g, b);
  cairo_paint(g_cr);
  return 0;
}
static int l_box(lua_State *l) {
  double r, g, b;
  cairo_rectangle(g_cr, luaL_checknumber(l, 1), luaL_checknumber(l, 2),
                  luaL_checknumber(l, 3), luaL_checknumber(l, 4));
  col(l, 5, &r, &g, &b);
  cairo_set_source_rgb(g_cr, r, g, b);
  cairo_fill(g_cr);
  return 0;
}
static int l_text(lua_State *l) {
  const char *s = luaL_checkstring(l, 1);
  double x = luaL_checknumber(l, 2), y = luaL_checknumber(l, 3);
  double r, g, b;
  col(l, 4, &r, &g, &b);
  cairo_set_source_rgb(g_cr, r, g, b);
  cairo_move_to(g_cr, x, y);
  cairo_select_font_face(g_cr, "DejaVu Sans Mono", CAIRO_FONT_SLANT_NORMAL,
                         lua_toboolean(l, 6) ? CAIRO_FONT_WEIGHT_BOLD
                                             : CAIRO_FONT_WEIGHT_NORMAL);
  cairo_set_font_size(g_cr, luaL_optnumber(l, 5, 14.0));
  cairo_show_text(g_cr, s);
  return 0;
}

static int l_bar(lua_State *l) {
  double x = luaL_checknumber(l, 1), y = luaL_checknumber(l, 2);
  double w = luaL_checknumber(l, 3), h = luaL_checknumber(l, 4);
  double f = luaL_checknumber(l, 5), r, g, b;
  if (f < 0) f = 0;
  if (f > 1) f = 1;
  col(l, 6, &r, &g, &b);
  cairo_set_source_rgb(g_cr, r * 0.25, g * 0.25, b * 0.25);
  cairo_rectangle(g_cr, x, y, w, h);
  cairo_fill(g_cr);
  col(l, 7, &r, &g, &b);
  cairo_set_source_rgb(g_cr, r, g, b);
  cairo_rectangle(g_cr, x, y, w * f, h);
  cairo_fill(g_cr);
  return 0;
}
static const luaL_Reg bwfn[] = {
    {"clear", l_clear}, {"box", l_box}, {"text", l_text},
    {"bar", l_bar}, {NULL, NULL}};

static void lua_init(const char *script) {
  L = luaL_newstate();
  luaL_openlibs(L);
  luaL_newlib(L, bwfn);
  lua_setglobal(L, "bw");
  if (luaL_dofile(L, script) != LUA_OK) {
    fprintf(stderr, "lwall: %s\n", lua_tostring(L, -1));
    exit(1);
  }
}

// Render one frame of the lua plugin into csurf[idx].
static void draw_into(int idx) {
  cairo_t *cr = cairo_create(csurf[idx]);
  g_cr = cr;
  lua_getglobal(L, "bw");
  lua_pushinteger(L, buf_w);
  lua_setfield(L, -2, "width");
  lua_pushinteger(L, buf_h);
  lua_setfield(L, -2, "height");
  lua_pop(L, 1);
  lua_getglobal(L, "on_frame");
  if (lua_isfunction(L, -1)) {
    if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
      fprintf(stderr, "lwall: on_frame: %s\n", lua_tostring(L, -1));
      lua_pop(L, 1);
    }
  } else
    lua_pop(L, 1);
  cairo_destroy(cr);
}

// Compute font cell metrics (shared by both backends).
static void calc_cells(void) {
  char fs[64];
  snprintf(fs, sizeof(fs), "DejaVu Sans Mono %d", g_font_size);
  fdesc = pango_font_description_from_string(fs);
  PangoFontMap *fm = pango_cairo_font_map_get_default();
  pctx = pango_font_map_create_context(fm);
  PangoFontMetrics *m = pango_context_get_metrics(pctx, fdesc, NULL);
  cell_h = (pango_font_metrics_get_ascent(m) +
            pango_font_metrics_get_descent(m)) /
           PANGO_SCALE;
  pango_font_metrics_unref(m);
  PangoLayout *ml = pango_layout_new(pctx);
  pango_layout_set_font_description(ml, fdesc);
  pango_layout_set_text(ml, "W", 1);
  int mw, mh;
  pango_layout_get_pixel_size(ml, &mw, &mh);
  g_object_unref(ml);
  cell_w = mw > 0 ? mw : 8;
  if (cell_h <= 0)
    cell_h = mh > 0 ? mh : 16;
}

static void finish_bufs_create(void) {
  cols = buf_w / cell_w;
  rows = buf_h / cell_h;
  if (cols < 10 || rows < 5)
    fprintf(stderr, "lwall: warning: surface %dx%d is small (grid %dx%d)\n",
            buf_w, buf_h, cols, rows);
  cur_x = cur_y = 0;
  cur_fg = DEF_FG;
  cur_bg = DEF_BG;
  cur_flags = 0;
  dirty = 1;
  fprintf(stderr, "lwall[%s]: %dx%d px, grid %dx%d (cell %dx%d)\n",
          g_backend == BK_WAYLAND ? "wayland" : "x11", buf_w, buf_h, cols,
          rows, cell_w, cell_h);
}

// ================= Wayland backend =================

static void frame(void) {
  int idx = -1;
  for (int i = 0; i < 2; i++)
    if (buf_free[i]) {
      idx = i;
      break;
    }
  if (idx < 0)
    return;
  buf_free[idx] = 0;
  draw_into(idx);
  wl_surface_attach(surf, bufs[idx], 0, 0);
  wl_surface_damage_buffer(surf, 0, 0, buf_w, buf_h);
  wl_surface_commit(surf);
}
static gboolean tick(gpointer data) {
  (void)data;
  if (g_backend == BK_WAYLAND)
    frame();
  else
    x11_frame();
  if (g_backend == BK_WAYLAND)
    wl_display_flush(dpy);
  else
    XFlush(xdpy);
  return TRUE;
}
static gboolean on_wayland_event(GIOChannel *src, GIOCondition cond,
                                 gpointer data) {
  (void)src;
  (void)data;
  if (cond & (G_IO_ERR | G_IO_HUP)) {
    g_main_loop_quit(loop);
    return FALSE;
  }
  wl_display_dispatch(dpy);
  return TRUE;
}

static void buf_release(void *data, struct wl_buffer *b) {
  (void)data;
  for (int i = 0; i < 2; i++)
    if (bufs[i] == b)
      buf_free[i] = 1;
}

static const struct wl_buffer_listener buf_listener = {buf_release};

static void lsurf_configure(void *data, struct zwlr_layer_surface_v1 *s,
                            uint32_t serial, uint32_t w, uint32_t h) {
  (void)data;
  (void)s;
  zwlr_layer_surface_v1_ack_configure(lsurf, serial);
  fprintf(stderr, "lwall: configure serial=%u w=%u h=%u\n", serial, w, h);
  if (!configured && w > 0 && h > 0) {
    buf_w = w;
    buf_h = h;
    dirty = 1;
  }
  configured = 1;
}

static void lsurf_closed(void *data, struct zwlr_layer_surface_v1 *s) {
  (void)data;
  (void)s;
  g_main_loop_quit(loop);
}

static const struct zwlr_layer_surface_v1_listener lsurf_listener = {
    lsurf_configure, lsurf_closed};

static const struct wl_interface zwlr_layer_surface_v1_interface;
static const struct wl_interface zwlr_layer_shell_v1_interface;
static const struct wl_interface *ls_types[5] = {&zwlr_layer_surface_v1_interface,
                                          NULL, NULL, NULL, NULL};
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
  if (!strcmp(iface, "wl_compositor"))
    compositor = wl_registry_bind(r, name, &wl_compositor_interface,
                                  ver < 5 ? ver : 5);
  else if (!strcmp(iface, "wl_shm"))
    shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
  else if (!strcmp(iface, "zwlr_layer_shell_v1"))
    lshell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface,
                              ver < 4 ? ver : 4);
}

static void reg_remove(void *data, struct wl_registry *r, uint32_t name) {
  (void)data;
  (void)r;
  (void)name;
}

static const struct wl_registry_listener reg_listener = {reg_global,
                                                         reg_remove};

static void wl_destroy_all(void) {
  for (int i = 0; i < 2; i++)
    if (bufs[i]) {
      wl_buffer_destroy(bufs[i]);
      bufs[i] = NULL;
    }
  if (pool) {
    wl_shm_pool_destroy(pool);
    pool = NULL;
  }
  if (shmdata) {
    munmap(shmdata, (size_t)buf_stride * buf_h * 2);
    shmdata = NULL;
  }
  if (shm_fd >= 0) {
    close(shm_fd);
    shm_fd = -1;
  }
  if (lsurf) {
    zwlr_layer_surface_v1_destroy(lsurf);
    lsurf = NULL;
  }
  if (surf) {
    wl_surface_destroy(surf);
    surf = NULL;
  }
  if (lshell) {
    zwlr_layer_shell_v1_destroy(lshell);
    lshell = NULL;
  }
  if (dpy)
    wl_display_disconnect(dpy);
  dpy = NULL;
}

static int wl_bufs_create(void) {
  if (buf_w <= 0 || buf_h <= 0)
    return -1;
  buf_stride = buf_w * 4;
  size_t size = (size_t)buf_stride * buf_h * 2;
  int fd = memfd_create("btopwall", 0);
  if (fd < 0 || ftruncate(fd, size) < 0) {
    perror("memfd");
    return -1;
  }
  shmdata = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (shmdata == MAP_FAILED) {
    perror("mmap");
    close(fd);
    return -1;
  }
  shm_fd = fd;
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
  finish_bufs_create();
  return 0;
}

// Probe wayland: returns 0 and leaves globals bound if usable, else -1.
static int wl_probe(void) {
  dpy = wl_display_connect(NULL);
  if (!dpy)
    return -1;
  registry = wl_display_get_registry(dpy);
  wl_registry_add_listener(registry, &reg_listener, NULL);
  wl_display_dispatch(dpy);
  wl_display_roundtrip(dpy);
  if (!compositor || !shm || !lshell) {
    wl_destroy_all();
    return -1;
  }
  return 0;
}

static int wl_run_setup(void) {
  surf = wl_compositor_create_surface(compositor);
  lsurf = zwlr_layer_shell_v1_get_layer_surface(lshell, surf, NULL, g_layer,
                                                "btopwall");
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
  zwlr_layer_surface_v1_set_keyboard_interactivity(lsurf, 0);
  zwlr_layer_surface_v1_add_listener(lsurf, &lsurf_listener, NULL);
  wl_surface_commit(surf);
  wl_display_flush(dpy);
  while (!configured)
    wl_display_dispatch(dpy);
  return 0;
}

// ================= X11 backend =================
// Default (no -g): fullscreen override-redirect window covering the root
// window (i3wm-style wallpaper layer). With -g WxH+X+Y: small overlay window.
// -l top keeps the overlay raised; otherwise it is lowered above the root.

static gboolean on_x11_event(GIOChannel *src, GIOCondition cond,
                             gpointer data) {
  (void)src;
  (void)data;
  if (cond & (G_IO_ERR | G_IO_HUP)) {
    g_main_loop_quit(loop);
    return FALSE;
  }
  while (XPending(xdpy)) {
    XEvent ev;
    XNextEvent(xdpy, &ev);
    if (ev.type == Expose) {
      XCopyArea(xdpy, xpix[xcur], xwin, xgc, 0, 0, buf_w, buf_h, 0, 0);
      XFlush(xdpy);
    } else if (ev.type == DestroyNotify ||
               (ev.type == ClientMessage &&
                (Atom)ev.xclient.data.l[0] ==
                    XInternAtom(xdpy, "WM_DELETE_WINDOW", False))) {
      xdestroyed = 1;
      g_main_loop_quit(loop);
      return FALSE;
    }
  }
  return TRUE;
}

void x11_frame(void) {
  if (xdestroyed)
    return;
  draw_into(xcur);
  // little-endian: cairo ARGB32 memory (B,G,R,A) == ZPixmap BGRX for depth 24/32
  // the XImage spans both buffers vertically; select the active half via src_y
  XPutImage(xdpy, xpix[xcur], xgc, ximg, 0, xcur * buf_h, 0, 0, buf_w, buf_h);
  XCopyArea(xdpy, xpix[xcur], xwin, xgc, 0, 0, buf_w, buf_h, 0, 0);
  xcur ^= 1;
}

static void x11_destroy_all(void) {
  for (int i = 0; i < 2; i++)
    if (xpix[i]) {
      XFreePixmap(xdpy, xpix[i]);
      xpix[i] = None;
    }
  if (ximg) {
    XDestroyImage(ximg); // also frees xdata
    ximg = NULL;
    xdata = NULL;
  }
  if (xgc) {
    XFreeGC(xdpy, xgc);
    xgc = NULL;
  }
  if (xwin) {
    XDestroyWindow(xdpy, xwin);
    xwin = None;
  }
  if (xdpy) {
    XCloseDisplay(xdpy);
    xdpy = NULL;
  }
}

static int x11_bufs_create(void) {
  if (buf_w <= 0 || buf_h <= 0)
    return -1;
  int depth = DefaultDepth(xdpy, xscr);
  if (depth < 24) {
    fprintf(stderr, "lwall: unsupported visual depth %d (need 24/32)\n", depth);
    return -1;
  }
  buf_stride = buf_w * 4;
  size_t size = (size_t)buf_stride * buf_h * 2;
  xdata = malloc(size);
  if (!xdata) {
    perror("malloc");
    return -1;
  }
  memset(xdata, 0, size);
  // XCreateImage adopts xdata; destroyed via XDestroyImage.
  ximg = XCreateImage(xdpy, DefaultVisual(xdpy, xscr), depth, ZPixmap, 0,
                      (char *)xdata, buf_w, buf_h * 2, 32, buf_stride);
  if (!ximg) {
    fprintf(stderr, "lwall: XCreateImage failed\n");
    free(xdata);
    xdata = NULL;
    return -1;
  }
  for (int i = 0; i < 2; i++) {
    xpix[i] = XCreatePixmap(xdpy, xwin, buf_w, buf_h, depth);
    csurf[i] = cairo_image_surface_create_for_data(
        xdata + (size_t)i * buf_stride * buf_h, CAIRO_FORMAT_ARGB32, buf_w,
        buf_h, buf_stride);
  }
  xcur = 0;
  finish_bufs_create();
  return 0;
}

static int x11_run_setup(void) {
  xscr = DefaultScreen(xdpy);
  Window root = DefaultRootWindow(xdpy);
  int w, h, x, y;
  if (g_w > 0 && g_h > 0) {
    w = g_w;
    h = g_h;
    x = g_x;
    y = g_y;
  } else {
    w = DisplayWidth(xdpy, xscr);
    h = DisplayHeight(xdpy, xscr);
    x = y = 0;
  }
  buf_w = w;
  buf_h = h;

  XSetWindowAttributes swa;
  memset(&swa, 0, sizeof(swa));
  swa.override_redirect = True;
  swa.background_pixel = BlackPixel(xdpy, xscr);
  swa.event_mask = ExposureMask | StructureNotifyMask;
  swa.save_under = False;
  xwin = XCreateWindow(xdpy, root, x, y, w, h, 0, DefaultDepth(xdpy, xscr),
                       InputOutput, DefaultVisual(xdpy, xscr),
                       CWOverrideRedirect | CWBackPixel | CWEventMask |
                           CWSaveUnder,
                       &swa);
  if (!xwin) {
    fprintf(stderr, "lwall: XCreateWindow failed\n");
    return -1;
  }
  // hint desktop type (ignored by WMs for override-redirect, harmless)
  Atom wm_type = XInternAtom(xdpy, "_NET_WM_WINDOW_TYPE", False);
  Atom wm_desk = XInternAtom(xdpy, "_NET_WM_WINDOW_TYPE_DESKTOP", False);
  XChangeProperty(xdpy, xwin, wm_type, XA_ATOM, 32, PropModeReplace,
                  (unsigned char *)&wm_desk, 1);
  xgc = XCreateGC(xdpy, xwin, 0, NULL);
  XSelectInput(xdpy, xwin, ExposureMask | StructureNotifyMask);
  XMapWindow(xdpy, xwin);
  // stacking: top-layer overlay stays raised, wallpaper sinks above root
  if (g_layer == LAYER_TOP)
    XRaiseWindow(xdpy, xwin);
  else
    XLowerWindow(xdpy, xwin);
  XFlush(xdpy);
  return 0;
}

// ================= main =================

int main(int argc, char **argv) {
  const char *script = "lwall.lua";
  setlocale(LC_ALL, "");
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "-c") && i + 1 < argc)
      g_cmd = argv[++i];
    else if (!strcmp(argv[i], "-f") && i + 1 < argc)
      g_font_size = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-l") && i + 1 < argc) {
      if (!strcmp(argv[++i], "bottom"))
        g_layer = LAYER_BOTTOM;
      else if (!strcmp(argv[i], "top"))
        g_layer = LAYER_TOP;
    } else if (!strcmp(argv[i], "-s") && i + 1 < argc) {
      script = argv[++i];
    } else if (!strcmp(argv[i], "-g") && i + 1 < argc) {
      int x, y;
      if (sscanf(argv[++i], "%dx%d+%d+%d", &g_w, &g_h, &x, &y) == 4) {
        g_x = x;
        g_y = y;
      }
    }
  }

  // Backend auto-detection: prefer wayland (layer-shell), fallback to X11.
  if (wl_probe() == 0) {
    g_backend = BK_WAYLAND;
    fprintf(stderr, "lwall: wayland layer-shell backend\n");
    if (wl_run_setup() < 0)
      return 1;
  } else {
    xdpy = XOpenDisplay(NULL);
    if (!xdpy) {
      fprintf(stderr, "lwall: no wayland or X11 display available\n");
      return 1;
    }
    g_backend = BK_X11;
    fprintf(stderr, "lwall: X11 backend\n");
    if (x11_run_setup() < 0) {
      x11_destroy_all();
      return 1;
    }
  }

  calc_cells();

  if (g_backend == BK_WAYLAND) {
    if (wl_bufs_create() < 0)
      return 1;
  } else {
    if (x11_bufs_create() < 0) {
      x11_destroy_all();
      return 1;
    }
  }
  lua_init(script);

  if (g_backend == BK_WAYLAND) {
    GIOChannel *wl_ch = g_io_channel_unix_new(wl_display_get_fd(dpy));
    g_io_add_watch(wl_ch, G_IO_IN | G_IO_ERR | G_IO_HUP, on_wayland_event,
                   NULL);
    g_io_channel_unref(wl_ch);
  } else {
    GIOChannel *x_ch =
        g_io_channel_unix_new(ConnectionNumber(xdpy));
    g_io_add_watch(x_ch, G_IO_IN | G_IO_ERR | G_IO_HUP, on_x11_event, NULL);
    g_io_channel_unref(x_ch);
  }

  g_timeout_add(80, tick, NULL);

  loop = g_main_loop_new(NULL, FALSE);
  if (g_backend == BK_WAYLAND)
    frame();
  else
    x11_frame();
  if (g_backend == BK_WAYLAND)
    wl_display_flush(dpy);
  else
    XFlush(xdpy);
  g_main_loop_run(loop);

  // cleanup
  for (int i = 0; i < 2; i++)
    if (csurf[i])
      cairo_surface_destroy(csurf[i]);
  if (g_backend == BK_WAYLAND)
    wl_destroy_all();
  else
    x11_destroy_all();
  pango_font_description_free(fdesc);
  g_object_unref(pctx);
  return 0;
}
