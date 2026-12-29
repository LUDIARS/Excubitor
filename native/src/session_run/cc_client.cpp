// Domain: session-run
#include "session_run/cc_client.hpp"

#include <lapilli/http/client.hpp>

#include <chrono>

namespace excubitor::session_run {

namespace http = lapilli::http;

namespace {

/** The product is not watched meanwhile, so it is short. The worker Cc waits up to 10 s for the ledger. */
constexpr std::chrono::seconds kConnect{5};
constexpr std::chrono::seconds kCcAnswer{15};
constexpr std::chrono::seconds kHealthAnswer{5};
constexpr std::size_t kMaxAnswer = 256u << 10;

bool never_arrived(http::FetchErrorKind kind) {
    switch (kind) {
        case http::FetchErrorKind::invalid_url:
        case http::FetchErrorKind::unsupported_scheme:
        case http::FetchErrorKind::credentials:
        case http::FetchErrorKind::blocked_address:
        case http::FetchErrorKind::dns:
        case http::FetchErrorKind::connect:
        case http::FetchErrorKind::tls:
            return true;
        default:
            return false;
    }
}

} // namespace

CcAnswer post_to_cc(const std::string& cc_url, const std::string& path, const std::string& bearer, const std::string& body) {
    http::ClientRequest request;
    request.method = "POST";
    request.url = cc_url + path;
    request.headers = {{"content-type", "application/json"}};
    if (!bearer.empty()) request.headers.emplace_back("authorization", "Bearer " + bearer);
    request.body = body;
    // The key goes to Cc and nowhere it might point to.
    request.redirect = http::RedirectMode::error;
    request.connect_timeout = kConnect;
    request.timeout = kCcAnswer;
    request.max_body = kMaxAnswer;
    request.user_agent = "excubitor-session-runner";
    http::FetchFailure failure;
    if (auto response = http::try_fetch(request, &failure)) return {response->status, std::move(response->body), true};
    return {0, {}, !never_arrived(failure.kind)};
}

HealthSeen see_health(const std::string& url) {
    http::ClientRequest request;
    request.url = url;
    request.redirect = http::RedirectMode::error;
    request.connect_timeout = kHealthAnswer;
    request.timeout = kHealthAnswer;
    request.max_body = kMaxAnswer;
    request.user_agent = "excubitor-session-runner";
    const auto response = http::try_fetch(request);
    if (!response) return {};
    return {response->status, response->ok() && says_ok(response->body)};
}

} // namespace excubitor::session_run
