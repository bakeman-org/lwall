#define _GNU_SOURCE
#include "lwall.h"
#include <glib-unix.h>
#include <locale.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "global_keys.h"
#include "i3_ipc.h"
#include "ipc.h"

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
int g_ipc = 1;              // --no-ipc: disable Unix-socket control
int g_workspace = 0;        // -w N: bind this instance to i3 workspace N
int g_workspace_active = 0;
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

static void ctl_usage(void) {
  fputs(
      "lwall ctl - 控制正在运行的 lwall 实例\n"
      "\n"
      "用法:\n"
      "  lwall ctl ping                 测试连接\n"
      "  lwall ctl back / prev          后退\n"
      "  lwall ctl forward / next       前进\n"
      "  lwall ctl reload / refresh     刷新当前页面\n"
      "  lwall ctl stop                 停止加载\n"
      "  lwall ctl script 路径          切换当前项目\n"
      "  lwall ctl quit                 退出 lwall\n"
      "\n"
      "默认连接 $LWALL_SOCKET 或 /tmp/lwall-$UID.sock，也可用 -s 指定。\n",
      stdout);
}

static int ctl_main(int argc, char **argv) {
  const char *path = getenv("LWALL_SOCKET");
  if (!path || !*path) path = lwall_ipc_default_path();
  if (argc >= 1 && (!strcmp(argv[0], "-h") || !strcmp(argv[0], "--help") ||
                    !strcmp(argv[0], "help"))) {
    ctl_usage();
    return 0;
  }
  if (argc >= 2 && (!strcmp(argv[0], "-s") || !strcmp(argv[0], "--socket"))) {
    path = argv[1];
    argv += 2;
    argc -= 2;
  }
  if (argc < 1) {
    ctl_usage();
    return 2;
  }
  GString *cmd = g_string_new(argv[0]);
  for (int i = 1; i < argc; i++) {
    g_string_append_c(cmd, ' ');
    g_string_append(cmd, argv[i]);
  }
  char resp[512];
  if (lwall_ipc_command(path, cmd->str, resp, sizeof(resp)) != 0) {
    fprintf(stderr, "lwall ctl: 无法连接 %s\n", path);
    g_string_free(cmd, TRUE);
    return 1;
  }
  g_string_free(cmd, TRUE);
  fputs(resp, stdout);
  if (!strchr(resp, '\n')) putchar('\n');
  return strncmp(resp, "OK", 2) == 0 ? 0 : 1;
}

static void usage(void) {
  fputs(
      "lwall - Linux 桌面壁纸引擎（Wayland / X11，Lua / HTML 插件）\n"
      "\n"
      "用法:\n"
      "  lwall [选项]\n"
      "  lwall ctl <命令>          控制正在运行的 lwall（已合并 lwallctl）\n"
      "\n"
      "控制命令:\n"
      "  lwall ctl ping           测试连接\n"
      "  lwall ctl back/forward   后退/前进\n"
      "  lwall ctl reload         刷新页面\n"
      "  lwall ctl script 路径    切换项目\n"
      "  lwall ctl quit           退出 lwall\n"
      "\n"
      "选项:\n"
      "  -s, --script 路径     .lua 文件、.html 文件或前端 dist 目录（默认 demo.html）\n"
      "  -w, --workspace N     绑定该实例到 i3 workspace N（1-10）；不同 workspace\n"
      "                        可同时运行不同实例，同 workspace 仍然互斥\n"
      "  -f, --font 大小       基础字号（默认 12）；Lua 逻辑画布按 SIZE/12 缩放\n"
      "  -g, --geometry 几何   WxH+X+Y 窗口大小和位置（默认全屏）\n"
      "  -l, --layer 层级      background|bottom|top|overlay（默认 background）\n"
      "      --no-interactive  关闭鼠标/键盘转发（默认开启）\n"
      "  -i, --interactive     显式开启交互（默认）\n"
      "      --fps N           目标帧率 1-60（默认 30）\n"
      "      --zoom N          页面缩放，例如 1.5（默认 1.0）\n"
      "      --render-scale N  WebKit 渲染比例 0.25-1.0（默认 0.75；越低越省 CPU）\n"
      "      --throttle-raf    把 requestAnimationFrame 限制到 --fps（默认开启）\n"
      "      --keys            把键盘事件转发给网页（空格、方向键等）\n"
      "      --no-throttle-raf 关闭 rAF 节流（页面可跑到 60fps，CPU 更高）\n"
      "      --low-power       省电预设：15fps + 0.5 渲染比例 + rAF 节流\n"
      "      --no-nav          关闭浏览器式前进/后退（Alt+方向键、鼠标侧键）\n"
      "      --global-keys     用 libevdev 捕获全局键（需要 /dev/input 读权限）\n"
      "      --socket 路径     指定控制 socket（默认 $LWALL_SOCKET 或 /tmp/lwall-$UID.sock）\n"
      "      --no-ipc          关闭控制 socket\n"
      "      --replace         若已有 lwall：先退出旧实例，再用当前参数启动并加载新项目\n"
      "      --workspace-map MAP  i3 每个 workspace 不同壁纸，例如 '1=./a,2=./b'\n"
      "  -V, --verbose         输出详细日志（配置、输入、IPC、HTTP、快照、WebGL）\n"
      "  -h, --help            显示帮助并退出\n"
      "  -v, --version         显示版本并退出\n"
      "\n"
      "层级说明:\n"
      "  background  所有窗口之后（壁纸）\n"
      "  bottom      壁纸之上、普通窗口之下\n"
      "  top         普通窗口之上\n"
      "  overlay     最上层（包括全屏窗口）\n"
      "\n"
      "Lua 插件 API（全局 bw 表）:\n"
      "  bw.width, bw.height, bw.font_size, bw.font_scale\n"
      "  bw.mouse_x, bw.mouse_y, bw.mouse_down   鼠标状态（需 -i）\n"
      "  bw.clear(color)                      填充整个画布\n"
      "  bw.box(x,y,w,h,color)                矩形\n"
      "  bw.roundbox(x,y,w,h,r,color)         圆角矩形\n"
      "  bw.line(x1,y1,x2,y2,width,color)     线\n"
      "  bw.circle(cx,cy,r,color)             圆\n"
      "  bw.gradient(x,y,w,h,c1,c2,vertical)  线性渐变\n"
      "  bw.text(str,x,y,color[,size[,bold]]) 文本（基线在 y，按 -f 缩放）\n"
      "  bw.bar(x,y,w,h,frac,fg,bg)           进度条（frac 0..1）\n"
      "  定义 on_frame() 每帧绘制；颜色为 0xRRGGBB。定义 on_input(e) 处理输入。\n"
      "\n"
      "HTML/CSS/JS 插件:\n"
      "  -s 指向 .html 文件或前端 dist 目录。lwall 用本地 HTTP 服务加载页面，\n"
      "  在 GtkOffscreenWindow 中渲染，并只在页面变化时复制快照到桌面层。\n"
      "  默认所有 workspace 显示同一个项目；只有传 --workspace-map 才按 i3 workspace 切换。\n"
      "\n"
      "示例:\n"
      "  lwall -s ./my-frontend-dist --keys\n"
      "  lwall -s macos-portfolio-dist/ --replace\n"
      "  lwall -s ./zola-blog-dist -w 1\n"
      "  lwall -s ./pixijs-game-dist -w 2\n"
      "  lwall -s demo.html\n"
      "  lwall -s plugins/lwall-dashboard.lua -f 30 -l bottom\n"
      "  lwall ctl reload\n"
      "  lwall ctl script ./pixijs-game-dist\n",
      stdout);
}

