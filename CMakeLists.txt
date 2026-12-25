cmake_minimum_required(VERSION 3.16)
if(POLICY CMP0091)
  cmake_policy(SET CMP0091 NEW)
endif()
project(fnd VERSION 1.0.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

include(cmake/Deps.cmake)

option(FND_ASAN "Build with AddressSanitizer/UBSanitizer" OFF)
option(FND_TSAN "Build with ThreadSanitizer" OFF)
option(FND_SIMD "Enable runtime-dispatched SIMD scan helpers" ON)

set(FND_CORE_SOURCES
  src/util.c
  src/fastscan.c
  src/glob.c
  src/regex.c
  src/expr.c
  src/cli.c
  src/ignore.c
  src/queue.c
  src/output.c
  src/traverse.c
)

add_library(fndcore STATIC
  ${FND_CORE_SOURCES}
  ${FND_PLATFORM_SOURCES}
  ${FND_URING_SOURCE}
)
target_include_directories(fndcore PUBLIC src ${FND_DEP_INCLUDE_DIRS})
target_link_libraries(fndcore PUBLIC ${FND_DEP_LINK_TARGETS})
target_compile_options(fndcore PRIVATE ${FND_DEP_COMPILE_OPTIONS})
target_compile_definitions(fndcore PUBLIC ${FND_DEP_COMPILE_DEFS})
if(FND_SIMD)
  target_compile_definitions(fndcore PRIVATE FND_ENABLE_SIMD=1)
endif()

if(NOT MSVC)
  if(FND_ASAN)
    target_compile_options(fndcore PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer -g)
    target_link_options(fndcore PUBLIC -fsanitize=address,undefined)
  endif()

  if(FND_TSAN)
    target_compile_options(fndcore PUBLIC -fsanitize=thread -fno-omit-frame-pointer -g)
    target_link_options(fndcore PUBLIC -fsanitize=thread)
  endif()
endif()

add_executable(fnd src/main.c)
target_link_libraries(fnd PRIVATE fndcore)
target_compile_options(fnd PRIVATE ${FND_DEP_COMPILE_OPTIONS})
if(WIN32)
  set_target_properties(fnd PROPERTIES WIN32_EXECUTABLE OFF)
endif()

include(GNUInstallDirs)
install(TARGETS fnd RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(NOT WIN32)
  install(FILES docs/fnd.1 DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)
  install(FILES completions/fnd.bash
          DESTINATION ${CMAKE_INSTALL_DATADIR}/bash-completion/completions
          RENAME fnd)
  install(FILES completions/_fnd
          DESTINATION ${CMAKE_INSTALL_DATADIR}/zsh/site-functions)
  install(FILES completions/fnd.fish
          DESTINATION ${CMAKE_INSTALL_DATADIR}/fish/vendor_completions.d)
  install(FILES README.md docs/MIGRATION.md docs/memory-safety-guide.md LICENSE
          DESTINATION ${CMAKE_INSTALL_DOCDIR})
  install(FILES bench/README.md
          DESTINATION ${CMAKE_INSTALL_DOCDIR}/bench)
endif()

enable_testing()
add_subdirectory(tests)

if(NOT WIN32)
  set(CPACK_PACKAGE_NAME "fnd")
  set(CPACK_PACKAGE_VENDOR "fnd")
  set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Multithreaded fd/find-compatible traversal engine")
  set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
  set(CPACK_PACKAGE_CONTACT "fnd maintainers")
  set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
  set(CPACK_GENERATOR "TGZ;DEB;RPM")
  set(CPACK_SOURCE_IGNORE_FILES
      "/build[^/]*/;/.git/;/.cache/;/dist/;/[.]swp$;~$")
  set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
  set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
  set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
  set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
  set(CPACK_DEBIAN_PACKAGE_DESCRIPTION
      "Multithreaded fd/find-compatible traversal engine with find-style predicates and fd conveniences.")
  set(CPACK_RPM_PACKAGE_RELEASE 1)
  set(CPACK_RPM_PACKAGE_LICENSE "MIT")
  set(CPACK_RPM_PACKAGE_GROUP "Applications/System")
  set(CPACK_RPM_PACKAGE_DESCRIPTION
      "Multithreaded fd/find-compatible traversal engine with find-style predicates and fd conveniences.")
  set(CPACK_RPM_PACKAGE_REQUIRES "liburing, pcre2, jemalloc")
  set(CPACK_RPM_FILE_NAME RPM-DEFAULT)
  set(CPACK_RPM_PACKAGE_AUTOREQPROV ON)
  include(CPack)
endif()
