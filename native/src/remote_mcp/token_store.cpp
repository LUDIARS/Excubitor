// Domain: mcp-server
#include "remote_mcp/token_store.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>

#include <algorithm>
#include <filesystem>
#include <utility>

namespace excubitor::remote_mcp {
namespace {

constexpr const char* kAccessPrefix = "exrm_at_";
constexpr const char* kRefreshPrefix = "exrm_rt_";
constexpr const char* kCodePrefix = "exrm_ac_";
constexpr long long kCodeTtlMs = 60'000;

constexpr const char* kSchema = R"SQL(
CREATE TABLE IF NOT EXISTS auth_codes (
  code_hash TEXT PRIMARY KEY, client_id TEXT NOT NULL, redirect_uri TEXT NOT NULL, code_challenge TEXT NOT NULL, scopes TEXT NOT NULL,
  subject TEXT NOT NULL, resource TEXT NOT NULL, expires_at INTEGER NOT NULL, used_at INTEGER);
CREATE TABLE IF NOT EXISTS tokens (
  token_hash TEXT PRIMARY KEY, kind TEXT NOT NULL CHECK (kind IN ('access', 'refresh')), family_id TEXT NOT NULL, client_id TEXT NOT NULL,
  subject TEXT NOT NULL, scopes TEXT NOT NULL, resource TEXT NOT NULL, expires_at INTEGER NOT NULL, revoked_at INTEGER, used_at INTEGER,
  created_at INTEGER NOT NULL);
CREATE INDEX IF NOT EXISTS tokens_family ON tokens (family_id);
CREATE TABLE IF NOT EXISTS settings (key TEXT PRIMARY KEY, value TEXT NOT NULL);
)SQL";

std::string prepared(const std::string& path) {
    const auto folder = lapilli::fs::from_utf8(path).parent_path();
    if (path != ":memory:" && !folder.empty()) std::filesystem::create_directories(folder);
    return path;
}

/** Everything or nothing: a second process (the command line) may write too. */
class Transaction {
public:
    explicit Transaction(db::Database& db) : db_(db) { db_.exec("BEGIN IMMEDIATE"); }
    ~Transaction() {
        if (done_) return;
        try {
            db_.exec("ROLLBACK");
        } catch (const std::exception&) {
        }
    }
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    void commit() {
        db_.exec("COMMIT");
        done_ = true;
    }

private:
    db::Database& db_;
    bool done_ = false;
};

std::string joined(const std::vector<std::string>& words) {
    std::string out;
    for (const std::string& word : words) out += (out.empty() ? "" : " ") + word;
    return out;
}

std::vector<std::string> words_of(const std::string& text) {
    std::vector<std::string> out;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t end = std::min(text.find(' ', at), text.size());
        if (end > at) out.push_back(text.substr(at, end - at));
        at = end + 1;
    }
    return out;
}

std::string text_at(const db::Row& row, std::size_t column) { return db::as_text(row[column]).value_or(""); }
bool is_set(const db::Row& row, std::size_t column) { return db::as_integer(row[column]).has_value(); }

/** Letters, digits and `more`; `least` to `most` of them. */
bool made_of(const std::string& text, std::string_view more, std::size_t least, std::size_t most) {
    if (text.size() < least || text.size() > most) return false;
    return std::all_of(text.begin(), text.end(), [more](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || more.find(c) != std::string_view::npos;
    });
}

} // namespace

TokenStore::TokenStore(const std::string& path, int access_ttl_sec, int refresh_ttl_sec, std::function<long long()> now_ms)
    : db_(prepared(path), true), access_ttl_sec_(access_ttl_sec), refresh_ttl_sec_(refresh_ttl_sec), now_ms_(std::move(now_ms)) {
    db_.exec("PRAGMA journal_mode = WAL");
    db_.exec(kSchema);
}

