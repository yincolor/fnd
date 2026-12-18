find_package(Python3 COMPONENTS Interpreter)

add_executable(test_unit test_unit.c)
target_link_libraries(test_unit PRIVATE fndcore)
target_compile_options(test_unit PRIVATE -Wall -Wextra -Wno-unused-parameter)
add_test(NAME unit COMMAND test_unit)

add_executable(test_fuzz test_fuzz.c)
target_link_libraries(test_fuzz PRIVATE fndcore)
target_compile_options(test_fuzz PRIVATE -Wall -Wextra -Wno-unused-parameter)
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
