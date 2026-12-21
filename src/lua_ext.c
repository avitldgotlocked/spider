#include "spider.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <gio/gio.h>
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

#include "lua_internal.h"

#define L spider_lua_state()

typedef struct {
  int ref;
  int generation;
  int epoch;
  char *owner;
} pending_fn_t;

static pending_fn_t *pending_new(lua_State *s, int idx) {
  pending_fn_t *p = g_new0(pending_fn_t, 1);
  p->ref = spider_lua_ref_fn(s, idx);
  p->generation = spider_lua_generation();
  p->owner = g_strdup(spider_lua_owner(s));
  p->epoch = spider_lua_owner_epoch(p->owner);
  return p;
}

static int pending_live(const pending_fn_t *p) {
  return p && L && p->generation == spider_lua_generation() &&
         p->epoch == spider_lua_owner_epoch(p->owner);
}

static int pending_push(pending_fn_t *p) {
  if (!pending_live(p)) {
    return 0;
  }
  lua_rawgeti(L, LUA_REGISTRYINDEX, p->ref);
  return 1;
}

static int pending_owned(const pending_fn_t *p, const char *owner) {
  return p && spider_same_owner(p->owner, owner);
}

static void pending_free(pending_fn_t *p) {
  if (!p) {
    return;
  }
  if (L && p->generation == spider_lua_generation()) {
    spider_lua_unref(p->ref);
  }
  g_free(p->owner);
  g_free(p);
}

