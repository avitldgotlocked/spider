#include "spider.h"

#include <glib/gstdio.h>
#include <string.h>

#include "lua_internal.h"

typedef struct {
  GPtrArray *urls;
  GPtrArray *titles;
} found_t;

static void found_init(found_t *f) {
  f->urls = g_ptr_array_new_with_free_func(g_free);
  f->titles = g_ptr_array_new_with_free_func(g_free);
}

static void found_clear(found_t *f) {
  g_ptr_array_free(f->urls, TRUE);
  g_ptr_array_free(f->titles, TRUE);
}

static int importable_url(const char *url) {
  return url && (g_str_has_prefix(url, "http://") || g_str_has_prefix(url, "https://") ||
                 g_str_has_prefix(url, "file://"));
}

static void found_add(found_t *f, const char *url, const char *title) {
  if (!importable_url(url)) {
    return;
  }
  char *clean = g_strdup(title ? title : "");
  for (char *p = clean; *p; p++) {
    if (*p == '\t' || *p == '\n' || *p == '\r') {
      *p = ' ';
    }
  }
  g_ptr_array_add(f->urls, g_strdup(url));
  g_ptr_array_add(f->titles, g_strstrip(clean));
}

static char *expand_path(const char *arg) {
  char *path = g_strstrip(g_strdup(arg ? arg : ""));
  size_t n = strlen(path);
  if (n >= 2 && (path[0] == '"' || path[0] == '\'') && path[n - 1] == path[0]) {
    memmove(path, path + 1, n - 2);
    path[n - 2] = '\0';
  }
  if (path[0] == '~') {
    char *full = g_build_filename(g_get_home_dir(), path + 1, NULL);
    g_free(path);
    path = full;
  }
  return path;
}

static int ends_with(const char *path, const char *suffix) {
  char *lower = g_ascii_strdown(path, -1);
  int yes = g_str_has_suffix(lower, suffix);
  g_free(lower);
  return yes;
}

static char *mozlz4_decode(const guint8 *in, gsize len, gsize *out_len) {
  if (len < 12 || memcmp(in, "mozLz40\0", 8) != 0) {
    return NULL;
  }
  guint32 size = (guint32)in[8] | (guint32)in[9] << 8 | (guint32)in[10] << 16 |
                 (guint32)in[11] << 24;
  if (size == 0 || size > 512u * 1024u * 1024u) {
    return NULL;
  }
  guint8 *out = g_malloc(size + 1);
  const guint8 *ip = in + 12;
  const guint8 *end = in + len;
  gsize op = 0;
  while (ip < end) {
    guint8 token = *ip++;
    gsize lit = token >> 4;
    if (lit == 15) {
      guint8 b;
      do {
        if (ip >= end) {
          goto fail;
        }
        b = *ip++;
        lit += b;
      } while (b == 255);
    }
    if ((gsize)(end - ip) < lit || size - op < lit) {
      goto fail;
    }
    memcpy(out + op, ip, lit);
    ip += lit;
    op += lit;
    if (ip >= end) {
      break;
    }
    if (end - ip < 2) {
      goto fail;
    }
    gsize offset = (gsize)ip[0] | (gsize)ip[1] << 8;
    ip += 2;
    if (offset == 0 || offset > op) {
      goto fail;
    }
    gsize match = token & 15;
    if (match == 15) {
      guint8 b;
      do {
        if (ip >= end) {
          goto fail;
        }
        b = *ip++;
        match += b;
      } while (b == 255);
    }
    match += 4;
    if (size - op < match) {
      goto fail;
    }
    for (gsize i = 0; i < match; i++, op++) {
      out[op] = out[op - offset];
    }
  }
  out[op] = '\0';
  *out_len = op;
  return (char *)out;
fail:
  g_free(out);
  return NULL;
}

