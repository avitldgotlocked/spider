#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <sys/stat.h>

#include "include/capi/cef_process_message_capi.h"
#include "include/capi/cef_render_process_handler_capi.h"
#include "include/capi/cef_values_capi.h"
#include "include/capi/cef_request_capi.h"
#include "include/capi/cef_request_handler_capi.h"
#include "include/capi/cef_resource_request_handler_capi.h"
#include "include/capi/cef_urlrequest_capi.h"

#define KIND_HOST 0
#define KIND_SUB 1
#define KIND_PREFIX 2
#define KIND_EXACT 3

#define TY_SCRIPT 1
#define TY_IMAGE 2
#define TY_XHR 4
#define TY_CSS 8
#define TY_FRAME 16
#define TY_DOC 32
#define TY_POPUP 64
#define RT_SPIDER_POPUP (-100)

#define MAX_TEXT_RULES 30000
#define MAX_OVERFLOW 400

typedef struct {
  char *text;
  char *domains;
  uint8_t kind;
  uint8_t exception;
  uint8_t third;
  uint8_t types;
  uint8_t neg;
} rule;

typedef struct {
  GHashTable *hosts;
  GHashTable *tokens;
  GPtrArray *overflow;
  int host_count;
  int text_count;
} engine;

typedef struct {
  char *file;
  char *url;
  char *local;
} list_entry_t;

static GPtrArray *g_lists = NULL;
static GMutex g_lists_lock;

static void list_entry_free(gpointer data) {
  list_entry_t *l = data;
  g_free(l->file);
  g_free(l->url);
  g_free(l->local);
  g_free(l);
}

static GPtrArray *lists_copy(void) {
  GPtrArray *copy = g_ptr_array_new_with_free_func(list_entry_free);
  g_mutex_lock(&g_lists_lock);
  for (guint i = 0; g_lists && i < g_lists->len; i++) {
    list_entry_t *src = g_ptr_array_index(g_lists, i);
    list_entry_t *l = g_new0(list_entry_t, 1);
    l->file = g_strdup(src->file);
    l->url = g_strdup(src->url);
    l->local = g_strdup(src->local);
    g_ptr_array_add(copy, l);
  }
  g_mutex_unlock(&g_lists_lock);
  return copy;
}

static char *sanitize_list_name(const char *text) {
  GString *out = g_string_new("");
  for (const char *p = text; *p && out->len < 80; p++) {
    char c = *p;
    g_string_append_c(out, g_ascii_isalnum(c) || c == '-' || c == '_' || c == '.' ? c : '-');
  }
  return g_string_free(out, FALSE);
}

GPtrArray *spider_adblock_parse_lists(const char *spec) {
  GPtrArray *lists = g_ptr_array_new_with_free_func(list_entry_free);
  char **parts = g_strsplit(spec ? spec : "", ",", -1);
  for (int i = 0; parts[i]; i++) {
    char *item = g_strstrip(parts[i]);
    if (!item[0]) {
      continue;
    }
    char *name = NULL;
    char *where = item;
    char *eq = strchr(item, '=');
    char *scheme = strstr(item, "://");
    if (eq && (!scheme || eq < scheme)) {
      *eq = '\0';
      name = g_strstrip(item);
      where = g_strstrip(eq + 1);
    }
    list_entry_t *l = g_new0(list_entry_t, 1);
    if (g_str_has_prefix(where, "file://")) {
      l->local = g_filename_from_uri(where, NULL, NULL);
    } else if (where[0] == '/' || where[0] == '~') {
      l->local = where[0] == '~' ? g_build_filename(g_get_home_dir(), where + 1, NULL)
                                 : g_strdup(where);
    } else {
      l->url = g_strdup(where);
    }
    char *base = NULL;
    if (name && name[0]) {
      base = sanitize_list_name(name);
    } else {
      const char *from = l->url ? strstr(l->url, "://") : NULL;
      from = from ? from + 3 : (l->local ? l->local : where);
      base = sanitize_list_name(from);
    }
    l->file = g_strdup_printf("%s%s", base, g_str_has_suffix(base, ".txt") ? "" : ".txt");
    g_free(base);
    if (!l->url && !l->local) {
      list_entry_free(l);
      continue;
    }
    g_ptr_array_add(lists, l);
  }
  g_strfreev(parts);
  return lists;
}

static void load_lists_setting(void) {
  GPtrArray *next = spider_adblock_parse_lists(spider_setting_get("adblock.lists", NULL));
  g_mutex_lock(&g_lists_lock);
  GPtrArray *old = g_lists;
  g_lists = next;
  g_mutex_unlock(&g_lists_lock);
  if (old) {
    g_ptr_array_free(old, TRUE);
  }
}

static GHashTable *g_allow = NULL;
static GMutex g_allow_lock;

static int allowed_host(const char *host) {
  int hit = 0;
  g_mutex_lock(&g_allow_lock);
  for (const char *h = host; g_allow && h && *h;) {
    if (g_hash_table_contains(g_allow, h)) {
      hit = 1;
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
  g_mutex_unlock(&g_allow_lock);
  return hit;
}

static GMutex g_lock;
static engine *g_engine = NULL;
static atomic_int g_enabled = 1;
static int g_fetching = 0;
static int g_force = 0;
static int g_restart = 0;
static int g_downloaded = 0;
static int g_attempted = 0;
static int g_want_flash = 0;
static int g_started = 0;

static const char *k_lock_keys =
    "try {\n"
    "  if (navigator.keyboard) {\n"
    "    navigator.keyboard.lock = function() { return Promise.resolve(); };\n"
    "    navigator.keyboard.unlock = function() {};\n"
    "  }\n"
    "} catch (e) {}\n";

static const char *k_youtube =
    "if (!window.__spiderAds) {\n"
    "  window.__spiderAds = 1;\n"
    "  function scrub(o, depth) {\n"
    "    if (!o || typeof o !== 'object' || depth > 6) return o;\n"
    "    try {\n"
    "      delete o.adPlacements; delete o.playerAds; delete o.adSlots;\n"
    "      if (Array.isArray(o)) {\n"
    "        for (var i = 0; i < o.length; i++) scrub(o[i], depth + 1);\n"
    "      } else {\n"
    "        for (var k in o) if (Object.prototype.hasOwnProperty.call(o, k)) scrub(o[k], depth + 1);\n"
    "      }\n"
    "    } catch (e) {}\n"
    "    return o;\n"
    "  }\n"
    "  function trap(name) {\n"
    "    var held = scrub(window[name], 0);\n"
    "    try {\n"
    "      Object.defineProperty(window, name, {configurable: true, enumerable: true,\n"
    "        get: function() { return held; },\n"
    "        set: function(v) { held = scrub(v, 0); }});\n"
    "    } catch (e) {}\n"
    "  }\n"
    "  trap('ytInitialPlayerResponse');\n"
    "  trap('playerResponse');\n"
    "  var parse = JSON.parse;\n"
    "  JSON.parse = function(s) {\n"
    "    var v = parse.apply(this, arguments);\n"
    "    if (typeof s === 'string' && (s.indexOf('adPlacements') >= 0 || s.indexOf('playerAds') >= 0 || s.indexOf('adSlots') >= 0)) scrub(v, 0);\n"
    "    return v;\n"
    "  };\n"
    "  if (window.fetch) {\n"
    "    var fetch0 = window.fetch;\n"
    "    window.fetch = function() {\n"
    "      var input = arguments[0];\n"
    "      var url = (input && input.url) ? String(input.url) : String(input || '');\n"
    "      return fetch0.apply(this, arguments).then(function(r) {\n"
    "        if (url.indexOf('youtubei/v1/player') < 0 && url.indexOf('/get_video_info') < 0) return r;\n"
    "        return r.text().then(function(t) {\n"
    "          try { t = JSON.stringify(scrub(JSON.parse(t), 0)); } catch (e) {}\n"
    "          return new Response(t, {status: r.status, statusText: r.statusText, headers: r.headers});\n"
    "        });\n"
    "      });\n"
    "    };\n"
    "  }\n"
    "  function sweep() {\n"
    "    var ads = document.querySelectorAll('.ytp-ad-module');\n"
    "    for (var i = 0; i < ads.length; i++) ads[i].remove();\n"
    "    var skip = document.querySelector('.ytp-ad-skip-button, .ytp-ad-skip-button-modern, .ytp-skip-ad-button');\n"
    "    if (skip) skip.click();\n"
    "  }\n"
    "  setInterval(sweep, 500);\n"
    "  document.addEventListener('visibilitychange', sweep);\n"
    "}\n";

static void init_base(cef_base_ref_counted_t *base, size_t size,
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

static char *adblock_file(const char *name) {
  char *dir = g_build_filename(g_get_user_data_dir(), "spider", "state", "adblock", NULL);
  g_mkdir_with_parents(dir, 0700);
  char *path = g_build_filename(dir, name, NULL);
  g_free(dir);
  return path;
}

static void free_rule(void *item) {
  rule *r = item;
  g_free(r->text);
  g_free(r->domains);
  g_free(r);
}

static void free_array(void *item) {
  g_ptr_array_free(item, TRUE);
}

static engine *engine_new(void) {
  engine *e = g_new0(engine, 1);
  e->hosts = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, free_array);
  e->tokens = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, free_array);
  e->overflow = g_ptr_array_new_with_free_func(free_rule);
  return e;
}

static void engine_free(engine *e) {
  if (!e) {
    return;
  }
  g_hash_table_destroy(e->hosts);
  g_hash_table_destroy(e->tokens);
  g_ptr_array_free(e->overflow, TRUE);
  g_free(e);
}

static void publish(engine *next) {
  g_mutex_lock(&g_lock);
  engine *old = g_engine;
  g_engine = next;
  g_mutex_unlock(&g_lock);
  engine_free(old);
}

static int is_sep(unsigned char c) {
  if (c >= 'a' && c <= 'z') {
    return 0;
  }
  if (c >= '0' && c <= '9') {
    return 0;
  }
  return c != '_' && c != '-' && c != '.' && c != '%';
}

static int wild_prefix(const char *text, const char *pat, int depth) {
  if (depth > 8) {
    return 0;
  }
  while (*pat) {
    if (*pat == '*') {
      while (*pat == '*') {
        pat++;
      }
      if (!*pat) {
        return 1;
      }
      for (const char *t = text;; t++) {
        if (wild_prefix(t, pat, depth + 1)) {
          return 1;
        }
        if (!*t) {
          break;
        }
      }
      return 0;
    }
    if (*pat == '^') {
      if (*text && !is_sep((unsigned char)*text)) {
        return 0;
      }
      if (*text) {
        text++;
      }
      pat++;
      continue;
    }
    if (!*text || *text != *pat) {
      return 0;
    }
    text++;
    pat++;
  }
  return 1;
}

static int wild_any(const char *text, const char *pat) {
  if (!pat || !pat[0]) {
    return 0;
  }
  if (!strchr(pat, '*') && !strchr(pat, '^')) {
    return strstr(text, pat) != NULL;
  }
  for (const char *t = text; *t; t++) {
    if (wild_prefix(t, pat, 0)) {
      return 1;
    }
  }
  return 0;
}

static int host_suffix(const char *host, const char *suffix) {
  size_t host_len = strlen(host);
  size_t suffix_len = strlen(suffix);
  if (suffix_len == 0 || host_len < suffix_len) {
    return 0;
  }
  if (memcmp(host + host_len - suffix_len, suffix, suffix_len) != 0) {
    return 0;
  }
  return host_len == suffix_len || host[host_len - suffix_len - 1] == '.';
}

static int host_suffix_n(const char *host, const char *suffix, size_t suffix_len) {
  size_t host_len = strlen(host);
  if (suffix_len == 0 || host_len < suffix_len) {
    return 0;
  }
  if (memcmp(host + host_len - suffix_len, suffix, suffix_len) != 0) {
    return 0;
  }
  return host_len == suffix_len || host[host_len - suffix_len - 1] == '.';
}

static void host_of(const char *url, char *host, size_t host_len, const char **after) {
  host[0] = '\0';
  const char *p = strstr(url, "://");
  p = p ? p + 3 : url;
  const char *end = p;
  while (*end && *end != '/' && *end != '?' && *end != '#') {
    end++;
  }
  const char *at = NULL;
  for (const char *c = p; c < end; c++) {
    if (*c == '@') {
      at = c;
    }
  }
  if (at) {
    p = at + 1;
  }
  size_t n = 0;
  while (p[n] && p[n] != '/' && p[n] != '?' && p[n] != '#' && p[n] != ':') {
    n++;
  }
  if (n == 0 || n >= host_len) {
    if (after) {
      *after = p + n;
    }
    return;
  }
  memcpy(host, p, n);
  host[n] = '\0';
  if (after) {
    *after = p + n;
  }
}

static void lower_inplace(char *text) {
  for (char *p = text; *p; p++) {
    if (*p >= 'A' && *p <= 'Z') {
      *p = (char)(*p + 32);
    }
  }
}

static int party_ok(const rule *r, int third) {
  if (r->third == 0) {
    return 1;
  }
  if (r->third == 1) {
    return third;
  }
  return !third;
}

static int type_bit(int rtype) {
  switch (rtype) {
    case RT_SCRIPT:
      return TY_SCRIPT;
    case RT_IMAGE:
      return TY_IMAGE;
    case RT_XHR:
    case RT_PING:
      return TY_XHR;
    case RT_STYLESHEET:
      return TY_CSS;
    case RT_SUB_FRAME:
    case RT_NAVIGATION_PRELOAD_SUB_FRAME:
      return TY_FRAME;
    case RT_MAIN_FRAME:
    case RT_NAVIGATION_PRELOAD_MAIN_FRAME:
      return TY_DOC;
    case RT_SPIDER_POPUP:
      return TY_POPUP;
    default:
      return 0;
  }
}

static int tail_match(const char *after, const char *tail);

int spider_rule_type_bit(int rtype) {
  return type_bit(rtype);
}

int spider_rule_type_from_name(const char *name) {
  static const struct {
    const char *name;
    int bit;
  } names[] = {{"script", TY_SCRIPT},       {"image", TY_IMAGE},  {"xhr", TY_XHR},
               {"xmlhttprequest", TY_XHR},  {"fetch", TY_XHR},    {"stylesheet", TY_CSS},
               {"css", TY_CSS},             {"subdocument", TY_FRAME}, {"frame", TY_FRAME},
               {"document", TY_DOC},        {"main_frame", TY_DOC}};
  for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
    if (name && strcmp(names[i].name, name) == 0) {
      return names[i].bit;
    }
  }
  return 0;
}

