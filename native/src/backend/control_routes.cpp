// Domain: http-api
#include "backend/control_routes.hpp"

#include "backend/chain_routes.hpp"
#include "common/body_reader.hpp"
#include "common/json_fields.hpp"
#include "common/startup_diagnostic.hpp"

#include <lapilli/text.hpp>

namespace excubitor::backend {
namespace {

using lapilli::Json;
namespace lc = local_control;

const std::vector<std::string> kLifecycle{"start", "stop", "restart"};

LocalResponse invalid_body(const fields::BodyReader& body) {
    return json_response(Json{{"error", "invalid_body"}, {"detail", body.flatten()}}, 400);
}

LocalResponse unavailable(const std::string& message, const std::string& cli) {
    return json_response(Json{{"ok", false}, {"error", "local_control_unavailable"}, {"message", message}, {"cli", cli}}, 503);
}

/** 200, or 503 without a supervisor, or 502. */
int status_of(const Json& result) {
    if (fields::is_true(result, "ok")) return 200;
    return fields::text(result, "local_control_error") == "unavailable" ? 503 : 502;
}

/** The answer, then `more`, as an object spread does. */
Json with(Json value, const Json& more) {
    for (auto it = more.begin(); it != more.end(); ++it) value[it.key()] = it.value();
    return value;
}

LocalResponse excubitor_control(const ApiRequest& request, const ControlRoutesDeps& deps) {
    fields::BodyReader body(request.json_or_empty());
    const auto action = body.choice("action", kLifecycle);
    if (!body.ok()) return invalid_body(body);
    // A stop or restart ends this process: it is only prepared here and committed once the answer is out.
    const bool deferred = *action != "start";
    lc::RequestInput input;
    input.target = lc::Target::excubitor();
    input.action = *action;
    input.actor = request.actor();
    input.dispatch = deferred ? "prepare" : "execute";
    lc::ClientOptions options;
    options.timeout = std::chrono::seconds(5);
    Json response;
    try {
        response = deps.control->request(input, options);
    } catch (const std::exception& error) {
        return unavailable(error.what(), "npm run ctl -- excubitor " + *action + " --json");
    }
    const bool accepted = fields::text(response, "state") == "accepted";
    LocalResponse answer = json_response(with(response, Json{{"action", *action}}), accepted ? 202 : fields::is_true(response, "ok") ? 200 : 502);
    if (deferred && accepted) {
        input.operation_id = fields::text_or_empty(response, "operation_id");
        input.dispatch = "commit";
        // Not for a client that is gone: it never learned that this was going to happen.
        answer.after = [input, options, control = deps.control, log = deps.log](bool sent) {
            if (!sent) return;
            try {
                (void)control->request(input, options);
            } catch (const std::exception& error) {
                log(50, "failed to commit deferred Excubitor lifecycle operation", Json{{"operation_id", input.operation_id}, {"err", error.what()}});
            }
        };
    }
    return answer;
}

/** The same action as a chain: answered in time with `pending`, done when the service passes its health check. */
LocalResponse service_chain(const ApiRequest& request, const ControlRoutesDeps& deps) {
    const auto invalid = [&](const std::string& message) { return chain_refusal(400, "invalid_body", message); };
    const auto start = portus::parse_chain_start(request.http.body);
    if (!start.value) return chain_refusal(400, "CHAIN_INVALID_ARGUMENT", start.problem);
    chain::ServiceAction action;
    action.code = request.param("code");
    action.actor = request.actor();
    for (const auto& [key, value] : start.value->params.members()) {
        if (key == "ctx") continue;
        if (key == "action" && value.is_string()) action.action = value.as_string();
        else if (key == "build" && (value.as_string() == "auto" || value.as_string() == "never")) action.built = value.as_string() == "never";
        else return invalid(key + " is not a value this operation takes");
    }
    const auto operation = chain::service_operation_of(action.action);
    if (operation == 0) return invalid("action must be start, restart or stop");
    // A chain that is there already answers whatever became of the service, so what follows is only about a new one.
    auto same = start.value->params;
    same.set("code", action.code);
    chain::HttpChains::Start wanted{operation, 1, start.value->context, portus::chain_request_digest(operation, 1, same), deps.lifecycle->run(action)};
    if (!deps.chains->known(wanted.context)) {
        const auto catalog = deps.catalog->get();
        const Json* service = find_service(*catalog, action.code);
        if (service == nullptr) return chain_refusal(404, "not_found", "service " + action.code + " is not in the catalog");
        if (action.code == "excubitor" || action.code == "excubitor-viewer-dmz") return chain_refusal(409, "use_excubitor_target", "Excubitor itself is controlled by POST /api/v1/excubitor/control");
        if (fields::is_true(*service, "disabled") && action.action != "stop") return chain_refusal(400, "service_disabled", "service " + action.code + " is disabled");
    }
    return chain_response(deps.chains->start(std::move(wanted)));
}

LocalResponse service_control(const ApiRequest& request, const ControlRoutesDeps& deps) {
    if (const Json body = request.json_or_empty(); deps.chains != nullptr && body.is_object() && body.contains("ctx")) return service_chain(request, deps);
    const std::string code = request.param("code");
    const auto catalog = deps.catalog->get();
    const Json* service = find_service(*catalog, code);
    if (service == nullptr) return json_response(Json{{"error", "not_found"}}, 404);
    fields::BodyReader body(request.json_or_empty());
    const auto action = body.choice("action", kLifecycle);
    const auto build = body.given("build") == nullptr ? std::nullopt : body.choice("build", {"auto", "never"});
    if (!body.ok()) return invalid_body(body);
    if (fields::is_true(*service, "disabled") && *action != "stop") return json_response(Json{{"error", "service_disabled"}}, 400);
    const Json result = deps.control->control(code, *action, request.actor(), build == "never" && *action != "stop");
    deps.sync_docker();
    Json payload = Json::object();
    payload["ok"] = fields::is_true(result, "ok");
    payload["action"] = *action;
    // What a program of its own printed and the arguments it got stay in its log: here only the stage it failed at.
    const bool own_program = fields::text(*service, "runtime") == "native" && !result.contains("local_control_error");
    payload["exit_code"] = result.value("exit_code", Json(nullptr));
    for (const char* key : {"command", "stdout", "stderr"}) payload[key] = own_program ? Json("") : result.value(key, Json(nullptr));
    if (const auto stage = startup::stage(fields::text_or_empty(result, "command")); own_program && !stage.empty()) payload["startup_stage"] = stage;
    for (const char* key : {"stdout_truncated", "stderr_truncated", "command_truncated"}) {
        if (!own_program && fields::is_true(result, key)) payload[key] = true;
    }
    if (const auto error = fields::text(result, "local_control_error")) payload["error"] = "local_control_" + *error;
    payload["cli"] = "npm run ctl -- service " + code + " " + *action + " --json";
    return json_response(payload, status_of(result));
}

LocalResponse service_emergency(const ApiRequest& request, const ControlRoutesDeps& deps) {
    const std::string code = request.param("code");
    const auto catalog = deps.catalog->get();
    const Json* service = find_service(*catalog, code);
    if (service == nullptr) return json_response(Json{{"error", "not_found"}}, 404);
    if (fields::is_true(*service, "disabled")) return json_response(Json{{"error", "service_disabled"}}, 400);
    fields::BodyReader body(request.json_or_empty());
    const auto action = body.choice("action", {"kill-port", "claude-port-fix"});
    auto prompt = body.optional_text("prompt", {false, std::nullopt, 4000});
    const auto port = body.optional_integer("port");
    if (!body.ok()) return invalid_body(body);
    if (prompt && prompt->empty()) prompt.reset();
    const std::string actor = request.actor();
    const Json result = deps.control->emergency(code, *action, actor, port, prompt);
    const Json audit{{"ok", result.value("ok", Json(false))},
                     {"port", result.value("port", Json(nullptr))},
                     {"pids", result.value("pids", Json::array())},
                     {"stdout_tail", lapilli::text::js_slice(fields::text_or_empty(result, "stdout"), -500)},
                     {"stderr_tail", lapilli::text::js_slice(fields::text_or_empty(result, "stderr"), -500)}};
    deps.database->with([&](db::Database& db) {
        return db.run("INSERT INTO audit_log (actor, action, target_type, target_id, payload) VALUES (?1, ?2, 'service', ?3, ?4)",
                      {actor, "service.emergency." + *action, code, lapilli::json::stringify(audit)});
    });
    deps.sync_docker();
    Json more = Json::object();
    if (const auto error = fields::text(result, "local_control_error")) more["error"] = "local_control_" + *error;
    more["cli"] = "npm run ctl -- service " + code + " " + *action + " --json" +
                  (port && *port != 0 ? " --port=" + std::to_string(static_cast<long long>(*port)) : "");
    return json_response(with(result, more), status_of(result));
}

LocalResponse android_status(const ApiRequest& request, const ControlRoutesDeps& deps) {
    const auto catalog = deps.catalog->get();
    const Json* service = find_service(*catalog, request.param("code"));
    if (service == nullptr) return json_response(Json{{"error", "not_found"}}, 404);
    if (fields::text(*service, "runtime") != "android") return json_response(Json{{"error", "not_android_service"}}, 400);
    lc::RequestInput input;
    input.target = lc::Target::service(request.param("code"));
    input.action = "status";
    input.actor = "excubitor-api";
    try {
        const Json response = deps.control->request(input);
        if (const auto payload = lc::payload_of(response, "service-status")) return json_response(*payload);
        Json body{{"error", "android_status_unavailable"}};
        if (const auto message = lc::error_message_of(response)) body["detail"] = *message;
        return json_response(body, 502);
    } catch (const std::exception& error) {
        return json_response(Json{{"error", "local_control_unavailable"}, {"detail", error.what()}}, 503);
    }
}

} // namespace

void add_control_routes(ApiRouter& router, ControlRoutesDeps deps) {
    router.add("GET", "/api/v1/local-control/status", [deps](const ApiRequest&) {
        try {
            lc::ClientOptions options;
            options.timeout = std::chrono::seconds(1);
            return json_response(Json{{"ok", true}, {"supervisor", deps.control->excubitor_status(options)}});
        } catch (const std::exception& error) {
            return unavailable(error.what(), "npm run ctl -- excubitor status --json");
        }
    });
    router.add("POST", "/api/v1/excubitor/control", [deps](const ApiRequest& request) { return excubitor_control(request, deps); });
    router.add("GET", "/api/v1/services/:code/android-status", [deps](const ApiRequest& request) { return android_status(request, deps); });
    router.add("POST", "/api/v1/services/:code/control", [deps](const ApiRequest& request) { return service_control(request, deps); });
    router.add("POST", "/api/v1/services/:code/emergency", [deps](const ApiRequest& request) { return service_emergency(request, deps); });
}

} // namespace excubitor::backend
