// Domain: mcp-server
// The OAuth state of the remote MCP server in SQLite (src/remote-mcp/token-store.ts; the same tables, so either version can go on
// with the other's file): authorization codes, access and refresh tokens, the stop switch. Only hashes are kept. A refresh token
// works once; one that comes back ends its whole family. Thread safe.
#pragma once

#include "db/sqlite.hpp"

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace excubitor::remote_mcp {

struct Grant {
    std::string client_id;
    std::string redirect_uri;
    std::string code_challenge;
    std::vector<std::string> scopes;
    std::string subject;
    std::string resource;
};

struct IssuedTokens {
    std::string access;
    std::string refresh;
    int expires_in_sec = 0;
    std::vector<std::string> scopes;
};

struct AccessToken {
    std::string subject;
    std::vector<std::string> scopes;
    std::string resource;
};

/** Why a refresh token is refused: unknown / expired / revoked / reused / client_mismatch. */
struct RefreshRefused {
    std::string reason;
};

struct ActiveTokens {
    long long access = 0;
    long long refresh = 0;
};

/** Thread-safety: thread-safe (every operation holds mutex_). Reentrancy: now_ms is called with the lock held and must not call back. */
class TokenStore {
public:
    /** Creates the file and its folder when they are missing. */
    TokenStore(const std::string& path, int access_ttl_sec, int refresh_ttl_sec, std::function<long long()> now_ms);

    std::string issue_code(const Grant& grant);
    /** Works once; nullopt for one that is unknown, used or late. */
    std::optional<Grant> consume_code(const std::string& code);
    IssuedTokens issue_tokens(const Grant& grant);
    std::variant<IssuedTokens, RefreshRefused> rotate(const std::string& refresh, const std::string& client_id);
    std::optional<AccessToken> verify(const std::string& access);
    /** RFC 7009: ends the token's family; an unknown one is nothing. */
    void revoke(const std::string& token, const std::string& client_id);
    /** How many were ended. */
    int revoke_all();
    void purge_expired();
    ActiveTokens count_active();
    [[nodiscard]] bool disabled();
    void set_disabled(bool disabled);

private:
    IssuedTokens issue_in_family(const std::string& family, const Grant& grant);
    void revoke_family(const std::string& family);

    std::mutex mutex_;
    db::Database db_;
    int access_ttl_sec_;
    int refresh_ttl_sec_;
    std::function<long long()> now_ms_;
};

/** `prefix` and `bytes` random bytes as base64url. */
std::string random_token(const std::string& prefix, std::size_t bytes = 32);

/** RFC 7636 S256. */
bool is_code_challenge(const std::string& text);
bool verify_pkce(const std::string& verifier, const std::string& challenge);

/** Compares without telling how much is the same. */
bool same_secret(const std::string& a, const std::string& b);

} // namespace excubitor::remote_mcp
