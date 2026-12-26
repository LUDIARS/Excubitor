// Domain: http-api
#include "backend/operation_routes.hpp"

#include "backend/chain_routes.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "common/temp_folder.hpp"
#include "operations/mesh_source.hpp"
#include "revisor_build/exchange.hpp"
#include "revisor_build/executor.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/url.hpp>

#include <fstream>
#include <set>

namespace excubitor::backend {
namespace {

using federation::Caller;
using federation::MeshClient;
using lapilli::Json;
using operations::Record;
using operations::Rejection;
using operations::Scope;

constexpr const char* kOperations = "/api/v1/federation/operations";
constexpr const char* kBundle = "/api/v1/federation/git/bundle";

LocalResponse refused(int status, const std::string& error) { return json_response(Json{{"error", error}}, status); }
LocalResponse refused(const Rejection& rejection) {
    return json_response(Json{{"error", rejection.error}, {"detail", rejection.detail}}, rejection.status);
}
LocalResponse taken(const Record& record) { return json_response(Json{{"operation", record.summary()}}, 202); }

/** relay: the peer's own answer and status; 502 when it gave none or broke. */
LocalResponse passed_on(const federation::PeerCallResult& answer) {
    if (answer.ok) return json_response(answer.data, answer.status.value_or(200));
    const int status = answer.status && *answer.status != 0 && *answer.status < 500 ? *answer.status : 502;
    return json_response(Json{{"error", fields::or_null(answer.error)}, {"peer_status", fields::or_null(answer.status)}, {"peer_body", answer.data}}, status);
}

/** The peer of the path and what is asked of it, or why not. */
std::variant<operations::PeerRequest, LocalResponse> peer_request_of(const OperationRoutesDeps& deps, const ApiRequest& request, const Json& body) {
    const auto peer = deps.reauthorize.peers->get(request.param("id"));
    if (!peer) return refused(404, "peer_not_found");
    auto parsed = operations::parse_request(body);
    if (const auto* issues = std::get_if<Json>(&parsed)) return refused({400, "invalid_body", *issues});
    const auto& given = std::get<operations::Request>(parsed);
    return operations::PeerRequest{*peer, given, operations::with_bootstrap(given, *deps.catalog->get())};
}

LocalResponse send_to_peer(const OperationRoutesDeps& deps, const ApiRequest& request) {
    const auto wanted = peer_request_of(deps, request, request.json_or_null());
    if (const auto* refusal = std::get_if<LocalResponse>(&wanted)) return *refusal;
    return passed_on(operations::send_operation(*deps.reauthorize.client, *deps.approvals, std::get<operations::PeerRequest>(wanted), deps.now_ms()));
}

/** Without what must not be kept, not even as part of a digest: the token of Concordia's site. */
Json without_site_token(Json body) {
    if (body.contains("federation_site") && body["federation_site"].is_object()) body["federation_site"].erase("token");
    return body;
}

/** operation.peer.request as a chain. */
LocalResponse peer_chain(const OperationRoutesDeps& deps, const ApiRequest& request) {
    const auto start = portus::parse_chain_start(request.http.body);
    if (!start.value) return chain_refusal(400, "CHAIN_INVALID_ARGUMENT", start.problem);
    Json body = request.json_or_null();
    body.erase("ctx");
    const Json told{{"peer", request.param("id")}, {"request", without_site_token(body)}};
    const auto declared = operations::peer_operation_declaration();
    chain::HttpChains::Start wanted{declared.operation, declared.contract_version, start.value->context,
                                    portus::chain_request_digest(declared.operation, declared.contract_version, portus::Json::parse(lapilli::json::stringify(told))), {}};
    if (!deps.chains->known(wanted.context)) {
        auto asked = peer_request_of(deps, request, body);
        if (const auto* refusal = std::get_if<LocalResponse>(&asked)) return chain_refusal(refusal->status, refusal->status == 404 ? "peer_not_found" : "invalid_body", "this cannot be asked of a peer");
        auto run = deps.peer_operations->run(std::move(std::get<operations::PeerRequest>(asked)));
        if (!run) return chain_refusal(409, "operation_busy", "four requests to this peer are under way", true);
        wanted.run = std::move(*run);
    }
    return chain_response(deps.chains->start(std::move(wanted)));
}

LocalResponse ask_peer(const OperationRoutesDeps& deps, const ApiRequest& request) {
    const auto peer = deps.reauthorize.peers->get(request.param("id"));
    if (!peer) return refused(404, "peer_not_found");
    return passed_on(operations::read_operation(*deps.reauthorize.client, *peer, request.param("opId")));
}

LocalResponse exchange_build(const OperationRoutesDeps& deps, const ApiRequest& request) {
    if (!is_loopback_request(request.http)) return refused(403, "loopback_required");
    const std::string action = request.param("action");
    if (action != "dispatch" && action != "reconcile") return refused(404, "unknown_action");
    const std::string id = request.param("id");
    if (!revisor_build::is_request_id(id)) return refused(400, "invalid_build_request_id");
    const std::string exchange = deps.env->get("EXCUBITOR_REVISOR_BUILD_EXCHANGE").value_or("");
    if (exchange.empty() || !node_path::is_absolute(exchange)) return refused(503, "revisor_build_exchange_not_configured");
    try {
        const Json reply = revisor_build::dispatch_build(
            {id, exchange, revisor_build::revisor_root(*deps.catalog->get()), deps.env->get("EXCUBITOR_REVISOR_BUILD_MACOS_PEER"), action == "reconcile"}, deps.builds);
        return json_response(reply, reply["status"] == "accepted" ? 202 : 200);
    } catch (const revisor_build::BuildFileMissing&) {
        return refused(404, "build_request_or_input_missing");
    } catch (const revisor_build::BuildShapeError&) {
        return refused(400, "invalid_build_exchange_files");
    } catch (const std::exception& error) {
        const std::string code = error.what();
        const bool files = code.starts_with("invalid_build_") || code == "build_input_mismatch" || code == "build_inputs_too_large";
        return files ? refused(400, "invalid_build_exchange_files") : refused(503, "revisor_build_exchange_failed");
    }
}

/** operation.request as a chain: answered in time with `pending`, done when the last unit is. */
LocalResponse operation_chain(const OperationRoutesDeps& deps, const ApiRequest& request) {
    const auto start = portus::parse_chain_start(request.http.body);
    if (!start.value) return chain_refusal(400, "CHAIN_INVALID_ARGUMENT", start.problem);
    Json body = request.json_or_null();
    body.erase("ctx");
    const std::string action = fields::text_or_empty(body, "action");
    if (operations::chain_operation_of(action) == 0 || action == operations::kServiceUpdateAction) return chain_refusal(400, "invalid_body", "action is not one this operation takes");
    const OperationChainStart wanted{deps.chains, deps.operation_chains, start.value->context, portus::Json::parse(lapilli::json::stringify(without_site_token(body))), action};
    return start_operation_chain(wanted, [&] { return operations::prepare(body, *deps.catalog->get(), {}, deps.accept); });
}

// ----- from a peer ------------------------------------------------------------------------------

/** What a queued request asks right before it runs. */
operations::Requester requester_of(const Caller& caller, const Scope& scope, const std::string& body, const std::function<long long()>& now_ms) {
    operations::Requester requester;
    requester.requested_by = caller.subject.value_or(caller.peer_name);
    requester.peer_id = caller.peer_id;
    requester.request_digest = lapilli::crypto::sha256_hex(body);
    requester.expires_at = caller.expires_at;
    requester.authorize = [again = caller.reauthorize, scope, now_ms] { return again && again().permits(scope.action, scope.resource, now_ms()); };
    return requester;
}

LocalResponse take_operation(const OperationRoutesDeps& deps, const Caller& caller, const LocalRequest& request) {
    const Json body = lapilli::json::try_parse(request.body).value_or(Json(nullptr));
    const auto parsed = operations::parse_request(body);
    if (std::holds_alternative<Json>(parsed)) return refused(400, "invalid_body");
    const auto& given = std::get<operations::Request>(parsed);
    const Scope scope = operations::scope_of(given.target, given.action);
    if (!caller.permits(scope.action, scope.resource, deps.now_ms())) return refused(403, "operation_grant_required");
    const auto result = operations::accept(given.json(), *deps.catalog->get(), requester_of(caller, scope, request.body, deps.now_ms), deps.accept);
    if (const auto* rejection = std::get_if<Rejection>(&result)) return refused(*rejection);
    return taken(std::get<Record>(result));
}

LocalResponse show_operation(const OperationRoutesDeps& deps, const Caller& caller, const std::string& id) {
    if (!caller.may_monitor(deps.now_ms())) return refused(403, "forbidden");
    const auto record = deps.store->get(id);
    if (!record || record->requester_peer_id != caller.peer_id) return refused(404, "not_found");
    return json_response(Json{{"operation", record->detail()}});
}

LocalResponse renew_permission(const OperationRoutesDeps& deps, const Caller& caller, const LocalRequest& request) {
    if (caller.auth_mode != "cr-v1" || !caller.may_monitor(deps.now_ms())) return refused(403, "forbidden");
    const auto asked = operations::parse_reauthorization(lapilli::json::try_parse(request.body).value_or(Json(nullptr)));
    if (!asked) return refused(400, "invalid_body");
    if (!deps.approvals->take(caller.peer_id, *asked, deps.now_ms())) return refused(404, "approval_not_found");
    try {
        return json_response(Json{{"headers", operations::issue_execution_headers(caller.peer_id, *asked, deps.reauthorize)}});
    } catch (const std::exception&) {
        return refused(503, "reauthorization_unavailable");  // nothing else stands in for Cernere
    }
}

LocalResponse give_bundle(const OperationRoutesDeps& deps, const Caller& caller, const LocalRequest& request) {
    const auto query = lapilli::url::parse_query(request.query);
    const std::string repository = lapilli::url::query_get(query, "repo").value_or("");
    const auto have = lapilli::url::query_get(query, "have");
    if (!operations::is_repository_name(repository)) return refused(400, "invalid_repo");
    if (have && !operations::is_commit_hash(*have)) return refused(400, "invalid_have");
    const auto permitted = [&] { return caller.permits("bundle", "repository:" + repository, deps.now_ms()); };
    if (!permitted()) return refused(403, "bundle_grant_required");
    const auto checkout = operations::find_repository_checkout(*deps.catalog->get(), repository);
    if (!checkout) return refused(404, "repo_not_found_on_this_node");
    const auto bundle = operations::create_main_bundle(*checkout, have, deps.exec);
    if (bundle.status != 0) return refused(bundle.status, bundle.error);
    LocalResponse response;
    if (!bundle.folder) {
        response.status = 204;
        return response;
    }
    // Making it may have taken longer than the token lives.
    if (!permitted()) return refused(403, "bundle_grant_expired");
    response.content_type = "application/octet-stream";
    response.stream = [bundle](StreamWriter& writer) {
        std::ifstream file(lapilli::fs::from_utf8(bundle.path), std::ios::binary);
        std::vector<char> piece(1 << 16);
        while (file) {
            file.read(piece.data(), static_cast<std::streamsize>(piece.size()));
            const auto length = static_cast<std::size_t>(file.gcount());
            if (length > 0 && !writer.write({piece.data(), length})) return;
        }
    };
    return response;
}

LocalResponse take_build(const OperationRoutesDeps& deps, const Caller& caller, const LocalRequest& request) {
    namespace rb = revisor_build;
    const auto place = rb::executor_place(*deps.env, deps.is_mac);
    if (!place) return refused(503, "macos_executor_not_configured");
    const Scope scope = operations::scope_of({false, operations::kBuildService}, operations::kBuildAction);
    if (!caller.permits(scope.action, scope.resource, deps.now_ms())) return refused(403, "operation_grant_required");
    const Json payload = lapilli::json::try_parse(request.body).value_or(Json(nullptr));
    const std::string digest = fields::text_or_empty(payload, "digest");
    std::optional<rb::BuildRequest> build;
    try {
        if (operations::is_sha256(digest) && payload.contains("request")) build = rb::parse_build_request(payload["request"]);
    } catch (const rb::BuildError&) {
        // Said below, as for any other body.
    }
    if (!build || build->environment["os"] != "macos") return refused(400, "invalid_macos_build_request");
    if (rb::digest_of(payload["request"]) != digest) return refused(400, "request_digest_mismatch");
    const std::string id = rb::operation_id_of(build->id);
    const auto same_as = [&](const Record& known) {
        const bool same = known.action == operations::kBuildAction && known.requester_peer_id == caller.peer_id && fields::text(known.meta, "build_digest") == digest;
        return same ? taken(known) : refused(409, "request_identity_conflict");
    };
    if (const auto known = deps.store->get(id)) return same_as(*known);
    const long long now = deps.now_ms();
    if (build->expires_at <= now) return refused(410, "request_expired");
    if (build->issued_at > now) return refused(400, "request_not_yet_valid");
    try {
        (void)rb::revisor_root(*deps.catalog->get());
        (void)rb::select_tests(rb::read_site_config(place->site_config), *build, deps.is_mac, deps.arch);
        const auto folder = rb::stage_build(place->state, *build, payload);
        operations::Requester requester = requester_of(caller, scope, request.body, deps.now_ms);
        requester.build = operations::StagedBuild{id, folder->path(), digest};
        const auto result = operations::accept(operations::Request{{false, operations::kBuildService}, operations::kBuildAction, {}, {}, {}}.json(), *deps.catalog->get(),
                                               requester, deps.accept);
        if (const auto* rejection = std::get_if<Rejection>(&result)) return refused(rejection->status, rejection->error);
        const auto& record = std::get<Record>(result);
        // Kept only when this very folder is the one the operation builds in.
        if (fields::text(record.meta, "build_directory") == folder->path()) (void)folder->keep();
        return taken(record);
    } catch (const std::exception& error) {
        const std::string code = error.what();
        if (code == "build_environment_mismatch" || code == "build_test_not_registered_on_site") return refused(409, code);
        const bool inputs = code.starts_with("invalid_build_input") || code == "invalid_build_file_encoding" || code == "build_input_mismatch" ||
                            code == "build_inputs_too_large" || code == "build_file_too_large" || code == "invalid_build_tests";
        return inputs ? refused(400, "invalid_build_inputs") : refused(503, "macos_executor_unavailable");
    }
}

LocalResponse show_build(const OperationRoutesDeps& deps, const Caller& caller, const std::string& id) {
    if (!caller.may_monitor(deps.now_ms())) return refused(403, "forbidden");
    const auto record = deps.store->get(id);
    if (!record || record->action != operations::kBuildAction || record->requester_peer_id != caller.peer_id) return refused(404, "not_found");
    Json out{{"operation", record->summary()}};
    // Stopped half way, its result may still be there.
    const bool interrupted = record->status == "failed" && record->error.value_or("").starts_with("interrupted:");
    if (record->status != "succeeded" && !interrupted) return json_response(out);
    const auto directory = fields::text(record->meta, "build_directory");
    if (!directory) return refused(503, "build_result_unavailable");
    try {
        out["artifact"] = revisor_build::read_build_result(*directory);
    } catch (const std::exception&) {
        if (!interrupted) return refused(503, "build_result_unavailable");
    }
    return json_response(out);
}

/** The one path segment after `base` + "/", percent-decoded; nullopt for anything else. */
std::optional<std::string> last_segment(const std::string& path, const std::string& base) {
    const auto found = match_path({"api", "v1", "federation", "operations", ":id"}, path);
    if (base == kOperations && found) return found->at("id");
    const auto build = match_path({"api", "v1", "federation", "operations", "revisor-build", ":id"}, path);
    return base == revisor_build::kBuildPath && build ? std::optional(build->at("id")) : std::nullopt;
}

} // namespace

LocalResponse start_operation_chain(const OperationChainStart& start, const std::function<std::variant<operations::Prepared, Rejection>()>& prepare) {
    const auto operation = operations::chain_operation_of(start.action);
    chain::HttpChains::Start wanted{operation, 1, start.context, portus::chain_request_digest(operation, 1, start.params), {}};
    const auto refuse = [](const Rejection& refused) {
        return chain_refusal(refused.status, refused.error, refused.detail.is_string() ? refused.detail.get<std::string>() : refused.error, operations::may_try_later(refused));
    };
    if (!start.chains->known(wanted.context)) {
        auto prepared = prepare();
        if (const auto* refused = std::get_if<Rejection>(&prepared)) return refuse(*refused);
        auto& request = std::get<operations::Prepared>(prepared);
        if (const auto busy = start.operations->busy(request)) return refuse(*busy);
        wanted.run = start.operations->run(std::move(request));
    }
    return chain_response(start.chains->start(std::move(wanted)));
}

bool is_loopback_request(const LocalRequest& request) {
    for (const char* name : {"forwarded", "x-forwarded-for", "x-forwarded-host", "cf-connecting-ip", "cf-access-jwt-assertion"}) {
        if (request.header(name)) return false;
    }
    const std::string& from = request.remote_address;
    if (from != "127.0.0.1" && from != "::1" && from != "::ffff:127.0.0.1") return false;
    security::BrowserRequest seen;
    seen.host = request.header("host").value_or("");
    seen.origin = request.header("origin");
    seen.sec_fetch_site = request.header("sec-fetch-site");
    return !security::evaluate_browser_request(seen, {}).error;
}

void add_operation_routes(ApiRouter& router, const OperationRoutesDeps& deps) {
    constexpr int kListed = 50;
    router.add("POST", "/api/v1/operations", [deps](const ApiRequest& request) {
        if (const Json body = request.json_or_null(); deps.chains != nullptr && body.is_object() && body.contains("ctx")) return operation_chain(deps, request);
        const auto result = operations::accept(request.json_or_null(), *deps.catalog->get(), {}, deps.accept);
        if (const auto* rejection = std::get_if<Rejection>(&result)) return refused(*rejection);
        return taken(std::get<Record>(result));
    });
    router.add("GET", "/api/v1/operations", [deps](const ApiRequest&) {
        Json list = Json::array();
        for (const auto& record : deps.store->recent(kListed)) list.push_back(record.summary());
        return json_response(Json{{"operations", std::move(list)}});
    });
    router.add("GET", "/api/v1/operations/:id", [deps](const ApiRequest& request) {
        const auto record = deps.store->get(request.param("id"));
        return record ? json_response(Json{{"operation", record->detail()}}) : refused(404, "not_found");
    });
    router.add("POST", "/api/v1/peers/:id/operations", [deps](const ApiRequest& request) {
        if (const Json body = request.json_or_null(); deps.peer_operations != nullptr && body.is_object() && body.contains("ctx")) return peer_chain(deps, request);
        return send_to_peer(deps, request);
    });
    router.add("GET", "/api/v1/peers/:id/operations/:opId", [deps](const ApiRequest& request) { return ask_peer(deps, request); });
    router.add("POST", "/api/v1/revisor-builds/:id/:action", [deps](const ApiRequest& request) { return exchange_build(deps, request); });
}

std::optional<LocalResponse> answer_peer_operation(const OperationRoutesDeps& deps, const Caller& caller, const LocalRequest& request) {
    const std::string& path = request.path;
    if (request.method == "POST") {
        if (path == operations::kReauthorizePath) return renew_permission(deps, caller, request);
        if (path == revisor_build::kBuildPath) return take_build(deps, caller, request);
        return path == kOperations ? std::optional(take_operation(deps, caller, request)) : std::nullopt;
    }
    if (request.method != "GET" && request.method != "HEAD") return std::nullopt;
    if (path == kBundle) return give_bundle(deps, caller, request);
    if (const auto id = last_segment(path, revisor_build::kBuildPath)) return show_build(deps, caller, *id);
    if (const auto id = last_segment(path, kOperations)) return show_operation(deps, caller, *id);
    return std::nullopt;
}

} // namespace excubitor::backend
