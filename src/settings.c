#include "spider.h"

#include <ctype.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { ST_BOOL, ST_INT, ST_DOUBLE, ST_STRING, ST_ENUM, ST_COLOR } st_type_t;

typedef struct {
  char *saved;
  char *session;
  char *theme;
} layered_t;

typedef struct {
  const char *name;
  st_type_t type;
  const char *def;
  const char *choices;
  int flags;
  void (*changed)(const char *name, const char *host);
  const char *help;
  layered_t base;
  GHashTable *hosts;
} setting_t;

static void changed_adblock(const char *name, const char *host);
static void changed_cookies(const char *name, const char *host);
static void changed_color_scheme(const char *name, const char *host);
static void changed_site(const char *name, const char *host);
static void changed_ui(const char *name, const char *host);
static void changed_restart(const char *name, const char *host);
static void changed_adblock_allow(const char *name, const char *host);
static void changed_adblock_lists(const char *name, const char *host);
static void changed_spellcheck(const char *name, const char *host);
static void changed_theme(const char *name, const char *host);

#define PH SPIDER_SETTING_PER_HOST
#define RS SPIDER_SETTING_RESTART

static setting_t k_table[] = {
    {"adblock", ST_BOOL, "true", NULL, 0, changed_adblock, "Block ads and trackers."},
    {"color-scheme", ST_ENUM, "dark", "dark|light|system", 0, changed_color_scheme,
     "prefers-color-scheme for pages."},
    {"cookies", ST_ENUM, "accept", "accept|no-third-party|never", 0, changed_cookies,
     "Cookie policy."},
    {"downloads.dir", ST_STRING, "", NULL, 0, NULL, "Download directory (default XDG)."},
    {"downloads.prompt", ST_BOOL, "false", NULL, 0, NULL, "Ask where to save downloads."},
    {"editor", ST_STRING, "", NULL, 0, NULL,
     "External editor (default $EDITOR, else vi; Notepad on Windows)."},
    {"fonts.path", ST_STRING, "", NULL, 0, changed_ui, "TTF font file for the chrome."},
    {"fonts.size", ST_INT, "13", "6|72", 0, changed_ui, "Chrome font size."},
    {"gpu", ST_BOOL, "false", NULL, RS, changed_restart, "GPU (shared texture) painting."},
    {"hints.chars", ST_STRING, "asdfghjkl", NULL, 0, NULL, "Characters used for hint labels."},
    {"home", ST_STRING, "", NULL, 0, NULL, "Home page (default built-in)."},
    {"images", ST_BOOL, "true", NULL, PH, changed_site, "Load images."},
    {"javascript", ST_BOOL, "true", NULL, PH, changed_site, "Run JavaScript."},
    {"plugins.disabled", ST_STRING, "", NULL, 0, NULL,
     "Plugins not to load, comma-separated (applies on config-source)."},
    {"proxy", ST_STRING, "", NULL, RS, changed_restart, "Proxy server, e.g. socks5://host:1080."},
    {"sandbox", ST_BOOL, "true", NULL, RS, changed_restart, "Chromium sandbox."},
    {"scroll.step", ST_INT, "70", "1|10000", 0, NULL, "Pixels per scroll step."},
    {"search.url", ST_STRING, "https://duckduckgo.com/?q=%s", NULL, 0, NULL,
     "Search URL, %s is the query."},
    {"session.restore", ST_BOOL, "true", NULL, 0, NULL, "Offer to restore the last session."},
    {"spellcheck", ST_STRING, "", NULL, 0, changed_spellcheck,
     "Spellcheck languages, e.g. en-US,de (empty: off)."},
    {"statusbar.height", ST_INT, "23", "10|100", 0, changed_ui, "Status bar height."},
    {"tabs.favicons", ST_BOOL, "true", NULL, 0, changed_ui, "Show site icons in tabs."},
    {"tabs.height", ST_INT, "23", "0|100", 0, changed_ui, "Tab bar height (0 hides it)."},
    {"tabs.open-next", ST_BOOL, "false", NULL, 0, NULL,
     "Open new tabs next to the current one instead of at the end."},
    {"theme", ST_STRING, "", NULL, 0, changed_theme,
     "Theme file: NAME (themes/NAME.lua in the config directory) or a path; empty: none."},
    {"ui.scale", ST_DOUBLE, "0", "0|4", 0, changed_ui, "UI and page scale (0 = auto)."},
    {"ui.renderer", ST_ENUM, "auto", "auto|direct3d11|direct3d12|direct3d|opengl|opengles2|software",
     RS, changed_restart, "How SDL draws the window (restart to apply; auto picks the best)."},
    {"user-agent", ST_STRING, "", NULL, PH, changed_site, "User-Agent override."},
    {"zoom", ST_DOUBLE, "1", "0.25|5", PH, changed_site, "Page zoom factor."},
    {"adblock.allow", ST_BOOL, "false", NULL, PH, changed_adblock_allow,
     "Turn adblock off for this host (per host)."},
    {"adblock.lists", ST_STRING,
     "easylist=https://easylist.to/easylist/easylist.txt,"
     "easyprivacy=https://easylist.to/easylist/easyprivacy.txt,"
     "ublock-filters=https://raw.githubusercontent.com/uBlockOrigin/uAssets/master/filters/filters.txt,"
     "ublock-privacy=https://raw.githubusercontent.com/uBlockOrigin/uAssets/master/filters/privacy.txt,"
     "ublock-unbreak=https://raw.githubusercontent.com/uBlockOrigin/uAssets/master/filters/unbreak.txt,"
     "ublock-quick-fixes=https://raw.githubusercontent.com/uBlockOrigin/uAssets/master/filters/quick-fixes.txt",
     NULL, 0, changed_adblock_lists, "Filter lists: NAME=URL or URL or a file path, comma-separated."},
    {"completion.sources", ST_STRING, "tabs bookmarks quickmarks lua history suggestions", NULL, 0,
     NULL, "URL completion sources, in order."},
    {"completion.suggestions", ST_BOOL, "false", NULL, 0, NULL,
     "Fetch search suggestions from engines that have a suggest URL."},
    {"fonts.hints", ST_STRING, "monospace", NULL, 0, changed_ui, "CSS font family for hint labels."},
    {"fonts.panel", ST_STRING, "", NULL, 0, changed_ui, "Panel font: PATH[:SIZE] (empty: fonts.path)."},
    {"fonts.statusbar", ST_STRING, "", NULL, 0, changed_ui,
     "Status bar font: PATH[:SIZE] (empty: fonts.path)."},
    {"fonts.tabs", ST_STRING, "", NULL, 0, changed_ui, "Tab bar font: PATH[:SIZE] (empty: fonts.path)."},
    {"keys.timeout", ST_INT, "0", "0|10000", 0, NULL,
     "ms before a key that also starts a longer binding runs on its own (0: never wait)."},
    {"panel.padding", ST_INT, "4", "0|40", 0, changed_ui, "Panel padding."},
    {"search.suggest-url", ST_STRING, "", NULL, 0, NULL,
     "Suggestion URL for plain-text searches (empty: automatic for DuckDuckGo and Google)."},
    {"search.default", ST_STRING, "", NULL, 0, NULL,
     "Search engine (keyword) for plain text; empty uses search.url."},
    {"start.page", ST_STRING, "", NULL, 0, NULL,
     "Your own start page: an HTML file whose {{search}}, {{bookmarks}}, {{recent}}... spider "
     "fills in. Empty: startpage.html in the config folder if it exists, else the built-in page. "
     ":startpage-edit creates one to start from."},
    {"start.sections", ST_STRING, "search bookmarks frequent recent quickmarks keys", NULL, 0,
     NULL,
     "What the start page shows, in order: search bookmarks frequent recent quickmarks keys."},
    {"statusbar.left", ST_STRING, "mode keys url", NULL, 0, changed_ui,
     "Status bar segments on the left."},
    {"statusbar.padding", ST_INT, "8", "0|40", 0, changed_ui, "Status bar padding."},
    {"statusbar.right", ST_STRING, "private index", NULL, 0, changed_ui,
     "Status bar segments on the right."},
    {"tabs.indicator", ST_ENUM, "none", "none|bar", 0, changed_ui, "Loading indicator on tabs."},
    {"tabs.max-width", ST_INT, "220", "20|2000", 0, changed_ui, "Widest a tab gets."},
    {"tabs.min-width", ST_INT, "80", "20|2000", 0, changed_ui,
     "Narrowest a tab gets; more tabs scroll."},
    {"tabs.padding", ST_INT, "8", "0|40", 0, changed_ui, "Space around tab titles."},
    {"tabs.position", ST_ENUM, "top", "top|bottom|left|right|hidden", 0, changed_ui,
     "Where the tabs are: a bar at the top or bottom, or a column on the left or right."},
    {"tabs.width", ST_INT, "200", "60|1000", 0, changed_ui,
     "Width of the tab column when tabs.position is left or right."},
    {"tabs.selected-indicator", ST_ENUM, "none", "none|top|bottom|side", 0, changed_ui,
     "Draw a line in colors.tabs.selected.indicator on the selected tab (side: the edge "
     "next to the page)."},
    {"tabs.sleep", ST_BOOL, "false", NULL, PH, NULL,
     "Put tabs you haven't looked at for tabs.sleep-after minutes to sleep to save memory. "
     "They reload when you switch to them. Tabs playing audio or video, pinned tabs and "
     "private tabs stay awake. Per site: :set tabs.sleep example.com false."},
    {"tabs.sleep-after", ST_INT, "30", "1|10080", 0, NULL,
     "Minutes a background tab waits before it goes to sleep (with tabs.sleep on)."},
    {"redirects", ST_ENUM, "ask", "ask|block|allow", PH, NULL,
     "When a site tries to send you to another site, or open one in a new tab, without you "
     "clicking a link to it: ask in the status bar, block it silently, or allow it. Per site: "
     ":set redirects example.com block."},
    {"updates.check", ST_BOOL, "true", NULL, 0, NULL,
     "Check once a day whether a newer spider release is out, and say so in the status bar."},
    {"tabs.show", ST_ENUM, "always", "always|multiple", 0, changed_ui,
     "multiple: hide the tab bar with a single tab."},
    {"tabs.title-format", ST_STRING, "{pin}{mute}{title}", NULL, 0, changed_ui,
     "Tab label: {index} {title} {host} {pin} {mute} {private}."},
    {"colors.tabs.indicator.loading", ST_COLOR, "#ffd700", NULL, 0, changed_ui, NULL},
    {"colors.tabs.selected.indicator", ST_COLOR, "#ffd700", NULL, 0, changed_ui, NULL},
    {"colors.tabs.separator", ST_COLOR, "", NULL, 0, changed_ui, NULL},
    {"colors.tabs.border", ST_COLOR, "#333333", NULL, 0, changed_ui, NULL},
    {"colors.tabs.pinned.bg", ST_COLOR, "", NULL, 0, changed_ui, NULL},
    {"colors.tabs.pinned.fg", ST_COLOR, "", NULL, 0, changed_ui, NULL},
    {"colors.tabs.sleeping.fg", ST_COLOR, "#888888", NULL, 0, changed_ui, NULL},
    {"colors.statusbar.border", ST_COLOR, "", NULL, 0, changed_ui, NULL},
    {"colors.pages.bg", ST_COLOR, "#0e0e10", NULL, 0, NULL, NULL},
    {"colors.pages.surface", ST_COLOR, "#16161a", NULL, 0, NULL, NULL},
    {"colors.pages.border", ST_COLOR, "#26262c", NULL, 0, NULL, NULL},
    {"colors.pages.fg", ST_COLOR, "#e4e4e7", NULL, 0, NULL, NULL},
    {"colors.pages.dim", ST_COLOR, "#8b8b94", NULL, 0, NULL, NULL},
    {"colors.pages.accent", ST_COLOR, "#9d7cd8", NULL, 0, NULL, NULL},
    {"colors.hints.bg", ST_COLOR, "#000000", NULL, 0, changed_ui, NULL},
    {"colors.hints.border", ST_COLOR, "#555555", NULL, 0, changed_ui, NULL},
    {"colors.hints.fg", ST_COLOR, "#ffffff", NULL, 0, changed_ui, NULL},
    {"colors.hints.match.fg", ST_COLOR, "#ffd700", NULL, 0, changed_ui, NULL},
    {"colors.menu.bg", ST_COLOR, "#1e1e1e", NULL, 0, changed_ui, NULL},
    {"colors.menu.border", ST_COLOR, "#5a5a5a", NULL, 0, changed_ui, NULL},
    {"colors.menu.disabled", ST_COLOR, "#6e6e6e", NULL, 0, changed_ui, NULL},
    {"colors.menu.fg", ST_COLOR, "#e6e6e6", NULL, 0, changed_ui, NULL},
    {"colors.menu.selected.bg", ST_COLOR, "#3a3a3a", NULL, 0, changed_ui, NULL},
    {"colors.menu.selected.fg", ST_COLOR, "#ffffff", NULL, 0, changed_ui, NULL},
    {"colors.menu.separator", ST_COLOR, "#3a3a3a", NULL, 0, changed_ui, NULL},
    {"colors.page.bg", ST_COLOR, "#000000", NULL, 0, changed_ui, NULL},
    {"colors.panel.bg", ST_COLOR, "#000000", NULL, 0, changed_ui, NULL},
    {"colors.panel.border", ST_COLOR, "#555555", NULL, 0, changed_ui, NULL},
    {"colors.panel.fg", ST_COLOR, "#ffffff", NULL, 0, changed_ui, NULL},
    {"colors.panel.selected.bg", ST_COLOR, "#333333", NULL, 0, changed_ui, NULL},
    {"colors.panel.selected.fg", ST_COLOR, "#ffffff", NULL, 0, changed_ui, NULL},
    {"colors.progress", ST_COLOR, "#ffffff", NULL, 0, changed_ui, NULL},
    {"colors.progress.bg", ST_COLOR, "#000000", NULL, 0, changed_ui, NULL},
    {"colors.statusbar.bg", ST_COLOR, "#000000", NULL, 0, changed_ui, NULL},
    {"colors.statusbar.bg.caret", ST_COLOR, "#2a1f5c", NULL, 0, changed_ui, NULL},
    {"colors.statusbar.bg.command", ST_COLOR, "#000000", NULL, 0, changed_ui, NULL},
    {"colors.statusbar.bg.confirm", ST_COLOR, "#780000", NULL, 0, changed_ui, NULL},
    {"colors.statusbar.bg.hints", ST_COLOR, "#50006e", NULL, 0, changed_ui, NULL},
    {"colors.statusbar.bg.insert", ST_COLOR, "#005a00", NULL, 0, changed_ui, NULL},
    {"colors.statusbar.bg.passthrough", ST_COLOR, "#1f3b5c", NULL, 0, changed_ui, NULL},
    {"colors.statusbar.bg.private", ST_COLOR, "#3b1f4a", NULL, 0, changed_ui, NULL},
    {"colors.statusbar.fg", ST_COLOR, "#ffffff", NULL, 0, changed_ui, NULL},
    {"colors.statusbar.mode", ST_COLOR, "#aaaaaa", NULL, 0, changed_ui, NULL},
    {"colors.statusbar.placeholder", ST_COLOR, "#888888", NULL, 0, changed_ui, NULL},
    {"colors.tabs.bg", ST_COLOR, "#555555", NULL, 0, changed_ui, NULL},
    {"colors.tabs.fg", ST_COLOR, "#ffffff", NULL, 0, changed_ui, NULL},
    {"colors.tabs.hover.bg", ST_COLOR, "#777777", NULL, 0, changed_ui, NULL},
    {"colors.tabs.private.bg", ST_COLOR, "#4a2a5c", NULL, 0, changed_ui, NULL},
    {"colors.tabs.selected.bg", ST_COLOR, "#000000", NULL, 0, changed_ui, NULL},
    {"colors.tabs.selected.fg", ST_COLOR, "#ffffff", NULL, 0, changed_ui, NULL},
    {NULL, 0, NULL, NULL, 0, NULL, NULL}};