static void walk_json(lua_State *L, int idx, found_t *f, int depth) {
  if (depth > 64) {
    return;
  }
  idx = lua_absindex(L, idx);
  lua_getfield(L, idx, "url");
  lua_getfield(L, idx, "uri");
  const char *url = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2)
                    : lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1)
                                                     : NULL;
  if (url) {
    lua_getfield(L, idx, "name");
    lua_getfield(L, idx, "title");
    const char *title = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2)
                        : lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1)
                                                         : NULL;
    found_add(f, url, title);
    lua_pop(L, 2);
  }
  lua_pop(L, 2);
  lua_pushnil(L);
  while (lua_next(L, idx)) {
    if (lua_type(L, -1) == LUA_TTABLE) {
      walk_json(L, -1, f, depth + 1);
    }
    lua_pop(L, 1);
  }
}

static int parse_json(const char *text, gsize len, found_t *f, char *err, size_t errlen) {
  lua_State *L = spider_lua_state();
  if (!L) {
    snprintf(err, errlen, "Lua is not running");
    return 0;
  }
  int top = lua_gettop(L);
  if (!spider_json_push(L, text, len, err, errlen)) {
    lua_settop(L, top);
    return 0;
  }
  if (lua_type(L, -1) == LUA_TTABLE) {
    walk_json(L, -1, f, 0);
  }
  lua_settop(L, top);
  return 1;
}

static char *html_unescape(const char *text, gsize len) {
  GString *out = g_string_sized_new(len);
  for (gsize i = 0; i < len; i++) {
    if (text[i] != '&') {
      g_string_append_c(out, text[i]);
      continue;
    }
    const char *semi = memchr(text + i, ';', len - i < 12 ? len - i : 12);
    if (!semi) {
      g_string_append_c(out, '&');
      continue;
    }
    gsize n = (gsize)(semi - (text + i));
    char entity[16];
    snprintf(entity, sizeof(entity), "%.*s", (int)n - 1, text + i + 1);
    if (strcmp(entity, "amp") == 0) {
      g_string_append_c(out, '&');
    } else if (strcmp(entity, "lt") == 0) {
      g_string_append_c(out, '<');
    } else if (strcmp(entity, "gt") == 0) {
      g_string_append_c(out, '>');
    } else if (strcmp(entity, "quot") == 0) {
      g_string_append_c(out, '"');
    } else if (strcmp(entity, "apos") == 0) {
      g_string_append_c(out, '\'');
    } else if (entity[0] == '#') {
      gunichar c = (gunichar)(entity[1] == 'x' || entity[1] == 'X' ? strtoul(entity + 2, NULL, 16)
                                                                   : strtoul(entity + 1, NULL, 10));
      if (c && g_unichar_validate(c)) {
        g_string_append_unichar(out, c);
      }
    } else {
      g_string_append_len(out, text + i, (gssize)n + 1);
    }
    i += n;
  }
  return g_string_free(out, FALSE);
}

static void parse_html(const char *text, found_t *f) {
  const char *p = text;
  while ((p = strstr(p, "<")) != NULL) {
    p++;
    if (g_ascii_toupper(p[0]) != 'A' || !g_ascii_isspace(p[1])) {
      continue;
    }
    const char *close = strchr(p, '>');
    if (!close) {
      break;
    }
    char *tag = g_ascii_strdown(p, close - p);
    char *href = strstr(tag, "href=\"");
    char *url = NULL;
    if (href) {
      const char *start = p + (href - tag) + 6;
      const char *quote = memchr(start, '"', (gsize)(close - start));
      if (quote) {
        url = html_unescape(start, (gsize)(quote - start));
      }
    }
    g_free(tag);
    const char *body = close + 1;
    const char *end = g_strstr_len(body, -1, "</");
    char *title = end ? html_unescape(body, (gsize)(end - body)) : g_strdup("");
    if (url) {
      found_add(f, url, title);
    }
    g_free(url);
    g_free(title);
    p = close;
  }
}

