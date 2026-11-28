// Offscreen WebKit plugin: render any .html file or web dist directory into
// the wallpaper surface via snapshot. A local HTTP server (libsoup) serves the
// files so ES modules / fetch / Workers work. A generic document-start script
// records every AudioContext and resumes them on the first user gesture; a
// synthetic keyboard gesture (with a valid GdkDevice) is injected once after
// load, so WebAudio pages are allowed to produce sound. No page-specific
// logic lives here.
#include "lwall.h"
#include <gtk/gtk.h>
#include <webkit2/webkit2.h>
#include <jsc/jsc.h>
#include <libsoup/soup.h>
#include <stdio.h>

static GtkWidget *webwin;
static GtkWidget *webview;
static cairo_surface_t *pending;
static int busy, loaded, frame_dirty;
static SoupServer *http_server;
static char *www_root;
static guint poll_source;
static guint snapshot_watchdog;
static int audio_gesture_done;
static int page_dirty;
static GdkDevice *input_pointer, *input_keyboard;
static gint64 snapshot_start;
static gboolean poll_snapshot(gpointer data);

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

// Verbose diagnostics: record page errors + console.error into __lwallLogs
// so the delayed probe can dump them. Injected only with --verbose.
static const char *DIAG_HOOK_JS =
    "(function(){"
    "window.__lwallLogs=[];"
    "function log(t){if(window.__lwallLogs.length<50)"
    "window.__lwallLogs.push(String(t).slice(0,200));}"
    "window.addEventListener('error',function(e){"
    "log('ERR:'+(e.message||'?')+' @'+(e.filename||'')+':'+e.lineno);});"
    "window.addEventListener('unhandledrejection',function(e){"
    "log('REJ:'+(e.reason&&e.reason.message||e.reason));});"
    "var ce=console.error;"
    "console.error=function(){"
    "log('CERR:'+Array.prototype.join.call(arguments,' '));"
    "ce.apply(console,arguments);};"
    "})();";

// Damage detection (snapshot path only): DOM mutations, canvas draws, CSS
// animations, scrolling, and rAF. Scrolling does not mutate the DOM, but the
// wallpaper must repaint for the page to feel like a normal browser viewport.
// rAF signals are inherent to the snapshot model — canvas-driven pages
// continuously change, so dirty must fire. armAnim self-stops when no CSS
// animations exist (zero cost on static pages).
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
    "document.addEventListener('scroll',function(){dirty();armAnim();},true);"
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
  LW_VLOG("lwall[web]: %s %s\n", method, rel);
  char *full = g_build_filename(www_root, rel, NULL);
  char *canonical = g_canonicalize_filename(full, NULL);
  g_free(full);
  if (!canonical || !g_str_has_prefix(canonical, www_root)) {
    soup_server_message_set_status(msg, SOUP_STATUS_FORBIDDEN, NULL);
    g_free(canonical);
    g_free(decoded);
    return;
  }
  if (g_file_test(canonical, G_FILE_TEST_IS_DIR)) {
    char *idx = g_build_filename(canonical, "index.html", NULL);
    g_free(canonical);
    canonical = idx;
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
  const char *mime = mime_for(canonical);
  // Cache aggressively: assets are served from a local dist that doesn't
  // change while lwall runs. Without this WebKit re-fetches large PNG/MP3
  // files on reload and asset loads become visibly slow.
  GFile *gf = g_file_new_for_path(canonical);
  GFileInfo *info = g_file_query_info(
      gf, G_FILE_ATTRIBUTE_TIME_MODIFIED "," G_FILE_ATTRIBUTE_STANDARD_SIZE,
      G_FILE_QUERY_INFO_NONE, NULL, NULL);
  if (info) {
    guint64 mtime = g_file_info_get_attribute_uint64(
        info, G_FILE_ATTRIBUTE_TIME_MODIFIED);
    char *etag = g_strdup_printf("\"%llu-%llu\"", (unsigned long long)mtime,
                                 (unsigned long long)len);
    SoupMessageHeaders *hdrs =
        soup_server_message_get_response_headers(msg);
    soup_message_headers_append(hdrs, "Cache-Control",
                                "public, max-age=86400");
    soup_message_headers_append(hdrs, "ETag", etag);
    soup_server_message_set_status(msg, SOUP_STATUS_OK, NULL);
    g_free(etag);
    g_object_unref(info);
  }
  g_object_unref(gf);
  soup_server_message_set_response(msg, mime, SOUP_MEMORY_TAKE, content, len);
  if (!info) soup_server_message_set_status(msg, SOUP_STATUS_OK, NULL);
  LW_VLOG("lwall[web]: 200 %s (%zu bytes, %s)\n", rel, len, mime);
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
  LW_VLOG("lwall[web]: listening on port %d\n", g_uri_get_port(uris->data));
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
  LW_VLOG("lwall[web]: damage signal\n");
  page_dirty = 1;
}

