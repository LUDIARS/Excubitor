// Domain: secrets
#include "secrets/service_agent_token.hpp"

#include <lapilli/crypto.hpp>

#include <stdexcept>

namespace excubitor::secrets {

namespace {

const std::string kPrefix = "exsa1.";
constexpr const char* kSubkeyLabel = "excubitor/secret-agent/service-token/v1";

bool is_code_char(char c, bool first) {
    const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    return alnum || (!first && (c == '_' || c == '-'));
}

} // namespace

bool is_service_code(const std::string& code) {
    if (code.empty() || code.size() > 128) return false;
    for (std::size_t i = 0; i < code.size(); ++i) {
        if (!is_code_char(code[i], i == 0)) return false;
    }
    return true;
}

std::string service_agent_token(const std::string& code, const std::string& master_secret) {
    if (!is_service_code(code)) throw std::invalid_argument("invalid service code for a secret-agent token");
    std::string subkey = lapilli::crypto::hmac_sha256(master_secret, kSubkeyLabel);
    const std::string mac = lapilli::crypto::hmac_sha256(subkey, code);
    lapilli::crypto::cleanse(subkey);
    return kPrefix + code + "." + lapilli::crypto::base64url_encode(mac);
}

bool looks_like_service_agent_token(const std::string& token) { return token.starts_with(kPrefix); }

std::optional<std::string> verify_service_agent_token(const std::string& token, const std::string& master_secret) {
    if (!looks_like_service_agent_token(token)) return std::nullopt;
    const std::string rest = token.substr(kPrefix.size());
    const std::string code = rest.substr(0, rest.find('.'));
    if (code.size() == rest.size() || !is_service_code(code)) return std::nullopt;
    return lapilli::crypto::constant_time_equal(token, service_agent_token(code, master_secret)) ? std::optional(code) : std::nullopt;
}

} // namespace excubitor::secrets
