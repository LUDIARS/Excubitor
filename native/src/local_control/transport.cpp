// Domain: local-control
// @spec Local control operations and test plan
#include "local_control/transport.hpp"

#include "local_control/connection.hpp"

namespace excubitor::local_control {

std::string exchange_line(const ExchangeOptions& options, const std::string& request_line) {
    const auto timed_out = [&]() {
        return TransportError("local-control request timed out after " + std::to_string(options.timeout->count()) +
                              "ms");
    };
    try {
        std::unique_ptr<Connection> connection = connect_endpoint(options.endpoint, options.timeout);
        connection->write_all(request_line + "\n", options.timeout);
        NewlineJsonFramer framer(options.max_line_bytes);
        while (true) {
            std::optional<std::string> chunk = connection->read_some(options.timeout);
            if (!chunk) throw TransportError("local-control connection closed before a response was received");
            std::vector<std::string> lines = framer.push(*chunk);
            if (!lines.empty()) return lines.front();
        }
    } catch (const IdleTimeout&) {
        throw timed_out();
    }
}

} // namespace excubitor::local_control
