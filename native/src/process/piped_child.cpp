// Domain: service-startup
#include "process/piped_child.hpp"

#include "common/env.hpp"
#include "common/errno_name.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <mutex>
#include <stdexcept>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#endif

namespace excubitor::process {
namespace {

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
bool write_pipe(Pipe pipe, std::string_view bytes) {
    while (!bytes.empty()) {
        DWORD written = 0;
        const auto piece = static_cast<DWORD>(std::min<std::size_t>(bytes.size(), 1u << 20));
        if (!WriteFile(pipe, bytes.data(), piece, &written, nullptr) || written == 0) return false;
        bytes.remove_prefix(written);
    }
    return true;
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
bool write_pipe(Pipe pipe, std::string_view bytes) {
    while (!bytes.empty()) {
        // A child that has stopped reading must not end this process (SIGPIPE).
        const ssize_t written = ::send(pipe, bytes.data(), bytes.size(), MSG_NOSIGNAL);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return false;
        bytes.remove_prefix(static_cast<std::size_t>(written));
    }
    return true;
}
#endif

/** Everything until the other end closes. */
void read_all(Pipe pipe, const std::function<void(std::string_view)>& take) {
    std::array<char, 65536> chunk{};
    for (std::size_t got = 0; (got = read_pipe(pipe, chunk.data(), chunk.size())) > 0;) {
        if (take) take({chunk.data(), got});
    }
}

} // namespace

struct PipedChild::Impl {
    PipedChildOptions options;
    Pipe out = kNoPipe;
    Pipe err = kNoPipe;
    Pipe in = kNoPipe;
    std::atomic<long long> pid{0};
    std::thread waiter;
    /** Guards the process handle or number against use after its end. */
    std::mutex process_mutex;
    bool ended = false;
#ifdef _WIN32
    HANDLE process = nullptr;
    HANDLE job = nullptr;
#endif

    void spawn();
    void end(bool force);
    ChildExit wait();
    /** What the source gives; when it fails the child is ended, since what it read is not all. */
    void feed() {
        try {
            for (std::string piece = options.input(); !piece.empty(); piece = options.input()) {
                if (!write_pipe(in, piece)) break;
            }
        } catch (const std::exception&) {
            end(true);
        }
        close_pipe(in);
    }
    void run() {
        std::thread error_reader([this] { read_all(err, options.on_error); });
        std::thread reader([this] { read_all(out, options.on_output); });
        std::thread writer;
        if (options.input) writer = std::thread([this] { feed(); });
        const ChildExit result = wait();
        if (writer.joinable()) writer.join();
        reader.join();
        error_reader.join();
        if (options.on_exit) options.on_exit(result);
    }
};

#ifdef _WIN32

namespace {

/** CreateProcess wants the names in order, and two nulls at the end. */
std::wstring environment_block(const std::optional<lapilli::process::EnvList>& given) {
    std::vector<std::pair<std::string, std::wstring>> entries;
    for (const auto& [name, value] : given.value_or(lapilli::process::EnvList{})) entries.emplace_back(lapilli::text::ascii_upper(name), env::widen(name + "=" + value));
    std::sort(entries.begin(), entries.end());
    std::wstring block;
    for (const auto& [unused, entry] : entries) block += entry + L'\0';
    if (block.empty()) block += L'\0';
    return block + L'\0';
}

} // namespace

void PipedChild::Impl::spawn() {
    const auto fail = [this](const std::string& why) { return std::runtime_error("spawn " + options.program + " " + why); };
    const auto program = lapilli::process::find_executable(options.program);
    if (!program) throw fail("ENOENT");
    // CreateProcess would hand a script to cmd.exe.
    if (lapilli::process::is_shell_script_name(*program)) throw fail("EINVAL");

    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE out_write = nullptr;
    HANDLE err_write = nullptr;
    HANDLE input_end = INVALID_HANDLE_VALUE;
    if (!options.input) {
        input_end = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
    } else if (!CreatePipe(&input_end, &in, &inherit, 0)) {
        input_end = INVALID_HANDLE_VALUE;
    }
    const auto close_ends = [&] {
        close_pipe(out_write);
        close_pipe(err_write);
        if (input_end != INVALID_HANDLE_VALUE) CloseHandle(input_end);
    };
    const auto fail_with_code = [&] {
        const std::string name = errors::win32_error_name(GetLastError());
        close_ends();
        return fail(name);
    };
    if (input_end == INVALID_HANDLE_VALUE || !CreatePipe(&out, &out_write, &inherit, 0) || !CreatePipe(&err, &err_write, &inherit, 0)) throw fail_with_code();
    SetHandleInformation(out, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err, HANDLE_FLAG_INHERIT, 0);
    if (in != kNoPipe) SetHandleInformation(in, HANDLE_FLAG_INHERIT, 0);
    job = CreateJobObjectW(nullptr, nullptr);
    if (job == nullptr) throw fail_with_code();
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits);

