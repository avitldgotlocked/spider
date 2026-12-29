cmake_minimum_required(VERSION 3.16)
project(spider VERSION 1.0.3 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# spider builds for Linux (natively) and for 64-bit Windows (cross-compiled with
# MinGW-w64 on Linux: cmake -B build-win -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake).
# Everything platform-specific below is chosen by WIN32.
if(WIN32)
  set(SPIDER_CEF_PLATFORM_DEFAULT "windows64")
else()
  set(SPIDER_CEF_PLATFORM_DEFAULT "linux64")
endif()
set(CEF_PLATFORM "${SPIDER_CEF_PLATFORM_DEFAULT}" CACHE STRING "CEF platform directory name")
set(CEF_DISTRIBUTION_TYPE "minimal" CACHE STRING
  "CEF distribution: minimal (Release only, smaller download) or empty for standard")
option(SPIDER_STRIP_CEF "Strip libcef.so's debug symbols (about 1 GB) after download (Linux)" ON)

# Which CEF build spider uses:
#   magnetite  Magnetite's build of CEF (https://github.com/magnetite-browser/magnetite-cef):
#              official CEF plus the H.264, AAC and HEVC decoders that official builds leave
#              out. Each archive's SHA-256 is pinned here.
#   official   the official CEF build from Spotify's CDN (no H.264/AAC/HEVC), checked
#              against the .sha1 published next to it.
# Switching is a reconfigure (cmake -B build -DSPIDER_CEF=official); both builds unpack
# into their own folder under third_party/.
set(SPIDER_CEF "magnetite" CACHE STRING "CEF build: magnetite (with H.264/AAC/HEVC) or official")
set_property(CACHE SPIDER_CEF PROPERTY STRINGS magnetite official)
if(SPIDER_CEF STREQUAL "magnetite")
  set(CEF_VERSION "160.1.0+g2ac1e63+chromium-160.0.8195.82")
  set(CEF_DOWNLOAD_BASE "https://github.com/magnetite-browser/magnetite-cef/releases/download/160.1.0-5")
  set(CEF_SHA256_linux64 "ec1e82539fb383c1a269eb270328aaea6b9f1ca79b286c0b18b1b553677a7897")
  set(CEF_SHA256_linuxarm64 "99218255985e1fdb72981f6eb01a9a3a201ee05b65fba7399dcd1340769a4689")
  set(CEF_SHA256_windows64 "54db35b7f2a7e3d4d8b81305586fe2abe86f5200e9e903e8872afe72d2bce222")
  set(CEF_SHA256 "${CEF_SHA256_${CEF_PLATFORM}}")
  if(NOT CEF_SHA256)
    message(FATAL_ERROR "No pinned SHA-256 for Magnetite CEF on ${CEF_PLATFORM}")
  endif()
elseif(SPIDER_CEF STREQUAL "official")
  set(CEF_VERSION "158.0.7+g8900448+chromium-158.0.8127.108")
  set(CEF_DOWNLOAD_BASE "https://cef-builds.spotifycdn.com")
  set(CEF_SHA256 "")
else()
  message(FATAL_ERROR "SPIDER_CEF must be magnetite or official, not ${SPIDER_CEF}")
endif()

include(cmake/DownloadCEF.cmake)
DownloadCEF("${CEF_VERSION}" "${CEF_PLATFORM}" "${CEF_DISTRIBUTION_TYPE}"
  "${CMAKE_SOURCE_DIR}/third_party" ${SPIDER_STRIP_CEF} "${CEF_DOWNLOAD_BASE}" "${CEF_SHA256}")

find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
pkg_check_modules(SDL2_TTF REQUIRED IMPORTED_TARGET SDL2_ttf)
pkg_check_modules(GLIB REQUIRED IMPORTED_TARGET glib-2.0)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)
pkg_check_modules(PNG REQUIRED IMPORTED_TARGET libpng)
if(NOT WIN32)
  pkg_check_modules(X11 REQUIRED IMPORTED_TARGET x11)
  pkg_check_modules(LIBSECRET REQUIRED IMPORTED_TARGET libsecret-1)
  pkg_check_modules(EGL REQUIRED IMPORTED_TARGET egl)
  pkg_check_modules(GLES REQUIRED IMPORTED_TARGET glesv2)
