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
#include <wincred.h>
#else
#include <libsecret/secret.h>
#endif

#include "include/capi/cef_request_context_capi.h"
#include "include/capi/cef_values_capi.h"

#define SPIDER_MARKER "\x1eSPIDER\x1e"
#define SPIDER_CLOSED_MAX 50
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

typedef struct {
  char *url;
  char *title;
} spider_bookmark_t;

typedef struct {
  char *host;
  char *user;
  char *pass;
} spider_login_t;

typedef struct {
  spider_client_t *client;
  char *path;
  char *title;
} spider_edit_t;

static spider_download_t g_downloads[SPIDER_DOWNLOAD_MAX];
static int g_download_count = 0;
static int g_download_index = 0;

static spider_bookmark_t *g_bookmarks = NULL;
static int g_bookmark_count = 0;
static int g_bookmark_index = 0;

static spider_login_t *g_logins = NULL;
static int g_login_count = 0;
static int g_login_index = 0;

typedef struct {
  char *url;
  int index;
} spider_closed_t;

static spider_closed_t g_closed[SPIDER_CLOSED_MAX];
static int g_closed_count = 0;
static int g_capture_mark = 0;
static char g_pending_host[512];
static char g_pending_user[512];
static char g_pending_pass[512];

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

#ifndef _WIN32
static const SecretSchema k_secret_schema = {
    "local.spider.Login",
    SECRET_SCHEMA_NONE,
    {
        {"host", SECRET_SCHEMA_ATTRIBUTE_STRING},
        {"user", SECRET_SCHEMA_ATTRIBUTE_STRING},
        {NULL, 0},
    }};
#endif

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

static char *js_string(const char *text) {
  GString *out = g_string_new("\"");
  for (const unsigned char *p = (const unsigned char *)(text ? text : ""); *p;
       p++) {
    if (*p == '\\' || *p == '"') {
      g_string_append_c(out, '\\');
      g_string_append_c(out, (char)*p);
    } else if (*p == '\n') {
      g_string_append(out, "\\n");
    } else if (*p == '\r') {
      g_string_append(out, "\\r");
    } else if (*p < 32) {
      g_string_append_printf(out, "\\u%04x", *p);
    } else {
      g_string_append_c(out, (char)*p);
    }
  }
  g_string_append_c(out, '"');
  return g_string_free(out, FALSE);
}

static char *data_file(const char *name) {
  char *dir = g_build_filename(g_get_user_data_dir(), "spider", "state", NULL);
  g_mkdir_with_parents(dir, 0700);
  char *path = g_build_filename(dir, name, NULL);
  g_free(dir);
  return path;
}

static void host_from_url(const char *url, char *out, size_t out_len) {
  const char *start = strstr(url ? url : "", "://");
  start = start ? start + 3 : (url ? url : "");
  size_t i = 0;
  while (start[i] && start[i] != '/' && start[i] != ':' && start[i] != '?' &&
         i + 1 < out_len) {
    out[i] = start[i];
    i++;
  }
  out[i] = '\0';
}

static char *escape_field(const char *text) {
  GString *out = g_string_new("");
  for (const char *p = text ? text : ""; *p; p++) {
    if (*p == '\\') {
      g_string_append(out, "\\\\");
    } else if (*p == '\t') {
      g_string_append(out, "\\t");
    } else if (*p == '\n' || *p == '\r') {
      g_string_append(out, "\\n");
    } else {
      g_string_append_c(out, *p);
    }
  }
  return g_string_free(out, FALSE);
}

static char *unescape_field(const char *text, const char **end) {
  GString *out = g_string_new("");
  const char *p = text ? text : "";
  while (*p && *p != '\t' && *p != '\n') {
    if (*p == '\\' && p[1]) {
      p++;
      if (*p == 't') {
        g_string_append_c(out, '\t');
      } else if (*p == 'n') {
        g_string_append_c(out, '\n');
      } else {
        g_string_append_c(out, *p);
      }
    } else {
      g_string_append_c(out, *p);
    }
    p++;
  }
  if (end) {
    *end = p;
  }
  return g_string_free(out, FALSE);
}

