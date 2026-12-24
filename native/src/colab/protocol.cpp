// Domain: compute
// @spec 実行と解放
#include "colab/protocol.hpp"

#include "catalog/zod.hpp"
#include "common/node_path.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/js_math.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <regex>
#include <set>
#include <stdexcept>

namespace excubitor::colab {
namespace {

using zod::SchemaPtr;

constexpr double kMaxSafe = 9007199254740991.0;
constexpr std::size_t kMaxOutputs = 8;

SchemaPtr like(const char* pattern, std::optional<std::size_t> max = std::nullopt) {
    zod::StringRules rules;
    rules.pattern = pattern;
    rules.max = max;
    return zod::string(rules);
}
SchemaPtr whole(double min, double max) {
    zod::NumberRules rules;
    rules.integer = true;
    rules.min = min;
    rules.max = max;
    return zod::number(rules);
}
SchemaPtr is(const char* value) { return zod::enumeration({value}); }
SchemaPtr is(Json value) {
    return zod::refined(zod::unknown(), [value = std::move(value)](const Json& given) { return given == value; }, "Invalid literal value");
}

SchemaPtr identifier() { return like("^[A-Za-z0-9][A-Za-z0-9._-]{0,79}$"); }
SchemaPtr revision() { return like("^[0-9a-f]{40}$"); }
SchemaPtr sha256() { return like("^[0-9a-f]{64}$"); }
SchemaPtr job_id() { return like("^[0-9a-fA-F]{8}\\b-[0-9a-fA-F]{4}\\b-[0-9a-fA-F]{4}\\b-[0-9a-fA-F]{4}\\b-[0-9a-fA-F]{12}$"); }
SchemaPtr gpu() { return zod::enumeration({"T4", "L4", "G4", "H100", "A100"}); }
SchemaPtr safe_integer() { return whole(-kMaxSafe, kMaxSafe); }
SchemaPtr count() { return whole(0, 1.7976931348623157e308); }

/** Not one of Windows' device names either. */
SchemaPtr file_name() {
    return zod::refined(like("^[A-Za-z0-9][A-Za-z0-9._-]*$", 120), [](const Json& name) {
        static const std::regex kDevice("(con|prn|aux|nul|com[1-9]|lpt[1-9])(\\..*)?", std::regex::icase);
        const std::string& text = name.get_ref<const std::string&>();
        return text.back() != '.' && !std::regex_match(text, kDevice);
    }, "Invalid input");
}

SchemaPtr artifact() {
    return zod::object({{"name", file_name()}, {"bytes", whole(0, static_cast<double>(kMaxArtifactBytes))}, {"sha256", sha256()}}, true);
}

SchemaPtr absolute_path() {
    zod::StringRules rules;
    rules.min = 1;
    rules.max = 1024;
    return zod::refined(zod::string(rules), [](const Json& path) { return node_path::is_absolute(path.get<std::string>()); }, "Invalid input");
}

SchemaPtr program() {
    const SchemaPtr path = zod::refined(absolute_path(), [](const Json& given) {
        const std::string& text = given.get_ref<const std::string&>();
        return text.ends_with(".py") || text.ends_with(".ipynb");
    }, "Invalid input");
    const SchemaPtr outputs = zod::refined(zod::array(file_name(), std::nullopt, kMaxOutputs), [](const Json& names) {
        std::set<std::string> seen;
        for (const Json& name : names) seen.insert(lapilli::text::ascii_lower(name.get<std::string>()));
        return seen.size() == names.size() && seen.count(kResultName) == 0;
    }, "Invalid input");
    return zod::object({{"path", path}, {"sourceRevision", revision()}, {"sha256", sha256()}, {"gpu", gpu()}, {"outputs", outputs}}, true);
}

SchemaPtr programs() {
    return zod::refined(zod::record(program()), [](const Json& given) {
        static const SchemaPtr kName = identifier();
        for (const auto& [name, unused] : given.items()) {
            (void)unused;
            zod::Context context;
            if (!zod::safe_parse(*kName, name, context)) return false;
        }
        return !given.empty() && given.size() <= 64;
    }, "Invalid input");
}

std::optional<Json> parsed(const SchemaPtr& schema, const Json& value) {
    zod::Context context;
    return zod::safe_parse(*schema, value, context);
}

} // namespace

MeshRoute mesh_route(const std::string& method, const std::string& path) {
    const std::string base = kMeshJobs;
    const bool post = method == "POST";
    if (path == base) return {post ? kSubmit : nullptr, ""};
    if (!path.starts_with(base + "/")) return {};
    const std::string rest = path.substr(base.size() + 1);
    const std::size_t slash = rest.find('/');
    const std::string id = rest.substr(0, slash);
    if (id.empty()) return {};
    if (slash == std::string::npos) return {method == "GET" || method == "HEAD" ? kStatus : nullptr, id};
    const std::string what = rest.substr(slash);
    if (!post) return {};
    return {what == "/cancel" ? kCancel : what == "/collect" ? kCollect : nullptr, id};
}

bool is_job_id(const std::string& text) {
    static const SchemaPtr kSchema = job_id();
    return parsed(kSchema, text).has_value();
}

std::optional<Json> parse_submit(const Json& value) {
    static const SchemaPtr kSchema = zod::object({
        {"idempotencyKey", identifier()}, {"ownerId", identifier()}, {"ownerStart", is(Json(true))}, {"programId", identifier()},
        {"sourceRevision", revision()}, {"programSha256", sha256()}, {"gpu", gpu()}, {"deadlineAt", whole(1, kMaxSafe)},
        {"code", is("public")}, {"data", is("non_confidential")},
    }, true);
    return parsed(kSchema, value);
}

std::optional<Json> parse_collect(const Json& value) {
    static const SchemaPtr kSchema = zod::object({{"name", zod::optional(file_name())}}, true);
    return parsed(kSchema, value);
}

std::optional<Json> parse_artifact(const Json& value) {
    static const SchemaPtr kSchema = artifact();
    return parsed(kSchema, value);
}

std::optional<Json> parse_manifest(const Json& value) {
    static const SchemaPtr kSchema = zod::object({{"files", zod::array(artifact(), 1, kMaxOutputs + 1)}}, true);
    return parsed(kSchema, value);
}

std::optional<Json> parse_receipt(const Json& value) {
    static const SchemaPtr kPhase = zod::enumeration({"accepted", "allocating", "executing", "collecting", "releasing", "release_unknown", "released"});
    static const SchemaPtr kSchema = zod::object({
        {"id", job_id()}, {"programId", identifier()}, {"sourceRevision", revision()}, {"gpu", gpu()}, {"phase", kPhase},
        {"outcome", zod::nullable(zod::enumeration({"completed", "failed", "unknown", "cancelled", "deadline", "interrupted"}))},
        {"stopReason", zod::nullable(zod::enumeration({"cancelled", "deadline", "interrupted"}))},
        {"createdAt", safe_integer()}, {"deadlineAt", safe_integer()},
        {"files", zod::array(artifact(), std::nullopt, kMaxOutputs + 1)},
        {"events", zod::array(zod::object({{"at", safe_integer()}, {"phase", kPhase}}, true), std::nullopt, 10)},
    }, true);
    return parsed(kSchema, value);
}

std::optional<Json> parse_peer_error(const Json& value) {
    static const SchemaPtr kSchema = zod::object({{"error", like("^colab_[a-z_]+$", 64)}}, true);
    return parsed(kSchema, value);
}

std::optional<Json> parse_result(const Json& value) {
    static const SchemaPtr kTests = zod::refined(zod::object({{"total", count()}, {"failed", count()}, {"skipped", count()}}), [](const Json& tests) {
        return tests["failed"].get<double>() + tests["skipped"].get<double>() <= tests["total"].get<double>();
    }, "Invalid input");
    static const SchemaPtr kSchema = zod::refined(zod::object({
        {"version", is(Json(1))}, {"attemptId", zod::string()}, {"sourceRevision", zod::string()}, {"exitCode", safe_integer()},
        {"tests", zod::optional(kTests)}, {"metrics", zod::optional(zod::record(zod::number()))},
        {"checkpoints", zod::with_default(zod::array(artifact(), std::nullopt, kMaxOutputs), Json::array())},
    }, true), [](const Json& report) { return report.contains("tests") || (report.contains("metrics") && !report["metrics"].empty()); }, "Invalid input");
    return parsed(kSchema, value);
}

std::optional<Json> parse_settings(const Json& value) {
    static const SchemaPtr kSite = zod::object({
        {"enabled", zod::boolean()}, {"cliPath", absolute_path()}, {"jobRoot", absolute_path()}, {"osUser", identifier()}, {"ownerId", identifier()},
        {"hqPeerId", identifier()}, {"maxRuntimeSeconds", whole(1, 12 * 60 * 60)}, {"programs", programs()},
    }, true);
    static const SchemaPtr kSchema = zod::object({{"colab", zod::optional(kSite)}, {"hq", zod::optional(zod::object({{"sitePeerId", identifier()}}, true))}}, true);
    return parsed(kSchema, value);
}

Json load_settings(const std::optional<std::string>& path) {
    if (!path || path->empty()) return Json::object();
    if (!node_path::is_absolute(*path)) throw std::runtime_error("invalid_colab_config");
    auto settings = parse_settings(lapilli::json::parse(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(*path), 4u << 20)));
    if (!settings) throw std::runtime_error("invalid_colab_config");
    return std::move(*settings);
}

} // namespace excubitor::colab
