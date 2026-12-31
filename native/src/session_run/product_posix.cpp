// Domain: session-run
#ifndef _WIN32
#include "session_run/product.hpp"

#include "common/errno_name.hpp"
#include "process/inherited_fds.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

namespace excubitor::session_run {

namespace {

constexpr std::chrono::milliseconds kLook{20};

#ifdef __linux__

struct Seen {
    pid_t parent = 0;
    bool ended = false;
};

/** /proc/<pid>/stat: `pid (name) state ppid ...`; the name may hold anything, so the last ')' counts. */
std::optional<Seen> read_stat(const std::filesystem::path& folder) {
    std::ifstream in(folder / "stat", std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto close = text.rfind(')');
    if (close == std::string::npos || close + 4 >= text.size()) return std::nullopt;
    const char state = text[close + 2];
    return Seen{static_cast<pid_t>(std::strtol(text.c_str() + close + 4, nullptr, 10)), state == 'Z' || state == 'X'};
}

/** Every process below this one that has not ended. Unset: /proc could not be read. */
std::optional<std::vector<pid_t>> below_this() {
    std::map<pid_t, Seen> all;
    std::error_code error;
    for (std::filesystem::directory_iterator it("/proc", error), end; !error && it != end; it.increment(error)) {
        const auto name = it->path().filename().string();
        if (name.empty() || name.find_first_not_of("0123456789") != std::string::npos) continue;
        if (const auto seen = read_stat(it->path())) all.emplace(static_cast<pid_t>(std::strtol(name.c_str(), nullptr, 10)), *seen);
    }
    if (error || !all.contains(::getpid())) return std::nullopt;
    std::vector<pid_t> parents{::getpid()};
    std::vector<pid_t> out;
    while (!parents.empty()) {
        const auto parent = parents.back();
        parents.pop_back();
        for (const auto& [pid, seen] : all) {
            if (seen.parent != parent || pid == parent) continue;
            parents.push_back(pid);
            if (!seen.ended) out.push_back(pid);
        }
    }
    return out;
}

#endif

class PosixProduct final : public Product {
public:
    explicit PosixProduct(pid_t child) : child_(child) {}
    ~PosixProduct() override { (void)end_all(std::chrono::seconds(2)); }
    PosixProduct(const PosixProduct&) = delete;
    PosixProduct& operator=(const PosixProduct&) = delete;

    [[nodiscard]] long long pid() const override { return child_; }

    std::optional<ProductExit> poll() override {
        // Orphans of the product are this process's children too, and stay as zombies until they are taken.
        for (;;) {
            int status = 0;
            const auto ended = ::waitpid(-1, &status, WNOHANG);
            if (ended < 0 && errno == EINTR) continue;
            if (ended <= 0) break;
            if (ended == child_) exit_ = WIFEXITED(status) ? ProductExit{WEXITSTATUS(status)} : ProductExit{};
        }
        return exit_;
    }

    void ask_to_stop() override {
        // Once the child is taken, its number may belong to another group.
        if (!poll()) (void)::kill(-child_, SIGTERM);
    }

    std::optional<long long> end_all(std::chrono::milliseconds within) override {
#ifdef __linux__
        const auto until = std::chrono::steady_clock::now() + within;
        for (;;) {
            (void)poll();
            const auto left = below_this();
            if (!left) return std::nullopt;
            if (left->empty()) return 0;
            if (std::chrono::steady_clock::now() >= until) return static_cast<long long>(left->size());
            for (const auto pid : *left) (void)::kill(pid, SIGKILL);
            std::this_thread::sleep_for(kLook);
        }
#else
        if (!poll()) (void)::kill(-child_, SIGKILL);
        std::this_thread::sleep_for(std::min(within, kLook));
        return std::nullopt;
#endif
    }

private:
    pid_t child_;
    std::optional<ProductExit> exit_;
};

[[noreturn]] void give_up(int report, int error) {
    (void)!::write(report, &error, sizeof error);
    ::_exit(127);
}

} // namespace

bool can_count_processes() noexcept {
#ifdef __linux__
    return true;
#else
    return false;
#endif
}

std::unique_ptr<Product> start_product(const ProductStart& start) {
    const auto fail = [](const char* what, int error) { return std::runtime_error(std::string(what) + " " + errors::posix_errno_name(error)); };
    // All of it is made before fork(): afterwards only async-signal-safe calls are allowed.
    std::vector<std::string> words{start.executable};
    words.insert(words.end(), start.args.begin(), start.args.end());
    std::vector<char*> argv;
    for (auto& word : words) argv.push_back(word.data());
    argv.push_back(nullptr);
    std::vector<std::string> entries;
    for (const auto& [name, value] : start.env) entries.push_back(name + "=" + value);
    std::vector<char*> envp;
    for (auto& entry : entries) envp.push_back(entry.data());
    envp.push_back(nullptr);

    const int input = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (input < 0) throw fail("open /dev/null", errno);
    const int output = start.log_file.empty() ? ::open("/dev/null", O_WRONLY | O_CLOEXEC) : ::open(start.log_file.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (output < 0) {
        const int error = errno;
        ::close(input);
        throw fail("open the product's log", error);
    }
    std::array<int, 2> report{};
    if (::pipe(report.data()) != 0) {
        const int error = errno;
        ::close(input);
        ::close(output);
        throw fail("pipe", error);
    }
    for (const int fd : report) (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
    const auto own = ::getpid();
#ifdef __linux__
    // Without it, what the product leaves behind goes to init and cannot be found again.
    if (::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) != 0) {
        const int error = errno;
        for (const int fd : {input, output, report[0], report[1]}) ::close(fd);
        throw fail("prctl", error);
    }
#endif
    const auto child = ::fork();
    if (child == 0) {
        (void)::setpgid(0, 0);
#ifdef __linux__
        // The runner may be killed outright; the product must not go on alone.
        if (::prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) != 0) give_up(report[1], errno);
#endif
        if (::getppid() != own) ::_exit(127);
        struct sigaction standard{};
        standard.sa_handler = SIG_DFL;
        for (const int signal : {SIGPIPE, SIGINT, SIGTERM, SIGHUP, SIGCHLD}) (void)::sigaction(signal, &standard, nullptr);
        sigset_t none;
        sigemptyset(&none);
        (void)::sigprocmask(SIG_SETMASK, &none, nullptr);
        if (::dup2(input, 0) < 0 || ::dup2(output, 1) < 0 || ::dup2(output, 2) < 0) give_up(report[1], errno);
        process::leave_only_standard_streams();
        if (::chdir(start.cwd.c_str()) != 0) give_up(report[1], errno);
        ::execve(argv[0], argv.data(), envp.data());
        give_up(report[1], errno);
    }
    const int fork_error = errno;
    ::close(input);
    ::close(output);
    ::close(report[1]);
    if (child < 0) {
        ::close(report[0]);
        throw fail("fork", fork_error);
    }
    (void)::setpgid(child, child);  // whichever of the two comes first
    int error = 0;
    ssize_t got = 0;
    while ((got = ::read(report[0], &error, sizeof error)) < 0 && errno == EINTR) {}
    ::close(report[0]);
    if (got != 0) {
        while (::waitpid(child, nullptr, 0) < 0 && errno == EINTR) {}
        throw fail("start the product", got == static_cast<ssize_t>(sizeof error) ? error : EIO);
    }
    return std::make_unique<PosixProduct>(child);
}

} // namespace excubitor::session_run
#endif
