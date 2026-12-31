// Domain: session-run
#include "session_run/cc_client.hpp"

#include "local_control/connection.hpp"
#include "local_control/transport.hpp"

#include <lapilli/json.hpp>
#include <lapilli/http/client.hpp>

#include <algorithm>
#include <chrono>

namespace excubitor::session_run {

namespace http = lapilli::http;

namespace {

/** The product is not watched meanwhile, so it is short. */
constexpr std::chrono::seconds kConnect{5};
constexpr std::chrono::seconds kCcAnswer{15};
/** The worker Cc keeps a result first and then waits for the ledger; the product has ended by then. */
constexpr std::chrono::seconds kResultAnswer{45};
constexpr std::chrono::seconds kHealthAnswer{5};
constexpr const char* kWorkerContract = "cc-worker-door/1";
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

CcAnswer post_to_worker(const std::string& endpoint, const std::string& path, const std::string& bearer, const std::string& body) {
    using lapilli::Json;
    const Json ask{{"contract", kWorkerContract}, {"call", path.substr(path.rfind('/') + 1)}, {"proof", bearer}, {"body", body}};
    const auto until = std::chrono::steady_clock::now() + (path.ends_with("/finish") ? kResultAnswer : kCcAnswer);
    const auto left = [&until] { return std::max(std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()), std::chrono::milliseconds(1)); };
    bool arrived = false;
    try {
        const auto connection = local_control::connect_endpoint(endpoint, kConnect);
        connection->write_all(lapilli::json::stringify(ask), left());
        arrived = true;  // all but the end of the line: the worker does not act on a line that never ends
        connection->write_all("\n", left());
        std::string line;
        while (line.find('\n') == std::string::npos && line.size() <= kMaxAnswer) {
            const auto part = connection->read_some(left());
            if (!part) break;
            line += *part;
        }
        const auto answer = lapilli::json::try_parse(line);
        if (!answer || !answer->is_object()) return {0, {}, true};
        const auto status = answer->find("status");
        const auto text = answer->find("body");
        if (status == answer->end() || !status->is_number_integer() || text == answer->end() || !text->is_string()) return {0, {}, true};
        return {status->get<int>(), text->get<std::string>(), true};
    } catch (const local_control::IdleTimeout&) {
        return {0, {}, arrived};
    } catch (const local_control::TransportError&) {
        return {0, {}, arrived};
    }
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