#undef PH
#undef RS

static GPtrArray *g_extra = NULL;
static GHashTable *g_orphans = NULL;
static int g_parsing_file = 0;
static int g_loading_saved = 0;
static int g_saved_ready = 0;
static int g_save_pending = 0;
static int g_migrate = 0;

static GHashTable *g_index = NULL;
static GHashTable *g_keywords = NULL;
static GHashTable *g_suggest = NULL;
static int g_live = 0;
static int g_loaded = 0;
static char g_error[256];

static void layered_free(gpointer data) {
  layered_t *l = data;
  if (!l) {
    return;
  }
  g_free(l->saved);
  g_free(l->session);
  g_free(l->theme);
  g_free(l);
}

static const char *layered_value(const layered_t *l) {
  if (!l) {
    return NULL;
  }
  return l->session ? l->session : l->saved ? l->saved : l->theme;
}

static char **layered_slot(layered_t *l, spider_layer_t layer) {
  return layer == SPIDER_LAYER_SESSION ? &l->session
         : layer == SPIDER_LAYER_THEME ? &l->theme
                                       : &l->saved;
}

static void layered_set(layered_t *l, spider_layer_t layer, const char *value) {
  char **slot = layered_slot(l, layer);
  g_free(*slot);
  *slot = value ? g_strdup(value) : NULL;
}

