#!/bin/sh
set -e
cc -O2 -Wall -o lwall lwall.c \
  $(pkg-config --cflags glib-2.0 pangocairo wayland-client lua5.4 x11) \
  $(pkg-config --libs glib-2.0 pangocairo wayland-client lua5.4 x11)
