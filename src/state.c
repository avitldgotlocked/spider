#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <gio/gio.h>

#include "include/capi/cef_cookie_capi.h"

static int g_session_frozen = 0;
static char g_home_url[4096];
static char g_startup_url[32768];

static char **g_matches = NULL;
static int g_match_count = 0;
static int g_match_index = -1;
static int g_walking = 0;
static char g_walk_query[4096];
static char g_fill_prefix[512];

static char **g_commands_used = NULL;
static int g_command_count = 0;
static int g_history_walk = -1;
static char g_history_applied[1024];

static char **g_history_urls = NULL;
static char **g_history_titles = NULL;
static int g_history_count = 0;
static int g_history_index = 0;

static char g_startup_target[16] = "tab";

void spider_set_startup_target(const char *target) {
  snprintf(g_startup_target, sizeof(g_startup_target), "%s", target ? target : "tab");
}

const char *spider_startup_target(void) {
  return g_startup_target;
}

void spider_set_startup_url(const char *url) {
  snprintf(g_startup_url, sizeof(g_startup_url), "%s", url ? url : "");
}

const char *spider_startup_url(void) {
  return g_startup_url;
}

char *spider_state_path(const char *name) {
  char *dir = g_build_filename(g_get_user_data_dir(), "spider", "state", NULL);
  g_mkdir_with_parents(dir, 0700);
  char *path = g_build_filename(dir, name, NULL);
  g_free(dir);
  return path;
}

void spider_set_string(char **slot, const char *value) {
  g_free(*slot);
  *slot = g_strdup(value ? value : "");
}

const char *spider_prompt_match(int index) {
  if (index >= 0 && index < g_match_count) {
    return g_matches[index];
  }
  return NULL;
}

const char *spider_prompt_selected(void) {
  if (g_match_index >= 0 && g_match_index < g_match_count) {
    return g_matches[g_match_index];
  }
  return NULL;
}

char *spider_key_menu(void) {
  GString *text = g_string_new("");
  for (int i = 0; i < spider_key_count(); i++) {
    g_string_append_printf(text, "%-18s %s\n", spider_key_name(i),
                           spider_key_action(i));
  }
  g_string_append(text, "\nEvery command: type : and press Tab to list them with their help.\n");
  return g_string_free(text, FALSE);
}

const char *spider_home_url(void) {
  char exe[4096];
  spider_exe_dir(exe, sizeof(exe));
  char *logo_path = g_build_filename(exe, "logo.png", NULL);
  char *logo_uri = g_filename_to_uri(logo_path, NULL, NULL);
  g_free(logo_path);
  char *html = spider_startpage_html(logo_uri);
  char *page = spider_state_path("home.html");
  g_file_set_contents(page, html, -1, NULL);
  g_free(html);
  g_free(logo_uri);
  if (!g_home_url[0]) {
    char *uri = g_filename_to_uri(page, NULL, NULL);
    snprintf(g_home_url, sizeof(g_home_url), "%s", uri ? uri : "about:blank");
    g_free(uri);
  }
  g_free(page);
  return g_home_url;
}

int spider_is_home_url(const char *url) {
  return url && (strstr(url, "home.html") != NULL || spider_settings_page_url_is(url));
}

static int usable_url(const char *url) {
  return url && url[0] && strcmp(url, "about:blank") != 0 && !spider_is_home_url(url);
}

static char *g_previous_session = NULL;

void spider_session_freeze(void) {
  g_session_frozen = 1;
}

void spider_session_save(void) {
  if (g_session_frozen) {
    return;
  }
  int active = spider_tab_index(spider_tab_active());
  GString *body = g_string_new("");
  int written = 0;
  int active_written = 0;
  for (int i = 0; i < spider_tab_count(); i++) {
    spider_client_t *client = spider_tab_at(i);
    if (!client || client->is_private || !usable_url(client->url)) {
      continue;
    }
    if (i == active) {
      active_written = written;
    }
    if (client->pinned) {
      g_string_append(body, "pinned\t");
    }
    g_string_append(body, client->url);
    g_string_append_c(body, '\n');
    written++;
  }
  char *text = g_strdup_printf("%d\n%s", active_written, body->str);
  g_string_free(body, TRUE);
  char *path = spider_state_path("session");
  g_file_set_contents(path, text, -1, NULL);
  g_free(text);
  g_free(path);
}

