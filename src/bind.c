#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  int mode;
  char *keys;
  char *command;
  char *help;
  int saved;
  char *owner;
} spider_bind_t;

#define N SPIDER_BIND_NORMAL
#define C SPIDER_BIND_CARET
#define P SPIDER_BIND_PASSTHROUGH
#define I SPIDER_BIND_INSERT

static const spider_bind_t k_defaults[] = {
    {N, (char *)"j", (char *)"scroll 0 72", (char *)"Scroll down."},
    {N, (char *)"k", (char *)"scroll 0 -72", (char *)"Scroll up."},
    {N, (char *)"h", (char *)"scroll -72 0", (char *)"Scroll left."},
    {N, (char *)"l", (char *)"scroll 72 0", (char *)"Scroll right."},
    {N, (char *)"down", (char *)"scroll 0 72", (char *)"Scroll down."},
    {N, (char *)"up", (char *)"scroll 0 -72", (char *)"Scroll up."},
    {N, (char *)"left", (char *)"scroll -72 0", (char *)"Scroll left."},
    {N, (char *)"right", (char *)"scroll 72 0", (char *)"Scroll right."},
    {N, (char *)"space", (char *)"scroll-page 1", (char *)"Page down."},
    {N, (char *)"shift-space", (char *)"scroll-page -1", (char *)"Page up."},
    {N, (char *)"g", (char *)"scroll-end top", (char *)"Top of the page."},
    {N, (char *)"G", (char *)"scroll-end bottom", (char *)"Bottom of the page."},
    {N, (char *)"r", (char *)"reload", (char *)"Reload."},
    {N, (char *)"H", (char *)"back", (char *)"Back."},
    {N, (char *)"L", (char *)"forward", (char *)"Forward."},
    {N, (char *)"+", (char *)"zoom 1", (char *)"Zoom in."},
    {N, (char *)"-", (char *)"zoom -1", (char *)"Zoom out."},
    {N, (char *)"0", (char *)"zoom 0", (char *)"Reset zoom."},
    {N, (char *)"o", (char *)"prompt-open", (char *)"Open a URL or search."},
    {N, (char *)"t", (char *)"prompt-tab", (char *)"Open a URL in a new tab."},
    {N, (char *)"/", (char *)"prompt-find", (char *)"Find on the page."},
    {N, (char *)"n", (char *)"find-next", (char *)"Next match."},
    {N, (char *)"y", (char *)"yank", (char *)"Copy the current URL."},
    {N, (char *)"i", (char *)"insert", (char *)"Insert mode."},
    {N, (char *)"f", (char *)"hint", (char *)"Follow a hinted link."},
    {N, (char *)"b", (char *)"prompt-bookmark", (char *)"Open a bookmark."},
    {N, (char *)"m", (char *)"bookmark-add", (char *)"Bookmark this page."},
    {N, (char *)"d", (char *)"downloads", (char *)"Show downloads."},
    {N, (char *)"p", (char *)"password-fill", (char *)"Fill a saved login."},
    {N, (char *)"u", (char *)"tab-undo", (char *)"Reopen the last closed tab."},
    {N, (char *)"w", (char *)"tab-close", (char *)"Close the current tab."},
    {N, (char *)"tab", (char *)"tab-next", (char *)"Next tab."},
    {N, (char *)"shift-tab", (char *)"tab-prev", (char *)"Previous tab."},
    {N, (char *)":", (char *)"prompt-command", (char *)"Run a command."},
    {N, (char *)"?", (char *)"help", (char *)"Show or hide this list."},
    {N, (char *)"escape", (char *)"stop", (char *)"Stop loading and leave the current mode."},
    {N, (char *)"ctrl-q", (char *)"quit", (char *)"Quit."},
    {N, (char *)"ctrl-c", (char *)"copy", (char *)"Copy the selected text."},
    {N, (char *)"ctrl-v", (char *)"paste", (char *)"Paste."},

    {C, (char *)"h", (char *)"caret-move left character", (char *)"Left."},
    {C, (char *)"l", (char *)"caret-move right character", (char *)"Right."},
    {C, (char *)"j", (char *)"caret-move forward line", (char *)"Down."},
    {C, (char *)"k", (char *)"caret-move backward line", (char *)"Up."},
    {C, (char *)"left", (char *)"caret-move left character", (char *)"Left."},
    {C, (char *)"right", (char *)"caret-move right character", (char *)"Right."},
    {C, (char *)"down", (char *)"caret-move forward line", (char *)"Down."},
    {C, (char *)"up", (char *)"caret-move backward line", (char *)"Up."},
    {C, (char *)"w", (char *)"caret-move forward word", (char *)"Next word."},
    {C, (char *)"e", (char *)"caret-move forward word", (char *)"End of word."},
    {C, (char *)"b", (char *)"caret-move backward word", (char *)"Previous word."},
    {C, (char *)"0", (char *)"caret-move backward lineboundary", (char *)"Start of line."},
    {C, (char *)"$", (char *)"caret-move forward lineboundary", (char *)"End of line."},
    {C, (char *)"(", (char *)"caret-move backward sentence", (char *)"Previous sentence."},
    {C, (char *)")", (char *)"caret-move forward sentence", (char *)"Next sentence."},
    {C, (char *)"{", (char *)"caret-move backward paragraph", (char *)"Previous paragraph."},
    {C, (char *)"}", (char *)"caret-move forward paragraph", (char *)"Next paragraph."},
    {C, (char *)"g g", (char *)"caret-move backward documentboundary", (char *)"Start of document."},
    {C, (char *)"G", (char *)"caret-move forward documentboundary", (char *)"End of document."},
    {C, (char *)"v", (char *)"caret-toggle", (char *)"Toggle selection."},
    {C, (char *)"V", (char *)"caret-toggle line", (char *)"Toggle line selection."},
    {C, (char *)"o", (char *)"caret-swap", (char *)"Swap selection ends."},
    {C, (char *)"y", (char *)"caret-yank", (char *)"Copy the selection."},
    {C, (char *)"Y", (char *)"caret-yank primary", (char *)"Copy the selection to the primary selection."},
    {C, (char *)"return", (char *)"caret-follow", (char *)"Follow the selected link."},
    {C, (char *)"escape", (char *)"stop", (char *)"Leave caret mode."},
    {C, (char *)"ctrl-c", (char *)"copy", (char *)"Copy the selected text."},

    {P, (char *)"shift-escape", (char *)"stop", (char *)"Leave passthrough mode."},

    {I, (char *)"ctrl-e", (char *)"edit", (char *)"Edit the field in the editor."},
    {I, (char *)"escape", (char *)"stop", (char *)"Leave insert mode."},
    {0, NULL, NULL, NULL}};

