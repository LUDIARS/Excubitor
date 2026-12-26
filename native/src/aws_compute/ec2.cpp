// Domain: compute
#include "aws_compute/job_journal.hpp"
#include "aws_compute/provider.hpp"
#include "aws_compute/providers.hpp"
#include "common/json_fields.hpp"
#include "log/log_query.hpp"

#include <lapilli/crypto.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <regex>
#include <stdexcept>

namespace excubitor::aws_compute {
namespace {

using lapilli::url::QueryList;
using Filters = std::vector<std::pair<std::string, std::vector<std::string>>>;

bool is_instance_id(const std::string& text) {
    static const std::regex kPattern("i-(?:[a-f0-9]{8}|[a-f0-9]{17})");
    return std::regex_match(text, kPattern);
}

/** A word for sh. */
std::string quoted(const std::string& text) {
    std::string out = "'";
    for (const char c : text) out += c == '\'' ? std::string("'\"'\"'") : std::string(1, c);
    return out + "'";
}

Json observation_of(const XmlElement& instance) {
    static constexpr std::array<const char*, 6> kStates = {"pending", "running", "shutting-down", "terminated", "stopping", "stopped"};
    const std::string id = value(&instance, "instanceId").value_or("");
    const std::string state = value(child(&instance, "instanceState"), "name").value_or("");
    if (!is_instance_id(id) || std::find(kStates.begin(), kStates.end(), state) == kStates.end()) throw std::runtime_error("invalid_ec2_observation");
    Json tags = Json::object();
    for (const XmlElement* tag : items(&instance, "tagSet")) {
        const std::string key = value(tag, "key").value_or("");
        const auto contents = value(tag, "value");
        if (!key.empty() && contents) tags[key] = *contents;
    }
    const auto launched = log::parse_timestamp(value(&instance, "launchTime").value_or(""));
    Json seen = Json::object();
    seen["id"] = id;
    seen["state"] = state;
    seen["tags"] = std::move(tags);
    seen["terminal"] = state == "terminated";
    seen["stopping"] = state == "shutting-down";
    // launchTime is when the launch was asked for; AWS tells neither the start nor the end here.
    seen["createdAt"] = launched && std::isfinite(*launched) ? Json(static_cast<long long>(*launched)) : Json(nullptr);
    seen["startedAt"] = nullptr;
    seen["stoppedAt"] = nullptr;
    seen["containers"] = Json::array();
    return seen;
}

class Ec2Provider final : public ComputeProvider {
public:
    Ec2Provider(AwsProtocol aws, Json target) : aws_(std::move(aws)), target_(std::move(target)) {}

    std::function<std::string()> prepare(const LaunchIntent& intent) override {
        const Json* runner = find_runner(target_, intent.runner);
        if (runner == nullptr) throw std::runtime_error("ec2_runner_missing");
        const auto text = [this](const char* key) { return fields::text_or_empty(target_, key); };
        QueryList launch{{"MinCount", "1"}, {"MaxCount", "1"}, {"ClientToken", intent.token}};
        const Json& image = target_["image"];
        if (image["kind"] == "ami") launch.emplace_back("ImageId", image["id"].get<std::string>());
        else {
            launch.emplace_back("LaunchTemplate.LaunchTemplateId", image["id"].get<std::string>());
            launch.emplace_back("LaunchTemplate.Version", image["version"].get<std::string>());
        }
        launch.emplace_back("InstanceType", text("instanceType"));
        launch.emplace_back("SubnetId", text("subnet"));
        launch.emplace_back("SecurityGroupId.1", text("securityGroup"));
        if (const std::string profile = text("instanceProfile"); !profile.empty()) launch.emplace_back("IamInstanceProfile.Arn", profile);
        launch.emplace_back("InstanceInitiatedShutdownBehavior", "terminate");
        launch.emplace_back("DisableApiTermination", "false");
        launch.emplace_back("DisableApiStop", "false");
        launch.emplace_back("MetadataOptions.HttpTokens", "required");
        launch.emplace_back("UserData", ec2_user_data(*runner, intent));
        launch.emplace_back("TagSpecification.1.ResourceType", "instance");
        int number = 0;
        for (const auto& [key, contents] : intent.tags.items()) {
            const std::string prefix = "TagSpecification.1.Tag." + std::to_string(++number);
            launch.emplace_back(prefix + ".Key", key);
            launch.emplace_back(prefix + ".Value", contents.get<std::string>());
        }
        return [this, launch = std::move(launch)] {
            const XmlElement result = aws_.query("ec2", "RunInstances", launch);
            const auto instances = items(&result, "instancesSet");
            const std::string id = instances.empty() ? std::string() : value(instances[0], "instanceId").value_or("");
            if (instances.size() != 1 || !is_instance_id(id)) throw std::runtime_error("ec2_launch_unconfirmed");
            return id;
        };
    }

