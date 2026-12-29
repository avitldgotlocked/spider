#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static GPtrArray *g_commands = NULL;
static char *g_last_line = NULL;
static int g_last_count = 0;

static int compare_commands(gconstpointer a, gconstpointer b) {
  const spider_cmd_t *x = *(const spider_cmd_t *const *)a;
  const spider_cmd_t *y = *(const spider_cmd_t *const *)b;
  return strcmp(x->name, y->name);
}

static void free_command(gpointer data) {
  spider_cmd_t *cmd = data;
  if (cmd->destroy) {
    cmd->destroy(cmd->data);
  }
  g_free((char *)cmd->name);
  g_free((char *)cmd->help);
  g_free(cmd);
}

static int count_or(int count, int fallback) {
  return count > 0 ? count : fallback;
}

static int parse_int(const char *text, int fallback) {
  if (!text || !text[0]) {
    return fallback;
  }
  return atoi(text);
}

static void cmd_quit(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)count, (void)data;
  spider_request_quit();
}

static void cmd_home(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)count, (void)data;
  if (c) {
    spider_open_url(c, spider_config_home());
  }
}

static void cmd_back(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)data;
  for (int i = 0; i < count_or(count, 1); i++) {
    spider_history(c, 0);
  }
}

static void cmd_forward(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)data;
  for (int i = 0; i < count_or(count, 1); i++) {
    spider_history(c, 1);
  }
}

static void cmd_history(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)count, (void)data;
  spider_history_show();
}

static void cmd_session_save(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)count, (void)data;
  spider_session_save();
  spider_ui_flash("session saved");
}

static void cmd_session_load(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)count, (void)data;
  if (!spider_session_restore(1)) {
    spider_ui_flash("no session");
  }
}

static void cmd_set(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)count, (void)data;
  spider_config_command(arg);
}

static const char *save_flag(const char *arg, int *save) {
  *save = 0;
  if (g_str_has_prefix(arg, "-s ") || g_str_has_prefix(arg, "--save ")) {
    *save = 1;
    arg = strchr(arg, ' ');
    while (*arg == ' ') {
      arg++;
    }
  }
  return arg;
}

static void cmd_bind(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)count, (void)data;
  int save = 0;
  arg = save_flag(arg, &save);
  char *buf = NULL;
  char *mode = NULL;
  char *keys = NULL;
  char *command = NULL;
  if (!spider_bind_parse(arg, &buf, &mode, &keys, &command) || !command) {
    spider_ui_flash("bind [-s] [MODE:] KEYS COMMAND  (quote chords: \"g t\")");
    g_free(buf);
    return;
  }
  int ok = save ? spider_bind_set_saved(mode, keys, command)
                : spider_bind_set_mode(mode, keys, command, NULL);
  g_free(buf);
  if (!ok) {
    spider_ui_flash("unknown mode");
    return;
  }
  if (save) {
    spider_config_save();
  }
  spider_ui_flash(save ? "bound (saved)" : "bound");
}

static void cmd_unbind(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)count, (void)data;
  int save = 0;
  arg = save_flag(arg, &save);
  char *buf = NULL;
  char *mode = NULL;
  char *keys = NULL;
  char *command = NULL;
  if (!spider_bind_parse(arg, &buf, &mode, &keys, &command)) {
    spider_ui_flash("unbind [-s] [MODE:] KEYS");
    g_free(buf);
    return;
  }
  int ok = save ? spider_unbind_saved(mode, keys) : spider_unbind_mode(mode, keys);
  g_free(buf);
  if (!ok) {
    spider_ui_flash("unknown mode");
    return;
  }
  if (save) {
    spider_config_save();
  }
  spider_ui_flash(save ? "unbound (saved)" : "unbound");
}

typedef enum { TARGET_CURRENT, TARGET_TAB, TARGET_BACKGROUND, TARGET_PRIVATE } target_t;

static const char *parse_target(const char *arg, target_t *target) {
  while (arg && arg[0] == '-' && arg[1]) {
    const char *end = strchr(arg, ' ');
    size_t len = end ? (size_t)(end - arg) : strlen(arg);
    if ((len == 2 && arg[1] == 't') || (len == 5 && !strncmp(arg, "--tab", 5)) ||
        (len == 2 && arg[1] == 'w') || (len == 8 && !strncmp(arg, "--window", 8))) {
      *target = TARGET_TAB;
    } else if ((len == 2 && arg[1] == 'b') || (len == 4 && !strncmp(arg, "--bg", 4))) {
      *target = TARGET_BACKGROUND;
    } else if ((len == 2 && arg[1] == 'p') || (len == 9 && !strncmp(arg, "--private", 9))) {
      *target = TARGET_PRIVATE;
    } else {
      break;
    }
    arg += len;
    while (*arg == ' ') {
      arg++;
    }
  }
  return arg ? arg : "";
}

static void open_target(spider_client_t *c, const char *text, target_t target) {
  char url[8192];
  spider_normalize_url(text && text[0] ? text : "", url, sizeof(url));
  if (target == TARGET_CURRENT && c) {
    spider_open_url(c, text && text[0] ? text : spider_config_home());
    return;
  }
  if (spider_should_open_external(url)) {
    spider_open_external(url);
    return;
  }
  spider_client_t *before = spider_tab_active();
  if (target == TARGET_PRIVATE) {
    spider_tab_create_private(url);
  } else {
    spider_tab_create(url);
  }
  if (target == TARGET_BACKGROUND && before) {
    spider_tab_select(spider_tab_index(before));
  }
}

static void cmd_open(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count, (void)data;
  target_t target = TARGET_CURRENT;
  arg = parse_target(arg, &target);
  open_target(c, arg, target);
}

static void cmd_tab_open(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count, (void)data;
  target_t target = TARGET_TAB;
  arg = parse_target(arg, &target);
  if (target == TARGET_CURRENT) {
    target = TARGET_TAB;
  }
  open_target(c, arg, target);
}

static void cmd_tab_private(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count, (void)data;
  open_target(c, arg, TARGET_PRIVATE);
}

