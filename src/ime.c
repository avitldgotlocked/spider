#include "spider.h"

#include <stdio.h>
#include <string.h>

static int g_composing = 0;

static cef_browser_host_t *host_for(spider_client_t *client) {
  if (!client || !client->browser) {
    return NULL;
  }
  return client->browser->get_host(client->browser);
}

static void send_chars(cef_browser_host_t *host, const char *utf8) {
  for (const char *p = utf8; p && *p; p = g_utf8_next_char(p)) {
    gunichar ch = g_utf8_get_char(p);
    char16_t units[2];
    int n = 1;
    if (ch > 0xFFFF) {
      ch -= 0x10000;
      units[0] = (char16_t)(0xD800 + (ch >> 10));
      units[1] = (char16_t)(0xDC00 + (ch & 0x3FF));
      n = 2;
    } else {
      units[0] = (char16_t)ch;
    }
    for (int i = 0; i < n; i++) {
      cef_key_event_t typed = {0};
      typed.size = sizeof(typed);
      typed.type = KEYEVENT_CHAR;
      typed.character = units[i];
      typed.unmodified_character = units[i];
      typed.windows_key_code = (int)units[i];
      host->send_key_event(host, &typed);
    }
  }
}

void spider_ime_commit(spider_client_t *client, const char *utf8) {
  cef_browser_host_t *host = host_for(client);
  if (!host) {
    return;
  }
  if (g_composing && host->ime_commit_text) {
    cef_string_t text = spider_cef_string(utf8);
    cef_range_t none = {UINT32_MAX, UINT32_MAX};
    host->ime_commit_text(host, &text, &none, 0);
    cef_string_clear(&text);
    g_composing = 0;
  } else if (host->send_key_event) {
    send_chars(host, utf8);
  }
  host->base.release(&host->base);
}

void spider_ime_composition(spider_client_t *client, const char *utf8, int cursor, int length) {
  cef_browser_host_t *host = host_for(client);
  if (!host) {
    return;
  }
  if (!utf8 || !utf8[0]) {
    if (g_composing && host->ime_cancel_composition) {
      host->ime_cancel_composition(host);
    }
    g_composing = 0;
  } else if (host->ime_set_composition) {
    cef_string_t text = spider_cef_string(utf8);
    cef_composition_underline_t underline = {0};
    underline.size = sizeof(underline);
    underline.range.from = 0;
    underline.range.to = (uint32_t)text.length;
    underline.color = 0;
    underline.background_color = 0;
    underline.thick = 0;
    underline.style = CEF_CUS_SOLID;
    cef_range_t none = {UINT32_MAX, UINT32_MAX};
    uint32_t start = cursor < 0 ? (uint32_t)text.length : (uint32_t)cursor;
    cef_range_t selection = {start, start + (uint32_t)(length > 0 ? length : 0)};
    host->ime_set_composition(host, &text, 1, &underline, &none, &selection);
    cef_string_clear(&text);
    g_composing = 1;
  }
  host->base.release(&host->base);
}

void spider_ime_cancel(spider_client_t *client) {
  if (!g_composing) {
    return;
  }
  cef_browser_host_t *host = host_for(client);
  if (host) {
    if (host->ime_cancel_composition) {
      host->ime_cancel_composition(host);
    }
    host->base.release(&host->base);
  }
  g_composing = 0;
}

void spider_ime_bounds(int x, int y, int w, int h) {
  int px = 0;
  int py = 0;
  int pw = 0;
  int ph = 0;
  spider_ui_page_rect(&px, &py, &pw, &ph);
  SDL_Rect rect = {x + px, y + py, w > 0 ? w : 1, h > 0 ? h : 16};
  SDL_SetTextInputRect(&rect);
}
