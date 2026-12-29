#include "spider.h"

#include <string.h>

typedef struct {
  int code;
  const char *title;
  const char *text;
  int retry_online;
} error_kind_t;

static const error_kind_t k_errors[] = {
    {-106, "No internet connection",
     "Check your network cable or Wi-Fi. spider tries again on its own once you're back online.", 1},
    {-21, "The network changed",
     "Your connection changed while the page was loading. spider tries again on its own.", 1},
    {-105, "Can't find %s",
     "The address may be misspelled, or the site may not exist. If you're offline, connect and try "
     "again.", 1},
    {-137, "Can't find %s",
     "Looking up the address failed. Check your connection and your DNS settings.", 1},
    {-102, "%s refused the connection",
     "Nothing is accepting connections at that address and port. If it's your own server, check that "
     "it is running and listening on that port.", 0},
    {-118, "%s took too long to respond",
     "The site may be down or very busy, or your connection may be slow.", 1},
    {-7, "%s took too long to respond",
     "The site may be down or very busy, or your connection may be slow.", 1},
    {-109, "Can't reach %s", "The address can't be reached from your network.", 1},
    {-101, "The connection was interrupted",
     "The connection to %s was reset while the page was loading.", 1},
    {-100, "The connection was interrupted",
     "%s closed the connection while the page was loading.", 1},
    {-324, "%s didn't send anything", "The server closed the connection without answering.", 0},
    {-6, "File not found", "There's no file at that path. It may have been moved or deleted.", 0},
    {-10, "Can't open this file", "spider isn't allowed to read it.", 0},
    {-20, "spider blocked this page",
     "One of your request rules or the ad blocker stopped it. See :rules, or :adblock-allow for this "
     "site.", 0},
    {-312, "spider won't connect to this port",
     "This port is reserved for other kinds of services, so browsers refuse to load pages from it. "
     "Use a different port for your server.", 0},
    {-27, "This page was blocked",
     "The site doesn't allow being shown this way.", 0},
    {-107, "Secure connection failed",
     "spider couldn't set up a secure connection to %s. The site may be misconfigured.", 0},
    {-113, "Secure connection failed",
     "%s uses an outdated or unsupported kind of encryption.", 0},
    {0, NULL, NULL, 0}};

static const error_kind_t *find_kind(int code) {
  for (int i = 0; k_errors[i].title; i++) {
    if (k_errors[i].code == code) {
      return &k_errors[i];
    }
  }
  return NULL;
}

static void append_escaped(GString *out, const char *text) {
  for (const char *p = text ? text : ""; *p; p++) {
    switch (*p) {
    case '<':
      g_string_append(out, "&lt;");
      break;
    case '>':
      g_string_append(out, "&gt;");
      break;
    case '&':
      g_string_append(out, "&amp;");
      break;
    case '"':
      g_string_append(out, "&quot;");
      break;
    default:
      g_string_append_c(out, *p);
    }
  }
}

static void append_with_host(GString *out, const char *format, const char *host) {
  const char *mark = strstr(format, "%s");
  if (!mark) {
    append_escaped(out, format);
    return;
  }
  char *before = g_strndup(format, (gsize)(mark - format));
  append_escaped(out, before);
  g_free(before);
  g_string_append(out, "<b>");
  append_escaped(out, host);
  g_string_append(out, "</b>");
  append_escaped(out, mark + 2);
}

static int is_local_host(const char *host) {
  return host && (strcmp(host, "localhost") == 0 || g_str_has_prefix(host, "127.") ||
                  strcmp(host, "[::1]") == 0 || strcmp(host, "::1") == 0);
}