static int layered_empty(const layered_t *l) {
  return !l->saved && !l->session && !l->theme;
}

static int builtin_count(void) {
  static int n = -1;
  if (n < 0) {
    n = 0;
    while (k_table[n].name) {
      n++;
    }
  }
  return n;
}

static int setting_count(void) {
  return builtin_count() + (g_extra ? (int)g_extra->len : 0);
}

static setting_t *setting_at(int i) {
  int builtins = builtin_count();
  return i < builtins ? &k_table[i] : g_ptr_array_index(g_extra, (guint)(i - builtins));
}

static void ensure_index(void) {
  if (g_index) {
    return;
  }
  g_index = g_hash_table_new(g_str_hash, g_str_equal);
  for (int i = 0; k_table[i].name; i++) {
    g_hash_table_insert(g_index, (gpointer)k_table[i].name, &k_table[i]);
  }
  g_extra = g_ptr_array_new();
  g_orphans = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                    (GDestroyNotify)g_ptr_array_unref);
  g_keywords = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, layered_free);
  g_suggest = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, layered_free);
}

static setting_t *find(const char *name) {
  ensure_index();
  if (!name) {
    return NULL;
  }
  if (strcmp(name, "search") == 0) {
    name = "search.url";
  }
  return g_hash_table_lookup(g_index, name);
}

static int valid_setting_name(const char *name);

static setting_t *find_or_color(const char *name) {
  setting_t *s = find(name);
  if (s || !name || !g_str_has_prefix(name, "colors.") || !valid_setting_name(name)) {
    return s;
  }
  s = g_new0(setting_t, 1);
  s->name = g_strdup(name);
  s->type = ST_COLOR;
  s->def = g_strdup("");
  s->help = g_strdup("");
  s->changed = changed_ui;
  g_ptr_array_add(g_extra, s);
  g_hash_table_insert(g_index, (gpointer)s->name, s);
  return s;
}

static int parse_bool(const char *v, int *out) {
  if (!v) {
    return 0;
  }
  if (!g_ascii_strcasecmp(v, "true") || !g_ascii_strcasecmp(v, "on") ||
      !g_ascii_strcasecmp(v, "yes") || !strcmp(v, "1")) {
    *out = 1;
    return 1;
  }
  if (!g_ascii_strcasecmp(v, "false") || !g_ascii_strcasecmp(v, "off") ||
      !g_ascii_strcasecmp(v, "no") || !strcmp(v, "0")) {
    *out = 0;
    return 1;
  }
  return 0;
}

int spider_parse_color(const char *text, uint32_t *out) {
  if (!text) {
    return 0;
  }
  while (*text == ' ') {
    text++;
  }
  if (text[0] != '#') {
    return 0;
  }
  size_t n = strlen(text + 1);
  if (n != 3 && n != 6 && n != 8) {
    return 0;
  }
  for (size_t i = 1; i <= n; i++) {
    if (!isxdigit((unsigned char)text[i])) {
      return 0;
    }
  }
  unsigned long v = strtoul(text + 1, NULL, 16);
  uint32_t rgba;
  if (n == 3) {
    uint32_t r = (uint32_t)((v >> 8) & 0xf) * 17;
    uint32_t g = (uint32_t)((v >> 4) & 0xf) * 17;
    uint32_t b = (uint32_t)(v & 0xf) * 17;
    rgba = (r << 24) | (g << 16) | (b << 8) | 0xff;
  } else if (n == 6) {
    rgba = ((uint32_t)v << 8) | 0xff;
  } else {
    rgba = (uint32_t)v;
  }
  if (out) {
    *out = rgba;
  }
  return 1;
}

static char *canonical(const setting_t *s, const char *value) {
  if (!value) {
    snprintf(g_error, sizeof(g_error), "%s needs a value", s->name);
    return NULL;
  }
  switch (s->type) {
  case ST_BOOL: {
    int b = 0;
    if (!parse_bool(value, &b)) {
      snprintf(g_error, sizeof(g_error), "%s: expected true or false", s->name);
      return NULL;
    }
    return g_strdup(b ? "true" : "false");
  }
  case ST_INT:
  case ST_DOUBLE: {
    char *end = NULL;
    double d = g_ascii_strtod(value, &end);
    if (end == value || (end && *end && !isspace((unsigned char)*end))) {
      snprintf(g_error, sizeof(g_error), "%s: expected a number", s->name);
      return NULL;
    }
    if (s->choices) {
      double lo = g_ascii_strtod(s->choices, &end);
      double hi = end && *end == '|' ? g_ascii_strtod(end + 1, NULL) : lo;
      if (d < lo || d > hi) {
        snprintf(g_error, sizeof(g_error), "%s: must be between %g and %g", s->name, lo, hi);
        return NULL;
      }
    }
    if (s->type == ST_INT) {
      return g_strdup_printf("%d", (int)d);
    }
    char buf[G_ASCII_DTOSTR_BUF_SIZE];
    g_ascii_formatd(buf, sizeof(buf), "%g", d);
    return g_strdup(buf);
  }
  case ST_ENUM: {
    char **choices = g_strsplit(s->choices, "|", -1);
    char *result = NULL;
    for (int i = 0; choices[i]; i++) {
      if (strcmp(choices[i], value) == 0) {
        result = g_strdup(value);
        break;
      }
    }
    g_strfreev(choices);
    if (!result) {
      snprintf(g_error, sizeof(g_error), "%s: one of %s", s->name, s->choices);
    }
    return result;
  }
  case ST_COLOR: {
    uint32_t rgba = 0;
    if (!value[0] || strcmp(value, "none") == 0) {
      return g_strdup("");
    }
    if (!spider_parse_color(value, &rgba)) {
      snprintf(g_error, sizeof(g_error), "%s: expected #rgb, #rrggbb or #rrggbbaa", s->name);
      return NULL;
    }
    if ((rgba & 0xff) == 0xff) {
      return g_strdup_printf("#%06x", rgba >> 8);
    }
    return g_strdup_printf("#%08x", rgba);
  }
  case ST_STRING:
  default:
    return g_strdup(value);
  }
}

