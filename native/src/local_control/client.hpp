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
    /** request_service_units(): asked each time `timeout` passes without a word; true waits on. */
    std::function<bool()> keep_waiting;
};

/** crypto.randomUUID(): a version-4 UUID in lower-case hex. */
std::string random_uuid();

/** Fills a missing operation_id with random_uuid(). Returns the canonical response; throws std::exception. */
Json request_local_control(RequestInput input, const ClientOptions& options = {});

/** A service's start, stop or restart, followed unit by unit (IPC version 2, supervisor/unit_operations.hpp). */
struct UnitRequest {
    /** The same id joins the work under way, or reads its answer again. */
    std::string operation_id;
    std::string code;
    /** start, stop or restart */
    std::string action;
    std::string actor;
    /** The caller has just built the checkout. */
    bool built = false;
    Json runtime = nullptr;
};

/**
 * Hands the units that changed to `units` and returns the answer: `state` is completed or failed, its payload is a
 * service-operation with every unit. A supervisor from before version 2 answers INVALID_REQUEST and has done nothing.
 * Throws as request_local_control() does; the work goes on without this client.
 */
Json request_service_units(const UnitRequest& request, const std::function<void(const Json& units)>& units, const ClientOptions& options = {});

} // namespace excubitor::local_control