static char *read_session(void) {
  char *path = spider_state_path("session");
  char *text = NULL;
  if (!g_file_get_contents(path, &text, NULL, NULL)) {
    text = NULL;
  }
  g_free(path);
  return text;
}

static int restore_text(char *text) {
  char *next = strchr(text, '\n');
  if (!next) {
    return 0;
  }
  *next = '\0';
  int active = atoi(text);
  char *cursor = next + 1;
  int created = 0;
  int first_tab = spider_tab_count();
  while (cursor && *cursor) {
    char *line = cursor;
    next = strchr(cursor, '\n');
    if (next) {
      *next = '\0';
      cursor = next + 1;
    } else {
      cursor = NULL;
    }
    int pinned = 0;
    if (g_str_has_prefix(line, "pinned\t")) {
      pinned = 1;
      line += strlen("pinned\t");
    }
    if (!usable_url(line)) {
      continue;
    }
    spider_client_t *tab = spider_tab_create_at(line, spider_tab_count());
    if (tab) {
      tab->pinned = pinned;
    }
    created++;
  }
  if (created == 0) {
    return 0;
  }
  if (active < 0 || active >= created) {
    active = 0;
  }
  spider_tab_select(first_tab + active);
  return 1;
}

static int session_has_pages(const char *text) {
  const char *line = text ? strchr(text, '\n') : NULL;
  while (line && *line) {
    line++;
    const char *end = strchr(line, '\n');
    char *url = end ? g_strndup(line, (gsize)(end - line)) : g_strdup(line);
    const char *bare = g_str_has_prefix(url, "pinned\t") ? url + strlen("pinned\t") : url;
    int usable = usable_url(bare);
    g_free(url);
    if (usable) {
      return 1;
    }
    line = end;
  }
  return 0;
}

int spider_session_restore(int manual) {
  if (!manual && !spider_config_restore()) {
    return 0;
  }
  char *text = read_session();
  int restored = text && restore_text(text);
  g_free(text);
  return restored;
}

int spider_session_keep_previous(void) {
  g_free(g_previous_session);
  g_previous_session = read_session();
  if (!session_has_pages(g_previous_session)) {
    g_free(g_previous_session);
    g_previous_session = NULL;
  }
  return g_previous_session != NULL;
}

int spider_session_restore_previous(void) {
  char *text = g_previous_session;
  g_previous_session = NULL;
  int restored = text && restore_text(text);
  g_free(text);
  return restored;
}

void spider_session_drop_previous(void) {
  g_free(g_previous_session);
  g_previous_session = NULL;
}

void spider_history_add(const char *url, const char *title) {
  if (!usable_url(url) || spider_is_home_url(url)) {
    return;
  }
  char *path = spider_state_path("history");
  char *existing = NULL;
  if (g_file_get_contents(path, &existing, NULL, NULL) && existing) {
    char *last = existing + strlen(existing);
    while (last > existing && last[-1] == '\n') {
      last--;
    }
    *last = '\0';
    char *line = strrchr(existing, '\n');
    line = line ? line + 1 : existing;
    char *tab = strchr(line, '\t');
    if (tab) {
      *tab = '\0';
    }
    if (strcmp(line, url) == 0) {
      g_free(existing);
      g_free(path);
      return;
    }
  }
  g_free(existing);
  char *safe_title = g_strdup(title && title[0] ? title : url);
  for (char *p = safe_title; *p; p++) {
    if (*p == '\t' || *p == '\n' || *p == '\r') {
      *p = ' ';
    }
  }
  char *row = g_strdup_printf("%s\t%s\t%ld\n", url, safe_title, (long)time(NULL));
  GFile *file = g_file_new_for_path(path);
  GError *error = NULL;
  GFileOutputStream *stream =
      g_file_append_to(file, G_FILE_CREATE_NONE, NULL, &error);
  if (!stream) {
    g_clear_error(&error);
    stream = g_file_create(file, G_FILE_CREATE_NONE, NULL, NULL);
  }
  if (stream) {
    g_output_stream_write_all(G_OUTPUT_STREAM(stream), row, strlen(row), NULL, NULL,
                              NULL);
    g_output_stream_close(G_OUTPUT_STREAM(stream), NULL, NULL);
    g_object_unref(stream);
  }
  g_object_unref(file);
  g_free(row);
  g_free(safe_title);
  g_free(path);
}

