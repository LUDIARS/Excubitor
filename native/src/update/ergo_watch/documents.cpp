// Domain: update
// @spec Ergo package update delivery
#include "update/ergo_watch/documents.hpp"

#include "catalog/zod.hpp"
#include "common/local_time.hpp"
#include "common/node_path.hpp"

#include <lapilli/fs.hpp>

#include <filesystem>
#include <optional>
#include <stdexcept>

namespace excubitor::ergo_watch {
namespace {

using namespace zod;

constexpr std::size_t kMaxFile = 64u << 20;

SchemaPtr defaulted(SchemaPtr inner, Json value) { return with_default(std::move(inner), std::move(value)); }
SchemaPtr text(const char* value = "") { return defaulted(string(), value); }
SchemaPtr maybe_whole() { return defaulted(nullable(number({.integer = true})), nullptr); }
SchemaPtr version_one() {
    return refined(number(), [](const Json& value) { return value == 1; }, "Invalid literal value, expected 1");
}

SchemaPtr sources() {
    const auto state = with_catch(enumeration({"ok", "unavailable", "off"}), "off");
    return object({{"concordia", state}, {"revisor", state}});
}
Json no_sources() {
    Json out = Json::object();
    out["concordia"] = "off";
    out["revisor"] = "off";
    return out;
}

std::vector<std::pair<std::string, SchemaPtr>> candidate_fields() {
    return {{"dependency", string()},
            {"kind", enumeration({"tag", "track", "off-main", "run", "review", "merged"})},
            {"subject", text()},
            {"from_rev", text()},
            {"from_tag", text()},
            {"to_rev", text()},
            {"to_tag", text()},
            {"behind", maybe_whole()},
            {"warning", defaulted(boolean(), false)},
            {"strict_ok", defaulted(boolean(), false)},
            {"next", text()},
            {"origin", optional(enumeration({"pf", "ai", "human", "unknown"}))},
            {"trigger", text()},
            {"review", maybe_whole()},
            {"head", text()}};
}

SchemaPtr with_candidate(std::vector<std::pair<std::string, SchemaPtr>> more) {
    auto all = candidate_fields();
    all.insert(all.end(), more.begin(), more.end());
    return object(std::move(all));
}

SchemaPtr events_schema() {
    const auto event = with_candidate({{"id", string()}, {"host", string()}, {"code", text()}, {"owner", text()}, {"private", defaulted(boolean(), false)},
                                       {"as_of", text()}, {"at", text()}, {"since_notified", maybe_whole()}});
    return object({{"schema", version_one()}, {"generated_at", string()}, {"hosts", defaulted(array(string()), Json::array())},
                   {"events", array(event)}, {"sources", defaulted(sources(), no_sources())}});
}

SchemaPtr report_schema() {
    const auto pending = with_candidate({{"id", text()}, {"first_seen", text()}});
    return object({{"schema", version_one()}, {"host", string()}, {"generated_at", string()},
                   {"pending", defaulted(array(pending), Json::array())}, {"sources", defaulted(sources(), no_sources())}});
}

SchemaPtr state_schema() {
    const auto count = defaulted(number({.integer = true, .nonnegative = true}), 0);
    const auto message = object({{"channel", enumeration({"public", "private"})}, {"content", string()}});
    const auto batch = object({{"run_id", string({.min = 1, .max = 128})},
                               {"messages", array(object({{"text", string({.min = 1})}, {"private", boolean()}}), 1)}});
    return object({{"schema", version_one()},
                   {"last_summary_date", defaulted(nullable(string()), nullptr)},
                   {"since_summary", defaulted(object({{"public", count}, {"private", count}}), Json::object())},
                   {"outbox", defaulted(array(message), Json::array())},
                   {"concordia_outbox", defaulted(array(batch), Json::array())}});
}

std::string events_path(const std::string& out_dir) { return node_path::join(out_dir, "events.json"); }
std::string state_path(const std::string& state_dir) { return node_path::join(state_dir, "excubitor-delivery.json"); }

/** The document at `path` in the schema's shape; nullopt when it is missing, broken or something else. */
std::optional<Json> read_document(const std::string& path, const SchemaPtr& schema) {
    const auto file = lapilli::fs::read_file(lapilli::fs::from_utf8(path), kMaxFile);
    if (file.status != lapilli::fs::ReadStatus::ok) return std::nullopt;
    try {
        Context context;
        return safe_parse(*schema, lapilli::json::parse(file.bytes), context);
    } catch (const lapilli::json::JsonError&) {
        return std::nullopt;
    }
}

} // namespace

Json parse_events(const Json& document) {
    Context context;
    auto events = safe_parse(*events_schema(), document, context);
    if (!events) throw std::runtime_error("events.json is not valid: " + context.first_issue().value_or("unknown"));
    return std::move(*events);
}

Json read_events_file(const std::string& out_dir) {
    return parse_events(lapilli::json::parse(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(events_path(out_dir)), kMaxFile)));
}

void clear_events_file(const std::string& out_dir) { std::filesystem::remove(lapilli::fs::from_utf8(events_path(out_dir))); }

Json read_host_report(const std::string& dir) {
    return read_document(node_path::join(node_path::join(dir, ".ergo"), "watch-report.json"), report_schema()).value_or(Json(nullptr));
}

Json read_delivery_state(const std::string& state_dir) {
    if (auto state = read_document(state_path(state_dir), state_schema())) return std::move(*state);
    Json fresh = Json::object();
    fresh["schema"] = 1;
    Context context;
    return *safe_parse(*state_schema(), fresh, context);
}

void write_delivery_state(const std::string& state_dir, const Json& state) {
    lapilli::fs::write_file_atomic(lapilli::fs::from_utf8(state_path(state_dir)), lapilli::json::stringify(state, 2) + "\n");
}

std::string local_date(long long now_ms) {
    const std::tm parts = local_time(now_ms);
    const auto two = [](int value) { return (value < 10 ? "0" : "") + std::to_string(value); };
    return std::to_string(parts.tm_year + 1900) + "-" + two(parts.tm_mon + 1) + "-" + two(parts.tm_mday);
}

bool is_summary_due(const Json& state, long long now_ms, int summary_hour) {
    return state["last_summary_date"] != local_date(now_ms) && local_time(now_ms).tm_hour >= summary_hour;
}

} // namespace excubitor::ergo_watch
