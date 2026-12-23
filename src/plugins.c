#include "spider.h"

#include <gio/gio.h>

#include <stdio.h>
#include <string.h>

#include "lua_internal.h"

typedef struct {
  int kind;
  char *name;
  int id;
} owned_t;

typedef struct {
  char *action;
  char *id;
} request_t;

static GHashTable *g_owned = NULL;

static char *plugins_dir(void) {
  return g_build_filename(g_get_user_config_dir(), "spider", "plugins", NULL);
}

static void owned_free(gpointer data) {
  owned_t *o = data;
  g_free(o->name);
  g_free(o);
}

void spider_plugins_track(const char *owner, int kind, const char *name, int id) {
  if (!owner) {
    return;
  }
  if (!g_owned) {
    g_owned = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                    (GDestroyNotify)g_ptr_array_unref);
  }
  GPtrArray *list = g_hash_table_lookup(g_owned, owner);
  if (!list) {
    list = g_ptr_array_new_with_free_func(owned_free);
    g_hash_table_insert(g_owned, g_strdup(owner), list);
  }
  for (guint i = 0; i < list->len; i++) {
    owned_t *o = g_ptr_array_index(list, i);
    if (o->kind == kind && o->id == id && g_strcmp0(o->name, name) == 0) {
      return;
    }
  }
  owned_t *o = g_new0(owned_t, 1);
  o->kind = kind;
  o->name = g_strdup(name);
  o->id = id;
  g_ptr_array_add(list, o);
}

static void drop_tracked(const char *owner) {
  GPtrArray *list = g_owned ? g_hash_table_lookup(g_owned, owner) : NULL;
  for (guint i = 0; list && i < list->len; i++) {
    owned_t *o = g_ptr_array_index(list, i);
    switch (o->kind) {
    case SPIDER_OWNED_RULE:
      spider_rule_remove(o->id);
      break;
    case SPIDER_OWNED_ENGINE:
      spider_search_engine_set(o->name, NULL, NULL, SPIDER_LAYER_SESSION);
      break;
    case SPIDER_OWNED_KEYWORD:
      spider_keyword_set(o->name, NULL, SPIDER_LAYER_SESSION);
      break;
    case SPIDER_OWNED_SETTING:
      spider_setting_undefine(o->name);
      break;
    default:
      break;
    }
  }
  if (list) {
    g_hash_table_remove(g_owned, owner);
  }
}

void spider_plugins_on_unload(luakit_t *kit, const char *id, void *data) {
  (void)kit, (void)data;
  spider_lua_ext_drop_owner(id);
  spider_lua_drop_owner(id);
  drop_tracked(id);
  spider_ui_refresh();
}

static int find_plugin(const char *id, luakit_plugin_info_t *out) {
  luakit_t *kit = spider_lua_kit();
  size_t n = kit && id ? luakit_plugin_count(kit) : 0;
  for (size_t i = 0; i < n; i++) {
    if (luakit_plugin_at(kit, i, out) == LUAKIT_OK && strcmp(out->id, id) == 0) {
      return 1;
    }
  }
  return 0;
}

static void apply_disabled(void) {
  luakit_t *kit = spider_lua_kit();
  const char *list = spider_setting_get("plugins.disabled", NULL);
  if (!kit || !list || !list[0]) {
    return;
  }
  char **parts = g_strsplit_set(list, ", ", -1);
  for (int i = 0; parts[i]; i++) {
    luakit_plugin_info_t info;
    if (parts[i][0] && find_plugin(parts[i], &info)) {
      luakit_plugin_set_enabled(kit, parts[i], 0);
    }
  }
  g_strfreev(parts);
}

static void emit_loaded_since(GHashTable *before) {
  luakit_t *kit = spider_lua_kit();
  GPtrArray *ids = g_ptr_array_new_with_free_func(g_free);
  for (size_t i = 0; kit && i < luakit_plugin_count(kit); i++) {
    luakit_plugin_info_t info;
    if (luakit_plugin_at(kit, i, &info) == LUAKIT_OK && info.state == LUAKIT_PLUGIN_LOADED &&
        !g_hash_table_contains(before, info.id)) {
      g_ptr_array_add(ids, g_strdup(info.id));
    }
  }
  for (guint i = 0; i < ids->len; i++) {
    spider_lua_emit("plugin_loaded", NULL, g_ptr_array_index(ids, i), NULL);
  }
  g_ptr_array_free(ids, TRUE);
}

