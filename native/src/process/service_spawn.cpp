// Domain: service-startup
#include "process/service_spawn.hpp"

#include "common/node_path.hpp"
#include "process/inherited_fds.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#ifdef __linux__
#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>
#include <mutex>
#include <set>
#endif

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
#endif

namespace excubitor::process {
namespace {

std::string upper_ascii(std::string text) {
    for (char& c : text) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return text;
}

} // namespace

std::string quote_windows_argument(const std::string& value) {
    if (value.empty()) return "\"\"";
    if (value.find_first_of(" \t\"") == std::string::npos) return value;
    if (value.find_first_of("\"\\") == std::string::npos) return "\"" + value + "\"";
    std::string quoted = "\"";
    std::size_t backslashes = 0;
    for (char c : value) {
        if (c == '\\') {
            ++backslashes;
            continue;
        }
        if (c == '"') {
            quoted.append(backslashes * 2 + 1, '\\');
            quoted += '"';
        } else {
            quoted.append(backslashes, '\\');
            quoted += c;
        }
        backslashes = 0;
    }
    quoted.append(backslashes * 2, '\\');
    return quoted + "\"";
}

std::optional<std::string> lookup_env(const EnvList& env, const std::string& name) {
#ifdef _WIN32
    const std::string wanted = upper_ascii(name);
    for (const auto& [key, value] : env) {
        if (upper_ascii(key) == wanted) return value;
    }
#else
    for (const auto& [key, value] : env) {
        if (key == name) return value;
    }
#endif
    return std::nullopt;
}

CreateProcessCommand build_create_process_command(const SpawnRequest& request) {
    CreateProcessCommand out;
    if (request.shell) {
        const std::string comspec = lookup_env(request.env, "ComSpec").value_or("cmd.exe");
        std::string joined = request.command;
        for (const std::string& arg : request.args) joined += " " + arg;
        if (node_path::is_absolute(comspec)) out.application_name = comspec;
        out.command_line = quote_windows_argument(comspec) + " /d /s /c \"" + joined + "\"";
        return out;
    }
    if (node_path::is_absolute(request.command)) out.application_name = request.command;
    out.command_line = quote_windows_argument(request.command);
    for (const std::string& arg : request.args) out.command_line += " " + quote_windows_argument(arg);
    return out;
}

EnvList sorted_environment(EnvList env) {
    std::stable_sort(env.begin(), env.end(),
                     [](const auto& a, const auto& b) { return upper_ascii(a.first) < upper_ascii(b.first); });
    return env;
}

EnvList current_environment() {
    EnvList env;
#ifdef _WIN32
    wchar_t* block = GetEnvironmentStringsW();
    if (block == nullptr) return env;
    for (const wchar_t* entry = block; *entry != L'\0'; entry += wcslen(entry) + 1) {
        const std::wstring wide(entry);
        // Per-drive "=C:" entries are hidden from process.env.
        if (wide.empty() || wide[0] == L'=') continue;
        const std::string text = lapilli::text::to_utf8(std::u16string(wide.begin(), wide.end()));
        const std::size_t equals = text.find('=');
        if (equals == std::string::npos) continue;
        env.emplace_back(text.substr(0, equals), text.substr(equals + 1));
    }
    FreeEnvironmentStringsW(block);
#else
    for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry) {
        const std::string text(*entry);
        const std::size_t equals = text.find('=');
        if (equals == std::string::npos || equals == 0) continue;
        env.emplace_back(text.substr(0, equals), text.substr(equals + 1));
    }
#endif
#ifdef __linux__
    // The supervisor alone authenticates to Cr. Never pass its locally
    // configured client credentials through the default process environment.
    static std::mutex lock;
    static std::set<std::string> reserved{"EXCUBITOR_MESH_SECURITY_FILE"};
    std::lock_guard guard(lock);
    for (const auto& [name,path]:env) {
        if (name!="EXCUBITOR_MESH_SECURITY_FILE" || path.empty()) continue;
        try {
            const auto doc=lapilli::Json::parse(lapilli::fs::read_file_or_throw(path,1048576));
            const auto& local=doc.at("local");
            for (auto field:{"clientIdEnv","clientSecretEnv","privateKeyEnv"}) {
                if (local.contains(field)) reserved.insert(local.at(field).get<std::string>());
                else if (std::string_view(field)!="privateKeyEnv") throw std::runtime_error("missing");
            }
        } catch (...) { throw std::runtime_error("mesh_environment_not_configured"); }
    }
    std::erase_if(env,[](const auto& pair){return reserved.contains(pair.first);});
#endif
    return env;
}


