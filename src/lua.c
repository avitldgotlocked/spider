#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>

#include "lua_internal.h"

static lua_State *L = NULL;
static int g_depth = 0;
static int g_source_pending = 0;
static int g_fn_serial = 0;

static const char *k_events[] = {"startup",      "load_started",  "load_finished",
                                 "url_changed",  "title_changed", "tab_created",
                                 "tab_closed",   "tab_selected",  "mode_changed",
                                 "key",          "navigate",      "download_finished",
                                 "setting_changed", "download_started", "popup",
                                 "permission_request", "hint_followed", "prompt_submitted",
                                 "quit", NULL};

#define HOOKS_KEY "spider.hooks"
#define OWNER_KEY "spider.owner"
#define TAB_META "spider.tab"

static char *g_current_plugin = NULL;
static int g_generation = 0;

static int traceback(lua_State *s) {
  const char *msg = lua_tostring(s, 1);
  if (!msg) {
    msg = luaL_tolstring(s, 1, NULL);
  }
  luaL_traceback(s, s, msg, 1);
  return 1;
}

static void report_owner(const char *where, const char *owner) {
  const char *err = lua_tostring(L, -1);
  if (owner) {
    spider_message(SPIDER_MSG_ERROR, "lua [%s] %s: %s", owner, where, err ? err : "(error)");
  } else {
    spider_message(SPIDER_MSG_ERROR, "lua %s: %s", where, err ? err : "(error)");
  }
  char flash[256];
  const char *line = err ? err : "error";
  const char *nl = strchr(line, '\n');
  int n = nl ? (int)(nl - line) : (int)strlen(line);
  snprintf(flash, sizeof(flash), "lua%s%s%s: %.*s", owner ? " [" : "", owner ? owner : "",
           owner ? "]" : "", n > 200 ? 200 : n, line);
  spider_ui_flash(flash);
  lua_pop(L, 1);
}

static void report(const char *where) {
  report_owner(where, g_current_plugin);
}

static const char *owner_of(int idx) {
  idx = lua_absindex(L, idx);
  if (lua_type(L, idx) != LUA_TFUNCTION) {
    return NULL;
  }
  lua_getfield(L, LUA_REGISTRYINDEX, OWNER_KEY);
  lua_pushvalue(L, idx);
  lua_rawget(L, -2);
  const char *owner = lua_tostring(L, -1);
  lua_pop(L, 2);
  return owner;
}

static int pcall(int nargs, int nresults, const char *where) {
  int base = lua_gettop(L) - nargs;
  char *owner = g_strdup(owner_of(base));
  lua_pushcfunction(L, traceback);
  lua_insert(L, base);
  g_depth++;
  int rc = lua_pcall(L, nargs, nresults, base);
  g_depth--;
  lua_remove(L, base);
  if (rc != LUA_OK) {
    report_owner(where, owner ? owner : g_current_plugin);
    g_free(owner);
    return 0;
  }
  g_free(owner);
  return 1;
}

int spider_lua_pcall(int nargs, int nresults, const char *where) {
  return pcall(nargs, nresults, where);
}

int spider_lua_generation(void) {
  return g_generation;
}

const char *spider_lua_current_plugin(void) {
  return g_current_plugin;
}

void spider_lua_set_current_plugin(const char *name) {
  g_free(g_current_plugin);
  g_current_plugin = name ? g_strdup(name) : NULL;
}

int spider_lua_ref_fn(lua_State *s, int idx) {
  luaL_checktype(s, idx, LUA_TFUNCTION);
  idx = lua_absindex(s, idx);
  if (g_current_plugin) {
    lua_getfield(s, LUA_REGISTRYINDEX, OWNER_KEY);
    lua_pushvalue(s, idx);
    lua_pushstring(s, g_current_plugin);
    lua_rawset(s, -3);
    lua_pop(s, 1);
  }
  lua_pushvalue(s, idx);
  return luaL_ref(s, LUA_REGISTRYINDEX);
}

void spider_lua_unref(int ref) {
  if (L && ref != LUA_NOREF && ref != LUA_REFNIL) {
    luaL_unref(L, LUA_REGISTRYINDEX, ref);
  }
}

static char g_null_sentinel;

void spider_lua_push_null(lua_State *s) {
  lua_pushlightuserdata(s, &g_null_sentinel);
}

