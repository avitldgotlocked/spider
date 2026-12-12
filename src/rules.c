#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "include/capi/cef_request_capi.h"

typedef enum { ACTION_BLOCK, ACTION_REDIRECT, ACTION_HEADER } action_t;

typedef struct {
  atomic_int refs;
  int id;
  action_t action;
  char *pattern;
  char *to;
  char **headers;
  int types;
  char *first_party;
  int saved;
  char *source;
  atomic_int hits;
} rule_t;

typedef struct {
  atomic_int refs;
  GPtrArray *rules;
} snapshot_t;

static GPtrArray *g_rules = NULL;
static snapshot_t *g_snapshot = NULL;
static GMutex g_lock;
static int g_next_id = 0;

static rule_t *rule_ref(rule_t *r) {
  atomic_fetch_add(&r->refs, 1);
  return r;
}

static void rule_unref(gpointer data) {
  rule_t *r = data;
  if (atomic_fetch_sub(&r->refs, 1) != 1) {
    return;
  }
  g_free(r->pattern);
  g_free(r->to);
  g_strfreev(r->headers);
  g_free(r->first_party);
  g_free(r->source);
  g_free(r);
}

static void snapshot_unref(snapshot_t *s) {
  if (s && atomic_fetch_sub(&s->refs, 1) == 1) {
    g_ptr_array_free(s->rules, TRUE);
    g_free(s);
  }
}

static snapshot_t *snapshot_get(void) {
  g_mutex_lock(&g_lock);
  snapshot_t *s = g_snapshot;
  if (s) {
    atomic_fetch_add(&s->refs, 1);
  }
  g_mutex_unlock(&g_lock);
  return s;
}

static void republish(void) {
  snapshot_t *next = NULL;
  if (g_rules && g_rules->len) {
    next = g_new0(snapshot_t, 1);
    atomic_store(&next->refs, 1);
    next->rules = g_ptr_array_new_with_free_func(rule_unref);
    for (guint i = 0; i < g_rules->len; i++) {
      g_ptr_array_add(next->rules, rule_ref(g_ptr_array_index(g_rules, i)));
    }
  }
  g_mutex_lock(&g_lock);
  snapshot_t *old = g_snapshot;
  g_snapshot = next;
  g_mutex_unlock(&g_lock);
  snapshot_unref(old);
}

static void ensure(void) {
  if (!g_rules) {
    g_rules = g_ptr_array_new_with_free_func(rule_unref);
  }
}

static int action_from_name(const char *name, action_t *out) {
  if (strcmp(name, "block") == 0) {
    *out = ACTION_BLOCK;
  } else if (strcmp(name, "redirect") == 0) {
    *out = ACTION_REDIRECT;
  } else if (strcmp(name, "header") == 0) {
    *out = ACTION_HEADER;
  } else {
    return 0;
  }
  return 1;
}

static const char *action_name(action_t a) {
  return a == ACTION_BLOCK ? "block" : a == ACTION_REDIRECT ? "redirect" : "header";
}

int spider_rule_add(const char *action, const char *pattern, const char *to,
                    char **headers, const char *types, const char *first_party, int saved,
                    const char *source, char *err, size_t errlen) {
  ensure();
  action_t a;
  if (!action || !action_from_name(action, &a)) {
    snprintf(err, errlen, "rule action must be block, redirect or header");
    return 0;
  }
  if (!pattern || !pattern[0]) {
    snprintf(err, errlen, "rule needs a match pattern");
    return 0;
  }
  if (a == ACTION_REDIRECT && (!to || !to[0])) {
    snprintf(err, errlen, "redirect rules need a target");
    return 0;
  }
  if (a == ACTION_HEADER && (!headers || !headers[0])) {
    snprintf(err, errlen, "header rules need headers");
    return 0;
  }
  int type_bits = 0;
  if (types && types[0]) {
    char **parts = g_strsplit_set(types, ", ", -1);
    for (int i = 0; parts[i]; i++) {
      if (!parts[i][0]) {
        continue;
      }
      int bit = spider_rule_type_from_name(parts[i]);
      if (!bit) {
        snprintf(err, errlen, "unknown resource type: %s", parts[i]);
        g_strfreev(parts);
        return 0;
      }
      type_bits |= bit;
    }
    g_strfreev(parts);
  }
  rule_t *r = g_new0(rule_t, 1);
  atomic_store(&r->refs, 1);
  r->id = ++g_next_id;
  r->action = a;
  r->pattern = g_ascii_strdown(pattern, -1);
  r->to = to ? g_strdup(to) : NULL;
  r->headers = headers ? g_strdupv(headers) : NULL;
  r->types = type_bits;
  r->first_party = first_party && first_party[0] ? g_ascii_strdown(first_party, -1) : NULL;
  r->saved = saved;
  r->source = source ? g_strdup(source) : NULL;
  g_ptr_array_add(g_rules, r);
  republish();
  return r->id;
}

