# Excubitor native (C++): the C++ port of Excubitor's core, built beside the Node version.
# Migration plan: spec/plan/native-migration.md. Stage 1 ships excubitorctl; ex-native is the
# placeholder for the shared parts (catalog, env, secrets) of stage 2.
#
# Targets:
#   excubitor_native_common   endpoint / protocol / client / activation / excubitorctl logic (static)
#   excubitorctl              the local-control CLI (same arguments, output and exit codes as the Node CLI)
#   ex-native                 stage-0 tool: proves the OpenSSL, SQLite and YAML builds (`ex-native version`)
#   excubitor_native_test_*   unit tests (ctest)
cmake_minimum_required(VERSION 3.24)
project(ExcubitorNative VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(EXCUBITOR_NATIVE_TESTS "Build the Excubitor native tests" ON)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/ExcubitorNativeDependencies.cmake")

function(excubitor_configure_target target)
  target_compile_features(${target} PUBLIC cxx_std_20)
  target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  if(MSVC)
    target_compile_options(${target} PRIVATE /utf-8 /W4 /permissive- /bigobj)
    target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 UNICODE _UNICODE)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  lorica_harden_target(${target})
endfunction()

add_library(excubitor_native_common STATIC
  src/common/env.cpp
  src/common/errno_name.cpp
  src/local_control/endpoint.cpp
  src/local_control/framer.cpp
  src/local_control/protocol_request.cpp
  src/local_control/protocol_response.cpp
  src/local_control/render.cpp
  src/local_control/transport.cpp
  src/local_control/connection_windows.cpp
  src/local_control/connection_posix.cpp
  src/local_control/client.cpp
  src/local_control/activation.cpp
  src/local_control/ensure.cpp
  src/local_control/ctl.cpp)
target_include_directories(excubitor_native_common PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_common PUBLIC Lapilli::core Lapilli::crypto)
excubitor_configure_target(excubitor_native_common)

add_executable(excubitorctl src/tools/excubitorctl_main.cpp)
target_link_libraries(excubitorctl PRIVATE excubitor_native_common)
excubitor_configure_target(excubitorctl)

add_executable(ex-native src/tools/ex_native_main.cpp)
target_link_libraries(ex-native PRIVATE excubitor_native_common excubitor_sqlite yaml-cpp::yaml-cpp OpenSSL::Crypto)
excubitor_configure_target(ex-native)

if(EXCUBITOR_NATIVE_TESTS)
  enable_testing()
  function(excubitor_add_test name)
    add_executable(excubitor_native_test_${name} tests/${name}_test.cpp)
    target_link_libraries(excubitor_native_test_${name} PRIVATE Lapilli::test_main excubitor_native_common ${ARGN})
    excubitor_configure_target(excubitor_native_test_${name})
    add_test(NAME excubitor.native.${name} COMMAND excubitor_native_test_${name})
    set_tests_properties(excubitor.native.${name} PROPERTIES TIMEOUT 120)
  endfunction()
  excubitor_add_test(endpoint)
  excubitor_add_test(framer)
  excubitor_add_test(protocol)
  excubitor_add_test(ctl)
  excubitor_add_test(transport)
  add_test(NAME excubitor.native.ex_native_version COMMAND ex-native version)
  set_tests_properties(excubitor.native.ex_native_version PROPERTIES
    PASS_REGULAR_EXPRESSION "\"sqlite\":\"3\\.47\\.2\".*\"yaml_cpp\":\"ok\"")
endif()
