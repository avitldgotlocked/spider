#include "spider.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lauxlib.h>
#include <lua.h>

#include "lua_internal.h"

#define SPIDER_JSON_DEPTH 64

char *spider_json_string(const char *text) {
  GString *out = g_string_new("\"");
  for (const unsigned char *p = (const unsigned char *)(text ? text : ""); *p; p++) {
    switch (*p) {
    case '"':
      g_string_append(out, "\\\"");
      break;
    case '\\':
      g_string_append(out, "\\\\");
      break;
    case '\n':
      g_string_append(out, "\\n");
      break;
    case '\r':
      g_string_append(out, "\\r");
      break;
    case '\t':
      g_string_append(out, "\\t");
      break;
    case '<':
      g_string_append(out, "\\u003c");
      break;
    default:
      if (*p < 0x20) {
        g_string_append_printf(out, "\\u%04x", *p);
      } else {
        g_string_append_c(out, (char)*p);
      }
    }
  }
  g_string_append_c(out, '"');
  return g_string_free(out, FALSE);
}

typedef struct {
  const char *p;
  const char *end;
  char *err;
  size_t errlen;
  lua_State *L;
} reader_t;

static int fail(reader_t *r, const char *what) {
  if (r->err && !r->err[0]) {
    snprintf(r->err, r->errlen, "%s", what);
  }
  return 0;
}

static void skip_ws(reader_t *r) {
  while (r->p < r->end && (*r->p == ' ' || *r->p == '\t' || *r->p == '\n' || *r->p == '\r')) {
    r->p++;
  }
}

static int hex4(const char *p, unsigned *out) {
  unsigned v = 0;
  for (int i = 0; i < 4; i++) {
    char c = p[i];
    v <<= 4;
    if (c >= '0' && c <= '9') {
      v |= (unsigned)(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      v |= (unsigned)(c - 'a' + 10);
    } else if (c >= 'A' && c <= 'F') {
      v |= (unsigned)(c - 'A' + 10);
    } else {
      return 0;
    }
  }
  *out = v;
  return 1;
}

static int read_string(reader_t *r) {
  r->p++;
  luaL_Buffer b;
  luaL_buffinit(r->L, &b);
  while (r->p < r->end && *r->p != '"') {
    unsigned char c = (unsigned char)*r->p;
    if (c < 0x20) {
      return fail(r, "control character in string");
    }
    if (c != '\\') {
      luaL_addchar(&b, (char)c);
      r->p++;
      continue;
    }
    r->p++;
    if (r->p >= r->end) {
      return fail(r, "unterminated escape");
    }
    char e = *r->p++;
    switch (e) {
    case '"':
    case '\\':
    case '/':
      luaL_addchar(&b, e);
      break;
    case 'b':
      luaL_addchar(&b, '\b');
      break;
    case 'f':
      luaL_addchar(&b, '\f');
      break;
    case 'n':
      luaL_addchar(&b, '\n');
      break;
    case 'r':
      luaL_addchar(&b, '\r');
      break;
    case 't':
      luaL_addchar(&b, '\t');
      break;
    case 'u': {
      unsigned cp = 0;
      if (r->end - r->p < 4 || !hex4(r->p, &cp)) {
        return fail(r, "bad \\u escape");
      }
      r->p += 4;
      if (cp >= 0xD800 && cp <= 0xDBFF) {
        unsigned lo = 0;
        if (r->end - r->p < 6 || r->p[0] != '\\' || r->p[1] != 'u' || !hex4(r->p + 2, &lo) ||
            lo < 0xDC00 || lo > 0xDFFF) {
          return fail(r, "unpaired surrogate");
        }
        r->p += 6;
        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
      } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
        return fail(r, "unpaired surrogate");
      }
      char utf8[8];
      int n = g_unichar_to_utf8(cp, utf8);
      luaL_addlstring(&b, utf8, (size_t)n);
      break;
    }
    default:
      return fail(r, "bad escape");
    }
  }
  if (r->p >= r->end) {
    return fail(r, "unterminated string");
  }
  r->p++;
  luaL_pushresult(&b);
  return 1;
}

