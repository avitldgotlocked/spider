#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "include/capi/cef_context_menu_handler_capi.h"

static void item_free(gpointer data) {
  spider_menu_item_t *item = data;
  g_free(item->label);
  g_free(item->arg);
  g_free(item);
}

static void add(GPtrArray *items, const char *label, spider_menu_action_t action, int cef_id,
                const char *arg, int enabled) {
  spider_menu_item_t *item = g_new0(spider_menu_item_t, 1);
  item->label = g_strdup(label);
  item->action = action;
  item->cef_id = cef_id;
  item->arg = arg ? g_strdup(arg) : NULL;
  item->enabled = enabled;
  item->lua_id = 0;
  g_ptr_array_add(items, item);
}

static void separator(GPtrArray *items) {
  if (items->len == 0) {
    return;
  }
  spider_menu_item_t *last = g_ptr_array_index(items, items->len - 1);
  if (last->action != SPIDER_MENU_SEPARATOR) {
    add(items, "", SPIDER_MENU_SEPARATOR, 0, NULL, 0);
  }
}

static int looks_like_url(const char *text) {
  if (!text || !text[0] || strchr(text, ' ') || strchr(text, '\n') || strlen(text) > 2000) {
    return 0;
  }
  return strstr(text, "://") != NULL || (strchr(text, '.') && !g_str_has_suffix(text, "."));
}

static char *quoted_excerpt(const char *text) {
  char *flat = g_strdup(text);
  for (char *p = flat; *p; p++) {
    if (*p == '\n' || *p == '\t' || *p == '\r') {
      *p = ' ';
    }
  }
  g_strstrip(flat);
  char *out;
  if (g_utf8_strlen(flat, -1) > 30) {
    char *cut = g_utf8_substring(flat, 0, 30);
    out = g_strdup_printf("\"%s...\"", cut);
    g_free(cut);
  } else {
    out = g_strdup_printf("\"%s\"", flat);
  }
  g_free(flat);
  return out;
}

static void add_media(GPtrArray *items, const spider_menu_info_t *info) {
  const char *noun = info->media == SPIDER_MEDIA_VIDEO   ? "video"
                     : info->media == SPIDER_MEDIA_AUDIO ? "audio"
                                                         : "image";
  char label[64];
  snprintf(label, sizeof(label), "Open %s in new tab", noun);
  add(items, label, SPIDER_MENU_OPEN_TAB, 0, info->src, 1);
  snprintf(label, sizeof(label), "Save %s", noun);
  add(items, label, SPIDER_MENU_DOWNLOAD, 0, info->src, 1);
  snprintf(label, sizeof(label), "Copy %s address", noun);
  add(items, label, SPIDER_MENU_COPY, 0, info->src, 1);
}

