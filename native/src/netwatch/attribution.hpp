// Domain: network-watch
// @spec Network watch (通信監視)
// Which process a packet belongs to (src/netwatch/connection-table.ts, owner-resolver.ts, owner-attribution.ts). The
// OS's connection table (`netstat -ano`) is read every few seconds; a packet whose connection is not in it waits
// for the next few readings and is then left without an owner. Nothing is guessed.
#pragma once

#include "netwatch/destinations.hpp"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::netwatch {

struct Connection {
    std::string transport;
    int local_port = 0;
    /** TCP with another side only. */
    std::optional<std::string> remote;
    long long pid = 0;
};
/** parseNetstat: by the shape of the columns, since the words are in Windows's language. */
std::vector<Connection> parse_netstat(const std::string& text);

class ConnectionTable {
public:
    explicit ConnectionTable(std::vector<Connection> connections);
    /** The process with this very connection, else the only one on that port. */
    [[nodiscard]] std::optional<long long> owner_of(const LocalEndpoint& local, const std::string& remote) const;

private:
    std::map<std::pair<std::string, int>, std::vector<Connection>> by_port_;
};

struct ProcessRow {
    long long pid = 0;
    long long parent = 0;
    std::optional<std::string> name;
};
struct ServiceRoot {
    std::string code;
    long long pid = 0;
};

class OwnerResolver {
public:
    OwnerResolver(const std::vector<ProcessRow>& processes, const std::vector<ServiceRoot>& roots);
    [[nodiscard]] TrafficOwner resolve(long long pid) const;

private:
    std::map<long long, ProcessRow> rows_;
    std::map<long long, std::string> roots_;
};

class OwnerAttribution {
public:
    OwnerAttribution(long long wait_ms, std::size_t most_waiting) : wait_ms_(wait_ms), most_(most_waiting) {}

    void observe(Destinations& destinations, const std::string& remote, const LocalEndpoint& local, long long now_ms);
    /** A new table: those that wait are looked up again. */
    void refresh(Destinations& destinations, ConnectionTable table, OwnerResolver resolver, long long now_ms);
    /** The table is no longer read: the old one says nothing. */
    void reset();

    long long attributed = 0;
    long long expired = 0;
    [[nodiscard]] std::size_t waiting() const { return waiting_.size(); }

private:
    struct Lookup {
        std::string remote;
        LocalEndpoint local;
        long long expires_ms = 0;
    };
    bool attribute(Destinations& destinations, const std::string& remote, const LocalEndpoint& local);

    long long wait_ms_;
    std::size_t most_;
    std::optional<ConnectionTable> table_;
    std::optional<OwnerResolver> resolver_;
    std::vector<Lookup> waiting_;
};

} // namespace excubitor::netwatch