static void clear_history_list(void) {
  for (int i = 0; i < g_history_count; i++) {
    g_free(g_history_urls[i]);
    g_free(g_history_titles[i]);
  }
  g_free(g_history_urls);
  g_free(g_history_titles);
  g_history_urls = NULL;
  g_history_titles = NULL;
  g_history_count = 0;
}

static void render_history(void) {
  GString *text = g_string_new("");
  if (g_history_count == 0) {
    g_string_append(text, "no history\n");
  }
  if (g_history_index >= g_history_count && g_history_count > 0) {
    g_history_index = g_history_count - 1;
  }
  for (int i = 0; i < g_history_count; i++) {
    g_string_append_printf(text, "%c %s\n    %s\n", i == g_history_index ? '>' : ' ',
                           g_history_titles[i], g_history_urls[i]);
  }
  spider_ui_set_mode(SPIDER_MODE_HISTORY);
  spider_ui_set_panel(text->str);
  spider_ui_reveal_panel_line(g_history_index * 2);
  g_string_free(text, TRUE);
}

void spider_history_show(void) {
  clear_history_list();
  char *path = spider_state_path("history");
  char *text = NULL;
  if (g_file_get_contents(path, &text, NULL, NULL)) {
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
      char *tab = strchr(line, '\t');
      if (!tab) {
        continue;
      }
      *tab = '\0';
      char *title = tab + 1;
      char *tab2 = strchr(title, '\t');
      if (tab2) {
        *tab2 = '\0';
      }
      g_history_urls = g_renew(char *, g_history_urls, g_history_count + 1);
      g_history_titles = g_renew(char *, g_history_titles, g_history_count + 1);
      g_history_urls[g_history_count] = g_strdup(line);
      g_history_titles[g_history_count] = g_strdup(title);
      g_history_count++;
    }
  }
  g_free(text);
  g_free(path);
  if (g_history_count > 0) {
    g_history_index = g_history_count - 1;
  }
  render_history();
}

void spider_history_move(int delta) {
  if (g_history_count == 0) {
    return;
  }
  g_history_index = (g_history_index + delta + g_history_count) % g_history_count;
  render_history();
}

void spider_history_activate(void) {
  if (g_history_count == 0) {
    return;
  }
  char *url = g_strdup(g_history_urls[g_history_index]);
  spider_client_t *client = spider_tab_active();
  spider_close_overlay(client);
  if (client) {
    spider_open_url(client, url);
  }
  g_free(url);
}

static char **g_match_labels = NULL;

static void clear_matches(void) {
  for (int i = 0; i < g_match_count; i++) {
    g_free(g_matches[i]);
    g_free(g_match_labels[i]);
  }
  g_free(g_matches);
  g_free(g_match_labels);
  g_matches = NULL;
  g_match_labels = NULL;
  g_match_count = 0;
}

static void add_match_labeled(const char *value, const char *label) {
  if (!value || !value[0] || g_match_count >= 25) {
    return;
  }
  for (int i = 0; i < g_match_count; i++) {
    if (strcmp(g_matches[i], value) == 0) {
      return;
    }
  }
  g_matches = g_renew(char *, g_matches, g_match_count + 1);
  g_match_labels = g_renew(char *, g_match_labels, g_match_count + 1);
  g_matches[g_match_count] = g_strdup(value);
  g_match_labels[g_match_count] = g_strdup(label ? label : value);
  g_match_count++;
}

typedef struct {
  char *url;
  char *title;
  char *label_prefix;
  int score;
  int order;
} candidate_t;

static int word_score(const char *url_cf, const char *title_cf, const char *word) {
  const char *in_url = strstr(url_cf, word);
  const char *in_title = title_cf ? strstr(title_cf, word) : NULL;
  if (!in_url && !in_title) {
    return -1;
  }
  int score = 1;
  if (in_url) {
    const char *host = strstr(url_cf, "://");
    host = host ? host + 3 : url_cf;
    if (g_str_has_prefix(host, "www.")) {
      host += 4;
    }
    if (in_url == host) {
      score += 20;
    } else if (in_url > url_cf && (in_url[-1] == '/' || in_url[-1] == '.')) {
      score += 6;
    }
  }
  if (in_title) {
    if (in_title == title_cf) {
      score += 12;
    } else if (in_title[-1] == ' ') {
      score += 5;
    }
  }
  return score;
}

