#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *k_caret_lib =
    "window.__spiderCaret=window.__spiderCaret||{visual:false,line:false};"
    "window.__spiderCaretMark=function(){"
    "var s=window.getSelection(),m=document.getElementById('__spider_caret');"
    "if(!m){m=document.createElement('div');m.id='__spider_caret';"
    "m.style.cssText='position:absolute;z-index:2147483647;width:2px;background:#ffd700;"
    "pointer-events:none;';document.documentElement.appendChild(m);}"
    "if(!s.rangeCount){m.style.display='none';return;}"
    "var r=document.createRange();"
    "try{r.setStart(s.focusNode,s.focusOffset);r.collapse(true);}catch(e){return;}"
    "var b=r.getClientRects()[0]||(s.focusNode.parentElement||document.body).getBoundingClientRect();"
    "m.style.display='block';m.style.left=(b.left+window.scrollX)+'px';"
    "m.style.top=(b.top+window.scrollY)+'px';m.style.height=Math.max(12,b.height)+'px';"
    "if(b.top<0||b.bottom>window.innerHeight){window.scrollBy(0,b.top-window.innerHeight/3);}"
    "};";

static void exec(spider_client_t *client, const char *body) {
  if (!client || !client->browser) {
    return;
  }
  char *js = g_strdup_printf("(function(){%s%s})();", k_caret_lib, body);
  spider_exec_js(client->browser, js);
  g_free(js);
}

void spider_caret_enter(spider_client_t *client, int line) {
  spider_ui_set_mode(SPIDER_MODE_CARET);
  char body[1024];
  snprintf(body, sizeof(body),
           "var c=window.__spiderCaret;c.visual=%s;c.line=%s;"
           "var s=window.getSelection();"
           "var inview=false;if(s.rangeCount){var b=s.getRangeAt(0).getBoundingClientRect();"
           "inview=b.bottom>0&&b.top<window.innerHeight;}"
           "if(!inview){var r=null;for(var y=10;y<window.innerHeight&&!r;y+=20){"
           "for(var x=10;x<window.innerWidth/2&&!r;x+=40){"
           "var p=document.caretRangeFromPoint(x,y);"
           "if(p&&p.startContainer.nodeType===3&&p.startContainer.textContent.trim())r=p;}}"
           "if(!r){r=document.createRange();r.setStart(document.body||document.documentElement,0);}"
           "s.removeAllRanges();r.collapse(true);s.addRange(r);}"
           "else if(!c.visual){s.collapseToStart();}"
           "if(c.line){s.modify('move','backward','lineboundary');"
           "s.modify('extend','forward','lineboundary');}"
           "window.__spiderCaretMark();",
           line ? "true" : "false", line ? "true" : "false");
  exec(client, body);
}

void spider_caret_leave(spider_client_t *client) {
  exec(client, "var m=document.getElementById('__spider_caret');if(m)m.remove();"
               "window.__spiderCaret={visual:false,line:false};");
}

static int valid_word(const char *w, const char *const *allowed) {
  for (int i = 0; allowed[i]; i++) {
    if (strcmp(w, allowed[i]) == 0) {
      return 1;
    }
  }
  return 0;
}

void spider_caret_move(spider_client_t *client, const char *direction, const char *granularity,
                       int count) {
  static const char *const dirs[] = {"forward", "backward", "left", "right", NULL};
  static const char *const grans[] = {"character", "word",      "sentence",
                                      "line",      "paragraph", "lineboundary",
                                      "sentenceboundary", "paragraphboundary",
                                      "documentboundary", NULL};
  if (!direction || !granularity || !valid_word(direction, dirs) ||
      !valid_word(granularity, grans)) {
    spider_ui_flash("caret-move forward|backward|left|right GRANULARITY");
    return;
  }
  char body[768];
  snprintf(body, sizeof(body),
           "var c=window.__spiderCaret,s=window.getSelection();"
           "for(var i=0;i<%d;i++){s.modify(c.visual?'extend':'move','%s','%s');}"
           "if(c.visual&&c.line){s.modify('extend','%s','lineboundary');}"
           "window.__spiderCaretMark();",
           count > 0 ? count : 1, direction, granularity,
           strcmp(direction, "backward") == 0 || strcmp(direction, "left") == 0 ? "backward"
                                                                                : "forward");
  exec(client, body);
}

void spider_caret_toggle(spider_client_t *client, int line) {
  char body[512];
  snprintf(body, sizeof(body),
           "var c=window.__spiderCaret,s=window.getSelection();"
           "if(c.visual&&c.line==%s){c.visual=false;c.line=false;"
           "if(s.rangeCount)s.collapse(s.focusNode,s.focusOffset);}"
           "else{c.visual=true;c.line=%s;"
           "if(c.line){s.modify('move','backward','lineboundary');"
           "s.modify('extend','forward','lineboundary');}}"
           "window.__spiderCaretMark();",
           line ? "true" : "false", line ? "true" : "false");
  exec(client, body);
}

void spider_caret_swap(spider_client_t *client) {
  exec(client, "var s=window.getSelection();if(!s.rangeCount)return;"
               "s.setBaseAndExtent(s.focusNode,s.focusOffset,s.anchorNode,s.anchorOffset);"
               "window.__spiderCaretMark();");
}

void spider_caret_yank(spider_client_t *client, int primary) {
  char body[512];
  snprintf(body, sizeof(body),
           "var t=String(window.getSelection());"
           "console.log('spider:yank\\t%d\\t'+encodeURIComponent(t));",
           primary ? 1 : 0);
  exec(client, body);
}

void spider_caret_follow(spider_client_t *client) {
  exec(client, "var s=window.getSelection();if(!s.rangeCount)return;"
               "var n=s.focusNode;n=n&&n.nodeType===3?n.parentElement:n;"
               "var a=n&&n.closest?n.closest('a,button,[role=link],[role=button]'):null;"
               "if(a){a.click();console.log('spider:caret-followed');}");
}

int spider_caret_message(spider_client_t *client, const char *message) {
  (void)client;
  if (g_str_has_prefix(message, "spider:yank\t")) {
    const char *rest = message + strlen("spider:yank\t");
    int primary = rest[0] == '1';
    const char *encoded = strchr(rest, '\t');
    char *text = encoded ? g_uri_unescape_string(encoded + 1, NULL) : NULL;
    if (!text || !text[0]) {
      spider_ui_flash("nothing selected");
    } else {
      if (primary) {
        SDL_SetPrimarySelectionText(text);
      } else {
        SDL_SetClipboardText(text);
      }
      char msg[96];
      snprintf(msg, sizeof(msg), "copied %ld characters%s", (long)g_utf8_strlen(text, -1),
               primary ? " to primary" : "");
      spider_ui_flash(msg);
      if (spider_ui()->mode == SPIDER_MODE_CARET) {
        spider_leave_mode(client);
      }
    }
    g_free(text);
    return 1;
  }
  if (strcmp(message, "spider:caret-followed") == 0) {
    if (spider_ui()->mode == SPIDER_MODE_CARET) {
      spider_ui_set_mode(SPIDER_MODE_NORMAL);
    }
    return 1;
  }
  return 0;
}
