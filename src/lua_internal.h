#ifndef SPIDER_LUA_INTERNAL_H
#define SPIDER_LUA_INTERNAL_H

#include <lauxlib.h>
#include <lua.h>

#include "spider.h"

lua_State *spider_lua_state(void);
int spider_lua_depth(void);
int spider_lua_generation(void);

int spider_lua_pcall(int nargs, int nresults, const char *where);

void spider_lua_push_tab(lua_State *s, spider_client_t *client);
spider_client_t *spider_lua_check_tab(lua_State *s, int idx);

int spider_lua_ref_fn(lua_State *s, int idx);
void spider_lua_unref(int ref);
const char *spider_lua_current_plugin(void);
void spider_lua_set_current_plugin(const char *name);

const char *spider_lua_opt_string(lua_State *s, int idx, const char *key);
int spider_lua_opt_bool(lua_State *s, int idx, const char *key);

void spider_lua_push_null(lua_State *s);
int spider_lua_is_null(lua_State *s, int idx);

int spider_json_push(lua_State *s, const char *text, size_t len, char *err, size_t errlen);
char *spider_json_encode(lua_State *s, int idx, char *err, size_t errlen);

void spider_lua_ext_open(lua_State *s, int spider_table, int tab_methods);
void spider_lua_ext_shutdown(void);
void spider_lua_load_plugins(void);

#endif
