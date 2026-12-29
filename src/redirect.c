#include "spider.h"

#include <string.h>

#include "include/internal/cef_types.h"

#define SPIDER_CLICK_WINDOW_MS 3000

typedef struct {
  int active;
  int tab_id;
  int popup;
  int private_tab;
  char *url;
  char *from;
  int more;
} pending_t;

static pending_t g_pending;

static long long now_ms(void) {
  return g_get_monotonic_time() / 1000;
}

static int is_web(const char *url) {
  return url && (g_str_has_prefix(url, "http://") || g_str_has_prefix(url, "https://"));
}

const char *spider_site_of(const char *host) {
  if (!host || !host[0]) {
    return "";
  }
  if (strchr(host, ':') || strspn(host, "0123456789.") == strlen(host)) {
    return host;
  }
  const char *last = strrchr(host, '.');
  if (!last || last == host) {
    return host;
  }
  const char *second = last;
  while (second > host && second[-1] != '.') {
    second--;
  }
  if (second == host) {
    return host;
  }
  size_t tld = strlen(last + 1);
  size_t label = (size_t)(last - second);
  if (tld == 2 && label <= 3) {
    const char *third = second - 1;
    while (third > host && third[-1] != '.') {
      third--;
    }
    return third;
  }
  return second;
}

int spider_same_site(const char *a, const char *b) {
  return g_ascii_strcasecmp(spider_site_of(a), spider_site_of(b)) == 0;
}

const char *spider_guard_click_script(void) {
  return "(function(){if(window.__spiderClicks)return;window.__spiderClicks=1;"
         "function hidden(a){var r=a.getBoundingClientRect(),st=getComputedStyle(a);"
         "if(Number(st.opacity)<0.1||st.visibility==='hidden')return true;"
         "var empty=!(a.textContent||'').trim()&&!a.querySelector('img,svg,video,picture,canvas');"
         "return empty&&r.width*r.height>0.3*innerWidth*innerHeight;}"
         "function kind(t){if(!t||!t.closest)return 'o\\t';var a=t.closest('a[href]');"
         "if(a)return hidden(a)?'o\\t':'l\\t'+a.href;"
         "return t.closest('button,input,select,textarea,label,summary,[role=button],"
         "[role=link],[role=menuitem],[role=tab],[contenteditable]')?'c\\t':'o\\t';}"
         "function note(e){console.log('spider:click\\t'+kind(e.target));}"
         "window.addEventListener('pointerdown',note,true);"
         "window.addEventListener('click',note,true);"
         "window.addEventListener('auxclick',note,true);"
         "window.addEventListener('keydown',function(e){if(e.key==='Enter')"
         "console.log('spider:click\\t'+kind(document.activeElement));},true);"
         "var open=window.open;if(typeof open==='function'&&window.Proxy){"
         "window.open=new Proxy(open,{apply:function(t,self,a){var w=Reflect.apply(t,self,a);"
         "if(w)return w;var f={closed:false,opener:window,name:'',close:function(){f.closed=true;},"
         "focus:function(){},blur:function(){},postMessage:function(){},"
         "addEventListener:function(){},removeEventListener:function(){},"
         "document:{write:function(){},writeln:function(){},open:function(){},close:function(){},"
         "body:null},location:{href:'about:blank',assign:function(){},replace:function(){},"
         "reload:function(){}}};return f;}});}})();";
}

int spider_guard_click_message(spider_client_t *client, const char *message) {
  if (!g_str_has_prefix(message, "spider:click\t")) {
    return 0;
  }
  if (!client) {
    return 1;
  }
  const char *rest = message + strlen("spider:click\t");
  const char *tab = strchr(rest, '\t');
  client->click_kind = rest[0] == 'l' ? SPIDER_CLICK_LINK
                       : rest[0] == 'c' ? SPIDER_CLICK_CONTROL
                                        : SPIDER_CLICK_OTHER;
  g_free(client->click_href);
  client->click_href = g_strdup(tab ? tab + 1 : "");
  client->click_at = now_ms();
  return 1;
}

static const char *policy(const char *host) {
  const char *v = spider_setting_get("redirects", host && host[0] ? host : NULL);
  return v && v[0] ? v : "ask";
}

static int click_allows(spider_client_t *client, const char *target_host, int user_gesture) {
  if (!client->click_at || now_ms() - client->click_at > SPIDER_CLICK_WINDOW_MS) {
    return -1;
  }
  (void)user_gesture;
  if (client->click_kind == SPIDER_CLICK_LINK) {
    char link_host[256];
    spider_url_host(client->click_href, link_host, sizeof(link_host));
    return link_host[0] && spider_same_site(link_host, target_host);
  }
  return 0;
}

