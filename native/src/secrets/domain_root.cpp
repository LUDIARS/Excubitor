// Domain: secrets
#include "secrets/domain_root.hpp"

#include "secrets/config_store.hpp"

#include <lapilli/text.hpp>

#include <regex>
#include <stdexcept>

namespace excubitor::secrets {

namespace {

constexpr const char* kHostnameSuffixMessage = "domain root must be a hostname suffix such as example.com";

bool has_whitespace(const std::string& text) {
    for (char c : text) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f') return true;
    }
    return false;
}

} // namespace

std::string normalize_domain_root(const std::string& input) {
    std::string trimmed = lapilli::text::ascii_lower(lapilli::text::js_trim(input));
    while (!trimmed.empty() && trimmed.back() == '/') trimmed.pop_back();
    if (trimmed.empty()) throw std::invalid_argument("domain root is required");
    if (trimmed.find("://") != std::string::npos || trimmed.find('/') != std::string::npos
        || trimmed.find(',') != std::string::npos || has_whitespace(trimmed)) {
        throw std::invalid_argument(kHostnameSuffixMessage);
    }
    if (trimmed == "localhost") return trimmed;
    const std::string dotted = trimmed.front() == '.' ? trimmed : "." + trimmed;
    static const std::regex kPattern(
        R"(^\.(?:[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?\.)+[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?$)");
    if (!std::regex_match(dotted, kPattern)) throw std::invalid_argument(kHostnameSuffixMessage);
    return dotted;
}

std::string domain_root(const env::Reader& env, ConfigStore& config) {
    if (auto value = env.get("EXCUBITOR_DOMAIN_ROOT")) {
        const std::string trimmed = lapilli::text::js_trim(*value);
        if (!trimmed.empty()) return normalize_domain_root(trimmed);
    }
    return config.domain_root_override().value_or("");
}

} // namespace excubitor::secrets
