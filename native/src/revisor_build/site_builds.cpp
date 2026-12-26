// Domain: federation
#include "revisor_build/site_builds.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "common/temp_folder.hpp"
#include "operations/site_operations.hpp"
#include "revisor_build/exchange.hpp"
#include "revisor_build/executor.hpp"

#include <lapilli/fs.hpp>
#include <portus/cbor.hpp>

#include <utility>

namespace excubitor::revisor_build {
namespace {

using chain::OwnError;
using federation::Caller;
using federation::Refusal;
using operations::link_refusal;
using operations::Record;
using operations::Rejection;

void refuse(const celeritas::Reply& reply, OwnError error, const std::string& message = {}) { (void)reply.refuse(chain::own_refusal(error, message)); }

std::string text_of(const portus::Json& params, const char* name) {
    const auto* value = params.find(name);
    return value != nullptr && value->is_string() ? value->as_string() : std::string();
}

portus::Json as_params(const Json& value) { return portus::Json::parse(lapilli::json::stringify(value)); }

} // namespace

std::vector<celeritas::Operation> SiteBuilds::operations(chain::OwnWork& work) {
    return {work.operation(chain::kSiteBuildRequest, [this](const auto& asked, const auto& reply) { request(asked, reply); }),
            work.operation(chain::kSiteBuildRead, [this](const auto& asked, const auto& reply) { read(asked, reply); })};
}

std::string SiteBuilds::payload_of(const std::string& peer_id, const chain::FileNote& note) const {
    const auto link = deps_.client->link_of(peer_id);
    if (!link) throw std::runtime_error("peer_not_registered");
    const TempFolder folder("excubitor-build-take-");
    const std::string path = folder.file("payload.json");
    deps_.client->fetch(*link, note, "", path);
    return lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(path), kMaxBodyBytes);
}

void SiteBuilds::request(const celeritas::Request& request, const celeritas::Reply& reply) const {
    const auto* ctx = request.params.find("ctx");
    const auto context = portus::parse_chain_context(ctx != nullptr ? *ctx : portus::Json());
    if (!context.value) return refuse(reply, OwnError::invalid_argument, context.problem);
    const auto* payload = request.params.find("payload");
    const auto note = chain::FileNote::read(payload != nullptr ? *payload : portus::Json());
    if (!note || note->bytes > kMaxBodyBytes) return refuse(reply, OwnError::invalid_argument, "payload is no file, or too large a one");
    const std::string& service = request.caller.service;
    // The file has another name each time it is offered.
    const auto number = operations::chain_operation_of(operations::kBuildAction);
    const auto digest = portus::chain_request_digest(number, 1, portus::Json::object({{"sha256", note->sha256}}));
    chain::OwnStart start{number, 1, *context.value, digest, [](const portus::ChainKey&) {}};
    if (!deps_.chains->known({service, context.value->chain, context.value->call})) {
        const ReceiveDeps& receive = deps_.receive;
        if (!executor_place(*receive.env, receive.is_mac)) return (void)reply.refuse(link_refusal(Rejection{503, "macos_executor_not_configured"}));
        const auto admitted = deps_.auth->linked(service, text_of(request.params, "grant"), deps_.is_key_of);
        if (const auto* refused = std::get_if<Refusal>(&admitted)) return (void)reply.refuse(link_refusal(*refused));
        const auto& caller = std::get<Caller>(admitted);
        const auto scope = operations::scope_of({false, operations::kBuildService}, operations::kBuildAction);
        if (!caller.permits(scope.action, scope.resource, receive.accept.now_ms())) return (void)reply.refuse(link_refusal(Refusal{403, "operation_grant_required"}));

        const Json body = lapilli::json::try_parse(payload_of(caller.peer_id, *note)).value_or(Json(nullptr));
        operations::Requester requester;
        requester.requested_by = caller.subject.value_or(caller.peer_name);
        requester.peer_id = caller.peer_id;
        requester.request_digest = note->sha256;
        requester.expires_at = caller.expires_at;
        requester.authorize = [again = caller.reauthorize, scope, now_ms = receive.accept.now_ms] { return again().permits(scope.action, scope.resource, now_ms()); };
        // The asking site knows a build under the operation's own name, which it could tell before.
        if (body.is_object() && body.contains("request") && body["request"].is_object()) requester.approval = operation_id_of(fields::text_or_empty(body["request"], "requestId"));
        auto received = receive_build(body, std::move(requester), receive);
        if (const auto* rejection = std::get_if<Rejection>(&received)) return (void)reply.refuse(link_refusal(*rejection));
        // It came in before under another name, or before this machine started again: how it goes is asked with site.build.read.
        if (std::holds_alternative<Record>(received)) return (void)reply.refuse(link_refusal(Rejection{409, "build_known_already"}));
        const auto build = std::make_shared<const ReceivedBuild>(std::move(std::get<ReceivedBuild>(received)));
        start.run = [build, store = receive.accept.store, inner = deps_.operations->run(build->prepared, build->requester)](const portus::ChainKey& key) {
            inner(key);
            build->keep(*store);
        };
    }
    chain::start_chain(*deps_.chains, *deps_.carriage, service, reply, std::move(start));
}

void SiteBuilds::read(const celeritas::Request& request, const celeritas::Reply& reply) const {
    const std::string& service = request.caller.service;
    const auto admitted = deps_.auth->linked(service, text_of(request.params, "grant"), deps_.is_key_of);
    if (const auto* refused = std::get_if<Refusal>(&admitted)) return (void)reply.refuse(link_refusal(*refused));
    const auto& caller = std::get<Caller>(admitted);
    if (!caller.may_monitor(deps_.receive.accept.now_ms())) return (void)reply.refuse(link_refusal(Refusal{403, "forbidden"}));
    const auto report = report_build(text_of(request.params, "id"), caller.peer_id, *deps_.receive.accept.store);
    if (const auto* rejection = std::get_if<Rejection>(&report)) return (void)reply.refuse(link_refusal(*rejection));
    const auto& build = std::get<BuildReport>(report);
    auto out = portus::Json::object({{"operation", as_params(build.operation)}});
    if (build.directory) {
        out.set("result", as_params(read_build_json(node_path::join(*build.directory, "result.json"), kMaxRequestBytes)));
        // The log stays where it is: a build's folder is kept.
        out.set("log", deps_.files->hold(service, node_path::join(*build.directory, "build.log"), nullptr).json());
    }
    const auto encoded = portus::cbor_encode(out);
    if (!encoded.bytes) return refuse(reply, OwnError::unavailable);
    (void)reply.finish(*encoded.bytes);
}

} // namespace excubitor::revisor_build
