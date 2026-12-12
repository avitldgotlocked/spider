#include "spider.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

enum { SPIDER_MESSAGES_MAX = 500 };

typedef struct {
  time_t when;
  spider_msg_level_t level;
  char *text;
} message_t;

static message_t g_ring[SPIDER_MESSAGES_MAX];
static int g_start = 0;
static int g_count = 0;

void spider_message(spider_msg_level_t level, const char *fmt, ...) {
  va_list args;
  va_start(args, fmt);
  char *text = g_strdup_vprintf(fmt, args);
  va_end(args);
  if (level != SPIDER_MSG_INFO) {
    fprintf(stderr, "spider: %s\n", text);
  }
  int slot = (g_start + g_count) % SPIDER_MESSAGES_MAX;
  if (g_count == SPIDER_MESSAGES_MAX) {
    g_free(g_ring[g_start].text);
    slot = g_start;
    g_start = (g_start + 1) % SPIDER_MESSAGES_MAX;
  } else {
    g_count++;
  }
  g_ring[slot].when = time(NULL);
  g_ring[slot].level = level;
  g_ring[slot].text = text;
}

char *spider_messages_text(void) {
  GString *out = g_string_new("");
  if (g_count == 0) {
    g_string_append(out, "no messages\n");
  }
  for (int i = 0; i < g_count; i++) {
    const message_t *m = &g_ring[(g_start + i) % SPIDER_MESSAGES_MAX];
    struct tm tm;
    localtime_r(&m->when, &tm);
    char stamp[16];
    strftime(stamp, sizeof(stamp), "%H:%M:%S", &tm);
    const char *tag = m->level == SPIDER_MSG_ERROR     ? "error"
                      : m->level == SPIDER_MSG_WARNING ? "warn "
                                                       : "info ";
    g_string_append_printf(out, "%s %s %s\n", stamp, tag, m->text);
  }
  return g_string_free(out, FALSE);
}

void spider_show_messages(void) {
  char *text = spider_messages_text();
  spider_ui_set_mode(SPIDER_MODE_HELP);
  spider_ui_set_panel(text);
  spider_ui_panel_scroll(1 << 20);
  g_free(text);
}

const char *spider_messages_last(void) {
  if (g_count == 0) {
    return NULL;
  }
  return g_ring[(g_start + g_count - 1) % SPIDER_MESSAGES_MAX].text;
}
