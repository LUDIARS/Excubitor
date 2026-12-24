// Domain: network-watch
// @spec Network watch (通信監視)
#include "netwatch/destinations.hpp"

#include <lapilli/text.hpp>

#include <algorithm>

namespace excubitor::netwatch {
namespace {

constexpr std::size_t kNamesPerAddress = 5;
/** The DNS table keeps more addresses than there are destinations: many answers are never used. */
constexpr std::size_t kDnsPerDestination = 4;
constexpr std::size_t kDomains = 8;
constexpr std::size_t kPorts = 8;
constexpr std::size_t kOwners = 4;

template <typename Value>
void prepend(std::vector<Value>& values, const std::vector<Value>& incoming, std::size_t most) {
    std::vector<Value> merged = incoming;
    for (auto& value : values) {
        if (std::find(incoming.begin(), incoming.end(), value) == incoming.end()) merged.push_back(std::move(value));
    }
    if (merged.size() > most) merged.resize(most);
    values = std::move(merged);
}

bool is_trusted(const std::vector<std::string>& domains, const std::vector<std::string>& trusted) {
    return std::any_of(domains.begin(), domains.end(), [&](const std::string& domain) {
        return std::any_of(trusted.begin(), trusted.end(), [&](const std::string& base) { return domain == base || domain.ends_with("." + base); });
    });
}

std::vector<std::string> service_codes(const std::vector<TrafficOwner>& owners) {
    std::vector<std::string> codes;
    for (const auto& owner : owners) {
        if (!owner.service) return {};
        if (std::find(codes.begin(), codes.end(), *owner.service) == codes.end()) codes.push_back(*owner.service);
    }
    return codes;
}

std::vector<std::string> reasons_for(const Destination& destination, const SuspicionPolicy& policy) {
    if (destination.scope != Scope::public_net) return {};
    // Known from DNS answers only: the DNS server itself.
    if (std::all_of(destination.kinds.begin(), destination.kinds.end(), [](const std::string& kind) { return kind == "dns"; })) return {};
    if (is_trusted(destination.domains, policy.trusted_domains)) return {};
    std::vector<std::string> reasons;
    if (destination.domains.empty()) reasons.emplace_back("direct-ip");
    if (std::any_of(destination.ports.begin(), destination.ports.end(), [&policy](int port) { return !policy.allowed_ports.contains(port); })) {
        reasons.emplace_back("unusual-port");
    }
    return reasons;
}

} // namespace

std::string locality_of(Scope scope, const std::optional<std::string>& country, const std::string& home_country) {
    if (scope != Scope::public_net) return "local";
    if (!country) return "unknown";
    return *country == home_country ? "domestic" : "foreign";
}

void DnsNames::record(const DnsAnswer& answer, long long at_ms) {
    for (const auto& address : answer.addresses) {
        const std::string key = lapilli::text::ascii_lower(address);
        const Entry* known = entries_.find(key);
        Entry entry{known == nullptr ? std::vector<std::string>{} : known->names, at_ms};
        prepend(entry.names, {answer.name}, kNamesPerAddress);
        entries_.put(key, std::move(entry));
    }
    entries_.keep_newest(most_);
}

std::vector<std::string> DnsNames::names_of(const std::string& address, long long now_ms) const {
    const Entry* entry = entries_.find(lapilli::text::ascii_lower(address));
    return entry == nullptr || now_ms - entry->seen_ms > ttl_ms_ ? std::vector<std::string>{} : entry->names;
}

Destinations::Destinations(std::size_t most, std::string home_country, long long dns_ttl_ms)
    : most_(most), home_country_(std::move(home_country)), dns_(most * kDnsPerDestination, dns_ttl_ms) {}

void Destinations::set_home_country(const std::string& country) {
    if (country == home_country_) return;
    home_country_ = country;
    for (auto& [remote, entry] : entries_.entries()) entry.locality = locality_of(entry.scope, entry.country, country);
}

const Destination* Destinations::apply(const Observation& seen) {
    if (seen.dns) dns_.record(*seen.dns, seen.at_ms);
    const std::string key = lapilli::text::ascii_lower(seen.remote);
    const auto scope = address_scope(key);
    if (!scope) return nullptr;
    std::vector<std::string> domains;
    if (seen.server_name) domains = {*seen.server_name};
    else if (seen.kind != "dns") domains = dns_.names_of(seen.remote, seen.at_ms);

    const Destination* known = entries_.find(key);
    Destination next;
    if (known != nullptr) next = *known;
    else next.first_seen_ms = next.last_seen_ms = seen.at_ms;
    next.remote = key;
    next.scope = *scope;
    // A country once known stays: DNS answers, for one, come without it.
    if (seen.country) next.country = seen.country;
    next.locality = locality_of(*scope, next.country, home_country_);
    prepend(next.domains, domains, kDomains);
    if (seen.port) prepend(next.ports, {*seen.port}, kPorts);
    if (std::find(next.kinds.begin(), next.kinds.end(), seen.kind) == next.kinds.end()) next.kinds.push_back(seen.kind);
    next.first_seen_ms = std::min(next.first_seen_ms, seen.at_ms);
    next.last_seen_ms = std::max(next.last_seen_ms, seen.at_ms);
    ++next.packets;
    const Destination& stored = entries_.put(key, std::move(next));
    entries_.keep_newest(most_);
    if (*scope == Scope::public_net) {
        ++public_observed;
        if (!seen.country) ++public_without_country;
    }
    return &stored;
}

void Destinations::add_owner(const std::string& remote, const TrafficOwner& owner) {
    Destination* destination = entries_.find(lapilli::text::ascii_lower(remote));
    if (destination == nullptr) return;
    auto& owners = destination->owners;
    std::erase_if(owners, [&owner](const TrafficOwner& known) { return known.pid == owner.pid; });
    owners.insert(owners.begin(), owner);
    if (owners.size() > kOwners) owners.resize(kOwners);
}

std::vector<Destination> Destinations::list() const {
    std::vector<Destination> out;
    out.reserve(entries_.size());
    for (const auto& [remote, entry] : entries_.entries()) out.push_back(entry);
    std::stable_sort(out.begin(), out.end(), [](const Destination& a, const Destination& b) { return a.last_seen_ms > b.last_seen_ms; });
    return out;
}

AssessedDestination assess(Destination destination, const SuspicionPolicy& policy) {
    AssessedDestination out;
    out.services = service_codes(destination.owners);
    if (out.services.empty()) out.reasons = reasons_for(destination, policy);
    out.destination = std::move(destination);
    return out;
}

} // namespace excubitor::netwatch
