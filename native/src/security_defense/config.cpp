// Domain: intrusion
#include "security_defense/config.hpp"

#include "catalog/zod.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"

#include <lapilli/fs.hpp>

#include <algorithm>
#include <set>
#include <stdexcept>

namespace excubitor::security_defense {
namespace {

using namespace zod;

const Schema& schema() {
    static const SchemaPtr kSchema = [] {
        const auto whole = [](double min, double max, int fallback) {
            return with_default(number({.integer = true, .min = min, .max = max}), Json(fallback));
        };
        const auto service = object({{"service", string({.pattern = "^[a-z0-9_-]{1,64}$"})},
                                     {"authPaths", with_default(array(string({.max = 512, .pattern = "^/[^?#]*$"}), std::nullopt, 20), Json::array())},
                                     {"requestsPerMinute", whole(10, 100000, 600)},
                                     {"authFailuresPerMinute", whole(2, 1000, 20)},
                                     {"notFoundPerMinute", whole(5, 1000, 60)}},
                                    true);
        return object({{"mode", with_default(enumeration({"observe", "enforce"}), Json("observe"))},
                       {"dailyHourJst", whole(0, 23, 9)},
                       {"blockSeconds", whole(10, 900, 60)},
                       {"services", with_default(array(service, std::nullopt, 200), Json::array())},
                       {"watchPaths", with_default(array(string({.min = 1, .max = 1024}), std::nullopt, 100), Json::array())}},
                      true);
    }();
    return *kSchema;
}

long long whole_number(const Json& object, const char* key) { return static_cast<long long>(fields::number(object, key).value_or(0)); }

} // namespace

Config parse_config(const Json& document) {
    Context context;
    const auto parsed = safe_parse(schema(), document, context);
    if (!parsed) throw std::runtime_error("security defense config: " + context.first_issue().value_or("invalid"));
    Config out;
    out.enforce = fields::text_or_empty(*parsed, "mode") == "enforce";
    out.daily_hour_jst = static_cast<int>(whole_number(*parsed, "dailyHourJst"));
    out.block_seconds = whole_number(*parsed, "blockSeconds");
    out.watch_paths = parsed->at("watchPaths").get<std::vector<std::string>>();
    std::set<std::string> seen;
    for (const Json& service : parsed->at("services")) {
        ServiceLimits limits;
        limits.service = fields::text_or_empty(service, "service");
        limits.auth_paths = service.at("authPaths").get<std::vector<std::string>>();
        limits.requests_per_minute = whole_number(service, "requestsPerMinute");
        limits.auth_failures_per_minute = whole_number(service, "authFailuresPerMinute");
        limits.not_found_per_minute = whole_number(service, "notFoundPerMinute");
        limits.configured = true;
        if (!seen.insert(limits.service).second) throw std::runtime_error("security defense config: duplicate service");
        out.services.push_back(std::move(limits));
    }
    return out;
}

Config read_config(const env::Reader& env, const std::string& root) {
    const std::string chosen = env.get("EXCUBITOR_SECURITY_DEFENSE_CONFIG").value_or("");
    const std::string path = node_path::resolve(root, chosen.empty() ? "data/security-defense.json" : chosen);
    const auto file = lapilli::fs::read_file(lapilli::fs::from_utf8(path), 16u << 20);
    if (file.status == lapilli::fs::ReadStatus::missing && chosen.empty()) return {};
    if (file.status != lapilli::fs::ReadStatus::ok) throw std::runtime_error("security defense config: " + file.error);
    return parse_config(lapilli::json::parse(file.bytes));
}

void add_services(Config& config, const std::vector<std::string>& codes) {
    for (const std::string& code : codes) {
        const bool known = std::any_of(config.services.begin(), config.services.end(), [&code](const ServiceLimits& limits) { return limits.service == code; });
        if (known) continue;
        ServiceLimits limits;
        limits.service = code;
        config.services.push_back(std::move(limits));
    }
}

} // namespace excubitor::security_defense
