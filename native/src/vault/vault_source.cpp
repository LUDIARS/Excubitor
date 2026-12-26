// Domain: secrets
#include "vault/vault_source.hpp"

#include "common/js_object.hpp"
#include "common/json_fields.hpp"
#include "process/process_log.hpp"
#include "vault/vault_inject.hpp"

#include <stdexcept>

namespace excubitor::vault {
namespace {

struct Answer {
    Json env;
    std::vector<std::string> missing;
    Json visibility;
};

/** VaultEnvResponseSchema */
std::optional<Answer> parse_answer(const Json& data) {
    if (!data.is_object() || !data.contains("env") || !data["env"].is_object()) return std::nullopt;
    Answer out{data["env"], {}, Json::object()};
    for (const Json& value : out.env) {
        if (!value.is_string()) return std::nullopt;
    }
    if (const auto missing = data.find("missing"); missing != data.end()) {
        if (!missing->is_array()) return std::nullopt;
        for (const Json& name : *missing) {
            if (!name.is_string()) return std::nullopt;
            out.missing.push_back(name.get<std::string>());
        }
    }
    if (const auto visibility = data.find("visibility"); visibility != data.end()) {
        if (!visibility->is_object()) return std::nullopt;
        for (const Json& value : *visibility) {
            if (value != "secret" && value != "shared") return std::nullopt;
        }
        out.visibility = *visibility;
    }
    js::order_keys(out.env);
    return out;
}

std::string joined(const std::vector<std::string>& names) {
    std::string out;
    for (const auto& name : names) out += (out.empty() ? "" : ", ") + name;
    return out;
}

/** What became of the head office's refusal or silence, said to the log and on Discord. */
void tell(const VaultSourceDeps& deps, const char* kind, const std::string& message, Json fields, const std::string& code,
          const std::string& suffix = {}) {
    fields["kind"] = kind;
    deps.log("excubitor.vault.fallback", 40, message, fields);
    deps.notify("[Excubitor Vault] " + code + ": " + message + suffix);
}

} // namespace

std::string classify_fetch_failure(const std::optional<int>& status, const std::optional<std::string>& error) {
    // An administrator who took the peer out of the policy decided so: no outage.
    if (!status) return error == "peer_auth_not_configured" ? "revoked" : "transient";
    if (*status == 404) return "unbound";
    if (*status == 401 || *status == 403) return "revoked";
    return *status >= 500 || *status == 408 || *status == 429 ? "transient" : "rejected";
}

SourcedEnv fetch_from_source(const VaultSourceDeps& deps, SharedVault& vault, const std::string& code, bool cache_allowed, const std::string& peer_id) {
    const auto site = vault.with([&code](Vault& own) { return own.override_env_for(code); });
    if (site && !site->missing.empty()) {
        throw MissingValuesError("service " + code + " has site overrides whose Vault values are not set: " + joined(site->missing));
    }
    const auto overlaid = [&site](Json env) {
        if (site) {
            for (const auto& [name, value] : site->env.items()) env[name] = value;
        }
        js::order_keys(env);
        return env;
    };
    const auto peer = deps.peers->get(peer_id);
    if (!peer || !peer->enabled) throw SourceError(SourceError::kPeerUnavailable, "vault_source_not_authorized");

    const auto result = deps.fetch(*peer, code);
    const auto answer = result.ok ? parse_answer(result.data) : std::nullopt;
    if (answer) {
        std::vector<std::string> missing;
        for (const auto& name : answer->missing) {
            if (!site || !site->env.contains(name)) missing.push_back(name);
        }
        if (!missing.empty()) throw MissingValuesError("service " + code + " uses Vault values that are not set: " + joined(missing));
        vault.with([&](Vault& own) {
            if (cache_allowed) own.cache_env(code, answer->env, answer->visibility, deps.now_ms());
            else own.drop_cached_env(code);
        });
        return {overlaid(answer->env), false};
    }

    const std::string outcome = result.ok ? "rejected" : classify_fetch_failure(result.status, result.error);
    if (outcome == "unbound") return {overlaid(Json::object()), false};
    Json fields{{"code", code}, {"peer", peer->name}, {"status", excubitor::fields::or_null(result.status)}, {"error", excubitor::fields::or_null(result.error)}};
    const auto drop = [&] { vault.with([&code](Vault& own) { own.drop_cached_env(code); }); };
    if (outcome == "revoked") {
        drop();
        tell(deps, "cache-discarded", "本社 Vault が拒否 (失効) を返したため、控えを破棄し起動を止めました", fields, code);
        throw SourceError(SourceError::kRevoked, "vault_authorization_revoked", true);
    }
    if (outcome == "transient" && !cache_allowed) {
        drop();
        tell(deps, "fallback-disabled", "本社 Vault に届かず、このサービスは控えでの起動が禁止されているため起動を止めました", fields, code);
        throw SourceError(SourceError::kUnavailable, "vault_cache_fallback_disabled", true);
    }
    std::optional<CachedEnv> cached;
    if (outcome == "transient") {
        try {
            cached = vault.with([&code](Vault& own) { return own.cached_env(code); });
        } catch (const std::exception& error) {
            // One value that does not open: none of them is used.
            deps.log("excubitor.vault.inject", 40, "vault cache unreadable", Json{{"code", code}, {"err", error.what()}});
        }
    }
    if (!cached) {
        fields["outcome"] = outcome;
        deps.log("excubitor.vault.inject", 40, "vault authorization unavailable", fields);
        throw SourceError(outcome == "transient" ? SourceError::kUnavailable : SourceError::kRejected, "vault_authorization_unavailable");
    }
    fields["fetchedAt"] = cached->fetched_at;
    tell(deps, "cache-used", "本社 Vault に一時的に届かないため、最後に正常取得した控えで起動します", fields, code,
         " (控えの取得 " + process::iso_time(cached->fetched_at) + ")");
    return {overlaid(std::move(cached->env)), true};
}

} // namespace excubitor::vault
