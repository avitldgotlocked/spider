# Binary packages with CPack, from the same install rules as `make install`:
#
#   cpack -G DEB    (build on Debian/Ubuntu: dependencies come from dpkg-shlibdeps)
#   cpack -G RPM    (build on Fedora: dependencies come from rpmbuild's autoreq)
#   cpack -G NSIS   (Windows build, cross-compiled with MinGW: the setup .exe)
#
# DEB and RPM install into /opt/spider with the launcher in /usr/bin, exactly like
# `sudo make install`; the Windows installer puts everything in Program Files\spider.
# packaging/build-packages.sh builds all of them into dist/VERSION/.
# The version comes from project() in CMakeLists.txt; pass
# -DSPIDER_PACKAGE_VERSION=X.Y.Z to override it for one build.

if(SPIDER_PACKAGE_VERSION)
  set(SPIDER_VERSION "${SPIDER_PACKAGE_VERSION}")
else()
  set(SPIDER_VERSION "${PROJECT_VERSION}")
endif()

set(CPACK_PACKAGE_NAME "spider")
set(CPACK_PACKAGE_VERSION "${SPIDER_VERSION}")
set(CPACK_PACKAGE_VENDOR "spider")
set(CPACK_PACKAGE_CONTACT "spider <https://github.com/avitldgotlocked/spider>")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Keyboard-driven web browser")
set(CPACK_PACKAGE_DESCRIPTION
  "spider is a keyboard-driven web browser built on Chromium (CEF). Follow links with hints, \
switch tabs and search without touching the mouse, and configure, theme and extend it with Lua.")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://spider.avitld.xyz")
set(CPACK_STRIP_FILES OFF)

