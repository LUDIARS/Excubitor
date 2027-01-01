# Excubitor native (C++): the C++ port of Excubitor's core, standalone service.
# Migration plan: spec/plan/native-migration.md. Stage 1 ships excubitorctl; ex-native is the
# shared parts (catalog, env, secrets) of stage 2.
#
# Targets:
#   excubitor_native_common   endpoint / protocol / client / activation / excubitorctl logic (static)
#   excubitorctl              the local-control CLI (same arguments, output and exit codes as the Node CLI)
#   excubitor_native_core     catalog / config.enc / Vault / child env (stage 2, read side)
#   ex-native                 `version`, `dump catalog`, `dump env`, `debug yaml`
#   excubitor_native_preflight  the startup preflight behind `excubitorctl preflight` and GET /api/v1/preflight
#   excubitor-supervisor      the local-control supervisor, also `breakaway-launch`
#   excubitor_native_test_*   unit tests (ctest)
cmake_minimum_required(VERSION 3.25)
project(ExcubitorNative VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(EXCUBITOR_NATIVE_TESTS "Build the Excubitor native tests" ON)

# The current x64 Chocolatey developer package installs to OpenSSL.
# Only replace a stale legacy CI hint, never an explicit CMake override.
if(WIN32 AND NOT DEFINED OPENSSL_ROOT_DIR)
  file(TO_CMAKE_PATH "$ENV{ProgramFiles}" program_files)
  file(TO_CMAKE_PATH "$ENV{OPENSSL_ROOT_DIR}" ssl_hint)
  if(ssl_hint STREQUAL "${program_files}/OpenSSL-Win64" AND
      NOT EXISTS "${ssl_hint}/include/openssl/ssl.h" AND
      EXISTS "${program_files}/OpenSSL/include/openssl/ssl.h")
    set(OPENSSL_ROOT_DIR "${program_files}/OpenSSL")
  endif()
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/ExcubitorNativeDependencies.cmake")

function(excubitor_configure_target target)
  target_compile_features(${target} PUBLIC cxx_std_23)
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
  src/common/body_reader.cpp
  src/common/env.cpp
  src/common/errno_name.cpp
  src/common/iso_datetime.cpp
  src/local_control/endpoint.cpp
  src/local_control/framer.cpp
  src/local_control/protocol_request.cpp
  src/local_control/protocol_response.cpp
  src/local_control/render.cpp
  src/local_control/transport.cpp
  src/local_control/connection_windows.cpp
  src/local_control/connection_posix.cpp
  src/local_control/client.cpp
  src/local_control/service_adapter.cpp
  src/local_control/activation.cpp
  src/local_control/ensure.cpp
  src/local_control/ctl.cpp)
target_include_directories(excubitor_native_common PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_common PUBLIC Lapilli::core Lapilli::crypto)
excubitor_configure_target(excubitor_native_common)

# Stages 5d/e: offline observation components. No backend registration or collector ownership.
add_library(excubitor_native_observation STATIC src/log/observation.cpp src/log/live_tail.cpp src/log/vestigium_time.cpp src/memory/observation.cpp)
target_link_libraries(excubitor_native_observation PUBLIC Lapilli::core)
excubitor_configure_target(excubitor_native_observation)
target_compile_features(excubitor_native_observation PRIVATE cxx_std_23)

# Stage 2: catalog, config.enc, Vault, child environment (read side; nothing here writes them).
add_library(excubitor_native_core STATIC
  src/common/private_file.cpp
  src/secrets/agent_token.cpp
  src/backend/access_jwt.cpp
  src/common/js_object.cpp
  src/common/node_base64.cpp
  src/common/node_path.cpp
  src/secrets/cipher.cpp
  src/secrets/key_store.cpp
  src/secrets/config_paths.cpp
  src/secrets/master_key.cpp
  src/secrets/encrypted_blob.cpp
  src/secrets/config_store.cpp
  src/secrets/domain_root.cpp
  src/secrets/service_agent_token.cpp
  src/vault/vault_doc.cpp
  src/vault/vault.cpp
  src/vault/vault_inject.cpp
  src/vault/inspect.cpp
  src/catalog/yaml_js.cpp
  src/catalog/zod.cpp
  src/catalog/catalog_schema.cpp
  src/catalog/roots.cpp
  src/catalog/fragment_trust.cpp
  src/catalog/fragments.cpp
  src/catalog/loader.cpp
  src/catalog/root_catalog.cpp
  src/process/topology.cpp
  src/process/git_head.cpp
  src/process/service_version.cpp
  src/process/startup_env.cpp
  src/process/public_env.cpp
  src/process/inject.cpp
  src/dump/dump.cpp)
target_include_directories(excubitor_native_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_core PUBLIC excubitor_native_common yaml-cpp::yaml-cpp OpenSSL::Crypto)
if(WIN32)
  target_link_libraries(excubitor_native_core PUBLIC crypt32)
endif()
excubitor_configure_target(excubitor_native_core)
target_compile_features(excubitor_native_core PRIVATE cxx_std_23)

# Isolated 5f projection. No backend registration.
add_library(excubitor_native_vault_metadata STATIC src/vault/status_metadata.cpp)
target_link_libraries(excubitor_native_vault_metadata PUBLIC excubitor_native_core)
excubitor_configure_target(excubitor_native_vault_metadata)
target_compile_features(excubitor_native_vault_metadata PUBLIC cxx_std_23)