static int read_number(reader_t *r) {
  const char *start = r->p;
  int is_float = 0;
  if (r->p < r->end && *r->p == '-') {
    r->p++;
  }
  if (r->p >= r->end || !g_ascii_isdigit(*r->p)) {
    return fail(r, "bad number");
  }
  while (r->p < r->end && g_ascii_isdigit(*r->p)) {
    r->p++;
  }
  if (r->p < r->end && *r->p == '.') {
    is_float = 1;
    r->p++;
    if (r->p >= r->end || !g_ascii_isdigit(*r->p)) {
      return fail(r, "bad number");
    }
    while (r->p < r->end && g_ascii_isdigit(*r->p)) {
      r->p++;
    }
  }
  if (r->p < r->end && (*r->p == 'e' || *r->p == 'E')) {
    is_float = 1;
    r->p++;
    if (r->p < r->end && (*r->p == '+' || *r->p == '-')) {
      r->p++;
    }
    if (r->p >= r->end || !g_ascii_isdigit(*r->p)) {
      return fail(r, "bad number");
    }
    while (r->p < r->end && g_ascii_isdigit(*r->p)) {
      r->p++;
    }
  }
  char buf[64];
  size_t len = (size_t)(r->p - start);
  if (len >= sizeof(buf)) {
    len = sizeof(buf) - 1;
  }
  memcpy(buf, start, len);
  buf[len] = '\0';
  if (!is_float) {
    char *end = NULL;
    long long v = g_ascii_strtoll(buf, &end, 10);
    if (end && !*end && v != G_MAXINT64 && v != G_MININT64) {
      lua_pushinteger(r->L, (lua_Integer)v);
      return 1;
    }
  }
  lua_pushnumber(r->L, g_ascii_strtod(buf, NULL));
  return 1;
}

static int literal(reader_t *r, const char *word) {
  size_t n = strlen(word);
  if ((size_t)(r->end - r->p) < n || strncmp(r->p, word, n) != 0) {
    return 0;
  }
  r->p += n;
  return 1;
}

static int read_value(reader_t *r, int depth, int *was_null);

static int read_array(reader_t *r, int depth) {
  r->p++;
  lua_newtable(r->L);
  lua_Integer n = 0;
  skip_ws(r);
  if (r->p < r->end && *r->p == ']') {
    r->p++;
    return 1;
  }
  for (;;) {
    int was_null = 0;
    if (!read_value(r, depth + 1, &was_null)) {
      return 0;
    }
    if (was_null) {
      spider_lua_push_null(r->L);
    }
    lua_rawseti(r->L, -2, ++n);
    skip_ws(r);
    if (r->p < r->end && *r->p == ',') {
      r->p++;
      continue;
    }
    if (r->p < r->end && *r->p == ']') {
      r->p++;
      return 1;
    }
    return fail(r, "expected , or ]");
  }
}

static int read_object(reader_t *r, int depth) {
  r->p++;
  lua_newtable(r->L);
  skip_ws(r);
  if (r->p < r->end && *r->p == '}') {
    r->p++;
    return 1;
  }
  for (;;) {
    skip_ws(r);
    if (r->p >= r->end || *r->p != '"') {
      return fail(r, "expected a string key");
    }
    if (!read_string(r)) {
      return 0;
    }
    skip_ws(r);
    if (r->p >= r->end || *r->p != ':') {
      return fail(r, "expected :");
    }
    r->p++;
    int was_null = 0;
    if (!read_value(r, depth + 1, &was_null)) {
      return 0;
    }
    if (was_null) {
      lua_pop(r->L, 1);
    } else {
      lua_rawset(r->L, -3);
    }
    skip_ws(r);
    if (r->p < r->end && *r->p == ',') {
      r->p++;
      continue;
    }
    if (r->p < r->end && *r->p == '}') {
      r->p++;
      return 1;
    }
    return fail(r, "expected , or }");
  }
}

static int read_value(reader_t *r, int depth, int *was_null) {
  if (depth > SPIDER_JSON_DEPTH) {
    return fail(r, "nesting too deep");
  }
  luaL_checkstack(r->L, 4, "json");
  skip_ws(r);
  if (r->p >= r->end) {
    return fail(r, "unexpected end of input");
  }
  char c = *r->p;
  if (c == '{') {
    return read_object(r, depth);
  }
  if (c == '[') {
    return read_array(r, depth);
  }
  if (c == '"') {
    return read_string(r);
  }
  if (c == '-' || g_ascii_isdigit(c)) {
    return read_number(r);
  }
  if (literal(r, "true")) {
    lua_pushboolean(r->L, 1);
    return 1;
  }
  if (literal(r, "false")) {
    lua_pushboolean(r->L, 0);
    return 1;
  }
  if (literal(r, "null")) {
    *was_null = 1;
    return 1;
  }
  return fail(r, "unexpected character");
}