static const char *scalar_string(lua_State *s, int idx, char *buf, size_t len) {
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

static void spawn_done(int code, const char *out, const char *err, void *data) {
  pending_fn_t *p = data;
  if (pending_push(p)) {
    lua_pushinteger(L, code);
    lua_pushstring(L, out ? out : "");
    lua_pushstring(L, err ? err : "");
    spider_lua_pcall(3, 0, "spawn callback");
  }
  pending_free(p);
}

static void ignore_done(int code, const char *out, const char *err, void *data) {
  (void)out, (void)data;
  if (code != 0 && err && err[0]) {
    spider_message(SPIDER_MSG_WARNING, "spawn: %s", err);
  }
}

static int l_spawn(lua_State *s) {
  char **argv = NULL;
  if (lua_type(s, 1) == LUA_TTABLE) {
    lua_Integer n = (lua_Integer)luaL_len(s, 1);
    if (n < 1) {
      return luaL_error(s, "spawn: empty argv");
    }
    argv = g_new0(char *, (gsize)n + 1);
    for (lua_Integer i = 1; i <= n; i++) {
      lua_rawgeti(s, 1, i);
      char buf[64];
      const char *v = scalar_string(s, -1, buf, sizeof(buf));
      if (!v) {
        g_strfreev(argv);
        return luaL_error(s, "spawn: argv[%d] is not a string", (int)i);
      }
      argv[i - 1] = g_strdup(v);
      lua_pop(s, 1);
    }
  } else {
    const char *line = luaL_checkstring(s, 1);
    GError *error = NULL;
    if (!g_shell_parse_argv(line, NULL, &argv, &error)) {
      lua_pushfstring(s, "spawn: %s", error ? error->message : "bad command");
      g_clear_error(&error);
      return lua_error(s);
    }
  }
  spider_spawn_opts_t opts = {0};
  char **env = NULL;
  size_t stdin_len = 0;
  if (lua_type(s, 2) == LUA_TTABLE) {
    opts.cwd = spider_lua_opt_string(s, 2, "cwd");
    opts.userscript = spider_lua_opt_bool(s, 2, "userscript");
    lua_getfield(s, 2, "stdin");
    if (lua_type(s, -1) == LUA_TSTRING) {
      opts.stdin_data = lua_tolstring(s, -1, &stdin_len);
      opts.stdin_len = stdin_len;
    }
    lua_pop(s, 1);
    lua_getfield(s, 2, "env");
    if (lua_type(s, -1) == LUA_TTABLE) {
      GPtrArray *pairs = g_ptr_array_new();
      lua_pushnil(s);
      while (lua_next(s, -2)) {
        char buf[64];
        const char *v = scalar_string(s, -1, buf, sizeof(buf));
        if (lua_type(s, -2) == LUA_TSTRING && v) {
          g_ptr_array_add(pairs, g_strdup_printf("%s=%s", lua_tostring(s, -2), v));
        }
        lua_pop(s, 1);
      }
      g_ptr_array_add(pairs, NULL);
      env = (char **)g_ptr_array_free(pairs, FALSE);
      opts.env = env;
    }
    lua_pop(s, 1);
    lua_getfield(s, 2, "tab");
    if (!lua_isnil(s, -1)) {
      opts.tab = spider_lua_check_tab(s, -1);
    }
    lua_pop(s, 1);
  }
  if (opts.userscript && !opts.tab) {
    opts.tab = spider_tab_active();
  }
  pending_fn_t *p = NULL;
  if (lua_type(s, 2) == LUA_TTABLE) {
    lua_getfield(s, 2, "on_exit");
    if (lua_type(s, -1) == LUA_TFUNCTION) {
      p = pending_new(s, -1);
    }
    lua_pop(s, 1);
  }
  int id = spider_spawn_argv(argv, &opts, p ? spawn_done : ignore_done, p);
  g_strfreev(argv);
  g_strfreev(env);
  lua_pushinteger(s, id);
  return 1;
}

static int l_kill(lua_State *s) {
  int id = (int)luaL_checkinteger(s, 1);
  int sig = (int)luaL_optinteger(s, 2, SIGTERM);
  lua_pushboolean(s, spider_spawn_kill(id, sig));
  return 1;
}

typedef struct {
  int id;
  int tab_id;
  pending_fn_t *fn;
  guint timeout;
} eval_t;

static GHashTable *g_evals = NULL;
static int g_eval_serial = 0;

static void eval_finish(eval_t *e, int ok, const char *json, const char *error) {
  g_hash_table_steal(g_evals, GINT_TO_POINTER(e->id));
  if (e->timeout) {
    g_source_remove(e->timeout);
  }
  if (pending_push(e->fn)) {
    int nargs = 1;
    if (ok) {
      char err[128];
      if (!spider_json_push(L, json, strlen(json), err, sizeof(err))) {
        lua_pushnil(L);
        lua_pushfstring(L, "bad result: %s", err);
        nargs = 2;
      }
    } else {
      lua_pushnil(L);
      lua_pushstring(L, error ? error : "error");
      nargs = 2;
    }
    spider_lua_pcall(nargs, 0, "eval callback");
  }
  pending_free(e->fn);
  g_free(e);
}

static gboolean eval_timeout(gpointer data) {
  eval_t *e = data;
  e->timeout = 0;
  eval_finish(e, 0, NULL, "timeout");
  return G_SOURCE_REMOVE;
}

static int tab_eval(lua_State *s) {
  spider_client_t *c = spider_lua_check_tab(s, 1);
  const char *code = luaL_checkstring(s, 2);
  luaL_checktype(s, 3, LUA_TFUNCTION);
  lua_Integer ms = 10000;
  if (lua_type(s, 4) == LUA_TTABLE) {
    lua_getfield(s, 4, "timeout");
    if (lua_isinteger(s, -1)) {
      ms = lua_tointeger(s, -1);
    }
    lua_pop(s, 1);
  }
  if (!c->browser) {
    lua_pushvalue(s, 3);
    lua_pushnil(s);
    lua_pushstring(s, "tab has no page yet");
    lua_call(s, 2, 0);
    return 0;
  }
  eval_t *e = g_new0(eval_t, 1);
  e->id = ++g_eval_serial;
  e->tab_id = c->id;
  e->fn = pending_new(s, 3);
  if (!g_evals) {
    g_evals = g_hash_table_new(g_direct_hash, g_direct_equal);
  }
  g_hash_table_insert(g_evals, GINT_TO_POINTER(e->id), e);
  e->timeout = g_timeout_add((guint)(ms > 0 ? ms : 10000), eval_timeout, e);
  char *literal = spider_json_string(code);
  char *js = g_strdup_printf(
      "(async()=>{const id=%d;try{const v=await (0,eval)(%s);"
      "let s;try{s=JSON.stringify(v===undefined?null:v);}catch(x){throw new Error("
      "'result is not JSON-serializable: '+x.message);}"
      "console.log('spider:eval\\t'+id+'\\t1\\t'+(s===undefined?'null':s));}"
      "catch(e){console.log('spider:eval\\t'+id+'\\t0\\t'+JSON.stringify(String(e&&e.message||e)));}"
      "})();",
      e->id, literal);
  spider_exec_js(c->browser, js);
  g_free(js);
  g_free(literal);
  return 0;
}

int spider_lua_eval_message(spider_client_t *client, const char *message) {
  (void)client;
  if (!g_str_has_prefix(message, "spider:eval\t")) {
    return 0;
  }
  const char *rest = message + strlen("spider:eval\t");
  int id = atoi(rest);
  const char *t1 = strchr(rest, '\t');
  eval_t *e = g_evals ? g_hash_table_lookup(g_evals, GINT_TO_POINTER(id)) : NULL;
  if (!e || !t1 || !t1[1] || t1[2] != '\t') {
    return 1;
  }
  int ok = t1[1] == '1';
  const char *payload = t1 + 3;
  if (ok) {
    eval_finish(e, 1, payload, NULL);
  } else {
    char *msg = NULL;
    if (L) {
      char err[64];
      if (spider_json_push(L, payload, strlen(payload), err, sizeof(err))) {
        msg = g_strdup(lua_tostring(L, -1));
        lua_pop(L, 1);
      }
    }
    eval_finish(e, 0, NULL, msg ? msg : payload);
    g_free(msg);
  }
  return 1;
}

void spider_lua_tab_closed(spider_client_t *client) {
  if (!g_evals || !client) {
    return;
  }
  GList *ids = g_hash_table_get_keys(g_evals);
  for (GList *l = ids; l; l = l->next) {
    eval_t *e = g_hash_table_lookup(g_evals, l->data);
    if (e && e->tab_id == client->id) {
      eval_finish(e, 0, NULL, "tab closed");
    }
  }
  g_list_free(ids);
}

static int tab_back(lua_State *s) {
  spider_history(spider_lua_check_tab(s, 1), 0);
  return 0;
}

static int tab_forward(lua_State *s) {
  spider_history(spider_lua_check_tab(s, 1), 1);
  return 0;
}

static int tab_reload(lua_State *s) {
  spider_client_t *c = spider_lua_check_tab(s, 1);
  if (lua_toboolean(s, 2)) {
    spider_reload_bypass(c);
  } else {
    spider_reload(c);
  }
  return 0;
}

static int tab_zoom(lua_State *s) {
  spider_zoom_factor(spider_lua_check_tab(s, 1), luaL_checknumber(s, 2));
  return 0;
}

static int tab_pinned(lua_State *s) {
  lua_pushboolean(s, spider_lua_check_tab(s, 1)->pinned);
  return 1;
}

static int l_json_encode(lua_State *s) {
  luaL_checkany(s, 1);
  char err[160];
  char *text = spider_json_encode(s, 1, err, sizeof(err));
  if (!text) {
    return luaL_error(s, "json.encode: %s", err);
  }
  lua_pushstring(s, text);
  g_free(text);
  return 1;
}

static int l_json_decode(lua_State *s) {
  size_t len = 0;
  const char *text = luaL_checklstring(s, 1, &len);
  char err[160];
  if (!spider_json_push(s, text, len, err, sizeof(err))) {
    lua_pushnil(s);
    lua_pushstring(s, err);
    return 2;
  }
  return 1;
}

static int l_setting(lua_State *s) {
  const char *name = luaL_checkstring(s, 1);
  luaL_checktype(s, 2, LUA_TTABLE);
  const char *type = spider_lua_opt_string(s, 2, "type");
  const char *help = spider_lua_opt_string(s, 2, "help");
  int per_host = spider_lua_opt_bool(s, 2, "per_host");
  char defbuf[64];
  lua_getfield(s, 2, "default");
  const char *def = scalar_string(s, -1, defbuf, sizeof(defbuf));
  char *def_copy = def ? g_strdup(def) : NULL;
  lua_pop(s, 1);
  GString *choices = NULL;
  lua_getfield(s, 2, "choices");
  if (lua_type(s, -1) == LUA_TTABLE) {
    choices = g_string_new("");
    lua_Integer n = (lua_Integer)luaL_len(s, -1);
    for (lua_Integer i = 1; i <= n; i++) {
      lua_rawgeti(s, -1, i);
      char buf[64];
      const char *v = scalar_string(s, -1, buf, sizeof(buf));
      if (v) {
        g_string_append_printf(choices, "%s%s", choices->len ? "|" : "", v);
      }
      lua_pop(s, 1);
    }
  }
  lua_pop(s, 1);
  lua_getfield(s, 2, "min");
  lua_getfield(s, 2, "max");
  if (!choices && (lua_isnumber(s, -1) || lua_isnumber(s, -2))) {
    char lo[64];
    char hi[64];
    g_ascii_formatd(lo, sizeof(lo), "%.17g", lua_isnumber(s, -2) ? lua_tonumber(s, -2) : -1e300);
    g_ascii_formatd(hi, sizeof(hi), "%.17g", lua_isnumber(s, -1) ? lua_tonumber(s, -1) : 1e300);
    choices = g_string_new("");
    g_string_printf(choices, "%s|%s", lo, hi);
  }
  lua_pop(s, 2);
  int ok = spider_setting_define(name, type ? type : "string", def_copy,
                                 choices ? choices->str : NULL,
                                 per_host ? SPIDER_SETTING_PER_HOST : 0, help);
  g_free(def_copy);
  if (choices) {
    g_string_free(choices, TRUE);
  }
  if (!ok) {
    return luaL_error(s, "%s", spider_settings_error());
  }
  spider_plugins_track(spider_lua_owner(s), SPIDER_OWNED_SETTING, name, 0);
  return 0;
}

typedef enum { LP_NONE, LP_PICK, LP_PROMPT, LP_CONFIRM } lua_prompt_kind_t;

static struct {
  lua_prompt_kind_t kind;
  pending_fn_t *fn;
  int items_ref;
  GPtrArray *labels;
} g_prompt;

static void prompt_clear(void) {
  if (g_prompt.items_ref && L) {
    spider_lua_unref(g_prompt.items_ref);
  }
  g_prompt.items_ref = 0;
  if (g_prompt.labels) {
    g_ptr_array_free(g_prompt.labels, TRUE);
    g_prompt.labels = NULL;
  }
  pending_free(g_prompt.fn);
  g_prompt.fn = NULL;
  g_prompt.kind = LP_NONE;
}

static void prompt_deliver(const char *text, int pick_index, int yes) {
  lua_prompt_kind_t kind = g_prompt.kind;
  pending_fn_t *fn = g_prompt.fn;
  int items = g_prompt.items_ref;
  g_prompt.fn = NULL;
  g_prompt.items_ref = 0;
  g_prompt.kind = LP_NONE;
  if (g_prompt.labels) {
    g_ptr_array_free(g_prompt.labels, TRUE);
    g_prompt.labels = NULL;
  }
  if (fn && pending_push(fn)) {
    int nargs = 1;
    if (kind == LP_CONFIRM) {
      lua_pushboolean(L, yes);
    } else if (kind == LP_PICK) {
      if (pick_index > 0 && items) {
        lua_rawgeti(L, LUA_REGISTRYINDEX, items);
        lua_rawgeti(L, -1, pick_index);
        lua_remove(L, -2);
        if (lua_type(L, -1) == LUA_TTABLE) {
          lua_getfield(L, -1, "value");
          if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
          } else {
            lua_remove(L, -2);
          }
        }
        lua_pushinteger(L, pick_index);
        nargs = 2;
      } else {
        lua_pushnil(L);
      }
    } else if (text) {
      lua_pushstring(L, text);
    } else {
      lua_pushnil(L);
    }
    spider_lua_pcall(nargs, 0, kind == LP_PICK ? "pick callback" : "prompt callback");
  }
  if (items && L) {
    spider_lua_unref(items);
  }
  pending_free(fn);
}

static void prompt_cancel_open(void) {
  if (g_prompt.kind != LP_NONE) {
    prompt_deliver(NULL, 0, 0);
  }
}

