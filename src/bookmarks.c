#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  char *url;
  char *title;
} spider_bookmark_t;

static spider_bookmark_t *g_bookmarks = NULL;
static int g_bookmark_count = 0;
static int g_capture_mark = 0;

static void free_bookmarks(void) {
  for (int i = 0; i < g_bookmark_count; i++) {
    g_free(g_bookmarks[i].url);
    g_free(g_bookmarks[i].title);
  }
  g_free(g_bookmarks);
  g_bookmarks = NULL;
  g_bookmark_count = 0;
}

static void load_bookmarks(void) {
  free_bookmarks();
  char *path = spider_state_path("bookmarks");
  char *text = NULL;
  if (!g_file_get_contents(path, &text, NULL, NULL)) {
    g_free(path);
    return;
  }
  g_free(path);
  char *cursor = text;
  while (cursor && *cursor) {
    char *line = cursor;
    char *next = strchr(cursor, '\n');
    if (next) {
      *next = '\0';
      cursor = next + 1;
    } else {
      cursor = NULL;
    }
    if (!line[0]) {
      continue;
    }
    char *tab = strchr(line, '\t');
    if (tab) {
      *tab = '\0';
    }
    g_bookmarks = g_renew(spider_bookmark_t, g_bookmarks, g_bookmark_count + 1);
    g_bookmarks[g_bookmark_count].url = g_strdup(line);
    g_bookmarks[g_bookmark_count].title = g_strdup(tab ? tab + 1 : line);
    g_bookmark_count++;
  }
  g_free(text);
}

static void write_bookmarks(void) {
  GString *out = g_string_new("");
  for (int i = 0; i < g_bookmark_count; i++) {
    g_string_append(out, g_bookmarks[i].url);
    g_string_append_c(out, '\t');
    g_string_append(out, g_bookmarks[i].title);
    g_string_append_c(out, '\n');
  }
  char *path = spider_state_path("bookmarks");
  g_file_set_contents(path, out->str, (gssize)out->len, NULL);
  g_free(path);
  g_string_free(out, TRUE);
}

void spider_bookmark_add(spider_client_t *client) {
  if (!client || !client->url || !client->url[0] ||
      strcmp(client->url, "about:blank") == 0) {
    spider_ui_flash("nothing to bookmark");
    return;
  }
  load_bookmarks();
  char *title = g_strdup(client->title && client->title[0] ? client->title
                                                           : client->url);
  for (char *p = title; *p; p++) {
    if (*p == '\t' || *p == '\n' || *p == '\r') {
      *p = ' ';
    }
  }
  int found = 0;
  for (int i = 0; i < g_bookmark_count; i++) {
    if (strcmp(g_bookmarks[i].url, client->url) == 0) {
      spider_set_string(&g_bookmarks[i].title, title);
      found = 1;
      break;
    }
  }
  if (!found) {
    g_bookmarks = g_renew(spider_bookmark_t, g_bookmarks, g_bookmark_count + 1);
    g_bookmarks[g_bookmark_count].url = g_strdup(client->url);
    g_bookmarks[g_bookmark_count].title = g_strdup(title);
    g_bookmark_count++;
  }
  g_free(title);
  write_bookmarks();
  spider_ui_flash("bookmarked");
}

static int remove_bookmark_at(int index) {
  if (index < 0 || index >= g_bookmark_count) {
    return 0;
  }
  g_free(g_bookmarks[index].url);
  g_free(g_bookmarks[index].title);
  memmove(&g_bookmarks[index], &g_bookmarks[index + 1],
          sizeof(spider_bookmark_t) * (size_t)(g_bookmark_count - index - 1));
  g_bookmark_count--;
  write_bookmarks();
  return 1;
}

int spider_bookmarks_merge(GPtrArray *urls, GPtrArray *titles) {
  load_bookmarks();
  GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
  for (int i = 0; i < g_bookmark_count; i++) {
    g_hash_table_add(seen, g_bookmarks[i].url);
  }
  int added = 0;
  for (guint i = 0; i < urls->len; i++) {
    const char *url = g_ptr_array_index(urls, i);
    if (g_hash_table_contains(seen, url)) {
      continue;
    }
    const char *title = g_ptr_array_index(titles, i);
    g_bookmarks = g_renew(spider_bookmark_t, g_bookmarks, g_bookmark_count + 1);
    g_bookmarks[g_bookmark_count].url = g_strdup(url);
    g_bookmarks[g_bookmark_count].title = g_strdup(title && title[0] ? title : url);
    g_hash_table_add(seen, g_bookmarks[g_bookmark_count].url);
    g_bookmark_count++;
    added++;
  }
  g_hash_table_destroy(seen);
  if (added) {
    write_bookmarks();
  }
  return added;
}

