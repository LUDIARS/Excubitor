// Domain: scanner
#include "monitor/process_table.hpp"

#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <charconv>
#include <chrono>
#include <cmath>
#include <map>
#include <set>

#ifdef _WIN32
#include "process/describe.hpp"

#include <windows.h>
#include <winternl.h>
#endif

namespace excubitor::monitor {
namespace {

/** Number(text) for a plain run of digits. */
std::optional<double> digits(std::string_view text) {
    if (text.empty() || text.find_first_not_of("0123456789") != std::string_view::npos) return std::nullopt;
    double value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    return value;
}

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\v' || c == '\f' || c == '\r'; }

/** The next run of non-space characters from `at`, which moves past it. */
std::string_view next_token(std::string_view line, std::size_t& at) {
    while (at < line.size() && is_space(line[at])) ++at;
    const std::size_t start = at;
    while (at < line.size() && !is_space(line[at])) ++at;
    return line.substr(start, at - start);
}

#ifdef _WIN32
/** SYSTEM_PROCESS_INFORMATION with the fields winternl.h leaves unnamed. */
struct SystemProcess {
    ULONG next_entry_offset;
    ULONG number_of_threads;
    LARGE_INTEGER working_set_private_size;
    ULONG hard_fault_count;
    ULONG number_of_threads_high_watermark;
    ULONGLONG cycle_time;
    LARGE_INTEGER create_time;
    LARGE_INTEGER user_time;
    LARGE_INTEGER kernel_time;
    UNICODE_STRING image_name;
    LONG base_priority;
    HANDLE unique_process_id;
    HANDLE inherited_from_unique_process_id;
    ULONG handle_count;
    ULONG session_id;
    ULONG_PTR unique_process_key;
    SIZE_T peak_virtual_size;
    SIZE_T virtual_size;
    ULONG page_fault_count;
    SIZE_T peak_working_set_size;
    SIZE_T working_set_size;
};

std::string narrow(const wchar_t* text, int length) {
    if (length <= 0) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, length, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size > 0 ? size : 0), '\0');
    if (size > 0) WideCharToMultiByte(CP_UTF8, 0, text, length, out.data(), size, nullptr, nullptr);
    return out;
}
#endif

} // namespace

std::optional<double> parse_posix_cpu_time(std::string_view raw) {
    std::string text = lapilli::text::js_trim(std::string(raw));
    if (text.empty()) return std::nullopt;
    double days = 0;
    if (const auto dash = text.find('-'); dash != std::string::npos) {
        const auto value = digits(std::string_view(text).substr(0, dash));
        if (!value) return std::nullopt;
        days = *value;
        text.erase(0, dash + 1);
    }
    std::vector<double> parts;
    for (const std::string& part : lapilli::text::split(text, ':')) {
        const auto value = digits(part);
        if (!value) return std::nullopt;
        parts.push_back(*value);
    }
    if (parts.size() != 2 && parts.size() != 3) return std::nullopt;
    const double hours = parts.size() == 3 ? parts[0] : 0;
    const double minutes = parts[parts.size() - 2];
    return ((days * 24 + hours) * 3600 + minutes * 60 + parts.back()) * 1000;
}

std::vector<ProcEntry> parse_posix_proc_list(std::string_view raw, double sampled_at) {
    std::vector<ProcEntry> entries;
    std::size_t start = 0;
    while (start < raw.size()) {
        std::size_t end = raw.find('\n', start);
        if (end == std::string_view::npos) end = raw.size();
        std::string_view line = raw.substr(start, end - start);
        start = end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);

        std::size_t at = 0;
        const auto pid = digits(next_token(line, at));
        const auto ppid = digits(next_token(line, at));
        const auto rss_kb = digits(next_token(line, at));
        if (!pid || !ppid || !rss_kb) continue;
        ProcEntry entry;
        entry.pid = static_cast<long long>(*pid);
        entry.ppid = static_cast<long long>(*ppid);
        entry.rss = *rss_kb * 1024;
        const std::string_view time = next_token(line, at);
        if (!time.empty()) entry.cpu_ms = parse_posix_cpu_time(time);
        const auto age = digits(next_token(line, at));
        const std::string_view name = next_token(line, at);
        if (age && !name.empty()) {
            entry.name = lapilli::text::sanitize_utf8(std::string(name));
            entry.started_at = sampled_at - *age * 1000;
            while (at < line.size() && is_space(line[at])) ++at;
            entry.command_line = at < line.size() ? lapilli::text::sanitize_utf8(std::string(line.substr(at))) : entry.name;
        }
        entries.push_back(std::move(entry));
    }
    return entries;
}

