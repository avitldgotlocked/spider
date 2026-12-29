#include "spider.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "include/capi/cef_urlrequest_capi.h"

#define SPIDER_RELEASES_URL "https://sourceror.xyz/avitld/spider/releases"
#define SPIDER_UPDATE_INTERVAL (24 * 60 * 60)

typedef struct {
  cef_urlrequest_client_t client;
  atomic_int refs;
  int manual;
  cef_urlrequest_t *request;
} update_fetch_t;

static char *g_latest = NULL;
static int g_busy = 0;

static long long read_state(char **latest) {
  char *path = spider_state_path("update-check");
  char *text = NULL;
  long long when = 0;
  char version[64] = "";
  if (g_file_get_contents(path, &text, NULL, NULL)) {
    if (sscanf(text, "%lld %63s", &when, version) < 1) {
      when = 0;
    }
  }
  g_free(text);
  g_free(path);
  *latest = version[0] ? g_strdup(version) : NULL;
  return when;
}

static void write_state(const char *latest) {
  char *path = spider_state_path("update-check");
  char *text = g_strdup_printf("%lld %s\n", (long long)(g_get_real_time() / G_USEC_PER_SEC),
                               latest ? latest : "");
  g_file_set_contents(path, text, -1, NULL);
  g_free(text);
  g_free(path);
}

int spider_version_newer(const char *a, const char *b) {
  const char *pa = a && (a[0] == 'v' || a[0] == 'V') ? a + 1 : a;
  const char *pb = b && (b[0] == 'v' || b[0] == 'V') ? b + 1 : b;
  while (pa && pb && (*pa || *pb)) {
    char *ea = NULL;
    char *eb = NULL;
    long na = strtol(pa, &ea, 10);
    long nb = strtol(pb, &eb, 10);
    if (na != nb) {
      return na > nb;
    }
    pa = *ea == '.' ? ea + 1 : ea;
    pb = *eb == '.' ? eb + 1 : eb;
    if (pa == ea && pb == eb) {
      break;
    }
  }
  return 0;
}

static char *version_from_url(const char *url) {
  const char *tag = url ? strstr(url, "/releases/tag/") : NULL;
  if (!tag) {
    return NULL;
  }
  tag += strlen("/releases/tag/");
  size_t n = strcspn(tag, "/?#");
  if (n == 0 || n > 32) {
    return NULL;
  }
  char *version = g_strndup(tag, n);
  if (!g_ascii_isdigit(version[version[0] == 'v' ? 1 : 0])) {
    g_free(version);
    return NULL;
  }
  return version;
}

static void announce(int manual) {
  char msg[256];
  if (g_latest && spider_version_newer(g_latest, SPIDER_VERSION_STRING)) {
    snprintf(msg, sizeof(msg), "spider %s is available (you have %s): :update opens the download",
             g_latest, SPIDER_VERSION_STRING);
    spider_message(SPIDER_MSG_INFO, "%s", msg);
    spider_ui_flash(msg);
  } else if (manual) {
    snprintf(msg, sizeof(msg), "spider %s is up to date", SPIDER_VERSION_STRING);
    spider_ui_flash(msg);
  }
}

static void CEF_CALLBACK u_add_ref(cef_base_ref_counted_t *base) {
  atomic_fetch_add(&((update_fetch_t *)base)->refs, 1);
}

static int CEF_CALLBACK u_release(cef_base_ref_counted_t *base) {
  update_fetch_t *f = (update_fetch_t *)base;
  if (atomic_fetch_sub(&f->refs, 1) == 1) {
    g_free(f);
    return 1;
  }
  return 0;
}

static int CEF_CALLBACK u_has_one(cef_base_ref_counted_t *base) {
  return atomic_load(&((update_fetch_t *)base)->refs) == 1;
}

static int CEF_CALLBACK u_has_any(cef_base_ref_counted_t *base) {
  return atomic_load(&((update_fetch_t *)base)->refs) >= 1;
}

static void CEF_CALLBACK u_progress(cef_urlrequest_client_t *self, cef_urlrequest_t *request,
                                    int64_t current, int64_t total) {
  (void)self, (void)request, (void)current, (void)total;
}

static void CEF_CALLBACK u_data(cef_urlrequest_client_t *self, cef_urlrequest_t *request,
                                const void *data, size_t len) {
  (void)self, (void)request, (void)data, (void)len;
}

