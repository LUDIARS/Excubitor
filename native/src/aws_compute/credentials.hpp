// Domain: compute
// @spec AWS 計算ジョブ
// The AWS key (src/aws-compute/credentials.ts): only from the Vault's EX_AWS_COMPUTE_* values, never from the environment or
// a profile. With EX_AWS_COMPUTE_ROLE_ARN every request is signed with a 15-minute session of that role. What went wrong is
// never told: only that there are no credentials.
#pragma once

#include "aws_compute/aws_protocol.hpp"

#include <map>
#include <vector>

namespace excubitor::aws_compute {

class CredentialSource {
public:
    /** Vault#valuesOf: the stored ones of these names. May throw. */
    using Values = std::function<Json(const std::vector<std::string>& names)>;

    CredentialSource(Values values, AwsTransport transport, std::function<long long()> now_ms)
        : values_(std::move(values)), transport_(std::move(transport)), now_ms_(std::move(now_ms)) {}

    /** Whether the Vault holds a usable key. AWS is not asked. Any thread. */
    [[nodiscard]] bool configured() const;
    /** Signs for one region. Throws std::runtime_error("credentials_unavailable"). One thread. */
    [[nodiscard]] AwsProtocol protocol(const std::string& region);

private:
    struct Config {
        AwsCredentials base;
        std::string role;
        std::string external_id;
        bool operator==(const Config& other) const;
    };
    struct Session {
        AwsCredentials credentials;
        long long expires = 0;
    };
    [[nodiscard]] Config read() const;
    AwsCredentials assume_role(const std::string& region, const Config& config);

    Values values_;
    AwsTransport transport_;
    std::function<long long()> now_ms_;
    std::optional<Config> last_;
    std::map<std::string, Session> sessions_;
};

} // namespace excubitor::aws_compute