static void replace_owned(char **slot, const char *value) {
  g_free(*slot);
  *slot = g_strdup(value ? value : "");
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

void spider_copy_url(spider_client_t *client) {
  const char *url = client && client->url ? client->url : "";
  SDL_SetClipboardText(url);
  spider_ui_flash("copied");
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
    char *value = js_string(contents);
    char *title = js_string(job->title ? job->title : "");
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
  char *path = data_file("bookmarks");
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
  char *path = data_file("bookmarks");
  g_file_set_contents(path, out->str, (gssize)out->len, NULL);
  g_free(path);
  g_string_free(out, TRUE);
}

static void show_bookmark_panel(void) {
  GString *text = g_string_new("");
  if (g_bookmark_count == 0) {
    g_string_append(text, "no bookmarks\n");
  }
  for (int i = 0; i < g_bookmark_count; i++) {
    g_string_append_printf(text, "%c %s\n    %s\n",
                           i == g_bookmark_index ? '>' : ' ',
                           g_bookmarks[i].title, g_bookmarks[i].url);
  }
  spider_ui_set_mode(SPIDER_MODE_BOOKMARKS);
  spider_ui_set_panel(text->str);
  spider_ui_reveal_panel_line(g_bookmark_index * 2);
  g_string_free(text, TRUE);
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
      replace_owned(&g_bookmarks[i].title, title);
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

void spider_show_bookmarks(void) {
  load_bookmarks();
  if (g_bookmark_index >= g_bookmark_count) {
    g_bookmark_index = 0;
  }
  show_bookmark_panel();
}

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

static void free_logins(void) {
  for (int i = 0; i < g_login_count; i++) {
    g_free(g_logins[i].host);
    g_free(g_logins[i].user);
    g_free(g_logins[i].pass);
  }
  g_free(g_logins);
  g_logins = NULL;
  g_login_count = 0;
}

#ifdef _WIN32
static wchar_t *credential_target(const char *host, const char *user) {
  char *target = g_strdup_printf("spider/%s/%s", host, user ? user : "*");
  wchar_t *wide = (wchar_t *)g_utf8_to_utf16(target, -1, NULL, NULL, NULL);
  g_free(target);
  return wide;
}

static void add_login(const char *host, const char *user, const char *pass) {
  for (int i = 0; i < g_login_count; i++) {
    if (strcmp(g_logins[i].user, user) == 0) {
      return;
    }
  }
  g_logins = g_renew(spider_login_t, g_logins, g_login_count + 1);
  g_logins[g_login_count].host = g_strdup(host);
  g_logins[g_login_count].user = g_strdup(user);
  g_logins[g_login_count].pass = g_strdup(pass);
  g_login_count++;
}

static void load_credentials(const char *host) {
  if (!host || !host[0]) {
    return;
  }
  wchar_t *filter = credential_target(host, NULL);
  DWORD count = 0;
  PCREDENTIALW *creds = NULL;
  if (filter && CredEnumerateW(filter, 0, &count, &creds)) {
    for (DWORD i = 0; i < count; i++) {
      PCREDENTIALW cred = creds[i];
      char *user = cred->UserName ? g_utf16_to_utf8((const gunichar2 *)cred->UserName, -1, NULL,
                                                    NULL, NULL)
                                  : g_strdup("");
      char *pass = g_strndup((const char *)cred->CredentialBlob, cred->CredentialBlobSize);
      if (user) {
        add_login(host, user, pass);
      }
      g_free(user);
      g_free(pass);
    }
    CredFree(creds);
  }
  g_free(filter);
}

static int save_credential(const char *host, const char *user, const char *pass) {
  wchar_t *target = credential_target(host, user);
  wchar_t *wide_user = (wchar_t *)g_utf8_to_utf16(user, -1, NULL, NULL, NULL);
  int ok = 0;
  if (target && wide_user) {
    CREDENTIALW cred = {0};
    cred.Type = CRED_TYPE_GENERIC;
    cred.TargetName = target;
    cred.UserName = wide_user;
    cred.CredentialBlob = (LPBYTE)pass;
    cred.CredentialBlobSize = (DWORD)strlen(pass);
    cred.Persist = CRED_PERSIST_LOCAL_MACHINE;
    ok = CredWriteW(&cred, 0) != 0;
  }
  g_free(target);
  g_free(wide_user);
  return ok;
}
#endif

static void load_logins(const char *host) {
  free_logins();
  char *path = data_file("logins");
  char *text = NULL;
  if (!g_file_get_contents(path, &text, NULL, NULL)) {
    text = NULL;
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
    const char *pos = line;
    char *row_host = unescape_field(pos, &pos);
    char *user = g_strdup("");
    char *pass = g_strdup("");
    if (*pos == '\t') {
      g_free(user);
      user = unescape_field(pos + 1, &pos);
      if (*pos == '\t') {
        g_free(pass);
        pass = unescape_field(pos + 1, &pos);
      }
    }
    if (host && host[0] && g_ascii_strcasecmp(row_host, host) == 0) {
      g_logins = g_renew(spider_login_t, g_logins, g_login_count + 1);
      g_logins[g_login_count].host = row_host;
      g_logins[g_login_count].user = user;
      g_logins[g_login_count].pass = pass;
      g_login_count++;
    } else {
      g_free(row_host);
      g_free(user);
      g_free(pass);
    }
  }
  g_free(text);
#ifdef _WIN32
  load_credentials(host);
#else
  GError *error = NULL;
  GList *list = secret_password_search_sync(&k_secret_schema, SECRET_SEARCH_UNLOCK,
                                            NULL, &error, "host", host ? host : "",
                                            NULL);
  if (error) {
    g_error_free(error);
    return;
  }
  for (GList *node = list; node; node = node->next) {
    SecretRetrievable *item = SECRET_RETRIEVABLE(node->data);
    GHashTable *attrs = secret_retrievable_get_attributes(item);
    const char *user_name = attrs ? g_hash_table_lookup(attrs, "user") : NULL;
    SecretValue *value = secret_retrievable_retrieve_secret_sync(item, NULL, NULL);
    const char *pass = value ? secret_value_get_text(value) : "";
    int seen = 0;
    for (int i = 0; i < g_login_count; i++) {
      if (user_name && strcmp(g_logins[i].user, user_name) == 0) {
        seen = 1;
        break;
      }
    }
    if (!seen && user_name) {
      g_logins = g_renew(spider_login_t, g_logins, g_login_count + 1);
      g_logins[g_login_count].host = g_strdup(host);
      g_logins[g_login_count].user = g_strdup(user_name);
      g_logins[g_login_count].pass = g_strdup(pass ? pass : "");
      g_login_count++;
    }
    if (value) {
      secret_value_unref(value);
    }
    if (attrs) {
      g_hash_table_unref(attrs);
    }
  }
  if (list) {
    g_list_free_full(list, g_object_unref);
  }
#endif
}

static void fill_login(spider_client_t *client, const char *user, const char *pass) {
  char *user_js = js_string(user);
  char *pass_js = js_string(pass);
  char *js = g_strdup_printf(
      "(function(){var user=%s, pass=%s;"
      "var inputs=Array.prototype.slice.call(document.querySelectorAll('input'));"
      "function visible(el){return el && el.offsetParent!==null && !el.disabled;}"
      "var passEl=inputs.filter(function(i){return i.type==='password'&&visible(i);})[0];"
      "var userEl=inputs.filter(function(i){return i.type!=='password'&&visible(i)&&"
      "/email|user|login/i.test((i.name||'')+' '+(i.id||'')+' '+(i.type||''));})[0];"
      "if(!userEl) userEl=inputs.filter(function(i){return (i.type==='text'||i.type==='email'||i.type==='')&&visible(i);})[0];"
      "function set(el,v){if(!el)return; el.focus(); el.value=v;"
      "el.dispatchEvent(new Event('input',{bubbles:true}));"
      "el.dispatchEvent(new Event('change',{bubbles:true}));}"
      "set(userEl,user); set(passEl,pass);})();",
      user_js, pass_js);
  spider_exec_js(client ? client->browser : NULL, js);
  g_free(js);
  g_free(user_js);
  g_free(pass_js);
}

static void show_login_panel(void) {
  GString *text = g_string_new("");
  for (int i = 0; i < g_login_count; i++) {
    g_string_append_printf(text, "%c %s\n", i == g_login_index ? '>' : ' ',
                           g_logins[i].user);
  }
  spider_ui_set_mode(SPIDER_MODE_LOGINS);
  spider_ui_set_panel(text->str);
  spider_ui_reveal_panel_line(g_login_index);
  g_string_free(text, TRUE);
}

void spider_password_fill(spider_client_t *client) {
  spider_show_logins(client);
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
  char *path = data_file("quickmarks");
  g_file_set_contents(path, out->str, (gssize)out->len, NULL);
  g_free(path);
  g_string_free(out, TRUE);
}

static int load_quickmarks(GPtrArray **names, GPtrArray **urls) {
  *names = g_ptr_array_new_with_free_func(g_free);
  *urls = g_ptr_array_new_with_free_func(g_free);
  char *path = data_file("quickmarks");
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

static void open_with_system(const char *target) {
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
  open_with_system(url);
}

void spider_apply_site(spider_client_t *client) {
  if (!client) {
    return;
  }
  char host[512];
  host_from_url(client->url ? client->url : "", host, sizeof(host));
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
        char *quoted = js_string(css);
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

static char *download_directory(void);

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
    char *dir = download_directory();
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
      spider_settings_page_message(client, message)) {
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

static void append_file_login(const char *host, const char *user, const char *pass);
static void remove_file_login(const char *host, const char *user);

static int secret_save(const char *host, const char *user, const char *pass) {
#ifdef _WIN32
  return save_credential(host, user, pass);
#else
  GError *error = NULL;
  char *label = g_strdup_printf("spider %s %s", host, user);
  secret_password_store_sync(&k_secret_schema, SECRET_COLLECTION_DEFAULT, label,
                             pass, NULL, &error, "host", host, "user", user,
                             NULL);
  g_free(label);
  if (error) {
    g_error_free(error);
    return 0;
  }
  return 1;
#endif
}

int spider_login_decide(const char *const *users, const char *const *passes, int count,
                        const char *user, const char *pass) {
  if (!pass || !pass[0]) {
    return SPIDER_LOGIN_SKIP;
  }
  int known_user = 0;
  for (int i = 0; i < count; i++) {
    const char *u = users[i] ? users[i] : "";
    const char *p = passes[i] ? passes[i] : "";
    if (strcmp(u, user ? user : "") == 0) {
      if (strcmp(p, pass) == 0) {
        return SPIDER_LOGIN_SKIP;
      }
      known_user = 1;
    } else if ((!user || !user[0]) && strcmp(p, pass) == 0) {
      return SPIDER_LOGIN_SKIP;
    }
  }
  return known_user ? SPIDER_LOGIN_UPDATE : SPIDER_LOGIN_NEW;
}

static char g_recent_host[512];
static char g_recent_user[512];
static gint64 g_recent_at = 0;

void spider_login_offer(const char *host, const char *user, const char *pass) {
  host = host ? host : "";
  user = user ? user : "";
  pass = pass ? pass : "";
  gint64 now = g_get_monotonic_time();
  if (!pass[0]) {
    if (user[0]) {
      snprintf(g_recent_host, sizeof(g_recent_host), "%s", host);
      snprintf(g_recent_user, sizeof(g_recent_user), "%s", user);
      g_recent_at = now;
    }
    return;
  }
  if (!user[0] && g_recent_at && now - g_recent_at < 10 * 60 * G_USEC_PER_SEC &&
      strcmp(g_recent_host, host) == 0) {
    user = g_recent_user;
  }
  load_logins(host);
  const char **users = g_new0(const char *, (gsize)g_login_count + 1);
  const char **passes = g_new0(const char *, (gsize)g_login_count + 1);
  for (int i = 0; i < g_login_count; i++) {
    users[i] = g_logins[i].user;
    passes[i] = g_logins[i].pass;
  }
  int decision = spider_login_decide(users, passes, g_login_count, user, pass);
  g_free(users);
  g_free(passes);
  free_logins();
  if (decision == SPIDER_LOGIN_SKIP) {
    return;
  }
  snprintf(g_pending_host, sizeof(g_pending_host), "%s", host);
  snprintf(g_pending_user, sizeof(g_pending_user), "%s", user);
  snprintf(g_pending_pass, sizeof(g_pending_pass), "%s", pass);
  g_recent_at = 0;
  const char *site = host[0] ? host : "this site";
  char text[512];
  if (decision == SPIDER_LOGIN_UPDATE) {
    snprintf(text, sizeof(text), "update saved password for %s on %s? y/n",
             user[0] ? user : "this login", site);
  } else if (user[0]) {
    snprintf(text, sizeof(text), "save login for %s on %s? y/n", user, site);
  } else {
    snprintf(text, sizeof(text), "save login for %s? y/n", site);
  }
  spider_ui_confirm("login", text);
}

void spider_confirm_result(int yes) {
  const char *kind = spider_ui()->confirm_kind;
  if (strcmp(kind, "lua") == 0) {
    spider_lua_confirm_finish(yes);
    return;
  }
  if (strcmp(kind, "session") == 0) {
    if (yes) {
      if (!spider_session_restore(1)) {
        spider_tab_create(spider_config_home());
      }
    } else if (spider_tab_count() == 0) {
      spider_tab_create(spider_config_home());
    }
    return;
  }
  if (strcmp(kind, "login") == 0 && yes) {
    if (!secret_save(g_pending_host, g_pending_user, g_pending_pass)) {
      remove_file_login(g_pending_host, g_pending_user);
      append_file_login(g_pending_host, g_pending_user, g_pending_pass);
    }
    spider_ui_flash("saved login");
  }
}

static void remove_file_login(const char *host, const char *user) {
  char *path = data_file("logins");
  char *text = NULL;
  if (!g_file_get_contents(path, &text, NULL, NULL)) {
    g_free(path);
    return;
  }
  GString *kept = g_string_new(NULL);
  int removed = 0;
  char **lines = g_strsplit(text, "\n", -1);
  for (int i = 0; lines[i]; i++) {
    if (!lines[i][0]) {
      continue;
    }
    const char *pos = lines[i];
    char *row_host = unescape_field(pos, &pos);
    char *row_user = *pos == '\t' ? unescape_field(pos + 1, &pos) : g_strdup("");
    if (g_ascii_strcasecmp(row_host, host) == 0 && strcmp(row_user, user) == 0) {
      removed = 1;
    } else {
      g_string_append(kept, lines[i]);
      g_string_append_c(kept, '\n');
    }
    g_free(row_host);
    g_free(row_user);
  }
  if (removed) {
    g_file_set_contents_full(path, kept->str, (gssize)kept->len,
                             G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL);
  }
  g_strfreev(lines);
  g_string_free(kept, TRUE);
  g_free(text);
  g_free(path);
}

static void append_file_login(const char *host, const char *user, const char *pass) {
  char *path = data_file("logins");
  char *host_e = escape_field(host);
  char *user_e = escape_field(user);
  char *pass_e = escape_field(pass);
  char *row = g_strdup_printf("%s\t%s\t%s\n", host_e, user_e, pass_e);
  GFile *file = g_file_new_for_path(path);
  GFileOutputStream *stream =
      g_file_append_to(file, G_FILE_CREATE_NONE, NULL, NULL);
  if (!stream) {
    stream = g_file_create(file, G_FILE_CREATE_PRIVATE, NULL, NULL);
  }
  if (stream) {
    g_output_stream_write_all(G_OUTPUT_STREAM(stream), row, strlen(row), NULL, NULL,
                              NULL);
    g_output_stream_close(G_OUTPUT_STREAM(stream), NULL, NULL);
    g_object_unref(stream);
  }
  g_object_unref(file);
  g_free(row);
  g_free(host_e);
  g_free(user_e);
  g_free(pass_e);
  g_free(path);
}

void spider_show_logins(spider_client_t *client) {
  char host[512];
  host_from_url(client && client->url ? client->url : "", host, sizeof(host));
  load_logins(host);
  if (g_login_count == 0) {
    spider_ui_show_prompt(SPIDER_PROMPT_LOGIN);
    return;
  }
  static char last_host[512];
  static int cycle = -1;
  if (strcmp(last_host, host) != 0) {
    snprintf(last_host, sizeof(last_host), "%s", host);
    cycle = 0;
  } else {
    cycle = (cycle + 1) % g_login_count;
  }
  if (cycle < 0 || cycle >= g_login_count) {
    cycle = 0;
  }
  fill_login(client, g_logins[cycle].user, g_logins[cycle].pass);
  spider_ui_flash(g_logins[cycle].user);
}

void spider_save_login(spider_client_t *client, const char *spec) {
  char host[512];
  host_from_url(client && client->url ? client->url : "", host, sizeof(host));
  if (!host[0]) {
    spider_ui_flash("no site");
    return;
  }
  while (spec && *spec == ' ') {
    spec++;
  }
  if (!spec || !spec[0]) {
    spider_ui_flash("login user password");
    return;
  }
  char *copy = g_strdup(spec);
  char *pass = strchr(copy, ' ');
  if (!pass) {
    g_free(copy);
    spider_ui_flash("login user password");
    return;
  }
  *pass = '\0';
  pass++;
  while (*pass == ' ') {
    pass++;
  }
  if (!copy[0] || !pass[0]) {
    g_free(copy);
    spider_ui_flash("login user password");
    return;
  }
  char *path = data_file("logins");
  char *host_e = escape_field(host);
  char *user_e = escape_field(copy);
  char *pass_e = escape_field(pass);
  char *line = g_strdup_printf("%s\t%s\t%s\n", host_e, user_e, pass_e);
  GError *error = NULL;
  GFile *file = g_file_new_for_path(path);
  GFileOutputStream *stream = g_file_append_to(file, G_FILE_CREATE_NONE, NULL, &error);
  if (!stream) {
    g_clear_error(&error);
    stream = g_file_create(file, G_FILE_CREATE_NONE, NULL, &error);
  }
  if (stream) {
    g_output_stream_write_all(G_OUTPUT_STREAM(stream), line, strlen(line), NULL,
                              NULL, NULL);
    g_output_stream_close(G_OUTPUT_STREAM(stream), NULL, NULL);
    g_object_unref(stream);
  }
  g_object_unref(file);
  g_free(line);
  g_free(host_e);
  g_free(user_e);
  g_free(pass_e);
  g_free(path);
  if (error) {
    spider_ui_flash(error->message);
    g_error_free(error);
  } else {
    fill_login(client, copy, pass);
    spider_ui_flash("saved");
  }
  g_free(copy);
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
    if (g_download_count == 0) {
      return;
    }
    g_download_index = (g_download_index + delta + g_download_count) % g_download_count;
    render_downloads();
  } else if (mode == SPIDER_MODE_BOOKMARKS) {
    if (g_bookmark_count == 0) {
      return;
    }
    g_bookmark_index = (g_bookmark_index + delta + g_bookmark_count) % g_bookmark_count;
    show_bookmark_panel();
  } else if (mode == SPIDER_MODE_LOGINS) {
    if (g_login_count == 0) {
      return;
    }
    g_login_index = (g_login_index + delta + g_login_count) % g_login_count;
    show_login_panel();
  }
}

void spider_list_open(void) {
  spider_mode_t mode = spider_ui()->mode;
  if (mode == SPIDER_MODE_HISTORY) {
    spider_history_activate();
    return;
  }
  spider_client_t *client = spider_tab_active();
  if (mode == SPIDER_MODE_BOOKMARKS) {
    if (g_bookmark_count == 0) {
      return;
    }
    char *url = g_strdup(g_bookmarks[g_bookmark_index].url);
    spider_close_overlay(client);
    if (client) {
      spider_open_url(client, url);
    }
    g_free(url);
  } else if (mode == SPIDER_MODE_LOGINS) {
    if (g_login_count == 0) {
      return;
    }
    spider_login_t *row = &g_logins[g_login_index];
    fill_login(client, row->user, row->pass);
    spider_close_overlay(client);
    spider_ui_flash("filled");
  } else if (mode == SPIDER_MODE_DOWNLOADS) {
    if (g_download_count == 0) {
      return;
    }
    spider_download_t *item = &g_downloads[g_download_index];
    if (item->state != 1 || !item->path || !item->path[0]) {
      spider_ui_flash("not finished");
      return;
    }
    open_with_system(item->path);
  }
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

static char *download_directory(void) {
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

static spider_download_t *download_by_id(uint32_t id) {
  for (int i = 0; i < g_download_count; i++) {
    if (g_downloads[i].id == id) {
      return &g_downloads[i];
    }
  }
  if (g_download_count == SPIDER_DOWNLOAD_MAX) {
    return &g_downloads[SPIDER_DOWNLOAD_MAX - 1];
  }
  spider_download_t *item = &g_downloads[g_download_count++];
  memset(item, 0, sizeof(*item));
  item->id = id;
  item->percent = -1;
  return item;
}

int spider_download_allowed(const cef_string_t *url) {
  (void)url;
  return 1;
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
  char *dir = download_directory();
  char *path = unique_path(dir, name);
  g_free(dir);
  spider_download_t *row = download_by_id(item->get_id(item));
  replace_owned(&row->name, name);
  replace_owned(&row->path, path);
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
    replace_owned(&row->path, target);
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
    replace_owned(&row->name, name);
    g_free(name);
  }
  cef_string_userfree_t full = item->get_full_path(item);
  if (full) {
    char *path = spider_cef_to_utf8(full);
    if (path && path[0]) {
      replace_owned(&row->path, path);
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
