#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lauxlib.h>
#include <lua.h>
#include <luakit/luakit.h>

#include "lua_internal.h"

static luakit_t *g_kit = NULL;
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
                                 "quit", "theme_changed", "plugin_loaded", "plugin_unloaded",
                                 NULL};

#define TAB_CLASS "spider.tab"

static int g_generation = 0;

static int traceback(lua_State *s) {
  const char *msg = lua_tostring(s, 1);
  if (!msg) {
    msg = luaL_tolstring(s, 1, NULL);
  }
  luaL_traceback(s, s, msg, 1);
  return 1;
}

static void flash_error(const char *prefix, const char *err) {
  char flash[256];
  const char *line = err ? err : "error";
  const char *nl = strchr(line, '\n');
  int n = nl ? (int)(nl - line) : (int)strlen(line);
  snprintf(flash, sizeof(flash), "%s: %.*s", prefix, n > 200 ? 200 : n, line);
  spider_ui_flash(flash);
}

static void report_owner(const char *where, const char *owner) {
  const char *err = lua_tostring(L, -1);
  char prefix[160];
  if (owner) {
    snprintf(prefix, sizeof(prefix), "lua [%s]", owner);
    spider_message(SPIDER_MSG_ERROR, "lua [%s] %s: %s", owner, where, err ? err : "(error)");
  } else {
    snprintf(prefix, sizeof(prefix), "lua");
    spider_message(SPIDER_MSG_ERROR, "lua %s: %s", where, err ? err : "(error)");
  }
  flash_error(prefix, err);
  lua_pop(L, 1);
}

static void on_kit_error(luakit_t *kit, luakit_status_t status, const char *message,
                         void *data) {
  (void)kit, (void)status, (void)data;
  spider_message(SPIDER_MSG_ERROR, "lua: %s", message ? message : "(error)");
  flash_error("lua", message);
}

static int pcall_owner(int nargs, int nresults, const char *where, const char *owner) {
  int base = lua_gettop(L) - nargs;
  char *who = g_strdup(owner);
  lua_pushcfunction(L, traceback);
  lua_insert(L, base);
  g_depth++;
  int rc = lua_pcall(L, nargs, nresults, base);
  g_depth--;
  lua_remove(L, base);
  if (rc != LUA_OK) {
    report_owner(where, who);
  }
  g_free(who);
  return rc == LUA_OK;
}

static int pcall(int nargs, int nresults, const char *where) {
  return pcall_owner(nargs, nresults, where, NULL);
}

luakit_t *spider_lua_kit(void) {
  return g_kit;
}

void spider_lua_enter(void) {
  g_depth++;
}

void spider_lua_leave(void) {
  g_depth--;
}

const char *spider_lua_owner(lua_State *s) {
  return s ? luakit_plugin_current(s) : NULL;
}

int spider_same_owner(const char *a, const char *b) {
  return a && b && strcmp(a, b) == 0;
}

void spider_lua_unref(int ref) {
  if (L && ref != LUA_NOREF && ref != LUA_REFNIL) {
    luaL_unref(L, LUA_REGISTRYINDEX, ref);
  }
}

struct spider_fn {
  luakit_ref_t ref;
  luakit_task_t task;
  int generation;
  int base;
};

spider_fn_t *spider_fn_new(lua_State *s, int idx) {
  luaL_checktype(s, idx, LUA_TFUNCTION);
  luakit_ref_t ref = luakit_ref_new(s, idx);
  if (!ref) {
    luaL_error(s, "cannot keep this function");
  }
  spider_fn_t *fn = g_new0(spider_fn_t, 1);
  fn->ref = ref;
  fn->generation = g_generation;
  return fn;
}

spider_fn_t *spider_fn_wait(lua_State *s) {
  luakit_task_t task = luakit_task_current(s);
  if (!task) {
    return NULL;
  }
  spider_fn_t *fn = g_new0(spider_fn_t, 1);
  fn->task = task;
  fn->generation = g_generation;
  return fn;
}

int spider_fn_wait_possible(lua_State *s) {
  return luakit_task_current(s) != 0;
}

static int spider_fn_is_task(const spider_fn_t *fn) {
  return fn && fn->task != 0;
}