int spider_completion_score(const char *url, const char *title, const char *query) {
  char *url_cf = g_utf8_casefold(url ? url : "", -1);
  char *title_cf = g_utf8_casefold(title ? title : "", -1);
  char *query_cf = g_utf8_casefold(query ? query : "", -1);
  char **words = g_strsplit_set(query_cf, " \t", -1);
  int total = 0;
  for (int i = 0; words[i]; i++) {
    if (!words[i][0]) {
      continue;
    }
    int s = word_score(url_cf, title_cf, words[i]);
    if (s < 0) {
      total = -1;
      break;
    }
    total += s;
  }
  g_strfreev(words);
  g_free(url_cf);
  g_free(title_cf);
  g_free(query_cf);
  return total;
}

static void add_candidate(GArray *out, GHashTable *seen, const char *url, const char *title,
                          const char *prefix, int bonus, int order, const char *query) {
  if (!url || !url[0] || spider_is_home_url(url) || g_hash_table_contains(seen, url)) {
    return;
  }
  int score = spider_completion_score(url, title, query);
  if (score < 0) {
    return;
  }
  g_hash_table_add(seen, g_strdup(url));
  candidate_t c = {g_strdup(url), g_strdup(title ? title : ""), prefix ? g_strdup(prefix) : NULL,
                   score + bonus, order};
  g_array_append_val(out, c);
}

static int compare_candidates(gconstpointer a, gconstpointer b) {
  const candidate_t *x = a;
  const candidate_t *y = b;
  if (x->score != y->score) {
    return y->score - x->score;
  }
  return x->order - y->order;
}

static char **read_rows(const char *name, int *count, int limit) {
  char *path = spider_state_path(name);
  char *text = NULL;
  *count = 0;
  if (!g_file_get_contents(path, &text, NULL, NULL)) {
    g_free(path);
    return NULL;
  }
  g_free(path);
  char **lines = g_strsplit(text, "\n", -1);
  g_free(text);
  int n = (int)g_strv_length(lines);
  if (n > limit) {
    for (int i = 0; i < n - limit; i++) {
      g_free(lines[i]);
    }
    memmove(lines, lines + (n - limit), sizeof(char *) * (size_t)(limit + 1));
    n = limit;
  }
  *count = n;
  return lines;
}

typedef struct {
  GArray *all;
  GHashTable *seen;
  int *order;
  const char *query;
} url_collect_t;

static void add_lua_url(const char *url, const char *title, const char *source, int priority,
                        void *data) {
  url_collect_t *c = data;
  add_candidate(c->all, c->seen, url, title, source, 25 + priority, (*c->order)++, c->query);
}

static void add_url_source(const char *source, GArray *all, GHashTable *seen, int *order,
                           const char *query, int with_tabs, int with_quickmarks) {
  int n = 0;
  char **rows = NULL;
  if (strcmp(source, "tabs") == 0) {
    if (!with_tabs || !query || !query[0]) {
      return;
    }
    for (int i = 0; i < spider_tab_count(); i++) {
      spider_client_t *tab = spider_tab_at(i);
      char prefix[32];
      snprintf(prefix, sizeof(prefix), "tab %d", i + 1);
      add_candidate(all, seen, tab->url, tab->title, prefix, 40, (*order)++, query);
    }
  } else if (strcmp(source, "bookmarks") == 0) {
    rows = read_rows("bookmarks", &n, 5000);
    for (int i = 0; rows && i < n; i++) {
      char **f = g_strsplit(rows[i], "\t", 3);
      if (f[0] && f[0][0]) {
        add_candidate(all, seen, f[0], f[1], "bm", 30, (*order)++, query);
      }
      g_strfreev(f);
    }
  } else if (strcmp(source, "quickmarks") == 0) {
    if (!with_quickmarks) {
      return;
    }
    rows = read_rows("quickmarks", &n, 5000);
    for (int i = 0; rows && i < n; i++) {
      char *space = strchr(rows[i], ' ');
      if (!space) {
        continue;
      }
      *space = '\0';
      char prefix[64];
      snprintf(prefix, sizeof(prefix), "qm %.40s", rows[i]);
      add_candidate(all, seen, space + 1, rows[i], prefix, 30, (*order)++, query);
    }
  } else if (strcmp(source, "lua") == 0) {
    url_collect_t c = {all, seen, order, query};
    spider_lua_url_sources(query, add_lua_url, &c);
  } else if (strcmp(source, "history") == 0) {
    rows = read_rows("history", &n, 5000);
    for (int i = n - 1; rows && i >= 0; i--) {
      char **f = g_strsplit(rows[i], "\t", 3);
      if (f[0] && f[0][0]) {
        int age = n - 1 - i;
        add_candidate(all, seen, f[0], f[1], NULL, age < 200 ? (200 - age) / 20 : 0,
                      (*order)++, query);
      }
      g_strfreev(f);
    }
  }
  g_strfreev(rows);
}

