// Domain: startup-preflight
#include "preflight/port_checks.hpp"

#include "common/json_fields.hpp"
#include "process/describe.hpp"
#include "process/port_rules.hpp"

#include <algorithm>
#include <map>
#include <string>

namespace excubitor::preflight {
namespace {

const process::PortListener* listener_on(const std::vector<process::PortListener>& listeners, long long port) {
    const auto found = std::ranges::find_if(listeners, [port](const auto& listener) { return listener.port == port; });
    return found == listeners.end() ? nullptr : &*found;
}

std::string holder_of(const process::PortListener& listener) {
    std::string out;
    for (const auto& name : listener.process_names) out += (out.empty() ? "" : ",") + name;
    std::string pids;
    for (const long long pid : listener.pids) pids += (pids.empty() ? "" : ",") + std::to_string(pid);
    if (!pids.empty()) out += (out.empty() ? "pid " : " pid ") + pids;
    return out.empty() ? "持ち主は不明" : out;
}

} // namespace

PortView read_ports(int own_port) {
    PortView view;
    view.is_container_forwarder = [](long long pid) {
        return process::is_container_port_forwarder(process::describe_process(pid));
    };
    const auto rows = process::raw_listeners();
    // The listing is empty when it fails too, so an empty one is not taken for "everything is free".
    const bool trusted = own_port > 0 ? std::ranges::any_of(rows, [own_port](const auto& row) { return row.port == own_port; })
                                      : !rows.empty();
    if (trusted) view.listeners = process::group_listeners(rows, process::process_names().value_or(std::map<long long, std::string>{}));
    return view;
}

void check_ports(const Json& service, const PortView& ports, Checks& out) {
    const auto declared = process::managed_ports_for_service(service);
    if (declared.empty()) return;
    if (!ports.listeners) {
        for (const auto& port : declared) {
            out.push_back({"port.in_use", Status::unknown, port.role + ":" + std::to_string(port.port),
                           "待ち受けの一覧を読めない"});
        }
        return;
    }
    const auto visible = process::listeners_for_service(service, *ports.listeners);
    const auto primary = fields::number(service, "port");
    const bool running = primary && listener_on(visible, static_cast<long long>(*primary)) != nullptr;
    for (const auto& port : declared) {
        const std::string subject = port.role + ":" + std::to_string(port.port);
        const auto* holder = listener_on(visible, port.port);
        if (holder == nullptr) {
            out.push_back({"port.in_use", Status::ok, subject, "空き"});
            continue;
        }
        const std::string who = "使用中 (" + holder_of(*holder) + ")";
        const bool forwarder = ports.is_container_forwarder &&
                               std::ranges::any_of(holder->pids, [&ports](long long pid) { return ports.is_container_forwarder(pid); });
        if (primary && port.port == static_cast<long long>(*primary)) {
            out.push_back(forwarder ? Check{"port.in_use", Status::fail, subject,
                                            who + "。コンテナの転送なので、起動すると全部のコンテナに影響する"}
                                    : Check{"port.in_use", Status::warn, subject,
                                            who + "。起動済みか別のプロセス。起動の処理は管理外の持ち主を止める"});
        } else if (running) {
            out.push_back({"port.in_use", Status::warn, subject, who + "。起動済みと見る"});
        } else {
            out.push_back({"port.in_use", Status::fail, subject, who + "。起動の処理はこの port を空けない"});
        }
    }
}

void check_declared_ports(const Json& service, const Json& services, Checks& out) {
    const std::string code = fields::text_or_empty(service, "code");
    Json enabled = Json::array();
    for (const Json& entry : services) {
        if (!fields::is_true(entry, "disabled") || fields::text_or_empty(entry, "code") == code) enabled.push_back(entry);
    }
    // The port report already knows which pairs (a service and its development copy) may share a port.
    const auto snapshot = process::PortSnapshot::build(enabled, {}, process::ListenerSample{});
    if (!snapshot) return;
    for (const Json& conflict : snapshot->report().at("declaredConflicts")) {
        std::string own;
        std::string others;
        for (const Json& item : conflict.at("codes")) {
            const std::string label = item.get<std::string>();
            if (label.starts_with(code + ":")) own = label.substr(code.size() + 1);
            else others += (others.empty() ? "" : ", ") + label;
        }
        if (own.empty()) continue;
        out.push_back({"port.declared", Status::warn, own + ":" + std::to_string(conflict.at("port").get<int>()),
                       "同じ port を別のサービスも宣言している: " + others});
    }
}

std::optional<bool> is_listening(const Json& service, const PortView& ports) {
    const auto declared = process::managed_ports_for_service(service);
    if (declared.empty() || !ports.listeners) return std::nullopt;
    const auto visible = process::listeners_for_service(service, *ports.listeners);
    return std::ranges::any_of(declared, [&visible](const auto& port) { return listener_on(visible, port.port) != nullptr; });
}

} // namespace excubitor::preflight