TreeUsage sum_tree(const std::vector<ProcEntry>& processes, long long root_pid) {
    std::map<long long, const ProcEntry*> by_pid;
    std::multimap<long long, long long> children;
    for (const ProcEntry& entry : processes) {
        by_pid[entry.pid] = &entry;
        if (entry.ppid != entry.pid) children.emplace(entry.ppid, entry.pid);
    }
    TreeUsage usage;
    if (by_pid.count(root_pid) == 0) return usage;
    std::set<long long> visited;
    std::vector<long long> stack{root_pid};
    while (!stack.empty()) {
        const long long pid = stack.back();
        stack.pop_back();
        if (!visited.insert(pid).second) continue;
        const auto entry = by_pid.find(pid);
        if (entry == by_pid.end()) continue;
        usage.rss_bytes += entry->second->rss;
        usage.process_count += 1;
        if (entry->second->cpu_ms) usage.cpu_ms = usage.cpu_ms.value_or(0) + *entry->second->cpu_ms;
        const auto [first, last] = children.equal_range(pid);
        for (auto child = first; child != last; ++child) stack.push_back(child->second);
    }
    return usage;
}

std::optional<std::vector<ProcEntry>> list_processes() {
#ifdef _WIN32
    using QueryFn = LONG(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): GetProcAddress returns an untyped function (§C2.5)
    static const auto query = reinterpret_cast<QueryFn>(
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): GetProcAddress returns an untyped function (§C2.5)
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation")));
    if (query == nullptr) return std::nullopt;
    constexpr ULONG kSystemProcessInformation = 5;
    constexpr LONG kInfoLengthMismatch = static_cast<LONG>(0xC0000004);
    std::vector<unsigned char> buffer(1u << 20);
    LONG status = kInfoLengthMismatch;
    // The list can grow between the size answer and the next read.
    for (int attempt = 0; attempt < 8 && status == kInfoLengthMismatch; ++attempt) {
        ULONG needed = 0;
        status = query(kSystemProcessInformation, buffer.data(), static_cast<ULONG>(buffer.size()), &needed);
        if (status == kInfoLengthMismatch) buffer.resize(static_cast<std::size_t>(needed) + (256u << 10));
    }
    if (status < 0) return std::nullopt;

    std::vector<ProcEntry> entries;
    std::size_t offset = 0;
    while (offset + sizeof(SystemProcess) <= buffer.size()) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the layout Windows writes into the buffer (§C2.5)
        const auto* row = reinterpret_cast<const SystemProcess*>(buffer.data() + offset);
        ProcEntry entry;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Windows gives a pid as a HANDLE (§C2.5)
        entry.pid = static_cast<long long>(reinterpret_cast<ULONG_PTR>(row->unique_process_id));
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Windows gives a pid as a HANDLE (§C2.5)
        entry.ppid = static_cast<long long>(reinterpret_cast<ULONG_PTR>(row->inherited_from_unique_process_id));
        entry.rss = static_cast<double>(row->working_set_size);
        entry.cpu_ms = (static_cast<double>(row->kernel_time.QuadPart) + static_cast<double>(row->user_time.QuadPart)) / 10000;
        // Win32_Process names pid 0 "System Idle Process"; the kernel leaves it unnamed.
        entry.name = row->image_name.Buffer == nullptr
                         ? std::string("System Idle Process")
                         : narrow(row->image_name.Buffer, static_cast<int>(row->image_name.Length / sizeof(wchar_t)));
        constexpr long long kUnixEpochTicks = 116444736000000000LL;
        if (row->create_time.QuadPart > kUnixEpochTicks) {
            entry.started_at = static_cast<double>((row->create_time.QuadPart - kUnixEpochTicks) / 10000);
        }
        entry.command_line = entry.pid > 0 ? process::process_command_line(entry.pid) : std::string();
        entries.push_back(std::move(entry));
        if (row->next_entry_offset == 0) break;
        offset += row->next_entry_offset;
    }
    return entries;
#else
    lapilli::process::Spec spec;
    spec.argv = {"ps", "-eo", "pid=,ppid=,rss=,time=,etimes=,comm=,args="};
    spec.timeout = std::chrono::milliseconds(15000);
    const auto result = lapilli::process::run(spec);
    if (!result.ok()) return std::nullopt;
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch());
    return parse_posix_proc_list(result.out, static_cast<double>(now.count()));
#endif
}

} // namespace excubitor::monitor