int spider_lua_is_null(lua_State *s, int idx) {
  return lua_type(s, idx) == LUA_TLIGHTUSERDATA && lua_touserdata(s, idx) == &g_null_sentinel;
}

void spider_lua_push_tab(lua_State *s, spider_client_t *client) {
  if (!client) {
    lua_pushnil(s);
    return;
  }
  int *id = lua_newuserdatauv(s, sizeof(int), 0);
  *id = client->id;
  luaL_setmetatable(s, TAB_META);
}

static void push_tab(spider_client_t *client) {
  spider_lua_push_tab(L, client);
}

spider_client_t *spider_lua_check_tab(lua_State *s, int idx) {
  int *id = luaL_checkudata(s, idx, TAB_META);
  spider_client_t *client = spider_tab_by_id(*id);
  if (!client) {
    luaL_error(s, "tab %d is closed", *id);
  }
  return client;
}

static spider_client_t *check_tab(lua_State *s, int idx) {
  return spider_lua_check_tab(s, idx);
}

static int tab_url(lua_State *s) {
  spider_client_t *c = check_tab(s, 1);
  lua_pushstring(s, c->url ? c->url : "");
  return 1;
}

static int tab_title(lua_State *s) {
  spider_client_t *c = check_tab(s, 1);
  lua_pushstring(s, c->title ? c->title : "");
  return 1;
}

static int tab_index(lua_State *s) {
  spider_client_t *c = check_tab(s, 1);
  lua_pushinteger(s, spider_tab_index(c) + 1);
  return 1;
}

static int tab_id(lua_State *s) {
  int *id = luaL_checkudata(s, 1, TAB_META);
  lua_pushinteger(s, *id);
  return 1;
}

static int tab_valid(lua_State *s) {
  int *id = luaL_checkudata(s, 1, TAB_META);
  lua_pushboolean(s, spider_tab_by_id(*id) != NULL);
  return 1;
}

static int tab_loading(lua_State *s) {
  spider_client_t *c = check_tab(s, 1);
  lua_pushboolean(s, c->loading);
  return 1;
}

static int tab_private(lua_State *s) {
  spider_client_t *c = check_tab(s, 1);
  lua_pushboolean(s, c->is_private);
  return 1;
}

static int tab_open(lua_State *s) {
  spider_client_t *c = check_tab(s, 1);
  spider_open_url(c, luaL_checkstring(s, 2));
  return 0;
}

static int tab_close(lua_State *s) {
  spider_tab_close(check_tab(s, 1));
  return 0;
}

static int tab_select(lua_State *s) {
  spider_client_t *c = check_tab(s, 1);
  spider_tab_select(spider_tab_index(c));
  return 0;
}

static int tab_js(lua_State *s) {
  spider_client_t *c = check_tab(s, 1);
  spider_exec_js(c->browser, luaL_checkstring(s, 2));
  return 0;
}

static int tab_cmd(lua_State *s) {
  spider_client_t *c = check_tab(s, 1);
  spider_run_command_count(c, luaL_checkstring(s, 2), (int)luaL_optinteger(s, 3, 0));
  return 0;
}

static int tab_eq(lua_State *s) {
  int *a = luaL_checkudata(s, 1, TAB_META);
  int *b = luaL_checkudata(s, 2, TAB_META);
  lua_pushboolean(s, *a == *b);
  return 1;
}

static int tab_tostring(lua_State *s) {
  int *id = luaL_checkudata(s, 1, TAB_META);
  spider_client_t *c = spider_tab_by_id(*id);
  lua_pushfstring(s, "tab(%d %s)", *id, c && c->url ? c->url : "closed");
  return 1;
}

static const luaL_Reg k_tab_methods[] = {
    {"url", tab_url},         {"title", tab_title},   {"index", tab_index},
    {"id", tab_id},           {"valid", tab_valid},   {"loading", tab_loading},
    {"private", tab_private}, {"open", tab_open},     {"close", tab_close},
    {"select", tab_select},   {"js", tab_js},         {"cmd", tab_cmd},
    {NULL, NULL}};

typedef struct {
  int ref;
} lua_fn_t;

static void lua_fn_destroy(void *data) {
  lua_fn_t *fn = data;
  if (L && fn->ref != LUA_NOREF) {
    luaL_unref(L, LUA_REGISTRYINDEX, fn->ref);
  }
  g_free(fn);
}

