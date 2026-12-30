// Domain: service-startup
#include "process/shell_run.hpp"

#include "process/inherited_fds.hpp"

#include <lapilli/text.hpp>

#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace excubitor::process {

std::string windows_shell_command_line(const std::string& comspec, const std::string& command) {
    // Node: windowsVerbatimArguments with ['/d', '/s', '/c', `"${command}"`]; /s makes cmd.exe
    // strip exactly the outer quotes, so the command itself is passed untouched.
    const std::string program = comspec.find(' ') != std::string::npos ? "\"" + comspec + "\"" : comspec;
    return program + " /d /s /c \"" + command + "\"";
}

#ifdef _WIN32

namespace {

std::wstring widen(const std::string& text) {
    const std::u16string units = lapilli::text::to_utf16(text);
    return std::wstring(units.begin(), units.end());
}

std::string comspec() {
    wchar_t buffer[MAX_PATH] = {};
    const DWORD length = GetEnvironmentVariableW(L"ComSpec", buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return "cmd.exe";
    const std::wstring wide(buffer, length);
    return lapilli::text::to_utf8(std::u16string(wide.begin(), wide.end()));
}

struct Handle {
    HANDLE value = nullptr;
    Handle() = default;
    explicit Handle(HANDLE handle) : value(handle) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { reset(); }
    void reset() {
        if (value != nullptr && value != INVALID_HANDLE_VALUE) CloseHandle(value);
        value = nullptr;
    }
};

/** Reads a pipe to its end on its own thread. */
class PipeReader {
public:
    explicit PipeReader(HANDLE pipe) : pipe_(pipe), thread_([this] { loop(); }) {}
    PipeReader(const PipeReader&) = delete;
    PipeReader& operator=(const PipeReader&) = delete;
    ~PipeReader() { stop(); }

    bool wait_done(DWORD timeout_ms) { return WaitForSingleObject(done_.value, timeout_ms) == WAIT_OBJECT_0; }
    void stop() {
        if (!thread_.joinable()) return;
        if (!wait_done(0)) CancelSynchronousIo(thread_.native_handle());
        thread_.join();
    }
    std::string text() {
        std::lock_guard lock(mutex_);
        return lapilli::text::sanitize_utf8(bytes_);
    }

private:
    void loop() {
        char buffer[8192];
        DWORD read = 0;
        while (ReadFile(pipe_, buffer, sizeof buffer, &read, nullptr) && read > 0) {
            std::lock_guard lock(mutex_);
            bytes_.append(buffer, read);
        }
        SetEvent(done_.value);
    }

    HANDLE pipe_;
    Handle done_{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    std::mutex mutex_;
    std::string bytes_;
    std::thread thread_;
};

std::string last_error_message(const char* what) {
    return std::string(what) + " failed (error " + std::to_string(GetLastError()) + ")";
}

} // namespace

ShellResult run_shell(const std::string& command, const std::string& cwd, std::chrono::milliseconds timeout) {
    ShellResult result;
    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    Handle out_read, out_write, err_read, err_write, null_in;
    if (!CreatePipe(&out_read.value, &out_write.value, &inherit, 0) ||
        !CreatePipe(&err_read.value, &err_write.value, &inherit, 0)) {
        result.stderr_text = last_error_message("CreatePipe");
        return result;
    }
    SetHandleInformation(out_read.value, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_read.value, HANDLE_FLAG_INHERIT, 0);
    null_in.value = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);

    // Only these three handles reach the child.
    HANDLE inherited[3] = {null_in.value, out_write.value, err_write.value};
    SIZE_T attribute_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);
    std::vector<unsigned char> attribute_buffer(attribute_size);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Windows takes a raw buffer as the attribute list (§C2.5)
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attribute_buffer.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attribute_size) ||
        !UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof inherited, nullptr,
                                   nullptr)) {
        result.stderr_text = last_error_message("InitializeProcThreadAttributeList");
        return result;
    }

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof startup;
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = null_in.value;
    startup.StartupInfo.hStdOutput = out_write.value;
    startup.StartupInfo.hStdError = err_write.value;
    startup.lpAttributeList = attributes;

    std::wstring command_line = widen(windows_shell_command_line(comspec(), command));
    const std::wstring directory = widen(cwd);
    PROCESS_INFORMATION info{};
    const BOOL created = CreateProcessW(nullptr, command_line.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT |
                                            CREATE_UNICODE_ENVIRONMENT,
                                        nullptr, directory.empty() ? nullptr : directory.c_str(), &startup.StartupInfo, &info);
    DeleteProcThreadAttributeList(attributes);
    if (!created) {
        result.stderr_text = last_error_message("CreateProcessW");
        return result;
    }
    Handle process(info.hProcess);
    Handle thread(info.hThread);
    Handle job(CreateJobObjectW(nullptr, nullptr));
    if (job.value != nullptr) AssignProcessToJobObject(job.value, process.value);
    ResumeThread(thread.value);
    out_write.reset();
    err_write.reset();
    null_in.reset();

    PipeReader out_reader(out_read.value);
    PipeReader err_reader(err_read.value);
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    const auto remaining = [&]() -> DWORD {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        return left.count() <= 0 ? 0 : static_cast<DWORD>(left.count());
    };
    // Node resolves on 'close': the process has exited and every holder of the pipes is gone.
    const bool finished = WaitForSingleObject(process.value, remaining()) == WAIT_OBJECT_0 &&
                          out_reader.wait_done(remaining()) && err_reader.wait_done(remaining());
    if (!finished) {
        if (job.value != nullptr) TerminateJobObject(job.value, 1);
        else TerminateProcess(process.value, 1);
        out_reader.wait_done(2000);
        err_reader.wait_done(2000);
        out_reader.stop();
        err_reader.stop();
        result.stdout_text = out_reader.text();
        result.stderr_text = err_reader.text() + "\n[timeout]";
        result.timed_out = true;
        return result;
    }
    out_reader.stop();
    err_reader.stop();
    DWORD exit_code = 0;
    GetExitCodeProcess(process.value, &exit_code);
    result.code = static_cast<long long>(exit_code);
    result.ok = exit_code == 0;
    result.stdout_text = out_reader.text();
    result.stderr_text = err_reader.text();
    return result;
}

