// Domain: local-control
// requestLocalControl() (src/local-control/client.ts): build and validate the request, exchange
// one line, validate the response and check that it answers this operation.
#pragma once

#include "common/env.hpp"
#include "local_control/protocol.hpp"

#include <chrono>
#include <functional>
#include <optional>
#include <string>

namespace excubitor::local_control {

struct ClientOptions {
    /** Default: endpoint() from the process environment. */
    std::optional<std::string> endpoint;
    std::optional<std::chrono::milliseconds> timeout;
    std::size_t max_line_bytes = 64 * 1024;
};

/** crypto.randomUUID(): a version-4 UUID in lower-case hex. */
std::string random_uuid();

/** Fills a missing operation_id with random_uuid(). Returns the canonical response; throws std::exception. */
Json request_local_control(RequestInput input, const ClientOptions& options = {});

} // namespace excubitor::local_control