int spider_rule_remove(int id) {
  ensure();
  for (guint i = 0; i < g_rules->len; i++) {
    rule_t *r = g_ptr_array_index(g_rules, i);
    if (r->id == id) {
      g_ptr_array_remove_index(g_rules, i);
      republish();
      return 1;
    }
  }
  return 0;
}

void spider_rules_clear_layer(spider_layer_t layer) {
  ensure();
  int saved = layer == SPIDER_LAYER_SAVED;
  int changed = 0;
  for (guint i = g_rules->len; i > 0; i--) {
    rule_t *r = g_ptr_array_index(g_rules, i - 1);
    if (r->saved == saved) {
      g_ptr_array_remove_index(g_rules, i - 1);
      changed = 1;
    }
  }
  if (changed) {
    republish();
  }
}

int spider_rules_config_line(const char *rest, spider_layer_t layer, char *err, size_t errlen) {
  char **w = g_strsplit_set(rest ? rest : "", " \t", -1);
  GPtrArray *words = g_ptr_array_new();
  for (int i = 0; w[i]; i++) {
    if (w[i][0]) {
      g_ptr_array_add(words, w[i]);
    }
  }
  int id = 0;
  const char *action = words->len > 0 ? g_ptr_array_index(words, 0) : "";
  char *source = g_strdup(rest ? rest : "");
  g_strstrip(source);
  if (words->len < 2) {
    snprintf(err, errlen, "rule block|redirect|header PATTERN ...");
  } else if (strcmp(action, "block") == 0) {
    id = spider_rule_add("block", g_ptr_array_index(words, 1), NULL, NULL,
                         words->len > 2 ? g_ptr_array_index(words, 2) : NULL, NULL,
                         layer == SPIDER_LAYER_SAVED, source, err, errlen);
  } else if (strcmp(action, "redirect") == 0) {
    id = words->len == 3 ? spider_rule_add("redirect", g_ptr_array_index(words, 1),
                                           g_ptr_array_index(words, 2), NULL, NULL, NULL,
                                           layer == SPIDER_LAYER_SAVED, source, err, errlen)
                         : 0;
    if (words->len != 3) {
      snprintf(err, errlen, "rule redirect PATTERN TARGET");
    }
  } else if (strcmp(action, "header") == 0 && words->len >= 3) {
    GString *value = g_string_new("");
    for (guint i = 3; i < words->len; i++) {
      g_string_append_printf(value, "%s%s", value->len ? " " : "",
                             (char *)g_ptr_array_index(words, i));
    }
    char *entry = value->len ? g_strdup_printf("%s=%s", (char *)g_ptr_array_index(words, 2),
                                               value->str)
                             : g_strdup(g_ptr_array_index(words, 2));
    char *headers[] = {entry, NULL};
    id = spider_rule_add("header", g_ptr_array_index(words, 1), NULL, headers, NULL, NULL,
                         layer == SPIDER_LAYER_SAVED, source, err, errlen);
    g_free(entry);
    g_string_free(value, TRUE);
  } else {
    snprintf(err, errlen, "rule block|redirect|header PATTERN ...");
  }
  g_free(source);
  g_ptr_array_free(words, TRUE);
  g_strfreev(w);
  return id != 0;
}

void spider_rules_config_dump(GString *out) {
  ensure();
  for (guint i = 0; i < g_rules->len; i++) {
    rule_t *r = g_ptr_array_index(g_rules, i);
    if (r->saved && r->source) {
      g_string_append_printf(out, "rule %s\n", r->source);
    }
  }
}

char *spider_rules_text(void) {
  ensure();
  GString *out = g_string_new("");
  if (g_rules->len == 0) {
    g_string_append(out, "no rules (see :help, `rule` lines in config, or spider.rule)\n");
  }
  for (guint i = 0; i < g_rules->len; i++) {
    rule_t *r = g_ptr_array_index(g_rules, i);
    g_string_append_printf(out, "%3d %-8s %-40s %s  hits %d%s\n", r->id, action_name(r->action),
                           r->pattern,
                           r->action == ACTION_REDIRECT ? r->to
                           : r->action == ACTION_HEADER && r->headers ? r->headers[0]
                                                                      : "",
                           atomic_load(&r->hits), r->saved ? "" : "  (lua)");
  }
  return g_string_free(out, FALSE);
}