static void ask(spider_client_t *client, const char *url, const char *from, int popup) {
  if (strcmp(policy(from), "block") == 0) {
    spider_message(SPIDER_MSG_INFO, "blocked a redirect from %s to %s", from, url);
    spider_ui_flash("blocked a redirect");
    return;
  }
  if (g_pending.active) {
    g_pending.more++;
    char msg[160];
    snprintf(msg, sizeof(msg), "blocked another redirect from %s", from);
    spider_message(SPIDER_MSG_INFO, "%s: %s", msg, url);
    return;
  }
  g_pending.active = 1;
  g_pending.tab_id = client ? client->id : 0;
  g_pending.private_tab = client && client->is_private;
  g_pending.popup = popup;
  g_pending.url = g_strdup(url);
  g_pending.from = g_strdup(from);
  g_pending.more = 0;
  char target[256];
  spider_url_host(url, target, sizeof(target));
  spider_message(SPIDER_MSG_INFO, "redirect guard: %s tried to %s %s", from,
                 popup ? "open" : "go to", url);
  char *question = g_strdup_printf("%s wants to %s %s. Allow? y/n, a = always allow, "
                                   "b = always block for %s",
                                   from, popup ? "open a tab with" : "send you to",
                                   target[0] ? target : url, from);
  spider_ui_confirm("redirect", question);
  g_free(question);
}

void spider_guard_answer(int answer) {
  if (!g_pending.active) {
    return;
  }
  char *url = g_pending.url;
  char *from = g_pending.from;
  int popup = g_pending.popup;
  int private_tab = g_pending.private_tab;
  spider_client_t *client = spider_tab_by_id(g_pending.tab_id);
  memset(&g_pending, 0, sizeof(g_pending));
  if (answer >= 2) {
    spider_setting_set("redirects", from, answer == 2 ? "allow" : "block", SPIDER_LAYER_SAVED);
    spider_config_save();
    char msg[300];
    snprintf(msg, sizeof(msg), "redirects from %s are %s from now on", from,
             answer == 2 ? "allowed" : "blocked");
    spider_ui_flash(msg);
  }
  if (answer == 1 || answer == 2) {
    if (popup || !client) {
      if (private_tab) {
        spider_tab_create_private(url);
      } else {
        spider_tab_create(url);
      }
    } else {
      spider_open_url(client, url);
    }
  }
  g_free(url);
  g_free(from);
}

int spider_guard_navigation(spider_client_t *client, const char *url, int user_gesture,
                            int is_redirect, unsigned int transition) {
  if (!client || !client->first_load_done || !is_web(url) || !is_web(client->url)) {
    return 0;
  }
  if (transition & (TT_FORWARD_BACK_FLAG | TT_DIRECT_LOAD_FLAG)) {
    return 0;
  }
  if ((transition & TT_SOURCE_MASK) == TT_RELOAD) {
    return 0;
  }
  char from[256];
  char target[256];
  spider_url_host(client->url, from, sizeof(from));
  spider_url_host(url, target, sizeof(target));
  int verdict = target[0] ? click_allows(client, target, user_gesture) : 0;
  if (verdict != 1 && spider_adblock_blocks_document(url, client->url)) {
    spider_message(SPIDER_MSG_INFO, "blocked a redirect to an ad site: %s", url);
    spider_ui_flash("blocked a redirect to an ad site");
    return 1;
  }
  if (is_redirect || !from[0] || !target[0] || spider_same_site(from, target) ||
      strcmp(policy(from), "allow") == 0 || verdict == 1) {
    return 0;
  }
  if (verdict < 0) {
    if (user_gesture) {
      return 0;
    }
  } else if ((transition & TT_SOURCE_MASK) == TT_FORM_SUBMIT && user_gesture) {
    return 0;
  }
  ask(client, url, from, 0);
  return 1;
}

int spider_guard_popup(spider_client_t *opener, const char *url, int user_gesture) {
  const char *opener_url = opener ? opener->url : NULL;
  if (is_web(url) && spider_adblock_blocks_popup(url, opener_url)) {
    spider_message(SPIDER_MSG_INFO, "blocked a popup ad: %s", url);
    spider_ui_flash("blocked a popup ad");
    return 1;
  }
  if (!opener || !is_web(opener_url)) {
    return 0;
  }
  char from[256];
  char target[256];
  spider_url_host(opener_url, from, sizeof(from));
  spider_url_host(url, target, sizeof(target));
  if (!from[0] || strcmp(policy(from), "allow") == 0 ||
      (target[0] && spider_same_site(from, target))) {
    return 0;
  }
  if (click_allows(opener, target, user_gesture) == 1) {
    return 0;
  }
  ask(opener, url, from, 1);
  return 1;
}