#undef N
#undef C
#undef P
#undef I

typedef struct {
  int mode;
  char *keys;
  int saved;
  char *owner;
} spider_unbound_t;

static spider_bind_t *g_custom = NULL;
static int g_custom_count = 0;
static spider_unbound_t *g_unbound = NULL;
static int g_unbound_count = 0;

typedef struct {
  char *name;
  char *label;
  int passthrough;
} bind_mode_t;

static GPtrArray *g_modes = NULL;

static void free_mode(gpointer data) {
  bind_mode_t *m = data;
  g_free(m->name);
  g_free(m->label);
  g_free(m);
}

static void ensure_modes(void) {
  if (g_modes) {
    return;
  }
  g_modes = g_ptr_array_new_with_free_func(free_mode);
  static const struct {
    const char *name;
    const char *label;
    int passthrough;
  } builtins[] = {{"normal", "N", 0}, {"caret", "C", 0}, {"passthrough", "P", 1}, {"insert", "I", 1}};
  for (size_t i = 0; i < G_N_ELEMENTS(builtins); i++) {
    bind_mode_t *m = g_new0(bind_mode_t, 1);
    m->name = g_strdup(builtins[i].name);
    m->label = g_strdup(builtins[i].label);
    m->passthrough = builtins[i].passthrough;
    g_ptr_array_add(g_modes, m);
  }
}

int spider_bind_mode_from_name(const char *name) {
  ensure_modes();
  if (!name || !name[0]) {
    return SPIDER_BIND_NORMAL;
  }
  for (guint i = 0; i < g_modes->len; i++) {
    bind_mode_t *m = g_ptr_array_index(g_modes, i);
    if (strcmp(m->name, name) == 0) {
      return (int)i;
    }
  }
  return -1;
}