std::string TokenStore::issue_code(const Grant& grant) {
    const std::string code = random_token(kCodePrefix);
    const std::lock_guard lock(mutex_);
    db_.run("INSERT INTO auth_codes (code_hash, client_id, redirect_uri, code_challenge, scopes, subject, resource, expires_at) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)",
            {lapilli::crypto::sha256_hex(code), grant.client_id, grant.redirect_uri, grant.code_challenge, joined(grant.scopes), grant.subject, grant.resource,
             now_ms_() + kCodeTtlMs});
    return code;
}

std::optional<Grant> TokenStore::consume_code(const std::string& code) {
    const std::string hash = lapilli::crypto::sha256_hex(code);
    const std::lock_guard lock(mutex_);
    Transaction transaction(db_);
    const auto rows = db_.all("SELECT client_id, redirect_uri, code_challenge, scopes, subject, resource, expires_at, used_at FROM auth_codes WHERE code_hash = ?1", {hash});
    if (rows.empty() || is_set(rows[0], 7) || db::as_integer(rows[0][6]).value_or(0) < now_ms_()) return std::nullopt;
    db_.run("UPDATE auth_codes SET used_at = ?1 WHERE code_hash = ?2", {now_ms_(), hash});
    transaction.commit();
    const db::Row& row = rows[0];
    return Grant{text_at(row, 0), text_at(row, 1), text_at(row, 2), words_of(text_at(row, 3)), text_at(row, 4), text_at(row, 5)};
}

IssuedTokens TokenStore::issue_tokens(const Grant& grant) {
    const std::lock_guard lock(mutex_);
    Transaction transaction(db_);
    IssuedTokens tokens = issue_in_family(random_token("fam_", 16), grant);
    transaction.commit();
    return tokens;
}

IssuedTokens TokenStore::issue_in_family(const std::string& family, const Grant& grant) {
    IssuedTokens out{random_token(kAccessPrefix), random_token(kRefreshPrefix), access_ttl_sec_, grant.scopes};
    const long long now = now_ms_();
    const auto keep = [&](const std::string& token, const char* kind, int ttl_sec) {
        db_.run("INSERT INTO tokens (token_hash, kind, family_id, client_id, subject, scopes, resource, expires_at, created_at) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)",
                {lapilli::crypto::sha256_hex(token), std::string(kind), family, grant.client_id, grant.subject, joined(grant.scopes), grant.resource,
                 now + ttl_sec * 1000LL, now});
    };
    keep(out.access, "access", access_ttl_sec_);
    keep(out.refresh, "refresh", refresh_ttl_sec_);
    return out;
}

std::variant<IssuedTokens, RefreshRefused> TokenStore::rotate(const std::string& refresh, const std::string& client_id) {
    const std::string hash = lapilli::crypto::sha256_hex(refresh);
    const std::lock_guard lock(mutex_);
    Transaction transaction(db_);
    const auto rows = db_.all("SELECT family_id, client_id, subject, scopes, resource, expires_at, revoked_at, used_at FROM tokens WHERE token_hash = ?1 AND kind = 'refresh'", {hash});
    if (rows.empty()) return RefreshRefused{"unknown"};
    const db::Row& row = rows[0];
    const std::string family = text_at(row, 0);
    if (text_at(row, 1) != client_id) return RefreshRefused{"client_mismatch"};
    if (is_set(row, 6)) return RefreshRefused{"revoked"};
    if (is_set(row, 7)) {
        revoke_family(family);
        transaction.commit();
        return RefreshRefused{"reused"};
    }
    if (db::as_integer(row[5]).value_or(0) < now_ms_()) return RefreshRefused{"expired"};
    db_.run("UPDATE tokens SET used_at = ?1 WHERE token_hash = ?2", {now_ms_(), hash});
    // Only one access token of a family is good at a time.
    db_.run("UPDATE tokens SET revoked_at = ?1 WHERE family_id = ?2 AND kind = 'access' AND revoked_at IS NULL", {now_ms_(), family});
    Grant grant;
    grant.client_id = client_id;
    grant.subject = text_at(row, 2);
    grant.scopes = words_of(text_at(row, 3));
    grant.resource = text_at(row, 4);
    IssuedTokens tokens = issue_in_family(family, grant);
    transaction.commit();
    return tokens;
}

