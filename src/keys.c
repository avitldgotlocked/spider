#include "spider.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum {
  SPIDER_VK_BACK = 0x08,
  SPIDER_VK_TAB = 0x09,
  SPIDER_VK_RETURN = 0x0D,
  SPIDER_VK_ESCAPE = 0x1B,
  SPIDER_VK_SPACE = 0x20,
  SPIDER_VK_LEFT = 0x25,
  SPIDER_VK_UP = 0x26,
  SPIDER_VK_RIGHT = 0x27,
  SPIDER_VK_DOWN = 0x28,
  SPIDER_VK_PRIOR = 0x21,
  SPIDER_VK_NEXT = 0x22,
  SPIDER_VK_END = 0x23,
  SPIDER_VK_HOME = 0x24,
  SPIDER_VK_INSERT = 0x2D,
  SPIDER_VK_DELETE = 0x2E,
  SPIDER_VK_F1 = 0x70,
  SPIDER_VK_F12 = 0x7B,
  SPIDER_VK_NUMPAD0 = 0x60,
  SPIDER_VK_ADD = 0x6B,
  SPIDER_VK_SUBTRACT = 0x6D,
  SPIDER_VK_OEM_PLUS = 0xBB,
  SPIDER_VK_OEM_MINUS = 0xBD,
  SPIDER_VK_OEM_2 = 0xBF
};

static char g_chord[128];

static int is_down(const cef_key_event_t *event) {
  return event->type == KEYEVENT_RAWKEYDOWN;
}

static int shift_down(const cef_key_event_t *event) {
  return (event->modifiers & EVENTFLAG_SHIFT_DOWN) != 0;
}

static int ctrl_down(const cef_key_event_t *event) {
  return (event->modifiers & EVENTFLAG_CONTROL_DOWN) != 0;
}

static int alt_down(const cef_key_event_t *event) {
  return (event->modifiers & EVENTFLAG_ALT_DOWN) != 0 ||
         (event->modifiers & EVENTFLAG_COMMAND_DOWN) != 0;
}

static int repeated(const cef_key_event_t *event) {
  return (event->modifiers & EVENTFLAG_IS_REPEAT) != 0;
}

static uint32_t glyph(const cef_key_event_t *event) {
  if (event->character) {
    return event->character;
  }
  return event->unmodified_character;
}

static int once(const cef_key_event_t *event) {
  return !repeated(event);
}

int spider_key_token(const cef_key_event_t *event, char *out, size_t out_len) {
  if (!event || !out || out_len == 0) {
    return 0;
  }
  out[0] = '\0';
  int key = event->windows_key_code;
  uint32_t ch = glyph(event);
  int shift = shift_down(event);
  int ctrl = ctrl_down(event);
  int alt = alt_down(event);
  const char *name = NULL;
  char letter[4];
  char fkey[8];
  if (key >= SPIDER_VK_F1 && key <= SPIDER_VK_F12 && !event->character) {
    snprintf(fkey, sizeof(fkey), "f%d", key - SPIDER_VK_F1 + 1);
    name = fkey;
  } else if (key == SPIDER_VK_ESCAPE) {
    name = "escape";
  } else if (key == SPIDER_VK_TAB) {
    name = "tab";
  } else if (key == SPIDER_VK_RETURN) {
    name = "return";
  } else if (key == SPIDER_VK_BACK) {
    name = "backspace";
  } else if (key == SPIDER_VK_SPACE) {
    name = "space";
  } else if (key == SPIDER_VK_LEFT) {
    name = "left";
  } else if (key == SPIDER_VK_UP) {
    name = "up";
  } else if (key == SPIDER_VK_RIGHT) {
    name = "right";
  } else if (key == SPIDER_VK_DOWN) {
    name = "down";
  } else if (key == SPIDER_VK_INSERT) {
    name = "insert";
  } else if (key == SPIDER_VK_DELETE) {
    name = "delete";
  } else if (key == SPIDER_VK_HOME) {
    name = "home";
  } else if (key == SPIDER_VK_END) {
    name = "end";
  } else if (key == SPIDER_VK_PRIOR) {
    name = "pageup";
  } else if (key == SPIDER_VK_NEXT) {
    name = "pagedown";
  } else if (key >= 'A' && key <= 'Z' && !ctrl && !alt) {
    letter[0] = (char)(shift ? key : key - 'A' + 'a');
    letter[1] = '\0';
    name = letter;
    shift = 0;
  } else if (ch && ch < 127) {
    letter[0] = (char)ch;
    letter[1] = '\0';
    name = letter;
    if (ch != ' ') {
      shift = 0;
    }
  } else {
    return 0;
  }
  snprintf(out, out_len, "%s%s%s%s", ctrl ? "ctrl-" : "", alt ? "alt-" : "",
           shift ? "shift-" : "", name);
  return out[0] != '\0';
}

