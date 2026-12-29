#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define START_BOOKMARKS_MAX 48
#define START_LIST_MAX 8

typedef struct {
  char *url;
  char *title;
  int count;
  long last;
} start_site_t;

static char **read_lines(const char *name) {
  char *path = spider_state_path(name);
  char *text = NULL;
  char **lines = NULL;
  if (g_file_get_contents(path, &text, NULL, NULL)) {
    lines = g_strsplit(text, "\n", -1);
  }
  g_free(text);
  g_free(path);
  return lines;
}

static void escape_into(GString *out, const char *text) {
  for (const char *p = text ? text : ""; *p; p++) {
    switch (*p) {
    case '&':
      g_string_append(out, "&amp;");
      break;
    case '<':
      g_string_append(out, "&lt;");
      break;
    case '>':
      g_string_append(out, "&gt;");
      break;
    case '"':
      g_string_append(out, "&quot;");
      break;
    case '\'':
      g_string_append(out, "&#39;");
      break;
    default:
      g_string_append_c(out, *p);
    }
  }
}

static int linkable(const char *url) {
  return url && (g_str_has_prefix(url, "http://") || g_str_has_prefix(url, "https://") ||
                 g_str_has_prefix(url, "file://"));
}

static void host_of_url(const char *url, char *out, size_t len) {
  out[0] = '\0';
  const char *start = strstr(url ? url : "", "://");
  if (!start) {
    return;
  }
  start += 3;
  size_t n = 0;
  while (start[n] && start[n] != '/' && start[n] != '?' && start[n] != '#' && n + 1 < len) {
    out[n] = start[n];
    n++;
  }
  out[n] = '\0';
  if (g_str_has_prefix(out, "www.")) {
    memmove(out, out + 4, strlen(out + 4) + 1);
  }
}

static void tile(GString *out, const char *host, const char *title) {
  const char *source = host && host[0] ? host : title;
  gunichar letter = source && source[0] ? g_unichar_toupper(g_utf8_get_char(source)) : '?';
  char glyph[8] = {0};
  g_unichar_to_utf8(letter, glyph);
  guint hue = g_str_hash(source ? source : "") % 360;
  g_string_append_printf(out, "<span class=\"tile\" style=\"background:hsl(%u,32%%,28%%)\">", hue);
  escape_into(out, glyph);
  g_string_append(out, "</span>");
}

static void link_row(GString *out, const char *url, const char *title) {
  char host[256];
  host_of_url(url, host, sizeof(host));
  const char *label = title && title[0] ? title : (host[0] ? host : url);
  g_string_append(out, "<li><a href=\"");
  escape_into(out, url);
  g_string_append(out, "\">");
  tile(out, host, label);
  g_string_append(out, "<span class=\"text\"><span class=\"title\">");
  escape_into(out, label);
  g_string_append(out, "</span><span class=\"host\">");
  escape_into(out, host[0] ? host : url);
  g_string_append(out, "</span></span></a></li>");
}

static void section_bookmarks(GString *out) {
  char **lines = read_lines("bookmarks");
  int total = 0;
  GString *items = g_string_new(NULL);
  for (int i = 0; lines && lines[i]; i++) {
    char **f = g_strsplit(lines[i], "\t", 3);
    if (f[0] && linkable(f[0])) {
      if (total < START_BOOKMARKS_MAX) {
        link_row(items, f[0], f[1]);
      }
      total++;
    }
    g_strfreev(f);
  }
  g_strfreev(lines);
  g_string_append(out, "<section><h2>Bookmarks</h2>");
  if (total == 0) {
    g_string_append(out, "<p class=\"empty\">No bookmarks yet. Press <kbd>m</kbd> on a page, or run "
                         "<code>:bookmark-add</code>, to keep it here.</p>");
  } else {
    g_string_append_printf(out, "<ul class=\"grid\">%s</ul>", items->str);
    if (total > START_BOOKMARKS_MAX) {
      g_string_append_printf(out,
                             "<p class=\"more\">and %d more: <code>:bookmarks</code> shows them "
                             "all.</p>",
                             total - START_BOOKMARKS_MAX);
    }
  }
  g_string_append(out, "</section>");
  g_string_free(items, TRUE);
}

