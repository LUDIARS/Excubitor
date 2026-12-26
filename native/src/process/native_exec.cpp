// Domain: service-startup
#include "process/native_exec.hpp"

#include "common/env.hpp"

#include <lapilli/fs.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>

#ifdef _WIN32
#include <windows.h>
#else
#include <climits>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace excubitor::process {

namespace {

std::string field(const lapilli::Json& service, const char* key) {
    const auto it = service.find(key);
    return it != service.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

/** Normalized, '/' separators (so the same file always reads the same). */
std::string comparable(const std::string& path) {
    std::string out = lapilli::fs::to_utf8(lapilli::fs::from_utf8(path).lexically_normal());
    std::replace(out.begin(), out.end(), '\\', '/');
#ifdef _WIN32
    out = lower(out);
#endif
    return out;
}

} // namespace

std::string resolve_native_exec(const std::string& cwd, const std::string& exec) {
    const std::filesystem::path program = lapilli::fs::from_utf8(exec);
    const std::filesystem::path full = program.is_absolute() ? program : lapilli::fs::from_utf8(cwd) / program;
    return lapilli::fs::to_utf8(full.lexically_normal());
}

std::optional<std::string> native_exec_of(const lapilli::Json& service) {
    const std::string cwd = field(service, "cwd");
    const std::string exec = field(service, "exec");
    if (exec.empty()) return std::nullopt;
    if (cwd.empty() && !lapilli::fs::from_utf8(exec).is_absolute()) return std::nullopt;
    return resolve_native_exec(cwd, exec);
}

std::optional<std::string> native_exec_problem(const std::string& path) {
    std::error_code ec;
    const std::filesystem::path file = lapilli::fs::from_utf8(path);
    const auto status = std::filesystem::status(file, ec);
    if (ec || !std::filesystem::exists(status)) return "exec が存在しない: " + path;
    if (std::filesystem::is_directory(status)) return "exec がディレクトリ: " + path;
    if (!std::filesystem::is_regular_file(status)) return "exec が通常のファイルではない: " + path;
    const std::string extension = lower(lapilli::fs::to_utf8(file.extension()));
    for (const char* script : {".cmd", ".bat", ".ps1", ".sh", ".py", ".js", ".mjs", ".cjs", ".vbs", ".wsf"}) {
        if (extension == script) return "exec がスクリプト (runtime native は shell を使わない): " + path;
    }
#ifdef _WIN32
    if (extension != ".exe" && extension != ".com") return "exec が実行ファイル (.exe) ではない: " + path;
#else
    if (::access(path.c_str(), X_OK) != 0) return "exec に実行権限が無い: " + path;
    std::ifstream in(file, std::ios::binary);
    char head[2] = {0, 0};
    in.read(head, 2);
    if (in.gcount() == 2 && head[0] == '#' && head[1] == '!') return "exec がスクリプト (runtime native は shell を使わない): " + path;
#endif
    return std::nullopt;
}

std::optional<std::string> process_executable_path(long long pid) {
    if (pid <= 0) return std::nullopt;
#ifdef _WIN32
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (process == nullptr) return std::nullopt;
    std::wstring buffer(32768, L'\0');
    DWORD length = static_cast<DWORD>(buffer.size());
    const BOOL ok = QueryFullProcessImageNameW(process, 0, buffer.data(), &length);
    CloseHandle(process);
    if (!ok) return std::nullopt;
    buffer.resize(length);
    return env::narrow(buffer);
#else
    char buffer[PATH_MAX];
    const std::string link = "/proc/" + std::to_string(pid) + "/exe";
    const ssize_t length = ::readlink(link.c_str(), buffer, sizeof buffer - 1);
    if (length <= 0) return std::nullopt;
    return std::string(buffer, static_cast<std::size_t>(length));
#endif
}

bool same_executable_path(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return false;
    if (comparable(a) == comparable(b)) return true;
    // The same file reached through a link or 8.3 name.
    std::error_code ec;
    return std::filesystem::equivalent(lapilli::fs::from_utf8(a), lapilli::fs::from_utf8(b), ec) && !ec;
}

} // namespace excubitor::process
