// Domain: compute
// @spec AWS 計算ジョブ
#include "aws_compute/credentials.hpp"

#include "common/json_fields.hpp"
#include "log/log_query.hpp"

#include <algorithm>
#include <regex>
#include <tuple>

namespace excubitor::aws_compute {
namespace {

constexpr const char* kUnavailable = "credentials_unavailable";

/** A length that std::regex need not count: a long repeat with bounds is slow to build. */
bool whole(const std::string& text, std::size_t min, std::size_t max, const std::regex& letters) {
    return text.size() >= min && text.size() <= max && std::regex_match(text, letters);
}

} // namespace

bool CredentialSource::Config::operator==(const Config& other) const {
    const auto all = [](const Config& c) { return std::tie(c.base.access_key_id, c.base.secret_access_key, c.base.session_token, c.role, c.external_id); };
    return all(*this) == all(other);
}

CredentialSource::Config CredentialSource::read() const {
    static const std::vector<std::string> kNames{"EX_AWS_COMPUTE_ACCESS_KEY_ID", "EX_AWS_COMPUTE_SECRET_ACCESS_KEY", "EX_AWS_COMPUTE_ROLE_ARN",
                                                 "EX_AWS_COMPUTE_SESSION_TOKEN", "EX_AWS_COMPUTE_EXTERNAL_ID"};
    const Json stored = values_(kNames);
    const auto value = [&stored](std::size_t index) { return fields::text(stored, kNames[index].c_str()); };
    static const std::regex kAccess("[A-Z0-9]+");
    static const std::regex kSecret("[A-Za-z0-9/+=]+");
    static const std::regex kRole("arn:aws:iam::[0-9]{12}:role/[A-Za-z0-9_+=,.@/-]+");
    static const std::regex kExternal("[A-Za-z0-9_+=,.@:/-]+");
    const auto access = value(0);
    const auto secret = value(1);
    const auto role = value(2);
    const auto token = value(3);
    const auto external = value(4);
    const bool printable = !token || (!token->empty() && token->size() <= 8192 && std::all_of(token->begin(), token->end(), [](char c) { return c >= 0x21 && c <= 0x7e; }));
    if (!access || !whole(*access, 16, 128, kAccess) || !secret || !whole(*secret, 16, 128, kSecret) || (access->rfind("ASIA", 0) == 0 && !token) || !printable ||
        (role && !whole(*role, 1, 31 + 512, kRole)) || (external && (!role || !whole(*external, 2, 1224, kExternal)))) {
        throw std::runtime_error(kUnavailable);
    }
    return {{*access, *secret, token.value_or("")}, role.value_or(""), external.value_or("")};
}

bool CredentialSource::configured() const {
    try {
        (void)read();
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

AwsCredentials CredentialSource::assume_role(const std::string& region, const Config& config) {
    const auto cached = sessions_.find(region);
    if (cached != sessions_.end() && cached->second.expires > now_ms_() + 60'000) return cached->second.credentials;
    const AwsProtocol sts(region, config.base, transport_, now_ms_);
    lapilli::url::QueryList parameters{{"RoleArn", config.role}, {"RoleSessionName", "ExcubitorAwsCompute"}, {"DurationSeconds", "900"}};
    if (!config.external_id.empty()) parameters.emplace_back("ExternalId", config.external_id);
    const XmlElement response = sts.query("sts", "AssumeRole", parameters);
    const XmlElement* given = child(child(&response, "AssumeRoleResult"), "Credentials");
    Session session{{value(given, "AccessKeyId").value_or(""), value(given, "SecretAccessKey").value_or(""), value(given, "SessionToken").value_or("")}, 0};
    const auto expires = log::parse_timestamp(value(given, "Expiration").value_or(""));
    if (session.credentials.access_key_id.empty() || session.credentials.secret_access_key.empty() || session.credentials.session_token.empty() || !expires ||
        *expires <= static_cast<double>(now_ms_())) {
        throw std::runtime_error(kUnavailable);
    }
    session.expires = static_cast<long long>(*expires);
    sessions_[region] = session;
    return session.credentials;
}

AwsProtocol CredentialSource::protocol(const std::string& region) {
    try {
        const Config config = read();
        if (!last_ || !(*last_ == config)) {
            sessions_.clear();
            last_ = config;
        }
        return AwsProtocol(region, config.role.empty() ? config.base : assume_role(region, config), transport_, now_ms_);
    } catch (const std::exception&) {
        // Neither an answer nor the log says what the Vault or AWS said.
        throw std::runtime_error(kUnavailable);
    }
}

} // namespace excubitor::aws_compute
