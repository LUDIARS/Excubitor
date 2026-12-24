// Domain: local-control
#include "supervisor/service_runner_args.hpp"
#include "common/number_text.hpp"

#include <stdexcept>

namespace excubitor::supervisor {
namespace {

constexpr const char* kServiceNamePrefix = "--service-name=";
constexpr const char* kPortPrefix = "--port=";

bool starts_with(const std::string& text, const std::string& prefix) { return text.compare(0, prefix.size(), prefix) == 0; }

std::string valid_service_name(const std::string& value) {
    bool ok = !value.empty();
    for (const char c : value) {
        const bool allowed = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
        if (!allowed) ok = false;
    }
    if (!ok) throw std::invalid_argument("invalid service name '" + value + "' (allowed: A-Z a-z 0-9 _ . -)");
    return value;
}

std::string valid_port(const std::string& value) {
    const auto invalid = [&value] { return std::invalid_argument("invalid port '" + value + "' (expected 1..65535)"); };
    if (value.empty()) throw invalid();
    for (const char c : value) {
        if (c < '0' || c > '9') throw invalid();
    }
    // Number(value): leading zeros fall away; anything past 15 digits is beyond the range anyway.
    std::size_t first = value.find_first_not_of('0');
    if (first == std::string::npos) throw invalid();
    const std::string digits = value.substr(first);
    if (digits.size() > 5) throw invalid();
    const long port = require_integer<long>(digits);
    if (port < 1 || port > 65535) throw invalid();
    return std::to_string(port);
}

// String.prototype.trim for the whitespace an environment value plausibly holds.
std::string trim(const std::string& value) {
    const char* space = " \t\r\n\v\f";
    const auto begin = value.find_first_not_of(space);
    if (begin == std::string::npos) return {};
    return value.substr(begin, value.find_last_not_of(space) - begin + 1);
}

} // namespace

std::vector<std::pair<std::string, std::string>> service_runner_environment(
    const std::vector<std::string>& args, const std::optional<std::string>& configured_service_name) {
    std::optional<std::string> service_name;
    if (configured_service_name && !trim(*configured_service_name).empty()) {
        service_name = valid_service_name(trim(*configured_service_name));
    }
    std::optional<std::string> port;
    bool saw_service_name = false;
    bool saw_port = false;
    for (const auto& argument : args) {
        if (starts_with(argument, kServiceNamePrefix)) {
            if (saw_service_name) throw std::invalid_argument("duplicate --service-name argument");
            saw_service_name = true;
            service_name = valid_service_name(argument.substr(std::string(kServiceNamePrefix).size()));
            continue;
        }
        if (starts_with(argument, kPortPrefix)) {
            if (saw_port) throw std::invalid_argument("duplicate --port argument");
            saw_port = true;
            port = valid_port(argument.substr(std::string(kPortPrefix).size()));
            continue;
        }
        throw std::invalid_argument("unsupported argument '" + argument + "'; expected --service-name=<name> or --port=<1..65535>");
    }
    std::vector<std::pair<std::string, std::string>> out;
    if (service_name) out.emplace_back("EXCUBITOR_SERVICE_NAME", *service_name);
    if (port) out.emplace_back("EXCUBITOR_PORT", *port);
    out.emplace_back("EXCUBITOR_SERVICE_MODE", "1");
    out.emplace_back("EXCUBITOR_SAFE_MODE", "0");
    return out;
}

} // namespace excubitor::supervisor
