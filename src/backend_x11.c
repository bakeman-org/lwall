#include "lwall.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

static Display *xdpy;
static int xscr;
static Window root_win;
static Window xwin;
static Pixmap xpix[2];
static GC xgc;
static XImage *ximg;
static Pixmap shown_pix;
static int xcur;
static uint8_t *xdata;
static int xdestroyed;
static Atom atom_root_pmap;
static Atom atom_esetroot_pmap;
static int refreshing_root;
static Pixmap orig_pmap;
static int have_orig_pmap;
static unsigned long orig_pixel;
static int have_orig_pixel;
static void set_root_pixmap(Pixmap p);

static const char *root_owner_path(void) {
  static char path[128];
  snprintf(path, sizeof(path), "/tmp/lwall-%u-root-owner", (unsigned)getuid());
  return path;
}

static void write_root_owner(void) {
  if (g_workspace <= 0) return;
  const char *path = root_owner_path();
  char tmp[160];
  snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
  FILE *f = fopen(tmp, "w");
  if (!f) return;
  fprintf(f, "%d\n", g_workspace);
  fclose(f);
  rename(tmp, path);
}

static gboolean root_owner_is_self(void) {
  if (g_workspace <= 0) return FALSE;
  FILE *f = fopen(root_owner_path(), "r");
  if (!f) return FALSE;
  int owner = 0;
  if (fscanf(f, "%d", &owner) != 1) owner = 0;
  fclose(f);
  return owner == g_workspace;
}

static void remove_root_owner(void) {
  if (g_workspace <= 0) return;
  if (root_owner_is_self()) unlink(root_owner_path());
}

static void restore_root_background(void) {
  if (!xdpy || !root_win) return;
  if (have_orig_pmap && orig_pmap != None) {
    XSetWindowBackgroundPixmap(xdpy, root_win, orig_pmap);
    set_root_pixmap(orig_pmap);
  } else if (have_orig_pixel) {
    XSetWindowBackground(xdpy, root_win, orig_pixel);
    XDeleteProperty(xdpy, root_win, atom_root_pmap);
    XDeleteProperty(xdpy, root_win, atom_esetroot_pmap);
  }
  XClearWindow(xdpy, root_win);
  XFlush(xdpy);
}

static gboolean release_root_timeout(gpointer data) {
  (void)data;
  if (g_workspace > 0 && !g_workspace_active && root_owner_is_self()) {
    LW_VLOG("lwall[x11]: 释放 workspace %d 的 root 背景\n", g_workspace);
    restore_root_background();
    remove_root_owner();
  }
  return FALSE;
}

void x11_release_root_delayed(void) {
  if (g_workspace <= 0) return;
  g_timeout_add(150, release_root_timeout, NULL);
}

static void set_root_pixmap(Pixmap p) {
  XChangeProperty(xdpy, root_win, atom_root_pmap, XA_PIXMAP, 32,
                  PropModeReplace, (unsigned char *)&p, 1);
  XChangeProperty(xdpy, root_win, atom_esetroot_pmap, XA_PIXMAP, 32,
                  PropModeReplace, (unsigned char *)&p, 1);
}

void x11_refresh_root(void) {
  if (g_workspace > 0 && !g_workspace_active) return;
  if (!xdpy || !root_win || shown_pix == None || refreshing_root) return;
  refreshing_root = 1;
  XSetWindowBackgroundPixmap(xdpy, root_win, shown_pix);
  XClearWindow(xdpy, root_win);
  write_root_owner();
  XFlush(xdpy);
  refreshing_root = 0;
}

gboolean x11_refresh_timeout(gpointer data) {
  (void)data;
  x11_refresh_root();
  return TRUE;
}

void x11_set_workspace_visible(gboolean visible) {
  if (!xdpy || !xwin) return;
  if (visible) {
    XMapWindow(xdpy, xwin);
    if (g_layer >= LAYER_TOP) XRaiseWindow(xdpy, xwin);
    else XLowerWindow(xdpy, xwin);
  } else {
    XUnmapWindow(xdpy, xwin);
  }
  XFlush(xdpy);
  LW_VLOG("lwall[x11]: workspace window %s\n", visible ? "显示" : "隐藏");
}

static Window event_window(const XEvent *ev) {
  switch (ev->type) {
    case Expose: return ev->xexpose.window;
    case MapNotify: return ev->xmap.window;
    case UnmapNotify: return ev->xunmap.window;
    case ConfigureNotify: return ev->xconfigure.window;
    case PropertyNotify: return ev->xproperty.window;
    case DestroyNotify: return ev->xdestroywindow.window;
    default: return None;
  }
}

