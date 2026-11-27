#!/bin/sh
set -e
PKG="glib-2.0 lua5.4 x11 wayland-client xkbcommon gtk+-3.0 webkit2gtk-4.1 libsoup-3.0 libevdev"
cc -O2 -Wall -o lwall src/*.c \
  $(pkg-config --cflags $PKG) \
  $(pkg-config --libs $PKG) -lXext
