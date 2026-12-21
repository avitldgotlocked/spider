#include "spider.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#include <gio/gio.h>
#ifndef _WIN32
#include <sys/wait.h>
#endif

#include "include/capi/cef_frame_capi.h"
#include "include/capi/cef_string_visitor_capi.h"

typedef struct spawn_job spawn_job_t;

typedef struct {
  cef_string_visitor_t visitor;
  atomic_int refs;
  spawn_job_t *job;
  int is_html;
} job_visitor_t;

struct spawn_job {
  int id;
  int tab_id;
  int pending;
  int userscript;
  int output;
  int count;
  char **argv;
  char *url;
  char *title;
  char *selection;
  char *html_path;
  char *text_path;
  char *fifo_path;
  int fifo_read;
  int fifo_write;
  guint fifo_watch;
  GString *fifo_buf;
  GString *out;
  GString *err;
  int open_streams;
  int exited;
  int status;
  GPid pid;
  char *cwd;
  char **env_extra;
  char *stdin_data;
  size_t stdin_len;
  size_t stdin_off;
  int stdin_fd;
  guint stdin_watch;
  spider_spawn_done_fn done;
  void *done_data;
#ifdef _WIN32
  GSubprocess *proc;
#endif
};

static GHashTable *g_jobs = NULL;
static GHashTable *g_running = NULL;
static int g_next_job = 0;

static char *runtime_dir(void) {
  char *dir = g_build_filename(g_get_user_runtime_dir(), "spider", NULL);
  g_mkdir_with_parents(dir, 0700);
  return dir;
}

static void job_free(spawn_job_t *job) {
  if (g_running) {
    g_hash_table_remove(g_running, GINT_TO_POINTER(job->id));
  }
  if (job->stdin_watch) {
    g_source_remove(job->stdin_watch);
  }
  if (job->stdin_fd >= 0) {
    close(job->stdin_fd);
  }
  g_free(job->stdin_data);
  g_free(job->cwd);
  g_strfreev(job->env_extra);
  if (job->fifo_watch) {
    g_source_remove(job->fifo_watch);
  }
  if (job->fifo_read >= 0) {
    close(job->fifo_read);
  }
  if (job->fifo_write >= 0) {
    close(job->fifo_write);
  }
  if (job->fifo_path) {
    unlink(job->fifo_path);
  }
  if (job->html_path) {
    unlink(job->html_path);
  }
  if (job->text_path) {
    unlink(job->text_path);
  }
  g_strfreev(job->argv);
  g_free(job->url);
  g_free(job->title);
  g_free(job->selection);
  g_free(job->html_path);
  g_free(job->text_path);
  g_free(job->fifo_path);
  if (job->fifo_buf) {
    g_string_free(job->fifo_buf, TRUE);
  }
  if (job->out) {
    g_string_free(job->out, TRUE);
  }
  if (job->err) {
    g_string_free(job->err, TRUE);
  }
#ifdef _WIN32
  if (job->proc) {
    g_object_unref(job->proc);
  }
#endif
  g_free(job);
}

static void run_fifo_lines(spawn_job_t *job) {
  char *nl;
  while ((nl = memchr(job->fifo_buf->str, '\n', job->fifo_buf->len)) != NULL) {
    *nl = '\0';
    char *line = g_strdup(job->fifo_buf->str);
    g_string_erase(job->fifo_buf, 0, (gssize)(nl - job->fifo_buf->str) + 1);
    g_strstrip(line);
    if (line[0]) {
      spider_client_t *tab = spider_tab_by_id(job->tab_id);
      spider_run_command(tab ? tab : spider_tab_active(), line);
    }
    g_free(line);
  }
}

static void drain_fifo(spawn_job_t *job) {
  char buf[4096];
  ssize_t n;
  while ((n = read(job->fifo_read, buf, sizeof(buf))) > 0) {
    g_string_append_len(job->fifo_buf, buf, n);
  }
  run_fifo_lines(job);
}

#ifndef _WIN32
static gboolean fifo_ready(GIOChannel *source, GIOCondition cond, gpointer data) {
  (void)source;
  (void)cond;
  drain_fifo(data);
  return G_SOURCE_CONTINUE;
}
#endif