static void add_suggestion(const char *value, const char *label, void *data) {
  (void)data;
  add_match_labeled(value, label);
}

static int source_listed(const char *name) {
  const char *list = spider_setting_get("completion.sources", NULL);
  char **parts = g_strsplit_set(list ? list : "", " ,", -1);
  int hit = 0;
  for (int i = 0; parts[i]; i++) {
    if (strcmp(parts[i], name) == 0) {
      hit = 1;
    }
  }
  g_strfreev(parts);
  return hit;
}

static int source_listed(const char *name);

static void add_url_matches(const char *query, int with_tabs, int with_quickmarks) {
  GArray *all = g_array_new(FALSE, FALSE, sizeof(candidate_t));
  GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  int order = 0;
  const char *list = spider_setting_get("completion.sources", NULL);
  char **sources = g_strsplit_set(list ? list : "", " ,", -1);
  for (int i = 0; sources[i]; i++) {
    if (sources[i][0]) {
      add_url_source(sources[i], all, seen, &order, query, with_tabs, with_quickmarks);
    }
  }
  g_strfreev(sources);
  g_array_sort(all, compare_candidates);
  int reserve = with_tabs && source_listed("suggestions") ? spider_suggest_count_for(query) : 0;
  for (guint i = 0; i < all->len; i++) {
    candidate_t *c = &g_array_index(all, candidate_t, i);
    if (g_match_count < 25 - reserve) {
      char *label = c->title[0]
                        ? g_strdup_printf("%s%s%s  %.70s", c->label_prefix ? c->label_prefix : "",
                                          c->label_prefix ? "  " : "", c->url, c->title)
                        : g_strdup_printf("%s%s%s", c->label_prefix ? c->label_prefix : "",
                                          c->label_prefix ? "  " : "", c->url);
      add_match_labeled(c->url, label);
      g_free(label);
    }
    g_free(c->url);
    g_free(c->title);
    g_free(c->label_prefix);
  }
  g_array_free(all, TRUE);
  g_hash_table_destroy(seen);
  if (with_tabs && source_listed("suggestions")) {
    spider_suggest_for(query, add_suggestion, NULL);
  }
}

static void add_pick_matches(const char *query) {
  int n = spider_lua_pick_count();
  GArray *ranked = g_array_new(FALSE, FALSE, sizeof(candidate_t));
  for (int i = 0; i < n; i++) {
    const char *label = spider_lua_pick_label(i);
    int score = spider_completion_score(label, NULL, query);
    if (score >= 0) {
      candidate_t c = {g_strdup_printf("%d", i + 1), g_strdup(label), NULL, score, i};
      g_array_append_val(ranked, c);
    }
  }
  g_array_sort(ranked, compare_candidates);
  for (guint i = 0; i < ranked->len; i++) {
    candidate_t *c = &g_array_index(ranked, candidate_t, i);
    add_match_labeled(c->url, c->title);
    g_free(c->url);
    g_free(c->title);
  }
  g_array_free(ranked, TRUE);
}

static void add_login_matches(const char *query) {
  GArray *ranked = g_array_new(FALSE, FALSE, sizeof(candidate_t));
  for (int i = 0; i < spider_login_pick_count(); i++) {
    const char *label = spider_login_pick_label(i);
    int score = spider_completion_score(label, NULL, query);
    if (score >= 0) {
      candidate_t c = {g_strdup_printf("%d", i + 1), g_strdup(label), NULL, score, i};
      g_array_append_val(ranked, c);
    }
  }
  g_array_sort(ranked, compare_candidates);
  for (guint i = 0; i < ranked->len; i++) {
    candidate_t *c = &g_array_index(ranked, candidate_t, i);
    add_match_labeled(c->url, c->title);
    g_free(c->url);
    g_free(c->title);
  }
  g_array_free(ranked, TRUE);
}

static void add_lua_match(const char *value, const char *label, void *data) {
  (void)data;
  add_match_labeled(value, label);
}