endif()

include(cmake/LuaKit.cmake)

if(WIN32)
  set(CEF_LIB "${CEF_ROOT}/Release/libcef.dll")
else()
  set(CEF_LIB "${CEF_ROOT}/Release/libcef.so")
endif()
if(NOT EXISTS "${CEF_LIB}")
  message(FATAL_ERROR "libcef not found at ${CEF_LIB}")
endif()

set(SPIDER_SOURCES
  src/main.c
  src/cef_util.c
  src/ui.c
  src/keys.c
  src/tabs.c
  src/handlers.c
  src/actions.c
  src/bookmarks.c
  src/downloads.c
  src/logins.c
  src/import.c
  src/update.c
  src/redirect.c
  src/pagestate.c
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
  src/menu.c
  src/startpage.c
  src/themes.c
  src/plugins.c
  src/settings_page.c
  src/errorpage.c
)

if(WIN32)
  # On Windows spider is spider.dll, started by CEF's prebuilt bootstrap.exe copied as
  # spider.exe: the launcher sets up Chromium's sandbox and calls RunWinMain (main.c).
  add_library(spider SHARED ${SPIDER_SOURCES})
  set_target_properties(spider PROPERTIES PREFIX "" OUTPUT_NAME "spider")
  file(STRINGS "${CEF_ROOT}/include/cef_api_versions.h" SPIDER_CEF_API_LINE
    REGEX "^#define CEF_API_VERSION_LAST CEF_API_VERSION_[0-9]+")
  string(REGEX MATCH "[0-9]+$" SPIDER_CEF_API_VERSION "${SPIDER_CEF_API_LINE}")
  if(NOT SPIDER_CEF_API_VERSION)
    message(FATAL_ERROR "could not read CEF_API_VERSION_LAST from ${CEF_ROOT}")
  endif()
  target_compile_definitions(spider PRIVATE
    CEF_API_VERSION=${SPIDER_CEF_API_VERSION}
    SDL_MAIN_HANDLED
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
    __USE_MINGW_ANSI_STDIO=1)
  target_link_options(spider PRIVATE -static-libgcc)
else()
  add_executable(spider ${SPIDER_SOURCES})
endif()
target_compile_definitions(spider PRIVATE SPIDER_VERSION_STRING="${PROJECT_VERSION}")
target_compile_definitions(spider PRIVATE SPIDER_DONATE_URL="https://ko-fi.com/avitldvd")
target_compile_options(spider PRIVATE -Wall -Wextra -Wno-missing-field-initializers -Wno-format-truncation)

target_include_directories(spider PRIVATE
  src
  "${CEF_ROOT}"
)

target_link_libraries(spider PRIVATE
  "${CEF_LIB}"
  PkgConfig::SDL2
  PkgConfig::SDL2_TTF
  PkgConfig::GLIB
  PkgConfig::GIO
  PkgConfig::PNG
  LuaKit::LuaKit
)

if(WIN32)
  target_link_libraries(spider PRIVATE shell32 ole32 advapi32 user32 winmm dwmapi dxguid)
else()
  # EGL/GLES headers only; the libraries are resolved at runtime (gpu.c).
  target_include_directories(spider SYSTEM PRIVATE ${EGL_INCLUDE_DIRS} ${GLES_INCLUDE_DIRS})
  target_link_libraries(spider PRIVATE
    PkgConfig::X11
    PkgConfig::LIBSECRET
    ${CMAKE_DL_LIBS}
    m
  )
  # libcef.so and friends live next to the binary, both in build/ and installed.
  set_target_properties(spider PROPERTIES
    BUILD_RPATH "\$ORIGIN"
    INSTALL_RPATH "\$ORIGIN"
    SKIP_BUILD_RPATH OFF)
endif()

