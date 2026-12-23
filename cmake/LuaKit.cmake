# LuaKit (https://sourceror.xyz/avitld/LuaKit): spider's Lua runtime, plugin loader and
# theme engine. The pinned release is downloaded once into third_party/ (like CEF),
# checked against its SHA-256, and compiled into spider as a static library.
#
# Lua comes with it: on Linux LuaKit uses the system Lua (pkg-config lua >= 5.4), on
# Windows it downloads Lua 5.5 and compiles it in. spider links Lua only through the
# LuaKit::LuaKit target, so there is exactly one copy of Lua in the program.
#
# To build against a local LuaKit checkout instead (when working on LuaKit itself):
#   cmake -B build -DFETCHCONTENT_SOURCE_DIR_LUAKIT=/path/to/LuaKit

set(LUAKIT_RELEASE "1.0.1")
set(LUAKIT_RELEASE_SHA256 "b8a99100feff5f4418ece30b033f00d83af10b0f171de2e522f775292f5ad465")

include(FetchContent)
if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)
endif()

FetchContent_Declare(luakit
  URL "https://sourceror.xyz/avitld/LuaKit/archive/${LUAKIT_RELEASE}.tar.gz"
  URL_HASH SHA256=${LUAKIT_RELEASE_SHA256}
  DOWNLOAD_NAME "luakit-${LUAKIT_RELEASE}.tar.gz"
  DOWNLOAD_DIR "${CMAKE_SOURCE_DIR}/third_party"
  SOURCE_DIR "${CMAKE_SOURCE_DIR}/third_party/luakit-${LUAKIT_RELEASE}"
  BINARY_DIR "${CMAKE_BINARY_DIR}/luakit")

set(LUAKIT_INSTALL OFF CACHE BOOL "" FORCE)
if(WIN32)
  set(LUAKIT_LUA_FETCH ON CACHE BOOL "" FORCE)
else()
  set(LUAKIT_LUA_FETCH OFF CACHE BOOL "" FORCE)
endif()
set(LUAKIT_SHARED OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(luakit)

if(NOT TARGET LuaKit::LuaKit)
  message(FATAL_ERROR "LuaKit did not provide the LuaKit::LuaKit target")
endif()