static int by_count(gconstpointer a, gconstpointer b) {
  const start_site_t *x = *(const start_site_t *const *)a;
  const start_site_t *y = *(const start_site_t *const *)b;
  if (x->count != y->count) {
    return y->count - x->count;
  }
  return (y->last > x->last) - (y->last < x->last);
}

static int by_last(gconstpointer a, gconstpointer b) {
  const start_site_t *x = *(const start_site_t *const *)a;
  const start_site_t *y = *(const start_site_t *const *)b;
  return (y->last > x->last) - (y->last < x->last);
}

static void site_free(gpointer data) {
  start_site_t *site = data;
  g_free(site->url);
  g_free(site->title);
  g_free(site);
}

static GPtrArray *load_sites(void) {
  GPtrArray *sites = g_ptr_array_new_with_free_func(site_free);
  GHashTable *index = g_hash_table_new(g_str_hash, g_str_equal);
  char **lines = read_lines("history");
  int n = lines ? (int)g_strv_length(lines) : 0;
  for (int i = n > 5000 ? n - 5000 : 0; i < n; i++) {
    char **f = g_strsplit(lines[i], "\t", 3);
    if (f[0] && linkable(f[0]) && !spider_is_home_url(f[0])) {
      start_site_t *site = g_hash_table_lookup(index, f[0]);
      if (!site) {
        site = g_new0(start_site_t, 1);
        site->url = g_strdup(f[0]);
        g_ptr_array_add(sites, site);
        g_hash_table_insert(index, site->url, site);
      }
      if (f[1] && f[1][0]) {
        g_free(site->title);
        site->title = g_strdup(f[1]);
      }
      site->count++;
      site->last = i;
    }
    g_strfreev(f);
  }
  g_strfreev(lines);
  g_hash_table_destroy(index);
  return sites;
}

static void section_sites(GString *out, GPtrArray *sites, const char *heading, GCompareFunc order,
                          int min_count) {
  if (sites->len == 0) {
    return;
  }
  GPtrArray *sorted = g_ptr_array_new();
  for (guint i = 0; i < sites->len; i++) {
    start_site_t *site = g_ptr_array_index(sites, i);
    if (site->count >= min_count) {
      g_ptr_array_add(sorted, site);
    }
  }
  g_ptr_array_sort(sorted, order);
  if (sorted->len > 0) {
    g_string_append_printf(out, "<section><h2>%s</h2><ul class=\"list\">", heading);
    for (guint i = 0; i < sorted->len && i < START_LIST_MAX; i++) {
      start_site_t *site = g_ptr_array_index(sorted, i);
      link_row(out, site->url, site->title);
    }
    g_string_append(out, "</ul></section>");
  }
  g_ptr_array_free(sorted, TRUE);
}

static void section_quickmarks(GString *out) {
  char **lines = read_lines("quickmarks");
  GString *items = g_string_new(NULL);
  for (int i = 0; lines && lines[i]; i++) {
    char *space = strchr(lines[i], ' ');
    if (!space || space == lines[i] || !linkable(space + 1)) {
      continue;
    }
    *space = '\0';
    link_row(items, space + 1, lines[i]);
  }
  g_strfreev(lines);
  if (items->len > 0) {
    g_string_append_printf(out, "<section><h2>Quickmarks</h2><ul class=\"list\">%s</ul></section>",
                           items->str);
  }
  g_string_free(items, TRUE);
}

static void section_keys(GString *out) {
  g_string_append(out, "<section><details><summary>Keys</summary><table>");
  for (int i = 0; i < spider_key_count(); i++) {
    g_string_append(out, "<tr><td>");
    escape_into(out, spider_key_name(i));
    g_string_append(out, "</td><td>");
    escape_into(out, spider_key_action(i));
    g_string_append(out, "</td></tr>");
  }
  g_string_append(out, "</table></details></section>");
}