static void cmd_open_clipboard(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count, (void)data;
  target_t target = TARGET_CURRENT;
  arg = parse_target(arg, &target);
  int primary = strstr(arg, "primary") != NULL;
  char *text = primary ? SDL_GetPrimarySelectionText() : SDL_GetClipboardText();
  if (!text || !text[0]) {
    spider_ui_flash("clipboard is empty");
  } else {
    char *line = g_strdup(text);
    g_strstrip(line);
    char *nl = strchr(line, '\n');
    if (nl) {
      *nl = '\0';
    }
    open_target(c, line, target);
    g_free(line);
  }
  SDL_free(text);
}

static void cmd_prompt(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)count;
  spider_prompt_t prompt = (spider_prompt_t)GPOINTER_TO_INT(data);
  spider_ui_show_prompt(prompt);
  if (prompt == SPIDER_PROMPT_CURRENT && c && c->url) {
    spider_ui_set_entry(c->url);
  }
}

static void cmd_reload(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)count, (void)data;
  spider_reload(c);
}

static void cmd_reload_bypass(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)count, (void)data;
  spider_reload_bypass(c);
}

static void cmd_stop(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)count, (void)data;
  spider_leave_mode(c);
}

static void cmd_update(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)count, (void)data;
  spider_update_command(c);
}

static void cmd_tab_sleep(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)data;
  int index = count > 0 ? count - 1 : -1;
  if (index < 0 && arg && arg[0]) {
    index = atoi(arg) - 1;
  }
  int asked = spider_tabs_sleep_now(index);
  spider_ui_flash(asked ? "putting tabs to sleep" : "no tab can sleep now");
}

static void cmd_import_bookmarks(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)count, (void)data;
  spider_import_bookmarks(arg);
}

static void cmd_import_logins(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)count, (void)data;
  spider_import_logins(arg);
}

static void cmd_bookmark_delete(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count, (void)data;
  spider_bookmark_delete(c, arg);
}

static void cmd_bookmark_add(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)count, (void)data;
  spider_bookmark_add(c);
}

static void cmd_downloads(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)count, (void)data;
  spider_show_downloads();
}

static void cmd_help(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)count, (void)data;
  spider_show_help();
}

static void cmd_insert(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)count, (void)data;
  spider_ui_set_mode(SPIDER_MODE_INSERT);
}

static void cmd_edit(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)count, (void)data;
  spider_edit_field(c);
}

static void cmd_tab_next(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)data;
  spider_tab_step(count_or(count, 1));
}

static void cmd_tab_prev(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)data;
  spider_tab_step(-count_or(count, 1));
}

static void cmd_tab_undo(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)data;
  for (int i = 0; i < count_or(count, 1); i++) {
    spider_reopen_tab();
  }
}

static void cmd_tab(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)data;
  spider_tab_goto(arg[0] ? parse_int(arg, 0) : count);
}

static void cmd_buffer(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)data;
  int numeric = arg[0] != '\0';
  for (const char *p = arg; *p; p++) {
    if (!g_ascii_isdigit(*p)) {
      numeric = 0;
    }
  }
  if (numeric || (!arg[0] && count > 0)) {
    spider_tab_goto(numeric ? atoi(arg) : count);
  } else {
    spider_buffer(arg);
  }
}

static void cmd_scroll(spider_client_t *c, const char *arg, int count, void *data) {
  (void)data;
  int dx = 0;
  int dy = 0;
  sscanf(arg, "%d %d", &dx, &dy);
  int n = count_or(count, 1);
  spider_scroll(c, dx * n, dy * n);
}

static void cmd_scroll_page(spider_client_t *c, const char *arg, int count, void *data) {
  (void)data;
  int down = parse_int(arg, 1) >= 0;
  for (int i = 0; i < count_or(count, 1); i++) {
    spider_page(c, down);
  }
}

static void cmd_scroll_end(spider_client_t *c, const char *arg, int count, void *data) {
  (void)data;
  if (count > 0) {
    spider_scroll_percent(c, count > 100 ? 100 : count);
    return;
  }
  spider_scroll_edge(c, strcmp(arg, "bottom") == 0);
}

static void cmd_scroll_percent(spider_client_t *c, const char *arg, int count, void *data) {
  (void)data;
  int percent = arg[0] ? parse_int(arg, 0) : count_or(count, 0);
  spider_scroll_percent(c, percent < 0 ? 0 : percent > 100 ? 100 : percent);
}

static void cmd_zoom(spider_client_t *c, const char *arg, int count, void *data) {
  (void)data;
  if (!arg[0]) {
    spider_zoom(c, 0);
  } else if (strchr(arg, ' ')) {
    char set[1024];
    snprintf(set, sizeof(set), "zoom %s", arg);
    spider_config_command(set);
  } else {
    int dir = atoi(arg);
    int n = dir == 0 ? 1 : count_or(count, 1);
    for (int i = 0; i < n; i++) {
      spider_zoom(c, dir);
    }
  }
}

static void cmd_zoom_step(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg;
  int dir = GPOINTER_TO_INT(data);
  int n = dir == 0 ? 1 : count_or(count, 1);
  for (int i = 0; i < n; i++) {
    spider_zoom(c, dir);
  }
}

static void cmd_login(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count, (void)data;
  spider_save_login(c, arg);
}

static void cmd_password_fill(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)count, (void)data;
  spider_password_fill(c);
}

static void cmd_find(spider_client_t *c, const char *arg, int count, void *data) {
  (void)data;
  if (arg[0]) {
    spider_find(c, arg, 0);
  } else if (spider_ui()->find_text[0]) {
    for (int i = 0; i < count_or(count, 1); i++) {
      spider_find(c, NULL, 1);
    }
  } else {
    spider_ui_show_prompt(SPIDER_PROMPT_FIND);
  }
}

static void cmd_find_prev(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)data;
  for (int i = 0; i < count_or(count, 1); i++) {
    spider_find_prev(c);
  }
}

static void cmd_hint(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count;
  (void)arg;
  spider_hints_start_action(c, (const char *)data);
}

static void cmd_quickmark(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)count, (void)data;
  spider_quickmark_open(arg);
}

static void cmd_quickmark_save(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)count, (void)data;
  spider_quickmark_save(arg);
}

static void cmd_adblock(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)count, (void)data;
  spider_adblock_toggle();
}

static void cmd_adblock_update(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)count, (void)data;
  spider_adblock_update();
}

static void cmd_repeat_last(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)data;
  if (!g_last_line) {
    spider_ui_flash("nothing to repeat");
    return;
  }
  char *line = g_strdup(g_last_line);
  spider_run_command_count(c, line, count > 0 ? count : g_last_count);
  g_free(line);
}

