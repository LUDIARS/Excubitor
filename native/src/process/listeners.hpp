// Domain: service-startup
// scanner/ports.ts listListeners: TCP ports in LISTEN, grouped by port with their pids, process
// names and bindings (address + pid). Windows reads the IPv4 TCP table and the process list
// through the API (what `netstat -ano -p TCP` and `tasklist` show, without starting them);
// Linux and macOS run the same `ss -ltnH` / `lsof` / `ps` as Node and parse them the same way.
#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::process {

struct RawListener {
    int port = 0;
    long long pid = -1;
    std::string address;
};

struct PortBinding {
    std::string address;
    long long pid = -1;
    std::optional<std::string> process_name;
};

struct PortListener {
    int port = 0;
    std::vector<long long> pids;
    std::vector<std::string> process_names;
    std::vector<PortBinding> bindings;
};

/** The OS's LISTEN rows (empty when the listing failed, as Node). */
std::vector<RawListener> raw_listeners();
#ifdef __linux__
// Fail on collection errors, malformed output or a missing backend listener.
std::optional<std::vector<RawListener>> checked_linux_listeners(int backend_port);
#endif
/** pid -> executable name ("node.exe"); nullopt when the listing failed. */
std::optional<std::map<long long, std::string>> process_names();
/** raw_listeners + process_names, grouped (listListeners). */
std::vector<PortListener> list_listeners();

/** groupListeners: by port (ascending), pids in first-seen order. */
std::vector<PortListener> group_listeners(const std::vector<RawListener>& raw,
                                          const std::map<long long, std::string>& names);

/** The parsers (pure, for the POSIX outputs and the tests). */
std::vector<RawListener> parse_netstat(std::string_view text);
std::vector<RawListener> parse_ss(std::string_view text);
std::vector<RawListener> parse_lsof_listen(std::string_view text);
std::map<long long, std::string> parse_ps_pid_comm(std::string_view text);

} // namespace excubitor::process