static void maybe_finish(spawn_job_t *job) {
  if (!job->exited || job->open_streams > 0) {
    return;
  }
  if (job->fifo_read >= 0) {
    drain_fifo(job);
    if (job->fifo_buf->len) {
      g_string_append_c(job->fifo_buf, '\n');
      run_fifo_lines(job);
    }
  }
#ifdef _WIN32
  if (job->fifo_path && job->fifo_buf) {
    char *commands = NULL;
    gsize len = 0;
    if (g_file_get_contents(job->fifo_path, &commands, &len, NULL) && len) {
      for (gsize i = 0; i < len; i++) {
        if (commands[i] == '\r') {
          commands[i] = '\n';
        }
      }
      g_string_append_len(job->fifo_buf, commands, (gssize)len);
      g_string_append_c(job->fifo_buf, '\n');
      run_fifo_lines(job);
    }
    g_free(commands);
  }
#endif
  if (job->done) {
#ifdef _WIN32
    int code = job->status;
#else
    int code = WIFEXITED(job->status)     ? WEXITSTATUS(job->status)
               : WIFSIGNALED(job->status) ? 128 + WTERMSIG(job->status)
                                          : -1;
#endif
    job->done(code, job->out ? job->out->str : "", job->err ? job->err->str : "",
              job->done_data);
    job_free(job);
    return;
  }
  if (job->err && job->err->len) {
    spider_message(SPIDER_MSG_WARNING, "%s: %s", job->argv[0], job->err->str);
  }
  if (job->output) {
    spider_ui_set_mode(SPIDER_MODE_HELP);
    spider_ui_set_panel(job->out && job->out->len ? job->out->str : "(no output)\n");
  } else if (!g_spawn_check_wait_status(job->status, NULL)) {
    char msg[256];
    snprintf(msg, sizeof(msg), "%s exited with an error", job->argv[0]);
    spider_ui_flash(msg);
    spider_message(SPIDER_MSG_WARNING, "%s", msg);
  }
  job_free(job);
}

#ifndef _WIN32
static void child_exited(GPid pid, gint status, gpointer data) {
  spawn_job_t *job = data;
  g_spawn_close_pid(pid);
  job->exited = 1;
  job->status = status;
  maybe_finish(job);
}

static gboolean read_stream(GIOChannel *source, GIOCondition cond, spawn_job_t *job,
                            GString *dest) {
  int fd = g_io_channel_unix_get_fd(source);
  char buf[4096];
  ssize_t n = (cond & G_IO_IN) ? read(fd, buf, sizeof(buf)) : 0;
  if (n > 0) {
    if (dest->len < (1 << 20)) {
      g_string_append_len(dest, buf, n);
    }
    return G_SOURCE_CONTINUE;
  }
  if (n < 0 && errno == EAGAIN) {
    return G_SOURCE_CONTINUE;
  }
  job->open_streams--;
  maybe_finish(job);
  return G_SOURCE_REMOVE;
}

static gboolean stdout_ready(GIOChannel *source, GIOCondition cond, gpointer data) {
  spawn_job_t *job = data;
  return read_stream(source, cond, job, job->out);
}

static gboolean stderr_ready(GIOChannel *source, GIOCondition cond, gpointer data) {
  spawn_job_t *job = data;
  return read_stream(source, cond, job, job->err);
}

static void watch_stream(spawn_job_t *job, int fd, int is_stdout) {
  GIOChannel *channel = g_io_channel_unix_new(fd);
  g_io_channel_set_close_on_unref(channel, TRUE);
  g_io_add_watch(channel, G_IO_IN | G_IO_HUP | G_IO_ERR, is_stdout ? stdout_ready : stderr_ready,
                 job);
  g_io_channel_unref(channel);
  job->open_streams++;
}

static gboolean stdin_ready(GIOChannel *source, GIOCondition cond, gpointer data) {
  (void)source;
  spawn_job_t *job = data;
  if (cond & G_IO_OUT) {
    while (job->stdin_off < job->stdin_len) {
      ssize_t n = write(job->stdin_fd, job->stdin_data + job->stdin_off,
                        job->stdin_len - job->stdin_off);
      if (n > 0) {
        job->stdin_off += (size_t)n;
      } else if (n < 0 && errno == EAGAIN) {
        return G_SOURCE_CONTINUE;
      } else {
        break;
      }
    }
  }
  close(job->stdin_fd);
  job->stdin_fd = -1;
  job->stdin_watch = 0;
  return G_SOURCE_REMOVE;
}
#endif

