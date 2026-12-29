#include "spider.h"

#include "include/capi/cef_context_menu_handler_capi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "include/capi/cef_permission_handler_capi.h"
#include "include/capi/cef_request_capi.h"
#include "include/capi/cef_request_handler_capi.h"

static int g_quitting = 0;
static atomic_int g_loop_ready = 0;
static int g_pump_waiting = 0;
static int64_t g_pump_delay = 0;
static guint g_pump_id = 0;
static guint g_pump_tick = 0;
static int g_in_pump = 0;
static atomic_int g_marshal_queued = 0;
static atomic_llong g_pending_delay = 0;

static void init_base(cef_base_ref_counted_t *base, size_t size,
                      void (*add_ref)(cef_base_ref_counted_t *),
                      int (*release)(cef_base_ref_counted_t *),
                      int (*has_one_ref)(cef_base_ref_counted_t *),
                      int (*has_at_least_one_ref)(cef_base_ref_counted_t *));
static cef_request_handler_t *CEF_CALLBACK get_request_handler(cef_client_t *self);

static void client_try_free(spider_client_t *self) {
  if (atomic_load(&self->client_refs) != 0 ||
      atomic_load(&self->life_refs) != 0 ||
      atomic_load(&self->display_refs) != 0 ||
      atomic_load(&self->load_refs) != 0 ||
      atomic_load(&self->keyboard_refs) != 0 ||
      atomic_load(&self->render_refs) != 0) {
    return;
  }
  if (self->page) {
    SDL_DestroyTexture(self->page);
    self->page = NULL;
  }
  if (self->popup) {
    SDL_DestroyTexture(self->popup);
    self->popup = NULL;
  }
  free(self->title);
  free(self->url);
  free(self->label);
  free(self->pending_url);
  g_free(self->load_error_text);
  g_free(self->load_error_url);
  free(self->favicon_url);
  g_free(self->click_href);
  if (self->favicon) {
    SDL_DestroyTexture(self->favicon);
    self->favicon = NULL;
  }
  free(self);
}

static void CEF_CALLBACK client_add_ref(cef_base_ref_counted_t *base) {
  spider_client_t *self = (spider_client_t *)base;
  atomic_fetch_add(&self->client_refs, 1);
}

static int CEF_CALLBACK client_release(cef_base_ref_counted_t *base) {
  spider_client_t *self = (spider_client_t *)base;
  int left = atomic_fetch_sub(&self->client_refs, 1) - 1;
  if (left == 0) {
    self->life.base.release(&self->life.base);
    self->display.base.release(&self->display.base);
    self->load.base.release(&self->load.base);
    self->keyboard.base.release(&self->keyboard.base);
    self->render.base.release(&self->render.base);
  }
  return left == 0;
}

static int CEF_CALLBACK client_has_one_ref(cef_base_ref_counted_t *base) {
  spider_client_t *self = (spider_client_t *)base;
  return atomic_load(&self->client_refs) == 1;
}

static int CEF_CALLBACK client_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  spider_client_t *self = (spider_client_t *)base;
  return atomic_load(&self->client_refs) > 0;
}

static void CEF_CALLBACK life_add_ref(cef_base_ref_counted_t *base) {
  spider_client_t *self = SPIDER_FROM(base, life.base);
  atomic_fetch_add(&self->life_refs, 1);
}

static int CEF_CALLBACK life_release(cef_base_ref_counted_t *base) {
  spider_client_t *self = SPIDER_FROM(base, life.base);
  int left = atomic_fetch_sub(&self->life_refs, 1) - 1;
  if (left == 0) {
    client_try_free(self);
  }
  return left == 0;
}

static int CEF_CALLBACK life_has_one_ref(cef_base_ref_counted_t *base) {
  return atomic_load(&SPIDER_FROM(base, life.base)->life_refs) == 1;
}

static int CEF_CALLBACK life_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  return atomic_load(&SPIDER_FROM(base, life.base)->life_refs) > 0;
}

static void CEF_CALLBACK display_add_ref(cef_base_ref_counted_t *base) {
  atomic_fetch_add(&SPIDER_FROM(base, display.base)->display_refs, 1);
}

static int CEF_CALLBACK display_release(cef_base_ref_counted_t *base) {
  spider_client_t *self = SPIDER_FROM(base, display.base);
  int left = atomic_fetch_sub(&self->display_refs, 1) - 1;
  if (left == 0) {
    client_try_free(self);
  }
  return left == 0;
}

static int CEF_CALLBACK display_has_one_ref(cef_base_ref_counted_t *base) {
  return atomic_load(&SPIDER_FROM(base, display.base)->display_refs) == 1;
}

static int CEF_CALLBACK display_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  return atomic_load(&SPIDER_FROM(base, display.base)->display_refs) > 0;
}

static void CEF_CALLBACK load_add_ref(cef_base_ref_counted_t *base) {
  atomic_fetch_add(&SPIDER_FROM(base, load.base)->load_refs, 1);
}

static int CEF_CALLBACK load_release(cef_base_ref_counted_t *base) {
  spider_client_t *self = SPIDER_FROM(base, load.base);
  int left = atomic_fetch_sub(&self->load_refs, 1) - 1;
  if (left == 0) {
    client_try_free(self);
  }
  return left == 0;
}

static int CEF_CALLBACK load_has_one_ref(cef_base_ref_counted_t *base) {
  return atomic_load(&SPIDER_FROM(base, load.base)->load_refs) == 1;
}

static int CEF_CALLBACK load_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  return atomic_load(&SPIDER_FROM(base, load.base)->load_refs) > 0;
}

static void CEF_CALLBACK keyboard_add_ref(cef_base_ref_counted_t *base) {
  atomic_fetch_add(&SPIDER_FROM(base, keyboard.base)->keyboard_refs, 1);
}

static int CEF_CALLBACK keyboard_release(cef_base_ref_counted_t *base) {
  spider_client_t *self = SPIDER_FROM(base, keyboard.base);
  int left = atomic_fetch_sub(&self->keyboard_refs, 1) - 1;
  if (left == 0) {
    client_try_free(self);
  }
  return left == 0;
}

static int CEF_CALLBACK keyboard_has_one_ref(cef_base_ref_counted_t *base) {
  return atomic_load(&SPIDER_FROM(base, keyboard.base)->keyboard_refs) == 1;
}

static int CEF_CALLBACK keyboard_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  return atomic_load(&SPIDER_FROM(base, keyboard.base)->keyboard_refs) > 0;
}

