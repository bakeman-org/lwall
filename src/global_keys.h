// Global hotkey capture via libevdev (Linux evdev, works on both X11 and
// Wayland). This is non-invasive: lwall only *observes* key events, so other
// applications still receive them. Detected browser-style shortcuts are
// forwarded to the active plugin as synthetic LwallInput events.
#ifndef LWALL_GLOBAL_KEYS_H
#define LWALL_GLOBAL_KEYS_H

#include <glib.h>

int global_keys_init(void);
void global_keys_test(const char *key);

#endif