static int l_pick(lua_State *s) {
  luaL_checktype(s, 1, LUA_TTABLE);
  luaL_checktype(s, 2, LUA_TFUNCTION);
  prompt_cancel_open();
  GPtrArray *labels = g_ptr_array_new_with_free_func(g_free);
  lua_Integer n = (lua_Integer)luaL_len(s, 1);
  for (lua_Integer i = 1; i <= n; i++) {
    lua_rawgeti(s, 1, i);
    const char *label = NULL;
    char buf[64];
    if (lua_type(s, -1) == LUA_TTABLE) {
      lua_getfield(s, -1, "label");
      label = scalar_string(s, -1, buf, sizeof(buf));
      if (!label) {
        lua_pop(s, 1);
        lua_getfield(s, -1, "value");
        label = scalar_string(s, -1, buf, sizeof(buf));
      }
      g_ptr_array_add(labels, g_strdup(label ? label : "?"));
      lua_pop(s, 2);
    } else {
      label = scalar_string(s, -1, buf, sizeof(buf));
      g_ptr_array_add(labels, g_strdup(label ? label : "?"));
      lua_pop(s, 1);
    }
  }
  g_prompt.kind = LP_PICK;
  g_prompt.labels = labels;
  g_prompt.fn = pending_new(s, 2);
  lua_pushvalue(s, 1);
  g_prompt.items_ref = luaL_ref(s, LUA_REGISTRYINDEX);
  const char *title = spider_lua_opt_string(s, 3, "title");
  spider_ui_show_prompt_labeled(SPIDER_PROMPT_PICK, title ? title : "pick");
  spider_prompt_changed();
  return 0;
}

static int l_prompt(lua_State *s) {
  const char *text = luaL_checkstring(s, 1);
  luaL_checktype(s, 2, LUA_TFUNCTION);
  prompt_cancel_open();
  g_prompt.kind = LP_PROMPT;
  g_prompt.fn = pending_new(s, 2);
  spider_ui_show_prompt_labeled(SPIDER_PROMPT_LUA, text);
  const char *def = spider_lua_opt_string(s, 3, "default");
  if (def) {
    spider_ui_set_entry(def);
  }
  return 0;
}

static int l_confirm(lua_State *s) {
  const char *text = luaL_checkstring(s, 1);
  luaL_checktype(s, 2, LUA_TFUNCTION);
  prompt_cancel_open();
  g_prompt.kind = LP_CONFIRM;
  g_prompt.fn = pending_new(s, 2);
  char *shown = g_strdup_printf("%s y/n", text);
  spider_ui_confirm("lua", shown);
  g_free(shown);
  return 0;
}

int spider_lua_pick_count(void) {
  return g_prompt.kind == LP_PICK && g_prompt.labels ? (int)g_prompt.labels->len : 0;
}

const char *spider_lua_pick_label(int index) {
  if (index < 0 || index >= spider_lua_pick_count()) {
    return "";
  }
  return g_ptr_array_index(g_prompt.labels, (guint)index);
}

void spider_lua_prompt_finish(spider_prompt_t prompt, const char *value) {
  if (prompt == SPIDER_PROMPT_PICK && g_prompt.kind == LP_PICK) {
    int index = value ? atoi(value) : 0;
    prompt_deliver(value ? "" : NULL, index > 0 && index <= spider_lua_pick_count() ? index : 0,
                   0);
  } else if (prompt == SPIDER_PROMPT_LUA && g_prompt.kind == LP_PROMPT) {
    prompt_deliver(value, 0, 0);
  }
}

void spider_lua_confirm_finish(int yes) {
  if (g_prompt.kind == LP_CONFIRM) {
    prompt_deliver("", 0, yes);
  }
}

#define COMPLETIONS_KEY "spider.completions"

static int l_completion(lua_State *s) {
  const char *command = luaL_checkstring(s, 1);
  lua_getfield(s, LUA_REGISTRYINDEX, COMPLETIONS_KEY);
  if (lua_isnoneornil(s, 2)) {
    lua_pushnil(s);
  } else {
    spider_lua_unref(spider_lua_ref_fn(s, 2));
    lua_pushvalue(s, 2);
  }
  lua_setfield(s, -2, command);
  lua_pop(s, 1);
  return 0;
}

int spider_lua_has_completion(const char *command) {
  if (!L || !command) {
    return 0;
  }
  int top = lua_gettop(L);
  int has = 0;
  if (lua_getfield(L, LUA_REGISTRYINDEX, COMPLETIONS_KEY) == LUA_TTABLE) {
    has = lua_getfield(L, -1, command) == LUA_TFUNCTION;
  }
  lua_settop(L, top);
  return has;
}

void spider_lua_complete(const char *command, const char *text, spider_match_add_fn add,
                         void *data) {
  if (!L || spider_lua_depth() > 0) {
    return;
  }
  int top = lua_gettop(L);
  lua_getfield(L, LUA_REGISTRYINDEX, COMPLETIONS_KEY);
  if (lua_getfield(L, -1, command) != LUA_TFUNCTION) {
    lua_settop(L, top);
    return;
  }
  lua_pushstring(L, text ? text : "");
  if (spider_lua_pcall(1, 1, "completion") && lua_type(L, -1) == LUA_TTABLE) {
    lua_Integer n = (lua_Integer)luaL_len(L, -1);
    for (lua_Integer i = 1; i <= n; i++) {
      lua_rawgeti(L, -1, i);
      char vbuf[64];
      char lbuf[64];
      if (lua_type(L, -1) == LUA_TTABLE) {
        lua_getfield(L, -1, "value");
        lua_getfield(L, -2, "label");
        const char *value = scalar_string(L, -2, vbuf, sizeof(vbuf));
        const char *label = scalar_string(L, -1, lbuf, sizeof(lbuf));
        if (value) {
          add(value, label ? label : value, data);
        }
        lua_pop(L, 2);
      } else {
        const char *value = scalar_string(L, -1, vbuf, sizeof(vbuf));
        if (value) {
          add(value, value, data);
        }
      }
      lua_pop(L, 1);
    }
  }
  lua_settop(L, top);
}

#ifdef _WIN32
static NOTIFYICONDATAW g_tray;
static int g_tray_added = 0;
static guint g_tray_timeout = 0;

static void tray_remove(void) {
  if (g_tray_timeout) {
    g_source_remove(g_tray_timeout);
    g_tray_timeout = 0;
  }
  if (g_tray_added) {
    Shell_NotifyIconW(NIM_DELETE, &g_tray);
    if (g_tray.hIcon) {
      DestroyIcon(g_tray.hIcon);
    }
    memset(&g_tray, 0, sizeof(g_tray));
    g_tray_added = 0;
  }
}

static gboolean tray_expired(gpointer data) {
  (void)data;
  g_tray_timeout = 0;
  tray_remove();
  return G_SOURCE_REMOVE;
}

static void copy_wide(wchar_t *dest, size_t cap, const char *text) {
  wchar_t *wide = (wchar_t *)g_utf8_to_utf16(text ? text : "", -1, NULL, NULL, NULL);
  dest[0] = 0;
  if (wide) {
    wcsncpy(dest, wide, cap - 1);
    dest[cap - 1] = 0;
  }
  g_free(wide);
}

static int windows_notify(const char *title, const char *body) {
  HWND window = (HWND)spider_ui_native_window();
  if (!window) {
    return 0;
  }
  if (!g_tray_added) {
    memset(&g_tray, 0, sizeof(g_tray));
    g_tray.cbSize = sizeof(g_tray);
    g_tray.hWnd = window;
    g_tray.uID = 1;
    g_tray.uFlags = NIF_ICON | NIF_TIP;
    char exe_dir[4096];
    spider_exe_dir(exe_dir, sizeof(exe_dir));
    char *icon = g_build_filename(exe_dir, "spider.ico", NULL);
    wchar_t *wide_icon = (wchar_t *)g_utf8_to_utf16(icon, -1, NULL, NULL, NULL);
    g_tray.hIcon = wide_icon ? (HICON)LoadImageW(NULL, wide_icon, IMAGE_ICON, 0, 0,
                                                  LR_LOADFROMFILE | LR_DEFAULTSIZE)
                             : NULL;
    if (!g_tray.hIcon) {
      g_tray.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    }
    g_free(wide_icon);
    g_free(icon);
    copy_wide(g_tray.szTip, G_N_ELEMENTS(g_tray.szTip), "spider");
    if (!Shell_NotifyIconW(NIM_ADD, &g_tray)) {
      return 0;
    }
    g_tray_added = 1;
  }
  g_tray.uFlags = NIF_INFO;
  g_tray.dwInfoFlags = NIIF_INFO;
  copy_wide(g_tray.szInfoTitle, G_N_ELEMENTS(g_tray.szInfoTitle), title);
  copy_wide(g_tray.szInfo, G_N_ELEMENTS(g_tray.szInfo), body && body[0] ? body : " ");
  int ok = Shell_NotifyIconW(NIM_MODIFY, &g_tray) != 0;
  if (g_tray_timeout) {
    g_source_remove(g_tray_timeout);
  }
  g_tray_timeout = g_timeout_add_seconds(20, tray_expired, NULL);
  return ok;
}
#endif