static void cmd_repeat(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count, (void)data;
  char *end = NULL;
  long times = strtol(arg, &end, 10);
  if (end == arg || times <= 0) {
    spider_ui_flash("repeat N COMMAND");
    return;
  }
  while (*end == ' ') {
    end++;
  }
  if (times > 1000) {
    times = 1000;
  }
  for (long i = 0; i < times; i++) {
    spider_run_command(c, end);
  }
}

typedef struct {
  char *line;
} later_t;

static gboolean later_fire(gpointer data) {
  later_t *later = data;
  spider_run_command(spider_tab_active(), later->line);
  g_free(later->line);
  g_free(later);
  return G_SOURCE_REMOVE;
}

static void cmd_later(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)count, (void)data;
  char *end = NULL;
  long ms = strtol(arg, &end, 10);
  if (end == arg || ms < 0) {
    spider_ui_flash("later MS COMMAND");
    return;
  }
  while (*end == ' ') {
    end++;
  }
  later_t *later = g_new0(later_t, 1);
  later->line = g_strdup(end);
  g_timeout_add((guint)ms, later_fire, later);
}

static void cmd_tab_focus(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)data;
  if (strcmp(arg, "last") == 0) {
    spider_tab_focus_last();
    return;
  }
  int n = arg[0] ? atoi(arg) : count;
  if (n < 0) {
    n = spider_tab_count() + n + 1;
  }
  if (n > 0) {
    spider_tab_goto(n);
  } else {
    spider_tab_step(1);
  }
}

static void cmd_tab_focus_last(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)count, (void)data;
  spider_tab_focus_last();
}

static void cmd_tab_move(spider_client_t *c, const char *arg, int count, void *data) {
  (void)data;
  if (!c) {
    return;
  }
  int from = spider_tab_index(c);
  int to = spider_tab_count() - 1;
  if (arg[0] == '+' || arg[0] == '-') {
    to = from + atoi(arg) * (count > 0 ? count : 1);
  } else if (strcmp(arg, "start") == 0) {
    to = 0;
  } else if (arg[0]) {
    to = strcmp(arg, "end") == 0 ? spider_tab_count() - 1 : atoi(arg) - 1;
  } else if (count > 0) {
    to = count - 1;
  }
  spider_tab_move(c, to);
}

static void cmd_tab_clone(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count, (void)data;
  if (!c || !c->url) {
    return;
  }
  target_t target = TARGET_TAB;
  parse_target(arg, &target);
  spider_client_t *before = spider_tab_active();
  spider_client_t *tab = c->is_private ? spider_tab_create_private(c->url)
                                       : spider_tab_create_at(c->url, spider_tab_index(c) + 1);
  (void)tab;
  if (target == TARGET_BACKGROUND && before) {
    spider_tab_select(spider_tab_index(before));
  }
}

static void cmd_tab_pin(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)data;
  if (count > 0) {
    c = spider_tab_at(count - 1);
  }
  if (!c) {
    return;
  }
  c->pinned = !c->pinned;
  if (c->pinned) {
    int index = 0;
    while (index < spider_tab_count() && spider_tab_at(index)->pinned &&
           spider_tab_at(index) != c) {
      index++;
    }
    spider_tab_move(c, index);
  }
  spider_session_save();
  spider_ui_flash(c->pinned ? "pinned" : "unpinned");
  spider_ui_refresh();
}

static void cmd_tab_mute(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)data;
  if (count > 0) {
    c = spider_tab_at(count - 1);
  }
  spider_tab_mute(c);
}

static void cmd_tab_only(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)count, (void)data;
  spider_tab_only(c);
}

static void cmd_tab_close_flags(spider_client_t *c, const char *arg, int count, void *data) {
  (void)data;
  if (count > 0) {
    c = spider_tab_at(count - 1);
  }
  if (strcmp(arg, "-f") == 0 || strcmp(arg, "--force") == 0) {
    spider_tab_close_forced(c);
  } else {
    spider_tab_close(c);
  }
}

static void cmd_yank_what(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count, (void)data;
  if (!c) {
    return;
  }
  int primary = strstr(arg, "primary") != NULL || strstr(arg, "-s") != NULL;
  const char *url = c->url ? c->url : "";
  char *text = NULL;
  if (g_str_has_prefix(arg, "title")) {
    text = g_strdup(c->title ? c->title : "");
  } else if (g_str_has_prefix(arg, "domain")) {
    GUri *uri = g_uri_parse(url, G_URI_FLAGS_PARSE_RELAXED, NULL);
    if (uri) {
      int port = g_uri_get_port(uri);
      text = port > 0 ? g_strdup_printf("%s://%s:%d", g_uri_get_scheme(uri), g_uri_get_host(uri),
                                        port)
                      : g_strdup_printf("%s://%s", g_uri_get_scheme(uri), g_uri_get_host(uri));
      g_uri_unref(uri);
    }
  } else if (g_str_has_prefix(arg, "markdown")) {
    text = g_strdup_printf("[%s](%s)", c->title ? c->title : url, url);
  } else if (g_str_has_prefix(arg, "selection")) {
    spider_caret_yank(c, primary);
    return;
  } else {
    text = g_strdup(url);
  }
  if (!text) {
    return;
  }
  if (primary) {
    SDL_SetPrimarySelectionText(text);
  } else {
    SDL_SetClipboardText(text);
  }
  char msg[160];
  snprintf(msg, sizeof(msg), "copied%s: %.100s", primary ? " to primary" : "", text);
  spider_ui_flash(msg);
  g_free(text);
}

