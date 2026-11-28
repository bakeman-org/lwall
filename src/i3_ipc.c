// Optional i3 workspace tracking.
// - --workspace-map: one instance switches projects on workspace focus.
// - -w N: this instance is pinned to workspace N and only paints when active.
#include "i3_ipc.h"
#include "lwall.h"

#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define MAX_MAPS 64

typedef struct {
  char key[64];
  char path[512];
} WsMap;

static WsMap maps[MAX_MAPS];
static int map_count;
static int fd = -1;
static GIOChannel *ch;
static guint watch;
static GString *buf;
static char current_path[512];
static int pin_workspace;
static int was_active;

static void parse_map(const char *spec) {
  if (!spec || !*spec) return;
  char *copy = g_strdup(spec);
  gchar **parts = g_strsplit(copy, ",", -1);
  for (int i = 0; parts[i] && map_count < MAX_MAPS; i++) {
    char *eq = strchr(parts[i], '=');
    if (!eq || eq == parts[i] || !eq[1]) continue;
    *eq = '\0';
    gchar *key = g_strstrip(parts[i]);
    gchar *path = g_strstrip(eq + 1);
    snprintf(maps[map_count].key, sizeof(maps[0].key), "%s", key);
    snprintf(maps[map_count].path, sizeof(maps[0].path), "%s", path);
    map_count++;
  }
  g_strfreev(parts);
  g_free(copy);
}

static const char *find_path(const char *name, unsigned num) {
  for (int i = 0; i < map_count; i++) {
    if (name && !strcmp(maps[i].key, name)) return maps[i].path;
  }
  char numkey[32];
  snprintf(numkey, sizeof(numkey), "%u", num);
  for (int i = 0; i < map_count; i++) {
    if (!strcmp(maps[i].key, numkey)) return maps[i].path;
  }
  return NULL;
}

static void json_string_field(const char *json, const char *key,
                              char *out, size_t outsz) {
  *out = '\0';
  if (!json) return;
  char needle[128];
  snprintf(needle, sizeof(needle), "\"%s\"", key);
  const char *p = strstr(json, needle);
  if (!p) return;
  p += strlen(needle);
  while (*p == ' ' || *p == '\t' || *p == ':') p++;
  if (*p != '"') return;
  p++;
  size_t n = 0;
  while (*p && *p != '"' && n + 1 < outsz) {
    if (*p == '\\' && p[1]) p++;
    out[n++] = *p++;
  }
  out[n] = '\0';
}

static unsigned json_uint_field(const char *json, const char *key) {
  if (!json) return 0;
  char needle[128];
  snprintf(needle, sizeof(needle), "\"%s\"", key);
  const char *p = strstr(json, needle);
  if (!p) return 0;
  p += strlen(needle);
  while (*p == ' ' || *p == '\t' || *p == ':') p++;
  return (unsigned)strtoul(p, NULL, 10);
}

static const char *find_field_before(const char *json, const char *limit,
                                     const char *key) {
  char needle[128];
  snprintf(needle, sizeof(needle), "\"%s\":", key);
  size_t n = strlen(needle);
  if (!json || !limit || limit < json || (size_t)(limit - json) < n)
    return NULL;
  for (const char *p = limit - n; p >= json; p--)
    if (!strncmp(p, needle, n)) return p + n;
  return NULL;
}

static unsigned json_uint_before(const char *json, const char *limit,
                                 const char *key) {
  const char *p = find_field_before(json, limit, key);
  if (!p) return 0;
  while (*p == ' ' || *p == '\t') p++;
  return (unsigned)strtoul(p, NULL, 10);
}

static void json_string_before(const char *json, const char *limit,
                               const char *key, char *out, size_t outsz) {
  *out = '\0';
  const char *p = find_field_before(json, limit, key);
  if (!p) return;
  while (*p == ' ' || *p == '\t') p++;
  if (*p != '"') return;
  p++;
  size_t n = 0;
  while (*p && *p != '"' && n + 1 < outsz) {
    if (*p == '\\' && p[1]) p++;
    out[n++] = *p++;
  }
  out[n] = '\0';
}