static int CEF_CALLBACK u_auth(cef_urlrequest_client_t *self, int is_proxy,
                               const cef_string_t *host, int port, const cef_string_t *realm,
                               const cef_string_t *scheme, cef_auth_callback_t *callback) {
  (void)self, (void)is_proxy, (void)host, (void)port, (void)realm, (void)scheme, (void)callback;
  return 0;
}

static gboolean release_request(gpointer data) {
  cef_urlrequest_t *request = data;
  request->base.release(&request->base);
  return G_SOURCE_REMOVE;
}

static void CEF_CALLBACK u_complete(cef_urlrequest_client_t *self, cef_urlrequest_t *request) {
  update_fetch_t *f = (update_fetch_t *)self;
  g_busy = 0;
  char *version = NULL;
  cef_response_t *response = request ? request->get_response(request) : NULL;
  if (response) {
    cef_string_userfree_t url = response->get_url(response);
    char *text = url ? spider_cef_to_utf8(url) : NULL;
    spider_userfree_free(url);
    version = version_from_url(text);
    g_free(text);
    response->base.release(&response->base);
  }
  if (version) {
    g_free(g_latest);
    g_latest = version;
    write_state(g_latest);
    announce(f->manual);
  } else {
    spider_message(SPIDER_MSG_WARNING, "update check: couldn't read the latest release from %s",
                   SPIDER_RELEASES_URL);
    if (f->manual) {
      spider_ui_flash("couldn't check for updates, see :messages");
    }
  }
  if (f->request) {
    g_idle_add(release_request, f->request);
    f->request = NULL;
  }
}

static void fetch(int manual) {
  if (g_busy) {
    return;
  }
  update_fetch_t *f = g_new0(update_fetch_t, 1);
  atomic_store(&f->refs, 1);
  f->client.base.size = sizeof(cef_urlrequest_client_t);
  f->client.base.add_ref = u_add_ref;
  f->client.base.release = u_release;
  f->client.base.has_one_ref = u_has_one;
  f->client.base.has_at_least_one_ref = u_has_any;
  f->client.on_request_complete = u_complete;
  f->client.on_upload_progress = u_progress;
  f->client.on_download_progress = u_progress;
  f->client.on_download_data = u_data;
  f->client.get_auth_credentials = u_auth;
  f->manual = manual;
  cef_request_t *req = cef_request_create();
  if (!req) {
    f->client.base.release(&f->client.base);
    return;
  }
  cef_string_t url = spider_cef_string(SPIDER_RELEASES_URL "/latest");
  cef_string_t method = spider_cef_string("GET");
  req->set_url(req, &url);
  req->set_method(req, &method);
  req->set_flags(req, UR_FLAG_SKIP_CACHE | UR_FLAG_DISABLE_CACHE);
  cef_string_clear(&url);
  cef_string_clear(&method);
  g_busy = 1;
  f->client.base.add_ref(&f->client.base);
  cef_urlrequest_t *created = cef_urlrequest_create(req, &f->client, NULL);
  if (created) {
    f->request = created;
  } else {
    g_busy = 0;
  }
  f->client.base.release(&f->client.base);
}

static gboolean startup_check(gpointer data) {
  (void)data;
  if (!spider_setting_bool("updates.check", NULL)) {
    return G_SOURCE_REMOVE;
  }
  char *latest = NULL;
  long long when = read_state(&latest);
  g_free(g_latest);
  g_latest = latest;
  long long now = g_get_real_time() / G_USEC_PER_SEC;
  if (when > 0 && now - when < SPIDER_UPDATE_INTERVAL && now >= when) {
    announce(0);
  } else {
    fetch(0);
  }
  return G_SOURCE_REMOVE;
}

void spider_update_start(void) {
  g_timeout_add_seconds(15, startup_check, NULL);
}

void spider_update_command(spider_client_t *client) {
  if (g_latest && spider_version_newer(g_latest, SPIDER_VERSION_STRING)) {
    char *url = g_strdup_printf("%s/tag/%s", SPIDER_RELEASES_URL, g_latest);
    (void)client;
    spider_tab_create(url);
    g_free(url);
    return;
  }
  spider_ui_flash("checking for updates...");
  fetch(1);
}