int spider_url_pattern_match(const char *url, const char *pattern) {
  if (!url || !pattern || !pattern[0]) {
    return 0;
  }
  if (pattern[0] == '|' && pattern[1] == '|') {
    const char *body = pattern + 2;
    const char *end = body;
    while (*end && *end != '^' && *end != '/' && *end != '*' && *end != '?' && *end != ':') {
      end++;
    }
    char host[256];
    const char *after = NULL;
    host_of(url, host, sizeof(host), &after);
    if (!host[0] || !host_suffix_n(host, body, (size_t)(end - body))) {
      return 0;
    }
    return tail_match(after, end);
  }
  if (pattern[0] == '|') {
    size_t n = strlen(pattern + 1);
    if (n > 0 && pattern[n] == '|') {
      char *exact = g_strndup(pattern + 1, n - 1);
      int hit = wild_prefix(url, exact, 0) && strlen(url) == strlen(exact);
      if (!hit && strchr(exact, '*')) {
        hit = wild_prefix(url, exact, 0);
      }
      g_free(exact);
      return hit;
    }
    return wild_prefix(url, pattern + 1, 0);
  }
  return wild_any(url, pattern);
}

static int type_ok(const rule *r, int bit) {
  if (bit == TY_POPUP) {
    return !r->neg && (r->types & TY_POPUP);
  }
  if (r->types == 0) {
    return 1;
  }
  if (r->neg) {
    return bit == 0 || (r->types & bit) == 0;
  }
  return bit && (r->types & bit);
}

static int domain_ok(const rule *r, const char *doc) {
  if (!r->domains || !r->domains[0]) {
    return 1;
  }
  int any_pos = 0;
  int pos = 0;
  int neg = 0;
  const char *p = r->domains;
  while (*p) {
    const char *start = p;
    while (*p && *p != '|') {
      p++;
    }
    size_t n = (size_t)(p - start);
    if (n > 0) {
      int is_neg = start[0] == '~';
      const char *name = is_neg ? start + 1 : start;
      size_t name_len = is_neg ? n - 1 : n;
      int hit = doc && doc[0] && host_suffix_n(doc, name, name_len);
      if (is_neg) {
        if (hit) {
          neg = 1;
        }
      } else {
        any_pos = 1;
        if (hit) {
          pos = 1;
        }
      }
    }
    if (*p == '|') {
      p++;
    }
  }
  if (neg) {
    return 0;
  }
  if (any_pos) {
    return pos;
  }
  return 1;
}

static int rule_applies(const rule *r, int third, int bit, const char *doc) {
  return party_ok(r, third) && type_ok(r, bit) && domain_ok(r, doc);
}

static const char *skip_port(const char *after) {
  if (!after || after[0] != ':') {
    return after;
  }
  const char *p = after + 1;
  if (*p < '0' || *p > '9') {
    return after;
  }
  while (*p >= '0' && *p <= '9') {
    p++;
  }
  return p;
}

static int tail_match(const char *after, const char *tail) {
  if (!after) {
    after = "";
  }
  if (!tail || !tail[0] || (tail[0] == '^' && tail[1] == '\0')) {
    return 1;
  }
  if (wild_prefix(after, tail, 0) || wild_prefix(skip_port(after), tail, 0)) {
    return 1;
  }
  if (tail[0] == '^' && tail[1] == '/') {
    return wild_prefix(after, tail + 1, 0) || wild_prefix(skip_port(after), tail + 1, 0);
  }
  return 0;
}

static int text_match(const rule *r, const char *url) {
  if (!r->text || !r->text[0]) {
    return 0;
  }
  if (r->kind == KIND_EXACT) {
    return strcmp(url, r->text) == 0;
  }
  if (r->kind == KIND_PREFIX) {
    return wild_prefix(url, r->text, 0);
  }
  return wild_any(url, r->text);
}

static int boring_token(const char *text) {
  return strcmp(text, "https") == 0 || strcmp(text, "http") == 0 ||
         strcmp(text, "html") == 0 || strcmp(text, "xhtml") == 0;
}

static int best_token(const char *text, char *out, size_t out_len) {
  size_t best = 0;
  const char *at = NULL;
  for (const char *p = text; *p;) {
    unsigned char c = (unsigned char)*p;
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) {
      p++;
      continue;
    }
    const char *start = p;
    int digits = 1;
    while (((unsigned char)*p >= 'a' && (unsigned char)*p <= 'z') ||
           ((unsigned char)*p >= '0' && (unsigned char)*p <= '9')) {
      if ((unsigned char)*p < '0' || (unsigned char)*p > '9') {
        digits = 0;
      }
      p++;
    }
    size_t n = (size_t)(p - start);
    if (digits || n < 5 || n >= out_len || n <= best) {
      continue;
    }
    char tmp[64];
    if (n >= sizeof(tmp)) {
      continue;
    }
    memcpy(tmp, start, n);
    tmp[n] = '\0';
    if (boring_token(tmp)) {
      continue;
    }
    best = n;
    at = start;
  }
  if (!at) {
    return 0;
  }
  memcpy(out, at, best);
  out[best] = '\0';
  return 1;
}

static void collect_tokens(const char *text, char tokens[][48], int *count) {
  *count = 0;
  for (const char *p = text; *p && *count < 24;) {
    unsigned char c = (unsigned char)*p;
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) {
      p++;
      continue;
    }
    const char *start = p;
    int digits = 1;
    while (((unsigned char)*p >= 'a' && (unsigned char)*p <= 'z') ||
           ((unsigned char)*p >= '0' && (unsigned char)*p <= '9')) {
      if ((unsigned char)*p < '0' || (unsigned char)*p > '9') {
        digits = 0;
      }
      p++;
    }
    size_t n = (size_t)(p - start);
    if (digits || n < 5 || n >= 48) {
      continue;
    }
    char tmp[48];
    memcpy(tmp, start, n);
    tmp[n] = '\0';
    if (boring_token(tmp)) {
      continue;
    }
    int seen = 0;
    for (int i = 0; i < *count; i++) {
      if (strcmp(tokens[i], tmp) == 0) {
        seen = 1;
        break;
      }
    }
    if (!seen) {
      memcpy(tokens[*count], tmp, n + 1);
      (*count)++;
    }
  }
}

static rule *rule_take(rule *proto) {
  rule *r = g_new0(rule, 1);
  *r = *proto;
  proto->domains = NULL;
  return r;
}

