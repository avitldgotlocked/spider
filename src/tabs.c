#include "spider.h"

#include "include/capi/cef_request_context_capi.h"

#include <stdlib.h>
#include <string.h>

static void close_host(spider_client_t *client);

static spider_client_t **g_tabs = NULL;
static int g_count = 0;
static int g_active = -1;

int spider_tab_count(void) {
  return g_count;
}

spider_client_t *spider_tab_active(void) {
  if (g_active < 0 || g_active >= g_count) {
    return NULL;
  }
  return g_tabs[g_active];
}

spider_client_t *spider_tab_for_browser(cef_browser_t *browser) {
  if (!browser || !browser->get_identifier) {
    return NULL;
  }
  int id = browser->get_identifier(browser);
  for (int i = 0; i < g_count; i++) {
    cef_browser_t *b = g_tabs[i]->browser;
    if (b && b->get_identifier && b->get_identifier(b) == id) {
      return g_tabs[i];
    }
  }
  return NULL;
}

spider_client_t *spider_tab_by_id(int id) {
  for (int i = 0; i < g_count; i++) {
    if (g_tabs[i]->id == id) {
      return g_tabs[i];
    }
  }
  return NULL;
}

int spider_tab_index(spider_client_t *client) {
  for (int i = 0; i < g_count; i++) {
    if (g_tabs[i] == client) {
      return i;
    }
  }
  return -1;
}

static int find_tab(spider_client_t *client) {
  return spider_tab_index(client);
}

static int g_last_id = 0;

static long long now_seconds(void) {
  return g_get_monotonic_time() / G_USEC_PER_SEC;
}

static void close_host(spider_client_t *client);
static void create_browser_view(spider_client_t *client, const char *url);

void spider_tab_wake(spider_client_t *client) {
  if (!client || !client->asleep || client->closing) {
    return;
  }
  if (client->browser) {
    client->wake_pending = 1;
    return;
  }
  client->asleep = 0;
  client->sleep_pending = 0;
  client->wake_pending = 0;
  client->first_load_done = 0;
  client->last_seen = now_seconds();
  create_browser_view(client, client->url);
  spider_ui_refresh();
}

static int may_sleep(spider_client_t *tab, int ignore_time) {
  if (!tab || tab == spider_tab_active() || tab->asleep || tab->sleep_pending || tab->closing ||
      tab->pinned || tab->is_private || tab->loading || !tab->browser || tab->dirty_frames > 0) {
    return 0;
  }
  char host[512];
  if (!spider_setting_bool("tabs.sleep", spider_url_host(tab->url, host, sizeof(host)) ? host
                                                                                    : NULL) &&
      !ignore_time) {
    return 0;
  }
  if (ignore_time) {
    return 1;
  }
  long long after = (long long)spider_setting_int("tabs.sleep-after", NULL) * 60;
  return now_seconds() - tab->last_seen >= after;
}

static void ask_to_sleep(spider_client_t *tab) {
  tab->sleep_pending = 1;
  char *js = g_strdup_printf(
      "(function(){var m=[].slice.call(document.querySelectorAll('video,audio'));"
      "var busy=m.some(function(e){return !e.paused&&!e.ended&&!e.muted&&e.volume>0;})"
      "||!!document.pictureInPictureElement||!!document.fullscreenElement;"
      "console.log('spider:sleep\\t%d\\t'+(busy?1:0));})();",
      tab->id);
  spider_exec_js(tab->browser, js);
  g_free(js);
}

int spider_tab_sleep_message(spider_client_t *client, const char *message) {
  if (!g_str_has_prefix(message, "spider:sleep\t")) {
    return 0;
  }
  const char *rest = message + strlen("spider:sleep\t");
  spider_client_t *tab = spider_tab_by_id(atoi(rest));
  const char *busy = strchr(rest, '\t');
  (void)client;
  if (!tab || !tab->sleep_pending) {
    return 1;
  }
  tab->sleep_pending = 0;
  if (busy && busy[1] == '1') {
    tab->last_seen = now_seconds();
    return 1;
  }
  if (tab == spider_tab_active() || tab->closing || tab->pinned || !tab->browser) {
    return 1;
  }
  tab->asleep = 1;
  tab->client.base.add_ref(&tab->client.base);
  close_host(tab);
  spider_ui_refresh();
  return 1;
}

