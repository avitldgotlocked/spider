#include "spider.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <gio/gio.h>
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

#include "include/capi/cef_request_context_capi.h"
#include "include/capi/cef_values_capi.h"

#define SPIDER_MARKER "\x1eSPIDER\x1e"
#define SPIDER_CLOSED_MAX 50

typedef struct {
  spider_client_t *client;
  char *path;
  char *title;
} spider_edit_t;




typedef struct {
  char *url;
  int index;
} spider_closed_t;

static spider_closed_t g_closed[SPIDER_CLOSED_MAX];
static int g_closed_count = 0;

static int g_editor_busy = 0;

static const char *k_content_hook =
    "(function(){"
    "if(window.__spiderHook)return; window.__spiderHook=1;"
    "function editable(el){"
    "if(!el||!el.matches)return false;"
    "if(el.isContentEditable)return true;"
    "var tag=(el.tagName||'').toLowerCase();"
    "if(tag==='textarea')return true;"
    "if(tag!=='input')return false;"
    "var type=(el.type||'text').toLowerCase();"
    "return ['text','search','email','url','password','tel','number'].indexOf(type)>=0;}"
    "document.addEventListener('focusin',function(ev){"
    "console.log('spider:focus '+(editable(ev.target)?'1':'0'));},true);"
    "function userField(form){"
    "var all=Array.prototype.slice.call(form.querySelectorAll('input'));"
    "var named=all.filter(function(i){var t=(i.type||'text').toLowerCase();"
    "if(t!=='text'&&t!=='email'&&t!=='tel')return false;"
    "var hint=((i.autocomplete||'')+' '+(i.name||'')+' '+(i.id||'')).toLowerCase();"
    "return t==='email'||/user|login|email|account|identifier/.test(hint);});"
    "return named.filter(function(i){return i.value;})[0]||null;}"
    "document.addEventListener('submit',function(ev){"
    "var form=ev.target; if(!form||!form.querySelector)return;"
    "var pass=Array.prototype.slice.call(form.querySelectorAll('input[type=password]'))"
    ".filter(function(i){return i.value;})[0];"
    "var user=userField(form);"
    "if(!pass&&!user)return;"
    "console.log('spider:login\\t'+location.host+'\\t'+(user?user.value:'')+'\\t'+(pass?pass.value:''));"
    "},true);})();";


static cef_browser_host_t *host_of(spider_client_t *client) {
  if (!client || !client->browser) {
    return NULL;
  }
  return client->browser->get_host(client->browser);
}

static void host_done(cef_browser_host_t *host) {
  if (host) {
    host->base.release(&host->base);
  }
}

void spider_scroll(spider_client_t *client, int dx, int dy) {
  char js[96];
  snprintf(js, sizeof(js), "window.scrollBy(%d,%d);", dx, dy);
  spider_exec_js(client ? client->browser : NULL, js);
}

void spider_page(spider_client_t *client, int down) {
  spider_exec_js(client ? client->browser : NULL,
                 down ? "window.scrollBy(0, Math.round(window.innerHeight));"
                      : "window.scrollBy(0, -Math.round(window.innerHeight));");
}

void spider_scroll_edge(spider_client_t *client, int bottom) {
  spider_exec_js(client ? client->browser : NULL,
                 bottom
                     ? "window.scrollTo(0, document.documentElement.scrollHeight);"
                     : "window.scrollTo(0, 0);");
}

void spider_scroll_percent(spider_client_t *client, int percent) {
  char js[160];
  snprintf(js, sizeof(js),
           "window.scrollTo(window.scrollX,(document.documentElement.scrollHeight-"
           "window.innerHeight)*%d/100);",
           percent);
  spider_exec_js(client ? client->browser : NULL, js);
}

void spider_history(spider_client_t *client, int forward) {
  if (!client || !client->browser) {
    return;
  }
  cef_browser_t *browser = client->browser;
  if (forward) {
    if (browser->can_go_forward(browser)) {
      browser->go_forward(browser);
    }
  } else if (browser->can_go_back(browser)) {
    browser->go_back(browser);
  }
}