static void search_form(GString *out) {
  const char *pattern = spider_default_search_pattern();
  if (!pattern || !strstr(pattern, "%s")) {
    return;
  }
  char host[256];
  host_of_url(pattern, host, sizeof(host));
  const char *mark = strstr(pattern, "%s");
  char *prefix = g_strndup(pattern, (gsize)(mark - pattern));
  const char *suffix = mark + 2;
  char *question = strchr(prefix, '?');
  int plain = question && g_str_has_suffix(prefix, "=") && !suffix[0];
  g_string_append(out, "<form class=\"search\" id=\"search\" method=\"get\" action=\"");
  if (plain) {
    char *base = g_strndup(prefix, (gsize)(question - prefix));
    escape_into(out, base);
    g_free(base);
  }
  g_string_append(out, "\" data-pattern=\"");
  escape_into(out, pattern);
  g_string_append(out, "\">");
  char *param_name = NULL;
  if (plain) {
    char **pairs = g_strsplit(question + 1, "&", -1);
    for (int i = 0; pairs[i]; i++) {
      char *eq = strchr(pairs[i], '=');
      if (!pairs[i + 1]) {
        param_name = eq ? g_strndup(pairs[i], (gsize)(eq - pairs[i])) : g_strdup(pairs[i]);
      } else if (eq) {
        *eq = '\0';
        g_string_append(out, "<input type=\"hidden\" name=\"");
        escape_into(out, pairs[i]);
        g_string_append(out, "\" value=\"");
        escape_into(out, eq + 1);
        g_string_append(out, "\">");
      }
    }
    g_strfreev(pairs);
  }
  g_string_append(out, "<input type=\"search\" name=\"");
  escape_into(out, param_name ? param_name : "q");
  g_string_append(out, "\" placeholder=\"Search ");
  escape_into(out, host[0] ? host : "the web");
  g_string_append(out, ", or press o to open anything\" autocomplete=\"off\"></form>");
  g_free(param_name);
  g_free(prefix);
}

char *spider_page_palette_css(void) {
  static const char *const names[] = {"bg", "surface", "border", "fg", "dim", "accent"};
  static const char *const vars[] = {"bg", "panel", "line", "fg", "dim", "accent"};
  GString *css = g_string_new(":root{");
  uint32_t bg = spider_setting_color("colors.pages.bg");
  double luma = 0.2126 * ((bg >> 24) & 0xff) + 0.7152 * ((bg >> 16) & 0xff) +
                0.0722 * ((bg >> 8) & 0xff);
  g_string_append_printf(css, "color-scheme:%s;", luma > 140 ? "light" : "dark");
  for (int i = 0; i < 6; i++) {
    char name[32];
    snprintf(name, sizeof(name), "colors.pages.%s", names[i]);
    const char *v = spider_setting_get(name, NULL);
    g_string_append_printf(css, "--%s:%s;", vars[i], v && v[0] ? v : "inherit");
  }
  g_string_append(css, "}");
  return g_string_free(css, FALSE);
}