int spider_tabs_sleep_now(int index) {
  int asked = 0;
  for (int i = 0; i < g_count; i++) {
    if ((index < 0 || i == index) && may_sleep(g_tabs[i], 1)) {
      ask_to_sleep(g_tabs[i]);
      asked++;
    }
  }
  return asked;
}

static gboolean sleep_tick(gpointer data) {
  (void)data;
  for (int i = 0; i < g_count; i++) {
    if (may_sleep(g_tabs[i], 0)) {
      ask_to_sleep(g_tabs[i]);
    }
  }
  return G_SOURCE_CONTINUE;
}

static void select_index(int index) {
  if (g_count == 0) {
    g_active = -1;
    spider_ui_refresh();
    return;
  }
  if (index < 0) {
    index = 0;
  }
  if (index >= g_count) {
    index = g_count - 1;
  }
  spider_client_t *before = spider_tab_active();
  g_active = index;
  if (before && before != g_tabs[g_active]) {
    g_last_id = before->id;
    before->last_seen = now_seconds();
  }
  g_tabs[g_active]->last_seen = now_seconds();
  g_tabs[g_active]->sleep_pending = 0;
  spider_tab_wake(g_tabs[g_active]);
  spider_ui_select_tab(g_tabs[g_active]);
  if (before != g_tabs[g_active]) {
    spider_lua_emit("tab_selected", g_tabs[g_active], NULL, NULL);
  }
}

void spider_tab_focus_last(void) {
  spider_client_t *last = spider_tab_by_id(g_last_id);
  if (!last) {
    spider_ui_flash("no previous tab");
    return;
  }
  select_index(spider_tab_index(last));
}

void spider_tab_move(spider_client_t *client, int index) {
  int from = spider_tab_index(client);
  if (from < 0 || g_count < 2) {
    return;
  }
  if (index < 0) {
    index = 0;
  }
  if (index >= g_count) {
    index = g_count - 1;
  }
  if (index == from) {
    return;
  }
  spider_client_t *active = spider_tab_active();
  if (from < index) {
    memmove(&g_tabs[from], &g_tabs[from + 1], (size_t)(index - from) * sizeof(*g_tabs));
  } else {
    memmove(&g_tabs[index + 1], &g_tabs[index], (size_t)(from - index) * sizeof(*g_tabs));
  }
  g_tabs[index] = client;
  g_active = spider_tab_index(active);
  spider_session_save();
  spider_ui_refresh();
}

void spider_tab_only(spider_client_t *keep) {
  spider_client_t **copy = g_new(spider_client_t *, g_count > 0 ? g_count : 1);
  int n = 0;
  for (int i = 0; i < g_count; i++) {
    if (g_tabs[i] != keep && !g_tabs[i]->pinned) {
      copy[n++] = g_tabs[i];
    }
  }
  for (int i = 0; i < n; i++) {
    spider_tab_close(copy[i]);
  }
  g_free(copy);
}

void spider_tab_devtools(spider_client_t *client, int toggle, int x, int y) {
  if (!client || !client->browser) {
    return;
  }
  cef_browser_host_t *host = client->browser->get_host(client->browser);
  if (!host) {
    return;
  }
  if (toggle && host->has_dev_tools(host)) {
    host->close_dev_tools(host);
    host->base.release(&host->base);
    return;
  }
  cef_window_info_t info = {0};
  info.size = sizeof(info);
  info.bounds.width = 1000;
  info.bounds.height = 700;
  cef_browser_settings_t settings = {0};
  settings.size = sizeof(settings);
  cef_point_t at = {x, y};
  host->show_dev_tools(host, &info, spider_devtools_client(), &settings,
                       x >= 0 && y >= 0 ? &at : NULL);
  host->base.release(&host->base);
}

void spider_tab_set_url(spider_client_t *client, const char *url) {
  spider_page_state_url_changed(client, client->url, url);
  free(client->url);
  client->url = strdup(url ? url : "");
  spider_session_save();
  if (client == spider_tab_active()) {
    spider_ui_refresh();
  }
}

spider_client_t *spider_tab_at(int index) {
  if (index < 0 || index >= g_count) {
    return NULL;
  }
  return g_tabs[index];
}

void spider_tab_select(int index) {
  select_index(index);
}