void spider_reload(spider_client_t *client) {
  if (client && client->browser) {
    client->browser->reload(client->browser);
  }
}

void spider_reload_bypass(spider_client_t *client) {
  if (client && client->browser && client->browser->reload_ignore_cache) {
    client->browser->reload_ignore_cache(client->browser);
  } else {
    spider_reload(client);
  }
}

void spider_stop(spider_client_t *client) {
  if (client && client->browser) {
    client->browser->stop_load(client->browser);
  }
}

void spider_zoom(spider_client_t *client, int direction) {
  cef_browser_host_t *host = host_of(client);
  if (!host) {
    return;
  }
  if (direction == 0) {
    host->set_zoom_level(host, 0);
  } else {
    double level = host->get_zoom_level(host);
    host->set_zoom_level(host, level + (direction > 0 ? 0.5 : -0.5));
  }
  host_done(host);
}

void spider_zoom_factor(spider_client_t *client, double factor) {
  cef_browser_host_t *host = host_of(client);
  if (!host) {
    return;
  }
  if (factor < 0.25) {
    factor = 0.25;
  }
  if (factor > 5.0) {
    factor = 5.0;
  }
  host->set_zoom_level(host, log(factor) / log(1.2));
  host_done(host);
}

void spider_find(spider_client_t *client, const char *text, int find_next) {
  spider_ui_t *ui = spider_ui();
  if (!find_next) {
    snprintf(ui->find_text, sizeof(ui->find_text), "%s", text ? text : "");
  }
  const char *query = ui->find_text;
  cef_browser_host_t *host = host_of(client);
  if (!host) {
    return;
  }
  if (!query[0]) {
    host->stop_finding(host, 1);
    host_done(host);
    spider_ui_flash("no search");
    return;
  }
  cef_string_t value = spider_cef_string(query);
  host->find(host, &value, 1, 0, find_next ? 1 : 0);
  cef_string_clear(&value);
  host_done(host);
}

void spider_find_prev(spider_client_t *client) {
  spider_ui_t *ui = spider_ui();
  const char *query = ui->find_text;
  cef_browser_host_t *host = host_of(client);
  if (!host) {
    return;
  }
  if (!query[0]) {
    host_done(host);
    spider_ui_show_prompt(SPIDER_PROMPT_FIND);
    return;
  }
  cef_string_t value = spider_cef_string(query);
  host->find(host, &value, 0, 0, 1);
  cef_string_clear(&value);
  host_done(host);
}

static void finish_edit(GPid pid, gint status, gpointer data) {
  (void)status;
  spider_edit_t *job = data;
  g_spawn_close_pid(pid);
  g_editor_busy = 0;
  char *contents = NULL;
  if (!g_file_get_contents(job->path, &contents, NULL, NULL)) {
    contents = g_strdup("");
  }
  if (job->client && spider_tab_index(job->client) >= 0) {
    char *value = spider_json_string(contents);
    char *title = spider_json_string(job->title ? job->title : "");
    char *js = g_strdup_printf(
        "(function(){var el=document.querySelector('[data-spider-edit]');"
        "if(el){el.removeAttribute('data-spider-edit');"
        "if(el.isContentEditable){el.innerText=%s;}"
        "else{el.focus();el.value=%s;"
        "el.dispatchEvent(new Event('input',{bubbles:true}));"
        "el.dispatchEvent(new Event('change',{bubbles:true}));}}"
        "document.title=%s;})();",
        value, value, title);
    spider_exec_js(job->client->browser, js);
    g_free(js);
    g_free(value);
    g_free(title);
  }
  unlink(job->path);
  g_free(contents);
  g_free(job->path);
  g_free(job->title);
  g_free(job);
}

