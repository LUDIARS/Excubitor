// Domain: intrusion
// @spec Existing public origin adoption
#include "intrusion/origins.hpp"

#include "common/json_fields.hpp"
#include "common/private_file.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <map>
#include <stdexcept>

namespace excubitor::intrusion {
namespace {

using fields::text_or_empty;

constexpr std::size_t kMostApprovals = 2000;

const Json* service_of(const Json& catalog, const std::string& code) {
    for (const Json& service : fields::list(catalog, "services")) {
        if (text_or_empty(service, "code") == code) return &service;
    }
    return nullptr;
}

std::optional<int> port_of(const Json& entry) {
    const auto port = fields::number(entry, "port");
    return port ? std::optional(static_cast<int>(*port)) : std::nullopt;
}

Json canonical(const Json& value) {
    if (value.is_array()) {
        Json out = Json::array();
        for (const Json& item : value) out.push_back(canonical(item));
        return out;
    }
    if (!value.is_object()) return value;
    std::map<std::string, Json, lapilli::text::JsLess> sorted;
    for (const auto& [key, item] : value.items()) sorted[key] = canonical(item);
    Json out = Json::object();
    for (auto& [key, item] : sorted) out[key] = std::move(item);
    return out;
}

std::string digest(const Json& value) { return lapilli::crypto::sha256_hex(lapilli::json::stringify(canonical(value))); }

bool is_digest(const Json& value) {
    if (!value.is_string()) return false;
    const auto& text = value.get_ref<const std::string&>();
    return text.size() == 64 && text.find_first_not_of("0123456789abcdef") == std::string::npos;
}

bool is_approval(const Json& value) {
    const Json& hashes = fields::list(value, "hashes");
    return value.is_object() && value.size() == 2 && value.contains("fingerprint") && is_digest(value["fingerprint"]) && hashes.size() >= 2 &&
           hashes.size() <= 4 && std::all_of(hashes.begin(), hashes.end(), is_digest);
}

Json approval_json(const OriginApproval& approval) {
    Json out = Json::object();
    out["fingerprint"] = approval.fingerprint;
    out["hashes"] = approval.hashes;
    return out;
}

/** JavaScript's `if (value)`. */
bool truthy(const Json& value) {
    if (value.is_null()) return false;
    if (value.is_boolean()) return value.get<bool>();
    if (value.is_string()) return !value.get_ref<const std::string&>().empty();
    if (value.is_number()) return value.get<double>() != 0;
    return true;
}

/** Cloudflare checks who asks before the request comes here. */
bool has_access(const Json& options) {
    const Json* access = fields::member(options, "access");
    const Json* team = access == nullptr ? nullptr : fields::member(*access, "teamName");
    return access != nullptr && fields::is_true(*access, "required") && !fields::list(*access, "audTag").empty() && team != nullptr && truthy(*team);
}

/** The options that count for a rule: its own over the general ones. */
Json effective_options(const Json& rule, const Json& config) {
    Json out = origin_options(config);
    const Json own = origin_options(rule);
    for (const auto& [key, value] : own.items()) out[key] = value;
    return out;
}

Json closed(Json rule) {
    rule["service"] = "http_status:503";
    return rule;
}

/** The approval of a route whose rule still is what the settings say it was. Throws when it is not. */
OriginApproval approve(const Json& snapshot, const Json& rule, const Route& route, const std::string& fingerprint, bool management, int port) {
    const std::string hash = public_rule_hash(rule, snapshot);
    if (hash != route.adopt->source_hash) throw std::runtime_error("existing origin source proof mismatch");
    const Json options = effective_options(rule, snapshot);
    const auto origin = lapilli::url::parse(route.origin);
    const auto server_name = options.find("originServerName");
    const bool other_name = route.origin.starts_with("https:") && server_name != options.end() && truthy(*server_name) &&
                            (!origin || *server_name != Json(origin->hostname));
    if (fields::is_true(options, "http2Origin") || other_name) throw std::runtime_error("origin transport options require a separate migration");
    if (management && !has_access(options)) throw std::runtime_error("existing management route requires Cloudflare Access validation");
    // Checks the origin and its Host too.
    const Json planned = plan_gateway_routes(snapshot, {route}, {route.adopt->tunnel_id, {route.hostname}}, port);
    for (const Json& entry : fields::list(planned, "ingress")) {
        if (!is_rule_of(entry, route)) continue;
        return {fingerprint, {hash, public_rule_hash(entry, snapshot), public_rule_hash(closed(rule), snapshot), public_rule_hash(closed(entry), snapshot)}};
    }
    throw std::runtime_error("migration rule missing");
}

} // namespace

std::set<std::string> validate_origin_targets(const Json& catalog, const Config& config, int gateway_port) {
    const Json* self = service_of(catalog, "excubitor");
    const auto own_port = self == nullptr ? std::nullopt : port_of(*self);
    std::set<int> forbidden{gateway_port};
    if (self != nullptr) {
        for (const Json& entry : fields::list(*self, "ports")) {
            if (const auto port = port_of(entry); port && port != own_port) forbidden.insert(*port);
        }
    }
    std::set<std::string> management;
    for (const Route& route : config.routes) {
        const auto port = private_http_port(route.origin);
        if (port && forbidden.contains(*port)) throw std::runtime_error("gateway/federation origin is forbidden");
        if (port && port == own_port) {
            const auto origin = lapilli::url::parse(route.origin);
            if (route.service != "excubitor" || !origin || origin->hostname != "127.0.0.1" || !route.adopt || route.route_key.empty()) {
                throw std::runtime_error("management origin requires explicit existing-route adoption");
            }
            management.insert(route.route_key);
        } else if (!route.adopt) {
            const Json* service = service_of(catalog, route.service);
            bool known = service != nullptr && port && port_of(*service) == port;
            if (service != nullptr && port) {
                for (const Json& entry : fields::list(*service, "ports")) known = known || port_of(entry) == port;
            }
            if (!known) throw std::runtime_error("origin must match its catalog service");
        }
    }
    return management;
}

std::string public_rule_hash(const Json& rule, const Json& config) {
    Json value = Json::object();
    value["rule"] = rule;
    const auto general = config.find("originRequest");
    value["originRequest"] = general == config.end() ? Json(nullptr) : *general;
    return digest(value);
}

Json OriginApprovals::read() const {
    const auto file = lapilli::fs::read_file(lapilli::fs::from_utf8(path_), 16u << 20);
    if (file.status == lapilli::fs::ReadStatus::missing) return lapilli::json::parse(R"({"version":1,"receipts":{}})");
    if (file.status != lapilli::fs::ReadStatus::ok) throw std::runtime_error("origin approvals: " + file.error);
    Json document = lapilli::json::parse(file.bytes);
    const Json* receipts = fields::member(document, "receipts");
    if (!document.is_object() || document.size() != 2 || fields::number(document, "version") != 1 || receipts == nullptr || !receipts->is_object() ||
        !std::all_of(receipts->begin(), receipts->end(), is_approval)) {
        throw std::runtime_error("origin approvals are unreadable");
    }
    if (receipts->size() > kMostApprovals) throw std::runtime_error("origin approval capacity exceeded");
    return document;
}

std::optional<OriginApproval> OriginApprovals::get(const std::string& key) const {
    const Json document = read();
    const Json* found = fields::member(document["receipts"], key.c_str());
    if (found == nullptr) return std::nullopt;
    return OriginApproval{found->at("fingerprint").get<std::string>(), found->at("hashes").get<std::vector<std::string>>()};
}

void OriginApprovals::save(const std::string& key, const OriginApproval& approval) const {
    Json document = read();
    Json& receipts = document["receipts"];
    const Json wanted = approval_json(approval);
    if (const Json* old = fields::member(receipts, key.c_str())) {
        if (*old != wanted) throw std::runtime_error("origin approval already differs");
        return;
    }
    if (receipts.size() >= kMostApprovals) throw std::runtime_error("origin approval capacity exceeded");
    receipts[key] = wanted;
    replace_private_file(path_, lapilli::json::stringify(document));
}

void verify_existing_origins(const TunnelControl& api, const Config& config, int port, const OriginApprovals& approvals,
                             const std::set<std::string>& management_keys, bool record_new) {
    std::map<std::string, Json> snapshots;
    for (const Route& route : config.routes) {
        if (!route.adopt) continue;
        const std::string& tunnel = route.adopt->tunnel_id;
        if (!snapshots.contains(tunnel)) snapshots[tunnel] = api.read(tunnel);
        const Json& snapshot = snapshots[tunnel];
        std::vector<const Json*> matches;
        for (const Json& rule : fields::list(snapshot, "ingress")) {
            if (is_rule_of(rule, route)) matches.push_back(&rule);
        }
        if (matches.size() != 1 || route.route_key.empty()) throw std::runtime_error("existing origin rule is missing or ambiguous");
        const bool management = management_keys.contains(route.route_key);
        Json subject = Json::object();
        subject["route"] = route.document;
        subject["management"] = management;
        subject["gatewayPort"] = port;
        const std::string fingerprint = digest(subject);
        const std::string key = tunnel + "/" + route.route_key;
        if (const auto approved = approvals.get(key)) {
            const std::string hash = public_rule_hash(*matches.front(), snapshot);
            const bool known = std::find(approved->hashes.begin(), approved->hashes.end(), hash) != approved->hashes.end();
            if (approved->fingerprint != fingerprint || !known) throw std::runtime_error("approved origin or tunnel policy changed");
            continue;
        }
        if (!record_new) throw std::runtime_error("recorded origin approval is missing");
        approvals.save(key, approve(snapshot, *matches.front(), route, fingerprint, management, port));
    }
}

} // namespace excubitor::intrusion