static void discard_proto(rule *proto) {
  g_free(proto->domains);
  proto->domains = NULL;
}

static void add_host(engine *e, const char *host, rule *r) {
  GPtrArray *arr = g_hash_table_lookup(e->hosts, host);
  if (!arr) {
    arr = g_ptr_array_new_with_free_func(free_rule);
    g_hash_table_insert(e->hosts, g_strdup(host), arr);
  }
  g_ptr_array_add(arr, r);
  e->host_count++;
}

static void add_text(engine *e, rule *r) {
  if (e->text_count >= MAX_TEXT_RULES) {
    free_rule(r);
    return;
  }
  char token[48];
  if (!r->text || !best_token(r->text, token, sizeof(token))) {
    if (e->overflow->len >= MAX_OVERFLOW) {
      free_rule(r);
      return;
    }
    g_ptr_array_add(e->overflow, r);
    e->text_count++;
    return;
  }
  GPtrArray *arr = g_hash_table_lookup(e->tokens, token);
  if (!arr) {
    arr = g_ptr_array_new_with_free_func(free_rule);
    g_hash_table_insert(e->tokens, g_strdup(token), arr);
  }
  g_ptr_array_add(arr, r);
  e->text_count++;
}

static int valid_host(const char *host) {
  int dot = 0;
  if (!host[0] || host[0] == '.' || host[0] == '-') {
    return 0;
  }
  for (const char *p = host; *p; p++) {
    if (*p == '.') {
      dot = 1;
    } else if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-')) {
      return 0;
    }
  }
  size_t n = strlen(host);
  if (host[n - 1] == '.' || host[n - 1] == '-') {
    return 0;
  }
  return dot;
}

static int known_type(const char *opt, rule *r, int *saw_pos, int *saw_neg) {
  int neg = opt[0] == '~';
  const char *name = neg ? opt + 1 : opt;
  int bit = 0;
  if (strcmp(name, "script") == 0) {
    bit = TY_SCRIPT;
  } else if (strcmp(name, "image") == 0) {
    bit = TY_IMAGE;
  } else if (strcmp(name, "xmlhttprequest") == 0 || strcmp(name, "xhr") == 0) {
    bit = TY_XHR;
  } else if (strcmp(name, "stylesheet") == 0) {
    bit = TY_CSS;
  } else if (strcmp(name, "subdocument") == 0) {
    bit = TY_FRAME;
  } else if (strcmp(name, "document") == 0 || strcmp(name, "doc") == 0) {
    bit = TY_DOC;
  } else if (strcmp(name, "frame") == 0) {
    bit = TY_FRAME;
  } else if (strcmp(name, "css") == 0) {
    bit = TY_CSS;
  } else if (strcmp(name, "popup") == 0) {
    bit = TY_POPUP;
  } else {
    return 0;
  }
  if (neg) {
    *saw_neg = 1;
  } else {
    *saw_pos = 1;
  }
  r->types = (uint8_t)(r->types | bit);
  return 1;
}

static int parse_options(rule *r, char *opts) {
  int saw_pos = 0;
  int saw_neg = 0;
  char *cursor = opts;
  while (cursor && *cursor) {
    char *comma = strchr(cursor, ',');
    if (comma) {
      *comma = '\0';
    }
    g_strstrip(cursor);
    if (cursor[0]) {
      if (strcmp(cursor, "third-party") == 0 || strcmp(cursor, "3p") == 0) {
        r->third = 1;
      } else if (strcmp(cursor, "~third-party") == 0 || strcmp(cursor, "first-party") == 0 ||
                 strcmp(cursor, "1p") == 0 || strcmp(cursor, "~3p") == 0) {
        r->third = 2;
      } else if (strcmp(cursor, "match-case") == 0 || strcmp(cursor, "important") == 0) {
      } else if (strcmp(cursor, "all") == 0) {
        r->types = 0;
        saw_pos = 0;
        saw_neg = 0;
      } else if (g_str_has_prefix(cursor, "domain=") || g_str_has_prefix(cursor, "site=")) {
        g_free(r->domains);
        r->domains = g_strdup(strchr(cursor, '=') + 1);
      } else if (!known_type(cursor, r, &saw_pos, &saw_neg)) {
        return 0;
      }
    }
    if (!comma) {
      break;
    }
    cursor = comma + 1;
  }
  if (saw_pos && saw_neg) {
    return 0;
  }
  r->neg = (uint8_t)(saw_neg && !saw_pos);
  return 1;
}

static void add_text_kind(engine *e, rule *proto, const char *pattern, int kind) {
  size_t n = pattern ? strlen(pattern) : 0;
  if ((kind == KIND_SUB && n < 4) || (kind != KIND_SUB && n < 8)) {
    discard_proto(proto);
    return;
  }
  rule *r = rule_take(proto);
  r->kind = (uint8_t)kind;
  r->text = g_strdup(pattern);
  add_text(e, r);
}

static void add_anchor(engine *e, rule *proto, char *body) {
  char *end = body;
  while (*end && *end != '^' && *end != '/' && *end != '*' && *end != '?' && *end != ':') {
    end++;
  }
  if (end == body || *end == '*') {
    add_text_kind(e, proto, body, KIND_SUB);
    return;
  }
  char host[256];
  size_t n = (size_t)(end - body);
  if (n == 0 || n >= sizeof(host)) {
    discard_proto(proto);
    return;
  }
  memcpy(host, body, n);
  host[n] = '\0';
  if (!valid_host(host)) {
    discard_proto(proto);
    return;
  }
  rule *r = rule_take(proto);
  r->kind = KIND_HOST;
  if (*end && !(end[0] == '^' && end[1] == '\0')) {
    r->text = g_strdup(end);
  }
  add_host(e, host, r);
}

static int domain_has_positive(const char *domains) {
  const char *p = domains;
  while (*p) {
    while (*p == ' ' || *p == ',') {
      p++;
    }
    if (!*p) {
      break;
    }
    if (*p != '~') {
      return 1;
    }
    while (*p && *p != ',') {
      p++;
    }
  }
  return 0;
}

static void write_cosmetic(FILE *out, const char *domains, const char *selector, int exception) {
  if (!out || !selector || strlen(selector) > 600) {
    return;
  }
  int script = 0;
  if (g_str_has_prefix(selector, "+js(")) {
    size_t n = strlen(selector);
    if (n < 5 || selector[n - 1] != ')') {
      return;
    }
    script = 1;
  } else if (!selector[0] || strlen(selector) > 300) {
    return;
  }
  if (strchr(selector, '\n') || strchr(selector, '\r')) {
    return;
  }
  if (!script && (strchr(selector, '{') || strchr(selector, '}'))) {
    return;
  }
  if (!script &&
      (strstr(selector, ":-abp-") || strstr(selector, ":style(") || strstr(selector, ":remove("))) {
    return;
  }
  const char add = script ? '*' : '+';
  const char sub = script ? '~' : '-';
  char *body = script ? g_strndup(selector + 4, strlen(selector) - 5) : NULL;
  if (script) {
    selector = body;
  }
  char *sel = g_strdup(selector);
  for (char *p = sel; *p; p++) {
    if (*p == '\t') {
      *p = ' ';
    }
  }
  g_strstrip(sel);
  g_free(body);
  if (!sel[0] && !(script && exception)) {
    g_free(sel);
    return;
  }
  char *copy = g_strdup(domains ? domains : "");
  lower_inplace(copy);
  g_strstrip(copy);
  if (!copy[0]) {
    fprintf(out, "%c\t%s\n", exception ? sub : add, sel);
    g_free(copy);
    g_free(sel);
    return;
  }
  int positive = domain_has_positive(copy);
  int wrote_generic = 0;
  char *cursor = copy;
  while (cursor && *cursor) {
    char *comma = strchr(cursor, ',');
    if (comma) {
      *comma = '\0';
    }
    g_strstrip(cursor);
    if (cursor[0] == '~') {
      if (!positive && cursor[1]) {
        if (!wrote_generic) {
          fprintf(out, "%c\t%s\n", add, sel);
          wrote_generic = 1;
        }
        fprintf(out, "%c%s\t%s\n", sub, cursor + 1, sel);
      }
    } else if (cursor[0]) {
      fprintf(out, "%c%s\t%s\n", exception ? sub : add, cursor, sel);
    }
    if (!comma) {
      break;
    }
    cursor = comma + 1;
  }
  g_free(copy);
  g_free(sel);
}

static void parse_network(engine *e, char *line) {
  int exception = 0;
  if (strncmp(line, "@@", 2) == 0) {
    exception = 1;
    line += 2;
  }
  char *dollar = strrchr(line, '$');
  char *opts = NULL;
  if (dollar) {
    *dollar = '\0';
    opts = dollar + 1;
  }
  g_strstrip(line);
  size_t len = strlen(line);
  if (len == 0 || len > 2048) {
    return;
  }
  if (line[0] == '/' && line[len - 1] == '/') {
    return;
  }
  rule proto;
  memset(&proto, 0, sizeof(proto));
  proto.exception = (uint8_t)exception;
  if (opts && !parse_options(&proto, opts)) {
    discard_proto(&proto);
    return;
  }
  if (strncmp(line, "||", 2) == 0) {
    add_anchor(e, &proto, line + 2);
  } else if (line[0] == '|' && len > 2 && line[len - 1] == '|') {
    line[len - 1] = '\0';
    add_text_kind(e, &proto, line + 1, KIND_EXACT);
  } else if (line[0] == '|') {
    add_text_kind(e, &proto, line + 1, KIND_PREFIX);
  } else {
    add_text_kind(e, &proto, line, KIND_SUB);
  }
}

static GHashTable *g_badfilters = NULL;

static int cmp_strings(const void *a, const void *b) {
  return strcmp(*(char *const *)a, *(char *const *)b);
}

static char *filter_key(const char *line, int *is_bad) {
  *is_bad = 0;
  const char *dollar = strrchr(line, '$');
  if (!dollar || strchr(dollar, '/')) {
    return g_ascii_strdown(line, -1);
  }
  char **opts = g_strsplit(dollar + 1, ",", -1);
  GPtrArray *kept = g_ptr_array_new();
  for (int i = 0; opts[i]; i++) {
    g_strstrip(opts[i]);
    if (strcmp(opts[i], "badfilter") == 0) {
      *is_bad = 1;
    } else if (opts[i][0]) {
      g_ptr_array_add(kept, opts[i]);
    }
  }
  qsort(kept->pdata, kept->len, sizeof(char *), cmp_strings);
  GString *key = g_string_new_len(line, dollar - line);
  for (guint i = 0; i < kept->len; i++) {
    g_string_append_c(key, i ? ',' : '$');
    g_string_append(key, kept->pdata[i]);
  }
  g_ptr_array_free(kept, TRUE);
  g_strfreev(opts);
  char *lower = g_ascii_strdown(key->str, -1);
  g_string_free(key, TRUE);
  return lower;
}

