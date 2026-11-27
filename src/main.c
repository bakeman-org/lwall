#define _GNU_SOURCE
#include "lwall.h"
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "global_keys.h"

int g_verbose = 0;
const char *g_cmd = "btop";
int g_font_size = 12;
int g_w = 0, g_h = 0, g_x = 0, g_y = 0;
int g_layer = LAYER_BG;
int g_backend = BK_WAYLAND;
int g_interval = 1000 / 30;  // 30fps: browser-smooth, sustainable for wallpaper
int g_interactive = 1;
int g_keys = 0;             // --keys: forward keyboard events to the web page
int g_nav = 1;              // --no-nav: disable browser-style back/forward
int g_global_keys = 0;      // --global-keys: libevdev global hotkey capture
double g_zoom = 1.0;
double g_render_scale = 0.75; // 0.75 = 75% native (good CPU savings, minor blur)
int g_throttle_raf = 1;      // ON: gate page rAF to wallpaper fps (big CPU win)
int buf_w, buf_h, buf_stride;
cairo_surface_t *csurf[2];
GMainLoop *loop;

static int env_enabled(const char *name) {
  const char *v = getenv(name);
  return v && *v && strcmp(v, "0") != 0 && g_ascii_strcasecmp(v, "false") != 0;
}

static const char *layer_name(int layer) {
  switch (layer) {
    case LAYER_BG: return "background";
    case LAYER_BOTTOM: return "bottom";
    case LAYER_TOP: return "top";
    default: return "overlay";
  }
}

static void usage(void) {
  fputs(
      "lwall - data-driven wallpaper engine (Wayland / X11, Lua / HTML plugins)\n"
      "\n"
      "Usage: lwall [options]\n"
      "\n"
      "Options:\n"
      "  -s, --script PATH    .lua file, .html file, or web dist directory\n"
      "                       (default: demo.html)\n"
      "  -f, --font SIZE      Base font size (default: 12); scales the whole Lua\n"
      "                       logical canvas by SIZE/12 (bw.width/height shrink)\n"
      "  -g, --geometry GEO   WxH+X+Y window size/position (default: fullscreen)\n"
      "  -l, --layer LAYER    background|bottom|top|overlay (default: background)\n"
      "      --no-interactive  Disable mouse/keyboard forwarding (on by default)\n"
      "  -i, --interactive    Explicitly enable interaction (default)\n"
      "      --fps N          Target frame rate, 1-60 (default: 30)\n"
      "      --zoom N         Web page zoom factor, e.g. 1.5 (default: 1.0)\n"
      "      --render-scale N Web render resolution factor 0.25-1.0 (default: 0.75)\n"
      "                       Lower = less CPU, e.g. 0.6 on a 4K display\n"
      "      --throttle-raf    Throttle requestAnimationFrame to --fps (default: on)\n"
      "      --keys            Forward keyboard events to the web page\n"
      "                       (space, arrows, etc. e.g. to trigger playback)\n"
      "      --no-throttle-raf Disable rAF throttling (unthrottled 60fps page anim)\n"
      "      --no-nav          Disable browser-style back/forward navigation\n"
      "                       (Alt+Left/Right or mouse buttons 8/9)\n"
      "      --global-keys     Capture global keys via libevdev (Alt+Left/Right,\n"
      "                       Ctrl+R, F5, Esc). Needs read access to\n"
      "                       /dev/input/event* (add user to `input` group)\n"
      "  -V, --verbose        Verbose logs: config, input, HTTP, snapshots,\n"
      "                       page errors and WebGL diagnostics\n"
      "                       (also enabled by LWALL_VERBOSE=1)\n"
      "  -h, --help           Show this help and exit\n"
      "  -v, --version        Show version and exit\n"
      "\n"
      "Layers:\n"
      "  background  behind all windows (wallpaper)\n"
      "  bottom      above wallpaper, below most windows\n"
      "  top         above normal windows\n"
      "  overlay     above everything (including fullscreen)\n"
      "  Wayland uses zwlr_layer_shell_v1; X11 raises/lowers the window for\n"
      "  top/overlay versus background/bottom.\n"
      "\n"
      "Lua plugin API (global `bw` table):\n"
      "  bw.width, bw.height, bw.font_size, bw.font_scale\n"
      "  bw.mouse_x, bw.mouse_y, bw.mouse_down   Pointer state (with -i)\n"
      "  bw.clear(color)                      Fill entire surface\n"
      "  bw.box(x,y,w,h,color)                Solid rectangle\n"
      "  bw.roundbox(x,y,w,h,r,color)         Rounded rectangle\n"
      "  bw.line(x1,y1,x2,y2,width,color)     Line\n"
      "  bw.circle(cx,cy,r,color)             Filled circle\n"
      "  bw.gradient(x,y,w,h,c1,c2,vertical)  Linear gradient\n"
      "  bw.text(str,x,y,color[,size[,bold]]) Text (baseline at y, scaled by -f)\n"
      "  bw.bar(x,y,w,h,frac,fg,bg)           Progress bar (frac 0..1)\n"
      "  Define on_frame() to draw each tick. Colors are 0xRRGGBB integers.\n"
      "  Define on_input(e) for input (with -i); e.type is motion|press|\n"
      "  release|scroll|key_down|key_up with x,y,button,key,dx,dy,mods.\n"
      "\n"
      "HTML/CSS/JS plugin:\n"
      "  Point -s at an .html file or a frontend dist directory. lwall serves\n"
      "  it over a local HTTP server and renders it in a real WebKit window\n"
      "  on the desktop layer. No snapshot loop, no per-frame JS injection,\n"
      "  no project-specific hooks: audio, video, fetch and input all behave\n"
      "  like a normal browser page.\n"
      "\n"
      "Examples:\n"
      "  lwall -s ./my-frontend-dist --keys\n"
      "  lwall -s demo.html\n"
      "  lwall -s plugins/lwall-interactive.lua -l top\n"
      "  lwall -s plugins/lwall-dashboard.lua -f 30 -l bottom\n"
      "  lwall -s plugins/lwall-net.lua -g 1200x700+100+80\n",
      stdout);
}