static void lua_fn_command(spider_client_t *client, const char *arg, int count, void *data) {
  lua_fn_t *fn = data;
  if (!L) {
    return;
  }
  lua_rawgeti(L, LUA_REGISTRYINDEX, fn->ref);
  lua_pushstring(L, arg ? arg : "");
  if (count > 0) {
    lua_pushinteger(L, count);
  } else {
    lua_pushnil(L);
  }
  push_tab(client ? client : spider_tab_active());
  pcall(3, 0, "command");
}

static lua_fn_t *new_fn(lua_State *s, int idx) {
  lua_fn_t *fn = g_new0(lua_fn_t, 1);
  fn->ref = spider_lua_ref_fn(s, idx);
  return fn;
}

static const char *opt_field_string_impl(lua_State *s, int idx, const char *key) {
  if (lua_type(s, idx) != LUA_TTABLE) {
    return NULL;
  }
  lua_getfield(s, idx, key);
  const char *v = lua_tostring(s, -1);
  lua_pop(s, 1);
  return v;
}

static int opt_field_bool_impl(lua_State *s, int idx, const char *key) {
  if (lua_type(s, idx) != LUA_TTABLE) {
    return 0;
  }
  lua_getfield(s, idx, key);
  int v = lua_toboolean(s, -1);
  lua_pop(s, 1);
  return v;
}

const char *spider_lua_opt_string(lua_State *s, int idx, const char *key) {
  return opt_field_string_impl(s, idx, key);
}

int spider_lua_opt_bool(lua_State *s, int idx, const char *key) {
  return opt_field_bool_impl(s, idx, key);
}

static const char *opt_field_string(lua_State *s, int idx, const char *key) {
  if (lua_type(s, idx) != LUA_TTABLE) {
    return NULL;
  }
  lua_getfield(s, idx, key);
  const char *v = lua_tostring(s, -1);
  lua_pop(s, 1);
  return v;
}

static int opt_field_bool(lua_State *s, int idx, const char *key) {
  if (lua_type(s, idx) != LUA_TTABLE) {
    return 0;
  }
  lua_getfield(s, idx, key);
  int v = lua_toboolean(s, -1);
  lua_pop(s, 1);
  return v;
}

static int l_cmd(lua_State *s) {
  spider_run_command_count(spider_tab_active(), luaL_checkstring(s, 1),
                           (int)luaL_optinteger(s, 2, 0));
  return 0;
}

static int l_command(lua_State *s) {
  const char *name = luaL_checkstring(s, 1);
  if (lua_isnoneornil(s, 2)) {
    const spider_cmd_t *cmd = spider_command_find(name);
    if (cmd && (cmd->flags & SPIDER_CMD_USER)) {
      spider_command_unregister(name);
    } else if (cmd) {
      return luaL_error(s, "%s is a built-in command", name);
    }
    return 0;
  }
  lua_fn_t *fn = new_fn(s, 2);
  const char *help = opt_field_string(s, 3, "help");
  int flags = SPIDER_CMD_USER;
  if (opt_field_bool(s, 3, "repeatable")) {
    flags |= SPIDER_CMD_REPEATABLE;
  }
  spider_command_register(name, lua_fn_command, help ? help : "(lua)", flags, fn,
                          lua_fn_destroy);
  return 0;
}

static int l_bind(lua_State *s) {
  const char *keys = luaL_checkstring(s, 1);
  const char *help = opt_field_string(s, 3, "help");
  const char *mode = opt_field_string(s, 3, "mode");
  if (lua_type(s, 2) == LUA_TFUNCTION) {
    char name[64];
    snprintf(name, sizeof(name), "lua-fn-%d", ++g_fn_serial);
    lua_fn_t *fn = new_fn(s, 2);
    spider_command_register(name, lua_fn_command, help ? help : "(lua)",
                            SPIDER_CMD_USER | SPIDER_CMD_HIDDEN, fn, lua_fn_destroy);
    if (!spider_bind_set_mode(mode, keys, name, help)) {
      return luaL_error(s, "unknown mode: %s", mode);
    }
  } else {
    const char *command = luaL_checkstring(s, 2);
    if (!spider_bind_set_mode(mode, keys, command, help)) {
      return luaL_error(s, "unknown mode: %s", mode);
    }
  }
  return 0;
}

