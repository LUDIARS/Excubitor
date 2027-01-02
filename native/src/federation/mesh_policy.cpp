// Domain: federation
#include "federation/mesh_policy.hpp"

#include "catalog/zod.hpp"
#include "common/iso_datetime.hpp"
#include "common/js_object.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "secrets/config_paths.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <set>

namespace excubitor::federation {
namespace {

constexpr std::size_t kMaxFileBytes = 4u << 20;
constexpr const char* kWorkload = "^[a-zA-Z0-9._-]+/[a-zA-Z0-9._-]+$";

const zod::Schema& config_schema() {
    static const zod::SchemaPtr schema = [] {
        const auto workload = zod::string({.max = 200, .pattern = kWorkload});
        const auto env_name = zod::string({.pattern = "^[A-Z][A-Z0-9_]*$"});
        const auto mode = [](const char* name) { return zod::enumeration({name}); };
        const auto policy = zod::union_of({
            zod::object({{"mode", mode("disabled")}}, true),
            zod::object({{"mode", mode("legacy-monitor")}}, true),
            zod::object({{"mode", mode("cr-v1")},
                         {"subject", workload},
                         {"audience", workload},
                         {"link", zod::optional(zod::object({{"service", zod::string({.pattern = "^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$"})}, {"url", zod::string()}}, true))}},
                        true),
        });
        return zod::object(
            {
                {"version", zod::number({.min = 1, .max = 1})},
                {"local", zod::object({{"subject", workload},
                                       {"clientIdEnv", env_name},
                                       {"clientSecretEnv", env_name},
                                       {"privateKeyEnv", zod::optional(env_name)},
                                       {"privateKeyFile", zod::optional(zod::string({.min = 1}))}},
                                      true)},
                {"authority", zod::object({{"tokenUrl", zod::string()}, {"introspectionUrl", zod::string()}}, true)},
                {"concordia", zod::optional(zod::object({{"audience", workload}}, true))},
                {"peers", zod::record(policy)},
                {"artifacts", zod::with_default(zod::record(zod::string({.pattern = "^[a-f0-9]{64}$"})), Json::object())},
            },
            true);
    }();
    return *schema;
}

[[noreturn]] void invalid(const std::string& what) { throw MeshError("mesh security file: " + what); }

/** HttpsUrl */
std::string https_url(const Json& value) {
    const auto text = value.get<std::string>();
    const auto url = lapilli::url::parse(text);
    const bool ok = url && url->protocol == "https:" && url->username.empty() && url->password.empty() && url->hash.empty() && url->search.empty();
    if (!ok) invalid("HTTPS endpoint without embedded credentials, query or fragment required");
    return text;
}

/** A wss address and nothing else in it. */
std::string link_url(const Json& value) {
    const auto text = value.get<std::string>();
    const auto url = lapilli::url::parse(text);
    const bool ok = url && url->protocol == "wss:" && url->username.empty() && url->password.empty() && url->hash.empty() && url->search.empty();
    if (!ok) invalid("wss address without embedded credentials, query or fragment required");
    return text;
}

struct Migration {
    std::string enabled_at;
    std::string reason;
};

/** readLegacyMonitorMigration */
std::optional<Migration> read_migration(const env::Reader& env) {
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(legacy_monitor_path(env)), kMaxFileBytes);
    if (read.status == lapilli::fs::ReadStatus::missing) return std::nullopt;
    if (read.status != lapilli::fs::ReadStatus::ok) throw MeshError("legacy_monitor_migration_unreadable");
    static const zod::SchemaPtr schema = zod::object({{"version", zod::number({.min = 1, .max = 1})},
                                                      {"mode", zod::enumeration({"legacy-monitor"})},
                                                      {"enabled_at", zod::string()},
                                                      {"reason", zod::string({.min = 1, .max = 500})}},
                                                     true);
    const auto document = lapilli::json::try_parse(read.bytes);
    zod::Context context;
    const auto parsed = document ? zod::safe_parse(*schema, *document, context) : std::nullopt;
    if (!parsed || !is_iso_datetime(fields::text_or_empty(*parsed, "enabled_at"))) throw MeshError("legacy_monitor_migration_invalid");
    return Migration{fields::text_or_empty(*parsed, "enabled_at"), fields::text_or_empty(*parsed, "reason")};
}

} // namespace

