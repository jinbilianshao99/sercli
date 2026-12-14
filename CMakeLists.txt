cmake_minimum_required(VERSION 3.16)
project(sercli VERSION 1.2.0 LANGUAGES CXX)
add_executable(sercli src/main.cpp src/cli.cpp src/codec.cpp src/serial_port.cpp src/decoder.cpp src/runner.cpp src/self_test.cpp)
target_compile_features(sercli PRIVATE cxx_std_17)
target_compile_definitions(sercli PRIVATE SERCLI_VERSION="${PROJECT_VERSION}")
target_include_directories(sercli SYSTEM PRIVATE third_party)
find_package(Threads REQUIRED)
target_link_libraries(sercli PRIVATE Threads::Threads)
target_compile_options(sercli PRIVATE -Wall -Wextra -Wpedantic)
install(TARGETS sercli RUNTIME DESTINATION bin)
install(FILES README.md 使用手册.md third_party/LICENSE.nlohmann-json
        DESTINATION share/doc/sercli)
# Professionals often save captures next to the samples. Do not ship these
# files (or arbitrary local device profiles) as part of an install or CPack.
install(FILES examples/capture.hex examples/profile_health.json
              examples/proto_spo2.json DESTINATION share/sercli/examples)

if(NOT DEFINED SERCLI_PACKAGE_ARCH)
  set(SERCLI_PACKAGE_ARCH "${CMAKE_SYSTEM_PROCESSOR}")
endif()
set(CPACK_GENERATOR TGZ)
set(CPACK_PACKAGE_FILE_NAME "sercli-v${PROJECT_VERSION}-linux-${SERCLI_PACKAGE_ARCH}")
set(CPACK_STRIP_FILES TRUE)
include(CPack)
include(CTest)
if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
  add_test(NAME self_test COMMAND sercli self-test)
  set_tests_properties(self_test PROPERTIES TIMEOUT 10)
  # subprocess.run(capture_output=...) needs Python 3.7 or later.
  find_package(Python3 3.7 COMPONENTS Interpreter)
  if(Python3_FOUND)
    # Ignore PYTHONOPTIMIZE: these tests use assert to check the real CLI.
    foreach(suite IN ITEMS unit_tests integration integration_tests
                           cli_tests serial_port_tests)
      add_test(NAME ${suite} COMMAND "${Python3_EXECUTABLE}" -E -X utf8
               "${CMAKE_CURRENT_SOURCE_DIR}/tests/${suite}.py" $<TARGET_FILE:sercli>)
      set_tests_properties(${suite} PROPERTIES TIMEOUT 90)
    endforeach()
    add_test(NAME install_smoke COMMAND "${Python3_EXECUTABLE}" -E -X utf8
             "${CMAKE_CURRENT_SOURCE_DIR}/tests/install_smoke.py"
             "${CMAKE_COMMAND}" "${CMAKE_CURRENT_BINARY_DIR}" "${PROJECT_VERSION}" "$<CONFIG>")
    set_tests_properties(install_smoke PROPERTIES TIMEOUT 30)
  endif()
elseif(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  # Reconfiguring an existing build directory with tests OFF must replace
  # any previous CTestTestfile.cmake with an empty test registry.
  enable_testing()
endif()