static const char *host_value(GHashTable *hosts, const char *host) {
  for (const char *h = host; h && *h;) {
    const char *v = layered_value(g_hash_table_lookup(hosts, h));
    if (v) {
      return v;
    }
    h = strchr(h, '.');
    if (h) {
      h++;
      if (!strchr(h, '.')) {
        break;
      }
    }
  }
  return NULL;
}

static const char *effective(const setting_t *s, const char *host) {
  if (host && host[0] && s->hosts) {
    const char *v = host_value(s->hosts, host);
    if (v) {
      return v;
    }
  }
  const char *v = layered_value(&s->base);
  return v ? v : s->def;
}

static GMutex g_ua_lock;
static GHashTable *g_ua_hosts = NULL;
static char *g_ua_default = NULL;

static void ua_snapshot(void) {
  setting_t *s = g_hash_table_lookup(g_index, "user-agent");
  GHashTable *hosts = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  if (s && s->hosts) {
    GHashTableIter iter;
    gpointer key;
    gpointer value;
    g_hash_table_iter_init(&iter, s->hosts);
    while (g_hash_table_iter_next(&iter, &key, &value)) {
      const char *v = layered_value(value);
      if (v && v[0]) {
        g_hash_table_insert(hosts, g_strdup(key), g_strdup(v));
      }
    }
  }
  const char *def = s ? effective(s, NULL) : NULL;
  g_mutex_lock(&g_ua_lock);
  if (g_ua_hosts) {
    g_hash_table_unref(g_ua_hosts);
  }
  g_ua_hosts = hosts;
  g_free(g_ua_default);
  g_ua_default = def && def[0] ? g_strdup(def) : NULL;
  g_mutex_unlock(&g_ua_lock);
}

char *spider_user_agent_for_url(const char *url) {
  char *host = NULL;
  if (url) {
    GUri *uri = g_uri_parse(url, G_URI_FLAGS_PARSE_RELAXED, NULL);
    if (uri) {
      host = g_strdup(g_uri_get_host(uri));
      g_uri_unref(uri);
    }
  }
  char *result = NULL;
  g_mutex_lock(&g_ua_lock);
  for (const char *h = host; h && *h && !result && g_ua_hosts;) {
    const char *v = g_hash_table_lookup(g_ua_hosts, h);
    if (v) {
      result = g_strdup(v);
      break;
    }
    h = strchr(h, '.');
    if (h) {
      h++;
      if (!strchr(h, '.')) {
        break;
      }
    }
  }
  if (!result && g_ua_default) {
    result = g_strdup(g_ua_default);
  }
  g_mutex_unlock(&g_ua_lock);
  g_free(host);
  return result;
}

static void notify(setting_t *s, const char *host) {
  if (strcmp(s->name, "user-agent") == 0) {
    ua_snapshot();
  }
  if (g_live && s->changed) {
    s->changed(s->name, host);
  }
  spider_lua_setting_changed(s->name, host);
}

const char *spider_settings_error(void) {
  return g_error;
}

void spider_settings_go_live(void) {
  g_live = 1;
}

int spider_setting_exists(const char *name) {
  return find(name) != NULL;
}

int spider_setting_set(const char *name, const char *host, const char *value,
                       spider_layer_t layer) {
  g_error[0] = '\0';
  setting_t *s = find_or_color(name);
  if (!s) {
    snprintf(g_error, sizeof(g_error), "unknown setting: %s", name ? name : "");
    return 0;
  }
  if (host && host[0] && !(s->flags & SPIDER_SETTING_PER_HOST)) {
    snprintf(g_error, sizeof(g_error), "%s is not a per-host setting", s->name);
    return 0;
  }
  char *canon = NULL;
  if (value) {
    canon = canonical(s, value);
    if (!canon) {
      return 0;
    }
  }
  if (host && host[0]) {
    if (!s->hosts) {
      s->hosts = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, layered_free);
    }
    layered_t *l = g_hash_table_lookup(s->hosts, host);
    if (!l) {
      if (!canon) {
        return 1;
      }
      l = g_new0(layered_t, 1);
      g_hash_table_insert(s->hosts, g_strdup(host), l);
    }
    layered_set(l, layer, canon);
    if (layered_empty(l)) {
      g_hash_table_remove(s->hosts, host);
    }
  } else {
    layered_set(&s->base, layer, canon);
  }
  g_free(canon);
  notify(s, host);
  return 1;
}

const char *spider_setting_get(const char *name, const char *host) {
  setting_t *s = find(name);
  return s ? effective(s, host) : NULL;
}

char **spider_setting_host_list(const char *name, const char *value) {
  setting_t *s = find(name);
  GPtrArray *out = g_ptr_array_new();
  if (s && s->hosts) {
    GHashTableIter iter;
    gpointer key;
    gpointer v;
    g_hash_table_iter_init(&iter, s->hosts);
    while (g_hash_table_iter_next(&iter, &key, &v)) {
      const char *cur = layered_value(v);
      if (cur && (!value || strcmp(cur, value) == 0)) {
        g_ptr_array_add(out, g_strdup(key));
      }
    }
  }
  g_ptr_array_add(out, NULL);
  return (char **)g_ptr_array_free(out, FALSE);
}

int spider_setting_bool(const char *name, const char *host) {
  const char *v = spider_setting_get(name, host);
  int b = 0;
  return v && parse_bool(v, &b) ? b : 0;
}

int spider_setting_int(const char *name, const char *host) {
  const char *v = spider_setting_get(name, host);
  return v ? atoi(v) : 0;
}

double spider_setting_double(const char *name, const char *host) {
  const char *v = spider_setting_get(name, host);
  return v ? g_ascii_strtod(v, NULL) : 0.0;
}

uint32_t spider_setting_color(const char *name) {
  uint32_t rgba = 0xff00ffff;
  spider_parse_color(spider_setting_get(name, NULL), &rgba);
  return rgba;
}

uint32_t spider_setting_color_or(const char *name, const char *fallback) {
  uint32_t rgba = 0;
  const char *v = spider_setting_get(name, NULL);
  if (v && v[0] && spider_parse_color(v, &rgba)) {
    return rgba;
  }
  return spider_setting_color(fallback);
}

int spider_setting_info(const char *name, spider_setting_info_t *out) {
  setting_t *s = find(name);
  if (!s || !out) {
    return 0;
  }
  static const char *types[] = {"bool", "int", "number", "string", "enum", "color"};
  out->name = s->name;
  out->type = types[s->type];
  out->def = s->def ? s->def : "";
  out->choices = s->choices ? s->choices : "";
  out->help = s->help ? s->help : "";
  out->flags = s->flags;
  return 1;
}

