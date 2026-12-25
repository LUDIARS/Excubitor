// Domain: local-control
// @spec Local control operations and test plan
// One request/response exchange over the local-control endpoint, with the failure messages of
// the Node client (node:net): "connect ENOENT <endpoint>", "read ECONNRESET", an idle timeout
// ("local-control request timed out after <n>ms") and an early close
// ("local-control connection closed before a response was received").
#pragma once

#include "local_control/framer.hpp"

#include <chrono>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>

namespace excubitor::local_control {

class TransportError : public std::runtime_error {
public:
    explicit TransportError(const std::string& message) : std::runtime_error(message) {}
};

struct ExchangeOptions {
    std::string endpoint;
    /** Idle timeout (socket.setTimeout): none when unset, as the Node CLI's execute requests. */
    std::optional<std::chrono::milliseconds> timeout;
    std::size_t max_line_bytes = kMaxLineBytes;
    /** exchange_lines(): asked each time `timeout` passes without a word; true waits on. */
    std::function<bool()> keep_waiting;
};

/**
 * Connects, writes `request_line`, and hands over every line received until `take` answers false.
 * Throws as exchange_line() does; a connection closed before that is a TransportError.
 */
void exchange_lines(const ExchangeOptions& options, const std::string& request_line, const std::function<bool(const std::string& line)>& take);

/**
 * Connects, writes `request_line` + '\n', and returns the first non-empty line received.
 * Throws TransportError, or LineTooLongError for an oversized frame.
 */
std::string exchange_line(const ExchangeOptions& options, const std::string& request_line);

} // namespace excubitor::local_control