GPtrArray *spider_menu_build(const spider_menu_info_t *info) {
  GPtrArray *items = g_ptr_array_new_with_free_func(item_free);
  int has_link = info->link && info->link[0];
  int has_media = info->media != SPIDER_MEDIA_NONE && info->src && info->src[0];
  int has_selection = info->selection && info->selection[0];

  if (info->editable) {
    for (guint i = 0; info->spelling && i < info->spelling->len; i++) {
      const spider_menu_item_t *s = g_ptr_array_index(info->spelling, i);
      add(items, s->label, SPIDER_MENU_CEF, s->cef_id, NULL, 1);
    }
    separator(items);
    int e = info->edit_flags;
    add(items, "Undo", SPIDER_MENU_CEF, SPIDER_CEF_UNDO, NULL, !!(e & SPIDER_EDIT_UNDO));
    add(items, "Redo", SPIDER_MENU_CEF, SPIDER_CEF_REDO, NULL, !!(e & SPIDER_EDIT_REDO));
    separator(items);
    add(items, "Cut", SPIDER_MENU_CEF, SPIDER_CEF_CUT, NULL, !!(e & SPIDER_EDIT_CUT));
    add(items, "Copy", SPIDER_MENU_CEF, SPIDER_CEF_COPY, NULL, !!(e & SPIDER_EDIT_COPY));
    add(items, "Paste", SPIDER_MENU_CEF, SPIDER_CEF_PASTE, NULL, !!(e & SPIDER_EDIT_PASTE));
    add(items, "Select all", SPIDER_MENU_CEF, SPIDER_CEF_SELECT_ALL, NULL,
        !!(e & SPIDER_EDIT_SELECT_ALL));
    separator(items);
    add(items, "Edit in your editor", SPIDER_MENU_EDITOR, 0, NULL, 1);
  } else {
    if (has_link) {
      add(items, "Open link in new tab", SPIDER_MENU_OPEN_TAB, 0, info->link, 1);
      add(items, "Open link in background tab", SPIDER_MENU_OPEN_BACKGROUND, 0, info->link, 1);
      add(items, "Open link in private tab", SPIDER_MENU_OPEN_PRIVATE, 0, info->link, 1);
      add(items, "Copy link address", SPIDER_MENU_COPY, 0, info->link, 1);
      add(items, "Save link", SPIDER_MENU_DOWNLOAD, 0, info->link, 1);
      separator(items);
    }
    if (has_media) {
      add_media(items, info);
      separator(items);
    }
    if (has_selection) {
      add(items, "Copy", SPIDER_MENU_COPY, 0, info->selection, 1);
      char *excerpt = quoted_excerpt(info->selection);
      char *label = g_strdup_printf("Search for %s", excerpt);
      add(items, label, SPIDER_MENU_SEARCH, 0, info->selection, 1);
      g_free(label);
      if (looks_like_url(info->selection)) {
        label = g_strdup_printf("Open %s", excerpt);
        add(items, label, SPIDER_MENU_OPEN_TAB, 0, info->selection, 1);
        g_free(label);
      }
      g_free(excerpt);
      separator(items);
    }
    if (!has_link && !has_media && !has_selection) {
      add(items, "Back", SPIDER_MENU_CEF, SPIDER_CEF_BACK, NULL, !!info->can_back);
      add(items, "Forward", SPIDER_MENU_CEF, SPIDER_CEF_FORWARD, NULL, !!info->can_forward);
      add(items, "Reload", SPIDER_MENU_CEF, SPIDER_CEF_RELOAD, NULL, 1);
      separator(items);
      add(items, "Bookmark this page", SPIDER_MENU_BOOKMARK, 0, NULL, 1);
      add(items, "Copy page address", SPIDER_MENU_COPY, 0, info->page_url, 1);
      add(items, "Save page as PDF", SPIDER_MENU_PRINT, 0, NULL, 1);
      add(items, "View page source", SPIDER_MENU_VIEW_SOURCE, 0, NULL, 1);
      separator(items);
    }
  }
  separator(items);
  add(items, "Inspect", SPIDER_MENU_DEVTOOLS, 0, NULL, 1);
  return items;
}

void spider_menu_add_lua_item(GPtrArray *items, const char *label, int lua_id) {
  guint at = items->len;
  if (at > 0) {
    spider_menu_item_t *last = g_ptr_array_index(items, items->len - 1);
    if (last->action == SPIDER_MENU_DEVTOOLS) {
      at = items->len - 1;
    }
  }
  spider_menu_item_t *item = g_new0(spider_menu_item_t, 1);
  item->label = g_strdup(label);
  item->action = SPIDER_MENU_LUA;
  item->enabled = 1;
  item->lua_id = lua_id;
  g_ptr_array_insert(items, (gint)at, item);
  if (at > 0) {
    spider_menu_item_t *before = g_ptr_array_index(items, at - 1);
    if (before->action != SPIDER_MENU_SEPARATOR && before->action != SPIDER_MENU_LUA) {
      spider_menu_item_t *sep = g_new0(spider_menu_item_t, 1);
      sep->label = g_strdup("");
      sep->action = SPIDER_MENU_SEPARATOR;
      g_ptr_array_insert(items, (gint)at, sep);
    }
  }
}

void spider_menu_info_clear(spider_menu_info_t *info) {
  g_free(info->link);
  g_free(info->src);
  g_free(info->selection);
  g_free(info->page_url);
  if (info->spelling) {
    g_ptr_array_free(info->spelling, TRUE);
  }
  memset(info, 0, sizeof(*info));
}

static struct {
  int open;
  int tab_id;
  spider_menu_info_t info;
  GPtrArray *items;
  int selected;
  cef_run_context_menu_callback_t *callback;
} g_menu;

static char *take(cef_string_userfree_t raw) {
  char *text = spider_cef_to_utf8(raw);
  spider_userfree_free(raw);
  return text;
}

