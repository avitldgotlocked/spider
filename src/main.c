#include "spider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <SDL_ttf.h>

#include "include/cef_api_hash.h"
#include "include/cef_version.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include "include/cef_sandbox_win.h"
#else
#include <X11/Xlib.h>
#endif

#ifndef SPIDER_VERSION_STRING
#define SPIDER_VERSION_STRING "unknown"
#endif

#ifdef _WIN32
static void attach_console(void) {
  if (AttachConsole(ATTACH_PARENT_PROCESS)) {
    freopen("CONOUT$", "w", stdout);
    freopen("CONOUT$", "w", stderr);
  }
}
#else
static int x11_error_handler(Display *display, XErrorEvent *event) {
  (void)display;
  fprintf(stderr, "spider: X11 error code %d (request %u)\n",
          (int)event->error_code, event->request_code);
  return 0;
}

static int x11_io_error_handler(Display *display) {
  (void)display;
  fprintf(stderr, "spider: X11 connection lost\n");
  return 0;
}
#endif

static void set_path_setting(cef_string_t *field, const char *path) {
  cef_string_from_utf8(path, strlen(path), field);
}

static void usage(void) {
  printf("usage: spider [options] [URL|FILE]...\n"
         "  --target tab|tab-bg|private   where URLs open in a running spider (default tab)\n"
         "  --private                     same as --target private\n"
         "  --new-instance                do not hand URLs to a running spider\n"
         "  --basedir DIR                 separate profile (config, data, cache) under DIR\n"
         "  --no-sandbox                  disable the Chromium sandbox for this run\n"
         "  --help, --version\n");
}

#ifndef _WIN32
int spider_sandbox_usable(const char *exe_dir, char *why, size_t why_len) {
  char path[4096];
  snprintf(path, sizeof(path), "%s/chrome-sandbox", exe_dir);
  struct stat st;
  if (stat(path, &st) == 0 && st.st_uid == 0 && (st.st_mode & S_ISUID)) {
    return 1;
  }
  char *text = NULL;
  if (g_file_get_contents("/proc/sys/kernel/apparmor_restrict_unprivileged_userns", &text, NULL,
                          NULL)) {
    int restricted = atoi(text) != 0;
    g_free(text);
    if (restricted) {
      snprintf(why, why_len, "AppArmor restricts user namespaces and %s is not setuid root",
               path);
      return 0;
    }
  }
  if (g_file_get_contents("/proc/sys/kernel/unprivileged_userns_clone", &text, NULL, NULL)) {
    int allowed = atoi(text) != 0;
    g_free(text);
    if (!allowed) {
      snprintf(why, why_len, "user namespaces are disabled and %s is not setuid root", path);
      return 0;
    }
  }
  if (g_file_get_contents("/proc/sys/user/max_user_namespaces", &text, NULL, NULL)) {
    int max = atoi(text);
    g_free(text);
    if (max <= 0) {
      snprintf(why, why_len, "user namespaces are disabled and %s is not setuid root", path);
      return 0;
    }
  }
  return 1;
}
#endif

static void use_basedir(const char *dir) {
  char *abs = g_canonicalize_filename(dir, NULL);
  g_mkdir_with_parents(abs, 0700);
  char *config = g_build_filename(abs, "config", NULL);
  char *data = g_build_filename(abs, "data", NULL);
  char *cache = g_build_filename(abs, "cache", NULL);
  g_setenv("XDG_CONFIG_HOME", config, TRUE);
  g_setenv("XDG_DATA_HOME", data, TRUE);
  g_setenv("XDG_CACHE_HOME", cache, TRUE);
  g_setenv("SPIDER_BASEDIR", abs, TRUE);
  g_free(config);
  g_free(data);
  g_free(cache);
  g_free(abs);
}

static int spider_main(int argc, char **argv, cef_main_args_t *main_args, void *sandbox_info) {
  cef_api_hash(CEF_API_VERSION, 0);

  cef_app_t *app = spider_app_create();
  int exit_code = cef_execute_process(main_args, app, sandbox_info);
  if (exit_code >= 0) {
    return exit_code;
  }
#ifdef _WIN32
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
#endif

  const char *target = "tab";
  int new_instance = 0;
  int no_sandbox = 0;
  char **urls = g_new0(char *, argc + 1);
  int url_count = 0;
  for (int i = 1; i < argc; i++) {
    const char *arg = argv[i];
    if (!arg) {
      continue;
    }
    if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
#ifdef _WIN32
      attach_console();
#endif
      usage();
      return 0;
    } else if (strcmp(arg, "--version") == 0) {
#ifdef _WIN32
      attach_console();
#endif
      printf("spider %s (CEF %s)\n", SPIDER_VERSION_STRING, CEF_VERSION);
      return 0;
    } else if (strcmp(arg, "--new-instance") == 0) {
      new_instance = 1;
    } else if (strcmp(arg, "--no-sandbox") == 0) {
      no_sandbox = 1;

    } else if (strcmp(arg, "--private") == 0) {
      target = "private";
    } else if (strcmp(arg, "--target") == 0 && i + 1 < argc) {
      target = argv[++i];
    } else if (g_str_has_prefix(arg, "--target=")) {
      target = arg + strlen("--target=");
    } else if (strcmp(arg, "--basedir") == 0 && i + 1 < argc) {
      use_basedir(argv[++i]);
    } else if (g_str_has_prefix(arg, "--basedir=")) {
      use_basedir(arg + strlen("--basedir="));
    } else if (arg[0] == '-') {
      continue;
    } else {
      urls[url_count++] = (char *)arg;
    }
  }
  if (strcmp(target, "window") == 0) {
    target = "tab";
  }
  if (strcmp(target, "tab") != 0 && strcmp(target, "tab-bg") != 0 &&
      strcmp(target, "private") != 0) {
    fprintf(stderr, "spider: unknown --target %s\n", target);
    return 2;
  }

  if (!new_instance && spider_ipc_send(target, url_count, urls)) {
    g_free(urls);
    return 0;
  }

  char *cwd = g_get_current_dir();
  GString *startup = g_string_new("");
  for (int i = 0; i < url_count; i++) {
    char *resolved = spider_ipc_resolve_arg(urls[i], cwd);
    g_string_append_printf(startup, "%s%s", startup->len ? "\n" : "", resolved);
    g_free(resolved);
  }
  spider_set_startup_url(startup->str);
  spider_set_startup_target(target);
  g_string_free(startup, TRUE);
  g_free(cwd);
  g_free(urls);

  spider_config_load();
  spider_lua_init();
  spider_ipc_listen();

  char exe_dir[4096];
  spider_exe_dir(exe_dir, sizeof(exe_dir));
  char locales[4096];
  snprintf(locales, sizeof(locales), "%s" G_DIR_SEPARATOR_S "locales", exe_dir);

  const char *cache_root = NULL;
  char cache_buf[4096];
  const char *xdg = getenv("XDG_CACHE_HOME");
