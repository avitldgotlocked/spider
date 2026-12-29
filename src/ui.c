#include "spider.h"

#ifdef _WIN32
#include <windows.h>
#include <timeapi.h>
#include <dwmapi.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <png.h>
#include <SDL_syswm.h>
#include <SDL_ttf.h>

static spider_ui_t g_ui;
static TTF_Font *g_font = NULL;
static GPtrArray *g_seg_left = NULL;
static GPtrArray *g_seg_right = NULL;
static int page_typing(void);
static int g_flashing = 0;
static guint g_flash_id = 0;
static char g_placeholder[64];
static uint32_t g_mouse_mod = 0;
static int g_last_click_x = 0;
static int g_last_click_y = 0;
static uint32_t g_last_click_at = 0;
static int g_click_count = 1;
static int g_page_inside = 0;

static char g_perm_text[1024];
static int g_perm_open = 0;
static int g_panel_lines = 0;
static void (*g_perm_done)(int accept, void *data);
static void *g_perm_data = NULL;
static int g_perm_answered = 0;
static SDL_Rect g_perm_block;
static SDL_Rect g_perm_allow;
static SDL_Rect g_perm_box;
static int g_submitting = 0;
static char g_prompt_label[64];
static void cancel_owned_prompt(spider_prompt_t prompt);

spider_ui_t *spider_ui(void) {
  return &g_ui;
}

static double g_scale = 0;

static double detect_scale(void) {
  double forced = spider_setting_double("ui.scale", NULL);
  if (forced > 0) {
    return forced;
  }
  if (g_ui.window && g_ui.renderer) {
    int ww = 0;
    int dw = 0;
    int h = 0;
    SDL_GetWindowSize(g_ui.window, &ww, &h);
    SDL_GetRendererOutputSize(g_ui.renderer, &dw, &h);
    if (ww > 0 && dw > ww) {
      return (double)dw / ww;
    }
  }
  const char *gdk = getenv("GDK_SCALE");
  if (gdk && atof(gdk) >= 1.0) {
    return atof(gdk);
  }
  if (g_ui.window) {
    float hdpi = 0;
    int display = SDL_GetWindowDisplayIndex(g_ui.window);
    if (display >= 0 && SDL_GetDisplayDPI(display, NULL, &hdpi, NULL) == 0 && hdpi > 120) {
      double scale = hdpi / 96.0;
      return (double)((int)(scale * 4 + 0.5)) / 4.0;
    }
  }
  return 1.0;
}

double spider_ui_scale(void) {
  if (g_scale <= 0) {
    g_scale = g_ui.window ? detect_scale() : 1.0;
    if (g_scale < 0.5) {
      g_scale = 0.5;
    }
  }
  return g_scale;
}

static void font_cache_clear(void);
static void text_cache_clear(void);

static void rescale(void) {
  g_scale = 0;
  font_cache_clear();
  spider_ui_theme_changed("fonts.size");
  int count = spider_tab_count();
  for (int i = 0; i < count; i++) {
    spider_resize_browser(spider_tab_at(i));
  }
}

static int scaled(int value) {
  return (int)(value * spider_ui_scale() + 0.5);
}

void spider_ui_layout(int width, int height, int panel_open, spider_layout_t *out) {
  memset(out, 0, sizeof(*out));
  if (width < 1) {
    width = 1;
  }
  if (height < 1) {
    height = 1;
  }
  out->width = width;
  out->height = height;
  const char *position = spider_setting_get("tabs.position", NULL);
  int bottom = position && strcmp(position, "bottom") == 0;
  int left = position && strcmp(position, "left") == 0;
  int right = position && strcmp(position, "right") == 0;
  int hidden = position && strcmp(position, "hidden") == 0;
  const char *show = spider_setting_get("tabs.show", NULL);
  if (show && strcmp(show, "multiple") == 0 && spider_tab_count() < 2) {
    hidden = 1;
  }
  out->progress_h = scaled(SPIDER_PROGRESS_H);
  out->status_h = scaled(spider_setting_int("statusbar.height", NULL));
  out->status_y = height - out->status_h;
  out->page_x = 0;
  out->page_w = width;
  out->tab_x = 0;
  out->tab_w = width;
  int chrome;
  int bottom_edge;
  if ((left || right) && !hidden) {
    out->vertical = 1;
    out->tab_w = scaled(spider_setting_int("tabs.width", NULL));
    if (out->tab_w > width / 2) {
      out->tab_w = width / 2;
    }
    out->tab_y = 0;
    out->tab_h = out->status_y > 0 ? out->status_y : 0;
    out->tab_x = left ? 0 : width - out->tab_w;
    out->page_x = left ? out->tab_w : 0;
    out->page_w = width - out->tab_w;
    out->progress_y = 0;
    chrome = out->progress_h;
    bottom_edge = out->status_y;
  } else {
    out->tab_h = hidden ? 0 : scaled(spider_setting_int("tabs.height", NULL));
    if (bottom) {
      out->tab_y = out->status_y - out->tab_h;
      out->progress_y = 0;
      chrome = out->progress_h;
      bottom_edge = out->tab_y;
    } else {
      out->tab_y = 0;
      out->progress_y = out->tab_h;
      chrome = out->tab_h + out->progress_h;
      bottom_edge = out->status_y;
    }
  }
  out->panel_h = panel_open ? scaled(SPIDER_PANEL_H) : 0;
  if (out->panel_h > bottom_edge - chrome) {
    out->panel_h = bottom_edge - chrome;
    if (out->panel_h < 0) {
      out->panel_h = 0;
    }
  }
  out->panel_y = bottom_edge - out->panel_h;
  out->page_y = chrome;
  out->page_h = out->panel_y - chrome;
  if (out->page_h < 1) {
    out->page_h = 1;
  }
  if (out->page_w < 1) {
    out->page_w = 1;
  }
}

static void current_layout(spider_layout_t *out) {
  spider_ui_layout(g_ui.width, g_ui.height, g_ui.panel_open, out);
}

enum { SPIDER_PANEL_ROW = 16 };

static int panel_pad(void) {
  return scaled(spider_setting_int("panel.padding", NULL));
}

static void use_font(int el);

static int panel_row_h(void) {
  use_font(3 );
  int h = SPIDER_PANEL_ROW;
  if (g_font) {
    int skip = TTF_FontLineSkip(g_font);
    int fh = TTF_FontHeight(g_font);
    if (skip > h) {
      h = skip;
    }
    if (fh > h) {
      h = fh;
    }
  }
  return h;
}

static int panel_inner_h(const spider_layout_t *layout) {
  int inner = layout->panel_h - panel_pad() * 2;
  return inner < 0 ? 0 : inner;
}

static int panel_visible_rows(void) {
  spider_layout_t layout;
  current_layout(&layout);
  int row = panel_row_h();
  int rows = panel_inner_h(&layout) / row;
  return rows < 1 ? 1 : rows;
}

static int count_panel_lines(const char *text) {
  if (!text || !text[0]) {
    return 0;
  }
  int n = 0;
  const char *p = text;
  while (p) {
    n++;
    const char *next = strchr(p, '\n');
    if (!next) {
      break;
    }
    p = next + 1;
    if (*p == '\0') {
      break;
    }
  }
  return n;
}

static void clamp_panel_scroll(void) {
  int visible = panel_visible_rows();
  int max_scroll = g_panel_lines - visible;
  if (max_scroll < 0) {
    max_scroll = 0;
  }
  if (g_ui.panel_scroll < 0) {
    g_ui.panel_scroll = 0;
  }
  if (g_ui.panel_scroll > max_scroll) {
    g_ui.panel_scroll = max_scroll;
  }
}

void spider_ui_page_rect(int *x, int *y, int *w, int *h) {
  spider_layout_t layout;
  current_layout(&layout);
  if (x) {
    *x = layout.page_x;
  }
  if (y) {
    *y = layout.page_y;
  }
  if (w) {
    *w = layout.page_w;
  }
  if (h) {
    *h = layout.page_h;
  }
}

uintptr_t spider_ui_native_window(void) {
  if (!g_ui.window) {
    return 0;
  }
  SDL_SysWMinfo info;
  SDL_VERSION(&info.version);
  if (!SDL_GetWindowWMInfo(g_ui.window, &info)) {
    return 0;
  }
#ifdef _WIN32
  if (info.subsystem == SDL_SYSWM_WINDOWS) {
    return (uintptr_t)info.info.win.window;
  }
#else
  if (info.subsystem == SDL_SYSWM_X11) {
    return (uintptr_t)info.info.x11.window;
  }
#endif
  return 0;
}

static SDL_Surface *load_png(const char *path) {
  FILE *file = fopen(path, "rb");
  if (!file) {
    return NULL;
  }
  png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
  if (!png) {
    fclose(file);
    return NULL;
  }
  png_infop info = png_create_info_struct(png);
  if (!info || setjmp(png_jmpbuf(png))) {
    png_destroy_read_struct(&png, info ? &info : NULL, NULL);
    fclose(file);
    return NULL;
  }
  png_init_io(png, file);
  png_read_info(png, info);
  int width = (int)png_get_image_width(png, info);
  int height = (int)png_get_image_height(png, info);
  png_byte color = png_get_color_type(png, info);
  png_byte depth = png_get_bit_depth(png, info);
  if (depth == 16) {
    png_set_strip_16(png);
  }
  if (color == PNG_COLOR_TYPE_PALETTE) {
    png_set_palette_to_rgb(png);
  }
  if (color == PNG_COLOR_TYPE_GRAY && depth < 8) {
    png_set_expand_gray_1_2_4_to_8(png);
  }
  if (png_get_valid(png, info, PNG_INFO_tRNS)) {
    png_set_tRNS_to_alpha(png);
  }
  if (color == PNG_COLOR_TYPE_RGB || color == PNG_COLOR_TYPE_GRAY ||
      color == PNG_COLOR_TYPE_PALETTE) {
    png_set_filler(png, 0xFF, PNG_FILLER_AFTER);
  }
  if (color == PNG_COLOR_TYPE_GRAY || color == PNG_COLOR_TYPE_GRAY_ALPHA) {
    png_set_gray_to_rgb(png);
  }
  png_read_update_info(png, info);
  SDL_Surface *surface =
      SDL_CreateRGBSurfaceWithFormat(0, width, height, 32, SDL_PIXELFORMAT_RGBA32);
  if (!surface) {
    png_destroy_read_struct(&png, &info, NULL);
    fclose(file);
    return NULL;
  }
  png_bytep *rows = png_malloc(png, (png_alloc_size_t)height * sizeof(png_bytep));
  for (int y = 0; y < height; y++) {
    rows[y] = (png_bytep)surface->pixels + y * surface->pitch;
  }
  png_read_image(png, rows);
  png_free(png, rows);
  png_destroy_read_struct(&png, &info, NULL);
  fclose(file);
  return surface;
}

static TTF_Font *open_font_file(const char *path, int size) {
  if (!path || !path[0]) {
    return NULL;
  }
  char *full = path[0] == '~' ? g_build_filename(g_get_home_dir(), path + 1, NULL) : g_strdup(path);
  TTF_Font *font = TTF_OpenFont(full, size);
  if (!font) {
    spider_message(SPIDER_MSG_WARNING, "font %s: %s", full, TTF_GetError());
  }
  g_free(full);
  return font;
}

static TTF_Font *open_font_spec(const char *path, int size) {
  if (size <= 0) {
    size = 13;
  }
  size = scaled(size);
  TTF_Font *font = open_font_file(path, size);
  if (font) {
    return font;
  }
#ifdef _WIN32
  const char *windir = g_getenv("WINDIR");
  char *consolas = g_build_filename(windir ? windir : "C:\\Windows", "Fonts", "consola.ttf", NULL);
  char *courier = g_build_filename(windir ? windir : "C:\\Windows", "Fonts", "cour.ttf", NULL);
  char exe_dir[4096];
  spider_exe_dir(exe_dir, sizeof(exe_dir));
  char *bundled = g_build_filename(exe_dir, "fonts", "DejaVuSansMono.ttf", NULL);
  const char *fallbacks[] = {consolas, bundled, courier, NULL};
#else
  const char *fallbacks[] = {"/usr/share/fonts/dejavu-sans-mono-fonts/DejaVuSansMono.ttf",
                             "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
                             "/usr/share/fonts/liberation-mono-fonts/LiberationMono-Regular.ttf",
                             "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
                             "/usr/share/fonts/dejavu/DejaVuSansMono.ttf", NULL};
#endif
  for (int i = 0; fallbacks[i] && !font; i++) {
    font = TTF_OpenFont(fallbacks[i], size);
  }
#ifdef _WIN32
  g_free(consolas);
  g_free(bundled);
  g_free(courier);
#endif
  return font;
}

typedef enum { FONT_DEFAULT = 0, FONT_TABS, FONT_STATUS, FONT_PANEL, FONT_COUNT } font_el_t;

static GHashTable *g_fonts = NULL;

static void font_cache_clear(void) {
  if (!g_fonts) {
    return;
  }
  GHashTableIter iter;
  gpointer key;
  gpointer value;
  g_hash_table_iter_init(&iter, g_fonts);
  while (g_hash_table_iter_next(&iter, &key, &value)) {
    if (value) {
      TTF_CloseFont(value);
    }
  }
  g_hash_table_remove_all(g_fonts);
  g_font = NULL;
  text_cache_clear();
}

