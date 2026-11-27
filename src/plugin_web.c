// WebKit plugin: render any .html file or web dist directory as the
// wallpaper. A local HTTP server (libsoup) serves the files so ES modules /
// fetch / Workers work.
//
// Two render paths:
//  - X11 (direct): the WebKit view lives in a real GTK window reparented as
//    a child of lwall's override-redirect desktop window. WebKit composites
//    with the GPU straight to the screen — no snapshots, no damage tracking,
//    and the page receives real X pointer events. CPU matches a normal
//    browser showing the same page.
//  - Wayland (snapshot fallback): GTK3 has no layer-shell support, so the
//    view stays offscreen and gets captured via get_snapshot() on damage.
#include "lwall.h"
#include <gtk/gtk.h>
#include <gdk/gdkx.h>
#include <webkit2/webkit2.h>
#include <libsoup/soup.h>
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <stdio.h>
#include <string.h>

static GtkWidget *webwin;
static GtkWidget *webview;
static int direct_mode;
static cairo_surface_t *pending;
static int busy, loaded, frame_dirty;
static int render_w, render_h;
static SoupServer *http_server;
static char *www_root;
static guint poll_source;
static int audio_gesture_done;
static int page_dirty;
static GdkDevice *input_pointer, *input_keyboard;

static const char *AUDIO_UNLOCK_JS =
    "(function(){"
    "window.__lwallCtx=[];"
    "var N=window.AudioContext||window.webkitAudioContext;"
    "if(N){var W=function(){var c=new N();window.__lwallCtx.push(c);return c;};"
    "W.prototype=N.prototype;window.AudioContext=W;window.webkitAudioContext=W;}"
    "var unlocked=false;"
    "function unlock(){"
    "window.__lwallCtx.forEach(function(c){"
    "if(c.state==='suspended'||c.state==='interrupted')c.resume();});"
    "if(!unlocked)unlocked=true;"
    "}"
    "document.addEventListener('click',unlock,true);"
    "document.addEventListener('pointerdown',unlock,true);"
    "document.addEventListener('keydown',unlock,true);"
    "})();";

// Damage detection (snapshot path only): DOM mutations, canvas draws, CSS
// animations, and rAF. rAF signals are inherent to the snapshot model —
// canvas-driven pages continuously change, so dirty must fire. armAnim
// self-stops when no CSS animations exist (zero cost on static pages).
static const char *DAMAGE_JS =
    "(function(){"
    "function dirty(){"
    "if(window.webkit&&webkit.messageHandlers&&webkit.messageHandlers.lwallDirty)"
    "webkit.messageHandlers.lwallDirty.postMessage(1);"
    "}"
    "var animTimer=0;"
    "function armAnim(){"
    "if(animTimer)return;"
    "animTimer=setTimeout(function(){"
    "animTimer=0;"
    "try{if(document.getAnimations&&document.getAnimations().length){"
    "dirty();armAnim();}}catch(e){}"
    "},500);}"
    "new MutationObserver(function(){dirty();armAnim();})"
    ".observe(document,{subtree:true,childList:true,attributes:true,"
    "characterData:true});"
    // Canvas draw detection: wrap 2d + webgl context methods.
    "var ctx=HTMLCanvasElement.prototype.getContext;"
    "HTMLCanvasElement.prototype.getContext=function(type){"
    "var c=ctx.apply(this,arguments);"
    "if(type==='2d'&&c){var m='fillRect strokeRect clearRect fillText "
    "strokeText drawImage putImageData fill stroke';"
    "m.split(' ').forEach(function(fn){"
    "var o=c[fn];if(!o)return;"
    "c[fn]=function(){dirty();return o.apply(c,arguments);};});}"
    "else if((type==='webgl'||type==='webgl2')&&c){"
    "var gl=c;"
    "var da=gl.drawArrays;"
    "if(da)gl.drawArrays=function(){dirty();return da.apply(gl,arguments);};"
    "var de=gl.drawElements;"
    "if(de)gl.drawElements=function(){dirty();return de.apply(gl,arguments);};}"
    "return c;}"
    ";"
    "document.addEventListener('click',function(){armAnim();},true);"
    "armAnim();"
    "})();";

