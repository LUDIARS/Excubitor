// Domain: scanner
#include "monitor/process_snapshot.hpp"

namespace excubitor::monitor {

using lapilli::Json;

ProcessSnapshotPtr ProcessSnapshotStore::publish(std::vector<ProcEntry> processes) {
    auto next = std::make_shared<const ProcessSnapshot>(ProcessSnapshot{now_ms_(), std::move(processes)});
    std::lock_guard lock(mutex_);
    current_ = next;
    return next;
}

ProcessSnapshotPtr ProcessSnapshotStore::fresh() const {
    std::lock_guard lock(mutex_);
    if (!current_ || now_ms_() - current_->sampled_at > kProcessSnapshotMaxAgeMs) return nullptr;
    return current_;
}

std::map<long long, std::string> process_names_of(const ProcessSnapshot& snapshot) {
    std::map<long long, std::string> names;
    for (const ProcEntry& entry : snapshot.processes) {
        if (entry.name && !entry.name->empty()) names[entry.pid] = *entry.name;
    }
    return names;
}

Json process_snapshot_json(const ProcessSnapshot& snapshot) {
    Json processes = Json::array();
    for (const ProcEntry& entry : snapshot.processes) {
        Json row = Json::object();
        row["pid"] = entry.pid;
        row["ppid"] = entry.ppid;
        row["rss"] = entry.rss;
        row["cpu_ms"] = entry.cpu_ms ? Json(*entry.cpu_ms) : Json(nullptr);
        row["name"] = entry.name.value_or("");
        row["started_at"] = entry.started_at ? Json(*entry.started_at) : Json(nullptr);
        row["command_line"] = entry.command_line.value_or("");
        processes.push_back(std::move(row));
    }
    Json body = Json::object();
    body["sampled_at"] = snapshot.sampled_at;
    body["processes"] = std::move(processes);
    return body;
}

Json process_snapshot_push_json(const ProcessSnapshot& snapshot) {
    Json processes = Json::array();
    for (const ProcEntry& entry : snapshot.processes) {
        Json row = Json::object();
        row["pid"] = entry.pid;
        row["ppid"] = entry.ppid;
        row["rss"] = entry.rss;
        if (entry.cpu_ms) row["cpuMs"] = *entry.cpu_ms;
        if (entry.name) row["name"] = *entry.name;
        if (entry.started_at) row["startedAt"] = *entry.started_at;
        if (entry.command_line) row["commandLine"] = *entry.command_line;
        processes.push_back(std::move(row));
    }
    Json body = Json::object();
    body["sampledAt"] = snapshot.sampled_at;
    body["processes"] = std::move(processes);
    return body;
}

} // namespace excubitor::monitor
