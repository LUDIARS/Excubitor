// Domain: viewer
#include "viewer/manifest.hpp"

#include "catalog/zod.hpp"
#include "common/json_fields.hpp"
#include "common/private_file.hpp"

#include <lapilli/fs.hpp>

#include <algorithm>
#include <set>
#include <stdexcept>

namespace excubitor::viewer {
namespace {

constexpr long long kGoodFor = 30'000;
constexpr const char* kMonitorHref = "/viewer/apps/excubitor/";

zod::SchemaPtr projects_schema() {
    const auto text = zod::string();
    const auto text_or_null = zod::nullable(zod::string());
    const auto number_or_null = zod::nullable(zod::number());
    const auto flag_or_null = zod::nullable(zod::boolean());
    const auto git = zod::object({{"branch", text_or_null}, {"hash", text_or_null}, {"dirty", flag_or_null}});
    const auto nothing = zod::refined(zod::unknown(), [](const Json& value) { return value.is_null(); }, "Expected null");
    const auto component = zod::object({{"code", text},
                                        {"name", text},
                                        {"disabled", zod::optional(zod::boolean())},
                                        {"component", text_or_null},
                                        {"runtime", text_or_null},
                                        {"state", text},
                                        {"port", number_or_null},
                                        {"git", git},
                                        {"package_version", text_or_null},
                                        {"monitor_only", zod::boolean()},
                                        {"host", nothing},
                                        {"last_seen_at", number_or_null},
                                        {"docker_id", text_or_null},
                                        {"health_ok", flag_or_null},
                                        {"health_checked_at", number_or_null}});
    return zod::object({{"projects", zod::array(zod::object({{"project_code", text}, {"project_name", text}, {"components", zod::array(component)}}))}});
}

zod::SchemaPtr manifest_schema() {
    const auto code = zod::string({.pattern = "^[a-zA-Z0-9][a-zA-Z0-9_-]*$"});
    const auto nothing = zod::refined(zod::unknown(), [](const Json& value) { return value.is_null(); }, "Expected null");
    const auto one = zod::refined(zod::number(), [](const Json& value) { return value == 1; }, "Expected 1");
    const auto entry = zod::object({{"code", code}, {"name", zod::string()}, {"href", zod::string()}, {"excludedReason", nothing}}, true);
    const auto target = zod::object({{"code", code}, {"prefix", zod::string()}, {"upstream", zod::string()}, {"origins", zod::record(zod::string())}}, true);
    return zod::object({{"version", one}, {"expiresAt", zod::number()}, {"entries", zod::array(entry)}, {"targets", zod::array(target)}, {"monitor", zod::optional(projects_schema())}}, true);
}

/** http://<this machine>:<port> without anything else. */
bool is_plain(const lapilli::url::Url& url) { return !url.port.empty() && url.username.empty() && url.password.empty() && url.search.empty() && url.hash.empty(); }

void check_origins(const Target& target, const std::set<std::string>& codes) {
    for (const auto& [origin, prefix] : target.origins) {
        const auto url = lapilli::url::parse(origin);
        const std::string start = "/viewer/apps/";
        if (!url || url->origin() != origin || (url->protocol != "http:" && url->protocol != "ws:") ||
            (url->hostname != "localhost" && url->hostname != "127.0.0.1" && url->hostname != "[::1]") || url->pathname != "/" || !is_plain(*url) || !prefix.starts_with(start) ||
            codes.count(prefix.substr(start.size())) == 0) {
            throw std::runtime_error("Invalid Viewer origin mapping");
        }
    }
}

} // namespace

const Target* Manifest::target(const std::string& code) const {
    const auto found = std::find_if(targets.begin(), targets.end(), [&code](const Target& target) { return target.code == code; });
    return found == targets.end() ? nullptr : &*found;
}

Manifest parse_manifest(const std::string& text, long long now_ms) {
    static const zod::SchemaPtr schema = manifest_schema();
    zod::Context context;
    const auto parsed = zod::safe_parse(*schema, lapilli::json::parse(text), context);
    if (!parsed) throw std::runtime_error("Invalid Viewer directory: " + context.first_issue().value_or(""));
    if ((*parsed)["expiresAt"].get<double>() <= static_cast<double>(now_ms)) throw std::runtime_error("Viewer directory expired");
    Manifest manifest;
    if (parsed->contains("monitor")) manifest.monitor = (*parsed)["monitor"];
    std::set<std::string> targets;
    for (const Json& given : (*parsed)["targets"]) {
        Target target;
        target.code = given["code"].get<std::string>();
        target.prefix = given["prefix"].get<std::string>();
        const auto url = lapilli::url::parse(given["upstream"].get<std::string>());
        if (!url || !targets.insert(target.code).second || target.prefix != "/viewer/apps/" + target.code || url->protocol != "http:" || url->hostname != "127.0.0.1" || !is_plain(*url)) {
            throw std::runtime_error("Invalid Viewer target");
        }
        target.upstream = *url;
        for (const auto& [origin, prefix] : given["origins"].items()) target.origins.emplace_back(origin, prefix.get<std::string>());
        manifest.targets.push_back(std::move(target));
    }
    std::set<std::string> entries;
    for (const Json& given : (*parsed)["entries"]) {
        Entry entry{given["code"].get<std::string>(), given["name"].get<std::string>(), given["href"].get<std::string>(), std::nullopt};
        const auto href = lapilli::url::parse("http://viewer.invalid" + entry.href);
        if (!entry.href.starts_with('/') || !href || entry.href != href->pathname + href->search + href->hash || !href->pathname.starts_with("/viewer/apps/" + entry.code + "/") ||
            !entries.insert(entry.code).second) {
            throw std::runtime_error("Invalid Viewer entry");
        }
        const bool is_target = targets.count(entry.code) > 0;
        if (entry.code == "excubitor") {
            if (manifest.monitor.is_null() || entry.href != kMonitorHref || is_target) throw std::runtime_error("Invalid Monitor entry");
        } else if (!is_target) {
            throw std::runtime_error("Missing Viewer target");
        }
        manifest.entries.push_back(std::move(entry));
    }
    for (const Target& target : manifest.targets) {
        if (entries.count(target.code) == 0) throw std::runtime_error("Unpublished Viewer target");
        check_origins(target, targets);
    }
    return manifest;
}

Manifest read_manifest(const std::string& file, long long now_ms) {
    constexpr std::size_t kMostBytes = 1024 * 1024;
    return parse_manifest(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(file), kMostBytes), now_ms);
}

