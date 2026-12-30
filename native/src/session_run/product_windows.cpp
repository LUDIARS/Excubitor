// Domain: session-run
#ifdef _WIN32
#include "session_run/product.hpp"

#include "common/env.hpp"
#include "common/errno_name.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <stdexcept>
#include <thread>
#include <utility>

#include <windows.h>

namespace excubitor::session_run {

namespace {

constexpr std::chrono::milliseconds kLook{20};

class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE handle) : handle_(handle) {}
    ~Handle() {
        if (valid()) CloseHandle(handle_);
    }
    Handle(Handle&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    Handle& operator=(Handle&&) = delete;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    [[nodiscard]] bool valid() const { return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE; }
    [[nodiscard]] HANDLE get() const { return handle_; }

private:
    HANDLE handle_ = nullptr;
};

std::runtime_error failed(const char* what) { return std::runtime_error(std::string(what) + " " + errors::win32_error_name(GetLastError())); }

class WindowsProduct final : public Product {
public:
    WindowsProduct(Handle process, Handle job, long long pid) : process_(std::move(process)), job_(std::move(job)), pid_(pid) {}
    ~WindowsProduct() override { (void)end_all(std::chrono::seconds(2)); }
    WindowsProduct(const WindowsProduct&) = delete;
    WindowsProduct& operator=(const WindowsProduct&) = delete;

    [[nodiscard]] long long pid() const override { return pid_; }
    std::optional<ProductExit> poll() override {
        DWORD code = 0;
        if (WaitForSingleObject(process_.get(), 0) != WAIT_OBJECT_0 || !GetExitCodeProcess(process_.get(), &code)) return std::nullopt;
        return ProductExit{static_cast<long long>(code)};
    }
    void ask_to_stop() override {}
    std::optional<long long> end_all(std::chrono::milliseconds within) override {
        const auto until = std::chrono::steady_clock::now() + within;
        for (;;) {
            JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
            if (!QueryInformationJobObject(job_.get(), JobObjectBasicAccountingInformation, &info, sizeof info, nullptr)) return std::nullopt;
            if (info.ActiveProcesses == 0) return 0;
            if (std::chrono::steady_clock::now() >= until) return static_cast<long long>(info.ActiveProcesses);
            TerminateJobObject(job_.get(), 1);
            std::this_thread::sleep_for(kLook);
        }
    }

private:
    Handle process_;
    Handle job_;
    long long pid_;
};

/** CreateProcess wants the names in order, and two nulls at the end. */
std::wstring environment_block(const lapilli::process::EnvList& given) {
    std::vector<std::pair<std::string, std::wstring>> entries;
    for (const auto& [name, value] : given) entries.emplace_back(lapilli::text::ascii_upper(name), env::widen(name + "=" + value));
    std::sort(entries.begin(), entries.end());
    std::wstring block;
    for (const auto& [unused, entry] : entries) block += entry + L'\0';
    if (block.empty()) block += L'\0';
    return block + L'\0';
}

} // namespace

bool can_count_processes() noexcept { return true; }

std::unique_ptr<Product> start_product(const ProductStart& start) {
    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    constexpr DWORD kShare = FILE_SHARE_READ | FILE_SHARE_WRITE;
    const Handle input(CreateFileW(L"NUL", GENERIC_READ, kShare, &inherit, OPEN_EXISTING, 0, nullptr));
    const auto log = start.log_file.empty() ? std::wstring(L"NUL") : env::widen(start.log_file);
    const Handle output(CreateFileW(log.c_str(), start.log_file.empty() ? GENERIC_WRITE : FILE_APPEND_DATA | SYNCHRONIZE, kShare, &inherit, start.log_file.empty() ? OPEN_EXISTING : OPEN_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!input.valid() || !output.valid()) throw failed("open the product's log");
    // The product ends with this process, however this process ends.
    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job.valid() || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof limits)) throw failed("make a job");

    HANDLE inherited[2] = {input.get(), output.get()};
    SIZE_T attribute_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);
    std::vector<unsigned char> storage(attribute_size);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Windows takes a raw buffer as the attribute list (§C2.5)
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attribute_size)) throw failed("start the product");
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof startup;
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = input.get();
    startup.StartupInfo.hStdOutput = output.get();
    startup.StartupInfo.hStdError = output.get();
    startup.lpAttributeList = attributes;
    // Windows' own programs read their whole command line: cmd.exe takes the "/c" of "C:/.../cmd.exe" for its option.
    std::string executable = start.executable;
    std::replace(executable.begin(), executable.end(), '/', '\\');
    std::vector<std::string> argv{executable};
    argv.insert(argv.end(), start.args.begin(), start.args.end());
    std::wstring command = env::widen(lapilli::process::windows_command_line(argv));
    std::wstring block = environment_block(start.env);
    PROCESS_INFORMATION info{};
    const bool created = UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof inherited, nullptr, nullptr) &&
                         CreateProcessW(env::widen(executable).c_str(), command.data(), nullptr, nullptr, TRUE,
                                        CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT, block.data(), env::widen(start.cwd).c_str(),
                                        &startup.StartupInfo, &info);
    const auto failure = failed("start the product");
    DeleteProcThreadAttributeList(attributes);
    if (!created) throw failure;
    Handle process(info.hProcess);
    const Handle thread(info.hThread);
    if (!AssignProcessToJobObject(job.get(), process.get())) {
        const auto refused = failed("put the product into a job");
        TerminateProcess(process.get(), 1);
        throw refused;
    }
    ResumeThread(thread.get());
    return std::make_unique<WindowsProduct>(std::move(process), std::move(job), static_cast<long long>(info.dwProcessId));
}

} // namespace excubitor::session_run
#endif