GPid spider_editor_spawn(const char *path) {
  const char *editor = spider_config_editor();
  if (!editor || !editor[0]) {
    spider_ui_flash("set editor");
    return 0;
  }
  char *editor_name = g_strdup(editor);
  char *editor_space = strchr(editor_name, ' ');
  if (editor_space) {
    *editor_space = '\0';
  }
  const char *base = strrchr(editor_name, '/');
  base = base ? base + 1 : editor_name;
  char *quoted = g_shell_quote(path);
  char *inner = g_strdup_printf("exec %s %s", editor, quoted);
  g_free(quoted);
#ifdef _WIN32
  int tty = 0;
#else
  int tty = strcmp(base, "vi") == 0 || strcmp(base, "vim") == 0 ||
            strcmp(base, "nvim") == 0 || strcmp(base, "nano") == 0 ||
            strcmp(base, "emacs") == 0 || strcmp(base, "hx") == 0 ||
            strcmp(base, "micro") == 0 || strcmp(base, "ed") == 0 ||
            strcmp(base, "joe") == 0 || strcmp(base, "kak") == 0;
#endif
  const char *terminal = g_getenv("TERMINAL");
  if (!terminal || !terminal[0]) {
    terminal = "xterm";
  }
  char *argv[64];
  int argc = 0;
  GError *error = NULL;
  char **parsed = NULL;
  if (tty) {
    argv[0] = (char *)terminal;
    argv[1] = "-e";
    argv[2] = "sh";
    argv[3] = "-c";
    argv[4] = inner;
    argv[5] = NULL;
  } else if (!g_shell_parse_argv(editor, &argc, &parsed, &error) || argc > 60) {
    spider_ui_flash(error ? error->message : "bad EDITOR");
    g_clear_error(&error);
    g_free(inner);
    g_free(editor_name);
    return 0;
  } else {
    for (int i = 0; i < argc; i++) {
      argv[i] = parsed[i];
    }
    argv[argc] = (char *)path;
    argv[argc + 1] = NULL;
  }
  GPid pid = 0;
  int spawned = g_spawn_async(NULL, argv, NULL,
                              G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD, NULL, NULL,
                              &pid, &error);
  g_strfreev(parsed);
  g_free(inner);
  g_free(editor_name);
  if (!spawned) {
    spider_ui_flash(error ? error->message : "could not start the editor");
    g_clear_error(&error);
    return 0;
  }
  return pid;
}

static void begin_edit(spider_client_t *client, const char *value) {
  if (g_editor_busy) {
    spider_ui_flash("editor is open");
    return;
  }
  char *path = g_strdup_printf("%s/spider-edit-XXXXXX", g_get_tmp_dir());
  int fd = g_mkstemp(path);
  if (fd < 0) {
    g_free(path);
    spider_ui_flash("could not create a file");
    return;
  }
  if (value && value[0]) {
    ssize_t written = write(fd, value, strlen(value));
    (void)written;
  }
  close(fd);
  GPid pid = spider_editor_spawn(path);
  if (!pid) {
    unlink(path);
    g_free(path);
    return;
  }
  spider_edit_t *job = g_new0(spider_edit_t, 1);
  job->client = client;
  job->path = path;
  job->title = g_strdup(client && client->title ? client->title : "spider");
  g_editor_busy = 1;
  g_child_watch_add(pid, finish_edit, job);
}

void spider_edit_field(spider_client_t *client) {
  spider_exec_js(
      client ? client->browser : NULL,
      "(function(){var el=document.activeElement;"
      "var ok=el&&(el.tagName==='INPUT'||el.tagName==='TEXTAREA'||el.isContentEditable);"
      "if(!ok||el.disabled||el.readOnly){document.title='\\u001eSPIDER\\u001e\\u001f';return;}"
      "el.setAttribute('data-spider-edit','1');"
      "var v=el.isContentEditable?el.innerText:el.value;"
      "document.title='\\u001eSPIDER\\u001e'+v;})();");
}

