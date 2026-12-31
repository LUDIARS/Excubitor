// Domain: mcp-server
#include "remote_mcp/policy.hpp"

#include <algorithm>

namespace excubitor::remote_mcp {
namespace {

bool contains(const std::vector<std::string>& list, const std::string& word) { return std::find(list.begin(), list.end(), word) != list.end(); }

bool always_denied(const std::string& code) {
    constexpr std::string_view own = "excubitor";
    if (code.starts_with(own) && (code.size() == own.size() || std::string_view("-_.").find(code[own.size()]) != std::string_view::npos)) return true;
    return code.find("cloudflared") != std::string::npos;
}

/** The service's own entry, else the one for every service. */
const std::vector<std::string>* configured(const Config& config, const std::string& code) {
    auto found = config.allowed_services.find(code);
    if (found == config.allowed_services.end()) found = config.allowed_services.find(kAnyService);
    return found == config.allowed_services.end() ? nullptr : &found->second;
}

} // namespace

const std::vector<std::string>& all_scopes() {
    static const std::vector<std::string> all = {"excubitor.read", "excubitor.control", "excubitor.spawn"};
    return all;
}

std::optional<std::vector<std::string>> requested_scopes(const std::optional<std::string>& text) {
    std::vector<std::string> out;
    std::string word;
    for (const char c : text.value_or("") + " ") {
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            word += c;
            continue;
        }
        if (!word.empty() && !contains(all_scopes(), word)) return std::nullopt;
        if (!word.empty() && !contains(out, word)) out.push_back(word);
        word.clear();
    }
    return out.empty() ? all_scopes() : out;
}

bool has_scope(const std::vector<std::string>& granted, const std::string& kind) { return contains(granted, "excubitor." + kind); }

std::vector<std::string> allowed_actions(const Config& config, const std::string& code) {
    const auto* actions = configured(config, code);
    return actions == nullptr || always_denied(code) ? std::vector<std::string>{} : *actions;
}

std::optional<std::string> control_refusal(const Config& config, const std::string& code, const std::string& action) {
    if (always_denied(code)) return "service_always_denied";
    const auto* actions = configured(config, code);
    if (actions == nullptr) return "service_not_in_allowlist";
    if (!contains(*actions, action)) return "action_not_in_allowlist";
    return std::nullopt;
}

std::optional<std::string> spawn_refusal(const Config& config, const std::string& spawn_template, const std::string& project) {
    if (!contains(config.spawn_templates, spawn_template)) return "template_not_in_allowlist";
    if (!contains(config.spawn_projects, project)) return "project_not_in_allowlist";
    return std::nullopt;
}

bool ever_allowed(const Config& config, const std::string& action) {
    return std::any_of(config.allowed_services.begin(), config.allowed_services.end(), [&action](const auto& entry) { return contains(entry.second, action); });
}

} // namespace excubitor::remote_mcp
