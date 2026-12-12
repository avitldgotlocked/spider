#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void spider_segment_free(gpointer data) {
  spider_segment_t *seg = data;
  if (!seg) {
    return;
  }
  g_free(seg->name);
  g_free(seg->text);
  g_free(seg);
}

static int has_word(const char *list, const char *word) {
  if (!list) {
    return 0;
  }
  char **parts = g_strsplit_set(list, " ,", -1);
  int hit = 0;
  for (int i = 0; parts[i]; i++) {
    if (strcmp(parts[i], word) == 0) {
      hit = 1;
    }
  }
  g_strfreev(parts);
  return hit;
}

int spider_statusbar_uses(const char *segment) {
  return has_word(spider_setting_get("statusbar.left", NULL), segment) ||
         has_word(spider_setting_get("statusbar.right", NULL), segment);
}

static char *host_of_url(const char *url) {
  if (!url) {
    return NULL;
  }
  GUri *uri = g_uri_parse(url, G_URI_FLAGS_PARSE_RELAXED, NULL);
  char *host = uri && g_uri_get_host(uri) ? g_strdup(g_uri_get_host(uri)) : NULL;
  if (uri) {
    g_uri_unref(uri);
  }
  return host;
}

static char *segment_text(const char *name, spider_client_t *active) {
  spider_ui_t *ui = spider_ui();
  if (strcmp(name, "mode") == 0) {
    return g_strdup(ui->mode_text);
  }
  if (strcmp(name, "keys") == 0) {
    return g_strdup(ui->keystring);
  }
  if (strcmp(name, "url") == 0) {
    return g_strdup(ui->status);
  }
  if (strcmp(name, "title") == 0) {
    return g_strdup(active && active->title ? active->title : "");
  }
  if (strcmp(name, "progress") == 0) {
    if (active && active->loading && ui->progress > 0 && ui->progress < 1) {
      return g_strdup_printf("%d%%", (int)(ui->progress * 100));
    }
    return g_strdup("");
  }
  if (strcmp(name, "index") == 0) {
    int count = spider_tab_count();
    return count ? g_strdup_printf("%d/%d", spider_tab_index(active) + 1, count) : g_strdup("");
  }
  if (strcmp(name, "private") == 0) {
    return g_strdup(active && active->is_private ? "private" : "");
  }
  if (strcmp(name, "scroll") == 0) {
    return g_strdup(active ? active->scroll_text : "");
  }
  if (strcmp(name, "zoom") == 0) {
    char *host = host_of_url(active ? active->url : NULL);
    double zoom = spider_config_zoom_for_host(host);
    g_free(host);
    return zoom > 0.999 && zoom < 1.001 ? g_strdup("") : g_strdup_printf("%d%%",
                                                                           (int)(zoom * 100 + 0.5));
  }
  if (strcmp(name, "clock") == 0) {
    char buf[16];
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(buf, sizeof(buf), "%H:%M", &tm);
    return g_strdup(buf);
  }
  return NULL;
}

static void resolve_side(const char *list, GPtrArray *out, spider_client_t *active) {
  char **parts = g_strsplit_set(list ? list : "", " ,", -1);
  for (int i = 0; parts[i]; i++) {
    const char *name = parts[i];
    if (!name[0]) {
      continue;
    }
    spider_segment_t *seg = g_new0(spider_segment_t, 1);
    seg->name = g_strdup(name);
    seg->flexible = strcmp(name, "url") == 0;
    seg->text = segment_text(name, active);
    if (!seg->text) {
      if (!spider_lua_segment(name, active, &seg->text, &seg->fg, &seg->has_fg, &seg->bg,
                              &seg->has_bg)) {
        spider_segment_free(seg);
        continue;
      }
    }
    char key[160];
    uint32_t c = 0;
    snprintf(key, sizeof(key), "colors.statusbar.segment.%s.fg", name);
    const char *v = spider_setting_get(key, NULL);
    if (!seg->has_fg && v && v[0] && spider_parse_color(v, &c)) {
      seg->fg = c;
      seg->has_fg = 1;
    }
    snprintf(key, sizeof(key), "colors.statusbar.segment.%s.bg", name);
    v = spider_setting_get(key, NULL);
    if (!seg->has_bg && v && v[0] && spider_parse_color(v, &c)) {
      seg->bg = c;
      seg->has_bg = 1;
    }
    if (!seg->has_fg && (strcmp(name, "mode") == 0 || strcmp(name, "keys") == 0)) {
      seg->fg = spider_setting_color("colors.statusbar.mode");
      seg->has_fg = 1;
    }
    g_ptr_array_add(out, seg);
  }
  g_strfreev(parts);
}

void spider_statusbar_resolve(GPtrArray *left, GPtrArray *right) {
  spider_client_t *active = spider_tab_active();
  resolve_side(spider_setting_get("statusbar.left", NULL), left, active);
  resolve_side(spider_setting_get("statusbar.right", NULL), right, active);
}

int spider_statusbar_message(spider_client_t *client, const char *message) {
  if (!g_str_has_prefix(message, "spider:scroll\t")) {
    return 0;
  }
  if (client) {
    snprintf(client->scroll_text, sizeof(client->scroll_text), "%s",
             message + strlen("spider:scroll\t"));
    if (client == spider_tab_active() && spider_statusbar_uses("scroll")) {
      spider_ui_refresh();
    }
  }
  return 1;
}

const char *spider_statusbar_scroll_script(void) {
  return "(function(){if(window.__spiderScroll)return;window.__spiderScroll=1;var last='';"
         "function report(){var d=document.documentElement,max=d.scrollHeight-innerHeight,"
         "y=scrollY,t=max<=0?'all':y<=0?'top':y>=max-1?'bot':Math.round(100*y/max)+'%';"
         "if(t!==last){last=t;console.log('spider:scroll\\t'+t);}}"
         "var queued=false;addEventListener('scroll',function(){if(!queued){queued=true;"
         "requestAnimationFrame(function(){queued=false;report();});}},{passive:true});"
         "addEventListener('load',report);report();})();";
}
