# Excubitor native (C++): the C++ port of Excubitor's core, built beside the Node version.
# Migration plan: spec/plan/native-migration.md. Stage 1 ships excubitorctl; ex-native is the
# shared parts (catalog, env, secrets) of stage 2.
#
# Targets:
#   excubitor_native_common   endpoint / protocol / client / activation / excubitorctl logic (static)
#   excubitorctl              the local-control CLI (same arguments, output and exit codes as the Node CLI)
#   excubitor_native_core     catalog / config.enc / Vault / child env (stage 2, read side)
#   ex-native                 `version`, `dump catalog`, `dump env`, `debug yaml`
#   excubitor-supervisor      the local-control supervisor (dist/service-runner.js), also `breakaway-launch`
#   excubitor_native_test_*   unit tests (ctest)
cmake_minimum_required(VERSION 3.24)
project(ExcubitorNative VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(EXCUBITOR_NATIVE_TESTS "Build the Excubitor native tests" ON)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/ExcubitorNativeDependencies.cmake")
# MSVC 19.52 or newer: ISO /std:c++23 instead of /std:c++latest (a Lorica macro).
if(COMMAND lorica_use_iso_cxx23)
  lorica_use_iso_cxx23()
endif()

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
  src/common/text_scan.cpp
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

# Stage 2: catalog, config.enc, Vault, child environment (settings.cpp writes config.enc, in the backend library).
add_library(excubitor_native_core STATIC
  src/common/iso_datetime.cpp
  src/common/js_object.cpp
  src/common/file_digest.cpp
  src/common/shared_library.cpp
  src/common/temp_folder.cpp
  src/common/private_file.cpp
  src/common/node_base64.cpp
  src/common/node_path.cpp
  src/secrets/cipher.cpp
  src/secrets/key_store.cpp
  src/secrets/config_paths.cpp
  src/secrets/master_key.cpp
  src/secrets/encrypted_blob.cpp
  src/secrets/config_store.cpp
  src/secrets/domain_root.cpp
  src/secrets/agent_token.cpp
  src/secrets/service_agent_token.cpp
  src/vault/vault_doc.cpp
  src/vault/vault.cpp
  src/vault/vault_inject.cpp
  src/catalog/yaml_js.cpp
  src/catalog/zod.cpp
  src/catalog/catalog_schema.cpp
  src/catalog/roots.cpp
  src/catalog/fragment_trust.cpp
  src/catalog/fragments.cpp
  src/catalog/loader.cpp
  src/catalog/editor.cpp
  src/catalog/root_catalog.cpp
  src/process/topology.cpp
  src/process/git_head.cpp
  src/process/service_version.cpp
  src/process/inject.cpp
  src/dump/dump.cpp)
target_include_directories(excubitor_native_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_core PUBLIC excubitor_native_common yaml-cpp::yaml-cpp OpenSSL::Crypto)
if(WIN32)
  target_link_libraries(excubitor_native_core PUBLIC crypt32)
endif()
excubitor_configure_target(excubitor_native_core)

# Stage 3b: process identity, listeners and adoption primitives (src/process/ in Node);
# 3c-2a: the start-side building blocks (launch plan, port guard, env check, logs, build);
# 3c-2b: starting the process (windowless console, job breakaway through WMI and the launcher).
add_library(excubitor_native_process STATIC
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
  src/process/port_guard.cpp
  src/process/startup_env.cpp
  src/process/line_child.cpp
  src/process/piped_child.cpp
  src/monitor/periodic.cpp
  src/process/process_log.cpp
  src/process/shell_run.cpp
  src/process/exec_capture.cpp
  src/process/git_lock_recovery.cpp
  src/process/build.cpp
  src/process/service_spawn.cpp
  src/process/breakaway.cpp
  src/process/lifecycle.cpp
  src/process/launch_credential.cpp
  src/db/sqlite.cpp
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
  src/supervisor/request.cpp
  src/supervisor/response.cpp
  src/supervisor/target_queue.cpp
  src/supervisor/state_store.cpp
  src/supervisor/deploy_notice.cpp
  src/supervisor/dispatcher.cpp
  src/supervisor/emergency.cpp
  src/supervisor/compose_control.cpp
  src/supervisor/android_control.cpp
  src/supervisor/service_executor.cpp
  src/supervisor/unit_log.cpp
  src/supervisor/unit_operations.cpp
  src/supervisor/unit_store.cpp
  src/supervisor/adopted_reaper.cpp
  src/supervisor/loopback_http.cpp
  src/supervisor/excubitor_backend.cpp
  src/supervisor/launch.cpp
  src/supervisor/preflight.cpp
  src/supervisor/service_env.cpp
  src/supervisor/catalog_runtime.cpp
  src/supervisor/service_runner_args.cpp
  src/supervisor/supervisor_log.cpp
  src/supervisor/supervisor_version.cpp
  src/daily/daily_command.cpp
  src/daily/discord_queue.cpp
  src/daily/daily_store.cpp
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

# Stage 5g: this node and the others (src/federation/, src/vault/vault-inject.ts in Node). The supervisor
# needs it to start services on a site PC, whose Vault values come from the head office.
add_library(excubitor_native_mesh STATIC
  src/federation/mesh_claims.cpp
  src/federation/mesh_client.cpp
  src/federation/mesh_node.cpp
  src/federation/mesh_policy.cpp
  src/federation/mesh_proof.cpp
  src/federation/peer_store.cpp
  src/vault/vault_source.cpp)
target_include_directories(excubitor_native_mesh PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_mesh PUBLIC excubitor_native_supervisor excubitor_native_common excubitor_native_core excubitor_native_process Lapilli::net OpenSSL::Crypto)
excubitor_configure_target(excubitor_native_mesh)

# Stage 3d-2b: the supervisor put together (Lapilli::net for Cernere's launch credential over HTTPS)
# and its executable, which is also the job-breakaway launcher (`excubitor-supervisor breakaway-launch`).
add_library(excubitor_native_supervisor_main STATIC src/supervisor/local_control_supervisor.cpp)
target_link_libraries(excubitor_native_supervisor_main PUBLIC excubitor_native_mesh excubitor_native_supervisor Lapilli::net)
excubitor_configure_target(excubitor_native_supervisor_main)

add_executable(excubitor-supervisor src/tools/excubitor_supervisor_main.cpp)
target_link_libraries(excubitor-supervisor PRIVATE excubitor_native_supervisor_main)
excubitor_configure_target(excubitor-supervisor)

# Stage 5b: the watching half (src/scanner/, src/process-snapshot/, src/docker/ in Node).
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
target_link_libraries(excubitor_native_monitor PUBLIC excubitor_native_supervisor excubitor_native_common excubitor_native_core excubitor_native_process Lapilli::net)
excubitor_configure_target(excubitor_native_monitor)

# Stage 4a: excubitor-backend.exe on 17332, relaying what C++ does not answer yet to the Node backend.
# The listener that passes requests on: the public entrance (5h) and the viewer worker (5i).
add_library(excubitor_native_proxy STATIC
  src/common/http_head.cpp
  src/common/reverse_proxy.cpp
  src/common/static_files.cpp)
target_include_directories(excubitor_native_proxy PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_proxy PUBLIC excubitor_native_common Lapilli::net PRIVATE lapilli_boost OpenSSL::SSL)
excubitor_configure_target(excubitor_native_proxy)

# Stage 5i: the combined viewer, a program of its own; the management process only writes its list.
add_library(excubitor_native_viewer STATIC
  src/viewer/headers.cpp
  src/viewer/manifest.cpp
  src/viewer/rewrite.cpp
  src/viewer/target.cpp
  src/viewer/worker.cpp)
target_include_directories(excubitor_native_viewer PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_viewer PUBLIC excubitor_native_proxy excubitor_native_core excubitor_native_process Lapilli::net PRIVATE lapilli_boost)
excubitor_configure_target(excubitor_native_viewer)

add_executable(excubitor-viewer src/tools/excubitor_viewer_main.cpp)
target_link_libraries(excubitor-viewer PRIVATE excubitor_native_viewer)
excubitor_configure_target(excubitor-viewer)

# One attempt of Concordia's session-run ledger: claim, run a listed product, clean up, tell the result (spec/feature/session-runner.md).
add_library(excubitor_native_session_run STATIC
  src/session_run/branch_door.cpp
  src/session_run/branch_git.cpp
  src/session_run/cc_client.cpp
  src/session_run/plan.cpp
  src/session_run/product_posix.cpp
  src/session_run/product_windows.cpp
  src/session_run/runner.cpp
  src/session_run/session_task.cpp)
target_include_directories(excubitor_native_session_run PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_session_run PUBLIC excubitor_native_common excubitor_native_core Lapilli::net)
excubitor_configure_target(excubitor_native_session_run)

add_executable(excubitor-session-runner src/tools/excubitor_session_runner_main.cpp)
target_link_libraries(excubitor-session-runner PRIVATE excubitor_native_session_run)
excubitor_configure_target(excubitor-session-runner)

# A product for it: the session's own Claude does the work, over a folder.
add_executable(excubitor-session-task src/tools/excubitor_session_task_main.cpp)
target_link_libraries(excubitor-session-task PRIVATE excubitor_native_session_run)
excubitor_configure_target(excubitor-session-task)

# The chains other services and the screens ask for (AIFormat protocol/stateful-process-chain.md).
add_library(excubitor_native_chain STATIC
  src/chain/capabilities.cpp
  src/chain/chain_work.cpp
  src/chain/execution_store.cpp
  src/chain/held_files.cpp
  src/chain/http_chains.cpp
  src/chain/ledger.cpp
  src/chain/ledger_lock.cpp
  src/chain/node_chains.cpp
  src/chain/own_contract.cpp
  src/chain/step_units.cpp
  src/chain/own_work.cpp
  src/chain/service_chains.cpp
  src/chain/service_contract.cpp
  src/chain/service_executions.cpp
  src/chain/service_launch.cpp
  src/chain/service_lifecycle.cpp
  src/chain/service_node.cpp)
target_include_directories(excubitor_native_chain PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_chain PUBLIC excubitor_native_common excubitor_native_core excubitor_native_process portus::portus Celeritas::celeritas)
excubitor_configure_target(excubitor_native_chain)

# Stage 5i: SSH for the terminal page.
add_library(excubitor_native_terminal STATIC
  src/terminal/credentials.cpp
  src/terminal/profiles.cpp
  src/terminal/ssh.cpp)
target_include_directories(excubitor_native_terminal PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_terminal PUBLIC excubitor_native_common excubitor_native_core PRIVATE excubitor_native_defense libssh2_static lapilli_boost)
excubitor_configure_target(excubitor_native_terminal)

# Stage 5h: what guards this machine (src/netwatch, src/dnsfilter and the parts that go with them).
add_library(excubitor_native_defense STATIC
  src/cf_tunnel/cloudflare.cpp
  src/cf_tunnel/plans.cpp
  src/dnsfilter/dns_filter.cpp
  src/dnsfilter/message.cpp
  src/dnsfilter/rules.cpp
  src/dnsfilter/server.cpp
  src/dnsfilter/settings.cpp
  src/intrusion/access_log.cpp
  src/intrusion/config.cpp
  src/intrusion/detection.cpp
  src/intrusion/gateway.cpp
  src/intrusion/messages.cpp
  src/intrusion/monitor.cpp
  src/intrusion/origins.cpp
  src/intrusion/request_filter.cpp
  src/intrusion/runtime.cpp
  src/intrusion/store.cpp
  src/intrusion/tunnel_rules.cpp
  src/netwatch/address.cpp
  src/netwatch/attribution.cpp
  src/netwatch/blocks.cpp
  src/netwatch/capture.cpp
  src/netwatch/destinations.cpp
  src/netwatch/entry_file.cpp
  src/netwatch/list_view.cpp
  src/netwatch/netwatch.cpp
  src/netwatch/observation.cpp
  src/netwatch/settings.cpp
  src/security_defense/baseline.cpp
  src/security_defense/config.cpp
  src/security_defense/defense.cpp
  src/security_defense/host_observer.cpp
  src/security_defense/inventory.cpp
  src/security_defense/report.cpp
  src/security_defense/request_policy.cpp
  src/security_defense/store.cpp
  src/security_reports/reports.cpp)
target_include_directories(excubitor_native_defense PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_defense PUBLIC excubitor_native_proxy excubitor_native_monitor excubitor_native_common excubitor_native_core excubitor_native_process Lapilli::net PRIVATE lapilli_boost OpenSSL::SSL)
excubitor_configure_target(excubitor_native_defense)

# Stage 6a: the MCP server, over HTTP in the backend and over stdio in ex-native.
# Stage 6f: the databases this PC runs itself (Postgres, Garnet), what starts a program with secrets, and their commands.
add_library(excubitor_native_clusters STATIC
  src/cli/cluster_commands.cpp
  src/garnet/server.cpp
  src/garnet/setup.cpp
  src/garnet/users.cpp
  src/local_postgres/archive.cpp
  src/local_postgres/cluster.cpp
  src/local_postgres/credentials.cpp
  src/local_postgres/roles.cpp
  src/local_postgres/runners.cpp
  src/local_postgres/setup.cpp
  src/local_postgres/windows_service.cpp
  src/pg_backup/admin.cpp
  src/pg_backup/format.cpp
  src/pg_backup/job.cpp
  src/pg_backup/policy.cpp
  src/pg_backup/postgres.cpp
  src/pg_backup/store.cpp
  src/pg_backup/transfer.cpp
  src/secret_launcher/launch.cpp
  src/secret_launcher/private_dir.cpp
  src/secret_launcher/redactor.cpp
  src/secret_launcher/secret_file.cpp
  src/test_clusters/pg_test.cpp
  src/test_clusters/setup.cpp)
target_include_directories(excubitor_native_clusters PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_clusters PUBLIC excubitor_native_core excubitor_native_process excubitor_native_common Lapilli::net lapilli_boost OpenSSL::Crypto)
excubitor_configure_target(excubitor_native_clusters)

# Stage 6g: the distributions of releases/*.yaml and the administrator's commands.
add_library(excubitor_native_admin STATIC
  src/cli/admin_commands.cpp
  src/release/build.cpp
  src/release/launcher.cpp
  src/release/manifest.cpp
  src/update/checkout.cpp)
target_include_directories(excubitor_native_admin PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_admin PUBLIC excubitor_native_mesh excubitor_native_core excubitor_native_process excubitor_native_common OpenSSL::Crypto)
excubitor_configure_target(excubitor_native_admin)

# Stage 6g: the jobs a scheduled task runs (`ex-native ergo-watch`, `ex-native package-audit`).
add_library(excubitor_native_watch STATIC
  src/cli/watch_commands.cpp
  src/notify/discord_messages.cpp
  src/secrets/settings.cpp
  src/update/ergo_watch/delivery.cpp
  src/update/ergo_watch/documents.cpp
  src/update/ergo_watch/job.cpp
  src/update/ergo_watch/messages.cpp
  src/update/ergo_watch/redact.cpp
  src/update/package_audit/audit.cpp
  src/update/package_audit/format.cpp
  src/update/package_audit/npm.cpp
  src/update/package_audit/release_notes.cpp
  src/update/package_audit/updates.cpp)
target_include_directories(excubitor_native_watch PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_watch PUBLIC excubitor_native_admin excubitor_native_supervisor Lapilli::net)
excubitor_configure_target(excubitor_native_watch)

add_library(excubitor_native_mcp STATIC
  src/mcp/arguments.cpp
  src/mcp/mcp_json.cpp
  src/mcp/protocol.cpp
  src/mcp/tool_list.cpp
  src/mcp/tools.cpp)
target_include_directories(excubitor_native_mcp PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_mcp PUBLIC excubitor_native_common Lapilli::net)
excubitor_configure_target(excubitor_native_mcp)

add_library(excubitor_native_backend STATIC
  src/auto_fix/claude_cli.cpp
  src/aws_compute/aws_protocol.cpp
  src/aws_compute/aws_xml.cpp
  src/aws_compute/credentials.cpp
  src/aws_compute/ec2.cpp
  src/aws_compute/fargate.cpp
  src/aws_compute/job_chains.cpp
  src/aws_compute/job_journal.cpp
  src/aws_compute/target_schema.cpp
  src/aws_compute/worker.cpp
  src/backend/aws_compute_routes.cpp
  src/backend/cluster_routes.cpp
  src/backend/release_routes.cpp
  src/backend/colab_routes.cpp
  src/colab/cli.cpp
  src/colab/files.cpp
  src/colab/journal.cpp
  src/colab/peer_chains.cpp
  src/colab/protocol.cpp
  src/colab/runner.cpp
  src/auto_fix/concordia_dispatch.cpp
  src/auto_fix/prompts.cpp
  src/auto_fix/repair_runner.cpp
  src/backend/auto_fix_routes.cpp
  src/backend/api_router.cpp
  src/backend/boot_mode.cpp
  src/backend/build_version.cpp
  src/backend/cf_tunnel_routes.cpp
  src/backend/config_routes.cpp
  src/backend/control_routes.cpp
  src/backend/discovery.cpp
  src/backend/federation_routes.cpp
  src/backend/health_cache.cpp
  src/backend/guards.cpp
  src/backend/http_relay.cpp
  src/backend/hub_routes.cpp
  src/backend/intrusion_routes.cpp
  src/backend/launch_routes.cpp
  src/backend/log_routes.cpp
  src/backend/mcp_routes.cpp
  src/backend/memory_routes.cpp
  src/backend/netwatch_routes.cpp
  src/backend/operation_routes.cpp
  src/backend/node_child.cpp
  src/backend/project_view.cpp
  src/backend/retention_loop.cpp
  src/backend/review_routes.cpp
  src/backend/catalog_state.cpp
  src/backend/chain_routes.cpp
  src/backend/catalog_watch.cpp
  src/backend/service_routes.cpp
  src/backend/system_routes.cpp
  src/backend/terminal_routes.cpp
  src/backend/update_routes.cpp
  src/backend/vault_routes.cpp
  src/vault/secret_chains.cpp
  src/bootstrap/bootstrap.cpp
  src/federation/alerts.cpp
  src/federation/health_payload.cpp
  src/federation/inbound_auth.cpp
  src/federation/listen_config.cpp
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
  src/revisor_build/dispatch_chains.cpp
  src/revisor_build/exchange.cpp
  src/revisor_build/executor.cpp
  src/revisor_build/receive.cpp
  src/revisor_build/site_builds.cpp
  src/update/apply.cpp
  src/update/steps.cpp
  src/update/work_slots.cpp
  src/security/browser_allowlist.cpp
  src/security/cf_access_jwt.cpp)
target_include_directories(excubitor_native_backend PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_backend PUBLIC excubitor_native_chain excubitor_native_watch excubitor_native_admin excubitor_native_clusters excubitor_native_defense excubitor_native_mcp excubitor_native_terminal excubitor_native_viewer excubitor_native_mesh excubitor_native_monitor excubitor_native_supervisor excubitor_native_common excubitor_native_core excubitor_native_process Lapilli::one_shot Lapilli::net lapilli_boost OpenSSL::SSL ${CMAKE_DL_LIBS})
if(WIN32)
  target_link_libraries(excubitor_native_backend PUBLIC ws2_32)
endif()
excubitor_configure_target(excubitor_native_backend)

add_executable(excubitor-backend src/tools/excubitor_backend_main.cpp)
target_link_libraries(excubitor-backend PRIVATE excubitor_native_backend excubitor_native_supervisor)
excubitor_configure_target(excubitor-backend)

# Stage 6b: the MCP server Duet reaches from outside, a program of its own like the viewer.
add_library(excubitor_native_remote_mcp STATIC
  src/remote_mcp/app.cpp
  src/remote_mcp/config.cpp
  src/remote_mcp/pending.cpp
  src/remote_mcp/policy.cpp
  src/remote_mcp/token_store.cpp
  src/remote_mcp/tools.cpp)
target_include_directories(excubitor_native_remote_mcp PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(excubitor_native_remote_mcp PUBLIC excubitor_native_backend excubitor_native_mcp)
excubitor_configure_target(excubitor_native_remote_mcp)

add_executable(excubitor-remote-mcp src/tools/excubitor_remote_mcp_main.cpp)
target_link_libraries(excubitor-remote-mcp PRIVATE excubitor_native_remote_mcp)
excubitor_configure_target(excubitor-remote-mcp)

add_executable(excubitorctl src/tools/excubitorctl_main.cpp)
target_link_libraries(excubitorctl PRIVATE excubitor_native_common)
excubitor_configure_target(excubitorctl)

add_executable(ex-native src/tools/ex_native_main.cpp)
target_link_libraries(ex-native PRIVATE excubitor_native_watch excubitor_native_admin excubitor_native_clusters excubitor_native_mcp excubitor_native_core excubitor_native_process excubitor_sqlite)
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
  # Stage-2 and stage-3 tests: they read native/tests/fixtures (written by scripts/native/make-crypto-fixtures.ts).
  function(excubitor_add_core_test name)
    excubitor_add_test(${name} excubitor_native_core excubitor_native_supervisor excubitor_native_process)
    target_include_directories(excubitor_native_test_${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_compile_definitions(excubitor_native_test_${name} PRIVATE
      EXCUBITOR_NATIVE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
  endfunction()
  excubitor_add_test(endpoint)
  excubitor_add_test(framer)
  excubitor_add_test(protocol)
  excubitor_add_test(ctl)
  excubitor_add_test(transport)
  excubitor_add_core_test(common)
  excubitor_add_core_test(secrets)
  excubitor_add_core_test(vault)
  excubitor_add_core_test(catalog)
  excubitor_add_core_test(inject)
  excubitor_add_core_test(supervisor)
  excubitor_add_core_test(supervisor_ipc)
  excubitor_add_core_test(process)
  excubitor_add_core_test(reconcile)
  excubitor_add_core_test(service_control)
  excubitor_add_core_test(service_start)
  excubitor_add_core_test(service_spawn)
  excubitor_add_core_test(lifecycle)
  excubitor_add_core_test(service_units)
  excubitor_add_core_test(launch_credential)
  excubitor_add_core_test(adopted_reaper)
  excubitor_add_core_test(control_runtimes)
  excubitor_add_core_test(excubitor_backend)
  excubitor_add_core_test(catalog_runtime)
  excubitor_add_core_test(supervisor_runner)
  excubitor_add_core_test(daily)
  excubitor_add_core_test(daily_scheduler)
  excubitor_add_core_test(native_runtime)
  excubitor_add_core_test(backend_relay)
  excubitor_add_core_test(monitor)
  target_link_libraries(excubitor_native_test_monitor PRIVATE excubitor_native_backend)
  excubitor_add_core_test(control_routes)
  target_link_libraries(excubitor_native_test_control_routes PRIVATE excubitor_native_backend)
  excubitor_add_core_test(log)
  target_link_libraries(excubitor_native_test_log PRIVATE excubitor_native_backend)
  target_compile_definitions(excubitor_native_test_log PRIVATE EXCUBITOR_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/..")
  excubitor_add_core_test(settings)
  target_link_libraries(excubitor_native_test_settings PRIVATE excubitor_native_backend)
  excubitor_add_core_test(secret_chains)
  target_link_libraries(excubitor_native_test_secret_chains PRIVATE excubitor_native_backend OpenSSL::Crypto)
  excubitor_add_core_test(vault_routes)
  target_link_libraries(excubitor_native_test_vault_routes PRIVATE excubitor_native_backend)
  excubitor_add_core_test(mesh)
  target_link_libraries(excubitor_native_test_mesh PRIVATE excubitor_native_mesh)
  excubitor_add_core_test(mesh_service)
  target_link_libraries(excubitor_native_test_mesh_service PRIVATE excubitor_native_backend)
  excubitor_add_core_test(operations)
  target_link_libraries(excubitor_native_test_operations PRIVATE excubitor_native_backend)
  excubitor_add_core_test(operation_chains)
  target_link_libraries(excubitor_native_test_operation_chains PRIVATE excubitor_native_backend)
  excubitor_add_core_test(bootstrap)
  target_link_libraries(excubitor_native_test_bootstrap PRIVATE excubitor_native_backend)
  excubitor_add_core_test(revisor_build)
  target_link_libraries(excubitor_native_test_revisor_build PRIVATE excubitor_native_backend)
  excubitor_add_core_test(cf_tunnel)
  target_link_libraries(excubitor_native_test_cf_tunnel PRIVATE excubitor_native_backend)
  excubitor_add_core_test(intrusion)
  target_link_libraries(excubitor_native_test_intrusion PRIVATE excubitor_native_backend)
  excubitor_add_core_test(security_defense)
  target_link_libraries(excubitor_native_test_security_defense PRIVATE excubitor_native_backend)
  excubitor_add_core_test(netwatch)
  target_link_libraries(excubitor_native_test_netwatch PRIVATE excubitor_native_defense)
  excubitor_add_core_test(dns_filter)
  target_link_libraries(excubitor_native_test_dns_filter PRIVATE excubitor_native_defense lapilli_boost)
  excubitor_add_core_test(session_run)
  target_link_libraries(excubitor_native_test_session_run PRIVATE excubitor_native_session_run excubitor_native_supervisor)
  excubitor_add_core_test(session_run_branch)
  target_link_libraries(excubitor_native_test_session_run_branch PRIVATE excubitor_native_session_run)
  excubitor_add_core_test(session_task)
  target_link_libraries(excubitor_native_test_session_task PRIVATE excubitor_native_session_run)
  excubitor_add_core_test(memory)
  target_link_libraries(excubitor_native_test_memory PRIVATE excubitor_native_backend)
  excubitor_add_core_test(update)
  target_link_libraries(excubitor_native_test_update PRIVATE excubitor_native_backend)
  excubitor_add_core_test(security)
  target_link_libraries(excubitor_native_test_security PRIVATE excubitor_native_backend)
  excubitor_add_core_test(api_router)
  target_link_libraries(excubitor_native_test_api_router PRIVATE excubitor_native_backend)
  excubitor_add_core_test(backend_boot)
  target_link_libraries(excubitor_native_test_backend_boot PRIVATE excubitor_native_backend)
  excubitor_add_core_test(backend_db)
  target_link_libraries(excubitor_native_test_backend_db PRIVATE excubitor_native_backend)
  excubitor_add_core_test(viewer)
  target_link_libraries(excubitor_native_test_viewer PRIVATE excubitor_native_viewer lapilli_boost)
  excubitor_add_core_test(mcp)
  target_link_libraries(excubitor_native_test_mcp PRIVATE excubitor_native_backend)
  excubitor_add_core_test(auto_fix)
  target_link_libraries(excubitor_native_test_auto_fix PRIVATE excubitor_native_backend)
  excubitor_add_core_test(aws_compute)
  target_link_libraries(excubitor_native_test_aws_compute PRIVATE excubitor_native_backend)
  excubitor_add_core_test(colab)
  target_link_libraries(excubitor_native_test_colab PRIVATE excubitor_native_backend)
  excubitor_add_core_test(clusters)
  target_link_libraries(excubitor_native_test_clusters PRIVATE excubitor_native_backend)
  excubitor_add_core_test(pg_backup)
  target_link_libraries(excubitor_native_test_pg_backup PRIVATE excubitor_native_backend)
  excubitor_add_core_test(release)
  target_link_libraries(excubitor_native_test_release PRIVATE excubitor_native_backend)
  excubitor_add_core_test(watch)
  target_link_libraries(excubitor_native_test_watch PRIVATE excubitor_native_watch)
  excubitor_add_core_test(remote_mcp)
  target_link_libraries(excubitor_native_test_remote_mcp PRIVATE excubitor_native_remote_mcp)
  excubitor_add_core_test(chain)
  target_link_libraries(excubitor_native_test_chain PRIVATE excubitor_native_chain)
  excubitor_add_core_test(service_chain_routes)
  target_link_libraries(excubitor_native_test_service_chain_routes PRIVATE excubitor_native_backend)
  excubitor_add_core_test(site_link)
  target_link_libraries(excubitor_native_test_site_link PRIVATE excubitor_native_backend OpenSSL::Crypto)
  excubitor_add_core_test(compute_chains)
  target_link_libraries(excubitor_native_test_compute_chains PRIVATE excubitor_native_backend OpenSSL::Crypto)
  excubitor_add_core_test(service_node)
  target_link_libraries(excubitor_native_test_service_node PRIVATE excubitor_native_chain OpenSSL::Crypto)
  excubitor_add_core_test(terminal)
  target_link_libraries(excubitor_native_test_terminal PRIVATE excubitor_native_backend)
  excubitor_add_core_test(catalog_watch)
  target_link_libraries(excubitor_native_test_catalog_watch PRIVATE excubitor_native_backend)
  target_link_libraries(excubitor_native_test_backend_relay PRIVATE excubitor_native_backend)
  target_link_libraries(excubitor_native_test_supervisor_runner PRIVATE excubitor_native_supervisor_main)
  target_compile_definitions(excubitor_native_test_service_spawn PRIVATE EXCUBITOR_EX_NATIVE_EXE="$<TARGET_FILE:ex-native>")
  add_dependencies(excubitor_native_test_service_spawn ex-native)
  # supervisor-ipc-parity.mjs drives this against the Node LocalControlServer.
  add_executable(excubitor-ipc-echo tests/parity/ipc_echo_server.cpp)
  target_link_libraries(excubitor-ipc-echo PRIVATE excubitor_native_supervisor)
  excubitor_configure_target(excubitor-ipc-echo)
  # Concordia's side drives this in the joint test of spec/interface/service-execute.md.
  add_executable(excubitor-service-probe tests/parity/service_node_probe.cpp)
  target_include_directories(excubitor-service-probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
  target_link_libraries(excubitor-service-probe PRIVATE excubitor_native_chain OpenSSL::Crypto)
  excubitor_configure_target(excubitor-service-probe)
  add_test(NAME excubitor.native.ex_native_version COMMAND ex-native version)
  set_tests_properties(excubitor.native.ex_native_version PROPERTIES
    PASS_REGULAR_EXPRESSION "\"sqlite\":\"3\\.47\\.2\".*\"yaml_cpp\":\"ok\"")
endif()
