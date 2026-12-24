// Domain: intrusion
// @spec Public ingress intrusion monitoring
#include "intrusion/detection.hpp"

#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <stdexcept>
#include <string_view>

namespace excubitor::intrusion {
namespace {

using lapilli::text::ascii_lower;

constexpr long long kWindowMs = 60000;
constexpr std::size_t kMostClients = 10000;

bool is_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

bool has_escape(const std::string& text) {
    for (std::size_t i = 0; i + 2 < text.size(); ++i) {
        if (text[i] == '%' && is_hex(text[i + 1]) && is_hex(text[i + 2])) return true;
    }
    return false;
}

bool is_country(const std::string& text) {
    return text.size() == 2 && std::all_of(text.begin(), text.end(), [](char c) { return c >= 'A' && c <= 'Z'; });
}

bool ends_segment(std::string_view rest, std::string_view more = "/") { return rest.empty() || more.find(rest.front()) != std::string_view::npos; }

/** ".." between separators, a zero byte, .env and .git, /etc/passwd and /proc/self/environ. Lower case. */
bool is_exploit(const std::string& path) {
    if (path.find('\0') != std::string::npos) return true;
    const std::string_view text(path);
    for (std::size_t i = 0; i <= text.size(); ++i) {
        const bool after_slash = i == 0 || text[i - 1] == '/';
        const bool after_separator = after_slash || text[i - 1] == '\\';
        const std::string_view rest = text.substr(i);
        if (after_separator && rest.starts_with("..") && ends_segment(rest.substr(2), "/\\")) return true;
        if (after_slash && rest.starts_with(".env") && ends_segment(rest.substr(4), "/.")) return true;
        if (after_slash && rest.starts_with(".git") && ends_segment(rest.substr(4))) return true;
        for (const std::string_view file : {std::string_view("/etc/passwd"), std::string_view("/proc/self/environ")}) {
            if (rest.starts_with(file) && ends_segment(rest.substr(file.size()))) return true;
        }
    }
    return false;
}

} // namespace

std::optional<std::string> decode_path(const std::string& path) {
    auto decoded = lapilli::url::decode_uri_component(path);
    for (int round = 0; decoded && round < 2 && has_escape(*decoded); ++round) decoded = lapilli::url::decode_uri_component(*decoded);
    return decoded;
}

bool under_prefix(const std::vector<std::string>& prefixes, const std::string& decoded) {
    return std::any_of(prefixes.begin(), prefixes.end(), [&decoded](const std::string& prefix) {
        return decoded.starts_with(prefix) && (decoded.size() == prefix.size() || decoded[prefix.size()] == '/');
    });
}

std::vector<netwatch::CidrRange> compile_ranges(const std::vector<std::string>& cidrs) {
    std::vector<netwatch::CidrRange> out;
    for (const std::string& cidr : cidrs) {
        auto range = netwatch::parse_cidr(cidr);
        if (!range) throw std::runtime_error("invalid foreign-country source CIDR: " + cidr);
        out.push_back(std::move(*range));
    }
    return out;
}

bool in_ranges(const std::vector<netwatch::CidrRange>& ranges, const std::string& address) {
    if (netwatch::ip_family(address) == 0) return false;
    const auto one = netwatch::parse_cidr(address);
    return one && std::any_of(ranges.begin(), ranges.end(), [&one](const netwatch::CidrRange& range) { return netwatch::overlaps(range, *one); });
}

std::string forwarded_reason(const std::vector<std::string>& allowed_countries, const Access& access) {
    const bool allowed = std::find(allowed_countries.begin(), allowed_countries.end(), access.country) != allowed_countries.end();
    return allowed ? "none" : "foreign_country_exempt";
}

std::string route_category(const std::string& path) {
    const std::string text = ascii_lower(path);
    for (const char* kind : {".css", ".js", ".png", ".jpg", ".jpeg", ".svg", ".woff", ".woff2", ".ico"}) {
        for (std::size_t at = text.find(kind); at != std::string::npos; at = text.find(kind, at + 1)) {
            if (ends_segment(std::string_view(text).substr(at + std::string_view(kind).size()), "?")) return "static";
        }
    }
    if (path == "/") return "root";
    for (const std::string_view prefix : {std::string_view("/api"), std::string_view("/graphql")}) {
        if (text.starts_with(prefix) && ends_segment(std::string_view(text).substr(prefix.size()))) return "api";
    }
    return "other";
}

std::string country_label(const std::string& country) { return is_country(country) || country == "T1" ? country : "unknown"; }

Detector::Detector(const Config& config)
    : allowed_countries_(config.allowed_countries),
      requests_per_minute_(config.requests_per_minute),
      auth_failures_per_minute_(config.auth_failures_per_minute) {}

std::optional<std::string> Detector::inspect(const Access& access, bool own_policy) {
    if (netwatch::ip_family(access.client_ip) == 0) return "invalid_identity";
    const auto path = decode_path(access.path);
    const bool exempt = path && ((access.foreign_header && under_prefix(access.foreign_paths, *path)) ||
                                 (access.source_matched && under_prefix(access.source_paths, *path)));
    if (!is_country(access.country) || access.country == "XX") {
        if (access.country == "T1") return "foreign_country";  // Tor is never let in.
        if (!exempt) return "unknown_country";
    } else if (!exempt && std::find(allowed_countries_.begin(), allowed_countries_.end(), access.country) == allowed_countries_.end()) {
        return "foreign_country";
    }
    if (!path || is_exploit(ascii_lower(*path))) return "exploit_path";
    if (own_policy) return std::nullopt;
    Counter* count = counter(access, access.at);
    if (count == nullptr) return "capacity_exceeded";
    return ++count->requests >= requests_per_minute_ ? std::optional<std::string>("request_burst") : std::nullopt;
}

std::optional<std::string> Detector::response(const Access& access, long long at, int status) {
    if (status != 401 && status != 403) return std::nullopt;
    Counter* count = counter(access, at);
    if (count == nullptr) return "capacity_exceeded";
    return ++count->failures >= auth_failures_per_minute_ ? std::optional<std::string>("authentication_burst") : std::nullopt;
}

Detector::Counter* Detector::counter(const Access& access, long long at) {
    const std::string key = access.service + "\n" + access.client_ip;
    const auto found = clients_.find(key);
    if (found != clients_.end() && at - found->second.start < kWindowMs) return &found->second;
    const bool known = found != clients_.end();
    if (clients_.size() >= kMostClients) {
        std::erase_if(clients_, [at](const auto& entry) { return at - entry.second.start >= kWindowMs; });
        if (!known && clients_.size() >= kMostClients) return nullptr;
    }
    return &(clients_[key] = Counter{at, 0, 0});
}

} // namespace excubitor::intrusion