int spider_json_push(lua_State *s, const char *text, size_t len, char *err, size_t errlen) {
  if (err && errlen) {
    err[0] = '\0';
  }
  int top = lua_gettop(s);
  reader_t r = {text, text + len, err, errlen, s};
  int was_null = 0;
  if (!text || !read_value(&r, 0, &was_null)) {
    if (err && !err[0]) {
      snprintf(err, errlen, "invalid JSON");
    }
    lua_settop(s, top);
    return 0;
  }
  skip_ws(&r);
  if (r.p != r.end) {
    lua_settop(s, top);
    if (err) {
      snprintf(err, errlen, "trailing characters");
    }
    return 0;
  }
  if (was_null) {
    lua_pushnil(s);
  }
  return 1;
}

static int encode(lua_State *s, int idx, GString *out, int depth, char *err, size_t errlen);

static int is_array(lua_State *s, int idx, lua_Integer *len) {
  lua_Integer n = 0;
  lua_Integer max = 0;
  lua_pushnil(s);
  while (lua_next(s, idx)) {
    lua_pop(s, 1);
    if (!lua_isinteger(s, -1) || lua_tointeger(s, -1) < 1) {
      lua_pop(s, 1);
      return 0;
    }
    lua_Integer k = lua_tointeger(s, -1);
    if (k > max) {
      max = k;
    }
    n++;
  }
  *len = n;
  return n > 0 && max == n;
}

static int encode(lua_State *s, int idx, GString *out, int depth, char *err, size_t errlen) {
  idx = lua_absindex(s, idx);
  if (depth > SPIDER_JSON_DEPTH) {
    snprintf(err, errlen, "nesting too deep (or a cycle)");
    return 0;
  }
  luaL_checkstack(s, 4, "json");
  switch (lua_type(s, idx)) {
  case LUA_TNIL:
    g_string_append(out, "null");
    return 1;
  case LUA_TBOOLEAN:
    g_string_append(out, lua_toboolean(s, idx) ? "true" : "false");
    return 1;
  case LUA_TNUMBER:
    if (lua_isinteger(s, idx)) {
      g_string_append_printf(out, "%lld", (long long)lua_tointeger(s, idx));
    } else {
      double d = lua_tonumber(s, idx);
      if (isnan(d) || isinf(d)) {
        snprintf(err, errlen, "cannot encode NaN or infinity");
        return 0;
      }
      char buf[G_ASCII_DTOSTR_BUF_SIZE];
      g_string_append(out, g_ascii_formatd(buf, sizeof(buf), "%.17g", d));
    }
    return 1;
  case LUA_TSTRING: {
    char *quoted = spider_json_string(lua_tostring(s, idx));
    g_string_append(out, quoted);
    g_free(quoted);
    return 1;
  }
  case LUA_TLIGHTUSERDATA:
    if (spider_lua_is_null(s, idx)) {
      g_string_append(out, "null");
      return 1;
    }
    break;
  case LUA_TTABLE: {
    lua_Integer n = 0;
    if (is_array(s, idx, &n)) {
      g_string_append_c(out, '[');
      for (lua_Integer i = 1; i <= n; i++) {
        if (i > 1) {
          g_string_append_c(out, ',');
        }
        lua_rawgeti(s, idx, i);
        int ok = encode(s, -1, out, depth + 1, err, errlen);
        lua_pop(s, 1);
        if (!ok) {
          return 0;
        }
      }
      g_string_append_c(out, ']');
      return 1;
    }
    GPtrArray *keys = g_ptr_array_new_with_free_func(g_free);
    lua_pushnil(s);
    while (lua_next(s, idx)) {
      lua_pop(s, 1);
      if (lua_type(s, -1) != LUA_TSTRING) {
        lua_pop(s, 1);
        g_ptr_array_free(keys, TRUE);
        snprintf(err, errlen, "object keys must be strings");
        return 0;
      }
      g_ptr_array_add(keys, g_strdup(lua_tostring(s, -1)));
    }
    g_ptr_array_sort(keys, (GCompareFunc)spider_compare_strv);
    g_string_append_c(out, '{');
    for (guint i = 0; i < keys->len; i++) {
      const char *key = g_ptr_array_index(keys, i);
      if (i > 0) {
        g_string_append_c(out, ',');
      }
      char *quoted = spider_json_string(key);
      g_string_append(out, quoted);
      g_free(quoted);
      g_string_append_c(out, ':');
      lua_getfield(s, idx, key);
      int ok = encode(s, -1, out, depth + 1, err, errlen);
      lua_pop(s, 1);
      if (!ok) {
        g_ptr_array_free(keys, TRUE);
        return 0;
      }
    }
    g_ptr_array_free(keys, TRUE);
    g_string_append_c(out, '}');
    return 1;
  }
  default:
    break;
  }
  snprintf(err, errlen, "cannot encode a %s", luaL_typename(s, idx));
  return 0;
}

