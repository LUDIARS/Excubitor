// Domain: local-control
#pragma once
#include "local_control/daily.hpp"
#include "log/observation.hpp"

namespace excubitor::local_control {
inline bool log_code(std::string_view code) {
    return !code.empty() && code.size()<=128 && code!="." && code!=".." &&
        code!="excubitor" && code!="excubitor-backend" && code!="excubitor-supervisor" &&
        code.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")==code.npos;
}
inline bool visible_process(const Json& s,const std::string& code) {
    return log_code(code) && s.at("code")==code && s.at("runtime")=="native" &&
        !s.value("disabled",false) && !s.value("monitor_only",false);
}
inline std::string log_request_id(std::string_view nonce,std::string_view instance,std::string_view code) {
    return std::string(nonce)+"."+lapilli::crypto::sha256_hex(
        lapilli::json::stringify(Json::array({"process-log-read",nonce,instance,code})));
}
// The IPC payload contains integer label IDs, never arbitrary lines or paths.
inline std::optional<Json> process_labels(const std::string& instance,const std::string& code) {
    if (instance.empty() || !log_code(code)) return {};
    const auto id=log_request_id(random_uuid(),instance,code);
    const Json request={{"protocol_version",1},{"operation_id",id},{"target",{{"kind","service"},{"code",code}}},
                        {"action","process-log-read"},{"actor","local-admin-ui"},{"dispatch","execute"}};
    ExchangeOptions opts;
    opts.endpoint=endpoint(env::process_reader(),env::current_uid());
    opts.timeout=std::chrono::seconds(3);
    const auto reply=lapilli::json::parse(exchange_line(opts,lapilli::json::stringify(request)));
    if (reply.at("protocol_version")!=1 || reply.at("operation_id")!=id ||
        reply.at("ok")!=true || reply.at("state")!="completed") return {};
    const auto& data=reply.at("payload");
    if (data.at("kind")!="process-labels" || data.at("code")!=code) return {};
    Json out=Json::object();
    for (auto channel:{"stdout","stderr"}) {
        auto& lines=out[channel]=Json::array();
        const auto& labels=data.at(channel);
        if (!labels.is_array() || labels.size()>2000) return {};
        for (const auto& label:labels) {
            if (!label.is_number_integer() || label<1 || label>static_cast<int>(log::Literal::failed)) return {};
            lines.push_back(std::string(log::literal_text(static_cast<log::Literal>(label.get<int>()))));
        }
    }
    return out;
}
}