static char *write_temp(const char *dir, const char *name, const char *contents) {
  char *path = g_strdup_printf("%s/%s-XXXXXX", dir, name);
  int fd = g_mkstemp(path);
  if (fd < 0) {
    g_free(path);
    return NULL;
  }
  size_t len = strlen(contents ? contents : "");
  ssize_t written = write(fd, contents ? contents : "", len);
  (void)written;
  close(fd);
  return path;
}

#ifdef _WIN32
static char *find_script_file(const char *dir_base, const char *dir, const char *name) {
  static const char *exts[] = {"", ".bat", ".cmd", ".ps1", ".py", ".exe", NULL};
  for (int i = 0; exts[i]; i++) {
    char *file = g_strconcat(name, exts[i], NULL);
    char *path = g_build_filename(dir_base, dir, file, NULL);
    g_free(file);
    if (g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
      return path;
    }
    g_free(path);
  }
  return NULL;
}

static void wrap_windows_script(spawn_job_t *job) {
  const char *script = job->argv[0];
  const char *dot = strrchr(script, '.');
  const char *prefix[6] = {NULL};
  if (dot && (g_ascii_strcasecmp(dot, ".bat") == 0 || g_ascii_strcasecmp(dot, ".cmd") == 0)) {
    prefix[0] = "cmd.exe";
    prefix[1] = "/c";
  } else if (dot && g_ascii_strcasecmp(dot, ".ps1") == 0) {
    prefix[0] = "powershell.exe";
    prefix[1] = "-NoProfile";
    prefix[2] = "-ExecutionPolicy";
    prefix[3] = "Bypass";
    prefix[4] = "-File";
  } else if (dot && g_ascii_strcasecmp(dot, ".py") == 0) {
    prefix[0] = "py.exe";
  } else {
    return;
  }
  GPtrArray *argv = g_ptr_array_new();
  for (int i = 0; prefix[i]; i++) {
    g_ptr_array_add(argv, g_strdup(prefix[i]));
  }
  for (int i = 0; job->argv[i]; i++) {
    g_ptr_array_add(argv, g_strdup(job->argv[i]));
  }
  g_ptr_array_add(argv, NULL);
  g_strfreev(job->argv);
  job->argv = (char **)g_ptr_array_free(argv, FALSE);
}
#endif

static char *resolve_userscript(const char *name) {
#ifdef _WIN32
  if (strchr(name, '/') || strchr(name, '\\') || strchr(name, ':')) {
    return name[0] == '~' ? g_build_filename(g_get_home_dir(), name + 1, NULL) : g_strdup(name);
  }
  const char *win_dirs[] = {"spider/userscripts-bin", "qutebrowser/userscripts", NULL};
  for (int i = 0; win_dirs[i]; i++) {
    char *path = find_script_file(g_get_user_config_dir(), win_dirs[i], name);
    if (!path) {
      path = find_script_file(g_get_user_data_dir(), win_dirs[i], name);
    }
    if (path) {
      return path;
    }
  }
  return g_find_program_in_path(name);
#else
  if (strchr(name, '/')) {
    return name[0] == '~' ? g_build_filename(g_get_home_dir(), name + 1, NULL) : g_strdup(name);
  }
  const char *dirs[] = {"spider/userscripts-bin", "qutebrowser/userscripts", NULL};
  for (int i = 0; dirs[i]; i++) {
    char *path = g_build_filename(g_get_user_config_dir(), dirs[i], name, NULL);
    if (g_file_test(path, G_FILE_TEST_IS_EXECUTABLE)) {
      return path;
    }
    g_free(path);
    path = g_build_filename(g_get_user_data_dir(), dirs[i], name, NULL);
    if (g_file_test(path, G_FILE_TEST_IS_EXECUTABLE)) {
      return path;
    }
    g_free(path);
  }
  char *found = g_find_program_in_path(name);
  return found;
#endif
}