void spider_bookmarks_complete(const char *text, spider_match_add_fn add, void *data) {
  load_bookmarks();
  for (int i = 0; i < g_bookmark_count; i++) {
    if (spider_completion_score(g_bookmarks[i].url, g_bookmarks[i].title, text) >= 0) {
      char *label = g_strdup_printf("%s  %.70s", g_bookmarks[i].url, g_bookmarks[i].title);
      add(g_bookmarks[i].url, label, data);
      g_free(label);
    }
  }
}

void spider_bookmark_delete(spider_client_t *client, const char *url) {
  while (url && *url == ' ') {
    url++;
  }
  if (!url || !url[0]) {
    url = client ? client->url : NULL;
  }
  load_bookmarks();
  for (int i = 0; url && i < g_bookmark_count; i++) {
    if (strcmp(g_bookmarks[i].url, url) == 0) {
      remove_bookmark_at(i);
      spider_ui_flash("bookmark deleted");
      return;
    }
  }
  spider_ui_flash("not bookmarked");
}

int spider_capture_mark(void) {
  return g_capture_mark;
}

void spider_capture_mark_key(const char *token) {
  g_capture_mark = 0;
  spider_quickmark_save(token);
}

static void write_quickmarks(GPtrArray *names, GPtrArray *urls) {
  GString *out = g_string_new("");
  for (guint i = 0; i < names->len; i++) {
    g_string_append_printf(out, "%s %s\n", (char *)names->pdata[i],
                           (char *)urls->pdata[i]);
  }
  char *path = spider_state_path("quickmarks");
  g_file_set_contents(path, out->str, (gssize)out->len, NULL);
  g_free(path);
  g_string_free(out, TRUE);
}

static int load_quickmarks(GPtrArray **names, GPtrArray **urls) {
  *names = g_ptr_array_new_with_free_func(g_free);
  *urls = g_ptr_array_new_with_free_func(g_free);
  char *path = spider_state_path("quickmarks");
  char *text = NULL;
  if (!g_file_get_contents(path, &text, NULL, NULL)) {
    g_free(path);
    return 0;
  }
  g_free(path);
  char *cursor = text;
  while (cursor && *cursor) {
    char *line = cursor;
    char *next = strchr(cursor, '\n');
    if (next) {
      *next = '\0';
      cursor = next + 1;
    } else {
      cursor = NULL;
    }
    char *space = strchr(line, ' ');
    if (!space || space == line) {
      continue;
    }
    *space = '\0';
    g_ptr_array_add(*names, g_strdup(line));
    g_ptr_array_add(*urls, g_strdup(space + 1));
  }
  g_free(text);
  return 1;
}

void spider_quickmark_open(const char *name) {
  if (!name || !name[0]) {
    spider_ui_show_prompt(SPIDER_PROMPT_QUICKMARK);
    return;
  }
  GPtrArray *names = NULL;
  GPtrArray *urls = NULL;
  load_quickmarks(&names, &urls);
  const char *url = NULL;
  for (guint i = 0; i < names->len; i++) {
    if (strcmp(names->pdata[i], name) == 0) {
      url = urls->pdata[i];
      break;
    }
  }
  if (url) {
    spider_open_url(spider_tab_active(), url);
  } else {
    spider_ui_flash("no quickmark");
  }
  g_ptr_array_free(names, TRUE);
  g_ptr_array_free(urls, TRUE);
}

void spider_quickmark_save(const char *name) {
  if (!name || !name[0]) {
    g_capture_mark = 1;
    spider_ui_flash("quickmark key");
    return;
  }
  spider_client_t *client = spider_tab_active();
  if (!client || !client->url || !client->url[0]) {
    spider_ui_flash("nothing to mark");
    return;
  }
  GPtrArray *names = NULL;
  GPtrArray *urls = NULL;
  load_quickmarks(&names, &urls);
  int found = 0;
  for (guint i = 0; i < names->len; i++) {
    if (strcmp(names->pdata[i], name) == 0) {
      g_free(urls->pdata[i]);
      urls->pdata[i] = g_strdup(client->url);
      found = 1;
      break;
    }
  }
  if (!found) {
    g_ptr_array_add(names, g_strdup(name));
    g_ptr_array_add(urls, g_strdup(client->url));
  }
  write_quickmarks(names, urls);
  g_ptr_array_free(names, TRUE);
  g_ptr_array_free(urls, TRUE);
  spider_ui_flash("quickmark saved");
}
