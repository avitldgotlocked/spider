#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *k_sel_any =
    "a,area,button,input:not([type=hidden]),textarea,select,summary,label,"
    "[contenteditable]:not([contenteditable=false]),[role=button],[role=link],[role=tab],"
    "[role=checkbox],[role=menuitem],[onclick],[tabindex]:not([tabindex='-1'])";
static const char *k_sel_links = "a[href],area[href],[role=link][href]";
static const char *k_sel_inputs =
    "input:not([type=hidden]):not([type=submit]):not([type=button]):not([type=reset])"
    ":not([type=checkbox]):not([type=radio]):not([type=image]):not([type=file]),"
    "textarea,select,[contenteditable]:not([contenteditable=false])";
static const char *k_sel_images = "img";

static const char *k_hint_script =
    "(function(){"
    "var cfg=window.__spiderHintCfg||{};"
    "document.querySelectorAll('.spider-hint').forEach(function(n){n.remove();});"
    "if(cfg.clear){window.__spiderItems=[];return;}"
    "var vw=window.innerWidth,vh=window.innerHeight;"
    "var nodes=[].slice.call(document.querySelectorAll(cfg.sel||'a')).filter(function(el){"
    "var r=el.getBoundingClientRect();"
    "if(r.width<=0||r.height<=0||r.bottom<0||r.right<0||r.top>vh||r.left>vw)return false;"
    "var st=getComputedStyle(el);return st.visibility!=='hidden'&&st.display!=='none';});"
    "var chars=(cfg.chars||'asdfghjkl').split('');var base=chars.length;"
    "if(base<2){chars='asdfghjkl'.split('');base=chars.length;}"
    "var len=1,cap=base;while(cap<nodes.length){len++;cap*=base;}"
    "function label(i){var s='';for(var k=0;k<len;k++){s=chars[i%base]+s;i=Math.floor(i/base);}return s;}"
    "var want=cfg.want||'';var items=[];var shown=0;"
    "nodes.forEach(function(el,i){"
    "var text=label(i);items.push({el:el,label:text});"
    "if(want&&text.indexOf(want)!==0)return;shown++;"
    "var r=el.getBoundingClientRect();"
    "var tag=document.createElement('div');tag.className='spider-hint';"
    "var a=document.createElement('span');a.textContent=text.slice(0,want.length);"
    "a.style.color=cfg.match;tag.appendChild(a);"
    "tag.appendChild(document.createTextNode(text.slice(want.length)));"
    "tag.style.cssText+=';position:absolute;z-index:2147483647;background:'+cfg.bg+';color:'+cfg.fg+"
    "';border:1px solid '+cfg.border+';font:bold 12px '+(cfg.font||'monospace')+';padding:0 3px;line-height:1.3;"
    "text-transform:uppercase;pointer-events:none;';"
    "tag.style.left=Math.max(0,r.left+window.scrollX)+'px';"
    "tag.style.top=Math.max(0,r.top+window.scrollY)+'px';"
    "document.documentElement.appendChild(tag);});"
    "window.__spiderItems=items;"
    "var hit=null;if(want){for(var j=0;j<items.length;j++){if(items[j].label===want){hit=items[j];break;}}}"
    "if(!hit&&cfg.follow){for(var j2=0;j2<items.length;j2++){"
    "if(!want||items[j2].label.indexOf(want)===0){hit=items[j2];break;}}}"
    "if(!hit){console.log('spider:hint\\t'+shown);return;}"
    "document.querySelectorAll('.spider-hint').forEach(function(n){n.remove();});"
    "var el=hit.el,act=cfg.action||'hint';"
    "function clean(u){return String(u||'').replace(/[\\t\\n\\r]/g,' ');}"
    "function done(kind,url){console.log('spider:hint-done\\t'+kind+'\\t'+clean(url));}"
    "var tag=(el.tagName||'').toLowerCase();"
    "var editable=tag==='textarea'||tag==='select'||el.isContentEditable||"
    "(tag==='input'&&!/^(submit|button|reset|checkbox|radio|image|file)$/i.test(el.type||''));"
    "if(act==='hint-image'){done('image',el.currentSrc||el.src);return;}"
    "if(act==='hint-input'||(act==='hint'&&editable)){el.focus();"
    "if(el.select&&tag==='input'){try{el.setSelectionRange(el.value.length,el.value.length);}catch(e){}}"
    "done('input','');return;}"
    "var href=el.href&&typeof el.href==='string'?el.href:(el.getAttribute&&el.getAttribute('href'))||'';"
    "if(act==='hint'){el.focus();el.click();done('click',href);return;}"
    "if(!href){el.click();done('click','');return;}"
    "done('link',href);"
    "})();";

