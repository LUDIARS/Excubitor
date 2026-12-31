// Domain: service-startup
#include "process/listeners.hpp"

#include "lapilli/process.hpp"

#include <algorithm>
#include <charconv>
#include <regex>
#include <set>
#include <sstream>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <tlhelp32.h>
#include <windows.h>
#endif

namespace excubitor::process {
namespace {

std::vector<std::string_view> lines_of(std::string_view text) {
    std::vector<std::string_view> lines;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        lines.push_back(line);
        start = end + 1;
    }
    return lines;
}

std::string_view trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    return text;
}

std::vector<std::string_view> columns(std::string_view line) {
    std::vector<std::string_view> out;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        const std::size_t start = i;
        while (i < line.size() && line[i] != ' ' && line[i] != '\t') ++i;
        if (i > start) out.push_back(line.substr(start, i - start));
    }
    return out;
}

/** Number(text) for a run of digits; nullopt otherwise. */
std::optional<long long> integer(std::string_view text) {
    if (text.empty() || text.front() == '-' || text.front() == '+') return std::nullopt;
    long long value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    return value;
}

/** splitLocal: "addr:port" -> {address without IPv6 brackets, port}. */
std::optional<std::pair<std::string, int>> split_local(std::string_view local) {
    const std::size_t colon = local.rfind(':');
    if (colon == std::string_view::npos || colon + 1 >= local.size()) return std::nullopt;
    const auto port = integer(local.substr(colon + 1));
    if (!port) return std::nullopt;
    std::string address(local.substr(0, colon));
    if (!address.empty() && address.front() == '[') address.erase(0, 1);
    if (!address.empty() && address.back() == ']') address.pop_back();
    return std::pair{address, static_cast<int>(*port)};
}

#ifndef _WIN32
std::string command_output(const std::vector<std::string>& argv, bool& ok) {
    lapilli::process::Spec spec;
    spec.argv = argv;
    spec.timeout = std::chrono::milliseconds(10000);
    const lapilli::process::Result result = lapilli::process::run(spec);
    ok = !result.spawn_error && !result.timed_out && result.exit_code == 0;
    return result.out;
}
#endif

#ifdef _WIN32
std::vector<RawListener> windows_listeners() {
    std::vector<RawListener> out;
    ULONG size = 0;
    if (GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0) !=
        ERROR_INSUFFICIENT_BUFFER) {
        return out;
    }
    std::vector<unsigned char> buffer;
    DWORD status = ERROR_INSUFFICIENT_BUFFER;
    for (int attempt = 0; attempt < 4 && status == ERROR_INSUFFICIENT_BUFFER; ++attempt) {
        buffer.resize(size);
        status = GetExtendedTcpTable(buffer.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0);
    }
    if (status != NO_ERROR) return out;
    const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buffer.data());
    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
        const MIB_TCPROW_OWNER_PID& row = table->table[i];
        in_addr address{};
        address.S_un.S_addr = row.dwLocalAddr;
        char text[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &address, text, sizeof text);
        out.push_back({static_cast<int>(ntohs(static_cast<u_short>(row.dwLocalPort))), static_cast<long long>(row.dwOwningPid),
                       text});
    }
    return out;
}

std::optional<std::map<long long, std::string>> windows_process_names() {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return std::nullopt;
    std::map<long long, std::string> names;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof entry;
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
        const int length = WideCharToMultiByte(CP_UTF8, 0, entry.szExeFile, -1, nullptr, 0, nullptr, nullptr);
        std::string name(length > 0 ? length - 1 : 0, '\0');
        if (length > 1) WideCharToMultiByte(CP_UTF8, 0, entry.szExeFile, -1, name.data(), length, nullptr, nullptr);
        if (!name.empty()) names[entry.th32ProcessID] = name;
    }
    CloseHandle(snapshot);
    return names;
}
#endif

} // namespace

std::vector<RawListener> parse_netstat(std::string_view text) {
    std::vector<RawListener> out;
    static const std::regex kListening("LISTENING", std::regex::icase);
    for (std::string_view raw : lines_of(text)) {
        const std::string_view line = trim(raw);
        if (line.substr(0, 3) != "TCP") continue;
        if (!std::regex_search(line.begin(), line.end(), kListening)) continue;
        const auto cols = columns(line);
        if (cols.size() < 2) continue;
        const auto local = split_local(cols[1]);
        const auto pid = integer(cols.back());
        if (!local || !pid) continue;
        out.push_back({local->second, *pid, local->first});
    }
    return out;
}

std::vector<RawListener> parse_ss(std::string_view text) {
    std::vector<RawListener> out;
    static const std::regex kPid("pid=(\\d+)");
    for (std::string_view raw : lines_of(text)) {
        const std::string_view line = trim(raw);
        if (line.empty()) continue;
        const auto cols = columns(line);
        if (cols.size() < 4) continue;
        const auto local = split_local(cols[3]);
        if (!local) continue;
        std::match_results<std::string_view::const_iterator> match;
        long long pid = -1;
        if (std::regex_search(line.begin(), line.end(), match, kPid)) pid = integer(match[1].str()).value_or(-1);
        out.push_back({local->second, pid, local->first});
    }
    return out;
}