static const char k_error_style[] =
        "body{margin:0;min-height:100vh;display:flex;align-items:center;justify-content:center;"
    "background:var(--bg);color:var(--fg);font:15px/1.5 system-ui,sans-serif}"
    "main{max-width:620px;padding:32px}"
    ".code{font:12px ui-monospace,monospace;color:var(--accent);letter-spacing:.04em}"
    "h1{font-size:26px;font-weight:600;margin:6px 0 12px}"
    "h1 b,p b{font-weight:600;color:var(--fg)}"
    "p{color:var(--dim);margin:0 0 14px}"
    ".url{font:13px ui-monospace,monospace;color:var(--fg);background:var(--panel);border:1px solid var(--line);"
    "border-radius:6px;padding:8px 10px;word-break:break-all;margin:18px 0}"
    ".keys{color:var(--dim);font-size:13px}"
    "kbd{font:12px ui-monospace,monospace;background:var(--panel);border:1px solid var(--line);"
    "border-bottom-width:2px;border-radius:4px;padding:1px 6px;color:var(--fg)}";

char *spider_error_page_script(int code, const char *error_text, const char *url) {
  char *host = NULL;
  GUri *uri = url ? g_uri_parse(url, G_URI_FLAGS_PARSE_RELAXED, NULL) : NULL;
  if (uri) {
    const char *h = g_uri_get_host(uri);
    if (h && h[0]) {
      host = g_uri_get_port(uri) > 0 ? g_strdup_printf("%s:%d", h, g_uri_get_port(uri))
                                     : g_strdup(h);
    }
  }
  const char *bare_host = uri ? g_uri_get_host(uri) : NULL;
  const error_kind_t *kind = find_kind(code);
  int certificate = code <= -200 && code > -300;
  GString *html = g_string_new("<style>");
  char *palette = spider_page_palette_css();
  g_string_append(html, palette);
  g_free(palette);
  g_string_append(html, k_error_style);
  g_string_append(html, "</style><main><div class=\"code\">");
  append_escaped(html, error_text && error_text[0] ? error_text : "net::ERROR");
  g_string_append(html, "</div><h1>");
  const char *shown_host = host ? host : (url ? url : "");
  if (kind) {
    append_with_host(html, kind->title, shown_host);
  } else if (certificate) {
    append_escaped(html, "This connection isn't secure");
  } else {
    append_escaped(html, "This page couldn't be loaded");
  }
  g_string_append(html, "</h1><p>");
  if (kind) {
    append_with_host(html, kind->text, shown_host);
  } else if (certificate) {
    append_with_host(html,
                     "The certificate of %s couldn't be trusted, so spider didn't load the page. "
                     "Someone may be trying to intercept your connection, or the site is "
                     "misconfigured.",
                     shown_host);
  } else {
    append_escaped(html, "Something went wrong while loading it.");
  }
  g_string_append(html, "</p>");
  if (code == -102 && is_local_host(bare_host)) {
    g_string_append(html,
                    "<p>Local servers often listen on only one of <b>127.0.0.1</b> (IPv4) and "
                    "<b>::1</b> (IPv6), and <b>localhost</b> can mean either. Try the other "
                    "address, or start the server on both, for example "
                    "<b>php -S [::]:8080</b> or <b>python3 -m http.server --bind :: 8080</b>.</p>");
  }
  g_string_append(html, "<div class=\"url\">");
  append_escaped(html, url);
  g_string_append(html, "</div><div class=\"keys\">Press <kbd>r</kbd> to try again or "
                        "<kbd>H</kbd> to go back.</div></main>");
  int retry_online = kind && kind->retry_online;
  char *html_literal = spider_json_string(html->str);
  char *title_literal = spider_json_string(host ? host : (url && url[0] ? url : "error"));
  char *script = g_strdup_printf(
      "(function(){document.documentElement.innerHTML=%s;document.title=%s;%s})();",
      html_literal, title_literal,
      retry_online ? "window.addEventListener('online',function(){location.reload();});" : "");
  g_free(title_literal);
  g_free(html_literal);
  g_string_free(html, TRUE);
  g_free(host);
  if (uri) {
    g_uri_unref(uri);
  }
  return script;
}