static char g_spawn[1024];

static const char *selector_for(const char *action) {
  if (strcmp(action, "hint-input") == 0) {
    return k_sel_inputs;
  }
  if (strcmp(action, "hint-image") == 0) {
    return k_sel_images;
  }
  if (strcmp(action, "hint") == 0) {
    return k_sel_any;
  }
  return k_sel_links;
}

static char *css_color(const char *name) {
  uint32_t c = spider_setting_color(name);
  return g_strdup_printf("rgba(%u,%u,%u,%.3f)", (c >> 24) & 0xff, (c >> 16) & 0xff,
                         (c >> 8) & 0xff, (double)(c & 0xff) / 255.0);
}

static char *json_string(const char *text) {
  GString *out = g_string_new("\"");
  for (const unsigned char *p = (const unsigned char *)(text ? text : ""); *p; p++) {
    if (*p == '"' || *p == '\\') {
      g_string_append_c(out, '\\');
      g_string_append_c(out, (char)*p);
    } else if (*p < 0x20) {
      g_string_append_printf(out, "\\u%04x", *p);
    } else if (*p == '<') {
      g_string_append(out, "\\u003c");
    } else {
      g_string_append_c(out, (char)*p);
    }
  }
  g_string_append_c(out, '"');
  return g_string_free(out, FALSE);
}

static void run(spider_client_t *client, int follow, int clear) {
  if (!client || !client->browser) {
    return;
  }
  const char *action = spider_ui()->hint_action;
  char *sel = json_string(selector_for(action));
  char *chars = json_string(spider_setting_get("hints.chars", NULL));
  char *want = json_string(spider_ui_hint());
  char *act = json_string(action);
  char *bg = css_color("colors.hints.bg");
  char *fg = css_color("colors.hints.fg");
  char *border = css_color("colors.hints.border");
  char *match = css_color("colors.hints.match.fg");
  char *font = json_string(spider_setting_get("fonts.hints", NULL));
  char *js = g_strdup_printf(
      "window.__spiderHintCfg={sel:%s,chars:%s,want:%s,action:%s,bg:'%s',fg:'%s',"
      "border:'%s',match:'%s',font:%s,follow:%s,clear:%s};%s",
      sel, chars, want, act, bg, fg, border, match, font, follow ? "true" : "false",
      clear ? "true" : "false", k_hint_script);
  g_free(font);
  spider_exec_js(client->browser, js);
  g_free(js);
  g_free(sel);
  g_free(chars);
  g_free(want);
  g_free(act);
  g_free(bg);
  g_free(fg);
  g_free(border);
  g_free(match);
}

void spider_hints_start_action(spider_client_t *client, const char *action) {
  snprintf(spider_ui()->hint_action, sizeof(spider_ui()->hint_action), "%s",
           action && action[0] ? action : "hint");
  spider_ui()->hint[0] = '\0';
  spider_ui_set_mode(SPIDER_MODE_HINTS);
  run(client, 0, 0);
}

void spider_hints_start(spider_client_t *client) {
  spider_hints_start_action(client, "hint");
}

void spider_hints_set_spawn(const char *command) {
  snprintf(g_spawn, sizeof(g_spawn), "%s", command ? command : "");
}

void spider_hints_repaint(spider_client_t *client) {
  run(client, 0, 0);
}

void spider_hints_follow(spider_client_t *client, const char *key) {
  (void)key;
  run(client, 1, 0);
}

void spider_hints_clear(spider_client_t *client) {
  run(client, 0, 1);
}

void spider_hints_style_changed(void) {
  if (spider_ui()->mode == SPIDER_MODE_HINTS) {
    spider_hints_repaint(spider_tab_active());
  }
}

