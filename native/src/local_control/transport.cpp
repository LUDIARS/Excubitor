// Domain: local-control
// @spec Local control operations and test plan
#include "local_control/transport.hpp"

#include "local_control/connection.hpp"

namespace excubitor::local_control {

void exchange_lines(const ExchangeOptions& options, const std::string& request_line, const std::function<bool(const std::string& line)>& take) {
    const auto timed_out = [&]() {
        return TransportError("local-control request timed out after " + std::to_string(options.timeout->count()) +
                              "ms");
    };
    try {
        std::unique_ptr<Connection> connection = connect_endpoint(options.endpoint, options.timeout);
        connection->write_all(request_line + "\n", options.timeout);
        NewlineJsonFramer framer(options.max_line_bytes);
        const auto read = [&] {
            while (true) {
                try {
                    return connection->read_some(options.timeout);
                } catch (const IdleTimeout&) {
                    if (!options.keep_waiting || !options.keep_waiting()) throw;
                }
            }
        };
        while (true) {
            const std::optional<std::string> chunk = read();
            if (!chunk) throw TransportError("local-control connection closed before a response was received");
            for (const auto& line : framer.push(*chunk)) {
                if (!take(line)) return;
            }
        }
    } catch (const IdleTimeout&) {
        throw timed_out();
    }
}

std::string exchange_line(const ExchangeOptions& options, const std::string& request_line) {
    std::string answer;
    exchange_lines(options, request_line, [&](const std::string& line) {
        answer = line;
        return false;
    });
    return answer;
}

} // namespace excubitor::local_control
