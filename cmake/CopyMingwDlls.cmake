# Copies the MinGW DLLs that SPIDER_DLL needs (directly or through other DLLs) from
# SPIDER_SEARCH_DIRS next to it, and lists them in mingw-runtime.txt for the install
# step. System DLLs and CEF's own DLLs are not in those directories, so they are
# skipped. Run with cmake -P after each build.

get_filename_component(dest "${SPIDER_DLL}" DIRECTORY)
set(queue "${SPIDER_DLL}")
set(seen "")
set(copied "")

while(queue)
  list(POP_FRONT queue file)
  execute_process(COMMAND "${SPIDER_OBJDUMP}" -p "${file}"
    OUTPUT_VARIABLE dump RESULT_VARIABLE rc)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "objdump failed on ${file}")
  endif()
  string(REGEX MATCHALL "DLL Name: [^\n]+" names "${dump}")
  foreach(entry IN LISTS names)
    string(REGEX REPLACE "DLL Name: " "" name "${entry}")
    string(STRIP "${name}" name)
    string(TOLOWER "${name}" key)
    if(key IN_LIST seen)
      continue()
    endif()
    list(APPEND seen "${key}")
    foreach(dir IN LISTS SPIDER_SEARCH_DIRS)
      if(EXISTS "${dir}/${name}")
        file(COPY "${dir}/${name}" DESTINATION "${dest}")
        list(APPEND queue "${dir}/${name}")
        list(APPEND copied "${name}")
        break()
      endif()
    endforeach()
  endforeach()
endwhile()

# Fedora's SDL2.dll is sdl2-compat, which loads SDL3.dll at run time rather than
# importing it, so objdump can't see that dependency.
if(EXISTS "${dest}/SDL2.dll")
  foreach(dir IN LISTS SPIDER_SEARCH_DIRS)
    if(EXISTS "${dir}/SDL3.dll")
      file(COPY "${dir}/SDL3.dll" DESTINATION "${dest}")
      list(APPEND copied "SDL3.dll")
      break()
    endif()
  endforeach()
endif()

foreach(dir IN LISTS SPIDER_SEARCH_DIRS)
  file(GLOB helpers "${dir}/gspawn-win64-helper*.exe")
  if(helpers)
    file(COPY ${helpers} DESTINATION "${dest}")
    foreach(helper IN LISTS helpers)
      get_filename_component(helper_name "${helper}" NAME)
      list(APPEND copied "${helper_name}")
    endforeach()
  endif()
endforeach()

# The install step reads this list, so exactly these files are shipped.
list(REMOVE_DUPLICATES copied)
string(REPLACE ";" "\n" lines "${copied}")
file(WRITE "${dest}/mingw-runtime.txt" "${lines}\n")

# The license folders of the packages those files come from (Fedora: rpm -qf), so
# the install step can ship their license texts.
set(license_dirs "")
find_program(rpm_tool rpm)
if(rpm_tool)
  foreach(name IN LISTS copied)
    foreach(dir IN LISTS SPIDER_SEARCH_DIRS)
      if(EXISTS "${dir}/${name}")
        execute_process(COMMAND "${rpm_tool}" -qf --qf "%{NAME}" "${dir}/${name}"
          OUTPUT_VARIABLE package RESULT_VARIABLE rc ERROR_QUIET)
        if(rc EQUAL 0 AND IS_DIRECTORY "/usr/share/licenses/${package}")
          list(APPEND license_dirs "/usr/share/licenses/${package}")
        elseif(rc EQUAL 0 AND IS_DIRECTORY "/usr/share/doc/${package}")
          list(APPEND license_dirs "/usr/share/doc/${package}")
        endif()
        break()
      endif()
    endforeach()
  endforeach()
endif()
list(REMOVE_DUPLICATES license_dirs)
string(REPLACE ";" "\n" lines "${license_dirs}")
file(WRITE "${dest}/mingw-licenses.txt" "${lines}\n")
