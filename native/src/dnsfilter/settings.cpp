// Domain: dns-filter
// @spec DNS filter (DNS フィルタ)
#include "dnsfilter/settings.hpp"

#include "common/node_path.hpp"
#include "common/number_text.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <regex>
#include <stdexcept>

namespace excubitor::dnsfilter {
namespace {

using lapilli::Json;
using lapilli::text::js_trim;

constexpr const char* kListen = "EXCUBITOR_DNS_FILTER_LISTEN";
constexpr const char* kUpstream = "EXCUBITOR_DNS_FILTER_UPSTREAM";
constexpr const char* kOwnNetworks[] = {"127.0.0.0/8",   "10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16", "100.64.0.0/10",
                                        "169.254.0.0/16", "::1/128",    "fc00::/7",      "fe80::/10"};

std::vector<std::string> texts(const Json& list) {
    std::vector<std::string> out;
    for (const Json& item : list) out.push_back(item.get<std::string>());
    return out;
}

/** The error of `work` with the setting it came from in front. */
template <typename Work>
auto named(const std::string& name, const Work& work) {
    try {
        return work();
    } catch (const std::exception& error) {
        throw std::runtime_error(name + ": " + error.what());
    }
}

DomainSet domain_set(const std::string& name, const Json& list) {
    std::vector<std::string> domains;
    for (const auto& text : texts(list)) {
        auto read = read_domain(text);
        if (!read.refusal.empty()) throw std::runtime_error(name + ": " + text + ": " + read.refusal);
        domains.push_back(std::move(read.domain));
    }
    return DomainSet(std::move(domains));
}

std::vector<Endpoint> read_endpoints(const std::string& text) {
    std::vector<Endpoint> out;
    for (const auto& part : lapilli::text::split(text, ',')) {
        const std::string item = js_trim(part);
        if (item.empty()) continue;
        const Endpoint endpoint = read_endpoint(item);
        if (std::find(out.begin(), out.end(), endpoint) != out.end()) throw std::runtime_error(item + ": 重複している");
        if (endpoint.host == "0.0.0.0" || endpoint.host == "::") throw std::runtime_error(endpoint.text() + " は使えない (待ち受けるアドレスを指定する)");
        out.push_back(endpoint);
    }
    if (out.empty()) throw std::runtime_error("空");
    return out;
}

ServerSettings server_settings(const Json& config, const std::string& listen, const std::string& upstream) {
    ServerSettings out;
    out.listen = named(kListen, [&] { return read_endpoints(listen); });
    out.upstream = named(kUpstream, [&] { return read_endpoint(upstream); });
    if (std::find(out.listen.begin(), out.listen.end(), out.upstream) != out.listen.end()) {
        throw std::runtime_error(std::string(kUpstream) + ": 自分の待ち受け " + out.upstream.text() + " を上流にはできない");
    }
    out.upstream_timeout_ms = config.at("upstream_timeout_ms").get<int>();
    out.most_in_flight = config.at("max_in_flight").get<int>();
    out.query_log_size = config.at("query_log_size").get<std::size_t>();
    out.extra_clients = texts(config.at("allowed_clients"));
    (void)Clients(out.extra_clients);  // a range that cannot be read is told here
    return out;
}

} // namespace

std::string Endpoint::text() const { return (family == 6 ? "[" + host + "]" : host) + ":" + std::to_string(port); }

Endpoint read_endpoint(const std::string& input) {
    static const std::regex kBracketed("^\\[([^\\]]+)\\](?::(\\d+))?$");
    static const std::regex kPort("^\\d{1,5}$");
    const std::string text = js_trim(input);
    std::string host = text;
    std::optional<std::string> port;
    std::smatch match;
    if (std::regex_match(text, match, kBracketed)) {
        host = match[1].str();
        if (match[2].matched) port = match[2].str();
    } else if (const auto colon = text.rfind(':'); colon != std::string::npos && netwatch::ip_family(text) != 6) {
        host = text.substr(0, colon);
        port = text.substr(colon + 1);
    }
    Endpoint out;
    out.family = netwatch::ip_family(host);
    if (out.family == 0) throw std::runtime_error(text + ": IP アドレス (と :port) で書く (名前は使えない)");
    if (host.find('%') != std::string::npos) throw std::runtime_error(text + ": スコープ付きの IPv6 は使えない");
    if (port) out.port = std::regex_match(*port, kPort) ? require_integer<int>(*port) : 0;
    if (out.port < 1 || out.port > 65535) throw std::runtime_error(text + ": ポートが不正");
    out.host = lapilli::text::ascii_lower(host);
    return out;
}

Clients::Clients(const std::vector<std::string>& extra) {
    for (const char* text : kOwnNetworks) ranges_.push_back(*netwatch::parse_cidr(text));
    for (const auto& text : extra) {
        const auto range = netwatch::parse_cidr(text);
        if (!range) throw std::runtime_error("dns_filter.allowed_clients: アドレスとして読めない: " + text);
        ranges_.push_back(*range);
    }
}

bool Clients::allow(const std::string& address) const {
    // An IPv4 client of an IPv6 socket.
    const bool mapped = lapilli::text::ascii_lower(address).starts_with("::ffff:") && address.find('.') != std::string::npos;
    const auto single = netwatch::parse_cidr(mapped ? address.substr(7) : address);
    return single && std::any_of(ranges_.begin(), ranges_.end(), [&single](const netwatch::CidrRange& range) { return overlaps(*single, range); });
}

bool ServerSettings::same_server(const ServerSettings& other) const {
    return listen == other.listen && upstream == other.upstream && upstream_timeout_ms == other.upstream_timeout_ms &&
           most_in_flight == other.most_in_flight && extra_clients == other.extra_clients;
}

Settings resolve_settings(const Json& catalog, const env::Reader& env, const std::string& cwd) {
    const Json& config = catalog.at("dns_filter");
    Settings out;
    if (!config.at("enabled").get<bool>()) {
        out.disabled_reason = "dns_filter.enabled=false";
        return out;
    }
    RuleSettings rules;
    rules.file = node_path::resolve(cwd, config.at("rules_file").get<std::string>());
    rules.most = config.at("max_rules").get<std::size_t>();
    rules.max_ttl_ms = config.at("max_ttl_min").get<long long>() * 60000;
    rules.allowed = domain_set("dns_filter.allowed_domains", config.at("allowed_domains"));
    rules.blocked = domain_set("dns_filter.blocked_domains", config.at("blocked_domains"));
    if (config.at("block_doh").get<bool>()) rules.doh = DomainSet(known_doh_domains());
    out.rules = std::move(rules);
    const std::string listen = js_trim(env.get(kListen).value_or(""));
    const std::string upstream = js_trim(env.get(kUpstream).value_or(""));
    if (listen.empty()) out.disabled_reason = std::string("env ") + kListen + " が未設定 (この拠点では待ち受けない)";
    else if (upstream.empty()) out.disabled_reason = std::string("env ") + kUpstream + " が未設定 (上流を決めないと中継できない)";
    else out.server = server_settings(config, listen, upstream);
    return out;
}

} // namespace excubitor::dnsfilter
