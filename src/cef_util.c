#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

void spider_exe_dir(char *out, size_t out_len) {
#ifdef _WIN32
  wchar_t wide[4096];
  DWORD n = GetModuleFileNameW(NULL, wide, G_N_ELEMENTS(wide));
  char *path = n > 0 && n < G_N_ELEMENTS(wide) ? g_utf16_to_utf8((const gunichar2 *)wide, n, NULL, NULL, NULL) : NULL;
  if (!path) {
    snprintf(out, out_len, ".");
    return;
  }
  char *dir = g_path_get_dirname(path);
  snprintf(out, out_len, "%s", dir);
  g_free(dir);
  g_free(path);
#else
  char buf[4096];
  ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  if (n < 0) {
    snprintf(out, out_len, ".");
    return;
  }
  buf[n] = '\0';
  char *slash = strrchr(buf, '/');
  if (slash) {
    *slash = '\0';
  }
  snprintf(out, out_len, "%s", buf);
#endif
}

cef_string_t spider_cef_string(const char *utf8) {
  cef_string_t value = {0};
  if (utf8 && utf8[0]) {
    cef_string_from_utf8(utf8, strlen(utf8), &value);
  }
  return value;
}

void spider_userfree_free(cef_string_userfree_t str) {
  if (str) {
    cef_string_userfree_free(str);
  }
}

char *spider_cef_to_utf8(const cef_string_t *str) {
  if (!str || !str->str || str->length == 0) {
    return g_strdup("");
  }
  cef_string_utf8_t utf8 = {0};
  cef_string_to_utf8(str->str, str->length, &utf8);
  char *copy = g_strdup(utf8.str ? utf8.str : "");
  cef_string_utf8_clear(&utf8);
  return copy;
}

void spider_exec_js(cef_browser_t *browser, const char *js) {
  if (!browser || !js) {
    return;
  }
  cef_frame_t *frame = browser->get_main_frame(browser);
  if (!frame) {
    return;
  }
  cef_string_t code = spider_cef_string(js);
  cef_string_t script_url = {0};
  frame->execute_java_script(frame, &code, &script_url, 0);
  cef_string_clear(&code);
  frame->base.release(&frame->base);
}

int spider_is_local_address(const char *text) {
  if (!text || !text[0]) {
    return 0;
  }
  char host[256];
  size_t n = 0;
  if (text[0] == '[') {
    const char *end = strchr(text, ']');
    if (!end || (size_t)(end - text) >= sizeof(host)) {
      return 0;
    }
    n = (size_t)(end - text - 1);
    memcpy(host, text + 1, n);
    host[n] = '\0';
    char after = end[1];
    if (after != '\0' && after != ':' && after != '/' && after != '?' && after != '#') {
      return 0;
    }
    return strcmp(host, "::1") == 0;
  }
  while (text[n] && text[n] != ':' && text[n] != '/' && text[n] != '?' && text[n] != '#') {
    if (n + 1 >= sizeof(host)) {
      return 0;
    }
    host[n] = text[n];
    n++;
  }
  host[n] = '\0';
  if (n == 0) {
    return 0;
  }
  if (text[n] == ':') {
    const char *port = text + n + 1;
    size_t digits = 0;
    while (port[digits] >= '0' && port[digits] <= '9') {
      digits++;
    }
    if (digits == 0 || digits > 5 ||
        (port[digits] && port[digits] != '/' && port[digits] != '?' && port[digits] != '#')) {
      return 0;
    }
  }
  if (g_ascii_strcasecmp(host, "localhost") == 0 || g_str_has_suffix(host, ".localhost") ||
      strcmp(host, "0.0.0.0") == 0) {
    return 1;
  }
  unsigned a, b, c, d;
  char extra;
  if (sscanf(host, "%u.%u.%u.%u%c", &a, &b, &c, &d, &extra) == 4 && a == 127 && b < 256 &&
      c < 256 && d < 256) {
    return 1;
  }
  return 0;
}

void spider_normalize_url(const char *text, char *out, size_t out_len) {
  if (!text) {
    text = "";
  }
  while (*text == ' ' || *text == '\t') {
    text++;
  }
  size_t len = strlen(text);
  while (len > 0 && (text[len - 1] == ' ' || text[len - 1] == '\t')) {
    len--;
  }
  char trimmed[8192];
  if (len >= sizeof(trimmed)) {
    len = sizeof(trimmed) - 1;
  }
  memcpy(trimmed, text, len);
  trimmed[len] = '\0';

  if (trimmed[0] == '\0') {
    snprintf(out, out_len, "%s", spider_config_home());
    return;
  }
  if (strstr(trimmed, "://") != NULL || strncmp(trimmed, "about:", 6) == 0 ||
      strncmp(trimmed, "file:", 5) == 0) {
    snprintf(out, out_len, "%s", trimmed);
    return;
  }
  char *space = strchr(trimmed, ' ');
  if (!space) {
    space = strchr(trimmed, '\t');
  }
  if (space && space > trimmed) {
    char word[64];
    size_t wlen = (size_t)(space - trimmed);
    if (wlen < sizeof(word)) {
      memcpy(word, trimmed, wlen);
      word[wlen] = '\0';
      const char *keyword = spider_config_keyword(word);
      if (keyword && keyword[0]) {
        const char *rest = space + 1;
        while (*rest == ' ' || *rest == '\t') {
          rest++;
        }
        char *escaped = g_uri_escape_string(rest, NULL, FALSE);
        if (strstr(keyword, "%s") != NULL) {
          const char *mark = strstr(keyword, "%s");
          snprintf(out, out_len, "%.*s%s%s", (int)(mark - keyword), keyword,
                   escaped ? escaped : "", mark + 2);
        } else {
          snprintf(out, out_len, "%s%s", keyword, escaped ? escaped : "");
        }
        g_free(escaped);
        return;
      }
    }
  }
  int search = space != NULL;
  int local = !search && spider_is_local_address(trimmed);
  if (!search && !local && strchr(trimmed, '.') == NULL) {
    search = 1;
  }
  if (search) {
    char *escaped = g_uri_escape_string(trimmed, NULL, FALSE);
    const char *pattern = spider_default_search_pattern();
    if (strstr(pattern, "%s") != NULL) {
      const char *mark = strstr(pattern, "%s");
      snprintf(out, out_len, "%.*s%s%s", (int)(mark - pattern), pattern,
               escaped ? escaped : "", mark + 2);
    } else {
      snprintf(out, out_len, "%s%s", pattern, escaped ? escaped : "");
    }
    g_free(escaped);
    return;
  }
  snprintf(out, out_len, "%s://%s", local ? "http" : "https", trimmed);
}

int spider_url_host(const char *url, char *out, size_t len) {
  if (!out || len == 0) {
    return 0;
  }
  out[0] = '\0';
  GUri *uri = url && url[0] ? g_uri_parse(url, G_URI_FLAGS_PARSE_RELAXED, NULL) : NULL;
  if (uri && g_uri_get_host(uri)) {
    snprintf(out, len, "%s", g_uri_get_host(uri));
  }
  if (uri) {
    g_uri_unref(uri);
  }
  return out[0] != '\0';
}
