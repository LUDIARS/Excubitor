// Domain: federation
#include "federation/peer_states.hpp"

#include "catalog/zod.hpp"
#include "common/json_fields.hpp"

#include <algorithm>

namespace excubitor::federation {
namespace {

using zod::SchemaPtr;

SchemaPtr operation_schema() {
    const auto text = zod::string();
    const auto maybe_number = zod::nullable(zod::number());
    return zod::object({
        {"id", text},
        {"requested_by", text},
        {"target", zod::union_of({zod::object({{"kind", zod::enumeration({"service"})}, {"code", zod::string({.min = 1, .max = 200})}}),
                                  zod::object({{"kind", zod::enumeration({"excubitor"})}})})},
        {"action", zod::enumeration({"update", "restart", "deploy", "reflect", "start", "stop", "stash", "bootstrap", "data-export", "data-import",
                                     "concordia-federation-site", "revisor-build"})},
        {"status", zod::enumeration({"queued", "running", "restarting", "succeeded", "failed"})},
        {"source", zod::enumeration({"origin", "mesh"})},
        {"error", zod::nullable(text)},
        {"last_step", zod::nullable(text)},
        {"created_at", zod::number()},
        {"started_at", maybe_number},
        {"finished_at", maybe_number},
    });
}

SchemaPtr service_schema() {
    const auto text = zod::string();
    const auto maybe_text = zod::nullable(text);
    const auto maybe_number = zod::nullable(zod::number());
    return zod::object({
        {"code", text},
        {"name", text},
        {"project_code", maybe_text},
        {"repository", zod::optional(zod::nullable(zod::string({.pattern = kRepositoryPattern})))},
        {"server_install_candidate", zod::optional(zod::boolean())},
        {"kind", zod::enumeration({"managed", "observed"})},
        {"covered", zod::boolean()},
        {"source", zod::enumeration({"catalog", "override"})},
        {"state", text},
        {"port", maybe_number},
        {"git_branch", maybe_text},
        {"startup", zod::optional(zod::nullable(zod::boolean()))},
        {"health", zod::object({{"state", zod::enumeration({"up", "down", "unmonitored", "unknown"})},
                                {"reason", maybe_text},
                                {"detail", maybe_text},
                                {"checked_at", maybe_number},
                                {"reported_version", maybe_text}})},
    });
}

SchemaPtr node_info_schema() {
    const auto text = zod::string();
    const auto maybe_text = zod::nullable(text);
    const auto number = zod::number();
    return zod::object({
        {"node", text},
        {"excubitor", zod::object({{"version", text}, {"git_branch", maybe_text}, {"git_hash", maybe_text}, {"started_at", number}})},
        {"platform", zod::object({{"os", text}, {"release", text}, {"arch", text}, {"hostname", text}, {"node_version", text}})},
        {"listener", zod::object({{"enabled", zod::boolean()}, {"listening", zod::array(text)}, {"error", maybe_text}})},
        {"peers", zod::object({{"registered", number}, {"enabled", number}})},
        {"services", zod::object({{"catalog_total", number}, {"covered", number}, {"managed", number}})},
        {"update_source", zod::nullable(zod::enumeration({"origin", "mesh"}))},
    });
}

/** NodeHealthPayloadSchema */
const zod::Schema& payload_schema() {
    static const SchemaPtr schema = [] {
        const auto text = zod::string();
        const auto maybe_text = zod::nullable(text);
        const auto number = zod::number();
        const auto maybe_number = zod::nullable(number);
        return zod::object({
            {"schema", number},
            {"node", zod::string({.min = 1})},
            {"generated_at", number},
            {"scan", zod::object({{"started_at", maybe_number}, {"completed_at", maybe_number}, {"duration_ms", maybe_number}, {"interval_ms", maybe_number}})},
            {"summary", zod::object({{"service", zod::optional(text)},
                                     {"services_total", number},
                                     {"up", number},
                                     {"down", number},
                                     {"unknown", number},
                                     {"open_errors", number}})},
            {"host", zod::nullable(zod::object({
                {"used_mem_bytes", zod::optional(maybe_number)}, {"cpu_pct", zod::optional(maybe_number)},
                {"sampled_at", zod::optional(maybe_number)}, {"totalMemBytes", zod::optional(maybe_number)},
                {"freeMemBytes", zod::optional(maybe_number)}, {"cpuCount", zod::optional(maybe_number)}}))},
            {"services", zod::array(service_schema())},
            {"links", zod::array(zod::object({{"node", text},
                                              {"status", zod::enumeration({"up", "down", "unauthorized", "unregistered", "pending"})},
                                              {"latency_ms", maybe_number},
                                              {"checked_at", maybe_number},
                                              {"last_ok_at", maybe_number},
                                              {"error", maybe_text}}))},
            {"node_info", node_info_schema()},
            {"operations", zod::array(operation_schema())},
            {"alerts", zod::optional(zod::array(zod::object({{"key", zod::string({.min = 1, .max = 512})},
                                                             {"kind", zod::enumeration({"disk", "memory", "cpu"})},
                                                             {"level", zod::enumeration({"warn", "critical"})},
                                                             {"message", zod::string({.max = 1000})},
                                                             {"value_pct", number},
                                                             {"threshold_pct", number},
                                                             {"since", number}})))},
        });
    }();
    return *schema;
}

std::string failure_status(const PeerCallResult& result) {
    const auto code = fields::text(result.data, "error");
    if (result.refusal == PeerRefusal::unregistered) return "unregistered";
    if (result.denied()) return "unauthorized";
    if (!result.status) return is_local_monitoring_block(result.error) ? "unauthorized" : "down";
    if (*result.status == 503 && (code == "mesh_security_unavailable" || code == "authority_unavailable")) return "unauthorized";
    if (*result.status == 403 && code == "peer_not_registered") return "unregistered";
    return *result.status == 401 || *result.status == 403 ? "unauthorized" : "down";
}

} // namespace

std::string PeerState::node() const { return payload ? (*payload)["node"].get<std::string>() : name; }

bool PeerState::stale(long long now_ms, long long stale_after_ms) const {
    return !payload_received_at || now_ms - *payload_received_at > stale_after_ms;
}

Json PeerState::link() const {
    Json out = Json::object();
    out["node"] = node();
    out["status"] = status;
    out["latency_ms"] = fields::or_null(latency_ms);
    out["checked_at"] = fields::or_null(checked_at);
    out["last_ok_at"] = fields::or_null(last_ok_at);
    out["error"] = fields::or_null(error);
    return out;
}

bool is_local_monitoring_block(const std::optional<std::string>& error) {
    static const std::set<std::string> kErrors{
        "mesh_security_not_configured", "mesh_credential_not_configured", "peer_auth_not_configured", "mesh_https_required",
        "legacy_monitor_only", "legacy_monitor_migration_unreadable", "legacy_monitor_migration_invalid"};
    return error && kErrors.contains(*error);
}

PeerOutcome classify_peer_response(const PeerCallResult& result, long long latency_ms) {
    constexpr std::size_t kMaxAlerts = 64;
    PeerOutcome out;
    out.http_status = result.status;
    if (!result.ok) {
        out.status = failure_status(result);
        // No answer, no delay to speak of.
        if (result.status) out.latency_ms = latency_ms;
        out.error = result.error;
        return out;
    }
    out.status = "down";
    out.latency_ms = latency_ms;
    const Json* schema = fields::member(result.data, "schema");
    if (schema == nullptr || !schema->is_number() || schema->get<double>() != kHealthSchema) {
        out.error = "incompatible_health_schema";
        return out;
    }
    zod::Context context;
    auto parsed = zod::safe_parse(payload_schema(), result.data, context);
    if (parsed && fields::list(*parsed, "alerts").size() > kMaxAlerts) {
        context.issue("alerts: too many");
        parsed.reset();
    }
    if (!parsed) {
        out.error = "invalid_health_payload";
        return out;
    }
    (*parsed)["operations"] = Json::array();
    (*parsed)["links"] = Json::array();
    for (auto& service : (*parsed)["services"]) service["health"]["detail"] = nullptr;
    (*parsed)["node_info"]["listener"]["error"] = nullptr;
    out.ok = true;
    out.status = "up";
    out.payload = std::make_shared<const Json>(std::move(*parsed));
    return out;
}

void PeerStates::record(const RemotePeer& peer, const PeerOutcome& outcome, long long now_ms) {
    std::lock_guard lock(mutex_);
    PeerState& state = states_[peer.id];
    state.peer_id = peer.id;
    state.name = peer.name;
    state.status = outcome.status;
    state.latency_ms = outcome.latency_ms;
    state.checked_at = now_ms;
    state.error = outcome.error;
    if (outcome.ok) state.last_ok_at = now_ms;
    if (outcome.payload) {
        state.payload = outcome.payload;
        state.payload_received_at = now_ms;
    }
}

void PeerStates::forget(const std::string& id) {
    std::lock_guard lock(mutex_);
    states_.erase(id);
}

void PeerStates::prune(const std::set<std::string>& enabled) {
    std::lock_guard lock(mutex_);
    std::erase_if(states_, [&enabled](const auto& entry) { return !enabled.contains(entry.first); });
}

std::vector<PeerState> PeerStates::of(const std::vector<PeerIdentity>& peers) const {
    std::vector<PeerState> out;
    std::lock_guard lock(mutex_);
    for (const auto& peer : peers) {
        if (const auto found = states_.find(peer.id); found != states_.end()) {
            out.push_back(found->second);
            continue;
        }
        PeerState pending;
        pending.peer_id = peer.id;
        pending.name = peer.name;
        out.push_back(std::move(pending));
    }
    return out;
}

PeerOutcome probe_peer(const ProbeDeps& deps, const RemotePeer& peer, long long timeout_ms) {
    const long long started = deps.now_ms();
    const PeerCallResult result = deps.fetch(peer, timeout_ms);
    PeerOutcome outcome = classify_peer_response(result, std::max(0LL, deps.now_ms() - started));
    if (!deps.publish_result(peer, outcome, result.denied())) {
        return {.status = "unauthorized", .error = "peer_auth_not_configured"};
    }
    return outcome;
}

} // namespace excubitor::federation
