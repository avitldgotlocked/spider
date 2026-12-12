cmake_minimum_required(VERSION 3.16)
project(spider C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CEF_VERSION "158.0.7+g8900448+chromium-158.0.8127.108" CACHE STRING
  "CEF standard distribution version")
set(CEF_PLATFORM "linux64" CACHE STRING "CEF platform directory name")
set(CEF_DISTRIBUTION_TYPE "minimal" CACHE STRING
  "CEF distribution: minimal (Release only, smaller download) or empty for standard")
option(SPIDER_STRIP_CEF "Strip libcef.so's debug symbols (about 1 GB) after download" ON)

include(cmake/DownloadCEF.cmake)
DownloadCEF("${CEF_VERSION}" "${CEF_PLATFORM}" "${CEF_DISTRIBUTION_TYPE}"
  "${CMAKE_SOURCE_DIR}/third_party" ${SPIDER_STRIP_CEF})

find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
pkg_check_modules(SDL2_TTF REQUIRED IMPORTED_TARGET SDL2_ttf)
pkg_check_modules(GLIB REQUIRED IMPORTED_TARGET glib-2.0)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)
pkg_check_modules(X11 REQUIRED IMPORTED_TARGET x11)
pkg_check_modules(PNG REQUIRED IMPORTED_TARGET libpng)
pkg_check_modules(LIBSECRET REQUIRED IMPORTED_TARGET libsecret-1)
pkg_check_modules(EGL REQUIRED IMPORTED_TARGET egl)
pkg_check_modules(GLES REQUIRED IMPORTED_TARGET glesv2)
pkg_check_modules(LUA IMPORTED_TARGET lua>=5.4)
if(NOT LUA_FOUND)
  pkg_check_modules(LUA REQUIRED IMPORTED_TARGET lua5.4)
endif()

set(CEF_LIB "${CEF_ROOT}/Release/libcef.so")
if(NOT EXISTS "${CEF_LIB}")
  message(FATAL_ERROR "libcef.so not found at ${CEF_LIB}")
endif()

set(SPIDER_SOURCES
  src/main.c
  src/cef_util.c
  src/ui.c
  src/keys.c
  src/tabs.c
  src/handlers.c
  src/actions.c
  src/state.c
  src/adblock.c
  src/bind.c
  src/commands.c
  src/settings.c
  src/messages.c
  src/lua.c
  src/hints.c
  src/caret.c
  src/marks.c
  src/ime.c
  src/spawn.c
  src/ipc.c
  src/gpu.c
  src/json.c
  src/lua_ext.c
  src/rules.c
  src/statusbar.c
  src/suggest.c
  src/favicon.c
)

add_executable(spider ${SPIDER_SOURCES})

target_include_directories(spider PRIVATE
  src
  "${CEF_ROOT}"
)
# EGL/GLES headers only; the libraries are resolved at runtime (gpu.c).
target_include_directories(spider SYSTEM PRIVATE ${EGL_INCLUDE_DIRS} ${GLES_INCLUDE_DIRS})

target_link_libraries(spider PRIVATE
  "${CEF_LIB}"
  PkgConfig::SDL2
  PkgConfig::SDL2_TTF
  PkgConfig::GLIB
  PkgConfig::GIO
  PkgConfig::X11
  PkgConfig::PNG
  PkgConfig::LIBSECRET
  PkgConfig::LUA
  ${CMAKE_DL_LIBS}
  m
)

# libcef.so and friends live next to the binary, both in build/ and installed.
set_target_properties(spider PROPERTIES
  BUILD_RPATH "\$ORIGIN"
  INSTALL_RPATH "\$ORIGIN"
  SKIP_BUILD_RPATH OFF)

set(SPIDER_RUNTIME_FILES
  chrome-sandbox
  libcef.so
  libEGL.so
  libGLESv2.so
  libvk_swiftshader.so
  libvulkan.so.1
  icudtl.dat
  snapshot_blob.bin
  v8_context_snapshot.bin
  vk_swiftshader_icd.json
  chrome_100_percent.pak
  chrome_200_percent.pak
  resources.pak
)

add_custom_command(TARGET spider POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:spider>/locales"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_SOURCE_DIR}/logo.png"
    "$<TARGET_FILE_DIR:spider>/logo.png"
  COMMENT "Staging CEF runtime next to spider"
)

foreach(runtime_file IN LISTS SPIDER_RUNTIME_FILES)
  if(EXISTS "${CEF_ROOT}/Release/${runtime_file}")
    add_custom_command(TARGET spider POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CEF_ROOT}/Release/${runtime_file}"
        "$<TARGET_FILE_DIR:spider>/${runtime_file}"
    )
  endif()
endforeach()

file(GLOB CEF_LOCALE_PAKS "${CEF_ROOT}/Release/locales/*.pak")
foreach(locale_pak IN LISTS CEF_LOCALE_PAKS)
  add_custom_command(TARGET spider POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${locale_pak}"
      "$<TARGET_FILE_DIR:spider>/locales/"
  )
endforeach()

