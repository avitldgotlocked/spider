# Download and extract a CEF binary distribution (type "minimal" or "" for
# standard) from base_url, then optionally strip libcef.so's debug symbols in place.
# With sha256 set, the archive must have that SHA-256; without it, the .sha1 file
# published next to the archive (Spotify's CDN) is fetched and checked instead.
# Sets CEF_ROOT in the parent scope.

function(DownloadCEF version platform type download_dir strip base_url sha256)
  if(type)
    set(CEF_DISTRIBUTION "cef_binary_${version}_${platform}_${type}")
  else()
    set(CEF_DISTRIBUTION "cef_binary_${version}_${platform}")
  endif()
  set(CEF_ROOT "${download_dir}/${CEF_DISTRIBUTION}")
  set(CEF_DOWNLOAD_FILENAME "${CEF_DISTRIBUTION}.tar.bz2")
  set(CEF_DOWNLOAD_PATH "${download_dir}/${CEF_DOWNLOAD_FILENAME}")

  if(NOT IS_DIRECTORY "${CEF_ROOT}")
    file(MAKE_DIRECTORY "${download_dir}")
    string(REPLACE "+" "%2B" CEF_DOWNLOAD_URL "${base_url}/${CEF_DOWNLOAD_FILENAME}")

    if(NOT EXISTS "${CEF_DOWNLOAD_PATH}")
      if(sha256)
        set(expected "SHA256=${sha256}")
      else()
        message(STATUS "Downloading ${CEF_DOWNLOAD_PATH}.sha1")
        file(DOWNLOAD "${CEF_DOWNLOAD_URL}.sha1" "${CEF_DOWNLOAD_PATH}.sha1"
          STATUS sha_status)
        list(GET sha_status 0 sha_code)
        if(NOT sha_code EQUAL 0)
          message(FATAL_ERROR "Failed to download ${CEF_DOWNLOAD_URL}.sha1")
        endif()
        file(READ "${CEF_DOWNLOAD_PATH}.sha1" CEF_SHA1)
        string(STRIP "${CEF_SHA1}" CEF_SHA1)
        set(expected "SHA1=${CEF_SHA1}")
      endif()

      message(STATUS "Downloading ${CEF_DOWNLOAD_URL}")
      file(DOWNLOAD "${CEF_DOWNLOAD_URL}" "${CEF_DOWNLOAD_PATH}"
        EXPECTED_HASH ${expected}
        SHOW_PROGRESS
        STATUS dl_status)
      list(GET dl_status 0 dl_code)
      if(NOT dl_code EQUAL 0)
        message(FATAL_ERROR "Failed to download ${CEF_DOWNLOAD_URL}")
      endif()
    endif()

    message(STATUS "Extracting ${CEF_DOWNLOAD_PATH}")
    execute_process(
      COMMAND ${CMAKE_COMMAND} -E tar xjf "${CEF_DOWNLOAD_PATH}"
      WORKING_DIRECTORY "${download_dir}"
      RESULT_VARIABLE extract_result)
    if(NOT extract_result EQUAL 0)
      message(FATAL_ERROR "Failed to extract ${CEF_DOWNLOAD_PATH}")
    endif()
  endif()

  if(NOT IS_DIRECTORY "${CEF_ROOT}")
    message(FATAL_ERROR "CEF root not found at ${CEF_ROOT}")
  endif()

  # libcef.so ships with ~1 GB of debug info that is never loaded at run time;
  # stripping it once here shrinks build/ copies and installs alike.
  set(stamp "${CEF_ROOT}/Release/.spider-stripped-v2")
  if(strip AND EXISTS "${CEF_ROOT}/Release/libcef.so" AND NOT EXISTS "${stamp}")
    find_program(SPIDER_STRIP_TOOL NAMES strip)
    if(SPIDER_STRIP_TOOL)
      message(STATUS "Stripping debug symbols from libcef.so")
      execute_process(
        COMMAND "${SPIDER_STRIP_TOOL}" --strip-unneeded "${CEF_ROOT}/Release/libcef.so"
        RESULT_VARIABLE strip_result)
      if(strip_result EQUAL 0)
        file(WRITE "${stamp}" "stripped\n")
      else()
        message(WARNING "strip failed; libcef.so keeps its debug symbols")
      endif()
    else()
      message(WARNING "strip not found; libcef.so keeps its debug symbols")
    endif()
  endif()

  set(CEF_ROOT "${CEF_ROOT}" PARENT_SCOPE)
endfunction()