static TTF_Font *font_for(font_el_t el) {
  static const char *keys[FONT_COUNT] = {NULL, "fonts.tabs", "fonts.statusbar", "fonts.panel"};
  char *path = g_strdup(spider_setting_get("fonts.path", NULL));
  int size = spider_setting_int("fonts.size", NULL);
  const char *spec = keys[el] ? spider_setting_get(keys[el], NULL) : NULL;
  if (spec && spec[0]) {
    g_free(path);
    path = g_strdup(spec);
    char *colon = strrchr(path, ':');
    if (colon && colon[1] && strspn(colon + 1, "0123456789") == strlen(colon + 1)) {
      size = atoi(colon + 1);
      *colon = '\0';
    }
  }
  if (!g_fonts) {
    g_fonts = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  }
  char *key = g_strdup_printf("%s\n%d\n%g", path ? path : "", size, spider_ui_scale());
  TTF_Font *font = g_hash_table_lookup(g_fonts, key);
  if (!font && !g_hash_table_contains(g_fonts, key)) {
    font = open_font_spec(path, size);
    g_hash_table_insert(g_fonts, key, font);
    key = NULL;
  }
  g_free(key);
  g_free(path);
  return font;
}

static void use_font(int el) {
  if (!g_ui.renderer) {
    return;
  }
  TTF_Font *font = font_for((font_el_t)el);
  if (font) {
    g_font = font;
  }
}

static TTF_Font *open_font(void) {
  return font_for(FONT_DEFAULT);
}

static void theme_draw_color(const char *name) {
  uint32_t c = spider_setting_color(name);
  SDL_SetRenderDrawBlendMode(g_ui.renderer, (c & 0xff) == 0xff ? SDL_BLENDMODE_NONE
                                                                : SDL_BLENDMODE_BLEND);
  SDL_SetRenderDrawColor(g_ui.renderer, (Uint8)(c >> 24), (Uint8)(c >> 16), (Uint8)(c >> 8),
                         (Uint8)c);
}

static void theme_fill(int x, int y, int w, int h, const char *name) {
  SDL_Rect rect = {x, y, w, h};
  theme_draw_color(name);
  SDL_RenderFillRect(g_ui.renderer, &rect);
}

static int text_y(int bar_y, int bar_h) {
  int fh = g_font ? TTF_FontHeight(g_font) : 15;
  int y = bar_y + (bar_h - fh) / 2;
  return y < bar_y ? bar_y : y;
}

typedef struct {
  SDL_Texture *texture;
  int w;
  int h;
  guint64 used;
} text_entry_t;

static GHashTable *g_text_cache = NULL;
static guint64 g_paint_frame = 0;

static void text_entry_free(gpointer data) {
  text_entry_t *entry = data;
  if (entry->texture) {
    SDL_DestroyTexture(entry->texture);
  }
  g_free(entry);
}

static void text_cache_clear(void) {
  if (g_text_cache) {
    g_hash_table_remove_all(g_text_cache);
  }
}

static void text_cache_trim(void) {
  if (!g_text_cache || g_paint_frame % 64 != 0) {
    return;
  }
  GHashTableIter iter;
  gpointer key;
  gpointer value;
  g_hash_table_iter_init(&iter, g_text_cache);
  while (g_hash_table_iter_next(&iter, &key, &value)) {
    if (((text_entry_t *)value)->used + 64 < g_paint_frame) {
      g_hash_table_iter_remove(&iter);
    }
  }
}

static char *fit_text(const char *text, int max_w) {
  char *shown = g_strdup(text);
  int width = 0;
  TTF_SizeUTF8(g_font, shown, &width, NULL);
  while (width > max_w && g_utf8_strlen(shown, -1) > 1) {
    char *end = g_utf8_offset_to_pointer(shown, g_utf8_strlen(shown, -1) - 1);
    *end = '\0';
    char *dotted = g_strdup_printf("%s...", shown);
    TTF_SizeUTF8(g_font, dotted, &width, NULL);
    if (width <= max_w) {
      g_free(shown);
      return dotted;
    }
    g_free(dotted);
  }
  return shown;
}

static void blit_text(int x, int y, const char *text, uint32_t c, int max_w) {
  if (!g_text_cache) {
    g_text_cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, text_entry_free);
  }
  char *key = g_strdup_printf("%p\x1f%08x\x1f%d\x1f%s", (void *)g_font, c, max_w, text);
  text_entry_t *entry = g_hash_table_lookup(g_text_cache, key);
  if (!entry) {
    entry = g_new0(text_entry_t, 1);
    SDL_Color color = {(Uint8)(c >> 24), (Uint8)(c >> 16), (Uint8)(c >> 8), (Uint8)c};
    char *shown = max_w > 0 ? fit_text(text, max_w) : g_strdup(text);
    SDL_Surface *surface = TTF_RenderUTF8_Blended(g_font, shown, color);
    if (surface) {
      entry->texture = SDL_CreateTextureFromSurface(g_ui.renderer, surface);
      entry->w = surface->w;
      entry->h = surface->h;
      SDL_FreeSurface(surface);
    }
    g_free(shown);
    g_hash_table_insert(g_text_cache, key, entry);
    key = NULL;
  }
  g_free(key);
  entry->used = g_paint_frame;
  if (entry->texture) {
    SDL_Rect dest = {x, y, entry->w, entry->h};
    SDL_RenderCopy(g_ui.renderer, entry->texture, NULL, &dest);
  }
}

static void draw_text(int x, int y, const char *text, const char *color_name) {
  if (!g_font || !text || !text[0] || !g_ui.renderer) {
    return;
  }
  blit_text(x, y, text, spider_setting_color(color_name), 0);
}

static void draw_text_fit(int x, int y, int max_w, const char *text, const char *color_name) {
  if (!g_font || !text || !g_ui.renderer || max_w <= 8) {
    return;
  }
  int width = 0;
  TTF_SizeUTF8(g_font, text, &width, NULL);
  if (width <= max_w) {
    draw_text(x, y, text, color_name);
    return;
  }
  char buf[512];
  snprintf(buf, sizeof(buf), "%s", text);
  size_t len = strlen(buf);
  while (len > 1) {
    buf[len - 1] = '\0';
    len--;
    char shown[520];
    snprintf(shown, sizeof(shown), "%s...", buf);
    TTF_SizeUTF8(g_font, shown, &width, NULL);
    if (width <= max_w) {
      draw_text(x, y, shown, color_name);
      return;
    }
  }
}

static int g_tab_scroll = 0;

static void draw_text_rgba(int x, int y, int max_w, const char *text, uint32_t c) {
  if (!g_font || !text || !text[0] || !g_ui.renderer || max_w <= 8) {
    return;
  }
  blit_text(x, y, text, c, max_w);
}

static int tab_width(int count, int window_w) {
  if (count < 1) {
    count = 1;
  }
  int min_w = scaled(spider_setting_int("tabs.min-width", NULL));
  int max_w = scaled(spider_setting_int("tabs.max-width", NULL));
  if (max_w < min_w) {
    max_w = min_w;
  }
  int width = window_w / count;
  if (width > max_w) {
    width = max_w;
  }
  if (width < min_w) {
    width = min_w;
  }
  return width;
}

static int tab_row_h(void) {
  int h = scaled(spider_setting_int("tabs.height", NULL));
  return h > 0 ? h : scaled(23);
}

static int tab_size(const spider_layout_t *layout, int count) {
  return layout->vertical ? tab_row_h() : tab_width(count, layout->tab_w);
}

static void update_tab_scroll(const spider_layout_t *layout) {
  int count = spider_tab_count();
  int size = tab_size(layout, count);
  int view = layout->vertical ? layout->tab_h : layout->tab_w;
  int total = count * size;
  if (total <= view) {
    g_tab_scroll = 0;
    return;
  }
  static int followed = -1;
  spider_client_t *active = spider_tab_active();
  int start = spider_tab_index(active) * size;
  int follow = active && active->id != followed;
  followed = active ? active->id : -1;
  if (follow && start < g_tab_scroll) {
    g_tab_scroll = start;
  } else if (follow && start + size > g_tab_scroll + view) {
    g_tab_scroll = start + size - view;
  }
  if (g_tab_scroll > total - view) {
    g_tab_scroll = total - view;
  }
  if (g_tab_scroll < 0) {
    g_tab_scroll = 0;
  }
}

static SDL_Rect tab_rect(const spider_layout_t *layout, int index, int size) {
  SDL_Rect r;
  if (layout->vertical) {
    r.x = layout->tab_x;
    r.y = layout->tab_y + index * size - g_tab_scroll;
    r.w = layout->tab_w;
    r.h = size;
  } else {
    r.x = layout->tab_x + index * size - g_tab_scroll;
    r.y = layout->tab_y;
    r.w = size;
    r.h = layout->tab_h;
  }
  return r;
}

static int in_tab_strip(const spider_layout_t *layout, int x, int y) {
  return layout->tab_h > 0 && x >= layout->tab_x && x < layout->tab_x + layout->tab_w &&
         y >= layout->tab_y && y < layout->tab_y + layout->tab_h;
}

int spider_ui_tab_at(int x, int y) {
  spider_layout_t layout;
  spider_ui_layout(g_ui.width, g_ui.height, g_ui.panel_open, &layout);
  int count = spider_tab_count();
  if (count <= 0 || !in_tab_strip(&layout, x, y)) {
    return -1;
  }
  int size = tab_size(&layout, count);
  int pos = layout.vertical ? y - layout.tab_y : x - layout.tab_x;
  int index = (pos + g_tab_scroll) / size;
  return index >= 0 && index < count ? index : -1;
}

int spider_ui_tab_at_x(int x, int window_w) {
  int count = spider_tab_count();
  if (count <= 0) {
    return -1;
  }
  int width = tab_width(count, window_w);
  int index = (x + g_tab_scroll) / width;
  return index >= 0 && index < count ? index : -1;
}

static void host_send_key(spider_client_t *client, const cef_key_event_t *event) {
  if (!client || !client->browser || !event) {
    return;
  }
  cef_browser_host_t *host = client->browser->get_host(client->browser);
  if (!host || !host->send_key_event) {
    if (host) {
      host->base.release(&host->base);
    }
    return;
  }
  host->send_key_event(host, event);
  if (event->type == KEYEVENT_RAWKEYDOWN && event->character &&
      event->character < 32) {
    cef_key_event_t typed = *event;
    typed.type = KEYEVENT_CHAR;
    host->send_key_event(host, &typed);
  }
  host->base.release(&host->base);
}

static uint32_t mouse_mods(void) {
  uint32_t mods = g_mouse_mod;
  const Uint8 *keys = SDL_GetKeyboardState(NULL);
  if (keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT]) {
    mods |= EVENTFLAG_SHIFT_DOWN;
  }
  if (keys[SDL_SCANCODE_LCTRL] || keys[SDL_SCANCODE_RCTRL]) {
    mods |= EVENTFLAG_CONTROL_DOWN;
  }
  if (keys[SDL_SCANCODE_LALT] || keys[SDL_SCANCODE_RALT]) {
    mods |= EVENTFLAG_ALT_DOWN;
  }
  return mods;
}

static void send_mouse_move(spider_client_t *client, int x, int y, int leave) {
  if (!client || !client->browser) {
    return;
  }
  cef_browser_host_t *host = client->browser->get_host(client->browser);
  if (!host) {
    return;
  }
  cef_mouse_event_t event = {0};
  event.x = (int)(x / spider_ui_scale());
  event.y = (int)(y / spider_ui_scale());
  event.modifiers = mouse_mods();
  host->send_mouse_move_event(host, &event, leave);
  host->base.release(&host->base);
}

static void send_mouse_click(spider_client_t *client, int x, int y, int button,
                             int up, int count) {
  if (!client || !client->browser) {
    return;
  }
  cef_browser_host_t *host = client->browser->get_host(client->browser);
  if (!host) {
    return;
  }
  cef_mouse_event_t event = {0};
  event.x = (int)(x / spider_ui_scale());
  event.y = (int)(y / spider_ui_scale());
  event.modifiers = mouse_mods();
  cef_mouse_button_type_t type = MBT_LEFT;
  if (button == SDL_BUTTON_MIDDLE) {
    type = MBT_MIDDLE;
  } else if (button == SDL_BUTTON_RIGHT) {
    type = MBT_RIGHT;
  }
  host->send_mouse_click_event(host, &event, type, up, count);
  host->base.release(&host->base);
}

static int in_rect(int x, int y, SDL_Rect rect) {
  return x >= rect.x && y >= rect.y && x < rect.x + rect.w && y < rect.y + rect.h;
}

static void permission_finish(int accept) {
  if (!g_perm_open || g_perm_answered) {
    return;
  }
  g_perm_answered = 1;
  g_perm_open = 0;
  if (g_perm_done) {
    g_perm_done(accept, g_perm_data);
  }
  g_perm_done = NULL;
  g_perm_data = NULL;
}