// Throttle requestAnimationFrame to the wallpaper frame rate. Offscreen
// WebKit rasterizes on every rAF tick even when no snapshot is requested,
// so an unthrottled 60fps page burns 2x CPU for a 30fps wallpaper. We
// gate the callback to at most one per frame interval.
static char *raf_throttle_js(void) {
  return g_strdup_printf(
      "(function(){"
      "var ms=%d,last=-1e9,raf=window.requestAnimationFrame;"
      "window.requestAnimationFrame=function(cb){"
      "return raf.call(window,function(t){"
      "if(t-last>=ms){last=t;cb(t);}else{window.requestAnimationFrame(cb);}"
      "});};"
      "})();",
      g_interval);
}

static const char *mime_for(const char *path) {
  static const struct { const char *ext, *mime; } table[] = {
      {".html", "text/html; charset=utf-8"},
      {".htm", "text/html; charset=utf-8"},
      {".js", "text/javascript; charset=utf-8"},
      {".mjs", "text/javascript; charset=utf-8"},
      {".css", "text/css; charset=utf-8"},
      {".json", "application/json; charset=utf-8"},
      {".svg", "image/svg+xml"},
      {".png", "image/png"},
      {".jpg", "image/jpeg"},
      {".jpeg", "image/jpeg"},
      {".webp", "image/webp"},
      {".gif", "image/gif"},
      {".ico", "image/x-icon"},
      {".mp3", "audio/mpeg"},
      {".wav", "audio/wav"},
      {".ogg", "audio/ogg"},
      {".woff", "font/woff"},
      {".woff2", "font/woff2"},
      {".ttf", "font/ttf"},
      {".wasm", "application/wasm"},
      {".txt", "text/plain; charset=utf-8"},
  };
  for (unsigned i = 0; i < G_N_ELEMENTS(table); i++)
    if (g_str_has_suffix(path, table[i].ext)) return table[i].mime;
  return "application/octet-stream";
}

static void serve_file(SoupServer *server, SoupServerMessage *msg,
                       const char *path, GHashTable *query, gpointer data) {
  (void)server; (void)query; (void)data;
  const char *method = soup_server_message_get_method(msg);
  if (g_strcmp0(method, "GET") != 0 && g_strcmp0(method, "HEAD") != 0) {
    soup_server_message_set_status(msg, SOUP_STATUS_METHOD_NOT_ALLOWED, NULL);
    return;
  }
  char *decoded = g_uri_unescape_string(path, NULL);
  const char *rel = decoded ? decoded : path;
  while (*rel == '/') rel++;
  if (!*rel) rel = "index.html";
  char *full = g_build_filename(www_root, rel, NULL);
  char *canonical = g_canonicalize_filename(full, NULL);
  g_free(full);
  if (!canonical || !g_str_has_prefix(canonical, www_root)) {
    soup_server_message_set_status(msg, SOUP_STATUS_FORBIDDEN, NULL);
    g_free(canonical);
    g_free(decoded);
    return;
  }
  char *content = NULL;
  gsize len = 0;
  GError *err = NULL;
  if (!g_file_get_contents(canonical, &content, &len, &err)) {
    fprintf(stderr, "lwall[web]: 404 %s\n", rel);
    if (err) g_error_free(err);
    soup_server_message_set_status(msg, SOUP_STATUS_NOT_FOUND, NULL);
    g_free(canonical);
    g_free(decoded);
    return;
  }
  soup_server_message_set_response(msg, mime_for(canonical), SOUP_MEMORY_TAKE,
                                   content, len);
  soup_server_message_set_status(msg, SOUP_STATUS_OK, NULL);
  g_free(canonical);
  g_free(decoded);
}

static char *start_http_server(const char *entry) {
  GError *err = NULL;
  http_server = soup_server_new("server-header", "lwall", NULL);
  if (!http_server) return NULL;
  if (!soup_server_listen_local(http_server, 0, SOUP_SERVER_LISTEN_IPV4_ONLY,
                                &err)) {
    fprintf(stderr, "lwall[web]: server: %s\n", err ? err->message : "?");
    if (err) g_error_free(err);
    return NULL;
  }
  soup_server_add_handler(http_server, NULL, serve_file, NULL, NULL);
  GSList *uris = soup_server_get_uris(http_server);
  if (!uris) return NULL;
  return g_strdup_printf("http://127.0.0.1:%d/%s",
                         g_uri_get_port(uris->data), entry);
}

