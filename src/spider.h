#ifndef SPIDER_H
#define SPIDER_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

#include <glib.h>
#include <SDL.h>
#include <time.h>

#ifdef _WIN32
#define localtime_r(when, out) (localtime_s((out), (when)) == 0 ? (out) : NULL)
#define SDL_GetPrimarySelectionText SDL_GetClipboardText
#define SDL_SetPrimarySelectionText SDL_SetClipboardText
#endif

#include "include/capi/cef_app_capi.h"
#include "include/capi/cef_browser_capi.h"
#include "include/capi/cef_browser_process_handler_capi.h"
#include "include/capi/cef_client_capi.h"
#include "include/capi/cef_display_handler_capi.h"
#include "include/capi/cef_download_handler_capi.h"
#include "include/capi/cef_download_item_capi.h"
#include "include/capi/cef_keyboard_handler_capi.h"
#include "include/capi/cef_life_span_handler_capi.h"
#include "include/capi/cef_load_handler_capi.h"
#include "include/capi/cef_render_handler_capi.h"

enum {
  SPIDER_TAB_H = 23,
  SPIDER_PROGRESS_H = 2,
  SPIDER_STATUS_H = 23,
  SPIDER_PANEL_H = 220
};

typedef enum {
  SPIDER_MODE_NORMAL = 0,
  SPIDER_MODE_INSERT,
  SPIDER_MODE_COMMAND,
  SPIDER_MODE_HINTS,
  SPIDER_MODE_DOWNLOADS,
  SPIDER_MODE_HELP,
  SPIDER_MODE_HISTORY,
  SPIDER_MODE_CONFIRM,
  SPIDER_MODE_CARET,
  SPIDER_MODE_PASSTHROUGH,
  SPIDER_MODE_CUSTOM,
  SPIDER_MODE_LUA_PANEL
} spider_mode_t;

typedef enum {
  SPIDER_PROMPT_OPEN = 0,
  SPIDER_PROMPT_TAB,
  SPIDER_PROMPT_COMMAND,
  SPIDER_PROMPT_FIND,
  SPIDER_PROMPT_LOGIN,
  SPIDER_PROMPT_BOOKMARK,
  SPIDER_PROMPT_QUICKMARK,
  SPIDER_PROMPT_CURRENT,
  SPIDER_PROMPT_DOWNLOAD,
  SPIDER_PROMPT_PICK,
  SPIDER_PROMPT_LUA,
  SPIDER_PROMPT_LOGIN_PICK
} spider_prompt_t;

typedef struct spider_client spider_client_t;

typedef struct {
  int vertical;
  int tab_x;
  int tab_w;
  int tab_y;
  int tab_h;
  int page_x;
  int page_w;
  int progress_y;
  int progress_h;
  int page_y;
  int page_h;
  int panel_y;
  int panel_h;
  int status_y;
  int status_h;
  int width;
  int height;
} spider_layout_t;

typedef struct {
  SDL_Window *window;
  SDL_Renderer *renderer;
  spider_mode_t mode;
  spider_prompt_t prompt;
  char hint[32];
  char hint_action[32];
  char find_text[1024];
  char entry[4096];
  int entry_pos;
  char *panel;
  int panel_scroll;
  int panel_open;
  char status[4096];
  char mode_text[64];
  char index_text[32];
  char hovered[4096];
  char keystring[64];
  int custom_mode;
  char confirm_kind[32];
  char confirm_text[256];
  double progress;
  int flashing;
  int running;
  int hover_tab;
  int width;
  int height;
} spider_ui_t;

struct spider_client {
  cef_client_t client;
  cef_life_span_handler_t life;
  cef_display_handler_t display;
  cef_load_handler_t load;
  cef_keyboard_handler_t keyboard;
  cef_render_handler_t render;
  atomic_int client_refs;
  atomic_int life_refs;
  atomic_int display_refs;
  atomic_int load_refs;
  atomic_int keyboard_refs;
  atomic_int render_refs;

