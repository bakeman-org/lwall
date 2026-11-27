#include "lwall.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

static Display *xdpy;
static int xscr;
static Window xwin;
static Pixmap xpix[2];
static GC xgc;
static XImage *ximg;
static int xcur;
static uint8_t *xdata;
static int xdestroyed;

gboolean x11_event(GIOChannel *src, GIOCondition cond, gpointer data) {
  (void)src; (void)data;
  if (cond & (G_IO_ERR | G_IO_HUP)) {
    if (loop) g_main_loop_quit(loop);
    return FALSE;
  }
  while (XPending(xdpy)) {
    XEvent ev;
    XNextEvent(xdpy, &ev);
    if (ev.type == DestroyNotify ||
        (ev.type == ClientMessage &&
         (Atom)ev.xclient.data.l[0] ==
             XInternAtom(xdpy, "WM_DELETE_WINDOW", False))) {
      xdestroyed = 1;
      fprintf(stderr, "lwall[x11]: window destroyed (event %d)\n", ev.type);
      if (loop) g_main_loop_quit(loop);
      return FALSE;
    }
    if (ev.type == Expose) {
      XCopyArea(xdpy, xpix[xcur], xwin, xgc, 0, 0, buf_w, buf_h, 0, 0);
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
  cairo_t *cr = cairo_create(csurf[xcur]);
  if (g_plugin) g_plugin->render(cr);
  cairo_destroy(cr);
  XPutImage(xdpy, xpix[xcur], xgc, ximg, 0, xcur * buf_h, 0, 0, buf_w, buf_h);
  XCopyArea(xdpy, xpix[xcur], xwin, xgc, 0, 0, buf_w, buf_h, 0, 0);
  LW_VLOG("lwall[x11]: commit frame via pixmap %d\n", xcur);
  xcur ^= 1;
}

void x11_cleanup(void) {
  for (int i = 0; i < 2; i++)
    if (xpix[i]) { XFreePixmap(xdpy, xpix[i]); xpix[i] = None; }
  if (ximg) { XDestroyImage(ximg); ximg = NULL; xdata = NULL; }
  if (xgc) { XFreeGC(xdpy, xgc); xgc = NULL; }
  if (xwin) { XDestroyWindow(xdpy, xwin); xwin = None; }
  if (xdpy) { XCloseDisplay(xdpy); xdpy = NULL; }
}

int x11_setup(void) {
  xdpy = XOpenDisplay(NULL);
  if (!xdpy) {
    fprintf(stderr, "lwall: no wayland or X11 display available\n");
    return -1;
  }
  xscr = DefaultScreen(xdpy);
  Window root = DefaultRootWindow(xdpy);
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
  XMapWindow(xdpy, xwin);
  if (g_layer >= LAYER_TOP)
    XRaiseWindow(xdpy, xwin);
  else
    XLowerWindow(xdpy, xwin);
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
  return 0;
}

void x11_flush(void) { XFlush(xdpy); }

int x11_fd(void) { return ConnectionNumber(xdpy); }