char *spider_url_navigate(const char *url, const char *how, int count) {
  if (!url || !how) {
    return NULL;
  }
  int n = count > 0 ? count : 1;
  if (strcmp(how, "increment") == 0 || strcmp(how, "decrement") == 0) {
    const char *end = NULL;
    const char *start = NULL;
    for (const char *p = url + strlen(url); p > url; p--) {
      if (g_ascii_isdigit(p[-1])) {
        end = p;
        start = p - 1;
        while (start > url && g_ascii_isdigit(start[-1])) {
          start--;
        }
        break;
      }
    }
    if (!start) {
      return NULL;
    }
    long value = strtol(start, NULL, 10) + (strcmp(how, "increment") == 0 ? n : -n);
    if (value < 0) {
      value = 0;
    }
    int width = start[0] == '0' ? (int)(end - start) : 0;
    return g_strdup_printf("%.*s%0*ld%s", (int)(start - url), url, width, value, end);
  }
  GUri *uri = g_uri_parse(url, G_URI_FLAGS_PARSE_RELAXED, NULL);
  if (!uri || !g_uri_get_host(uri)) {
    if (uri) {
      g_uri_unref(uri);
    }
    return NULL;
  }
  char *path = g_strdup(strcmp(how, "root") == 0 ? "/" : g_uri_get_path(uri));
  if (strcmp(how, "up") == 0) {
    for (int i = 0; i < n; i++) {
      size_t len = strlen(path);
      while (len > 1 && path[len - 1] == '/') {
        path[--len] = '\0';
      }
      char *slash = strrchr(path, '/');
      if (!slash || slash == path) {
        g_free(path);
        path = g_strdup("/");
        break;
      }
      slash[1] = '\0';
    }
  }
  GUri *next = g_uri_build(G_URI_FLAGS_NONE, g_uri_get_scheme(uri), g_uri_get_userinfo(uri),
                           g_uri_get_host(uri), g_uri_get_port(uri), path, NULL, NULL);
  char *out = g_uri_to_string(next);
  g_uri_unref(next);
  g_uri_unref(uri);
  g_free(path);
  return out;
}

static void cmd_navigate(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg;
  if (!c || !c->url) {
    return;
  }
  char *next = spider_url_navigate(c->url, data, count);
  if (!next) {
    spider_ui_flash("cannot navigate there");
    return;
  }
  spider_open_url(c, next);
  g_free(next);
}

static void cmd_caret(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count, (void)data;
  spider_caret_enter(c, strcmp(arg, "line") == 0);
}

static void cmd_caret_move(spider_client_t *c, const char *arg, int count, void *data) {
  (void)data;
  char dir[32] = "";
  char gran[32] = "";
  sscanf(arg, "%31s %31s", dir, gran);
  spider_caret_move(c, dir, gran, count);
}

static void cmd_caret_toggle(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count, (void)data;
  spider_caret_toggle(c, strcmp(arg, "line") == 0);
}

static void cmd_caret_swap(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)count, (void)data;
  spider_caret_swap(c);
}

static void cmd_caret_yank(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count, (void)data;
  spider_caret_yank(c, strstr(arg, "primary") != NULL);
}

static void cmd_caret_follow(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)count, (void)data;
  spider_caret_follow(c);
}

static void cmd_passthrough(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)count, (void)data;
  spider_ui_set_mode(SPIDER_MODE_PASSTHROUGH);
  spider_ui_flash("passthrough: shift-escape leaves");
}

static void cmd_mark(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count;
  int jump = GPOINTER_TO_INT(data);
  if (arg[0] && !arg[1]) {
    char token[2] = {arg[0], '\0'};
    spider_marks_begin(jump);
    spider_marks_capture_key(c, token);
    return;
  }
  spider_marks_begin(jump);
}

enum { EDIT_COPY, EDIT_PASTE };

static void cmd_edit_action(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)count;
  if (!c || !c->browser) {
    return;
  }
  cef_frame_t *frame = c->browser->get_focused_frame(c->browser);
  if (!frame) {
    frame = c->browser->get_main_frame(c->browser);
  }
  if (!frame) {
    return;
  }
  switch (GPOINTER_TO_INT(data)) {
  case EDIT_COPY:
    frame->copy(frame);
    break;
  case EDIT_PASTE:
    frame->paste(frame);
    break;
  }
  frame->base.release(&frame->base);
}

static void cmd_view_source(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)count, (void)data;
  if (!c || !c->url || !c->url[0]) {
    return;
  }
  if (g_str_has_prefix(c->url, "view-source:")) {
    spider_open_url(c, c->url + strlen("view-source:"));
    return;
  }
  char *url = g_strdup_printf("view-source:%s", c->url);
  if (c->is_private) {
    spider_tab_create_private(url);
  } else {
    spider_tab_create_at(url, spider_tab_index(c) + 1);
  }
  g_free(url);
}

static void cmd_devtools(spider_client_t *c, const char *arg, int count, void *data) {
  (void)arg, (void)count, (void)data;
  spider_tab_devtools(c, 1, -1, -1);
}

static void cmd_print(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count, (void)data;
  spider_print_pdf(c, arg);
}

static void cmd_spawn(spider_client_t *c, const char *arg, int count, void *data) {
  (void)data;
  spider_spawn_count(c, arg, count);
}

static void cmd_hint_spawn(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count, (void)data;
  if (!arg[0]) {
    spider_ui_flash("hint-spawn COMMAND ({hint-url} is the link)");
    return;
  }
  spider_hints_set_spawn(arg);
  spider_hints_start_action(c, "hint-spawn");
}

static void cmd_config_edit(spider_client_t *c, const char *arg, int count, void *data);

static void cmd_lua(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)count, (void)data;
  spider_lua_run_string(arg, "=:lua");
}

static void cmd_luafile(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)count, (void)data;
  char *path = arg[0] == '~' ? g_build_filename(g_get_home_dir(), arg + 1, NULL) : g_strdup(arg);
  if (spider_lua_run_file(path)) {
    spider_ui_flash("lua file ran");
  }
  g_free(path);
}

static void cmd_config_source(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)count, (void)data;
  spider_config_source();
}

static void cmd_messages(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)count, (void)data;
  spider_show_messages();
}

static void show_panel_text(char *text) {
  spider_ui_set_mode(SPIDER_MODE_HELP);
  spider_ui_set_panel(text);
  g_free(text);
}

static void cmd_rules(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)count, (void)data;
  show_panel_text(spider_rules_text());
}

static void cmd_adblock_lists(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)count, (void)data;
  show_panel_text(spider_adblock_lists_text());
}

