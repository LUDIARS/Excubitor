// Domain: scanner
#include "monitor/health_probe.hpp"

#include "common/json_fields.hpp"
#include "monitor/periodic.hpp"
#include "process/port_rules.hpp"
#include "process/service_version.hpp"
#include "process/shell_run.hpp"
#include "supervisor/loopback_http.hpp"

#include <lapilli/budget.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/http/client.hpp>
#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <mutex>

namespace excubitor::monitor {
namespace {

using lapilli::Json;

constexpr std::size_t kMaxBodyBytes = 16u << 10;
constexpr std::size_t kMaxVersionLength = 64;

ServiceHealth failed(std::string detail) { return {false, "failed", std::move(detail), std::nullopt}; }

std::string health_type(const Json& service) {
    const Json* health = fields::member(service, "health");
    return health == nullptr ? std::string() : fields::text_or_empty(*health, "type");
}

bool uses_port_health(const Json& service) {
    const std::string type = health_type(service);
    return type != "http" && type != "tcp" && type != "cmd" && type != "process";
}

ServiceHealth probe_http(const std::string& url, std::chrono::milliseconds timeout) {
    int status = 0;
    bool json = false;
    bool too_large = false;
    std::string body;
    lapilli::http::ClientRequest request;
    request.url = url;
    request.redirect = lapilli::http::RedirectMode::follow;
    request.max_redirects = 20;
    request.timeout = timeout;
    request.connect_timeout = timeout;
    request.max_body = lapilli::unlimited;  // on_chunk stops after 16 KiB
    request.user_agent = "excubitor-monitor";
    request.headers.emplace_back("accept", "*/*");
    request.on_head = [&](const lapilli::http::ClientResponse& head) {
        status = head.status;
        json = lapilli::text::ascii_lower(head.header("content-type").value_or("")).find("json") != std::string::npos;
    };
    request.on_chunk = [&](std::string_view chunk) {
        if (!json) return false;
        body.append(chunk);
        too_large = body.size() > kMaxBodyBytes;
        return !too_large;
    };
    try {
        lapilli::http::fetch(request);
    } catch (const lapilli::http::FetchError& error) {
        // The answer's head decides; a body that breaks off or takes too long only loses the version.
        if (status == 0) {
            if (error.kind() == lapilli::http::FetchErrorKind::timeout) return failed("The operation was aborted due to timeout");
            return failed(std::string("fetch failed: ") + error.what());
        }
        body.clear();
    }
    const bool ok = status >= 200 && status <= 299;
    ServiceHealth result{ok, ok ? "http" : "failed", "HTTP " + std::to_string(status), std::nullopt};
    if (ok && json && !too_large) result.reported_version = reported_version_of(body);
    return result;
}

/** execCapture of health.command: .cmd / .bat through the shell on Windows, else the program itself. */
ServiceHealth probe_command(const std::string& command, const Json& health, const std::string& cwd, std::chrono::milliseconds timeout) {
    bool ok = false;
    std::string error_text;
#ifdef _WIN32
    if (lapilli::process::is_shell_script_name(command)) {
        std::string line = command;
        for (const Json& arg : fields::list(health, "args")) {
            if (arg.is_string()) line += " " + arg.get<std::string>();
        }
        const auto result = process::run_shell(line, cwd, timeout);
        ok = result.ok;
        error_text = result.stderr_text;
    } else
#endif
    {
        lapilli::process::Spec spec;
        spec.argv = {command};
        for (const Json& arg : fields::list(health, "args")) {
            if (arg.is_string()) spec.argv.push_back(arg.get<std::string>());
        }
        if (!cwd.empty()) spec.cwd = lapilli::fs::from_utf8(cwd);
        spec.timeout = timeout;
        spec.max_stderr = 64u << 10;
        spec.stderr_tail_only = true;
        const auto result = lapilli::process::run(spec);
        ok = result.ok();
        error_text = result.spawn_error ? result.spawn_error->message : lapilli::text::sanitize_utf8(result.err);
        if (result.timed_out) error_text += "\n[timeout]";
    }
    if (ok) return {true, "cmd", "exit 0", std::nullopt};
    const std::u16string units = lapilli::text::to_utf16(error_text);
    return failed(lapilli::text::to_utf8(units.size() > 200 ? units.substr(units.size() - 200) : units));
}

} // namespace

std::optional<std::string> reported_version_of(const std::string& body) {
    const auto parsed = lapilli::json::try_parse(lapilli::text::sanitize_utf8(body));
    if (!parsed || !parsed->is_object()) return std::nullopt;
    const auto found = parsed->find("version");
    if (found == parsed->end()) return std::nullopt;
    auto version = process::normalized_version_component(*found);
    if (version && lapilli::text::to_utf16(*version).size() > kMaxVersionLength) return std::nullopt;
    return version;
}

std::optional<std::set<std::string>> images_of(const ProcessSnapshot& snapshot) {
    std::set<std::string> images;
    for (const ProcEntry& entry : snapshot.processes) {
        if (entry.name && !entry.name->empty()) images.insert(lapilli::text::ascii_lower(*entry.name));
    }
    return images.empty() ? std::nullopt : std::optional(std::move(images));
}

HealthObservations read_health_observations(const Json& services, const ProbeDeps& deps) {
    HealthObservations observed;
    bool need_ports = false;
    bool need_images = false;
    for (const Json& service : services) {
        need_ports = need_ports || uses_port_health(service);
        need_images = need_images || (health_type(service) == "process" && fields::text(service, "process_match"));
    }
    if (need_ports) {
        observed.listening.emplace();
        observed.listening_outside_tailscale.emplace();
        for (const auto& listener : deps.raw_listeners()) {
            observed.listening->insert(listener.port);
            if (!process::is_tailscale_address(listener.address)) observed.listening_outside_tailscale->insert(listener.port);
        }
    }
    if (need_images) observed.images = deps.images();
    return observed;
}

ServiceHealth probe_service(const Json& service, const HealthObservations& observed, std::chrono::milliseconds timeout) {
    const std::string type = health_type(service);
    const Json health = type.empty() ? Json::object() : service["health"];
    const auto ports = process::managed_ports_for_service(service);
    if (type == "http") {
        const std::string url = fields::text_or_empty(health, "url");
        return url.empty() ? failed("http health url missing") : probe_http(url, timeout);
    }
    if (type == "tcp") {
        if (ports.empty()) return failed("tcp health port missing");
        const long long port = static_cast<long long>(fields::number(service, "port").value_or(static_cast<double>(ports.front().port)));
        const bool ok = supervisor::loopback_tcp_connect(static_cast<int>(port), timeout);
        return {ok, ok ? "tcp" : "failed", "localhost:" + std::to_string(port), std::nullopt};
    }
    if (type == "cmd") {
        const std::string command = fields::text_or_empty(health, "command");
        if (command.empty()) return failed("health.command is required for cmd health");
        return probe_command(command, health, fields::text_or_empty(service, "cwd"), timeout);
    }
    if (type == "process") {
        const auto match = fields::text(service, "process_match");
        if (!match || match->empty()) return {false, "not_configured", "process_match missing", std::nullopt};
        if (!observed.images) return failed("host process listing unavailable");
        const bool alive = observed.images->count(lapilli::text::ascii_lower(*match)) > 0;
        return {alive, alive ? "process" : "failed", *match, std::nullopt};
    }
    const auto& listening = process::uses_tailscale_serve(service) ? observed.listening_outside_tailscale : observed.listening;
    std::string numbers;
    for (const auto& port : ports) {
        if (listening && listening->count(port.port) > 0) {
            return {true, "port", port.role + ":" + std::to_string(port.port), std::nullopt};
        }
        numbers += (numbers.empty() ? "" : ",") + std::to_string(port.port);
    }
    if (ports.empty()) return {};
    return failed("no configured port listening (" + numbers + ")");
}

std::map<std::string, ServiceHealth> probe_services(const Json& services, const HealthObservations& observed, std::size_t concurrency) {
    std::vector<ServiceHealth> results(services.size());
    for_each_limited(services.size(), concurrency, [&](std::size_t i) {
        try {
            results[i] = probe_service(services[i], observed);
        } catch (const std::exception& error) {
            results[i] = failed(error.what());
        }
    });
    std::map<std::string, ServiceHealth> by_code;
    for (std::size_t i = 0; i < services.size(); ++i) by_code[fields::text_or_empty(services[i], "code")] = std::move(results[i]);
    return by_code;
}

bool needs_ownership_check(const Json& service) {
    return fields::text_or_empty(service, "runtime") == "native" && !process::managed_ports_for_service(service).empty();
}

ServiceHealth verify_native_ownership(const Json& service, ServiceHealth result, const std::vector<process::PortListener>& listeners,
                                      std::optional<long long> recorded_pid) {
    if (!result.ok || !recorded_pid || !needs_ownership_check(service)) return result;
    std::set<long long> ports;
    for (const auto& port : process::managed_ports_for_service(service)) ports.insert(port.port);
    std::vector<long long> holders;
    for (const auto& listener : listeners) {
        if (ports.count(listener.port) == 0) continue;
        for (const long long pid : listener.pids) {
            if (std::find(holders.begin(), holders.end(), pid) == holders.end()) holders.push_back(pid);
        }
    }
    if (holders.empty() || std::find(holders.begin(), holders.end(), *recorded_pid) != holders.end()) return result;
    std::string text;
    for (const long long pid : holders) text += (text.empty() ? "" : ",") + std::to_string(pid);
    return failed("declared port is held by pid " + text + ", not the recorded pid " + std::to_string(*recorded_pid));
}

} // namespace excubitor::monitor
