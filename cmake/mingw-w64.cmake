# Cross-compile spider for 64-bit Windows with Fedora's MinGW-w64 toolchain:
#
#   sudo dnf install mingw64-gcc mingw64-sdl2-compat mingw64-SDL2_ttf mingw64-glib2 mingw64-libpng
#   cmake -S . -B build-win -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake
#   cmake --build build-win
#
# Other distributions name the sysroot differently; pass -DSPIDER_MINGW_SYSROOT=...

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(SPIDER_MINGW_TRIPLE x86_64-w64-mingw32)

set(CMAKE_C_COMPILER ${SPIDER_MINGW_TRIPLE}-gcc)
set(CMAKE_CXX_COMPILER ${SPIDER_MINGW_TRIPLE}-g++)
set(CMAKE_RC_COMPILER ${SPIDER_MINGW_TRIPLE}-windres)
set(CMAKE_OBJDUMP ${SPIDER_MINGW_TRIPLE}-objdump CACHE FILEPATH "")

if(NOT SPIDER_MINGW_SYSROOT)
  set(SPIDER_MINGW_SYSROOT /usr/${SPIDER_MINGW_TRIPLE}/sys-root/mingw)
endif()
set(CMAKE_FIND_ROOT_PATH ${SPIDER_MINGW_SYSROOT})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

set(PKG_CONFIG_EXECUTABLE ${SPIDER_MINGW_TRIPLE}-pkg-config CACHE FILEPATH "")
set(SPIDER_MINGW_BIN_DIRS "${SPIDER_MINGW_SYSROOT}/bin" CACHE STRING
  "Where the MinGW DLLs that spider.dll needs are copied from")
