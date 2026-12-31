// Domain: startup-preflight
#include "preflight/origin_checks.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <string_view>
#include <vector>

namespace excubitor::preflight {
namespace {

namespace http = lapilli::http;
using fields::text_or_empty;

constexpr std::size_t kMaxFileBytes = 4u << 20;
constexpr std::string_view kApi = "https://api.cloudflare.com/client/v4/accounts/";

/** One route that takes over an existing public rule. */
struct AdoptedRoute {
    std::string hostname;
    std::string path;
    std::string route_key;
    std::string tunnel_id;
    std::string source_hash;

    /** How a person finds it in the configuration. */
    [[nodiscard]] std::string label() const { return hostname + path; }
    [[nodiscard]] std::string approval_key() const { return tunnel_id + "/" + route_key; }
};

struct Credentials {
    std::string token;
    std::string account;
};

struct LiveRules {
    /** The tunnel's configuration; nullopt when it could not be read, for `reason`. */
    std::optional<Json> config;
    std::string reason;
};

bool is_made_of(std::string_view text, std::string_view extra, std::size_t max) {
    return !text.empty() && text.size() <= max && std::ranges::all_of(text, [extra](unsigned char c) {
        return std::isalnum(c) != 0 || extra.find(static_cast<char>(c)) != std::string_view::npos;
    });
}

bool is_digest(const std::string& text) {
    return text.size() == 64 && text.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::string trimmed(const std::optional<std::string>& text) { return text ? lapilli::text::js_trim(*text) : std::string(); }

/** canonical() of origin-adoption.ts: object keys in code-unit order, at every depth. */
Json canonical(const Json& value) {
    if (value.is_array()) {
        Json out = Json::array();
        for (const Json& item : value) out.push_back(canonical(item));
        return out;
    }
    if (!value.is_object()) return value;
    std::vector<std::string> keys;
    for (const auto& [key, item] : value.items()) keys.push_back(key);
    std::ranges::sort(keys, [](const auto& a, const auto& b) { return lapilli::text::js_compare(a, b) < 0; });
    Json out = Json::object();
    for (const std::string& key : keys) out[key] = canonical(value.at(key));
    return out;
}

/** The parsed file; nullopt with `missing` when it is not there. Says nothing about its content. */
struct JsonFile {
    std::optional<Json> value;
    bool missing = false;
};

JsonFile read_json(const std::string& path) {
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(path), kMaxFileBytes);
    if (read.status == lapilli::fs::ReadStatus::missing) return {std::nullopt, true};
    if (read.status != lapilli::fs::ReadStatus::ok) return {};
    return {lapilli::json::try_parse(read.bytes), false};
}

std::set<std::string> allowed_hostnames(const OriginSources& sources) {
    std::set<std::string> out;
    const std::string own = trimmed(sources.env.get("EXCUBITOR_CF_TUNNEL_ALLOWED_HOSTNAMES"));
    if (!own.empty()) {
        for (const std::string& part : lapilli::text::js_split(own, ",")) {
            const auto name = lapilli::text::ascii_lower(lapilli::text::js_trim(part));
            if (!name.empty()) out.insert(name);
        }
        return out;
    }
    const Json* tunnel = fields::member(sources.settings, "cfTunnel");
    if (tunnel == nullptr) return out;
    for (const Json& name : fields::list(*tunnel, "allowedHostnames")) {
        if (name.is_string()) out.insert(lapilli::text::ascii_lower(lapilli::text::js_trim(name.get<std::string>())));
    }
    return out;
}

bool has_public_ingress(const Json& services) {
    return std::ranges::any_of(services, [](const Json& service) {
        return text_or_empty(service, "code") == "excubitor" &&
               std::ranges::any_of(fields::list(service, "ports"), [](const Json& port) {
                   return text_or_empty(port, "role") == "public-ingress" && fields::number(port, "port").value_or(0) > 0;
               });
    });
}

/** origin.config: the declarations that must agree before any outside read makes sense. */
std::vector<AdoptedRoute> check_config(const Json& config, const OriginSources& sources, Checks& out) {
    const std::size_t before = out.size();
    const auto fail = [&out](const std::string& subject, const std::string& message) {
        out.push_back({"origin.config", Status::fail, subject, message});
    };
    if (sources.services != nullptr && !has_public_ingress(*sources.services)) fail("public-ingress", "catalog の excubitor に公開用の port の宣言が無い");

    std::map<std::string, std::set<std::string>> tunnels;
    std::set<std::string> covered;
    for (const Json& tunnel : fields::list(config, "tunnels")) {
        auto& hosts = tunnels[text_or_empty(tunnel, "id")];
        for (const Json& host : fields::list(tunnel, "hostnames")) {
            if (host.is_string()) hosts.insert(host.get<std::string>());
        }
        covered.insert(hosts.begin(), hosts.end());
    }
    const auto allowed = allowed_hostnames(sources);
    std::vector<AdoptedRoute> adopted;
    std::set<std::string> hosts;
    for (const Json& route : fields::list(config, "routes")) {
        AdoptedRoute item{text_or_empty(route, "hostname"), text_or_empty(route, "path"), text_or_empty(route, "routeKey"), {}, {}};
        if (item.hostname.empty()) {
            fail("", "hostname の無い経路がある");
            continue;
        }
        if (hosts.insert(item.hostname).second) {
            if (!allowed.contains(item.hostname)) fail(item.hostname, "許可リストに無いホスト名");
            if (!covered.contains(item.hostname)) fail(item.hostname, "どの tunnel の hostnames にも無い");
        }
        const Json* adoption = fields::member(route, "adoptExisting");
        if (adoption == nullptr) continue;
        item.tunnel_id = text_or_empty(*adoption, "tunnelId");
        item.source_hash = text_or_empty(*adoption, "sourceHash");
        const auto owner = tunnels.find(item.tunnel_id);
        if (item.route_key.empty() || !is_digest(item.source_hash) || !is_made_of(item.tunnel_id, "-", 64) ||
            owner == tunnels.end() || !owner->second.contains(item.hostname)) {
            fail(item.label(), "引き継ぎの指定が不完全か、持ち主の tunnel と合わない");
            continue;
        }
        adopted.push_back(std::move(item));
    }
    for (const std::string& host : covered) {
        if (!hosts.contains(host)) fail(host, "tunnel にあるが、経路の設定が無い");
    }
    if (hosts.empty() || tunnels.empty()) fail("", "経路か tunnel の設定が空");
    if (out.size() == before) out.push_back({"origin.config", Status::ok, "", "設定の中では合っている"});
    return adopted;
}

/** origin.approvals: the receipts; nullopt when the file exists but cannot be trusted. */
std::optional<Json> check_approvals(const std::string& root_dir, Checks& out) {
    const JsonFile file = read_json(node_path::join(node_path::join(root_dir, "data"), "intrusion-origin-approvals.json"));
    if (file.missing) {
        out.push_back({"origin.approvals", Status::ok, "", "承認の記録はまだ無い"});
        return Json::object();
    }
    const Json* receipts = file.value ? fields::member(*file.value, "receipts") : nullptr;
    const bool valid = receipts != nullptr && receipts->is_object() && receipts->size() <= 2000 &&
                       fields::number(*file.value, "version") == 1 && file.value->size() == 2 &&
                       std::ranges::all_of(*receipts, [](const Json& receipt) {
                           const Json& hashes = fields::list(receipt, "hashes");
                           return receipt.size() == 2 && is_digest(text_or_empty(receipt, "fingerprint")) && hashes.size() >= 2 &&
                                  hashes.size() <= 4 && std::ranges::all_of(hashes, [](const Json& hash) {
                                      return hash.is_string() && is_digest(hash.get<std::string>());
                                  });
                       });
    out.push_back({"origin.approvals", valid ? Status::ok : Status::fail, "",
                   valid ? "承認の記録を読める" : "承認の記録が壊れている"});
    return valid ? std::optional<Json>(*receipts) : std::nullopt;
}

/** origin.credentials: one value from the environment, else the shared Vault. */
std::string credential(const OriginSources& sources, const char* variable, const std::string& name, Checks& out) {
    std::string value = variable == nullptr ? std::string() : trimmed(sources.env.get(variable));
    if (!value.empty()) {
        out.push_back({"origin.credentials", Status::ok, variable, "環境変数にある"});
        return value;
    }
    try {
        value = trimmed(sources.secret(name));
    } catch (const std::exception&) {
        out.push_back({"origin.credentials", Status::fail, name, "Vault の値を開けない"});
        return {};
    }
    out.push_back({"origin.credentials", value.empty() ? Status::fail : Status::ok, name,
                   value.empty() ? "環境変数にも Vault にも無い" : "Vault にある"});
    return value;
}

LiveRules read_live(const OriginSources& sources, const Credentials& credentials, const std::string& tunnel_id,
                     std::chrono::steady_clock::time_point deadline) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    if (left.count() <= 0) return {std::nullopt, "timeout"};
    http::ClientRequest request;
    request.url = std::string(kApi) + credentials.account + "/cfd_tunnel/" + tunnel_id + "/configurations";
    request.headers.emplace_back("authorization", "Bearer " + credentials.token);
    request.headers.emplace_back("accept", "application/json");
    request.redirect = http::RedirectMode::manual;
    request.connect_timeout = left;
    request.timeout = left;
    request.max_body = kMaxFileBytes;
    http::ClientResponse response;
    try {
        response = sources.fetch(request);
    } catch (const http::FetchError& error) {
        return {std::nullopt, http::kind_name(error.kind())};
    } catch (const std::exception&) {
        return {std::nullopt, "request_failed"};
    }
    if (!response.ok()) return {std::nullopt, "http_" + std::to_string(response.status)};
    const auto body = lapilli::json::try_parse(response.body);
    if (!body || !body->is_object()) return {std::nullopt, "unreadable_response"};
    if (!fields::is_true(*body, "success")) return {std::nullopt, "api_error"};
    const Json* result = fields::member(*body, "result");
    if (result == nullptr || !result->is_object() || !result->contains("config")) return {std::nullopt, "unreadable_response"};
    const Json& config = result->at("config");
    // A tunnel without a remote configuration answers null: readable, and it has no rule.
    if (config.is_null()) return {Json::object(), {}};
    const Json* ingress = fields::member(config, "ingress");
    const bool readable = config.is_object() &&
                          (ingress == nullptr || (ingress->is_array() && std::ranges::all_of(*ingress, [](const Json& rule) {
                              return rule.is_object();
                          })));
    return readable ? LiveRules{config, {}} : LiveRules{std::nullopt, "unreadable_response"};
}

/** origin.rule and origin.policy of one adopted route. */
void compare(const AdoptedRoute& route, const LiveRules& live, const std::optional<Json>& approvals, Checks& out) {
    if (!live.config) {
        out.push_back({"origin.rule", Status::unknown, route.label(), "実際の設定を読めない (" + live.reason + ")"});
        return;
    }
    std::vector<const Json*> matches;
    for (const Json& rule : fields::list(*live.config, "ingress")) {
        if (lapilli::text::ascii_lower(text_or_empty(rule, "hostname")) == route.hostname && text_or_empty(rule, "path") == route.path) {
            matches.push_back(&rule);
        }
    }
    if (matches.size() != 1) {
        out.push_back({"origin.rule", Status::fail, route.label(),
                       matches.empty() ? "実際の設定に経路が無い" : "実際の設定に同じ経路が " + std::to_string(matches.size()) + " 件ある"});
        return;
    }
    out.push_back({"origin.rule", Status::ok, route.label(), "実際の設定に 1 件ある"});
    if (!approvals) {
        out.push_back({"origin.policy", Status::unknown, route.label(), "承認の記録を読めないので比べられない"});
        return;
    }
    const std::string hash = public_rule_hash(*matches.front(), *live.config);
    const auto receipt = approvals->find(route.approval_key());
    const bool recorded = receipt != approvals->end();
    const bool same = recorded ? std::ranges::any_of(receipt->at("hashes"), [&hash](const Json& known) { return known == Json(hash); })
                               : hash == route.source_hash;
    const std::string against = recorded ? "承認の記録" : "設定に書いた元の内容";
    out.push_back({"origin.policy", same ? Status::ok : Status::fail, route.label(),
                   same ? against + "と同じ" : "経路の内容が" + against + "と違う"});
}

} // namespace