int spider_bind_mode_define(const char *name, const char *label, int passthrough) {
  ensure_modes();
  int id = spider_bind_mode_from_name(name);
  if (id >= 0 && id < SPIDER_BIND_BUILTIN_COUNT) {
    return -1;
  }
  bind_mode_t *m;
  if (id >= 0) {
    m = g_ptr_array_index(g_modes, (guint)id);
    g_free(m->label);
  } else {
    m = g_new0(bind_mode_t, 1);
    m->name = g_strdup(name);
    g_ptr_array_add(g_modes, m);
    id = (int)g_modes->len - 1;
  }
  m->label = g_strdup(label && label[0] ? label : name);
  m->passthrough = passthrough;
  return id;
}

const char *spider_bind_mode_name(int mode) {
  ensure_modes();
  return mode >= 0 && (guint)mode < g_modes->len
             ? ((bind_mode_t *)g_ptr_array_index(g_modes, (guint)mode))->name
             : "normal";
}

const char *spider_bind_mode_label(int mode) {
  ensure_modes();
  return mode >= 0 && (guint)mode < g_modes->len
             ? ((bind_mode_t *)g_ptr_array_index(g_modes, (guint)mode))->label
             : "N";
}

int spider_bind_mode_passthrough(int mode) {
  ensure_modes();
  return mode >= 0 && (guint)mode < g_modes->len &&
         ((bind_mode_t *)g_ptr_array_index(g_modes, (guint)mode))->passthrough;
}

void spider_bind_modes_reset_custom(void) {
  ensure_modes();
  for (int i = g_custom_count - 1; i >= 0; i--) {
    if (g_custom[i].mode >= SPIDER_BIND_BUILTIN_COUNT) {
      g_free(g_custom[i].keys);
      g_free(g_custom[i].command);
      g_free(g_custom[i].help);
      g_free(g_custom[i].owner);
      memmove(&g_custom[i], &g_custom[i + 1],
              sizeof(g_custom[0]) * (size_t)(g_custom_count - i - 1));
      g_custom_count--;
    }
  }
  if (g_modes->len > SPIDER_BIND_BUILTIN_COUNT) {
    g_ptr_array_remove_range(g_modes, SPIDER_BIND_BUILTIN_COUNT,
                             g_modes->len - SPIDER_BIND_BUILTIN_COUNT);
  }
}

static int same_keys(const char *a, const char *b) {
  return a && b && strcmp(a, b) == 0;
}

static int is_unbound(int mode, const char *keys) {
  for (int i = 0; i < g_unbound_count; i++) {
    if (g_unbound[i].mode == mode && same_keys(g_unbound[i].keys, keys)) {
      return 1;
    }
  }
  return 0;
}

static void remove_custom(int i) {
  g_free(g_custom[i].keys);
  g_free(g_custom[i].command);
  g_free(g_custom[i].help);
  g_free(g_custom[i].owner);
  memmove(&g_custom[i], &g_custom[i + 1], sizeof(g_custom[0]) * (size_t)(g_custom_count - i - 1));
  g_custom_count--;
}

static void remove_unbound(int i) {
  g_free(g_unbound[i].keys);
  g_free(g_unbound[i].owner);
  memmove(&g_unbound[i], &g_unbound[i + 1],
          sizeof(g_unbound[0]) * (size_t)(g_unbound_count - i - 1));
  g_unbound_count--;
}

void spider_bind_reset_for_test(void) {
  while (g_custom_count > 0) {
    remove_custom(g_custom_count - 1);
  }
  g_free(g_custom);
  g_custom = NULL;
  while (g_unbound_count > 0) {
    remove_unbound(g_unbound_count - 1);
  }
  g_free(g_unbound);
  g_unbound = NULL;
  if (g_modes) {
    spider_bind_modes_reset_custom();
  }
}

void spider_bind_clear_layer(spider_layer_t layer) {
  int saved = layer == SPIDER_LAYER_SAVED;
  for (int i = g_custom_count - 1; i >= 0; i--) {
    if (g_custom[i].saved == saved) {
      remove_custom(i);
    }
  }
  for (int i = g_unbound_count - 1; i >= 0; i--) {
    if (g_unbound[i].saved == saved) {
      remove_unbound(i);
    }
  }
}