    std::optional<Json> reconcile(const std::string& token, const Json& tags) override {
        Filters filters{{"client-token", {token}}};
        for (const auto& [key, contents] : tags.items()) filters.push_back({"tag:" + key, {contents.get<std::string>()}});
        const auto page = list(filters, "");
        if (!page.cursor.empty() || page.resources.size() > 1) throw std::runtime_error("ec2_multiple_matches");
        return page.resources.empty() ? std::nullopt : std::optional<Json>(page.resources[0]);
    }

    std::optional<Json> describe(const std::string& resource) override {
        try {
            for (const Json& seen : observations(aws_.query("ec2", "DescribeInstances", {{"InstanceId.1", resource}}))) {
                if (seen["id"] == resource) return seen;
            }
        } catch (const AwsResponseError& error) {
            if (error.code != "InvalidInstanceID.NotFound") throw;
        }
        return std::nullopt;
    }

    void stop(const std::string& resource) override { (void)aws_.query("ec2", "TerminateInstances", {{"InstanceId.1", resource}}); }

    InventoryPage inventory(const std::string& owner, const std::string& cursor) override {
        return list({{std::string("tag:") + kOwnerTag, {owner}}, {"instance-state-name", {"pending", "running", "stopping", "stopped", "shutting-down"}}}, cursor);
    }

private:
    [[nodiscard]] InventoryPage list(const Filters& filters, const std::string& cursor) const {
        QueryList parameters;
        for (std::size_t i = 0; i < filters.size(); ++i) {
            const std::string prefix = "Filter." + std::to_string(i + 1);
            parameters.emplace_back(prefix + ".Name", filters[i].first);
            for (std::size_t j = 0; j < filters[i].second.size(); ++j) parameters.emplace_back(prefix + ".Value." + std::to_string(j + 1), filters[i].second[j]);
        }
        parameters.emplace_back("MaxResults", "100");
        if (!cursor.empty()) parameters.emplace_back("NextToken", cursor);
        const XmlElement result = aws_.query("ec2", "DescribeInstances", parameters);
        return {observations(result), value(&result, "nextToken").value_or("")};
    }

    static std::vector<Json> observations(const XmlElement& result) {
        std::vector<Json> seen;
        for (const XmlElement* reservation : items(&result, "reservationSet")) {
            for (const XmlElement* instance : items(reservation, "instancesSet")) seen.push_back(observation_of(*instance));
        }
        return seen;
    }

    AwsProtocol aws_;
    Json target_;
};

} // namespace

std::string ec2_user_data(const Json& runner, const LaunchIntent& intent) {
    std::string command = "env --";
    for (const auto& [name, input] : intent.inputs.items()) command += " " + quoted(name + "=" + input.get<std::string>());
    command += " " + quoted(fields::text_or_empty(runner, "executable"));
    for (const Json& argument : fields::list(runner, "args")) command += " " + quoted(argument.get<std::string>());
    const std::string script =
        "#!/bin/sh\n"
        "set -eu\n"
        "remaining=$((" + std::to_string(static_cast<long long>(std::floor(static_cast<double>(intent.deadline) / 1000))) + " - $(date +%s)))\n"
        "if [ \"$remaining\" -lt 60 ]; then\n"
        "  exec shutdown -h now\n"
        "fi\n"
        "shutdown -h \"+$((remaining / 60))\"\n"
        // The command is a child, so its success and its failure both end in the shutdown.
        "trap 'shutdown -h now' EXIT\n" + command + "\n";
    if (script.size() > 16'384) throw std::runtime_error("ec2_user_data_too_large");
    return lapilli::crypto::base64_encode(script);
}

std::unique_ptr<ComputeProvider> make_ec2_provider(AwsProtocol protocol, const Json& target) {
    return std::make_unique<Ec2Provider>(std::move(protocol), target);
}

} // namespace excubitor::aws_compute