static void cmd_adblock_allow(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count, (void)data;
  int save = 0;
  arg = save_flag(arg, &save);
  char *host = NULL;
  if (arg[0]) {
    host = g_strdup(arg);
  } else if (c && c->url) {
    GUri *uri = g_uri_parse(c->url, G_URI_FLAGS_PARSE_RELAXED, NULL);
    if (uri && g_uri_get_host(uri)) {
      host = g_strdup(g_uri_get_host(uri));
    }
    if (uri) {
      g_uri_unref(uri);
    }
  }
  if (!host || !host[0]) {
    spider_ui_flash("adblock-allow [-s] [HOST]");
    g_free(host);
    return;
  }
  int allowed = spider_setting_bool("adblock.allow", host);
  spider_setting_set("adblock.allow", host, allowed ? "false" : "true",
                     save ? SPIDER_LAYER_SAVED : SPIDER_LAYER_SESSION);
  if (save) {
    spider_config_save();
  }
  char msg[300];
  snprintf(msg, sizeof(msg), "adblock %s on %s (reload to apply)", allowed ? "on" : "off", host);
  spider_ui_flash(msg);
  g_free(host);
}

static void cmd_mode(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count, (void)data;
  if (!arg[0] || strcmp(arg, "normal") == 0) {
    spider_leave_mode(c);
  } else if (strcmp(arg, "insert") == 0) {
    spider_ui_set_mode(SPIDER_MODE_INSERT);
  } else if (strcmp(arg, "caret") == 0) {
    spider_caret_enter(c, 0);
  } else if (strcmp(arg, "passthrough") == 0) {
    spider_ui_set_mode(SPIDER_MODE_PASSTHROUGH);
  } else {
    int id = spider_bind_mode_from_name(arg);
    if (id < SPIDER_BIND_BUILTIN_COUNT) {
      spider_ui_flash("unknown mode");
      return;
    }
    spider_ui_enter_custom_mode(id);
  }
}

static void cmd_screenshot(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)count, (void)data;
  char *path = NULL;
  if (arg[0]) {
    path = arg[0] == '~' ? g_build_filename(g_get_home_dir(), arg + 1, NULL) : g_strdup(arg);
  } else {
    char *name = g_strdup_printf("spider-%ld.png", (long)time(NULL));
    const char *pictures = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
    path = g_build_filename(pictures ? pictures : g_get_home_dir(), name, NULL);
    g_free(name);
  }
  char err[256] = "";
  char msg[600];
  if (spider_ui_screenshot(path, err, sizeof(err))) {
    snprintf(msg, sizeof(msg), "saved %s", path);
  } else {
    snprintf(msg, sizeof(msg), "screenshot failed: %s", err);
  }
  spider_ui_flash(msg);
  g_free(path);
}

static void cmd_debug_click(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)count, (void)data;
  int x = 0;
  int y = 0;
  char which[16] = "left";
  if (sscanf(arg, "%d %d %15s", &x, &y, which) < 2) {
    spider_ui_flash("debug-click X Y [left|right]");
    return;
  }
  spider_ui_debug_click(x, y, strcmp(which, "right") == 0);
}

static void cmd_debug_perf(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)count, (void)data;
  spider_perf_toggle();
}

static void cmd_settings_page(spider_client_t *c, const char *arg, int count, void *data) {
  (void)count, (void)data;
  char *section = g_strstrip(g_strdup(arg ? arg : ""));
  spider_settings_page_open(c, section);
  g_free(section);
}

static void cmd_plugins(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)count, (void)data;
  char *text = spider_plugins_text();
  spider_ui_set_mode(SPIDER_MODE_HELP);
  spider_ui_set_panel(text);
  g_free(text);
}

static void cmd_plugin_action(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)count;
  char *id = g_strstrip(g_strdup(arg ? arg : ""));
  spider_plugin_request(data, id);
  g_free(id);
}

static void cmd_plugin_install(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)count, (void)data;
  spider_plugin_install(arg);
}

static void cmd_theme(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)count, (void)data;
  char *name = g_strstrip(g_strdup(arg ? arg : ""));
  if (!name[0]) {
    char *text = spider_themes_text();
    spider_ui_set_mode(SPIDER_MODE_HELP);
    spider_ui_set_panel(text);
    g_free(text);
  } else if (strcmp(name, "none") != 0 && !spider_theme_exists(name)) {
    char msg[256];
    snprintf(msg, sizeof(msg), "no theme %s", name);
    spider_ui_flash(msg);
  } else {
    spider_setting_set("theme", NULL, strcmp(name, "none") == 0 ? NULL : name, SPIDER_LAYER_SAVED);
    spider_config_save();
  }
  g_free(name);
}

static void config_edit_done(GPid pid, gint status, gpointer data) {
  (void)status;
  (void)data;
  g_spawn_close_pid(pid);
  spider_config_source();
}

static void startpage_edit_done(GPid pid, gint status, gpointer data) {
  (void)status, (void)data;
  g_spawn_close_pid(pid);
  spider_ui_flash("start page saved: new tabs use it");
}

static void cmd_startpage_edit(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)arg, (void)count, (void)data;
  char *path = spider_startpage_template_path();
  if (!path) {
    char *dir = g_build_filename(g_get_user_config_dir(), "spider", NULL);
    g_mkdir_with_parents(dir, 0700);
    path = g_build_filename(dir, "startpage.html", NULL);
    g_free(dir);
    if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
      g_file_set_contents(path, spider_startpage_starter(), -1, NULL);
    }
  }
  GPid pid = spider_editor_spawn(path);
  if (pid) {
    g_child_watch_add(pid, startpage_edit_done, NULL);
  }
  g_free(path);
}

static void cmd_config_edit(spider_client_t *c, const char *arg, int count, void *data) {
  (void)c, (void)count, (void)data;
  const char *name =
      strcmp(arg, "config") == 0 || strcmp(arg, "settings") == 0 ? "settings.lua" : "init.lua";
  char *dir = g_build_filename(g_get_user_config_dir(), "spider", NULL);
  g_mkdir_with_parents(dir, 0700);
  char *path = g_build_filename(dir, name, NULL);
  g_free(dir);
  if (!g_file_test(path, G_FILE_TEST_EXISTS) && strcmp(name, "init.lua") == 0) {
    g_file_set_contents(path,
                        "-- spider init.lua: runs after ~/.config/spider/config.\n"
                        "-- :config-source reloads it. See README for the spider.* API.\n",
                        -1, NULL);
  }
  GPid pid = spider_editor_spawn(path);
  if (pid) {
    g_child_watch_add(pid, config_edit_done, NULL);
  }
  g_free(path);
}