int spider_hint_char_ok(uint32_t ch) {
  const char *chars = spider_setting_get("hints.chars", NULL);
  return ch > 0 && ch < 128 && chars && strchr(chars, (int)ch) != NULL;
}

static void open_in_tab(const char *url, int background, int is_private) {
  char normalized[8192];
  spider_normalize_url(url, normalized, sizeof(normalized));
  spider_client_t *current = spider_tab_active();
  spider_client_t *tab = is_private ? spider_tab_create_private(normalized)
                                    : spider_tab_create(normalized);
  if (background && current && tab) {
    spider_tab_select(spider_tab_index(current));
  }
}

static void finish(spider_client_t *client, const char *kind, const char *url) {
  const char *action = spider_ui()->hint_action;
  spider_lua_emit3("hint_followed", client, kind, url, action, NULL);
  int rapid = strcmp(action, "hint-rapid") == 0;
  if (!rapid) {
    spider_ui_set_mode(SPIDER_MODE_NORMAL);
  }
  if (strcmp(kind, "none") == 0) {
    spider_ui_flash("no match");
    return;
  }
  if (strcmp(kind, "input") == 0) {
    spider_ui_set_mode(SPIDER_MODE_INSERT);
    return;
  }
  if (strcmp(kind, "click") == 0 && strcmp(action, "hint") == 0) {
    return;
  }
  if (!url || !url[0]) {
    spider_ui_flash("no URL");
    return;
  }
  if (strcmp(action, "hint-yank") == 0) {
    SDL_SetClipboardText(url);
    spider_ui_flash("copied");
  } else if (strcmp(action, "hint-yank-primary") == 0) {
    SDL_SetPrimarySelectionText(url);
    spider_ui_flash("copied to primary");
  } else if (strcmp(action, "hint-download") == 0) {
    spider_download_url(client, url);
  } else if (strcmp(action, "hint-tab") == 0 || strcmp(action, "hint-image") == 0) {
    open_in_tab(url, 0, 0);
  } else if (strcmp(action, "hint-background") == 0) {
    open_in_tab(url, 1, 0);
  } else if (strcmp(action, "hint-private") == 0) {
    open_in_tab(url, 0, 1);
  } else if (rapid) {
    open_in_tab(url, 1, 0);
    spider_ui()->hint[0] = '\0';
    spider_ui_refresh();
    spider_hints_repaint(client);
  } else if (strcmp(action, "hint-spawn") == 0) {
    GString *line = g_string_new("");
    const char *p = g_spawn;
    const char *at;
    int substituted = 0;
    while ((at = strstr(p, "{hint-url}")) != NULL) {
      g_string_append_len(line, p, at - p);
      g_string_append(line, url);
      p = at + strlen("{hint-url}");
      substituted = 1;
    }
    g_string_append(line, p);
    if (!substituted) {
      g_string_append_printf(line, " %s", url);
    }
    char *full = g_strdup_printf("spawn %s", line->str);
    spider_run_command(client, full);
    g_free(full);
    g_string_free(line, TRUE);
  } else if (client) {
    spider_open_url(client, url);
  }
}

int spider_hints_message(spider_client_t *client, const char *message) {
  if (g_str_has_prefix(message, "spider:hint\t")) {
    if (spider_ui()->mode != SPIDER_MODE_HINTS) {
      return 1;
    }
    int shown = atoi(message + strlen("spider:hint\t"));
    if (shown == 0) {
      if (spider_ui_hint()[0]) {
        spider_ui_hint_back();
        spider_ui_flash("no match");
      } else {
        spider_ui_set_mode(SPIDER_MODE_NORMAL);
        spider_ui_flash("no hints");
      }
    }
    return 1;
  }
  if (g_str_has_prefix(message, "spider:hint-done\t")) {
    if (spider_ui()->mode != SPIDER_MODE_HINTS) {
      return 1;
    }
    char *copy = g_strdup(message + strlen("spider:hint-done\t"));
    char *url = strchr(copy, '\t');
    if (url) {
      *url++ = '\0';
    }
    finish(client, copy, url ? url : "");
    g_free(copy);
    return 1;
  }
  return 0;
}
