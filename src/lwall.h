#ifndef LWALL_H
#define LWALL_H

#include <cairo.h>
#include <glib.h>
#include <stdint.h>
#include <stdio.h>

extern int g_verbose;
#define LW_VLOG(...) do { if (g_verbose) fprintf(stderr, __VA_ARGS__); } while (0)

#define LAYER_BG 0
#define LAYER_BOTTOM 1
#define LAYER_TOP 2
#define LAYER_OVERLAY 3

enum { BK_WAYLAND = 0, BK_X11 = 1 };

typedef enum {
  LW_INPUT_MOTION = 1,
  LW_INPUT_PRESS,
  LW_INPUT_RELEASE,
  LW_INPUT_SCROLL,
  LW_INPUT_KEY_DOWN,
  LW_INPUT_KEY_UP,
} LwallInputType;

typedef struct {
  LwallInputType type;
  double x, y;
  int button;
  uint32_t key;
  double dx, dy;
  uint32_t mods;
} LwallInput;

extern const char *g_cmd;
extern int g_font_size;
extern int g_w, g_h, g_x, g_y;
extern int g_layer;
extern int g_backend;
extern int g_interval;
extern int g_interactive;
extern int g_keys;
extern int g_nav;
extern int g_global_keys;
extern int g_workspace;
extern int g_workspace_active;
extern double g_zoom;
extern double g_render_scale;
extern int g_throttle_raf;
extern int buf_w, buf_h, buf_stride;
extern cairo_surface_t *csurf[2];
extern GMainLoop *loop;

double lwall_font_scale(void);
void lwall_finish_bufs(void);

typedef struct {
  const char *name;
  int own_window;
  int (*init)(const char *path);
  void (*render)(cairo_t *cr);
  int (*needs_frame)(void);  // optional: return 0 to skip this tick entirely
  void (*input)(const LwallInput *ev);
  int (*control)(const char *cmd);  // optional IPC command
  void (*shutdown)(void);
} LwallPlugin;

const LwallPlugin *lwall_plugin_lua(void);
const LwallPlugin *lwall_plugin_web(void);
const LwallPlugin *lwall_plugin_for_file(const char *path);
extern const LwallPlugin *g_plugin;
void lwall_dispatch_input(const LwallInput *ev);

int wl_button_to_gdk(uint32_t button);
int wl_probe(void);
int wl_setup(void);
int wl_buffers(void);
void wl_cleanup(void);
gboolean wl_event(GIOChannel *src, GIOCondition cond, gpointer data);
void wl_frame(void);
void wl_flush(void);
int wl_fd(void);

void x11_refresh_root(void);
void x11_set_workspace_visible(gboolean visible);
void x11_release_root_delayed(void);
gboolean x11_refresh_timeout(gpointer data);
int x11_setup(void);
int x11_buffers(void);
void x11_cleanup(void);
gboolean x11_event(GIOChannel *src, GIOCondition cond, gpointer data);
void x11_frame(void);
void x11_flush(void);
int x11_fd(void);

#endif
