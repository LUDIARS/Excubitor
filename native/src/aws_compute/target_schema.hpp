// Domain: compute
// What a computing target and a job may hold (src/aws-compute/target-schema.ts). A target is kept as the JSON zod puts
// out: the same keys in the same order as in the Node version, so either can read what the other wrote.
#pragma once

#include <lapilli/json.hpp>

#include <optional>
#include <string>
#include <vector>

namespace excubitor::aws_compute {

using lapilli::Json;

bool is_compute_id(const std::string& text);
bool is_job_id(const std::string& text);

/** computeTargetSchema.safeParse: the target, or nullopt with the paths of what is wrong. */
std::optional<Json> parse_target(const Json& value, std::vector<std::string>* problems = nullptr);

struct SubmitJob {
    std::string target_id;
    std::string job_id;
    std::string runner;
    /** name -> text */
    Json inputs = Json::object();
    /** Epoch milliseconds. */
    long long deadline = 0;
};

/** submitJobSchema.safeParse */
std::optional<SubmitJob> parse_submit(const Json& value);

/** The runner of a target, or null. */
const Json* find_runner(const Json& target, const std::string& id);

/** What a sweep looks through at once: a region of EC2, a cluster of ECS. */
std::string inventory_scope(const Json& target);

} // namespace excubitor::aws_compute
