#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lua_internal.h"

static char g_page_uri[4096];
static guint g_refresh = 0;

void spider_settings_page_load(void) {
  char *path = spider_settings_file_path();
  spider_settings_begin_load();
  int ok = 1;
  if (g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
    ok = spider_lua_run_file(path);
  }
  spider_settings_end_load(ok);
  if (!ok) {
    spider_message(SPIDER_MSG_ERROR,
                   "%s has an error, so spider won't save settings into it until it's fixed "
                   "(see the message above, then :config-source)",
                   path);
  }
  g_free(path);
}

static void json_field(GString *out, const char *key, const char *value) {
  char *quoted = spider_json_string(value ? value : "");
  g_string_append_printf(out, "\"%s\":%s,", key, quoted);
  g_free(quoted);
}

static void close_object(GString *out) {
  if (out->len && out->str[out->len - 1] == ',') {
    g_string_truncate(out, out->len - 1);
  }
  g_string_append(out, "},");
}

static void close_array(GString *out) {
  if (out->len && out->str[out->len - 1] == ',') {
    g_string_truncate(out, out->len - 1);
  }
  g_string_append(out, "],");
}

static char *page_data(void) {
  GString *out = g_string_new("{\"settings\":[");
  const char *names[1024];
  int n = spider_settings_matching("", names, 1024);
  for (int i = 0; i < n && i < 1024; i++) {
    spider_setting_info_t info;
    if (!spider_setting_info(names[i], &info)) {
      continue;
    }
    g_string_append_c(out, '{');
    json_field(out, "name", info.name);
    json_field(out, "type", info.type);
    json_field(out, "value", spider_setting_get(info.name, NULL));
    json_field(out, "def", info.def);
    json_field(out, "choices", info.choices);
    json_field(out, "help", info.help);
    g_string_append_printf(out, "\"perHost\":%s,\"restart\":%s,\"plugin\":%s,",
                           (info.flags & SPIDER_SETTING_PER_HOST) ? "true" : "false",
                           (info.flags & SPIDER_SETTING_RESTART) ? "true" : "false",
                           (info.flags & SPIDER_SETTING_USER) ? "true" : "false");
    close_object(out);
  }
  close_array(out);
  g_string_append(out, "\"engines\":[");
  GPtrArray *engines = spider_search_engine_names();
  for (guint i = 0; i < engines->len; i++) {
    const char *name = g_ptr_array_index(engines, i);
    g_string_append_c(out, '{');
    json_field(out, "name", name);
    json_field(out, "url", spider_config_keyword(name));
    json_field(out, "suggest", spider_search_suggest_url(name));
    close_object(out);
  }
  g_ptr_array_free(engines, TRUE);
  close_array(out);
  g_string_append(out, "\"plugins\":[");
  luakit_t *kit = spider_lua_kit();
  for (size_t i = 0; kit && i < luakit_plugin_count(kit); i++) {
    luakit_plugin_info_t p;
    if (luakit_plugin_at(kit, i, &p) != LUAKIT_OK) {
      continue;
    }
    g_string_append_c(out, '{');
    json_field(out, "id", p.id);
    json_field(out, "name", p.name);
    json_field(out, "version", p.version);
    json_field(out, "description", p.description);
    json_field(out, "author", p.author);
    json_field(out, "dir", p.dir);
    json_field(out, "error", p.error);
    json_field(out, "state", p.state == LUAKIT_PLUGIN_LOADED   ? "loaded"
                             : p.state == LUAKIT_PLUGIN_FAILED ? "failed"
                                                               : "not loaded");
    g_string_append_printf(out, "\"changed\":%s,", p.changed ? "true" : "false");
    close_object(out);
  }
  close_array(out);
  g_string_append(out, "\"themes\":[");
  GPtrArray *themes = spider_themes_list();
  for (guint i = 0; i < themes->len; i++) {
    char *quoted = spider_json_string(g_ptr_array_index(themes, i));
    g_string_append_printf(out, "%s,", quoted);
    g_free(quoted);
  }
  g_ptr_array_free(themes, TRUE);
  close_array(out);
  char *path = spider_settings_file_path();
  char *plugins_dir = g_build_filename(g_get_user_config_dir(), "spider", "plugins", NULL);
  char *themes_dir = g_build_filename(g_get_user_config_dir(), "spider", "themes", NULL);
  json_field(out, "file", path);
  json_field(out, "pluginsDir", plugins_dir);
  json_field(out, "themesDir", themes_dir);
  g_free(path);
  g_free(plugins_dir);
  g_free(themes_dir);
  if (out->str[out->len - 1] == ',') {
    g_string_truncate(out, out->len - 1);
  }
  g_string_append_c(out, '}');
  return g_string_free(out, FALSE);
}