static void CEF_CALLBACK render_add_ref(cef_base_ref_counted_t *base) {
  atomic_fetch_add(&SPIDER_FROM(base, render.base)->render_refs, 1);
}

static int CEF_CALLBACK render_release(cef_base_ref_counted_t *base) {
  spider_client_t *self = SPIDER_FROM(base, render.base);
  int left = atomic_fetch_sub(&self->render_refs, 1) - 1;
  if (left == 0) {
    client_try_free(self);
  }
  return left == 0;
}

static int CEF_CALLBACK render_has_one_ref(cef_base_ref_counted_t *base) {
  return atomic_load(&SPIDER_FROM(base, render.base)->render_refs) == 1;
}

static int CEF_CALLBACK render_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  return atomic_load(&SPIDER_FROM(base, render.base)->render_refs) > 0;
}

static cef_life_span_handler_t *CEF_CALLBACK
get_life_span_handler(cef_client_t *self) {
  spider_client_t *client = (spider_client_t *)self;
  atomic_fetch_add(&client->life_refs, 1);
  return &client->life;
}

static cef_display_handler_t *CEF_CALLBACK
get_display_handler(cef_client_t *self) {
  spider_client_t *client = (spider_client_t *)self;
  atomic_fetch_add(&client->display_refs, 1);
  return &client->display;
}

static cef_load_handler_t *CEF_CALLBACK get_load_handler(cef_client_t *self) {
  spider_client_t *client = (spider_client_t *)self;
  atomic_fetch_add(&client->load_refs, 1);
  return &client->load;
}

static cef_keyboard_handler_t *CEF_CALLBACK
get_keyboard_handler(cef_client_t *self) {
  spider_client_t *client = (spider_client_t *)self;
  atomic_fetch_add(&client->keyboard_refs, 1);
  return &client->keyboard;
}

static cef_render_handler_t *CEF_CALLBACK get_render_handler(cef_client_t *self) {
  spider_client_t *client = (spider_client_t *)self;
  atomic_fetch_add(&client->render_refs, 1);
  return &client->render;
}

typedef struct {
  cef_download_handler_t handler;
  atomic_int refs;
} spider_download_handler_t;

static spider_download_handler_t g_download_handler;

static void CEF_CALLBACK download_add_ref(cef_base_ref_counted_t *base) {
  (void)base;
  atomic_fetch_add(&g_download_handler.refs, 1);
}

static int CEF_CALLBACK download_release(cef_base_ref_counted_t *base) {
  (void)base;
  if (atomic_load(&g_download_handler.refs) > 1) {
    atomic_fetch_sub(&g_download_handler.refs, 1);
  }
  return 0;
}

static int CEF_CALLBACK download_has_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_download_handler.refs) == 1;
}

static int CEF_CALLBACK
download_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_download_handler.refs) >= 1;
}

static int CEF_CALLBACK can_download(cef_download_handler_t *self, cef_browser_t *browser,
                                     const cef_string_t *url,
                                     const cef_string_t *request_method) {
  (void)self, (void)browser, (void)url, (void)request_method;
  return 1;
}

static int CEF_CALLBACK
on_before_download(cef_download_handler_t *self, cef_browser_t *browser,
                   cef_download_item_t *download_item,
                   const cef_string_t *suggested_name,
                   cef_before_download_callback_t *callback) {
  (void)self;
  (void)browser;
  spider_download_start(download_item, suggested_name, callback);
  return 1;
}

static void CEF_CALLBACK
on_download_updated(cef_download_handler_t *self, cef_browser_t *browser,
                    cef_download_item_t *download_item,
                    cef_download_item_callback_t *callback) {
  (void)self;
  (void)browser;
  spider_download_update(download_item, callback);
}

static int g_devtools_open = 0;
static cef_client_t g_devtools_client;
static cef_life_span_handler_t g_devtools_life;

static void CEF_CALLBACK static_add_ref(cef_base_ref_counted_t *base) {
  (void)base;
}

static int CEF_CALLBACK static_release(cef_base_ref_counted_t *base) {
  (void)base;
  return 0;
}

static int CEF_CALLBACK static_has_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return 0;
}

static int CEF_CALLBACK static_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return 1;
}

static void CEF_CALLBACK devtools_after_created(cef_life_span_handler_t *self,
                                                cef_browser_t *browser) {
  (void)self;
  (void)browser;
  g_devtools_open++;
}

static void CEF_CALLBACK devtools_before_close(cef_life_span_handler_t *self,
                                               cef_browser_t *browser) {
  (void)self;
  (void)browser;
  if (g_devtools_open > 0) {
    g_devtools_open--;
  }
  spider_note_tab_closed();
}

static cef_life_span_handler_t *CEF_CALLBACK devtools_life_span(cef_client_t *self) {
  (void)self;
  return &g_devtools_life;
}

cef_client_t *spider_devtools_client(void) {
  static int ready = 0;
  if (!ready) {
    ready = 1;
    init_base(&g_devtools_client.base, sizeof(cef_client_t), static_add_ref, static_release,
              static_has_one_ref, static_has_at_least_one_ref);
    init_base(&g_devtools_life.base, sizeof(cef_life_span_handler_t), static_add_ref,
              static_release, static_has_one_ref, static_has_at_least_one_ref);
    g_devtools_life.on_after_created = devtools_after_created;
    g_devtools_life.on_before_close = devtools_before_close;
    g_devtools_client.get_life_span_handler = devtools_life_span;
  }
  return &g_devtools_client;
}

typedef struct {
  cef_context_menu_handler_t handler;
  atomic_int refs;
} spider_menu_handler_t;

static spider_menu_handler_t g_menu_handler;

static void CEF_CALLBACK menu_add_ref(cef_base_ref_counted_t *base) {
  (void)base;
  atomic_fetch_add(&g_menu_handler.refs, 1);
}

static int CEF_CALLBACK menu_release(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_fetch_sub(&g_menu_handler.refs, 1) == 1;
}

static int CEF_CALLBACK menu_has_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_menu_handler.refs) == 1;
}

static int CEF_CALLBACK menu_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_menu_handler.refs) >= 1;
}

static int CEF_CALLBACK run_context_menu(cef_context_menu_handler_t *self, cef_browser_t *browser,
                                         cef_frame_t *frame, cef_context_menu_params_t *params,
                                         cef_menu_model_t *model,
                                         cef_run_context_menu_callback_t *callback) {
  (void)self;
  (void)frame;
  if (!params || !callback) {
    return 0;
  }
  return spider_menu_open(spider_tab_for_browser(browser), params, model, callback);
}

