// Domain: update
#include "common/health_port.hpp"
#include "daily/daily_runtime.hpp"

#include "process/listeners.hpp"
#include "process/port_rules.hpp"
#include "supervisor/loopback_http.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/process.hpp>

#include <algorithm>
#include <memory>
#include <set>
#include <stdexcept>

namespace excubitor::daily {
namespace {

std::optional<std::string> text_of(const Json& object, const char* key) {
    if (!object.is_object()) return std::nullopt;
    const auto found = object.find(key);
    if (found == object.end() || !found->is_string()) return std::nullopt;
    return found->get<std::string>();
}

std::vector<std::string> strings_of(const Json& object, const char* key) {
    std::vector<std::string> out;
    if (!object.is_object()) return out;
    const auto found = object.find(key);
    if (found == object.end() || !found->is_array()) return out;
    for (const auto& item : *found) {
        if (item.is_string()) out.push_back(item.get<std::string>());
    }
    return out;
}

std::string lower(std::string text) {
    for (auto& c : text) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    return text;
}

std::optional<long long> primary_health_port(const Json& service) {
    if (const auto port = service.find("port"); port != service.end() && port->is_number_integer()) return port->get<long long>();
    const auto ports = process::managed_ports_for_service(service);
    if (ports.empty()) return std::nullopt;
    return ports.front().port;
}

} // namespace

bool probe_service_health(const Json& service, const HealthProbeDeps& deps, std::chrono::milliseconds timeout) {
    const Json health = service.is_object() && service.contains("health") ? service["health"] : Json(nullptr);
    const auto type = text_of(health, "type").value_or("");
    if (type == "http") {
        const auto url = text_of(health, "url");
        if (!url || url->empty() || !deps.fetch) return false;
        try {
            (void)explicit_health_port(*url);
            lapilli::http::ClientRequest request;
            request.url = *url;
            request.timeout = timeout;
            request.connect_timeout = timeout;
            request.max_body = 1u << 20;
            return deps.fetch(request).ok();
        } catch (const std::exception&) {
            return false;
        }
    }
    if (type == "tcp") {
        const auto port = primary_health_port(service);
        return port && deps.tcp_connect && deps.tcp_connect(static_cast<int>(*port), timeout);
    }
    if (type == "cmd") {
        const auto command = text_of(health, "command");
        if (!command || command->empty() || !deps.run) return false;
        return deps.run(*command, strings_of(health, "args"), text_of(service, "cwd").value_or(""), timeout);
    }
    if (type == "process") {
        const auto match = text_of(service, "process_match");
        if (!match || !deps.images) return false;
        const auto images = deps.images();
        if (!images) return false;
        return std::any_of(images->begin(), images->end(), [&](const std::string& image) { return lower(image) == lower(*match); });
    }
    if (!deps.listening_ports) return false;
    const auto listening = deps.listening_ports(service);
    for (const auto& port : process::managed_ports_for_service(service)) {
        if (std::find(listening.begin(), listening.end(), static_cast<int>(port.port)) != listening.end()) return true;
    }
    return false;
}

HealthProbeDeps default_health_probe_deps(std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch) {
    HealthProbeDeps deps;
    deps.fetch = std::move(fetch);
    deps.tcp_connect = [](int port, std::chrono::milliseconds timeout) { return supervisor::loopback_tcp_connect(port, timeout); };
    deps.run = [](const std::string& command, const std::vector<std::string>& args, const std::string& cwd,
                  std::chrono::milliseconds timeout) {
        lapilli::process::Spec spec;
        spec.argv.push_back(command);
        spec.argv.insert(spec.argv.end(), args.begin(), args.end());
        if (!cwd.empty()) spec.cwd = lapilli::fs::from_utf8(cwd);
        spec.timeout = timeout;
        spec.capture_stdout = false;
        spec.stderr_tail_only = true;
        spec.max_stderr = 4096;
        return lapilli::process::run(spec).ok();
    };
    deps.images = []() -> std::optional<std::vector<std::string>> {
        const auto names = process::process_names();
        if (!names || names->empty()) return std::nullopt;
        std::vector<std::string> images;
        for (const auto& [pid, name] : *names) {
            (void)pid;
            images.push_back(name);
        }
        return images;
    };
    deps.listening_ports = [](const Json& service) {
        std::vector<int> ports;
        for (const auto& listener : process::listeners_for_service(service, process::list_listeners())) ports.push_back(listener.port);
        return ports;
    };
    return deps;
}

DailyRuntime make_daily_runtime(DailyRuntimeHooks hooks) {
    auto shared = std::make_shared<DailyRuntimeHooks>(std::move(hooks));
    DailyRuntime runtime;
    runtime.catalog = [shared] { return shared->catalog(); };
    runtime.running = [shared](const Json& service) -> bool {
        const auto code = text_of(service, "code").value_or("");
        const auto kind = text_of(service, "runtime").value_or("");
        if (code == "excubitor") return shared->backend_running();
        if (process::is_local_process_runtime(kind)) return shared->validate_managed(code);
        const auto compose = text_of(service, "compose_file");
        if (kind != "docker-compose" || !compose || compose->empty()) throw std::runtime_error("unsupported lifecycle: " + code);
        std::vector<std::string> args{"compose", "-f", *compose, "ps", "--all", "--format", "json"};
        for (const auto& name : strings_of(service, "services")) args.push_back(name);
        const std::string output = shared->command("docker", args, text_of(service, "cwd").value_or(shared->process_cwd),
                                                   kDefaultCommandTimeout, false);
        std::vector<Json> rows;
        if (!output.empty() && output.front() == '[') {
            for (const auto& row : lapilli::json::parse(output)) rows.push_back(row);
        } else if (!output.empty()) {
            std::size_t start = 0;
            while (start <= output.size()) {
                const auto end = output.find('\n', start);
                rows.push_back(lapilli::json::parse(output.substr(start, end == std::string::npos ? std::string::npos : end - start)));
                if (end == std::string::npos) break;
                start = end + 1;
            }
        }
        const auto live = std::count_if(rows.begin(), rows.end(), [](const Json& row) {
            return row.is_object() && row.contains("State") && row["State"] == "running";
        });
        if (live != 0 && static_cast<std::size_t>(live) != rows.size()) throw std::runtime_error("mixed container state: " + code);
        return live > 0;
    };
    const auto running = runtime.running;
    runtime.stop = [shared, running](const Json& service) {
        const auto code = text_of(service, "code").value_or("");
        if (code == "excubitor") {
            shared->backend_stop();
            return;
        }
        // stop is still needed after a failed start, to cancel a scheduled process recovery.
        const auto result = shared->control(service, "stop", "daily-update");
        if (!result.ok && running(service)) throw std::runtime_error("stop failed: " + code);
    };
    runtime.start = [shared](const Json& service) {
        const auto code = text_of(service, "code").value_or("");
        if (code == "excubitor") {
            shared->backend_start();
            return;
        }
        const bool compose = text_of(service, "runtime") == std::optional<std::string>("docker-compose");
        const auto result = shared->control(service, compose ? "restart" : "start", "daily-update");
        if (!result.ok) throw std::runtime_error("start failed: " + code);
    };
    runtime.healthy = [shared, running](const Json& service) {
        if (!running(service)) return false;
        if (text_of(service, "code") == std::optional<std::string>("excubitor")) return true;  // start waited for readiness
        const auto kind = text_of(service, "runtime").value_or("");
        const Json health = service.contains("health") ? service["health"] : Json(nullptr);
        if (process::is_local_process_runtime(kind) && (!health.is_object() || text_of(health, "type") == std::optional<std::string>("process"))) {
            return true;
        }
        return probe_service_health(service, shared->health);
    };
    return runtime;
}

} // namespace excubitor::daily
