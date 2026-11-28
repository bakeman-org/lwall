#include "lwall.h"
#include <lua.h>
#include <lualib.h>
#include <lauxlib.h>
#include <stdio.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static lua_State *L;
static cairo_t *g_cr;

static void col(lua_State *l, int i, double *r, double *g, double *b) {
  unsigned v = (unsigned)luaL_checkinteger(l, i);
  *r = ((v >> 16) & 255) / 255.0;
  *g = ((v >> 8) & 255) / 255.0;
  *b = (v & 255) / 255.0;
}

static int l_clear(lua_State *l) {
  double r, g, b;
  col(l, 1, &r, &g, &b);
  cairo_set_source_rgb(g_cr, r, g, b);
  cairo_paint(g_cr);
  return 0;
}

static int l_box(lua_State *l) {
  double r, g, b;
  cairo_rectangle(g_cr, luaL_checknumber(l, 1), luaL_checknumber(l, 2),
                  luaL_checknumber(l, 3), luaL_checknumber(l, 4));
  col(l, 5, &r, &g, &b);
  cairo_set_source_rgb(g_cr, r, g, b);
  cairo_fill(g_cr);
  return 0;
}

static int l_text(lua_State *l) {
  const char *s = luaL_checkstring(l, 1);
  double x = luaL_checknumber(l, 2), y = luaL_checknumber(l, 3);
  double r, g, b;
  col(l, 4, &r, &g, &b);
  cairo_set_source_rgb(g_cr, r, g, b);
  cairo_move_to(g_cr, x, y);
  cairo_select_font_face(g_cr, "DejaVu Sans Mono", CAIRO_FONT_SLANT_NORMAL,
                         lua_toboolean(l, 6) ? CAIRO_FONT_WEIGHT_BOLD
                                             : CAIRO_FONT_WEIGHT_NORMAL);
  cairo_set_font_size(g_cr, luaL_optnumber(l, 5, 14.0));
  cairo_show_text(g_cr, s);
  return 0;
}

static int l_bar(lua_State *l) {
  double x = luaL_checknumber(l, 1), y = luaL_checknumber(l, 2);
  double w = luaL_checknumber(l, 3), h = luaL_checknumber(l, 4);
  double f = luaL_checknumber(l, 5), r, g, b;
  if (f < 0) f = 0;
  if (f > 1) f = 1;
  col(l, 6, &r, &g, &b);
  cairo_set_source_rgb(g_cr, r * 0.25, g * 0.25, b * 0.25);
  cairo_rectangle(g_cr, x, y, w, h);
  cairo_fill(g_cr);
  col(l, 7, &r, &g, &b);
  cairo_set_source_rgb(g_cr, r, g, b);
  cairo_rectangle(g_cr, x, y, w * f, h);
  cairo_fill(g_cr);
  return 0;
}