static cef_context_menu_handler_t *CEF_CALLBACK get_context_menu_handler(cef_client_t *self) {
  (void)self;
  static int ready = 0;
  if (!ready) {
    ready = 1;
    atomic_store(&g_menu_handler.refs, 1);
    init_base(&g_menu_handler.handler.base, sizeof(cef_context_menu_handler_t), menu_add_ref,
              menu_release, menu_has_one_ref, menu_has_at_least_one_ref);
    g_menu_handler.handler.run_context_menu = run_context_menu;
  }
  atomic_fetch_add(&g_menu_handler.refs, 1);
  return &g_menu_handler.handler;
}

static void ensure_download_handler(void) {
  static int ready = 0;
  if (ready) {
    return;
  }
  ready = 1;
  atomic_store(&g_download_handler.refs, 1);
  init_base(&g_download_handler.handler.base, sizeof(cef_download_handler_t),
            download_add_ref, download_release, download_has_one_ref,
            download_has_at_least_one_ref);
  g_download_handler.handler.can_download = can_download;
  g_download_handler.handler.on_before_download = on_before_download;
  g_download_handler.handler.on_download_updated = on_download_updated;
}

static cef_download_handler_t *CEF_CALLBACK
get_download_handler(cef_client_t *self) {
  (void)self;
  ensure_download_handler();
  atomic_fetch_add(&g_download_handler.refs, 1);
  return &g_download_handler.handler;
}

typedef struct {
  cef_permission_prompt_callback_t *prompt;
  cef_media_access_callback_t *media;
  uint32_t media_bits;
  uint64_t prompt_id;
  int closed;
} spider_perm_t;

static spider_perm_t *g_permission = NULL;

static char *permission_list(uint32_t bits) {
  struct {
    uint32_t bit;
    const char *name;
  } names[] = {
      {CEF_PERMISSION_TYPE_NOTIFICATIONS, "notifications"},
      {CEF_PERMISSION_TYPE_GEOLOCATION, "your location"},
      {CEF_PERMISSION_TYPE_CAMERA_STREAM, "the camera"},
      {CEF_PERMISSION_TYPE_MIC_STREAM, "the microphone"},
      {CEF_PERMISSION_TYPE_CLIPBOARD, "the clipboard"},
      {CEF_PERMISSION_TYPE_MIDI_SYSEX, "MIDI"},
      {CEF_PERMISSION_TYPE_STORAGE_ACCESS, "storage"},
      {CEF_PERMISSION_TYPE_FILE_SYSTEM_ACCESS, "files"},
      {CEF_PERMISSION_TYPE_POINTER_LOCK, "the pointer"},
      {CEF_PERMISSION_TYPE_IDLE_DETECTION, "idle detection"},
      {CEF_PERMISSION_TYPE_MULTIPLE_DOWNLOADS, "multiple downloads"},
      {CEF_PERMISSION_TYPE_WINDOW_MANAGEMENT, "windows"},
  };
  GString *text = g_string_new("");
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    if ((bits & names[i].bit) == 0) {
      continue;
    }
    if (text->len > 0) {
      g_string_append(text, ", ");
    }
    g_string_append(text, names[i].name);
    bits &= ~names[i].bit;
  }
  if (text->len == 0) {
    g_string_append(text, "a permission");
  }
  return g_string_free(text, FALSE);
}

static char *media_list(uint32_t bits) {
  GString *text = g_string_new("");
  if (bits & CEF_MEDIA_PERMISSION_DEVICE_AUDIO_CAPTURE) {
    g_string_append(text, "the microphone");
  }
  if (bits & CEF_MEDIA_PERMISSION_DEVICE_VIDEO_CAPTURE) {
    if (text->len) {
      g_string_append(text, " and ");
    }
    g_string_append(text, "the camera");
  }
  if (bits & (CEF_MEDIA_PERMISSION_DESKTOP_AUDIO_CAPTURE |
              CEF_MEDIA_PERMISSION_DESKTOP_VIDEO_CAPTURE)) {
    if (text->len) {
      g_string_append(text, " and ");
    }
    g_string_append(text, "the screen");
  }
  if (text->len == 0) {
    g_string_append(text, "media devices");
  }
  return g_string_free(text, FALSE);
}

static void permission_finished(int accept, void *data) {
  spider_perm_t *request = data;
  if (!request || request->closed) {
    return;
  }
  request->closed = 1;
  if (g_permission == request) {
    g_permission = NULL;
  }
  if (request->prompt) {
    request->prompt->cont(request->prompt, accept ? CEF_PERMISSION_RESULT_ACCEPT
                                                  : CEF_PERMISSION_RESULT_DENY);
    request->prompt->base.release(&request->prompt->base);
    request->prompt = NULL;
  }
  if (request->media) {
    if (accept) {
      request->media->cont(request->media, request->media_bits);
    } else {
      request->media->cancel(request->media);
    }
    request->media->base.release(&request->media->base);
    request->media = NULL;
  }
}

static void ask_permission(spider_client_t *tab, const char *origin, const char *what,
                           spider_perm_t *request) {
  int verdict = spider_lua_emit3("permission_request", tab, origin, what, NULL, NULL);
  if (verdict != 0) {
    spider_message(SPIDER_MSG_INFO, "permission %s for %s: %s by Lua", what, origin,
                   verdict > 0 ? "allowed" : "denied");
    permission_finished(verdict > 0, request);
    return;
  }
  spider_ui_ask_permission(origin, what, permission_finished, request);
}

static void drop_permission(spider_perm_t *request) {
  if (!request || request->closed) {
    return;
  }
  request->closed = 1;
  if (request->prompt) {
    request->prompt->base.release(&request->prompt->base);
    request->prompt = NULL;
  }
  if (request->media) {
    request->media->base.release(&request->media->base);
    request->media = NULL;
  }
}

typedef struct {
  cef_permission_handler_t handler;
  atomic_int refs;
} spider_permission_handler_t;

static spider_permission_handler_t g_permission_handler;

static void CEF_CALLBACK permission_add_ref(cef_base_ref_counted_t *base) {
  (void)base;
  atomic_fetch_add(&g_permission_handler.refs, 1);
}

static int CEF_CALLBACK permission_release(cef_base_ref_counted_t *base) {
  (void)base;
  if (atomic_load(&g_permission_handler.refs) > 1) {
    atomic_fetch_sub(&g_permission_handler.refs, 1);
  }
  return 0;
}

static int CEF_CALLBACK permission_has_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_permission_handler.refs) == 1;
}

static int CEF_CALLBACK
permission_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_permission_handler.refs) >= 1;
}