static void apply_title(void) {
  spider_client_t *active = spider_tab_active();
  if (g_ui.window) {
    if (active && active->title && active->title[0] && strcmp(active->title, "spider") != 0) {
      char *title = g_strdup_printf("%s - spider", active->title);
      SDL_SetWindowTitle(g_ui.window, title);
      g_free(title);
    } else {
      SDL_SetWindowTitle(g_ui.window, "spider");
    }
  }
}

static const char *tab_label(spider_client_t *tab) {
  if (tab && tab->label) {
    return tab->label;
  }
  if (tab && tab->title && tab->title[0]) {
    return tab->title;
  }
  if (tab && tab->url && tab->url[0]) {
    return tab->url;
  }
  return "New Tab";
}

char *spider_tab_title_format(const char *fmt, spider_client_t *tab, int index,
                              const char *title) {
  GString *out = g_string_new("");
  for (const char *p = fmt && fmt[0] ? fmt : "{title}"; *p;) {
    if (g_str_has_prefix(p, "{index}")) {
      g_string_append_printf(out, "%d", index);
      p += 7;
    } else if (g_str_has_prefix(p, "{title}")) {
      if (tab && tab->pinned && g_utf8_strlen(title, -1) > 20) {
        char *cut = g_utf8_substring(title, 0, 20);
        g_string_append(out, cut);
        g_free(cut);
      } else {
        g_string_append(out, title);
      }
      p += 7;
    } else if (g_str_has_prefix(p, "{host}")) {
      GUri *uri = tab && tab->url ? g_uri_parse(tab->url, G_URI_FLAGS_PARSE_RELAXED, NULL) : NULL;
      if (uri && g_uri_get_host(uri)) {
        g_string_append(out, g_uri_get_host(uri));
      }
      if (uri) {
        g_uri_unref(uri);
      }
      p += 6;
    } else if (g_str_has_prefix(p, "{pin}")) {
      if (tab && tab->pinned) {
        g_string_append(out, "* ");
      }
      p += 5;
    } else if (g_str_has_prefix(p, "{mute}")) {
      if (tab && tab->muted) {
        g_string_append(out, "[m] ");
      }
      p += 6;
    } else if (g_str_has_prefix(p, "{sleep}")) {
      if (tab && tab->asleep) {
        g_string_append(out, "z ");
      }
      p += 7;
    } else if (g_str_has_prefix(p, "{private}")) {
      if (tab && tab->is_private) {
        g_string_append(out, "[p] ");
      }
      p += 9;
    } else {
      g_string_append_c(out, *p++);
    }
  }
  return g_string_free(out, FALSE);
}

static void refresh_tab_labels(void) {
  int count = spider_tab_count();
  for (int i = 0; i < count; i++) {
    spider_client_t *tab = spider_tab_at(i);
    free(tab->label);
    tab->label = NULL;
    const char *base = tab->title && tab->title[0] ? tab->title
                       : tab->url && tab->url[0]   ? tab->url
                                                   : "New Tab";
    char *custom = spider_lua_call_format("tab_title", tab, base);
    if (custom) {
      tab->label = strdup(custom);
      g_free(custom);
    } else {
      char *formatted = spider_tab_title_format(spider_setting_get("tabs.title-format", NULL),
                                                tab, i + 1, base);
      tab->label = strdup(formatted);
      g_free(formatted);
    }
  }
}

static guint g_clock_timer = 0;

static gboolean clock_tick(gpointer data) {
  (void)data;
  spider_ui_refresh();
  return G_SOURCE_CONTINUE;
}

static void update_clock_timer(void) {
  int want = spider_statusbar_uses("clock");
  if (want && !g_clock_timer) {
    g_clock_timer = g_timeout_add_seconds(10, clock_tick, NULL);
  } else if (!want && g_clock_timer) {
    g_source_remove(g_clock_timer);
    g_clock_timer = 0;
  }
}

void spider_ui_refresh(void) {
  spider_client_t *active = spider_tab_active();
  int count = spider_tab_count();
  if (count == 0) {
    g_ui.index_text[0] = '\0';
  } else {
    snprintf(g_ui.index_text, sizeof(g_ui.index_text), "%d/%d", spider_tab_index(active) + 1,
             count);
  }
  const char *mode_text = "N";
  switch (g_ui.mode) {
    case SPIDER_MODE_INSERT:
      mode_text = "I";
      break;
    case SPIDER_MODE_CONFIRM:
      mode_text = "";
      break;
    case SPIDER_MODE_COMMAND:
      if (g_ui.prompt == SPIDER_PROMPT_TAB) {
        mode_text = "tab";
      } else if (g_ui.prompt == SPIDER_PROMPT_COMMAND) {
        mode_text = ":";
      } else if (g_ui.prompt == SPIDER_PROMPT_FIND) {
        mode_text = "find";
      } else if (g_ui.prompt == SPIDER_PROMPT_LOGIN) {
        mode_text = "login";
      } else if (g_ui.prompt == SPIDER_PROMPT_BOOKMARK) {
        mode_text = "bookmark";
      } else if (g_ui.prompt == SPIDER_PROMPT_QUICKMARK) {
        mode_text = "quickmark";
      } else if (g_ui.prompt == SPIDER_PROMPT_DOWNLOAD) {
        mode_text = "save to";
      } else if (g_ui.prompt == SPIDER_PROMPT_PICK || g_ui.prompt == SPIDER_PROMPT_LUA ||
                 g_ui.prompt == SPIDER_PROMPT_LOGIN_PICK) {
        mode_text = g_prompt_label;
      } else {
        mode_text = "open";
      }
      break;
    case SPIDER_MODE_HINTS:
      mode_text = "F";
      break;
    case SPIDER_MODE_DOWNLOADS:
      mode_text = "downloads";
      break;
    case SPIDER_MODE_HELP:
      mode_text = "help";
      break;
    case SPIDER_MODE_HISTORY:
      mode_text = "history";
      break;
    case SPIDER_MODE_CARET:
      mode_text = "C";
      break;
    case SPIDER_MODE_PASSTHROUGH:
      mode_text = "P";
      break;
    case SPIDER_MODE_CUSTOM:
      mode_text = spider_bind_mode_label(g_ui.custom_mode);
      break;
    case SPIDER_MODE_LUA_PANEL:
      mode_text = g_prompt_label;
      break;
    default:
      break;
  }
  snprintf(g_ui.mode_text, sizeof(g_ui.mode_text), "%s", mode_text);
  apply_title();
  if (g_ui.mode == SPIDER_MODE_HINTS) {
    snprintf(g_ui.status, sizeof(g_ui.status), "%s",
             g_ui.hint[0] ? g_ui.hint : "");
  } else if (g_ui.mode == SPIDER_MODE_CONFIRM) {
    snprintf(g_ui.status, sizeof(g_ui.status), "%s", g_ui.confirm_text);
  } else if (g_ui.mode == SPIDER_MODE_COMMAND) {
    g_ui.status[0] = '\0';
  } else if (!g_flashing) {
    if (!active) {
      g_ui.status[0] = '\0';
    } else if (g_ui.hovered[0]) {
      snprintf(g_ui.status, sizeof(g_ui.status), "%s", g_ui.hovered);
    } else {
      const char *url = active->url && active->url[0] ? active->url : "about:blank";
      if (strstr(url, "home.html")) {
        url = "spider";
      }
      snprintf(g_ui.status, sizeof(g_ui.status), "%s", url);
      char *custom = spider_lua_call_format("statusline", active, g_ui.status);
      if (custom) {
        snprintf(g_ui.status, sizeof(g_ui.status), "%s", custom);
        g_free(custom);
      }
    }
  }
  refresh_tab_labels();
  if (!g_seg_left) {
    g_seg_left = g_ptr_array_new_with_free_func(spider_segment_free);
    g_seg_right = g_ptr_array_new_with_free_func(spider_segment_free);
  }
  g_ptr_array_set_size(g_seg_left, 0);
  g_ptr_array_set_size(g_seg_right, 0);
  spider_statusbar_resolve(g_seg_left, g_seg_right);
  update_clock_timer();
}

const char *spider_mode_name(spider_mode_t mode) {
  switch (mode) {
  case SPIDER_MODE_NORMAL:
    return "normal";
  case SPIDER_MODE_INSERT:
    return "insert";
  case SPIDER_MODE_COMMAND:
    return "command";
  case SPIDER_MODE_HINTS:
    return "hints";
  case SPIDER_MODE_DOWNLOADS:
    return "downloads";
  case SPIDER_MODE_HELP:
    return "help";
  case SPIDER_MODE_HISTORY:
    return "history";
  case SPIDER_MODE_CONFIRM:
    return "confirm";
  case SPIDER_MODE_CARET:
    return "caret";
  case SPIDER_MODE_PASSTHROUGH:
    return "passthrough";
  case SPIDER_MODE_CUSTOM:
    return spider_bind_mode_name(g_ui.custom_mode);
  case SPIDER_MODE_LUA_PANEL:
    return "panel";
  }
  return "normal";
}

