// Domain: local-control
#pragma once
#include "local_control/client.hpp"
#include "local_control/endpoint.hpp"
#include "local_control/transport.hpp"
#include <lapilli/crypto.hpp>

namespace excubitor::local_control {
// Internal IPC only. Operation identity binds a retry to the same generation
// and settings. Authorization comes from the kernel peer and controller state.
inline std::string schedule_id(std::string_view nonce, std::string_view generation,const Json& settings) {
    const auto input=lapilli::json::stringify(Json::array({"daily-save",nonce,generation,settings}));
    return std::string(nonce)+"."+lapilli::crypto::sha256_hex(input);
}

inline Json schedule_request(const std::string& generation,const Json& settings) {
    return Json{{"protocol_version",1},{"operation_id",schedule_id(random_uuid(),generation,settings)},
                {"target",{{"kind","excubitor"}}},{"action","daily-save"},{"actor","local-admin-ui"},
                {"dispatch","execute"},{"parameters",settings}};
}

inline int save_schedule(const std::string& generation,std::string_view body) {
    if (generation.empty()) return 503;
    try {
        const auto request=schedule_request(generation,lapilli::json::parse(body));
        ExchangeOptions transport;
        transport.endpoint=endpoint(env::process_reader(),env::current_uid());
        transport.timeout=std::chrono::seconds(4);
        const auto line=exchange_line(transport,lapilli::json::stringify(request));
        const auto response=canonical_response(lapilli::json::parse(line));
        if (response.at("operation_id")!=request.at("operation_id")) return 503;
        if (response.at("state")=="completed" && !response.contains("payload")) return 200;
        if (response.at("state")=="failed") {
            const auto& code=response.at("error").at("code");
            if (code=="INVALID_SETTINGS") return 400;
            if (code=="RECOVERY_PENDING") return 409;
            if (code=="OWNER_REQUIRED") return 403;
        }
    } catch (...) {} // An uncertain commit must not be retried automatically.
    return 503;
}
}
