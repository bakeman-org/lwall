#!/bin/sh
set -e
PKG="glib-2.0 gio-2.0 lua5.4 x11 wayland-client xkbcommon gtk+-3.0 webkit2gtk-4.1 libsoup-3.0 libevdev"
SRCS="src/backend_wayland.c src/backend_x11.c src/draw.c src/global_keys.c \
      src/i3_ipc.c src/ipc.c src/main.c src/plugin.c src/plugin_lua.c \
      src/plugin_web.c"
CFLAGS=$(pkg-config --cflags $PKG)
LIBS=$(pkg-config --libs $PKG)
cc -O2 -Wall -o lwall $SRCS $CFLAGS $LIBS -lXext
