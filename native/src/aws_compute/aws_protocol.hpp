// Domain: compute
// Requests to AWS (src/aws-compute/sigv4.ts, aws-protocol.ts): a signed POST to https://<service>.<region>.amazonaws.com/,
// at most 8 seconds and 2 MiB of answer, no redirect. EC2 and STS speak XML, ECS JSON. No SDK.
#pragma once

#include "aws_compute/aws_xml.hpp"

#include <lapilli/http/client.hpp>
#include <lapilli/json.hpp>
#include <lapilli/url.hpp>

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>

namespace excubitor::aws_compute {

using lapilli::Json;

struct AwsCredentials {
    std::string access_key_id;
    std::string secret_access_key;
    std::string session_token;
};

/** signAwsPost: `headers` and what the signature adds (without host, which the client writes itself). */
lapilli::http::Headers sign_aws_post(const std::string& host, const std::string& service, const std::string& region, const std::string& body,
                                     const lapilli::http::Headers& headers, const AwsCredentials& credentials, long long now_ms);

/** AWS answered with an error. */
class AwsResponseError : public std::runtime_error {
public:
    AwsResponseError(int http_status, std::string error_code) : std::runtime_error("aws_response_error"), status(http_status), code(std::move(error_code)) {}
    const int status;
    const std::string code;
};

/** ECS took the request and says that it starts nothing. */
class AwsLaunchRejected : public std::runtime_error {
public:
    AwsLaunchRejected() : std::runtime_error("aws_launch_rejected") {}
};

/** True when it is certain that nothing was started. */
bool is_definite_launch_rejection(const std::exception& error);

using AwsTransport = std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)>;

class AwsProtocol {
public:
    AwsProtocol(std::string region, AwsCredentials credentials, AwsTransport transport, std::function<long long()> now_ms)
        : region_(std::move(region)), credentials_(std::move(credentials)), transport_(std::move(transport)), now_ms_(std::move(now_ms)) {}

    /** service: "ec2" or "sts". Throws. */
    [[nodiscard]] XmlElement query(const std::string& service, const std::string& action, const lapilli::url::QueryList& parameters) const;
    [[nodiscard]] Json ecs(const std::string& action, const Json& payload) const;

private:
    [[nodiscard]] lapilli::http::ClientResponse send(const std::string& service, std::string body, const lapilli::http::Headers& headers) const;

    std::string region_;
    AwsCredentials credentials_;
    AwsTransport transport_;
    std::function<long long()> now_ms_;
};

} // namespace excubitor::aws_compute
