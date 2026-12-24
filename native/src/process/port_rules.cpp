// Domain: service-startup
#include "process/port_rules.hpp"
#include "common/number_text.hpp"

#include <algorithm>
#include <cctype>
#include <regex>
#include <set>

namespace excubitor::process {
namespace {

// JS tests the patterns against `${name}\n${commandLine}` with ^ and $ meaning the whole text.
// std::regex implementations differ on whether ^ and $ also match at line breaks, so the text is
// framed with \x01 ... \x02 and the patterns spell those instead of ^ and $.
const std::vector<std::regex>& forwarder_patterns() {
    static const std::vector<std::regex> patterns = [] {
        const auto flags = std::regex::ECMAScript | std::regex::icase;
        return std::vector<std::regex>{
            std::regex("orbstack", flags),
            std::regex("com[.]docker[.](backend|vpnkit|proxy)", flags),
            std::regex("(\\x01|[\\\\/])vpnkit([.]exe)?(\\s|\\x02)", flags),
            std::regex("(\\x01|[\\\\/])docker-proxy([.]exe)?(\\s|\\x02)", flags),
            std::regex("(\\x01|[\\\\/])wslrelay([.]exe)?(\\s|\\x02)", flags),
            std::regex("docker desktop", flags),
            std::regex("rancher desktop", flags),
            std::regex("(\\x01|[\\\\/])(limactl|colima)(\\s|\\x02)", flags),
        };
    }();
    return patterns;
}

std::string lower_ascii(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool is_tailscaled(std::string_view name) {
    const std::string lower = lower_ascii(name);
    return lower == "tailscaled" || lower == "tailscaled.exe";
}

/** A JS number (Json number) that is a port; nullopt for anything else (typeof !== 'number'). */
std::optional<long long> number_of(const Json& value) {
    if (value.is_number_integer() || value.is_number_unsigned()) return value.get<long long>();
    if (value.is_number_float()) return static_cast<long long>(value.get<double>());
    return std::nullopt;
}

} // namespace

bool is_container_port_forwarder(const std::optional<ProcessDescription>& process) {
    if (!process) return false;
    const std::string text = "\x01" + process->name.value_or("") + "\n" + process->command_line.value_or("") + "\x02";
    return std::any_of(forwarder_patterns().begin(), forwarder_patterns().end(),
                       [&](const std::regex& pattern) { return std::regex_search(text, pattern); });
}

bool is_tailscale_address(std::string_view address) {
    std::string bare(address);
    if (!bare.empty() && bare.front() == '[') bare.erase(0, 1);
    if (!bare.empty() && bare.back() == ']') bare.pop_back();
    if (const std::size_t zone = bare.find('%'); zone != std::string::npos) bare.erase(zone);
    bare = lower_ascii(bare);
    if (bare.rfind("fd7a:115c:a1e0:", 0) == 0) return true;
    std::vector<int> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t dot = bare.find('.', start);
        const std::string part = bare.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (part.empty() || part.size() > 3 ||
            !std::all_of(part.begin(), part.end(), [](char c) { return c >= '0' && c <= '9'; })) {
            return false;
        }
        const int value = require_integer<int>(part);
        if (value > 255) return false;
        parts.push_back(value);
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    return parts.size() == 4 && parts[0] == 100 && parts[1] >= 64 && parts[1] <= 127;
}

bool is_tailscale_serve_binding(const PortBinding& binding) {
    return binding.process_name && !binding.process_name->empty() && is_tailscaled(*binding.process_name) &&
           is_tailscale_address(binding.address);
}

bool uses_tailscale_serve(const Json& service) {
    const Json* value = &service;
    Json parsed;
    if (service.is_string()) {
        auto result = lapilli::json::try_parse(service.get<std::string>());
        if (!result) return false;
        parsed = std::move(*result);
        value = &parsed;
    }
    if (!value->is_object()) return false;
    const auto found = value->find("tailscale_serve");
    return found != value->end() && found->is_boolean() && found->get<bool>();
}

std::vector<PortListener> listeners_for_service(const Json& service, const std::vector<PortListener>& listeners) {
    if (!uses_tailscale_serve(service)) return listeners;
    std::vector<PortListener> out;
    for (const PortListener& listener : listeners) {
        if (std::none_of(listener.bindings.begin(), listener.bindings.end(), is_tailscale_serve_binding)) {
            out.push_back(listener);
            continue;
        }
        PortListener kept_listener;
        kept_listener.port = listener.port;
        for (const PortBinding& binding : listener.bindings) {
            if (!is_tailscale_serve_binding(binding)) kept_listener.bindings.push_back(binding);
        }
        if (kept_listener.bindings.empty()) continue;
        for (const PortBinding& binding : kept_listener.bindings) {
            if (binding.pid > 0 &&
                std::find(kept_listener.pids.begin(), kept_listener.pids.end(), binding.pid) == kept_listener.pids.end()) {
                kept_listener.pids.push_back(binding.pid);
            }
            if (binding.process_name && !binding.process_name->empty() &&
                std::find(kept_listener.process_names.begin(), kept_listener.process_names.end(), *binding.process_name) ==
                    kept_listener.process_names.end()) {
                kept_listener.process_names.push_back(*binding.process_name);
            }
        }
        out.push_back(std::move(kept_listener));
    }
    return out;
}

std::vector<ManagedPort> managed_ports_for_service(const Json& service) {
    std::vector<ManagedPort> out;
    std::set<long long> seen;
    const auto add = [&](std::string role, const Json* port, std::optional<std::string> env) {
        if (port == nullptr) return;
        const auto number = number_of(*port);
        if (!number || seen.count(*number)) return;
        seen.insert(*number);
        out.push_back({std::move(role), *number, std::move(env)});
    };
    const auto field = [&](const char* key) -> const Json* {
        const auto found = service.find(key);
        return found == service.end() ? nullptr : &*found;
    };
    if (!service.is_object()) return out;
    const Json* component = field("component");
    add(component && component->is_string() ? component->get<std::string>() : "service", field("port"), std::nullopt);
    add("frontend", field("frontend_port"), std::nullopt);
    add("backend", field("backend_port"), std::nullopt);
    if (const Json* ports = field("ports"); ports && ports->is_array()) {
        for (const Json& entry : *ports) {
            if (!entry.is_object()) continue;
            const auto role = entry.find("role");
            const auto port = entry.find("port");
            const auto env = entry.find("env");
            add(role != entry.end() && role->is_string() ? role->get<std::string>() : "",
                port == entry.end() ? nullptr : &*port,
                env != entry.end() && env->is_string() ? std::optional<std::string>(env->get<std::string>()) : std::nullopt);
        }
    }
    return out;
}

bool is_local_process_runtime(std::string_view runtime) {
    return runtime == "node" || runtime == "python" || runtime == "dev-process-md" || runtime == "app" || runtime == "native";
}

} // namespace excubitor::process
