// Domain: http-api
#include "backend/service_control_ipc.hpp"
#include "backend/browser_guard.hpp"
#include "local_control/transport.hpp"
#include <lapilli/fs.hpp>
#include <set>

namespace excubitor::backend {
namespace {
LocalResponse reply(int status, const Json& body) {
    LocalResponse out;
    out.status=status;
    out.body=lapilli::json::stringify(body);
    return out;
}

LocalResponse reject(int status, const char* error) {
    return reply(status,Json{{"error",error}});
}

// Match the shape of the Node control adapter without relaying process output,
// socket paths, raw errors or command text supplied by the peer.
LocalResponse outcome(int status,const std::string& action,const Json& exit_code,const char* error=nullptr) {
    Json out{{"ok",status==200},{"action",action},{"exit_code",exit_code},
             {"command",""},{"stdout",""},{"stderr",""},
             {"cli","excubitorctl service demo "+action+" --json"}};
    if (error) out["error"]=error;
    return reply(status,out);
}
} // namespace

IsolatedControl::IsolatedControl(const std::string& root,bool disabled)
    : endpoint_(lapilli::fs::to_utf8(lapilli::fs::from_utf8(root)/"control-test.sock")),
      catalog_(Json{{"services",Json::array({Json{{"code","demo"},{"disabled",disabled}}})}}) {
    if (!lapilli::fs::from_utf8(root).is_absolute()) throw std::invalid_argument("missing test root");
}

LocalResponse IsolatedControl::submit(const LocalRequest& request,std::string_view body,
                                      std::optional<std::string> actor,const std::string& internal_id) const {
    if (request.proxied || request.ambiguous) return reject(403,"invalid_host");
    const auto gate=browser_gate(request,false);
    if (auto denied=browser_rejection(gate)) return *denied;
    if (gate!=BrowserGate::local) return reject(403,"denied");
    if (request.method!="POST" || request.path!="/api/v1/services/demo/control" ||
        request.target!=request.path) return reject(404,"not_found");
    if (!body.empty() && !request.json_media) return reject(415,"json_required");
    if (body.size()>4096) return reject(400,"invalid_body");
    auto parsed=strict_control_json(body);
    if (!parsed || !parsed->is_object() || parsed->size()!=1 || !parsed->contains("action"))
        return reject(400,"invalid_body");
    auto plan=plan_service_control({ControlGuard::allowed,"demo",std::string(body),std::move(actor),internal_id},catalog_);
    if (auto denied=std::get_if<ControlDiagnostic>(&plan)) return reject(denied->status,denied->reason.c_str());
    const auto& message=std::get<Json>(plan);
    const auto action=message.at("action").get<std::string>();
    const auto invalid=[&]{return outcome(502,action,-1,"local_control_invalid_response");};
    try {
        local_control::ExchangeOptions options;
        options.endpoint=endpoint_;
        options.timeout=std::chrono::milliseconds(1500);
        auto response=strict_control_json(local_control::exchange_line(options,lapilli::json::stringify(message)));
        if (!response) return invalid();
        auto diagnosis=diagnose_service_control(internal_id,response);
        if (diagnosis.reason!="completed" && diagnosis.reason!="control_failed") return invalid();
        return outcome(diagnosis.status,action,response->at("payload").at("value").at("exit_code"));
    } catch (const local_control::TransportError& e) {
        const std::string_view why=e.what();
        if (why.starts_with("connect ENOENT ") || why.starts_with("connect ECONNREFUSED ") ||
            why=="write EPIPE" || why.starts_with("connect ENXIO ") ||
            why.starts_with("local-control request timed out") || why.starts_with("local-control connection closed"))
            return outcome(503,action,-1,"local_control_unavailable");
        return invalid();
    } catch (const local_control::LineTooLongError&) {
        return invalid();
    }
}
} // namespace excubitor::backend