#ifdef _WIN32
  if (xdg && xdg[0]) {
    snprintf(cache_buf, sizeof(cache_buf), "%s\\spider", xdg);
  } else {
    snprintf(cache_buf, sizeof(cache_buf), "%s\\spider\\browser", g_get_user_data_dir());
  }
  cache_root = cache_buf;
#else
  const char *home = getenv("HOME");
  if (xdg && xdg[0]) {
    snprintf(cache_buf, sizeof(cache_buf), "%s/spider", xdg);
    cache_root = cache_buf;
  } else if (home && home[0]) {
    snprintf(cache_buf, sizeof(cache_buf), "%s/.cache/spider", home);
    cache_root = cache_buf;
  } else {
    cache_root = "/tmp/spider";
  }
#endif
  char cache_path[4096];
  snprintf(cache_path, sizeof(cache_path), "%s" G_DIR_SEPARATOR_S "cache", cache_root);
  g_mkdir_with_parents(cache_path, 0700);

  cef_settings_t settings = {0};
  settings.size = sizeof(settings);
  int sandbox = !no_sandbox && spider_setting_bool("sandbox", NULL);
#ifdef _WIN32
  if (sandbox && !sandbox_info) {
    spider_message(SPIDER_MSG_WARNING,
                   "running without the sandbox: start spider.exe, not spider.dll directly");
    sandbox = 0;
  }
#else
  if (sandbox) {
    char why[512] = "";
    if (!spider_sandbox_usable(exe_dir, why, sizeof(why))) {
      spider_message(SPIDER_MSG_WARNING,
                     "running without the sandbox: %s (see README, or :set sandbox false)", why);
      sandbox = 0;
    }
  }
#endif
  settings.no_sandbox = sandbox ? 0 : 1;
  settings.persist_session_cookies = 1;
  settings.external_message_pump = 1;
  settings.windowless_rendering_enabled = 1;
  settings.log_severity = LOGSEVERITY_WARNING;
  set_path_setting(&settings.resources_dir_path, exe_dir);
  set_path_setting(&settings.locales_dir_path, locales);
  set_path_setting(&settings.root_cache_path, cache_root);
  set_path_setting(&settings.cache_path, cache_path);
  const char *user_agent = spider_setting_get("user-agent", NULL);
  if (user_agent && user_agent[0]) {
    set_path_setting(&settings.user_agent, user_agent);
  }

  if (!cef_initialize(main_args, &settings, app, sandbox ? sandbox_info : NULL)) {
    fprintf(stderr, "spider: cef_initialize failed\n");
    spider_ipc_stop();
    return 1;
  }
  cef_string_clear(&settings.resources_dir_path);
  cef_string_clear(&settings.locales_dir_path);
  cef_string_clear(&settings.root_cache_path);
  cef_string_clear(&settings.cache_path);
  cef_string_clear(&settings.user_agent);

#ifndef _WIN32
  XSetErrorHandler(x11_error_handler);
  XSetIOErrorHandler(x11_io_error_handler);
#endif

  spider_ui_create();
  spider_pump_arm();
  spider_ui_run();

  spider_adblock_stop();
  spider_ipc_stop();
  spider_lua_shutdown();
  cef_shutdown();
  TTF_Quit();
  SDL_Quit();
  return 0;
}

#ifdef _WIN32
int RunWinMain(HINSTANCE instance, LPWSTR command_line, int show, void *sandbox_info,
               cef_version_info_t *version_info) {
  (void)command_line, (void)show, (void)version_info;
  int argc = 0;
  wchar_t **wide = CommandLineToArgvW(GetCommandLineW(), &argc);
  char **argv = g_new0(char *, argc + 1);
  for (int i = 0; wide && i < argc; i++) {
    argv[i] = g_utf16_to_utf8((const gunichar2 *)wide[i], -1, NULL, NULL, NULL);
    if (!argv[i]) {
      argv[i] = g_strdup("");
    }
  }
  if (wide) {
    LocalFree(wide);
  }
  SDL_SetMainReady();
  cef_main_args_t main_args = {instance};
  int code = spider_main(argc, argv, &main_args, sandbox_info);
  g_strfreev(argv);
  return code;
}
#else
int main(int argc, char **argv) {
  cef_main_args_t main_args = {0};
  main_args.argc = argc;
  main_args.argv = argv;
  return spider_main(argc, argv, &main_args, NULL);
}
#endif