static int CEF_CALLBACK on_request_media_access_permission(
    cef_permission_handler_t *self, cef_browser_t *browser, cef_frame_t *frame,
    const cef_string_t *requesting_origin, uint32_t requested_permissions,
    cef_media_access_callback_t *callback) {
  (void)self;
  (void)frame;
  if (!callback) {
    return 0;
  }
  spider_perm_t *request = g_new0(spider_perm_t, 1);
  callback->base.add_ref(&callback->base);
  request->media = callback;
  request->media_bits = requested_permissions;
  char *origin = spider_cef_to_utf8(requesting_origin);
  char *what = media_list(requested_permissions);
  ask_permission(spider_tab_for_browser(browser), origin, what, request);
  g_free(origin);
  g_free(what);
  return 1;
}

static int CEF_CALLBACK on_show_permission_prompt(
    cef_permission_handler_t *self, cef_browser_t *browser, uint64_t prompt_id,
    const cef_string_t *requesting_origin, uint32_t requested_permissions,
    cef_permission_prompt_callback_t *callback) {
  (void)self;
  if (!callback) {
    return 0;
  }
  if (g_permission && !g_permission->closed) {
    spider_perm_t *previous = g_permission;
    g_permission = NULL;
    drop_permission(previous);
    spider_ui_close_permission();
  }
  spider_perm_t *request = g_new0(spider_perm_t, 1);
  callback->base.add_ref(&callback->base);
  request->prompt = callback;
  request->prompt_id = prompt_id;
  g_permission = request;
  char *origin = spider_cef_to_utf8(requesting_origin);
  char *what = permission_list(requested_permissions);
  ask_permission(spider_tab_for_browser(browser), origin, what, request);
  g_free(origin);
  g_free(what);
  return 1;
}

static void CEF_CALLBACK on_dismiss_permission_prompt(
    cef_permission_handler_t *self, cef_browser_t *browser, uint64_t prompt_id,
    cef_permission_request_result_t result) {
  (void)self;
  (void)browser;
  (void)result;
  if (!g_permission || g_permission->prompt_id != prompt_id) {
    return;
  }
  spider_perm_t *request = g_permission;
  g_permission = NULL;
  if (!request->closed) {
    drop_permission(request);
  }
  spider_ui_close_permission();
}

static void ensure_permission_handler(void) {
  static int ready = 0;
  if (ready) {
    return;
  }
  ready = 1;
  atomic_store(&g_permission_handler.refs, 1);
  init_base(&g_permission_handler.handler.base, sizeof(cef_permission_handler_t),
            permission_add_ref, permission_release, permission_has_one_ref,
            permission_has_at_least_one_ref);
  g_permission_handler.handler.on_request_media_access_permission =
      on_request_media_access_permission;
  g_permission_handler.handler.on_show_permission_prompt =
      on_show_permission_prompt;
  g_permission_handler.handler.on_dismiss_permission_prompt =
      on_dismiss_permission_prompt;
}

static cef_permission_handler_t *CEF_CALLBACK
get_permission_handler(cef_client_t *self) {
  (void)self;
  ensure_permission_handler();
  atomic_fetch_add(&g_permission_handler.refs, 1);
  return &g_permission_handler.handler;
}

static void CEF_CALLBACK on_after_created(cef_life_span_handler_t *self,
                                          cef_browser_t *browser) {
  spider_client_t *client = SPIDER_FROM(self, life);
  spider_tab_on_created(client, browser);
}

static int CEF_CALLBACK on_before_popup(
    cef_life_span_handler_t *self,
    cef_browser_t *browser,
    cef_frame_t *frame,
    int popup_id,
    const cef_string_t *target_url,
    const cef_string_t *target_frame_name,
    cef_window_open_disposition_t target_disposition,
    int user_gesture,
    const cef_popup_features_t *popup_features,
    cef_window_info_t *window_info,
    cef_client_t **client,
    cef_browser_settings_t *settings,
    cef_dictionary_value_t **extra_info,
    int *no_javascript_access) {
  (void)self;
  (void)frame;
  (void)popup_id;
  (void)target_frame_name;
  (void)target_disposition;
  (void)popup_features;
  (void)window_info;
  (void)client;
  (void)settings;
  (void)extra_info;
  (void)no_javascript_access;
  char *url = spider_cef_to_utf8(target_url);
  char *replacement = NULL;
  spider_client_t *opener = spider_tab_for_browser(browser);
  if (spider_guard_popup(opener, url, user_gesture)) {
    g_free(url);
    return 1;
  }
  int verdict = spider_lua_emit3("popup", opener, url, user_gesture ? "user" : "", NULL,
                                 &replacement);
  if (verdict < 0) {
    spider_message(SPIDER_MSG_INFO, "popup blocked by Lua: %s", url);
    g_free(url);
    g_free(replacement);
    return 1;
  }
  if (replacement) {
    g_free(url);
    url = replacement;
  }
  if (spider_should_open_external(url)) {
    spider_open_external(url);
    g_free(url);
    return 1;
  }
  spider_tab_create(url);
  g_free(url);
  return 1;
}

static int CEF_CALLBACK do_close(cef_life_span_handler_t *self,
                                 cef_browser_t *browser) {
  (void)self;
  (void)browser;
  return 0;
}

static void CEF_CALLBACK on_before_close(cef_life_span_handler_t *self,
                                         cef_browser_t *browser) {
  (void)browser;
  spider_client_t *client = SPIDER_FROM(self, life);
  spider_tab_on_closed(client);
}

static void CEF_CALLBACK on_address_change(cef_display_handler_t *self,
                                           cef_browser_t *browser,
                                           cef_frame_t *frame,
                                           const cef_string_t *url) {
  (void)browser;
  spider_client_t *client = SPIDER_FROM(self, display);
  if (frame && frame->is_main && !frame->is_main(frame)) {
    return;
  }
  char *text = spider_cef_to_utf8(url);
  spider_tab_set_url(client, text);
  spider_apply_site(client);
  spider_lua_emit("url_changed", client, text, NULL);
  g_free(text);
}

static void CEF_CALLBACK on_favicon_urlchange(cef_display_handler_t *self,
                                              cef_browser_t *browser,
                                              cef_string_list_t icon_urls) {
  (void)browser;
  spider_favicon_urls_changed(SPIDER_FROM(self, display), icon_urls);
}

static void CEF_CALLBACK on_title_change(cef_display_handler_t *self,
                                         cef_browser_t *browser,
                                         const cef_string_t *title) {
  (void)browser;
  spider_client_t *client = SPIDER_FROM(self, display);
  char *text = spider_cef_to_utf8(title);
  if (spider_take_editor_title(client, text)) {
    g_free(text);
    return;
  }
  spider_tab_set_title(client, text);
  spider_lua_emit("title_changed", client, text, NULL);
  g_free(text);
}