int spider_take_editor_title(spider_client_t *client, const char *title) {
  if (!title) {
    return 0;
  }
  if (strncmp(title, SPIDER_MARKER, strlen(SPIDER_MARKER)) != 0) {
    return 0;
  }
  const char *payload = title + strlen(SPIDER_MARKER);
  if (payload[0] == '\x1f' && payload[1] == '\0') {
    spider_ui_flash("no field");
    return 1;
  }
  begin_edit(client, payload);
  return 1;
}

void spider_tab_goto(int number) {
  if (number <= 0) {
    return;
  }
  spider_tab_select(number - 1);
}

void spider_buffer(const char *stem) {
  if (!stem) {
    stem = "";
  }
  for (int i = 0; i < spider_tab_count(); i++) {
    spider_client_t *tab = spider_tab_at(i);
    if (!tab) {
      continue;
    }
    const char *title = tab->title ? tab->title : "";
    const char *url = tab->url ? tab->url : "";
    if ((stem[0] && g_strrstr(title, stem)) || (stem[0] && g_strrstr(url, stem)) ||
        g_strstr_len(title, -1, stem) || g_strstr_len(url, -1, stem)) {
      spider_tab_select(i);
      return;
    }
  }
  spider_ui_flash("no tab");
}

int spider_should_open_external(const char *url) {
  if (!url || !url[0]) {
    return 0;
  }
  if (g_ascii_strncasecmp(url, "http:", 5) == 0 ||
      g_ascii_strncasecmp(url, "https:", 6) == 0 ||
      g_ascii_strncasecmp(url, "file:", 5) == 0 ||
      g_ascii_strncasecmp(url, "about:", 6) == 0 ||
      g_ascii_strncasecmp(url, "data:", 5) == 0 ||
      g_ascii_strncasecmp(url, "blob:", 5) == 0 ||
      g_ascii_strncasecmp(url, "view-source:", 12) == 0 ||
      g_ascii_strncasecmp(url, "devtools:", 9) == 0 ||
      g_ascii_strncasecmp(url, "chrome:", 7) == 0 ||
      g_ascii_strncasecmp(url, "chrome-extension:", 17) == 0 ||
      g_ascii_strncasecmp(url, "javascript:", 11) == 0) {
    return 0;
  }
  const char *colon = strchr(url, ':');
  if (!colon || colon == url) {
    return 0;
  }
  for (const char *p = url; p < colon; p++) {
    if (!g_ascii_isalnum(*p) && *p != '+' && *p != '.' && *p != '-') {
      return 0;
    }
  }
  return 1;
}

void spider_open_with_system(const char *target) {
#ifdef _WIN32
  wchar_t *wide = (wchar_t *)g_utf8_to_utf16(target, -1, NULL, NULL, NULL);
  if (!wide || (INT_PTR)ShellExecuteW(NULL, L"open", wide, NULL, NULL, SW_SHOWNORMAL) <= 32) {
    spider_ui_flash("could not open");
  }
  g_free(wide);
#else
  char *argv[] = {"xdg-open", (char *)target, NULL};
  GError *error = NULL;
  if (!g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL,
                     &error)) {
    spider_ui_flash(error ? error->message : "could not open");
    g_clear_error(&error);
  }
#endif
}

void spider_open_external(const char *url) {
  if (!url || !url[0]) {
    return;
  }
  spider_open_with_system(url);
}

void spider_apply_site(spider_client_t *client) {
  if (!client) {
    return;
  }
  char host[512];
  spider_url_host(client->url ? client->url : "", host, sizeof(host));
  spider_zoom_factor(client, spider_config_zoom_for_host(host));
}

static void set_pref_value(cef_preference_manager_t *prefs, const char *name,
                           cef_value_t *value) {
  if (!prefs || !value) {
    return;
  }
  cef_string_t key = spider_cef_string(name);
  cef_string_t error = {0};
  prefs->set_preference(prefs, &key, value, &error);
  cef_string_clear(&key);
  cef_string_clear(&error);
}

