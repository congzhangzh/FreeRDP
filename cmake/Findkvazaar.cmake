# - Find Kvazaar, the HEVC encoder (BSD-3-Clause), for WITH_KVAZAAR
# Once done this will define
#
#  KVAZAAR_ROOT - A list of search hints
#
#  KVAZAAR_FOUND - Kvazaar was found
#  KVAZAAR_INCLUDE_DIRS - its include directory
#  KVAZAAR_LINK_LIBRARIES - the library, a full path
#  KVAZAAR_STATIC_LIBRARIES - what a static libkvazaar needs at the link, itself included ("kvazaar")
#
# pkg-config where there is one (its Libs.private for the static libraries); else find_path and
# find_library, as for dav1d, aom and avm: a Windows cross build has no pkg-config. Kvazaar's own
# CMake links its users with its threads (pthreads, also on MinGW) and, on Unix, libm.

find_package(PkgConfig QUIET)
if(PKG_CONFIG_FOUND)
  pkg_check_modules(KVAZAAR QUIET kvazaar)
endif()

if(NOT KVAZAAR_FOUND)
  find_path(KVAZAAR_INCLUDE_DIR NAMES kvazaar.h PATH_SUFFIXES include HINTS ${KVAZAAR_ROOT})
  find_library(KVAZAAR_LIBRARY NAMES kvazaar PATH_SUFFIXES lib HINTS ${KVAZAAR_ROOT})

  include(FindPackageHandleStandardArgs)
  find_package_handle_standard_args(kvazaar DEFAULT_MSG KVAZAAR_LIBRARY KVAZAAR_INCLUDE_DIR)

  if(KVAZAAR_INCLUDE_DIR AND KVAZAAR_LIBRARY)
    set(KVAZAAR_FOUND TRUE)
    set(KVAZAAR_INCLUDE_DIRS ${KVAZAAR_INCLUDE_DIR})
    set(KVAZAAR_LINK_LIBRARIES ${KVAZAAR_LIBRARY})
    # the threads as FreeRDP links them elsewhere (a flag, not an imported target in its exports)
    find_package(Threads REQUIRED)
    set(KVAZAAR_STATIC_LIBRARIES kvazaar ${CMAKE_THREAD_LIBS_INIT})
    if(UNIX)
      list(APPEND KVAZAAR_STATIC_LIBRARIES m)
    endif()
  endif()
endif()

# kvazaar.h marks its functions __declspec(dllimport) on Windows unless KVZ_STATIC_LIB is defined: with a
# static library the link then wants __imp_kvz_api_get, which no static library has. KVAZAAR_STATIC_LIB
# says so: MinGW's .a, or -DKVAZAAR_STATIC=ON (an MSVC .lib may be either kind)
set(KVAZAAR_STATIC_LIB OFF)
if(KVAZAAR_FOUND AND WIN32)
  list(GET KVAZAAR_LINK_LIBRARIES 0 _kvazaar_lib)
  if(KVAZAAR_STATIC OR _kvazaar_lib MATCHES "\\.a$")
    set(KVAZAAR_STATIC_LIB ON)
  endif()
endif()

if(kvazaar_FIND_REQUIRED AND NOT KVAZAAR_FOUND)
  message(FATAL_ERROR "WITH_KVAZAAR: Kvazaar not found (pkg-config kvazaar, or KVAZAAR_ROOT)")
endif()

mark_as_advanced(KVAZAAR_INCLUDE_DIR KVAZAAR_LIBRARY)
