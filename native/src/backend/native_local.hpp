// Domain: http-api
#pragma once
#include "common/startup_diagnostic.hpp"
#include "backend/browser_guard.hpp"
#include "backend/service_control.hpp"
#include "local_control/client.hpp"
#include "process/port_cache.hpp"
#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <map>

namespace excubitor::backend {

inline LocalResponse local_error(int status, const std::string& error) {
    return {status,"application/json",lapilli::json::stringify(Json{{"error",error}})};
}

// Local control still goes through the supervisor's validated, audited IPC command.
// Never take an endpoint, operation ID, executable or arguments from HTTP.
inline LocalResponse native_control(const LocalRequest& r, std::string_view body,
                                    const std::optional<std::string>& actor,
                                    const process::PortReportCache& cache, const Json& catalog) {
    namespace lc = local_control;
    if (auto error = browser_rejection(browser_gate(r,false))) return *error;
    if (!r.verified_loopback || r.proxied || r.ambiguous || r.method!="POST" || r.target!=r.path)
        return local_error(403,"denied");
    constexpr std::string_view prefix="/api/v1/services/", suffix="/control";
    const std::string_view path=r.path;
    if (!path.starts_with(prefix) || !path.ends_with(suffix) || path.size()<=prefix.size()+suffix.size())
        return local_error(404,"not_found");
    const auto code=std::string(path.substr(prefix.size(),path.size()-prefix.size()-suffix.size()));
    if (code.size()>128 || code.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-")!=code.npos)
        return local_error(404,"not_found");
    if (body.size()>4096 || !r.json_media) return local_error(400,"invalid_body");
    const auto parsed=strict_control_json(body);
    if (!parsed || !parsed->is_object() || parsed->size()!=1 || !parsed->contains("action"))
        return local_error(400,"invalid_body");
    if (!cache.view().fresh()) return local_error(503,"observation_unavailable");
    const auto id=lc::random_uuid();
    auto plan=plan_service_control({ControlGuard::allowed,code,std::string(body),actor,id},catalog);
    if (auto denied=std::get_if<ControlDiagnostic>(&plan)) return local_error(denied->status,denied->reason);
    const auto& request=std::get<Json>(plan);
    const auto action=request.at("action").get<std::string>();
    for (const auto& service : catalog.at("services"))
        if (service.at("code")==code && service.value("runtime","")!="native")
            return local_error(501,"runtime_not_migrated");
    lc::RequestInput input;
    input.target=lc::Target::service(code);
    input.action=action;
    input.actor=request.at("actor").get<std::string>();
    input.operation_id=id;
    try {
        const auto result=lc::request_local_control(input);
        auto diagnosis=diagnose_service_control(id,result);
        if (diagnosis.reason!="completed" && diagnosis.reason!="control_failed")
            return local_error(diagnosis.status,diagnosis.reason);
        const auto& value=result.at("payload").at("value");
        // Never relay command arguments, stderr or logs from a child.
        Json out{{"ok",value.at("ok")},{"action",action},{"exit_code",value.at("exit_code")},
                 {"command",""},{"stdout",""},{"stderr",""},
                 {"cli","excubitorctl service "+code+" "+action+" --json"}};
        if (diagnosis.reason=="control_failed") {
            const auto stage=startup::stage(value.value("command",""));
            if (!stage.empty()) out["startup_stage"]=stage;
        }
        return {diagnosis.status,"application/json",lapilli::json::stringify(out)};
    } catch (const std::exception&) {
        return local_error(503,"local_control_unavailable");
    }
}

} // namespace excubitor::backend