void spider_apply_spellcheck(void) {
  cef_request_context_t *ctx = cef_request_context_get_global_context();
  if (!ctx) {
    return;
  }
  const char *langs = spider_setting_get("spellcheck", NULL);
  int on = langs && langs[0];
  cef_value_t *enable = cef_value_create();
  if (enable) {
    enable->set_bool(enable, on);
    set_pref_value(&ctx->base, "browser.enable_spellchecking", enable);
  }
  if (on) {
    cef_list_value_t *list = cef_list_value_create();
    char **parts = g_strsplit(langs, ",", -1);
    size_t n = 0;
    for (int i = 0; parts[i]; i++) {
      g_strstrip(parts[i]);
      if (parts[i][0]) {
        cef_string_t lang = spider_cef_string(parts[i]);
        list->set_string(list, n++, &lang);
        cef_string_clear(&lang);
      }
    }
    g_strfreev(parts);
    cef_value_t *value = cef_value_create();
    if (value) {
      value->set_list(value, list);
      set_pref_value(&ctx->base, "spellcheck.dictionaries", value);
    }
  }
  ctx->base.base.release(&ctx->base.base);
}

void spider_apply_cookies(void) {
  cef_request_context_t *ctx = cef_request_context_get_global_context();
  if (!ctx) {
    return;
  }
  const char *mode = spider_config_cookies();
  int never = strcmp(mode, "never") == 0;
  int third = never || strcmp(mode, "no-third-party") == 0;
  cef_value_t *flag = cef_value_create();
  if (flag) {
    flag->set_bool(flag, third);
    set_pref_value(&ctx->base, "profile.block_third_party_cookies", flag);
  }
  cef_value_t *controls = cef_value_create();
  if (controls) {
    controls->set_int(controls, third ? 1 : 0);
    set_pref_value(&ctx->base, "profile.cookie_controls_mode", controls);
  }
  if (never) {
    cef_value_t *cookies = cef_value_create();
    if (cookies) {
      cookies->set_int(cookies, 2);
      set_pref_value(&ctx->base, "profile.default_content_setting_values.cookies",
                     cookies);
    }
  }
}

void spider_apply_color_scheme(void) {
  cef_request_context_t *ctx = cef_request_context_get_global_context();
  if (!ctx || !ctx->set_chrome_color_scheme) {
    return;
  }
  const char *scheme = spider_config_color_scheme();
  cef_color_variant_t variant = CEF_COLOR_VARIANT_DARK;
  if (strcmp(scheme, "light") == 0) {
    variant = CEF_COLOR_VARIANT_LIGHT;
  } else if (strcmp(scheme, "system") == 0) {
    variant = CEF_COLOR_VARIANT_SYSTEM;
  }
  ctx->set_chrome_color_scheme(ctx, variant, 0);
  int count = spider_tab_count();
  for (int i = 0; i < count; i++) {
    spider_reload(spider_tab_at(i));
  }
}

static int glob_match(const char *pat, const char *text) {
  if (!pat || !text) {
    return 0;
  }
  GPatternSpec *spec = g_pattern_spec_new(pat);
  int ok = g_pattern_spec_match_string(spec, text);
  g_pattern_spec_free(spec);
  return ok;
}