int spider_settings_matching(const char *stem, const char **out, int max) {
  ensure_index();
  if (!stem) {
    stem = "";
  }
  int n = 0;
  for (int i = 0; i < setting_count(); i++) {
    const setting_t *s = setting_at(i);
    if (!g_str_has_prefix(s->name, stem)) {
      continue;
    }
    if (out && n < max) {
      out[n] = s->name;
    }
    n++;
  }
  return n;
}

void spider_keyword_set(const char *word, const char *url, spider_layer_t layer) {
  ensure_index();
  if (!word || !word[0]) {
    return;
  }
  layered_t *l = g_hash_table_lookup(g_keywords, word);
  if (!l) {
    if (!url) {
      return;
    }
    l = g_new0(layered_t, 1);
    g_hash_table_insert(g_keywords, g_strdup(word), l);
  }
  layered_set(l, layer, url);
  if (layered_empty(l)) {
    g_hash_table_remove(g_keywords, word);
  }
}

const char *spider_config_keyword(const char *word) {
  spider_config_load();
  ensure_index();
  if (!word) {
    return NULL;
  }
  return layered_value(g_hash_table_lookup(g_keywords, word));
}

void spider_settings_clear_layer(spider_layer_t layer) {
  ensure_index();
  for (int i = 0; i < setting_count(); i++) {
    setting_t *s = setting_at(i);
    int had = *layered_slot(&s->base, layer) != NULL;
    layered_set(&s->base, layer, NULL);
    if (s->hosts) {
      GHashTableIter iter;
      gpointer key;
      gpointer value;
      g_hash_table_iter_init(&iter, s->hosts);
      while (g_hash_table_iter_next(&iter, &key, &value)) {
        layered_t *l = value;
        if (*layered_slot(l, layer) != NULL) {
          had = 1;
        }
        layered_set(l, layer, NULL);
        if (layered_empty(l)) {
          g_hash_table_iter_remove(&iter);
        }
      }
    }
    if (had) {
      notify(s, NULL);
    }
  }
  GHashTableIter iter;
  gpointer key;
  gpointer value;
  g_hash_table_iter_init(&iter, g_keywords);
  while (g_hash_table_iter_next(&iter, &key, &value)) {
    layered_t *l = value;
    layered_set(l, layer, NULL);
    if (layered_empty(l)) {
      g_hash_table_iter_remove(&iter);
    }
  }
}

static char *next_token(char **cursor) {
  char *p = *cursor;
  while (*p == ' ' || *p == '\t') {
    p++;
  }
  if (!*p) {
    *cursor = p;
    return NULL;
  }
  char *start = p;
  while (*p && *p != ' ' && *p != '\t') {
    p++;
  }
  if (*p) {
    *p++ = '\0';
  }
  while (*p == ' ' || *p == '\t') {
    p++;
  }
  *cursor = p;
  return start;
}

static int valid_setting_name(const char *name) {
  if (!name || !g_ascii_isalpha(name[0])) {
    return 0;
  }
  for (const char *p = name; *p; p++) {
    if (!g_ascii_isalnum(*p) && *p != '.' && *p != '-' && *p != '_') {
      return 0;
    }
  }
  return 1;
}

int spider_config_apply_line(const char *line, spider_layer_t layer) {
  g_error[0] = '\0';
  char *copy = g_strdup(line ? line : "");
  g_strstrip(copy);
  if (!copy[0] || copy[0] == '#') {
    g_free(copy);
    return 1;
  }
  char *rest = copy;
  char *name = next_token(&rest);
  int ok = 0;
  if (strcmp(name, "search.keyword") == 0 ||
      (strcmp(name, "search") == 0 && strchr(rest, ' '))) {
    char *word = next_token(&rest);
    if (word && rest[0]) {
      spider_keyword_set(word, rest, layer);
      ok = 1;
    } else {
      snprintf(g_error, sizeof(g_error), "search KEYWORD URL");
    }
  } else if (strcmp(name, "search.engine") == 0) {
    ok = spider_search_engine_line(rest, layer, g_error, sizeof(g_error));
  } else if (strcmp(name, "bind") == 0 || strcmp(name, "unbind") == 0) {
    ok = spider_bind_config_line(strcmp(name, "unbind") == 0, rest, layer, g_error,
                                 sizeof(g_error));
  } else if (strcmp(name, "rule") == 0) {
    ok = spider_rules_config_line(rest, layer, g_error, sizeof(g_error));
  } else if (strcmp(name, "dark") == 0) {
    int b = 1;
    parse_bool(rest, &b);
    if (strcmp(rest, "light") == 0) {
      b = 0;
    }
    ok = spider_setting_set("color-scheme", NULL, b ? "dark" : "light", layer);
  } else {
    setting_t *s = find_or_color(name);
    if (!s && g_parsing_file && rest[0] && valid_setting_name(name)) {
      GPtrArray *lines = g_hash_table_lookup(g_orphans, name);
      if (!lines) {
        lines = g_ptr_array_new_with_free_func(g_free);
        g_hash_table_insert(g_orphans, g_strdup(name), lines);
      }
      g_ptr_array_add(lines, g_strdup(rest));
      ok = 1;
    } else if (!s) {
      snprintf(g_error, sizeof(g_error), "unknown setting: %s", name);
    } else if (strcmp(rest, "\"\"") == 0 || strcmp(rest, "''") == 0) {
      ok = spider_setting_set(s->name, NULL, NULL, layer);
    } else if (!rest[0]) {
      snprintf(g_error, sizeof(g_error), "%s needs a value", s->name);
    } else if ((s->flags & SPIDER_SETTING_PER_HOST) && strchr(rest, ' ')) {
      char *host = next_token(&rest);
      int clear = strcmp(rest, "\"\"") == 0 || strcmp(rest, "''") == 0;
      ok = spider_setting_set(s->name, host, clear ? NULL : rest, layer);
    } else {
      ok = spider_setting_set(s->name, NULL, rest, layer);
    }
  }
  g_free(copy);
  return ok;
}

static char *config_path(void) {
  return g_build_filename(g_get_user_config_dir(), "spider", "config", NULL);
}

char *spider_settings_file_path(void) {
  char *dir = g_build_filename(g_get_user_config_dir(), "spider", NULL);
  g_mkdir_with_parents(dir, 0700);
  char *path = g_build_filename(dir, "settings.lua", NULL);
  g_free(dir);
  return path;
}

static void lua_str(GString *out, const char *text) {
  g_string_append_c(out, '"');
  for (const unsigned char *p = (const unsigned char *)(text ? text : ""); *p; p++) {
    if (*p == '"' || *p == '\\') {
      g_string_append_c(out, '\\');
      g_string_append_c(out, (char)*p);
    } else if (*p == '\n') {
      g_string_append(out, "\\n");
    } else if (*p < 32 || *p == 127) {
      g_string_append_printf(out, "\\%03u", *p);
    } else {
      g_string_append_c(out, (char)*p);
    }
  }
  g_string_append_c(out, '"');
}

static void lua_value(GString *out, const setting_t *s, const char *value) {
  int raw = 0;
  if (s->type == ST_BOOL) {
    raw = strcmp(value, "true") == 0 || strcmp(value, "false") == 0;
  } else if (s->type == ST_INT || s->type == ST_DOUBLE) {
    char *end = NULL;
    g_ascii_strtod(value, &end);
    raw = value[0] && end && !*end;
  }
  if (raw) {
    g_string_append(out, value);
  } else {
    lua_str(out, value);
  }
}