static void add(const char *name, spider_cmd_fn fn, const char *help, int flags, void *data) {
  spider_command_register(name, fn, help, flags, data, NULL);
}

static void register_builtins(void) {
  const int R = SPIDER_CMD_REPEATABLE;
  add("q", cmd_quit, "Quit.", 0, NULL);
  add("quit", cmd_quit, "Quit.", 0, NULL);
  add("home", cmd_home, "Open the home page.", 0, NULL);
  add("back", cmd_back, "Go back [count] pages.", R, NULL);
  add("forward", cmd_forward, "Go forward [count] pages.", R, NULL);
  add("history", cmd_history, "Show history.", 0, NULL);
  add("copy", cmd_edit_action, "Copy the selected text.", 0, GINT_TO_POINTER(EDIT_COPY));
  add("paste", cmd_edit_action, "Paste into the focused field.", 0, GINT_TO_POINTER(EDIT_PASTE));
  add("session-save", cmd_session_save, "Save the session.", 0, NULL);
  add("session-load", cmd_session_load, "Restore the saved session.", 0, NULL);
  add("session-restore", cmd_session_load, "Restore the saved session.", 0, NULL);
  add("set", cmd_set, "Show or change a setting.", 0, NULL);
  add("bind", cmd_bind, "bind [-s] [MODE:] KEYS COMMAND (-s saves to config)", 0, NULL);
  add("unbind", cmd_unbind, "unbind [-s] [MODE:] KEYS", 0, NULL);
  add("tab-close", cmd_tab_close_flags, "Close this tab, or tab [count]; -f closes pinned.", R,
      NULL);
  add("open", cmd_open, "Open a URL or search.", 0, NULL);
  add("o", cmd_open, "Open a URL or search.", 0, NULL);
  add("tab-open", cmd_tab_open, "Open a URL in a new tab.", 0, NULL);
  add("tabopen", cmd_tab_open, "Open a URL in a new tab.", 0, NULL);
  add("t", cmd_tab_open, "Open a URL in a new tab.", 0, NULL);
  add("prompt-open", cmd_prompt, "Prompt for a URL.", 0, GINT_TO_POINTER(SPIDER_PROMPT_OPEN));
  add("prompt-tab", cmd_prompt, "Prompt for a URL in a new tab.", 0,
      GINT_TO_POINTER(SPIDER_PROMPT_TAB));
  add("prompt-find", cmd_prompt, "Prompt for find text.", 0, GINT_TO_POINTER(SPIDER_PROMPT_FIND));
  add("prompt-command", cmd_prompt, "Prompt for a command.", 0,
      GINT_TO_POINTER(SPIDER_PROMPT_COMMAND));
  add("prompt-bookmark", cmd_prompt, "Pick a bookmark.", 0,
      GINT_TO_POINTER(SPIDER_PROMPT_BOOKMARK));
  add("prompt-quickmark", cmd_prompt, "Prompt for a quickmark name.", 0,
      GINT_TO_POINTER(SPIDER_PROMPT_QUICKMARK));
  add("prompt-current", cmd_prompt, "Edit the current URL.", 0,
      GINT_TO_POINTER(SPIDER_PROMPT_CURRENT));
  add("reload", cmd_reload, "Reload.", R, NULL);
  add("reload-bypass", cmd_reload_bypass, "Reload ignoring the cache.", R, NULL);
  add("stop", cmd_stop, "Stop loading and leave the current mode.", 0, NULL);
  add("bookmark", cmd_bookmark_add, "Bookmark this page.", 0, NULL);
  add("bookmark-add", cmd_bookmark_add, "Bookmark this page.", 0, NULL);
  add("update", cmd_update,
      "Check for a newer spider release now; if there is one, open its download page.", 0,
      NULL);
  add("tab-sleep", cmd_tab_sleep,
      "tab-sleep [N]: put background tab N (or every background tab) to sleep now. Tabs "
      "playing audio or video, pinned and private tabs stay awake.",
      0, NULL);
  add("import-bookmarks", cmd_import_bookmarks,
      "import-bookmarks [firefox|chrome|chromium|FILE]: add bookmarks from another browser, or "
      "from an exported HTML or JSON file. With no argument, from every browser found.",
      0, NULL);
  add("import-logins", cmd_import_logins,
      "import-logins FILE.csv: save the logins from a Firefox or Chrome password export.", 0, NULL);
  add("bookmark-delete", cmd_bookmark_delete,
      "bookmark-delete [URL]: remove this page (or URL) from bookmarks. In the bookmarks list, d "
      "deletes the highlighted one.",
      0, NULL);
  add("downloads", cmd_downloads, "Show downloads.", 0, NULL);
  add("help", cmd_help, "Show key bindings.", 0, NULL);
  add("insert", cmd_insert, "Insert mode.", 0, NULL);
  add("edit", cmd_edit, "Edit the focused field in the editor.", 0, NULL);
  add("tab-next", cmd_tab_next, "Next tab.", R, NULL);
  add("tab-prev", cmd_tab_prev, "Previous tab.", R, NULL);
  add("tab-undo", cmd_tab_undo, "Reopen the last closed tab.", R, NULL);
  add("tab", cmd_tab, "Jump to tab N (or [count]).", 0, NULL);
  add("buffer", cmd_buffer, "Jump to a tab by title/URL text.", 0, NULL);
  add("scroll", cmd_scroll, "scroll DX DY", R, NULL);
  add("scroll-page", cmd_scroll_page, "scroll-page 1|-1", R, NULL);
  add("scroll-end", cmd_scroll_end, "scroll-end top|bottom, or [count] percent.", 0, NULL);
  add("scroll-percent", cmd_scroll_percent, "scroll-percent N", 0, NULL);
  add("zoom", cmd_zoom, "zoom 1|-1|0, or zoom HOST FACTOR.", R, NULL);
  add("zoom-in", cmd_zoom_step, "Zoom in.", R, GINT_TO_POINTER(1));
  add("zoom-out", cmd_zoom_step, "Zoom out.", R, GINT_TO_POINTER(-1));
  add("zoom-reset", cmd_zoom_step, "Reset zoom.", 0, GINT_TO_POINTER(0));
  add("login", cmd_login, "Save a login for this host.", 0, NULL);
  add("password-fill", cmd_password_fill, "Fill a saved login.", 0, NULL);
  add("find", cmd_find, "find TEXT, or the next match.", R, NULL);
  add("find-next", cmd_find, "Next find match.", R, NULL);
  add("find-prev", cmd_find_prev, "Previous find match.", R, NULL);
  add("hint", cmd_hint, "Follow a hinted link.", 0, (void *)"hint");
  add("hint-open", cmd_hint, "Follow a hinted link.", 0, (void *)"hint");
  add("hint-tab", cmd_hint, "Open a hinted link in a new tab.", 0, (void *)"hint-tab");
  add("hint-yank", cmd_hint, "Copy a hinted link.", 0, (void *)"hint-yank");
  add("hint-download", cmd_hint, "Download a hinted link.", 0, (void *)"hint-download");
  add("hint-background", cmd_hint, "Open a hinted link in a background tab.", 0,
      (void *)"hint-background");
  add("hint-private", cmd_hint, "Open a hinted link in a private tab.", 0,
      (void *)"hint-private");
  add("hint-input", cmd_hint, "Focus a hinted input field.", 0, (void *)"hint-input");
  add("hint-image", cmd_hint, "Open a hinted image in a new tab.", 0, (void *)"hint-image");
  add("hint-yank-primary", cmd_hint, "Copy a hinted link to the primary selection.", 0,
      (void *)"hint-yank-primary");
  add("hint-rapid", cmd_hint, "Open hinted links in background tabs until escape.", 0,
      (void *)"hint-rapid");
  add("hint-spawn", cmd_hint_spawn, "hint-spawn COMMAND, {hint-url} is the link.", 0, NULL);
  add("tab-focus", cmd_tab_focus, "tab-focus N|-1|last, or [count]; no argument = next.", 0,
      NULL);
  add("tab-focus-last", cmd_tab_focus_last, "Previously focused tab.", 0, NULL);
  add("tab-move", cmd_tab_move, "tab-move N|+N|-N|start|end, or [count].", 0, NULL);
  add("tab-clone", cmd_tab_clone, "Duplicate this tab (-b: in the background).", 0, NULL);
  add("tab-pin", cmd_tab_pin, "Pin or unpin this tab (or tab [count]).", 0, NULL);
  add("tab-mute", cmd_tab_mute, "Mute or unmute this tab (or tab [count]).", 0, NULL);
  add("tab-only", cmd_tab_only, "Close all other unpinned tabs.", 0, NULL);
  add("tab-private", cmd_tab_private, "Open a URL in a private tab.", 0, NULL);
  add("open-clipboard", cmd_open_clipboard, "Open the clipboard URL [-t|-b|-p] [primary].", 0,
      NULL);
  add("yank", cmd_yank_what, "yank [url|title|domain|markdown|selection] [primary].", 0, NULL);
  add("navigate-up", cmd_navigate, "Go up [count] path levels.", 0, (void *)"up");
  add("navigate-root", cmd_navigate, "Go to the site root.", 0, (void *)"root");
  add("navigate-increment", cmd_navigate, "Increment the last number in the URL.", R,
      (void *)"increment");
  add("navigate-decrement", cmd_navigate, "Decrement the last number in the URL.", R,
      (void *)"decrement");
  add("caret", cmd_caret, "Caret mode (caret line: select lines).", 0, NULL);
  add("caret-move", cmd_caret_move, "caret-move DIRECTION GRANULARITY.", 0, NULL);
  add("caret-toggle", cmd_caret_toggle, "Toggle selection (line: line selection).", 0, NULL);
  add("caret-swap", cmd_caret_swap, "Swap the ends of the selection.", 0, NULL);
  add("caret-yank", cmd_caret_yank, "Copy the selection [primary].", 0, NULL);
  add("caret-follow", cmd_caret_follow, "Follow the link at the caret.", 0, NULL);
  add("passthrough", cmd_passthrough, "Send all keys to the page until shift-escape.", 0, NULL);
  add("mark-set", cmd_mark, "Set mark (a-z tab, A-Z global).", 0, GINT_TO_POINTER(0));
  add("mark-jump", cmd_mark, "Jump to mark ('' = before last jump).", 0, GINT_TO_POINTER(1));
  add("view-source", cmd_view_source, "Show the page source.", 0, NULL);
  add("devtools", cmd_devtools, "Open or close the developer tools window for this tab.", 0, NULL);
  add("print", cmd_print, "Save the page as PDF [PATH].", 0, NULL);
  add("pdf-save", cmd_print, "Save the page as PDF [PATH].", 0, NULL);
  add("spawn", cmd_spawn, "spawn [-u] [-o] COMMAND: run a program or userscript.", 0, NULL);
  add("startpage-edit", cmd_startpage_edit,
      "Edit your own start page (an HTML template); creates one from the built-in layout first.",
      0, NULL);
  add("config-edit", cmd_config_edit,
      "Edit init.lua, your own Lua (config-edit settings: the settings spider saves).", 0, NULL);
  add("quickmark", cmd_quickmark, "Open a quickmark.", 0, NULL);
  add("quickmark-save", cmd_quickmark_save, "Save a quickmark.", 0, NULL);
  add("adblock", cmd_adblock, "Toggle adblock.", 0, NULL);
  add("adblock-update", cmd_adblock_update, "Refresh the filter lists.", 0, NULL);
  add("repeat-last", cmd_repeat_last, "Repeat the last repeatable command.", 0, NULL);
  add("repeat", cmd_repeat, "repeat N COMMAND", 0, NULL);
  add("later", cmd_later, "later MS COMMAND", 0, NULL);
  add("lua", cmd_lua, "lua CODE", 0, NULL);
  add("luafile", cmd_luafile, "luafile PATH", 0, NULL);
  add("config-source", cmd_config_source, "Reload config and init.lua.", 0, NULL);
  add("messages", cmd_messages, "Show the message log.", 0, NULL);
  add("plugins", cmd_plugins, "List plugins and their status.", 0, NULL);
  add("settings", cmd_settings_page,
      "settings [settings|engines|plugins|themes]: open the settings page.", 0, NULL);
  add("plugin-load", cmd_plugin_action, "plugin-load ID: load (or retry) a plugin.", 0,
      (void *)"load");
  add("plugin-unload", cmd_plugin_action, "plugin-unload ID: unload a plugin and remove "
      "everything it added.", 0, (void *)"unload");
  add("plugin-reload", cmd_plugin_action, "plugin-reload ID: unload, re-read and load a plugin.",
      0, (void *)"reload");
  add("plugin-install", cmd_plugin_install,
      "plugin-install PATH: check a plugin file or folder, then copy it into the plugins "
      "folder and load it.",
      0, NULL);
  add("theme", cmd_theme, "theme [NAME|none]: list themes or switch theme (saved).", 0, NULL);
  add("debug-perf", cmd_debug_perf,
      "Log drawing, page frame and input timings to :messages every 2 s (toggle).", 0, NULL);
  spider_command_register("debug-click", cmd_debug_click, "debug-click X Y [left|right]",
                          SPIDER_CMD_HIDDEN, NULL, NULL);
  add("screenshot", cmd_screenshot, "screenshot [PATH]: save the window as PNG.", 0, NULL);
  add("rules", cmd_rules, "List request rules and their hit counts.", 0, NULL);
  add("adblock-lists", cmd_adblock_lists, "Show the filter lists.", 0, NULL);
  add("adblock-allow", cmd_adblock_allow, "adblock-allow [-s] [HOST]: toggle adblock for a site.",
      0, NULL);
  add("mode", cmd_mode, "mode NAME: enter a mode (normal, insert, caret, passthrough, Lua).", 0,
      NULL);
}