  cef_browser_t *browser;
  SDL_Texture *page;
  SDL_Texture *popup;
  int page_w;
  int page_h;
  int popup_x;
  int popup_y;
  int popup_w;
  int popup_h;
  int popup_visible;
  char *title;
  char *url;
  int loading;
  int closing;
  char *label;
  char scroll_text[8];
  uint32_t tab_bg;
  uint32_t tab_fg;
  int has_tab_bg;
  int has_tab_fg;
  char *favicon_url;
  SDL_Texture *favicon;
  char *pending_url;
  int load_error;
  char *load_error_text;
  char *load_error_url;
  int first_load_done;
  int id;
  int is_private;
  int pinned;
  int muted;
  int asleep;
  int sleep_pending;
  int wake_pending;
  int click_kind;
  char *click_href;
  long long click_at;
  int dirty_frames;
  int codec_warned;
  int force_unload;
  long long last_seen;
  int marks_x[26];
  int marks_y[26];
  int last_x;
  int last_y;
  unsigned int marks_set;
};

#define SPIDER_FROM(ptr, member) \
  ((spider_client_t *)((char *)(ptr) - offsetof(spider_client_t, member)))

enum {
  SPIDER_CMD_REPEATABLE = 1 << 0,
  SPIDER_CMD_USER = 1 << 1,
  SPIDER_CMD_HIDDEN = 1 << 2
};

enum {
  SPIDER_BIND_NORMAL = 0,
  SPIDER_BIND_CARET,
  SPIDER_BIND_PASSTHROUGH,
  SPIDER_BIND_INSERT,
  SPIDER_BIND_BUILTIN_COUNT
};

typedef void (*spider_cmd_fn)(spider_client_t *client, const char *arg, int count, void *data);

typedef struct {
  const char *name;
  spider_cmd_fn fn;
  const char *help;
  int flags;
  void *data;
  void (*destroy)(void *data);
} spider_cmd_t;

void spider_command_register(const char *name, spider_cmd_fn fn, const char *help, int flags,
                             void *data, void (*destroy)(void *data));
void spider_command_unregister_flagged(int flags);
void spider_command_unregister_matching(int (*match)(const spider_cmd_t *cmd, void *ctx),
                                        void *ctx);
void spider_command_unregister(const char *name);
const spider_cmd_t *spider_command_find(const char *name);
void spider_run_command_count(spider_client_t *client, const char *line, int count);
char *spider_url_navigate(const char *url, const char *how, int count);

void spider_exe_dir(char *out, size_t out_len);
cef_string_t spider_cef_string(const char *utf8);
char *spider_cef_to_utf8(const cef_string_t *str);
void spider_userfree_free(cef_string_userfree_t str);
void spider_exec_js(cef_browser_t *browser, const char *js);
void spider_normalize_url(const char *text, char *out, size_t out_len);

typedef enum { SPIDER_LAYER_SAVED = 0, SPIDER_LAYER_SESSION, SPIDER_LAYER_THEME } spider_layer_t;

enum {
  SPIDER_SETTING_PER_HOST = 1 << 0,
  SPIDER_SETTING_RESTART = 1 << 1,
  SPIDER_SETTING_USER = 1 << 2
};

int spider_setting_exists(const char *name);
int spider_setting_set(const char *name, const char *host, const char *value,
                       spider_layer_t layer);
const char *spider_setting_get(const char *name, const char *host);
int spider_setting_bool(const char *name, const char *host);
int spider_setting_int(const char *name, const char *host);
double spider_setting_double(const char *name, const char *host);
uint32_t spider_setting_color(const char *name);
uint32_t spider_setting_color_or(const char *name, const char *fallback);

int spider_bind_config_line(int unbind, const char *rest, spider_layer_t layer, char *err,
                            size_t errlen);
void spider_bind_config_dump(GString *out);
void spider_bind_clear_layer(spider_layer_t layer);
int spider_rules_config_line(const char *rest, spider_layer_t layer, char *err, size_t errlen);
void spider_rules_config_dump(GString *out);
void spider_rules_clear_layer(spider_layer_t layer);
int spider_search_engine_line(const char *rest, spider_layer_t layer, char *err, size_t errlen);
void spider_search_engines_dump(GString *out);
void spider_search_engines_clear_layer(spider_layer_t layer);
void spider_search_engine_set(const char *name, const char *url, const char *suggest,
                              spider_layer_t layer);
const char *spider_search_suggest_url(const char *name);
GPtrArray *spider_search_engine_names(void);
void spider_adblock_allow_changed(void);
enum { SPIDER_RULE_BLOCK = 1, SPIDER_RULE_REDIRECT = 2 };
int spider_rule_add(const char *action, const char *pattern, const char *to, char **headers,
                    const char *types, const char *first_party, int saved, const char *source,
                    char *err, size_t errlen);