static gboolean tick(gpointer data) {
  (void)data;
  if (g_plugin && g_plugin->needs_frame && !g_plugin->needs_frame())
    return TRUE;
  if (g_backend == BK_WAYLAND) {
    wl_frame();
    wl_flush();
  } else {
    x11_frame();
    x11_flush();
  }
  static gint64 stat_start, stat_frames;
  stat_frames++;
  if (g_verbose) {
    gint64 now = g_get_monotonic_time();
    if (!stat_start) stat_start = now;
    if (now - stat_start >= 5 * G_USEC_PER_SEC) {
      LW_VLOG("lwall: %llu frames in %.1fs (%.1f fps, target %d fps)\n",
              (unsigned long long)stat_frames,
              (now - stat_start) / (double)G_USEC_PER_SEC,
              stat_frames * (double)G_USEC_PER_SEC / (now - stat_start),
              1000 / g_interval);
      stat_start = now;
      stat_frames = 0;
    }
  }
  return TRUE;
}

int main(int argc, char **argv) {
  const char *script = "demo.html";
  setlocale(LC_ALL, "");
  g_verbose = env_enabled("LWALL_VERBOSE");
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
      usage();
      return 0;
    } else if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--version")) {
      puts("lwall 2.0 - Lua / HTML data wallpaper engine");
      return 0;
    } else if (!strcmp(argv[i], "-c") && i + 1 < argc) {
      g_cmd = argv[++i];
    } else if ((!strcmp(argv[i], "-f") || !strcmp(argv[i], "--font")) &&
               i + 1 < argc) {
      g_font_size = atoi(argv[++i]);
      if (g_font_size < 4) g_font_size = 4;
      if (g_font_size > 128) g_font_size = 128;
    } else if ((!strcmp(argv[i], "-l") || !strcmp(argv[i], "--layer")) &&
               i + 1 < argc) {
      const char *v = argv[++i];
      if (!strcmp(v, "background") || !strcmp(v, "bg"))
        g_layer = LAYER_BG;
      else if (!strcmp(v, "bottom"))
        g_layer = LAYER_BOTTOM;
      else if (!strcmp(v, "top"))
        g_layer = LAYER_TOP;
      else if (!strcmp(v, "overlay"))
        g_layer = LAYER_OVERLAY;
      else
        fprintf(stderr, "lwall: unknown layer '%s'\n", v);
    } else if ((!strcmp(argv[i], "-s") || !strcmp(argv[i], "--script")) &&
               i + 1 < argc) {
      script = argv[++i];
    } else if ((!strcmp(argv[i], "-g") || !strcmp(argv[i], "--geometry")) &&
               i + 1 < argc) {
      int x, y;
      if (sscanf(argv[++i], "%dx%d+%d+%d", &g_w, &g_h, &x, &y) == 4) {
        g_x = x;
        g_y = y;
      }
    } else if (!strcmp(argv[i], "-i") || !strcmp(argv[i], "--interactive")) {
      g_interactive = 1;
    } else if (!strcmp(argv[i], "--no-interactive")) {
      g_interactive = 0;
    } else if (!strcmp(argv[i], "--fps") && i + 1 < argc) {
      int fps = atoi(argv[++i]);
      if (fps < 1) fps = 1;
      if (fps > 60) fps = 60;
      g_interval = 1000 / fps;
    } else if (!strcmp(argv[i], "--zoom") && i + 1 < argc) {
      g_zoom = atof(argv[++i]);
      if (g_zoom < 0.25) g_zoom = 0.25;
      if (g_zoom > 4.0) g_zoom = 4.0;
    } else if (!strcmp(argv[i], "--render-scale") && i + 1 < argc) {
      g_render_scale = atof(argv[++i]);
      if (g_render_scale < 0.25) g_render_scale = 0.25;
      if (g_render_scale > 1.0) g_render_scale = 1.0;
    } else if (!strcmp(argv[i], "--throttle-raf")) {
      g_throttle_raf = 1;
    } else if (!strcmp(argv[i], "--no-throttle-raf")) {
      g_throttle_raf = 0;
    } else if (!strcmp(argv[i], "--keys")) {
      g_keys = 1;
    } else if (!strcmp(argv[i], "--no-nav")) {
      g_nav = 0;
    } else if (!strcmp(argv[i], "--global-keys")) {
      g_global_keys = 1;
    } else if (!strcmp(argv[i], "-V") || !strcmp(argv[i], "--verbose")) {
      g_verbose = 1;
    } else {
      fprintf(stderr, "lwall: unknown option '%s' (try --help)\n", argv[i]);
    }
  }

  if (g_verbose) {
    LW_VLOG("lwall: verbose logging enabled\n");
    LW_VLOG("lwall: options script=%s font=%d geometry=%dx%d+%d+%d "
            "layer=%s fps=%d interval=%dms zoom=%.2f render_scale=%.2f "
            "throttle_raf=%d keys=%d interactive=%d\n",
            script, g_font_size, g_w, g_h, g_x, g_y, layer_name(g_layer),
            1000 / g_interval, g_interval, g_zoom, g_render_scale,
            g_throttle_raf, g_keys, g_interactive);
  }
  g_plugin = lwall_plugin_for_file(script);
  fprintf(stderr, "lwall: plugin '%s' (%s)\n", script, g_plugin->name);

  if (g_global_keys && global_keys_init() != 0) {
    fprintf(stderr, "lwall: global keys init failed\n");
  }

  if (wl_probe() == 0) {
    g_backend = BK_WAYLAND;
    fprintf(stderr, "lwall: wayland layer-shell backend, layer=%d\n", g_layer);
    if (wl_setup() < 0 || wl_buffers() < 0) {
      wl_cleanup();
      return 1;
    }
  } else {
    fprintf(stderr, "lwall: X11 backend, layer=%d\n", g_layer);
    if (x11_setup() < 0 || x11_buffers() < 0) {
      x11_cleanup();
      return 1;
    }
    g_backend = BK_X11;
  }
  lwall_finish_bufs();

  fprintf(stderr, "lwall: interaction %s (--no-interactive to disable)\n",
          g_interactive ? "on" : "off");
  if (g_plugin->init(script) < 0) {
    if (g_backend == BK_WAYLAND) wl_cleanup(); else x11_cleanup();
    return 1;
  }

  int fd = g_backend == BK_WAYLAND ? wl_fd() : x11_fd();
  LW_VLOG("lwall: watching backend fd=%d\n", fd);
  GIOChannel *ch = g_io_channel_unix_new(fd);
  g_io_add_watch(ch, G_IO_IN | G_IO_ERR | G_IO_HUP,
                 g_backend == BK_WAYLAND ? wl_event : x11_event, NULL);
  g_io_channel_unref(ch);

  loop = g_main_loop_new(NULL, FALSE);
  g_timeout_add(g_interval, tick, NULL);

  // LWALL_TEST_CLICK="x,y" injects one press+release after startup. Useful for
  // verifying button hit-testing when a compositor won't forward real buttons
  // to layer-shell surfaces (e.g. Xwayland-injected clicks on Hyprland).
  const char *tc = getenv("LWALL_TEST_CLICK");
  if (tc && g_plugin->input) {
    int tx, ty;
    if (sscanf(tc, "%d,%d", &tx, &ty) == 2) {
      LwallInput in = {0};
      in.x = tx; in.y = ty; in.button = 1;
      in.type = LW_INPUT_MOTION; g_plugin->input(&in);
      in.type = LW_INPUT_PRESS;  g_plugin->input(&in);
      in.type = LW_INPUT_RELEASE; g_plugin->input(&in);
      fprintf(stderr, "lwall: injected test click at %d,%d\n", tx, ty);
    }
  }

  tick(NULL);
  LW_VLOG("lwall: event loop started\n");
  g_main_loop_run(loop);

  LW_VLOG("lwall: shutting down\n");
  if (g_plugin->shutdown) g_plugin->shutdown();
  for (int i = 0; i < 2; i++)
    if (csurf[i]) cairo_surface_destroy(csurf[i]);
  if (g_backend == BK_WAYLAND) wl_cleanup(); else x11_cleanup();
  g_main_loop_unref(loop);
  return 0;
}
