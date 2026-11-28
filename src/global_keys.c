// Global hotkey capture via libevdev. Reads /dev/input/event* and forwards
// browser-style shortcuts (Alt+Left/Right, Ctrl+R, F5, Esc) to lwall.
//
// NOTE: requires read access to /dev/input/event* (add your user to the
// `input` group or run with CAP_INPUT / root).
#include "global_keys.h"
#include "lwall.h"

#include <fcntl.h>
#include <gdk/gdkkeysyms.h>
#include <glib-unix.h>
#include <libevdev-1.0/libevdev/libevdev.h>
#include <linux/input.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

// GDK-compatible modifier bits.
#define LW_MOD_SHIFT 1u
#define LW_MOD_CTRL 4u
#define LW_MOD_ALT 8u

static unsigned mods;

static void update_mods(unsigned code, int value) {
  unsigned bit = 0;
  switch (code) {
    case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT: bit = LW_MOD_SHIFT; break;
    case KEY_LEFTCTRL: case KEY_RIGHTCTRL: bit = LW_MOD_CTRL; break;
    case KEY_LEFTALT: case KEY_RIGHTALT: bit = LW_MOD_ALT; break;
    default: return;
  }
  if (value)
    mods |= bit;
  else
    mods &= ~bit;
}

static void dispatch_key(unsigned keysym, unsigned m) {
  LwallInput in = {0};
  in.type = LW_INPUT_KEY_DOWN;
  in.key = keysym;
  in.mods = m;
  LW_VLOG("lwall[global-keys]: dispatch key=0x%x mods=0x%x\n", keysym, m);
  lwall_dispatch_input(&in);
}

static gboolean on_evdev_ready(GIOChannel *ch, GIOCondition cond,
                               gpointer data) {
  struct libevdev *dev = data;
  if (cond & (G_IO_ERR | G_IO_HUP)) {
    libevdev_free(dev);
    g_io_channel_unref(ch);
    return FALSE;
  }
  struct input_event ev;
  int rc;
  while ((rc = libevdev_next_event(dev, LIBEVDEV_READ_FLAG_NORMAL, &ev)) >= 0) {
    if (ev.type != EV_KEY) continue;
    if (ev.value == 2) continue;  // ignore autorepeat
    update_mods(ev.code, ev.value);
    LW_VLOG("lwall[global-keys]: EV_KEY code=%u value=%d mods=0x%x\n",
            ev.code, ev.value, mods);
    if (!ev.value) continue;
    if (ev.code == KEY_LEFT && (mods & LW_MOD_ALT)) {
      dispatch_key(GDK_KEY_Left, LW_MOD_ALT);
    } else if (ev.code == KEY_RIGHT && (mods & LW_MOD_ALT)) {
      dispatch_key(GDK_KEY_Right, LW_MOD_ALT);
    } else if (ev.code == KEY_R && (mods & LW_MOD_CTRL)) {
      dispatch_key(GDK_KEY_r, LW_MOD_CTRL);
    } else if (ev.code == KEY_F5) {
      dispatch_key(GDK_KEY_F5, 0);
    } else if (ev.code == KEY_ESC) {
      dispatch_key(GDK_KEY_Escape, 0);
    }
  }
  if (rc != -EAGAIN && rc < 0)
    fprintf(stderr, "lwall[global-keys]: read error %d\n", rc);
  return TRUE;
}

static void add_device(const char *path) {
  int fd = open(path, O_RDONLY | O_NONBLOCK);
  if (fd < 0) {
    LW_VLOG("lwall[global-keys]: open %s failed (%s)\n", path,
            strerror(errno));
    return;
  }
  struct libevdev *dev = NULL;
  if (libevdev_new_from_fd(fd, &dev) < 0) {
    close(fd);
    return;
  }
  if (!libevdev_has_event_type(dev, EV_KEY)) {
    libevdev_free(dev);
    close(fd);
    return;
  }
  GIOChannel *ch = g_io_channel_unix_new(fd);
  g_io_add_watch(ch, G_IO_IN | G_IO_ERR | G_IO_HUP, on_evdev_ready, dev);
  g_io_channel_unref(ch);
  LW_VLOG("lwall[global-keys]: watching %s (%s)\n", path,
          libevdev_get_name(dev));
}

int global_keys_init(void) {
  DIR *dir = opendir("/dev/input");
  if (!dir) return -1;
  struct dirent *ent;
  int watched = 0;
  while ((ent = readdir(dir))) {
    if (strncmp(ent->d_name, "event", 5) != 0) continue;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "/dev/input/%s", ent->d_name);
    add_device(path);
    watched++;
  }
  closedir(dir);
  if (!watched) return -1;
  fprintf(stderr, "lwall: global keys enabled (libevdev, %d devices)\n",
          watched);
  return 0;
}

void global_keys_test(const char *key) {
  if (!key) return;
  if (!strcmp(key, "alt+left")) dispatch_key(GDK_KEY_Left, LW_MOD_ALT);
  else if (!strcmp(key, "alt+right")) dispatch_key(GDK_KEY_Right, LW_MOD_ALT);
  else if (!strcmp(key, "ctrl+r")) dispatch_key(GDK_KEY_r, LW_MOD_CTRL);
  else if (!strcmp(key, "f5")) dispatch_key(GDK_KEY_F5, 0);
  else if (!strcmp(key, "esc")) dispatch_key(GDK_KEY_Escape, 0);
  else fprintf(stderr, "lwall: unknown test key '%s'\n", key);
}