static void apply_title_bar_theme(void) {
#ifdef _WIN32
  HWND window = (HWND)spider_ui_native_window();
  if (!window) {
    return;
  }
  uint32_t c = spider_setting_color("colors.tabs.bg");
  double luminance = (0.2126 * ((c >> 24) & 0xff) + 0.7152 * ((c >> 16) & 0xff) +
                      0.0722 * ((c >> 8) & 0xff)) /
                     255.0;
  BOOL dark = luminance < 0.5;
  if (FAILED(DwmSetWindowAttribute(window, 20, &dark, sizeof(dark)))) {
    DwmSetWindowAttribute(window, 19, &dark, sizeof(dark));
  }
  SetWindowPos(window, NULL, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
#endif
}

void spider_ui_theme_changed(const char *name) {
  if (name && strcmp(name, "colors.tabs.bg") == 0) {
    apply_title_bar_theme();
  }
  if (name && g_str_has_prefix(name, "fonts.") && g_ui.renderer) {
    font_cache_clear();
    g_font = open_font();
    if (strcmp(name, "fonts.hints") == 0) {
      spider_hints_style_changed();
    }
  }
  if (name && (g_str_has_prefix(name, "fonts.") || g_str_has_prefix(name, "tabs.") ||
               strcmp(name, "statusbar.height") == 0 || strcmp(name, "panel.padding") == 0)) {
    spider_client_t *active = spider_tab_active();
    if (active) {
      spider_resize_browser(active);
    }
  }
  if (name && strcmp(name, "ui.scale") == 0) {
    g_scale = 0;
    rescale();
    return;
  }
  if (name && g_str_has_prefix(name, "colors.hints.")) {
    spider_hints_style_changed();
  }
  spider_ui_refresh();
}

static int g_answering = 0;
static void answer_confirm(int yes);
static void schedule_next_confirm(void);

void spider_ui_set_mode(spider_mode_t mode) {
  spider_mode_t previous = g_ui.mode;
  char *previous_name = g_strdup(spider_mode_name(previous));
  spider_keys_reset();
  if (mode != SPIDER_MODE_HINTS) {
    g_ui.hint[0] = '\0';
  } else if (g_ui.mode != SPIDER_MODE_HINTS) {
    g_ui.hint[0] = '\0';
  }
  g_ui.mode = mode;
  int overlay = mode == SPIDER_MODE_DOWNLOADS ||
                mode == SPIDER_MODE_HELP ||
                mode == SPIDER_MODE_HISTORY || mode == SPIDER_MODE_LUA_PANEL;
  if (!overlay && mode != SPIDER_MODE_COMMAND) {
    spider_ui_hide_panel();
  }
  if (mode == SPIDER_MODE_COMMAND || page_typing()) {
    SDL_StartTextInput();
  } else {
    SDL_StopTextInput();
    spider_ui_focus_browser(spider_tab_active());
  }
  if (previous == SPIDER_MODE_INSERT && mode != SPIDER_MODE_INSERT) {
    spider_ime_cancel(spider_tab_active());
  }
  if (previous == SPIDER_MODE_COMMAND && mode != SPIDER_MODE_COMMAND && !g_submitting) {
    cancel_owned_prompt(g_ui.prompt);
  }
  if (previous == SPIDER_MODE_LUA_PANEL && mode != SPIDER_MODE_LUA_PANEL) {
    spider_lua_panel_closed();
  }
  if (previous == SPIDER_MODE_CONFIRM && mode != SPIDER_MODE_CONFIRM && !g_answering &&
      g_ui.confirm_kind[0]) {
    answer_confirm(0);
  } else if (mode == SPIDER_MODE_NORMAL && !g_answering) {
    schedule_next_confirm();
  }
  spider_ui_refresh();
  const char *now = spider_mode_name(mode);
  if (previous != mode || strcmp(previous_name, now) != 0) {
    spider_lua_mode_changed(previous_name, now);
    spider_lua_emit("mode_changed", spider_tab_active(), now, previous_name);
  }
  g_free(previous_name);
}

int spider_ui_screenshot(const char *path, char *err, size_t errlen) {
  if (!g_ui.renderer) {
    snprintf(err, errlen, "no window");
    return 0;
  }
  int w = 0;
  int h = 0;
  SDL_GetRendererOutputSize(g_ui.renderer, &w, &h);
  if (w <= 0 || h <= 0) {
    snprintf(err, errlen, "empty window");
    return 0;
  }
  guint8 *pixels = g_malloc((gsize)w * (gsize)h * 4);
  if (SDL_RenderReadPixels(g_ui.renderer, NULL, SDL_PIXELFORMAT_ABGR8888, pixels, w * 4) != 0) {
    snprintf(err, errlen, "%s", SDL_GetError());
    g_free(pixels);
    return 0;
  }
  FILE *file = fopen(path, "wb");
  if (!file) {
    snprintf(err, errlen, "cannot write %s", path);
    g_free(pixels);
    return 0;
  }
  png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
  png_infop info = png ? png_create_info_struct(png) : NULL;
  if (!png || !info || setjmp(png_jmpbuf(png))) {
    png_destroy_write_struct(&png, &info);
    fclose(file);
    g_free(pixels);
    snprintf(err, errlen, "png error");
    return 0;
  }
  png_init_io(png, file);
  png_set_IHDR(png, info, (png_uint_32)w, (png_uint_32)h, 8, PNG_COLOR_TYPE_RGBA,
               PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
  png_write_info(png, info);
  for (int y = 0; y < h; y++) {
    png_write_row(png, pixels + (size_t)y * (size_t)w * 4);
  }
  png_write_end(png, NULL);
  png_destroy_write_struct(&png, &info);
  fclose(file);
  g_free(pixels);
  return 1;
}

void spider_ui_set_favicon(spider_client_t *client, const void *rgba, int width, int height) {
  if (!client) {
    return;
  }
  if (client->favicon) {
    SDL_DestroyTexture(client->favicon);
    client->favicon = NULL;
  }
  if (rgba && width > 0 && height > 0 && g_ui.renderer) {
    client->favicon = SDL_CreateTexture(g_ui.renderer, SDL_PIXELFORMAT_ABGR8888,
                                        SDL_TEXTUREACCESS_STATIC, width, height);
    if (client->favicon) {
      SDL_UpdateTexture(client->favicon, NULL, rgba, width * 4);
      SDL_SetTextureBlendMode(client->favicon, SDL_BLENDMODE_BLEND);
      SDL_SetTextureScaleMode(client->favicon, SDL_ScaleModeLinear);
    }
  }
}

void spider_ui_enter_custom_mode(int bind_mode) {
  if (g_ui.mode == SPIDER_MODE_CUSTOM && g_ui.custom_mode != bind_mode) {
    spider_ui_set_mode(SPIDER_MODE_NORMAL);
  }
  g_ui.custom_mode = bind_mode;
  spider_ui_set_mode(SPIDER_MODE_CUSTOM);
}

void spider_ui_set_overlay_label(const char *label) {
  snprintf(g_prompt_label, sizeof(g_prompt_label), "%s", label ? label : "");
}

static const char *prompt_name(spider_prompt_t prompt) {
  switch (prompt) {
  case SPIDER_PROMPT_OPEN:
    return "open";
  case SPIDER_PROMPT_TAB:
    return "tab";
  case SPIDER_PROMPT_COMMAND:
    return "command";
  case SPIDER_PROMPT_FIND:
    return "find";
  case SPIDER_PROMPT_LOGIN:
    return "login";
  case SPIDER_PROMPT_BOOKMARK:
    return "bookmark";
  case SPIDER_PROMPT_QUICKMARK:
    return "quickmark";
  case SPIDER_PROMPT_CURRENT:
    return "current";
  case SPIDER_PROMPT_DOWNLOAD:
    return "download";
  case SPIDER_PROMPT_PICK:
    return "pick";
  case SPIDER_PROMPT_LUA:
    return "prompt";
  case SPIDER_PROMPT_LOGIN_PICK:
    return "login-pick";
  }
  return "prompt";
}

static void cancel_owned_prompt(spider_prompt_t prompt) {
  if (prompt == SPIDER_PROMPT_DOWNLOAD) {
    spider_download_prompt_finish(NULL);
  } else if (prompt == SPIDER_PROMPT_PICK || prompt == SPIDER_PROMPT_LUA) {
    spider_lua_prompt_finish(prompt, NULL);
  } else if (prompt == SPIDER_PROMPT_LOGIN_PICK) {
    spider_login_pick_finish(NULL);
  }
}

void spider_ui_show_prompt_labeled(spider_prompt_t prompt, const char *label) {
  snprintf(g_prompt_label, sizeof(g_prompt_label), "%s", label ? label : "");
  spider_ui_show_prompt(prompt);
  snprintf(g_placeholder, sizeof(g_placeholder), "%s",
           prompt == SPIDER_PROMPT_PICK || prompt == SPIDER_PROMPT_LOGIN_PICK ? "type to filter"
                                                                               : "");
}

void spider_ui_show_prompt(spider_prompt_t prompt) {
  if (g_ui.mode == SPIDER_MODE_COMMAND && g_ui.prompt != prompt) {
    spider_prompt_t old = g_ui.prompt;
    g_ui.prompt = prompt;
    cancel_owned_prompt(old);
  }
  g_ui.prompt = prompt;
  g_ui.entry[0] = '\0';
  g_ui.entry_pos = 0;
  if (prompt == SPIDER_PROMPT_FIND) {
    snprintf(g_placeholder, sizeof(g_placeholder), "%s", "find");
  } else if (prompt == SPIDER_PROMPT_LOGIN) {
    snprintf(g_placeholder, sizeof(g_placeholder), "%s", "user password");
  } else if (prompt == SPIDER_PROMPT_COMMAND) {
    snprintf(g_placeholder, sizeof(g_placeholder), "%s", "command");
  } else if (prompt == SPIDER_PROMPT_BOOKMARK) {
    snprintf(g_placeholder, sizeof(g_placeholder), "%s",
             "bookmark (Shift+Delete or Ctrl+D removes the highlighted one)");
  } else if (prompt == SPIDER_PROMPT_QUICKMARK) {
    snprintf(g_placeholder, sizeof(g_placeholder), "%s", "quickmark");
  } else {
    snprintf(g_placeholder, sizeof(g_placeholder), "%s", "url or search");
  }
  spider_ui_set_mode(SPIDER_MODE_COMMAND);
  spider_prompt_changed();
}

void spider_ui_submit_command(void) {
  const char *selected = g_ui.prompt == SPIDER_PROMPT_COMMAND ? NULL : spider_prompt_selected();
  char *text = g_strdup(selected && selected[0] ? selected : g_ui.entry);
  spider_prompt_t prompt = g_ui.prompt;
  spider_client_t *client = spider_tab_active();
  char *pick_value = NULL;
  if (prompt == SPIDER_PROMPT_PICK || prompt == SPIDER_PROMPT_LOGIN_PICK) {
    const char *first = spider_prompt_match(0);
    pick_value = g_strdup(selected && selected[0] ? selected : first);
  }
  g_submitting = 1;
  spider_ui_set_mode(SPIDER_MODE_NORMAL);
  g_submitting = 0;
  if (prompt != SPIDER_PROMPT_PICK && prompt != SPIDER_PROMPT_LUA &&
      prompt != SPIDER_PROMPT_DOWNLOAD && prompt != SPIDER_PROMPT_LOGIN_PICK &&
      spider_lua_emit("prompt_submitted", client, prompt_name(prompt), text) < 0) {
    g_free(text);
    return;
  }
  if (prompt == SPIDER_PROMPT_PICK) {
    spider_lua_prompt_finish(prompt, pick_value);
  } else if (prompt == SPIDER_PROMPT_LOGIN_PICK) {
    spider_login_pick_finish(pick_value);
  } else if (prompt == SPIDER_PROMPT_LUA) {
    spider_lua_prompt_finish(prompt, g_ui.entry);
  } else if (prompt == SPIDER_PROMPT_DOWNLOAD) {
    spider_download_prompt_finish(g_ui.entry[0] ? text : NULL);
  } else if (prompt == SPIDER_PROMPT_OPEN || prompt == SPIDER_PROMPT_CURRENT) {
    if (client) {
      spider_open_url(client, text[0] ? text : spider_config_home());
    }
  } else if (prompt == SPIDER_PROMPT_TAB) {
    char url[8192];
    spider_normalize_url(text[0] ? text : "", url, sizeof(url));
    spider_tab_create(url);
  } else if (prompt == SPIDER_PROMPT_COMMAND) {
    spider_note_command(text);
    spider_run_command(client, text);
  } else if (prompt == SPIDER_PROMPT_FIND) {
    spider_find(client, text, 0);
  } else if (prompt == SPIDER_PROMPT_LOGIN) {
    spider_save_login(client, text);
  } else if (prompt == SPIDER_PROMPT_BOOKMARK || prompt == SPIDER_PROMPT_QUICKMARK) {
    if (client && text[0]) {
      spider_open_url(client, text);
    }
  }
  g_free(pick_value);
  g_free(text);
}

void spider_ui_set_entry(const char *text) {
  snprintf(g_ui.entry, sizeof(g_ui.entry), "%s", text ? text : "");
  g_ui.entry_pos = (int)strlen(g_ui.entry);
}

const char *spider_ui_entry_text(void) {
  return g_ui.entry;
}

void spider_ui_set_panel(const char *text) {
  int keep_scroll = g_ui.panel_open;
  g_free(g_ui.panel);
  g_ui.panel = g_strdup(text ? text : "");
  g_ui.panel_open = 1;
  g_panel_lines = count_panel_lines(g_ui.panel);
  if (!keep_scroll) {
    g_ui.panel_scroll = 0;
  }
  clamp_panel_scroll();
  spider_resize_browser(spider_tab_active());
}

void spider_ui_hide_panel(void) {
  g_ui.panel_open = 0;
  g_free(g_ui.panel);
  g_ui.panel = NULL;
  g_ui.panel_scroll = 0;
  g_panel_lines = 0;
  spider_resize_browser(spider_tab_active());
}

void spider_ui_panel_scroll(int lines) {
  g_ui.panel_scroll += lines;
  clamp_panel_scroll();
}

void spider_ui_reveal_panel_line(int line) {
  if (line < 0) {
    line = 0;
  }
  int visible = panel_visible_rows();
  if (line < g_ui.panel_scroll) {
    g_ui.panel_scroll = line;
  } else if (line >= g_ui.panel_scroll + visible) {
    g_ui.panel_scroll = line - visible + 1;
  }
  clamp_panel_scroll();
}

static gboolean clear_flash(gpointer data) {
  (void)data;
  g_flash_id = 0;
  g_flashing = 0;
  if (g_ui.mode == SPIDER_MODE_NORMAL) {
    spider_ui_refresh();
  }
  return G_SOURCE_REMOVE;
}

void spider_ui_flash(const char *text) {
  g_flashing = 1;
  snprintf(g_ui.status, sizeof(g_ui.status), "%s", text ? text : "");
  if (g_flash_id) {
    g_source_remove(g_flash_id);
  }
  g_flash_id = g_timeout_add(1400, clear_flash, NULL);
}

void spider_ui_hint_add(char ch) {
  size_t length = strlen(g_ui.hint);
  if (length + 1 < sizeof(g_ui.hint)) {
    g_ui.hint[length] = ch;
    g_ui.hint[length + 1] = '\0';
  }
  spider_hints_repaint(spider_tab_active());
  spider_ui_refresh();
}

void spider_ui_hint_back(void) {
  size_t length = strlen(g_ui.hint);
  if (length > 0) {
    g_ui.hint[length - 1] = '\0';
  }
  spider_hints_repaint(spider_tab_active());
  spider_ui_refresh();
}

const char *spider_ui_hint(void) {
  return g_ui.hint;
}

void spider_ui_entry_insert(uint32_t codepoint) {
  if (codepoint < 32 || codepoint == 127) {
    return;
  }
  char buf[8];
  int length = g_unichar_to_utf8(codepoint, buf);
  if (length <= 0) {
    return;
  }
  size_t used = strlen(g_ui.entry);
  if (used + (size_t)length >= sizeof(g_ui.entry)) {
    return;
  }
  memmove(g_ui.entry + g_ui.entry_pos + length, g_ui.entry + g_ui.entry_pos,
          used - (size_t)g_ui.entry_pos + 1);
  memcpy(g_ui.entry + g_ui.entry_pos, buf, (size_t)length);
  g_ui.entry_pos += length;
  spider_prompt_changed();
}

void spider_ui_entry_paste(const char *text) {
  if (!text || !text[0]) {
    return;
  }
  char *flat = g_strdup(text);
  for (char *p = flat; *p; p++) {
    if (*p == '\n' || *p == '\r' || *p == '\t') {
      *p = ' ';
    }
  }
  char *trimmed = g_strstrip(flat);
  size_t used = strlen(g_ui.entry);
  size_t room = sizeof(g_ui.entry) - 1 - used;
  size_t length = strlen(trimmed);
  if (length > room) {
    const char *end = trimmed + room;
    while (end > trimmed && ((unsigned char)*end & 0xC0) == 0x80) {
      end--;
    }
    length = (size_t)(end - trimmed);
  }
  if (length > 0) {
    memmove(g_ui.entry + g_ui.entry_pos + length, g_ui.entry + g_ui.entry_pos,
            used - (size_t)g_ui.entry_pos + 1);
    memcpy(g_ui.entry + g_ui.entry_pos, trimmed, length);
    g_ui.entry_pos += (int)length;
    spider_prompt_changed();
  }
  g_free(flat);
}

void spider_ui_entry_paste_clipboard(void) {
  char *text = SDL_HasClipboardText() ? SDL_GetClipboardText() : NULL;
  spider_ui_entry_paste(text);
  SDL_free(text);
}

void spider_ui_entry_backspace(void) {
  if (g_ui.entry_pos <= 0) {
    return;
  }
  int pos = g_ui.entry_pos;
  pos--;
  while (pos > 0 && ((unsigned char)g_ui.entry[pos] & 0xC0) == 0x80) {
    pos--;
  }
  size_t used = strlen(g_ui.entry);
  memmove(g_ui.entry + pos, g_ui.entry + g_ui.entry_pos,
          used - (size_t)g_ui.entry_pos + 1);
  g_ui.entry_pos = pos;
  spider_prompt_changed();
}

void spider_ui_entry_move(int delta) {
  if (delta < 0) {
    if (g_ui.entry_pos <= 0) {
      return;
    }
    g_ui.entry_pos--;
    while (g_ui.entry_pos > 0 &&
           ((unsigned char)g_ui.entry[g_ui.entry_pos] & 0xC0) == 0x80) {
      g_ui.entry_pos--;
    }
    return;
  }
  if (g_ui.entry[g_ui.entry_pos] == '\0') {
    return;
  }
  g_ui.entry_pos++;
  while (g_ui.entry[g_ui.entry_pos] &&
         ((unsigned char)g_ui.entry[g_ui.entry_pos] & 0xC0) == 0x80) {
    g_ui.entry_pos++;
  }
}

void spider_ui_entry_jump(int to_end) {
  g_ui.entry_pos = to_end ? (int)strlen(g_ui.entry) : 0;
}

void spider_ui_entry_delete(void) {
  if (g_ui.entry[g_ui.entry_pos] == '\0') {
    return;
  }
  spider_ui_entry_move(1);
  spider_ui_entry_backspace();
}

typedef struct {
  char *kind;
  char *text;
} queued_confirm_t;

static GQueue g_confirm_queue = G_QUEUE_INIT;

static void show_confirm(const char *kind, const char *text) {
  snprintf(g_ui.confirm_kind, sizeof(g_ui.confirm_kind), "%s", kind ? kind : "");
  snprintf(g_ui.confirm_text, sizeof(g_ui.confirm_text), "%s", text ? text : "");
  spider_ui_set_mode(SPIDER_MODE_CONFIRM);
}

static guint g_next_confirm = 0;

static gboolean next_confirm(gpointer data) {
  (void)data;
  g_next_confirm = 0;
  if (g_ui.mode != SPIDER_MODE_NORMAL || g_queue_is_empty(&g_confirm_queue)) {
    return G_SOURCE_REMOVE;
  }
  queued_confirm_t *q = g_queue_pop_head(&g_confirm_queue);
  show_confirm(q->kind, q->text);
  g_free(q->kind);
  g_free(q->text);
  g_free(q);
  return G_SOURCE_REMOVE;
}

static void schedule_next_confirm(void) {
  if (!g_next_confirm && !g_queue_is_empty(&g_confirm_queue)) {
    g_next_confirm = g_idle_add(next_confirm, NULL);
  }
}

static void queue_confirm(const char *kind, const char *text, int first) {
  queued_confirm_t *q = g_new0(queued_confirm_t, 1);
  q->kind = g_strdup(kind ? kind : "");
  q->text = g_strdup(text ? text : "");
  if (first) {
    g_queue_push_head(&g_confirm_queue, q);
  } else {
    g_queue_push_tail(&g_confirm_queue, q);
  }
}

void spider_ui_confirm(const char *kind, const char *text) {
  if (g_answering) {
    queue_confirm(kind, text, 0);
    return;
  }
  if (g_ui.mode == SPIDER_MODE_CONFIRM && g_ui.confirm_kind[0]) {
    queue_confirm(g_ui.confirm_kind, g_ui.confirm_text, 1);
    g_answering = 1;
    show_confirm(kind, text);
    g_answering = 0;
    return;
  }
  show_confirm(kind, text);
}

static void answer_confirm(int yes) {
  g_answering = 1;
  spider_confirm_result(yes);
  g_answering = 0;
  g_ui.confirm_kind[0] = '\0';
  schedule_next_confirm();
}

void spider_ui_confirm_finish(int yes) {
  g_answering = 1;
  spider_ui_set_mode(SPIDER_MODE_NORMAL);
  answer_confirm(yes);
}

int spider_ui_perm_open(void) {
  return g_perm_open;
}

void spider_ui_perm_answer(int accept) {
  permission_finish(accept);
}

void spider_ui_set_hover(const char *text) {
  snprintf(g_ui.hovered, sizeof(g_ui.hovered), "%s", text ? text : "");
  if (g_ui.mode == SPIDER_MODE_NORMAL && !g_flashing) {
    spider_ui_refresh();
  }
}

void spider_ui_set_progress(double progress) {
  g_ui.progress = progress;
}

void spider_ui_ask_permission(const char *origin, const char *what,
                              void (*done)(int accept, void *data), void *data) {
  if (g_perm_open && !g_perm_answered) {
    permission_finish(0);
  }
  g_perm_answered = 0;
  g_perm_open = 1;
  g_perm_done = done;
  g_perm_data = data;
  snprintf(g_perm_text, sizeof(g_perm_text), "%s wants to use %s  (y/n)",
           origin && origin[0] ? origin : "This page",
           what && what[0] ? what : "a permission");
}

void spider_ui_close_permission(void) {
  if (g_perm_open && !g_perm_answered) {
    permission_finish(0);
  }
  g_perm_open = 0;
}

void spider_ui_add_tab(spider_client_t *client) {
  (void)client;
  spider_ui_refresh();
}

void spider_ui_remove_tab(spider_client_t *client) {
  if (!client) {
    return;
  }
  if (client->page) {
    SDL_DestroyTexture(client->page);
    client->page = NULL;
  }
  if (client->popup) {
    SDL_DestroyTexture(client->popup);
    client->popup = NULL;
  }
}

void spider_ui_select_tab(spider_client_t *client) {
  if (spider_menu_is_open()) {
    spider_menu_close();
  }
  int count = spider_tab_count();
  for (int i = 0; i < count; i++) {
    spider_client_t *tab = spider_tab_at(i);
    if (!tab || !tab->browser) {
      continue;
    }
    cef_browser_host_t *host = tab->browser->get_host(tab->browser);
    if (!host) {
      continue;
    }
    if (host->was_hidden) {
      host->was_hidden(host, tab != client);
    }
    host->base.release(&host->base);
  }
  spider_ui_refresh();
  spider_resize_browser(client);
  if (g_ui.mode != SPIDER_MODE_COMMAND) {
    spider_ui_focus_browser(client);
  }
}

static struct {
  int on;
  Uint64 since;
  int loops;
  int paints;
  Uint64 paint_ticks;
  int uploads;
  Uint64 upload_ticks;
  long long upload_px;
  int pumps;
  Uint64 pump_ticks;
  Uint64 wait_ticks;
  Uint64 input_at;
  int latencies;
  Uint64 latency_ticks;
  Uint64 latency_max;
} g_perf;

static double perf_ms(Uint64 ticks) {
  return ticks * 1000.0 / (double)SDL_GetPerformanceFrequency();
}

void spider_perf_toggle(void) {
  int on = !g_perf.on;
  memset(&g_perf, 0, sizeof(g_perf));
  g_perf.on = on;
  g_perf.since = SDL_GetPerformanceCounter();
  spider_ui_flash(on ? "perf: logging to :messages every 2 s" : "perf: off");
}

void spider_perf_pump(Uint64 ticks) {
  if (g_perf.on) {
    g_perf.pumps++;
    g_perf.pump_ticks += ticks;
  }
}

static void perf_report(void) {
  Uint64 now = SDL_GetPerformanceCounter();
  double total = perf_ms(now - g_perf.since);
  if (!g_perf.on || total < 2000) {
    return;
  }
  SDL_RendererInfo info = {0};
  if (g_ui.renderer) {
    SDL_GetRendererInfo(g_ui.renderer, &info);
  }
  int ww = 0;
  int wh = 0;
  int pw = 0;
  int ph = 0;
  if (g_ui.window) {
    SDL_GetWindowSize(g_ui.window, &ww, &wh);
  }
  if (g_ui.renderer) {
    SDL_GetRendererOutputSize(g_ui.renderer, &pw, &ph);
  }
  double secs = total / 1000.0;
  spider_message(SPIDER_MSG_INFO,
                 "perf: %.0f loops/s, %.0f paints/s (avg %.1f ms), %.0f page frames/s "
                 "(avg %.1f ms, %.0f kpx each), input to page frame avg %.0f ms max %.0f ms (%d), "
                 "CEF pump %.0f calls/s using %.0f%%, waiting %.0f%%, "
                 "renderer %s, window %dx%d (output %dx%d), scale %.2f",
                 g_perf.loops / secs, g_perf.paints / secs,
                 g_perf.paints ? perf_ms(g_perf.paint_ticks) / g_perf.paints : 0.0,
                 g_perf.uploads / secs,
                 g_perf.uploads ? perf_ms(g_perf.upload_ticks) / g_perf.uploads : 0.0,
                 g_perf.uploads ? g_perf.upload_px / 1000.0 / g_perf.uploads : 0.0,
                 g_perf.latencies ? perf_ms(g_perf.latency_ticks) / g_perf.latencies : 0.0,
                 perf_ms(g_perf.latency_max), g_perf.latencies,
                 g_perf.pumps / secs, perf_ms(g_perf.pump_ticks) * 100.0 / total,
                 perf_ms(g_perf.wait_ticks) * 100.0 / total, info.name ? info.name : "?", ww, wh, pw,
                 ph, spider_ui_scale());
  int on = g_perf.on;
  memset(&g_perf, 0, sizeof(g_perf));
  g_perf.on = on;
  g_perf.since = now;
}

void spider_ui_update_page(spider_client_t *client, int popup, const void *buffer,
                           int width, int height, const cef_rect_t *dirty, size_t dirty_count) {
  if (!client || !buffer || width <= 0 || height <= 0 || !g_ui.renderer) {
    return;
  }
  Uint64 start = g_perf.on ? SDL_GetPerformanceCounter() : 0;
  SDL_Texture **slot = popup ? &client->popup : &client->page;
  int *pw = popup ? &client->popup_w : &client->page_w;
  int *ph = popup ? &client->popup_h : &client->page_h;
  int full = 0;
  if (!*slot || *pw != width || *ph != height) {
    if (*slot) {
      SDL_DestroyTexture(*slot);
    }
    *slot = SDL_CreateTexture(g_ui.renderer, SDL_PIXELFORMAT_BGRA32,
                              SDL_TEXTUREACCESS_STREAMING, width, height);
    if (*slot) {
      SDL_SetTextureBlendMode(*slot, SDL_BLENDMODE_NONE);
    }
    *pw = width;
    *ph = height;
    full = 1;
  }
  if (!*slot) {
    return;
  }
  SDL_Rect area = {0, 0, width, height};
  if (!full && dirty && dirty_count > 0) {
    int x0 = width;
    int y0 = height;
    int x1 = 0;
    int y1 = 0;
    for (size_t i = 0; i < dirty_count; i++) {
      x0 = MIN(x0, dirty[i].x);
      y0 = MIN(y0, dirty[i].y);
      x1 = MAX(x1, dirty[i].x + dirty[i].width);
      y1 = MAX(y1, dirty[i].y + dirty[i].height);
    }
    x0 = CLAMP(x0, 0, width);
    y0 = CLAMP(y0, 0, height);
    x1 = CLAMP(x1, 0, width);
    y1 = CLAMP(y1, 0, height);
    if (x1 <= x0 || y1 <= y0) {
      return;
    }
    area = (SDL_Rect){x0, y0, x1 - x0, y1 - y0};
  }
  const uint8_t *src = (const uint8_t *)buffer + ((size_t)area.y * width + area.x) * 4;
  SDL_UpdateTexture(*slot, &area, src, width * 4);
  if (g_perf.on) {
    Uint64 now = SDL_GetPerformanceCounter();
    g_perf.uploads++;
    g_perf.upload_px += (long long)area.w * area.h;
    g_perf.upload_ticks += now - start;
    if (g_perf.input_at && !popup) {
      Uint64 latency = now - g_perf.input_at;
      g_perf.latencies++;
      g_perf.latency_ticks += latency;
      if (latency > g_perf.latency_max) {
        g_perf.latency_max = latency;
      }
      g_perf.input_at = 0;
    }
  }
}

void spider_ui_accelerated_paint(spider_client_t *client, int popup,
                                 const cef_accelerated_paint_info_t *info) {
  if (!client || !g_ui.renderer) {
    return;
  }
  SDL_Texture **slot = popup ? &client->popup : &client->page;
  int *pw = popup ? &client->popup_w : &client->page_w;
  int *ph = popup ? &client->popup_h : &client->page_h;
  spider_gpu_paint(g_ui.renderer, slot, pw, ph, info);
}

void spider_ui_popup_bounds(spider_client_t *client, int x, int y, int w, int h,
                            int show) {
  if (!client) {
    return;
  }
  client->popup_visible = show;
  client->popup_x = x;
  client->popup_y = y;
  client->popup_w = w;
  client->popup_h = h;
  if (!show && client->popup) {
    SDL_DestroyTexture(client->popup);
    client->popup = NULL;
  }
}

void spider_ui_set_cursor(int cef_cursor) {
  SDL_SystemCursor id = SDL_SYSTEM_CURSOR_ARROW;
  switch (cef_cursor) {
    case CT_IBEAM:
      id = SDL_SYSTEM_CURSOR_IBEAM;
      break;
    case CT_HAND:
      id = SDL_SYSTEM_CURSOR_HAND;
      break;
    case CT_WAIT:
      id = SDL_SYSTEM_CURSOR_WAIT;
      break;
    case CT_CROSS:
      id = SDL_SYSTEM_CURSOR_CROSSHAIR;
      break;
    case CT_EASTRESIZE:
    case CT_WESTRESIZE:
    case CT_EASTWESTRESIZE:
      id = SDL_SYSTEM_CURSOR_SIZEWE;
      break;
    case CT_NORTHRESIZE:
    case CT_SOUTHRESIZE:
    case CT_NORTHSOUTHRESIZE:
      id = SDL_SYSTEM_CURSOR_SIZENS;
      break;
    case CT_NORTHEASTRESIZE:
    case CT_SOUTHWESTRESIZE:
    case CT_NORTHEASTSOUTHWESTRESIZE:
      id = SDL_SYSTEM_CURSOR_SIZENESW;
      break;
    case CT_NORTHWESTRESIZE:
    case CT_SOUTHEASTRESIZE:
    case CT_NORTHWESTSOUTHEASTRESIZE:
      id = SDL_SYSTEM_CURSOR_SIZENWSE;
      break;
    case CT_MOVE:
      id = SDL_SYSTEM_CURSOR_SIZEALL;
      break;
    case CT_NOTALLOWED:
    case CT_NODROP:
      id = SDL_SYSTEM_CURSOR_NO;
      break;
    default:
      break;
  }
  SDL_Cursor *cursor = SDL_CreateSystemCursor(id);
  if (cursor) {
    SDL_SetCursor(cursor);
  }
}

static void fill_rgba(int x, int y, int w, int h, uint32_t c) {
  SDL_Rect rect = {x, y, w, h};
  SDL_SetRenderDrawBlendMode(g_ui.renderer, (c & 0xff) == 0xff ? SDL_BLENDMODE_NONE
                                                                : SDL_BLENDMODE_BLEND);
  SDL_SetRenderDrawColor(g_ui.renderer, (Uint8)(c >> 24), (Uint8)(c >> 16), (Uint8)(c >> 8),
                         (Uint8)c);
  SDL_RenderFillRect(g_ui.renderer, &rect);
}

static void draw_text_rgba(int x, int y, int max_w, const char *text, uint32_t c);

static int optional_color(const char *name, uint32_t *out) {
  const char *v = spider_setting_get(name, NULL);
  return v && v[0] && spider_parse_color(v, out);
}

static void paint_selected_indicator(const spider_layout_t *layout, SDL_Rect r) {
  const char *where = spider_setting_get("tabs.selected-indicator", NULL);
  if (!where || strcmp(where, "none") == 0) {
    return;
  }
  int t = scaled(2);
  int side = strcmp(where, "side") == 0;
  int top = strcmp(where, "top") == 0;
  if (layout->vertical && side) {
    int x = layout->page_x > layout->tab_x ? r.x + r.w - t : r.x;
    theme_fill(x, r.y, t, r.h, "colors.tabs.selected.indicator");
    return;
  }
  if (side) {
    top = layout->tab_y > layout->page_y;
  }
  theme_fill(r.x, top ? r.y : r.y + r.h - t, r.w, t, "colors.tabs.selected.indicator");
}

static void paint_tabs(const spider_layout_t *layout) {
  if (layout->tab_h <= 0 || layout->tab_w <= 0) {
    return;
  }
  use_font(FONT_TABS);
  SDL_Rect strip = {layout->tab_x, layout->tab_y, layout->tab_w, layout->tab_h};
  theme_fill(strip.x, strip.y, strip.w, strip.h, "colors.tabs.bg");
  int count = spider_tab_count();
  if (count > 0) {
    update_tab_scroll(layout);
    int size = tab_size(layout, count);
    int pad = scaled(spider_setting_int("tabs.padding", NULL));
    const char *indicator = spider_setting_get("tabs.indicator", NULL);
    int bar = indicator && strcmp(indicator, "bar") == 0;
    int favicons = spider_setting_bool("tabs.favicons", NULL);
    uint32_t separator = 0;
    int separators = optional_color("colors.tabs.separator", &separator);
    uint32_t pinned_bg = 0;
    uint32_t pinned_fg = 0;
    int has_pinned_bg = optional_color("colors.tabs.pinned.bg", &pinned_bg);
    int has_pinned_fg = optional_color("colors.tabs.pinned.fg", &pinned_fg);
    spider_client_t *active = spider_tab_active();
    SDL_RenderSetClipRect(g_ui.renderer, &strip);
    for (int i = 0; i < count; i++) {
      spider_client_t *tab = spider_tab_at(i);
      SDL_Rect r = tab_rect(layout, i, size);
      if (r.x + r.w <= strip.x || r.x >= strip.x + strip.w || r.y + r.h <= strip.y ||
          r.y >= strip.y + strip.h) {
        continue;
      }
      int selected = tab == active;
      int hover = i == g_ui.hover_tab;
      if (selected) {
        theme_fill(r.x, r.y, r.w, r.h, "colors.tabs.selected.bg");
      } else if (hover) {
        theme_fill(r.x, r.y, r.w, r.h, "colors.tabs.hover.bg");
      } else if (tab && tab->has_tab_bg) {
        fill_rgba(r.x, r.y, r.w, r.h, tab->tab_bg);
      } else if (tab && tab->pinned && has_pinned_bg) {
        fill_rgba(r.x, r.y, r.w, r.h, pinned_bg);
      } else if (tab && tab->is_private) {
        theme_fill(r.x, r.y, r.w, r.h, "colors.tabs.private.bg");
      }
      if (selected && tab && tab->is_private) {
        theme_fill(r.x, r.y + r.h - 2, r.w, 2, "colors.tabs.private.bg");
      }
      if (bar && tab && tab->loading) {
        theme_fill(r.x, r.y + r.h - scaled(2), r.w, scaled(2), "colors.tabs.indicator.loading");
      }
      if (selected) {
        paint_selected_indicator(layout, r);
      }
      if (separators && i < count - 1) {
        if (layout->vertical) {
          fill_rgba(r.x, r.y + r.h - 1, r.w, 1, separator);
        } else {
          fill_rgba(r.x + r.w - 1, r.y, 1, r.h, separator);
        }
      }
      const char *label = tab_label(tab);
      int ty = text_y(r.y, r.h);
      int text_x = r.x + pad;
      if (favicons && tab && tab->favicon) {
        int icon = r.h - scaled(8);
        if (icon > scaled(16)) {
          icon = scaled(16);
        }
        if (icon > 4) {
          SDL_Rect dest = {r.x + pad, r.y + (r.h - icon) / 2, icon, icon};
          SDL_RenderCopy(g_ui.renderer, tab->favicon, NULL, &dest);
          text_x += icon + scaled(5);
        }
      }
      int text_w = r.x + r.w - pad - text_x;
      if (selected) {
        draw_text_fit(text_x, ty, text_w, label, "colors.tabs.selected.fg");
      } else if (tab && tab->has_tab_fg) {
        draw_text_rgba(text_x, ty, text_w, label, tab->tab_fg);
      } else if (tab && tab->asleep) {
        draw_text_fit(text_x, ty, text_w, label, "colors.tabs.sleeping.fg");
      } else if (tab && tab->pinned && has_pinned_fg) {
        draw_text_rgba(text_x, ty, text_w, label, pinned_fg);
      } else {
        draw_text_fit(text_x, ty, text_w, label, "colors.tabs.fg");
      }
    }
    SDL_RenderSetClipRect(g_ui.renderer, NULL);
  }
  if (layout->vertical) {
    int x = layout->page_x > layout->tab_x ? layout->tab_x + layout->tab_w - 1 : layout->tab_x;
    theme_fill(x, layout->tab_y, 1, layout->tab_h, "colors.tabs.border");
  }
}

static void paint_panel(const spider_layout_t *layout) {
  if (!g_ui.panel_open || layout->panel_h <= 0) {
    return;
  }
  use_font(FONT_PANEL);
  int px = layout->page_x;
  int pw = layout->page_w;
  theme_fill(px, layout->panel_y, pw, layout->panel_h, "colors.panel.bg");
  theme_draw_color("colors.panel.border");
  SDL_RenderDrawLine(g_ui.renderer, px, layout->panel_y, px + pw, layout->panel_y);
  if (!g_ui.panel) {
    return;
  }
  int row = panel_row_h();
  int inner = panel_inner_h(layout);
  SDL_Rect clip = {px, layout->panel_y + panel_pad(), pw, inner};
  SDL_RenderSetClipRect(g_ui.renderer, &clip);
  int y = clip.y - g_ui.panel_scroll * row;
  char *copy = g_strdup(g_ui.panel);
  char *cursor = copy;
  while (cursor) {
    char *line = cursor;
    char *next = strchr(cursor, '\n');
    if (next) {
      *next = '\0';
      cursor = next + 1;
    } else {
      cursor = NULL;
    }
    if (y >= clip.y && y + row <= clip.y + clip.h) {
      if (line[0] == '>' && line[1] == ' ') {
        theme_fill(px, y, pw, row, "colors.panel.selected.bg");
        draw_text(px + panel_pad() + 4, y, line, "colors.panel.selected.fg");
      } else {
        draw_text(px + panel_pad() + 4, y, line, "colors.panel.fg");
      }
    }
    y += row;
  }
  g_free(copy);
  SDL_RenderSetClipRect(g_ui.renderer, NULL);
}

static void paint_progress(const spider_layout_t *layout) {
  theme_fill(layout->page_x, layout->progress_y, layout->page_w, layout->progress_h,
             "colors.progress.bg");
  if (g_ui.progress > 0 && g_ui.progress < 1) {
    int width = (int)(layout->page_w * g_ui.progress);
    theme_fill(layout->page_x, layout->progress_y, width, layout->progress_h, "colors.progress");
  }
}

static const char *status_bg_name(void) {
  spider_client_t *active = spider_tab_active();
  switch (g_ui.mode) {
  case SPIDER_MODE_INSERT:
    return "colors.statusbar.bg.insert";
  case SPIDER_MODE_HINTS:
    return "colors.statusbar.bg.hints";
  case SPIDER_MODE_CONFIRM:
    return "colors.statusbar.bg.confirm";
  case SPIDER_MODE_COMMAND:
    return "colors.statusbar.bg.command";
  case SPIDER_MODE_CARET:
    return "colors.statusbar.bg.caret";
  case SPIDER_MODE_PASSTHROUGH:
    return "colors.statusbar.bg.passthrough";
  default:
    break;
  }
  return active && active->is_private ? "colors.statusbar.bg.private" : "colors.statusbar.bg";
}

static void fill_status_bg(int x, int y, int w, int h) {
  if (g_ui.mode == SPIDER_MODE_CUSTOM) {
    char key[160];
    snprintf(key, sizeof(key), "colors.statusbar.bg.%s",
             spider_bind_mode_name(g_ui.custom_mode));
    fill_rgba(x, y, w, h, spider_setting_color_or(key, "colors.statusbar.bg"));
    return;
  }
  theme_fill(x, y, w, h, status_bg_name());
}

static int text_width(const char *text) {
  int w = 0;
  if (g_font && text && text[0]) {
    TTF_SizeUTF8(g_font, text, &w, NULL);
  }
  return w;
}

static const char *segment_live_text(const spider_segment_t *seg) {
  if (strcmp(seg->name, "url") == 0) {
    return g_ui.status;
  }
  if (strcmp(seg->name, "keys") == 0) {
    return g_ui.keystring;
  }
  if (strcmp(seg->name, "mode") == 0) {
    return g_ui.mode_text;
  }
  return seg->text ? seg->text : "";
}

static void paint_segment(const spider_segment_t *seg, const char *text, int x, int w, int ty,
                          const spider_layout_t *layout) {
  if (seg->has_bg) {
    fill_rgba(x - scaled(4), layout->status_y, w + scaled(8), layout->status_h, seg->bg);
  }
  int full = text_width(text);
  int max_w = full <= w ? full + 16 : w;
  if (seg->has_fg) {
    draw_text_rgba(x, ty, max_w, text, seg->fg);
  } else if (full <= w) {
    draw_text(x, ty, text, "colors.statusbar.fg");
  } else {
    draw_text_fit(x, ty, max_w, text, "colors.statusbar.fg");
  }
}

static void paint_status(const spider_layout_t *layout) {
  use_font(FONT_STATUS);
  fill_status_bg(0, layout->status_y, layout->width, layout->status_h);
  uint32_t border = 0;
  if (optional_color("colors.statusbar.border", &border)) {
    fill_rgba(0, layout->status_y, layout->width, 1, border);
  }
  int ty = text_y(layout->status_y, layout->status_h);
  int pad = scaled(spider_setting_int("statusbar.padding", NULL));
  int gap = scaled(10);
  int right_edge = layout->width - pad;
  for (guint i = g_seg_right ? g_seg_right->len : 0; i > 0; i--) {
    const spider_segment_t *seg = g_ptr_array_index(g_seg_right, i - 1);
    const char *text = segment_live_text(seg);
    if (!text[0]) {
      continue;
    }
    int w = text_width(text);
    right_edge -= w;
    paint_segment(seg, text, right_edge, w, ty, layout);
    right_edge -= gap;
  }
  int x = pad;
  if (g_ui.mode == SPIDER_MODE_COMMAND) {
    if (g_ui.mode_text[0]) {
      draw_text(x, ty, g_ui.mode_text, "colors.statusbar.mode");
      x += text_width(g_ui.mode_text) + gap;
    }
    const char *shown = g_ui.entry[0] ? g_ui.entry : g_placeholder;
    draw_text_fit(x, ty, right_edge - x, shown,
                  g_ui.entry[0] ? "colors.statusbar.fg" : "colors.statusbar.placeholder");
    int caret = 0;
    char saved = g_ui.entry[g_ui.entry_pos];
    g_ui.entry[g_ui.entry_pos] = '\0';
    caret = text_width(g_ui.entry);
    g_ui.entry[g_ui.entry_pos] = saved;
    theme_draw_color("colors.statusbar.fg");
    SDL_RenderDrawLine(g_ui.renderer, x + caret, layout->status_y + 3, x + caret,
                       layout->status_y + layout->status_h - 4);
    return;
  }
  guint n = g_seg_left ? g_seg_left->len : 0;
  for (guint i = 0; i < n; i++) {
    const spider_segment_t *seg = g_ptr_array_index(g_seg_left, i);
    const char *text = segment_live_text(seg);
    if (!text[0]) {
      continue;
    }
    int w = text_width(text);
    if (seg->flexible) {
      int after = 0;
      for (guint j = i + 1; j < n; j++) {
        const char *next = segment_live_text(g_ptr_array_index(g_seg_left, j));
        if (next[0]) {
          after += text_width(next) + gap;
        }
      }
      int room = right_edge - gap - x - after;
      if (w > room) {
        w = room;
      }
    }
    if (x + w > right_edge - gap) {
      w = right_edge - gap - x;
    }
    if (w <= 0) {
      break;
    }
    paint_segment(seg, text, x, w, ty, layout);
    x += w + gap;
  }
}

static void paint_permission(const spider_layout_t *layout) {
  if (!g_perm_open) {
    return;
  }
  int box_w = 420;
  int box_h = 120;
  if (box_w > layout->width - 20) {
    box_w = layout->width - 20;
  }
  g_perm_box.x = (layout->width - box_w) / 2;
  g_perm_box.y = layout->page_y + (layout->page_h - box_h) / 2;
  g_perm_box.w = box_w;
  g_perm_box.h = box_h;
  use_font(FONT_PANEL);
  theme_fill(g_perm_box.x, g_perm_box.y, box_w, box_h, "colors.panel.bg");
  theme_draw_color("colors.panel.border");
  SDL_RenderDrawRect(g_ui.renderer, &g_perm_box);
  draw_text_fit(g_perm_box.x + 16, g_perm_box.y + 24, box_w - 32, g_perm_text,
                "colors.panel.fg");
  g_perm_allow.w = 72;
  g_perm_allow.h = 28;
  g_perm_allow.x = g_perm_box.x + box_w - 16 - g_perm_allow.w;
  g_perm_allow.y = g_perm_box.y + box_h - 16 - g_perm_allow.h;
  g_perm_block = g_perm_allow;
  g_perm_block.x -= g_perm_allow.w + 8;
  theme_draw_color("colors.panel.border");
  SDL_RenderDrawRect(g_ui.renderer, &g_perm_block);
  SDL_RenderDrawRect(g_ui.renderer, &g_perm_allow);
  draw_text(g_perm_block.x + 28, g_perm_block.y + 6, "n", "colors.panel.fg");
  draw_text(g_perm_allow.x + 28, g_perm_allow.y + 6, "y", "colors.panel.fg");
}

static int g_menu_x = 0;
static int g_menu_y = 0;
static int g_menu_pressed = -1;
static SDL_Rect g_menu_box;
static GArray *g_menu_rects = NULL;

void spider_ui_menu_show(int dip_x, int dip_y) {
  spider_layout_t layout;
  current_layout(&layout);
  g_menu_x = layout.page_x + scaled(dip_x);
  g_menu_y = layout.page_y + scaled(dip_y);
  g_menu_pressed = -1;
  if (g_menu_rects) {
    g_array_set_size(g_menu_rects, 0);
  }
  spider_ui_refresh();
}

static int menu_item_at(int x, int y) {
  if (!spider_menu_is_open() || !g_menu_rects) {
    return -1;
  }
  for (guint i = 0; i < g_menu_rects->len; i++) {
    SDL_Rect r = g_array_index(g_menu_rects, SDL_Rect, i);
    if (r.w > 0 && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) {
      return (int)i;
    }
  }
  return -1;
}

static int in_menu_box(int x, int y) {
  return x >= g_menu_box.x && x < g_menu_box.x + g_menu_box.w && y >= g_menu_box.y &&
         y < g_menu_box.y + g_menu_box.h;
}

static void paint_menu(const spider_layout_t *layout) {
  GPtrArray *items = spider_menu_items();
  if (!items) {
    return;
  }
  use_font(FONT_PANEL);
  int pad = scaled(12);
  int edge = scaled(4);
  int row = (g_font ? TTF_FontHeight(g_font) : 15) + scaled(8);
  int sep_h = scaled(9);
  int w = scaled(190);
  int h = edge * 2;
  for (guint i = 0; i < items->len; i++) {
    spider_menu_item_t *item = g_ptr_array_index(items, i);
    if (item->action == SPIDER_MENU_SEPARATOR) {
      h += sep_h;
    } else {
      h += row;
      int tw = text_width(item->label) + pad * 2;
      if (tw > w) {
        w = tw;
      }
    }
  }
  if (w > layout->width - 2) {
    w = layout->width - 2;
  }
  int x = g_menu_x;
  int y = g_menu_y;
  if (x + w > layout->width) {
    x = layout->width - w - 1;
  }
  if (y + h > layout->status_y) {
    y = g_menu_y - h;
  }
  if (y < 0) {
    y = 0;
  }
  if (x < 0) {
    x = 0;
  }
  g_menu_box = (SDL_Rect){x, y, w, h};
  if (!g_menu_rects) {
    g_menu_rects = g_array_new(FALSE, TRUE, sizeof(SDL_Rect));
  }
  g_array_set_size(g_menu_rects, items->len);
  theme_fill(x + scaled(3), y + scaled(3), w, h, "colors.page.bg");
  theme_fill(x, y, w, h, "colors.menu.bg");
  theme_draw_color("colors.menu.border");
  SDL_RenderDrawRect(g_ui.renderer, &g_menu_box);
  int selected = spider_menu_selected();
  int cy = y + edge;
  for (guint i = 0; i < items->len; i++) {
    spider_menu_item_t *item = g_ptr_array_index(items, i);
    SDL_Rect *r = &g_array_index(g_menu_rects, SDL_Rect, i);
    if (item->action == SPIDER_MENU_SEPARATOR) {
      *r = (SDL_Rect){0, 0, 0, 0};
      theme_fill(x + pad / 2, cy + sep_h / 2, w - pad, 1, "colors.menu.separator");
      cy += sep_h;
      continue;
    }
    *r = (SDL_Rect){x, cy, w, row};
    int highlighted = (int)i == selected && item->enabled;
    if (highlighted) {
      theme_fill(x + 1, cy, w - 2, row, "colors.menu.selected.bg");
    }
    const char *color = !item->enabled ? "colors.menu.disabled"
                        : highlighted  ? "colors.menu.selected.fg"
                                       : "colors.menu.fg";
    draw_text_rgba(x + pad, text_y(cy, row), w - pad * 2, item->label,
                   spider_setting_color(color));
    cy += row;
  }
}

static void paint(void) {
  if (!g_ui.renderer) {
    return;
  }
  g_paint_frame++;
  spider_layout_t layout;
  current_layout(&layout);
  theme_draw_color("colors.page.bg");
  SDL_RenderClear(g_ui.renderer);
  paint_tabs(&layout);
  paint_progress(&layout);
  spider_client_t *active = spider_tab_active();
  if (active && active->page) {
    int tex_w = 0;
    int tex_h = 0;
    SDL_QueryTexture(active->page, NULL, NULL, &tex_w, &tex_h);
    int draw_w = tex_w < layout.page_w ? tex_w : layout.page_w;
    int draw_h = tex_h < layout.page_h ? tex_h : layout.page_h;
    SDL_Rect src = {0, 0, draw_w, draw_h};
    SDL_Rect dest = {layout.page_x, layout.page_y, draw_w, draw_h};
    SDL_RenderCopy(g_ui.renderer, active->page, &src, &dest);
    if (active->popup_visible && active->popup) {
      SDL_Rect pop = {layout.page_x + scaled(active->popup_x),
                      layout.page_y + scaled(active->popup_y), active->popup_w,
                      active->popup_h};
      SDL_RenderCopy(g_ui.renderer, active->popup, NULL, &pop);
    }
  } else {
    theme_fill(layout.page_x, layout.page_y, layout.page_w, layout.page_h, "colors.page.bg");
  }
  paint_panel(&layout);
  paint_status(&layout);
  paint_permission(&layout);
  paint_menu(&layout);
  SDL_RenderPresent(g_ui.renderer);
  text_cache_trim();
}

static int page_typing(void) {
  return g_ui.mode == SPIDER_MODE_INSERT || g_ui.mode == SPIDER_MODE_PASSTHROUGH ||
         (g_ui.mode == SPIDER_MODE_CUSTOM && spider_bind_mode_passthrough(g_ui.custom_mode));
}

static void handle_key(const SDL_KeyboardEvent *key) {
  spider_client_t *client = spider_tab_active();
  cef_key_event_t event;
  if (!spider_map_sdl_key((int)key->keysym.scancode, (int)key->keysym.sym,
                          key->keysym.mod, key->repeat, &event)) {
    return;
  }
  if (key->type == SDL_KEYUP) {
    event.type = KEYEVENT_KEYUP;
    if (client && page_typing()) {
      host_send_key(client, &event);
    }
    return;
  }
  if (g_perm_open) {
    spider_handle_key(client, &event);
    return;
  }
  spider_mode_t before = g_ui.mode;
  int handled = spider_handle_key(client, &event);
  if (g_ui.mode != before &&
      (g_ui.mode == SPIDER_MODE_COMMAND || g_ui.mode == SPIDER_MODE_INSERT ||
       g_ui.mode == SPIDER_MODE_PASSTHROUGH)) {
    SDL_FlushEvent(SDL_TEXTINPUT);
  }
  if (!handled) {
    host_send_key(client, &event);
  }
}

static int in_page(const spider_layout_t *layout, int x, int y) {
  return x >= layout->page_x && x < layout->page_x + layout->page_w && y >= layout->page_y &&
         y < layout->page_y + layout->page_h;
}

static void handle_mouse_motion(int x, int y) {
  spider_layout_t layout;
  current_layout(&layout);
  if (spider_menu_is_open()) {
    int index = menu_item_at(x, y);
    if (index >= 0 || !in_menu_box(x, y)) {
      spider_menu_select(index);
    }
    return;
  }
  g_ui.hover_tab = -1;
  if (in_tab_strip(&layout, x, y)) {
    g_ui.hover_tab = spider_ui_tab_at(x, y);
    if (g_page_inside) {
      send_mouse_move(spider_tab_active(), 0, 0, 1);
      g_page_inside = 0;
    }
    return;
  }
  if (g_perm_open) {
    return;
  }
  if (in_page(&layout, x, y)) {
    g_page_inside = 1;
    send_mouse_move(spider_tab_active(), x - layout.page_x, y - layout.page_y, 0);
    return;
  }
  if (g_page_inside) {
    send_mouse_move(spider_tab_active(), x - layout.page_x, y - layout.page_y, 1);
    g_page_inside = 0;
  }
}

static void handle_mouse_down(int x, int y, int button) {
  spider_layout_t layout;
  current_layout(&layout);
  if (spider_menu_is_open()) {
    if (in_menu_box(x, y)) {
      g_menu_pressed = menu_item_at(x, y);
      return;
    }
    spider_menu_close();
    if (button != SDL_BUTTON_RIGHT) {
      return;
    }
  }
  if (g_perm_open) {
    if (in_rect(x, y, g_perm_allow)) {
      permission_finish(1);
    } else if (in_rect(x, y, g_perm_block) || !in_rect(x, y, g_perm_box)) {
      permission_finish(0);
    }
    return;
  }
  if (in_tab_strip(&layout, x, y)) {
    int index = spider_ui_tab_at(x, y);
    if (index >= 0) {
      spider_tab_select(index);
    }
    return;
  }
  if (in_page(&layout, x, y)) {
    uint32_t now = SDL_GetTicks();
    if (button == SDL_BUTTON_LEFT && now - g_last_click_at < 400 &&
        abs(x - g_last_click_x) < 6 && abs(y - g_last_click_y) < 6) {
      g_click_count++;
    } else {
      g_click_count = 1;
    }
    g_last_click_at = now;
    g_last_click_x = x;
    g_last_click_y = y;
    if (button == SDL_BUTTON_LEFT) {
      g_mouse_mod |= EVENTFLAG_LEFT_MOUSE_BUTTON;
    } else if (button == SDL_BUTTON_MIDDLE) {
      g_mouse_mod |= EVENTFLAG_MIDDLE_MOUSE_BUTTON;
    } else if (button == SDL_BUTTON_RIGHT) {
      g_mouse_mod |= EVENTFLAG_RIGHT_MOUSE_BUTTON;
    }
    send_mouse_click(spider_tab_active(), x - layout.page_x, y - layout.page_y, button, 0,
                     g_click_count);
  }
}

static void handle_mouse_up(int x, int y, int button) {
  spider_layout_t layout;
  current_layout(&layout);
  if (spider_menu_is_open() && in_menu_box(x, y)) {
    int index = menu_item_at(x, y);
    int pressed = g_menu_pressed;
    g_menu_pressed = -1;
    if (index >= 0 && index == pressed) {
      spider_menu_activate(index);
    }
  }
  if (button == SDL_BUTTON_LEFT) {
    g_mouse_mod &= ~EVENTFLAG_LEFT_MOUSE_BUTTON;
  } else if (button == SDL_BUTTON_MIDDLE) {
    g_mouse_mod &= ~EVENTFLAG_MIDDLE_MOUSE_BUTTON;
  } else if (button == SDL_BUTTON_RIGHT) {
    g_mouse_mod &= ~EVENTFLAG_RIGHT_MOUSE_BUTTON;
  }
  if (in_page(&layout, x, y)) {
    send_mouse_click(spider_tab_active(), x - layout.page_x, y - layout.page_y, button, 1, 1);
  }
}

void spider_ui_debug_click(int x, int y, int right) {
  int button = right ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT;
  handle_mouse_motion(x, y);
  handle_mouse_down(x, y, button);
  handle_mouse_up(x, y, button);
}

static void handle_wheel(int x, int y, int dx, int dy) {
  spider_layout_t layout;
  current_layout(&layout);
  if (spider_menu_is_open()) {
    spider_menu_close();
  }
  if (in_tab_strip(&layout, x, y) && layout.vertical) {
    int count = spider_tab_count();
    int total = count * tab_row_h();
    g_tab_scroll -= dy * tab_row_h();
    if (g_tab_scroll > total - layout.tab_h) {
      g_tab_scroll = total - layout.tab_h;
    }
    if (g_tab_scroll < 0) {
      g_tab_scroll = 0;
    }
    return;
  }
  if (g_ui.panel_open && y >= layout.panel_y && y < layout.panel_y + layout.panel_h) {
    spider_ui_panel_scroll(dy > 0 ? -1 : 1);
    return;
  }
  spider_client_t *client = spider_tab_active();
  if (!client || !client->browser) {
    return;
  }
  cef_browser_host_t *host = client->browser->get_host(client->browser);
  if (!host) {
    return;
  }
  cef_mouse_event_t event = {0};
  event.x = (int)((x - layout.page_x) / spider_ui_scale());
  event.y = (int)((y - layout.page_y) / spider_ui_scale());
  event.modifiers = mouse_mods();
  host->send_mouse_wheel_event(host, &event, dx * 80, dy * 80);
  host->base.release(&host->base);
}

static void perf_note_input(const SDL_Event *event) {
  if (!g_perf.on || g_perf.input_at) {
    return;
  }
  if (event->type == SDL_KEYDOWN || event->type == SDL_MOUSEBUTTONDOWN ||
      event->type == SDL_MOUSEWHEEL || event->type == SDL_TEXTINPUT) {
    g_perf.input_at = SDL_GetPerformanceCounter();
  }
}

static void note_normal_size(void);

static void handle_event(const SDL_Event *event) {
  perf_note_input(event);
  switch (event->type) {
    case SDL_QUIT:
      spider_request_quit();
      break;
    case SDL_WINDOWEVENT:
      if (event->window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
        g_ui.width = event->window.data1;
        g_ui.height = event->window.data2;
        note_normal_size();
        int count = spider_tab_count();
        for (int i = 0; i < count; i++) {
          spider_resize_browser(spider_tab_at(i));
        }
      } else if (event->window.event == SDL_WINDOWEVENT_MAXIMIZED ||
                 event->window.event == SDL_WINDOWEVENT_RESTORED) {
        note_normal_size();
      } else if (event->window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED) {
        rescale();
      } else if (event->window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
        spider_ui_focus_browser(spider_tab_active());
      } else if (event->window.event == SDL_WINDOWEVENT_CLOSE) {
        spider_request_quit();
      }
      break;
    case SDL_KEYDOWN:
    case SDL_KEYUP:
      handle_key(&event->key);
      break;
    case SDL_TEXTEDITING:
      if (page_typing() && !g_perm_open) {
        spider_ime_composition(spider_tab_active(), event->edit.text, event->edit.start,
                               event->edit.length);
      }
      break;
    case SDL_TEXTINPUT:
      if (g_ui.mode == SPIDER_MODE_COMMAND && !g_perm_open) {
        const char *text = event->text.text;
        while (text && *text) {
          gunichar ch = g_utf8_get_char(text);
          spider_ui_entry_insert(ch);
          text = g_utf8_next_char(text);
        }
      } else if (page_typing()) {
        spider_ime_commit(spider_tab_active(), event->text.text);
      }
      break;
    case SDL_MOUSEMOTION:
      handle_mouse_motion(event->motion.x, event->motion.y);
      break;
    case SDL_MOUSEBUTTONDOWN:
      handle_mouse_down(event->button.x, event->button.y, event->button.button);
      break;
    case SDL_MOUSEBUTTONUP:
      handle_mouse_up(event->button.x, event->button.y, event->button.button);
      break;
    case SDL_MOUSEWHEEL: {
      int x = 0;
      int y = 0;
      SDL_GetMouseState(&x, &y);
      handle_wheel(x, y, event->wheel.x, event->wheel.y);
      break;
    }
    default:
      break;
  }
}

static int g_normal_w = 0;
static int g_normal_h = 0;
static int g_window_saved = 0;
static int g_last_maximized = 0;

static int window_maximized(void) {
  return g_ui.window && (SDL_GetWindowFlags(g_ui.window) & SDL_WINDOW_MAXIMIZED);
}

static void note_normal_size(void) {
  if (!g_ui.window || (SDL_GetWindowFlags(g_ui.window) & SDL_WINDOW_MINIMIZED)) {
    return;
  }
  g_last_maximized = window_maximized();
  if (!g_last_maximized && !(SDL_GetWindowFlags(g_ui.window) & SDL_WINDOW_FULLSCREEN)) {
    SDL_GetWindowSize(g_ui.window, &g_normal_w, &g_normal_h);
  }
}

static int load_window_state(int *w, int *h) {
  char *path = spider_state_path("window");
  char *text = NULL;
  int maximized = 0;
  if (g_file_get_contents(path, &text, NULL, NULL)) {
    int sw = 0;
    int sh = 0;
    if (sscanf(text, "%d %d %d", &sw, &sh, &maximized) >= 2 && sw >= 200 && sh >= 150) {
      SDL_Rect usable;
      if (SDL_GetDisplayUsableBounds(0, &usable) == 0) {
        sw = sw > usable.w ? usable.w : sw;
        sh = sh > usable.h ? usable.h : sh;
      }
      *w = sw;
      *h = sh;
    }
  }
  g_free(text);
  g_free(path);
  return maximized == 1;
}

static void save_window_state(void) {
  if (!g_ui.window || g_window_saved) {
    return;
  }
  g_window_saved = 1;
  note_normal_size();
  if (g_normal_w <= 0 || g_normal_h <= 0) {
    return;
  }
  char *path = spider_state_path("window");
  char *text = g_strdup_printf("%d %d %d\n", g_normal_w, g_normal_h, g_last_maximized);
  g_file_set_contents(path, text, -1, NULL);
  g_free(text);
  g_free(path);
}

void spider_ui_create(void) {
  memset(&g_ui, 0, sizeof(g_ui));
  g_ui.hover_tab = -1;
  g_ui.width = 1100;
  g_ui.height = 700;
  g_ui.running = 1;
  spider_gpu_prepare_sdl();
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
    fprintf(stderr, "spider: SDL_Init: %s\n", SDL_GetError());
    return;
  }
  if (TTF_Init() != 0) {
    fprintf(stderr, "spider: TTF_Init: %s\n", TTF_GetError());
  }
  SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 0);
  int maximized = load_window_state(&g_ui.width, &g_ui.height);
  g_last_maximized = maximized;
  g_normal_w = g_ui.width;
  g_normal_h = g_ui.height;
  g_ui.window = SDL_CreateWindow("spider", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                 g_ui.width, g_ui.height,
                                 SDL_WINDOW_RESIZABLE | SDL_WINDOW_SHOWN |
                                     SDL_WINDOW_ALLOW_HIGHDPI |
                                     (maximized ? SDL_WINDOW_MAXIMIZED : 0));
  if (!g_ui.window) {
    fprintf(stderr, "spider: SDL_CreateWindow: %s\n", SDL_GetError());
    return;
  }
  SDL_SetWindowOpacity(g_ui.window, 1.0f);
  if (maximized) {
    SDL_MaximizeWindow(g_ui.window);
  }
  const char *driver = spider_setting_get("ui.renderer", NULL);
  if (driver && driver[0] && strcmp(driver, "auto") != 0 && !spider_gpu_requested()) {
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, driver);
  }
  g_ui.renderer = SDL_CreateRenderer(g_ui.window, -1, SDL_RENDERER_ACCELERATED);
  if (!g_ui.renderer) {
    g_ui.renderer = SDL_CreateRenderer(g_ui.window, -1, 0);
  }
  const char *forced = SDL_GetHint(SDL_HINT_RENDER_DRIVER);
  if (!g_ui.renderer && forced && forced[0]) {
    spider_message(SPIDER_MSG_WARNING, "SDL's %s renderer is not available (%s); using the default",
                   forced, SDL_GetError());
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "");
    g_ui.renderer = SDL_CreateRenderer(g_ui.window, -1, SDL_RENDERER_ACCELERATED);
    if (!g_ui.renderer) {
      g_ui.renderer = SDL_CreateRenderer(g_ui.window, -1, 0);
    }
  }
  if (!g_ui.renderer) {
    fprintf(stderr, "spider: SDL_CreateRenderer: %s\n", SDL_GetError());
    return;
  }
  SDL_RendererInfo renderer_info = {0};
  SDL_GetRendererInfo(g_ui.renderer, &renderer_info);
  spider_message(SPIDER_MSG_INFO, "drawing with SDL's %s renderer",
                 renderer_info.name ? renderer_info.name : "unknown");
  spider_gpu_init(g_ui.renderer);
  SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
  g_font = open_font();
  char exe_dir[4096];
  spider_exe_dir(exe_dir, sizeof(exe_dir));
  char *icon_path = g_build_filename(exe_dir, "logo.png", NULL);
  SDL_Surface *icon = load_png(icon_path);
  g_free(icon_path);
  if (icon) {
    SDL_SetWindowIcon(g_ui.window, icon);
    SDL_FreeSurface(icon);
  }
  apply_title_bar_theme();
  SDL_GetWindowSize(g_ui.window, &g_ui.width, &g_ui.height);
  g_ui.mode = SPIDER_MODE_NORMAL;
  spider_ui_refresh();
  spider_try_boot();
}

