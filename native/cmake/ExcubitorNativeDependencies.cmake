# Dependencies of Excubitor native. Every download is pinned by commit or by SHA-256.
#   - Lapilli native: the lib/lapilli submodule (the same commit the Node side pins), crypto on,
#     net on since stage 3d-2b (the supervisor's HTTPS to Cernere; it fetches the pinned Boost 1.87 headers), one_shot off. It brings Lorica, nlohmann_json and OpenSSL.
#   - Lorica bf6e494: newer than the commit Lapilli pins, because Celeritas needs it. The first declaration of a name wins.
#   - OpenSSL 3 or later (DEV-DT-123 has 4.1.1). OPENSSL_SUPPRESS_DEPRECATED keeps OpenSSL 4's
#     deprecation warnings out of /W4 builds.
#   - SQLite amalgamation 3.47.2 (stage 2: the excubitor.sqlite tables).
#   - yaml-cpp 0.8.0 (stage 2: excubitor.catalog.yaml and excubitor.config.yaml).
#   - libssh2 (stage 5i: the terminal page), its main branch of 2026-12-21: the last release, 1.11.1, is without the security fixes of 2025 and 2026.
#   - Portus: the ledger and the messages of a chain (AIFormat protocol/stateful-process-chain.md), shared by the C++ services.
#   - Celeritas: the connection between services on it (AIFormat protocol/service-transport.md).
# FETCHCONTENT_SOURCE_DIR_<NAME> points a declaration at a local copy, as FetchContent allows.
include_guard(GLOBAL)
include(FetchContent)

set(EXCUBITOR_LAPILLI_DIR "${CMAKE_CURRENT_LIST_DIR}/../../lib/lapilli/native" CACHE PATH
    "Lapilli native sources (default: the lib/lapilli submodule)")
if(NOT EXISTS "${EXCUBITOR_LAPILLI_DIR}/CMakeLists.txt")
  message(FATAL_ERROR "Excubitor native: ${EXCUBITOR_LAPILLI_DIR} is missing; run `git submodule update --init lib/lapilli`")
endif()
# Found here (top-level scope) so Lapilli reuses the targets and ex-native can link them too.
find_package(Threads REQUIRED)
find_package(OpenSSL 3 REQUIRED)
set_property(TARGET OpenSSL::Crypto APPEND PROPERTY INTERFACE_COMPILE_DEFINITIONS OPENSSL_SUPPRESS_DEPRECATED)
FetchContent_Declare(lorica
  GIT_REPOSITORY https://github.com/LUDIARS/Lorica.git
  GIT_TAG bf6e494bb709b9c567e1f73c40968e35553dffe1)
set(LAPILLI_NATIVE_CRYPTO ON CACHE BOOL "" FORCE)
set(LAPILLI_NATIVE_ONE_SHOT ON CACHE BOOL "" FORCE)
set(LAPILLI_NATIVE_NET ON CACHE BOOL "" FORCE)
set(LAPILLI_NATIVE_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory("${EXCUBITOR_LAPILLI_DIR}" "${CMAKE_BINARY_DIR}/_deps/lapilli-build")

# --- SQLite ------------------------------------------------------------------------------------
FetchContent_Declare(excubitor_sqlite
  URL https://www.sqlite.org/2024/sqlite-amalgamation-3470200.zip
  URL_HASH SHA256=aa73d8748095808471deaa8e6f34aa700e37f2f787f4425744f53fdd15a89c40)
FetchContent_MakeAvailable(excubitor_sqlite)
add_library(excubitor_sqlite STATIC "${excubitor_sqlite_SOURCE_DIR}/sqlite3.c")
target_include_directories(excubitor_sqlite SYSTEM PUBLIC "${excubitor_sqlite_SOURCE_DIR}")
target_compile_definitions(excubitor_sqlite PRIVATE SQLITE_DQS=0 SQLITE_THREADSAFE=1 SQLITE_OMIT_LOAD_EXTENSION)
if(NOT WIN32)
  target_link_libraries(excubitor_sqlite PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
endif()

# --- yaml-cpp ----------------------------------------------------------------------------------
set(YAML_CPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_CONTRIB OFF CACHE BOOL "" FORCE)
set(YAML_CPP_INSTALL OFF CACHE BOOL "" FORCE)
set(YAML_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
# yaml-cpp 0.8.0 declares cmake_minimum_required(3.4); CMake 4 needs the policy floor raised.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
FetchContent_Declare(yaml_cpp
  URL https://github.com/jbeder/yaml-cpp/archive/refs/tags/0.8.0.tar.gz
  URL_HASH SHA256=fbe74bbdcee21d656715688706da3c8becfd946d92cd44705cc6098bb23b3a16)
FetchContent_MakeAvailable(yaml_cpp)
unset(CMAKE_POLICY_VERSION_MINIMUM)

# --- libssh2 -----------------------------------------------------------------------------------
set(CRYPTO_BACKEND OpenSSL CACHE STRING "" FORCE)
set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF)
set(PICKY_COMPILER OFF CACHE BOOL "" FORCE)
set(LIBSSH2_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(LIBSSH2_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
FetchContent_Declare(excubitor_libssh2
  URL https://github.com/libssh2/libssh2/archive/42e3e67ecf648c2f63ee733171ae4bc743d00af2.tar.gz
  URL_HASH SHA256=469851b29b7b6263fde8974d9cfc0528317e95396e4b7240d60cd656b3463283)
FetchContent_MakeAvailable(excubitor_libssh2)
unset(BUILD_TESTING)

# --- Portus ------------------------------------------------------------------------------------
# Portus asks for an installed Lorica package; Lapilli already brought the targets, so that find_package() finds this empty one.
file(WRITE "${CMAKE_FIND_PACKAGE_REDIRECTS_DIR}/lorica-config.cmake" "")
file(WRITE "${CMAKE_FIND_PACKAGE_REDIRECTS_DIR}/lorica-config-version.cmake" "set(PACKAGE_VERSION_COMPATIBLE TRUE)\n")
set(PORTUS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(PORTUS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(PORTUS_BUILD_WEB OFF CACHE BOOL "" FORCE)
set(PORTUS_WITH_POSTGRES OFF CACHE STRING "" FORCE)
FetchContent_Declare(excubitor_portus
  URL https://github.com/LUDIARS/Portus/archive/92c41857252d036e1107e96edb7fd30f553a9fd5.tar.gz
  URL_HASH SHA256=790cd7a7707c2788440ef38fb3d8ea040514feb6bbeccd6c054d417ab384ab56
  PATCH_COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_LIST_DIR}/check/tls_self_signed.cpp" cpp/src/core/tls_self_signed.cpp
  SOURCE_SUBDIR cpp)
FetchContent_MakeAvailable(excubitor_portus)

# --- Celeritas ---------------------------------------------------------------------------------
# It takes the Portus and the Lorica above.
FetchContent_Declare(excubitor_celeritas
  URL https://github.com/LUDIARS/Celeritas/archive/e59ac62f2c1635d1f325eebc95b90a10e45600d0.tar.gz
  URL_HASH SHA256=36b4115c1bdafe6d38592822884ee18aceab4df9ee205ea02afc055f19f80573)
FetchContent_MakeAvailable(excubitor_celeritas)
if(WIN32)
  # Whatever links Celeritas needs this library beside it, or it ends before main().
  set_target_properties(lorica_contracts PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
endif()