static GDBusConnection *g_bus = NULL;

static int l_notify(lua_State *s) {
  const char *title = luaL_checkstring(s, 1);
  const char *body = luaL_optstring(s, 2, "");
#ifdef _WIN32
  if (!windows_notify(title, body)) {
    spider_ui_flash(title);
  }
  return 0;
#endif
  if (!g_bus) {
    g_bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
  }
  if (!g_bus) {
    spider_ui_flash(title);
    return 0;
  }
  GVariantBuilder actions;
  g_variant_builder_init(&actions, G_VARIANT_TYPE("as"));
  GVariantBuilder hints;
  g_variant_builder_init(&hints, G_VARIANT_TYPE("a{sv}"));
  g_dbus_connection_call(g_bus, "org.freedesktop.Notifications",
                         "/org/freedesktop/Notifications", "org.freedesktop.Notifications",
                         "Notify",
                         g_variant_new("(susssasa{sv}i)", "spider", 0u, "spider", title, body,
                                       &actions, &hints, -1),
                         NULL, G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL, NULL);
  return 0;
}

static char *plugin_data_dir(const char *name) {
  char *dir = g_build_filename(g_get_user_data_dir(), "spider", "plugins", name, NULL);
  g_mkdir_with_parents(dir, 0700);
  return dir;
}

static const char *default_plugin_name(lua_State *s, int idx) {
  const char *name = luaL_optstring(s, idx, spider_lua_owner(s));
  if (!name || !name[0]) {
    name = "init";
  }
  if (strchr(name, '/') || strcmp(name, "..") == 0 || strcmp(name, ".") == 0) {
    luaL_error(s, "bad plugin name: %s", name);
  }
  return name;
}

static int l_data_dir(lua_State *s) {
  char *dir = plugin_data_dir(default_plugin_name(s, 1));
  lua_pushstring(s, dir);
  g_free(dir);
  return 1;
}

#define STORAGE_KEY "spider.storage"

static void storage_save_one(const char *name, int idx) {
  char err[160];
  char *text = spider_json_encode(L, idx, err, sizeof(err));
  if (!text) {
    spider_message(SPIDER_MSG_ERROR, "storage %s: %s", name, err);
    return;
  }
  char *dir = plugin_data_dir(name);
  char *path = g_strdup_printf("%s/storage.json", dir);
  GError *error = NULL;
  if (!g_file_set_contents(path, text, -1, &error)) {
    spider_message(SPIDER_MSG_ERROR, "storage %s: %s", name, error ? error->message : "write");
    g_clear_error(&error);
  }
  g_free(path);
  g_free(dir);
  g_free(text);
}

void spider_lua_storage_save_all(void) {
  if (!L) {
    return;
  }
  int top = lua_gettop(L);
  if (lua_getfield(L, LUA_REGISTRYINDEX, STORAGE_KEY) == LUA_TTABLE) {
    lua_pushnil(L);
    while (lua_next(L, -2)) {
      if (lua_type(L, -2) == LUA_TSTRING) {
        storage_save_one(lua_tostring(L, -2), -1);
      }
      lua_pop(L, 1);
    }
  }
  lua_settop(L, top);
}

static int l_storage(lua_State *s) {
  const char *name = default_plugin_name(s, 1);
  lua_getfield(s, LUA_REGISTRYINDEX, STORAGE_KEY);
  if (lua_getfield(s, -1, name) == LUA_TTABLE) {
    return 1;
  }
  lua_pop(s, 1);
  char *dir = plugin_data_dir(name);
  char *path = g_strdup_printf("%s/storage.json", dir);
  char *text = NULL;
  gsize len = 0;
  int loaded = 0;
  if (g_file_get_contents(path, &text, &len, NULL)) {
    char err[160] = "";
    if (spider_json_push(s, text, len, err, sizeof(err))) {
      if (lua_type(s, -1) == LUA_TTABLE) {
        loaded = 1;
      } else {
        lua_pop(s, 1);
        snprintf(err, sizeof(err), "not a JSON object");
      }
    }
    if (!loaded) {
      spider_message(SPIDER_MSG_WARNING, "storage %s: %s (starting empty)", name, err);
    }
  }
  if (!loaded) {
    lua_newtable(s);
  }
  g_free(text);
  g_free(path);
  g_free(dir);
  lua_pushvalue(s, -1);
  lua_setfield(s, -3, name);
  return 1;
}

static int l_storage_save(lua_State *s) {
  (void)s;
  spider_lua_storage_save_all();
  return 0;
}

static int l_prompt_set(lua_State *s) {
  const char *text = luaL_checkstring(s, 1);
  if (spider_ui()->mode != SPIDER_MODE_COMMAND) {
    lua_pushboolean(s, 0);
    return 1;
  }
  spider_ui_set_entry(text);
  spider_prompt_changed();
  lua_pushboolean(s, 1);
  return 1;
}

typedef struct {
  char *name;
  pending_fn_t *fn;
  char **events;
  guint timer;
  char *text;
  uint32_t fg;
  uint32_t bg;
  int has_fg;
  int has_bg;
  int dirty;
} lua_segment_t;

static GHashTable *g_segments = NULL;
static guint g_refresh_idle = 0;

static void segment_free(gpointer data) {
  lua_segment_t *seg = data;
  if (seg->timer) {
    g_source_remove(seg->timer);
  }
  pending_free(seg->fn);
  g_strfreev(seg->events);
  g_free(seg->name);
  g_free(seg->text);
  g_free(seg);
}

static gboolean refresh_idle(gpointer data) {
  (void)data;
  g_refresh_idle = 0;
  spider_ui_refresh();
  return G_SOURCE_REMOVE;
}

static void schedule_refresh(void) {
  if (!g_refresh_idle) {
    g_refresh_idle = g_idle_add(refresh_idle, NULL);
  }
}

static gboolean segment_tick(gpointer data) {
  lua_segment_t *seg = data;
  seg->dirty = 1;
  schedule_refresh();
  return G_SOURCE_CONTINUE;
}

void spider_lua_segments_event(const char *event) {
  if (!g_segments || !event) {
    return;
  }
  int any = 0;
  GHashTableIter iter;
  gpointer key;
  gpointer value;
  g_hash_table_iter_init(&iter, g_segments);
  while (g_hash_table_iter_next(&iter, &key, &value)) {
    lua_segment_t *seg = value;
    for (int i = 0; seg->events && seg->events[i]; i++) {
      if (strcmp(seg->events[i], event) == 0) {
        seg->dirty = 1;
        any = 1;
      }
    }
  }
  if (any) {
    schedule_refresh();
  }
}

static int read_color_field(lua_State *s, int idx, const char *key, uint32_t *out) {
  const char *text = spider_lua_opt_string(s, idx, key);
  return text && spider_parse_color(text, out);
}

int spider_lua_segment(const char *name, spider_client_t *tab, char **text, uint32_t *fg,
                       int *has_fg, uint32_t *bg, int *has_bg) {
  lua_segment_t *seg = g_segments ? g_hash_table_lookup(g_segments, name) : NULL;
  if (!seg) {
    return 0;
  }
  if (seg->dirty && L && spider_lua_depth() == 0 && pending_push(seg->fn)) {
    seg->dirty = 0;
    spider_lua_push_tab(L, tab);
    if (spider_lua_pcall(1, 1, "segment")) {
      g_free(seg->text);
      seg->text = NULL;
      seg->has_fg = seg->has_bg = 0;
      if (lua_type(L, -1) == LUA_TTABLE) {
        const char *t = spider_lua_opt_string(L, -1, "text");
        seg->text = g_strdup(t ? t : "");
        seg->has_fg = read_color_field(L, -1, "fg", &seg->fg);
        seg->has_bg = read_color_field(L, -1, "bg", &seg->bg);
      } else if (lua_type(L, -1) == LUA_TSTRING || lua_type(L, -1) == LUA_TNUMBER) {
        seg->text = g_strdup(lua_tostring(L, -1));
      } else {
        seg->text = g_strdup("");
      }
      lua_pop(L, 1);
    } else {
      g_free(seg->text);
      seg->text = g_strdup("!");
    }
  }
  *text = g_strdup(seg->text ? seg->text : "");
  *fg = seg->fg;
  *has_fg = seg->has_fg;
  *bg = seg->bg;
  *has_bg = seg->has_bg;
  return 1;
}