int spider_rule_remove(int id);
char *spider_rules_text(void);
char *spider_rule_expand(const char *tmpl, const char *url);
int spider_rules_evaluate(const char *url, const char *first_party, int rtype, char **redirect,
                          void (*set_header)(void *ctx, const char *name, const char *value),
                          void *ctx);
int spider_url_pattern_match(const char *url, const char *pattern);
int spider_rule_type_bit(int rtype);
int spider_rule_type_from_name(const char *name);
void spider_adblock_lists_changed(void);
int spider_adblock_host_allowed(const char *host);
char *spider_adblock_lists_text(void);
GPtrArray *spider_adblock_parse_lists(const char *spec);
char **spider_setting_host_list(const char *name, const char *value);

typedef struct {
  const char *name;
  const char *type;
  const char *def;
  const char *choices;
  const char *help;
  int flags;
} spider_setting_info_t;

int spider_setting_info(const char *name, spider_setting_info_t *out);

void spider_settings_page_open(spider_client_t *client, const char *section);
int spider_settings_page_message(spider_client_t *client, const char *message);
int spider_settings_page_url_is(const char *url);
void spider_settings_page_load(void);
char *spider_settings_file_path(void);
int spider_settings_loading(void);
void spider_settings_begin_load(void);
void spider_settings_end_load(int ok);
int spider_config_apply_saved_line(const char *line);
const char *spider_settings_error(void);
void spider_settings_go_live(void);
void spider_settings_clear_layer(spider_layer_t layer);
char *spider_settings_dump(int saved_only);
int spider_parse_color(const char *text, uint32_t *rgba);
char *spider_page_palette_css(void);
int spider_adblock_blocks_popup(const char *url, const char *opener);
int spider_adblock_blocks_document(const char *url, const char *from);
void spider_adblock_broadcast_state(void);
cef_dictionary_value_t *spider_adblock_extra_info(void);
void spider_update_start(void);
void spider_update_command(spider_client_t *client);
int spider_version_newer(const char *a, const char *b);
void spider_keyword_set(const char *word, const char *url, spider_layer_t layer);
int spider_config_apply_line(const char *line, spider_layer_t layer);
void spider_config_save(void);
void spider_config_reload(void);
int spider_setting_define(const char *name, const char *type, const char *def,
                          const char *choices, int flags, const char *help);
void spider_settings_undefine_user(void);
void spider_setting_undefine(const char *name);
char *spider_json_string(const char *text);
int spider_compare_strv(gconstpointer a, gconstpointer b);

