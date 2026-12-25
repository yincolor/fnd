# Third-party and platform dependencies for fnd.
# Kept separate so the top-level CMakeLists.txt stays focused on build targets.
include(FetchContent)
include(CheckCSourceCompiles)

set(FND_PLATFORM_SOURCES "")
set(FND_URING_SOURCE "")
set(FND_DEP_LINK_TARGETS "")
set(FND_DEP_COMPILE_DEFS "")
set(FND_DEP_COMPILE_OPTIONS "")
set(FND_DEP_INCLUDE_DIRS "")

option(FND_USE_SYSTEM_PCRE2 "Use system PCRE2 instead of FetchContent" OFF)
option(FND_USE_SYSTEM_MIMALLOC "Use system mimalloc instead of FetchContent" OFF)
option(FND_ENABLE_IO_URING "Use io_uring statx batching on Linux" ON)
option(FND_MSVC_STATIC_CRT "Use the static MSVC C runtime" ON)

# ---------------------------------------------------------------------------
# MSVC / Windows toolchain requirements
# ---------------------------------------------------------------------------
if(MSVC)
  if(FND_MSVC_STATIC_CRT)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
        CACHE STRING "" FORCE)
  endif()

  # <stdatomic.h> is mandatory: the traversal engine relies on C11 atomics.
  set(_fnd_atomic_flags "/std:c11")
  set(CMAKE_REQUIRED_FLAGS "${_fnd_atomic_flags}")
  check_c_source_compiles([=[
    #include <stdatomic.h>
    _Atomic int x;
    int main(void) { atomic_store(&x, 1); return atomic_load(&x) - 1; }
  ]=] FND_MSVC_HAS_C11_ATOMICS)
  if(NOT FND_MSVC_HAS_C11_ATOMICS)
    set(_fnd_atomic_flags "/std:c11 /experimental:c11atomics")
    set(CMAKE_REQUIRED_FLAGS "${_fnd_atomic_flags}")
    check_c_source_compiles([=[
      #include <stdatomic.h>
      _Atomic int x;
      int main(void) { atomic_store(&x, 1); return atomic_load(&x) - 1; }
    ]=] FND_MSVC_HAS_C11_ATOMICS_EXPERIMENTAL)
    if(FND_MSVC_HAS_C11_ATOMICS_EXPERIMENTAL)
      set(FND_MSVC_HAS_C11_ATOMICS TRUE)
    endif()
  endif()
  unset(CMAKE_REQUIRED_FLAGS)
  if(NOT FND_MSVC_HAS_C11_ATOMICS)
    message(FATAL_ERROR
      "MSVC must support C11 <stdatomic.h> atomics. "
      "Install Visual Studio 2022 17.5 or newer and enable /std:c11 atomics "
      "support.")
  endif()

  list(APPEND FND_DEP_COMPILE_OPTIONS ${_fnd_atomic_flags} /utf-8 /W3)
  list(APPEND FND_DEP_COMPILE_DEFS
    _CRT_SECURE_NO_WARNINGS
    _CRT_NONSTDC_NO_DEPRECATE
    _WIN32_WINNT=0x0A00
    WIN32_LEAN_AND_MEAN
    NOMINMAX
  )
else()
  list(APPEND FND_DEP_COMPILE_OPTIONS
    -Wall -Wextra -Wno-unused-parameter)
  list(APPEND FND_DEP_COMPILE_DEFS _GNU_SOURCE)
endif()

# ---------------------------------------------------------------------------
# Platform source files
# ---------------------------------------------------------------------------
if(WIN32)
  list(APPEND FND_PLATFORM_SOURCES
    src/plat/thread_win32.c
    src/plat/fs_win32.c
    src/plat/signal_win32.c
    src/plat/process_win32.c
    src/plat/user_win32.c
    src/plat/win32_util.c
  )
else()
  list(APPEND FND_PLATFORM_SOURCES
    src/plat/thread_posix.c
    src/plat/fs_posix.c
    src/plat/signal_posix.c
    src/plat/process_posix.c
    src/plat/user_posix.c
  )
endif()

# ---------------------------------------------------------------------------
# PCRE2 (source build by default)
# ---------------------------------------------------------------------------
if(FND_USE_SYSTEM_PCRE2)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(PCRE2 IMPORTED_TARGET libpcre2-8)
  endif()
  if(TARGET PkgConfig::PCRE2)
    list(APPEND FND_DEP_LINK_TARGETS PkgConfig::PCRE2)
  else()
    find_path(PCRE2_INCLUDE_DIR pcre2.h REQUIRED)
    find_library(PCRE2_LIBRARY NAMES pcre2-8 REQUIRED)
    list(APPEND FND_DEP_INCLUDE_DIRS ${PCRE2_INCLUDE_DIR})
    list(APPEND FND_DEP_LINK_TARGETS ${PCRE2_LIBRARY})
  endif()