static void finish_callback(int cef_id) {
  cef_run_context_menu_callback_t *callback = g_menu.callback;
  g_menu.callback = NULL;
  if (!callback) {
    return;
  }
  if (cef_id > 0) {
    callback->cont(callback, cef_id, EVENTFLAG_NONE);
  } else {
    callback->cancel(callback);
  }
  callback->base.release(&callback->base);
}

static void close_state(void) {
  g_menu.open = 0;
  if (g_menu.items) {
    g_ptr_array_free(g_menu.items, TRUE);
    g_menu.items = NULL;
  }
  spider_menu_info_clear(&g_menu.info);
  g_menu.selected = -1;
}

void spider_menu_close(void) {
  if (!g_menu.open) {
    return;
  }
  finish_callback(0);
  close_state();
  spider_ui_refresh();
}

int spider_menu_is_open(void) {
  return g_menu.open;
}

GPtrArray *spider_menu_items(void) {
  return g_menu.open ? g_menu.items : NULL;
}

int spider_menu_selected(void) {
  return g_menu.selected;
}

void spider_menu_select(int index) {
  if (g_menu.open && index >= -1 && (index < 0 || (guint)index < g_menu.items->len)) {
    g_menu.selected = index;
  }
}

void spider_menu_move(int delta) {
  if (!g_menu.open || g_menu.items->len == 0) {
    return;
  }
  int n = (int)g_menu.items->len;
  int i = g_menu.selected;
  for (int step = 0; step < n; step++) {
    i = i < 0 ? (delta > 0 ? 0 : n - 1) : ((i + delta) % n + n) % n;
    spider_menu_item_t *item = g_ptr_array_index(g_menu.items, (guint)i);
    if (item->action != SPIDER_MENU_SEPARATOR && item->enabled) {
      g_menu.selected = i;
      return;
    }
  }
}

int spider_menu_open(spider_client_t *client, struct _cef_context_menu_params_t *params,
                     struct _cef_menu_model_t *model,
                     struct _cef_run_context_menu_callback_t *callback) {
  if (g_menu.open) {
    spider_menu_close();
  }
  spider_menu_info_t *info = &g_menu.info;
  memset(info, 0, sizeof(*info));
  cef_context_menu_type_flags_t flags = params->get_type_flags(params);
  info->x = params->get_xcoord(params);
  info->y = params->get_ycoord(params);
  info->editable = (flags & CM_TYPEFLAG_EDITABLE) != 0;
  info->link = take(params->get_link_url(params));
  info->src = take(params->get_source_url(params));
  info->selection = take(params->get_selection_text(params));
  info->page_url = take(params->get_page_url(params));
  switch (params->get_media_type(params)) {
  case CM_MEDIATYPE_IMAGE:
    info->media = SPIDER_MEDIA_IMAGE;
    break;
  case CM_MEDIATYPE_VIDEO:
    info->media = SPIDER_MEDIA_VIDEO;
    break;
  case CM_MEDIATYPE_AUDIO:
    info->media = SPIDER_MEDIA_AUDIO;
    break;
  default:
    info->media = SPIDER_MEDIA_NONE;
  }
  cef_context_menu_edit_state_flags_t edit = params->get_edit_state_flags(params);
  info->edit_flags = (edit & CM_EDITFLAG_CAN_UNDO ? SPIDER_EDIT_UNDO : 0) |
                     (edit & CM_EDITFLAG_CAN_REDO ? SPIDER_EDIT_REDO : 0) |
                     (edit & CM_EDITFLAG_CAN_CUT ? SPIDER_EDIT_CUT : 0) |
                     (edit & CM_EDITFLAG_CAN_COPY ? SPIDER_EDIT_COPY : 0) |
                     (edit & CM_EDITFLAG_CAN_PASTE ? SPIDER_EDIT_PASTE : 0) |
                     (edit & CM_EDITFLAG_CAN_SELECT_ALL ? SPIDER_EDIT_SELECT_ALL : 0);
  if (client && client->browser) {
    info->can_back = client->browser->can_go_back(client->browser);
    info->can_forward = client->browser->can_go_forward(client->browser);
  }
  if (info->editable && model) {
    info->spelling = g_ptr_array_new_with_free_func(item_free);
    size_t count = model->get_count(model);
    for (size_t i = 0; i < count; i++) {
      int id = model->get_command_id_at(model, i);
      if ((id >= MENU_ID_SPELLCHECK_SUGGESTION_0 && id <= MENU_ID_SPELLCHECK_SUGGESTION_LAST) ||
          id == MENU_ID_ADD_TO_DICTIONARY) {
        spider_menu_item_t *s = g_new0(spider_menu_item_t, 1);
        s->label = id == MENU_ID_ADD_TO_DICTIONARY ? g_strdup("Add to dictionary")
                                                   : take(model->get_label_at(model, i));
        s->cef_id = id;
        g_ptr_array_add(info->spelling, s);
      }
    }
  }
  g_menu.items = spider_menu_build(info);
  spider_lua_menu_items(g_menu.items, info);
  g_menu.tab_id = client ? client->id : 0;
  g_menu.selected = -1;
  callback->base.add_ref(&callback->base);
  g_menu.callback = callback;
  g_menu.open = 1;
  spider_ui_menu_show(info->x, info->y);
  return 1;
}

