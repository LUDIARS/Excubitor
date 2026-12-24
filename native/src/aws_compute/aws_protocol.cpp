// Domain: compute
#include "aws_compute/aws_protocol.hpp"

#include "common/json_fields.hpp"
#include "process/process_log.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <array>

namespace excubitor::aws_compute {
namespace {

using lapilli::crypto::hmac_sha256;
using lapilli::crypto::sha256_hex;

/** headers.get(name) with runs of spaces and tabs made one space. */
std::string header_text(const std::string& value) {
    std::string out;
    for (const char c : value) {
        if (c != ' ' && c != '\t') out += c;
        else if (out.empty() || out.back() != ' ') out += ' ';
    }
    const std::size_t first = out.find_first_not_of(' ');
    return first == std::string::npos ? std::string() : out.substr(first, out.find_last_not_of(' ') - first + 1);
}

} // namespace

lapilli::http::Headers sign_aws_post(const std::string& host, const std::string& service, const std::string& region, const std::string& body,
                                     const lapilli::http::Headers& headers, const AwsCredentials& credentials, long long now_ms) {
    std::string timestamp;
    const std::string iso = process::iso_time(now_ms);
    for (const char c : iso.substr(0, iso.find('.'))) {
        if (c != '-' && c != ':') timestamp += c;
    }
    timestamp += 'Z';
    const std::string date = timestamp.substr(0, 8);
    lapilli::http::Headers sent = headers;
    for (auto& header : sent) header.first = lapilli::text::ascii_lower(header.first);
    sent.emplace_back("x-amz-date", timestamp);
    if (!credentials.session_token.empty()) sent.emplace_back("x-amz-security-token", credentials.session_token);

    lapilli::http::Headers in_order = sent;
    in_order.emplace_back("host", host);
    std::sort(in_order.begin(), in_order.end());
    std::string canonical;
    std::string names;
    for (const auto& [name, value] : in_order) {
        canonical += name + ":" + header_text(value) + "\n";
        names += (names.empty() ? "" : ";") + name;
    }
    const std::string request = "POST\n/\n\n" + canonical + "\n" + names + "\n" + sha256_hex(body);
    const std::string scope = date + "/" + region + "/" + service + "/aws4_request";
    const std::string to_sign = "AWS4-HMAC-SHA256\n" + timestamp + "\n" + scope + "\n" + sha256_hex(request);
    const std::string key = hmac_sha256(hmac_sha256(hmac_sha256(hmac_sha256("AWS4" + credentials.secret_access_key, date), region), service), "aws4_request");
    sent.emplace_back("authorization", "AWS4-HMAC-SHA256 Credential=" + credentials.access_key_id + "/" + scope + ", SignedHeaders=" + names +
                                           ", Signature=" + lapilli::crypto::hmac_sha256_hex(key, to_sign));
    return sent;
}

bool is_definite_launch_rejection(const std::exception& error) {
    if (dynamic_cast<const AwsLaunchRejected*>(&error) != nullptr) return true;
    const auto* answered = dynamic_cast<const AwsResponseError*>(&error);
    if (answered == nullptr || answered->status < 400 || answered->status >= 500) return false;
    static constexpr std::array<const char*, 18> kCodes = {
        "AccessDenied", "AccessDeniedException", "AuthFailure", "UnauthorizedOperation", "UnrecognizedClientException", "ExpiredToken", "ExpiredTokenException",
        "InvalidClientTokenId", "InvalidParameter", "InvalidParameterValue", "InvalidParameterException", "InvalidAMIID.NotFound", "InsufficientInstanceCapacity",
        "ClusterNotFoundException", "Unsupported", "UnsupportedOperationException", "ValidationException", "SignatureDoesNotMatch"};
    return std::find(kCodes.begin(), kCodes.end(), answered->code) != kCodes.end();
}

lapilli::http::ClientResponse AwsProtocol::send(const std::string& service, std::string body, const lapilli::http::Headers& headers) const {
    const std::string host = service + "." + region_ + ".amazonaws.com";
    lapilli::http::ClientRequest request;
    request.method = "POST";
    request.url = "https://" + host + "/";
    request.headers = sign_aws_post(host, service, region_, body, headers, credentials_, now_ms_());
    request.body = std::move(body);
    request.redirect = lapilli::http::RedirectMode::error;
    request.timeout = std::chrono::seconds(8);
    request.connect_timeout = request.timeout;
    request.max_body = 2u << 20;
    request.user_agent = "excubitor-aws-compute";
    auto response = transport_(request);
    if (!lapilli::text::is_valid_utf8(response.body)) throw std::runtime_error("invalid_aws_response_text");
    return response;
}

XmlElement AwsProtocol::query(const std::string& service, const std::string& action, const lapilli::url::QueryList& parameters) const {
    lapilli::url::QueryList form{{"Action", action}, {"Version", service == "sts" ? "2011-06-15" : "2016-11-15"}};
    form.insert(form.end(), parameters.begin(), parameters.end());
    const auto response = send(service, lapilli::url::serialize_query(form), {{"content-type", "application/x-www-form-urlencoded; charset=utf-8"}});
    XmlElement xml = parse_aws_xml(response.body);
    if (!response.ok()) {
        const XmlElement* detail = child(child(&xml, "Errors"), "Error");
        throw AwsResponseError(response.status, value(detail ? detail : child(&xml, "Error"), "Code").value_or(""));
    }
    if (xml.name != action + "Response") throw std::runtime_error("unexpected_aws_xml_response");
    return xml;
}

Json AwsProtocol::ecs(const std::string& action, const Json& payload) const {
    const auto response = send("ecs", lapilli::json::stringify(payload),
                               {{"content-type", "application/x-amz-json-1.1"}, {"x-amz-target", "AmazonEC2ContainerServiceV20141113." + action}});
    Json data = lapilli::json::parse(response.body);
    if (!response.ok()) {
        const std::string type = fields::text_or_empty(data, "__type");
        throw AwsResponseError(response.status, type.substr(type.rfind('#') + 1));
    }
    return data;
}

} // namespace excubitor::aws_compute