static int read_bookmark_file(const char *path, found_t *f, char *err, size_t errlen) {
  char *data = NULL;
  gsize len = 0;
  GError *error = NULL;
  if (!g_file_get_contents(path, &data, &len, &error)) {
    snprintf(err, errlen, "%s", error->message);
    g_error_free(error);
    return 0;
  }
  int ok = 1;
  if (len >= 8 && memcmp(data, "mozLz40\0", 8) == 0) {
    gsize plain_len = 0;
    char *plain = mozlz4_decode((const guint8 *)data, len, &plain_len);
    if (!plain) {
      snprintf(err, errlen, "can't decompress %s", path);
      ok = 0;
    } else {
      ok = parse_json(plain, plain_len, f, err, errlen);
      g_free(plain);
    }
  } else if (ends_with(path, ".html") || ends_with(path, ".htm") ||
             g_strstr_len(data, len < 512 ? (gssize)len : 512, "NETSCAPE-Bookmark")) {
    parse_html(data, f);
  } else {
    ok = parse_json(data, len, f, err, errlen);
  }
  g_free(data);
  return ok;
}

static void newest_backup_in(const char *profile, char **best, gint64 *best_time) {
  char *dir = g_build_filename(profile, "bookmarkbackups", NULL);
  GDir *d = g_dir_open(dir, 0, NULL);
  const char *name;
  while (d && (name = g_dir_read_name(d)) != NULL) {
    if (!ends_with(name, "lz4")) {
      continue;
    }
    char *path = g_build_filename(dir, name, NULL);
    GStatBuf st;
    if (g_stat(path, &st) == 0 && (gint64)st.st_mtime > *best_time) {
      *best_time = (gint64)st.st_mtime;
      g_free(*best);
      *best = path;
    } else {
      g_free(path);
    }
  }
  if (d) {
    g_dir_close(d);
  }
  g_free(dir);
}

static char *firefox_bookmarks(void) {
  const char *home = g_get_home_dir();
  char *roots[6] = {0};
  int n = 0;
#ifdef _WIN32
  const char *appdata = g_getenv("APPDATA");
  roots[n++] = g_build_filename(appdata ? appdata : home, "Mozilla", "Firefox", "Profiles", NULL);
#else
  roots[n++] = g_build_filename(home, ".mozilla", "firefox", NULL);
  roots[n++] = g_build_filename(g_get_user_config_dir(), "mozilla", "firefox", NULL);
  roots[n++] = g_build_filename(home, ".var", "app", "org.mozilla.firefox", ".mozilla", "firefox",
                                NULL);
  roots[n++] = g_build_filename(home, "snap", "firefox", "common", ".mozilla", "firefox", NULL);
#endif
  char *best = NULL;
  gint64 best_time = 0;
  for (int i = 0; i < n; i++) {
    GDir *d = g_dir_open(roots[i], 0, NULL);
    const char *name;
    while (d && (name = g_dir_read_name(d)) != NULL) {
      char *profile = g_build_filename(roots[i], name, NULL);
      if (g_file_test(profile, G_FILE_TEST_IS_DIR)) {
        newest_backup_in(profile, &best, &best_time);
      }
      g_free(profile);
    }
    if (d) {
      g_dir_close(d);
    }
    g_free(roots[i]);
  }
  return best;
}

static char *chromium_bookmarks(int chrome) {
  const char *home = g_get_home_dir();
  char *candidates[3] = {0};
  int n = 0;
#ifdef _WIN32
  const char *local = g_getenv("LOCALAPPDATA");
  char *base = chrome ? g_build_filename(local ? local : home, "Google", "Chrome", NULL)
                      : g_build_filename(local ? local : home, "Chromium", NULL);
  candidates[n++] = g_build_filename(base, "User Data", "Default", "Bookmarks", NULL);
  g_free(base);
#else
  const char *name = chrome ? "google-chrome" : "chromium";
  candidates[n++] = g_build_filename(g_get_user_config_dir(), name, "Default", "Bookmarks", NULL);
  candidates[n++] = g_build_filename(home, ".var", "app",
                                     chrome ? "com.google.Chrome" : "org.chromium.Chromium",
                                     "config", name, "Default", "Bookmarks", NULL);
#endif
  char *found = NULL;
  for (int i = 0; i < n; i++) {
    if (!found && g_file_test(candidates[i], G_FILE_TEST_IS_REGULAR)) {
      found = candidates[i];
    } else {
      g_free(candidates[i]);
    }
  }
  return found;
}

