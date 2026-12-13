# Excubitor native (C++): the C++ port of Excubitor's core, built beside the Node version.
# Migration plan: spec/plan/native-migration.md. Stage 0 is the build foundation: ex-native is
# the placeholder for the shared parts (catalog, env, secrets) of stage 2.
#
# Targets:
#   ex-native   stage-0 tool: proves the OpenSSL, SQLite and YAML builds (`ex-native version`)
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

add_executable(ex-native src/tools/ex_native_main.cpp)
target_link_libraries(ex-native PRIVATE Lapilli::core Lapilli::crypto excubitor_sqlite yaml-cpp::yaml-cpp OpenSSL::Crypto)
excubitor_configure_target(ex-native)

if(EXCUBITOR_NATIVE_TESTS)
  enable_testing()
  add_test(NAME excubitor.native.ex_native_version COMMAND ex-native version)
  set_tests_properties(excubitor.native.ex_native_version PROPERTIES
    PASS_REGULAR_EXPRESSION "\"sqlite\":\"3\\.47\\.2\".*\"yaml_cpp\":\"ok\"")
endif()
