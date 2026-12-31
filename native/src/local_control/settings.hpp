// Domain: local-control
#pragma once
#include "local_control/client.hpp"
#include "local_control/endpoint.hpp"
#include "local_control/transport.hpp"

namespace excubitor::local_control {
// Transient request only. Never send through the durable operation queue.
inline Json service_settings(Json input) {
    try {
        auto code=input.at("service").get<std::string>();
        input.erase("service");
        auto id=random_uuid();
        Json request={{"protocol_version",1},{"operation_id",id},{"action","service-settings"},
            {"actor","settings"},{"target",{{"kind","service"},{"code",code}}},{"parameters",input}};
        ExchangeOptions transport;
        transport.endpoint=endpoint(env::process_reader(),env::current_uid());
        transport.timeout=std::chrono::seconds(6);
        auto response=lapilli::json::parse(exchange_line(transport,request.dump()));
        if (response.at("operation_id")==id && response.at("state")=="completed" &&
            response.at("payload").at("status")==200) return response.at("payload");
        return {{"status",403},{"error","denied"}};
    } catch (...) { return {{"status",503},{"error","unavailable"}}; }
}
}