static void rebuild_matches(const char *text) {
  clear_matches();
  g_fill_prefix[0] = '\0';
  const char *line = text ? text : "";
  spider_prompt_t prompt = spider_ui()->prompt;
  if (prompt == SPIDER_PROMPT_OPEN || prompt == SPIDER_PROMPT_TAB ||
      prompt == SPIDER_PROMPT_BOOKMARK) {
    add_url_matches(line, prompt != SPIDER_PROMPT_BOOKMARK, prompt != SPIDER_PROMPT_BOOKMARK);
    return;
  }
  if (prompt == SPIDER_PROMPT_QUICKMARK) {
    add_url_matches(line, 0, 1);
    return;
  }
  if (prompt == SPIDER_PROMPT_PICK) {
    add_pick_matches(line);
    return;
  }
  if (prompt == SPIDER_PROMPT_LOGIN_PICK) {
    add_login_matches(line);
    return;
  }
  if (prompt != SPIDER_PROMPT_COMMAND) {
    return;
  }
  const char *space = strchr(line, ' ');
  if (!space) {
    const char *names[25];
    int n = spider_commands_matching(line, names, 25);
    for (int i = 0; i < n && i < 25; i++) {
      const spider_cmd_t *cmd = spider_command_find(names[i]);
      char *label = g_strdup_printf("%-18s %s", names[i], cmd && cmd->help ? cmd->help : "");
      add_match_labeled(names[i], label);
      g_free(label);
    }
    return;
  }
  char command[128];
  size_t length = (size_t)(space - line);
  if (length >= sizeof(command)) {
    length = sizeof(command) - 1;
  }
  memcpy(command, line, length);
  command[length] = '\0';
  snprintf(g_fill_prefix, sizeof(g_fill_prefix), "%s ", command);
  const char *stem = space + 1;
  if (strcmp(command, "open") == 0 || strcmp(command, "o") == 0 ||
      strcmp(command, "tabopen") == 0 || strcmp(command, "tab-open") == 0 ||
      strcmp(command, "t") == 0 || strcmp(command, "tab-private") == 0) {
    while (*stem == '-' && stem[1] && stem[2] == ' ') {
      stem += 3;
    }
    add_url_matches(stem, 1, 1);
  } else if (strcmp(command, "import-bookmarks") == 0) {
    static const char *const sources[] = {"firefox", "chrome", "chromium"};
    for (int i = 0; i < 3; i++) {
      if (g_str_has_prefix(sources[i], stem)) {
        add_match_labeled(sources[i], sources[i]);
      }
    }
  } else if (strcmp(command, "bookmark-delete") == 0) {
    spider_bookmarks_complete(stem, add_lua_match, NULL);
  } else if (spider_lua_has_completion(command)) {
    spider_lua_complete(command, stem, add_lua_match, NULL);
  } else if (strcmp(command, "plugin-load") == 0 || strcmp(command, "plugin-unload") == 0 ||
             strcmp(command, "plugin-reload") == 0) {
    spider_plugins_complete(stem, add_lua_match, NULL);
  } else if (strcmp(command, "theme") == 0) {
    spider_themes_complete(stem, add_lua_match, NULL);
  } else if (strcmp(command, "set") == 0) {
    const char *names[25];
    int n = spider_settings_matching(stem, names, 25);
    for (int i = 0; i < n && i < 25; i++) {
      char *label = g_strdup_printf("%-28s %s", names[i], spider_setting_get(names[i], NULL));
      add_match_labeled(names[i], label);
      g_free(label);
    }
  } else if (strcmp(command, "buffer") == 0) {
    for (int i = 0; i < spider_tab_count() && g_match_count < 25; i++) {
      spider_client_t *tab = spider_tab_at(i);
      if (spider_completion_score(tab->url, tab->title, stem) >= 0) {
        char value[16];
        snprintf(value, sizeof(value), "%d", i + 1);
        char *label = g_strdup_printf("%d  %s  %s", i + 1, tab->title ? tab->title : "",
                                      tab->url ? tab->url : "");
        add_match_labeled(value, label);
        g_free(label);
      }
    }
  }
}

static void show_matches(void) {
  if (g_match_count == 0) {
    spider_ui_hide_panel();
    return;
  }
  GString *text = g_string_new("");
  for (int i = 0; i < g_match_count; i++) {
    g_string_append_printf(text, "%c %s\n", i == g_match_index ? '>' : ' ',
                           g_match_labels[i]);
  }
  spider_ui_set_panel(text->str);
  if (g_match_index >= 0) {
    spider_ui_reveal_panel_line(g_match_index);
  }
  g_string_free(text, TRUE);
}