static gboolean inject_audio_gesture(gpointer data) {
  (void)data;
  if (audio_gesture_done) return FALSE;
  if (!webview || !gtk_widget_get_window(webview) || !loaded) return TRUE;
  audio_gesture_done = 1;
  GdkSeat *seat = gdk_display_get_default_seat(gtk_widget_get_display(webview));
  GdkDevice *kbd = seat ? gdk_seat_get_keyboard(seat) : NULL;
  if (kbd) {
    for (int i = 0; i < 2; i++) {
      GdkEvent *ev = gdk_event_new(i ? GDK_KEY_RELEASE : GDK_KEY_PRESS);
      ev->key.window = g_object_ref(gtk_widget_get_window(webview));
      gdk_event_set_device(ev, kbd);
      ev->key.time = GDK_CURRENT_TIME;
      ev->key.state = 0;
      ev->key.keyval = GDK_KEY_Shift_L;
      ev->key.hardware_keycode = 50;
      ev->key.group = 0;
      gtk_widget_event(webview, ev);
      gdk_event_free(ev);
    }
  }
  fprintf(stderr, "lwall[web]: audio unlock gesture injected\n");
  return FALSE;
}

static void on_dirty(WebKitUserContentManager *ucm, WebKitJavascriptResult *r,
                     gpointer data) {
  (void)ucm; (void)r; (void)data;
  page_dirty = 1;
}

static void on_load(WebKitWebView *v, WebKitLoadEvent ev, gpointer data) {
  (void)v; (void)data;
  if (ev == WEBKIT_LOAD_FINISHED) {
    loaded = 1;
    page_dirty = 1;  // ensure first frame is captured
    if (!audio_gesture_done)
      g_timeout_add(1500, inject_audio_gesture, NULL);
  }
}

static void shot_done(GObject *src, GAsyncResult *res, gpointer data) {
  (void)src; (void)data;
  GError *err = NULL;
  cairo_surface_t *s = webkit_web_view_get_snapshot_finish(
      WEBKIT_WEB_VIEW(src), res, &err);
  busy = 0;
  if (err) {
    fprintf(stderr, "lwall[web]: snapshot: %s\n", err->message);
    g_error_free(err);
    return;
  }
  if (s) {
    static int logged = 0;
    if (!logged) {
      fprintf(stderr, "lwall[web]: snapshot %dx%d (surface %dx%d)\n",
              cairo_image_surface_get_width(s),
              cairo_image_surface_get_height(s), buf_w, buf_h);
      logged = 1;
    }
    if (pending) cairo_surface_destroy(pending);
    pending = s;
    frame_dirty = 1;
  }
}

// Snapshot polling: fires at g_interval but only requests a (CPU-expensive)
// snapshot when page_dirty is set — which now only happens on actual
// DOM mutations, canvas draws, or CSS animation ticks (500ms), NOT on every
// rAF frame.
static gboolean poll_snapshot(gpointer data) {
  (void)data;
  if (webview && loaded && !busy && page_dirty) {
    page_dirty = 0;
    busy = 1;
    webkit_web_view_get_snapshot(
        WEBKIT_WEB_VIEW(webview), WEBKIT_SNAPSHOT_REGION_VISIBLE,
        WEBKIT_SNAPSHOT_OPTIONS_NONE, NULL, shot_done, NULL);
  }
  return TRUE;
}

// Snapshot size can differ from the surface size (e.g. with --zoom, WebKit
// renders at a different pixel density). Scale it to exactly fill the surface
// so the wallpaper always matches the screen, and keep input coords in sync.
static double snap_scale_x, snap_scale_y;