#ifdef _WIN32
static void communicated(GObject *source, GAsyncResult *result, gpointer data) {
  spawn_job_t *job = data;
  GBytes *out = NULL;
  GBytes *err = NULL;
  GError *error = NULL;
  g_subprocess_communicate_finish(G_SUBPROCESS(source), result, &out, &err, &error);
  job->out = g_string_new("");
  job->err = g_string_new("");
  if (out) {
    gsize len = 0;
    const char *data_out = g_bytes_get_data(out, &len);
    g_string_append_len(job->out, data_out, (gssize)MIN(len, (gsize)(1 << 20)));
    g_bytes_unref(out);
  }
  if (err) {
    gsize len = 0;
    const char *data_err = g_bytes_get_data(err, &len);
    g_string_append_len(job->err, data_err, (gssize)MIN(len, (gsize)(1 << 20)));
    g_bytes_unref(err);
  }
  if (error) {
    g_string_append(job->err, error->message);
    g_clear_error(&error);
  }
  job->exited = 1;
  job->status = g_subprocess_get_if_exited(job->proc) ? g_subprocess_get_exit_status(job->proc)
                                                      : -1;
  maybe_finish(job);
}

static void launch_subprocess(spawn_job_t *job, char **env) {
  GSubprocessFlags flags = G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE;
  if (job->stdin_data) {
    flags |= G_SUBPROCESS_FLAGS_STDIN_PIPE;
  }
  GSubprocessLauncher *launcher = g_subprocess_launcher_new(flags);
  g_subprocess_launcher_set_environ(launcher, env);
  if (job->cwd) {
    g_subprocess_launcher_set_cwd(launcher, job->cwd);
  }
  GError *error = NULL;
  job->proc = g_subprocess_launcher_spawnv(launcher, (const char *const *)job->argv, &error);
  g_object_unref(launcher);
  if (!job->proc) {
    const char *why = error ? error->message : "spawn failed";
    spider_message(SPIDER_MSG_ERROR, "spawn %s: %s", job->argv[0], why);
    if (job->done) {
      job->done(-1, "", why, job->done_data);
    } else {
      spider_ui_flash(why);
    }
    g_clear_error(&error);
    job_free(job);
    return;
  }
  if (!g_running) {
    g_running = g_hash_table_new(g_direct_hash, g_direct_equal);
  }
  g_hash_table_insert(g_running, GINT_TO_POINTER(job->id), job);
  GBytes *input = job->stdin_data ? g_bytes_new(job->stdin_data, job->stdin_len) : NULL;
  g_subprocess_communicate_async(job->proc, input, NULL, communicated, job);
  if (input) {
    g_bytes_unref(input);
  }
}
#endif