void spider_prompt_changed(void) {
  if (spider_ui()->mode != SPIDER_MODE_COMMAND) {
    return;
  }
  g_walking = 0;
  g_history_walk = -1;
  g_match_index = -1;
  rebuild_matches(spider_ui_entry_text());
  show_matches();
}

static void load_command_history(void) {
  for (int i = 0; i < g_command_count; i++) {
    g_free(g_commands_used[i]);
  }
  g_free(g_commands_used);
  g_commands_used = NULL;
  g_command_count = 0;
  char *path = spider_state_path("commands");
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
    g_commands_used = g_renew(char *, g_commands_used, g_command_count + 1);
    g_commands_used[g_command_count++] = g_strdup(line);
  }
  g_free(text);
}

void spider_note_command(const char *line) {
  if (!line || !line[0]) {
    return;
  }
  char *path = spider_state_path("commands");
  char *row = g_strdup_printf("%s\n", line);
  GFile *file = g_file_new_for_path(path);
  GFileOutputStream *stream =
      g_file_append_to(file, G_FILE_CREATE_NONE, NULL, NULL);
  if (!stream) {
    stream = g_file_create(file, G_FILE_CREATE_NONE, NULL, NULL);
  }
  if (stream) {
    g_output_stream_write_all(G_OUTPUT_STREAM(stream), row, strlen(row), NULL, NULL,
                              NULL);
    g_output_stream_close(G_OUTPUT_STREAM(stream), NULL, NULL);
    g_object_unref(stream);
  }
  g_object_unref(file);
  g_free(row);
  g_free(path);
}

int spider_prompt_delete_bookmark(void) {
  if (spider_ui()->mode != SPIDER_MODE_COMMAND || spider_ui()->prompt != SPIDER_PROMPT_BOOKMARK) {
    return 0;
  }
  const char *selected = spider_prompt_selected();
  if (!selected) {
    spider_ui_flash("highlight a bookmark first (Tab or Down)");
    return 1;
  }
  char *url = g_strdup(selected);
  spider_bookmark_delete(NULL, url);
  g_free(url);
  spider_ui_set_entry(g_walking ? g_walk_query : "");
  spider_prompt_changed();
  return 1;
}

void spider_complete(int direction) {
  if (spider_ui()->mode != SPIDER_MODE_COMMAND) {
    return;
  }
  const char *text = spider_ui_entry_text();
  int recalling = g_history_walk >= 0 && strcmp(text ? text : "", g_history_applied) == 0;
  if (spider_ui()->prompt == SPIDER_PROMPT_COMMAND &&
      ((direction < 0 && (!text || !text[0])) || recalling)) {
    if (g_history_walk < 0) {
      load_command_history();
      g_history_walk = g_command_count;
    }
    if (g_command_count > 0) {
      g_history_walk += direction;
      if (g_history_walk >= g_command_count) {
        g_history_walk = -1;
        g_history_applied[0] = '\0';
        spider_ui_set_entry("");
        spider_prompt_changed();
        return;
      }
      if (g_history_walk < 0) {
        g_history_walk = 0;
      }
      snprintf(g_history_applied, sizeof(g_history_applied), "%s",
               g_commands_used[g_history_walk]);
      spider_ui_set_entry(g_history_applied);
      spider_ui_hide_panel();
      return;
    }
  }
  if (!g_walking) {
    snprintf(g_walk_query, sizeof(g_walk_query), "%s", text ? text : "");
    rebuild_matches(text);
    g_walking = 1;
    g_match_index = -1;
  }
  if (g_match_count == 0) {
    spider_ui_hide_panel();
    return;
  }
  g_match_index = (g_match_index + direction + g_match_count) % g_match_count;
  char *filled = g_strdup_printf("%s%s", g_fill_prefix, g_matches[g_match_index]);
  spider_ui_set_entry(filled);
  g_free(filled);
  show_matches();
}

void spider_flush_cookies(void) {
  cef_cookie_manager_t *manager = cef_cookie_manager_get_global_manager(NULL);
  if (!manager) {
    return;
  }
  manager->flush_store(manager, NULL);
  manager->base.release(&manager->base);
}