#ifdef _WIN32

namespace {

std::wstring widen(const std::string& text) {
    const std::u16string units = lapilli::text::to_utf16(text);
    return std::wstring(units.begin(), units.end());
}

std::string system_message(DWORD code) {
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                            FORMAT_MESSAGE_IGNORE_INSERTS,
                                        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): FormatMessageW takes the address of the pointer as LPWSTR (§C2.5)
                                        nullptr, code, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::string message;
    if (length > 0 && buffer != nullptr) {
        std::wstring wide(buffer, length);
        while (!wide.empty() && (wide.back() == L'\r' || wide.back() == L'\n' || wide.back() == L'.' || wide.back() == L' ')) {
            wide.pop_back();
        }
        message = lapilli::text::to_utf8(std::u16string(wide.begin(), wide.end()));
    }
    if (buffer != nullptr) LocalFree(buffer);
    return message.empty() ? "unknown error" : message;
}

SpawnError fail(const std::string& what) {
    const DWORD code = GetLastError();
    return SpawnError(what + ": " + system_message(code) + " (Win32 error " + std::to_string(code) + ")");
}

struct OwnedHandle {
    HANDLE value = INVALID_HANDLE_VALUE;
    OwnedHandle() = default;
    OwnedHandle(const OwnedHandle&) = delete;
    OwnedHandle& operator=(const OwnedHandle&) = delete;
    ~OwnedHandle() {
        if (value != INVALID_HANDLE_VALUE && value != nullptr) CloseHandle(value);
    }
};

void open_inheritable(OwnedHandle& handle, const std::string& path, DWORD access, DWORD disposition) {
    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    handle.value = CreateFileW(widen(path).c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &inherit,
                               disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle.value == INVALID_HANDLE_VALUE) throw fail("cannot open " + path);
}

} // namespace

long long spawn_service_process(const SpawnRequest& request) {
    OwnedHandle in;
    OwnedHandle out;
    OwnedHandle err;
    open_inheritable(in, "NUL", GENERIC_READ, OPEN_EXISTING);
    open_inheritable(out, request.stdout_path, FILE_APPEND_DATA | SYNCHRONIZE, OPEN_ALWAYS);
    open_inheritable(err, request.stderr_path, FILE_APPEND_DATA | SYNCHRONIZE, OPEN_ALWAYS);

    HANDLE inherited[3] = {in.value, out.value, err.value};
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> storage(size);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Windows takes a raw buffer as the attribute list (§C2.5)
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &size)) throw fail("InitializeProcThreadAttributeList");
    struct AttributeGuard {
        LPPROC_THREAD_ATTRIBUTE_LIST list;
        ~AttributeGuard() { DeleteProcThreadAttributeList(list); }
    } guard{attributes};
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof inherited, nullptr,
                                   nullptr)) {
        throw fail("UpdateProcThreadAttribute");
    }

    std::wstring block;
    for (const auto& [key, value] : sorted_environment(request.env)) {
        block += widen(key + "=" + value);
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    if (request.env.empty()) block.push_back(L'\0');

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof startup;
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.StartupInfo.wShowWindow = SW_HIDE;
    startup.StartupInfo.hStdInput = in.value;
    startup.StartupInfo.hStdOutput = out.value;
    startup.StartupInfo.hStdError = err.value;
    startup.lpAttributeList = attributes;

    const CreateProcessCommand command = build_create_process_command(request);
    const std::wstring application = command.application_name ? widen(*command.application_name) : std::wstring();
    std::wstring command_line = widen(command.command_line);
    const std::wstring directory = request.cwd && !request.cwd->empty() ? widen(*request.cwd) : std::wstring();
    PROCESS_INFORMATION info{};
    const DWORD flags = CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT;
    if (!CreateProcessW(command.application_name ? application.c_str() : nullptr, command_line.data(), nullptr, nullptr, TRUE,
                        flags, block.data(), directory.empty() ? nullptr : directory.c_str(), &startup.StartupInfo, &info)) {
        throw fail("CreateProcessW " + command.command_line);
    }
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    return static_cast<long long>(info.dwProcessId);
}