static void web_render(cairo_t *cr) {
  if (direct_mode) return;  // paints itself, nothing to composite
  if (frame_dirty && pending) {
    int sw = cairo_image_surface_get_width(pending);
    int sh = cairo_image_surface_get_height(pending);
    if (sw > 0 && sh > 0) {
      snap_scale_x = (double)sw / buf_w;
      snap_scale_y = (double)sh / buf_h;
    }
    cairo_save(cr);
    cairo_scale(cr, 1.0 / snap_scale_x, 1.0 / snap_scale_y);
    cairo_set_source_surface(cr, pending, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);
    frame_dirty = 0;
  }
}

static int web_needs_frame(void) {
  if (direct_mode) return 0;
  // Only commit a wallpaper frame when a fresh snapshot arrived (or while
  // waiting for the very first one). Static pages cost ~0 CPU afterwards.
  return frame_dirty || (!pending && loaded);
}

static void web_input(const LwallInput *ev) {
  if (direct_mode) {
    // Pointer events reach the web view natively through X (the embedded
    // window is under the cursor); re-injecting them via GTK would double
    // every click. Keyboard still needs the synthetic path because an
    // override-redirect desktop window never gets X focus.
    if (ev->type != LW_INPUT_KEY_DOWN && ev->type != LW_INPUT_KEY_UP) return;
  }
  if (!webview || !gtk_widget_get_window(webview)) return;
  GdkWindow *win = gtk_widget_get_window(webview);
  guint32 t = gtk_get_current_event_time();
  GdkEvent *ge = NULL;
  // Map surface coordinates back to the WebKit page coordinate space.
  double px = ev->x * (snap_scale_x > 0 ? snap_scale_x : 1.0);
  double py = ev->y * (snap_scale_y > 0 ? snap_scale_y : 1.0);
  switch (ev->type) {
    case LW_INPUT_MOTION:
      ge = gdk_event_new(GDK_MOTION_NOTIFY);
      ge->motion.window = g_object_ref(win);
      ge->motion.device = input_pointer;
      ge->motion.time = t;
      ge->motion.x = px;
      ge->motion.y = py;
      ge->motion.x_root = px;
      ge->motion.y_root = py;
      ge->motion.state = ev->mods;
      ge->motion.is_hint = FALSE;
      break;
    case LW_INPUT_PRESS:
    case LW_INPUT_RELEASE:
      ge = gdk_event_new(ev->type == LW_INPUT_PRESS ? GDK_BUTTON_PRESS
                                                    : GDK_BUTTON_RELEASE);
      ge->button.window = g_object_ref(win);
      ge->button.device = input_pointer;
      ge->button.time = t;
      ge->button.x = px;
      ge->button.y = py;
      ge->button.button = ev->button;
      ge->button.state = ev->mods;
      break;
    case LW_INPUT_SCROLL:
      ge = gdk_event_new(GDK_SCROLL);
      ge->scroll.window = g_object_ref(win);
      ge->scroll.device = input_pointer;
      ge->scroll.time = t;
      ge->scroll.x = px;
      ge->scroll.y = py;
      ge->scroll.state = ev->mods;
      ge->scroll.delta_x = ev->dx;
      ge->scroll.delta_y = ev->dy;
      ge->scroll.direction = ev->dy > 0 ? GDK_SCROLL_DOWN
                             : ev->dy < 0 ? GDK_SCROLL_UP : GDK_SCROLL_RIGHT;
      break;
    case LW_INPUT_KEY_DOWN:
    case LW_INPUT_KEY_UP:
      ge = gdk_event_new(ev->type == LW_INPUT_KEY_DOWN ? GDK_KEY_PRESS
                                                       : GDK_KEY_RELEASE);
      ge->key.window = g_object_ref(win);
      gdk_event_set_device(ge, input_keyboard);
      ge->key.time = t;
      ge->key.state = ev->mods;
      ge->key.keyval = ev->key;
      ge->key.hardware_keycode = ev->key;
      ge->key.group = 0;
      break;
    default:
      return;
  }
  gtk_widget_event(webview, ge);
  gdk_event_free(ge);
}