# Magnetite's CEF build adds Chromium patches under the EUPL-1.2: ship its licence, the
# list of patches in this build and where their source is.
function(spider_install_magnetite_notices)
  if(NOT SPIDER_CEF STREQUAL "magnetite")
    return()
  endif()
  install(FILES "${CMAKE_SOURCE_DIR}/data/Magnetite-LICENSE.txt" DESTINATION "licenses")
  if(EXISTS "${CEF_ROOT}/Release/magnetite-patches.txt")
    install(FILES "${CEF_ROOT}/Release/magnetite-patches.txt" DESTINATION "licenses"
            RENAME "Magnetite-patches.txt")
  endif()
  file(WRITE "${CMAKE_BINARY_DIR}/Magnetite-NOTICE.txt"
    "spider uses Magnetite's build of CEF ${CEF_VERSION}: official CEF with the H.264,\n"
    "AAC and HEVC decoders enabled and the Chromium patches listed in Magnetite-patches.txt.\n"
    "CEF is under the BSD licence (CEF-LICENSE.txt), Chromium and the code it includes\n"
    "under the licences in CEF-CREDITS.html, and Magnetite's changes under the EUPL-1.2\n"
    "(Magnetite-LICENSE.txt). Source: https://github.com/magnetite-browser/magnetite-cef\n")
  install(FILES "${CMAKE_BINARY_DIR}/Magnetite-NOTICE.txt" DESTINATION "licenses")
endfunction()

if(WIN32)
  set(SPIDER_RUNTIME_FILES
    libcef.dll
    chrome_elf.dll
    d3dcompiler_47.dll
    dxcompiler.dll
    vk_swiftshader.dll
    vk_swiftshader_icd.json
    vulkan-1.dll
    libEGL.dll
    libGLESv2.dll
    icudtl.dat
    snapshot_blob.bin
    v8_context_snapshot.bin
    chrome_100_percent.pak
    chrome_200_percent.pak
    resources.pak
  )
else()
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
endif()

