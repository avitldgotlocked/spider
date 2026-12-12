#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { CAPTURE_NONE = 0, CAPTURE_SET, CAPTURE_JUMP };

static int g_capture = CAPTURE_NONE;

typedef struct {
  int id;
  int x;
  int y;
} pending_t;

static pending_t g_pending;

static char *marks_path(void) {
  char *dir = g_build_filename(g_get_user_data_dir(), "spider", "state", NULL);
  g_mkdir_with_parents(dir, 0700);
  char *path = g_build_filename(dir, "marks", NULL);
  g_free(dir);
  return path;
}

static void request_position(spider_client_t *client, char name) {
  if (!client || !client->browser) {
    return;
  }
  char js[256];
  snprintf(js, sizeof(js),
           "console.log('spider:mark\\t%c\\t'+Math.round(window.scrollX)+'\\t'+"
           "Math.round(window.scrollY)+'\\t'+encodeURIComponent(location.href));",
           name);
  spider_exec_js(client->browser, js);
}

static void scroll_to(spider_client_t *client, int x, int y) {
  char js[96];
  snprintf(js, sizeof(js), "window.scrollTo(%d,%d);", x, y);
  spider_exec_js(client ? client->browser : NULL, js);
}

void spider_marks_begin(int jump) {
  g_capture = jump ? CAPTURE_JUMP : CAPTURE_SET;
  spider_ui_flash(jump ? "jump to mark" : "set mark");
}

static int global_lookup(char name, char **url, int *x, int *y) {
  char *path = marks_path();
  char *text = NULL;
  int found = 0;
  if (g_file_get_contents(path, &text, NULL, NULL)) {
    char **lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines[i]; i++) {
      char **f = g_strsplit(lines[i], "\t", 4);
      if (g_strv_length(f) == 4 && f[0][0] == name && !f[0][1]) {
        *x = atoi(f[1]);
        *y = atoi(f[2]);
        *url = g_strdup(f[3]);
        found = 1;
      }
      g_strfreev(f);
    }
    g_strfreev(lines);
    g_free(text);
  }
  g_free(path);
  return found;
}

static void global_store(char name, int x, int y, const char *url) {
  char *path = marks_path();
  char *text = NULL;
  GString *out = g_string_new("");
  if (g_file_get_contents(path, &text, NULL, NULL)) {
    char **lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines[i]; i++) {
      if (!lines[i][0] || (lines[i][0] == name && lines[i][1] == '\t')) {
        continue;
      }
      g_string_append_printf(out, "%s\n", lines[i]);
    }
    g_strfreev(lines);
    g_free(text);
  }
  g_string_append_printf(out, "%c\t%d\t%d\t%s\n", name, x, y, url);
  g_file_set_contents(path, out->str, (gssize)out->len, NULL);
  g_string_free(out, TRUE);
  g_free(path);
}

static void jump(spider_client_t *client, char name) {
  if (!client) {
    return;
  }
  if (name == '\'' || name == '`') {
    if (!(client->marks_set & (1u << 26))) {
      spider_ui_flash("no previous position");
      return;
    }
    int x = client->last_x;
    int y = client->last_y;
    request_position(client, '\'');
    scroll_to(client, x, y);
    return;
  }
  if (name >= 'a' && name <= 'z') {
    int i = name - 'a';
    if (!(client->marks_set & (1u << i))) {
      spider_ui_flash("mark not set");
      return;
    }
    request_position(client, '\'');
    scroll_to(client, client->marks_x[i], client->marks_y[i]);
    return;
  }
  if (name >= 'A' && name <= 'Z') {
    char *url = NULL;
    int x = 0;
    int y = 0;
    if (!global_lookup(name, &url, &x, &y)) {
      spider_ui_flash("mark not set");
      return;
    }
    request_position(client, '\'');
    if (client->url && strcmp(client->url, url) == 0) {
      scroll_to(client, x, y);
    } else {
      g_pending.id = client->id;
      g_pending.x = x;
      g_pending.y = y;
      spider_open_url(client, url);
    }
    g_free(url);
    return;
  }
  spider_ui_flash("marks are a-z, A-Z or '");
}

int spider_marks_capture_key(spider_client_t *client, const char *token) {
  if (g_capture == CAPTURE_NONE) {
    return 0;
  }
  int mode = g_capture;
  g_capture = CAPTURE_NONE;
  if (strcmp(token, "escape") == 0) {
    spider_ui_flash("");
    return 1;
  }
  if (strlen(token) != 1) {
    spider_ui_flash("bad mark");
    return 1;
  }
  char name = token[0];
  if (mode == CAPTURE_SET) {
    if (!((name >= 'a' && name <= 'z') || (name >= 'A' && name <= 'Z'))) {
      spider_ui_flash("marks are a-z or A-Z");
      return 1;
    }
    request_position(client, name);
  } else {
    jump(client, name);
  }
  return 1;
}

int spider_marks_message(spider_client_t *client, const char *message) {
  if (!g_str_has_prefix(message, "spider:mark\t") || !client) {
    return 0;
  }
  char **f = g_strsplit(message + strlen("spider:mark\t"), "\t", 4);
  if (g_strv_length(f) == 4 && f[0][0] && !f[0][1]) {
    char name = f[0][0];
    int x = atoi(f[1]);
    int y = atoi(f[2]);
    if (name == '\'') {
      client->last_x = x;
      client->last_y = y;
      client->marks_set |= 1u << 26;
    } else if (name >= 'a' && name <= 'z') {
      client->marks_x[name - 'a'] = x;
      client->marks_y[name - 'a'] = y;
      client->marks_set |= 1u << (name - 'a');
      char msg[32];
      snprintf(msg, sizeof(msg), "mark %c set", name);
      spider_ui_flash(msg);
    } else if (name >= 'A' && name <= 'Z') {
      char *url = g_uri_unescape_string(f[3], NULL);
      global_store(name, x, y, url ? url : "");
      g_free(url);
      char msg[32];
      snprintf(msg, sizeof(msg), "mark %c set", name);
      spider_ui_flash(msg);
    }
  }
  g_strfreev(f);
  return 1;
}

void spider_marks_load_end(spider_client_t *client) {
  if (client && g_pending.id && g_pending.id == client->id) {
    scroll_to(client, g_pending.x, g_pending.y);
    g_pending.id = 0;
  }
}
