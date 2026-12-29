#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SPIDER_DOWNLOAD_MAX 64

typedef struct {
  uint32_t id;
  char *name;
  char *path;
  int percent;
  int state;
  int cancel_pending;
  int finished_reported;
  cef_download_item_callback_t *callback;
} spider_download_t;

static struct {
  cef_before_download_callback_t *callback;
  uint32_t id;
} g_download_prompt;

static spider_download_t g_downloads[SPIDER_DOWNLOAD_MAX];
static int g_download_count = 0;
static int g_download_index = 0;

static void render_downloads(void) {
  GString *text = g_string_new("");
  if (g_download_count == 0) {
    g_string_append(text, "no downloads\n");
  }
  if (g_download_index >= g_download_count && g_download_count > 0) {
    g_download_index = g_download_count - 1;
  }
  for (int i = 0; i < g_download_count; i++) {
    spider_download_t *item = &g_downloads[i];
    const char *state = "canceled";
    char percent[32];
    if (item->state == 1) {
      state = "done";
    } else if (item->state == 0) {
      if (item->percent < 0) {
        snprintf(percent, sizeof(percent), "...");
      } else {
        snprintf(percent, sizeof(percent), "%d%%", item->percent);
      }
      state = percent;
    }
    g_string_append_printf(text, "%c %s  %s  %s\n", i == g_download_index ? '>' : ' ',
                           item->name ? item->name : "download", state,
                           item->path ? item->path : "");
  }
  if (spider_ui()->mode == SPIDER_MODE_DOWNLOADS) {
    spider_ui_set_panel(text->str);
    spider_ui_reveal_panel_line(g_download_index);
  }
  g_string_free(text, TRUE);
}

void spider_show_downloads(void) {
  spider_ui_set_mode(SPIDER_MODE_DOWNLOADS);
  render_downloads();
}

char *spider_download_directory(void) {
  const char *configured = spider_setting_get("downloads.dir", NULL);
  if (configured && configured[0]) {
    char *dir = configured[0] == '~' ? g_build_filename(g_get_home_dir(), configured + 1, NULL)
                                     : g_strdup(configured);
    g_mkdir_with_parents(dir, 0755);
    return dir;
  }
  const char *special = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
  char *dir = special && special[0]
                  ? g_strdup(special)
                  : g_build_filename(g_get_home_dir(), "Downloads", NULL);
  g_mkdir_with_parents(dir, 0755);
  return dir;
}

static char *safe_name(const char *name) {
  if (!name || !name[0] || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
    return g_strdup("download");
  }
  char *copy = g_strdup(name);
  for (char *p = copy; *p; p++) {
    if (*p == '/' || *p == '\\' || *p == '\n' || *p == '\r') {
      *p = '_';
    }
  }
  return copy;
}

static char *unique_path(const char *dir, const char *name) {
  char *path = g_build_filename(dir, name, NULL);
  if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
    return path;
  }
  char *dot = strrchr((char *)name, '.');
  const char *ext = "";
  char stem[512];
  if (dot && dot != name) {
    size_t stem_len = (size_t)(dot - name);
    if (stem_len >= sizeof(stem)) {
      stem_len = sizeof(stem) - 1;
    }
    memcpy(stem, name, stem_len);
    stem[stem_len] = '\0';
    ext = dot;
  } else {
    snprintf(stem, sizeof(stem), "%s", name);
  }
  for (int i = 1; i < 100; i++) {
    g_free(path);
    char *numbered = g_strdup_printf("%s-%d%s", stem, i, ext);
    path = g_build_filename(dir, numbered, NULL);
    g_free(numbered);
    if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
      return path;
    }
  }
  return path;
}

static void forget_download(int index) {
  spider_download_t *item = &g_downloads[index];
  if (item->callback) {
    item->callback->base.release(&item->callback->base);
  }
  g_free(item->name);
  g_free(item->path);
  memmove(&g_downloads[index], &g_downloads[index + 1],
          sizeof(spider_download_t) * (size_t)(g_download_count - index - 1));
  g_download_count--;
  if (g_download_index >= index && g_download_index > 0) {
    g_download_index--;
  }
}

static spider_download_t *download_by_id(uint32_t id) {
  for (int i = 0; i < g_download_count; i++) {
    if (g_downloads[i].id == id) {
      return &g_downloads[i];
    }
  }
  if (g_download_count == SPIDER_DOWNLOAD_MAX) {
    int oldest = 0;
    for (int i = 0; i < g_download_count; i++) {
      if (g_downloads[i].state != 0) {
        oldest = i;
        break;
      }
    }
    forget_download(oldest);
  }
  spider_download_t *item = &g_downloads[g_download_count++];
  memset(item, 0, sizeof(*item));
  item->id = id;
  item->percent = -1;
  return item;
}