static int import_from(const char *label, const char *path, GString *report) {
  found_t f;
  found_init(&f);
  char err[512] = "";
  int ok = read_bookmark_file(path, &f, err, sizeof(err));
  if (!ok) {
    spider_message(SPIDER_MSG_ERROR, "import-bookmarks: %s: %s", label, err);
    g_string_append_printf(report, "%s%s failed", report->len ? ", " : "", label);
    found_clear(&f);
    return 0;
  }
  int added = spider_bookmarks_merge(f.urls, f.titles);
  spider_message(SPIDER_MSG_INFO, "import-bookmarks: %d new of %u from %s (%s)", added,
                 f.urls->len, label, path);
  g_string_append_printf(report, "%s%d from %s", report->len ? ", " : "", added, label);
  found_clear(&f);
  return 1;
}

void spider_import_bookmarks(const char *arg) {
  char *what = expand_path(arg);
  GString *report = g_string_new("");
  int any = 0;
  int all = !what[0];
  if (all || g_ascii_strcasecmp(what, "firefox") == 0) {
    char *path = firefox_bookmarks();
    if (path) {
      any += import_from("Firefox", path, report);
    } else if (!all) {
      g_string_append(report, "no Firefox bookmark backup found");
    }
    g_free(path);
  }
  for (int chrome = 1; chrome >= 0; chrome--) {
    const char *name = chrome ? "chrome" : "chromium";
    if (all || g_ascii_strcasecmp(what, name) == 0) {
      char *path = chromium_bookmarks(chrome);
      if (path) {
        any += import_from(chrome ? "Chrome" : "Chromium", path, report);
      } else if (!all) {
        g_string_append_printf(report, "no %s bookmarks found", chrome ? "Chrome" : "Chromium");
      }
      g_free(path);
    }
  }
  if (!all && g_ascii_strcasecmp(what, "firefox") != 0 && g_ascii_strcasecmp(what, "chrome") != 0 &&
      g_ascii_strcasecmp(what, "chromium") != 0) {
    if (g_file_test(what, G_FILE_TEST_IS_REGULAR)) {
      char *base = g_path_get_basename(what);
      any += import_from(base, what, report);
      g_free(base);
    } else {
      g_string_append_printf(report, "no such file: %s", what);
    }
  }
  if (all && !any && !report->len) {
    g_string_append(report, "no Firefox, Chrome or Chromium bookmarks found");
  }
  char *msg = any ? g_strdup_printf("imported bookmarks: %s", report->str) : g_strdup(report->str);
  spider_ui_flash(msg);
  g_free(msg);
  g_string_free(report, TRUE);
  g_free(what);
}

static GPtrArray *csv_rows(const char *text) {
  GPtrArray *rows = g_ptr_array_new_with_free_func((GDestroyNotify)g_ptr_array_unref);
  GPtrArray *row = g_ptr_array_new_with_free_func(g_free);
  GString *field = g_string_new("");
  int quoted = 0;
  int any = 0;
  for (const char *p = text; *p; p++) {
    if (quoted) {
      if (*p == '"' && p[1] == '"') {
        g_string_append_c(field, '"');
        p++;
      } else if (*p == '"') {
        quoted = 0;
      } else {
        g_string_append_c(field, *p);
      }
    } else if (*p == '"') {
      quoted = 1;
      any = 1;
    } else if (*p == ',') {
      g_ptr_array_add(row, g_string_free(field, FALSE));
      field = g_string_new("");
      any = 1;
    } else if (*p == '\n' || *p == '\r') {
      if (*p == '\r' && p[1] == '\n') {
        p++;
      }
      if (any || field->len) {
        g_ptr_array_add(row, g_string_free(field, FALSE));
        field = g_string_new("");
        g_ptr_array_add(rows, row);
        row = g_ptr_array_new_with_free_func(g_free);
      }
      any = 0;
    } else {
      g_string_append_c(field, *p);
      any = 1;
    }
  }
  if (any || field->len) {
    g_ptr_array_add(row, g_string_free(field, FALSE));
    g_ptr_array_add(rows, row);
  } else {
    g_string_free(field, TRUE);
    g_ptr_array_unref(row);
  }
  return rows;
}