const char *spider_bind_lookup_mode(int mode, const char *keys) {
  if (!keys || !keys[0] || is_unbound(mode, keys)) {
    return NULL;
  }
  for (int pass = 0; pass < 2; pass++) {
    for (int i = 0; i < g_custom_count; i++) {
      if (g_custom[i].saved == pass && g_custom[i].mode == mode &&
          same_keys(g_custom[i].keys, keys)) {
        return g_custom[i].command;
      }
    }
  }
  for (int i = 0; k_defaults[i].keys; i++) {
    if (k_defaults[i].mode == mode && same_keys(k_defaults[i].keys, keys)) {
      return k_defaults[i].command;
    }
  }
  return NULL;
}

const char *spider_bind_lookup(const char *keys) {
  return spider_bind_lookup_mode(SPIDER_BIND_NORMAL, keys);
}

static int has_prefix(const char *keys, const char *stem, size_t n) {
  return strncmp(keys, stem, n) == 0 && (keys[n] == ' ' || keys[n] == '\0');
}

int spider_bind_is_prefix_mode(int mode, const char *keys) {
  if (!keys || !keys[0]) {
    return 0;
  }
  size_t n = strlen(keys);
  for (int i = 0; i < g_custom_count; i++) {
    if (g_custom[i].mode == mode && !is_unbound(mode, g_custom[i].keys) &&
        has_prefix(g_custom[i].keys, keys, n) && g_custom[i].keys[n] == ' ') {
      return 1;
    }
  }
  for (int i = 0; k_defaults[i].keys; i++) {
    if (k_defaults[i].mode == mode && !is_unbound(mode, k_defaults[i].keys) &&
        has_prefix(k_defaults[i].keys, keys, n) && k_defaults[i].keys[n] == ' ') {
      return 1;
    }
  }
  return 0;
}

int spider_bind_is_prefix(const char *keys) {
  return spider_bind_is_prefix_mode(SPIDER_BIND_NORMAL, keys);
}

static void drop_unbound(int mode, const char *keys, int saved) {
  for (int i = 0; i < g_unbound_count; i++) {
    if (g_unbound[i].mode == mode && g_unbound[i].saved == saved &&
        same_keys(g_unbound[i].keys, keys)) {
      remove_unbound(i);
      return;
    }
  }
}

static int bind_layer(int mode, const char *keys, const char *command, const char *help,
                      int saved, const char *owner) {
  if (!keys || !keys[0] || !command) {
    return 1;
  }
  drop_unbound(mode, keys, saved);
  if (!saved) {
    drop_unbound(mode, keys, 1);
  }
  for (int i = 0; i < g_custom_count; i++) {
    if (g_custom[i].mode == mode && g_custom[i].saved == saved &&
        same_keys(g_custom[i].keys, keys)) {
      g_free(g_custom[i].command);
      g_free(g_custom[i].help);
      g_free(g_custom[i].owner);
      g_custom[i].command = g_strdup(command);
      g_custom[i].help = g_strdup(help ? help : "");
      g_custom[i].owner = g_strdup(owner);
      return 1;
    }
  }
  g_custom = g_renew(spider_bind_t, g_custom, g_custom_count + 1);
  g_custom[g_custom_count].mode = mode;
  g_custom[g_custom_count].keys = g_strdup(keys);
  g_custom[g_custom_count].command = g_strdup(command);
  g_custom[g_custom_count].help = g_strdup(help ? help : "");
  g_custom[g_custom_count].saved = saved;
  g_custom[g_custom_count].owner = g_strdup(owner);
  g_custom_count++;
  return 1;
}

static int unbind_layer(int mode, const char *keys, int saved, const char *owner) {
  if (!keys || !keys[0]) {
    return 1;
  }
  for (int i = g_custom_count - 1; i >= 0; i--) {
    if (g_custom[i].mode == mode && same_keys(g_custom[i].keys, keys) &&
        (saved || !g_custom[i].saved)) {
      remove_custom(i);
    }
  }
  for (int i = 0; i < g_unbound_count; i++) {
    if (g_unbound[i].mode == mode && g_unbound[i].saved == saved &&
        same_keys(g_unbound[i].keys, keys)) {
      return 1;
    }
  }
  g_unbound = g_renew(spider_unbound_t, g_unbound, g_unbound_count + 1);
  g_unbound[g_unbound_count].mode = mode;
  g_unbound[g_unbound_count].keys = g_strdup(keys);
  g_unbound[g_unbound_count].saved = saved;
  g_unbound[g_unbound_count].owner = g_strdup(owner);
  g_unbound_count++;
  return 1;
}