static int web_init(const char *path) {
  char *abs = g_canonicalize_filename(path, NULL);
  char *uri = NULL;
  if (g_file_test(abs, G_FILE_TEST_IS_DIR)) {
    www_root = g_strdup(abs);
    uri = start_http_server("index.html");
    fprintf(stderr, "lwall[web]: serving dist '%s'\n", abs);
  } else {
    char *dir = g_path_get_dirname(abs);
    char *base = g_path_get_basename(abs);
    www_root = g_strdup(dir);
    uri = start_http_server(base);
    g_free(dir);
    g_free(base);
  }
  g_free(abs);
  if (!uri) {
    fprintf(stderr, "lwall[web]: cannot serve '%s'\n", path);
    return -1;
  }
  if (!gtk_init_check(NULL, NULL)) {
    fprintf(stderr, "lwall[web]: GTK init failed\n");
    return -1;
  }
  direct_mode = g_backend == BK_X11 && x11_native_display() &&
                GDK_IS_X11_DISPLAY(gdk_display_get_default());
  if (direct_mode) {
    webwin = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_decorated(GTK_WINDOW(webwin), FALSE);
  } else {
    webwin = gtk_offscreen_window_new();
  }
  WebKitUserContentManager *ucm = webkit_user_content_manager_new();
  webkit_user_content_manager_add_script(
      ucm, webkit_user_script_new(AUDIO_UNLOCK_JS,
                                  WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
                                  WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
                                  NULL, NULL));
  if (!direct_mode) {
    webkit_user_content_manager_add_script(
        ucm, webkit_user_script_new(DAMAGE_JS,
                                    WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
                                    WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
                                    NULL, NULL));
    webkit_user_content_manager_register_script_message_handler(ucm,
                                                                "lwallDirty");
  }
  if (g_throttle_raf) {
    char *raf_js = raf_throttle_js();
    webkit_user_content_manager_add_script(
        ucm, webkit_user_script_new(raf_js, WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
                                    WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
                                    NULL, NULL));
    g_free(raf_js);
  }
  // Zoom: direct mode supports the native zoom level (applied via settings
  // below); the offscreen snapshot path does not, so there it is emulated as
  // CSS zoom on <html>.
  if (!direct_mode && g_zoom != 1.0) {
    char *js = g_strdup_printf(
        "document.addEventListener('DOMContentLoaded',function(){"
        "document.documentElement.style.zoom='%f';"
        "document.documentElement.style.width='%dpx';"
        "document.documentElement.style.height='%dpx';},true);",
        g_zoom, (int)(buf_w / g_zoom), (int)(buf_h / g_zoom));
    webkit_user_content_manager_add_script(
        ucm, webkit_user_script_new(js, WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
                                    WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
                                    NULL, NULL));
    g_free(js);
  }
  g_signal_connect(ucm, "script-message-received::lwallDirty",
                   G_CALLBACK(on_dirty), NULL);
  webview = webkit_web_view_new_with_user_content_manager(ucm);
  g_object_unref(ucm);

  WebKitSettings *settings = webkit_web_view_get_settings(WEBKIT_WEB_VIEW(webview));
  webkit_settings_set_enable_webaudio(settings, TRUE);
  webkit_settings_set_media_playback_requires_user_gesture(settings, FALSE);
  webkit_settings_set_media_playback_allows_inline(settings, TRUE);
  if (direct_mode) {
    if (g_zoom != 1.0)
      webkit_web_view_set_zoom_level(WEBKIT_WEB_VIEW(webview), g_zoom);
    const char *accel = getenv("LWALL_WEB_ACCEL");
    WebKitHardwareAccelerationPolicy policy =
        WEBKIT_HARDWARE_ACCELERATION_POLICY_ON_DEMAND;
    if (accel && !strcmp(accel, "always"))
      policy = WEBKIT_HARDWARE_ACCELERATION_POLICY_ALWAYS;
    else if (accel && !strcmp(accel, "never"))
      policy = WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER;
    webkit_settings_set_hardware_acceleration_policy(settings, policy);
  } else {
    // Offscreen GtkOffscreenWindow has no GL backend. Forcing accelerated
    // compositing makes GDK abort with "backend does not support OpenGL",
    // especially on large surfaces. Software rendering is also cheaper here.
    webkit_settings_set_hardware_acceleration_policy(
        settings, WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER);
  }

  // Wallpaper pages are short-lived; minimize WebKit cache/process footprint.
  webkit_web_context_set_cache_model(webkit_web_view_get_context(
      WEBKIT_WEB_VIEW(webview)), WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER);

  // Direct mode renders at native resolution (GPU handles the cost); the
  // snapshot path scales down via --render-scale to cut rasterization work.
  int vw, vh;
  if (direct_mode) {
    vw = buf_w;
    vh = buf_h;
  } else {
    double rs = g_render_scale;
    vw = (int)(buf_w * rs);
    vh = (int)(buf_h * rs);
    if (vw < 1) vw = 1;
    if (vh < 1) vh = 1;
  }
  render_w = vw;
  render_h = vh;
  gtk_widget_set_size_request(webview, vw, vh);
  gtk_container_add(GTK_CONTAINER(webwin), webview);
  GdkDisplay *disp = gtk_widget_get_display(webview);
  GdkSeat *gseat = gdk_display_get_default_seat(disp);
  if (gseat) {
    input_pointer = gdk_seat_get_pointer(gseat);
    input_keyboard = gdk_seat_get_keyboard(gseat);
  }
  g_signal_connect(webview, "load-changed", G_CALLBACK(on_load), NULL);
  if (direct_mode) {
    // A normal top-level GTK window, like a browser: WebKit owns its own
    // X window and composites straight to it. Mark it as a desktop window
    // (override-redirect + _NET_WM_WINDOW_TYPE_DESKTOP) and lower it below
    // normal windows. Reparenting into a custom host breaks WebKit's
    // accelerated compositing (blank output), so it must stay top-level.
    gtk_window_set_type_hint(GTK_WINDOW(webwin), GDK_WINDOW_TYPE_HINT_DESKTOP);
    gtk_window_move(GTK_WINDOW(webwin), g_x, g_y);
    gtk_widget_realize(webwin);
    GdkWindow *gw = gtk_widget_get_window(webwin);
    Display *xd = x11_native_display();
    Window xid = GDK_WINDOW_XID(gw);
    XSetWindowAttributes swa;
    memset(&swa, 0, sizeof(swa));
    swa.override_redirect = True;
    XChangeWindowAttributes(xd, xid, CWOverrideRedirect, &swa);
    Atom wm_type = XInternAtom(xd, "_NET_WM_WINDOW_TYPE", False);
    Atom wm_desk = XInternAtom(xd, "_NET_WM_WINDOW_TYPE_DESKTOP", False);
    XChangeProperty(xd, xid, wm_type, XA_ATOM, 32, PropModeReplace,
                    (unsigned char *)&wm_desk, 1);
    XMoveResizeWindow(xd, xid, g_x, g_y, vw, vh);
    if (g_layer >= LAYER_TOP)
      XRaiseWindow(xd, xid);
    else
      XLowerWindow(xd, xid);
    XSync(xd, False);
    fprintf(stderr, "lwall[web]: direct X11 window 0x%lx (%dx%d+%d+%d)\n",
            (unsigned long)xid, vw, vh, g_x, g_y);
  } else {
    poll_source = g_timeout_add(g_interval, poll_snapshot, NULL);
  }
  gtk_widget_show_all(webwin);
  fprintf(stderr, "lwall[web]: loading %s (render %dx%d%s%s)\n", uri, vw, vh,
          g_throttle_raf ? ", rAF-throttled" : "", g_keys ? ", keys" : "");
  webkit_web_view_load_uri(WEBKIT_WEB_VIEW(webview), uri);
  g_free(uri);
  return 0;
}

static void web_shutdown(void) {
  if (poll_source) { g_source_remove(poll_source); poll_source = 0; }
  if (pending) cairo_surface_destroy(pending);
  pending = NULL;
  webview = NULL;
  webwin = NULL;
  direct_mode = 0;
  input_pointer = NULL;
  input_keyboard = NULL;
  audio_gesture_done = 0;
  loaded = 0;
  frame_dirty = 0;
  if (http_server) {
    soup_server_disconnect(http_server);
    g_object_unref(http_server);
    http_server = NULL;
  }
  g_free(www_root);
  www_root = NULL;
}

const LwallPlugin *lwall_plugin_web(void) {
  static const LwallPlugin p = {"html/css/js", 1, web_init, web_render,
                                web_needs_frame, web_input, web_shutdown};
  return &p;
}