static void open_in_tab(const char *url, int background, int is_private) {
  char normalized[8192];
  spider_normalize_url(url, normalized, sizeof(normalized));
  spider_client_t *before = spider_tab_active();
  if (is_private) {
    spider_tab_create_private(normalized);
  } else {
    spider_tab_create(normalized);
  }
  if (background && before) {
    spider_tab_select(spider_tab_index(before));
  }
}

void spider_menu_activate(int index) {
  if (!g_menu.open || index < 0 || (guint)index >= g_menu.items->len) {
    return;
  }
  spider_menu_item_t *chosen = g_ptr_array_index(g_menu.items, (guint)index);
  if (chosen->action == SPIDER_MENU_SEPARATOR || !chosen->enabled) {
    return;
  }
  spider_menu_action_t action = chosen->action;
  int cef_id = chosen->cef_id;
  int lua_id = chosen->lua_id;
  char *arg = g_strdup(chosen->arg);
  spider_menu_info_t info = g_menu.info;
  memset(&g_menu.info, 0, sizeof(g_menu.info));
  spider_client_t *client = spider_tab_by_id(g_menu.tab_id);
  finish_callback(action == SPIDER_MENU_CEF ? cef_id : 0);
  close_state();
  spider_ui_refresh();

  switch (action) {
  case SPIDER_MENU_OPEN_TAB:
    open_in_tab(arg, 0, 0);
    break;
  case SPIDER_MENU_OPEN_BACKGROUND:
    open_in_tab(arg, 1, 0);
    break;
  case SPIDER_MENU_OPEN_PRIVATE:
    open_in_tab(arg, 0, 1);
    break;
  case SPIDER_MENU_COPY:
    SDL_SetClipboardText(arg ? arg : "");
    spider_ui_flash("copied");
    break;
  case SPIDER_MENU_DOWNLOAD:
    spider_download_url(client, arg);
    break;
  case SPIDER_MENU_SEARCH: {
    char *line = g_strdup_printf("open -t %s", arg ? arg : "");
    char *flat = g_strdelimit(line, "\n\r\t", ' ');
    spider_run_command(client, flat);
    g_free(line);
    break;
  }
  case SPIDER_MENU_BOOKMARK:
    spider_bookmark_add(client);
    break;
  case SPIDER_MENU_PRINT:
    spider_print_pdf(client, NULL);
    break;
  case SPIDER_MENU_VIEW_SOURCE:
    spider_run_command(client, "view-source");
    break;
  case SPIDER_MENU_DEVTOOLS:
    spider_tab_devtools(client, 0, info.x, info.y);
    break;
  case SPIDER_MENU_EDITOR:
    spider_ui_set_mode(SPIDER_MODE_INSERT);
    spider_edit_field(client);
    break;
  case SPIDER_MENU_LUA:
    spider_lua_menu_activate(lua_id, client, &info);
    break;
  case SPIDER_MENU_CEF:
  case SPIDER_MENU_SEPARATOR:
    break;
  }
  spider_menu_info_clear(&info);
  g_free(arg);
}

void spider_menu_tab_closed(spider_client_t *client) {
  if (g_menu.open && client && client->id == g_menu.tab_id) {
    spider_menu_close();
  }
}