std::string public_rule_hash(const Json& rule, const Json& tunnel_config) {
    const Json* general = fields::member(tunnel_config, "originRequest");
    const Json proof{{"rule", rule}, {"originRequest", general == nullptr ? Json(nullptr) : *general}};
    return lapilli::crypto::sha256_hex(lapilli::json::stringify(canonical(proof)));
}

void check_origins(const OriginSources& sources, Checks& out) {
    const std::string chosen = trimmed(sources.env.get("EXCUBITOR_INTRUSION_CONFIG"));
    const std::string path = chosen.empty() ? node_path::join(node_path::join(sources.root_dir, "data"), "intrusion-config.json")
                                            : node_path::resolve(sources.root_dir, chosen);
    const JsonFile file = read_json(path);
    if (file.missing && chosen.empty()) return;  // Not configured: the monitor does not run.
    if (!file.value || !file.value->is_object()) {
        out.push_back({"origin.config", Status::fail, "", file.missing ? "指定した設定ファイルが無い" : "設定ファイルを読めない"});
        return;
    }
    const auto adopted = check_config(*file.value, sources, out);
    const auto approvals = check_approvals(sources.root_dir, out);
    const Credentials credentials{credential(sources, "EXCUBITOR_CF_API_TOKEN", "CF_API_TOKEN", out),
                                  credential(sources, "EXCUBITOR_CF_ACCOUNT_ID", "CF_ACCOUNT_ID", out)};
    credential(sources, nullptr, "EXCUBITOR_SECURITY_DISCORD_WEBHOOK", out);

    // The token goes into a header and the account into the address: neither may carry anything else.
    const bool usable = is_made_of(credentials.token, "-_.~+/=", 4096) && is_made_of(credentials.account, "", 64);
    const auto deadline = std::chrono::steady_clock::now() + kExternalBudget;
    std::map<std::string, LiveRules> live;
    for (const AdoptedRoute& route : adopted) {
        if (!live.contains(route.tunnel_id)) {
            live.emplace(route.tunnel_id, !sources.external ? LiveRules{std::nullopt, "照会していない"}
                                          : !usable         ? LiveRules{std::nullopt, "照会用の資格が無い"}
                                                            : read_live(sources, credentials, route.tunnel_id, deadline));
        }
        compare(route, live.at(route.tunnel_id), approvals, out);
    }
}

} // namespace excubitor::preflight