static void collect_badfilters(const char *path) {
  char *text = NULL;
  if (!g_file_get_contents(path, &text, NULL, NULL)) {
    return;
  }
  char **lines = g_strsplit(text, "\n", -1);
  g_free(text);
  for (int i = 0; lines[i]; i++) {
    if (!strstr(lines[i], "badfilter") || lines[i][0] == '!') {
      continue;
    }
    g_strstrip(lines[i]);
    int bad = 0;
    char *key = filter_key(lines[i], &bad);
    if (bad) {
      g_hash_table_add(g_badfilters, key);
    } else {
      g_free(key);
    }
  }
  g_strfreev(lines);
}

static int cancelled_by_badfilter(const char *line) {
  if (!g_badfilters || g_hash_table_size(g_badfilters) == 0) {
    return 0;
  }
  int bad = 0;
  char *key = filter_key(line, &bad);
  int hit = bad || g_hash_table_contains(g_badfilters, key);
  g_free(key);
  return hit;
}

static void parse_line(engine *e, FILE *cosmetics, char *line) {
  g_strstrip(line);
  if (!line[0] || line[0] == '!' || line[0] == '[') {
    return;
  }
  if (strstr(line, "#$#") || strstr(line, "#?#") || strstr(line, "#$?#")) {
    return;
  }
  char *exception = strstr(line, "#@#");
  char *hide = strstr(line, "##");
  if (exception || (hide && (!exception || hide < exception))) {
    char *sep = exception && (!hide || exception < hide) ? exception : hide;
    int is_exception = sep == exception;
    *sep = '\0';
    const char *selector = sep + (is_exception ? 3 : 2);
    write_cosmetic(cosmetics, line, selector, is_exception);
    return;
  }
  if (strlen(line) > 2048 || cancelled_by_badfilter(line)) {
    return;
  }
  char *lower = g_strdup(line);
  lower_inplace(lower);
  parse_network(e, lower);
  g_free(lower);
}

static void parse_file(engine *e, FILE *cosmetics, const char *path) {
  char *text = NULL;
  if (!g_file_get_contents(path, &text, NULL, NULL)) {
    return;
  }
  char *cursor = text;
  if ((unsigned char)cursor[0] == 0xEF && (unsigned char)cursor[1] == 0xBB &&
      (unsigned char)cursor[2] == 0xBF) {
    cursor += 3;
  }
  while (cursor && *cursor) {
    char *next = strchr(cursor, '\n');
    if (next) {
      *next = '\0';
    }
    size_t n = strlen(cursor);
    if (n && cursor[n - 1] == '\r') {
      cursor[n - 1] = '\0';
    }
    parse_line(e, cosmetics, cursor);
    cursor = next ? next + 1 : NULL;
  }
  g_free(text);
}

static void compile_now(void) {
  engine *e = engine_new();
  char *tmp = adblock_file("cosmetics.txt.tmp");
  char *final_path = adblock_file("cosmetics.txt");
  FILE *cosmetics = fopen(tmp, "w");
  int files = 0;
  GPtrArray *lists = lists_copy();
  g_badfilters = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  for (guint i = 0; i < lists->len; i++) {
    list_entry_t *l = g_ptr_array_index(lists, i);
    char *path = l->local ? g_strdup(l->local) : adblock_file(l->file);
    collect_badfilters(path);
    g_free(path);
  }
  for (guint i = 0; i < lists->len; i++) {
    list_entry_t *l = g_ptr_array_index(lists, i);
    char *path = l->local ? g_strdup(l->local) : adblock_file(l->file);
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size > (l->local ? 0 : 1000)) {
      parse_file(e, cosmetics, path);
      files++;
    }
    g_free(path);
  }
  g_ptr_array_free(lists, TRUE);
  g_hash_table_destroy(g_badfilters);
  g_badfilters = NULL;
  if (cosmetics) {
    fclose(cosmetics);
    if (files > 0) {
      if (rename(tmp, final_path) != 0) {
        remove(tmp);
      }
    } else {
      remove(tmp);
    }
  }
  g_free(tmp);
  g_free(final_path);
  if (files == 0) {
    engine_free(e);
    return;
  }
  fprintf(stderr, "spider: adblock %d host rules, %d pattern rules\n", e->host_count,
          e->text_count);
  fflush(stderr);
  publish(e);
}

static gboolean flash_updated(gpointer data) {
  (void)data;
  spider_ui_flash("filters updated");
  return G_SOURCE_REMOVE;
}

static gpointer compile_thread(gpointer data) {
  compile_now();
  if (GPOINTER_TO_INT(data)) {
    g_idle_add(flash_updated, NULL);
  }
  return NULL;
}

static void compile_async(int announce) {
  GThread *thread = g_thread_new("adblock", compile_thread, GINT_TO_POINTER(announce));
  if (thread) {
    g_thread_unref(thread);
  }
}

static int file_fresh(const char *path) {
  struct stat st;
  if (stat(path, &st) != 0 || st.st_size < 1000) {
    return 0;
  }
  time_t now = time(NULL);
  if (now < st.st_mtime) {
    return 1;
  }
  return (now - st.st_mtime) < 86400;
}

static int looks_like_list(const char *data, size_t n) {
  size_t limit = n < 500 ? n : 500;
  for (size_t i = 0; i + 7 < limit; i++) {
    if (memcmp(data + i, "Adblock", 7) == 0 || memcmp(data + i, "! Title", 7) == 0) {
      return 1;
    }
  }
  return 0;
}

typedef struct {
  cef_urlrequest_client_t client;
  atomic_int refs;
  GByteArray *body;
  char *path;
  cef_urlrequest_t *request;
  int index;
  int overflow;
  int done;
} fetch_t;

static void fetch_from(int index);

static void CEF_CALLBACK fetch_add_ref(cef_base_ref_counted_t *base) {
  fetch_t *self = (fetch_t *)base;
  atomic_fetch_add(&self->refs, 1);
}

static int CEF_CALLBACK fetch_release(cef_base_ref_counted_t *base) {
  fetch_t *self = (fetch_t *)base;
  if (atomic_fetch_sub(&self->refs, 1) == 1) {
    if (self->body) {
      g_byte_array_free(self->body, TRUE);
    }
    g_free(self->path);
    free(self);
    return 1;
  }
  return 0;
}

static int CEF_CALLBACK fetch_has_one_ref(cef_base_ref_counted_t *base) {
  fetch_t *self = (fetch_t *)base;
  return atomic_load(&self->refs) == 1;
}

static int CEF_CALLBACK fetch_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  fetch_t *self = (fetch_t *)base;
  return atomic_load(&self->refs) >= 1;
}

static void CEF_CALLBACK fetch_upload(cef_urlrequest_client_t *self, cef_urlrequest_t *request,
                                     int64_t current, int64_t total) {
  (void)self;
  (void)request;
  (void)current;
  (void)total;
}

static void CEF_CALLBACK fetch_progress(cef_urlrequest_client_t *self, cef_urlrequest_t *request,
                                       int64_t current, int64_t total) {
  (void)self;
  (void)request;
  (void)current;
  (void)total;
}

static int CEF_CALLBACK fetch_auth(cef_urlrequest_client_t *self, int is_proxy,
                                  const cef_string_t *host, int port, const cef_string_t *realm,
                                  const cef_string_t *scheme, cef_auth_callback_t *callback) {
  (void)self;
  (void)is_proxy;
  (void)host;
  (void)port;
  (void)realm;
  (void)scheme;
  (void)callback;
  return 0;
}

static void CEF_CALLBACK fetch_data(cef_urlrequest_client_t *self, cef_urlrequest_t *request,
                                   const void *data, size_t data_length) {
  (void)request;
  fetch_t *fetch = (fetch_t *)self;
  if (fetch->overflow || !data || data_length == 0) {
    return;
  }
  if (fetch->body->len + data_length > 20 * 1024 * 1024) {
    fetch->overflow = 1;
    return;
  }
  g_byte_array_append(fetch->body, data, data_length);
}

static void finish_fetch_chain(void) {
  if (g_restart) {
    g_restart = 0;
    g_force = 1;
    fetch_from(0);
    return;
  }
  int downloaded = g_downloaded;
  int attempted = g_attempted;
  int flash = g_want_flash;
  g_force = 0;
  g_downloaded = 0;
  g_attempted = 0;
  g_want_flash = 0;
  if (downloaded) {
    compile_async(1);
  } else if (attempted && flash) {
    spider_ui_flash("filter update failed");
  }
}

static gboolean drop_urlrequest(gpointer data) {
  cef_urlrequest_t *ur = data;
  if (ur && ur->base.release) {
    ur->base.release(&ur->base);
  }
  return G_SOURCE_REMOVE;
}

static void CEF_CALLBACK fetch_complete(cef_urlrequest_client_t *self, cef_urlrequest_t *request) {
  fetch_t *fetch = (fetch_t *)self;
  int index = fetch->index;
  int ok = 0;
  if (!fetch->overflow && request && request->get_request_status(request) == UR_SUCCESS &&
      fetch->body->len > 1000 &&
      looks_like_list((char *)fetch->body->data, fetch->body->len)) {
    char *tmp = g_strdup_printf("%s.tmp", fetch->path);
    if (g_file_set_contents(tmp, (char *)fetch->body->data, (gssize)fetch->body->len, NULL) &&
        rename(tmp, fetch->path) == 0) {
      ok = 1;
    } else {
      remove(tmp);
    }
    g_free(tmp);
  }
  if (ok) {
    g_downloaded = 1;
  }
  g_fetching = 0;
  fetch->done = 1;
  cef_urlrequest_t *owned = fetch->request;
  fetch->request = NULL;
  fetch_from(index + 1);
  if (owned) {
    g_idle_add(drop_urlrequest, owned);
  }
  (void)request;
}

static int g_stopping = 0;

void spider_adblock_stop(void) {
  g_stopping = 1;
}

