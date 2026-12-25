find_package(Python3 COMPONENTS Interpreter)

add_executable(test_platform test_platform.c)
target_link_libraries(test_platform PRIVATE fndcore)
target_compile_options(test_platform PRIVATE ${FND_DEP_COMPILE_OPTIONS})
add_test(NAME platform COMMAND test_platform)

if(WIN32)
  if(Python3_Interpreter_FOUND)
    add_test(NAME win_smoke
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/test_win_smoke.py
                     $<TARGET_FILE:fnd>)
    set_tests_properties(win_smoke PROPERTIES TIMEOUT 120)
  endif()
else()
  add_executable(test_unit test_unit.c)
  target_link_libraries(test_unit PRIVATE fndcore)
  target_compile_options(test_unit PRIVATE ${FND_DEP_COMPILE_OPTIONS})
  add_test(NAME unit COMMAND test_unit)

  add_executable(test_fuzz test_fuzz.c)
  target_link_libraries(test_fuzz PRIVATE fndcore)
  target_compile_options(test_fuzz PRIVATE ${FND_DEP_COMPILE_OPTIONS})
  add_test(NAME fuzz_smoke COMMAND test_fuzz)
  set_tests_properties(fuzz_smoke PROPERTIES TIMEOUT 120)

  if(Python3_Interpreter_FOUND)
    set(FND_TEST_FD "" CACHE FILEPATH "Path to fd executable for integration tests")
    if(NOT FND_TEST_FD AND DEFINED ENV{FND_TEST_FD})
      set(FND_TEST_FD "$ENV{FND_TEST_FD}")
    endif()
    set(FND_INTEGRATION_ARGS $<TARGET_FILE:fnd>)
    if(FND_TEST_FD)
      list(APPEND FND_INTEGRATION_ARGS --fd ${FND_TEST_FD})
    endif()
    add_test(NAME integration
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_integration.py
                     ${FND_INTEGRATION_ARGS})
    set_tests_properties(integration PROPERTIES TIMEOUT 120)
  endif()
endif()