# Stage 3b: process identity, listeners and adoption primitives (src/process/ in Node);
# 3c-2a: the start-side building blocks (launch plan, port guard, env check, logs, build);
# 3c-2b: starting the process (windowless console, job breakaway through WMI and the launcher).
add_library(excubitor_native_process STATIC
  src/process/exec_capture.cpp
  src/process/git_lock_recovery.cpp
  src/update/checkout.cpp
  src/process/identity.cpp
  src/process/listeners.cpp
  src/process/describe.cpp
  src/process/port_rules.cpp
  src/process/instances.cpp
  src/process/registry.cpp
  src/process/reconcile.cpp
  src/process/terminate.cpp
  src/process/stop.cpp
  src/process/executable_resolver.cpp
  src/process/launch_plan.cpp
  src/process/native_exec.cpp
  src/process/local_redis.cpp
  src/process/port_guard.cpp
  src/process/process_log.cpp
  src/process/shell_run.cpp
  src/process/build.cpp
  src/process/service_spawn.cpp
  src/process/breakaway.cpp
  src/process/lifecycle.cpp
  src/monitor/periodic.cpp
  src/process/launch_credential.cpp
  src/db/sqlite.cpp
  src/backend/daily_save.cpp
  src/daily/daily_store.cpp # Shared by the supervisor writer and backend reader.
  src/db/excubitor_schema.cpp
  src/db/retention.cpp)
target_include_directories(excubitor_native_process PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_process PUBLIC excubitor_native_common excubitor_sqlite)
if(WIN32)
  target_link_libraries(excubitor_native_process PUBLIC iphlpapi ws2_32 wbemuuid ole32 oleaut32)
endif()
excubitor_configure_target(excubitor_native_process)

# Stage 3: the supervisor. 3a = IPC server, request validation, operation dispatch, state file;
# 3c-1 = service status, stop and kill-port (service_executor, emergency).
add_library(excubitor_native_supervisor STATIC
  src/supervisor/unit_log.cpp
  src/supervisor/unit_store.cpp
  src/supervisor/unit_operations.cpp
  src/supervisor/request.cpp
  src/supervisor/response.cpp
  src/supervisor/target_queue.cpp
  src/supervisor/state_store.cpp
  src/supervisor/dispatcher.cpp
  src/supervisor/emergency.cpp
  src/supervisor/compose_control.cpp
  src/supervisor/android_control.cpp
  src/supervisor/service_executor.cpp
  src/supervisor/adopted_reaper.cpp
  src/supervisor/loopback_http.cpp
  src/supervisor/excubitor_backend.cpp
  src/supervisor/launch.cpp
  src/supervisor/preflight.cpp
  src/supervisor/catalog_runtime.cpp
  src/supervisor/service_runner_args.cpp
  src/supervisor/supervisor_log.cpp
  src/supervisor/supervisor_version.cpp
  src/daily/daily_command.cpp
  src/daily/daily_repositories.cpp
  src/daily/daily_transaction.cpp
  src/daily/daily_runtime.cpp
  src/daily/daily_scheduler.cpp
  src/supervisor/server.cpp
  src/supervisor/listener_windows.cpp
  src/supervisor/listener_posix.cpp)
target_include_directories(excubitor_native_supervisor PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_supervisor PUBLIC excubitor_native_common excubitor_native_core excubitor_native_process)
excubitor_configure_target(excubitor_native_supervisor)

# What a service would be started with: the supervisor starts it so, and the backend's launcher checks it before.
# The head office's values come with what asks another site for them.
add_library(excubitor_native_service_env STATIC
  src/supervisor/service_env.cpp
  src/supervisor/vault_peer.cpp
  src/daily/discord_queue.cpp
  src/federation/mesh_client.cpp
  src/federation/mesh_node.cpp
  src/federation/mesh_policy.cpp
  src/federation/mesh_proof.cpp
  src/federation/peer_store.cpp
  src/vault/vault_source.cpp)
target_link_libraries(excubitor_native_service_env PUBLIC excubitor_native_supervisor Lapilli::net portus::portus)
excubitor_configure_target(excubitor_native_service_env)

# Stage 3d-2b: the supervisor put together (Lapilli::net for Cernere's launch credential over HTTPS)
# and its executable, which is also the job-breakaway launcher (`excubitor-supervisor breakaway-launch`).
add_library(excubitor_native_supervisor_main STATIC src/supervisor/local_control_supervisor.cpp src/supervisor/runtime_env.cpp)
target_link_libraries(excubitor_native_supervisor_main PUBLIC excubitor_native_service_env excubitor_native_supervisor Lapilli::net lapilli_boost portus::portus)
excubitor_configure_target(excubitor_native_supervisor_main)

# Concordia service operations (AIFormat protocol/stateful-process-chain.md).
add_library(excubitor_native_chain STATIC
  src/chain/capabilities.cpp
  src/chain/execution_store.cpp
  src/chain/http_chains.cpp
  src/chain/ledger.cpp
  src/chain/ledger_lock.cpp
  src/chain/node_chains.cpp
  src/chain/service_chains.cpp
  src/chain/service_contract.cpp
  src/chain/service_executions.cpp
  src/chain/service_lifecycle.cpp
  src/chain/service_node.cpp)
target_include_directories(excubitor_native_chain PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_chain PUBLIC excubitor_native_common excubitor_native_core excubitor_native_process portus::portus Celeritas::celeritas)
excubitor_configure_target(excubitor_native_chain)

# Startup preflight (spec/feature/startup-preflight.md): every gap before a start, read only.
add_library(excubitor_native_preflight STATIC
  src/preflight/report.cpp
  src/preflight/launch_arguments.cpp
  src/preflight/service_checks.cpp
  src/preflight/env_checks.cpp
  src/preflight/public_settings.cpp
  src/preflight/port_checks.cpp
  src/preflight/self_checks.cpp
  src/preflight/origin_checks.cpp
  src/preflight/preflight.cpp
  src/preflight/cli.cpp)
if(WIN32)
  target_sources(excubitor_native_preflight PRIVATE src/preflight/platform_win.cpp)
else()
  target_sources(excubitor_native_preflight PRIVATE src/preflight/platform_posix.cpp)