static int l_unbind(lua_State *s) {
  const char *keys = luaL_checkstring(s, 1);
  const char *mode = lua_type(s, 2) == LUA_TTABLE ? opt_field_string(s, 2, "mode") : NULL;
  if (!spider_unbind_mode(mode, keys)) {
    return luaL_error(s, "unknown mode: %s", mode);
  }
  return 0;
}

static const char *value_string(lua_State *s, int idx, char *buf, size_t len) {
  switch (lua_type(s, idx)) {
  case LUA_TBOOLEAN:
    return lua_toboolean(s, idx) ? "true" : "false";
  case LUA_TNUMBER:
    if (lua_isinteger(s, idx)) {
      snprintf(buf, len, "%lld", (long long)lua_tointeger(s, idx));
    } else {
      g_ascii_formatd(buf, (gint)len, "%g", lua_tonumber(s, idx));
    }
    return buf;
  case LUA_TSTRING:
    return lua_tostring(s, idx);
  case LUA_TNIL:
  case LUA_TNONE:
    return NULL;
  default:
    luaL_error(s, "setting value must be a string, number, boolean or nil");
    return NULL;
  }
}

static int l_set(lua_State *s) {
  const char *name = luaL_checkstring(s, 1);
  char buf[64];
  const char *value = value_string(s, 2, buf, sizeof(buf));
  const char *host = opt_field_string(s, 3, "host");
  int save = opt_field_bool(s, 3, "save");
  spider_layer_t layer = save ? SPIDER_LAYER_SAVED : SPIDER_LAYER_SESSION;
  if (!spider_setting_set(name, host, value, layer)) {
    return luaL_error(s, "%s", spider_settings_error());
  }
  if (save) {
    spider_config_save();
  }
  return 0;
}

static int l_get(lua_State *s) {
  const char *name = luaL_checkstring(s, 1);
  const char *host = luaL_optstring(s, 2, NULL);
  const char *v = spider_setting_get(name, host);
  if (!v) {
    return luaL_error(s, "unknown setting: %s", name);
  }
  int b = 0;
  if (strcmp(v, "true") == 0 || strcmp(v, "false") == 0) {
    b = strcmp(v, "true") == 0;
    lua_pushboolean(s, b);
  } else {
    char *end = NULL;
    double d = g_ascii_strtod(v, &end);
    if (v[0] && end && !*end && v[0] != '#') {
      if (d == (double)(long long)d) {
        lua_pushinteger(s, (lua_Integer)d);
      } else {
        lua_pushnumber(s, d);
      }
    } else {
      lua_pushstring(s, v);
    }
  }
  return 1;
}

static int l_keyword(lua_State *s) {
  const char *word = luaL_checkstring(s, 1);
  const char *url = luaL_optstring(s, 2, NULL);
  spider_keyword_set(word, url, SPIDER_LAYER_SESSION);
  return 0;
}

static int known_event(const char *name) {
  for (int i = 0; k_events[i]; i++) {
    if (strcmp(k_events[i], name) == 0) {
      return 1;
    }
  }
  return 0;
}

static int l_on(lua_State *s) {
  const char *event = luaL_checkstring(s, 1);
  luaL_checktype(s, 2, LUA_TFUNCTION);
  if (!known_event(event)) {
    return luaL_error(s, "unknown event: %s", event);
  }
  lua_getfield(s, LUA_REGISTRYINDEX, HOOKS_KEY);
  if (lua_getfield(s, -1, event) != LUA_TTABLE) {
    lua_pop(s, 1);
    lua_newtable(s);
    lua_pushvalue(s, -1);
    lua_setfield(s, -3, event);
  }
  lua_Integer n = (lua_Integer)luaL_len(s, -1) + 1;
  lua_pushvalue(s, 2);
  lua_rawseti(s, -2, n);
  lua_pop(s, 2);
  spider_lua_unref(spider_lua_ref_fn(s, 2));
  lua_createtable(s, 2, 0);
  lua_pushstring(s, event);
  lua_rawseti(s, -2, 1);
  lua_pushvalue(s, 2);
  lua_rawseti(s, -2, 2);
  return 1;
}