char *spider_json_encode(lua_State *s, int idx, char *err, size_t errlen) {
  if (err && errlen) {
    err[0] = '\0';
  }
  GString *out = g_string_new("");
  if (!encode(s, idx, out, 0, err, errlen)) {
    g_string_free(out, TRUE);
    return NULL;
  }
  return g_string_free(out, FALSE);
}

int spider_compare_strv(gconstpointer a, gconstpointer b) {
  return strcmp(*(char *const *)a, *(char *const *)b);
}

static const char *skip_space(const char *p, const char *end) {
  while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) {
    p++;
  }
  return p;
}

static const char *parse_c_string(const char *p, const char *end, GString *out) {
  if (p >= end || *p != '"') {
    return NULL;
  }
  p++;
  while (p < end && *p != '"') {
    if (*p == '\\') {
      p++;
      if (p >= end) {
        return NULL;
      }
      switch (*p) {
      case 'n':
        g_string_append_c(out, '\n');
        break;
      case 't':
        g_string_append_c(out, '\t');
        break;
      case 'r':
      case 'b':
      case 'f':
        break;
      case 'u': {
        unsigned cp = 0;
        if (end - p < 5 || !hex4(p + 1, &cp)) {
          return NULL;
        }
        p += 4;
        if (cp >= 0xD800 && cp <= 0xDBFF) {
          unsigned lo = 0;
          if (end - p < 7 || p[1] != '\\' || p[2] != 'u' || !hex4(p + 3, &lo)) {
            return NULL;
          }
          p += 6;
          cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
        }
        g_string_append_unichar(out, cp);
        break;
      }
      default:
        g_string_append_c(out, *p);
      }
      p++;
    } else {
      g_string_append_c(out, *p++);
    }
  }
  return p < end ? p + 1 : NULL;
}

GPtrArray *spider_json_suggestions(const char *text, size_t len, int max) {
  const char *p = text;
  const char *end = text + len;
  p = skip_space(p, end);
  if (p >= end || *p != '[') {
    return NULL;
  }
  p = skip_space(p + 1, end);
  GString *tmp = g_string_new("");
  p = parse_c_string(p, end, tmp);
  g_string_free(tmp, TRUE);
  if (!p) {
    return NULL;
  }
  p = skip_space(p, end);
  if (p >= end || *p != ',') {
    return NULL;
  }
  p = skip_space(p + 1, end);
  if (p >= end || *p != '[') {
    return NULL;
  }
  p = skip_space(p + 1, end);
  GPtrArray *items = g_ptr_array_new_with_free_func(g_free);
  while (p < end && *p != ']') {
    GString *item = g_string_new("");
    p = parse_c_string(p, end, item);
    if (!p) {
      g_string_free(item, TRUE);
      g_ptr_array_free(items, TRUE);
      return NULL;
    }
    if ((int)items->len < max && item->len) {
      g_ptr_array_add(items, g_string_free(item, FALSE));
    } else {
      g_string_free(item, TRUE);
    }
    p = skip_space(p, end);
    if (p < end && *p == ',') {
      p = skip_space(p + 1, end);
    } else if (p < end && *p != ']') {
      g_ptr_array_free(items, TRUE);
      return NULL;
    }
  }
  if (p >= end) {
    g_ptr_array_free(items, TRUE);
    return NULL;
  }
  return items;
}
