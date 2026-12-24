// Domain: compute
// @spec AWS 計算ジョブ
#include "aws_compute/providers.hpp"
#include "aws_compute/target_schema.hpp"
#include "common/json_fields.hpp"

#include <lapilli/js_math.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <regex>
#include <stdexcept>

namespace excubitor::aws_compute {
namespace {

constexpr const char* kStopped = "stopped:";
constexpr const char* kRunning = "running:";

[[noreturn]] void refuse() { throw std::runtime_error("invalid_ecs_response"); }

bool is_task_arn(const std::string& text) {
    static const std::regex kPattern("arn:aws:ecs:[a-z0-9-]+:[0-9]{12}:task/[A-Za-z0-9_-]+/[a-f0-9]{32}");
    return std::regex_match(text, kPattern);
}

/** The text under `key`; refused when it is something else or, if needed, missing. */
std::optional<std::string> text_of(const Json& value, const char* key, bool needed) {
    if (!value.is_object()) refuse();
    const auto found = value.find(key);
    if (found == value.end()) {
        if (needed) refuse();
        return std::nullopt;
    }
    if (!found->is_string()) refuse();
    return found->get<std::string>();
}

/** The list under `key`; an absent one is empty unless it is needed. */
const Json& list_of(const Json& value, const char* key, bool needed) {
    static const Json kNone = Json::array();
    if (!value.is_object()) refuse();
    const auto found = value.find(key);
    if (found == value.end() && !needed) return kNone;
    if (found == value.end() || !found->is_array()) refuse();
    return *found;
}

/** ecsFailures: each one's reason, "" when it has none. */
std::vector<std::string> failures_of(const Json& value) {
    std::vector<std::string> reasons;
    for (const Json& failure : list_of(value, "failures", false)) reasons.push_back(text_of(failure, "reason", false).value_or(""));
    return reasons;
}

/** AWS writes seconds with a fraction; the row holds milliseconds. */
Json milliseconds(const Json& task, const char* key) {
    const auto found = task.find(key);
    if (found == task.end()) return nullptr;
    if (!found->is_number()) refuse();
    const double seconds = found->get<double>();
    if (!(seconds >= 0) || seconds > 8.64e12) refuse();
    return static_cast<long long>(std::floor(seconds * 1000 + 0.5));
}

struct Task {
    std::string arn;
    std::string cluster;
    std::optional<std::string> launch_type;
    std::optional<std::string> started_by;
    Json observation;
};

Task task_of(const Json& value) {
    static constexpr std::array<const char*, 9> kStates = {"PROVISIONING", "PENDING", "ACTIVATING", "RUNNING", "DEACTIVATING", "STOPPING", "DEPROVISIONING", "STOPPED", "DELETED"};
    static const std::regex kContainer("[A-Za-z0-9_-]{1,255}");
    Task task;
    task.arn = *text_of(value, "taskArn", true);
    if (!is_task_arn(task.arn)) refuse();
    task.cluster = *text_of(value, "clusterArn", true);
    task.launch_type = text_of(value, "launchType", false);
    task.started_by = text_of(value, "startedBy", false);
    const std::string state = *text_of(value, "lastStatus", true);
    if (std::find(kStates.begin(), kStates.end(), state) == kStates.end()) refuse();
    Json tags = Json::object();
    for (const Json& tag : list_of(value, "tags", false)) tags[*text_of(tag, "key", true)] = *text_of(tag, "value", true);
    Json containers = Json::array();
    for (const Json& container : list_of(value, "containers", false)) {
        const std::string name = *text_of(container, "name", true);
        if (!std::regex_match(name, kContainer)) refuse();
        const auto code = container.find("exitCode");
        if (code != container.end() && (!code->is_number() || !lapilli::js_math::js_is_integer(code->get<double>()))) refuse();
        Json seen = Json::object();
        seen["name"] = name;
        seen["exit_code"] = code == container.end() ? Json(nullptr) : *code;
        containers.push_back(std::move(seen));
    }
    Json& seen = task.observation = Json::object();
    seen["id"] = task.arn;
    seen["state"] = state;
    if (task.started_by) seen["launchToken"] = *task.started_by;
    seen["terminal"] = state == "STOPPED" || state == "DELETED";
    seen["stopping"] = state == "DEACTIVATING" || state == "STOPPING" || state == "DEPROVISIONING";
    seen["tags"] = std::move(tags);
    seen["createdAt"] = milliseconds(value, "createdAt");
    seen["startedAt"] = milliseconds(value, "startedAt");
    seen["stoppedAt"] = milliseconds(value, "stoppedAt");
    seen["containers"] = std::move(containers);
    return task;
}

class FargateProvider final : public ComputeProvider {
public:
    FargateProvider(AwsProtocol aws, Json target) : aws_(std::move(aws)), target_(std::move(target)), cluster_(fields::text_or_empty(target_, "cluster")) {}