static int compare_strings(gconstpointer a, gconstpointer b) {
  return strcmp(*(char *const *)a, *(char *const *)b);
}

static void append_hosts(GString *text, const setting_t *s, int saved_only) {
  if (!s->hosts) {
    return;
  }
  GPtrArray *keys = g_ptr_array_new();
  GHashTableIter iter;
  gpointer key;
  gpointer value;
  g_hash_table_iter_init(&iter, s->hosts);
  while (g_hash_table_iter_next(&iter, &key, &value)) {
    g_ptr_array_add(keys, key);
  }
  g_ptr_array_sort(keys, compare_strings);
  for (guint i = 0; i < keys->len; i++) {
    const char *host = g_ptr_array_index(keys, i);
    layered_t *l = g_hash_table_lookup(s->hosts, host);
    const char *v = saved_only ? l->saved : layered_value(l);
    if (v) {
      g_string_append_printf(text, "%s %s %s\n", s->name, host, v);
    }
  }
  g_ptr_array_free(keys, TRUE);
}

static void append_keywords(GString *text, int saved_only) {
  GPtrArray *keys = g_ptr_array_new();
  GHashTableIter iter;
  gpointer key;
  gpointer value;
  g_hash_table_iter_init(&iter, g_keywords);
  while (g_hash_table_iter_next(&iter, &key, &value)) {
    g_ptr_array_add(keys, key);
  }
  g_ptr_array_sort(keys, compare_strings);
  for (guint i = 0; i < keys->len; i++) {
    const char *word = g_ptr_array_index(keys, i);
    layered_t *l = g_hash_table_lookup(g_keywords, word);
    const char *v = saved_only ? l->saved : layered_value(l);
    layered_t *sl = g_hash_table_lookup(g_suggest, word);
    const char *sv = sl ? (saved_only ? sl->saved : layered_value(sl)) : NULL;
    if (v && sv) {
      g_string_append_printf(text, "search.engine %s %s %s\n", word, v, sv);
    } else if (v) {
      g_string_append_printf(text, "search.keyword %s %s\n", word, v);
    }
  }
  g_ptr_array_free(keys, TRUE);
}

static void layered_table_set(GHashTable *table, const char *key, const char *value,
                              spider_layer_t layer) {
  layered_t *l = g_hash_table_lookup(table, key);
  if (!l) {
    if (!value) {
      return;
    }
    l = g_new0(layered_t, 1);
    g_hash_table_insert(table, g_strdup(key), l);
  }
  layered_set(l, layer, value);
  if (layered_empty(l)) {
    g_hash_table_remove(table, key);
  }
}

void spider_search_engine_set(const char *name, const char *url, const char *suggest,
                              spider_layer_t layer) {
  ensure_index();
  if (!name || !name[0]) {
    return;
  }
  spider_keyword_set(name, url, layer);
  layered_table_set(g_suggest, name, suggest && suggest[0] ? suggest : NULL, layer);
}

int spider_search_engine_line(const char *rest, spider_layer_t layer, char *err, size_t errlen) {
  char **parts = g_strsplit_set(rest ? rest : "", " \t", -1);
  GPtrArray *words = g_ptr_array_new();
  for (int i = 0; parts[i]; i++) {
    if (parts[i][0]) {
      g_ptr_array_add(words, parts[i]);
    }
  }
  int ok = words->len == 2 || words->len == 3;
  if (ok) {
    spider_search_engine_set(g_ptr_array_index(words, 0), g_ptr_array_index(words, 1),
                             words->len == 3 ? g_ptr_array_index(words, 2) : NULL, layer);
  } else {
    snprintf(err, errlen, "search.engine NAME URL [SUGGEST_URL]");
  }
  g_ptr_array_free(words, TRUE);
  g_strfreev(parts);
  return ok;
}

const char *spider_search_suggest_url(const char *name) {
  ensure_index();
  return name ? layered_value(g_hash_table_lookup(g_suggest, name)) : NULL;
}

void spider_search_engines_dump(GString *out) {
  (void)out;
}

void spider_search_engines_clear_layer(spider_layer_t layer) {
  ensure_index();
  GHashTableIter iter;
  gpointer key;
  gpointer value;
  g_hash_table_iter_init(&iter, g_suggest);
  while (g_hash_table_iter_next(&iter, &key, &value)) {
    layered_t *l = value;
    layered_set(l, layer, NULL);
    if (layered_empty(l)) {
      g_hash_table_iter_remove(&iter);
    }
  }
}

GPtrArray *spider_search_engine_names(void) {
  ensure_index();
  GPtrArray *names = g_ptr_array_new();
  GHashTableIter iter;
  gpointer key;
  gpointer value;
  g_hash_table_iter_init(&iter, g_keywords);
  while (g_hash_table_iter_next(&iter, &key, &value)) {
    g_ptr_array_add(names, key);
  }
  g_ptr_array_sort(names, compare_strings);
  return names;
}

char *spider_settings_dump(int saved_only) {
  ensure_index();
  GString *text = g_string_new("");
  for (int i = 0; i < setting_count(); i++) {
    const setting_t *s = setting_at(i);
    const char *v = saved_only ? s->base.saved : effective(s, NULL);
    if (v) {
      g_string_append_printf(text, "%s %s\n", s->name, v);
    }
    append_hosts(text, s, saved_only);
  }
  append_keywords(text, saved_only);
  if (saved_only) {
    spider_search_engines_dump(text);
    spider_bind_config_dump(text);
    spider_rules_config_dump(text);
  }
  if (saved_only && g_orphans && g_hash_table_size(g_orphans)) {
    GPtrArray *names = g_ptr_array_new();
    GHashTableIter iter;
    gpointer key;
    gpointer value;
    g_hash_table_iter_init(&iter, g_orphans);
    while (g_hash_table_iter_next(&iter, &key, &value)) {
      g_ptr_array_add(names, key);
    }
    g_ptr_array_sort(names, compare_strings);
    for (guint i = 0; i < names->len; i++) {
      GPtrArray *lines = g_hash_table_lookup(g_orphans, g_ptr_array_index(names, i));
      for (guint j = 0; j < lines->len; j++) {
        g_string_append_printf(text, "%s %s\n", (char *)g_ptr_array_index(names, i),
                               (char *)g_ptr_array_index(lines, j));
      }
    }
    g_ptr_array_free(names, TRUE);
  }
  return g_string_free(text, FALSE);
}

