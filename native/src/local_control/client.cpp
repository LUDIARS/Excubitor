// Domain: local-control
#include "local_control/client.hpp"

#include "lapilli/crypto.hpp"
#include "lapilli/text.hpp"
#include "local_control/endpoint.hpp"
#include "local_control/transport.hpp"

namespace excubitor::local_control {

std::string random_uuid() {
    std::string bytes = lapilli::crypto::random_bytes(16);
    bytes[6] = static_cast<char>((static_cast<unsigned char>(bytes[6]) & 0x0F) | 0x40);
    bytes[8] = static_cast<char>((static_cast<unsigned char>(bytes[8]) & 0x3F) | 0x80);
    const std::string hex = lapilli::crypto::to_hex(bytes);
    return hex.substr(0, 8) + "-" + hex.substr(8, 4) + "-" + hex.substr(12, 4) + "-" + hex.substr(16, 4) + "-" +
           hex.substr(20, 12);
}

Json request_local_control(RequestInput input, const ClientOptions& options) {
    if (input.operation_id.empty()) input.operation_id = random_uuid();
    const Json request = build_request(input);

    ExchangeOptions exchange;
    exchange.endpoint = options.endpoint ? *options.endpoint : endpoint(env::process_reader(), env::current_uid());
    exchange.timeout = options.timeout;
    exchange.max_line_bytes = options.max_line_bytes;
    const std::string line = exchange_line(exchange, lapilli::json::stringify(request));

    // The Node client decodes the stream as UTF-8 (invalid bytes become U+FFFD) before JSON.parse.
    const Json parsed = lapilli::json::parse(lapilli::text::sanitize_utf8(line));
    Json response = canonical_response(parsed);
    if (response.at("operation_id").get<std::string>() != input.operation_id) {
        throw std::runtime_error("local-control operation id mismatch: expected " + input.operation_id);
    }
    return response;
}

} // namespace excubitor::local_control