void spider_download_start(cef_download_item_t *item,
                           const cef_string_t *suggested_name,
                           cef_before_download_callback_t *callback) {
  if (!item || !callback) {
    return;
  }
  char *suggested = NULL;
  if (suggested_name) {
    suggested = spider_cef_to_utf8(suggested_name);
  } else {
    cef_string_userfree_t raw = item->get_suggested_file_name(item);
    suggested = spider_cef_to_utf8(raw);
    spider_userfree_free(raw);
  }
  char *name = safe_name(suggested);
  g_free(suggested);
  char *dir = spider_download_directory();
  char *path = unique_path(dir, name);
  g_free(dir);
  spider_download_t *row = download_by_id(item->get_id(item));
  spider_set_string(&row->name, name);
  spider_set_string(&row->path, path);
  row->state = 0;
  row->cancel_pending = 0;
  row->finished_reported = 0;
  row->percent = item->get_percent_complete(item);
  {
    cef_string_userfree_t raw_url = item->get_url ? item->get_url(item) : NULL;
    char *url = spider_cef_to_utf8(raw_url);
    spider_userfree_free(raw_url);
    char *chosen = NULL;
    int verdict = spider_lua_emit3("download_started", NULL, url, path, NULL, &chosen);
    g_free(url);
    if (verdict < 0 || chosen) {
      g_download_prompt.callback = NULL;
      callback->base.add_ref(&callback->base);
      g_download_prompt.callback = callback;
      g_download_prompt.id = row->id;
      spider_download_prompt_finish(verdict < 0 ? NULL : chosen);
      g_free(chosen);
      g_free(name);
      g_free(path);
      return;
    }
  }
  if (spider_setting_bool("downloads.prompt", NULL) && !g_download_prompt.callback) {
    callback->base.add_ref(&callback->base);
    g_download_prompt.callback = callback;
    g_download_prompt.id = row->id;
    spider_ui_show_prompt(SPIDER_PROMPT_DOWNLOAD);
    spider_ui_set_entry(path);
    g_free(name);
    g_free(path);
    render_downloads();
    return;
  }
  cef_string_t cef_path = spider_cef_string(path);
  callback->cont(callback, &cef_path, 0);
  cef_string_clear(&cef_path);
  g_free(name);
  g_free(path);
  render_downloads();
}

void spider_download_prompt_finish(const char *path) {
  cef_before_download_callback_t *callback = g_download_prompt.callback;
  if (!callback) {
    return;
  }
  g_download_prompt.callback = NULL;
  spider_download_t *row = download_by_id(g_download_prompt.id);
  char *target = NULL;
  if (path && path[0]) {
    target = path[0] == '~' ? g_build_filename(g_get_home_dir(), path + 1, NULL) : g_strdup(path);
    char *dir = g_path_get_dirname(target);
    g_mkdir_with_parents(dir, 0755);
    g_free(dir);
    spider_set_string(&row->path, target);
  } else {
    target = g_build_filename(g_get_tmp_dir(), "spider-cancelled-download", NULL);
    row->cancel_pending = 1;
  }
  cef_string_t cef_path = spider_cef_string(target);
  callback->cont(callback, &cef_path, 0);
  cef_string_clear(&cef_path);
  callback->base.release(&callback->base);
  g_free(target);
  render_downloads();
}

void spider_download_update(cef_download_item_t *item,
                            cef_download_item_callback_t *callback) {
  if (!item) {
    return;
  }
  spider_download_t *row = download_by_id(item->get_id(item));
  if (!row->name || !row->name[0]) {
    cef_string_userfree_t suggested = item->get_suggested_file_name(item);
    char *name = spider_cef_to_utf8(suggested);
    spider_userfree_free(suggested);
    spider_set_string(&row->name, name);
    g_free(name);
  }
  cef_string_userfree_t full = item->get_full_path(item);
  if (full) {
    char *path = spider_cef_to_utf8(full);
    if (path && path[0]) {
      spider_set_string(&row->path, path);
    }
    g_free(path);
    spider_userfree_free(full);
  }
  row->percent = item->get_percent_complete(item);
  if (item->is_complete(item)) {
    row->state = 1;
  } else if (item->is_canceled(item)) {
    row->state = 2;
  } else {
    row->state = 0;
  }
  if (row->cancel_pending && callback && row->state == 0) {
    row->cancel_pending = 0;
    callback->cancel(callback);
    row->state = 2;
    render_downloads();
    return;
  }
  if (row->state == 1 && !row->finished_reported) {
    row->finished_reported = 1;
    spider_lua_emit("download_finished", NULL, row->path ? row->path : "",
                    row->name ? row->name : "");
  }
  if (row->state == 0 && callback && row->callback != callback) {
    if (row->callback) {
      row->callback->base.release(&row->callback->base);
    }
    callback->base.add_ref(&callback->base);
    row->callback = callback;
  }
  if (row->state != 0 && row->callback) {
    row->callback->base.release(&row->callback->base);
    row->callback = NULL;
  }
  render_downloads();
}

void spider_downloads_move(int delta) {
  if (g_download_count == 0) {
    return;
  }
  g_download_index = (g_download_index + delta + g_download_count) % g_download_count;
  render_downloads();
}

void spider_downloads_open(void) {
  if (g_download_count == 0) {
    return;
  }
  spider_download_t *item = &g_downloads[g_download_index];
  if (item->state != 1 || !item->path || !item->path[0]) {
    spider_ui_flash("not finished");
    return;
  }
  spider_open_with_system(item->path);
}

void spider_list_cancel(void) {
  if (spider_ui()->mode != SPIDER_MODE_DOWNLOADS || g_download_count == 0) {
    return;
  }
  spider_download_t *item = &g_downloads[g_download_index];
  if (item->state != 0 || !item->callback) {
    spider_ui_flash("nothing to cancel");
    return;
  }
  item->callback->cancel(item->callback);
}