static void apply_focus(const char *name, unsigned num) {
  if (pin_workspace > 0) {
    int active = ((int)num == pin_workspace);
    g_workspace_active = active;
    if (active && !was_active) {
      LW_VLOG("lwall[i3]: workspace %d activated\n", pin_workspace);
      if (g_backend == BK_X11) x11_set_workspace_visible(TRUE);
      if (g_plugin && g_plugin->control) g_plugin->control("activate");
    }
    if (!active && was_active && g_backend == BK_X11) {
      x11_set_workspace_visible(FALSE);
      x11_release_root_delayed();
    }
    was_active = active;
    return;
  }

  const char *path = find_path(name, num);
  if (!path) {
    LW_VLOG("lwall[i3]: workspace %s (%u) has no wallpaper mapping\n",
            name, num);
    return;
  }
  if (!strcmp(current_path, path)) return;
  if (!g_plugin || !g_plugin->control) {
    fprintf(stderr, "lwall[i3]: plugin has no control interface\n");
    return;
  }
  char *cmd = g_strdup_printf("script %s", path);
  LW_VLOG("lwall[i3]: workspace %s (%u) -> %s\n", name, num, path);
  int rc = g_plugin->control(cmd);
  if (rc == 0) snprintf(current_path, sizeof(current_path), "%s", path);
  else fprintf(stderr, "lwall[i3]: script switch failed (%d)\n", rc);
  g_free(cmd);
}

static void apply_workspace(const char *payload) {
  char change[64];
  json_string_field(payload, "change", change, sizeof(change));
  if (strcmp(change, "focus")) return;
  const char *cur = strstr(payload, "\"current\":");
  if (!cur) return;
  char name[128];
  json_string_field(cur, "name", name, sizeof(name));
  unsigned num = json_uint_field(cur, "num");
  apply_focus(name, num);
}

static void apply_workspaces_reply(const char *payload) {
  const char *focus = strstr(payload, "\"focused\":true");
  if (!focus) return;
  char name[128];
  json_string_before(payload, focus, "name", name, sizeof(name));
  unsigned num = json_uint_before(payload, focus, "num");
  LW_VLOG("lwall[i3]: initial workspace %s (%u)\n", name, num);
  apply_focus(name, num);
}

static gboolean on_i3_ready(GIOChannel *src, GIOCondition cond, gpointer data) {
  (void)src; (void)data;
  if (cond & (G_IO_ERR | G_IO_HUP)) return FALSE;
  char tmp[4096];
  gsize len = 0;
  GError *err = NULL;
  GIOStatus st = g_io_channel_read_chars(ch, tmp, sizeof(tmp), &len, &err);
  if (err) { g_error_free(err); err = NULL; }
  LW_VLOG("lwall[i3]: read %zu bytes status=%d\n", len, st);
  if (len) g_string_append_len(buf, tmp, len);
  if (st == G_IO_STATUS_AGAIN) return TRUE;

  while (buf->len >= 14) {
    uint32_t plen, type;
    memcpy(&plen, buf->str + 6, 4);
    memcpy(&type, buf->str + 10, 4);
    if (buf->len < 14 + plen) break;
    // i3 marks events with the high bit set: 0x80000000 | event_type.
    // Workspace event type is 0.
    uint32_t event_type = type & 0x7fffffffu;
    if ((type & 0x80000000u) && event_type == 0 && plen > 0) {
      char *payload = g_strndup(buf->str + 14, plen);
      apply_workspace(payload);
      g_free(payload);
    } else if (type == 1 && plen > 0) {
      char *payload = g_strndup(buf->str + 14, plen);
      apply_workspaces_reply(payload);
      g_free(payload);
    } else {
      LW_VLOG("lwall[i3]: message type=%u len=%u\n", type, plen);
    }
    g_string_erase(buf, 0, 14 + plen);
  }
  return st != G_IO_STATUS_EOF;
}

static gboolean socket_connectable(const char *path) {
  if (!path || !*path) return FALSE;
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) return FALSE;
  struct sockaddr_un addr;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
  int ok = connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0;
  close(fd);
  return ok;
}