static int fn_alive(const spider_fn_t *fn) {
  return fn && g_kit && L && fn->generation == g_generation;
}

static const char *spider_fn_owner(const spider_fn_t *fn) {
  if (!fn_alive(fn) || !fn->ref) {
    return NULL;
  }
  return luakit_ref_owner(g_kit, fn->ref);
}

int spider_fn_owned(const spider_fn_t *fn, const char *owner) {
  return spider_same_owner(spider_fn_owner(fn), owner);
}

int spider_fn_begin(spider_fn_t *fn) {
  if (!fn_alive(fn)) {
    return 0;
  }
  if (fn->task) {
    fn->base = lua_gettop(L);
    return 1;
  }
  return luakit_ref_push(g_kit, fn->ref) == LUAKIT_OK;
}

static void push_registry_value(lua_State *s, void *data) {
  lua_rawgeti(s, LUA_REGISTRYINDEX, (int)(intptr_t)data);
}

int spider_fn_call(spider_fn_t *fn, int nargs, int nresults, const char *where) {
  if (!fn->task) {
    return pcall_owner(nargs, nresults, where, spider_fn_owner(fn));
  }
  int refs[LUAKIT_EVENT_MAX_ARGS];
  luakit_value_t values[LUAKIT_EVENT_MAX_ARGS];
  int count = nargs < LUAKIT_EVENT_MAX_ARGS ? nargs : LUAKIT_EVENT_MAX_ARGS;
  lua_settop(L, fn->base + count);
  for (int i = count - 1; i >= 0; i--) {
    refs[i] = luaL_ref(L, LUA_REGISTRYINDEX);
    values[i] = luakit_value_push(push_registry_value, (void *)(intptr_t)refs[i]);
  }
  lua_settop(L, fn->base);
  luakit_task_t task = fn->task;
  fn->task = 0;
  g_depth++;
  luakit_status_t rc = luakit_task_resume(g_kit, task, values, (size_t)count);
  g_depth--;
  for (int i = 0; i < count; i++) {
    luaL_unref(L, LUA_REGISTRYINDEX, refs[i]);
  }
  (void)where;
  for (int i = 0; i < nresults; i++) {
    lua_pushnil(L);
  }
  return rc == LUAKIT_OK;
}

void spider_fn_free(spider_fn_t *fn) {
  if (!fn) {
    return;
  }
  if (fn_alive(fn)) {
    if (fn->ref) {
      luakit_ref_free(g_kit, fn->ref);
    } else if (fn->task) {
      luakit_task_cancel(g_kit, fn->task);
    }
  }
  g_free(fn);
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
  int *id = luakit_class_new(s, TAB_CLASS, sizeof(int));
  *id = client->id;
}

static void push_tab_id(lua_State *s, void *data) {
  int *id = luakit_class_new(s, TAB_CLASS, sizeof(int));
  *id = GPOINTER_TO_INT(data);
}

spider_client_t *spider_lua_check_tab(lua_State *s, int idx) {
  int *id = luakit_class_check(s, idx, TAB_CLASS);
  spider_client_t *client = spider_tab_by_id(*id);
  if (!client) {
    luaL_error(s, "tab %d is closed", *id);
  }
  return client;
}

static int tab_url(lua_State *s) {
  spider_client_t *c = spider_lua_check_tab(s, 1);
  lua_pushstring(s, c->url ? c->url : "");
  return 1;
}

static int tab_title(lua_State *s) {
  spider_client_t *c = spider_lua_check_tab(s, 1);
  lua_pushstring(s, c->title ? c->title : "");
  return 1;
}

static int tab_index(lua_State *s) {
  spider_client_t *c = spider_lua_check_tab(s, 1);
  lua_pushinteger(s, spider_tab_index(c) + 1);
  return 1;
}

static int tab_id(lua_State *s) {
  int *id = luakit_class_check(s, 1, TAB_CLASS);
  lua_pushinteger(s, *id);
  return 1;
}

static int tab_valid(lua_State *s) {
  int *id = luakit_class_check(s, 1, TAB_CLASS);
  lua_pushboolean(s, spider_tab_by_id(*id) != NULL);
  return 1;
}