static gboolean quit_signal(gpointer data) {
  (void)data;
  fprintf(stderr, "lwall: signal received, quitting\n");
  if (loop) g_main_loop_quit(loop);
  return TRUE;
}

static gboolean tick(gpointer data) {
  (void)data;
  if (g_workspace > 0 && !g_workspace_active) return TRUE;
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
  if (argc >= 2 && (!strcmp(argv[1], "ctl") || !strcmp(argv[1], "control")))
    return ctl_main(argc - 2, argv + 2);

  const char *script = "demo.html";
  const char *ipc_path = getenv("LWALL_SOCKET");
  const char *workspace_map = NULL;
  int replace = 0;
  int low_power = 0;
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
    } else if ((!strcmp(argv[i], "-w") || !strcmp(argv[i], "--workspace")) &&
               i + 1 < argc) {
      g_workspace = atoi(argv[++i]);
      if (g_workspace < 1 || g_workspace > 10) {
        fprintf(stderr, "lwall: --workspace 必须是 1-10\n");
        return 1;
      }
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
    } else if (!strcmp(argv[i], "--low-power")) {
      low_power = 1;
    } else if (!strcmp(argv[i], "--keys")) {
      g_keys = 1;
    } else if (!strcmp(argv[i], "--no-nav")) {
      g_nav = 0;
    } else if (!strcmp(argv[i], "--global-keys")) {
      g_global_keys = 1;
    } else if (!strcmp(argv[i], "--socket") && i + 1 < argc) {
      ipc_path = argv[++i];
    } else if (!strcmp(argv[i], "--no-ipc")) {
      g_ipc = 0;
    } else if (!strcmp(argv[i], "--replace")) {
      replace = 1;
    } else if (!strcmp(argv[i], "--workspace-map") && i + 1 < argc) {
      workspace_map = argv[++i];
    } else if (!strcmp(argv[i], "-V") || !strcmp(argv[i], "--verbose")) {
      g_verbose = 1;
    } else {
      fprintf(stderr, "lwall: 未知选项 '%s'（用 --help 查看帮助）\n", argv[i]);
    }
  }

  if (g_workspace > 0 && workspace_map) {
    fprintf(stderr, "lwall: -w 和 --workspace-map 不能同时使用\n");
    return 1;
  }
  if (!ipc_path || !*ipc_path) {
    if (g_workspace > 0) {
      static char ws_sock[108];
      snprintf(ws_sock, sizeof(ws_sock), "/tmp/lwall-%u-w%d.sock",
               (unsigned)getuid(), g_workspace);
      ipc_path = ws_sock;
    } else {
      ipc_path = lwall_ipc_default_path();
    }
  }
  const char *sock = ipc_path;
  if (g_workspace > 0) {
    const char *def = lwall_ipc_default_path();
    if (strcmp(sock, def) != 0 && lwall_ipc_active(def)) {
      fprintf(stderr,
              "lwall: 检测到未绑定 workspace 的全局 lwall 实例仍在运行\n"
              "lwall: 它会覆盖所有 workspace 的壁纸。请先执行 "
              "'lwall ctl quit' 再用 -w 启动\n");
      return 1;
    }
  } else {
    char ws[108];
    for (int n = 1; n <= 10; n++) {
      snprintf(ws, sizeof(ws), "/tmp/lwall-%u-w%d.sock", (unsigned)getuid(), n);
      if (strcmp(sock, ws) != 0 && lwall_ipc_active(ws)) {
        fprintf(stderr,
                "lwall: 检测到绑定 workspace %d 的 lwall 实例仍在运行\n"
                "lwall: 请先退出该实例，或使用对应 socket 的 "
                "'lwall ctl quit'\n",
                n);
        return 1;
      }
    }
  }
  if (lwall_ipc_active(sock)) {
    if (!replace) {
      fprintf(stderr,
              "lwall: 检测到已有实例正在运行：%s\n"
              "lwall: 加 --replace 可以先退出旧实例再用当前参数启动，或执行 "
              "'lwall ctl quit' 后重试\n",
              sock);
      return 1;
    }
    char *abs = g_canonicalize_filename(script, NULL);
    if (!g_file_test(abs, G_FILE_TEST_EXISTS)) {
      fprintf(stderr, "lwall: 项目不存在：%s\n", abs);
      g_free(abs);
      return 1;
    }
    g_free(abs);
    if (!lwall_ipc_quit_and_wait(sock, 3000)) {
      fprintf(stderr, "lwall: 旧实例未能退出，取消启动\n");
      return 1;
    }
    fprintf(stderr, "lwall: 已停止旧实例，使用当前参数启动并加载新项目\n");
  }

  if (low_power) {
    g_interval = 1000 / 15;
    g_render_scale = 0.5;
    g_throttle_raf = 1;
  }

  if (g_verbose) {
    LW_VLOG("lwall: verbose logging enabled\n");
    LW_VLOG("lwall: options script=%s font=%d geometry=%dx%d+%d+%d "
            "layer=%s fps=%d interval=%dms zoom=%.2f render_scale=%.2f "
            "throttle_raf=%d keys=%d interactive=%d global_keys=%d ipc=%d "
            "socket=%s workspace_map=%s replace=%d workspace=%d\n",
            script, g_font_size, g_w, g_h, g_x, g_y, layer_name(g_layer),
            1000 / g_interval, g_interval, g_zoom, g_render_scale,
            g_throttle_raf, g_keys, g_interactive, g_global_keys, g_ipc,
            ipc_path, workspace_map ? workspace_map : "off", replace,
            g_workspace);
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
  if (g_backend == BK_X11) x11_refresh_root();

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
  g_unix_signal_add(SIGTERM, quit_signal, NULL);
  g_unix_signal_add(SIGINT, quit_signal, NULL);
  if (g_ipc && lwall_ipc_start(ipc_path) != 0) {
    fprintf(stderr, "lwall: IPC disabled\n");
  }
  int i3_rc = 0;
  if (g_workspace > 0)
    i3_rc = i3_ipc_init(NULL, g_workspace);
  else if (workspace_map)
    i3_rc = i3_ipc_init(workspace_map, 0);
  if (i3_rc != 0) {
    fprintf(stderr, "lwall: i3 workspace tracking failed\n");
    if (g_workspace > 0) {
      i3_ipc_stop();
      lwall_ipc_stop();
      if (g_plugin->shutdown) g_plugin->shutdown();
      for (int i = 0; i < 2; i++)
        if (csurf[i]) cairo_surface_destroy(csurf[i]);
      if (g_backend == BK_WAYLAND) wl_cleanup(); else x11_cleanup();
      g_main_loop_unref(loop);
      return 1;
    }
  }
  g_timeout_add(g_interval, tick, NULL);
  if (g_backend == BK_X11) g_timeout_add_seconds(1, x11_refresh_timeout, NULL);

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

  // LWALL_TEST_KEY="alt+left|alt+right|ctrl+r|f5|esc" injects one synthetic
  // global key after startup. Useful for testing nav/reload without real input.
  const char *tk = getenv("LWALL_TEST_KEY");
  if (tk && g_plugin->input) global_keys_test(tk);

  tick(NULL);
  LW_VLOG("lwall: event loop started\n");
  g_main_loop_run(loop);

  LW_VLOG("lwall: shutting down\n");
  i3_ipc_stop();
  lwall_ipc_stop();
  if (g_plugin->shutdown) g_plugin->shutdown();
  for (int i = 0; i < 2; i++)
    if (csurf[i]) cairo_surface_destroy(csurf[i]);
  if (g_backend == BK_WAYLAND) wl_cleanup(); else x11_cleanup();
  g_main_loop_unref(loop);
  return 0;
}