void spider_inject_content(spider_client_t *client) {
  if (!client || !client->browser) {
    return;
  }
  spider_exec_js(client->browser, k_content_hook);
  spider_exec_js(client->browser, spider_statusbar_scroll_script());
  char *dir = g_build_filename(g_get_user_config_dir(), "spider", NULL);
  char *scripts = g_build_filename(dir, "userscripts", NULL);
  char *styles = g_build_filename(dir, "styles", NULL);
  GDir *folder = g_dir_open(scripts, 0, NULL);
  if (folder) {
    const char *name = NULL;
    while ((name = g_dir_read_name(folder))) {
      if (!g_str_has_suffix(name, ".js")) {
        continue;
      }
      char *path = g_build_filename(scripts, name, NULL);
      char *body = NULL;
      if (g_file_get_contents(path, &body, NULL, NULL) && body) {
        int allowed = 1;
        char *cursor = body;
        while (cursor && *cursor) {
          while (*cursor == ' ') {
            cursor++;
          }
          if (strncmp(cursor, "// @match ", 10) == 0 ||
              strncmp(cursor, "// @include ", 12) == 0) {
            allowed = 0;
            const char *pat = cursor + (cursor[4] == 'm' ? 10 : 12);
            char pattern[512];
            size_t n = 0;
            while (pat[n] && pat[n] != '\n' && n + 1 < sizeof(pattern)) {
              pattern[n] = pat[n];
              n++;
            }
            pattern[n] = '\0';
            g_strstrip(pattern);
            if (glob_match(pattern, client->url ? client->url : "")) {
              allowed = 1;
              break;
            }
          } else if (cursor[0] && cursor[0] != '/' && cursor[0] != '\n') {
            break;
          }
          cursor = strchr(cursor, '\n');
          cursor = cursor ? cursor + 1 : NULL;
        }
        if (allowed) {
          spider_exec_js(client->browser, body);
        }
      }
      g_free(body);
      g_free(path);
    }
    g_dir_close(folder);
  }
  folder = g_dir_open(styles, 0, NULL);
  if (folder) {
    const char *name = NULL;
    while ((name = g_dir_read_name(folder))) {
      if (!g_str_has_suffix(name, ".css")) {
        continue;
      }
      char *path = g_build_filename(styles, name, NULL);
      char *css = NULL;
      if (g_file_get_contents(path, &css, NULL, NULL) && css) {
        char *quoted = spider_json_string(css);
        char *js = g_strdup_printf(
            "(function(){var s=document.createElement('style');s.textContent=%s;"
            "(document.head||document.documentElement).appendChild(s);})();",
            quoted);
        spider_exec_js(client->browser, js);
        g_free(js);
        g_free(quoted);
      }
      g_free(css);
      g_free(path);
    }
    g_dir_close(folder);
  }
  g_free(scripts);
  g_free(styles);
  g_free(dir);
}

typedef struct {
  cef_pdf_print_callback_t callback;
  atomic_int refs;
} pdf_callback_t;

static void CEF_CALLBACK pdf_add_ref(cef_base_ref_counted_t *base) {
  atomic_fetch_add(&((pdf_callback_t *)base)->refs, 1);
}

static int CEF_CALLBACK pdf_release(cef_base_ref_counted_t *base) {
  pdf_callback_t *cb = (pdf_callback_t *)base;
  if (atomic_fetch_sub(&cb->refs, 1) == 1) {
    g_free(cb);
    return 1;
  }
  return 0;
}

static int CEF_CALLBACK pdf_has_one_ref(cef_base_ref_counted_t *base) {
  return atomic_load(&((pdf_callback_t *)base)->refs) == 1;
}

static int CEF_CALLBACK pdf_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  return atomic_load(&((pdf_callback_t *)base)->refs) >= 1;
}

static gboolean pdf_report(gpointer data) {
  char *msg = data;
  spider_ui_flash(msg);
  spider_message(SPIDER_MSG_INFO, "%s", msg);
  g_free(msg);
  return G_SOURCE_REMOVE;
}

static void CEF_CALLBACK pdf_finished(cef_pdf_print_callback_t *self, const cef_string_t *path,
                                      int ok) {
  (void)self;
  char *where = spider_cef_to_utf8(path);
  g_idle_add(pdf_report, ok ? g_strdup_printf("saved %s", where)
                            : g_strdup_printf("PDF export failed: %s", where));
  g_free(where);
}