void spider_tab_set_title(spider_client_t *client, const char *title) {
  free(client->title);
  client->title = strdup(title ? title : "");
  if (client == spider_tab_active()) {
    spider_ui_refresh();
  }
}

void spider_tab_set_loading(spider_client_t *client, int loading) {
  client->loading = loading;
  if (!loading && !client->first_load_done) {
    client->first_load_done = 1;
    if (client->pending_url) {
      char *url = client->pending_url;
      client->pending_url = NULL;
      spider_open_url(client, url);
      free(url);
    }
  }
  if (client == spider_tab_active()) {
    spider_ui_refresh();
  }
}

void spider_open_url(spider_client_t *client, const char *text) {
  if (!client) {
    return;
  }
  char url[8192];
  spider_normalize_url(text, url, sizeof(url));
  if (spider_should_open_external(url)) {
    spider_open_external(url);
    return;
  }
  if (client->asleep && !client->browser) {
    free(client->url);
    client->url = strdup(url);
    spider_tab_wake(client);
    return;
  }
  if (!client->browser || !client->first_load_done) {
    free(client->pending_url);
    client->pending_url = strdup(url);
    return;
  }
  cef_frame_t *frame = client->browser->get_main_frame(client->browser);
  if (!frame) {
    return;
  }
  cef_string_t cef_url = spider_cef_string(url);
  frame->load_url(frame, &cef_url);
  cef_string_clear(&cef_url);
  frame->base.release(&frame->base);
}

static gboolean resize_later(gpointer data) {
  spider_resize_browser(data);
  return G_SOURCE_REMOVE;
}

static cef_request_context_t *g_private_context = NULL;
static int g_private_tabs = 0;

static cef_request_context_t *private_context(void) {
  if (!g_private_context) {
    cef_request_context_settings_t settings = {0};
    settings.size = sizeof(settings);
    settings.persist_session_cookies = 0;
    g_private_context = cef_request_context_create_context(&settings, NULL);
  }
  if (g_private_context) {
    g_private_context->base.base.add_ref(&g_private_context->base.base);
  }
  return g_private_context;
}

static void private_tab_gone(void) {
  if (g_private_tabs > 0 && --g_private_tabs == 0 && g_private_context) {
    g_private_context->base.base.release(&g_private_context->base.base);
    g_private_context = NULL;
  }
}

static void create_browser_view(spider_client_t *client, const char *url) {
  int x = 0;
  int y = 0;
  int w = 800;
  int h = 600;
  spider_ui_page_rect(&x, &y, &w, &h);
  if (w < 1) {
    w = 800;
  }
  if (h < 1) {
    h = 600;
  }

  cef_window_info_t info = {0};
  info.size = sizeof(info);
  info.parent_window = (cef_window_handle_t)spider_ui_native_window();
  info.bounds.x = 0;
  info.bounds.y = 0;
  info.bounds.width = w;
  info.bounds.height = h;
  info.windowless_rendering_enabled = 1;
  info.shared_texture_enabled = spider_gpu_ready();
  info.runtime_style = CEF_RUNTIME_STYLE_ALLOY;

  cef_browser_settings_t settings = {0};
  settings.size = sizeof(settings);
  settings.background_color = 0xFF000000;
  if (spider_gpu_ready()) {
    settings.windowless_frame_rate = 60;
  }
  char host[512] = "";
  spider_url_host(url, host, sizeof(host));
  if (!spider_config_javascript(host[0] ? host : NULL)) {
    settings.javascript = STATE_DISABLED;
  }
  if (!spider_config_images(host[0] ? host : NULL)) {
    settings.image_loading = STATE_DISABLED;
  }

  const char *ua = spider_setting_get("user-agent", host[0] ? host : NULL);
  (void)ua;
  cef_request_context_t *context = client->is_private ? private_context() : NULL;
  cef_string_t cef_url = spider_cef_string(url && url[0] ? url : "about:blank");
  cef_dictionary_value_t *extra = spider_adblock_extra_info();
  int created = cef_browser_host_create_browser(
      &info, &client->client, &cef_url, &settings, extra, context);
  cef_string_clear(&cef_url);
  if (!created) {
    client->client.base.release(&client->client.base);
  }
}