static void launch(spawn_job_t *job) {
  char **env = g_get_environ();
  char *rundir = runtime_dir();
  if (job->userscript) {
    char *script = resolve_userscript(job->argv[0]);
    if (!script) {
      char msg[512];
      snprintf(msg, sizeof(msg), "userscript not found: %s", job->argv[0]);
      spider_ui_flash(msg);
      spider_message(SPIDER_MSG_ERROR, "%s", msg);
      g_free(rundir);
      g_strfreev(env);
      job_free(job);
      return;
    }
    g_free(job->argv[0]);
    job->argv[0] = script;

#ifdef _WIN32
    wrap_windows_script(job);
    job->fifo_path = g_strdup_printf("%s\\commands-%d-%d.txt", rundir, (int)getpid(), job->id);
    g_file_set_contents(job->fifo_path, "", 0, NULL);
    job->fifo_buf = g_string_new("");
#else
    job->fifo_path = g_strdup_printf("%s/fifo-%d-%d", rundir, (int)getpid(), job->id);
    unlink(job->fifo_path);
    if (mkfifo(job->fifo_path, 0600) == 0) {
      job->fifo_read = open(job->fifo_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
      job->fifo_write = open(job->fifo_path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
      job->fifo_buf = g_string_new("");
      if (job->fifo_read >= 0) {
        GIOChannel *channel = g_io_channel_unix_new(job->fifo_read);
        job->fifo_watch = g_io_add_watch(channel, G_IO_IN, fifo_ready, job);
        g_io_channel_unref(channel);
      }
    }
#endif
    char *config_dir = g_build_filename(g_get_user_config_dir(), "spider", NULL);
    char *data_dir = g_build_filename(g_get_user_data_dir(), "spider", NULL);
    const char *downloads = spider_setting_get("downloads.dir", NULL);
    char *download_dir = downloads && downloads[0]
                             ? g_strdup(downloads)
                             : g_strdup(g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD));
    char count[16];
    snprintf(count, sizeof(count), "%d", job->count > 0 ? job->count : 1);
    struct {
      const char *name;
      const char *value;
    } vars[] = {
        {"MODE", "command"},
        {"URL", job->url},
        {"TITLE", job->title},
        {"SELECTED_TEXT", job->selection ? job->selection : ""},
        {"HTML", job->html_path ? job->html_path : ""},
        {"TEXT", job->text_path ? job->text_path : ""},
        {"FIFO", job->fifo_path ? job->fifo_path : ""},
        {"CONFIG_DIR", config_dir},
        {"DATA_DIR", data_dir},
        {"DOWNLOAD_DIR", download_dir ? download_dir : ""},
        {"USER_AGENT", spider_setting_get("user-agent", NULL)},
        {"COUNT", count},
        {"COMMANDLINE_TEXT", ""},
        {"VERSION", "spider"},
    };
    for (size_t i = 0; i < G_N_ELEMENTS(vars); i++) {
      char key[64];
      snprintf(key, sizeof(key), "QUTE_%s", vars[i].name);
      env = g_environ_setenv(env, key, vars[i].value ? vars[i].value : "", TRUE);
      snprintf(key, sizeof(key), "SPIDER_%s", vars[i].name);
      env = g_environ_setenv(env, key, vars[i].value ? vars[i].value : "", TRUE);
    }
    g_free(config_dir);
    g_free(data_dir);
    g_free(download_dir);
  }
  g_free(rundir);

  for (int i = 0; job->env_extra && job->env_extra[i]; i++) {
    char *eq = strchr(job->env_extra[i], '=');
    if (eq) {
      char *key = g_strndup(job->env_extra[i], (gsize)(eq - job->env_extra[i]));
      env = g_environ_setenv(env, key, eq + 1, TRUE);
      g_free(key);
    }
  }
#ifdef _WIN32
  launch_subprocess(job, env);
  g_strfreev(env);
}
#else
  GPid pid = 0;
  int out_fd = -1;
  int err_fd = -1;
  int in_fd = -1;
  GError *error = NULL;
  int ok = g_spawn_async_with_pipes(job->cwd, job->argv, env,
                                    G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD, NULL, NULL,
                                    &pid, job->stdin_data ? &in_fd : NULL, &out_fd, &err_fd,
                                    &error);
  g_strfreev(env);
  if (!ok) {
    const char *why = error ? error->message : "spawn failed";
    spider_message(SPIDER_MSG_ERROR, "spawn %s: %s", job->argv[0], why);
    if (job->done) {
      job->done(-1, "", why, job->done_data);
    } else {
      spider_ui_flash(why);
    }
    g_clear_error(&error);
    job_free(job);
    return;
  }
  job->pid = pid;
  if (!g_running) {
    g_running = g_hash_table_new(g_direct_hash, g_direct_equal);
  }
  g_hash_table_insert(g_running, GINT_TO_POINTER(job->id), job);
  if (in_fd >= 0) {
    fcntl(in_fd, F_SETFL, O_NONBLOCK);
    job->stdin_fd = in_fd;
    GIOChannel *channel = g_io_channel_unix_new(in_fd);
    job->stdin_watch = g_io_add_watch(channel, G_IO_OUT | G_IO_ERR | G_IO_HUP, stdin_ready, job);
    g_io_channel_unref(channel);
  }
  job->out = g_string_new("");
  job->err = g_string_new("");
  fcntl(out_fd, F_SETFL, O_NONBLOCK);
  fcntl(err_fd, F_SETFL, O_NONBLOCK);
  watch_stream(job, out_fd, 1);
  watch_stream(job, err_fd, 0);
  g_child_watch_add(pid, child_exited, job);
}
#endif

static void job_piece_done(spawn_job_t *job) {
  if (--job->pending > 0) {
    return;
  }
  g_hash_table_remove(g_jobs, GINT_TO_POINTER(job->id));
  launch(job);
}