static int l_off(lua_State *s) {
  luaL_checktype(s, 1, LUA_TTABLE);
  lua_rawgeti(s, 1, 1);
  const char *event = lua_tostring(s, -1);
  lua_rawgeti(s, 1, 2);
  if (!event) {
    return 0;
  }
  lua_getfield(s, LUA_REGISTRYINDEX, HOOKS_KEY);
  if (lua_getfield(s, -1, event) != LUA_TTABLE) {
    return 0;
  }
  lua_Integer n = (lua_Integer)luaL_len(s, -1);
  for (lua_Integer i = 1; i <= n; i++) {
    lua_rawgeti(s, -1, i);
    int same = lua_rawequal(s, -1, -4);
    lua_pop(s, 1);
    if (same) {
      for (lua_Integer j = i; j < n; j++) {
        lua_rawgeti(s, -1, j + 1);
        lua_rawseti(s, -2, j);
      }
      lua_pushnil(s);
      lua_rawseti(s, -2, n);
      break;
    }
  }
  return 0;
}

static int l_tabs(lua_State *s) {
  int n = spider_tab_count();
  lua_createtable(s, n, 0);
  for (int i = 0; i < n; i++) {
    push_tab(spider_tab_at(i));
    lua_rawseti(s, -2, i + 1);
  }
  return 1;
}

static int l_current_tab(lua_State *s) {
  (void)s;
  push_tab(spider_tab_active());
  return 1;
}

static int l_open(lua_State *s) {
  const char *url = luaL_checkstring(s, 1);
  const char *where = opt_field_string(s, 2, "target");
  char line[8192];
  if (where && strcmp(where, "tab") == 0) {
    snprintf(line, sizeof(line), "open -t %s", url);
  } else if (where && strcmp(where, "background") == 0) {
    snprintf(line, sizeof(line), "open -b %s", url);
  } else if (where && strcmp(where, "private") == 0) {
    snprintf(line, sizeof(line), "open -p %s", url);
  } else {
    snprintf(line, sizeof(line), "open %s", url);
  }
  spider_run_command(spider_tab_active(), line);
  return 0;
}

static int l_flash(lua_State *s) {
  spider_ui_flash(luaL_checkstring(s, 1));
  return 0;
}

static int l_message(lua_State *s) {
  const char *a = luaL_checkstring(s, 1);
  const char *b = luaL_optstring(s, 2, NULL);
  spider_msg_level_t level = SPIDER_MSG_INFO;
  const char *text = a;
  if (b) {
    text = b;
    if (strcmp(a, "error") == 0) {
      level = SPIDER_MSG_ERROR;
    } else if (strcmp(a, "warning") == 0 || strcmp(a, "warn") == 0) {
      level = SPIDER_MSG_WARNING;
    }
  }
  spider_message(level, "%s", text);
  return 0;
}

typedef struct {
  int ref;
  int repeat;
  int generation;
  guint source;
} lua_timer_t;

static GHashTable *g_timers = NULL;

static void timer_forget(lua_timer_t *t) {
  if (g_timers) {
    g_hash_table_remove(g_timers, GUINT_TO_POINTER(t->source));
  }
}

static gboolean timer_fire(gpointer data) {
  lua_timer_t *t = data;
  if (!L || t->generation != g_generation) {
    timer_forget(t);
    g_free(t);
    return G_SOURCE_REMOVE;
  }
  lua_rawgeti(L, LUA_REGISTRYINDEX, t->ref);
  int ok = pcall(0, 1, "timer");
  int keep = t->repeat && ok;
  if (ok) {
    if (lua_type(L, -1) == LUA_TBOOLEAN && !lua_toboolean(L, -1)) {
      keep = 0;
    }
    lua_pop(L, 1);
  }
  if (!keep) {
    spider_lua_unref(t->ref);
    timer_forget(t);
    g_free(t);
    return G_SOURCE_REMOVE;
  }
  return G_SOURCE_CONTINUE;
}

static guint start_timer(lua_State *s, lua_Integer ms, int fn_idx, int repeat) {
  lua_timer_t *t = g_new0(lua_timer_t, 1);
  t->ref = spider_lua_ref_fn(s, fn_idx);
  t->repeat = repeat;
  t->generation = g_generation;
  t->source = g_timeout_add((guint)(ms < 0 ? 0 : ms), timer_fire, t);
  if (!g_timers) {
    g_timers = g_hash_table_new(g_direct_hash, g_direct_equal);
  }
  g_hash_table_insert(g_timers, GUINT_TO_POINTER(t->source), t);
  return t->source;
}