static spider_client_t *tab_create(const char *url, int index, int is_private) {
  spider_client_t *client = spider_client_create();
  client->url = strdup(url && url[0] ? url : "");
  client->is_private = is_private;
  client->last_seen = now_seconds();
  if (is_private) {
    g_private_tabs++;
  }
  if (index < 0 || index > g_count) {
    index = g_count;
  }
  g_tabs = realloc(g_tabs, (size_t)(g_count + 1) * sizeof(*g_tabs));
  memmove(&g_tabs[index + 1], &g_tabs[index],
          (size_t)(g_count - index) * sizeof(*g_tabs));
  g_tabs[index] = client;
  g_count++;
  spider_ui_add_tab(client);
  g_active = index;
  spider_ui_refresh();
  create_browser_view(client, url);
  spider_ui_select_tab(client);
  spider_session_save();
  spider_lua_emit("tab_created", client, NULL, NULL);
  return client;
}

spider_client_t *spider_tab_create_at(const char *url, int index) {
  return tab_create(url, index, 0);
}

spider_client_t *spider_tab_create(const char *url) {
  spider_client_t *active = spider_tab_active();
  int index = g_count;
  if (active && spider_setting_bool("tabs.open-next", NULL)) {
    index = spider_tab_index(active) + 1;
  }
  return tab_create(url, index, 0);
}

spider_client_t *spider_tab_create_private(const char *url) {
  spider_client_t *active = spider_tab_active();
  int index = active ? spider_tab_index(active) + 1 : g_count;
  return tab_create(url, index, 1);
}

static gboolean close_later(gpointer data) {
  spider_client_t *client = data;
  close_host(client);
  client->client.base.release(&client->client.base);
  return G_SOURCE_REMOVE;
}

void spider_tab_on_created(spider_client_t *client, cef_browser_t *browser) {
  browser->base.add_ref(&browser->base);
  client->browser = browser;
  spider_resize_browser(client);
  g_timeout_add(200, resize_later, client);
  if (client->closing) {
    client->client.base.add_ref(&client->client.base);
    g_idle_add(close_later, client);
    return;
  }
  if (client == spider_tab_active() &&
      spider_ui()->mode != SPIDER_MODE_COMMAND) {
    spider_ui_focus_browser(client);
  }
}

void spider_tab_on_closed(spider_client_t *client) {
  int index = find_tab(client);
  if (index >= 0 && client->asleep && !client->closing) {
    if (client->browser) {
      client->browser->base.release(&client->browser->base);
      client->browser = NULL;
    }
    spider_ui_remove_tab(client);
    client->page_w = 0;
    client->page_h = 0;
    client->loading = 0;
    if (client->wake_pending || client == spider_tab_active()) {
      spider_tab_wake(client);
    }
    spider_ui_refresh();
    return;
  }
  int was_asleep = client->asleep;
  if (index >= 0) {
    spider_lua_emit("tab_closed", client, client->url, NULL);
    spider_lua_tab_closed(client);
    spider_menu_tab_closed(client);
    if (client->is_private) {
      private_tab_gone();
    }
  }
  if (client->browser) {
    client->browser->base.release(&client->browser->base);
    client->browser = NULL;
  }
  if (index >= 0) {
    spider_ui_remove_tab(client);
    memmove(&g_tabs[index], &g_tabs[index + 1],
            (size_t)(g_count - index - 1) * sizeof(*g_tabs));
    g_count--;
    if (g_active > index) {
      g_active--;
    } else if (g_active >= g_count) {
      g_active = g_count - 1;
    }
  }
  if (was_asleep) {
    client->asleep = 0;
    client->client.base.release(&client->client.base);
  }
  if (g_count == 0) {
    g_active = -1;
    spider_session_save();
    spider_ui_refresh();
    spider_note_tab_closed();
    return;
  }
  if (index >= 0) {
    select_index(g_active);
  }
  spider_session_save();
  spider_note_tab_closed();
}

static void close_host(spider_client_t *client) {
  if (!client->browser) {
    return;
  }
  cef_browser_host_t *host = client->browser->get_host(client->browser);
  if (!host) {
    return;
  }
  host->close_browser(host, client->force_unload ? 1 : 0);
  host->base.release(&host->base);
}