static const char k_page_style[] =
    ":root{--bad:#e06c75;--ok:#7fbf7f}"
    "*{box-sizing:border-box}"
    "body{margin:0;background:var(--bg);color:var(--fg);font:14px/1.45 system-ui,sans-serif}"
    "header{position:sticky;top:0;background:var(--bg);border-bottom:1px solid var(--line);"
    "padding:14px 28px 0;z-index:2}"
    "h1{font-size:20px;margin:0 0 10px;font-weight:600}"
    "nav{display:flex;gap:4px}"
    "nav button{background:none;border:0;border-bottom:2px solid transparent;color:var(--dim);"
    "font:inherit;padding:8px 12px;cursor:pointer}"
    "nav button.on{color:var(--fg);border-color:var(--accent)}"
    "main{padding:18px 28px 60px;max-width:1000px}"
    "input,select{background:var(--panel);color:var(--fg);border:1px solid var(--line);"
    "border-radius:5px;padding:6px 8px;font:13px ui-monospace,monospace}"
    "input:focus,select:focus{outline:2px solid var(--accent);outline-offset:-1px}"
    "button.act{background:var(--panel);color:var(--fg);border:1px solid var(--line);"
    "border-radius:5px;padding:5px 10px;font:inherit;cursor:pointer}"
    "button.act:hover{border-color:var(--accent)}"
    "#filter{width:100%;padding:9px 12px;font:14px system-ui,sans-serif;margin-bottom:14px}"
    "h2{font-size:12px;letter-spacing:.08em;text-transform:uppercase;color:var(--dim);"
    "margin:22px 0 6px;border-bottom:1px solid var(--line);padding-bottom:4px}"
    ".row{display:grid;grid-template-columns:minmax(0,1fr) 300px;gap:16px;align-items:center;"
    "padding:9px 0;border-bottom:1px solid #1c1c21}"
    ".name{font:13px ui-monospace,monospace}"
    ".help{color:var(--dim);font-size:13px}"
    ".tags span{font-size:11px;color:var(--dim);border:1px solid var(--line);border-radius:4px;"
    "padding:0 5px;margin-right:4px}"
    ".tags span.changed{color:var(--accent);border-color:var(--accent)}"
    ".ctl{display:flex;gap:6px;align-items:center;justify-content:flex-end}"
    ".ctl input[type=text],.ctl input[type=number],.ctl select{width:100%}"
    ".swatch{width:22px;height:22px;border-radius:4px;border:1px solid var(--line);flex:none}"
    ".status{font-size:12px;min-height:16px}"
    ".status.bad{color:var(--bad)}.status.ok{color:var(--ok)}"
    ".card{background:var(--panel);border:1px solid var(--line);border-radius:8px;padding:12px 14px;"
    "margin:10px 0}"
    ".card .top{display:flex;justify-content:space-between;gap:12px;align-items:center}"
    ".card .err{color:var(--bad);font:12px ui-monospace,monospace;white-space:pre-wrap;margin-top:6px}"
    ".muted{color:var(--dim)}"
    "code{font:12px ui-monospace,monospace;color:var(--fg)}"
    "table{width:100%;border-collapse:collapse}td{padding:6px 4px;border-bottom:1px solid #1c1c21}"
    "td input{width:100%}"
    "footer{color:var(--dim);font-size:12px;margin-top:30px}"
    "[hidden]{display:none!important}";