static void CEF_CALLBACK visitor_add_ref(cef_base_ref_counted_t *base) {
  atomic_fetch_add(&((job_visitor_t *)base)->refs, 1);
}

static int CEF_CALLBACK visitor_release(cef_base_ref_counted_t *base) {
  job_visitor_t *v = (job_visitor_t *)base;
  if (atomic_fetch_sub(&v->refs, 1) == 1) {
    g_free(v);
    return 1;
  }
  return 0;
}

static int CEF_CALLBACK visitor_has_one_ref(cef_base_ref_counted_t *base) {
  return atomic_load(&((job_visitor_t *)base)->refs) == 1;
}

static int CEF_CALLBACK visitor_has_at_least_one_ref(cef_base_ref_counted_t *base) {
  return atomic_load(&((job_visitor_t *)base)->refs) >= 1;
}

typedef struct {
  int job_id;
  int is_html;
  char *text;
} visit_result_t;

static gboolean deliver_visit(gpointer data) {
  visit_result_t *r = data;
  spawn_job_t *job = g_jobs ? g_hash_table_lookup(g_jobs, GINT_TO_POINTER(r->job_id)) : NULL;
  if (job) {
    char *dir = runtime_dir();
    char *path = write_temp(dir, r->is_html ? "html" : "text", r->text);
    g_free(dir);
    if (r->is_html) {
      job->html_path = path;
    } else {
      job->text_path = path;
    }
    job_piece_done(job);
  }
  g_free(r->text);
  g_free(r);
  return G_SOURCE_REMOVE;
}

static void CEF_CALLBACK visitor_visit(cef_string_visitor_t *self, const cef_string_t *string) {
  job_visitor_t *v = (job_visitor_t *)self;
  visit_result_t *r = g_new0(visit_result_t, 1);
  r->job_id = v->job->id;
  r->is_html = v->is_html;
  r->text = spider_cef_to_utf8(string);
  g_idle_add(deliver_visit, r);
}

static void request_text(spawn_job_t *job, cef_frame_t *frame, int is_html) {
  job_visitor_t *v = g_new0(job_visitor_t, 1);
  v->visitor.base.size = sizeof(cef_string_visitor_t);
  v->visitor.base.add_ref = visitor_add_ref;
  v->visitor.base.release = visitor_release;
  v->visitor.base.has_one_ref = visitor_has_one_ref;
  v->visitor.base.has_at_least_one_ref = visitor_has_at_least_one_ref;
  v->visitor.visit = visitor_visit;
  atomic_store(&v->refs, 1);
  v->job = job;
  v->is_html = is_html;
  if (is_html) {
    frame->get_source(frame, &v->visitor);
  } else {
    frame->get_text(frame, &v->visitor);
  }
}

int spider_spawn_message(spider_client_t *client, const char *message) {
  (void)client;
  if (!g_str_has_prefix(message, "spider:spawn-sel\t")) {
    return 0;
  }
  const char *rest = message + strlen("spider:spawn-sel\t");
  int id = atoi(rest);
  const char *tab = strchr(rest, '\t');
  spawn_job_t *job = g_jobs ? g_hash_table_lookup(g_jobs, GINT_TO_POINTER(id)) : NULL;
  if (job) {
    job->selection = tab ? g_uri_unescape_string(tab + 1, NULL) : g_strdup("");
    job_piece_done(job);
  }
  return 1;
}

static gboolean job_timeout(gpointer data) {
  int id = GPOINTER_TO_INT(data);
  spawn_job_t *job = g_jobs ? g_hash_table_lookup(g_jobs, GINT_TO_POINTER(id)) : NULL;
  if (job) {
    job->pending = 1;
    job_piece_done(job);
  }
  return G_SOURCE_REMOVE;
}

void spider_spawn(spider_client_t *client, const char *arg) {
  spider_spawn_count(client, arg, 0);
}

