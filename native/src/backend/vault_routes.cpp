// Domain: http-api
#include "backend/vault_routes.hpp"

#include "backend/chain_routes.hpp"
#include "chain/service_node.hpp"
#include "common/body_reader.hpp"
#include "common/json_fields.hpp"
#include "secrets/service_agent_token.hpp"
#include "vault/vault_inject.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <memory>
#include <mutex>
#include <optional>
#include <set>

namespace excubitor::backend {
namespace {

using lapilli::Json;
using vault::Vault;
using vault::VaultError;

constexpr const char* kLogger = "excubitor.vault.router";
constexpr const char* kAgentLogger = "excubitor.secrets.agent";

LocalResponse invalid_body() { return json_response(Json{{"error", "invalid_body"}}, 400); }
LocalResponse not_found() { return json_response(Json{{"error", "not_found"}}, 404); }
LocalResponse done() { return json_response(Json{{"ok", true}}); }

LocalResponse refused(const VaultError& error) {
    const bool conflict = error.code == "secret_entry_exists" || error.code == "shared_entry_exists";
    return json_response(Json{{"error", error.code}, {"message", error.what()}}, conflict ? 409 : 400);
}

/** Runs `work` on the shared Vault, or on that of ?project=. */
template <typename Work>
LocalResponse on_vault(vault::SharedVault& shared, const ApiRequest& request, Work&& work) {
    try {
        return shared.with([&](Vault& vault) {
            const auto project = request.query_value("project");
            if (!project) return work(vault);
            Vault own = vault.project_vault(*project);
            return work(own);
        });
    } catch (const VaultError& error) {
        return refused(error);
    }
}

/** {"value": text} */
std::optional<std::string> value_of(const ApiRequest& request) {
    fields::BodyReader body(request.json_or_null());
    const auto value = body.text("value");
    body.strict({"value"});
    return body.ok() ? value : std::nullopt;
}

/** {"names": [...]}, at most 256 */
std::optional<std::vector<std::string>> names_of(const ApiRequest& request) {
    constexpr std::size_t kMaxNames = 256;
    fields::BodyReader body(request.json_or_null());
    auto names = body.texts("names");
    return body.ok() && names->size() <= kMaxNames ? std::move(names) : std::nullopt;
}

LocalResponse put_project(vault::SharedVault& shared, const ApiRequest& request) {
    fields::BodyReader body(request.json_or_null());
    const auto name = body.text("name", {.trim = true, .min = 1, .max = 128});
    const std::string id = request.param("id");
    if (!body.ok() || lapilli::text::js_length(id) > 128 || lapilli::text::js_trim(id).empty()) return invalid_body();
    shared.with([&](Vault& vault) { vault.register_project(id, *name); });
    return done();
}

LocalResponse put_visibility(const VaultRoutesDeps& deps, const ApiRequest& request) {
    if (!allows_visibility_change(request.http, deps.allowlist)) return json_response(Json{{"error", "local_origin_required"}}, 403);
    fields::BodyReader body(request.json_or_null());
    const auto to = body.choice("visibility", {"secret", "shared"});
    body.strict({"visibility"});
    if (!body.ok()) return invalid_body();
    const std::string name = request.param("name");
    return on_vault(*deps.vault, request, [&](Vault& vault) {
        const auto from = vault.set_visibility(name, *to, deps.now_ms());
        if (!from) return not_found();
        if (*from != *to) {
            Json line{{"entry_name", name}};
            if (const auto project = request.query_value("project")) line["project"] = *project;
            line.update(Json{{"from", *from}, {"to", *to}, {"actor", "excubitor_web_ui"}});
            deps.log(kLogger, 30, "vault visibility changed", line);
        }
        return done();
    });
}

LocalResponse put_source(const VaultRoutesDeps& deps, const ApiRequest& request) {
    fields::BodyReader body(request.json_or_null());
    const auto peer = body.nullable_text("peer_id", {.min = 1});
    if (!body.ok() || !peer.present) return invalid_body();
    if (peer.value && !deps.peer_exists(*peer.value)) return json_response(Json{{"error", "unknown_peer"}}, 400);
    deps.vault->with([&](Vault& vault) { vault.set_source_peer(peer.value); });
    return done();
}

void add_shared_entry_routes(ApiRouter& router, const VaultRoutesDeps& deps) {
    router.add("GET", "/api/v1/vault/shared", [deps](const ApiRequest& request) {
        return on_vault(*deps.vault, request, [](Vault& vault) { return json_response(Json{{"entries", vault.shared_entries()}}); });
    });
    router.add("GET", "/api/v1/vault/shared/:name", [deps](const ApiRequest& request) {
        return on_vault(*deps.vault, request, [&request](Vault& vault) {
            const Json found = vault.shared_entries(request.param("name"));
            return found.empty() ? not_found() : json_response(found[0]);
        });
    });
    router.add("PUT", "/api/v1/vault/shared/:name", [deps](const ApiRequest& request) {
        const auto value = value_of(request);
        if (!value) return invalid_body();
        return on_vault(*deps.vault, request, [&](Vault& vault) {
            vault.set_entry(request.param("name"), *value, "shared", deps.now_ms());
            return done();
        });
    });
    router.add("DELETE", "/api/v1/vault/shared/:name", [deps](const ApiRequest& request) {
        return on_vault(*deps.vault, request, [&request](Vault& vault) { return vault.delete_shared_entry(request.param("name")) ? done() : not_found(); });
    });
}

void add_secret_entry_routes(ApiRouter& router, const VaultRoutesDeps& deps) {
    router.add("PUT", "/api/v1/vault/entries/:name", [deps](const ApiRequest& request) {
        const auto value = value_of(request);
        if (!value) return invalid_body();
        const std::string name = request.param("name");
        return on_vault(*deps.vault, request, [&](Vault& vault) {
            vault.set_entry(name, *value, "secret", deps.now_ms());
            deps.log(kLogger, 30, "vault entry saved", Json{{"entry_name", name}});
            return done();
        });
    });
    router.add("PUT", "/api/v1/vault/entries/:name/visibility", [deps](const ApiRequest& request) { return put_visibility(deps, request); });
    router.add("DELETE", "/api/v1/vault/entries/:name", [deps](const ApiRequest& request) {
        const std::string name = request.param("name");
        return on_vault(*deps.vault, request, [&](Vault& vault) {
            if (!vault.delete_entry(name)) return not_found();
            deps.log(kLogger, 30, "vault entry deleted", Json{{"entry_name", name}});
            return done();
        });
    });
}

void add_binding_routes(ApiRouter& router, const VaultRoutesDeps& deps) {
    // Not on_vault: which project may bind a service is for the shared Vault to say.
    const auto add = [&](const char* pattern, auto&& change) {
        router.add("PUT", pattern, [deps, change](const ApiRequest& request) {
            const auto names = names_of(request);
            if (!names) return invalid_body();
            try {
                deps.vault->with([&](Vault& vault) { change(vault, request, *names); });
                return done();
            } catch (const VaultError& error) {
                return refused(error);
            }
        });
    };
    add("/api/v1/vault/bindings/:code", [](Vault& vault, const ApiRequest& request, const std::vector<std::string>& names) {
        const std::string code = request.param("code");
        if (const auto project = request.query_value("project")) vault.set_project_bindings(*project, code, names);
        else vault.set_bindings(code, names);
    });
    add("/api/v1/vault/overrides/:code", [log = deps.log](Vault& vault, const ApiRequest& request, const std::vector<std::string>& names) {
        const std::string code = request.param("code");
        vault.set_overrides(code, names);
        log(kLogger, 30, "vault site overrides saved", Json{{"code", code}, {"names", names}});
    });
}

struct Caller {
    /** Unset: the shared token, which may ask for any service. */
    std::optional<std::string> service;
};

/** authenticateSecretAgent */
std::optional<Caller> authenticate(const VaultRoutesDeps& deps, const ApiRequest& request) {
    std::string token = request.http.header("authorization").value_or("");
    if (lapilli::text::ascii_lower(token.substr(0, 7)) == "bearer ") token = token.substr(7);
    token = lapilli::text::js_trim(token);
    if (token.empty()) return std::nullopt;
    if (secrets::looks_like_service_agent_token(token)) {
        try {
            auto service = secrets::verify_service_agent_token(token, deps.master_secret());
            return service ? std::optional(Caller{std::move(service)}) : std::nullopt;
        } catch (const std::exception&) {
            return std::nullopt;  // no master key, no way in
        }
    }
    const bool right = !deps.legacy_token.empty() && lapilli::crypto::constant_time_equal(token, deps.legacy_token);
    return right ? std::optional(Caller{}) : std::nullopt;
}

/** The services that still use the shared token: each is named in the log once. */
struct LegacyCallers {
    std::mutex mutex;
    std::set<std::string> warned;
};

/** resolveServiceSecrets: the error and its status, or the values. */
LocalResponse resolved(const VaultRoutesDeps& deps, const std::string& service, const std::vector<std::string>& keys) {
    const auto failed = [&](const char* code, const char* message, int status) {
        deps.log(kAgentLogger, 40, "resolve failed", Json{{"service", service}, {"code", code}});
        return json_response(Json{{"error", code}, {"message", message}}, status);
    };
    Json values;
    try {
        values = vault::resolve_vault_env(service, deps.cache_allowed(service), *deps.vault, deps.vault_source);
    } catch (const std::exception&) {
        // The reason may name paths; the caller only learns that it failed.
        return failed("fetch_failed", "service Vault resolution failed", 502);
    }
    if (values.empty()) return failed("no_mapping", "service has no resolved Vault binding", 404);
    const bool bound = std::all_of(keys.begin(), keys.end(), [&values](const std::string& key) { return values.contains(key); });
    if (!bound) return failed("keys_not_bound", "requested keys are not bound to this service", 403);
    Json chosen = Json::object();
    for (const auto& [name, value] : values.items()) {
        if (keys.empty() || std::find(keys.begin(), keys.end(), name) != keys.end()) chosen[name] = value;
    }
    deps.log(kAgentLogger, 30, "resolved secrets", Json{{"service", service}, {"count", chosen.size()}});
    return json_response(Json{{"secrets", std::move(chosen)}, {"project_id", nullptr}, {"environment", nullptr}, {"source", "vault"}});
}

/** The same as a chain. Its caller is whoever has this token: the values are for no one else to read. */
LocalResponse secret_chain(const VaultRoutesDeps& deps, const Caller& caller, vault::SecretRequest wanted, const ApiRequest& request) {
    const auto start = portus::parse_chain_start(request.http.body);
    if (!start.value) return chain_refusal(400, "CHAIN_INVALID_ARGUMENT", start.problem);
    const auto operation = vault::secret_chain_declaration();
    chain::HttpChains::Start chain{operation.operation, operation.contract_version, start.value->context,
                                   portus::chain_request_digest(operation.operation, operation.contract_version, start.value->params), {},
                                   // The code may be of any length; a name in the ledger may not.
                                   chain::kTokenCallerPrefix + lapilli::crypto::sha256_hex((caller.service ? "own:" : "shared:") + wanted.service).substr(0, 32)};
    const bool again = deps.chains->known(chain.context, chain.caller);
    auto work = deps.secret_chains->run(std::move(wanted));
    if (!work && !again) return chain_response(portus::chain_http_refusal(portus::ChainError::busy));
    // One that is there already does not run again.
    chain.run = work ? std::move(*work) : [](const portus::ChainKey&) {};
    return chain_response(deps.chains->start(std::move(chain)));
}

LocalResponse resolve_secrets(const VaultRoutesDeps& deps, LegacyCallers& legacy, const ApiRequest& request) {
    const auto caller = authenticate(deps, request);
    if (!caller) return json_response(Json{{"error", "unauthorized"}}, 401);
    fields::BodyReader body(request.json_or_null());
    const auto service = body.text("service", {.min = 1});
    const auto keys = body.optional_texts("keys");
    if (!body.ok()) return json_response(Json{{"error", "invalid_body"}, {"detail", body.flatten()}}, 400);
    if (caller->service && *caller->service != *service) {
        deps.log(kAgentLogger, 40, "secret-agent service mismatch", Json{{"service", *service}, {"caller", *caller->service}});
        return json_response(Json{{"error", "service_mismatch"}}, 403);
    }
    if (!caller->service) {
        std::lock_guard lock(legacy.mutex);
        if (legacy.warned.insert(*service).second) {
            deps.log(kAgentLogger, 40, "secret-agent resolved with the legacy shared token; switch the caller to its service token",
                     Json{{"service", *service}});
        }
    }
    if (deps.chains != nullptr && body.given("ctx") != nullptr) return secret_chain(deps, *caller, {*service, keys.value_or(std::vector<std::string>{})}, request);
    return resolved(deps, *service, keys.value_or(std::vector<std::string>{}));
}

} // namespace

bool allows_visibility_change(const LocalRequest& request, const security::BrowserAllowlist& allowlist) {
    const auto origin = request.header("origin");
    const auto site = request.header("sec-fetch-site");
    if (!origin || origin->empty() || (site && *site != "same-origin")) return false;
    const auto url = lapilli::url::parse(*origin);
    if (!url || url->origin() != *origin || url->host() != request.header("host").value_or("")) return false;
    // The guard in front of every route checked the host and, on a public one, the Access token.
    return url->protocol == "http:" || allowlist.origins.contains(*origin);
}

void add_vault_routes(ApiRouter& router, const VaultRoutesDeps& deps) {
    router.add("GET", "/api/v1/vault",
               [deps](const ApiRequest&) { return json_response(deps.vault->with([](Vault& vault) { return vault.status(); })); });
    router.add("PUT", "/api/v1/vault/projects/:id", [deps](const ApiRequest& request) { return put_project(*deps.vault, request); });
    router.add("PUT", "/api/v1/vault/source", [deps](const ApiRequest& request) { return put_source(deps, request); });
    add_secret_entry_routes(router, deps);
    add_shared_entry_routes(router, deps);
    add_binding_routes(router, deps);
    router.add("POST", "/api/v1/secrets/resolve",
               [deps, legacy = std::make_shared<LegacyCallers>()](const ApiRequest& request) { return resolve_secrets(deps, *legacy, request); });
}

} // namespace excubitor::backend
