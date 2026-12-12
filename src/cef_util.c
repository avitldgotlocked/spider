#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void spider_exe_dir(char *out, size_t out_len) {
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
  if (!search && strncmp(trimmed, "localhost", 9) != 0 &&
      strchr(trimmed, '.') == NULL) {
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
  snprintf(out, out_len, "https://%s", trimmed);
}
