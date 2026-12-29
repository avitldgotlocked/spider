#include "spider.h"

#include <stdatomic.h>
#include <string.h>

#include "include/capi/cef_jsdialog_handler_capi.h"

static const char k_watch_script[] =
    "(function(){if(window.__spiderWatch)return;window.__spiderWatch=1;"
    "var edited=[],dirty=0;"
    "function searchy(el){var n=' '+[el.name,el.id,el.getAttribute('aria-label'),"
    "el.getAttribute('role'),el.getAttribute('placeholder'),el.type].join(' ').toLowerCase()+' ';"
    "if(/search|query|combobox|searchbox| q /.test(n))return true;"
    "var f=el.form||(el.closest&&el.closest('form,[role=search]'));"
    "return !!f&&/search/i.test((f.getAttribute('role')||'')+' '+(f.getAttribute('action')||''));}"
    "function changed(el){if(!el.isConnected)return false;"
    "if(el.isContentEditable)return (el.textContent||'').trim().length>0;"
    "if((el.type||'').toLowerCase()==='file')return !!(el.files&&el.files.length);"
    "return el.value!==el.defaultValue&&el.value.trim().length>0;}"
    "function report(){var d=edited.some(changed)?1:0;"
    "if(d!==dirty){dirty=d;console.log('spider:dirty\\t'+d);}}"
    "var skip=['password','search','hidden','submit','button','image','reset','range','color',"
    "'checkbox','radio'];"
    "function track(e){var el=e.target;if(!el||el.nodeType!==1)return;"
    "var t=(el.type||'').toLowerCase(),tag=el.tagName;"
    "if(!(tag==='TEXTAREA'||el.isContentEditable||(tag==='INPUT'&&skip.indexOf(t)<0)))return;"
    "if(t!=='file'&&searchy(el))return;"
    "if(tag==='INPUT'&&el.form&&el.form.querySelector('input[type=password]'))return;"
    "if(edited.indexOf(el)<0)edited.push(el);report();}"
    "document.addEventListener('input',track,true);document.addEventListener('change',track,true);"
    "document.addEventListener('submit',function(){edited=[];report();},true);"
    "document.addEventListener('reset',function(){setTimeout(report,0);},true);"
    "var asked={},okVideo=false,told={};"
    "function codec(t){t=String(t||'').toLowerCase();"
    "if(/hvc1|hev1|hevc/.test(t))return 'HEVC';"
    "if(/avc1|avc3|h264/.test(t))return 'H.264';"
    "if(/mp4a|aac/.test(t)&&!/opus|vorbis|flac/.test(t))return 'AAC';return null;}"
    "function tell(n){if(!n||told[n])return;told[n]=1;console.log('spider:codec\\t'+n);}"
    "var MS=window.MediaSource;"
    "if(MS&&MS.isTypeSupported&&window.Proxy){"
    "MS.isTypeSupported=new Proxy(MS.isTypeSupported,{apply:function(t,s,a){"
    "var r=Reflect.apply(t,s,a),tp=String(a[0]||'');"
    "if(r&&/^video\\//i.test(tp))okVideo=true;"
    "if(!r){var n=codec(tp);if(n&&!asked[n]){asked[n]=1;setTimeout(function(){"
    "if(!okVideo&&document.querySelector('video'))tell(n);},3000);}}return r;}});"
    "var add=MS.prototype.addSourceBuffer;if(add)MS.prototype.addSourceBuffer=new Proxy(add,{"
    "apply:function(t,s,a){try{return Reflect.apply(t,s,a);}catch(e){tell(codec(a[0]));"
    "throw e;}}});}"
    "document.addEventListener('error',function(e){var v=e.target;"
    "if(!v||!window.HTMLMediaElement||!(v instanceof HTMLMediaElement))return;"
    "if(v.error&&v.error.code===4){var src=String(v.currentSrc||v.src||'');"
    "tell(/\\.m3u8/i.test(src)?'HLS':(codec(src)||'H.264'));}},true);"
    "})();";

const char *spider_page_watch_script(void) {
  return k_watch_script;
}

static void url_without_fragment(const char *url, char *out, size_t len) {
  snprintf(out, len, "%s", url ? url : "");
  char *hash = strchr(out, '#');
  if (hash) {
    *hash = '\0';
  }
}

void spider_page_state_url_changed(spider_client_t *client, const char *old_url,
                                   const char *new_url) {
  char a[2048];
  char b[2048];
  url_without_fragment(old_url, a, sizeof(a));
  url_without_fragment(new_url, b, sizeof(b));
  if (strcmp(a, b) != 0) {
    client->dirty_frames = 0;
    client->codec_warned = 0;
  }
}

int spider_page_state_message(spider_client_t *client, const char *message) {
  if (g_str_has_prefix(message, "spider:dirty\t")) {
    if (client) {
      client->dirty_frames += message[13] == '1' ? 1 : -1;
      if (client->dirty_frames < 0) {
        client->dirty_frames = 0;
      }
    }
    return 1;
  }
  if (!g_str_has_prefix(message, "spider:codec\t")) {
    return 0;
  }
  const char *name = message + strlen("spider:codec\t");
  if (!client || client->codec_warned) {
    return 1;
  }
  client->codec_warned = 1;
  char text[256];
  if (strcmp(name, "AAC") == 0) {
    snprintf(text, sizeof(text), "this video's sound is AAC, which spider can't play");
  } else if (strcmp(name, "HLS") == 0) {
    snprintf(text, sizeof(text),
             "this video is a stream spider can't play (usually H.264 video and AAC sound)");
  } else {
    snprintf(text, sizeof(text), "this video uses %s, which spider can't play", name);
  }
  spider_message(SPIDER_MSG_WARNING, "%s: %s", text, client->url ? client->url : "");
  if (client == spider_tab_active()) {
    spider_ui_flash(text);
  }
  return 1;
}