static void ensure(void) {
  if (g_commands) {
    return;
  }
  g_commands = g_ptr_array_new_with_free_func(free_command);
  register_builtins();
}

static int find_index(const char *name) {
  for (guint i = 0; i < g_commands->len; i++) {
    const spider_cmd_t *cmd = g_ptr_array_index(g_commands, i);
    if (strcmp(cmd->name, name) == 0) {
      return (int)i;
    }
  }
  return -1;
}

void spider_command_register(const char *name, spider_cmd_fn fn, const char *help, int flags,
                             void *data, void (*destroy)(void *data)) {
  if (!name || !name[0] || !fn) {
    return;
  }
  if (!g_commands) {
    g_commands = g_ptr_array_new_with_free_func(free_command);
    register_builtins();
  }
  int existing = find_index(name);
  if (existing >= 0) {
    g_ptr_array_remove_index(g_commands, (guint)existing);
  }
  spider_cmd_t *cmd = g_new0(spider_cmd_t, 1);
  cmd->name = g_strdup(name);
  cmd->fn = fn;
  cmd->help = g_strdup(help ? help : "");
  cmd->flags = flags;
  cmd->data = data;
  cmd->destroy = destroy;
  g_ptr_array_add(g_commands, cmd);
  g_ptr_array_sort(g_commands, compare_commands);
}