static const char *k_start_style =
    "html,body{margin:0;background:var(--bg);color:var(--fg);font:15px/1.4 sans-serif;}"
    "body{max-width:1040px;margin:0 auto;padding:40px 28px 60px;}"
    "a{color:inherit;text-decoration:none;}"
    "header{display:flex;align-items:center;gap:18px;margin-bottom:26px;}"
    "header img{width:56px;height:56px;}"
    "header h1{font-weight:500;font-size:28px;margin:0;}"
    "#clock{margin-left:auto;text-align:right;color:var(--dim);font-family:monospace;}"
    "#clock b{display:block;color:var(--fg);font-size:26px;font-weight:500;}"
    ".search{margin:0 0 30px;}"
    ".search input[type=search]{box-sizing:border-box;width:100%;padding:11px 14px;font:inherit;"
    "color:var(--fg);background:var(--panel);border:1px solid var(--line);border-radius:4px;outline:none;}"
    ".search input[type=search]:focus{border-color:var(--accent);}"
    "section{margin:0 0 28px;}"
    "h2{font-size:12px;letter-spacing:.12em;text-transform:uppercase;color:var(--dim);"
    "font-weight:600;margin:0 0 10px;border-bottom:1px solid var(--line);padding-bottom:6px;}"
    "ul{list-style:none;margin:0;padding:0;}"
    ".grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(210px,1fr));gap:8px;}"
    ".grid a,.list a{display:flex;align-items:center;gap:10px;padding:8px 10px;border-radius:4px;"
    "background:var(--panel);border:1px solid var(--line);min-width:0;}"
    ".list a{background:none;border-color:transparent;padding:5px 8px;}"
    ".grid a:hover,.list a:hover,a:focus{background:var(--line);border-color:var(--accent);outline:none;}"
    ".tile{flex:none;width:28px;height:28px;border-radius:4px;display:flex;align-items:center;"
    "justify-content:center;font-weight:600;color:#fff;font-size:14px;}"
    ".list .tile{width:22px;height:22px;font-size:12px;}"
    ".text{display:flex;flex-direction:column;min-width:0;}"
    ".title,.host{white-space:nowrap;overflow:hidden;text-overflow:ellipsis;}"
    ".host{font-size:12px;color:var(--dim);}"
    ".columns{display:grid;grid-template-columns:repeat(auto-fit,minmax(300px,1fr));gap:0 28px;}"
    ".empty,.more{color:var(--dim);margin:6px 0;}"
    "kbd,code{font-family:monospace;background:var(--panel);border:1px solid var(--line);border-radius:3px;"
    "padding:0 5px;color:var(--fg);}"
    "summary{cursor:pointer;font-size:12px;letter-spacing:.12em;text-transform:uppercase;"
    "color:var(--dim);font-weight:600;}"
    "table{border-collapse:collapse;margin-top:10px;}"
    "td{padding:3px 18px 3px 0;vertical-align:top;}"
    "td:first-child{font-family:monospace;white-space:nowrap;color:var(--fg);}"
    "footer{margin-top:40px;padding-top:10px;border-top:1px solid var(--line);color:var(--dim);"
    "font-size:13px;}"
    "footer a{color:var(--accent);}"
    "footer a:hover,footer a:focus{text-decoration:underline;outline:none;}";

static const char *k_start_script =
    "(function(){"
    "var c=document.getElementById('clock');"
    "function tick(){var d=new Date();"
    "c.innerHTML='<b>'+d.toLocaleTimeString([],{hour:'2-digit',minute:'2-digit'})+'</b>'+"
    "d.toLocaleDateString([],{weekday:'long',day:'numeric',month:'long'});}"
    "if(c){tick();setInterval(tick,10000);}"
    "var f=document.getElementById('search');"
    "if(f){f.addEventListener('submit',function(e){"
    "var q=f.querySelector('input[type=search]').value.trim();e.preventDefault();if(!q)return;"
    "location.href=f.getAttribute('data-pattern').replace('%s',encodeURIComponent(q));});}"
    "})();";

static int wanted(char **sections, const char *name) {
  for (int i = 0; sections && sections[i]; i++) {
    if (strcmp(sections[i], name) == 0) {
      return 1;
    }
  }
  return 0;
}

static void clock_html(GString *html) {
  GDateTime *now = g_date_time_new_now_local();
  char *date = g_date_time_format(now, "%A %e %B");
  char *clock = g_date_time_format(now, "%H:%M");
  g_string_append_printf(html, "<div id=\"clock\"><b>%s</b>%s</div>", clock ? clock : "",
                         date ? date : "");
  g_free(date);
  g_free(clock);
  g_date_time_unref(now);
}