    std::function<std::string()> prepare(const LaunchIntent& intent) override {
        const Json* runner = find_runner(target_, intent.runner);
        if (runner == nullptr) throw std::runtime_error("fargate_runner_missing");
        const std::string container = fields::text_or_empty(*runner, "container");
        Json override_of = Json::object();
        override_of["name"] = container;
        if (const Json* command = fields::member(*runner, "command")) override_of["command"] = *command;
        override_of["environment"] = named(intent.inputs, "name");
        Json overrides = Json::object();
        overrides["containerOverrides"] = Json::array({override_of});
        if (lapilli::json::stringify(overrides).size() > 8192) throw std::runtime_error("fargate_overrides_too_large");
        check_definition(container);

        Json request = Json::object();
        request["cluster"] = cluster_;
        request["taskDefinition"] = target_["taskDefinition"];
        request["count"] = 1;
        request["launchType"] = "FARGATE";
        request["enableExecuteCommand"] = false;
        request["clientToken"] = intent.token;
        request["startedBy"] = intent.token;
        request["overrides"] = std::move(overrides);
        request["tags"] = named(intent.tags, "key");
        Json network = Json::object();
        network["subnets"] = target_["subnets"];
        network["securityGroups"] = target_["securityGroups"];
        network["assignPublicIp"] = fields::is_true(target_, "assignPublicIp") ? "ENABLED" : "DISABLED";
        request["networkConfiguration"]["awsvpcConfiguration"] = std::move(network);
        return [this, request = std::move(request)] {
            const Json result = aws_.ecs("RunTask", request);
            const Json& tasks = list_of(result, "tasks", true);
            std::string arn;
            std::string cluster;
            for (const Json& task : tasks) {
                arn = *text_of(task, "taskArn", true);
                cluster = *text_of(task, "clusterArn", true);
                if (!is_task_arn(arn)) refuse();
            }
            const bool failed = !failures_of(result).empty();
            if (tasks.empty() && failed) throw AwsLaunchRejected();
            if (tasks.size() != 1 || cluster != cluster_) throw std::runtime_error("ecs_launch_unconfirmed");
            return arn;
        };
    }

    std::optional<Json> reconcile(const std::string& token, const Json& tags) override {
        Json filter = Json::object();
        filter["startedBy"] = token;
        const auto [arns, next] = list(filter);
        if (!next.empty() || arns.size() > 1) throw std::runtime_error("ecs_multiple_matches");
        // ListTasks does not take startedBy together with STOPPED: a task that ended at once is found by the sweep.
        const auto tasks = describe_tasks(arns);
        if (tasks.empty() || tasks[0].started_by != token) return std::nullopt;
        for (const auto& [key, contents] : tags.items()) {
            const Json* seen = fields::member(tasks[0].observation["tags"], key.c_str());
            if (seen == nullptr || *seen != contents) return std::nullopt;
        }
        return tasks[0].observation;
    }

    std::optional<Json> describe(const std::string& resource) override {
        const auto tasks = describe_tasks({resource});
        return tasks.empty() ? std::nullopt : std::optional<Json>(tasks[0].observation);
    }

    void stop(const std::string& resource) override {
        Json request = Json::object();
        request["cluster"] = cluster_;
        request["task"] = resource;
        request["reason"] = "Excubitor compute release";
        (void)aws_.ecs("StopTask", request);
    }

