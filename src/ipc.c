// Minimal Unix-socket control plane, similar to i3's IPC. Commands are
// newline-terminated ASCII lines; every command gets one response line.
#include "ipc.h"
#include "lwall.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int listen_fd = -1;
static GIOChannel *listen_ch;
static guint accept_watch;
static char server_path[108];

const char *lwall_ipc_default_path(void) {
  static char path[108];
  snprintf(path, sizeof(path), "/tmp/lwall-%u.sock", (unsigned)getuid());
  return path;
}

gboolean lwall_ipc_active(const char *path) {
  if (!path || !*path) path = lwall_ipc_default_path();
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

int lwall_ipc_command(const char *path, const char *cmd, char *resp,
                      size_t resp_sz) {
  if (!path || !*path) path = lwall_ipc_default_path();
  if (!cmd || !resp || resp_sz == 0) return -1;
  resp[0] = '\0';
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  struct sockaddr_un addr;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
  if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
    close(fd);
    return -1;
  }
  char line[1024];
  int n = snprintf(line, sizeof(line), "%s\n", cmd);
  if (n <= 0 || write(fd, line, (size_t)n) != (ssize_t)n) {
    close(fd);
    return -1;
  }
  ssize_t got = read(fd, resp, resp_sz - 1);
  close(fd);
  if (got <= 0) { resp[0] = '\0'; return -1; }
  resp[got] = '\0';
  return 0;
}

gboolean lwall_ipc_quit_and_wait(const char *path, guint timeout_ms) {
  char resp[256];
  if (lwall_ipc_active(path)) {
    if (lwall_ipc_command(path, "quit", resp, sizeof(resp)) != 0) {
      fprintf(stderr, "lwall[ipc]: 无法通知旧实例退出\n");
      return FALSE;
    }
  }
  gint64 end = g_get_monotonic_time() + (gint64)timeout_ms * 1000;
  while (g_get_monotonic_time() < end) {
    if (!lwall_ipc_active(path)) return TRUE;
    g_usleep(50 * 1000);
  }
  fprintf(stderr, "lwall[ipc]: 等待旧实例退出超时\n");
  return FALSE;
}

typedef struct {
  GIOChannel *ch;
  GString *buf;
} IpcConn;

static void conn_free(IpcConn *c) {
  if (!c) return;
  if (c->ch) g_io_channel_unref(c->ch);
  if (c->buf) g_string_free(c->buf, TRUE);
  g_free(c);
}

static const char *ipc_exec(const char *cmd) {
  if (!cmd || !*cmd) return "ERR empty command\n";
  if (!strcmp(cmd, "ping")) return "OK pong\n";
  if (!strcmp(cmd, "help"))
    return "OK commands: ping back forward reload stop script quit\n";
  if (!strcmp(cmd, "quit")) {
    if (loop) g_main_loop_quit(loop);
    return "OK quitting\n";
  }
  if (!g_plugin || !g_plugin->control) return "ERR no control interface\n";
  int rc = g_plugin->control(cmd);
  if (rc == 0) return "OK\n";
  if (rc == 1) return "ERR no history\n";
  if (rc == 2) return "ERR unsupported command\n";
  return "ERR command failed\n";
}

static gboolean on_client(GIOChannel *ch, GIOCondition cond, gpointer data) {
  IpcConn *c = data;
  char buf[512];
  GError *err = NULL;
  gsize len = 0;
  GIOStatus st = g_io_channel_read_chars(ch, buf, sizeof(buf), &len, &err);
  if (err) {
    LW_VLOG("lwall[ipc]: read error: %s\n", err->message);
    g_error_free(err);
  }
  if (len) g_string_append_len(c->buf, buf, len);

  if (st != G_IO_STATUS_AGAIN && st != G_IO_STATUS_NORMAL) {
    if (c->buf->len) {
      char *line = c->buf->str;
      gchar **parts = g_strsplit(line, "\n", 2);
      g_strstrip(parts[0]);
      LW_VLOG("lwall[ipc]: command '%s'\n", parts[0]);
      const char *resp = ipc_exec(parts[0]);
      int fd = g_io_channel_unix_get_fd(ch);
      (void)write(fd, resp, strlen(resp));
      g_strfreev(parts);
    }
    conn_free(c);
    return FALSE;
  }

  if (strchr(c->buf->str, '\n')) {
    gchar **parts = g_strsplit(c->buf->str, "\n", 2);
    g_strstrip(parts[0]);
    LW_VLOG("lwall[ipc]: command '%s'\n", parts[0]);
    const char *resp = ipc_exec(parts[0]);
    int fd = g_io_channel_unix_get_fd(ch);
    (void)write(fd, resp, strlen(resp));
    g_strfreev(parts);
    conn_free(c);
    return FALSE;
  }
  return TRUE;
}

static gboolean on_accept(GIOChannel *ch, GIOCondition cond, gpointer data) {
  (void)ch; (void)data;
  if (cond & (G_IO_ERR | G_IO_HUP)) return FALSE;
  int fd = accept(listen_fd, NULL, NULL);
  if (fd < 0) return TRUE;
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);

  IpcConn *c = g_new0(IpcConn, 1);
  c->buf = g_string_new(NULL);
  c->ch = g_io_channel_unix_new(fd);
  g_io_channel_set_close_on_unref(c->ch, TRUE);
  g_io_add_watch(c->ch, G_IO_IN | G_IO_ERR | G_IO_HUP, on_client, c);
  LW_VLOG("lwall[ipc]: client connected\n");
  return TRUE;
}

int lwall_ipc_start(const char *path) {
  if (!path || !*path) path = lwall_ipc_default_path();
  if (strlen(path) >= sizeof(server_path)) {
    fprintf(stderr, "lwall[ipc]: socket path too long\n");
    return -1;
  }
  if (g_file_test(path, G_FILE_TEST_EXISTS)) {
    if (lwall_ipc_active(path)) {
      fprintf(stderr, "lwall[ipc]: %s already active, IPC disabled\n", path);
      return -1;
    }
    if (unlink(path) < 0) {
      fprintf(stderr, "lwall[ipc]: unlink stale socket failed: %s\n",
              strerror(errno));
      return -1;
    }
  }

  listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (listen_fd < 0) {
    fprintf(stderr, "lwall[ipc]: socket failed: %s\n", strerror(errno));
    return -1;
  }
  int one = 1;
  (void)setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

  struct sockaddr_un addr;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
  if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
      listen(listen_fd, 8) < 0) {
    fprintf(stderr, "lwall[ipc]: bind/listen failed: %s\n", strerror(errno));
    close(listen_fd);
    listen_fd = -1;
    return -1;
  }

  snprintf(server_path, sizeof(server_path), "%s", path);
  listen_ch = g_io_channel_unix_new(listen_fd);
  accept_watch = g_io_add_watch(listen_ch, G_IO_IN | G_IO_ERR | G_IO_HUP,
                                on_accept, NULL);
  fprintf(stderr, "lwall[ipc]: listening on %s\n", path);
  return 0;
}

void lwall_ipc_stop(void) {
  if (accept_watch) {
    g_source_remove(accept_watch);
    accept_watch = 0;
  }
  if (listen_ch) {
    g_io_channel_unref(listen_ch);
    listen_ch = NULL;
  }
  if (listen_fd >= 0) {
    close(listen_fd);
    listen_fd = -1;
  }
  if (*server_path) {
    unlink(server_path);
    server_path[0] = '\0';
  }
}