void spider_ui_run(void) {
#ifdef _WIN32
  timeBeginPeriod(1);
#endif
  int dirty = 1;
  Uint64 last_paint = 0;
  while (g_ui.running) {
    SDL_Event event;
    int wait = g_main_context_pending(NULL) ? 0 : 4;
    Uint64 wait_start = g_perf.on ? SDL_GetPerformanceCounter() : 0;
    int got = SDL_WaitEventTimeout(&event, wait);
    if (g_perf.on) {
      g_perf.wait_ticks += SDL_GetPerformanceCounter() - wait_start;
      g_perf.loops++;
    }
    if (got) {
      handle_event(&event);
      while (SDL_PollEvent(&event)) {
        handle_event(&event);
      }
      dirty = 1;
    }
    Uint64 start = SDL_GetTicks64();
    while (g_main_context_iteration(NULL, FALSE)) {
      dirty = 1;
      if (SDL_GetTicks64() - start > 12) {
        break;
      }
    }
    Uint64 now = SDL_GetTicks64();
    if ((dirty && now - last_paint >= 16) || now - last_paint >= 250) {
      Uint64 paint_start = g_perf.on ? SDL_GetPerformanceCounter() : 0;
      paint();
      if (g_perf.on) {
        g_perf.paints++;
        g_perf.paint_ticks += SDL_GetPerformanceCounter() - paint_start;
      }
      last_paint = now;
      dirty = 0;
    }
    perf_report();
  }
#ifdef _WIN32
  timeEndPeriod(1);
#endif
}

void spider_ui_save_window(void) {
  save_window_state();
}

void spider_ui_quit(void) {
  save_window_state();
  g_ui.running = 0;
}