static void fetch_from(int index) {
  if (g_fetching || g_stopping) {
    return;
  }
  GPtrArray *lists = lists_copy();
  while (index < (int)lists->len) {
    list_entry_t *entry = g_ptr_array_index(lists, (guint)index);
    if (!entry->url) {
      index++;
      continue;
    }
    char *path = adblock_file(entry->file);
    int skip = !g_force && file_fresh(path);
    if (skip) {
      g_free(path);
      index++;
      continue;
    }
    g_attempted = 1;
    fetch_t *fetch = calloc(1, sizeof(*fetch));
    atomic_store(&fetch->refs, 1);
    init_base(&fetch->client.base, sizeof(cef_urlrequest_client_t), fetch_add_ref, fetch_release,
              fetch_has_one_ref, fetch_has_at_least_one_ref);
    fetch->client.on_request_complete = fetch_complete;
    fetch->client.on_upload_progress = fetch_upload;
    fetch->client.on_download_progress = fetch_progress;
    fetch->client.on_download_data = fetch_data;
    fetch->client.get_auth_credentials = fetch_auth;
    fetch->body = g_byte_array_new();
    fetch->path = path;
    fetch->index = index;
    cef_request_t *req = cef_request_create();
    cef_string_t url = spider_cef_string(entry->url);
    cef_string_t method = spider_cef_string("GET");
    if (req && req->set_url && req->set_method) {
      req->set_url(req, &url);
      req->set_method(req, &method);
    }
    cef_string_clear(&url);
    cef_string_clear(&method);
    g_fetching = 1;
    cef_urlrequest_t *created = req ? cef_urlrequest_create(req, &fetch->client, NULL) : NULL;
    if (!created) {
      g_fetching = 0;
      if (!req) {
        fetch->client.base.release(&fetch->client.base);
      }
      index++;
      continue;
    }
    if (fetch->done) {
      g_idle_add(drop_urlrequest, created);
    } else {
      fetch->request = created;
    }
    g_ptr_array_free(lists, TRUE);
    return;
  }
  g_ptr_array_free(lists, TRUE);
  finish_fetch_chain();
}

static int scan_rules(GPtrArray *arr, const char *url, const char *after, int host_rule,
                      int third, int bit, const char *doc) {
  int blocked = 0;
  if (!arr) {
    return 0;
  }
  for (guint i = 0; i < arr->len; i++) {
    rule *r = arr->pdata[i];
    if (!rule_applies(r, third, bit, doc)) {
      continue;
    }
    int matched = host_rule ? tail_match(after, r->text) : text_match(r, url);
    if (!matched) {
      continue;
    }
    if (r->exception) {
      return -1;
    }
    blocked = 1;
  }
  return blocked;
}

static int network_extra(const char *url, const char *host) {
  if (!host[0]) {
    return 0;
  }
  if (host_suffix(host, "doubleclick.net") || host_suffix(host, "googlesyndication.com") ||
      host_suffix(host, "googleadservices.com") || strstr(host, "pagead")) {
    return 1;
  }
  if (host_suffix(host, "googlevideo.com") &&
      (strstr(url, "ctn=") || strstr(url, "oad=") || strstr(url, "&oad") ||
       strstr(url, "?oad"))) {
    return 1;
  }
  return 0;
}

static int should_block(const char *url, const char *first_party, int rtype) {
  if (!atomic_load(&g_enabled) || !url) {
    return 0;
  }
  if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) {
    return 0;
  }
  if (strstr(url, "://easylist.to/") || strstr(url, "uBlockOrigin/uAssets/")) {
    return 0;
  }
  char host[256];
  char doc[256];
  const char *after = "";
  host_of(url, host, sizeof(host), &after);
  host_of(first_party ? first_party : "", doc, sizeof(doc), NULL);
  if ((doc[0] && allowed_host(doc)) || (!doc[0] && host[0] && allowed_host(host))) {
    return 0;
  }
  int third = host[0] && doc[0] && !host_suffix(host, doc) && !host_suffix(doc, host);
  int bit = type_bit(rtype);
  int blocked = 0;
  g_mutex_lock(&g_lock);
  engine *e = g_engine;
  if (e && host[0]) {
    for (const char *h = host; h && *h;) {
      int result = scan_rules(g_hash_table_lookup(e->hosts, h), url, after, 1, third, bit, doc);
      if (result < 0) {
        g_mutex_unlock(&g_lock);
        return 0;
      }
      if (result > 0) {
        blocked = 1;
      }
      const char *dot = strchr(h, '.');
      if (!dot) {
        break;
      }
      h = dot + 1;
    }
  }
  if (e) {
    char tokens[24][48];
    int count = 0;
    collect_tokens(url, tokens, &count);
    for (int i = 0; i < count; i++) {
      int result =
          scan_rules(g_hash_table_lookup(e->tokens, tokens[i]), url, after, 0, third, bit, doc);
      if (result < 0) {
        g_mutex_unlock(&g_lock);
        return 0;
      }
      if (result > 0) {
        blocked = 1;
      }
    }
    int result = scan_rules(e->overflow, url, after, 0, third, bit, doc);
    if (result < 0) {
      g_mutex_unlock(&g_lock);
      return 0;
    }
    if (result > 0) {
      blocked = 1;
    }
  }
  g_mutex_unlock(&g_lock);
  if (blocked) {
    return 1;
  }
  return network_extra(url, host);
}

static void expect_block(int id, int cond, int *ok) {
  if (!cond) {
    fprintf(stderr, "spider: adblock self-test %d failed\n", id);
    *ok = 0;
  }
}

int spider_adblock_self_test(void) {
  engine *e = engine_new();
  char *lines[] = {
      "||ads.example^",
      "@@||ok.ads.example^",
      "||banner.example^/banner",
      "/track/pixel.js",
      "||cdn.example^$third-party",
      "||img.example^$image",
      "||popup.example^$popup",
      "|http://prefix.example/ad",
      "|http://exact.example/ad|",
      "||easylist.to^",
      NULL,
  };
  for (int i = 0; lines[i]; i++) {
    char *copy = g_strdup(lines[i]);
    parse_line(e, NULL, copy);
    g_free(copy);
  }
  publish(e);
  int ok = 1;
  expect_block(1, should_block("http://a.ads.example/x", "https://videos.test/", 0), &ok);
  expect_block(2, !should_block("http://ok.ads.example/x", "https://videos.test/", 0), &ok);
  expect_block(3, should_block("http://banner.example/banner/1", "https://videos.test/", 0), &ok);
  expect_block(4, !should_block("http://banner.example/other", "https://videos.test/", 0), &ok);
  expect_block(5, should_block("http://cdn.test/track/pixel.js", "https://videos.test/", 0), &ok);
  expect_block(6, should_block("http://cdn.example/a", "https://videos.test/", 0), &ok);
  expect_block(7, !should_block("http://cdn.example/a", "https://cdn.example/page", 0), &ok);
  expect_block(8, !should_block("http://img.example/a", "https://videos.test/", RT_SCRIPT), &ok);
  expect_block(9, should_block("http://img.example/a", "https://videos.test/", RT_IMAGE), &ok);
  expect_block(10, !should_block("http://popup.example/a", "https://videos.test/", 0), &ok);
  expect_block(11, should_block("http://prefix.example/ad/x", "https://videos.test/", 0), &ok);
  expect_block(12, should_block("http://exact.example/ad", "https://videos.test/", 0), &ok);
  expect_block(13, !should_block("http://exact.example/ad/more", "https://videos.test/", 0), &ok);
  expect_block(14, !should_block("https://easylist.to/easylist/easylist.txt", "https://videos.test/", 0),
               &ok);
  expect_block(15, should_block("https://ad.doubleclick.net/ad", "https://youtube.com/", 0), &ok);
  expect_block(16, should_block("https://r.googlevideo.com/videoplayback?ctn=1", "https://youtube.com/", 0),
               &ok);
  expect_block(17, !should_block("https://r.googlevideo.com/videoplayback?id=1", "https://youtube.com/", 0),
               &ok);
  expect_block(18, !should_block("https://example.com/page", "https://example.com/page", RT_MAIN_FRAME),
               &ok);
  publish(NULL);
  if (!ok) {
    fprintf(stderr, "spider: adblock self-test failed\n");
  }
  fflush(stderr);
  return ok;
}

void spider_adblock_set_enabled(int on) {
  atomic_store(&g_enabled, on ? 1 : 0);
  spider_adblock_broadcast_state();
}

void spider_adblock_toggle(void) {
  int on = !atomic_load(&g_enabled);
  spider_config_set_adblock(on);
  spider_ui_flash(on ? "adblock on" : "adblock off");
}

void spider_adblock_update(void) {
  g_force = 1;
  g_want_flash = 1;
  spider_ui_flash("updating filters");
  if (g_fetching) {
    g_restart = 1;
    return;
  }
  fetch_from(0);
}

void spider_adblock_lists_changed(void) {
  load_lists_setting();
  if (g_started) {
    spider_adblock_update();
  }
}

void spider_adblock_allow_changed(void) {
  char **hosts = spider_setting_host_list("adblock.allow", "true");
  GHashTable *next = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  for (int i = 0; hosts && hosts[i]; i++) {
    g_hash_table_add(next, g_ascii_strdown(hosts[i], -1));
  }
  g_strfreev(hosts);
  g_mutex_lock(&g_allow_lock);
  GHashTable *old = g_allow;
  g_allow = next;
  g_mutex_unlock(&g_allow_lock);
  if (old) {
    g_hash_table_destroy(old);
  }
  spider_adblock_broadcast_state();
}

int spider_adblock_blocks_document(const char *url, const char *from) {
  return should_block(url, from, RT_MAIN_FRAME);
}

int spider_adblock_blocks_popup(const char *url, const char *opener) {
  return should_block(url, opener, RT_SPIDER_POPUP);
}

int spider_adblock_host_allowed(const char *host) {
  return host && allowed_host(host);
}

char *spider_adblock_lists_text(void) {
  GPtrArray *lists = lists_copy();
  GString *out = g_string_new("");
  time_t now = time(NULL);
  for (guint i = 0; i < lists->len; i++) {
    list_entry_t *l = g_ptr_array_index(lists, i);
    char *path = l->local ? g_strdup(l->local) : adblock_file(l->file);
    struct stat st;
    if (stat(path, &st) == 0) {
      long hours = (long)(now - st.st_mtime) / 3600;
      g_string_append_printf(out, "%-24s %7ld KB  %3ldh old  %s\n", l->file,
                             (long)(st.st_size / 1024), hours, l->url ? l->url : l->local);
    } else {
      g_string_append_printf(out, "%-24s (not downloaded)  %s\n", l->file,
                             l->url ? l->url : l->local);
    }
    g_free(path);
  }
  if (lists->len == 0) {
    g_string_append(out, "no filter lists (set adblock.lists)\n");
  }
  g_ptr_array_free(lists, TRUE);
  return g_string_free(out, FALSE);
}