endif()
target_link_libraries(excubitor_native_preflight PUBLIC excubitor_native_supervisor Lapilli::net portus::portus)
excubitor_configure_target(excubitor_native_preflight)

add_executable(excubitor-supervisor src/tools/excubitor_supervisor_main.cpp)
target_link_libraries(excubitor-supervisor PRIVATE excubitor_native_supervisor_main)
excubitor_configure_target(excubitor-supervisor)

# Stage 4a: excubitor-backend.exe on the configured port, local handlers only.
add_library(excubitor_native_backend STATIC
  src/backend/host_collector.cpp
  src/backend/process_samples.cpp
  src/backend/memory_summary.cpp
  src/backend/series_read.cpp
  src/backend/error_rules.cpp
  src/backend/daily_read.cpp
  src/backend/access_http.cpp
  src/backend/health_cache.cpp
  src/backend/overview_cache.cpp
  src/backend/local_overview.cpp
  src/scanner/health_pass.cpp
  src/scanner/downtime.cpp
  src/backend/http_relay.cpp
  src/backend/test_process.cpp
  src/backend/observation_owner.cpp
  src/backend/retention_loop.cpp
  src/backend/service_control.cpp
  src/federation/cc_launch.cpp
  src/backend/catalog_watch.cpp)
target_include_directories(excubitor_native_backend PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_backend PUBLIC excubitor_native_common excubitor_native_core excubitor_native_process excubitor_native_observation Lapilli::net lapilli_boost OpenSSL::SSL)
if(WIN32)
  target_link_libraries(excubitor_native_backend PUBLIC ws2_32)
endif()
excubitor_configure_target(excubitor_native_backend)
target_compile_features(excubitor_native_backend PUBLIC cxx_std_23)

# The watching half (src/scanner/, src/process-snapshot/, src/docker/ in Node).
add_library(excubitor_native_monitor STATIC
  src/monitor/docker_engine.cpp
  src/monitor/downtime.cpp
  src/monitor/health_probe.cpp
  src/monitor/health_state.cpp
  src/monitor/inventory.cpp
  src/monitor/monitor.cpp
  src/monitor/port_report.cpp
  src/monitor/process_snapshot.cpp
  src/monitor/process_table.cpp)
target_include_directories(excubitor_native_monitor PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_monitor PUBLIC excubitor_native_supervisor Lapilli::net)
excubitor_configure_target(excubitor_native_monitor)

# The features behind the HTTP API (backend/full_backend): the routes, what they read and the threads that work for them.
# The parts above it do not know it.
add_library(excubitor_native_features STATIC
  src/backend/api_router.cpp
  src/backend/build_version.cpp
  src/backend/catalog_state.cpp
  src/backend/chain_routes.cpp
  src/backend/config_routes.cpp
  src/backend/control_routes.cpp
  src/backend/discovery.cpp
  src/backend/federation_routes.cpp
  src/backend/full_backend.cpp
  src/backend/hub_routes.cpp
  src/backend/launch_routes.cpp
  src/backend/log_routes.cpp
  src/backend/memory_routes.cpp
  src/backend/operation_routes.cpp
  src/backend/project_view.cpp
  src/backend/service_routes.cpp
  src/backend/site_operations_part.cpp
  src/backend/system_routes.cpp
  src/backend/update_routes.cpp
  src/backend/vault_routes.cpp
  src/bootstrap/bootstrap.cpp
  src/catalog/editor.cpp
  src/chain/chain_work.cpp
  src/chain/held_files.cpp
  src/chain/own_contract.cpp
  src/chain/own_work.cpp
  src/chain/service_launch.cpp
  src/common/file_digest.cpp
  src/common/shared_library.cpp
  src/common/static_files.cpp
  src/common/temp_folder.cpp
  src/federation/alerts.cpp
  src/federation/health_payload.cpp
  src/federation/inbound_auth.cpp
  src/federation/listen_config.cpp
  src/federation/mesh_claims.cpp
  src/federation/mesh_listener.cpp
  src/federation/mesh_service.cpp
  src/federation/mesh_view.cpp
  src/federation/peer_states.cpp
  src/log/day_file_tail.cpp
  src/log/duckdb.cpp
  src/log/error_detector.cpp
  src/log/file_range.cpp
  src/log/log_bus.cpp
  src/log/log_query.cpp
  src/log/log_service.cpp
  src/log/parquet_compactor.cpp
  src/log/process_log_tail.cpp
  src/log/vestigium.cpp
  src/memory/machine.cpp
  src/memory/memory_monitor.cpp
  src/memory/rules.cpp
  src/memory/store.cpp
  src/memory/wsl.cpp
  src/operations/accept.cpp
  src/operations/concordia_site.cpp
  src/operations/execute.cpp
  src/operations/git_stash.cpp
  src/operations/mesh_source.cpp
  src/operations/operation_chains.cpp
  src/operations/peer_operations.cpp
  src/operations/permits.cpp
  src/operations/reauthorize.cpp
  src/operations/request.cpp
  src/operations/runner.cpp
  src/operations/self_recovery.cpp
  src/operations/site_client.cpp
  src/operations/site_operations.cpp
  src/operations/site_sources.cpp
  src/operations/store.cpp
  src/operations/supervisor_restart.cpp
  src/overview/overview.cpp
  src/revisor_build/build_request.cpp
  src/revisor_build/dispatch.cpp
  src/revisor_build/exchange.cpp
  src/revisor_build/executor.cpp
  src/revisor_build/receive.cpp
  src/secrets/settings.cpp
  src/security/browser_allowlist.cpp
  src/update/apply.cpp
  src/update/steps.cpp
  src/update/work_slots.cpp)
target_link_libraries(excubitor_native_features PUBLIC excubitor_native_service_env excubitor_native_monitor excubitor_native_backend excubitor_native_supervisor excubitor_native_chain ${CMAKE_DL_LIBS})
excubitor_configure_target(excubitor_native_features)