else()
  set(PCRE2_BUILD_PCRE2_8 ON CACHE BOOL "" FORCE)
  set(PCRE2_BUILD_PCRE2_16 OFF CACHE BOOL "" FORCE)
  set(PCRE2_BUILD_PCRE2_32 OFF CACHE BOOL "" FORCE)
  set(PCRE2_BUILD_PCRE2GREP OFF CACHE BOOL "" FORCE)
  set(PCRE2_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(PCRE2_SUPPORT_JIT ON CACHE BOOL "" FORCE)
  set(PCRE2_STATIC_RUNTIME ${FND_MSVC_STATIC_CRT} CACHE BOOL "" FORCE)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(
    pcre2
    GIT_REPOSITORY https://github.com/PCRE2Project/pcre2.git
    GIT_TAG pcre2-10.44
    GIT_SHALLOW TRUE
  )
  FetchContent_MakeAvailable(pcre2)
  if(TARGET pcre2-8-static)
    list(APPEND FND_DEP_LINK_TARGETS pcre2-8-static)
  elseif(TARGET pcre2-8)
    list(APPEND FND_DEP_LINK_TARGETS pcre2-8)
  else()
    message(FATAL_ERROR "PCRE2 built but no pcre2-8 target was found")
  endif()
  if(TARGET pcre2-8-static)
    list(APPEND FND_DEP_COMPILE_DEFS PCRE2_STATIC=1)
  endif()
endif()

# ---------------------------------------------------------------------------
# pthreads on POSIX; native thread API wrappers on Windows
# ---------------------------------------------------------------------------
if(NOT WIN32)
  find_package(Threads REQUIRED)
  list(APPEND FND_DEP_LINK_TARGETS Threads::Threads)
endif()

# ---------------------------------------------------------------------------
# Allocator: jemalloc on Unix, mimalloc (FetchContent) on Windows
# ---------------------------------------------------------------------------
if(WIN32)
  if(FND_USE_SYSTEM_MIMALLOC)
    find_path(MIMALLOC_INCLUDE_DIR mimalloc.h REQUIRED)
    find_library(MIMALLOC_LIBRARY NAMES mimalloc REQUIRED)
    list(APPEND FND_DEP_INCLUDE_DIRS ${MIMALLOC_INCLUDE_DIR})
    list(APPEND FND_DEP_LINK_TARGETS ${MIMALLOC_LIBRARY})
    list(APPEND FND_DEP_COMPILE_DEFS FND_USE_MIMALLOC=1)
  else()
    set(MI_BUILD_SHARED OFF CACHE BOOL "" FORCE)
    set(MI_BUILD_STATIC ON CACHE BOOL "" FORCE)
    set(MI_BUILD_OBJECT OFF CACHE BOOL "" FORCE)
    set(MI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(MI_BUILD_BENCH OFF CACHE BOOL "" FORCE)
    # fnd calls mi_malloc/mi_free explicitly so a static mimalloc works with
    # the static CRT (Windows cannot override malloc statically).
    set(MI_OVERRIDE OFF CACHE BOOL "" FORCE)
    set(MI_INSTALL_TOPLEVEL OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
      mimalloc
      GIT_REPOSITORY https://github.com/microsoft/mimalloc.git
      GIT_TAG v2.1.7
      GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(mimalloc)
    if(TARGET mimalloc-static)
      list(APPEND FND_DEP_LINK_TARGETS mimalloc-static)
    elseif(TARGET mimalloc)
      list(APPEND FND_DEP_LINK_TARGETS mimalloc)
    else()
      message(FATAL_ERROR "mimalloc built but no mimalloc target was found")
    endif()
    list(APPEND FND_DEP_COMPILE_DEFS FND_USE_MIMALLOC=1)
  endif()
else()
  find_library(JEMALLOC_LIB NAMES jemalloc)
  if(JEMALLOC_LIB)
    list(APPEND FND_DEP_LINK_TARGETS ${JEMALLOC_LIB})
  elseif(NOT APPLE)
    message(FATAL_ERROR
      "jemalloc was not found. Install libjemalloc-dev or set "
      "CMAKE_PREFIX_PATH so find_library() can locate it.")
  endif()
endif()

# ---------------------------------------------------------------------------
# io_uring (optional Linux backend; synchronous fallback elsewhere)
# ---------------------------------------------------------------------------
if(FND_ENABLE_IO_URING AND NOT WIN32)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(URING IMPORTED_TARGET liburing)
  endif()
  if(TARGET PkgConfig::URING)
    list(APPEND FND_DEP_LINK_TARGETS PkgConfig::URING)
    list(APPEND FND_DEP_COMPILE_DEFS FND_ENABLE_IO_URING=1)
    set(FND_URING_SOURCE src/uring.c)
  endif()
endif()
if(NOT FND_URING_SOURCE)
  set(FND_URING_SOURCE src/uring_stub.c)
endif()