void spider_adblock_start(void) {
  if (g_started) {
    return;
  }
  g_started = 1;
  load_lists_setting();
  spider_adblock_allow_changed();
  atomic_store(&g_enabled, spider_config_adblock());
  compile_async(0);
  fetch_from(0);
}

typedef struct {
  cef_resource_request_handler_t handler;
  atomic_int refs;
} resource_handler_box;

typedef struct {
  cef_request_handler_t handler;
  atomic_int refs;
} request_handler_box;

static resource_handler_box g_resource;
static request_handler_box g_request;
static int g_handlers_ready = 0;

static void CEF_CALLBACK resource_add_ref(cef_base_ref_counted_t *base) {
  (void)base;
  atomic_fetch_add(&g_resource.refs, 1);
}

static int CEF_CALLBACK resource_release(cef_base_ref_counted_t *base) {
  (void)base;
  if (atomic_load(&g_resource.refs) > 1) {
    atomic_fetch_sub(&g_resource.refs, 1);
  }
  return 0;
}

static int CEF_CALLBACK resource_has_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_resource.refs) == 1;
}

static int CEF_CALLBACK resource_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_resource.refs) >= 1;
}

static void CEF_CALLBACK request_add_ref(cef_base_ref_counted_t *base) {
  (void)base;
  atomic_fetch_add(&g_request.refs, 1);
}

static int CEF_CALLBACK request_release(cef_base_ref_counted_t *base) {
  (void)base;
  if (atomic_load(&g_request.refs) > 1) {
    atomic_fetch_sub(&g_request.refs, 1);
  }
  return 0;
}

static int CEF_CALLBACK request_has_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_request.refs) == 1;
}

static int CEF_CALLBACK request_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_request.refs) >= 1;
}

static void rule_set_header(void *ctx, const char *name, const char *value) {
  cef_request_t *request = ctx;
  if (!request->set_header_by_name) {
    return;
  }
  cef_string_t key = spider_cef_string(name);
  cef_string_t val = spider_cef_string(value ? value : "");
  request->set_header_by_name(request, &key, &val, 1);
  cef_string_clear(&key);
  cef_string_clear(&val);
}

static cef_return_value_t CEF_CALLBACK
on_before_resource_load(cef_resource_request_handler_t *self, cef_browser_t *browser,
                        cef_frame_t *frame, cef_request_t *request, cef_callback_t *callback) {
  (void)self;
  (void)browser;
  (void)frame;
  (void)callback;
  if (!request || !request->get_url) {
    return RV_CONTINUE;
  }
  cef_string_userfree_t raw = request->get_url(request);
  char *url = spider_cef_to_utf8(raw);
  spider_userfree_free(raw);
  char *party = NULL;
  if (request->get_first_party_for_cookies) {
    cef_string_userfree_t raw_party = request->get_first_party_for_cookies(request);
    party = spider_cef_to_utf8(raw_party);
    spider_userfree_free(raw_party);
  }
  int rtype = 0;
  if (request->get_resource_type) {
    rtype = (int)request->get_resource_type(request);
  }
  char *redirect = NULL;
  int verdict = spider_rules_evaluate(url, party, rtype, &redirect, rule_set_header, request);
  if (verdict == SPIDER_RULE_BLOCK) {
    g_free(url);
    g_free(party);
    return RV_CANCEL;
  }
  if (redirect && request->set_url) {
    cef_string_t target = spider_cef_string(redirect);
    request->set_url(request, &target);
    cef_string_clear(&target);
    g_free(url);
    url = redirect;
    redirect = NULL;
  }
  g_free(redirect);
  lower_inplace(url);
  if (party) {
    lower_inplace(party);
  }
  int block = should_block(url, party, rtype);
  if (!block && request->set_header_by_name) {
    char *ua = spider_user_agent_for_url(party && party[0] ? party : url);
    if (ua) {
      cef_string_t name = spider_cef_string("User-Agent");
      cef_string_t value = spider_cef_string(ua);
      request->set_header_by_name(request, &name, &value, 1);
      cef_string_clear(&name);
      cef_string_clear(&value);
      g_free(ua);
    }
  }
  g_free(url);
  g_free(party);
  return block ? RV_CANCEL : RV_CONTINUE;
}

static cef_resource_request_handler_t *CEF_CALLBACK
get_resource_request_handler(cef_request_handler_t *self, cef_browser_t *browser,
                             cef_frame_t *frame, cef_request_t *request, int is_navigation,
                             int is_download, const cef_string_t *request_initiator,
                             int *disable_default_handling) {
  (void)self;
  (void)browser;
  (void)frame;
  (void)request;
  (void)is_navigation;
  (void)is_download;
  (void)request_initiator;
  if (disable_default_handling) {
    *disable_default_handling = 0;
  }
  atomic_fetch_add(&g_resource.refs, 1);
  return &g_resource.handler;
}

static void ensure_request_handlers(void) {
  if (g_handlers_ready) {
    return;
  }
  g_handlers_ready = 1;
  atomic_store(&g_resource.refs, 1);
  atomic_store(&g_request.refs, 1);
  init_base(&g_resource.handler.base, sizeof(cef_resource_request_handler_t), resource_add_ref,
            resource_release, resource_has_one_ref, resource_has_at_least_one_ref);
  g_resource.handler.on_before_resource_load = on_before_resource_load;
  init_base(&g_request.handler.base, sizeof(cef_request_handler_t), request_add_ref, request_release,
            request_has_one_ref, request_has_at_least_one_ref);
  g_request.handler.get_resource_request_handler = get_resource_request_handler;
}

cef_request_handler_t *spider_adblock_request_handler(void) {
  ensure_request_handlers();
  atomic_fetch_add(&g_request.refs, 1);
  return &g_request.handler;
}

typedef struct {
  cef_render_process_handler_t handler;
  atomic_int refs;
} render_box;

static render_box g_render;
static int g_render_ready = 0;
static GHashTable *g_cos_add = NULL;
static GHashTable *g_cos_sub = NULL;
static GHashTable *g_js_add = NULL;
static GHashTable *g_js_sub = NULL;
static char *g_rules_text = NULL;
static int g_rules_stamp = 0;
static int g_cos_stamp = 0;
static int g_state_known = 0;
static int g_state_enabled = 1;
static GHashTable *g_state_allow = NULL;

static const char k_scriptlets[] =
    "var S=(function(){\n"
    "function rx(p){var m=/^\\/(.+)\\/([gimsuy]*)$/.exec(p);if(m){try{return new RegExp(m[1],m[2]);}catch(e){return null;}}\n"
    "return new RegExp(p.replace(/[.*+?^${}()|[\\]\\\\]/g,'\\\\$&'));}\n"
    "function test(p,s){if(p===undefined||p===''||p==='*')return true;var neg=p.charAt(0)==='!';if(neg)p=p.slice(1);\n"
    "var r=rx(p);var hit=r?r.test(String(s)):false;return neg?!hit:hit;}\n"
    "function trap(root,chain,mk){if(!root)return;var i=chain.indexOf('.');if(i<0){mk(root,chain);return;}\n"
    "var head=chain.slice(0,i),rest=chain.slice(i+1),v;try{v=root[head];}catch(e){return;}\n"
    "if(v instanceof Object){trap(v,rest,mk);return;}\n"
    "var d=Object.getOwnPropertyDescriptor(root,head);if(d&&d.configurable===false)return;var cur=v;\n"
    "try{Object.defineProperty(root,head,{configurable:true,enumerable:true,get:function(){return cur;},\n"
    "set:function(n){cur=n;if(n instanceof Object)trap(n,rest,mk);}});}catch(e){}}\n"
    "function define(o,p,desc){var d=Object.getOwnPropertyDescriptor(o,p);if(d&&d.configurable===false)return;\n"
    "desc.configurable=true;try{Object.defineProperty(o,p,desc);}catch(e){}}\n"
    "function stop(){throw new ReferenceError('blocked by spider');}\n"
    "function val(v){switch(v){case 'undefined':return [undefined];case 'false':return [false];case 'true':return [true];\n"
    "case 'null':return [null];case \"''\":case '\"\"':case 'emptyStr':return [''];case 'noopFunc':return [function(){}];\n"
    "case 'trueFunc':return [function(){return true;}];case 'falseFunc':return [function(){return false;}];\n"
    "case 'emptyObj':case '{}':return [{}];case 'emptyArr':case '[]':return [[]];case 'yes':case 'no':return [v];}\n"
    "if(/^-?\\d+(\\.\\d+)?$/.test(v)&&Math.abs(Number(v))<=32767)return [Number(v)];return null;}\n"
    "function fakeWindow(){var w={closed:false,opener:window,close:function(){w.closed=true;},focus:function(){},\n"
    "blur:function(){},postMessage:function(){},document:{write:function(){},close:function(){}},\n"
    "location:{href:'',assign:function(){},replace:function(){}}};return w;}\n"
    "function proxy(o,p,fn){var orig=o[p];if(typeof orig!=='function')return;\n"
    "try{o[p]=new Proxy(orig,{apply:function(t,self,a){return fn(t,self,a);}});}catch(e){}}\n"
    "var lib={\n"
    "set:function(chain,v){var x=val(v);if(!x||!chain)return;var value=x[0];\n"
    "trap(window,chain,function(o,p){define(o,p,{enumerable:true,get:function(){return value;},set:function(){}});});},\n"
    "aopr:function(chain){if(!chain)return;trap(window,chain,function(o,p){define(o,p,{get:stop,set:function(){}});});},\n"
    "aopw:function(chain){if(!chain)return;trap(window,chain,function(o,p){define(o,p,{get:function(){},set:stop});});},\n"
    "acs:function(chain,needle){if(!chain)return;trap(window,chain,function(o,p){\n"
    "var d=Object.getOwnPropertyDescriptor(o,p),v=o[p];\n"
    "function check(){var s=document.currentScript;if(s&&s.tagName==='SCRIPT'&&test(needle,s.src||s.textContent))stop();}\n"
    "define(o,p,{enumerable:true,get:function(){check();return d&&d.get?d.get.call(this):v;},\n"
    "set:function(n){check();if(d&&d.set)d.set.call(this,n);else v=n;}});});},\n"
    "nowoif:function(needle){proxy(window,'open',function(t,self,a){var url=String(a[0]||'');\n"
    "if(!test(needle,url))return Reflect.apply(t,self,a);console.log('spider:scriptlet\\tnowoif\\t'+url);return fakeWindow();});},\n"
    "aeld:function(type,needle){if(!window.EventTarget)return;proxy(EventTarget.prototype,'addEventListener',function(t,self,a){\n"
    "if(test(type,a[0])&&test(needle,a[1]))return;return Reflect.apply(t,self,a);});},\n"
    "nostif:function(needle,delay){timer('setTimeout',needle,delay);},\n"
    "nosiif:function(needle,delay){timer('setInterval',needle,delay);},\n"
    "'noeval-if':function(needle){proxy(window,'eval',function(t,self,a){if(test(needle,a[0]))return;return Reflect.apply(t,self,a);});},\n"
    "'set-local-storage-item':function(k,v){store(window.localStorage,k,v);},\n"
    "'set-session-storage-item':function(k,v){store(window.sessionStorage,k,v);}};\n"
    "function timer(name,needle,delay){proxy(window,name,function(t,self,a){var ok=test(needle,a[0]);\n"
    "if(ok&&delay!==undefined&&delay!==''){var neg=delay.charAt(0)==='!',n=Number(neg?delay.slice(1):delay);\n"
    "ok=neg?Number(a[1])!==n:Number(a[1])===n;}if(ok)return 0;return Reflect.apply(t,self,a);});}\n"
    "function store(st,k,v){if(!k)return;try{if(v==='$remove$'){st.removeItem(k);return;}\n"
    "var m={'emptyObj':'{}','emptyArr':'[]','emptyStr':'','undefined':'undefined','null':'null'};\n"
    "var s=v in m?m[v]:v;if(!/^(true|false|yes|no|on|off|accept|reject|accepted|rejected|ok|\\{\\}|\\[\\]|undefined|null|-?\\d+)?$/.test(s))return;\n"
    "st.setItem(k,s);}catch(e){}}\n"
    "var alias={'set-constant':'set','abort-on-property-read':'aopr','abort-on-property-write':'aopw',\n"
    "'abort-current-script':'acs','abort-current-inline-script':'acs','acis':'acs','no-window-open-if':'nowoif',\n"
    "'window.open-defuser':'nowoif','prevent-window-open':'nowoif','addEventListener-defuser':'aeld',\n"
    "'prevent-addEventListener':'aeld','no-setTimeout-if':'nostif','setTimeout-defuser':'nostif',\n"
    "'prevent-setTimeout':'nostif','no-setInterval-if':'nosiif','setInterval-defuser':'nosiif',\n"
    "'prevent-setInterval':'nosiif','noeval':'noeval-if','prevent-eval-if':'noeval-if'};\n"
    "return function(name,args){name=name.replace(/\\.js$/,'');name=alias[name]||name;var f=lib[name];\n"
    "if(f){try{f.apply(null,args);}catch(e){}}};})();\n";