Json monitor_snapshot(const Json& projects) {
    static const zod::SchemaPtr schema = projects_schema();
    zod::Context context;
    auto parsed = zod::safe_parse(*schema, Json{{"projects", projects}}, context);
    if (!parsed) throw std::runtime_error("the monitor has no such view: " + context.first_issue().value_or(""));
    return std::move(*parsed);
}

void publish_manifest(const std::string& file, const Json& catalog, const std::map<std::string, bool>& corpus, const Json& monitor, long long now_ms) {
    Json document = Json::object();
    document["version"] = 1;
    document["expiresAt"] = now_ms + kGoodFor;
    document["entries"] = Json::array();
    document["targets"] = Json::array();
    const auto add_entry = [&document](const std::string& code, const std::string& name, const std::string& href) {
        document["entries"].push_back(Json{{"code", code}, {"name", name}, {"href", href}, {"excludedReason", nullptr}});
    };
    for (const Entry& entry : viewer_entries(catalog, corpus)) {
        if (entry.excluded) continue;
        add_entry(entry.code, entry.name, entry.href);
        const auto target = viewer_target(catalog, corpus, entry.code);
        if (!target) continue;
        Json origins = Json::object();
        for (const auto& [origin, prefix] : target->origins) origins[origin] = prefix;
        document["targets"].push_back(Json{{"code", target->code}, {"prefix", target->prefix}, {"upstream", target->upstream.href()}, {"origins", std::move(origins)}});
    }
    if (!monitor.is_null()) {
        document["monitor"] = monitor;
        add_entry("excubitor", "Excubitor — Monitor", kMonitorHref);
    }
    replace_private_file(file, lapilli::json::stringify(document));
}

Json service_entries(const Manifest& manifest) {
    std::map<std::string, std::string> states;
    for (const Json& project : fields::list(manifest.monitor, "projects")) {
        for (const Json& component : project["components"]) states.emplace(component["code"].get<std::string>(), component["state"].get<std::string>());
    }
    Json out = Json::array();
    for (const Entry& entry : manifest.entries) {
        const auto found = states.find(entry.code);
        const std::string state = found == states.end() ? "" : found->second;
        const char* status = state == "running" ? "up" : state == "stopped" || state == "crashed" ? "down" : "unknown";
        out.push_back(Json{{"code", entry.code}, {"name", entry.name}, {"href", entry.href}, {"excludedReason", nullptr}, {"status", status}});
    }
    return out;
}

} // namespace excubitor::viewer