const PeerPolicy* MeshConfig::peer(const std::string& id) const {
    const auto found = std::find_if(peers.begin(), peers.end(), [&id](const auto& entry) { return entry.first == id; });
    return found == peers.end() ? nullptr : &found->second;
}

std::optional<std::string> MeshConfig::linked_peer(const std::string& service) const {
    const auto found = std::find_if(peers.begin(), peers.end(), [&service](const auto& entry) { return entry.second.link && entry.second.link->service == service; });
    return found == peers.end() ? std::nullopt : std::optional(found->first);
}

bool MeshPolicy::legacy_monitor(const std::string& peer_id) const {
    if (!config) return false;
    const PeerPolicy* policy = config->peer(peer_id);
    return policy != nullptr && policy->mode == "legacy-monitor";
}

MeshConfig parse_mesh_config(const std::string& text) {
    auto document = lapilli::json::try_parse(text);
    if (!document) invalid("not JSON");
    js::order_keys(*document);
    zod::Context context;
    const auto parsed = zod::safe_parse(config_schema(), *document, context);
    if (!parsed) invalid(context.first_issue().value_or("invalid"));
    MeshConfig config;
    const Json& local = (*parsed)["local"];
    config.subject = local["subject"].get<std::string>();
    config.client_id_env = local["clientIdEnv"].get<std::string>();
    config.client_secret_env = local["clientSecretEnv"].get<std::string>();
    config.private_key_env = fields::text(local, "privateKeyEnv");
    config.private_key_file = fields::text(local, "privateKeyFile");
    if (config.private_key_env.has_value() == config.private_key_file.has_value()) invalid("exactly one of privateKeyEnv or privateKeyFile is required");
    if (config.private_key_file && !node_path::is_absolute(*config.private_key_file)) invalid("absolute path required");
    config.token_url = https_url((*parsed)["authority"]["tokenUrl"]);
    config.introspection_url = https_url((*parsed)["authority"]["introspectionUrl"]);
    if (const Json* concordia = fields::member(*parsed, "concordia")) {
        config.concordia_audience = (*concordia)["audience"].get<std::string>();
        if (!config.concordia_audience->ends_with("/concordia")) invalid("concordia.audience");
    }
    std::set<std::string> identities;
    std::set<std::string> services;
    for (const auto& [id, value] : (*parsed)["peers"].items()) {
        PeerPolicy policy{value["mode"].get<std::string>(), fields::text_or_empty(value, "subject"), std::nullopt};
        if (policy.mode == "cr-v1") {
            const bool own = policy.subject == config.subject || policy.subject != fields::text_or_empty(value, "audience");
            if (own || !identities.insert(policy.subject).second) invalid("peer workload identity must be unique and recipient must match");
            if (const Json* link = fields::member(value, "link")) {
                policy.link = PeerLink{(*link)["service"].get<std::string>(), link_url((*link)["url"])};
                if (!services.insert(policy.link->service).second) invalid("peer link.service must be unique");
            }
        }
        config.peers.emplace_back(id, std::move(policy));
    }
    for (const auto& [repository, digest] : (*parsed)["artifacts"].items()) config.artifacts[repository] = digest.get<std::string>();
    return config;
}

MeshConfig read_mesh_config(const env::Reader& env) {
    const std::string path = env.get("EXCUBITOR_MESH_SECURITY_FILE").value_or("");
    if (path.empty()) throw MeshError(kMeshNotConfigured);
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(path), kMaxFileBytes);
    if (read.status != lapilli::fs::ReadStatus::ok) invalid(read.error);
    return parse_mesh_config(read.bytes);
}

std::string legacy_monitor_path(const env::Reader& env) {
    const std::string given = env.get("EXCUBITOR_MESH_LEGACY_MONITOR_FILE").value_or("");
    return given.empty() ? node_path::join(secrets::excubitor_config_dir(env), "mesh-legacy-monitor.json") : given;
}