static int l_after(lua_State *s) {
  lua_Integer ms = luaL_checkinteger(s, 1);
  lua_pushinteger(s, (lua_Integer)start_timer(s, ms, 2, 0));
  return 1;
}

static int l_cancel_timer(lua_State *s) {
  guint id = (guint)luaL_checkinteger(s, 1);
  lua_timer_t *t = g_timers ? g_hash_table_lookup(g_timers, GUINT_TO_POINTER(id)) : NULL;
  if (!t) {
    lua_pushboolean(s, 0);
    return 1;
  }
  g_source_remove(id);
  g_hash_table_remove(g_timers, GUINT_TO_POINTER(id));
  spider_lua_unref(t->ref);
  g_free(t);
  lua_pushboolean(s, 1);
  return 1;
}

static int l_timer(lua_State *s) {
  lua_Integer ms = luaL_checkinteger(s, 1);
  lua_pushinteger(s, (lua_Integer)start_timer(s, ms, 2, opt_field_bool(s, 3, "repeat")));
  return 1;
}

static int l_clipboard_get(lua_State *s) {
  int primary = opt_field_bool(s, 1, "primary");
  char *text = primary ? SDL_GetPrimarySelectionText() : SDL_GetClipboardText();
  lua_pushstring(s, text ? text : "");
  SDL_free(text);
  return 1;
}

static int l_clipboard_set(lua_State *s) {
  const char *text = luaL_checkstring(s, 1);
  if (opt_field_bool(s, 2, "primary")) {
    SDL_SetPrimarySelectionText(text);
  } else {
    SDL_SetClipboardText(text);
  }
  return 0;
}

static void theme_walk(lua_State *s, int idx, const char *prefix) {
  idx = lua_absindex(s, idx);
  lua_pushnil(s);
  while (lua_next(s, idx)) {
    if (lua_type(s, -2) != LUA_TSTRING) {
      lua_pop(s, 1);
      continue;
    }
    const char *key = lua_tostring(s, -2);
    char path[256];
    if (!prefix[0] && (strcmp(key, "fonts") == 0 || strcmp(key, "font") == 0)) {
      snprintf(path, sizeof(path), "fonts");
    } else if (!prefix[0]) {
      snprintf(path, sizeof(path), "colors.%s", key);
    } else {
      snprintf(path, sizeof(path), "%s.%s", prefix, key);
    }
    if (lua_type(s, -1) == LUA_TTABLE) {
      theme_walk(s, -1, path);
    } else {
      char buf[64];
      const char *value = value_string(s, -1, buf, sizeof(buf));
      if (!spider_setting_exists(path) &&
          (strcmp(key, "normal") == 0 || strcmp(key, "_") == 0) && prefix[0]) {
        snprintf(path, sizeof(path), "%s", prefix);
      }
      if (!spider_setting_set(path, NULL, value, SPIDER_LAYER_SESSION)) {
        luaL_error(s, "theme: %s", spider_settings_error());
      }
    }
    lua_pop(s, 1);
  }
}

static int l_theme(lua_State *s) {
  luaL_checktype(s, 1, LUA_TTABLE);
  theme_walk(s, 1, "");
  return 0;
}

static int l_settings(lua_State *s) {
  const char *names[512];
  int n = spider_settings_matching(luaL_optstring(s, 1, ""), names, 512);
  lua_createtable(s, n, 0);
  for (int i = 0; i < n && i < 512; i++) {
    lua_pushstring(s, names[i]);
    lua_rawseti(s, -2, i + 1);
  }
  return 1;
}

static int l_messages(lua_State *s) {
  char *text = spider_messages_text();
  lua_pushstring(s, text);
  g_free(text);
  return 1;
}

static int l_mode(lua_State *s) {
  lua_pushstring(s, spider_mode_name(spider_ui()->mode));
  return 1;
}

static int l_config_dir(lua_State *s) {
  char *dir = g_build_filename(g_get_user_config_dir(), "spider", NULL);
  lua_pushstring(s, dir);
  g_free(dir);
  return 1;
}

