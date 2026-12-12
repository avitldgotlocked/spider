#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <gio/gio.h>
#include <gio/gunixsocketaddress.h>

static GSocketService *g_service = NULL;
static char *g_socket_path = NULL;

static char *socket_path(void) {
  const char *basedir = g_getenv("SPIDER_BASEDIR");
  if (basedir && basedir[0]) {
    return g_build_filename(basedir, "ipc", NULL);
  }
  char *dir = g_build_filename(g_get_user_runtime_dir(), "spider", NULL);
  g_mkdir_with_parents(dir, 0700);
  char *path = g_build_filename(dir, "ipc", NULL);
  g_free(dir);
  return path;
}

static void clean_arg(GString *out, const char *arg) {
  for (const char *p = arg; *p; p++) {
    g_string_append_c(out, (*p == '\t' || *p == '\n' || *p == '\r') ? ' ' : *p);
  }
}

char *spider_ipc_encode(const char *target, const char *cwd, int argc, char **argv) {
  GString *out = g_string_new("spider1\t");
  clean_arg(out, target ? target : "tab");
  g_string_append_c(out, '\t');
  clean_arg(out, cwd ? cwd : "");
  for (int i = 0; i < argc; i++) {
    g_string_append_c(out, '\t');
    clean_arg(out, argv[i]);
  }
  g_string_append_c(out, '\n');
  return g_string_free(out, FALSE);
}

char **spider_ipc_decode(const char *line) {
  if (!line || !g_str_has_prefix(line, "spider1\t")) {
    return NULL;
  }
  char *copy = g_strdup(line + strlen("spider1\t"));
  g_strchomp(copy);
  char **parts = g_strsplit(copy, "\t", -1);
  g_free(copy);
  if (g_strv_length(parts) < 2) {
    g_strfreev(parts);
    return NULL;
  }
  return parts;
}

char *spider_ipc_resolve_arg(const char *arg, const char *cwd) {
  if (!arg || !arg[0]) {
    return g_strdup("");
  }
  if (!strstr(arg, "://") && (arg[0] == '/' || arg[0] == '.' || arg[0] == '~')) {
    char *path = arg[0] == '~' ? g_build_filename(g_get_home_dir(), arg + 1, NULL)
                 : arg[0] == '/' ? g_strdup(arg)
                                 : g_build_filename(cwd && cwd[0] ? cwd : ".", arg, NULL);
    char *canonical = g_canonicalize_filename(path, NULL);
    g_free(path);
    char *uri = g_filename_to_uri(canonical, NULL, NULL);
    g_free(canonical);
    if (uri) {
      return uri;
    }
  }
  if (!strstr(arg, "://") && cwd && cwd[0]) {
    char *path = g_build_filename(cwd, arg, NULL);
    if (g_file_test(path, G_FILE_TEST_EXISTS)) {
      char *uri = g_filename_to_uri(path, NULL, NULL);
      g_free(path);
      if (uri) {
        return uri;
      }
    } else {
      g_free(path);
    }
  }
  return g_strdup(arg);
}

static void open_args(char **parts) {
  const char *target = parts[0];
  const char *cwd = parts[1];
  int opened = 0;
  spider_client_t *before = spider_tab_active();
  for (int i = 2; parts[i]; i++) {
    if (!parts[i][0]) {
      continue;
    }
    char *arg = spider_ipc_resolve_arg(parts[i], cwd);
    char url[8192];
    spider_normalize_url(arg, url, sizeof(url));
    g_free(arg);
    if (strcmp(target, "private") == 0) {
      spider_tab_create_private(url);
    } else {
      spider_tab_create(url);
    }
    opened++;
  }
  if (opened && strcmp(target, "tab-bg") == 0 && before) {
    spider_tab_select(spider_tab_index(before));
  }
  if (!opened && spider_tab_count() == 0) {
    spider_tab_create(spider_config_home());
  }
  if (spider_ui()->window) {
    SDL_RestoreWindow(spider_ui()->window);
    SDL_RaiseWindow(spider_ui()->window);
  }
}

static void line_read(GObject *source, GAsyncResult *result, gpointer data) {
  GSocketConnection *conn = data;
  char *line = g_data_input_stream_read_line_finish(G_DATA_INPUT_STREAM(source), result, NULL,
                                                    NULL);
  char **parts = spider_ipc_decode(line);
  if (parts) {
    open_args(parts);
    g_strfreev(parts);
  } else if (line) {
    spider_message(SPIDER_MSG_WARNING, "ipc: ignored malformed message");
  }
  g_free(line);
  g_object_unref(source);
  g_object_unref(conn);
}

static gboolean incoming(GSocketService *service, GSocketConnection *conn, GObject *source,
                         gpointer data) {
  (void)service;
  (void)source;
  (void)data;
  GInputStream *in = g_io_stream_get_input_stream(G_IO_STREAM(conn));
  GDataInputStream *lines = g_data_input_stream_new(in);
  g_object_ref(conn);
  g_data_input_stream_read_line_async(lines, G_PRIORITY_DEFAULT, NULL, line_read, conn);
  return TRUE;
}

int spider_ipc_send(const char *target, int argc, char **argv) {
  char *path = socket_path();
  GSocketAddress *address = g_unix_socket_address_new(path);
  GSocketClient *client = g_socket_client_new();
  g_socket_client_set_timeout(client, 2);
  GSocketConnection *conn =
      g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
  int sent = 0;
  if (conn) {
    char *cwd = g_get_current_dir();
    char *message = spider_ipc_encode(target, cwd, argc, argv);
    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(conn));
    sent = g_output_stream_write_all(out, message, strlen(message), NULL, NULL, NULL) &&
           g_output_stream_flush(out, NULL, NULL);
    g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
    g_object_unref(conn);
    g_free(message);
    g_free(cwd);
  }
  g_object_unref(client);
  g_object_unref(address);
  g_free(path);
  return sent;
}

void spider_ipc_listen(void) {
  if (g_service) {
    return;
  }
  g_socket_path = socket_path();
  unlink(g_socket_path);
  GSocketAddress *address = g_unix_socket_address_new(g_socket_path);
  g_service = g_socket_service_new();
  GError *error = NULL;
  if (!g_socket_listener_add_address(G_SOCKET_LISTENER(g_service), address,
                                     G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_DEFAULT, NULL, NULL,
                                     &error)) {
    spider_message(SPIDER_MSG_WARNING, "ipc: %s", error ? error->message : "cannot listen");
    g_clear_error(&error);
    g_object_unref(g_service);
    g_service = NULL;
  } else {
    g_signal_connect(g_service, "incoming", G_CALLBACK(incoming), NULL);
    g_socket_service_start(g_service);
  }
  g_object_unref(address);
}

void spider_ipc_stop(void) {
  if (g_service) {
    g_socket_service_stop(g_service);
    g_object_unref(g_service);
    g_service = NULL;
  }
  if (g_socket_path) {
    unlink(g_socket_path);
    g_free(g_socket_path);
    g_socket_path = NULL;
  }
}
