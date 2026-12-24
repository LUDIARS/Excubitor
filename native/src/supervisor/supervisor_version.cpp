// Domain: local-control
#include "supervisor/supervisor_version.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "common/private_file.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <system_error>

namespace excubitor::supervisor {
namespace {

lapilli::fs::ReadResult read_data_file(const std::string& root_dir, const std::string& name) {
    constexpr std::size_t kMaxBytes = 16u << 20;
    return lapilli::fs::read_file(lapilli::fs::from_utf8(node_path::join(node_path::join(root_dir, "data"), name)), kMaxBytes);
}

/** {"pid": positive integer, "started_at": text} */
std::optional<SupervisorGeneration> generation_of(const lapilli::Json& value) {
    const auto* pid = fields::member(value, "pid");
    const auto started_at = fields::text(value, "started_at");
    if (pid == nullptr || !pid->is_number_integer() || pid->get<long long>() <= 0 || !started_at) return std::nullopt;
    return SupervisorGeneration{pid->get<long long>(), *started_at};
}

} // namespace

SupervisorGeneration read_supervisor_generation(const std::string& root_dir) {
    const auto file = read_data_file(root_dir, "local-control-state.json");
    const auto state = file.status == lapilli::fs::ReadStatus::ok ? lapilli::json::try_parse(file.bytes) : std::nullopt;
    const auto* supervisor = state ? fields::member(*state, "supervisor") : nullptr;
    const auto generation = supervisor == nullptr ? std::nullopt : generation_of(*supervisor);
    if (!generation) throw std::runtime_error("the supervisor's state (data/local-control-state.json) cannot be read");
    return *generation;
}

std::optional<SupervisorVersion> read_supervisor_version(const std::string& root_dir) {
    const auto file = read_data_file(root_dir, "supervisor-version.json");
    if (file.status == lapilli::fs::ReadStatus::missing) return std::nullopt;
    const auto document = file.status == lapilli::fs::ReadStatus::ok ? lapilli::json::try_parse(file.bytes) : std::nullopt;
    const auto generation = document ? generation_of(*document) : std::nullopt;
    if (!generation) throw std::runtime_error("the supervisor's version (data/supervisor-version.json) cannot be read");
    return SupervisorVersion{*generation, fields::text(*document, "hash")};
}

std::string supervisor_version_text(long long pid, const std::string& started_at, const std::optional<std::string>& hash) {
    lapilli::Json document = lapilli::Json::object();
    document["pid"] = pid;
    document["started_at"] = started_at;
    document["hash"] = hash ? lapilli::Json(*hash) : lapilli::Json(nullptr);
    return lapilli::json::stringify(document);
}

void publish_supervisor_version(const std::string& root_dir, long long pid, const std::string& started_at,
                                const std::optional<std::string>& hash) {
    replace_private_file(node_path::join(node_path::join(root_dir, "data"), "supervisor-version.json"),
                         supervisor_version_text(pid, started_at, hash));
}

} // namespace excubitor::supervisor