gboolean x11_event(GIOChannel *src, GIOCondition cond, gpointer data) {
  (void)src; (void)data;
  if (cond & (G_IO_ERR | G_IO_HUP)) {
    if (loop) g_main_loop_quit(loop);
    return FALSE;
  }
  while (XPending(xdpy)) {
    XEvent ev;
    XNextEvent(xdpy, &ev);
    if (event_window(&ev) == root_win) {
      // Our own XClearWindow/XChangeProperty generates root Expose/Property
      // events. Repainting on those would recurse forever and starve WebKit.
      if (ev.type == Expose) continue;
      if (ev.type == PropertyNotify &&
          (ev.xproperty.atom == atom_root_pmap ||
           ev.xproperty.atom == atom_esetroot_pmap))
        continue;
      if (ev.type == MapNotify || ev.type == UnmapNotify ||
          ev.type == ConfigureNotify || ev.type == PropertyNotify) {
        x11_refresh_root();
        continue;
      }
    }
    if ((ev.type == DestroyNotify && event_window(&ev) == xwin) ||
        (ev.type == ClientMessage &&
         (Atom)ev.xclient.data.l[0] ==
             XInternAtom(xdpy, "WM_DELETE_WINDOW", False))) {
      xdestroyed = 1;
      fprintf(stderr, "lwall[x11]: window destroyed (event %d)\n", ev.type);
      if (loop) g_main_loop_quit(loop);
      return FALSE;
    }
    if (ev.type == Expose && event_window(&ev) == xwin) {
      if (shown_pix)
        XCopyArea(xdpy, shown_pix, xwin, xgc, 0, 0, buf_w, buf_h, 0, 0);
      XFlush(xdpy);
      continue;
    }
    if (!g_interactive) continue;
    LwallInput in = {0};
    if (ev.type == MotionNotify) {
      in.type = LW_INPUT_MOTION;
      in.x = ev.xmotion.x;
      in.y = ev.xmotion.y;
      in.mods = ev.xmotion.state;
    } else if (ev.type == ButtonPress || ev.type == ButtonRelease) {
      int b = ev.xbutton.button;
      if (b >= 4) {
        if (ev.type != ButtonPress) continue;
        in.type = LW_INPUT_SCROLL;
        in.x = ev.xbutton.x;
        in.y = ev.xbutton.y;
        in.dx = (b == 6) ? -1 : (b == 7) ? 1 : 0;
        in.dy = (b == 4) ? -1 : (b == 5) ? 1 : 0;
      } else {
        in.type = ev.type == ButtonPress ? LW_INPUT_PRESS : LW_INPUT_RELEASE;
        in.x = ev.xbutton.x;
        in.y = ev.xbutton.y;
        in.button = b;
      }
      in.mods = ev.xbutton.state;
    } else if (ev.type == KeyPress || ev.type == KeyRelease) {
      in.type = ev.type == KeyPress ? LW_INPUT_KEY_DOWN : LW_INPUT_KEY_UP;
      in.key = XLookupKeysym(&ev.xkey, 0);
      in.mods = ev.xkey.state;
    } else {
      continue;
    }
    lwall_dispatch_input(&in);
  }
  return TRUE;
}

void x11_frame(void) {
  if (xdestroyed) return;
  if (g_workspace > 0 && !g_workspace_active) return;
  cairo_t *cr = cairo_create(csurf[xcur]);
  if (g_plugin) g_plugin->render(cr);
  cairo_destroy(cr);
  XPutImage(xdpy, xpix[xcur], xgc, ximg, 0, xcur * buf_h, 0, 0, buf_w, buf_h);
  XCopyArea(xdpy, xpix[xcur], xwin, xgc, 0, 0, buf_w, buf_h, 0, 0);
  // i3 ignores _NET_WM_WINDOW_TYPE_DESKTOP; painting the root background as
  // well keeps the wallpaper visible when i3 restacks or creates windows.
  shown_pix = xpix[xcur];
  XSetWindowBackgroundPixmap(xdpy, root_win, shown_pix);
  XClearWindow(xdpy, root_win);
  set_root_pixmap(shown_pix);
  write_root_owner();
  LW_VLOG("lwall[x11]: commit frame via pixmap %d (root background)\n", xcur);
  xcur ^= 1;
}

void x11_cleanup(void) {
  if (xdpy && root_win) {
    if (g_workspace > 0 && root_owner_is_self()) {
      restore_root_background();
      remove_root_owner();
    } else {
      XDeleteProperty(xdpy, root_win, atom_root_pmap);
      XDeleteProperty(xdpy, root_win, atom_esetroot_pmap);
      XSetWindowBackgroundPixmap(xdpy, root_win, None);
      XClearWindow(xdpy, root_win);
    }
  }
  for (int i = 0; i < 2; i++)
    if (xpix[i]) { XFreePixmap(xdpy, xpix[i]); xpix[i] = None; }
  shown_pix = None;
  if (ximg) { XDestroyImage(ximg); ximg = NULL; xdata = NULL; }
  if (xgc) { XFreeGC(xdpy, xgc); xgc = NULL; }
  if (xwin) { XDestroyWindow(xdpy, xwin); xwin = None; }
  if (xdpy) { XCloseDisplay(xdpy); xdpy = NULL; }
}