static void CEF_CALLBACK render_add_ref(cef_base_ref_counted_t *base) {
  (void)base;
  atomic_fetch_add(&g_render.refs, 1);
}

static int CEF_CALLBACK render_release(cef_base_ref_counted_t *base) {
  (void)base;
  if (atomic_load(&g_render.refs) > 1) {
    atomic_fetch_sub(&g_render.refs, 1);
  }
  return 0;
}

static int CEF_CALLBACK render_has_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_render.refs) == 1;
}

static int CEF_CALLBACK render_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_render.refs) >= 1;
}

static int enabled_now(void) {
  return g_state_known ? g_state_enabled : 1;
}

static int state_allowed(const char *host) {
  for (const char *h = host; h && *h;) {
    if (g_hash_table_contains(g_state_allow, h)) {
      return 1;
    }
    h = strchr(h, '.');
    if (h) {
      h++;
      if (!strchr(h, '.')) {
        break;
      }
    }
  }
  return 0;
}

static void state_set(int enabled, const char *allow) {
  g_state_known = 1;
  g_state_enabled = enabled;
  if (g_state_allow) {
    g_hash_table_destroy(g_state_allow);
  }
  g_state_allow = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  char **lines = g_strsplit(allow ? allow : "", "\n", -1);
  for (int i = 0; lines[i]; i++) {
    if (lines[i][0]) {
      g_hash_table_add(g_state_allow, g_ascii_strdown(lines[i], -1));
    }
  }
  g_strfreev(lines);
}

static int render_allowed(const char *host) {
  return g_state_known && state_allowed(host);
}

static void ensure_cosmetics(void) {
  if (!g_rules_text || (g_cos_add && g_cos_stamp == g_rules_stamp)) {
    return;
  }
  if (g_cos_add) {
    g_hash_table_destroy(g_cos_add);
  }
  if (g_cos_sub) {
    g_hash_table_destroy(g_cos_sub);
  }
  if (g_js_add) {
    g_hash_table_destroy(g_js_add);
  }
  if (g_js_sub) {
    g_hash_table_destroy(g_js_sub);
  }
  g_cos_add = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, free_array);
  g_cos_sub = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  g_js_add = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, free_array);
  g_js_sub = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  char *text = g_strdup(g_rules_text);
  g_cos_stamp = g_rules_stamp;
  if (text) {
    char *cursor = text;
    while (cursor && *cursor) {
      char *next = strchr(cursor, '\n');
      if (next) {
        *next = '\0';
      }
      int script = cursor[0] == '*' || cursor[0] == '~';
      int removing = cursor[0] == '-' || cursor[0] == '~';
      if ((cursor[0] == '+' || cursor[0] == '-' || script) && cursor[1]) {
        char *tab = strchr(cursor, '\t');
        if (tab && (tab[1] || (script && removing))) {
          *tab = '\0';
          const char *domain = cursor + 1;
          if (!domain[0]) {
            domain = "*";
          }
          GHashTable *add = script ? g_js_add : g_cos_add;
          GHashTable *sub = script ? g_js_sub : g_cos_sub;
          if (removing) {
            char *key = g_strdup_printf("%s\t%s", domain, tab + 1);
            g_hash_table_insert(sub, key, GINT_TO_POINTER(1));
          } else {
            GPtrArray *arr = g_hash_table_lookup(add, domain);
            if (!arr) {
              arr = g_ptr_array_new_with_free_func(g_free);
              g_hash_table_insert(add, g_strdup(domain), arr);
            }
            g_ptr_array_add(arr, g_strdup(tab + 1));
          }
        }
      }
      cursor = next ? next + 1 : NULL;
    }
    g_free(text);
  }

}

static GPtrArray *host_keys(const char *host) {
  GPtrArray *keys = g_ptr_array_new_with_free_func(g_free);
  g_ptr_array_add(keys, g_strdup("*"));
  for (const char *h = host; h && *h;) {
    g_ptr_array_add(keys, g_strdup(h));
    const char *last = strrchr(h, '.');
    if (last && last != h) {
      g_ptr_array_add(keys, g_strdup_printf("%.*s.*", (int)(last - h), h));
    }
    const char *dot = strchr(h, '.');
    if (!dot) {
      break;
    }
    h = dot + 1;
  }
  return keys;
}

static int excluded_in(GHashTable *sub, const char *doc, const char *entry) {
  GPtrArray *keys = host_keys(doc);
  int hit = 0;
  for (guint i = 0; i < keys->len && !hit; i++) {
    char *key = g_strdup_printf("%s\t%s", (char *)keys->pdata[i], entry);
    hit = g_hash_table_contains(sub, key);
    g_free(key);
  }
  g_ptr_array_free(keys, TRUE);
  return hit;
}

static int excluded(const char *doc, const char *selector) {
  return excluded_in(g_cos_sub, doc, selector);
}

static void append_domain(GString *css, GHashTable *seen, const char *doc, const char *key) {
  GPtrArray *arr = g_hash_table_lookup(g_cos_add, key);
  if (!arr) {
    return;
  }
  for (guint i = 0; i < arr->len && css->len < 200000; i++) {
    const char *selector = arr->pdata[i];
    if (g_hash_table_contains(seen, selector) || excluded(doc, selector)) {
      continue;
    }
    g_hash_table_insert(seen, g_strdup(selector), GINT_TO_POINTER(1));
    g_string_append(css, selector);
    g_string_append(css, " { display: none !important; }\n");
  }
}

static char *css_for(const char *host) {
  if (!g_cos_add) {
    return NULL;
  }
  GString *css = g_string_new("");
  GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  GPtrArray *keys = host_keys(host);
  for (guint i = 0; i < keys->len; i++) {
    append_domain(css, seen, host, keys->pdata[i]);
  }
  g_ptr_array_free(keys, TRUE);
  g_hash_table_destroy(seen);
  if (css->len == 0) {
    g_string_free(css, TRUE);
    return NULL;
  }
  return g_string_free(css, FALSE);
}

static char *js_escape(const char *text) {
  GString *out = g_string_sized_new(strlen(text) + 16);
  for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
    if (*p == '\\' || *p == '\'') {
      g_string_append_c(out, '\\');
      g_string_append_c(out, (char)*p);
    } else if (*p == '\n') {
      g_string_append(out, "\\n");
    } else if (*p == '\r') {
      continue;
    } else if (*p < 0x20) {
      g_string_append_printf(out, "\\u%04x", *p);
    } else {
      g_string_append_c(out, (char)*p);
    }
  }
  return g_string_free(out, FALSE);
}

static void js_string_into(GString *out, const char *text) {
  char *escaped = js_escape(text);
  g_string_append_c(out, '\'');
  g_string_append(out, escaped);
  g_string_append_c(out, '\'');
  g_free(escaped);
}

static void scriptlet_call(GString *out, const char *body) {
  GPtrArray *args = g_ptr_array_new_with_free_func(g_free);
  GString *cur = g_string_new("");
  for (const char *p = body;; p++) {
    if (*p == '\\' && p[1] == ',') {
      g_string_append_c(cur, ',');
      p++;
      continue;
    }
    if (*p == ',' || *p == '\0') {
      char *arg = g_strstrip(g_strdup(cur->str));
      size_t n = strlen(arg);
      if (n >= 2 && (arg[0] == '\'' || arg[0] == '"') && arg[n - 1] == arg[0]) {
        memmove(arg, arg + 1, n - 2);
        arg[n - 2] = '\0';
      }
      g_ptr_array_add(args, arg);
      g_string_truncate(cur, 0);
      if (*p == '\0') {
        break;
      }
      continue;
    }
    g_string_append_c(cur, *p);
  }
  g_string_free(cur, TRUE);
  if (args->len > 0 && ((char *)args->pdata[0])[0]) {
    g_string_append(out, "S(");
    js_string_into(out, args->pdata[0]);
    g_string_append(out, ",[");
    for (guint i = 1; i < args->len; i++) {
      if (i > 1) {
        g_string_append_c(out, ',');
      }
      js_string_into(out, args->pdata[i]);
    }
    g_string_append(out, "]);\n");
  }
  g_ptr_array_free(args, TRUE);
}