void spider_spawn_count(spider_client_t *client, const char *arg, int count) {
  int userscript = 0;
  int output = 0;
  while (arg && *arg == '-') {
    if (g_str_has_prefix(arg, "-u ") || g_str_has_prefix(arg, "--userscript ")) {
      userscript = 1;
    } else if (g_str_has_prefix(arg, "-o ") || g_str_has_prefix(arg, "--output ")) {
      output = 1;
    } else if (g_str_has_prefix(arg, "-d ") || g_str_has_prefix(arg, "--detach ")) {
    } else {
      break;
    }
    arg = strchr(arg, ' ');
    while (arg && *arg == ' ') {
      arg++;
    }
  }
  if (!arg || !arg[0]) {
    spider_ui_flash("spawn [-u] [-o] COMMAND [ARGS]");
    return;
  }
  int argc = 0;
  char **argv = NULL;
  GError *error = NULL;
  if (!g_shell_parse_argv(arg, &argc, &argv, &error)) {
    spider_ui_flash(error ? error->message : "bad command line");
    g_clear_error(&error);
    return;
  }
  spawn_job_t *job = g_new0(spawn_job_t, 1);
  job->id = ++g_next_job;
  job->tab_id = client ? client->id : 0;
  job->userscript = userscript;
  job->output = output;
  job->count = count;
  job->argv = argv;
  job->url = g_strdup(client && client->url ? client->url : "");
  job->title = g_strdup(client && client->title ? client->title : "");
  job->fifo_read = -1;
  job->fifo_write = -1;
  job->stdin_fd = -1;
  cef_frame_t *frame = userscript && client && client->browser
                           ? client->browser->get_main_frame(client->browser)
                           : NULL;
  if (!frame) {
    launch(job);
    return;
  }
  if (!g_jobs) {
    g_jobs = g_hash_table_new(g_direct_hash, g_direct_equal);
  }
  g_hash_table_insert(g_jobs, GINT_TO_POINTER(job->id), job);
  job->pending = 3;
  request_text(job, frame, 1);
  request_text(job, frame, 0);
  frame->base.release(&frame->base);
  char js[256];
  snprintf(js, sizeof(js),
           "console.log('spider:spawn-sel\\t%d\\t'+encodeURIComponent(String(window.getSelection())));",
           job->id);
  spider_exec_js(client->browser, js);
  g_timeout_add(3000, job_timeout, GINT_TO_POINTER(job->id));
}

int spider_spawn_argv(char **argv, const spider_spawn_opts_t *opts, spider_spawn_done_fn done,
                      void *data) {
  if (!argv || !argv[0]) {
    if (done) {
      done(-1, "", "empty command", data);
    }
    return 0;
  }
  spawn_job_t *job = g_new0(spawn_job_t, 1);
  job->id = ++g_next_job;
  job->argv = g_strdupv(argv);
  job->url = g_strdup("");
  job->title = g_strdup("");
  job->fifo_read = -1;
  job->fifo_write = -1;
  job->stdin_fd = -1;
  job->done = done;
  job->done_data = data;
  if (opts) {
    job->cwd = opts->cwd && opts->cwd[0] ? g_strdup(opts->cwd) : NULL;
    job->env_extra = opts->env ? g_strdupv(opts->env) : NULL;
    if (opts->stdin_data) {
      job->stdin_len = opts->stdin_len;
      job->stdin_data = g_malloc(opts->stdin_len + 1);
      memcpy(job->stdin_data, opts->stdin_data, opts->stdin_len);
      job->stdin_data[opts->stdin_len] = '\0';
    }
    job->userscript = opts->userscript;
    if (opts->tab) {
      g_free(job->url);
      g_free(job->title);
      job->tab_id = opts->tab->id;
      job->url = g_strdup(opts->tab->url ? opts->tab->url : "");
      job->title = g_strdup(opts->tab->title ? opts->tab->title : "");
    }
  }
  int id = job->id;
  launch(job);
  return id;
}

int spider_spawn_kill(int id, int sig) {
  spawn_job_t *job = g_running ? g_hash_table_lookup(g_running, GINT_TO_POINTER(id)) : NULL;
#ifdef _WIN32
  if (!job || job->exited) {
    return 0;
  }
#else
  if (!job || job->exited || job->pid <= 0) {
    return 0;
  }
#endif
#ifdef _WIN32
  (void)sig;
  if (!job->proc) {
    return 0;
  }
  g_subprocess_force_exit(job->proc);
  return 1;
#else
  return kill(job->pid, sig > 0 ? sig : SIGTERM) == 0;
#endif
}