static Pixmap read_root_pixmap(Atom atom) {
  Atom type = None;
  int format = 0;
  unsigned long nitems = 0, after = 0;
  unsigned char *data = NULL;
  if (XGetWindowProperty(xdpy, root_win, atom, 0, 1, False, XA_PIXMAP,
                         &type, &format, &nitems, &after, &data) != Success)
    return None;
  Pixmap p = None;
  if (type == XA_PIXMAP && format == 32 && nitems >= 1 && data)
    p = (Pixmap)((unsigned long *)data)[0];
  if (data) XFree(data);
  return p;
}

int x11_setup(void) {
  xdpy = XOpenDisplay(NULL);
  if (!xdpy) {
    fprintf(stderr, "lwall: no wayland or X11 display available\n");
    return -1;
  }
  xscr = DefaultScreen(xdpy);
  root_win = DefaultRootWindow(xdpy);
  atom_root_pmap = XInternAtom(xdpy, "_XROOTPMAP_ID", False);
  atom_esetroot_pmap = XInternAtom(xdpy, "ESETROOT_PMAP_ID", False);
  if (g_workspace > 0 &&
      g_file_test(root_owner_path(), G_FILE_TEST_EXISTS)) {
    // 已有 lwall 背景所有权记录时，当前 root pmap 很可能是旧 lwall 留下的；
    // 不能把它当成“原始背景”，否则离开 workspace 后又会恢复成旧壁纸。
    orig_pmap = None;
    have_orig_pmap = 0;
    LW_VLOG("lwall[x11]: 忽略旧 lwall root 背景，不保存为原始背景\n");
  } else {
    orig_pmap = read_root_pixmap(atom_root_pmap);
    if (orig_pmap == None) orig_pmap = read_root_pixmap(atom_esetroot_pmap);
    have_orig_pmap = orig_pmap != None;
  }
  orig_pixel = BlackPixel(xdpy, xscr);
  have_orig_pixel = 1;
  Window root = root_win;
  XSelectInput(xdpy, root_win,
               ExposureMask | StructureNotifyMask | PropertyChangeMask);
  int w, h, x, y;
  if (g_w > 0 && g_h > 0) {
    w = g_w; h = g_h; x = g_x; y = g_y;
  } else {
    w = DisplayWidth(xdpy, xscr);
    h = DisplayHeight(xdpy, xscr);
    x = y = 0;
  }
  buf_w = w;
  buf_h = h;
  LW_VLOG("lwall[x11]: display=%s screen=%d window=%dx%d+%d+%d depth=%d\n",
          XDisplayName(NULL), xscr, w, h, x, y, DefaultDepth(xdpy, xscr));

  XSetWindowAttributes swa;
  memset(&swa, 0, sizeof(swa));
  swa.override_redirect = True;
  swa.background_pixel = BlackPixel(xdpy, xscr);
  swa.event_mask = ExposureMask | StructureNotifyMask | ButtonPressMask |
                   ButtonReleaseMask | PointerMotionMask | KeyPressMask |
                   KeyReleaseMask;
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
  Atom wm_type = XInternAtom(xdpy, "_NET_WM_WINDOW_TYPE", False);
  Atom wm_desk = XInternAtom(xdpy, "_NET_WM_WINDOW_TYPE_DESKTOP", False);
  XChangeProperty(xdpy, xwin, wm_type, XA_ATOM, 32, PropModeReplace,
                  (unsigned char *)&wm_desk, 1);
  xgc = XCreateGC(xdpy, xwin, 0, NULL);
  XSelectInput(xdpy, xwin, swa.event_mask);
  if (g_workspace == 0) {
    XMapWindow(xdpy, xwin);
    if (g_layer >= LAYER_TOP)
      XRaiseWindow(xdpy, xwin);
    else
      XLowerWindow(xdpy, xwin);
  }
  XFlush(xdpy);
  return 0;
}

int x11_buffers(void) {
  if (buf_w <= 0 || buf_h <= 0) return -1;
  int depth = DefaultDepth(xdpy, xscr);
  if (depth < 24) {
    fprintf(stderr, "lwall: unsupported visual depth %d (need 24/32)\n", depth);
    return -1;
  }
  buf_stride = buf_w * 4;
  size_t size = (size_t)buf_stride * buf_h * 2;
  LW_VLOG("lwall[x11]: pixmaps 2x %dx%d stride=%d bytes=%zu\n", buf_w, buf_h,
          buf_stride, size);
  xdata = malloc(size);
  if (!xdata) { perror("malloc"); return -1; }
  memset(xdata, 0, size);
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
  shown_pix = xpix[0];
  return 0;
}

void x11_flush(void) { XFlush(xdpy); }

int x11_fd(void) { return ConnectionNumber(xdpy); }
