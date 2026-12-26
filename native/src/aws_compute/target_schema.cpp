// Domain: compute
#include "aws_compute/target_schema.hpp"

#include "catalog/zod.hpp"
#include "common/json_fields.hpp"
#include "log/log_query.hpp"
#include "mcp/arguments.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <cmath>
#include <regex>
#include <set>

namespace excubitor::aws_compute {
namespace {

using zod::SchemaPtr;

constexpr const char* kComputeId = "^[A-Za-z0-9][A-Za-z0-9_-]{0,63}$";
constexpr const char* kSubnet = "^subnet-(?:[a-f0-9]{8}|[a-f0-9]{17})$";
constexpr const char* kGroup = "^sg-(?:[a-f0-9]{8}|[a-f0-9]{17})$";

SchemaPtr like(const char* pattern, std::optional<std::size_t> max = std::nullopt) {
    zod::StringRules rules;
    rules.pattern = pattern;
    rules.max = max;
    return zod::string(rules);
}
SchemaPtr is(const char* value) { return zod::enumeration({value}); }

SchemaPtr distinct(SchemaPtr list) {
    return zod::refined(std::move(list), [](const Json& items) {
        std::set<std::string> seen;
        for (const Json& item : items) seen.insert(item.get<std::string>());
        return seen.size() == items.size();
    }, "Invalid input");
}

/** A command word: no line break and no NUL. */
SchemaPtr argument() {
    zod::StringRules rules;
    rules.max = 512;
    return zod::refined(zod::string(rules), [](const Json& text) {
        return text.get_ref<const std::string&>().find_first_of(std::string("\0\r\n", 3)) == std::string::npos;
    }, "Invalid");
}

using Fields = std::vector<std::pair<std::string, SchemaPtr>>;

Fields with_base(Fields own) {
    zod::StringRules name;
    name.trim = true;
    name.min = 1;
    name.max = 100;
    zod::NumberRules runtime;
    runtime.integer = true;
    runtime.min = 60;
    runtime.max = 7 * 24 * 60 * 60;
    Fields fields{
        {"id", like(kComputeId)},
        {"name", zod::string(name)},
        {"region", like("^(?:(?:af|ap|ca|eu|il|me|mx|sa)-[a-z]+|us-(?:east|west))-[1-9][0-9]*$")},
        {"maxRuntimeSeconds", zod::number(runtime)},
        {"orphanPolicy", zod::with_default(zod::enumeration({"report", "terminate"}), "report")},
    };
    fields.insert(fields.end(), own.begin(), own.end());
    return fields;
}

SchemaPtr runner(Fields own) {
    Fields fields{{"id", like(kComputeId)}, {"inputKeys", distinct(zod::array(like("^[A-Z][A-Z0-9_]{0,63}$"), std::nullopt, 16))}};
    fields.insert(fields.end(), own.begin(), own.end());
    return zod::object(std::move(fields), true);
}

SchemaPtr ec2() {
    const SchemaPtr ami = zod::object({{"kind", is("ami")}, {"id", like("^ami-(?:[a-f0-9]{8}|[a-f0-9]{17})$")}}, true);
    const SchemaPtr launch_template = zod::object({{"kind", is("template")}, {"id", like("^lt-[a-f0-9]{17}$")}, {"version", like("^[1-9][0-9]{0,9}$")}}, true);
    return zod::object(with_base({
        {"kind", is("ec2")},
        {"image", zod::discriminated("kind", {{"ami", ami}, {"template", launch_template}})},
        {"instanceType", like("^[a-z0-9-]+\\.[a-z0-9-]+$", 40)},
        {"subnet", like(kSubnet)},
        {"securityGroup", like(kGroup)},
        {"instanceProfile", zod::optional(like("^arn:aws:iam::[0-9]{12}:instance-profile/[A-Za-z0-9_+=,.@/-]+$", 240))},
        {"runners", zod::array(runner({{"executable", like("^/[A-Za-z0-9_./-]+$", 240)}, {"args", zod::with_default(zod::array(argument(), std::nullopt, 12), Json::array())}}), 1, 12)},
    }), true);
}

SchemaPtr fargate() {
    return zod::object(with_base({
        {"kind", is("fargate")},
        {"cluster", like("^arn:aws:ecs:[a-z0-9-]+:[0-9]{12}:cluster/[A-Za-z0-9_-]+$", 255)},
        {"taskDefinition", like("^arn:aws:ecs:[a-z0-9-]+:[0-9]{12}:task-definition/[A-Za-z0-9_-]+:[1-9][0-9]*$", 255)},
        {"subnets", distinct(zod::array(like(kSubnet), 1, 16))},
        {"securityGroups", distinct(zod::array(like(kGroup), 1, 5))},
        {"assignPublicIp", zod::boolean()},
        {"runners", zod::array(runner({{"container", like("^[A-Za-z0-9_-]{1,255}$")}, {"command", zod::optional(zod::array(argument(), 1, 12))}}), 1, 12)},
    }), true);
}

/** "arn:aws:ecs:<region>:<account>" */
std::string account_scope(const std::string& arn) {
    std::size_t end = 0;
    for (int part = 0; part < 5; ++part) end = arn.find(':', end + (part == 0 ? 0 : 1));
    return arn.substr(0, end);
}

} // namespace

bool is_compute_id(const std::string& text) {
    static const std::regex kPattern("[A-Za-z0-9][A-Za-z0-9_-]{0,63}");
    return std::regex_match(text, kPattern);
}

bool is_job_id(const std::string& text) {
    static const std::regex kPattern("[A-Za-z0-9][A-Za-z0-9_.:-]{0,127}");
    return std::regex_match(text, kPattern);
}

std::optional<Json> parse_target(const Json& value, std::vector<std::string>* problems) {
    static const SchemaPtr kSchema = zod::discriminated("kind", {{"ec2", ec2()}, {"fargate", fargate()}});
    zod::Context context;
    auto target = zod::safe_parse(*kSchema, value, context);
    std::vector<std::string> wrong = context.issue_paths();
    if (target) {
        std::set<std::string> ids;
        const Json& runners = (*target)["runners"];
        for (const Json& item : runners) ids.insert(item["id"].get<std::string>());
        if (ids.size() != runners.size()) wrong.emplace_back("runners");
        if ((*target)["kind"] == "fargate") {
            const std::string scope = account_scope((*target)["cluster"].get<std::string>());
            const std::string region = "arn:aws:ecs:" + (*target)["region"].get<std::string>() + ":";
            if (scope.rfind(region, 0) != 0 || scope != account_scope((*target)["taskDefinition"].get<std::string>())) wrong.emplace_back("taskDefinition");
        }
    }
    if (problems != nullptr) *problems = wrong;
    return wrong.empty() ? std::move(target) : std::nullopt;
}

std::optional<SubmitJob> parse_submit(const Json& value) {
    if (!value.is_object()) return std::nullopt;
    for (const auto& [key, unused] : value.items()) {
        (void)unused;
        if (key != "target_id" && key != "job_id" && key != "runner" && key != "inputs" && key != "deadline") return std::nullopt;
    }
    SubmitJob job;
    const auto target = fields::text(value, "target_id");
    const auto id = fields::text(value, "job_id");
    const auto run = fields::text(value, "runner");
    const auto deadline = fields::text(value, "deadline");
    if (!target || !is_compute_id(*target) || !id || !is_job_id(*id) || !run || !is_compute_id(*run) || !deadline) return std::nullopt;
    if (const auto inputs = value.find("inputs"); inputs != value.end()) {
        if (!inputs->is_object() || inputs->size() > 16) return std::nullopt;
        static const std::regex kName("[A-Z][A-Z0-9_]{0,63}");
        for (const auto& [name, text] : inputs->items()) {
            if (!std::regex_match(name, kName) || !text.is_string()) return std::nullopt;
            const std::string& given = text.get_ref<const std::string&>();
            if (lapilli::text::js_length(given) > 512 || given.find('\0') != std::string::npos) return std::nullopt;
        }
        job.inputs = *inputs;
    }
    const auto at = mcp::is_offset_datetime(*deadline) ? log::parse_timestamp(*deadline) : std::nullopt;
    if (!at || !std::isfinite(*at)) return std::nullopt;
    job.target_id = *target;
    job.job_id = *id;
    job.runner = *run;
    job.deadline = static_cast<long long>(*at);
    return job;
}

const Json* find_runner(const Json& target, const std::string& id) {
    for (const Json& runner : fields::list(target, "runners")) {
        if (fields::text(runner, "id") == id) return &runner;
    }
    return nullptr;
}

std::string inventory_scope(const Json& target) {
    return fields::text_or_empty(target, "kind") == "ec2" ? "ec2:" + fields::text_or_empty(target, "region") : fields::text_or_empty(target, "cluster");
}

} // namespace excubitor::aws_compute