static int l_segment(lua_State *s) {
  const char *name = luaL_checkstring(s, 1);
  if (!g_segments) {
    g_segments = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, segment_free);
  }
  if (lua_isnoneornil(s, 2)) {
    g_hash_table_remove(g_segments, name);
    schedule_refresh();
    return 0;
  }
  luaL_checktype(s, 2, LUA_TFUNCTION);
  lua_segment_t *seg = g_new0(lua_segment_t, 1);
  seg->name = g_strdup(name);
  seg->fn = pending_new(s, 2);
  seg->dirty = 1;
  GPtrArray *events = g_ptr_array_new();
  if (lua_type(s, 3) == LUA_TTABLE && lua_getfield(s, 3, "events") == LUA_TTABLE) {
    lua_Integer n = (lua_Integer)luaL_len(s, -1);
    for (lua_Integer i = 1; i <= n; i++) {
      lua_rawgeti(s, -1, i);
      if (lua_type(s, -1) == LUA_TSTRING) {
        g_ptr_array_add(events, g_strdup(lua_tostring(s, -1)));
      }
      lua_pop(s, 1);
    }
  } else {
    const char *defaults[] = {"load_finished", "url_changed", "title_changed", "tab_selected",
                              "mode_changed", "tab_created", "tab_closed"};
    for (size_t i = 0; i < G_N_ELEMENTS(defaults); i++) {
      g_ptr_array_add(events, g_strdup(defaults[i]));
    }
  }
  if (lua_type(s, 3) == LUA_TTABLE) {
    lua_settop(s, 3);
  }
  g_ptr_array_add(events, NULL);
  seg->events = (char **)g_ptr_array_free(events, FALSE);
  if (lua_type(s, 3) == LUA_TTABLE) {
    lua_getfield(s, 3, "refresh_ms");
    if (lua_isinteger(s, -1) && lua_tointeger(s, -1) > 0) {
      lua_Integer ms = lua_tointeger(s, -1);
      seg->timer = g_timeout_add((guint)(ms < 100 ? 100 : ms), segment_tick, seg);
    }
    lua_pop(s, 1);
  }
  g_hash_table_replace(g_segments, seg->name, seg);
  schedule_refresh();
  return 0;
}

static struct {
  int id;
  int open;
  pending_fn_t *on_select;
  pending_fn_t *on_key;
  pending_fn_t *on_close;
  int lines_ref;
  GPtrArray *lines;
  int selected;
  char *owner;
} g_panel;

static int g_panel_serial = 0;

static void panel_render(void) {
  GString *text = g_string_new("");
  for (guint i = 0; g_panel.lines && i < g_panel.lines->len; i++) {
    g_string_append_printf(text, "%s%s\n", (int)i == g_panel.selected ? "> " : "  ",
                           (char *)g_ptr_array_index(g_panel.lines, i));
  }
  if (!g_panel.lines || g_panel.lines->len == 0) {
    g_string_append(text, "  (empty)\n");
  }
  spider_ui_set_panel(text->str);
  spider_ui_reveal_panel_line(g_panel.selected);
  g_string_free(text, TRUE);
}

static void panel_load_lines(lua_State *s, int idx) {
  GPtrArray *lines = g_ptr_array_new_with_free_func(g_free);
  int top = lua_gettop(s);
  if (idx == 0 && g_panel.lines_ref) {
    lua_rawgeti(s, LUA_REGISTRYINDEX, g_panel.lines_ref);
    if (spider_lua_pcall(0, 1, "panel lines")) {
      idx = lua_gettop(s);
    }
  }
  if (idx && lua_type(s, idx) == LUA_TTABLE) {
    lua_Integer n = (lua_Integer)luaL_len(s, idx);
    for (lua_Integer i = 1; i <= n; i++) {
      lua_rawgeti(s, idx, i);
      const char *line = luaL_tolstring(s, -1, NULL);
      g_ptr_array_add(lines, g_strdup(line));
      lua_pop(s, 2);
    }
  }
  lua_settop(s, top);
  if (g_panel.lines) {
    g_ptr_array_free(g_panel.lines, TRUE);
  }
  g_panel.lines = lines;
  if (g_panel.selected >= (int)lines->len) {
    g_panel.selected = lines->len ? (int)lines->len - 1 : 0;
  }
}

static void panel_free_state(void) {
  pending_free(g_panel.on_select);
  pending_free(g_panel.on_key);
  pending_free(g_panel.on_close);
  if (g_panel.lines_ref && L) {
    spider_lua_unref(g_panel.lines_ref);
  }
  if (g_panel.lines) {
    g_ptr_array_free(g_panel.lines, TRUE);
  }
  g_free(g_panel.owner);
  int id = g_panel.id;
  memset(&g_panel, 0, sizeof(g_panel));
  g_panel.id = id;
}

void spider_lua_panel_closed(void) {
  if (!g_panel.open) {
    return;
  }
  g_panel.open = 0;
  pending_fn_t *on_close = g_panel.on_close;
  g_panel.on_close = NULL;
  if (on_close && pending_push(on_close)) {
    spider_lua_pcall(0, 0, "panel on_close");
  }
  pending_free(on_close);
  panel_free_state();
}

static pending_fn_t *opt_fn(lua_State *s, int idx, const char *key) {
  pending_fn_t *p = NULL;
  lua_getfield(s, idx, key);
  if (lua_type(s, -1) == LUA_TFUNCTION) {
    p = pending_new(s, -1);
  }
  lua_pop(s, 1);
  return p;
}

static int panel_handle_check(lua_State *s) {
  luaL_checktype(s, 1, LUA_TTABLE);
  lua_getfield(s, 1, "id");
  int id = (int)lua_tointeger(s, -1);
  lua_pop(s, 1);
  return g_panel.open && id == g_panel.id;
}

static int panel_update(lua_State *s) {
  if (!panel_handle_check(s)) {
    return 0;
  }
  panel_load_lines(s, lua_type(s, 2) == LUA_TTABLE ? 2 : 0);
  panel_render();
  return 0;
}

static int panel_close(lua_State *s) {
  if (panel_handle_check(s)) {
    spider_ui_set_mode(SPIDER_MODE_NORMAL);
  }
  return 0;
}

static int panel_selected(lua_State *s) {
  if (!panel_handle_check(s) || !g_panel.lines || g_panel.lines->len == 0) {
    lua_pushnil(s);
    return 1;
  }
  lua_pushinteger(s, g_panel.selected + 1);
  lua_pushstring(s, g_ptr_array_index(g_panel.lines, (guint)g_panel.selected));
  return 2;
}

static int panel_is_open(lua_State *s) {
  lua_pushboolean(s, panel_handle_check(s));
  return 1;
}

static int l_panel(lua_State *s) {
  luaL_checktype(s, 1, LUA_TTABLE);
  if (g_panel.open) {
    spider_ui_set_mode(SPIDER_MODE_NORMAL);
  }
  panel_free_state();
  g_panel.id = ++g_panel_serial;
  g_panel.owner = g_strdup(spider_lua_owner(s));
  g_panel.on_select = opt_fn(s, 1, "on_select");
  g_panel.on_key = opt_fn(s, 1, "on_key");
  g_panel.on_close = opt_fn(s, 1, "on_close");
  lua_getfield(s, 1, "lines");
  if (lua_type(s, -1) == LUA_TFUNCTION) {
    g_panel.lines_ref = spider_lua_ref_fn(s, -1);
    lua_pop(s, 1);
    panel_load_lines(s, 0);
  } else {
    panel_load_lines(s, lua_gettop(s));
    lua_pop(s, 1);
  }
  const char *title = spider_lua_opt_string(s, 1, "title");
  spider_ui_set_overlay_label(title ? title : "panel");
  spider_ui_set_mode(SPIDER_MODE_LUA_PANEL);
  g_panel.open = 1;
  panel_render();
  lua_createtable(s, 0, 5);
  lua_pushinteger(s, g_panel.id);
  lua_setfield(s, -2, "id");
  lua_pushcfunction(s, panel_update);
  lua_setfield(s, -2, "update");
  lua_pushcfunction(s, panel_close);
  lua_setfield(s, -2, "close");
  lua_pushcfunction(s, panel_selected);
  lua_setfield(s, -2, "selected");
  lua_pushcfunction(s, panel_is_open);
  lua_setfield(s, -2, "is_open");
  return 1;
}