static int tab_loading(lua_State *s) {
  spider_client_t *c = spider_lua_check_tab(s, 1);
  lua_pushboolean(s, c->loading);
  return 1;
}

static int tab_private(lua_State *s) {
  spider_client_t *c = spider_lua_check_tab(s, 1);
  lua_pushboolean(s, c->is_private);
  return 1;
}

static int tab_asleep(lua_State *s) {
  spider_client_t *c = spider_lua_check_tab(s, 1);
  lua_pushboolean(s, c->asleep);
  return 1;
}

static int tab_open(lua_State *s) {
  spider_client_t *c = spider_lua_check_tab(s, 1);
  spider_open_url(c, luaL_checkstring(s, 2));
  return 0;
}

static int tab_close(lua_State *s) {
  spider_tab_close(spider_lua_check_tab(s, 1));
  return 0;
}

static int tab_select(lua_State *s) {
  spider_client_t *c = spider_lua_check_tab(s, 1);
  spider_tab_select(spider_tab_index(c));
  return 0;
}

static int tab_js(lua_State *s) {
  spider_client_t *c = spider_lua_check_tab(s, 1);
  spider_exec_js(c->browser, luaL_checkstring(s, 2));
  return 0;
}

static int tab_cmd(lua_State *s) {
  spider_client_t *c = spider_lua_check_tab(s, 1);
  spider_run_command_count(c, luaL_checkstring(s, 2), (int)luaL_optinteger(s, 3, 0));
  return 0;
}

static int tab_eq(lua_State *s) {
  int *a = luakit_class_check(s, 1, TAB_CLASS);
  int *b = luakit_class_check(s, 2, TAB_CLASS);
  lua_pushboolean(s, *a == *b);
  return 1;
}

static int tab_tostring(lua_State *s) {
  int *id = luakit_class_check(s, 1, TAB_CLASS);
  spider_client_t *c = spider_tab_by_id(*id);
  lua_pushfstring(s, "tab(%d %s)", *id, c && c->url ? c->url : "closed");
  return 1;
}

static const luaL_Reg k_tab_methods[] = {
    {"url", tab_url},         {"title", tab_title},   {"index", tab_index},
    {"id", tab_id},           {"valid", tab_valid},   {"loading", tab_loading},
    {"private", tab_private}, {"open", tab_open},     {"close", tab_close},
    {"asleep", tab_asleep},
    {"select", tab_select},   {"js", tab_js},         {"cmd", tab_cmd},
    {NULL, NULL}};

static const luaL_Reg k_tab_meta[] = {
    {"__eq", tab_eq}, {"__tostring", tab_tostring}, {NULL, NULL}};

static void lua_fn_destroy(void *data) {
  spider_fn_free(data);
}

static void lua_fn_command(spider_client_t *client, const char *arg, int count, void *data) {
  spider_fn_t *fn = data;
  if (!spider_fn_begin(fn)) {
    return;
  }
  lua_pushstring(L, arg ? arg : "");
  if (count > 0) {
    lua_pushinteger(L, count);
  } else {
    lua_pushnil(L);
  }
  spider_lua_push_tab(L, client ? client : spider_tab_active());
  spider_fn_call(fn, 3, 0, "command");
}

static int command_owned_by(const spider_cmd_t *cmd, void *ctx) {
  return cmd->destroy == lua_fn_destroy && cmd->data && spider_fn_owned(cmd->data, ctx);
}

const char *spider_lua_opt_string(lua_State *s, int idx, const char *key) {
  if (lua_type(s, idx) != LUA_TTABLE) {
    return NULL;
  }
  lua_getfield(s, idx, key);
  const char *v = lua_tostring(s, -1);
  lua_pop(s, 1);
  return v;
}

int spider_lua_opt_bool(lua_State *s, int idx, const char *key) {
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
  spider_fn_t *fn = spider_fn_new(s, 2);
  const char *help = spider_lua_opt_string(s, 3, "help");
  int flags = SPIDER_CMD_USER;
  if (spider_lua_opt_bool(s, 3, "repeatable")) {
    flags |= SPIDER_CMD_REPEATABLE;
  }
  spider_command_register(name, lua_fn_command, help ? help : "(lua)", flags, fn,
                          lua_fn_destroy);
  return 0;
}

