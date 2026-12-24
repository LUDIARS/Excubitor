// Domain: service-startup
// @spec Excubitor の C++ 移行 (native/) / 段3の分け方
#include "process/describe.hpp"

#include "lapilli/fs.hpp"
#include "lapilli/process.hpp"

#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <winternl.h>
#include <tlhelp32.h>
#endif

namespace excubitor::process {
namespace {

#ifdef _WIN32
std::string narrow(const wchar_t* text, int length) {
    if (length <= 0) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, length, nullptr, 0, nullptr, nullptr);
    std::string out(size > 0 ? size : 0, '\0');
    if (size > 0) WideCharToMultiByte(CP_UTF8, 0, text, length, out.data(), size, nullptr, nullptr);
    return out;
}

std::optional<std::string> snapshot_name(long long pid) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return std::nullopt;
    std::optional<std::string> name;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof entry;
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
        if (static_cast<long long>(entry.th32ProcessID) != pid) continue;
        name = narrow(entry.szExeFile, static_cast<int>(wcslen(entry.szExeFile)));
        break;
    }
    CloseHandle(snapshot);
    return name;
}

#endif

#if !defined(_WIN32) && !defined(__APPLE__)
std::optional<std::string> read_small(const std::string& path) {
    const auto result = lapilli::fs::read_file(lapilli::fs::from_utf8(path), 1u << 20);
    if (result.status != lapilli::fs::ReadStatus::ok) return std::nullopt;
    return result.bytes;
}
#endif

} // namespace

#ifdef _WIN32
/** ProcessCommandLineInformation (60): a UNICODE_STRING followed by its buffer. */
std::string process_command_line(long long pid) {
    using QueryFn = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): GetProcAddress returns an untyped function (§C2.5)
    static const auto query = reinterpret_cast<QueryFn>(
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): GetProcAddress returns an untyped function (§C2.5)
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess")));
    if (query == nullptr) return {};
    HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (handle == nullptr) return {};
    constexpr ULONG kProcessCommandLineInformation = 60;
    ULONG size = 0;
    query(handle, kProcessCommandLineInformation, nullptr, 0, &size);
    std::string out;
    if (size >= sizeof(UNICODE_STRING)) {
        std::vector<unsigned char> buffer(size);
        if (query(handle, kProcessCommandLineInformation, buffer.data(), size, &size) >= 0) {
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the layout Windows writes into the buffer (§C2.5)
            const auto* text = reinterpret_cast<const UNICODE_STRING*>(buffer.data());
            if (text->Buffer != nullptr) out = narrow(text->Buffer, static_cast<int>(text->Length / sizeof(wchar_t)));
        }
    }
    CloseHandle(handle);
    return out;
}
#endif

std::optional<ProcessDescription> describe_process(long long pid) {
    if (pid <= 0) return std::nullopt;
#ifdef _WIN32
    auto name = snapshot_name(pid);
    if (!name) return std::nullopt;
    return ProcessDescription{std::move(name), process_command_line(pid)};
#elif defined(__APPLE__)
    lapilli::process::Spec spec;
    spec.argv = {"ps", "-p", std::to_string(pid), "-o", "comm=,args="};
    spec.timeout = std::chrono::milliseconds(15000);
    const auto result = lapilli::process::run(spec);
    if (result.spawn_error || result.timed_out || result.exit_code != 0) return std::nullopt;
    std::string line = result.out;
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    const std::size_t start = line.find_first_not_of(" \t");
    if (start == std::string::npos) return std::nullopt;
    line.erase(0, start);
    const std::size_t space = line.find_first_of(" \t");
    std::string name = line.substr(0, space);
    std::string args = space == std::string::npos ? name : line.substr(line.find_first_not_of(" \t", space));
    return ProcessDescription{name, args};
#else
    const std::string base = "/proc/" + std::to_string(pid);
    auto comm = read_small(base + "/comm");
    if (!comm) return std::nullopt;
    while (!comm->empty() && comm->back() == '\n') comm->pop_back();
    std::string args = read_small(base + "/cmdline").value_or("");
    while (!args.empty() && args.back() == '\0') args.pop_back();
    for (char& c : args) {
        if (c == '\0') c = ' ';
    }
    if (args.empty()) args = *comm;
    return ProcessDescription{*comm, args};
#endif
}

} // namespace excubitor::process