static const char k_page_script[] =
    "(function(){\n"
    "var D=window.SPIDER_SETTINGS;var main=document.querySelector('main');\n"
    "function send(){var a=[].slice.call(arguments).map(function(x){return encodeURIComponent(x==null?'':String(x));});"
    "console.log('spider:settings\\t'+a.join('\\t'));}\n"
    "function el(tag,attrs,kids){var e=document.createElement(tag);for(var k in attrs||{}){"
    "if(k==='text')e.textContent=attrs[k];else if(k.slice(0,2)==='on')e.addEventListener(k.slice(2),attrs[k]);"
    "else e.setAttribute(k,attrs[k]);}(kids||[]).forEach(function(c){if(c)e.appendChild(c);});return e;}\n"
    "var statusOf={};\n"
    "window.spiderSettingsResult=function(r){var s=statusOf[r.name];if(s){s.textContent=r.ok?'saved':r.message;"
    "s.className='status '+(r.ok?'ok':'bad');}var input=document.getElementById('in-'+r.name);"
    "if(r.ok&&input&&r.value!=null){if(input.type==='checkbox')input.checked=r.value==='true';else input.value=r.value;"
    "var sw=document.getElementById('sw-'+r.name);if(sw)sw.style.background=r.value;"
    "var t=document.getElementById('tag-'+r.name);if(t)t.hidden=r.value===t.dataset.def;}};\n"
    "function settingRow(s){\n"
    "var status=el('div',{class:'status'});statusOf[s.name]=status;var input;\n"
    "function commit(v){status.textContent='';send('set',s.name,v);}\n"
    "if(s.type==='bool'){input=el('input',{type:'checkbox',id:'in-'+s.name,onchange:function(){commit(input.checked?'true':'false');}});"
    "input.checked=s.value==='true';}\n"
    "else if(s.type==='enum'){input=el('select',{id:'in-'+s.name,onchange:function(){commit(input.value);}},"
    "s.choices.split('|').map(function(c){var o=el('option',{value:c,text:c});if(c===s.value)o.selected=true;return o;}));}\n"
    "else{input=el('input',{type:(s.type==='int'||s.type==='number')?'number':'text',id:'in-'+s.name,"
    "onchange:function(){commit(input.value);},onkeydown:function(e){if(e.key==='Enter')input.blur();}});"
    "if(s.type==='number')input.step='any';input.value=s.value;}\n"
    "var ctl=el('div',{class:'ctl'},[s.type==='color'?el('span',{class:'swatch',id:'sw-'+s.name,style:'background:'+s.value}):null,input,"
    "el('button',{class:'act',title:'Back to the default ('+(s.def||'empty')+')',text:'Reset',onclick:function(){status.textContent='';send('reset',s.name);}})]);\n"
    "var tags=el('div',{class:'tags'},[el('span',{class:'changed',id:'tag-'+s.name,text:'changed','data-def':s.def}),"
    "s.perHost?el('span',{text:'per site'}):null,s.restart?el('span',{text:'needs restart'}):null,s.plugin?el('span',{text:'plugin'}):null]);\n"
    "tags.firstChild.hidden=s.value===s.def;\n"
    "var row=el('div',{class:'row','data-search':(s.name+' '+s.help).toLowerCase()},[el('div',{},[el('div',{class:'name',text:s.name}),"
    "el('div',{class:'help',text:s.help}),tags,status]),ctl]);return row;}\n"
    "function settingsSection(){var box=el('div');var filter=el('input',{id:'filter',type:'text',placeholder:'Search settings'});"
    "box.appendChild(filter);var groups={};D.settings.forEach(function(s){var g=s.name.indexOf('.')>0?s.name.split('.')[0]:'general';"
    "(groups[g]=groups[g]||[]).push(s);});\n"
    "Object.keys(groups).sort().forEach(function(g){var sec=el('section',{},[el('h2',{text:g})]);"
    "groups[g].forEach(function(s){sec.appendChild(settingRow(s));});box.appendChild(sec);});\n"
    "filter.addEventListener('input',function(){var q=filter.value.toLowerCase();box.querySelectorAll('section').forEach(function(sec){"
    "var any=false;sec.querySelectorAll('.row').forEach(function(r){var m=r.dataset.search.indexOf(q)>=0;r.hidden=!m;any=any||m;});"
    "sec.hidden=!any;});});return box;}\n"
    "function enginesSection(){var box=el('div');var def=(D.settings.filter(function(s){return s.name==='search.default';})[0]||{}).value||'';\n"
    "box.appendChild(el('p',{class:'muted',text:'Type a shortcut before your words in the open prompt, e.g. \"w spiders\". %s in the address is replaced by what you typed.'}));\n"
    "var table=el('table');D.engines.forEach(function(e){var url=el('input',{type:'text',value:e.url});var sug=el('input',{type:'text',value:e.suggest,placeholder:'suggestions URL (optional)'});"
    "var st=el('div',{class:'status'});statusOf['engine:'+e.name]=st;\n"
    "table.appendChild(el('tr',{},[el('td',{},[el('code',{text:e.name})]),el('td',{},[url,sug,st]),el('td',{},[\n"
    "el('button',{class:'act',text:'Save',onclick:function(){send('engine',e.name,url.value,sug.value);}}),\n"
    "el('button',{class:'act',text:e.name===def?'Default':'Make default',onclick:function(){send('set','search.default',e.name);setTimeout(function(){location.reload();},300);}}),\n"
    "el('button',{class:'act',text:'Remove',onclick:function(){send('engine-remove',e.name);}})])]));});\n"
    "box.appendChild(table);var nn=el('input',{type:'text',placeholder:'shortcut, e.g. w'});var nu=el('input',{type:'text',placeholder:'https://en.wikipedia.org/w/index.php?search=%s'});"
    "var ns=el('input',{type:'text',placeholder:'suggestions URL (optional)'});\n"
    "box.appendChild(el('h2',{text:'Add a search engine'}));box.appendChild(el('div',{class:'card'},[nn,nu,ns,"
    "el('button',{class:'act',text:'Add',onclick:function(){if(nn.value&&nu.value)send('engine',nn.value,nu.value,ns.value);}})]));\n"
    "box.appendChild(el('p',{class:'muted',text:'Default engine (used when you type words without a shortcut): '+(def||'search.url')}));return box;}\n"
    "function pluginsSection(){var box=el('div');var disabled=((D.settings.filter(function(s){return s.name==='plugins.disabled';})[0]||{}).value||'')"
    ".split(/[ ,]+/).filter(Boolean);\n"
    "if(!D.plugins.length)box.appendChild(el('p',{class:'muted',text:'No plugins yet. Put them in '+D.pluginsDir+'.'}));\n"
    "D.plugins.forEach(function(p){var off=disabled.indexOf(p.id)>=0;var loaded=p.state==='loaded';\n"
    "box.appendChild(el('div',{class:'card'},[el('div',{class:'top'},[el('div',{},[el('b',{text:p.name}),"
    "el('span',{class:'muted',text:'  '+p.id+(p.version?' '+p.version:'')+' · '+p.state+(off?' · disabled':'')+(p.changed?' · changed on disk':'')}),"
    "p.description?el('div',{class:'help',text:p.description+(p.author?' (by '+p.author+')':'')}):null]),\n"
    "el('div',{class:'ctl'},[el('button',{class:'act',text:off?'Enable':'Disable',onclick:function(){send(off?'plugin-enable':'plugin-disable',p.id);}}),\n"
    "loaded?el('button',{class:'act',text:'Reload',onclick:function(){send('plugin-reload',p.id);}}):null,\n"
    "el('button',{class:'act',text:loaded?'Unload':'Load',onclick:function(){send(loaded?'plugin-unload':'plugin-load',p.id);}})])]),\n"
    "p.error?el('div',{class:'err',text:p.error}):null]));});\n"
    "box.appendChild(el('p',{class:'muted',text:'Disabled plugins are not loaded when spider starts. Load and Unload take effect right away.'}));return box;}\n"
    "function themesSection(){var box=el('div');var cur=(D.settings.filter(function(s){return s.name==='theme';})[0]||{}).value||'';\n"
    "var list=['none'].concat(D.themes);list.forEach(function(t){var on=(t==='none'&&!cur)||t===cur;\n"
    "box.appendChild(el('div',{class:'card'},[el('div',{class:'top'},[el('b',{text:t==='none'?'No theme (spider\\'s default colors)':t}),"
    "el('button',{class:'act',text:on?'In use':'Use',onclick:function(){send('set','theme',t==='none'?'':t);setTimeout(function(){location.reload();},300);}})])]));});\n"
    "box.appendChild(el('p',{class:'muted',text:'Themes are Lua files in '+D.themesDir+'. Colors you set yourself on the Settings tab win over the theme.'}));return box;}\n"
    "var sections={settings:settingsSection,engines:enginesSection,plugins:pluginsSection,themes:themesSection};\n"
    "var nav=document.querySelector('nav');function show(name){main.textContent='';main.appendChild(sections[name]());"
    "main.appendChild(el('footer',{text:'Changes are saved to '+D.file+' and take effect right away.'}));"
    "nav.querySelectorAll('button').forEach(function(b){b.className=b.dataset.s===name?'on':'';});"
    "history.replaceState(null,'','#'+name);}\n"
    "nav.querySelectorAll('button').forEach(function(b){b.addEventListener('click',function(){show(b.dataset.s);});});\n"
    "function fromHash(){show(sections[location.hash.slice(1)]?location.hash.slice(1):'settings');}\n"
    "window.addEventListener('hashchange',fromHash);fromHash();\n"
    "})();\n";

