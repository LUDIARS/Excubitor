// Domain: local-control
// The local-control IPC endpoint (src/local-control/endpoint.ts):
//   EXCUBITOR_CONTROL_ENDPOINT when set; on Windows the named pipe
//   \\.\pipe\excubitor-control-v1-<first 16 hex of sha256(lower(account) \0 lower(service))>;
//   elsewhere <XDG_RUNTIME_DIR or os.tmpdir()>/excubitor-control-v1-<uid>.sock.
#pragma once

#include "common/env.hpp"

#include <string>
#include <string_view>

namespace excubitor::local_control {

inline constexpr std::string_view kWindowsPipePrefix = "\\\\.\\pipe\\excubitor-control-v1";

/** The endpoint for this platform. */
std::string endpoint(const env::Reader& reader, long uid);

/** The Windows pipe name for `account` ("DOMAIN\\user", or "uid-<n>") and the service name. */
std::string windows_pipe_name(std::string_view account, std::string_view service);
/** "DOMAIN\\user" from USERDOMAIN and USERNAME (falling back to USER), or "uid-<uid>". */
std::string windows_account(const env::Reader& reader, long uid);
/** EXCUBITOR_SERVICE_NAME trimmed, or `fallback` when unset or blank. */
std::string service_name(const env::Reader& reader, std::string_view fallback);

bool is_windows_named_pipe(std::string_view endpoint) noexcept;

} // namespace excubitor::local_control
