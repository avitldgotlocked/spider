#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "include/capi/cef_request_capi.h"
#include "include/capi/cef_urlrequest_capi.h"

typedef struct {
  cef_urlrequest_client_t client;
  atomic_int refs;
  GByteArray *body;
  int generation;
  int overflow;
  char *engine;
  char *query;
  cef_urlrequest_t *request;
} suggest_fetch_t;

static int g_generation = 0;
static guint g_debounce = 0;
static char *g_want_engine = NULL;
static char *g_want_query = NULL;
static char *g_have_engine = NULL;
static char *g_have_query = NULL;
static GPtrArray *g_have = NULL;

static const char *suggest_url_for(const char *engine) {
  if (engine && engine[0]) {
    return spider_search_suggest_url(engine);
  }
  const char *configured = spider_setting_get("search.suggest-url", NULL);
  if (configured && configured[0]) {
    return configured;
  }
  const char *def = spider_setting_get("search.default", NULL);
  if (def && def[0]) {
    return spider_search_suggest_url(def);
  }
  const char *search = spider_setting_get("search.url", NULL);
  if (search && strstr(search, "duckduckgo.com")) {
    return "https://duckduckgo.com/ac/?q=%s&type=list";
  }
  if (search && (strstr(search, "://www.google.") || strstr(search, "://google."))) {
    return "https://suggestqueries.google.com/complete/search?client=firefox&q=%s";
  }
  return NULL;
}

static void init_base(cef_base_ref_counted_t *base, size_t size,
                      void(CEF_CALLBACK *add_ref)(cef_base_ref_counted_t *),
                      int(CEF_CALLBACK *release)(cef_base_ref_counted_t *),
                      int(CEF_CALLBACK *has_one)(cef_base_ref_counted_t *),
                      int(CEF_CALLBACK *has_any)(cef_base_ref_counted_t *)) {
  base->size = size;
  base->add_ref = add_ref;
  base->release = release;
  base->has_one_ref = has_one;
  base->has_at_least_one_ref = has_any;
}

static void CEF_CALLBACK s_add_ref(cef_base_ref_counted_t *base) {
  atomic_fetch_add(&((suggest_fetch_t *)base)->refs, 1);
}

static int CEF_CALLBACK s_release(cef_base_ref_counted_t *base) {
  suggest_fetch_t *f = (suggest_fetch_t *)base;
  if (atomic_fetch_sub(&f->refs, 1) == 1) {
    g_byte_array_free(f->body, TRUE);
    g_free(f->engine);
    g_free(f->query);
    g_free(f);
    return 1;
  }
  return 0;
}

static int CEF_CALLBACK s_has_one(cef_base_ref_counted_t *base) {
  return atomic_load(&((suggest_fetch_t *)base)->refs) == 1;
}

static int CEF_CALLBACK s_has_any(cef_base_ref_counted_t *base) {
  return atomic_load(&((suggest_fetch_t *)base)->refs) >= 1;
}

static void CEF_CALLBACK s_progress(cef_urlrequest_client_t *self, cef_urlrequest_t *request,
                                    int64_t current, int64_t total) {
  (void)self, (void)request, (void)current, (void)total;
}

static int CEF_CALLBACK s_auth(cef_urlrequest_client_t *self, int is_proxy,
                               const cef_string_t *host, int port, const cef_string_t *realm,
                               const cef_string_t *scheme, cef_auth_callback_t *callback) {
  (void)self, (void)is_proxy, (void)host, (void)port, (void)realm, (void)scheme, (void)callback;
  return 0;
}

static void CEF_CALLBACK s_data(cef_urlrequest_client_t *self, cef_urlrequest_t *request,
                                const void *data, size_t len) {
  (void)request;
  suggest_fetch_t *f = (suggest_fetch_t *)self;
  if (f->overflow || !data) {
    return;
  }
  if (f->body->len + len > 256 * 1024) {
    f->overflow = 1;
    return;
  }
  g_byte_array_append(f->body, data, (guint)len);
}

static gboolean release_request(gpointer data) {
  cef_urlrequest_t *request = data;
  request->base.release(&request->base);
  return G_SOURCE_REMOVE;
}

static void CEF_CALLBACK s_complete(cef_urlrequest_client_t *self, cef_urlrequest_t *request) {
  suggest_fetch_t *f = (suggest_fetch_t *)self;
  int ok = request && request->get_request_status(request) == UR_SUCCESS && !f->overflow;
  if (!ok) {
    spider_message(SPIDER_MSG_WARNING, "suggestions: request for \"%s\" failed (error %d)",
                   f->query, request ? (int)request->get_request_error(request) : -1);
  }
  if (ok && f->generation == g_generation) {
    GPtrArray *items = spider_json_suggestions((const char *)f->body->data, f->body->len, 8);
    if (!items) {
      spider_message(SPIDER_MSG_WARNING, "suggestions: reply is not OpenSearch JSON");
    }
    if (items) {
      if (g_have) {
        g_ptr_array_free(g_have, TRUE);
      }
      g_have = items;
      g_free(g_have_engine);
      g_free(g_have_query);
      g_have_engine = g_strdup(f->engine);
      g_have_query = g_strdup(f->query);
      spider_prompt_changed();
    }
  }
  if (f->request) {
    g_idle_add(release_request, f->request);
    f->request = NULL;
  }
}