static int l_bind(lua_State *s) {
  const char *keys = luaL_checkstring(s, 1);
  const char *help = spider_lua_opt_string(s, 3, "help");
  const char *mode = spider_lua_opt_string(s, 3, "mode");
  if (lua_type(s, 2) == LUA_TFUNCTION) {
    char name[64];
    snprintf(name, sizeof(name), "lua-fn-%d", ++g_fn_serial);
    spider_fn_t *fn = spider_fn_new(s, 2);
    spider_command_register(name, lua_fn_command, help ? help : "(lua)",
                            SPIDER_CMD_USER | SPIDER_CMD_HIDDEN, fn, lua_fn_destroy);
    if (!spider_bind_set_owned(mode, keys, name, help, spider_lua_owner(s))) {
      return luaL_error(s, "unknown mode: %s", mode);
    }
  } else {
    const char *command = luaL_checkstring(s, 2);
    if (!spider_bind_set_owned(mode, keys, command, help, spider_lua_owner(s))) {
      return luaL_error(s, "unknown mode: %s", mode);
    }
  }
  return 0;
}

static int l_unbind(lua_State *s) {
  const char *keys = luaL_checkstring(s, 1);
  const char *mode = lua_type(s, 2) == LUA_TTABLE ? spider_lua_opt_string(s, 2, "mode") : NULL;
  if (!spider_unbind_owned(mode, keys, spider_lua_owner(s))) {
    return luaL_error(s, "unknown mode: %s", mode);
  }
  return 0;
}

const char *spider_lua_scalar(lua_State *s, int idx, char *buf, size_t len) {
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
  default:
    return NULL;
  }
}

static const char *value_string(lua_State *s, int idx, char *buf, size_t len) {
  if (lua_isnoneornil(s, idx)) {
    return NULL;
  }
  const char *v = spider_lua_scalar(s, idx, buf, len);
  if (!v) {
    luaL_error(s, "setting value must be a string, number, boolean or nil");
  }
  return v;
}

static int l_set(lua_State *s) {
  const char *name = luaL_checkstring(s, 1);
  char buf[64];
  const char *value = value_string(s, 2, buf, sizeof(buf));
  const char *host = spider_lua_opt_string(s, 3, "host");
  int save = spider_lua_opt_bool(s, 3, "save");
  if (spider_settings_loading()) {
    if (value) {
      char *line = host ? g_strdup_printf("%s %s %s", name, host, value)
                        : g_strdup_printf("%s %s", name, value);
      spider_config_apply_saved_line(line);
      g_free(line);
    }
    return 0;
  }
  spider_layer_t layer = save ? SPIDER_LAYER_SAVED : SPIDER_LAYER_SESSION;
  if (!spider_setting_set(name, host, value, layer)) {
    return luaL_error(s, "%s", spider_settings_error());
  }
  if (save) {
    spider_config_save();
  }
  return 0;
}

static int l_config_line(lua_State *s) {
  const char *line = luaL_checkstring(s, 1);
  if (spider_settings_loading()) {
    spider_config_apply_saved_line(line);
    return 0;
  }
  if (!spider_config_apply_line(line, SPIDER_LAYER_SAVED)) {
    return luaL_error(s, "%s", spider_settings_error());
  }
  spider_config_save();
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
  if (url) {
    spider_plugins_track(spider_lua_owner(s), SPIDER_OWNED_KEYWORD, word, 0);
  }
  return 0;
}

static int l_tabs(lua_State *s) {
  int n = spider_tab_count();
  lua_createtable(s, n, 0);
  for (int i = 0; i < n; i++) {
    spider_lua_push_tab(s, spider_tab_at(i));
    lua_rawseti(s, -2, i + 1);
  }
  return 1;
}

static int l_current_tab(lua_State *s) {
  spider_lua_push_tab(s, spider_tab_active());
  return 1;
}

static int l_open(lua_State *s) {
  const char *url = luaL_checkstring(s, 1);
  const char *where = spider_lua_opt_string(s, 2, "target");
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
  spider_fn_t *fn;
  int repeat;
  guint source;
} lua_timer_t;