static char *page_html(void) {
  char *data = page_data();
  GString *html = g_string_new("<!doctype html><html><head><meta charset=\"utf-8\">"
                               "<title>spider settings</title><style>");
  char *palette = spider_page_palette_css();
  g_string_append(html, palette);
  g_free(palette);
  g_string_append(html, k_page_style);
  g_string_append(html, "</style></head><body><header><h1>spider settings</h1><nav>"
                        "<button data-s=\"settings\">Settings</button>"
                        "<button data-s=\"engines\">Search engines</button>"
                        "<button data-s=\"plugins\">Plugins</button>"
                        "<button data-s=\"themes\">Themes</button>"
                        "</nav></header><main></main><script>window.SPIDER_SETTINGS=");
  char **pieces = g_strsplit(data, "</", -1);
  char *safe = g_strjoinv("<\\/", pieces);
  g_strfreev(pieces);
  g_string_append(html, safe);
  g_string_append(html, ";</script><script>");
  g_string_append(html, k_page_script);
  g_string_append(html, "</script></body></html>");
  g_free(safe);
  g_free(data);
  return g_string_free(html, FALSE);
}

static const char *write_page(void) {
  char *html = page_html();
  char *path = spider_state_path("settings.html");
  g_file_set_contents(path, html, -1, NULL);
  if (!g_page_uri[0]) {
    char *uri = g_filename_to_uri(path, NULL, NULL);
    snprintf(g_page_uri, sizeof(g_page_uri), "%s", uri ? uri : "about:blank");
    g_free(uri);
  }
  g_free(path);
  g_free(html);
  return g_page_uri;
}