static char *settings_lua_text(void) {
  ensure_index();
  GString *out = g_string_new(
      "-- spider's saved settings. spider writes this file: :set, the settings page (:settings),\n"
      "-- :bind -s and your answers to its questions (like always blocking a site's redirects)\n"
      "-- all end up here. Your own Lua belongs in init.lua, which runs after this file.\n"
      "-- To edit this file by hand, close spider first or run :config-source afterwards,\n"
      "-- because spider rewrites it whenever a setting changes.\n\n");
  for (int i = 0; i < setting_count(); i++) {
    const setting_t *s = setting_at(i);
    if (s->base.saved) {
      g_string_append(out, "spider.set(");
      lua_str(out, s->name);
      g_string_append(out, ", ");
      lua_value(out, s, s->base.saved);
      g_string_append(out, ")\n");
    }
    if (!s->hosts) {
      continue;
    }
    GPtrArray *hosts = g_ptr_array_new();
    GHashTableIter iter;
    gpointer key;
    gpointer value;
    g_hash_table_iter_init(&iter, s->hosts);
    while (g_hash_table_iter_next(&iter, &key, &value)) {
      if (((layered_t *)value)->saved) {
        g_ptr_array_add(hosts, key);
      }
    }
    g_ptr_array_sort(hosts, compare_strings);
    for (guint k = 0; k < hosts->len; k++) {
      const char *host = g_ptr_array_index(hosts, k);
      layered_t *l = g_hash_table_lookup(s->hosts, host);
      g_string_append(out, "spider.set(");
      lua_str(out, s->name);
      g_string_append(out, ", ");
      lua_value(out, s, l->saved);
      g_string_append(out, ", { host = ");
      lua_str(out, host);
      g_string_append(out, " })\n");
    }
    g_ptr_array_free(hosts, TRUE);
  }
  char *dump = spider_settings_dump(1);
  char **lines = g_strsplit(dump, "\n", -1);
  g_free(dump);
  int first = 1;
  for (int i = 0; lines[i]; i++) {
    if (!lines[i][0]) {
      continue;
    }
    char name[256];
    snprintf(name, sizeof(name), "%s", lines[i]);
    char *space = strchr(name, ' ');
    if (space) {
      *space = '\0';
    }
    if (find(name)) {
      continue;
    }
    if (first) {
      g_string_append(out, "\n");
      first = 0;
    }
    g_string_append(out, "spider.config_line(");
    lua_str(out, lines[i]);
    g_string_append(out, ")\n");
  }
  g_strfreev(lines);
  return g_string_free(out, FALSE);
}

void spider_config_save(void) {
  if (g_loading_saved) {
    return;
  }
  if (!g_saved_ready) {
    g_save_pending = 1;
    return;
  }
  g_save_pending = 0;
  char *text = settings_lua_text();
  char *path = spider_settings_file_path();
  GError *error = NULL;
  if (!g_file_set_contents(path, text, -1, &error)) {
    spider_message(SPIDER_MSG_ERROR, "cannot save settings to %s: %s", path,
                   error ? error->message : "?");
    g_clear_error(&error);
  }
  g_free(path);
  g_free(text);
}

int spider_settings_loading(void) {
  return g_loading_saved;
}

void spider_settings_begin_load(void) {
  spider_config_load();
  g_loading_saved = 1;
}

int spider_config_apply_saved_line(const char *line) {
  int parsing = g_parsing_file;
  g_parsing_file = 1;
  int ok = spider_config_apply_line(line, SPIDER_LAYER_SAVED);
  g_parsing_file = parsing;
  if (!ok) {
    spider_message(SPIDER_MSG_WARNING, "settings.lua: %s", g_error[0] ? g_error : line);
  }
  return ok;
}

void spider_settings_end_load(int ok) {
  g_loading_saved = 0;
  if (!ok) {
    return;
  }
  g_saved_ready = 1;
  if (g_migrate) {
    g_migrate = 0;
    spider_config_save();
    char *old = config_path();
    char *backup = g_strdup_printf("%s.old", old);
    if (g_rename(old, backup) == 0) {
      spider_message(SPIDER_MSG_INFO,
                     "moved your settings from config into settings.lua (the old file is kept "
                     "as config.old)");
    }
    g_free(backup);
    g_free(old);
  } else if (g_save_pending) {
    spider_config_save();
  }
}

void spider_config_parse_text(const char *text) {
  ensure_index();
  g_loaded = 1;
  if (!text) {
    return;
  }
  char **lines = g_strsplit(text, "\n", -1);
  g_parsing_file = 1;
  for (int i = 0; lines[i]; i++) {
    if (!spider_config_apply_line(lines[i], SPIDER_LAYER_SAVED) && g_error[0]) {
      spider_message(SPIDER_MSG_WARNING, "config line %d: %s", i + 1, g_error);
    }
  }
  g_parsing_file = 0;
  g_strfreev(lines);
}

void spider_config_load(void) {
  if (g_loaded) {
    return;
  }
  g_loaded = 1;
  ensure_index();
  char *path = config_path();
  char *text = NULL;
  if (g_file_get_contents(path, &text, NULL, NULL)) {
    spider_config_parse_text(text);
    g_free(text);
    g_migrate = 1;
  }
  g_free(path);
}

void spider_config_reload(void) {
  g_saved_ready = 0;
  spider_settings_clear_layer(SPIDER_LAYER_SAVED);
  spider_bind_clear_layer(SPIDER_LAYER_SAVED);
  spider_rules_clear_layer(SPIDER_LAYER_SAVED);
  spider_search_engines_clear_layer(SPIDER_LAYER_SAVED);
  if (g_orphans) {
    g_hash_table_remove_all(g_orphans);
  }
  g_loaded = 0;
  spider_config_load();
}

void spider_config_reset_for_test(void) {
  int live = g_live;
  g_live = 0;
  spider_settings_clear_layer(SPIDER_LAYER_SAVED);
  spider_settings_clear_layer(SPIDER_LAYER_SESSION);
  spider_rules_clear_layer(SPIDER_LAYER_SAVED);
  spider_rules_clear_layer(SPIDER_LAYER_SESSION);
  spider_search_engines_clear_layer(SPIDER_LAYER_SAVED);
  spider_search_engines_clear_layer(SPIDER_LAYER_SESSION);
  if (g_orphans) {
    g_hash_table_remove_all(g_orphans);
  }
  g_live = live;
  g_loaded = 1;
  spider_bind_reset_for_test();
}

void spider_config_command(const char *arg) {
  spider_config_load();
  while (arg && *arg == ' ') {
    arg++;
  }
  if (!arg || !arg[0]) {
    char *text = spider_settings_dump(0);
    spider_ui_set_mode(SPIDER_MODE_HELP);
    spider_ui_set_panel(text);
    g_free(text);
    return;
  }
  if (!strchr(arg, ' ')) {
    const char *name = strcmp(arg, "dark") == 0 ? "color-scheme" : arg;
    const char *v = spider_setting_get(name, NULL);
    if (!v) {
      spider_ui_flash("unknown setting");
      return;
    }
    char msg[1200];
    snprintf(msg, sizeof(msg), "%s %s", name, v[0] ? v : "(unset)");
    spider_ui_flash(msg);
    return;
  }
  if (!spider_config_apply_line(arg, SPIDER_LAYER_SAVED)) {
    spider_ui_flash(g_error[0] ? g_error : "bad value");
    return;
  }
  spider_config_save();
  char name[128];
  snprintf(name, sizeof(name), "%s", arg);
  char *space = strchr(name, ' ');
  if (space) {
    *space = '\0';
  }
  setting_t *s = find(name);
  spider_ui_flash(s && (s->flags & SPIDER_SETTING_RESTART) ? "set (applies after restart)"
                                                           : "set");
}

int spider_config_restore(void) {
  spider_config_load();
  return spider_setting_bool("session.restore", NULL);
}

int spider_config_scroll(void) {
  spider_config_load();
  int step = spider_setting_int("scroll.step", NULL);
  return step > 0 ? step : 70;
}

const char *spider_default_search_pattern(void) {
  spider_config_load();
  const char *name = spider_setting_get("search.default", NULL);
  const char *url = name && name[0] ? spider_config_keyword(name) : NULL;
  return url && url[0] ? url : spider_setting_get("search.url", NULL);
}

const char *spider_config_search(void) {
  spider_config_load();
  return spider_setting_get("search.url", NULL);
}