static void CEF_CALLBACK on_status_message(cef_display_handler_t *self,
                                           cef_browser_t *browser,
                                           const cef_string_t *value) {
  (void)browser;
  spider_client_t *client = SPIDER_FROM(self, display);
  if (client != spider_tab_active()) {
    return;
  }
  char *text = spider_cef_to_utf8(value);
  spider_ui_set_hover(text);
  g_free(text);
}

static int CEF_CALLBACK on_console_message(cef_display_handler_t *self,
                                           cef_browser_t *browser,
                                           cef_log_severity_t level,
                                           const cef_string_t *message,
                                           const cef_string_t *source, int line) {
  (void)browser;
  (void)level;
  (void)source;
  (void)line;
  spider_client_t *client = SPIDER_FROM(self, display);
  char *text = spider_cef_to_utf8(message);
  int handled = g_str_has_prefix(text, "spider:");
  if (handled) {
    spider_page_message(client, text);
  }
  g_free(text);
  return handled;
}

static void CEF_CALLBACK on_loading_progress_change(cef_display_handler_t *self,
                                                    cef_browser_t *browser,
                                                    double progress) {
  (void)browser;
  spider_client_t *client = SPIDER_FROM(self, display);
  if (client != spider_tab_active()) {
    return;
  }
  spider_ui_set_progress(progress);
}

static void CEF_CALLBACK on_loading_state_change(cef_load_handler_t *self,
                                                 cef_browser_t *browser,
                                                 int is_loading,
                                                 int can_go_back,
                                                 int can_go_forward) {
  (void)browser;
  (void)can_go_back;
  (void)can_go_forward;
  spider_client_t *client = SPIDER_FROM(self, load);
  int was_loading = client->loading;
  spider_tab_set_loading(client, is_loading);
  if (is_loading && !was_loading) {
    spider_lua_emit("load_started", client, client->url, NULL);
  }
}

static void CEF_CALLBACK on_load_error(cef_load_handler_t *self, cef_browser_t *browser,
                                       cef_frame_t *frame, cef_errorcode_t code,
                                       const cef_string_t *text, const cef_string_t *url) {
  (void)browser;
  spider_client_t *client = SPIDER_FROM(self, load);
  if (code == ERR_ABORTED || !frame || (frame->is_main && !frame->is_main(frame))) {
    return;
  }
  g_free(client->load_error_text);
  g_free(client->load_error_url);
  client->load_error = (int)code;
  client->load_error_text = spider_cef_to_utf8(text);
  client->load_error_url = spider_cef_to_utf8(url);
  if (client->load_error_url[0]) {
    spider_tab_set_url(client, client->load_error_url);
  }
}

static void CEF_CALLBACK on_load_end(cef_load_handler_t *self,
                                     cef_browser_t *browser,
                                     cef_frame_t *frame,
                                     int http_status_code) {
  (void)browser;
  (void)http_status_code;
  spider_client_t *client = SPIDER_FROM(self, load);
  if (frame && frame->is_main && !frame->is_main(frame)) {
    return;
  }
  if (client->load_error) {
    char *script = spider_error_page_script(client->load_error, client->load_error_text,
                                            client->load_error_url);
    if (frame && frame->execute_java_script) {
      cef_string_t code = spider_cef_string(script);
      cef_string_t where = spider_cef_string("spider://error");
      frame->execute_java_script(frame, &code, &where, 0);
      cef_string_clear(&code);
      cef_string_clear(&where);
    }
    g_free(script);
    client->load_error = 0;
    spider_lua_emit("load_finished", client, client->url, NULL);
    return;
  }
  if (!client->is_private) {
    spider_history_add(client->url, client->title);
  }
  spider_inject_content(client);
  spider_apply_site(client);
  spider_marks_load_end(client);
  spider_lua_emit("load_finished", client, client->url, NULL);
}

static int CEF_CALLBACK on_pre_key_event(cef_keyboard_handler_t *self,
                                         cef_browser_t *browser,
                                         const cef_key_event_t *event,
                                         cef_event_handle_t os_event,
                                         int *is_keyboard_shortcut) {
  (void)browser;
  (void)os_event;
  if (is_keyboard_shortcut) {
    *is_keyboard_shortcut = 0;
  }
  spider_client_t *client = SPIDER_FROM(self, keyboard);
  (void)client;
  (void)event;
  return 0;
}

static void init_base(cef_base_ref_counted_t *base,
                      size_t size,
                      void (*add_ref)(cef_base_ref_counted_t *),
                      int (*release)(cef_base_ref_counted_t *),
                      int (*has_one_ref)(cef_base_ref_counted_t *),
                      int (*has_at_least_one_ref)(cef_base_ref_counted_t *)) {
  base->size = size;
  base->add_ref = add_ref;
  base->release = release;
  base->has_one_ref = has_one_ref;
  base->has_at_least_one_ref = has_at_least_one_ref;
}

static void CEF_CALLBACK get_view_rect(cef_render_handler_t *self,
                                       cef_browser_t *browser, cef_rect_t *rect) {
  (void)self;
  (void)browser;
  int x = 0;
  int y = 0;
  int w = 800;
  int h = 600;
  spider_ui_page_rect(&x, &y, &w, &h);
  if (w < 1) {
    w = 1;
  }
  if (h < 1) {
    h = 1;
  }
  if (rect) {
    double scale = spider_ui_scale();
    rect->x = 0;
    rect->y = 0;
    rect->width = (int)(w / scale);
    rect->height = (int)(h / scale);
    if (rect->width < 1) {
      rect->width = 1;
    }
    if (rect->height < 1) {
      rect->height = 1;
    }
  }
}

static int CEF_CALLBACK get_root_screen_rect(cef_render_handler_t *self,
                                             cef_browser_t *browser,
                                             cef_rect_t *rect) {
  (void)self;
  (void)browser;
  if (!rect || !spider_ui()->window) {
    return 0;
  }
  int wx = 0;
  int wy = 0;
  SDL_GetWindowPosition(spider_ui()->window, &wx, &wy);
  rect->x = wx;
  rect->y = wy;
  rect->width = spider_ui()->width;
  rect->height = spider_ui()->height;
  return 1;
}