void spider_lua_panel_key(spider_client_t *client, const char *token) {
  (void)client;
  int n = g_panel.lines ? (int)g_panel.lines->len : 0;
  if (strcmp(token, "escape") == 0) {
    spider_ui_set_mode(SPIDER_MODE_NORMAL);
    return;
  }
  if (strcmp(token, "j") == 0 || strcmp(token, "down") == 0) {
    if (n) {
      g_panel.selected = (g_panel.selected + 1) % n;
      panel_render();
    }
    return;
  }
  if (strcmp(token, "k") == 0 || strcmp(token, "up") == 0) {
    if (n) {
      g_panel.selected = (g_panel.selected + n - 1) % n;
      panel_render();
    }
    return;
  }
  int id = g_panel.id;
  if (strcmp(token, "return") == 0) {
    if (n && g_panel.on_select && pending_push(g_panel.on_select)) {
      lua_pushinteger(L, g_panel.selected + 1);
      lua_pushstring(L, g_ptr_array_index(g_panel.lines, (guint)g_panel.selected));
      spider_lua_pcall(2, 0, "panel on_select");
    }
    return;
  }
  if (g_panel.on_key && pending_push(g_panel.on_key)) {
    lua_pushstring(L, token);
    lua_pushinteger(L, n ? g_panel.selected + 1 : 0);
    if (spider_lua_pcall(2, 1, "panel on_key")) {
      lua_pop(L, 1);
    }
  }
  (void)id;
}

typedef struct {
  pending_fn_t *on_enter;
  pending_fn_t *on_leave;
  char *owner;
} mode_hooks_t;

static GHashTable *g_mode_hooks = NULL;

static void mode_hooks_free(gpointer data) {
  mode_hooks_t *h = data;
  pending_free(h->on_enter);
  pending_free(h->on_leave);
  g_free(h->owner);
  g_free(h);
}

static int l_mode_define(lua_State *s) {
  const char *name = luaL_checkstring(s, 1);
  int has_opts = lua_type(s, 2) == LUA_TTABLE;
  const char *label = has_opts ? spider_lua_opt_string(s, 2, "label") : NULL;
  int passthrough = has_opts && spider_lua_opt_bool(s, 2, "passthrough");
  for (const char *p = name; *p; p++) {
    if (!g_ascii_isalnum(*p) && *p != '-' && *p != '_') {
      return luaL_error(s, "mode names are letters, digits, - and _: %s", name);
    }
  }
  if (spider_bind_mode_define(name, label, passthrough) < 0) {
    return luaL_error(s, "%s is a built-in mode", name);
  }
  if (has_opts) {
    const char *color = spider_lua_opt_string(s, 2, "color");
    if (color) {
      char key[160];
      snprintf(key, sizeof(key), "colors.statusbar.bg.%s", name);
      if (!spider_setting_set(key, NULL, color, SPIDER_LAYER_SESSION)) {
        return luaL_error(s, "%s", spider_settings_error());
      }
    }
    if (!g_mode_hooks) {
      g_mode_hooks = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, mode_hooks_free);
    }
    mode_hooks_t *h = g_new0(mode_hooks_t, 1);
    h->on_enter = opt_fn(s, 2, "on_enter");
    h->on_leave = opt_fn(s, 2, "on_leave");
    h->owner = g_strdup(spider_lua_owner(s));
    g_hash_table_replace(g_mode_hooks, g_strdup(name), h);
  }
  return 0;
}

static int l_mode_enter(lua_State *s) {
  const char *name = luaL_checkstring(s, 1);
  char *line = g_strdup_printf("mode %s", name);
  spider_run_command(spider_tab_active(), line);
  g_free(line);
  return 0;
}

void spider_lua_mode_changed(const char *left, const char *entered) {
  if (!g_mode_hooks) {
    return;
  }
  mode_hooks_t *h = left ? g_hash_table_lookup(g_mode_hooks, left) : NULL;
  if (h && h->on_leave && pending_push(h->on_leave)) {
    spider_lua_pcall(0, 0, "mode on_leave");
  }
  h = entered ? g_hash_table_lookup(g_mode_hooks, entered) : NULL;
  if (h && h->on_enter && pending_push(h->on_enter)) {
    spider_lua_pcall(0, 0, "mode on_enter");
  }
}

static int l_rule(lua_State *s) {
  luaL_checktype(s, 1, LUA_TTABLE);
  const char *match = spider_lua_opt_string(s, 1, "match");
  const char *action = spider_lua_opt_string(s, 1, "action");
  const char *to = spider_lua_opt_string(s, 1, "to");
  const char *first_party = spider_lua_opt_string(s, 1, "first_party");
  GPtrArray *headers = g_ptr_array_new_with_free_func(g_free);
  if (lua_getfield(s, 1, "headers") == LUA_TTABLE) {
    lua_pushnil(s);
    while (lua_next(s, -2)) {
      if (lua_type(s, -2) == LUA_TSTRING) {
        if (lua_type(s, -1) == LUA_TBOOLEAN && !lua_toboolean(s, -1)) {
          g_ptr_array_add(headers, g_strdup(lua_tostring(s, -2)));
        } else {
          char buf[64];
          const char *v = scalar_string(s, -1, buf, sizeof(buf));
          g_ptr_array_add(headers, g_strdup_printf("%s=%s", lua_tostring(s, -2), v ? v : ""));
        }
      }
      lua_pop(s, 1);
    }
  }
  lua_pop(s, 1);
  GString *types = g_string_new("");
  if (lua_getfield(s, 1, "types") == LUA_TTABLE) {
    lua_Integer n = (lua_Integer)luaL_len(s, -1);
    for (lua_Integer i = 1; i <= n; i++) {
      lua_rawgeti(s, -1, i);
      if (lua_type(s, -1) == LUA_TSTRING) {
        g_string_append_printf(types, "%s%s", types->len ? "," : "", lua_tostring(s, -1));
      }
      lua_pop(s, 1);
    }
  }
  lua_pop(s, 1);
  g_ptr_array_add(headers, NULL);
  char err[200] = "";
  if (!action) {
    action = to ? "redirect" : headers->len > 1 ? "header" : "block";
  }
  int id = spider_rule_add(action, match, to, headers->len > 1 ? (char **)headers->pdata : NULL,
                           types->str, first_party, 0, NULL, err, sizeof(err));
  g_ptr_array_free(headers, TRUE);
  g_string_free(types, TRUE);
  if (!id) {
    return luaL_error(s, "rule: %s", err);
  }
  spider_plugins_track(spider_lua_owner(s), SPIDER_OWNED_RULE, NULL, id);
  lua_pushinteger(s, id);
  return 1;
}

static int l_unrule(lua_State *s) {
  lua_pushboolean(s, spider_rule_remove((int)luaL_checkinteger(s, 1)));
  return 1;
}

static int l_search_engine(lua_State *s) {
  const char *name = luaL_checkstring(s, 1);
  const char *url = luaL_optstring(s, 2, NULL);
  const char *suggest = spider_lua_opt_string(s, 3, "suggest");
  spider_search_engine_set(name, url, url ? suggest : NULL, SPIDER_LAYER_SESSION);
  if (spider_settings_page_recording()) {
    spider_settings_page_record_engine(name, url, url ? suggest : NULL);
  }
  if (url) {
    spider_plugins_track(spider_lua_owner(s), SPIDER_OWNED_ENGINE, name, 0);
  }
  return 0;
}

#define URL_SOURCES_KEY "spider.url_sources"

static int l_url_source(lua_State *s) {
  const char *name = luaL_checkstring(s, 1);
  int remove = lua_isnoneornil(s, 2);
  if (!remove) {
    luaL_checktype(s, 2, LUA_TFUNCTION);
    spider_lua_unref(spider_lua_ref_fn(s, 2));
  }
  lua_Integer priority = 0;
  if (lua_type(s, 3) == LUA_TTABLE) {
    lua_getfield(s, 3, "priority");
    priority = lua_isinteger(s, -1) ? lua_tointeger(s, -1) : 0;
    lua_pop(s, 1);
  }
  lua_getfield(s, LUA_REGISTRYINDEX, URL_SOURCES_KEY);
  int list = lua_gettop(s);
  lua_Integer n = (lua_Integer)luaL_len(s, list);
  lua_Integer slot = n + 1;
  for (lua_Integer i = 1; i <= n; i++) {
    lua_rawgeti(s, list, i);
    lua_getfield(s, -1, "name");
    int same = lua_type(s, -1) == LUA_TSTRING && strcmp(lua_tostring(s, -1), name) == 0;
    lua_pop(s, 2);
    if (same) {
      slot = i;
      break;
    }
  }
  if (remove) {
    if (slot <= n) {
      for (lua_Integer i = slot; i < n; i++) {
        lua_rawgeti(s, list, i + 1);
        lua_rawseti(s, list, i);
      }
      lua_pushnil(s);
      lua_rawseti(s, list, n);
    }
    return 0;
  }
  lua_createtable(s, 0, 3);
  lua_pushstring(s, name);
  lua_setfield(s, -2, "name");
  lua_pushvalue(s, 2);
  lua_setfield(s, -2, "fn");
  lua_pushinteger(s, priority);
  lua_setfield(s, -2, "priority");
  lua_rawseti(s, list, slot);
  return 0;
}

