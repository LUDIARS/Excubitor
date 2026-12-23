#include "process/line_child.hpp"

#include "common/env.hpp"
#include "common/errno_name.hpp"

#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <array>
#include <atomic>
#include <cerrno>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace excubitor::process {
namespace {

constexpr std::size_t kErrorLines = 20;
/** A line longer than this is dropped: nothing read here writes such a one. */
constexpr std::size_t kLongestLine = 1u << 20;

#ifdef _WIN32
using Pipe = HANDLE;
const Pipe kNoPipe = nullptr;
void close_pipe(Pipe& pipe) {
    if (pipe != nullptr) CloseHandle(pipe);
    pipe = nullptr;
}
std::size_t read_pipe(Pipe pipe, char* data, std::size_t size) {
    DWORD got = 0;
    return ReadFile(pipe, data, static_cast<DWORD>(size), &got, nullptr) ? got : 0;
}
#else
using Pipe = int;
constexpr Pipe kNoPipe = -1;
void close_pipe(Pipe& pipe) {
    if (pipe >= 0) ::close(pipe);
    pipe = -1;
}
std::size_t read_pipe(Pipe pipe, char* data, std::size_t size) {
    for (;;) {
        const ssize_t got = ::read(pipe, data, size);
        if (got >= 0) return static_cast<std::size_t>(got);
        if (errno != EINTR) return 0;
    }
}
#endif

/** Every line until the other end closes. */
template <typename OnLine>
void read_lines(Pipe pipe, const OnLine& on_line) {
    std::array<char, 16384> chunk{};
    std::string pending;
    bool too_long = false;
    const auto finish = [&] {
        if (pending.ends_with('\r')) pending.pop_back();
        if (!too_long) on_line(lapilli::text::sanitize_utf8(pending));
        pending.clear();
        too_long = false;
    };
    for (std::size_t got = 0; (got = read_pipe(pipe, chunk.data(), chunk.size())) > 0;) {
        for (std::size_t i = 0; i < got; ++i) {
            if (chunk[i] == '\n') finish();
            else if (pending.size() < kLongestLine) pending += chunk[i];
            else too_long = true;
        }
    }
    if (!pending.empty()) finish();
}

} // namespace

struct LineChild::Impl {
    LineChildOptions options;
    Pipe out = kNoPipe;
    Pipe err = kNoPipe;
    std::atomic<long long> pid{0};
    std::thread waiter;
    mutable std::mutex mutex;
    std::deque<std::string> errors;
    /** Guards the process handle or number against use after its end. */
    std::mutex process_mutex;
    bool ended = false;
#ifdef _WIN32
    HANDLE process = nullptr;
    HANDLE job = nullptr;
#endif

    void spawn();
    void end(bool force);
    LineChildExit wait();
    void remember(const std::string& line) {
        std::string text = lapilli::text::js_trim(line);
        if (text.empty()) return;
        std::lock_guard lock(mutex);
        errors.push_back(std::move(text));
        if (errors.size() > kErrorLines) errors.pop_front();
    }
    void run() {
        std::thread error_reader([this] { read_lines(err, [this](const std::string& line) { remember(line); }); });
        std::thread reader([this] { read_lines(out, options.on_line); });
        const LineChildExit result = wait();
        reader.join();
        error_reader.join();
        options.on_exit(result);
    }
};

#ifdef _WIN32

void LineChild::Impl::spawn() {
    const auto fail = [this](const std::string& why) { return std::runtime_error("spawn " + options.program + " " + why); };
    const auto program = lapilli::process::find_executable(options.program);
    if (!program) throw fail("ENOENT");
    // CreateProcess would hand a script to cmd.exe.
    if (lapilli::process::is_shell_script_name(*program)) throw fail("EINVAL");

    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE out_write = nullptr;
    HANDLE err_write = nullptr;
    HANDLE nothing = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
    const auto close_ends = [&] {
        close_pipe(out_write);
        close_pipe(err_write);
        if (nothing != INVALID_HANDLE_VALUE) CloseHandle(nothing);
    };
    const auto fail_with_code = [&] {
        const std::string name = errors::win32_error_name(GetLastError());
        close_ends();
        return fail(name);
    };
    if (nothing == INVALID_HANDLE_VALUE || !CreatePipe(&out, &out_write, &inherit, 0) || !CreatePipe(&err, &err_write, &inherit, 0)) throw fail_with_code();
    SetHandleInformation(out, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err, HANDLE_FLAG_INHERIT, 0);
    job = CreateJobObjectW(nullptr, nullptr);
    if (job == nullptr) throw fail_with_code();
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits);

    // Only these three handles go to the child, not every inheritable one of this process.
    HANDLE inherited[3] = {nothing, out_write, err_write};
    SIZE_T attribute_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);
    std::vector<unsigned char> storage(attribute_size);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attribute_size)) throw fail_with_code();
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof startup;
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = nothing;
    startup.StartupInfo.hStdOutput = out_write;
    startup.StartupInfo.hStdError = err_write;
    startup.lpAttributeList = attributes;
    std::vector<std::string> argv{*program};
    argv.insert(argv.end(), options.args.begin(), options.args.end());
    std::wstring command = env::widen(lapilli::process::windows_command_line(argv));
    PROCESS_INFORMATION info{};
    const bool created = UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof inherited, nullptr, nullptr) &&
                         CreateProcessW(env::widen(*program).c_str(), command.data(), nullptr, nullptr, TRUE,
                                        CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo, &info);
    if (!created) {
        const auto failure = fail_with_code();
        DeleteProcThreadAttributeList(attributes);
        throw failure;
    }
    DeleteProcThreadAttributeList(attributes);
    close_ends();
    AssignProcessToJobObject(job, info.hProcess);
    ResumeThread(info.hThread);
    CloseHandle(info.hThread);
    process = info.hProcess;
    pid = static_cast<long long>(info.dwProcessId);
}