static int CEF_CALLBACK get_screen_point(cef_render_handler_t *self,
                                         cef_browser_t *browser, int viewX,
                                         int viewY, int *screenX, int *screenY) {
  (void)self;
  (void)browser;
  int wx = 0;
  int wy = 0;
  int px = 0;
  int py = 0;
  int pw = 0;
  int ph = 0;
  if (spider_ui()->window) {
    SDL_GetWindowPosition(spider_ui()->window, &wx, &wy);
  }
  spider_ui_page_rect(&px, &py, &pw, &ph);
  double scale = spider_ui_scale();
  if (screenX) {
    *screenX = wx + px + (int)(viewX * scale);
  }
  if (screenY) {
    *screenY = wy + py + (int)(viewY * scale);
  }
  return 1;
}

static int CEF_CALLBACK get_screen_info(cef_render_handler_t *self,
                                        cef_browser_t *browser,
                                        cef_screen_info_t *screen_info) {
  (void)self;
  (void)browser;
  if (!screen_info) {
    return 0;
  }
  screen_info->device_scale_factor = (float)spider_ui_scale();
  screen_info->depth = 24;
  screen_info->depth_per_component = 8;
  screen_info->is_monochrome = 0;
  int wx = 0;
  int wy = 0;
  if (spider_ui()->window) {
    SDL_GetWindowPosition(spider_ui()->window, &wx, &wy);
  }
  screen_info->rect.x = wx;
  screen_info->rect.y = wy;
  screen_info->rect.width = spider_ui()->width > 0 ? spider_ui()->width : 1100;
  screen_info->rect.height = spider_ui()->height > 0 ? spider_ui()->height : 700;
  screen_info->available_rect = screen_info->rect;
  return 1;
}

static void CEF_CALLBACK on_ime_composition_range_changed(cef_render_handler_t *self,
                                                          cef_browser_t *browser,
                                                          const cef_range_t *selected_range,
                                                          size_t count,
                                                          cef_rect_t const *bounds) {
  (void)self;
  (void)browser;
  (void)selected_range;
  if (count == 0 || !bounds) {
    return;
  }
  double scale = spider_ui_scale();
  const cef_rect_t *last = &bounds[count - 1];
  spider_ime_bounds((int)(last->x * scale), (int)(last->y * scale),
                    (int)(last->width * scale), (int)(last->height * scale));
}

static void CEF_CALLBACK on_popup_show(cef_render_handler_t *self,
                                       cef_browser_t *browser, int show) {
  (void)browser;
  spider_client_t *client = SPIDER_FROM(self, render);
  spider_ui_popup_bounds(client, client->popup_x, client->popup_y, client->popup_w,
                         client->popup_h, show);
}

static void CEF_CALLBACK on_popup_size(cef_render_handler_t *self,
                                       cef_browser_t *browser,
                                       const cef_rect_t *rect) {
  (void)browser;
  spider_client_t *client = SPIDER_FROM(self, render);
  if (!rect) {
    return;
  }
  spider_ui_popup_bounds(client, rect->x, rect->y, rect->width, rect->height, 1);
}

static void CEF_CALLBACK on_paint(cef_render_handler_t *self, cef_browser_t *browser,
                                  cef_paint_element_type_t type,
                                  size_t dirtyRectsCount,
                                  const cef_rect_t *dirtyRects, const void *buffer,
                                  int width, int height) {
  (void)browser;
  spider_client_t *client = SPIDER_FROM(self, render);
  spider_ui_update_page(client, type == PET_POPUP, buffer, width, height, dirtyRects,
                        dirtyRectsCount);
}

static void CEF_CALLBACK on_accelerated_paint(cef_render_handler_t *self, cef_browser_t *browser,
                                              cef_paint_element_type_t type, size_t count,
                                              cef_rect_t const *dirty,
                                              const cef_accelerated_paint_info_t *info) {
  (void)browser;
  (void)count;
  (void)dirty;
  spider_client_t *client = SPIDER_FROM(self, render);
  spider_ui_accelerated_paint(client, type == PET_POPUP, info);
}

static int CEF_CALLBACK on_cursor_change(cef_display_handler_t *self,
                                         cef_browser_t *browser,
                                         cef_cursor_handle_t cursor,
                                         cef_cursor_type_t type,
                                         const cef_cursor_info_t *custom_cursor_info) {
  (void)self;
  (void)browser;
  (void)cursor;
  (void)custom_cursor_info;
  spider_ui_set_cursor((int)type);
  return 1;
}

static cef_jsdialog_handler_t *CEF_CALLBACK get_jsdialog_handler(cef_client_t *self) {
  (void)self;
  return spider_jsdialog_handler();
}

spider_client_t *spider_client_create(void) {
  static int next_id = 0;
  spider_client_t *client = calloc(1, sizeof(*client));
  client->id = ++next_id;
  atomic_store(&client->client_refs, 1);
  atomic_store(&client->life_refs, 1);
  atomic_store(&client->display_refs, 1);
  atomic_store(&client->load_refs, 1);
  atomic_store(&client->keyboard_refs, 1);
  atomic_store(&client->render_refs, 1);

  init_base(&client->client.base, sizeof(cef_client_t), client_add_ref,
            client_release, client_has_one_ref, client_has_at_least_one_ref);
  client->client.get_life_span_handler = get_life_span_handler;
  client->client.get_display_handler = get_display_handler;
  client->client.get_load_handler = get_load_handler;
  client->client.get_keyboard_handler = get_keyboard_handler;
  client->client.get_download_handler = get_download_handler;
  client->client.get_context_menu_handler = get_context_menu_handler;
  client->client.get_permission_handler = get_permission_handler;
  client->client.get_request_handler = get_request_handler;
  client->client.get_render_handler = get_render_handler;
  client->client.get_jsdialog_handler = get_jsdialog_handler;

  init_base(&client->life.base, sizeof(cef_life_span_handler_t), life_add_ref,
            life_release, life_has_one_ref, life_has_at_least_one_ref);
  client->life.on_before_popup = on_before_popup;
  client->life.on_after_created = on_after_created;
  client->life.do_close = do_close;
  client->life.on_before_close = on_before_close;

  init_base(&client->display.base, sizeof(cef_display_handler_t), display_add_ref,
            display_release, display_has_one_ref, display_has_at_least_one_ref);
  client->display.on_address_change = on_address_change;
  client->display.on_title_change = on_title_change;
  client->display.on_favicon_urlchange = on_favicon_urlchange;
  client->display.on_status_message = on_status_message;
  client->display.on_console_message = on_console_message;
  client->display.on_loading_progress_change = on_loading_progress_change;
  client->display.on_cursor_change = on_cursor_change;

  init_base(&client->load.base, sizeof(cef_load_handler_t), load_add_ref,
            load_release, load_has_one_ref, load_has_at_least_one_ref);
  client->load.on_loading_state_change = on_loading_state_change;
  client->load.on_load_end = on_load_end;
  client->load.on_load_error = on_load_error;

  init_base(&client->keyboard.base, sizeof(cef_keyboard_handler_t),
            keyboard_add_ref, keyboard_release, keyboard_has_one_ref,
            keyboard_has_at_least_one_ref);
  client->keyboard.on_pre_key_event = on_pre_key_event;

  init_base(&client->render.base, sizeof(cef_render_handler_t), render_add_ref,
            render_release, render_has_one_ref, render_has_at_least_one_ref);
  client->render.get_view_rect = get_view_rect;
  client->render.get_root_screen_rect = get_root_screen_rect;
  client->render.get_screen_point = get_screen_point;
  client->render.get_screen_info = get_screen_info;
  client->render.on_popup_show = on_popup_show;
  client->render.on_popup_size = on_popup_size;
  client->render.on_paint = on_paint;
  client->render.on_accelerated_paint = on_accelerated_paint;
  client->render.on_ime_composition_range_changed = on_ime_composition_range_changed;
  return client;
}

