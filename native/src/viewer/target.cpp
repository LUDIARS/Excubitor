// Domain: viewer
#include "viewer/target.hpp"

#include "common/json_fields.hpp"
#include "process/port_rules.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <cctype>

namespace excubitor::viewer {
namespace {

constexpr const char* kNoEntrance = "Web入口が未登録";
constexpr const char* kNoPage = "Web画面ではありません";

bool is_word(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'; }

/** One of the names, alone or followed by '-'. */
bool is_of(const std::string& identity, std::initializer_list<const char*> projects) {
    const std::string lower = lapilli::text::ascii_lower(identity);
    return std::any_of(projects.begin(), projects.end(), [&lower](const std::string project) { return lower == project || lower.starts_with(project + "-"); });
}

bool wants_corpus(const Json& service, const std::map<std::string, bool>& corpus) {
    const auto pref = corpus.find(fields::text_or_empty(service, "code"));
    if (fields::is_true(service, "uses_corpus") || (pref != corpus.end() && pref->second)) return true;
    const Json& needed = fields::list(service, "depends_on");
    if (std::find(needed.begin(), needed.end(), "corpus") != needed.end()) return true;
    const Json* env = fields::member(service, "env");
    if (env == nullptr || !env->is_object()) return false;
    for (const auto& [name, value] : env->items()) {
        if (name.starts_with("CORPUS_")) return true;
    }
    return false;
}

std::optional<double> shown_port(const Json& service) {
    const auto port = fields::number(service, "frontend_port");
    return port ? port : fields::number(service, "port");
}

std::optional<std::string> exclusion(const Json& service, const std::map<std::string, bool>& corpus) {
    const std::string code = fields::text_or_empty(service, "code");
    const std::string identity = fields::text(service, "project_code").value_or(code);
    const Json* viewer = fields::member(service, "viewer");
    const auto viewer_flag = [viewer](const char* key) { return viewer != nullptr && fields::is_true(*viewer, key); };
    if (fields::is_true(service, "disabled")) return "Viewer対象外";
    const std::string lower = lapilli::text::ascii_lower(identity);
    if (lower == "excubitor" || lower == "ex" || code == "excubitor") return "Ex自身はMonitorから操作";
    const auto loopback = {"actio", "interpres", "ludellus", "manus"};
    if (viewer_flag("loopback_required") || is_of(identity, loopback) || is_of(code, loopback)) return "ループバック接続が必要";
    const auto hubs = {"corpus", "glab"};
    if (is_of(identity, hubs) || is_of(code, hubs) || wants_corpus(service, corpus)) return "Corpus系";
    const std::string tier = fields::text_or_empty(service, "tier");
    if (fields::text_or_empty(service, "runtime") == "app" || tier == "local-app" || tier == "infra") return kNoPage;
    if (!is_code(code)) return "Viewerで使用できないサービスコード";
    const Json* health = fields::member(service, "health");
    const std::string component = fields::text_or_empty(service, "component");
    const auto pages = {"frontend", "web", "web-api", "server"};
    if (fields::text_or_empty(service, "frontend_url").empty() && fields::number(service, "frontend_port").value_or(0) == 0 &&
        (health == nullptr || fields::text_or_empty(*health, "type") != "http") && std::find(pages.begin(), pages.end(), component) == pages.end()) {
        return kNoEntrance;
    }
    if (!viewer_flag("enabled")) return "Viewer対象外";
    return std::nullopt;
}

/** Only a port of this machine that the catalog owns; an address in it never names another place to go to. */
std::optional<lapilli::url::Url> upstream_of(const Json& service) {
    const double port = shown_port(service).value_or(0);
    if (port < 1 || port > 65535) return std::nullopt;
    auto url = lapilli::url::parse("http://127.0.0.1:" + std::to_string(static_cast<int>(port)) + "/");
    const std::string shown = fields::text_or_empty(service, "frontend_url");
    if (!shown.empty()) {
        const auto declared = lapilli::url::parse(shown);
        if (!declared) return std::nullopt;
        const bool here = declared->hostname == "127.0.0.1" || declared->hostname == "localhost" || declared->hostname == "[::1]";
        if (here && declared->protocol == "http:" && declared->effective_port() == static_cast<int>(port)) url->pathname = declared->pathname;
    }
    return url;
}

std::string prefix_of(const std::string& code) { return "/viewer/apps/" + code; }

bool contains_escape(const std::string& path, std::initializer_list<const char*> escapes) {
    const std::string lower = lapilli::text::ascii_lower(path);
    return std::any_of(escapes.begin(), escapes.end(), [&lower](const char* escape) { return lower.find(escape) != std::string::npos; });
}

} // namespace

bool is_code(const std::string& code) {
    return !code.empty() && code.front() != '_' && code.front() != '-' && std::all_of(code.begin(), code.end(), is_word);
}

std::vector<Entry> viewer_entries(const Json& catalog, const std::map<std::string, bool>& corpus) {
    std::vector<Entry> entries;
    for (const Json& service : fields::list(catalog, "services")) {
        const std::string code = fields::text_or_empty(service, "code");
        if (!is_code(code)) continue;
        auto excluded = exclusion(service, corpus);
        if (!excluded && !upstream_of(service)) excluded = kNoEntrance;
        // Workers, native programs and databases have nothing to show.
        if (excluded == kNoEntrance || excluded == kNoPage) continue;
        const Json* viewer = fields::member(service, "viewer");
        const std::string path = viewer == nullptr ? "/" : fields::text(*viewer, "entry_path").value_or("/");
        entries.push_back({code, fields::text_or_empty(service, "name"), prefix_of(code) + path, std::move(excluded)});
    }
    return entries;
}

std::optional<Target> viewer_target(const Json& catalog, const std::map<std::string, bool>& corpus, const std::string& code) {
    const Json& services = fields::list(catalog, "services");
    const auto service = std::find_if(services.begin(), services.end(), [&code](const Json& candidate) { return fields::text_or_empty(candidate, "code") == code; });
    if (service == services.end() || exclusion(*service, corpus)) return std::nullopt;
    auto upstream = upstream_of(*service);
    if (!upstream) return std::nullopt;
    Target target{code, prefix_of(code), std::move(*upstream), {}};
    const std::string project = fields::text_or_empty(*service, "project_code");
    // The page and the API of one project may be two services; the browser never names a place itself.
    for (const Json& peer : services) {
        const std::string peer_code = fields::text_or_empty(peer, "code");
        if (peer_code != code && (project.empty() || fields::text_or_empty(peer, "project_code") != project)) continue;
        if (exclusion(peer, corpus) || !upstream_of(peer)) continue;
        for (const auto& managed : process::managed_ports_for_service(peer)) {
            if (static_cast<double>(managed.port) != shown_port(peer)) continue;
            for (const char* host : {"localhost", "127.0.0.1", "[::1]"}) {
                for (const char* scheme : {"http://", "ws://"}) {
                    const std::string origin = scheme + std::string(host) + ":" + std::to_string(managed.port);
                    const auto known = std::find_if(target.origins.begin(), target.origins.end(), [&origin](const auto& other) { return other.first == origin; });
                    if (known == target.origins.end()) target.origins.emplace_back(origin, prefix_of(peer_code));
                    else known->second = prefix_of(peer_code);
                }
            }
        }
    }
    return target;
}

std::string viewer_url(const std::string& value, const Target& target) {
    if (value.starts_with("/viewer/") || value.starts_with('#')) return value;
    if (value.starts_with('/') && !value.starts_with("//")) return target.prefix + value;
    // What is relative is found from the page itself.
    const std::string lower = lapilli::text::ascii_lower(value.substr(0, 8));
    if (!lower.starts_with("//") && !lower.starts_with("http://") && !lower.starts_with("https://") && !lower.starts_with("ws://") && !lower.starts_with("wss://")) return value;
    if (value.find_first_not_of('/', value.find("//")) == std::string::npos) return value;
    const auto url = lapilli::url::resolve(value, target.upstream);
    if (!url) return value;
    const std::string origin = url->origin();
    const auto known = std::find_if(target.origins.begin(), target.origins.end(), [&origin](const auto& other) { return other.first == origin; });
    return known == target.origins.end() ? value : known->second + url->pathname + url->search + url->hash;
}

std::optional<std::string> upstream_path(const std::string& request_target, const Target& target) {
    if (!request_target.starts_with('/')) return std::nullopt;
    const auto request = lapilli::url::parse("http://viewer.invalid" + request_target);
    if (!request || request->hostname != "viewer.invalid" || !request->pathname.starts_with(target.prefix + "/")) return std::nullopt;
    const std::string path = request->pathname.substr(target.prefix.size());
    if (contains_escape(path, {"%2f", "%5c", "%00"}) || path.find('\\') != std::string::npos) return std::nullopt;
    std::string base = target.upstream.pathname;
    if (base.ends_with('/')) base.pop_back();
    // An absolute reference of the service has its base path already.
    const bool complete = !base.empty() && (path == base || path.starts_with(base + "/"));
    return (complete ? path : base + path) + request->search;
}

} // namespace excubitor::viewer