if(WIN32)
  set(CPACK_GENERATOR NSIS)
  set(CPACK_PACKAGE_FILE_NAME "spider-${SPIDER_VERSION}-win64-setup")
  set(CPACK_PACKAGE_INSTALL_DIRECTORY "spider")
  set(CPACK_PACKAGE_INSTALL_REGISTRY_KEY "spider")
  set(CPACK_NSIS_PACKAGE_NAME "spider")
  set(CPACK_NSIS_DISPLAY_NAME "spider")
  set(CPACK_NSIS_INSTALL_ROOT "$PROGRAMFILES64")
  set(CPACK_NSIS_MUI_ICON "${CMAKE_SOURCE_DIR}/data/spider.ico")
  set(CPACK_NSIS_MUI_UNIICON "${CMAKE_SOURCE_DIR}/data/spider.ico")
  set(CPACK_NSIS_INSTALLED_ICON_NAME "spider.ico")
  set(CPACK_NSIS_URL_INFO_ABOUT "https://spider.avitld.xyz")
  set(CPACK_NSIS_HELP_LINK "https://spider.avitld.xyz")
  set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON)
  set(CPACK_NSIS_MANIFEST_DPI_AWARE ON)
  # A 64 MB LZMA dictionary (NSIS defaults to 8 MB) compresses libcef.dll noticeably better.
  set(CPACK_NSIS_COMPRESSOR "/SOLID lzma\n  SetCompressorDictSize 64")
  set(CPACK_NSIS_UNINSTALL_NAME "Uninstall")
  if(EXISTS "${CMAKE_SOURCE_DIR}/LICENSE")
    set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_SOURCE_DIR}/LICENSE")
  else()
    set(CPACK_NSIS_IGNORE_LICENSE_PAGE ON)
  endif()

  # These are NSIS commands. CPack writes them into CPackConfig.cmake and reads them
  # back, so backslashes and quotes are escaped twice (\\\\ for \, \\\" for ").
  set(CPACK_NSIS_CREATE_ICONS_EXTRA
    "CreateShortCut '$SMPROGRAMS\\\\$STARTMENU_FOLDER\\\\spider.lnk' '$INSTDIR\\\\spider.exe' '' '$INSTDIR\\\\spider.ico'")
  set(CPACK_NSIS_DELETE_ICONS_EXTRA
    "Delete '$SMPROGRAMS\\\\$START_MENU\\\\spider.lnk'")

  # Register spider as a browser, so it is offered in Settings > Apps > Default apps
  # for web links and .html files (the Windows counterpart of spider.desktop).
  set(spider_client "Software\\\\Clients\\\\StartMenuInternet\\\\spider")
  set(spider_caps "${spider_client}\\\\Capabilities")
  set(CPACK_NSIS_EXTRA_INSTALL_COMMANDS "
    SetRegView 64
    WriteRegStr HKLM '${spider_client}' '' 'spider'
    WriteRegStr HKLM '${spider_client}\\\\DefaultIcon' '' '$INSTDIR\\\\spider.ico,0'
    WriteRegStr HKLM '${spider_client}\\\\shell\\\\open\\\\command' '' '\\\"$INSTDIR\\\\spider.exe\\\"'
    WriteRegStr HKLM '${spider_caps}' 'ApplicationName' 'spider'
    WriteRegStr HKLM '${spider_caps}' 'ApplicationDescription' 'Keyboard-driven web browser'
    WriteRegStr HKLM '${spider_caps}' 'ApplicationIcon' '$INSTDIR\\\\spider.ico,0'
    WriteRegStr HKLM '${spider_caps}\\\\URLAssociations' 'http' 'spiderURL'
    WriteRegStr HKLM '${spider_caps}\\\\URLAssociations' 'https' 'spiderURL'
    WriteRegStr HKLM '${spider_caps}\\\\FileAssociations' '.html' 'spiderHTML'
    WriteRegStr HKLM '${spider_caps}\\\\FileAssociations' '.htm' 'spiderHTML'
    WriteRegStr HKLM 'Software\\\\RegisteredApplications' 'spider' '${spider_caps}'
    WriteRegStr HKLM 'Software\\\\Classes\\\\spiderURL' '' 'spider URL'
    WriteRegStr HKLM 'Software\\\\Classes\\\\spiderURL\\\\DefaultIcon' '' '$INSTDIR\\\\spider.ico,0'
    WriteRegStr HKLM 'Software\\\\Classes\\\\spiderURL\\\\shell\\\\open\\\\command' '' '\\\"$INSTDIR\\\\spider.exe\\\" \\\"%1\\\"'
    WriteRegStr HKLM 'Software\\\\Classes\\\\spiderHTML' '' 'spider HTML document'
    WriteRegStr HKLM 'Software\\\\Classes\\\\spiderHTML\\\\DefaultIcon' '' '$INSTDIR\\\\spider.ico,0'
    WriteRegStr HKLM 'Software\\\\Classes\\\\spiderHTML\\\\shell\\\\open\\\\command' '' '\\\"$INSTDIR\\\\spider.exe\\\" \\\"%1\\\"'
    System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
    SetRegView lastused
  ")
  set(CPACK_NSIS_EXTRA_UNINSTALL_COMMANDS "
    SetRegView 64
    DeleteRegKey HKLM '${spider_client}'
    DeleteRegValue HKLM 'Software\\\\RegisteredApplications' 'spider'
    DeleteRegKey HKLM 'Software\\\\Classes\\\\spiderURL'
    DeleteRegKey HKLM 'Software\\\\Classes\\\\spiderHTML'
    System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
    SetRegView lastused
  ")

  include(CPack)
  return()
endif()

set(CPACK_PACKAGING_INSTALL_PREFIX "${CMAKE_INSTALL_PREFIX}")
set(CPACK_PACKAGE_FILE_NAME "spider-${SPIDER_VERSION}")

set(CPACK_DEBIAN_PACKAGE_SECTION "web")
set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
# xz instead of CPack's default gzip: about 25% smaller packages.
set(CPACK_DEBIAN_COMPRESSION_TYPE "xz")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS_PRIVATE_DIRS "${CMAKE_INSTALL_PREFIX}")
set(CPACK_DEBIAN_PACKAGE_DEPENDS "fonts-dejavu-core")
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "xdg-utils")
set(CPACK_DEBIAN_PACKAGE_CONTROL_STRICT_PERMISSION ON)

set(SPIDER_LICENSE "BSD-2-Clause")
set(CPACK_RPM_PACKAGE_LICENSE "${SPIDER_LICENSE}")
set(CPACK_RPM_PACKAGE_GROUP "Applications/Internet")
set(CPACK_RPM_PACKAGE_URL "https://spider.avitld.xyz")
set(CPACK_RPM_FILE_NAME RPM-DEFAULT)
set(CPACK_RPM_COMPRESSION_TYPE "xz")
set(CPACK_RPM_PACKAGE_AUTOREQ ON)
set(CPACK_RPM_PACKAGE_REQUIRES "dejavu-sans-mono-fonts")
set(CPACK_RPM_PACKAGE_SUGGESTS "xdg-utils")
set(CPACK_RPM_PACKAGE_AUTOPROV ON)
set(CPACK_RPM_PACKAGE_RELOCATABLE OFF)
set(CPACK_RPM_SPEC_MORE_DEFINE "%global __requires_exclude ^(libcef|libEGL|libGLESv2|libvk_swiftshader|libvulkan)\\\\.so.*$\n%global __provides_exclude_from ^${CMAKE_INSTALL_PREFIX}/.*$")
set(CPACK_RPM_USER_FILELIST "%attr(4755, root, root) ${CMAKE_INSTALL_PREFIX}/chrome-sandbox")
set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION
  /opt
  /usr/share/applications
  /usr/share/icons
  /usr/share/icons/hicolor
  /usr/share/icons/hicolor/256x256
  /usr/share/icons/hicolor/256x256/apps)

include(CPack)