static int g_count = 0;

static void update_keystring(void) {
  spider_ui_t *ui = spider_ui();
  if (g_count > 0 && g_chord[0]) {
    snprintf(ui->keystring, sizeof(ui->keystring), "%d%s", g_count, g_chord);
  } else if (g_count > 0) {
    snprintf(ui->keystring, sizeof(ui->keystring), "%d", g_count);
  } else {
    snprintf(ui->keystring, sizeof(ui->keystring), "%s", g_chord);
  }
}

static char *g_pending_cmd = NULL;
static int g_pending_mode = 0;
static int g_pending_client = 0;
static guint g_pending_timer = 0;

static void cancel_pending(void) {
  if (g_pending_timer) {
    g_source_remove(g_pending_timer);
    g_pending_timer = 0;
  }
  g_free(g_pending_cmd);
  g_pending_cmd = NULL;
}

void spider_keys_reset(void) {
  cancel_pending();
  g_chord[0] = '\0';
  g_count = 0;
  update_keystring();
}

static void run_bound(spider_client_t *client, const char *command) {
  int count = g_count;
  char *copy = g_strdup(command);
  cancel_pending();
  g_chord[0] = '\0';
  g_count = 0;
  update_keystring();
  spider_run_command_count(client, copy, count);
  g_free(copy);
}

void spider_keys_flush_pending(void) {
  if (!g_pending_cmd) {
    return;
  }
  char *command = g_pending_cmd;
  g_pending_cmd = NULL;
  g_pending_timer = 0;
  spider_client_t *client = spider_tab_by_id(g_pending_client);
  run_bound(client ? client : spider_tab_active(), command);
  g_free(command);
}

static gboolean pending_fire(gpointer data) {
  (void)data;
  g_pending_timer = 0;
  spider_keys_flush_pending();
  return G_SOURCE_REMOVE;
}

static void hold(spider_client_t *client, int mode, const char *keys, const char *command,
                 int timeout) {
  cancel_pending();
  snprintf(g_chord, sizeof(g_chord), "%s", keys);
  g_pending_cmd = g_strdup(command);
  g_pending_mode = mode;
  g_pending_client = client ? client->id : 0;
  g_pending_timer = g_timeout_add((guint)timeout, pending_fire, NULL);
  update_keystring();
}

static int handle_token(spider_client_t *client, int mode, const char *token, int counts) {
  if (g_pending_cmd && g_pending_mode != mode) {
    cancel_pending();
    g_chord[0] = '\0';
  }
  if (counts && !g_chord[0] && token[0] >= '0' && token[0] <= '9' && !token[1] &&
      (token[0] != '0' || g_count > 0)) {
    if (g_count < 100000) {
      g_count = g_count * 10 + (token[0] - '0');
    }
    update_keystring();
    return 1;
  }
  int timeout = spider_setting_int("keys.timeout", NULL);
  char next[192];
  if (g_chord[0]) {
    snprintf(next, sizeof(next), "%s %s", g_chord, token);
  } else {
    snprintf(next, sizeof(next), "%s", token);
  }
  const char *command = spider_bind_lookup_mode(mode, next);
  int prefix = spider_bind_is_prefix_mode(mode, next);
  if (command && prefix && timeout > 0) {
    hold(client, mode, next, command, timeout);
    return 1;
  }
  if (command) {
    run_bound(client, command);
    return 1;
  }
  if (prefix) {
    cancel_pending();
    snprintf(g_chord, sizeof(g_chord), "%s", next);
    update_keystring();
    return 1;
  }
  if (g_chord[0]) {
    if (g_pending_cmd) {
      spider_keys_flush_pending();
    } else {
      cancel_pending();
      g_chord[0] = '\0';
    }
    return handle_token(client, mode, token, counts);
  }
  g_count = 0;
  update_keystring();
  return 0;
}

