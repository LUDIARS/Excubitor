// Domain: scanner
#include "monitor/port_report.hpp"

#include "common/json_fields.hpp"
#include "process/port_rules.hpp"

#include <algorithm>

namespace excubitor::monitor {
namespace {

using lapilli::Json;

using fields::is_true;

std::string text_of(const Json& value, const char* key) { return fields::text_or_empty(value, key); }

const Json& services_of(const Json& catalog) { return fields::list(catalog, "services"); }

bool is_develop_pair(const Json& a, const Json& b) {
    const std::string project = text_of(a, "project_code");
    if (project.empty() || project != text_of(b, "project_code")) return false;
    return (is_true(a, "develop_derived") && text_of(a, "develop_from") == text_of(b, "code")) ||
           (is_true(b, "develop_derived") && text_of(b, "develop_from") == text_of(a, "code"));
}

struct Declaration {
    const Json* service;
    std::string role;
};

std::map<long long, std::vector<Declaration>> declarations_by_port(const Json& catalog) {
    std::map<long long, std::vector<Declaration>> by_port;
    for (const Json& service : services_of(catalog)) {
        for (const auto& managed : process::managed_ports_for_service(service)) by_port[managed.port].push_back({&service, managed.role});
    }
    return by_port;
}

std::string key_of(const Declaration& declaration) { return text_of(*declaration.service, "code") + ":" + declaration.role; }

/** detectConcurrentDevelopConflicts */
std::set<std::string> concurrent_develop_conflicts(const Json& catalog, const StateByCode& states, const std::set<long long>& listening) {
    std::set<std::string> conflicts;
    const auto running = [&states](const Json& service) {
        const auto state = states.find(text_of(service, "code"));
        return state != states.end() && state->second == "running";
    };
    for (const auto& [port, declarations] : declarations_by_port(catalog)) {
        if (listening.count(port) == 0) continue;
        for (std::size_t i = 0; i < declarations.size(); ++i) {
            for (std::size_t j = i + 1; j < declarations.size(); ++j) {
                const Json& a = *declarations[i].service;
                const Json& b = *declarations[j].service;
                if (!is_develop_pair(a, b) || !running(a) || !running(b)) continue;
                conflicts.insert(key_of(declarations[i]));
                conflicts.insert(key_of(declarations[j]));
            }
        }
    }
    return conflicts;
}

Json numbers(const std::vector<long long>& values) {
    Json out = Json::array();
    for (const long long value : values) out.push_back(value);
    return out;
}

Json texts(const std::vector<std::string>& values) {
    Json out = Json::array();
    for (const std::string& value : values) out.push_back(value);
    return out;
}

std::string joined(const std::vector<long long>& values) {
    std::string out;
    for (const long long value : values) out += (out.empty() ? "" : ", ") + std::to_string(value);
    return out;
}

} // namespace

Json PortReport::to_json() const {
    Json body = Json::object();
    Json listener_rows = Json::array();
    for (const auto& listener : listeners) {
        Json row = Json::object();
        row["port"] = listener.port;
        row["pids"] = numbers(listener.pids);
        row["processNames"] = texts(listener.process_names);
        Json bindings = Json::array();
        for (const auto& binding : listener.bindings) {
            Json item = Json::object();
            item["address"] = binding.address;
            item["pid"] = binding.pid;
            if (binding.process_name) item["processName"] = *binding.process_name;
            bindings.push_back(std::move(item));
        }
        row["bindings"] = std::move(bindings);
        listener_rows.push_back(std::move(row));
    }
    body["listeners"] = std::move(listener_rows);
    Json declared = Json::array();
    for (const auto& conflict : declared_conflicts) {
        Json row = Json::object();
        row["port"] = conflict.port;
        row["codes"] = texts(conflict.codes);
        declared.push_back(std::move(row));
    }
    body["declaredConflicts"] = std::move(declared);
    Json service_rows = Json::array();
    for (const auto& service : services) {
        Json row = Json::object();
        row["code"] = service.code;
        row["name"] = service.name;
        row["role"] = service.role;
        row["port"] = service.port;
        row["state"] = service.state;
        row["listening"] = service.listening;
        row["pids"] = numbers(service.pids);
        row["processNames"] = texts(service.process_names);
        row["conflict"] = service.conflict;
        service_rows.push_back(std::move(row));
    }
    body["services"] = std::move(service_rows);
    body["hasConflict"] = has_conflict;
    return body;
}

std::vector<DeclaredConflict> detect_declared_conflicts(const Json& catalog) {
    std::vector<DeclaredConflict> conflicts;
    for (const auto& [port, declarations] : declarations_by_port(catalog)) {
        DeclaredConflict conflict;
        conflict.port = port;
        for (std::size_t i = 0; i < declarations.size(); ++i) {
            for (std::size_t j = 0; j < declarations.size(); ++j) {
                if (i == j || is_develop_pair(*declarations[i].service, *declarations[j].service)) continue;
                conflict.codes.push_back(key_of(declarations[i]));
                break;
            }
        }
        if (conflict.codes.size() > 1) conflicts.push_back(std::move(conflict));
    }
    return conflicts;
}

PortReport build_port_report(const Json& catalog, const StateByCode& states, std::vector<process::PortListener> listeners) {
    std::map<long long, const process::PortListener*> by_port;
    std::set<long long> listening;
    for (const auto& listener : listeners) {
        by_port[listener.port] = &listener;
        listening.insert(listener.port);
    }
    const std::set<std::string> develop = concurrent_develop_conflicts(catalog, states, listening);
    PortReport report;
    for (const Json& service : services_of(catalog)) {
        for (const auto& managed : process::managed_ports_for_service(service)) {
            ServicePortStatus status;
            status.code = text_of(service, "code");
            status.name = text_of(service, "name");
            status.role = managed.role;
            status.port = managed.port;
            const auto state = states.find(status.code);
            status.state = state == states.end() ? "unknown" : state->second;
            if (const auto raw = by_port.find(managed.port); raw != by_port.end()) {
                const auto own = process::listeners_for_service(service, {*raw->second});
                if (!own.empty()) {
                    status.listening = true;
                    status.pids = own.front().pids;
                    status.process_names = own.front().process_names;
                }
            }
            status.conflict = status.listening && (status.state != "running" || develop.count(status.code + ":" + status.role) > 0);
            report.has_conflict = report.has_conflict || status.conflict;
            report.services.push_back(std::move(status));
        }
    }
    report.declared_conflicts = detect_declared_conflicts(catalog);
    report.listeners = std::move(listeners);
    return report;
}

PortReportCache::PortReportCache(PortReportDeps deps) : deps_(std::move(deps)) {}

PortReportCache::~PortReportCache() { stop(); }

void PortReportCache::start() {
    if (thread_.joinable()) return;
    wanted_ = true;
    thread_ = std::thread([this] {
        std::unique_lock lock(mutex_);
        while (true) {
            wake_.wait(lock, [this] { return stopping_ || wanted_; });
            if (stopping_) return;
            lock.unlock();
            std::shared_ptr<const PortReport> next;
            try {
                next = std::make_shared<const PortReport>(build_port_report(*deps_.catalog(), deps_.states(), deps_.listeners()));
            } catch (const std::exception& error) {
                deps_.on_error(error.what());
            }
            lock.lock();
            wanted_ = false;
            // A failed read waits for the age too, so it is not tried again on every request.
            read_at_ = std::chrono::steady_clock::now();
            if (next) current_ = {next, true};
        }
    });
}

void PortReportCache::stop() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

PortReportSnapshot PortReportCache::snapshot() {
    PortReportSnapshot answer;
    {
        std::lock_guard lock(mutex_);
        if (!wanted_ && (!read_at_ || std::chrono::steady_clock::now() - *read_at_ >= deps_.max_age)) {
            wanted_ = true;
            wake_.notify_all();
        }
        answer = current_;
    }
    if (answer.report) return answer;
    // Before the first read: every declared port, not listening.
    return {std::make_shared<const PortReport>(build_port_report(*deps_.catalog(), deps_.states(), {})), false};
}

const char* port_owner_name(PortOwner owner) {
    switch (owner) {
        case PortOwner::managed: return "managed";
        case PortOwner::unmanaged: return "unmanaged";
        case PortOwner::free: return "free";
        case PortOwner::unknown: break;
    }
    return "unknown";
}

PortOwnership classify_port_ownership(std::optional<long long> port, std::optional<long long> managed_pid,
                                      const std::vector<process::PortListener>& listeners, std::optional<bool> health_ok, bool local) {
    PortOwnership result;
    if (!local || !port) return result;
    const auto listener = std::find_if(listeners.begin(), listeners.end(), [&](const auto& entry) { return entry.port == *port; });
    if (listener != listeners.end()) result.holder_pids = listener->pids;
    const std::string port_text = std::to_string(*port);
    if (result.holder_pids.empty()) {
        result.owner = PortOwner::free;
        result.health_trusted = health_ok != std::optional<bool>(true);
        if (!result.health_trusted) {
            result.reason = "health は ok だが port " + port_text + " を LISTEN しているプロセスが無い (観測が古い)";
        }
        return result;
    }
    if (managed_pid && std::find(result.holder_pids.begin(), result.holder_pids.end(), *managed_pid) != result.holder_pids.end()) {
        result.owner = PortOwner::managed;
        return result;
    }
    result.owner = PortOwner::unmanaged;
    result.health_trusted = false;
    result.reason = "port " + port_text + " を管理外のプロセス (pid=" + joined(result.holder_pids) + ") が握っている" +
                    (managed_pid ? " — Excubitor が把握している pid は " + std::to_string(*managed_pid)
                                 : std::string(" — Excubitor はこのサービスの pid を把握していない"));
    return result;
}

} // namespace excubitor::monitor