static int l_roundbox(lua_State *l) {
  double x = luaL_checknumber(l, 1), y = luaL_checknumber(l, 2);
  double w = luaL_checknumber(l, 3), h = luaL_checknumber(l, 4);
  double r = luaL_checknumber(l, 5), cr_, cg, cb;
  if (r > w / 2) r = w / 2;
  if (r > h / 2) r = h / 2;
  if (r < 0) r = 0;
  col(l, 6, &cr_, &cg, &cb);
  cairo_new_path(g_cr);
  cairo_arc(g_cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
  cairo_arc(g_cr, x + w - r, y + r, r, 3 * M_PI / 2, 2 * M_PI);
  cairo_arc(g_cr, x + w - r, y + h - r, r, 0, M_PI / 2);
  cairo_arc(g_cr, x + r, y + h - r, r, M_PI / 2, M_PI);
  cairo_close_path(g_cr);
  cairo_set_source_rgb(g_cr, cr_, cg, cb);
  cairo_fill(g_cr);
  return 0;
}

static int l_line(lua_State *l) {
  double x1 = luaL_checknumber(l, 1), y1 = luaL_checknumber(l, 2);
  double x2 = luaL_checknumber(l, 3), y2 = luaL_checknumber(l, 4);
  double lw = luaL_checknumber(l, 5), r, g, b;
  col(l, 6, &r, &g, &b);
  cairo_new_path(g_cr);
  cairo_move_to(g_cr, x1, y1);
  cairo_line_to(g_cr, x2, y2);
  cairo_set_line_width(g_cr, lw);
  cairo_set_source_rgb(g_cr, r, g, b);
  cairo_stroke(g_cr);
  return 0;
}

static int l_circle(lua_State *l) {
  double cx = luaL_checknumber(l, 1), cy = luaL_checknumber(l, 2);
  double r = luaL_checknumber(l, 3), cr_, cg, cb;
  col(l, 4, &cr_, &cg, &cb);
  cairo_new_path(g_cr);
  cairo_arc(g_cr, cx, cy, r < 0 ? 0 : r, 0, 2 * M_PI);
  cairo_set_source_rgb(g_cr, cr_, cg, cb);
  cairo_fill(g_cr);
  return 0;
}

static int l_gradient(lua_State *l) {
  double x = luaL_checknumber(l, 1), y = luaL_checknumber(l, 2);
  double w = luaL_checknumber(l, 3), h = luaL_checknumber(l, 4);
  double r1, g1, b1, r2, g2, b2;
  col(l, 5, &r1, &g1, &b1);
  col(l, 6, &r2, &g2, &b2);
  int vertical = lua_toboolean(l, 7);
  cairo_pattern_t *pat =
      vertical ? cairo_pattern_create_linear(x, y, x, y + h)
               : cairo_pattern_create_linear(x, y, x + w, y);
  cairo_pattern_add_color_stop_rgb(pat, 0, r1, g1, b1);
  cairo_pattern_add_color_stop_rgb(pat, 1, r2, g2, b2);
  cairo_new_path(g_cr);
  cairo_rectangle(g_cr, x, y, w, h);
  cairo_set_source(g_cr, pat);
  cairo_fill(g_cr);
  cairo_pattern_destroy(pat);
  return 0;
}

static const luaL_Reg bwfn[] = {
    {"clear", l_clear},       {"box", l_box},
    {"roundbox", l_roundbox}, {"line", l_line},
    {"circle", l_circle},     {"gradient", l_gradient},
    {"text", l_text},         {"bar", l_bar},
    {NULL, NULL}};

static int lua_init(const char *script) {
  L = luaL_newstate();
  luaL_openlibs(L);
  luaL_newlib(L, bwfn);
  lua_pushinteger(L, g_font_size);
  lua_setfield(L, -2, "font_size");
  lua_pushnumber(L, lwall_font_scale());
  lua_setfield(L, -2, "font_scale");
  lua_pushnumber(L, 0);
  lua_setfield(L, -2, "mouse_x");
  lua_pushnumber(L, 0);
  lua_setfield(L, -2, "mouse_y");
  lua_pushboolean(L, 0);
  lua_setfield(L, -2, "mouse_down");
  lua_setglobal(L, "bw");
  if (luaL_dofile(L, script) != LUA_OK) {
    fprintf(stderr, "lwall: %s\n", lua_tostring(L, -1));
    return -1;
  }
  lua_getglobal(L, "on_frame");
  int has_frame = lua_isfunction(L, -1);
  lua_pop(L, 1);
  lua_getglobal(L, "on_input");
  int has_input = lua_isfunction(L, -1);
  lua_pop(L, 1);
  LW_VLOG("lwall[lua]: loaded %s (on_frame=%d on_input=%d)\n", script,
          has_frame, has_input);
  return 0;
}

static void lua_render(cairo_t *cr) {
  double s = lwall_font_scale();
  cairo_save(cr);
  cairo_scale(cr, s, s);
  g_cr = cr;
  lua_getglobal(L, "bw");
  lua_pushinteger(L, (int)(buf_w / s));
  lua_setfield(L, -2, "width");
  lua_pushinteger(L, (int)(buf_h / s));
  lua_setfield(L, -2, "height");
  lua_pop(L, 1);
  lua_getglobal(L, "on_frame");
  if (lua_isfunction(L, -1)) {
    if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
      fprintf(stderr, "lwall: on_frame: %s\n", lua_tostring(L, -1));
      lua_pop(L, 1);
    }
  } else {
    lua_pop(L, 1);
  }
  cairo_restore(cr);
}

static const char *input_name(LwallInputType t) {
  switch (t) {
    case LW_INPUT_MOTION: return "motion";
    case LW_INPUT_PRESS: return "press";
    case LW_INPUT_RELEASE: return "release";
    case LW_INPUT_SCROLL: return "scroll";
    case LW_INPUT_KEY_DOWN: return "key_down";
    case LW_INPUT_KEY_UP: return "key_up";
    default: return "unknown";
  }
}

static void lua_input(const LwallInput *ev) {
  if (!L) return;
  lua_getglobal(L, "bw");
  if (lua_istable(L, -1)) {
    lua_pushnumber(L, ev->x);
    lua_setfield(L, -2, "mouse_x");
    lua_pushnumber(L, ev->y);
    lua_setfield(L, -2, "mouse_y");
    lua_pushboolean(L, ev->type == LW_INPUT_PRESS);
    lua_setfield(L, -2, "mouse_down");
  }
  lua_pop(L, 1);
  lua_getglobal(L, "on_input");
  if (!lua_isfunction(L, -1)) {
    lua_pop(L, 1);
    return;
  }
  lua_newtable(L);
  lua_pushstring(L, input_name(ev->type));
  lua_setfield(L, -2, "type");
  lua_pushnumber(L, ev->x);
  lua_setfield(L, -2, "x");
  lua_pushnumber(L, ev->y);
  lua_setfield(L, -2, "y");
  lua_pushinteger(L, ev->button);
  lua_setfield(L, -2, "button");
  lua_pushinteger(L, ev->key);
  lua_setfield(L, -2, "key");
  lua_pushnumber(L, ev->dx);
  lua_setfield(L, -2, "dx");
  lua_pushnumber(L, ev->dy);
  lua_setfield(L, -2, "dy");
  lua_pushinteger(L, ev->mods);
  lua_setfield(L, -2, "mods");
  if (lua_pcall(L, 1, 0, 0) != LUA_OK) {
    fprintf(stderr, "lwall: on_input: %s\n", lua_tostring(L, -1));
    lua_pop(L, 1);
  }
}

static void lua_shutdown(void) {
  if (L) lua_close(L);
  L = NULL;
}

const LwallPlugin *lwall_plugin_lua(void) {
  static const LwallPlugin p = {"lua", 0, lua_init, lua_render, NULL, lua_input,
                                NULL, lua_shutdown};
  return &p;
}