static int column(GPtrArray *header, const char *const *names) {
  for (guint i = 0; i < header->len; i++) {
    char *name = g_strstrip(g_ascii_strdown(g_ptr_array_index(header, i), -1));
    if (g_str_has_prefix(name, "\xef\xbb\xbf")) {
      memmove(name, name + 3, strlen(name + 3) + 1);
    }
    for (int k = 0; names[k]; k++) {
      if (strcmp(name, names[k]) == 0) {
        g_free(name);
        return (int)i;
      }
    }
    g_free(name);
  }
  return -1;
}

static char *g_delete_path = NULL;

void spider_import_delete_finish(int yes) {
  if (yes && g_delete_path) {
    if (g_remove(g_delete_path) == 0) {
      spider_ui_flash("deleted the exported file");
    } else {
      spider_ui_flash("couldn't delete the exported file");
    }
  }
  g_free(g_delete_path);
  g_delete_path = NULL;
}

void spider_import_logins(const char *arg) {
  char *path = expand_path(arg);
  if (!path[0]) {
    spider_ui_flash("import-logins FILE.csv (exported from Firefox or Chrome)");
    g_free(path);
    return;
  }
  char *text = NULL;
  GError *error = NULL;
  if (!g_file_get_contents(path, &text, NULL, &error)) {
    spider_ui_flash(error->message);
    g_error_free(error);
    g_free(path);
    return;
  }
  GPtrArray *rows = csv_rows(text);
  g_free(text);
  static const char *const k_url[] = {"url", "origin", "website", "login_uri", NULL};
  static const char *const k_user[] = {"username", "login", "user", "email", "login_username",
                                       NULL};
  static const char *const k_pass[] = {"password", "login_password", NULL};
  int cu = -1;
  int cn = -1;
  int cp = -1;
  if (rows->len > 0) {
    GPtrArray *header = g_ptr_array_index(rows, 0);
    cu = column(header, k_url);
    cn = column(header, k_user);
    cp = column(header, k_pass);
  }
  if (cu < 0 || cp < 0) {
    spider_ui_flash("not a password export: it needs url and password columns");
    g_ptr_array_unref(rows);
    g_free(path);
    return;
  }
  int saved = 0;
  int skipped = 0;
  for (guint i = 1; i < rows->len; i++) {
    GPtrArray *row = g_ptr_array_index(rows, i);
    const char *url = (guint)cu < row->len ? g_ptr_array_index(row, cu) : NULL;
    const char *user = cn >= 0 && (guint)cn < row->len ? g_ptr_array_index(row, cn) : "";
    const char *pass = (guint)cp < row->len ? g_ptr_array_index(row, cp) : NULL;
    if (url && spider_login_store(url, user, pass)) {
      saved++;
    } else {
      skipped++;
    }
  }
  g_ptr_array_unref(rows);
  spider_message(SPIDER_MSG_INFO, "import-logins: saved %d logins from %s (%d rows skipped)",
                 saved, path, skipped);
  if (saved == 0) {
    spider_ui_flash("no logins found in that file");
    g_free(path);
    return;
  }
  g_free(g_delete_path);
  g_delete_path = path;
  char *question = g_strdup_printf(
      "imported %d logins. Delete the exported file? It holds your passwords in plain text. y/n",
      saved);
  spider_ui_confirm("import-delete", question);
  g_free(question);
}