typedef struct {
  cef_browser_process_handler_t handler;
  atomic_int refs;
} spider_process_t;

typedef struct {
  cef_app_t app;
  atomic_int refs;
  spider_process_t *process;
} spider_app_t;

static spider_app_t g_app;
static spider_process_t g_process;

static void CEF_CALLBACK app_add_ref(cef_base_ref_counted_t *base) {
  (void)base;
  atomic_fetch_add(&g_app.refs, 1);
}

static int CEF_CALLBACK app_release(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_fetch_sub(&g_app.refs, 1) - 1 == 0;
}

static int CEF_CALLBACK app_has_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_app.refs) == 1;
}

static int CEF_CALLBACK app_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_app.refs) > 0;
}

static void CEF_CALLBACK process_add_ref(cef_base_ref_counted_t *base) {
  (void)base;
  atomic_fetch_add(&g_process.refs, 1);
}

static int CEF_CALLBACK process_release(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_fetch_sub(&g_process.refs, 1) - 1 == 0;
}

static int CEF_CALLBACK process_has_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_process.refs) == 1;
}

static int CEF_CALLBACK process_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_process.refs) > 0;
}

static void run_cef_work(void) {
  if (g_in_pump) {
    return;
  }
  g_in_pump = 1;
  Uint64 start = SDL_GetPerformanceCounter();
  cef_do_message_loop_work();
  spider_perf_pump(SDL_GetPerformanceCounter() - start);
  g_in_pump = 0;
}

static gboolean spider_pump_cb(gpointer data) {
  (void)data;
  g_pump_id = 0;
  run_cef_work();
  return G_SOURCE_REMOVE;
}

static gboolean spider_pump_tick(gpointer data) {
  (void)data;
  run_cef_work();
  return G_SOURCE_CONTINUE;
}

static void install_pump(int64_t delay_ms) {
  if (g_pump_id != 0) {
    g_source_remove(g_pump_id);
    g_pump_id = 0;
  }
  if (delay_ms <= 0) {
    g_pump_id = g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, spider_pump_cb, NULL, NULL);
  } else {
    g_pump_id = g_timeout_add_full(G_PRIORITY_DEFAULT_IDLE, (guint)delay_ms,
                                   spider_pump_cb, NULL, NULL);
  }
}

static gboolean marshal_schedule(gpointer data) {
  (void)data;
  int64_t delay = atomic_load(&g_pending_delay);
  atomic_store(&g_marshal_queued, 0);
  install_pump(delay);
  if (atomic_load(&g_pending_delay) != delay &&
      atomic_exchange(&g_marshal_queued, 1) == 0) {
    g_idle_add(marshal_schedule, NULL);
  }
  return G_SOURCE_REMOVE;
}

static void CEF_CALLBACK on_schedule_message_pump_work(
    cef_browser_process_handler_t *self,
    int64_t delay_ms) {
  (void)self;
  if (!atomic_load(&g_loop_ready)) {
    g_pump_waiting = 1;
    g_pump_delay = delay_ms;
    return;
  }
  atomic_store(&g_pending_delay, delay_ms);
  if (atomic_exchange(&g_marshal_queued, 1) == 0) {
    g_idle_add(marshal_schedule, NULL);
  }
}

static void CEF_CALLBACK on_before_command_line(
    cef_app_t *self,
    const cef_string_t *process_type,
    cef_command_line_t *command_line) {
  (void)self;
  if (process_type && process_type->length > 0) {
    return;
  }
  if (!command_line || !command_line->append_switch_with_value) {
    return;
  }
#ifdef _WIN32
  cef_string_t occluded = spider_cef_string("disable-backgrounding-occluded-windows");
  command_line->append_switch(command_line, &occluded);
  cef_string_clear(&occluded);
  if (!spider_gpu_requested()) {
    cef_string_t compositing = spider_cef_string("disable-gpu-compositing");
    command_line->append_switch(command_line, &compositing);
    cef_string_clear(&compositing);
  }
  cef_string_t features = spider_cef_string("disable-features");
  cef_string_t blocked = spider_cef_string(
      "KeyboardLock,SystemKeyboardLock,KeyboardLockPrompt,FedCm,CalculateNativeWinOcclusion");
#else
  cef_string_t name = spider_cef_string("ozone-platform");
  cef_string_t value = spider_cef_string("x11");
  command_line->append_switch_with_value(command_line, &name, &value);
  cef_string_clear(&name);
  cef_string_clear(&value);
  cef_string_t features = spider_cef_string("disable-features");
  cef_string_t blocked =
      spider_cef_string("KeyboardLock,SystemKeyboardLock,KeyboardLockPrompt,FedCm");
#endif
  command_line->append_switch_with_value(command_line, &features, &blocked);
  cef_string_clear(&features);
  cef_string_clear(&blocked);
  const char *proxy = spider_setting_get("proxy", NULL);
  if (proxy && proxy[0]) {
    cef_string_t proxy_name = spider_cef_string("proxy-server");
    cef_string_t proxy_value = spider_cef_string(proxy);
    command_line->append_switch_with_value(command_line, &proxy_name, &proxy_value);
    cef_string_clear(&proxy_name);
    cef_string_clear(&proxy_value);
  }
  const char *scheme = spider_config_color_scheme();
  if (strcmp(scheme, "system") != 0) {
    char blink[64];
    snprintf(blink, sizeof(blink), "preferredColorScheme=%s",
             strcmp(scheme, "light") == 0 ? "1" : "0");
    cef_string_t blink_name = spider_cef_string("blink-settings");
    cef_string_t blink_value = spider_cef_string(blink);
    command_line->append_switch_with_value(command_line, &blink_name, &blink_value);
    cef_string_clear(&blink_name);
    cef_string_clear(&blink_value);
  }
}