std::vector<RawListener> parse_lsof_listen(std::string_view text) {
    std::vector<RawListener> out;
    long long pid = -1;
    for (std::string_view raw : lines_of(text)) {
        if (!raw.empty() && raw.front() == 'p') {
            // Number(""): 0, as Node.
            pid = raw.size() == 1 ? 0 : integer(raw.substr(1)).value_or(-1);
            continue;
        }
        if (raw.empty() || raw.front() != 'n') continue;
        const auto local = split_local(raw.substr(1));
        if (!local) continue;
        out.push_back({local->second, pid, local->first});
    }
    return out;
}

std::map<long long, std::string> parse_ps_pid_comm(std::string_view text) {
    std::map<long long, std::string> names;
    for (std::string_view raw : lines_of(text)) {
        const std::string_view line = trim(raw);
        const std::size_t space = line.find_first_of(" \t");
        if (space == std::string_view::npos) continue;
        const auto pid = integer(line.substr(0, space));
        const std::string_view comm = trim(line.substr(space));
        if (!pid || comm.empty()) continue;
        const std::size_t slash = comm.rfind('/');
        const std::string_view name = slash == std::string_view::npos ? comm : comm.substr(slash + 1);
        if (!name.empty()) names[*pid] = std::string(name);
    }
    return names;
}

#ifdef __linux__
std::optional<std::vector<RawListener>> checked_linux_listeners(int backend_port) {
    lapilli::process::Spec spec;
    spec.argv = {"/usr/bin/ss", "-ltnH"};
    spec.timeout = std::chrono::seconds(2);
    const auto result = lapilli::process::run(spec);
    if (result.spawn_error || result.timed_out || result.cancelled || result.output_overflow ||
        result.exit_code != 0 || !result.err.empty()) return std::nullopt;
    auto rows = parse_ss(result.out);
    size_t count = 0;
    for (const auto line : lines_of(result.out)) {
        const auto fields = columns(trim(line));
        if (fields.empty()) continue;
        if (fields.size() < 5 || fields.front() != "LISTEN") return std::nullopt;
        ++count;
    }
    if (count != rows.size()) return std::nullopt;
    bool self = false;
    for (const auto& row : rows) {
        if (row.address.empty() || row.port <= 0 || row.port > 65535) return std::nullopt;
        if (row.address == "127.0.0.1" && row.port == backend_port) self = true;
    }
    if (!self) return std::nullopt;
    return rows;
}
#endif

std::vector<RawListener> raw_listeners() {
#ifdef _WIN32
    return windows_listeners();
#else
    bool ok = false;
#ifdef __APPLE__
    const std::string out = command_output({"lsof", "-nP", "-iTCP", "-sTCP:LISTEN", "-Fpn"}, ok);
    return ok ? parse_lsof_listen(out) : std::vector<RawListener>{};
#else
    const std::string out = command_output({"ss", "-ltnH"}, ok);
    return ok ? parse_ss(out) : std::vector<RawListener>{};
#endif
#endif
}

std::optional<std::map<long long, std::string>> process_names() {
#ifdef _WIN32
    return windows_process_names();
#else
    bool ok = false;
    const std::string out = command_output({"ps", "-eo", "pid=,comm="}, ok);
    if (!ok) return std::nullopt;
    return parse_ps_pid_comm(out);
#endif
}

std::vector<PortListener> group_listeners(const std::vector<RawListener>& raw,
                                          const std::map<long long, std::string>& names) {
    std::map<int, PortListener> by_port;
    for (const RawListener& entry : raw) {
        PortListener& listener = by_port[entry.port];
        listener.port = entry.port;
        if (entry.pid > 0 && std::find(listener.pids.begin(), listener.pids.end(), entry.pid) == listener.pids.end()) {
            listener.pids.push_back(entry.pid);
        }
        PortBinding binding{entry.address, entry.pid, std::nullopt};
        const auto name = names.find(entry.pid);
        if (name != names.end()) binding.process_name = name->second;
        listener.bindings.push_back(binding);
    }
    std::vector<PortListener> out;
    for (auto& [port, listener] : by_port) {
        (void)port;
        for (long long pid : listener.pids) {
            const auto name = names.find(pid);
            if (name != names.end()) listener.process_names.push_back(name->second);
        }
        out.push_back(std::move(listener));
    }
    return out;
}

std::vector<PortListener> list_listeners() {
    const std::vector<RawListener> raw = raw_listeners();
    std::set<long long> pids;
    for (const RawListener& entry : raw) {
        if (entry.pid > 0) pids.insert(entry.pid);
    }
    std::map<long long, std::string> names;
    if (!pids.empty()) {
        if (const auto all = process_names()) {
            for (long long pid : pids) {
                const auto found = all->find(pid);
                if (found != all->end()) names[pid] = found->second;
            }
        }
    }
    return group_listeners(raw, names);
}

} // namespace excubitor::process
