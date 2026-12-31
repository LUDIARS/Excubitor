// Domain: http-api
#include "backend/test_process.hpp"

#include "common/env.hpp"

#include <lapilli/process.hpp>

#include <stdexcept>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <csignal>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#endif

namespace excubitor::backend {

namespace {

std::string last_error_text(const char* what) {
#ifdef _WIN32
    return std::string(what) + " failed (" + std::to_string(GetLastError()) + ")";
#else
    return std::string(what) + " failed (" + std::to_string(errno) + ")";
#endif
}

} // namespace

struct TestProcess::Impl {
    long long pid = 0;
#ifdef _WIN32
    HANDLE process = nullptr;
    HANDLE job = nullptr;
    ~Impl() {
        if (process != nullptr) CloseHandle(process);
        if (job != nullptr) CloseHandle(job);  // KILL_ON_JOB_CLOSE ends a child still running
    }
#else
    bool reaped = false;
    ~Impl() {
        if (pid > 0 && !reaped) {
            ::kill(static_cast<pid_t>(pid), SIGKILL);
            ::waitpid(static_cast<pid_t>(pid), nullptr, 0);
        }
    }
#endif
};

TestProcess::TestProcess() : impl_(std::make_unique<Impl>()) {}
TestProcess::~TestProcess() = default;

long long TestProcess::pid() const noexcept { return impl_->pid; }

#ifdef _WIN32

long long TestProcess::start(const TestProcessSpec& spec) {
    // The child copies this process's environment, so the overrides are set here first.
    for (const auto& [name, value] : spec.env) {
        if (!SetEnvironmentVariableW(env::widen(name).c_str(), env::widen(value).c_str()))
            throw std::runtime_error(last_error_text("SetEnvironmentVariableW"));
    }
    std::vector<std::string> argv{spec.program};
    argv.insert(argv.end(), spec.args.begin(), spec.args.end());
    std::wstring command_line = env::widen(lapilli::process::windows_command_line(argv));
    const std::wstring application = env::widen(spec.program);
    const std::wstring directory = env::widen(spec.cwd);

    impl_->job = CreateJobObjectW(nullptr, nullptr);
    if (impl_->job == nullptr) throw std::runtime_error(last_error_text("CreateJobObjectW"));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(impl_->job, JobObjectExtendedLimitInformation, &limits, sizeof limits))
        throw std::runtime_error(last_error_text("SetInformationJobObject"));

    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(application.c_str(), command_line.data(), nullptr, nullptr, TRUE,
                        CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | (spec.new_process_group ? CREATE_NEW_PROCESS_GROUP : 0), nullptr, directory.empty() ? nullptr : directory.c_str(),
                        &startup, &info)) {
        throw std::runtime_error(last_error_text("CreateProcessW") + ": " + spec.program);
    }
    if (!AssignProcessToJobObject(impl_->job, info.hProcess)) {
        TerminateProcess(info.hProcess, 1);
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
        throw std::runtime_error(last_error_text("AssignProcessToJobObject"));
    }
    if (ResumeThread(info.hThread) == static_cast<DWORD>(-1)) {
        const auto reason = last_error_text("ResumeThread");
        TerminateProcess(info.hProcess, 1);
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
        throw std::runtime_error(reason);
    }
    CloseHandle(info.hThread);
    impl_->process = info.hProcess;
    impl_->pid = static_cast<long long>(info.dwProcessId);
    return impl_->pid;
}

int TestProcess::wait() {
    if (impl_->process == nullptr) return -1;
    WaitForSingleObject(impl_->process, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(impl_->process, &code);
    return static_cast<int>(code);
}

void TestProcess::terminate() {
    if (impl_->job != nullptr) TerminateJobObject(impl_->job, 1);
    else if (impl_->process != nullptr) TerminateProcess(impl_->process, 1);
}

std::uint16_t pick_free_loopback_port() {
    WSADATA data{};
    WSAStartup(MAKEWORD(2, 2), &data);
    const SOCKET socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket == INVALID_SOCKET) throw std::runtime_error(last_error_text("socket"));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    int length = sizeof address;
    const bool ok = ::bind(socket, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0 &&
                    ::getsockname(socket, reinterpret_cast<sockaddr*>(&address), &length) == 0;
    closesocket(socket);
    if (!ok) throw std::runtime_error(last_error_text("bind"));
    return ntohs(address.sin_port);
}

#else

long long TestProcess::start(const TestProcessSpec& spec) {
    const pid_t parent = ::getpid();
    const pid_t child = ::fork();
    if (child < 0) throw std::runtime_error(last_error_text("fork"));
    if (child == 0) {
#ifdef __linux__
        ::prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (::getppid() != parent) ::_exit(127);
#else
        (void)parent;
#endif
        for (const auto& [name, value] : spec.env) {
            if (::setenv(name.c_str(), value.c_str(), 1) != 0) ::_exit(127);
        }
        if (!spec.cwd.empty() && ::chdir(spec.cwd.c_str()) != 0) ::_exit(127);
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>(spec.program.c_str()));
        for (const auto& arg : spec.args) argv.push_back(const_cast<char*>(arg.c_str()));
        argv.push_back(nullptr);
        ::execv(spec.program.c_str(), argv.data());
        ::_exit(127);
    }
    impl_->pid = child;
    return child;
}

int TestProcess::wait() {
    if (impl_->pid <= 0 || impl_->reaped) return -1;
    int status = 0;
    while (::waitpid(static_cast<pid_t>(impl_->pid), &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    impl_->reaped = true;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return -1;
}

void TestProcess::terminate() {
    if (impl_->pid > 0 && !impl_->reaped) ::kill(static_cast<pid_t>(impl_->pid), SIGTERM);
}

std::uint16_t pick_free_loopback_port() {
    const int socket = ::socket(AF_INET, SOCK_STREAM, 0);
    if (socket < 0) throw std::runtime_error(last_error_text("socket"));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof address;
    const bool ok = ::bind(socket, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0 &&
                    ::getsockname(socket, reinterpret_cast<sockaddr*>(&address), &length) == 0;
    ::close(socket);
    if (!ok) throw std::runtime_error(last_error_text("bind"));
    return ntohs(address.sin_port);
}

#endif

} // namespace excubitor::backend
