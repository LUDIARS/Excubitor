// Domain: service-startup
#include "process/build.hpp"

#include "common/node_path.hpp"

#include <optional>

namespace excubitor::process {
namespace {

/** A truthy string field (JavaScript: a non-empty string). */
std::optional<std::string> truthy_string(const lapilli::Json& object, const char* key) {
    const auto found = object.find(key);
    if (found == object.end() || !found->is_string()) return std::nullopt;
    std::string value = found->get<std::string>();
    if (value.empty()) return std::nullopt;
    return value;
}

} // namespace

std::string build_cwd(const lapilli::Json& service, const std::string& process_cwd) {
    if (auto cwd = truthy_string(service, "cwd")) return *cwd;
    if (auto script = truthy_string(service, "start_script")) return node_path::dirname(*script);
    if (auto exec = truthy_string(service, "exec")) return node_path::dirname(*exec);
    return process_cwd;
}

ServiceBuildResult run_service_build(const lapilli::Json& service, const std::string& reason, const BuildDeps& deps) {
    ServiceBuildResult build;
    const auto command = truthy_string(service, "build_command");
    if (!command) {
        build.result.ok = true;
        build.result.code = 0;
        build.command = "(no build_command)";
        build.skipped = true;
        return build;
    }
    const std::string code = truthy_string(service, "code").value_or("");
    const std::string cwd = build_cwd(service, deps.process_cwd);

    LifecycleEvent start;
    start.kind = LifecycleEvent::Kind::build_start;
    start.reason = reason;
    start.command = *command;
    start.cwd = cwd;
    deps.record(code, start);

    build.result = deps.run(*command, cwd, kServiceBuildTimeout);
    build.command = *command;
    if (!build.result.ok) {
        LifecycleEvent failed;
        failed.kind = LifecycleEvent::Kind::build_failed;
        failed.reason = reason;
        failed.command = *command;
        failed.exit_code = build.result.code;
        // `result.stderr || result.stdout`
        failed.output = build.result.stderr_text.empty() ? build.result.stdout_text : build.result.stderr_text;
        deps.record(code, failed);
    }
    return build;
}

} // namespace excubitor::process