void spider_tab_close(spider_client_t *client) {
  if (!client || client->closing) {
    return;
  }
  if (client->pinned && !spider_tab_force_close()) {
    spider_ui_flash("tab is pinned (tab-close -f, or tab-pin to unpin)");
    return;
  }
  if (spider_page_ask_close(client)) {
    return;
  }
  if (client->url && client->url[0] && strcmp(client->url, "about:blank") != 0) {
    spider_remember_closed(client->url, spider_tab_index(client));
  }
  client->closing = 1;
  if (client->asleep && !client->browser) {
    spider_tab_on_closed(client);
    return;
  }
  close_host(client);
}

void spider_tab_step(int delta) {
  if (g_count <= 1) {
    return;
  }
  int index = ((g_active + delta) % g_count + g_count) % g_count;
  select_index(index);
}

static int g_force_close = 0;

int spider_tab_force_close(void) {
  return g_force_close;
}

void spider_tab_close_forced(spider_client_t *client) {
  g_force_close = 1;
  spider_tab_close(client);
  g_force_close = 0;
}

void spider_tabs_close_devtools(void) {
  for (int i = 0; i < g_count; i++) {
    spider_client_t *tab = g_tabs[i];
    if (!tab || !tab->browser) {
      continue;
    }
    cef_browser_host_t *host = tab->browser->get_host(tab->browser);
    if (host) {
      if (host->has_dev_tools(host)) {
        host->close_dev_tools(host);
      }
      host->base.release(&host->base);
    }
  }
}

void spider_tabs_close_all(void) {
  spider_client_t **copy = NULL;
  int count = g_count;
  if (count > 0) {
    copy = malloc((size_t)count * sizeof(*copy));
    memcpy(copy, g_tabs, (size_t)count * sizeof(*copy));
  }
  for (int i = 0; i < count; i++) {
    spider_tab_close_forced(copy[i]);
  }
  free(copy);
}

static gboolean emit_startup(gpointer data) {
  (void)data;
  spider_lua_emit("startup", NULL, NULL, NULL);
  return G_SOURCE_REMOVE;
}

void spider_try_boot(void) {
  static int booted = 0;
  if (booted || !spider_ui()->window) {
    return;
  }
  booted = 1;
  spider_config_load();
  spider_settings_go_live();
  g_idle_add_full(G_PRIORITY_DEFAULT, emit_startup, NULL, NULL);
  g_timeout_add_seconds(60, sleep_tick, NULL);
  spider_update_start();
  spider_adblock_start();
  spider_home_url();
  spider_apply_cookies();
  spider_apply_color_scheme();
  spider_apply_spellcheck();
  const char *cli = spider_startup_url();
  int is_private = strcmp(spider_startup_target(), "private") == 0;
  if (cli && cli[0]) {
    char **urls = g_strsplit(cli, "\n", -1);
    int opened = 0;
    for (int i = 0; urls[i]; i++) {
      if (!urls[i][0]) {
        continue;
      }
      char url[8192];
      spider_normalize_url(urls[i], url, sizeof(url));
      if (spider_should_open_external(url)) {
        spider_open_external(url);
        continue;
      }
      if (is_private) {
        spider_tab_create_private(url);
      } else {
        spider_tab_create(url);
      }
      opened++;
    }
    g_strfreev(urls);
    if (opened == 0) {
      spider_tab_create(spider_config_home());
    } else if (opened > 1) {
      spider_tab_select(0);
    }
    return;
  }
  if (is_private) {
    spider_tab_create_private(spider_config_home());
    return;
  }
  int ask = spider_config_restore() && spider_session_keep_previous();
  spider_tab_create(spider_config_home());
  if (ask) {
    spider_ui_confirm("session", "restore previous session? y/n");
  }
}

void spider_ui_focus_browser(spider_client_t *client) {
  if (!client || !client->browser) {
    return;
  }
  cef_browser_host_t *host = client->browser->get_host(client->browser);
  if (!host) {
    return;
  }
  if (host->set_focus) {
    host->set_focus(host, 1);
  }
  host->base.release(&host->base);
}

void spider_resize_browser(spider_client_t *client) {
  if (!client || !client->browser) {
    return;
  }
  cef_browser_host_t *host = client->browser->get_host(client->browser);
  if (!host) {
    return;
  }
  if (host->was_resized) {
    host->was_resized(host);
  }
  if (host->notify_screen_info_changed) {
    host->notify_screen_info_changed(host);
  }
  host->base.release(&host->base);
}
