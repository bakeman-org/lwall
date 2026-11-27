#include "lwall.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const LwallPlugin *g_plugin;

const LwallPlugin *lwall_plugin_for_file(const char *path) {
  if (g_file_test(path, G_FILE_TEST_IS_DIR)) return lwall_plugin_web();
  const char *dot = strrchr(path, '.');
  if (dot && (!strcmp(dot, ".html") || !strcmp(dot, ".htm")))
    return lwall_plugin_web();
  return lwall_plugin_lua();
}

void lwall_dispatch_input(const LwallInput *ev) {
  static int debug = -1;
  if (debug < 0) debug = getenv("LWALL_INPUT_DEBUG") != NULL;
  if (g_verbose || debug)
    fprintf(stderr,
            "lwall[input] type=%d x=%.1f y=%.1f button=%d key=0x%x "
            "dx=%.1f dy=%.1f mods=0x%x\n",
            ev->type, ev->x, ev->y, ev->button, ev->key, ev->dx, ev->dy,
            ev->mods);
  if (g_plugin && g_plugin->input) g_plugin->input(ev);
}