int spider_bind_set_owned(const char *mode_name, const char *keys, const char *command,
                          const char *help, const char *owner) {
  int mode = spider_bind_mode_from_name(mode_name);
  return mode < 0 ? 0 : bind_layer(mode, keys, command, help, 0, owner);
}

int spider_bind_set_mode(const char *mode_name, const char *keys, const char *command,
                         const char *help) {
  return spider_bind_set_owned(mode_name, keys, command, help, NULL);
}

int spider_bind_set_saved(const char *mode_name, const char *keys, const char *command) {
  int mode = spider_bind_mode_from_name(mode_name);
  return mode < 0 ? 0 : bind_layer(mode, keys, command, NULL, 1, NULL);
}

void spider_bind_set(const char *keys, const char *command) {
  spider_bind_set_mode(NULL, keys, command, NULL);
}

int spider_unbind_owned(const char *mode_name, const char *keys, const char *owner) {
  int mode = spider_bind_mode_from_name(mode_name);
  return mode < 0 ? 0 : unbind_layer(mode, keys, 0, owner);
}

int spider_unbind_mode(const char *mode_name, const char *keys) {
  return spider_unbind_owned(mode_name, keys, NULL);
}

int spider_unbind_saved(const char *mode_name, const char *keys) {
  int mode = spider_bind_mode_from_name(mode_name);
  return mode < 0 ? 0 : unbind_layer(mode, keys, 1, NULL);
}

void spider_bind_drop_owner(const char *owner) {
  if (!owner) {
    return;
  }
  for (int i = g_custom_count - 1; i >= 0; i--) {
    if (!g_custom[i].saved && spider_same_owner(g_custom[i].owner, owner)) {
      remove_custom(i);
    }
  }
  for (int i = g_unbound_count - 1; i >= 0; i--) {
    if (!g_unbound[i].saved && spider_same_owner(g_unbound[i].owner, owner)) {
      remove_unbound(i);
    }
  }
}

void spider_unbind(const char *keys) {
  spider_unbind_mode(NULL, keys);
}

int spider_bind_parse(const char *text, char **buf, char **mode, char **keys, char **command) {
  *buf = g_strdup(text ? text : "");
  *mode = NULL;
  *keys = NULL;
  *command = NULL;
  char *p = *buf;
  while (*p == ' ') {
    p++;
  }
  char *colon_token_end = strchr(p, ' ');
  size_t first_len = colon_token_end ? (size_t)(colon_token_end - p) : strlen(p);
  if (first_len > 1 && p[first_len - 1] == ':' && p[0] != '"') {
    p[first_len - 1] = '\0';
    *mode = p;
    p += first_len;
    while (*p == ' ') {
      p++;
    }
  }
  if (*p == '"') {
    char *end = strchr(p + 1, '"');
    if (!end) {
      return 0;
    }
    *end = '\0';
    *keys = p + 1;
    p = end + 1;
  } else {
    *keys = p;
    while (*p && *p != ' ') {
      p++;
    }
    if (*p) {
      *p++ = '\0';
    }
  }
  while (*p == ' ') {
    p++;
  }
  *command = *p ? p : NULL;
  char *k = *keys;
  char *w = k;
  for (char *r = k; *r; r++) {
    if (*r == ' ' && (w == k || w[-1] == ' ')) {
      continue;
    }
    *w++ = *r;
  }
  while (w > k && w[-1] == ' ') {
    w--;
  }
  *w = '\0';
  return (*keys)[0] != '\0';
}

int spider_bind_config_line(int unbind, const char *rest, spider_layer_t layer, char *err,
                            size_t errlen) {
  char *buf = NULL;
  char *mode = NULL;
  char *keys = NULL;
  char *command = NULL;
  int ok = spider_bind_parse(rest, &buf, &mode, &keys, &command);
  if (ok && !unbind && !command) {
    ok = 0;
  }
  if (!ok) {
    snprintf(err, errlen, unbind ? "unbind [MODE:] KEYS" : "bind [MODE:] KEYS COMMAND");
    g_free(buf);
    return 0;
  }
  int bind_mode = spider_bind_mode_from_name(mode);
  if (bind_mode < 0) {
    snprintf(err, errlen, "unknown mode: %s", mode);
    g_free(buf);
    return 0;
  }
  int saved = layer == SPIDER_LAYER_SAVED;
  if (unbind) {
    unbind_layer(bind_mode, keys, saved, NULL);
  } else {
    bind_layer(bind_mode, keys, command, NULL, saved, NULL);
  }
  g_free(buf);
  return 1;
}