void spider_command_unregister_flagged(int flags) {
  ensure();
  for (guint i = g_commands->len; i > 0; i--) {
    const spider_cmd_t *cmd = g_ptr_array_index(g_commands, i - 1);
    if (cmd->flags & flags) {
      g_ptr_array_remove_index(g_commands, i - 1);
    }
  }
}

void spider_command_unregister_matching(int (*match)(const spider_cmd_t *cmd, void *ctx),
                                        void *ctx) {
  ensure();
  for (guint i = g_commands->len; i > 0; i--) {
    const spider_cmd_t *cmd = g_ptr_array_index(g_commands, i - 1);
    if (match(cmd, ctx)) {
      g_ptr_array_remove_index(g_commands, i - 1);
    }
  }
}

void spider_command_unregister(const char *name) {
  ensure();
  int index = name ? find_index(name) : -1;
  if (index >= 0) {
    g_ptr_array_remove_index(g_commands, (guint)index);
  }
}

const spider_cmd_t *spider_command_find(const char *name) {
  ensure();
  if (!name) {
    return NULL;
  }
  int index = find_index(name);
  return index >= 0 ? g_ptr_array_index(g_commands, (guint)index) : NULL;
}

int spider_commands_matching(const char *stem, const char **out, int max) {
  ensure();
  if (!stem) {
    stem = "";
  }
  int n = 0;
  for (guint i = 0; i < g_commands->len; i++) {
    const spider_cmd_t *cmd = g_ptr_array_index(g_commands, i);
    if ((cmd->flags & SPIDER_CMD_HIDDEN) || !g_str_has_prefix(cmd->name, stem)) {
      continue;
    }
    if (out && n < max) {
      out[n] = cmd->name;
    }
    n++;
  }
  return n;
}

void spider_run_command_count(spider_client_t *client, const char *line, int count) {
  if (!line) {
    return;
  }
  while (*line == ' ') {
    line++;
  }
  if (!line[0]) {
    return;
  }
  static const char *const k_keep_text[] = {"bind", "unbind", "set", "hint-spawn", NULL};
  size_t name_len = strcspn(line, " ");
  int keep = 0;
  for (int i = 0; k_keep_text[i]; i++) {
    if (strlen(k_keep_text[i]) == name_len && strncmp(line, k_keep_text[i], name_len) == 0) {
      keep = 1;
    }
  }
  char expanded[8192];
  if (keep) {
    snprintf(expanded, sizeof(expanded), "%s", line);
  } else {
    spider_expand_template(line, client && client->url ? client->url : "",
                           client && client->title ? client->title : "", expanded,
                           sizeof(expanded));
  }
  char *copy = g_strdup(expanded);
  char *arg = strchr(copy, ' ');
  if (arg) {
    *arg = '\0';
    arg++;
    while (*arg == ' ') {
      arg++;
    }
  } else {
    arg = (char *)"";
  }
  const spider_cmd_t *cmd = spider_command_find(copy);
  if (!cmd) {
    char msg[256];
    snprintf(msg, sizeof(msg), "unknown command: %s", copy);
    spider_ui_flash(msg);
    g_free(copy);
    return;
  }
  if (cmd->flags & SPIDER_CMD_REPEATABLE) {
    g_free(g_last_line);
    g_last_line = g_strdup(line);
    g_last_count = count;
  }
  spider_cmd_fn fn = cmd->fn;
  void *data = cmd->data;
  char *arg_copy = g_strdup(arg);
  g_free(copy);
  fn(client, arg_copy, count, data);
  g_free(arg_copy);
}

void spider_run_command(spider_client_t *client, const char *line) {
  spider_run_command_count(client, line, 0);
}