static void timer_free(lua_timer_t *t) {
  spider_fn_free(t->fn);
  g_free(t);
}

static GHashTable *g_timers = NULL;

static void timer_forget(lua_timer_t *t) {
  if (g_timers) {
    g_hash_table_remove(g_timers, GUINT_TO_POINTER(t->source));
  }
}

static gboolean timer_fire(gpointer data) {
  lua_timer_t *t = data;
  if (!spider_fn_begin(t->fn)) {
    timer_forget(t);
    timer_free(t);
    return G_SOURCE_REMOVE;
  }
  int ok = spider_fn_call(t->fn, 0, 1, "timer");
  int keep = t->repeat && ok && !spider_fn_is_task(t->fn);
  if (ok) {
    if (lua_type(L, -1) == LUA_TBOOLEAN && !lua_toboolean(L, -1)) {
      keep = 0;
    }
    lua_pop(L, 1);
  }
  if (!keep) {
    timer_forget(t);
    timer_free(t);
    return G_SOURCE_REMOVE;
  }
  return G_SOURCE_CONTINUE;
}

static guint add_timer(spider_fn_t *fn, lua_Integer ms, int repeat) {
  lua_timer_t *t = g_new0(lua_timer_t, 1);
  t->fn = fn;
  t->repeat = repeat;
  t->source = g_timeout_add((guint)(ms < 0 ? 0 : ms), timer_fire, t);
  if (!g_timers) {
    g_timers = g_hash_table_new(g_direct_hash, g_direct_equal);
  }
  g_hash_table_insert(g_timers, GUINT_TO_POINTER(t->source), t);
  return t->source;
}

static guint start_timer(lua_State *s, lua_Integer ms, int fn_idx, int repeat) {
  return add_timer(spider_fn_new(s, fn_idx), ms, repeat);
}

static int l_sleep(lua_State *s) {
  lua_Integer ms = luaL_checkinteger(s, 1);
  spider_fn_t *task = spider_fn_wait(s);
  if (!task) {
    return luaL_error(s, "spider.sleep only works inside spider.async");
  }
  add_timer(task, ms, 0);
  return lua_yield(s, 0);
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
  timer_free(t);
  lua_pushboolean(s, 1);
  return 1;
}

static int l_timer(lua_State *s) {
  lua_Integer ms = luaL_checkinteger(s, 1);
  lua_pushinteger(s, (lua_Integer)start_timer(s, ms, 2, spider_lua_opt_bool(s, 3, "repeat")));
  return 1;
}

static int l_clipboard_get(lua_State *s) {
  int primary = spider_lua_opt_bool(s, 1, "primary");
  char *text = primary ? SDL_GetPrimarySelectionText() : SDL_GetClipboardText();
  lua_pushstring(s, text ? text : "");
  SDL_free(text);
  return 1;
}

static int l_clipboard_set(lua_State *s) {
  const char *text = luaL_checkstring(s, 1);
  if (spider_lua_opt_bool(s, 2, "primary")) {
    SDL_SetPrimarySelectionText(text);
  } else {
    SDL_SetClipboardText(text);
  }
  return 0;
}


static int theme_meta_key(const char *key) {
  return strcmp(key, "name") == 0 || strcmp(key, "author") == 0 ||
         strcmp(key, "description") == 0 || strcmp(key, "base") == 0;
}

static int theme_may_set(const char *name) {
  static const char *const prefixes[] = {"tabs.", "statusbar.", "fonts.", "panel.", "hints.",
                                         "start.", "colors.", NULL};
  static const char *const behaviour[] = {"tabs.sleep", "tabs.sleep-after", "tabs.open-next",
                                          "hints.chars", "start.sections", NULL};
  for (int i = 0; behaviour[i]; i++) {
    if (strcmp(name, behaviour[i]) == 0) {
      return 0;
    }
  }
  if (strcmp(name, "ui.scale") == 0 || strcmp(name, "color-scheme") == 0) {
    return 1;
  }
  for (int i = 0; prefixes[i]; i++) {
    if (g_str_has_prefix(name, prefixes[i])) {
      return 1;
    }
  }
  return 0;
}