static void append_keys(GString *out, const char *keys) {
  if (strchr(keys, ' ')) {
    g_string_append_printf(out, "\"%s\"", keys);
  } else {
    g_string_append(out, keys);
  }
}

void spider_bind_config_dump(GString *out) {
  for (int i = 0; i < g_custom_count; i++) {
    if (!g_custom[i].saved) {
      continue;
    }
    g_string_append(out, "bind ");
    if (g_custom[i].mode != SPIDER_BIND_NORMAL) {
      g_string_append_printf(out, "%s: ", spider_bind_mode_name(g_custom[i].mode));
    }
    append_keys(out, g_custom[i].keys);
    g_string_append_printf(out, " %s\n", g_custom[i].command);
  }
  for (int i = 0; i < g_unbound_count; i++) {
    if (!g_unbound[i].saved) {
      continue;
    }
    g_string_append(out, "unbind ");
    if (g_unbound[i].mode != SPIDER_BIND_NORMAL) {
      g_string_append_printf(out, "%s: ", spider_bind_mode_name(g_unbound[i].mode));
    }
    append_keys(out, g_unbound[i].keys);
    g_string_append_c(out, '\n');
  }
}

void spider_expand_template(const char *line, const char *url, const char *title,
                            char *out, size_t out_len) {
  if (!out || out_len == 0) {
    return;
  }
  out[0] = '\0';
  if (!line) {
    return;
  }
  if (!url) {
    url = "";
  }
  if (!title) {
    title = "";
  }
  GString *buf = g_string_new("");
  for (const char *p = line; *p;) {
    if (strncmp(p, "{url}", 5) == 0) {
      g_string_append(buf, url);
      p += 5;
    } else if (strncmp(p, "{title}", 7) == 0) {
      g_string_append(buf, title);
      p += 7;
    } else {
      g_string_append_c(buf, *p);
      p++;
    }
  }
  snprintf(out, out_len, "%s", buf->str);
  g_string_free(buf, TRUE);
}

typedef struct {
  int mode;
  const char *keys;
  const char *command;
  const char *help;
} key_row_t;

static int collect(key_row_t *rows, int max) {
  int n = 0;
  for (int i = 0; k_defaults[i].keys; i++) {
    const spider_bind_t *b = &k_defaults[i];
    if (is_unbound(b->mode, b->keys)) {
      continue;
    }
    int overridden = 0;
    for (int j = 0; j < g_custom_count; j++) {
      if (g_custom[j].mode == b->mode && same_keys(g_custom[j].keys, b->keys)) {
        overridden = 1;
      }
    }
    if (overridden) {
      continue;
    }
    if (rows && n < max) {
      rows[n] = (key_row_t){b->mode, b->keys, b->command, b->help};
    }
    n++;
  }
  for (int i = 0; i < g_custom_count; i++) {
    const spider_bind_t *b = &g_custom[i];
    if (rows && n < max) {
      const spider_cmd_t *cmd = spider_command_find(b->command);
      const char *help = b->help && b->help[0] ? b->help : NULL;
      if (!help && cmd && (cmd->flags & SPIDER_CMD_HIDDEN)) {
        help = cmd->help;
      }
      rows[n] = (key_row_t){b->mode, b->keys, b->command, help ? help : b->command};
    }
    n++;
  }
  return n;
}

int spider_key_count(void) {
  return collect(NULL, 0);
}

static key_row_t row_at(int index) {
  int n = collect(NULL, 0);
  key_row_t *rows = g_new0(key_row_t, n > 0 ? n : 1);
  collect(rows, n);
  key_row_t row = {0, "", "", ""};
  if (index >= 0 && index < n) {
    row = rows[index];
  }
  g_free(rows);
  return row;
}

const char *spider_key_name(int index) {
  static char buf[192];
  key_row_t row = row_at(index);
  if (row.mode == SPIDER_BIND_NORMAL) {
    snprintf(buf, sizeof(buf), "%s", row.keys);
  } else {
    snprintf(buf, sizeof(buf), "%s: %s", spider_bind_mode_name(row.mode), row.keys);
  }
  return buf;
}

const char *spider_key_action(int index) {
  static char buf[512];
  key_row_t row = row_at(index);
  snprintf(buf, sizeof(buf), "%s", row.help ? row.help : "");
  return buf;
}
