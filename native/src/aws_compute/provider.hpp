// Domain: compute
// What a job needs of AWS (src/aws-compute/provider.ts), by EC2 instances (ec2.ts, ec2-user-data.ts) or ECS Fargate tasks
// (fargate.ts, fargate-observation.ts). An observation is the JSON that aws_compute_jobs.observation holds:
//   {id, state, terminal, stopping, tags, createdAt, startedAt, stoppedAt, containers: [{name, exit_code}]}
// and for a task launchToken. Every call may throw.
#pragma once

#include "aws_compute/aws_protocol.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::aws_compute {

struct LaunchIntent {
    std::string token;
    std::string runner;
    Json inputs;
    long long deadline = 0;
    Json tags;
};

struct InventoryPage {
    std::vector<Json> resources;
    /** Empty: that was the last page. */
    std::string cursor;
};

class ComputeProvider {
public:
    virtual ~ComputeProvider() = default;
    /** Looks whether the job can be started, without starting it. The function starts it and answers the resource's id. */
    virtual std::function<std::string()> prepare(const LaunchIntent& intent) = 0;
    /** What was started with this token, if it can be seen. */
    virtual std::optional<Json> reconcile(const std::string& token, const Json& tags) = 0;
    virtual std::optional<Json> describe(const std::string& resource) = 0;
    virtual void stop(const std::string& resource) = 0;
    virtual InventoryPage inventory(const std::string& owner, const std::string& cursor) = 0;
};

using ProviderFactory = std::function<std::unique_ptr<ComputeProvider>(const Json& target)>;

/** For the target's kind. */
std::unique_ptr<ComputeProvider> make_provider(AwsProtocol protocol, const Json& target);

/** ec2UserData: the shutdown is set before the runner starts, and follows its end. Base64. */
std::string ec2_user_data(const Json& runner, const LaunchIntent& intent);

} // namespace excubitor::aws_compute