#else

long long spawn_service_process(const SpawnRequest& request) {
    const int out = open(request.stdout_path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (out < 0) throw SpawnError("cannot open " + request.stdout_path + ": " + std::strerror(errno));
    const int err = open(request.stderr_path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (err < 0) {
        const int saved = errno;
        close(out);
        throw SpawnError("cannot open " + request.stderr_path + ": " + std::strerror(saved));
    }
    // The child reports an exec failure through this pipe; a successful exec closes it.
    int report[2];
    if (pipe(report) != 0 || fcntl(report[0], F_SETFD, FD_CLOEXEC) != 0 || fcntl(report[1], F_SETFD, FD_CLOEXEC) != 0) {
        const int saved = errno;
        close(out);
        close(err);
        throw SpawnError(std::string("pipe: ") + std::strerror(saved));
    }

    std::vector<std::string> argv_text;
    if (request.shell) {
        std::string joined = request.command;
        for (const std::string& arg : request.args) joined += " " + arg;
        argv_text = {"/bin/sh", "-c", joined};
    } else {
        argv_text.push_back(request.command);
        argv_text.insert(argv_text.end(), request.args.begin(), request.args.end());
    }
    std::vector<char*> argv;
    for (std::string& arg : argv_text) argv.push_back(arg.data());
    argv.push_back(nullptr);
    std::vector<std::string> env_text;
    for (const auto& [key, value] : request.env) env_text.push_back(key + "=" + value);
    std::vector<char*> envp;
    for (std::string& entry : env_text) envp.push_back(entry.data());
    envp.push_back(nullptr);

    const pid_t pid = fork();
    if (pid == 0) {
        setsid();
        const int null_in = open("/dev/null", O_RDONLY);
        if (null_in >= 0) dup2(null_in, 0);
        dup2(out, 1);
        dup2(err, 2);
        leave_only_standard_streams();
        int error = 0;
        if (request.cwd && !request.cwd->empty() && chdir(request.cwd->c_str()) != 0) {
            error = errno;
        } else {
            environ = envp.data();
            execvp(argv[0], argv.data());
            error = errno;
        }
        (void)!write(report[1], &error, sizeof error);
        _exit(127);
    }
    const int fork_errno = errno;
    close(report[1]);
    close(out);
    close(err);
    if (pid < 0) {
        close(report[0]);
        throw SpawnError(std::string("fork: ") + std::strerror(fork_errno));
    }
    int child_errno = 0;
    ssize_t got = 0;
    do {
        got = read(report[0], &child_errno, sizeof child_errno);
    } while (got < 0 && errno == EINTR);
    close(report[0]);
    if (got == static_cast<ssize_t>(sizeof child_errno)) {
        waitpid(pid, nullptr, 0);
        if (child_errno==ENOENT && !request.shell && request.command.starts_with("/") &&
            access(request.command.c_str(), X_OK)==0 && (!request.cwd || access(request.cwd->c_str(), X_OK)==0))
            throw SpawnError("executable loader unavailable");
        throw SpawnError("spawn " + request.command + ": " + std::strerror(child_errno));
    }
    return static_cast<long long>(pid);
}

#endif

} // namespace excubitor::process