int spider_settings_page_url_is(const char *url) {
  if (!url || !url[0]) {
    return 0;
  }
  if (!g_page_uri[0]) {
    char *path = spider_state_path("settings.html");
    char *uri = g_filename_to_uri(path, NULL, NULL);
    snprintf(g_page_uri, sizeof(g_page_uri), "%s", uri ? uri : "");
    g_free(uri);
    g_free(path);
  }
  size_t n = strlen(g_page_uri);
  return n && strncmp(url, g_page_uri, n) == 0 && (url[n] == '\0' || url[n] == '#');
}

void spider_settings_page_open(spider_client_t *client, const char *section) {
  (void)client;
  const char *uri = write_page();
  char *target = section && section[0] ? g_strdup_printf("%s#%s", uri, section) : g_strdup(uri);
  for (int i = 0; i < spider_tab_count(); i++) {
    spider_client_t *tab = spider_tab_at(i);
    if (tab && spider_settings_page_url_is(tab->url)) {
      spider_tab_select(i);
      spider_open_url(tab, target);
      g_free(target);
      return;
    }
  }
  spider_tab_create(target);
  g_free(target);
}

static gboolean refresh_pages(gpointer data) {
  (void)data;
  g_refresh = 0;
  write_page();
  for (int i = 0; i < spider_tab_count(); i++) {
    spider_client_t *tab = spider_tab_at(i);
    if (tab && spider_settings_page_url_is(tab->url)) {
      spider_reload(tab);
    }
  }
  return G_SOURCE_REMOVE;
}

static void schedule_refresh(guint ms) {
  if (g_refresh) {
    g_source_remove(g_refresh);
  }
  g_refresh = g_timeout_add(ms, refresh_pages, NULL);
}