    InventoryPage inventory(const std::string&, const std::string& cursor) override {
        const bool history = cursor.rfind(kStopped, 0) == 0;
        const std::string token = cursor.empty() ? cursor : cursor.substr(std::string(kStopped).size());
        Json filter = Json::object();
        filter["launchType"] = "FARGATE";
        filter["desiredStatus"] = history ? "STOPPED" : "RUNNING";
        if (!token.empty()) filter["nextToken"] = token;
        auto [arns, next] = list(filter);
        // Others may still have tasks with the old short names in the same cluster.
        arns.erase(std::remove_if(arns.begin(), arns.end(), [](const std::string& arn) { return !is_task_arn(arn); }), arns.end());
        InventoryPage page;
        for (auto& task : describe_tasks(arns)) page.resources.push_back(std::move(task.observation));
        if (!next.empty()) page.cursor = (history ? kStopped : kRunning) + next;
        else if (!history) page.cursor = kStopped;
        return page;
    }

private:
    /** {a: 1} -> [{<key>: "a", value: 1}] */
    static Json named(const Json& values, const char* key) {
        Json list = Json::array();
        for (const auto& [name, contents] : values.items()) {
            Json entry = Json::object();
            entry[key] = name;
            entry["value"] = contents;
            list.push_back(std::move(entry));
        }
        return list;
    }

    void check_definition(const std::string& container) const {
        Json request = Json::object();
        request["taskDefinition"] = target_["taskDefinition"];
        const Json answer = aws_.ecs("DescribeTaskDefinition", request);
        const Json* definition = fields::member(answer, "taskDefinition");
        if (definition == nullptr) refuse();
        const std::string arn = *text_of(*definition, "taskDefinitionArn", true);
        bool on_fargate = false;
        for (const Json& kind : list_of(*definition, "requiresCompatibilities", true)) {
            if (!kind.is_string()) refuse();
            on_fargate = on_fargate || kind == "FARGATE";
        }
        if (*text_of(*definition, "networkMode", true) != "awsvpc") refuse();
        std::string system = "LINUX";
        if (definition->contains("runtimePlatform")) system = text_of(*fields::member(*definition, "runtimePlatform"), "operatingSystemFamily", false).value_or("LINUX");
        const Json& containers = list_of(*definition, "containerDefinitions", true);
        if (containers.empty()) refuse();
        bool there = false;
        for (const Json& item : containers) {
            there = *text_of(item, "name", true) == container || there;
            const double stop = fields::number(item, "stopTimeout").value_or(0);
            if (!lapilli::js_math::js_is_integer(stop) || stop < 2 || stop > 120) refuse();
        }
        if (Json(arn) != target_["taskDefinition"] || !on_fargate || system != "LINUX" || !there) throw std::runtime_error("fargate_task_definition_mismatch");
    }

    [[nodiscard]] std::pair<std::vector<std::string>, std::string> list(const Json& filter) const {
        Json request = Json::object();
        request["cluster"] = cluster_;
        request["maxResults"] = 100;
        for (const auto& [key, contents] : filter.items()) request[key] = contents;
        const Json answer = aws_.ecs("ListTasks", request);
        std::vector<std::string> arns;
        for (const Json& arn : list_of(answer, "taskArns", true)) {
            if (!arn.is_string()) refuse();
            arns.push_back(arn.get<std::string>());
        }
        if (arns.size() > 100) refuse();
        const Json* next = fields::member(answer, "nextToken");
        return {std::move(arns), next == nullptr || next->is_null() ? std::string() : *text_of(answer, "nextToken", true)};
    }

    [[nodiscard]] std::vector<Task> describe_tasks(const std::vector<std::string>& arns) const {
        if (arns.empty()) return {};
        Json request = Json::object();
        request["cluster"] = cluster_;
        request["tasks"] = arns;
        request["include"] = Json::array({"TAGS"});
        const Json answer = aws_.ecs("DescribeTasks", request);
        std::vector<Task> tasks;
        for (const Json& value : list_of(answer, "tasks", false)) {
            Task task = task_of(value);
            if (task.cluster == cluster_ && std::find(arns.begin(), arns.end(), task.arn) != arns.end() && task.launch_type == "FARGATE") tasks.push_back(std::move(task));
        }
        for (const std::string& reason : failures_of(answer)) {
            if (reason != "MISSING") throw std::runtime_error("ecs_describe_failed");
        }
        return tasks;
    }

    AwsProtocol aws_;
    Json target_;
    std::string cluster_;
};

} // namespace

std::unique_ptr<ComputeProvider> make_fargate_provider(AwsProtocol protocol, const Json& target) {
    return std::make_unique<FargateProvider>(std::move(protocol), target);
}

std::unique_ptr<ComputeProvider> make_provider(AwsProtocol protocol, const Json& target) {
    return fields::text_or_empty(target, "kind") == "ec2" ? make_ec2_provider(std::move(protocol), target) : make_fargate_provider(std::move(protocol), target);
}

} // namespace excubitor::aws_compute