#else

ShellResult run_shell(const std::string& command, const std::string& cwd, std::chrono::milliseconds timeout) {
    ShellResult result;
    int out_pipe[2];
    int err_pipe[2];
    if (pipe(out_pipe) != 0) {
        result.stderr_text = std::string("pipe: ") + std::strerror(errno);
        return result;
    }
    if (pipe(err_pipe) != 0) {
        result.stderr_text = std::string("pipe: ") + std::strerror(errno);
        close(out_pipe[0]);
        close(out_pipe[1]);
        return result;
    }
    const pid_t pid = fork();
    if (pid == 0) {
#ifdef __linux__
        // A failed build must not leave its pipeline writing into the next run.
        if (setpgid(0, 0) != 0) _exit(127);
#endif
        const int null_in = open("/dev/null", O_RDONLY);
        if (null_in >= 0) dup2(null_in, 0);
        dup2(out_pipe[1], 1);
        dup2(err_pipe[1], 2);
        leave_only_standard_streams();
        if (!cwd.empty() && chdir(cwd.c_str()) != 0) _exit(127);
        execl("/bin/sh", "sh", "-c", command.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    close(out_pipe[1]);
    close(err_pipe[1]);
    if (pid < 0) {
        result.stderr_text = std::string("fork: ") + std::strerror(errno);
        close(out_pipe[0]);
        close(err_pipe[0]);
        return result;
    }

    std::string out_bytes;
    std::string err_bytes;
    pollfd fds[2] = {{out_pipe[0], POLLIN, 0}, {err_pipe[0], POLLIN, 0}};
    int open_fds = 2;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    bool timed_out = false;
    while (open_fds > 0) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (left.count() <= 0) {
            timed_out = true;
            break;
        }
        const int ready = poll(fds, 2, static_cast<int>(left.count()));
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) continue;
        for (pollfd& entry : fds) {
            if (entry.fd < 0 || (entry.revents & (POLLIN | POLLHUP | POLLERR)) == 0) continue;
            char buffer[8192];
            const ssize_t read_bytes = read(entry.fd, buffer, sizeof buffer);
            if (read_bytes > 0) {
                (entry.fd == out_pipe[0] ? out_bytes : err_bytes).append(buffer, static_cast<std::size_t>(read_bytes));
            } else if (read_bytes == 0 || errno != EINTR) {
                close(entry.fd);
                entry.fd = -1;
                --open_fds;
            }
        }
    }
    for (pollfd& entry : fds) {
        if (entry.fd >= 0) close(entry.fd);
    }
    result.stdout_text = lapilli::text::sanitize_utf8(out_bytes);
    result.stderr_text = lapilli::text::sanitize_utf8(err_bytes);
    if (timed_out) {
#ifdef __linux__
        // The unreaped child owns this group. A zero timeout may win the
        // race with setpgid, before there can be any descendants.
        if (kill(-pid, SIGTERM) < 0 && errno == ESRCH) kill(pid, SIGTERM);
#else
        kill(pid, SIGTERM);
#endif
        // Reap it in the background, as Node lets the child go.
        std::thread([pid] { waitpid(pid, nullptr, 0); }).detach();
        result.stderr_text += "\n[timeout]";
        result.timed_out = true;
        return result;
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (WIFEXITED(status)) {
        result.code = WEXITSTATUS(status);
        result.ok = result.code == 0;
    }
    return result;
}

#endif

} // namespace excubitor::process