// Verbose diagnostics: dump page logs, canvas list, and the WebGL backend
// WebKit selected (used to debug WebGL/PixiJS black screens).
static void diag_report(GObject *src, GAsyncResult *res, gpointer data) {
  (void)data;
  GError *err = NULL;
  JSCValue *v =
      webkit_web_view_evaluate_javascript_finish(WEBKIT_WEB_VIEW(src), res, &err);
  if (err) {
    fprintf(stderr, "lwall[web][diag]: eval failed: %s\n", err->message);
    g_error_free(err);
    return;
  }
  if (!v) return;
  char *s = jsc_value_to_string(v);
  fprintf(stderr, "lwall[web][diag]: %s\n", s ? s : "?");
  g_free(s);
  g_object_unref(v);
}

static gboolean diag_probe(gpointer data) {
  (void)data;
  if (!webview) return FALSE;
  const char *js =
      "(function(){"
      "var out={logs:(window.__lwallLogs||[]).slice(-12),canvases:[]};"
      "document.querySelectorAll('canvas').forEach(function(c){"
      "out.canvases.push(c.width+'x'+c.height);});"
      "var t=document.createElement('canvas');t.width=64;t.height=64;"
      "var g=t.getContext('webgl2')||t.getContext('webgl');"
      "out.gl=g?(String(g.getParameter(g.RENDERER)).slice(0,60)+' / '+"
      "String(g.getParameter(g.VERSION)).slice(0,40)):'NULL';"
      "return JSON.stringify(out);"
      "})()";
  webkit_web_view_evaluate_javascript(WEBKIT_WEB_VIEW(webview), js, -1, NULL,
                                      "lwall-diag", NULL, diag_report, NULL);
  return FALSE;
}

static void on_load(WebKitWebView *v, WebKitLoadEvent ev, gpointer data) {
  (void)data;
  const char *uri = webkit_web_view_get_uri(v);
  LW_VLOG("lwall[web]: load event %d uri=%s\n", ev, uri ? uri : "-");
  // A new navigation invalidates any snapshot still in flight — otherwise the
  // previous snapshot's pending callback keeps `busy` set and the wallpaper
  // stays on the old page until the watchdog fires.
  if (ev == WEBKIT_LOAD_STARTED || ev == WEBKIT_LOAD_FINISHED) {
    if (snapshot_watchdog) {
      g_source_remove(snapshot_watchdog);
      snapshot_watchdog = 0;
    }
    busy = 0;
    page_dirty = 1;
  }
  if (ev == WEBKIT_LOAD_FINISHED) {
    loaded = 1;
    fprintf(stderr, "lwall[web]: page loaded %s\n", uri ? uri : "-");
    poll_snapshot(NULL);  // don't wait a full interval for the first frame
    if (!audio_gesture_done)
      g_timeout_add(1500, inject_audio_gesture, NULL);
    if (g_verbose) {
      g_timeout_add(8000, diag_probe, NULL);
      g_timeout_add(25000, diag_probe, NULL);
    }
  }
}

static gboolean on_load_failed(WebKitWebView *v, WebKitLoadEvent ev,
                               const char *uri, GError *err, gpointer data) {
  (void)v; (void)ev; (void)data;
  fprintf(stderr, "lwall[web]: load failed %s: %s\n", uri,
          err ? err->message : "?");
  return FALSE;
}

static void shot_done(GObject *src, GAsyncResult *res, gpointer data) {
  (void)src; (void)data;
  GError *err = NULL;
  cairo_surface_t *s = webkit_web_view_get_snapshot_finish(
      WEBKIT_WEB_VIEW(src), res, &err);
  int elapsed = snapshot_start
                    ? (g_get_monotonic_time() - snapshot_start) / 1000
                    : 0;
  busy = 0;
  if (snapshot_watchdog) {
    g_source_remove(snapshot_watchdog);
    snapshot_watchdog = 0;
  }
  if (err) {
    fprintf(stderr, "lwall[web]: snapshot (%dms): %s\n", elapsed, err->message);
    g_error_free(err);
    page_dirty = 1;  // retry on the next poll instead of going dark
    return;
  }
  if (s) {
    LW_VLOG("lwall[web]: snapshot took %dms\n", elapsed);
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
  } else {
    page_dirty = 1;  // empty snapshot: ask again instead of freezing
  }
}

// Snapshot polling: fires at g_interval but only requests a (CPU-expensive)
// snapshot when page_dirty is set — which now only happens on actual
// DOM mutations, canvas draws, or CSS animation ticks (500ms), NOT on every
// rAF frame.
static gboolean snapshot_timeout(gpointer data) {
  (void)data;
  snapshot_watchdog = 0;
  if (busy) {
    fprintf(stderr, "lwall[web]: snapshot timeout, retrying\n");
    busy = 0;
    page_dirty = 1;
  }
  return FALSE;
}