static int theme_walk_settings(lua_State *s, int idx, const char *prefix, spider_layer_t layer,
                               GString *errors) {
  int failed = 0;
  idx = lua_absindex(s, idx);
  lua_pushnil(s);
  while (lua_next(s, idx)) {
    if (lua_type(s, -2) != LUA_TSTRING) {
      lua_pop(s, 1);
      continue;
    }
    char name[256];
    snprintf(name, sizeof(name), "%s%s%s", prefix, prefix[0] ? "." : "", lua_tostring(s, -2));
    if (lua_type(s, -1) == LUA_TTABLE) {
      failed += theme_walk_settings(s, -1, name, layer, errors);
    } else {
      char buf[64];
      const char *value = spider_lua_scalar(s, -1, buf, sizeof(buf));
      const char *problem = NULL;
      if (!theme_may_set(name)) {
        problem = "themes can only change how spider looks";
      } else if (!value) {
        problem = "expected a string, number or boolean";
      } else if (!spider_setting_set(name, NULL, value, layer)) {
        problem = spider_settings_error();
      }
      if (problem) {
        if (errors && !failed) {
          g_string_append_printf(errors, "settings.%s: %s", name, problem);
        }
        failed++;
      }
    }
    lua_pop(s, 1);
  }
  return failed;
}

int spider_lua_theme_walk(lua_State *s, int idx, const char *prefix, spider_layer_t layer,
                          int skip_meta, GString *errors) {
  int failed = 0;
  idx = lua_absindex(s, idx);
  lua_pushnil(s);
  while (lua_next(s, idx)) {
    if (lua_type(s, -2) != LUA_TSTRING) {
      lua_pop(s, 1);
      continue;
    }
    const char *key = lua_tostring(s, -2);
    char path[256];
    if (!prefix[0] && skip_meta && theme_meta_key(key)) {
      lua_pop(s, 1);
      continue;
    }
    if (!prefix[0] && strcmp(key, "settings") == 0 && lua_type(s, -1) == LUA_TTABLE) {
      failed += theme_walk_settings(s, -1, "", layer, errors);
      lua_pop(s, 1);
      continue;
    }
    if (!prefix[0] && (strcmp(key, "fonts") == 0 || strcmp(key, "font") == 0)) {
      snprintf(path, sizeof(path), "fonts");
    } else if (!prefix[0] && strcmp(key, "colors") == 0) {
      snprintf(path, sizeof(path), "colors");
    } else if (!prefix[0]) {
      snprintf(path, sizeof(path), "colors.%s", key);
    } else {
      snprintf(path, sizeof(path), "%s.%s", prefix, key);
    }
    if (lua_type(s, -1) == LUA_TTABLE) {
      failed += spider_lua_theme_walk(s, -1, path, layer, 0, errors);
    } else {
      char buf[64];
      const char *value = spider_lua_scalar(s, -1, buf, sizeof(buf));
      if (!spider_setting_exists(path) &&
          (strcmp(key, "normal") == 0 || strcmp(key, "_") == 0) && prefix[0]) {
        snprintf(path, sizeof(path), "%s", prefix);
      }
      if (!value) {
        if (errors && !failed) {
          g_string_append_printf(errors, "%s: expected a string, number or boolean", path);
        }
        failed++;
      } else if (!spider_setting_set(path, NULL, value, layer)) {
        if (errors && !failed) {
          g_string_append(errors, spider_settings_error());
        }
        failed++;
      }
    }
    lua_pop(s, 1);
  }
  return failed;
}