static void command_key(const cef_key_event_t *event) {
  int key = event->windows_key_code;
  if (key == SPIDER_VK_DELETE && shift_down(event) && spider_prompt_delete_bookmark()) {
    return;
  }
  if (key == SPIDER_VK_ESCAPE) {
    spider_leave_mode(spider_tab_active());
    return;
  }
  if (key == SPIDER_VK_RETURN) {
    spider_ui_submit_command();
    return;
  }
  if (key == SPIDER_VK_BACK) {
    spider_ui_entry_backspace();
    return;
  }
  if (key == SPIDER_VK_DELETE) {
    spider_ui_entry_delete();
    return;
  }
  if (key == SPIDER_VK_HOME || key == SPIDER_VK_END) {
    spider_ui_entry_jump(key == SPIDER_VK_END);
    return;
  }
  if (key == SPIDER_VK_LEFT) {
    spider_ui_entry_move(-1);
    return;
  }
  if (key == SPIDER_VK_RIGHT) {
    spider_ui_entry_move(1);
    return;
  }
  if (key == SPIDER_VK_TAB || key == SPIDER_VK_UP || key == SPIDER_VK_DOWN) {
    int direction = (key == SPIDER_VK_UP || (key == SPIDER_VK_TAB && shift_down(event)))
                        ? -1
                        : 1;
    spider_complete(direction);
    return;
  }
}

static void hint_key(spider_client_t *client, const cef_key_event_t *event) {
  int key = event->windows_key_code;
  if (key == SPIDER_VK_ESCAPE) {
    spider_leave_mode(client);
    return;
  }
  if (key == SPIDER_VK_RETURN) {
    spider_hints_follow(client, spider_ui_hint());
    return;
  }
  if (key == SPIDER_VK_BACK) {
    spider_ui_hint_back();
    return;
  }
  uint32_t ch = glyph(event);
  if (ch >= 'A' && ch <= 'Z') {
    ch = ch - 'A' + 'a';
  }
  if (spider_hint_char_ok(ch)) {
    spider_ui_hint_add((char)ch);
  }
}

static void list_key(spider_client_t *client, const cef_key_event_t *event) {
  spider_mode_t mode = spider_ui()->mode;
  int key = event->windows_key_code;
  uint32_t ch = glyph(event);
  if (key == SPIDER_VK_ESCAPE) {
    spider_leave_mode(client);
    return;
  }
  if (mode == SPIDER_MODE_HELP && ch == '?') {
    spider_close_overlay(client);
    return;
  }
  if (key == 'J' || key == SPIDER_VK_DOWN) {
    spider_list_move(1);
    return;
  }
  if (key == 'K' || key == SPIDER_VK_UP) {
    spider_list_move(-1);
    return;
  }
  if (mode == SPIDER_MODE_DOWNLOADS && !shift_down(event) && key == 'D') {
    spider_list_cancel();
    return;
  }
  if (mode == SPIDER_MODE_DOWNLOADS && !shift_down(event) && key == 'O') {
    spider_list_open();
    return;
  }
  if (mode == SPIDER_MODE_HISTORY &&
      (key == SPIDER_VK_RETURN || (!shift_down(event) && key == 'O'))) {
    spider_list_open();
  }
}