MeshPolicy read_mesh_policy(const env::Reader& env) {
    MeshPolicy policy;
    if (!env.get("EXCUBITOR_MESH_SECURITY_FILE").value_or("").empty()) {
        // A broken file stays an error: only its absence lets the migration switch apply.
        policy.config = read_mesh_config(env);
        return policy;
    }
    auto migration = read_migration(env);
    if (!migration) throw MeshError(kMeshNotConfigured);
    policy.enabled_at = std::move(migration->enabled_at);
    policy.reason = std::move(migration->reason);
    return policy;
}

bool is_legacy_monitor_request(const std::string& method, const std::string& path) {
    return method == "GET" && (path == "/api/v1/federation/health" || path == "/api/v1/federation/node");
}

Json describe_mesh_auth(const env::Reader& env, bool enabled, bool has_existing_token) {
    const auto status = [](const char* mode, Json legacy, Json enabled_at, Json reason, Json warning) {
        Json out = Json::object();
        out["mode"] = mode;
        out["legacy_monitor_peers"] = std::move(legacy);
        out["enabled_at"] = std::move(enabled_at);
        out["reason"] = std::move(reason);
        out["warning"] = std::move(warning);
        return out;
    };
    if (!enabled) return status("disabled", Json::array(), nullptr, nullptr, "拠点間監視は停止しています");
    MeshPolicy policy;
    try {
        policy = read_mesh_policy(env);
    } catch (const MeshError& error) {
        if (std::string(error.what()) == kMeshNotConfigured) {
            return status("unconfigured", Json::array(), nullptr, nullptr,
                          "拠点間認証が未設定です。他拠点からの監視・依頼は拒否されます。拠点ごとの監視許可が必要です");
        }
        return status("invalid", Json::array(), nullptr, nullptr, "拠点間認証の設定が読めません。他拠点からの監視・依頼はすべて拒否されます");
    }
    if (!policy.config) {
        return status("migration_disabled", Json::array(), policy.enabled_at, policy.reason,
                      "一括移行による監視は停止しています。拠点ごとの監視許可が必要です");
    }
    if (!has_existing_token) return status("credential_missing", Json::array(), nullptr, nullptr, "既存の監視資格が必要です");
    Json legacy = Json::array();
    for (const auto& [id, peer] : policy.config->peers) {
        if (peer.mode == "legacy-monitor") legacy.push_back(id);
    }
    const Json warning = legacy.empty() ? Json(nullptr)
                                        : Json(std::to_string(legacy.size()) + " 拠点が legacy-monitor (共有鍵・監視のみ) のままです。cr-v1 へ移行してください");
    if (legacy.empty()) return status("credential_exchange_disabled", std::move(legacy), nullptr, nullptr, "資格交換を必要とする監視は停止しています");
    return status("legacy-monitor", std::move(legacy), nullptr, nullptr, warning);
}

std::string mesh_credential(const env::Reader& env, const std::string& name) {
    std::string value = env.get(name).value_or("");
    if (value.empty()) throw MeshError("mesh_credential_not_configured");
    return value;
}

std::string mesh_private_key(const env::Reader& env, const MeshConfig& config) {
    if (config.private_key_env) return mesh_credential(env, *config.private_key_env);
    const auto path = lapilli::fs::from_utf8(config.private_key_file.value_or(""));
#ifndef _WIN32
    std::error_code ec;
    const auto mode = std::filesystem::status(path, ec).permissions();
    if (ec) throw MeshError("mesh_credential_not_configured");
    constexpr auto kOthers = std::filesystem::perms::group_all | std::filesystem::perms::others_all;
    if ((mode & kOthers) != std::filesystem::perms::none) throw MeshError("mesh_private_key_file_permissions");
#endif
    const auto read = lapilli::fs::read_file(path, kMaxFileBytes);
    if (read.status != lapilli::fs::ReadStatus::ok || lapilli::text::js_trim(read.bytes).empty()) throw MeshError("mesh_credential_not_configured");
    return read.bytes;
}

bool is_workload_id(const std::string& text) {
    zod::Context context;
    return zod::safe_parse(*zod::string({.max = 200, .pattern = kWorkload}), Json(text), context).has_value();
}

} // namespace excubitor::federation
