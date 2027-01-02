// Domain: service-startup
// Stage 3b: listener parsers and grouping (transcribed from src/scanner/ports.test.ts) and the
// process identity probes against this process and a pid that cannot exist.
#include "lapilli/test/check.hpp"

#include "process/identity.hpp"
#include "process/listeners.hpp"

#include <chrono>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace pr = excubitor::process;

namespace {

std::string describe(const std::vector<pr::RawListener>& rows) {
    std::string out;
    for (const auto& row : rows) {
        out += std::to_string(row.port) + "/" + std::to_string(row.pid) + "/" + row.address + ";";
    }
    return out;
}

long long self_pid() {
#ifdef _WIN32
    return static_cast<long long>(GetCurrentProcessId());
#else
    return static_cast<long long>(getpid());
#endif
}

pr::EpochMs now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

} // namespace

LAPILLI_TEST("parse_netstat keeps LISTENING TCP rows with port, pid and address") {
    const std::string out =
        "  Proto  Local Address          Foreign Address        State           PID\r\n"
        "  TCP    0.0.0.0:17332          0.0.0.0:0              LISTENING       1234\r\n"
        "  TCP    127.0.0.1:5180         0.0.0.0:0              LISTENING       5678\r\n"
        "  TCP    127.0.0.1:5180         127.0.0.1:50000        ESTABLISHED     9999\r\n"
        "  UDP    0.0.0.0:53             *:*                                    111";
    LAPILLI_CHECK_EQ(describe(pr::parse_netstat(out)), std::string("17332/1234/0.0.0.0;5180/5678/127.0.0.1;"));
    LAPILLI_CHECK_EQ(describe(pr::parse_netstat("  TCP    [::]:8080              [::]:0                 LISTENING       42")),
                     std::string("8080/42/::;"));
    const std::string tailscale =
        "  TCP    100.64.0.10:17861   0.0.0.0:0              LISTENING       7532\r\n"
        "  TCP    [fd7a:115c:a1e0::10]:17861  [::]:0                 LISTENING       7532\r\n"
        "  TCP    127.0.0.1:17861        0.0.0.0:0              LISTENING       900";
    LAPILLI_CHECK_EQ(describe(pr::parse_netstat(tailscale)),
                     std::string("17861/7532/100.64.0.10;17861/7532/fd7a:115c:a1e0::10;17861/900/127.0.0.1;"));
}

LAPILLI_TEST("parse_ss, parse_lsof_listen and parse_ps_pid_comm read the POSIX outputs") {
    LAPILLI_CHECK_EQ(describe(pr::parse_ss("LISTEN 0 511 0.0.0.0:17332 0.0.0.0:* users:((\"node\",pid=4321,fd=20))")),
                     std::string("17332/4321/0.0.0.0;"));
    LAPILLI_CHECK_EQ(describe(pr::parse_ss("LISTEN 0 511 *:3000 *:*")), std::string("3000/-1/*;"));
    LAPILLI_CHECK_EQ(describe(pr::parse_lsof_listen("p22757\nf34\nn127.0.0.1:17332\np87026\nf27\nn127.0.0.1:8084\nn[::1]:8084")),
                     std::string("17332/22757/127.0.0.1;8084/87026/127.0.0.1;8084/87026/::1;"));
    LAPILLI_CHECK_EQ(describe(pr::parse_lsof_listen("p42\nn*:3000")), std::string("3000/42/*;"));
    LAPILLI_CHECK_EQ(describe(pr::parse_lsof_listen("p42\nn/var/run/some.sock")), std::string(""));
    const auto names = pr::parse_ps_pid_comm(
        "  22757 /opt/homebrew/Cellar/node@22/22.22.3/bin/node\n"
        "  87026 node\n"
        "    123 /Applications/Google Chrome.app/Contents/MacOS/Google Chrome");
    LAPILLI_CHECK_EQ(names.at(22757), std::string("node"));
    LAPILLI_CHECK_EQ(names.at(87026), std::string("node"));
    LAPILLI_CHECK_EQ(names.at(123), std::string("Google Chrome"));
}

LAPILLI_TEST("group_listeners groups by port with pids in first-seen order and keeps bindings") {
    const std::map<long long, std::string> names{{7532, "tailscaled.exe"}, {900, "node.exe"}};
    const auto grouped = pr::group_listeners(
        {{17861, 7532, "100.64.0.10"}, {17861, 900, "127.0.0.1"}, {3000, -1, "*"}}, names);
    LAPILLI_CHECK_EQ(grouped.size(), std::size_t{2});
    LAPILLI_CHECK_EQ(grouped[0].port, 3000);
    LAPILLI_CHECK(grouped[0].pids.empty());
    LAPILLI_CHECK(grouped[0].process_names.empty());
    LAPILLI_CHECK_EQ(grouped[0].bindings.size(), std::size_t{1});
    LAPILLI_CHECK(!grouped[0].bindings[0].process_name.has_value());
    LAPILLI_CHECK_EQ(grouped[1].port, 17861);
    LAPILLI_CHECK(grouped[1].pids == (std::vector<long long>{7532, 900}));
    LAPILLI_CHECK(grouped[1].process_names == (std::vector<std::string>{"tailscaled.exe", "node.exe"}));
    LAPILLI_CHECK_EQ(grouped[1].bindings[1].process_name.value_or(""), std::string("node.exe"));
}

LAPILLI_TEST("this process is alive with a start time in the past that matches itself") {
    const long long pid = self_pid();
    LAPILLI_CHECK(pr::is_pid_alive(pid));
    const pr::StartProbe probe = pr::probe_start_time(pid);
    LAPILLI_CHECK(probe.kind == pr::StartProbe::Kind::started_at);
    LAPILLI_CHECK(probe.started_at <= now_ms());
    LAPILLI_CHECK(probe.started_at > now_ms() - 10LL * 60 * 1000);
    const auto identity = pr::read_identity(pid);
    LAPILLI_CHECK(identity.has_value());
    LAPILLI_CHECK(pr::check_identity(pid, probe.started_at).result == pr::IdentityCheck::Result::ok);
    LAPILLI_CHECK(pr::check_identity(pid, probe.started_at - 60000).result == pr::IdentityCheck::Result::recycled);
}

LAPILLI_TEST("a pid that cannot exist reads as exited") {
    const long long pid = 0x7ffffff0LL;
    LAPILLI_CHECK(!pr::is_pid_alive(pid));
    LAPILLI_CHECK(pr::probe_start_time(pid).kind == pr::StartProbe::Kind::exited);
    LAPILLI_CHECK(pr::check_identity(pid, now_ms()).result == pr::IdentityCheck::Result::exited);
    LAPILLI_CHECK(!pr::read_identity(pid).has_value());
}

LAPILLI_TEST("list_listeners runs against the OS and returns sorted ports") {
    const auto listeners = pr::list_listeners();
    for (std::size_t i = 1; i < listeners.size(); ++i) {
        LAPILLI_CHECK(listeners[i - 1].port < listeners[i].port);
    }
}