static int l_theme(lua_State *s) {
  luaL_checktype(s, 1, LUA_TTABLE);
  GString *errors = g_string_new("");
  int failed = spider_lua_theme_walk(s, 1, "", SPIDER_LAYER_SESSION, 0, errors);
  if (failed) {
    lua_pushfstring(s, "theme: %s", errors->str);
    g_string_free(errors, TRUE);
    return lua_error(s);
  }
  g_string_free(errors, TRUE);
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

static int l_theme_files(lua_State *s) {
  GPtrArray *names = spider_themes_list();
  lua_createtable(s, (int)names->len, 0);
  for (guint i = 0; i < names->len; i++) {
    lua_pushstring(s, g_ptr_array_index(names, i));
    lua_rawseti(s, -2, (lua_Integer)i + 1);
  }
  g_ptr_array_free(names, TRUE);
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
    {"config_line", l_config_line},
    {"on", luakit_lua_event_on},
    {"off", luakit_lua_event_off},
    {"events", luakit_lua_event_list},
    {"async", luakit_lua_async},
    {"sleep", l_sleep},
    {"serialize", luakit_lua_serialize},
    {"tabs", l_tabs},
    {"current_tab", l_current_tab},
    {"open", l_open},
    {"flash", l_flash},
    {"message", l_message},
    {"timer", l_timer},
    {"after", l_after},
    {"cancel_timer", l_cancel_timer},
    {"theme", l_theme},
    {"theme_get", luakit_lua_theme_get},
    {"themes", l_theme_files},
    {"settings", l_settings},
    {"mode", l_mode},
    {"messages", l_messages},
    {"config_dir", l_config_dir},
    {NULL, NULL}};

static const luaL_Reg k_clipboard[] = {
    {"get", l_clipboard_get}, {"set", l_clipboard_set}, {NULL, NULL}};

static int spider_index(lua_State *s) {
  const char *key = lua_tostring(s, 2);
  if (!key || strcmp(key, "plugin") != 0) {
    return 0;
  }
  return spider_plugins_push_current(s);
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

static void push_null_constant(lua_State *s, void *data) {
  (void)data;
  spider_lua_push_null(s);
}

static int open_spider(void) {
  luakit_constant_t constants[] = {
      {"version", luakit_value_string(SPIDER_VERSION_STRING)},
      {"null", luakit_value_push(push_null_constant, NULL)},
      {NULL, luakit_value_nil()}};
  if (luakit_class_define(g_kit, TAB_CLASS, k_tab_methods, k_tab_meta, NULL) != LUAKIT_OK ||
      luakit_register_namespace(g_kit, "spider", k_spider) != LUAKIT_OK ||
      luakit_register_namespace(g_kit, "spider.clipboard", k_clipboard) != LUAKIT_OK ||
      luakit_register_constants(g_kit, "spider", constants) != LUAKIT_OK ||
      !spider_plugins_register(g_kit) || !spider_lua_ext_open(g_kit)) {
    return 0;
  }
  for (int i = 0; k_events[i]; i++) {
    luakit_event_declare(g_kit, k_events[i]);
  }
  luakit_event_set_strict(g_kit, 1);
  lua_getglobal(L, "spider");
  lua_createtable(L, 0, 1);
  lua_pushcfunction(L, spider_index);
  lua_setfield(L, -2, "__index");
  lua_setmetatable(L, -2);
  lua_pop(L, 1);
  return 1;
}

static void create_state(void) {
  luakit_options_t opts;
  luakit_options_init(&opts);
  opts.on_error = on_kit_error;
  g_kit = luakit_new(&opts);
  if (!g_kit) {
    spider_message(SPIDER_MSG_ERROR, "lua: cannot create state");
    return;
  }
  L = luakit_state(g_kit);
  if (!open_spider()) {
    spider_message(SPIDER_MSG_ERROR, "lua: cannot register the spider API: %s",
                   luakit_error(g_kit));
  }
  set_package_path();
  luakit_plugin_set_app_version(g_kit, SPIDER_VERSION_STRING);
  luakit_plugin_set_unload_handler(g_kit, spider_plugins_on_unload, NULL);
}

int spider_lua_run_string(const char *code, const char *chunk) {
  if (!g_kit) {
    create_state();
  }
  if (!g_kit || !code) {
    return 0;
  }
  g_depth++;
  luakit_status_t rc = luakit_run_string(g_kit, code, chunk ? chunk : "=lua");
  g_depth--;
  return rc == LUAKIT_OK;
}

int spider_lua_run_file(const char *path) {
  if (!g_kit) {
    create_state();
  }
  if (!g_kit || !path) {
    return 0;
  }
  g_depth++;
  luakit_status_t rc = luakit_run_file(g_kit, path);
  g_depth--;
  return rc == LUAKIT_OK;
}

static char *init_path(void) {
  return g_build_filename(g_get_user_config_dir(), "spider", "init.lua", NULL);
}

void spider_lua_init(void) {
  if (g_kit) {
    return;
  }
  create_state();
  if (!g_kit) {
    return;
  }
  spider_settings_page_load();
  char *path = init_path();
  if (g_file_test(path, G_FILE_TEST_EXISTS)) {
    if (spider_lua_run_file(path)) {
      spider_message(SPIDER_MSG_INFO, "loaded %s", path);
    }
  }
  g_free(path);
  spider_plugins_load_all();
  spider_themes_apply();
}

void spider_lua_drop_owner(const char *owner) {
  if (!owner) {
    return;
  }
  spider_command_unregister_matching(command_owned_by, (void *)owner);
  spider_bind_drop_owner(owner);
  if (g_timers) {
    GHashTableIter iter;
    gpointer key;
    gpointer value;
    g_hash_table_iter_init(&iter, g_timers);
    while (g_hash_table_iter_next(&iter, &key, &value)) {
      lua_timer_t *t = value;
      if (spider_fn_owned(t->fn, owner)) {
        g_source_remove(GPOINTER_TO_UINT(key));
        timer_free(t);
        g_hash_table_iter_remove(&iter);
      }
    }
  }
}

void spider_lua_shutdown(void) {
  if (!g_kit) {
    return;
  }
  g_depth++;
  luakit_plugin_unload_all(g_kit);
  g_depth--;
  g_generation++;
  spider_lua_ext_shutdown();
  if (g_timers) {
    GHashTableIter iter;
    gpointer key;
    gpointer value;
    g_hash_table_iter_init(&iter, g_timers);
    while (g_hash_table_iter_next(&iter, &key, &value)) {
      g_source_remove(GPOINTER_TO_UINT(key));
      timer_free(value);
    }
    g_hash_table_remove_all(g_timers);
  }
  spider_command_unregister_flagged(SPIDER_CMD_USER);
  spider_settings_undefine_user();
  spider_plugins_shutdown();
  luakit_free(g_kit);
  g_kit = NULL;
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

typedef struct {
  int result;
  int sawfalse;
  char **out;
} emit_acc_t;

static int on_emit_result(luakit_t *kit, const luakit_value_t *values, size_t n, void *data) {
  (void)kit;
  emit_acc_t *acc = data;
  if (n < 1) {
    return LUAKIT_EVENT_CONTINUE;
  }
  if (values[0].type == LUAKIT_VALUE_BOOLEAN) {
    if (values[0].value.boolean) {
      acc->result = 1;
    } else {
      acc->sawfalse = 1;
    }
  } else if (values[0].type == LUAKIT_VALUE_STRING && acc->out && !*acc->out) {
    *acc->out = g_strdup(values[0].value.string);
  }
  return LUAKIT_EVENT_CONTINUE;
}

int spider_lua_emit3(const char *event, spider_client_t *tab, const char *a, const char *b,
                     const char *c, char **out_string) {
  if (out_string) {
    *out_string = NULL;
  }
  if (!g_kit || !event) {
    return 0;
  }
  const char *strings[3] = {a, b, c};
  int nstrings = c ? 3 : b ? 2 : a ? 1 : 0;
  luakit_value_t args[4];
  size_t nargs = 0;
  if (tab || nstrings) {
    args[nargs++] = tab ? luakit_value_push(push_tab_id, GINT_TO_POINTER(tab->id))
                        : luakit_value_nil();
  }
  for (int k = 0; k < nstrings; k++) {
    args[nargs++] = luakit_value_string(strings[k] ? strings[k] : "");
  }
  emit_acc_t acc = {0, 0, out_string};
  g_depth++;
  luakit_event_emit_results(g_kit, event, args, nargs, on_emit_result, &acc);
  g_depth--;
  spider_lua_segments_event(event);
  return acc.sawfalse ? -1 : acc.result;
}

int spider_lua_emit(const char *event, spider_client_t *tab, const char *a, const char *b) {
  return spider_lua_emit3(event, tab, a, b, NULL, NULL);
}

void spider_lua_setting_changed(const char *name, const char *host) {
  static int busy = 0;
  if (!g_kit || busy) {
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
  return g_depth + (g_kit ? luakit_depth(g_kit) : 0);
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
  spider_lua_push_tab(L, tab);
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