static const luaL_Reg k_spider[] = {
    {"cmd", l_cmd},
    {"command", l_command},
    {"bind", l_bind},
    {"unbind", l_unbind},
    {"set", l_set},
    {"get", l_get},
    {"keyword", l_keyword},
    {"on", l_on},
    {"off", l_off},
    {"tabs", l_tabs},
    {"current_tab", l_current_tab},
    {"open", l_open},
    {"flash", l_flash},
    {"message", l_message},
    {"timer", l_timer},
    {"after", l_after},
    {"cancel_timer", l_cancel_timer},
    {"theme", l_theme},
    {"settings", l_settings},
    {"mode", l_mode},
    {"messages", l_messages},
    {"config_dir", l_config_dir},
    {NULL, NULL}};

static const luaL_Reg k_clipboard[] = {
    {"get", l_clipboard_get}, {"set", l_clipboard_set}, {NULL, NULL}};

static int open_spider(lua_State *s) {
  luaL_newlib(s, k_spider);
  luaL_newlib(s, k_clipboard);
  lua_setfield(s, -2, "clipboard");
  lua_pushstring(s, "0.3");
  lua_setfield(s, -2, "version");
  spider_lua_push_null(s);
  lua_setfield(s, -2, "null");
  luaL_getmetatable(s, TAB_META);
  lua_getfield(s, -1, "__index");
  lua_remove(s, -2);
  spider_lua_ext_open(s, lua_absindex(s, -2), lua_absindex(s, -1));
  lua_pop(s, 1);
  return 1;
}

static void set_package_path(void) {
  char *dir = g_build_filename(g_get_user_config_dir(), "spider", "lua", NULL);
  lua_getglobal(L, "package");
  lua_getfield(L, -1, "path");
  const char *old = lua_tostring(L, -1);
  char *path = g_strdup_printf("%s/?.lua;%s/?/init.lua;%s", dir, dir, old ? old : "");
  lua_pop(L, 1);
  lua_pushstring(L, path);
  lua_setfield(L, -2, "path");
  lua_pop(L, 1);
  g_free(path);
  g_free(dir);
}

static void create_state(void) {
  L = luaL_newstate();
  if (!L) {
    spider_message(SPIDER_MSG_ERROR, "lua: cannot create state");
    return;
  }
  luaL_openlibs(L);
  lua_newtable(L);
  lua_setfield(L, LUA_REGISTRYINDEX, HOOKS_KEY);
  lua_newtable(L);
  lua_setfield(L, LUA_REGISTRYINDEX, OWNER_KEY);

  luaL_newmetatable(L, TAB_META);
  luaL_newlib(L, k_tab_methods);
  lua_setfield(L, -2, "__index");
  lua_pushcfunction(L, tab_eq);
  lua_setfield(L, -2, "__eq");
  lua_pushcfunction(L, tab_tostring);
  lua_setfield(L, -2, "__tostring");
  lua_pop(L, 1);

  luaL_requiref(L, "spider", open_spider, 1);
  lua_pop(L, 1);
  set_package_path();
}

int spider_lua_run_string(const char *code, const char *chunk) {
  if (!L) {
    create_state();
  }
  if (!L || !code) {
    return 0;
  }
  if (luaL_loadbuffer(L, code, strlen(code), chunk ? chunk : "=lua") != LUA_OK) {
    report("load");
    return 0;
  }
  return pcall(0, 0, chunk ? chunk : "chunk");
}

int spider_lua_run_file(const char *path) {
  if (!L) {
    create_state();
  }
  if (!L || !path) {
    return 0;
  }
  if (luaL_loadfile(L, path) != LUA_OK) {
    report("load");
    return 0;
  }
  return pcall(0, 0, path);
}

static char *init_path(void) {
  return g_build_filename(g_get_user_config_dir(), "spider", "init.lua", NULL);
}

void spider_lua_init(void) {
  if (L) {
    return;
  }
  create_state();
  char *path = init_path();
  if (g_file_test(path, G_FILE_TEST_EXISTS)) {
    if (spider_lua_run_file(path)) {
      spider_message(SPIDER_MSG_INFO, "loaded %s", path);
    }
  }
  g_free(path);
  spider_lua_load_plugins();
}