const char *spider_config_home(void) {
  spider_config_load();
  const char *home = spider_setting_get("home", NULL);
  return home && home[0] ? home : spider_home_url();
}

const char *spider_config_editor(void) {
  spider_config_load();
  const char *editor = spider_setting_get("editor", NULL);
  if (editor && editor[0]) {
    return editor;
  }
  const char *env = getenv("EDITOR");
#ifdef _WIN32
  return env && env[0] ? env : "notepad.exe";
#else
  return env && env[0] ? env : "vi";
#endif
}

const char *spider_config_cookies(void) {
  spider_config_load();
  return spider_setting_get("cookies", NULL);
}

const char *spider_config_color_scheme(void) {
  spider_config_load();
  return spider_setting_get("color-scheme", NULL);
}

int spider_config_javascript(const char *host) {
  spider_config_load();
  return spider_setting_bool("javascript", host);
}

int spider_config_images(const char *host) {
  spider_config_load();
  return spider_setting_bool("images", host);
}

double spider_config_zoom_for_host(const char *host) {
  spider_config_load();
  double zoom = spider_setting_double("zoom", host);
  return zoom >= 0.25 ? zoom : 1.0;
}

int spider_config_adblock(void) {
  spider_config_load();
  return spider_setting_bool("adblock", NULL);
}

void spider_config_set_adblock(int on) {
  spider_config_load();
  spider_setting_set("adblock", NULL, on ? "true" : "false", SPIDER_LAYER_SAVED);
  spider_config_save();
}

static int type_from_name(const char *name, st_type_t *out) {
  static const struct {
    const char *name;
    st_type_t type;
  } types[] = {{"bool", ST_BOOL},     {"boolean", ST_BOOL}, {"int", ST_INT},
               {"integer", ST_INT},   {"number", ST_DOUBLE}, {"string", ST_STRING},
               {"enum", ST_ENUM},     {"color", ST_COLOR}};
  for (size_t i = 0; i < G_N_ELEMENTS(types); i++) {
    if (strcmp(types[i].name, name) == 0) {
      *out = types[i].type;
      return 1;
    }
  }
  return 0;
}

static void free_extra(setting_t *s) {
  g_free((char *)s->name);
  g_free((char *)s->def);
  g_free((char *)s->choices);
  g_free((char *)s->help);
  layered_set(&s->base, SPIDER_LAYER_SAVED, NULL);
  layered_set(&s->base, SPIDER_LAYER_SESSION, NULL);
  layered_set(&s->base, SPIDER_LAYER_THEME, NULL);
  if (s->hosts) {
    g_hash_table_destroy(s->hosts);
  }
  g_free(s);
}

int spider_setting_define(const char *name, const char *type, const char *def,
                          const char *choices, int flags, const char *help) {
  ensure_index();
  g_error[0] = '\0';
  st_type_t t;
  if (!valid_setting_name(name) || !strchr(name, '.')) {
    snprintf(g_error, sizeof(g_error),
             "setting names need a dotted prefix, e.g. plugins.NAME.KEY: %s", name ? name : "");
    return 0;
  }
  if (!type || !type_from_name(type, &t)) {
    snprintf(g_error, sizeof(g_error), "%s: unknown type %s", name, type ? type : "(none)");
    return 0;
  }
  if (t == ST_ENUM && (!choices || !choices[0])) {
    snprintf(g_error, sizeof(g_error), "%s: enum settings need choices", name);
    return 0;
  }
  setting_t *existing = g_hash_table_lookup(g_index, name);
  if (existing && !(existing->flags & SPIDER_SETTING_USER)) {
    snprintf(g_error, sizeof(g_error), "%s is a built-in setting", name);
    return 0;
  }
  setting_t probe = {0};
  probe.name = name;
  probe.type = t;
  probe.choices = choices;
  const char *fallback = t == ST_BOOL                     ? "false"
                         : (t == ST_INT || t == ST_DOUBLE) ? "0"
                         : t == ST_COLOR                   ? "#000000"
                                                           : "";
  char *canon_def = NULL;
  if (t == ST_ENUM && !def) {
    char **parts = g_strsplit(choices, "|", 2);
    canon_def = g_strdup(parts[0]);
    g_strfreev(parts);
  } else {
    canon_def = canonical(&probe, def ? def : fallback);
  }
  if (!canon_def) {
    return 0;
  }
  setting_t *s = existing;
  if (!s) {
    s = g_new0(setting_t, 1);
    s->name = g_strdup(name);
    g_ptr_array_add(g_extra, s);
    g_hash_table_insert(g_index, (gpointer)s->name, s);
  } else {
    g_free((char *)s->def);
    g_free((char *)s->choices);
    g_free((char *)s->help);
  }
  s->type = t;
  s->def = canon_def;
  s->choices = choices ? g_strdup(choices) : NULL;
  s->help = g_strdup(help ? help : "");
  s->flags = (flags & SPIDER_SETTING_PER_HOST) | SPIDER_SETTING_USER;
  s->changed = NULL;
  gpointer orphan_key = NULL;
  gpointer orphan_lines = NULL;
  if (g_hash_table_steal_extended(g_orphans, name, &orphan_key, &orphan_lines)) {
    GPtrArray *lines = orphan_lines;
    g_free(orphan_key);
    for (guint i = 0; i < lines->len; i++) {
      char *line = g_strdup_printf("%s %s", name, (char *)g_ptr_array_index(lines, i));
      if (!spider_config_apply_line(line, SPIDER_LAYER_SAVED)) {
        spider_message(SPIDER_MSG_WARNING, "config: %s", g_error);
      }
      g_free(line);
    }
    g_ptr_array_unref(lines);
  }
  return 1;
}

void spider_settings_undefine_user(void) {
  ensure_index();
  for (guint i = 0; i < g_extra->len; i++) {
    setting_t *s = g_ptr_array_index(g_extra, i);
    g_hash_table_remove(g_index, s->name);
    free_extra(s);
  }
  g_ptr_array_set_size(g_extra, 0);
}

void spider_setting_undefine(const char *name) {
  ensure_index();
  setting_t *s = name ? g_hash_table_lookup(g_index, name) : NULL;
  if (!s || !(s->flags & SPIDER_SETTING_USER)) {
    return;
  }
  g_hash_table_remove(g_index, s->name);
  g_ptr_array_remove(g_extra, s);
  free_extra(s);
}

static void changed_adblock(const char *name, const char *host) {
  (void)name, (void)host;
  spider_adblock_set_enabled(spider_setting_bool("adblock", NULL));
}

static void changed_cookies(const char *name, const char *host) {
  (void)name, (void)host;
  spider_apply_cookies();
}

static void changed_color_scheme(const char *name, const char *host) {
  (void)name, (void)host;
  spider_apply_color_scheme();
}

static void changed_site(const char *name, const char *host) {
  (void)name, (void)host;
  spider_apply_site(spider_tab_active());
}

static void changed_ui(const char *name, const char *host) {
  (void)host;
  spider_ui_theme_changed(name);
}

static void changed_restart(const char *name, const char *host) {
  (void)name, (void)host;
}

static void changed_adblock_allow(const char *name, const char *host) {
  (void)name, (void)host;
  spider_adblock_allow_changed();
}

static void changed_adblock_lists(const char *name, const char *host) {
  (void)name, (void)host;
  spider_adblock_lists_changed();
}

static void changed_spellcheck(const char *name, const char *host) {
  (void)name, (void)host;
  spider_apply_spellcheck();
}

static void changed_theme(const char *name, const char *host) {
  (void)name, (void)host;
  spider_themes_apply();
}
