#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <gio/gio.h>
#ifdef _WIN32
#include <windows.h>
#include <wincred.h>
#else
#include <libsecret/secret.h>
#endif

typedef struct {
  char *host;
  char *user;
  char *pass;
} spider_login_t;

static spider_login_t *g_logins = NULL;
static int g_login_count = 0;
static char g_pending_host[512];
static char g_pending_user[512];
static char g_pending_pass[512];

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

static void append_file_login(const char *host, const char *user, const char *pass);
static void remove_file_login(const char *host, const char *user);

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
  char *path = spider_state_path("logins");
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
  char *user_js = spider_json_string(user);
  char *pass_js = spider_json_string(pass);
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

void spider_password_fill(spider_client_t *client) {
  spider_show_logins(client);
}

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

int spider_login_store(const char *url, const char *user, const char *pass) {
  char host[512];
  spider_url_host(url, host, sizeof(host));
  if (!host[0] || !pass || !pass[0]) {
    return 0;
  }
  user = user ? user : "";
  if (!secret_save(host, user, pass)) {
    remove_file_login(host, user);
    append_file_login(host, user, pass);
  }
  return 1;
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

static void remove_file_login(const char *host, const char *user) {
  char *path = spider_state_path("logins");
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
  char *path = spider_state_path("logins");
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

static int g_login_pick_tab = 0;

int spider_login_pick_count(void) {
  return g_login_count;
}

const char *spider_login_pick_label(int index) {
  if (index < 0 || index >= g_login_count) {
    return "";
  }
  return g_logins[index].user[0] ? g_logins[index].user : "(no username)";
}

void spider_login_pick_finish(const char *value) {
  int index = value ? atoi(value) - 1 : -1;
  spider_client_t *client = spider_tab_by_id(g_login_pick_tab);
  g_login_pick_tab = 0;
  if (!client || index < 0 || index >= g_login_count) {
    return;
  }
  fill_login(client, g_logins[index].user, g_logins[index].pass);
  spider_ui_flash(spider_login_pick_label(index));
}

void spider_show_logins(spider_client_t *client) {
  char host[512];
  spider_url_host(client && client->url ? client->url : "", host, sizeof(host));
  load_logins(host);
  if (g_login_count == 0) {
    spider_ui_show_prompt(SPIDER_PROMPT_LOGIN);
    return;
  }
  if (g_login_count == 1) {
    fill_login(client, g_logins[0].user, g_logins[0].pass);
    spider_ui_flash(spider_login_pick_label(0));
    return;
  }
  g_login_pick_tab = client ? client->id : 0;
  spider_ui_show_prompt_labeled(SPIDER_PROMPT_LOGIN_PICK, "login");
}

void spider_save_login(spider_client_t *client, const char *spec) {
  char host[512];
  spider_url_host(client && client->url ? client->url : "", host, sizeof(host));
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
  char *path = spider_state_path("logins");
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

void spider_login_confirm(int yes) {
  if (!yes) {
    return;
  }
  if (!secret_save(g_pending_host, g_pending_user, g_pending_pass)) {
    remove_file_login(g_pending_host, g_pending_user);
    append_file_login(g_pending_host, g_pending_user, g_pending_pass);
  }
  spider_ui_flash("saved login");
}
