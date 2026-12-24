// Domain: cf-tunnel
// @spec cf-tunnel-routes — Cloudflare Tunnel ルート管理ブローカー
#include "cf_tunnel/plans.hpp"

#include "common/json_fields.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <regex>
#include <set>

namespace excubitor::cf_tunnel {
namespace {

using fields::text_or_empty;
using lapilli::text::ascii_iequals;
using lapilli::text::ascii_lower;
using lapilli::text::js_trim;

constexpr const char* kTokenHeader = "read_service_tokens_from_header";
constexpr std::size_t kMostEmails = 50;

std::string host(const std::string& text) { return ascii_lower(js_trim(text)); }

/** The rule that takes everything, or npos: only the last one counts, one before it means a broken configuration. */
std::size_t catch_all(const Json& ingress) {
    return !ingress.empty() && text_or_empty(ingress.back(), "hostname").empty() ? ingress.size() - 1 : std::string::npos;
}

bool same_route(const Json& rule, const std::string& hostname, const std::string& path) {
    const std::string name = text_or_empty(rule, "hostname");
    return !name.empty() && host(name) == host(hostname) && js_trim(text_or_empty(rule, "path")) == js_trim(path);
}

std::string joined(const std::vector<std::string>& items) { return lapilli::text::js_join(items, ", "); }

std::string types_of(const std::vector<DnsRecord>& records) {
    std::vector<std::string> types;
    for (const auto& record : records) types.push_back(record.type);
    return joined(types);
}

const DnsRecord* cname_to(const std::vector<DnsRecord>& records, const std::string& target) {
    const auto found = std::find_if(records.begin(), records.end(),
                                    [&target](const DnsRecord& record) { return record.type == "CNAME" && ascii_iequals(record.content, target); });
    return found == records.end() ? nullptr : &*found;
}

/** rule[outer][inner], a text. */
std::optional<std::string> rule_value(const Json& rule, const char* outer, const char* inner) {
    const Json* value = fields::member(rule, outer);
    const auto text = value == nullptr ? std::nullopt : fields::text(*value, inner);
    return text && !text->empty() ? text : std::nullopt;
}

const Json* provider(const Json& providers, const std::string& id) {
    for (const Json& item : providers) {
        if (text_or_empty(item, "id") == id) return &item;
    }
    return nullptr;
}

/** Each once, without empty ones. */
std::vector<std::string> cleaned(const std::vector<std::string>& values, bool lower) {
    std::vector<std::string> out;
    for (const auto& value : values) {
        const std::string text = lower ? host(value) : js_trim(value);
        if (!text.empty() && std::find(out.begin(), out.end(), text) == out.end()) out.push_back(text);
    }
    return out;
}

void require_allow(const Json& policy) {
    if (policy.at("decision") == "allow") return;
    throw Rejected("ポリシー \"" + text_or_empty(policy, "name") + "\" は Allow ではない (decision=" + text_or_empty(policy, "decision") + ")");
}

} // namespace

bool is_allowed(const std::string& hostname, const Hostnames& allowed) { return std::find(allowed.begin(), allowed.end(), host(hostname)) != allowed.end(); }

std::string require_allowed(const std::string& hostname, const Hostnames& allowed, const std::string& verb) {
    if (is_allowed(hostname, allowed)) return host(hostname);
    throw Rejected("hostname \"" + hostname + "\" は allowlist (EXCUBITOR_CF_TUNNEL_ALLOWED_HOSTNAMES か設定 UI の CF Tunnel) に無いため" + verb);
}

Json add_route(const Json& ingress, const NewRoute& route, const Hostnames& allowed) {
    (void)require_allowed(route.hostname, allowed);
    if (js_trim(route.service).empty()) throw Rejected("service が空");
    if (std::any_of(ingress.begin(), ingress.end(), [&route](const Json& rule) { return same_route(rule, route.hostname, route.path); })) {
        throw Rejected("同じ hostname+path のルールが既に存在する: " + route.hostname + " " + route.path);
    }
    const std::size_t last = catch_all(ingress);
    if (last == std::string::npos) {
        throw Rejected("catch-all ルール (hostname 無しの最終エントリ) が見つからない。config が想定外のため変更を中止");
    }
    Json rule = Json{{"hostname", js_trim(route.hostname)}, {"service", js_trim(route.service)}};
    if (!route.path.empty()) rule["path"] = route.path;
    if (route.origin) rule["originRequest"] = *route.origin;
    Json out = ingress;
    out.insert(out.begin() + static_cast<std::ptrdiff_t>(last), std::move(rule));
    return out;
}

Json remove_route(const Json& ingress, const std::string& hostname, const std::string& path, const Hostnames& allowed) {
    (void)require_allowed(hostname, allowed);
    Json out = ingress;
    const auto found = std::find_if(out.begin(), out.end(), [&](const Json& rule) { return same_route(rule, hostname, path); });
    if (found == out.end()) throw Rejected("一致するルールが無い: " + hostname + " " + (path.empty() ? "(path なし)" : path));
    out.erase(found);
    return out;
}

Json describe_routes(const Json& ingress, const Hostnames& allowed) {
    Json out = Json::array();
    for (const Json& rule : ingress) {
        const auto hostname = fields::text(rule, "hostname");
        const Json* origin = fields::member(rule, "originRequest");
        const Json* access = origin == nullptr ? nullptr : fields::member(*origin, "access");
        Json item = Json::object();
        item["hostname"] = fields::or_null(hostname);
        item["path"] = fields::or_null(fields::text(rule, "path"));
        if (rule.contains("service")) item["service"] = rule["service"];
        item["mutable"] = hostname && !hostname->empty() && is_allowed(*hostname, allowed);
        item["access_required"] = access != nullptr && fields::is_true(*access, "required");
        out.push_back(std::move(item));
    }
    return out;
}

std::string app_domain(const std::string& hostname, const std::string& path) {
    static const std::regex kPath("^(/[A-Za-z0-9._~-]+)+$");
    if (path.empty()) return host(hostname);
    const std::string literal = js_trim(path);
    const auto parts = lapilli::text::split(literal, '/');
    const bool dots = std::any_of(parts.begin(), parts.end(), [](const std::string& part) { return part == "." || part == ".."; });
    // The length is checked first: the pattern backtracks.
    if (literal.size() > 1024 || !std::regex_match(literal, kPath) || dots) throw Rejected("Access の path \"" + literal + "\" は \"/\" で始まる literal のみ");
    return host(hostname) + literal;
}

std::optional<AccessApp> find_app(const std::vector<AccessApp>& apps, const std::string& domain) {
    const auto found = std::find_if(apps.begin(), apps.end(), [&](const AccessApp& app) { return host(app.domain) == host(domain); });
    return found == apps.end() ? std::nullopt : std::optional(*found);
}

std::string require_app_name(const std::string& name) {
    static const std::regex kName("^[A-Za-z0-9][A-Za-z0-9 ._-]{0,63}$");
    const std::string text = js_trim(name);
    if (!std::regex_match(text, kName)) throw Rejected("name は英数字で始まる 64 文字以内 (英数字・空白・._-)");
    return text;
}

std::string require_allow_policy(const Json& policies, const std::string& id) {
    const Json* policy = provider(policies, js_trim(id));
    if (policy == nullptr) throw Rejected("再利用ポリシー " + id + " が見つからない");
    require_allow(*policy);
    return text_or_empty(*policy, "id");
}

AccessIdentity access_identity(const std::string& auth_domain, const AccessApp& app) {
    static const std::regex kTeam("^([a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?)\\.cloudflareaccess\\.com$");
    static const std::regex kAudience("^[a-fA-F0-9]{64}$");
    const std::string domain = host(auth_domain);
    std::smatch match;
    if (!std::regex_match(domain, match, kTeam) || !std::regex_match(app.audience, kAudience)) {
        throw std::runtime_error("Access の team / AUD を取得できないか形式が不正");
    }
    return {domain, match[1].str(), ascii_lower(app.audience)};
}

Json access_origin(const AccessIdentity& identity) {
    Json access = Json{{"required", true}, {"teamName", identity.team_name}};
    access["audTag"] = Json::array({identity.audience});
    Json out = Json::object();
    out["access"] = std::move(access);
    return out;
}

Json with_access(const std::optional<Json>& runtime, const AccessIdentity& identity) {
    Json out = runtime.value_or(Json::object());
    out["cloudflareAccess"] = Json{{"teamDomain", identity.team_domain}, {"audience", identity.audience}};
    return out;
}

std::optional<Json> without_access(const std::optional<Json>& runtime) {
    Json out = runtime.value_or(Json::object());
    out.erase("cloudflareAccess");
    return out.empty() ? std::nullopt : std::optional(std::move(out));
}

std::vector<std::string> zone_candidates(const std::string& hostname) {
    std::vector<std::string> labels;
    for (const auto& label : lapilli::text::split(host(hostname), '.')) {
        if (!label.empty()) labels.push_back(label);
    }
    std::vector<std::string> out;
    for (std::size_t i = 1; i + 2 <= labels.size(); ++i) {
        out.push_back(lapilli::text::js_join({labels.begin() + static_cast<std::ptrdiff_t>(i), labels.end()}, "."));
    }
    return out;
}

bool must_create_cname(const std::vector<DnsRecord>& records, const std::string& target) {
    if (records.empty()) return true;
    const DnsRecord* same = cname_to(records, target);
    if (same == nullptr || records.size() > 1) throw Rejected("hostname に別のレコードがある (" + types_of(records) + ")。上書きしないので手で確認する");
    if (!same->proxied) throw Rejected("同じ向き先の CNAME があるが proxied ではない (手で確認する)");
    return false;
}

std::optional<std::string> cname_to_delete(const std::vector<DnsRecord>& records, const std::string& target) {
    if (records.empty()) return std::nullopt;
    const DnsRecord* ours = cname_to(records, target);
    if (ours == nullptr) throw Rejected("hostname のレコード (" + types_of(records) + ") はこの tunnel を向いていない。消さないので手で確認する");
    return ours->id;
}

void require_deletable(const Tunnel& tunnel, const Json& ingress, const std::string& confirm) {
    if (js_trim(confirm) != tunnel.name) throw Rejected("確認のため confirm に tunnel 名をそのまま入れる");
    std::vector<std::string> routed;
    for (const Json& rule : ingress) {
        if (const std::string name = text_or_empty(rule, "hostname"); !name.empty()) routed.push_back(name);
    }
    if (!routed.empty()) throw Rejected("tunnel にルートが " + std::to_string(routed.size()) + " 件残っている。先にルートを消す (" + joined(routed) + ")");
    if (tunnel.status == "healthy" || tunnel.status == "degraded") throw Rejected("cloudflared が接続中 (status=" + tunnel.status + ")。先に cloudflared を止める");
}

Json summarize_policy(const Json& policy, const Json& providers) {
    Json emails = Json::array();
    Json methods = Json::array();
    std::set<std::string, lapilli::text::JsLess> other;
    const auto add_other = [&other](const char* list, const Json& rule) {
        other.insert(std::string(list) + "." + (rule.is_object() && !rule.empty() ? rule.begin().key() : "unknown"));
    };
    for (const Json& rule : policy.at("include")) {
        if (const auto email = rule_value(rule, "email", "email")) emails.push_back(ascii_lower(*email));
        else add_other("include", rule);
    }
    for (const Json& rule : policy.at("require")) {
        const auto id = rule_value(rule, "login_method", "id");
        if (!id) {
            add_other("require", rule);
            continue;
        }
        const Json* known = provider(providers, *id);
        methods.push_back(Json{{"id", *id}, {"name", known == nullptr ? Json(nullptr) : known->at("name")}, {"type", known == nullptr ? Json(nullptr) : known->at("type")}});
    }
    for (const Json& rule : policy.at("exclude")) add_other("exclude", rule);
    Json out = Json::object();
    for (const char* key : {"id", "name", "decision"}) out[key] = policy.at(key);
    out["emails"] = std::move(emails);
    out["loginMethods"] = std::move(methods);
    out["otherRules"] = std::vector<std::string>(other.begin(), other.end());
    return out;
}

MembersPlan plan_members(const Json& policy, const Json& providers, const std::vector<std::string>& given_emails, const std::vector<std::string>& given_methods,
                         bool replace_other_rules) {
    static const std::regex kEmail("^[^\\s@]+@[^\\s@]+\\.[^\\s@]+$");
    require_allow(policy);
    const auto emails = cleaned(given_emails, true);
    if (emails.empty()) throw Rejected("emails が空 (誰も通れなくなる)");
    if (emails.size() > kMostEmails) throw Rejected("emails は " + std::to_string(kMostEmails) + " 件まで");
    std::vector<std::string> wrong;
    for (const auto& email : emails) {
        if (email.size() > 320 || !std::regex_match(email, kEmail)) wrong.push_back(email);
    }
    if (!wrong.empty()) throw Rejected("メールアドレスの形式が不正: " + joined(wrong));
    const auto methods = cleaned(given_methods, false);
    for (const auto& id : methods) {
        if (provider(providers, id) == nullptr) wrong.push_back(id);
    }
    if (!wrong.empty()) throw Rejected("登録されていないログイン方法: " + joined(wrong));

    MembersPlan plan;
    plan.before = summarize_policy(policy, providers);
    const auto other = plan.before["otherRules"].get<std::vector<std::string>>();
    if (!other.empty() && !replace_other_rules) {
        throw Rejected("ポリシーにメール・ログイン方法以外の条件がある (" + joined(other) + ")。消してよければ replace_other_rules を付ける");
    }
    plan.include = Json::array();
    for (const auto& email : emails) plan.include.push_back(Json{{"email", Json{{"email", email}}}});
    plan.require = Json::array();
    for (const auto& id : methods) plan.require.push_back(Json{{"login_method", Json{{"id", id}}}});
    // Whom to keep out says nothing any more once only these get in.
    plan.exclude = replace_other_rules ? Json::array() : policy.at("exclude");
    plan.after = Json::object();
    plan.after["emails"] = emails;
    plan.after["loginMethodIds"] = methods;
    std::vector<std::string> methods_before;
    for (const Json& method : plan.before["loginMethods"]) methods_before.push_back(method["id"].get<std::string>());
    const auto sorted = [](std::vector<std::string> values) {
        std::sort(values.begin(), values.end());
        return values;
    };
    plan.changed = sorted(plan.before["emails"].get<std::vector<std::string>>()) != sorted(emails) || sorted(methods_before) != sorted(methods) || !other.empty();
    return plan;
}

std::optional<std::string> require_token_header(const Json& header) {
    static const std::regex kToken("^[!#$%&'*+\\-.^_`|~0-9A-Za-z]{1,64}$");
    if (header.is_null()) return std::nullopt;
    if (!header.is_string() || !std::regex_match(header.get<std::string>(), kToken)) {
        throw Rejected("header はヘッダ名 (RFC 7230 token、1〜64 文字) か null (外す)");
    }
    return header.get<std::string>();
}

AccessApp select_token_header_app(const std::vector<AccessApp>& apps, const std::string& hostname) {
    const std::string wanted = host(hostname);
    std::vector<AccessApp> matches;
    bool with_path = false;
    for (const auto& app : apps) {
        const std::string domain = host(app.domain);
        if (domain == wanted && app.type == "self_hosted") matches.push_back(app);
        with_path = with_path || domain.starts_with(wanted + "/");
    }
    if (matches.size() == 1) return matches[0];
    const std::string named = "\"" + wanted + "\"";
    if (!matches.empty()) throw Rejected(named + " と domain が一致する self-hosted アプリが " + std::to_string(matches.size()) + " 件あり、どれか決められない");
    if (with_path) throw Rejected(named + " にはパス付きドメインの Access アプリしか無い (ホスト全体のアプリだけを扱う)");
    throw Rejected(named + " と domain が一致する self-hosted の Access アプリが無い");
}

std::optional<std::string> token_header_of(const Json& app) {
    const auto value = fields::text(app, kTokenHeader);
    return value && !value->empty() ? value : std::nullopt;
}

Json with_token_header(const Json& app, const std::optional<std::string>& header) {
    Json out = app;
    // Cloudflare's own; the audience is not sent back either.
    for (const char* key : {"id", "uid", "aud", "created_at", "updated_at", kTokenHeader}) out.erase(key);
    if (const auto policies = out.find("policies"); policies != out.end() && policies->is_array()) {
        // By reference only: with its contents a reusable policy could be taken for a change of it.
        for (Json& policy : *policies) {
            const auto id = fields::text(policy, "id");
            if (!id) continue;
            Json reference = Json{{"id", *id}};
            if (policy.contains("precedence") && policy["precedence"].is_number()) reference["precedence"] = policy["precedence"];
            policy = std::move(reference);
        }
    }
    if (header) out[kTokenHeader] = *header;
    return out;
}

} // namespace excubitor::cf_tunnel