void spider_lua_shutdown(void) {
  if (!L) {
    return;
  }
  g_generation++;
  spider_lua_ext_shutdown();
  if (g_timers) {
    GHashTableIter iter;
    gpointer key;
    gpointer value;
    g_hash_table_iter_init(&iter, g_timers);
    while (g_hash_table_iter_next(&iter, &key, &value)) {
      g_source_remove(GPOINTER_TO_UINT(key));
      g_free(value);
    }
    g_hash_table_remove_all(g_timers);
  }
  spider_command_unregister_flagged(SPIDER_CMD_USER);
  spider_settings_undefine_user();
  spider_lua_set_current_plugin(NULL);
  lua_close(L);
  L = NULL;
}

static gboolean source_later(gpointer data) {
  (void)data;
  g_source_pending = 0;
  spider_config_source();
  return G_SOURCE_REMOVE;
}

void spider_config_source(void) {
  if (g_depth > 0) {
    if (!g_source_pending) {
      g_source_pending = 1;
      g_idle_add(source_later, NULL);
    }
    return;
  }
  spider_lua_shutdown();
  spider_bind_reset_for_test();
  spider_settings_clear_layer(SPIDER_LAYER_SESSION);
  spider_config_reload();
  spider_lua_init();
  spider_lua_emit("startup", NULL, NULL, NULL);
  spider_ui_flash("config sourced");
}

int spider_lua_emit3(const char *event, spider_client_t *tab, const char *a, const char *b,
                     const char *c, char **out_string) {
  if (out_string) {
    *out_string = NULL;
  }
  if (!L || !event) {
    return 0;
  }
  int top = lua_gettop(L);
  lua_getfield(L, LUA_REGISTRYINDEX, HOOKS_KEY);
  if (lua_getfield(L, -1, event) != LUA_TTABLE) {
    lua_settop(L, top);
    spider_lua_segments_event(event);
    return 0;
  }
  const char *args[3] = {a, b, c};
  int nstrings = c ? 3 : b ? 2 : a ? 1 : 0;
  lua_Integer n = (lua_Integer)luaL_len(L, -1);
  int result = 0;
  int sawfalse = 0;
  for (lua_Integer i = 1; i <= n; i++) {
    if (lua_rawgeti(L, -1, i) != LUA_TFUNCTION) {
      lua_pop(L, 1);
      continue;
    }
    int nargs = 0;
    if (tab || nstrings) {
      push_tab(tab);
      nargs++;
    }
    for (int k = 0; k < nstrings; k++) {
      lua_pushstring(L, args[k] ? args[k] : "");
      nargs++;
    }
    if (pcall(nargs, 1, event)) {
      if (lua_type(L, -1) == LUA_TBOOLEAN) {
        if (lua_toboolean(L, -1)) {
          result = 1;
        } else {
          sawfalse = 1;
        }
      } else if (lua_type(L, -1) == LUA_TSTRING && out_string && !*out_string) {
        *out_string = g_strdup(lua_tostring(L, -1));
      }
      lua_pop(L, 1);
    }
  }
  lua_settop(L, top);
  spider_lua_segments_event(event);
  return sawfalse ? -1 : result;
}

int spider_lua_emit(const char *event, spider_client_t *tab, const char *a, const char *b) {
  return spider_lua_emit3(event, tab, a, b, NULL, NULL);
}

void spider_lua_setting_changed(const char *name, const char *host) {
  static int busy = 0;
  if (!L || busy) {
    return;
  }
  busy = 1;
  spider_lua_emit("setting_changed", NULL, name, host);
  busy = 0;
}

lua_State *spider_lua_state(void) {
  return L;
}

int spider_lua_depth(void) {
  return g_depth;
}

char *spider_lua_call_format(const char *field, spider_client_t *tab, const char *a) {
  if (!L || g_depth > 0) {
    return NULL;
  }
  lua_getglobal(L, "spider");
  if (lua_getfield(L, -1, field) != LUA_TFUNCTION) {
    lua_pop(L, 2);
    return NULL;
  }
  lua_remove(L, -2);
  push_tab(tab);
  lua_pushstring(L, a ? a : "");
  char *out = NULL;
  if (pcall(2, 1, field)) {
    if (lua_type(L, -1) == LUA_TSTRING) {
      out = g_strdup(lua_tostring(L, -1));
    }
    lua_pop(L, 1);
  } else {
    lua_getglobal(L, "spider");
    lua_pushnil(L);
    lua_setfield(L, -2, field);
    lua_pop(L, 1);
  }
  return out;
}