int spider_handle_key(spider_client_t *client, const cef_key_event_t *event) {
  spider_mode_t mode = spider_ui()->mode;
  int to_page = mode == SPIDER_MODE_INSERT || mode == SPIDER_MODE_PASSTHROUGH;
  if (!event || !is_down(event)) {
    return to_page ? 0 : 1;
  }

  char token[64];
  int have_token = spider_key_token(event, token, sizeof(token));

  if (spider_menu_is_open()) {
    if (have_token) {
      if (strcmp(token, "j") == 0 || strcmp(token, "down") == 0 || strcmp(token, "tab") == 0) {
        spider_menu_move(1);
      } else if (strcmp(token, "k") == 0 || strcmp(token, "up") == 0 ||
                 strcmp(token, "shift-tab") == 0) {
        spider_menu_move(-1);
      } else if (strcmp(token, "return") == 0 || strcmp(token, "space") == 0) {
        spider_menu_activate(spider_menu_selected());
      } else if (strcmp(token, "escape") == 0) {
        spider_menu_close();
      }
      spider_ui_refresh();
    }
    return 1;
  }

  if (spider_ui_perm_open()) {
    if (have_token) {
      if (strcmp(token, "y") == 0) {
        spider_ui_perm_answer(1);
      } else if (strcmp(token, "n") == 0 || strcmp(token, "escape") == 0) {
        spider_ui_perm_answer(0);
      } else if (strcmp(token, "ctrl-q") == 0) {
        spider_request_quit();
      }
    }
    return 1;
  }

  if (mode == SPIDER_MODE_CONFIRM) {
    if (have_token) {
      if (strcmp(token, "y") == 0) {
        spider_ui_confirm_finish(1);
      } else if (strcmp(token, "n") == 0 || strcmp(token, "escape") == 0) {
        spider_ui_confirm_finish(0);
      } else if ((strcmp(token, "a") == 0 || strcmp(token, "b") == 0) &&
                 strcmp(spider_ui()->confirm_kind, "redirect") == 0) {
        spider_ui_confirm_finish(token[0] == 'a' ? 2 : 3);
      } else if (strcmp(token, "ctrl-q") == 0) {
        spider_request_quit();
      }
    }
    return 1;
  }

  if (have_token && once(event) && spider_marks_capture_key(client, token)) {
    return 1;
  }

  if (spider_capture_mark() && once(event)) {
    if (have_token) {
      spider_capture_mark_key(token);
    }
    return 1;
  }

  if (have_token && mode != SPIDER_MODE_COMMAND &&
      spider_lua_emit("key", client, token, spider_mode_name(mode)) > 0) {
    return 1;
  }

  if (mode == SPIDER_MODE_INSERT || mode == SPIDER_MODE_PASSTHROUGH) {
    int bind_mode = mode == SPIDER_MODE_INSERT ? SPIDER_BIND_INSERT : SPIDER_BIND_PASSTHROUGH;
    const char *command = have_token ? spider_bind_lookup_mode(bind_mode, token) : NULL;
    if (command && once(event)) {
      spider_run_command(client, command);
      return 1;
    }
    return 0;
  }
  if (mode == SPIDER_MODE_COMMAND) {
    int key = event->windows_key_code;
    int paste = (ctrl_down(event) && !alt_down(event) && key == 'V') ||
                (shift_down(event) && !ctrl_down(event) && key == SPIDER_VK_INSERT);
    if (paste) {
      if (once(event)) {
        spider_ui_entry_paste_clipboard();
      }
    } else if (ctrl_down(event) && !alt_down(event) && key == 'D') {
      if (once(event)) {
        spider_prompt_delete_bookmark();
      }
    } else if (!alt_down(event) && !ctrl_down(event)) {
      command_key(event);
    }
    return 1;
  }
  if (mode == SPIDER_MODE_HINTS) {
    if (!ctrl_down(event) && !alt_down(event)) {
      hint_key(client, event);
    }
    return 1;
  }
  if (mode == SPIDER_MODE_DOWNLOADS ||
      mode == SPIDER_MODE_HELP ||
      mode == SPIDER_MODE_HISTORY) {
    int key = event->windows_key_code;
    int motion = key == 'J' || key == 'K' || key == SPIDER_VK_UP ||
                 key == SPIDER_VK_DOWN;
    if (!ctrl_down(event) && !alt_down(event) && (once(event) || motion)) {
      list_key(client, event);
    }
    return 1;
  }

  if (mode == SPIDER_MODE_LUA_PANEL) {
    if (have_token && (once(event) || strcmp(token, "j") == 0 || strcmp(token, "k") == 0 ||
                       strcmp(token, "down") == 0 || strcmp(token, "up") == 0)) {
      spider_lua_panel_key(client, token);
    }
    return 1;
  }
  if (mode == SPIDER_MODE_CUSTOM) {
    int custom = spider_ui()->custom_mode;
    int passthrough = spider_bind_mode_passthrough(custom);
    if (!have_token) {
      return passthrough ? 0 : 1;
    }
    if (!once(event)) {
      const char *command = g_chord[0] ? NULL : spider_bind_lookup_mode(custom, token);
      if (command) {
        spider_run_command(client, command);
        return 1;
      }
      return passthrough ? 0 : 1;
    }
    int used = handle_token(client, custom, token, !passthrough);
    if (!used && strcmp(token, "escape") == 0) {
      spider_leave_mode(client);
      return 1;
    }
    return used || !passthrough ? 1 : 0;
  }
  int bind_mode = mode == SPIDER_MODE_CARET ? SPIDER_BIND_CARET : SPIDER_BIND_NORMAL;
  if (!have_token) {
    return 1;
  }
  if (!once(event)) {
    if (!g_chord[0]) {
      const char *command = spider_bind_lookup_mode(bind_mode, token);
      if (command && (strncmp(command, "scroll", 6) == 0 ||
                      strncmp(command, "caret-move", 10) == 0)) {
        spider_run_command(client, command);
      }
    }
    return 1;
  }
  handle_token(client, bind_mode, token, 1);
  return 1;
}