static gboolean poll_snapshot(gpointer data) {
  (void)data;
  if (webview && loaded && !busy && page_dirty) {
    page_dirty = 0;
    busy = 1;
    snapshot_start = g_get_monotonic_time();
    LW_VLOG("lwall[web]: requesting snapshot\n");
    snapshot_watchdog = g_timeout_add_seconds(5, snapshot_timeout, NULL);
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
  // Only commit a wallpaper frame when a fresh snapshot arrived (or while
  // waiting for the very first one). Static pages cost ~0 CPU afterwards.
  return frame_dirty || (!pending && loaded);
}

static void web_nav_js(const char *js) {
  webkit_web_view_evaluate_javascript(WEBKIT_WEB_VIEW(webview), js, -1, NULL,
                                      "lwall-nav", NULL, NULL, NULL);
}

static void web_input(const LwallInput *ev) {
  if (!webview || !gtk_widget_get_window(webview)) return;
  // Browser-like navigation via JS history/location — this goes through the
  // same path a native page would use and doesn't depend on WebKit's
  // shortcut handling of synthetic key events.
  if (g_nav) {
    if (ev->type == LW_INPUT_KEY_DOWN && (ev->mods & GDK_MOD1_MASK)) {
      if (ev->key == GDK_KEY_Left) {
        LW_VLOG("lwall[web]: nav back\n");
        web_nav_js("history.back();");
        return;
      }
      if (ev->key == GDK_KEY_Right) {
        LW_VLOG("lwall[web]: nav forward\n");
        web_nav_js("history.forward();");
        return;
      }
    }
    if (ev->type == LW_INPUT_PRESS && (ev->button == 8 || ev->button == 9)) {
      LW_VLOG("lwall[web]: nav %s\n", ev->button == 8 ? "back" : "forward");
      web_nav_js(ev->button == 8 ? "history.back();" : "history.forward();");
      return;
    }
  }
  // Browser-like refresh/stop: F5 or Ctrl+R reloads, Escape stops loading.
  if (ev->type == LW_INPUT_KEY_DOWN) {
    if (ev->key == GDK_KEY_F5 ||
        (ev->key == GDK_KEY_r && (ev->mods & GDK_CONTROL_MASK))) {
      LW_VLOG("lwall[web]: page reload\n");
      web_nav_js("location.reload();");
      return;
    }
    if (ev->key == GDK_KEY_Escape) {
      LW_VLOG("lwall[web]: page stop\n");
      web_nav_js("window.stop();");
      return;
    }
  }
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
  busy = 0;
  loaded = 0;
  frame_dirty = 0;
  page_dirty = 0;
  snapshot_watchdog = 0;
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
  webwin = gtk_offscreen_window_new();
  WebKitUserContentManager *ucm = webkit_user_content_manager_new();
  webkit_user_content_manager_add_script(
      ucm, webkit_user_script_new(AUDIO_UNLOCK_JS,
                                  WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
                                  WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
                                  NULL, NULL));
  if (g_verbose) {
    webkit_user_content_manager_add_script(
        ucm, webkit_user_script_new(DIAG_HOOK_JS,
                                    WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
                                    WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
                                    NULL, NULL));
  }
  webkit_user_content_manager_add_script(
      ucm, webkit_user_script_new(DAMAGE_JS,
                                  WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
                                  WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
                                  NULL, NULL));
  webkit_user_content_manager_register_script_message_handler(ucm, "lwallDirty");
  if (g_throttle_raf) {
    char *raf_js = raf_throttle_js();
    webkit_user_content_manager_add_script(
        ucm, webkit_user_script_new(raf_js, WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
                                    WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
                                    NULL, NULL));
    g_free(raf_js);
  }
  // WebKitGTK's set_zoom_level() does not affect offscreen snapshots, so apply
  // the zoom as a CSS style on <html> via a document-start script instead.
  if (g_zoom != 1.0) {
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
  LW_VLOG("lwall[web]: scripts diagnostics=%d raf_throttle=%d zoom=%.2f\n",
          g_verbose, g_throttle_raf, g_zoom);
  webview = webkit_web_view_new_with_user_content_manager(ucm);
  g_object_unref(ucm);

  WebKitSettings *settings = webkit_web_view_get_settings(WEBKIT_WEB_VIEW(webview));
  webkit_settings_set_enable_webaudio(settings, TRUE);
  webkit_settings_set_media_playback_requires_user_gesture(settings, FALSE);
  webkit_settings_set_media_playback_allows_inline(settings, TRUE);
  // Offscreen GtkOffscreenWindow has no GL backend. Forcing accelerated
  // compositing makes GDK abort with "backend does not support OpenGL",
  // especially on large surfaces. Software rendering is also cheaper here.
  webkit_settings_set_hardware_acceleration_policy(
      settings, WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER);

  // Wallpaper pages are short-lived; minimize WebKit cache/process footprint.
  webkit_web_context_set_cache_model(webkit_web_view_get_context(
      WEBKIT_WEB_VIEW(webview)), WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER);

  // Render at reduced resolution if user explicitly set --render-scale < 1.0.
  // Default 1.0 = native resolution (crisp). Upscaling a small snapshot is a
  // cheap cairo blit, but downscaling loses sharpness.
  double rs = g_render_scale;
  int vw = (int)(buf_w * rs), vh = (int)(buf_h * rs);
  if (vw < 1) vw = 1;
  if (vh < 1) vh = 1;
  LW_VLOG("lwall[web]: render %dx%d from surface %dx%d scale=%.2f\n", vw, vh,
          buf_w, buf_h, rs);
  gtk_widget_set_size_request(webview, vw, vh);
  gtk_container_add(GTK_CONTAINER(webwin), webview);
  GdkDisplay *disp = gtk_widget_get_display(webview);
  GdkSeat *gseat = gdk_display_get_default_seat(disp);
  if (gseat) {
    input_pointer = gdk_seat_get_pointer(gseat);
    input_keyboard = gdk_seat_get_keyboard(gseat);
  }
  g_signal_connect(webview, "load-changed", G_CALLBACK(on_load), NULL);
  g_signal_connect(webview, "load-failed", G_CALLBACK(on_load_failed), NULL);
  poll_source = g_timeout_add(g_interval, poll_snapshot, NULL);
  gtk_widget_show_all(webwin);
  gtk_widget_realize(webview);
  fprintf(stderr, "lwall[web]: loading %s (render %dx%d%s%s)\n", uri, vw, vh,
          g_throttle_raf ? ", rAF-throttled" : "", g_keys ? ", keys" : "");
  webkit_web_view_load_uri(WEBKIT_WEB_VIEW(webview), uri);
  g_free(uri);
  return 0;
}

static void web_shutdown(void) {
  LW_VLOG("lwall[web]: shutdown\n");
  if (poll_source) { g_source_remove(poll_source); poll_source = 0; }
  if (snapshot_watchdog) {
    g_source_remove(snapshot_watchdog);
    snapshot_watchdog = 0;
  }
  if (pending) cairo_surface_destroy(pending);
  pending = NULL;
  if (webwin) gtk_widget_destroy(webwin);
  webview = NULL;
  webwin = NULL;
  input_pointer = NULL;
  input_keyboard = NULL;
  audio_gesture_done = 0;
  loaded = 0;
  busy = 0;
  page_dirty = 0;
  frame_dirty = 0;
  if (http_server) {
    soup_server_disconnect(http_server);
    g_object_unref(http_server);
    http_server = NULL;
  }
  g_free(www_root);
  www_root = NULL;
}

static int web_control(const char *cmd) {
  if (!strcmp(cmd, "activate")) {
    page_dirty = 1;
    frame_dirty = 1;
    return 0;
  }
  if (!strncmp(cmd, "script ", 7)) {
    const char *path = cmd + 7;
    if (!*path) return -1;
    LW_VLOG("lwall[web]: IPC switch script to %s\n", path);
    web_shutdown();
    return web_init(path);
  }
  if (!webview) return -1;
  if (!strcmp(cmd, "back") || !strcmp(cmd, "prev")) {
    if (!webkit_web_view_can_go_back(WEBKIT_WEB_VIEW(webview))) return 1;
    LW_VLOG("lwall[web]: IPC navigate back\n");
    webkit_web_view_go_back(WEBKIT_WEB_VIEW(webview));
    return 0;
  }
  if (!strcmp(cmd, "forward") || !strcmp(cmd, "next")) {
    if (!webkit_web_view_can_go_forward(WEBKIT_WEB_VIEW(webview))) return 1;
    LW_VLOG("lwall[web]: IPC navigate forward\n");
    webkit_web_view_go_forward(WEBKIT_WEB_VIEW(webview));
    return 0;
  }
  if (!strcmp(cmd, "reload") || !strcmp(cmd, "refresh")) {
    LW_VLOG("lwall[web]: IPC reload\n");
    webkit_web_view_reload(WEBKIT_WEB_VIEW(webview));
    return 0;
  }
  if (!strcmp(cmd, "stop")) {
    LW_VLOG("lwall[web]: IPC stop\n");
    webkit_web_view_stop_loading(WEBKIT_WEB_VIEW(webview));
    page_dirty = 1;
    return 0;
  }
  return 2;
}

const LwallPlugin *lwall_plugin_web(void) {
  static const LwallPlugin p = {"html/css/js", 0, web_init, web_render,
                                web_needs_frame, web_input, web_control,
                                web_shutdown};
  return &p;
}