static void CEF_CALLBACK on_context_initialized(
    cef_browser_process_handler_t *self) {
  (void)self;
  spider_try_boot();
}

typedef struct {
  cef_request_handler_t handler;
  atomic_int refs;
} spider_browse_handler_t;

static spider_browse_handler_t g_browse_handler;
static int g_browse_ready = 0;

static void CEF_CALLBACK browse_add_ref(cef_base_ref_counted_t *base) {
  (void)base;
  atomic_fetch_add(&g_browse_handler.refs, 1);
}

static int CEF_CALLBACK browse_release(cef_base_ref_counted_t *base) {
  (void)base;
  if (atomic_load(&g_browse_handler.refs) > 1) {
    atomic_fetch_sub(&g_browse_handler.refs, 1);
  }
  return 0;
}

static int CEF_CALLBACK browse_has_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_browse_handler.refs) == 1;
}

static int CEF_CALLBACK browse_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_browse_handler.refs) >= 1;
}

static int CEF_CALLBACK on_before_browse(cef_request_handler_t *self,
                                         cef_browser_t *browser, cef_frame_t *frame,
                                         cef_request_t *request, int user_gesture,
                                         int is_redirect) {
  (void)self;
  (void)is_redirect;
  if (frame && frame->is_main && !frame->is_main(frame)) {
    return 0;
  }
  if (!request || !request->get_url) {
    return 0;
  }
  cef_string_userfree_t raw = request->get_url(request);
  char *url = spider_cef_to_utf8(raw);
  spider_userfree_free(raw);
  if (spider_should_open_external(url)) {
    spider_open_external(url);
    g_free(url);
    return 1;
  }
  spider_client_t *client = spider_tab_for_browser(browser);
  unsigned int transition = request->get_transition_type
                                ? (unsigned int)request->get_transition_type(request)
                                : 0;
  if (spider_guard_navigation(client, url, user_gesture, is_redirect, transition)) {
    g_free(url);
    return 1;
  }
  int verdict = spider_lua_emit("navigate", client, url, user_gesture ? "user" : "");
  g_free(url);
  return verdict < 0 ? 1 : 0;
}

static cef_request_handler_t *g_adblock_req = NULL;

static cef_resource_request_handler_t *CEF_CALLBACK wrap_resource_handler(
    cef_request_handler_t *self, cef_browser_t *browser, cef_frame_t *frame,
    cef_request_t *request, int is_navigation, int is_download,
    const cef_string_t *request_initiator, int *disable_default_handling) {
  (void)self;
  if (!g_adblock_req) {
    g_adblock_req = spider_adblock_request_handler();
  }
  if (!g_adblock_req || !g_adblock_req->get_resource_request_handler) {
    return NULL;
  }
  return g_adblock_req->get_resource_request_handler(
      g_adblock_req, browser, frame, request, is_navigation, is_download,
      request_initiator, disable_default_handling);
}

static cef_request_handler_t *CEF_CALLBACK get_request_handler(cef_client_t *self) {
  (void)self;
  if (!g_browse_ready) {
    g_browse_ready = 1;
    atomic_store(&g_browse_handler.refs, 1);
    init_base(&g_browse_handler.handler.base, sizeof(cef_request_handler_t),
              browse_add_ref, browse_release, browse_has_one_ref,
              browse_has_at_least_one_ref);
    g_browse_handler.handler.on_before_browse = on_before_browse;
    g_browse_handler.handler.get_resource_request_handler = wrap_resource_handler;
  }
  atomic_fetch_add(&g_browse_handler.refs, 1);
  return &g_browse_handler.handler;
}

static cef_render_process_handler_t *CEF_CALLBACK
get_render_process_handler(cef_app_t *self) {
  (void)self;
  return spider_adblock_render_handler();
}

static cef_browser_process_handler_t *CEF_CALLBACK
get_browser_process_handler(cef_app_t *self) {
  (void)self;
  atomic_fetch_add(&g_process.refs, 1);
  return &g_process.handler;
}

void spider_pump_arm(void) {
  atomic_store(&g_loop_ready, 1);
  if (g_pump_tick == 0) {
    g_pump_tick = g_timeout_add_full(G_PRIORITY_DEFAULT_IDLE, 33, spider_pump_tick,
                                    NULL, NULL);
  }
  if (g_pump_waiting) {
    g_pump_waiting = 0;
    install_pump(g_pump_delay);
  } else {
    install_pump(0);
  }
}

cef_app_t *spider_app_create(void) {
  memset(&g_app, 0, sizeof(g_app));
  memset(&g_process, 0, sizeof(g_process));
  atomic_store(&g_app.refs, 1);
  atomic_store(&g_process.refs, 1);

  init_base(&g_app.app.base, sizeof(cef_app_t), app_add_ref, app_release,
            app_has_one_ref, app_has_at_least_one_ref);
  g_app.app.on_before_command_line_processing = on_before_command_line;
  g_app.app.get_browser_process_handler = get_browser_process_handler;
  g_app.app.get_render_process_handler = get_render_process_handler;

  init_base(&g_process.handler.base, sizeof(cef_browser_process_handler_t),
            process_add_ref, process_release, process_has_one_ref,
            process_has_at_least_one_ref);
  g_process.handler.on_context_initialized = on_context_initialized;
  g_process.handler.on_schedule_message_pump_work =
      on_schedule_message_pump_work;
  return &g_app.app;
}

void spider_request_quit(void) {
  if (g_quitting || spider_page_ask_quit()) {
    return;
  }
  for (int i = 0; i < spider_tab_count(); i++) {
    spider_tab_at(i)->force_unload = 1;
  }
  spider_ui_save_window();
  spider_lua_emit("quit", NULL, NULL, NULL);
  spider_lua_storage_save_all();
  spider_adblock_stop();
  spider_session_save();
  spider_session_freeze();
  spider_flush_cookies();
  g_quitting = 1;
  spider_tabs_close_devtools();
  if (spider_tab_count() == 0 && g_devtools_open == 0) {
    spider_ui_quit();
    return;
  }
  spider_tabs_close_all();
}

void spider_note_tab_closed(void) {
  if (spider_tab_count() == 0 && g_devtools_open == 0) {
    g_quitting = 1;
    spider_ui_quit();
  }
}