static GHashTable *loaded_set(void) {
  luakit_t *kit = spider_lua_kit();
  GHashTable *set = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  for (size_t i = 0; kit && i < luakit_plugin_count(kit); i++) {
    luakit_plugin_info_t info;
    if (luakit_plugin_at(kit, i, &info) == LUAKIT_OK && info.state == LUAKIT_PLUGIN_LOADED) {
      g_hash_table_add(set, g_strdup(info.id));
    }
  }
  return set;
}

void spider_plugins_load_all(void) {
  luakit_t *kit = spider_lua_kit();
  if (!kit) {
    return;
  }
  char *dir = plugins_dir();
  luakit_plugin_scan(kit, dir);
  g_free(dir);
  apply_disabled();
  GHashTable *before = loaded_set();
  spider_lua_enter();
  luakit_plugin_load_enabled(kit);
  spider_lua_leave();
  emit_loaded_since(before);
  g_hash_table_destroy(before);
}

void spider_plugins_shutdown(void) {
  if (g_owned) {
    g_hash_table_remove_all(g_owned);
  }
}

int spider_plugin_action(const char *action, const char *id, char *err, size_t errlen) {
  luakit_t *kit = spider_lua_kit();
  err[0] = '\0';
  if (!kit) {
    snprintf(err, errlen, "Lua is not running");
    return 0;
  }
  if (!id || !id[0]) {
    snprintf(err, errlen, "%s: which plugin?", action);
    return 0;
  }
  int load = strcmp(action, "load") == 0;
  int unload = strcmp(action, "unload") == 0;
  int reload = strcmp(action, "reload") == 0;
  if (!load && !unload && !reload) {
    snprintf(err, errlen, "unknown plugin action: %s", action);
    return 0;
  }
  luakit_plugin_info_t info;
  if (!unload) {
    spider_lua_enter();
    if (reload && find_plugin(id, &info) && info.state == LUAKIT_PLUGIN_LOADED) {
      if (luakit_plugin_unload(kit, id) != LUAKIT_OK) {
        snprintf(err, errlen, "%s", luakit_error(kit));
        spider_lua_leave();
        return 0;
      }
      spider_lua_emit("plugin_unloaded", NULL, id, NULL);
    }
    luakit_plugin_refresh(kit);
    spider_lua_leave();
  }
  if (!find_plugin(id, &info)) {
    char *dir = plugins_dir();
    snprintf(err, errlen, "no plugin '%s' in %s", id, dir);
    g_free(dir);
    return 0;
  }
  if (unload) {
    if (info.state != LUAKIT_PLUGIN_LOADED) {
      snprintf(err, errlen, "plugin '%s' is not loaded", id);
      return 0;
    }
    spider_lua_enter();
    luakit_status_t rc = luakit_plugin_unload(kit, id);
    spider_lua_leave();
    if (rc != LUAKIT_OK) {
      snprintf(err, errlen, "%s", luakit_error(kit));
      return 0;
    }
    spider_lua_emit("plugin_unloaded", NULL, id, NULL);
    return 1;
  }
  if (info.state == LUAKIT_PLUGIN_LOADED) {
    snprintf(err, errlen, "plugin '%s' is already loaded", id);
    return 0;
  }
  GHashTable *before = loaded_set();
  luakit_plugin_set_enabled(kit, id, 1);
  spider_lua_enter();
  luakit_status_t rc = luakit_plugin_load(kit, id);
  spider_lua_leave();
  if (rc != LUAKIT_OK) {
    snprintf(err, errlen, "%s", luakit_error(kit));
  }
  emit_loaded_since(before);
  g_hash_table_destroy(before);
  return rc == LUAKIT_OK;
}

static void run_request(const char *action, const char *id) {
  char err[512];
  if (spider_plugin_action(action, id, err, sizeof(err))) {
    char msg[256];
    snprintf(msg, sizeof(msg), "plugin %s: %sed", id, action);
    spider_message(SPIDER_MSG_INFO, "%s", msg);
    spider_ui_flash(msg);
  } else if (err[0]) {
    spider_message(SPIDER_MSG_ERROR, "%s", err);
    const char *nl = strchr(err, '\n');
    if (nl) {
      err[nl - err] = '\0';
    }
    spider_ui_flash(err);
  }
}

static gboolean request_idle(gpointer data) {
  request_t *r = data;
  run_request(r->action, r->id);
  g_free(r->action);
  g_free(r->id);
  g_free(r);
  return G_SOURCE_REMOVE;
}

