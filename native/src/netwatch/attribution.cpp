// Domain: network-watch
// @spec Network watch (通信監視)
#include "netwatch/attribution.hpp"

#include <lapilli/js_math.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <regex>
#include <set>
#include <sstream>

namespace excubitor::netwatch {
namespace {

struct Endpoint {
    std::string address;
    int port = 0;
};

/** "1.2.3.4:443", "[2001:db8::1%12]:443"; nullopt for "*:*" and port 0. */
std::optional<Endpoint> split_endpoint(const std::string& text) {
    static const std::regex kBracketed("^\\[([^\\]]+)\\]:(\\d+)$");
    static const std::regex kPlain("^([^:]+):(\\d+)$");
    std::smatch match;
    if (!std::regex_match(text, match, kBracketed) && !std::regex_match(text, match, kPlain)) return std::nullopt;
    const double port = lapilli::js_math::js_to_number(match[2].str());
    if (port <= 0 || port > 65535) return std::nullopt;
    const std::string address = match[1].str();
    return Endpoint{lapilli::text::ascii_lower(address.substr(0, address.find('%'))), static_cast<int>(port)};
}

} // namespace

std::vector<Connection> parse_netstat(const std::string& text) {
    std::vector<Connection> out;
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
        std::istringstream words(line);
        std::vector<std::string> cols;
        for (std::string word; words >> word;) cols.push_back(word);
        if (cols.empty()) continue;
        // TCP: kind, own end, other end, state, pid; UDP has no state.
        const std::string kind = lapilli::text::ascii_upper(cols[0]);
        if (cols.size() != (kind == "TCP" ? 5u : kind == "UDP" ? 4u : 0u)) continue;
        const double pid = lapilli::js_math::js_to_number(cols.back());
        const auto local = split_endpoint(cols[1]);
        if (!local || !lapilli::js_math::js_is_integer(pid) || pid <= 0) continue;
        Connection connection{kind == "TCP" ? "tcp" : "udp", local->port, std::nullopt, static_cast<long long>(pid)};
        const auto remote = kind == "TCP" ? split_endpoint(cols[2]) : std::nullopt;
        if (remote && remote->address != "0.0.0.0" && remote->address != "::" && remote->address != "*") connection.remote = remote->address;
        out.push_back(std::move(connection));
    }
    return out;
}

ConnectionTable::ConnectionTable(std::vector<Connection> connections) {
    for (auto& connection : connections) {
        const auto key = std::pair(connection.transport, connection.local_port);
        by_port_[key].push_back(std::move(connection));
    }
}

std::optional<long long> ConnectionTable::owner_of(const LocalEndpoint& local, const std::string& remote) const {
    const auto found = by_port_.find({local.transport, local.port});
    if (found == by_port_.end()) return std::nullopt;
    const std::string wanted = lapilli::text::ascii_lower(remote);
    std::set<long long> pids;
    for (const auto& connection : found->second) {
        if (connection.remote == wanted) return connection.pid;
        pids.insert(connection.pid);
    }
    return pids.size() == 1 ? std::optional(*pids.begin()) : std::nullopt;
}

OwnerResolver::OwnerResolver(const std::vector<ProcessRow>& processes, const std::vector<ServiceRoot>& roots) {
    for (const auto& row : processes) rows_[row.pid] = row;
    for (const auto& root : roots) roots_[root.pid] = root.code;
}

TrafficOwner OwnerResolver::resolve(long long pid) const {
    constexpr int kMostAncestors = 64;
    TrafficOwner owner{pid, std::nullopt, std::nullopt};
    if (const auto row = rows_.find(pid); row != rows_.end()) owner.name = row->second.name;
    std::set<long long> visited;
    for (long long current = pid; visited.size() < kMostAncestors && visited.insert(current).second;) {
        if (const auto root = roots_.find(current); root != roots_.end()) {
            owner.service = root->second;
            break;
        }
        const auto row = rows_.find(current);
        if (row == rows_.end()) break;
        current = row->second.parent;
    }
    return owner;
}

bool OwnerAttribution::attribute(Destinations& destinations, const std::string& remote, const LocalEndpoint& local) {
    const auto pid = table_ && resolver_ ? table_->owner_of(local, remote) : std::nullopt;
    if (!pid) return false;
    destinations.add_owner(remote, resolver_->resolve(*pid));
    ++attributed;
    return true;
}

void OwnerAttribution::observe(Destinations& destinations, const std::string& remote, const LocalEndpoint& local, long long now_ms) {
    if (attribute(destinations, remote, local)) return;
    waiting_.push_back({remote, local, now_ms + wait_ms_});
    if (waiting_.size() > most_) {
        expired += static_cast<long long>(waiting_.size() - most_);
        waiting_.erase(waiting_.begin(), waiting_.end() - static_cast<std::ptrdiff_t>(most_));
    }
}

void OwnerAttribution::refresh(Destinations& destinations, ConnectionTable table, OwnerResolver resolver, long long now_ms) {
    table_ = std::move(table);
    resolver_ = std::move(resolver);
    std::vector<Lookup> again;
    again.swap(waiting_);
    for (auto& lookup : again) {
        if (attribute(destinations, lookup.remote, lookup.local)) continue;
        if (lookup.expires_ms <= now_ms) ++expired;
        else waiting_.push_back(std::move(lookup));
    }
}

void OwnerAttribution::reset() {
    table_.reset();
    resolver_.reset();
    waiting_.clear();
}

} // namespace excubitor::netwatch