static void sections_html(GString *html, GPtrArray **sites) {
  const char *setting = spider_setting_get("start.sections", NULL);
  char **sections = g_strsplit_set(setting ? setting : "", " ,", -1);
  int sites_done = 0;
  for (int i = 0; sections[i]; i++) {
    const char *name = sections[i];
    if (strcmp(name, "search") == 0) {
      search_form(html);
    } else if (strcmp(name, "bookmarks") == 0) {
      section_bookmarks(html);
    } else if (strcmp(name, "frequent") == 0 || strcmp(name, "recent") == 0) {
      if (sites_done) {
        continue;
      }
      sites_done = 1;
      if (!*sites) {
        *sites = load_sites();
      }
      int both = wanted(sections, "frequent") && wanted(sections, "recent");
      if (both) {
        g_string_append(html, "<div class=\"columns\">");
      }
      if (wanted(sections, "frequent")) {
        section_sites(html, *sites, "Most visited", by_count, 2);
      }
      if (wanted(sections, "recent")) {
        section_sites(html, *sites, "Recently visited", by_last, 1);
      }
      if (both) {
        g_string_append(html, "</div>");
      }
    } else if (strcmp(name, "quickmarks") == 0) {
      section_quickmarks(html);
    } else if (strcmp(name, "keys") == 0) {
      section_keys(html);
    }
  }
  g_strfreev(sections);
}

static int placeholder_html(GString *html, const char *name, const char *logo_uri,
                            GPtrArray **sites) {
  if (strcmp(name, "palette") == 0 || strcmp(name, "style") == 0) {
    char *palette = spider_page_palette_css();
    g_string_append(html, palette);
    g_free(palette);
    if (strcmp(name, "style") == 0) {
      g_string_append(html, k_start_style);
    }
  } else if (strcmp(name, "script") == 0) {
    g_string_append(html, k_start_script);
  } else if (strcmp(name, "sections") == 0) {
    sections_html(html, sites);
  } else if (strcmp(name, "search") == 0) {
    search_form(html);
  } else if (strcmp(name, "bookmarks") == 0) {
    section_bookmarks(html);
  } else if (strcmp(name, "frequent") == 0 || strcmp(name, "recent") == 0) {
    if (!*sites) {
      *sites = load_sites();
    }
    if (strcmp(name, "frequent") == 0) {
      section_sites(html, *sites, "Most visited", by_count, 2);
    } else {
      section_sites(html, *sites, "Recently visited", by_last, 1);
    }
  } else if (strcmp(name, "quickmarks") == 0) {
    section_quickmarks(html);
  } else if (strcmp(name, "keys") == 0) {
    section_keys(html);
  } else if (strcmp(name, "clock") == 0) {
    clock_html(html);
  } else if (strcmp(name, "logo") == 0) {
    escape_into(html, logo_uri ? logo_uri : "");
  } else if (strcmp(name, "version") == 0) {
    escape_into(html, SPIDER_VERSION_STRING);
  } else if (strcmp(name, "donate") == 0) {
    escape_into(html, SPIDER_DONATE_URL);
  } else {
    return 0;
  }
  return 1;
}

char *spider_startpage_template_path(void) {
  const char *setting = spider_setting_get("start.page", NULL);
  char *path = NULL;
  if (setting && setting[0]) {
    path = setting[0] == '~' ? g_build_filename(g_get_home_dir(), setting + 1, NULL)
                             : g_strdup(setting);
  } else {
    path = g_build_filename(g_get_user_config_dir(), "spider", "startpage.html", NULL);
  }
  if (!g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
    if (setting && setting[0]) {
      static char warned[1024];
      if (strcmp(warned, path) != 0) {
        snprintf(warned, sizeof(warned), "%s", path);
        spider_message(SPIDER_MSG_WARNING, "start.page: no file at %s; using the built-in page",
                       path);
      }
    }
    g_free(path);
    return NULL;
  }
  return path;
}