void spider_plugin_request(const char *action, const char *id) {
  if (spider_lua_depth() == 0) {
    run_request(action, id);
    return;
  }
  request_t *r = g_new0(request_t, 1);
  r->action = g_strdup(action);
  r->id = g_strdup(id);
  g_idle_add_full(G_PRIORITY_DEFAULT, request_idle, r, NULL);
}

static char *g_install_src = NULL;
static char *g_install_id = NULL;

static int copy_tree(GFile *from, GFile *to, GError **error) {
  if (g_file_query_file_type(from, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) !=
      G_FILE_TYPE_DIRECTORY) {
    return g_file_copy(from, to, G_FILE_COPY_NONE, NULL, NULL, NULL, error);
  }
  if (!g_file_make_directory(to, NULL, error)) {
    return 0;
  }
  GFileEnumerator *e = g_file_enumerate_children(from, G_FILE_ATTRIBUTE_STANDARD_NAME,
                                                 G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, error);
  if (!e) {
    return 0;
  }
  int ok = 1;
  GFileInfo *info;
  while (ok && (info = g_file_enumerator_next_file(e, NULL, error))) {
    const char *name = g_file_info_get_name(info);
    GFile *child_from = g_file_get_child(from, name);
    GFile *child_to = g_file_get_child(to, name);
    ok = copy_tree(child_from, child_to, error);
    g_object_unref(child_from);
    g_object_unref(child_to);
    g_object_unref(info);
  }
  if (ok && error && *error) {
    ok = 0;
  }
  g_object_unref(e);
  return ok;
}

static void install_clear(void) {
  g_free(g_install_src);
  g_free(g_install_id);
  g_install_src = NULL;
  g_install_id = NULL;
}

static char *install_dest(const char *src, const char *id) {
  char *dir = plugins_dir();
  char *dest = g_file_test(src, G_FILE_TEST_IS_DIR)
                   ? g_build_filename(dir, id, NULL)
                   : g_strdup_printf("%s%s%s.lua", dir, G_DIR_SEPARATOR_S, id);
  g_free(dir);
  return dest;
}

void spider_plugin_install(const char *arg) {
  luakit_t *kit = spider_lua_kit();
  char *path = g_strstrip(g_strdup(arg ? arg : ""));
  if (!kit || !path[0]) {
    spider_ui_flash(kit ? "plugin-install: which file or folder?" : "Lua is not running");
    g_free(path);
    return;
  }
  if (path[0] == '~') {
    char *full = g_build_filename(g_get_home_dir(), path + 1, NULL);
    g_free(path);
    path = full;
  }
  char *abs = g_canonicalize_filename(path, NULL);
  g_free(path);
  luakit_plugin_info_t info = {0};
  spider_lua_enter();
  luakit_status_t rc = luakit_plugin_inspect(kit, abs, &info);
  spider_lua_leave();
  char msg[640];
  if (rc != LUAKIT_OK) {
    const char *why = info.error && info.id ? info.error : luakit_error(kit);
    snprintf(msg, sizeof(msg), "can't install %s: %s", abs, why ? why : "not a plugin");
    spider_message(SPIDER_MSG_ERROR, "%s", msg);
    spider_ui_flash(msg);
    g_free(abs);
    return;
  }
  char *dest = install_dest(abs, info.id);
  if (g_file_test(dest, G_FILE_TEST_EXISTS)) {
    snprintf(msg, sizeof(msg), "%s is already installed (%s); use :plugin-reload %s", info.id,
             dest, info.id);
    spider_ui_flash(msg);
    g_free(dest);
    g_free(abs);
    return;
  }
  g_free(dest);
  install_clear();
  g_install_src = abs;
  g_install_id = g_strdup(info.id);
  snprintf(msg, sizeof(msg), "install %s%s%s%s%s? y/n", info.name ? info.name : info.id,
           info.version ? " " : "", info.version ? info.version : "",
           info.author ? " by " : "", info.author ? info.author : "");
  spider_ui_confirm("plugin-install", msg);
}