add_executable(excubitor-backend src/tools/excubitor_backend_main.cpp)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_sources(excubitor-backend PRIVATE src/backend/owner_receiver.cpp)
  target_link_libraries(excubitor-backend PRIVATE OpenSSL::SSL)
endif()
target_link_libraries(excubitor-backend PRIVATE excubitor_native_preflight excubitor_native_features)
excubitor_configure_target(excubitor-backend)

add_executable(excubitorctl src/tools/excubitorctl_main.cpp)
target_link_libraries(excubitorctl PRIVATE excubitor_native_preflight excubitor_native_common)
excubitor_configure_target(excubitorctl)

add_executable(ex-native src/tools/ex_native_main.cpp)
target_link_libraries(ex-native PRIVATE excubitor_native_core excubitor_native_process excubitor_sqlite)
excubitor_configure_target(ex-native)

# Stage 6a: reusable stdio transport. No production command until admission is wired.
add_library(excubitor_native_mcp STATIC src/mcp/readonly.cpp)
target_link_libraries(excubitor_native_mcp PUBLIC excubitor_native_supervisor)
excubitor_configure_target(excubitor_native_mcp)
target_link_libraries(excubitor-backend PRIVATE excubitor_native_mcp)

# The MCP server Duet (claude.ai) reaches: a program of its own beside the backend, loopback only, OAuth for one owner,
# service control through the backend's loopback API (spec/feature/remote-mcp-duet.md, spec/plan/duet-ops-requirements.md).
add_library(excubitor_native_remote_mcp STATIC
  src/mcp/protocol.cpp
  src/mcp/arguments.cpp
  src/remote_mcp/app.cpp
  src/remote_mcp/cernere.cpp
  src/remote_mcp/config.cpp
  src/remote_mcp/http.cpp
  src/remote_mcp/pending.cpp
  src/remote_mcp/policy.cpp
  src/remote_mcp/token_store.cpp
  src/remote_mcp/tools.cpp)
target_include_directories(excubitor_native_remote_mcp PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_remote_mcp PUBLIC excubitor_native_core excubitor_native_process excubitor_native_common Lapilli::net lapilli_boost OpenSSL::Crypto)
excubitor_configure_target(excubitor_native_remote_mcp)
target_compile_features(excubitor_native_remote_mcp PUBLIC cxx_std_23)

add_executable(excubitor-remote-mcp src/tools/excubitor_remote_mcp_main.cpp)
target_link_libraries(excubitor-remote-mcp PRIVATE excubitor_native_remote_mcp)
excubitor_configure_target(excubitor-remote-mcp)
# The same program with the Access keys read from a local file, for the end-to-end lab (native/tests/remote_mcp_e2e.py). Never installed.
add_executable(excubitor-remote-mcp-lab EXCLUDE_FROM_ALL src/tools/excubitor_remote_mcp_main.cpp)
target_compile_definitions(excubitor-remote-mcp-lab PRIVATE EXCUBITOR_REMOTE_MCP_LAB=1)
target_link_libraries(excubitor-remote-mcp-lab PRIVATE excubitor_native_remote_mcp)
excubitor_configure_target(excubitor-remote-mcp-lab)