typedef enum { SPIDER_MSG_INFO = 0, SPIDER_MSG_WARNING, SPIDER_MSG_ERROR } spider_msg_level_t;
void spider_message(spider_msg_level_t level, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
char *spider_messages_text(void);
void spider_show_messages(void);

void spider_lua_init(void);
void spider_lua_shutdown(void);
int spider_lua_run_string(const char *code, const char *chunk);
int spider_lua_run_file(const char *path);
void spider_lua_setting_changed(const char *name, const char *host);
void spider_config_source(void);
typedef void (*spider_match_add_fn)(const char *value, const char *label, void *data);
int spider_lua_eval_message(spider_client_t *client, const char *message);
void spider_lua_tab_closed(spider_client_t *client);
int spider_lua_pick_count(void);
const char *spider_lua_pick_label(int index);
void spider_lua_prompt_finish(spider_prompt_t prompt, const char *value);
void spider_lua_confirm_finish(int yes);
int spider_lua_has_completion(const char *command);
void spider_lua_complete(const char *command, const char *text, spider_match_add_fn add,
                         void *data);
void spider_lua_storage_save_all(void);
int spider_same_owner(const char *a, const char *b);

enum {
  SPIDER_OWNED_RULE = 1,
  SPIDER_OWNED_ENGINE,
  SPIDER_OWNED_KEYWORD,
  SPIDER_OWNED_SETTING
};

void spider_plugins_load_all(void);
void spider_plugins_shutdown(void);
void spider_plugins_track(const char *owner, int kind, const char *name, int id);
char *spider_plugins_text(void);
int spider_plugin_action(const char *action, const char *id, char *err, size_t errlen);
void spider_plugin_request(const char *action, const char *id);
void spider_plugin_install(const char *path);
void spider_plugin_install_finish(int yes);
void spider_plugins_complete(const char *stem, spider_match_add_fn add, void *data);

void spider_themes_apply(void);
int spider_theme_exists(const char *name);
GPtrArray *spider_themes_list(void);
char *spider_themes_text(void);
void spider_themes_complete(const char *stem, spider_match_add_fn add, void *data);
int spider_lua_emit3(const char *event, spider_client_t *tab, const char *a, const char *b,
                     const char *c, char **out_string);

void spider_ui_theme_changed(const char *name);
double spider_ui_scale(void);
int spider_gpu_requested(void);
void spider_gpu_prepare_sdl(void);
int spider_gpu_init(SDL_Renderer *renderer);
int spider_gpu_ready(void);
int spider_gpu_paint(SDL_Renderer *renderer, SDL_Texture **slot, int *slot_w, int *slot_h,
                     const cef_accelerated_paint_info_t *info);
void spider_ui_accelerated_paint(spider_client_t *client, int popup,
                                 const cef_accelerated_paint_info_t *info);

void spider_config_load(void);
void spider_config_reset_for_test(void);
void spider_config_parse_text(const char *text);
int spider_config_restore(void);
int spider_config_scroll(void);
const char *spider_config_search(void);
const char *spider_config_home(void);
const char *spider_config_editor(void);
const char *spider_config_cookies(void);
const char *spider_config_color_scheme(void);
const char *spider_config_keyword(const char *word);
int spider_config_javascript(const char *host);
int spider_config_images(const char *host);
double spider_config_zoom_for_host(const char *host);
int spider_config_adblock(void);
void spider_config_set_adblock(int on);
void spider_config_command(const char *arg);
void spider_bind_reset_for_test(void);
const char *spider_bind_lookup(const char *keys);
int spider_bind_is_prefix(const char *keys);
const char *spider_bind_lookup_mode(int mode, const char *keys);
int spider_bind_is_prefix_mode(int mode, const char *keys);
int spider_bind_mode_from_name(const char *name);
void spider_bind_set(const char *keys, const char *command);
int spider_bind_set_mode(const char *mode, const char *keys, const char *command,
                         const char *help);
void spider_unbind(const char *keys);
int spider_unbind_mode(const char *mode, const char *keys);
int spider_bind_set_owned(const char *mode, const char *keys, const char *command,
                          const char *help, const char *owner);
int spider_unbind_owned(const char *mode, const char *keys, const char *owner);
void spider_bind_drop_owner(const char *owner);
int spider_bind_set_saved(const char *mode, const char *keys, const char *command);
int spider_unbind_saved(const char *mode, const char *keys);
int spider_bind_parse(const char *text, char **buf, char **mode, char **keys, char **command);
int spider_bind_mode_define(const char *name, const char *label, int passthrough);
const char *spider_bind_mode_name(int mode);
const char *spider_bind_mode_label(int mode);
int spider_bind_mode_passthrough(int mode);
void spider_bind_modes_reset_custom(void);
void spider_expand_template(const char *line, const char *url, const char *title,
                            char *out, size_t out_len);
int spider_key_token(const cef_key_event_t *event, char *out, size_t out_len);
void spider_adblock_start(void);
int spider_adblock_self_test(void);
void spider_adblock_toggle(void);
void spider_adblock_update(void);
void spider_adblock_stop(void);
void spider_adblock_set_enabled(int on);
struct _cef_request_handler_t *spider_adblock_request_handler(void);
struct _cef_render_process_handler_t *spider_adblock_render_handler(void);
const char *spider_home_url(void);
int spider_is_home_url(const char *url);
int spider_key_count(void);
const char *spider_key_name(int index);
const char *spider_key_action(int index);
char *spider_key_menu(void);
void spider_session_save(void);
void spider_session_freeze(void);
int spider_session_restore(int manual);
int spider_session_keep_previous(void);
int spider_session_restore_previous(void);
void spider_session_drop_previous(void);
void spider_set_startup_url(const char *url);
void spider_set_startup_target(const char *target);
const char *spider_startup_target(void);
void spider_apply_spellcheck(void);
const char *spider_startup_url(void);
void spider_history_add(const char *url, const char *title);
void spider_history_show(void);
void spider_history_move(int delta);
void spider_history_activate(void);
void spider_prompt_changed(void);
void spider_note_command(const char *line);
void spider_flush_cookies(void);
int spider_commands_matching(const char *stem, const char **out, int max);
int spider_completion_score(const char *url, const char *title, const char *query);
int spider_settings_matching(const char *stem, const char **out, int max);
const char *spider_prompt_selected(void);
const char *spider_prompt_match(int index);

spider_ui_t *spider_ui(void);
void spider_ui_create(void);
void spider_ui_run(void);
void spider_ui_quit(void);
void spider_ui_save_window(void);
void spider_ui_layout(int width, int height, int panel_open, spider_layout_t *out);
int spider_ui_tab_at(int x, int y);
void spider_ui_add_tab(spider_client_t *client);
void spider_ui_remove_tab(spider_client_t *client);
void spider_ui_select_tab(spider_client_t *client);
void spider_ui_refresh(void);
void spider_ui_show_prompt(spider_prompt_t prompt);
void spider_ui_show_prompt_labeled(spider_prompt_t prompt, const char *label);
void spider_ui_set_mode(spider_mode_t mode);
void spider_ui_submit_command(void);
void spider_ui_entry_insert(uint32_t codepoint);
void spider_ui_entry_backspace(void);
void spider_ui_entry_move(int delta);
void spider_ui_set_entry(const char *text);
const char *spider_ui_entry_text(void);
void spider_ui_set_panel(const char *text);
void spider_ui_hide_panel(void);
void spider_ui_panel_scroll(int lines);
void spider_ui_reveal_panel_line(int line);
void spider_ui_flash(const char *text);
void spider_ui_confirm(const char *kind, const char *text);
void spider_ui_confirm_finish(int yes);
void spider_confirm_result(int yes);
int spider_ui_perm_open(void);
void spider_ui_ask_permission(const char *origin, const char *what,
                              void (*done)(int accept, void *data), void *data);
void spider_ui_close_permission(void);
void spider_ui_perm_answer(int accept);
void spider_ui_set_hover(const char *text);
void spider_ui_set_progress(double progress);
void spider_ui_hint_add(char ch);
void spider_ui_hint_back(void);
const char *spider_ui_hint(void);
uintptr_t spider_ui_native_window(void);
void spider_ui_page_rect(int *x, int *y, int *w, int *h);
char *spider_error_page_script(int code, const char *error_text, const char *url);
void spider_perf_toggle(void);
void spider_perf_pump(Uint64 ticks);
void spider_ui_update_page(spider_client_t *client, int popup, const void *buffer,
                           int width, int height, const cef_rect_t *dirty, size_t dirty_count);
void spider_ui_popup_bounds(spider_client_t *client, int x, int y, int w, int h,
                            int show);
void spider_ui_set_cursor(int cef_cursor);

void spider_scroll(spider_client_t *client, int dx, int dy);
void spider_page(spider_client_t *client, int down);
void spider_scroll_edge(spider_client_t *client, int bottom);
void spider_scroll_percent(spider_client_t *client, int percent);
void spider_history(spider_client_t *client, int forward);
void spider_reload(spider_client_t *client);
void spider_reload_bypass(spider_client_t *client);
void spider_stop(spider_client_t *client);
void spider_zoom(spider_client_t *client, int direction);
void spider_zoom_factor(spider_client_t *client, double factor);
void spider_find(spider_client_t *client, const char *text, int find_next);
void spider_find_prev(spider_client_t *client);
void spider_hints_start_action(spider_client_t *client, const char *action);
void spider_hints_follow(spider_client_t *client, const char *key);
void spider_hints_clear(spider_client_t *client);
void spider_hints_style_changed(void);
void spider_hints_set_spawn(const char *command);
int spider_hint_char_ok(uint32_t ch);
int spider_hints_message(spider_client_t *client, const char *message);
int spider_caret_message(spider_client_t *client, const char *message);
void spider_download_url(spider_client_t *client, const char *url);
void spider_download_prompt_finish(const char *path);
void spider_caret_enter(spider_client_t *client, int line);
void spider_caret_leave(spider_client_t *client);
void spider_caret_move(spider_client_t *client, const char *direction, const char *granularity,
                       int count);
void spider_caret_toggle(spider_client_t *client, int line);
void spider_caret_swap(spider_client_t *client);
void spider_caret_yank(spider_client_t *client, int primary);
void spider_caret_follow(spider_client_t *client);
void spider_marks_begin(int jump);
int spider_marks_capture_key(spider_client_t *client, const char *token);
int spider_marks_message(spider_client_t *client, const char *message);
void spider_marks_load_end(spider_client_t *client);
void spider_keys_reset(void);
void spider_keys_flush_pending(void);
typedef struct {
  char *name;
  char *text;
  uint32_t fg;
  uint32_t bg;
  int has_fg;
  int has_bg;
  int flexible;
} spider_segment_t;
void spider_segment_free(gpointer data);
void spider_statusbar_resolve(GPtrArray *left, GPtrArray *right);
int spider_statusbar_uses(const char *segment);
int spider_statusbar_message(spider_client_t *client, const char *message);
const char *spider_statusbar_scroll_script(void);
int spider_lua_segment(const char *name, spider_client_t *tab, char **text, uint32_t *fg,
                       int *has_fg, uint32_t *bg, int *has_bg);
void spider_lua_panel_closed(void);
void spider_lua_panel_key(spider_client_t *client, const char *token);
void spider_lua_segments_event(const char *event);
int spider_lua_tabs_reset_colors(int index);
typedef void (*spider_url_add_fn)(const char *url, const char *title, const char *source,
                                  int priority, void *data);
void spider_lua_url_sources(const char *query, spider_url_add_fn add, void *data);
GPtrArray *spider_json_suggestions(const char *text, size_t len, int max);
void spider_suggest_for(const char *text, spider_match_add_fn add, void *data);
void spider_suggest_inject(const char *engine, const char *query, const char *json);
int spider_suggest_count_for(const char *text);
const char *spider_default_search_pattern(void);
void spider_ui_set_overlay_label(const char *label);
char *spider_tab_title_format(const char *fmt, spider_client_t *tab, int index,
                              const char *title);
int spider_ui_tab_at_x(int x, int window_w);
int spider_ui_screenshot(const char *path, char *err, size_t errlen);

typedef enum {
  SPIDER_MENU_SEPARATOR = 0,
  SPIDER_MENU_CEF,
  SPIDER_MENU_OPEN_TAB,
  SPIDER_MENU_OPEN_BACKGROUND,
  SPIDER_MENU_OPEN_PRIVATE,
  SPIDER_MENU_COPY,
  SPIDER_MENU_DOWNLOAD,
  SPIDER_MENU_SEARCH,
  SPIDER_MENU_BOOKMARK,
  SPIDER_MENU_PRINT,
  SPIDER_MENU_VIEW_SOURCE,
  SPIDER_MENU_DEVTOOLS,
  SPIDER_MENU_EDITOR,
  SPIDER_MENU_LUA
} spider_menu_action_t;

enum { SPIDER_MEDIA_NONE = 0, SPIDER_MEDIA_IMAGE, SPIDER_MEDIA_VIDEO, SPIDER_MEDIA_AUDIO };

enum {
  SPIDER_EDIT_UNDO = 1 << 0,
  SPIDER_EDIT_REDO = 1 << 1,
  SPIDER_EDIT_CUT = 1 << 2,
  SPIDER_EDIT_COPY = 1 << 3,
  SPIDER_EDIT_PASTE = 1 << 4,
  SPIDER_EDIT_SELECT_ALL = 1 << 5
};

enum {
  SPIDER_CEF_BACK = 100,
  SPIDER_CEF_FORWARD = 101,
  SPIDER_CEF_RELOAD = 102,
  SPIDER_CEF_UNDO = 110,
  SPIDER_CEF_REDO = 111,
  SPIDER_CEF_CUT = 112,
  SPIDER_CEF_COPY = 113,
  SPIDER_CEF_PASTE = 114,
  SPIDER_CEF_SELECT_ALL = 117
};

typedef struct {
  char *label;
  spider_menu_action_t action;
  int cef_id;
  char *arg;
  int enabled;
  int lua_id;
} spider_menu_item_t;

typedef struct {
  int editable;
  int media;
  int edit_flags;
  int can_back;
  int can_forward;
  int x;
  int y;
  char *link;
  char *src;
  char *selection;
  char *page_url;
  GPtrArray *spelling;
} spider_menu_info_t;

struct _cef_context_menu_params_t;
struct _cef_menu_model_t;
struct _cef_run_context_menu_callback_t;
GPtrArray *spider_menu_build(const spider_menu_info_t *info);
void spider_menu_add_lua_item(GPtrArray *items, const char *label, int lua_id);
void spider_menu_info_clear(spider_menu_info_t *info);
int spider_menu_open(spider_client_t *client, struct _cef_context_menu_params_t *params,
                     struct _cef_menu_model_t *model,
                     struct _cef_run_context_menu_callback_t *callback);
int spider_menu_is_open(void);
GPtrArray *spider_menu_items(void);
int spider_menu_selected(void);
void spider_menu_select(int index);
void spider_menu_move(int delta);
void spider_menu_activate(int index);
void spider_menu_close(void);
void spider_menu_tab_closed(spider_client_t *client);
void spider_ui_menu_show(int dip_x, int dip_y);
void spider_ui_debug_click(int x, int y, int right);
void spider_lua_menu_items(GPtrArray *items, const spider_menu_info_t *info);
void spider_lua_menu_activate(int lua_id, spider_client_t *tab, const spider_menu_info_t *info);
void spider_ui_set_favicon(spider_client_t *client, const void *rgba, int width, int height);
void spider_favicon_urls_changed(spider_client_t *client, cef_string_list_t urls);
void spider_ui_enter_custom_mode(int bind_mode);
void spider_lua_mode_changed(const char *left, const char *entered);
void spider_ime_commit(spider_client_t *client, const char *utf8);
void spider_ime_composition(spider_client_t *client, const char *utf8, int cursor, int length);
void spider_ime_cancel(spider_client_t *client);
void spider_ime_bounds(int x, int y, int w, int h);
void spider_hints_repaint(spider_client_t *client);
void spider_open_external(const char *url);
int spider_should_open_external(const char *url);
void spider_apply_site(spider_client_t *client);
void spider_apply_cookies(void);
void spider_apply_color_scheme(void);
void spider_inject_content(spider_client_t *client);
void spider_page_message(spider_client_t *client, const char *message);
void spider_tab_goto(int number);
void spider_buffer(const char *stem);
int spider_is_local_address(const char *text);
char *spider_startpage_html(const char *logo_uri);
char *spider_startpage_template_path(void);
const char *spider_startpage_starter(void);
void spider_ui_entry_paste(const char *text);
void spider_ui_entry_paste_clipboard(void);
void spider_ui_entry_jump(int to_end);
void spider_ui_entry_delete(void);
void spider_edit_field(spider_client_t *client);
int spider_take_editor_title(spider_client_t *client, const char *title);
void spider_show_help(void);
void spider_list_move(int delta);
void spider_list_open(void);
void spider_list_cancel(void);
void spider_leave_mode(spider_client_t *client);
void spider_close_overlay(spider_client_t *client);
void spider_run_command(spider_client_t *client, const char *line);
void spider_complete(int direction);
void spider_reopen_tab(void);
void spider_remember_closed(const char *url, int index);
spider_client_t *spider_tab_create_at(const char *url, int index);
void spider_ui_focus_browser(spider_client_t *client);
void spider_resize_browser(spider_client_t *client);

void spider_try_boot(void);
spider_client_t *spider_tab_active(void);
spider_client_t *spider_tab_by_id(int id);
spider_client_t *spider_tab_for_browser(cef_browser_t *browser);
char *spider_user_agent_for_url(const char *url);
const char *spider_mode_name(spider_mode_t mode);
int spider_lua_emit(const char *event, spider_client_t *tab, const char *a, const char *b);
char *spider_lua_call_format(const char *field, spider_client_t *tab, const char *a);
spider_client_t *spider_tab_create(const char *url);
spider_client_t *spider_tab_create_private(const char *url);
void spider_tab_focus_last(void);
void spider_tab_move(spider_client_t *client, int index);
void spider_tab_only(spider_client_t *keep);
void spider_tab_devtools(spider_client_t *client, int toggle, int x, int y);
void spider_tabs_close_devtools(void);
struct _cef_client_t *spider_devtools_client(void);
int spider_tab_force_close(void);
void spider_tab_close_forced(spider_client_t *client);
GPid spider_editor_spawn(const char *path);
void spider_print_pdf(spider_client_t *client, const char *path);
typedef void (*spider_spawn_done_fn)(int code, const char *out, const char *err, void *data);

typedef struct {
  const char *cwd;
  char **env;
  const char *stdin_data;
  size_t stdin_len;
  int userscript;
  spider_client_t *tab;
} spider_spawn_opts_t;

int spider_spawn_argv(char **argv, const spider_spawn_opts_t *opts, spider_spawn_done_fn done,
                      void *data);
int spider_spawn_kill(int id, int sig);
void spider_spawn_count(spider_client_t *client, const char *arg, int count);
int spider_spawn_message(spider_client_t *client, const char *message);
void spider_tab_mute(spider_client_t *client);
void spider_tab_close(spider_client_t *client);
void spider_tab_wake(spider_client_t *client);
int spider_tab_sleep_message(spider_client_t *client, const char *message);
int spider_tabs_sleep_now(int index);
void spider_tab_step(int delta);
void spider_tabs_close_all(void);
int spider_tab_count(void);
int spider_tab_index(spider_client_t *client);
spider_client_t *spider_tab_at(int index);
void spider_tab_select(int index);
void spider_tab_on_created(spider_client_t *client, cef_browser_t *browser);
void spider_tab_on_closed(spider_client_t *client);
void spider_tab_set_url(spider_client_t *client, const char *url);
void spider_tab_set_title(spider_client_t *client, const char *title);
void spider_tab_set_loading(spider_client_t *client, int loading);
void spider_open_url(spider_client_t *client, const char *text);

int spider_handle_key(spider_client_t *client, const cef_key_event_t *event);
int spider_map_sdl_key(int scancode, int keycode, uint16_t mod, int repeat,
                       cef_key_event_t *out);

void spider_request_quit(void);
char *spider_ipc_encode(const char *target, const char *cwd, int argc, char **argv);
char **spider_ipc_decode(const char *line);
char *spider_ipc_resolve_arg(const char *arg, const char *cwd);
int spider_ipc_send(const char *target, int argc, char **argv);
void spider_ipc_listen(void);
void spider_ipc_stop(void);
int spider_sandbox_usable(const char *exe_dir, char *why, size_t why_len);
void spider_note_tab_closed(void);

cef_app_t *spider_app_create(void);
void spider_pump_arm(void);
spider_client_t *spider_client_create(void);

char *spider_state_path(const char *name);
void spider_set_string(char **slot, const char *value);
int spider_url_host(const char *url, char *out, size_t len);
void spider_open_with_system(const char *target);

void spider_bookmark_add(spider_client_t *client);
void spider_bookmark_delete(spider_client_t *client, const char *url);
int spider_prompt_delete_bookmark(void);
void spider_bookmarks_complete(const char *text, spider_match_add_fn add, void *data);
int spider_bookmarks_merge(GPtrArray *urls, GPtrArray *titles);
void spider_quickmark_open(const char *name);
void spider_quickmark_save(const char *name);
int spider_capture_mark(void);
void spider_capture_mark_key(const char *token);

void spider_password_fill(spider_client_t *client);
void spider_login_offer(const char *host, const char *user, const char *pass);
enum { SPIDER_LOGIN_SKIP = 0, SPIDER_LOGIN_NEW, SPIDER_LOGIN_UPDATE };
int spider_login_decide(const char *const *users, const char *const *passes, int count,
                        const char *user, const char *pass);
void spider_show_logins(spider_client_t *client);
void spider_save_login(spider_client_t *client, const char *spec);
int spider_login_pick_count(void);
const char *spider_login_pick_label(int index);
void spider_login_pick_finish(const char *value);
int spider_login_store(const char *url, const char *user, const char *pass);
void spider_login_confirm(int yes);

void spider_show_downloads(void);
void spider_downloads_move(int delta);
void spider_downloads_open(void);
char *spider_download_directory(void);
void spider_download_start(cef_download_item_t *item,
                           const cef_string_t *suggested_name,
                           cef_before_download_callback_t *callback);
void spider_download_update(cef_download_item_t *item,
                            cef_download_item_callback_t *callback);

void spider_import_bookmarks(const char *arg);
void spider_import_logins(const char *arg);
void spider_import_delete_finish(int yes);

enum { SPIDER_CLICK_NONE = 0, SPIDER_CLICK_LINK, SPIDER_CLICK_CONTROL, SPIDER_CLICK_OTHER };
const char *spider_site_of(const char *host);
int spider_same_site(const char *a, const char *b);
const char *spider_guard_click_script(void);
int spider_guard_click_message(spider_client_t *client, const char *message);
int spider_guard_navigation(spider_client_t *client, const char *url, int user_gesture,
                            int is_redirect, unsigned int transition);
int spider_guard_popup(spider_client_t *opener, const char *url, int user_gesture);
void spider_guard_answer(int answer);

const char *spider_page_watch_script(void);
int spider_page_state_message(spider_client_t *client, const char *message);
void spider_page_state_url_changed(spider_client_t *client, const char *old_url,
                                   const char *new_url);
int spider_page_ask_close(spider_client_t *client);
void spider_page_close_answer(int yes);
int spider_page_ask_quit(void);
void spider_page_quit_answer(int yes);
void spider_page_unload_answer(int yes);
struct _cef_jsdialog_handler_t *spider_jsdialog_handler(void);

#endif
