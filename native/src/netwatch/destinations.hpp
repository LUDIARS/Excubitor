// Domain: network-watch
// @spec Network watch (通信監視)
// Where this machine talks to, one entry an address (src/netwatch/destination-store.ts, dns-answer-cache.ts,
// observation-ingest.ts, locality.ts, suspicion.ts). Being abroad is no reason for suspicion; an address nobody looked up
// by name and an unusual port are. The judgement is shown, nothing is stopped by it.
#pragma once

#include "common/recent_map.hpp"
#include "netwatch/address.hpp"
#include "netwatch/observation.hpp"

#include <set>
#include <string>
#include <vector>

namespace excubitor::netwatch {

struct TrafficOwner {
    long long pid = 0;
    std::optional<std::string> name;
    /** The catalog code when Excubitor started it (or its parent). */
    std::optional<std::string> service;
};

struct Destination {
    std::string remote;
    Scope scope = Scope::public_net;
    std::optional<std::string> country;
    /** foreign, domestic, local or unknown */
    std::string locality;
    /** Newest first, like ports and owners. */
    std::vector<std::string> domains;
    std::vector<int> ports;
    std::vector<std::string> kinds;
    long long first_seen_ms = 0;
    long long last_seen_ms = 0;
    long long packets = 0;
    std::vector<TrafficOwner> owners;
};

/** classifyLocality: a public address without a country stays unknown. */
std::string locality_of(Scope scope, const std::optional<std::string>& country, const std::string& home_country);

/** The addresses DNS answers named; nobody is asked. */
class DnsNames {
public:
    DnsNames(std::size_t most, long long ttl_ms) : most_(most), ttl_ms_(ttl_ms) {}
    void record(const DnsAnswer& answer, long long at_ms);
    [[nodiscard]] std::vector<std::string> names_of(const std::string& address, long long now_ms) const;

private:
    struct Entry {
        std::vector<std::string> names;
        long long seen_ms = 0;
    };
    std::size_t most_;
    long long ttl_ms_;
    RecentMap<Entry> entries_;
};

class Destinations {
public:
    Destinations(std::size_t most, std::string home_country, long long dns_ttl_ms);

    void set_home_country(const std::string& country);
    /** The destination, or null when the packet names no address. */
    const Destination* apply(const Observation& observation);
    /** From the DNS filter. */
    void record_dns(const DnsAnswer& answer, long long at_ms) { dns_.record(answer, at_ms); }
    void add_owner(const std::string& remote, const TrafficOwner& owner);
    /** Newest first. */
    [[nodiscard]] std::vector<Destination> list() const;

    /** Packets to public addresses since the last start, and those without a country (no GeoIP database?). */
    long long public_observed = 0;
    long long public_without_country = 0;

private:
    std::size_t most_;
    std::string home_country_;
    DnsNames dns_;
    RecentMap<Destination> entries_;
};

struct SuspicionPolicy {
    std::set<int> allowed_ports;
    /** With what is under them. */
    std::vector<std::string> trusted_domains;
};

struct AssessedDestination {
    Destination destination;
    /** The services, when only services talked to it. */
    std::vector<std::string> services;
    /** direct-ip, unusual-port */
    std::vector<std::string> reasons;
};
AssessedDestination assess(Destination destination, const SuspicionPolicy& policy);

} // namespace excubitor::netwatch