option(EXCUBITOR_SETTINGS_TESTS "Run isolated Linux Vault browser and authenticated MCP checks (requires SFPC tests and Python test dependencies)" OFF)
option(EXCUBITOR_SFPC_TESTS "Build Linux service-chain and native package regressions independently" OFF)
if(EXCUBITOR_NATIVE_TESTS OR EXCUBITOR_SFPC_TESTS)
  enable_testing()
  function(excubitor_add_test name)
    add_executable(excubitor_native_test_${name} tests/${name}_test.cpp)
    target_link_libraries(excubitor_native_test_${name} PRIVATE Lapilli::test_main excubitor_native_common ${ARGN})
    excubitor_configure_target(excubitor_native_test_${name})
    add_test(NAME excubitor.native.${name} COMMAND excubitor_native_test_${name})
    set_tests_properties(excubitor.native.${name} PROPERTIES TIMEOUT 120)
  endfunction()
  # Stage-2 and stage-3 tests: they read native/tests/fixtures (written by scripts/native/make-crypto-fixtures.ts).
  function(excubitor_add_core_test name)
    excubitor_add_test(${name} excubitor_native_core excubitor_native_supervisor excubitor_native_process)
    if(EXCUBITOR_NATIVE_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
      # Resolve the circular static dependencies before SQLite and yaml-cpp.
      set(group "excubitor_native_backend,excubitor_native_supervisor,excubitor_native_process,excubitor_native_core")
      if(name MATCHES "^(supervisor_runner|supervised_collection|offline_cutover)$")
        string(PREPEND group "excubitor_native_supervisor_main,excubitor_native_service_env,")
      elseif(name MATCHES "^(api_router|bootstrap|control_routes|full_backend|log|memory|mesh|mesh_service|monitor|operation_chains|operations|revisor_build|service_chain_routes|settings|vault_routes)$")
        string(PREPEND group "excubitor_native_features,excubitor_native_monitor,excubitor_native_service_env,excubitor_native_chain,")
      endif()
      target_link_libraries(excubitor_native_test_${name} PRIVATE "$<LINK_GROUP:RESCAN,${group}>")
    endif()
    target_include_directories(excubitor_native_test_${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_compile_definitions(excubitor_native_test_${name} PRIVATE
      EXCUBITOR_NATIVE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
  endfunction()
  foreach(test IN ITEMS chain service_node)
    excubitor_add_core_test(${test})
    target_link_libraries(excubitor_native_test_${test} PRIVATE excubitor_native_chain OpenSSL::Crypto)
  endforeach()
  excubitor_add_core_test(service_units)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(excubitor_native_test_service_units PRIVATE "$<LINK_GROUP:RESCAN,excubitor_native_supervisor,excubitor_native_process,excubitor_native_core>")
  endif()
  if(EXCUBITOR_SFPC_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_executable(excubitor_sfpc_caller tests/sfpc_package_test.cpp)
    target_link_libraries(excubitor_sfpc_caller PRIVATE Lapilli::test_main excubitor_native_chain OpenSSL::Crypto)
    target_include_directories(excubitor_sfpc_caller PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    excubitor_configure_target(excubitor_sfpc_caller)
    add_test(NAME excubitor.native.sfpc_package COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/sfpc_package.py" "$<TARGET_FILE_DIR:excubitor-backend>" "$<TARGET_FILE:excubitor_sfpc_caller>")
    set_tests_properties(excubitor.native.sfpc_package PROPERTIES TIMEOUT 180)
    if(EXCUBITOR_SETTINGS_TESTS)
      file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/settings-evidence")
      add_test(NAME excubitor.native.settings_package COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/settings_package.py" "$<TARGET_FILE_DIR:excubitor-backend>"
        "${CMAKE_CURRENT_BINARY_DIR}/settings-evidence")
      add_test(NAME excubitor.native.private_override COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/private_override.py" "$<TARGET_FILE_DIR:excubitor-backend>")
      set_tests_properties(excubitor.native.private_override PROPERTIES TIMEOUT 180)
      add_test(NAME excubitor.native.restricted_mcp COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/restricted_mcp.py" "$<TARGET_FILE_DIR:excubitor-backend>")
      add_test(NAME excubitor.native.settings_scope COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/settings_scope.py" "$<TARGET_FILE_DIR:excubitor-backend>"
        "${CMAKE_CURRENT_BINARY_DIR}/settings-evidence")
      add_test(NAME excubitor.native.concordia_mode COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/concordia_mode.py" "$<TARGET_FILE_DIR:excubitor-backend>")
      add_test(NAME excubitor.native.local_keys COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/local_keys.py" "$<TARGET_FILE_DIR:excubitor-backend>")
      add_test(NAME excubitor.native.concordia_policy COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/concordia_policy.py" "$<TARGET_FILE_DIR:excubitor-backend>")
      set(EXCUBITOR_CR_APPROVAL_DIST "" CACHE PATH "Disposable, pinned Cr approval UI build for the Linux browser test")
      if(EXCUBITOR_CR_APPROVAL_DIST)
        add_test(NAME excubitor.native.owner_receiver COMMAND "${Python3_EXECUTABLE}" -B
          "${CMAKE_CURRENT_SOURCE_DIR}/tests/owner_receiver.py" "$<TARGET_FILE_DIR:excubitor-backend>"
          "${EXCUBITOR_CR_APPROVAL_DIST}")
        set_tests_properties(excubitor.native.owner_receiver PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
      endif()
      set_tests_properties(excubitor.native.concordia_policy excubitor.native.local_keys excubitor.native.concordia_mode
        excubitor.native.settings_package excubitor.native.restricted_mcp
        excubitor.native.settings_scope PROPERTIES TIMEOUT 180)
    endif()
  endif()
  if(EXCUBITOR_SFPC_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_custom_target(excubitor_sfpc_checks DEPENDS excubitor-supervisor excubitor-backend excubitorctl
      excubitor_sfpc_caller excubitor_native_test_chain excubitor_native_test_service_node excubitor_native_test_service_units)
    foreach(test IN ITEMS vault_peer cc_launch native_runtime service_control service_start supervisor_ipc)
      if(NOT EXCUBITOR_NATIVE_TESTS)
        excubitor_add_core_test(${test})
        target_link_libraries(excubitor_native_test_${test} PRIVATE "$<LINK_GROUP:RESCAN,excubitor_native_backend,excubitor_native_supervisor,excubitor_native_process,excubitor_native_core>")
      endif()
      add_dependencies(excubitor_sfpc_checks excubitor_native_test_${test})
    endforeach()
  endif()
endif()

if(EXCUBITOR_NATIVE_TESTS)
  if(WIN32)
    # The fixture starts children with an empty PATH. Place the matching
    # developer package runtimes in the shared test executable directory.
    file(GLOB ssl_test_dlls "${OPENSSL_INCLUDE_DIR}/../bin/libcrypto-*.dll"
                           "${OPENSSL_INCLUDE_DIR}/../bin/libssl-*.dll")
    if(ssl_test_dlls)
      add_custom_command(TARGET excubitor-backend POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${ssl_test_dlls}
                "$<TARGET_FILE_DIR:excubitor-backend>" VERBATIM)
    endif()
  endif()
  excubitor_add_test(log_observation excubitor_native_observation)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(excubitor_native_test_log_observation PRIVATE excubitor_native_backend Lapilli::net)
    target_compile_definitions(excubitor_native_test_log_observation PRIVATE
      EXCUBITOR_NATIVE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
  endif()
  excubitor_add_test(memory_observation excubitor_native_observation)
  target_link_libraries(excubitor_native_test_memory_observation PRIVATE excubitor_native_backend)
  target_compile_definitions(excubitor_native_test_memory_observation PRIVATE
    EXCUBITOR_NATIVE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
  excubitor_add_test(endpoint)
  excubitor_add_test(framer)
  excubitor_add_test(protocol excubitor_native_backend)
  excubitor_add_test(ctl)
  excubitor_add_test(transport)
  excubitor_add_core_test(common)
  excubitor_add_core_test(secrets)
  excubitor_add_core_test(vault)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    excubitor_add_core_test(vault_peer)
  endif()
  excubitor_add_test(mesh_coverage excubitor_native_core)
  target_link_libraries(excubitor_native_test_mesh_coverage PRIVATE excubitor_native_backend excubitor_native_supervisor)
  target_compile_definitions(excubitor_native_test_mesh_coverage PRIVATE EXCUBITOR_NATIVE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
  target_sources(excubitor_native_test_mesh_coverage PRIVATE src/federation/mesh_coverage.cpp)
  target_compile_features(excubitor_native_test_mesh_coverage PRIVATE cxx_std_23)
  target_compile_definitions(excubitor_native_test_mesh_coverage PRIVATE
    EXCUBITOR_MESH_LINKS="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/mesh-links.jsonl"
    EXCUBITOR_MESH_COUNTS="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/mesh-counts.jsonl"
    EXCUBITOR_MESH_GOLDEN="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/mesh-coverage.jsonl")
  excubitor_add_test(vault_metadata excubitor_native_vault_metadata)
  target_link_libraries(excubitor_native_test_vault_metadata PRIVATE excubitor_native_backend excubitor_native_supervisor)
  target_compile_definitions(excubitor_native_test_vault_metadata PRIVATE EXCUBITOR_NATIVE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
  excubitor_add_core_test(catalog)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(excubitor_native_test_catalog PRIVATE excubitor_native_backend)
  endif()
  excubitor_add_core_test(inject)
  excubitor_add_core_test(preflight)
  target_link_libraries(excubitor_native_test_preflight PRIVATE excubitor_native_preflight excubitor_native_backend)
  excubitor_add_core_test(supervisor)
  excubitor_add_core_test(service_control_plan)
  excubitor_add_core_test(cc_launch)
  target_link_libraries(excubitor_native_test_cc_launch PRIVATE excubitor_native_backend)
  target_link_libraries(excubitor_native_test_service_control_plan PRIVATE excubitor_native_backend)
  excubitor_add_core_test(supervisor_ipc)
  option(EXCUBITOR_WRITER_HANDOVER_TEST "Isolated Linux writer handover" OFF)
  if(EXCUBITOR_WRITER_HANDOVER_TEST AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(excubitor_native_test_supervisor_ipc PRIVATE EXCUBITOR_WRITER_HANDOVER_TEST=1)
    target_compile_definitions(excubitor-backend PRIVATE EXCUBITOR_WRITER_HANDOVER_TEST=1)
    target_compile_definitions(excubitor_native_test_supervisor_ipc PRIVATE HANDOVER_EXE="$<TARGET_FILE:excubitor-backend>")
    add_dependencies(excubitor_native_test_supervisor_ipc excubitor-backend)
    target_link_libraries(excubitor_native_test_supervisor_ipc PRIVATE excubitor_native_backend)
  endif()
  excubitor_add_core_test(process)
  target_link_libraries(excubitor_native_test_process PRIVATE excubitor_native_backend)
  excubitor_add_core_test(reconcile)
  excubitor_add_core_test(service_control)
  excubitor_add_core_test(service_start)
  excubitor_add_core_test(service_spawn)
  excubitor_add_core_test(lifecycle)
  excubitor_add_core_test(launch_credential)
  excubitor_add_core_test(adopted_reaper)
  excubitor_add_core_test(control_runtimes)
  excubitor_add_core_test(excubitor_backend)
  excubitor_add_core_test(catalog_runtime)
  excubitor_add_core_test(supervisor_runner)
  excubitor_add_core_test(daily)
  excubitor_add_core_test(daily_scheduler)
  excubitor_add_core_test(native_runtime)
  excubitor_add_core_test(observation_runtime)
  target_sources(excubitor_native_test_observation_runtime PRIVATE src/backend/observation_read.cpp)
  target_link_libraries(excubitor_native_test_observation_runtime PRIVATE excubitor_native_backend excubitor_native_observation)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(excubitor_owner_fixture tests/owner_fixture.cpp)
    target_link_libraries(excubitor_owner_fixture PRIVATE excubitor_native_backend)
    excubitor_configure_target(excubitor_owner_fixture)
    excubitor_add_core_test(owner_transition)
    target_link_libraries(excubitor_native_test_owner_transition PRIVATE excubitor_native_backend)
    target_compile_definitions(excubitor_native_test_owner_transition PRIVATE OWNER_FIXTURE="$<TARGET_FILE:excubitor_owner_fixture>")
    add_dependencies(excubitor_native_test_owner_transition excubitor_owner_fixture)
  endif()
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    excubitor_add_core_test(review_http)
    target_sources(excubitor_native_test_review_http PRIVATE src/backend/offline_reads.cpp)
    target_link_libraries(excubitor_native_test_review_http PRIVATE excubitor_native_backend lapilli_boost)
  endif()
  excubitor_add_core_test(offline_reads)
  target_link_libraries(excubitor_native_test_offline_reads PRIVATE excubitor_native_backend)
  target_sources(excubitor_native_test_offline_reads PRIVATE src/backend/offline_reads.cpp)
  excubitor_add_core_test(mcp_readonly)
  # Deny only. Never use an owner catalog value as a launch default.
  set(owner_catalog "${CMAKE_CURRENT_SOURCE_DIR}/../excubitor.catalog.yaml")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${owner_catalog}")
  include(cmake/OwnerPort.cmake)
  excubitor_owner_port("${owner_catalog}" owner_port)
  add_test(NAME excubitor.native.owner_port COMMAND "${CMAKE_COMMAND}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/owner_port.cmake")
  set_property(SOURCE src/supervisor/excubitor_backend.cpp APPEND PROPERTY COMPILE_DEFINITIONS EXCUBITOR_OWNER_DENY_PORT=${owner_port})
  option(EXCUBITOR_ISOLATED_PORT_READS "Linux private namespace diagnostic build only" OFF)
  if(EXCUBITOR_ISOLATED_PORT_READS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(excubitor-backend PRIVATE EXCUBITOR_ISOLATED_PORT_READS=1 EXCUBITOR_OWNER_DENY_PORT=${owner_port})
    target_compile_definitions(excubitor_native_test_mcp_readonly PRIVATE EXCUBITOR_ISOLATED_PORT_READS=1)
  endif()
  target_link_libraries(excubitor_native_test_mcp_readonly PRIVATE excubitor_native_mcp excubitor_native_backend)
  add_dependencies(excubitor_native_test_mcp_readonly excubitor-backend)
  excubitor_add_test(compute_job_input)
  target_compile_features(excubitor_native_test_compute_job_input PRIVATE cxx_std_23)
  target_compile_definitions(excubitor_native_test_compute_job_input PRIVATE
    EXCUBITOR_NATIVE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
  excubitor_add_core_test(offline_inputs)
  target_compile_features(excubitor_native_test_offline_inputs PRIVATE cxx_std_23)
  target_sources(excubitor_native_test_offline_inputs PRIVATE src/federation/listen_config.cpp src/dnsfilter/domain_rules.cpp src/dnsfilter/endpoint.cpp)
  target_link_libraries(excubitor_native_test_offline_inputs PRIVATE lapilli_boost)
  excubitor_add_core_test(reference_view)
  target_sources(excubitor_native_test_reference_view PRIVATE src/secrets/reference_view.cpp)
  excubitor_add_core_test(health_pass)
  target_link_libraries(excubitor_native_test_health_pass PRIVATE excubitor_native_backend)
  excubitor_add_core_test(remote_mcp)
  target_link_libraries(excubitor_native_test_remote_mcp PRIVATE excubitor_native_remote_mcp)
  excubitor_add_core_test(remote_mcp_cernere)
  target_link_libraries(excubitor_native_test_remote_mcp_cernere PRIVATE excubitor_native_remote_mcp)
  # The restricted mode refuses the control API: the server must not start beside it.
  add_test(NAME excubitor.native.remote_mcp_restricted COMMAND excubitor-remote-mcp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
  set_tests_properties(excubitor.native.remote_mcp_restricted PROPERTIES ENVIRONMENT "EXCUBITOR_RESTRICTED=1"
    PASS_REGULAR_EXPRESSION "does not run in the restricted mode" TIMEOUT 30)
  excubitor_add_core_test(access_jwt)
  if(EXCUBITOR_ISOLATED_PORT_READS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set_property(SOURCE src/backend/access_http.cpp APPEND PROPERTY COMPILE_DEFINITIONS EXCUBITOR_ISOLATED_PORT_READS=1)
    target_compile_definitions(excubitor_native_test_access_jwt PRIVATE EXCUBITOR_ISOLATED_PORT_READS=1)
  endif()
  target_link_libraries(excubitor_native_test_access_jwt PRIVATE excubitor_native_backend lapilli_boost)
  target_compile_features(excubitor_native_test_access_jwt PRIVATE cxx_std_23)
  add_executable(excubitor-backend-fixture src/tools/excubitor_backend_main.cpp)
  target_compile_definitions(excubitor-backend-fixture PRIVATE EXCUBITOR_COLLECTION_FIXTURE=1 EXCUBITOR_OWNER_DENY_PORT=${owner_port})
  target_include_directories(excubitor-backend-fixture PRIVATE tests)
  target_link_libraries(excubitor-backend-fixture PRIVATE excubitor_native_preflight excubitor_native_backend excubitor_native_supervisor)
  excubitor_configure_target(excubitor-backend-fixture)
  excubitor_add_core_test(backend_entry)
  target_link_libraries(excubitor_native_test_backend_entry PRIVATE excubitor_native_backend)
  target_compile_definitions(excubitor_native_test_backend_entry PRIVATE
    EXCUBITOR_OWNER_DENY_PORT=${owner_port}
    FIXTURE_EXE="$<TARGET_FILE:excubitor-backend-fixture>"
    BACKEND_EXE="$<TARGET_FILE:excubitor-backend>")
  add_dependencies(excubitor_native_test_backend_entry excubitor-backend-fixture excubitor-backend )
  option(EXCUBITOR_SUPERVISED_HANDOVER_TEST "Linux direct-child handover lab" OFF)
  if(EXCUBITOR_SUPERVISED_HANDOVER_TEST AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    foreach(target excubitor-supervisor excubitor-backend excubitor_native_test_supervisor_ipc)
      target_compile_definitions(${target} PRIVATE EXCUBITOR_SUPERVISED_HANDOVER_TEST=1)
    endforeach()
    target_link_libraries(excubitor-supervisor PRIVATE excubitor_native_backend)
    target_link_libraries(excubitor_native_test_supervisor_ipc PRIVATE excubitor_native_backend)
    target_compile_definitions(excubitor_native_test_supervisor_ipc PRIVATE SUPERVISOR_LAB="$<TARGET_FILE:excubitor-supervisor>")
    add_dependencies(excubitor_native_test_supervisor_ipc excubitor-supervisor excubitor-backend excubitor-backend-fixture)
  endif()
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    excubitor_add_core_test(service_control_ipc)
    target_sources(excubitor_native_test_service_control_ipc PRIVATE src/backend/service_control_ipc.cpp)
    target_link_libraries(excubitor_native_test_service_control_ipc PRIVATE excubitor_native_backend Lapilli::net)
    option(EXCUBITOR_OFFLINE_DRILL "Private Linux offline migration rehearsal" OFF)
    if(EXCUBITOR_OFFLINE_DRILL)
      if(CMAKE_VERSION VERSION_LESS 3.29)
        message(FATAL_ERROR "Offline rehearsal requires CMake TEST_LAUNCHER support")
      endif()
      excubitor_add_core_test(offline_cutover)
      target_link_libraries(excubitor_native_test_offline_cutover PRIVATE excubitor_native_supervisor_main excubitor_native_backend)
      add_dependencies(excubitor_native_test_offline_cutover excubitor-backend-fixture excubitorctl)
      set_property(TARGET excubitor_native_test_offline_cutover PROPERTY TEST_LAUNCHER
        "/bin/bash;${CMAKE_CURRENT_SOURCE_DIR}/tests/offline_namespace.sh;$<TARGET_FILE:excubitorctl>;$<TARGET_FILE:excubitor-backend-fixture>")
    endif()
    excubitor_add_core_test(supervised_collection)
    target_link_libraries(excubitor_native_test_supervised_collection PRIVATE excubitor_native_supervisor_main excubitor_native_backend)
    target_compile_definitions(excubitor_native_test_supervised_collection PRIVATE
      FIXTURE_EXE="$<TARGET_FILE:excubitor-backend-fixture>"
      BACKEND_EXE="$<TARGET_FILE:excubitor-backend>")
    add_dependencies(excubitor_native_test_supervised_collection excubitor-backend-fixture excubitor-backend )
  endif()
  excubitor_add_core_test(backend_relay)
  foreach(name api_router bootstrap control_routes full_backend log memory mesh mesh_service monitor operation_chains operations revisor_build service_chain_routes settings vault_routes)
    excubitor_add_core_test(${name})
    target_link_libraries(excubitor_native_test_${name} PRIVATE excubitor_native_features)
  endforeach()
  excubitor_add_core_test(backend_db)
  target_link_libraries(excubitor_native_test_backend_db PRIVATE excubitor_native_backend)
  excubitor_add_core_test(catalog_watch)
  target_link_libraries(excubitor_native_test_catalog_watch PRIVATE excubitor_native_backend)
  target_link_libraries(excubitor_native_test_backend_relay PRIVATE excubitor_native_backend excubitor_native_supervisor)
  target_link_libraries(excubitor_native_test_supervisor_runner PRIVATE excubitor_native_supervisor_main)
  target_compile_definitions(excubitor_native_test_service_spawn PRIVATE EXCUBITOR_EX_NATIVE_EXE="$<TARGET_FILE:ex-native>")
  add_dependencies(excubitor_native_test_service_spawn ex-native)
  add_executable(excubitor-ipc-echo tests/parity/ipc_echo_server.cpp)
  target_link_libraries(excubitor-ipc-echo PRIVATE excubitor_native_supervisor)
  excubitor_configure_target(excubitor-ipc-echo)
  add_test(NAME excubitor.native.ex_native_version COMMAND ex-native version)
  set_tests_properties(excubitor.native.ex_native_version PROPERTIES
    PASS_REGULAR_EXPRESSION "\"sqlite\":\"3\\.47\\.2\".*\"yaml_cpp\":\"ok\"")
endif()


if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set_target_properties(excubitor-backend PROPERTIES INSTALL_RPATH "$ORIGIN")
  install(TARGETS lorica_contracts LIBRARY DESTINATION bin COMPONENT excubitor NAMELINK_SKIP)
endif()
install(TARGETS excubitor-supervisor excubitor-backend excubitorctl excubitor-remote-mcp RUNTIME DESTINATION bin COMPONENT excubitor)
if(EXCUBITOR_NATIVE_TESTS)
  add_executable(excubitor-guest-check EXCLUDE_FROM_ALL tests/guest_smoke.cpp)
  target_compile_definitions(excubitor-guest-check PRIVATE EXCUBITOR_OWNER_DENY_PORT=${owner_port})
  target_link_libraries(excubitor-guest-check PRIVATE excubitor_native_backend excubitor_native_supervisor)
  excubitor_configure_target(excubitor-guest-check)
endif()

if(WIN32)
  add_executable(excubitor-hidden-launcher WIN32 src/tools/task_launcher.cpp)
  target_link_libraries(excubitor-hidden-launcher PRIVATE excubitor_native_supervisor_main shell32)
  target_compile_features(excubitor-hidden-launcher PRIVATE cxx_std_23)
  excubitor_configure_target(excubitor-hidden-launcher)
  install(TARGETS excubitor-hidden-launcher RUNTIME DESTINATION bin)
endif()

# Keep the checkout updater separate from signed parent artifacts.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TARGET excubitor_sfpc_checks)
  add_library(excubitor_checkout_update STATIC
    src/update/apply.cpp src/update/steps.cpp src/update/work_slots.cpp)
  excubitor_configure_target(excubitor_checkout_update)
  target_link_libraries(excubitor_checkout_update PUBLIC excubitor_native_process excubitor_native_core)
  excubitor_add_test(update excubitor_checkout_update)
  target_include_directories(excubitor_native_test_update PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
  target_link_libraries(excubitor_native_test_update PRIVATE "$<LINK_GROUP:RESCAN,excubitor_native_backend,excubitor_native_supervisor,excubitor_native_process,excubitor_native_core>")
  add_dependencies(excubitor_sfpc_checks excubitor_native_test_update)
endif()

option(EXCUBITOR_PARENT_UPDATE "Opt in to local receipt of signed Concordia parent packages" OFF)
if(EXCUBITOR_PARENT_UPDATE AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(LibArchive REQUIRED)
  target_compile_definitions(excubitorctl PRIVATE EXCUBITOR_PARENT_UPDATE)
  target_sources(excubitorctl PRIVATE src/update/parent.cpp)
  target_link_libraries(excubitorctl PRIVATE LibArchive::LibArchive Lapilli::net OpenSSL::Crypto)
endif()
if(EXCUBITOR_PARENT_UPDATE AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TARGET excubitor_sfpc_checks)
  add_executable(excubitor_parent_probe tests/parent_probe.cpp)
  target_link_libraries(excubitor_parent_probe PRIVATE excubitor_native_core)
  add_dependencies(excubitor_sfpc_checks excubitor_parent_probe)
  add_test(NAME excubitor.native.parent_update COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/parent_update.py" "$<TARGET_FILE_DIR:excubitorctl>" "$<TARGET_FILE:excubitor_parent_probe>")
  set_tests_properties(excubitor.native.parent_update PROPERTIES TIMEOUT 180)
endif()