static char *template_html(const char *path, const char *logo_uri) {
  char *text = NULL;
  if (!g_file_get_contents(path, &text, NULL, NULL)) {
    return NULL;
  }
  GString *html = g_string_new("");
  GPtrArray *sites = NULL;
  const char *p = text;
  while (*p) {
    const char *open = strstr(p, "{{");
    const char *close = open ? strstr(open + 2, "}}") : NULL;
    if (!open || !close || close - open > 40) {
      if (!open || !close) {
        g_string_append(html, p);
        break;
      }
      g_string_append_len(html, p, open + 2 - p);
      p = open + 2;
      continue;
    }
    g_string_append_len(html, p, open - p);
    char *name = g_strstrip(g_strndup(open + 2, (gsize)(close - open - 2)));
    if (!placeholder_html(html, name, logo_uri, &sites)) {
      g_string_append_len(html, open, close + 2 - open);
    }
    g_free(name);
    p = close + 2;
  }
  g_free(text);
  if (sites) {
    g_ptr_array_free(sites, TRUE);
  }
  char *dir = g_path_get_dirname(path);
  char *dir_uri = g_filename_to_uri(dir, NULL, NULL);
  g_free(dir);
  char *base = g_strdup_printf("<base href=\"%s/\">", dir_uri ? dir_uri : "");
  g_free(dir_uri);
  char *head = strstr(html->str, "<head");
  char *head_end = head ? strchr(head, '>') : NULL;
  if (head_end) {
    g_string_insert(html, (gssize)(head_end + 1 - html->str), base);
  } else {
    g_string_prepend(html, base);
  }
  g_free(base);
  return g_string_free(html, FALSE);
}

char *spider_startpage_html(const char *logo_uri) {
  char *custom = spider_startpage_template_path();
  if (custom) {
    char *html = template_html(custom, logo_uri);
    g_free(custom);
    if (html) {
      return html;
    }
  }
  GString *html = g_string_new("<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
                               "<title>spider</title><style>");
  GPtrArray *sites = NULL;
  placeholder_html(html, "style", logo_uri, &sites);
  g_string_append(html, "</style></head><body><header>");
  if (logo_uri) {
    g_string_append(html, "<img src=\"");
    escape_into(html, logo_uri);
    g_string_append(html, "\" alt=\"\">");
  }
  g_string_append(html, "<h1>spider</h1>");
  clock_html(html);
  g_string_append(html, "</header>");
  sections_html(html, &sites);
  if (sites) {
    g_ptr_array_free(sites, TRUE);
  }
  g_string_append_printf(html,
                         "<footer>spider %s &middot; free software. If it's useful to you, "
                         "<a href=\"%s\">support spider on Ko-fi</a>.</footer>",
                         SPIDER_VERSION_STRING, SPIDER_DONATE_URL);
  g_string_append(html, "<script>");
  g_string_append(html, k_start_script);
  g_string_append(html, "</script></body></html>");
  return g_string_free(html, FALSE);
}

static const char k_starter_template[] =
    "<!DOCTYPE html>\n"
    "<html>\n"
    "<head>\n"
    "  <meta charset=\"utf-8\">\n"
    "  <title>spider</title>\n"
    "  <!-- This is your start page. spider replaces a piece's name written in double curly\n"
    "       braces each time it opens a new tab. Below, \"style\" is spider's own start page\n"
    "       style, with your theme's colors as CSS variables: var(--bg) var(--panel)\n"
    "       var(--line) var(--fg) var(--dim) var(--accent). Use \"palette\" instead to get\n"
    "       only the variables and style everything yourself. Files next to this one\n"
    "       (pictures, CSS) can be linked by their name. -->\n"
    "  <style>\n"
    "    {{style}}\n"
    "    h1 { color: var(--accent); }\n"
    "  </style>\n"
    "</head>\n"
    "<body>\n"
    "  <header>\n"
    "    <img src=\"{{logo}}\" alt=\"\">\n"
    "    <h1>spider</h1>\n"
    "    {{clock}}\n"
    "  </header>\n"
    "  <!-- Pieces: search, bookmarks, frequent, recent, quickmarks, keys, sections (all of\n"
    "       them, in the order of the start.sections setting), clock, logo, version, donate\n"
    "       (the address of spider's Ko-fi page) and script (keeps the clock and the search\n"
    "       box working). Delete this file, or run\n"
    "       :set start.page \"\", to go back to the built-in page. -->\n"
    "  {{search}}\n"
    "  {{bookmarks}}\n"
    "  <div class=\"columns\">{{frequent}}{{recent}}</div>\n"
    "  <footer>spider {{version}} &middot; <a href=\"{{donate}}\">support spider on Ko-fi</a></footer>\n"
    "  <script>{{script}}</script>\n"
    "</body>\n"
    "</html>\n";

const char *spider_startpage_starter(void) {
  return k_starter_template;
}
