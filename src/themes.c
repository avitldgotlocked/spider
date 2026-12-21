#include "spider.h"

#include <stdio.h>
#include <string.h>

#include "lua_internal.h"

static char *themes_dir(void) {
  return g_build_filename(g_get_user_config_dir(), "spider", "themes", NULL);
}

static char *theme_path(const char *name) {
  if (g_str_has_prefix(name, "~/")) {
    return g_build_filename(g_get_home_dir(), name + 2, NULL);
  }
  if (strchr(name, '/')) {
    return g_strdup(name);
  }
  char *dir = themes_dir();
  char *file = g_strdup_printf("%s.lua", name);
  char *path = g_build_filename(dir, file, NULL);
  g_free(file);
  g_free(dir);
  return path;
}

static void walk_effective(luakit_t *kit, const char *name) {
  spider_settings_clear_layer(SPIDER_LAYER_THEME);
  if (luakit_theme_push_table(kit, NULL) != LUAKIT_OK) {
    return;
  }
  lua_State *s = luakit_state(kit);
  GString *errors = g_string_new("");
  int failed = spider_lua_theme_walk(s, -1, "", SPIDER_LAYER_THEME, 1, errors);
  lua_pop(s, 1);
  if (failed) {
    spider_message(SPIDER_MSG_WARNING, "theme %s: %s%s", name, errors->str,
                   failed > 1 ? " (and more)" : "");
  }
  g_string_free(errors, TRUE);
}

void spider_themes_apply(void) {
  luakit_t *kit = spider_lua_kit();
  if (!kit) {
    return;
  }
  const char *name = spider_setting_get("theme", NULL);
  spider_lua_enter();
  if (!name || !name[0]) {
    if (luakit_theme_loaded(kit)) {
      luakit_theme_clear_base(kit);
      luakit_theme_clear(kit);
    }
    spider_settings_clear_layer(SPIDER_LAYER_THEME);
    spider_lua_leave();
    return;
  }
  char *path = theme_path(name);
  if (luakit_theme_load(kit, path) != LUAKIT_OK) {
    g_free(path);
    spider_lua_leave();
    return;
  }
  g_free(path);
  const char *base = NULL;
  char *base_copy = NULL;
  if (luakit_theme_lookup_string(kit, "base", &base) == LUAKIT_OK && base[0]) {
    base_copy = g_strdup(base);
  }
  if (base_copy) {
    char *base_path = theme_path(base_copy);
    luakit_theme_load_base(kit, base_path);
    g_free(base_path);
    g_free(base_copy);
  } else {
    luakit_theme_clear_base(kit);
  }
  walk_effective(kit, name);
  spider_lua_leave();
}

GPtrArray *spider_themes_list(void) {
  GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
  char *dir = themes_dir();
  GDir *d = g_dir_open(dir, 0, NULL);
  if (d) {
    const char *entry;
    while ((entry = g_dir_read_name(d)) != NULL) {
      if (entry[0] != '.' && g_str_has_suffix(entry, ".lua")) {
        g_ptr_array_add(names, g_strndup(entry, strlen(entry) - 4));
      }
    }
    g_dir_close(d);
  }
  g_free(dir);
  g_ptr_array_sort(names, spider_compare_strv);
  return names;
}

int spider_theme_exists(const char *name) {
  char *path = theme_path(name);
  int ok = g_file_test(path, G_FILE_TEST_IS_REGULAR);
  g_free(path);
  return ok;
}

char *spider_themes_text(void) {
  GString *out = g_string_new("");
  const char *current = spider_setting_get("theme", NULL);
  GPtrArray *names = spider_themes_list();
  if (names->len == 0) {
    char *dir = themes_dir();
    g_string_append_printf(out, "no themes in %s\n", dir);
    g_free(dir);
  }
  for (guint i = 0; i < names->len; i++) {
    const char *name = g_ptr_array_index(names, i);
    g_string_append_printf(out, "%c %s\n", current && strcmp(current, name) == 0 ? '*' : ' ',
                           name);
  }
  g_ptr_array_free(names, TRUE);
  return g_string_free(out, FALSE);
}

void spider_themes_complete(const char *stem, spider_match_add_fn add, void *data) {
  GPtrArray *names = spider_themes_list();
  size_t len = stem ? strlen(stem) : 0;
  for (guint i = 0; i < names->len; i++) {
    const char *name = g_ptr_array_index(names, i);
    if (strncmp(name, stem ? stem : "", len) == 0) {
      add(name, name, data);
    }
  }
  if (strncmp("none", stem ? stem : "", len) == 0) {
    add("none", "none  (no theme)", data);
  }
  g_ptr_array_free(names, TRUE);
}