if(WIN32)
  add_custom_target(spider_runtime ALL
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${CEF_ROOT}/Release/bootstrap.exe"
      "$<TARGET_FILE_DIR:spider>/spider.exe"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${CMAKE_SOURCE_DIR}/data/spider.ico"
      "$<TARGET_FILE_DIR:spider>/spider.ico"
    COMMAND ${CMAKE_COMMAND}
      -DSPIDER_DLL=$<TARGET_FILE:spider>
      -DSPIDER_OBJDUMP=${CMAKE_OBJDUMP}
      -DSPIDER_SEARCH_DIRS=${SPIDER_MINGW_BIN_DIRS}
      -P "${CMAKE_SOURCE_DIR}/cmake/CopyMingwDlls.cmake"
    DEPENDS spider
    COMMENT "Staging the CEF launcher and MinGW DLLs next to spider.dll"
  )
  # A fallback chrome font for Windows installs without Consolas.
  find_file(SPIDER_BUNDLED_FONT DejaVuSansMono.ttf
    PATHS /usr/share/fonts/dejavu-sans-mono-fonts /usr/share/fonts/truetype/dejavu
          /usr/share/fonts/dejavu NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
  if(SPIDER_BUNDLED_FONT)
    add_custom_command(TARGET spider POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:spider>/fonts"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "${SPIDER_BUNDLED_FONT}"
        "$<TARGET_FILE_DIR:spider>/fonts/DejaVuSansMono.ttf")
  else()
    message(WARNING "DejaVuSansMono.ttf not found on the build machine; the Windows build "
                    "will rely on the system's Consolas font")
  endif()
endif()

add_custom_command(TARGET spider POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:spider>/locales"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_SOURCE_DIR}/logo.png"
    "$<TARGET_FILE_DIR:spider>/logo.png"
  COMMENT "Staging CEF runtime next to spider"
)

# Copy the CEF runtime next to the binary. A file the current CEF doesn't ship (the
# Windows builds swap v8_context_snapshot.bin for snapshot_blob.bin between versions) is
# removed, so a leftover from another CEF version can't be loaded by this libcef.
foreach(runtime_file IN LISTS SPIDER_RUNTIME_FILES)
  if(EXISTS "${CEF_ROOT}/Release/${runtime_file}")
    add_custom_command(TARGET spider POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CEF_ROOT}/Release/${runtime_file}"
        "$<TARGET_FILE_DIR:spider>/${runtime_file}"
    )
  elseif(NOT EXISTS "${CEF_ROOT}/Resources/${runtime_file}")
    add_custom_command(TARGET spider POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E rm -f "$<TARGET_FILE_DIR:spider>/${runtime_file}"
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
if(WIN32)
  # Windows layout: everything in one folder (the NSIS installer puts it in
  # Program Files): spider.exe (the CEF launcher), spider.dll, the CEF runtime and
  # the MinGW DLLs that spider.dll needs.
  install(TARGETS spider RUNTIME DESTINATION "." LIBRARY DESTINATION ".")
  install(PROGRAMS "${CEF_ROOT}/Release/bootstrap.exe" DESTINATION "." RENAME spider.exe)
  install(FILES logo.png data/spider.ico DESTINATION ".")
  foreach(runtime_file IN LISTS SPIDER_RUNTIME_FILES)
    if(EXISTS "${CEF_ROOT}/Release/${runtime_file}")
      install(FILES "${CEF_ROOT}/Release/${runtime_file}" DESTINATION ".")
    elseif(EXISTS "${CEF_ROOT}/Resources/${runtime_file}")
      install(FILES "${CEF_ROOT}/Resources/${runtime_file}" DESTINATION ".")
    endif()
  endforeach()
  install(DIRECTORY "${CEF_ROOT}/Resources/locales" DESTINATION ".")
  if(SPIDER_BUNDLED_FONT)
    install(FILES "${SPIDER_BUNDLED_FONT}" DESTINATION "fonts")
    foreach(font_license /usr/share/licenses/dejavu-sans-mono-fonts/LICENSE
                         /usr/share/doc/fonts-dejavu-core/copyright)
      if(EXISTS "${font_license}")
        install(FILES "${font_license}" DESTINATION "licenses" RENAME "DejaVu-LICENSE.txt")
        break()
      endif()
    endforeach()
  endif()
  install(CODE "
    file(STRINGS \"${CMAKE_BINARY_DIR}/mingw-runtime.txt\" spider_runtime)
    foreach(name IN LISTS spider_runtime)
      file(INSTALL \"${CMAKE_BINARY_DIR}/\${name}\" DESTINATION \"\${CMAKE_INSTALL_PREFIX}\")
    endforeach()
    file(STRINGS \"${CMAKE_BINARY_DIR}/mingw-licenses.txt\" spider_licenses)
    foreach(dir IN LISTS spider_licenses)
      if(IS_DIRECTORY \"\${dir}\")
        file(INSTALL \"\${dir}\" DESTINATION \"\${CMAKE_INSTALL_PREFIX}/licenses\")
      endif()
    endforeach()
  ")
  if(EXISTS "${luakit_SOURCE_DIR}/LICENSE")
    install(FILES "${luakit_SOURCE_DIR}/LICENSE" DESTINATION "licenses" RENAME "LuaKit-LICENSE.txt")
  endif()
  file(GLOB SPIDER_LUA_HEADER "${FETCHCONTENT_BASE_DIR}/luakit_lua_source-src/src/lua.h")
  if(SPIDER_LUA_HEADER)
    file(READ "${SPIDER_LUA_HEADER}" spider_lua_h)
    string(FIND "${spider_lua_h}" "* Copyright" spider_lua_lic_start)
    if(spider_lua_lic_start GREATER -1)
      string(SUBSTRING "${spider_lua_h}" ${spider_lua_lic_start} -1 spider_lua_license)
      string(REGEX REPLACE "\\*/.*" "" spider_lua_license "${spider_lua_license}")
      string(REGEX REPLACE "\n\\* ?" "\n" spider_lua_license "${spider_lua_license}")
      string(REGEX REPLACE "^\\* " "" spider_lua_license "${spider_lua_license}")
      file(WRITE "${CMAKE_BINARY_DIR}/Lua-LICENSE.txt" "Lua\n\n${spider_lua_license}")
      install(FILES "${CMAKE_BINARY_DIR}/Lua-LICENSE.txt" DESTINATION "licenses")
    endif()
  endif()
  foreach(notice LICENSE.txt CREDITS.html)
    if(EXISTS "${CEF_ROOT}/${notice}")
      install(FILES "${CEF_ROOT}/${notice}" DESTINATION "licenses" RENAME "CEF-${notice}")
    endif()
  endforeach()
  spider_install_magnetite_notices()
  if(EXISTS "${CMAKE_SOURCE_DIR}/LICENSE")
    install(FILES "${CMAKE_SOURCE_DIR}/LICENSE" DESTINATION "licenses")
  endif()
else()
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
spider_install_magnetite_notices()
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

endif()

include(cmake/Packaging.cmake)