static int g_close_tab = 0;
static int g_quit_confirmed = 0;

int spider_page_ask_close(spider_client_t *client) {
  if (!client || client->dirty_frames <= 0 || client->force_unload) {
    return 0;
  }
  g_close_tab = client->id;
  spider_ui_confirm("close-tab",
                    "this tab has text or files you haven't saved or sent. Close it anyway? y/n");
  return 1;
}

void spider_page_close_answer(int yes) {
  spider_client_t *client = spider_tab_by_id(g_close_tab);
  g_close_tab = 0;
  if (yes && client) {
    client->force_unload = 1;
    spider_tab_close_forced(client);
  }
}

int spider_page_ask_quit(void) {
  if (g_quit_confirmed) {
    return 0;
  }
  int dirty = 0;
  for (int i = 0; i < spider_tab_count(); i++) {
    spider_client_t *tab = spider_tab_at(i);
    if (tab && tab->dirty_frames > 0) {
      dirty++;
    }
  }
  if (!dirty) {
    return 0;
  }
  char *text = g_strdup_printf("%d %s text or files you haven't saved or sent. Quit anyway? y/n",
                               dirty, dirty == 1 ? "tab has" : "tabs have");
  spider_ui_confirm("quit-unsaved", text);
  g_free(text);
  return 1;
}

void spider_page_quit_answer(int yes) {
  if (yes) {
    g_quit_confirmed = 1;
    spider_request_quit();
  }
}

typedef struct {
  cef_jsdialog_handler_t handler;
  atomic_int refs;
} jsdialog_box;

static jsdialog_box g_dialogs;
static int g_dialogs_ready = 0;
static cef_jsdialog_callback_t *g_unload_callback = NULL;
static int g_unload_tab = 0;

static void CEF_CALLBACK dialogs_add_ref(cef_base_ref_counted_t *base) {
  (void)base;
  atomic_fetch_add(&g_dialogs.refs, 1);
}

static int CEF_CALLBACK dialogs_release(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_fetch_sub(&g_dialogs.refs, 1) == 1;
}

static int CEF_CALLBACK dialogs_has_one(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_dialogs.refs) == 1;
}

static int CEF_CALLBACK dialogs_has_any(cef_base_ref_counted_t *base) {
  (void)base;
  return atomic_load(&g_dialogs.refs) >= 1;
}

static void finish_unload(int yes) {
  cef_jsdialog_callback_t *callback = g_unload_callback;
  spider_client_t *client = spider_tab_by_id(g_unload_tab);
  g_unload_callback = NULL;
  g_unload_tab = 0;
  if (!yes && client && client->closing) {
    client->closing = 0;
  }
  if (callback) {
    callback->cont(callback, yes, NULL);
    callback->base.release(&callback->base);
  }
}

void spider_page_unload_answer(int yes) {
  finish_unload(yes);
}

static int CEF_CALLBACK on_before_unload_dialog(cef_jsdialog_handler_t *self,
                                                cef_browser_t *browser,
                                                const cef_string_t *message_text, int is_reload,
                                                cef_jsdialog_callback_t *callback) {
  (void)self, (void)message_text;
  spider_client_t *client = spider_tab_for_browser(browser);
  if (!callback) {
    return 0;
  }
  if (!client || client->force_unload) {
    callback->cont(callback, 1, NULL);
    return 1;
  }
  if (g_unload_callback) {
    finish_unload(0);
  }
  callback->base.add_ref(&callback->base);
  g_unload_callback = callback;
  g_unload_tab = client->id;
  spider_ui_confirm("unload", client->closing
                                  ? "this page says you have unsaved changes. Close it anyway? y/n"
                              : is_reload
                                  ? "this page says you have unsaved changes. Reload anyway? y/n"
                                  : "this page says you have unsaved changes. Leave it anyway? y/n");
  return 1;
}

static void CEF_CALLBACK on_reset_dialog_state(cef_jsdialog_handler_t *self,
                                               cef_browser_t *browser) {
  (void)self, (void)browser;
}

static void CEF_CALLBACK on_dialog_closed(cef_jsdialog_handler_t *self, cef_browser_t *browser) {
  (void)self, (void)browser;
}

cef_jsdialog_handler_t *spider_jsdialog_handler(void) {
  if (!g_dialogs_ready) {
    g_dialogs_ready = 1;
    memset(&g_dialogs, 0, sizeof(g_dialogs));
    atomic_store(&g_dialogs.refs, 1);
    g_dialogs.handler.base.size = sizeof(cef_jsdialog_handler_t);
    g_dialogs.handler.base.add_ref = dialogs_add_ref;
    g_dialogs.handler.base.release = dialogs_release;
    g_dialogs.handler.base.has_one_ref = dialogs_has_one;
    g_dialogs.handler.base.has_at_least_one_ref = dialogs_has_any;
    g_dialogs.handler.on_before_unload_dialog = on_before_unload_dialog;
    g_dialogs.handler.on_reset_dialog_state = on_reset_dialog_state;
    g_dialogs.handler.on_dialog_closed = on_dialog_closed;
  }
  atomic_fetch_add(&g_dialogs.refs, 1);
  return &g_dialogs.handler;
}
