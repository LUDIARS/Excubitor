// Domain: mcp-server
// What the remote MCP server remembers between two requests, in memory only: how often each kind was asked for, the confirmations
// of a stop or restart, the consent pages waiting for their answer (rate-limit.ts, confirm-tokens.ts, consent-requests.ts). Thread safe.
#pragma once

#include "remote_mcp/config.hpp"

#include <functional>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::remote_mcp {

using Clock = std::function<long long()>;

/** Requests a minute for each kind (read / control / spawn / oauth). */
class RateLimiter {
public:
    RateLimiter(const RateLimits& limits, Clock now_ms);
    /** Counts one; false when the minute is used up. */
    bool take(const std::string& kind);

private:
    struct Window {
        long long started = 0;
        int count = 0;
    };
    std::mutex mutex_;
    std::map<std::string, int> limits_;
    std::map<std::string, Window> windows_;
    Clock now_ms_;
};

/** Values handed out under a random name, good once and for a time; the oldest go when there are too many. */
template <class T>
class OnceStore {
public:
    OnceStore(std::string prefix, std::size_t bytes, long long ttl_ms, std::size_t most, Clock now_ms)
        : prefix_(std::move(prefix)), bytes_(bytes), ttl_ms_(ttl_ms), most_(most), now_ms_(std::move(now_ms)) {}

    std::string put(T value);
    std::optional<T> take(const std::string& name);

private:
    struct Entry {
        std::string name;
        T value;
        long long until;
    };
    std::mutex mutex_;
    std::list<Entry> entries_;
    std::string prefix_;
    std::size_t bytes_;
    long long ttl_ms_;
    std::size_t most_;
    Clock now_ms_;
};

/** What a confirmation is good for. */
struct Confirmed {
    std::string subject;
    std::string code;
    std::string action;
    bool operator==(const Confirmed&) const = default;
};
/** 60 s: keeps one thing from being done in place of another and nothing from being done at the first call; no proof that a person is there. */
inline constexpr long long kConfirmTtlMs = 60'000;
using ConfirmTokens = OnceStore<Confirmed>;

struct AuthorizeRequest {
    std::string client_id;
    std::string redirect_uri;
    std::optional<std::string> state;
    std::string code_challenge;
    std::vector<std::string> scopes;
    std::string resource;
};
/** A consent page and who it was shown to. */
struct Consent {
    std::string email;
    AuthorizeRequest request;
    /** With Cernere: the value of the browser's cookie, which the answer must carry. Empty with Access, which signs every request. */
    std::string browser;
};
using ConsentRequests = OnceStore<Consent>;

/** A browser sent to log in at Cernere, under the state it carries there and back. */
struct LoginAttempt {
    AuthorizeRequest request;
    std::string nonce;
    std::string verifier;
    /** The value of the cookie set on that browser: the way back must come from it. */
    std::string browser;
};
using LoginAttempts = OnceStore<LoginAttempt>;

extern template class OnceStore<Confirmed>;
extern template class OnceStore<Consent>;
extern template class OnceStore<LoginAttempt>;

} // namespace excubitor::remote_mcp
