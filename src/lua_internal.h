#ifndef SPIDER_LUA_INTERNAL_H
#define SPIDER_LUA_INTERNAL_H

#include <lauxlib.h>
#include <lua.h>
#include <luakit/luakit.h>

#include "spider.h"

luakit_t *spider_lua_kit(void);
lua_State *spider_lua_state(void);
int spider_lua_depth(void);
void spider_lua_enter(void);
void spider_lua_leave(void);
void spider_lua_unref(int ref);

typedef struct spider_fn spider_fn_t;
spider_fn_t *spider_fn_new(lua_State *s, int idx);
spider_fn_t *spider_fn_wait(lua_State *s);
int spider_fn_wait_possible(lua_State *s);
int spider_fn_begin(spider_fn_t *fn);
int spider_fn_call(spider_fn_t *fn, int nargs, int nresults, const char *where);
int spider_fn_owned(const spider_fn_t *fn, const char *owner);
void spider_fn_free(spider_fn_t *fn);

const char *spider_lua_owner(lua_State *s);
void spider_lua_drop_owner(const char *owner);
void spider_lua_ext_drop_owner(const char *owner);

void spider_lua_push_tab(lua_State *s, spider_client_t *client);
spider_client_t *spider_lua_check_tab(lua_State *s, int idx);
void spider_lua_push_null(lua_State *s);
int spider_lua_is_null(lua_State *s, int idx);

const char *spider_lua_opt_string(lua_State *s, int idx, const char *key);
int spider_lua_opt_bool(lua_State *s, int idx, const char *key);
const char *spider_lua_scalar(lua_State *s, int idx, char *buf, size_t len);

int spider_lua_theme_walk(lua_State *s, int idx, const char *prefix, spider_layer_t layer,
                          int skip_meta, GString *errors);

int spider_json_push(lua_State *s, const char *text, size_t len, char *err, size_t errlen);
char *spider_json_encode(lua_State *s, int idx, char *err, size_t errlen);

int spider_plugins_register(luakit_t *kit);
int spider_plugins_push_current(lua_State *s);
void spider_plugins_on_unload(luakit_t *kit, const char *id, void *data);

int spider_lua_ext_open(luakit_t *kit);
void spider_lua_ext_shutdown(void);

#endif