void spider_plugin_install_finish(int yes) {
  if (!yes || !g_install_src || !g_install_id) {
    install_clear();
    return;
  }
  char *dir = plugins_dir();
  g_mkdir_with_parents(dir, 0700);
  g_free(dir);
  char *dest = install_dest(g_install_src, g_install_id);
  GFile *from = g_file_new_for_path(g_install_src);
  GFile *to = g_file_new_for_path(dest);
  GError *error = NULL;
  int ok = copy_tree(from, to, &error);
  g_object_unref(from);
  g_object_unref(to);
  if (!ok) {
    char msg[512];
    snprintf(msg, sizeof(msg), "can't copy %s to %s: %s", g_install_src, dest,
             error ? error->message : "error");
    spider_message(SPIDER_MSG_ERROR, "%s", msg);
    spider_ui_flash(msg);
    g_clear_error(&error);
  } else {
    spider_message(SPIDER_MSG_INFO, "installed plugin %s into %s", g_install_id, dest);
    spider_plugin_request("load", g_install_id);
  }
  g_free(dest);
  install_clear();
}

static const char *state_name(luakit_plugin_state_t state) {
  switch (state) {
  case LUAKIT_PLUGIN_LOADED:
    return "loaded";
  case LUAKIT_PLUGIN_FAILED:
    return "failed";
  default:
    return "not loaded";
  }
}

char *spider_plugins_text(void) {
  luakit_t *kit = spider_lua_kit();
  GString *out = g_string_new("");
  size_t n = kit ? luakit_plugin_count(kit) : 0;
  if (n == 0) {
    char *dir = plugins_dir();
    g_string_append_printf(out, "no plugins in %s\n", dir);
    g_free(dir);
  }
  for (size_t i = 0; i < n; i++) {
    luakit_plugin_info_t p;
    if (luakit_plugin_at(kit, i, &p) != LUAKIT_OK) {
      continue;
    }
    g_string_append_printf(out, "%-20s %-8s %s%s%s\n", p.id, p.version ? p.version : "",
                           state_name(p.state), p.enabled ? "" : ", disabled",
                           p.changed ? ", changed on disk (:plugin-reload)" : "");
    if (strcmp(p.name, p.id) != 0 || p.description || p.author) {
      g_string_append_printf(out, "    %s%s%s%s%s\n", p.name, p.description ? ": " : "",
                             p.description ? p.description : "", p.author ? " by " : "",
                             p.author ? p.author : "");
    }
    g_string_append_printf(out, "    %s\n", p.dir);
    if (p.error) {
      const char *nl = strchr(p.error, '\n');
      g_string_append_printf(out, "    error: %.*s\n", nl ? (int)(nl - p.error) : 300, p.error);
    }
  }
  return g_string_free(out, FALSE);
}

void spider_plugins_complete(const char *stem, spider_match_add_fn add, void *data) {
  luakit_t *kit = spider_lua_kit();
  size_t len = stem ? strlen(stem) : 0;
  for (size_t i = 0; kit && i < luakit_plugin_count(kit); i++) {
    luakit_plugin_info_t p;
    if (luakit_plugin_at(kit, i, &p) == LUAKIT_OK && strncmp(p.id, stem ? stem : "", len) == 0) {
      char *label = g_strdup_printf("%-20s %s", p.id, state_name(p.state));
      add(p.id, label, data);
      g_free(label);
    }
  }
}

int spider_plugins_push_current(lua_State *s) {
  const char *id = spider_lua_owner(s);
  luakit_plugin_info_t info;
  if (!id || !find_plugin(id, &info)) {
    return 0;
  }
  lua_createtable(s, 0, 4);
  lua_pushstring(s, info.id);
  lua_setfield(s, -2, "id");
  lua_pushstring(s, info.id);
  lua_setfield(s, -2, "name");
  lua_pushstring(s, info.dir);
  lua_setfield(s, -2, "dir");
  if (info.version) {
    lua_pushstring(s, info.version);
    lua_setfield(s, -2, "version");
  }
  return 1;
}

static int l_plugin_request(lua_State *s, const char *action) {
  spider_plugin_request(action, luaL_checkstring(s, 1));
  return 0;
}

static int l_plugin_load(lua_State *s) {
  return l_plugin_request(s, "load");
}

static int l_plugin_unload(lua_State *s) {
  return l_plugin_request(s, "unload");
}

static int l_plugin_reload(lua_State *s) {
  return l_plugin_request(s, "reload");
}

static const luaL_Reg k_plugins[] = {
    {"list", luakit_lua_plugin_list},     {"enable", luakit_lua_plugin_enable},
    {"disable", luakit_lua_plugin_disable}, {"load", l_plugin_load},
    {"unload", l_plugin_unload},          {"reload", l_plugin_reload},
    {NULL, NULL}};

int spider_plugins_register(luakit_t *kit) {
  return luakit_register_namespace(kit, "spider.plugins", k_plugins) == LUAKIT_OK;
}