void spider_print_pdf(spider_client_t *client, const char *path) {
  cef_browser_host_t *host = host_of(client);
  if (!host || !host->print_to_pdf) {
    host_done(host);
    return;
  }
  char *target = NULL;
  if (path && path[0]) {
    target = path[0] == '~' ? g_build_filename(g_get_home_dir(), path + 1, NULL) : g_strdup(path);
  } else {
    char *dir = spider_download_directory();
    char *name = g_strdup(client->title && client->title[0] ? client->title : "page");
    for (char *p = name; *p; p++) {
      if (*p == '/' || *p == '\\' || *p == ':' || (unsigned char)*p < 32) {
        *p = '_';
      }
    }
    char *file = g_strdup_printf("%.80s.pdf", name);
    target = g_build_filename(dir, file, NULL);
    g_free(file);
    g_free(name);
    g_free(dir);
  }
  pdf_callback_t *cb = g_new0(pdf_callback_t, 1);
  cb->callback.base.size = sizeof(cef_pdf_print_callback_t);
  cb->callback.base.add_ref = pdf_add_ref;
  cb->callback.base.release = pdf_release;
  cb->callback.base.has_one_ref = pdf_has_one_ref;
  cb->callback.base.has_at_least_one_ref = pdf_has_at_least_one_ref;
  cb->callback.on_pdf_print_finished = pdf_finished;
  atomic_store(&cb->refs, 1);
  cef_pdf_print_settings_t settings = {0};
  settings.size = sizeof(settings);
  settings.print_background = 1;
  cef_string_t cef_path = spider_cef_string(target);
  host->print_to_pdf(host, &cef_path, &settings, &cb->callback);
  cef_string_clear(&cef_path);
  host_done(host);
  spider_ui_flash("printing to PDF...");
  g_free(target);
}

void spider_tab_mute(spider_client_t *client) {
  cef_browser_host_t *host = host_of(client);
  if (!host || !host->set_audio_muted) {
    host_done(host);
    return;
  }
  int muted = host->is_audio_muted ? host->is_audio_muted(host) : client->muted;
  host->set_audio_muted(host, !muted);
  client->muted = !muted;
  host_done(host);
  spider_ui_flash(client->muted ? "muted" : "unmuted");
  spider_ui_refresh();
}

void spider_download_url(spider_client_t *client, const char *url) {
  cef_browser_host_t *host = host_of(client);
  if (host && host->start_download && url && url[0]) {
    cef_string_t value = spider_cef_string(url);
    host->start_download(host, &value);
    cef_string_clear(&value);
  }
  host_done(host);
}

void spider_page_message(spider_client_t *client, const char *message) {
  if (!message) {
    return;
  }
  if (spider_hints_message(client, message) || spider_caret_message(client, message) ||
      spider_marks_message(client, message) || spider_spawn_message(client, message) ||
      spider_lua_eval_message(client, message) || spider_statusbar_message(client, message) ||
      spider_settings_page_message(client, message) ||
      spider_tab_sleep_message(client, message) ||
      spider_guard_click_message(client, message) ||
      spider_page_state_message(client, message)) {
    return;
  }
  if (g_str_has_prefix(message, "spider:focus ")) {
    if (message[13] == '1' && spider_ui()->mode == SPIDER_MODE_NORMAL) {
      spider_ui_set_mode(SPIDER_MODE_INSERT);
    }
    return;
  }
  if (g_str_has_prefix(message, "spider:login\t")) {
    char *copy = g_strdup(message + 13);
    char *host = copy;
    char *user = strchr(host, '\t');
    if (!user) {
      g_free(copy);
      return;
    }
    *user++ = '\0';
    char *pass = strchr(user, '\t');
    if (!pass) {
      g_free(copy);
      return;
    }
    *pass++ = '\0';
    spider_login_offer(host, user, pass);
    g_free(copy);
  }
}