int spider_map_sdl_key(int scancode, int keycode, uint16_t mod, int repeat,
                       cef_key_event_t *out) {
  if (!out) {
    return 0;
  }
  memset(out, 0, sizeof(*out));
  out->size = sizeof(*out);
  out->type = KEYEVENT_RAWKEYDOWN;
  out->native_key_code = scancode;
  if (mod & KMOD_SHIFT) {
    out->modifiers |= EVENTFLAG_SHIFT_DOWN;
  }
  if (mod & KMOD_CTRL) {
    out->modifiers |= EVENTFLAG_CONTROL_DOWN;
  }
  if (mod & (KMOD_ALT | KMOD_GUI)) {
    out->modifiers |= EVENTFLAG_ALT_DOWN;
  }
  if (repeat) {
    out->modifiers |= EVENTFLAG_IS_REPEAT;
  }
  if (keycode >= SDLK_a && keycode <= SDLK_z) {
    out->windows_key_code = (int)('A' + (keycode - SDLK_a));
    out->character = (char16_t)((mod & KMOD_SHIFT) ? out->windows_key_code
                                                   : out->windows_key_code + 32);
    out->unmodified_character = out->character;
    return 1;
  }
  if (keycode >= SDLK_0 && keycode <= SDLK_9) {
    static const char shifted[] = ")!@#$%^&*(";
    out->windows_key_code = (int)keycode;
    out->unmodified_character = (char16_t)keycode;
    out->character = (char16_t)((mod & KMOD_SHIFT) ? shifted[keycode - SDLK_0]
                                                   : keycode);
    return 1;
  }
  switch (keycode) {
    case SDLK_ESCAPE:
      out->windows_key_code = SPIDER_VK_ESCAPE;
      break;
    case SDLK_INSERT:
      out->windows_key_code = SPIDER_VK_INSERT;
      break;
    case SDLK_F1:
    case SDLK_F2:
    case SDLK_F3:
    case SDLK_F4:
    case SDLK_F5:
    case SDLK_F6:
    case SDLK_F7:
    case SDLK_F8:
    case SDLK_F9:
    case SDLK_F10:
    case SDLK_F11:
    case SDLK_F12:
      out->windows_key_code = SPIDER_VK_F1 + (int)(keycode - SDLK_F1);
      break;
    case SDLK_DELETE:
      out->windows_key_code = SPIDER_VK_DELETE;
      break;
    case SDLK_HOME:
      out->windows_key_code = SPIDER_VK_HOME;
      break;
    case SDLK_END:
      out->windows_key_code = SPIDER_VK_END;
      break;
    case SDLK_PAGEUP:
      out->windows_key_code = SPIDER_VK_PRIOR;
      break;
    case SDLK_PAGEDOWN:
      out->windows_key_code = SPIDER_VK_NEXT;
      break;
    case SDLK_TAB:
      out->windows_key_code = SPIDER_VK_TAB;
      break;
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
      out->windows_key_code = SPIDER_VK_RETURN;
      out->character = '\r';
      break;
    case SDLK_BACKSPACE:
      out->windows_key_code = SPIDER_VK_BACK;
      break;
    case SDLK_SPACE:
      out->windows_key_code = SPIDER_VK_SPACE;
      out->character = ' ';
      break;
    case SDLK_LEFT:
      out->windows_key_code = SPIDER_VK_LEFT;
      break;
    case SDLK_UP:
      out->windows_key_code = SPIDER_VK_UP;
      break;
    case SDLK_RIGHT:
      out->windows_key_code = SPIDER_VK_RIGHT;
      break;
    case SDLK_DOWN:
      out->windows_key_code = SPIDER_VK_DOWN;
      break;
    case SDLK_PLUS:
    case SDLK_KP_PLUS:
      out->windows_key_code = SPIDER_VK_OEM_PLUS;
      out->character = '+';
      break;
    case SDLK_EQUALS:
      out->windows_key_code = SPIDER_VK_OEM_PLUS;
      out->unmodified_character = '=';
      out->character = (mod & KMOD_SHIFT) ? '+' : '=';
      break;
    case SDLK_MINUS:
    case SDLK_KP_MINUS:
      out->windows_key_code = SPIDER_VK_OEM_MINUS;
      out->unmodified_character = '-';
      out->character = (mod & KMOD_SHIFT) ? '_' : '-';
      break;
    case SDLK_SLASH:
      out->windows_key_code = SPIDER_VK_OEM_2;
      out->unmodified_character = '/';
      out->character = (mod & KMOD_SHIFT) ? '?' : '/';
      break;
    case SDLK_COMMA:
      out->windows_key_code = 0xBC;
      out->unmodified_character = ',';
      out->character = (mod & KMOD_SHIFT) ? '<' : ',';
      break;
    case SDLK_PERIOD:
      out->windows_key_code = 0xBE;
      out->unmodified_character = '.';
      out->character = (mod & KMOD_SHIFT) ? '>' : '.';
      break;
    case SDLK_QUOTE:
      out->windows_key_code = 0xDE;
      out->unmodified_character = '\'';
      out->character = (mod & KMOD_SHIFT) ? '"' : '\'';
      break;
    case SDLK_LEFTBRACKET:
      out->windows_key_code = 0xDB;
      out->unmodified_character = '[';
      out->character = (mod & KMOD_SHIFT) ? '{' : '[';
      break;
    case SDLK_RIGHTBRACKET:
      out->windows_key_code = 0xDD;
      out->unmodified_character = ']';
      out->character = (mod & KMOD_SHIFT) ? '}' : ']';
      break;
    case SDLK_BACKSLASH:
      out->windows_key_code = 0xDC;
      out->unmodified_character = '\\';
      out->character = (mod & KMOD_SHIFT) ? '|' : '\\';
      break;
    case SDLK_BACKQUOTE:
      out->windows_key_code = 0xC0;
      out->unmodified_character = '`';
      out->character = (mod & KMOD_SHIFT) ? '~' : '`';
      break;
    case SDLK_QUESTION:
      out->windows_key_code = SPIDER_VK_OEM_2;
      out->character = '?';
      break;
    case SDLK_COLON:
      out->windows_key_code = 0xBA;
      out->character = ':';
      break;
    case SDLK_SEMICOLON:
      out->windows_key_code = 0xBA;
      out->unmodified_character = ';';
      out->character = (mod & KMOD_SHIFT) ? ':' : ';';
      break;
    default:
      if (keycode >= 32 && keycode < 127) {
        out->windows_key_code = (int)keycode;
        out->character = (char16_t)keycode;
      }
      break;
  }
  if (!out->unmodified_character) {
    out->unmodified_character = out->character;
  }
  return out->windows_key_code != 0 || out->character != 0;
}