void spider_lua_url_sources(const char *query, spider_url_add_fn add, void *data) {
  if (!L || spider_lua_depth() > 0) {
    return;
  }
  int top = lua_gettop(L);
  lua_getfield(L, LUA_REGISTRYINDEX, URL_SOURCES_KEY);
  int list = lua_gettop(L);
  lua_Integer n = lua_type(L, list) == LUA_TTABLE ? (lua_Integer)luaL_len(L, list) : 0;
  for (lua_Integer i = 1; i <= n; i++) {
    lua_rawgeti(L, list, i);
    int entry = lua_gettop(L);
    lua_getfield(L, entry, "name");
    char *name = g_strdup(lua_tostring(L, -1));
    lua_pop(L, 1);
    lua_getfield(L, entry, "priority");
    int priority = (int)lua_tointeger(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, entry, "fn");
    lua_pushstring(L, query ? query : "");
    if (spider_lua_pcall(1, 1, "url_source") && lua_type(L, -1) == LUA_TTABLE) {
      int items = lua_gettop(L);
      lua_Integer m = (lua_Integer)luaL_len(L, items);
      for (lua_Integer k = 1; k <= m; k++) {
        lua_rawgeti(L, items, k);
        if (lua_type(L, -1) == LUA_TSTRING) {
          add(lua_tostring(L, -1), NULL, name, priority, data);
        } else if (lua_type(L, -1) == LUA_TTABLE) {
          const char *url = spider_lua_opt_string(L, -1, "url");
          const char *title = spider_lua_opt_string(L, -1, "title");
          if (url) {
            add(url, title, name, priority, data);
          }
        }
        lua_pop(L, 1);
      }
    }
    g_free(name);
    lua_settop(L, list);
  }
  lua_settop(L, top);
}

static int tab_set_color(lua_State *s) {
  spider_client_t *c = spider_lua_check_tab(s, 1);
  c->has_tab_bg = c->has_tab_fg = 0;
  if (lua_type(s, 2) == LUA_TTABLE) {
    c->has_tab_bg = read_color_field(s, 2, "bg", &c->tab_bg);
    c->has_tab_fg = read_color_field(s, 2, "fg", &c->tab_fg);
  }
  spider_ui_refresh();
  return 0;
}

enum {
  MENU_WHEN_LINK = 1 << 0,
  MENU_WHEN_IMAGE = 1 << 1,
  MENU_WHEN_VIDEO = 1 << 2,
  MENU_WHEN_AUDIO = 1 << 3,
  MENU_WHEN_SELECTION = 1 << 4,
  MENU_WHEN_EDITABLE = 1 << 5,
  MENU_WHEN_PAGE = 1 << 6
};

typedef struct {
  int id;
  char *label;
  pending_fn_t *fn;
  int when;
} lua_menu_item_t;

static GPtrArray *g_menu_items = NULL;
static int g_menu_serial = 0;

static void lua_menu_item_free(gpointer data) {
  lua_menu_item_t *m = data;
  g_free(m->label);
  pending_free(m->fn);
  g_free(m);
}

static int menu_when_from_name(const char *name) {
  static const struct {
    const char *name;
    int bit;
  } names[] = {{"link", MENU_WHEN_LINK},           {"image", MENU_WHEN_IMAGE},
               {"video", MENU_WHEN_VIDEO},         {"audio", MENU_WHEN_AUDIO},
               {"media", MENU_WHEN_IMAGE | MENU_WHEN_VIDEO | MENU_WHEN_AUDIO},
               {"selection", MENU_WHEN_SELECTION}, {"editable", MENU_WHEN_EDITABLE},
               {"page", MENU_WHEN_PAGE}};
  for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
    if (strcmp(names[i].name, name) == 0) {
      return names[i].bit;
    }
  }
  return 0;
}

static int menu_context(const spider_menu_info_t *info) {
  int mask = 0;
  if (info->link && info->link[0]) {
    mask |= MENU_WHEN_LINK;
  }
  if (info->media == SPIDER_MEDIA_IMAGE) {
    mask |= MENU_WHEN_IMAGE;
  } else if (info->media == SPIDER_MEDIA_VIDEO) {
    mask |= MENU_WHEN_VIDEO;
  } else if (info->media == SPIDER_MEDIA_AUDIO) {
    mask |= MENU_WHEN_AUDIO;
  }
  if (info->selection && info->selection[0]) {
    mask |= MENU_WHEN_SELECTION;
  }
  if (info->editable) {
    mask |= MENU_WHEN_EDITABLE;
  }
  if (!mask) {
    mask = MENU_WHEN_PAGE;
  }
  return mask;
}

static int l_menu_item(lua_State *s) {
  const char *label = luaL_checkstring(s, 1);
  luaL_checktype(s, 2, LUA_TFUNCTION);
  int when = 0;
  if (lua_type(s, 3) == LUA_TTABLE && lua_getfield(s, 3, "when") == LUA_TTABLE) {
    lua_Integer n = (lua_Integer)luaL_len(s, -1);
    for (lua_Integer i = 1; i <= n; i++) {
      lua_rawgeti(s, -1, i);
      const char *name = lua_tostring(s, -1);
      int bit = name ? menu_when_from_name(name) : 0;
      if (!bit) {
        return luaL_error(s, "menu_item: unknown context %s (link, image, video, audio, media, "
                             "selection, editable, page)",
                          name ? name : "?");
      }
      when |= bit;
      lua_pop(s, 1);
    }
  }
  if (!g_menu_items) {
    g_menu_items = g_ptr_array_new_with_free_func(lua_menu_item_free);
  }
  lua_menu_item_t *m = g_new0(lua_menu_item_t, 1);
  m->id = ++g_menu_serial;
  m->label = g_strdup(label);
  m->fn = pending_new(s, 2);
  m->when = when;
  g_ptr_array_add(g_menu_items, m);
  lua_pushinteger(s, m->id);
  return 1;
}

static int l_remove_menu_item(lua_State *s) {
  int id = (int)luaL_checkinteger(s, 1);
  for (guint i = 0; g_menu_items && i < g_menu_items->len; i++) {
    lua_menu_item_t *m = g_ptr_array_index(g_menu_items, i);
    if (m->id == id) {
      g_ptr_array_remove_index(g_menu_items, i);
      lua_pushboolean(s, 1);
      return 1;
    }
  }
  lua_pushboolean(s, 0);
  return 1;
}

void spider_lua_menu_items(GPtrArray *items, const spider_menu_info_t *info) {
  if (!g_menu_items) {
    return;
  }
  int mask = menu_context(info);
  for (guint i = 0; i < g_menu_items->len; i++) {
    lua_menu_item_t *m = g_ptr_array_index(g_menu_items, i);
    if (!m->when || (m->when & mask)) {
      spider_menu_add_lua_item(items, m->label, m->id);
    }
  }
}

static void set_string_field(lua_State *s, const char *key, const char *value) {
  if (value && value[0]) {
    lua_pushstring(s, value);
    lua_setfield(s, -2, key);
  }
}

void spider_lua_menu_activate(int lua_id, spider_client_t *tab, const spider_menu_info_t *info) {
  for (guint i = 0; g_menu_items && i < g_menu_items->len; i++) {
    lua_menu_item_t *m = g_ptr_array_index(g_menu_items, i);
    if (m->id != lua_id || !pending_push(m->fn)) {
      continue;
    }
    spider_lua_push_tab(L, tab);
    lua_createtable(L, 0, 6);
    set_string_field(L, "link", info->link);
    set_string_field(L, "src", info->src);
    set_string_field(L, "selection", info->selection);
    set_string_field(L, "page", info->page_url);
    set_string_field(L, "media", info->media == SPIDER_MEDIA_IMAGE   ? "image"
                                 : info->media == SPIDER_MEDIA_VIDEO ? "video"
                                 : info->media == SPIDER_MEDIA_AUDIO ? "audio"
                                                                     : NULL);
    lua_pushboolean(L, info->editable);
    lua_setfield(L, -2, "editable");
    spider_lua_pcall(2, 0, "menu item");
    return;
  }
}