static int pick_live_socket(glob_t *g, char *out, size_t outsz) {
  for (size_t i = 0; i < g->gl_pathc; i++) {
    if (socket_connectable(g->gl_pathv[i])) {
      snprintf(out, outsz, "%s", g->gl_pathv[i]);
      return 0;
    }
  }
  return -1;
}

static int find_socket(char *out, size_t outsz) {
  const char *env = getenv("I3_SOCKET_PATH");
  if (env && *env) {
    snprintf(out, outsz, "%s", env);
    return socket_connectable(out) ? 0 : -1;
  }
  const char *runtime = getenv("XDG_RUNTIME_DIR");
  if (runtime && *runtime) {
    char pattern[512];
    snprintf(pattern, sizeof(pattern), "%s/i3/ipc-socket.*", runtime);
    glob_t g;
    if (glob(pattern, 0, NULL, &g) == 0) {
      int rc = pick_live_socket(&g, out, outsz);
      globfree(&g);
      if (rc == 0) return 0;
    } else {
      globfree(&g);
    }
  }
  char fallback[256];
  snprintf(fallback, sizeof(fallback), "/run/user/%u/i3/ipc-socket.*",
           (unsigned)getuid());
  glob_t g;
  if (glob(fallback, 0, NULL, &g) == 0) {
    int rc = pick_live_socket(&g, out, outsz);
    globfree(&g);
    if (rc == 0) return 0;
  } else {
    globfree(&g);
  }
  return -1;
}

static int send_i3_message(unsigned type, const char *payload) {
  unsigned plen = payload ? (unsigned)strlen(payload) : 0;
  unsigned char hdr[14];
  memcpy(hdr, "i3-ipc", 6);
  memcpy(hdr + 6, &plen, 4);
  memcpy(hdr + 10, &type, 4);
  if (write(fd, hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr)) return -1;
  if (plen && write(fd, payload, plen) != (ssize_t)plen) return -1;
  return 0;
}

int i3_ipc_init(const char *spec, int workspace_pin) {
  pin_workspace = workspace_pin;
  was_active = 0;
  g_workspace_active = 0;
  if (pin_workspace <= 0) {
    if (!spec || !*spec) {
      fprintf(stderr, "lwall[i3]: empty workspace map\n");
      return -1;
    }
    parse_map(spec);
    if (!map_count) {
      fprintf(stderr, "lwall[i3]: empty workspace map\n");
      return -1;
    }
  }

  char path[108];
  if (find_socket(path, sizeof(path)) != 0) {
    fprintf(stderr, "lwall[i3]: cannot find i3 IPC socket\n");
    return -1;
  }
  fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  struct sockaddr_un addr;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
  if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
    fprintf(stderr, "lwall[i3]: connect %s failed: %s\n", path,
            strerror(errno));
    close(fd);
    fd = -1;
    return -1;
  }

  if (send_i3_message(2, "[\"workspace\"]") != 0 ||
      send_i3_message(1, "") != 0) {  // GET_WORKSPACES
    fprintf(stderr, "lwall[i3]: subscribe/query failed\n");
    close(fd);
    fd = -1;
    return -1;
  }

  int flags = fcntl(fd, F_GETFL, 0);
  if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  buf = g_string_new(NULL);
  ch = g_io_channel_unix_new(fd);
  g_io_channel_set_encoding(ch, NULL, NULL);  // binary i3-ipc frames
  g_io_channel_set_close_on_unref(ch, TRUE);
  watch = g_io_add_watch(ch, G_IO_IN | G_IO_ERR | G_IO_HUP, on_i3_ready, NULL);
  if (pin_workspace > 0)
    fprintf(stderr, "lwall[i3]: 绑定 workspace %d，通过 %s 跟踪\n",
            pin_workspace, path);
  else
    fprintf(stderr, "lwall[i3]: tracking workspaces via %s (%d mappings)\n",
            path, map_count);
  return 0;
}

void i3_ipc_stop(void) {
  if (watch) { g_source_remove(watch); watch = 0; }
  if (ch) { g_io_channel_unref(ch); ch = NULL; }
  if (fd >= 0) { close(fd); fd = -1; }
  if (buf) { g_string_free(buf, TRUE); buf = NULL; }
  current_path[0] = '\0';
  pin_workspace = 0;
  was_active = 0;
  g_workspace_active = 0;
}