void spider_confirm_result(int yes) {
  const char *kind = spider_ui()->confirm_kind;
  if (strcmp(kind, "lua") == 0) {
    spider_lua_confirm_finish(yes);
    return;
  }
  if (strcmp(kind, "close-tab") == 0) {
    spider_page_close_answer(yes);
    return;
  }
  if (strcmp(kind, "quit-unsaved") == 0) {
    spider_page_quit_answer(yes);
    return;
  }
  if (strcmp(kind, "unload") == 0) {
    spider_page_unload_answer(yes);
    return;
  }
  if (strcmp(kind, "redirect") == 0) {
    spider_guard_answer(yes);
    return;
  }
  if (strcmp(kind, "import-delete") == 0) {
    spider_import_delete_finish(yes);
    return;
  }
  if (strcmp(kind, "plugin-install") == 0) {
    spider_plugin_install_finish(yes);
    return;
  }
  if (strcmp(kind, "session") == 0) {
    if (!yes) {
      spider_session_drop_previous();
      return;
    }
    spider_client_t *start = spider_tab_count() == 1 ? spider_tab_at(0) : NULL;
    if (start && !spider_is_home_url(start->url)) {
      start = NULL;
    }
    if (spider_session_restore_previous() && start) {
      spider_tab_close(start);
    }
    return;
  }
  if (strcmp(kind, "login") == 0) {
    spider_login_confirm(yes);
  }
}


void spider_show_help(void) {
  if (spider_ui()->mode == SPIDER_MODE_HELP) {
    spider_close_overlay(spider_tab_active());
    return;
  }
  char *text = spider_key_menu();
  spider_ui_set_mode(SPIDER_MODE_HELP);
  spider_ui_set_panel(text);
  g_free(text);
}

void spider_list_move(int delta) {
  spider_mode_t mode = spider_ui()->mode;
  if (mode == SPIDER_MODE_HISTORY) {
    spider_history_move(delta);
    return;
  }
  if (mode == SPIDER_MODE_HELP) {
    spider_ui_panel_scroll(delta);
    return;
  }
  if (mode == SPIDER_MODE_DOWNLOADS) {
    spider_downloads_move(delta);
  }
}

void spider_list_open(void) {
  spider_mode_t mode = spider_ui()->mode;
  if (mode == SPIDER_MODE_HISTORY) {
    spider_history_activate();
    return;
  }
  if (mode == SPIDER_MODE_DOWNLOADS) {
    spider_downloads_open();
  }
}

void spider_close_overlay(spider_client_t *client) {
  if (spider_ui()->mode == SPIDER_MODE_HINTS) {
    spider_hints_clear(client);
  }
  if (spider_ui()->mode == SPIDER_MODE_CARET) {
    spider_caret_leave(client);
  }
  spider_ui_set_mode(SPIDER_MODE_NORMAL);
}

void spider_leave_mode(spider_client_t *client) {
  if (spider_ui()->mode == SPIDER_MODE_INSERT) {
    spider_exec_js(client ? client->browser : NULL,
                   "if(document.activeElement) document.activeElement.blur();");
  }
  spider_stop(client);
  cef_browser_host_t *host = host_of(client);
  if (host) {
    if (host->is_fullscreen && host->exit_fullscreen && host->is_fullscreen(host)) {
      host->exit_fullscreen(host, 1);
    }
    host->stop_finding(host, 1);
    host_done(host);
  }
  spider_close_overlay(client);
}

void spider_remember_closed(const char *url, int index) {
  if (!url || !url[0]) {
    return;
  }
  if (g_closed_count == SPIDER_CLOSED_MAX) {
    g_free(g_closed[0].url);
    memmove(&g_closed[0], &g_closed[1],
            sizeof(g_closed[0]) * (SPIDER_CLOSED_MAX - 1));
    g_closed_count--;
  }
  g_closed[g_closed_count].url = g_strdup(url);
  g_closed[g_closed_count].index = index;
  g_closed_count++;
}

void spider_reopen_tab(void) {
  if (g_closed_count == 0) {
    spider_ui_flash("no closed tabs");
    return;
  }
  spider_closed_t row = g_closed[--g_closed_count];
  spider_tab_create_at(row.url, row.index);
  g_free(row.url);
}