static char *fill(const char *pattern, const char *query) {
  char *escaped = g_uri_escape_string(query, NULL, FALSE);
  const char *mark = strstr(pattern, "%s");
  char *out = mark ? g_strdup_printf("%.*s%s%s", (int)(mark - pattern), pattern, escaped, mark + 2)
                   : g_strdup_printf("%s%s", pattern, escaped);
  g_free(escaped);
  return out;
}

static gboolean fire(gpointer data) {
  (void)data;
  g_debounce = 0;
  const char *pattern = suggest_url_for(g_want_engine);
  if (!pattern || !g_want_query || !g_want_query[0]) {
    return G_SOURCE_REMOVE;
  }
  suggest_fetch_t *f = g_new0(suggest_fetch_t, 1);
  atomic_store(&f->refs, 1);
  init_base(&f->client.base, sizeof(cef_urlrequest_client_t), s_add_ref, s_release, s_has_one,
            s_has_any);
  f->client.on_request_complete = s_complete;
  f->client.on_upload_progress = s_progress;
  f->client.on_download_progress = s_progress;
  f->client.on_download_data = s_data;
  f->client.get_auth_credentials = s_auth;
  f->body = g_byte_array_new();
  f->generation = g_generation;
  f->engine = g_strdup(g_want_engine);
  f->query = g_strdup(g_want_query);
  char *url = fill(pattern, g_want_query);
  cef_request_t *req = cef_request_create();
  if (!req) {
    f->client.base.release(&f->client.base);
    g_free(url);
    return G_SOURCE_REMOVE;
  }
  cef_string_t cef_url = spider_cef_string(url);
  cef_string_t method = spider_cef_string("GET");
  req->set_url(req, &cef_url);
  req->set_method(req, &method);
  cef_string_clear(&cef_url);
  cef_string_clear(&method);
  g_free(url);
  f->client.base.add_ref(&f->client.base);
  cef_urlrequest_t *created = cef_urlrequest_create(req, &f->client, NULL);
  if (created) {
    f->request = created;
  }
  f->client.base.release(&f->client.base);
  return G_SOURCE_REMOVE;
}

static int target(const char *text, char **engine, char **query) {
  *engine = NULL;
  *query = NULL;
  if (!text) {
    return 0;
  }
  while (*text == ' ') {
    text++;
  }
  const char *space = strchr(text, ' ');
  if (space && space > text) {
    char *word = g_strndup(text, (gsize)(space - text));
    if (spider_search_suggest_url(word)) {
      *engine = word;
      *query = g_strstrip(g_strdup(space + 1));
      return (*query)[0] != '\0';
    }
    g_free(word);
  }
  if (text[0] && !strstr(text, "://") && suggest_url_for("") &&
      !(strchr(text, '.') && !strchr(text, ' '))) {
    *engine = g_strdup("");
    *query = g_strstrip(g_strdup(text));
    return (*query)[0] != '\0';
  }
  return 0;
}

static int same(const char *a, const char *b) {
  return a && b && strcmp(a, b) == 0;
}

void spider_suggest_for(const char *text, spider_match_add_fn add, void *data) {
  if (!spider_setting_bool("completion.suggestions", NULL)) {
    return;
  }
  char *engine = NULL;
  char *query = NULL;
  if (!target(text, &engine, &query)) {
    g_free(engine);
    g_free(query);
    return;
  }
  if (same(engine, g_have_engine) && same(query, g_have_query) && g_have) {
    int is_default = engine[0] == '\0';
    for (guint i = 0; i < g_have->len; i++) {
      const char *item = g_ptr_array_index(g_have, i);
      char *value = is_default ? g_strdup(item) : g_strdup_printf("%s %s", engine, item);
      char *label = g_strdup_printf("search  %s", item);
      add(value, label, data);
      g_free(value);
      g_free(label);
    }
  } else if (!same(engine, g_want_engine) || !same(query, g_want_query)) {
    g_free(g_want_engine);
    g_free(g_want_query);
    g_want_engine = g_strdup(engine);
    g_want_query = g_strdup(query);
    g_generation++;
    if (g_debounce) {
      g_source_remove(g_debounce);
    }
    g_debounce = g_timeout_add(150, fire, NULL);
  }
  g_free(engine);
  g_free(query);
}

void spider_suggest_inject(const char *engine, const char *query, const char *json) {
  GPtrArray *items = spider_json_suggestions(json, strlen(json), 8);
  if (g_have) {
    g_ptr_array_free(g_have, TRUE);
  }
  g_have = items;
  g_free(g_have_engine);
  g_free(g_have_query);
  g_have_engine = g_strdup(engine);
  g_have_query = g_strdup(query);
}

int spider_suggest_count_for(const char *text) {
  if (!spider_setting_bool("completion.suggestions", NULL) || !g_have) {
    return 0;
  }
  char *engine = NULL;
  char *query = NULL;
  int n = 0;
  if (target(text, &engine, &query) && same(engine, g_have_engine) && same(query, g_have_query)) {
    n = (int)g_have->len;
  }
  g_free(engine);
  g_free(query);
  return n;
}
