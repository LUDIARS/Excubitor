// Domain: http-api
// @spec Service security reports
#include "security_reports/reports.hpp"

#include "catalog/zod.hpp"
#include "common/iso_datetime.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "common/private_file.hpp"
#include "process/process_log.hpp"

#include <lapilli/fs.hpp>

#include <algorithm>
#include <filesystem>
#include <regex>
#include <stdexcept>
#include <vector>

namespace excubitor::security_reports {
namespace {

using namespace zod;

constexpr std::size_t kMostBytes = 1024 * 1024;

SchemaPtr moment() {
    return refined(string(), [](const Json& text) { return is_iso_datetime(text.get<std::string>()); }, "Invalid datetime");
}

std::vector<std::pair<std::string, SchemaPtr>> input_fields() {
    const auto section = object({{"status", enumeration({"reviewed", "findings", "unverified"})},
                                 {"summary", string({.min = 1, .max = 2000})},
                                 {"details", string({.max = 200000})}},
                                true);
    return {{"observedAt", moment()},       {"author", string({.min = 1, .max = 100})}, {"scope", string({.min = 1, .max = 4000})},
            {"dependencies", section},      {"communications", section},                {"vulnerabilities", section},
            {"coverage", section}};
}

const Schema& input_schema() {
    static const SchemaPtr kSchema = object(input_fields(), true);
    return *kSchema;
}

const Schema& stored_schema() {
    static const SchemaPtr kSchema = [] {
        auto all = input_fields();
        all.emplace_back("id", string({.pattern = "^[0-9a-fA-F]{8}\\b-[0-9a-fA-F]{4}\\b-[0-9a-fA-F]{4}\\b-[0-9a-fA-F]{4}\\b-[0-9a-fA-F]{12}$"}));
        all.emplace_back("service", refined(string(), [](const Json& text) { return is_service_code(text.get<std::string>()); }, "Invalid"));
        all.emplace_back("recordedAt", moment());
        return object(std::move(all), true);
    }();
    return *kSchema;
}

} // namespace

bool is_service_code(const std::string& text) {
    static const std::regex kCode("^[a-zA-Z0-9][a-zA-Z0-9_-]{0,99}$");
    return std::regex_match(text, kCode);
}

std::optional<Json> parse_input(const Json& body) {
    Context context;
    return safe_parse(input_schema(), body, context);
}

Json ReportStore::save(const std::string& code, const Json& input, const std::string& id, long long now) const {
    Json report = input;
    report["id"] = id;
    report["service"] = code;
    report["recordedAt"] = process::iso_time(now);
    const std::string text = lapilli::json::stringify(report);
    if (text.size() > kMostBytes) throw std::runtime_error("report size limit");
    std::string name = process::iso_time(now);
    std::replace(name.begin(), name.end(), ':', '-');
    const std::string folder = node_path::join(folder_, code);
    create_private_folder(folder);
    replace_private_file(node_path::join(folder, name + "-" + id + ".json"), text);
    return report;
}

Json ReportStore::latest(const std::string& code) const {
    static const std::regex kName(R"(^\d{4}-\d{2}-\d{2}T[\d.-]+Z-[a-f0-9-]+\.json$)");
    const std::string folder = node_path::join(folder_, code);
    if (!std::filesystem::exists(lapilli::fs::from_utf8(folder))) return nullptr;
    std::string newest;
    for (const auto& entry : std::filesystem::directory_iterator(lapilli::fs::from_utf8(folder))) {
        const std::string name = lapilli::fs::to_utf8(entry.path().filename());
        if (std::regex_match(name, kName)) newest = std::max(newest, name);
    }
    if (newest.empty()) return nullptr;
    const Json stored = lapilli::json::parse(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(node_path::join(folder, newest)), kMostBytes));
    Context context;
    const auto report = safe_parse(stored_schema(), stored, context);
    if (!report || fields::text_or_empty(*report, "service") != code) throw std::runtime_error("report service mismatch");
    return *report;
}

} // namespace excubitor::security_reports