static char *scriptlets_for(const char *host) {
  if (!g_js_add || excluded_in(g_js_sub, host, "")) {
    return NULL;
  }
  GString *calls = g_string_new("");
  GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
  GPtrArray *keys = host_keys(host);
  for (guint i = 0; i < keys->len; i++) {
    GPtrArray *arr = g_hash_table_lookup(g_js_add, keys->pdata[i]);
    for (guint k = 0; arr && k < arr->len && calls->len < 100000; k++) {
      const char *body = arr->pdata[k];
      if (g_hash_table_contains(seen, body) || excluded_in(g_js_sub, host, body)) {
        continue;
      }
      g_hash_table_add(seen, (gpointer)body);
      scriptlet_call(calls, body);
    }
  }
  g_ptr_array_free(keys, TRUE);
  g_hash_table_destroy(seen);
  if (calls->len == 0) {
    g_string_free(calls, TRUE);
    return NULL;
  }
  g_string_prepend(calls, k_scriptlets);
  return g_string_free(calls, FALSE);
}

static void CEF_CALLBACK on_context_created(cef_render_process_handler_t *self,
                                           cef_browser_t *browser, cef_frame_t *frame,
                                           cef_v8_context_t *context) {
  (void)self;
  (void)browser;
  (void)context;
  if (!frame || !frame->get_url || !frame->execute_java_script) {
    return;
  }
  if (frame->is_valid && !frame->is_valid(frame)) {
    return;
  }
  int enabled = enabled_now();
  cef_string_userfree_t raw = frame->get_url(frame);
  char *url = spider_cef_to_utf8(raw);
  spider_userfree_free(raw);
  lower_inplace(url);
  if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) {
    g_free(url);
    return;
  }
  char host[256];
  host_of(url, host, sizeof(host), NULL);
  g_free(url);
  if (!host[0]) {
    return;
  }
  char *css = NULL;
  char *scripts = NULL;
  int youtube = 0;
  if (enabled && render_allowed(host)) {
    enabled = 0;
  }
  if (enabled) {
    ensure_cosmetics();
    css = css_for(host);
    scripts = scriptlets_for(host);
    youtube = host_suffix(host, "youtube.com") || host_suffix(host, "youtu.be") ||
              host_suffix(host, "youtube-nocookie.com");
  }
  GString *js = g_string_new("");
  if (scripts) {
    g_string_append(js, "(function(){\n");
    g_string_append(js, scripts);
    g_string_append(js, "})();\n");
    g_free(scripts);
  }
  g_string_append(js, spider_guard_click_script());
  g_string_append(js, spider_page_watch_script());
  g_string_append(js, "\n(function(){\n");
  g_string_append(js, k_lock_keys);
  if (css) {
    char *escaped = js_escape(css);
    g_string_append(js, "var spiderCss='");
    g_string_append(js, escaped);
    g_string_append(js, "';\n");
    g_string_append(js,
                    "var el=document.createElement('style');el.textContent=spiderCss;"
                    "var root=document.documentElement||document.head;"
                    "if(root){root.appendChild(el);}else{document.addEventListener('DOMContentLoaded',"
                    "function(){(document.documentElement||document.head).appendChild(el);});}\n");
    g_free(escaped);
    g_free(css);
  }
  if (youtube) {
    g_string_append(js, k_youtube);
  }
  g_string_append(js, "})();\n");
  cef_string_t code = spider_cef_string(js->str);
  cef_string_t source = spider_cef_string("spider:adblock");
  frame->execute_java_script(frame, &code, &source, 1);
  cef_string_clear(&code);
  cef_string_clear(&source);
  g_string_free(js, TRUE);
}

static char *dict_string(cef_dictionary_value_t *dict, const char *name) {
  cef_string_t key = spider_cef_string(name);
  cef_string_userfree_t raw = dict->get_string ? dict->get_string(dict, &key) : NULL;
  cef_string_clear(&key);
  char *text = raw ? spider_cef_to_utf8(raw) : g_strdup("");
  spider_userfree_free(raw);
  return text;
}

static void CEF_CALLBACK on_browser_created(cef_render_process_handler_t *self,
                                           cef_browser_t *browser,
                                           cef_dictionary_value_t *extra_info) {
  (void)self, (void)browser;
  if (!extra_info) {
    return;
  }
  cef_string_t key = spider_cef_string("spider.adblock");
  int has_state = extra_info->has_key(extra_info, &key);
  int enabled = has_state ? extra_info->get_bool(extra_info, &key) : 1;
  cef_string_clear(&key);
  if (!has_state) {
    return;
  }
  char *allow = dict_string(extra_info, "spider.allow");
  state_set(enabled, allow);
  g_free(allow);
  key = spider_cef_string("spider.stamp");
  int stamp = extra_info->get_int(extra_info, &key);
  cef_string_clear(&key);
  if (stamp == g_rules_stamp && g_rules_text) {
    return;
  }
  key = spider_cef_string("spider.rules");
  cef_binary_value_t *rules = extra_info->get_binary(extra_info, &key);
  cef_string_clear(&key);
  if (!rules) {
    return;
  }
  size_t size = rules->get_size(rules);
  char *text = g_malloc(size + 1);
  size_t got = rules->get_data(rules, text, size, 0);
  text[got] = '\0';
  rules->base.release(&rules->base);
  g_free(g_rules_text);
  g_rules_text = text;
  g_rules_stamp = stamp;
}

static int CEF_CALLBACK on_process_message_received(cef_render_process_handler_t *self,
                                                    cef_browser_t *browser, cef_frame_t *frame,
                                                    cef_process_id_t source,
                                                    cef_process_message_t *message) {
  (void)self, (void)browser, (void)frame, (void)source;
  cef_string_userfree_t raw = message->get_name(message);
  char *name = spider_cef_to_utf8(raw);
  spider_userfree_free(raw);
  int mine = strcmp(name, "spider-adblock") == 0;
  g_free(name);
  if (!mine) {
    return 0;
  }
  cef_list_value_t *args = message->get_argument_list(message);
  if (args) {
    cef_string_userfree_t allow_raw = args->get_string(args, 1);
    char *allow = allow_raw ? spider_cef_to_utf8(allow_raw) : g_strdup("");
    spider_userfree_free(allow_raw);
    state_set(args->get_bool(args, 0), allow);
    g_free(allow);
    args->base.release(&args->base);
  }
  return 1;
}

static char *g_extra_rules = NULL;
static size_t g_extra_rules_len = 0;
static int g_extra_stamp = 0;
static time_t g_extra_mtime = 0;
static off_t g_extra_size = -1;

static char *allow_list_text(void) {
  char **hosts = spider_setting_host_list("adblock.allow", "true");
  GString *text = g_string_new("");
  for (int i = 0; hosts && hosts[i]; i++) {
    g_string_append_printf(text, "%s\n", hosts[i]);
  }
  g_strfreev(hosts);
  return g_string_free(text, FALSE);
}

cef_dictionary_value_t *spider_adblock_extra_info(void) {
  char *path = adblock_file("cosmetics.txt");
  struct stat st;
  if (stat(path, &st) == 0 && (st.st_mtime != g_extra_mtime || st.st_size != g_extra_size)) {
    char *text = NULL;
    gsize len = 0;
    if (g_file_get_contents(path, &text, &len, NULL)) {
      g_free(g_extra_rules);
      g_extra_rules = text;
      g_extra_rules_len = len;
      g_extra_mtime = st.st_mtime;
      g_extra_size = st.st_size;
      g_extra_stamp = (int)((st.st_mtime ^ (st.st_size << 7)) & 0x7fffffff);
    }
  }
  g_free(path);
  cef_dictionary_value_t *dict = cef_dictionary_value_create();
  if (!dict) {
    return NULL;
  }
  cef_string_t key = spider_cef_string("spider.adblock");
  dict->set_bool(dict, &key, atomic_load(&g_enabled));
  cef_string_clear(&key);
  char *allow = allow_list_text();
  key = spider_cef_string("spider.allow");
  cef_string_t value = spider_cef_string(allow);
  dict->set_string(dict, &key, &value);
  cef_string_clear(&key);
  cef_string_clear(&value);
  g_free(allow);
  if (g_extra_rules) {
    key = spider_cef_string("spider.stamp");
    dict->set_int(dict, &key, g_extra_stamp);
    cef_string_clear(&key);
    cef_binary_value_t *rules = cef_binary_value_create(g_extra_rules, g_extra_rules_len);
    if (rules) {
      key = spider_cef_string("spider.rules");
      dict->set_binary(dict, &key, rules);
      cef_string_clear(&key);
    }
  }
  return dict;
}

void spider_adblock_broadcast_state(void) {
  char *allow = allow_list_text();
  for (int i = 0; i < spider_tab_count(); i++) {
    spider_client_t *tab = spider_tab_at(i);
    cef_frame_t *frame = tab && tab->browser ? tab->browser->get_main_frame(tab->browser) : NULL;
    if (!frame) {
      continue;
    }
    cef_string_t name = spider_cef_string("spider-adblock");
    cef_process_message_t *msg = cef_process_message_create(&name);
    cef_string_clear(&name);
    if (msg) {
      cef_list_value_t *args = msg->get_argument_list(msg);
      args->set_bool(args, 0, atomic_load(&g_enabled));
      cef_string_t value = spider_cef_string(allow);
      args->set_string(args, 1, &value);
      cef_string_clear(&value);
      args->base.release(&args->base);
      frame->send_process_message(frame, PID_RENDERER, msg);
    }
    frame->base.release(&frame->base);
  }
  g_free(allow);
}

cef_render_process_handler_t *spider_adblock_render_handler(void) {
  if (!g_render_ready) {
    g_render_ready = 1;
    atomic_store(&g_render.refs, 1);
    init_base(&g_render.handler.base, sizeof(cef_render_process_handler_t), render_add_ref,
              render_release, render_has_one_ref, render_has_at_least_one_ref);
    g_render.handler.on_context_created = on_context_created;
    g_render.handler.on_browser_created = on_browser_created;
    g_render.handler.on_process_message_received = on_process_message_received;
  }
  atomic_fetch_add(&g_render.refs, 1);
  return &g_render.handler;
}