if(EXISTS "${CEF_ROOT}/Resources")
  file(GLOB CEF_RESOURCE_FILES "${CEF_ROOT}/Resources/*")
  foreach(resource_file IN LISTS CEF_RESOURCE_FILES)
    if(NOT IS_DIRECTORY "${resource_file}")
      add_custom_command(TARGET spider POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${resource_file}"
          "$<TARGET_FILE_DIR:spider>/"
      )
    endif()
  endforeach()
  if(EXISTS "${CEF_ROOT}/Resources/locales")
    file(GLOB CEF_RESOURCE_LOCALES "${CEF_ROOT}/Resources/locales/*.pak")
    foreach(locale_pak IN LISTS CEF_RESOURCE_LOCALES)
      add_custom_command(TARGET spider POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${locale_pak}"
          "$<TARGET_FILE_DIR:spider>/locales/"
        )
    endforeach()
  endif()
endif()

# ---- install ----
# Layout: everything spider needs lives in one directory (default /opt/spider):
# the binary with the CEF runtime beside it, found via $ORIGIN and
# /proc/self/exe. Outside it only a launcher symlink (default /usr/bin/spider),
# the desktop entry and the icon (default under /usr/share). DESTDIR is honoured.
if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
  set(CMAKE_INSTALL_PREFIX "/opt/spider" CACHE PATH "Directory spider and CEF are installed into" FORCE)
endif()
set(SPIDER_LAUNCHER_DIR "/usr/bin" CACHE PATH "Where the spider launcher symlink goes")
set(SPIDER_SHARE_DIR "/usr/share" CACHE PATH "Where the desktop entry and icon go")

install(TARGETS spider RUNTIME DESTINATION ".")
install(FILES logo.png DESTINATION ".")
foreach(runtime_file IN LISTS SPIDER_RUNTIME_FILES)
  if(runtime_file STREQUAL "chrome-sandbox")
    continue()
  endif()
  if(EXISTS "${CEF_ROOT}/Release/${runtime_file}")
    install(FILES "${CEF_ROOT}/Release/${runtime_file}" DESTINATION ".")
  elseif(EXISTS "${CEF_ROOT}/Resources/${runtime_file}")
    install(FILES "${CEF_ROOT}/Resources/${runtime_file}" DESTINATION ".")
  endif()
endforeach()
if(EXISTS "${CEF_ROOT}/Release/chrome-sandbox")
  # setuid root takes effect when installing as root (sudo make install).
  install(FILES "${CEF_ROOT}/Release/chrome-sandbox" DESTINATION "."
    PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE
                WORLD_READ WORLD_EXECUTE SETUID)
endif()
install(FILES ${CEF_LOCALE_PAKS} DESTINATION "locales")
if(EXISTS "${CEF_ROOT}/Resources")
  install(DIRECTORY "${CEF_ROOT}/Resources/" DESTINATION ".")
endif()
# CEF's license and Chromium's third-party notices must ship with the binaries.
foreach(notice LICENSE.txt CREDITS.html)
  if(EXISTS "${CEF_ROOT}/${notice}")
    install(FILES "${CEF_ROOT}/${notice}" DESTINATION "licenses" RENAME "CEF-${notice}")
  endif()
endforeach()
if(EXISTS "${CMAKE_SOURCE_DIR}/LICENSE")
  install(FILES "${CMAKE_SOURCE_DIR}/LICENSE" DESTINATION "licenses")
endif()
install(CODE "
  file(MAKE_DIRECTORY \"\$ENV{DESTDIR}${SPIDER_LAUNCHER_DIR}\")
  file(CREATE_LINK \"\${CMAKE_INSTALL_PREFIX}/spider\"
       \"\$ENV{DESTDIR}${SPIDER_LAUNCHER_DIR}/spider\" SYMBOLIC)
  message(STATUS \"Installing: \$ENV{DESTDIR}${SPIDER_LAUNCHER_DIR}/spider -> \${CMAKE_INSTALL_PREFIX}/spider\")
")
install(FILES data/spider.desktop DESTINATION "${SPIDER_SHARE_DIR}/applications")
install(FILES logo.png DESTINATION "${SPIDER_SHARE_DIR}/icons/hicolor/256x256/apps"
  RENAME spider.png)

enable_testing()
add_executable(spider-test
  tests/test_spider.c
  src/cef_util.c
  src/ui.c
  src/keys.c
  src/tabs.c
  src/handlers.c
  src/actions.c
  src/state.c
  src/adblock.c
  src/bind.c
  src/commands.c
  src/settings.c
  src/messages.c
  src/lua.c
  src/hints.c
  src/caret.c
  src/marks.c
  src/ime.c
  src/spawn.c
  src/ipc.c
  src/gpu.c
  src/json.c
  src/lua_ext.c
  src/rules.c
  src/statusbar.c
  src/suggest.c
  src/favicon.c
)
target_include_directories(spider-test PRIVATE src "${CEF_ROOT}")
target_include_directories(spider-test SYSTEM PRIVATE ${EGL_INCLUDE_DIRS} ${GLES_INCLUDE_DIRS})
target_compile_definitions(spider-test PRIVATE SPIDER_TEST)
target_link_libraries(spider-test PRIVATE
  "${CEF_LIB}"
  PkgConfig::SDL2
  PkgConfig::SDL2_TTF
  PkgConfig::GLIB
  PkgConfig::GIO
  PkgConfig::X11
  PkgConfig::PNG
  PkgConfig::LIBSECRET
  PkgConfig::LUA
  ${CMAKE_DL_LIBS}
  m
)
target_link_options(spider-test PRIVATE "LINKER:-rpath,\$ORIGIN")
add_test(NAME spider-test COMMAND spider-test)
set_tests_properties(spider-test PROPERTIES
  ENVIRONMENT "LD_LIBRARY_PATH=${CEF_ROOT}/Release:$ENV{LD_LIBRARY_PATH}")
