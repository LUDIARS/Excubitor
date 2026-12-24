// Domain: http-api
#include "backend/netwatch_routes.hpp"

#include "common/body_reader.hpp"
#include "common/json_fields.hpp"
#include "process/process_log.hpp"

#include <lapilli/js_math.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <regex>
#include <variant>

namespace excubitor::backend {
namespace {

using lapilli::Json;

LocalResponse error(int status, const std::string& message) { return json_response(Json{{"error", message}}, status); }

Json time_or_null(const std::optional<long long>& ms) { return ms ? Json(process::iso_time(*ms)) : Json(nullptr); }

/** ?limit=: `fallback` without it, nullopt when it is no whole number in 1..most. */
std::optional<std::size_t> limit_of(const ApiRequest& request, std::size_t fallback, std::size_t most) {
    const auto text = request.query_value("limit");
    if (!text) return fallback;
    const double number = lapilli::js_math::js_to_number(*text);
    if (!lapilli::js_math::js_is_integer(number) || number < 1 || number > static_cast<double>(most)) return std::nullopt;
    return static_cast<std::size_t>(number);
}

std::string actor_of(const ApiRequest& request) { return lapilli::text::js_slice(request.actor(), 0, 100); }

// --- What was seen ---------------------------------------------------------------------------------

Json destination_json(const netwatch::AssessedDestination& item) {
    const auto& destination = item.destination;
    Json owners = Json::array();
    for (const auto& owner : destination.owners) {
        owners.push_back(Json{{"pid", owner.pid}, {"name", fields::or_null(owner.name)}, {"service", fields::or_null(owner.service)}});
    }
    Json out = Json::object();
    out["remote"] = destination.remote;
    out["scope"] = netwatch::scope_name(destination.scope);
    out["country"] = fields::or_null(destination.country);
    out["locality"] = destination.locality;
    out["domains"] = destination.domains;
    out["ports"] = destination.ports;
    out["kinds"] = destination.kinds;
    out["first_seen_at"] = process::iso_time(destination.first_seen_ms);
    out["last_seen_at"] = process::iso_time(destination.last_seen_ms);
    out["packets"] = destination.packets;
    out["owners"] = std::move(owners);
    out["services"] = item.services;
    out["suspicious_reasons"] = item.reasons;
    return out;
}

Json status_json(const netwatch::NetwatchSnapshot& snapshot) {
    Json counts = Json{{"foreign", 0}, {"domestic", 0}, {"unknown", 0}, {"local", 0}};
    long long suspicious = 0;
    long long services = 0;
    for (const auto& item : snapshot.destinations) {
        counts[item.destination.locality] = counts[item.destination.locality].get<long long>() + 1;
        if (!item.reasons.empty()) ++suspicious;
        if (!item.services.empty()) ++services;
    }
    const auto& attribution = snapshot.attribution;
    Json out = Json::object();
    out["state"] = snapshot.status.state;
    out["reason"] = fields::or_null(snapshot.status.reason);
    out["pid"] = fields::or_null(snapshot.status.pid);
    out["started_at"] = time_or_null(snapshot.status.started_at_ms);
    out["stderr_tail"] = snapshot.status.error_tail;
    out["home_country"] = fields::or_null(snapshot.home_country);
    out["public_observed"] = snapshot.public_observed;
    out["public_without_country"] = snapshot.public_without_country;
    out["unparsed_lines"] = snapshot.unparsed_lines;
    out["destinations"] = std::move(counts);
    out["suspicious"] = suspicious;
    out["service_destinations"] = services;
    Json owners = Json::object();
    owners["state"] = attribution.state;
    owners["reason"] = fields::or_null(attribution.reason);
    owners["last_refresh_at"] = time_or_null(attribution.last_refresh_ms);
    owners["attributed"] = attribution.attributed;
    owners["expired"] = attribution.expired;
    owners["pending"] = attribution.pending;
    out["attribution"] = std::move(owners);
    return out;
}

LocalResponse destinations_answer(const ApiRequest& request, const std::function<netwatch::NetwatchSnapshot()>& snapshot) {
    const auto locality = request.query_value("locality");
    if (locality && *locality != "foreign" && *locality != "domestic" && *locality != "unknown" && *locality != "local") {
        return error(400, "locality must be one of foreign, domestic, unknown, local");
    }
    const auto limit = limit_of(request, 200, 5000);
    if (!limit) return error(400, "limit must be an integer between 1 and 5000");
    bool flags[2] = {false, false};
    const char* names[2] = {"suspicious", "include_services"};
    for (std::size_t i = 0; i < 2; ++i) {
        const auto value = request.query_value(names[i]);
        if (value && *value != "true" && *value != "false") return error(400, std::string(names[i]) + " must be true or false");
        flags[i] = value == "true";
    }
    long long total = 0;
    Json list = Json::array();
    for (const auto& item : snapshot().destinations) {
        // An empty ?locality= was refused above.
        if (locality && item.destination.locality != *locality) continue;
        if ((flags[0] && item.reasons.empty()) || (!flags[1] && !item.services.empty())) continue;
        ++total;
        if (list.size() < *limit) list.push_back(destination_json(item));
    }
    Json out = Json::object();
    out["total"] = total;
    out["destinations"] = std::move(list);
    return json_response(out);
}

// --- What people added -----------------------------------------------------------------------------

/** `value_key` is what the entry is about: "value" of a block, "domain" of a rule. */
Json entry_json(const netwatch::TimedEntry& entry, const char* value_key) {
    Json out = Json::object();
    out["id"] = entry.id;
    if (!entry.kind.empty()) out["kind"] = entry.kind;
    out[value_key] = entry.value;
    out["reason"] = entry.reason;
    out["created_by"] = entry.created_by;
    out["created_at"] = process::iso_time(entry.created_at_ms);
    out["expires_at"] = time_or_null(entry.expires_at_ms);
    return out;
}

/** {"block": ...} or the refusal, with the entry in the way when there is one. */
LocalResponse change_answer(const netwatch::EntryChange& change, const char* name, const char* value_key, int status) {
    if (change.entry) {
        Json out = Json::object();
        out[name] = entry_json(*change.entry, value_key);
        return json_response(out, status);
    }
    Json out = Json{{"error", change.error}};
    if (change.existing) out["existing"] = entry_json(*change.existing, value_key);
    return json_response(out, change.status);
}

struct NewEntry {
    std::string kind;
    std::string value;
    std::string reason;
    std::optional<double> ttl_minutes;
};

/** The body of a POST, or the 400 for it. */
std::variant<NewEntry, LocalResponse> read_new_entry(const ApiRequest& request, const char* value_key, std::size_t longest, bool with_kind) {
    const auto body = lapilli::json::try_parse(request.http.body);
    if (!body) return error(400, "JSON の本文が要る");
    fields::BodyReader reader(*body);
    const auto kind = with_kind ? reader.choice("kind", {"address", "program"}) : std::nullopt;
    const auto value = reader.text(value_key, {.trim = false, .min = 1, .max = longest});
    const auto reason = reader.text("reason", {.trim = true, .min = 1, .max = 200});
    const auto ttl = reader.optional_positive_integer("ttl_minutes");
    std::vector<std::string> keys{value_key, "reason", "ttl_minutes"};
    if (with_kind) keys.emplace_back("kind");
    reader.strict(keys);
    if (!reader.ok()) return error(400, reader.issue_line());
    return NewEntry{kind.value_or(""), *value, *reason, ttl};
}

bool is_id(const std::string& text) {
    static const std::regex kId("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$");
    return std::regex_match(text, kId);
}

LocalResponse blocks_answer(const netwatch::Blocks& blocks) {
    const auto overview = blocks.overview();
    Json list = Json::array();
    for (const auto& entry : overview.blocks) {
        const auto enforcement = netwatch::enforcement_of(entry.id, overview.sync);
        Json item = entry_json(entry, "value");
        item["enforcement"] = enforcement.state;
        item["enforcement_reason"] = fields::or_null(enforcement.reason);
        list.push_back(std::move(item));
    }
    Json out = Json::object();
    out["state"] = overview.state;
    out["reason"] = fields::or_null(overview.reason);
    out["sync"] = nullptr;
    if (overview.sync) {
        out["sync"] = Json{{"state", overview.sync->state}, {"reason", fields::or_null(overview.sync->reason)}, {"synced_at", time_or_null(overview.sync->synced_at_ms)}};
    }
    out["blocks"] = std::move(list);
    return json_response(out);
}

// --- The DNS filter --------------------------------------------------------------------------------

LocalResponse filter_status_answer(const dnsfilter::DnsFilter& filter) {
    const auto status = filter.status();
    const auto& counters = status.counters;
    Json out = Json::object();
    out["state"] = status.state;
    out["reason"] = fields::or_null(status.reason);
    out["config_error"] = fields::or_null(status.config_error);
    out["listen"] = status.listen;
    out["upstream"] = fields::or_null(status.upstream);
    out["counters"] = Json{{"total", counters.total},     {"allowed", counters.allowed}, {"blocked", counters.blocked},
                           {"failed", counters.failed},   {"refused", counters.refused}, {"malformed", counters.malformed}};
    out["in_flight"] = status.in_flight;
    out["rules"] = Json{{"api", status.api_rules}, {"config", status.config_rules}, {"doh", status.doh_rules}, {"allowed", status.allowed_rules}};
    return json_response(out);
}

Json query_json(const dnsfilter::QueryRecord& record) {
    Json out = Json::object();
    out["at"] = process::iso_time(record.at_ms);
    out["client"] = record.client;
    out["transport"] = record.transport;
    out["name"] = record.name;
    out["type"] = record.type;
    out["action"] = record.action;
    out["rule"] = fields::or_null(record.rule);
    out["source"] = fields::or_null(record.source);
    out["rcode"] = record.code;
    out["detail"] = fields::or_null(record.detail);
    out["elapsed_ms"] = record.elapsed_ms;
    return out;
}

LocalResponse queries_answer(const ApiRequest& request, const dnsfilter::DnsFilter& filter) {
    const auto limit = limit_of(request, 100, 1000);
    if (!limit) return error(400, "limit は 1〜1000");
    const auto action = request.query_value("action");
    if (action && *action != "allowed" && *action != "blocked" && *action != "failed") return error(400, "action は allowed / blocked / failed");
    const std::string name = lapilli::text::ascii_lower(lapilli::text::js_trim(request.query_value("name").value_or("")));
    Json list = Json::array();
    for (const auto& record : filter.queries(*limit, [&](const dnsfilter::QueryRecord& record) {
             return (!action || record.action == *action) && record.name.find(name) != std::string::npos;
         })) {
        list.push_back(query_json(record));
    }
    Json out = Json::object();
    out["queries"] = std::move(list);
    return json_response(out);
}

LocalResponse rules_answer(const dnsfilter::DnsFilter& filter) {
    const auto rules = filter.rules();
    Json list = Json::array();
    for (const auto& entry : rules.rules) list.push_back(entry_json(entry, "domain"));
    Json out = Json::object();
    out["state"] = rules.state;
    out["reason"] = fields::or_null(rules.reason);
    out["rules"] = std::move(list);
    return json_response(out);
}

} // namespace

void add_netwatch_routes(ApiRouter& router, std::function<netwatch::NetwatchSnapshot()> snapshot, netwatch::Blocks& blocks) {
    router.add("GET", "/api/v1/netwatch/status", [snapshot](const ApiRequest&) { return json_response(status_json(snapshot())); });
    router.add("GET", "/api/v1/netwatch/destinations", [snapshot](const ApiRequest& request) { return destinations_answer(request, snapshot); });
    router.add("GET", "/api/v1/netwatch/blocks", [&blocks](const ApiRequest&) { return blocks_answer(blocks); });
    router.add("POST", "/api/v1/netwatch/blocks", [&blocks](const ApiRequest& request) {
        const auto body = read_new_entry(request, "value", 512, true);
        if (const auto* refusal = std::get_if<LocalResponse>(&body)) return *refusal;
        const auto& entry = std::get<NewEntry>(body);
        return change_answer(blocks.add(entry.kind, entry.value, entry.reason, entry.ttl_minutes, actor_of(request)), "block", "value", 201);
    });
    router.add("DELETE", "/api/v1/netwatch/blocks/:id", [&blocks](const ApiRequest& request) {
        if (!is_id(request.param("id"))) return error(400, "id は UUID");
        return change_answer(blocks.remove(request.param("id")), "block", "value", 200);
    });
}

void add_dns_filter_routes(ApiRouter& router, dnsfilter::DnsFilter& filter) {
    router.add("GET", "/api/v1/dns-filter/status", [&filter](const ApiRequest&) { return filter_status_answer(filter); });
    router.add("GET", "/api/v1/dns-filter/queries", [&filter](const ApiRequest& request) { return queries_answer(request, filter); });
    router.add("GET", "/api/v1/dns-filter/rules", [&filter](const ApiRequest&) { return rules_answer(filter); });
    router.add("POST", "/api/v1/dns-filter/rules", [&filter](const ApiRequest& request) {
        const auto body = read_new_entry(request, "domain", 260, false);
        if (const auto* refusal = std::get_if<LocalResponse>(&body)) return *refusal;
        const auto& entry = std::get<NewEntry>(body);
        return change_answer(filter.add_rule(entry.value, entry.reason, entry.ttl_minutes, actor_of(request)), "rule", "domain", 201);
    });
    router.add("DELETE", "/api/v1/dns-filter/rules/:id", [&filter](const ApiRequest& request) {
        if (!is_id(request.param("id"))) return error(400, "id は UUID");
        return change_answer(filter.remove_rule(request.param("id")), "rule", "domain", 200);
    });
}

} // namespace excubitor::backend