static void set_funcs(lua_State *s, int table, const luaL_Reg *funcs) {
  for (; funcs->name; funcs++) {
    lua_pushcfunction(s, funcs->func);
    lua_setfield(s, table, funcs->name);
  }
}

static const luaL_Reg k_ext[] = {
    {"spawn", l_spawn},           {"kill", l_kill},       {"setting", l_setting},
    {"pick", l_pick},             {"prompt", l_prompt},   {"confirm", l_confirm},
    {"completion", l_completion}, {"notify", l_notify},   {"data_dir", l_data_dir},
    {"storage", l_storage},       {"storage_save", l_storage_save},
    {"segment", l_segment},       {"panel", l_panel},     {"mode_define", l_mode_define},
    {"mode_enter", l_mode_enter}, {"rule", l_rule},       {"unrule", l_unrule},
    {"search_engine", l_search_engine}, {"url_source", l_url_source},
    {"prompt_set", l_prompt_set},  {"menu_item", l_menu_item},
    {"remove_menu_item", l_remove_menu_item},
    {NULL, NULL}};

static const luaL_Reg k_json[] = {{"encode", l_json_encode}, {"decode", l_json_decode},
                                  {NULL, NULL}};

static const luaL_Reg k_tab_ext[] = {{"eval", tab_eval},     {"back", tab_back},
                                     {"forward", tab_forward}, {"reload", tab_reload},
                                     {"zoom", tab_zoom},     {"pinned", tab_pinned},
                                     {"set_color", tab_set_color}, {NULL, NULL}};

void spider_lua_ext_open(lua_State *s, int spider_table, int tab_methods) {
  set_funcs(s, spider_table, k_ext);
  luaL_newlib(s, k_json);
  lua_setfield(s, spider_table, "json");
  set_funcs(s, tab_methods, k_tab_ext);
  lua_newtable(s);
  lua_setfield(s, LUA_REGISTRYINDEX, COMPLETIONS_KEY);
  lua_newtable(s);
  lua_setfield(s, LUA_REGISTRYINDEX, STORAGE_KEY);
  lua_newtable(s);
  lua_setfield(s, LUA_REGISTRYINDEX, URL_SOURCES_KEY);
}

void spider_lua_ext_shutdown(void) {
#ifdef _WIN32
  tray_remove();
#endif
  spider_lua_storage_save_all();
  prompt_cancel_open();
  prompt_clear();
  if (spider_ui()->mode == SPIDER_MODE_LUA_PANEL || spider_ui()->mode == SPIDER_MODE_CUSTOM) {
    spider_ui_set_mode(SPIDER_MODE_NORMAL);
  }
  panel_free_state();
  if (g_segments) {
    g_hash_table_remove_all(g_segments);
  }
  if (g_mode_hooks) {
    g_hash_table_remove_all(g_mode_hooks);
  }
  if (spider_menu_is_open()) {
    spider_menu_close();
  }
  if (g_menu_items) {
    g_ptr_array_set_size(g_menu_items, 0);
  }
  for (int i = 0; spider_lua_tabs_reset_colors(i); i++) {
  }
  spider_rules_clear_layer(SPIDER_LAYER_SESSION);
  spider_search_engines_clear_layer(SPIDER_LAYER_SESSION);
  if (g_evals) {
    GList *values = g_hash_table_get_values(g_evals);
    for (GList *l = values; l; l = l->next) {
      eval_t *e = l->data;
      if (e->timeout) {
        g_source_remove(e->timeout);
      }
      pending_free(e->fn);
      g_free(e);
    }
    g_list_free(values);
    g_hash_table_remove_all(g_evals);
  }
}

static void drop_owned_functions(const char *key, const char *field, const char *owner) {
  int top = lua_gettop(L);
  if (lua_getfield(L, LUA_REGISTRYINDEX, key) != LUA_TTABLE) {
    lua_settop(L, top);
    return;
  }
  int table = lua_gettop(L);
  if (field) {
    lua_Integer n = (lua_Integer)luaL_len(L, table);
    lua_Integer out = 1;
    for (lua_Integer i = 1; i <= n; i++) {
      lua_rawgeti(L, table, i);
      lua_getfield(L, -1, field);
      int owned = spider_same_owner(spider_lua_fn_owner(L, -1), owner);
      lua_pop(L, 1);
      if (owned) {
        lua_pop(L, 1);
      } else {
        lua_rawseti(L, table, out++);
      }
    }
    for (lua_Integer i = out; i <= n; i++) {
      lua_pushnil(L);
      lua_rawseti(L, table, i);
    }
  } else {
    GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
    lua_pushnil(L);
    while (lua_next(L, table)) {
      if (lua_type(L, -2) == LUA_TSTRING &&
          spider_same_owner(spider_lua_fn_owner(L, -1), owner)) {
        g_ptr_array_add(names, g_strdup(lua_tostring(L, -2)));
      }
      lua_pop(L, 1);
    }
    for (guint i = 0; i < names->len; i++) {
      lua_pushnil(L);
      lua_setfield(L, table, g_ptr_array_index(names, i));
    }
    g_ptr_array_free(names, TRUE);
  }
  lua_settop(L, top);
}

static void drop_owned_storage(const char *owner) {
  int top = lua_gettop(L);
  if (lua_getfield(L, LUA_REGISTRYINDEX, STORAGE_KEY) == LUA_TTABLE) {
    if (lua_getfield(L, -1, owner) == LUA_TTABLE) {
      storage_save_one(owner, -1);
    }
    lua_pop(L, 1);
    lua_pushnil(L);
    lua_setfield(L, -2, owner);
  }
  lua_settop(L, top);
}

void spider_lua_ext_drop_owner(const char *owner) {
  if (!owner || !L) {
    return;
  }
  drop_owned_storage(owner);
  if (g_prompt.kind != LP_NONE && pending_owned(g_prompt.fn, owner)) {
    spider_ui_set_mode(SPIDER_MODE_NORMAL);
    prompt_clear();
  }
  if (g_panel.open && (pending_owned(g_panel.on_select, owner) ||
                       pending_owned(g_panel.on_key, owner) ||
                       pending_owned(g_panel.on_close, owner) ||
                       spider_same_owner(g_panel.owner, owner))) {
    spider_ui_set_mode(SPIDER_MODE_NORMAL);
  }
  if (g_segments) {
    GHashTableIter iter;
    gpointer key;
    gpointer value;
    g_hash_table_iter_init(&iter, g_segments);
    while (g_hash_table_iter_next(&iter, &key, &value)) {
      if (pending_owned(((lua_segment_t *)value)->fn, owner)) {
        g_hash_table_iter_remove(&iter);
      }
    }
    schedule_refresh();
  }
  if (g_mode_hooks) {
    GHashTableIter iter;
    gpointer key;
    gpointer value;
    g_hash_table_iter_init(&iter, g_mode_hooks);
    while (g_hash_table_iter_next(&iter, &key, &value)) {
      mode_hooks_t *h = value;
      if (pending_owned(h->on_enter, owner) || pending_owned(h->on_leave, owner) ||
          spider_same_owner(h->owner, owner)) {
        if (spider_ui()->mode == SPIDER_MODE_CUSTOM &&
            strcmp(spider_bind_mode_name(spider_ui()->custom_mode), key) == 0) {
          spider_ui_set_mode(SPIDER_MODE_NORMAL);
        }
        g_hash_table_iter_remove(&iter);
      }
    }
  }
  if (g_menu_items) {
    if (spider_menu_is_open()) {
      spider_menu_close();
    }
    for (guint i = g_menu_items->len; i > 0; i--) {
      lua_menu_item_t *m = g_ptr_array_index(g_menu_items, i - 1);
      if (pending_owned(m->fn, owner)) {
        g_ptr_array_remove_index(g_menu_items, i - 1);
      }
    }
  }
  drop_owned_functions(COMPLETIONS_KEY, NULL, owner);
  drop_owned_functions(URL_SOURCES_KEY, "fn", owner);
}

int spider_lua_tabs_reset_colors(int index) {
  spider_client_t *tab = spider_tab_at(index);
  if (!tab) {
    return 0;
  }
  tab->has_tab_bg = tab->has_tab_fg = 0;
  return 1;
}