static void split_url(const char *url, char **scheme, char **host, char **path, char **query) {
  const char *p = strstr(url, "://");
  *scheme = p ? g_strndup(url, (gsize)(p - url)) : g_strdup("");
  const char *h = p ? p + 3 : url;
  const char *hend = h;
  while (*hend && *hend != '/' && *hend != '?' && *hend != '#') {
    hend++;
  }
  *host = g_strndup(h, (gsize)(hend - h));
  const char *q = strchr(hend, '?');
  const char *frag = strchr(hend, '#');
  const char *path_end = q ? q : frag ? frag : hend + strlen(hend);
  *path = g_strndup(hend, (gsize)(path_end - hend));
  if (q) {
    const char *qend = frag && frag > q ? frag : q + strlen(q);
    *query = g_strndup(q, (gsize)(qend - q));
  } else {
    *query = g_strdup("");
  }
}

char *spider_rule_expand(const char *tmpl, const char *url) {
  char *scheme;
  char *host;
  char *path;
  char *query;
  split_url(url, &scheme, &host, &path, &query);
  GString *out = g_string_new("");
  for (const char *p = tmpl; *p;) {
    if (g_str_has_prefix(p, "{url}")) {
      g_string_append(out, url);
      p += 5;
    } else if (g_str_has_prefix(p, "{scheme}")) {
      g_string_append(out, scheme);
      p += 8;
    } else if (g_str_has_prefix(p, "{host}")) {
      g_string_append(out, host);
      p += 6;
    } else if (g_str_has_prefix(p, "{path}")) {
      g_string_append(out, path);
      p += 6;
    } else if (g_str_has_prefix(p, "{query}")) {
      g_string_append(out, query);
      p += 7;
    } else {
      g_string_append_c(out, *p++);
    }
  }
  g_free(scheme);
  g_free(host);
  g_free(path);
  g_free(query);
  return g_string_free(out, FALSE);
}

static int first_party_ok(const rule_t *r, const char *first_party_lower) {
  if (!r->first_party) {
    return 1;
  }
  char *fp_host = NULL;
  char *a;
  char *b;
  char *c;
  split_url(first_party_lower ? first_party_lower : "", &a, &fp_host, &b, &c);
  size_t hl = strlen(fp_host);
  size_t sl = strlen(r->first_party);
  int ok = hl >= sl && strcmp(fp_host + hl - sl, r->first_party) == 0 &&
           (hl == sl || fp_host[hl - sl - 1] == '.');
  g_free(a);
  g_free(b);
  g_free(c);
  g_free(fp_host);
  return ok;
}

int spider_rules_evaluate(const char *url, const char *first_party, int rtype, char **redirect,
                          void (*set_header)(void *ctx, const char *name, const char *value),
                          void *ctx) {
  *redirect = NULL;
  snapshot_t *snap = snapshot_get();
  if (!snap) {
    return 0;
  }
  char *lower = g_ascii_strdown(url, -1);
  char *fp_lower = first_party ? g_ascii_strdown(first_party, -1) : NULL;
  int bit = spider_rule_type_bit(rtype);
  int result = 0;
  for (guint i = 0; i < snap->rules->len && result != SPIDER_RULE_BLOCK; i++) {
    rule_t *r = g_ptr_array_index(snap->rules, i);
    if (r->types && !(r->types & bit)) {
      continue;
    }
    if (!first_party_ok(r, fp_lower) || !spider_url_pattern_match(lower, r->pattern)) {
      continue;
    }
    if (r->action == ACTION_BLOCK) {
      atomic_fetch_add(&r->hits, 1);
      result = SPIDER_RULE_BLOCK;
    } else if (r->action == ACTION_REDIRECT && !*redirect) {
      char *target = spider_rule_expand(r->to, url);
      char *target_lower = g_ascii_strdown(target, -1);
      if (strcmp(target, url) != 0 && !spider_url_pattern_match(target_lower, r->pattern)) {
        atomic_fetch_add(&r->hits, 1);
        *redirect = target;
        result = SPIDER_RULE_REDIRECT;
      } else {
        g_free(target);
      }
      g_free(target_lower);
    } else if (r->action == ACTION_HEADER && set_header) {
      atomic_fetch_add(&r->hits, 1);
      for (int h = 0; r->headers && r->headers[h]; h++) {
        char *eq = strchr(r->headers[h], '=');
        if (eq) {
          char *name = g_strndup(r->headers[h], (gsize)(eq - r->headers[h]));
          set_header(ctx, name, eq + 1);
          g_free(name);
        } else {
          set_header(ctx, r->headers[h], NULL);
        }
      }
    }
  }
  if (result == SPIDER_RULE_BLOCK && *redirect) {
    g_free(*redirect);
    *redirect = NULL;
  }
  g_free(lower);
  g_free(fp_lower);
  snapshot_unref(snap);
  return result;
}