    // Only these three handles go to the child, not every inheritable one of this process.
    HANDLE inherited[3] = {input_end, out_write, err_write};
    SIZE_T attribute_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);
    std::vector<unsigned char> storage(attribute_size);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Windows takes a raw buffer as the attribute list (§C2.5)
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attribute_size)) throw fail_with_code();
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof startup;
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = input_end;
    startup.StartupInfo.hStdOutput = out_write;
    startup.StartupInfo.hStdError = err_write;
    startup.lpAttributeList = attributes;
    std::vector<std::string> argv{*program};
    argv.insert(argv.end(), options.args.begin(), options.args.end());
    std::wstring command = env::widen(lapilli::process::windows_command_line(argv));
    const std::optional<std::wstring> folder = options.cwd ? std::optional(env::widen(*options.cwd)) : std::nullopt;
    std::wstring block = environment_block(options.env);
    PROCESS_INFORMATION info{};
    const bool created = UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof inherited, nullptr, nullptr) &&
                         CreateProcessW(env::widen(*program).c_str(), command.data(), nullptr, nullptr, TRUE,
                                        CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
                                        options.env ? block.data() : nullptr, folder ? folder->c_str() : nullptr, &startup.StartupInfo, &info);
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

void PipedChild::Impl::end(bool) {
    std::lock_guard lock(process_mutex);
    if (process == nullptr || ended) return;
    TerminateJobObject(job, 1);
    TerminateProcess(process, 1);
}

ChildExit PipedChild::Impl::wait() {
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

void PipedChild::Impl::spawn() {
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
    int in_ends[2] = {-1, -1};
    // A socket, so that writing to a child that has gone is an error and no signal.
    if (options.input && ::socketpair(AF_UNIX, SOCK_STREAM, 0, in_ends) != 0) {
        const int error = errno;
        ::close(out_ends[1]);
        ::close(err_ends[1]);
        throw fail(error);
    }
    in = in_ends[1];
    for (const int fd : {out_ends[0], out_ends[1], err_ends[0], err_ends[1], in_ends[0], in_ends[1]}) {
        if (fd >= 0) ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    }

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (options.input) posix_spawn_file_actions_adddup2(&actions, in_ends[0], 0);
    else posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&actions, out_ends[1], 1);
    posix_spawn_file_actions_adddup2(&actions, err_ends[1], 2);
    if (options.cwd) posix_spawn_file_actions_addchdir_np(&actions, options.cwd->c_str());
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
    std::vector<std::string> entries;
    std::vector<char*> own_env;
    if (options.env) {
        for (const auto& [name, value] : *options.env) entries.push_back(name + "=" + value);
        for (auto& entry : entries) own_env.push_back(entry.data());
        own_env.push_back(nullptr);
    }
    pid_t child = 0;
    const int error = ::posix_spawn(&child, program->c_str(), &actions, &attributes, argv.data(), options.env ? own_env.data() : environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attributes);
    ::close(out_ends[1]);
    ::close(err_ends[1]);
    if (in_ends[0] >= 0) ::close(in_ends[0]);
    if (error != 0) throw fail(error);
    pid = child;
}

void PipedChild::Impl::end(bool force) {
    std::lock_guard lock(process_mutex);
    if (pid == 0 || ended) return;
    ::kill(-static_cast<pid_t>(pid), force ? SIGKILL : SIGTERM);
}

ChildExit PipedChild::Impl::wait() {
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

PipedChild::PipedChild(PipedChildOptions options) : impl_(std::make_unique<Impl>()) { impl_->options = std::move(options); }

PipedChild::~PipedChild() {
    impl_->end(true);
    if (impl_->waiter.joinable()) impl_->waiter.join();
#ifdef _WIN32
    if (impl_->pid == 0 && impl_->job != nullptr) CloseHandle(impl_->job);
#endif
    close_pipe(impl_->out);
    close_pipe(impl_->err);
    close_pipe(impl_->in);
}

void PipedChild::start() {
    if (impl_->pid != 0) throw std::runtime_error("the process already started");
    impl_->spawn();
    impl_->waiter = std::thread([impl = impl_.get()] { impl->run(); });
}

void PipedChild::stop() { impl_->end(false); }

void PipedChild::kill() { impl_->end(true); }

std::optional<long long> PipedChild::pid() const { return impl_->pid == 0 ? std::nullopt : std::optional(impl_->pid.load()); }

} // namespace excubitor::process