static void reply(spider_client_t *client, const char *name, int ok, const char *message) {
  if (!client || !client->browser) {
    return;
  }
  char *qname = spider_json_string(name);
  char *qmsg = spider_json_string(message ? message : "");
  const char *value = ok && strncmp(name, "engine:", 7) != 0 ? spider_setting_get(name, NULL) : NULL;
  char *qvalue = value ? spider_json_string(value) : g_strdup("null");
  char *js = g_strdup_printf("window.spiderSettingsResult&&window.spiderSettingsResult("
                             "{name:%s,ok:%s,message:%s,value:%s})",
                             qname, ok ? "true" : "false", qmsg, qvalue);
  spider_exec_js(client->browser, js);
  g_free(js);
  g_free(qname);
  g_free(qmsg);
  g_free(qvalue);
}

static int apply_set(const char *name, const char *value, char *err, size_t errlen) {
  if (!spider_setting_set(name, NULL, value, SPIDER_LAYER_SAVED)) {
    snprintf(err, errlen, "%s", spider_settings_error());
    return 0;
  }
  spider_config_save();
  return 1;
}

static void set_plugin_disabled(const char *id, int disabled) {
  const char *list = spider_setting_get("plugins.disabled", NULL);
  char **parts = g_strsplit_set(list ? list : "", ", ", -1);
  GString *out = g_string_new("");
  for (int i = 0; parts[i]; i++) {
    if (parts[i][0] && strcmp(parts[i], id) != 0) {
      g_string_append_printf(out, "%s%s", out->len ? "," : "", parts[i]);
    }
  }
  if (disabled) {
    g_string_append_printf(out, "%s%s", out->len ? "," : "", id);
  }
  g_strfreev(parts);
  char err[256];
  apply_set("plugins.disabled", out->str, err, sizeof(err));
  luakit_t *kit = spider_lua_kit();
  if (kit) {
    luakit_plugin_set_enabled(kit, id, !disabled);
  }
  g_string_free(out, TRUE);
}

int spider_settings_page_message(spider_client_t *client, const char *message) {
  if (!g_str_has_prefix(message, "spider:settings\t")) {
    return 0;
  }
  if (!client || !spider_settings_page_url_is(client->url)) {
    return 1;
  }
  char **raw = g_strsplit(message + strlen("spider:settings\t"), "\t", 5);
  char *f[5] = {NULL};
  for (int i = 0; i < 5 && raw[i]; i++) {
    f[i] = g_uri_unescape_string(raw[i], NULL);
  }
  g_strfreev(raw);
  const char *action = f[0] ? f[0] : "";
  char err[256] = "";
  if (strcmp(action, "set") == 0 && f[1]) {
    int ok = apply_set(f[1], f[2] ? f[2] : "", err, sizeof(err));
    reply(client, f[1], ok, err);
    if (ok && strcmp(f[1], "theme") == 0) {
      schedule_refresh(400);
    }
  } else if (strcmp(action, "reset") == 0 && f[1]) {
    spider_setting_set(f[1], NULL, NULL, SPIDER_LAYER_SAVED);
    spider_config_save();
    reply(client, f[1], 1, "");
  } else if (strcmp(action, "engine") == 0 && f[1] && f[1][0] && f[2] && f[2][0]) {
    if (!strstr(f[2], "%s")) {
      char *key = g_strdup_printf("engine:%s", f[1]);
      reply(client, key, 0, "the address needs %s where the search words go");
      g_free(key);
    } else {
      const char *suggest = f[3] && f[3][0] ? f[3] : NULL;
      spider_search_engine_set(f[1], f[2], suggest, SPIDER_LAYER_SAVED);
      spider_config_save();
      schedule_refresh(200);
    }
  } else if (strcmp(action, "engine-remove") == 0 && f[1]) {
    spider_search_engine_set(f[1], NULL, NULL, SPIDER_LAYER_SESSION);
    spider_search_engine_set(f[1], NULL, NULL, SPIDER_LAYER_SAVED);
    spider_config_save();
    schedule_refresh(200);
  } else if ((strcmp(action, "plugin-enable") == 0 || strcmp(action, "plugin-disable") == 0) &&
             f[1]) {
    set_plugin_disabled(f[1], strcmp(action, "plugin-disable") == 0);
    schedule_refresh(200);
  } else if (g_str_has_prefix(action, "plugin-") && f[1]) {
    spider_plugin_request(action + strlen("plugin-"), f[1]);
    schedule_refresh(600);
  }
  for (int i = 0; i < 5; i++) {
    g_free(f[i]);
  }
  return 1;
}