std::optional<AccessToken> TokenStore::verify(const std::string& access) {
    if (!access.starts_with(kAccessPrefix)) return std::nullopt;
    const std::lock_guard lock(mutex_);
    const auto rows = db_.all("SELECT subject, scopes, resource, expires_at, revoked_at FROM tokens WHERE token_hash = ?1 AND kind = 'access'", {lapilli::crypto::sha256_hex(access)});
    if (rows.empty() || is_set(rows[0], 4) || db::as_integer(rows[0][3]).value_or(0) < now_ms_()) return std::nullopt;
    return AccessToken{text_at(rows[0], 0), words_of(text_at(rows[0], 1)), text_at(rows[0], 2)};
}

void TokenStore::revoke(const std::string& token, const std::string& client_id) {
    const std::lock_guard lock(mutex_);
    const auto rows = db_.all("SELECT family_id, client_id FROM tokens WHERE token_hash = ?1", {lapilli::crypto::sha256_hex(token)});
    if (!rows.empty() && text_at(rows[0], 1) == client_id) revoke_family(text_at(rows[0], 0));
}

void TokenStore::revoke_family(const std::string& family) {
    db_.run("UPDATE tokens SET revoked_at = ?1 WHERE family_id = ?2 AND revoked_at IS NULL", {now_ms_(), family});
}

int TokenStore::revoke_all() {
    const std::lock_guard lock(mutex_);
    return db_.run("UPDATE tokens SET revoked_at = ?1 WHERE revoked_at IS NULL", {now_ms_()});
}

void TokenStore::purge_expired() {
    const std::lock_guard lock(mutex_);
    db_.run("DELETE FROM auth_codes WHERE expires_at < ?1", {now_ms_()});
    db_.run("DELETE FROM tokens WHERE expires_at < ?1", {now_ms_()});
}

ActiveTokens TokenStore::count_active() {
    const std::lock_guard lock(mutex_);
    ActiveTokens out;
    for (const db::Row& row : db_.all("SELECT kind, COUNT(*) FROM tokens WHERE revoked_at IS NULL AND expires_at >= ?1 GROUP BY kind", {now_ms_()})) {
        (text_at(row, 0) == "access" ? out.access : out.refresh) = db::as_integer(row[1]).value_or(0);
    }
    return out;
}

bool TokenStore::disabled() {
    const std::lock_guard lock(mutex_);
    const auto rows = db_.all("SELECT value FROM settings WHERE key = 'disabled'");
    return !rows.empty() && text_at(rows[0], 0) == "1";
}

void TokenStore::set_disabled(bool disabled) {
    const std::lock_guard lock(mutex_);
    db_.run("INSERT INTO settings (key, value) VALUES ('disabled', ?1) ON CONFLICT(key) DO UPDATE SET value = excluded.value", {std::string(disabled ? "1" : "0")});
}

std::string random_token(const std::string& prefix, std::size_t bytes) { return prefix + lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(bytes)); }

bool is_code_challenge(const std::string& text) { return made_of(text, "_-", 43, 43); }

bool verify_pkce(const std::string& verifier, const std::string& challenge) {
    if (!made_of(verifier, "._~-", 43, 128) || !is_code_challenge(challenge)) return false;
    return same_secret(lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(verifier)), challenge);
}

bool same_secret(const std::string& a, const std::string& b) {
    return lapilli::crypto::constant_time_equal(lapilli::crypto::sha256_raw(a), lapilli::crypto::sha256_raw(b));
}

} // namespace excubitor::remote_mcp