void LineChild::Impl::end(bool) {
    std::lock_guard lock(process_mutex);
    if (process == nullptr || ended) return;
    TerminateJobObject(job, 1);
    TerminateProcess(process, 1);
}

LineChildExit LineChild::Impl::wait() {
    WaitForSingleObject(process, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(process, &code);
    std::lock_guard lock(process_mutex);
    ended = true;
    // What it started may still hold the pipes.
    TerminateJobObject(job, 1);
    CloseHandle(process);
    CloseHandle(job);
    return {static_cast<int>(code), {}};
}

#else

void LineChild::Impl::spawn() {
    const auto fail = [this](int error) { return std::runtime_error("spawn " + options.program + " " + errors::posix_errno_name(error)); };
    const auto program = lapilli::process::find_executable(options.program);
    if (!program) throw fail(ENOENT);
    int out_ends[2];
    int err_ends[2];
    if (::pipe(out_ends) != 0) throw fail(errno);
    out = out_ends[0];
    if (::pipe(err_ends) != 0) {
        const int error = errno;
        ::close(out_ends[1]);
        throw fail(error);
    }
    err = err_ends[0];
    for (const int fd : {out_ends[0], out_ends[1], err_ends[0], err_ends[1]}) ::fcntl(fd, F_SETFD, FD_CLOEXEC);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&actions, out_ends[1], 1);
    posix_spawn_file_actions_adddup2(&actions, err_ends[1], 2);
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    sigset_t defaults;
    sigemptyset(&defaults);
    for (const int signal : {SIGPIPE, SIGINT, SIGTERM, SIGHUP}) sigaddset(&defaults, signal);
    sigset_t no_mask;
    sigemptyset(&no_mask);
    posix_spawnattr_setflags(&attributes, static_cast<short>(POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK));
    posix_spawnattr_setpgroup(&attributes, 0);
    posix_spawnattr_setsigdefault(&attributes, &defaults);
    posix_spawnattr_setsigmask(&attributes, &no_mask);
    std::vector<char*> argv{options.program.data()};
    for (auto& argument : options.args) argv.push_back(argument.data());
    argv.push_back(nullptr);
    pid_t child = 0;
    const int error = ::posix_spawn(&child, program->c_str(), &actions, &attributes, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attributes);
    ::close(out_ends[1]);
    ::close(err_ends[1]);
    if (error != 0) throw fail(error);
    pid = child;
}

void LineChild::Impl::end(bool force) {
    std::lock_guard lock(process_mutex);
    if (pid == 0 || ended) return;
    ::kill(-static_cast<pid_t>(pid), force ? SIGKILL : SIGTERM);
}

LineChildExit LineChild::Impl::wait() {
    const auto child = static_cast<pid_t>(pid.load());
    siginfo_t info{};
    while (::waitid(P_PID, static_cast<id_t>(child), &info, WEXITED | WNOWAIT) != 0 && errno == EINTR) {}
    std::lock_guard lock(process_mutex);
    ended = true;
    // What it started may still hold the pipes; the number is this child's until it is reaped.
    ::kill(-child, SIGKILL);
    int status = 0;
    while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {}
    if (WIFSIGNALED(status)) return {std::nullopt, lapilli::process::signal_name(WTERMSIG(status))};
    return {WEXITSTATUS(status), {}};
}

#endif

LineChild::LineChild(LineChildOptions options) : impl_(std::make_unique<Impl>()) { impl_->options = std::move(options); }

LineChild::~LineChild() {
    impl_->end(true);
    if (impl_->waiter.joinable()) impl_->waiter.join();
#ifdef _WIN32
    if (impl_->pid == 0 && impl_->job != nullptr) CloseHandle(impl_->job);
#endif
    close_pipe(impl_->out);
    close_pipe(impl_->err);
}

void LineChild::start() {
    if (impl_->pid != 0) throw std::runtime_error("the process already started");
    impl_->spawn();
    impl_->waiter = std::thread([impl = impl_.get()] { impl->run(); });
}

void LineChild::stop() { impl_->end(false); }

std::optional<long long> LineChild::pid() const { return impl_->pid == 0 ? std::nullopt : std::optional(impl_->pid.load()); }

std::vector<std::string> LineChild::error_tail() const {
    std::lock_guard lock(impl_->mutex);
    return {impl_->errors.begin(), impl_->errors.end()};
}

} // namespace excubitor::process
