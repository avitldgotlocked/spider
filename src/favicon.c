#include "spider.h"

#include <stdlib.h>
#include <string.h>

#include "include/capi/cef_image_capi.h"
#include "include/capi/cef_values_capi.h"
#include "include/internal/cef_string_list.h"

typedef struct {
  cef_download_image_callback_t callback;
  atomic_int refs;
  int tab_id;
} favicon_job_t;

static void CEF_CALLBACK job_add_ref(cef_base_ref_counted_t *base) {
  atomic_fetch_add(&((favicon_job_t *)base)->refs, 1);
}

static int CEF_CALLBACK job_release(cef_base_ref_counted_t *base) {
  favicon_job_t *job = (favicon_job_t *)base;
  if (atomic_fetch_sub(&job->refs, 1) == 1) {
    g_free(job);
    return 1;
  }
  return 0;
}

static int CEF_CALLBACK job_has_one(cef_base_ref_counted_t *base) {
  return atomic_load(&((favicon_job_t *)base)->refs) == 1;
}

static int CEF_CALLBACK job_has_any(cef_base_ref_counted_t *base) {
  return atomic_load(&((favicon_job_t *)base)->refs) >= 1;
}

static void CEF_CALLBACK job_finished(cef_download_image_callback_t *self,
                                      const cef_string_t *image_url, int http_status_code,
                                      cef_image_t *image) {
  (void)http_status_code;
  favicon_job_t *job = (favicon_job_t *)self;
  spider_client_t *client = spider_tab_by_id(job->tab_id);
  char *url = spider_cef_to_utf8(image_url);
  if (client && client->favicon_url && strcmp(client->favicon_url, url) == 0) {
    int w = 0;
    int h = 0;
    cef_binary_value_t *bitmap =
        image && image->get_as_bitmap
            ? image->get_as_bitmap(image, (float)spider_ui_scale(), CEF_COLOR_TYPE_RGBA_8888,
                                   CEF_ALPHA_TYPE_POSTMULTIPLIED, &w, &h)
            : NULL;
    if (bitmap && w > 0 && h > 0 && w <= 512 && h <= 512) {
      size_t size = bitmap->get_size(bitmap);
      if (size >= (size_t)w * (size_t)h * 4) {
        void *pixels = g_malloc(size);
        bitmap->get_data(bitmap, pixels, size, 0);
        spider_ui_set_favicon(client, pixels, w, h);
        g_free(pixels);
      }
    } else {
      spider_ui_set_favicon(client, NULL, 0, 0);
    }
    if (bitmap) {
      bitmap->base.release(&bitmap->base);
    }
  }
  g_free(url);
  if (image) {
    image->base.release(&image->base);
  }
}

void spider_favicon_urls_changed(spider_client_t *client, cef_string_list_t urls) {
  if (!client) {
    return;
  }
  char *first = NULL;
  size_t n = urls ? cef_string_list_size(urls) : 0;
  for (size_t i = 0; i < n && !first; i++) {
    cef_string_t value = {0};
    if (cef_string_list_value(urls, i, &value)) {
      char *text = spider_cef_to_utf8(&value);
      if (text[0]) {
        first = text;
      } else {
        g_free(text);
      }
      cef_string_clear(&value);
    }
  }
  if (!first) {
    free(client->favicon_url);
    client->favicon_url = NULL;
    spider_ui_set_favicon(client, NULL, 0, 0);
    return;
  }
  if (client->favicon_url && strcmp(client->favicon_url, first) == 0 && client->favicon) {
    g_free(first);
    return;
  }
  free(client->favicon_url);
  client->favicon_url = strdup(first);
  if (!spider_setting_bool("tabs.favicons", NULL) || !client->browser) {
    g_free(first);
    return;
  }
  cef_browser_host_t *host = client->browser->get_host(client->browser);
  if (host && host->download_image) {
    favicon_job_t *job = g_new0(favicon_job_t, 1);
    job->callback.base.size = sizeof(cef_download_image_callback_t);
    job->callback.base.add_ref = job_add_ref;
    job->callback.base.release = job_release;
    job->callback.base.has_one_ref = job_has_one;
    job->callback.base.has_at_least_one_ref = job_has_any;
    job->callback.on_download_image_finished = job_finished;
    atomic_store(&job->refs, 1);
    job->tab_id = client->id;
    cef_string_t url = spider_cef_string(first);
    uint32_t px = (uint32_t)(32 * spider_ui_scale());
    host->download_image(host, &url, 1, px, 0, &job->callback);
    cef_string_clear(&url);
  }
  if (host) {
    host->base.release(&host->base);
  }
  g_free(first);
}
