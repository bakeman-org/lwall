#include "lwall.h"
#include <stdio.h>

double lwall_font_scale(void) { return (double)g_font_size / 12.0; }

void lwall_finish_bufs(void) {
  int cw = (int)(g_font_size * 0.62) + 1;
  int ch = g_font_size + 4;
  int cols = buf_w / cw;
  int rows = buf_h / ch;
  if (cols < 10 || rows < 5)
    fprintf(stderr, "lwall: warning: surface %dx%d is small (grid %dx%d)\n",
            buf_w, buf_h, cols, rows);
  fprintf(stderr, "lwall: %dx%d px, font %d, grid %dx%d\n", buf_w, buf_h,
          g_font_size, cols, rows);
}
